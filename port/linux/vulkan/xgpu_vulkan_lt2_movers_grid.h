/*
XGPU_VULKAN_LT2_MOVERS_GRID.H

lt2, lane G: the probe grid's layout and its filling's order on the CPU
(xgpu_vulkan_lt2_movers_grid.c), with no Vulkan in it, so that a test can
run it alone (tools/test_lt2_probes.py). lt/lt2_probes.glsl has the same
numbers for the GPU.

The grid: LT2_PROBES_CASCADES nested boxes of probes about the camera, each
LT2_PROBES_SIDE_X x _Y x _Z probes on the world's lattice of its spacing (a
probe at cell * spacing), so that a probe's place never depends on where the
camera is, only whether it is in the box. Each box is stored as a torus: a
world cell's slot is its cell modulo the sides, so a box that moves by a cell
keeps every probe it still holds and fills only the new slab. A slot holds
the cell it was filled for and the generation (its stamp, in the GPU's
buffer), and a reader takes a probe only where the stamp is the cell's.

The CPU keeps what it asked the GPU to fill (keys), and walks each box from
its middle out (the camera's neighbourhood first) to find the slots whose
key is not their cell's: those are filled, a bounded number a frame.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_MOVERS_GRID_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_MOVERS_GRID_H

#include <stdint.h>

/* (powers of two: a cell's slot is its bits, negative cells too) */
#define LT2_PROBES_SIDE_X 64
#define LT2_PROBES_SIDE_Y 64
#define LT2_PROBES_SIDE_Z 32
#define LT2_PROBES_CASCADES 2
#define LT2_PROBES_PER_CASCADE (LT2_PROBES_SIDE_X * LT2_PROBES_SIDE_Y * LT2_PROBES_SIDE_Z)
/* the cascades' spacings, world units (a cyborg is about 0.7 tall) */
#define LT2_PROBES_SPACING_0 0.5f
#define LT2_PROBES_SPACING_1 2.0f
/* the atlas (LT2_IMAGE_PROBES, RGBA16F): a probe's 8 texels in a row, x
fastest: (slot's x * 8 + k, slot's y + side_y * (slot's z + side_z * cascade)) */
#define LT2_PROBES_TEXELS 8
#define LT2_PROBES_ATLAS_WIDTH (LT2_PROBES_SIDE_X * LT2_PROBES_TEXELS)
#define LT2_PROBES_ATLAS_HEIGHT (LT2_PROBES_SIDE_Y * LT2_PROBES_SIDE_Z * LT2_PROBES_CASCADES)
/* the most probes filled a frame, and the first cascade's most of them */
#define LT2_PROBES_FILL_MOST 2048
#define LT2_PROBES_FILL_FIRST_MOST 1536
/* the most slots a cascade's walk looks at a frame (a box that moved walks
from its middle again, past the probes it still holds) */
#define LT2_PROBES_WALK_MOST 32768
/* the most still lights the probes take */
#define LT2_PROBES_LIGHTS_MOST 1024
/* the state buffer's words (LT2_BUFFER_OWN_MOVERS + 1): the header (each
cascade's origin cell xyz and spacing, 4 words; then the still lights'
count at word 8), each slot's stamp (2 words, cascade by cascade), the
frame's fill list (a slot | its cascade << 20 a word), the still lights
(16 words each, struct xgpu_vulkan_lt2_light) */
#define LT2_PROBES_HEADER_WORDS 64
#define LT2_PROBES_LIGHT_COUNT_WORD 8
#define LT2_PROBES_STAMPS_AT LT2_PROBES_HEADER_WORDS
#define LT2_PROBES_FILL_AT (LT2_PROBES_STAMPS_AT + 2 * LT2_PROBES_CASCADES * LT2_PROBES_PER_CASCADE)
#define LT2_PROBES_LIGHTS_AT (LT2_PROBES_FILL_AT + LT2_PROBES_FILL_MOST)
#define LT2_PROBES_WORDS (LT2_PROBES_LIGHTS_AT + LT2_PROBES_LIGHTS_MOST * 16)
#define LT2_PROBES_ENTRY_CASCADE_SHIFT 20

struct lt2_probes_grid
{
	float spacing[LT2_PROBES_CASCADES];
	/* each box's first cell (its middle the camera's cell), and whether it
	is placed yet */
	int32_t origin[LT2_PROBES_CASCADES][3];
	int placed[LT2_PROBES_CASCADES];
	/* how far each box's walk from its middle has gone (its order's index):
	every slot before it holds its cell's probe, or was asked for */
	uint32_t cursor[LT2_PROBES_CASCADES];
	/* 1 to 65535: a new one makes every probe unread until filled again */
	uint32_t generation;
	/* what each slot was last asked to be filled with (lt2_probes_key's) */
	uint32_t keys[LT2_PROBES_CASCADES][LT2_PROBES_PER_CASCADE][2];
};

/* the grid made empty, its walk's order made (once) */
void lt2_probes_grid_reset(struct lt2_probes_grid *grid);
/* every probe made unread (a new generation): a map, a BSP, a new bake */
void lt2_probes_grid_invalidate(struct lt2_probes_grid *grid);
/* every probe filled again, each read as it was until then */
void lt2_probes_grid_refill(struct lt2_probes_grid *grid);
/* each box about the camera (world units); a box that moved walks again */
void lt2_probes_grid_place(struct lt2_probes_grid *grid, const float camera[3]);
/* the probes within margin of the box (low, high) filled again; they are
read as they were until then */
void lt2_probes_grid_changed(struct lt2_probes_grid *grid, const float box[2][3], float margin);
/* the next probes to fill, the nearest the camera first: at most most in
list (each slot | cascade << LT2_PROBES_ENTRY_CASCADE_SHIFT), at most
first_most of the first cascade's; their keys taken as filled. The count */
uint32_t lt2_probes_grid_schedule(struct lt2_probes_grid *grid, uint32_t *list, uint32_t most, uint32_t first_most);
/* a schedule's probes not filled after all (its dispatch failed): asked
for again */
void lt2_probes_grid_unschedule(struct lt2_probes_grid *grid, const uint32_t *list, uint32_t count);
/* a world cell's slot in its box */
uint32_t lt2_probes_slot(const int32_t cell[3]);
/* the cell a slot holds in its box now */
void lt2_probes_grid_cell(const struct lt2_probes_grid *grid, int cascade, uint32_t slot, int32_t cell[3]);
/* a cell's stamp in a generation (as lt/lt2_probes.glsl's lt2_probes_key) */
void lt2_probes_key(const int32_t cell[3], uint32_t generation, uint32_t key[2]);

#endif
