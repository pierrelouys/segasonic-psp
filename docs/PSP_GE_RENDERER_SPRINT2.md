# PSP GE renderer — Sprint 2 (corrective update)

## Scope of the correction

The first Sprint 2 hardware run exposed three regressions: the on-screen FPS counter disappeared, the game image was copied 1:1 instead of using the old fit-height scaling, and the fixed period-2 presentation policy halved an already-overloaded simulation rate.

This update corrects those behaviors without changing SDL or claiming that CPU tilemap/sprite rasterization has been removed.

## Native GU fit-to-height presentation and FPS HUD

- Added `ports/psp/presentation.c` and `ports/psp/presentation.h`.
- The old SDL presentation path used `scale = min(output_width / picture_width, output_height / 224)` and centered the resulting rectangle. The native path uses the same fit-inside calculation for the 480x272 LCD.
- A 320x224 game picture is scaled by the GE to 388x272 and centered at x=46, y=0. Wide mode crops the 416-pixel source to the configured 398-pixel picture width before fitting.
- The CPU copies visible source rows into a 512x256 RGB565 texture. It does not resample pixels or build a 480x272 output canvas. A single `GU_SPRITES` textured quad performs the scale in the GE.
- The top-right `FPS xxx` overlay is drawn into the small source texture before the GE scales it. It no longer depends on SDL textures.
- The source texture and quad vertices are written back from CPU cache before GE access. The runtime PSP object does not include the host-only full-frame CPU scaler; that routine remains available only to host differential tests.

## Triple-buffered presentation

- The port owns three EDRAM PSM_5650 framebuffers (512x272 stride, 480x272 visible area), reserving 835,584 bytes (816 KiB) of the PSP 2 MiB eDRAM. This is an intentional latency/safety tradeoff; the future texture cache must remain in main RAM or account for the reduced EDRAM budget.
- Each display list explicitly selects its draw target with `sceGuDrawBufferList`; this is necessary because that function does not update GU swap bookkeeping.
- Completed frames are scheduled with `sceDisplaySetFrameBuf(..., PSP_DISPLAY_SETBUF_NEXTVSYNC)`. The renderer tracks the active front, pending display buffer and next draw target so the scanout buffer is not reused while it is still visible.
- If a VBlank occurs during the framebuffer-address update, the code waits for a definitely-after-request VBlank before reusing an ambiguous buffer. This is a rare race fallback, not a per-frame wait.
- `sceGuSwapBuffers()` is not used. SDL remains unmodified and does not own PSP video.
- `wait_for_frame()` still paces simulation frames that finish before a refresh. Slow frames do not receive an additional unconditional refresh wait; triple buffering allows the CPU/GE to continue using a distinct draw target.

## Adaptive 30 Hz presentation policy

The uploaded hardware log showed approximately 28.8 emulated game frames/s, but only 14.4 native presentations/s. The fixed 30 Hz policy skipped every other emulated frame even though the emulator itself was nowhere near 60 frames/s.

The scheduler now treats 30 Hz as a presentation target, not an unconditional skip instruction:

- It starts by presenting every produced emulated frame.
- It collects a rolling 30-frame CPU-work window.
- It only skips alternate pictures after the worst sample in its rolling 30-frame window is below 90% of the 60 Hz budget (headroom is demonstrated).
- If a later rolling window reaches or exceeds the 60 Hz budget, it returns to presenting every produced frame.
- A 60 Hz presentation configuration always presents every produced frame.

This avoids halving an already-reduced output rate. It does not manufacture missing simulation frames: when CPU work takes longer than 33.33 ms, actual output can still fall below 30 FPS. That remaining problem must be solved by the native tile/sprite renderer and any further measured CPU optimization.

The log now reports target presentation rate and effective period, including whether every produced frame is being shown because 60 Hz simulation is not yet sustained. The native presentation timing includes fit scaling and HUD work.

## Tests

Run:

```sh
bash tests/test_psp_sprint2.sh
bash tests/test_psp_renderer_queue.sh
bash tests/test_psp_audio.sh
```

Coverage includes:
- Adaptive pacing: slow work stays at every-produced-frame presentation; sustained headroom enables period 2; losing headroom returns to every-frame presentation.
- Fit-scaling geometry for 320x224 and wide 398x224 crop cases.
- Letterbox/pillarbox black areas and nearest-neighbour source mapping.
- Native FPS HUD placement and glyph output.
- Mocked GE textured-quad UVs and fit-inside destination geometry.
- Triple-buffer scheduling, draw-buffer selection, asynchronous NEXTVSYNC requests, the VBlank race fallback, and assertions that the GE never selects the active scanout buffer.
- GU primitive, vertex-format, texture-mode, wrap, state and blend constants copied from the PSPSDK 2026-11-03 header documentation; the mock catches incorrect GU enum/bitmask values.
- Existing GU lifecycle and SDL ownership checks.

## Remaining limitations

- The game scene is still rasterized by the original CPU tilemap and sprite code. The textured quad currently scales only the completed reference frame.
- Native tilemap and sprite geometry have not been implemented yet.
- PSP compilation and hardware validation remain necessary; no PSP compiler or emulator is available in this environment.
- The host tests validate the scaling math, HUD pixels, pacing policy and mocked API arguments, not actual LCD output or PSP frame timing.

## Hardware retest request

Rebuild the existing Sprint 2 tree and capture a new log. Confirm:

1. FPS counter is visible in the top-right.
2. A 320x224 image fills the LCD height with aspect ratio preserved (approximately 388x272, x=46, y=0).
3. With a 30 Hz target and current performance, effective period reports 1 (every produced frame), and presentation rate is close to emulated frame rate rather than half of it.
4. If the simulation later sustains 60 Hz with headroom, effective period changes to 2 and output approaches 30 Hz.
5. No corruption, clipping or black-screen regressions.


## Sprint 2.1 — presentation regression correction

The initial native framebuffer-transfer path performed CPU nearest-neighbour
resampling into a 480x272 RGB565 canvas and then uploaded that canvas with
`sceGuCopyImage`. This measurable regression has been removed: visible source
rows are copied to an aligned 512x256 PSM_5650 texture and the GE scales one
textured quad directly into the fit-inside LCD rectangle. The FPS HUD is retained
in the source texture. The original CPU scaler remains a host-test reference.

The first native path also used two framebuffers and could incur a refresh wait
while reusing the previous display buffer. The corrected path allocates three
EDRAM framebuffers, selects the draw target explicitly with
`sceGuDrawBufferList`, and schedules scanout with `sceDisplaySetFrameBuf`.
It tracks front/pending/draw roles and handles a VBlank racing the address update
by waiting once for a confirmed safe handoff. This avoids a normal full-refresh
wait after every completed frame while keeping the scanned-out buffer separate.

The adaptive 30 Hz presentation policy now requires the worst sample in its
rolling 30-frame work window to remain below 90% of the 60 Hz budget before it
skips alternate pictures. A single over-budget sample returns to presenting
every produced frame. This avoids selecting a 30 Hz output cadence based only
on a deceptively low average.

Host validation covers fit rectangles, cropped UVs, native texture dimensions,
source-to-texture row copies, textured-quad submission, FPS overlay retention,
three-buffer scheduling, draw-target selection, VBlank race handling, adaptive
pacing, renderer queue and native audio regressions. PSP hardware validation is
still required to confirm actual EDRAM scanout timing, texture sampling, display
geometry, and frame-time improvement.
