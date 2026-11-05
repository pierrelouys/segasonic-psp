# V8: skip layers the mixer cannot display

V8 adds an early gate in `runtime/src/video.c::draw_layers()`. Before rasterizing each of the four tilemap
layers, text layer, or bitmap layer, it reads that layer's mixer control register (`0x20 + 2 * layer`) and
checks the low priority nibble. A zero nibble means the compositor will not include the layer in its sorted
mix list, so building its full-screen pixel buffer is wasted work. V8 skips that draw and its associated
post-draw tile observer call. The mixer remains the authority for final composition; no priority or pixel
math is changed.

On PSP builds, six per-layer counters are included in the existing five-second diagnostic report:
`skipped zero-priority layer draws/frame` for NBG0–NBG3, text and bitmap. This makes it possible to see
whether a real game scene benefits instead of assuming the synthetic benchmark represents gameplay.

## Host benchmark

A deterministic 800-frame host microbenchmark was run seven times per build, pinned to one CPU core. The
comparison is V7 memory-fix baseline versus V8 priority-gate. Both produced the same frame hash:
`e1cbda58f1bf7825`.

| Workload | V7 median layer phase | V8 median layer phase | V7 median layer + mix | V8 median layer + mix |
|---|---:|---:|---:|---:|
| Two active layers, four zero-priority layers | 0.959 ms | 0.303 ms | 1.316 ms | 0.654 ms |
| All layers have nonzero priority | 0.956 ms | 0.946 ms | 1.368 ms | 1.346 ms |

In the first synthetic workload, the layer phase fell by about 68% and combined layer+mixer time fell by
about 50%. With every layer active, the change was effectively neutral (~1.6% in this run). These are host
microbenchmark timings, not PSP frame times, and the first workload deliberately contains four layers the
mixer cannot display. Real benefit depends on the game's per-scene mixer register values; the PSP counters
above are there to measure that.

## Build checks and limitations

- The V8 `s32runtime` library compiled in a native host Release build before the longer console-headless build
  reached its time limit. The console-headless target did not finish in that run.
- PSP-conditional runtime and console-game objects were also compiled with host GCC using `-D__PSP__
  -O3 -flto`; the resulting static archives were produced. This is a conditional-compilation check, not a
  PSP Allegrex cross-build. No PSP toolchain was installed in that environment, so no `EBOOT.PBP` was made.
- No PSP hardware run was available. Full-rate 60 Hz on the handheld is therefore **not established**.
- The other V8 experiments (16-pixel block masks, per-pixel layer lookup, and decoded tile-row cache) were
  rejected because their measured total cost was neutral or worse. They are not part of this source tree.
- LTO remains a build candidate only; the host-side results were not stable enough to justify enabling it as
  a default PSP flag without a real Allegrex build and device measurement.
