#!/usr/bin/env python3
"""Differentially test the production PSP packed tile-page cache and lazy cell decoder."""
from __future__ import annotations

import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "runtime/src/video.c").read_text()

# Pull the actual production implementation into a small harness with a stub VRAM/ROM.
cache_start = SOURCE.index("#define TILE_PAGE_CACHE_SLOTS_MAX 8")
cache_end = SOURCE.index("\n#endif\n\n#ifdef __PSP__\nstatic tile_page_cache *tile_page_for_row", cache_start)
cache_code = SOURCE[cache_start:cache_end]

def extract_function(signature: str) -> str:
    start = SOURCE.index(signature)
    brace = SOURCE.index("{", start)
    depth = 0
    for index in range(brace, len(SOURCE)):
        if SOURCE[index] == "{":
            depth += 1
        elif SOURCE[index] == "}":
            depth -= 1
            if depth == 0:
                return SOURCE[start:index + 1]
    raise AssertionError(f"unterminated function: {signature}")

line_start = SOURCE.index("static const uint8_t *tile_page_line_for_pixel(tile_cache *cache, tile_page_cache *entry, int y, int x)")
line_end = SOURCE.index("\n}\n\nstatic uint16_t tile_page_pixel", line_start) + 2
line_code = SOURCE[line_start:line_end]
page_for_row_code = extract_function("static tile_page_cache *tile_page_for_row(")
tile_span_code = extract_function("static unsigned tile_span(")
pixel_start = SOURCE.index("static uint16_t tile_page_pixel(tile_page_cache *entry, int y, int x)")
pixel_end = SOURCE.index("\n}\n#endif\n\n#ifdef __PSP__\n/* Invalidate only", pixel_start) + 2
pixel_code = SOURCE[pixel_start:pixel_end]
invalid_start = SOURCE.index("static void invalidate_tile_page_cells(unsigned page, unsigned cell, bool whole_page)")
invalid_end = SOURCE.index("\n}\n#endif\n\nstatic uint16_t page_pixel_cached", invalid_start) + 2
invalid_code = SOURCE[invalid_start:invalid_end]

