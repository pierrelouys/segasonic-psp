/**
 *    Name:        chips.h
 *    Description: the sound board's chips and the Z80 program on the board's time (sound_chips.c, sound_cpu.c)
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    13-10-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    A port sets s32_board.sound_rom, calls sound_chips_attach() and sound_cpu_attach(), and at the end of
 *    every frame sound_chips_end_frame() with the board's time: the frame's samples are then there to
 *    play, each chip at its own rate (a YM3438 every 288 board cycles, the RF5C68 every 384 x 16107950 /
 *    12500000).
 */
#ifndef SOUND_CHIPS_H
#define SOUND_CHIPS_H

#include "s32/machine.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The two YM3438 and the RF5C68 on s32_board.chips */
void sound_chips_attach(void);

/* The decompiled sound program on the board's time (sound_cpu.c) */
void sound_cpu_attach(void);
/* PSP diagnostic counters, read and reset once per reporting window. */
void sound_cpu_profile_read_reset(uint64_t *blocks, uint64_t *main_loops);
void sound_pcm_page_profile_read_reset(uint32_t *rom_mapped_pages);

/* The YM3438 timers due by 'time' run out (sound_cpu.c calls it where a block starts) */
typedef struct sound_timer_line
{
	uint64_t value;
	char pad[56];    /* a line of its own: on the PSP the ME writes it */
} __attribute__((aligned(64))) sound_timer_line;
extern sound_timer_line sound_chips_timer_line;
#define sound_chips_next_timer (sound_chips_timer_line.value)
void sound_chips_timers_due(uint64_t time);

/* The frame ends at 'time': the samples that start before it are the frame's */
void sound_chips_end_frame(uint64_t time);
#if defined(S32_FM_ME) || defined(__PSP__)
/* On the ME, after the Z80 has run to 'time': the chips' samples up to it are asked for (sound_chips_end_frame's part there) */
void sound_chips_me_frame(uint64_t time);
/* On the ME: the Z80's board time up to 'time', the I/O chip's and the V60's events in their places (sound_cpu.c) */
void sound_me_run(uint64_t time);
/* the samples of each chip (FM 0, FM 1, PCM) the frame before delivered: what the next mix job may use */
void sound_chips_mix_ends(uint32_t upto[3]);
#endif

/* The frame's samples of chip 0 or 1 (YM3438) or 2 (RF5C68), left and right interleaved */
const int32_t *sound_chips_frame_samples(int chip, size_t *count);

/* FNV-1a hashes, as tools/reference/s32ref writes them: the frame's samples of the three chips, and
   the sound board's memories (the shared RAM but the Z80's stack, FE00-FEFF, and the wave memory) */
uint64_t sound_chips_frame_hash(void);
uint64_t sound_board_state_hash(void);

#ifdef __cplusplus
}
#endif

#endif
