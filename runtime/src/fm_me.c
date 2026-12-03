/**
 *    Name:        fm_me.c
 *    Description: the two YM3438's samples made on the PSP's Media Engine
 *    Version:     0.1.0
 *    Created:     22-11-2026
 *    Modified:    22-11-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    Uses third_party/me-core-mapper (the custom ME core, MIT: its LICENSE.md), which needs a custom firmware:
 *    it loads a small kernel module (kcall.prx, written beside EBOOT.PBP) and resets the ME to run
 *    meLibOnProcess below. See README.md ("FM on the Media Engine") for the design; the header says what the two halves are.
 *
 *    What the ME may do (the two cores' data caches are not coherent, and the ME has no heap of its own):
 *      - it runs ym3438.c, which keeps no state outside its s32_fm and reads only constant tables;
 *      - its chips (g_state) are written by the CPU before the ME starts and by the ME alone after, each on
 *        lines of its own;
 *      - what the cores share is read and written through the uncached alias (the control words and the event
 *        rings: the CPU writes, the ME reads), except the sample rings: the ME writes those cached and writes
 *        the lines back before it says they are made, the CPU invalidates before it reads and never writes them;
 *      - it calls nothing of libc (fm_me.c and ym3438.c are built with -fno-tree-loop-distribute-patterns so
 *        that the compiler adds no memcpy and memset of its own).
 */
#ifndef __PSP__
#error "fm_me.c is the PSP's: the Media Engine is there only"
#endif

#include "s32/fm_me.h"
#include "s32/rf5c68.h"
#include "s32/side_fill.h"

#include <stdbool.h>

#include <pspkernel.h>
#include <psputils.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <me-core-mapper/me-core.h>    /* defines the ME's entry code: this is the one file that includes it */

#define ME_MAGIC            0xF3D1C0DEu
#define ME_EVENTS           2048u       /* what a chip's event ring holds (8 bytes each); a power of two */
#define ME_SAMPLES          4096u       /* what a chip's sample ring holds (8 bytes each); a power of two */
#define ME_START_US         1500000u    /* the ME has this long to answer after its reset */
#define ME_WAIT_US          250000u     /* and this long to catch up when the game waits for it */
#define ME_STOP_US          200000u

#define KIND_WRITE          0u
#define KIND_TIMER          1u
#define KIND_ADVANCE        2u
#define KIND_PCM_REG        3u          /* PCM events: kind << 28 | offset << 8 | data */
#define KIND_PCM_MEM        4u          /* a run of wave memory writes: kind << 28 | (count - 1) << 16 | address, then the bytes
                                           in ceil(count / 8) more slots (each two words, little endian) */
#define KIND_PCM_MAP        5u          /* a page of the sound ROM into the wave memory: kind << 28 | page << 14 | ROM page */
#define ME_CHIPS            3           /* the two YM3438 and the RF5C68 */
#define ME_MIX_JOBS         4u
#define ME_MIX_MAX          S32_MIX_MAX_SAMPLES

#define UNCACHED(pointer)   ((uintptr_t)(pointer) | 0x40000000u)

/* One chip's two rings. head, tail, produced and consumed are the only words either core writes to a ring besides
   its payload; each is written by one core. An event is two words: the number of samples the chip must have made
   (the ME makes them first), and kind << 28 | mode << 24 | offset << 8 | data (a timer's number in bit 0). */
typedef struct me_ring
{
	volatile uint32_t head;                 /* the CPU: events posted */
	volatile uint32_t tail;                 /* the ME: events done */
	volatile uint32_t produced;             /* the ME: samples made, and written back to memory */
	volatile uint32_t consumed;             /* the ME's mix: samples it has done with */
	uint32_t unused[12];                    /* (the samples start on a cache line) */
	volatile uint32_t events[ME_EVENTS * 2];
	int32_t samples[ME_SAMPLES * 2];        /* left, right */
} __attribute__((aligned(64))) me_ring;

typedef struct me_shared
{
	volatile uint32_t magic;                /* the ME: its worker runs */
	volatile uint32_t stop;                 /* the CPU: leave */
	volatile uint32_t stopped;              /* the ME: left */
	volatile uint32_t beat;                 /* the ME: counts its idle rounds (it is alive while this moves) */
	volatile uint32_t stage;                /* the ME: 1 idle, 2 took an event, 3 making samples, 4 writing them back,
	                                           5 waiting for room in the ring, 6 applying the event, 7 mixing */
	volatile uint32_t rom;                  /* the CPU: where the sound ROM is (for the pages the wave memory shows) */
	volatile uint32_t mix_head;             /* the CPU: mix jobs posted */
	volatile uint32_t mix_tail;             /* the ME: mix jobs done */
	volatile uint32_t side_head;            /* the CPU: side fill jobs posted (the wide picture's hidden cells) */
	volatile uint32_t side_tail;            /* the ME: side fill jobs done */
	uint32_t unused[6];
	volatile s32_mix_job jobs[ME_MIX_JOBS]; /* (both cores reach these and the next only through the uncached alias) */
	volatile uint32_t mix_made[ME_MIX_JOBS];/* the ME: mixed samples of a job */
	uint32_t unused2[12];
	me_ring ring[ME_CHIPS];
	int16_t mix_out[ME_MIX_JOBS][ME_MIX_MAX * 2];   /* the ME writes these cached and writes them back; the CPU reads */
} __attribute__((aligned(64))) me_shared;

