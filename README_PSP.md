# SegaSonic The Hedgehog: PSP port, first version (changes on top of segasonic-port-1.2.2)

Licence: BSD 3-Clause, as the original port (see LICENSE). No ROM data and no game assets are included: use your own
ROM dump (`rom/`) and extract the assets with `extract_assets.py`, as the original README says.

This is the source of the first SegaSonic_PSP.zip: automatic picture rate, full resolution, FM at half rate,
built with -O2 -G0. (Source rebuilt from the working tree; not recompiled byte for byte.)

- `ports/psp/`, `ports/sdl2/` (`#ifdef __PSP__`), `CMakeLists.txt` PSP guards: EBOOT/PRX with pspdev (SDL2).
- `runtime/src/sprite_pager.c`, `tools/make_psp_pack.c`: `segasonic.psp` sprite pack (4 KB blocks, LZ4) to fit 24 MB.
  Make it from YOUR assets; do not share it.
- `runtime/src/video.c`, `ym3438.c`, `sound_chips.c`: faster layers/mixer, picture planning, FM at half rate.

Build (pspdev):
    export PSPDEV=/path/to/pspdev PATH=$PSPDEV/bin:$PATH
    cmake -S . -B build/psp -DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -G0"
    cmake --build build/psp --target SegaSonic


## Mixer performance candidate (v4)

See `docs/PERFORMANCE_MIXER_V4.md` for the transparent-sprite mixer fast path and its
correctness/host-benchmark checks. The original PSP automatic picture-period policy is retained.

## V4 mixer plus full-frame diagnostics

This package retains the V4 transparent-sprite mixer specialization and restores the full PSP diagnostic
instrumentation from `docs/DIAGNOSTIC_PSP.md`. The original automatic picture-period policy, audio path,
resolution, and game logic are unchanged. The five-second report separately measures emulated-frame cadence,
actual SDL presents / GE swaps, LCD VBlank and framebuffer address changes, sprite clear/draw/page-load time,
video layers and mixer time, PSP texture conversion/upload/present, audio generation/mix, and frame waiting.

## V5 game-CPU phase breakdown

The V5 diagnostics add timers for the complete `run_frame` handler, the PSP console's `run_game_mode` wrapper/original dispatcher, `run_objects`, `build_sprite_list`, queued-text generation, interrupt handling, and input polling. The report retains the earlier full-frame accounting and V4 mixer. These timings are diagnostic only and do not change the original frame scheduler. See `docs/DIAGNOSTIC_PSP.md` for how to interpret inclusive totals and subphases.


## Full-rate diagnostic build (fixed period 1)

This build submits a new picture on every emulated game frame. The automatic period-2/3/4 scheduler and
SELECT+R cadence control are disabled so the log exposes actual full-rate rendering performance. SELECT+L
still toggles WIDE. The previous game, video, present, LCD, audio, input, interrupt and sprite-pager diagnostics
remain. New sound-board diagnostics measure the previously unclassified time-pass callback, FM/PCM sample
catch-up, and Z80 main-loop/basic-block counts.

Sound sample buffering now reserves destination capacity once per catch-up batch and writes stereo samples
sequentially, rather than checking capacity and calling a helper for every sample. YM3438 timer checks use a
cached earliest deadline for the common no-timer-due Z80 block path. The emulated sound program's block timing
and sample order are unchanged.

## V6 full-rate build (V4 mixer + complete diagnostics + sound-path optimization)

V6 is the current diagnostic/performance candidate. Unlike V4/V5, it **forces period 1**: every emulated
frame is scheduled for sprite preparation and picture rendering. The old adaptive/period-4 policy and
`frame_skip` setting are removed from the PSP path. This intentionally reveals the true full-picture cost;
it does not claim that the PSP already sustains 60 pictures/s.

It retains all V4/V5 measurements and adds sound-board callback time, FM sample catch-up time, PCM sample
catch-up time, plus Z80 block and main-loop counts. The sound measurements are explicitly identified as
subsets of the unclassified board/game CPU bucket so they are not double-counted.

The sound path now reserves sample-buffer capacity once per catch-up batch and writes interleaved samples
sequentially, and it caches the earliest YM3438 timer deadline so the common Z80-block path avoids repeatedly
selecting among all four timer deadlines. The V4 mixer specialization is retained. These code changes preserve
chip sample output in the host reference tests; actual PSP speed still requires a device run.
