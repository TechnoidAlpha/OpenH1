/*
XGPU_VULKAN_LT2_LIGHTS_GRID.C

lt2, lane D's core: the frame's lights classified and the world grid of the
changing lights that can reach each place (xgpu_vulkan_lt2_lights_grid.h). The
lights are read as the old pass reads them (xgpu_vulkan_lt.c's lt_table and
lt_record: the same rows, power, ranges and cones), so lt2's picture and the
old pass's are of the same lights.

Classified:
- the suns: the list's directional records the lightmap lit directly
  (LIGHTMAP_DIRECT), but the sky's stand-ins (a level lit live: the dome and
  the wide fills, whose light is the sky map's: lt_sky_stand_in);
- the still lights: the list's point, spot and panel records the game classed
  still (XGPU_LT_LIGHT_STILL) and the backend has not seen change
  (SCENE_LIGHT_STILL): kept for the map from the first list that has them,
  out of view too, until one is seen to change (SCENE_LIGHT_DEMOTED: then it
  is a changing light, and its box a change for the bake). The bake's;
- the changing lights: the dynamic lights' block's rows (the lights the game
  draws this frame, the flashlights among them), each with its list record
  where it has one, but the still ones.
*/

#include "xgpu_vulkan_lt2_lights_grid.h"
#include "lt/scene_records.glsl"
#include "../game/lt_sky_fill.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(LT2_GRID_X == 64 && LT2_GRID_Y == 64 && LT2_GRID_Z == 32 && LT2_CELL_TEXELS == 2 &&
	LT2_CELL_CAP == 24, "lt/lt2_lights.glsl's grid");
_Static_assert(LT2_LIGHTS_MOST <= 256, "a slot a byte");
_Static_assert(LT2_COOKIE_ROWS * LT2_GRID_WIDTH * 16 >= LT2_COOKIE_SIZE * LT2_COOKIE_SIZE, "the cookie's rows");

/* the cookie's and the block's places (xgpu.h's, which this file does not
include: the old pass's lt_record and lt_table's disk) */
#define LT2_DISK_SCALE 0.05f
#define LT2_DISK_LEAST 0.1f
#define LT2_DISK_MOST 0.5f
/* (a cell's box grown so that a point on its face, which the GPU may put in
either cell, is in both) */
#define LT2_CELL_MARGIN 0.01f

/* ---------- small helpers */

static void lt2_set(float texel[4], float x, float y, float z, float w)
{
	texel[0] = x;
	texel[1] = y;
	texel[2] = z;
	texel[3] = w;
}