/* The ME's own chip, and where it is: one line-aligned block each, so that no line the ME writes back holds
   anything of the CPU's */
typedef struct me_state
{
	s32_fm chip;
	uint32_t samples;                       /* made so far */
	uint32_t cursor;                        /* the next event */
	uint32_t active;                        /* it has been read: its samples are being made */
	uint32_t due;
	uint32_t word;
} __attribute__((aligned(64))) me_state;

/* The ME's RF5C68 and its wave memory, on lines of their own */
typedef struct me_pcm_state
{
	s32_pcm chip;
	uint32_t samples;
	uint32_t cursor;
	uint32_t active;
	uint32_t due;
	uint32_t word;
} __attribute__((aligned(64))) me_pcm_state;

/* Where the mix is in each chip's samples (16.16, from the first sample on) */
typedef struct me_mix_state
{
	uint64_t pos[3];
} __attribute__((aligned(64))) me_mix_state;

static me_shared g_shared;
static me_state g_state[2];
static me_pcm_state g_pcm;
static uint8_t g_pcm_memory[S32_PCM_MEMORY_SIZE] __attribute__((aligned(64)));
static me_mix_state g_mix;

/* The side fill (runtime/src/side_fill.c): two jobs and their results, which the CPU writes and reads cached and
   writes back and invalidates by range (the ME the other way round); the counts are in g_shared (uncached) */
static s32_side_job g_side_job[2];
static s32_side_result g_side_result[2];
static s32_side_result g_side_last;
static uint32_t g_side_taken;

/* Where the ME works from. The seeds above (the chips, the wave memory) are the CPU's, made before the ME starts. The
   ME's stack is in its own eDRAM (the core's entry code puts $sp at its top: 0x80200000 or 0x80400000 by model), which
   the CPU and the GE do not share, and meLibOnProcess never returns: what it holds as locals stays there. So it keeps
   its chips, wave memory and mix position as locals, copied once from the seeds, and reads and writes them there and
   not through its cache from the main RAM that the CPU and the GE are busy with. The CPU does not touch them after
   the start. These pointers are the ME's alone and have a line of their own, so that a line the ME writes back holds
   nothing of the CPU's. */
typedef struct me_local
{
	me_state *state;                        /* two */
	me_pcm_state *pcm;
	uint8_t *pcm_memory;
	me_mix_state *mix;
} __attribute__((aligned(64))) me_local;

static me_local g_local;

static void me_copy(void *to, const void *from, uint32_t bytes)    /* both 4-aligned, bytes a multiple of 4 */
{
	uint32_t *out = (uint32_t *)to;
	const uint32_t *in = (const uint32_t *)from;

	for (bytes >>= 2; bytes; bytes--)
		*out++ = *in++;
}

/* On the ME, before it answers: the seeds copied into the eDRAM buffers, and the pointers into them */
static void me_local_init(me_state *state, me_pcm_state *pcm, uint8_t *pcm_memory, me_mix_state *mix)
{
	uint32_t page;

	me_copy(state, g_state, sizeof(g_state));
	me_copy(pcm, &g_pcm, sizeof(g_pcm));
	me_copy(pcm_memory, g_pcm_memory, S32_PCM_MEMORY_SIZE);
	me_copy(mix, &g_mix, sizeof(g_mix));

	/* the chip's wave memory, and the pages of it that show it, are the copy's now; a page that shows the ROM still does */
	pcm->chip.memory = pcm_memory;
	for (page = 0; page < S32_PCM_PAGE_COUNT; page++)
	{
		const uint8_t *shown = pcm->chip.pages[page];

		if (shown >= g_pcm_memory && shown < g_pcm_memory + S32_PCM_MEMORY_SIZE)
			pcm->chip.pages[page] = pcm_memory + (shown - g_pcm_memory);
	}
	g_local.state = state;
	g_local.pcm = pcm;
	g_local.pcm_memory = pcm_memory;
	g_local.mix = mix;
}

/* The CPU's and the ME's way to g_shared. Set before the ME starts; the ME reads them once. */
static volatile me_shared *g_uncached;
static me_shared *g_cached;

/* The CPU's alone */
static int g_started;
static uint32_t g_head[ME_CHIPS];
static uint32_t g_mix_taken;

/* ------------------------------------------------------------------------ the ME's side */

static void me_halt(volatile me_shared *shared)
{
	meLibSync();
	shared->stopped = 1;
	meLibSync();
	meLibHalt();
	for (;;)
		meLibDelayPipeline();
}

