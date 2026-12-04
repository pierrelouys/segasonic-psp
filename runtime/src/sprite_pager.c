/**
 * PSP bundled-asset reader and bounded sprite-page cache.
 * program.bin and sound.bin are byte-exact System 32 data. tiles.bin (S32TIL2) is 16 swizzled 512x512 PSM_T4 atlas
 * pages of 16x16 tiles; sprites.bin (S32PSP2) is swizzled 256x256 (or 512x256) PSM_T4/PSM_T8 atlas pages with a
 * table saying where each sprite-chip frame sits in them (tools/pack_psp_native.py has the layout). The board's
 * native byte layout is restored from the atlases only where the emulation core still reads it: all tiles at
 * start, and sprite words 4 KiB at a time.
 */
#include "s32/sprite_pager.h"
#include "s32/video.h"
#include "game/data.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#ifdef __PSP__
#include <psputils.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#endif

#define PSP_TILE_COUNT 16384u
#define PSP_TILE_BYTES 128u
#define PSP_TILE_MAGIC "S32TIL2\0"
#define PSP_TILE_VERSION 1u
#define PSP_TILE_HEADER_SIZE 16u
#define PSP_TILE_PAGE_BYTES 131072u         /* 512x512 PSM_T4 */
#define PSP_TILE_PAGE_ROW_BYTES 256u
#define PSP_TILE_PAGE_HEIGHT 512u
#define PSP_TILES_PER_PAGE 1024u
#define PSP_SPRITE_MAGIC "S32PSP2\0"
#define PSP_SPRITE_VERSION 2u
#define PSP_SPRITE_HEADER_SIZE 24u
#define PSP_SPRITE_PAGE_ENTRY_SIZE 12u
#define PSP_SPRITE_FRAME_ENTRY_SIZE 20u
#define PSP_SPRITE_MAX_FRAMES 65536u
#define PSP_SPRITE_MAX_PAGES 4096u
#define PSP_ATLAS_CACHE 3u                  /* atlas pages kept unswizzled: neighbouring chip words share them */

typedef struct
{
	uint32_t word, words;
	uint16_t width, height;
	uint8_t bits;
	uint16_t page, x, y;
} sprite_frame;

typedef struct
{
	uint32_t offset, size;
	uint8_t bits;
} atlas_page_info;

typedef struct
{
	int32_t page;
	uint8_t *linear;
} atlas_entry;

const uint8_t *s32_sprite_pages[S32_PAGER_SPRITE_BLOCKS];
static FILE *sprites_file;
static uint8_t *cache;
static int32_t *slot_block;
static unsigned slot_count, hand;
static uint8_t blank_page[S32_PAGER_BLOCK];
static sprite_frame *sprite_frames;
static size_t sprite_frame_count;
static atlas_page_info *atlas_pages;
static uint32_t atlas_page_count;
static uint16_t atlas_width, atlas_height;
static atlas_entry atlas_cache[PSP_ATLAS_CACHE];
static uint8_t *atlas_swizzled;
static unsigned atlas_hand;

/* Reading ahead. A page's read from the memory stick is the bulk of a page load, and the game's pages come in the same
   order each time, so the page that followed each one the last time is read ahead, asynchronously, into atlas_swizzled
   (the staging buffer, which the loads no longer use: they read straight into their slot). A load that finds its page
   there waits only for what is left of the read, and copies it. */
#ifdef __PSP__
static SceUID ahead_fd = -1;
#endif
#define AHEAD_EXTRA 2                        /* reads ahead beyond the first: the pages after the next one */
#ifdef __PSP__
static struct { SceUID fd; uint8_t *buffer; int32_t page; bool pending; } xahead[AHEAD_EXTRA] = { { -1, NULL, -1, false }, { -1, NULL, -1, false } };
#endif
static int32_t ahead_page = -1;             /* the page held (or being read) in atlas_swizzled, or -1 */
static bool ahead_pending;                  /* its read has not been waited for */
static int16_t *page_next;                  /* by page: the page loaded after it last time, or -1 */
static int32_t last_loaded = -1;
static char sprites_path[1024];
static uint64_t loads, evictions;
static const uint8_t tile_order[8] = { 0, 2, 1, 3, 4, 6, 5, 7 };
static uint8_t *tile_atlas;                 /* the tile pages as the GE reads them (kept for the GE tile layers) */
static uint8_t *tile_atlas_allocation;
static uint8_t tile_blank_bits[PSP_TILE_COUNT / 8u];    /* tiles whose 256 pens are all 0 */

