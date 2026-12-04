/* SPDX-License-Identifier: BSD-3-Clause */
#include "video.h"
#include <psputils.h>
#include "presentation.h"
#include "s32/sprite_pager.h"
#include "s32/video.h"

#include <stdio.h>
#include <string.h>

#ifdef __PSP__
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspkernel.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PSP_GU_LIST_WORDS (128u * 1024u)    /* tile layers' quads (20 bytes a cell), sprite batches, their CLUTs */
#define PSP_GU_LIST_RESERVE (16u * 1024u)  /* kept for the frame's last pass (output quad, HUD, FINISH) */

static unsigned int gu_list[PSP_GU_LIST_WORDS] __attribute__((aligned(16)));
static const char *failure_stage = "";

const char *s32_psp_video_failure(void)
{
    return failure_stage;
}

/* sceGuGetMemory moves the GE's stall address past the block it hands out and never fails, so a list that runs
   past its buffer would be executed as garbage. Check first; a frame that does not fit is reported, not run. */
static void *gu_alloc(unsigned bytes)
{
    if ((unsigned)sceGuCheckList() + bytes + 8u + PSP_GU_LIST_RESERVE > PSP_GU_LIST_WORDS * 4u)
    {
        failure_stage = "display list full";
        return NULL;
    }
    return sceGuGetMemory((int)bytes);
}
static void *frame_buffers[3];
static void *front_buffer_offset;
static void *draw_buffer_offset;
static void *spare_buffer_offset;
static void *pending_buffer_offset;
static void *composition_target_offset;
static void *sprite_buffer_offset;   /* the GE sprite buffer (PSM_8888) in VRAM */
static int composition_width;
static uint32_t pending_vblank_count;
static bool pending_buffer_valid;
static bool initialized;
static unsigned display_fps;
static uint32_t last_vblank_count;
/* PSP GU texture dimensions must be powers of two. The source is copied row-wise
   without scaling into this 512x256 PSM_5650 texture; the GE performs all fitting. */
#define PSP_FRAME_TEXTURE_WIDTH 512
#define PSP_FRAME_TEXTURE_HEIGHT 256
static uint16_t frame_texture[PSP_FRAME_TEXTURE_WIDTH * PSP_FRAME_TEXTURE_HEIGHT]
    __attribute__((aligned(64)));
typedef struct s32_psp_textured_vertex
{
    float u, v;
    float x, y, z;
} s32_psp_textured_vertex;

/* Composition quads are drawn as vertical strips of this many source texels.
   The SDK's GU speed sample ("advancedSpriteBlit") slices blits to keep the
   GE's texture-cache working set small; strip edges are aligned to multiples
   of this width in texture space. Applies only to unscaled (1:1) copies. */
#define PSP_COMPOSITION_STRIP_WIDTH 32
static bool composition_active;
static s32_psp_fit_rect composition_fit;
static int composition_crop_x;
static int composition_picture_width;
static int composition_fps;
static const uint16_t *bound_abgr1555_pixels;
static int bound_abgr1555_width, bound_abgr1555_height;

static void *absolute_framebuffer_address(void *offset)
{
    return (void *)((uintptr_t)sceGeEdramGetAddr() + (uintptr_t)offset);
}

static bool wait_next_vblank(uint32_t *vcount)
{
    const uint32_t before = (uint32_t)sceDisplayGetVcount();
    uint32_t after = before;

    /* Some firmware/API paths can return immediately when called while the
       LCD is already in VBlank. Require the counter to advance, not just the
       wait call to return. */
    do
    {
        if (sceDisplayWaitVblankStart() < 0)
            return false;
        after = (uint32_t)sceDisplayGetVcount();
    } while (after == before);

    if (vcount)
        *vcount = after;
    return true;
}

static void *other_free_buffer(void *front, void *draw)
{
    for (unsigned i = 0; i < 3; i++)
        if (frame_buffers[i] != front && frame_buffers[i] != draw)
            return frame_buffers[i];
    return NULL;
}

/* A composition list has been finished (sceGuFinish) and may still be executing
   on the GE. Its draw buffer has not yet been queued for scanout, and its textures
   and display-list memory must not be touched until s32_psp_video_complete_pending(). */
static bool gpu_pending;

static s32_psp_ge_stats ge_stats;
static s32_psp_ge_stats frame_start_stats;    /* the counters when the frame in flight began */
static struct
{
    uint64_t tile_quads, tile_px, sbuf_quads, sbuf_batches, sbuf_px, group_px;
} frame_in_flight;
static uint64_t finish_time_us;
#define GE_NOW() ((uint64_t)sceKernelGetSystemTimeWide())

void s32_psp_video_ge_stats_read_reset(s32_psp_ge_stats *out)
{
    if (out)
        *out = ge_stats;
    memset(&ge_stats, 0, sizeof(ge_stats));
    memset(&frame_start_stats, 0, sizeof(frame_start_stats));
}

/* Queue the completed buffer for the next VBlank and choose a safe target for
   the next frame. With three buffers, we can render while the current front
   buffer is scanned out and a newer frame is pending. If a VBlank races the
   SetFrameBuf call, wait one refresh to remove any ambiguity before reusing
   the old buffer. */
static bool schedule_completed_buffer(void)
{
    void *completed = draw_buffer_offset;
    void *reusable;
    const uint32_t before = (uint32_t)sceDisplayGetVcount();
    uint32_t after;
    int result;

    if (pending_buffer_valid)
    {
        if (before != pending_vblank_count)
        {
            /* Previous pending buffer is now the active front; old front is free. */
            reusable = front_buffer_offset;
            front_buffer_offset = pending_buffer_offset;
        }
        else
        {
            /* Previous pending swap has not latched and will be superseded. */
            reusable = pending_buffer_offset;
        }
    }
    else
    {
        reusable = spare_buffer_offset;
    }

    result = sceDisplaySetFrameBuf(absolute_framebuffer_address(completed),
        S32_PSP_FRAMEBUFFER_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_565,
        PSP_DISPLAY_SETBUF_NEXTVSYNC);
    if (result < 0)
        return false;

    after = (uint32_t)sceDisplayGetVcount();
    if (after != before)
    {
        /* The VBlank landed during SetFrameBuf: wait for one definitely-after
           request before using a buffer whose previous role was ambiguous. */
        if (!wait_next_vblank(&after))
            return false;
        front_buffer_offset = completed;
        draw_buffer_offset = reusable;
        spare_buffer_offset = other_free_buffer(front_buffer_offset,
            draw_buffer_offset);
        pending_buffer_offset = NULL;
        pending_buffer_valid = false;
        pending_vblank_count = (uint32_t)sceDisplayGetVcount();
    }
    else
    {
        pending_buffer_offset = completed;
        pending_vblank_count = after;
        pending_buffer_valid = true;
        draw_buffer_offset = reusable;
        spare_buffer_offset = NULL;
    }
    return true;
}

static bool finish_list(void)
{
    const int finish_result = sceGuFinish();
    const int sync_result = sceGuSync(0, 0);
    return finish_result >= 0 && sync_result >= 0;
}

