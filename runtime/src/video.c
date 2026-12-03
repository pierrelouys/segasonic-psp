/**
 *    Name:        video.c
 *    Description: Sega System 32 video: the tilemaps, text, bitmap and backdrop layers, the sprite frame
 *                 buffers and the mixer, drawing each frame from the board's memories
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    31-10-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    Behavior follows MAME's sega/segas32_v.cpp (Aaron Giles) pixel for pixel: tools/reference/video
 *    builds that file unmodified, and tools/check_scenarios.py --video compares its frames with these.
 *    MAME's terms are in tools/reference/mame/LICENSE.
 *
 *    How a frame is made: every layer draws a palette offset per pixel (0 is transparent) into a buffer
 *    of its own, through its clip windows. The sprites were drawn before, into the hidden one of two
 *    frame buffers, when the board sent the list. The mixer then takes, pixel by pixel, the topmost
 *    layer that is not transparent in the order its priority registers give, maybe blends it with the
 *    one below, and looks the color up in the palette.
 *
 *    Video RAM holds the tilemap pages (32 x 16 cells of a 16x16 tile, 0x400 bytes each), the text cells
 *    and their graphics, the bitmap layer, the line tables, and the registers at 0x31FF00.
 */
#include "s32/video.h"

#include "s32/machine.h"
#include "s32/workers.h"
#include "s32/sprite_pager.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef S32_NO_TILE_ARRAY
#define TILE_ROW_BYTES(video_tiles, tile, row, scratch) (s32_tile_row((tile), (row), (scratch)), (const uint8_t *)(scratch))
#else
#define TILE_ROW_BYTES(video_tiles, tile, row, scratch) (&(video_tiles)[(size_t)(tile) * 128u + (size_t)(row) * 8u])
#endif

#define WIDTH   S32_VIDEO_MAX_WIDTH
#define HEIGHT  S32_VIDEO_HEIGHT

static s32_video_profile_observer profile_observer;
#ifdef __PSP__
static uint32_t gu_palette_epoch;
static uint8_t color_offsets(bool layer_bit, bool layer_flag);

static s32_video_gu_compositor gu_compositor;
static void *gu_compositor_userdata;
static s32_video_gu_layer_targets_lock gu_layer_targets_lock;
static s32_video_gu_layer_targets_unlock gu_layer_targets_unlock;
static void *gu_layer_targets_userdata;

void s32_video_set_gu_compositor(s32_video_gu_compositor compositor, void *userdata)
{
	gu_compositor = compositor;
	gu_compositor_userdata = userdata;
}

void s32_video_set_gu_layer_targets(s32_video_gu_layer_targets_lock lock_targets,
                                    s32_video_gu_layer_targets_unlock unlock_targets,
                                    void *userdata)
{
	gu_layer_targets_lock = lock_targets;
	gu_layer_targets_unlock = unlock_targets;
	gu_layer_targets_userdata = userdata;
}
#endif

void s32_video_set_profile_observer(s32_video_profile_observer observer)
{
	profile_observer = observer;
}

void s32_video_profile_mark(s32_video_profile_phase phase, bool beginning)
{
	if (profile_observer != NULL)
		profile_observer(phase, beginning);
}

/* The layers in the mixer's order: its registers come in this order */
enum
{
	LAYER_TEXT,
	LAYER_NBG0,
	LAYER_NBG1,
	LAYER_NBG2,
	LAYER_NBG3,
	LAYER_BITMAP,
	LAYER_SPRITES,
	LAYER_BACKDROP,
	LAYERS
};

#ifdef __PSP__
/* Text map writes alter one 8-pixel character row, not the whole 224-line layer.
   Keep per-output-row dirtiness so the CPU raster and GE texture upload can both
   restrict their work to the rows that actually changed. */
static uint8_t layer_raster_dirty_rows[LAYERS][HEIGHT];
static uint8_t layer_raster_upload_rows[HEIGHT];
static bool psp_text_partial_update;
static bool psp_text_partial_drawn;
static uint8_t psp_text_character_row_users[512][32];
static uint16_t psp_text_usage_register;
static bool psp_text_usage_valid;
#endif

/* A rectangle with inclusive edges (the clip windows keep one past their right and bottom edges) */
typedef struct area
{
	int left;
	int right;
	int top;
	int bottom;
} area;

/* What a layer drew: a palette offset per pixel, and the rows where everything is transparent */
typedef struct layer
{
#ifdef __PSP__
	uint16_t *pixels; /* software buffer or a locked GE streaming texture */
	int stride;       /* row stride in uint16_t pixels; GE textures may be padded */
	const uint16_t *output_lut; /* NULL for palette indices; otherwise ABGR1555 output */
#else
	uint16_t pixels[HEIGHT][WIDTH];
#endif
	bool empty[HEIGHT];
	bool solid[HEIGHT]; /* every visible pixel is opaque; allows the mixer to skip priority resolution */
} layer;

static inline uint16_t *layer_row(layer *out, int y)
{
#ifdef __PSP__
	return out->pixels + (size_t)y * (size_t)out->stride;
#else
	return out->pixels[y];
#endif
}

/* Where the clip windows turn a layer on and off along each row: lists of columns that start at the
   left edge and end one past the right edge, one for each set of windows (0-31) and one for each row
   whose windows come from the line table (32 + the row) */
typedef struct clip_runs
{
	uint8_t list_of_row[256];
	uint16_t lists[256][16];
} clip_runs;

/* The source of one row of a layer: its pixel at a screen column */
typedef uint16_t (*pixel_source)(const void *row, int x);

/* A layer in the mixer's list */
typedef struct mix_layer
{
	uint16_t palette_base;
	uint16_t sprite_blend;      /* sprite groups this layer blends with */
	uint8_t blend;              /* layers this one blends with */
	uint8_t index;              /* LAYER_ */
	uint8_t priority;           /* the register's priority << 3 | the layer's own rank */
	uint8_t shift;              /* of the pixel, before the palette base is added */
	uint8_t offsets;            /* color offsets 0 or 1, or none (2) */
} mix_layer;

/* What one sprite draws with */
typedef struct sprite_drawing
{
	uint16_t *row;
	const area *inside;         /* the clip it draws in */
	const area *outside;        /* the clip it leaves alone, on the rows it covers */
	bool outside_row;
	bool indirect;              /* pens go through a table of 16 colors */
	bool shadow;                /* darkens what is under it instead */
	bool bits8;
	int color;
	int transparent_bits;       /* an indirect color with all these bits set is transparent */
	uint16_t table[16];
} sprite_drawing;

static struct
{
	const uint8_t *tiles;
	uint32_t tile_count;
	const uint8_t *sprite_rom;
	uint32_t sprite_rom_words;
	uint32_t sprite_banks;                  /* of 4 MB */

	area visible;                           /* 320 or 416 x 224 */
	bool wide;                              /* s32_video_set_wide */
	int side;                               /* this frame's: S32_VIDEO_WIDE_SIDE when wide, else 0 */
	int sprite_side;                        /* the sprite list's: every sprite that much to the right */
	layer layers[LAYERS];                   /* the sprites' entry is unused: they have their own buffers */
	uint16_t sprites[2][HEIGHT][WIDTH];     /* frame buffers: one is shown, the list draws into the other */
	int shown_sprites;
	bool sprite_rows[2][HEIGHT]; /* conservative occupancy by sprite buffer */
#ifdef __PSP__
	uint16_t sprite_left[2][HEIGHT], sprite_right[2][HEIGHT]; /* conservative clipped x bounds per sprite row */
	/* Native fallback layer buffers; when the GU layer targets are available the same
	   rasterizers write into the PSP backend's persistent native layer targets. */
	uint16_t *layer_storage[LAYERS]; /* allocate reference buffers only when the GE path is unavailable */
	bool layers_precolored;
	/* The PSP's native presentation target is BGR565. Keep the output format so the mixer can write
	   the final display pixels directly; RGB888 is expanded lazily only for pause/tools. */
	uint16_t frame[HEIGHT][WIDTH] __attribute__((aligned(16)));
	uint32_t *frame_rgb; /* lazy RGB888 buffer; normal PSP output is BGR565 */
	bool frame_rgb_valid;
#else
	uint32_t frame[HEIGHT][WIDTH];
#endif
	clip_runs runs;
} video;

#ifdef __PSP__
/* Sprites for the GE: the list is first walked in collect mode, which records each plain sprite instead of drawing it;
   if every sprite qualified the CPU's sprite buffer stays empty and the GE draws the records. */
static bool native_sprites_enabled;
static s32_video_gu_native_sprites native_lists[2];     /* by sprite buffer, like video.sprites */
static bool native_valid[2];
static bool sprite_cpu_dirty[2] = { true, true };       /* the CPU drew into the buffer since it was last erased */
static bool native_collect;
static int native_buffer;
static uint8_t *native_ram_raw[2];                       /* malloc blocks behind native_lists[].ram_texture */
static int native_ram_x, native_ram_y, native_ram_row;   /* shelf packing of this list's RAM sprites */
static uint32_t native_serial;
static s32_video_gu_native_sprites *native_target;

void s32_video_set_native_sprites(bool enable)
{
	native_sprites_enabled = enable;
}
#endif

#ifdef __PSP__
/* A successful GU frame writes into persistent native layer buffers. Keeping
   eight full reference buffers in the PSP module's static data wastes 1.49 MiB of the
   small main-RAM heap on the normal path. Allocate only active software layers when
   direct targets are unavailable, then release them again after GU recovers. */
static void release_psp_layer_storage(void)
{
	for (int i = 0; i < LAYERS; i++)
	{
		free(video.layer_storage[i]);
		video.layer_storage[i] = NULL;
	}
}

static bool ensure_psp_layer_storage(int layer_mask)
{
	uint16_t *pending[LAYERS] = { 0 };
	for (int i = 0; i < LAYERS; i++)
	{
		if (!(layer_mask & (1 << i)))
		{
			free(video.layer_storage[i]);
			video.layer_storage[i] = NULL;
			continue;
		}
		if (video.layer_storage[i])
			continue;
		pending[i] = (uint16_t *)calloc((size_t)HEIGHT * WIDTH, sizeof(uint16_t));
		if (!pending[i])
		{
			for (int j = 0; j < LAYERS; j++)
				free(pending[j]);
			return false;
		}
	}
	for (int i = 0; i < LAYERS; i++)
		if (pending[i]) video.layer_storage[i] = pending[i];
	return true;
}
#endif

static const uint16_t transparent_row[WIDTH] = { 0 };

/* ---- the board's memories ---- */

static bool bit(uint32_t value, int number)
{
	return (value >> number) & 1;
}

static int sign_extend(uint32_t value, int bits)
{
	const uint32_t sign = 1u << (bits - 1);
	return (int)((value & ((sign << 1) - 1)) ^ sign) - (int)sign;
}

/* x >> count, rounding down for negative numbers too */
static int shift_down(int value, int count)
{
	return value >= 0 ? value >> count : ~(~value >> count);
}

static uint16_t video_word(uint32_t index)
{
	const uint8_t *at = &s32_board.video_ram[(index & 0xffff) * 2];
	return (uint16_t)(at[0] | at[1] << 8);
}

/* A register of the tilemap chip, by its offset from 0x31FF00 */
static uint16_t video_register(uint32_t offset)
{
	return video_word((0x1ff00 + offset) / 2);
}

/* A mixer register, by its offset in the mixer's window */
static uint16_t mixer_register(uint32_t offset)
{
	return s32_board.mixer[offset / 2];
}

static uint16_t sprite_word(uint32_t index)
{
	const uint8_t *at = &s32_board.sprite_ram[(index & 0xffff) * 2];
	return (uint16_t)(at[0] | at[1] << 8);
}

static uint32_t big_endian_word(const uint8_t *at)
{
	return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3];
}

static void clip_area(area *target, const area *bounds)
{
	if (bounds->left > target->left)
		target->left = bounds->left;
	if (bounds->right < target->right)
		target->right = bounds->right;
	if (bounds->top > target->top)
		target->top = bounds->top;
	if (bounds->bottom < target->bottom)
		target->bottom = bounds->bottom;
}

/* ---- tiles and text cells ---- */

/* A pixel of a tilemap page (32 x 16 cells, 512 x 256 pixels). A cell is the tile number (13 bits, the
   bank above them), its color (bits 4-12, over the number) and its flips (bit 14 x, bit 15 y). */
static const uint16_t *own_cell_words;    /* s32_video_set_cells */
static const uint8_t *own_cell_marks;


enum { FILL_ANY = 1, FILL_SOLID = 2 };

/* A tile (16x16) is rows of 8 bytes, two pens a byte with the high nibble first, and the byte pairs of each
   half of the row swapped (byte_of_column).

   The cell a row of a tilemap last looked at: its pixels are 16 in a row, and the row is the same line of the
   same cells all along, so a cell's tile is found once for its 16 pixels (page_pixel's work, a cell at a
   time). The cache is the row's own: rows on other threads have theirs. */
#ifdef __PSP__
typedef struct tile_page_cache tile_page_cache;
#endif

typedef struct tile_cache
{
	uint32_t index;        /* the cell's place in the pages, or all ones: none yet */
	uint32_t color;        /* the cell's color, in its place in a pixel */
	const uint8_t *line;   /* the 8 bytes of the tile's line (flipped in y already) */
	uint8_t line_store[8]; /* where they are when the tiles are not in an array */
	bool flip_x;
	bool blank;            /* the line has no pen (tile_span only) */
#ifdef __PSP__
	tile_page_cache *page_cache;
	int cached_page, cached_bank;
	/* One raster worker walks a scanline through adjacent pixels. Cache the decoded
	   packed tile row so the cell-state atomic is checked once per 16-pixel cell,
	   not once per output pixel. The key includes the source row within the page. */
	uint32_t page_line_key;
	const uint8_t *page_line;
	uint16_t page_color;
	uint16_t page_pixels[16];
	uint16_t page_opaque;
#endif
	const uint16_t *output_lut;
} tile_cache;

#ifdef __PSP__
/* A decoded page has 512x256 pixels, but each pixel's pen is only four bits and its color is
   constant across a 16x16 cell. Store packed pens (64 KiB) plus 512 cell colors (1 KiB), rather
   than 256 KiB of expanded uint16_t pixels. Eight LRU pages cost about 536 KiB total. Each page
   decodes individual 16x16 cells lazily, and a video-RAM map write invalidates only its own cell. */
#define TILE_PAGE_CACHE_SLOTS_MAX 8
static int tile_page_cache_slots;
#define TILE_PAGE_WIDTH 512
#define TILE_PAGE_HEIGHT 256
#define TILE_PAGE_PIXELS (TILE_PAGE_WIDTH * TILE_PAGE_HEIGHT)
#define TILE_PAGE_CELLS (32 * 16)
struct tile_page_cache
{
	int page;
	int bank;
	uint32_t age;
	bool valid;
	volatile uint32_t cell_state[TILE_PAGE_CELLS]; /* 0 invalid, 1 decoding, 2 ready */
	uint8_t pens[TILE_PAGE_PIXELS / 2];
	uint16_t colors[TILE_PAGE_CELLS];
};
static tile_page_cache *tile_pages;
static bool tile_page_cache_attempted;
static uint32_t tile_page_age;
static uint64_t tile_page_hits, tile_page_misses;
#ifdef __PSP__
static uint32_t tile_page_cell_decodes; /* game-thread-only profiler counter */
#else
static volatile uint32_t tile_page_cell_decodes;
#endif
/* Number of LRU slots which currently retain each physical VRAM page. This lets
   unrelated writes bypass the cache spinlock without missing an inactive mapped
   page that may become visible again later. */
static volatile uint8_t tile_page_cached_refs[128];
static volatile int tile_page_lock_word;

static void tile_page_lock(void)
{
	while (__sync_lock_test_and_set(&tile_page_lock_word, 1))
		while (tile_page_lock_word) { }
}

static void tile_page_unlock(void)
{
	__sync_lock_release(&tile_page_lock_word);
}

static bool tile_page_cache_start(void)
{
	if (!tile_page_cache_attempted)
	{
		tile_page_cache_attempted = true;
		/* Prefer eight packed pages, but degrade progressively instead of disabling the
		   decoder cache entirely on a memory-constrained PSP. One page is about 66 KiB. */
		for (int slots = TILE_PAGE_CACHE_SLOTS_MAX; slots >= 4; slots >>= 1)
		{
			tile_pages = (tile_page_cache *)calloc((size_t)slots, sizeof(*tile_pages));
			if (tile_pages)
			{
				tile_page_cache_slots = slots;
				break;
			}
		}
	}
	return tile_pages != NULL;
}

static void decode_tile_cell(tile_page_cache *entry, unsigned cell_index)
{
	const unsigned cell_x = cell_index & 31u;
	const unsigned cell_y = cell_index >> 5;
	const uint32_t word_index = (uint32_t)entry->page * 512u + cell_index;
	const uint16_t cell = video_word(word_index);
	const uint32_t tile = ((uint32_t)entry->bank << 13 | (cell & 0x1fffu)) % video.tile_count;
	const bool flip_x = (cell & 0x4000u) != 0;
	const bool flip_y = (cell & 0x8000u) != 0;
	entry->colors[cell_index] = (uint16_t)(((cell >> 4) & 0x1ffu) << 4);
	for (unsigned y = 0; y < 16; y++)
	{
		const unsigned source_y = flip_y ? 15u - y : y;
		uint8_t scratch[8];
		const uint8_t *line = TILE_ROW_BYTES(video.tiles, tile, source_y, scratch);
		uint8_t *out = &entry->pens[((cell_y * 16u + y) * TILE_PAGE_WIDTH + cell_x * 16u) / 2u];
		const uint8_t b0 = line[0], b1 = line[1], b2 = line[2], b3 = line[3];
		const uint8_t b4 = line[4], b5 = line[5], b6 = line[6], b7 = line[7];

		/* Transparent tile rows are common. All eight source bytes zero means
		   all sixteen destination pens are zero regardless of either flip bit. */
		if ((b0 | b1 | b2 | b3 | b4 | b5 | b6 | b7) == 0)
		{
			memset(out, 0, 8u);
			continue;
		}

		/* The hardware's byte order pairs columns as 0,2,1,3,4,6,5,7.
		   Expand two pens per output byte directly instead of doing sixteen
		   per-pixel table lookups and flip tests. */
		if (flip_x)
		{
			/* Each destination byte packs the low pen from the right-hand
			   source byte with the high pen from its left neighbour. */
			out[0] = (uint8_t)((b7 & 0x0fu) | (b6 & 0xf0u));
			out[1] = (uint8_t)((b6 & 0x0fu) | (b5 & 0xf0u));
			out[2] = (uint8_t)((b5 & 0x0fu) | (b4 & 0xf0u));
			out[3] = (uint8_t)((b4 & 0x0fu) | (b3 & 0xf0u));
			out[4] = (uint8_t)((b3 & 0x0fu) | (b2 & 0xf0u));
			out[5] = (uint8_t)((b2 & 0x0fu) | (b1 & 0xf0u));
			out[6] = (uint8_t)((b1 & 0x0fu) | (b0 & 0xf0u));
			out[7] = b0;
		}
		else
		{
			out[0] = (uint8_t)((b0 << 4) | (b0 >> 4));
			out[1] = (uint8_t)((b2 << 4) | (b2 >> 4));
			out[2] = (uint8_t)((b1 << 4) | (b1 >> 4));
			out[3] = (uint8_t)((b3 << 4) | (b3 >> 4));
			out[4] = (uint8_t)((b4 << 4) | (b4 >> 4));
			out[5] = (uint8_t)((b6 << 4) | (b6 >> 4));
			out[6] = (uint8_t)((b5 << 4) | (b5 >> 4));
			out[7] = (uint8_t)((b7 << 4) | (b7 >> 4));
		}
	}
	/* The PSP video path is single-threaded (worker count is zero); avoid an
	   LL/SC atomic in this tile decode hot path. */
#ifdef __PSP__
	tile_page_cell_decodes++;
#else
	__sync_fetch_and_add(&tile_page_cell_decodes, 1);
#endif
}

static tile_page_cache *tile_page_pixels(int page, int bank)
{
	tile_page_cache *oldest;
	if (!video.tile_count)
		return NULL;
	tile_page_lock();
	if (!tile_page_cache_start())
	{
		tile_page_unlock();
		return NULL; /* four-page working set unavailable: use the reference per-pixel path */
	}
	oldest = &tile_pages[0];
	for (int i = 0; i < tile_page_cache_slots; i++)
	{
		tile_page_cache *entry = &tile_pages[i];
		if (entry->valid && entry->page == page && entry->bank == bank)
		{
			entry->age = ++tile_page_age;
			++tile_page_hits;
			tile_page_unlock();
			return entry;
		}
		if (!entry->valid)
			oldest = entry;
		else if (oldest->valid && entry->age < oldest->age)
			oldest = entry;
	}
	++tile_page_misses;
	if (oldest->valid && oldest->page >= 0 && oldest->page < 128 &&
		tile_page_cached_refs[oldest->page] != 0)
		tile_page_cached_refs[oldest->page]--;
	oldest->page = page;
	oldest->bank = bank;
	oldest->age = ++tile_page_age;
	oldest->valid = true;
	if (page >= 0 && page < 128 && tile_page_cached_refs[page] != UINT8_MAX)
		tile_page_cached_refs[page]++;
	memset((void *)oldest->cell_state, 0, sizeof(oldest->cell_state));
	tile_page_unlock();
	return oldest;
}
#endif

#ifdef __PSP__
static tile_page_cache *tile_page_for_row(tile_cache *cache, int page, int bank)
{
	tile_page_cache *entry = cache->page_cache;
	if (entry && entry->valid && entry->page == page && entry->bank == bank)
		return entry;
	cache->page_cache = tile_page_pixels(page, bank);
	cache->cached_page = page;
	cache->cached_bank = bank;
	cache->page_line_key = UINT32_MAX;
	cache->page_line = NULL;
	return cache->page_cache;
}

/* Resolve one packed 8-byte source row within a 16x16 map cell. This is the hot
   path for both zoomed and unzoomed layer rasterization: the atomic READY check
   happens only when a scanline enters a new map cell, while all 16 samples reuse
   the pointer and color cached in tile_cache. */
static const uint8_t *tile_page_line_for_pixel(tile_cache *cache, tile_page_cache *entry, int y, int x)
{
	const unsigned row = (unsigned)y & 0xffu;
	const unsigned column = (unsigned)x & 0x1ffu;
	const unsigned cell_x = column >> 4;
	const unsigned local_cell = ((row >> 4) << 5) | cell_x;
	const uint32_t line_key = (row << 5) | cell_x;
	uint32_t state;

	/* Transient console overlays are deliberately not published into the shared
	   page cache. Leave those to the reference override path. */
	if (own_cell_marks && own_cell_marks[(uint32_t)entry->page * 512u + local_cell])
		return NULL;
	if (cache->page_line_key == line_key && cache->page_line != NULL)
		return cache->page_line;

	state = entry->cell_state[local_cell];
	if (state != 2)
	{
		if (__sync_bool_compare_and_swap(&entry->cell_state[local_cell], 0, 1))
		{
			decode_tile_cell(entry, local_cell);
			__sync_synchronize();
			entry->cell_state[local_cell] = 2;
		}
		else
		{
			do { state = entry->cell_state[local_cell]; } while (state == 1);
			if (state == 0)
				return tile_page_line_for_pixel(cache, entry, y, x);
		}
	}

	cache->page_line = &entry->pens[((size_t)row * TILE_PAGE_WIDTH + (size_t)cell_x * 16u) >> 1];
	cache->page_color = entry->colors[local_cell];	
	{
		const uint8_t *packed = cache->page_line;
		uint16_t opaque = 0;
		if ((packed[0] | packed[1] | packed[2] | packed[3] |
			 packed[4] | packed[5] | packed[6] | packed[7]) == 0)
		{
			/* The decoded row has no non-transparent pens. Do not expand its
			   palette or build per-pixel opacity bits just to feed an empty span. */
			memset(cache->page_pixels, 0, sizeof(cache->page_pixels));
			cache->page_opaque = 0;
		}
		else if (cache->output_lut)
		{
			const uint16_t *lut = cache->output_lut;
			const uint16_t color = cache->page_color;
			for (unsigned pair = 0; pair < 8; pair++)
			{
				const uint8_t value = packed[pair];
				const uint8_t pen0 = value & 0x0fu;
				const uint8_t pen1 = value >> 4;
				const uint16_t raw0 = pen0 ? (uint16_t)(color | pen0) : 0;
				const uint16_t raw1 = pen1 ? (uint16_t)(color | pen1) : 0;
				const uint16_t pixel0 = raw0 ? lut[raw0 & 0x3fffu] : 0;
				const uint16_t pixel1 = raw1 ? lut[raw1 & 0x3fffu] : 0;
				const unsigned column = pair << 1;
				cache->page_pixels[column] = pixel0;
				cache->page_pixels[column + 1u] = pixel1;
				opaque |= (uint16_t)(pixel0 != 0) << column;
				opaque |= (uint16_t)(pixel1 != 0) << (column + 1u);
			}
			cache->page_opaque = opaque;
		}
		else
		{
			const uint16_t color = cache->page_color;
			for (unsigned pair = 0; pair < 8; pair++)
			{
				const uint8_t value = packed[pair];
				const uint8_t pen0 = value & 0x0fu;
				const uint8_t pen1 = value >> 4;
				const uint16_t pixel0 = pen0 ? (uint16_t)(color | pen0) : 0;
				const uint16_t pixel1 = pen1 ? (uint16_t)(color | pen1) : 0;
				const unsigned column = pair << 1;
				cache->page_pixels[column] = pixel0;
				cache->page_pixels[column + 1u] = pixel1;
				opaque |= (uint16_t)(pixel0 != 0) << column;
				opaque |= (uint16_t)(pixel1 != 0) << (column + 1u);
			}
			cache->page_opaque = opaque;
		}
	}
	cache->page_line_key = line_key;
	return cache->page_line;
}

static uint16_t tile_page_pixel(tile_page_cache *entry, int y, int x)
{
	static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
	const unsigned row = (unsigned)y & 0xffu;
	const unsigned column = (unsigned)x & 0x1ffu;
	const unsigned cell_x = column >> 4;
	const unsigned cell_y = row >> 4;
	const unsigned local_cell = cell_y * 32u + cell_x;
	const uint32_t cell_index = (uint32_t)entry->page * 512u + local_cell;
	/* console_draw_frame() marks a small number of transient cells and clears the marks
	   immediately after drawing. Resolve those from the override word; all other cells
	   use the persistent decoded page. */
	if (own_cell_marks && own_cell_marks[cell_index])
	{
		const uint16_t cell = own_cell_words[cell_index];
		const uint32_t tile = ((uint32_t)entry->bank << 13 | (cell & 0x1fff)) % video.tile_count;
		const int source_y = (cell & 0x8000) ? 15 - (int)(row & 15u) : (int)(row & 15u);
		const int source_x = (cell & 0x4000) ? 15 - (int)(column & 15u) : (int)(column & 15u);
		uint8_t scratch[8];
		const uint8_t packed = TILE_ROW_BYTES(video.tiles, tile, source_y, scratch)[byte_of_column[source_x]];
		const uint8_t pen = (source_x & 1) ? (packed & 0x0f) : (packed >> 4);
		return pen ? (uint16_t)((((cell >> 4) & 0x1ffu) << 4) | pen) : 0;
	}
	{
		uint32_t state = entry->cell_state[local_cell];
		if (state != 2)
		{
			if (__sync_bool_compare_and_swap(&entry->cell_state[local_cell], 0, 1))
			{
				decode_tile_cell(entry, local_cell);
				__sync_synchronize();
				entry->cell_state[local_cell] = 2;
			}
			else
			{
				do { state = entry->cell_state[local_cell]; } while (state == 1);
				if (state == 0)
					return tile_page_pixel(entry, y, x);
			}
		}
		const size_t pixel = (size_t)row * TILE_PAGE_WIDTH + column;
		const uint8_t packed = entry->pens[pixel >> 1];
		const uint8_t pen = (pixel & 1u) ? (packed >> 4) : (packed & 0x0fu);
		if (!pen)
			return 0;
		return (uint16_t)(entry->colors[cell_y * 32u + cell_x] | pen);
	}
}
#endif

