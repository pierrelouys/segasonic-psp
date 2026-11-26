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
 *    meLibOnProcess below. See docs/FM_ON_ME.md for the design; the header says what the two halves are.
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

#define UNCACHED(pointer)   ((uintptr_t)(pointer) | 0x40000000u)

/* One chip's two rings. head, tail, produced and consumed are the only words either core writes to a ring besides
   its payload; each is written by one core. An event is two words: the number of samples the chip must have made
   (the ME makes them first), and kind << 28 | mode << 24 | offset << 8 | data (a timer's number in bit 0). */
typedef struct me_ring
{
	volatile uint32_t head;                 /* the CPU: events posted */
	volatile uint32_t tail;                 /* the ME: events done */
	volatile uint32_t produced;             /* the ME: samples made, and written back to memory */
	volatile uint32_t consumed;             /* the CPU: samples taken */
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
	                                           5 waiting for room in the ring, 6 applying the event */
	uint32_t unused[11];
	me_ring ring[2];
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

static me_shared g_shared;
static me_state g_state[2];

/* The CPU's and the ME's way to g_shared. Set before the ME starts; the ME reads them once. */
static volatile me_shared *g_uncached;
static me_shared *g_cached;

/* The CPU's alone */
static int g_started;
static uint32_t g_head[2];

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
	me_state *state = &g_state[chip];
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

__attribute__((noinline, aligned(4)))
void meLibOnProcess(void)
{
	volatile me_shared *shared;
	me_shared *cached;

	meLibDcacheWritebackInvalidateAll();    /* nothing of the ME's cache is worth keeping: all comes from memory */
	shared = g_uncached;
	cached = g_cached;
	shared->magic = ME_MAGIC;
	meLibSync();
	for (;;)
	{
		const uint32_t worked = me_service(0, shared, cached) | me_service(1, shared, cached);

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
		for (int each = 0; each < 2; each++)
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
	g_head[0] = g_head[1] = 0;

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
