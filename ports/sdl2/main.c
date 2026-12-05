/**
 *    Name:        main.c
 *    Description: the game in a window: SDL2 shows its frames, reads the controls and keeps the pace; desktop
 *                 audio uses SDL2, while the PSP build sends PCM through native sceAudio
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    03-11-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    Usage: sonic
 *
 *    The executable carries nothing of the game's: desktop builds load segasonic.assets beside it; the PSP
 *    loads four bundled files from assets/ beside EBOOT.PBP (PSP-native swizzled tile/sprite textures). What it writes goes beside it on Windows, elsewhere
 *    to the user's folder for the game (saves_folder).
 *    With no desktop pack there the first run makes one from the player's ROM set (first_run.c). On the Nintendo
 *    Switch (SegaSonic.nro, SEGASONIC_HANDHELD) what comes with the game is in the .nro's romfs and what it
 *    writes, the pack too, in /switch/segasonic/ on the SD card; the picture is fixed (fix_settings). On
 *    Android (libmain.so in the APK, SEGASONIC_HANDHELD and SEGASONIC_TOUCH) the pack and the letters come
 *    in the APK's assets, what it writes goes to the app's own folder and the touch screen has its
 *    controls (touch.c).
 *
 *    The game (src/) and the board (runtime/) run as they are: this file only wraps them. Where the board
 *    has its hooks, the port does its part: when VBLANK starts the video draws the frame and the port puts
 *    it on the screen; when the board reads the controls the port hands it the keyboard, the mouse and the
 *    game controllers; when the game finishes a frame the port takes the frame's samples, mixes them to
 *    the output rate and submits them to the platform audio device (native sceAudio on PSP, SDL on desktop),
 *    then waits for frame pacing. The EEPROM
 *    (the game's settings, bookkeeping) is kept in sonic.eeprom; the window's own settings (mouse, keys, picture,
 *    volume) in sonic.ini (settings.c), which the game reads again whenever it is saved.
 *
 *    Controls (player 1; MAME's keys where it has them):
 *      mouse, or the arrow keys       trackball (the mouse's ball rolls on when the mouse stops;
 *                                     the right button holds it)
 *      left button, Z or space        the button
 *      5, 6, 7                        coins 1-3        1, 2, 3   starts 1-3 (Enter: start 1)
 *      9                              service          F2        test (the operator's menu: 9 moves
 *                                                                  its cursor, F2 picks)
 *      Escape                         quit (the console: pause in a game, which frees the mouse to be the
 *                                     pointer; the menu closes on the title)
 *                                     F11 or Alt+Enter   full screen
 *      F3                             smooth or sharp pixels
 *      F4                             the mouse's ball rolls on, or stops with the mouse
 *      F5, F6                         the mouse slower, faster (the window's title says how fast)
 *      F7, F8                         (the console build) debug: the stage's section before, after
 *    Game controllers, one per player: the left stick is the trackball, A the button, Start the start,
 *    Back a coin.
 */
#ifdef __PSP__
#include "psp_log.h"
#else
#define S32_LOGGING 1
#define S32_LOG(...) fprintf(stderr, __VA_ARGS__)
#endif
#include "s32/machine.h"
#include "s32/program.h"
#include "s32/video.h"
#include "s32/workers.h"
#include "game/data.h"
#include "first_run.h"
#include "sound/chips.h"

#include "settings.h"
#ifdef SEGASONIC_TOUCH
#include "touch.h"
#endif
#ifdef SEGASONIC_CONSOLE
#include "console.h"
#include "actions.h"
#define FILE_NAME "segasonic"    /* the console build: SegaSonic.exe, segasonic.ini, segasonic.eeprom */
#define WINDOW_TITLE "SegaSonic The Hedgehog"
#else
#define FILE_NAME "sonic"        /* the arcade build: SegaSonic Arcade.exe, sonic.ini, sonic.eeprom */
#define WINDOW_TITLE "SegaSonic Arcade"
#endif
#define ASSETS_FILE "segasonic.assets"    /* the game's assets pack (tools/make_pack.py) */

#ifdef SEGASONIC_CONSOLE
static bool pause_requested;
static bool bound_now;              /* CONTROLS took a key or button this frame */
static void run_pause(void);
/* The mouse is player 1's trackball (held by the window, its pointer hidden) only from a click in the
   window, until a pause: who plays with keys or a game controller keeps the pointer. The click that takes
   it is not the button */
static bool mouse_held;
static bool mouse_click_taken;      /* that click, until its buttons are let go */
#endif

#include <SDL.h>
#include "s32/ym3438.h"
#ifdef S32_FM_ME
#include "s32/fm_me.h"
#endif

#ifdef __PSP__
#include <pspkernel.h>
#include <psputils.h>
#include <psppower.h>
#include <pspdisplay.h>
#include "audio.h"
#include "renderer_queue.h"
#include "video.h"
#include "pacing.h"
#include "s32/sprite_pager.h"
PSP_HEAP_SIZE_KB(-1536);    /* (the memory the game's own regions and the system's threads leave) */
#define SPRITES_ARRAY NULL                 /* (the sprites come through the pager, not an array) */
#define TILES_ARRAY NULL                   /* (the tiles are the pager's GE atlas) */
#else
#define SPRITES_ARRAY game_sprites
#define TILES_ARRAY game_tiles
#endif
#ifdef __SWITCH__
#include <switch.h>        /* romfsInit: the .nro's own files */
#include <sys/stat.h>
#define SWITCH_FOLDER "sdmc:/switch/segasonic"    /* the game's folder on the SD card */
#endif
#if defined(SEGASONIC_HANDHELD) && !defined(_WIN32) && !defined(__SWITCH__)
#include <unistd.h>        /* fsync: the log on the card as it is written */
#endif
#ifdef SEGASONIC_HANDHELD
static void log_written(void);
#ifdef SEGASONIC_HANDHELD_KEYS
#define HANDHELD_MENU_BUTTON 8    /* the joystick button that leaves the game: the RG40XX H's MENU */
static bool settings_unsaved;    /* the volume keys turned the volume */
static void handheld_event(const SDL_Event *event);
static void save_handheld_settings(void);
#endif
/* What pauses a stage and goes on from the pause: start; a handheld's B (back) does nothing there */
#define PAUSE_ACTIONS (ACTION_BIT(ACTION_START))
#else
#define PAUSE_ACTIONS (ACTION_BIT(ACTION_START) | ACTION_BIT(ACTION_BACK))
#endif

#include <math.h>
#include <malloc.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PLAYERS            3
#ifdef __PSP__
#define OUTPUT_RATE        44100    /* (native sceAudio stereo PCM channel rate) */
#else
#define OUTPUT_RATE        48000
#endif
#define QUEUE_FRAMES_MAX   6          /* audio queued beyond this many frames is dropped */
#define ASSETS_FILE        "segasonic.assets"    /* the game's assets pack (tools/make_pack.py) */

static const double FM_RATE = S32_SOUND_CLOCK / 144.0;
static const double PCM_RATE = S32_PCM_CLOCK / 384.0;

static jmp_buf finished;
static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static SDL_Texture *scaled;           /* smooth pixels: the picture a whole number of times its size */
static int scaled_times;
#ifdef __PSP__
/* The GU compositor renders the board's individual precoloured layers and priority-group
   sprites into a hardware render target. Unsupported mixer semantics retain the software
   reference path. */
typedef struct psp_gu_sprite_box
{
    bool used;
    int left, top, right, bottom;
} psp_gu_sprite_box;
typedef struct psp_gu_texture
{
    uint16_t *pixels;
    int width, height;
    int storage_width, storage_height;
    size_t bytes;
    /* Track CPU writes by row. Flushing the complete 512x448 sprite atlas after
       changing a few spans was needlessly writing back hundreds of KiB per lock. */
    uint16_t dirty_left[512], dirty_right[512];
    bool dirty_tracking;
    bool dirty; /* CPU texels changed since the last GE texture-cache invalidation */
} psp_gu_texture;
static uint64_t psp_gu_texture_writeback_bytes, psp_gu_texture_writeback_calls;
static int psp_gu_target_identity;
/* Fixed-size command storage: the port-owned GU backend consumes these ordered quads. */
static s32_psp_draw_queue psp_gu_draw_queue;
static s32_psp_draw_stats psp_gu_draw_stats;
/* PSP GE textures are limited to 512x512. A layer is kept in its own 416x224
   logical texture with 512x256 power-of-two backing. The old paired 416x448
   allocation consumed 512 KiB even when only one member of a pair was active;
   per-layer textures halve that allocation for sparse layer masks and localize failures. */
#define PSP_GU_LAYER_TEXTURE_COUNT 8
_Static_assert(S32_VIDEO_MAX_WIDTH <= 512 && S32_VIDEO_HEIGHT <= 256,
               "layer textures must fit the PSP GE 512x256 backing size");
static psp_gu_texture *psp_gu_layer_textures[PSP_GU_LAYER_TEXTURE_COUNT];
/* Sprite groups use the same two-surfaces-per-512x512-texture layout, lazily allocated
   for the pairs that actually contain current or previous-frame sprite pixels. */
#define PSP_GU_SPRITE_ATLAS_COUNT 8
static psp_gu_texture *psp_gu_sprite_atlases[PSP_GU_SPRITE_ATLAS_COUNT];
static bool psp_gu_sprite_atlas_cleared[PSP_GU_SPRITE_ATLAS_COUNT];
/* Shadows share the sprite-group priority ordering but need half-alpha black texels.
   A separate, lazily allocated ABGR1555 mask lets texture alpha modulation produce the
   half-intensity blend without expanding every sprite atlas to 32-bit pixels. */
static psp_gu_texture *psp_gu_shadow_atlases[PSP_GU_SPRITE_ATLAS_COUNT];
static bool psp_gu_shadow_atlas_cleared[PSP_GU_SPRITE_ATLAS_COUNT];
/* Retain one horizontal span per group and scanline. This replaces V18's per-pixel
   position list (up to 93,184 entries / 364 KiB) without the overdraw of clearing a
   single large bounding rectangle around sparse sprites. Two 16x224 arrays occupy
   28 KiB total and let the next frame clear only the rows' occupied x-ranges. */
typedef struct psp_gu_sprite_span
{
    uint16_t left, right; /* both UINT16_MAX means the row was empty */
} psp_gu_sprite_span;
static psp_gu_sprite_span psp_gu_previous_sprite_spans[16][S32_VIDEO_HEIGHT];
static psp_gu_sprite_span psp_gu_previous_shadow_spans[16][S32_VIDEO_HEIGHT];
static bool psp_gu_sprite_spans_initialized;
/* Keep raw source-row snapshots so identical rows and tokens can stay in their GE
   atlas. A contiguous memcmp handles wholly unchanged rows; same-bounds changed rows
   use per-token deltas to avoid clearing and rewriting texels that remain identical. */
typedef struct psp_gu_sprite_snapshot_key
{
    const uint16_t *palette;
    int width, stride, left, right, top, bottom;
    uint16_t sprite_bits, shadow_mask, shadow_pen, active_groups;
    uint8_t group_shift, group_mask, flips;
    uint32_t palette_epoch[16];
    uint16_t palette_base[16];
    uint8_t palette_shift[16];
    int8_t offsets[16][3];
} psp_gu_sprite_snapshot_key;
static uint16_t psp_gu_sprite_snapshot[S32_VIDEO_HEIGHT][S32_VIDEO_MAX_WIDTH];
static uint16_t psp_gu_sprite_snapshot_left[S32_VIDEO_HEIGHT];
static uint16_t psp_gu_sprite_snapshot_right[S32_VIDEO_HEIGHT];
static psp_gu_sprite_snapshot_key psp_gu_sprite_snapshot_key_cached;
static bool psp_gu_sprite_snapshot_valid;
/* Cache the complete sprite-token decode for the current mixer/palette key.
   The source framebuffer can contain 65,536 distinct 16-bit tokens. Decoding
   group, shadow and palette state independently for every visible pixel was a
   major part of the PSP sprite-atlas preparation cost. One 256 KiB table turns
   that hot loop into a single lookup plus the required atlas write. */
typedef struct psp_gu_sprite_decode_key
{
    uint16_t sprite_bits, shadow_mask, shadow_pen, active_groups;
    uint8_t group_shift, group_mask;
} psp_gu_sprite_decode_key;
static uint8_t psp_gu_sprite_pixel_map[65536] __attribute__((aligned(64)));
static psp_gu_sprite_decode_key psp_gu_sprite_pixel_map_key;
static bool psp_gu_sprite_pixel_map_valid;
static uint64_t psp_gu_sprite_pixel_map_builds, psp_gu_sprite_pixel_map_hits;
static uint32_t psp_gu_sprite_block_compare_calls, psp_gu_sprite_block_compare_hits;
static uint32_t psp_gu_sprite_block_compare_misses;
static uint64_t psp_gu_sprite_rows_reused;
static uint64_t psp_gu_sprite_tokens_reused;
static uint64_t psp_gu_sprite_span_recoveries;
static uint32_t psp_gu_sprite_previous_clear_texels;
static uint32_t psp_gu_shadow_previous_clear_texels;
static uint32_t psp_gu_sprite_in_place_rewrites;
static uint64_t psp_gu_sprite_scan_pixels, psp_gu_sprite_scan_candidates;
/* Retained zero-valued legacy counters keep the full V17/V18 diagnostic line stable. */
static uint32_t psp_gu_sprite_position_capacity;
static uint32_t psp_gu_sprite_position_count;
static uint32_t psp_gu_sprite_position_high_water;
static uint64_t psp_gu_sprite_position_allocations;
static uint64_t psp_gu_sprite_atlas_locks, psp_gu_sprite_texels_written;
static uint64_t psp_gu_shadow_atlas_locks, psp_gu_shadow_texels_written;
static uint64_t psp_gu_sprite_prepare_failures[9];
static int psp_gu_sprite_prepare_last_failure;
static int psp_gu_sprite_prepare_last_pair = -1;
/* All documented sprite-group modes place the group bits in source-token bits
   10..14. A 256-byte high-byte LUT replaces the per-pixel shift/mask pair and
   stays resident in the PSP data cache. */
static uint8_t psp_gu_sprite_group_lut[256];
static uint8_t psp_gu_sprite_group_lut_shift, psp_gu_sprite_group_lut_mask;
static bool psp_gu_sprite_group_lut_valid;
#define PSP_GU_PALETTE_CACHE_COUNT 24
/* Palette conversion depends only on the emulated palette generation and mixer registers.
   Retain one CLUT expansion per layer / sprite group instead of rebuilding 16K entries
   every emulated frame. */
typedef struct psp_gu_palette_cache
{
    bool valid;
    uint32_t epoch;
    uint16_t palette_base;
    uint16_t pixel_count;
    uint16_t capacity;
    uint8_t shift;
    int8_t offsets[3];
    uint16_t *colors; /* grow only to this surface's reachable pixel domain */
} psp_gu_palette_cache;
static psp_gu_palette_cache psp_gu_palettes[PSP_GU_PALETTE_CACHE_COUNT];

/* Native GU source textures persist across frames. Keep the previous palette-index rows
   so unchanged rows are not converted and uploaded again. This removes repeated CPU
   palette expansion while retaining the original compositor's persistent target path. */
/* per-layer upload accounting: rows converted, skipped because unchanged, skipped because empty, time, uploads */
static uint64_t psp_gu_layer_rows_converted[8], psp_gu_layer_rows_hash_skipped[8], psp_gu_layer_rows_empty_skipped[8];
static uint64_t psp_gu_layer_index_ticks[8], psp_gu_layer_index_uploads[8];
typedef struct psp_gu_layer_cache
{
    bool key_valid;
    bool texture_valid;
    uint32_t epoch; /* palette generation */
    uint32_t content_epoch; /* raw indexed source generation */
    uint16_t palette_base;
    uint8_t shift;
    int8_t offsets[3];
    int width, left, right, top, bottom;
    psp_gu_texture *texture;
    uint8_t row_empty[S32_VIDEO_HEIGHT]; /* the texture's row holds no pixel (fully transparent) */
    uint32_t row_hash[S32_VIDEO_HEIGHT]; /* the indices of the non-empty row the texture holds (valid where row_empty is 0) */
    int band_top, band_bottom;           /* the rows that hold pixels (band_bottom < band_top: none) */
} psp_gu_layer_cache;
static psp_gu_layer_cache psp_gu_layers[8];
static bool psp_gu_frame_ready;
static uint64_t psp_gu_layer_rows_uploaded, psp_gu_layer_rows_skipped;
/* Keep the last fully composed GE target. If every layer generation and every
   source sprite row is unchanged, the target is already the correct frame: skip
   the redundant GE clear/copy sequence and present the retained texture again. */
typedef struct psp_gu_compose_surface_key
{
    const void *pixels;
    int stride;
    uint16_t palette_base, sprite_blend;
    uint32_t palette_epoch, content_epoch;
    uint8_t shift, index, priority, blend;
    int8_t offsets[3];
    uint8_t is_sprite;
} psp_gu_compose_surface_key;
typedef struct psp_gu_compose_key
{
    const void *target, *palette;
    int width, stride, left, right, top, bottom, surface_count, picture_width;
    uint32_t palette_epoch;
    uint16_t sprite_bits, shadow_mask, shadow_pen;
    uint8_t group_shift, group_mask, flips, blend_factor, layers_precolored;
    psp_gu_compose_surface_key surfaces[24];
} psp_gu_compose_key;
static psp_gu_compose_key psp_gu_last_compose_key;
static bool psp_gu_last_compose_key_valid;
static bool psp_gu_sprite_rows_unchanged;

/* Free heap without allocating: mallinfo() plus the part of the heap block that malloc has not been given yet. The heap
   block's end is found once, at startup, by taking blocks until malloc refuses and reading sbrk(0). */
extern void *sbrk(ptrdiff_t increment);
static uintptr_t psp_heap_end;
static void psp_memory_start(void)
{
    static const size_t steps[] = { 256u * 1024u, 64u * 1024u, 16u * 1024u, 4u * 1024u };
    void *head = NULL;
    void *brk;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++)
    {
        void *block;
        while ((block = malloc(steps[i])) != NULL)
        {
            *(void **)block = head;
            head = block;
        }
    }
    brk = sbrk(0);
    while (head)
    {
        void *next = *(void **)head;
        free(head);
        head = next;
    }
    if (brk != (void *)-1)
        psp_heap_end = (uintptr_t)brk;
}
static bool psp_memory_sample(unsigned *free_kib, unsigned *top_kib, unsigned *used_kib)
{
    struct mallinfo mi;
    void *brk;
    uint32_t room = 0;
    if (!psp_heap_end)
        return false;
    mi = mallinfo();
    brk = sbrk(0);
    if (brk != (void *)-1 && psp_heap_end > (uintptr_t)brk)
        room = (uint32_t)(psp_heap_end - (uintptr_t)brk);
    *free_kib = ((uint32_t)mi.fordblks + room) / 1024u;
    *top_kib = ((uint32_t)mi.keepcost + room) / 1024u;
    *used_kib = (uint32_t)mi.uordblks / 1024u;
    return true;
}
/* Sprites the GE draws from the atlas pages (frame->native_sprites): the list sorted by group, the previous list for the
   unchanged-frame test, and each group's draw description */
static s32_video_gu_sprite psp_gu_native_sorted[S32_VIDEO_GU_SPRITE_MAX];
static s32_video_gu_sprite psp_gu_native_previous[S32_VIDEO_GU_SPRITE_MAX];
static int psp_gu_native_previous_count;
static int psp_gu_native_previous_tables;
static uint16_t psp_gu_native_previous_table_data[S32_VIDEO_GU_PEN_TABLES][17];
static bool psp_gu_native_previous_valid;
static s32_video_gu_sprite_group psp_gu_native_groups[16];
static s32_video_gu_sprite_set psp_gu_native_set;
static s32_video_gu_sprite_pass psp_gu_native_passes[16][2];   /* by group: colors, then shadow */
static bool psp_gu_native_pass_used[16][2];
static uint64_t psp_gu_cached_target_frames;
/* Break the combined video-mixer profile into CPU preparation, texture upload,
   and SDL/GE command submission. This identifies whether a slow mixer is CPU-side
   raster/packing work or a texture/GE synchronization cost. */
static uint64_t psp_gu_sprite_prepare_ticks, psp_gu_layer_upload_ticks, psp_gu_submit_ticks;
enum {
    PSP_GU_FALLBACK_INVALID = 0,
    PSP_GU_FALLBACK_BLEND_UNSUPPORTED,
    PSP_GU_FALLBACK_SPRITE_PREPARE,
    PSP_GU_FALLBACK_LAYER_UPLOAD,
    PSP_GU_FALLBACK_RENDER,
    PSP_GU_FALLBACK_TILE,
    PSP_GU_FALLBACK_COUNT
};
static const char *const psp_gu_fallback_names[PSP_GU_FALLBACK_COUNT] = {
    "invalid", "blend semantics", "sprite prep", "layer upload", "GE render", "tile layer"
};
static uint64_t psp_gu_composed_frames, psp_gu_fallback_frames;
static uint64_t psp_gu_ge_blend_frames, psp_gu_ge_blended_surfaces;
static uint64_t psp_gu_fallback_reasons[PSP_GU_FALLBACK_COUNT];
static uint64_t psp_gu_direct_layer_frames;
#endif
#ifndef __PSP__
static SDL_AudioDeviceID audio;
#endif
#ifdef __PSP__
/* Profiling only: compare the native-GU replacement against the original SDL/GE path. */
static uint64_t video_phase_start[S32_VIDEO_PROFILE_PHASES];
static uint64_t video_phase_ticks[S32_VIDEO_PROFILE_PHASES];
static uint64_t profile_video_draw_ticks;
static uint64_t profile_present_update_ticks, profile_present_render_ticks, profile_present_total_ticks;
static uint64_t profile_present_calls;
static uint64_t profile_audio_chip_ticks, profile_audio_mix_ticks, profile_audio_output_ticks, profile_wait_ticks;
static uint64_t profile_vblank_pulses, profile_framebuffer_changes;
static uint64_t profile_pager_loads_seen, profile_pager_evictions_seen;
static uint32_t profile_last_vcount;
static void *profile_last_framebuffer;
static bool profile_display_sampled;

static void profile_video_phase(s32_video_profile_phase phase, bool beginning)
{
	if ((unsigned)phase >= S32_VIDEO_PROFILE_PHASES)
		return;
	if (beginning)
		video_phase_start[phase] = SDL_GetPerformanceCounter();
	else
		video_phase_ticks[phase] += SDL_GetPerformanceCounter() - video_phase_start[phase];
}

static void profile_display_sample(void)
{
	const uint32_t vcount = sceDisplayGetVcount();
	void *framebuffer = NULL;
	int pitch = 0, format = 0;

	if (profile_display_sampled)
		profile_vblank_pulses += (uint32_t)(vcount - profile_last_vcount);
	profile_last_vcount = vcount;
	if (sceDisplayGetFrameBuf(&framebuffer, &pitch, &format, PSP_DISPLAY_SETBUF_IMMEDIATE) == 0)
	{
		if (profile_display_sampled && framebuffer != profile_last_framebuffer)
			profile_framebuffer_changes++;
		profile_last_framebuffer = framebuffer;
	}
	profile_display_sampled = true;
}
#endif
static SDL_GameController *controllers[PLAYERS];
static double mouse_rest[2];          /* the fractions of a count the mouse has moved and not handed on */
static double hand[2];                /* counts the mouse has moved this frame */
static bool hand_moved;
static double ball[2];                /* counts a frame the ball turns */
static uint64_t next_frame;           /* performance counter value the next frame waits for */
static double shown_scale;            /* the window's scale as it was last set */
static int shown_width;               /* ... and its picture's width (picture_width) */
static char eeprom_path[1024];

/* What the controls say, gathered between frames */
static struct
{
	int roll_x[PLAYERS];
	int roll_y[PLAYERS];
	bool button[PLAYERS];
	bool coin[PLAYERS];
	bool start[PLAYERS];
	bool service;
	bool test;
} controls;

/* A chip's samples on their way to the output rate: what is left of the last frame and where the next
   output sample falls between two of them */
typedef struct resampler
{
	uint32_t step;          /* source samples an output sample, 16.16 (no doubles in the sound: the PSP has no FPU for them) */
	uint32_t position;      /* of the next output sample, from the first sample kept, 16.16 */
	int32_t *samples;       /* left and right */
	size_t count;           /* samples (pairs) kept */
	size_t capacity;
} resampler;

static resampler chips[3];

/* ---- files ---- */

static uint8_t *load_file(const char *path, size_t *size)
{
	FILE *input = fopen(path, "rb");
	uint8_t *data;
	long length;

	if (!input)
		return NULL;
	fseek(input, 0, SEEK_END);
	length = ftell(input);
	fseek(input, 0, SEEK_SET);
	data = length > 0 ? (uint8_t *)malloc((size_t)length) : NULL;
	if (data && fread(data, 1, (size_t)length, input) != (size_t)length)
	{
		free(data);
		data = NULL;
	}
	fclose(input);
	if (size)
		*size = data ? (size_t)length : 0;
	return data;
}

static void save_eeprom(void)
{
	FILE *output;

	if (!s32_board.eeprom.dirty)
		return;
	output = fopen(eeprom_path, "wb");
	if (!output)
		return;
	fwrite(s32_board.eeprom.data, 1, sizeof(s32_board.eeprom.data), output);
	fclose(output);
	s32_board.eeprom.dirty = false;
}

static void load_eeprom(void)
{
	size_t size;
	uint8_t *data = load_file(eeprom_path, &size);

	if (data && size == sizeof(s32_board.eeprom.data))
		memcpy(s32_board.eeprom.data, data, size);
	free(data);
}

/* ---- the picture ---- */

/* The frame in the window, as large as it fits with the game's proportions. Sharp pixels: the picture
   scaled straight up, each pixel a block. Smooth ones ("sharp bilinear"): first a whole number of times with
   sharp pixels into 'scaled', then that softened the rest of the way, so only the pixels' edges blend */
#define WIDE_WIDTH  398    /* 16:9 at 224 rows: the video's 416 less 9 at each side */

/* The window's picture, in the game's pixels: 320, or 16:9 with WIDE */
static int picture_width(void)
{
#ifdef SEGASONIC_CONSOLE
	if (settings.wide)
		return WIDE_WIDTH;
#endif
	return 320;
}

#ifndef __SWITCH__    /* (the Switch's window is its screen) */
#define WINDOW_EDGES 64    /* room left on the screen for the window's title bar and borders */

/* The window's scale: settings.window_scale, or the largest whole one under it at which the picture fits
   the screen (a 16:9 picture at a scale that does not fit would be cut down to 4:3 by the system) */
static double window_scale_that_fits(void)
{
	SDL_Rect usable;
	double scale = settings.window_scale;
	const int display = window ? SDL_GetWindowDisplayIndex(window) : 0;

	if (SDL_GetDisplayUsableBounds(display < 0 ? 0 : display, &usable) != 0)
		return scale;
	while (scale > 1.0 && (picture_width() * scale > usable.w - WINDOW_EDGES
		|| S32_VIDEO_HEIGHT * scale > usable.h - WINDOW_EDGES))
		scale -= 1.0;
	return scale;
}
#endif

/* ---- CRT: a multiplying overlay on smooth pixels, the size the picture is shown at ---- */

#define CRT_SCANLINE_DARK  0.45    /* how much the scanlines' edges darken (their middles keep it all) */
#define CRT_MASK           0.80    /* the other two channels in a phosphor column */
#define CRT_VIGNETTE       0.18    /* how much the corners darken */

static SDL_Texture *crt_overlay;
static int crt_width, crt_height;

/* For each pixel of the shown picture: its game row's scanline (bright in the middle, dark at the edges),
   the column's phosphor (red, green, blue in turn), and the vignette toward the edges */
static void make_crt_overlay(int width, int height)
{
	uint32_t *pixels;
	int pitch = 0;

	if (crt_overlay && crt_width == width && crt_height == height)
		return;
	if (crt_overlay)
		SDL_DestroyTexture(crt_overlay);
	crt_overlay = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
	crt_width = width;
	crt_height = height;
	if (!crt_overlay || SDL_LockTexture(crt_overlay, NULL, (void **)&pixels, &pitch) != 0)
		return;
	for (int y = 0; y < height; y++)
	{
		const double row = (y + 0.5) * S32_VIDEO_HEIGHT / height;
		const double scan = 1.0 - CRT_SCANLINE_DARK * (1.0 - sin(3.14159265358979 * (row - floor(row))));
		const double dy = (2.0 * y / height - 1.0);

		for (int x = 0; x < width; x++)
		{
			const double dx = (2.0 * x / width - 1.0);
			const double light = scan * (1.0 - CRT_VIGNETTE * (dx * dx * dy * dy));
			const int phosphor = x % 3;
			const int red = (int)(255.0 * light * (phosphor == 0 ? 1.0 : CRT_MASK));
			const int green = (int)(255.0 * light * (phosphor == 1 ? 1.0 : CRT_MASK));
			const int blue = (int)(255.0 * light * (phosphor == 2 ? 1.0 : CRT_MASK));

			pixels[y * (pitch / 4) + x] = 0xFF000000u | (uint32_t)red << 16 | (uint32_t)green << 8 | (uint32_t)blue;
		}
	}
	SDL_UnlockTexture(crt_overlay);
	SDL_SetTextureBlendMode(crt_overlay, SDL_BLENDMODE_MOD);
}

#ifdef SEGASONIC_PAUSE_EXIT
static SDL_Rect picture_shown;    /* where the last frame was on the screen */
#endif

#ifdef __PSP__
/* Game simulation remains fixed at S32_FRAME_RATE. A 30 Hz presentation target
   is only enabled after a rolling window proves the emulator can sustain 60 Hz;
   otherwise every produced frame is displayed so a slow simulation is not halved. */
