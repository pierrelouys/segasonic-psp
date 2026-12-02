/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef SEGASONIC_PSP_VIDEO_H
#define SEGASONIC_PSP_VIDEO_H

#include <stdbool.h>
#include <stdint.h>

#define S32_PSP_SCREEN_WIDTH 480
#define S32_PSP_SCREEN_HEIGHT 272
#define S32_PSP_FRAMEBUFFER_STRIDE 512

/* Owns the PSP GU and display framebuffer lifecycle. SDL's video subsystem
   must not be initialized by the PSP frontend when this module is active. */
int s32_psp_video_init(void);
void s32_psp_video_shutdown(void);
bool s32_psp_video_is_initialized(void);

/* Uploads an unchanged RGB565 source into a padded GU texture and draws one
   hardware-scaled textured quad using the old SDL fit-inside geometry. The FPS
   HUD is drawn into the small source texture, not a screen-sized CPU canvas.
   `stride_pixels` is the source row stride, not the visible width. */
bool s32_psp_video_present_565(const uint16_t *pixels,
    int width, int height, int stride_pixels, int picture_width);
/* Native mixer lifecycle: begin selects/clears the next GE framebuffer, draw submits
   one ordered ABGR1555 rectangle, and end submits/presents the completed scene. */
bool s32_psp_video_begin_composition(int source_width, int picture_width);
bool s32_psp_video_draw_abgr1555(const uint16_t *pixels,
    int width, int height, int storage_width, int storage_height, bool texture_dirty,
    int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh, unsigned alpha);
/* One layer drawn from the tile atlas (an s32_video_gu_tile_layer), in the composition's order and blend; alpha as
   for draw_abgr1555. */
bool s32_psp_video_draw_tile_layer(const void *layer, unsigned alpha);
/* One priority group's sprites (an s32_video_gu_sprite_group) drawn from the resident sprite atlas pages, each a
   textured quad with the group's colors as the CLUT; alpha as for draw_abgr1555. */
bool s32_psp_video_draw_sprites(const void *pass, unsigned alpha);
/* what the last failed composition step was (for the abort message) */
const char *s32_psp_video_failure(void);
/* Draw a frame's sprites (an s32_video_gu_sprite_set) into the GE sprite buffer; right after begin_composition */
bool s32_psp_video_render_sprite_buffer(const void *set);
bool s32_psp_video_end_composition(void);
/* Present the retained native-resolution GE target when the source composition
   key and sprite rows are unchanged. No layer/sprite draw commands are issued. */
bool s32_psp_video_present_cached_composition(int source_width, int picture_width);
bool s32_psp_video_cancel_composition(void);
/* end_composition and present_cached_composition only finish the display list; the GE
   keeps running while the CPU does other work. complete_pending waits for it and queues
   the frame for scanout. Anything that writes GE-read textures or reuses the list/frame
   texture must call it first; begin/present entry points already do. No-op if idle. */
bool s32_psp_video_gpu_pending(void);
bool s32_psp_video_complete_pending(void);
void s32_psp_video_set_fps(unsigned fps);
/* Pace the 60 Hz simulation against VBlank only when this frame completed
   before the next refresh. Late frames never incur an additional full VBlank wait. */
bool s32_psp_video_wait_for_vblank_if_early(void);

/* VBlank count is read from the display engine; the value wraps naturally. */
uint32_t s32_psp_video_vcount(void);

#endif
