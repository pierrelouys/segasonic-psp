# SegaSonic The Hedgehog: PSP port, first version (changes on top of segasonic-port-1.2.2)

Licence: BSD 3-Clause, as the original port (see LICENSE). No ROM data and no game assets are included: use your own
ROM dump (`rom/`) and extract the assets with `extract_assets.py`, as the original README says.

The first SegaSonic_PSP.zip used automatic picture rate, full resolution and FM at half rate, built with -O2 -G0.
This working source now includes the Sprint 2 native-GU transition backend: presentation defaults to fixed 30 Hz
while the game simulation remains at 60 Hz. (The source package is rebuilt from the working tree; it has not been
recompiled byte for byte with PSPDEV.)

- `ports/psp/`, `ports/sdl2/` (`#ifdef __PSP__`), `CMakeLists.txt` PSP guards: EBOOT/PRX with pspdev
  (unmodified SDL2 services, port-owned native sceGu video, native sceAudio output).
- `runtime/src/sprite_pager.c`, `tools/make_psp_assets.c`: four bundled files in `assets/` beside `EBOOT.PBP`; tile and sprite payloads are PSP GU-native swizzled textures.
  The build creates this folder directly from YOUR ROM set; it contains `program.bin`, `tiles.bin`, `sound.bin`, and
  `sprites.bin`. Program, tiles, and sound load once; sprites are read in 4 KB pages into a bounded cache.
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

V6 is the preceding full-rate diagnostic/performance candidate. Unlike V4/V5, it **forces period 1**: every emulated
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


## V7 full-rate render-path overhaul

V7 builds on V6 without dropping diagnostics or restoring the period-4 cadence. It keeps picture
period 1 and adds a bounded decoded tilemap-page cache, bulk row filling/clearing, opacity metadata,
a whole-row mixer fast path for opaque sprite-free scanlines, preconverted PSP palette output, and
direct BGR565 framebuffer output. See `docs/PERFORMANCE_V7.md` for the details, memory cost,
verification and the distinction between host benchmarks and actual PSP measurements. The
five-second log additionally reports decoded-page cache hits/misses/rebuilds and the percentage
of rows handled by the opaque sprite-free mixer path.

## V8 priority-gated layer rendering

V8 checks each layer's mixer priority before rasterizing its full-screen buffer. Layers with a zero priority
nibble cannot enter the mix list, so their draw pass is skipped. PSP diagnostics report skipped draws per
layer. In a deterministic host microbenchmark with two active layers and four zero-priority layers, the
median layer+mixer phase fell from 1.316 ms (V7 memory-fix baseline) to 0.654 ms, with the same output hash.
With all layers enabled, the measured change was effectively neutral. These are host microbenchmarks, not
PSP frame timings; actual benefit depends on scene register values. See `docs/PERFORMANCE_V8.md`.

The PSP-conditional source compiled with host GCC, but a real pspdev/Allegrex toolchain and PSP hardware run
were not available for this pass. This source archive does not contain an `EBOOT.PBP` or game assets.

## V15 native-resolution GE layer path

V15 can rasterize the tilemap, text, bitmap and backdrop layers directly into persistent SDL/GE streaming textures. It fuses per-layer palette expansion into the existing rasterizers and skips the second full-frame conversion/upload pass in `mix()`. The path is conditional on an exact 416-pixel texture pitch and no active layer blend masks; unsupported frames retain the existing software/raw path. See `V15_GE_DIRECT_LAYERS.md` for the implementation and checks. This does not assert a measured 60 FPS result.


## V15 native-resolution GE path

The PSP path can write palette-expanded native layer pixels directly into persistent GE streaming textures and prepare sprite-priority textures using sparse occupied-pixel updates. See `V15_GE_DIRECT_LAYERS.md` for implementation details and validation. This remains an experimental source path until built with PSPDEV and measured on hardware.

## V16 sequential sprite-ROM row reads and FPS HUD

V16 adds a top-right, always-present PSP FPS HUD and changes sprite-row ROM reads to resolve the bank once and reuse the pager page pointer until a 4 KB boundary. The sprite pixel-decode semantics are unchanged. See `docs/PERFORMANCE_V16_SPRITE_ROM_READER.md`. This is a source-level performance candidate; only target hardware measurements can establish whether it materially improves frame rate.

