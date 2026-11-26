/**
 *    Name:        sound_chips.c
 *    Description: the sound board's chips on the board's time: two YM3438 and the RF5C68, their samples
 *                 frame by frame
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    13-10-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    Plugs runtime/src/ym3438.c and rf5c68.c into the Z80's side of the board (s32_board.chips). The chips
 *    keep no time: before every write they make the samples that start before it (at the quarter rate, the
 *    whole fours of them: see fm_write), at the time the Z80's
 *    block makes its accesses (s32_board.sound_cycles, sound_cpu.c), and the timers they ask for run out
 *    where sound_cpu.c says (sound_chips_timers_due). Sample n of a YM3438 starts at n x 288 board cycles
 *    (144 of its clocks), the RF5C68's at n x 384 x 16107950 / 12500000. tools/reference/sound/s32sound.cpp
 *    does the same with ymfm's and MAME's chips: the frame's hashes compare.
 */
#include "sound/chips.h"

#include "s32/rf5c68.h"
#include "s32/ym3438.h"
#include "s32/video.h"

#ifdef S32_FM_ME
#include "s32/fm_me.h"
#endif

#include <stdlib.h>
#include <string.h>

int s32_fm_half_rate;

/* Exposed to z80_block so it can avoid a timer-check function call for ordinary blocks. */
uint64_t sound_chips_next_timer = UINT64_MAX;

#define FM_PERIOD           288u                                        /* board cycles a YM3438 sample takes */
#define PCM_NUMERATOR       ((uint64_t)384 * S32_CPU_CLOCK)             /* board cycles x S32_PCM_CLOCK a sample takes */
#define STACK_START         0xFE00u                                     /* the Z80's stack, FE00-FEFF: not in the hash */
#define STACK_END           0xFF00u
#define NO_TIMER            UINT64_MAX

/* The samples a chip has made and the frame has not taken yet: left and right, from sample 'first' on */
typedef struct sample_buffer
{
	int32_t *data;
	size_t count;           /* values (two a sample) */
	size_t capacity;
	uint64_t first;
} sample_buffer;

typedef struct fm_host
{
	s32_fm chip;
	int number;
	uint64_t samples;                   /* made so far */
	uint64_t deadline[2];               /* when its timers run out, board cycles */
	uint64_t busy_until;
	sample_buffer buffer;
#ifdef S32_FM_ME
	uint64_t me_taken;                  /* samples the frames' lists have been made from the ME's ring up to */
	uint64_t me_pending;                /* where the frame before ended: its list is the one taken next */
#endif
} fm_host;

static struct
{
	fm_host fm[2];
	s32_pcm pcm;
	uint64_t pcm_samples;
	sample_buffer pcm_buffer;
	uint64_t override;                  /* while a timer runs out: its own time */
	uint64_t next_timer;                /* cached earliest deadline for the Z80 block fast path */
	uint64_t frame_hash;
	int32_t *frame[3];                  /* the frame's samples, for the mix */
	size_t frame_counts[3];
	size_t frame_capacity[3];
#ifdef S32_FM_ME
	int32_t *held[3];                   /* the PCM's frame before, waiting its turn (the FM's comes a frame late from the ME) */
	size_t held_counts[3];
	size_t held_capacity[3];
#endif
} sound = { .override = NO_TIMER, .next_timer = NO_TIMER };

static uint64_t fm_next_timer(const fm_host *host);

static void update_next_timer(void)
{
	const uint64_t first = fm_next_timer(&sound.fm[0]);
	const uint64_t second = fm_next_timer(&sound.fm[1]);
	sound.next_timer = first < second ? first : second;
	sound_chips_next_timer = sound.next_timer;
}

static uint64_t now(void)
{
	return sound.override != NO_TIMER ? sound.override : s32_board.sound_cycles;
}

