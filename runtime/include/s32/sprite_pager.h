/**
 * System 32 sprite ROM paging for memory-limited devices.
 * PSP builds load program, tile and sound regions from assets/ and page sprites from sprites.bin.
 */
#ifndef S32_SPRITE_PAGER_H
#define S32_SPRITE_PAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define S32_PAGER_BLOCK         4096u
#define S32_PAGER_SPRITE_BLOCKS 4096u
#ifndef S32_PAGER_SLOTS
#ifdef __PSP__
#define S32_PAGER_SLOTS 128u
#else
#define S32_PAGER_SLOTS 512u
#endif
#endif

extern const uint8_t *s32_sprite_pages[S32_PAGER_SPRITE_BLOCKS];
const uint8_t *s32_sprite_page_load(uint32_t block);

static inline const uint8_t *s32_sprite_bytes(uint32_t offset)
{
	const uint8_t *page = s32_sprite_pages[offset >> 12];
	if (!page)
		page = s32_sprite_page_load(offset >> 12);
	return page + (offset & (S32_PAGER_BLOCK - 1u));
}

typedef enum
{
	PAGER_OK,
	PAGER_MISSING,
	PAGER_DAMAGED
} pager_result;

/* Opens assets/: reads program/sound regions, restores the tiles from their atlas pages, and pages sprite words from the sprites.bin atlas bundle. */
pager_result s32_pager_open(const char *directory, unsigned slots);
void s32_pager_stats(uint64_t *load_count, uint64_t *eviction_count);

/* The tile pages as the GE reads them: 16 pages of 512x512 swizzled PSM_T4 (131072 bytes each, tile n in page
   n / 1024, column (n % 1024) % 32, row (n % 1024) / 32, 16x16 texels), 64-byte aligned; NULL before s32_pager_open */
#define S32_TILE_ATLAS_PAGE_BYTES 131072u
const uint8_t *s32_tile_atlas(void);
/* On the PSP the atlas is the only copy of the tiles (there is no game_tiles array). The board's layout of row y
   (0-15) of a tile, 8 bytes, and whether the tile has no pen but 0 */
void s32_tile_row(uint32_t tile, unsigned y, uint8_t out[8]);
bool s32_tile_blank(uint32_t tile);

/* Sprite atlas pages the GE draws from directly (swizzled PSM_T4/PSM_T8, as sprites.bin stores them). A bounded set
   of pages is kept resident, 64-byte aligned and written back from the data cache. Each page has its end codes already
   applied (a row's first and last pen are transparent at all ones, and a row ends after a word whose last pen is all
   ones), so a frame is one plain rectangle of the page. Pages are pinned for the sprite list 'serial' that uses them:
   a page used by the list before it is never replaced (the GE may still be drawing it). */
typedef struct
{
	uint16_t page;
	uint16_t x, y;          /* the frame's top left in the page, texels */
	uint16_t width, height; /* texels */
	uint8_t bits;
} s32_sprite_atlas_ref;
/* Main memory for the resident pages. No pages without it. */
void s32_sprite_atlas_set_pool(void *memory, size_t bytes);
bool s32_sprite_atlas_available(void);
void s32_sprite_atlas_size(unsigned *width, unsigned *height);
/* Where the sprite starting at ROM word 'word', width_pixels x height at 'bits' a pen, sits in the atlas: inside one
   frame, from a whole row of it */
bool s32_sprite_atlas_find(uint32_t word, unsigned width_pixels, unsigned height, unsigned bits, s32_sprite_atlas_ref *out);
bool s32_sprite_atlas_pin(uint16_t page, bool opaque, uint32_t serial);
const uint8_t *s32_sprite_atlas_data(uint16_t page, bool opaque);    /* NULL when the page is not resident */

#ifdef __cplusplus
}
#endif

#endif
