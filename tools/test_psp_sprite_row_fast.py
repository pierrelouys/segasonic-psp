#!/usr/bin/env python3
"""Differentially test the production PSP sprite-row fast path against the old per-pixel renderer."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "runtime/src/video.c").read_text()

def extract_function(signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[start:i + 1]
    raise AssertionError(f"unterminated function: {signature}")

put_pixel = extract_function("static void put_sprite_pixel(")
draw_row = extract_function("static void draw_sprite_row(")

harness = r'''#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct area { int left, right, top, bottom; } area;
typedef struct sprite_drawing {
    uint16_t *row;
    const area *inside;
    const area *outside;
    bool outside_row, indirect, shadow, bits8;
    int color, transparent_bits;
    uint16_t table[16];
} sprite_drawing;
typedef struct { int index; } sprite_graphics_reader;
static uint32_t words[1024];
static int random_state = 0x4157;
static unsigned rnd(void) { random_state = random_state * 1103515245 + 12345; return (unsigned)random_state; }
static void sprite_graphics_reader_init(sprite_graphics_reader *r, bool from_ram, uint32_t bank, uint32_t address) {
    (void)from_ram; (void)bank; (void)address; r->index = 0;
}
static uint32_t sprite_graphics_next(sprite_graphics_reader *r) { return words[(unsigned)r->index++ % 1024u]; }
'''

reference = r'''
static void reference_draw_sprite_row(const sprite_drawing *sprite, int x, int x_end,
    int x_delta, int x_zoom, int end_pen)
{
    const int bits = sprite->bits8 ? 8 : 4;
    const int pens = 32 / bits;
    const int pen_mask = (1 << bits) - 1;
    int accumulator = 0;
    int wi = 0;
    while (x != x_end) {
        const uint32_t word = words[wi++ % 1024];
        int pen = 0;
        for (int index = 0; index < pens; ++index) {
            const int skipped_pen = (index == 0 || index == pens - 1) ? end_pen : 0;
            pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
            while (accumulator < 0x10000 && x != x_end) {
                put_sprite_pixel(sprite, x, pen, skipped_pen);
                x += x_delta;
                accumulator += x_zoom;
            }
            accumulator -= 0x10000;
        }
        if (end_pen != 0 && pen == pen_mask) break;
    }
}
int main(void) {
    uint16_t fast[512], ref[512];
    /* Exercise the exact-scale direct-palette specialization densely: both bit
       depths, both directions, clipping, shadows, and both end-code modes. */
    for (int test = 0; test < 20000; ++test) {
        area inside = { 40 + (int)(rnd() % 80), 300 + (int)(rnd() % 100), 0, 0 };
        area outside = { 0, -1, 0, -1 };
        sprite_drawing a, b;
        memset(&a, 0, sizeof(a)); memset(&b, 0, sizeof(b));
        a.bits8 = (rnd() & 1) != 0;
        a.shadow = (rnd() & 1) != 0;
        a.outside_row = false;
        a.indirect = (rnd() & 1) != 0;
        a.color = 0x8000 | (int)(rnd() & 0x7ff0);
        a.transparent_bits = (int)(rnd() & 0x7fff);
        for (int t=0; t<16; ++t) a.table[t] = (uint16_t)rnd();
        a.inside = &inside; a.outside = &outside;
        b = a;
        for (int i=0; i<512; ++i) fast[i] = ref[i] = (uint16_t)rnd();
        a.row=fast; b.row=ref;
        const int delta = (rnd() & 1) ? 1 : -1;
        const int x = delta > 0 ? (int)(rnd() % 140) : 260 + (int)(rnd() % 140);
        const int width = 1 + (int)(rnd() % 180);
        int x_end = x + delta * width;
        if (delta > 0 && x_end > inside.right) x_end = inside.right + 1;
        if (delta < 0 && x_end < inside.left) x_end = inside.left - 1;
        if (x == x_end) continue;
        const int end_pen = (rnd() & 1) ? 0 : (a.bits8 ? 0xff : 0x0f);
        for (int w=0; w<1024; ++w) words[w] = rnd();
        draw_sprite_row(&a, false, 0, 0, x, x_end, delta, 0x10000, end_pen);
        reference_draw_sprite_row(&b, x, x_end, delta, 0x10000, end_pen);
        if (memcmp(fast, ref, sizeof(fast)) != 0) {
            fprintf(stderr, "unity sprite mismatch at case %d (bits8=%d indirect=%d shadow=%d delta=%d x=%d end=%d end_pen=%d)\n",
                test, a.bits8, a.indirect, a.shadow, delta, x, x_end, end_pen);
            return 1;
        }
    }
    for (int test = 0; test < 50000; ++test) {
        area inside = { 10 + (int)(rnd() % 120), 380 + (int)(rnd() % 120), 0, 0 };
        area outside = { (int)(rnd() % 400), 100 + (int)(rnd() % 412), 0, 0 };
        if (outside.left > outside.right) { int t=outside.left; outside.left=outside.right; outside.right=t; }
        sprite_drawing a, b;
        memset(&a, 0, sizeof(a)); memset(&b, 0, sizeof(b));
        a.bits8 = (rnd() & 1) != 0;
        a.indirect = (rnd() & 1) != 0;
        a.shadow = (rnd() & 1) != 0;
        a.outside_row = (rnd() & 1) != 0;
        a.color = 0x8000 | (int)(rnd() & 0x7ff0);
        a.transparent_bits = (int)(rnd() & 0x7fff);
        a.inside = &inside; a.outside = &outside;
        for (int i=0; i<16; ++i) a.table[i] = (uint16_t)rnd();
        b = a;
        for (int i=0; i<512; ++i) fast[i] = ref[i] = (uint16_t)rnd();
        a.row=fast; b.row=ref;
        const int delta = (rnd() & 1) ? 1 : -1;
        int x = 20 + (int)(rnd() % 460);
        const int width = 1 + (int)(rnd() % 450);
        int x_end = x + delta * width;
        /* Match the clipping performed by draw_sprite() before entering this helper. */
        if (delta > 0 && x_end > inside.right) x_end = inside.right + 1;
        if (delta < 0 && x_end < inside.left) x_end = inside.left - 1;
        if (x == x_end) continue;
        const int x_zoom = 5000 + (int)(rnd() % 125000);
        const int end_pen = (rnd() & 1) ? 0 : (a.bits8 ? 0xff : 0x0f);
        for (int w=0; w<1024; ++w) words[w] = rnd();
        draw_sprite_row(&a, false, 0, 0, x, x_end, delta, x_zoom, end_pen);
        reference_draw_sprite_row(&b, x, x_end, delta, x_zoom, end_pen);
        if (memcmp(fast, ref, sizeof(fast)) != 0) {
            fprintf(stderr, "sprite row mismatch at case %d (bits8=%d indirect=%d shadow=%d outside=%d delta=%d zoom=%d x=%d end=%d)\n",
                test, a.bits8, a.indirect, a.shadow, a.outside_row, delta, x_zoom, x, x_end);
            return 1;
        }
    }
    /* Microbenchmark the exact 1:1 branch used by ordinary unscaled sprites.
       The all-pen-1 source avoids early end markers and forces 512 pixel writes. */
    {
        area inside = { 0, 511, 0, 0 }, outside = { 0, -1, 0, -1 };
        sprite_drawing sprite;
        uint16_t row[512] = { 0 };
        memset(&sprite, 0, sizeof(sprite));
        sprite.row = row; sprite.inside = &inside; sprite.outside = &outside;
        sprite.color = 0x8000; sprite.bits8 = false; sprite.indirect = false;
        for (int i = 0; i < 1024; i++) words[i] = 0x11111111u;
        const int repetitions = 5000;
        clock_t fast_start = clock();
        for (int i = 0; i < repetitions; i++) {
            draw_sprite_row(&sprite, false, 0, 0, 0, 512, 1, 0x10000, 0x0f);
        }
        const clock_t fast_ticks = clock() - fast_start;
        volatile uint32_t checksum = row[0] + row[255] + row[511];
        clock_t ref_start = clock();
        for (int i = 0; i < repetitions; i++) {
            reference_draw_sprite_row(&sprite, 0, 512, 1, 0x10000, 0x0f);
        }
        const clock_t ref_ticks = clock() - ref_start;
        checksum += row[0] + row[255] + row[511];
        if (!checksum) return 2;
        printf("sprite 1:1 direct 4bpp benchmark (%d x 512 pixels): reference %.2f ms, specialized %.2f ms, %.2fx faster\n",
            repetitions, 1000.0 * ref_ticks / CLOCKS_PER_SEC,
            1000.0 * fast_ticks / CLOCKS_PER_SEC,
            fast_ticks ? (double)ref_ticks / fast_ticks : 0.0);
        /* The indirect 1:1 path pre-expands its 16-entry CLUT and transparency
           mask once per row. Keep this separate from the direct-path timing. */
        memset(&sprite, 0, sizeof(sprite));
        sprite.row = row; sprite.inside = &inside; sprite.outside = &outside;
        sprite.indirect = true; sprite.bits8 = false; sprite.transparent_bits = 0x7fff;
        for (int i = 0; i < 16; ++i) sprite.table[i] = (uint16_t)(0x8000u | (unsigned)(i + 1));
        for (int i = 0; i < 1024; i++) words[i] = 0x11111111u;
        fast_start = clock();
        for (int i = 0; i < repetitions; i++) draw_sprite_row(&sprite, false, 0, 0, 0, 512, 1, 0x10000, 0x0f);
        const clock_t indirect_ticks = clock() - fast_start;
        ref_start = clock();
        for (int i = 0; i < repetitions; i++) reference_draw_sprite_row(&sprite, 0, 512, 1, 0x10000, 0x0f);
        const clock_t indirect_ref_ticks = clock() - ref_start;
        checksum += row[0] + row[255] + row[511];
        if (!checksum) return 2;
        printf("sprite 1:1 indirect 4bpp benchmark (%d x 512 pixels): reference %.2f ms, specialized %.2f ms, %.2fx faster\n",
            repetitions, 1000.0 * indirect_ref_ticks / CLOCKS_PER_SEC,
            1000.0 * indirect_ticks / CLOCKS_PER_SEC,
            indirect_ticks ? (double)indirect_ref_ticks / indirect_ticks : 0.0);
        /* Sparse transparent words are common in packed arcade sprite rows.
           Three of every four 32-bit source words are all-zero and therefore
           represent eight transparent pens. The fast path must skip the whole
           word while the reference still visits every pen. */
        uint16_t sparse_fast[512] = { 0 }, sparse_ref[512] = { 0 };
        sprite.indirect = false; sprite.bits8 = false; sprite.shadow = false;
        sprite.outside_row = false; sprite.color = 0x8000;
        for (int i = 0; i < 1024; i++) words[i] = (i & 3) == 0 ? 0x11111111u : 0u;
        sprite.row = sparse_fast;
        fast_start = clock();
        for (int i = 0; i < repetitions; i++)
            draw_sprite_row(&sprite, false, 0, 0, 0, 512, 1, 0x10000, 0x0f);
        const clock_t sparse_fast_ticks = clock() - fast_start;
        sprite.row = sparse_ref;
        ref_start = clock();
        for (int i = 0; i < repetitions; i++)
            reference_draw_sprite_row(&sprite, 0, 512, 1, 0x10000, 0x0f);
        const clock_t sparse_ref_ticks = clock() - ref_start;
        if (memcmp(sparse_fast, sparse_ref, sizeof(sparse_fast)) != 0) {
            fputs("sparse transparent-word specialization mismatch\n", stderr);
            return 3;
        }
        checksum += sparse_fast[0] + sparse_fast[255] + sparse_fast[511];
        if (!checksum) return 2;
        printf("sprite sparse 4bpp rows (%d x 512 pixels, 75%% empty words): reference %.2f ms, specialized %.2f ms, %.2fx faster\n",
            repetitions, 1000.0 * sparse_ref_ticks / CLOCKS_PER_SEC,
            1000.0 * sparse_fast_ticks / CLOCKS_PER_SEC,
            sparse_fast_ticks ? (double)sparse_ref_ticks / sparse_fast_ticks : 0.0);
    }
    puts("PASS: production optimized sprite rows match the per-pixel reference on 50,000 randomized cases plus 20,000 exact-scale direct/indirect cases");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    c_file = Path(directory) / "test.c"
    exe = Path(directory) / "test"
    c_file.write_text(harness + "\n" + put_pixel + "\n" + draw_row + "\n" + reference)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c_file), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
