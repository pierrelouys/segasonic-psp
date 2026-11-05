#!/usr/bin/env python3
"""Guard YM3438 output against randomized register-write sequences in single and pair modes."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SINGLE_SOURCE = r'''#include <stdint.h>
#include <stdio.h>
#include "s32/ym3438.h"
static uint32_t rng;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng; }
static void wr(s32_fm *c, unsigned a, unsigned v) {
    if (a & 0x100u) { s32_fm_write(c, 2, (uint8_t)a); s32_fm_write(c, 3, (uint8_t)v); }
    else { s32_fm_write(c, 0, (uint8_t)a); s32_fm_write(c, 1, (uint8_t)v); }
}
int main(void) {
    static const unsigned slots[4] = {0, 8, 4, 12};
    for (unsigned seed = 0; seed < 12; ++seed) {
        rng = 0x9e3779b9u ^ (seed * 0x10204081u);
        s32_fm c = {0}; s32_fm_init(&c); int32_t out[2]; uint64_t sum = 0;
        for (unsigned ch = 0; ch < 6; ++ch) {
            const unsigned local = ch % 3u, bank = (ch / 3u) * 0x100u;
            wr(&c, bank + 0xb0u + local, 0x07); wr(&c, bank + 0xb4u + local, 0xc0);
            wr(&c, bank + 0xa0u + local, 0x88); wr(&c, bank + 0xa4u + local, 0x2d);
            for (unsigned op = 0; op < 4; ++op) {
                const unsigned a = bank + slots[op] + local;
                wr(&c, 0x30u + a, 0x31); wr(&c, 0x40u + a, 0x04); wr(&c, 0x50u + a, 0x1f);
                wr(&c, 0x60u + a, 0x85); wr(&c, 0x70u + a, 0x06); wr(&c, 0x80u + a, 0x27); wr(&c, 0x90u + a, 0);
            }
            wr(&c, 0x28, 0xf0u | ((ch / 3u) * 4u + local));
        }
        for (unsigned i = 0; i < 250000; ++i) {
            const uint32_t r = rnd();
            if ((r & 31u) < 5u) {
                const unsigned bank = (rnd() & 1u) ? 0x100u : 0u;
                const unsigned channel = rnd() % 3u, mode = rnd() % 12u;
                unsigned reg;
                switch (mode) {
                    case 0: reg = 0x22; break; case 1: reg = 0x27; break; case 2: reg = 0x28; break;
                    case 3: reg = 0xa0u + (rnd() % 7u); break; case 4: reg = 0xa8u + (rnd() % 7u); break;
                    case 5: reg = 0xb0u + channel; break; case 6: reg = 0xb4u + channel; break;
                    default: { static const unsigned bases[] = {0x30,0x40,0x50,0x60,0x70,0x80,0x90};
                        reg = bases[rnd() % 7u] + slots[rnd() % 4u] + channel; break; }
                }
                if (reg == 0x22 || reg == 0x27) wr(&c, reg, rnd() & 255u);
                else if (reg == 0x28) wr(&c, reg, ((rnd() & 15u) << 4) | channel | ((rnd() & 1u) << 2));
                else wr(&c, bank + reg, rnd() & 255u);
            }
            s32_fm_generate(&c, out); sum += (uint32_t)out[0] + (uint32_t)out[1];
        }
        printf("%u:%llu\n", seed, (unsigned long long)sum);
    }
    return 0;
}
'''

PAIR_SOURCE = SINGLE_SOURCE.replace(
    'int32_t out[2]; uint64_t sum = 0;',
    'int32_t out[4]; uint64_t sum = 0;'
).replace(
    's32_fm_generate(&c, out); sum += (uint32_t)out[0] + (uint32_t)out[1];',
    's32_fm_generate_pair(&c, out); sum += (uint32_t)out[0] + (uint32_t)out[1] + (uint32_t)out[2] + (uint32_t)out[3];'
)

EXPECTED_SINGLE = [
    539838732795735, 553866096869909, 557503936001832, 548600469358926,
    543102911740131, 546057847438935, 534616052295526, 559960657637941,
    544687751949160, 555605567241176, 557791697908872, 545422202386958,
]
EXPECTED_PAIR = [
    628826154815256, 630037339542721, 639361712004196, 633915684947900,
    626816113154934, 636260751816652, 629698033175430, 635758237403272,
    639576473353247, 644610168717997, 636960834965515, 636685953114881,
]

with tempfile.TemporaryDirectory(prefix="ym3438-register-reference-") as tmp:
    tmp_path = Path(tmp)
    for name, source, expected in (
        ("single", SINGLE_SOURCE, EXPECTED_SINGLE),
        ("pair", PAIR_SOURCE, EXPECTED_PAIR),
    ):
        c_file, exe = tmp_path / f"{name}.c", tmp_path / name
        c_file.write_text(source)
        subprocess.run([
            "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'runtime/include'}", str(c_file), str(ROOT / "runtime/src/ym3438.c"), "-o", str(exe)
        ], check=True)
        rows = subprocess.check_output([str(exe)], text=True).splitlines()
        actual = [int(row.split(":", 1)[1]) for row in rows]
        if actual != expected:
            raise SystemExit(f"FAIL: {name} YM3438 sample checksum mismatch\nactual={actual}\nexpected={expected}")
print("PASS: 12 randomized register-write seeds match V25 YM3438 output in single and pair modes")
