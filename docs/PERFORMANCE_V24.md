# PSP performance update V24 (from V23.1)

V24 targets the three sizeable costs in the latest PSP trace: sprite rasterization (11.50 ms/frame), FM catch-up (8.19 ms/frame), and the still-opaque GE mixer phase (11.15 ms/frame). It does not change audio-rate settings or remove previous V20–V23 caches.

## 1:1 sprite rows

`draw_sprite_row()` now has separate fully-in-clip, exact-1:1, non-shadow kernels for both direct and indirect palettes. The direct path unrolls eight 4bpp or four 8bpp pens. The indirect path expands the 16-entry 4bpp or 256-pen 8bpp CLUT and its transparency predicate once at row entry, then uses the same unrolled write pattern. Clipped rows, shadows, outside-row clips and scaled rows retain the prior reference path. The end-code and first/last-pen rules are preserved.

The production-C differential test exercises 50,000 scaled/clipped randomized rows and 20,000 exact-scale direct/indirect rows. In this host run, 5,000 x 512-pixel direct 4bpp rows measured 1.45 ms specialized vs 6.04 ms reference (4.17x); indirect rows measured 1.75 ms vs 8.08 ms (4.62x). These are isolated host microbenchmarks, not PSP frame-rate measurements.

Two PSP counters now report how many direct and indirect rows actually enter the specialized paths. This distinguishes the optimized cases from exact-scale rows that still fall back because of clipping or shadow behavior.

## YM3438 hot path

The FM core caches register-derived data at channel/operator refresh: SSG-EG mode, AM enable, PM depth, algorithm, feedback shift, AM shift and pan. The sample renderer now consumes the cached pan bits rather than performing another register-array lookup for every active channel on every sample.

The single-sample and pair generators also skip phase advancement for an operator only when all of these are true:

- the operator is in RELEASE;
- its envelope attenuation is strictly greater than the core's `QUIET` threshold, so output is exactly zero;
- SSG-EG is disabled.

The envelope clock still runs. Phase is irrelevant while inaudible, and a later non-SSG key-on resets it. SSG-EG is deliberately excluded because its phase/restart behavior is stateful.

The existing YM3438/ymfm randomized checker (`chipcheck --synthetic 12`) remains sample-identical. A second pair-mode guard locks the V23.1 checksum for six channels with only OP4 keyed on and the other three operators silent (six million generated pairs), then runs two million pseudo-random pair steps with operator-register, SSG-EG and key-mask writes; both checksums match V23.1 exactly. In a host benchmark of this workload, pair time fell from roughly 1.9 s to 1.35 s (about 1.4x); a fully keyed-on workload showed a smaller gain. This workload dependence is expected: the phase shortcut only helps released silent operators.

A separate 6-million-single-sample host benchmark of cached channel/operator parameters measured median 1,330 ms before vs 1,110 ms after (1.20x) with the same checksum. The PSP default `fm_half_rate` setting and all user sound settings are untouched.

## GE mixer stage diagnostics

The existing combined mixer profile hid where its 11.15 ms/frame was spent. PSP profiling now separates:

- sprite preparation / snapshot comparison and atlas staging;
- indexed layer recolor and texture upload;
- SDL/GE render-target and `RenderCopy` command submission.

It also reports the count of direct and indirect 1:1 sprite rows that actually used the new kernels. The added timing calls are made only around the existing PSP compose stages; rendering order and output are unchanged. This is instrumentation for the next device trace, not a claimed optimization of GE submission itself.

## Validation

- All 11 `tools/test_psp_*.py` regression scripts pass.
- `tools/test_ym3438_quiet_fastpath.py` passes its 196,608 phase/envelope boundary cases.
- `tools/test_ym3438_pair_fastpath.py` passes the six-million-pair V23.1 checksum guard.
- `chipcheck --synthetic 12` ends with `identical` against the bundled ymfm reference.
- Host Release targets `chipcheck`, `s32runtime`, and `sonic_game_console` build.
- PSP-conditional `video.c`, `ym3438.c`, and `sprite_pager.c` pass strict host GCC syntax checking with `-D__PSP__ -Wall -Wextra -Werror`.

V24 has not been measured on PSP hardware. Do not infer a 60 FPS result from the host microbenchmarks. The next device run should compare `sprite draw`, `FM catch-up`, and the three new GE compose timings against V23.1.
