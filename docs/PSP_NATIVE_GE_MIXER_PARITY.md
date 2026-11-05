# PSP native GE mixer parity restoration

This change restores the accelerated composition path that existed in the original
SDL-based PSP build, but submits its ordered textured surfaces directly through the
port-owned `sceGu` context. SDL remains unmodified and its video subsystem is not
initialized on PSP.

## Regression being corrected

The original PSP frontend registered `psp_gu_compose()` and the layer-target lock /
unlock callbacks with `s32_video_set_gu_compositor()` and
`s32_video_set_gu_layer_targets()`. In `runtime/src/video.c`, `mix()` calls that
compositor and returns immediately on success. If the callback is absent or fails,
`mix_rows()` runs the full software mixer.

The Sprint 2 transition removed the registration while leaving the software fallback
intact. The supplied regression profile showed the result at startup:

- Original: 44.9 emulated FPS; mixer 6.02 ms/frame; 218 GE-composed frames.
- Regressed native-display build: 33.2 emulated FPS; mixer 16.18 ms/frame; zero GE-composed frames.

The additional 10.16 ms in the mixer was the software `mix_rows()` path. The native
GU display transfer was not responsible for that particular regression.

## Current path

1. `on_frame_shown()` registers `psp_gu_compose()` plus the native layer-target
   callbacks before `s32_video_draw_frame()` runs.
2. The runtime rasterizes changed tilemap layers into persistent native CPU buffers,
   retaining the existing layer-raster cache behavior.
3. `psp_gu_prepare_sprite_groups()` retains the original sparse sprite-atlas and
   shadow-atlas preparation logic.
4. `psp_gu_upload_layers()` converts only dirty indexed rows into persistent native
   ABGR1555 textures using the existing palette LUT caches.
5. The ordered surface list is submitted through the fixed command queue to
   `s32_psp_video_draw_abgr1555()`, which binds native RAM textures and emits GU
   `GU_SPRITES` quads into a persistent 512x256 PSM5650 EDRAM composition target.
6. The completed composition target is sampled once by the GE into the active
   display framebuffer at the original fit-to-height geometry. The FPS HUD is drawn
   in output coordinates.
7. When the composition key and source sprite rows are unchanged, the retained
   EDRAM composition is presented again without rebuilding the surface list.
8. Only when native composition rejects a mode or fails does `mix_rows()` provide
   the reference fallback. Its output is presented through the native GU presenter;
   no SDL video calls are used on PSP.

## Important implementation details

- `sceGuInit`, display-list submission, EDRAM framebuffers, presentation and VBlank
  synchronization remain exclusively owned by `ports/psp/video.c`.
- SDL is initialized for timer, events and game-controller services only.
- Layer and sprite textures remain in aligned system RAM; the composition target and
  three display buffers are in EDRAM.
- The native composition target is persistent, enabling safe cached-target reuse.
- Texture state is retained for consecutive commands using the same atlas; the GU
  texture cache is flushed on a texture bind after CPU writes have completed.
- Queue order is preserved. No priority reordering is performed for batching.
- The PSP fallback for ARGB pause/controls frames converts to RGB565 and uses the
  same GU textured presenter. It does not access an SDL renderer.

## Build

Use the user's installed PSPDEV toolchain and the existing project build procedure.
The expected default remains 30 Hz presentation with 60 Hz emulation; the scheduler
only skips alternate pictures when measured work demonstrates sufficient 60 Hz
headroom.

## Hardware acceptance

This source-only environment has no PSP compiler or emulator, so this change has not
been hardware-compiled or timed here. The first PSP startup profile should establish:

- `GE mixer: composed ...` is nonzero.
- `PSP layer raster cache` no longer reports every frame as `unsupported` while the
  native layer-target callbacks are active.
- The native command queue has nonzero submissions and no repeated begin/submit/end
  failures.
- Startup emulated FPS is at least comparable to the original 44.9 FPS sample, with
  mixer cost comparable to or below the original 6.02 ms/frame.
- The same demanding scenes are no slower than their original SDL-based profiles.

These are hardware acceptance criteria, not claims of results already measured.