static FILE *open_asset(const char *directory, const char *name)
{
	char path[1024];
	size_t length = strlen(directory);
	int written = snprintf(path, sizeof(path), "%s%s%s", directory,
		length && directory[length - 1] == '/' ? "" : "/", name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return NULL;
	return fopen(path, "rb");
}

static bool read_region(const char *directory, const char *name, uint8_t *destination, size_t size)
{
	FILE *input = open_asset(directory, name);
	long length;
	bool ok;
	if (!input) return false;
	ok = fseek(input, 0, SEEK_END) == 0 && (length = ftell(input)) >= 0
		&& (size_t)length == size && fseek(input, 0, SEEK_SET) == 0
		&& fread(destination, 1, size, input) == size;
	fclose(input);
	return ok;
}

static uint32_t read_u32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_u16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void unswizzle_psp(const uint8_t *source, uint8_t *destination,
	unsigned row_bytes, unsigned height)
{
	size_t at = 0;
	for (unsigned by = 0; by < height; by += 8)
		for (unsigned bx = 0; bx < row_bytes; bx += 16)
			for (unsigned y = 0; y < 8; y++)
			{
				memcpy(destination + (size_t)(by + y) * row_bytes + bx, source + at, 16);
				at += 16;
			}
}

/* The board's 8 bytes of row 'y' of a tile (video.c reads tiles in that layout: pens 2n and 2n + 1 in one byte,
   the even one high, the bytes in the order 0,2,1,3,4,6,5,7), taken from the swizzled atlas page */
void s32_tile_row(uint32_t tile, unsigned y, uint8_t out[8])
{
	const uint32_t slot = tile & (PSP_TILES_PER_PAGE - 1u);
	const unsigned column = slot & 31u;
	const unsigned texel_row = (slot >> 5) * 16u + y;
	const uint8_t *source = tile_atlas + (size_t)(tile / PSP_TILES_PER_PAGE) * PSP_TILE_PAGE_BYTES
		+ (size_t)((texel_row >> 3) * (PSP_TILE_PAGE_ROW_BYTES / 16u) + (column >> 1)) * 128u
		+ (size_t)(texel_row & 7u) * 16u + (size_t)(column & 1u) * 8u;

	for (unsigned pair = 0; pair < 8; pair++)
		out[tile_order[pair]] = (uint8_t)((source[pair] << 4) | (source[pair] >> 4));
}

bool s32_tile_blank(uint32_t tile)
{
	return (tile_blank_bits[(tile >> 3) & (PSP_TILE_COUNT / 8u - 1u)] >> (tile & 7u)) & 1u;
}

static bool load_tiles(const char *directory)
{
	FILE *input = open_asset(directory, "tiles.bin");
	uint8_t header[PSP_TILE_HEADER_SIZE];
	bool ok;

	if (!tile_atlas)
	{
		tile_atlas_allocation = (uint8_t *)malloc((size_t)PSP_TILE_PAGE_BYTES * (PSP_TILE_COUNT / PSP_TILES_PER_PAGE) + 63u);
		if (tile_atlas_allocation)
			tile_atlas = (uint8_t *)(((uintptr_t)tile_atlas_allocation + 63u) & ~(uintptr_t)63u);
	}
	ok = input && tile_atlas
		&& fread(header, 1, sizeof(header), input) == sizeof(header)
		&& memcmp(header, PSP_TILE_MAGIC, 8) == 0 && read_u32_le(header + 8) == PSP_TILE_VERSION
		&& read_u32_le(header + 12) == PSP_TILE_COUNT;
	for (unsigned page = 0; ok && page < PSP_TILE_COUNT / PSP_TILES_PER_PAGE; page++)
		ok = fread(tile_atlas + (size_t)page * PSP_TILE_PAGE_BYTES, 1, PSP_TILE_PAGE_BYTES, input) == PSP_TILE_PAGE_BYTES;
	ok = ok && fgetc(input) == EOF;
	if (input)
		fclose(input);
	if (ok)
	{
		memset(tile_blank_bits, 0, sizeof(tile_blank_bits));
		for (uint32_t tile = 0; tile < PSP_TILE_COUNT; tile++)
		{
			uint8_t row[8];
			unsigned any = 0;

			for (unsigned y = 0; y < 16 && !any; y++)
			{
				s32_tile_row(tile, y, row);
				for (unsigned i = 0; i < 8; i++)
					any |= row[i];
			}
			if (!any)
				tile_blank_bits[tile >> 3] |= (uint8_t)(1u << (tile & 7u));
		}
	}
	return ok;
}

/* ---- sprite atlas pages the GE draws from ---- */
/* The pages are swizzled, in main memory (s32_sprite_atlas_set_pool): the PSP reads swizzled textures from main memory
   fast, and VRAM is too small to hold them. A page is cached in one of two forms: with the sprite chip's end codes
   applied, or as stored for the sprites that draw 'opaque'. */
/* The pool is cut into pairs of halves: a PSM_T4 page takes one half, a PSM_T8 page both halves of a pair. */
#define S32_GE_SPRITE_HALVES_MAX 64u
#define S32_GE_SPRITE_PAIRS_MIN 2u

static uint8_t *ge_pool;
static size_t ge_pool_bytes;
static unsigned ge_half_count;
static size_t ge_half_bytes;
static int32_t ge_half_key[S32_GE_SPRITE_HALVES_MAX];      /* page * 2 + opaque held by the half, or -1 */
static uint32_t ge_half_stamp[S32_GE_SPRITE_HALVES_MAX];
static int16_t *ge_page_slot;       /* by page * 2 + opaque: the first half holding it, or -1 */

static void release_ge_atlas(void)
{
	free(ge_page_slot);
	ge_page_slot = NULL;
	ge_half_count = 0;
}

static void init_ge_atlas(void)
{
	size_t pair_bytes;
	unsigned pairs;
	release_ge_atlas();
	if (!ge_pool || !atlas_page_count || atlas_page_count > 32767u || !sprite_frame_count)
		return;
	pair_bytes = (((size_t)atlas_width * atlas_height) + 127u) & ~(size_t)127u;
	pairs = (unsigned)(ge_pool_bytes / pair_bytes);
	if (pairs > S32_GE_SPRITE_HALVES_MAX / 2u) pairs = S32_GE_SPRITE_HALVES_MAX / 2u;
	if (pairs < S32_GE_SPRITE_PAIRS_MIN)
		return;
	ge_page_slot = (int16_t *)malloc(sizeof(int16_t) * 2u * atlas_page_count);
	if (!ge_page_slot)
		return;
	for (uint32_t i = 0; i < 2u * atlas_page_count; i++)
		ge_page_slot[i] = -1;
	ge_half_bytes = pair_bytes / 2u;
	for (unsigned i = 0; i < pairs * 2u; i++)
	{
		ge_half_key[i] = -1;
		ge_half_stamp[i] = 0;
	}
	ge_half_count = pairs * 2u;
}

static void preload_hot(void);

void s32_sprite_atlas_set_pool(void *memory, size_t bytes)
{
	uint8_t *aligned = (uint8_t *)(((uintptr_t)memory + 63u) & ~(uintptr_t)63u);
	ge_pool = NULL;
	ge_pool_bytes = 0;
	if (memory && bytes > (size_t)(aligned - (uint8_t *)memory))
	{
		ge_pool = aligned;
		ge_pool_bytes = bytes - (size_t)(aligned - (uint8_t *)memory);
	}
	init_ge_atlas();
	preload_hot();
}

static inline size_t ge_swizzled_offset(unsigned row_bytes, unsigned x_byte, unsigned y)
{
	return (size_t)(y >> 3) * row_bytes * 8u + (size_t)(x_byte >> 4) * 128u + (size_t)(y & 7u) * 16u + (x_byte & 15u);
}

/* The sprite chip's end codes, applied to the page itself: in each row, a word's first and last pen are transparent at
   all ones, and a word whose last pen is all ones ends the row (what follows is not drawn). Words are 4 bytes, so one
   never crosses a 16-byte block of the swizzled page. PSM_T4 holds the left pen of a pair in the low nibble. */
static void ge_mask_frame(uint8_t *data, const sprite_frame *frame)
{
	const unsigned row_bytes = (unsigned)atlas_width * frame->bits / 8u;
	const unsigned words = frame->width / (frame->bits == 4 ? 8u : 4u);
	const unsigned first_byte = frame->bits == 4 ? frame->x / 2u : frame->x;

	for (unsigned row = 0; row < frame->height; row++)
	{
		const unsigned y = frame->y + row;
		for (unsigned w = 0; w < words; w++)
		{
			uint8_t *p = data + ge_swizzled_offset(row_bytes, first_byte + 4u * w, y);
			bool ends;
			if (frame->bits == 4)
			{
				if ((p[0] & 0x0fu) == 0x0fu) p[0] &= 0xf0u;
				ends = (p[3] >> 4) == 0x0fu;
				if (ends) p[3] &= 0x0fu;
			}
			else
			{
				if (p[0] == 0xffu) p[0] = 0;
				ends = p[3] == 0xffu;
				if (ends) p[3] = 0;
			}
			if (ends)
			{
				for (unsigned k = w + 1u; k < words; k++)
				{
					uint8_t *q = data + ge_swizzled_offset(row_bytes, first_byte + 4u * k, y);
					q[0] = q[1] = q[2] = q[3] = 0;
				}
				break;
			}
		}
	}
}

/* The read ahead, finished: 1 when atlas_swizzled holds the page whole */
static bool ahead_finish(size_t size)
{
#ifdef __PSP__
	if (ahead_pending)
	{
		SceInt64 result = -1;

		sceIoWaitAsync(ahead_fd, &result);
		ahead_pending = false;
		if (result != (SceInt64)size)
		{
			ahead_page = -1;
			return false;
		}
		/* the DMA wrote memory behind the cache */
		sceKernelDcacheWritebackInvalidateRange(atlas_swizzled, (unsigned int)size);
	}
	return true;
#else
	(void)size;
	return false;
#endif
}

static bool xahead_has(int32_t page)
{
#ifdef __PSP__
	for (unsigned i = 0; i < AHEAD_EXTRA; i++)
		if (xahead[i].page == page)
			return true;
#else
	(void)page;
#endif
	return false;
}

/* A page read ahead into one of the extra buffers: copied to 'data' once its read is done. 1 when it was there. */
static bool xahead_take(int32_t page, uint8_t *data, size_t size)
{
#ifdef __PSP__
	for (unsigned i = 0; i < AHEAD_EXTRA; i++)
	{
		SceInt64 result = -1;

		if (xahead[i].page != page || xahead[i].fd < 0)
			continue;
		if (xahead[i].pending)
		{
			sceIoWaitAsync(xahead[i].fd, &result);
			xahead[i].pending = false;
			if (result != (SceInt64)size)
			{
				xahead[i].page = -1;
				return false;
			}
			sceKernelDcacheWritebackInvalidateRange(xahead[i].buffer, (unsigned int)size);
		}
		memcpy(data, xahead[i].buffer, size);
		xahead[i].page = -1;
		return true;
	}
#else
	(void)page; (void)data; (void)size;
#endif
	return false;
}

static void xahead_drain(void)
{
#ifdef __PSP__
	for (unsigned i = 0; i < AHEAD_EXTRA; i++)
	{
		SceInt64 result;

		if (xahead[i].pending)
			sceIoWaitAsync(xahead[i].fd, &result);
		xahead[i].pending = false;
		xahead[i].page = -1;
	}
#endif
}

static void xahead_start(unsigned slot, int32_t page)
{
#ifdef __PSP__
	const atlas_page_info *info;

	if (slot >= AHEAD_EXTRA || xahead[slot].fd < 0 || xahead[slot].pending || page < 0 || (uint32_t)page >= atlas_page_count
		|| page == ahead_page || xahead_has(page) || !ge_page_slot || ge_page_slot[page * 2] >= 0 || ge_page_slot[page * 2 + 1] >= 0)
		return;
	info = &atlas_pages[page];
	if (info->size > (uint32_t)atlas_width * atlas_height)
		return;
	if (!xahead[slot].buffer)
		xahead[slot].buffer = (uint8_t *)memalign(64, (size_t)atlas_width * atlas_height);
	if (!xahead[slot].buffer)
		return;
	sceKernelDcacheWritebackInvalidateRange(xahead[slot].buffer, (unsigned int)info->size);
	if (sceIoLseek(xahead[slot].fd, (SceOff)info->offset, PSP_SEEK_SET) < 0
		|| sceIoReadAsync(xahead[slot].fd, xahead[slot].buffer, info->size) < 0)
		return;
	xahead[slot].page = page;
	xahead[slot].pending = true;
#else
	(void)slot; (void)page;
#endif
}

static void ahead_drain(void)
{
#ifdef __PSP__
	if (ahead_pending)
	{
		SceInt64 result;

		sceIoWaitAsync(ahead_fd, &result);
		ahead_pending = false;
	}
#endif
	ahead_page = -1;
}

/* Start reading a page into the staging buffer, unless it is there, resident, or a read is in flight */
static void ahead_start(int32_t page)
{
#ifdef __PSP__
	const atlas_page_info *info;

	if (ahead_fd < 0 || ahead_pending || page < 0 || (uint32_t)page >= atlas_page_count || page == ahead_page
		|| !ge_page_slot || ge_page_slot[page * 2] >= 0 || ge_page_slot[page * 2 + 1] >= 0)
		return;
	info = &atlas_pages[page];
	if (!atlas_swizzled || info->size > (uint32_t)atlas_width * atlas_height)
		return;
	/* no dirty line of the buffer may be written back over what the read brings */
	sceKernelDcacheWritebackInvalidateRange(atlas_swizzled, (unsigned int)info->size);
	if (sceIoLseek(ahead_fd, (SceOff)info->offset, PSP_SEEK_SET) < 0
		|| sceIoReadAsync(ahead_fd, atlas_swizzled, info->size) < 0)
		return;
	ahead_page = page;
	ahead_pending = true;
#else
	(void)page;
#endif
}

/* ---- no frame waits for a page: a page is read ahead (or on demand) in the background, and a sprite whose page is
   not there yet is left out of the picture until it is ---- */

/* What the game did with the pages is kept beside sprites.bin: the chain (page_next: the way it walks through its pages)
   and how many frames each page (masked or opaque) was drawn in. A new run reads ahead from the first scene on, and
   loads the pages drawn most before the game starts (preload_hot), so what is on screen all the time is never missing.
   Written only when something new was learned, at most every half minute, and on the PSP by an asynchronous write. */
#define NEXT_MAGIC 0x3254584eu
#define PAGER_VANISH_FRAMES 3u      /* a sprite whose page is still being read is left out this many frames; then the frame waits for it */
#define PAGER_PRELOAD_MIN_USE 8u    /* frames a page has to have been drawn in to be loaded at start */

static char next_path[1100];
static bool next_dirty;
static uint32_t next_saved_serial;
static int32_t last_hit_page = -1;
static uint16_t *page_use;          /* by page * 2 + opaque: frames drawn in (saturating) */
static uint32_t *page_use_serial;   /* the last frame counted */
static struct { uint32_t since, last; } *page_miss;    /* by page: the first and the last frame (+1) it was needed and not there */
static bool preloading;
#ifdef __PSP__
static SceUID next_fd = -1;
static bool next_write_pending;
static uint8_t *next_blob;
#endif

static size_t next_blob_size(void)
{
	return 12u + sizeof(int16_t) * atlas_page_count + sizeof(uint16_t) * 2u * atlas_page_count;
}

static void next_load(void)
{
	FILE *in;
	const size_t size = next_blob_size();
	uint8_t *blob;
	uint32_t header[3];

	if (!page_next || !page_use || !next_path[0] || !(in = fopen(next_path, "rb")))
		return;
	blob = (uint8_t *)malloc(size);
	if (blob && fread(blob, 1, size, in) == size)
	{
		memcpy(header, blob, sizeof(header));
		if (header[0] == NEXT_MAGIC && header[1] == (uint32_t)atlas_page_count && header[2] == (uint32_t)sprite_frame_count)
		{
			bool good = true;

			for (uint32_t i = 0; i < atlas_page_count; i++)
			{
				int16_t next;

				memcpy(&next, blob + 12u + 2u * i, sizeof(next));
				if (next < -1 || next >= (int16_t)atlas_page_count)
					good = false;
			}
			if (good)
			{
				memcpy(page_next, blob + 12u, sizeof(int16_t) * atlas_page_count);
				memcpy(page_use, blob + 12u + sizeof(int16_t) * atlas_page_count, sizeof(uint16_t) * 2u * atlas_page_count);
			}
		}
	}
	free(blob);
	fclose(in);
}

static void next_fill(uint8_t *blob)
{
	const uint32_t header[3] = { NEXT_MAGIC, (uint32_t)atlas_page_count, (uint32_t)sprite_frame_count };

	memcpy(blob, header, sizeof(header));
	memcpy(blob + 12u, page_next, sizeof(int16_t) * atlas_page_count);
	memcpy(blob + 12u + sizeof(int16_t) * atlas_page_count, page_use, sizeof(uint16_t) * 2u * atlas_page_count);
}

static void next_save(void)
{
	const size_t size = next_blob_size();

	if (!page_next || !page_use || !next_path[0])
		return;
#ifdef __PSP__
	{
		SceInt64 result = -1;

		if (next_write_pending)
		{
			if (sceIoPollAsync(next_fd, &result) > 0)
				return;    /* (the last one is still being written: next time) */
			next_write_pending = false;
		}
		if (!next_blob)
			next_blob = (uint8_t *)malloc(size);
		if (!next_blob)
			return;
		if (next_fd < 0)
			next_fd = sceIoOpen(next_path, PSP_O_WRONLY | PSP_O_CREAT, 0777);
		if (next_fd < 0)
			return;
		next_fill(next_blob);
		sceIoLseek(next_fd, 0, PSP_SEEK_SET);
		if (sceIoWriteAsync(next_fd, next_blob, size) >= 0)
		{
			next_write_pending = true;
			next_dirty = false;
		}
	}
#else
	{
		uint8_t *blob = (uint8_t *)malloc(size);
		FILE *out = blob ? fopen(next_path, "wb") : NULL;

		if (out)
		{
			next_fill(blob);
			fwrite(blob, 1, size, out);
			fclose(out);
		}
		free(blob);
		next_dirty = false;
	}
#endif
}

#ifdef __PSP__
/* 1 when a read into this buffer has finished (or never needed to run): a poll, never a wait. 0 while it runs. */
static bool read_done(SceUID fd, bool *pending, int32_t *page, void *buffer, size_t size)
{
	SceInt64 result = -1;

	if (!*pending)
		return true;
	if (sceIoPollAsync(fd, &result) > 0)
		return false;
	*pending = false;
	if (result != (SceInt64)size)
	{
		*page = -1;
		return false;
	}
	sceKernelDcacheWritebackInvalidateRange(buffer, (unsigned int)size);    /* the DMA wrote memory behind the cache */
	return true;
}

/* The page is in one of the read-ahead buffers, whole */
static bool page_ready(int32_t page, size_t size)
{
	if (ahead_page == page)
		return read_done(ahead_fd, &ahead_pending, &ahead_page, atlas_swizzled, size);
	for (unsigned i = 0; i < AHEAD_EXTRA; i++)
		if (xahead[i].page == page && xahead[i].fd >= 0)
			return read_done(xahead[i].fd, &xahead[i].pending, &xahead[i].page, xahead[i].buffer, size);
	return false;
}

/* A page a picture needs that is not there: queue its read (unless it is queued) and carry on without it */
static void demand_read(int32_t page)
{
	if (ahead_page == page || xahead_has(page))
		return;
	ahead_start(page);
	if (ahead_page == page)
		return;
	xahead_start(0, page);
	if (xahead_has(page))
		return;
	xahead_start(1, page);
}

/* The pages the game goes to after this one, read while this one is drawn */
static void read_ahead_from(int32_t page)
{
	int32_t second, third, fourth;

	if (!page_next || page == last_hit_page || page_next[page] < 0)
		return;
	last_hit_page = page;
	second = page_next[page];
	third = page_next[second];
	fourth = third >= 0 ? page_next[third] : -1;
	ahead_start(second);
	xahead_start(0, third);
	xahead_start(1, fourth);
}
#endif

static bool ge_load_page(unsigned half, uint32_t key)
{
	const uint16_t page = (uint16_t)(key >> 1);
	const atlas_page_info *info = &atlas_pages[page];
	uint8_t *data = ge_pool + (size_t)half * ge_half_bytes;

	if (info->size > (info->bits == 8 ? 2u : 1u) * ge_half_bytes)
		return false;
	if (ahead_page == (int32_t)page)
	{
		if (!ahead_finish(info->size))
			return false;
		memcpy(data, atlas_swizzled, info->size);
		ahead_page = -1;
	}
	else if (xahead_take((int32_t)page, data, info->size))
	{
	}
	else if (fseek(sprites_file, (long)info->offset, SEEK_SET) != 0
		|| fread(data, 1, info->size, sprites_file) != info->size)    /* straight into the slot: no staging copy */
		return false;
	if (!(key & 1u))
		for (size_t i = 0; i < sprite_frame_count; i++)
			if (sprite_frames[i].page == page)
				ge_mask_frame(data, &sprite_frames[i]);
#ifdef __PSP__
	sceKernelDcacheWritebackRange(data, (unsigned int)info->size);
#endif
	loads++;
	if (page_next && !preloading)
	{
		if (last_loaded >= 0 && last_loaded != (int32_t)page)
		{
			if (page_next[last_loaded] < 0)
				next_dirty = true;    /* a transition never seen: worth keeping for the next run */
			page_next[last_loaded] = (int16_t)page;
		}
		if (page_next[page] >= 0)
		{
			const int32_t second = page_next[page];
			const int32_t third = page_next[second];
			const int32_t fourth = third >= 0 ? page_next[third] : -1;

			ahead_start(second);
			xahead_start(0, third);
			xahead_start(1, fourth);
		}
	}
	last_loaded = (int32_t)page;
	return true;
}

bool s32_sprite_atlas_available(void)
{
	return ge_half_count != 0 && sprites_file != NULL;
}

void s32_sprite_atlas_size(unsigned *width, unsigned *height)
{
	if (width) *width = atlas_width;
	if (height) *height = atlas_height;
}

bool s32_sprite_atlas_find(uint32_t word, unsigned width_pixels, unsigned height, unsigned bits, s32_sprite_atlas_ref *out)
{
	size_t low = 0, high = sprite_frame_count;
	const sprite_frame *frame;
	unsigned per_row, row0;

	if (!ge_half_count)
		return false;
	while (low < high)    /* the last frame that starts at or before 'word' */
	{
		const size_t middle = low + (high - low) / 2;
		if (sprite_frames[middle].word <= word)
			low = middle + 1;
		else
			high = middle;
	}
	if (low == 0)
		return false;
	frame = &sprite_frames[low - 1];
	if (frame->bits != bits || frame->width != width_pixels)
		return false;
	per_row = frame->width / (bits == 4 ? 8u : 4u);
	if ((word - frame->word) % per_row)
		return false;
	row0 = (word - frame->word) / per_row;
	if (row0 + height > frame->height)
		return false;
	out->page = frame->page;
	out->x = frame->x;
	out->y = (uint16_t)(frame->y + row0);
	out->width = frame->width;
	out->height = (uint16_t)height;
	out->bits = frame->bits;
	return true;
}

bool s32_sprite_atlas_pin(uint16_t page, bool opaque, uint32_t serial)
{
	const uint32_t key = (uint32_t)page * 2u + (opaque ? 1u : 0u);
	const unsigned units = (page < atlas_page_count && atlas_pages[page].bits == 8) ? 2u : 1u;
	int best = -1;
	uint32_t best_score = 0;
	bool ok;

	if (!ge_half_count || page >= atlas_page_count)
		return false;
	if (next_dirty && serial - next_saved_serial >= 1800u)    /* (every half minute at most, and only for news) */
	{
		next_saved_serial = serial;
		next_save();
	}
	if (!preloading && page_use && page_use_serial[key] != serial)
	{
		page_use_serial[key] = serial;
		if (page_use[key] < 65535u && !(++page_use[key] & (page_use[key] - 1u)))
			next_dirty = true;    /* (a power of two: the ranking moved enough to keep) */
	}
	if (ge_page_slot[key] >= 0)
	{
		for (unsigned k = 0; k < units; k++)
			ge_half_stamp[ge_page_slot[key] + k] = serial;
#ifdef __PSP__
		read_ahead_from((int32_t)page);
#endif
		return true;
	}
#ifdef __PSP__
	/* not there. Unless its read has finished, ask for it and draw without this sprite for a few frames (the read
	   goes on meanwhile and nothing is evicted for a page that is not here to take the place); a page that has been
	   missing that long is waited for, so that nothing stays away */
	if (!preloading && page_miss && ahead_fd >= 0 && !page_ready((int32_t)page, atlas_pages[page].size))
	{
		if (!page_miss[page].since || serial + 1u - page_miss[page].last > 2u)
			page_miss[page].since = serial + 1u;    /* (a new run of misses) */
		page_miss[page].last = serial + 1u;
		demand_read((int32_t)page);
		if (serial + 1u - page_miss[page].since < PAGER_VANISH_FRAMES)
			return false;
	}
#endif
	/* a half is free, or held by a page no list in flight uses; the oldest wins */
	for (unsigned h = 0; h < ge_half_count; h += units)
	{
		uint32_t score = 0;
		bool usable = true;

		for (unsigned k = 0; k < units && usable; k++)
		{
			const unsigned at = h + k;
			if (ge_half_key[at] < 0)
				continue;
			if (ge_half_stamp[at] + 1u >= serial)
				usable = false;
			else if (ge_half_stamp[at] + 1u > score)
				score = ge_half_stamp[at] + 1u;
		}
		if (usable && (best < 0 || score < best_score))
		{
			best = (int)h;
			best_score = score;
			if (score == 0)
				break;
		}
	}
	if (best < 0)
		return false;
	for (unsigned k = 0; k < units; k++)
	{
		const int old = ge_half_key[best + k];
		if (old >= 0)
		{
			evictions++;
			/* a PSM_T8 page held both halves of its pair */
			const unsigned first = (unsigned)ge_page_slot[old];
			const unsigned old_units = atlas_pages[old >> 1].bits == 8 ? 2u : 1u;
			for (unsigned j = 0; j < old_units; j++)
				ge_half_key[first + j] = -1;
			ge_page_slot[old] = -1;
		}
	}
	s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD, true);
	ok = ge_load_page((unsigned)best, key);
	s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD, false);
	if (!ok)
		return false;
	for (unsigned k = 0; k < units; k++)
	{
		ge_half_key[best + k] = (int32_t)key;
		ge_half_stamp[best + k] = serial;
	}
	ge_page_slot[key] = (int16_t)best;
	if (page_miss)
		page_miss[page].since = 0;
	return true;
}