static float lt2_bits_float(uint32_t bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

static int lt2_cell_of(float x, int axis)
{
	float c = floorf(x / LT2_CELL);
	int low = axis == 2 ? LT2_CELL_LOW_Z : LT2_CELL_LOW_XY, high = axis == 2 ? LT2_CELL_HIGH_Z : LT2_CELL_HIGH_XY;

	if (!(c >= (float)low))
		return low;
	if (c > (float)high)
		return high;
	return (int)c;
}

static uint32_t lt2_key(const int c[3])
{
	return (uint32_t)(c[0] + 1024) | (uint32_t)(c[1] + 1024) << 11 | (uint32_t)(c[2] + 512) << 22;
}

static int lt2_wrap(int value, int size)
{
	int m = value % size;

	return m < 0 ? m + size : m;
}

/* a cell's entry: its grid row and first texel */
static uint32_t *lt2_entry(struct lt2_lights *lights, const int c[3], int *row, int *texel)
{
	int x = lt2_wrap(c[0], LT2_GRID_X), y = lt2_wrap(c[1], LT2_GRID_Y), z = lt2_wrap(c[2], LT2_GRID_Z);

	*row = z * LT2_GRID_Y + y;
	*texel = x * LT2_CELL_TEXELS;
	return lights->grid[*row][*texel];
}

static uint32_t lt2_id_hash(const uint32_t id[2], uint32_t size)
{
	return ((id[0] * 2654435761u) ^ (id[1] * 2246822519u)) & (size - 1u);
}

/* ---------- the demoted ids */

static int lt2_demoted(const struct lt2_lights *lights, const uint32_t id[2])
{
	uint32_t at;

	for (at = lt2_id_hash(id, 1024u); lights->demoted[at][1]; at = (at + 1u) & 1023u)
		if (lights->demoted[at][0] == id[0] && lights->demoted[at][1] == id[1])
			return 1;
	return 0;
}

static void lt2_demote(struct lt2_lights *lights, const uint32_t id[2])
{
	uint32_t at;

	if (!id[1] || lights->demoted_count >= 768 || lt2_demoted(lights, id))
		return;
	for (at = lt2_id_hash(id, 1024u); lights->demoted[at][1]; at = (at + 1u) & 1023u)
		;
	lights->demoted[at][0] = id[0];
	lights->demoted[at][1] = id[1];
	lights->demoted_count++;
}

/* ---------- the changes for the bake */

static void lt2_changed(struct lt2_lights *lights, const float low[3], const float high[3])
{
	int axis;

	if (lights->changed_count < LT2_CHANGED_MOST)
	{
		for (axis = 0; axis < 3; axis++)
		{
			lights->changed[lights->changed_count][0][axis] = low[axis];
			lights->changed[lights->changed_count][1][axis] = high[axis];
		}
		lights->changed_count++;
		return;
	}
	/* (past the most: the last box grows to hold them all) */
	for (axis = 0; axis < 3; axis++)
	{
		float (*box)[3] = lights->changed[LT2_CHANGED_MOST - 1];

		if (low[axis] < box[0][axis])
			box[0][axis] = low[axis];
		if (high[axis] > box[1][axis])
			box[1][axis] = high[axis];
	}
}

/* a light's (its record's texels) reach as a box of the world; a sun's every place */
static void lt2_changed_light(struct lt2_lights *lights, const float t[4][4])
{
	float low[3], high[3], range = t[0][3];
	int axis;

	if ((int)t[2][3] == LT2_SHAPE_SUN || !(range > 0.0f) || range > LT2_RANGE_MOST)
		range = (int)t[2][3] == LT2_SHAPE_SUN ? 1.0e6f : LT2_RANGE_MOST;
	for (axis = 0; axis < 3; axis++)
	{
		float middle = (int)t[2][3] == LT2_SHAPE_SUN ? 0.0f : t[0][axis];

		low[axis] = middle - range;
		high[axis] = middle + range;
	}
	lt2_changed(lights, low, high);
}

/* ---------- the gels (xgpu_vulkan_lt.c's lt_gel: entries kept while named this frame or the last) */

static int lt2_gel(struct lt2_lights *lights, const struct lt2_lights_input *input, uint32_t texture)
{
	uint32_t entry, free = 8;

	if (!input->gel_found || !input->gel_found(input->context, texture))
		return -1;
	for (entry = 0; entry < 8; entry++)
	{
		if (lights->gels[entry] == texture)
		{
			lights->gel_named[entry] = lights->gel_frame;
			return (int)entry + 1;
		}
		if (free == 8 && (!lights->gels[entry] || lights->gel_named[entry] + 1 < lights->gel_frame))
			free = entry;
	}
	if (free == 8)
	{
		lights->gels_full_said = 1;
		return -1;
	}
	lights->gels[free] = texture;
	lights->gel_named[free] = lights->gel_frame;
	return (int)free + 1;
}

/* ---------- a light's record */

static int lt2_sky_stand_in(const struct xgpu_stream_lt_light *light)
{
	return (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
		((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= LT_SKY_FILL_NARROWEST);
}

static uint32_t lt2_flags(const struct xgpu_stream_lt_light *light)
{
	uint32_t flags = 0;

	if (light->flags & XGPU_LT_LIGHT_FIRST_PERSON)
		flags |= LT2_LIGHT_FIRST_PERSON;
	if (light->flags & XGPU_LT_LIGHT_FLASHLIGHT)
		flags |= LT2_LIGHT_FLASHLIGHT;
	if (light->flags & XGPU_LT_LIGHT_NO_SPECULAR)
		flags |= LT2_LIGHT_NO_SPECULAR;
	if (light->flags & XGPU_LT_LIGHT_PROJECTILE)
		flags |= LT2_LIGHT_PROJECTILE;
	if (light->flags & XGPU_LT_LIGHT_MODELS_ONLY)
		flags |= LT2_LIGHT_MODELS_ONLY;
	if (light->flags & XGPU_LT_LIGHT_REAL_SKY)
		flags |= LT2_LIGHT_SKY;
	return flags;
}

/* a point, spot or panel record's texels (gel: its gel cube's entry plus 1,
0 none); as lt_table's row */
static void lt2_from_record(const struct xgpu_stream_lt_light *light, int gel, uint32_t extra, float t[8][4])
{
	int shape = light->kind == XGPU_LT_LIGHT_SPOT ? LT2_SHAPE_SPOT : light->kind == XGPU_LT_LIGHT_PANEL ?
		LT2_SHAPE_PANEL : LT2_SHAPE_POINT;
	float gel_code = 0.0f, gel_width = 0.0f;

	if (light->gel_slot >= XGPU_LT_GEL_TEXTURE && gel > 0)
	{
		gel_code = (float)gel;
		gel_width = light->gel_width;
	}
	else if (light->gel_slot >= 0 && light->gel_slot < XGPU_LT_GEL_TEXTURE && light->gel_width > 0.0f)
	{
		/* (the flashlight table's slot: the one cookie, di.glsl's t5.y >= 0) */
		gel_code = -1.0f;
		gel_width = light->gel_width;
	}
	memset(t, 0, sizeof(float) * 8 * 4);
	lt2_set(t[0], light->emitter[0], light->emitter[1], light->emitter[2], light->range > 0.0f ? light->range : 0.0f);
	lt2_set(t[1], light->power[0], light->power[1], light->power[2], shape == LT2_SHAPE_SPOT ? light->cone_outer : -1.0f);
	lt2_set(t[2], light->forward[0], light->forward[1], light->forward[2], (float)shape);
	lt2_set(t[3], light->emitter_radius, gel_code, gel_width, shape == LT2_SHAPE_SPOT ? light->cone_inner : -1.0f);
	lt2_set(t[4], light->up[0], light->up[1], light->up[2], lt2_bits_float(lt2_flags(light) | extra));
	lt2_set(t[5], light->left[0], light->left[1], light->left[2],
		(light->flags & (XGPU_LT_LIGHT_PROJECTILE | XGPU_LT_LIGHT_NOT_OWN_OBJECT)) &&
		(light->owner || light->object != 0xffffffffu) ?
		(float)(light->owner ? light->owner : (light->object & 0xFFFFu) + 1u) : 0.0f);
	lt2_set(t[6], light->position[0], light->position[1], light->position[2], (float)light->owner);
	lt2_set(t[7], light->object != 0xffffffffu ? (float)((light->object & 0xFFFFu) + 1u) : 0.0f,
		(float)((light->id[0] ^ light->id[1] * 0x9e3779b9u) & 0xFFFFFu), 0.0f, 0.0f);
}

/* a block row without a record: its position and 1 / radius, colour (w a
panel's area or a spot's cone offset), cone (axis, scale); lt_table's */
static void lt2_from_block(const float position[4], const float color[4], const float cone[4], int panel,
	int row, float t[8][4])
{
	float reach = 1.0f / fabsf(position[3]), disk = reach * LT2_DISK_SCALE, scale = cone[3];
	float ux = fabsf(cone[2]) < 0.9f ? 0.0f : 1.0f, uz = 1.0f - ux;
	float lx = cone[1] * uz, ly = cone[2] * ux - cone[0] * uz, lz = -cone[1] * ux, length;
	int shape = panel ? LT2_SHAPE_PANEL : scale > 0.0f ? LT2_SHAPE_SPOT : LT2_SHAPE_POINT;

	disk = disk < LT2_DISK_LEAST ? LT2_DISK_LEAST : disk > LT2_DISK_MOST ? LT2_DISK_MOST : disk;
	length = sqrtf(lx * lx + ly * ly + lz * lz);
	length = length > 0.0f ? 1.0f / length : 0.0f;
	lx *= length;
	ly *= length;
	lz *= length;
	memset(t, 0, sizeof(float) * 8 * 4);
	lt2_set(t[0], position[0], position[1], position[2], reach);
	lt2_set(t[1], color[0], color[1], color[2], shape == LT2_SHAPE_SPOT ? -color[3] / scale : -1.0f);
	lt2_set(t[2], cone[0], cone[1], cone[2], (float)shape);
	lt2_set(t[3], shape == LT2_SHAPE_PANEL && color[3] > 0.0f ? sqrtf(color[3]) : disk, 0.0f, 0.0f,
		shape == LT2_SHAPE_SPOT ? -color[3] / scale + 1.0f / scale : -1.0f);
	lt2_set(t[4], ly * cone[2] - lz * cone[1], lz * cone[0] - lx * cone[2], lx * cone[1] - ly * cone[0],
		lt2_bits_float(LT2_LIGHT_BLOCK_ONLY));
	lt2_set(t[5], lx, ly, lz, 0.0f);
	lt2_set(t[6], position[0], position[1], position[2], 0.0f);
	lt2_set(t[7], 0.0f, (float)(0x80000u | (unsigned)row), 0.0f, 0.0f);
}

/* the list's record of the block's light at position (its 1 / radius in w):
the same place (within a millimetre) and reach (lt_record) */
static int lt2_record(const struct xgpu_stream_lt_light *list, int count, const float position[4])
{
	int index;

	for (index = 0; index < count; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];
		float dx = light->position[0] - position[0], dy = light->position[1] - position[1];
		float dz = light->position[2] - position[2], reach = position[3] != 0.0f ? 1.0f / fabsf(position[3]) : 0.0f;

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL && dx * dx + dy * dy + dz * dz < 1.0e-6f &&
			fabsf(light->range - reach) <= 1.0e-3f * (reach > 1.0f ? reach : 1.0f))
			return index;
	}
	return -1;
}

/* ---------- the grid's tests */

/* a sphere (middle s, radius r) and a cone (apex a, unit axis f, the cosine of
its half angle) meet */
static int lt2_sphere_cone(const float s[3], float r, const float a[3], const float f[3], float cosine)
{
	float v[3], d2, d, along, ct, st, sb, cb;
	int axis;

	if (cosine <= -1.0f)
		return 1;
	for (axis = 0; axis < 3; axis++)
		v[axis] = s[axis] - a[axis];
	d2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	if (d2 <= r * r)
		return 1;
	d = sqrtf(d2);
	along = v[0] * f[0] + v[1] * f[1] + v[2] * f[2];
	ct = along / d;
	ct = ct > 1.0f ? 1.0f : ct < -1.0f ? -1.0f : ct;
	st = sqrtf(1.0f - ct * ct);
	sb = r / d;
	cb = sqrtf(1.0f - sb * sb);
	/* (inside where the angle off the axis less the sphere's own is within
	the cone's: cos(t - b) >= cosine, or t <= b) */
	return ct >= cb || ct * cb + st * sb >= cosine;
}

/* a light's reach for the grid: its range from the farthest point of its
disk (the old pass's window is the distance from the disk's point it samples) */
static float lt2_reach(const float t[8][4])
{
	float range = t[0][3];

	return (range > 0.0f && range <= LT2_RANGE_MOST ? range : LT2_RANGE_MOST) + (t[3][0] > 0.0f ? t[3][0] : 0.0f);
}

/* whether a light can reach the cell c, and its strength at the cell's box */
static int lt2_reaches(const float t[8][4], const int c[3], float *strength)
{
	float low[3], high[3], middle[3], d2 = 0.0f, r = lt2_reach(t), cell_radius, d, profile, window, x;
	int axis, shape = (int)t[2][3];
	float floor2 = t[3][0] * t[3][0];

	for (axis = 0; axis < 3; axis++)
	{
		float p = t[0][axis], nearest;

		low[axis] = (float)c[axis] * LT2_CELL - LT2_CELL_MARGIN;
		high[axis] = (float)(c[axis] + 1) * LT2_CELL + LT2_CELL_MARGIN;
		middle[axis] = 0.5f * (low[axis] + high[axis]);
		nearest = p < low[axis] ? low[axis] : p > high[axis] ? high[axis] : p;
		d2 += (p - nearest) * (p - nearest);
	}
	if (d2 >= r * r)
		return 0;
	cell_radius = 0.5f * sqrtf(3.0f) * (LT2_CELL + 2.0f * LT2_CELL_MARGIN);
	/* (a spot's cone, a panel's front, from its emitter's middle, the cell's
	sphere grown by the emitter's disk; a gel's pyramid from its origin. A
	flashlight's cone from its gel's origin too: the view's flashlight lights
	the weapon in hand from behind the eye, lt2_lights.glsl's
	lt2_light_centre, and the weapon is partly behind its lamp) */
	if (shape == LT2_SHAPE_SPOT || shape == LT2_SHAPE_PANEL)
	{
		float cosine = shape == LT2_SHAPE_SPOT && t[1][3] > 0.0f ? t[1][3] : 0.0f;
		uint32_t flags;

		memcpy(&flags, &t[4][3], sizeof(flags));
		if (!lt2_sphere_cone(middle, cell_radius + t[3][0], t[0], t[2], cosine) &&
			!((flags & LT2_LIGHT_FLASHLIGHT) && lt2_sphere_cone(middle, cell_radius, t[6], t[2], cosine)))
			return 0;
	}
	if (t[3][2] > 0.0f && t[3][1] != 0.0f &&
		!lt2_sphere_cone(middle, cell_radius, t[6], t[2], 1.0f / sqrtf(1.0f + 2.0f * t[3][2] * t[3][2])))
		return 0;
	if (floor2 < 0.01f)
		floor2 = 0.01f;
	profile = 1.0f / (d2 > floor2 ? d2 : floor2);
	d = sqrtf(d2);
	x = t[0][3] > 0.0f ? d / t[0][3] : 0.0f;
	window = 1.0f - x * x * x * x;
	window = window > 0.0f ? window * window : 0.0f;
	*strength = (0.2126f * t[1][0] + 0.7152f * t[1][1] + 0.0722f * t[1][2]) * profile * window;
	/* (a light of no light at the cell's nearest point still listed: its
	window at the box is 0 only at its range's edge) */
	if (!(*strength > 0.0f))
		*strength = 0.0f;
	return 1;
}

/* a light's cells (inclusive), kept to the keys' range */
static int lt2_box(const float t[8][4], int box[2][3])
{
	float r = lt2_reach(t) + LT2_CELL_MARGIN;
	int axis;

	if ((int)t[2][3] == LT2_SHAPE_SUN)
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		if (!(t[0][axis] == t[0][axis]))
			return 0;
		box[0][axis] = lt2_cell_of(t[0][axis] - r, axis);
		box[1][axis] = lt2_cell_of(t[0][axis] + r, axis);
	}
	return 1;
}