#ifdef __PSP__
/* Invalidate only the map cell written in video RAM. Page 127 also contains tilemap-chip
   registers, so writes there conservatively invalidate every decoded cell in that page. */
static void invalidate_tile_page_cells(unsigned page, unsigned cell, bool whole_page)
{
	if (!tile_pages || page >= 128u || tile_page_cached_refs[page] == 0)
		return;
	tile_page_lock();
	if (tile_page_cached_refs[page] == 0)
	{
		tile_page_unlock();
		return;
	}
	for (int i = 0; i < tile_page_cache_slots; i++)
		if (tile_pages[i].valid && tile_pages[i].page == (int)page)
		{
			if (whole_page)
			{
				for (unsigned c = 0; c < TILE_PAGE_CELLS; c++)
				{
					while (tile_pages[i].cell_state[c] == 1) { }
					tile_pages[i].cell_state[c] = 0;
				}
			}
			else if (cell < TILE_PAGE_CELLS)
			{
				while (tile_pages[i].cell_state[cell] == 1) { }
				tile_pages[i].cell_state[cell] = 0;
			}
		}
	tile_page_unlock();
}
#endif

static uint16_t page_pixel_cached(tile_cache *cache, int page, int bank, int y, int x,
                                  bool reuse_expanded_row)
{
#ifndef __PSP__
	(void)reuse_expanded_row;
#endif
#ifdef __PSP__
	tile_page_cache *page_cache = tile_page_for_row(cache, page, bank);
	if (page_cache)
	{
		/* Magnified layers sample the same source pixels repeatedly. Reuse the
		   row-expanded palette values that tile_span() already prepares instead
		   of extracting a nibble and doing a palette lookup for each copy. */
		if (reuse_expanded_row && tile_page_line_for_pixel(cache, page_cache, y, x) != NULL)
			return cache->page_pixels[(unsigned)x & 15u];
		const uint16_t pixel = tile_page_pixel(page_cache, y, x);
		return pixel && cache->output_lut ? cache->output_lut[pixel & 0x3fffu] : pixel;
	}
#endif
	static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
	const uint32_t index = (uint32_t)page << 9 | (uint32_t)(y >> 4) << 5 | (uint32_t)(x >> 4);

	if (index != cache->index)
	{
		const uint16_t cell = own_cell_marks && own_cell_marks[index] ? own_cell_words[index] : video_word(index);
		const uint32_t tile = (uint32_t)bank << 13 | (cell & 0x1fff);
		const int line = (cell & 0x8000) ? 15 - (y & 15) : (y & 15);

		cache->index = index;
		cache->color = (uint32_t)((cell >> 4) & 0x1ff) << 4;
		cache->line = TILE_ROW_BYTES(video.tiles, tile % video.tile_count, line, cache->line_store);
		cache->flip_x = (cell & 0x4000) != 0;
	}
	{
		const int column = cache->flip_x ? 15 - (x & 15) : (x & 15);
		const uint8_t value = cache->line[byte_of_column[column]];
		const int pen = (column & 1) ? (value & 0x0f) : (value >> 4);

		const uint16_t pixel = pen ? (uint16_t)(cache->color | (uint32_t)pen) : 0;
		return pixel && cache->output_lut ? cache->output_lut[pixel & 0x3fffu] : pixel;
	}
}

#ifdef __PSP__
/* The packed 8-byte pen row of a map cell (decoding the cell on first use), and its color in cache->page_color.
   NULL for the console's transient override cells. Unlike tile_page_line_for_pixel it expands nothing: tile_span
   turns the pens straight into output pixels, one pass over the run, with no 16-pixel staging copy. */
static const uint8_t *tile_page_packed_row(tile_cache *cache, tile_page_cache *entry, int y, int x)
{
	const unsigned row = (unsigned)y & 0xffu;
	const unsigned cell_x = ((unsigned)x & 0x1ffu) >> 4;
	const unsigned local_cell = ((row >> 4) << 5) | cell_x;
	uint32_t state;

	if (own_cell_marks && own_cell_marks[(uint32_t)entry->page * 512u + local_cell])
		return NULL;
	state = entry->cell_state[local_cell];
	if (state != 2)
	{
		if (__sync_bool_compare_and_swap(&entry->cell_state[local_cell], 0, 1))
		{
			decode_tile_cell(entry, local_cell);
			__sync_synchronize();
			entry->cell_state[local_cell] = 2;
		}
		else
		{
			do { state = entry->cell_state[local_cell]; } while (state == 1);
			if (state == 0)
				return tile_page_packed_row(cache, entry, y, x);
		}
	}
	cache->page_color = entry->colors[local_cell];
	return &entry->pens[((size_t)row * TILE_PAGE_WIDTH + (size_t)cell_x * 16u) >> 1];
}
#endif

/* A run of pixels along one cell's row of a tilemap's page: 'count' pixels from page column 'x' (0-511, the run stays
   inside its cell of 16), going right (dir 1) or left (dir -1), into 'out'; how many of them are transparent.
   A row of the tile with no pen at all is the whole run at once. */
static unsigned tile_span(tile_cache *cache, int page, int bank, int y, int x, int count, int dir, uint16_t *out)
{
#ifdef __PSP__
	tile_page_cache *page_cache = tile_page_for_row(cache, page, bank);
	if (page_cache)
	{
		const uint8_t *line = tile_page_packed_row(cache, page_cache, y, x);
		bool any = false;
		bool solid = true;
		if (line)
		{
			uint32_t w0, w1;
			memcpy(&w0, line, 4);
			memcpy(&w1, line + 4, 4);
			if ((w0 | w1) == 0)
			{
				memset(out, 0, (size_t)count * sizeof(*out));
				return 0;
			}
			{
				const uint16_t color = cache->page_color;
				const uint16_t *const lut = cache->output_lut;
				unsigned column = (unsigned)x & 15u;
				uint16_t any_bits = 0;
				uint16_t zero_seen = 0;

				for (int i = 0; i < count; i++, column += (unsigned)dir)
				{
					const unsigned pen = (line[column >> 1] >> ((column & 1u) << 2)) & 15u;
					uint16_t pixel = (uint16_t)(color | pen);
					if (pen == 0)
						pixel = 0;
					else if (lut)
						pixel = lut[pixel & 0x3fffu];
					out[i] = pixel;
					any_bits |= pixel;
					zero_seen |= (uint16_t)(pixel == 0);
				}
				any = any_bits != 0;
				solid = zero_seen == 0;
			}
		}
		else
		{
			for (int i = 0; i < count; i++)
			{
				const uint16_t raw = tile_page_pixel(page_cache, y, x + i * dir);
				const uint16_t pixel = raw && cache->output_lut ? cache->output_lut[raw & 0x3fffu] : raw;
				out[i] = pixel;
				any |= pixel != 0;
				solid &= pixel != 0;
			}
		}
		return (any ? FILL_ANY : 0) | (solid ? FILL_SOLID : 0);
	}
#endif
	static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
	const uint32_t index = (uint32_t)page << 9 | (uint32_t)(y >> 4) << 5 | (uint32_t)(x >> 4);
	int column = x & 15;
	bool any = false;
	bool solid = true;

	if (index != cache->index)
	{
		const uint16_t cell = own_cell_marks && own_cell_marks[index] ? own_cell_words[index] : video_word(index);
		const uint32_t tile = (uint32_t)bank << 13 | (cell & 0x1fff);
		const int line = (cell & 0x8000) ? 15 - (y & 15) : (y & 15);
		uint32_t first, second;

		cache->index = index;
		cache->color = (uint32_t)((cell >> 4) & 0x1ff) << 4;
		cache->line = TILE_ROW_BYTES(video.tiles, tile % video.tile_count, line, cache->line_store);
		cache->flip_x = (cell & 0x4000) != 0;
		memcpy(&first, cache->line, 4);
		memcpy(&second, cache->line + 4, 4);
		cache->blank = (first | second) == 0;
	}
	if (cache->blank)
	{
		memset(out, 0, (size_t)count * sizeof(*out));
		return 0;
	}
	for (int pixel = 0; pixel < count; pixel++, column += dir)
	{
		const int at = cache->flip_x ? 15 - column : column;
		const uint8_t value = cache->line[byte_of_column[at]];
		const uint8_t pen = (at & 1) ? (value & 0x0f) : (value >> 4);

		{
			const uint16_t raw = pen ? (uint16_t)(cache->color | (uint32_t)pen) : 0;
			out[pixel] = raw && cache->output_lut ? cache->output_lut[raw & 0x3fffu] : raw;
		}
		any |= pen != 0;
		solid &= pen != 0;
	}
	return (any ? FILL_ANY : 0) | (solid ? FILL_SOLID : 0);
}

/* ---- clip windows ---- */

/* Window 0-4 (0x60 + 8 each: left, top, right, bottom), with one past its right and bottom edges */
static void window_of(int number, bool flip, area *window)
{
	const uint32_t at = 0x60 + 8 * (uint32_t)number;
	const int left = video_register(at) & 0x1ff;
	const int top = video_register(at + 2) & 0xff;
	const int right = (video_register(at + 4) & 0x1ff) + 1;
	const int bottom = (video_register(at + 6) & 0xff) + 1;

	if (!flip)
	{
		window->left = left + video.side;
		window->right = right + video.side;
		if (video.side && left == 0 && right >= 320)
		{
			window->left = 0;
			window->right = video.visible.right + 1;
		}
		window->top = top;
		window->bottom = bottom;
	}
	else
	{
		window->left = video.visible.right + 1 - right;
		window->right = video.visible.right + 1 - left;
		window->top = video.visible.bottom + 1 - bottom;
		window->bottom = video.visible.bottom + 1 - top;
	}
}

static void sort_by_left(const area *windows, int *order)
{
	for (int index = 1; index < 5; index++)
	{
		const int key = order[index];
		int place = index - 1;

		while (place >= 0 && windows[order[place]].left > windows[key].left)
		{
			order[place + 1] = order[place];
			place--;
		}
		order[place + 1] = key;
	}
}

/* The list for a set of windows: taken from left to right, a window that starts inside the last run
   stretches it */
static void merge_windows(uint16_t *list, const area *windows, const int *order, int set, const area *edges)
{
	uint16_t *end = list;

	*end++ = (uint16_t)edges->left;
	for (int index = 0; index < 5; index++)
	{
		const area *window = &windows[order[index]];

		if (!bit((uint32_t)set, order[index]))
			continue;
		if (end != list + 1 && window->left <= end[-1])
		{
			if (window->right > end[-1])
				end[-1] = (uint16_t)window->right;
		}
		else
		{
			*end++ = (uint16_t)window->left;
			*end++ = (uint16_t)window->right;
		}
	}
	*end = (uint16_t)edges->right;
}

/* Windows 2 and 3 can take their columns from the line table instead, row by row (0xFFFF: none) */
static void line_window(int number, int line, bool flip, uint32_t table, const area *edges, area *window, int *crossing)
{
	const uint16_t left = video_word(table + 0x100 * (uint32_t)(number - 2) + (uint32_t)line);
	const uint16_t right = video_word(table + 0x200 + 0x100 * (uint32_t)(number - 2) + (uint32_t)line);

	if (left == 0xffff || right == 0xffff)
		*crossing &= ~(1 << number);
	else if (!flip)
	{
		window->left = (left & 0x1ff) + video.side;
		window->right = (right & 0x1ff) + 1 + video.side;
		if (video.side && (left & 0x1ff) == 0 && (right & 0x1ff) + 1 >= 320)
		{
			window->left = 0;
			window->right = video.visible.right + 1;
		}
	}
	else
	{
		window->left = video.visible.right + 1 - ((right & 0x1ff) + 1);
		window->right = video.visible.right + 1 - (left & 0x1ff);
	}
	clip_area(window, edges);
	if (window->left >= window->right)
		*crossing &= ~(1 << number);
}

/* A layer's runs: 'selected' picks windows 0-4. The first run of each row is drawn when the layer draws
   outside its windows (or has them off), and the runs alternate from there. */
static bool find_clip_runs(bool enabled, bool outside, int selected, clip_runs *runs)
{
	const bool flip = bit(video_register(0x00), 9);
	const uint16_t line_control = video_register(0x04);
	const bool line_windows = bit(line_control, 4) || bit(line_control, 5);
	const area edges = { video.visible.left, video.visible.right + 1, video.visible.top, video.visible.bottom + 1 };
	area windows[5];
	int order[5];

	memset(runs, 0, sizeof(*runs));
	runs->lists[0][0] = (uint16_t)edges.left;
	runs->lists[0][1] = (uint16_t)edges.right;
	if (!enabled)
		return true;

	for (int number = 0; number < 5; number++)
	{
		window_of(number, flip, &windows[number]);
		clip_area(&windows[number], &edges);
		order[number] = number;
	}
	sort_by_left(windows, order);
	for (int set = 1; set < 32; set++)
		if (set & selected)
			merge_windows(runs->lists[set], windows, order, set, &edges);

	for (int y = edges.top; y < edges.bottom; y++)
	{
		int crossing = 0;
		area row_windows[5];
		int row_order[5];

		for (int number = 0; number < 5; number++)
			if (bit((uint32_t)selected, number) && y >= windows[number].top && y < windows[number].bottom)
				crossing |= 1 << number;
		if (!line_windows)
		{
			runs->list_of_row[y] = (uint8_t)crossing;
			continue;
		}

		for (int number = 0; number < 5; number++)
		{
			row_windows[number] = windows[number];
			row_order[number] = number;
		}
		for (int number = 2; number <= 3; number++)
			if (bit(line_control, number + 2) && bit((uint32_t)selected, number))
				line_window(number, flip ? video.visible.bottom - y : y, flip, (uint32_t)(line_control >> 10) * 0x400,
					&edges, &row_windows[number], &crossing);
		sort_by_left(row_windows, row_order);
		merge_windows(runs->lists[32 + y], row_windows, row_order, crossing, &edges);
		runs->list_of_row[y] = (uint8_t)(32 + y);
	}
	return outside;
}

/* One row of a layer through its runs, which alternate between drawn and cleared starting with 'drawn'.
   Overlapping windows can make a run start before the last one ended: it is drawn again. 'fill' makes the pixels
   [first, end) of the row and says how many of them are transparent. */
typedef unsigned (*fill_source)(void *row, uint16_t *pixels, int first, int end);

static void draw_row(layer *out, int y, const uint16_t *runs, bool drawn, fill_source fill, void *row)
{
	uint16_t *pixels = layer_row(out, y);
	bool any = false;
	bool solid = true;

	for (;; runs++, drawn = !drawn)
	{
		const int end = runs[1] < WIDTH ? runs[1] : WIDTH;
		const int first = runs[0];
		if (first < end)
		{
			if (drawn)
			{
				const unsigned flags = fill(row, pixels, first, end);
				any |= (flags & FILL_ANY) != 0;
				solid &= (flags & FILL_SOLID) != 0;
			}
			else
			{
				memset(pixels + first, 0, (size_t)(end - first) * sizeof(*pixels));
				if (end > video.visible.left && first <= video.visible.right)
					solid = false;
			}
		}
		if (runs[1] > video.visible.right)
			break;
	}
	out->empty[y] = !any;
	out->solid[y] = solid;
}

/* ---- the layers ---- */

/* The four pages of tilemap 0-3 (upper left, upper right, lower left, lower right) and its tile bank */
static int pages_of(int number, int *pages)
{
	const uint16_t upper = video_register(0x40 + 4 * (uint32_t)number);
	const uint16_t lower = video_register(0x42 + 4 * (uint32_t)number);

	pages[0] = upper & 0x7f;
	pages[1] = (upper >> 8) & 0x7f;
	pages[2] = lower & 0x7f;
	pages[3] = (lower >> 8) & 0x7f;
	return (s32_board.tilebank_external & 1) << 1 | ((video_register(0x00) >> 10) & 1);
}

/* Register 0x00 flips tilemap 0-3 against the whole screen's flip (bit 9); bit 8 keeps them from
   flipping vertically */
static void flips_of(int number, bool *flip_x, bool *flip_y)
{
	const uint16_t control = video_register(0x00);
	const bool screen_flip = bit(control, 9);
	const bool layer_flip = bit(control, number);

	*flip_x = layer_flip ? !screen_flip : screen_flip;
	*flip_y = (layer_flip && !bit(control, 8)) ? !screen_flip : screen_flip;
}

typedef struct zoomed_row
{
	int pages[2];       /* left and right page of the row's half */
	int bank;
	int line;           /* the row within the pages */
	uint32_t x_start;   /* source column at the left edge, 12.20 */
	uint32_t x_step;
	tile_cache cache;
} zoomed_row;

static unsigned fill_zoomed(void *source, uint16_t *pixels, int first, int end)
{
	zoomed_row *row = (zoomed_row *)source;
	uint32_t column = row->x_start + row->x_step * (uint32_t)(first - video.visible.left);
	bool any = false;
	bool solid = true;

	if (row->x_step == 0x100000u || row->x_step == 0u - 0x100000u)
	{
		/* not zoomed: whole runs of a cell, as a scrolled layer's */
		const int dir = row->x_step == 0x100000u ? 1 : -1;
		int x = first;

		while (x < end)
		{
			const int at = (int)((column >> 20) & 0x1ff);
			int run = dir > 0 ? 16 - (at & 15) : (at & 15) + 1;

			if (run > end - x)
				run = end - x;
			const unsigned flags = tile_span(&row->cache, row->pages[(column >> 29) & 1], row->bank, row->line, at, run, dir, pixels + x);
			any |= (flags & FILL_ANY) != 0;
			solid &= (flags & FILL_SOLID) != 0;
			x += run;
			column += (uint32_t)(run * dir) << 20;
		}
		return (any ? FILL_ANY : 0) | (solid ? FILL_SOLID : 0);
	}
	/* Zoomed: expand each 16-pixel source cell once (tile_span), then resample every output pixel that lands in it
	   with a plain table read, instead of a full tile lookup per output pixel. */
	{
		const uint32_t step = row->x_step;
		int x = first;

		while (x < end)
		{
			const uint32_t cell_id = column >> 24;    /* page half and cell column */
			uint16_t cell[16];
			uint16_t acc_any = 0;
			bool acc_solid = true;

			tile_span(&row->cache, row->pages[(column >> 29) & 1], row->bank, row->line,
				(int)((column >> 20) & 0x1f0), 16, 1, cell);
			do
			{
				const uint16_t pixel = cell[(column >> 20) & 15];
				pixels[x] = pixel;
				acc_any |= pixel;
				acc_solid &= pixel != 0;
				x++;
				column += step;
			} while (x < end && (column >> 24) == cell_id);
			any |= acc_any != 0;
			solid &= acc_solid;
		}
		return (any ? FILL_ANY : 0) | (solid ? FILL_SOLID : 0);
	}
}

/* What NBG0 or NBG1 draws with, the same on every row: the source at the top row, and how it moves */
typedef struct zoomed_layer
{
	int number;
	int pages[4];
	int bank;
	bool first_drawn;
	uint32_t x_start;
	uint32_t x_step;
	uint32_t source_y;  /* at the top row, 12.20 */
	uint32_t y_step;
} zoomed_layer;

static void draw_zoomed_rows(void *context, int first, int last)
{
	const zoomed_layer *zoomed = (const zoomed_layer *)context;

	for (int y = first; y <= last; y++)
	{
		const uint32_t source_y = zoomed->source_y + (uint32_t)(y - video.visible.top) * zoomed->y_step;
		const int half = (source_y >> 27) & 2;
		zoomed_row row = {
			.pages = { zoomed->pages[half], zoomed->pages[half + 1] },
			.bank = zoomed->bank, .line = (source_y >> 20) & 0xff,
			.x_start = zoomed->x_start, .x_step = zoomed->x_step,
			.cache = { .index = 0xffffffffu }
		};
#ifdef __PSP__
		row.cache.page_line_key = UINT32_MAX;
		row.cache.output_lut = video.layers[LAYER_NBG0 + zoomed->number].output_lut;
#endif

		draw_row(&video.layers[LAYER_NBG0 + zoomed->number], y, video.runs.lists[video.runs.list_of_row[y]],
			zoomed->first_drawn, fill_zoomed, &row);
	}
}

/* NBG0 and NBG1: scrolled (with a fraction) and zoomed about a center. The steps are screen pixels per
   source pixel (0x200 = 1); the source moves by their reciprocal, in 12.20. */
#ifdef __PSP__
typedef struct gu_layer_lut_cache
{
	bool valid;
	uint32_t palette_epoch;
	uint16_t control, blend, offset_control;
	uint16_t offsets[3];
	uint16_t capacity;
	uint16_t *colors;
} gu_layer_lut_cache;
static gu_layer_lut_cache gu_layer_luts[LAYERS];
/* A palette write must not invalidate every precoloured layer.  Each layer only
   samples a bounded interval of palette RAM, selected by its mixer palette base
   and shift.  Keep an independent generation for each interval so a palette
   animation in one bank does not force unrelated layers through the rasterizer. */
static uint32_t gu_layer_palette_epoch[LAYERS] = { 1, 1, 1, 1, 1, 1, 1, 1 };
static uint32_t gu_sprite_palette_epoch[16] = {
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
};
static uint32_t layer_raster_content_epoch[LAYERS] = { 1, 1, 1, 1, 1, 1, 1, 1 };

static unsigned gu_layer_pixel_count(int layer_index)
{
	/* Raw values produced by the pixel generators before palette lookup. */
	return layer_index == LAYER_BITMAP ? 0x4000u :
		(layer_index == LAYER_TEXT ? 0x0800u : 0x2000u);
}

static bool gu_palette_mapping_uses_index(uint16_t control, unsigned raw_max, uint32_t palette_index)
{
	const unsigned shift = (control >> 8) & 3u;
	const unsigned span = (((raw_max >> shift) & 0xfff0u) + (raw_max & 0x0fu) + 1u);
	const unsigned base = (control & 0x00f0u) << 6;
	return ((palette_index - base) & 0x3fffu) < span;
}

static bool gu_layer_uses_palette_index(int layer_index, uint32_t palette_index)
{
	const uint32_t control_offset = layer_index == LAYER_BACKDROP ? 0x2c : 0x20 + 2u * (uint32_t)layer_index;
	return gu_palette_mapping_uses_index(mixer_register(control_offset),
		gu_layer_pixel_count(layer_index) - 1u, palette_index);
}

static const uint16_t *gu_prepare_layer_lut(int layer_index)
{
	gu_layer_lut_cache *cache = &gu_layer_luts[layer_index];
	const bool backdrop = layer_index == LAYER_BACKDROP;
	const uint16_t control = mixer_register(backdrop ? 0x2c : 0x20 + 2 * (uint32_t)layer_index);
	const uint16_t blend = backdrop ? mixer_register(0x3e) : mixer_register(0x30 + 2 * (uint32_t)layer_index);
	const uint16_t offset_control = mixer_register(0x3e);
	const uint8_t offset_set = color_offsets(bit(offset_control, backdrop ? 8 : layer_index), bit(blend, 14));
	int offsets[3];
	uint16_t offset_keys[3];
	for (int channel = 0; channel < 3; channel++)
	{
		offsets[channel] = offset_set == 2 ? 0 : sign_extend(mixer_register((offset_set == 0 ? 0x40 : 0x46) + 2 * (uint32_t)channel), 6);
		offset_keys[channel] = (uint16_t)offsets[channel];
	}
	const int key_changed = !cache->valid || cache->palette_epoch != gu_layer_palette_epoch[layer_index] ||
		cache->control != control || cache->blend != blend || cache->offset_control != offset_control ||
		memcmp(cache->offsets, offset_keys, sizeof(offset_keys)) != 0;
	const unsigned pixel_count = gu_layer_pixel_count(layer_index);
	if (cache->capacity < pixel_count)
	{
		uint16_t *colors = (uint16_t *)realloc(cache->colors,
			(size_t)pixel_count * sizeof(*colors));
		if (!colors)
		{
			cache->valid = false;
			return NULL;
		}
		cache->colors = colors;
		cache->capacity = (uint16_t)pixel_count;
	}
	if (key_changed)
	{
		const unsigned palette_base = (control & 0x00f0u) << 6;
		const unsigned shift = (control >> 8) & 3u;
		/* Do not expand entries that this layer's pixel generator cannot index. */
		for (unsigned pixel = 0; pixel < pixel_count; pixel++)
		{
			const unsigned palette_index = (palette_base + (((pixel >> shift) & 0xfff0u) + (pixel & 0x0fu))) & 0x3fffu;
			const uint16_t color = s32_board.palette[palette_index] & 0x7fffu;
			int red = (color & 31) + offsets[0];
			int green = ((color >> 5) & 31) + offsets[1];
			int blue = ((color >> 10) & 31) + offsets[2];
			red = red < 0 ? 0 : (red > 31 ? 31 : red);
			green = green < 0 ? 0 : (green > 31 ? 31 : green);
			blue = blue < 0 ? 0 : (blue > 31 ? 31 : blue);
			cache->colors[pixel] = (uint16_t)(0x8000u | red | (green << 5) | (blue << 10));
		}
		if (!backdrop) cache->colors[0] = 0;
		cache->palette_epoch = gu_layer_palette_epoch[layer_index];
		cache->control = control; cache->blend = blend; cache->offset_control = offset_control;
		memcpy(cache->offsets, offset_keys, sizeof(offset_keys));
		cache->valid = true;
	}
	return cache->colors;
}

static bool gu_layer_frame_supported(void)
{
	/* Layers are always drawn from the GE's own textures: the cache serves every scene, including ones that fade
	   or blend with colour offsets (the blend of clipped 5-bit values is what the GE path does everywhere). */
	return gu_compositor && gu_layer_targets_lock && gu_layer_targets_unlock;
}
#endif

static void draw_zoomed(int number);
static void draw_scrolled(int number);
static int draw_layers(int mask);

#ifdef __PSP__
/* ---- tilemap layers the GE draws ----
   NBG0-3 are 16x16 cells on a grid that scrolls: each visible cell is one textured quad from the tile atlas, its
   pens colored by the layer's palette table. NBG2 and NBG3 are drawn this way in every state (row scroll, row select,
   per-row windows, clip windows, flips: see gu_plan_bands); NBG0 and NBG1 with a clip window of more than 8
   rectangles, or in states the planner below does not take, are still rasterized by the CPU. */
typedef struct gu_tile_candidate
{
	uint16_t color, page, slot;
	int16_t x, y, w, h;
	bool flip_x, flip_y;
} gu_tile_candidate;

static uint64_t gu_tile_rejects[32];       /* by the return in gu_plan_tile_layer that sent a layer to the CPU */
static const s32_video_gu_tile_layer *gu_reject(int which)
{
	gu_tile_rejects[which & 31]++;
	return NULL;
}
void s32_video_gu_tile_rejects_read_reset(uint64_t out[32])
{
	memcpy(out, gu_tile_rejects, sizeof(gu_tile_rejects));
	memset(gu_tile_rejects, 0, sizeof(gu_tile_rejects));
}

static int64_t gu_floor_div(int64_t n, int64_t d)
{
	int64_t q = n / d;
	if (n % d != 0 && ((n < 0) != (d < 0)))
		q--;
	return q;
}

/* The screen pixels [first, end) of an axis whose source (12.20: a + pixel * s) lies in [low, high) */
static void gu_axis_span(int64_t a, int64_t s, int64_t low, int64_t high, int *first, int *end)
{
	if (s > 0)
	{
		*first = (int)(-gu_floor_div(a - low, s));
		*end = (int)(-gu_floor_div(a - high, s));
	}
	else
	{
		*first = (int)gu_floor_div(high - a, s) + 1;
		*end = (int)gu_floor_div(low - a, s) + 1;
	}
}

static s32_video_gu_tile gu_tiles[2][S32_VIDEO_GU_TILE_MAX];          /* NBG0 and NBG1 */
static s32_video_gu_tile_run gu_tile_runs[2][S32_VIDEO_GU_TILE_MAX];
/* NBG2 and NBG3 take their cells and runs from one pool, a layer after the other within a frame (reset before the
   frame's layers are planned): a row-scrolled layer can need thousands of cells, and rarely both do */
