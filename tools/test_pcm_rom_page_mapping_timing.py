#!/usr/bin/env python3
"""Check that ROM-backed RF5C68 remaps catch up samples before the page changes."""
from __future__ import annotations

import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''#include "s32/machine.h"
#include "s32/rf5c68.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

s32_machine s32_board;

/* Include the production chip glue so the static page-map callback is exercised. */
#include "runtime/src/sound_chips.c"

int main(void)
{
    uint8_t wave_ram[S32_PCM_MEMORY_SIZE];
    uint8_t rom_page[S32_PCM_PAGE_SIZE];
    memset(wave_ram, 0x20, sizeof(wave_ram));
    memset(rom_page, 0x40, sizeof(rom_page));
    s32_pcm_reset(&sound.pcm, wave_ram);
    sound.pcm_samples = 0;
    sound.pcm_buffer.data = NULL;
    sound.pcm_buffer.count = 0;
    sound.pcm_buffer.capacity = 0;
    sound.pcm.enable = 1;
    sound.pcm.channels[0].enable = 1;
    sound.pcm.channels[0].envelope = 0xff;
    sound.pcm.channels[0].pan = 0x11;
    sound.pcm.channels[0].address = 0;
    sound.pcm.channels[0].step = 0;

    /* At 494 board cycles exactly one RF5C68 sample is due. It must use the
       old 0x20 byte, just as the first bytewise pcm_memory_write did. */
    s32_board.sound_cycles = 494;
    if (!pcm_memory_map_page(0, rom_page)) {
        fprintf(stderr, "production map callback rejected aligned page\n");
        return 1;
    }
    if (sound.pcm_samples != 1 || sound.pcm_buffer.count != 2) {
        fprintf(stderr, "map callback failed to catch up old samples: samples=%llu values=%zu\n",
                (unsigned long long)sound.pcm_samples, sound.pcm_buffer.count);
        return 1;
    }
    if (sound.pcm_buffer.data[0] != -256 || sound.pcm_buffer.data[1] != -256) {
        fprintf(stderr, "pre-map sample used wrong page: %d,%d\n",
                sound.pcm_buffer.data[0], sound.pcm_buffer.data[1]);
        return 1;
    }
    if (s32_pcm_memory_read(&sound.pcm, 0) != 0x40) {
        fprintf(stderr, "new ROM page was not visible after catch-up\n");
        return 1;
    }
    free(sound.pcm_buffer.data);
    puts("PASS: production RF5C68 page map catches up the old wave page before aliasing ROM");
    return 0;
}
'''


def main() -> int:
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="pcm-page-timing-") as temp:
        temp = Path(temp)
        harness = temp / "test.c"
        binary = temp / "test"
        harness.write_text(HARNESS)
        command = [
            cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-ffunction-sections", "-fdata-sections",
            f"-I{ROOT / 'runtime/include'}", f"-I{ROOT}",
            str(harness), str(ROOT / "runtime/src/rf5c68.c"),
            "-Wl,--gc-sections", "-o", str(binary),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