## V17 title-screen GE mixer and layer atlas

V17 targets the measured title-screen bottleneck: the software mixer at 29.00 ms/emulated frame. The GE compositor now accepts a conservative subset of layer source-alpha blending instead of rejecting every nonzero blend mask. Unsupported selective masks, nested lower-layer blends, colour offsets, and sprite-shadow cases still use the reference software mixer.

The PSP direct-layer path accepts the backend's padded 512-pixel pitch for a 416-pixel image and stores pairs of 416x224 logical layer surfaces in four 416x448 ABGR1555 atlases (each padded to a legal 512x512 GE texture). This halves the worst-case direct layer unlock/cache-writeback count from eight to four. Sprite priority groups are paired into up to eight 416x448 logical atlases (512x512 GE backing); preparation now uses one source framebuffer scan and at most eight pair locks instead of a separate counting scan and up to sixteen individual group texture locks. All texture dimensions stay within the PSP GE's 512x512 limit.

Use the **title screen after the Sega boot logo** as the benchmark. The supplied baseline is 13.4 emulated frames/s, 74.37 ms wall/frame, with 72.6 ms pre-wait work; measured phases are mixer 29.00 ms, layers 18.38 ms, and sprite draw 13.82 ms per frame. See `docs/PERFORMANCE_V17_TITLE_SCREEN_GE_MIXER.md` for the complete baseline, fallback rules, and repeatable test procedure. V17 does not claim a 60 FPS result; only a PSP hardware run can establish the actual change.

## V18 PSP GE shadow path and stable-layer raster reuse

V18 removes the sprite-shadow condition that previously rejected the entire GE composition: shadows are staged as sparse per-priority black masks and submitted with half-alpha blending at the corresponding sprite priority. It also adds a conservative persistent direct-layer raster cache for frames whose video RAM, palette, mixer, tile bank, and display geometry have not changed. The console now passes a null side-cell override when no cells were filled, so the title screen can actually qualify for reuse; frames with active transient overrides invalidate the cached raster. The five-second report includes GE fallback details and layer-cache hit/miss counts. See `docs/PERFORMANCE_V18_GE_SHADOW_LAYER_CACHE.md`. PSP SDL pointer lifetime, GE alpha rounding, visual equivalence, and frame rate remain subject to your PSPDEV/hardware validation.

### V18.1 follow-up: per-layer raster invalidation

The persistent GE layer cache tracks VRAM dependencies per rasterized layer. V37 refines this to individual register dependencies and source pages: register changes invalidate only the layers that consume those values, and ordinary page-127 data is no longer confused with the chip's register window. Text-map and aliased character-bitmap writes identify the visible output rows they affect. When the text cache key is stable, those rows alone are rerasterized and uploaded; unchanged rows remain in the GE texture. A bounded hot-word diagnostic reports frequently changed VRAM offsets and per-layer invalidation totals. See `docs/PERFORMANCE_V37_TARGETED_VRAM_AND_TEXT_ROWS.md` for the implementation, test coverage and the remaining GE-native tilemap work. This is still a selective CPU raster path, not yet the full GE tilemap renderer, and no 60 FPS result is claimed without a PSP hardware profile.

## V20 per-surface palette caches and unchanged sprite-row retention

V20 adds independent palette generations for each tile/text/bitmap/backdrop layer and each sprite priority group, carries those generations through the GU surfaces, and limits both runtime and GE palette-LUT expansion to the actual raw source-pixel domain. Bitmap VRAM invalidation now follows the visible 4/8-bit source-row page window and vertical scroll. It also retains unchanged sprite rows in the existing paired GE atlases, skipping their per-pixel staging and texture locks while preserving the previous group bounds. The common unclipped sprite-row software rasterizer resolves transparency once per source pen instead of repeating its clip/transparency/shadow branches for each zoomed output pixel. See `docs/PERFORMANCE_V20_PSP_ROW_AND_PALETTE_CACHES.md` for implementation details and test results. These are source-level optimizations; only PSP hardware timings can confirm their impact on frame rate.

## V21 PSP main-RAM recovery after GE allocation failure

