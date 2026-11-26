# FM on the Media Engine

The two YM3438's samples are made on the PSP's Media Engine (ME) while the CPU goes on with the game. Custom
firmware only. Nothing was compiled for this change.

## Why it can be split

The chip keeps no time of its own. Its timers, its busy flag and its status depend only on the register writes and
on the host saying when a timer ran out, never on the samples (`total_clocks`, which timer B's first period reads, is
the number of samples made, so the CPU keeps it equal to its count). So the chip is in two halves:

* **CPU (`sound_chips.c`)**: each `s32_fm` is only a register file with timers. It is never clocked. Reads, the
  busy flag, timers and the IRQ are as before.
* **ME (`fm_me.c`)**: a second copy of each chip, seeded from the first at start, clocks and renders.

## Protocol

Every write to a chip (all four offsets) and every timer that runs out is posted to the chip's event ring as
`{samples the chip must have made first, kind/mode/offset/data}`. The ME makes those samples in the same groups
the CPU did (`fm_generate_to`: fours at mode 2, then pairs, then singles), then applies the event to its copy. The
end of a frame posts an advance event. The ME writes samples to a 4096-sample ring per chip, writes the lines back,
then publishes `produced`. Same code (`ym3438.c`), same order of operations, so the samples are the same ones.

## One frame of latency

Events of a frame arrive when the board's time moves on, mostly late in the frame, so waiting for the ME at the end
of the frame would hide almost nothing. Instead each frame hands over the **previous** frame's samples: FM from the
ring, PCM from a one-frame hold (`hold_frame`), so the three chips stay together. Sound is one frame (about 16.7 ms)
later than before; the first frame is silent. The ring holds about four frames.

## No fallback

The ME is the only way the PSP build makes the FM. A start that fails (no custom firmware, `kcall.prx` not
writable, an ME image the library does not know, no answer within 1.5 s), an ME that stops taking events or making
samples for 250 ms, or a second start, stops the game: `FATAL: FM on the Media Engine: ...` goes to stderr with the ME's
stage and each ring's counters, then `abort()`. Nothing is retried and nothing falls back to the CPU.

## Build

The PSP build always builds `third_party/me-core-mapper` (MIT, the custom core with the `O_TRUNC` fix for
`kcall.prx`) in the build tree with cmake, xxd and the pspdev tools, and defines `S32_FM_ME`. Missing tools are a
configure error. `fm_me.c` and `ym3438.c` get `-G0 -fno-tree-loop-distribute-patterns` because the
ME runs them.

## Assumptions to check on a device

* The ME executes the instructions gcc emits for `ym3438.c` (integer only).
* Cache protocol: the ME's chips are on their own lines; sample rings are written back by the ME and invalidated by
  the CPU; control words and events go through the uncached alias.
* Sleep/wake: the library's default handlers do nothing; an ME that does not come back stops the game with the message above.
* While the ME runs, `kcall.prx` is written beside `EBOOT.PBP`.

Frame hashes (`sound_chips_frame_hash`) are not computed on this path; they are for the host reference tests.