static void reserve_samples(sample_buffer *buffer, size_t additional)
{
	const size_t needed = buffer->count + additional;
	size_t capacity;

	if (needed <= buffer->capacity)
		return;
	capacity = buffer->capacity ? buffer->capacity : 4096;
	while (capacity < needed)
	{
		if (capacity > SIZE_MAX / 2)
		{
			capacity = needed;
			break;
		}
		capacity *= 2;
	}
	buffer->data = (int32_t *)realloc(buffer->data, capacity * sizeof(int32_t));
	buffer->capacity = capacity;
}

#ifdef S32_FM_ME
/* The FM is made on the Media Engine (docs/FM_ON_ME.md): the chips here are register files with timers that count
   their samples (fm_generate_to) and tell the ME what happens to them, in order. There is no CPU path. */
static int me_mode(void)
{
	return s32_fm_half_rate > 2 ? 2 : (s32_fm_half_rate < 0 ? 0 : s32_fm_half_rate);
}
#endif

/* ---- the YM3438s ---- */

/* The number of samples that start before 'time': ceil(time / 288). The CPU has no 64-bit divide, and this runs
   at every register write, so the divide is done on what is new since the last sample made, which fits 32 bits. */
static uint64_t fm_samples_due(const fm_host *host, uint64_t time)
{
	const uint64_t covered = host->samples * FM_PERIOD;

	if (time <= covered)
		return host->samples;
	if (time - covered < 0xFFFFFE00u)
		return host->samples + (uint32_t)(time - covered + FM_PERIOD - 1) / FM_PERIOD;
	return (time + FM_PERIOD - 1) / FM_PERIOD;
}

/* Makes the samples up to number 'due' (exclusive) */
#ifdef S32_FM_ME
static void fm_generate_to(fm_host *host, uint64_t due)
{
	if (due > host->samples)
		host->samples = due;
}
#else
static void fm_generate_to(fm_host *host, uint64_t due)
{
	uint64_t samples_due;
	int32_t *write;

	if (due <= host->samples)
		return;
	samples_due = due - host->samples;
#ifdef __PSP__
	s32_video_profile_mark(S32_VIDEO_PROFILE_SOUND_FM_CATCHUP, true);
#endif
	/* Reserve once for the batch; avoid capacity branches and append calls for every sample. */
	if (samples_due <= SIZE_MAX / 2)
		reserve_samples(&host->buffer, (size_t)samples_due * 2);
	write = host->buffer.data + host->buffer.count;
	while (host->samples < due)
	{
		if (s32_fm_half_rate >= 2 && due - host->samples >= 4)
		{
			s32_fm_generate_quad(&host->chip, write);
			write += 8;
			host->samples += 4;
			continue;
		}
		if (s32_fm_half_rate && due - host->samples >= 2)
		{
			int32_t pair[4];
			s32_fm_generate_pair(&host->chip, pair);
			*write++ = pair[0]; *write++ = pair[1];
			*write++ = pair[2]; *write++ = pair[3];
			host->samples += 2;
			continue;
		}
		{
			int32_t out[2];
			s32_fm_generate(&host->chip, out);
			*write++ = out[0]; *write++ = out[1];
		}
		host->samples++;
	}
	host->buffer.count = (size_t)(write - host->buffer.data);
#ifdef __PSP__
	s32_video_profile_mark(S32_VIDEO_PROFILE_SOUND_FM_CATCHUP, false);
#endif
}
#endif

/* Up to 'time' exactly: the end of a frame, and a timer running out */
static void fm_catch_up(fm_host *host, uint64_t time)
{
	fm_generate_to(host, fm_samples_due(host, time));
}

static void fm_set_timer(void *opaque, int timer, int32_t clocks)
{
	fm_host *host = (fm_host *)opaque;

	host->deadline[timer] = clocks < 0 ? NO_TIMER : now() + 2 * (uint64_t)clocks;
	update_next_timer();
}

static void fm_update_irq(void *opaque, bool asserted)
{
	/* only the first chip's interrupt is wired */
	if (((fm_host *)opaque)->number != 0)
		return;
	if (asserted)
		s32_sound_signal_irq(S32_SOUND_IRQ_FM);
	else
		s32_sound_clear_irq(S32_SOUND_IRQ_FM);
}