V21 addresses the V20 hardware profile's `SDL_CreateTexture: Out of memory` failure before further renderer tuning. It reduces the PSP sprite pager to 128 4-KiB slots, moves unused software fallback layer buffers out of the static image and allocates them only when the GU path is unavailable, makes RGB888 and pause snapshots lazy, and sizes palette LUTs to their actual source domains. It also adds an exact YM3438 quiet-operator cutoff that skips the sine/volume ROM lookups only when the result is provably zero. See `docs/PERFORMANCE_V21_PSP_MEMORY_RECOVERY.md` for the memory accounting, reference tests, and the specific hardware counters to check. This does not claim 60 FPS until the same workload is remeasured on PSP hardware.


## V22 lazy tilemap-cell decoding

V22 replaces whole-page rebuilds in the PSP packed tilemap cache with lazy 16x16 cell decoding. A map-word write invalidates only the matching cell in each cached tile-bank view; its 256 pens are decoded the next time the cell is sampled. Page 127 writes still invalidate all cells because that page also contains tilemap-chip registers. The LRU now retains up to eight packed pages (about 536 KiB including per-cell decode states), and refuses to enable with fewer than four slots so concurrent raster workers retain the four-page working set. Page-slot selection is serialized and the per-cell decode state uses a 32-bit atomic claim, preventing duplicate decodes and worker races. The PSP diagnostic's former `page rebuilds` counter is now `cell decodes`. `tools/test_psp_lazy_tile_cells.py` compiles the production cache code and checks all 131,072 pixels against a reference decoder, flip modes, one-cell invalidation across banks, transient overrides, and parallel first access. This is a source-level optimization; the post-change work/frame and 60 FPS target still require the same PSP workload to be measured on hardware.


## Native PSP audio (first SDL replacement milestone)

