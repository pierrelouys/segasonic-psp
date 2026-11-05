# V18: GE shadow composition and persistent layer raster cache

## Why this batch

The V17 title-screen measurement supplied for this change was:

| Phase | ms per emulated frame |
|---|---:|
| Other board/game CPU | 10.47 |
| Sprite clear | 0.17 |
| Sprite draw | 13.78 |
| Layers | 18.36 |
| Mixer | 10.84 |
| Video overhead | 0.69 |
| **Pre-wait total** | **54.9** |

The GE diagnostic was more important than the aggregate FPS: 89/89 pictures fell back with `sprite prep/shadow=89`. The CPU had already built the layer textures, but the GE path rejected the frame when it encountered a shadow pixel. The first change is therefore to represent shadows as a separate GE overlay rather than aborting composition.

The second change addresses stable layer scenes. The old renderer rasterized the tilemaps into direct streaming textures on every frame, and each unlock on the PSP SDL backend performs a global data-cache writeback. If the video state has not changed, neither the CPU rasterizer nor the texture locks need to run again.

## Changes

### 1. Sprite shadow masks are represented on the GE

`ports/sdl2/main.c` now stages ordinary sprite pixels and shadow pixels into separate, lazily allocated priority-paired atlases.

- A shadow texel is opaque black in ABGR1555.
- At composition time its texture alpha modulation is set to 127 and the normal `SDL_BLENDMODE_BLEND` operation darkens the already-composed lower-priority destination.
- The overlay is submitted immediately after its sprite group and before higher-priority surfaces.
- The source texture alpha modulation is restored to 255 after the queued copy.
- Shadow pixels are tracked by one previous-frame bounding rectangle per priority group, so they are cleared on the next frame just like sprite pixels.

This removes the unconditional shadow-triggered fallback. Unsupported selective blend masks and other non-equivalent mixer cases still use the software reference mixer.

The half-alpha operation is mathematically selected to reproduce the System 32 5-bit floor-half operation; actual GE rounding and visual equivalence still require hardware validation.

### 2. Persistent direct-layer raster cache

`runtime/src/video.c` retains the pixel pointers and strides returned by the PSP direct-layer texture lock. The PSP SDL streaming texture allocation remains resident after unlock; its contents are reused directly by the GE on subsequent unchanged frames.

A cache hit skips:

- all tilemap, text, bitmap and backdrop rasterization;
- all direct layer texture locks and unlocks;
- the PSP SDL backend's full data-cache writeback for those textures.

A cache miss follows the existing layer rasterizer and writes directly into the streaming textures as before.

The cache is deliberately conservative. The console normally supplies a side-cell override array, but now passes `NULL` when `filled_count == 0`; this avoids disabling caching just because an all-zero marks array exists. If the title screen produces continuous writes to a selected layer's source pages, the log will still report VRAM misses and the raster cache will not make that dynamic layer cheap; the per-layer dependency map only prevents unrelated page writes from needlessly invalidating it. Any frame with active transient cell overrides or a tile observer invalidates the prior cache entry.

The first version used one global video-RAM epoch, which meant an unrelated write invalidated all layers. V18 now tracks a separate VRAM epoch for each rasterized layer and derives page dependencies from the board's actual register layout:

- NBG0–NBG3 each depend on the four 512-word pages selected by their upper-left, upper-right, lower-left and lower-right page registers (`pages_of()`).
- Text depends on its four map pages and its 16 character-data pages selected by register `0x5c`.
- Bitmap is conservatively invalidated by any VRAM page write because its address generator can cover the full VRAM aperture.
- Writes to global video-register words at 0x31FF00-0x31FFFF (word indices 0xFF80-0xFFFF within page 127) invalidate all layers because they can change layer page selection, geometry, flips, windows and other raster state. The NBG3 scroll register block at 0x31FF2A-0x31FF2E is layer-local and invalidates only NBG3. Other data in physical page 127 follows normal page dependencies; it is not itself a register write.

On a frame whose common state is unchanged, only active layers whose own VRAM epoch changed are locked and rerasterized. Other active layers keep their previously rasterized GE texture pointer and row metadata. The mixer still receives the complete active-layer set, combining the freshly updated targets with the reused targets. If a target lock fails, the code restores the software buffers and redraws the full active set, avoiding a mixed partially-cached frame.

In addition, the cache key includes:

- the palette epoch;
- the complete mixer register bank;
- active layer mask;
- external tile bank;
- visible width, wide mode and side offset;
- no transient cell override and no tile observer.

`runtime/src/machine.c` compares the old and new video-RAM word before notifying the video cache. Repeated writes of the same scroll/register value therefore do not force a redraw. The PSP diagnostics distinguish full hits, partial redraws, layers reused/redrawn, and the reason a frame missed the cache (including per-layer VRAM invalidation).

The cache does not claim to accelerate animated tilemaps whose source state genuinely changes every frame. It is an exact reuse optimisation for unchanged layer content and is especially relevant to static intervals on the title screen. Its persistent pixel pointers rely on the PSP SDL renderer's streaming-texture implementation retaining `PSP_TextureData.data` after unlock; the upstream PSP renderer does so, but the precise SDL backend revision bundled with a particular PSPDEV install must still be checked on-device.

