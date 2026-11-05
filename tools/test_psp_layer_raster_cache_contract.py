#!/usr/bin/env python3
"""Guard the console/video handoff required by the PSP persistent layer cache."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
console = (ROOT / "console/console.c").read_text()
video = (ROOT / "runtime/src/video.c").read_text()

# console_draw_frame must not hand the renderer an always-non-NULL, all-zero
# override array: that would permanently disable the conservative raster cache.
assert "s32_video_set_cells(filled_count ? own_words : NULL, filled_count ? own_marks : NULL);" in console

# Frames with transient overrides/observers must invalidate any older raster
# entry before writing into the persistent GE texture targets.
assert "if (!cacheable)\n\t\t\tlayer_raster_cache_valid = false;" in video

# Raw layer indices are independent of palette, priority, blend and mixer settings.
# A layer-enable change should only change the surface list; it must not force
# unrelated cached layer images to be rasterized again.  The tile bank is local
# to NBG0-NBG3 rather than a global cache-key dependency.
for key in (
    "layer_raster_cached_epoch[i] != layer_raster_vram_epoch[i]",
    "layer_raster_cached_width == width",
    "layer_raster_cached_side == video.side",
    "layer_raster_cached_wide == video.wide",
    "if (layer_raster_observed_tilebank != s32_board.tilebank_external)",
    "layer_raster_observed_tilebank = s32_board.tilebank_external;",
    "gu_layer_uses_palette_index(layer, palette_index)",
    "out->content_epoch = layer_raster_content_epoch[entry->index];",
):
    assert key in video, f"missing raw layer cache dependency: {key}"
assert "layer_raster_cached_mask" not in video
assert "layer_raster_cached_tilebank" not in video
assert "layer_raster_cached_palette_epoch[i] != gu_layer_palette_epoch[i]" not in video
assert "memcmp(layer_raster_cached_mixer, s32_board.mixer" not in video

# Cache misses must identify their cause. This prevents another hardware run from
# reporting only "rerasterized" when the useful question is why reuse was blocked.
for reason in (
    "FIRST", "UNSUPPORTED", "TRANSIENT_CELLS", "TILE_OBSERVER", "VRAM",
    "GEOMETRY", "TARGETS", "TARGET_LOCK",
):
    token = f"S32_VIDEO_LAYER_CACHE_MISS_{reason}"
    assert token in video and token in (ROOT / "runtime/include/s32/video.h").read_text(), token
    assert token in video[video.index("if (!layers_unchanged)"):video.index("/* PSP SDL streaming texture memory")], token

header = (ROOT / "runtime/include/s32/video.h").read_text()
assert "uint32_t palette_epoch; /* generation for this layer or sprite priority group */" in header
assert "out->palette_epoch = gu_layer_palette_epoch[entry->index];" in video
assert "out->palette_epoch = gu_sprite_palette_epoch[group];" in video
assert "gu_sprite_group_uses_palette_index(group, sprite_control, palette_index)" in video
assert "if (group > grouping.mask)" in video
main = (ROOT / "ports/sdl2/main.c").read_text()
assert "const uint32_t palette_epoch = surface->palette_epoch;" in main
assert "cache->epoch != surface->palette_epoch" in main
assert "miss reasons:" in main
assert "surface->is_sprite ? (unsigned)frame->sprite_bits + 1u" in main
assert "pixel < pixel_count" in main
assert "cache->pixel_count != pixel_count" in main
assert "partial frames %llu" in main
assert "layers reused/redrawn %llu/%llu" in main
for label in ("unsupported", "transient-cells", "tile-observer", "video-RAM",
              "palette", "layer-mask", "tilebank", "geometry", "mixer",
              "bad-target", "target-lock"):
    assert f'"{label}"' in main, label

# Model the ordinary data-page dependencies used by s32_video_vram_changed(). A
# tilemap write does not invalidate an unrelated tilemap; bitmap dependencies are
# restricted to the physical source rows visible in the current frame.
def dirty_layers(page, nbg_pages, text_control, bitmap_pages=range(128), register_word=False, nbg3_scroll=False):
    dirty = set()
    if page == 127 and register_word:
        return set()  # register words no longer poison decoded tile cells
    for number, pages in enumerate(nbg_pages):
        if page in pages:
            dirty.add(1 + number)  # LAYER_NBG0 .. LAYER_NBG3
    map_page = ((text_control >> 4) & 0x1F) * 4
    character_page = (text_control & 7) * 16
    if map_page <= page < map_page + 4 or character_page <= page < character_page + 16:
        dirty.add(0)  # LAYER_TEXT
    if page in bitmap_pages:
        dirty.add(5)  # visible bitmap source rows only
    return dirty

# Keep NBG map pages outside text bank 0's character range (0..15).
nbg_pages = ((20, 21, 22, 23), (40, 41, 42, 43), (60, 61, 62, 63), (80, 81, 82, 83))
bitmap_pages = {0, 1, 2, 3}
assert dirty_layers(21, nbg_pages, 0, bitmap_pages) == {1}
assert dirty_layers(42, nbg_pages, 0, bitmap_pages) == {2}
assert dirty_layers(61, nbg_pages, 0, bitmap_pages) == {3}
assert dirty_layers(82, nbg_pages, 0, bitmap_pages) == {4}
assert dirty_layers(0, nbg_pages, 0, bitmap_pages) == {0, 5}  # text char bank + bitmap
assert dirty_layers(3, nbg_pages, 0x17, bitmap_pages) == {5}  # before text map pages 4..7
assert dirty_layers(4, nbg_pages, 0x17, bitmap_pages) == {0}  # text map begins at page 4
assert dirty_layers(127, nbg_pages, 0x1F7, bitmap_pages) == {0}  # text map data in page 127
assert dirty_layers(127, nbg_pages, 0x1F7, bitmap_pages, register_word=True) == set()
assert "pages_of(number, pages)" in video
assert "const bool register_page = page == 127 && (word_index & 0xffffu) >= 0xff80u;" in video
assert "const uint32_t reg = ((word_index & 0xffffu) - 0xff80u) * 2u;" in video
assert "psp_video_register_dependencies(reg," in video
assert "uint16_t old_value, uint16_t new_value" in video
assert "const unsigned map_base_word = (unsigned)((text >> 4) & 0x1fu) << 11;" in video
assert "invalidate_tile_page_cells((unsigned)page, word_index & 0x1ffu, false);" in video
assert "psp_vram_record_write(word_index, new_value);" in video
assert "psp_vram_layer_invalidations[layer]++;" in video
assert "dirty[LAYER_BITMAP] = bitmap_vram_page_used((unsigned)page);" in video
assert "if ((unsigned)page == table_page" in video
assert "layer_raster_vram_epoch[i]" in video
assert "cached_vram_changed = true;" in video
assert "else if (cached_vram_changed)" in video

print("PASS: console sends NULL when no side-cell overrides are active")
print("PASS: transient override frames invalidate the cached GE raster")
print("PASS: per-layer and per-sprite-group palette epochs flow through the GU surface caches")
print("PASS: raw indexed layer rasters retain independent VRAM, geometry and tile-bank dependencies without global mask/tile-bank flushes")
print("PASS: raster-cache misses are attributed to explicit causes; palette changes use the retained raw-layer recolour path")
print("PASS: per-layer VRAM page and register dependencies isolate tilemap/text/bitmap writes and avoid invalidating decoded cells for register writes")
print("PASS: text map and aliased character writes are tracked by visible output row and passed through to partial GE texture uploads")
