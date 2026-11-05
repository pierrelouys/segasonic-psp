#!/usr/bin/env python3
"""Compile the production Z80 block and check the timer-deadline call gate."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "runtime/src/sound_cpu.c").read_text()
START = "void z80_block(int cycles)\n{"
END = "\nvoid z80_cycles(int cycles)"
if START not in SOURCE or END not in SOURCE:
    raise SystemExit("could not locate production z80_block")
block = SOURCE[SOURCE.index(START):SOURCE.index(END, SOURCE.index(START))]

harness = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define INTERRUPT_CYCLES 13
struct { uint64_t sound_cycles; } s32_board;
static struct {
    uint64_t clock;
    bool interrupts, after_ei, line, held, running;
} z80 = { 0, false, false, false, true, false };
uint64_t sound_chips_next_timer = UINT64_MAX;
static unsigned timer_calls;
void sound_chips_timers_due(uint64_t time) {
    ++timer_calls;
    if (time != z80.clock) abort();
    sound_chips_next_timer = UINT64_MAX;
}
void sound_irq(void) {}
'''
main = r'''
int main(void) {
    /* Ordinary blocks must not enter the timer handler. */
    for (unsigned i = 0; i < 10000; ++i) z80_block(5);
    if (timer_calls != 0 || z80.clock != 100000 || s32_board.sound_cycles != 99990) return 1;

    /* A deadline is checked at the start of a block, including equality. */
    sound_chips_next_timer = z80.clock + 10;
    z80_block(5); /* clock 100000 -> 100010, still before deadline */
    if (timer_calls != 0 || z80.clock != 100010) return 2;
    z80_block(5); /* starts exactly at deadline */
    if (timer_calls != 1 || z80.clock != 100020 || s32_board.sound_cycles != 100010) return 3;

    /* Once the handler moves the deadline away, ordinary blocks are gated again. */
    for (unsigned i = 0; i < 10000; ++i) z80_block(5);
    if (timer_calls != 1 || z80.clock != 200020) return 4;
    puts("PASS: 20,002 production Z80 blocks skip the timer handler except at deadline; boundary and clock semantics exact");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="z80-timer-gate-") as tmp:
    c = Path(tmp) / "test.c"
    exe = Path(tmp) / "test"
    c.write_text(harness + block + main)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
