# V21: recover PSP main-RAM headroom for GE layer textures

## Target and failure in the supplied run

The target remains 60 emulated frames/s (16.67 ms of wall-clock work per frame). The supplied V20 PSP profile improved to 23.0 frames/s / 43.51 ms per frame, but the accelerated path was not actually running: the GE mixer composed zero frames, all 108 measured frames fell back to software, and SDL reported `Out of memory` at texture creation (216 create failures). The direct-layer callback failed at stage 1 on layer 1; the layer-raster cache had zero hits because it could not lock its targets. The decoded tilemap-page cache was also disabled for low memory.

This is a memory-allocation failure, not a GE blend or pitch failure. SDL's PSP backend computes `textureWidth`/`textureHeight` with `TextureNextPow2`; for non-render-target textures it allocates `SDL_calloc(1, size)`, while render-target textures use `vramalloc`. Thus a streaming 416x224 ABGR1555 layer consumes a 512x256 x 2-byte = 262,144-byte block in system/main RAM, while the BGR565 render target is a separate EDRAM allocation. Copetti's PSP architecture breakdown documents 32 MiB DDR SDRAM, 2 MiB GE eDRAM, and only 24 MiB of main RAM available to user programs after the kernel's 4 MiB main and 4 MiB volatile reservations. This is why recovering several MiB of main RAM is directly relevant to these texture-create failures.

References: [SDL PSP renderer implementation](https://github.com/libsdl-org/SDL/blob/main/src/render/psp/SDL_render_psp.c) (`PSP_CreateTexture`, `TextureNextPow2`); [PSP memory map and GE architecture](https://www.copetti.org/writings/consoles/playstation-portable/#memory-available) and [GE texture/host-memory model](https://www.copetti.org/writings/consoles/playstation-portable/#organising-the-content).

## Main-RAM reductions

- **Sprite pager:** the PSP default cache drops from 512 4-KiB blocks (2 MiB) to 128 blocks (512 KiB). The supplied profile recorded only 17 page loads and zero evictions over its interval, so the 128-slot cache is still comfortably above the observed working set. Non-PSP builds retain their 512-slot default.
- **Fallback layer surfaces:** eight permanently embedded 416x224 16-bit surfaces (1,490,944 bytes) become lazy heap buffers. The reference software mixer allocates only the currently active layer set when direct GE targets are unavailable. A successful direct-target frame releases them; an inactive display releases them too. Multi-buffer allocation is transactional, and allocation failure produces a cleared frame instead of dereferencing a null layer pointer.
- **RGB888 readback:** the PSP's normal display path is BGR565. The 416x224 uint32 RGB frame (372,736 bytes) is now allocated only when the console pause/controls path asks for RGB pixels.
- **Pause snapshot:** the 416x224 uint32 pause image (372,736 bytes) is now allocated only while the pause menu is open and freed on resume.
- **Palette LUTs:** the runtime layer LUTs and the SDL/GE per-surface palette LUTs are pointer-backed and grow only to the raw pixel domain they can address. Text is 11-bit, tile/backdrop 13-bit, and bitmap 14-bit; sprite groups use the active sprite pen domain. This removes the previous fixed-size arrays from the PSP image and avoids allocating inactive groups' full 16K tables.

The pager and fallback-layer changes alone remove about 2.9 MiB from the normal GE path (1.5 MiB pager reduction plus 1.42 MiB of static fallback layer data); lazy RGB buffers and the smaller on-demand LUTs provide further headroom. Actual peak savings depend on the number of active layers, sprite groups, and whether the software fallback or pause UI is being used.

## Exact FM zero-output fast path

The FM operator now checks the final envelope attenuation (including SSG inversion, AM, and total level) before reading the sine and volume ROM tables. At 0x340 or above, even a zero-attenuation sine peak reaches 0xD00 in the volume ROM input; the largest mantissa shifted by 13 is `0x1FE8 >> 13 == 0`, so the operator is exactly silent at every phase. This does not approximate the chip or change sample values. The test enumerates all 1024 phases for every envelope value from 0x340 through 0x3FF (196,608 cases) and confirms that 0x33F still has audible phases.

## Verification

- All PSP regression scripts pass: palette mapping/invalidation, layer-cache contract, lazy-layer allocation/rollback, sprite row fast path, sparse sprite updates, sprite/shadow staging, and bitmap VRAM page-window invalidation.
- `tools/test_ym3438_quiet_fastpath.py` verifies the exact zero-output boundary over 196,608 phase/envelope combinations.
- `chipcheck --synthetic 1 --steps 50000` reports 824,398 FM samples and 529,785 PCM samples identical against the reference models.
- Release CMake targets `s32runtime`, `sonic_game_console`, and `chipcheck` build successfully.
- PSP-conditional `video.c`, `sprite_pager.c`, and `ym3438.c` pass strict host C syntax checks with `-Wall -Wextra -Werror`.

With identical `-O2 -D__PSP__ -DS32_NO_SPRITE_ARRAY` object builds, `runtime/src/video.c` `.bss` falls from 2,767,392 bytes (V20) to 641,744 bytes (V21), a measured reduction of 2,125,648 bytes / 2.03 MiB in that object alone. These checks establish source correctness and the static-RAM reduction, not a post-change PSP frame rate. The next hardware run should first confirm that direct-layer acquires are nonzero, `texture setup failures create=0`, GE composed frames are nonzero, and the decoded tilemap-page cache is enabled. Then compare the same title/gameplay workload against 16.67 ms/frame. The 8.43 ms FM catch-up result in the supplied profile is still the major known CPU cost; V21 only adds an exact quiet-operator shortcut and does not claim it solves that entire bottleneck.
