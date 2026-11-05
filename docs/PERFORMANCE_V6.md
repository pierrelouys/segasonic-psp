# V6 — full-rate PSP performance candidate

## Scheduler

The PSP frontend fixes the picture policy to period 1 using `s32_video_plan(true, true)`. The adaptive period
planner and `frame_skip` configuration are removed from the PSP path. Each emulated frame is therefore eligible
for a full sprite preparation and picture render; no renderer-side frame skipping is used to conceal missed time.

## Retained renderer

The V4 transparent-sprite mixer fast path is unchanged from V5. Pixels containing the exact transparent sprite
sentinel use the prefiltered non-sprite layer order. Other sprite values, including `0x7fff` shadow pixels,
continue through the original shadow-aware path.

## Sound-board work

The previous `unclassified CPU remainder` included `s32_board.time_passes`, which runs the decompiled sound
program in `runtime/src/sound_cpu.c`. V6 adds these measurements:

- total sound-board `on_time_passes` callback time;
- nested YM3438 FM sample catch-up time;
- nested RF5C68 PCM sample catch-up time;
- Z80 main-loop calls and basic-block calls per emulated frame.

The latter two sample-generation measurements are subsets of `on_time_passes`, which itself is a subset of the
board/game CPU total. They must not be summed as independent costs.

The sound sample buffers reserve capacity for an entire catch-up batch and write interleaved output directly,
removing the per-sample append helper and repeated capacity checks. The sound timer path caches the earliest
active YM3438 deadline; in the common case with no due timer, it uses a single deadline comparison instead of
repeatedly selecting the earliest of four timer deadlines. Timing and sample generation order are unchanged.

## Diagnostics

The five-second report retains:

- emulated FPS and wall time/frame;
- SDL presents / GE swap requests, period, LCD VBlank and framebuffer address changes;
- sprite clear/draw/page loads and decompression;
- tile layers, mixer and residual video overhead;
- game mode, object, sprite-list, queued text, interrupt and input timing;
- texture upload, SDL present and wait timing;
- audio generation, resampling/queue, and frame wait;
- CPU clock and sound-board timing/counters.

## Verification and limitations

Verified in this environment:

- native Release `s32runtime` and `sonic_game_console` builds;
- host-compiler `__PSP__`-conditional `s32runtime` and `sonic_game_console` builds;
- eight synthetic FM/PCM reference seeds (10,000 actions each): generated samples identical.

Not verified here: a complete PSP EBOOT build or PSP hardware frame rate. This environment does not contain the
PSP devkit compiler or SDL2-for-PSP headers/libraries. Do not treat native timings as PSP performance evidence.
