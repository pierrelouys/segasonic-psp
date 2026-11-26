#!/usr/bin/env python3
"""Round-trip tests for the PSP atlas bundle encoder (tiles.bin S32TIL2, sprites.bin S32PSP2).

The decoders here are the same algorithms as runtime/src/sprite_pager.c's, so a pass says the packer and the loader's
arithmetic agree: tiles and every chip word of the sprite region come back byte for byte.
"""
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
    target = directory / "tiles.bin"
    pack.build_tiles(raw, target)
    bundle = target.read_bytes()
    magic, version, count = struct.unpack_from("<8sII", bundle)
    assert (magic, version, count) == (b"S32TIL2\0", 1, 16384)
    assert len(bundle) == 16 + 16 * 131072          # 2 MiB of pens, no padding
    restored = bytearray(len(raw))
    order = pack.TILE_ORDER
    for page in range(16):
        start = 16 + page * 131072
        linear = unswizzle(bundle[start:start + 131072], 256, 512)
        for slot in range(1024):
            tile = page * 1024 + slot
            column, row = slot % 32, slot // 32
            for y in range(16):
                for pair in range(8):
                    value = linear[(row * 16 + y) * 256 + column * 8 + pair]
                    restored[tile * 128 + y * 8 + order[pair]] = ((value & 15) << 4) | (value >> 4)
    assert restored == raw


def pen(word, row, column, bits):
    return (word * 7 + row * 3 + column * 5 + 1) & ((1 << bits) - 1)


def make_frames():
    # mixed depths, a frame taller than a page (cut in two), one wider than 256 (512-wide pages), and room for strips
    return [
        {"word": 2048, "words": 3 * 40, "width": 24, "height": 40, "bits": 4},
        {"word": 3000, "words": 2 * 30, "width": 8, "height": 30, "bits": 8},
        {"word": 4000, "words": (320 // 4) * 20, "width": 320, "height": 20, "bits": 8},
        {"word": 20000, "words": 4 * 300, "width": 32, "height": 300, "bits": 4},
        {"word": 40000, "words": 1, "width": 8, "height": 1, "bits": 4},
    ]


def decode_sprites(data, original_size):
    magic, version, frames, pages, page_width, page_height = struct.unpack_from("<8sIIIHH", data)
    assert (magic, version) == (b"S32PSP2\0", 2)
    table = pack.HEADER.size
    page_info = [struct.unpack_from("<IIB3x", data, table + i * pack.PAGE_ENTRY.size) for i in range(pages)]
    table += pages * pack.PAGE_ENTRY.size
    linear = []
    for offset, size, bits in page_info:
        assert offset % 64 == 0 and size == page_width * page_height * bits // 8
        linear.append(unswizzle(data[offset:offset + size], page_width * bits // 8, page_height))
    restored = bytearray(b"\xff" * original_size)
    previous_end = 0
    for i in range(frames):
        word, words, width, height, bits, _, page, x0, y0 = struct.unpack_from("<IIHHBBHHH", data,
                                                                               table + i * pack.FRAME_ENTRY.size)
        assert word >= previous_end
        previous_end = word + words
        ppw = 8 if bits == 4 else 4
        assert words == (width // ppw) * height and x0 + width <= page_width and y0 + height <= page_height
        row_bytes = page_width * bits // 8
        for absolute in range(word, word + words):
            rel = absolute - word
            row, column = divmod(rel, width // ppw)
            px, py = x0 + column * ppw, y0 + row
            value = 0
            if bits == 4:
                for p in range(8):
                    packed = linear[page][py * row_bytes + (px + p) // 2]
                    value = (value << 4) | ((packed >> 4) if ((px + p) & 1) else (packed & 15))
            else:
                for p in range(4):
                    value = (value << 8) | linear[page][py * row_bytes + px + p]
            restored[absolute * 4:absolute * 4 + 4] = value.to_bytes(4, "big")
    return restored, pages, page_width


def test_sprites(directory):
    frames = make_frames()
    original = bytearray(b"\xff" * 0x100000)
    for frame in frames:
        rows = [[pen(frame["word"], r, c, frame["bits"]) for c in range(frame["width"])] for r in range(frame["height"])]
        start = frame["word"] * 4
        data = pack.asset_formats.pens_to_words(rows, frame["bits"])
        original[start:start + len(data)] = data
    # words no frame covers: they become 8-wide strips
    strip_word = 60000
    original[strip_word * 4:strip_word * 4 + 8] = bytes.fromhex("0123456789abcdef")

    def fake_pens(image, frame):
        if frame["word"] == strip_word:
            return pack.asset_formats.__dict__["_real_sprite_pens"](image, frame)
        return [[pen(frame["word"], r, c, frame["bits"]) for c in range(frame["width"])] for r in range(frame["height"])]

    real_pens, real_frames = pack.asset_formats.sprite_pens, pack.asset_formats.sprite_frames
    pack.asset_formats.__dict__["_real_sprite_pens"] = real_pens
    try:
        pack.asset_formats.sprite_frames = lambda program, offset, count: frames
        pack.asset_formats.sprite_pens = fake_pens
        target = directory / "sprites.bin"
        frame_count, strips = pack.build_sprites(bytes(0x200000), bytes(original), target)
    finally:
        pack.asset_formats.sprite_pens, pack.asset_formats.sprite_frames = real_pens, real_frames
    assert (frame_count, strips) == (len(frames), 1)
    restored, pages, page_width = decode_sprites(target.read_bytes(), len(original))
    assert page_width == 512 and pages >= 2
    assert restored == original


def main():
    with tempfile.TemporaryDirectory(prefix="segasonic-psp-native-bundle-") as tmp:
        directory = Path(tmp)
        test_tiles(directory)
        test_sprites(directory)
    print("PASS: tile atlas pages and mixed PSM_T4/PSM_T8 sprite atlas pages (incl. cut tall frames) round-trip byte-for-byte")


if __name__ == "__main__":
    main()
