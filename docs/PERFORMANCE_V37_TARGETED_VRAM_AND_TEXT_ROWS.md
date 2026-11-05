# V37 targeted VRAM invalidation and partial text-row uploads

## What changed

The retained GE-layer cache no longer treats the complete video-register page as a dependency of every layer. `s32_video_vram_changed()` now distinguishes ordinary data words from the final 128 register words, maps changed registers to the raster layers that consume them, and maps ordinary VRAM words to only the NBG/text/bitmap sources that actually reference that page. Window-coordinate, NBG scroll/zoom/page, bitmap, text, backdrop, global flip and layer-enable dependencies are handled separately. The 0x86 window-4 bottom coordinate is included in bitmap-window invalidation. Decoded tilemap cells are not discarded for register-only writes.

A bounded hot-word diagnostic records frequently modified VRAM word offsets and write values, alongside per-layer invalidation totals. This makes a future run on the controls screen identify the actual write addresses that are preventing cache reuse instead of reporting only a generic page-127 miss.

Text rendering now retains a map-row-to-character usage index. A changed map cell dirties its visible 8-pixel output band. Character bitmap writes are also tracked even though text-map and character data alias the same physical VRAM: the code resolves the changed glyph and scanline against the set of characters used by each map row, then marks only those visible output rows. Screen flip is accounted for. If the text cache key remains stable, the CPU text rasterizer redraws only dirty rows and the layer surface carries that row mask to the SDL/GE upload path. The uploader skips unmodified rows when converting the retained indexed surface into its cached GE texture.

A palette, geometry, texture or other cache-key change still forces a complete conversion/upload, so partial updates cannot leave stale pixels after a change to the meaning or destination of the raster. Unchanged rows keep their already-converted GE texture contents.

## Validation

- `tools/test_psp_vram_layer_invalidation_c.py` compiles and exercises the production VRAM invalidation routine, including ordinary page-127 data, register-only dependencies, the window-4 bottom register, map-cell preservation and text-map/character-data aliasing.
- `tools/test_psp_layer_raster_cache_contract.py` verifies the layer dependency and row-mask contract.
- `tools/test_psp_layer_upload_cache.py` compiles the production upload functions and differentially checks palette changes, content changes, texture recreation, geometry padding, backdrop behavior, unchanged-frame zero-lock behavior, and a two-row update that uploads exactly two of 218 visible rows while skipping 216.
- `runtime/src/video.c` passes a host C syntax check with `-D__PSP__ -Wall -Wextra -Werror`.

## Limits and next architectural step

This change makes the existing CPU raster/cache path substantially more selective; it does **not** yet replace tilemap rasterization with GE tile primitives. Tile decoding/rasterization and palette conversion for rows that really changed remain CPU work, as does sprite atlas preparation. A real GE tilemap backend should consume the packed tile assets as indexed T4/T8 textures with CLUTs and draw tile quads, rather than asking the CPU to assemble a full-colour layer first. It must preserve the emulator's priority, window, line-scroll, zoom, transparency and palette semantics. That larger backend is not claimed in this patch. Likewise, no full-speed result is claimed from source-level tests; profile the same workload on PSP after the next target build.
