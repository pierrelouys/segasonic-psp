#!/usr/bin/env python3
"""Differential test for the PSP GE row-snapshot copy helper."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "ports/sdl2/main.c").read_text()
sig = "static void psp_gu_snapshot_sprite_row("
start = source.index(sig)
brace = source.index("{", start)
depth = 0
for i in range(brace, len(source)):
    if source[i] == "{": depth += 1
    elif source[i] == "}":
        depth -= 1
        if depth == 0:
            helper = source[start:i + 1]
            break
else:
    raise AssertionError("unterminated snapshot helper")

harness = r'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t rng = 0x7a61c39du;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
'''
main = r'''
int main(void) {
    uint16_t source[416], fast[416], reference[416];
    for (unsigned test = 0; test < 200000; test++) {
        for (unsigned x = 0; x < 416; x++) {
            source[x] = (uint16_t)rnd();
            fast[x] = reference[x] = (uint16_t)rnd();
        }
        const int left = (int)(rnd() % 416u);
        const int right = left + (int)(rnd() % (416u - (unsigned)left));
        const bool flip = (rnd() & 1u) != 0;
        const int source_x = flip ? right : left;
        psp_gu_snapshot_sprite_row(fast, source, left, right, source_x, flip);
        if (flip) {
            int sx = source_x;
            for (int x = left; x <= right; x++, sx--) reference[x] = source[sx];
        } else {
            for (int x = left; x <= right; x++) reference[x] = source[x];
        }
        assert(memcmp(fast, reference, sizeof(fast)) == 0);
    }
    puts("PASS: 200,000 forward/reversed PSP sprite snapshot row copies");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="psp-sprite-snapshot-") as tmp:
    c = Path(tmp) / "test.c"
    exe = Path(tmp) / "test"
    c.write_text(harness + "\n" + helper + "\n" + main)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
