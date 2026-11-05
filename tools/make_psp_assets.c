/**
 * Apply the console port's sprite edits to the raw PSP region files.
 * The Python ROM reader writes program.bin, tiles.bin, sound.bin and sprites.bin directly from ROM chips.
 */
#include "game/data.h"
#include "console.h"

#include <stdio.h>
#include <string.h>

static int read_region(const char *directory, const char *name, uint8_t *bytes, size_t size)
{
	char path[1024];
	FILE *input;
	int written = snprintf(path, sizeof(path), "%s/%s", directory, name);
	int ok;

	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	input = fopen(path, "rb");
	if (!input)
		return 0;
	ok = fread(bytes, 1, size, input) == size && fgetc(input) == EOF;
	fclose(input);
	return ok;
}

static int write_region(const char *directory, const char *name, const uint8_t *bytes, size_t size)
{
	char path[1024];
	FILE *output;
	int written = snprintf(path, sizeof(path), "%s/%s", directory, name);
	int ok;

	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	output = fopen(path, "wb");
	if (!output)
		return 0;
	ok = fwrite(bytes, 1, size, output) == size;
	if (fclose(output) != 0)
		ok = 0;
	return ok;
}

int main(int argc, char **argv)
{
	if (argc != 2)
	{
		fprintf(stderr, "Usage: make_psp_assets assets-directory\n");
		return 2;
	}
	if (!read_region(argv[1], "program.bin", game_program, GAME_PROGRAM_SIZE)
		|| !read_region(argv[1], "tiles.bin", game_tiles, GAME_TILES_SIZE)
		|| !read_region(argv[1], "sound.bin", game_sound, GAME_SOUND_SIZE)
		|| !read_region(argv[1], "sprites.bin", game_sprites, GAME_SPRITES_SIZE))
	{
		fprintf(stderr, "%s: one or more raw ROM regions are missing or have the wrong size\n", argv[1]);
		return 1;
	}
	game_data_mirror();
	console_prepare_sprites(game_sprites, GAME_SPRITES_SIZE, game_program);
	if (!write_region(argv[1], "program.bin", game_program, GAME_PROGRAM_SIZE)
		|| !write_region(argv[1], "sound.bin", game_sound, GAME_SOUND_SIZE)
		|| !write_region(argv[1], "sprites.bin", game_sprites, GAME_SPRITES_SIZE))
	{
		fprintf(stderr, "%s: cannot write mirrored program/sound regions or prepared sprites\n", argv[1]);
		return 1;
	}
	puts("Program/sound mirrors and console sprite artwork prepared in assets/");
	return 0;
}
