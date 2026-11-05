/**
 * PSP bundled-asset reader and bounded sprite-page cache.
 * program.bin and sound.bin are byte-exact System 32 data. tiles.bin contains
 * swizzled PSM_T4 tile textures; sprites.bin contains an indexed collection of
 * swizzled PSM_T4/PSM_T8 frame textures. Graphics are restored to the board's
 * native byte layout only when the emulation core needs them.
 */
#include "s32/sprite_pager.h"
#include "s32/video.h"
#include "game/data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PSP_TILE_COUNT 16384u
#define PSP_TILE_BYTES 128u
#define PSP_TILE_TEXTURE_BYTES 256u
#define PSP_SPRITE_MAGIC "S32PSP1\0"
#define PSP_SPRITE_VERSION 1u
#define PSP_SPRITE_HEADER_SIZE 16u
#define PSP_SPRITE_ENTRY_SIZE 28u
#define PSP_SPRITE_MAX_ENTRIES 8192u

typedef struct
{
	uint32_t word, words;
	uint16_t width, height;
	uint8_t bits;
	uint16_t storage_width, storage_height;
	uint32_t data_offset, data_size;
} sprite_asset;

const uint8_t *s32_sprite_pages[S32_PAGER_SPRITE_BLOCKS];
static FILE *sprites_file;
static uint8_t *cache;
static int32_t *slot_block;
static unsigned slot_count, hand;
static uint8_t blank_page[S32_PAGER_BLOCK];
static sprite_asset *sprite_assets;
static size_t sprite_asset_count;
static uint8_t *sprite_scratch;
static uint8_t *sprite_linear_scratch;
static size_t sprite_scratch_size;
static size_t sprite_linear_scratch_size;
static uint64_t loads, evictions;
static const uint8_t tile_order[8] = { 0, 2, 1, 3, 4, 6, 5, 7 };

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

static bool load_tiles(const char *directory)
{
	FILE *input = open_asset(directory, "tiles.bin");
	uint8_t swizzled[PSP_TILE_TEXTURE_BYTES];
	uint8_t linear[PSP_TILE_TEXTURE_BYTES];
	if (!input) return false;
	for (unsigned tile = 0; tile < PSP_TILE_COUNT; tile++)
	{
		if (fread(swizzled, 1, sizeof(swizzled), input) != sizeof(swizzled))
		{
			fclose(input);
			return false;
		}
		unswizzle_psp(swizzled, linear, 16, 16);
		for (unsigned y = 0; y < 16; y++)
			for (unsigned pair = 0; pair < 8; pair++)
			{
				uint8_t packed = linear[y * 16 + pair];
				game_tiles[(size_t)tile * PSP_TILE_BYTES + y * 8 + tile_order[pair]] =
					(uint8_t)(((packed & 15u) << 4) | (packed >> 4));
			}
	}
	if (fgetc(input) != EOF)
	{
		fclose(input);
		return false;
	}
	fclose(input);
	return true;
}

static uint32_t read_u32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_u16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool open_sprite_bundle(const char *directory, FILE **file_out)
{
	uint8_t header[PSP_SPRITE_HEADER_SIZE];
	long file_length;
	uint32_t count;
	uint32_t previous_end = 0;
	uint64_t previous_payload_end;
	FILE *input = open_asset(directory, "sprites.bin");
	if (!input) return false;
	if (fseek(input, 0, SEEK_END) != 0 || (file_length = ftell(input)) < (long)sizeof(header)
		|| fseek(input, 0, SEEK_SET) != 0 || fread(header, 1, sizeof(header), input) != sizeof(header)
		|| memcmp(header, PSP_SPRITE_MAGIC, 8) != 0 || read_u32_le(header + 8) != PSP_SPRITE_VERSION)
	{
		fclose(input);
		return false;
	}
	count = read_u32_le(header + 12);
	if (!count || count > PSP_SPRITE_MAX_ENTRIES
		|| (uint64_t)PSP_SPRITE_HEADER_SIZE + (uint64_t)count * PSP_SPRITE_ENTRY_SIZE > (uint64_t)file_length)
	{
		fclose(input);
		return false;
	}
	free(sprite_assets);
	sprite_assets = (sprite_asset *)calloc(count, sizeof(*sprite_assets));
	if (!sprite_assets)
	{
		fclose(input);
		return false;
	}
	previous_payload_end = PSP_SPRITE_HEADER_SIZE + (uint64_t)count * PSP_SPRITE_ENTRY_SIZE;
	for (uint32_t i = 0; i < count; i++)
	{
		uint8_t entry[PSP_SPRITE_ENTRY_SIZE];
		sprite_asset *asset = &sprite_assets[i];
		uint64_t end;
		if (fread(entry, 1, sizeof(entry), input) != sizeof(entry))
		{
			free(sprite_assets); sprite_assets = NULL; fclose(input); return false;
		}
		asset->word = read_u32_le(entry + 0);
		asset->words = read_u32_le(entry + 4);
		asset->width = read_u16_le(entry + 8);
		asset->height = read_u16_le(entry + 10);
		asset->bits = entry[12];
		asset->storage_width = read_u16_le(entry + 14);
		asset->storage_height = read_u16_le(entry + 16);
		asset->data_offset = read_u32_le(entry + 20);
		asset->data_size = read_u32_le(entry + 24);
		end = (uint64_t)asset->data_offset + asset->data_size;
		{
			const uint32_t pixels_per_word = asset->bits == 4 ? 8u : 4u;
			const uint64_t expected_words = (uint64_t)(asset->width / pixels_per_word) * asset->height;
			const uint32_t row_bytes = (uint32_t)asset->storage_width * asset->bits / 8u;
			const bool power_of_two = asset->storage_width && asset->storage_height &&
				(asset->storage_width & (asset->storage_width - 1u)) == 0 &&
				(asset->storage_height & (asset->storage_height - 1u)) == 0;
		if (!asset->words || !asset->width || !asset->height ||
			(asset->bits != 4 && asset->bits != 8) || asset->width % pixels_per_word != 0 ||
			asset->words != expected_words || asset->storage_width < asset->width ||
			asset->storage_height < asset->height || !power_of_two ||
			asset->storage_width > 512 || asset->storage_height > 512 || row_bytes % 16u != 0 ||
			asset->word < previous_end || (uint64_t)asset->word + asset->words > GAME_SPRITES_SIZE / 4u ||
			asset->data_size != (uint32_t)((uint64_t)row_bytes * asset->storage_height) ||
			asset->data_offset < previous_payload_end || end > (uint64_t)file_length)
		{
			free(sprite_assets); sprite_assets = NULL; fclose(input); return false;
		}
		previous_end = asset->word + asset->words;
		previous_payload_end = end;
		}
	}
	sprite_asset_count = count;
	*file_out = input;
	return true;
}

