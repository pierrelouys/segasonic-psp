#!/usr/bin/env python3
"""Test production PSP indexed-layer upload/cache logic against a reference conversion."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "ports/sdl2/main.c").read_text()

def extract_function(signature: str) -> str:
    start = SOURCE.index(signature)
    brace = SOURCE.index("{", start)
    depth = 0
    for i in range(brace, len(SOURCE)):
        if SOURCE[i] == "{": depth += 1
        elif SOURCE[i] == "}":
            depth -= 1
            if depth == 0: return SOURCE[start:i + 1]
    raise AssertionError(f"unterminated function: {signature}")

needs_upload = extract_function("static bool psp_gu_layer_needs_upload(")
upload_locked = extract_function("static bool psp_gu_upload_layer_locked(")
upload_layers = extract_function("static bool psp_gu_upload_layers(")
harness = r'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PSP_GU_LAYER_TEXTURE_COUNT 8
#define S32_VIDEO_MAX_WIDTH 416
#define S32_VIDEO_HEIGHT 224
typedef struct SDL_Texture { int id; uint16_t *pixels; int pitch; } SDL_Texture;
typedef struct s32_video_gu_surface {
    const uint16_t *pixels; int stride; uint16_t palette_base;
    uint32_t palette_epoch, content_epoch; const uint8_t *dirty_rows; uint16_t sprite_blend;
    uint8_t shift, index, priority, offsets[3], blend; bool is_sprite;
} s32_video_gu_surface;
typedef struct s32_video_gu_frame {
    int width, stride, left, right, top, bottom;
    const uint16_t *palette; uint32_t palette_epoch; const s32_video_gu_surface *surfaces; int surface_count; bool layers_precolored;
} s32_video_gu_frame;
typedef struct psp_gu_layer_cache {
    bool key_valid, texture_valid; uint32_t epoch, content_epoch;
    uint16_t palette_base; uint8_t shift; int8_t offsets[3];
    int width,left,right,top,bottom; SDL_Texture *texture;
} psp_gu_layer_cache;
static psp_gu_layer_cache psp_gu_layers[8];
static SDL_Texture *psp_gu_layer_textures[8];
static uint64_t psp_gu_layer_rows_uploaded, psp_gu_layer_rows_skipped;
static uint64_t psp_gu_layer_upload_texture_locks, psp_gu_layer_upload_locks;
static SDL_Texture texture_pool[8];
static uint16_t texture_memory[8][256 * 512];
static unsigned texture_locks, texture_unlocks;
static bool psp_gu_ensure_texture(SDL_Texture **slot, int w, int h, int *ow, int *oh) { (void)w;(void)h;(void)ow;(void)oh; if (!*slot) { unsigned i=(unsigned)(slot-psp_gu_layer_textures); texture_pool[i].id=(int)i+1; texture_pool[i].pixels=texture_memory[i]; texture_pool[i].pitch=512; *slot=&texture_pool[i]; } return true; }
static bool psp_gu_lock_texture(SDL_Texture *t, uint16_t **pixels, int *pitch) { texture_locks++; *pixels=t->pixels; *pitch=t->pitch; return true; }
static void psp_gu_unlock_texture(SDL_Texture *t) { (void)t; texture_unlocks++; }
static uint16_t lut_a[0x4000], lut_b[0x4000];
static const uint16_t *current_lut = lut_a;
static const uint16_t *psp_gu_get_palette(const s32_video_gu_frame *f, const s32_video_gu_surface *s, unsigned i)
{ (void)f; (void)i; if (!s->is_sprite && s->index != 7u) ((uint16_t *)current_lut)[0] = 0; return current_lut; }
'''
harness += needs_upload + "\n" + upload_locked + "\n" + upload_layers + r'''
static uint32_t state = 0x9e3779b9u;
static uint32_t rnd(void) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }
static void check_pixels(const s32_video_gu_frame *f, const s32_video_gu_surface *s, const uint16_t *atlas, int pitch)
{
    const bool backdrop = s->index == 7;
    for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
        for (int x = 0; x < pitch; x++) {
            uint16_t expected = 0;
            if (y >= f->top && y <= f->bottom && x >= f->left && x <= f->right) {
                const uint16_t raw = s->pixels[y * f->stride + (backdrop ? f->left : x)];
                expected = backdrop ? current_lut[raw & 0x3fffu] :
                    ((raw & 0x1fffu) ? current_lut[raw & 0x1fffu] : 0);
            }
            assert(atlas[y * pitch + x] == expected);
        }
}
int main(void)
{
    static uint16_t source[S32_VIDEO_HEIGHT * S32_VIDEO_MAX_WIDTH];
    static uint16_t atlas[256 * 512];
    static SDL_Texture texture_a = { .id=1 }, texture_b = { .id=2 };
    s32_video_gu_frame f = { .width=320, .stride=416, .left=8, .right=311, .top=3, .bottom=220 };
    s32_video_gu_surface s = { .pixels=source, .stride=416, .palette_base=0x400,
        .palette_epoch=1, .content_epoch=5, .shift=1, .index=2 };
    for (unsigned i=0; i<0x4000; i++) {
        lut_a[i] = (uint16_t)((i * 37u + 0x1201u) & 0xffffu);
        lut_b[i] = (uint16_t)((i * 91u + 0x5a03u) & 0xffffu);
    }
    for (unsigned i=0; i<S32_VIDEO_HEIGHT*S32_VIDEO_MAX_WIDTH; i++)
        source[i] = (uint16_t)((rnd() & 0x1fffu) | ((rnd() & 7u)==0 ? 0 : 0));
    psp_gu_layer_textures[2] = &texture_a;
    memset(atlas, 0xcd, sizeof(atlas));
    assert(psp_gu_layer_needs_upload(&f, &s));
    assert(psp_gu_upload_layer_locked(&f, &s, atlas, 512));
    check_pixels(&f, &s, atlas, 512);
    assert(!psp_gu_layer_needs_upload(&f, &s));
    const uint64_t rows_after_first = psp_gu_layer_rows_uploaded;
    assert(psp_gu_layer_needs_upload(&f, &s) == false);
    assert(psp_gu_layer_rows_uploaded == rows_after_first);

    /* Palette change must recolor the same cached raw layer without changing its content epoch. */
    current_lut = lut_b; s.palette_epoch++;
    assert(psp_gu_layer_needs_upload(&f, &s));
    assert(psp_gu_upload_layer_locked(&f, &s, atlas, 512));
    check_pixels(&f, &s, atlas, 512);
    assert(!psp_gu_layer_needs_upload(&f, &s));

    /* Text raster updates upload only changed rows, preserving the converted atlas elsewhere. */
    {
        static uint8_t dirty_rows[S32_VIDEO_HEIGHT];
        const uint64_t uploaded_before = psp_gu_layer_rows_uploaded;
        const uint64_t skipped_before = psp_gu_layer_rows_skipped;
        memset(dirty_rows, 0, sizeof(dirty_rows));
        dirty_rows[10] = 1; dirty_rows[20] = 1;
        for (int x=f.left; x<=f.right; x++) {
            source[10*416+x] ^= 0x0137u;
            source[20*416+x] ^= 0x0241u;
        }
        s.dirty_rows = dirty_rows;
        s.content_epoch++;
        assert(psp_gu_layer_needs_upload(&f, &s));
        assert(psp_gu_upload_layer_locked(&f, &s, atlas, 512));
        assert(psp_gu_layer_rows_uploaded - uploaded_before == 2);
        assert(psp_gu_layer_rows_skipped - skipped_before == (uint64_t)(f.bottom-f.top+1-2));
        check_pixels(&f, &s, atlas, 512);
        s.dirty_rows = NULL;
    }

    /* A full VRAM/raster change still refreshes every visible row. */
    for (unsigned i=0; i<S32_VIDEO_HEIGHT*S32_VIDEO_MAX_WIDTH; i+=17) source[i] ^= 0x0137u;
    s.content_epoch++;
    assert(psp_gu_layer_needs_upload(&f, &s));
    assert(psp_gu_upload_layer_locked(&f, &s, atlas, 512));
    check_pixels(&f, &s, atlas, 512);

    /* Recreated texture pointer and geometry must clear all stale padding. */
    psp_gu_layer_textures[2] = &texture_b;
    f.left = 0; f.right = 319; f.top = 0; f.bottom = 223;
    assert(psp_gu_layer_needs_upload(&f, &s));
    assert(psp_gu_upload_layer_locked(&f, &s, atlas, 512));
    check_pixels(&f, &s, atlas, 512);

    /* Backdrop is opaque and repeats its one palette-selected source value across the row. */
    s.index = 7; s.palette_epoch++; s.content_epoch++; s.palette_base = 0;
    for (int y=0; y<S32_VIDEO_HEIGHT; y++) source[y*416] = (uint16_t)(0x2400u + (y & 0x1ffu));
    assert(psp_gu_layer_needs_upload(&f, &s));
    assert(psp_gu_upload_layer_locked(&f, &s, atlas, 512));
    check_pixels(&f, &s, atlas, 512);
    /* Exercise the production multi-surface uploader: unchanged textures must never be locked. */
    {
        static uint16_t source2[S32_VIDEO_HEIGHT * S32_VIDEO_MAX_WIDTH];
        s32_video_gu_surface surfaces[2] = { s, s };
        s32_video_gu_frame multi = f;
        surfaces[0].index = 1; surfaces[0].pixels = source; surfaces[0].palette_epoch = 1; surfaces[0].content_epoch = 1;
        surfaces[1].index = 3; surfaces[1].pixels = source2; surfaces[1].palette_epoch = 1; surfaces[1].content_epoch = 1;
        multi.surfaces = surfaces; multi.surface_count = 2; multi.layers_precolored = false;
        unsigned before = texture_locks;
        assert(psp_gu_upload_layers(&multi));
        assert(texture_locks - before == 2);
        assert(texture_unlocks >= 2);
        before = texture_locks;
        assert(psp_gu_upload_layers(&multi));
        assert(texture_locks == before); /* unchanged frame: zero SDL texture locks */
        surfaces[0].palette_epoch++;
        current_lut = lut_a;
        before = texture_locks;
        assert(psp_gu_upload_layers(&multi));
        assert(texture_locks - before == 1); /* palette animation uploads only its layer */
        surfaces[1].content_epoch++;
        before = texture_locks;
        assert(psp_gu_upload_layers(&multi));
        assert(texture_locks - before == 1); /* VRAM change uploads only its layer */
    }
    puts("indexed PSP layer upload cache: PASS (palette-only recolor, content update, texture recreation, zero-lock unchanged frames, per-layer dirty upload, two-row partial upload, geometry padding, backdrop)");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="psp-layer-upload-") as tmp:
    c = Path(tmp) / "test.c"; exe = Path(tmp) / "test"
    c.write_text(harness)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
