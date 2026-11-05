# PSP performance work — V23

V23 is a measured CPU-path optimization and cache-coherency revision. It is **not** a claim of 60 FPS. The supplied PSP profile that motivated this work reported approximately 22.3 emulated frames/s, with 12.43 ms/frame in sprite drawing, 13.24 ms/frame in layers, 6.21 ms/frame in mixing, and 7.90 ms/frame in YM3438 catch-up. Tile-page cache misses were already zero and only 43 cell decodes occurred, so further page-cache expansion was not a sensible primary target.

## Changes

### 1. Tilemap row/span decoding

The PSP tile renderer now resolves a decoded 16-pixel cell row once per span. It expands the 16 pens into the final output pixels and records opacity as a 16-bit mask. The row renderer then copies the requested contiguous span (or copies it in reverse for negative direction) and derives the `FILL_ANY` / `FILL_SOLID` flags from that mask. This avoids a shared atomic cell-state read, packed-nibble extraction, palette-LUT lookup, and transparency test for every pixel in a span.

The transient console-cell override path continues to use the reference pixel decoder and does not publish override data into the shared cache.

### 2. Exact 1:1 sprite-row path

The common unscaled sprite path has separate direct- and indirect-palette inner loops. It avoids the general zoom/clipping machinery when the row is exactly 1:1. The indirect path retains the hardware end-code-zero behavior; the optimized path is differentially tested against the reference implementation.

### 3. Raw indexed layer retention

The PSP layer raster targets now retain raw indexed pixels in reusable per-layer buffers. Pixel-content epochs are separate from palette epochs. A palette-only change recolors the retained raw rows for the affected layer instead of forcing the emulator's tilemap/text/bitmap raster pass to run again. An unchanged layer does not lock its SDL output texture. Geometry, source content, palette parameters, texture replacement, and visibility still invalidate the relevant cached output.

The PSP diagnostics report raw-target acquisitions, output uploads, SDL texture locks, rows uploaded/skipped, allocation failures, and the ratio of 1:1 versus generic sprite rows. These counters are intended to establish whether the new paths are actually used on hardware.

## Host-side measurements (not PSP frame-time measurements)

The production C functions are exercised by isolated microbenchmarks on the host. One run during this revision reported:

| Path | Reference | Specialized | Result |
|---|---:|---:|---:|
| 24 full 416×224 tile passes | 10.93 ms | 6.33 ms | 1.73× faster |
| 5,000 512-pixel direct 1:1 sprite rows | 7.12 ms | 4.45 ms | 1.60× faster |

These measurements only compare the isolated host CPU loops under test. They do not predict the PSP's bus, cache, compiler, or end-to-end frame rate. The next device run must inspect `sprite row paths`, `GE layer cache`, and the existing per-stage frame timings.

## Hardware finding from the PSP GU and SDL PSP backend

The PSP SDK documentation for `sceGuTexImage` warns that textures in main RAM have a very large fetch penalty and recommends swizzling for performance. Copetti's architecture analysis describes the GE's direct 512-bit path to its 2 MiB eDRAM, versus access to the 32 MiB DDR host-memory pool through the system-bus fabric. See the source links below.

There is a critical interaction with SDL: in the upstream SDL2 PSP renderer (`SDL2` branch), `TextureShouldSwizzle()` explicitly returns false for `SDL_TEXTUREACCESS_STREAMING`. This project creates its layer textures and sprite/shadow atlases as streaming textures, and updates them through `SDL_LockTexture`. `TextureActivate()` therefore submits those textures to `sceGuTexImage` with the swizzled flag false. In other words, the CPU-side texture buffers are linear host-memory textures, precisely the access pattern the GU documentation warns about.

