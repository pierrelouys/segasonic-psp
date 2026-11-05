# V26 performance changes

V26 is deliberately narrow. The V25 hardware profile showed 7.14 ms/frame in YM3438 FM catch-up, after sprite and layer improvements. Experiments that did not provide a repeatable gain on representative workloads were rejected; V26 does not include the channel-local refresh experiment, sprite-classification LUT, or per-operator clock masks.

## Kept changes

### Remove redundant SSG state stores from the sample loop

For operators with SSG-EG disabled, `ssg_inverted` is not consulted by the non-SSG envelope path. V25 nevertheless stored zero to this field on every operator clock (including both sample clocks in pair mode). V26 clears it when the operator's SSG register is refreshed, i.e. when disabling SSG takes effect, and removes the repeated stores from the single- and pair-clock loops. SSG-enabled operators continue to use the existing SSG clock and inversion behavior. Key-off/release handling remains unchanged.

### Avoid rewriting an already-reset disabled LFO

When LFO is disabled, V25 wrote `lfo_counter = 0` and `lfo_am = 0x3f` on every sample. V26 writes each only when its value differs. This preserves the same observable LFO reset state while avoiding repeated stores.

## Host measurements

Built the same 10,000,000-sample workload against V25's `runtime/src/ym3438.c` and V26's implementation with `cc -std=c11 -O3`. Three interleaved runs:

| Mode | V25 ms | V26 ms | V25/V26 |
|---|---:|---:|---:|
| Single sample 1 | 1172.1 | 819.4 | 1.43x |
| Single sample 2 | 1206.7 | 789.2 | 1.53x |
| Single sample 3 | 1197.3 | 830.6 | 1.44x |
| Pair 1 | 1831.8 | 1207.7 | 1.52x |
| Pair 2 | 1861.1 | 1241.1 | 1.50x |
| Pair 3 | 1800.2 | 1231.7 | 1.46x |

Checksums were identical in every run:

- Single: `3249030732864706`
- Pair: `1648751675503318`

These are host microbenchmarks of the YM3438 implementation, not a PSP frame-time measurement. The 7.14 ms/frame FM portion of the last PSP profile is the part these changes are intended to reduce. Actual hardware gain must be confirmed with a new PSP profile.

## Validation

- `tools/test_ym3438_register_reference.py`: 12 randomized register-write seeds, exact V25 output in single and pair modes.
- `tools/test_ym3438_pair_fastpath.py`: 6 million sample pairs and 2 million randomized pair/state transitions.
- `tools/test_ym3438_quiet_fastpath.py`: exact silence-boundary coverage.
- `tools/test_ym3438_terminal_release.py`: release-tail checksum.
- All PSP renderer/layer/sprite regression tests and Z80 timer-gate test pass.
- PSP-conditional `ym3438.c`, `video.c`, `sprite_pager.c`, `sound_cpu.c`, and `sound_chips.c` pass GCC `-Wall -Wextra -Werror -fsyntax-only`.
- Clean Release builds of `chipcheck`, `s32runtime`, and `sonic_game_console` pass.

No change to FM sample rate, half-rate/interpolation mode, or audio configuration is made in V26.
