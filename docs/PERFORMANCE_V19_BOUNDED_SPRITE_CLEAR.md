# V19: bounded sprite-atlas clearing and GE fallback removal

## Performance target

The target remains **60 emulated frames per second** (at most 16.67 ms of wall-clock work per emulated frame). The supplied V18.1 title-screen result was 16.9 FPS / 59.01 ms per frame, with 19.59 ms in the software mixer and zero completed GE compositions. This change is aimed at the concrete reason the GE compositor never ran: its sprite preparation exhausted the per-pixel position-list allocation at 16,384 entries.

This is an implementation step toward 60 FPS, not a claim that the target has been reached. Only a PSP benchmark can establish the performance result.

## Change: remove the per-visible-pixel previous-frame list

The V18.1 implementation retained one `uint32_t` for every visible sprite or shadow texel so it could erase those texels on the next frame. The title-screen diagnostic showed:

- position capacity: 16,384;
- position count: 0;
- reallocations: 0;
- capacity failures: 86;
- completed GE compositions: 0 / 86.

The GE preparation function therefore fell back to the software mixer on every measured frame. It was not a problem with the sprite atlas lock itself: the reported sprite pair-atlas locks were 86 and failures were zero.

V19 replaces the position list with two fixed arrays of horizontal spans: one for normal sprite pixels and one for shadow pixels, each indexed by priority group and scanline. At the start of a frame, the previous spans are cleared from their corresponding paired atlas; the current frame is then staged and its new spans are retained for the next frame. The board renderer also records a conservative clipped x-range for each source sprite row from sprite geometry (once per sprite row, not per output pixel), allowing GE staging to skip empty rows and scan only those row spans rather than every pixel across the full 320/416-pixel width.

- Memory for previous-frame bookkeeping drops from a potentially 93,184-entry / 364 KiB allocation to 28 KiB of fixed row-span state.
- There is no `SDL_realloc` call in sprite preparation and no capacity-growth failure mode.
- The row x-extents are merged once per visible sprite row using the clipped sprite geometry, avoiding extra work in the per-pixel `put_sprite_pixel()` hot path. They may include transparent holes, which is safe because the staging scan still checks each candidate pixel. Horizontal and vertical sprite-buffer flips are applied when the compositor maps those bounds back to its output scan, and the C differential test randomizes all four flip combinations.
- Clearing touches the previous row spans rather than iterating a packed entry for every visible pixel. Empty space between sprites on the same row is cleared too; this is safe because those atlas texels are transparent.
- If staging fails partway through, all old spans are discarded and the next use forces a complete atlas clear, preventing stale texels from leaking into a later frame.
- Existing V17 timing/profile diagnostics and the existing GE, cache, and failure diagnostics remain in place. New counters report sprite and shadow texels cleared by previous-frame row spans and the number of source pixels examined versus the number of full-row candidates. The legacy position-list fields remain visible as zeros so old log parsers and comparisons are not silently broken.

## Verification performed

`python3 tools/test_psp_sprite_staging_c.py` compiles and executes the production staging code extracted from `ports/sdl2/main.c`. It passed:

- 80 consecutive randomized frames across all four sprite-grouping modes;
- ordinary sprites, both shadow encodings, changing palettes, and atlas contents checked pixel-for-pixel against a full-frame reference;
- padded texture pitches;
- partial texture-lock failure unwinding and recovery with a forced full-atlas clear;
- a compositor frame containing a backdrop, normal sprite and shadow, including the alpha-127 shadow submission.

The test compares the entire atlas after every frame, so it also checks that previous-frame row spans clear pixels that disappeared or moved and that no stale pixels survive outside the new frame's spans. It explicitly asserts that the old position-allocation and capacity failure counters stay at zero.

No PSPDEV/Allegrex build, EBOOT build, hardware run, or FPS measurement was available in this environment. The next PSP title-screen log must show GE composed frames increasing and sprite-preparation capacity failures remaining zero. Then compare the same five-second title-screen benchmark against 16.9 FPS / 59.01 ms. The success criterion remains 60 FPS, not merely a nonzero GE-composition count.

## Diagnostics retained

The existing periodic V17 performance report is retained, including emulated FPS, phase timings, game-code breakdown, present/wait timings, sound-board CPU subset, sprite-page cache, and GE/cache/fallback counters. The V17 `GE layer atlas` line had already been superseded in V18 by the more specific `GE layer textures` line, which reports direct target acquires, per-texture locks, indexed uploads and failures. V19 keeps that V18 line and adds only row-span clear and staging-scan counters; it does not remove or suppress diagnostic output.
