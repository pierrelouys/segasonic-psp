# V14 PSP GU compositor (native-resolution V8 baseline)

## What this changes

V14 starts from the native-resolution V8 source tree. It does not use the V9/V10 reduced sampling changes. The emulated video output remains 320x224 (or 416x224 wide), and the game frame policy is unchanged.

On PSP, `runtime/src/video.c::mix()` now exposes the already-rasterized palette-indexed layers and sprite priority groups to an optional port compositor. `ports/sdl2/main.c::psp_gu_compose()` converts eligible layer surfaces to ABGR1555 streaming textures and composites them bottom-to-top into a BGR565 SDL render-target texture. The PSP SDL renderer implements its render-target and `SDL_RenderCopy` operations with the existing GU context, GU draw arrays, and EDRAM-backed render targets. The application deliberately does not call `sceGuInit()` independently, because SDL owns that GU context.

Frames requiring hardware blend modes, shadow pixels, or shadow-pen handling return to the reference software mixer. This preserves correctness rather than approximating unsupported cases.

## Touched files

- `runtime/include/s32/video.h`: PSP-only frame/surface descriptors and compositor callback.
- `runtime/src/video.c`: constructs ordered layer/sprite descriptors and offers them to the PSP callback before the software mixer.
- `ports/sdl2/main.c`: PSP SDL/GU texture upload and render-target compositor, plus target presentation.

## Verification performed here

- Native host build: `s32runtime`, `sonic_game_console`, `sonic_game_headless` built successfully.
- PSP-conditional `runtime/src/video.c` syntax check passed (two pre-existing warnings remain).
- Extracted PSP GU compositor path tested with a mock SDL/GE interface under ASan/UBSan: 360 randomized pixel comparisons passed across 320- and 416-pixel widths, sprite group configurations 0/1/3/7/15, flips, clipping and palette offsets.

The mock compositor test verifies the source compositing math, not GE timing or PSP hardware behavior.

## Known limitations

- This first GU path handles binary transparency and ordinary priority composition only. Blend modes and shadow effects deliberately fall back to the software mixer.
- Each active source surface is converted/uploaded to a streaming texture each frame. The PSP SDL backend's streaming textures reside in main memory; this transfer and texture-fetch cost must be measured on hardware.
- No PSPDEV/`psp-gcc` toolchain is installed in the build environment, so this package does not contain an EBOOT.PBP. The `ports/sdl2/main.c` PSP integration has not been compiled against the actual installed PSPSDK/SDL2 PSP headers here.
- Actual gameplay FPS on a PSP has not been measured. Therefore this source candidate is not certified to meet 60 gameplay updates per second yet.

## PSP build

Use the PSPDEV toolchain and SDL2 PSP library already required by the project's PSP port. Configure and build using the repository's PSP CMake port/toolchain setup; the exact toolchain file path depends on the PSPDEV installation. Verify the resulting EBOOT.PBP on hardware with original assets and confirm the game completes at least 60 original `run_frame()` updates per wall-clock second, without downscaling or frame skipping.
