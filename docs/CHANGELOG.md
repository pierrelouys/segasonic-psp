# Changelog (PSP port)

Newest first. This replaces the build-by-build notes the repository used to carry; where those gave a measurement it is kept, and
the notes' own caveats ("not compiled or run") are dropped, since everything here has since run on a PSP-1000. Numbers are
emulated frames/s from a PSP-1000's own five-second report unless marked "host" (a benchmark on a PC, not a PSP result). Version numbers are the build numbers the notes used; the
work after V37 was only partly numbered.

## V38 and later

- **NBG2 and NBG3 on the GE in every state.** A layer with row scroll, row select, per-row clip windows, or more clip rectangles than
  the scissor takes is no longer sent to the CPU raster (the stages' sine tables and the title's sky wave are NBG2 row scroll; those
  frames were the "row scroll/select/line windows" refusals, 116 and 168 of them in the two slowest reports, with 2.7 to 6.8 ms/frame
  of layer work). The picture is cut into bands of screen rows that share a source column offset, the same drawn spans and source
  rows that follow each other; each band's cells are quads cropped to its rows and spans (1 texel to 1 pixel, so a crop only moves
  the texture coordinates), so every pixel is in exactly one quad and a blended layer is not blended twice. Quads are grouped by
  (color, page) with a counting pass, not a sort. NBG2 and NBG3 share a pool of 6144 cells (224 rows of a 416-pixel picture at 27
  cells a row is 6048); a layer that outgrows it loses the surplus groups instead of falling back. A layer whose windows leave no pixel
  draws nothing. The geometry was checked against a model of the CPU row path (flips, row scroll, row select, wave/step/random
  tables). Not compiled or run yet.
- **Widescreen by default.** The PSP build starts in WIDE (`wide = yes` in the `segasonic.ini` it creates), because the PSP's screen
  is 16:9; the picture is fitted to 398 x 224 on the 480 x 272 screen with its aspect ratio kept. SELECT+L toggles it.
- **Sound scheduler.** `time_passes` returns before reading the system clock when the Z80 is already ahead and nothing has to run
  (it read the clock twice on every board event); what runs and when is unchanged. It averages 1.87 ms/frame in the latest log.
- **Sprite page loads.** A page is read from the memory stick straight into its pool slot (the staging copy is gone), and the
  page that followed each page last time is read ahead with `sceIoReadAsync`. The page counters now count the GE path's loads and
  evictions, which they did not before. The slowest report in the latest log still had a 560 ms frame while two pages were
  evicted and loaded.
- **Wide side cells on the ME.** The console's search for the wide picture's hidden side cells runs on the ME
  (`runtime/src/side_fill.c`). Each wide frame the CPU snapshots what the search reads and posts a job without waiting; the cells
  are drawn one frame late, and a job is skipped while the ME still has two undone.
- **PCM and the mix on the ME.** The RF5C68 is a third ring beside the two YM3438 chips, and the resample-and-mix step is a job
  too, so the CPU no longer generates, copies or resamples any sample. Sound is one more frame late (about 17 ms). The state only
  the ME uses lives in its own eDRAM as locals of `meLibOnProcess`. In the latest log, PCM catch-up and software mix are at 0.00 ms in all 77 reports.
- **V38: GE-native sprites.** Sprites are drawn as textured quads straight from the swizzled atlas pages in `sprites.bin`, with
  the sprite's colours as the CLUT, instead of being rasterised into a CPU sprite buffer and re-staged. Overlaps go through a
  sprite buffer on the GE (512x256 PSM_8888 in VRAM, drawn in list order), then one pass per priority group, and layer blending is
  done against the surface right below the layer. A list with a sprite that cannot be drawn exactly falls back to the CPU path for
  that frame. It ran on a PSP-1000 in the latest log (sprite buffer batches, quads and resolve passes in every report, no software
  fallbacks).

## After V37

- **Sprite staging and texture cache pass.** Sprite tokens are classified through a 64 KiB lookup instead of per pixel, the
  incremental sprite pass compares once per eight-token block, and changed tokens that keep their group are overwritten in place
  instead of cleared and rewritten. Aimed at the profile that showed `prepare_sprite_groups` at 18.03 ms/frame and sprite
  rasterisation at 10.28 ms/frame.
