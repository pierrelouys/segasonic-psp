# PSP full-rate performance build (V4 mixer + Z80/sound path)

This build retains the V4 transparent-sprite mixer fast path and all earlier frame-accounting diagnostics. It
**always submits a new picture every emulated game frame (fixed period 1)**. The old automatic period-2/3/4
scheduler, `frame_skip` setting, and SELECT+R cadence control have been removed. SELECT+L still toggles WIDE.
This intentionally exposes actual renderer throughput instead of hiding it behind a reduced picture cadence.

## What the five-second report measures

- emulated game frames/s and wall-clock milliseconds per emulated frame;
- `SDL_RenderPresent` calls/s, reported period (always 1), and average time/call;
- PSP LCD VBlank pulses/s and display framebuffer address changes/s;
- per-emulated-frame sprite clear/draw, tile layers, pixel mixer and residual video overhead;
- game-frame handler, mode dispatcher, object loop, sprite list, queued text, interrupts, input polling, and remaining CPU time;
- texture upload, SDL presentation, total present cost;
- audio chip flush, software mix, native PSP output-submission time, frame wait;
- sprite pager loads, evictions, and read+LZ4 time;
- CPU clock (333 MHz / bus 166 MHz) and PSP's zero worker threads.

## Newly measured missing CPU work

The earlier `unclassified CPU remainder` included the sound-board time-advance callback. `runtime/src/machine.c:s32_wait()`
advances board time by calling `s32_board.time_passes`; PSP sets that callback to `runtime/src/sound_cpu.c:on_time_passes()`.
That callback runs the decompiled Z80 sound program and lets YM3438/RF5C68 samples catch up. Its work was not included
in the previous `chip generation` number (that number only timed the end-of-frame sample flush), so it was incorrectly
left inside the unclassified CPU remainder.

The new `sound-board CPU` line is a **subset** of `other board/game CPU`, not an additional cost. It reports:

- complete `on_time_passes` time;
- FM sample catch-up time;
- PCM sample catch-up time;
- Z80 sound-main-loop calls per emulated frame;
- Z80 basic blocks per emulated frame.

FM and PCM catch-up are also subsets of `time_passes`; do not add them again. The updated `unclassified CPU remainder`
subtracts the newly measured `time_passes` total, making the remaining work visible.

## Changes in the sound path

The sound sample buffers now reserve capacity once for a complete catch-up batch and write stereo samples linearly,
rather than checking capacity and calling an append helper for each sample. The YM3438 timer path caches the earliest
active deadline, making the common no-timer-due Z80-block check one comparison instead of repeatedly selecting the
minimum across four timer deadlines. These changes do not skip sound CPU blocks, lower audio rates, or change sample
ordering/timing.

## Interpreting the output

`emulated game frames/s` and `SDL_RenderPresent calls/s` now describe different things without a hidden cadence policy.
If the game produces 60 emulated frames/s but fewer than 60 presents/s, the PSP is still missing its per-frame visual
budget. With period 1 forced, a low emulated rate is a real whole-frame throughput regression—not a scheduler choice.

`SDL_RenderPresent` calls are GE swap requests when the accelerated PSP SDL renderer is selected. The startup line
reports renderer name, acceleration and VSync; VBlank and framebuffer-address counts remain independent checks.

The PSP has one CPU core, so `video: 0 threads beside the game's` is expected. This build does not create extra
threads. It also does not reduce resolution or deliberately omit game frames or pictures.

## Build/test status

The project is configured for Release (`-O3`). Native and host PSP-conditional runtime/game builds can be used for
regression checks. The native audio backend's host regression test is `tests/test_psp_audio.sh`. A true EBOOT.PBP
build and actual PSP timing require the PSP SDK, SDL2-for-PSP frontend libraries, and native sceAudio; host
measurements are not substitutes for the device result.


## V7 render-path counters

V7 adds `decoded tilemap-page cache` hit/miss counts and (as of V22) lazy 16x16 cell-decode counts. V22 retains up to eight packed pages (~536 KiB including per-cell state), requires at least four slots for the concurrent four-page working set, and safely falls back to the reference decoder if allocation fails. A map-word write invalidates only its own cell; writes to global tilemap-register words at 0xFF80-0xFFFF within page 127 invalidate every cell; the NBG3 scroll-X register at 0xFF95 invalidates only NBG3; ordinary data writes elsewhere in page 127 invalidate only their own cell. The cell-decode counter replaces the old whole-page rebuild counter. The report also includes
`opaque sprite-free mixer rows` as a count and percentage. A low cache hit rate or high cell-decode count means the workload is not reusing decoded cells. A low opaque-row percentage means the
scene is frequently using sprites, blending, offsets, or transparent top layers, and therefore
will not benefit much from the whole-row compositor bypass. These counters supplement rather than
replace the existing layer/mixer wall-time measurements.