#ifndef S32_PSP_PRESENT_FPS
#define S32_PSP_PRESENT_FPS 30u
#endif
static int picture_period = 2;
static s32_psp_frame_pacer psp_frame_pacer;
static uint64_t profile_picture_skips, profile_present_failures;
static void plan_pictures(void)
{
	bool this_frame, next_frame;
	s32_psp_frame_pacer_plan(&psp_frame_pacer, &this_frame, &next_frame);
	picture_period = (int)s32_psp_frame_pacer_effective_period(&psp_frame_pacer);
	if (!this_frame)
		profile_picture_skips++;
	s32_video_plan(this_frame, next_frame);
}
#endif

#ifdef __PSP__
static int psp_gu_clamp5(int value)
{
    return value < 0 ? 0 : (value > 31 ? 31 : value);
}

static uint64_t psp_gu_texture_create_failures;
static uint64_t psp_gu_texture_scale_failures;
static uint64_t psp_gu_texture_blend_failures;
static int psp_gu_texture_last_failure_stage; /* 1=create, 2=scale, 3=blend */
static char psp_gu_texture_last_error[160];

static unsigned psp_gu_next_power_of_two(unsigned value)
{
    unsigned result = 1;
    while (result < value && result < 512u) result <<= 1;
    return result;
}

static void psp_gu_texture_mark_dirty_rect(psp_gu_texture *texture, int left, int top,
                                           int right, int bottom)
{
    if (!texture || !texture->dirty_tracking) return;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right >= texture->storage_width) right = texture->storage_width - 1;
    if (bottom >= texture->storage_height) bottom = texture->storage_height - 1;
    if (left > right || top > bottom) return;
    for (int y = top; y <= bottom; y++)
    {
        if (texture->dirty_left[y] == UINT16_MAX)
        {
            texture->dirty_left[y] = (uint16_t)left;
            texture->dirty_right[y] = (uint16_t)right;
        }
        else
        {
            if (left < texture->dirty_left[y]) texture->dirty_left[y] = (uint16_t)left;
            if (right > texture->dirty_right[y]) texture->dirty_right[y] = (uint16_t)right;
        }
    }
}

/* Wait for the GE to finish the previous composition and queue it for scanout.
   The frame loop calls this after the sound step so the GE overlaps that CPU work;
   every CPU access to a GE-read texture calls it too, so a late caller is still safe.
   Time spent waiting is charged to the existing GE submission counters. */
static void psp_gu_complete_pending(void)
{
    uint64_t started;
    bool ok;
    if (!s32_psp_video_gpu_pending())
        return;
    started = SDL_GetPerformanceCounter();
    ok = s32_psp_video_complete_pending();
    started = SDL_GetPerformanceCounter() - started;
    psp_gu_submit_ticks += started;
    profile_present_render_ticks += started;
    profile_present_total_ticks += started;
    if (!ok)
        profile_present_failures++;
}

static void psp_gu_destroy_texture(psp_gu_texture **slot)
{
    if (!slot || !*slot) return;
    psp_gu_complete_pending();
    if ((*slot)->pixels) SDL_free((*slot)->pixels);
    SDL_free(*slot);
    *slot = NULL;
}

static bool psp_gu_ensure_texture(psp_gu_texture **slot, int width, int height,
                                  int *old_width, int *old_height)
{
    unsigned storage_width, storage_height;
    psp_gu_texture *texture;
    if (!slot || width <= 0 || height <= 0 || width > 512 || height > 512)
        return false;
    storage_width = psp_gu_next_power_of_two((unsigned)width);
    storage_height = psp_gu_next_power_of_two((unsigned)height);
    if (*slot && ((*slot)->storage_width < (int)storage_width ||
                  (*slot)->storage_height < (int)storage_height))
        psp_gu_destroy_texture(slot);
    if (!*slot)
    {
        texture = (psp_gu_texture *)SDL_calloc(1, sizeof(*texture));
        if (!texture) goto failed;
        texture->storage_width = (int)storage_width;
        texture->storage_height = (int)storage_height;
        texture->bytes = (size_t)storage_width * storage_height * sizeof(uint16_t);
        /* GU textures are read directly from system RAM. Keep the base aligned for
           texture DMA/cache maintenance; storage dimensions are power-of-two. */
        texture->pixels = (uint16_t *)memalign(64, texture->bytes);
        if (!texture->pixels)
        {
            SDL_free(texture);
            goto failed;
        }
        memset(texture->pixels, 0, texture->bytes);
        memset(texture->dirty_left, 0xff, sizeof(texture->dirty_left));
        memset(texture->dirty_right, 0xff, sizeof(texture->dirty_right));
        texture->dirty_tracking = true;
        psp_gu_texture_mark_dirty_rect(texture, 0, 0, texture->storage_width - 1,
                                       texture->storage_height - 1);
        texture->dirty = true;
        *slot = texture;
    }
    (*slot)->width = width;
    (*slot)->height = height;
    if (old_width) *old_width = width;
    if (old_height) *old_height = height;
    return true;
failed:
    psp_gu_texture_create_failures++;
    psp_gu_texture_last_failure_stage = 1;
    snprintf(psp_gu_texture_last_error, sizeof(psp_gu_texture_last_error), "native texture allocation failed (%dx%d)", width, height);
    return false;
}

static const uint16_t *psp_gu_get_palette(const s32_video_gu_frame *frame,
                                           const s32_video_gu_surface *surface,
                                           unsigned slot)
{
    psp_gu_palette_cache *cache;
    const int ro = (int8_t)surface->offsets[0];
    const int go = (int8_t)surface->offsets[1];
    const int bo = (int8_t)surface->offsets[2];
    if (slot >= PSP_GU_PALETTE_CACHE_COUNT)
        return NULL;
    cache = &psp_gu_palettes[slot];
    /* Sprite groups share the global sprite palette generation. Ordinary layers
       carry their own dependency generation, so an unrelated palette animation
       does not rebuild their 16K lookup table. */
    const uint32_t palette_epoch = surface->palette_epoch;
    /* Match the runtime's source-domain LUT sizing: a text layer only produces
       11-bit pixels, tile/backdrop layers 13-bit pixels, bitmap 14-bit pixels,
       and sprites are bounded by the board's selected sprite pen mask. */
    const unsigned pixel_count = surface->is_sprite ? (unsigned)frame->sprite_bits + 1u :
        (surface->index == 5u ? 0x4000u : (surface->index == 0u ? 0x0800u : 0x2000u));
    if (cache->capacity < pixel_count)
    {
        uint16_t *colors = (uint16_t *)SDL_realloc(cache->colors,
            (size_t)pixel_count * sizeof(*colors));
        if (!colors)
        {
            cache->valid = false;
            return NULL;
        }
        cache->colors = colors;
        cache->capacity = (uint16_t)pixel_count;
    }
    if (!cache->valid || cache->epoch != palette_epoch ||
        cache->palette_base != surface->palette_base || cache->pixel_count != pixel_count ||
        cache->shift != surface->shift ||
        cache->offsets[0] != ro || cache->offsets[1] != go || cache->offsets[2] != bo)
    {
        for (unsigned pixel = 0; pixel < pixel_count; pixel++)
        {
            const unsigned index = (surface->palette_base +
                (((pixel >> surface->shift) & 0xfff0u) + (pixel & 0x0fu))) & 0x3fffu;
            const uint16_t color = frame->palette[index];
            const int red = psp_gu_clamp5((color & 31) + ro);
            const int green = psp_gu_clamp5(((color >> 5) & 31) + go);
            const int blue = psp_gu_clamp5(((color >> 10) & 31) + bo);
            cache->colors[pixel] = (uint16_t)(0x8000u | red | (green << 5) | (blue << 10));
        }
        cache->epoch = palette_epoch;
        cache->palette_base = surface->palette_base;
        cache->pixel_count = (uint16_t)pixel_count;
        cache->shift = surface->shift;
        cache->offsets[0] = (int8_t)ro;
        cache->offsets[1] = (int8_t)go;
        cache->offsets[2] = (int8_t)bo;
        /* Zero is transparent for every ordinary tile/text/bitmap layer. Put
           that semantic in the LUT itself so the upload loop has no per-pixel
           zero branch. The backdrop is deliberately opaque and keeps entry 0. */
        if (!surface->is_sprite && surface->index != 7u)
            cache->colors[0] = 0;
        cache->valid = true;
    }
    return cache->colors;
}

static uint64_t psp_gu_texture_lock_failures;
static uint64_t psp_gu_texture_bad_pitch_failures;

static bool psp_gu_lock_texture(psp_gu_texture *target, uint16_t **pixels, int *pitch_pixels)
{
    if (!target || !target->pixels || !pixels || !pitch_pixels)
        return false;
    psp_gu_complete_pending();   /* the GE may still be reading this texture */
    *pixels = target->pixels;
    *pitch_pixels = target->storage_width;
    return true;
}

static void psp_gu_unlock_texture(psp_gu_texture *target)
{
    if (target && target->pixels && target->bytes)
    {
        if (target->dirty_tracking)
        {
            int y = 0;
            while (y < target->storage_height)
            {
                if (target->dirty_left[y] == UINT16_MAX)
                {
                    y++;
                    continue;
                }
                const int first_y = y;
                int last_y = y;
                int left = target->dirty_left[y];
                int right = target->dirty_right[y];
                /* Coalesce up to eight adjacent dirty rows into one cache operation.
                   The small padding between row spans is cheaper than hundreds of
                   individual cache-maintenance calls on the PSP. */
                while (last_y + 1 < target->storage_height && last_y - first_y < 7 &&
                       target->dirty_left[last_y + 1] != UINT16_MAX)
                {
                    last_y++;
                    if (target->dirty_left[last_y] < left) left = target->dirty_left[last_y];
                    if (target->dirty_right[last_y] > right) right = target->dirty_right[last_y];
                }
                size_t begin = ((size_t)first_y * target->storage_width + (unsigned)left) * 2u;
                size_t end = ((size_t)last_y * target->storage_width + (unsigned)right + 1u) * 2u;
                begin &= ~(size_t)63u;
                end = (end + 63u) & ~(size_t)63u;
                if (end > target->bytes) end = target->bytes;
                if (end > begin)
                {
                    sceKernelDcacheWritebackRange((uint8_t *)target->pixels + begin,
                                                  (unsigned int)(end - begin));
                    psp_gu_texture_writeback_bytes += end - begin;
                    psp_gu_texture_writeback_calls++;
                }
                for (int row = first_y; row <= last_y; row++)
                    target->dirty_left[row] = target->dirty_right[row] = UINT16_MAX;
                y = last_y + 1;
            }
        }
        else
        {
            /* Conservative fallback for an untracked writer. */
            sceKernelDcacheWritebackRange(target->pixels, (unsigned int)target->bytes);
            psp_gu_texture_writeback_bytes += target->bytes;
            psp_gu_texture_writeback_calls++;
        }
        target->dirty = true;
    }
}

/* Store raw indexed layer rows separately from the GE output textures. A palette
   animation can then recolor cached rows without rerunning tilemap/text rasterizers. */
static uint16_t *psp_gu_layer_raw_buffers[PSP_GU_LAYER_TEXTURE_COUNT];
static bool psp_gu_direct_layers_locked[PSP_GU_LAYER_TEXTURE_COUNT];
static uint64_t psp_gu_direct_layer_locks, psp_gu_direct_layer_lock_failures;
static uint64_t psp_gu_direct_layer_texture_locks, psp_gu_layer_upload_locks;
static uint64_t psp_gu_layer_upload_texture_locks;
static uint64_t psp_gu_layer_create_failures, psp_gu_layer_lock_failures, psp_gu_layer_pitch_failures;
static int psp_gu_layer_last_failed_index = -1;
static int psp_gu_layer_last_failure_stage; /* 1=raw allocation */
static bool psp_gu_layer_targets_lock(uint16_t *pixels[8], int strides[8],
                                      uint32_t layer_mask, void *userdata)
{
    uint16_t *pending[PSP_GU_LAYER_TEXTURE_COUNT] = { 0 };
    (void)userdata;
    for (int i = 0; i < 8; i++)
    {
        pixels[i] = NULL;
        strides[i] = 0;
    }
    memset(psp_gu_direct_layers_locked, 0, sizeof(psp_gu_direct_layers_locked));
    for (int layer = 0; layer < PSP_GU_LAYER_TEXTURE_COUNT; layer++)
    {
        if (!(layer_mask & (1u << layer)) || psp_gu_layer_raw_buffers[layer])
            continue;
        pending[layer] = (uint16_t *)SDL_malloc((size_t)S32_VIDEO_MAX_WIDTH *
            S32_VIDEO_HEIGHT * sizeof(uint16_t));
        if (!pending[layer])
        {
            psp_gu_layer_create_failures++;
            psp_gu_layer_last_failed_index = layer;
            psp_gu_layer_last_failure_stage = 1;
            for (int i = 0; i < PSP_GU_LAYER_TEXTURE_COUNT; i++) SDL_free(pending[i]);
            psp_gu_direct_layer_lock_failures++;
            return false;
        }
    }
    for (int layer = 0; layer < PSP_GU_LAYER_TEXTURE_COUNT; layer++)
    {
        if (pending[layer]) psp_gu_layer_raw_buffers[layer] = pending[layer];
        if (!(layer_mask & (1u << layer))) continue;
        psp_gu_direct_layers_locked[layer] = true;
        pixels[layer] = psp_gu_layer_raw_buffers[layer];
        strides[layer] = S32_VIDEO_MAX_WIDTH;
    }
    psp_gu_direct_layer_locks++;
    return true;
}
static void psp_gu_layer_targets_unlock(void *userdata)
{
    (void)userdata;
    memset(psp_gu_direct_layers_locked, 0, sizeof(psp_gu_direct_layers_locked));
}
static void psp_gu_release_layer_raw_buffers(void)
{
    for (int layer = 0; layer < PSP_GU_LAYER_TEXTURE_COUNT; layer++)
    {
        SDL_free(psp_gu_layer_raw_buffers[layer]);
        psp_gu_layer_raw_buffers[layer] = NULL;
    }
}
static void psp_gu_release_native_textures(void)
{
    for (int i = 0; i < PSP_GU_LAYER_TEXTURE_COUNT; i++)
        psp_gu_destroy_texture(&psp_gu_layer_textures[i]);
    for (int i = 0; i < PSP_GU_SPRITE_ATLAS_COUNT; i++)
    {
        psp_gu_destroy_texture(&psp_gu_sprite_atlases[i]);
        psp_gu_destroy_texture(&psp_gu_shadow_atlases[i]);
    }
    for (int i = 0; i < PSP_GU_PALETTE_CACHE_COUNT; i++)
    {
        SDL_free(psp_gu_palettes[i].colors);
        memset(&psp_gu_palettes[i], 0, sizeof(psp_gu_palettes[i]));
    }
    memset(psp_gu_layers, 0, sizeof(psp_gu_layers));
    memset(psp_gu_sprite_atlas_cleared, 0, sizeof(psp_gu_sprite_atlas_cleared));
    memset(psp_gu_shadow_atlas_cleared, 0, sizeof(psp_gu_shadow_atlas_cleared));
    psp_gu_last_compose_key_valid = false;
    psp_gu_sprite_snapshot_valid = false;
}

static bool psp_gu_layer_needs_upload(const s32_video_gu_frame *frame,
                                     const s32_video_gu_surface *surface)
{
    const int index = surface->index;
    const psp_gu_layer_cache *cache;
    if (index < 0 || index >= PSP_GU_LAYER_TEXTURE_COUNT) return false;
    cache = &psp_gu_layers[index];
    return !cache->key_valid || !cache->texture_valid ||
        cache->texture != psp_gu_layer_textures[index] ||
        cache->epoch != surface->palette_epoch ||
        cache->content_epoch != surface->content_epoch ||
        cache->palette_base != surface->palette_base || cache->shift != surface->shift ||
        cache->offsets[0] != (int8_t)surface->offsets[0] ||
        cache->offsets[1] != (int8_t)surface->offsets[1] ||
        cache->offsets[2] != (int8_t)surface->offsets[2] ||
        cache->width != frame->width || cache->left != frame->left ||
        cache->right != frame->right || cache->top != frame->top ||
        cache->bottom != frame->bottom;
}

static bool psp_gu_upload_layer_locked(const s32_video_gu_frame *frame,
                                       const s32_video_gu_surface *surface,
                                       uint16_t *atlas, int pitch)
{
    psp_gu_layer_cache *cache;
    const uint16_t *lut;
    const int height = S32_VIDEO_HEIGHT;
    const bool backdrop = surface->index == 7;
    const int index = surface->index;
    bool key_changed;
    bool content_changed;
    if (index >= PSP_GU_LAYER_TEXTURE_COUNT || !surface->pixels || !atlas ||
        pitch < S32_VIDEO_MAX_WIDTH)
        return false;
    cache = &psp_gu_layers[index];
    key_changed = !cache->key_valid || cache->texture != psp_gu_layer_textures[index] ||
        cache->epoch != surface->palette_epoch ||
        cache->palette_base != surface->palette_base || cache->shift != surface->shift ||
        cache->offsets[0] != (int8_t)surface->offsets[0] ||
        cache->offsets[1] != (int8_t)surface->offsets[1] ||
        cache->offsets[2] != (int8_t)surface->offsets[2] ||
        cache->width != frame->width || cache->left != frame->left ||
        cache->right != frame->right || cache->top != frame->top || cache->bottom != frame->bottom;
    content_changed = !cache->texture_valid || cache->content_epoch != surface->content_epoch;
    if (!key_changed && !content_changed)
        return true;
    lut = psp_gu_get_palette(frame, surface, (unsigned)index);
    if (!lut) return false;

    /* A palette/geometry change invalidates padded regions as well. A content-only
       update leaves the already-transparent area outside the viewport untouched. */
    if (key_changed || !cache->texture_valid)
    {
        for (int y = 0; y < height; y++)
            memset(atlas + (size_t)y * pitch, 0, (size_t)pitch * sizeof(*atlas));
        memset(cache->row_empty, 1, sizeof(cache->row_empty));
    }

    for (int y = frame->top; y <= frame->bottom; y++)
    {
        if (!key_changed && surface->dirty_rows && !surface->dirty_rows[y])
        {
            psp_gu_layer_rows_skipped++;
            continue;
        }
        uint16_t *out = atlas + (size_t)y * pitch;
        const uint16_t *in = surface->pixels + (size_t)y * frame->stride + frame->left;
        const int count = frame->right - frame->left + 1;
        if (!backdrop)
        {
            /* A row with no pixel stays transparent: when the texture's row already is, nothing is converted,
               written or flushed; when it just became so, it is cleared once. */
            unsigned any = 0;
            uint32_t row_hash = 2166136261u;
            int x = 0;

            /* Most rows of most layers are empty: find that out with plain ORs (two pixels per load), and only hash
               a row that has something in it. */
            if ((((uintptr_t)in) & 3u) == 0)
            {
                const uint32_t *wide = (const uint32_t *)(const void *)in;
                const int words = count >> 1;
                uint32_t acc = 0;
                int w = 0;

                for (; w + 3 < words; w += 4)
                    acc |= wide[w] | wide[w + 1] | wide[w + 2] | wide[w + 3];
                for (; w < words; w++)
                    acc |= wide[w];
                if (count & 1)
                    acc |= in[count - 1];
                any = (acc | (acc >> 16)) & 0x1fffu;
            }
            else
            {
                unsigned acc = 0;

                for (; x < count; x++)
                    acc |= in[x];
                any = acc & 0x1fffu;
                x = 0;
            }
            if (any != 0)
            {
                for (; x + 3 < count; x += 4)
                {
                    const unsigned a = in[x] & 0x1fffu, b = in[x + 1] & 0x1fffu, c = in[x + 2] & 0x1fffu, d = in[x + 3] & 0x1fffu;

                    row_hash = (row_hash ^ a) * 16777619u;
                    row_hash = (row_hash ^ b) * 16777619u;
                    row_hash = (row_hash ^ c) * 16777619u;
                    row_hash = (row_hash ^ d) * 16777619u;
                }
                for (; x < count; x++)
                    row_hash = (row_hash ^ (in[x] & 0x1fffu)) * 16777619u;
            }
            if (any != 0)
            {
                /* an unchanged row (same palette, same indices as the one the texture holds) is neither converted nor flushed */
                if (!key_changed && !cache->row_empty[y] && cache->row_hash[y] == row_hash)
                {
                    psp_gu_layer_rows_skipped++;
                    psp_gu_layer_rows_hash_skipped[index]++;
                    continue;
                }
                cache->row_hash[y] = row_hash;
                psp_gu_layer_rows_converted[index]++;
            }
            if (any == 0)
            {
                if (!key_changed && cache->row_empty[y])
                {
                    psp_gu_layer_rows_skipped++;
                    psp_gu_layer_rows_empty_skipped[index]++;
                    continue;
                }
                memset(out + frame->left, 0, (size_t)count * sizeof(*out));
                cache->row_empty[y] = 1;
                psp_gu_texture_mark_dirty_rect(psp_gu_layer_textures[index],
                    key_changed ? 0 : frame->left, y,
                    key_changed ? pitch - 1 : frame->right, y);
                psp_gu_layer_rows_uploaded++;
                continue;
            }
        }
        if (backdrop)
        {
            /* A backdrop row is one colour: when this row already holds that pen (and the palette key did not
               change, which refills everything), it is neither rewritten nor flushed. */
            const unsigned pen = in[0] & 0x3fffu;

            if (!key_changed && !cache->row_empty[y] && cache->row_hash[y] == pen)
            {
                psp_gu_layer_rows_skipped++;
                continue;
            }
            cache->row_hash[y] = pen;
        }
        cache->row_empty[y] = 0;
        if (backdrop)
        {
            const uint16_t color = lut[in[0] & 0x3fffu];
            for (int x = 0; x < count; x++) out[frame->left + x] = color;
        }
        else
        {
            /* The palette cache reserves LUT[0] as transparent for these
               indexed layers. Unroll four pixels and avoid the old raw!=0
               branch in the inner loop. */
            int x = 0;
            for (; x + 3 < count; x += 4)
            {
                out[frame->left + x + 0] = lut[in[x + 0] & 0x1fffu];
                out[frame->left + x + 1] = lut[in[x + 1] & 0x1fffu];
                out[frame->left + x + 2] = lut[in[x + 2] & 0x1fffu];
                out[frame->left + x + 3] = lut[in[x + 3] & 0x1fffu];
            }
            for (; x < count; x++)
                out[frame->left + x] = lut[in[x] & 0x1fffu];
        }
        if (key_changed)
        {
            memset(out, 0, (size_t)frame->left * sizeof(*out));
            memset(out + frame->right + 1, 0,
                (size_t)(pitch - frame->right - 1) * sizeof(*out));
        }
        psp_gu_texture_mark_dirty_rect(psp_gu_layer_textures[index],
            key_changed ? 0 : frame->left, y,
            key_changed ? pitch - 1 : frame->right, y);
        psp_gu_layer_rows_uploaded++;
    }
    cache->band_top = frame->top;
    cache->band_bottom = frame->bottom;
    if (!backdrop)
    {
        while (cache->band_top <= cache->band_bottom && cache->row_empty[cache->band_top])
            cache->band_top++;
        while (cache->band_bottom >= cache->band_top && cache->row_empty[cache->band_bottom])
            cache->band_bottom--;
    }
    cache->epoch = surface->palette_epoch;
    cache->content_epoch = surface->content_epoch;
    cache->palette_base = surface->palette_base;
    cache->shift = surface->shift;
    cache->offsets[0] = (int8_t)surface->offsets[0];
    cache->offsets[1] = (int8_t)surface->offsets[1];
    cache->offsets[2] = (int8_t)surface->offsets[2];
    cache->width = frame->width;
    cache->left = frame->left;
    cache->right = frame->right;
    cache->top = frame->top;
    cache->bottom = frame->bottom;
    cache->key_valid = true;
    cache->texture = psp_gu_layer_textures[index];
    cache->texture_valid = true;
    return true;
}

static bool psp_gu_upload_layers(const s32_video_gu_frame *frame)
{
    uint16_t *layers[PSP_GU_LAYER_TEXTURE_COUNT] = { 0 };
    int pitches[PSP_GU_LAYER_TEXTURE_COUNT] = { 0 };
    bool locked[PSP_GU_LAYER_TEXTURE_COUNT] = { false };
    bool any_upload = false;
    if (frame->layers_precolored)
        return true; /* already final-color pixels (legacy direct target path) */

    /* Don't touch a native texture when neither raw pixels nor its palette changed.
       Palette animation recolors retained indexed rows without rerasterizing the layer. */
    for (int i = 0; i < frame->surface_count; i++)
    {
        const s32_video_gu_surface *surface = &frame->surfaces[i];
        const int layer = surface->index;
        if (surface->is_sprite || surface->tile_layer) continue;   /* (a tile layer has no pixels to upload) */
        if (layer < 0 || layer >= PSP_GU_LAYER_TEXTURE_COUNT) goto failed;
        if (!psp_gu_layer_needs_upload(frame, surface))
        {
            psp_gu_layer_rows_skipped += (uint64_t)(frame->bottom - frame->top + 1);
            continue;
        }
        if (!psp_gu_ensure_texture(&psp_gu_layer_textures[layer], S32_VIDEO_MAX_WIDTH,
                                   S32_VIDEO_HEIGHT, NULL, NULL) ||
            !psp_gu_lock_texture(psp_gu_layer_textures[layer], &layers[layer], &pitches[layer]) ||
            pitches[layer] < S32_VIDEO_MAX_WIDTH)
        {
            if (layers[layer]) psp_gu_unlock_texture(psp_gu_layer_textures[layer]);
            goto failed;
        }
        locked[layer] = true;
        any_upload = true;
        psp_gu_layer_upload_texture_locks++;
    }
    for (int i = 0; i < frame->surface_count; i++)
    {
        const s32_video_gu_surface *surface = &frame->surfaces[i];
        if (!surface->is_sprite && !surface->tile_layer && locked[surface->index])
        {
            const uint64_t layer_started = SDL_GetPerformanceCounter();
            const bool layer_ok = psp_gu_upload_layer_locked(frame, surface, layers[surface->index], pitches[surface->index]);

            psp_gu_layer_index_ticks[surface->index & 7] += SDL_GetPerformanceCounter() - layer_started;
            psp_gu_layer_index_uploads[surface->index & 7]++;
            if (!layer_ok)
                goto failed;
        }
    }
    for (int layer = 0; layer < PSP_GU_LAYER_TEXTURE_COUNT; layer++)
        if (locked[layer]) psp_gu_unlock_texture(psp_gu_layer_textures[layer]);
    if (any_upload) psp_gu_layer_upload_locks++;
    return true;
failed:
    for (int layer = 0; layer < PSP_GU_LAYER_TEXTURE_COUNT; layer++)
        if (locked[layer]) psp_gu_unlock_texture(psp_gu_layer_textures[layer]);
    return false;
}

enum {
    PSP_GU_SPRITE_FAIL_NONE = 0,
    PSP_GU_SPRITE_FAIL_POSITION_ALLOC,
    PSP_GU_SPRITE_FAIL_POSITION_CAPACITY,
    PSP_GU_SPRITE_FAIL_SPRITE_TEXTURE,
    PSP_GU_SPRITE_FAIL_SPRITE_LOCK,
    PSP_GU_SPRITE_FAIL_SHADOW_TEXTURE,
    PSP_GU_SPRITE_FAIL_SHADOW_LOCK,
    PSP_GU_SPRITE_FAIL_PALETTE,
    PSP_GU_SPRITE_FAIL_GROUP,
    PSP_GU_SPRITE_FAIL_COUNT
};

static const char *const psp_gu_sprite_failure_names[PSP_GU_SPRITE_FAIL_COUNT] = {
    "none", "position allocation", "position capacity", "sprite texture",
    "sprite lock", "shadow texture", "shadow lock", "palette", "group"
};

static void psp_gu_sprite_prepare_failed(int reason)
{
    if (reason < 1 || reason >= PSP_GU_SPRITE_FAIL_COUNT)
        reason = PSP_GU_SPRITE_FAIL_POSITION_CAPACITY;
    psp_gu_sprite_prepare_failures[reason]++;
    psp_gu_sprite_prepare_last_failure = reason;
}

static bool psp_gu_lock_sprite_atlas(unsigned pair, uint16_t **pixels, int *pitch)
{
    psp_gu_sprite_prepare_last_pair = (int)pair;
    if (pair >= PSP_GU_SPRITE_ATLAS_COUNT)
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_GROUP);
        return false;
    }
    if (!psp_gu_ensure_texture(&psp_gu_sprite_atlases[pair], S32_VIDEO_MAX_WIDTH,
                               S32_VIDEO_HEIGHT * 2, NULL, NULL))
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_SPRITE_TEXTURE);
        return false;
    }
    if (!psp_gu_lock_texture(psp_gu_sprite_atlases[pair], pixels, pitch))
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_SPRITE_LOCK);
        return false;
    }
    if (*pitch < S32_VIDEO_MAX_WIDTH)
    {
        psp_gu_unlock_texture(psp_gu_sprite_atlases[pair]);
        *pixels = NULL;
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_SPRITE_LOCK);
        return false;
    }
    if (!psp_gu_sprite_atlas_cleared[pair])
    {
        for (int y = 0; y < S32_VIDEO_HEIGHT * 2; y++)
            memset(*pixels + (size_t)y * *pitch, 0, (size_t)*pitch * sizeof(**pixels));
        psp_gu_texture_mark_dirty_rect(psp_gu_sprite_atlases[pair], 0, 0, *pitch - 1,
                                       S32_VIDEO_HEIGHT * 2 - 1);
        psp_gu_sprite_atlas_cleared[pair] = true;
    }
    return true;
}