/* At start, before the game runs: the pages drawn in most frames in the earlier runs, read whole and kept */
static void preload_hot(void)
{
	const uint32_t keys = 2u * (uint32_t)atlas_page_count;
	const unsigned budget = ge_half_count * 3u / 4u;    /* (a quarter stays free for what is new) */
	unsigned used = 0;
	uint8_t *done;

	if (!page_use || !ge_half_count || !ge_page_slot || !sprites_file)
		return;
	done = (uint8_t *)calloc(keys, 1);
	if (!done)
		return;
	preloading = true;
	for (;;)
	{
		uint32_t best = keys, most = PAGER_PRELOAD_MIN_USE - 1u;

		for (uint32_t k = 0; k < keys; k++)
			if (!done[k] && page_use[k] > most)
			{
				most = page_use[k];
				best = k;
			}
		if (best == keys)
			break;
		done[best] = 1;
		{
			const unsigned units = atlas_pages[best >> 1].bits == 8 ? 2u : 1u;

			if (used + units <= budget && s32_sprite_atlas_pin((uint16_t)(best >> 1), (best & 1u) != 0, 1u))
				used += units;
		}
	}
	preloading = false;
	last_loaded = -1;
	free(done);
}

const uint8_t *s32_sprite_atlas_data(uint16_t page, bool opaque)
{
	const uint32_t key = (uint32_t)page * 2u + (opaque ? 1u : 0u);
	if (!ge_half_count || page >= atlas_page_count || ge_page_slot[key] < 0)
		return NULL;
	return ge_pool + (size_t)ge_page_slot[key] * ge_half_bytes;
}