static void lt2_dirty(struct lt2_lights *lights, int row, int low, int high)
{
	if (lights->dirty[row][1] == 0)
	{
		lights->dirty[row][0] = (uint16_t)low;
		lights->dirty[row][1] = (uint16_t)high;
		return;
	}
	if (low < lights->dirty[row][0])
		lights->dirty[row][0] = (uint16_t)low;
	if (high > lights->dirty[row][1])
		lights->dirty[row][1] = (uint16_t)high;
}

/* the cell c's list made again from every light */
static void lt2_cell_make(struct lt2_lights *lights, const int c[3])
{
	int slots[LT2_LIGHTS_MOST], count = 0, slot, k, row, texel;
	float strengths[LT2_LIGHTS_MOST];
	uint32_t entry[LT2_CELL_TEXELS][4], key = lt2_key(c), *at = lt2_entry(lights, c, &row, &texel);
	unsigned char *bytes = (unsigned char *)entry;

	for (slot = 0; slot < lights->top; slot++)
	{
		const struct lt2_lights_slot *s = &lights->slots[slot];
		float strength;

		if (!s->used || !s->boxed || c[0] < s->box[0][0] || c[0] > s->box[1][0] || c[1] < s->box[0][1] ||
			c[1] > s->box[1][1] || c[2] < s->box[0][2] || c[2] > s->box[1][2] ||
			!lt2_reaches((const float (*)[4])lights->rows[LT2_LIGHT_ROW_CHANGING + slot], c, &strength))
			continue;
		/* (strongest first: an insertion) */
		for (k = count; k > 0 && strengths[k - 1] < strength; k--)
		{
			strengths[k] = strengths[k - 1];
			slots[k] = slots[k - 1];
		}
		strengths[k] = strength;
		slots[k] = slot;
		count++;
	}
	lights->cells_made++;
	if (count > LT2_CELL_CAP)
	{
		lights->cells_over++;
		count = LT2_CELL_CAP;
	}
	if (count > lights->longest)
		lights->longest = count;
	memset(entry, 0, sizeof(entry));
	if (count)
	{
		entry[0][0] = key;
		entry[0][1] = (uint32_t)count;
		for (k = 0; k < count; k++)
			bytes[8 + k] = (unsigned char)slots[k];
	}
	else if (at[0] != key)
		/* (none, and the entry another cell's (the window's last) or none:
		it reads as none for this cell as it is) */
		return;
	if (!memcmp(at, entry, sizeof(entry)))
		return;
	memcpy(at, entry, sizeof(entry));
	lt2_dirty(lights, row, texel, texel + LT2_CELL_TEXELS);
}