static bool psp_gu_lock_shadow_atlas(unsigned pair, uint16_t **pixels, int *pitch)
{
    psp_gu_sprite_prepare_last_pair = (int)pair;
    if (pair >= PSP_GU_SPRITE_ATLAS_COUNT)
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_GROUP);
        return false;
    }
    if (!psp_gu_ensure_texture(&psp_gu_shadow_atlases[pair], S32_VIDEO_MAX_WIDTH,
                               S32_VIDEO_HEIGHT * 2, NULL, NULL))
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_SHADOW_TEXTURE);
        return false;
    }
    if (!psp_gu_lock_texture(psp_gu_shadow_atlases[pair], pixels, pitch))
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_SHADOW_LOCK);
        return false;
    }
    if (*pitch < S32_VIDEO_MAX_WIDTH)
    {
        psp_gu_unlock_texture(psp_gu_shadow_atlases[pair]);
        *pixels = NULL;
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_SHADOW_LOCK);
        return false;
    }
    if (!psp_gu_shadow_atlas_cleared[pair])
    {
        for (int y = 0; y < S32_VIDEO_HEIGHT * 2; y++)
            memset(*pixels + (size_t)y * *pitch, 0, (size_t)*pitch * sizeof(**pixels));
        psp_gu_texture_mark_dirty_rect(psp_gu_shadow_atlases[pair], 0, 0, *pitch - 1,
                                       S32_VIDEO_HEIGHT * 2 - 1);
        psp_gu_shadow_atlas_cleared[pair] = true;
    }
    return true;
}

static void psp_gu_prepare_sprite_group_lut(const s32_video_gu_frame *frame)
{
    const unsigned shift = frame->sprite_group_shift;
    const unsigned mask = frame->sprite_group_mask;
    if (psp_gu_sprite_group_lut_valid &&
        psp_gu_sprite_group_lut_shift == shift && psp_gu_sprite_group_lut_mask == mask)
        return;

    for (unsigned high = 0; high < 256u; high++)
        psp_gu_sprite_group_lut[high] = (uint8_t)(((high << 8) >> shift) & mask);
    psp_gu_sprite_group_lut_shift = (uint8_t)shift;
    psp_gu_sprite_group_lut_mask = (uint8_t)mask;
    psp_gu_sprite_group_lut_valid = true;
}

/* One-byte decode: 0=transparent, 0x10|group=opaque,
   0x20|group=shadow, 0x30=invalid. This predecodes group and shadow tests
   for the entire 16-bit sprite token domain using only 64 KiB of RAM. It is
   independent of palettes, so palette animation does not rebuild the table. */
static bool psp_gu_prepare_sprite_pixel_map(const s32_video_gu_frame *frame,
    uint16_t active_groups)
{
    psp_gu_sprite_decode_key key;
    memset(&key, 0, sizeof(key));
    key.sprite_bits = frame->sprite_bits;
    key.shadow_mask = frame->shadow_mask;
    key.shadow_pen = frame->shadow_pen;
    key.active_groups = active_groups;
    key.group_shift = frame->sprite_group_shift;
    key.group_mask = frame->sprite_group_mask;
    if (psp_gu_sprite_pixel_map_valid &&
        memcmp(&key, &psp_gu_sprite_pixel_map_key, sizeof(key)) == 0)
    {
        psp_gu_sprite_pixel_map_hits++;
        return true;
    }

    for (unsigned token = 0; token < 65536u; token++)
    {
        if (token == 0xffffu)
        {
            psp_gu_sprite_pixel_map[token] = 0;
            continue;
        }
        const unsigned group = frame->sprite_group_shift >= 8 ?
            psp_gu_sprite_group_lut[token >> 8] :
            ((token >> frame->sprite_group_shift) & frame->sprite_group_mask);
        if (group >= 16)
        {
            psp_gu_sprite_pixel_map[token] = 0x30u;
            continue;
        }
        if (!(active_groups & (1u << group)))
        {
            psp_gu_sprite_pixel_map[token] = 0;
            continue;
        }
        const bool shadow = (((~token) & frame->shadow_mask) != 0) ||
            ((token & 0x7fffu) != 0x7fffu &&
             (token & frame->shadow_pen) == frame->shadow_pen);
        psp_gu_sprite_pixel_map[token] = (uint8_t)((shadow ? 0x20u : 0x10u) | group);
    }
    psp_gu_sprite_pixel_map_key = key;
    psp_gu_sprite_pixel_map_valid = true;
    psp_gu_sprite_pixel_map_builds++;
    return true;
}

static inline bool psp_gu_sprite_span_empty(const psp_gu_sprite_span *span)
{
    return span->left == UINT16_MAX && span->right == UINT16_MAX;
}

static inline bool psp_gu_sprite_span_valid(const psp_gu_sprite_span *span)
{
    if (psp_gu_sprite_span_empty(span))
        return true;
    return span->left < S32_VIDEO_MAX_WIDTH && span->right < S32_VIDEO_MAX_WIDTH &&
        span->left <= span->right;
}

static inline void psp_gu_sprite_box_add(psp_gu_sprite_box *box, unsigned left,
                                         unsigned right, int y)
{
    if (!box->used)
    {
        box->used = true;
        box->left = (int)left;
        box->right = (int)right;
        box->top = box->bottom = y;
        return;
    }
    if ((int)left < box->left) box->left = (int)left;
    if ((int)right > box->right) box->right = (int)right;
    if (y < box->top) box->top = y;
    if (y > box->bottom) box->bottom = y;
}

static void psp_gu_snapshot_sprite_row(uint16_t *snapshot, const uint16_t *source_row,
                                       int source_left, int source_right)
{
    memcpy(snapshot + source_left, source_row + source_left,
           (size_t)(source_right - source_left + 1) * sizeof(*snapshot));
}

static inline void psp_gu_sprite_dirty_span_add(uint16_t *left, uint16_t *right,
                                                   unsigned x)
{
    /* sentinels (left UINT16_MAX, right 0) make plain min/max correct for the first pixel too */
    const uint16_t ux = (uint16_t)x;
    const uint16_t l = *left, r = *right;
    *left = ux < l ? ux : l;
    *right = ux > r ? ux : r;
}

/* Classify a sprite token without the 64 KiB pixel map: that table is read at random for every changed pixel, and the
   PSP's 16 KB data cache turns each read into a main-memory access. The same result, computed in registers
   (the group comes from a shift/mask or the 256-byte group table). Returns kind << 4 | group, as the map did. */
typedef struct psp_gu_classify_params
{
    unsigned shift, mask, shadow_mask, shadow_pen, active;
} psp_gu_classify_params;

static inline __attribute__((always_inline)) unsigned psp_gu_classify_token(unsigned token,
    const psp_gu_classify_params *p)
{
    if (token == 0xffffu)
        return 0u;
    const unsigned group = p->shift >= 8 ? psp_gu_sprite_group_lut[token >> 8] :
        ((token >> p->shift) & p->mask);
    if (group >= 16u)
        return 0x30u;
    if (!(p->active & (1u << group)))
        return 0u;
    const bool shadow = (((~token) & p->shadow_mask) != 0) ||
        ((token & 0x7fffu) != 0x7fffu && (token & p->shadow_pen) == p->shadow_pen);
    return (shadow ? 0x20u : 0x10u) | group;
}

static bool psp_gu_prepare_sprite_groups(const s32_video_gu_frame *frame,
                                        psp_gu_sprite_box boxes[16],
                                        psp_gu_sprite_box shadow_boxes[16])
{
    const int stride = frame->stride;
    uint16_t *atlases[PSP_GU_SPRITE_ATLAS_COUNT] = { 0 };
    uint16_t *shadow_atlases[PSP_GU_SPRITE_ATLAS_COUNT] = { 0 };
    int pitches[PSP_GU_SPRITE_ATLAS_COUNT] = { 0 };
    int shadow_pitches[PSP_GU_SPRITE_ATLAS_COUNT] = { 0 };
    bool locked[PSP_GU_SPRITE_ATLAS_COUNT] = { false };
    bool shadow_locked[PSP_GU_SPRITE_ATLAS_COUNT] = { false };
    const uint16_t *luts[16] = { 0 };
    const s32_video_gu_surface *sprite_surfaces[16] = { 0 };
    uint16_t row_left[S32_VIDEO_HEIGHT];
    uint16_t row_right[S32_VIDEO_HEIGHT];
    int row_source_y[S32_VIDEO_HEIGHT];
    bool row_unchanged[S32_VIDEO_HEIGHT] = { false };
    bool row_incremental[S32_VIDEO_HEIGHT] = { false };
    uint16_t row_group_left[16], row_group_right[16];
    uint16_t row_shadow_left[16], row_shadow_right[16];
    uint16_t row_group_dirty_left[16], row_group_dirty_right[16];
    uint16_t row_shadow_dirty_left[16], row_shadow_dirty_right[16];
    bool row_group_dirty[16], row_shadow_dirty[16];
    uint16_t *row_atlas[16], *row_shadow_atlas[16];
    psp_gu_sprite_snapshot_key current_key;
    uint32_t next_count = 0;
    uint32_t shadow_count = 0;
    uint32_t reused_tokens = 0;
    unsigned lock_count = 0;
    unsigned shadow_lock_count = 0;
    memset(boxes, 0, sizeof(psp_gu_sprite_box) * 16);
    memset(shadow_boxes, 0, sizeof(psp_gu_sprite_box) * 16);
    psp_gu_sprite_prepare_last_failure = PSP_GU_SPRITE_FAIL_NONE;
    psp_gu_sprite_rows_unchanged = false;
    psp_gu_prepare_sprite_group_lut(frame);

    /* Map mixer groups to their palette/priority records before touching the source. */
    for (int i = 0; i < frame->surface_count; i++)
        if (frame->surfaces[i].is_sprite && frame->surfaces[i].index < 16)
            sprite_surfaces[frame->surfaces[i].index] = &frame->surfaces[i];

    memset(&current_key, 0, sizeof(current_key));
    current_key.palette = frame->palette;
    current_key.width = frame->width;
    current_key.stride = frame->stride;
    current_key.left = frame->left;
    current_key.right = frame->right;
    current_key.top = frame->top;
    current_key.bottom = frame->bottom;
    current_key.sprite_bits = frame->sprite_bits;
    current_key.shadow_mask = frame->shadow_mask;
    current_key.shadow_pen = frame->shadow_pen;
    current_key.group_shift = frame->sprite_group_shift;
    current_key.group_mask = frame->sprite_group_mask;
    current_key.flips = frame->sprite_flips;
    for (unsigned group = 0; group < 16; group++)
        if (sprite_surfaces[group])
        {
            const s32_video_gu_surface *surface = sprite_surfaces[group];
            current_key.active_groups |= (uint16_t)(1u << group);
            current_key.palette_epoch[group] = surface->palette_epoch;
            current_key.palette_base[group] = surface->palette_base;
            current_key.palette_shift[group] = surface->shift;
            current_key.offsets[group][0] = (int8_t)surface->offsets[0];
            current_key.offsets[group][1] = (int8_t)surface->offsets[1];
            current_key.offsets[group][2] = (int8_t)surface->offsets[2];
        }
    const bool snapshot_key_matches = psp_gu_sprite_snapshot_valid &&
        memcmp(&current_key, &psp_gu_sprite_snapshot_key_cached, sizeof(current_key)) == 0;
    if (!psp_gu_prepare_sprite_pixel_map(frame, current_key.active_groups))
    {
        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_GROUP);
        goto failed;
    }

    const psp_gu_classify_params classify = {
        frame->sprite_group_shift, frame->sprite_group_mask, frame->shadow_mask,
        frame->shadow_pen, current_key.active_groups };
    if (!psp_gu_sprite_spans_initialized)
    {
        memset(psp_gu_previous_sprite_spans, 0xff, sizeof(psp_gu_previous_sprite_spans));
        memset(psp_gu_previous_shadow_spans, 0xff, sizeof(psp_gu_previous_shadow_spans));
        psp_gu_sprite_spans_initialized = true;
    }

    /* Work out the current output-row source spans first. A row can be reused when
       its bounds and raw pixels are unchanged and none of the mixer/palette keys
       that affect its atlas encoding have moved. */
    for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
    {
        int sy = -1;
        int x_first = 0;
        int x_last = -1;
        if (y >= frame->top && y <= frame->bottom)
        {
            sy = (frame->sprite_flips & 2) ? frame->bottom - (y - frame->top) : y;
            if (!frame->sprite_rows || frame->sprite_rows[sy])
            {
                x_first = frame->left;
                x_last = frame->right;
                if (frame->sprite_left && frame->sprite_right)
                {
                    const uint16_t source_left = frame->sprite_left[sy];
                    const uint16_t source_right = frame->sprite_right[sy];
                    if (source_left == UINT16_MAX)
                        x_last = -1;
                    else if (frame->sprite_flips & 1)
                    {
                        x_first = frame->left + (frame->right - source_right);
                        x_last = frame->left + (frame->right - source_left);
                    }
                    else
                    {
                        x_first = source_left;
                        x_last = source_right;
                    }
                    if (x_first < frame->left) x_first = frame->left;
                    if (x_last > frame->right) x_last = frame->right;
                    if (x_first > x_last) x_last = -1;
                }
            }
        }
        row_source_y[y] = sy;
        row_left[y] = x_last < x_first ? UINT16_MAX : (uint16_t)x_first;
        row_right[y] = x_last < x_first ? 0 : (uint16_t)x_last;

        const bool flip_x = (frame->sprite_flips & 1) != 0;
        const int source_left = row_left[y] == UINT16_MAX ? -1 :
            (flip_x ? frame->right - (row_right[y] - frame->left) : row_left[y]);
        const int source_right = row_left[y] == UINT16_MAX ? -1 :
            (flip_x ? frame->right - (row_left[y] - frame->left) : row_right[y]);
        const uint16_t snapshot_left = source_left < 0 ? UINT16_MAX : (uint16_t)source_left;
        const uint16_t snapshot_right = source_right < 0 ? 0 : (uint16_t)source_right;
        const bool snapshot_bounds_match = snapshot_key_matches &&
            snapshot_left == psp_gu_sprite_snapshot_left[y] &&
            snapshot_right == psp_gu_sprite_snapshot_right[y];
        row_incremental[y] = snapshot_bounds_match && snapshot_left != UINT16_MAX;
        if (snapshot_bounds_match)
        {
            if (snapshot_left == UINT16_MAX)
                row_unchanged[y] = true;
            else
            {
                const size_t bytes = (size_t)(source_right - source_left + 1) * sizeof(uint16_t);
                row_unchanged[y] = memcmp(psp_gu_sprite_snapshot[y] + source_left,
                    frame->sprites + (size_t)sy * stride + source_left, bytes) == 0;
            }
        }
        if (sy < 0 && !row_unchanged[y])
        {
            psp_gu_sprite_snapshot_left[y] = UINT16_MAX;
            psp_gu_sprite_snapshot_right[y] = 0;
        }
    }
    /* A retained span is part of the atlas clear contract. Do not let a corrupt
       or reversed extent reach the unsigned memset length below. Force that row
       through a full reconstruction; the clear pass will erase the entire atlas
       row for any malformed span before the new pixels are staged. */
    for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
    {
        for (unsigned group = 0; group < 16; group++)
        {
            if (!psp_gu_sprite_span_valid(&psp_gu_previous_sprite_spans[group][y]) ||
                !psp_gu_sprite_span_valid(&psp_gu_previous_shadow_spans[group][y]))
            {
                psp_gu_sprite_span_recoveries++;
                row_incremental[y] = false;
                row_unchanged[y] = false;
                break;
            }
        }
    }

    /* Every changed row is rebuilt densely (its old spans are cleared by the pass below, then one tight loop writes
       the whole row): the per-pixel compare/retain bookkeeping of incremental rows costs more than it saves. */
    for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
        if (!row_unchanged[y])
            row_incremental[y] = false;

    psp_gu_sprite_rows_unchanged = true;
    for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
        if (!row_unchanged[y])
        {
            psp_gu_sprite_rows_unchanged = false;
            break;
        }

    /* Preserve wholly unchanged rows. Rows with matching bounds and palette keys
       are cleared incrementally while scanning changed source tokens; rows whose
       keys or bounds changed retain the conservative full-span clear path. */
    for (unsigned group = 0; group < 16; group++)
    {
        const unsigned pair = group >> 1;
        const unsigned row = (group & 1u) * S32_VIDEO_HEIGHT;
        for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
        {
            psp_gu_sprite_span *previous = &psp_gu_previous_sprite_spans[group][y];
            psp_gu_sprite_span *previous_shadow = &psp_gu_previous_shadow_spans[group][y];
            if (row_unchanged[y] || row_incremental[y])
            {
                /* Same-key rows keep their prior occupied spans as conservative
                   bounds. Changed pixels are cleared individually below; retaining
                   the old extents lets identical source tokens bypass all further
                   group/shadow/palette work. Empty texels inside a retained span are
                   transparent, so a temporarily wider box is visually harmless. */
                if (previous->left != UINT16_MAX)
                {
                    if (!boxes[group].used)
                    {
                        boxes[group].used = true;
                        boxes[group].left = boxes[group].right = previous->left;
                        boxes[group].top = boxes[group].bottom = y;
                    }
                    if (previous->left < boxes[group].left) boxes[group].left = previous->left;
                    if (previous->right > boxes[group].right) boxes[group].right = previous->right;
                    if (y < boxes[group].top) boxes[group].top = y;
                    if (y > boxes[group].bottom) boxes[group].bottom = y;
                }
                if (previous_shadow->left != UINT16_MAX)
                {
                    if (!shadow_boxes[group].used)
                    {
                        shadow_boxes[group].used = true;
                        shadow_boxes[group].left = shadow_boxes[group].right = previous_shadow->left;
                        shadow_boxes[group].top = shadow_boxes[group].bottom = y;
                    }
                    if (previous_shadow->left < shadow_boxes[group].left) shadow_boxes[group].left = previous_shadow->left;
                    if (previous_shadow->right > shadow_boxes[group].right) shadow_boxes[group].right = previous_shadow->right;
                    if (y < shadow_boxes[group].top) shadow_boxes[group].top = y;
                    if (y > shadow_boxes[group].bottom) shadow_boxes[group].bottom = y;
                }
                continue;
            }
            if (!psp_gu_sprite_span_empty(previous))
            {
                if (!locked[pair])
                {
                    if (!psp_gu_lock_sprite_atlas(pair, &atlases[pair], &pitches[pair]))
                        goto failed;
                    locked[pair] = true;
                    lock_count++;
                }
                uint16_t *const atlas_row = atlases[pair] +
                    (size_t)(row + (unsigned)y) * pitches[pair];
                if (psp_gu_sprite_span_valid(previous))
                {
                    const unsigned width = (unsigned)previous->right - previous->left + 1u;
                    memset(atlas_row + previous->left, 0, (size_t)width * sizeof(uint16_t));
                    psp_gu_texture_mark_dirty_rect(psp_gu_sprite_atlases[pair],
                        previous->left, row + y, previous->right, row + y);
                    psp_gu_sprite_previous_clear_texels += width;
                }
                else
                {
                    memset(atlas_row, 0, (size_t)S32_VIDEO_MAX_WIDTH * sizeof(uint16_t));
                    psp_gu_texture_mark_dirty_rect(psp_gu_sprite_atlases[pair], 0, row + y,
                        S32_VIDEO_MAX_WIDTH - 1, row + y);
                    psp_gu_sprite_previous_clear_texels += S32_VIDEO_MAX_WIDTH;
                }
                previous->left = previous->right = UINT16_MAX;
            }
            if (!psp_gu_sprite_span_empty(previous_shadow))
            {
                if (!shadow_locked[pair])
                {
                    if (!psp_gu_lock_shadow_atlas(pair, &shadow_atlases[pair], &shadow_pitches[pair]))
                        goto failed;
                    shadow_locked[pair] = true;
                    shadow_lock_count++;
                }
                uint16_t *const shadow_row = shadow_atlases[pair] +
                    (size_t)(row + (unsigned)y) * shadow_pitches[pair];
                if (psp_gu_sprite_span_valid(previous_shadow))
                {
                    const unsigned width = (unsigned)previous_shadow->right - previous_shadow->left + 1u;
                    memset(shadow_row + previous_shadow->left, 0, (size_t)width * sizeof(uint16_t));
                    psp_gu_texture_mark_dirty_rect(psp_gu_shadow_atlases[pair],
                        previous_shadow->left, row + y, previous_shadow->right, row + y);
                    psp_gu_shadow_previous_clear_texels += width;
                }
                else
                {
                    memset(shadow_row, 0, (size_t)S32_VIDEO_MAX_WIDTH * sizeof(uint16_t));
                    psp_gu_texture_mark_dirty_rect(psp_gu_shadow_atlases[pair], 0, row + y,
                        S32_VIDEO_MAX_WIDTH - 1, row + y);
                    psp_gu_shadow_previous_clear_texels += S32_VIDEO_MAX_WIDTH;
                }
                previous_shadow->left = previous_shadow->right = UINT16_MAX;
            }
        }
    }

    /* Dense fast path set-up: every active group needs a known palette; lock the atlases the rows will write. */
    bool fast_ok = true;
    for (unsigned group = 0; group < 16; group++)
        if ((current_key.active_groups & (1u << group)) && !sprite_surfaces[group])
            fast_ok = false;
    if (fast_ok && !psp_gu_sprite_rows_unchanged)
    {
        for (unsigned group = 0; group < 16; group++)
        {
            if (!(current_key.active_groups & (1u << group)))
                continue;
            const unsigned pair = group >> 1;
            if (!locked[pair])
            {
                if (!psp_gu_lock_sprite_atlas(pair, &atlases[pair], &pitches[pair]))
                    goto failed;
                locked[pair] = true;
                lock_count++;
            }
            if (!luts[group])
            {
                luts[group] = psp_gu_get_palette(frame, sprite_surfaces[group], 8u + group);
                if (!luts[group])
                {
                    psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_PALETTE);
                    goto failed;
                }
            }
        }
    }

    /* One source framebuffer pass stages only changed tokens. Same-key rows keep
       their previous spans and identical source tokens exit before group/shadow
       classification; only changed tokens require clear/map/write work. */
    for (int y = frame->top; y <= frame->bottom; y++)
    {
        const int sy = row_source_y[y];
        const int x_first = row_left[y];
        const int x_last = row_right[y];
        if (!frame->sprite_rows || frame->sprite_rows[sy])
            psp_gu_sprite_scan_candidates += (uint64_t)(frame->right - frame->left + 1);
        if (row_unchanged[y])
        {
            if (x_last >= x_first) psp_gu_sprite_rows_reused++;
            continue;
        }
        if (x_last < x_first)
        {
            psp_gu_sprite_snapshot_left[y] = UINT16_MAX;
            psp_gu_sprite_snapshot_right[y] = 0;
            continue;
        }
        if (fast_ok)
        {
            const bool fflip = (frame->sprite_flips & 1) != 0;
            const uint16_t *const frow = frame->sprites + (size_t)sy * stride;
            const uint16_t *fsrc = frow + (fflip ? frame->right - (x_first - frame->left) : x_first);
            const int fstep = fflip ? -1 : 1;
            uint16_t *fdst[16];
            uint16_t gl[16], gr[16];
            const unsigned fshift = frame->sprite_group_shift, fmask = frame->sprite_group_mask;
            const unsigned fsmask = frame->shadow_mask, fspen = frame->shadow_pen;
            const unsigned fbits = frame->sprite_bits, factive = current_key.active_groups;
            const bool fuse_lut = fshift >= 8;
            bool fbail = false;
            uint32_t fopaque = 0;
            for (unsigned g = 0; g < 16; g++)
            {
                gl[g] = UINT16_MAX;
                gr[g] = 0;
                fdst[g] = NULL;
                if (factive & (1u << g))
                    fdst[g] = atlases[g >> 1] + (size_t)((g & 1u) * S32_VIDEO_HEIGHT + (unsigned)y) * pitches[g >> 1];
            }
            for (int x = x_first; x <= x_last; x++, fsrc += fstep)
            {
                const unsigned tok = *fsrc;
                if (tok == 0xffffu)
                    continue;
                const unsigned g = fuse_lut ? psp_gu_sprite_group_lut[tok >> 8] : ((tok >> fshift) & fmask);
                if (g >= 16u || ((~tok) & fsmask) != 0 ||
                    ((tok & 0x7fffu) != 0x7fffu && (tok & fspen) == fspen))
                {
                    fbail = true;    /* shadow or malformed token: the general path handles this row */
                    break;
                }
                if (!((factive >> g) & 1u))
                    continue;
                fdst[g][x] = luts[g][tok & fbits];
                {
                    const uint16_t ux = (uint16_t)x;
                    gl[g] = ux < gl[g] ? ux : gl[g];
                    gr[g] = ux > gr[g] ? ux : gr[g];
                }
                fopaque++;
            }
            if (fbail)
            {
                for (unsigned g = 0; g < 16; g++)
                    if (gl[g] != UINT16_MAX)
                        memset(fdst[g] + gl[g], 0, (size_t)(gr[g] - gl[g] + 1u) * sizeof(uint16_t));
            }
            else
            {
                for (unsigned g = 0; g < 16; g++)
                {
                    if (gl[g] == UINT16_MAX)
                        continue;
                    psp_gu_sprite_span *span = &psp_gu_previous_sprite_spans[g][y];
                    span->left = gl[g];
                    span->right = gr[g];
                    psp_gu_sprite_box_add(&boxes[g], gl[g], gr[g], y);
                    psp_gu_texture_mark_dirty_rect(psp_gu_sprite_atlases[g >> 1], gl[g],
                        (int)((g & 1u) * S32_VIDEO_HEIGHT) + y, gr[g], (int)((g & 1u) * S32_VIDEO_HEIGHT) + y);
                }
                next_count += fopaque;
                {
                    const int sl = fflip ? frame->right - (x_last - frame->left) : x_first;
                    const int sr = fflip ? frame->right - (x_first - frame->left) : x_last;
                    psp_gu_snapshot_sprite_row(psp_gu_sprite_snapshot[y], frow, sl, sr);
                    psp_gu_sprite_snapshot_left[y] = (uint16_t)sl;
                    psp_gu_sprite_snapshot_right[y] = (uint16_t)sr;
                }
                continue;
            }
        }
        memset(row_atlas, 0, sizeof(row_atlas));
        memset(row_shadow_atlas, 0, sizeof(row_shadow_atlas));
        for (unsigned group = 0; group < 16; group++)
        {
            /* Incremental rows start with the previous extents. Unchanged tokens
               are skipped before classification, while new/changed tokens only
               widen these conservative spans. Full redraw rows start empty. */
            const psp_gu_sprite_span *old_sprite = &psp_gu_previous_sprite_spans[group][y];
            const psp_gu_sprite_span *old_shadow = &psp_gu_previous_shadow_spans[group][y];
            row_group_left[group] = row_shadow_left[group] = UINT16_MAX;
            row_group_right[group] = row_shadow_right[group] = 0;
            row_group_dirty_left[group] = row_shadow_dirty_left[group] = UINT16_MAX;
            row_group_dirty_right[group] = row_shadow_dirty_right[group] = 0;
            row_group_dirty[group] = row_shadow_dirty[group] = false;
            if (row_incremental[y])
            {
                if (old_sprite->left != UINT16_MAX)
                {
                    row_group_left[group] = old_sprite->left;
                    row_group_right[group] = old_sprite->right;
                }
                if (old_shadow->left != UINT16_MAX)
                {
                    row_shadow_left[group] = old_shadow->left;
                    row_shadow_right[group] = old_shadow->right;
                }
            }
        }
        psp_gu_sprite_scan_pixels += (uint64_t)(x_last - x_first + 1);
        const bool flip_x = (frame->sprite_flips & 1) != 0;
        const bool incremental = row_incremental[y];
        const uint16_t *source_row = frame->sprites + (size_t)sy * stride;
        const int source_x = flip_x ? frame->right - (x_first - frame->left) : x_first;
        const int source_step = flip_x ? -1 : 1;
        const uint16_t *source_pixel = source_row + source_x;
        int source_position = source_x;
        unsigned changed_block_remaining = 0;
        for (int x = x_first; x <= x_last; x++, source_pixel += source_step,
             source_position += source_step)
        {
            /* Compare each eight-pixel block at most once. The old loop compared
               overlapping 16-byte windows at every pixel when a block differed,
               causing up to eight redundant snapshot reads for each changed
               block. Unchanged blocks still skip eight tokens in one step. */
            if (changed_block_remaining)
                changed_block_remaining--;
            else if (incremental && x_last - x >= 7)
            {
                const int block_left = source_step > 0 ? source_position : source_position - 7;
                psp_gu_sprite_block_compare_calls++;
                if (memcmp(psp_gu_sprite_snapshot[y] + block_left,
                           source_row + block_left, 8u * sizeof(uint16_t)) == 0)
                {
                    psp_gu_sprite_block_compare_hits++;
                    reused_tokens += 8;
                    x += 7;
                    source_pixel += source_step * 7;
                    source_position += source_step * 7;
                    continue;
                }
                psp_gu_sprite_block_compare_misses++;
                changed_block_remaining = 7;
            }
            const uint16_t sprite = *source_pixel;
            const uint16_t previous_sprite = incremental ?
                psp_gu_sprite_snapshot[y][source_position] : sprite;
            const bool unchanged = incremental && previous_sprite == sprite;
            if (unchanged)
            {
                /* A short block compare missed because another token in its block
                   changed. This individual token is still safe to retain. */
                reused_tokens++;
                continue;
            }

            /* Resolve both destinations before clearing the old texel. When a
               changed pen remains in the same group and opaque/shadow class, the
               next write replaces it in place: clearing it first is pure memory
               traffic. */
            const unsigned mapped = psp_gu_classify_token(sprite, &classify);
            const unsigned kind = mapped >> 4;
            const unsigned group = mapped & 15u;
            if (kind == 3u)
            {
                psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_GROUP);
                goto failed;
            }

            if (incremental && previous_sprite != 0xffffu)
            {
                const unsigned old_map = psp_gu_classify_token(previous_sprite, &classify);
                const unsigned old_kind = old_map >> 4;
                const unsigned old_group = old_map & 15u;
                if (old_kind == 3u)
                {
                    psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_GROUP);
                    goto failed;
                }
                if ((old_kind == 1u || old_kind == 2u) &&
                    old_kind == kind && old_group == group)
                    psp_gu_sprite_in_place_rewrites++;
                if ((old_kind == 1u || old_kind == 2u) &&
                    (old_kind != kind || old_group != group))
                {
                    const unsigned old_pair = old_group >> 1;
                    if (old_kind == 2u)
                    {
                        row_shadow_dirty[old_group] = true;
                        psp_gu_sprite_dirty_span_add(&row_shadow_dirty_left[old_group],
                            &row_shadow_dirty_right[old_group], (unsigned)x);
                        { const uint16_t ux_ = (uint16_t)x; const uint16_t l_ = row_shadow_left[old_group], r_ = row_shadow_right[old_group];
                          row_shadow_left[old_group] = ux_ < l_ ? ux_ : l_; row_shadow_right[old_group] = ux_ > r_ ? ux_ : r_; }
                        if (!shadow_locked[old_pair])
                        {
                            if (!psp_gu_lock_shadow_atlas(old_pair, &shadow_atlases[old_pair],
                                                          &shadow_pitches[old_pair]))
                                goto failed;
                            shadow_locked[old_pair] = true;
                            shadow_lock_count++;
                        }
                        if (!row_shadow_atlas[old_group])
                            row_shadow_atlas[old_group] = shadow_atlases[old_pair] +
                                (size_t)((old_group & 1u) * S32_VIDEO_HEIGHT + (unsigned)y) *
                                shadow_pitches[old_pair];
                        row_shadow_atlas[old_group][x] = 0;
                        psp_gu_shadow_previous_clear_texels++;
                    }
                    else
                    {
                        row_group_dirty[old_group] = true;
                        psp_gu_sprite_dirty_span_add(&row_group_dirty_left[old_group],
                            &row_group_dirty_right[old_group], (unsigned)x);
                        { const uint16_t ux_ = (uint16_t)x; const uint16_t l_ = row_group_left[old_group], r_ = row_group_right[old_group];
                          row_group_left[old_group] = ux_ < l_ ? ux_ : l_; row_group_right[old_group] = ux_ > r_ ? ux_ : r_; }
                        if (!locked[old_pair])
                        {
                            if (!psp_gu_lock_sprite_atlas(old_pair, &atlases[old_pair],
                                                          &pitches[old_pair]))
                                goto failed;
                            locked[old_pair] = true;
                            lock_count++;
                        }
                        if (!row_atlas[old_group])
                            row_atlas[old_group] = atlases[old_pair] +
                                (size_t)((old_group & 1u) * S32_VIDEO_HEIGHT + (unsigned)y) *
                                pitches[old_pair];
                        row_atlas[old_group][x] = 0;
                        psp_gu_sprite_previous_clear_texels++;
                    }
                }
            }
            if (sprite == 0xffffu || kind == 0u)
                continue;
            const bool is_shadow = kind == 2u;
            const unsigned pair = group >> 1;
            /* Keep row bounds in local scalars; the old path updated the global
               span and 16-entry screen boxes for every pixel. Incremental rows
               already contain old extents, so widen both ends with min/max. */
            if (is_shadow)
            {
                { const uint16_t ux_ = (uint16_t)x; const uint16_t l_ = row_shadow_left[group], r_ = row_shadow_right[group];
                  row_shadow_left[group] = ux_ < l_ ? ux_ : l_; row_shadow_right[group] = ux_ > r_ ? ux_ : r_; }
            }
            else
            {
                { const uint16_t ux_ = (uint16_t)x; const uint16_t l_ = row_group_left[group], r_ = row_group_right[group];
                  row_group_left[group] = ux_ < l_ ? ux_ : l_; row_group_right[group] = ux_ > r_ ? ux_ : r_; }
            }
            next_count++;
            if (is_shadow)
            {
                row_shadow_dirty[group] = true;
                psp_gu_sprite_dirty_span_add(&row_shadow_dirty_left[group],
                    &row_shadow_dirty_right[group], (unsigned)x);
                shadow_count++;
                if (!shadow_locked[pair])
                {
                    if (!psp_gu_lock_shadow_atlas(pair, &shadow_atlases[pair], &shadow_pitches[pair]))
                    {
                        goto failed;
                    }
                    shadow_locked[pair] = true;
                    shadow_lock_count++;
                }
                if (!row_shadow_atlas[group])
                    row_shadow_atlas[group] = shadow_atlases[pair] +
                        (size_t)((group & 1u) * S32_VIDEO_HEIGHT + (unsigned)y) *
                        shadow_pitches[pair];
                /* Opaque black is alpha-modulated to 127 during composition. The
                   resulting destination factor 128/255 matches floor(channel / 2). */
                row_shadow_atlas[group][x] = 0x8000u;
            }
            else
            {
                row_group_dirty[group] = true;
                psp_gu_sprite_dirty_span_add(&row_group_dirty_left[group],
                    &row_group_dirty_right[group], (unsigned)x);
                if (!locked[pair])
                {
                    if (!psp_gu_lock_sprite_atlas(pair, &atlases[pair], &pitches[pair]))
                    {
                        goto failed;
                    }
                    locked[pair] = true;
                    lock_count++;
                }
                if (!row_atlas[group])
                    row_atlas[group] = atlases[pair] +
                        (size_t)((group & 1u) * S32_VIDEO_HEIGHT + (unsigned)y) *
                        pitches[pair];
                if (!luts[group])
                {
                    luts[group] = psp_gu_get_palette(frame, sprite_surfaces[group], 8u + group);
                    if (!luts[group])
                    {
                        psp_gu_sprite_prepare_failed(PSP_GU_SPRITE_FAIL_PALETTE);
                        goto failed;
                    }
                }
                row_atlas[group][x] = luts[group][sprite & frame->sprite_bits];
            }
        }
        for (unsigned group = 0; group < 16; group++)
        {
            if (row_group_left[group] != UINT16_MAX)
            {
                psp_gu_sprite_span *span = &psp_gu_previous_sprite_spans[group][y];
                span->left = row_group_left[group];
                span->right = row_group_right[group];
                psp_gu_sprite_box_add(&boxes[group], row_group_left[group],
                                      row_group_right[group], y);
                if (row_group_dirty[group])
                    psp_gu_texture_mark_dirty_rect(psp_gu_sprite_atlases[group >> 1],
                        row_group_dirty_left[group], (int)((group & 1u) * S32_VIDEO_HEIGHT) + y,
                        row_group_dirty_right[group], (int)((group & 1u) * S32_VIDEO_HEIGHT) + y);
            }
            if (row_shadow_left[group] != UINT16_MAX)
            {
                psp_gu_sprite_span *span = &psp_gu_previous_shadow_spans[group][y];
                span->left = row_shadow_left[group];
                span->right = row_shadow_right[group];
                psp_gu_sprite_box_add(&shadow_boxes[group], row_shadow_left[group],
                                      row_shadow_right[group], y);
                if (row_shadow_dirty[group])
                    psp_gu_texture_mark_dirty_rect(psp_gu_shadow_atlases[group >> 1],
                        row_shadow_dirty_left[group], (int)((group & 1u) * S32_VIDEO_HEIGHT) + y,
                        row_shadow_dirty_right[group], (int)((group & 1u) * S32_VIDEO_HEIGHT) + y);
            }
        }
        const int snapshot_source_left = flip_x ? frame->right - (x_last - frame->left) : x_first;
        const int snapshot_source_right = flip_x ? frame->right - (x_first - frame->left) : x_last;
        psp_gu_snapshot_sprite_row(psp_gu_sprite_snapshot[y], source_row,
                                   snapshot_source_left, snapshot_source_right);
        psp_gu_sprite_snapshot_left[y] = (uint16_t)snapshot_source_left;
        psp_gu_sprite_snapshot_right[y] = (uint16_t)snapshot_source_right;
    }

    /* The row spans now describe this frame and are retained for the next clear. */
    psp_gu_sprite_position_count = 0;
    for (int pair = 0; pair < PSP_GU_SPRITE_ATLAS_COUNT; pair++)
    {
        if (locked[pair])
            psp_gu_unlock_texture(psp_gu_sprite_atlases[pair]);
        if (shadow_locked[pair])
            psp_gu_unlock_texture(psp_gu_shadow_atlases[pair]);
    }
    psp_gu_sprite_atlas_locks += lock_count;
    psp_gu_sprite_texels_written += next_count;
    psp_gu_sprite_tokens_reused += reused_tokens;
    psp_gu_shadow_atlas_locks += shadow_lock_count;
    psp_gu_shadow_texels_written += shadow_count;
    psp_gu_sprite_snapshot_key_cached = current_key;
    psp_gu_sprite_snapshot_valid = true;
    return true;

