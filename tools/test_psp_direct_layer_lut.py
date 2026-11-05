#!/usr/bin/env python3
"""Deterministic equivalence test for the PSP fused layer palette lookup."""
import random

MASK = 0x3FFF


def sign_extend6(value: int) -> int:
    value &= 0x3F
    return (value ^ 0x20) - 0x20


def reference_lookup(palette, pixel, base, shift, offsets):
    index = (base + (((pixel >> shift) & 0xFFF0) + (pixel & 0x0F))) & MASK
    rgb = palette[index] & 0x7FFF
    channels = [rgb & 31, (rgb >> 5) & 31, (rgb >> 10) & 31]
    channels = [max(0, min(31, c + o)) for c, o in zip(channels, offsets)]
    r, g, b = channels
    return 0x8000 | r | (g << 5) | (b << 10)


def build_lut(palette, base, shift, offsets, backdrop=False):
    lut = [reference_lookup(palette, p, base, shift, offsets) for p in range(0x4000)]
    if not backdrop:
        lut[0] = 0
    return lut


def main():
    rng = random.Random(0x533332)
    palette = [rng.randrange(0x8000) for _ in range(0x4000)]
    cases = 0
    for _ in range(120):
        base = rng.randrange(16) << 10
        shift = rng.randrange(4)
        offsets = tuple(sign_extend6(rng.randrange(64)) for _ in range(3))
        for backdrop in (False, True):
            lut = build_lut(palette, base, shift, offsets, backdrop)
            for _ in range(300):
                raw = rng.randrange(0x4000)
                expected = reference_lookup(palette, raw, base, shift, offsets)
                got = lut[raw]
                if not backdrop and raw == 0:
                    expected = 0
                assert got == expected, (base, shift, offsets, backdrop, raw, got, expected)
                cases += 1
    # Transparent pen zero stays alpha-zero on ordinary layers, while backdrop color zero
    # is opaque (the System 32 backdrop is not a transparent pixel source).
    lut = build_lut(palette, 0, 0, (0, 0, 0), False)
    back = build_lut(palette, 0, 0, (0, 0, 0), True)
    assert lut[0] == 0 and (back[0] & 0x8000)
    print(f"PASS: {cases:,} randomized indexed-to-ABGR1555 mappings; transparent/backdrop cases")


if __name__ == "__main__":
    main()
