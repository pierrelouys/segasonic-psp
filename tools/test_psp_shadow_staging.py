#!/usr/bin/env python3
"""Differential model for V18 sparse sprite and shadow atlas staging.

This tests the bookkeeping implemented by ports/sdl2/main.c: each nontransparent
source texel is classified into a sprite-priority group, shadows are stored in a
separate mask atlas, and only positions written in the previous frame are cleared.
"""
from __future__ import annotations

import random

TRANSPARENT = 0xFFFF
SHADOW_FLAG = 0x80000000
POS_MASK = 0x1FFFF


def is_shadow(pixel: int, shadow_mask: int, sprite_bits: int, shadow_pen: int) -> bool:
    return ((~pixel) & shadow_mask) != 0 or (
        (pixel & 0x7FFF) != 0x7FFF
        and (((pixel & sprite_bits) & 0x7FFE) == shadow_pen)
    )


def update(frame, width, height, stride, flips, group_shift, group_mask,
           active_groups, sprite_atlases, shadow_atlases, previous):
    boxes = [None] * 16
    shadow_boxes = [None] * 16
    positions = []
    for packed in previous:
        shadow = bool(packed & SHADOW_FLAG)
        group = (packed >> 17) & 15
        pos = packed & POS_MASK
        (shadow_atlases if shadow else sprite_atlases)[group][pos] = 0

    for y in range(height):
        sy = height - 1 - y if flips & 2 else y
        for x in range(width):
            sx = width - 1 - x if flips & 1 else x
            pixel = frame[sy * stride + sx]
            if pixel == TRANSPARENT:
                continue
            group = (pixel >> group_shift) & group_mask
            if group not in active_groups:
                continue
            shadow = is_shadow(pixel, 0x8000, 0x7FFF, 0x7FFE)
            pos = y * stride + x
            positions.append((group << 17) | pos | (SHADOW_FLAG if shadow else 0))
            atlas = shadow_atlases if shadow else sprite_atlases
            atlas[group][pos] = 0x8000 if shadow else (pixel & 0x7FFF) | 0x8000
            target_boxes = shadow_boxes if shadow else boxes
            b = target_boxes[group]
            target_boxes[group] = (x, y, x, y) if b is None else (
                min(b[0], x), min(b[1], y), max(b[2], x), max(b[3], y)
            )
    return boxes, shadow_boxes, positions


def main():
    rng = random.Random(0x563138)
    stride, height = 416, 224
    for width in (320, 416):
        sprite_atlases = [[0] * (stride * height) for _ in range(16)]
        shadow_atlases = [[0] * (stride * height) for _ in range(16)]
        previous = []
        for frame_no in range(100):
            shift, mask = rng.choice(((14, 0), (14, 1), (13, 3), (12, 7), (11, 15)))
            active = {g for g in range(mask + 1) if rng.random() < 0.8}
            flips = rng.randrange(4)
            frame = [TRANSPARENT] * (stride * height)
            for _ in range(rng.randint(2, 18)):
                cx, cy = rng.randrange(width), rng.randrange(height)
                rx, ry = rng.randint(0, 30), rng.randint(0, 20)
                group = rng.randrange(mask + 1)
                for y in range(max(0, cy - ry), min(height, cy + ry + 1)):
                    for x in range(max(0, cx - rx), min(width, cx + rx + 1)):
                        if rng.random() < 0.15:
                            low = rng.randrange(1 << shift)
                            # Alternate opaque sprite pixels and the two System 32 shadow
                            # encodings: bit-15 clear, and the explicit shadow pen.
                            if rng.random() < 0.25:
                                pixel = (group << shift) | low
                                pixel &= 0x7FFF
                            elif rng.random() < 0.15:
                                pixel = (group << shift) | 0x7FFE
                            else:
                                pixel = 0x8000 | (group << shift) | low
                            frame[y * stride + x] = pixel & 0xFFFF

            got_boxes, got_shadow_boxes, new_positions = update(
                frame, width, height, stride, flips, shift, mask, active,
                sprite_atlases, shadow_atlases, previous
            )

            # Full clear/rebuild reference, independently classify each output pixel.
            ref_sprite = [[0] * (stride * height) for _ in range(16)]
            ref_shadow = [[0] * (stride * height) for _ in range(16)]
            ref_boxes, ref_shadow_boxes = [None] * 16, [None] * 16
            for y in range(height):
                sy = height - 1 - y if flips & 2 else y
                for x in range(width):
                    sx = width - 1 - x if flips & 1 else x
                    pixel = frame[sy * stride + sx]
                    if pixel == TRANSPARENT:
                        continue
                    group = (pixel >> shift) & mask
                    if group not in active:
                        continue
                    shadow = is_shadow(pixel, 0x8000, 0x7FFF, 0x7FFE)
                    atlas = ref_shadow if shadow else ref_sprite
                    atlas[group][y * stride + x] = 0x8000 if shadow else (pixel & 0x7FFF) | 0x8000
                    boxes = ref_shadow_boxes if shadow else ref_boxes
                    b = boxes[group]
                    boxes[group] = (x, y, x, y) if b is None else (
                        min(b[0], x), min(b[1], y), max(b[2], x), max(b[3], y)
                    )
            assert got_boxes == ref_boxes, (width, frame_no, "sprite bounds")
            assert got_shadow_boxes == ref_shadow_boxes, (width, frame_no, "shadow bounds")
            assert sprite_atlases == ref_sprite, (width, frame_no, "sprite atlas")
            assert shadow_atlases == ref_shadow, (width, frame_no, "shadow atlas")
            assert len(new_positions) <= width * height
            previous = new_positions

    # For 5-bit destination channels, source black with source alpha 127/255
    # yields floor(dst*128/255), which equals the reference dst >> 1 for 0..31.
    assert all((value * 128) // 255 == (value >> 1) for value in range(32))
    print("PASS: sprite/shadow atlas updates match full-frame reference on 200 randomized frames")
    print("PASS: alpha-127 black overlay matches the System 32 5-bit floor-half rule")


if __name__ == "__main__":
    main()