failed:
    for (int pair = 0; pair < PSP_GU_SPRITE_ATLAS_COUNT; pair++)
    {
        if (locked[pair])
            psp_gu_unlock_texture(psp_gu_sprite_atlases[pair]);
        if (shadow_locked[pair])
            psp_gu_unlock_texture(psp_gu_shadow_atlases[pair]);
        /* A failed frame may have partially overwritten any of these atlases.
           Discard all old bounds and force a full clear on the next use. */
        psp_gu_sprite_atlas_cleared[pair] = false;
        psp_gu_shadow_atlas_cleared[pair] = false;
    }
    psp_gu_sprite_atlas_locks += lock_count;
    psp_gu_sprite_texels_written += next_count;
    psp_gu_shadow_atlas_locks += shadow_lock_count;
    psp_gu_shadow_texels_written += shadow_count;
    psp_gu_sprite_position_count = 0;
    memset(psp_gu_previous_sprite_spans, 0xff, sizeof(psp_gu_previous_sprite_spans));
    memset(psp_gu_previous_shadow_spans, 0xff, sizeof(psp_gu_previous_shadow_spans));
    psp_gu_sprite_spans_initialized = true;
    psp_gu_sprite_snapshot_valid = false;
    return false;
}

static int64_t psp_gu_rect_area(const s32_video_gu_rect *r) { return (int64_t)r->w * (int64_t)r->h; }
static bool psp_gu_rects_overlap(const s32_video_gu_rect *a, const s32_video_gu_rect *b)
{
    return a->x < b->x + b->w && b->x < a->x + a->w && a->y < b->y + b->h && b->y < a->y + a->h;
}
static s32_video_gu_rect psp_gu_rect_union(const s32_video_gu_rect *a, const s32_video_gu_rect *b)
{
    const int x0 = a->x < b->x ? a->x : b->x, y0 = a->y < b->y ? a->y : b->y;
    const int x1 = a->x + a->w > b->x + b->w ? a->x + a->w : b->x + b->w;
    const int y1 = a->y + a->h > b->y + b->h ? a->y + a->h : b->y + b->h;
    return (s32_video_gu_rect){ x0, y0, x1 - x0, y1 - y0 };
}
/* Merges rectangles that overlap (so the result is disjoint) or that cost little extra area to join, then the cheapest
   pairs until at most `max` remain; returns the count. */
static int psp_gu_merge_rects(s32_video_gu_rect *r, int n, int max)
{
    for (;;)
    {
        int bi = -1, bj = -1;
        int64_t best = 0;
        bool free_merge = false;

        for (int i = 0; i < n && !free_merge; i++)
            for (int j = i + 1; j < n; j++)
            {
                const s32_video_gu_rect u = psp_gu_rect_union(&r[i], &r[j]);
                const int64_t growth = psp_gu_rect_area(&u) - psp_gu_rect_area(&r[i]) - psp_gu_rect_area(&r[j]);

                if (psp_gu_rects_overlap(&r[i], &r[j]) || psp_gu_rect_area(&u) * 4 <= (psp_gu_rect_area(&r[i]) + psp_gu_rect_area(&r[j])) * 5)
                {
                    bi = i; bj = j; free_merge = true;
                    break;
                }
                if (bi < 0 || growth < best)
                {
                    bi = i; bj = j; best = growth;
                }
            }
        if (!free_merge && n <= max)
            return n;
        if (bi < 0)
            return n;
        r[bi] = psp_gu_rect_union(&r[bi], &r[bj]);
        r[bj] = r[--n];
    }
}

/* Source-alpha blending reproduces the board's two-source blend when the
   layer mask admits every surface that can be below this layer. If a mask is
   selective, the destination may contain a surface the arcade mixer would
   reject, so retain the reference software mixer for that frame. */
/* The GE draws the sprites into its sprite buffer in list order (see s32_video_gu_sprite_set); a pass then takes each
   group's pixels out. This finds each group's colors and the parts of the buffer its passes need. */
static bool psp_gu_prepare_native_sprites(const s32_video_gu_frame *frame)
{
    const s32_video_gu_native_sprites *list = frame->native_sprites;
    const s32_video_gu_surface *sprite_surfaces[16] = { 0 };
    int box[16][4], shadow_box[4];
    bool has_color[16] = { false };
    bool has_shadow = false;
    const int count = list ? list->count : 0;
    const unsigned empty_group = (0x7fffu >> frame->sprite_group_shift) & frame->sprite_group_mask;

    memset(&psp_gu_native_set, 0, sizeof(psp_gu_native_set));
    memset(psp_gu_native_pass_used, 0, sizeof(psp_gu_native_pass_used));
    if (count < 0 || count > S32_VIDEO_GU_SPRITE_MAX)
        return false;
    for (int i = 0; i < frame->surface_count; i++)
        if (frame->surfaces[i].is_sprite && frame->surfaces[i].index < 16)
            sprite_surfaces[frame->surfaces[i].index] = &frame->surfaces[i];
    for (int i = 0; i < count; i++)
    {
        const s32_video_gu_sprite *sprite = &list->sprites[i];
        const unsigned g = sprite->group & 15u;
        int *target = sprite->shadow ? shadow_box : box[g];
        bool *has = sprite->shadow ? &has_shadow : &has_color[g];
        const int x1 = sprite->x + (int)sprite->w, y1 = sprite->y + (int)sprite->h;

        if (!*has)
        {
            target[0] = sprite->x; target[1] = sprite->y; target[2] = x1; target[3] = y1;
            *has = true;
        }
        else
        {
            if (sprite->x < target[0]) target[0] = sprite->x;
            if (sprite->y < target[1]) target[1] = sprite->y;
            if (x1 > target[2]) target[2] = x1;
            if (y1 > target[3]) target[3] = y1;
        }
    }
    for (unsigned g = 0; g < 16; g++)
    {
        if (!sprite_surfaces[g])
            continue;
        if (has_color[g])
        {
            psp_gu_native_set.luts[g] = psp_gu_get_palette(frame, sprite_surfaces[g], 8u + g);
            if (!psp_gu_native_set.luts[g])
                return false;
            psp_gu_native_passes[g][0] = (s32_video_gu_sprite_pass){ box[g][0], box[g][1],
                box[g][2] - box[g][0], box[g][3] - box[g][1], g + 1u, 0u, false };
            psp_gu_native_pass_used[g][0] = true;
            {
                /* the rectangles of this group's own sprites (a group with many keeps its bounding box) */
                static s32_video_gu_rect group_rects[64];
                int rect_count = 0;
                bool too_many = false;

                for (int i = 0; i < count && !too_many; i++)
                {
                    const s32_video_gu_sprite *sprite = &list->sprites[i];

                    if (sprite->shadow || (unsigned)(sprite->group & 15u) != g)
                        continue;
                    if (rect_count >= 64)
                        too_many = true;
                    else
                        group_rects[rect_count++] = (s32_video_gu_rect){ sprite->x, sprite->y, (int)sprite->w, (int)sprite->h };
                }
                if (!too_many && rect_count > 0)
                {
                    rect_count = psp_gu_merge_rects(group_rects, rect_count, S32_VIDEO_GU_PASS_RECTS);
                    psp_gu_native_passes[g][0].rect_count = rect_count;
                    memcpy(psp_gu_native_passes[g][0].rects, group_rects, (size_t)rect_count * sizeof(group_rects[0]));
                }
            }
        }
        if (has_shadow)
        {
            psp_gu_native_passes[g][1] = (s32_video_gu_sprite_pass){ shadow_box[0], shadow_box[1],
                shadow_box[2] - shadow_box[0], shadow_box[3] - shadow_box[1],
                254u - g, g == empty_group ? 255u : 0u, true };
            psp_gu_native_pass_used[g][1] = true;
            {
                static s32_video_gu_rect shadow_rects[64];
                int rect_count = 0;
                bool too_many = false;

                for (int i = 0; i < count && !too_many; i++)
                {
                    const s32_video_gu_sprite *sprite = &list->sprites[i];

                    if (!sprite->shadow)
                        continue;
                    if (rect_count >= 64)
                        too_many = true;
                    else
                        shadow_rects[rect_count++] = (s32_video_gu_rect){ sprite->x, sprite->y, (int)sprite->w, (int)sprite->h };
                }
                if (!too_many && rect_count > 0)
                {
                    rect_count = psp_gu_merge_rects(shadow_rects, rect_count, S32_VIDEO_GU_PASS_RECTS);
                    psp_gu_native_passes[g][1].rect_count = rect_count;
                    memcpy(psp_gu_native_passes[g][1].rects, shadow_rects, (size_t)rect_count * sizeof(shadow_rects[0]));
                }
            }
        }
    }
    psp_gu_native_set.sprites = count ? list->sprites : NULL;
    psp_gu_native_set.count = count;
    psp_gu_native_set.sprite_bits = frame->sprite_bits;
    psp_gu_native_set.shift = frame->sprite_group_shift;
    psp_gu_native_set.mask = frame->sprite_group_mask;
    psp_gu_native_set.tables = list ? (const uint16_t (*)[17])list->tables : NULL;
    psp_gu_native_set.ram_texture = list ? list->ram_texture : NULL;
    psp_gu_sprite_rows_unchanged = psp_gu_native_previous_valid && psp_gu_native_previous_count == count &&
        psp_gu_native_previous_tables == (list ? list->table_count : 0) && !(list && list->has_ram) &&
        (count == 0 || memcmp(psp_gu_native_previous, list->sprites, sizeof(list->sprites[0]) * (size_t)count) == 0) &&
        (!list || list->table_count == 0 ||
         memcmp(psp_gu_native_previous_table_data, list->tables, sizeof(list->tables[0]) * (size_t)list->table_count) == 0);
    if (list && list->table_count > 0)
        memcpy(psp_gu_native_previous_table_data, list->tables, sizeof(list->tables[0]) * (size_t)list->table_count);
    psp_gu_native_previous_tables = list ? list->table_count : 0;
    if (count > 0)
        memcpy(psp_gu_native_previous, list->sprites, sizeof(list->sprites[0]) * (size_t)count);
    psp_gu_native_previous_count = count;
    psp_gu_native_previous_valid = true;
    /* the staged pair atlases no longer hold what is shown */
    psp_gu_sprite_snapshot_valid = false;
    return true;
}

/* How much a blending layer blends: its blend mask against the surface right below it (the arcade mixer uses the
   topmost pixel below, which is what the GE has there too wherever that surface has one) */
static Uint8 psp_gu_blend_alpha(const s32_video_gu_frame *frame, const s32_video_gu_surface *surface)
{
    const int index = (int)(surface - frame->surfaces);
    const s32_video_gu_surface *lower;
    bool blends;

    if (surface->blend == 0 || index <= 0)
        return 255;
    lower = &frame->surfaces[index - 1];
    if (lower->is_sprite)
        blends = (surface->blend & (1u << 6)) && (surface->sprite_blend & (1u << lower->index));
    else
        blends = (surface->blend & (1u << lower->index)) != 0;
    return blends ? (Uint8)(((7u - frame->blend_factor) * 255u + 4u) / 8u) : 255;
}

static bool psp_gu_blend_mask_supported(const s32_video_gu_frame *frame, int surface_index)
{
    const s32_video_gu_surface *surface = &frame->surfaces[surface_index];
    if (surface->blend == 0)
        return true;
    /* A 5-bit layer LUT clips offset colors before blending, while the arcade
       mixer clips only after its weighted sum. Only use GE blending for zero-offset
       participants; other frames retain raw palette indices for the reference mix. */
    if (surface->offsets[0] || surface->offsets[1] || surface->offsets[2])
        return false;
    for (int lower_index = 0; lower_index < surface_index; lower_index++)
    {
        const s32_video_gu_surface *lower = &frame->surfaces[lower_index];
        if (lower->offsets[0] || lower->offsets[1] || lower->offsets[2])
            return false;
        if (!lower->is_sprite && lower->blend != 0)
            return false; /* the reference mixer blends only its topmost surface */
        if (lower->is_sprite)
        {
            if (!(surface->blend & (1u << 6)) ||
                !(surface->sprite_blend & (1u << lower->index)))
                return false;
        }
        else if (!(surface->blend & (1u << lower->index)))
            return false;
    }
    return true;
}

static void psp_gu_make_compose_key(const s32_video_gu_frame *frame, psp_gu_compose_key *key)
{
    memset(key, 0, sizeof(*key));
    key->target = &psp_gu_target_identity;
    key->palette = frame->palette;
    key->width = frame->width;
    key->stride = frame->stride;
    key->left = frame->left;
    key->right = frame->right;
    key->top = frame->top;
    key->bottom = frame->bottom;
    key->surface_count = frame->surface_count;
    key->picture_width = picture_width();
    key->palette_epoch = frame->palette_epoch;
    key->sprite_bits = frame->sprite_bits;
    key->shadow_mask = frame->shadow_mask;
    key->shadow_pen = frame->shadow_pen;
    key->group_shift = frame->sprite_group_shift;
    key->group_mask = frame->sprite_group_mask;
    key->flips = frame->sprite_flips;
    key->blend_factor = frame->blend_factor;
    key->layers_precolored = frame->layers_precolored;
    for (int i = 0; i < frame->surface_count && i < 24; i++)
    {
        const s32_video_gu_surface *src = &frame->surfaces[i];
        psp_gu_compose_surface_key *dst = &key->surfaces[i];
        dst->pixels = src->pixels;
        dst->stride = src->stride;
        dst->palette_base = src->palette_base;
        dst->sprite_blend = src->sprite_blend;
        dst->palette_epoch = src->palette_epoch;
        dst->content_epoch = src->content_epoch;
        dst->shift = src->shift;
        dst->index = src->index;
        dst->priority = src->priority;
        dst->blend = src->blend;
        dst->offsets[0] = (int8_t)src->offsets[0];
        dst->offsets[1] = (int8_t)src->offsets[1];
        dst->offsets[2] = (int8_t)src->offsets[2];
        dst->is_sprite = src->is_sprite;
    }
}

/* A layer the GE draws from the tile atlas: no texture of ours, the layer description is the command's handle */
static bool psp_gu_queue_tile_layer(const s32_video_gu_tile_layer *layer, int width, Uint8 alpha, Uint8 priority)
{
    s32_psp_draw_command command;
    if (!layer || width <= 0) return false;
    memset(&command, 0, sizeof(command));
    command.texture.handle = layer;
    command.texture.flags = S32_PSP_TEXTURE_EXTERNAL;
    command.source.w = command.destination.w = width;
    command.source.h = command.destination.h = S32_VIDEO_HEIGHT;
    command.priority = priority;
    command.alpha = alpha;
    command.blend = S32_PSP_BLEND_ALPHA;
    if (!s32_psp_draw_queue_push(&psp_gu_draw_queue, &command))
    {
        psp_gu_draw_stats.rejected_commands++;
        return false;
    }
    return true;
}

static bool psp_gu_queue_sprite_group(const s32_video_gu_sprite_pass *group, Uint8 priority)
{
    s32_psp_draw_command command;
    memset(&command, 0, sizeof(command));
    command.texture.handle = group;
    command.texture.flags = S32_PSP_TEXTURE_EXTERNAL | S32_PSP_TEXTURE_SPRITES;
    command.source.w = command.destination.w = 1;
    command.source.h = command.destination.h = 1;
    command.priority = priority;
    command.alpha = 255;
    command.blend = S32_PSP_BLEND_ALPHA;
    if (!s32_psp_draw_queue_push(&psp_gu_draw_queue, &command))
    {
        psp_gu_draw_stats.rejected_commands++;
        return false;
    }
    return true;
}

/* Convert one prepared native GU texture rectangle into the fixed command stream. */
static bool psp_gu_queue_texture_copy(psp_gu_texture *texture, const SDL_Rect *source,
    const SDL_Rect *destination, Uint8 alpha, Uint8 priority)
{
    s32_psp_draw_command command;
    if (!texture || !texture->pixels) return false;
    memset(&command, 0, sizeof(command));
    command.texture.handle = texture;
    command.texture.pixels = texture->pixels;
    command.texture.data_size = (uint32_t)texture->bytes;
    command.texture.width = (uint16_t)texture->width;
    command.texture.height = (uint16_t)texture->height;
    command.texture.storage_width = (uint16_t)texture->storage_width;
    command.texture.storage_height = (uint16_t)texture->storage_height;
    command.texture.format = S32_PSP_TEXTURE_ABGR1555;
    command.source.x = source->x;
    command.source.y = source->y;
    command.source.w = source->w;
    command.source.h = source->h;
    command.destination.x = destination->x;
    command.destination.y = destination->y;
    command.destination.w = destination->w;
    command.destination.h = destination->h;
    command.priority = priority;
    command.alpha = alpha;
    command.blend = S32_PSP_BLEND_ALPHA;
    if (!s32_psp_draw_queue_push(&psp_gu_draw_queue, &command))
    {
        psp_gu_draw_stats.rejected_commands++;
        return false;
    }
    return true;
}

static bool psp_gu_native_submit_failed;
static bool psp_gu_tile_submit_failed;
static bool psp_gu_native_begin(void *userdata)
{
    const s32_video_gu_frame *frame = (const s32_video_gu_frame *)userdata;
    psp_gu_native_submit_failed = false;
    psp_gu_tile_submit_failed = false;
    if (!frame || !s32_psp_video_begin_composition(frame->width, picture_width()))
        return false;
    if (psp_gu_native_set.count > 0 && !s32_psp_video_render_sprite_buffer(&psp_gu_native_set))
    {
        /* the composition begin_composition opened is closed here: the queue does not call end() after a failed begin */
        psp_gu_native_submit_failed = true;
        (void)s32_psp_video_cancel_composition();
        return false;
    }
    return true;
}

static bool psp_gu_native_submit(void *userdata, const s32_psp_draw_command *command)
{
    bool ok;
    psp_gu_texture *texture;
    (void)userdata;
    if (command && (command->texture.flags & S32_PSP_TEXTURE_EXTERNAL) && command->texture.handle &&
        (command->texture.flags & S32_PSP_TEXTURE_SPRITES))
    {
        ok = s32_psp_video_draw_sprites(command->texture.handle, command->alpha);
        psp_gu_native_submit_failed = !ok;
        return ok;
    }
    if (command && (command->texture.flags & S32_PSP_TEXTURE_EXTERNAL) && command->texture.handle)
    {
        ok = s32_psp_video_draw_tile_layer(command->texture.handle, command->alpha);
        psp_gu_native_submit_failed = !ok;
        if (!ok) psp_gu_tile_submit_failed = true;
        return ok;
    }
    if (!command || command->texture.format != S32_PSP_TEXTURE_ABGR1555 ||
        !command->texture.pixels || command->blend != S32_PSP_BLEND_ALPHA ||
        (command->flags & (S32_PSP_DRAW_FLIP_X | S32_PSP_DRAW_FLIP_Y)))
    {
        psp_gu_native_submit_failed = true;
        return false;
    }
    texture = (psp_gu_texture *)command->texture.handle;
    if (!texture || texture->pixels != command->texture.pixels)
    {
        psp_gu_native_submit_failed = true;
        return false;
    }
    ok = s32_psp_video_draw_abgr1555(
        (const uint16_t *)command->texture.pixels,
        command->texture.width, command->texture.height,
        command->texture.storage_width, command->texture.storage_height, texture->dirty,
        command->source.x, command->source.y, command->source.w, command->source.h,
        command->destination.x, command->destination.y,
        command->destination.w, command->destination.h, command->alpha);
    psp_gu_native_submit_failed = !ok;
    if (ok) texture->dirty = false;
    return ok;
}

static bool psp_gu_native_end(void *userdata)
{
    (void)userdata;
    return psp_gu_native_submit_failed ? s32_psp_video_cancel_composition() :
        s32_psp_video_end_composition();
}