static s32_video_gu_tile gu_pool_tiles[S32_VIDEO_GU_BAND_TILE_MAX];
static s32_video_gu_tile_run gu_pool_runs[S32_VIDEO_GU_TILE_MAX];
static int gu_pool_tiles_used, gu_pool_runs_used;
static s32_video_gu_tile_layer gu_tile_layers[4];
static const s32_video_gu_tile_layer *gu_tile_surface_layers[LAYERS];   /* this frame's, by layer */
static uint32_t gu_tile_surface_hash[LAYERS];
static int gu_ge_mask;
static uint64_t gu_tile_layers_drawn, gu_tile_cells_drawn, gu_tile_cpu_frames[4];

void s32_video_gu_tile_layers_read_reset(uint64_t *layers, uint64_t *cells, uint64_t cpu_frames[4])
{
	*layers = gu_tile_layers_drawn;
	*cells = gu_tile_cells_drawn;
	gu_tile_layers_drawn = gu_tile_cells_drawn = 0;
	for (int i = 0; i < 4; i++)
	{
		cpu_frames[i] = gu_tile_cpu_frames[i];
		gu_tile_cpu_frames[i] = 0;
	}
}

static int gu_tile_compare(const void *a, const void *b)
{
	const gu_tile_candidate *left = (const gu_tile_candidate *)a;
	const gu_tile_candidate *right = (const gu_tile_candidate *)b;

	if (left->color != right->color)
		return left->color < right->color ? -1 : 1;
	if (left->page != right->page)
		return left->page < right->page ? -1 : 1;
	return 0;
}

/* ---- NBG2 and NBG3 in bands ----
   Row by row, NBG2 and NBG3 can take their source column (row scroll) and source row (row select) from the line
   table, and their clip windows can differ from row to row. The picture is cut into bands: runs of screen rows with
   the same source column offset, the same drawn spans, and source rows that follow one another (+1 a row, -1 with
   the picture flipped vertically). A band is the plain layer, 1 texel to 1 pixel, seen through its rows and spans, so
   its cells become quads cropped to them (a crop is a shift of the texture coordinates) and every pixel of the
   picture is in exactly one quad: nothing is drawn twice, which a blended layer needs. The quads are grouped by
   (color, page) with a counting pass: thousands of them would be slow to sort. */
typedef struct gu_band
{
	int16_t y0, y1;             /* the screen rows [y0, y1) */
	int16_t a;                  /* the source pixel at screen column 0, 0-1023 (the picture flipped: falling as the column rises) */
	int16_t source;             /* the source row at y0, 0-511; the later rows follow it by +1 or -1 */
	uint16_t span_count;
	uint16_t spans[9][2];       /* the screen columns [first, end) drawn */
} gu_band;

typedef struct gu_group         /* the quads of one color on one atlas page */
{
	uint16_t key;               /* color << 4 | page */
	uint16_t count, offset, fill;
} gu_group;

static int gu_group_compare(const void *a, const void *b)
{
	const gu_group *left = (const gu_group *)a;
	const gu_group *right = (const gu_group *)b;

	return (int)left->key - (int)right->key;
}

/* The columns of row 'y' the layer is drawn in, as the CPU raster's draw_row takes them: up to 9 spans */
static int gu_row_spans(int y, bool clipped, bool first_drawn, int width, uint16_t spans[9][2])
{
	uint8_t covered[S32_VIDEO_MAX_WIDTH];
	const uint16_t *runs;
	bool drawn = first_drawn;
	int n = 0;

	if (!clipped)
	{
		spans[0][0] = 0;
		spans[0][1] = (uint16_t)width;
		return 1;
	}
	runs = video.runs.lists[video.runs.list_of_row[y]];
	memset(covered, 0, sizeof(covered));
	for (;; runs++, drawn = !drawn)
	{
		const int end = runs[1] < WIDTH ? runs[1] : WIDTH;
		const int first = runs[0];

		if (first < end)
			memset(covered + first, drawn ? 1 : 0, (size_t)(end - first));
		if (runs[1] > video.visible.right)
			break;
	}
	for (int x = 0; x < width && n < 9; x++)
		if (covered[x])
		{
			int e = x;

			while (e < width && covered[e])
				e++;
			spans[n][0] = (uint16_t)x;
			spans[n][1] = (uint16_t)e;
			n++;
			x = e;
		}
	return n;
}

/* NBG 'number' (2 or 3) as a GE tile layer in bands. x0 is the source pixel at screen column 0 before the row's
   offset (flip included), y_scroll the layer's source row at screen row 0 before the picture's flip. It does not
   refuse a state of the layer; a layer with more quads than the pool has loses the surplus (groups that do not fit
   are dropped whole). */
static const s32_video_gu_tile_layer *gu_plan_bands(int number, const int pages[4], int bank, bool flip_x, bool flip_y,
	int x0, int y_scroll, bool row_scroll, bool row_select, uint16_t line_control, uint32_t *hash_out)
{
	static gu_band bands[S32_VIDEO_HEIGHT];
	static gu_group groups[S32_VIDEO_GU_TILE_MAX];
	static uint16_t group_of_key[8192];       /* group number + 1 by key; all 0 outside this function */
	const uint8_t *atlas = s32_tile_atlas();
	const uint32_t table = (uint32_t)(line_control >> 10) * 0x400 + 0x100 * (uint32_t)(number - 2);
	const bool clipped = bit(video_register(0x02), 11 + number);
	const bool first_drawn = find_clip_runs(clipped, bit(video_register(0x02), 6 + number),
		(video_register(0x06) >> (4 * number)) & 0x0f, &video.runs);
	const int width = video.visible.right + 1;
	const int dir = flip_y ? -1 : 1;
	const int tile_room = S32_VIDEO_GU_BAND_TILE_MAX - gu_pool_tiles_used;
	const int run_room = S32_VIDEO_GU_TILE_MAX - gu_pool_runs_used;
	s32_video_gu_tile *tiles = gu_pool_tiles + gu_pool_tiles_used;
	s32_video_gu_tile_run *runs = gu_pool_runs + gu_pool_runs_used;
	const uint16_t *lut;
	int band_count = 0;
	int group_count = 0;
	int tile_count = 0;
	int run_count = 0;
	int prev_source = 0;
	uint32_t hash = 2166136261u;

	if (!atlas)
		return gu_reject(1);
	for (int y = video.visible.top; y <= video.visible.bottom; y++)
	{
		const int line = flip_y ? video.visible.bottom - y : y;
		const int a = (x0 + (row_scroll ? (int)(video_word(table + (uint32_t)line) & 0x3ffu) : 0)) & 0x3ff;
		const int source = row_select ? (y_scroll + (int)video_word(table + 0x200u + (uint32_t)line)) & 0x1ff
			: (y_scroll + line) & 0x1ff;
		uint16_t spans[9][2];
		const int span_count = gu_row_spans(y, clipped, first_drawn, width, spans);
		gu_band *band = band_count > 0 ? &bands[band_count - 1] : NULL;

		if (band && band->a == a && source == ((prev_source + dir) & 0x1ff) && (int)band->span_count == span_count &&
			memcmp(band->spans, spans, (size_t)span_count * sizeof(spans[0])) == 0)
			band->y1 = (int16_t)(y + 1);
		else
		{
			band = &bands[band_count++];
			band->y0 = (int16_t)y;
			band->y1 = (int16_t)(y + 1);
			band->a = (int16_t)a;
			band->source = (int16_t)source;
			band->span_count = (uint16_t)span_count;
			memcpy(band->spans, spans, (size_t)span_count * sizeof(spans[0]));
		}
		prev_source = source;
	}
	lut = gu_prepare_layer_lut(LAYER_NBG0 + number);
	if (!lut)
		return gu_reject(5);

	/* pass 0 counts the quads of each (color, page); between the passes the groups are put in order and given their
	   place in the pool; pass 1 writes the quads there */
	for (int pass = 0; pass < 2; pass++)
	{
		if (pass == 1)
		{
			qsort(groups, (size_t)group_count, sizeof(groups[0]), gu_group_compare);
			for (int g = 0; g < group_count; g++)
			{
				gu_group *item = &groups[g];

				group_of_key[item->key] = (uint16_t)(g + 1);
				item->fill = 0;
				if (item->count == 0)       /* its cells fell outside every span */
					item->offset = 0xffffu;
				else if (run_count < run_room && tile_count + (int)item->count <= tile_room)
				{
					item->offset = (uint16_t)tile_count;
					tile_count += item->count;
					runs[run_count].color = (uint16_t)(item->key >> 4);
					runs[run_count].page = (uint16_t)(item->key & 15u);
					runs[run_count].first = item->offset;
					runs[run_count].count = item->count;
					run_count++;
				}
				else
					item->offset = 0xffffu;
			}
		}
		for (int index = 0; index < band_count; index++)
		{
			const gu_band *band = &bands[index];
			const int rows = band->y1 - band->y0;
			const int source = band->source;
			const int a = band->a;
			const int low_source = dir > 0 ? source : source - (rows - 1);
			const int high_source = dir > 0 ? source + rows - 1 : source;
			const int low_pixel = flip_x ? a - (width - 1) : a;
			const int high_pixel = flip_x ? a : a + (width - 1);

			for (int row = low_source >> 4; row <= high_source >> 4; row++)
			{
				const unsigned v = (unsigned)(row * 16) & 0x1ffu;
				const int cy0 = dir > 0 ? band->y0 + 16 * row - source : band->y0 + source - 16 * row - 15;
				const int ny0 = cy0 > band->y0 ? cy0 : band->y0;
				const int ny1 = cy0 + 16 < band->y1 ? cy0 + 16 : band->y1;

				for (int column = low_pixel >> 4; column <= high_pixel >> 4; column++)
				{
					const unsigned map_column = ((unsigned)(column * 16) & 0x3ffu) >> 4;
					const int page = pages[((v >> 8) & 1u) * 2u + (map_column >> 5)];
					const uint32_t cell_index = (uint32_t)page * 512u + ((v >> 4) & 15u) * 32u + (map_column & 31u);
					const uint16_t cell = own_cell_marks && own_cell_marks[cell_index] ? own_cell_words[cell_index] : video_word(cell_index);
					const uint32_t tile = ((uint32_t)bank << 13 | (cell & 0x1fffu)) & 0x3fffu;    /* 16384 tiles */
					const unsigned key = (((unsigned)(cell >> 4) & 0x1ffu) << 4) | (unsigned)(tile >> 10);
					const int cx0 = flip_x ? a - column * 16 - 15 : column * 16 - a;
					gu_group *group = NULL;

					if (s32_video_cell_blank(cell))
						continue;
					if (pass == 0)
					{
						if (group_of_key[key] == 0)
						{
							if (group_count >= S32_VIDEO_GU_TILE_MAX)
								continue;
							groups[group_count].key = (uint16_t)key;
							groups[group_count].count = 0;
							group_of_key[key] = (uint16_t)(++group_count);
						}
						group = &groups[group_of_key[key] - 1];
					}
					else
					{
						if (group_of_key[key] == 0)
							continue;
						group = &groups[group_of_key[key] - 1];
						if (group->offset == 0xffffu)
							continue;
					}
					for (unsigned k = 0; k < band->span_count; k++)
					{
						const int nx0 = cx0 > band->spans[k][0] ? cx0 : band->spans[k][0];
						const int nx1 = cx0 + 16 < band->spans[k][1] ? cx0 + 16 : band->spans[k][1];

						if (nx0 >= nx1 || ny0 >= ny1)
							continue;
						if (pass == 0)
							group->count++;
						else
						{
							const bool tile_flip_x = ((cell & 0x4000u) != 0) != flip_x;
							const bool tile_flip_y = ((cell & 0x8000u) != 0) != (dir < 0);
							const unsigned slot = tile & 1023u;
							const int ub = (int)(slot & 31u) * 16;
							const int vb = (int)(slot >> 5) * 16;
							const int du0 = nx0 - cx0, du1 = nx1 - cx0;
							const int dv0 = ny0 - cy0, dv1 = ny1 - cy0;
							s32_video_gu_tile *out = &tiles[group->offset + group->fill++];

							out->x = (int16_t)nx0;
							out->y = (int16_t)ny0;
							out->w = (int16_t)(nx1 - nx0);
							out->h = (int16_t)(ny1 - ny0);
							out->u0 = (uint16_t)(tile_flip_x ? ub + 16 - du0 : ub + du0);
							out->u1 = (uint16_t)(tile_flip_x ? ub + 16 - du1 : ub + du1);
							out->v0 = (uint16_t)(tile_flip_y ? vb + 16 - dv0 : vb + dv0);
							out->v1 = (uint16_t)(tile_flip_y ? vb + 16 - dv1 : vb + dv1);
						}
					}
				}
			}
		}
	}
	for (int r = 0; r < run_count; r++)
	{
		hash = (hash ^ runs[r].color) * 16777619u;
		hash = (hash ^ runs[r].page) * 16777619u;
		for (unsigned k = 0; k < runs[r].count; k++)
		{
			const s32_video_gu_tile *t = &tiles[runs[r].first + k];

			hash = (hash ^ (uint32_t)(uint16_t)t->x) * 16777619u;
			hash = (hash ^ (uint32_t)(uint16_t)t->y) * 16777619u;
			hash = (hash ^ (uint32_t)(uint16_t)t->w) * 16777619u;
			hash = (hash ^ (uint32_t)(uint16_t)t->h) * 16777619u;
			hash = (hash ^ t->u0) * 16777619u;
			hash = (hash ^ t->v0) * 16777619u;
			hash = (hash ^ t->u1) * 16777619u;
			hash = (hash ^ t->v1) * 16777619u;
		}
	}
	for (int g = 0; g < group_count; g++)
		group_of_key[groups[g].key] = 0;
	gu_tile_layers[number].lut = lut;
	gu_tile_layers[number].atlas = atlas;
	gu_tile_layers[number].tiles = tiles;
	gu_tile_layers[number].runs = runs;
	gu_tile_layers[number].run_count = run_count;
	gu_tile_layers[number].clip_count = 0;
	gu_pool_tiles_used += tile_count;
	gu_pool_runs_used += run_count;
	gu_tile_layers_drawn++;
	gu_tile_cells_drawn += (uint64_t)tile_count;
	*hash_out = hash ? hash : 1u;
	return &gu_tile_layers[number];
}

/* A layer that draws nothing (its clip windows leave no pixel) */
static const s32_video_gu_tile_layer *gu_empty_tile_layer(int number, uint32_t *hash_out)
{
	const uint16_t *lut = gu_prepare_layer_lut(LAYER_NBG0 + number);

	if (!lut)
		return gu_reject(5);
	gu_tile_layers[number].lut = lut;
	gu_tile_layers[number].atlas = s32_tile_atlas();
	gu_tile_layers[number].tiles = gu_pool_tiles + gu_pool_tiles_used;
	gu_tile_layers[number].runs = gu_pool_runs + gu_pool_runs_used;
	gu_tile_layers[number].run_count = 0;
	gu_tile_layers[number].clip_count = 0;
	gu_tile_layers_drawn++;
	*hash_out = 1u;
	return &gu_tile_layers[number];
}

/* NBG 'number' as a GE tile layer, or NULL: the frame needs the CPU raster for it */
static const s32_video_gu_tile_layer *gu_plan_tile_layer(int number, uint32_t *hash_out)
{
	static gu_tile_candidate candidates[S32_VIDEO_GU_TILE_MAX];
	const uint8_t *atlas = s32_tile_atlas();
	int pages[4];
	int bank;
	bool flip_x, flip_y;
	int x0, y0;
	int count = 0;
	int run_count = 0;
	uint32_t hash = 2166136261u;
	const uint16_t *lut;
	s32_video_gu_tile *tiles = number < 2 ? gu_tiles[number] : gu_pool_tiles + gu_pool_tiles_used;
	s32_video_gu_tile_run *runs = number < 2 ? gu_tile_runs[number] : gu_pool_runs + gu_pool_runs_used;
	const int tile_room = number < 2 ? S32_VIDEO_GU_TILE_MAX : S32_VIDEO_GU_BAND_TILE_MAX - gu_pool_tiles_used;
	const int run_room = number < 2 ? S32_VIDEO_GU_TILE_MAX : S32_VIDEO_GU_TILE_MAX - gu_pool_runs_used;
	const int tile_limit = tile_room < S32_VIDEO_GU_TILE_MAX ? tile_room : S32_VIDEO_GU_TILE_MAX;

	int64_t ax, sx, ay, sy;          /* source = a + screen * s, 12.20, per axis */
	const int width = video.visible.right + 1;
	int clip_count = 0;
	s32_video_gu_clip clip[S32_VIDEO_GU_CLIP_MAX];

	if (!atlas || video.tile_count != 16384u || s32_video_tile_observer != NULL)
		return gu_reject(1);
	flips_of(number, &flip_x, &flip_y);
	bank = pages_of(number, pages);
	if (number >= 2)
	{
		const uint16_t line_control = video_register(0x04);
		/* as draw_scrolled has them: a layer whose line-window bit is set has no row scroll or select */
		const bool line_windows = bit(line_control, number + 2);
		const bool row_scroll = bit(line_control, number - 2) && !line_windows;
		const bool row_select = bit(line_control, number) && !line_windows;
		int y_scroll;

		sx = flip_x ? -(int64_t)(1 << 20) : (int64_t)(1 << 20);
		sy = flip_y ? -(int64_t)(1 << 20) : (int64_t)(1 << 20);
		x0 = (video_register(0x12 + 8 * (uint32_t)number) & 0x3ff) - (video_register(0x30 + 4 * (uint32_t)number) & 0x1ff)
			- video.side;
		y0 = video_register(0x16 + 8 * (uint32_t)number) & 0x1ff;
		y_scroll = y0;
		if (flip_x)
			x0 += video.visible.right + video.visible.left;
		if (flip_y)
			y0 += video.visible.bottom;
		if (row_scroll || row_select)
			return gu_plan_bands(number, pages, bank, flip_x, flip_y, x0, y_scroll, row_scroll, row_select, line_control,
				hash_out);
		ax = ((int64_t)x0 * 1048576) & 0x3fffffffLL;
		ay = ((int64_t)y0 * 1048576) & 0x1fffffffLL;
	}
	else
	{
		const uint32_t scroll = 0x10 + 8 * (uint32_t)number;
		const uint32_t center = 0x30 + 4 * (uint32_t)number;
		int x_zoom = video_register(0x50 + 4 * (uint32_t)number) & 0xfff;
		int y_zoom = bit(video_register(0x00), 14) ? video_register(0x52 + 4 * (uint32_t)number) & 0xfff : x_zoom;
		uint32_t x_step, y_step, x_start, source_y;

		if (x_zoom < 0x80)
			x_zoom = 0x80;
		if (y_zoom < 0x80)
			y_zoom = 0x80;
		x_step = (0x200u << 20) / (uint32_t)x_zoom;
		y_step = (0x200u << 20) / (uint32_t)y_zoom;
		/* exactly draw_zoomed's start and steps */
		x_start = (uint32_t)(video_register(scroll + 2) & 0x3ff) << 20;
		x_start += (uint32_t)(video_register(scroll) & 0xff00) << 4;
		source_y = (uint32_t)(video_register(scroll + 6) & 0x1ff) << 20;
		source_y += (uint32_t)(video_register(scroll + 4) & 0xfe00) << 4;
		x_start -= (uint32_t)sign_extend(video_register(center), x_zoom != 0x200 ? 10 : 9) * x_step;
		source_y -= (uint32_t)sign_extend(video_register(center + 2), y_zoom != 0x200 ? 10 : 9) * y_step;
		x_start += (uint32_t)(video.visible.left - video.side) * x_step;
		source_y += (uint32_t)video.visible.top * y_step;
		if (flip_y)
		{
			source_y += (uint32_t)(video.visible.bottom - 2 * video.visible.top) * y_step;
			y_step = 0u - y_step;
		}
		if (flip_x)
		{
			x_start += (uint32_t)(video.visible.right - 2 * video.visible.left) * x_step;
			x_step = 0u - x_step;
		}
		sx = (int32_t)x_step;
		sy = (int32_t)y_step;
		ax = (int64_t)((x_start - (uint32_t)video.visible.left * x_step) & 0x3fffffffu);
		ay = (int64_t)((source_y - (uint32_t)video.visible.top * y_step) & 0x1fffffffu);
	}
	if (bit(video_register(0x02), 11 + number))            /* clip windows: the rows' drawn spans, as rectangles */
	{
		static uint16_t row_spans[256][9][2];
		static uint8_t row_span_count[256];
		bool done[256];
		const bool first_drawn = find_clip_runs(true, bit(video_register(0x02), 6 + number),
			(video_register(0x06) >> (4 * number)) & 0x0f, &video.runs);
		int open_first[9][2], open_count = 0, open_row = 0;
		int prev_index = -1;

		memset(done, 0, sizeof(done));
		for (int y = video.visible.top; y <= video.visible.bottom + 1; y++)
		{
			const int index = y <= video.visible.bottom ? video.runs.list_of_row[y] : -1;
			int n = 0;

			if (index >= 0 && !done[index])
			{
				uint8_t covered[S32_VIDEO_MAX_WIDTH];
				const uint16_t *runs = video.runs.lists[index];
				bool drawn = first_drawn;

				memset(covered, 0, sizeof(covered));
				for (;; runs++, drawn = !drawn)
				{
					const int end = runs[1] < WIDTH ? runs[1] : WIDTH;
					const int first = runs[0];

					if (first < end)
						memset(covered + first, drawn ? 1 : 0, (size_t)(end - first));
					if (runs[1] > video.visible.right)
						break;
				}
				for (int x = 0; x < width && n < 9; x++)
					if (covered[x])
					{
						int e = x;
						while (e < width && covered[e])
							e++;
						row_spans[index][n][0] = (uint16_t)x;
						row_spans[index][n][1] = (uint16_t)e;
						n++;
						x = e;
					}
				row_span_count[index] = (uint8_t)n;
				done[index] = true;
			}
			if (index != prev_index)
			{
				/* the previous row set ends here: its spans leave as rectangles */
				for (int k = 0; k < open_count; k++)
				{
					if (clip_count >= S32_VIDEO_GU_CLIP_MAX)
					{
						if (number >= 2)       /* too many rectangles to scissor: the bands crop the quads instead */
							return gu_plan_bands(number, pages, bank, flip_x, flip_y, x0, y0 - (flip_y ? video.visible.bottom : 0),
								false, false, video_register(0x04), hash_out);
						return gu_reject(3);
					}
					clip[clip_count].x0 = (int16_t)open_first[k][0];
					clip[clip_count].x1 = (int16_t)open_first[k][1];
					clip[clip_count].y0 = (int16_t)open_row;
					clip[clip_count].y1 = (int16_t)y;
					clip_count++;
				}
				open_count = 0;
				if (index >= 0)
				{
					for (int k = 0; k < row_span_count[index]; k++)
					{
						open_first[k][0] = row_spans[index][k][0];
						open_first[k][1] = row_spans[index][k][1];
					}
					open_count = row_span_count[index];
					open_row = y;
				}
				prev_index = index;
			}
		}
		if (clip_count == 0)
		{
			if (number >= 2)
				return gu_empty_tile_layer(number, hash_out);      /* clipped away entirely: nothing to draw */
			return gu_reject(4);                                   /* clipped away entirely: let the raster say so */
		}
	}
	lut = gu_prepare_layer_lut(LAYER_NBG0 + number);
	if (!lut)
		return gu_reject(5);

	{
		/* the source cells the picture covers, in unwrapped source pixels; each lands on the screen pixels whose
		   source falls in it (the same pixels the CPU raster gives it), so a zoomed cell is a quad of its size */
		const int64_t span_x = sx * (int64_t)(width - 1);
		const int64_t span_y = sy * (int64_t)(HEIGHT - 1);
		const int64_t low_x = (span_x < 0 ? ax + span_x : ax) >> 24;     /* in cells of 16 pixels */
		const int64_t high_x = (span_x < 0 ? ax : ax + span_x) >> 24;
		const int64_t low_y = (span_y < 0 ? ay + span_y : ay) >> 24;
		const int64_t high_y = (span_y < 0 ? ay : ay + span_y) >> 24;
		const bool zoomed = (sx != 0x100000 && sx != -0x100000) || (sy != 0x100000 && sy != -0x100000);

		if ((high_x - low_x + 1) * (high_y - low_y + 1) > 4096)
			return gu_reject(6);
		for (int64_t row = low_y; row <= high_y; row++)
			for (int64_t column = low_x; column <= high_x; column++)
			{
				const unsigned u = (unsigned)(column * 16) & 0x3ffu;
				const unsigned v = (unsigned)(row * 16) & 0x1ffu;
				const unsigned map_column = u >> 4;
				const int page = pages[((v >> 8) & 1u) * 2u + (map_column >> 5)];
				const uint32_t cell_index = (uint32_t)page * 512u + ((v >> 4) & 15u) * 32u + (map_column & 31u);
				/* the console's side cells (wide picture) stand in for video RAM's where marked */
				const uint16_t cell = own_cell_marks && own_cell_marks[cell_index] ? own_cell_words[cell_index] : video_word(cell_index);
				const uint32_t tile = ((uint32_t)bank << 13 | (cell & 0x1fffu)) % video.tile_count;
				int cx0, cx1, cy0, cy1;
				gu_tile_candidate *out;

				if (s32_video_cell_blank(cell))
					continue;
				gu_axis_span(ax, sx, column * 16 * 1048576, (column * 16 + 16) * 1048576, &cx0, &cx1);
				gu_axis_span(ay, sy, row * 16 * 1048576, (row * 16 + 16) * 1048576, &cy0, &cy1);
				if (cx1 <= cx0 || cy1 <= cy0 || cx1 <= 0 || cx0 >= width || cy1 <= 0 || cy0 >= HEIGHT)
					continue;
				if (count >= tile_limit)
				{
					if (zoomed)
						return gu_reject(7);
					continue;
				}
				out = &candidates[count++];
				out->color = (uint16_t)((cell >> 4) & 0x1ffu);
				out->page = (uint16_t)(tile >> 10);
				out->slot = (uint16_t)(tile & 1023u);
				out->x = (int16_t)cx0;
				out->y = (int16_t)cy0;
				out->w = (int16_t)(cx1 - cx0);
				out->h = (int16_t)(cy1 - cy0);
				out->flip_x = ((cell & 0x4000u) != 0) != (sx < 0);
				out->flip_y = ((cell & 0x8000u) != 0) != (sy < 0);
			}
	}
	qsort(candidates, (size_t)count, sizeof(candidates[0]), gu_tile_compare);
	for (int i = 0; i < count; i++)
	{
		const gu_tile_candidate *in = &candidates[i];
		s32_video_gu_tile *out = &tiles[i];
		const uint16_t u = (uint16_t)((in->slot & 31u) * 16u);
		const uint16_t v = (uint16_t)((in->slot >> 5) * 16u);

		out->x = in->x;
		out->y = in->y;
		out->w = in->w;
		out->h = in->h;
		out->u0 = in->flip_x ? (uint16_t)(u + 16u) : u;
		out->u1 = in->flip_x ? u : (uint16_t)(u + 16u);
		out->v0 = in->flip_y ? (uint16_t)(v + 16u) : v;
		out->v1 = in->flip_y ? v : (uint16_t)(v + 16u);
		if (run_count == 0 || runs[run_count - 1].color != in->color || runs[run_count - 1].page != in->page)
		{
			if (run_count >= run_room)
			{
				count = i;       /* the pool has no room for another run: the rest of the cells are dropped */
				break;
			}
			runs[run_count].color = in->color;
			runs[run_count].page = in->page;
			runs[run_count].first = (uint16_t)i;
			runs[run_count].count = 0;
			run_count++;
		}
		runs[run_count - 1].count++;
		hash = (hash ^ (uint32_t)(uint16_t)out->x) * 16777619u;
		hash = (hash ^ (uint32_t)(uint16_t)out->y) * 16777619u;
		hash = (hash ^ (uint32_t)(uint16_t)out->w) * 16777619u;
		hash = (hash ^ (uint32_t)(uint16_t)out->h) * 16777619u;
		hash = (hash ^ out->u0) * 16777619u;
		hash = (hash ^ out->v0) * 16777619u;
		hash = (hash ^ out->u1) * 16777619u;
		hash = (hash ^ out->v1) * 16777619u;
		hash = (hash ^ in->color) * 16777619u;
		hash = (hash ^ in->page) * 16777619u;
	}
	gu_tile_layers[number].lut = lut;
	gu_tile_layers[number].atlas = atlas;
	gu_tile_layers[number].tiles = tiles;
	gu_tile_layers[number].runs = runs;
	gu_tile_layers[number].run_count = run_count;
	gu_tile_layers[number].clip_count = clip_count;
	for (int i = 0; i < clip_count; i++)
	{
		gu_tile_layers[number].clip[i] = clip[i];
		hash = (hash ^ (uint32_t)(uint16_t)clip[i].x0) * 16777619u;
		hash = (hash ^ (uint32_t)(uint16_t)clip[i].y0) * 16777619u;
		hash = (hash ^ (uint32_t)(uint16_t)clip[i].x1) * 16777619u;
		hash = (hash ^ (uint32_t)(uint16_t)clip[i].y1) * 16777619u;
	}
	if (number >= 2)
	{
		gu_pool_tiles_used += count;
		gu_pool_runs_used += run_count;
	}
	gu_tile_layers_drawn++;
	gu_tile_cells_drawn += (uint64_t)count;
	*hash_out = hash ? hash : 1u;
	return &gu_tile_layers[number];
}

