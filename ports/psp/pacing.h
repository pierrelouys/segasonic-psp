/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef SEGASONIC_PSP_PACING_H
#define SEGASONIC_PSP_PACING_H

#include <stdbool.h>
#include <stdint.h>

typedef struct s32_psp_frame_pacer
{
    uint32_t emulation_rate;
    uint32_t presentation_rate;
    uint32_t period;
    uint32_t next_frame_index;
    uint64_t planned_frames;
    uint64_t skipped_pictures;
    uint64_t recent_work[30];
    uint64_t recent_work_total;
    uint32_t recent_work_count;
    uint32_t recent_work_next;
    bool fallback_every_frame;
} s32_psp_frame_pacer;

/* The PSP LCD runs at approximately 60 Hz. The requested 30 Hz policy only
   skips alternate pictures after every sample in a rolling 30-frame work window
   fits comfortably within the 60 Hz budget. Otherwise it presents every produced
   frame to avoid compounding an overloaded simulation's slowdown. */
bool s32_psp_frame_pacer_init(s32_psp_frame_pacer *pacer,
    uint32_t emulation_rate, uint32_t presentation_rate);
/* Plans the next emulated frame and the frame after it. The initial emulated
   frame is already planned as visible; call this once after each completed frame. */
void s32_psp_frame_pacer_record_work(s32_psp_frame_pacer *pacer,
    uint64_t work_ticks, uint64_t timer_frequency);
uint32_t s32_psp_frame_pacer_effective_period(const s32_psp_frame_pacer *pacer);
void s32_psp_frame_pacer_plan(s32_psp_frame_pacer *pacer,
    bool *this_frame, bool *next_frame);

#endif
