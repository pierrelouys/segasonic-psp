#include "video.h"
#include "pspdisplay.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct test_vertex { float u, v, x, y, z; } test_vertex;
static unsigned int next_vram;
static unsigned int init_calls, term_calls, swap_calls, draw_calls, sync_calls, drawbuffer_list_calls, setframebuf_calls;
static unsigned int cache_writebacks, texture_writebacks, vertex_writebacks, allocation_calls, wait_calls, clear_calls, tex_flush_calls;
static int fail_second_allocation, fail_gu_start, vblank_race_on_set;
static void *last_drawbuffer_list;
static void *last_display_address;
static uintptr_t active_display_offset, pending_display_offset;
static int pending_display_valid;
static const void *last_texture;
static unsigned int last_texture_bytes;
static int last_tex_width, last_tex_height, last_tex_tbw;
static int display_enabled, gu_initialized, mock_vcount = 1234;
static test_vertex last_vertices[2];
static int last_draw_prim, last_draw_vtype, last_draw_count;
static unsigned int last_texture_mode;

int sceDisplaySetMode(int mode, int width, int height)
{ assert(mode == 0 && width == 480 && height == 272); return 0; }
int sceDisplayGetVcount(void) { return mock_vcount; }
static void advance_vblanks(unsigned count)
{
    while (count--)
    {
        mock_vcount++;
        if (pending_display_valid)
        {
            active_display_offset = pending_display_offset;
            pending_display_valid = 0;
        }
    }
}
int sceDisplayWaitVblankStart(void) { wait_calls++; advance_vblanks(1u); return 0; }
int sceDisplaySetFrameBuf(void *address, int stride, int format, int sync)
{
    assert(stride == 512 && format == PSP_DISPLAY_PIXEL_FORMAT_565);
    assert(sync == PSP_DISPLAY_SETBUF_NEXTVSYNC);
    last_display_address = address;
    pending_display_offset = (uintptr_t)address - (uintptr_t)0x04000000u;
    pending_display_valid = 1;
    setframebuf_calls++;
    if (vblank_race_on_set) { advance_vblanks(1u); vblank_race_on_set = 0; }
    return 0;
}
int sceGuInit(void) { init_calls++; gu_initialized = 1; return 0; }
int guGetInit(void) { return gu_initialized; }
int sceGuTerm(void) { term_calls++; gu_initialized = 0; return 0; }
int sceGuStart(int type, void *list) { assert(type == 0 && list != NULL); return fail_gu_start ? -1 : 0; }
int sceGuFinish(void) { return 0; }
int sceGuSync(int mode, int what) { (void)mode; (void)what; sync_calls++; return 0; }
void sceGuDrawBuffer(int psm, void *buffer, int stride) { (void)buffer; assert(psm == 0 && stride == 512); }
void sceGuDrawBufferList(int psm, void *buffer, int stride)
{
    assert(psm == 0 && stride == 512);
    /* Once scanout is enabled, the GE must never target its active framebuffer. */
    if (display_enabled)
        assert((uintptr_t)buffer != active_display_offset);
    last_drawbuffer_list = buffer;
    drawbuffer_list_calls++;
}
void sceGuDispBuffer(int width, int height, void *buffer, int stride)
{ assert(width == 480 && height == 272 && stride == 512); (void)buffer; }
void sceGuOffset(unsigned int x, unsigned int y) { assert(x == 1808 && y == 1912); }
void sceGuViewport(int x, int y, int width, int height)
{ assert(x == 2048 && y == 2048 && width == 480 && height == 272); }
void sceGuScissor(int x, int y, int width, int height)
{ assert(x == 0 && y == 0 && width == 480 && height == 272); }
void sceGuEnable(int state) { assert(state == 2 || state == 9); }
void sceGuDisable(int state) { assert(state == 1 || state == 4 || state == 9); }
void sceGuClearColor(unsigned int color) { assert(color == 0xff000000u); }
void sceGuClear(int flags) { assert(flags == 1); clear_calls++; }
void *sceGuSwapBuffers(void)
{
    void *next = (void *)(uintptr_t)(swap_calls * 512u * 272u * 2u);
    swap_calls++;
    return next;
}
int sceGuDisplay(int state) { display_enabled = state; return 0; }
void guSwapBuffersBehaviour(int behaviour) { assert(behaviour == 1); }
void *guGetStaticVramBuffer(unsigned int width, unsigned int height, unsigned int psm)
{
    unsigned int offset = next_vram;
    assert(width == 512 && height == 272 && psm == 0);
    allocation_calls++;
    if (fail_second_allocation && allocation_calls == 2u) return NULL;
    next_vram += 512u * 272u * 2u;
    return (void *)(uintptr_t)offset;
}
void *sceGeEdramGetAddr(void) { return (void *)(uintptr_t)0x04000000u; }
int sceKernelDcacheWritebackRange(void *address, unsigned int size)
{
    assert(address != NULL);
    cache_writebacks++;
    if (size == 512u * 256u * 2u) { texture_writebacks++; last_texture_bytes = size; }
    else { assert(size == sizeof(test_vertex) * 2u); vertex_writebacks++; }
    return 0;
}
void sceGuTexMode(int psm, int maxmips, int mc, int swizzle)
{ assert(psm == 0 && maxmips == 0 && mc == 0 && swizzle == 0); last_texture_mode++; }
void sceGuTexImage(int mip, int width, int height, int tbw, const void *pixels)
{
    assert(mip == 0 && width == 512 && height == 256 && tbw == 512 && pixels != NULL);
    last_tex_width = width; last_tex_height = height; last_tex_tbw = tbw; last_texture = pixels;
}
void sceGuTexFilter(int min, int mag) { assert(min == 0 && mag == 0); }
void sceGuTexWrap(int u, int v) { assert(u == 1 && v == 1); }
void sceGuTexFunc(int tfx, int tcc) { assert(tfx == 3 && tcc == 0); }
void sceGuTexFlush(void) { tex_flush_calls++; }
void sceGuDrawArray(int prim, int vtype, int count, const void *indices, const void *vertices)
{
    assert(indices == NULL && vertices != NULL && count == 2);
    last_draw_prim = prim; last_draw_vtype = vtype; last_draw_count = count;
    memcpy(last_vertices, vertices, sizeof(last_vertices)); draw_calls++;
}