#endif

static void draw_zoomed(int number)
{
	const uint32_t scroll = 0x10 + 8 * (uint32_t)number;
	const uint32_t center = 0x30 + 4 * (uint32_t)number;
	int pages[4];
	const int bank = pages_of(number, pages);
	bool flip_x;
	bool flip_y;
	int x_zoom = video_register(0x50 + 4 * (uint32_t)number) & 0xfff;
	int y_zoom = bit(video_register(0x00), 14) ? video_register(0x52 + 4 * (uint32_t)number) & 0xfff : x_zoom;
	uint32_t x_step;
	uint32_t y_step;
	uint32_t x_start;
	uint32_t source_y;
	const bool first_drawn = find_clip_runs(bit(video_register(0x02), 11 + number), bit(video_register(0x02), 6 + number),
		(video_register(0x06) >> (4 * number)) & 0x0f, &video.runs);

	flips_of(number, &flip_x, &flip_y);
	if (x_zoom < 0x80)
		x_zoom = 0x80;
	if (y_zoom < 0x80)
		y_zoom = 0x80;
	x_step = (0x200u << 20) / (uint32_t)x_zoom;
	y_step = (0x200u << 20) / (uint32_t)y_zoom;

	/* the scroll with its fraction, less the center (one bit more of it while zoomed) */
	x_start = (uint32_t)(video_register(scroll + 2) & 0x3ff) << 20;
	x_start += (uint32_t)(video_register(scroll) & 0xff00) << 4;
	source_y = (uint32_t)(video_register(scroll + 6) & 0x1ff) << 20;
	source_y += (uint32_t)(video_register(scroll + 4) & 0xfe00) << 4;
	x_start -= (uint32_t)sign_extend(video_register(center), x_zoom != 0x200 ? 10 : 9) * x_step;
	source_y -= (uint32_t)sign_extend(video_register(center + 2), y_zoom != 0x200 ? 10 : 9) * y_step;
	x_start += (uint32_t)(video.visible.left - video.side) * x_step;
	source_y += (uint32_t)video.visible.top * y_step;
	if (flip_y)
	{
		source_y += (uint32_t)(video.visible.bottom - 2 * video.visible.top) * y_step;
		y_step = 0u - y_step;
	}
	if (flip_x)
	{
		x_start += (uint32_t)(video.visible.right - 2 * video.visible.left) * x_step;
		x_step = 0u - x_step;
	}

	{
		const zoomed_layer zoomed = {
			number, { pages[0], pages[1], pages[2], pages[3] }, bank, first_drawn, x_start, x_step, source_y, y_step
		};

#ifdef __PSP__
		video.layers[LAYER_NBG0 + number].output_lut = video.layers_precolored ? gu_prepare_layer_lut(LAYER_NBG0 + number) : NULL;
		
		/* The per-row tile caches borrow this LUT only for this synchronous layer pass. */
#endif
		s32_workers_rows(draw_zoomed_rows, (void *)&zoomed, video.visible.top, video.visible.bottom);
#ifdef __PSP__
		video.layers[LAYER_NBG0 + number].output_lut = NULL;
#endif
	}
}

typedef struct scrolled_row
{
	int pages[2];
	int bank;
	int line;
	int x_start;        /* source column at the left edge */
	int x_step;
	tile_cache cache;
} scrolled_row;

static unsigned fill_scrolled(void *source, uint16_t *pixels, int first, int end)
{
	scrolled_row *row = (scrolled_row *)source;
	uint32_t column = (uint32_t)(row->x_start + row->x_step * (first - video.visible.left));
	const int dir = row->x_step;
	bool any = false;
	bool solid = true;
	int x = first;

	while (x < end)
	{
		const int at = (int)(column & 0x1ff);
		int run = dir > 0 ? 16 - (at & 15) : (at & 15) + 1;

		if (run > end - x)
			run = end - x;
		const unsigned flags = tile_span(&row->cache, row->pages[(column >> 9) & 1], row->bank, row->line, at, run, dir, pixels + x);
		any |= (flags & FILL_ANY) != 0;
		solid &= (flags & FILL_SOLID) != 0;
		x += run;
		column += (uint32_t)(run * dir);
	}
	return (any ? FILL_ANY : 0) | (solid ? FILL_SOLID : 0);
}

/* What NBG2 or NBG3 draws with, the same on every row */
typedef struct scrolled_layer
{
	int number;
	uint32_t table;
	bool row_scroll;
	bool row_select;
	int x_scroll;
	int y_scroll;
	int pages[4];
	int bank;
	bool flip_x;
	bool flip_y;
	bool first_drawn;
} scrolled_layer;

static void draw_scrolled_rows(void *context, int first, int last)
{
	const scrolled_layer *scrolled = (const scrolled_layer *)context;

	for (int y = first; y <= last; y++)
	{
		const int line = scrolled->flip_y ? video.visible.bottom - y : y;
		int source_y = scrolled->y_scroll + line;
		scrolled_row row;

		row.cache.index = 0xffffffffu;
#ifdef __PSP__
		row.cache.page_line_key = UINT32_MAX;
		row.cache.page_cache = NULL;
		row.cache.cached_page = row.cache.cached_bank = -1;
		row.cache.output_lut = video.layers[LAYER_NBG0 + scrolled->number].output_lut;
#endif
		row.x_start = (scrolled->flip_x ? video.visible.right : video.visible.left) + scrolled->x_scroll - video.side;
		row.x_step = scrolled->flip_x ? -1 : 1;
		if (scrolled->row_scroll)
			row.x_start += video_word(scrolled->table + (uint32_t)line) & 0x3ff;
		if (scrolled->row_select)
			source_y = (scrolled->y_scroll + video_word(scrolled->table + 0x200 + (uint32_t)line)) & 0x1ff;
		row.pages[0] = scrolled->pages[(source_y >> 7) & 2];
		row.pages[1] = scrolled->pages[((source_y >> 7) & 2) + 1];
		row.bank = scrolled->bank;
		row.line = source_y & 0xff;
		draw_row(&video.layers[LAYER_NBG0 + scrolled->number], y, video.runs.lists[video.runs.list_of_row[y]],
			scrolled->first_drawn, fill_scrolled, &row);
	}
}

/* NBG2 and NBG3: scrolled, and row by row the line table can add to the column (row scroll) or pick
   the source row (row select). Register 0x04 turns those on; its top bits place the table. */
static void draw_scrolled(int number)
{
	const uint16_t line_control = video_register(0x04);
	const bool line_windows = bit(line_control, number + 2);
	scrolled_layer scrolled;

	scrolled.number = number;
	scrolled.table = (uint32_t)(line_control >> 10) * 0x400 + 0x100 * (uint32_t)(number - 2);
	scrolled.row_scroll = bit(line_control, number - 2) && !line_windows;
	scrolled.row_select = bit(line_control, number) && !line_windows;
	scrolled.x_scroll = (video_register(0x12 + 8 * (uint32_t)number) & 0x3ff) - (video_register(0x30 + 4 * (uint32_t)number) & 0x1ff);
	scrolled.y_scroll = video_register(0x16 + 8 * (uint32_t)number) & 0x1ff;
	scrolled.bank = pages_of(number, scrolled.pages);
	scrolled.first_drawn = find_clip_runs(bit(video_register(0x02), 11 + number), bit(video_register(0x02), 6 + number),
		(video_register(0x06) >> (4 * number)) & 0x0f, &video.runs);
	flips_of(number, &scrolled.flip_x, &scrolled.flip_y);
#ifdef __PSP__
	video.layers[LAYER_NBG0 + number].output_lut = video.layers_precolored ? gu_prepare_layer_lut(LAYER_NBG0 + number) : NULL;
#endif
	s32_workers_rows(draw_scrolled_rows, &scrolled, video.visible.top, video.visible.bottom);
#ifdef __PSP__
	video.layers[LAYER_NBG0 + number].output_lut = NULL;
#endif
}

/* The text layer, with no scroll and no windows; the screen's flip turns the whole 512 x 256 map. A cell is 8 x 8
   pixels of a character (64 x 32 cells of the map, the cells' page and the bank of their graphics from register
   0x5C; the graphics are in video RAM too, 32 bytes a character, four bytes a row, the high nibble first): a
   cell's character is found once for its 8 pixels, a blank row of it makes 8 transparent pixels at once, and a
   row with no pixel at all is marked empty for the mixer. */
static void draw_text_rows(void *context, int first, int last)
{
	const bool flip = *(const bool *)context;
	const uint16_t control = video_register(0x5c);
	const uint32_t map = (uint32_t)((control >> 4) & 0x1f) << 11;
	const uint32_t characters = (uint32_t)(control & 7) << 9;
	const int limit = video.side ? 320 : video.visible.right + 1;
#ifdef __PSP__
	const uint16_t *output_lut = video.layers[LAYER_TEXT].output_lut;
#endif

	for (int y = first; y <= last; y++)
	{
		uint16_t *out = layer_row(&video.layers[LAYER_TEXT], y);
		const int map_y = flip ? 255 - y : y;
		const uint32_t map_row = map | (uint32_t)(map_y >> 3) << 6;
		const int pixel_row = (map_y & 7) * 4;
		uint32_t cached = 0xffffffffu;    /* the cell (its map column) the next values are of */
		const uint8_t *bytes = NULL;
		uint32_t color = 0;
		bool blank = true;
		bool any = false;
		bool solid = true;

		for (int x = video.visible.left; x <= video.visible.right; x++)
		{
			const int column = x - video.side;

			if (column < 0 || column >= limit)
			{
				out[x] = 0;
				solid = false;
				continue;
			}
			{
				const int map_x = flip ? 511 - column : column;
				const uint32_t cell_column = (uint32_t)map_x >> 3;

				if (cell_column != cached)
				{
					const uint16_t cell = video_word(map_row | cell_column);

					cached = cell_column;
					bytes = &s32_board.video_ram[((characters | (cell & 0x1ff)) * 32) + (uint32_t)pixel_row];
					color = (uint32_t)((cell >> 9) & 0x7f) << 4;
					blank = (bytes[0] | bytes[1] | bytes[2] | bytes[3]) == 0;
				}
				if (blank)
				{
					out[x] = 0;
					solid = false;
				}
				else
				{
					const uint8_t value = bytes[(map_x & 7) >> 1];
					const int pen = (map_x & 1) ? (value & 0x0f) : (value >> 4);

					{
						const uint16_t raw = pen ? (uint16_t)(color | (uint32_t)pen) : 0;
#ifdef __PSP__
						out[x] = raw && output_lut ? output_lut[raw & 0x3fffu] : raw;
#else
						out[x] = raw;
#endif
					}
					any |= pen != 0;
					solid &= pen != 0;
				}
			}
		}
		video.layers[LAYER_TEXT].empty[y] = !any;
		video.layers[LAYER_TEXT].solid[y] = solid;
	}
}

static void draw_text(void)
{
	bool flip = bit(video_register(0x00), 9);
#ifdef __PSP__
	video.layers[LAYER_TEXT].output_lut = video.layers_precolored ? gu_prepare_layer_lut(LAYER_TEXT) : NULL;
	psp_text_partial_drawn = false;
	if (psp_text_partial_update)
	{
		bool any = false;
		memset(layer_raster_upload_rows, 0, sizeof(layer_raster_upload_rows));
		for (int y = video.visible.top; y <= video.visible.bottom; y++)
			if (layer_raster_dirty_rows[LAYER_TEXT][y])
			{
				layer_raster_upload_rows[y] = 1;
				layer_raster_dirty_rows[LAYER_TEXT][y] = 0;
				draw_text_rows(&flip, y, y);
				any = true;
			}
		psp_text_partial_drawn = any;
	}
	else
#endif
	{
		s32_workers_rows(draw_text_rows, &flip, video.visible.top, video.visible.bottom);
#ifdef __PSP__
		memset(layer_raster_dirty_rows[LAYER_TEXT], 0, sizeof(layer_raster_dirty_rows[LAYER_TEXT]));
		memset(layer_raster_upload_rows, 0, sizeof(layer_raster_upload_rows));
#endif
	}
#ifdef __PSP__
	video.layers[LAYER_TEXT].output_lut = NULL;
#endif
}

typedef struct bitmap_row
{
	uint32_t start;     /* the row in video RAM: a byte offset (8 bits a pixel) or a word (4 bits) */
	int x_scroll;
	int color;
	bool bits8;
#ifdef __PSP__
	const uint16_t *output_lut;
#endif
} bitmap_row;

static unsigned fill_bitmap(void *source, uint16_t *pixels, int first, int end)
{
	const bitmap_row *row = (const bitmap_row *)source;
	bool any = false;
	bool solid = true;

	for (int x = first; x < end; x++)
	{
		const int column = (x - video.side + row->x_scroll) & 0x1ff;
		int pixel;

		if (row->bits8)
		{
			pixel = s32_board.video_ram[row->start + (uint32_t)column] + row->color;
			pixels[x] = (pixel & 0xff) ? (uint16_t)pixel : 0;
		}
		else
		{
			pixel = ((video_word(row->start + (uint32_t)column / 4) >> (4 * (column & 3))) & 0x0f) + row->color;
			pixels[x] = (pixel & 0x0f) ? (uint16_t)pixel : 0;
		}
#ifdef __PSP__
		if (pixels[x] && row->output_lut) pixels[x] = row->output_lut[pixels[x] & 0x3fffu];
#endif
		any |= pixels[x] != 0;
		solid &= pixels[x] != 0;
	}
	return (any ? FILL_ANY : 0) | (solid ? FILL_SOLID : 0);
}

/* What the bitmap layer draws with, the same on every row */
typedef struct bitmap_layer
{
	bool bits8;
	int x_scroll;
	int y_scroll;
	int color;
	bool first_drawn;
} bitmap_layer;

static void draw_bitmap_rows(void *context, int first, int last)
{
	const bitmap_layer *bitmap = (const bitmap_layer *)context;

	for (int y = first; y <= last; y++)
	{
		const bitmap_row row = {
			bitmap->bits8 ? 512 * (uint32_t)((y + bitmap->y_scroll) & 0xff) : 128 * (uint32_t)((y + bitmap->y_scroll) & 0x1ff),
			bitmap->x_scroll, bitmap->color, bitmap->bits8
#ifdef __PSP__
			, video.layers[LAYER_BITMAP].output_lut
#endif
		};

		draw_row(&video.layers[LAYER_BITMAP], y, video.runs.lists[video.runs.list_of_row[y]], bitmap->first_drawn,
			fill_bitmap, (void *)&row);
	}
}

/* The bitmap layer: 512 pixels a row from the start of video RAM, 4 or 8 bits each (register 0x00
   bit 11), scrolled by registers 0x88 and 0x8A, its palette from 0x8C; window 4 clips it */
static void draw_bitmap(void)
{
	bitmap_layer bitmap;

	bitmap.bits8 = bit(video_register(0x00), 11);
	bitmap.x_scroll = video_register(0x88) & 0x1ff;
	bitmap.y_scroll = video_register(0x8a) & 0x1ff;
	bitmap.color = (video_register(0x8c) << 4) & 0x1fff0 & ~((1 << (bitmap.bits8 ? 8 : 4)) - 1);
	bitmap.first_drawn = find_clip_runs(bit(video_register(0x02), 15), bit(video_register(0x02), 10), 0x10, &video.runs);
#ifdef __PSP__
	video.layers[LAYER_BITMAP].output_lut = video.layers_precolored ? gu_prepare_layer_lut(LAYER_BITMAP) : NULL;
#endif
	s32_workers_rows(draw_bitmap_rows, &bitmap, video.visible.top, video.visible.bottom);
#ifdef __PSP__
	video.layers[LAYER_BITMAP].output_lut = NULL;
#endif
}

/* The backdrop: one color for the screen, or one per line (register 0x5E bit 15), wrapping at 511 */
static void draw_backdrop(void)
{
	const uint16_t control = video_register(0x5e);
	const bool flip = bit(video_register(0x00), 9);
#ifdef __PSP__
	const uint16_t *output_lut = video.layers_precolored ? gu_prepare_layer_lut(LAYER_BACKDROP) : NULL;
#endif

	for (int y = video.visible.top; y <= video.visible.bottom; y++)
	{
		const int color = (control & 0x1e00) + (bit(control, 15) ? (control + y) & 0x1ff : 0);
		uint16_t *row = layer_row(&video.layers[LAYER_BACKDROP], flip ? video.visible.bottom - y : y);
#ifdef __PSP__
		if (output_lut)
		{
			const uint16_t mapped = output_lut[(unsigned)color & 0x3fffu];
			for (int x = 0; x < WIDTH; x++) row[x] = x <= video.visible.right ? mapped : 0;
		}
		else row[0] = (uint16_t)color;
#else
		row[0] = (uint16_t)color;
#endif
		video.layers[LAYER_BACKDROP].solid[flip ? video.visible.bottom - y : y] = true;
	}
}

/* Every layer the registers leave on (0x02 and 0x8E turn them off, 0x00 bits 12-13 too for NBG2-3);
   the backdrop is always there. The layers drawn, as bits by LAYER_. */
s32_tile_observer s32_video_tile_observer = NULL;

/* Every cell of the pages tilemap 'number' shows, to s32_video_tile_observer */
static void observe_tilemap(int number)
{
	int pages[4];
	const int bank = pages_of(number, pages);

	for (int index = 0; index < 4; index++)
	{
		bool seen = false;

		for (int earlier = 0; earlier < index; earlier++)
			seen = seen || pages[earlier] == pages[index];
		if (seen)
			continue;
		for (uint32_t cell = 0; cell < 32 * 16; cell++)
		{
			const uint16_t word = video_word((uint32_t)pages[index] << 9 | cell);

			s32_video_tile_observer(number, (uint32_t)bank << 13 | (word & 0x1fff), (word >> 4) & 0x1ff);
		}
	}
}

#ifdef __PSP__
static uint64_t skipped_disabled_layers[6];
#endif

static bool mixer_layer_enabled(int layer_index)
{
	return (mixer_register(0x20 + 2 * (uint32_t)layer_index) & 0x0f) != 0;
}

static int layers_to_draw(void)
{
	const uint16_t control = video_register(0x00);
	const uint16_t off = video_register(0x02);
	const uint16_t more_off = video_register(0x8e);
	int mask = 1 << LAYER_BACKDROP;

	if (!bit(off, 0) && !bit(more_off, 1) && mixer_layer_enabled(LAYER_NBG0)) mask |= 1 << LAYER_NBG0;
	if (!bit(off, 1) && !bit(more_off, 2) && mixer_layer_enabled(LAYER_NBG1)) mask |= 1 << LAYER_NBG1;
	if (!bit(off, 2) && !bit(more_off, 3) && !bit(control, 12) && mixer_layer_enabled(LAYER_NBG2)) mask |= 1 << LAYER_NBG2;
	if (!bit(off, 3) && !bit(more_off, 4) && !bit(control, 13) && mixer_layer_enabled(LAYER_NBG3)) mask |= 1 << LAYER_NBG3;
	if (!bit(off, 4) && !bit(more_off, 0) && mixer_layer_enabled(LAYER_TEXT)) mask |= 1 << LAYER_TEXT;
	if (!bit(off, 5) && !bit(more_off, 5) && mixer_layer_enabled(LAYER_BITMAP)) mask |= 1 << LAYER_BITMAP;
	return mask;
}

static int draw_layers(int mask)
{
	const uint16_t control = video_register(0x00);
	const uint16_t off = video_register(0x02);
	const uint16_t more_off = video_register(0x8e);
	const int active_mask = layers_to_draw();

	if (mask & (1 << LAYER_NBG0))
	{
		draw_zoomed(0);
		if (s32_video_tile_observer != NULL)
			observe_tilemap(0);
	}
#ifdef __PSP__
	else if (!(active_mask & (1 << LAYER_NBG0)) && !bit(off, 0) && !bit(more_off, 1)) skipped_disabled_layers[0]++;
#endif
	if (mask & (1 << LAYER_NBG1))
	{
		draw_zoomed(1);
		if (s32_video_tile_observer != NULL)
			observe_tilemap(1);
	}
#ifdef __PSP__
	else if (!(active_mask & (1 << LAYER_NBG1)) && !bit(off, 1) && !bit(more_off, 2)) skipped_disabled_layers[1]++;
#endif
	if (mask & (1 << LAYER_NBG2))
	{
		draw_scrolled(2);
		if (s32_video_tile_observer != NULL)
			observe_tilemap(2);
	}
#ifdef __PSP__
	else if (!(active_mask & (1 << LAYER_NBG2)) && !bit(off, 2) && !bit(more_off, 3) && !bit(control, 12)) skipped_disabled_layers[2]++;
#endif
	if (mask & (1 << LAYER_NBG3))
	{
		draw_scrolled(3);
		if (s32_video_tile_observer != NULL)
			observe_tilemap(3);
	}
#ifdef __PSP__
	else if (!(active_mask & (1 << LAYER_NBG3)) && !bit(off, 3) && !bit(more_off, 4) && !bit(control, 13)) skipped_disabled_layers[3]++;
#endif
	if (mask & (1 << LAYER_TEXT))
		draw_text();
#ifdef __PSP__
	else if (!(active_mask & (1 << LAYER_TEXT)) && !bit(off, 4) && !bit(more_off, 0)) skipped_disabled_layers[4]++;
#endif
	if (mask & (1 << LAYER_BITMAP))
		draw_bitmap();
#ifdef __PSP__
	else if (!(active_mask & (1 << LAYER_BITMAP)) && !bit(off, 5) && !bit(more_off, 5)) skipped_disabled_layers[5]++;
#endif
	if (mask & (1 << LAYER_BACKDROP))
		draw_backdrop();
#ifdef __PSP__
	for (int layer = 0; layer < LAYERS; layer++)
		if (mask & (1 << layer))
			if (++layer_raster_content_epoch[layer] == 0) layer_raster_content_epoch[layer] = 1;
#endif
	return mask & ((1 << LAYER_BACKDROP) - 1);
}

/* ---- sprites ---- */

s32_sprite_observer s32_video_sprite_observer = NULL;

static void put_sprite_pixel(const sprite_drawing *sprite, int x, int pen, int skipped_pen)
{
	int pixel;

	if (x < sprite->inside->left || x > sprite->inside->right || pen == skipped_pen)
		return;
	if (sprite->outside_row && x >= sprite->outside->left && x <= sprite->outside->right)
		return;
	if (!sprite->indirect)
	{
		if (pen == 0)
			return;
		pixel = sprite->color | pen;
	}
	else
	{
		pixel = sprite->bits8 ? sprite->table[pen >> 4] | (pen & 0x0f) : sprite->table[pen];
		if ((pixel & sprite->transparent_bits) == sprite->transparent_bits)
			return;
	}
	if (!sprite->shadow)
		sprite->row[x] = (uint16_t)pixel;
	else
		sprite->row[x] &= 0x7fff;
}

/* Read a sprite row sequentially. The bank and first word are resolved once, and the PSP pager's
   4 KB page pointer is retained until the row crosses a page boundary. The old per-word path performed
   a variable modulo and a page-table lookup for every 32-bit source word in the sprite inner loop. */
typedef struct
{
	bool from_ram;
	uint32_t address20;
	uint32_t bank_base;
	uint32_t rom_word;
	uint32_t page_number;
	const uint8_t *page;
	bool partial_bank;
} sprite_graphics_reader;

static void sprite_graphics_reader_init(sprite_graphics_reader *reader, bool from_ram,
	uint32_t bank, uint32_t address)
{
	reader->from_ram = from_ram;
	reader->address20 = address & 0xfffffu;
	reader->bank_base = bank << 20;
	/* draw_sprite() constrains bank to video.sprite_banks, so this address is in the ROM. */
	reader->partial_bank = !from_ram && video.sprite_banks == 0;
	reader->rom_word = reader->bank_base | reader->address20;
	/* Very small synthetic/test ROMs can be shorter than one bank; retain the old wrap
	   behaviour for that uncommon case without putting division back in the normal loop. */
	if (reader->partial_bank)
		reader->rom_word %= video.sprite_rom_words;
	reader->page_number = UINT32_MAX;
	reader->page = NULL;
}

static inline uint32_t sprite_graphics_next(sprite_graphics_reader *reader)
{
	uint32_t word;

	if (reader->from_ram)
		word = big_endian_word(&s32_board.sprite_ram[(reader->address20 & 0x7fffu) * 4]);
	else if (video.sprite_rom)
		word = big_endian_word(&video.sprite_rom[reader->rom_word * 4]);
	else
	{
		const uint32_t page_number = reader->rom_word >> 10; /* 1024 words per 4 KB page */

		if (page_number != reader->page_number)
		{
			reader->page = s32_sprite_bytes(page_number << 12);
			reader->page_number = page_number;
		}
		word = big_endian_word(reader->page + ((reader->rom_word & 0x3ffu) * 4u));
	}

	reader->address20 = (reader->address20 + 1u) & 0xfffffu;
	reader->rom_word = reader->bank_base | reader->address20;
	if (reader->partial_bank)
		reader->rom_word %= video.sprite_rom_words;
	return word;
}

/* One row of a sprite: words of 8 pens (4 bits) or 4 (8 bits), each pen repeated or skipped by the
   zoom. The first and last pen of a word are transparent at all ones (unless the sprite is opaque),
   and a word that ends with them ends the row. */
#ifdef __PSP__
/* PSP video runs with no row worker threads, so these game-thread-only counters
   need neither LL/SC atomics nor volatile loads/stores. The profiler API widens
   snapshots to uint64_t, so callers and log formatting stay unchanged. */
static uint32_t sprite_unity_rows;
static uint32_t sprite_generic_rows;
static uint32_t sprite_direct_fast_rows;
static uint32_t sprite_indirect_fast_rows;

void s32_video_sprite_row_paths_read_reset(uint64_t *unity_rows, uint64_t *generic_rows)
{
	if (unity_rows) *unity_rows = sprite_unity_rows;
	if (generic_rows) *generic_rows = sprite_generic_rows;
	sprite_unity_rows = sprite_generic_rows = 0;
}

void s32_video_sprite_specialized_rows_read_reset(uint64_t *direct_rows, uint64_t *indirect_rows)
{
	if (direct_rows) *direct_rows = sprite_direct_fast_rows;
	if (indirect_rows) *indirect_rows = sprite_indirect_fast_rows;
	sprite_direct_fast_rows = sprite_indirect_fast_rows = 0;
}
#endif

/* Skip a transparent direct-palette source word without visiting every replicated
   destination pixel. This is algebraically identical to the per-pen accumulator
   loop: after pens source samples, the minimum output-step count is
   ceil((pens * 65536 - accumulator) / x_zoom). The clipped endpoint caps the
   number of address steps; the accumulator is immaterial once the row ends. */
