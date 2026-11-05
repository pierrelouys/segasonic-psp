# V25 PSP performance work

V25 is a V24-based optimization pass focused on sprite CPU work, layer upload conversion, and sound-board hot paths. It does not change the FM sample rate, PCM rate, resampling, or audio scheduling.

## Changes

### Sprite rasterization

- The exact 1:1 direct- and indirect-palette sprite kernels skip an entire packed word when all of its pens are transparent. This matters for sparse sprite rows, while dense rows retain the unrolled kernels from V24.
- The GE sprite staging scan walks forward/reverse source rows with a pointer increment rather than recomputing `sy * stride + sx` for every pixel.
- Forward snapshot rows are copied with one `memcpy`; flipped rows retain the reverse-copy reference path.

### Layer upload

- Non-backdrop indexed layer LUTs map index zero to transparent once when the LUT is built.
- The upload loop can consequently use a branch-free, four-pixel-unrolled LUT conversion rather than testing every source pixel for zero.
- Backdrop opacity and padded texture geometry are preserved.

### YM3438

- A non-SSG operator in RELEASE beyond the proven-silent `QUIET` threshold continues to clock its envelope but skips inaudible phase work.
- At the terminal non-SSG RELEASE attenuation (`0x3ff`), the operator is permanently silent until a key-on; its per-sample SSG/envelope/phase work is skipped.
- The release/quiet branches are combined so continuously active operators do not pay for two separate release tests.
- LFO enable and period are cached at register writes. The stopped-LFO counter/AM reset still occurs at the sample clock, not at write time, preserving disable-then-reenable-before-next-sample behavior.

### Z80 timer gate

The earliest YM timer deadline is now exposed to `z80_block()`. Ordinary basic blocks compare the current Z80 clock against that deadline and bypass `sound_chips_timers_due()` entirely unless the deadline has arrived. The timer handler remains responsible for processing expirations and recomputing the next deadline. PSP-only Z80 profiling counters are 32-bit internally and widen to the existing 64-bit reporting API when read/reset.

## Measurements

All figures below are isolated host microbenchmarks, not PSP frame-rate measurements. Checksums were identical for each before/after FM benchmark.

| Hot path | V24 baseline | V25 | Result |
|---|---:|---:|---:|
| Direct 1:1 sprite rows, 5,000 × 512 px | 9.33 ms | 1.61 ms | 5.81× |
| Indirect 1:1 sprite rows, 5,000 × 512 px | 8.98 ms | 2.14 ms | 4.20× |
| Sparse 4bpp rows (75% empty words), 5,000 × 512 px | 6.54 ms | 0.57 ms | 11.46× |
| FM with all six channels released after 250k active samples, 6m samples (3-run median) | 547.9 ms | 291.4 ms | 1.88× |
| Carrier-only FM release-tail workload, 6m samples (3-run median) | 851.8 ms | 573.0 ms | 1.49× |
| Z80 block timer gate, 5m blocks | 11.02 ms | 9.98 ms | 1.10× |

A separate six-million-sample test with all four operators on and held for the entire run showed no statistically meaningful improvement (the before/after timings varied within host-run noise). The FM acceleration is therefore concentrated in release tails, not sustained notes. The direct/indirect/sparse sprite figures come from `tools/test_psp_sprite_row_fast.py`. The Z80 timer figure is a five-run host microbenchmark of the extracted production `z80_block()` function with no timer expirations. The timer correctness guard is `tools/test_z80_timer_gate.py`.

The layer upload conversion was independently microbenchmarked by extracting the production `psp_gu_upload_layer_locked()` function and running 1,200 full 416×224 uploads per round, five rounds each. Median time fell from 77.525 ms to 46.194 ms (1.68×), with identical output checksum `210155090`.

## Correctness and build checks

- `chipcheck --synthetic 12`: all YM3438 and RF5C68 samples identical to the reference.
- `tools/test_ym3438_terminal_release.py`: six million single-sample FM clocks preserve the V24 checksum for the released-operator case.
- `tools/test_ym3438_pair_fastpath.py`: six million pair clocks and two million randomized pair/state transitions preserve the V23.1 checksum.
- `tools/test_ym3438_quiet_fastpath.py`: exact silence boundary verified.
- Sprite differential tests: 50,000 randomized rows plus 20,000 exact-scale cases; forward/reversed snapshot copy: 200,000 cases.
- Layer upload/cache, indexed LUT, raster-cache contract, palette invalidation, and sprite staging tests pass.
- `tools/test_z80_timer_gate.py`: 20,002 production Z80 blocks skip the timer handler except at deadline; boundary and clock semantics match.
- PSP-conditional `-Wall -Wextra -Werror -fsyntax-only` checks pass for `ym3438.c`, `sound_cpu.c`, `sound_chips.c`, `video.c`, and `sprite_pager.c`.
- Release host targets `chipcheck`, `s32runtime`, and `sonic_game_console` build successfully.

## Scope and limitations

The host benchmarks demonstrate improvements in individual hot paths only. The PSP end-to-end frame rate remains unmeasured in this environment. The next device profile should compare `sprite draw`, `GE compose` / `sprite prepare`, `layer upload`, `FM catch-up`, and `sound-board CPU` against V24. No 60 FPS claim is made.