/* A range of the ME's cache to memory, taken out to whole lines (meLibDcacheWritebackRange does not) */
static void me_writeback(const void *start, uint32_t bytes)
{
	const uint32_t from = (uint32_t)(uintptr_t)start & ~63u;
	const uint32_t to = ((uint32_t)(uintptr_t)start + bytes + 63u) & ~63u;

	meLibDcacheWritebackRange(from, to - from);
}

/* Samples from number 'from' up to 'until' are in the ring: to memory first, and then the CPU may have them */
static void me_publish(me_ring *ring, volatile me_ring *uncached, uint32_t from, uint32_t until)
{
	const uint32_t count = until - from;
	const uint32_t first = from & (ME_SAMPLES - 1);

	if (count == 0)
		return;
	if (first + count <= ME_SAMPLES)
		me_writeback(&ring->samples[first * 2], count * 8);
	else
	{
		me_writeback(&ring->samples[first * 2], (ME_SAMPLES - first) * 8);
		me_writeback(&ring->samples[0], (first + count - ME_SAMPLES) * 8);
	}
	meLibSync();
	uncached->produced = until;
	meLibSync();
}

/* The chip's samples up to number 'due' (exclusive), in the groups the CPU made them in: sound_chips.c's
   fm_generate_to, sample for sample. It never waits: with the ring full it writes back what it has made and returns 0, to
   be called again for the same 'due' (the Z80's clock runs far ahead of the picture's while the sound program starts,
   so an event can be many frames of samples away, and the other chip must not wait behind this one). 1: made. */
static uint32_t me_make(me_state *state, me_ring *ring, volatile me_ring *uncached, volatile me_shared *shared,
	uint32_t due, uint32_t mode)
{
	const uint32_t started = state->samples;

	shared->stage = 3;
	while ((int32_t)(due - state->samples) > 0)
	{
		const uint32_t remaining = due - state->samples;
		int32_t out[8];
		uint32_t count;
		uint32_t index;

		if (mode >= 2 && remaining >= 4)
			count = 4;
		else if (mode >= 1 && remaining >= 2)
			count = 2;
		else
			count = 1;

		/* room in the ring first: a group made cannot be thrown away */
		if ((uint32_t)(state->samples + count - uncached->consumed) > ME_SAMPLES)
		{
			shared->stage = 5;
			me_publish(ring, uncached, started, state->samples);
			return 0;
		}
		if (count == 4)
			s32_fm_generate_quad(&state->chip, out);
		else if (count == 2)
			s32_fm_generate_pair(&state->chip, out);
		else
			s32_fm_generate(&state->chip, out);
		for (index = 0; index < count; index++)
		{
			int32_t *slot = &ring->samples[((state->samples + index) & (ME_SAMPLES - 1)) * 2];

			slot[0] = out[index * 2];
			slot[1] = out[index * 2 + 1];
		}
		state->samples += count;
	}
	shared->stage = 4;
	me_publish(ring, uncached, started, state->samples);
	return 1;
}

/* The events the CPU has posted to one chip, as far as the ring allows. 1 when one was done. */
static uint32_t me_service(int chip, volatile me_shared *shared, me_shared *cached)
{
	me_state *state = &g_local.state[chip];
	volatile me_ring *uncached = &shared->ring[chip];
	me_ring *ring = &cached->ring[chip];
	uint32_t worked = 0;

	for (;;)
	{
		uint32_t kind;

		if (!state->active)
		{
			const volatile uint32_t *event;

			if (uncached->head == state->cursor)
				break;
			event = &uncached->events[(state->cursor & (ME_EVENTS - 1)) * 2];
			state->due = event[0];
			state->word = event[1];
			state->active = 1;
		}
		shared->stage = 2;
		if (!me_make(state, ring, uncached, shared, state->due, (state->word >> 24) & 15u))
			break;
		shared->stage = 6;
		kind = state->word >> 28;
		if (kind == KIND_WRITE)
			s32_fm_write(&state->chip, (int)((state->word >> 8) & 3u), (uint8_t)state->word);
		else if (kind == KIND_TIMER)
			s32_fm_timer_expired(&state->chip, (int)(state->word & 1u));
		state->active = 0;
		state->cursor++;
		uncached->tail = state->cursor;
		worked = 1;
	}
	return worked;
}

/* A byte into the ME's wave memory: a page that shows the sound ROM is copied to its own memory first, as
   s32_pcm_memory_write does (no libc here) */
static void pcm_store(s32_pcm *chip, uint32_t address, uint8_t data)
{
	const uint32_t page = address >> 8;
	uint8_t *backing = chip->memory + page * S32_PCM_PAGE_SIZE;

	if (chip->pages[page] != backing)
	{
		const uint8_t *source = chip->pages[page];
		uint32_t index;

		for (index = 0; index < S32_PCM_PAGE_SIZE; index++)
			backing[index] = source[index];
		chip->pages[page] = backing;
	}
	backing[address & 0xff] = data;
}