static inline void skip_transparent_sprite_word(int pens, int *x, int x_end,
                                                int x_delta, int x_zoom,
                                                int *x_accumulator)
{
	const int64_t threshold = (int64_t)pens * 0x10000 - *x_accumulator;
	int64_t steps = threshold > 0 ? (threshold + x_zoom - 1) / x_zoom : 0;
	const int remaining = x_delta > 0 ? x_end - *x : *x - x_end;
	if (steps > remaining)
		steps = remaining;
	*x += x_delta * (int)steps;
	*x_accumulator += (int)(steps * x_zoom - (int64_t)pens * 0x10000);
}

static void draw_sprite_row(const sprite_drawing *sprite, bool from_ram, uint32_t bank, uint32_t address,
	int x, int x_end, int x_delta, int x_zoom, int end_pen)
{
#ifdef __PSP__
	if (!sprite->outside_row && x_zoom == 0x10000)
		sprite_unity_rows++;
	else if (sprite->outside_row || sprite->indirect || sprite->shadow ||
		x_zoom == 0x10000 || x < sprite->inside->left ||
		x > sprite->inside->right || x_end - x_delta < sprite->inside->left ||
		x_end - x_delta > sprite->inside->right)
		sprite_generic_rows++;
#endif
	const int bits = sprite->bits8 ? 8 : 4;
	const int pens = 32 / bits;
	const int pen_mask = (1 << bits) - 1;
	sprite_graphics_reader reader;
	int x_accumulator = 0;
	/* At 1:1 horizontal scale each source pen maps to exactly one destination
	   pixel. Avoid the generic fixed-point accumulator and its nested while loop:
	   decode one source word, unroll its 4/8 pens, and advance one destination
	   column per pen. Both horizontal directions are supported. */
	if (!sprite->outside_row && x_zoom == 0x10000)
	{
		/* The common PSP case is a direct-palette sprite row wholly inside its
		   primary clip. The general 1:1 loop still pays an inside test, end-marker
		   expression, and coordinate update for every pen. Decode complete words
		   with straight-line writes instead. Leading-clipped rows and indirect/
		   shadow rows retain the more general implementation below. */
		if (sprite->indirect && !sprite->shadow)
		{
			const int last_x = x_end - x_delta;
			if (x >= sprite->inside->left && x <= sprite->inside->right &&
				last_x >= sprite->inside->left && last_x <= sprite->inside->right)
			{
#ifdef __PSP__
				sprite_indirect_fast_rows++;
#endif
				/* Resolve the small indirect CLUT once per row, not once per pen.
				   4bpp uses 16 entries; 8bpp uses the same 16 high-nibble banks
				   expanded to 256 final pixels. */
				uint16_t pixels[256];
				uint8_t drawable[256];
				const unsigned limit = sprite->bits8 ? 256u : 16u;
				for (unsigned pen = 0; pen < limit; pen++)
				{
					const uint16_t pixel = sprite->bits8 ?
						(uint16_t)(sprite->table[pen >> 4] | (pen & 15u)) : sprite->table[pen];
					pixels[pen] = pixel;
					drawable[pen] = (uint8_t)((pixel & sprite->transparent_bits) != sprite->transparent_bits);
				}
				const int count = x_delta > 0 ? x_end - x : x - x_end;
				uint16_t *const row = sprite->row;
				sprite_graphics_reader_init(&reader, from_ram, bank, address);
				if (!sprite->bits8)
				{
					int remaining = count;
					while (remaining >= 8)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						if (word == 0 && !drawable[0])
						{
							x += 8 * x_delta;
							remaining -= 8;
							continue;
						}
						const unsigned p0 = (word >> 28) & 15u;
						const unsigned p1 = (word >> 24) & 15u;
						const unsigned p2 = (word >> 20) & 15u;
						const unsigned p3 = (word >> 16) & 15u;
						const unsigned p4 = (word >> 12) & 15u;
						const unsigned p5 = (word >> 8) & 15u;
						const unsigned p6 = (word >> 4) & 15u;
						const unsigned p7 = word & 15u;
						if (drawable[p0] && p0 != (unsigned)end_pen) row[x] = pixels[p0];
						{ uint16_t *const d_ = &row[x + x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p1] ? pixels[p1] : o_; }
						{ uint16_t *const d_ = &row[x + 2 * x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p2] ? pixels[p2] : o_; }
						{ uint16_t *const d_ = &row[x + 3 * x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p3] ? pixels[p3] : o_; }
						{ uint16_t *const d_ = &row[x + 4 * x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p4] ? pixels[p4] : o_; }
						{ uint16_t *const d_ = &row[x + 5 * x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p5] ? pixels[p5] : o_; }
						{ uint16_t *const d_ = &row[x + 6 * x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p6] ? pixels[p6] : o_; }
						if (drawable[p7] && p7 != (unsigned)end_pen) row[x + 7 * x_delta] = pixels[p7];
						x += 8 * x_delta;
						remaining -= 8;
						if (end_pen != 0 && p7 == 15u) return;
					}
					if (remaining == 0) return;
					if (remaining > 0)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						for (int i = 0; i < remaining; i++)
						{
							const unsigned pen = (word >> (28 - 4 * i)) & 15u;
						if (drawable[pen] && !((i == 0 || i == 7) && pen == (unsigned)end_pen))
							row[x + i * x_delta] = pixels[pen];
						if (i == remaining - 1 && end_pen != 0 && pen == 15u) return;
						}
					}
					return;
				}
				else
				{
					int remaining = count;
					while (remaining >= 4)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						if (word == 0 && !drawable[0])
						{
							x += 4 * x_delta;
							remaining -= 4;
							continue;
						}
						const unsigned p0 = (word >> 24) & 255u;
						const unsigned p1 = (word >> 16) & 255u;
						const unsigned p2 = (word >> 8) & 255u;
						const unsigned p3 = word & 255u;
						if (drawable[p0] && p0 != (unsigned)end_pen) row[x] = pixels[p0];
						{ uint16_t *const d_ = &row[x + x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p1] ? pixels[p1] : o_; }
						{ uint16_t *const d_ = &row[x + 2 * x_delta]; const uint16_t o_ = *d_; *d_ = drawable[p2] ? pixels[p2] : o_; }
						if (drawable[p3] && p3 != (unsigned)end_pen) row[x + 3 * x_delta] = pixels[p3];
						x += 4 * x_delta;
						remaining -= 4;
						if (end_pen != 0 && p3 == 255u) return;
					}
					if (remaining == 0) return;
					if (remaining > 0)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						for (int i = 0; i < remaining; i++)
						{
							const unsigned pen = (word >> (24 - 8 * i)) & 255u;
						if (drawable[pen] && !((i == 0 || i == 3) && pen == (unsigned)end_pen))
							row[x + i * x_delta] = pixels[pen];
						if (i == remaining - 1 && end_pen != 0 && pen == 255u) return;
						}
					}
					return;
				}
			}
		}
		if (!sprite->indirect && !sprite->shadow)
		{
			const int last_x = x_end - x_delta;
			if (x >= sprite->inside->left && x <= sprite->inside->right &&
				last_x >= sprite->inside->left && last_x <= sprite->inside->right)
			{
#ifdef __PSP__
				sprite_direct_fast_rows++;
#endif
				const int count = x_delta > 0 ? x_end - x : x - x_end;
				const int color = sprite->color;
				uint16_t *const row = sprite->row;
				sprite_graphics_reader_init(&reader, from_ram, bank, address);
				if (!sprite->bits8)
				{
					int remaining = count;
					while (remaining >= 8)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						if (word == 0)
						{
							x += 8 * x_delta;
							remaining -= 8;
							continue;
						}
						const unsigned p0 = (word >> 28) & 15u;
						const unsigned p1 = (word >> 24) & 15u;
						const unsigned p2 = (word >> 20) & 15u;
						const unsigned p3 = (word >> 16) & 15u;
						const unsigned p4 = (word >> 12) & 15u;
						const unsigned p5 = (word >> 8) & 15u;
						const unsigned p6 = (word >> 4) & 15u;
						const unsigned p7 = word & 15u;
						if (p0 && p0 != (unsigned)end_pen) row[x] = (uint16_t)(color | p0);
						{ uint16_t *const d_ = &row[x + x_delta]; const uint16_t o_ = *d_; *d_ = p1 ? (uint16_t)(color | p1) : o_; }
						{ uint16_t *const d_ = &row[x + 2 * x_delta]; const uint16_t o_ = *d_; *d_ = p2 ? (uint16_t)(color | p2) : o_; }
						{ uint16_t *const d_ = &row[x + 3 * x_delta]; const uint16_t o_ = *d_; *d_ = p3 ? (uint16_t)(color | p3) : o_; }
						{ uint16_t *const d_ = &row[x + 4 * x_delta]; const uint16_t o_ = *d_; *d_ = p4 ? (uint16_t)(color | p4) : o_; }
						{ uint16_t *const d_ = &row[x + 5 * x_delta]; const uint16_t o_ = *d_; *d_ = p5 ? (uint16_t)(color | p5) : o_; }
						{ uint16_t *const d_ = &row[x + 6 * x_delta]; const uint16_t o_ = *d_; *d_ = p6 ? (uint16_t)(color | p6) : o_; }
						if (p7 && p7 != (unsigned)end_pen) row[x + 7 * x_delta] = (uint16_t)(color | p7);
						x += 8 * x_delta;
						remaining -= 8;
						if (end_pen != 0 && p7 == 15u) return;
					}
					if (remaining == 0) return;
					/* A clipped source width need not end on an 8-pen boundary. */
					if (remaining > 0)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						for (int i = 0; i < remaining; i++)
						{
							const unsigned pen = (word >> (28 - 4 * i)) & 15u;
							if (pen && !((i == 0 || i == 7) && pen == (unsigned)end_pen))
								row[x + i * x_delta] = (uint16_t)(color | pen);
							if (i == remaining - 1 && end_pen != 0 && pen == 15u) return;
						}
					}
					return;
				}
				else
				{
					int remaining = count;
					while (remaining >= 4)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						if (word == 0)
						{
							x += 4 * x_delta;
							remaining -= 4;
							continue;
						}
						const unsigned p0 = (word >> 24) & 255u;
						const unsigned p1 = (word >> 16) & 255u;
						const unsigned p2 = (word >> 8) & 255u;
						const unsigned p3 = word & 255u;
						if (p0 && p0 != (unsigned)end_pen) row[x] = (uint16_t)(color | p0);
						{ uint16_t *const d_ = &row[x + x_delta]; const uint16_t o_ = *d_; *d_ = p1 ? (uint16_t)(color | p1) : o_; }
						{ uint16_t *const d_ = &row[x + 2 * x_delta]; const uint16_t o_ = *d_; *d_ = p2 ? (uint16_t)(color | p2) : o_; }
						if (p3 && p3 != (unsigned)end_pen) row[x + 3 * x_delta] = (uint16_t)(color | p3);
						x += 4 * x_delta;
						remaining -= 4;
						if (end_pen != 0 && p3 == 255u) return;
					}
					if (remaining == 0) return;
					if (remaining > 0)
					{
						const uint32_t word = sprite_graphics_next(&reader);
						for (int i = 0; i < remaining; i++)
						{
							const unsigned pen = (word >> (24 - 8 * i)) & 255u;
							if (pen && !((i == 0 || i == 3) && pen == (unsigned)end_pen))
								row[x + i * x_delta] = (uint16_t)(color | pen);
							if (i == remaining - 1 && end_pen != 0 && pen == 255u) return;
						}
					}
					return;
				}
			}
		}
		const int clip_edge = x_delta > 0 ? sprite->inside->left : sprite->inside->right;
		bool inside = x_delta > 0 ? x >= clip_edge : x <= clip_edge;
		uint16_t *const row = sprite->row;
		const int color = sprite->color;
		const bool shadow = sprite->shadow;
		const bool indirect = sprite->indirect;
		const int transparent_bits = sprite->transparent_bits;
		sprite_graphics_reader_init(&reader, from_ram, bank, address);
		if (!indirect)
		{
			while (x != x_end)
			{
				const uint32_t word = sprite_graphics_next(&reader);
				int last_pen = 0;
				for (int index = 0; index < pens && x != x_end; index++)
				{
					const int pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
					const bool end_marker = (index == 0 || index == pens - 1) && pen == end_pen;
					last_pen = pen;
					if (inside && pen != 0 && !end_marker)
					{
						if (shadow) row[x] &= 0x7fffu;
						else row[x] = (uint16_t)(color | pen);
					}
					x += x_delta;
					if (!inside && (x_delta > 0 ? x >= clip_edge : x <= clip_edge))
						inside = true;
				}
				if (end_pen != 0 && last_pen == pen_mask) break;
			}
		}
		else
		{
			while (x != x_end)
			{
				const uint32_t word = sprite_graphics_next(&reader);
				int last_pen = 0;
				for (int index = 0; index < pens && x != x_end; index++)
				{
					const int pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
					const bool end_marker = (index == 0 || index == pens - 1) && pen == end_pen;
					last_pen = pen;
					if (inside && !end_marker)
					{
						const int pixel = sprite->bits8 ? sprite->table[pen >> 4] | (pen & 0x0f) : sprite->table[pen];
						if ((pixel & transparent_bits) != transparent_bits)
						{
							if (shadow) row[x] &= 0x7fffu;
							else row[x] = (uint16_t)pixel;
						}
					}
					x += x_delta;
					if (!inside && (x_delta > 0 ? x >= clip_edge : x <= clip_edge))
						inside = true;
				}
				if (end_pen != 0 && last_pen == pen_mask) break;
			}
		}
		return;
	}

#ifdef __PSP__
	/* A scaled direct-palette row that fits wholly inside the primary clip needs
	   neither per-pixel clipping nor the indirect/shadow branches below. Keep the
	   fixed-point zoom recurrence exact, but collapse an all-zero source word into
	   one arithmetic destination advance instead of iterating every replicated
	   transparent output pixel. */
	if (!sprite->outside_row && !sprite->indirect && !sprite->shadow &&
		x_zoom != 0x10000)
	{
		const int last_x = x_end - x_delta;
		if (x >= sprite->inside->left && x <= sprite->inside->right &&
			last_x >= sprite->inside->left && last_x <= sprite->inside->right)
		{
			const int color = sprite->color;
			uint16_t *const row = sprite->row;
			sprite_graphics_reader_init(&reader, from_ram, bank, address);
			sprite_direct_fast_rows++;
			while (x != x_end)
			{
				const uint32_t word = sprite_graphics_next(&reader);
				int last_pen = 0;
				if (word == 0)
				{
					skip_transparent_sprite_word(pens, &x, x_end, x_delta,
						x_zoom, &x_accumulator);
					continue;
				}
				for (int index = 0; index < pens && x != x_end; index++)
				{
					const int pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
					const bool end_marker = (index == 0 || index == pens - 1) &&
						pen == end_pen;
					last_pen = pen;
					if (pen != 0 && !end_marker)
					{
						while (x_accumulator < 0x10000 && x != x_end)
						{
							row[x] = (uint16_t)(color | pen);
							x += x_delta;
							x_accumulator += x_zoom;
						}
					}
					else
					{
						while (x_accumulator < 0x10000 && x != x_end)
						{
							x += x_delta;
							x_accumulator += x_zoom;
						}
					}
					x_accumulator -= 0x10000;
				}
				if (end_pen != 0 && last_pen == pen_mask)
					break;
			}
			return;
		}
	}
#endif

	/* Most System 32 sprites are direct-palette sprites, and most rows are not
	   affected by the secondary (leave-alone) clip. In that case a source pen
	   has one final pixel value for every zoomed copy. Resolve transparency once
	   per pen, skip transparent runs without calling put_sprite_pixel() for every
	   output pixel, and only test the leading clipped prefix once per pen. */
	if (!sprite->outside_row)
	{
		/* draw_sprite() already clips the trailing edge by adjusting x_end. When
		   the row also starts inside the primary clip, every destination pixel is
		   in-bounds. Avoid the generic leading-edge state checks for every pen. */
		const bool starts_inside = x >= sprite->inside->left && x <= sprite->inside->right;
		if (starts_inside)
		{
			uint16_t *const row = sprite->row;
			const bool shadow = sprite->shadow;
			const bool indirect = sprite->indirect;
			const int color = sprite->color;
			const int transparent_bits = sprite->transparent_bits;

			sprite_graphics_reader_init(&reader, from_ram, bank, address);
			while (x != x_end)
			{
				const uint32_t word = sprite_graphics_next(&reader);
				int pen = 0;
				/* Direct-palette pen zero is transparent. Skip the per-pen decode,
				   marker and palette branches for an all-zero source word. */
				if (!indirect && word == 0)
				{
					skip_transparent_sprite_word(pens, &x, x_end, x_delta, x_zoom, &x_accumulator);
					continue;
				}
				for (int index = 0; index < pens && x != x_end; index++)
				{
					bool drawable = false;
					uint16_t pixel = 0;

					pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
					const int skipped_pen = (index == 0 || index == pens - 1) ? end_pen : 0;
					if (pen != skipped_pen)
					{
						if (!indirect)
						{
							drawable = pen != 0;
							pixel = (uint16_t)(color | pen);
						}
						else
						{
							const int mapped = sprite->bits8 ?
								sprite->table[pen >> 4] | (pen & 0x0f) : sprite->table[pen];
							drawable = (mapped & transparent_bits) != transparent_bits;
							pixel = (uint16_t)mapped;
						}
					}
					if (drawable)
					{
						while (x_accumulator < 0x10000 && x != x_end)
						{
							if (shadow) row[x] &= 0x7fffu;
							else row[x] = pixel;
							x += x_delta;
							x_accumulator += x_zoom;
						}
					}
					while (x_accumulator < 0x10000 && x != x_end)
					{
						x += x_delta;
						x_accumulator += x_zoom;
					}
					x_accumulator -= 0x10000;
				}
				if (end_pen != 0 && pen == pen_mask)
					break;
			}
			return;
		}

		const int clip_edge = x_delta > 0 ? sprite->inside->left : sprite->inside->right;
		const bool enters_inside = x_delta > 0 ? x >= clip_edge : x <= clip_edge;
		bool inside = enters_inside;
		uint16_t *const row = sprite->row;
		const bool shadow = sprite->shadow;
		const bool indirect = sprite->indirect;
		const int color = sprite->color;
		const int transparent_bits = sprite->transparent_bits;

		sprite_graphics_reader_init(&reader, from_ram, bank, address);
		while (x != x_end)
		{
			const uint32_t word = sprite_graphics_next(&reader);
			int pen = 0;
			if (!indirect && word == 0)
			{
				skip_transparent_sprite_word(pens, &x, x_end, x_delta, x_zoom, &x_accumulator);
				if (!inside && x != x_end &&
					(x_delta > 0 ? x >= clip_edge : x <= clip_edge))
					inside = true;
				continue;
			}
			for (int index = 0; index < pens; index++)
			{
				const int skipped_pen = (index == 0 || index == pens - 1) ? end_pen : 0;
				bool drawable;
				uint16_t pixel = 0;

				pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
				if (pen == skipped_pen)
					drawable = false;
				else if (!indirect)
				{
					drawable = pen != 0;
					pixel = (uint16_t)(color | pen);
				}
				else
				{
					const int mapped = sprite->bits8 ?
						sprite->table[pen >> 4] | (pen & 0x0f) : sprite->table[pen];
					drawable = (mapped & transparent_bits) != transparent_bits;
					pixel = (uint16_t)mapped;
				}

				if (drawable)
				{
					/* x is monotonic, and draw_sprite() has already clipped the
					   trailing edge.  Only the leading prefix can be off-screen. */
					while (!inside && x_accumulator < 0x10000 && x != x_end &&
						(x_delta > 0 ? x < clip_edge : x > clip_edge))
					{
						x += x_delta;
						x_accumulator += x_zoom;
					}
					if (!inside && x != x_end &&
						(x_delta > 0 ? x >= clip_edge : x <= clip_edge))
						inside = true;
					while (inside && x_accumulator < 0x10000 && x != x_end)
					{
						if (shadow) row[x] &= 0x7fff;
						else row[x] = pixel;
						x += x_delta;
						x_accumulator += x_zoom;
					}
				}
				while (x_accumulator < 0x10000 && x != x_end)
				{
					x += x_delta;
					x_accumulator += x_zoom;
				}
				if (!inside && x != x_end &&
					(x_delta > 0 ? x >= clip_edge : x <= clip_edge))
					inside = true;
				x_accumulator -= 0x10000;
			}
			if (end_pen != 0 && pen == pen_mask)
				break;
		}
		return;
	}

	sprite_graphics_reader_init(&reader, from_ram, bank, address);
	while (x != x_end)
	{
		const uint32_t word = sprite_graphics_next(&reader);
		int pen = 0;
		if (!sprite->indirect && word == 0)
		{
			skip_transparent_sprite_word(pens, &x, x_end, x_delta, x_zoom, &x_accumulator);
			continue;
		}

		for (int index = 0; index < pens; index++)
		{
			const int skipped_pen = (index == 0 || index == pens - 1) ? end_pen : 0;

			pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
			while (x_accumulator < 0x10000 && x != x_end)
			{
				put_sprite_pixel(sprite, x, pen, skipped_pen);
				x += x_delta;
				x_accumulator += x_zoom;
			}
			x_accumulator -= 0x10000;
		}
		if (end_pen != 0 && pen == pen_mask)
			break;
	}
}

/* A sprite entry (8 words): flags, source height and width, screen height (and bank bits), screen
   width, y, x, the graphics' offset in the bank, and the color. Hands back how many more entries it
   takes: an indirect table kept in the list takes two. */
#ifdef __PSP__
static void native_add(const sprite_drawing *sprite, bool from_ram, uint32_t bank, uint32_t address,
	int source_width, int source_height, int width, int height, int end_pen,
	bool flip_x, bool flip_y, int left, int top, const area *inside, const area *outside);
#endif

static int draw_sprite(uint32_t entry, int x_offset, int y_offset, const area *inside, const area *outside)
{
	static const uint16_t transparent_bits[4][4] = {
		{ 0x7fff, 0x3fff, 0x1fff, 0x0fff },
		{ 0x3fff, 0x1fff, 0x0fff, 0x07ff },
		{ 0x3fff, 0x1fff, 0x0fff, 0x07ff },
		{ 0x1fff, 0x0fff, 0x07ff, 0x03ff }
	};
	const uint8_t *latched = s32_board.sprite_control_latched;
	const uint16_t flags = sprite_word(entry);
	const uint16_t size = sprite_word(entry + 1);
	const uint16_t height_word = sprite_word(entry + 2);
	const uint16_t width_word = sprite_word(entry + 3);
	const bool table_inline = bit(flags, 12);
	const bool from_ram = bit(flags, 10);
	const bool flip_y = bit(flags, 7);
	const bool flip_x = bit(flags, 6);
	const int source_height = size >> 8;
	const int height = height_word & 0x3ff;
	const int width = width_word & 0x3ff;
	const uint32_t bank = ((width_word & 0x0800) >> 11 | (width_word & 0x4000) >> 13) % (video.sprite_banks ? video.sprite_banks : 1);
	const int taken = (bit(flags, 13) && table_inline) ? 2 : 0;
	sprite_drawing sprite;
	int source_width;
	int end_pen;
	int x;
	int y;
	int x_delta = 1;
	int y_delta = 1;
	int x_end;
	int y_end;
	int x_zoom;
	int y_zoom;
	int y_accumulator = 0;
	uint32_t address = sprite_word(entry + 6) | (uint32_t)(height_word & 0xf000) << 4;

	sprite.inside = inside;
	sprite.outside = outside;
	sprite.indirect = bit(flags, 13);
	sprite.shadow = bit(flags, 11) && bit(latched[5], 0);
	sprite.bits8 = bit(flags, 9);
	sprite.color = 0x8000 | (sprite_word(entry + 7) & (sprite.bits8 ? 0x7f00 : 0x7ff0));
	source_width = sprite.bits8 ? (size & 0x3f) : ((size >> 1) & 0x3f);
	end_pen = bit(flags, 8) ? 0 : (sprite.bits8 ? 0xff : 0x0f);
	if (source_width == 0 || source_height == 0 || width == 0 || height == 0)
		return taken;

	sprite.transparent_bits = transparent_bits[latched[4] & 3][latched[5] & 3];
	if (sprite.bits8)
		sprite.transparent_bits &= 0xfff0;
	if (sprite.indirect)
	{
		/* the table follows the entry, or is an entry of the list picked by the color word */
		const uint32_t table = table_inline ? entry + 8 : 8 * (uint32_t)(sprite_word(entry + 7) & 0x1fff);

		for (int index = 0; index < 16; index++)
			sprite.table[index] = (uint16_t)((sprite_word(table + (uint32_t)index) & (sprite.bits8 ? 0xfff0 : 0xffff)) |
				(bit(latched[5], 0) ? 0x8000 : 0));
	}

	if (s32_video_sprite_observer != NULL && !from_ram)
	{
		/* the pixel each pen puts in the buffer, as put_sprite_pixel works it out */
		uint16_t pixels[256];
		const int pens = sprite.bits8 ? 256 : 16;

		for (int pen = 0; pen < pens; pen++)
			pixels[pen] = (uint16_t)(!sprite.indirect ? (sprite.color | pen)
				: (sprite.bits8 ? sprite.table[pen >> 4] | (pen & 0x0f) : sprite.table[pen]));
		s32_video_sprite_observer(bank << 20 | (address & 0xfffff), source_width, source_height, sprite.bits8,
			end_pen == 0, pixels);
	}

	x_zoom = (((sprite.bits8 ? 4 : 8) * source_width) << 16) / width;
	y_zoom = (source_height << 16) / height;

	/* place it: the list's offset, then its alignment (0 or 3 centered, 1 by the far edge, 2 by the near) */
	x = sign_extend(sprite_word(entry + 5), 12) + (bit(flags, 4) ? x_offset : 0) + video.sprite_side;
	y = sign_extend(sprite_word(entry + 4), 12) + (bit(flags, 5) ? y_offset : 0);
	switch (flags & 3)
	{
		case 0:
		case 3: x -= (width - 1) / 2; break;
		case 1: x -= width - 1; break;
		default: break;
	}
	switch ((flags >> 2) & 3)
	{
		case 0:
		case 3: y -= (height - 1) / 2; break;
		case 1: y -= height - 1; break;
		default: break;
	}
#ifdef __PSP__
	const int native_left = x;
	const int native_top = y;
#endif
	if (flip_x)
	{
		x += width - 1;
		x_delta = -1;
	}
	if (flip_y)
	{
		y += height - 1;
		y_delta = -1;
	}
	x_end = x + x_delta * width;
	y_end = y + y_delta * height;

	/* rows end at the sprite's width, or at the clip. (MAME tests a flipped sprite's end against the clip's
	   right edge instead of its left one, so the sprite runs on to the left edge reading whatever follows
	   it in the ROM: an opaque one, which ignores end codes, leaves copies of the next frames there. The
	   reference, tools/reference/mame/sega/segas32_v.cpp, has the same line fixed.) */
	if (x_delta > 0 && x_end > inside->right)
	{
		x_end = inside->right + 1;
		if (x >= x_end)
			return taken;
	}
	if (x_delta < 0 && x_end < inside->left)
	{
		x_end = inside->left - 1;
		if (x <= x_end)
			return taken;
	}

#ifdef __PSP__
	if (native_collect)
	{
		native_add(&sprite, from_ram, bank, address, source_width, source_height, width, height,
			end_pen, flip_x, flip_y, native_left, native_top, inside, outside);
		return taken;
	}
#endif
	for (int row = y; row != y_end; row += y_delta)
	{
		if (row >= inside->top && row <= inside->bottom)
		{
			video.sprite_rows[video.shown_sprites ^ 1][row] = true;
#ifdef __PSP__
			{
				const int last_x = x_end - x_delta;
				int row_left = x < last_x ? x : last_x;
				int row_right = x > last_x ? x : last_x;
				uint16_t *left = &video.sprite_left[video.shown_sprites ^ 1][row];
				uint16_t *right = &video.sprite_right[video.shown_sprites ^ 1][row];
				if (row_left < inside->left) row_left = inside->left;
				if (row_right > inside->right) row_right = inside->right;
				if (row_left <= row_right)
				{
					if (*left == UINT16_MAX)
						*left = (uint16_t)row_left, *right = (uint16_t)row_right;
					else
					{
						if (row_left < *left) *left = (uint16_t)row_left;
						if (row_right > *right) *right = (uint16_t)row_right;
					}
				}
			}
#endif
			sprite.row = video.sprites[video.shown_sprites ^ 1][row];
			sprite.outside_row = row >= outside->top && row <= outside->bottom;
			draw_sprite_row(&sprite, from_ram, bank, address, x, x_end, x_delta, x_zoom, end_pen);
		}
		/* the zoom steps through the source rows */
		y_accumulator += y_zoom;
		address += (uint32_t)(source_width * (y_accumulator >> 16));
		y_accumulator &= 0xffff;
	}
	return taken;
}

