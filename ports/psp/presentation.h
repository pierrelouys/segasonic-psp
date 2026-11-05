/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef SEGASONIC_PSP_PRESENTATION_H
#define SEGASONIC_PSP_PRESENTATION_H

#include <stdbool.h>
#include <stdint.h>

typedef struct s32_psp_fit_rect
{
    int source_x;
    int source_width;
    int x, y, width, height;
} s32_psp_fit_rect;

/* Calculate the former SDL fit-inside geometry without rasterizing pixels.
   The returned source interval is centered when picture_width crops the source. */
bool s32_psp_calculate_fit_rect(int source_width, int source_height,
    int picture_width, int output_width, int output_height,
    s32_psp_fit_rect *rect);

/* Host-only reference scaler for differential tests; deliberately excluded
   from the PSP binary so full-frame CPU resampling cannot return unnoticed. */
#ifndef __PSP__
bool s32_psp_scale_frame_565(const uint16_t *source,
    int source_width, int source_height, int source_stride,
    int picture_width, uint16_t *destination,
    int output_width, int output_height, int destination_stride);
#endif

/* Draw the legacy top-right FPS HUD into an RGB565 output canvas. */
void s32_psp_draw_fps_hud_565(uint16_t *pixels, int width, int height,
    int stride_pixels, unsigned fps);

#endif
