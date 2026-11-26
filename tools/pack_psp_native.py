#!/usr/bin/env python3
"""Pack the four PSP runtime regions; graphics become swizzled GU texture ATLASES.

program.bin and sound.bin are byte-exact System 32 data regions.

tiles.bin (S32TIL2): a 16-byte header, then 16 pages of 512x512 PSM_T4 (128 KiB each, GE-swizzled), 1024 tiles of
16x16 to a page, tile n at page n // 1024, column (n % 1024) % 32, row (n % 1024) // 32. No padding: 2 MiB of pens.

sprites.bin (S32PSP2): a header, a page table, a frame table and the pages. A page is a 256x256 (512x256 when a frame
is wider) PSM_T4 or PSM_T8 atlas, GE-swizzled, 64-byte aligned in the file. Frames are placed in chip-address order,
so frames that are neighbours in the sprite chip's memory are neighbours in an atlas page. A frame is one record:
chip word, words, width, height, bits, page, x, y; frames taller than a page are cut into row ranges (each a record
with its own word offset). The runtime draws from the pages (or restores the chip's byte layout from them).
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
TILE_MAGIC = b"S32TIL2\0"
TILE_HEADER = struct.Struct("<8sII")          # magic, version, tile count
TILE_PAGE_WIDTH = TILE_PAGE_HEIGHT = 512      # in pixels: 32 x 32 tiles
TILES_PER_PAGE = 1024
TILE_PAGE_BYTES = TILE_PAGE_WIDTH * TILE_PAGE_HEIGHT // 2
TILE_COUNT = 16384

MAGIC = b"S32PSP2\0"
HEADER = struct.Struct("<8sIIIHH")            # magic, version, frames, pages, page width, page height
PAGE_ENTRY = struct.Struct("<IIB3x")          # file offset, size, bits
FRAME_ENTRY = struct.Struct("<IIHHBBHHH")     # word, words, width, height, bits, 0, page, x, y
SPRITE_PAGE_HEIGHT = 256
MAX_TEXTURE = 512
ALIGN = 64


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


def build_tiles(raw, destination):
    expected = TILE_COUNT * 128
    if len(raw) != expected:
        raise ValueError(f"tiles region is {len(raw)} bytes, expected {expected}")
    row_bytes = TILE_PAGE_WIDTH // 2
    with destination.open("wb") as out:
        out.write(TILE_HEADER.pack(TILE_MAGIC, 1, TILE_COUNT))
        for page in range(TILE_COUNT // TILES_PER_PAGE):
            linear = bytearray(TILE_PAGE_BYTES)
            for slot in range(TILES_PER_PAGE):
                number = page * TILES_PER_PAGE + slot
                tile = raw[number * 128:(number + 1) * 128]
                column, row = slot % 32, slot // 32
                for y in range(16):
                    packed = bytes(tile[y * 8 + source] for source in TILE_ORDER)
                    pens = [pen for value in packed for pen in (value >> 4, value & 15)]
                    at = (row * 16 + y) * row_bytes + column * 8
                    for x in range(0, 16, 2):
                        linear[at + x // 2] = (pens[x] & 15) | ((pens[x + 1] & 15) << 4)
            out.write(swizzle_psp(bytes(linear), row_bytes, TILE_PAGE_HEIGHT))


def split_frame(frame, page_height):
    """The frame, or its row ranges when it is taller than a page (each with its own chip word)"""
    per_row = frame["width"] // (8 if frame["bits"] == 4 else 4)
    pieces = []
    for first in range(0, frame["height"], page_height):
        rows = min(page_height, frame["height"] - first)
        pieces.append({"word": frame["word"] + first * per_row, "words": rows * per_row,
                       "width": frame["width"], "height": rows, "bits": frame["bits"], "first": first})
    return pieces


def build_sprites(program, original, destination):
    frames = asset_formats.sprite_frames(program, 0x130000, 6138)
    covered = bytearray(len(original) // 4)
    sources = []        # (frame, rows of pens)
    for frame in frames:
        sources.append((frame, asset_formats.sprite_pens(original, frame)))
        covered[frame["word"]:frame["word"] + frame["words"]] = b"\1" * frame["words"]
    word = 0
    strips = 0
    while word < len(covered):
        if covered[word] or original[word * 4:word * 4 + 4] == b"\xff\xff\xff\xff":
            word += 1
            continue
        start = word
        while word < len(covered) and not covered[word] and original[word * 4:word * 4 + 4] != b"\xff\xff\xff\xff":
            word += 1
        strip = {"word": start, "words": word - start, "width": 8, "height": word - start, "bits": 4}
        sources.append((strip, asset_formats.sprite_pens(original, strip)))
        strips += 1
    sources.sort(key=lambda item: item[0]["word"])

    widest = max(frame["width"] for frame, _ in sources)
    if widest > MAX_TEXTURE:
        raise ValueError(f"a sprite frame is {widest} pixels wide: wider than a PSP texture")
    page_width = 256 if widest <= 256 else 512
    page_height = SPRITE_PAGE_HEIGHT

    pages = []          # [bits, bytearray of pens]
    state = {4: None, 8: None}   # bits -> [page index, x, y, shelf height]
    records = []

    def new_page(bits):
        pages.append([bits, bytearray(page_width * page_height)])
        state[bits] = [len(pages) - 1, 0, 0, 0]

    previous_end = 0
    for frame, rows in sources:
        if frame["word"] < previous_end or frame["words"] <= 0 or frame["bits"] not in (4, 8):
            raise ValueError("sprite frames overlap or contain an invalid entry")
        previous_end = frame["word"] + frame["words"]
        for piece in split_frame(frame, page_height):
            bits, width, height = piece["bits"], piece["width"], piece["height"]
            cursor = state[bits]
            if cursor is None:
                new_page(bits)
                cursor = state[bits]
            if cursor[1] + width > page_width:               # next shelf
                cursor[2] += cursor[3]
                cursor[1] = 0
                cursor[3] = 0
            if cursor[2] + height > page_height:             # next page
                new_page(bits)
                cursor = state[bits]
            index, x, y = cursor[0], cursor[1], cursor[2]
            pens = pages[index][1]
            for row in range(height):
                line = rows[piece["first"] + row]
                at = (y + row) * page_width + x
                pens[at:at + width] = bytes(value & 255 for value in line)
            cursor[1] += width
            cursor[3] = max(cursor[3], height)
            records.append((piece["word"], piece["words"], width, height, bits, index, x, y))

    payloads = []
    for bits, pens in pages:
        if bits == 4:
            row_bytes = page_width // 2
            linear = bytearray(row_bytes * page_height)
            for y in range(page_height):
                base = y * page_width
                for x in range(0, page_width, 2):
                    linear[y * row_bytes + x // 2] = (pens[base + x] & 15) | ((pens[base + x + 1] & 15) << 4)
        else:
            row_bytes = page_width
            linear = bytearray(pens)
        payloads.append((bits, swizzle_psp(bytes(linear), row_bytes, page_height)))

    table_end = HEADER.size + len(payloads) * PAGE_ENTRY.size + len(records) * FRAME_ENTRY.size
    offset = (table_end + ALIGN - 1) // ALIGN * ALIGN
    page_table = bytearray()
    offsets = []
    for bits, data in payloads:
        offsets.append(offset)
        page_table += PAGE_ENTRY.pack(offset, len(data), bits)
        offset = (offset + len(data) + ALIGN - 1) // ALIGN * ALIGN
    frame_table = bytearray()
    for word, words, width, height, bits, index, x, y in records:
        frame_table += FRAME_ENTRY.pack(word, words, width, height, bits, 0, index, x, y)
    with destination.open("wb") as out:
        out.write(HEADER.pack(MAGIC, 2, len(records), len(payloads), page_width, page_height))
        out.write(page_table)
        out.write(frame_table)
        for (bits, data), at in zip(payloads, offsets):
            out.write(b"\0" * (at - out.tell()))
            out.write(data)
    return len(frames), strips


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
    print(f"  tiles.bin: {(output / 'tiles.bin').stat().st_size} bytes, 512x512 swizzled PSM_T4 atlas pages")
    print(f"  sound.bin: {(output / 'sound.bin').stat().st_size} byte-exact sound-chip data")
    print(f"  sprites.bin: {(output / 'sprites.bin').stat().st_size} swizzled PSM_T4/T8 atlas pages ({frame_count} frames, {strip_count} strips)")


if __name__ == "__main__":
    main()
