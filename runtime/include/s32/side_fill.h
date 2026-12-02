/**
 *    Name:        side_fill.h
 *    Description: the wide picture's hidden side cells, found on the PSP's Media Engine (runtime/src/side_fill.c)
 *    Version:     0.1.0
 *    Created:     02-12-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    The console (console/console.c) fills the cells past the board's picture that the wide picture shows. The
 *    search reads only the layers' tilemap pages and the stage's camera path, so the CPU hands the ME a snapshot
 *    of them (a job) once a frame and takes the cells the ME found for the job before (a result): one frame late,
 *    never waited for.
 */
#ifndef S32_SIDE_FILL_H
#define S32_SIDE_FILL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define S32_SIDE_LAYERS   4
#define S32_SIDE_PAGES    16       /* distinct video RAM pages the layers read */
#define S32_SIDE_POINTS   65       /* a stage's camera path points (64 sections, and the end of the last) */
#define S32_SIDE_FILLED   1024     /* the cells a frame may take in all */

typedef struct s32_side_layer
{
	int32_t number;                /* the layer (0-3) */
	int32_t pages[4];              /* its tilemap's video RAM pages (0-127) */
	int32_t base_x, base_y;        /* the layer's pixel at the board's picture's top left, unwrapped */
	int32_t map_x, map_y;          /* the map's there: the camera's */
} s32_side_layer;

typedef struct s32_side_job
{
	int32_t layer_count;
	int32_t map_width;             /* stage_block_map_width */
	int32_t last_section;          /* the camera path's last section, -1 when the path has no end */
	int32_t point_count;
	int32_t last_dx, last_dy;      /* the last section's direction */
	int32_t page_count;
	s32_side_layer layers[S32_SIDE_LAYERS];
	int32_t point_x[S32_SIDE_POINTS];    /* the sections' starts (camera_origin added) */
	int32_t point_y[S32_SIDE_POINTS];
	int8_t slot[128];              /* a video RAM page's place in 'pages', -1 for none */
	uint32_t blank_bits[256];      /* bit n: a cell of tile n (word & 0x1FFF) draws nothing */
	uint16_t pages[S32_SIDE_PAGES][512];   /* the words, as video RAM holds them */
} __attribute__((aligned(64))) s32_side_job;

typedef struct s32_side_result
{
	int32_t count;
	uint16_t cells[S32_SIDE_FILLED];   /* a cell's word index in video RAM (page * 512 + cell) */
	uint16_t words[S32_SIDE_FILLED];   /* what the frame draws there */
} __attribute__((aligned(64))) s32_side_result;

/* The ME's: the search for one job (runtime/src/side_fill.c). It keeps what it learns for the job after. */
void s32_side_fill_run(const s32_side_job *job, s32_side_result *result);

/* The CPU's (runtime/src/fm_me.c) */
/* The job's place for this frame's snapshot; NULL when the ME has two jobs it has not done (this frame has none) */
s32_side_job *s32_side_fill_begin(void);
/* The snapshot is made: the ME may take it */
void s32_side_fill_commit(void);
/* The newest result the ME has done (count 0 before the first); never waits */
const s32_side_result *s32_side_fill_take(void);

#ifdef __cplusplus
}
#endif

#endif