/* The PCM's samples up to number 'due': one at a time, as the CPU did. 0 when the ring is full (as me_make) */
static uint32_t me_make_pcm(me_pcm_state *state, me_ring *ring, volatile me_ring *uncached, volatile me_shared *shared,
	uint32_t due)
{
	const uint32_t started = state->samples;

	shared->stage = 3;
	while ((int32_t)(due - state->samples) > 0)
	{
		int32_t out[2];
		int32_t *slot;

		if ((uint32_t)(state->samples + 1 - uncached->consumed) > ME_SAMPLES)
		{
			shared->stage = 5;
			me_publish(ring, uncached, started, state->samples);
			return 0;
		}
		s32_pcm_generate(&state->chip, out);
		slot = &ring->samples[(state->samples & (ME_SAMPLES - 1)) * 2];
		slot[0] = out[0];
		slot[1] = out[1];
		state->samples++;
	}
	shared->stage = 4;
	me_publish(ring, uncached, started, state->samples);
	return 1;
}

static uint32_t me_service_pcm(volatile me_shared *shared, me_shared *cached)
{
	me_pcm_state *state = g_local.pcm;
	volatile me_ring *uncached = &shared->ring[2];
	me_ring *ring = &cached->ring[2];
	uint32_t worked = 0;

	for (;;)
	{
		uint32_t kind;
		uint32_t step = 1;

		if (!state->active)
		{
			const volatile uint32_t *event;

			if (uncached->head == state->cursor)
				break;
			event = &uncached->events[(state->cursor & (ME_EVENTS - 1)) * 2];
			state->due = event[0];
			state->word = event[1];
			state->active = 1;
		}
		shared->stage = 2;
		if (!me_make_pcm(state, ring, uncached, shared, state->due))
			break;
		shared->stage = 6;
		kind = state->word >> 28;
		if (kind == KIND_PCM_REG)
			s32_pcm_write(&state->chip, (int)((state->word >> 8) & 15u), (uint8_t)state->word);
		else if (kind == KIND_PCM_MEM)
		{
			const uint32_t count = ((state->word >> 16) & 31u) + 1;
			const uint32_t address = state->word & 0xffffu;
			uint32_t index;

			for (index = 0; index < count; index++)
			{
				const uint32_t slot = (state->cursor + 1 + (index >> 3)) & (ME_EVENTS - 1);
				const uint32_t value = uncached->events[slot * 2 + ((index >> 2) & 1)];

				pcm_store(&state->chip, (address + index) & 0xffffu, (uint8_t)(value >> ((index & 3) * 8)));
			}
			step = 1 + ((count + 7) >> 3);
		}
		else if (kind == KIND_PCM_MAP)
			state->chip.pages[(state->word >> 14) & 0xffu] =
				(const uint8_t *)(uintptr_t)(shared->rom + ((state->word & 0x3fffu) << 8));
		/* (KIND_ADVANCE: the samples above were all it asked for) */
		state->active = 0;
		state->cursor += step;
		uncached->tail = state->cursor;
		worked = 1;
	}
	return worked;
}

/* The next mix job, when the samples it needs are made: the three chips' samples between 'upto' and where the mix
   was, resampled and mixed as play_frame did (linear, 16.16), into the job's own buffer. 1 when one was done. */
static uint32_t me_mix(volatile me_shared *shared, me_shared *cached)
{
	me_mix_state *mix = g_local.mix;
	const uint32_t tail = shared->mix_tail;
	const uint32_t slot = tail & (ME_MIX_JOBS - 1);
	volatile s32_mix_job *job = &shared->jobs[slot];
	uint32_t upto[3];
	uint32_t chip, limit, made = 0, done = 0;
	int32_t fm_gain, pcm_gain;
	uint32_t fm_step, pcm_step;
	int16_t *out = cached->mix_out[slot];

	if (shared->mix_head == tail)
		return 0;
	for (chip = 0; chip < 3; chip++)
	{
		upto[chip] = job->upto[chip];
		if ((int32_t)(shared->ring[chip].produced - upto[chip]) < 0)
			return 0;
	}
	shared->stage = 7;
	fm_gain = job->fm_gain;
	pcm_gain = job->pcm_gain;
	fm_step = job->fm_step;
	pcm_step = job->pcm_step;
	limit = job->limit;
	if (limit > ME_MIX_MAX)
		limit = ME_MIX_MAX;
	while (made < limit && !done)
	{
		int32_t value[3][2];
		uint32_t side;

		for (chip = 0; chip < 3; chip++)
			if (mix->pos[chip] + 0x10000 >= ((uint64_t)upto[chip] << 16))
				done = 1;
		if (done)
			break;
		for (chip = 0; chip < 3; chip++)
		{
			const uint32_t index = (uint32_t)(mix->pos[chip] >> 16);
			const int64_t fraction = (int64_t)(mix->pos[chip] & 0xffffu);
			const int32_t *base = cached->ring[chip].samples;

			for (side = 0; side < 2; side++)
			{
				const int32_t here = base[(index & (ME_SAMPLES - 1)) * 2 + side];
				const int32_t next = base[((index + 1) & (ME_SAMPLES - 1)) * 2 + side];

				value[chip][side] = here + (int32_t)(((int64_t)(next - here) * fraction) >> 16);
			}
		}
		for (side = 0; side < 2; side++)
		{
			const int64_t mixed = ((int64_t)fm_gain * (int64_t)(value[0][side] + value[1][side]) +
				(int64_t)pcm_gain * (int64_t)value[2][side]) >> 15;

			out[made * 2 + side] = (int16_t)(mixed > 32767 ? 32767 : (mixed < -32768 ? -32768 : mixed));
		}
		mix->pos[0] += fm_step;
		mix->pos[1] += fm_step;
		mix->pos[2] += pcm_step;
		made++;
	}
	for (chip = 0; chip < 3; chip++)
		shared->ring[chip].consumed = (uint32_t)(mix->pos[chip] >> 16);
	if (made)
		me_writeback(out, made * 4);
	meLibSync();
	shared->mix_made[slot] = made;
	meLibSync();
	shared->mix_tail = tail + 1;
	return 1;
}

