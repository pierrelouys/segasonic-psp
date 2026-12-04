# segasonic (PSP)

How much speed can be squeezed out of a PSP-1000? This repository is a testbed for that question, using the System 32 arcade
game *SegaSonic The Hedgehog* as the workload. The game itself is not the point; the frame time is.

It runs on real hardware (PSP-1000), in widescreen by default, and is not fast enough yet. The latest log, about six and a half minutes of play in 77
five-second reports, ran between 28.9 and 59.4 emulated frames/s against a target of 60: median 39.9, mean 42.7, and 73% of
frames missed the 16.7 ms deadline. See [Where the time goes](#where-the-time-goes).

![Gameplay on a PSP-1000, 55 fps](docs/img/20261203072316.png)
![Climbing the log wall on a PSP-1000, 51 fps](docs/img/20261203072355.png)
![The controls screen on a PSP-1000, 60 fps](docs/img/20261203093514.png)

Screenshots from a real PSP-1000: gameplay (55 and 51 fps) and the controls screen (60 fps), each with the FPS counter in the corner.

## Where it comes from

The game's own program has been decompiled to C ([segasonic-decomp](https://github.com/cheviman/segasonic-decomp)) and built as a
native game by [segasonic-port](https://github.com/cheviman/segasonic-port); this is not an emulator. Someone shared a PSP port of
that: it ran at 15 fps with frameskip 4, and, as it turned out, only on PPSSPP. On a real PSP it did not run at all, because the
game's programs read halfwords and words at any address, which PPSSPP allows and the PSP's MIPS core traps. Fixing that came first;
everything since has been about speed. `docs/CHANGELOG.md` has the history.

No game data is in this repository or in a release. You bring your own ROM set and the build makes the PSP's `assets/` from it.

## How it is put together

- **Widescreen:** the PSP build starts in WIDE (`wide = yes` in the `segasonic.ini` it creates), since the PSP's screen is 16:9. The
  picture is fitted to 398 x 224 on the 480 x 272 screen with its aspect ratio kept; SELECT+L switches back to the original
  aspect.
- **CPU:** runs at 333 MHz (the PSP starts homebrew at 222). The game simulation targets 60 Hz; the picture is presented at 30 Hz
  by default (`-DS32_PSP_PRESENT_FPS=30` or `60`), skipping alternate pictures only while the work stays under the 60 Hz budget.
- **Video:** the port owns `sceGu` and `sceDisplay` (SDL's video is not initialised). Three PSM_5650 framebuffers live in EDRAM and
  are flipped asynchronously on vblank. The GE composes the game's layers and sprite priority groups bottom to top and scales the
  picture to the screen in one textured quad. Tile layers NBG0-3 are drawn by the GE from the tile atlas, one quad per visible
  cell. Sprites are drawn by the GE as textured quads straight from the atlas pages, with overlaps resolved in a sprite buffer in
  VRAM; a sprite list that cannot be drawn exactly that way is drawn by the CPU for that frame. The remaining layers are
  rasterised on the CPU and uploaded. Layer rasters, palette tables and sprite rows are cached and invalidated as narrowly as the
  video registers allow.
- **Audio:** one native `sceAudio` channel at 44.1 kHz, fed in 1024-frame blocks. SDL supplies only timers, events, input and
  file access.
- **Memory:** sprites are read from `sprites.bin` in pages through a bounded cache, because the sprite chips alone are 16 MB. The
  page that followed each page last time is read ahead asynchronously.
- **Assets:** `assets/` beside `EBOOT.PBP` holds four files made from your ROM set: `program.bin` and `sound.bin` (the game's
  data regions, byte for byte), and `tiles.bin` and `sprites.bin` (graphics stored as swizzled GU textures).

### The Media Engine

The PSP's second core does the sound, using [mcid's custom core](third_party/me-core-mapper/). On the ME run the two YM3438 FM
chips, the RF5C68 PCM chip, the resample-and-mix step, and the search for the wide picture's hidden side cells.

The chips keep no time of their own: their timers, busy flags and status depend only on register writes and on when the host says a
timer ran out, never on the samples. So each chip is split. On the CPU it is a register file with timers and is never clocked (the
RF5C68 also keeps its wave memory for the Z80's reads). On the ME, a second copy, seeded from the first, clocks and renders. Every
register write, wave-memory write, ROM page mapping and timer expiry is posted to a per-chip event ring tagged with the number of
samples the chip must have made first; the ME makes those samples in the same groups the CPU used to, applies the event, and writes
the samples to a ring. It is the same `ym3438.c` and `rf5c68.c`, so the samples are the same. At the end of a frame the port posts
the gains and positions for a mix job; the ME resamples and mixes with the same steps, gains and clamp as the CPU did.

Each frame uses the previous frames' output, so sound runs behind the picture by about 17 ms and the first frame is silent. The
state only the ME uses (both YM3438 chips, the RF5C68 and its 64 KB wave memory, the mix position) lives in the ME's own eDRAM as
locals of `meLibOnProcess`; the rings and mix jobs stay in main RAM because the CPU reads and writes them.

The side-cell search works the same way: each wide frame the CPU snapshots what it reads and posts a job without waiting, and the
cells are drawn one frame late.

There is no CPU fallback: if the ME does not start or stops answering, the game stops with a `FATAL: FM on the Media Engine`
message on stderr. While it runs, `kcall.prx` is written beside the EBOOT.

## Where the time goes

From the latest log (77 reports, run through PSPLink with WIDE on and a 30 Hz presentation target; every report shows an effective
period of 1, so every produced frame is presented). Means per emulated frame:

| | ms |
|---|---:|
| GPU wait (the GE's list not hidden by CPU work) | 5.96 (worst report 10.16) |
| GE command submission | 6.58 (worst 11.02) |
| layer upload | 3.76 (worst 9.47) |
| other board and game CPU | 5.07 (worst 10.37) |
| sound-board `time_passes` | 1.87 |
| FM catch-up, PCM catch-up, software mix | 0.00 |

The sound costs the CPU almost nothing now. What is left is the GE and the layers that still reach it from the CPU. The slowest
report (28.9 fps) had four opaque tile layers with 923 quads and 236,000 texels per frame, a mean GE wait of 9.59 ms, two sprite
pages evicted and loaded, and a single frame of 560 ms. No report ran a software fallback, and the lowest free heap was 1049 KiB.

## Building

You need the [PSPDEV toolchain](https://pspdev.github.io/), CMake, `xxd`, Python 3, a native C compiler and your ROM set in `rom/`
(MAME's `sonic.zip` or its files; `SONIC_ROM=/path` points elsewhere).

```sh
./build.sh            # EBOOT.PBP and assets/ in build/bin/
./build.sh release    # the same, packaged in SEGASONIC_YYYYMMDD/
./build.sh all        # the same, then runs it through PSPLink
./build.sh clean
```

CMake does the building; `build.sh` drives it. `SEGASONIC_YYYYMMDD/` (at the repo root) holds `EBOOT.PBP`, the README, LICENSE and third-party notices. It
never holds game data: copy `build/bin/assets/` beside the EBOOT yourself. The PRX is for PSPLink only and is staged in
the SEGASONIC_PSPLINK_YYYYMMDD folder, never in the release folder.

### PSPLink

With PSPLink running on the PSP and connected over USB, `./build.sh all` (or `tools/psplink/run.sh`) stages `SegaSonic.prx`, the
unstripped ELF and `assets/` in the SEGASONIC_PSPLINK_YYYYMMDD folder (that folder is `host0:/`), starts the module and follows `segasonic.log`.
`--shell` opens an interactive `pspsh` instead, which shows PSPLink's exception dump when the game crashes; resolve addresses against
`SEGASONIC_PSPLINK_YYYYMMDD/SegaSonic.elf` with `psp-addr2line -e`. On Linux, `tools/psplink/install-udev-rule.sh` installs a one-time udev rule so
`usbhostfs_pc` does not need sudo. On WSL2, `usbipd-win` is needed on Windows and `tools/psplink/attach-psp-wsl.ps1` attaches the PSP.

## Measuring

The game writes `segasonic.log` beside the EBOOT (stderr). Every five seconds it prints the emulated frames per second, wall time
per frame, work per frame as average, 99th percentile and maximum, and how many 60 Hz deadlines were missed. Below that come the
CPU phases (game code, interrupts, sound board, sprite page cache, heap) and the GE's own numbers: GPU waits, composition and
submission time, tile-layer and sprite-buffer batch counts, resolve passes, layer cache activity and the draw queue. An `FPS` counter
is drawn at the top right of the picture. SELECT+L toggles WIDE.

## The other platforms

The desktop, Switch, Android and Anbernic ports of segasonic-port are still in the tree (`ports/`, `src/`, `runtime/`, `console/`),
untouched. This README covers only the PSP.

## Licence

BSD 3-Clause, as segasonic-port (see `LICENSE`). The Media Engine core is MIT. See `THIRD_PARTY_NOTICES.md`. *SegaSonic The
Hedgehog* is Sega's; no part of it is distributed here.
