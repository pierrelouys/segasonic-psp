/**
 *    Name:        fm_me.h
 *    Description: the two YM3438's samples made on the PSP's Media Engine (runtime/src/fm_me.c)
 *    Version:     0.1.0
 *    Created:     22-11-2026
 *    Modified:    22-11-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    The chip is in two halves. The CPU keeps one s32_fm for what the Z80 can see (its registers, status,
 *    timers and busy flag: sound_chips.c) and does not clock it. The ME has a second copy of each chip, made
 *    from the first at the start, and makes the samples: sound_chips.c posts every write to the chip and every
 *    timer that runs out, each with the number of samples the chip has to have made before it, and the ME does
 *    exactly what the CPU did before (the same ym3438.c, the same groups of four, two or one), so the samples
 *    are the same ones. The ME writes them into a ring; the CPU takes a frame's worth from it a frame later.
 *
 *    Sample numbers are the chip's own count (low 32 bits: a ring's size divides 2^32, and every comparison is
 *    of differences). Every call is for the game's thread only.
 */
#ifndef S32_FM_ME_H
#define S32_FM_ME_H

#include "s32/ym3438.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the ME with the two chips as they are now (a copy is made; the callbacks are not copied). There is no
   other way to make the samples on the PSP: when the ME cannot be had (no custom firmware, kcall.prx not writable,
   an unknown ME image, no answer in 1.5 s) the game stops with a message on stderr. */
void s32_fm_me_start(const s32_fm *first, const s32_fm *second);

/* The ME is told to stop (the game ends) */
void s32_fm_me_stop(void);

/* What the chip does next, after the ME has made its samples up to number 'due' in 'mode' (s32_fm_half_rate, 0-2).
   The ME not taking events for 250 ms stops the game with a message. */
void s32_fm_me_write(int chip, uint32_t due, int mode, int offset, uint8_t data);
void s32_fm_me_timer(int chip, uint32_t due, int mode, int timer);
void s32_fm_me_advance(int chip, uint32_t due, int mode);

/* Waits until the ME has made the chip's samples before number 'upto' (not in 250 ms: the game stops with a message) */
void s32_fm_me_wait(int chip, uint32_t upto);

/* 'count' samples (left and right: two values each) from number 'first' on, which s32_fm_me_wait has said are
   there; they are then the ME's to write over */
void s32_fm_me_read(int chip, uint32_t first, uint32_t count, int32_t *out);

#ifdef __cplusplus
}
#endif

#endif
