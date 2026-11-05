# PSP layer cache: frame-latched register invalidation

The PSP layer raster cache now treats the 128 tilemap-chip register words as a
frame-latched display state. Writes still update the emulated VRAM and remain
visible to the game immediately, but they no longer bump raster epochs from
the bus-write callback. At the start of `s32_video_draw_frame`, the final
register image is compared with the image consumed by the previous draw. Only
register words whose final values differ invalidate dependent layer rasters.
This collapses transient write/restore sequences and repeated writes that leave
the displayed register state unchanged. The profiler reports register bus
writes, final changed register words, and data-vs-register layer invalidations.

The decoded tilemap-page LRU also tracks how many slots retain each physical
VRAM page. Writes to a page that is not resident return without taking the
cache spinlock. Writes to resident pages invalidate the matching decoded cell,
even if that page is temporarily not selected by the current tilemap. This
preserves correctness when a page is later remapped while avoiding an eight-slot
probe for unrelated bitmap/text/graphics memory writes.

The renderer and presentation backend are unchanged. Layer rendering remains
CPU-side; this change specifically removes unnecessary full-layer reraster
requests caused by intermediate register writes and reduces tile-cache
invalidation overhead on unrelated VRAM writes.
