/*
The renderer's persistent emitter table. Each row is the full shader record,
including the authored light and its gel, ownership and sampling data. A grid
build projects the same rows into compact culling descriptors. The CPU retains
the table last uploaded and the bricks the previous dispatch could have lit.
*/
#ifndef XGPU_VULKAN_LT2_LIGHTS_UPLOAD_H
#define XGPU_VULKAN_LT2_LIGHTS_UPLOAD_H

#include "xgpu_vulkan_lt2_lights_grid.h"
#include <string.h>

typedef float lt2_emitter_row[LT2_LIGHT_TEXELS][4];

/* Keep one transfer, trimming matching rows at both ends. Compare the whole
record bitwise. Even a change to the low bits of a flag texel matters. */
static inline void lt2_emitter_span(const lt2_emitter_row *rows, int count,
	const lt2_emitter_row *resident, int valid, int *first, int *end)
{
	int low = 0, high = count;

	while (low < high && low < valid && !memcmp(rows[low], resident[low], sizeof(rows[0])))
		low++;
	while (high > low && high <= valid && !memcmp(rows[high - 1], resident[high - 1], sizeof(rows[0])))
		high--;
	*first = low;
	*end = high;
}

/* lt2_lights_grid.comp assigns one 4x4x4 workgroup per brick. A word
covers all 32 bricks across X for a given Y,Z in the current window. */
#define LT2_BRICK_ROWS ((LT2_GRID_Y / 4) * (LT2_GRID_Z / 4))
#define LT2_BRICKS (LT2_BRICK_ROWS * 32)
_Static_assert(LT2_GRID_X == 128 && LT2_GRID_Y == 128 && LT2_GRID_Z == 64, "5:5:4 brick index");

struct lt2_brick_map
{
	int origin[3];
	uint32_t mask[LT2_BRICK_ROWS];
};

/* Use the exact inclusive box used by the shader, including the emitter's
extent for lines. Clip in cell coordinates before rounding to bricks. */
static inline void lt2_brick_cover(struct lt2_brick_map *map, const int box[2][3])
{
	const int size[3] = { LT2_GRID_X, LT2_GRID_Y, LT2_GRID_Z };
	int lo[3], hi[3], axis, y, z;
	uint32_t mask;

	for (axis = 0; axis < 3; axis++)
	{
		int a = box[0][axis] - map->origin[axis];
		int b = box[1][axis] - map->origin[axis];

		if (a >= size[axis] || b < 0)
			return;
		lo[axis] = (a > 0 ? a : 0) / 4;
		hi[axis] = (b < size[axis] ? b : size[axis] - 1) / 4;
	}
	mask = (0xffffffffu << lo[0]) & (0xffffffffu >> (31 - hi[0]));
	for (z = lo[2]; z <= hi[2]; z++)
		for (y = lo[1]; y <= hi[1]; y++)
			map->mask[z * (LT2_GRID_Y / 4) + y] |= mask;
}

/* The grid's lists share a fresh bump allocator on every rebuild. Reissue
ALL occupied bricks, plus the previous coverage to retire old list pointers.
A fresh image or a moved toroidal window needs a dense dispatch. */
static inline uint32_t lt2_brick_work(const struct lt2_brick_map *now, const struct lt2_brick_map *previous,
	uint32_t *work)
{
	uint32_t row, count = 0;

	if (!previous || memcmp(now->origin, previous->origin, sizeof(now->origin)))
		return LT2_BRICKS;
	for (row = 0; row < LT2_BRICK_ROWS; row++)
	{
		uint32_t bits = now->mask[row] | previous->mask[row];

		while (bits)
		{
			work[count++] = row * 32u + (uint32_t)__builtin_ctz(bits);
			bits &= bits - 1u;
		}
	}
	return count;
}
#endif
