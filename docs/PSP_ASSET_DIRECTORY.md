# PSP four-file native asset bundle

The PSP target creates `assets/` beside `EBOOT.PBP` as part of the normal `SegaSonic` build. It contains
exactly four files:

| File | Size / format | Runtime use |
|---|---|---|
| `program.bin` | 2 MiB, byte-exact System 32 program data | Loaded into `game_program`; chip mirrors restored |
| `tiles.bin` | 4 MiB, 16,384 swizzled PSM_T4 textures (32x16 storage each) | Unswizzled into `game_tiles` at startup |
| `sound.bin` | 4 MiB, byte-exact Z80/RF5C68 data and sample bytes | Loaded into `game_sound`; chip mirrors restored |
| `sprites.bin` | Indexed PSM_T4/PSM_T8 swizzled texture bundle | Individual frame textures are decoded into 4 KiB pages on demand |

`tiles.bin` has a fixed layout: 256 bytes per tile, each a 32x16 PSM_T4 texture stored in PSP GE's 16-byte by
8-row swizzle order. `sprites.bin` starts with the 16-byte `S32PSP1` header (version and entry count), followed
by 28-byte little-endian entries and the texture payloads. Each entry records the System 32 word range, logical
frame dimensions, PSM_T4/PSM_T8 bit depth, padded texture dimensions, and payload offset/size. Texture storage
is power-of-two padded and no dimension exceeds the PSP GE's 512x512 limit.

The runtime validates the sprite table and payload bounds before using it. It reads program/sound data once,
restores the normal chip mirrors, decodes tiles into the existing System 32 tile memory, and keeps the sprite
bundle open for page reads. Each requested sprite page is reconstructed from the intersecting native texture
entries into the original big-endian System 32 sprite-word layout. The existing bounded page cache remains in
place, so the 20 MiB on-storage sprite bundle is not loaded into RAM at once.

The build sequence is ROM verification and region creation (`tools/make_psp_assets.py`), console sprite
preparation (`tools/make_psp_assets.c`), then native texture packing (`tools/pack_psp_native.py`). It produces
only the four `.bin` files; no individual per-tile/per-frame files, PNG/WAV intermediates, or `.psp` archive.

The tile and sprite bundle encoders were round-tripped against the prepared V34 raw regions: all 2 MiB of tile
bytes and all 16 MiB of sprite bytes reconstructed byte-for-byte. The production C loader smoke test also checks
PSM_T4 tile decoding, sprite-page decoding, and program/sound mirror restoration.
