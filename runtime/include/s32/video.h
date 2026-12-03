/**
 *    Name:        video.h
 *    Description: Sega System 32 video: draws each frame of the board from its memories, as the hardware does
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    31-10-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    The video chips of the board as a library: the four tilemaps (NBG0-3), the text layer, the bitmap
 *    layer, the backdrop, the two sprite frame buffers and the mixer. s32_video_init() hooks it to the
 *    board: the sprite list is drawn into the hidden buffer when the board sends it, and the frame is
 *    composed when VBLANK starts, from video RAM, sprite RAM, palette and mixer as they are then.
 *
 *    A port shows s32_video_frame() and nothing else of the board's video: 320 or 416 x 224 pixels,
 *    0x00RRGGBB, five bits a channel in the top bits of each byte.
 */
#ifndef S32_VIDEO_H
#define S32_VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define S32_VIDEO_MAX_WIDTH  416
#define S32_VIDEO_HEIGHT     224

/* The tile ROM (16x16 tiles, 128 bytes each) and the sprite ROMs (32-bit words, big endian), as
   game/data.h holds them; the video keeps pointers to them. Hooks the video to s32_board. */
void s32_video_init(const uint8_t *tiles, size_t tiles_size, const uint8_t *sprites, size_t sprites_size);

/* A wider picture than the board's, for a port that wants one (the arcade's is never wide): a 320-pixel
   frame drawn 416 wide, its own picture in the middle (S32_VIDEO_WIDE_SIDE more pixels of the tilemaps,
   the bitmap and the sprites at each side; the text layer only where it was, so the HUD stays); a frame
   the board draws 416 wide stays as it is */
#define S32_VIDEO_WIDE_SIDE  48
void s32_video_set_wide(bool wide);

/* How far right the last frame drew the board's picture: S32_VIDEO_WIDE_SIDE when it was wide, else 0 */
int s32_video_side(void);

/* A tilemap cell (as the pages hold it: tile number, color, flips) draws nothing: its tile, in the bank
   the tilemaps use now, has no pen but 0 */
bool s32_video_cell_blank(uint16_t cell);

/* A port's own tilemap cells, drawn in place of video RAM's: by video RAM word (page << 9 | cell), the
   cells whose mark is not 0 take their word from 'words'; NULL, none (the arcade's) */
#define S32_VIDEO_CELLS 0x10000
void s32_video_set_cells(const uint16_t *words, const uint8_t *marks);
#ifdef __PSP__
/* Optional PSP GU compositor. Surfaces are supplied bottom-to-top. The port may return false
   for frame features it cannot represent exactly; the reference software mixer then runs. */
/* A tilemap layer the GE draws itself from the tile atlas (s32_tile_atlas): one 16x16 cell is one textured quad
   (flips are reversed texture coordinates), and its color picks 16 entries of the layer's palette table. */
#define S32_VIDEO_GU_TILE_MAX 2048          /* cells of a plainly scrolled layer, and runs of any layer */
/* NBG2 and NBG3 share one pool of this many cells: a layer with row scroll, row select or per-row windows is cut
   into bands of rows (one source offset each) and a band's cells are quads cropped to its rows and spans; a layer
   with a different offset on every row of a 416 pixel picture needs 224 * 27 = 6048 of them */
