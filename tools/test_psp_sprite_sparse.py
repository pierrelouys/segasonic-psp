#!/usr/bin/env python3
"""Differential model for the PSP GU sparse sprite texture update algorithm."""
import random

TRANSPARENT = 0xFFFF


def reference(frame, width, height, stride, flips, group_shift, group_mask, active):
    textures = [[0] * (stride * height) for _ in range(16)]
    boxes = [None] * 16
    for y in range(height):
        sy = height - 1 - y if flips & 2 else y
        for x in range(width):
            sx = width - 1 - x if flips & 1 else x
            p = frame[sy * stride + sx]
            if p == TRANSPARENT:
                continue
            g = (p >> group_shift) & group_mask
            if g not in active:
                continue
            textures[g][y * stride + x] = p
            b = boxes[g]
            boxes[g] = (x, y, x, y) if b is None else (
                min(b[0], x), min(b[1], y), max(b[2], x), max(b[3], y))
    return textures, boxes


def sparse_update(frame, width, height, stride, flips, group_shift, group_mask,
                  active, textures, previous_positions):
    boxes = [None] * 16
    counts = [0] * 16
    for y in range(height):
        sy = height - 1 - y if flips & 2 else y
        for x in range(width):
            sx = width - 1 - x if flips & 1 else x
            p = frame[sy * stride + sx]
            if p == TRANSPARENT:
                continue
            g = (p >> group_shift) & group_mask
            if g not in active:
                continue
            counts[g] += 1
            b = boxes[g]
            boxes[g] = (x, y, x, y) if b is None else (
                min(b[0], x), min(b[1], y), max(b[2], x), max(b[3], y))
    # Clear only positions written by the preceding frame.
    for g, positions in enumerate(previous_positions):
        for pos in positions:
            textures[g][pos] = 0
    positions = [[] for _ in range(16)]
    for y in range(height):
        sy = height - 1 - y if flips & 2 else y
        for x in range(width):
            sx = width - 1 - x if flips & 1 else x
            p = frame[sy * stride + sx]
            if p == TRANSPARENT:
                continue
            g = (p >> group_shift) & group_mask
            if g not in active:
                continue
            pos = y * stride + x
            positions[g].append(pos)
            textures[g][pos] = p
    assert [len(x) for x in positions] == counts
    return boxes, positions


def main():
    rng = random.Random(0x533332)
    for width in (320, 416):
        height = 224
        stride = 416
        textures = [[0] * (stride * height) for _ in range(16)]
        prev = [[] for _ in range(16)]
        for frame_no in range(80):
            group_shift, group_mask = rng.choice(((14, 0), (14, 1), (13, 3), (12, 7),
                                                  (11, 15), (14, 1), (13, 3), (12, 7)))
            active = {g for g in range(group_mask + 1) if rng.random() < 0.7}
            flips = rng.randrange(4)
            frame = [TRANSPARENT] * (stride * height)
            # Vary sparsity and clustering, including large shared bounding boxes.
            blobs = rng.randint(1, 12)
            for _ in range(blobs):
                cx, cy = rng.randrange(width), rng.randrange(height)
                rx, ry = rng.randint(0, width // 3), rng.randint(0, height // 3)
                group = rng.randrange(group_mask + 1)
                for y in range(max(0, cy - ry), min(height, cy + ry + 1)):
                    for x in range(max(0, cx - rx), min(width, cx + rx + 1)):
                        if rng.random() < 0.08:
                            # Make group extraction exact for selected shift/mask.
                            low = rng.randrange(1 << group_shift)
                            frame[y * stride + x] = (group << group_shift) | low
            ref_tex, ref_boxes = reference(frame, width, height, stride, flips,
                                           group_shift, group_mask, active)
            got_boxes, prev = sparse_update(frame, width, height, stride, flips,
                                            group_shift, group_mask, active,
                                            textures, prev)
            assert got_boxes == ref_boxes, (width, frame_no, got_boxes, ref_boxes)
            assert textures == ref_tex, (width, frame_no, "texture mismatch")
    print("PASS: sparse sprite group updates match full bounding-rectangle reference on 160 randomized frames")


if __name__ == "__main__":
    main()
