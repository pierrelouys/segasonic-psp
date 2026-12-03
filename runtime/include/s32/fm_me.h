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
#include "s32/rf5c68.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the ME with the two chips as they are now (a copy is made; the callbacks are not copied). There is no
   other way to make the samples on the PSP: when the ME cannot be had (no custom firmware, kcall.prx not writable,
   an unknown ME image, no answer in 1.5 s) the game stops with a message on stderr. */
void s32_fm_me_start(const s32_fm *first, const s32_fm *second);

/* The Z80 runs on the ME too (sound_cpu.c, with its chips' control side in sound_chips.c). The main core tells it what
   happens on the board, with the board time it happens at, and where the frame ends; it reports its interrupts to the
   V60. Call s32_fm_me_z80_ready once the board's side is set up (sound_cpu_attach). */
enum
{
	S32_Z80_EVENT_RESET_HELD,       /* the I/O chip's CNT2 holds the Z80 in reset */
	S32_Z80_EVENT_RESET_RELEASED,
	S32_Z80_EVENT_V60_IRQ           /* the V60 wrote the sound interrupt controller */
};
void s32_fm_me_z80_ready(const uint8_t *sound_rom);
void s32_z80_post(uint64_t time, int kind);             /* the main core's */
void s32_fm_me_run(uint64_t time);                      /* the main core's: the Z80 runs up to the frame's end */
int s32_z80_v60_irq_take(void);                         /* the main core's: 1 for each interrupt the Z80 raised for the V60 */
int s32_z80_peek(uint64_t *time);                       /* the ME's: the next board event */
int s32_z80_pop(void);                                  /* the ME's: it, taken (its kind) */
void s32_me_trace(int slot, uint32_t value);            /* the ME's: a progress word the CPU prints if the ME stops */
void s32_z80_irq_to_v60(void);                          /* the ME's */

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

/* The RF5C68 is made on the ME too, as a third ring beside the two YM3438's (chip number 2). Call before
   s32_fm_me_start: the ME's copy of the chip and its wave memory are made from 'source' (the CPU's chip stays a
   register file and wave memory for the Z80's reads). */
void s32_fm_me_set_pcm(const s32_pcm *source);

/* What the PCM chip does next, after the ME has made its samples up to number 'due'. Wave memory writes are
   gathered into runs (same 'due', next addresses) and posted before any other PCM event. */
void s32_pcm_me_write(uint32_t due, int offset, uint8_t data);
void s32_pcm_me_mem(uint32_t due, uint16_t address, uint8_t data);
/* the wave memory page dest_page shows the 256 bytes at rom_offset (a multiple of 256, under 4 MB) of the sound ROM */
void s32_pcm_me_map(uint32_t due, uint32_t dest_page, const uint8_t *rom_base, uint32_t rom_offset);
void s32_pcm_me_advance(uint32_t due);

/* The mix, on the ME: a job takes the three chips' samples (up to 'upto' of each: what the frames before have
   delivered), resamples them to the output rate and mixes them as play_frame did. The job's result is taken a
   frame later, so the CPU never waits for it. */
typedef struct s32_mix_job
{
	uint32_t upto[3];       /* samples of each chip the job may use (FM 0, FM 1, PCM) */
	int32_t fm_gain;        /* 15-bit gains */
	int32_t pcm_gain;
	uint32_t fm_step;       /* 16.16 chip samples a mixed one steps */
	uint32_t pcm_step;
	uint32_t limit;         /* at most this many mixed samples */
} s32_mix_job;

#define S32_MIX_MAX_SAMPLES 2400

void s32_mix_me_post(const s32_mix_job *job);
/* The job before the one just posted: its mixed samples (stereo int16) are copied to 'out' (S32_MIX_MAX_SAMPLES * 2)
   and their number returned; 0 when there is none yet (the first frame). */
uint32_t s32_mix_me_take(int16_t *out);

#ifdef __cplusplus
}
#endif

#endif