/* Finish the list and let the GE run it while the CPU continues. The matching
   sceGuSync and scanout scheduling happen in s32_psp_video_complete_pending(). */
static bool finish_list_async(void)
{
    if (sceGuFinish() < 0)
        return false;
    gpu_pending = true;
    finish_time_us = GE_NOW();
    frame_in_flight.tile_quads = ge_stats.tile_quads - frame_start_stats.tile_quads;
    frame_in_flight.tile_px = ge_stats.tile_pixels - frame_start_stats.tile_pixels;
    frame_in_flight.sbuf_quads = ge_stats.sbuf_quads - frame_start_stats.sbuf_quads;
    frame_in_flight.sbuf_batches = ge_stats.sbuf_batches - frame_start_stats.sbuf_batches;
    frame_in_flight.sbuf_px = ge_stats.sbuf_pixels - frame_start_stats.sbuf_pixels;
    frame_in_flight.group_px = ge_stats.group_pixels - frame_start_stats.group_pixels;
    return true;
}

bool s32_psp_video_gpu_pending(void)
{
    return gpu_pending;
}

/* Wait for the in-flight composition list, then queue its buffer for scanout.
   Safe to call at any time; does nothing when no list is in flight. */
bool s32_psp_video_complete_pending(void)
{
    if (!gpu_pending)
        return true;
    gpu_pending = false;
    {
        const uint64_t t0 = GE_NOW();
        uint64_t t1;
        const int sync = sceGuSync(0, 0);
        bool ok;

        t1 = GE_NOW();
        ge_stats.gpu_wait_us += t1 - t0;
        ge_stats.waits++;
        if (t1 - t0 > 1000u)
            ge_stats.gpu_wait_long++;
        ge_stats.overlap_us += t0 - finish_time_us;
        ge_stats.latency_us += t1 - finish_time_us;
        {
            const uint64_t w = t1 - t0;

            ge_stats.wait_hist[w < 1000u ? 0 : w < 3000u ? 1 : w < 6000u ? 2 : w < 10000u ? 3 : w < 16700u ? 4 : 5]++;
            if (w > ge_stats.worst_wait_us)
            {
                ge_stats.worst_wait_us = w;
                ge_stats.worst_tile_quads = frame_in_flight.tile_quads;
                ge_stats.worst_tile_px = frame_in_flight.tile_px;
                ge_stats.worst_sbuf_quads = frame_in_flight.sbuf_quads;
                ge_stats.worst_sbuf_batches = frame_in_flight.sbuf_batches;
                ge_stats.worst_sbuf_px = frame_in_flight.sbuf_px;
                ge_stats.worst_group_px = frame_in_flight.group_px;
            }
        }
        if (sync < 0)
            return false;
        ok = schedule_completed_buffer();
        ge_stats.scanout_us += GE_NOW() - t1;
        return ok;
    }
}

int s32_psp_video_init(void)
{
    int result;
    if (initialized)
        return 0;

    /* Refuse to take over a GU instance owned by another subsystem. The PSP
       startup path does not initialize SDL video, so a live GU here is a bug. */
    if (guGetInit())
        return -1;

    result = sceDisplaySetMode(PSP_DISPLAY_MODE_LCD,
        S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT);
    if (result < 0)
        return result;

    result = sceGuInit();
    if (result < 0)
        return result;

    frame_buffers[0] = guGetStaticVramBuffer(
        S32_PSP_FRAMEBUFFER_STRIDE, S32_PSP_SCREEN_HEIGHT, GU_PSM_5650);
    frame_buffers[1] = guGetStaticVramBuffer(
        S32_PSP_FRAMEBUFFER_STRIDE, S32_PSP_SCREEN_HEIGHT, GU_PSM_5650);
    frame_buffers[2] = guGetStaticVramBuffer(
        S32_PSP_FRAMEBUFFER_STRIDE, S32_PSP_SCREEN_HEIGHT, GU_PSM_5650);
    /* Keep the original mixer resolution in one native GE render target. This
       preserves its blend/order semantics and lets the GE scale exactly once. */
    composition_target_offset = guGetStaticVramBuffer(512, 256, GU_PSM_5650);
    /* where the GE draws a frame's sprites before taking them out group by group */
    sprite_buffer_offset = guGetStaticVramBuffer(512, 256, GU_PSM_8888);
    /* The first EDRAM allocation may legitimately have offset zero. Validate
       all subsequent offsets and ensure the four allocations are distinct. */
    if (!frame_buffers[1] || !frame_buffers[2] || !composition_target_offset || !sprite_buffer_offset ||
        frame_buffers[0] == frame_buffers[1] ||
        frame_buffers[0] == frame_buffers[2] ||
        frame_buffers[1] == frame_buffers[2] ||
        composition_target_offset == frame_buffers[0] ||
        composition_target_offset == frame_buffers[1] ||
        composition_target_offset == frame_buffers[2] || !sceGeEdramGetAddr())
    {
        sceGuTerm();
        memset(frame_buffers, 0, sizeof(frame_buffers));
        return -1;
    }
    front_buffer_offset = frame_buffers[0];
    draw_buffer_offset = frame_buffers[1];
    spare_buffer_offset = frame_buffers[2];
    pending_buffer_offset = NULL;
    pending_vblank_count = 0;
    pending_buffer_valid = false;
    result = sceGuStart(GU_DIRECT, gu_list);
    if (result < 0)
    {
        sceGuTerm();
        memset(frame_buffers, 0, sizeof(frame_buffers));
        return result;
    }
    sceGuDrawBuffer(GU_PSM_5650, draw_buffer_offset, S32_PSP_FRAMEBUFFER_STRIDE);
    sceGuDispBuffer(S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT,
        front_buffer_offset, S32_PSP_FRAMEBUFFER_STRIDE);
    sceGuOffset(2048 - S32_PSP_SCREEN_WIDTH / 2,
        2048 - S32_PSP_SCREEN_HEIGHT / 2);
    sceGuViewport(2048, 2048, S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT);
    sceGuScissor(0, 0, S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuClearColor(0xff000000u);
    /* Clear all three buffers before enabling scanout. DrawBufferList changes
       the active GE target without altering the GU swap bookkeeping. */
    for (unsigned i = 0; i < 3; i++)
    {
        sceGuDrawBufferList(GU_PSM_5650, frame_buffers[i],
            S32_PSP_FRAMEBUFFER_STRIDE);
        sceGuClear(GU_COLOR_BUFFER_BIT);
    }
    sceGuDrawBufferList(GU_PSM_5650, composition_target_offset, 512);
    sceGuScissor(0, 0, 512, 256);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuDrawBufferList(GU_PSM_5650, draw_buffer_offset, S32_PSP_FRAMEBUFFER_STRIDE);
    if (!finish_list())
    {
        sceGuTerm();
        memset(frame_buffers, 0, sizeof(frame_buffers));
        return -1;
    }

    /* Set the initially cleared front buffer and wait once at startup before
       enabling the panel. Runtime swaps are asynchronous and triple-buffered. */
    result = sceDisplaySetFrameBuf(absolute_framebuffer_address(front_buffer_offset),
        S32_PSP_FRAMEBUFFER_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_565,
        PSP_DISPLAY_SETBUF_NEXTVSYNC);
    if (result < 0 || !wait_next_vblank(&last_vblank_count))
    {
        sceGuTerm();
        memset(frame_buffers, 0, sizeof(frame_buffers));
        return result < 0 ? result : -1;
    }
    result = sceGuDisplay(GU_TRUE);
    if (result < 0)
    {
        sceGuTerm();
        memset(frame_buffers, 0, sizeof(frame_buffers));
        return result;
    }
    composition_active = false;
    initialized = true;
    return 0;
}

void s32_psp_video_shutdown(void)
{
    if (!initialized)
        return;
    sceGuDisplay(GU_FALSE);
    sceGuSync(0, 0);
    gpu_pending = false;
    sceGuTerm();
    initialized = false;
    memset(frame_buffers, 0, sizeof(frame_buffers));
    front_buffer_offset = draw_buffer_offset = spare_buffer_offset = NULL;
    pending_buffer_offset = NULL;
    composition_target_offset = NULL;
    sprite_buffer_offset = NULL;
    pending_buffer_valid = false;
    pending_vblank_count = 0;
    last_vblank_count = 0;
    composition_active = false;
}

bool s32_psp_video_is_initialized(void)
{
    return initialized;
}

static void draw_fps_overlay(void)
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
        { 0, 0, 0, 0, 0, 0, 0 }
    };
    typedef struct { float x, y, z; } vertex;
    vertex *rectangles = (vertex *)sceGuGetMemory(sizeof(vertex) * 2u * (1u + 7u * 35u));
    char label[8];
    /* Match the old SDL HUD: fixed-size 2x glyphs in output coordinates,
       anchored to the LCD's top-right rather than scaled with the game image. */
    const float scale = S32_PSP_SCREEN_HEIGHT >= 224 ? 2.0f : 1.0f;
    const float bgw = 90.0f;
    const float bgh = 22.0f;
    const float bgx = (float)S32_PSP_SCREEN_WIDTH - bgw - 6.0f;
    const float bgy = 6.0f;
    unsigned count = 0;
    if (!rectangles) return;
    const float glyph_x = bgx + 4.0f;
    const float glyph_y = bgy + 4.0f;
    snprintf(label, sizeof(label), "FPS %3u", (unsigned)composition_fps);
