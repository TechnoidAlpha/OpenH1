/*
XGPU_VULKAN_LT2_MOVERS_GRID.C

lt2, lane G: the probe grid's filling's order on the CPU
(xgpu_vulkan_lt2_movers_grid.h). No Vulkan: tools/test_lt2_probes.py runs it
alone.
*/

#include "xgpu_vulkan_lt2_movers_grid.h"

#include <stdlib.h>
#include <string.h>

/* the walk from a box's middle out: each local cell (x + side_x * (y +
side_y * z)) by its distance from the middle, ties by index; the same for
every cascade (their sides are the same) */
static uint32_t lt2_probes_order[LT2_PROBES_PER_CASCADE];
static int lt2_probes_ordered;

static int32_t lt2_probes_distance(uint32_t local)
{
	int32_t x = (int32_t)(local % LT2_PROBES_SIDE_X) - LT2_PROBES_SIDE_X / 2;
	int32_t y = (int32_t)(local / LT2_PROBES_SIDE_X % LT2_PROBES_SIDE_Y) - LT2_PROBES_SIDE_Y / 2;
	int32_t z = (int32_t)(local / (LT2_PROBES_SIDE_X * LT2_PROBES_SIDE_Y)) - LT2_PROBES_SIDE_Z / 2;

	return x * x + y * y + z * z;
}

static int lt2_probes_compare(const void *a, const void *b)
{
	uint32_t i = *(const uint32_t *)a, j = *(const uint32_t *)b;
	int32_t di = lt2_probes_distance(i), dj = lt2_probes_distance(j);

	if (di != dj)
		return di < dj ? -1 : 1;
	return i < j ? -1 : i > j ? 1 : 0;
}

static int32_t lt2_probes_floor(float x)
{
	int32_t i = (int32_t)x;

	return (float)i > x ? i - 1 : i;
}

void lt2_probes_grid_reset(struct lt2_probes_grid *grid)
{
	uint32_t k;

	if (!lt2_probes_ordered)
	{
		for (k = 0; k < LT2_PROBES_PER_CASCADE; k++)
			lt2_probes_order[k] = k;
		qsort(lt2_probes_order, LT2_PROBES_PER_CASCADE, sizeof(lt2_probes_order[0]), lt2_probes_compare);
		lt2_probes_ordered = 1;
	}
	memset(grid, 0, sizeof(*grid));
	grid->spacing[0] = LT2_PROBES_SPACING_0;
	grid->spacing[1] = LT2_PROBES_SPACING_1;
	grid->generation = 1;
}

void lt2_probes_grid_refill(struct lt2_probes_grid *grid)
{
	int c;

	memset(grid->keys, 0, sizeof(grid->keys));
	for (c = 0; c < LT2_PROBES_CASCADES; c++)
		grid->cursor[c] = 0;
}

void lt2_probes_grid_invalidate(struct lt2_probes_grid *grid)
{
	grid->generation = grid->generation >= 65535u ? 1u : grid->generation + 1u;
	lt2_probes_grid_refill(grid);
}

void lt2_probes_grid_place(struct lt2_probes_grid *grid, const float camera[3])
{
	static const int32_t half[3] = { LT2_PROBES_SIDE_X / 2, LT2_PROBES_SIDE_Y / 2, LT2_PROBES_SIDE_Z / 2 };
	int c, axis;

	for (c = 0; c < LT2_PROBES_CASCADES; c++)
	{
		int32_t origin[3];

		for (axis = 0; axis < 3; axis++)
		{
			float cell = camera[axis] / grid->spacing[c];

			/* (a camera far outside any level: the box stays where it was) */
			if (!(cell > -30000.0f && cell < 30000.0f))
				return;
			origin[axis] = lt2_probes_floor(cell) - half[axis];
		}
		if (!grid->placed[c] || memcmp(origin, grid->origin[c], sizeof(origin)))
		{
			memcpy(grid->origin[c], origin, sizeof(origin));
			grid->placed[c] = 1;
			grid->cursor[c] = 0;
		}
	}
}

uint32_t lt2_probes_slot(const int32_t cell[3])
{
	uint32_t x = (uint32_t)cell[0] & (LT2_PROBES_SIDE_X - 1), y = (uint32_t)cell[1] & (LT2_PROBES_SIDE_Y - 1);
	uint32_t z = (uint32_t)cell[2] & (LT2_PROBES_SIDE_Z - 1);

	return x + LT2_PROBES_SIDE_X * (y + LT2_PROBES_SIDE_Y * z);
}

