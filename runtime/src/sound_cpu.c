/**
 *    Name:        sound_cpu.c
 *    Description: runs the decompiled sound program on the board's time: the Z80's timing model
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    15-10-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    The sound program is C (src/sound/, tools/decompile_sound.py) and keeps the Z80's time itself: every
 *    basic block of the original starts with z80_block(cycles). The rules, the same tools/reference/sound
 *    keeps for MAME's Z80 so that the two compare sample for sample:
 *      - the Z80's time counts in board cycles (two a Z80 cycle) and moves on by each block's cycles
 *        (tools/z80/timing.py), the extra cycles of a condition's longer way, and 21 for every round of a
 *        block move but its last;
 *      - when a block starts, the YM3438 timers due by then run out, and an interrupt is taken if the
 *        line is up and the Z80 lets interrupts in (not right after an EI that ended the block before):
 *        13 cycles, then sound_irq(); after it returns the same is looked at again;
 *      - everything a block reads and writes happens at the time it starts;
 *      - the board runs the program whenever its time moves on (s32_board.time_passes): from its reset
 *        once the I/O chip lets the Z80 run, then the main loop again and again until the Z80's time is
 *        past the board's (the loop's top is where it waits, sound_symbols.txt's "loop" line); while the
 *        Z80 is held in reset, only the timers run.
 */
#include "sound.h"
#include "sound/support.h"
#include "sound/chips.h"
#include "sound/board.h"
#include "s32/video.h"
#ifdef __PSP__
#include "s32/fm_me.h"
#endif

#include <stdio.h>

#ifdef __PSP__
#define TRACE(slot, value) s32_me_trace((slot), (uint32_t)(value))
#else
#define TRACE(slot, value) ((void)0)
#endif

#define INTERRUPT_CYCLES 13

/* the sound program's ways in (sound_symbols.txt) */
void sound_reset(void);
void sound_irq(void);
void sound_main_loop(void);


static struct z80_state
{
	uint64_t clock;         /* where the next block starts */
	bool interrupts;        /* IFF1 */
	bool after_ei;          /* EI ended the block before */
	bool line;              /* the board's interrupt line to the Z80 */
	bool held;              /* in reset */
	bool running;           /* past the reset code: the main loop runs */
	uint32_t activity;      /* what a main loop pass can do that something else sees: a port write, a bus write, a block move */
	uint32_t blocks, loops; /* (diagnostic counters) */
} __attribute__((aligned(64))) z80 = { .held = true };    /* (on the PSP the ME's alone, on lines of its own) */

void z80_block(int cycles)
{
	z80.blocks++;
	TRACE(0, z80.blocks);
	TRACE(1, z80.clock);
	for (;;)
	{
		if (z80.clock >= sound_chips_next_timer)
			sound_chips_timers_due(z80.clock);
		if (!z80.interrupts || z80.after_ei || !z80.line)
			break;
		z80.interrupts = false;
		z80.clock += 2 * INTERRUPT_CYCLES;
		sound_irq();
	}
	z80.after_ei = false;
	SB.sound_cycles = z80.clock;
	z80.clock += 2 * (uint64_t)cycles;
}

void z80_cycles(int cycles)
{
	z80.clock += 2 * (uint64_t)cycles;
}

void interrupts_on(void)
{
	z80.interrupts = true;
}

void interrupts_on_after_block(void)
{
	z80.interrupts = true;
	z80.after_ei = true;
}

void interrupts_off(void)
{
	z80.interrupts = false;
}

uint8_t z80_read8(uint16_t address)
{
	TRACE(10, address);
	return s32_z80_read(address);
}

uint16_t z80_read16(uint16_t address)
{
	const uint8_t low = s32_z80_read(address);
	return (uint16_t)(low | s32_z80_read((uint16_t)(address + 1)) << 8);
}

void z80_write8(uint16_t address, uint8_t value)
{
	TRACE(11, address);
	z80.activity++;
	s32_z80_write(address, value);
}

void z80_write16(uint16_t address, uint16_t value)
{
	z80.activity++;
	s32_z80_write(address, (uint8_t)value);
	s32_z80_write((uint16_t)(address + 1), (uint8_t)(value >> 8));
}

uint8_t port_in(uint8_t port)
{
	return s32_z80_in(port);
}

void port_out(uint8_t port, uint8_t value)
{
	TRACE(8, port << 8 | value);
	z80.activity++;
	s32_z80_out(port, value);
}

void move_block(uint16_t source, uint16_t destination, uint16_t count, bool upward)
{
	const uint32_t rounds = count ? count : 0x10000;

	z80.activity++;

	for (uint32_t round = 0; round < rounds; round++)
	{
		s32_z80_write(destination, s32_z80_read(source));
		source = (uint16_t)(upward ? source + 1 : source - 1);
		destination = (uint16_t)(upward ? destination + 1 : destination - 1);
	}
	z80.clock += 2 * 21 * (uint64_t)(rounds - 1);
}

void sound_invalid_jump(uint32_t address)
{
	TRACE(12, address);
	if (SB.log)
	{
		char message[64];
		snprintf(message, sizeof(message), "sound program: a jump to %04X, past its table", (unsigned)address);
		SB.log(message);
	}
}

/* ---- idle main loop ---- */

/* A main loop pass that wrote nothing, with no command, no MIDI byte, no hold, no pending interrupt and no vibrato
   to step, changes only the vibrato voice cursor; until the next YM3438 timer (or the end of the board's slice)
   every pass after it is the same. */