#define S32_VIDEO_GU_BAND_TILE_MAX 6144
typedef struct s32_video_gu_tile
{
	int16_t x, y;           /* the cell's top left on screen (may lie partly outside it) */
	int16_t w, h;           /* its size on screen: 16 x 16 unless the layer is zoomed */
	uint16_t u0, v0;        /* the quad's first corner in the atlas page, in texels */
	uint16_t u1, v1;        /* and its opposite one: u0 > u1 or v0 > v1 when the cell is flipped */
} s32_video_gu_tile;
typedef struct s32_video_gu_tile_run   /* cells of one color on one atlas page, one draw call */
{
	uint16_t color;         /* the cells' color field: palette table entries color * 16 + pen */
	uint16_t page;          /* atlas page 0-15 */
	uint16_t first, count;  /* in tiles[] */
} s32_video_gu_tile_run;
#define S32_VIDEO_GU_CLIP_MAX 8
typedef struct s32_video_gu_clip    /* a screen rectangle the layer is drawn in: x0, y0 inclusive, x1, y1 exclusive */
{
	int16_t x0, y0, x1, y1;
} s32_video_gu_clip;
typedef struct s32_video_gu_tile_layer
{
	const uint16_t *lut;    /* the layer's final colors, ABGR1555, by (color << 4) | pen; pen 0 is not drawn */
	const uint8_t *atlas;   /* S32_TILE_ATLAS_PAGE_BYTES bytes a page, 16 pages */
	const s32_video_gu_tile *tiles;
	const s32_video_gu_tile_run *runs;   /* sorted by color, then page */
	int run_count;
	int clip_count;         /* clip windows as rectangles the layer is drawn within; 0: the whole picture */
	s32_video_gu_clip clip[S32_VIDEO_GU_CLIP_MAX];
} s32_video_gu_tile_layer;

typedef struct s32_video_gu_surface
{
	const uint16_t *pixels; /* layer pixels; NULL for sprite-group surfaces */
	int stride;             /* layer row stride in uint16_t pixels */
	uint16_t palette_base;
	uint32_t palette_epoch; /* generation for this layer or sprite priority group */
	uint32_t content_epoch; /* raw layer pixels; independent of palette changes */
	const uint8_t *dirty_rows; /* optional HEIGHT-byte row mask for partial raw-layer uploads */
	uint16_t sprite_blend;
	uint8_t shift;
	uint8_t index;          /* layer index, or sprite group when is_sprite */
	uint8_t priority;
	uint8_t offsets[3];     /* signed 6-bit channel offsets, already sign-extended */
	uint8_t blend;
	bool is_sprite;
	const s32_video_gu_tile_layer *tile_layer; /* NULL, or the GE draws this layer itself (pixels is then NULL) */
} s32_video_gu_surface;

/* Sprites the GE draws itself from the sprite atlas pages (s32_sprite_atlas_*): one textured quad each, in the
   sprite list's order. Zoom is the quad's size, flips its texel order, a clip hole splits the quad. */
#define S32_VIDEO_GU_SPRITE_MAX 512
typedef struct s32_video_gu_sprite
{
	int16_t x, y;               /* the clipped quad's top left on screen */
	uint16_t w, h;
	uint16_t u0, v0, u1, v1;    /* atlas texels of the quad's corners; u0 > u1 or v0 > v1 when flipped */
	uint16_t page;              /* atlas page */
	uint16_t color;             /* 0x8000 | the sprite's color bits: the pixel token is color | pen */
	uint8_t bits8;
	uint8_t group;
	uint8_t opaque;             /* no end codes: the page as stored */
	uint8_t shadow;             /* draws as a shadow (half brightness) instead of in its colors */
	uint16_t table;             /* index into the list's pen tables, or 0xffff for a direct sprite */
} s32_video_gu_sprite;
#define S32_VIDEO_GU_PEN_TABLES 64
#define S32_VIDEO_GU_RAM_TEXTURE_WIDTH 512
#define S32_VIDEO_GU_RAM_TEXTURE_HEIGHT 128
#define S32_VIDEO_GU_RAM_PAGE 0xffffu    /* the 'page' of a sprite whose graphics were in sprite RAM */
typedef struct s32_video_gu_native_sprites
{
	int count;
	int table_count;
	bool has_ram;
	uint16_t tables[S32_VIDEO_GU_PEN_TABLES][17];   /* an indirect sprite's 16 table words, then its transparent bits */
	uint8_t *ram_texture;       /* swizzled PSM_T8, WIDTH x HEIGHT: the graphics of sprites that came from sprite RAM */
	s32_video_gu_sprite sprites[S32_VIDEO_GU_SPRITE_MAX];
} s32_video_gu_native_sprites;
/* The sprites of a frame, drawn by the GE into a sprite buffer in the list's order, as the sprite chip writes its
   buffer: a later sprite replaces what an earlier one left, whatever the groups. Each pixel carries its group in its
   alpha (group + 1); a shadow inverts that alpha. A pass then takes one group's pixels out of the buffer. */
