#!/usr/bin/env python3
"""Compile and exercise the actual PSP sprite/shadow staging code with fake SDL textures."""
from __future__ import annotations

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "ports/sdl2/main.c"


def extract_between(text: str, start: str, end: str) -> str:
    a = text.index(start)
    b = text.index(end, a)
    return text[a:b]


def main() -> None:
    source = SOURCE.read_text()
    declarations = extract_between(
        source,
        "#ifdef __PSP__\n/* The GU compositor renders",
        "#endif\n#ifndef __PSP__\nstatic SDL_AudioDeviceID audio;\n#endif\n#ifdef __PSP__",
    )
    implementation = extract_between(
        source,
        "#ifdef __PSP__\nstatic int psp_gu_clamp5",
        "#endif\n\n#ifdef __PSP__\n/* A small software-rendered HUD",
    )
    declarations += "#endif\n"
    implementation += "#endif\n"
    test_impl = (ROOT / "tools/psp_gu_sprite_staging_test_impl.c").read_text()
    harness = "\n".join(
        [
            "#define __PSP__ 1",
            "#include <assert.h>",
            "#include <stdbool.h>",
            "#include <stddef.h>",
            "#include <stdint.h>",
            "typedef uint64_t Uint64;",
            "static inline uint64_t SDL_GetPerformanceCounter(void) { return 0; }",
            "#include <stdio.h>",
            "#include <stdlib.h>",
            "#include <string.h>",
            '#include "s32/video.h"',
            '#include "psp_gu_sprite_staging_stubs.h"',
            "static SDL_Renderer *renderer;",
            declarations,
            implementation,
            test_impl,
        ]
    )
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="psp-gu-sprite-test-") as tmp:
        c_file = Path(tmp) / "psp_gu_sprite_staging_test.c"
        executable = Path(tmp) / "psp_gu_sprite_staging_test"
        c_file.write_text(harness)
        subprocess.run(
            [
                cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-function", "-Wno-unused-variable",
                f"-I{ROOT / 'runtime/include'}", f"-I{ROOT / 'tools'}",
                str(c_file), "-o", str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
