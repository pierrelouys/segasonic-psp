# V17: title-screen GE mixer and layer atlas

## Benchmark target and baseline

The required benchmark for this candidate is the **game title screen after the Sega boot logo**, not the logo itself. Use the stable title/attract screen and keep the same PSP clock, presentation settings, and game state between runs.

User-supplied V16/title-screen baseline:

| Measurement | Baseline |
|---|---:|
| Emulated frames per second | 13.4 (target 60) |
| Wall time per emulated frame | 74.37 ms |
| Pre-wait work | 72.6 ms/frame (max 79.0 ms) |
| Other board/game CPU | 10.34 ms/frame |
| Sprite clear | 0.17 ms/frame |
| Sprite draw | 13.82 ms/frame |
| Layer rasterization | 18.38 ms/frame |
| Software mixer | 29.00 ms/frame |
| Video overhead | 0.34 ms/frame |
| Game code (`run_frame`) | 0.34 ms/frame |
| Sound-board `time_passes` | 9.71 ms/frame (subset of other board/game CPU) |
| FM catch-up | 7.94 ms/frame (subset of sound-board CPU) |
| PCM catch-up | 0.33 ms/frame (subset of sound-board CPU) |
| `SDL_UpdateTexture` + `SDL_RenderPresent` | 0.55 ms/frame |
| PSP CPU / bus | 333 MHz / 166 MHz |

Mixer is the single largest measured phase at 29.00 ms/frame. The next largest phases are layer rasterization (18.38 ms) and sprite drawing (13.82 ms). The emulator/game CPU is not the first subsystem to target. Removing the entire 29 ms mixer cost without replacing it with any GE cost would still leave about 43.6 ms/frame of pre-wait work; this change is not expected or claimed to reach 60 FPS by itself.

## Changes

### 1. GE composition accepts a safe subset of layer blending

The V15/V16 GE compositor rejected every frame with any nonzero layer blend mask. That blanket rejection sent all such frames through the 29 ms software mixer even when their masks described a case the GE can reproduce.

V17 now permits GE source-alpha blending only when the mask for each blended layer admits **every lower surface in that frame**. It also conservatively rejects cases where:

- Any participating lower surface has a colour offset (the software mixer applies offsets before blending and clips after the weighted sum).
- A lower non-sprite layer itself has a blend mask (the software mixer blends only the top visible surface with the next visible one).
- A lower sprite group is not admitted by both the layer blend mask and the per-sprite-group blend mask.

Those cases continue to use the reference software mixer. Layer texture alpha is set to `(7 - blend_factor) / 8`. The SDL PSP renderer maps `SDL_BLENDMODE_BLEND` to `sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, ...)`, so the port submits textured copies and blend state through SDL while the backend executes them as GU operations. The project does not take over the GU display-list or raw buffer-swap lifecycle. This uses the GE for the eligible blend operation without pretending that selective masks, offsets, or shadow pens are all implemented.

### 2. Fix the direct-layer pitch assumption

The direct-layer path previously required an exact 416-pixel pitch. SDL's PSP renderer rounds texture storage width up to a power of two; a logical 416-pixel texture has a 512-pixel backing width and a returned pitch of 512 16-bit pixels. The V17 path accepts a pitch of at least 416 and passes that stride through to the layer rasterizers.

### 3. Pair the layers into legal-size atlases

The PSP GE's texture width and height are power-of-two sizes up to 512. A single eight-layer vertical texture would exceed that limit, so V17 uses four `416 x 448` logical ABGR1555 textures (backed by `512 x 512` GE textures; SDL pads 448 rows to 512). Each texture holds two `416 x 224` layers, one in each half. Layer `i` writes to atlas `i >> 1`, at row offset `(i & 1) * 224`; the GE reads that half as a source rectangle.