typedef struct s32_video_gu_sprite_set
{
	const s32_video_gu_sprite *sprites;
	int count;
	const uint16_t *luts[16];   /* by group: final colors by (token & sprite_bits); NULL: the group is not shown */
	uint16_t sprite_bits;
	unsigned shift, mask;
	const uint16_t (*tables)[17];
	const uint8_t *ram_texture;
} s32_video_gu_sprite_set;
typedef struct s32_video_gu_rect
{
	int x, y, w, h;
} s32_video_gu_rect;
#define S32_VIDEO_GU_PASS_RECTS 8
typedef struct s32_video_gu_sprite_pass
{
	int x, y, w, h;             /* the part of the buffer that can hold the pixels (the bounding box) */
	unsigned alpha_a, alpha_b;  /* the alphas to draw (alpha_b 0: none) */
	bool shadow;                /* darken what is underneath instead of drawing the colors */
	int rect_count;             /* disjoint rectangles that together cover the sprites' quads; 0: use x, y, w, h */
	s32_video_gu_rect rects[S32_VIDEO_GU_PASS_RECTS];
} s32_video_gu_sprite_pass;
/* One priority group's sprites, ready to draw: the group's final colors by (token & sprite_bits) */
typedef struct s32_video_gu_sprite_group
{
	const s32_video_gu_sprite *sprites;
	int count;
	const uint16_t *lut;
	uint16_t sprite_bits;
	unsigned shift, mask;       /* the pixel token's group bits */
	const uint16_t (*tables)[17];
	const uint8_t *ram_texture;
} s32_video_gu_sprite_group;

typedef struct s32_video_gu_frame
{
	int width, stride, left, right, top, bottom;
	const uint16_t *palette;
	uint32_t palette_epoch;
	const uint16_t *sprites;
	const bool *sprite_rows; /* conservative non-empty source rows for the selected sprite buffer */
	const uint16_t *sprite_left, *sprite_right; /* optional conservative x bounds per source row */
	uint8_t sprite_group_shift, sprite_group_mask, sprite_flips;
	uint16_t sprite_bits, shadow_mask, shadow_pen;
	uint8_t blend_factor;   /* original mixer weight: top=(7-factor)/8, below=(factor+1)/8 */
	const s32_video_gu_surface *surfaces; /* bottom-to-top */
	int surface_count;
	bool layers_precolored; /* layer pixels already contain ABGR1555 and live in locked GE textures */
	const s32_video_gu_native_sprites *native_sprites; /* NULL: the sprites are in the CPU's sprite buffer; else the GE draws these */
} s32_video_gu_frame;
typedef bool (*s32_video_gu_compositor)(const s32_video_gu_frame *frame, void *userdata);
typedef bool (*s32_video_gu_layer_targets_lock)(uint16_t *pixels[8], int strides[8],
                                                uint32_t layer_mask, void *userdata);
typedef void (*s32_video_gu_layer_targets_unlock)(void *userdata);
void s32_video_set_gu_compositor(s32_video_gu_compositor compositor, void *userdata);
/* Let the sprite list be collected for the GE (see s32_video_gu_native_sprites) when the compositor is set */
void s32_video_set_native_sprites(bool enable);
void s32_video_set_gu_layer_targets(s32_video_gu_layer_targets_lock lock_targets,
                                    s32_video_gu_layer_targets_unlock unlock_targets,
                                    void *userdata);

/* Layers the GE drew from the atlas, and their cells, since the previous diagnostic interval; and per layer
   (NBG0-3) the frames it did not (clip windows, row scroll/select, zoom, flips, an unavailable atlas) */