- **GE-drawn tile layers.** NBG0-3 are drawn by the GE straight from the tile atlas (one quad per visible 16x16 cell, up to 16
  colours per palette load) instead of being rasterised on the CPU, so scrolling is only a change of quad positions. The CPU
  still draws a layer with a clip window, row scroll, zoom, flips, console cell overrides or a non-standard tile bank, and
  there is no fallback for a layer the GE is meant to draw: the game stops with a message. The latest log shows it running (tile layer, run,
  quad, texture-bind and CLUT counters in every report).
- **FM on the Media Engine.** The two YM3438's samples are made on the ME while the CPU runs the game, using mcid's custom core
  (`third_party/me-core-mapper`). Sound runs one frame (about 16.7 ms) late. There is no CPU path; see the README.
- **Unaligned access fix.** The game's V60 and Z80 programs read halfwords and words at any address, which the PSP's MIPS core
  traps and PPSSPP silently allows. `RAM16/32`, `ROM16/32` and the table pointers now go through `aligned(1)` types
  (`s32_u16`/`s32_u32`/`s32_s16`/`s32_s32`). This is what kept the earlier port from running on real hardware.
- **PSPLink workflow.** `tools/psplink/run.sh` builds, stages the PRX, the unstripped ELF and `assets/` on `host0:/` and starts
  the module over USB.
- **Native GU mixer parity.** The Sprint 2 move to a port-owned GU context had dropped the GE compositor callback, so every frame
  fell back to the software mixer: 33.2 emulated fps with a 16.18 ms mixer and no GE-composed frames, against 44.9 fps, 6.02 ms
  and 218 GE-composed frames before. The callback is registered again and submits straight through `sceGu`.
- **Sprint 2: native GU ownership and pacing.** SDL is initialised without video or audio; the port owns `sceGu`/`sceDisplay`,
  three PSM_5650 framebuffers in EDRAM and asynchronous `NEXTVSYNC` presentation, and the GE scales the 320x224 picture to
  388x272 in one textured quad. The simulation targets 60 Hz and presentation defaults to 30 Hz (`-DS32_PSP_PRESENT_FPS=30|60`);
  it skips alternate pictures only while a rolling window shows sustained 60 Hz headroom. The first Sprint 2 run had lost the FPS
  counter, drawn the picture 1:1 and halved an already-overloaded rate; all three were corrected.
- **Sprint 1: renderer command queue.** A fixed-capacity, SDL-independent textured-draw queue (`ports/psp/renderer_queue.*`).
- **Four-file PSP-native assets (V36).** `assets/` holds `program.bin`, `tiles.bin`, `sound.bin` and `sprites.bin`, built from the
  player's own ROM set; tiles and sprites are stored as swizzled GU textures, sprites are read in 4 KiB pages. V35's loose-file
  tree was dropped.
- **Native audio.** SDL audio is gone; one stereo `sceAudio` channel at 44.1 kHz takes 1024-frame blocks through
  `sceAudioOutputPannedBlocking`, with a small FIFO for the tail between frames.
- **V37: targeted VRAM invalidation and partial text rows.** Layer caches depend on individual video registers and source pages
  instead of whole-page writes, page-127 data is no longer mistaken for the register window, and the text layer re-rasterises
  and uploads only the 8-pixel bands that changed.
- **Frame-latched register invalidation.** The 128 tilemap-chip register words are compared once per frame, so a write that is
  restored before the frame is drawn no longer invalidates anything.

## V29 - V16

- **V29: GE target reuse.** If the layer, palette and sprite state is identical to the previous frame, the previous composition
  target is reused without a clear and copy pass.
- **V28: title menu and text invalidation.** The menu used to erase and rewrite its rows every frame, and the layer cache treated
  every page-127 write as a register write and flushed everything. The menu now draws once, recolours two labels when the cursor
  moves and writes nothing on idle frames; OPTIONS, CONTROLS, BEST TIMES and the TIME ATTACK clock follow the same rule.
- **V27: ROM-backed RF5C68 sample pages.** PCM sample pages are mapped from the ROM instead of copied. Converting the music to
  ATRAC was considered and rejected: the music is YM3438 register traffic and the RF5C68 is a programmable sample player, neither
  of which `sceAtrac` (a decoder for pre-recorded streams) can stand in for.
