# V20: palette-dependency caches and retained sprite rows

## Target and baseline

The target remains 60 emulated frames/s (16.67 ms of wall-clock work per emulated frame). The supplied V19 PSP log reports 18.6 emulated frames/s / 53.83 ms per frame, with 14.02 ms in sprite drawing, 13.08 ms in layer rendering, 12.94 ms in the GE mixer/preparation phase, and 10.31 ms in sound-board `time_passes` (including 8.53 ms of FM catch-up). GE composition was already completing every sampled frame with no software fallbacks, so V20 focuses on avoiding repeated CPU-side work in the renderer instead of changing the GE submission model.

This is a source-level optimization candidate. The baseline above is the user's measurement; no post-change PSP frame rate is claimed here.

## Palette dependencies are now per output surface

Previously, a write to any palette RAM entry advanced one global palette epoch. That made all layer raster caches, all precoloured layer LUTs, and all sprite-group LUTs appear stale even when the changed entry could not be addressed by that surface.

V20 adds exact address-domain tracking:

- Text source values are 11-bit; tilemap and backdrop values are 13-bit; bitmap values can address the full 14-bit range.
- The palette dependency predicate derives the exact mapped palette interval from the layer's mixer base and shift, including 14-bit wraparound.
- Every layer has its own palette generation. The generation is carried in its GU surface, so the SDL/GE upload cache and the runtime direct-layer raster cache agree about which layers need rebuilding.
- Every sprite priority group has its own generation too. Active groups advance only when their selected palette mapping can reach the changed entry; inactive groups are conservatively advanced on every palette write so an old LUT cannot be resurrected stale after a sprite-grouping mode switch. The existing global generation remains available for frame-level compatibility/diagnostics.
- Both the runtime direct-layer LUT and the SDL/GE-side precolour LUT now expand only the raw pixel domain that the layer can actually produce: text 11-bit, tile/backdrop 13-bit, bitmap 14-bit; sprite LUTs use the active sprite pen mask. The GE palette cache includes the domain size in its key, so a sprite grouping-mode change cannot reuse a partially populated table.
- Bitmap VRAM invalidation is also row-aware. It derives the visible source-page mask from 4/8-bit row pitch, vertical scroll, and visible top/bottom bounds; unrelated bitmap pages no longer invalidate its cached raster.

This also removes a second invalidation leak: the SDL-side palette and layer-upload caches no longer compare all layer surfaces against the global frame epoch.

## Sprite rows remain in the GE atlas when unchanged

The earlier V19 span cache cleared each previous sprite/shadow span and staged it again on every frame. V20 retains a raw source snapshot per output row plus its previous clipped bounds and sprite-palette key. When a row's source pixels, geometry, grouping, shadow semantics, and relevant sprite palette mapping are unchanged, the renderer:

- leaves the prior sprite and shadow texels in the GE atlas;
- retains the previous group bounds for composition;
- avoids the source-pixel classification loop, atlas writes, and texture lock for that row.

Changed rows still clear their old spans, run through the existing sprite/shadow classifier and palette mapping, and rebuild their atlas bounds. A changed global sprite key (including group palette generation or sprite flips) conservatively invalidates the snapshot. Partial texture-lock failure discards the snapshot and all retained spans; the next successful use forces a full atlas clear.

The raw snapshot costs 416 x 224 x 2 = 186,368 bytes of static storage. This is an explicit tradeoff for avoiding a per-frame GE atlas rewrite. A new diagnostic counter reports unchanged rows retained in the atlas.

## Sprite row rasterizer

`draw_sprite_row()` now has a fast path for the common row without a secondary/outside clip. It resolves direct/indirect pen mapping and transparency once per source pen, skips transparent zoom runs, and removes repeated clip/shadow branches from each duplicated output pixel. The original helper-based path remains for rows using the secondary clip. This does not change zoom accumulation, word terminators, direct/indirect palette rules, shadow writes, or row clipping.

## Verification

The following checks passed in this source tree:

- `tools/test_psp_palette_layer_invalidation.py`: compiled production predicates, exhaustively checked every palette address for every layer, all four shifts and all 16 palette banks; also checked sprite source domains from 10 through 14 bits, including wraparound.
- `tools/test_psp_layer_raster_cache_contract.py`: checks the per-layer/per-sprite palette-generation handoff and the persistent raster cache's other invalidation keys.
- `tools/test_psp_sprite_row_fast.py`: 50,000 randomized rows compared against the previous per-pixel reference path.
- `tools/test_psp_sprite_staging_c.py`: production PSP C staging code compiled with fake SDL textures; 80 randomized frames checked pixel-for-pixel, then an identical frame verified zero texture locks and exact retained bounds; lock-failure recovery was also checked.
- `tools/test_psp_shadow_staging.py`: 200 randomized sprite/shadow updates and the alpha-127 half-intensity rule.
- `tools/test_psp_sprite_sparse.py`: 160 randomized sparse sprite updates compared with the full bounding-rectangle reference.
- `tools/test_psp_vram_layer_invalidation_c.py` and `tools/test_psp_direct_layer_lut.py`: 4/8-bit bitmap page windows including scroll wrap, production invalidation wiring, and 72,000 indexed-colour mapping cases. The layer-cache contract also guards the GE CLUT source-domain loop and its domain-size cache key.
- PSP-conditional `runtime/src/video.c` passed host GCC syntax checking with `-D__PSP__ -Wall -Wextra -Werror`.
- The host `s32runtime` and `sonic_game_console` CMake targets built successfully in Release mode.

These are correctness/build checks, not PSP hardware performance measurements. The remaining measured 8.53 ms FM catch-up cost is not addressed by V20. Re-run the same title/gameplay workload on the PSP and compare sprite drawing, layer rasterization, GE staging/locks, sound catch-up and total wall time. The goal remains 16.67 ms/frame; this change does not claim that it has been achieved.