#define ADD_RECT(x0,y0,x1,y1) do { \
    rectangles[count++] = (vertex){(x0),(y0),0.0f}; \
    rectangles[count++] = (vertex){(x1),(y1),0.0f}; \
} while (0)
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuColor(GU_RGBA(0, 0, 0, 200));
    ADD_RECT(bgx, bgy, bgx + bgw, bgy + bgh);
    sceGuDrawArray(GU_SPRITES, GU_VERTEX_32BITF | GU_TRANSFORM_2D,
        count, NULL, rectangles);
    const unsigned glyph_vertex_start = count;
    for (int c = 0; c < 7; c++)
    {
        const char *found = strchr(characters, label[c]);
        const unsigned gi = found ? (unsigned)(found - characters) : 13u;
        for (int gy = 0; gy < 7; gy++)
            for (int gx = 0; gx < 5; gx++)
                if (glyphs[gi][gy] & (1u << (4 - gx)))
                {
                    const float x0 = glyph_x + (float)(c * 6 + gx) * scale;
                    const float y0 = glyph_y + (float)gy * scale;
                    ADD_RECT(x0, y0, x0 + scale, y0 + scale);
                }
    }
    sceGuColor(GU_RGBA(255, 255, 255, 255));
    if (count > glyph_vertex_start)
        sceGuDrawArray(GU_SPRITES, GU_VERTEX_32BITF | GU_TRANSFORM_2D,
            count - glyph_vertex_start, NULL, rectangles + glyph_vertex_start);
    sceGuEnable(GU_TEXTURE_2D);
#undef ADD_RECT
}

static bool set_composition_geometry(int source_width, int picture_width);

bool s32_psp_video_cancel_composition(void);

bool s32_psp_video_begin_composition(int source_width, int picture_width)
{
    /* A composition a failed frame left open is closed here, so one bad frame cannot fail every later one. */
    if (initialized && composition_active)
        (void)s32_psp_video_cancel_composition();
    if (!initialized || !composition_target_offset)
    {
        failure_stage = "video not initialized";
        return false;
    }
    if (!set_composition_geometry(source_width, picture_width))
    {
        failure_stage = "composition geometry";
        return false;
    }
    if (!s32_psp_video_complete_pending())
    {
        failure_stage = "previous frame's list";
        return false;
    }
    const uint64_t begin_t0 = GE_NOW();
    if (sceGuStart(GU_DIRECT, gu_list) < 0)
    {
        failure_stage = "list start";
        return false;
    }
    ge_stats.frames++;
    frame_start_stats = ge_stats;
    composition_width = source_width;
    sceGuDrawBufferList(GU_PSM_5650, composition_target_offset, 512);
    bound_abgr1555_pixels = NULL;
    sceGuClearColor(0xff000000u);
    sceGuScissor(0, 0, 512, 256);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuScissor(0, 0, source_width, 224);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuEnable(GU_TEXTURE_2D);
    composition_active = true;
    ge_stats.begin_us += GE_NOW() - begin_t0;
    return true;
}

bool s32_psp_video_draw_abgr1555(const uint16_t *pixels,
    int width, int height, int storage_width, int storage_height, bool texture_dirty,
    int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh, unsigned alpha)
{
    s32_psp_textured_vertex *vertices;
    unsigned strip_count;
    if (!composition_active || !pixels || width <= 0 || height <= 0 ||
        storage_width < width || storage_height < height ||
        sx < 0 || sy < 0 || sw <= 0 || sh <= 0 ||
        sx + sw > width || sy + sh > height || dw <= 0 || dh <= 0)
    {
        failure_stage = "layer quad";
        return false;
    }
    /* Unscaled copies are split into strips whose edges fall on multiples of
       PSP_COMPOSITION_STRIP_WIDTH in source space; scaled copies stay one quad. */
    strip_count = 1;
    if (sw == dw && sh == dh)
        strip_count = (unsigned)((sx + sw - 1) / PSP_COMPOSITION_STRIP_WIDTH -
            sx / PSP_COMPOSITION_STRIP_WIDTH + 1);
    /* Each submission gets immutable vertices from the current GU display-list
       arena. Stack vertices would be overwritten before the GE consumed the list. */
    vertices = (s32_psp_textured_vertex *)gu_alloc(
        sizeof(*vertices) * 2u * strip_count);
    if (!vertices) return false;
    /* Consecutive sprite groups can share a pair atlas. Avoid re-emitting texture
       state and flushing the GE texture cache when the same immutable source is
       submitted again within this list. CPU writes are completed before begin. */
    if (bound_abgr1555_pixels != pixels || bound_abgr1555_width != storage_width ||
        bound_abgr1555_height != storage_height || texture_dirty)
    {
        sceGuTexMode(GU_PSM_5551, 0, 0, GU_FALSE);
        sceGuTexImage(0, storage_width, storage_height, storage_width, pixels);
        sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        if (texture_dirty)
            sceGuTexFlush();
        bound_abgr1555_pixels = pixels;
        bound_abgr1555_width = storage_width;
        bound_abgr1555_height = storage_height;
    }
    sceGuColor(GU_RGBA(255, 255, 255, alpha > 255u ? 255u : alpha));
    if (strip_count == 1)
    {
        vertices[0].u = (float)sx;
        vertices[0].v = (float)sy;
        vertices[0].x = (float)dx;
        vertices[0].y = (float)dy;
        vertices[0].z = 0.0f;
        vertices[1].u = (float)(sx + sw);
        vertices[1].v = (float)(sy + sh);
        vertices[1].x = vertices[0].x + (float)dw;
        vertices[1].y = vertices[0].y + (float)dh;
        vertices[1].z = 0.0f;
    }
    else
    {
        int left = sx;
        const int right = sx + sw;
        for (unsigned i = 0; i < strip_count; i++)
        {
            int edge = (left / PSP_COMPOSITION_STRIP_WIDTH + 1) * PSP_COMPOSITION_STRIP_WIDTH;
            s32_psp_textured_vertex *a = &vertices[i * 2u];
            s32_psp_textured_vertex *b = a + 1;
            if (edge > right) edge = right;
            a->u = (float)left;
            a->v = (float)sy;
            a->x = (float)(dx + (left - sx));
            a->y = (float)dy;
            a->z = 0.0f;
            b->u = (float)edge;
            b->v = (float)(sy + sh);
            b->x = (float)(dx + (edge - sx));
            b->y = (float)(dy + dh);
            b->z = 0.0f;
            left = edge;
        }
    }
    sceGuDrawArray(GU_SPRITES,
        GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
        (int)(2u * strip_count), NULL, vertices);
    return true;
}