/* The list in sprite RAM, 16 bytes an entry, its command in the top two bits of the first word: draw a
   sprite, set the clips (bit 12 the one to draw in, bit 13 the one to leave alone), jump (and with
   bit 13, set the offset sprites can add), or end. */
static void draw_sprite_list(void)
{
	const bool wide = video.wide && !bit(s32_board.sprite_control_latched[6], 0);
	const int side = wide ? S32_VIDEO_WIDE_SIDE : 0;
	const area screen = { 0, wide || bit(s32_board.sprite_control_latched[6], 0) ? 415 : 319, 0, HEIGHT - 1 };
	area inside = screen;
	area outside = { 0, -1, 0, -1 };
	int x_offset = 0;

	video.sprite_side = side;
	int y_offset = 0;
	int number = 0;

	for (int entries = 0; entries < 0x20000 / 16; entries++)
	{
		const uint32_t entry = 8 * (uint32_t)(number & 0x1fff);
		const uint16_t command = sprite_word(entry);

		switch (command >> 14)
		{
			case 0:
				number += 1 + draw_sprite(entry, x_offset, y_offset, &inside, &outside);
#ifdef __PSP__
#endif
				break;
			case 1:
				if (bit(command, 12))
				{
					inside.left = sign_extend(sprite_word(entry + 2), 12);
					inside.right = sign_extend(sprite_word(entry + 3), 12);
					inside.top = sign_extend(command, 12);
					inside.bottom = sign_extend(sprite_word(entry + 1), 12);
					if (wide && inside.left <= 0 && inside.right >= 319)
						inside.right = screen.right;    /* (the whole screen: the wide one) */
					else
					{
						inside.left += side;
						inside.right += side;
					}
					clip_area(&inside, &screen);
				}
				if (bit(command, 13))
				{
					outside.left = sign_extend(sprite_word(entry + 6), 12) + side;
					outside.right = sign_extend(sprite_word(entry + 7), 12) + side;
					outside.top = sign_extend(sprite_word(entry + 4), 12);
					outside.bottom = sign_extend(sprite_word(entry + 5), 12);
				}
				number++;
				break;
			case 2:
				if (bit(command, 13))
				{
					y_offset = sign_extend(sprite_word(entry + 1), 12);
					x_offset = sign_extend(sprite_word(entry + 2), 12);
				}
				number = command & 0x1fff;
				break;
			default:
				return;
		}
	}
}

static bool plan_this = true;     /* s32_video_plan */
static bool plan_next = true;

void s32_video_plan(bool this_frame, bool next_frame)
{
	plan_this = this_frame;
	plan_next = next_frame;
}

bool s32_video_picture_planned(void)
{
	return plan_this;
}

#ifdef __PSP__
static void draw_sprite_list_psp(int buffer)
{
	if (native_sprites_enabled && gu_compositor != NULL)
	{
		native_target = &native_lists[buffer];
		native_target->count = 0;
		native_target->table_count = 0;
		native_target->has_ram = false;
		native_target->ram_texture = native_ram_raw[buffer] ? (uint8_t *)(((uintptr_t)native_ram_raw[buffer] + 63u) & ~(uintptr_t)63u) : NULL;
		native_buffer = buffer;
		native_ram_x = native_ram_y = native_ram_row = 0;
		native_serial++;
		native_collect = true;
		draw_sprite_list();
		native_collect = false;
		native_valid[buffer] = true;
		return;
	}
	native_valid[buffer] = false;    /* the software mixer (console sheet) draws the sprite buffer */
	sprite_cpu_dirty[buffer] = true;
	draw_sprite_list();
}
#endif

void s32_video_sprites(bool erase, bool draw)
{
	if (!plan_this && !plan_next)
		return;
	if (erase && plan_next)
	{
		uint16_t *shown = &video.sprites[video.shown_sprites][0][0];
		memset(video.sprite_rows[video.shown_sprites], 0, sizeof(video.sprite_rows[video.shown_sprites]));
#ifdef __PSP__
		memset(video.sprite_left[video.shown_sprites], 0xff, sizeof(video.sprite_left[video.shown_sprites]));
		memset(video.sprite_right[video.shown_sprites], 0, sizeof(video.sprite_right[video.shown_sprites]));
		if (sprite_cpu_dirty[video.shown_sprites])
		{
			sprite_cpu_dirty[video.shown_sprites] = false;
#endif
		s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_CLEAR, true);
		for (size_t index = 0; index < (size_t)HEIGHT * WIDTH; index++)
			shown[index] = 0xffff;
		s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_CLEAR, false);
#ifdef __PSP__
		}
#endif
	}
	if (draw)
	{
		video.shown_sprites ^= 1;
		if (plan_next)
		{
			s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_DRAW, true);
#ifdef __PSP__
			draw_sprite_list_psp(video.shown_sprites ^ 1);
#else
			draw_sprite_list();
#endif
			s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_DRAW, false);
		}
	}
}

/* ---- the mixer ---- */

/* Which color offset a layer takes (0x3E bit 15 and the layer's bit there pick how its own flag counts) */
static uint8_t color_offsets(bool layer_bit, bool layer_flag)
{
	switch ((bit(mixer_register(0x3e), 15) ? 2 : 0) | (layer_bit ? 1 : 0))
	{
		case 1: return 2;
		case 2: return layer_flag ? 0 : 2;
		default: return layer_flag ? 0 : 1;
	}
}

/* The sprite groups a layer blends with: the group equal to a value, at most it, at least it, or all */
static uint16_t sprite_blend(int encoding)
{
	const int value = encoding & 0x0f;

	switch ((encoding >> 4) & 3)
	{
		case 0: return (uint16_t)(1 << value);
		case 1: return (uint16_t)((1 << value) | ((1 << value) - 1));
		case 2: return (uint16_t)(~((1 << value) - 1) & 0xffff);
		default: return 0xffff;
	}
}

typedef struct sprite_grouping
{
	uint8_t shift;      /* where the group is in a sprite pixel */
	uint8_t mask;
	uint8_t base;       /* the first group's priority register */
} sprite_grouping;

/* The sprite groupings register 0x4C picks */
static const sprite_grouping groupings[16] = {
	{ 14, 0x00, 0x01 }, { 14, 0x01, 0x02 }, { 13, 0x03, 0x04 }, { 12, 0x07, 0x08 },
	{ 14, 0x01, 0x00 }, { 13, 0x03, 0x00 }, { 12, 0x07, 0x00 }, { 11, 0x0f, 0x00 },
	{ 14, 0x01, 0x00 }, { 13, 0x03, 0x00 }, { 12, 0x07, 0x00 }, { 11, 0x0f, 0x00 },
	{ 13, 0x01, 0x00 }, { 12, 0x03, 0x00 }, { 11, 0x07, 0x00 }, { 10, 0x0f, 0x00 }
};

#ifdef __PSP__
static void native_emit(const s32_video_gu_sprite *base, const s32_sprite_atlas_ref *ref, int left, int top,
	int width, int height, int src_width, int src_height, bool flip_x, bool flip_y, int l, int r, int t, int b)
{
	s32_video_gu_native_sprites *const list = native_target;
	s32_video_gu_sprite *out;
	int a0, a1, c0, c1;

	if (l > r || t > b || list->count >= S32_VIDEO_GU_SPRITE_MAX)
		return;
	out = &list->sprites[list->count++];
	*out = *base;
	out->x = (int16_t)l;
	out->y = (int16_t)t;
	out->w = (uint16_t)(r - l + 1);
	out->h = (uint16_t)(b - t + 1);
	/* destination pixel edges, in source texels (1:1 unless the sprite is zoomed) */
	a0 = (int)(((int64_t)(l - left) * src_width) / width);
	a1 = (int)(((int64_t)(r + 1 - left) * src_width) / width);
	c0 = (int)(((int64_t)(t - top) * src_height) / height);
	c1 = (int)(((int64_t)(b + 1 - top) * src_height) / height);
	if (!flip_x) { out->u0 = (uint16_t)(ref->x + a0); out->u1 = (uint16_t)(ref->x + a1); }
	else         { out->u0 = (uint16_t)(ref->x + src_width - a0); out->u1 = (uint16_t)(ref->x + src_width - a1); }
	if (!flip_y) { out->v0 = (uint16_t)(ref->y + c0); out->v1 = (uint16_t)(ref->y + c1); }
	else         { out->v0 = (uint16_t)(ref->y + src_height - c0); out->v1 = (uint16_t)(ref->y + src_height - c1); }
}

/* the quad, or around a clip hole: the part above, below, left and right of it */
static void native_emit_clipped(const s32_video_gu_sprite *base, const s32_sprite_atlas_ref *ref, int left, int top,
	int width, int height, int src_width, int src_height, bool flip_x, bool flip_y,
	int l, int r, int t, int b, const area *outside)
{
	if (outside->left <= outside->right && outside->top <= outside->bottom &&
		l <= outside->right && r >= outside->left && t <= outside->bottom && b >= outside->top)
	{
		const int mt = outside->top > t ? outside->top : t;
		const int mb = outside->bottom < b ? outside->bottom : b;
		native_emit(base, ref, left, top, width, height, src_width, src_height, flip_x, flip_y, l, r, t, outside->top - 1 < b ? outside->top - 1 : b);
		native_emit(base, ref, left, top, width, height, src_width, src_height, flip_x, flip_y, l, r, outside->bottom + 1 > t ? outside->bottom + 1 : t, b);
		native_emit(base, ref, left, top, width, height, src_width, src_height, flip_x, flip_y, l, outside->left - 1 < r ? outside->left - 1 : r, mt, mb);
		native_emit(base, ref, left, top, width, height, src_width, src_height, flip_x, flip_y, outside->right + 1 > l ? outside->right + 1 : l, r, mt, mb);
		return;
	}
	native_emit(base, ref, left, top, width, height, src_width, src_height, flip_x, flip_y, l, r, t, b);
}

static uint16_t native_table_index(s32_video_gu_native_sprites *list, const sprite_drawing *sprite)
{
	uint16_t entry[17];

	memcpy(entry, sprite->table, sizeof(sprite->table));
	entry[16] = sprite->transparent_bits;
	for (int i = 0; i < list->table_count; i++)
		if (memcmp(list->tables[i], entry, sizeof(entry)) == 0)
			return (uint16_t)i;
	if (list->table_count >= S32_VIDEO_GU_PEN_TABLES)
		return 0xffffu;
	memcpy(list->tables[list->table_count], entry, sizeof(entry));
	return (uint16_t)list->table_count++;
}

/* A sprite whose graphics are in sprite RAM: its pens, end codes applied, go into a swizzled PSM_T8 texture of their
   own (shelf packed, one per sprite list) that the GE draws from like an atlas page. */
static bool native_ram_copy(const sprite_drawing *sprite, uint32_t address, int source_width, int source_height,
	int end_pen, uint16_t *out_x, uint16_t *out_y)
{
	s32_video_gu_native_sprites *const list = native_target;
	const unsigned pens = sprite->bits8 ? 4u : 8u;
	const int src_width = source_width * (int)pens;
	uint8_t *texture;

	if (src_width > S32_VIDEO_GU_RAM_TEXTURE_WIDTH || source_height > S32_VIDEO_GU_RAM_TEXTURE_HEIGHT)
		return false;
	if (!list->ram_texture)
	{
		const size_t bytes = (size_t)S32_VIDEO_GU_RAM_TEXTURE_WIDTH * S32_VIDEO_GU_RAM_TEXTURE_HEIGHT;
		if (!native_ram_raw[native_buffer])
			native_ram_raw[native_buffer] = (uint8_t *)malloc(bytes + 64u);
		if (!native_ram_raw[native_buffer])
			return false;
		list->ram_texture = (uint8_t *)(((uintptr_t)native_ram_raw[native_buffer] + 63u) & ~(uintptr_t)63u);
	}
	texture = list->ram_texture;
	if (native_ram_x + src_width > S32_VIDEO_GU_RAM_TEXTURE_WIDTH)
	{
		native_ram_x = 0;
		native_ram_y += native_ram_row;
		native_ram_row = 0;
	}
	if (native_ram_y + source_height > S32_VIDEO_GU_RAM_TEXTURE_HEIGHT)
		return false;
	for (int row = 0; row < source_height; row++)
	{
		const unsigned y = (unsigned)(native_ram_y + row);
		const uint32_t row_address = address + (uint32_t)row * (uint32_t)source_width;
		bool ended = false;

		for (int w = 0; w < source_width; w++)
		{
			const uint32_t word = big_endian_word(&s32_board.sprite_ram[(((row_address + (uint32_t)w) & 0xfffffu) & 0x7fffu) * 4]);
			for (unsigned i = 0; i < pens; i++)
			{
				unsigned pen = sprite->bits8 ? (word >> (24u - 8u * i)) & 0xffu : (word >> (28u - 4u * i)) & 0x0fu;
				const unsigned x = (unsigned)native_ram_x + (unsigned)w * pens + i;

				if (ended)
					pen = 0;
				else if (end_pen != 0 && (i == 0 || i == pens - 1u) && pen == (unsigned)end_pen)
				{
					if (i == pens - 1u)
						ended = true;
					pen = 0;
				}
				texture[(size_t)(y >> 3) * S32_VIDEO_GU_RAM_TEXTURE_WIDTH * 8u + (size_t)(x >> 4) * 128u + (size_t)(y & 7u) * 16u + (x & 15u)] = (uint8_t)pen;
			}
		}
	}
	*out_x = (uint16_t)native_ram_x;
	*out_y = (uint16_t)native_ram_y;
	native_ram_x += src_width;
	if (source_height > native_ram_row)
		native_ram_row = source_height;
	list->has_ram = true;
	return true;
}

/* Record one sprite for the GE instead of drawing it: direct, through a pen table, shadow, from the atlas or from
   sprite RAM. A clip hole splits the quad around it. */
static void native_add(const sprite_drawing *sprite, bool from_ram, uint32_t bank, uint32_t address,
	int source_width, int source_height, int width, int height, int end_pen,
	bool flip_x, bool flip_y, int left, int top, const area *inside, const area *outside)
{
	const unsigned pens = sprite->bits8 ? 4u : 8u;
	const uint16_t sprite_control = mixer_register(0x4c);
	const sprite_grouping grouping = groupings[sprite_control & 0x0fu];
	const unsigned color = (unsigned)sprite->color & 0xffffu;
	const int right = left + width - 1;
	const int bottom = top + height - 1;
	const int src_width = source_width * (int)pens;
	s32_sprite_atlas_ref ref;
	s32_video_gu_sprite base;
	unsigned group_bits = 0;
	int l, r, t, b;

	if (sprite->shadow && !bit(sprite_control, 2))
		return;
	l = left > inside->left ? left : inside->left;
	r = right < inside->right ? right : inside->right;
	t = top > inside->top ? top : inside->top;
	b = bottom < inside->bottom ? bottom : inside->bottom;
	if (l > r || t > b)
		return;
	memset(&base, 0, sizeof(base));
	base.table = 0xffffu;
	if (from_ram)
	{
		if (!native_ram_copy(sprite, address, source_width, source_height, end_pen, &ref.x, &ref.y))
			return;
		ref.page = S32_VIDEO_GU_RAM_PAGE;
	}
	else
	{
		if (!s32_sprite_atlas_find(bank << 20 | (address & 0xfffffu), (unsigned)src_width,
			(unsigned)source_height, sprite->bits8 ? 8u : 4u, &ref))
			return;
		if (!s32_sprite_atlas_pin(ref.page, end_pen == 0, native_serial))
			return;
	}
	base.page = ref.page;
	base.color = (uint16_t)color;
	base.bits8 = sprite->bits8 ? 1 : 0;
	base.opaque = end_pen == 0 ? 1 : 0;
	base.shadow = sprite->shadow ? 1 : 0;
	if (sprite->indirect)
	{
		base.table = native_table_index(native_target, sprite);
		if (base.table == 0xffffu)
			return;
	}
	if (sprite->shadow)
		/* a shadow clears bit 15 of what is in the sprite buffer, which is 0xffff where nothing is: its group is that of 0x7fff */
		group_bits = 1u << ((0x7fffu >> grouping.shift) & grouping.mask);
	else if (!sprite->indirect)
		group_bits = 1u << ((color >> grouping.shift) & grouping.mask);
	else
	{
		/* the groups the table's colors belong to: one record for each */
		const unsigned count = sprite->bits8 ? 256u : 16u;
		for (unsigned pen = (end_pen != 0 ? 1u : 0u); pen < count; pen++)
		{
			const unsigned pixel = sprite->bits8 ? (sprite->table[pen >> 4] | (pen & 0x0fu)) : sprite->table[pen];
			if ((pixel & sprite->transparent_bits) != sprite->transparent_bits)
				group_bits |= 1u << ((pixel >> grouping.shift) & grouping.mask);
		}
	}
	for (unsigned g = 0; g < 16; g++)
		if (group_bits & (1u << g))
		{
			base.group = (uint8_t)g;
			native_emit_clipped(&base, &ref, left, top, width, height, src_width, source_height, flip_x, flip_y,
				l, r, t, b, outside);
		}
}
#endif

#ifdef __PSP__
/* Inactive group LUTs can survive a mode switch. Invalidate those conservatively on
   every palette write; active groups keep exact mapped-range invalidation. */
static bool gu_sprite_group_uses_palette_index(unsigned group, uint16_t sprite_control,
                                                uint32_t palette_index)
{
	const sprite_grouping grouping = groupings[sprite_control & 0x0fu];
	if (group > grouping.mask)
		return true;
	{
		const uint16_t group_control = mixer_register(2u * (grouping.base | group));
		const uint16_t palette_control = (sprite_control & 3u) != 3u ? group_control : sprite_control;
		const unsigned raw_max = (1u << grouping.shift) - 1u;
		return gu_palette_mapping_uses_index(palette_control, raw_max, palette_index);
	}
}
#endif

/* The first layer down the list that is not transparent there; the backdrop always is. A sprite pixel
   all ones lets the layers below show, and the shadow pen darkens them. */
static const mix_layer *top_layer(const mix_layer *entry, const uint16_t *const *rows, int x, int sprite_pixel,
	int shadow_mask, int sprite_bits, int shadow_pen, int *pixel, int *shadow)
{
	for (;; entry++)
	{
		if (entry->index != LAYER_SPRITES)
		{
			*pixel = entry->index == LAYER_BACKDROP ? *rows[LAYER_BACKDROP] :
#ifdef __PSP__
				(video.layers_precolored ? rows[entry->index][x] : rows[entry->index][x] & 0x1fff);
#else
				(rows[entry->index][x] & 0x1fff);
#endif
			if (*pixel != 0 || entry->index == LAYER_BACKDROP)
				return entry;
			continue;
		}
		*pixel = sprite_pixel;
		*shadow = ~sprite_pixel & shadow_mask;
		if ((sprite_pixel & 0x7fff) != 0x7fff)
		{
			*pixel = sprite_pixel & sprite_bits;
			if ((*pixel & 0x7ffe) != shadow_pen)
				return entry;
			*shadow = 1;
		}
	}
}

/* The transparent sprite sentinel is the common case. It contributes neither a layer nor a shadow,
   so walk the already-sorted non-sprite layers directly and avoid sprite-group extraction and tests. */
static inline uint32_t palette_index(const mix_layer *entry, int pixel)
{
	return (entry->palette_base + ((pixel >> entry->shift) & 0xfff0) + (pixel & 0x0f)) & 0x3fff;
}

static inline __attribute__((always_inline)) const mix_layer *top_layer_without_sprites(
	const mix_layer *order, const uint16_t *const *ordered_rows, int count, int x, int *pixel)
{
	/* Up to seven fixed candidates. Pointer indirection and dynamic layer indexing are removed from
	   the per-pixel loop; only the row pointers and ordered metadata are prepared once per scanline. */
#ifdef __PSP__
#define S32_LAYER_PIXEL(n) (video.layers_precolored ? ordered_rows[n][x] : (ordered_rows[n][x] & 0x1fff))
#else
#define S32_LAYER_PIXEL(n) (ordered_rows[n][x] & 0x1fff)
#endif
	if (count > 1 && (*pixel = S32_LAYER_PIXEL(0)) != 0) return &order[0];
	if (count > 2 && (*pixel = S32_LAYER_PIXEL(1)) != 0) return &order[1];
	if (count > 3 && (*pixel = S32_LAYER_PIXEL(2)) != 0) return &order[2];
	if (count > 4 && (*pixel = S32_LAYER_PIXEL(3)) != 0) return &order[3];
	if (count > 5 && (*pixel = S32_LAYER_PIXEL(4)) != 0) return &order[4];
	if (count > 6 && (*pixel = S32_LAYER_PIXEL(5)) != 0) return &order[5];
	if (count > 7 && (*pixel = S32_LAYER_PIXEL(6)) != 0) return &order[6];
#undef S32_LAYER_PIXEL
	*pixel = *ordered_rows[count - 1];
	return &order[count - 1]; /* backdrop: always opaque, even when its index is zero */
}

static uint16_t palette_color(const mix_layer *entry, int pixel)
{
	return s32_board.palette[palette_index(entry, pixel)];
}

/* Direct GE-layer rendering stores final RGB555 colors in layer rows. The GE
   compositor normally consumes those rows, but a frame rejected for a partial
   blend mask or sprite shadow must still be renderable by the reference mixer. */
static inline bool mix_entry_precolored(const mix_layer *entry)
{
#ifdef __PSP__
	return video.layers_precolored && entry->index != LAYER_SPRITES;
#else
	(void)entry;
	return false;
#endif
}

static inline uint16_t mix_entry_color(const mix_layer *entry, int pixel)
{
#ifdef __PSP__
	if (mix_entry_precolored(entry))
		return (uint16_t)pixel & 0x7fffu;
#endif
	return palette_color(entry, pixel);
}

uint16_t s32_video_tile_pen_color(int tilemap, uint16_t color, int pen)
{
	const uint16_t control = mixer_register(0x20 + 2 * (uint32_t)(LAYER_NBG0 + tilemap));
	mix_layer layer;

	layer.palette_base = (uint16_t)((control & 0x00f0) << 6);
	layer.shift = (control >> 8) & 3;
	return palette_color(&layer, ((color & 0x1ff) << 4 | (pen & 0x0f)) & 0x1fff);
}

uint16_t s32_video_sprite_pixel_color(uint16_t pixel)
{
	const uint16_t sprite_control = mixer_register(0x4c);
	const sprite_grouping grouping = groupings[sprite_control & 0x0f];
	const int group = (pixel >> grouping.shift) & grouping.mask;
	const uint16_t control = mixer_register(2 * (uint32_t)(grouping.base | group));
	mix_layer sprites;

	sprites.palette_base = (uint16_t)((((sprite_control & 3) != 3) ? control : sprite_control) & 0x00f0) << 6;
	sprites.shift = (control >> 8) & 3;
	return palette_color(&sprites, pixel & (((1 << grouping.shift) - 1) & 0x3fff));
}

/* What the mixer mixes with, the same on every row of a frame: the layers' order under each sprite group */
typedef struct mix_frame
{
	int blend_factor;
	sprite_grouping grouping;
	int shadow_mask;
	int sprite_bits;
	int shadow_pen;
	uint8_t sprite_flips;
	int offsets[3][3];
	bool plain[3];              /* the color offsets 0, 1, 2 add nothing */
	int no_sprite_count;
	mix_layer no_sprite_order[8];
	mix_layer orders[16][8];
} mix_frame;

/* A palette color (5 bits a channel, as the board's words have them) as the frame's pixel */
#ifdef __PSP__
/* Resolved once when palette RAM changes: one dependent palette load instead of a
   palette-RAM lookup followed by a second RGB555-to-BGR565 lookup for every pixel. */
static uint16_t palette_output_psp[0x4000];
static uint32_t gu_palette_epoch = 1;
static uint64_t mix_rows_total, mix_solid_rows;
/* A conservative frame-to-frame raster cache. VRAM writes and register writes advance
   only the layers that consume that address; independent layer targets survive unrelated
   register animation and active-layer-list changes. */
static uint64_t layer_raster_vram_epoch[LAYERS] = { 1, 1, 1, 1, 1, 1, 1, 1 };
static uint64_t layer_raster_cached_epoch[LAYERS];
static uint32_t layer_raster_cached_palette_epoch[LAYERS];
static int layer_raster_cached_width;
static int layer_raster_cached_side;
static bool layer_raster_cached_wide;
static bool layer_raster_cache_valid;
static uint16_t *layer_raster_cached_targets[LAYERS];
static int layer_raster_cached_strides[LAYERS];
static uint64_t layer_raster_cache_hits, layer_raster_cache_misses;
static uint64_t layer_raster_cache_partial_frames;
static uint64_t layer_raster_cache_layers_reused, layer_raster_cache_layers_redrawn;
static uint64_t layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_COUNT];
static uint8_t layer_raster_observed_tilebank;

/* Keep enough exact-address history to identify hot VRAM writers without a 256 KiB
   per-word counter table in the PSP's small main RAM.  The table is drained with
   the five-second diagnostic report. */
typedef struct psp_vram_hot_word
{
	uint16_t word, value;
	uint32_t writes;
	bool valid;
} psp_vram_hot_word;
#define PSP_VRAM_HOT_WORD_COUNT 64
#define PSP_VRAM_HOT_WORD_PROBES 4
static psp_vram_hot_word psp_vram_hot_words[PSP_VRAM_HOT_WORD_COUNT];
static uint64_t psp_vram_layer_invalidations[LAYERS];
static uint64_t psp_vram_layer_register_invalidations[LAYERS];
static uint64_t psp_vram_layer_memory_invalidations[LAYERS];
/* Tilemap-chip registers are written as ordinary VRAM words, but the display
   samples their final values once per frame. Games commonly program temporary
   zoom/scroll/window values and restore them before the next display latch.
   Invalidating on each intermediate bus write needlessly rerasterizes full
   layers. Compare the 128 register words at the frame boundary instead. */
#define PSP_VIDEO_REGISTER_WORDS 128u
static uint16_t psp_video_register_snapshot[PSP_VIDEO_REGISTER_WORDS];
static bool psp_video_register_snapshot_valid;
static uint64_t psp_video_register_writes_seen;
static uint64_t psp_video_register_words_committed;

static void psp_vram_record_write(uint32_t word_index, uint16_t value)
{
	const uint16_t word = (uint16_t)(word_index & 0xffffu);
	const unsigned first = (word * 2654435761u) >> (32 - 6);
	int empty = -1, least = (int)first;
	for (unsigned probe = 0; probe < PSP_VRAM_HOT_WORD_PROBES; probe++)
	{
		const int i = (int)((first + probe) & (PSP_VRAM_HOT_WORD_COUNT - 1u));
		psp_vram_hot_word *entry = &psp_vram_hot_words[i];
		if (entry->valid && entry->word == word)
		{
			entry->value = value;
			if (entry->writes != UINT32_MAX) entry->writes++;
			return;
		}
		if (!entry->valid && empty < 0) empty = i;
		if (entry->writes < psp_vram_hot_words[least].writes) least = i;
	}
	if (empty >= 0) least = empty;
	psp_vram_hot_words[least].word = word;
	psp_vram_hot_words[least].value = value;
	psp_vram_hot_words[least].writes = 1;
	psp_vram_hot_words[least].valid = true;
}

static void psp_video_rebuild_text_character_usage(void)
{
	const uint16_t control = video_register(0x5c);
	const uint32_t map_base = (uint32_t)((control >> 4) & 0x1fu) << 11;
	memset(psp_text_character_row_users, 0, sizeof(psp_text_character_row_users));
	for (unsigned row = 0; row < 32; row++)
		for (unsigned column = 0; column < 64; column++)
		{
			const unsigned character = video_word(map_base + row * 64u + column) & 0x1ffu;
			if (psp_text_character_row_users[character][row] != UINT8_MAX)
				psp_text_character_row_users[character][row]++;
		}
	psp_text_usage_register = control;
	psp_text_usage_valid = true;
}