static bool copy_sprite_asset_to_page(const sprite_asset *asset, uint32_t page_start, uint8_t *page)
{
	const size_t row_bytes = (size_t)asset->storage_width * asset->bits / 8u;
	const size_t texel_bytes = row_bytes * asset->storage_height;
	if (texel_bytes > sprite_scratch_size)
	{
		uint8_t *grown = (uint8_t *)realloc(sprite_scratch, texel_bytes);
		if (!grown) return false;
		sprite_scratch = grown;
		sprite_scratch_size = texel_bytes;
	}
	if (texel_bytes > sprite_linear_scratch_size)
	{
		uint8_t *grown = (uint8_t *)realloc(sprite_linear_scratch, texel_bytes);
		if (!grown) return false;
		sprite_linear_scratch = grown;
		sprite_linear_scratch_size = texel_bytes;
	}
	if (fseek(sprites_file, (long)asset->data_offset, SEEK_SET) != 0 ||
		fread(sprite_scratch, 1, texel_bytes, sprites_file) != texel_bytes)
		return false;
	unswizzle_psp(sprite_scratch, sprite_linear_scratch, (unsigned)row_bytes, asset->storage_height);
	for (unsigned y = 0; y < asset->height; y++)
	{
		const unsigned pixels_per_word = asset->bits == 4 ? 8u : 4u;
		for (unsigned x = 0; x < asset->width; x += pixels_per_word)
		{
			uint32_t value = 0;
			const uint32_t absolute = asset->word + y * (asset->width / pixels_per_word) + x / pixels_per_word;
			if (asset->bits == 4)
			{
				for (unsigned p = 0; p < 8; p++)
				{
					const uint8_t packed = sprite_linear_scratch[(size_t)y * row_bytes + (x + p) / 2u];
					const uint8_t pen = ((x + p) & 1u) ? packed >> 4 : packed & 15u;
					value = (value << 4) | pen;
				}
			}
			else
				for (unsigned p = 0; p < 4; p++)
					value = (value << 8) | sprite_linear_scratch[(size_t)y * row_bytes + x + p];
			if (absolute >= page_start && absolute < page_start + S32_PAGER_BLOCK / 4u)
			{
				uint8_t *destination = page + (absolute - page_start) * 4u;
				destination[0] = (uint8_t)(value >> 24);
				destination[1] = (uint8_t)(value >> 16);
				destination[2] = (uint8_t)(value >> 8);
				destination[3] = (uint8_t)value;
			}
		}
	}
	return true;
}

const uint8_t *s32_sprite_page_load(uint32_t block)
{
	uint8_t *destination;
	uint32_t page_start;
	size_t low = 0, high = sprite_asset_count;
	if (block >= S32_PAGER_SPRITE_BLOCKS || !cache || !sprite_assets)
		return blank_page;
	if (slot_block[hand] >= 0)
	{
		s32_sprite_pages[slot_block[hand]] = NULL;
		evictions++;
	}
	destination = cache + (size_t)hand * S32_PAGER_BLOCK;
	memset(destination, 0xFF, S32_PAGER_BLOCK);
	page_start = block * (S32_PAGER_BLOCK / 4u);
	while (low < high)
	{
		size_t middle = low + (high - low) / 2;
		if (sprite_assets[middle].word + sprite_assets[middle].words <= page_start)
			low = middle + 1;
		else
			high = middle;
	}
	s32_video_profile_mark(S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD, true);
	for (size_t i = low; i < sprite_asset_count && sprite_assets[i].word < page_start + S32_PAGER_BLOCK / 4u; i++)
		if (!copy_sprite_asset_to_page(&sprite_assets[i], page_start, destination))
		{
			memset(destination, 0xFF, S32_PAGER_BLOCK);
			break;
		}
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
	cache = (uint8_t *)malloc((size_t)slot_count * S32_PAGER_BLOCK);
	slot_block = (int32_t *)malloc(sizeof(int32_t) * slot_count);
	if (!cache || !slot_block)
	{
		free(cache); free(slot_block); cache = NULL; slot_block = NULL;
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