/* The next side fill job: the cells for the wide picture's hidden sides, found from the CPU's snapshot */
static uint32_t me_side(volatile me_shared *shared)
{
	const uint32_t tail = shared->side_tail;
	const uint32_t slot = tail & 1u;

	if (shared->side_head == tail)
		return 0;
	shared->stage = 8;
	meLibDcacheInvalidateRange((uint32_t)(uintptr_t)&g_side_job[slot], sizeof(g_side_job[slot]));
	s32_side_fill_run(&g_side_job[slot], &g_side_result[slot]);
	meLibDcacheWritebackRange((uint32_t)(uintptr_t)&g_side_result[slot], sizeof(g_side_result[slot]));
	meLibSync();
	shared->side_tail = tail + 1;
	return 1;
}

__attribute__((noinline, aligned(4)))
void meLibOnProcess(void)
{
	volatile me_shared *shared;
	me_shared *cached;
	/* in the ME's eDRAM: see g_local */
	me_state local_state[2];
	me_pcm_state local_pcm;
	uint8_t local_memory[S32_PCM_MEMORY_SIZE] __attribute__((aligned(64)));
	me_mix_state local_mix;

	meLibDcacheWritebackInvalidateAll();    /* nothing of the ME's cache is worth keeping: all comes from memory */
	shared = g_uncached;
	cached = g_cached;
	me_local_init(local_state, &local_pcm, local_memory, &local_mix);
	shared->magic = ME_MAGIC;
	meLibSync();
	for (;;)
	{
		const uint32_t worked = me_service(0, shared, cached) | me_service(1, shared, cached) |
			me_service_pcm(shared, cached) | me_mix(shared, cached) | me_side(shared);

		if (shared->stop)
			me_halt(shared);
		if (!worked)
		{
			shared->stage = 1;
			shared->beat = shared->beat + 1;
			meLibDelayPipeline();
		}
	}
}

/* ------------------------------------------------------------------------ the CPU's side */

static uint32_t now_us(void)
{
	return (uint32_t)sceKernelGetSystemTimeLow();
}

/* No fallback: a failure with the ME stops the game, with what is known about it on stderr */
static void fatal(const char *what, int chip, int code)
{
	fprintf(stderr, "FATAL: FM on the Media Engine: %s (code %d)\n", what, code);
	if (g_uncached && chip >= 0)
	{
		const uint32_t beat = g_uncached->beat;

		sceKernelDelayThread(2000);
		fprintf(stderr, "  ME stage %u, alive %s\n", (unsigned)g_uncached->stage,
			g_uncached->beat != beat ? "yes (idle)" : "no or busy");
		for (int each = 0; each < ME_CHIPS; each++)
		{
			const volatile me_ring *ring = &g_uncached->ring[each];

			fprintf(stderr, "  chip %d: head %u tail %u produced %u consumed %u\n", each, (unsigned)ring->head,
				(unsigned)ring->tail, (unsigned)ring->produced, (unsigned)ring->consumed);
		}
		g_uncached->stop = 1;
	}
	fflush(stderr);
	abort();
}

static void seed(me_state *state, const s32_fm *source)
{
	memset(state, 0, sizeof(*state));
	memcpy(&state->chip, source, sizeof(state->chip));
	/* the ME's chip has no host: the timers, the interrupt and the busy flag are the CPU's */
	state->chip.host = NULL;
	state->chip.set_timer = NULL;
	state->chip.update_irq = NULL;
	state->chip.set_busy_end = NULL;
	state->chip.is_busy = NULL;
}