static bool psp_video_mark_text_map_row(unsigned map_row)
{
	const bool flip = bit(video_register(0x00), 9);
	bool visible = false;
	for (unsigned pixel = 0; pixel < 8; pixel++)
	{
		const int map_y = (int)(map_row * 8u + pixel);
		const int output_y = flip ? 255 - map_y : map_y;
		if (output_y >= video.visible.top && output_y <= video.visible.bottom)
		{
			layer_raster_dirty_rows[LAYER_TEXT][output_y] = 1;
			visible = true;
		}
	}
	return visible;
}

/* Text character graphics and the text map share physical VRAM. A map-cell write
   can therefore also alter one scanline of a glyph (notably on the upper pages).
   Track glyph use by map row so character writes dirty only rows displaying it. */
static bool psp_video_mark_text_character_row(uint32_t word_index)
{
	const uint16_t control = video_register(0x5c);
	const uint32_t address = (word_index & 0xffffu) * 2u;
	const uint32_t character_base = (uint32_t)(control & 7u) * 0x4000u;
	const bool flip = bit(video_register(0x00), 9);
	bool visible = false;
	if (address < character_base || address >= character_base + 0x4000u)
		return false;
	if (!psp_text_usage_valid || psp_text_usage_register != control)
		psp_video_rebuild_text_character_usage();
	{
		const uint32_t offset = address - character_base;
		const unsigned character = offset >> 5;
		const unsigned glyph_row = (offset & 31u) >> 2;
		for (unsigned map_row = 0; map_row < 32; map_row++)
			if (psp_text_character_row_users[character][map_row])
			{
				const int map_y = (int)(map_row * 8u + glyph_row);
				const int output_y = flip ? 255 - map_y : map_y;
				if (output_y >= video.visible.top && output_y <= video.visible.bottom)
				{
					layer_raster_dirty_rows[LAYER_TEXT][output_y] = 1;
					visible = true;
				}
			}
	}
	return visible;
}

static uint32_t psp_video_register_dependencies(uint32_t reg, uint16_t changed)
{
	const uint32_t nbg_mask = (1u << LAYER_NBG0) | (1u << LAYER_NBG1) |
		(1u << LAYER_NBG2) | (1u << LAYER_NBG3);
	uint32_t mask = 0;
	if (changed == 0) return 0;
	if (reg == 0x00)
	{
		if (changed & 0x000fu) mask |= nbg_mask;
		if (changed & 0x0100u) mask |= nbg_mask;	/* shared vertical flip enable */
		if (changed & 0x0200u) mask |= nbg_mask | (1u << LAYER_TEXT) |
			(1u << LAYER_BITMAP) | (1u << LAYER_BACKDROP);
		if (changed & 0x0400u) mask |= nbg_mask;	/* tile bank select */
		if (changed & 0x0800u) mask |= 1u << LAYER_BITMAP;	/* bitmap 4/8-bit mode */
		if (changed & 0x4000u) mask |= (1u << LAYER_NBG0) | (1u << LAYER_NBG1);
		/* Bit 15 changes the display width; the frame geometry key handles it. */
	}
	else if (reg == 0x02)
	{
		for (int number = 0; number < 4; number++)
			if (changed & ((1u << (6 + number)) | (1u << (11 + number))))
				mask |= 1u << (LAYER_NBG0 + number);
		if (changed & ((1u << 10) | (1u << 15))) mask |= 1u << LAYER_BITMAP;
		/* The low six bits only change the active-layer list, not layer pixels. */
	}
	else if (reg == 0x04) mask |= (1u << LAYER_NBG2) | (1u << LAYER_NBG3);
	else if (reg == 0x06)
	{
		for (int number = 0; number < 4; number++)
			if (changed & (0x0fu << (4 * number))) mask |= 1u << (LAYER_NBG0 + number);
	}
	else if (reg >= 0x10 && reg <= 0x1e)
		mask |= 1u << (reg < 0x18 ? LAYER_NBG0 : LAYER_NBG1);
	else if (reg >= 0x22 && reg <= 0x2e)
		mask |= 1u << (reg < 0x2a ? LAYER_NBG2 : LAYER_NBG3);
	else if (reg >= 0x30 && reg <= 0x36)
		mask |= 1u << (reg < 0x34 ? LAYER_NBG0 : LAYER_NBG1);
	else if (reg == 0x38) mask |= 1u << LAYER_NBG2;
	else if (reg == 0x3c) mask |= 1u << LAYER_NBG3;
	else if (reg >= 0x40 && reg <= 0x4e)
		mask |= 1u << (LAYER_NBG0 + ((reg - 0x40) >> 2));
	else if (reg >= 0x50 && reg <= 0x56)
		mask |= 1u << (reg < 0x54 ? LAYER_NBG0 : LAYER_NBG1);
	else if (reg == 0x5c) mask |= 1u << LAYER_TEXT;
	else if (reg == 0x5e) mask |= 1u << LAYER_BACKDROP;
	else if (reg >= 0x60 && reg <= 0x86)
	{
		const unsigned window = (reg - 0x60u) >> 3;
		const uint16_t selected = video_register(0x06);
		for (int number = 0; number < 4; number++)
			if (window < 4 && (selected & (1u << (4 * number + window))))
				mask |= 1u << (LAYER_NBG0 + number);
		if (window == 4) mask |= 1u << LAYER_BITMAP;
	}
	else if (reg == 0x88 || reg == 0x8a || reg == 0x8c)
		mask |= 1u << LAYER_BITMAP;
	else if (reg == 0x8e)
		mask = 0; /* More-off bits only change layer selection, not raster content. */
	else
		mask = (1u << LAYERS) - 1u; /* unknown/reserved register: conservative fallback */
	return mask;
}

/* Commit tilemap-chip register dependencies once, using the state that the
   video hardware will actually observe for this frame. This collapses repeated
   intermediate writes (including write-then-restore sequences) into at most one
   invalidation per affected layer and avoids rerendering a layer for a register
   value that did not survive until the display latch. */
static void psp_video_commit_register_changes(void)
{
	if (!psp_video_register_snapshot_valid)
	{
		for (unsigned index = 0; index < PSP_VIDEO_REGISTER_WORDS; index++)
			psp_video_register_snapshot[index] = video_word(0xff80u + index);
		psp_video_register_snapshot_valid = true;
		return;
	}

	for (unsigned index = 0; index < PSP_VIDEO_REGISTER_WORDS; index++)
	{
		const uint16_t current = video_word(0xff80u + index);
		const uint16_t previous = psp_video_register_snapshot[index];
		if (current != previous)
		{
			const uint32_t reg = index * 2u;
			const uint32_t dependency_mask = psp_video_register_dependencies(reg,
				(uint16_t)(previous ^ current));
			psp_video_register_words_committed++;
			for (int layer = 0; layer < LAYERS; layer++)
				if (dependency_mask & (1u << layer))
				{
					psp_vram_layer_invalidations[layer]++;
					psp_vram_layer_register_invalidations[layer]++;
					if (++layer_raster_vram_epoch[layer] == 0)
						layer_raster_vram_epoch[layer] = 1;
				}
			/* A changed text control can relocate the map/character RAM or flip
			   the complete text plane. Rebuild usage and force every text row. */
			if (dependency_mask & (1u << LAYER_TEXT))
			{
				if (reg == 0x5cu)
					psp_video_rebuild_text_character_usage();
				memset(layer_raster_dirty_rows[LAYER_TEXT], 1,
					sizeof(layer_raster_dirty_rows[LAYER_TEXT]));
			}
			psp_video_register_snapshot[index] = current;
		}
	}
}
#endif

#ifdef __PSP__
static inline uint16_t rgb555_channels_to_bgr565(int red, int green, int blue)
{
	return (uint16_t)((blue << 11) | ((green << 1 | green >> 4) << 5) | red);
}
#endif

static void mix_rows(void *context, int first, int last)
{
	const mix_frame *frame = (const mix_frame *)context;
	const int blend_factor = frame->blend_factor;
	const sprite_grouping grouping = frame->grouping;
	const int groups = grouping.mask + 1;
	/* the orders of the layers that have something on a row: a layer with nothing there is left out of them,
	   and they are made again when the rows that have nothing change */
	mix_layer orders[16][8];
	unsigned orders_for = ~0u;

	for (int y = first; y <= last; y++)
	{
		const uint16_t *rows[LAYERS];
		const uint16_t *ordered_rows[8];
		mix_layer ordered_layers[8];
		int ordered_count = 0;
		/* (the sprite buffer is scanned flipped as the sprite controls say) */
		const int sprite_y = bit(frame->sprite_flips, 1) ? video.visible.bottom - (y - video.visible.top) : y;
		int sprite_x = bit(frame->sprite_flips, 0) ? video.visible.right : video.visible.left;
		const int sprite_dx = bit(frame->sprite_flips, 0) ? -1 : 1;
		unsigned empty = 0;

		for (int index = LAYER_TEXT; index <= LAYER_BITMAP; index++)
		{
			if (video.layers[index].empty[y])
				empty |= 1u << index;
			rows[index] = video.layers[index].empty[y] ? transparent_row : layer_row(&video.layers[index], y);
		}
		rows[LAYER_SPRITES] = video.sprites[video.shown_sprites][sprite_y];
		rows[LAYER_BACKDROP] = layer_row(&video.layers[LAYER_BACKDROP], y);

		if (empty != orders_for)
		{
			for (int group = 0; group < groups; group++)
			{
				int kept = 0;

				for (const mix_layer *entry = frame->orders[group];; entry++)
				{
					if (entry->index > LAYER_BITMAP || !(empty & (1u << entry->index)))
						orders[group][kept++] = *entry;
					if (entry->index == LAYER_BACKDROP)
						break;
				}
			}
			orders_for = empty;
		}
		ordered_count = 0;
		for (int index = 0; index < frame->no_sprite_count; index++)
		{
			const mix_layer *entry = &frame->no_sprite_order[index];
			if (entry->index > LAYER_BITMAP || !(empty & (1u << entry->index)))
				ordered_layers[ordered_count++] = *entry;
		}
		for (int index = 0; index < ordered_count; index++)
			ordered_rows[index] = rows[ordered_layers[index].index];
#ifdef __PSP__
		mix_rows_total++;
#endif

#ifdef __PSP__
		/* If the selected sprite buffer has no pixels on this scanline and the topmost
		   non-sprite layer is fully opaque, there is no per-pixel priority decision to make.
		   Resolve that whole row with one palette lookup per pixel. This is the common
		   opaque-background case and skips the sprite read plus all lower-layer tests. */
		if (!video.sprite_rows[video.shown_sprites][sprite_y] && ordered_count > 0)
		{
			const mix_layer *top = &ordered_layers[0];
			const bool top_is_solid = top->index == LAYER_BACKDROP || video.layers[top->index].solid[y];
			if (top_is_solid && top->blend == 0 &&
				(video.layers_precolored || frame->plain[top->offsets]))
			{
				mix_solid_rows++;
				if (video.layers_precolored)
				{
					const uint16_t *source = rows[top->index];
					const uint16_t color = top->index == LAYER_BACKDROP ? *source : 0;
					for (int x = video.visible.left; x <= video.visible.right; x++)
					{
						const uint16_t pixel = top->index == LAYER_BACKDROP ? color : source[x];
						const uint16_t rgb = pixel & 0x7fffu;
						video.frame[y][x] = rgb555_channels_to_bgr565(rgb & 31, (rgb >> 5) & 31, (rgb >> 10) & 31);
					}
				}
				else if (top->index == LAYER_BACKDROP)
				{
					const uint16_t output = palette_output_psp[palette_index(top, *rows[LAYER_BACKDROP])];
					for (int x = video.visible.left; x <= video.visible.right; x++)
						video.frame[y][x] = output;
				}
				else
				{
					const uint16_t *source = rows[top->index];
					for (int x = video.visible.left; x <= video.visible.right; x++)
					{
						const int pixel = source[x] & 0x1fff;
						video.frame[y][x] = palette_output_psp[palette_index(top, pixel)];
					}
				}
				continue;
			}
		}

#endif

		for (int x = video.visible.left; x <= video.visible.right; x++, sprite_x += sprite_dx)
		{
			int shadow = 0;
			int pixel;
			int group = 0;
			const int sprite_pixel = rows[LAYER_SPRITES][sprite_x];
			const mix_layer *first_layer;

			if (__builtin_expect(sprite_pixel != 0xffff, 0))
			{
				group = (sprite_pixel >> grouping.shift) & grouping.mask;
				first_layer = top_layer(orders[group], rows, x, sprite_pixel, frame->shadow_mask,
					frame->sprite_bits, frame->shadow_pen, &pixel, &shadow);
			}
			else
				first_layer = top_layer_without_sprites(ordered_layers, ordered_rows, ordered_count, x, &pixel);
			{
#ifdef __PSP__
				if (first_layer->blend == 0 && !shadow && frame->plain[first_layer->offsets] &&
					!mix_entry_precolored(first_layer))
				{
					video.frame[y][x] = palette_output_psp[palette_index(first_layer, pixel)];
					continue;
				}
#endif
				uint16_t color = mix_entry_color(first_layer, pixel);
				const bool first_precolored = mix_entry_precolored(first_layer);
				int red = (color & 0x1f) + (first_precolored ? 0 : frame->offsets[first_layer->offsets][0]);
				int green = ((color >> 5) & 0x1f) + (first_precolored ? 0 : frame->offsets[first_layer->offsets][1]);
				int blue = ((color >> 10) & 0x1f) + (first_precolored ? 0 : frame->offsets[first_layer->offsets][2]);

				if (first_layer->blend != 0)
				{
					int below;
					const mix_layer *second;
					if (sprite_pixel == 0xffff)
						second = top_layer_without_sprites(first_layer + 1,
							ordered_rows + (first_layer + 1 - ordered_layers), ordered_count - (int)(first_layer + 1 - ordered_layers), x, &below);
					else
						second = top_layer(first_layer + 1, rows, x, sprite_pixel, frame->shadow_mask,
							frame->sprite_bits, frame->shadow_pen, &below, &shadow);

					if (bit(first_layer->blend, second->index)
						&& (second->index != LAYER_SPRITES || bit(first_layer->sprite_blend, group)))
					{
						const bool second_precolored = mix_entry_precolored(second);
						color = mix_entry_color(second, below);
						red = shift_down(red * (7 - blend_factor) + ((color & 0x1f) + (second_precolored ? 0 : frame->offsets[second->offsets][0])) * (blend_factor + 1), 3);
						green = shift_down(green * (7 - blend_factor) + (((color >> 5) & 0x1f) + (second_precolored ? 0 : frame->offsets[second->offsets][1])) * (blend_factor + 1), 3);
						blue = shift_down(blue * (7 - blend_factor) + (((color >> 10) & 0x1f) + (second_precolored ? 0 : frame->offsets[second->offsets][2])) * (blend_factor + 1), 3);
					}
				}
				if (shadow)
				{
					red = shift_down(red, 1);
					green = shift_down(green, 1);
					blue = shift_down(blue, 1);
				}
				red = red > 31 ? 31 : (red > 0 ? red : 0);
				green = green > 31 ? 31 : (green > 0 ? green : 0);
				blue = blue > 31 ? 31 : (blue > 0 ? blue : 0);
#ifdef __PSP__
				video.frame[y][x] = rgb555_channels_to_bgr565(red, green, blue);
#else
				video.frame[y][x] = (uint32_t)red << 19 | (uint32_t)green << 11 | (uint32_t)blue << 3;
#endif
			}
		}
	}
}

/* The frame from the layers: registers 0x00-0x1E give each sprite group its priority and palette, 0x20-0x2C
   each layer, 0x30-0x3A what each blends with, 0x40-0x4A two color offsets, 0x4C the sprite grouping and
   shadows, 0x4E blending */
static void mix(int drawn)
{
	const uint16_t blend_control = mixer_register(0x4e);
	const bool blending = bit(blend_control, 11);
	const uint16_t sprite_control = mixer_register(0x4c);
	const sprite_grouping grouping = groupings[sprite_control & 0x0f];
	static mix_frame frame;
	int (*offsets)[3] = frame.offsets;
	mix_layer (*orders)[8] = frame.orders;
	mix_layer sorted[8];
	int count = 0;

	frame.blend_factor = (blend_control >> 8) & 7;
	frame.grouping = grouping;
	frame.shadow_mask = bit(sprite_control, 2) ? 0x8000 : 0;
	frame.sprite_bits = ((1 << grouping.shift) - 1) & 0x3fff;
	frame.shadow_pen = 0x7ffe & frame.sprite_bits;
	frame.sprite_flips = s32_board.sprite_control_latched[2];
	for (int channel = 0; channel < 3; channel++)
	{
		offsets[0][channel] = sign_extend(mixer_register(0x40 + 2 * (uint32_t)channel), 6);
		offsets[1][channel] = sign_extend(mixer_register(0x46 + 2 * (uint32_t)channel), 6);
		offsets[2][channel] = 0;
	}
	for (int set = 0; set < 3; set++)
		frame.plain[set] = offsets[set][0] == 0 && offsets[set][1] == 0 && offsets[set][2] == 0;

	/* the layers that are on and have a priority, then the backdrop, from the top down */
	for (int index = LAYER_TEXT; index <= LAYER_BITMAP; index++)
	{
		const uint16_t control = mixer_register(0x20 + 2 * (uint32_t)index);
		const uint16_t blend = mixer_register(0x30 + 2 * (uint32_t)index);

		if (!bit((uint32_t)drawn, index) || (control & 0x0f) == 0)
			continue;
		sorted[count].index = (uint8_t)index;
		sorted[count].priority = (uint8_t)((control & 0x0f) << 3 | (6 - index));
		sorted[count].palette_base = (uint16_t)((control & 0x00f0) << 6);
		sorted[count].shift = (control >> 8) & 3;
		sorted[count].blend = blending ? (uint8_t)((blend >> 6) & 0xff) : 0;
		sorted[count].sprite_blend = sprite_blend(blend & 0x3f);
		sorted[count].offsets = color_offsets(bit(mixer_register(0x3e), index), bit(blend, 14));
		count++;
	}
	sorted[count].index = LAYER_BACKDROP;
	sorted[count].priority = 1 << 3;
	sorted[count].palette_base = (uint16_t)((mixer_register(0x2c) & 0x00f0) << 6);
	sorted[count].shift = (mixer_register(0x2c) >> 8) & 3;
	sorted[count].blend = 0;
	sorted[count].sprite_blend = 0;
	sorted[count].offsets = color_offsets(bit(mixer_register(0x3e), 8), bit(mixer_register(0x3e), 14));
	count++;
	for (int index = 0; index < count; index++)
		for (int other = index + 1; other < count; other++)
			if (sorted[other].priority > sorted[index].priority)
			{
				const mix_layer swap = sorted[other];

				sorted[other] = sorted[index];
				sorted[index] = swap;
			}

	frame.no_sprite_count = count;
	memcpy(frame.no_sprite_order, sorted, (size_t)count * sizeof(sorted[0]));

	/* each sprite group goes in above the first layer of a lower priority */
	for (int group = 0; group <= grouping.mask; group++)
	{
		const uint16_t control = mixer_register(2 * (uint32_t)(grouping.base | group));
		const int priority = (control & 0x0f) << 3 | 7;
		int place = count;
		int copied = 0;
		mix_layer *sprites;

		for (int index = 0; index < count; index++)
		{
			if (priority > sorted[index].priority && place == count)
				place = copied++;
			orders[group][copied++] = sorted[index];
		}
		sprites = &orders[group][place];
		sprites->index = LAYER_SPRITES;
		sprites->priority = (uint8_t)priority;
		sprites->palette_base = (uint16_t)((((sprite_control & 3) != 3) ? control : sprite_control) & 0x00f0) << 6;
		sprites->shift = (control >> 8) & 3;
		sprites->blend = 0;
		sprites->sprite_blend = 0;
		sprites->offsets = color_offsets(bit(mixer_register(0x3e), 6), bit(sprite_control, 15));
	}
#ifdef __PSP__
	if (gu_compositor != NULL)
	{
		s32_video_gu_surface surfaces[8 + 16];
		const int groups = grouping.mask + 1;
		int surface_count = 0;
		s32_video_gu_frame gu_frame;

		/* Base video layers are common to every sprite group. The board priority values
		   define one global ordering, so the GE can composite the disjoint sprite groups
		   at their actual insertion priorities. */
		for (int i = frame.no_sprite_count - 1; i >= 0; i--)
		{
			const mix_layer *entry = &frame.no_sprite_order[i];
			s32_video_gu_surface *out = &surfaces[surface_count++];
			memset(out, 0, sizeof(*out));
			out->tile_layer = gu_tile_surface_layers[entry->index];
			out->pixels = out->tile_layer ? NULL : video.layers[entry->index].pixels;
			out->stride = video.layers[entry->index].stride;
			out->palette_base = entry->palette_base;
			out->shift = entry->shift;
			out->index = entry->index;
			out->palette_epoch = gu_layer_palette_epoch[entry->index];
			out->content_epoch = out->tile_layer ? gu_tile_surface_hash[entry->index] :
				layer_raster_content_epoch[entry->index];
			out->dirty_rows = entry->index == LAYER_TEXT && psp_text_partial_drawn ?
				layer_raster_upload_rows : NULL;
			out->priority = entry->priority;
			out->blend = entry->blend;
			out->sprite_blend = entry->sprite_blend;
			out->offsets[0] = (uint8_t)frame.offsets[entry->offsets][0];
			out->offsets[1] = (uint8_t)frame.offsets[entry->offsets][1];
			out->offsets[2] = (uint8_t)frame.offsets[entry->offsets][2];
		}
		for (int group = 0; group < groups; group++)
		{
			for (int i = 0; i < frame.no_sprite_count + 1 && i < 8; i++)
			{
				const mix_layer *entry = &frame.orders[group][i];
				if (entry->index == LAYER_SPRITES)
				{
					s32_video_gu_surface *out = &surfaces[surface_count++];
					memset(out, 0, sizeof(*out));
					out->palette_base = entry->palette_base;
					out->shift = entry->shift;
					out->index = (uint8_t)group;
					out->priority = entry->priority;
					out->is_sprite = true;
					out->palette_epoch = gu_sprite_palette_epoch[group];
					out->offsets[0] = (uint8_t)frame.offsets[entry->offsets][0];
					out->offsets[1] = (uint8_t)frame.offsets[entry->offsets][1];
					out->offsets[2] = (uint8_t)frame.offsets[entry->offsets][2];
					break;
				}
				if (entry->index == LAYER_BACKDROP)
					break;
			}
		}
		/* Stable insertion sort into actual draw order: lowest priority first. */
		for (int i = 1; i < surface_count; i++)
		{
			const s32_video_gu_surface key = surfaces[i];
			int j = i;
			while (j > 0 && surfaces[j - 1].priority > key.priority)
			{
				surfaces[j] = surfaces[j - 1];
				j--;
			}
			surfaces[j] = key;
		}
		gu_frame.width = video.visible.right + 1;
		gu_frame.stride = WIDTH;
		gu_frame.left = video.visible.left;
		gu_frame.right = video.visible.right;
		gu_frame.top = video.visible.top;
		gu_frame.bottom = video.visible.bottom;
		gu_frame.palette = s32_board.palette;
		gu_frame.palette_epoch = gu_palette_epoch;
		gu_frame.sprites = &video.sprites[video.shown_sprites][0][0];
		gu_frame.sprite_rows = video.sprite_rows[video.shown_sprites];
		gu_frame.sprite_left = video.sprite_left[video.shown_sprites];
		gu_frame.sprite_right = video.sprite_right[video.shown_sprites];
		gu_frame.sprite_group_shift = grouping.shift;
		gu_frame.sprite_group_mask = grouping.mask;
		gu_frame.sprite_flips = frame.sprite_flips;
		gu_frame.sprite_bits = (uint16_t)frame.sprite_bits;
		gu_frame.shadow_mask = (uint16_t)frame.shadow_mask;
		gu_frame.shadow_pen = (uint16_t)frame.shadow_pen;
		gu_frame.blend_factor = (uint8_t)frame.blend_factor;
		gu_frame.surfaces = surfaces;
		gu_frame.surface_count = surface_count;
		gu_frame.layers_precolored = video.layers_precolored;
		gu_frame.native_sprites = native_valid[video.shown_sprites] ? &native_lists[video.shown_sprites] : NULL;
		if (gu_compositor(&gu_frame, gu_compositor_userdata))
			return;
	}
	if (gu_ge_mask != 0)
	{
		/* no fallback: the layers the GE was to draw exist nowhere else */
		fprintf(stderr, "FATAL: the GE compositor did not take a frame with GE tile layers (mask %02x)\n", (unsigned)gu_ge_mask);
		fflush(stderr);
		abort();
	}
#endif
	s32_workers_rows(mix_rows, &frame, video.visible.top, video.visible.bottom);
}

/* ---- the frame ---- */

