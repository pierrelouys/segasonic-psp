# PSP mixer performance candidate (v4)

This build is based on the untouched `segasonic-port-1.2.2-psp-v1` source. It changes only
`runtime/src/video.c` and leaves the PSP frontend, automatic picture scheduler, resolution,
audio configuration, game logic, and presentation path unchanged.

## Change

The mixer now has a dedicated path for the exact transparent sprite sentinel (`0xFFFF`).
That value contributes neither a sprite color nor a shadow. The original code nevertheless
extracted its sprite group and entered the sprite-aware layer search for every pixel. The new
path uses the already-sorted non-sprite layer order for transparent pixels, avoiding sprite
priority/group and shadow tests. Rows with different empty-layer masks still rebuild the
corresponding non-sprite order, and the blend-below lookup uses the same path when the sprite
pixel is transparent. Non-transparent pixels, including `0x7FFF` shadow-related values, retain
the original mixer logic.

No frame skipping was added or forced. The original automatic picture-period policy is
unchanged; it may continue to choose a picture period greater than one if the PSP cannot yet
render every picture within its frame budget.

## Checks

- Native Release `s32runtime` build: passed.
- Host compiler build with `__PSP__` defined, `s32runtime` target: passed.
- Randomized mixer equivalence: 160 frames with varying layer priorities, sprite grouping,
  blend registers, color offsets, shadow settings and moving sprite positions; all frame hashes
  match the untouched original.
- Synthetic 600-frame host render benchmark, five alternating paired runs: median total render
  time was 2.576 ms/frame for the original and 1.924 ms/frame for this candidate (25.3% lower).
  Both variants produced the same final frame hash.

The benchmark is a host-side synthetic scene. It is not a PSP hardware measurement, and this
candidate must still be measured on the PSP in the same gameplay scene as the user's baseline.
