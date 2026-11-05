/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef SEGASONIC_PSP_AUDIO_H
#define SEGASONIC_PSP_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* Native PSP stereo PCM output. The mixer supplies 44.1 kHz signed 16-bit
   interleaved samples in arbitrary frame-sized batches. Init returns a channel ID
   or a negative sceAudio error. */
int psp_audio_init(void);
void psp_audio_submit(const int16_t *samples, size_t frames);
void psp_audio_pause(void);
void psp_audio_resume(void);
void psp_audio_shutdown(void);

#endif