void s32_fm_me_start(const s32_fm *first, const s32_fm *second)
{
	int table;
	uint32_t started;

	if (g_started)
		fatal("started twice", -1, 0);
	g_started = 1;

	seed(&g_state[0], first);
	seed(&g_state[1], second);

	/* the shared block: no dirty line of ours may be left for it, then it is zeroed through the uncached alias */
	sceKernelDcacheWritebackInvalidateRange(&g_shared, sizeof(g_shared));
	g_cached = &g_shared;
	g_uncached = (volatile me_shared *)UNCACHED(&g_shared);
	memset((void *)g_uncached, 0, sizeof(g_shared));
	g_head[0] = g_head[1] = g_head[2] = 0;
	g_mix_taken = 0;

	/* what the ME will read from memory (its chips, the tables, the pointers above) must be there, not in our cache */
	sceKernelDcacheWritebackInvalidateAll();

	table = meLibDefaultInit();
	if (table < 0)    /* -3 kcall.prx not written, -4 not loaded, -5 kernel call set-up, -6 ME image not known */
		fatal("custom core init failed (custom firmware needed; kcall.prx must be writable beside the EBOOT)", -1, table);
	if (table != ME_CORE_T2_IMG_TABLE && table != ME_CORE_IMG_TABLE)
		fatal("unsupported ME image table", -1, table);

	started = now_us();
	while (g_uncached->magic != ME_MAGIC)
	{
		if (now_us() - started > ME_START_US)
			fatal("the ME worker did not answer within 1.5 s of its reset", -1, table);
		sceKernelDelayThread(1000);
	}
}

void s32_fm_me_stop(void)
{
	uint32_t started;

	if (!g_started || !g_uncached || g_uncached->magic != ME_MAGIC)
		return;
	g_uncached->stop = 1;
	started = now_us();
	while (!g_uncached->stopped && now_us() - started < ME_STOP_US)
		sceKernelDelayThread(1000);
}

static void post(int chip, uint32_t due, uint32_t word)
{
	volatile me_ring *ring = &g_uncached->ring[chip];
	const uint32_t head = g_head[chip];
	uint32_t slot;

	if (head - ring->tail >= ME_EVENTS)
	{
		const uint32_t started = now_us();

		while (head - ring->tail >= ME_EVENTS)
		{
			if (now_us() - started > ME_WAIT_US)
				fatal("the ME is not taking events", chip, (int)(head - ring->tail));
			sceKernelDelayThread(50);
		}
	}
	slot = (head & (ME_EVENTS - 1)) * 2;
	ring->events[slot] = due;
	ring->events[slot + 1] = word;
	__asm__ volatile("sync" ::: "memory");
	ring->head = head + 1;
	g_head[chip] = head + 1;
}

void s32_fm_me_write(int chip, uint32_t due, int mode, int offset, uint8_t data)
{
	post(chip, due, KIND_WRITE << 28 | ((uint32_t)mode & 15u) << 24 | ((uint32_t)offset & 3u) << 8 | data);
}

void s32_fm_me_timer(int chip, uint32_t due, int mode, int timer)
{
	post(chip, due, KIND_TIMER << 28 | ((uint32_t)mode & 15u) << 24 | ((uint32_t)timer & 1u));
}

void s32_fm_me_advance(int chip, uint32_t due, int mode)
{
	post(chip, due, KIND_ADVANCE << 28 | ((uint32_t)mode & 15u) << 24);
}

void s32_fm_me_wait(int chip, uint32_t upto)
{
	volatile me_ring *ring = &g_uncached->ring[chip];
	uint32_t started = 0;
	bool waiting = false;

	while ((int32_t)(ring->produced - upto) < 0)
	{
		if (!waiting)
		{
			started = now_us();
			waiting = true;
		}
		else if (now_us() - started > ME_WAIT_US)
			fatal("the ME did not make the samples", chip, (int)(upto - ring->produced));
		sceKernelDelayThread(50);
	}
}

/* A range of our cache dropped, taken out to whole lines (it lies in a sample ring, whose ends are line ends: no
   line of anything else is touched) */
static void invalidate(const void *start, uint32_t bytes)
{
	const uint32_t from = (uint32_t)(uintptr_t)start & ~63u;
	const uint32_t to = ((uint32_t)(uintptr_t)start + bytes + 63u) & ~63u;

	sceKernelDcacheInvalidateRange((const void *)(uintptr_t)from, to - from);
}

void s32_fm_me_read(int chip, uint32_t first, uint32_t count, int32_t *out)
{
	me_ring *ring = &g_cached->ring[chip];
	uint32_t at = first & (ME_SAMPLES - 1);

	while (count)
	{
		uint32_t run = ME_SAMPLES - at;

		if (run > count)
			run = count;
		invalidate(&ring->samples[at * 2], run * 8);
		memcpy(out, &ring->samples[at * 2], run * 8);
		out += run * 2;
		first += run;
		count -= run;
		at = (at + run) & (ME_SAMPLES - 1);
	}
	g_uncached->ring[chip].consumed = first;
}

