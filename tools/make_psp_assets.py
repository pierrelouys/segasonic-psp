#!/usr/bin/env python3
"""Build the PSP's four raw System 32 regions directly from the user's ROM set."""
import json
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT))
import asset_formats  # noqa: E402
import data_formats  # noqa: E402
import extract_assets  # noqa: E402
import sonic_rom  # noqa: E402


def rebuild_sprite_assets(program, original):
    """Reproduce the V28 sprite asset rebuild in memory, without PNG/JSON extraction intermediates."""
    frames = asset_formats.sprite_frames(program, 0x130000, 6138)
    by_number = {frame["number"]: frame for frame in frames}
    sheets, where = asset_formats.load_sprite_sheets(ROOT / "sprite_sheets.txt", list(by_number))
    missing = sorted(set(by_number) - set(where))
    if missing:
        raise SystemExit("sprite_sheets.txt omits frames: " + ", ".join(f"{number:04X}" for number in missing[:12]))
    image = bytearray(b"\xff" * len(original))
    covered = bytearray(len(original) // 4)
    for sheet in sheets.values():
        for number in sheet["frames"]:
            frame = by_number[number]
            rows = asset_formats.sprite_pens(original, frame)
            data = asset_formats.pens_to_words(rows, frame["bits"])
            start = frame["word"] * 4
            image[start:start + len(data)] = data
            covered[frame["word"]:frame["word"] + frame["words"]] = b"\x01" * frame["words"]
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
        image[start * 4:word * 4] = asset_formats.pens_to_words(rows, 4)
    return image


def main():
    if len(sys.argv) != 3:
        raise SystemExit("Usage: make_psp_assets.py ROM_SET assets-directory")
    source, output = sys.argv[1], Path(sys.argv[2])
    rom, report = sonic_rom.identify_set(source)
    missing = [line for line in report if line.startswith("MISSING ")]
    if missing:
        raise SystemExit("The 'sonic' ROM set is incomplete. Missing: "
                         + ", ".join(line.split(maxsplit=1)[1] for line in missing))
    ignored = sum(line.startswith("-- ") for line in report)
    manifest = extract_assets.load_manifest()
    regions = {
        "program": bytearray(sonic_rom.build_program(rom)),
        "tiles": bytearray(sonic_rom.build_tiles(rom)),
        "sprites": bytearray(sonic_rom.build_sprites(rom)),
        "sound": bytearray(sonic_rom.build_sound(rom)),
    }

    # The C port replaces both ROM programs. Match the ordinary V28 asset image: retain only
    # program/sound data and explicit read-as-data exceptions, leaving executable bytes zeroed.
    for asset in manifest["assets"]:
        if asset["type"] == "program_data":
            start = asset["offset"]
            end = start + asset["size"]
            reads = extract_assets.read_as_data(asset)
            code = data_formats.v60_code(bytes(regions["program"]), ROOT / "symbols.txt", start, end)
            for low, high in extract_assets.without(code, reads):
                regions["program"][low:high] = b"\0" * (high - low)
            for low, high in asset.get("mirrors", ()):
                low, high = int(low, 0), int(high, 0)
                regions["program"][low:high] = b"\0" * (high - low)
        elif asset["type"] == "sound_data":
            start = asset["offset"]
            chip = bytes(regions["sound"][start:start + asset["size"]])
            for low, high in data_formats.z80_code(chip, ROOT / asset["symbols"]):
                regions["sound"][start + low:start + high] = b"\0" * (high - low)

    regions["sprites"] = rebuild_sprite_assets(bytes(regions["program"]), bytes(regions["sprites"]))

    output.mkdir(parents=True, exist_ok=True)
    files = (
        ("program.bin", regions["program"]),
        ("tiles.bin", regions["tiles"]),
        ("sound.bin", regions["sound"]),
        ("sprites.bin", regions["sprites"]),
    )
    for name, data in files:
        (output / name).write_bytes(data)
    print(f"ROM set: {len(rom)} required chips verified; {ignored} unrelated files ignored")
    for name, data in files:
        print(f"  {name}: {len(data)} bytes")


if __name__ == "__main__":
    main()
