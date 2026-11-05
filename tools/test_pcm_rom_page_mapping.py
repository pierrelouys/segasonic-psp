#!/usr/bin/env python3
"""Differential test for the production Z80 ROM -> RF5C68 zero-copy page mapper."""
from __future__ import annotations

import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''#include "s32/machine.h"
#include "sound/support.h"
#include "s32/rf5c68.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

s32_machine s32_board;
static uint8_t rom[S32_SOUND_ROM_SIZE];
static uint8_t mapped_ram[S32_PCM_MEMORY_SIZE];
static uint8_t reference_ram[S32_PCM_MEMORY_SIZE];
static s32_pcm mapped_chip;
static s32_pcm reference_chip;

static int map_page(int offset, const uint8_t *source)
{
    return s32_pcm_memory_map_page(&mapped_chip, offset, source);
}

static uint32_t random_state = 0x8f31a2d7u;
static uint32_t rnd(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static int fail(const char *why, unsigned case_no, unsigned bank, unsigned source, unsigned dest)
{
    fprintf(stderr, "%s case=%u bank=%u source=%04X destination=%04X\n",
            why, case_no, bank, source, dest);
    return 1;
}

int main(void)
{
    for (uint32_t i = 0; i < S32_SOUND_ROM_SIZE; ++i)
        rom[i] = (uint8_t)(i * 37u + (i >> 8) * 19u + (i >> 17));
    s32_board.sound_rom = rom;
    s32_board.chips.pcm_memory_map_page = map_page;
    memset(mapped_ram, 0xff, sizeof(mapped_ram));
    memset(reference_ram, 0xff, sizeof(reference_ram));
    s32_pcm_reset(&mapped_chip, mapped_ram);
    s32_pcm_reset(&reference_chip, reference_ram);

    /* Cover every 8 KB bank, all 32 source pages, every 4 KB wave bank and all 16 destination pages. */
    unsigned case_no = 0;
    for (unsigned bank = 0; bank < 512; ++bank) {
        for (unsigned source_page = 0xa0; source_page <= 0xbf; ++source_page) {
            for (unsigned wave_bank = 0; wave_bank < 16; ++wave_bank) {
                const uint16_t source = (uint16_t)(source_page << 8);
                const unsigned dest_page = (source_page + bank + wave_bank) & 15u;
                const uint16_t destination = (uint16_t)(0xd000u | (dest_page << 8));
                const unsigned window_offset = destination & 0x0fffu;

                s32_board.sound_bank = (uint16_t)bank;
                mapped_chip.wave_bank = reference_chip.wave_bank = (uint16_t)(wave_bank << 12);
                if (!s32_z80_map_pcm_sample_page(source, destination))
                    return fail("valid page rejected", case_no, bank, source, destination);

                for (unsigned i = 0; i < S32_PCM_PAGE_SIZE; ++i)
                    s32_pcm_memory_write(&reference_chip, (int)(window_offset + i),
                                         s32_z80_read((uint16_t)(source + i)));

                for (unsigned i = 0; i < S32_PCM_PAGE_SIZE; ++i) {
                    const uint8_t a = s32_pcm_memory_read(&mapped_chip, (int)(window_offset + i));
                    const uint8_t b = s32_pcm_memory_read(&reference_chip, (int)(window_offset + i));
                    if (a != b)
                        return fail("mapped data differs", case_no, bank, source, destination);
                }
                ++case_no;
            }
        }
    }

    /* Randomized page/bank combinations also exercise repeated aliases to the same physical page. */
    for (unsigned n = 0; n < 30000; ++n) {
        const unsigned bank = rnd() & 511u;
        const unsigned source_page = 0xa0u + (rnd() & 31u);
        const unsigned wave_bank = rnd() & 15u;
        const unsigned dest_page = rnd() & 15u;
        const uint16_t source = (uint16_t)(source_page << 8);
        const uint16_t destination = (uint16_t)(0xd000u | (dest_page << 8));
        const unsigned offset = destination & 0x0fffu;
        s32_board.sound_bank = (uint16_t)bank;
        mapped_chip.wave_bank = reference_chip.wave_bank = (uint16_t)(wave_bank << 12);
        if (!s32_z80_map_pcm_sample_page(source, destination))
            return fail("random valid page rejected", n, bank, source, destination);
        for (unsigned i = 0; i < 256; ++i)
            s32_pcm_memory_write(&reference_chip, (int)(offset + i), s32_z80_read((uint16_t)(source + i)));
        for (unsigned i = 0; i < 256; ++i)
            if (s32_pcm_memory_read(&mapped_chip, (int)(offset + i))
                != s32_pcm_memory_read(&reference_chip, (int)(offset + i)))
                return fail("random mapped data differs", n, bank, source, destination);
    }

    /* Misaligned/out-of-window addresses and impossible banks must use the original bytewise fallback. */
    s32_board.sound_bank = 0;
    if (s32_z80_map_pcm_sample_page(0x9f00, 0xd000)
        || s32_z80_map_pcm_sample_page(0xa001, 0xd000)
        || s32_z80_map_pcm_sample_page(0xa000, 0xcf00)
        || s32_z80_map_pcm_sample_page(0xa000, 0xd001)) {
        fprintf(stderr, "invalid page mapping accepted\n");
        return 1;
    }
    s32_board.sound_bank = 512;
    if (s32_z80_map_pcm_sample_page(0xa000, 0xd000)) {
        fprintf(stderr, "out-of-range ROM bank accepted\n");
        return 1;
    }

    /* Copy-on-write: the first write detaches only that 256-byte page from the ROM mapping. */
    s32_board.sound_bank = 17;
    mapped_chip.wave_bank = reference_chip.wave_bank = 0x5000;
    if (!s32_z80_map_pcm_sample_page(0xa300, 0xd200)) {
        fprintf(stderr, "COW setup map failed\n");
        return 1;
    }
    for (unsigned i = 0; i < 256; ++i)
        s32_pcm_memory_write(&reference_chip, (int)(0x200 + i), s32_z80_read((uint16_t)(0xa300 + i)));
    s32_pcm_memory_write(&mapped_chip, 0x27a, 0x35);
    s32_pcm_memory_write(&reference_chip, 0x27a, 0x35);
    rom[(17u * 0x2000u) + 0xa300u - 0xa000u + 0x7a] ^= 0xff;
    for (unsigned i = 0; i < 256; ++i)
        if (s32_pcm_memory_read(&mapped_chip, (int)(0x200 + i))
            != s32_pcm_memory_read(&reference_chip, (int)(0x200 + i))) {
            fprintf(stderr, "copy-on-write mismatch at %u\n", i);
            return 1;
        }

    /* The chip must hear the same samples through mapped pages as through copied wave RAM. */
    mapped_chip.enable = reference_chip.enable = 1;
    for (unsigned ch = 0; ch < S32_PCM_CHANNELS; ++ch) {
        mapped_chip.channels[ch].enable = reference_chip.channels[ch].enable = 1;
        mapped_chip.channels[ch].envelope = reference_chip.channels[ch].envelope = (uint8_t)(0x20u + ch * 7u);
        mapped_chip.channels[ch].pan = reference_chip.channels[ch].pan = (uint8_t)(0x1fu + ch * 0x11u);
        mapped_chip.channels[ch].address = reference_chip.channels[ch].address = (uint32_t)(0x5200u + ch * 0x100u) << 11;
        mapped_chip.channels[ch].step = reference_chip.channels[ch].step = (uint16_t)(0x180u + ch * 0x31u);
        mapped_chip.channels[ch].loop = reference_chip.channels[ch].loop = (uint16_t)(0x5200u + ch * 0x100u);
    }
    for (unsigned n = 0; n < 200000; ++n) {
        int32_t a[2], b[2];
        s32_pcm_generate(&mapped_chip, a);
        s32_pcm_generate(&reference_chip, b);
        if (a[0] != b[0] || a[1] != b[1]) {
            fprintf(stderr, "PCM output mismatch at sample %u: %d,%d vs %d,%d\n",
                    n, a[0], a[1], b[0], b[1]);
            return 1;
        }
    }

    puts("PASS: 262144 exhaustive mappings, 30000 randomized mappings, invalid-range fallback, copy-on-write, 200000 PCM samples identical");
    return 0;
}
'''


def main() -> int:
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="pcm-page-map-") as temp:
        temp = Path(temp)
        harness = temp / "test.c"
        binary = temp / "test"
        harness.write_text(HARNESS)
        command = [
            cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-ffunction-sections", "-fdata-sections",
            f"-I{ROOT / 'runtime/include'}",
            str(harness), str(ROOT / "runtime/src/sound.c"), str(ROOT / "runtime/src/rf5c68.c"),
            "-Wl,--gc-sections", "-o", str(binary),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
