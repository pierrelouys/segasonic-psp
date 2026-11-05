# V27: ROM-backed RF5C68 sample pages (and why this is not an ATRAC conversion)

## Why the proposed ATRAC conversion is not a drop-in replacement

The PSP ATRAC interface is a compressed-audio **decoder**. `sceAtracDecodeData()` accepts an ATRAC stream handle and writes decoded PCM samples into a caller-provided output buffer. It does not expose a programmable FM synthesizer, an RF5C68-compatible sample RAM, eight independent arbitrary-pitch sample readers, or the System 32 sound board's register interface.

That distinction matters for this game:

- The music is not a set of prerecorded tracks. `tools/formats/sound_music.py` parses MIDI-like event streams; the sound program drives two YM3438 FM chips by writing instrument, pitch, key-on/key-off, pan, modulation and timer registers. Effects and music can change during play. Pre-rendering those register streams as ATRAC would remove the game's dynamic synthesis and event timing.
- The game has 175 PCM sample assets. `assets.json` identifies them as one-byte-per-sample 8-bit waveforms from the sound ROM region, nominally 16,276 Hz. The RF5C68 plays those through eight independently controlled channels with per-channel pitch step, loop address, pan and envelope. The sound driver streams the waveforms into its 64 KiB wave RAM in 256-byte pages.
- ATRAC decoding produces PCM buffers. It would not reproduce YM3438 register semantics or RF5C68 wave-RAM writes. Encoding the already-raw 8-bit PCM waveforms into lossy ATRAC and decoding them again would add a decoder/buffering stage and alter sample values; it would not eliminate the dynamic FM synthesis that dominates the reported sound CPU time.

References:

- PSPSDK ATRAC3 API: <https://pspdev.github.io/pspsdk/pspatrac3_8h_source.html>
- ATRAC decoder returns decoded samples through `sceAtracDecodeData`: <https://pspdev.github.io/pspsdk/pspatrac3_8h_source.html>
- `atracdenc` is an encoder for ATRAC formats, not a way to turn an arbitrary live chip emulator into a PSP hardware voice: <https://github.com/dcherednik/atracdenc>

No CMake ATRAC transcode step is added. Such a step would change the sound model rather than accelerate the existing one.

## V27 implementation: map sample ROM pages instead of copying them

The static part of the sound path can be accelerated without changing its output. The decompiled sound program's `copy_sample_page()` did this for every 256-byte page:

1. Read one byte from the banked sound ROM.
2. Write that byte through the RF5C68 wave-memory window.
3. Repeat 256 times.

V27 adds a page-table view to the software RF5C68 wave RAM. Each logical 256-byte wave page points either to its normal writable 64 KiB backing RAM or to an immutable page in the loaded sound ROM.

When the decompiled sound program copies an aligned ROM page from the Z80's banked `0xA000-0xBFFF` window to an aligned `0xD000-0xDFFF` wave window, the runtime maps the destination page to the ROM pointer instead of performing 256 byte reads and writes. Unaligned, out-of-range or unsupported cases retain the original byte-copy fallback.

The emulated `z80_block(4106)` remains in place. This is important: the optimisation removes host copying, not the sound board's emulated timing.

Before replacing the page pointer, the RF5C68 is caught up to the current sound-board time. This preserves the old-page samples that are due before the original first wave-RAM write. The mapping is copy-on-write: if the sound program later writes any byte in a mapped page, that 256-byte page is first copied into the normal wave RAM and the write is applied there. Subsequent reads/writes therefore behave exactly like ordinary wave RAM.

State hashing walks the logical pages, not just the physical backing buffer, so a ROM-backed page hashes exactly like the bytewise-copied wave RAM it replaces.

## Host microbenchmark

`tools/bench_pcm_rom_page_mapping.py` benchmarks 50,000 page refills (12.8 MB of bytewise sample-page copies). It calls the production Z80 read/write path and production RF5C68 sound-chip callbacks, including the PCM catch-up check on both paths. With the same emulated sound-board time held constant (so no chip samples are due during this isolated transfer benchmark), the measured host result was:

Two runs—one in the working tree and one after extracting the packaged ZIP—gave:

| Path | Working tree | Extracted ZIP |
|---|---:|---:|
| 256-byte bytewise ROM-to-wave-RAM copy | 72.553 ms | 127.686 ms |
| ROM-backed page mapping | 0.282 ms | 0.472 ms |
| Ratio | 257.3x | 270.8x |

The absolute times varied with host load; the ratio remained in the 257–271x range. The common `z80_block(4106)` timing charge is outside the benchmark and remains unchanged in the game. This is an isolated host result for the page-transfer operation; it is **not** a whole-frame or PSP hardware speedup. The actual contribution depends on how many pages the game's sample voices refill per frame, which the new PSP counter reports.

## New diagnostics

The PSP profile line now includes:

`ROM-backed PCM pages N/frame`

This counts successful 256-byte aliases in the profiling interval. Multiply by 256 to obtain the number of host byte copies avoided per interval. If this remains near zero in a workload, the game's sample-page refill path is not active there and this optimisation cannot affect that profile.

## Validation

- `tools/test_pcm_rom_page_mapping.py`: exhaustively checks 262,144 combinations of all 512 Z80 ROM banks, 32 source pages, 16 RF5C68 wave banks and 16 destination pages; then 30,000 randomized mappings, invalid-range fallback, copy-on-write, and 200,000 generated PCM samples against bytewise-copied reference RAM.
- `tools/test_pcm_rom_page_mapping_timing.py`: exercises the production RF5C68 callback and confirms samples due before a page replacement are generated from the old page.
- `tools/bench_pcm_rom_page_mapping.py`: repeatable host benchmark of the original bytewise Z80 copy versus the production ROM-page alias path.
- `chipcheck --synthetic 4 --steps 20000`: FM and PCM output checksums identical for all four seeds.
- Existing renderer, sprite, layer, tile-cache, YM3438, and Z80 timer-gate regression tests pass. The long YM3438 randomized register-reference test also passes independently (12 seeds, single and pair modes).
- Release targets `chipcheck`, `s32runtime`, and `sonic_game_console` build successfully.
- PSP-conditional syntax checks pass for `rf5c68.c`, `sound.c`, `sound_chips.c`, and `src/sound/main.c` with `-Wall -Wextra -Werror` (the two existing unused-parameter warnings in `src/sound/main.c` are suppressed for this check).

This is an exact, zero-copy optimisation of RF5C68 sample-page refills. It does **not** claim that FM or PCM synthesis now runs on the PSP ATRAC hardware, and no post-change PSP frame-rate measurement is available yet. The next hardware profile should show `ROM-backed PCM pages N/frame` alongside the existing `PCM catch-up` and `FM catch-up` timings.
