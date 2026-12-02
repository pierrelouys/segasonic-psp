/**
 *    Name:        side_fill.c
 *    Description: the wide picture's hidden side cells, found on the PSP's Media Engine
 *    Version:     0.1.0
 *    Created:     02-12-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    The search of console/console.c (fill_sides and what it calls), made to run on the ME: it reads only the
 *    job's snapshot (the layers' pages, which tiles draw nothing, the camera path's points) and keeps its state
 *    in blocks of its own. Integer only: the camera path test the console did with doubles is done on fractions
 *    (the same answer). Nothing of libc is called (built with -fno-tree-loop-distribute-patterns, like fm_me.c).
 */
#include "s32/side_fill.h"
#include "s32/video.h"

#include <stdbool.h>

#define BOARD_WIDTH        320
#define BOARD_HEIGHT       224
#define CELL_PIXELS        16
#define LAYER_CELLS_X      64
#define LAYER_CELLS_Y      32
#define PAGE_CELLS_X       32
#define PAGE_CELLS_Y       16
#define PERIOD_MOST        8
#define NO_MIRROR          (-0x7FFF)
#define TILE_SET_SPAN      0x40
#define REPEAT_EVIDENCE    2
#define CELL_FLIP_X        0x4000u
#define REPEATS            32
#define STRIP_ROWS         16
#define STRIP_CELLS        4
#define BLOCK_PIXELS_X     512
#define BLOCK_PIXELS_Y     256
#define SECTIONS_MOST      64
#define BEYOND_WORDS       16
#define WINDOW_CELLS_X     (2 * BLOCK_PIXELS_X / CELL_PIXELS)
#define WINDOW_CELLS_Y     (2 * BLOCK_PIXELS_Y / CELL_PIXELS)
#define SHOWN_CACHE        4096

typedef struct
{
	int pages[4];
	int base_x, base_y;
	int map_x, map_y;
} map_layer;

/* ---- the ME's own state: each block on lines of its own, nothing of the CPU's beside it ---- */

typedef struct { int32_t x, y; uint8_t state; } shown_entry;    /* state 0 empty, 1 no, 2 yes */
typedef struct
{
	int32_t pages[4], bxc, bx_aligned, byc, by_aligned, dx, dy, left, top, map_width;
	uint32_t digest, path;
} fill_key;
typedef struct
{
	int32_t valid;
	fill_key key;
	int32_t count;
	uint16_t cells[S32_SIDE_FILLED];
	uint16_t words[S32_SIDE_FILLED];
} __attribute__((aligned(64))) fill_cache;
typedef struct
{
	const s32_side_job *job;
	s32_side_result *result;
	uint32_t path_signature;
	uint32_t shown_signature;
} __attribute__((aligned(64))) side_context;

static side_context g_ctx = { 0, 0, 0, 0xFFFFFFFFu };
static uint16_t g_shown[S32_SIDE_PAGES][512] __attribute__((aligned(64)));
static shown_entry g_shown_cache[SHOWN_CACHE] __attribute__((aligned(64)));
static fill_cache g_fill_caches[S32_SIDE_LAYERS];

/* ---- the snapshot ---- */

static uint32_t slot_of(uint32_t index)
{
	const int slot = g_ctx.job->slot[(index >> 9) & 0x7F];

	return slot < 0 ? 0u : (uint32_t)slot;
}

static uint16_t raw_word(uint32_t index)
{
	return g_ctx.job->pages[slot_of(index)][index & 511u];
}

static uint16_t shown_word(uint32_t index)
{
	return g_shown[slot_of(index)][index & 511u];
}

static bool word_blank(uint16_t word)
{
	const uint32_t tile = word & 0x1FFFu;

	return (g_ctx.job->blank_bits[tile >> 5] >> (tile & 31u)) & 1u;
}

static bool cell_blank(uint32_t index)
{
	return word_blank(shown_word(index));
}

/* A cell of the layer by its unwrapped column and row: its word index in video RAM */
static uint32_t layer_cell(const map_layer *layer, int column, int row)
{
	const unsigned x = (unsigned)column & (LAYER_CELLS_X - 1u), y = (unsigned)row & (LAYER_CELLS_Y - 1u);
	const unsigned page = (unsigned)layer->pages[(y / PAGE_CELLS_Y) * 2u + x / PAGE_CELLS_X] & 0x7Fu;

	return page * (PAGE_CELLS_X * PAGE_CELLS_Y) + (y % PAGE_CELLS_Y) * PAGE_CELLS_X + x % PAGE_CELLS_X;
}

