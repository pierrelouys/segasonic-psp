# V38 — GE-native sprites (Slice 1)

Nothing was compiled or run for this change.

## What changed

The sprite list is no longer rasterized into a CPU sprite buffer and re-staged into per-group textures when every sprite
in it is a plain one. The GE draws each sprite as a textured quad straight from the swizzled PSM_T4/PSM_T8 atlas pages
in `sprites.bin`, with the sprite's 16 (or 256) final colors as the CLUT.

* `runtime/src/video.c`: `draw_sprite_list` first runs in *collect mode*. `draw_sprite` does all its geometry as before
  and then, instead of drawing rows, calls `native_add`, which records the clipped quad, its flipped atlas texel
  rectangle, its page, color bits and priority group. If any sprite cannot be drawn exactly (sprite-RAM graphics,
  indirect table, shadow, zoom, opaque/no-end-code, a clip hole crossing it, a frame that is not a whole atlas frame,
  a token the mixer would read as shadow, a page that cannot be made resident, or an overlap that the group order
  would show wrongly) the list is drawn by the existing CPU path, for that frame only. Screen flip also uses the CPU path.
* The CPU sprite buffer is erased only if the CPU drew into it (`sprite_cpu_dirty`), so a native frame costs no clear.
* `runtime/src/sprite_pager.c`: a bounded set of resident atlas pages kept in main memory
  (main memory, swizzled as stored), read straight from `sprites.bin` with no unswizzle. The sprite chip's end codes are applied to the page when
  it is loaded (a word's first and last pen transparent at all ones; a word whose last pen is all ones ends its row),
  so every frame is one plain rectangle. Pages are pinned per sprite-list serial; a page used by the list before is
  never replaced because the GE may still be drawing it.
* `ports/psp/video.c`: `s32_psp_video_draw_sprites` draws a group's quads, batching consecutive sprites that share a
  page and color into one `GU_SPRITES` call.
* `ports/sdl2/main.c`: `psp_gu_compose` takes `frame->native_sprites`, sorts the records by group (list order kept),
  fetches each group's palette LUT and queues one command per group at the group's priority. The cached-composition test
  compares the record list instead of sprite rows.

## Not changed

Shadow, indirect, zoomed and RAM-sourced sprites, and screen flip, still use the previous path unchanged.

## Sprite kinds on the GE

* Direct, zoomed (quad size), flipped (texel order), clip-hole (quad split), opaque (page cached as stored).
* Indirect (pen table): the CLUT is built from the table, per priority group. Pen 0 is transparent unless the sprite is opaque.
* Shadow: black texels at half alpha, drawn in the group of token 0x7fff (what the sprite buffer holds where nothing is).
  A shadow over an earlier sprite darkens it; the sprite buffer would have replaced that sprite's pixel.
* From sprite RAM: the pens (end codes applied) are written into a swizzled T8 texture per list, then drawn like a page.

## Sprite buffer on the GE (overlaps) and blending

* The GE draws the list into a 512x256 PSM_8888 sprite buffer in VRAM in list order, like the chip's buffer: a later
  sprite replaces an earlier one's pixels whatever their groups. A pixel's alpha is its group + 1; a shadow inverts the
  alpha (once; stencil test on bit 7, color writes masked). One pass per group then draws the pixels whose alpha is the
  group's (alpha test) at the group's priority; a shadow pass darkens with a fixed half destination factor.
* Blending: a layer's blend mask is applied against the surface right below it, with no unsupported case that stops
  composition. Color offsets with blending use the clipped 5-bit colors.
