/* SPDX-License-Identifier: BSD-3-Clause */
#include "presentation.h"

#include <stdio.h>
#include <string.h>


bool s32_psp_calculate_fit_rect(int source_width, int source_height,
    int picture_width, int output_width, int output_height,
    s32_psp_fit_rect *rect)
{
    int crop_width;
    double scale;
    if (!rect || source_width <= 0 || source_height <= 0 ||
        picture_width <= 0 || output_width <= 0 || output_height <= 0)
        return false;

    crop_width = source_width < picture_width ? source_width : picture_width;
    scale = (double)output_width / (double)crop_width;
    if ((double)output_height / (double)source_height < scale)
        scale = (double)output_height / (double)source_height;

    rect->source_x = (source_width - crop_width) / 2;
    rect->source_width = crop_width;
    rect->width = (int)((double)crop_width * scale);
    rect->height = (int)((double)source_height * scale);
    if (rect->width < 1 || rect->height < 1 ||
        rect->width > output_width || rect->height > output_height)
        return false;
    rect->x = (output_width - rect->width) / 2;
    rect->y = (output_height - rect->height) / 2;
    return true;
}

#ifndef __PSP__
/* Host-only pixel reference for geometry/nearest-neighbour differential tests.
   The PSP binary must not carry or accidentally call a CPU full-frame scaler. */
bool s32_psp_scale_frame_565(const uint16_t *source,
    int source_width, int source_height, int source_stride,
    int picture_width, uint16_t *destination,
    int output_width, int output_height, int destination_stride)
{
    int crop_width, source_x, shown_width, shown_height, shown_x, shown_y;
    double scale;

    if (!source || !destination || source_width <= 0 || source_height <= 0 ||
        source_stride < source_width || picture_width <= 0 ||
        output_width <= 0 || output_height <= 0 ||
        destination_stride < output_width)
        return false;

    crop_width = source_width < picture_width ? source_width : picture_width;
    source_x = (source_width - crop_width) / 2;
    scale = (double)output_width / (double)crop_width;
    if ((double)output_height / (double)source_height < scale)
        scale = (double)output_height / (double)source_height;

    /* Match the previous SDL destination-rectangle calculation (truncate). */
    shown_width = (int)((double)crop_width * scale);
    shown_height = (int)((double)source_height * scale);
    if (shown_width < 1 || shown_height < 1 ||
        shown_width > output_width || shown_height > output_height)
        return false;
    shown_x = (output_width - shown_width) / 2;
    shown_y = (output_height - shown_height) / 2;

    for (int y = 0; y < output_height; y++)
        memset(destination + (size_t)y * (size_t)destination_stride, 0,
            (size_t)output_width * sizeof(*destination));

    /* Fixed-point nearest-neighbour mapping avoids per-pixel divisions on Allegrex. */
    {
        const uint32_t step_x = (uint32_t)(((uint64_t)crop_width << 16) / (unsigned)shown_width);
        const uint32_t step_y = (uint32_t)(((uint64_t)source_height << 16) / (unsigned)shown_height);
        uint32_t source_y_fp = 0;
        for (int y = 0; y < shown_height; y++)
        {
            const int source_y = (int)(source_y_fp >> 16);
            const uint16_t *source_row = source + (size_t)source_y * (size_t)source_stride + source_x;
            uint16_t *destination_row = destination + (size_t)(shown_y + y) * (size_t)destination_stride + shown_x;
            uint32_t source_x_fp = 0;
            for (int x = 0; x < shown_width; x++)
            {
                destination_row[x] = source_row[source_x_fp >> 16];
                source_x_fp += step_x;
            }
            source_y_fp += step_y;
        }
    }
    return true;
}
#endif

static void fill_rect(uint16_t *pixels, int width, int height, int stride,
    int x, int y, int rect_width, int rect_height, uint16_t color)
{
    if (x < 0) { rect_width += x; x = 0; }
    if (y < 0) { rect_height += y; y = 0; }
    if (x + rect_width > width) rect_width = width - x;
    if (y + rect_height > height) rect_height = height - y;
    if (rect_width <= 0 || rect_height <= 0)
        return;
    for (int row = 0; row < rect_height; row++)
    {
        uint16_t *out = pixels + (size_t)(y + row) * (size_t)stride + x;
        for (int col = 0; col < rect_width; col++)
            out[col] = color;
    }
}

void s32_psp_draw_fps_hud_565(uint16_t *pixels, int width, int height,
    int stride_pixels, unsigned fps)
{
    static const char characters[] = "0123456789FPS ";
    static const uint8_t glyphs[14][7] = {
        { 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e },
        { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e },
        { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f },
        { 0x1e, 0x01, 0x01, 0x0e, 0x01, 0x01, 0x1e },
        { 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02 },
        { 0x1f, 0x10, 0x10, 0x1e, 0x01, 0x01, 0x1e },
        { 0x0e, 0x10, 0x10, 0x1e, 0x11, 0x11, 0x0e },
        { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
        { 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e },
        { 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x01, 0x0e },
        { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10 },
        { 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10 },
        { 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e },
        { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }
    };
    char label[8];
    const int scale = height >= 224 ? 2 : 1;
    const int bg_width = 41 * scale + 8;
    const int bg_height = 7 * scale + 8;
    const int bg_x = width - bg_width - 6;
    const int bg_y = 6;

    if (!pixels || width <= 0 || height <= 0 || stride_pixels < width)
        return;

    snprintf(label, sizeof(label), "FPS %3u", fps > 999u ? 999u : fps);
    fill_rect(pixels, width, height, stride_pixels,
        bg_x, bg_y, bg_width, bg_height, 0x0000u);

    for (int character = 0; character < 7; character++)
    {
        const char *found = strchr(characters, label[character]);
        const unsigned glyph_index = found ? (unsigned)(found - characters) : 13u;
        for (int gy = 0; gy < 7; gy++)
        {
            for (int gx = 0; gx < 5; gx++)
            {
                if (glyphs[glyph_index][gy] & (1u << (4 - gx)))
                    fill_rect(pixels, width, height, stride_pixels,
                        bg_x + 4 + (character * 6 + gx) * scale,
                        bg_y + 4 + gy * scale, scale, scale, 0xffffu);
            }
        }
    }
}
