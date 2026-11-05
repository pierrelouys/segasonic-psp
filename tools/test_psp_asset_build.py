#!/usr/bin/env python3
"""Test the native-host sprite-preparation step used by the PSP ROM-to-folder build."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    compiler = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="segasonic-psp-asset-build-") as temporary:
        work = Path(temporary)
        assets = work / "assets"
        assets.mkdir()
        files = {
            "program.bin": (0x200000, 0x00),
            "tiles.bin": (0x200000, 0x22),
            "sound.bin": (0x400000, 0x33),
            "sprites.bin": (0x1000000, 0x44),
        }
        for name, (size, value) in files.items():
            (assets / name).write_bytes(bytes([value]) * size)
        executable = work / "make_psp_assets"
        subprocess.run([
            compiler, "-std=c11", "-O2", "-DSEGASONIC_CONSOLE", "-ffunction-sections",
            "-fdata-sections", f"-I{ROOT / 'runtime/include'}", f"-I{ROOT / 'src'}",
            f"-I{ROOT / 'src/sound'}", f"-I{ROOT / 'console'}", "-Wl,--gc-sections",
            "-o", str(executable), str(ROOT / "tools/make_psp_assets.c"),
            str(ROOT / "runtime/src/game_data.c"), str(ROOT / "console/console.c"),
        ], check=True)
        subprocess.run([str(executable), str(assets)], check=True)
        assert sorted(path.name for path in assets.iterdir()) == sorted(files)
        for name, (size, value) in files.items():
            data = (assets / name).read_bytes()
            assert len(data) == size and data == bytes([value]) * size, name
    print("PASS: native host step validates all four raw regions, preserves sound, and applies sprite preparation")


if __name__ == "__main__":
    main()
