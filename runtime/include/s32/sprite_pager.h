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

/* Opens assets/: reads program/sound regions, decodes PSP-native tiles, and pages sprite frames from the PSP-native sprites.bin bundle. */
pager_result s32_pager_open(const char *directory, unsigned slots);
void s32_pager_stats(uint64_t *load_count, uint64_t *eviction_count);

#ifdef __cplusplus
}
#endif

#endif
