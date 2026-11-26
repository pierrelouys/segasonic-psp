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

        # 16 swizzled 512x512 PSM_T4 atlas pages of 16x16 tiles (S32TIL2).
        tile_page0 = bytearray(256 * 512)
        tile_page0[0] = 0x22
        tiles = struct.pack("<8sII", b"S32TIL2\0", 1, 16384) + swizzle(tile_page0, 256, 512)
        tiles += bytes(131072 * 15)
        (assets / "tiles.bin").write_bytes(tiles)

        # One 256x256 PSM_T4 sprite atlas page holding one 8x1 frame at the start of sprite page 2 (chip word 2048).
        linear = bytearray(128 * 256)
        linear[:4] = b"\x44\x44\x44\x44"
        texture = swizzle(linear, 128, 256)
        offset = 64
        header = struct.pack("<8sIIIHH", b"S32PSP2\0", 2, 1, 1, 256, 256)
        page = struct.pack("<IIB3x", offset, len(texture), 4)
        frame = struct.pack("<IIHHBBHHH", 2048, 1, 8, 1, 4, 0, 0, 0, 0)
        table = header + page + frame
        (assets / "sprites.bin").write_bytes(table + bytes(offset - len(table)) + texture)

        executable = Path(temporary) / "test_psp_asset_directory"
        subprocess.run([
            compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-D__PSP__", "-DS32_NO_SPRITE_ARRAY", "-DS32_NO_TILE_ARRAY", f"-I{ROOT / 'runtime/include'}",
            str(ROOT / "tools/test_psp_asset_directory.c"),
            str(ROOT / "runtime/src/game_data.c"),
            str(ROOT / "runtime/src/sprite_pager.c"), "-o", str(executable),
        ], check=True)
        subprocess.run([str(executable), str(assets)], check=True)


if __name__ == "__main__":
    main()