static void fm_set_busy_end(void *opaque, uint32_t clocks)
{
	((fm_host *)opaque)->busy_until = now() + 2 * (uint64_t)clocks;
}

static bool fm_is_busy(void *opaque)
{
	return now() < ((fm_host *)opaque)->busy_until;
}

static uint64_t fm_next_timer(const fm_host *host)
{
	return host->deadline[0] < host->deadline[1] ? host->deadline[0] : host->deadline[1];
}

/* one chip's timers due by 'time', in the order they run out */
static void fm_fire(fm_host *host, uint64_t time)
{
	while (fm_next_timer(host) <= time)
	{
		const int timer = host->deadline[0] <= host->deadline[1] ? 0 : 1;
		const uint64_t when = host->deadline[timer];

		host->deadline[timer] = NO_TIMER;
		fm_catch_up(host, when);
		sound.override = when;
#ifdef S32_FM_ME
		host->chip.total_clocks = (uint8_t)host->samples;    /* (timer B's first period reads it) */
#endif
		s32_fm_timer_expired(&host->chip, timer);
#ifdef S32_FM_ME
		s32_fm_me_timer(host->number, (uint32_t)host->samples, me_mode(), timer);
#endif
		sound.override = NO_TIMER;
	}
}

void sound_chips_timers_due(uint64_t time)
{
	/* Most Z80 blocks arrive before either YM3438 timer expires. Cache the earliest deadline so
	   the usual no-timer-due case is a single comparison. */
	for (;;)
	{
		const uint64_t first = fm_next_timer(&sound.fm[0]);
		const uint64_t second = fm_next_timer(&sound.fm[1]);
		fm_host *host = first <= second ? &sound.fm[0] : &sound.fm[1];
		const uint64_t deadline = fm_next_timer(host);

		if (deadline > time)
		{
			sound.next_timer = first < second ? first : second;
	sound_chips_next_timer = sound.next_timer;
			return;
		}
		fm_fire(host, deadline);
		update_next_timer();
	}
}

static uint8_t fm_read(int chip, int offset)
{
	return s32_fm_read(&sound.fm[chip].chip, offset);
}

static void fm_write(int chip, int offset, uint8_t data)
{
	fm_host *host = &sound.fm[chip];
	uint64_t due = fm_samples_due(host, now());

	/* At the quarter rate the chip makes its samples in fours, and a write that came in the middle of one used to
	   cut it short: the 1-3 samples left over were each clocked and rendered whole, which costs several times what
	   they would in a four. So a write takes effect after the last whole four before it, at most three samples
	   (54 us) early; the order of writes, the timers (caught up exactly) and the end of the frame do not change. */
	if (s32_fm_half_rate >= 2)
		due &= ~(uint64_t)3;
	fm_generate_to(host, due);
#ifdef S32_FM_ME
	host->chip.total_clocks = (uint8_t)host->samples;
#endif
	s32_fm_write(&host->chip, offset, data);
#ifdef S32_FM_ME
	s32_fm_me_write(chip, (uint32_t)host->samples, me_mode(), offset, data);
#endif
}

/* ---- the RF5C68 ---- */

static void pcm_catch_up(uint64_t time)
{
	const uint64_t due = (time * S32_PCM_CLOCK + PCM_NUMERATOR - 1) / PCM_NUMERATOR;
	const uint64_t samples_due = due - sound.pcm_samples;
	int32_t *write;

	if (!samples_due)
		return;
#ifdef __PSP__
	s32_video_profile_mark(S32_VIDEO_PROFILE_SOUND_PCM_CATCHUP, true);
#endif
	if (samples_due <= SIZE_MAX / 2)
		reserve_samples(&sound.pcm_buffer, (size_t)samples_due * 2);
	write = sound.pcm_buffer.data + sound.pcm_buffer.count;
	while (sound.pcm_samples < due)
	{
		int32_t out[2];
		s32_pcm_generate(&sound.pcm, out);
		*write++ = out[0]; *write++ = out[1];
		sound.pcm_samples++;
	}
	sound.pcm_buffer.count = (size_t)(write - sound.pcm_buffer.data);
#ifdef __PSP__
	s32_video_profile_mark(S32_VIDEO_PROFILE_SOUND_PCM_CATCHUP, false);
#endif
}

