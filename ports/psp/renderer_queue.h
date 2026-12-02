/* SPDX-License-Identifier: BSD-3-Clause
 * PSP renderer command interface.
 *
 * The queue deliberately has no SDL or PSPSDK dependency. It describes work in
 * terms of texture resources, source/destination rectangles, palette state and
 * raster state. The PSP backend submits these commands directly through the
 * port-owned GU display list; SDL remains responsible only for non-video services.
 */
#ifndef SEGASONIC_PSP_RENDERER_QUEUE_H
#define SEGASONIC_PSP_RENDERER_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define S32_PSP_RENDER_QUEUE_CAPACITY 64u

typedef enum s32_psp_texture_format
{
    S32_PSP_TEXTURE_UNKNOWN = 0, /* backend-managed resource (SDL compatibility path) */
    S32_PSP_TEXTURE_PSM_T4,
    S32_PSP_TEXTURE_PSM_T8,
    S32_PSP_TEXTURE_ABGR1555,
    S32_PSP_TEXTURE_BGR565,
    S32_PSP_TEXTURE_RGBA8888
} s32_psp_texture_format;

enum
{
    S32_PSP_TEXTURE_SWIZZLED = 1u << 0,
    S32_PSP_TEXTURE_EXTERNAL = 1u << 1,
    S32_PSP_TEXTURE_SPRITES = 1u << 2    /* with EXTERNAL: the handle is an s32_video_gu_sprite_group */
};

typedef enum s32_psp_blend_mode
{
    S32_PSP_BLEND_NONE = 0,
    S32_PSP_BLEND_ALPHA,
    S32_PSP_BLEND_HALF,
    S32_PSP_BLEND_ADD,
    S32_PSP_BLEND_SUBTRACT
} s32_psp_blend_mode;

enum
{
    S32_PSP_DRAW_CLIP = 1u << 0,
    S32_PSP_DRAW_FLIP_X = 1u << 1,
    S32_PSP_DRAW_FLIP_Y = 1u << 2,
    S32_PSP_DRAW_TRANSPARENT_ZERO = 1u << 3
};

typedef struct s32_psp_rect
{
    int32_t x, y, w, h;
} s32_psp_rect;

/* A texture is referenced by an opaque backend handle. Native PSP resources
   provide a GE-visible pixel pointer and explicit storage geometry. */
typedef struct s32_psp_texture_ref
{
    const void *handle;
    const void *pixels;
    uint32_t data_size;
    uint16_t width, height;
    uint16_t storage_width, storage_height;
    uint8_t format;
    uint8_t flags;
} s32_psp_texture_ref;

typedef struct s32_psp_draw_command
{
    s32_psp_texture_ref texture;
    s32_psp_rect source;
    s32_psp_rect destination;
    s32_psp_rect clip;
    const uint16_t *palette;
    uint32_t palette_epoch;
    uint16_t palette_entries;
    uint16_t palette_base;
    uint8_t palette_shift;
    uint8_t palette_mask;
    uint8_t priority;
    uint8_t alpha;
    uint8_t blend;
    uint8_t flags;
} s32_psp_draw_command;

typedef struct s32_psp_draw_backend
{
    void *userdata;
    bool (*begin)(void *userdata);
    bool (*submit)(void *userdata, const s32_psp_draw_command *command);
    bool (*end)(void *userdata);
} s32_psp_draw_backend;

typedef struct s32_psp_draw_queue
{
    s32_psp_draw_command commands[S32_PSP_RENDER_QUEUE_CAPACITY];
    uint32_t count;
    uint32_t high_water;
    uint64_t rejected;
} s32_psp_draw_queue;

typedef struct s32_psp_draw_stats
{
    uint64_t commands;
    uint64_t batches;
    uint64_t texture_changes;
    uint64_t palette_changes;
    uint64_t rejected_commands;
    uint64_t begin_failures;
    uint64_t submit_failures;
    uint64_t end_failures;
    uint32_t last_queue_count;
    uint32_t queue_high_water;
} s32_psp_draw_stats;

void s32_psp_draw_queue_reset(s32_psp_draw_queue *queue);
bool s32_psp_draw_queue_push(s32_psp_draw_queue *queue,
    const s32_psp_draw_command *command);
/* Owns one backend frame: begin(), submit() in insertion order, then end().
   end() is always called after a successful begin(), even on submit failure.
   On failure the queue is retained for diagnosis/fallback; submissions already
   accepted by the backend cannot be rolled back. On success it is emptied.
   Stats accumulate until explicitly zeroed by caller. */
bool s32_psp_draw_queue_flush(s32_psp_draw_queue *queue,
    const s32_psp_draw_backend *backend, s32_psp_draw_stats *stats);

#ifdef __cplusplus
}
#endif
#endif
