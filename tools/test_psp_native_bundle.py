#!/usr/bin/env python3
"""Round-trip tests for the four-file PSP-native texture bundle encoder."""
import importlib.util
import struct
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("pack_psp_native", ROOT / "tools/pack_psp_native.py")
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


def unswizzle(source, row_bytes, height):
    destination = bytearray(row_bytes * height)
    at = 0
    for by in range(0, height, 8):
        for bx in range(0, row_bytes, 16):
            for y in range(8):
                destination[(by + y) * row_bytes + bx:(by + y) * row_bytes + bx + 16] = source[at:at + 16]
                at += 16
    return destination


def test_tiles(directory):
    raw = bytes((i * 13 + 7) & 255 for i in range(16384 * 128))
    source = directory / "tiles.raw"
    target = directory / "tiles.bin"
    source.write_bytes(raw)
    pack.build_tiles(raw, target)
    bundle = target.read_bytes()
    assert len(bundle) == 16384 * 256
    restored = bytearray(len(raw))
    order = pack.TILE_ORDER
    for tile in range(16384):
        linear = unswizzle(bundle[tile * 256:(tile + 1) * 256], 16, 16)
        for y in range(16):
            for pair in range(8):
                value = linear[y * 16 + pair]
                restored[tile * 128 + y * 8 + order[pair]] = ((value & 15) << 4) | (value >> 4)
    assert restored == raw


def test_sprites(directory):
    frames = [
        {"word": 2048, "words": 1, "width": 8, "height": 1, "bits": 4},
        {"word": 3000, "words": 1, "width": 4, "height": 1, "bits": 8},
    ]
    original = bytearray(b"\xff" * 0x1000000)
    original[2048 * 4:2048 * 4 + 4] = bytes.fromhex("12345678")
    original[3000 * 4:3000 * 4 + 4] = bytes.fromhex("01020304")
    old_frames, old_pens = pack.asset_formats.sprite_frames, pack.asset_formats.sprite_pens
    try:
        pack.asset_formats.sprite_frames = lambda program, offset, count: frames
        pack.asset_formats.sprite_pens = lambda image, frame: (
            [[1, 2, 3, 4, 5, 6, 7, 8]] if frame["bits"] == 4 else [[1, 2, 3, 4]])
        target = directory / "sprites.bin"
        frame_count, strips = pack.build_sprites(bytes(0x200000), bytes(original), target)
    finally:
        pack.asset_formats.sprite_frames, pack.asset_formats.sprite_pens = old_frames, old_pens
    data = target.read_bytes()
    magic, version, count = struct.unpack_from("<8sII", data)
    assert (magic, version, count, frame_count, strips) == (b"S32PSP1\0", 1, 2, 2, 0)
    restored = bytearray(b"\xff" * len(original))
    for i in range(count):
        word, words, width, height, bits, flags, sw, sh, reserved, offset, size = struct.unpack_from(
            "<IIHHBBHHHII", data, 16 + i * 28)
        row_bytes = sw * bits // 8
        linear = unswizzle(data[offset:offset + size], row_bytes, sh)
        pixels_per_word = 8 if bits == 4 else 4
        for y in range(height):
            for x in range(0, width, pixels_per_word):
                value = 0
                if bits == 4:
                    for p in range(8):
                        packed = linear[y * row_bytes + (x + p) // 2]
                        value = (value << 4) | ((packed >> 4) if ((x + p) & 1) else (packed & 15))
                else:
                    for p in range(4):
                        value = (value << 8) | linear[y * row_bytes + x + p]
                absolute = word + y * (width // pixels_per_word) + x // pixels_per_word
                restored[absolute * 4:absolute * 4 + 4] = value.to_bytes(4, "big")
    assert restored == original


def main():
    with tempfile.TemporaryDirectory(prefix="segasonic-psp-native-bundle-") as tmp:
        directory = Path(tmp)
        test_tiles(directory)
        test_sprites(directory)
    print("PASS: bundled PSM_T4 tiles and mixed PSM_T4/PSM_T8 sprite frames round-trip byte-for-byte")


if __name__ == "__main__":
    main()