/* ---- the camera path: where the board's picture may be, on fractions ---- */

typedef struct { int64_t n, d; } fraction;    /* d > 0 */

static bool fraction_less(fraction a, fraction b)
{
	return a.n * b.d < b.n * a.d;
}

/* a + d t < k narrows [low, high) of t; false when none is left */
static bool narrow(int a, int d, int k, fraction *low, fraction *high, bool *high_open)
{
	fraction bound;

	if (d == 0)
		return a < k;
	if (d > 0)
	{
		bound.n = (int64_t)k - a;
		bound.d = d;
		if (*high_open || fraction_less(bound, *high))
		{
			*high = bound;
			*high_open = false;
		}
	}
	else
	{
		bound.n = -((int64_t)k - a);
		bound.d = -(int64_t)d;
		if (fraction_less(*low, bound))
			*low = bound;
	}
	return *high_open || fraction_less(*low, *high);
}

static bool run_shows(int ax, int ay, int dx, int dy, bool unlimited, int x, int y)
{
	fraction low = { 0, 1 }, high = { 1, 1 };
	bool high_open = unlimited;

	return narrow(ax, dx, x + CELL_PIXELS, &low, &high, &high_open)
		&& narrow(-ax, -dx, BOARD_WIDTH - x, &low, &high, &high_open)
		&& narrow(ay, dy, y + CELL_PIXELS, &low, &high, &high_open)
		&& narrow(-ay, -dy, BOARD_HEIGHT - y, &low, &high, &high_open);
}

static bool cell_ever_shown_compute(int x, int y)
{
	const s32_side_job *job = g_ctx.job;
	int section;

	for (section = 0; section < SECTIONS_MOST; section++)
	{
		const int ax = job->point_x[section], ay = job->point_y[section];

		if (section == job->last_section)
			return run_shows(ax, ay, job->last_dx, job->last_dy, true, x, y);
		if (run_shows(ax, ay, job->point_x[section + 1] - ax, job->point_y[section + 1] - ay, false, x, y))
			return true;
	}
	return false;
}

static bool cell_ever_shown(int x, int y)
{
	const uint32_t hash = (((uint32_t)x * 0x9E3779B1u) ^ ((uint32_t)y * 0x85EBCA6Bu)) >> 20;
	shown_entry *entry = &g_shown_cache[hash & (SHOWN_CACHE - 1u)];

	if (entry->state && entry->x == x && entry->y == y)
		return entry->state == 2;
	entry->x = x;
	entry->y = y;
	entry->state = cell_ever_shown_compute(x, y) ? 2 : 1;
	return entry->state == 2;
}

/* ---- the layers' geometry ---- */

static int loaded_left(const map_layer *layer)
{
	return (layer->map_x >= S32_VIDEO_WIDE_SIDE ? layer->map_x - S32_VIDEO_WIDE_SIDE : layer->map_x) & ~(BLOCK_PIXELS_X - 1);
}

static int loaded_top(const map_layer *layer)
{
	return layer->map_y & ~(BLOCK_PIXELS_Y - 1);
}

static bool cell_loaded(const map_layer *layer, int column, int row)
{
	const int x = column * CELL_PIXELS - layer->base_x + layer->map_x;
	const int y = row * CELL_PIXELS - layer->base_y + layer->map_y;
	const int left = loaded_left(layer), top = loaded_top(layer);

	return x >= left && x < left + 2 * BLOCK_PIXELS_X && y >= top && y < top + 2 * BLOCK_PIXELS_Y;
}

static bool cell_in_map(const map_layer *layer, int column)
{
	const int x = column * CELL_PIXELS - layer->base_x + layer->map_x;

	return x >= 0 && x < g_ctx.job->map_width * BLOCK_PIXELS_X;
}

static bool cell_hidden(const map_layer *layer, int column, int row)
{
	const int x = column * CELL_PIXELS - layer->base_x + layer->map_x;
	const int y = row * CELL_PIXELS - layer->base_y + layer->map_y;

	return (x >= layer->map_x + BOARD_WIDTH || x + CELL_PIXELS <= layer->map_x) && !cell_ever_shown(x, y);
}

