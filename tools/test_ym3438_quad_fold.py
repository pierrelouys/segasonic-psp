#!/usr/bin/env python3
"""The folded four-sample clock of the YM3438 (s32_fm_generate_quad) must match the two-pair form it replaced
(s32_fm_generate_quad_reference): the same samples and the same chip afterwards, over random register traffic,
quiet stretches that cross the periodic refresh, and the pair and single paths mixed in as the host does for the
samples left over at the end of a frame."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r"""#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "s32/ym3438.h"

static uint32_t rng = 0x2468ace1u;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static void wr(s32_fm *c, unsigned a, unsigned v)
{
	if (a & 0x100) { s32_fm_write(c, 2, (uint8_t)a); s32_fm_write(c, 3, (uint8_t)v); }
	else           { s32_fm_write(c, 0, (uint8_t)a); s32_fm_write(c, 1, (uint8_t)v); }
}

static void both(s32_fm *a, s32_fm *b, unsigned addr, unsigned value)
{
	wr(a, addr, value);
	wr(b, addr, value);
}

static int same_state(const s32_fm *a, const s32_fm *b)
{
	if (a->envelope_counter != b->envelope_counter || a->lfo_counter != b->lfo_counter
		|| a->lfo_am != b->lfo_am || a->total_clocks != b->total_clocks
		|| a->refresh_count != b->refresh_count || a->active_channels != b->active_channels
		|| a->modified_channels != b->modified_channels || a->status != b->status
		|| a->last_output[0] != b->last_output[0] || a->last_output[1] != b->last_output[1])
		return 0;
	for (int ch = 0; ch < S32_FM_CHANNELS; ch++)
	{
		const s32_fm_channel *x = &a->channels[ch], *y = &b->channels[ch];

		if (x->feedback[0] != y->feedback[0] || x->feedback[1] != y->feedback[1]
			|| x->feedback_next != y->feedback_next)
			return 0;
		for (int op = 0; op < 4; op++)
			if (x->operators[op].phase != y->operators[op].phase
				|| x->operators[op].attenuation != y->operators[op].attenuation
				|| x->operators[op].stage != y->operators[op].stage
				|| x->operators[op].ssg_inverted != y->operators[op].ssg_inverted
				|| x->operators[op].key != y->operators[op].key)
				return 0;
	}
	return 1;
}

int main(void)
{
	static s32_fm a, b;
	static const unsigned slots[4] = { 0, 8, 4, 12 };
	uint64_t quads = 0, mixed = 0;

	s32_fm_init(&a);
	s32_fm_init(&b);
	for (unsigned ch = 0; ch < 6; ch++)
	{
		const unsigned local = ch % 3, bank = (ch / 3) * 0x100;

		both(&a, &b, bank + 0xb0 + local, rnd() & 0x3f);
		both(&a, &b, bank + 0xb4 + local, 0xc0 | (rnd() & 0x3f));
		both(&a, &b, bank + 0xa4 + local, 0x10 + (rnd() & 0x2f));
		both(&a, &b, bank + 0xa0 + local, rnd() & 0xff);
		for (unsigned op = 0; op < 4; op++)
		{
			const unsigned at = bank + slots[op] + local;

			both(&a, &b, 0x30 + at, rnd() & 0x7f);
			both(&a, &b, 0x40 + at, rnd() & 0x3f);
			both(&a, &b, 0x50 + at, 0x1f - (rnd() & 7));
			both(&a, &b, 0x60 + at, rnd() & 0x9f);
			both(&a, &b, 0x70 + at, rnd() & 0x1f);
			both(&a, &b, 0x80 + at, rnd() & 0xff);
			both(&a, &b, 0x90 + at, (rnd() % 5u == 0) ? (8 | (rnd() & 7)) : 0);
		}
		both(&a, &b, 0x28, 0xf0 | ((ch / 3) * 4 + ch % 3));
	}

	for (uint64_t iter = 0; iter < 2400000; iter++)
	{
		int32_t qa[8], qb[8];
		/* every fourth stretch of 5000 quads (20000 samples) has no writes: the periodic refresh runs there,
		   and lands on every alignment of the four */
		const int quiet = (iter / 5000) % 4 == 3;

		if (!quiet && rnd() % 6u == 0)
		{
			const unsigned writes = 1 + rnd() % 4u;

			for (unsigned n = 0; n < writes; n++)
			{
				const unsigned kind = rnd() % 16u;

				if (kind == 0)       both(&a, &b, 0x22, rnd() & 0x0f);
				else if (kind == 1)  both(&a, &b, 0x27, rnd() & 0xc3);
				else if (kind == 2)  both(&a, &b, 0x28, rnd() & 0xff);
				else if (kind == 3)  both(&a, &b, 0x2b, rnd() & 0x80);
				else if (kind == 4)  both(&a, &b, 0x2a, rnd() & 0xff);
				else if (kind == 5)  { const int timer = (int)(rnd() & 1u); s32_fm_timer_expired(&a, timer); s32_fm_timer_expired(&b, timer); }
				else
				{
					const unsigned bank = (rnd() & 1u) ? 0x100u : 0u;
					unsigned reg = 0x30 + rnd() % 0x87u;

					/* keep the register's own bits mostly sensible: LFO depth and SSG-EG are the interesting ones */
					both(&a, &b, bank + reg, rnd() & 0xff);
				}
			}
		}
		/* the samples left over at the end of a frame and after a write that is not on a four: pair and single,
		   the same on both chips */
		if (rnd() % 97u == 0)
		{
			int32_t pa[4], pb[4], sa[2], sb[2];

			s32_fm_generate_pair(&a, pa);
			s32_fm_generate_pair(&b, pb);
			s32_fm_generate(&a, sa);
			s32_fm_generate(&b, sb);
			if (memcmp(pa, pb, sizeof pa) || memcmp(sa, sb, sizeof sa))
			{
				printf("FAIL: pair/single output differs at %llu\n", (unsigned long long)iter);
				return 1;
			}
			mixed++;
		}
		s32_fm_generate_quad(&a, qa);
		s32_fm_generate_quad_reference(&b, qb);
		quads++;
		if (memcmp(qa, qb, sizeof qa))
		{
			printf("FAIL: quad output differs at quad %llu\n", (unsigned long long)iter);
			return 1;
		}
		if (!same_state(&a, &b))
		{
			printf("FAIL: chip state differs after quad %llu\n", (unsigned long long)iter);
			return 1;
		}
	}
	printf("PASS %llu %llu\n", (unsigned long long)quads, (unsigned long long)mixed);
	return 0;
}
"""


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="ym3438-quad-fold-") as tmp:
        c_file = Path(tmp) / "test.c"
        exe = Path(tmp) / "test"
        c_file.write_text(SOURCE)
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'runtime/include'}", str(c_file), str(ROOT / "runtime/src/ym3438.c"), "-o", str(exe)
        ], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        if result.returncode != 0 or not result.stdout.startswith("PASS"):
            raise SystemExit(result.stdout.strip() or f"FAIL: exit {result.returncode}")
        quads, mixed = result.stdout.split()[1:3]
    print(f"PASS: {quads} folded quads match the two-pair form sample for sample and in chip state "
          f"({mixed} pair/single interruptions)")


if __name__ == "__main__":
    main()