/* A tilemap layer drawn from the tile atlas (s32/video.h): quads of 16x16 texels from 512x512 swizzled PSM_T4
   pages, their pens colored by a 5551 palette loaded 16 colors at a time (a draw selects its color's 16 entries
   with the palette start, so each run of cells of one color on one page is one draw). Pen 0 has alpha 0, so the
   same blend as the other layers' applies. */
bool s32_psp_video_draw_tile_layer(const void *description, unsigned alpha)
{
    typedef struct tile_vertex
    {
        uint16_t u, v;
        int16_t x, y, z;
    } tile_vertex;
    const s32_video_gu_tile_layer *layer = (const s32_video_gu_tile_layer *)description;
    int run = 0;
    int clip = 0;
    int bound_page = -1;
    uint8_t clut_slot = 0;
    const int clip_passes = layer ? (layer->clip_count > 0 ? layer->clip_count : 1) : 0;

    if (!composition_active || !layer || !layer->lut || !layer->atlas || !layer->runs ||
        layer->run_count < 0 || layer->run_count > S32_VIDEO_GU_TILE_MAX ||
        layer->clip_count < 0 || layer->clip_count > S32_VIDEO_GU_CLIP_MAX)
        return false;
    if (layer->run_count == 0)
        return true;
    const uint64_t tile_t0 = GE_NOW();
    const bool opaque_layer = alpha >= 255u;
    bound_abgr1555_pixels = NULL;    /* the texture state is ours from here */
    if (opaque_layer)
    {
        /* A full-strength layer only needs transparent texels rejected: the alpha test skips their framebuffer
           read/modify/write, where blending would do all of it for every pixel of the layer. */
        sceGuDisable(GU_BLEND);
        sceGuEnable(GU_ALPHA_TEST);
        sceGuAlphaFunc(GU_GREATER, 0, 0xff);
        ge_stats.tile_opaque_layers++;
    }
    else
        ge_stats.tile_blended_layers++;
    sceGuTexMode(GU_PSM_T4, 0, 0, GU_TRUE);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuColor(GU_RGBA(255, 255, 255, alpha > 255u ? 255u : alpha));
    for (clip = 0; clip < clip_passes; clip++)
    {
    /* a clipped layer is drawn once inside each of its window rectangles */
    if (layer->clip_count > 0)
        sceGuScissor(layer->clip[clip].x0, layer->clip[clip].y0, layer->clip[clip].x1, layer->clip[clip].y1);
    run = 0;
    bound_page = -1;
    while (run < layer->run_count)
    {
        /* the runs of the next (up to) 16 colors share one palette */
        uint8_t *raw = (uint8_t *)gu_alloc(256u * sizeof(uint16_t) + 16u);
        uint16_t *clut;
        static uint8_t slots[S32_VIDEO_GU_TILE_MAX];
        int colors = 0;
        int end = run;
        uint16_t last_color = 0;

        if (!raw)
            return false;
        clut = (uint16_t *)(((uintptr_t)raw + 15u) & ~(uintptr_t)15u);
        while (end < layer->run_count)
        {
            const s32_video_gu_tile_run *item = &layer->runs[end];

            if (end == run || item->color != last_color)
            {
                if (colors == 16)
                    break;
                clut[colors * 16] = 0;
                for (unsigned pen = 1; pen < 16; pen++)
                    clut[colors * 16 + (int)pen] = layer->lut[((unsigned)item->color << 4) | pen];
                colors++;
                last_color = item->color;
            }
            slots[end - run] = (uint8_t)(colors - 1);
            end++;
        }
        sceGuClutMode(GU_PSM_5551, 0, 0x0f, 0);
        clut_slot = 0;
        sceGuClutLoad(colors * 2, clut);    /* 8 entries a block: two blocks a color */
        ge_stats.tile_clut_loads++;
        for (int i = run; i < end; i++)
        {
            const s32_video_gu_tile_run *item = &layer->runs[i];
            tile_vertex *vertices;

            if (item->page >= 16 || item->count == 0 || (unsigned)item->first + item->count > S32_VIDEO_GU_BAND_TILE_MAX)
                return false;
            vertices = (tile_vertex *)gu_alloc(sizeof(tile_vertex) * 2u * item->count);
            if (!vertices)
                return false;
            ge_stats.tile_runs++;
            ge_stats.tile_quads += item->count;
            for (unsigned k = 0; k < item->count; k++)
            {
                const s32_video_gu_tile *tile = &layer->tiles[item->first + k];

                ge_stats.tile_pixels += (uint64_t)tile->w * (uint64_t)tile->h;
                vertices[2 * k].u = tile->u0;
                vertices[2 * k].v = tile->v0;
                vertices[2 * k].x = tile->x;
                vertices[2 * k].y = tile->y;
                vertices[2 * k].z = 0;
                vertices[2 * k + 1].u = tile->u1;
                vertices[2 * k + 1].v = tile->v1;
                vertices[2 * k + 1].x = (int16_t)(tile->x + tile->w);
                vertices[2 * k + 1].y = (int16_t)(tile->y + tile->h);
                vertices[2 * k + 1].z = 0;
            }
            /* sceGuTexImage also flushes the GE's 8 KB texture cache, so a run on the page already bound keeps its
               cached lines; the CLUT slot is only reprogrammed when it changes. */
            if (slots[i - run] != clut_slot)
            {
                sceGuClutMode(GU_PSM_5551, 0, 0x0f, slots[i - run]);
                clut_slot = slots[i - run];
            }
            if ((int)item->page != bound_page)
            {
                sceGuTexImage(0, 512, 512, 512, layer->atlas + (size_t)item->page * S32_TILE_ATLAS_PAGE_BYTES);
                bound_page = (int)item->page;
                ge_stats.tile_texbinds++;
            }
            sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                (int)(2u * item->count), NULL, vertices);
        }
        run = end;
    }
    }
    if (layer->clip_count > 0)
        sceGuScissor(0, 0, composition_width, 224);
    if (opaque_layer)
    {
        sceGuDisable(GU_ALPHA_TEST);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    }
    ge_stats.tile_build_us += GE_NOW() - tile_t0;
    return true;
}

