/* SPDX-License-Identifier: BSD-3-Clause */
#include "audio.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BLOCK 1024
#define BATCH 2205
#define SMALL_BATCH 735
#define TOTAL (20 * BATCH)

static int16_t captured[TOTAL * 2];
static size_t captured_frames;
static int reserve_calls, release_calls, output_calls, fail_next_output, fail_next_reserve;
static const void *last_output_buffer, *first_output_buffer, *second_output_buffer;

int sceAudioChReserve(int channel, int samplecount, int format)
{
	assert(channel == -1);
	assert(samplecount == BLOCK);
	assert(format == 0);
	reserve_calls++;
	if (fail_next_reserve)
	{
		fail_next_reserve = 0;
		return -1;
	}
	return 3;
}

int sceAudioChRelease(int channel)
{
	assert(channel == 3);
	release_calls++;
	last_output_buffer = first_output_buffer = second_output_buffer = NULL;
	return 0;
}

int sceAudioOutputPannedBlocking(int channel, int leftvol, int rightvol, void *buf)
{
	assert(channel == 3);
	assert(leftvol == 0x8000 && rightvol == 0x8000);
	assert(buf != last_output_buffer); /* DMA-owned block must not be reused on the next call */
	if (!first_output_buffer)
		first_output_buffer = buf;
	else if (!second_output_buffer && buf != first_output_buffer)
		second_output_buffer = buf;
	else if (output_calls % 2 == 0)
		assert(buf == first_output_buffer);
	else
		assert(buf == second_output_buffer);
	if (fail_next_output)
	{
		fail_next_output = 0;
		return -1;
	}
	assert(captured_frames + BLOCK <= TOTAL);
	memcpy(captured + captured_frames * 2, buf, BLOCK * 2 * sizeof(int16_t));
	captured_frames += BLOCK;
	output_calls++;
	last_output_buffer = buf;
	return BLOCK;
}

int main(void)
{
	int16_t batch[BATCH * 2];
	for (size_t frame = 0; frame < BATCH; frame++)
	{
		batch[frame * 2] = (int16_t)(frame + 1);
		batch[frame * 2 + 1] = (int16_t)(-((int)frame + 1));
	}
	fail_next_reserve = 1;
	assert(psp_audio_init() < 0);
	psp_audio_submit(batch, BLOCK); /* no channel: safely discard */
	psp_audio_resume();
	assert(reserve_calls == 2);
	for (int n = 0; n < 20; n++)
		psp_audio_submit(batch, BATCH);

	assert(output_calls == 43);
	assert(captured_frames == 43u * BLOCK);
	for (size_t frame = 0; frame < captured_frames; frame++)
	{
		int16_t expected_l = batch[(frame % BATCH) * 2];
		int16_t expected_r = batch[(frame % BATCH) * 2 + 1];
		assert(captured[frame * 2] == expected_l);
		assert(captured[frame * 2 + 1] == expected_r);
	}

	/* A pause must release the channel and discard its incomplete tail. */
	psp_audio_pause();
	assert(release_calls == 1);
	psp_audio_resume();
	assert(reserve_calls == 3);
	{
		int16_t normal_frame[SMALL_BATCH * 2];
		memcpy(normal_frame, batch, sizeof(normal_frame));
		memset(captured, 0, sizeof(captured));
		captured_frames = 0;
		output_calls = 0;
		for (int n = 0; n < 60; n++)
			psp_audio_submit(normal_frame, SMALL_BATCH);
		assert(output_calls == 43 && captured_frames == 43u * BLOCK);
		for (size_t frame = 0; frame < captured_frames; frame++)
		{
			assert(captured[frame * 2] == normal_frame[(frame % SMALL_BATCH) * 2]);
			assert(captured[frame * 2 + 1] == normal_frame[(frame % SMALL_BATCH) * 2 + 1]);
		}
	}

	/* A second pause must discard the remaining 68-frame tail. */
	psp_audio_pause();
	assert(release_calls == 2);
	psp_audio_resume();
	assert(reserve_calls == 4);
	memset(captured, 0, sizeof(captured));
	captured_frames = 0;
	output_calls = 0;
	psp_audio_submit(batch, BLOCK);
	assert(output_calls == 1 && captured_frames == BLOCK);
	assert(memcmp(captured, batch, BLOCK * 2 * sizeof(int16_t)) == 0);

	/* A hardware error releases the broken channel and prevents repeat failures. */
	fail_next_output = 1;
	psp_audio_submit(batch, BLOCK);
	assert(release_calls == 3);
	int calls_after_error = output_calls;
	psp_audio_submit(batch, BLOCK);
	assert(output_calls == calls_after_error);
	psp_audio_resume();
	assert(reserve_calls == 5);
	psp_audio_shutdown();
	assert(release_calls == 4);
	puts("PSP audio FIFO: sample continuity, fixed blocks, reserve/output recovery, pause reset: PASS");
	return 0;
}
