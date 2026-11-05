#!/usr/bin/env python3
"""Exercise the production PSP lazy reference-layer allocator and cleanup paths."""
from __future__ import annotations

from pathlib import Path
import subprocess
import tempfile
import os

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "runtime/src/video.c"


def main() -> None:
    source = SOURCE.read_text()
    start = source.index("#ifdef __PSP__\n/* A successful GU frame")
    end = source.index("#endif\n\nstatic const uint16_t transparent_row", start) + len("#endif\n")
    production_helpers = source[start:end]
    harness = r'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __PSP__ 1
#define LAYERS 8
#define HEIGHT 224
#define WIDTH 416
typedef struct { uint16_t *layer_storage[LAYERS]; } video_state;
static video_state video;
static int fail_allocation = -1;
static int allocation_calls;
static void *test_calloc(size_t n, size_t size)
{
    if (fail_allocation >= 0 && allocation_calls++ == fail_allocation)
        return NULL;
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
#define calloc test_calloc
'''+production_helpers+r'''
#undef calloc
int main(void)
{
    assert(ensure_psp_layer_storage((1 << 1) | (1 << 4)));
    assert(video.layer_storage[1] && video.layer_storage[4]);
    assert(!video.layer_storage[0] && !video.layer_storage[2]);
    uint16_t *keep = video.layer_storage[4];
    assert(ensure_psp_layer_storage((1 << 1) | (1 << 4)));
    assert(video.layer_storage[4] == keep);

    /* Changing the active mask frees inactive buffers but preserves active ones. */
    assert(ensure_psp_layer_storage(1 << 4));
    assert(!video.layer_storage[1] && video.layer_storage[4] == keep);

    /* A failed multi-buffer allocation frees only its pending buffers atomically. */
    allocation_calls = 0;
    fail_allocation = 1;
    assert(!ensure_psp_layer_storage((1 << 0) | (1 << 2) | (1 << 4)));
    assert(!video.layer_storage[0] && !video.layer_storage[2]);
    assert(video.layer_storage[4] == keep);
    fail_allocation = -1;

    assert(ensure_psp_layer_storage((1 << 0) | (1 << 2) | (1 << 4)));
    assert(video.layer_storage[0] && video.layer_storage[2] && video.layer_storage[4] == keep);
    release_psp_layer_storage();
    for (int i = 0; i < LAYERS; i++) assert(video.layer_storage[i] == NULL);
    puts("PASS: production lazy PSP layer buffers allocate by active mask, preserve retained buffers, roll back allocation failure, and release cleanly");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="psp-lazy-layers-") as tmp:
        c = Path(tmp) / "test.c"
        exe = Path(tmp) / "test"
        c.write_text(harness)
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            str(c), "-o", str(exe)
        ], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