static void pcm_write(int offset, uint8_t data)
{
	pcm_catch_up(now());
	s32_pcm_write(&sound.pcm, offset, data);
}

static uint8_t pcm_memory_read(int offset)
{
	return s32_pcm_memory_read(&sound.pcm, offset);
}

static void pcm_memory_write(int offset, uint8_t data)
{
	pcm_catch_up(now());
	s32_pcm_memory_write(&sound.pcm, offset, data);
}

static int pcm_memory_map_page(int offset, const uint8_t *source)
{
	/* Match pcm_memory_write(): samples due before the wave-memory mutation must
	   be generated from the old page, not the newly mapped ROM page. */
	pcm_catch_up(now());
	return s32_pcm_memory_map_page(&sound.pcm, offset, source);
}

/* ---- frames ---- */

static uint64_t hash_bytes(const void *data, size_t size, uint64_t hash)
{
	const uint8_t *bytes = (const uint8_t *)data;

	for (size_t index = 0; index < size; index++)
		hash = (hash ^ bytes[index]) * 0x100000001b3ull;
	return hash;
}

/* the samples before sample number 'due': hashed and moved to the frame's list 'which' */
static uint64_t take(sample_buffer *buffer, uint64_t due, uint64_t hash, int which)
{
	size_t values = (size_t)(due - buffer->first) * 2;

	if (values > buffer->count)
		values = buffer->count;
	if (values > sound.frame_capacity[which])
	{
		sound.frame_capacity[which] = values;
		sound.frame[which] = (int32_t *)realloc(sound.frame[which], values * sizeof(int32_t));
	}
	memcpy(sound.frame[which], buffer->data, values * sizeof(int32_t));
	sound.frame_counts[which] = values;
	memmove(buffer->data, buffer->data + values, (buffer->count - values) * sizeof(int32_t));
	buffer->count -= values;
	buffer->first += values / 2;
	return hash_bytes(sound.frame[which], values * sizeof(int32_t), hash);
}

#ifdef S32_FM_ME
/* The previous frame's FM list (in 'which') from the ME's ring */
static void take_from_me(fm_host *host, uint64_t upto, int which)
{
	const size_t count = (size_t)(upto - host->me_taken);
	const size_t values = count * 2;

	if (count)
	{
#ifdef __PSP__
		s32_video_profile_mark(S32_VIDEO_PROFILE_SOUND_FM_CATCHUP, true);
#endif
		s32_fm_me_wait(host->number, (uint32_t)upto);
		if (values > sound.frame_capacity[which])
		{
			sound.frame_capacity[which] = values;
			sound.frame[which] = (int32_t *)realloc(sound.frame[which], values * sizeof(int32_t));
		}
		s32_fm_me_read(host->number, (uint32_t)host->me_taken, (uint32_t)count, sound.frame[which]);
#ifdef __PSP__
		s32_video_profile_mark(S32_VIDEO_PROFILE_SOUND_FM_CATCHUP, false);
#endif
	}
	sound.frame_counts[which] = values;
	host->me_taken = upto;
}

/* The PCM's frame goes to the wait and the one that waited comes out */
static void hold_frame(int which)
{
	int32_t *data = sound.frame[which];
	const size_t count = sound.frame_counts[which];
	const size_t capacity = sound.frame_capacity[which];

	sound.frame[which] = sound.held[which];
	sound.frame_counts[which] = sound.held_counts[which];
	sound.frame_capacity[which] = sound.held_capacity[which];
	sound.held[which] = data;
	sound.held_counts[which] = count;
	sound.held_capacity[which] = capacity;
}

