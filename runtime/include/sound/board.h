/**
 *    Name:        board.h
 *    Description: the sound board's own state: what the Z80's side of the board reads and writes
 *    Version:     0.1.0
 *    Created:     03-12-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    On the PSP the Z80 runs on the Media Engine, whose data cache is not coherent with the main core's. Its state
 *    (the bank, the interrupt controller, the chips' entry points, the sound ROM and the shared RAM's alias) is a
 *    block of its own on lines of its own (SB): the main core sets it before the Z80 runs and never touches it
 *    again. Everywhere else SB is the board (s32_board) itself.
 */
#ifndef SOUND_BOARD_H
#define SOUND_BOARD_H

#include "s32/machine.h"

#ifdef __PSP__
typedef struct sound_board
{
	const uint8_t *sound_rom;
	uint8_t *shared_ram;                            /* the uncached alias (S32_SHARED_RAM) */
	uint64_t sound_cycles;                          /* when the Z80's reads and writes happen (board cycles) */
	s32_sound_chips chips;
	void (*sound_irq_changed)(bool asserted, uint8_t vector);
	void (*log)(const char *message);
	uint16_t sound_bank;
	uint8_t sound_irq_control[4];
	uint8_t sound_irq_input;
	uint8_t sound_spare;
	uint32_t pcm_pages_mapped;
} __attribute__((aligned(64))) sound_board;

extern sound_board s32_sound_board;
#define SB s32_sound_board
#define SOUND_RAM_BASE (s32_sound_board.shared_ram)
#define SOUND_ROM_BASE (s32_sound_board.sound_rom)
#else
#define SB s32_board
#define SOUND_RAM_BASE (s32_board.shared_ram)
#define SOUND_ROM_BASE (s32_board.sound_rom)
#endif

#endif
