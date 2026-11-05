#!/usr/bin/env python3
"""Prove the YM3438 envelope cutoff is exactly silent over all phase values."""
from __future__ import annotations

from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main() -> None:
    harness = r'''#include <stdint.h>
#include <stdio.h>
#include "s32/ym3438.h"
#include "RUNTIME_YM3438_C"
int main(void)
{
    unsigned checked = 0;
    for (uint32_t envelope = 0x340; envelope <= 0x3ff; envelope++)
        for (uint32_t phase = 0; phase < 1024; phase++)
        {
            const uint32_t sine = sine_attenuation(phase);
            const uint32_t volume = attenuation_to_volume((sine & 0x7fff) + (envelope << 2));
            if (volume != 0)
            {
                fprintf(stderr, "nonzero output at envelope=%03x phase=%03x: %u\\n",
                    (unsigned)envelope, (unsigned)phase, (unsigned)volume);
                return 1;
            }
            checked++;
        }
    /* The boundary is useful: the immediately preceding envelope still has at
       least one audible phase, so the fast path does not cut off an audible step. */
    unsigned below_nonzero = 0;
    for (uint32_t phase = 0; phase < 1024; phase++)
    {
        const uint32_t sine = sine_attenuation(phase);
        below_nonzero += attenuation_to_volume((sine & 0x7fff) + (0x33fu << 2)) != 0;
    }
    if (!below_nonzero) return 2;
    printf("PASS: %u phase/envelope combinations are exactly silent; 0x33f remains audible at %u phases\\n",
        checked, below_nonzero);
    return 0;
}
'''.replace('RUNTIME_YM3438_C', str(ROOT / 'runtime/src/ym3438.c'))
    with tempfile.TemporaryDirectory(prefix="ym3438-quiet-") as tmp:
        c_file = Path(tmp) / "test.c"
        exe = Path(tmp) / "test"
        c_file.write_text(harness)
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'runtime/include'}", str(c_file), "-o", str(exe)
        ], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