static void release_sprite_bundle(void)
{
	if (next_dirty)
		next_save();
#ifdef __PSP__
	if (next_write_pending)
	{
		SceInt64 result;

		sceIoWaitAsync(next_fd, &result);
		next_write_pending = false;
	}
	if (next_fd >= 0)
		sceIoClose(next_fd);
	next_fd = -1;
	free(next_blob);
	next_blob = NULL;
#endif
	free(page_use); page_use = NULL;
	free(page_use_serial); page_use_serial = NULL;
	free(page_miss); page_miss = NULL;
	ahead_drain();
	xahead_drain();
#ifdef __PSP__
	for (unsigned i = 0; i < AHEAD_EXTRA; i++)
	{
		if (xahead[i].fd >= 0)
			sceIoClose(xahead[i].fd);
		xahead[i].fd = -1;
		free(xahead[i].buffer);
		xahead[i].buffer = NULL;
	}
	if (ahead_fd >= 0)
		sceIoClose(ahead_fd);
	ahead_fd = -1;
#endif
	free(page_next); page_next = NULL;
	last_loaded = -1;
	release_ge_atlas();
	free(sprite_frames); sprite_frames = NULL; sprite_frame_count = 0;
	free(atlas_pages); atlas_pages = NULL; atlas_page_count = 0;
	free(atlas_swizzled); atlas_swizzled = NULL;
	for (unsigned i = 0; i < PSP_ATLAS_CACHE; i++)
	{
		free(atlas_cache[i].linear);
		atlas_cache[i].linear = NULL;
		atlas_cache[i].page = -1;
	}
	atlas_hand = 0;
}

