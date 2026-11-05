# V28 investigation: title-menu text invalidation

## Finding

The title menu's `run_menu()` called `draw_menu()` on every emulated frame, even when the cursor was stationary. `draw_menu()` erased all three menu rows (`erase_line()` writes 40 text cells per row) and then wrote the same three labels back. The erase followed by the rewrite changes the text-map VRAM cells on every frame; the System 32 bus detects those changed writes and calls `s32_video_vram_changed()`.

The menu occupies text rows 23-25. With the normal text-map base `0x31F000` (map pages 124-127), row 23 is in page 126 and rows 24-25 are in the ordinary data portion of physical VRAM page 127. The old `s32_video_vram_changed()` treated *every* write anywhere in page 127 as a tilemap-register write and invalidated **all** layer caches. Consequently, repeatedly redrawing the menu forced the renderer to rerasterize every active layer, not merely the text layer. There was a second dependency bug: the text-map page base was calculated as `field * 2`, although `draw_text_rows()` addresses it as `field * 0x800` words, i.e. `field * 4` of the 512-word pages.

This is a strong source-level explanation for the reported 30-to-20 FPS drop: a small static overlay was repeatedly causing broad CPU-side layer raster work. The title background legitimately changes `nbg3_scroll_x` every four frames; `apply_video_registers()` copies that to the real register at `0x31FF2A`. Those scroll registers affect NBG3 only, but the old code also treated them as global all-layer invalidations. The menu's ordinary page-127 writes were doing the same thing every frame. The patch fixes both: ordinary page-127 text data follows normal per-layer dependencies, and the NBG3 scroll register block (`0x31FF2A`-`0x31FF2E`) now dirties only NBG3. Other actual geometry/global register writes still invalidate all layers.

## Change

`console/console.c` now remembers the choice already drawn:

- Opening the menu invalidates that state, so all menu rows are drawn once.
- Stationary frames do not write menu text at all.
- Cursor movement recolours only the previously selected and newly selected labels; it does not clear full rows.
- Erasing the menu invalidates the remembered choice.

The video cache dependency fix in `runtime/src/video.c` now calculates text-map pages as `field * 4` and distinguishes actual video-register words (`word_index >= 0xFF80` within page 127) from ordinary VRAM data in that same page. Ordinary page-127 writes invalidate only the layers that depend on that page and only the changed tile cell; true global register writes still invalidate all layers and all cached tile cells; the NBG3 scroll register block invalidates only NBG3 and leaves tile-cell caches intact.

This removes repeated text-map mutations during idle menu frames and avoids dirtying the PSP text-layer raster cache unnecessarily. It also reduces cursor-movement work to recolouring only two labels.

The same static-page policy is now applied to OPTIONS and CONTROLS. OPTIONS redraws only on first display, cursor movement, or a value change; CONTROLS redraws only on first display, cursor/player changes, or changes to its key-capture prompt. BEST TIMES now draws once and redraws only when its new-record blink phase changes. The TIME ATTACK clock no longer clears 40 cells before rewriting its centered time string; its monotonically growing text overwrites only the current span. The clock still changes digits during play, so its text-layer invalidation remains a separate dynamic-rendering cost.

## Validation

- `tools/test_console_menu_redraw.py`: verifies initial full draw, no redraw on idle frames, old/new-label-only redraw on cursor movement, change-driven OPTIONS/CONTROLS redraws, BEST TIMES blink-only redraws, and no full-row clock clear.
- `tools/test_psp_layer_raster_cache_contract.py`: passed.
- `tools/test_psp_vram_layer_invalidation_c.py`: passed, including the production `s32_video_vram_changed()` implementation, actual text-map page arithmetic, page-127 data-vs-register separation, per-cell tile-cache invalidation, and NBG3-only scroll-register invalidation.
- `tools/test_psp_layer_upload_cache.py`: passed; all `tools/test_psp_*.py` regression scripts passed in the full suite.
- `tests/test_psp_audio.sh`: passed, confirming the previous native-audio milestone remains intact.
- Full release CMake build of all host targets: passed, including `sonic_game`, `sonic_game_console`, `sonic_game_headless`, and `segasonic_console_headless`.
- PSP-conditional GCC/Clang syntax/compile checks for `console/console.c`, `runtime/src/video.c`, and `runtime/src/machine.c`: passed (with only the repository's existing missing-field-initializer warnings suppressed for the console file).

## Scope and measurement

This is a targeted fix for the exact title-menu transition described, with the same static-page invalidation removed from OPTIONS, CONTROLS and BEST TIMES. It does not establish a measured FPS recovery: a PSP or PPSSPP run comparing the title before and after the change is still needed. The TIME ATTACK clock remains dynamic and changes one or more digits during play; it no longer clears its full row, but any changed digit still invalidates the text layer under the current whole-layer cache.

## Expected hardware diagnostic signature

The old idle title-menu path issued 120 row-clear writes plus 28 label writes per frame. Because the label glyphs were cleared and then rewritten, at least 52 character-cell values changed every frame (up to 56 if the two embedded spaces also differed in attribute; the other blank cells were already blank). Rows 24-25 caused those writes to hit page 127, so the old invalidator marked every layer dirty. The new idle path issues zero menu text writes; an opening frame still performs 120 clears plus 28 label-character writes, and a cursor move rewrites only the previous and new labels (17-21 character writes depending on the old/new item pair, with no full-row clears). With the corrected dependency logic, those text-map writes no longer falsely invalidate unrelated layers.

On the existing PSP diagnostic build, compare `PSP layer raster cache`'s `layers reused/redrawn` counts while the title menu is idle. The animated title background also writes row-scroll data and updates NBG3 scroll registers, so some legitimate `video-RAM` misses can remain after this patch. Before the change, the menu's page-127 writes make those frames redraw every active layer; after it, menu text dirties only text, and NBG3 scroll-register writes dirty only NBG3. Other layers remain reusable unless their own source pages or global geometry actually change. Full cache hits may still be limited by the animated background, so `layers reused/redrawn` is a better check than expecting all misses to disappear. This separates the invalidation improvement from average FPS.

## Broader renderer opportunity

The current invalidation granularity is still a whole text layer. `TEXT_CELL(column,row)` maps each 8x8 character cell into the 64-column text map, but `s32_video_vram_changed()` currently advances one `LAYER_TEXT` epoch for any changed word in any of the four text-map pages. `draw_text_rows()` then scans every visible pixel row. A single changed text-map row therefore triggers 224 x 320 pixel positions of raster work, although the changed map row can affect only eight destination pixel rows (with the text flip accounted for): 28 times more rows than necessary. Three changed menu rows can affect only 24 of 224 pixel rows (about 9.3 times fewer) if partial rasterization is supported.

A more general follow-up is row-granular text dirtiness: map-word writes mark the corresponding eight output rows; character-ROM/RAM writes conservatively mark all rows (or use a character-to-row usage map); geometry/flip/map-register changes mark all rows. The PSP direct-target path would then rasterize only dirty row spans. This matters beyond the console: gameplay HUD paths call `draw_hex_2()`/`draw_hex_4()` from `stage/game_modes.c`, `stage/camera.c` and `player/effects.c`; a changed digit currently advances the same whole-layer text epoch. The GE texture upload path must also accept row-dirty spans: its current `content_epoch` change makes `psp_gu_upload_layer_locked()` walk and upload every visible row, so changing only the CPU rasterizer would leave much of the transfer cost intact. This is a promising renderer-wide optimization for dynamic HUDs and the TIME ATTACK clock, but it is not part of this patch.
