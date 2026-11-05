#!/usr/bin/env python3
"""Guard the PSP half-rate YM3438 path against V23.1 pair-output regression."""
from pathlib import Path
import subprocess
import tempfile
import re

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''#include <stdint.h>
#include <stdio.h>
#include "s32/ym3438.h"
static uint32_t rng;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng; }
static void wr(s32_fm *c, unsigned a, unsigned v) {
    if (a & 0x100) { s32_fm_write(c, 2, (uint8_t)a); s32_fm_write(c, 3, (uint8_t)v); }
    else { s32_fm_write(c, 0, (uint8_t)a); s32_fm_write(c, 1, (uint8_t)v); }
}
int main(void) {
    s32_fm c = {0};
    static const unsigned slots[4]={0,8,4,12};
    s32_fm_init(&c);
    wr(&c,0x22,0x08);
    for(unsigned ch=0;ch<6;ch++) {
        unsigned local=ch%3, bank=(ch/3)*0x100;
        wr(&c,bank+0xb0+local,0x37);
        wr(&c,bank+0xb4+local,0xff);
        wr(&c,bank+0xa0+local,0x88);
        wr(&c,bank+0xa4+local,0x2d);
        for(unsigned op=0;op<4;op++) {
            unsigned a=bank+slots[op]+local;
            wr(&c,0x30+a,0x71+op*2);
            wr(&c,0x40+a,0x08+op*3);
            wr(&c,0x50+a,0x1f);
            wr(&c,0x60+a,0x85);
            wr(&c,0x70+a,0x06);
            wr(&c,0x80+a,0x27);
            wr(&c,0x90+a,0x00);
        }
    }
    /* Only OP4 (the carrier) is keyed on. The other three operators in every
       channel are released/silent while the channel remains audible. */
    for(unsigned ch=0;ch<6;ch++) {
        unsigned code=(ch/3)*4+(ch%3);
        wr(&c,0x28,0x80|code);
    }
    int32_t out[4]; uint64_t sum=0;
    const unsigned N=6000000;
    for(unsigned i=0;i<100000;i++) {
        s32_fm_generate_pair(&c,out);
        sum+=(uint32_t)out[0]+(uint32_t)out[1]+(uint32_t)out[2]+(uint32_t)out[3];
    }
    for(unsigned i=0;i<N;i++) {
        s32_fm_generate_pair(&c,out);
        sum+=(uint32_t)out[0]+(uint32_t)out[1]+(uint32_t)out[2]+(uint32_t)out[3];
    }
    printf("checksum=%llu\\n",(unsigned long long)sum);

    /* Also stress state transitions: SSG-EG can be enabled/disabled while an
       operator is releasing, and key masks change independently of channel use. */
    c = (s32_fm){0};
    s32_fm_init(&c);
    rng = 0x12345678u;
    uint64_t random_sum = 0;
    for (unsigned i = 0; i < 2000000; i++) {
        uint32_t r = rnd();
        if ((r & 7u) < 3u) {
            unsigned bank = (rnd() & 1u) ? 0x100u : 0u;
            unsigned ch = rnd() % 3u;
            unsigned reg;
            switch (rnd() % 9u) {
                case 0: reg = 0x30; break; case 1: reg = 0x40; break;
                case 2: reg = 0x50; break; case 3: reg = 0x60; break;
                case 4: reg = 0x70; break; case 5: reg = 0x80; break;
                case 6: reg = 0x90; break; case 7: reg = 0xb0; break;
                default: reg = 0xb4; break;
            }
            unsigned slot = (reg >= 0x30 && reg <= 0x90) ? (unsigned[]){0,8,4,12}[rnd() % 4u] : 0u;
            wr(&c, bank + reg + slot + ch, rnd() & 255u);
        }
        if ((r & 31u) == 5u) {
            unsigned code = (rnd() % 2u) * 4u + (rnd() % 3u);
            wr(&c, 0x28, (rnd() & 15u) << 4 | code);
        }
        s32_fm_generate_pair(&c, out);
        random_sum += (uint32_t)out[0] + (uint32_t)out[1] + (uint32_t)out[2] + (uint32_t)out[3];
    }
    printf("random_checksum=%llu\\n", (unsigned long long)random_sum);
    return 0;
}
'''
EXPECTED = "1274385433113006"
EXPECTED_RANDOM = "3072477832475795"
with tempfile.TemporaryDirectory(prefix="ym3438-pair-guard-") as tmp:
    src = Path(tmp) / "test.c"
    exe = Path(tmp) / "test"
    src.write_text(SOURCE)
    subprocess.run([
        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        f"-I{ROOT / 'runtime/include'}", str(src), str(ROOT / "runtime/src/ym3438.c"), "-o", str(exe)
    ], check=True)
    result = subprocess.check_output([str(exe)], text=True)
    actual = re.search(r"checksum=(\d+)", result)
    random_actual = re.search(r"random_checksum=(\d+)", result)
    if actual is None or actual.group(1) != EXPECTED:
        raise SystemExit(f"FAIL: pair output checksum {result.strip()}, expected {EXPECTED}")
    if random_actual is None or random_actual.group(1) != EXPECTED_RANDOM:
        raise SystemExit(f"FAIL: randomized pair output checksum {result.strip()}, expected {EXPECTED_RANDOM}")
print("PASS: 6,000,000 YM3438 half-rate pairs retain V23.1 carrier-only checksum; 2,000,000 randomized pair/state transitions retain V23.1 checksum")