### 3. Better measurements

The five-second PSP report now includes:

- GE sprite preparation failure reason and last affected priority pair;
- sprite and shadow atlas locks and staged texel counts;
- direct-layer target creation, locking and pitch failure stages;
- texture creation/scale/blend/lock errors and SDL error text;
- layer raster cache full hits, partial frames, and counts of layers reused versus redrawn;
- cache misses attributed to first use, unsupported GE targets, transient console cells,
  tile observers, per-layer video-RAM page mutation, palette change, layer-mask change,
  tilebank change, geometry change, mixer change, invalid retained texture pointers,
  and direct-target lock failure.

The useful title-screen signals are:

- `GE mixer: composed ...` should become nonzero if the compositor accepts the frame;
- `GE fallback reasons: sprite prep=...` should no longer count shadow-only frames;
- `PSP layer raster cache: full hits ...; misses ...; partial frames ...` should show full hits
  during static intervals and partial frames when only one or a few layers change;
- `layers reused/redrawn .../...` shows whether the per-layer invalidation is preserving work;
- `miss reasons: video-RAM=...` identifies frames where a selected layer's source pages changed;
- `unsupported`, `transient-cells`, `tile-observer` or `bad-target` counts indicate cache
  ineligibility rather than actual content changes;
- `layers` time should fall toward zero on full-cache-hit frames and decrease on partial updates.

## Regression checks

The following checks were run in the development environment:

```sh
python3 tools/test_psp_sprite_staging_c.py
python3 tools/test_psp_shadow_staging.py
python3 tools/test_psp_sprite_sparse.py
python3 tools/test_psp_direct_layer_lut.py
python3 tools/test_psp_layer_raster_cache_contract.py
python3 tools/test_psp_vram_layer_invalidation_c.py
cmake --build build/v18-host --target s32runtime sonic_game_console -j4
cc -std=c11 -O2 -Wall -Wextra -Werror -D__PSP__ -Iruntime/include -c runtime/src/video.c -o /tmp/video-psp-host.o
cc -std=c11 -O2 -Wall -Wextra -Werror -D__PSP__ -Iruntime/include -c runtime/src/machine.c -o /tmp/machine-psp-host.o
```

Results:

- Actual production PSP sprite/shadow staging C code matched a full-frame reference over 80 frames, with changing palette data and all four grouping modes.
- Direct layer lock tests covered padded pitches and partial-lock failure unwinding.
- The production compositor accepted a shadow-bearing test frame and submitted backdrop, sprite, then alpha-127 shadow overlay.
- Shadow overlay arithmetic matched floor-half for all 5-bit channel values.
- Sparse sprite updates matched a full bounding-rectangle reference over 160 frames.
- 72,000 indexed-to-ABGR1555 LUT mappings passed randomized checks.
- Console/video cache-contract checks ensure empty side-cell arrays do not disable reuse, transient overrides invalidate it, and the per-layer page dependency model isolates NBG/text changes while keeping bitmap and register-page invalidation conservative.
- A compiled C harness extracts the production `s32_video_vram_changed()` function and verifies the actual page-to-layer epoch updates for NBG0–NBG3, text-map pages, text-character pages and register page 127.
- Host `s32runtime` and `sonic_game_console` static-library builds passed.
- The PSP-conditional runtime files `video.c` and `machine.c` compiled on the host compiler with `-D__PSP__ -Wall -Wextra -Werror`.

These checks are not a PSPDEV/Allegrex link, a `EBOOT.PBP` build, or real-hardware performance/visual verification.

## Benchmark protocol and baseline

Use the title screen after the Sega logo, not the logo itself. Keep the same screen state, CPU/bus clock and diagnostic window. Record at least three five-second windows and compare the median.

| Measurement | V17 baseline |
|---|---:|
| Emulated FPS | 17.7 |
| Pre-wait work | 54.9 ms/frame |
| Layers | 18.36 ms/frame |
| Sprite draw | 13.78 ms/frame |
| Mixer | 10.84 ms/frame |
| FM catch-up | 8.09 ms/frame (subset of other CPU) |
| GE composed frames | 0 / 89 |
| GE sprite prep/shadow fallbacks | 89 / 89 |

Do not infer a speedup from host tests. The PSP log is the performance result.

## Remaining major work

This batch does not yet move dynamic per-pixel tilemap or sprite rasterization onto GE. On cache misses, `draw_zoomed_rows`, `draw_scrolled_rows`, `draw_text_rows`, `draw_bitmap_rows` and the sprite row decoder still perform CPU-side raster work.

The next architectural step remains a GE tilemap renderer that consumes cached tile-page pens/cell colours as hardware textures and submits tile geometry, followed by sprite descriptors/textures. It must preserve row scroll/select, zoom, flip, windows, palette offsets, transparency and priority. V18 is intended to make the current GE path actually accept shadow-bearing frames and make stable backgrounds cheap while that larger rewrite is developed.