static bool main_loop_quiet(void)
{
	if (z80.line || sound_cpu_hold != 0u || sound_command_group != 0u || midi_queue_count != 0u)
		return false;
	for (unsigned voice = 0; voice < 12; voice++)
		if (FM_VOICE(FM_VOICE_ADDRESS(voice))->vibrato_depth != 0u)
			return false;
	return true;
}

/* Skips whole passes of 'pass' Z80 cycles up to the next timer or 'until', leaving the last one to run for real */
static void skip_quiet_loops(uint64_t until, uint64_t pass)
{
	const uint64_t target = until < sound_chips_next_timer ? until : sound_chips_next_timer;
	uint64_t count;

	if (pass == 0 || target <= z80.clock + 2 * pass)
		return;
	{
		const uint64_t span = target - z80.clock;

		count = (span > 0x7fffffffu ? 0x7fffffffu : (uint32_t)span) / (uint32_t)pass - 1;    /* (32-bit divide: the ME has no 64-bit one) */
	}
	if (count == 0)
		return;
	z80.clock += count * pass;
	for (unsigned step = (unsigned)(count % 12u); step != 0; step--)
	{
		const uint16_t next = (uint16_t)(vibrato_voice + 0x12u);

		vibrato_voice = (uint8_t)next == 0x68u ? (uint16_t)FM_VOICE_ADDRESS(0) : next;
	}
	z80.loops += (uint32_t)count;
}

/* ---- the board's side ---- */

/* The board calls this on every event of its own, and on most the Z80 has nothing to run (its clock is already past
   the board's): those calls do nothing, and must not cost a read of the system clock for the timing marks either. */
static void on_time_passes(uint64_t until)
{
	TRACE(6, z80.held | z80.running << 1 | z80.line << 2 | z80.interrupts << 3);
	if (z80.held)
	{
		TRACE(5, 3);
		sound_chips_timers_due(until);
		if (z80.clock < until)
			z80.clock = until;
		return;
	}
	if (z80.running && z80.clock >= until)
		return;
	if (!z80.running)
	{
		z80.running = true;
		TRACE(5, 4);
		sound_reset();
		TRACE(5, 5);
	}
	TRACE(5, 6);
	while (z80.clock < until)
	{
		const uint64_t start = z80.clock;
		const uint32_t activity = z80.activity;

		z80.loops++;
		TRACE(7, z80.loops);
		sound_main_loop();
		if (activity == z80.activity && z80.clock > start && main_loop_quiet())
			skip_quiet_loops(until, z80.clock - start);
	}
}

void sound_cpu_profile_read_reset(uint64_t *blocks, uint64_t *main_loops)
{
#ifndef __PSP__
	if (blocks)
		*blocks = z80.blocks;
	if (main_loops)
		*main_loops = z80.loops;
	z80.blocks = z80.loops = 0;
#else
	if (blocks)
		*blocks = 0;    /* (the ME's) */
	if (main_loops)
		*main_loops = 0;
#endif
}

static void on_sound_irq(bool asserted, uint8_t vector)
{
	(void)vector;    /* interrupt mode 1: always 0038 */
	z80.line = asserted;
}

static void on_sound_reset(bool held)
{
	if (held)
	{
		z80.running = false;
		z80.interrupts = false;
		z80.after_ei = false;
	}
	z80.held = held;
}

#ifdef __PSP__
/* On the ME: the Z80 up to 'time', the board's events (the I/O chip's reset line, the V60's interrupt) at their times */
void sound_me_run(uint64_t time)
{
	uint64_t at;

	TRACE(5, 1);
	TRACE(2, time);
	while (s32_z80_peek(&at) && at <= time)
	{
		TRACE(5, 2);
		on_time_passes(at);
		TRACE(3, 1);
		switch (s32_z80_pop())
		{
			case S32_Z80_EVENT_RESET_HELD:
				on_sound_reset(true);
				break;
			case S32_Z80_EVENT_RESET_RELEASED:
				on_sound_reset(false);
				break;
			default:
				s32_sound_signal_irq(S32_SOUND_IRQ_V60);
				break;
		}
	}
	TRACE(5, 7);
	on_time_passes(time);
	TRACE(5, 8);
	sound_chips_me_frame(time);
	TRACE(5, 9);
}

/* The main core's side: what the Z80 raised for the V60 goes in at the board's next event, and the board's events go
   to the ME with their times */
static void cpu_time_passes(uint64_t until)
{
	(void)until;
	while (s32_z80_v60_irq_take())
		s32_signal_irq(S32_IRQ_SOUND);
}

static void cpu_sound_reset(bool held)
{
	s32_z80_post(s32_board.cycles, held ? S32_Z80_EVENT_RESET_HELD : S32_Z80_EVENT_RESET_RELEASED);
}

/* Hooks the sound program to the board; s32_board.sound_rom and the chips (sound_chips_attach) have to be set */
void sound_cpu_attach(void)
{
	z80.clock = s32_board.cycles;
	SB.sound_rom = s32_board.sound_rom;
	SB.shared_ram = S32_SHARED_RAM;
	SB.sound_irq_changed = on_sound_irq;
	SB.log = NULL;
	s32_board.time_passes = cpu_time_passes;
	s32_board.sound_reset_changed = cpu_sound_reset;
	s32_fm_me_z80_ready(s32_board.sound_rom);
}
#else
/* Hooks the sound program to the board; s32_board.sound_rom and the chips have to be set */
void sound_cpu_attach(void)
{
	z80.clock = s32_board.cycles;
	s32_board.time_passes = on_time_passes;
	s32_board.sound_irq_changed = on_sound_irq;
	s32_board.sound_reset_changed = on_sound_reset;
}
#endif