/* the cells of a box of cells in the window made again (each once a frame) */
static void lt2_cells_make(struct lt2_lights *lights, const int box[2][3])
{
	int c[3], low[3], high[3], axis;
	const int size[3] = { LT2_GRID_X, LT2_GRID_Y, LT2_GRID_Z };

	for (axis = 0; axis < 3; axis++)
	{
		low[axis] = box[0][axis] > lights->origin[axis] ? box[0][axis] : lights->origin[axis];
		high[axis] = box[1][axis] < lights->origin[axis] + size[axis] - 1 ? box[1][axis] :
			lights->origin[axis] + size[axis] - 1;
		if (low[axis] > high[axis])
			return;
	}
	for (c[2] = low[2]; c[2] <= high[2]; c[2]++)
		for (c[1] = low[1]; c[1] <= high[1]; c[1]++)
			for (c[0] = low[0]; c[0] <= high[0]; c[0]++)
			{
				uint32_t index = (uint32_t)((lt2_wrap(c[2], LT2_GRID_Z) * LT2_GRID_Y + lt2_wrap(c[1], LT2_GRID_Y)) *
					LT2_GRID_X + lt2_wrap(c[0], LT2_GRID_X));

				if (lights->stamps[index] == lights->serial)
					continue;
				lights->stamps[index] = lights->serial;
				lt2_cell_make(lights, c);
			}
}

/* the window moved: the entries of cells out of it emptied (a cell out of the
window is never made again while it is out, so its entry, where no cell in
the window has taken its place, would keep a list of slots since given to
other lights) */
static void lt2_window_clear(struct lt2_lights *lights)
{
	int row, texel, axis;
	const int size[3] = { LT2_GRID_X, LT2_GRID_Y, LT2_GRID_Z };

	for (row = 0; row < LT2_GRID_ROWS; row++)
		for (texel = 0; texel < LT2_GRID_WIDTH; texel += LT2_CELL_TEXELS)
		{
			uint32_t *entry = lights->grid[row][texel], key = entry[0];
			int c[3], inside = 1;

			if (!key)
				continue;
			c[0] = (int)(key & 2047u) - 1024;
			c[1] = (int)(key >> 11 & 2047u) - 1024;
			c[2] = (int)(key >> 22) - 512;
			for (axis = 0; axis < 3; axis++)
				inside &= c[axis] >= lights->origin[axis] && c[axis] < lights->origin[axis] + size[axis];
			if (inside)
				continue;
			memset(entry, 0, LT2_CELL_TEXELS * 16);
			lt2_dirty(lights, row, texel, texel + LT2_CELL_TEXELS);
		}
}

/* ---------- the still set */

static int lt2_still_find(const struct lt2_lights *lights, const uint32_t id[2])
{
	int index;

	for (index = 0; index < lights->still_count; index++)
		if (lights->still_ids[index][0] == id[0] && lights->still_ids[index][1] == id[1])
			return index;
	return -1;
}