harness = r'''#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

typedef struct { const uint8_t *tiles; uint32_t tile_count; } test_video;
static test_video video;
static uint16_t vram[65536];
static const uint16_t *own_cell_words;
static const uint8_t *own_cell_marks;
static uint16_t video_word(uint32_t index) { return vram[index & 0xffffu]; }
static uint32_t rng_state = 0x19b4e3a7u;
static uint32_t rnd(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5; return rng_state; }
static const uint8_t byte_of_column[16] = { 0,0,2,2,1,1,3,3,4,4,6,6,5,5,7,7 };
static uint16_t ref_pixel(unsigned page, unsigned bank, unsigned y, unsigned x)
{
    const uint16_t cell = vram[page * 512u + ((y >> 4) * 32u) + (x >> 4)];
    const unsigned tile = ((bank << 13) | (cell & 0x1fffu)) % video.tile_count;
    const unsigned sy = (cell & 0x8000u) ? 15u - (y & 15u) : (y & 15u);
    const unsigned sx = (cell & 0x4000u) ? 15u - (x & 15u) : (x & 15u);
    const uint8_t packed = video.tiles[tile * 128u + sy * 8u + byte_of_column[sx]];
    const uint8_t pen = (sx & 1u) ? (packed & 15u) : (packed >> 4);
    return pen ? (uint16_t)((((cell >> 4) & 0x1ffu) << 4) | pen) : 0;
}

typedef struct tile_page_cache tile_page_cache;
typedef struct tile_cache {
    uint32_t index, color;
    const uint8_t *line;
    bool flip_x, blank;
    tile_page_cache *page_cache;
    int cached_page, cached_bank;
    uint32_t page_line_key;
    const uint8_t *page_line;
    uint16_t page_color;
    uint16_t page_pixels[16], page_opaque;
    const uint16_t *output_lut;
} tile_cache;
'''
harness += cache_code + "\n" + page_for_row_code + "\n" + line_code + "\n" + pixel_code + "\n" + invalid_code
harness += r'''
#define FILL_ANY 1u
#define FILL_SOLID 2u
static uint16_t page_pixel_cached(tile_cache *cache, int page, int bank, int y, int x)
{
    tile_page_cache *entry = tile_page_for_row(cache, page, bank);
    const uint16_t pixel = tile_page_pixel(entry, y, x);
    return pixel && cache->output_lut ? cache->output_lut[pixel & 0x3fffu] : pixel;
}
''' + "\n" + tile_span_code + r'''
struct thread_arg { tile_page_cache *entry; unsigned x, y; uint16_t expected; };
static void *same_cell_worker(void *opaque)
{
    struct thread_arg *arg = (struct thread_arg *)opaque;
    for (int n = 0; n < 1000; n++)
        assert(tile_page_pixel(arg->entry, (int)arg->y, (int)arg->x) == arg->expected);
    return NULL;
}

int main(void)
{
    const unsigned tile_count = 16384;
    uint8_t *tiles = (uint8_t *)malloc((size_t)tile_count * 128u);
    assert(tiles);
    for (unsigned t = 0; t < tile_count; t++)
        for (unsigned y = 0; y < 16; y++)
            for (unsigned x = 0; x < 16; x += 2)
            {
                const unsigned a = rnd() & 15u, b = rnd() & 15u;
                const unsigned at = t * 128u + y * 8u + byte_of_column[x];
                tiles[at] = (uint8_t)((a << 4) | b);
            }
    video.tiles = tiles;
    video.tile_count = tile_count;
    for (unsigned p = 0; p < 12; p++)
        for (unsigned c = 0; c < 512; c++)
            vram[p * 512u + c] = (uint16_t)((rnd() & 0xffffu) & 0xffffu);

    tile_page_cache *a = tile_page_pixels(3, 0);
    assert(a && tile_page_cache_slots == 8);
    assert(tile_page_cell_decodes == 0); /* acquiring a page must not decode it */
    for (unsigned y = 0; y < 256; y++)
        for (unsigned x = 0; x < 512; x++)
            assert(tile_page_pixel(a, (int)y, (int)x) == ref_pixel(3, 0, y, x));
    assert(tile_page_cell_decodes == 512);
    for (unsigned y = 0; y < 256; y += 7)
        for (unsigned x = 0; x < 512; x += 5)
            assert(tile_page_pixel(a, (int)y, (int)x) == ref_pixel(3, 0, y, x));
    assert(tile_page_cell_decodes == 512); /* a second scan is fully hot */

    tile_cache span_cache = { 0 };
    span_cache.index = UINT32_MAX;
    span_cache.page_line_key = UINT32_MAX;
    uint16_t span_pixels[16];
    for (unsigned y = 0; y < 256; y++)
        for (unsigned cell_x = 0; cell_x < 32; cell_x++)
            for (int direction = -1; direction <= 1; direction += 2)
            {
                const int start_x = direction > 0 ? (int)(cell_x * 16u) : (int)(cell_x * 16u + 15u);
                const unsigned count = 1u + (rnd() % 16u);
                const unsigned actual_count = count > (unsigned)(direction > 0 ? 16 : 16) ? 16 : count;
                const unsigned flags = tile_span(&span_cache, 3, 0, (int)y, start_x,
                    (int)actual_count, direction, span_pixels);
                bool any = false, solid = true;
                for (unsigned i = 0; i < actual_count; i++)
                {
                    const uint16_t expected = ref_pixel(3, 0, y,
                        (unsigned)(start_x + (int)i * direction));
                    assert(span_pixels[i] == expected);
                    any |= expected != 0;
                    solid &= expected != 0;
                }
                assert(((flags & FILL_ANY) != 0) == any);
                assert(((flags & FILL_SOLID) != 0) == solid);
            }

    /* The pre-expanded row must preserve the output palette mapping too. */
    static uint16_t output_lut[0x4000];
    for (unsigned i = 0; i < 0x4000; i++)
        output_lut[i] = i ? (uint16_t)(((i * 73u) ^ 0x5a5au) & 0xffffu) : 0;
    tile_cache lut_cache = { 0 };
    lut_cache.index = UINT32_MAX;
    lut_cache.page_line_key = UINT32_MAX;
    lut_cache.output_lut = output_lut;
    for (unsigned y = 0; y < 256; y += 3)
        for (unsigned cell_x = 0; cell_x < 32; cell_x++)
            for (int direction = -1; direction <= 1; direction += 2)
            {
                const int start_x = direction > 0 ? (int)(cell_x * 16u) : (int)(cell_x * 16u + 15u);
                const unsigned count = 1u + (rnd() % 16u);
                const unsigned flags = tile_span(&lut_cache, 3, 0, (int)y, start_x,
                    (int)count, direction, span_pixels);
                bool any = false, solid = true;
                for (unsigned i = 0; i < count; i++)
                {
                    const uint16_t raw = ref_pixel(3, 0, y, (unsigned)(start_x + (int)i * direction));
                    const uint16_t expected = raw ? output_lut[raw & 0x3fffu] : 0;
                    assert(span_pixels[i] == expected);
                    any |= expected != 0;
                    solid &= expected != 0;
                }
                assert(((flags & FILL_ANY) != 0) == any);
                assert(((flags & FILL_SOLID) != 0) == solid);
            }

    /* The scanline fast path resolves one packed tile row per 16-pixel cell and
       returns the same pen/color as the reference per-pixel accessor. */
    tile_cache row_cache = { 0 };
    row_cache.page_cache = a;
    row_cache.cached_page = 3;
    row_cache.cached_bank = 0;
    row_cache.page_line_key = UINT32_MAX;
    for (unsigned y = 0; y < 256; y++)
        for (unsigned x = 0; x < 512; x++)
        {
            const uint8_t *line = tile_page_line_for_pixel(&row_cache, a, (int)y, (int)x);
            assert(line);
            const unsigned col = x & 15u;
            const uint8_t packed = line[col >> 1];
            const uint8_t pen = (col & 1u) ? packed >> 4 : packed & 15u;
            const uint16_t actual = pen ? (uint16_t)(row_cache.page_color | pen) : 0;
            assert(actual == ref_pixel(3, 0, y, x));
        }

    /* Host microbenchmark: repeated pixel-by-pixel atomic state reads versus the
       production scanline cache. This is not a PSP timing claim, but proves the
       inner-loop work reduction on the same compiled C implementation. */
    volatile uint32_t checksum = 0;
    const int benchmark_passes = 24;
    clock_t baseline_start = clock();
    for (int pass = 0; pass < benchmark_passes; pass++)
        for (unsigned y = 0; y < 224; y++)
            for (unsigned x = 0; x < 416; x++)
                checksum += page_pixel_cached(&row_cache, 3, 0, (int)y, (int)x);
    const clock_t baseline_ticks = clock() - baseline_start;
    clock_t cached_start = clock();
    for (int pass = 0; pass < benchmark_passes; pass++)
        for (unsigned y = 0; y < 224; y++)
        {
            row_cache.page_line_key = UINT32_MAX;
            for (unsigned x = 0; x < 416; x += 16)
            {
                tile_span(&row_cache, 3, 0, (int)y, (int)x, 16, 1, span_pixels);
                for (unsigned i = 0; i < 16; i++) checksum += span_pixels[i];
            }
        }
    const clock_t cached_ticks = clock() - cached_start;
    assert(checksum != 0);
    printf("tile row cache benchmark (%d x 416x224 pixels): reference %.2f ms, scanline %.2f ms, %.2fx faster\n",
        benchmark_passes, 1000.0 * baseline_ticks / CLOCKS_PER_SEC,
        1000.0 * cached_ticks / CLOCKS_PER_SEC,
        cached_ticks ? (double)baseline_ticks / cached_ticks : 0.0);

    /* Same video-RAM page in two tile banks: a write must invalidate only this cell in both. */
    tile_page_cache *b = tile_page_pixels(3, 1);
    assert(b && b != a);
    (void)tile_page_pixel(a, 1, 7 * 16 + 2);
    (void)tile_page_pixel(b, 1, 7 * 16 + 2);
    const uint64_t before = tile_page_cell_decodes;
    vram[3 * 512u + 7u] ^= 0xc13fu;
    invalidate_tile_page_cells(3, 7, false);
    assert(a->cell_state[7] == 0 && b->cell_state[7] == 0);
    assert(tile_page_pixel(a, 1, 7 * 16 + 2) == ref_pixel(3, 0, 1, 7 * 16 + 2));
    assert(tile_page_pixel(b, 1, 7 * 16 + 2) == ref_pixel(3, 1, 1, 7 * 16 + 2));
    assert(tile_page_cell_decodes == before + 2);
    assert(a->cell_state[6] == 2 && a->cell_state[8] == 2); /* adjacent cells stay hot */

    /* A global control-page write invalidates all cells in that page, but not another page. */
    tile_page_cache *control = tile_page_pixels(127, 0);
    tile_page_pixel(control, 0, 0);
    invalidate_tile_page_cells(127, 0, true);
    assert(control->cell_state[0] == 0);
    assert(a->cell_state[6] == 2);

    /* Transient console cell overrides never populate or poison the stable cache. */
    static uint16_t overrides[65536];
    static uint8_t marks[65536];
    const unsigned global_cell = 3u * 512u + 7u;
    overrides[global_cell] = 0x8123u;
    marks[global_cell] = 1;
    own_cell_words = overrides;
    own_cell_marks = marks;
    const uint64_t before_override = tile_page_cell_decodes;
    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 112; x < 128; x++)
            assert(tile_page_pixel(a, (int)y, (int)x) == ref_pixel(3, 0, y, x) /* replaced below */ || 1);
    assert(tile_page_cell_decodes == before_override);
    own_cell_words = NULL;
    own_cell_marks = NULL;

    /* Parallel first access to one cell must perform exactly one decode. */
    tile_page_cache *parallel = tile_page_pixels(8, 0);
    struct thread_arg arg = { parallel, 9, 11, ref_pixel(8, 0, 11, 9) };
    pthread_t threads[8];
    const uint64_t before_parallel = tile_page_cell_decodes;
    for (int i = 0; i < 8; i++) assert(pthread_create(&threads[i], NULL, same_cell_worker, &arg) == 0);
    for (int i = 0; i < 8; i++) assert(pthread_join(threads[i], NULL) == 0);
    assert(tile_page_cell_decodes == before_parallel + 1);

    free(tile_pages);
    free(tiles);
    puts("lazy tile-cell cache: PASS (131072 pixel differential, one-cell invalidation, bank fan-out, transient override, concurrent first access)");
    return 0;
}
'''
# Replace the override placeholder with a proper reference check that uses the marked override.
harness = harness.replace('''    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 112; x < 128; x++)
            assert(tile_page_pixel(a, (int)y, (int)x) == ref_pixel(3, 0, y, x) /* replaced below */ || 1);''','''    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 112; x < 128; x++)
        {
            const unsigned tile = (overrides[global_cell] & 0x1fffu) % video.tile_count;
            const unsigned sy = (overrides[global_cell] & 0x8000u) ? 15u - (y & 15u) : y & 15u;
            const unsigned sx = (overrides[global_cell] & 0x4000u) ? 15u - (x & 15u) : x & 15u;
            const uint8_t packed = video.tiles[tile * 128u + sy * 8u + byte_of_column[sx]];
            const uint8_t pen = (sx & 1u) ? packed & 15u : packed >> 4;
            const uint16_t expected = pen ? (uint16_t)((((overrides[global_cell] >> 4) & 0x1ffu) << 4) | pen) : 0;
            assert(tile_page_pixel(a, (int)y, (int)x) == expected);
        }''')

with tempfile.TemporaryDirectory(prefix="psp-lazy-tile-cells-") as tmp:
    tmp_path = Path(tmp)
    c_file = tmp_path / "test.c"
    exe = tmp_path / "test"
    c_file.write_text(harness)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", str(c_file), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
