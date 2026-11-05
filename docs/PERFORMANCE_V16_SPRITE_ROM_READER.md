# V16 — sequential sprite-ROM row reader and PSP FPS HUD

## Sprite decode hot path

`runtime/src/video.c:draw_sprite_row()` previously called `sprite_graphics()` for every 32-bit packed sprite word. The ROM branch recomputed

```c
((bank << 20) | (index & 0xfffff)) % video.sprite_rom_words
```

for every word and, on PSP, resolved `s32_sprite_bytes()` for every word as well. Sprite rows are read sequentially, so those operations were redundant for the ordinary full-size System 32 sprite region.

V16 introduces a row-local `sprite_graphics_reader`:

- The bank base and initial 20-bit address are resolved once per row.
- The ROM word address advances sequentially, with the original 20-bit address wrap preserved.
- The PSP pager's 4 KB page pointer is retained for all words in that page and refreshed only at a page boundary.
- The direct resident-ROM and sprite-RAM paths retain their previous byte order and address masks.
- Tiny synthetic ROMs shorter than one bank retain the prior modulo-wrap behaviour; the per-word modulo is limited to that uncommon path.

The sprite pen decode, source-word end code, zoom accumulator, flips, clipping, transparency, indirect colour table, shadows and framebuffer writes are unchanged.

## PSP FPS HUD

The PSP `present_pixels()` path now draws a small `FPS` counter at the top-right of the display after the game picture and other overlays. It is included for gameplay, menus and pause pictures. It reports the number of presented pictures per second over a one-second wall-clock window.

The HUD uses a built-in 5x7 bitmap font in a persistent ABGR1555 texture. The texture is updated only when the displayed integer FPS changes; each presentation adds one small background rectangle and one texture copy. It does not depend on external fonts or game assets.

## Validation status

- Native Release `s32runtime` and `sonic_game_console` libraries build successfully with host GCC 14.2.
- The PSP-specific HUD path has not been compiled with PSPDEV/PSP SDL2 in this environment.
- No EBOOT or PSP hardware timing is claimed. The user should verify the visible counter and compare frame rates on the target hardware.