static void lt2_still_remove(struct lt2_lights *lights, int index)
{
	float (*row)[4] = lights->rows[LT2_LIGHT_ROW_STILL + index];
	int last = lights->still_count - 1;

	lt2_changed_light(lights, (const float (*)[4])row);
	if (index != last)
	{
		memcpy(lights->still_ids[index], lights->still_ids[last], sizeof(lights->still_ids[0]));
		memcpy(row, lights->rows[LT2_LIGHT_ROW_STILL + last], sizeof(lights->rows[0]));
	}
	memset(lights->rows[LT2_LIGHT_ROW_STILL + last], 0, sizeof(lights->rows[0]));
	lights->still_count = last;
}

void lt2_lights_forget(struct lt2_lights *lights)
{
	while (lights->still_count > 0)
		lt2_still_remove(lights, lights->still_count - 1);
	memset(lights->demoted, 0, sizeof(lights->demoted));
	lights->demoted_count = 0;
}

/* the list's still records into the set, its demoted ones out of it (once a
list) */
static void lt2_still_take(struct lt2_lights *lights, const struct lt2_lights_input *input)
{
	int index, fresh = input->listed > 0, forget = input->emitters_new;

	if (!input->bits)
		return;
	/* (a map let go of: the list after it compared with none, every light
	new at a cut; or a light seen demoted classed still again, which only a
	map's forgetting does) */
	for (index = 0; index < input->listed; index++)
	{
		const struct xgpu_stream_lt_light *light = &input->list[index];

		if (!(input->bits[index] & SCENE_LIGHT_NEW))
			fresh = 0;
		if ((input->bits[index] & SCENE_LIGHT_STILL) && lt2_demoted(lights, light->id))
			forget = 1;
	}
	if (forget || (fresh && input->cut && lights->list_seen))
		lt2_lights_forget(lights);
	for (index = 0; index < input->listed; index++)
	{
		const struct xgpu_stream_lt_light *light = &input->list[index];
		uint32_t bits = input->bits[index];
		int at;

		if (light->kind != XGPU_LT_LIGHT_POINT && light->kind != XGPU_LT_LIGHT_SPOT &&
			light->kind != XGPU_LT_LIGHT_PANEL)
			continue;
		if (bits & SCENE_LIGHT_DEMOTED)
		{
			lt2_demote(lights, light->id);
			at = lt2_still_find(lights, light->id);
			if (at >= 0)
				lt2_still_remove(lights, at);
			continue;
		}
		if (!(bits & SCENE_LIGHT_STILL) || (light->flags & XGPU_LT_LIGHT_UNSTABLE_ID) ||
			lt2_still_find(lights, light->id) >= 0 || lights->still_count >= LT2_LIGHTS_STILL_MOST)
			continue;
		{
			float t[8][4];
			int gel = light->gel_slot >= XGPU_LT_GEL_TEXTURE ?
				lt2_gel(lights, input, (uint32_t)(light->gel_slot - XGPU_LT_GEL_TEXTURE)) : 0;

			/* (a gel not found yet: the light waits for it, never baked
			without it) */
			if (gel < 0)
				continue;
			lt2_from_record(light, gel, LT2_LIGHT_STILL, t);
			memcpy(lights->rows[LT2_LIGHT_ROW_STILL + lights->still_count], t, sizeof(t));
			memcpy(lights->still_ids[lights->still_count], light->id, sizeof(light->id));
			lights->still_count++;
			lt2_changed_light(lights, (const float (*)[4])t);
		}
	}
}

/* ---------- the frame */

void lt2_lights_reset(struct lt2_lights *lights)
{
	memset(lights, 0, sizeof(*lights));
	lights->all_dirty = 1;
}

/* the suns into rows 0 to suns; their change a change of every place */
static void lt2_suns(struct lt2_lights *lights, const struct lt2_lights_input *input)
{
	float rows[LT2_LIGHTS_SUNS][LT2_LIGHT_TEXELS][4];
	int index, suns = 0;

	memset(rows, 0, sizeof(rows));
	for (index = 0; index < input->listed && suns < LT2_LIGHTS_SUNS; index++)
	{
		const struct xgpu_stream_lt_light *light = &input->list[index];
		float (*t)[4] = rows[suns];

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT) ||
			lt2_sky_stand_in(light))
			continue;
		lt2_set(t[0], light->forward[0], light->forward[1], light->forward[2], 0.0f);
		lt2_set(t[1], light->power[0], light->power[1], light->power[2], cosf(0.5f * light->angular_diameter));
		lt2_set(t[2], light->forward[0], light->forward[1], light->forward[2], (float)LT2_SHAPE_SUN);
		lt2_set(t[3], light->angular_diameter, 0.0f, 0.0f, -1.0f);
		lt2_set(t[4], light->up[0], light->up[1], light->up[2], lt2_bits_float(lt2_flags(light) | LT2_LIGHT_STILL));
		lt2_set(t[5], light->left[0], light->left[1], light->left[2], 0.0f);
		lt2_set(t[7], 0.0f, (float)((light->id[0] ^ light->id[1] * 0x9e3779b9u) & 0xFFFFFu), 0.0f, 0.0f);
		suns++;
	}
	/* (no list this frame: the suns kept) */
	if (!input->list && lights->suns)
		return;
	if (suns != lights->suns || memcmp(rows, lights->rows, sizeof(rows)))
	{
		/* (the bake's every place, where it had suns or has them) */
		if (suns || lights->suns)
		{
			static const float low[3] = { -1.0e6f, -1.0e6f, -1.0e6f }, high[3] = { 1.0e6f, 1.0e6f, 1.0e6f };

			lt2_changed(lights, low, high);
		}
		memcpy(lights->rows, rows, sizeof(rows));
		lights->suns = suns;
	}
}

/* the frame's changing lights: their texels and ids (count of them) */
struct lt2_frame_light
{
	float t[8][4];
	uint32_t id[2];
	int identified, slot;
};

static int lt2_changing(struct lt2_lights *lights, const struct lt2_lights_input *input,
	struct lt2_frame_light *out)
{
	int row, count = 0;

