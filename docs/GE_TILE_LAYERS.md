# GE tile layers

NBG0-3 are drawn by the GE from the tile atlas (`tiles.bin` pages, kept in RAM by `sprite_pager.c`, 2 MiB, written back
once after load; it is the only copy of the tiles on the PSP: the CPU raster reads rows through `s32_tile_row`) instead of being rasterized by the CPU and uploaded. Scrolling is only a change of quad positions. Nothing
was compiled for this change: it is untested on a device.

## What a layer is
`runtime/src/video.c` `gu_plan_tile_layer()` reads the visible cells of a layer's four 512x256 pages each frame (about
280-420 cells), skips blank ones, and makes for each a quad: its screen position, 16x16 texels in an atlas page (flips are
reversed texture coordinates), its color field. Cells are sorted by color, then page, into runs. The layer's palette table is
`gu_prepare_layer_lut()` (the same final-color table the CPU path uses; palette offsets included, pen 0 transparent).

## What the GE does
`ports/psp/video.c` `s32_psp_video_draw_tile_layer()`: up to 16 colors share one 5551 palette load (256 entries, built in
display-list memory), each run selects its color's 16 entries with the palette start (`csa`), binds its atlas page (512x512
swizzled PSM_T4) and draws one `GU_SPRITES` call with 16-bit texture/vertex coordinates. It is queued as an ordinary
compositor command (`S32_PSP_TEXTURE_EXTERNAL`, handle = the layer), so priority, blend alpha and the composition target are
the other layers'. The display list is 128 KiB for the quads.

## When the CPU still draws a layer (counted per layer in the stats line "GE tile layers")
A clip window on the layer, row scroll / row select / line windows (NBG2-3), zoom other than 1:1 (NBG0-1), a flipped screen or
layer, console cell overrides, a tile observer, a tile bank of other than 16384 tiles, no atlas. There is no fallback for a layer the GE
is to draw: a composition that fails with tile layers in it, or no memory for the frame's layer storage, stops the game with a
message on stderr.

## Epochs
The layer's `content_epoch` in the compose key is a hash of its quads (positions, texture coordinates, colors), so an unchanged
layer still lets the retained composition be reused.