static bool open_sprite_bundle(const char *directory, FILE **file_out)
{
	uint8_t header[PSP_SPRITE_HEADER_SIZE];
	long file_length;
	uint32_t frames, pages;
	uint64_t tables;
	uint8_t *table = NULL;
	uint32_t previous_end = 0;
	FILE *input = open_asset(directory, "sprites.bin");
	if (!input) return false;
	snprintf(sprites_path, sizeof(sprites_path), "%s%ssprites.bin", directory,
		strlen(directory) && directory[strlen(directory) - 1] == '/' ? "" : "/");
	release_sprite_bundle();
	if (fseek(input, 0, SEEK_END) != 0 || (file_length = ftell(input)) < (long)sizeof(header)
		|| fseek(input, 0, SEEK_SET) != 0 || fread(header, 1, sizeof(header), input) != sizeof(header)
		|| memcmp(header, PSP_SPRITE_MAGIC, 8) != 0 || read_u32_le(header + 8) != PSP_SPRITE_VERSION)
		goto fail;
	frames = read_u32_le(header + 12);
	pages = read_u32_le(header + 16);
	atlas_width = read_u16_le(header + 20);
	atlas_height = read_u16_le(header + 22);
	tables = (uint64_t)pages * PSP_SPRITE_PAGE_ENTRY_SIZE + (uint64_t)frames * PSP_SPRITE_FRAME_ENTRY_SIZE;
	if (!frames || frames > PSP_SPRITE_MAX_FRAMES || !pages || pages > PSP_SPRITE_MAX_PAGES
		|| !atlas_width || atlas_width > 512 || atlas_width % 32u || !atlas_height || atlas_height > 512
		|| atlas_height % 8u || PSP_SPRITE_HEADER_SIZE + tables > (uint64_t)file_length)
		goto fail;
	table = (uint8_t *)malloc((size_t)tables);
	atlas_pages = (atlas_page_info *)calloc(pages, sizeof(*atlas_pages));
	sprite_frames = (sprite_frame *)calloc(frames, sizeof(*sprite_frames));
	if (!table || !atlas_pages || !sprite_frames || fread(table, 1, (size_t)tables, input) != (size_t)tables)
		goto fail;
	for (uint32_t i = 0; i < pages; i++)
	{
		const uint8_t *entry = table + (size_t)i * PSP_SPRITE_PAGE_ENTRY_SIZE;
		atlas_page_info *page = &atlas_pages[i];
		page->offset = read_u32_le(entry + 0);
		page->size = read_u32_le(entry + 4);
		page->bits = entry[8];
		if ((page->bits != 4 && page->bits != 8) || page->size != (uint32_t)atlas_width * atlas_height * page->bits / 8u
			|| page->offset < PSP_SPRITE_HEADER_SIZE + tables
			|| (uint64_t)page->offset + page->size > (uint64_t)file_length)
			goto fail;
	}
	for (uint32_t i = 0; i < frames; i++)
	{
		const uint8_t *entry = table + (size_t)pages * PSP_SPRITE_PAGE_ENTRY_SIZE + (size_t)i * PSP_SPRITE_FRAME_ENTRY_SIZE;
		sprite_frame *frame = &sprite_frames[i];
		unsigned pixels_per_word;
		frame->word = read_u32_le(entry + 0);
		frame->words = read_u32_le(entry + 4);
		frame->width = read_u16_le(entry + 8);
		frame->height = read_u16_le(entry + 10);
		frame->bits = entry[12];
		frame->page = read_u16_le(entry + 14);
		frame->x = read_u16_le(entry + 16);
		frame->y = read_u16_le(entry + 18);
		if (frame->bits != 4 && frame->bits != 8)
			goto fail;
		pixels_per_word = frame->bits == 4 ? 8u : 4u;
		if (!frame->words || !frame->width || !frame->height || frame->width % pixels_per_word
			|| frame->words != (uint32_t)(frame->width / pixels_per_word) * frame->height
			|| frame->page >= pages || atlas_pages[frame->page].bits != frame->bits
			|| frame->x % pixels_per_word || (uint32_t)frame->x + frame->width > atlas_width
			|| (uint32_t)frame->y + frame->height > atlas_height
			|| frame->word < previous_end || (uint64_t)frame->word + frame->words > GAME_SPRITES_SIZE / 4u)
			goto fail;
		previous_end = frame->word + frame->words;
	}
	atlas_swizzled = (uint8_t *)malloc((size_t)atlas_width * atlas_height);
	for (unsigned i = 0; i < PSP_ATLAS_CACHE; i++)
	{
		atlas_cache[i].linear = NULL;   /* allocated when a chip word is first read through it: the GE path never does */
		atlas_cache[i].page = -1;
	}
	if (!atlas_swizzled)
		goto fail;
	page_next = (int16_t *)malloc(sizeof(int16_t) * pages);
	if (!page_next)
		goto fail;
	for (uint32_t i = 0; i < pages; i++)
		page_next[i] = -1;
	page_use = (uint16_t *)calloc(2u * (size_t)pages, sizeof(uint16_t));
	page_use_serial = (uint32_t *)calloc(2u * (size_t)pages, sizeof(uint32_t));
	page_miss = (__typeof__(page_miss))calloc(pages, sizeof(*page_miss));
	if (!page_use || !page_use_serial || !page_miss)
		goto fail;
	snprintf(next_path, sizeof(next_path), "%s.next", sprites_path);
	next_dirty = false;
	next_saved_serial = 0;
	last_hit_page = -1;
#ifdef __PSP__
	ahead_fd = sceIoOpen(sprites_path, PSP_O_RDONLY, 0777);    /* its own descriptor: the reads ahead do not share a position with the loads */
	for (unsigned i = 0; i < AHEAD_EXTRA; i++)
	{
		xahead[i].fd = sceIoOpen(sprites_path, PSP_O_RDONLY, 0777);
		xahead[i].buffer = NULL;
		xahead[i].page = -1;
		xahead[i].pending = false;
	}
#endif
	free(table);
	atlas_page_count = pages;
	sprite_frame_count = frames;
	next_load();
	init_ge_atlas();
	*file_out = input;
	return true;
fail:
	free(table);
	release_sprite_bundle();
	fclose(input);
	return false;
}