	for (row = 0; row < input->rows && count < LT2_LIGHTS_MOST; row++)
	{
		const float *position = input->position[row], *color = input->color[row];
		struct lt2_frame_light *light = &out[count];
		int record;

		/* (a light of no colour: none, as lt_table) */
		if (!(fabsf(position[3]) > 0.0f) || !(color[0] > 0.0f || color[1] > 0.0f || color[2] > 0.0f))
			continue;
		record = input->list ? lt2_record(input->list, input->listed, position) : -1;
		if (record >= 0)
		{
			const struct xgpu_stream_lt_light *r = &input->list[record];
			int gel = 0;

			/* (still: the bake's) */
			if (input->bits && (input->bits[record] & SCENE_LIGHT_STILL))
				continue;
			if (r->gel_slot >= XGPU_LT_GEL_TEXTURE)
				gel = lt2_gel(lights, input, (uint32_t)(r->gel_slot - XGPU_LT_GEL_TEXTURE));
			if (gel < 0)
				continue;
			lt2_from_record(r, gel, 0u, light->t);
			light->identified = !(r->flags & XGPU_LT_LIGHT_UNSTABLE_ID);
			memcpy(light->id, r->id, sizeof(light->id));
		}
		else
		{
			int panel = input->panels && (input->panels[row >> 5] & (1u << (row & 31)));

			lt2_from_block(position, color, input->cone[row], panel, row, light->t);
			light->identified = 0;
			light->id[0] = light->id[1] = 0;
		}
		light->slot = -1;
		count++;
	}
	return count;
}

/* the objects' glows as changing lights (the needler's crystals, plasma, a
glowing weapon dropped): each object's self-illuminated triangles one point
light at their light's middle, its disk of their whole area, its owner the
object's (its shadow rays and its own surfaces leave the object out: the
light is inside it, as a projectile's is). Its power from the triangles'
own: a triangle of radiance L and area A sends L A cos into its hemisphere,
L A / 4 over the whole sphere (L A / 2 glowing both ways), so in lt2's units
(E / pi = P / d^2) P = sum L A k / pi, k a quarter or a half. Its reach where
its light falls under the display's least step (LT2_LAMP_LEAST). The
strongest LT2_LAMP_LIGHTS at the eye (P over the larger of its distance's
square and its disk's) taken; the count added to out */
static int lt2_lamps(const struct lt2_lights_input *input, struct lt2_frame_light *out, int room)
{
	struct
	{
		uint32_t owner;
		float power[3], middle[3], weight, area;
	} groups[64];
	float rank[64];
	int count = 0, index, k, taken = 0, chosen[LT2_LAMP_LIGHTS];

	if (room <= 0)
		return 0;
	for (index = 0; input->glows && index < input->glow_count; index++)
	{
		const struct lt2_glow_in *glow = &input->glows[index];
		float luminance = 0.2126f * glow->power[0] + 0.7152f * glow->power[1] + 0.0722f * glow->power[2];
		int group;

		if (!(luminance > 0.0f) || !(luminance < 1.0e6f) || !(glow->weight > 0.0f) || !(glow->area > 0.0f) ||
			!(glow->area < 1.0e6f) || !(glow->weight < 1.0e12f))
			continue;
		for (k = 0; k < 3 && glow->middle[k] == glow->middle[k] && fabsf(glow->middle[k]) < 1.0e6f; k++)
			;
		if (k < 3)
			continue;
		for (group = 0; group < count && groups[group].owner != glow->owner; group++)
			;
		if (group == count)
		{
			if (count == 64)
				continue;
			memset(&groups[group], 0, sizeof(groups[group]));
			groups[group].owner = glow->owner;
			count++;
		}
		for (k = 0; k < 3; k++)
		{
			groups[group].power[k] += glow->power[k];
			groups[group].middle[k] += glow->weight * glow->middle[k];
		}
		groups[group].weight += glow->weight;
		groups[group].area += glow->area;
	}
	for (index = 0; input->lamps && index < input->lamp_count; index++)
	{
		const struct lt2_lamp_in *lamp = &input->lamps[index];
		const float *c = lamp->corners;
		float e1[3], e2[3], cross[3], area, share, glow;
		int group;

		for (k = 0; k < 3; k++)
		{
			e1[k] = c[3 + k] - c[k];
			e2[k] = c[6 + k] - c[k];
		}
		cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
		cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
		cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
		area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
		share = (lamp->both_sides ? 0.5f : 0.25f) * area / 3.14159265f;
		glow = 0.2126f * lamp->radiance[0] + 0.7152f * lamp->radiance[1] + 0.0722f * lamp->radiance[2];
		if (!(area > 0.0f) || !(glow > 0.0f) || !(area < 1.0e6f) || !(glow < 1.0e6f))
			continue;
		for (group = 0; group < count && groups[group].owner != lamp->owner; group++)
			;
		if (group == count)
		{
			if (count == 64)
				continue;
			memset(&groups[group], 0, sizeof(groups[group]));
			groups[group].owner = lamp->owner;
			count++;
		}
		for (k = 0; k < 3; k++)
		{
			groups[group].power[k] += lamp->radiance[k] * share;
			groups[group].middle[k] += glow * area * (c[k] + c[3 + k] + c[6 + k]) / 3.0f;
		}
		groups[group].weight += glow * area;
		groups[group].area += area;
	}
	/* (the strongest at the eye) */
	for (index = 0; index < count; index++)
	{
		float d2 = 0.0f, r2 = groups[index].area / 3.14159265f, p = 0.2126f * groups[index].power[0] +
			0.7152f * groups[index].power[1] + 0.0722f * groups[index].power[2];

		for (k = 0; k < 3; k++)
		{
			groups[index].middle[k] /= groups[index].weight;
			d2 += (groups[index].middle[k] - input->camera[k]) * (groups[index].middle[k] - input->camera[k]);
		}
		rank[index] = p / (d2 > r2 ? d2 : r2);
	}
	for (taken = 0; taken < LT2_LAMP_LIGHTS && taken < room; taken++)
	{
		int best = -1;

		for (index = 0; index < count; index++)
		{
			for (k = 0; k < taken && chosen[k] != index; k++)
				;
			if (k == taken && (best < 0 || rank[index] > rank[best]))
				best = index;
		}
		if (best < 0)
			break;
		chosen[taken] = best;
	}
	for (index = 0; index < taken; index++)
	{
		const float *p = groups[chosen[index]].power, *m = groups[chosen[index]].middle;
		struct lt2_frame_light *light = &out[index];
		float luminance = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
		float reach = sqrtf(luminance / LT2_LAMP_LEAST), owner = (float)groups[chosen[index]].owner;

		memset(light->t, 0, sizeof(light->t));
		lt2_set(light->t[0], m[0], m[1], m[2], reach);
		lt2_set(light->t[1], p[0], p[1], p[2], -1.0f);
		lt2_set(light->t[2], 0.0f, 0.0f, 1.0f, (float)LT2_SHAPE_POINT);
		lt2_set(light->t[3], sqrtf(groups[chosen[index]].area / 3.14159265f), 0.0f, 0.0f, -1.0f);
		lt2_set(light->t[4], 1.0f, 0.0f, 0.0f, lt2_bits_float(LT2_LIGHT_PROJECTILE));
		lt2_set(light->t[5], 0.0f, 1.0f, 0.0f, owner);
		lt2_set(light->t[6], m[0], m[1], m[2], owner);
		lt2_set(light->t[7], 0.0f, (float)((groups[chosen[index]].owner * 0x9e3779b9u) & 0xFFFFFu), 0.0f, 0.0f);
		light->id[0] = groups[chosen[index]].owner;
		light->id[1] = 0x4c414d50u;
		light->identified = 1;
		light->slot = -1;
	}
	return taken;
}