void s32_video_gu_tile_rejects_read_reset(uint64_t out[32]);
void s32_video_gu_tile_layers_read_reset(uint64_t *layers, uint64_t *cells, uint64_t cpu_frames[4]);

void s32_video_palette_reset(void);
void s32_video_palette_store(uint32_t index, uint16_t value);
void s32_video_disabled_layers_read_reset(uint64_t counts[6]);
void s32_video_mix_fast_rows_read_reset(uint64_t *fast_rows, uint64_t *total_rows);
void s32_video_vram_changed(uint32_t word_index, uint16_t old_value, uint16_t new_value);
#define S32_VIDEO_VRAM_DIAG_TOP 8
/* Most frequently changed VRAM words and the raster layers they invalidate, since
   the previous diagnostic interval.  Addresses are word offsets within video RAM. */
void s32_video_vram_diagnostics_read_reset(uint16_t words[S32_VIDEO_VRAM_DIAG_TOP],
	uint16_t values[S32_VIDEO_VRAM_DIAG_TOP], uint32_t writes[S32_VIDEO_VRAM_DIAG_TOP],
	uint64_t invalidations[8], uint64_t register_invalidations[8],
	uint64_t memory_invalidations[8], uint64_t *register_writes, uint64_t *register_changes);
/* PSP tile cache counters: page hits/misses and lazy 16x16 cell decodes in the last interval. */
void s32_video_tile_page_cache_read_reset(uint64_t *hits, uint64_t *misses, uint64_t *cell_decodes);
bool s32_video_tile_page_cache_available(void);
int s32_video_tile_page_cache_capacity(void);
/* Counts direct 1:1 and generic sprite rows in the last profiling interval. */
void s32_video_sprite_row_paths_read_reset(uint64_t *unity_rows, uint64_t *generic_rows);
void s32_video_sprite_specialized_rows_read_reset(uint64_t *direct_rows, uint64_t *indirect_rows);
typedef enum
{
	S32_VIDEO_LAYER_CACHE_MISS_FIRST = 0,
	S32_VIDEO_LAYER_CACHE_MISS_UNSUPPORTED,
	S32_VIDEO_LAYER_CACHE_MISS_TRANSIENT_CELLS,
	S32_VIDEO_LAYER_CACHE_MISS_TILE_OBSERVER,
	S32_VIDEO_LAYER_CACHE_MISS_VRAM,
	S32_VIDEO_LAYER_CACHE_MISS_PALETTE,
	S32_VIDEO_LAYER_CACHE_MISS_LAYER_MASK,
	S32_VIDEO_LAYER_CACHE_MISS_TILEBANK,
	S32_VIDEO_LAYER_CACHE_MISS_GEOMETRY,
	S32_VIDEO_LAYER_CACHE_MISS_MIXER,
	S32_VIDEO_LAYER_CACHE_MISS_TARGETS,
	S32_VIDEO_LAYER_CACHE_MISS_TARGET_LOCK,
	S32_VIDEO_LAYER_CACHE_MISS_COUNT
} s32_video_layer_raster_cache_miss_reason;
void s32_video_layer_raster_cache_read_reset(uint64_t *hits, uint64_t *misses,
	uint64_t *partial_frames, uint64_t *reused_layers, uint64_t *redrawn_layers,
	uint64_t reasons[S32_VIDEO_LAYER_CACHE_MISS_COUNT]);
#endif
/* Notify the video lookup cache when board palette RAM changes. */

/* What the board calls (s32_video_init sets them): the sprite commands, and the start of VBLANK */
void s32_video_sprites(bool erase, bool draw);
void s32_video_draw_frame(void);

