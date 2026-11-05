# V22: lazy tilemap-cell decoding for the PSP

## Problem in the V21 profile

The latest hardware profile had the GU path functioning (111 composed frames, zero software fallbacks, zero GE texture failures), but still reported 16.69 ms/frame in layer rasterization. The packed decoded tilemap cache reported 624 whole-page rebuilds during the 111-frame sample. A page is 512x256 pixels / 512 map cells; rebuilding it decodes all 512 cells even when one video-RAM map word changed. This is wasteful for a map update that affects one 16x16 tile.

## Change

- Page lookup now selects an LRU slot and clears only its per-cell state; it does not decode the page.
- The first pixel to touch a cell claims its state atomically, decodes its 16x16 packed pens and color, then publishes the ready state. Other raster workers wait for that one decode rather than duplicating it.
- `s32_video_vram_changed()` invalidates only the corresponding cell across cached page/bank views. Writes to global video-register words 0xFF80-0xFFFF within page 127 conservatively invalidate all cells; the NBG3 scroll-X register at 0xFF95 invalidates only NBG3 and leaves tile cells intact; ordinary page-127 data writes invalidate only their corresponding cell.
- Transient console cell overrides continue to be resolved directly and never contaminate the stable decoded cache.
- The cache can retain up to eight packed pages (~536 KiB including 32-bit per-cell states); allocation degrades to four pages, then uses the reference per-pixel path if four slots cannot be allocated. Four is the minimum because the concurrent raster workers can touch the four pages selected by a tilemap layer.
- The PSP diagnostic now reports `cell decodes` instead of `page rebuilds`; it also reports the actual allocated slot count.

Page-slot lookup is protected by a short spinlock; each cell uses a 32-bit atomic state (invalid / decoding / ready). This is important because layer rows execute concurrently. Map invalidation waits for an in-flight cell decode before marking that cell invalid.

## Regression checks

`tools/test_psp_lazy_tile_cells.py` extracts and compiles the production cache implementation against synthetic map VRAM and tile ROM. It checks every one of the 131,072 pixels in a page against an independent per-pixel reference decoder, covers x/y flips and both low/high pens, verifies that one write invalidates one cell in both cached banks, verifies that unrelated cells remain hot, checks page-127 invalidation, confirms transient overrides bypass the base cache, and launches eight concurrent readers to prove one first-touch decode.

`tools/test_psp_vram_layer_invalidation_c.py` also compiles the production VRAM invalidation function and now checks that map writes clear only the addressed cached cell while register-page writes invalidate the full page. The remaining PSP regression scripts cover the prior GE, layer cache, palette, sprite and YM3438 fast paths.

## Performance claim

This change removes unconditional 512-cell page rebuilds. It does not establish 60 FPS by itself: the next hardware run should compare the new `cell decodes` count to the old 624 page rebuilds, then remeasure layer, FM and sprite wall time. The latest supplied profile still had 7.95 ms/frame FM catch-up and 8.30 ms/frame sprite drawing, so those costs remain to be optimized independently.