/* the frame's lights given their slots: the same light's (its id; a light
without one, the same place, shape and reach) where it had one, else a free
one */
static void lt2_slots(struct lt2_lights *lights, struct lt2_frame_light *frame, int count, int *gone,
	int *gone_count)
{
	unsigned char taken[LT2_LIGHTS_MOST];
	int index, slot;

	memset(taken, 0, sizeof(taken));
	for (index = 0; index < count; index++)
	{
		struct lt2_frame_light *light = &frame[index];

		for (slot = 0; slot < lights->top; slot++)
		{
			const struct lt2_lights_slot *s = &lights->slots[slot];
			const float (*was)[4] = lights->rows[LT2_LIGHT_ROW_CHANGING + slot];

			if (!s->used || taken[slot] || s->identified != light->identified)
				continue;
			if (light->identified ? s->id[0] == light->id[0] && s->id[1] == light->id[1] :
				!memcmp(was[0], light->t[0], sizeof(was[0])) && was[2][3] == light->t[2][3])
			{
				light->slot = slot;
				taken[slot] = 1;
				break;
			}
		}
	}
	/* (the slots no light took: gone) */
	*gone_count = 0;
	for (slot = 0; slot < lights->top; slot++)
	{
		if (lights->slots[slot].used && !taken[slot])
		{
			gone[(*gone_count)++] = slot;
			lights->slots[slot].used = 0;
		}
	}
	/* (the new ones: the lowest free slots) */
	slot = 0;
	for (index = 0; index < count; index++)
	{
		if (frame[index].slot >= 0)
			continue;
		while (slot < LT2_LIGHTS_MOST && (lights->slots[slot].used || taken[slot]))
			slot++;
		if (slot == LT2_LIGHTS_MOST)
			break;
		frame[index].slot = slot;
		taken[slot] = 1;
	}
}