typedef struct sprite_buffer_vertex
{
    uint16_t u, v;
    int16_t x, y, z;
} sprite_buffer_vertex;

static uint32_t sprite_buffer_color(unsigned group, uint16_t value, bool shown)
{
    const unsigned r = value & 31u, g = (value >> 5) & 31u, b = (value >> 10) & 31u;
    if (!shown)
        return (group + 1u) << 24;
    return ((group + 1u) << 24) | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
}

static bool sprite_same_key(const s32_video_gu_sprite *a, const s32_video_gu_sprite *b)
{
    return a->page == b->page && a->bits8 == b->bits8 && a->color == b->color && a->opaque == b->opaque &&
        a->shadow == b->shadow && a->table == b->table && a->group == b->group;
}

static bool sprite_overlap(const s32_video_gu_sprite *a, const s32_video_gu_sprite *b)
{
    return a->x < b->x + (int)b->w && b->x < a->x + (int)a->w &&
        a->y < b->y + (int)b->h && b->y < a->y + (int)a->h;
}

/* Draw order only matters where sprites overlap. A sprite joins the earliest earlier batch of its own state that it can
   reach without crossing a sprite it overlaps, so a frame needs fewer texture binds, CLUT loads and draw calls. */
static int merge_sprite_batches(const s32_video_gu_sprite *in, int count, s32_video_gu_sprite *out)
{
    int run_end[S32_VIDEO_GU_SPRITE_MAX];
    int runs = 0, total = 0;

    for (int n = 0; n < count; n++)
    {
        const s32_video_gu_sprite *sprite = &in[n];
        int target = -1;

        for (int r = runs - 1; r >= 0; r--)
        {
            const int begin = r ? run_end[r - 1] : 0;

            if (sprite_same_key(&out[begin], sprite))
                target = r;
            for (int k = begin; k < run_end[r]; k++)
                if (sprite_overlap(&out[k], sprite))
                    goto stop;
        }
stop:
        if (target < 0)
        {
            out[total++] = *sprite;
            run_end[runs++] = total;
        }
        else
        {
            const int at = run_end[target];

            memmove(&out[at + 1], &out[at], (size_t)(total - at) * sizeof(*out));
            out[at] = *sprite;
            total++;
            for (int r = target; r < runs; r++)
                run_end[r]++;
        }
    }
    return total;
}

