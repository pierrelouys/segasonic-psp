#!/usr/bin/env python3
"""Guard exact single-sample YM3438 terminal RELEASE fast path."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''#include <stdint.h>
#include <stdio.h>
#include "s32/ym3438.h"
static void wr(s32_fm *c, unsigned a, unsigned v) {
    if (a & 0x100) { s32_fm_write(c, 2, (uint8_t)a); s32_fm_write(c, 3, (uint8_t)v); }
    else { s32_fm_write(c, 0, (uint8_t)a); s32_fm_write(c, 1, (uint8_t)v); }
}
int main(void) {
    s32_fm c = {0};
    static const unsigned slots[4] = {0, 8, 4, 12};
    s32_fm_init(&c);
    for (unsigned ch = 0; ch < 6; ch++) {
        const unsigned local = ch % 3, bank = (ch / 3) * 0x100;
        wr(&c, bank + 0xb0 + local, 0x07);
        wr(&c, bank + 0xb4 + local, 0xc0);
        wr(&c, bank + 0xa0 + local, 0x88);
        wr(&c, bank + 0xa4 + local, 0x2d);
        for (unsigned op = 0; op < 4; op++) {
            const unsigned a = bank + slots[op] + local;
            wr(&c, 0x30 + a, 0x01); wr(&c, 0x40 + a, 0);
            wr(&c, 0x50 + a, 0x1f); wr(&c, 0x60 + a, 0);
            wr(&c, 0x70 + a, 0); wr(&c, 0x80 + a, 0x0f); wr(&c, 0x90 + a, 0);
        }
        wr(&c, 0x28, 0xf0 | ((ch / 3) * 4 + local));
    }
    int32_t out[2];
    uint64_t sum = 0;
    for (unsigned i = 0; i < 10000; i++) { s32_fm_generate(&c, out); sum += (uint32_t)out[0] + (uint32_t)out[1]; }
    for (unsigned ch = 0; ch < 6; ch++)
        wr(&c, 0x28, 0x80 | ((ch / 3) * 4 + ch % 3)); /* OP4 stays keyed */
    for (unsigned i = 0; i < 20000; i++) { s32_fm_generate(&c, out); sum += (uint32_t)out[0] + (uint32_t)out[1]; }
    for (unsigned i = 0; i < 6000000; i++) { s32_fm_generate(&c, out); sum += (uint32_t)out[0] + (uint32_t)out[1]; }
    printf("checksum=%llu\\n", (unsigned long long)sum);
    return 0;
}
'''
EXPECTED = "12966617252889722"
with tempfile.TemporaryDirectory(prefix="ym3438-terminal-release-") as tmp:
    c = Path(tmp) / "test.c"
    exe = Path(tmp) / "test"
    c.write_text(SOURCE)
    subprocess.run([
        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        f"-I{ROOT / 'runtime/include'}", str(c), str(ROOT / "runtime/src/ym3438.c"), "-o", str(exe)
    ], check=True)
    output = subprocess.check_output([str(exe)], text=True)
    match = re.search(r"checksum=(\d+)", output)
    if match is None or match.group(1) != EXPECTED:
        raise SystemExit(f"FAIL: terminal-release samples differ: {output.strip()}")
print("PASS: 6,000,000 single-sample FM clocks preserve V24 terminal-release checksum with three released operators/channel")