void lt2_lights_frame(struct lt2_lights *lights, const struct lt2_lights_input *input)
{
	static struct lt2_frame_light frame[LT2_LIGHTS_MOST];
	int gone[LT2_LIGHTS_MOST], gone_count, count, index, slot, axis, moved = 0, camera[3];
	int regions[3 * LT2_LIGHTS_MOST][2][3], region_count = 0;
	const int size[3] = { LT2_GRID_X, LT2_GRID_Y, LT2_GRID_Z };

	lights->serial++;
	lights->gel_frame++;
	/* (the last frame's changes gone, those since kept: a forgetting
	between frames) */
	if (lights->changed_count > lights->changed_read)
		memmove(lights->changed, lights->changed[lights->changed_read],
			(size_t)(lights->changed_count - lights->changed_read) * sizeof(lights->changed[0]));
	lights->changed_count -= lights->changed_read;
	lights->changed_read = 0;
	lights->cells_made = lights->cells_over = lights->longest = 0;
	lights->light_rows[0] = LT2_LIGHT_ROWS;
	lights->light_rows[1] = 0;

	/* (the suns; the still set once a list) */
	lt2_suns(lights, input);
	if (input->list && (!lights->list_seen || input->list_frame != lights->list_frame))
	{
		lt2_still_take(lights, input);
		lights->list_frame = input->list_frame;
		lights->list_seen = 1;
	}

	/* (the still lights' gels named, so that their entries are kept) */
	for (index = 0; index < lights->still_count; index++)
	{
		float code = lights->rows[LT2_LIGHT_ROW_STILL + index][3][1];

		if (code > 0.0f && code <= 8.0f)
			lights->gel_named[(int)code - 1] = lights->gel_frame;
	}

	/* (the changing lights, in their slots) */
	count = lt2_changing(lights, input, frame);
	lights->lamps_taken = lt2_lamps(input, frame + count, LT2_LIGHTS_MOST - count);
	lights->lamps_strongest = 0.0f;
	for (index = 0; index < lights->lamps_taken; index++)
	{
		const float *p = frame[count + index].t[1];
		float luminance = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];

		if (luminance > lights->lamps_strongest)
			lights->lamps_strongest = luminance;
	}
	count += lights->lamps_taken;
	lt2_slots(lights, frame, count, gone, &gone_count);
	for (index = 0; index < gone_count; index++)
	{
		struct lt2_lights_slot *s = &lights->slots[gone[index]];

		if (s->boxed)
			memcpy(regions[region_count++], s->box, sizeof(s->box));
		s->boxed = 0;
		memset(lights->rows[LT2_LIGHT_ROW_CHANGING + gone[index]], 0, sizeof(lights->rows[0]));
	}
	lights->changing = 0;
	for (index = 0; index < count; index++)
	{
		struct lt2_frame_light *light = &frame[index];
		struct lt2_lights_slot *s;
		float (*row)[4];
		int fresh, place;

		if (light->slot < 0)
			continue;
		s = &lights->slots[light->slot];
		row = lights->rows[LT2_LIGHT_ROW_CHANGING + light->slot];
		fresh = !s->used;
		/* (its place, reach, shape, cone and gel: all but its power) */
		place = fresh || memcmp(row[0], light->t[0], sizeof(row[0])) || row[1][3] != light->t[1][3] ||
			memcmp(row[2], light->t[2], 3 * sizeof(row[0])) || memcmp(row[6], light->t[6], 3 * sizeof(float));
		s->used = 1;
		s->identified = light->identified;
		memcpy(s->id, light->id, sizeof(s->id));
		if (place)
		{
			if (!fresh && s->boxed)
				memcpy(regions[region_count++], s->box, sizeof(s->box));
			memcpy(row, light->t, sizeof(light->t));
			s->boxed = lt2_box((const float (*)[4])row, s->box);
			if (s->boxed)
				memcpy(regions[region_count++], s->box, sizeof(s->box));
		}
		else
			memcpy(row, light->t, sizeof(light->t));
		if (!lights->range_said && !(light->t[0][3] > 0.0f && light->t[0][3] <= LT2_RANGE_MOST))
			lights->range_said = 1;
		lights->changing++;
	}
	lights->top = 0;
	for (slot = 0; slot < LT2_LIGHTS_MOST; slot++)
		if (lights->slots[slot].used)
			lights->top = slot + 1;

	/* (the window about the camera: moved where the camera left its middle half) */
	for (axis = 0; axis < 3; axis++)
	{
		camera[axis] = lt2_cell_of(input->camera[axis], axis);
		if (!lights->origin_set || abs(camera[axis] - (lights->origin[axis] + size[axis] / 2)) > size[axis] / 4)
			moved = 1;
	}
	if (moved)
	{
		for (axis = 0; axis < 3; axis++)
			lights->origin[axis] = camera[axis] - size[axis] / 2;
		lights->origin_set = 1;
		lt2_window_clear(lights);
		/* (every light's cells, the new ones among them; those made already this
		frame once) */
		for (slot = 0; slot < lights->top; slot++)
			if (lights->slots[slot].used && lights->slots[slot].boxed)
				lt2_cells_make(lights, (const int (*)[3])lights->slots[slot].box);
	}
	for (index = 0; index < region_count; index++)
		lt2_cells_make(lights, (const int (*)[3])regions[index]);

	/* (the cookie) */
	if (input->cookie && memcmp(lights->grid[LT2_COOKIE_ROW], input->cookie, LT2_COOKIE_SIZE * LT2_COOKIE_SIZE))
	{
		memcpy(lights->grid[LT2_COOKIE_ROW], input->cookie, LT2_COOKIE_SIZE * LT2_COOKIE_SIZE);
		for (index = 0; index < LT2_COOKIE_ROWS; index++)
			lt2_dirty(lights, LT2_COOKIE_ROW + index, 0, LT2_GRID_WIDTH);
	}

	/* (the lights' rows the GPU reads this frame: the suns', the slots', the
	still ones') */
	lights->light_rows[0] = 0;
	lights->light_rows[1] = LT2_LIGHT_ROW_STILL + lights->still_count;
	if (lights->light_rows[1] < LT2_LIGHT_ROW_CHANGING + lights->top)
		lights->light_rows[1] = LT2_LIGHT_ROW_CHANGING + lights->top;
	lights->changed_read = lights->changed_count;
}

int lt2_lights_regions(struct lt2_lights *lights, struct lt2_lights_region *regions, int most)
{
	int row = 0, count = 0;

	if (lights->all_dirty)
	{
		lights->all_dirty = 0;
		memset(lights->dirty, 0, sizeof(lights->dirty));
		if (most < 1)
			return 0;
		regions[0].x = regions[0].y = 0;
		regions[0].width = LT2_GRID_WIDTH;
		regions[0].height = LT2_GRID_HEIGHT;
		return 1;
	}
	while (row < LT2_GRID_HEIGHT)
	{
		int low, high, end;

		if (!lights->dirty[row][1])
		{
			row++;
			continue;
		}
		/* (a run of dirty rows, its texels' union) */
		low = lights->dirty[row][0];
		high = lights->dirty[row][1];
		for (end = row + 1; end < LT2_GRID_HEIGHT && lights->dirty[end][1]; end++)
		{
			if (lights->dirty[end][0] < low)
				low = lights->dirty[end][0];
			if (lights->dirty[end][1] > high)
				high = lights->dirty[end][1];
		}
		if (count == most)
		{
			/* (past the most: the rest in one) */
			struct lt2_lights_region *last = &regions[most - 1];
			uint32_t last_end = last->y + last->height, x_end = last->x + last->width;
			int rest;

			for (rest = row; rest < LT2_GRID_HEIGHT; rest++)
			{
				if (!lights->dirty[rest][1])
					continue;
				if (lights->dirty[rest][0] < (int)last->x)
					last->x = lights->dirty[rest][0];
				if (lights->dirty[rest][1] > (int)x_end)
					x_end = lights->dirty[rest][1];
				last_end = (uint32_t)rest + 1;
			}
			last->width = x_end - last->x;
			last->height = last_end - last->y;
			break;
		}
		regions[count].x = (uint32_t)low;
		regions[count].y = (uint32_t)row;
		regions[count].width = (uint32_t)(high - low);
		regions[count].height = (uint32_t)(end - row);
		count++;
		row = end;
	}
	memset(lights->dirty, 0, sizeof(lights->dirty));
	return count;
}

int lt2_lights_at(const struct lt2_lights *lights, const float p[3], int slots[LT2_CELL_CAP])
{
	int c[3], axis, row, texel, count, k;
	const uint32_t *entry;
	const unsigned char *bytes;

	for (axis = 0; axis < 3; axis++)
		c[axis] = lt2_cell_of(p[axis], axis);
	entry = lt2_entry((struct lt2_lights *)lights, c, &row, &texel);
	if (entry[0] != lt2_key(c))
		return 0;
	count = (int)entry[1];
	bytes = (const unsigned char *)entry;
	for (k = 0; k < count && k < LT2_CELL_CAP; k++)
		slots[k] = bytes[8 + k];
	return count;
}