/* ------------------------------------------------------------------------ the PCM and the mix, the CPU's side */

void s32_fm_me_set_pcm(const s32_pcm *source)
{
	me_pcm_state *state = &g_pcm;
	uint32_t page;

	memset(state, 0, sizeof(*state));
	memcpy(&state->chip, source, sizeof(state->chip));
	memcpy(g_pcm_memory, source->memory, S32_PCM_MEMORY_SIZE);
	state->chip.memory = g_pcm_memory;
	for (page = 0; page < S32_PCM_PAGE_COUNT; page++)
	{
		const uint8_t *shown = source->pages[page];

		/* a page of the chip's own memory is the ME's own memory's; one that shows the sound ROM shows it still */
		if (shown >= source->memory && shown < source->memory + S32_PCM_MEMORY_SIZE)
			state->chip.pages[page] = g_pcm_memory + (shown - source->memory);
	}
}

/* The PCM's events that did not fit the ring. The Z80 runs ahead of the picture while the sound program starts (it
   copies the samples in), so the CPU can post far more than the ring holds before the first mix job frees any room:
   they wait here, in order (events are slots of two words; a run is its header slot and the slots of its bytes), and
   go into the ring as room appears. Nothing waits for the ME here. */
static uint32_t *g_queue;
static uint32_t g_queue_slots;      /* slots held */
static uint32_t g_queue_head;       /* the first slot not in the ring yet */
static uint32_t g_queue_capacity;

static uint32_t queue_event_slots(const uint32_t *header)
{
	return (header[1] >> 28) == KIND_PCM_MEM ? 1 + ((((header[1] >> 16) & 31u) + 1 + 7) >> 3) : 1;
}

/* The queued events into the ring, as far as it has room */
static void pcm_drain(void)
{
	volatile me_ring *ring = &g_uncached->ring[2];

	while (g_queue_head < g_queue_slots)
	{
		const uint32_t *event = &g_queue[g_queue_head * 2];
		const uint32_t slots = queue_event_slots(event);
		uint32_t slot;

		if (g_head[2] - ring->tail + slots > ME_EVENTS)
			break;
		for (slot = 0; slot < slots; slot++)
		{
			const uint32_t at = ((g_head[2] + slot) & (ME_EVENTS - 1)) * 2;

			ring->events[at] = event[slot * 2];
			ring->events[at + 1] = event[slot * 2 + 1];
		}
		__asm__ volatile("sync" ::: "memory");
		ring->head = g_head[2] + slots;
		g_head[2] += slots;
		g_queue_head += slots;
	}
	if (g_queue_head == g_queue_slots)
		g_queue_head = g_queue_slots = 0;
}

/* One event of 'slots' slots (two words each), after those before it */
static void pcm_emit(const uint32_t *words, uint32_t slots)
{
	if (g_queue_slots + slots > g_queue_capacity)
	{
		uint32_t capacity = g_queue_capacity ? g_queue_capacity * 2 : 4096;
		uint32_t *grown;

		while (capacity < g_queue_slots + slots)
			capacity *= 2;
		grown = (uint32_t *)realloc(g_queue, (size_t)capacity * 8);
		if (!grown)
			fatal("no memory for the PCM's events", 2, (int)g_queue_slots);
		g_queue = grown;
		g_queue_capacity = capacity;
	}
	memcpy(&g_queue[g_queue_slots * 2], words, (size_t)slots * 8);
	g_queue_slots += slots;
	pcm_drain();
}

/* The wave memory writes not posted yet: one run (the same 'due', the next addresses, at most 32 bytes) */
static struct
{
	uint32_t due;
	uint32_t address;
	uint32_t count;
	uint8_t data[32];
} g_run;

static void pcm_run_flush(void)
{
	uint32_t words[2 * 5];
	const uint32_t slots = (g_run.count + 7) >> 3;
	uint32_t word;

	if (!g_run.count)
		return;
	words[0] = g_run.due;
	words[1] = KIND_PCM_MEM << 28 | (g_run.count - 1) << 16 | g_run.address;
	for (word = 0; word < slots * 2; word++)
	{
		const uint32_t first = word * 4;
		uint32_t value = 0;
		uint32_t byte;

		for (byte = 0; byte < 4; byte++)
			if (first + byte < g_run.count)
				value |= (uint32_t)g_run.data[first + byte] << (byte * 8);
		words[2 + word] = value;
	}
	g_run.count = 0;
	pcm_emit(words, 1 + slots);
}

static void pcm_post(uint32_t due, uint32_t word)
{
	uint32_t words[2];

	pcm_run_flush();
	words[0] = due;
	words[1] = word;
	pcm_emit(words, 1);
}

void s32_pcm_me_write(uint32_t due, int offset, uint8_t data)
{
	pcm_post(due, KIND_PCM_REG << 28 | ((uint32_t)offset & 15u) << 8 | data);
}