bool s32_psp_video_render_sprite_buffer(const void *description)
{
    static s32_video_gu_sprite merged_sprites[S32_VIDEO_GU_SPRITE_MAX];
    const s32_video_gu_sprite_set *set = (const s32_video_gu_sprite_set *)description;
    unsigned atlas_width, atlas_height, texture_width = 1, texture_height = 1;
    sprite_buffer_vertex *vertices;
    int texture_set = 0, clut_set = 0;
    const s32_video_gu_sprite *last_texture = NULL, *last_clut = NULL;
    int i;

    if (!composition_active || !sprite_buffer_offset || !set)
        return false;
    if (set->count <= 0)
        return true;
    const uint64_t sbuf_t0 = GE_NOW();
    const s32_video_gu_sprite *list = set->sprites;
    if (set->count <= S32_VIDEO_GU_SPRITE_MAX && merge_sprite_batches(set->sprites, set->count, merged_sprites) == set->count)
        list = merged_sprites;
    for (int q = 0; q < set->count; q++)
    {
        if (q == 0 || !sprite_same_key(&set->sprites[q], &set->sprites[q - 1]))
            ge_stats.batches_before_merge++;
        if (set->sprites[q].shadow)
            ge_stats.sbuf_shadow_quads++;
        if (set->sprites[q].page == S32_VIDEO_GU_RAM_PAGE)
            ge_stats.sbuf_ram_quads++;
    }
    s32_sprite_atlas_size(&atlas_width, &atlas_height);
    if (!atlas_width || !atlas_height)
    {
        failure_stage = "sprite atlas size";
        return false;
    }
    while (texture_width < atlas_width) texture_width <<= 1;
    while (texture_height < atlas_height) texture_height <<= 1;
    vertices = (sprite_buffer_vertex *)gu_alloc(sizeof(sprite_buffer_vertex) * 2u * (unsigned)set->count);
    if (!vertices)
        return false;
    for (i = 0; i < set->count; i++)
    {
        const s32_video_gu_sprite *sprite = &list[i];

        vertices[2 * i].u = sprite->u0;
        vertices[2 * i].v = sprite->v0;
        vertices[2 * i].x = sprite->x;
        vertices[2 * i].y = sprite->y;
        vertices[2 * i].z = 0;
        vertices[2 * i + 1].u = sprite->u1;
        vertices[2 * i + 1].v = sprite->v1;
        vertices[2 * i + 1].x = (int16_t)(sprite->x + (int)sprite->w);
        vertices[2 * i + 1].y = (int16_t)(sprite->y + (int)sprite->h);
        vertices[2 * i + 1].z = 0;
    }
    if (set->ram_texture)
        sceKernelDcacheWritebackRange(set->ram_texture, S32_VIDEO_GU_RAM_TEXTURE_WIDTH * S32_VIDEO_GU_RAM_TEXTURE_HEIGHT);

    sceGuDrawBufferList(GU_PSM_8888, sprite_buffer_offset, 512);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_STENCIL_TEST);
    sceGuPixelMask(0);
    sceGuScissor(0, 0, composition_width, 224);
    sceGuClearColor(0);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_STENCIL_BUFFER_BIT);
    sceGuEnable(GU_ALPHA_TEST);
    sceGuAlphaFunc(GU_GREATER, 0, 0xff);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    bound_abgr1555_pixels = NULL;
    i = 0;
    while (i < set->count)
    {
        const s32_video_gu_sprite *first = &list[i];
        const bool ram = first->page == S32_VIDEO_GU_RAM_PAGE;
        const uint8_t *data = ram ? set->ram_texture : s32_sprite_atlas_data(first->page, first->opaque != 0);
        int j = i + 1;

        while (j < set->count && list[j].page == first->page &&
            list[j].bits8 == first->bits8 && list[j].color == first->color &&
            list[j].opaque == first->opaque && list[j].shadow == first->shadow &&
            list[j].table == first->table && list[j].group == first->group)
            j++;
        if (data)
        {
            const bool t8 = first->bits8 != 0 || ram;
            const unsigned entries = t8 ? 256u : 16u;

            if (!texture_set || last_texture->page != first->page || last_texture->bits8 != first->bits8 ||
                last_texture->opaque != first->opaque)
            {
                sceGuTexMode(t8 ? GU_PSM_T8 : GU_PSM_T4, 0, 0, GU_TRUE);
                ge_stats.sbuf_texbinds++;
                if (ram)
                    sceGuTexImage(0, S32_VIDEO_GU_RAM_TEXTURE_WIDTH, S32_VIDEO_GU_RAM_TEXTURE_HEIGHT,
                        S32_VIDEO_GU_RAM_TEXTURE_WIDTH, data);
                else
                    sceGuTexImage(0, (int)texture_width, (int)texture_height, (int)atlas_width, data);
                texture_set = 1;
                last_texture = first;
            }
            if (!clut_set || last_clut->color != first->color || last_clut->bits8 != first->bits8 ||
                last_clut->shadow != first->shadow || last_clut->table != first->table ||
                last_clut->opaque != first->opaque || last_clut->group != first->group ||
                (last_clut->page == S32_VIDEO_GU_RAM_PAGE) != ram)
            {
                uint8_t *raw = (uint8_t *)gu_alloc(entries * sizeof(uint32_t) + 16u);
                uint32_t *clut;
                const unsigned pen_count = first->bits8 ? 256u : 16u;
                const uint16_t *table = first->table != 0xffffu ? set->tables[first->table] : NULL;
                const uint16_t *lut = set->luts[first->group & 15u];

                if (!raw)
                    return false;
                clut = (uint32_t *)(((uintptr_t)raw + 15u) & ~(uintptr_t)15u);
                for (unsigned pen = 0; pen < entries; pen++)
                {
                    uint32_t value = 0;

                    if (pen < pen_count)
                    {
                        if (!table)
                        {
                            if (pen != 0)
                                value = first->shadow ? 0xff000000u : sprite_buffer_color(first->group,
                                    lut ? lut[((unsigned)first->color | pen) & set->sprite_bits] : 0, lut != NULL);
                        }
                        else if (pen != 0 || first->opaque)
                        {
                            const unsigned pixel = first->bits8 ? (table[pen >> 4] | (pen & 0x0fu)) : table[pen];
                            if ((pixel & table[16]) != table[16])
                            {
                                if (first->shadow)
                                    value = 0xff000000u;
                                else if (((pixel >> set->shift) & set->mask) == first->group)
                                    value = sprite_buffer_color(first->group,
                                        lut ? lut[pixel & set->sprite_bits] : 0, lut != NULL);
                            }
                        }
                    }
                    clut[pen] = value;
                }
                sceGuClutMode(GU_PSM_8888, 0, entries - 1u, 0);
                sceGuClutLoad((int)(entries / 8u), clut);
                ge_stats.sbuf_clut_loads++;
                ge_stats.sbuf_clut_entries += entries;
                clut_set = 1;
                last_clut = first;
            }
            if (first->shadow)
            {
                /* a shadow turns what the buffer holds into a shadow: its alpha is inverted, once, and its color left */
                sceGuEnable(GU_STENCIL_TEST);
                sceGuStencilFunc(GU_EQUAL, 0, 0x80);
                sceGuStencilOp(GU_KEEP, GU_KEEP, GU_INVERT);
                sceGuPixelMask(0x00ffffffu);
            }
            else
            {
                /* the group goes into the buffer's alpha through the stencil, not through the fragment's alpha */
                sceGuEnable(GU_STENCIL_TEST);
                sceGuStencilFunc(GU_ALWAYS, (int)first->group + 1, 0xff);
                sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
                sceGuPixelMask(0);
            }
            sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                2 * (j - i), NULL, vertices + 2 * i);
            ge_stats.sbuf_batches++;
            ge_stats.sbuf_quads += (uint64_t)(j - i);
            for (int q = i; q < j; q++)
                ge_stats.sbuf_pixels += (uint64_t)list[q].w * (uint64_t)list[q].h;
        }
        i = j;
    }
    sceGuDisable(GU_STENCIL_TEST);
    sceGuPixelMask(0);
    sceGuDisable(GU_ALPHA_TEST);
    /* back to the composition target, as begin_composition left it */
    sceGuDrawBufferList(GU_PSM_5650, composition_target_offset, 512);
    sceGuScissor(0, 0, composition_width, 224);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFlush();
    sceGuTexSync();
    ge_stats.sprite_build_us += GE_NOW() - sbuf_t0;
    return true;
}

/* One group's pixels out of the sprite buffer: where the buffer's alpha is the group's, in its colors, or (a shadow)
   half the brightness of what is underneath. */
bool s32_psp_video_draw_sprites(const void *description, unsigned alpha)
{
    const s32_video_gu_sprite_pass *pass = (const s32_video_gu_sprite_pass *)description;
    sprite_buffer_vertex *vertices;
    int draw_vertex_count = 2;

    (void)alpha;
    const uint64_t group_t0 = GE_NOW();
    if (!composition_active || !sprite_buffer_offset || !pass || pass->w <= 0 || pass->h <= 0)
    {
        failure_stage = "sprite pass";
        return false;
    }
    {
        /* Only the rectangles that hold sprite quads are resolved, not the group's whole bounding box. The rectangles are
           disjoint, so a shadow's half-brightness is applied once to each pixel. */
        const int rect_count = pass->rect_count > 0 && pass->rect_count <= S32_VIDEO_GU_PASS_RECTS ? pass->rect_count : 1;
        uint64_t covered = 0;

        vertices = (sprite_buffer_vertex *)gu_alloc(sizeof(sprite_buffer_vertex) * 2u * (unsigned)rect_count);
        if (!vertices)
            return false;
        for (int r = 0; r < rect_count; r++)
        {
            const int rx = pass->rect_count > 0 ? pass->rects[r].x : pass->x;
            const int ry = pass->rect_count > 0 ? pass->rects[r].y : pass->y;
            const int rw = pass->rect_count > 0 ? pass->rects[r].w : pass->w;
            const int rh = pass->rect_count > 0 ? pass->rects[r].h : pass->h;

            vertices[2 * r].u = (uint16_t)rx;
            vertices[2 * r].v = (uint16_t)ry;
            vertices[2 * r].x = (int16_t)rx;
            vertices[2 * r].y = (int16_t)ry;
            vertices[2 * r].z = 0;
            vertices[2 * r + 1].u = (uint16_t)(rx + rw);
            vertices[2 * r + 1].v = (uint16_t)(ry + rh);
            vertices[2 * r + 1].x = (int16_t)(rx + rw);
            vertices[2 * r + 1].y = (int16_t)(ry + rh);
            vertices[2 * r + 1].z = 0;
            covered += (uint64_t)rw * (uint64_t)rh;
        }
        ge_stats.group_rects += (uint64_t)rect_count;
        ge_stats.group_pixels += covered;
        ge_stats.group_bbox_pixels += (uint64_t)pass->w * (uint64_t)pass->h;
        draw_vertex_count = 2 * rect_count;
    }
    bound_abgr1555_pixels = NULL;
    sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
    sceGuTexImage(0, 512, 256, 512, (uint8_t *)sceGeEdramGetAddr() + (uintptr_t)sprite_buffer_offset);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuEnable(GU_ALPHA_TEST);
    if (!pass->shadow)
    {
        sceGuDisable(GU_BLEND);
        sceGuAlphaFunc(GU_EQUAL, pass->alpha_a, 0xff);
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, draw_vertex_count, NULL, vertices);
    }
    else
    {
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, 0x000000, 0x808080);
        sceGuAlphaFunc(GU_EQUAL, pass->alpha_a, 0xff);
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, draw_vertex_count, NULL, vertices);
        if (pass->alpha_b)
        {
            sceGuAlphaFunc(GU_EQUAL, pass->alpha_b, 0xff);
            sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, draw_vertex_count, NULL, vertices);
        }
    }
    sceGuDisable(GU_ALPHA_TEST);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    ge_stats.group_passes++;
    ge_stats.group_pass_us += GE_NOW() - group_t0;
    return true;
}