enum { CELL_SHOWN, CELL_HIDDEN, CELL_DRAWN };

typedef struct
{
	const map_layer *layer;
	int top_row, rows;
	int first[2], step[2];
	uint8_t state[STRIP_ROWS][2][STRIP_CELLS];
	bool window_read;
	int window_first, window_end;
	uint16_t window[WINDOW_CELLS_Y][WINDOW_CELLS_X];
} side_strips;

static const int8_t repeats[REPEATS][2] = {
	{ 1, 0 }, { 2, 0 }, { 2, -1 }, { 2, 1 }, { 3, 0 }, { 4, 0 }, { 4, -2 }, { 4, 2 },
	{ 5, 0 }, { 6, 0 }, { 6, -3 }, { 6, 3 }, { 7, 0 }, { 8, 0 }, { 8, -4 }, { 8, 4 },
	{ 0, -1 }, { 0, 1 }, { 0, -2 }, { 0, 2 }, { 0, -3 }, { 0, 3 }, { 0, -4 }, { 0, 4 },
	{ 0, -5 }, { 0, 5 }, { 0, -6 }, { 0, 6 }, { 0, -7 }, { 0, 7 }, { 0, -8 }, { 0, 8 }
};

static uint8_t *strip_state(side_strips *strips, int column, int row)
{
	int side, cell;

	if (row < strips->top_row || row >= strips->top_row + strips->rows)
		return 0;
	for (side = 0; side < 2; side++)
	{
		cell = (column - strips->first[side]) * strips->step[side];
		if (cell >= 0 && cell < STRIP_CELLS)
			return &strips->state[row - strips->top_row][side][cell];
	}
	return 0;
}

static bool cell_known(side_strips *strips, int column, int row)
{
	const uint8_t *state = strip_state(strips, column, row);

	if (!cell_loaded(strips->layer, column, row))
		return false;
	if (state ? *state != CELL_HIDDEN : !cell_hidden(strips->layer, column, row))
		return true;
	return cell_in_map(strips->layer, column) && !word_blank(raw_word(layer_cell(strips->layer, column, row)));
}

static bool cells_alike(uint32_t one, uint32_t other)
{
	return shown_word(one) == shown_word(other) || (cell_blank(one) && cell_blank(other));
}

static void rank_repeats(const side_strips *strips, int row, int from, int step, int *ranked, int *scores)
{
	const map_layer *layer = strips->layer;
	enum { LINES = 19, COLUMNS = PERIOD_MOST + 8 };
	int32_t word[LINES][COLUMNS];
	uint8_t blank[LINES][COLUMNS];
	int repeat, line, cell, index;

	for (line = 0; line < LINES; line++)
		for (cell = 0; cell < COLUMNS; cell++)
		{
			const int column = from - step * cell, y = row - 9 + line;

			if (!cell_loaded(layer, column, y))
			{
				word[line][cell] = -1;
				blank[line][cell] = 1;
				continue;
			}
			word[line][cell] = shown_word(layer_cell(layer, column, y));
			blank[line][cell] = (uint8_t)word_blank((uint16_t)word[line][cell]);
		}
	for (repeat = 0; repeat < REPEATS; repeat++)
	{
		const int across = repeats[repeat][0], down = repeats[repeat][1];
		int score = 0;

		for (line = 8; line <= 10; line++)
		{
			const int32_t *here = word[line], *there = word[line + down] + across;
			const uint8_t *here_blank = blank[line];

			for (cell = 0; cell < PERIOD_MOST; cell++)
				score += here[cell] >= 0 && there[cell] >= 0 && !here_blank[cell] && here[cell] == there[cell];
		}
		scores[repeat] = score;
		for (index = repeat; index > 0 && scores[ranked[index - 1]] < score; index--)
			ranked[index] = ranked[index - 1];
		ranked[index] = repeat;
	}
}

static bool same_tile_set(uint16_t one, uint16_t other)
{
	const int distance = (int)(one & 0x1FFFu) - (int)(other & 0x1FFFu);

	return distance > -TILE_SET_SPAN && distance < TILE_SET_SPAN;
}

