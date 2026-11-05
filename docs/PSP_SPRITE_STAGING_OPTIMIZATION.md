# PSP sprite-path optimization (rebased on the original renderer)

This change is rebased on the uploaded `segasonic-v37-targeted-ge-cache.zip` tree.
It preserves the original SDL PSP renderer, SDL2/GL link dependencies, GE composition
path, layer ordering, blend handling, atlas layout, and fallback behavior. It does not
include the experimental standalone native-GU renderer from the earlier revisions;
the targeted PSP sprite and tile-path optimizations are cumulative and described below.

The PSP sprite staging path in `ports/sdl2/main.c` now:

- uses a cached 256-byte high-byte lookup table for System 32 sprite-group
  extraction (the supported grouping modes place the group bits at bit positions
  10 through 14);
- uses the existing `shadow_pen == (sprite_bits & 0x7ffe)` invariant to simplify
  the shadow-pen test;
- accumulates each active group's normal and shadow extents in scanline-local
  variables, then commits the retained row span and screen box once per group per
  scanline instead of updating global spans/boxes for every sprite pixel;
- stores flipped row snapshots in source order, so unchanged flipped rows can use
  one contiguous `memcmp` rather than a reverse per-pixel comparison;
- for rows with unchanged source bounds and palette/mixer keys, compares retained
  source tokens and only clears or stages atlas pixels whose token actually changed;
  rows with changed bounds or palette keys retain the original full-span clear path; and
- batches normal/shadow row bounds locally and merges incremental updates with
  min/max against the previous extents; both edges can expand when changed pixels
  move outside the previous range.

The scaled sprite-row path in `runtime/src/video.c` also has a no-leading-clip fast
path when the row begins inside the primary clip. `draw_sprite()` has already
clipped the trailing edge, so this path omits the per-pen leading-edge tests while
preserving fixed-point zoom replication, direct and indirect palette lookup,
transparency, shadow writes, and end-marker semantics. Direct-palette all-zero source
words skip pen extraction and pixel classification. Their fixed-point destination
advance is computed in constant time from the source-pen count and zoom accumulator,
then capped at the already-clipped row endpoint; the same shortcut is used in
leading-clipped and secondary-clip rows. Rows that begin outside the clip continue through the original
clipped path; 1:1 rows keep their existing fast path.

No PSP hardware profile or build is claimed here. The next profile should compare
`GE compose ms/frame: sprite prepare`, `sprite draw`, and total pre-wait frame time.

## Follow-up: skip unchanged tokens before classification

The follow-up keeps the previous normal/shadow row spans as conservative bounds for
same-key rows whose source bounds have not changed. Their existing texels remain in
the paired atlas; changed source tokens clear or replace only their own atlas texel,
and newly introduced pixels extend the retained row span. Removed pixels can leave
transparent holes inside a span, which is safe because the atlas texel is explicitly
cleared before composition. This trades a potentially wider transparent copy rectangle
for avoiding group extraction, shadow classification, palette lookup, and row-bound
reconstruction for each unchanged source token. A full clear/rebuild still occurs when
the snapshot key or source bounds change.

The PSP sprite rasterizer also has a direct-palette scaled-row specialization when the
entire row is inside the primary clip and it is not an indirect, shadow, or secondary
clip row. It removes per-output clipping/indirect/shadow checks. All-zero source words
advance the existing fixed-point zoom recurrence with an exact integer calculation,
without iterating over transparent replicated destination pixels. The existing generic
path remains for clipped, indirect, shadow, and other exceptional rows.

## Follow-up: compare incremental rows in blocks

The incremental row scan now checks eight adjacent 16-bit source tokens with one
contiguous comparison before entering the per-token decoder. A matching block advances
the source and destination cursors together; flipped output rows compare the same
contiguous source interval in source order, so the shortcut also applies to horizontal
flips. Blocks containing any change fall back to the exact token-by-token update path.
The profiler now calls these `unchanged source tokens skipped` rather than texels,
since the counter includes unchanged transparent tokens as well as visible sprites.

## Correctness fix: bounded incremental span merges

The incremental update must merge each changed X coordinate against both retained
endpoints. Assigning `right = x` unconditionally is incorrect when an updated pixel
occurs before the old right edge, and retaining the old left edge is incorrect when a
new pixel occurs to its left. Those cases could create `right < left`; the old unsigned
clear-length expression then wrapped to a multi-billion-texel count and failed to clear
the intended atlas row, leaving old pixels visible.

The row update now expands both endpoints with min/max. A valid empty span is exactly
`{ UINT16_MAX, UINT16_MAX }`; half-empty sentinels are malformed too. Before reusing a
retained row, all normal and shadow spans are checked against the 416-pixel atlas width.
If a span is malformed, that row is forced through a full rebuild and the affected atlas
row is cleared with a bounded 416-pixel memset, including malformed half-empty spans.
Clear lengths use validated unsigned widths, and both span endpoints are reset to the
empty sentinel after clearing. The PSP profiler reports `invalid-span recoveries`
alongside cleared texel counts.

## Tile-page cell decoder

The packed 4-bit tile-page decoder now expands the hardware's swizzled 8-byte tile
rows with eight direct byte assignments rather than a 16-pixel loop containing byte
lookups and per-pixel flip tests. Horizontal flip combines the low nibble of each
reversed source byte with the high nibble of its left neighbour; the normal orientation
uses the required nibble swap for each source byte. Fully transparent
source rows are zeroed with one 8-byte store. The cache's packed nibble layout is
unchanged, so the row/span reader and palette expansion consume the same data format.

## Tile-page row expansion

The cached 16-pen source row is now expanded in eight packed-byte iterations rather
than sixteen per-column iterations. Each byte produces its low- and high-nibble pens
as a pair, with the opacity bitmask assembled in the same order. Fully transparent
packed rows clear the 16-pixel cache row and opacity mask immediately, without palette
lookups. Both the raw-index and precoloured-LUT cases retain the prior pixel values and
opacity semantics.
Magnified NBG0/NBG1 sampling also reuses the expanded 16-pixel source-row cache for
repeated output samples from a tile cell. The per-pixel fallback remains in place for
downscaled sampling and transient console cell overrides.

