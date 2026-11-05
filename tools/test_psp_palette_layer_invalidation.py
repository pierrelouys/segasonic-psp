#!/usr/bin/env python3
"""Compile the production PSP palette dependency predicate and compare it to a brute-force model."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "runtime/src/video.c").read_text()
def extract_function(name):
    start = source.index(f"static {'unsigned' if name == 'gu_layer_pixel_count' else 'bool'} {name}(")
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[start:i + 1]
    raise AssertionError(f"unterminated function: {name}")

functions = "\n".join(extract_function(name) for name in (
    "gu_layer_pixel_count", "gu_palette_mapping_uses_index", "gu_layer_uses_palette_index",
    "gu_sprite_group_uses_palette_index"))
grouping_start = source.index("typedef struct sprite_grouping")
grouping_end = source.index("#ifdef __PSP__\n/* Inactive group LUTs", grouping_start)
grouping_defs = source[grouping_start:grouping_end]

harness = r'''#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum { LAYER_TEXT, LAYER_NBG0, LAYER_NBG1, LAYER_NBG2, LAYER_NBG3,
       LAYER_BITMAP, LAYER_SPRITES, LAYER_BACKDROP, LAYERS };
static uint16_t controls[LAYERS];
static uint16_t group_controls[16];
static uint16_t sprite_control_reg;
static uint16_t mixer_register(uint32_t offset) {
    if (offset == 0x2c) return controls[LAYER_BACKDROP];
    if (offset >= 0x20 && offset <= 0x2a) return controls[(offset - 0x20) / 2];
    if (offset == 0x4c) return sprite_control_reg;
    if (offset < 0x20 && !(offset & 1u)) return group_controls[offset / 2];
    return 0;
}
'''
checks = r'''
int main(void) {
    for (int layer = 0; layer < LAYERS; ++layer) {
        if (layer == LAYER_SPRITES) continue;
        const unsigned raw_count = gu_layer_pixel_count(layer);
        const unsigned expected_count = layer == LAYER_BITMAP ? 0x4000u :
            (layer == LAYER_TEXT ? 0x0800u : 0x2000u);
        if (raw_count != expected_count) return 2;
        for (unsigned shift = 0; shift < 4; ++shift) {
            for (unsigned base_bank = 0; base_bank < 16; ++base_bank) {
                controls[layer] = (uint16_t)((base_bank << 4) | (shift << 8));
                bool expected[0x4000] = { false };
                const unsigned base = (controls[layer] & 0x00f0u) << 6;
                for (unsigned raw = 0; raw < raw_count; ++raw) {
                    const unsigned mapped = (base + ((raw >> shift) & 0xfff0u) +
                        (raw & 0x0fu)) & 0x3fffu;
                    expected[mapped] = true;
                }
                for (unsigned index = 0; index < 0x4000; ++index) {
                    const bool actual = gu_layer_uses_palette_index(layer, index);
                    if (actual != expected[index]) {
                        fprintf(stderr, "layer=%d shift=%u base=%u index=%04x actual=%d expected=%d\n",
                            layer, shift, base_bank, index, actual, expected[index]);
                        return 1;
                    }
                }
            }
        }
    }
    /* Sprite-group raw domains are the low 10..14 bits of a sprite pixel. The
       shared mapping predicate must also preserve their exact palette intervals. */
    const unsigned sprite_counts[] = { 0x400u, 0x800u, 0x1000u, 0x2000u, 0x4000u };
    for (unsigned n = 0; n < sizeof(sprite_counts) / sizeof(sprite_counts[0]); ++n) {
        const unsigned raw_count = sprite_counts[n];
        for (unsigned shift = 0; shift < 4; ++shift) {
            for (unsigned base_bank = 0; base_bank < 16; ++base_bank) {
                const uint16_t control = (uint16_t)((base_bank << 4) | (shift << 8));
                bool expected[0x4000] = { false };
                const unsigned base = (control & 0x00f0u) << 6;
                for (unsigned raw = 0; raw < raw_count; ++raw) {
                    const unsigned mapped = (base + ((raw >> shift) & 0xfff0u) +
                        (raw & 0x0fu)) & 0x3fffu;
                    expected[mapped] = true;
                }
                for (unsigned index = 0; index < 0x4000; ++index)
                    if (gu_palette_mapping_uses_index(control, raw_count - 1u, index) != expected[index])
                        return 3;
            }
        }
    }
    /* A cache retained for an inactive group must be invalidated on any palette
       write, or a later mode switch can resurrect stale colours. Active groups
       retain the exact mapped-range test. */
    for (unsigned mode = 0; mode < 16; ++mode) {
        sprite_control_reg = (uint16_t)mode;
        for (unsigned group = 0; group < 16; ++group) {
            const unsigned register_index = groupings[mode].base | group;
            group_controls[register_index] = (uint16_t)(((group & 15u) << 4) |
                ((group & 3u) << 8));
            for (unsigned palette_index = 0; palette_index < 0x4000; ++palette_index) {
                bool expected;
                if (group > groupings[mode].mask) expected = true;
                else {
                    const uint16_t ctl = ((sprite_control_reg & 3u) != 3u) ?
                        group_controls[register_index] : sprite_control_reg;
                    const unsigned count = 1u << groupings[mode].shift;
                    const unsigned base = (ctl & 0x00f0u) << 6;
                    bool reachable = false;
                    for (unsigned raw = 0; raw < count; ++raw) {
                        const unsigned mapped = (base + ((raw >> ((ctl >> 8) & 3u)) & 0xfff0u) +
                            (raw & 0x0fu)) & 0x3fffu;
                        if (mapped == palette_index) { reachable = true; break; }
                    }
                    expected = reachable;
                }
                if (gu_sprite_group_uses_palette_index(group, sprite_control_reg, palette_index) != expected)
                    return 4;
            }
        }
    }
    puts("PASS: active sprite-group palette intervals are exact; inactive groups are invalidated for safe mode switches");
    puts("PASS: per-layer and per-sprite-group palette intervals exactly cover their source pixels, including wraparound");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    c_file = Path(directory) / "test.c"
    exe = Path(directory) / "test"
    c_file.write_text(harness + "\n" + grouping_defs + "\n" + functions + "\n" + checks)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c_file), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