static bool repeat_word(side_strips *strips, int column, int row, int step, const int *ranked, const int *scores,
	uint16_t *word)
{
	const map_layer *layer = strips->layer;
	const int inner = column - step;
	const bool above_known = cell_known(strips, column, row - 1);
	const uint16_t own = raw_word(layer_cell(layer, column, row));
	const uint16_t beside = shown_word(layer_cell(layer, inner, row));
	int index;

	*word = own;
	if (cell_in_map(layer, column) && !word_blank(own) && !word_blank(beside) && same_tile_set(own, beside))
		return true;
	if (!cell_in_map(layer, inner) && !cell_known(strips, inner, row))
		return false;
	for (index = 0; index < REPEATS && scores[ranked[index]] >= REPEAT_EVIDENCE; index++)
	{
		const int across = -step * repeats[ranked[index]][0];
		const int down = repeats[ranked[index]][1];

		if (!cell_known(strips, column + across, row + down) || !cell_known(strips, inner + across, row + down)
			|| !cells_alike(layer_cell(layer, inner, row), layer_cell(layer, inner + across, row + down)))
			continue;
		if (above_known && (!cell_known(strips, column + across, row - 1 + down)
				|| !cells_alike(layer_cell(layer, column, row - 1), layer_cell(layer, column + across, row - 1 + down))))
			continue;
		if (!cell_hidden(layer, inner, row + 1) && cell_loaded(layer, inner, row + 1)
			&& (!cell_known(strips, inner + across, row + 1 + down)
				|| !cells_alike(layer_cell(layer, inner, row + 1), layer_cell(layer, inner + across, row + 1 + down))))
			continue;
		*word = shown_word(layer_cell(layer, column + across, row + down));
		return true;
	}
	return false;
}

static void read_window(side_strips *strips)
{
	const map_layer *layer = strips->layer;
	const int left = loaded_left(layer), top = loaded_top(layer);
	const int column = (left + layer->base_x - layer->map_x) / CELL_PIXELS;
	const int row = (top + layer->base_y - layer->map_y) / CELL_PIXELS;
	const int end = (g_ctx.job->map_width * BLOCK_PIXELS_X - left) / CELL_PIXELS;
	int line, cell;

	if (strips->window_read)
		return;
	strips->window_read = true;
	strips->window_first = left < 0 ? -left / CELL_PIXELS : 0;
	strips->window_end = end < WINDOW_CELLS_X ? (end > 0 ? end : 0) : WINDOW_CELLS_X;
	for (line = 0; line < WINDOW_CELLS_Y; line++)
		for (cell = strips->window_first; cell < strips->window_end; cell++)
			strips->window[line][cell] = raw_word(layer_cell(layer, column + cell, row + line));
}

static uint16_t beyond_word(side_strips *strips, int column, int row, int step)
{
	const map_layer *layer = strips->layer;
	const int x = column * CELL_PIXELS - layer->base_x + layer->map_x;
	const int beyond = (step < 0 ? -x : x - g_ctx.job->map_width * BLOCK_PIXELS_X) / CELL_PIXELS + (step > 0);
	uint16_t keys[STRIP_CELLS + 1];
	uint16_t words[BEYOND_WORDS];
	int counts[BEYOND_WORDS];
	int run, found, best, line, cell, index;

	if (beyond < 1 || cell_blank(layer_cell(layer, column - step, row)))
		return 0u;
	read_window(strips);
	for (index = 1; index <= beyond && index <= STRIP_CELLS; index++)
		keys[index] = shown_word(layer_cell(layer, column - step * index, row));
	for (run = beyond < STRIP_CELLS ? beyond : STRIP_CELLS; run > 0; run--)
	{
		found = 0;
		best = -1;
		for (line = 0; line < WINDOW_CELLS_Y; line++)
			for (cell = strips->window_first; cell < strips->window_end; cell++)
			{
				for (index = 1; index <= run; index++)
				{
					const int other = cell - step * index;

					if (other < strips->window_first || other >= strips->window_end
						|| strips->window[line][other] != keys[index])
						break;
				}
				if (index <= run || word_blank(strips->window[line][cell]))
					continue;
				for (index = 0; index < found && words[index] != strips->window[line][cell]; index++)
					;
				if (index == found && found == BEYOND_WORDS)
					continue;
				if (index == found)
				{
					words[found] = strips->window[line][cell];
					counts[found++] = 0;
				}
				counts[index]++;
				if (best < 0 || counts[index] > counts[best])
					best = index;
			}
		if (best >= 0)
			return words[best];
	}
	return 0u;
}