This is important because the PSP SDL backend's `UnlockTexture` calls `PSP_UpdateTexture`, which performs a full `sceKernelDcacheWritebackAll()`. Direct rasterization therefore uses at most four layer-atlas unlocks instead of up to eight independent layer unlocks. The indexed fallback upload path likewise batches the two surfaces in each pair and only locks pair textures represented in the frame.

Only layers in the current draw mask are exposed as direct raster targets. This avoids locking unused layer slots.

### 4. Pair sprite-priority groups and reduce preparation to one source pass

The V16 GE sprite preparation path made two full scans of the sprite framebuffer: a count/bounds pass, followed by a second pass that converted and scattered each pixel into its priority texture. It also locked and unlocked one streaming texture per group used in the current or previous frame. On the PSP SDL backend, each unlock incurs a full data-cache writeback.

V17 pairs groups 0/1, 2/3, and so on into up to eight `416 x 448` logical textures, each backed by a legal `512 x 512` GE texture. Pair textures are allocated lazily only when a current or previous-frame sprite pixel needs them. Preparation clears the previous frame's sparse occupied texels and performs one source scan that detects unsupported shadow pens, resolves the sprite group, updates its bounds, converts the palette index, and writes the texel. The previous occupied-position list packs the 4-bit priority group and 17-bit framebuffer coordinate into one 32-bit entry, so old texels are cleared without another source-framebuffer classification pass.

This removes one full-frame classification scan and halves the worst-case sprite texture locks/cache writebacks from 16 to 8. The CPU still decodes sprite pixels and expands their palette entries; this change removes redundant staging work, while the GE performs the ordered texture composition. Exact sprite-shadow cases remain on the software fallback.

### 5. Software fallback stays available

The GE callback may still reject a frame for invalid metadata, an unsupported blend mask, sprite shadow semantics, atlas upload failure, or SDL/GE render failure. In those cases the reference mixer remains authoritative. The software mixer handles already palette-expanded (precoloured) layer pixels, so a GE rejection after direct layer rasterization does not reinterpret RGB555 texels as palette indices.

## Diagnostics

The PSP five-second log now includes:

- GE-composed frame count, direct-layer frame count, and software fallback count.
- Frames and layer submissions that actually used GE source-alpha blending (separate from ordinary opaque GE composition).
- Fallback reason totals (`invalid`, `blend semantics`, `sprite prep/shadow`, `layer upload`, `GE render`).
- Direct-layer frames and pair-atlas lock count, indexed-upload calls and pair-atlas lock count, direct layer-lock failures, sprite pair-atlas lock count, and total staged sprite texels.

For a successful title-screen run, compare the GE composed count with the number of emulated frames in the same window. A typical fully accelerated window should show the direct-layer count close to the composed count and no unexpected software fallbacks. If `blend semantics` dominates, inspect colour offsets and layer masks; if `sprite prep/shadow` dominates, shadow pixels are still forcing the software path; if direct lock failures appear, inspect texture allocation and pitch diagnostics.

Recommended measurement procedure:

1. Boot and let the Sega logo finish.
2. Wait for the title screen/attract display to settle; do not use the boot logo as the benchmark.
3. Capture at least three consecutive five-second diagnostic windows without changing inputs or settings.
4. Compare median FPS and median `pre-wait work`, `layers`, and `mixer` times with the baseline above. Also record GE composition/fallback counters.
5. Verify title-screen colours, transparency, layer priority, and any fade/blend transitions. GE blend arithmetic uses fixed-point hardware blending into the BGR565 target and may differ by one destination-channel least-significant bit in boundary cases; any visible mismatch should be reported and the affected blend case can remain on the software path.

## Validation status

- `s32runtime` host build: passed.
- `sonic_game_console` host static-library build: passed.
- `runtime/src/video.c` PSP-conditional syntax check with host GCC: passed.
- PSPDEV/Allegrex build: not available in this environment.
- PSP hardware performance and image correctness: not measured here; these are the user's target-device verification steps.

This is a performance candidate, not a claim of measured speedup or 60 FPS.