void lt2_probes_grid_cell(const struct lt2_probes_grid *grid, int cascade, uint32_t slot, int32_t cell[3])
{
	static const int32_t side[3] = { LT2_PROBES_SIDE_X, LT2_PROBES_SIDE_Y, LT2_PROBES_SIDE_Z };
	int32_t local[3];
	int axis;

	local[0] = (int32_t)(slot % LT2_PROBES_SIDE_X);
	local[1] = (int32_t)(slot / LT2_PROBES_SIDE_X % LT2_PROBES_SIDE_Y);
	local[2] = (int32_t)(slot / (LT2_PROBES_SIDE_X * LT2_PROBES_SIDE_Y));
	for (axis = 0; axis < 3; axis++)
		cell[axis] = grid->origin[cascade][axis] +
			(int32_t)((uint32_t)(local[axis] - grid->origin[cascade][axis]) & (uint32_t)(side[axis] - 1));
}

void lt2_probes_key(const int32_t cell[3], uint32_t generation, uint32_t key[2])
{
	key[0] = ((uint32_t)cell[0] & 0xffffu) | ((uint32_t)cell[1] & 0xffffu) << 16;
	key[1] = ((uint32_t)cell[2] & 0xffffu) | (generation & 0xffffu) << 16;
}

void lt2_probes_grid_changed(struct lt2_probes_grid *grid, const float box[2][3], float margin)
{
	static const int32_t side[3] = { LT2_PROBES_SIDE_X, LT2_PROBES_SIDE_Y, LT2_PROBES_SIDE_Z };
	int c, axis;

	for (c = 0; c < LT2_PROBES_CASCADES; c++)
	{
		int32_t low[3], high[3], cell[3];

		if (!grid->placed[c])
			continue;
		for (axis = 0; axis < 3; axis++)
		{
			float s = grid->spacing[c];
			float a = (box[0][axis] - margin) / s, b = (box[1][axis] + margin) / s;

			if (!(a <= b) || !(a > -30000.0f) || !(b < 30000.0f))
				break;
			low[axis] = lt2_probes_floor(a);
			high[axis] = lt2_probes_floor(b) + 1;
			if (low[axis] < grid->origin[c][axis])
				low[axis] = grid->origin[c][axis];
			if (high[axis] > grid->origin[c][axis] + side[axis] - 1)
				high[axis] = grid->origin[c][axis] + side[axis] - 1;
			if (low[axis] > high[axis])
				break;
		}
		if (axis < 3)
			continue;
		for (cell[2] = low[2]; cell[2] <= high[2]; cell[2]++)
			for (cell[1] = low[1]; cell[1] <= high[1]; cell[1]++)
				for (cell[0] = low[0]; cell[0] <= high[0]; cell[0]++)
				{
					uint32_t *key = grid->keys[c][lt2_probes_slot(cell)];

					key[0] = key[1] = 0;
				}
		grid->cursor[c] = 0;
	}
}

uint32_t lt2_probes_grid_schedule(struct lt2_probes_grid *grid, uint32_t *list, uint32_t most, uint32_t first_most)
{
	uint32_t count = 0;
	int c;

	for (c = 0; c < LT2_PROBES_CASCADES; c++)
	{
		/* (the first cascade's share, while the second has any to fill) */
		int second_left = grid->placed[1] && grid->cursor[1] < LT2_PROBES_PER_CASCADE;
		uint32_t limit = c == 0 && second_left && first_most < most ? first_most : most, steps = 0;

		if (!grid->placed[c])
			continue;
		while (grid->cursor[c] < LT2_PROBES_PER_CASCADE && count < limit && steps++ < LT2_PROBES_WALK_MOST)
		{
			uint32_t local = lt2_probes_order[grid->cursor[c]], key[2], slot, *had;
			int32_t cell[3];

			cell[0] = grid->origin[c][0] + (int32_t)(local % LT2_PROBES_SIDE_X);
			cell[1] = grid->origin[c][1] + (int32_t)(local / LT2_PROBES_SIDE_X % LT2_PROBES_SIDE_Y);
			cell[2] = grid->origin[c][2] + (int32_t)(local / (LT2_PROBES_SIDE_X * LT2_PROBES_SIDE_Y));
			slot = lt2_probes_slot(cell);
			lt2_probes_key(cell, grid->generation, key);
			had = grid->keys[c][slot];
			if (had[0] != key[0] || had[1] != key[1])
			{
				had[0] = key[0];
				had[1] = key[1];
				list[count++] = slot | (uint32_t)c << LT2_PROBES_ENTRY_CASCADE_SHIFT;
			}
			grid->cursor[c]++;
		}
	}
	return count;
}

void lt2_probes_grid_unschedule(struct lt2_probes_grid *grid, const uint32_t *list, uint32_t count)
{
	uint32_t k;

	for (k = 0; k < count; k++)
	{
		uint32_t c = list[k] >> LT2_PROBES_ENTRY_CASCADE_SHIFT;
		uint32_t slot = list[k] & ((1u << LT2_PROBES_ENTRY_CASCADE_SHIFT) - 1u);

		if (c >= LT2_PROBES_CASCADES || slot >= LT2_PROBES_PER_CASCADE)
			continue;
		grid->keys[c][slot][0] = grid->keys[c][slot][1] = 0;
		grid->cursor[c] = 0;
	}
}
