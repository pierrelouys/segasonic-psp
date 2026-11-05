#!/usr/bin/env python3
"""Compile the production VRAM-to-layer invalidation function in a tiny harness."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "runtime/src/video.c").read_text()

# TEXT_LAYER is 0x31F000; menu rows 23-25 span page 126 and the data part
# of page 127, all below the actual register window at word 0xFF80.
text_map_base_word = (0x31F000 & 0x1FFFF) >> 1
menu_row_words = [text_map_base_word + row * 64 for row in (23, 24, 25)]
assert [word >> 9 for word in menu_row_words] == [126, 127, 127]
assert all(word < 0xFF80 for word in menu_row_words)
start = source.index("void s32_video_vram_changed(uint32_t word_index, uint16_t old_value, uint16_t new_value)")
brace = source.index("{", start)
depth = 0
end = None
for i in range(brace, len(source)):
    if source[i] == "{":
        depth += 1
    elif source[i] == "}":
        depth -= 1
        if depth == 0:
            end = i + 1
            break
assert end is not None, "could not extract s32_video_vram_changed()"
function = source[start:end]

def extract_function(name, return_type="bool"):
    start = source.index(f"static {return_type} {name}(")
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[start:i + 1]
    raise AssertionError(f"unterminated function: {name}")

bitmap_dependency = extract_function("bitmap_vram_page_used")
register_dependencies = extract_function("psp_video_register_dependencies", "uint32_t")
vram_record_write = extract_function("psp_vram_record_write", "void")
text_usage_rebuild = extract_function("psp_video_rebuild_text_character_usage", "void")
text_mark_map_row = extract_function("psp_video_mark_text_map_row", "bool")
text_mark_character_row = extract_function("psp_video_mark_text_character_row", "bool")
tile_cache_invalidation = extract_function("invalidate_tile_page_cells", "void")

harness = r'''#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LAYER_TEXT, LAYER_NBG0, LAYER_NBG1, LAYER_NBG2, LAYER_NBG3,
       LAYER_BITMAP, LAYER_SPRITES, LAYER_BACKDROP, LAYERS };
#define PSP_VRAM_HOT_WORD_COUNT 64u
#define PSP_VRAM_HOT_WORD_PROBES 4u
static uint64_t layer_raster_vram_epoch[LAYERS] = {1,1,1,1,1,1,1,1};
static uint16_t text_register, bitmap_mode, bitmap_scroll, window_control, line_control;
static uint16_t video_ram_words[65536];
static uint8_t layer_raster_dirty_rows[LAYERS][224];
static uint8_t psp_text_character_row_users[512][32];
static uint16_t psp_text_usage_register;
static bool psp_text_usage_valid;
typedef struct { uint16_t word, value; uint32_t writes; bool valid; } psp_vram_hot_word;
static psp_vram_hot_word psp_vram_hot_words[PSP_VRAM_HOT_WORD_COUNT];
static uint64_t psp_vram_layer_invalidations[LAYERS];
static struct { struct { int top, bottom; } visible; } video = { .visible = { 0, 223 } };
static bool bit(uint32_t value, int number) { return ((value >> number) & 1u) != 0; }
static int configured_pages[4][4] = {
    {20,21,22,23}, {40,41,42,43}, {60,61,62,63}, {80,81,82,83}
};
static uint16_t video_word(uint32_t index) { return video_ram_words[index & 0xffffu]; }
static uint16_t video_register(uint32_t reg) {
    if (reg == 0x5c) return text_register;
    if (reg == 0x00) return bitmap_mode;
    if (reg == 0x8a) return bitmap_scroll;
    if (reg == 0x06) return window_control;
    if (reg == 0x04) return line_control;
    return 0;
}
static int pages_of(int number, int *pages) {
    for (int i=0; i<4; ++i) pages[i] = configured_pages[number][i];
    return 0;
}
enum { TILE_PAGE_CELLS = 512 };
typedef struct { bool valid; int page; volatile uint32_t cell_state[TILE_PAGE_CELLS]; } tile_page_entry;
static tile_page_entry *tile_pages;
static int tile_page_cache_slots;
static void tile_page_lock(void) { }
static void tile_page_unlock(void) { }
'''

checks = r'''
static void expect_word(uint32_t word_index, unsigned expected_mask, const char *label) {
    uint64_t before[LAYERS];
    memcpy(before, layer_raster_vram_epoch, sizeof(before));
    video_ram_words[word_index & 0xffffu] = 1;
    video_ram_words[word_index & 0xffffu] = 1;
    s32_video_vram_changed(word_index, 0, 1);
    for (int i=0; i<LAYERS; ++i) {
        const bool changed = layer_raster_vram_epoch[i] == before[i] + 1;
        const bool expected = (expected_mask & (1u << i)) != 0;
        if (changed != expected) {
            fprintf(stderr, "%s: layer %d changed=%d expected=%d\n", label, i, changed, expected);
            exit(1);
        }
    }
}
static void expect_page(int page, unsigned expected_mask, const char *label) {
    expect_word((uint32_t)page * 512u, expected_mask, label);
}
static void expect_register(uint32_t word, uint16_t old_value, uint16_t new_value, unsigned expected_mask, const char *label) {
    uint64_t before[LAYERS];
    memcpy(before, layer_raster_vram_epoch, sizeof(before));
    s32_video_vram_changed(word, old_value, new_value);
    for (int i=0; i<LAYERS; ++i) {
        const bool changed = layer_raster_vram_epoch[i] == before[i] + 1;
        const bool expected = (expected_mask & (1u << i)) != 0;
        if (changed != expected) { fprintf(stderr, "%s: layer %d changed=%d expected=%d\n", label, i, changed, expected); exit(1); }
    }
}
int main(void) {
    static tile_page_entry entries[2];
    entries[0].valid = true; entries[0].page = 21;
    for (int cell = 0; cell < TILE_PAGE_CELLS; ++cell) entries[0].cell_state[cell] = 2;
    entries[1].valid = true; entries[1].page = 127;
    for (int cell = 0; cell < TILE_PAGE_CELLS; ++cell) entries[1].cell_state[cell] = 2;
    tile_pages = entries; tile_page_cache_slots = 2;

    /* 4-bit bitmap rows 0..223 occupy pages 0..55, so NBG pages 61/82
       are no longer treated as bitmap dependencies. */
    expect_page(21, (1u<<LAYER_NBG0) | (1u<<LAYER_BITMAP), "NBG0 page");
    if (entries[0].cell_state[0] != 0 || entries[0].cell_state[1] != 2) {
        fprintf(stderr, "single-cell VRAM write failed to invalidate only cell 0\n"); return 1;
    }
    expect_page(42, (1u<<LAYER_NBG1) | (1u<<LAYER_BITMAP), "NBG1 page");
    expect_page(61, (1u<<LAYER_NBG2), "NBG2 page outside bitmap window");
    expect_page(82, (1u<<LAYER_NBG3), "NBG3 page outside bitmap window");
    expect_page(55, (1u<<LAYER_BITMAP), "last 4-bit bitmap page");
    expect_page(56, 0, "first unused 4-bit bitmap page");

    /* 8-bit rows have a 256-byte-word stride and touch 112 pages from 0..111. */
    bitmap_mode = 0x0800;
    expect_page(105, (1u<<LAYER_BITMAP), "8-bit bitmap active page");
    expect_page(112, 0, "8-bit bitmap unused page");

    /* Scrolling wraps the physical row window independently in each bitmap mode. */
    bitmap_scroll = 200;
    expect_page(105, (1u<<LAYER_BITMAP), "8-bit wrapped bitmap page");
    expect_page(90, 0, "8-bit gap page after wrap");
    bitmap_mode = 0;
    bitmap_scroll = 400;
    expect_page(110, (1u<<LAYER_BITMAP), "4-bit wrapped bitmap page");
    expect_page(50, 0, "4-bit page outside wrapped window");

    /* Text map pages are field*0x800 words = four 512-word pages per field;
       character pages are selected independently by the low three bits. */
    text_register = 0x17; /* map pages 4..7; character pages 112..127 */
    expect_page(3, (1u<<LAYER_BITMAP), "page before text map");
    expect_page(4, (1u<<LAYER_TEXT) | (1u<<LAYER_BITMAP), "text map first page");
    expect_page(7, (1u<<LAYER_TEXT) | (1u<<LAYER_BITMAP), "text map last page");
    text_register = 1;    /* map pages 0..3; character pages 16..31 */
    video_ram_words[0x0000u] = 288; /* row 0 displays character 288 */
    expect_page(25, (1u<<LAYER_TEXT) | (1u<<LAYER_BITMAP), "visible text character page");
    expect_word(0xFE00u, (1u<<LAYER_BITMAP), "ordinary page-127 data outside text map");

    /* With the normal title text-map base (0x1F7), row 24 is in the ordinary
       data portion of page 127. It dirties text, not every layer. The actual
       tilemap registers begin at word 0xFF80 within that same 1-KiB page. */
    text_register = 0x1F7;
    expect_word(0xFDC0u, (1u<<LAYER_TEXT) | (1u<<LAYER_BITMAP), "title menu row 23");
    expect_word(0xFE00u, (1u<<LAYER_TEXT) | (1u<<LAYER_BITMAP), "title menu row 24");
    expect_word(0xFE40u, (1u<<LAYER_TEXT) | (1u<<LAYER_BITMAP), "title menu row 25");
    if (!layer_raster_dirty_rows[LAYER_TEXT][184] || !layer_raster_dirty_rows[LAYER_TEXT][191] ||
        !layer_raster_dirty_rows[LAYER_TEXT][192] || !layer_raster_dirty_rows[LAYER_TEXT][199] ||
        !layer_raster_dirty_rows[LAYER_TEXT][200] || !layer_raster_dirty_rows[LAYER_TEXT][207]) {
        fprintf(stderr, "menu text writes did not isolate the three affected 8-line output bands\n"); return 1;
    }
    memset(layer_raster_dirty_rows[LAYER_TEXT], 0, sizeof(layer_raster_dirty_rows[LAYER_TEXT]));
    /* Character graphics alias the map pages. A write to glyph 480's first row
       also dirties every map row which references that glyph, not just row 24. */
    text_register = 0x1F7;
    video_ram_words[0xFA81] = 480;
    s32_video_vram_changed(0xFA81u, 0, 480);
    memset(layer_raster_dirty_rows[LAYER_TEXT], 0, sizeof(layer_raster_dirty_rows[LAYER_TEXT]));
    video_ram_words[0xFE01] = 1;
    s32_video_vram_changed(0xFE01u, 0, 1);
    if (!layer_raster_dirty_rows[LAYER_TEXT][80] || !layer_raster_dirty_rows[LAYER_TEXT][192]) {
        fprintf(stderr, "aliased character write failed to dirty both glyph-use row and map row\n"); return 1;
    }
    memset(layer_raster_dirty_rows[LAYER_TEXT], 0, sizeof(layer_raster_dirty_rows[LAYER_TEXT]));
    bitmap_mode = 0x0200;
    video_ram_words[0xFA81] = 480;
    s32_video_vram_changed(0xFA81u, 480, 480);
    if (!layer_raster_dirty_rows[LAYER_TEXT][168] || !layer_raster_dirty_rows[LAYER_TEXT][175]) {
        fprintf(stderr, "screen flip did not mirror the partial text dirty rows\n"); return 1;
    }
    bitmap_mode = 0;
    expect_word(0xFF7Fu, (1u<<LAYER_BITMAP), "offscreen text row and ordinary page-127 data");
    if (entries[1].cell_state[0] != 0 || entries[1].cell_state[0x40] != 0 ||
        entries[1].cell_state[0x17F] != 0 || entries[1].cell_state[1] != 0) {
        fprintf(stderr, "ordinary page-127 data writes should invalidate only their tile cells\n"); return 1;
    }
    expect_register(0xFF95u, 0, 1, (1u<<LAYER_NBG3), "NBG3 scroll-X register");
    expect_register(0xFF96u, 0, 1, (1u<<LAYER_NBG3), "NBG3 scroll fractional register");
    expect_register(0xFF97u, 0, 1, (1u<<LAYER_NBG3), "NBG3 scroll-Y register");
    if (entries[1].cell_state[2] != 2) {
        fprintf(stderr, "NBG3 scroll register must not invalidate tilemap cells\n"); return 1;
    }
    expect_register(0xFF80u, 0, 0x0200u, (1u<<LAYER_TEXT) | (1u<<LAYER_NBG0) | (1u<<LAYER_NBG1) | (1u<<LAYER_NBG2) | (1u<<LAYER_NBG3) | (1u<<LAYER_BITMAP) | (1u<<LAYER_BACKDROP), "global screen flip");
    expect_register(0xFF80u, 0, 0x0400u, (1u<<LAYER_NBG0) | (1u<<LAYER_NBG1) | (1u<<LAYER_NBG2) | (1u<<LAYER_NBG3), "tile bank bit");
    expect_register(0xFF81u, 0, 1, 0, "layer-enable-only register write");
    expect_register(0xFF83u, 0, 0x0001u, (1u<<LAYER_NBG0), "NBG0 window selector");
    window_control = 0x0001u;
    expect_register(0xFFB0u, 0, 1, (1u<<LAYER_NBG0), "selected window 0 coordinates");
    expect_register(0xFFAEu, 0, 1, (1u<<LAYER_TEXT), "text register");
    expect_register(0xFFAFu, 0, 1, (1u<<LAYER_BACKDROP), "backdrop register");
    expect_register(0xFFC3u, 0, 1, (1u<<LAYER_BITMAP), "window4 bottom coordinate");
    expect_register(0xFFC4u, 0, 1, (1u<<LAYER_BITMAP), "bitmap X-scroll register");
    if (entries[1].cell_state[0] != 0 || entries[1].cell_state[2] != 2) {
        fprintf(stderr, "video register writes must not invalidate map-cell decode data\n"); return 1;
    }
    puts("PASS: bitmap VRAM pages are limited to the current 4/8-bit visible row window, including scroll wrap");
    puts("PASS: text map page math matches the renderer's field*0x800-word base");
    puts("PASS: page-127 text-map data invalidates only dependent layers; register writes invalidate only dependent rasters and leave decoded map cells intact");
    puts("PASS: production s32_video_vram_changed() invalidates only dependent layers");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="psp-vram-cache-") as directory:
    directory = Path(directory)
    c_file = directory / "test.c"
    exe = directory / "test"
    c_file.write_text(harness + bitmap_dependency + register_dependencies + vram_record_write + text_usage_rebuild + text_mark_map_row + text_mark_character_row + tile_cache_invalidation + function + checks)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c_file), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