static bool psp_gu_compose(const s32_video_gu_frame *frame, void *userdata)
{
    psp_gu_sprite_box boxes[16];
    psp_gu_sprite_box shadow_boxes[16];
    SDL_Rect source, destination;
    psp_gu_compose_key current_key;
    bool same_composed_key = false;
    bool native_sprites = false;
    uint64_t submit_started = 0;
    bool submit_timer_active = false;
    (void)userdata;
    int fallback_reason = PSP_GU_FALLBACK_INVALID;
    unsigned blend_surface_count = 0;
    memset(boxes, 0, sizeof(boxes));
    memset(shadow_boxes, 0, sizeof(shadow_boxes));
    /* Direct rasterization has overwritten the layer-pair atlas with precoloured
       pixels. Invalidate indexed snapshots before any early fallback can bypass
       psp_gu_upload_layers(); otherwise a later indexed frame could reuse stale rows. */
    if (frame && frame->layers_precolored && frame->surfaces &&
        frame->surface_count > 0 && frame->surface_count <= 24)
        for (int i = 0; i < frame->surface_count; i++)
            if (!frame->surfaces[i].is_sprite && frame->surfaces[i].index < 8)
            {
                psp_gu_layers[frame->surfaces[i].index].key_valid = false;
                psp_gu_layers[frame->surfaces[i].index].texture_valid = false;
            }
    if (!frame || !frame->palette || !frame->sprites || !frame->surfaces ||
        frame->width <= 0 || frame->width > S32_VIDEO_MAX_WIDTH ||
        frame->stride != S32_VIDEO_MAX_WIDTH || frame->left < 0 ||
        frame->right >= frame->width || frame->top < 0 || frame->bottom >= S32_VIDEO_HEIGHT ||
        frame->left > frame->right || frame->top > frame->bottom ||
        frame->surface_count <= 0 || frame->surface_count > 24 ||
        frame->sprite_group_shift >= 16 || frame->sprite_group_mask > 15)
        goto fallback;

    for (int i = 0; i < frame->surface_count; i++)
    {
        const s32_video_gu_surface *surface = &frame->surfaces[i];
        if ((surface->is_sprite && surface->index >= 16) ||
            (!surface->is_sprite && (surface->index >= 8 || (!surface->pixels && !surface->tile_layer))))
            goto fallback;
        if (surface->blend != 0)
            blend_surface_count++;
    }

    psp_gu_make_compose_key(frame, &current_key);
    same_composed_key = psp_gu_last_compose_key_valid &&
        memcmp(&current_key, &psp_gu_last_compose_key, sizeof(current_key)) == 0;

    /* Compact sprite texels into persistent native pair-atlas textures. The source
       framebuffer is classified once; only previous-frame occupied spans are cleared. */
    native_sprites = frame->native_sprites != NULL;
    if (native_sprites || frame->native_sprites == NULL)
    {
        native_sprites = true;
        const uint64_t started = SDL_GetPerformanceCounter();
        const bool prepared = psp_gu_prepare_native_sprites(frame);
        psp_gu_sprite_prepare_ticks += SDL_GetPerformanceCounter() - started;
        if (!prepared)
        {
            fallback_reason = PSP_GU_FALLBACK_SPRITE_PREPARE;
            goto fallback;
        }
    }
    else
    {
        const uint64_t started = SDL_GetPerformanceCounter();
        const bool prepared = psp_gu_prepare_sprite_groups(frame, boxes, shadow_boxes);
        psp_gu_sprite_prepare_ticks += SDL_GetPerformanceCounter() - started;
        psp_gu_native_previous_valid = false;
        if (!prepared)
        {
            fallback_reason = PSP_GU_FALLBACK_SPRITE_PREPARE;
            goto fallback;
        }
    }

    /* Convert changed indexed rows into persistent native ABGR1555 textures. Each
       active layer texture is writeback-flushed once after its row updates. */
    {
        const uint64_t started = SDL_GetPerformanceCounter();
        const bool uploaded = psp_gu_upload_layers(frame);
        psp_gu_layer_upload_ticks += SDL_GetPerformanceCounter() - started;
        if (!uploaded)
        {
            fallback_reason = PSP_GU_FALLBACK_LAYER_UPLOAD;
            goto fallback;
        }
    }

    /* The native-resolution composition target is persistent EDRAM. Preserve the
       original compositor's cache: if every layer generation and sprite source row
       is unchanged, only resubmit the retained target to the rotating scanout buffer. */
    if (same_composed_key && psp_gu_sprite_rows_unchanged)
    {
        const uint64_t cached_started = SDL_GetPerformanceCounter();
        if (!s32_psp_video_present_cached_composition(frame->width, picture_width()))
        {
            fallback_reason = PSP_GU_FALLBACK_RENDER;
            goto fallback;
        }
        const uint64_t cached_ticks = SDL_GetPerformanceCounter() - cached_started;
        psp_gu_submit_ticks += cached_ticks;
        profile_present_render_ticks += cached_ticks;
        profile_present_total_ticks += cached_ticks;
        profile_present_calls++;
        psp_gu_cached_target_frames++;
        psp_gu_frame_ready = true;
        return true;
    }

    /* Include descriptor construction as well as backend submission in the
       existing compositor timing counter so old/new logs remain comparable. */
    submit_started = SDL_GetPerformanceCounter();
    submit_timer_active = true;
    s32_psp_draw_queue_reset(&psp_gu_draw_queue);
    for (int i = 0; i < frame->surface_count; i++)
    {
        const s32_video_gu_surface *surface = &frame->surfaces[i];
        psp_gu_texture *source_texture;
        if (surface->is_sprite)
        {
            const int group = surface->index;
            if (native_sprites)
            {
                for (int pass = 0; pass < 2; pass++)
                    if (psp_gu_native_pass_used[group][pass] &&
                        !psp_gu_queue_sprite_group(&psp_gu_native_passes[group][pass], surface->priority))
                    {
                        fallback_reason = PSP_GU_FALLBACK_RENDER;
                        goto fallback;
                    }
                continue;
            }
            if (boxes[group].used)
            {
                source_texture = psp_gu_sprite_atlases[group >> 1];
                source.x = boxes[group].left;
                source.y = (group & 1) * S32_VIDEO_HEIGHT + boxes[group].top;
                source.w = boxes[group].right - boxes[group].left + 1;
                source.h = boxes[group].bottom - boxes[group].top + 1;
                destination.x = boxes[group].left;
                destination.y = boxes[group].top;
                destination.w = source.w;
                destination.h = source.h;
                if (!source_texture || !psp_gu_queue_texture_copy(source_texture,
                    &source, &destination, 255, surface->priority))
                {
                    fallback_reason = PSP_GU_FALLBACK_RENDER;
                    goto fallback;
                }
            }
            /* A shadow mask is submitted at the same mixer priority as its sprite group.
               Its ABGR1555 pixels are opaque black; alpha-mod 127 gives a destination
               factor of 128/255, which floors all 5-bit channels to exactly half. */
            if (shadow_boxes[group].used)
            {
                source_texture = psp_gu_shadow_atlases[group >> 1];
                source.x = shadow_boxes[group].left;
                source.y = (group & 1) * S32_VIDEO_HEIGHT + shadow_boxes[group].top;
                source.w = shadow_boxes[group].right - shadow_boxes[group].left + 1;
                source.h = shadow_boxes[group].bottom - shadow_boxes[group].top + 1;
                destination.x = shadow_boxes[group].left;
                destination.y = shadow_boxes[group].top;
                destination.w = source.w;
                destination.h = source.h;
                if (!source_texture || !psp_gu_queue_texture_copy(source_texture,
                    &source, &destination, 127, surface->priority))
                {
                    fallback_reason = PSP_GU_FALLBACK_RENDER;
                    goto fallback;
                }
            }
            continue;
        }
        else if (surface->tile_layer)
        {
            const Uint8 alpha = psp_gu_blend_alpha(frame, surface);
            if (!psp_gu_queue_tile_layer(surface->tile_layer, frame->width, alpha, surface->priority))
            {
                fallback_reason = PSP_GU_FALLBACK_RENDER;
                goto fallback;
            }
            continue;
        }
        else
        {
            source_texture = psp_gu_layer_textures[surface->index];
            source.x = 0;
            source.y = 0;
            source.w = frame->width;
            source.h = S32_VIDEO_HEIGHT;
            destination.x = 0;
            destination.y = 0;
            destination.w = frame->width;
            destination.h = S32_VIDEO_HEIGHT;
            {
                /* only the band of rows that hold pixels is drawn; a layer with none is not drawn at all */
                const psp_gu_layer_cache *band = &psp_gu_layers[surface->index];

                if (band->key_valid && band->texture_valid)
                {
                    if (band->band_bottom < band->band_top)
                        continue;
                    source.y = destination.y = band->band_top;
                    source.h = destination.h = band->band_bottom - band->band_top + 1;
                }
            }
        }
        {
            const Uint8 alpha = surface->is_sprite ? 255 : psp_gu_blend_alpha(frame, surface);
            if (!source_texture || !psp_gu_queue_texture_copy(source_texture,
                &source, &destination, alpha, surface->priority))
            {
                fallback_reason = PSP_GU_FALLBACK_RENDER;
                goto fallback;
            }
        }
    }
    if (!s32_psp_draw_queue_flush(&psp_gu_draw_queue,
        &(s32_psp_draw_backend){ frame, psp_gu_native_begin, psp_gu_native_submit, psp_gu_native_end },
        &psp_gu_draw_stats))
    {
        fallback_reason = psp_gu_tile_submit_failed ? PSP_GU_FALLBACK_TILE : PSP_GU_FALLBACK_RENDER;
        goto fallback;
    }
    {
        const uint64_t submitted = SDL_GetPerformanceCounter() - submit_started;
        psp_gu_submit_ticks += submitted;
        profile_present_render_ticks += submitted;
        profile_present_total_ticks += submitted;
        profile_present_calls++;
    }
    submit_timer_active = false;
    psp_gu_composed_frames++;
    psp_gu_last_compose_key = current_key;
    psp_gu_last_compose_key_valid = true;
    if (blend_surface_count != 0)
    {
        psp_gu_ge_blend_frames++;
        psp_gu_ge_blended_surfaces += blend_surface_count;
    }
    if (frame->layers_precolored)
        psp_gu_direct_layer_frames++;
    psp_gu_frame_ready = true;
    return true;

fallback:
    for (int i = 0; i < frame->surface_count; i++)
        if (frame->surfaces[i].tile_layer)
        {
            /* no fallback: the layer exists only on the GE */
            S32_LOG( "FATAL: GE composition with tile layers failed: %s (%s)\n", psp_gu_fallback_names[fallback_reason],
                s32_psp_video_failure());
            fflush(stderr);
            abort();
        }
    if (submit_timer_active)
        psp_gu_submit_ticks += SDL_GetPerformanceCounter() - submit_started;
    psp_gu_last_compose_key_valid = false;
    psp_gu_fallback_frames++;
    psp_gu_fallback_reasons[fallback_reason]++;
    psp_gu_frame_ready = false;
    return false;
}
#endif

#ifdef __PSP__
/* Count successfully attempted native presentations for the port-owned GU HUD. */
static uint64_t psp_fps_window_start;
static uint64_t psp_fps_window_frames;
static unsigned psp_fps_value;

static void psp_fps_update(void)
{
    const uint64_t now = SDL_GetPerformanceCounter();
    const uint64_t frequency = SDL_GetPerformanceFrequency();

    if (!frequency)
        return;
    if (!psp_fps_window_start)
    {
        psp_fps_window_start = now;
        psp_fps_window_frames = 0;
        return;
    }
    psp_fps_window_frames++;
    if (now - psp_fps_window_start >= frequency)
    {
        const uint64_t elapsed = now - psp_fps_window_start;
        const uint64_t value = (psp_fps_window_frames * frequency + elapsed / 2u) / elapsed;

        psp_fps_value = (unsigned)(value > 999u ? 999u : value);
        psp_fps_window_frames = 0;
        psp_fps_window_start = now;
    }
}
#endif

#ifndef __PSP__
static void present_pixels(const void *pixels, int width, bool psp_bgr565)
{
#ifdef __PSP__
	static uint16_t converted[S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT] __attribute__((aligned(16)));
	const uint64_t present_started = SDL_GetPerformanceCounter();
	bool result = false;

	if (!pixels || width <= 0 || width > S32_VIDEO_MAX_WIDTH)
	{
		profile_present_failures++;
		return;
	}
	if (psp_bgr565)
		result = s32_psp_video_present_565((const uint16_t *)pixels, width,
			S32_VIDEO_HEIGHT, S32_VIDEO_MAX_WIDTH, picture_width());
	else
	{
		const uint64_t convert_started = SDL_GetPerformanceCounter();
		for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
		{
			const uint32_t *row = (const uint32_t *)pixels + y * S32_VIDEO_MAX_WIDTH;
			uint16_t *out = converted + y * S32_VIDEO_MAX_WIDTH;
			for (int x = 0; x < width; x++)
			{
				const uint32_t p = row[x];
				const uint32_t green = (p >> 11) & 31u;
				out[x] = (uint16_t)(((p >> 3) & 31u) << 11 |
					((green << 1 | green >> 4) << 5) | ((p >> 19) & 31u));
			}
		}
		profile_present_update_ticks += SDL_GetPerformanceCounter() - convert_started;
		result = s32_psp_video_present_565(converted, width,
			S32_VIDEO_HEIGHT, S32_VIDEO_MAX_WIDTH, picture_width());
	}
	profile_present_render_ticks += SDL_GetPerformanceCounter() - present_started;
	profile_present_total_ticks += SDL_GetPerformanceCounter() - present_started;
	profile_present_calls++;
	if (!result)
	{
		profile_present_failures++;
		S32_LOG( "native GU presentation failed (width=%d, bgr565=%d)\n", width, psp_bgr565 ? 1 : 0);
	}
#else
	SDL_Rect source = { 0, 0, width, S32_VIDEO_HEIGHT };
	SDL_Rect shown;
	SDL_Texture *picture_texture = texture;
	int out_width = 0, out_height = 0;
	double scale;

	(void)psp_bgr565;
	SDL_UpdateTexture(texture, NULL, pixels, S32_VIDEO_MAX_WIDTH * (int)sizeof(uint32_t));
	if (width > picture_width())
	{
		/* a 416-pixel frame in a narrower picture: its middle (16:9: 9 pixels off each side) */
		source.x = (width - picture_width()) / 2;
		source.w = width = picture_width();
	}
	SDL_GetRendererOutputSize(renderer, &out_width, &out_height);
	scale = SDL_min((double)out_width / width, (double)out_height / S32_VIDEO_HEIGHT);
	shown.w = (int)(width * scale);
	shown.h = (int)(S32_VIDEO_HEIGHT * scale);
	shown.x = (out_width - shown.w) / 2;
	shown.y = (out_height - shown.h) / 2;
	SDL_SetTextureScaleMode(picture_texture, settings.bilinear && !settings.crt ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
	if (settings.bilinear && !settings.crt)
	{
		SDL_RenderClear(renderer);
		SDL_RenderCopy(renderer, picture_texture, &source, &shown);
	}
	else if (settings.smooth || settings.crt)
	{
		const int times = SDL_max(1, (int)scale);
		SDL_Rect whole = { 0, 0, width * times, S32_VIDEO_HEIGHT * times };

		if (!scaled || scaled_times != times)
		{
			if (scaled)
				SDL_DestroyTexture(scaled);
			SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
			scaled = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET,
				S32_VIDEO_MAX_WIDTH * times, S32_VIDEO_HEIGHT * times);
			SDL_SetTextureScaleMode(scaled, SDL_ScaleModeLinear);
			scaled_times = times;
		}
		SDL_SetRenderTarget(renderer, scaled);
		SDL_RenderCopy(renderer, picture_texture, &source, &whole);
		SDL_SetRenderTarget(renderer, NULL);
		SDL_RenderClear(renderer);
		SDL_RenderCopy(renderer, scaled, &whole, &shown);
		if (settings.crt)
		{
			make_crt_overlay(shown.w, shown.h);
			if (crt_overlay)
				SDL_RenderCopy(renderer, crt_overlay, NULL, &shown);
		}
	}
	else
	{
		SDL_RenderClear(renderer);
		SDL_RenderCopy(renderer, picture_texture, &source, &shown);
	}
#ifdef SEGASONIC_TOUCH
	touch_draw(renderer);
#endif
#ifdef SEGASONIC_PAUSE_EXIT
	picture_shown = shown;
#endif
	SDL_RenderPresent(renderer);
#endif
}

#endif /* !__PSP__ */

#ifdef SEGASONIC_CONSOLE
/* ---- the CONTROLS screen's keys and buttons: Kenney's Input Prompts Pixel (CC0), 16 x 16 tiles ---- */

typedef struct
{
	int what;      /* an SDL_Scancode or an SDL_GameControllerButton */
	uint8_t row, column, tiles;    /* where in the sheet, and how many tiles wide */
} prompt;

static const prompt key_prompts[] = {
	{ SDL_SCANCODE_ESCAPE, 0, 17, 1 }, { SDL_SCANCODE_F1, 0, 18, 1 }, { SDL_SCANCODE_F2, 0, 19, 1 },
	{ SDL_SCANCODE_F3, 0, 20, 1 }, { SDL_SCANCODE_F4, 0, 21, 1 }, { SDL_SCANCODE_F5, 0, 22, 1 },
	{ SDL_SCANCODE_F6, 0, 23, 1 }, { SDL_SCANCODE_F7, 0, 24, 1 }, { SDL_SCANCODE_F8, 0, 25, 1 },
	{ SDL_SCANCODE_F9, 0, 26, 1 }, { SDL_SCANCODE_F10, 0, 27, 1 }, { SDL_SCANCODE_F11, 0, 28, 1 },
	{ SDL_SCANCODE_F12, 0, 29, 1 },
	{ SDL_SCANCODE_1, 1, 17, 1 }, { SDL_SCANCODE_2, 1, 18, 1 }, { SDL_SCANCODE_3, 1, 19, 1 },
	{ SDL_SCANCODE_4, 1, 20, 1 }, { SDL_SCANCODE_5, 1, 21, 1 }, { SDL_SCANCODE_6, 1, 22, 1 },
	{ SDL_SCANCODE_7, 1, 23, 1 }, { SDL_SCANCODE_8, 1, 24, 1 }, { SDL_SCANCODE_9, 1, 25, 1 },
	{ SDL_SCANCODE_0, 1, 26, 1 }, { SDL_SCANCODE_MINUS, 1, 27, 1 }, { SDL_SCANCODE_EQUALS, 1, 29, 1 },
	{ SDL_SCANCODE_BACKSPACE, 1, 32, 2 },
	{ SDL_SCANCODE_Q, 2, 17, 1 }, { SDL_SCANCODE_W, 2, 18, 1 }, { SDL_SCANCODE_E, 2, 19, 1 },
	{ SDL_SCANCODE_R, 2, 20, 1 }, { SDL_SCANCODE_T, 2, 21, 1 }, { SDL_SCANCODE_Y, 2, 22, 1 },
	{ SDL_SCANCODE_U, 2, 23, 1 }, { SDL_SCANCODE_I, 2, 24, 1 }, { SDL_SCANCODE_O, 2, 25, 1 },
	{ SDL_SCANCODE_P, 2, 26, 1 }, { SDL_SCANCODE_LEFTBRACKET, 2, 27, 1 }, { SDL_SCANCODE_RIGHTBRACKET, 2, 28, 1 },
	{ SDL_SCANCODE_BACKSLASH, 2, 31, 1 },
	{ SDL_SCANCODE_A, 3, 18, 1 }, { SDL_SCANCODE_S, 3, 19, 1 }, { SDL_SCANCODE_D, 3, 20, 1 },
	{ SDL_SCANCODE_F, 3, 21, 1 }, { SDL_SCANCODE_G, 3, 22, 1 }, { SDL_SCANCODE_H, 3, 23, 1 },
	{ SDL_SCANCODE_J, 3, 24, 1 }, { SDL_SCANCODE_K, 3, 25, 1 }, { SDL_SCANCODE_L, 3, 26, 1 },
	{ SDL_SCANCODE_APOSTROPHE, 3, 27, 1 }, { SDL_SCANCODE_SEMICOLON, 3, 30, 1 },
	{ SDL_SCANCODE_RETURN, 3, 32, 2 }, { SDL_SCANCODE_KP_ENTER, 3, 32, 2 },
	{ SDL_SCANCODE_Z, 4, 19, 1 }, { SDL_SCANCODE_X, 4, 20, 1 }, { SDL_SCANCODE_C, 4, 21, 1 },
	{ SDL_SCANCODE_V, 4, 22, 1 }, { SDL_SCANCODE_B, 4, 23, 1 }, { SDL_SCANCODE_N, 4, 24, 1 },
	{ SDL_SCANCODE_M, 4, 25, 1 }, { SDL_SCANCODE_COMMA, 4, 26, 1 }, { SDL_SCANCODE_PERIOD, 4, 27, 1 },
	{ SDL_SCANCODE_SLASH, 4, 29, 1 },
	{ SDL_SCANCODE_UP, 4, 30, 1 }, { SDL_SCANCODE_RIGHT, 4, 31, 1 }, { SDL_SCANCODE_DOWN, 4, 32, 1 },
	{ SDL_SCANCODE_LEFT, 4, 33, 1 },
	{ SDL_SCANCODE_LALT, 5, 17, 2 }, { SDL_SCANCODE_RALT, 5, 17, 2 }, { SDL_SCANCODE_TAB, 5, 19, 2 },
	{ SDL_SCANCODE_DELETE, 5, 21, 2 }, { SDL_SCANCODE_END, 5, 23, 2 },
	{ SDL_SCANCODE_LCTRL, 6, 17, 2 }, { SDL_SCANCODE_RCTRL, 6, 17, 2 }, { SDL_SCANCODE_CAPSLOCK, 6, 19, 2 },
	{ SDL_SCANCODE_HOME, 6, 21, 2 }, { SDL_SCANCODE_PAGEUP, 6, 23, 2 }, { SDL_SCANCODE_PAGEDOWN, 6, 25, 2 },
	{ SDL_SCANCODE_SPACE, 6, 32, 2 },
	{ SDL_SCANCODE_LSHIFT, 7, 17, 2 }, { SDL_SCANCODE_RSHIFT, 7, 17, 2 }, { SDL_SCANCODE_INSERT, 7, 19, 2 },
	{ SDL_SCANCODE_PAUSE, 7, 25, 2 },
};

static const prompt button_prompts[] = {
	{ SDL_CONTROLLER_BUTTON_A, 0, 4, 1 }, { SDL_CONTROLLER_BUTTON_B, 0, 5, 1 },
	{ SDL_CONTROLLER_BUTTON_X, 0, 6, 1 }, { SDL_CONTROLLER_BUTTON_Y, 0, 7, 1 },
	{ SDL_CONTROLLER_BUTTON_DPAD_UP, 1, 1, 1 }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 1, 2, 1 },
	{ SDL_CONTROLLER_BUTTON_DPAD_DOWN, 1, 3, 1 }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, 1, 4, 1 },
	{ SDL_CONTROLLER_BUTTON_BACK, 18, 4, 1 }, { SDL_CONTROLLER_BUTTON_START, 18, 5, 1 },
	{ SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 18, 7, 1 }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 18, 8, 1 },
};

#define PROMPT_SIZE  16
#define PROMPT_CLEAR 0xFFFF00FFu    /* magenta: the sheet's see-through */

static SDL_Surface *prompt_sheet;    /* input_prompts.bmp beside the executable, as ARGB */
static uint32_t controls_picture[S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT];

static void load_prompts(const char *base)
{
	char path[1024];
	SDL_Surface *loaded;

	snprintf(path, sizeof(path), "%sinput_prompts.bmp", base);
	loaded = SDL_LoadBMP(path);
	if (!loaded)
		return;    /* (CONTROLS then shows the names alone) */
	prompt_sheet = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(loaded);
}

static const prompt *find_prompt(const prompt *list, size_t count, int what)
{
	for (size_t i = 0; i < count; i++)
		if (list[i].what == what)
			return &list[i];
	return NULL;
}

/* One prompt into the picture, its top left at (x, y) */
static void draw_prompt(const prompt *icon, int x, int y)
{
	const uint32_t *sheet = (const uint32_t *)prompt_sheet->pixels;
	const int pitch = prompt_sheet->pitch / 4;

	for (int row = 0; row < PROMPT_SIZE; row++)
		for (int column = 0; column < PROMPT_SIZE * icon->tiles; column++)
		{
			const uint32_t color = sheet[(icon->row * PROMPT_SIZE + row) * pitch + icon->column * PROMPT_SIZE + column];

			if ((color | 0xFF000000u) == PROMPT_CLEAR || y + row < 0 || y + row >= S32_VIDEO_HEIGHT
				|| x + column >= S32_VIDEO_MAX_WIDTH)
				continue;
			controls_picture[(y + row) * S32_VIDEO_MAX_WIDTH + x + column] = color | 0xFF000000u;
		}
}

/* The frame with each of the shown player's actions' first two keys and first button on its line */
static const uint32_t *with_controls(const uint32_t *pixels)
{
	const action_binding *bindings = action_bindings[console_controls_player()];

	memcpy(controls_picture, pixels, sizeof(controls_picture));
	for (int action = 0; action < ACTIONS; action++)
	{
		const int y = console_controls_row(action) * 8 - 4;
		const prompt *icon, *first = NULL;
		int shown = 0;

		for (int key = 0; key < ACTION_KEYS && shown < 2; key++)
		{
			icon = find_prompt(key_prompts, SDL_arraysize(key_prompts), bindings[action].keys[key]);
			if (!icon || (first && first->row == icon->row && first->column == icon->column))
				continue;    /* (no picture, or the first key's: Enter and the keypad's) */
			draw_prompt(icon, s32_video_side() + (shown++ ? CONSOLE_CONTROLS_SECOND_X : CONSOLE_CONTROLS_KEYS_X), y);
			first = first ? first : icon;
		}
		if ((icon = find_prompt(button_prompts, SDL_arraysize(button_prompts), bindings[action].buttons[0])) != NULL)
			draw_prompt(icon, s32_video_side() + CONSOLE_CONTROLS_BUTTON_X, y);
	}
	return controls_picture;
}
#endif

/* Presentation helpers are defined below the frame callback; declare them before use. */
static void present(const uint32_t *pixels, int width);
#ifdef __PSP__
static void present_psp565(const uint16_t *pixels, int width);
#endif

/* The board's frame drawn (the console's draws WIDE's sides of a stage's map too) */
static void draw_frame(void)
{
#ifdef SEGASONIC_CONSOLE
	console_draw_frame();
#else
	s32_video_draw_frame();
#endif
}

static void on_frame_shown(void)
{
	int width;
	const uint32_t *pixels;
#ifdef __PSP__
	if (!s32_video_picture_planned())
		return;
	psp_gu_frame_ready = false;
	psp_fps_update();
	s32_psp_video_set_fps(psp_fps_value);
#ifdef SEGASONIC_CONSOLE
	/* Console control sheets need CPU readback; retain the exact software fallback there. */
	if (prompt_sheet && console_controls_row(0) >= 0)
	{
		s32_video_set_native_sprites(false);
		s32_video_set_gu_compositor(NULL, NULL);
		s32_video_set_gu_layer_targets(NULL, NULL, NULL);
	}
	else
#endif
	{
		s32_video_set_native_sprites(s32_sprite_atlas_available());
		s32_video_set_gu_compositor(psp_gu_compose, NULL);
		s32_video_set_gu_layer_targets(psp_gu_layer_targets_lock, psp_gu_layer_targets_unlock, NULL);
	}
#endif

#ifdef __PSP__
	{
		const uint64_t drawing_started = SDL_GetPerformanceCounter();
		draw_frame();
		profile_video_draw_ticks += SDL_GetPerformanceCounter() - drawing_started;
	}
#else
	draw_frame();
#endif
#ifdef __PSP__
	if (psp_gu_frame_ready)
		return; /* the native mixer has already drawn and presented this frame */
#ifdef SEGASONIC_CONSOLE
	if (prompt_sheet && console_controls_row(0) >= 0)
	{
		pixels = s32_video_frame(&width);
		if (pixels)
			present(with_controls(pixels), width);
		else
			present_psp565(s32_video_frame_psp565(&width), width);
	}
	else
		present_psp565(s32_video_frame_psp565(&width), width);
#else
	present_psp565(s32_video_frame_psp565(&width), width);
#endif
#else
	pixels = s32_video_frame(&width);
#ifdef SEGASONIC_CONSOLE
	if (prompt_sheet && console_controls_row(0) >= 0)
		pixels = with_controls(pixels);
#endif
	present(pixels, width);
#endif
}

#ifdef __PSP__
static void present_psp565(const uint16_t *pixels, int width)
{
    const uint64_t started = SDL_GetPerformanceCounter();
    if (!pixels || !s32_psp_video_present_565(pixels, width, S32_VIDEO_HEIGHT,
            S32_VIDEO_MAX_WIDTH, picture_width()))
    {
        profile_present_failures++;
        return;
    }
    const uint64_t elapsed = SDL_GetPerformanceCounter() - started;
    profile_present_render_ticks += elapsed;
    profile_present_total_ticks += elapsed;
    profile_present_calls++;
}

static void present(const uint32_t *pixels, int width)
{
    static uint16_t packed[S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT];
    const uint64_t started = SDL_GetPerformanceCounter();
    if (!pixels || width <= 0 || width > S32_VIDEO_MAX_WIDTH)
        return;
    /* Exceptional ARGB pause/controls frames use the same native GU presenter.
       Convert only visible pixels; normal gameplay already arrives as RGB565. */
    for (int y = 0; y < S32_VIDEO_HEIGHT; y++)
    {
        const uint32_t *source = pixels + (size_t)y * S32_VIDEO_MAX_WIDTH;
        uint16_t *destination = packed + (size_t)y * S32_VIDEO_MAX_WIDTH;
        for (int x = 0; x < width; x++)
        {
            const uint32_t p = source[x];
            const uint32_t green = (p >> 11) & 31u;
            destination[x] = (uint16_t)((((p >> 3) & 31u) << 11) |
                ((green << 1 | green >> 4) << 5) | ((p >> 19) & 31u));
        }
    }
    profile_present_update_ticks += SDL_GetPerformanceCounter() - started;
    profile_present_total_ticks += SDL_GetPerformanceCounter() - started;
    present_psp565(packed, width);
}
#else
static void present(const uint32_t *pixels, int width)
{
    present_pixels(pixels, width, false);
}
#endif

static void toggle_full_screen(void)
{
#ifndef __PSP__
	settings.full_screen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) == 0;
	SDL_SetWindowFullscreen(window, settings.full_screen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	settings_save();
#endif
}

/* Smooth or sharp pixels (present) */
static void set_smooth(bool smooth)
{
	(void)smooth;    /* (present picks the way each frame: the game's texture stays sharp) */
}

static void toggle_smooth(void)
{
	settings.smooth = !settings.smooth;
	set_smooth(settings.smooth);
	settings_save();
}

/* ---- the controls ---- */