- **V26: YM3438 trims.** Redundant SSG-state stores and repeated resets of a disabled LFO were removed from the sample loop
  (host: 1.43x on the single-sample path).
- **V25: sprites, layer upload, YM3438.** The 1:1 sprite kernels skip fully transparent words, layer palette tables map pen 0 to
  transparent once so the upload loop is branch-free, and silent YM3438 operators in release skip their phase work.
- **V24: 1:1 sprite rows and FM caches.** Unrolled direct- and indirect-palette kernels for unscaled, unclipped, shadow-free rows
  (host: about 4x on 512-pixel rows), and register-derived FM data cached at channel/operator refresh. From a profile of
  11.50 ms sprites, 8.19 ms FM and 11.15 ms mixer.
- **V23 / V23.1: tilemap spans and a link fix.** Tile rows are decoded one 16-pixel span at a time. From a 22.3 fps profile with
  12.43 ms sprites, 13.24 ms layers, 6.21 ms mixer and 7.90 ms FM. V23.1 stored two 64-bit profiling counters as 32-bit because
  the PSP toolchain has no `__sync_fetch_and_add_8`.
- **V22: lazy tilemap cells.** A map-word write invalidates one cell instead of a whole decoded page; the cache holds up to eight
  pages.
- **V21: main-RAM recovery.** After `SDL_CreateTexture: Out of memory` on V20: the sprite pager shrank to 128 slots, unused
  software layer buffers and pause snapshots became lazy, palette tables were sized to their real domains, and silent YM3438
  operators got an exact cut-off.
- **V20: per-surface palette caches.** Each layer and sprite priority group has its own palette generation, and unchanged
  sprite rows stay in the GE atlases.
- **V19: bounded sprite-atlas clearing.** The per-visible-pixel list of previous sprite texels (capacity 16,384) overflowed every
  frame on the title screen, so the GE compositor never ran (86 failures in 86 frames, 16.9 fps, 59.01 ms/frame). It was replaced
  by per-scanline spans.
- **V18 / V18.1: GE shadows and a layer raster cache.** Sprite shadows are staged as half-alpha black masks instead of forcing the
  software mixer, and layer rasters are kept while VRAM, palette, mixer, bank and geometry are unchanged. V18.1 tracks the
  dependencies per layer.
- **V17: title-screen GE mixer.** Source-alpha layer blends are accepted by the GE compositor, layers are stored in 416x448
  atlases in pairs, and sprite groups are prepared in one scan. Baseline: 13.4 fps, 74.37 ms/frame, with the mixer at 29.00 ms,
  layers 18.38 ms and sprite drawing 13.82 ms.
- **V16: sequential sprite ROM reader and FPS HUD.** The bank and address are resolved once per row and the pager page pointer is
  kept for the 4 KiB page; an FPS counter was added at the top right.

## V15 - V4

- **V15: fused layer targets and sparse sprite preparation.** Palette expansion happens while rasterising straight into the GE
  textures, and sprite textures are updated only where pixels are visible.
- **V14: GU compositor.** Layers and sprite priority groups are composited bottom to top on the GE into an SDL render target;
  frames that need blend modes or shadows still use the software mixer.
- **V8: zero-priority layers skipped.** A layer whose mixer priority nibble is zero is not rasterised (host: layer phase about
  68% shorter in a scene with four such layers, neutral with all six active).
- **V7: full-rate render path.** Decoded tilemap pages in a small LRU, bulk row fills, per-row opacity metadata, a whole-row mixer
  path for opaque sprite-free rows and direct BGR565 output.
- **V6: full-rate build.** Picture period forced to 1 (adaptive scheduling and `frame_skip` removed) so the log shows the real
  cost of a full picture; sample buffers reserve capacity once per catch-up batch and the YM3438 timer check uses one cached
  deadline.
- **V5: game-CPU breakdown.** Timers for the frame handler, mode dispatcher, object loop, sprite list, queued text, interrupts and
  input.
- **V4: transparent-sprite mixer fast path.** The `0xFFFF` transparent sprite value skips the sprite-aware layer search (host:
  25.3% less render time). Also the five-second diagnostic report, which still prints to `segasonic.log`.

## First PSP port (the starting point)

Automatic picture rate, full resolution, FM at half rate, built with `-O2 -G0`; on top of segasonic-port 1.2.2. It ran at 15 fps
with frameskip 4, on PPSSPP only.