/* A frame: the ME works on this frame's events while the CPU goes on with the next, and the frame's samples are
   handed over at the end of that one. All three chips come a frame late so that they stay together (the PCM waits a
   frame in held; the FM comes from the ring a frame behind). The first frame has none. */
static void sound_chips_end_frame_me(uint64_t time)
{
	const uint64_t fm_due = (time + FM_PERIOD - 1) / FM_PERIOD;
	const uint64_t pcm_due = (time * S32_PCM_CLOCK + PCM_NUMERATOR - 1) / PCM_NUMERATOR;

	for (int number = 0; number < 2; number++)
	{
		fm_host *host = &sound.fm[number];

		fm_catch_up(host, time);
		s32_fm_me_advance(number, (uint32_t)host->samples, me_mode());
	}
	pcm_catch_up(time);
	for (int number = 0; number < 2; number++)
	{
		fm_host *host = &sound.fm[number];

		take_from_me(host, host->me_pending, number);
		host->me_pending = fm_due;
	}
	(void)take(&sound.pcm_buffer, pcm_due, 0, 2);
	hold_frame(2);
	sound.frame_hash = 0;
}
#endif

void sound_chips_end_frame(uint64_t time)
{
#ifdef S32_FM_ME
	sound_chips_end_frame_me(time);
#else
	const uint64_t fm_due = (time + FM_PERIOD - 1) / FM_PERIOD;
	const uint64_t pcm_due = (time * S32_PCM_CLOCK + PCM_NUMERATOR - 1) / PCM_NUMERATOR;
	uint64_t hash = 0xcbf29ce484222325ull;

	fm_catch_up(&sound.fm[0], time);
	fm_catch_up(&sound.fm[1], time);
	pcm_catch_up(time);
	hash = take(&sound.fm[0].buffer, fm_due, hash, 0);
	hash = take(&sound.fm[1].buffer, fm_due, hash, 1);
	sound.frame_hash = take(&sound.pcm_buffer, pcm_due, hash, 2);
#endif
}

uint64_t sound_chips_frame_hash(void)
{
	return sound.frame_hash;
}

uint64_t sound_board_state_hash(void)
{
	uint64_t hash = 0xcbf29ce484222325ull;

	hash = hash_bytes(s32_board.shared_ram, STACK_START - 0xE000u, hash);
	hash = hash_bytes(s32_board.shared_ram + (STACK_END - 0xE000u), 0x10000u - STACK_END, hash);
	for (uint32_t page = 0; page < S32_PCM_PAGE_COUNT; page++)
		hash = hash_bytes(sound.pcm.pages[page], S32_PCM_PAGE_SIZE, hash);
	return hash;
}

const int32_t *sound_chips_frame_samples(int chip, size_t *count)
{
	if (count)
		*count = sound.frame_counts[chip] / 2;
	return sound.frame[chip];
}

void sound_chips_attach(void)
{
	for (int number = 0; number < 2; number++)
	{
		fm_host *host = &sound.fm[number];

		memset(&host->chip, 0, sizeof(host->chip));
		host->number = number;
		host->deadline[0] = host->deadline[1] = NO_TIMER;
		host->chip.host = host;
		host->chip.set_timer = fm_set_timer;
		host->chip.update_irq = fm_update_irq;
		host->chip.set_busy_end = fm_set_busy_end;
		host->chip.is_busy = fm_is_busy;
		s32_fm_init(&host->chip);
	}
	s32_pcm_reset(&sound.pcm, s32_board.pcm_ram);
	update_next_timer();
#ifdef S32_FM_ME
	s32_fm_me_start(&sound.fm[0].chip, &sound.fm[1].chip);    /* (a failure stops the game) */
#endif
	s32_board.chips.fm_read = fm_read;
	s32_board.chips.fm_write = fm_write;
	s32_board.chips.pcm_write = pcm_write;
	s32_board.chips.pcm_memory_read = pcm_memory_read;
	s32_board.chips.pcm_memory_write = pcm_memory_write;
	s32_board.chips.pcm_memory_map_page = pcm_memory_map_page;
}