static void show_mouse_speed(void)
{
#ifndef __PSP__
	char title[96];

	snprintf(title, sizeof(title), WINDOW_TITLE " - mouse %d%% (F5/F6), ball %s (F4)",
		(int)lround(settings.mouse_speed * 100), settings.ball_rolls_on ? "rolls on" : "stops with the mouse");
	SDL_SetWindowTitle(window, title);
#endif
}

static void toggle_ball_rolls_on(void)
{
	settings.ball_rolls_on = !settings.ball_rolls_on;
	show_mouse_speed();
	settings_save();
}

/* The mouse's frame on the trackball. While the hand moves, the ball turns with it; when the hand stops
   (or is lifted to start again), the ball rolls on and slows down, as the arcade's does. The right button
   is the hand resting on the ball: the ball only turns as the mouse moves. */
static void roll_ball(bool hand_on_ball)
{
	if (hand_moved || hand_on_ball || !settings.ball_rolls_on)
	{
		ball[0] = hand[0];
		ball[1] = hand[1];
	}
	else
	{
		const double speed = hypot(ball[0], ball[1]);
		const double slower = speed * settings.ball_drag - settings.ball_friction;
		const double keep = slower > 0.0 ? slower / speed : 0.0;

		ball[0] *= keep;
		ball[1] *= keep;
	}
	for (int axis = 0; axis < 2; axis++)
	{
		int whole;

		mouse_rest[axis] += ball[axis];
		whole = (int)mouse_rest[axis];
		*(axis ? &controls.roll_y[0] : &controls.roll_x[0]) += whole;
		mouse_rest[axis] -= whole;
		hand[axis] = 0.0;
	}
	hand_moved = false;
}

static void change_mouse_speed(bool faster)
{
	settings.mouse_speed *= faster ? 1.25 : 0.8;
	if (settings.mouse_speed < 0.05)
		settings.mouse_speed = 0.05;
	if (settings.mouse_speed > 4.0)
		settings.mouse_speed = 4.0;
	show_mouse_speed();
	settings_save();
}

/* the settings the picture shows, as the file has them after it was read again */
#ifdef SEGASONIC_CONSOLE
static char times_path[1024];    /* segasonic.times: TIME ATTACK's best times, written by the game */

static void load_times(void)
{
	FILE *input = fopen(times_path, "r");
	int level = 0;
	unsigned long frames = 0;
	char line[128];

	if (!input)
		return;
	while (fgets(line, sizeof(line), input))
		if (sscanf(line, " level %d = %lu", &level, &frames) == 2 && level >= 0 && level < CONSOLE_LEVELS)
			console_best_times.levels[level] = (uint32_t)frames;
		else if (sscanf(line, " run %d = %lu", &level, &frames) == 2 && level >= 0 && level < CONSOLE_LEVELS)
			console_best_times.run[level] = (uint32_t)frames;
	fclose(input);
}

static void save_times(void)
{
	FILE *output = fopen(times_path, "w");

	console_best_times.changed = false;
	if (!output)
		return;
	fputs("; TIME ATTACK's best times, in the board's frames (60 a second): the game writes this file.\n"
		"; level: each level alone; run: the best whole game, its time at each level's end\n", output);
	for (int level = 0; level < CONSOLE_LEVELS; level++)
		fprintf(output, "level %d = %lu\n", level, (unsigned long)console_best_times.levels[level]);
	for (int level = 0; level < CONSOLE_LEVELS; level++)
		fprintf(output, "run %d = %lu\n", level, (unsigned long)console_best_times.run[level]);
	fclose(output);
}

/* The console's OPTIONS show the window's settings as they are */
static void tell_console_settings(void)
{
	console_window_settings.window_scale = (int)lround(settings.window_scale);
	console_window_settings.full_screen = settings.full_screen;
	console_window_settings.smooth = settings.smooth;
	console_window_settings.bilinear = settings.bilinear;
	console_window_settings.crt = settings.crt;
	console_window_settings.wide = settings.wide;
	console_window_settings.psp_filter = (int)lround(settings.psp_filter);
	console_window_settings.volume = (int)lround(settings.volume * 5.0);
	console_window_settings.title_music = (int)settings.title_music;
	console_window_settings.continues = (int)settings.continues;
	console_window_settings.changed = false;
}
#endif

/* A stick's axis (-32768..32767) as -1..1 with a dead zone: nothing within STICK_ROLL_DEAD of the center, and the
   rest of the throw spread over what is left (the PSP's stick rests off center and drifts) */
#define STICK_ROLL_DEAD 12000
static double stick_axis(int value)
{
	const int magnitude = value < 0 ? -value : value;
	double scaled;

	if (magnitude <= STICK_ROLL_DEAD)
		return 0.0;
	scaled = (double)(magnitude - STICK_ROLL_DEAD) / (32767.0 - STICK_ROLL_DEAD);
	if (scaled > 1.0)
		scaled = 1.0;
	return value < 0 ? -scaled : scaled;
}

#ifdef SEGASONIC_HANDHELD
/* A game device's build (the Switch's, a handheld's, Android's): one screen and the device's own controls, so
   the picture is fixed, the whole screen and smooth pixels, whatever segasonic.ini says; OPTIONS has no
   VIDEO page (console.c) */
static void fix_settings(void)
{
#ifdef __PSP__
	/* (the PSP's 480 x 272: the 4:3 picture between bars, or WIDE's 416 x 224 nearly all of it, which
	   costs a third more to draw: wide in segasonic.ini, SELECT+L; the GPU smooths the picture's pixels) */
	settings.full_screen = true;
	settings.smooth = false;
	settings.bilinear = true;
	settings.crt = false;
	s32_psp_video_set_filter((int)lround(settings.psp_filter));
	return;
#elif defined(SEGASONIC_SCREEN_WIDE)
	settings.wide = true;     /* (a 16:9 screen: the Switch's; a phone's, wider) */
#else
	settings.wide = false;    /* (a 4:3 one: the game's own picture, twice its size on a handheld's 640 x 480) */
#endif
	settings.full_screen = true;
	settings.smooth = true;
	settings.bilinear = false;
	settings.crt = false;
}
#endif

static void apply_settings(void)
{
#ifdef SEGASONIC_HANDHELD
	fix_settings();
	set_smooth(settings.smooth);
#else
	const bool full = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;

	set_smooth(settings.smooth);
	if (full != settings.full_screen)
		SDL_SetWindowFullscreen(window, settings.full_screen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	if (settings.window_scale != shown_scale || picture_width() != shown_width)
	{
		shown_scale = settings.window_scale;
		shown_width = picture_width();
		SDL_SetWindowSize(window, (int)(picture_width() * window_scale_that_fits()),
			(int)(S32_VIDEO_HEIGHT * window_scale_that_fits()));
	}
#endif
	show_mouse_speed();
#ifdef SEGASONIC_CONSOLE
	console_jingle_program((int)settings.sega_jingle_program, (int)settings.sega_jingle_layer);
	tell_console_settings();
#endif
}

#ifdef __ANDROID__
/* Android's own: the fingers on the touch controls; the game going to the background, where Android may
   end it, so what it keeps is written then */
static void android_event(const SDL_Event *event)
{
	touch_event(event);
	if (event->type == SDL_APP_WILLENTERBACKGROUND)
		save_eeprom();
}
#endif

static void read_events(void)
{
	SDL_Event event;

	while (SDL_PollEvent(&event))
	{
#ifdef SEGASONIC_HANDHELD_KEYS
		handheld_event(&event);
#endif
#ifdef __ANDROID__
		android_event(&event);
#endif
		switch (event.type)
		{
			case SDL_QUIT:
				longjmp(finished, 1);
#if defined(__ANDROID__) && defined(SEGASONIC_CONSOLE)
			case SDL_APP_WILLENTERBACKGROUND:
				if (console_in_game())
					pause_requested = true;    /* (back in the game: it waits, paused) */
				break;
#endif
			case SDL_MOUSEMOTION:
#ifdef SEGASONIC_CONSOLE
				if (!mouse_held)
					break;
#endif
				/* the board's X counts the other way (MAME reverses it) */
				hand[0] -= event.motion.xrel * settings.mouse_speed;
				hand[1] += event.motion.yrel * settings.mouse_speed;
				hand_moved = true;
				break;
			case SDL_KEYDOWN:
				if (event.key.repeat)
					break;
#ifdef SEGASONIC_CONSOLE
				if (console_controls_waiting() >= 0)
				{
					/* CONTROLS waits for a key: this one (Escape leaves the action as it was) */
					if (event.key.keysym.sym != SDLK_ESCAPE)
						actions_bind_key(console_controls_player(), console_controls_waiting(), event.key.keysym.scancode);
					console_controls_bound();
					bound_now = true;
					break;
				}
#endif
#ifndef SEGASONIC_CONSOLE
				if (event.key.keysym.sym == SDLK_ESCAPE)
					longjmp(finished, 1);    /* (the console's back and pause are actions: actions.c) */
#endif
				if (event.key.keysym.sym == SDLK_F11
					|| (event.key.keysym.sym == SDLK_RETURN && (event.key.keysym.mod & KMOD_ALT)))
					toggle_full_screen();
				if (event.key.keysym.sym == SDLK_F3)
					toggle_smooth();
				if (event.key.keysym.sym == SDLK_F4)
					toggle_ball_rolls_on();
#ifdef SEGASONIC_CONSOLE
				if (event.key.keysym.sym == SDLK_F7 || event.key.keysym.sym == SDLK_F8)
					console_debug_section(event.key.keysym.sym == SDLK_F8 ? 1 : -1);
#endif
				if (event.key.keysym.sym == SDLK_F5 || event.key.keysym.sym == SDLK_F6)
					change_mouse_speed(event.key.keysym.sym == SDLK_F6);
				break;
#ifdef SEGASONIC_CONSOLE
			case SDL_MOUSEBUTTONDOWN:
#ifndef __PSP__
				if (!mouse_held)
				{
					mouse_held = true;
					mouse_click_taken = true;
					SDL_SetRelativeMouseMode(SDL_TRUE);
				}
#endif
				break;
			case SDL_MOUSEBUTTONUP:
				if (mouse_click_taken && SDL_GetMouseState(NULL, NULL) == 0)
					mouse_click_taken = false;
				break;
			case SDL_CONTROLLERBUTTONDOWN:
#ifdef __PSP__
				/* SELECT with L still toggles WIDE. SELECT+R no longer changes picture cadence:
				   every emulated frame now submits a new picture. */
				{
					SDL_GameController *pad = SDL_GameControllerFromInstanceID(event.cbutton.which);

					if (pad && SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK)
						&& event.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER)
					{
						settings.wide = !settings.wide;
						settings_save();
					}
				}
#endif
				if (console_controls_waiting() >= 0)
				{
					actions_bind_button(console_controls_player(), console_controls_waiting(),
						(SDL_GameControllerButton)event.cbutton.button);
#ifdef SEGASONIC_HANDHELD
					S32_LOG( "CONTROLS: player %d, action %d: %s\n", console_controls_player() + 1,
						console_controls_waiting(),
						SDL_GameControllerGetStringForButton((SDL_GameControllerButton)event.cbutton.button));
					log_written();
#endif
					console_controls_bound();
					bound_now = true;
				}
				break;
#endif
			case SDL_CONTROLLERDEVICEADDED:
				for (int player = 0; player < PLAYERS; player++)
					if (!controllers[player])
					{
						controllers[player] = SDL_GameControllerOpen(event.cdevice.which);
						break;
					}
				break;
			case SDL_CONTROLLERDEVICEREMOVED:
				for (int player = 0; player < PLAYERS; player++)
					if (controllers[player]
						&& SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controllers[player])) == event.cdevice.which)
					{
						SDL_GameControllerClose(controllers[player]);
						controllers[player] = NULL;
					}
				break;
			default:
				break;
		}
	}
}

/* the state of every control once a frame, where the board reads them */
static void on_controls_update(void)
{
	const Uint8 *keys = SDL_GetKeyboardState(NULL);
	Uint32 mouse = SDL_GetMouseState(NULL, NULL);
	s32_inputs *input = &s32_board.input;

	read_events();
#ifdef SEGASONIC_CONSOLE
	if (!mouse_held || mouse_click_taken)
		mouse = 0;    /* (the pointer's, or the click that took the mouse) */
#endif
	roll_ball((mouse & SDL_BUTTON_RMASK) != 0);
#ifndef SEGASONIC_CONSOLE
	controls.roll_x[0] += (keys[SDL_SCANCODE_LEFT] - keys[SDL_SCANCODE_RIGHT]) * (int)lround(settings.key_roll);
	controls.roll_y[0] += (keys[SDL_SCANCODE_DOWN] - keys[SDL_SCANCODE_UP]) * (int)lround(settings.key_roll);
	controls.button[0] = keys[SDL_SCANCODE_Z] || keys[SDL_SCANCODE_SPACE] || (mouse & SDL_BUTTON_LMASK);
	controls.button[1] = controls.button[2] = false;
#endif
	for (int player = 0; player < PLAYERS; player++)
	{
		controls.coin[player] = keys[SDL_SCANCODE_5 + player] != 0;
		controls.start[player] = keys[SDL_SCANCODE_1 + player] != 0;
	}
#ifdef SEGASONIC_CONSOLE
	/* the console: each player's keys and game controller (controls.ini) roll their trackball and press
	   their button. Start is their start, but in a stage start and back pause it, unless the player's start
	   prompt is up (to join, or a continue's count); back elsewhere goes back (the title's menu, OPTIONS:
	   Escape never closes the console's window) */
#ifdef SEGASONIC_TOUCH
	actions_touch(touch_held());
#endif
	actions_read(controllers);
	if (console_controls_defaults())
		actions_defaults(console_controls_player());
	if (bound_now)
	{
		bound_now = false;
		actions_forget_pressed();    /* (the key the CONTROLS screen took acts no more this frame) */
	}
	for (int player = 0; player < PLAYERS; player++)
	{
		SDL_GameController *pad = controllers[player];

		controls.roll_x[player] += (actions_holds(player, pad, ACTION_LEFT) - actions_holds(player, pad, ACTION_RIGHT))
			* (int)lround(settings.key_roll);
		controls.roll_y[player] += (actions_holds(player, pad, ACTION_DOWN) - actions_holds(player, pad, ACTION_UP))
			* (int)lround(settings.key_roll);
		controls.button[player] = actions_holds(player, pad, ACTION_JUMP);
		if (!console_in_game() || console_start_prompted(player))
			controls.start[player] |= (actions_player_held(player) & ACTION_BIT(ACTION_START)) != 0;
		else if (actions_player_pressed(player) & PAUSE_ACTIONS)
			pause_requested = true;
	}
#ifdef SEGASONIC_TOUCH
	{
		/* the touch screen's stick rolls player 1's trackball as a game controller's left stick, its A jumps */
		int lean_x, lean_y;

		touch_stick(&lean_x, &lean_y);
		controls.roll_x[0] -= (int)lround((double)lean_x / TOUCH_STICK_FULL * settings.stick_roll);
		controls.roll_y[0] += (int)lround((double)lean_y / TOUCH_STICK_FULL * settings.stick_roll);
		controls.button[0] |= (touch_held() & ACTION_BIT(ACTION_JUMP)) != 0;
	}
#endif
	controls.button[0] |= (mouse & SDL_BUTTON_LMASK) != 0;
	if (!console_in_game() && (actions_pressed() & ACTION_BIT(ACTION_BACK)))
		console_back();
	console_actions(actions_pressed(), actions_held());
	s32_video_set_wide(console_wide_now());    /* (this frame's sprites and picture) */
#endif
	controls.service = keys[SDL_SCANCODE_9] != 0;
	controls.test = keys[SDL_SCANCODE_F2] != 0;
	for (int player = 0; player < PLAYERS; player++)
	{
		SDL_GameController *pad = controllers[player];

		if (!pad)
			continue;
		controls.roll_x[player] -= (int)lround(stick_axis(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX)) * settings.stick_roll);
		controls.roll_y[player] += (int)lround(stick_axis(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY)) * settings.stick_roll);
#ifndef SEGASONIC_CONSOLE
		controls.button[player] |= SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_A) != 0;
		controls.start[player] |= SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_START) != 0;
		controls.coin[player] |= SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK) != 0;
#endif
	}

	/* the board's ports are active low: a cleared bit is a pressed button */
	input->port_a = (uint8_t)(0xff & ~(controls.button[0] ? 0x01 : 0) & ~(controls.button[2] ? 0x04 : 0));
	input->port_b = (uint8_t)(0xff & ~(controls.button[1] ? 0x01 : 0));
	input->port_e = (uint8_t)(0xff
		& ~(controls.service ? 0x01 : 0) & ~(controls.test ? 0x02 : 0)
		& ~(controls.coin[0] ? 0x04 : 0) & ~(controls.coin[1] ? 0x08 : 0) & ~(controls.coin[2] ? 0x40 : 0)
		& ~(controls.start[0] ? 0x10 : 0) & ~(controls.start[1] ? 0x20 : 0) & ~(controls.start[2] ? 0x80 : 0));
	for (int player = 0; player < PLAYERS; player++)
	{
		input->trackball_x[player] = (uint16_t)(input->trackball_x[player] + controls.roll_x[player]);
		input->trackball_y[player] = (uint16_t)(input->trackball_y[player] + controls.roll_y[player]);
		controls.roll_x[player] = controls.roll_y[player] = 0;
	}
}

/* ---- the sound ---- */

static void keep(resampler *chip, const int32_t *samples, size_t count)
{
	if (chip->count + count > chip->capacity)
	{
		chip->capacity = (chip->count + count) * 2;
		chip->samples = (int32_t *)realloc(chip->samples, chip->capacity * 2 * sizeof(int32_t));
	}
	memcpy(chip->samples + chip->count * 2, samples, count * 2 * sizeof(int32_t));
	chip->count += count;
}

/* the chip's output at the next output sample, between the two samples around it */
static void sample_at(const resampler *chip, uint32_t position, int32_t out[2])
{
	const size_t index = position >> 16;
	const int64_t fraction = position & 0xffff;

	for (int side = 0; side < 2; side++)
	{
		const int32_t here = chip->samples[index * 2 + side];
		const int32_t next = chip->samples[(index + 1) * 2 + side];

		out[side] = here + (int32_t)(((int64_t)(next - here) * fraction) >> 16);
	}
}

static void drop_used(resampler *chip)
{
	const size_t used = chip->position >> 16;

	if (!used)
		return;
	memmove(chip->samples, chip->samples + used * 2, (chip->count - used) * 2 * sizeof(int32_t));
	chip->count -= used;
	chip->position -= (uint32_t)(used << 16);
}

/* the frame's samples of the three chips, mixed as MAME's routes do (each YM3438 at 0.30, the RF5C68
   at 0.40) at OUTPUT_RATE, at the settings' volume (as 15-bit gains) */

static void play_frame(void)
{
	static int16_t mix[OUTPUT_RATE / 20 * 2];
	size_t made = 0;
	const int64_t fm_gain = (int64_t)(settings.volume * 0.30 * 32768.0 + 0.5);
	const int64_t pcm_gain = (int64_t)(settings.volume * 0.40 * 32768.0 + 0.5);

	s32_fm_half_rate = settings.fm_half_rate;
#ifdef __PSP__
	if (settings.fm_half_rate)
		s32_fm_half_rate = 2;    /* PSP: render FM once per four samples (clocking stays exact) */
#endif
#ifdef __PSP__
	/* The FM, the PCM and the mix are made on the Media Engine: this frame posts the job that mixes the frame before's
	   samples, and takes the result of the job before it (so the sound is one more frame late, and nothing waits) */
	{
		const uint64_t audio_chips_started = SDL_GetPerformanceCounter();
		s32_mix_job job;
		uint64_t output_started;
		uint32_t got;

		sound_chips_end_frame(s32_board.cycles);
		sound_chips_mix_ends(job.upto);
		job.fm_gain = (int32_t)fm_gain;
		job.pcm_gain = (int32_t)pcm_gain;
		job.fm_step = chips[0].step;
		job.pcm_step = chips[2].step;
		job.limit = OUTPUT_RATE / 20;
		s32_mix_me_post(&job);
		got = s32_mix_me_take(mix);
		profile_audio_chip_ticks += SDL_GetPerformanceCounter() - audio_chips_started;
		if (got)
		{
			output_started = SDL_GetPerformanceCounter();
			psp_audio_submit(mix, got);
			profile_audio_output_ticks += SDL_GetPerformanceCounter() - output_started;
		}
		return;
	}
#else
	sound_chips_end_frame(s32_board.cycles);
	for (int chip = 0; chip < 3; chip++)
	{
		size_t count;
		const int32_t *samples = sound_chips_frame_samples(chip, &count);
		keep(&chips[chip], samples, count);
	}
#endif
#ifdef __PSP__
	{
		const uint64_t audio_mix_started = SDL_GetPerformanceCounter();
		uint64_t audio_output_ticks = 0;
#endif
	while (made < OUTPUT_RATE / 20)
	{
		int32_t fm0[2], fm1[2], pcm[2];

		if ((uint64_t)chips[0].position + 0x10000 >= (uint64_t)chips[0].count << 16
			|| (uint64_t)chips[1].position + 0x10000 >= (uint64_t)chips[1].count << 16
			|| (uint64_t)chips[2].position + 0x10000 >= (uint64_t)chips[2].count << 16)
			break;
		sample_at(&chips[0], chips[0].position, fm0);
		sample_at(&chips[1], chips[1].position, fm1);
		sample_at(&chips[2], chips[2].position, pcm);
		for (int side = 0; side < 2; side++)
		{
			const int64_t value = (fm_gain * (fm0[side] + fm1[side]) + pcm_gain * pcm[side]) >> 15;

			mix[made * 2 + side] = (int16_t)(value > 32767 ? 32767 : (value < -32768 ? -32768 : value));
		}
		for (int chip = 0; chip < 3; chip++)
			chips[chip].position += chips[chip].step;
		made++;
	}
	for (int chip = 0; chip < 3; chip++)
		drop_used(&chips[chip]);
#ifdef __PSP__
	{
		const uint64_t output_started = SDL_GetPerformanceCounter();
		psp_audio_submit(mix, made);
		audio_output_ticks = SDL_GetPerformanceCounter() - output_started;
		profile_audio_output_ticks += audio_output_ticks;
	}
#else
	if (audio && SDL_GetQueuedAudioSize(audio) < (Uint32)(OUTPUT_RATE / 60 * 4 * QUEUE_FRAMES_MAX))
		SDL_QueueAudio(audio, mix, (Uint32)(made * 2 * sizeof(int16_t)));
#endif
#ifdef __PSP__
		{
			const uint64_t total_ticks = SDL_GetPerformanceCounter() - audio_mix_started;
			profile_audio_mix_ticks += total_ticks > audio_output_ticks ? total_ticks - audio_output_ticks : 0;
		}
	}
#endif
}

#ifdef SEGASONIC_CONSOLE
/* ---- the console's pause ---- */

#ifdef __PSP__
static uint32_t *pause_picture; /* the 364 KiB pause snapshot is needed only while the pause menu is open */
#else
static uint32_t pause_picture[S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT];
#endif
static bool pause_picture_valid;

static bool ensure_pause_picture(void)
{
#ifdef __PSP__
	if (!pause_picture)
		pause_picture = (uint32_t *)malloc((size_t)S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * sizeof(*pause_picture));
	return pause_picture != NULL;
#else
	return true;
#endif
}

static void present_pause_picture(int *width)
{
#ifdef __PSP__
	if (pause_picture && pause_picture_valid)
		present(pause_picture, *width);
	else
	{
		const uint16_t *pixels = s32_video_frame_psp565(width);
		present_psp565(pixels, *width);
	}
#else
	present(pause_picture, *width);
#endif
}

/* The frame as it stands in grey, with "PAUSE" in the game's font in colour on top: the frame is drawn
   again with the word on the text layer, and the pixels that change are the word's */
static bool draw_pause_picture(int *width)
{
	const uint32_t *pixels;

	pause_picture_valid = false;
	if (!ensure_pause_picture())
	{
		draw_frame();
		return false;
	}
	draw_frame();
	pixels = s32_video_frame(width);
	if (!pixels)
		return false;
	memcpy(pause_picture, pixels, (size_t)S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * sizeof(*pause_picture));
	console_pause_text(true);
	draw_frame();
	pixels = s32_video_frame(width);
	for (size_t i = 0; i < (size_t)S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT; i++)
	{
		const uint32_t color = pause_picture[i];
		uint32_t grey;

		if (pixels[i] != color)
		{
			pause_picture[i] = pixels[i];
			continue;
		}
		grey = ((((color >> 16) & 0xFF) * 77 + ((color >> 8) & 0xFF) * 150 + (color & 0xFF) * 29) >> 8) * 3 / 4;
		pause_picture[i] = 0xFF000000u | (grey << 16) | (grey << 8) | grey;
	}
	console_pause_text(false);
	draw_frame();
	pause_picture_valid = true;
	return true;
}

#ifdef SEGASONIC_PAUSE_EXIT
/* The pause's choice under a finger at (x, y) (SDL's, 0 to 1 across the screen), or -1: a choice's row and
   half a row over and under it, across the picture's middle half */
static int pause_item_at(float x, float y)
{
	int out_width = 0, out_height = 0;
	double column, row;

	SDL_GetRendererOutputSize(renderer, &out_width, &out_height);
	if (picture_shown.w <= 0 || picture_shown.h <= 0)
		return -1;
	column = (x * out_width - picture_shown.x) / picture_shown.w;
	row = (y * out_height - picture_shown.y) / picture_shown.h * S32_VIDEO_HEIGHT / 8.0;
	if (column < 0.25 || column > 0.75)
		return -1;
	for (int item = 0; item < CONSOLE_PAUSE_ITEMS; item++)
		if (fabs(row - (CONSOLE_PAUSE_MENU_ROW + 2.0 * item + 0.5)) <= 1.0)
			return item;
	return -1;
}
#endif

/* The actions start or back in a stage: the game stops, its sound too, until one of them is pressed
   again. The mouse is the pointer again (the window's close button, another window), until a click in
   the window takes it back. Android's (SEGASONIC_PAUSE_EXIT) has its choices: CONTINUE, or EXIT, which
   ends the game as the title's EXIT does elsewhere */
static void run_pause(void)
{
	int width;
	SDL_Event event;
	bool paused = true;
#ifdef SEGASONIC_PAUSE_EXIT
	int choice = CONSOLE_PAUSE_CONTINUE, picked = -1;
#endif

	pause_requested = false;
#ifdef SEGASONIC_HANDHELD_KEYS
	save_handheld_settings();
#endif
	mouse_held = false;    /* (a click takes it again) */
#ifndef __PSP__
	SDL_SetRelativeMouseMode(SDL_FALSE);
#endif
#ifdef __PSP__
	psp_audio_pause();
#else
	if (audio)
		SDL_PauseAudioDevice(audio, 1);
#endif
#ifdef SEGASONIC_PAUSE_EXIT
	console_pause_choice(choice);
#endif
	(void)draw_pause_picture(&width);
	present_pause_picture(&width);
	while (paused)
	{
		while (SDL_PollEvent(&event))
		{
			if (event.type == SDL_QUIT)
				longjmp(finished, 1);
#ifdef SEGASONIC_HANDHELD_KEYS
			handheld_event(&event);
#endif
#ifdef __ANDROID__
			android_event(&event);
#endif
			if (event.type == SDL_KEYDOWN && !event.key.repeat && (event.key.keysym.sym == SDLK_F11
				|| (event.key.keysym.sym == SDLK_RETURN && (event.key.keysym.mod & KMOD_ALT))))
			{
				toggle_full_screen();
				present_pause_picture(&width);
			}
			if (event.type == SDL_WINDOWEVENT)
				present_pause_picture(&width);
#ifdef SEGASONIC_TOUCH
			if (event.type == SDL_FINGERDOWN || event.type == SDL_FINGERUP)
				present_pause_picture(&width);    /* (START lit while a finger is on it) */
#endif
#ifdef SEGASONIC_PAUSE_EXIT
			if (event.type == SDL_FINGERDOWN && pause_item_at(event.tfinger.x, event.tfinger.y) >= 0)
				picked = pause_item_at(event.tfinger.x, event.tfinger.y);    /* (a choice touched: picked) */
#endif
		}
#ifdef SEGASONIC_TOUCH
		actions_touch(touch_held());
#endif
		actions_read(controllers);
		if (actions_pressed() & PAUSE_ACTIONS)
			paused = false;
#ifdef SEGASONIC_PAUSE_EXIT
		/* up and down move to a choice, accept picks it; CONTINUE goes on once the button that picked it is let
		   go (held into the stage, it would jump) */
		if (actions_pressed() & (ACTION_BIT(ACTION_UP) | ACTION_BIT(ACTION_DOWN)))
		{
			choice = (actions_pressed() & ACTION_BIT(ACTION_UP)) ? CONSOLE_PAUSE_CONTINUE : CONSOLE_PAUSE_EXIT;
			console_pause_choice(choice);
			(void)draw_pause_picture(&width);
			present_pause_picture(&width);
		}
		if (picked < 0 && (actions_pressed() & ACTION_BIT(ACTION_ACCEPT)))
			picked = choice;
		if (picked == CONSOLE_PAUSE_EXIT)
			longjmp(finished, 1);
		if (picked == CONSOLE_PAUSE_CONTINUE && !(actions_held() & ACTION_BIT(ACTION_ACCEPT)))
			paused = false;
#endif
		SDL_Delay(16);
	}
#ifdef __PSP__
	psp_audio_resume();
#else
	if (audio)
	{
		SDL_ClearQueuedAudio(audio);
		SDL_PauseAudioDevice(audio, 0);
	}
#endif
#ifdef __PSP__
	free(pause_picture);
	pause_picture = NULL;
	pause_picture_valid = false;
#endif
	next_frame = SDL_GetPerformanceCounter();    /* (the time paused is not owed) */
}
#endif

