# PSP four-file native asset bundle

The PSP target creates `assets/` beside `EBOOT.PBP` as part of the normal `SegaSonic` build. It contains
exactly four files:

| File | Size / format | Runtime use |
|---|---|---|
| `program.bin` | 2 MiB, byte-exact System 32 program data | Loaded into `game_program`; chip mirrors restored |
| `tiles.bin` | 2 MiB + 16 B, `S32TIL2`: 16 swizzled 512x512 PSM_T4 atlas pages of 16x16 tiles | Kept in RAM as the only tile copy; `s32_tile_row` gives the board layout of a row on demand (no `game_tiles` array on the PSP) |
| `sound.bin` | 4 MiB, byte-exact Z80/RF5C68 data and sample bytes | Loaded into `game_sound`; chip mirrors restored |
| `sprites.bin` | `S32PSP2`: swizzled PSM_T4/PSM_T8 atlas pages plus a frame table | Words are restored into 4 KiB pages on demand |

`tiles.bin` has a 16-byte header (magic, version, tile count) and 16 pages of 128 KiB. Tile *n* is in page
`n / 1024`, column `(n % 1024) % 32`, row `(n % 1024) / 32`; there is no padding. `sprites.bin` has a 24-byte header
(magic, version, frames, pages, page width, page height), a 12-byte entry per page (offset, size, bits), a 20-byte entry per
frame (chip word, words, width, height, bits, page, x, y) and the pages, 64-byte aligned. A page is 256x256 (512x256 if
a frame is wider than 256) PSM_T4 or PSM_T8 in the GE's 16-byte by 8-row swizzle. Frames are placed in chip-address
order so chip neighbours are atlas neighbours; frames taller than a page are cut into row ranges, each its own record.

The runtime validates both headers, the tables and the payload bounds before using them. It reads program/sound
data once, restores the chip mirrors and restores the tiles, and keeps the sprite bundle open. A requested 4 KiB sprite
page is built word by word from the atlas pages its frames sit in (three unswizzled atlas pages are kept, since
neighbouring words share them). The 4 KiB page cache stays, so the sprite bundle is never loaded into RAM at once.
The atlas pages are the layout the GE draws from; the chip-layout restore is only for the CPU renderer.

The build sequence is ROM verification and region creation (`tools/make_psp_assets.py`), console sprite
preparation (`tools/make_psp_assets.c`), then native texture packing (`tools/pack_psp_native.py`). It produces
only the four `.bin` files; no individual per-tile/per-frame files, PNG/WAV intermediates, or `.psp` archive.

The tile and sprite bundle encoders were round-tripped against the prepared V34 raw regions: all 2 MiB of tile
bytes and all 16 MiB of sprite bytes reconstructed byte-for-byte. The production C loader smoke test also checks
PSM_T4 tile decoding, sprite-page decoding, and program/sound mirror restoration.
