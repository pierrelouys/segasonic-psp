#include "pacing.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    s32_psp_frame_pacer pacer;
    bool current, next;

    assert(s32_psp_frame_pacer_init(&pacer, 60u, 30u));
    /* At startup do not compound an already slow simulation with another skip. */
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 1u);
    for (int i = 0; i < 12; i++)
    {
        s32_psp_frame_pacer_plan(&pacer, &current, &next);
        assert(current && next);
    }

    /* A 20 ms work interval cannot sustain 60 Hz; continue showing each produced frame. */
    for (int i = 0; i < 30; i++)
        s32_psp_frame_pacer_record_work(&pacer, 20000u, 1000000u);
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 1u);

    /* The average alone is insufficient: a single recent spike prevents a
       30 Hz presentation cadence from being enabled. */
    for (int i = 0; i < 29; i++)
        s32_psp_frame_pacer_record_work(&pacer, 10000u, 1000000u);
    s32_psp_frame_pacer_record_work(&pacer, 16000u, 1000000u);
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 1u);

    /* Only after the worst sample in a full rolling window has headroom do we
       skip alternate pictures. */
    for (int i = 0; i < 30; i++)
        s32_psp_frame_pacer_record_work(&pacer, 14000u, 1000000u);
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 2u);
    {
        unsigned visible = 0u;
        for (int i = 0; i < 600; i++)
        {
            s32_psp_frame_pacer_plan(&pacer, &current, &next);
            if (current) visible++;
        }
        assert(visible == 300u);
    }

    /* A single over-budget sample immediately disables alternate-frame skips. */
    s32_psp_frame_pacer_record_work(&pacer, 20000u, 1000000u);
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 1u);
    for (int i = 0; i < 29; i++)
        s32_psp_frame_pacer_record_work(&pacer, 14000u, 1000000u);
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 1u);

    assert(s32_psp_frame_pacer_init(&pacer, 60u, 60u));
    assert(s32_psp_frame_pacer_effective_period(&pacer) == 1u);
    for (int i = 0; i < 8; i++)
    {
        s32_psp_frame_pacer_plan(&pacer, &current, &next);
        assert(current && next);
    }
    assert(pacer.skipped_pictures == 0u);

    assert(!s32_psp_frame_pacer_init(&pacer, 60u, 25u));
    assert(!s32_psp_frame_pacer_init(NULL, 60u, 30u));
    puts("PSP adaptive frame pacing tests: PASS");
    return 0;
}