/* An atlas page, unswizzled (kept while neighbouring chip words come from it) */
static const uint8_t *atlas_lookup(uint16_t page)
{
	const atlas_page_info *info = &atlas_pages[page];
	atlas_entry *entry;
	for (unsigned i = 0; i < PSP_ATLAS_CACHE; i++)
		if (atlas_cache[i].page == (int32_t)page)
			return atlas_cache[i].linear;
	entry = &atlas_cache[atlas_hand];
	entry->page = -1;
	if (!entry->linear)
		entry->linear = (uint8_t *)malloc((size_t)atlas_width * atlas_height);
	if (!entry->linear)
		return NULL;
	ahead_drain();    /* the staging buffer is this read's now */
	if (fseek(sprites_file, (long)info->offset, SEEK_SET) != 0
		|| fread(atlas_swizzled, 1, info->size, sprites_file) != info->size)
		return NULL;
	unswizzle_psp(atlas_swizzled, entry->linear, (unsigned)atlas_width * info->bits / 8u, atlas_height);
	entry->page = (int32_t)page;
	atlas_hand = (atlas_hand + 1u) % PSP_ATLAS_CACHE;
	return entry->linear;
}

/* The chip's bytes for words [page_start, page_start + a page): each frame's rows are read from its atlas page.
   A frame's x is a multiple of its pixels per word, so a word is four atlas bytes (nibbles swapped for PSM_T4). */
