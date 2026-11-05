/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef TEST_PSP_AUDIO_H
#define TEST_PSP_AUDIO_H
#define PSP_AUDIO_FORMAT_STEREO 0
#define PSP_AUDIO_NEXT_CHANNEL (-1)
#define PSP_AUDIO_VOLUME_MAX 0x8000
#define PSP_AUDIO_SAMPLE_ALIGN(s) (((s) + 63) & ~63)
int sceAudioChReserve(int channel, int samplecount, int format);
int sceAudioChRelease(int channel);
int sceAudioOutputPannedBlocking(int channel, int leftvol, int rightvol, void *buf);
#endif
