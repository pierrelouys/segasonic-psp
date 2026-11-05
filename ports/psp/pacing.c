/* SPDX-License-Identifier: BSD-3-Clause */
#include "pacing.h"

#include <string.h>

bool s32_psp_frame_pacer_init(s32_psp_frame_pacer *pacer,
    uint32_t emulation_rate, uint32_t presentation_rate)
{
    if (!pacer || !emulation_rate || !presentation_rate ||
        (presentation_rate != 30u && presentation_rate != 60u) ||
        presentation_rate > emulation_rate || emulation_rate % presentation_rate != 0u)
        return false;
    memset(pacer, 0, sizeof(*pacer));
    pacer->emulation_rate = emulation_rate;
    pacer->presentation_rate = presentation_rate;
    pacer->period = emulation_rate / presentation_rate;
    /* Start by drawing every produced emulated frame. Only begin skipping
       pictures after measured CPU work proves that 60 Hz simulation has headroom. */
    pacer->fallback_every_frame = pacer->period > 1u;
    /* Frame zero is already about to be shown when the emulator starts. */
    pacer->next_frame_index = 1u;
    return true;
}

void s32_psp_frame_pacer_record_work(s32_psp_frame_pacer *pacer,
    uint64_t work_ticks, uint64_t timer_frequency)
{
    uint64_t budget, worst = 0;
    if (!pacer || !pacer->period || !timer_frequency)
        return;

    if (pacer->recent_work_count == 30u)
        pacer->recent_work_total -= pacer->recent_work[pacer->recent_work_next];
    else
        pacer->recent_work_count++;
    pacer->recent_work[pacer->recent_work_next] = work_ticks;
    pacer->recent_work_total += work_ticks;
    pacer->recent_work_next = (pacer->recent_work_next + 1u) % 30u;

    if (pacer->period <= 1u || pacer->recent_work_count < 30u)
        return;

    budget = timer_frequency / pacer->emulation_rate;
    /* A stable 30 Hz presentation still requires every emulation step to fit
       comfortably inside the 60 Hz slot. An average can hide recurring spikes,
       so use the worst sample in the rolling 30-frame window. */
    for (uint32_t i = 0; i < pacer->recent_work_count; i++)
        if (pacer->recent_work[i] > worst)
            worst = pacer->recent_work[i];
    if (!pacer->fallback_every_frame && worst >= budget)
        pacer->fallback_every_frame = true;
    else if (pacer->fallback_every_frame && worst < budget * 90u / 100u)
        pacer->fallback_every_frame = false;
}

uint32_t s32_psp_frame_pacer_effective_period(const s32_psp_frame_pacer *pacer)
{
    if (!pacer || !pacer->period)
        return 1u;
    return pacer->fallback_every_frame ? 1u : pacer->period;
}

void s32_psp_frame_pacer_plan(s32_psp_frame_pacer *pacer,
    bool *this_frame, bool *next_frame)
{
    bool show_this, show_next;
    uint32_t period;
    if (!pacer || !pacer->period)
    {
        if (this_frame) *this_frame = true;
        if (next_frame) *next_frame = true;
        return;
    }
    period = s32_psp_frame_pacer_effective_period(pacer);
    show_this = pacer->next_frame_index % period == 0u;
    show_next = (pacer->next_frame_index + 1u) % period == 0u;
    if (this_frame) *this_frame = show_this;
    if (next_frame) *next_frame = show_next;
    pacer->planned_frames++;
    if (!show_this) pacer->skipped_pictures++;
    pacer->next_frame_index++;
}