/* ---- the frame ---- */

static void wait_for_frame(void)
{
#ifdef __PSP__
	/* Keep the fixed-rate simulation phase-locked to the LCD when it finishes
	   early. If it has already missed one or more refreshes, do not idle for
	   another VBlank; the GE swap itself remains VBlank-scheduled. */
	s32_psp_video_wait_for_vblank_if_early();
#else
	const uint64_t frequency = SDL_GetPerformanceFrequency();
	uint64_t now = SDL_GetPerformanceCounter();

	next_frame += frequency / S32_FRAME_RATE;
	if (now > next_frame + frequency / 4)
		next_frame = now;    /* far behind (the window was moved, the machine was busy): start over */
	while ((now = SDL_GetPerformanceCounter()) < next_frame)
	{
		const uint64_t left = (next_frame - now) * 1000 / frequency;
		if (left > 2)
			SDL_Delay((Uint32)(left - 1));
	}
#endif
}

#ifdef SEGASONIC_HANDHELD
/* ---- a game device's log (stderr: segasonic.log): what SDL found, the frames' pace, the buttons' numbers ---- */

/* Handhelds' own buttons as SDL's game controller has them, where SDL does not know them. Anbernic's H700
   consoles show theirs as a joystick, "ANBERNIC-keys" (gpio-keys: bus 0x19, vendor and product 1, version
   0x100), numbered as Anbernic's SDL 2.0.12 numbers them: the RG40XX H's as its controls test found them,
   button by button (the d-pad a hat, the sticks four axes; MENU is guide, button 8) */
static const char *const device_mappings[] = {
	"19000000010000000100000000010000,ANBERNIC-keys,a:b0,b:b1,x:b3,y:b2,leftshoulder:b4,rightshoulder:b10,"
	"lefttrigger:b5,righttrigger:b11,back:b6,start:b7,guide:b8,dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
	"leftx:a0,lefty:a1,rightx:a2,righty:a3,leftstick:b9,rightstick:b12,platform:Linux,",
};

static uint64_t pace_start, pace_work_ticks, pace_work_most, pace_frame_start;
static uint64_t pace_work_samples[512];
static size_t pace_work_sample_count;
static uint64_t pace_missed_deadlines;
static int pace_frames;

static int compare_pace_ticks(const void *left, const void *right)
{
    const uint64_t a = *(const uint64_t *)left;
    const uint64_t b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

/* The log on the card as it is written: a handheld is often left with its reset button */
static void log_written(void)
{
#if defined(__PSP__) && !S32_LOGGING
	return;    /* (the release has no log file: stderr is not a file, so nothing to flush or sync) */
#endif
	fflush(stderr);
#if !defined(_WIN32) && !defined(__SWITCH__)
	fsync(fileno(stderr));
#endif
}

/* The mappings as a hint before SDL starts: the game controllers it finds then are opened as such (added
   after, a joystick already there stays a joystick until it is plugged in again, as SDL 2.0.12 does) */
static void add_device_mappings(void)
{
	static char mappings[2048];

	mappings[0] = '\0';
	for (size_t mapping = 0; mapping < SDL_arraysize(device_mappings); mapping++)
	{
		SDL_strlcat(mappings, device_mappings[mapping], sizeof(mappings));
		SDL_strlcat(mappings, "\n", sizeof(mappings));
	}
	SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG, mappings);
}

#ifdef SEGASONIC_HANDHELD_KEYS
/* A handheld's own keys, as its firmware's games have them: MENU leaves the game (the joystick's own button,
   whatever the mapping makes of the rest; the Switch's HOME leaves it there), the volume keys turn the
   game's volume (OPTIONS' VOLUME), a step of ten a press. They come as keys or as joystick buttons the
   mapping has not: the log says which */
static void handheld_event(const SDL_Event *event)
{
	int step = 0;

	if (event->type == SDL_JOYBUTTONDOWN && event->jbutton.button == HANDHELD_MENU_BUTTON)
		longjmp(finished, 1);
	if (event->type == SDL_KEYDOWN && !event->key.repeat)
	{
		S32_LOG( "key: %s\n", SDL_GetKeyName(event->key.keysym.sym));
		step = event->key.keysym.sym == SDLK_VOLUMEUP ? 1 : (event->key.keysym.sym == SDLK_VOLUMEDOWN ? -1 : 0);
	}
	if (event->type == SDL_JOYBUTTONDOWN && event->jbutton.button > 12)
		S32_LOG( "joystick button: %d\n", event->jbutton.button);    /* (one the mapping has not) */
	if (step)
	{
		const long volume = lround(settings.volume * 5.0) + step;

		settings.volume = (volume < 0 ? 0 : (volume > 10 ? 10 : volume)) / 5.0;
		settings_unsaved = true;    /* (written at the pause or at the end: a write to the card holds frames) */
		S32_LOG( "volume: %ld\n", lround(settings.volume * 5.0));
	}
}

/* The volume the keys turned, into segasonic.ini, where a moment's wait does not show */
static void save_handheld_settings(void)
{
	if (!settings_unsaved)
		return;
	settings_save();
	settings_unsaved = false;
}
#endif

static void log_device(void)
{
	SDL_version linked;
	SDL_RendererInfo info;
	int width = 0, height = 0;

	SDL_GetVersion(&linked);
#ifdef __PSP__
	S32_LOG( "SDL %d.%d.%d, video native PSP sceGu (SDL video disabled), audio native PSP sceAudio\n",
		linked.major, linked.minor, linked.patch);
    S32_LOG( "PSP video: native GU; triple PSM_5650 framebuffers; async NEXTVSYNC presentation; GE textured-quad scaling; source-texture FPS HUD\n");
    S32_LOG( "PSP LCD: 480 x 272; game image fit: %d x %d; aspect ratio preserved\n",
        picture_width(), S32_VIDEO_HEIGHT);
#else
	S32_LOG( "SDL %d.%d.%d, video %s, audio %s\n", linked.major, linked.minor, linked.patch,
		SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "none",
		SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "none");
#endif
	if (renderer && SDL_GetRendererInfo(renderer, &info) == 0)
	{
		SDL_GetRendererOutputSize(renderer, &width, &height);
		S32_LOG( "renderer %s, screen %d x %d\n", info.name, width, height);
#ifdef __PSP__
		S32_LOG( "renderer flags 0x%X (accelerated %s, vsync %s), LCD nominal %.2f Hz\n", info.flags,
			(info.flags & SDL_RENDERER_ACCELERATED) ? "yes" : "no",
			(info.flags & SDL_RENDERER_PRESENTVSYNC) ? "enabled" : "not reported", sceDisplayGetFramePerSec());
#endif
	}
	for (int index = 0; index < SDL_NumJoysticks(); index++)
	{
		char guid[64];

		SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(index), guid, sizeof(guid));
		S32_LOG( "joystick %d: %s, %s, %s\n", index, SDL_JoystickNameForIndex(index), guid,
			SDL_IsGameController(index) ? "a game controller" : "no game controller mapping");
	}
#ifdef __PSP__
	S32_LOG( "settings: presentation target %u Hz (effective period %u), emulation %d Hz, fm_half_rate %d, wide %d, volume %.1f\n",
		(unsigned)psp_frame_pacer.presentation_rate,
        (unsigned)s32_psp_frame_pacer_effective_period(&psp_frame_pacer),
		S32_FRAME_RATE, (int)settings.fm_half_rate, (int)settings.wide, settings.volume);
#endif
#ifdef SEGASONIC_TOUCH
	S32_LOG( "touch screens: %d\n", SDL_GetNumTouchDevices());
#endif
	log_written();
}


/* Every 5 seconds: emulation rate and the complete per-frame work distribution
   (average, p99, maximum and missed 60Hz work deadlines). */
#if S32_LOGGING
static void log_pace(bool frame_made)
{
	const uint64_t now = SDL_GetPerformanceCounter(), frequency = SDL_GetPerformanceFrequency();

	if (!frame_made)
	{
		pace_frame_start = now;    /* (after the wait: the next frame starts) */
		return;
	}
	if (!pace_start)
		pace_start = now;
	if (pace_frame_start)
	{
		const uint64_t work = now - pace_frame_start;
#ifdef __PSP__
        s32_psp_frame_pacer_record_work(&psp_frame_pacer, work, frequency);
#endif
		pace_work_ticks += work;
		if (work > pace_work_most)
			pace_work_most = work;
        if (pace_work_sample_count < SDL_arraysize(pace_work_samples))
            pace_work_samples[pace_work_sample_count++] = work;
        if (work > frequency / S32_FRAME_RATE)
            pace_missed_deadlines++;
	}
	/* Use elapsed wall time, not a fixed frame count: a slow build must not make each report take 10 seconds. */
	pace_frames++;
	if (now - pace_start >= frequency * 5)
	{
		const double elapsed_seconds = (double)(now - pace_start) / (double)frequency;
        uint64_t p99_ticks = 0;
        if (pace_work_sample_count)
        {
            const size_t p99_index = (pace_work_sample_count * 99u + 99u) / 100u - 1u;
            qsort(pace_work_samples, pace_work_sample_count, sizeof(pace_work_samples[0]), compare_pace_ticks);
            p99_ticks = pace_work_samples[p99_index];
        }
        S32_LOG( "%.1f emulated game frames/s (target %d; %.2f ms wall/frame); work avg/p99/max %.1f/%.1f/%.1f ms; 60Hz deadlines missed %llu/%zu\n",
            pace_frames / elapsed_seconds, S32_FRAME_RATE, 1000.0 * elapsed_seconds / pace_frames,
            pace_work_sample_count ? 1000.0 * (double)pace_work_ticks / (double)frequency / (double)pace_work_sample_count : 0.0,
            1000.0 * (double)p99_ticks / (double)frequency,
            1000.0 * (double)pace_work_most / (double)frequency,
            (unsigned long long)pace_missed_deadlines, pace_work_sample_count);
#ifdef __PSP__
		{
			const double frames = (double)pace_frames;
			const double picture_rate = profile_present_calls / elapsed_seconds;
			const double other_ticks = pace_work_ticks > profile_video_draw_ticks
				+ video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_CLEAR]
				+ video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_DRAW]
				+ profile_present_total_ticks
				? pace_work_ticks - profile_video_draw_ticks
					- video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_CLEAR]
					- video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_DRAW]
					- profile_present_total_ticks : 0;
            S32_LOG( "  native GU present %.1f frames/s; period %d; %.2f ms/frame; failed %llu; planned skips %llu\n",
                picture_rate, picture_period,
                profile_present_calls ? 1000.0 * (double)profile_present_total_ticks / (double)frequency / profile_present_calls : 0.0,
                (unsigned long long)profile_present_failures,
                (unsigned long long)profile_picture_skips);
			S32_LOG( "  PSP LCD refresh: %.2f Hz nominal; %.1f VBlank pulses/s; framebuffer address changes %.1f/s\n",
				sceDisplayGetFramePerSec(), (double)profile_vblank_pulses / elapsed_seconds, (double)profile_framebuffer_changes / elapsed_seconds);
			S32_LOG( "  pre-wait work ms/emulated-frame: other board/game CPU %.2f; sprite clear %.2f; sprite draw %.2f; layers %.2f; mixer %.2f; video overhead %.2f\n",
				1000.0 * (double)other_ticks / (double)frequency / frames,
				1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_CLEAR] / (double)frequency / frames,
				1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_DRAW] / (double)frequency / frames,
				1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_LAYERS] / (double)frequency / frames,
				1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_MIX] / (double)frequency / frames,
				1000.0 * (double)(profile_video_draw_ticks > video_phase_ticks[S32_VIDEO_PROFILE_LAYERS] + video_phase_ticks[S32_VIDEO_PROFILE_MIX]
					? profile_video_draw_ticks - video_phase_ticks[S32_VIDEO_PROFILE_LAYERS] - video_phase_ticks[S32_VIDEO_PROFILE_MIX] : 0) / (double)frequency / frames);
			{
				const uint64_t frame_ticks = video_phase_ticks[S32_VIDEO_PROFILE_GAME_FRAME];
				const uint64_t mode_ticks = video_phase_ticks[S32_VIDEO_PROFILE_GAME_MODE];
				const uint64_t object_ticks = video_phase_ticks[S32_VIDEO_PROFILE_OBJECTS];
				const uint64_t list_ticks = video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_LIST];
				const uint64_t text_ticks = video_phase_ticks[S32_VIDEO_PROFILE_QUEUED_TEXT];
				const uint64_t irq_ticks = video_phase_ticks[S32_VIDEO_PROFILE_INTERRUPTS];
				const uint64_t input_ticks = video_phase_ticks[S32_VIDEO_PROFILE_INPUT];
				const uint64_t nested_ticks = mode_ticks + object_ticks + list_ticks + text_ticks;
				const uint64_t frame_other_ticks = frame_ticks > nested_ticks ? frame_ticks - nested_ticks : 0;
				const uint64_t sound_ticks = video_phase_ticks[S32_VIDEO_PROFILE_SOUND_CPU];
				const uint64_t accounted_ticks = frame_ticks + irq_ticks + input_ticks + sound_ticks;
				const uint64_t unclassified_ticks = other_ticks > accounted_ticks ? other_ticks - accounted_ticks : 0;
				S32_LOG( "  game code ms/emulated-frame: run_frame %.2f; mode %.2f; objects %.2f; sprite-list %.2f; queued-text %.2f; other-in-frame %.2f\n",
					1000.0 * (double)frame_ticks / (double)frequency / frames,
					1000.0 * (double)mode_ticks / (double)frequency / frames,
					1000.0 * (double)object_ticks / (double)frequency / frames,
					1000.0 * (double)list_ticks / (double)frequency / frames,
					1000.0 * (double)text_ticks / (double)frequency / frames,
					1000.0 * (double)frame_other_ticks / (double)frequency / frames);
				S32_LOG( "  interrupt handlers %.2f ms/frame; input/control polling %.2f ms/frame; unclassified CPU remainder %.2f ms/frame\n",
					1000.0 * (double)irq_ticks / (double)frequency / frames,
					1000.0 * (double)input_ticks / (double)frequency / frames,
					1000.0 * (double)unclassified_ticks / (double)frequency / frames);
			}
            S32_LOG( "  native video ms/emulated-frame: ARGB-to-565 %.2f; source copy/HUD/GE textured quad/submit/sync/swap %.2f; total %.2f; presents %llu\n",
                1000.0 * (double)profile_present_update_ticks / (double)frequency / frames,
                1000.0 * (double)profile_present_render_ticks / (double)frequency / frames,
                1000.0 * (double)profile_present_total_ticks / (double)frequency / frames,
                (unsigned long long)profile_present_calls);
			S32_LOG( "  audio/wait ms/emulated-frame: chip generation %.2f; software mix %.2f; native output submit %.2f; wait_for_frame %.2f\n",
				1000.0 * (double)profile_audio_chip_ticks / (double)frequency / frames,
				1000.0 * (double)profile_audio_mix_ticks / (double)frequency / frames,
				1000.0 * (double)profile_audio_output_ticks / (double)frequency / frames,
				1000.0 * (double)profile_wait_ticks / (double)frequency / frames);
			{
				uint64_t z80_blocks = 0, z80_loops = 0;
				sound_cpu_profile_read_reset(&z80_blocks, &z80_loops);
				uint32_t pcm_pages_mapped = 0;
				sound_pcm_page_profile_read_reset(&pcm_pages_mapped);
				S32_LOG( "  sound-board CPU (subset of other CPU) ms/emulated-frame: time_passes %.2f; FM catch-up %.2f; PCM catch-up %.2f; Z80 loops %.1f/frame; blocks %.1f/frame; ROM-backed PCM pages %.1f/frame\n",
					1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_SOUND_CPU] / (double)frequency / frames,
					1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_SOUND_FM_CATCHUP] / (double)frequency / frames,
					1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_SOUND_PCM_CATCHUP] / (double)frequency / frames,
					(double)z80_loops / frames, (double)z80_blocks / frames, (double)pcm_pages_mapped / frames);
			}
			{
				uint64_t loads, evictions;
				s32_pager_stats(&loads, &evictions);
				S32_LOG( "  sprite-page cache misses +%llu; evictions +%llu; sprite page load (read, mask, copy) %.3f ms/emulated-frame (subset of sprite draw)\n",
					(unsigned long long)(loads - profile_pager_loads_seen),
					(unsigned long long)(evictions - profile_pager_evictions_seen),
					1000.0 * (double)video_phase_ticks[S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD] / (double)frequency / frames);
				profile_pager_loads_seen = loads;
				profile_pager_evictions_seen = evictions;
			}
			{
				unsigned free_kib, top_kib, used_kib;
				if (psp_memory_sample(&free_kib, &top_kib, &used_kib))
					S32_LOG( "  heap: %u KiB free, %u KiB in the top block, %u KiB in use\n", free_kib, top_kib, used_kib);
			}
			{
				S32_LOG( "  GE mixer: composed %llu frames (direct-layer %llu); cached-target reuses %llu; software fallbacks %llu\n",
					(unsigned long long)psp_gu_composed_frames,
					(unsigned long long)psp_gu_direct_layer_frames,
					(unsigned long long)psp_gu_cached_target_frames,
					(unsigned long long)psp_gu_fallback_frames);
				S32_LOG( "  GE blend: %llu frames; %llu blended layer submissions\n",
					(unsigned long long)psp_gu_ge_blend_frames,
					(unsigned long long)psp_gu_ge_blended_surfaces);
                S32_LOG( "  GE compose ms/frame: sprite prepare %.2f; layer upload %.2f; GE command submission %.2f\n",
                    1000.0 * (double)psp_gu_sprite_prepare_ticks / (double)frequency / frames,
                    1000.0 * (double)psp_gu_layer_upload_ticks / (double)frequency / frames,
                    1000.0 * (double)psp_gu_submit_ticks / (double)frequency / frames);
                {
                    s32_psp_ge_stats g;
                    const double gf = frames > 0.0 ? frames : 1.0;
                    const double cf = 1.0;
                    (void)cf;
                    s32_psp_video_ge_stats_read_reset(&g);
                    const double n = g.frames ? (double)g.frames : 1.0;
                    S32_LOG( "  GE buckets ms/emulated-frame: GPU wait (list not hidden by CPU work) %.2f; scanout schedule %.2f; begin+clear %.2f; sprite-buffer build %.2f; tile build %.2f; group-resolve build %.2f; output+HUD+finish %.2f\n",
                        (double)g.gpu_wait_us / 1000.0 / gf, (double)g.scanout_us / 1000.0 / gf, (double)g.begin_us / 1000.0 / gf,
                        (double)g.sprite_build_us / 1000.0 / gf, (double)g.tile_build_us / 1000.0 / gf,
                        (double)g.group_pass_us / 1000.0 / gf, (double)g.output_us / 1000.0 / gf);
                    S32_LOG( "  GE waits: %llu (%llu over 1 ms); mean wait %.2f ms\n",
                        (unsigned long long)g.waits, (unsigned long long)g.gpu_wait_long,
                        g.waits ? (double)g.gpu_wait_us / 1000.0 / (double)g.waits : 0.0);
                    S32_LOG( "  GE tile layers/frame: %.1f opaque (alpha-test) + %.1f blended; runs %.1f; quads %.1f; texture binds %.1f; CLUT loads %.1f; texels %.0f\n",
                        (double)g.tile_opaque_layers / n, (double)g.tile_blended_layers / n, (double)g.tile_runs / n,
                        (double)g.tile_quads / n, (double)g.tile_texbinds / n, (double)g.tile_clut_loads / n, (double)g.tile_pixels / n);
                    S32_LOG( "  GE sprite buffer/frame: batches %.1f; quads %.1f; texture binds %.1f; CLUT loads %.1f (%.0f entries); texels %.0f; resolve passes %.1f covering %.0f px\n",
                        (double)g.sbuf_batches / n, (double)g.sbuf_quads / n, (double)g.sbuf_texbinds / n,
                        (double)g.sbuf_clut_loads / n, (double)g.sbuf_clut_entries / n, (double)g.sbuf_pixels / n,
                        (double)g.group_passes / n, (double)g.group_pixels / n);
                    S32_LOG( "  GE resolve passes/frame: %.1f rectangles covering %.0f px (their bounding boxes would cover %.0f px)\n",
                        (double)g.group_rects / n, (double)g.group_pixels / n, (double)g.group_bbox_pixels / n);
                    S32_LOG( "  GE sprite batches/frame: %.1f in list order -> %.1f after merging; shadow quads %.1f; sprite-RAM quads %.1f\n",
                        (double)g.batches_before_merge / n, (double)g.sbuf_batches / n, (double)g.sbuf_shadow_quads / n, (double)g.sbuf_ram_quads / n);
                    S32_LOG( "  GE timeline ms/frame: CPU work hidden behind the GE %.2f; list finish to GE done %.2f; cached-target frames %llu; waits <1/1-3/3-6/6-10/10-16.7/>16.7 ms: %llu/%llu/%llu/%llu/%llu/%llu\n",
                        (double)g.overlap_us / 1000.0 / (g.waits ? (double)g.waits : 1.0), (double)g.latency_us / 1000.0 / (g.waits ? (double)g.waits : 1.0),
                        (unsigned long long)g.cached_frames,
                        (unsigned long long)g.wait_hist[0], (unsigned long long)g.wait_hist[1], (unsigned long long)g.wait_hist[2],
                        (unsigned long long)g.wait_hist[3], (unsigned long long)g.wait_hist[4], (unsigned long long)g.wait_hist[5]);
                    S32_LOG( "  GE worst frame: wait %.2f ms with tile %llu quads/%llu px, sprite buffer %llu quads/%llu batches/%llu px, resolve %llu px\n",
                        (double)g.worst_wait_us / 1000.0, (unsigned long long)g.worst_tile_quads, (unsigned long long)g.worst_tile_px,
                        (unsigned long long)g.worst_sbuf_quads, (unsigned long long)g.worst_sbuf_batches,
                        (unsigned long long)g.worst_sbuf_px, (unsigned long long)g.worst_group_px);
                    for (int li = 0; li < 8; li++)
                        if (psp_gu_layer_index_uploads[li])
                            S32_LOG( "  CPU layer %d: %llu uploads; rows converted %llu, unchanged-skipped %llu, empty-skipped %llu; %.2f ms/emulated-frame\n", li,
                                (unsigned long long)psp_gu_layer_index_uploads[li], (unsigned long long)psp_gu_layer_rows_converted[li],
                                (unsigned long long)psp_gu_layer_rows_hash_skipped[li], (unsigned long long)psp_gu_layer_rows_empty_skipped[li],
                                1000.0 * (double)psp_gu_layer_index_ticks[li] / (double)frequency / gf);
                    memset(psp_gu_layer_rows_converted, 0, sizeof(psp_gu_layer_rows_converted));
                    memset(psp_gu_layer_rows_hash_skipped, 0, sizeof(psp_gu_layer_rows_hash_skipped));
                    memset(psp_gu_layer_rows_empty_skipped, 0, sizeof(psp_gu_layer_rows_empty_skipped));
                    memset(psp_gu_layer_index_ticks, 0, sizeof(psp_gu_layer_index_ticks));
                    memset(psp_gu_layer_index_uploads, 0, sizeof(psp_gu_layer_index_uploads));
                }
                S32_LOG( "  PSP draw queue: commands %llu; rejected %llu; batches %llu; texture/palette changes %llu/%llu; begin/submit/end failures %llu/%llu/%llu; high-water %u/%u\n",
                    (unsigned long long)psp_gu_draw_stats.commands,
                    (unsigned long long)psp_gu_draw_stats.rejected_commands,
                    (unsigned long long)psp_gu_draw_stats.batches,
                    (unsigned long long)psp_gu_draw_stats.texture_changes,
                    (unsigned long long)psp_gu_draw_stats.palette_changes,
                    (unsigned long long)psp_gu_draw_stats.begin_failures,
                    (unsigned long long)psp_gu_draw_stats.submit_failures,
                    (unsigned long long)psp_gu_draw_stats.end_failures,
                    psp_gu_draw_stats.queue_high_water, S32_PSP_RENDER_QUEUE_CAPACITY);
				S32_LOG( "  GE layer cache: raw-target acquisitions %llu; output uploads %llu; native texture locks %llu; rows uploaded/skipped %llu/%llu; allocation failures %llu\n",
					(unsigned long long)psp_gu_direct_layer_locks,
					(unsigned long long)psp_gu_layer_upload_locks,
					(unsigned long long)psp_gu_layer_upload_texture_locks,
					(unsigned long long)psp_gu_layer_rows_uploaded,
					(unsigned long long)psp_gu_layer_rows_skipped,
					(unsigned long long)psp_gu_direct_layer_lock_failures);
				{
					uint64_t unity_rows = 0, generic_rows = 0;
					s32_video_sprite_row_paths_read_reset(&unity_rows, &generic_rows);
					S32_LOG( "  sprite row paths: 1:1 fast %llu; scaled/clipped generic %llu\n",
						(unsigned long long)unity_rows, (unsigned long long)generic_rows);
				}
                {
                    uint64_t direct_rows = 0, indirect_rows = 0;
                    s32_video_sprite_specialized_rows_read_reset(&direct_rows, &indirect_rows);
                    S32_LOG( "  sprite row specializations: direct %llu; indirect %llu\n",
                        (unsigned long long)direct_rows, (unsigned long long)indirect_rows);
                }
				S32_LOG( "  GE direct-layer failure stages: create=%llu lock=%llu pitch=%llu last-layer=%d stage=%d\n",
					(unsigned long long)psp_gu_layer_create_failures,
					(unsigned long long)psp_gu_layer_lock_failures,
					(unsigned long long)psp_gu_layer_pitch_failures,
					psp_gu_layer_last_failed_index, psp_gu_layer_last_failure_stage);
				S32_LOG( "  GE texture setup failures: create=%llu scale=%llu blend=%llu lock=%llu bad-pitch=%llu stage=%d error=\"%s\"\n",
					(unsigned long long)psp_gu_texture_create_failures,
					(unsigned long long)psp_gu_texture_scale_failures,
					(unsigned long long)psp_gu_texture_blend_failures,
                    (unsigned long long)psp_gu_texture_lock_failures,
                    (unsigned long long)psp_gu_texture_bad_pitch_failures,
					psp_gu_texture_last_failure_stage, psp_gu_texture_last_error);
				S32_LOG( "  GE sprite pair-atlas locks: %llu; texels staged: %llu; unchanged source tokens skipped: %llu\n",
					(unsigned long long)psp_gu_sprite_atlas_locks,
					(unsigned long long)psp_gu_sprite_texels_written,
					(unsigned long long)psp_gu_sprite_tokens_reused);
				S32_LOG( "  GE shadow pair-atlas locks: %llu; shadow texels staged: %llu\n",
					(unsigned long long)psp_gu_shadow_atlas_locks,
					(unsigned long long)psp_gu_shadow_texels_written);
				S32_LOG( "  GE previous sprite row spans cleared: %llu texels; shadow row spans cleared: %llu texels; same-group in-place rewrites: %llu; invalid-span recoveries: %llu\n",
					(unsigned long long)psp_gu_sprite_previous_clear_texels,
					(unsigned long long)psp_gu_shadow_previous_clear_texels,
					(unsigned long long)psp_gu_sprite_in_place_rewrites,
					(unsigned long long)psp_gu_sprite_span_recoveries);
				S32_LOG( "  GE sprite staging scan: %llu pixels rasterized / %llu row candidates\n",
					(unsigned long long)psp_gu_sprite_scan_pixels,
					(unsigned long long)psp_gu_sprite_scan_candidates);
				S32_LOG( "  GE unchanged sprite rows retained in atlas: %llu\n",
					(unsigned long long)psp_gu_sprite_rows_reused);
                S32_LOG( "  GE sprite decode map: builds %llu; key hits %llu; shift=%u mask=%02X active=%04X; storage 64 KiB\n",
                    (unsigned long long)psp_gu_sprite_pixel_map_builds,
                    (unsigned long long)psp_gu_sprite_pixel_map_hits,
                    psp_gu_sprite_pixel_map_key.group_shift,
                    psp_gu_sprite_pixel_map_key.group_mask,
                    psp_gu_sprite_pixel_map_key.active_groups);
                psp_gu_sprite_pixel_map_builds = psp_gu_sprite_pixel_map_hits = 0;
                S32_LOG( "  GE sprite block compare: %llu calls; %llu unchanged / %llu changed blocks\n",
                    (unsigned long long)psp_gu_sprite_block_compare_calls,
                    (unsigned long long)psp_gu_sprite_block_compare_hits,
                    (unsigned long long)psp_gu_sprite_block_compare_misses);
                psp_gu_sprite_block_compare_calls = psp_gu_sprite_block_compare_hits =
                    psp_gu_sprite_block_compare_misses = 0;
                S32_LOG( "  native texture cache writeback: %llu bytes in %llu calls\n",
                    (unsigned long long)psp_gu_texture_writeback_bytes,
                    (unsigned long long)psp_gu_texture_writeback_calls);
                psp_gu_texture_writeback_bytes = psp_gu_texture_writeback_calls = 0;
                S32_LOG( "  GE sprite preparation: last=%s pair=%d; failures position=%llu capacity=%llu sprite-texture=%llu sprite-lock=%llu shadow-texture=%llu shadow-lock=%llu palette=%llu group=%llu; positions=%u capacity=%u high-water=%u; reallocations=%llu\n",
                    psp_gu_sprite_failure_names[psp_gu_sprite_prepare_last_failure], psp_gu_sprite_prepare_last_pair,
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_POSITION_ALLOC],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_POSITION_CAPACITY],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_SPRITE_TEXTURE],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_SPRITE_LOCK],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_SHADOW_TEXTURE],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_SHADOW_LOCK],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_PALETTE],
                    (unsigned long long)psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_GROUP],
                    psp_gu_sprite_position_count, psp_gu_sprite_position_capacity,
                    psp_gu_sprite_position_high_water,
                    (unsigned long long)psp_gu_sprite_position_allocations);
				S32_LOG( "  GE fallback reasons:");
				for (int reason = 0; reason < PSP_GU_FALLBACK_COUNT; reason++)
				{
					S32_LOG( " %s=%llu", psp_gu_fallback_names[reason],
						(unsigned long long)psp_gu_fallback_reasons[reason]);
					psp_gu_fallback_reasons[reason] = 0;
				}
				fputc('\n', stderr);
				{
					uint64_t tile_layers, tile_cells, cpu_frames[4];
					s32_video_gu_tile_layers_read_reset(&tile_layers, &tile_cells, cpu_frames);
					S32_LOG( "  GE tile layers: drawn %llu (%llu cells); frames by the CPU NBG0-3: %llu/%llu/%llu/%llu\n",
						(unsigned long long)tile_layers, (unsigned long long)tile_cells,
						(unsigned long long)cpu_frames[0], (unsigned long long)cpu_frames[1],
						(unsigned long long)cpu_frames[2], (unsigned long long)cpu_frames[3]);
					{
						uint64_t rejects[32];
						s32_video_gu_tile_rejects_read_reset(rejects);
						S32_LOG( "  GE tile layer refusals by cause: atlas/observer %llu; row scroll/select/line windows %llu; clip over 8 rects %llu; clipped away %llu; palette %llu; over 4096 cells %llu; zoomed over 512 cells %llu\n",
							(unsigned long long)rejects[1], (unsigned long long)rejects[2], (unsigned long long)rejects[3],
							(unsigned long long)rejects[4], (unsigned long long)rejects[5], (unsigned long long)rejects[6],
							(unsigned long long)rejects[7]);
					}
				}
				psp_gu_composed_frames = psp_gu_fallback_frames = psp_gu_direct_layer_frames = psp_gu_cached_target_frames = 0;
				psp_gu_ge_blend_frames = psp_gu_ge_blended_surfaces = 0;
                psp_gu_sprite_prepare_ticks = psp_gu_layer_upload_ticks = psp_gu_submit_ticks = 0;
                memset(&psp_gu_draw_stats, 0, sizeof(psp_gu_draw_stats));
				psp_gu_direct_layer_locks = psp_gu_direct_layer_lock_failures = psp_gu_layer_upload_locks = 0;
				psp_gu_direct_layer_texture_locks = psp_gu_layer_upload_texture_locks = 0;
				psp_gu_layer_rows_uploaded = psp_gu_layer_rows_skipped = 0;
                /* Sprite row specialization counters are drained by the API above. */
				psp_gu_layer_create_failures = psp_gu_layer_lock_failures = psp_gu_layer_pitch_failures = 0;
				psp_gu_layer_last_failed_index = -1;
				psp_gu_layer_last_failure_stage = 0;
				psp_gu_texture_create_failures = psp_gu_texture_scale_failures = psp_gu_texture_blend_failures = 0;
                psp_gu_texture_lock_failures = psp_gu_texture_bad_pitch_failures = 0;
				psp_gu_texture_last_failure_stage = 0;
				psp_gu_sprite_atlas_locks = psp_gu_sprite_texels_written = 0;
				psp_gu_sprite_tokens_reused = 0;
				psp_gu_shadow_atlas_locks = psp_gu_shadow_texels_written = 0;
				psp_gu_sprite_previous_clear_texels = psp_gu_shadow_previous_clear_texels = 0;
				psp_gu_sprite_in_place_rewrites = 0;
				psp_gu_sprite_span_recoveries = 0;
				psp_gu_sprite_scan_pixels = psp_gu_sprite_scan_candidates = 0;
				psp_gu_sprite_rows_reused = 0;
                memset(psp_gu_sprite_prepare_failures, 0, sizeof(psp_gu_sprite_prepare_failures));
                psp_gu_sprite_prepare_last_failure = PSP_GU_SPRITE_FAIL_NONE;
                psp_gu_sprite_prepare_last_pair = -1;
                psp_gu_sprite_position_allocations = 0;
			}
			{
				uint64_t hits = 0, misses = 0, builds = 0;
				s32_video_tile_page_cache_read_reset(&hits, &misses, &builds);
				S32_LOG( "  decoded tilemap-page cache (%d packed pages, up to ~536 KiB): %s; hits %llu; misses %llu; cell decodes %llu\n",
					s32_video_tile_page_cache_capacity(),
					s32_video_tile_page_cache_available() ? "available" : "disabled (low memory; reference decoder active)",
					(unsigned long long)hits, (unsigned long long)misses, (unsigned long long)builds);
			}
			{
				uint64_t hits = 0, misses = 0;
				uint64_t partial = 0, reused_layers = 0, redrawn_layers = 0;
				uint64_t reasons[S32_VIDEO_LAYER_CACHE_MISS_COUNT] = { 0 };
				static const char *const names[S32_VIDEO_LAYER_CACHE_MISS_COUNT] = {
					"first", "unsupported", "transient-cells", "tile-observer", "video-RAM",
					"palette", "layer-mask", "tilebank", "geometry", "mixer", "bad-target",
					"target-lock"
				};
				s32_video_layer_raster_cache_read_reset(&hits, &misses, &partial,
					&reused_layers, &redrawn_layers, reasons);
				S32_LOG( "  PSP layer raster cache: full hits %llu; misses %llu; partial frames %llu; layers reused/redrawn %llu/%llu; miss reasons:",
					(unsigned long long)hits, (unsigned long long)misses,
					(unsigned long long)partial, (unsigned long long)reused_layers,
					(unsigned long long)redrawn_layers);
				for (int i = 0; i < S32_VIDEO_LAYER_CACHE_MISS_COUNT; i++)
					if (reasons[i])
						S32_LOG( " %s=%llu", names[i], (unsigned long long)reasons[i]);
				fputc('\n', stderr);
			}
			{
				static const char *const layer_names[8] = {
					"text", "NBG0", "NBG1", "NBG2", "NBG3", "bitmap", "sprites", "backdrop"
				};
				uint16_t words[S32_VIDEO_VRAM_DIAG_TOP], values[S32_VIDEO_VRAM_DIAG_TOP];
				uint32_t writes[S32_VIDEO_VRAM_DIAG_TOP];
				uint64_t invalidations[8], register_invalidations[8], memory_invalidations[8];
				uint64_t register_writes = 0, register_changes = 0;
				s32_video_vram_diagnostics_read_reset(words, values, writes, invalidations,
					register_invalidations, memory_invalidations, &register_writes, &register_changes);
				S32_LOG( "  changed VRAM words (word offset:value/writes):");
				for (int i = 0; i < S32_VIDEO_VRAM_DIAG_TOP; i++)
					if (writes[i]) S32_LOG( " %04X:%04X/%u", words[i], values[i], writes[i]);
				fputc('\n', stderr);
				S32_LOG( "  tilemap register writes coalesced at frame latch: %llu bus writes, %llu final words changed\n",
					(unsigned long long)register_writes, (unsigned long long)register_changes);
				S32_LOG( "  VRAM writes invalidating layer rasters:");
				for (int i = 0; i < 8; i++)
					if (invalidations[i]) S32_LOG( " %s=%llu", layer_names[i],
						(unsigned long long)invalidations[i]);
				fputc('\n', stderr);
				S32_LOG( "  layer invalidation sources (register/data):");
				for (int i = 0; i < 8; i++)
					if (register_invalidations[i] || memory_invalidations[i])
						S32_LOG( " %s=%llu/%llu", layer_names[i],
							(unsigned long long)register_invalidations[i],
							(unsigned long long)memory_invalidations[i]);
				fputc('\n', stderr);
			}
			{
				uint64_t skipped[6] = {0};
				s32_video_disabled_layers_read_reset(skipped);
				S32_LOG( "  skipped zero-priority layer draws/frame: NBG0 %.1f, NBG1 %.1f, NBG2 %.1f, NBG3 %.1f, text %.1f, bitmap %.1f\n",
					skipped[0] / frames, skipped[1] / frames, skipped[2] / frames,
					skipped[3] / frames, skipped[4] / frames, skipped[5] / frames);
			}
			{
				uint64_t fast_rows = 0, total_rows = 0;
				s32_video_mix_fast_rows_read_reset(&fast_rows, &total_rows);
				S32_LOG( "  opaque sprite-free mixer rows: %llu/%llu (%.1f%%)\n",
					(unsigned long long)fast_rows, (unsigned long long)total_rows,
					total_rows ? 100.0 * (double)fast_rows / (double)total_rows : 0.0);
			}
		}
		memset(video_phase_ticks, 0, sizeof(video_phase_ticks));
		profile_video_draw_ticks = 0;
		profile_present_update_ticks = profile_present_render_ticks = profile_present_total_ticks = 0;
		profile_present_calls = 0;
		profile_audio_chip_ticks = profile_audio_mix_ticks = profile_audio_output_ticks = profile_wait_ticks = 0;
        profile_vblank_pulses = profile_framebuffer_changes = 0;
        profile_picture_skips = 0;
        profile_present_failures = 0;
        S32_LOG( "  picture policy: %u Hz target, effective period %u%s; %d Hz emulation; CPU clock 333 MHz / bus 166 MHz\n",
            (unsigned)psp_frame_pacer.presentation_rate,
            (unsigned)s32_psp_frame_pacer_effective_period(&psp_frame_pacer),
            s32_psp_frame_pacer_effective_period(&psp_frame_pacer) == 1u && psp_frame_pacer.period > 1u
                ? " (every produced frame: 60 Hz simulation not sustained)" : "",
            S32_FRAME_RATE);