/* Optional timing hooks for profiling the real work done between emulated frames. */
typedef enum
{
	S32_VIDEO_PROFILE_LAYERS,
	S32_VIDEO_PROFILE_MIX,
	S32_VIDEO_PROFILE_SPRITE_CLEAR,
	S32_VIDEO_PROFILE_SPRITE_DRAW,
	S32_VIDEO_PROFILE_SPRITE_PAGE_LOAD,
	S32_VIDEO_PROFILE_GAME_FRAME,
	S32_VIDEO_PROFILE_GAME_MODE,
	S32_VIDEO_PROFILE_OBJECTS,
	S32_VIDEO_PROFILE_SPRITE_LIST,
	S32_VIDEO_PROFILE_QUEUED_TEXT,
	S32_VIDEO_PROFILE_INTERRUPTS,
	S32_VIDEO_PROFILE_INPUT,
	S32_VIDEO_PROFILE_SOUND_CPU,
	S32_VIDEO_PROFILE_SOUND_FM_CATCHUP,
	S32_VIDEO_PROFILE_SOUND_PCM_CATCHUP,
	S32_VIDEO_PROFILE_PHASES
} s32_video_profile_phase;
typedef void (*s32_video_profile_observer)(s32_video_profile_phase phase, bool beginning);
void s32_video_set_profile_observer(s32_video_profile_observer observer);
void s32_video_profile_mark(s32_video_profile_phase phase, bool beginning);

/* Which of the next frames the port will show, for a machine too slow to draw them all (the PSP). The sprites of a
   frame are drawn into the buffer the next frame shows, so a frame that is shown needs the list drawn in the one
   before it: 'this_frame' says whether the frame about to run draws its picture (s32_video_draw_frame does nothing
   when it does not), 'next_frame' whether the one after it will. Neither needs the sprite list's work done in
   this one (the list is skipped, as is its erasing). Set before the frame runs; both are true until it is called. */
void s32_video_plan(bool this_frame, bool next_frame);
bool s32_video_picture_planned(void);

/* The last frame: S32_VIDEO_MAX_WIDTH pixels a row, S32_VIDEO_HEIGHT rows; its width is 320 or 416 */
const uint32_t *s32_video_frame(int *width);
#ifdef __PSP__
/* Native BGR565 output for the PSP streaming texture; avoids a full-frame RGB888 repack. */
const uint16_t *s32_video_frame_psp565(int *width);
#endif

/* FNV-1a hash of the last frame's visible pixels (red, green, blue bytes), as tools/reference/s32ref
   writes it */
uint64_t s32_video_frame_hash(void);

/* For tools that look at what the sprites are drawn with (the asset extractor's census): called for every
   sprite the list draws, before it is drawn, with its graphics' place in the sprite ROM (32-bit words,
   bank << 20 | offset), its size in words and rows, whether it is 8 bits a pen, whether it is opaque (it
   draws the end code, all ones at a word's edges, and goes on past it), and the pixel each pen puts in the
   sprite buffer (16 or 256 of them). NULL, the default, calls nothing. */
typedef void (*s32_sprite_observer)(uint32_t address, int words, int rows, bool bits8, bool opaque,
	const uint16_t *pixels);
extern s32_sprite_observer s32_video_sprite_observer;

/* The color (RGB555) a pixel of the sprite buffer shows with the mixer's registers as they are now: its
   group's palette, without blending, shadow or color offsets */
uint16_t s32_video_sprite_pixel_color(uint16_t pixel);

/* Likewise for the tilemaps: called, when a frame is drawn, for every cell of the pages each tilemap
   (NBG0-3: 0-3) that is on shows, with its tile (bank << 13 | number) and color (the cell's 9 bits). NULL,
   the default, calls nothing. */
typedef void (*s32_tile_observer)(int tilemap, uint32_t tile, uint16_t color);
extern s32_tile_observer s32_video_tile_observer;

/* The color (RGB555) pen 'pen' of a tile drawn with color 'color' shows on tilemap 'tilemap' (0-3), with the
   mixer's registers as they are now, without blending or color offsets */
uint16_t s32_video_tile_pen_color(int tilemap, uint16_t color, int pen);

#ifdef __cplusplus
}
#endif

#endif
