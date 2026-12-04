/* SPDX-License-Identifier: BSD-3-Clause */
#include "audio.h"
#include "psp_log.h"

#include <pspaudio.h>
#include <stdio.h>
#include <string.h>

#define PSP_AUDIO_BLOCK_FRAMES PSP_AUDIO_SAMPLE_ALIGN(1024)

/* One stereo channel feeds the PSP's two PCM endpoints and hardware mixer. */

static int channel = -1;
static int16_t fifo[PSP_AUDIO_BLOCK_FRAMES * 2];
/* sceAudioOutputPannedBlocking queues a DMA-backed block. Keep the submitted
   block alive while the next block is prepared, as PSPSDK's audio library does. */
static int16_t output_buffers[2][PSP_AUDIO_BLOCK_FRAMES * 2];
static unsigned output_index;
static size_t fifo_frames;

int psp_audio_init(void)
{
	channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, PSP_AUDIO_BLOCK_FRAMES, PSP_AUDIO_FORMAT_STEREO);
	fifo_frames = 0;
	output_index = 0;
	return channel;
}

static int psp_audio_output(const int16_t *samples)
{
	int16_t *output = output_buffers[output_index];
	int result;

	memcpy(output, samples, PSP_AUDIO_BLOCK_FRAMES * 2 * sizeof(*output));
	result = sceAudioOutputPannedBlocking(channel, PSP_AUDIO_VOLUME_MAX, PSP_AUDIO_VOLUME_MAX, output);
	if (result >= 0)
	{
		output_index ^= 1;
		return 0;
	}

	S32_LOG( "PSP audio output failed: 0x%08X\n", (unsigned int)result);
	sceAudioChRelease(channel);
	channel = -1;
	fifo_frames = 0;
	output_index = 0;
	return result;
}

void psp_audio_submit(const int16_t *samples, size_t frames)
{
	if (channel < 0 || !samples || !frames)
		return;

	/* Keep only an incomplete hardware block; completed blocks are copied once
	   into the alternating output buffers that keep in-flight DMA data intact. */
	if (fifo_frames)
	{
		size_t needed = PSP_AUDIO_BLOCK_FRAMES - fifo_frames;
		size_t take = frames < needed ? frames : needed;
		memcpy(fifo + fifo_frames * 2, samples, take * 2 * sizeof(*samples));
		fifo_frames += take;
		samples += take * 2;
		frames -= take;
		if (fifo_frames < PSP_AUDIO_BLOCK_FRAMES)
			return;
		if (psp_audio_output(fifo) < 0)
			return;
		fifo_frames = 0;
	}

	while (frames >= PSP_AUDIO_BLOCK_FRAMES)
	{
		if (psp_audio_output(samples) < 0)
			return;
		samples += PSP_AUDIO_BLOCK_FRAMES * 2;
		frames -= PSP_AUDIO_BLOCK_FRAMES;
	}

	if (frames)
	{
		memcpy(fifo, samples, frames * 2 * sizeof(*samples));
		fifo_frames = frames;
	}
}

void psp_audio_pause(void)
{
	if (channel >= 0)
	{
		sceAudioChRelease(channel);
		channel = -1;
	}
	fifo_frames = 0;
	output_index = 0;
}

void psp_audio_resume(void)
{
	if (channel < 0)
	{
		channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, PSP_AUDIO_BLOCK_FRAMES, PSP_AUDIO_FORMAT_STEREO);
		output_index = 0;
		if (channel < 0)
			S32_LOG( "PSP audio channel could not be reserved: 0x%08X\n", (unsigned int)channel);
	}
	fifo_frames = 0;
}

void psp_audio_shutdown(void)
{
	psp_audio_pause();
}
