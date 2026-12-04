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
/* Output filter, 0-5: SHARP, BILINEAR, SOFT, SOFTER, SUPER, ULTRA (see video.c); takes effect on the next frame. */
void s32_psp_video_set_filter(int filter);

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

/* GE-path instrument buckets (microseconds are wall time inside the named stage; counts are per report window). */
typedef struct s32_psp_ge_stats
{
    uint64_t gpu_wait_us;        /* sceGuSync for the previous frame's list: GE time not hidden behind CPU work */
    uint64_t scanout_us;         /* SetFrameBuf / VBlank bookkeeping after the GE finished */
    uint64_t begin_us;           /* list start + composition target clear */
    uint64_t sprite_build_us;    /* CPU building the sprite-buffer pass (vertices, CLUTs, state) */
    uint64_t tile_build_us;      /* CPU building the tile-layer passes */
    uint64_t group_pass_us;      /* CPU building the sprite-group resolve passes */
    uint64_t output_us;          /* output quad + HUD + finish */
    uint64_t gpu_wait_long;      /* waits over 1 ms */
    uint64_t waits;
    uint64_t tile_quads, tile_runs, tile_clut_loads, tile_texbinds, tile_pixels;
    uint64_t tile_opaque_layers, tile_blended_layers;
    uint64_t sbuf_quads, sbuf_batches, sbuf_clut_loads, sbuf_clut_entries, sbuf_texbinds, sbuf_pixels;
    uint64_t group_passes, group_pixels;
    uint64_t group_rects, group_bbox_pixels;        /* resolve rectangles drawn, and what their bounding boxes would have covered */
    uint64_t batches_before_merge, sbuf_shadow_quads, sbuf_ram_quads;
    uint64_t overlap_us;         /* CPU time between sceGuFinish and the wait: GE work hidden behind the CPU */
    uint64_t latency_us;         /* sceGuFinish to GE done, including the wait */
    uint64_t wait_hist[6];       /* waits: <1, 1-3, 3-6, 6-10, 10-16.7, over 16.7 ms */
    uint64_t cached_frames;      /* frames presented from the retained target (no layer or sprite draws) */
    uint64_t worst_wait_us;      /* the slowest wait in the window, with what that frame drew */
    uint64_t worst_tile_quads, worst_tile_px, worst_sbuf_quads, worst_sbuf_batches, worst_sbuf_px, worst_group_px;
    uint64_t frames;
} s32_psp_ge_stats;
void s32_psp_video_ge_stats_read_reset(s32_psp_ge_stats *out);

/* VBlank count is read from the display engine; the value wraps naturally. */
uint32_t s32_psp_video_vcount(void);

#endif