int main(void)
{
    static uint16_t pixels[416u * 224u] __attribute__((aligned(16)));
    const uintptr_t expected_draw_offset = (uintptr_t)512u * 272u * 2u;
    /* Use a deterministic source pattern to verify texture rows and centered crop. */
    for (int y = 0; y < 224; y++)
        for (int x = 0; x < 416; x++)
            pixels[y * 416 + x] = (uint16_t)(x + y * 3);

    /* Never initialize over an already-owned GU context. */
    gu_initialized = 1;
    assert(s32_psp_video_init() < 0);
    assert(init_calls == 0u && term_calls == 0u);
    gu_initialized = 0;

    assert(s32_psp_video_init() == 0);
    assert(s32_psp_video_is_initialized());
    assert(init_calls == 1u && swap_calls == 0u && display_enabled == 1);
    assert(allocation_calls == 3u && setframebuf_calls == 1u);
    assert(drawbuffer_list_calls == 3u && wait_calls == 1u);
    assert((uintptr_t)last_display_address == 0x04000000u);

    /* 320x224 fits to 388x272, centered at x=46; the GE receives one textured quad. */
    assert(s32_psp_video_present_565(pixels, 320, 224, 416, 320));
    assert(draw_calls == 1u && sync_calls == 2u && swap_calls == 0u);
    assert(drawbuffer_list_calls == 4u && last_drawbuffer_list == (void *)(uintptr_t)(512u * 272u * 2u));
    assert(setframebuf_calls == 2u);
    assert((uintptr_t)last_display_address == 0x04000000u + 512u * 272u * 2u);
    assert(last_texture_mode == 1u && last_texture != NULL);
    assert(last_tex_width == 512 && last_tex_height == 256 && last_tex_tbw == 512);
    assert(last_texture_bytes == 512u * 256u * 2u && cache_writebacks == 2u);
    assert(texture_writebacks == 1u && vertex_writebacks == 1u);
    assert(last_draw_count == 2 && last_draw_prim == 6);
    assert((unsigned)last_draw_vtype == (0x00000003u | 0x00000180u | 0x00800000u));
    assert(last_vertices[0].u == 0.0f && last_vertices[0].v == 0.0f);
    assert(last_vertices[0].x == 46.0f && last_vertices[0].y == 0.0f);
    assert(last_vertices[1].u == 320.0f && last_vertices[1].v == 224.0f);
    assert(last_vertices[1].x == 434.0f && last_vertices[1].y == 272.0f);
    assert((uintptr_t)last_texture != (uintptr_t)0x04000000u + expected_draw_offset);
    assert(((const uint16_t *)last_texture)[100u * 512u + 20u] == pixels[100u * 416u + 20u]);

    /* A 398-wide crop from a 416-wide source fits to 480x270, centered vertically. */
    assert(s32_psp_video_present_565(pixels, 416, 224, 416, 398));
    assert(cache_writebacks == 4u && texture_writebacks == 2u && vertex_writebacks == 2u);
    assert(draw_calls == 2u && last_vertices[0].u == 0.0f && last_vertices[1].u == 398.0f);
    assert(drawbuffer_list_calls == 5u && last_drawbuffer_list == (void *)(uintptr_t)(2u * 512u * 272u * 2u));
    assert(setframebuf_calls == 3u);
    assert(last_vertices[0].x == 0.0f && last_vertices[0].y == 1.0f);
    assert(last_vertices[1].x == 479.0f && last_vertices[1].y == 271.0f);
    assert(((const uint16_t *)last_texture)[100u * 512u + 20u] == pixels[100u * 416u + 29u]);
    assert(!s32_psp_video_present_565(pixels, 416, 224, 415, 398));
    assert(!s32_psp_video_present_565(pixels, 416, 223, 416, 398));
    assert(s32_psp_video_vcount() == (uint32_t)mock_vcount);

    /* No frame-rate throttle is added after a late emulation frame. */
    advance_vblanks(3u);
    assert(!s32_psp_video_wait_for_vblank_if_early());
    assert(wait_calls == 1u);

    /* If VBlank races a frame-address update, wait for a confirmed following
       VBlank before reusing an ambiguous buffer. */
    vblank_race_on_set = 1;
    assert(s32_psp_video_present_565(pixels, 320, 224, 416, 320));
    assert(wait_calls == 2u && setframebuf_calls == 4u);

    /* The race-recovery wait already crossed a VBlank since the previous
       simulation boundary; consume that advance without waiting again. */
    assert(!s32_psp_video_wait_for_vblank_if_early());
    assert(wait_calls == 2u);

    /* A subsequent early simulation frame must wait for the next refresh. */
    assert(s32_psp_video_wait_for_vblank_if_early());
    assert(wait_calls == 3u);

    /* Stress buffer ownership with swaps that are both superseded before
       VBlank and latched after one or more refreshes. The mock asserts that
       every selected GE target differs from the active scanout buffer. */
    for (unsigned i = 0; i < 120u; i++)
    {
        if ((i % 4u) == 1u) advance_vblanks(1u);
        else if ((i % 4u) == 3u) advance_vblanks(3u);
        assert(s32_psp_video_present_565(pixels, 320, 224, 416, 320));
    }

    s32_psp_video_shutdown();
    assert(!s32_psp_video_is_initialized());
    assert(term_calls == 1u && display_enabled == 0);

    next_vram = allocation_calls = 0;
    fail_second_allocation = 1;
    assert(s32_psp_video_init() < 0);
    assert(!s32_psp_video_is_initialized() && term_calls == 2u);

    fail_second_allocation = 0;
    allocation_calls = 0;
    fail_gu_start = 1;
    assert(s32_psp_video_init() < 0);
    assert(!s32_psp_video_is_initialized() && term_calls == 3u);
    puts("PSP GU textured-quad and pacing mock tests: PASS");
    return 0;
}
