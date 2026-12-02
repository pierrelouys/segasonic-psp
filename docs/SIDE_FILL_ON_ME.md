# Wide side cells on the Media Engine

The console's search for the wide picture's hidden side cells (console/console.c, formerly `fill_sides`) now runs on the
ME as runtime/src/side_fill.c, beside the FM, PCM and mix jobs in runtime/src/fm_me.c.

- Each wide frame the CPU snapshots what the search reads (`side_fill_post`): the layers' geometry, the tilemap pages
  (a copy of at most 16 video RAM pages), a bit per tile that draws nothing, and the stage's camera path points.
  It posts the job (`s32_side_fill_begin` / `_commit`) and never waits.
- The ME finds the cells (integer only: the camera path test is done on fractions, the same answer as the doubles)
  and keeps its own memo and per-layer replay cache, as the CPU did.
- The frame draws the cells of the job before (`side_fill_apply`): one frame late. A job is skipped when the ME still
  has two undone; the last result stays in use.
- Not wide: no job, no cells (they are outside the picture). The non-PSP build keeps the console's own search.