static bool set_composition_geometry(int source_width, int picture_width)
{
    /* A frame narrower than the wanted picture (a 320-wide scene in wide mode) is shown at its own width. */
    if (picture_width > source_width)
        picture_width = source_width;
    if (source_width <= 0 || source_width > 416 || picture_width <= 0 ||
        !s32_psp_calculate_fit_rect(picture_width, 224, picture_width,
            S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT, &composition_fit))
        return false;
    composition_picture_width = picture_width;
    composition_crop_x = (source_width - picture_width) / 2;
    return true;
}

/* Output filter chosen in OPTIONS > PIXELS (all GE work, no CPU resampling):
   0 SHARP    GU_NEAREST
   1 BILINEAR GU_LINEAR
   2 SOFT     2 linear taps blended 50/50, a quarter texel apart
   3 SOFTER   the same, half a texel apart
   4 SUPER    4 linear taps on a 2x2 grid (a box filter over the output pixel's footprint)
   5 ULTRA    9 linear taps on a 3x3 grid, the smoothest: dither melts with no moire
   Taps are accumulated with running-average blend weights (1/2, 1/3, ... 1/n), so the result is their exact mean. */
#define OUTPUT_FILTER_MAX 5
static int output_filter = 1;

void s32_psp_video_set_filter(int filter)
{
    output_filter = filter < 0 ? 0 : filter > OUTPUT_FILTER_MAX ? OUTPUT_FILTER_MAX : filter;
}

static void draw_output_quad(const s32_psp_textured_vertex *quad)
{
    static const float soft_offsets[4][2] = { { -0.25f, -0.25f }, { 0.25f, 0.25f }, { -0.5f, -0.5f }, { 0.5f, 0.5f } };
    static const float grid4[4][2] = { { -0.25f, -0.25f }, { 0.25f, -0.25f }, { -0.25f, 0.25f }, { 0.25f, 0.25f } };
    static const float grid9[9][2] = {
        { -0.33f, -0.33f }, { 0.0f, -0.33f }, { 0.33f, -0.33f },
        { -0.33f, 0.0f }, { 0.0f, 0.0f }, { 0.33f, 0.0f },
        { -0.33f, 0.33f }, { 0.0f, 0.33f }, { 0.33f, 0.33f } };
    const int mode = GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_2D;
    const float (*offsets)[2] = NULL;
    int taps = 0;

    if (output_filter == 0)
    {
        sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        sceGuDrawArray(GU_SPRITES, mode, 2, NULL, quad);
        return;
    }
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    if (output_filter == 2) { offsets = &soft_offsets[0]; taps = 2; }
    else if (output_filter == 3) { offsets = &soft_offsets[2]; taps = 2; }
    else if (output_filter == 4) { offsets = grid4; taps = 4; }
    else if (output_filter == 5) { offsets = grid9; taps = 9; }
    s32_psp_textured_vertex *all = taps ? (s32_psp_textured_vertex *)sceGuGetMemory(sizeof(*all) * 2u * (unsigned)taps) : NULL;
    if (!all)
    {
        sceGuDrawArray(GU_SPRITES, mode, 2, NULL, quad);
        return;
    }
    for (int t = 0; t < taps; t++)
        for (int i = 0; i < 2; i++)
        {
            all[t * 2 + i] = quad[i];
            all[t * 2 + i].u = quad[i].u + offsets[t][0];
            all[t * 2 + i].v = quad[i].v + offsets[t][1];
        }
    sceGuDisable(GU_BLEND);
    sceGuDrawArray(GU_SPRITES, mode, 2, NULL, all);
    sceGuEnable(GU_BLEND);
    for (int t = 1; t < taps; t++)
    {
        const unsigned src = (255u + (unsigned)t) / ((unsigned)t + 1u);
        const unsigned fix_src = src | (src << 8) | (src << 16);
        const unsigned dst = 255u - src;
        const unsigned fix_dst = dst | (dst << 8) | (dst << 16);
        sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, fix_src, fix_dst);
        sceGuDrawArray(GU_SPRITES, mode, 2, NULL, all + t * 2);
    }
    sceGuDisable(GU_BLEND);
}

/* Complete the output half of a frame: sample the persistent native-resolution
   EDRAM target into the active display buffer, overlay the HUD, then queue scanout. */
static bool submit_composition_target(void)
{
    s32_psp_textured_vertex *vertices;
    const void *target_pixels;
    const uint64_t out_t0 = GE_NOW();
    sceGuDrawBufferList(GU_PSM_5650, draw_buffer_offset, S32_PSP_FRAMEBUFFER_STRIDE);
    sceGuScissor(0, 0, S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT);
    sceGuClearColor(0xff000000u);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuDisable(GU_BLEND);
    bound_abgr1555_pixels = NULL;
    sceGuTexMode(GU_PSM_5650, 0, 0, GU_FALSE);
    target_pixels = absolute_framebuffer_address(composition_target_offset);
    sceGuTexImage(0, 512, 256, 512, target_pixels);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
    sceGuTexFlush();
    sceGuColor(GU_RGBA(255, 255, 255, 255));
    vertices = (s32_psp_textured_vertex *)sceGuGetMemory(sizeof(*vertices) * 2u);
    if (!vertices)
    {
        sceGuDisable(GU_TEXTURE_2D);
        finish_list();
        return false;
    }
    vertices[0].u = (float)composition_crop_x;
    vertices[0].v = 0.0f;
    vertices[0].x = (float)composition_fit.x;
    vertices[0].y = (float)composition_fit.y;
    vertices[0].z = 0.0f;
    vertices[1].u = (float)(composition_crop_x + composition_picture_width);
    vertices[1].v = 224.0f;
    vertices[1].x = (float)(composition_fit.x + composition_fit.width);
    vertices[1].y = (float)(composition_fit.y + composition_fit.height);
    vertices[1].z = 0.0f;
    sceGuEnable(GU_TEXTURE_2D);
    draw_output_quad(vertices);
    draw_fps_overlay();
    sceGuDisable(GU_TEXTURE_2D);
    /* Asynchronous: the caller runs other CPU work, then completes the frame. */
    {
        const bool ok = finish_list_async();

        ge_stats.output_us += GE_NOW() - out_t0;
        return ok;
    }
}

bool s32_psp_video_end_composition(void)
{
    if (!composition_active)
        return false;
    composition_active = false;
    return submit_composition_target();
}