static uint16_t hidden_word(side_strips *strips, int column, int row, int step, const int *ranked, const int *scores,
	int *mirror)
{
	const map_layer *layer = strips->layer;
	const int inner = column - step;
	const bool above_known = cell_known(strips, column, row - 1);
	const uint16_t own = raw_word(layer_cell(layer, column, row));
	uint16_t word = 0;

	if (repeat_word(strips, column, row, step, ranked, scores, &word))
		return word;
	if (!cell_in_map(layer, column))
		return beyond_word(strips, column, row, step);
	if (!word_blank(own))
		return own;
	if (cell_blank(layer_cell(layer, inner, row)))
		return shown_word(layer_cell(layer, inner, row));
	if (cell_known(strips, inner, row - 1)
		&& shown_word(layer_cell(layer, inner, row - 1)) == shown_word(layer_cell(layer, inner, row)))
		return shown_word(layer_cell(layer, inner, row));
	if (above_known && !cell_blank(layer_cell(layer, column, row - 1)) && (!cell_known(strips, column, row - 2)
			|| shown_word(layer_cell(layer, column, row - 2)) == shown_word(layer_cell(layer, column, row - 1))))
		return shown_word(layer_cell(layer, column, row - 1));
	if (cell_blank(layer_cell(layer, inner, row - 1)) || cell_blank(layer_cell(layer, inner, row + 1)))
		return own;
	if (*mirror == NO_MIRROR)
		*mirror = column;
	{
		const int source = *mirror - step * ((column - *mirror) * step + 1);

		if (cell_known(strips, source, row))
			return (uint16_t)(shown_word(layer_cell(layer, source, row)) ^ CELL_FLIP_X);
	}
	return shown_word(layer_cell(layer, inner, row));
}

static void put_cell(uint32_t index, uint16_t word)
{
	s32_side_result *result = g_ctx.result;

	g_shown[slot_of(index)][index & 511u] = word;
	result->cells[result->count] = (uint16_t)index;
	result->words[result->count] = word;
	result->count++;
}

static void fill_sides(const map_layer *layer)
{
	side_strips strips;
	int ranked[REPEATS], scores[REPEATS];
	int pass, row, side, cell, first_hidden, mirror;
	uint8_t *clear = (uint8_t *)&strips;
	unsigned each;

	for (each = 0; each < sizeof(strips); each++)
		clear[each] = 0;
	strips.layer = layer;
	strips.top_row = layer->base_y / CELL_PIXELS;
	strips.rows = (layer->base_y + BOARD_HEIGHT - 1) / CELL_PIXELS - strips.top_row + 1;
	strips.first[0] = (layer->base_x + BOARD_WIDTH) / CELL_PIXELS;
	strips.step[0] = 1;
	strips.first[1] = (layer->base_x - 1) / CELL_PIXELS;
	strips.step[1] = -1;
	for (row = 0; row < strips.rows; row++)
		for (side = 0; side < 2; side++)
			for (cell = 0; cell < STRIP_CELLS; cell++)
				strips.state[row][side][cell] = cell_hidden(layer, strips.first[side] + strips.step[side] * cell,
					strips.top_row + row) ? CELL_HIDDEN : CELL_SHOWN;
	for (pass = 0; pass < 2; pass++)
	for (row = 0; row < strips.rows; row++)
		for (side = 0; side < 2; side++)
		{
			const int step = strips.step[side];

			for (first_hidden = 0; first_hidden < STRIP_CELLS && strips.state[row][side][first_hidden] != CELL_HIDDEN;
				first_hidden++)
				;
			if (first_hidden == STRIP_CELLS)
				continue;
			rank_repeats(&strips, strips.top_row + row, strips.first[side] + step * (first_hidden - 1), step, ranked,
				scores);
			mirror = NO_MIRROR;
			for (cell = first_hidden; cell < STRIP_CELLS && g_ctx.result->count < S32_SIDE_FILLED; cell++)
			{
				const int column = strips.first[side] + step * cell;
				const uint32_t index = layer_cell(layer, column, strips.top_row + row);
				uint16_t word = 0;

				if (strips.state[row][side][cell] != CELL_HIDDEN)
					continue;
				if (pass == 0 && !repeat_word(&strips, column, strips.top_row + row, step, ranked, scores, &word))
					continue;
				if (pass == 1)
					word = hidden_word(&strips, column, strips.top_row + row, step, ranked, scores, &mirror);
				if (word_blank(word) && !word_blank(raw_word(index)) && cell_in_map(layer, column))
					word = raw_word(index);
				put_cell(index, word);
				strips.state[row][side][cell] = CELL_DRAWN;
			}
		}
}

