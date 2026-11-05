#!/usr/bin/env python3
"""Exercise the production PSP bundle loader with four synthetic PSP-native files."""
import os
import struct
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def swizzle(data, row_bytes, height):
    out = bytearray()
    for by in range(0, height, 8):
        for bx in range(0, row_bytes, 16):
            for y in range(8):
                out += data[(by + y) * row_bytes + bx:(by + y) * row_bytes + bx + 16]
    return bytes(out)


def main():
    compiler = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="segasonic-psp-bundle-") as temporary:
        assets = Path(temporary) / "assets"
        assets.mkdir()
        program = bytearray(0x200000)
        program[:0x20000] = bytes([0x11]) * 0x20000
        (assets / "program.bin").write_bytes(program)
        sound = bytearray([0x33]) * 0x400000
        (assets / "sound.bin").write_bytes(sound)

        # 16,384 fixed-size 32x16 PSM_T4 swizzled tile textures.
        tiles = bytearray(16384 * 256)
        tile0 = bytearray(16 * 16)
        tile0[0] = 0x22
        tiles[:256] = swizzle(tile0, 16, 16)
        (assets / "tiles.bin").write_bytes(tiles)

        # One 8x1 PSM_T4 sprite frame at the start of sprite page 2.
        linear = bytearray(16 * 8)
        linear[:4] = b"\x44\x44\x44\x44"
        texture = swizzle(linear, 16, 8)
        header = struct.pack("<8sII", b"S32PSP1\0", 1, 1)
        entry = struct.pack("<IIHHBBHHHII", 2048, 1, 8, 1, 4, 0, 32, 8, 0, 44, len(texture))
        (assets / "sprites.bin").write_bytes(header + entry + texture)

        executable = Path(temporary) / "test_psp_asset_directory"
        subprocess.run([
            compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-D__PSP__", "-DS32_NO_SPRITE_ARRAY", f"-I{ROOT / 'runtime/include'}",
            str(ROOT / "tools/test_psp_asset_directory.c"),
            str(ROOT / "runtime/src/game_data.c"),
            str(ROOT / "runtime/src/sprite_pager.c"), "-o", str(executable),
        ], check=True)
        subprocess.run([str(executable), str(assets)], check=True)


if __name__ == "__main__":
    main()
