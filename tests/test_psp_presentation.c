#include "presentation.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    s32_psp_fit_rect fit;
    assert(s32_psp_calculate_fit_rect(320, 224, 320, 480, 272, &fit));
    assert(fit.source_x == 0 && fit.source_width == 320);
    assert(fit.x == 46 && fit.y == 0 && fit.width == 388 && fit.height == 272);
    assert(s32_psp_calculate_fit_rect(416, 224, 398, 480, 272, &fit));
    assert(fit.source_x == 9 && fit.source_width == 398);
    assert(fit.x == 0 && fit.y == 1 && fit.width == 479 && fit.height == 270);
    assert(!s32_psp_calculate_fit_rect(0, 224, 320, 480, 272, &fit));
    static uint16_t source[416 * 224];
    static uint16_t output[512 * 272];

    for (int y = 0; y < 224; y++)
        for (int x = 0; x < 416; x++)
            source[y * 416 + x] = (uint16_t)(1 + x + y * 416);

    /* The regular 320x224 image fits the PSP screen by height: 388x272 at x=46. */
    assert(s32_psp_scale_frame_565(source, 320, 224, 416, 320,
        output, 480, 272, 512));
    assert(output[0] == 0u);
    assert(output[46] == source[0]);
    assert(output[46 + 387] == source[319]);
    assert(output[45] == 0u && output[434] == 0u);
    assert(output[(271 * 512) + 46] == source[(223 * 416)]);

    /* Wide mode crops 416 to 398, fits width at 480x270 and centers vertically. */
    assert(s32_psp_scale_frame_565(source, 416, 224, 416, 398,
        output, 480, 272, 512));
    assert(output[0] == 0u && output[512] == source[9]);
    assert(output[(271 * 512)] == 0u);

    /* Invalid dimensions and strides are rejected. */
    assert(!s32_psp_scale_frame_565(source, 416, 224, 415, 398,
        output, 480, 272, 512));
    assert(!s32_psp_scale_frame_565(source, 416, 224, 416, 0,
        output, 480, 272, 512));

    memset(output, 0x5a, sizeof(output));
    s32_psp_draw_fps_hud_565(output, 480, 272, 512, 29);
    /* The HUD background and first lit pixel of the F glyph are restored. */
    assert(output[6 * 512 + 384] == 0x0000u);
    assert(output[10 * 512 + 388] == 0xffffu);
    puts("PSP fit-scaling and FPS HUD tests: PASS");
    return 0;
}
