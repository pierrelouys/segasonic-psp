# PSP renderer rewrite — Sprint 1: command and ownership foundation

## Ownership decision

The PSP application continues to use SDL's PSP renderer as the **only owner** of the GU context, display list, target switching and presentation. This archive links SDL2 from `$PSPDEV/psp/lib` and does not contain the SDL PSP renderer implementation. There is no source-level hook here that can safely append raw `sceGu*` commands to SDL's active list. Initializing another GU context from `ports/sdl2/main.c` would create competing ownership of the same display hardware and is intentionally not done.

The new renderer-neutral API lives in `ports/psp/renderer_queue.h` and `.c`. It has no SDL or PSPSDK includes, so its command validation and queue behaviour can be built and tested with an ordinary host C compiler. Its backend vtable owns a complete `begin` / ordered `submit` / `end` frame. `ports/sdl2/main.c` supplies the first adapter: it binds and clears the SDL render target, executes queued textured rectangles through `SDL_RenderCopy`, then unbinds the target. This keeps submission inside the already-selected PSP SDL renderer. The adapter accepts only external SDL textures and the existing opaque/alpha-modulated rectangle operations; it rejects native-only flip/transparency/blend modes instead of silently approximating them. It proves the command-to-textured-rectangle path without pretending that this sprint has replaced SDL's backend or added raw `sceGuDrawArray` calls.

## Command contract

Each command carries:

- An opaque texture handle, with optional direct pixel pointer, data size, logical dimensions, padded storage dimensions, pixel format and swizzle flag.
- Source UV rectangle and destination rectangle.
- Optional clip rectangle, X/Y flips and transparent-zero flags.
- Palette pointer, entry count, base, shift, mask and generation/epoch.
- Priority, alpha and blend mode.

Commands are submitted in insertion order. That order is the mixer's existing bottom-to-top ordering; the queue deliberately does not sort commands by texture because that could change visual priority. Adjacent commands with compatible texture, palette, priority and raster state are counted as a potential batch. The backend may later turn those runs into fewer GU state changes and draw calls.

The queue is a fixed array of 64 entries. The existing compositor accepts at most 24 surfaces, and a sprite surface may produce one sprite rectangle plus one shadow rectangle; therefore the current worst-case submission count is bounded by 48. The queue performs no per-frame allocation. This is deliberately a frame-level surface queue, not a per-tile queue: Sprint 3 must use a preallocated geometry/vertex arena and submit multi-quad batches (or add a dedicated geometry-batch command), rather than trying to enqueue every visible tile into these 64 entries. A failed backend submission leaves the command list intact for diagnosis/fallback, but does not roll back commands already accepted by a backend.

The texture descriptor already represents native PSM_T4 and PSM_T8 resources and requires a CLUT for those formats. Native descriptors are checked for valid logical/storage geometry, 512x512 maximum dimensions, source bounds and sufficient backing bytes. The current SDL adapter marks its already-created textures as external resources; direct indexed-texture binding and CLUT loads are intentionally for later sprints.

## Integration in this sprint

`psp_gu_compose()` now queues its layer, sprite and shadow rectangle copies and flushes them through one SDL adapter callback. The existing GE submission timing counter includes both descriptor construction and the backend flush, preserving a comparable interval to the former inline SDL-copy sequence. It retains the same render-target clear, ordered surfaces, alpha values and error fallback. Non-opaque alpha modulation is restored to 255 after its copy, matching the previous compositor behaviour and preventing state leaking between commands. The queue also exposes counts for commands, potential batches, texture changes, palette changes, rejections, begin/submit/end failures and high-water occupancy; the PSP diagnostic interval prints these counters. Host lifecycle tests prove that `end` runs after a successful `begin`, including a submission failure, and that the queue is retained after a failed frame for the caller's reference-renderer fallback.

This is a foundation, not a performance claim. The CPU still rasterizes tilemaps and sprites and the compositor still prepares/updates SDL textures. This sprint should not be expected to improve FPS. Sprint 2 will add native texture ownership/acquisition; later sprints can add a backend that calls GU directly once the SDL ownership question is resolved by vendoring/patching the exact SDL PSP renderer or replacing SDL's PSP video renderer completely.

## Host validation

Run:

```sh
tests/test_psp_renderer_queue.sh
```

The test checks invalid descriptors and flags, external SDL-resource commands, indexed texture/CLUT requirements, native backing-size and source-bound checks, insertion/priority ordering, adjacent-state batching statistics, PSM_T4/T8 CLUT bounds, palette epoch changes, backend begin/end cleanup, retained commands after submission failure, and fixed-capacity overflow/reset. The queue also passed GCC `-fanalyzer`, Clang strict warning checks, and AddressSanitizer/UndefinedBehaviorSanitizer. The existing PSP audio regression script passes as well.

A small mock-SDL harness compiled and exercised the extracted adapter callbacks, including bind/clear, alpha modulation/copy/reset, unbind and cleanup after a failed copy; this is not a substitute for compiling the full frontend against the actual SDL PSP headers. A PSPDEV build and hardware validation are not possible in this environment: `$PSPDEV` is unset and neither `psp-gcc` nor the PSP SDK tools are installed. The full `main.c`/PSP executable therefore remains unbuilt and unvalidated here.