/* A layer's cells are kept from the job before and replayed while the layer's geometry, pages and the camera path
   are the same */
static void fill_sides_cached(int number, const map_layer *layer)
{
	const s32_side_job *job = g_ctx.job;
	s32_side_result *result = g_ctx.result;
	fill_cache *cache = &g_fill_caches[number];
	fill_key key;
	uint32_t digest = 2166136261u;
	const int start = result->count;
	int page, cell;

	for (page = 0; page < 4; page++)
	{
		const uint16_t *words = job->pages[slot_of((uint32_t)(layer->pages[page] & 0x7F) << 9)];

		key.pages[page] = layer->pages[page];
		for (cell = 0; cell < PAGE_CELLS_X * PAGE_CELLS_Y; cell++)
			digest = (digest ^ words[cell]) * 16777619u;
	}
	key.bxc = layer->base_x >> 4;
	key.bx_aligned = (layer->base_x & 15) == 0;
	key.byc = layer->base_y >> 4;
	key.by_aligned = (layer->base_y & 15) == 0;
	key.dx = layer->map_x - layer->base_x;
	key.dy = layer->map_y - layer->base_y;
	key.left = loaded_left(layer);
	key.top = loaded_top(layer);
	key.map_width = job->map_width;
	key.digest = digest;
	key.path = g_ctx.path_signature;
	if (cache->valid && cache->key.digest == key.digest && cache->key.path == key.path
		&& cache->key.bxc == key.bxc && cache->key.bx_aligned == key.bx_aligned && cache->key.byc == key.byc
		&& cache->key.by_aligned == key.by_aligned && cache->key.dx == key.dx && cache->key.dy == key.dy
		&& cache->key.left == key.left && cache->key.top == key.top && cache->key.map_width == key.map_width
		&& cache->key.pages[0] == key.pages[0] && cache->key.pages[1] == key.pages[1]
		&& cache->key.pages[2] == key.pages[2] && cache->key.pages[3] == key.pages[3]
		&& start + cache->count <= S32_SIDE_FILLED)
	{
		for (cell = 0; cell < cache->count; cell++)
			put_cell(cache->cells[cell], cache->words[cell]);
		return;
	}
	fill_sides(layer);
	cache->valid = result->count - start <= S32_SIDE_FILLED;
	cache->key = key;
	cache->count = result->count - start;
	for (cell = 0; cache->valid && cell < cache->count; cell++)
	{
		cache->cells[cell] = result->cells[start + cell];
		cache->words[cell] = result->words[start + cell];
	}
}

void s32_side_fill_run(const s32_side_job *job, s32_side_result *result)
{
	uint32_t signature = 2166136261u;
	int index, each;

	g_ctx.job = job;
	g_ctx.result = result;
	result->count = 0;
	/* the camera path's points decide which cells are ever shown: what was learned of them is dropped when they change */
	signature = (signature ^ (uint32_t)job->last_section) * 16777619u;
	signature = (signature ^ (uint32_t)job->last_dx) * 16777619u;
	signature = (signature ^ (uint32_t)job->last_dy) * 16777619u;
	for (index = 0; index < job->point_count; index++)
	{
		signature = (signature ^ (uint32_t)job->point_x[index]) * 16777619u;
		signature = (signature ^ (uint32_t)job->point_y[index]) * 16777619u;
	}
	g_ctx.path_signature = signature;
	if (signature != g_ctx.shown_signature)
	{
		for (index = 0; index < SHOWN_CACHE; index++)
			g_shown_cache[index].state = 0;
		g_ctx.shown_signature = signature;
	}
	for (index = 0; index < job->page_count; index++)
		for (each = 0; each < 512; each++)
			g_shown[index][each] = job->pages[index][each];
	for (index = 0; index < job->layer_count; index++)
	{
		const s32_side_layer *source = &job->layers[index];
		map_layer layer;

		for (each = 0; each < 4; each++)
			layer.pages[each] = source->pages[each];
		layer.base_x = source->base_x;
		layer.base_y = source->base_y;
		layer.map_x = source->map_x;
		layer.map_y = source->map_y;
		fill_sides_cached(source->number, &layer);
	}
}
