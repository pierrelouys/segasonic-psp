# V7 — full-rate PSP render-path overhaul

V7 is based on the V6 full-rate build. It keeps fixed picture period 1 and all game, video,
audio, CPU, sound-board, present, VBlank, sprite-pager, and frame-wait diagnostics. It changes
the PSP render data path substantially rather than reducing the amount of displayed work.

## Main changes

### 1. Decoded tilemap-page cache

The PSP path keeps up to 4 decoded 512x256 tilemap pages (about 260 KiB, allocated lazily; packed 4-bit pens plus per-cell colors). A page is expanded
from the board's 16-bit cell words and packed tile-ROM nibbles into packed 4-bit pixel pens plus one 16-bit color per 16x16 cell.
Layer rendering reconstructs palette indices from that compact representation rather than repeatedly resolving a cell,
flips, tile-ROM address, and nibble for every screen pixel. Pages are keyed by page and tile bank,
updated with LRU replacement, and invalidated by video-RAM writes. Custom externally supplied
cell maps bypass this cache and retain the original path.

The first use of a page is more expensive because it builds the decoded page. Subsequent frames
reuse it. The five-second report prints cache hits, misses, and rebuilds so cache churn is visible.

### 2. Bulk layer-row operations and opacity metadata

Layer fills now report whether the span has any visible pixels and whether every pixel is opaque.
Transparent clip spans are cleared with `memset`; contiguous decoded tile spans use `memcpy` where
possible. The backdrop is stored as one color per scanline instead of writing the same value across
all 416 columns. Each layer records whether a scanline is empty or fully opaque.

### 3. Whole-row mixer fast path

When the sprite buffer has no pixels on a scanline and the top-priority non-sprite layer is fully
opaque, has no blend operation, and has no color-offset effect, the mixer can resolve the entire
row directly. This bypasses per-pixel sprite reads, sprite-group priority selection, and searches
through lower layers. All other rows—including sprite, shadow, blend, and color-offset cases—use
the original shadow-aware compositor.

The diagnostic line `opaque sprite-free mixer rows` reports how many rows actually qualify. That
hit rate matters: if a scene rarely qualifies, this fast path will not materially improve that scene.

### 4. Native PSP framebuffer format

The PSP software mixer writes BGR565 directly, which is the format consumed by the SDL streaming
texture. It no longer creates an RGB888 frame and then performs another full-screen conversion
pass before `SDL_UpdateTexture`. The RGB888 compatibility frame is expanded lazily only for
pause/overlay/tool callers that explicitly request it.

Palette entries are converted to BGR565 when palette RAM changes, not during every output pixel.

## Memory cost

The compact decoded tilemap cache uses an optional ~260 KiB lazy heap allocation (four pages, packed 4-bit pens plus per-cell colors). If allocation fails, it is disabled and the original decoder remains active. V7 also keeps an RGB888 compatibility frame for exceptional overlay/pause use; normal gameplay presentation reads the BGR565 frame. The
cache is deliberately bounded to 4 pages with LRU replacement to protect the PSP memory budget.

## Verification performed

- Native Release `s32runtime` and `sonic_game_console` targets compile.
- Host-compiler `__PSP__`-conditional Release `s32runtime` and `sonic_game_console` targets compile.
- 40 randomized video scenes produce the same visible-frame hashes as V6. The scenes rewrite video
  RAM between frames and invalidate all cached pages, exercising page rebuild/invalidation as well
  as palette output conversion.
- Three paired 4,000-frame synthetic render benchmarks on the host, using the PSP-conditional path:
  - V6: 1.537, 1.656, 1.575 ms/frame (median 1.575).
  - V7: 1.098, 1.112, 1.096 ms/frame (median 1.098).
  - Same output hash in all runs; median synthetic-render time is about 30% lower.

These are host measurements of the renderer, not PSP hardware results and not a measured game FPS.
A complete EBOOT build and device timing were not available in this environment. V7 keeps the
five-second on-device report so the real layer, mixer, cache hit-rate, and present costs remain
visible on the PSP.
