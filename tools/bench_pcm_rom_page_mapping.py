#!/usr/bin/env python3
"""Host benchmark of the production bytewise Z80 copy versus ROM-backed RF5C68 page mapping."""
from __future__ import annotations
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''#define _POSIX_C_SOURCE 200809L
#include "s32/machine.h"
#include "s32/rf5c68.h"
#include "sound/support.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

s32_machine s32_board;
/* Include production sound-chip glue so both paths include pcm_catch_up(now()). */
#include "runtime/src/sound_chips.c"
static uint8_t rom[S32_SOUND_ROM_SIZE];
static uint8_t ram_copy[S32_PCM_MEMORY_SIZE], ram_map[S32_PCM_MEMORY_SIZE];
static double seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(void)
{
    enum { PAGES = 50000 };
    volatile uint32_t checksum = 0;
    for (uint32_t i = 0; i < sizeof(rom); ++i) rom[i] = (uint8_t)(i * 29u + (i >> 9));
    s32_board.sound_rom = rom;
    s32_board.sound_cycles = 0; /* no PCM samples due; isolate page-refill host work */
    s32_board.chips.pcm_memory_write = pcm_memory_write;
    s32_board.chips.pcm_memory_map_page = pcm_memory_map_page;

    memset(ram_copy, 0xff, sizeof(ram_copy));
    s32_pcm_reset(&sound.pcm, ram_copy);
    double start = seconds();
    for (unsigned n = 0; n < PAGES; ++n) {
        const uint16_t bank = (uint16_t)(n & 511u);
        const uint16_t src = (uint16_t)(0xa000u | (((n >> 9) & 31u) << 8));
        const uint16_t wave_bank = (uint16_t)(((n >> 14) & 15u) << 12);
        const uint16_t dst = (uint16_t)(0xd000u | ((n & 15u) << 8));
        s32_board.sound_bank = bank;
        sound.pcm.wave_bank = wave_bank;
        for (unsigned b = 0; b < 256; ++b)
            s32_z80_write((uint16_t)(dst + b), s32_z80_read((uint16_t)(src + b)));
    }
    const double copy_seconds = seconds() - start;

    memset(ram_map, 0xff, sizeof(ram_map));
    s32_pcm_reset(&sound.pcm, ram_map);
    start = seconds();
    for (unsigned n = 0; n < PAGES; ++n) {
        const uint16_t bank = (uint16_t)(n & 511u);
        const uint16_t src = (uint16_t)(0xa000u | (((n >> 9) & 31u) << 8));
        const uint16_t wave_bank = (uint16_t)(((n >> 14) & 15u) << 12);
        const uint16_t dst = (uint16_t)(0xd000u | ((n & 15u) << 8));
        s32_board.sound_bank = bank;
        sound.pcm.wave_bank = wave_bank;
        if (!s32_z80_map_pcm_sample_page(src, dst)) return 2;
    }
    const double map_seconds = seconds() - start;

    for (unsigned page = 0; page < 16 * 16; ++page) {
        sound.pcm.wave_bank = (uint16_t)((page >> 4) << 12);
        const int offset = (int)((page & 15u) << 8);
        for (unsigned b = 0; b < 256; ++b)
            checksum += s32_pcm_memory_read(&sound.pcm, offset + (int)b);
    }
    printf("%u page copies (12.8 MB): bytewise %.3f ms; ROM-map %.3f ms; %.1fx faster; checksum %u\n",
           PAGES, copy_seconds * 1000.0, map_seconds * 1000.0,
           copy_seconds / map_seconds, checksum);
    return 0;
}
'''

def main() -> int:
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="pcm-page-bench-") as temp:
        temp = Path(temp)
        source = temp / "bench.c"
        binary = temp / "bench"
        source.write_text(HARNESS)
        subprocess.run([
            cc, "-std=c11", "-O3", "-Wall", "-Wextra", "-Werror",
            "-ffunction-sections", "-fdata-sections",
            f"-I{ROOT / 'runtime/include'}", f"-I{ROOT}",
            str(source), str(ROOT / "runtime/src/sound.c"),
            str(ROOT / "runtime/src/rf5c68.c"), str(ROOT / "runtime/src/ym3438.c"), "-Wl,--gc-sections", "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