void s32_pcm_me_mem(uint32_t due, uint16_t address, uint8_t data)
{
	if (g_run.count && (g_run.due != due || ((g_run.address + g_run.count) & 0xffffu) != address || g_run.count == 32))
		pcm_run_flush();
	if (!g_run.count)
	{
		g_run.due = due;
		g_run.address = address;
	}
	g_run.data[g_run.count++] = data;
}

void s32_pcm_me_map(uint32_t due, uint32_t dest_page, const uint8_t *rom_base, uint32_t rom_offset)
{
	/* the ME reads the ROM page from memory: nothing of ours may still be in the cache */
	sceKernelDcacheWritebackRange(rom_base + rom_offset, S32_PCM_PAGE_SIZE);
	g_uncached->rom = (uint32_t)(uintptr_t)rom_base;
	pcm_post(due, KIND_PCM_MAP << 28 | (dest_page & 0xffu) << 14 | ((rom_offset >> 8) & 0x3fffu));
}

void s32_pcm_me_advance(uint32_t due)
{
	pcm_post(due, KIND_ADVANCE << 28);
}

void s32_mix_me_post(const s32_mix_job *job)
{
	volatile me_shared *shared = g_uncached;
	const uint32_t head = shared->mix_head;
	volatile s32_mix_job *slot = &shared->jobs[head & (ME_MIX_JOBS - 1)];

	if (head - shared->mix_tail >= ME_MIX_JOBS || head - g_mix_taken >= ME_MIX_JOBS)
	{
		const uint32_t started = now_us();

		while (head - shared->mix_tail >= ME_MIX_JOBS || head - g_mix_taken >= ME_MIX_JOBS)
		{
			if (now_us() - started > ME_WAIT_US)
				fatal("the ME is not taking mix jobs", -1, (int)(head - shared->mix_tail));
			sceKernelDelayThread(50);
		}
	}
	pcm_drain();    /* (the mixes of the frames before have freed room in the ring) */
	slot->upto[0] = job->upto[0];
	slot->upto[1] = job->upto[1];
	slot->upto[2] = job->upto[2];
	slot->fm_gain = job->fm_gain;
	slot->pcm_gain = job->pcm_gain;
	slot->fm_step = job->fm_step;
	slot->pcm_step = job->pcm_step;
	slot->limit = job->limit;
	__asm__ volatile("sync" ::: "memory");
	shared->mix_head = head + 1;
}

uint32_t s32_mix_me_take(int16_t *out)
{
	volatile me_shared *shared = g_uncached;
	const uint32_t slot = g_mix_taken & (ME_MIX_JOBS - 1);
	uint32_t made;

	if (shared->mix_head - g_mix_taken < 2)
		return 0;
	if ((int32_t)(shared->mix_tail - g_mix_taken) <= 0)
	{
		const uint32_t started = now_us();

		while ((int32_t)(shared->mix_tail - g_mix_taken) <= 0)
		{
			if (now_us() - started > ME_WAIT_US)
				fatal("the ME did not do the mix", -1, (int)(shared->mix_head - shared->mix_tail));
			sceKernelDelayThread(50);
		}
	}
	made = shared->mix_made[slot];
	if (made)
	{
		invalidate(g_cached->mix_out[slot], made * 4);
		memcpy(out, g_cached->mix_out[slot], made * 4);
	}
	g_mix_taken++;
	return made;
}

/* ------------------------------------------------------------------------ the side fill, the CPU's side */

s32_side_job *s32_side_fill_begin(void)
{
	volatile me_shared *shared = g_uncached;
	uint32_t head;

	if (!shared)
		return NULL;
	head = shared->side_head;
	if (head - shared->side_tail >= 2 || head - g_side_taken >= 2)
		return NULL;    /* (the ME has not done the jobs before: this frame has none) */
	return &g_side_job[head & 1u];
}

void s32_side_fill_commit(void)
{
	volatile me_shared *shared = g_uncached;
	const uint32_t head = shared->side_head;

	sceKernelDcacheWritebackRange(&g_side_job[head & 1u], sizeof(g_side_job[0]));
	__asm__ volatile("sync" ::: "memory");
	shared->side_head = head + 1;
}

const s32_side_result *s32_side_fill_take(void)
{
	volatile me_shared *shared = g_uncached;

	while (shared && shared->side_tail != g_side_taken)
	{
		const uint32_t slot = g_side_taken & 1u;
		int32_t count;

		invalidate(&g_side_result[slot], sizeof(g_side_result[0]));
		count = g_side_result[slot].count;
		if (count < 0 || count > S32_SIDE_FILLED)
			count = 0;
		memcpy(g_side_last.cells, g_side_result[slot].cells, (size_t)count * 2u);
		memcpy(g_side_last.words, g_side_result[slot].words, (size_t)count * 2u);
		g_side_last.count = count;
		g_side_taken++;
	}
	return &g_side_last;
}