This is a stronger architectural target than further increasing the decoded tile cache. A correct backend change cannot simply flip `swizzled = true`: CPU writes through `SDL_LockTexture` are linear, and must not write into a swizzled layout. The SDL PSP backend needs separate linear lock/staging storage and a swizzled texture backing store, followed by a row/block swizzle at unlock/update time and the appropriate cache writeback/texture-cache invalidation before GE sampling. Texture lifetime and partial-rectangle updates need to preserve this separation. Moving every full-size layer/sprite atlas into eDRAM is not possible: the PSP has only 2 MiB of eDRAM, while the current collection of padded atlases can exceed that budget.

A longer-term renderer redesign can avoid CPU-rasterizing tilemaps and sprites entirely: submit tile/sprite quads (`sceGuDrawArray` supports `GU_SPRITES` and triangles) and use indexed `GU_PSM_T4`/`GU_PSM_T8` texture data plus hardware CLUT loads (`sceGuClutLoad` / `sceGuClutMode`), with swizzled tile graphics and a small eDRAM working set. These are native GU features, not a speculative API. That redesign still requires correct handling of the original board's per-layer priority, flips, palette groups, transparency, shadows, and mixing order; it is not a safe one-line change.

### Important scope limitation

The SDL PSP backend is an external dependency and is not vendored in this source archive. V23 improves and instruments the application's CPU-side paths, but it does not patch the SDL renderer's streaming-texture storage layout. The next high-value hardware experiment is to patch the exact SDL2 PSP backend revision used in the user's build, add linear-lock/swizzled-backing support, and compare GE texture-fetch time and total frame time. Confirm that the runtime backend matches the upstream code inspected here before applying that change.

## PSP measurement protocol for V23

For a meaningful before/after comparison, use the same ROM, stage, camera state, CPU/bus clocks, sound settings, and visible action. Warm the renderer first, then capture at least 300 emulated frames per run and repeat three times. Compare medians of `pre-wait work ms/frame` and the `sprite draw`, `layers`, `mixer`, and `other board/game CPU` phases; do not compare only the displayed FPS counter.

Read the new counters as follows:

- `sprite row paths`: the `1:1 fast` count should be nonzero; the generic count is the scaled/clipped remainder. A zero fast count means the captured scene did not exercise the exact-scale path.
- `GE layer cache`: `SDL texture locks` should be zero on unchanged frames; `rows skipped` should dominate when no layer content or palette changed. Palette-only animation should recolor the affected output without increasing the runtime layer-raster miss count.
- `PSP layer raster cache`: inspect `palette=` misses. The retained raw-index path is specifically intended to remove palette-only rerasterization; persistent palette misses indicate another invalidation dependency remains.
- `GE mixer` and fallback counters must remain correct: V23 is not allowed to exchange speed for software fallback, missing layers, or skipped sprite rows.

The expected direction is a lower `layers` phase on palette-animation frames and a lower `sprite draw` phase when many sprites are exactly 1:1. A higher `mixer` phase may indicate that recoloring/upload work was shifted rather than removed; use the full pre-wait total to decide whether the change actually helped.

## Regression checks

The focused PSP regression scripts validate:

- 131,072 decoded tile pixels against the reference, flip handling, sparse cell reads, one-cell invalidation, and concurrent first-touch decoding;
- exact direct/indirect sprite rows and 50,000 randomized sprite-row cases;
- palette mapping, palette dependency ranges, layer-cache invalidation, and raw-layer upload behavior;
- unchanged frames with zero SDL texture locks and palette-only updates limited to the changed layer;
- 80 frames of actual PSP C sprite/shadow staging, partial atlas-lock failure recovery, and direct-layer lock cleanup;
- randomized shadow/sparse sprite staging and visible bitmap VRAM page invalidation.

## References

- PSPSDK GU API: https://pspdev.github.io/pspsdk/group__GU.html
- PSP architecture and GE/eDRAM/main-memory discussion: https://www.copetti.org/writings/consoles/playstation-portable/
- SDL PSP renderer source inspected: https://github.com/libsdl-org/SDL/blob/SDL2/src/render/psp/SDL_render_psp.c