PSP audio no longer initializes or calls SDL's audio subsystem. `ports/psp/audio.c` reserves one native stereo
`sceAudio` channel at 44.1 kHz (the normal PCM channel rate; the PSP audio hardware supports up to 48 kHz)
and submits signed 16-bit interleaved PCM with `sceAudioOutputPannedBlocking`. The existing 44.1 kHz mix
feeds the standard channel directly, so no sample-rate converter is added. The channel uses fixed
1024-frame blocks (23.2 ms at 44.1 kHz) and alternating output buffers that preserve in-flight DMA data. A
small FIFO retains the incomplete tail between emulated frames, avoiding per-frame silence padding and
preserving the exact sample stream. YM3438/RF5C68 emulation and their software mix are unchanged; this
milestone replaces only the PCM output path. Blocking submission lets the audio hardware pace output without
a polling thread or busy wait.
The PSP timing report separates software-mix CPU time from time spent in native output submission. Pause
releases the channel and discards pending PCM; resume reserves it again. The SDL2 PSP dependency and umbrella
header remain for the other frontend services (video, input, timing and file helpers) in this milestone. The hardware model is
consistent with Copetti's description of the PSP's two PCM endpoints and stereo mixer
([Copetti's PSP architecture analysis](https://www.copetti.org/writings/consoles/playstation-portable/)); the
SDK call contract is in the [PSPSDK audio API](https://pspdev.github.io/pspsdk/pspaudio_8h.html).

Host-side FIFO regression test (does not require PSPDEV):

    tests/test_psp_audio.sh

It checks continuous sample order over both 20 2205-frame batches and 60 typical 735-frame batches, fixed-size
hardware submissions, ping-pong DMA buffer lifetime, pause/reset behavior, and channel-reservation/output-error
recovery against mocked sceAudio calls. It also preprocesses the PSP frontend (with umbrella includes stripped)
and asserts that no SDL audio API or type references remain in the PSP code path. A PSPDEV build and
hardware/emulator playback check are still required to validate SDK linkage, actual channel timing, audible
output, and frame pacing.

## Title-menu VRAM and layer-cache invalidation fix

The title menu previously erased and rewrote all three menu rows on every frame. Rows 24-25 sit in ordinary text-map data within VRAM page 127; the old invalidator treated every page-127 write as a register write and flushed all layer caches, causing broad CPU-side rerasterization. The text-map page dependency calculation also used the wrong page stride. The cache now distinguishes the actual register words at 0xFF80-0xFFFF, fixes the text-map page stride, invalidates only dependent layers for ordinary VRAM data, and treats the NBG3 scroll register block as NBG3-only rather than a global change. The menu draws once when opened, recolours only the old and new labels when the cursor moves, and performs no text writes on idle frames. OPTIONS and CONTROLS use the same change-driven redraw policy; BEST TIMES redraws only when its new-record blink changes, and the TIME ATTACK clock no longer clears its whole 40-cell row before each update. `tools/test_console_menu_redraw.py`, the PSP layer-cache and VRAM-invalidation regression tests, and release host builds pass. This is a source-level performance fix, not yet a measured PSP FPS result. The next renderer-wide opportunity is row-granular text invalidation and partial GE row uploads; the current cache still treats any text-map write as a whole-layer change. See `docs/PERFORMANCE_V28_MENU_TEXT_INVALIDATION.md`.

## PSP asset output

The `SegaSonic` target creates `build/bin/assets/` as part of the build. The folder contains exactly four
bundled files: `program.bin` (2 MiB of byte-exact V60 data), `tiles.bin` (2 MiB of swizzled PSP GU PSM_T4
tile atlas pages), `sound.bin` (4 MiB of byte-exact Z80/RF5C68 data), and `sprites.bin` (swizzled PSP GU PSM_T4/PSM_T8
sprite atlas pages with a frame table). No thousands-of-files asset tree is created. The tile loader
unswizzles tiles into the board's expected tile memory; sprite words are restored from the atlas pages into the existing bounded
4 KiB page cache only when requested. This preserves the emulator's original byte layout while keeping the
on-storage graphics in PSP-native texture layouts. The build reads the ROM chips directly (matched by CRC32
and SHA1), applies the console's sprite edits with a native host compiler, then packs the four runtime files.
No intermediate PNG/WAV extraction or `.psp` archive is used.

See `docs/PSP_ASSET_DIRECTORY.md` for the four-file bundle format and runtime loading details.

## PSP GE renderer command foundation (Sprint 1)

Sprint 1 introduced a fixed-capacity, SDL-independent textured-draw command queue in
`ports/psp/renderer_queue.{h,c}`. Its original SDL adapter was a temporary bridge and is no longer the active PSP
video path. Sprint 2 disables SDL video initialization and gives the port sole ownership of `sceGu`/`sceDisplay`;
the command descriptors remain available for the upcoming native geometry backend. The queue includes native
PSM_T4/T8 texture and CLUT metadata, but it is not yet connected to `sceGuDrawArray`. It is a command-interface
foundation, not a CPU-rasterization removal or FPS optimization. Run `tests/test_psp_renderer_queue.sh` for
host-side validation. See `docs/PSP_GE_RENDERER_SPRINT1.md` for its original contract and validation notes.

## PSP GE composition target reuse (historical SDL-renderer path)

The earlier Sprint 1 branch retained an SDL PSP texture compositor with GE render-target reuse. Sprint 2 removes
that compositor from the active PSP presentation path: SDL video is no longer initialized, and the port-owned
`sceGu` backend now presents the software reference frame through a GE textured quad. The V29 implementation
and its profiling notes remain in the source history as a reference, but are not the active PSP video backend.
The current transition backend still rasterizes tilemaps and sprites on the CPU; only the completed frame's
fit-to-screen presentation is currently performed by GE geometry.


## PSP native GU ownership and frame pacing (Sprint 2)

The PSP frontend now initializes SDL without `SDL_INIT_VIDEO` or `SDL_INIT_AUDIO`; the installed SDL 2.32.10-2
library remains unmodified and is used for timer, events, controller/input and filesystem services. The port owns
GU initialization/shutdown, three PSM_5650 EDRAM framebuffers, asynchronous `sceDisplaySetFrameBuf` presentation,
and per-list draw-buffer selection via `sceGuDrawBufferList`. The completed BGR565 reference frame is copied to a
512x256 source texture and displayed with one `sceGuDrawArray(GU_SPRITES, ...)` textured quad; the GE performs
fit-to-screen scaling.

The emulation loop targets 60 Hz and presentation defaults to a 30 Hz target. The scheduler initially presents
every produced frame; it only skips alternate pictures after a rolling 30-frame work window demonstrates sustained
60 Hz headroom. If the simulation falls behind, it returns to presenting every produced frame rather than
compounding the slowdown by halving an already-reduced frame rate. Configure with
`-DS32_PSP_PRESENT_FPS=30` or `60`. The native presentation path restores fit-inside scaling (the standard
320x224 picture is 388x272, centered at x=46, y=0 on a 480x272 LCD) and draws the FPS HUD without SDL textures.
Diagnostics report average/p99/maximum work per simulation frame, 60 Hz work-deadline misses, presentation
count/failures, VBlank pulses and framebuffer changes. This is still a transition renderer: game tilemaps and
sprites are rasterized on the CPU, and only final-frame scaling/presentation uses native GE geometry. Native
indexed tilemap and direct sprite rendering remain outstanding.

Run `tests/test_psp_sprint2.sh`, `tests/test_psp_renderer_queue.sh`, and `bash tests/test_psp_audio.sh` for host
regression coverage. PSPDEV compilation and hardware cadence/colour validation remain required. See
`docs/PSP_GE_RENDERER_SPRINT2.md`.

## Native GU mixer parity restoration (current source)

The port-owned `sceGu` backend now replaces the original SDL PSP GE compositor rather than
merely presenting a software-mixed full frame. `on_frame_shown()` registers the existing
`psp_gu_compose()` callback and direct layer-target hooks before drawing. A successful callback
preempts `runtime/src/video.c::mix_rows()`, as in the original accelerated PSP build.

The previous CPU layer rasterizers, palette LUTs, sparse sprite-group/shadow atlas preparation,
layer-row cache, composition order, blend eligibility checks and software fallback are retained.
The texture storage is now native aligned system-RAM memory and ordered rectangles are submitted
directly with `sceGuTexImage()` / `sceGuDrawArray()` into a persistent PSM5650 EDRAM composition
target. The GE then scales that target once to the LCD. Unchanged composition keys and sprite rows
reuse the retained EDRAM target. SDL is initialized without video or audio; SDL remains available
for timer, event, controller, allocator and file services, while `sceGu`/`sceDisplay` own all PSP
video including the fallback presenter.

This specifically restores the original GE callback path that was inadvertently disconnected in
the Sprint 2 transition. The regression log showed 33.2 FPS with a 16.18 ms software mixer and zero
GE-composed frames; the original startup sample showed 44.9 FPS with a 6.02 ms mixer and 218
GE-composed frames. The current source restores the missing callback and native equivalent of its
composition path. The source-only environment has no PSP compiler or hardware, so parity is an
explicit PSP acceptance criterion, not a measured claim. See `docs/PSP_NATIVE_GE_MIXER_PARITY.md`.


## PSPLink

`tools/psplink/run.sh` builds the PSP target, stages `SegaSonic.prx`, the unstripped ELF and `assets/` on
`host0:/`, and starts the module through PSPLINK over USB (`--shell` for an interactive `pspsh`, useful for
crash dumps). See `tools/psplink/README.md`.

## Unaligned access fix (real hardware)

The V60 and Z80 programs access halfwords and words at any address, and the game's variables and tables
do (e.g. a word at work RAM 0x207FE2). The PSP's MIPS core raises an address-error exception on such an
access; PPSSPP allows it silently. `RAM16/32`, `ROM16/32`, `AS*`/`AT*`, `SOUND_RAM16` and the scalar table
pointer macros in `ram.h` / `sound.h` now go through `s32_u16/s32_u32/s32_s16/s32_s32`
(`runtime/include/s32/machine.h`, `aligned(1)` typedefs), so the compiler emits byte-safe loads and stores
on MIPS and plain ones elsewhere. Structures were already `#pragma pack(1)`.
`main.c` prints a `boot:` line for each step from `sound_chips_attach` to `program_run`, and `frame N:`
lines for the first four frames, each flushed at once.

## FM on the Media Engine

The YM3438 samples are made on the Media Engine (custom firmware), with the sound a frame later. There is no CPU
fallback: without a working ME the game stops with a message. See `docs/FM_ON_ME.md`. Third-party: `third_party/me-core-mapper` (MIT).