bool s32_psp_video_present_cached_composition(int source_width, int picture_width)
{
    if (!initialized || composition_active || !composition_target_offset ||
        !set_composition_geometry(source_width, picture_width))
        return false;
    if (!s32_psp_video_complete_pending())
        return false;
    if (sceGuStart(GU_DIRECT, gu_list) < 0)
        return false;
    ge_stats.cached_frames++;
    frame_start_stats = ge_stats;
    return submit_composition_target();
}

bool s32_psp_video_cancel_composition(void)
{
    if (!composition_active)
        return false;
    sceGuDisable(GU_TEXTURE_2D);
    composition_active = false;
    /* Finish the partial list but do not expose its framebuffer. The software
       reference fallback will overwrite the same draw target. */
    return finish_list();
}

bool s32_psp_video_present_565(const uint16_t *pixels,
    int width, int height, int stride_pixels, int picture_width)
{
    s32_psp_fit_rect fit;
    s32_psp_textured_vertex vertices[2] __attribute__((aligned(16)));
    int source_x, source_width;

    if (!initialized || !pixels || width <= 0 || width > 416 ||
        height != 224 || stride_pixels < width ||
        (stride_pixels & 15) != 0 || picture_width <= 0 ||
        !s32_psp_calculate_fit_rect(width, height, picture_width,
            S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT, &fit))
        return false;

    /* frame_texture and the list memory may still be in use by the GE. */
    if (!s32_psp_video_complete_pending())
        return false;

    source_x = fit.source_x;
    source_width = fit.source_width;

    /* Copy only source texels. No output-sized clear, resampling or conversion:
       black letterboxing is supplied by the GU framebuffer clear. */
    for (int y = 0; y < height; y++)
    {
        const uint16_t *source_row = pixels + (size_t)y * (size_t)stride_pixels + source_x;
        uint16_t *texture_row = frame_texture + (size_t)y * PSP_FRAME_TEXTURE_WIDTH;
        memcpy(texture_row, source_row, (size_t)source_width * sizeof(uint16_t));
    }
    /* The FPS indicator is drawn later in output coordinates by the GE, so its
       physical size and top-right placement stay independent of picture scaling. */
    composition_fit = fit;
    composition_crop_x = source_x;
    composition_picture_width = source_width;
    sceKernelDcacheWritebackRange(frame_texture, (unsigned int)sizeof(frame_texture));

    vertices[0].u = 0.0f;
    vertices[0].v = 0.0f;
    vertices[0].x = (float)fit.x;
    vertices[0].y = (float)fit.y;
    vertices[0].z = 0.0f;
    vertices[1].u = (float)source_width;
    vertices[1].v = (float)height;
    vertices[1].x = (float)(fit.x + fit.width);
    vertices[1].y = (float)(fit.y + fit.height);
    vertices[1].z = 0.0f;

    if (sceGuStart(GU_DIRECT, gu_list) < 0)
        return false;

    /* Explicitly select the frame-local target each list; DrawBufferList does
       not alter GU swap bookkeeping, which is intentionally unused here. */
    sceGuDrawBufferList(GU_PSM_5650, draw_buffer_offset,
        S32_PSP_FRAMEBUFFER_STRIDE);
    sceGuClearColor(0xff000000u);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuScissor(0, 0, S32_PSP_SCREEN_WIDTH, S32_PSP_SCREEN_HEIGHT);
    sceGuTexMode(GU_PSM_5650, 0, 0, GU_FALSE);
    sceGuTexImage(0, PSP_FRAME_TEXTURE_WIDTH, PSP_FRAME_TEXTURE_HEIGHT,
        PSP_FRAME_TEXTURE_WIDTH, frame_texture);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
    sceGuTexFlush();
    sceGuColor(GU_RGBA(255, 255, 255, 255));
    sceGuEnable(GU_TEXTURE_2D);
    sceKernelDcacheWritebackRange(vertices, (unsigned int)sizeof(vertices));
    draw_output_quad(vertices);
    draw_fps_overlay();
    sceGuDisable(GU_TEXTURE_2D);

    if (!finish_list())
        return false;
    return schedule_completed_buffer();
}

void s32_psp_video_set_fps(unsigned fps)
{
    display_fps = fps > 999u ? 999u : fps;
    composition_fps = (int)display_fps;
}

bool s32_psp_video_wait_for_vblank_if_early(void)
{
    uint32_t current;
    bool waited = false;
    if (!initialized)
        return false;
    (void)s32_psp_video_complete_pending();

    current = (uint32_t)sceDisplayGetVcount();
    if (current == last_vblank_count)
    {
        /* No LCD refresh has occurred since the previous emulated-frame
           boundary. Pace this early simulation frame to the LCD. Slow frames
           do not add another wait; the triple-buffer scheduler keeps the
           current scanout buffer separate from the next GE draw target. */
        if (!wait_next_vblank(&current))
            return false;
        waited = true;
    }
    last_vblank_count = current;
    return waited;
}

uint32_t s32_psp_video_vcount(void)
{
    return sceDisplayGetVcount();
}

#else
/* This module is only linked into the PSP target. These stubs keep host-side
   compilation of shared build graphs harmless if that changes later. */
int s32_psp_video_init(void) { return -1; }
void s32_psp_video_shutdown(void) { }
bool s32_psp_video_is_initialized(void) { return false; }
bool s32_psp_video_present_565(const uint16_t *pixels, int width, int height, int stride_pixels, int picture_width)
{ (void)pixels; (void)width; (void)height; (void)stride_pixels; (void)picture_width; return false; }
bool s32_psp_video_begin_composition(int source_width, int picture_width)
{ (void)source_width; (void)picture_width; return false; }
bool s32_psp_video_draw_abgr1555(const uint16_t *pixels, int width, int height, int storage_width, int storage_height, bool texture_dirty, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh, unsigned alpha)
{ (void)pixels; (void)width; (void)height; (void)storage_width; (void)storage_height; (void)texture_dirty; (void)sx; (void)sy; (void)sw; (void)sh; (void)dx; (void)dy; (void)dw; (void)dh; (void)alpha; return false; }
bool s32_psp_video_end_composition(void) { return false; }
bool s32_psp_video_present_cached_composition(int source_width, int picture_width)
{ (void)source_width; (void)picture_width; return false; }
bool s32_psp_video_cancel_composition(void) { return false; }
const char *s32_psp_video_failure(void) { return ""; }
bool s32_psp_video_gpu_pending(void) { return false; }
bool s32_psp_video_complete_pending(void) { return true; }
void s32_psp_video_set_fps(unsigned fps) { (void)fps; }
bool s32_psp_video_wait_for_vblank_if_early(void) { return false; }
bool s32_psp_video_draw_sprites(const void *pass, unsigned alpha) { (void)pass; (void)alpha; return false; }
bool s32_psp_video_render_sprite_buffer(const void *set) { (void)set; return false; }
uint32_t s32_psp_video_vcount(void) { return 0; }
void s32_psp_video_ge_stats_read_reset(s32_psp_ge_stats *out) { if (out) memset(out, 0, sizeof(*out)); }
#endif
