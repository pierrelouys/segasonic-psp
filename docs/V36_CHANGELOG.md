# V36 — four PSP-native bundles and conservative GE target reuse

Based on V34. This version removes the per-tile/per-frame loose-file tree introduced in V35.

## Assets

The normal `SegaSonic` target creates exactly four files in `assets/` beside `EBOOT.PBP`:

- `program.bin`: byte-exact V60 data region (2 MiB)
- `tiles.bin`: all 16,384 tile textures packed in PSP GU PSM_T4 swizzled layout (4 MiB)
- `sound.bin`: byte-exact Z80/RF5C68 region (4 MiB)
- `sprites.bin`: indexed PSM_T4/PSM_T8 swizzled sprite textures (about 20 MiB)

The runtime reconstructs the emulated chip layout as required. Tile data is unswizzled once at startup; sprite
textures are decoded on demand into the existing bounded 4 KiB sprite-page cache. This keeps the asset folder
to four files while retaining PSP-native texture storage and exact emulator input bytes.

## GE path

The PSP SDL renderer already uses the GE to composite pre-coloured layer and sprite textures. V36 adds a
persistent-target reuse gate: if all ordered layer/palette state matches and every source sprite row is
byte-identical to the previous frame, the previous GE target is reused without a redundant clear and copy pass.
Changed content and all failures still take the normal compositor or software reference path. The new
`cached-target reuses` diagnostic counter shows whether this path activates.

This is an incremental GE-side optimization, not a completed GE tilemap renderer. Tile rasterization and sprite
palette expansion remain CPU-side. No FPS improvement or black-screen-free hardware result is claimed without
a PSPDEV build and PSP/PPSSPP run.

## Validation

- Four-file CMake asset target built with the host compiler; a deleted output file caused correct regeneration.
- Production C loader reconstructed all 2 MiB program, 2 MiB tile, 4 MiB sound and 16 MiB sprite regions
  byte-for-byte against the prepared raw V34 regions.
- All 16 `tools/test_psp_*.py` tests passed, including the real compositor staging harness and the new GE cache
  contract and native-bundle round-trip tests.
- PSP-conditional sprite pager C syntax check passed with `-Wall -Wextra -Werror`.
- Host `s32runtime`, `sonic_game_console`, and `chipcheck` built; synthetic FM/PCM sample identity checks passed.
- A real EBOOT.PBP was not built because PSPDEV/PSP SDL2 is not installed in this workspace.

# V37 — targeted VRAM invalidation and partial text rows

V37 refines the persistent GE layer cache using exact video-register dependencies and ordinary VRAM source-page dependencies. It distinguishes page-127 data from the actual 128-word register window, avoids invalidating decoded tilemap cells on register-only writes, and includes the window-4 bottom-coordinate dependency. The PSP diagnostic now records frequently changed VRAM word addresses/values and per-layer invalidation counts.

The text layer tracks visible output rows affected by text-map cells and by character bitmap writes that alias the map's physical VRAM. With a stable cache key it rerasterizes only dirty 8-pixel bands and passes the row mask to the GE texture uploader, which converts/uploads only those rows. Palette and geometry changes remain full refreshes. See `docs/PERFORMANCE_V37_TARGETED_VRAM_AND_TEXT_ROWS.md`. This reduces avoidable CPU work but does not yet move tilemap rasterization itself to GE primitives.
