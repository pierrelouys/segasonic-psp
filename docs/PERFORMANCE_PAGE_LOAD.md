# Sprite page loads

There is no LZ4 in the sprite path: sprites.bin holds swizzled pages as the GE reads them. What the "page load" time held
is a 128-256 KB read from the memory stick, the end-code mask over every frame of the page, a copy from a staging buffer
into the pool slot, and a cache writeback.

- The read goes straight into the pool slot: the staging copy is gone.
- The page that followed each page last time is read ahead with `sceIoReadAsync` (its own descriptor) into the staging
  buffer. A load that finds its page there waits only for the rest of the read, then copies it. The first visit to a
  sequence still reads synchronously; later visits, and pages evicted and loaded again, are read ahead.
- The sprite page counters now count the GE path's loads and evictions (they read zero before).

# Sound scheduler: no clock reads for calls that do nothing

`s32_board.time_passes` (`on_time_passes` in `runtime/src/sound_cpu.c`) is called on every board event. On most of them the
Z80's clock is already past the board's, so nothing runs; each such call still read the system clock twice for the
timing marks. It now returns before the marks when there is nothing to run (and, while the Z80 is held in reset, marks
only when a timer actually runs out). What runs and when is unchanged.