static bool fill_sprite_page(uint32_t page_start, uint8_t *destination)
{
	const uint32_t page_end = page_start + S32_PAGER_BLOCK / 4u;
	size_t low = 0, high = sprite_frame_count;
	while (low < high)
	{
		size_t middle = low + (high - low) / 2;
		if (sprite_frames[middle].word + sprite_frames[middle].words <= page_start)
			low = middle + 1;
		else
			high = middle;
	}
	for (size_t i = low; i < sprite_frame_count && sprite_frames[i].word < page_end; i++)
	{
		const sprite_frame *frame = &sprite_frames[i];
		const unsigned pixels_per_word = frame->bits == 4 ? 8u : 4u;
		const unsigned per_row = frame->width / pixels_per_word;
		const size_t row_bytes = (size_t)atlas_width * frame->bits / 8u;
		const uint8_t *linear = atlas_lookup(frame->page);
		const uint32_t first = frame->word > page_start ? frame->word : page_start;
		const uint32_t last = frame->word + frame->words < page_end ? frame->word + frame->words : page_end;
		if (!linear)
			return false;
		for (uint32_t absolute = first; absolute < last; absolute++)
		{
			const uint32_t relative = absolute - frame->word;
			const unsigned pixel = frame->x + (relative % per_row) * pixels_per_word;
			const uint8_t *source = linear + (size_t)(frame->y + relative / per_row) * row_bytes
				+ (frame->bits == 4 ? pixel / 2u : pixel);
			uint8_t *word = destination + (size_t)(absolute - page_start) * 4u;
			if (frame->bits == 4)
				for (unsigned j = 0; j < 4; j++)
					word[j] = (uint8_t)((source[j] << 4) | (source[j] >> 4));
			else
				memcpy(word, source, 4);
		}
	}
	return true;
}