void s32_video_draw_frame(void)
{
	const bool board_wide = bit(video_register(0x00), 15);
	const int width = board_wide || video.wide ? 416 : 320;

	if (!plan_this)
		return;
#ifdef __PSP__
	video.frame_rgb_valid = false;
#endif
	video.side = video.wide && !board_wide ? S32_VIDEO_WIDE_SIDE : 0;
	video.visible.left = 0;
	video.visible.right = width - 1;
	video.visible.top = 0;
	video.visible.bottom = HEIGHT - 1;
#ifdef __PSP__
	psp_video_commit_register_changes();
#endif

	/* the I/O chip's CNT1 output turns the display on */
	if (!bit(s32_board.io_cnt, 1))
	{
#ifdef __PSP__
		release_psp_layer_storage();
		layer_raster_cache_valid = false;
#endif
		for (int y = 0; y < HEIGHT; y++)
			memset(video.frame[y], 0, (size_t)width * sizeof(video.frame[y][0]));
		return;
	}
	{
		int drawn;
		int layer_mask = layers_to_draw();
#ifdef __PSP__
		bool direct_targets = false;
		bool layers_unchanged = false;
		bool cached_targets_invalid = false;
		bool cached_vram_changed = false;
		bool common_key_matches = false;
		int ge_mask = 0;
		int raster_mask;

		/* NBG layers the GE draws from the atlas are not rasterized: they leave the raster cache's masks */
		gu_ge_mask = 0;
		memset(gu_tile_surface_layers, 0, sizeof(gu_tile_surface_layers));
		gu_pool_tiles_used = 0;
		gu_pool_runs_used = 0;
		if (gu_compositor != NULL)
			for (int number = 0; number < 4; number++)
				if (layer_mask & (1 << (LAYER_NBG0 + number)))
				{
					uint32_t hash = 0;
					const s32_video_gu_tile_layer *plan = gu_plan_tile_layer(number, &hash);

					if (plan)
					{
						gu_tile_surface_layers[LAYER_NBG0 + number] = plan;
						gu_tile_surface_hash[LAYER_NBG0 + number] = hash;
						ge_mask |= 1 << (LAYER_NBG0 + number);
					}
					else
						gu_tile_cpu_frames[number]++;
				}
		gu_ge_mask = ge_mask;
		layer_mask &= ~ge_mask;
		raster_mask = layer_mask;
		psp_text_partial_update = false;
		psp_text_partial_drawn = false;
		memset(layer_raster_upload_rows, 0, sizeof(layer_raster_upload_rows));
		uint16_t *targets[LAYERS] = { 0 };
		int target_strides[LAYERS] = { 0 };
		const bool targets_supported = gu_layer_frame_supported();
		const bool cacheable = targets_supported && s32_video_tile_observer == NULL;
		const int drawn_mask = layer_mask & ((1 << LAYER_BACKDROP) - 1);
		/* The external tile bank is not stored in the tilemap-register window.
		   Invalidate only NBG0-NBG3 when its latch changes; text, bitmap and backdrop
		   pixels are independent of this source bank. */
		if (layer_raster_observed_tilebank != s32_board.tilebank_external)
		{
			for (int i = LAYER_NBG0; i <= LAYER_NBG3; i++)
				if (++layer_raster_vram_epoch[i] == 0) layer_raster_vram_epoch[i] = 1;
			layer_raster_observed_tilebank = s32_board.tilebank_external;
		}

		/* Start from the software buffers. Cached/direct targets replace individual
		   active layers below; a failed lock therefore has an unambiguous fallback. */
		for (int i = 0; i < LAYERS; i++)
		{
			video.layers[i].pixels = video.layer_storage[i];
			video.layers[i].stride = WIDTH;
		}
		video.layers_precolored = false;

		if (!cacheable)
			layer_raster_cache_valid = false;
		else if (layer_raster_cache_valid)
		{
			common_key_matches = layer_raster_cached_width == width && layer_raster_cached_side == video.side &&
				layer_raster_cached_wide == video.wide;
			if (common_key_matches)
			{
				raster_mask = 0;
				for (int i = 0; i < LAYERS; i++)
					if (layer_mask & (1 << i))
					{
						if (layer_raster_cached_epoch[i] != layer_raster_vram_epoch[i] ||
							layer_raster_cached_targets[i] == NULL ||
							layer_raster_cached_strides[i] < WIDTH)
						{
							if (layer_raster_cached_epoch[i] != layer_raster_vram_epoch[i])
								cached_vram_changed = true;
							raster_mask |= 1 << i;
							if (layer_raster_cached_targets[i] == NULL || layer_raster_cached_strides[i] < WIDTH)
								cached_targets_invalid = true;
						}
						else
						{
							video.layers[i].pixels = layer_raster_cached_targets[i];
							video.layers[i].stride = layer_raster_cached_strides[i];
						}
					}
				if (raster_mask == 0)
				{
					video.layers_precolored = false;
					layers_unchanged = true;
					drawn = drawn_mask;
					layer_raster_cache_hits++;
					for (int i = 0; i < LAYERS; i++)
						if (layer_mask & (1 << i)) layer_raster_cache_layers_reused++;
				}
			}
		}

		if (!layers_unchanged)
		{
			layer_raster_cache_misses++;
			/* A partial update preserves texture pointers and row metadata for clean
			   layers. Global state changes still dirty the whole active layer set. */
			if (!cacheable)
				raster_mask = layer_mask;
			else if (!layer_raster_cache_valid || !common_key_matches)
				raster_mask = layer_mask;

			if (!targets_supported)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_UNSUPPORTED]++;
			else if (own_cell_marks != NULL)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_TRANSIENT_CELLS]++;
			else if (s32_video_tile_observer != NULL)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_TILE_OBSERVER]++;
			else if (cached_targets_invalid)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_TARGETS]++;
			else if (!layer_raster_cache_valid)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_FIRST]++;
			else if (!common_key_matches && (layer_raster_cached_width != width ||
				layer_raster_cached_side != video.side || layer_raster_cached_wide != video.wide))
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_GEOMETRY]++;
			else if (cached_vram_changed)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_VRAM]++;
			else
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_FIRST]++;

			/* Lock only the layers that actually need rasterization. Cached clean
			   layers continue pointing at their persistent native GE source buffers. */
			if (targets_supported && raster_mask != 0 &&
				gu_layer_targets_lock(targets, target_strides, (uint32_t)raster_mask,
					gu_layer_targets_userdata))
			{
				bool valid = true;
				for (int i = 0; i < LAYERS; i++)
					if (raster_mask & (1 << i))
						valid &= targets[i] != NULL && target_strides[i] >= WIDTH;
				if (valid)
				{
					for (int i = 0; i < LAYERS; i++)
						if (raster_mask & (1 << i))
						{
							video.layers[i].pixels = targets[i];
							video.layers[i].stride = target_strides[i];
						}
					video.layers_precolored = false;
					direct_targets = true;
				}
				else
				{
					layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_TARGET_LOCK]++;
					gu_layer_targets_unlock(gu_layer_targets_userdata);
				}
			}
			else if (targets_supported && raster_mask != 0)
				layer_raster_cache_miss_reasons[S32_VIDEO_LAYER_CACHE_MISS_TARGET_LOCK]++;

			s32_video_profile_mark(S32_VIDEO_PROFILE_LAYERS, true);
			if (direct_targets)
			{
				psp_text_partial_update = cacheable && common_key_matches &&
					(raster_mask & (1 << LAYER_TEXT)) != 0 &&
					layer_raster_cached_targets[LAYER_TEXT] != NULL &&
					layer_raster_cached_strides[LAYER_TEXT] >= WIDTH;
				(void)draw_layers(raster_mask);
				psp_text_partial_update = false;
				drawn = drawn_mask;
				layer_raster_cache_layers_redrawn += (uint64_t)__builtin_popcount((unsigned)raster_mask);
				if (raster_mask != layer_mask)
				{
					layer_raster_cache_partial_frames++;
					for (int i = 0; i < LAYERS; i++)
						if ((layer_mask & (1 << i)) && !(raster_mask & (1 << i)))
							layer_raster_cache_layers_reused++;
				}
				else
					layer_raster_cache_layers_reused += 0;
			}
			else
			{
				/* A failed direct lock cannot mix precoloured cached targets with raw
				   software rows: the active reference layers get storage of their own. */
				if (!ensure_psp_layer_storage(layer_mask))
				{
					fprintf(stderr, "FATAL: no memory for the layer storage of the frame (layer mask %02x)\n", (unsigned)layer_mask);
					fflush(stderr);
					abort();
				}
				for (int i = 0; i < LAYERS; i++)
				{
					video.layers[i].pixels = video.layer_storage[i];
					video.layers[i].stride = WIDTH;
				}
				video.layers_precolored = false;
				drawn = draw_layers(layer_mask);
				layer_raster_cache_layers_redrawn += (uint64_t)__builtin_popcount((unsigned)layer_mask);
			}
			s32_video_profile_mark(S32_VIDEO_PROFILE_LAYERS, false);
			if (direct_targets)
				gu_layer_targets_unlock(gu_layer_targets_userdata);

			if (cacheable && direct_targets)
			{
				layer_raster_cached_width = width;
				layer_raster_cached_side = video.side;
				layer_raster_cached_wide = video.wide;
				for (int i = 0; i < LAYERS; i++)
				{
					if (raster_mask & (1 << i))
					{
						layer_raster_cached_targets[i] = targets[i];
						layer_raster_cached_strides[i] = target_strides[i];
					}
					if (layer_mask & (1 << i))
					{
						layer_raster_cached_epoch[i] = layer_raster_vram_epoch[i];
						layer_raster_cached_palette_epoch[i] = gu_layer_palette_epoch[i];
					}
				}
				layer_raster_cache_valid = true;
			}
			else
				layer_raster_cache_valid = false;
		}
		else
			drawn = drawn_mask;
		drawn |= ge_mask;
		/* PSP native layer buffers persist until renderer shutdown. On a cache hit we reuse
		   their unlocked pixels directly, avoiding both tile rasterization and buffer writes. */
#else
		drawn = draw_layers(layer_mask);
#endif
		s32_video_profile_mark(S32_VIDEO_PROFILE_MIX, true);
		mix(drawn);
		s32_video_profile_mark(S32_VIDEO_PROFILE_MIX, false);
#ifdef __PSP__
		gu_ge_mask = 0;
		memset(gu_tile_surface_layers, 0, sizeof(gu_tile_surface_layers));
		if (direct_targets || layers_unchanged)
			release_psp_layer_storage();
		video.layers_precolored = false;
		for (int i = 0; i < LAYERS; i++) { video.layers[i].pixels = video.layer_storage[i]; video.layers[i].stride = WIDTH; video.layers[i].output_lut = NULL; }
#endif
	}
}

#define BLANK_TILES_MOST 0x8000    /* 4 banks of 8192 tiles */

static uint8_t blank_tiles[BLANK_TILES_MOST];    /* by tile: 0 not looked at yet, 1 blank, 2 drawn */

bool s32_video_cell_blank(uint16_t cell)
{
	const uint32_t bank = (s32_board.tilebank_external & 1) << 1 | ((video_register(0x00) >> 10) & 1);
	const uint32_t tile = (bank << 13 | (cell & 0x1fff)) % video.tile_count % BLANK_TILES_MOST;

	if (blank_tiles[tile] == 0)
	{
#ifdef S32_NO_TILE_ARRAY
		blank_tiles[tile] = s32_tile_blank(tile) ? 1 : 2;
#else
		const uint8_t *bytes = &video.tiles[(size_t)tile * 128];
		int index = 0;

		while (index < 128 && bytes[index] == 0)
			index++;
		blank_tiles[tile] = index == 128 ? 1 : 2;
#endif
	}
	return blank_tiles[tile] == 1;
}

void s32_video_set_cells(const uint16_t *words, const uint8_t *marks)
{
	/* The page cache stores stable video RAM. Console marks are transient overrides
	   read by tile_page_pixel() and must not invalidate every cached page each frame. */
	own_cell_words = words;
	own_cell_marks = words ? marks : NULL;
#ifdef __PSP__
	{
		/* The raster cache stays valid while the console's cells do: a fingerprint of the marked cells and their
		   words, and a change of it advances every layer's epoch like a video RAM write would. */
		static uint32_t previous_fingerprint;
		uint32_t fingerprint = 0;

		if (words && marks)
			for (uint32_t i = 0; i < S32_VIDEO_CELLS; i += 4u)
			{
				uint32_t quad;

				memcpy(&quad, marks + i, sizeof(quad));
				if (!quad)
					continue;
				for (uint32_t k = i; k < i + 4u; k++)
					if (marks[k])
						fingerprint = (fingerprint ^ (k << 16 | words[k])) * 16777619u + 1u;
			}
		if (fingerprint != previous_fingerprint)
		{
			previous_fingerprint = fingerprint;
			for (int layer = 0; layer < LAYERS; layer++)
				if (++layer_raster_vram_epoch[layer] == 0)
					layer_raster_vram_epoch[layer] = 1;
		}
	}
#endif
}

#ifdef __PSP__
/* The bitmap's row pitch is exactly one quarter or one half of a 512-word
   tilemap page, depending on 4/8-bit mode. Only pages touched by the current
   visible source-row window can dirty its cached raster. Cache this small page
   mask by the two relevant registers and vertical display bounds. */
static bool bitmap_vram_page_used(unsigned page)
{
	static bool valid;
	static bool cached_bits8;
	static unsigned cached_y_scroll;
	static int cached_top, cached_bottom;
	static uint64_t page_mask[2];
	const bool bits8 = bit(video_register(0x00), 11);
	const unsigned y_mask = bits8 ? 0xffu : 0x1ffu;
	const unsigned y_scroll = video_register(0x8a) & y_mask;
	const int top = video.visible.top;
	const int bottom = video.visible.bottom;

	if (!valid || cached_bits8 != bits8 || cached_y_scroll != y_scroll ||
		cached_top != top || cached_bottom != bottom)
	{
		page_mask[0] = page_mask[1] = 0;
		for (int y = top; y <= bottom; y++)
		{
			const unsigned source_y = ((unsigned)y + y_scroll) & y_mask;
			const unsigned source_page = source_y >> (bits8 ? 1 : 2);
			page_mask[source_page >> 6] |= UINT64_C(1) << (source_page & 63u);
		}
		cached_bits8 = bits8;
		cached_y_scroll = y_scroll;
		cached_top = top;
		cached_bottom = bottom;
		valid = true;
	}
	return page < 128u && (page_mask[page >> 6] & (UINT64_C(1) << (page & 63u))) != 0;
}

void s32_video_vram_changed(uint32_t word_index, uint16_t old_value, uint16_t new_value)
{
	const int page = (int)((word_index & 0xffffu) >> 9);
	const bool register_page = page == 127 && (word_index & 0xffffu) >= 0xff80u;
	bool dirty[LAYERS] = { false };
	unsigned text_map_row = 0;
	psp_vram_record_write(word_index, new_value);
	/* Video RAM has 128 1-KiB pages (512 words each). Only the final 128 words
	   of page 127 are the tilemap-chip registers at 0x31FF00-0x31FFFF. The rest
	   of page 127 is ordinary video RAM, including the last text-map rows. */
	if (register_page)
	{
		/* Do not invalidate on the bus write itself. The renderer consumes the
		   final register image at the next display latch; intermediate values in
		   this frame are not visible and are coalesced there. */
		psp_video_register_writes_seen++;
	}
	else
	{
		int pages[4];
		for (int number = 0; number < 4; number++)
		{
			pages_of(number, pages);
			for (int p = 0; p < 4; p++)
				if (pages[p] == page)
				{
					dirty[LAYER_NBG0 + number] = true;
				}
		}
		{
			const uint16_t text = video_register(0x5c);
			/* The text map base is field * 0x800 words (four pages). */
			const unsigned map_base_word = (unsigned)((text >> 4) & 0x1fu) << 11;
			const unsigned address_word = word_index & 0xffffu;
			if (address_word >= map_base_word && address_word < map_base_word + 2048u)
			{
				text_map_row = (address_word - map_base_word) >> 6;
				if (!psp_text_usage_valid || psp_text_usage_register != text)
					psp_video_rebuild_text_character_usage(); /* current VRAM already includes this write */
				else if ((old_value & 0x01ffu) != (new_value & 0x01ffu))
				{
					const unsigned old_character = old_value & 0x01ffu;
					const unsigned new_character = new_value & 0x01ffu;
					if (psp_text_character_row_users[old_character][text_map_row])
						psp_text_character_row_users[old_character][text_map_row]--;
					if (psp_text_character_row_users[new_character][text_map_row] != UINT8_MAX)
						psp_text_character_row_users[new_character][text_map_row]++;
				}
				if (psp_video_mark_text_map_row(text_map_row)) dirty[LAYER_TEXT] = true;
			}
			if (psp_video_mark_text_character_row(word_index))
				dirty[LAYER_TEXT] = true;
		}
		dirty[LAYER_BITMAP] = bitmap_vram_page_used((unsigned)page);
		/* NBG2/NBG3 can read row-scroll, row-select or line-window tables from
		   two adjacent 1-KiB pages selected by register 0x04. Those are VRAM
		   dependencies too, even when the page is not one of their four maps. */
		{
			const uint16_t line_control = video_register(0x04);
			const unsigned table_page = ((unsigned)(line_control >> 10) * 2u) & 0x7fu;
			if ((unsigned)page == table_page || (unsigned)page == ((table_page + 1u) & 0x7fu))
			{
				if ((line_control & 0x0015u) != 0) dirty[LAYER_NBG2] = true;
				if ((line_control & 0x002au) != 0) dirty[LAYER_NBG3] = true;
			}
		}
	}
	for (int layer = 0; layer < LAYERS; layer++)
		if (dirty[layer])
		{
			psp_vram_layer_invalidations[layer]++;
			psp_vram_layer_memory_invalidations[layer]++;
			if (++layer_raster_vram_epoch[layer] == 0)
				layer_raster_vram_epoch[layer] = 1;
		}
	/* A page may remain in the LRU after its tilemap stops selecting it. Keep
	   that inactive copy coherent too, or it will reappear stale when remapped.
	   The per-page refcount makes writes to uncached pages a lock-free return. */
	if (!register_page)
		invalidate_tile_page_cells((unsigned)page, word_index & 0x1ffu, false);
}

void s32_video_vram_diagnostics_read_reset(uint16_t words[S32_VIDEO_VRAM_DIAG_TOP],
	uint16_t values[S32_VIDEO_VRAM_DIAG_TOP], uint32_t writes[S32_VIDEO_VRAM_DIAG_TOP],
	uint64_t invalidations[8], uint64_t register_invalidations[8],
	uint64_t memory_invalidations[8], uint64_t *register_writes, uint64_t *register_changes)
{
	bool copied[PSP_VRAM_HOT_WORD_COUNT] = { false };
	for (int out = 0; out < S32_VIDEO_VRAM_DIAG_TOP; out++)
	{
		int best = -1;
		for (int i = 0; i < PSP_VRAM_HOT_WORD_COUNT; i++)
			if (!copied[i] && psp_vram_hot_words[i].valid &&
				(best < 0 || psp_vram_hot_words[i].writes > psp_vram_hot_words[best].writes))
				best = i;
		if (best < 0)
		{
			if (words) words[out] = UINT16_MAX;
			if (values) values[out] = 0;
			if (writes) writes[out] = 0;
			continue;
		}
		copied[best] = true;
		if (words) words[out] = psp_vram_hot_words[best].word;
		if (values) values[out] = psp_vram_hot_words[best].value;
		if (writes) writes[out] = psp_vram_hot_words[best].writes;
	}
	if (invalidations)
		memcpy(invalidations, psp_vram_layer_invalidations, sizeof(psp_vram_layer_invalidations));
	if (register_invalidations)
		memcpy(register_invalidations, psp_vram_layer_register_invalidations,
			sizeof(psp_vram_layer_register_invalidations));
	if (memory_invalidations)
		memcpy(memory_invalidations, psp_vram_layer_memory_invalidations,
			sizeof(psp_vram_layer_memory_invalidations));
	memset(psp_vram_hot_words, 0, sizeof(psp_vram_hot_words));
	memset(psp_vram_layer_invalidations, 0, sizeof(psp_vram_layer_invalidations));
	memset(psp_vram_layer_register_invalidations, 0, sizeof(psp_vram_layer_register_invalidations));
	memset(psp_vram_layer_memory_invalidations, 0, sizeof(psp_vram_layer_memory_invalidations));
	if (register_writes) *register_writes = psp_video_register_writes_seen;
	if (register_changes) *register_changes = psp_video_register_words_committed;
	psp_video_register_writes_seen = 0;
	psp_video_register_words_committed = 0;
}

void s32_video_tile_page_cache_read_reset(uint64_t *hits, uint64_t *misses, uint64_t *builds)
{
	if (hits) *hits = tile_page_hits;
	if (misses) *misses = tile_page_misses;
	if (builds) *builds = tile_page_cell_decodes; /* the profiler labels this counter "cell decodes" */
	tile_page_hits = tile_page_misses = tile_page_cell_decodes = 0;
}

bool s32_video_tile_page_cache_available(void)
{
	return tile_pages != NULL;
}

int s32_video_tile_page_cache_capacity(void)
{
	return tile_page_cache_slots;
}

void s32_video_layer_raster_cache_read_reset(uint64_t *hits, uint64_t *misses,
	uint64_t *partial_frames, uint64_t *reused_layers, uint64_t *redrawn_layers,
	uint64_t reasons[S32_VIDEO_LAYER_CACHE_MISS_COUNT])
{
	if (hits) *hits = layer_raster_cache_hits;
	if (misses) *misses = layer_raster_cache_misses;
	if (partial_frames) *partial_frames = layer_raster_cache_partial_frames;
	if (reused_layers) *reused_layers = layer_raster_cache_layers_reused;
	if (redrawn_layers) *redrawn_layers = layer_raster_cache_layers_redrawn;
	if (reasons) memcpy(reasons, layer_raster_cache_miss_reasons, sizeof(layer_raster_cache_miss_reasons));
	layer_raster_cache_hits = layer_raster_cache_misses = 0;
	layer_raster_cache_partial_frames = 0;
	layer_raster_cache_layers_reused = layer_raster_cache_layers_redrawn = 0;
	memset(layer_raster_cache_miss_reasons, 0, sizeof(layer_raster_cache_miss_reasons));
}
#endif

void s32_video_init(const uint8_t *tiles, size_t tiles_size, const uint8_t *sprites, size_t sprites_size)
{
#ifdef __PSP__
	free(video.frame_rgb);
	video.frame_rgb = NULL;
	release_psp_layer_storage();
#endif
	memset(&video, 0, sizeof(video));
#ifdef __PSP__
	for (int i = 0; i < LAYERS; i++) { video.layers[i].pixels = video.layer_storage[i]; video.layers[i].stride = WIDTH; video.layers[i].output_lut = NULL; }
#endif
	memset(video.sprite_rows, 1, sizeof(video.sprite_rows));
#ifdef __PSP__
	native_valid[0] = native_valid[1] = false;
	sprite_cpu_dirty[0] = sprite_cpu_dirty[1] = true;
	native_collect = false;
#endif
#ifdef __PSP__
	memset(video.sprite_left, 0xff, sizeof(video.sprite_left));
	memset(video.sprite_right, 0, sizeof(video.sprite_right));
#endif
	own_cell_words = NULL;
	own_cell_marks = NULL;
#ifdef __PSP__
	free(tile_pages);
	tile_pages = NULL;
	tile_page_cache_attempted = false;
	tile_page_cache_slots = 0;
	memset((void *)tile_page_cached_refs, 0, sizeof(tile_page_cached_refs));
	tile_page_age = 0;
	tile_page_lock_word = 0;
	tile_page_hits = tile_page_misses = tile_page_cell_decodes = 0;
	for (int i = 0; i < LAYERS; i++)
	{
		layer_raster_vram_epoch[i] = 1;
		layer_raster_cached_epoch[i] = 0;
		layer_raster_content_epoch[i] = 1;
	}
	layer_raster_observed_tilebank = s32_board.tilebank_external;
	memset(layer_raster_dirty_rows, 0, sizeof(layer_raster_dirty_rows));
	memset(layer_raster_upload_rows, 0, sizeof(layer_raster_upload_rows));
	psp_text_partial_update = psp_text_partial_drawn = false;
	psp_text_usage_valid = false;
	psp_text_usage_register = 0;
	memset(psp_text_character_row_users, 0, sizeof(psp_text_character_row_users));
	memset(psp_vram_hot_words, 0, sizeof(psp_vram_hot_words));
	memset(psp_vram_layer_invalidations, 0, sizeof(psp_vram_layer_invalidations));
	memset(psp_vram_layer_register_invalidations, 0, sizeof(psp_vram_layer_register_invalidations));
	memset(psp_vram_layer_memory_invalidations, 0, sizeof(psp_vram_layer_memory_invalidations));
	memset(psp_video_register_snapshot, 0, sizeof(psp_video_register_snapshot));
	psp_video_register_snapshot_valid = false;
	psp_video_register_writes_seen = 0;
	psp_video_register_words_committed = 0;
	memset(layer_raster_cached_palette_epoch, 0, sizeof(layer_raster_cached_palette_epoch));
	for (int i = 0; i < LAYERS; i++) gu_layer_palette_epoch[i] = 1;
	for (int i = 0; i < 16; i++) gu_sprite_palette_epoch[i] = 1;
	memset(layer_raster_cached_targets, 0, sizeof(layer_raster_cached_targets));
	memset(layer_raster_cached_strides, 0, sizeof(layer_raster_cached_strides));
	layer_raster_cache_valid = false;
	layer_raster_cache_hits = layer_raster_cache_misses = 0;
	layer_raster_cache_partial_frames = 0;
	layer_raster_cache_layers_reused = layer_raster_cache_layers_redrawn = 0;
	memset(layer_raster_cache_miss_reasons, 0, sizeof(layer_raster_cache_miss_reasons));
#endif
	memset(blank_tiles, 0, sizeof(blank_tiles));
#ifdef __PSP__
	memset(palette_output_psp, 0, sizeof(palette_output_psp));
	for (int i = 0; i < LAYERS; i++)
		free(gu_layer_luts[i].colors);
	memset(gu_layer_luts, 0, sizeof(gu_layer_luts));
#endif
	video.tiles = tiles;
	video.tile_count = (uint32_t)(tiles_size / 128);
	video.sprite_rom = sprites;
	video.sprite_rom_words = (uint32_t)(sprites_size / 4);
	video.sprite_banks = video.sprite_rom_words >> 20;
	video.visible.right = 319;
	video.visible.bottom = HEIGHT - 1;
	s32_board.sprites_due = s32_video_sprites;
	s32_board.frame_shown = s32_video_draw_frame;
}

#ifdef __PSP__
void s32_video_palette_reset(void)
{
	memset(palette_output_psp, 0, sizeof(palette_output_psp));
	if (++gu_palette_epoch == 0) gu_palette_epoch = 1;
	for (int i = 0; i < LAYERS; i++)
		if (++gu_layer_palette_epoch[i] == 0) gu_layer_palette_epoch[i] = 1;
	for (int i = 0; i < 16; i++)
		if (++gu_sprite_palette_epoch[i] == 0) gu_sprite_palette_epoch[i] = 1;
}

void s32_video_palette_store(uint32_t index, uint16_t value)
{
	const uint16_t rgb555 = value & 0x7fff;
	const int red = rgb555 & 0x1f;
	const int green = (rgb555 >> 5) & 0x1f;
	const int blue = (rgb555 >> 10) & 0x1f;
	palette_output_psp[index & 0x3fff] = rgb555_channels_to_bgr565(red, green, blue);
	if (++gu_palette_epoch == 0) gu_palette_epoch = 1;
	const uint32_t palette_index = index & 0x3fffu;
	for (int layer = 0; layer < LAYERS; layer++)
		if (layer != LAYER_SPRITES && gu_layer_uses_palette_index(layer, palette_index))
			if (++gu_layer_palette_epoch[layer] == 0) gu_layer_palette_epoch[layer] = 1;

	/* Sprite groups can select different palette banks and pixel domains. Keep
	   their lookup generations independent as well, rather than flushing all 16
	   16K-entry tables for a write that only one group can address. */
	const uint16_t sprite_control = mixer_register(0x4c);
	for (unsigned group = 0; group < 16; group++)
		if (gu_sprite_group_uses_palette_index(group, sprite_control, palette_index))
			if (++gu_sprite_palette_epoch[group] == 0) gu_sprite_palette_epoch[group] = 1;
}

void s32_video_disabled_layers_read_reset(uint64_t counts[6])
{
#ifdef __PSP__
	if (counts) memcpy(counts, skipped_disabled_layers, sizeof(skipped_disabled_layers));
	memset(skipped_disabled_layers, 0, sizeof(skipped_disabled_layers));
#else
	if (counts) memset(counts, 0, 6 * sizeof(*counts));
#endif
}

void s32_video_mix_fast_rows_read_reset(uint64_t *fast_rows, uint64_t *total_rows)
{
	if (fast_rows) *fast_rows = mix_solid_rows;
	if (total_rows) *total_rows = mix_rows_total;
	mix_solid_rows = mix_rows_total = 0;
}
#endif

void s32_video_set_wide(bool wide)
{
	video.wide = wide;
}

int s32_video_side(void)
{
	return video.side;
}

const uint32_t *s32_video_frame(int *width)
{
	if (width)
		*width = video.visible.right + 1;
#ifdef __PSP__
	if (!video.frame_rgb)
		video.frame_rgb = (uint32_t *)malloc((size_t)HEIGHT * WIDTH * sizeof(*video.frame_rgb));
	if (!video.frame_rgb)
		return NULL;
	if (!video.frame_rgb_valid)
	{
		for (int y = 0; y < HEIGHT; y++)
			for (int x = 0; x <= video.visible.right; x++)
			{
				const uint16_t pixel = video.frame[y][x];
				const uint32_t red = pixel & 31;
				const uint32_t green = ((pixel >> 5) & 63) >> 1;
				const uint32_t blue = (pixel >> 11) & 31;
				video.frame_rgb[(size_t)y * WIDTH + x] = red << 19 | green << 11 | blue << 3;
			}
		video.frame_rgb_valid = true;
	}
	return video.frame_rgb;
#else
	return &video.frame[0][0];
#endif
}

#ifdef __PSP__
const uint16_t *s32_video_frame_psp565(int *width)
{
	if (width)
		*width = video.visible.right + 1;
	return &video.frame[0][0];
}
#endif

uint64_t s32_video_frame_hash(void)
{
	uint64_t hash = 0xcbf29ce484222325ull;

	for (int y = 0; y < HEIGHT; y++)
		for (int x = 0; x <= video.visible.right; x++)
		{
#ifdef __PSP__
			const uint16_t pixel = video.frame[y][x];
			const uint32_t rgb = (uint32_t)(pixel & 31) << 19
				| (uint32_t)(((pixel >> 5) & 63) >> 1) << 11 | (uint32_t)((pixel >> 11) & 31) << 3;
#else
			const uint32_t rgb = video.frame[y][x];
#endif
			for (int shift = 0; shift < 24; shift += 8)
				hash = (hash ^ ((rgb >> shift) & 0xff)) * 0x100000001b3ull;
		}
	return hash;
}
