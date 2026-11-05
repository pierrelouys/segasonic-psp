# PSP native-GU performance pass — sprite staging and texture cache

This pass targets the measured native-GU gameplay costs:

- `psp_gu_prepare_sprite_groups`: 18.03 ms/frame in the supplied profile.
- Sprite atlas staging: 5,768,513 changed pixels scanned across the interval,
  with 4,262,893 previous texels cleared.
- Native texture upload: 2.88 ms/frame.
- Sprite rasterization before the compositor: 10.28 ms/frame.

The GE command submission and final presentation are already inexpensive
(0.08 ms/frame and 0.08 ms/frame respectively in the supplied profile), so
this change does not spend time optimizing those paths.

## Changes

### Predecoded sprite-token classification

A 64 KiB one-byte lookup maps each 16-bit sprite token to its active group and
opaque/shadow/transparent class. The table depends only on sprite grouping,
shadow configuration and active sprite groups, not palette colors, so ordinary
palette animation does not rebuild it. Palette color lookup remains in the
existing cached group LUT path.

This removes repeated group extraction and shadow-mask tests from the changed
pixel loop. The log reports map builds and key hits, allowing hardware profiling
to confirm whether the key is stable across frames.

### Sprite delta-loop and atlas row addressing

The incremental sprite pass previously compared overlapping eight-token
windows at every pixel when a block differed. A changed eight-token block
therefore caused up to eight redundant 16-byte comparisons. It now compares
once per block: unchanged blocks skip all eight tokens, while changed blocks
process their eight tokens without repeating the comparison. Separate counters
report compared, unchanged and changed blocks.

The destination row pointer for each active sprite/shadow group is also
calculated once per output row and reused for pixel writes, avoiding repeated
per-pixel row/atlas address multiplication.

When a changed token stays in the same group and remains either opaque or
shadow, its atlas texel is overwritten directly instead of being cleared and
then immediately rewritten. A clear is retained whenever the old and new group
or opaque/shadow class differ, or when the new token is transparent. The log
reports the number of in-place replacements alongside actual clears.

### Dirty-row texture cache maintenance

Native textures now track the modified horizontal span of each row. Atlas
clears, atlas writes and layer uploads mark only affected rows. Unlock flushes
coalesce up to eight adjacent dirty rows into one aligned
`sceKernelDcacheWritebackRange()` call rather than writing back the entire
512x256 layer texture or 512x448 sprite atlas after every lock.

The log reports bytes written back and number of cache-maintenance calls.

### Remove unnecessary atomic operations from PSP-only counters

The PSP worker configuration runs video work on the game thread with no row
worker pool. Per-row sprite and tile-decode profiling counters therefore use
ordinary 32-bit increments instead of LL/SC atomic increments. The per-pixel
sprite-clear, in-place-rewrite and block-compare counters are also 32-bit and
are reset every five-second reporting interval, avoiding expensive 64-bit
increments on Allegrex. Non-PSP builds retain their existing atomic operations.

## What this does not yet remove

The renderer still scans the screen-space sprite token buffer and builds
per-group atlases on the CPU. The supplied profile shows approximately one
full 320x224 sprite surface scanned per emulated frame. This is still the
largest remaining opportunity: the next substantial performance step is to
emit native sprite geometry from the sprite-list parser and draw ROM-backed
sprite textures directly with the GE, bypassing both `draw_sprite_row()` and
`psp_gu_prepare_sprite_groups()` for supported sprites.

The tilemap rasterizers also remain CPU-based. Which subsystem is next should
be decided from the next hardware profile; this scene's sprite workload makes
native sprites a higher priority than a generic tilemap-first sequence.

## Next structural performance step: direct sprite descriptors

The existing `s32_video_sprite_observer` is not sufficient for rendering: it is
primarily an asset-census hook and is invoked before the parser has calculated
the final screen rectangle, zoom, flips and clipping. The native draw hook
belongs in `draw_sprite()` after those values and clip limits are known, but
before its per-row `draw_sprite_row()` loop.

A useful descriptor needs the ROM word address and indexed asset identity,
source dimensions/format, destination rectangle, fixed-point scale, flips,
inside/outside clip, end-code/opaque mode, palette/table state, shadow mode
and sprite group. Descriptors must retain sprite-list order within a mixer group;
the renderer should submit groups in the exact order selected by the existing
mixer, not reorder sprites globally to improve texture batching. ROM-backed
direct-palette sprites are the first viable fast path. Indirect-palette, RAM-
backed and any unsupported clipping/shadow modes should continue through the
reference path until their native behavior is implemented.

The asset packer already writes a `sprites.bin` index keyed by ROM word address
and stores swizzled PSM_T4/T8 frame data. The PSP pager currently reads that
bundle and unswizzles frames back into System 32 pages. A direct path therefore
needs a pager API that returns a resident GE-ready texture handle for an indexed
asset, with a bounded texture cache; it should not reconstruct a frame from the
linear sprite pages. This is the route that can remove both measured sprite
costs (the 10.28 ms software row rasterizer and the 18.03 ms atlas preparation)
rather than only optimizing their inner loops.

## Validation status

No repository validation scripts were run for this pass. No PSP compiler or
hardware is available in the editing environment, so performance gains and
visual equivalence are not claimed. The next PSP log should compare:

- `GE compose ms/frame: sprite prepare`;
- `native texture cache writeback: bytes/calls`;
- `GE sprite decode map: builds/key hits`;
- `GE sprite block compare: calls and unchanged/changed blocks`;
- `same-group in-place rewrites` versus actual previous-span clears;
- `sprite draw ms/frame`;
- end-to-end frame time and p99.