const uint8_t *s32_sprite_page_load(uint32_t block)
{
	uint8_t *destination;
	uint32_t page_start;
	if (block >= S32_PAGER_SPRITE_BLOCKS || !slot_block || !sprite_frames)
		return blank_page;
	if (!cache)    /* the chip-word block cache is only needed once something reads sprite words from it */
		cache = (uint8_t *)malloc((size_t)slot_count * S32_PAGER_BLOCK);
	if (!cache)
		return blank_page;
	if (slot_block[hand] >= 0)
	{
		s32_sprite_pages[slot_block[hand]] = NULL;
		evictions++;
	}
	destination = cache + (size_t)hand * S32_PAGER_BLOCK;
	memset(destination, 0xFF, S32_PAGER_BLOCK);
	page_start = block * (S32_PAGER_BLOCK / 4u);
	s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD, true);
	if (!fill_sprite_page(page_start, destination))
		memset(destination, 0xFF, S32_PAGER_BLOCK);
	s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD, false);
	slot_block[hand] = (int32_t)block;
	s32_sprite_pages[block] = destination;
	hand = (hand + 1) % slot_count;
	loads++;
	return destination;
}

void s32_pager_stats(uint64_t *load_count, uint64_t *eviction_count)
{
	if (load_count) *load_count = loads;
	if (eviction_count) *eviction_count = evictions;
}

pager_result s32_pager_open(const char *directory, unsigned slots)
{
	FILE *sprites = NULL;
	FILE *probe = open_asset(directory, "program.bin");
	if (!probe) return PAGER_MISSING;
	fclose(probe);
	if (!read_region(directory, "program.bin", game_program, GAME_PROGRAM_SIZE) ||
		!read_region(directory, "sound.bin", game_sound, GAME_SOUND_SIZE) ||
		!load_tiles(directory))
		return PAGER_DAMAGED;
	game_data_mirror();
	if (!open_sprite_bundle(directory, &sprites))
		return PAGER_DAMAGED;
	if (sprites_file) fclose(sprites_file);
	sprites_file = sprites;
	free(cache); free(slot_block);
	slot_count = slots ? slots : S32_PAGER_SLOTS;
	if (!slot_count) slot_count = 1;
	cache = NULL;
	slot_block = (int32_t *)malloc(sizeof(int32_t) * slot_count);
	if (!slot_block)
	{
		free(slot_block); slot_block = NULL;
		fclose(sprites_file); sprites_file = NULL;
		return PAGER_DAMAGED;
	}
	for (unsigned i = 0; i < slot_count; i++) slot_block[i] = -1;
	memset(s32_sprite_pages, 0, sizeof(s32_sprite_pages));
	memset(blank_page, 0xFF, sizeof(blank_page));
	hand = 0;
	loads = evictions = 0;
	return PAGER_OK;
}

const uint8_t *s32_tile_atlas(void)
{
	return tile_atlas;
}