#else
		/* Other handhelds keep their original compact report. */
#endif
		fflush(stderr);    /* (not to the card at once: a write to it would hold a frame) */
		pace_start = now;
		pace_frames = 0;
		pace_work_ticks = pace_work_most = 0;
        pace_work_sample_count = 0;
        pace_missed_deadlines = 0;
	}
}
#else
static void log_pace(bool frame_made)
{
	if (!frame_made)
	{
		pace_frame_start = SDL_GetPerformanceCounter();
		return;
	}
	if (pace_frame_start)
	{
		const uint64_t now = SDL_GetPerformanceCounter();
		s32_psp_frame_pacer_record_work(&psp_frame_pacer, now - pace_frame_start, SDL_GetPerformanceFrequency());
	}
}
#endif
#endif

static void on_frame_done(void)
{
#ifdef __PSP__
	/* the first frames' stages, so a stall shows which one it was (each line is flushed) */
	const bool boot_trace = program_frames() < 4;

#define FRAME_STEP(what) do { if (boot_trace) { S32_LOG( "frame %llu: %s\n", \
	(unsigned long long)program_frames(), what); fflush(stderr); } } while (0)
	FRAME_STEP("done: display sample");
#if S32_LOGGING
	profile_display_sample();
#endif
	FRAME_STEP("play_frame (sound)");
#endif
	play_frame();
#ifdef __PSP__
	/* The GE has been drawing since the frame was shown; the sound step above ran beside it. */
	psp_gu_complete_pending();
	FRAME_STEP("console / settings");
#endif
#ifdef SEGASONIC_CONSOLE
	if (console_quit_requested())
		longjmp(finished, 1);
	if (console_window_settings.changed)
	{
		settings.window_scale = console_window_settings.window_scale;
		settings.full_screen = console_window_settings.full_screen;
		settings.smooth = console_window_settings.smooth;
		settings.bilinear = console_window_settings.bilinear;
		settings.crt = console_window_settings.crt;
		settings.wide = console_window_settings.wide;
		settings.psp_filter = console_window_settings.psp_filter;
		settings.volume = console_window_settings.volume / 5.0;
		settings.title_music = console_window_settings.title_music;
		settings.continues = console_window_settings.continues;
		apply_settings();
		settings_save();
	}
	tell_console_settings();    /* (F11 and F3 change them too) */
	if (console_best_times.changed)
		save_times();
	if (pause_requested)
		run_pause();
#endif
	if (program_frames() % 600 == 0)
		save_eeprom();
	if (program_frames() % 30 == 0 && settings_reread())
		apply_settings();
#ifdef __PSP__
#endif
#ifdef __PSP__
#ifdef SEGASONIC_HANDHELD
    /* Include emulation, sound generation/mix and native audio submission in
       the complete fixed-60Hz work interval before checking its deadline. */
    log_pace(true);
#endif
	{
		const uint64_t wait_started = SDL_GetPerformanceCounter();
		FRAME_STEP("wait_for_frame");
		wait_for_frame();
		profile_wait_ticks += SDL_GetPerformanceCounter() - wait_started;
	}
	FRAME_STEP("plan_pictures");
	plan_pictures();
	FRAME_STEP("finished");
#else
	wait_for_frame();
#endif
#ifdef SEGASONIC_HANDHELD
	log_pace(false);
#endif
}

static void on_irq_changed(bool asserted)
{
	program_irq_line(asserted);
}

static void on_log(const char *message)
{
	(void)message;
}

/* A window with what went wrong: the port has no console */
static int fail(const char *what, const char *detail)
{
	char message[1200];

	snprintf(message, sizeof(message), "%s\n%s", what, detail);
	S32_LOG( "%s\n", message);
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, WINDOW_TITLE, message, NULL);
	return 1;
}

/* Where the game keeps what it writes (its settings, the EEPROM): beside the executable on Windows, as it
   always was; elsewhere the user's own folder for the game (SDL_GetPrefPath: ~/.local/share/SegaSonic,
   ~/Library/Application Support/SegaSonic), as the executable's may not be written (an .app, /usr/bin).
   The caller frees it (SDL_free) */
static char *saves_folder(void)
{
#ifdef _WIN32
	return SDL_GetBasePath();
#elif defined(__SWITCH__)
	mkdir(SWITCH_FOLDER, 0777);
	return SDL_strdup(SWITCH_FOLDER "/");
#elif defined(__ANDROID__)
	return SDL_GetPrefPath("", "SegaSonic");    /* (the app's own folder, its internal storage) */
#elif defined(SEGASONIC_HANDHELD)
	return SDL_GetBasePath();    /* (a handheld's: the game's folder on its card) */
#else
	return SDL_GetPrefPath("", "SegaSonic");
#endif
}

#ifdef __ANDROID__
/* The pack in the APK's assets (a relative path to SDL's files there) as a FILE (funopen's), as the pack
   on a computer is read */
static int read_packed(void *packed, char *buffer, int size)
{
	return (int)SDL_RWread((SDL_RWops *)packed, buffer, 1, (size_t)size);
}

static fpos_t seek_packed(void *packed, fpos_t offset, int whence)
{
	return (fpos_t)SDL_RWseek((SDL_RWops *)packed, (Sint64)offset, whence);    /* (RW_SEEK_* are SEEK_*) */
}

static int close_packed(void *packed)
{
	return SDL_RWclose((SDL_RWops *)packed);
}
#endif

/* The assets pack: beside the executable, else in the folder of what the game keeps (Android's: in the
   APK) */
static game_data_result load_assets(const char *base, const char *saves, char *path, size_t size)
{
	game_data_result result;
#ifdef __ANDROID__
	SDL_RWops *packed = SDL_RWFromFile(ASSETS_FILE, "rb");
	FILE *input = packed ? funopen(packed, read_packed, NULL, seek_packed, close_packed) : NULL;

	(void)base;
	(void)saves;
	snprintf(path, size, "assets/" ASSETS_FILE);
	if (!input)
	{
		if (packed)
			SDL_RWclose(packed);
		return GAME_DATA_MISSING;
	}
	result = game_data_read(input);
	fclose(input);    /* (the asset too: close_packed) */
	return result;
#else

#ifdef __PSP__
	(void)saves;
	snprintf(path, size, "%sassets", base ? base : "");
	switch (s32_pager_open(path, 0))
	{
	case PAGER_OK:
#ifdef __PSP__
		{
			/* the sprite pages the GE draws from: as much main memory as the heap can spare, kept swizzled as stored */
			unsigned free_kib, top_kib, used_kib, atlas_w, atlas_h;
			size_t bytes = 0;
			void *pool = NULL;
			s32_sprite_atlas_size(&atlas_w, &atlas_h);
			/* what is left must hold the layer textures (256 KiB each; the scenes seen leave 2.3 MiB free of the
			   3 MiB kept), the tilemap cache and the display list: 2.25 MiB. The rest is sprite pages: the more of them
			   stay, the fewer are read again while the game runs. */
			if (psp_memory_sample(&free_kib, &top_kib, &used_kib) && top_kib * 1024u > 2304u * 1024u)
			{
				bytes = (size_t)top_kib * 1024u - 2304u * 1024u;
				if (bytes > 3584u * 1024u)
					bytes = 3584u * 1024u;
				pool = malloc(bytes);
			}
			if (!pool || bytes < (size_t)atlas_w * atlas_h * 2u)
			{
				S32_LOG( "FATAL: no memory for the sprite page cache (heap top block %u KiB)\n", top_kib);
				abort();
			}
			s32_sprite_atlas_set_pool(pool, bytes);
		}
#endif
		/* the GE reads the tile atlas the CPU just wrote: it must be in memory, not in our data cache */
		sceKernelDcacheWritebackInvalidateRange(s32_tile_atlas(), S32_TILE_ATLAS_PAGE_BYTES * 16u);
		return GAME_DATA_LOADED;
	case PAGER_MISSING:
		return GAME_DATA_MISSING;
	default:
		return GAME_DATA_DAMAGED;
	}
#endif
	snprintf(path, size, "%s" ASSETS_FILE, base ? base : "");
	result = game_data_load(path);
	if (result != GAME_DATA_MISSING || !saves)
		return result;
	snprintf(path, size, "%s" ASSETS_FILE, saves);
	return game_data_load(path);
#endif
}

int main(int argc, char **argv)
{
#ifdef __PSP__
	psp_memory_start();
#endif
#ifndef __PSP__
	SDL_AudioSpec wanted;
#endif
	char settings_path[1024], assets_path[1024];
	char *base, *saves;
	game_data_result assets;

	(void)argc;
	(void)argv;
#ifdef __PSP__
	scePowerSetClockFrequency(333, 333, 166);    /* (the PSP starts homebrew at 222 MHz) */
#if S32_LOGGING
	{
		/* what the game says goes to segasonic.log beside it (the PSP has no console) */
		const char *slash = argc > 0 && argv[0] ? strrchr(argv[0], '/') : NULL;
		char log_path[1024];

		snprintf(log_path, sizeof(log_path), "%.*ssegasonic.log", slash ? (int)(slash - argv[0] + 1) : 0, argv[0]);
		freopen(log_path, "w", stderr);
		setvbuf(stderr, NULL, _IOLBF, 0);    /* (a line at a time: the log is whole when the game is stopped) */
		S32_LOG( "SegaSonic: starting\n");
	}
#endif
#endif
#ifdef __SWITCH__
	romfsInit();
	/* (what the game says, failures included, goes to segasonic.log in its folder: the Switch has no console
	   and SDL no message boxes there) */
	mkdir(SWITCH_FOLDER, 0777);
	freopen(SWITCH_FOLDER "/segasonic.log", "w", stderr);
	S32_LOG( "SegaSonic: starting\n");
#endif
#ifdef __ANDROID__
	/* (what the game says goes to segasonic.log in the app's folder on the storage, Android/data/<the
	   app>/files: stderr goes nowhere there) */
	if (SDL_AndroidGetExternalStoragePath())
	{
		char log_path[1024];

		snprintf(log_path, sizeof(log_path), "%s/segasonic.log", SDL_AndroidGetExternalStoragePath());
		freopen(log_path, "w", stderr);
	}
	S32_LOG( "SegaSonic: starting\n");
	SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");    /* (back is the menus' back, actions.c, never the end) */
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");          /* (fingers are the touch controls, not the mouse) */
	SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0");
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
#ifdef SEGASONIC_HANDHELD
	add_device_mappings();
#endif
#ifdef __PSP__
	if (SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0)
#else
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0)
#endif
		return fail("SDL could not start.", SDL_GetError());
#ifdef __SWITCH__
	base = SDL_strdup("romfs:/");
#elif defined(__PSP__)
	{
		/* the folder of EBOOT.PBP, as argv[0] gives it (ms0:/PSP/GAME/SegaSonic/EBOOT.PBP) */
		const char *slash = argc > 0 && argv[0] ? strrchr(argv[0], '/') : NULL;

		if (slash)
		{
			base = (char *)SDL_malloc((size_t)(slash - argv[0]) + 2);
			memcpy(base, argv[0], (size_t)(slash - argv[0]) + 1);
			base[slash - argv[0] + 1] = '\0';
		}
		else
			base = SDL_GetBasePath();
	}
#else
	base = SDL_GetBasePath();
#endif
	saves = saves_folder();
	snprintf(settings_path, sizeof(settings_path), "%s" FILE_NAME ".ini", saves ? saves : "");
	snprintf(eeprom_path, sizeof(eeprom_path), "%s" FILE_NAME ".eeprom", saves ? saves : "");
#ifdef SEGASONIC_CONSOLE
	{
		char controls_path[1024];

		snprintf(controls_path, sizeof(controls_path), "%scontrols.ini", saves ? saves : "");
		actions_open(controls_path);
		load_prompts(base ? base : "");    /* (the pictures come with the game, beside it) */
		snprintf(times_path, sizeof(times_path), "%s" FILE_NAME ".times", saves ? saves : "");
		load_times();
	}
#endif
	assets = load_assets(base, saves, assets_path, sizeof(assets_path));
	S32_LOG( "assets: %s (%d)\n", assets_path, (int)assets);
#if !defined(__SWITCH__) && !defined(SEGASONIC_HANDHELD)
	/* (a game device makes nothing from the ROM set: its assets come with the game, made on a computer, in
	   the Switch's .nsp or beside a handheld's executable) */
	if (assets == GAME_DATA_MISSING)
	{
		/* (the first run: the pack from the player's ROM set, where the game keeps what it writes) */
		snprintf(assets_path, sizeof(assets_path), "%s" ASSETS_FILE, saves ? saves : "");
		if (!first_run(base, saves, assets_path))
		{
			S32_LOG( "first run: no assets made\n");
#ifdef __PSP__
			psp_gu_release_layer_raw_buffers();
			psp_gu_release_native_textures();
#endif
			SDL_Quit();
			return 0;
		}
		assets = game_data_load(assets_path);
	}
#endif
	switch (assets)
	{
	case GAME_DATA_LOADED:
		break;
	case GAME_DATA_MISSING:
		return fail("The game's assets are missing.", assets_path);
	default:
		return fail("The game's assets cannot be read.", assets_path);
	}
	settings_open(settings_path);
#ifdef SEGASONIC_HANDHELD
	fix_settings();
#endif
#ifdef SEGASONIC_CONSOLE
	console_jingle_program((int)settings.sega_jingle_program, (int)settings.sega_jingle_layer);
#endif
#ifdef SEGASONIC_CONSOLE
	tell_console_settings();
#endif
	shown_scale = settings.window_scale;
	shown_width = picture_width();
#ifdef __SWITCH__
	/* (the Switch's screen, 1280 x 720; docked, the system shows it at the TV's size) */
	window = SDL_CreateWindow(WINDOW_TITLE, 0, 0, 1280, 720, 0);
#elif defined(__PSP__)
	window = NULL; /* PSP video is owned exclusively by ports/psp/video.c (sceGu). */
#else
	window = SDL_CreateWindow(WINDOW_TITLE, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
		(int)(picture_width() * window_scale_that_fits()), (int)(S32_VIDEO_HEIGHT * window_scale_that_fits()),
		SDL_WINDOW_RESIZABLE | (settings.full_screen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
#endif
#if defined(SEGASONIC_CONSOLE) && !defined(__PSP__)
	if (window)
	{
		/* the window's icon: the three characters' heads, from the game's assets (console_window_icon) */
		static uint32_t icon_pixels[CONSOLE_ICON_SIZE * CONSOLE_ICON_SIZE];
		SDL_Surface *icon = NULL;

		if (console_window_icon(icon_pixels, game_sprites, GAME_SPRITES_SIZE, game_program))
			icon = SDL_CreateRGBSurfaceWithFormatFrom(icon_pixels, CONSOLE_ICON_SIZE, CONSOLE_ICON_SIZE, 32,
				CONSOLE_ICON_SIZE * 4, SDL_PIXELFORMAT_ARGB8888);
		if (icon)
		{
			SDL_SetWindowIcon(window, icon);
			SDL_FreeSurface(icon);
		}
	}
#endif
#ifdef _WIN32
	SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");    /* (SDL tries Direct3D 9 first; the others if 11 fails) */
#endif
#ifdef __PSP__
	if (s32_psp_video_init() < 0)
		return fail("The native PSP GU video backend could not start.", "sceGu initialization or framebuffer allocation failed.");
	if (!s32_psp_frame_pacer_init(&psp_frame_pacer, S32_FRAME_RATE, S32_PSP_PRESENT_FPS))
		return fail("The PSP presentation policy is invalid.", "Choose a 30 or 60 FPS presentation rate that divides the emulation rate.");
	picture_period = (int)psp_frame_pacer.period;
#else
	renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED) : NULL;
	if (window && !renderer)
		renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
	texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
		S32_VIDEO_MAX_WIDTH, S32_VIDEO_HEIGHT) : NULL;
	if (!texture)
		return fail("The window could not be opened.", SDL_GetError());
#endif
	S32_LOG( "window: %d x %d\n", picture_width(), S32_VIDEO_HEIGHT);
#if defined(SEGASONIC_TOUCH) && !defined(__PSP__)
	touch_open(renderer, base ? base : "");    /* (its letters come with the game: Android's in the APK) */
#endif
	SDL_free(base);
	SDL_free(saves);
#ifdef SEGASONIC_HANDHELD
	log_device();
#endif
#ifndef __PSP__
	SDL_RenderSetIntegerScale(renderer, SDL_FALSE);
	SDL_SetTextureScaleMode(texture, SDL_ScaleModeNearest);
#ifndef SEGASONIC_CONSOLE
	SDL_SetRelativeMouseMode(SDL_TRUE);    /* (the arcade's trackball; the console's waits for a click) */
#endif
#endif
	show_mouse_speed();

#ifdef __PSP__
	{
		int audio_result = psp_audio_init();
		if (audio_result < 0)
			S32_LOG( "PSP audio channel could not be reserved: 0x%08X\n", (unsigned int)audio_result);
	}
#else
	SDL_zero(wanted);
	wanted.freq = OUTPUT_RATE;
	wanted.format = AUDIO_S16SYS;
	wanted.channels = 2;
	wanted.samples = 1024;
	audio = SDL_OpenAudioDevice(NULL, 0, &wanted, NULL, 0);
	if (audio)
		SDL_PauseAudioDevice(audio, 0);
#endif
	chips[0].step = chips[1].step = (uint32_t)(FM_RATE / OUTPUT_RATE * 65536.0 + 0.5);
	chips[2].step = (uint32_t)(PCM_RATE / OUTPUT_RATE * 65536.0 + 0.5);

	/* the board, the video, the sound board and the game, as the headless runs set them up */
	s32_board.irq_changed = on_irq_changed;
	s32_board.controls_update = on_controls_update;
	s32_board.log = on_log;
	s32_board.frame_timing = true;
	s32_board.sound_rom = game_sound;
#if defined(SEGASONIC_CONSOLE) && !defined(__PSP__)
	console_prepare_sprites(game_sprites, GAME_SPRITES_SIZE, game_program);    /* (the console's changes; PSP assets are prepared at build time) */
#endif
	s32_video_init(TILES_ARRAY, GAME_TILES_SIZE, SPRITES_ARRAY, GAME_SPRITES_SIZE);
#ifdef __PSP__
#if S32_LOGGING
	s32_video_set_profile_observer(profile_video_phase);
#endif
#endif
	s32_board.frame_shown = on_frame_shown;
	/* the video's rows on the cores beside the game's (runtime/src/workers.c): the Switch's 1 and 2, up to
	   three elsewhere (a handheld's four cores) */
#ifdef __SWITCH__
	s32_workers_start(2);
#elif defined(__PSP__)
	s32_workers_start(0);    /* (one core) */
#else
	s32_workers_start(SDL_min(SDL_GetCPUCount() - 1, 3));
#endif
	S32_LOG( "video: %d threads beside the game's\n", s32_workers_count());
#ifdef __PSP__
#define BOOT_STEP(what) do { S32_LOG( "boot: %s\n", what); fflush(stderr); } while (0)
#else
#define BOOT_STEP(what) ((void)0)
#endif
	BOOT_STEP("sound_chips_attach");
	sound_chips_attach();
	BOOT_STEP("sound_cpu_attach");
	sound_cpu_attach();
	BOOT_STEP("s32_init");
	s32_init(game_program);
	BOOT_STEP("load_eeprom");
	load_eeprom();
	BOOT_STEP("program_reset");
	program_reset();
	program_frame_done = on_frame_done;
	next_frame = SDL_GetPerformanceCounter();
	BOOT_STEP("program_run (game_entry -> reset code)");

	if (!setjmp(finished))
		program_run();
	BOOT_STEP("program_run returned");

	save_eeprom();
#ifdef SEGASONIC_HANDHELD_KEYS
	save_handheld_settings();
	fflush(stderr);
#endif
#ifdef S32_FM_ME
	s32_fm_me_stop();    /* (the Media Engine leaves its loop before the game's memory goes) */
#endif
#ifdef __PSP__
	psp_audio_shutdown();
#else
	if (audio)
		SDL_CloseAudioDevice(audio);
#endif
#ifdef __PSP__
	psp_gu_release_layer_raw_buffers();
	psp_gu_release_native_textures();
	s32_psp_video_shutdown();
#endif
	SDL_Quit();
#ifdef __SWITCH__
	romfsExit();
#endif
#ifdef __ANDROID__
	exit(0);    /* (the app's process ends with the game: Android would start the next one in it, as this one left it) */
#endif
	return 0;
}
