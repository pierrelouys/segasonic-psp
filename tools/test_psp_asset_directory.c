#include "game/data.h"
#include "s32/sprite_pager.h"
#include "s32/video.h"

#include <stdio.h>

void s32_video_profile_mark(s32_video_profile_phase phase, bool beginning)
{
	(void)phase;
	(void)beginning;
}

int main(int argc, char **argv)
{
	const uint8_t *page;
	uint64_t loads = 0, evictions = 0;
	if (argc != 2 || s32_pager_open(argv[1], 2) != PAGER_OK)
		return 1;
	if (game_program[0] != 0x11 || game_program[0x20000] != 0x11 ||
		game_tiles[0] != 0x22 || game_sound[0] != 0x33 ||
		game_sound[0x40000] != 0x33 || game_sound[0x200000] != 0x33)
		return 2;
	page = s32_sprite_page_load(2);
	if (!page || page[0] != 0x44 || page[1] != 0x44 || page[2] != 0x44 ||
		page[3] != 0x44 || page[4] != 0xff || page[4095] != 0xff ||
		s32_sprite_bytes(2u * S32_PAGER_BLOCK)[0] != 0x44)
		return 3;
	s32_pager_stats(&loads, &evictions);
	if (loads != 1 || evictions != 0)
		return 4;
	puts("PASS: four bundled assets load, PSP-native tiles decode, chip mirrors restore, and sprite pages decode from swizzled PSM textures");
	return 0;
}
