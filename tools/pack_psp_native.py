#!/usr/bin/env python3
"""Pack the four PSP runtime regions, keeping graphics as swizzled PSP GU textures.

program.bin and sound.bin are byte-exact System 32 data regions. tiles.bin is a
fixed table of 16x16 PSM_T4 textures (each padded to 32x16 and GE-swizzled).
sprites.bin is a PSM_T4/PSM_T8 texture table with offsets, dimensions and swizzled
payloads. The runtime reconstructs the emulated chip byte layout on demand.
"""
import shutil
import struct
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT))
import asset_formats  # noqa: E402

TILE_ORDER = asset_formats.TILE_ROW_ORDER
MAGIC = b"S32PSP1\0"
HEADER = struct.Struct("<8sII")
ENTRY = struct.Struct("<IIHHBBHHHII")
TILE_COUNT = 16384


def next_power_of_two(value):
    return 1 << (max(1, value) - 1).bit_length()


def swizzle_psp(linear, row_bytes, height):
    if row_bytes % 16 or height % 8 or len(linear) != row_bytes * height:
        raise ValueError("PSP texture dimensions are not swizzle-block aligned")
    out = bytearray()
    for by in range(0, height, 8):
        for bx in range(0, row_bytes, 16):
            for y in range(8):
                start = (by + y) * row_bytes + bx
                out += linear[start:start + 16]
    return bytes(out)


def psm_t4(rows, width=None, height=None):
    width = width if width is not None else len(rows[0])
    height = height if height is not None else len(rows)
    storage_width = max(32, next_power_of_two(width))
    storage_height = max(8, next_power_of_two(height))
    row_bytes = storage_width // 2
    linear = bytearray(row_bytes * storage_height)
    for y, row in enumerate(rows):
        for x in range(0, width, 2):
            linear[y * row_bytes + x // 2] = (row[x] & 15) | (((row[x + 1] if x + 1 < width else 0) & 15) << 4)
    return swizzle_psp(linear, row_bytes, storage_height), storage_width, storage_height


def psm_t8(rows, width=None, height=None):
    width = width if width is not None else len(rows[0])
    height = height if height is not None else len(rows)
    storage_width = max(16, next_power_of_two(width))
    storage_height = max(8, next_power_of_two(height))
    linear = bytearray(storage_width * storage_height)
    for y, row in enumerate(rows):
        linear[y * storage_width:y * storage_width + width] = bytes(v & 255 for v in row)
    return swizzle_psp(linear, storage_width, storage_height), storage_width, storage_height


def build_tiles(raw, destination):
    expected = TILE_COUNT * 128
    if len(raw) != expected:
        raise ValueError(f"tiles region is {len(raw)} bytes, expected {expected}")
    with destination.open("wb") as out:
        for number in range(TILE_COUNT):
            tile = raw[number * 128:(number + 1) * 128]
            rows = []
            for y in range(16):
                packed = bytes(tile[y * 8 + source] for source in TILE_ORDER)
                rows.append([pen for value in packed for pen in (value >> 4, value & 15)])
            texture, _, _ = psm_t4(rows, 16, 16)
            out.write(texture)


def build_sprites(program, original, destination):
    frames = asset_formats.sprite_frames(program, 0x130000, 6138)
    covered = bytearray(len(original) // 4)
    records = []
    payloads = []

    def add_asset(word, words, width, height, bits, rows):
        texture, sw, sh = psm_t4(rows) if bits == 4 else psm_t8(rows)
        records.append((word, words, width, height, bits, sw, sh, texture))
        payloads.append(texture)

    for frame in frames:
        rows = asset_formats.sprite_pens(original, frame)
        add_asset(frame["word"], frame["words"], frame["width"], frame["height"], frame["bits"], rows)
        covered[frame["word"]:frame["word"] + frame["words"]] = b"\1" * frame["words"]

    word = 0
    while word < len(covered):
        if covered[word] or original[word * 4:word * 4 + 4] == b"\xff\xff\xff\xff":
            word += 1
            continue
        start = word
        while word < len(covered) and not covered[word] and original[word * 4:word * 4 + 4] != b"\xff\xff\xff\xff":
            word += 1
        strip = {"word": start, "width": 8, "height": word - start, "bits": 4}
        rows = asset_formats.sprite_pens(original, strip)
        add_asset(start, word - start, 8, word - start, 4, rows)

    records.sort(key=lambda r: r[0])
    # Reorder payloads with records (the frame order is not necessarily word order).
    table_bytes = len(records) * ENTRY.size
    payload_offset = HEADER.size + table_bytes
    table = bytearray()
    payload = bytearray()
    previous_end = 0
    for rec in records:
        word, words, width, height, bits, sw, sh, texture = rec
        if word < previous_end or words <= 0 or bits not in (4, 8):
            raise ValueError("sprite texture index overlaps or contains an invalid entry")
        previous_end = word + words
        offset = payload_offset + len(payload)
        table += ENTRY.pack(word, words, width, height, bits, 0, sw, sh, 0, offset, len(texture))
        payload += texture
    with destination.open("wb") as out:
        out.write(HEADER.pack(MAGIC, 1, len(records)))
        out.write(table)
        out.write(payload)
    return len(frames), len(records) - len(frames)


def main():
    if len(sys.argv) != 3:
        raise SystemExit("Usage: pack_psp_native.py raw-assets-directory output-assets-directory")
    raw, output = Path(sys.argv[1]), Path(sys.argv[2])
    output.mkdir(parents=True, exist_ok=True)
    for name in ("program.bin", "sound.bin"):
        shutil.copyfile(raw / name, output / name)
    build_tiles((raw / "tiles.bin").read_bytes(), output / "tiles.bin")
    frame_count, strip_count = build_sprites((raw / "program.bin").read_bytes(),
                                              (raw / "sprites.bin").read_bytes(),
                                              output / "sprites.bin")
    print("PSP-native assets:")
    print(f"  program.bin: {(output / 'program.bin').stat().st_size} byte-exact CPU data")
    print(f"  tiles.bin: {(output / 'tiles.bin').stat().st_size} swizzled PSM_T4 tiles")
    print(f"  sound.bin: {(output / 'sound.bin').stat().st_size} byte-exact sound-chip data")
    print(f"  sprites.bin: {(output / 'sprites.bin').stat().st_size} swizzled PSM_T4/T8 textures ({frame_count} frames, {strip_count} strips)")


if __name__ == "__main__":
    main()
