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

#ifdef __cplusplus
}
#endif

#endif
