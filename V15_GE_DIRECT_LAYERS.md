# V15 — native-resolution fused layer targets and sparse GE sprite preparation

## What changed

V15 keeps the V8/V14 native output dimensions and frame policy. It adds two concrete changes to the existing PSP GE path.

### 1. Fuse layer palette expansion into rasterization

`runtime/src/video.c` now supports writing each layer directly into its persistent ABGR1555 SDL streaming texture. The renderer builds/reuses a per-layer 16K color LUT and applies it while decoding tile, text, bitmap and backdrop pixels. This removes the later full-layer palette-index scan/conversion/copy in `psp_gu_upload_layer()` for eligible frames.

The direct target is used only when the GE layer compositor is eligible and all 8 streaming textures lock at the expected 416-pixel pitch. Otherwise the existing raw palette-index buffers and reference upload/software paths remain available.

### 2. Replace repeated sprite bounding-rectangle conversion with sparse updates

`ports/sdl2/main.c` previously found a bounding rectangle per sprite priority group, then scanned every pixel in every rectangle to convert sprite pixels. Rectangles from multiple groups can overlap and include large transparent areas.

V15 now:

- Uses `video.sprite_rows` to skip rows already known to contain no sprite commands.
- Counts actual visible pixels and forms tight per-group bounds in one pass.
- Retains the prior frame's occupied texture coordinates in a dynamically grown list.
- Clears only those previously occupied texels.
- Uses a second sprite-bearing-row pass to write only current visible pixels into persistent full-screen priority-group textures.
- Draws only each group's tight source/destination rectangle through SDL's PSP GU renderer.

This changes sprite preparation from repeated scans of each group's entire rectangle to two scans of sprite-bearing rows plus sparse clearing and writes proportional to actual visible sprite pixels. The sparse index list grows only to the number of actual visible sprite pixels and can fail safely to the original software mixer under memory pressure.

## Source changes

- `runtime/include/s32/video.h`: GU direct-layer target API, precolored-frame flag and source sprite-row occupancy pointer.
- `runtime/src/video.c`: pointer-backed layer buffers, per-layer palette LUTs, LUT fusion in native rasterizers, direct layer-target locking and precolored software fallback handling.
- `ports/sdl2/main.c`: direct locked layer textures, sparse per-group sprite texture updates, saved occupied positions and row skipping.
- `tools/test_psp_direct_layer_lut.py`: randomized palette expansion equivalence.
- `tools/test_psp_sprite_sparse.py`: randomized multi-frame sparse group texture equivalence including flips, groupings, moving sprites and clearing previous positions.

## Validation performed

- Native runtime, console game libraries and headless executable build.
- PSP-conditional `runtime/src/video.c` passes `-Wall -Wextra -Werror -fsyntax-only`.
- Palette LUT test: 72,000 randomized indexed-to-ABGR1555 mappings pass.
- Sparse sprite update differential model: 160 randomized frames at both 320 and 416 pixel widths pass against the full bounding-rectangle reference, including stale-pixel clearing and flips.
- The `psp_gu_prepare_sprite_groups()` C helper was extracted with interface stubs and passed `-Wall -Wextra -Werror -fsyntax-only`.
- Patch applies cleanly to the V14 source tree.

## Constraints

No downscaling, frame skipping, game-clock acceleration or altered sprite update interval is introduced. The software/reference path remains available for blending, shadows, overlay screens, allocation failure or texture-lock failure.

The container does not include `psp-gcc`/PSPDEV or the PSP SDL2 SDK. Therefore this source cannot be truthfully described as a linked PSP EBOOT or a verified 60-FPS hardware build. Actual Allegrex compilation, PSP memory headroom and target frame-time improvement remain to be checked on a PSPDEV environment and hardware.
