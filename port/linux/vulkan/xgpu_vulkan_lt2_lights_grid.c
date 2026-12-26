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
- the still lights: the BSP's point, spot and panel lights the game classed
  still (XGPU_LT_LIGHT_STILL), every one whatever is in view, from its load
  (the stream's still set: port/linux/game/lt_lights.c's still survey,
  xgpu_vulkan_lt_still_set), and the fixtures' lights the lightmap holds;
  kept for the map until one is seen to change in the list
  (SCENE_LIGHT_DEMOTED: then it is a changing light, and its box a change
  for the bake). The bake's. (A stream with no still set, a recording made
  before it: the list's still records, kept from the first list that has
  them);
- the changing lights: the dynamic lights' block's rows (the lights the game
  draws this frame, the flashlights among them), each with its list record
  where it has one, but the still ones.
*/

#include "xgpu_vulkan_lt2_lights_grid.h"
#include "lt/scene_records.glsl"
#include "../game/lt_sky_fill.h"
#include "../game/lt_light_colour.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(LT2_GRID_X == 128 && LT2_GRID_Y == 128 && LT2_GRID_Z == 64 && LT2_CELL_TEXELS == 1 &&
	LT2_LIGHT_ROW_STILL == 8, "lt/lt2_lights.glsl's grid and rows");
_Static_assert((LT2_LISTS_FIRST & (LT2_LISTS_FIRST - 1)) == 0 && LT2_LISTS_FIRST % LT2_LIST_PAGE == 0,
	"the lists' buffer's size a power of two, of whole pages");
_Static_assert(LT2_COOKIE_ROWS * LT2_GRID_WIDTH * 16 >= LT2_COOKIE_SIZE * LT2_COOKIE_SIZE, "the cookie's rows");
_Static_assert(LT2_COOKIE_SIZE * LT2_COOKIE_SIZE % 16 == 0 && LT2_FALLOFF_TEXEL / LT2_GRID_WIDTH < LT2_COOKIE_ROWS &&
	LT2_FALLOFF_TEXEL % LT2_GRID_WIDTH + LT2_FALLOFF_VALUES / 4 <= LT2_GRID_WIDTH, "the falloff after the cookie, in a row");

/* the cookie's and the block's places (xgpu.h's, which this file does not
include: the old pass's lt_record and lt_table's disk) */
#define LT2_DISK_SCALE 0.05f
#define LT2_DISK_LEAST 0.1f
#define LT2_DISK_MOST 0.5f
/* (a cell's box grown so that a point on its face, which the GPU may put in
either cell, is in both, plus 0.05 wu slack for grid-binning deadband) */
#define LT2_CELL_MARGIN 0.06f
#define LT2_GRID_POS_DEADBAND 0.05f
#define LT2_GRID_LUM_DEADBAND 0.08f

/* ---------- small helpers */

static void lt2_set(float texel[4], float x, float y, float z, float w)
{
	texel[0] = x;
	texel[1] = y;
	texel[2] = z;
	texel[3] = w;
}

/* *items grown to hold need of size bytes each (doubling, from first; its
contents kept, the new room zeroed): FALSE where it cannot be */
static int lt2_grow(void **items, int *capacity, int need, size_t size, int first)
{
	int now = *capacity, grown = now > 0 ? now : first;
	void *made;

	if (need <= now && *items)
		return 1;
	while (grown < need)
		grown *= 2;
	made = realloc(*items, (size_t)grown * size);
	if (!made)
		return 0;
	memset((unsigned char *)made + (size_t)now * size, 0, (size_t)(grown - now) * size);
	*items = made;
	*capacity = grown;
	return 1;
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

static inline int lt2_wrap(int value, int size)
{
	return (int)((unsigned int)value & (unsigned int)(size - 1));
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
	uint32_t at, mask = (uint32_t)lights->demoted_capacity - 1u;

	if (!lights->demoted)
		return 0;
	for (at = lt2_id_hash(id, (uint32_t)lights->demoted_capacity); lights->demoted[at][1]; at = (at + 1u) & mask)
		if (lights->demoted[at][0] == id[0] && lights->demoted[at][1] == id[1])
			return 1;
	return 0;
}

/* an id into the table (room there) */
static void lt2_demoted_put(uint32_t (*table)[2], int capacity, const uint32_t id[2])
{
	uint32_t at, mask = (uint32_t)capacity - 1u;

	for (at = lt2_id_hash(id, (uint32_t)capacity); table[at][1]; at = (at + 1u) & mask)
		;
	table[at][0] = id[0];
	table[at][1] = id[1];
}

static void lt2_demote(struct lt2_lights *lights, const uint32_t id[2])
{
	if (!id[1] || lt2_demoted(lights, id))
		return;
	/* (no more than three quarters full: the table doubles, its ids put
	again) */
	if ((lights->demoted_count + 1) * 4 > lights->demoted_capacity * 3)
	{
		int capacity = lights->demoted_capacity ? lights->demoted_capacity * 2 : 1024, index;
		uint32_t (*table)[2] = calloc((size_t)capacity, sizeof(*table));

		if (!table)
			return;
		for (index = 0; index < lights->demoted_capacity; index++)
			if (lights->demoted[index][1])
				lt2_demoted_put(table, capacity, lights->demoted[index]);
		free(lights->demoted);
		lights->demoted = table;
		lights->demoted_capacity = capacity;
	}
	lt2_demoted_put(lights->demoted, lights->demoted_capacity, id);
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
	int axis, shape = (int)t[2][3];

	if (shape == LT2_SHAPE_SUN || !(range > 0.0f) || range > LT2_RANGE_MOST)
		range = shape == LT2_SHAPE_SUN ? 1.0e6f : LT2_RANGE_MOST;
	if (shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE || shape == LT2_SHAPE_LINE)
	{
		if (t[3][0] > 0.0f)
			range += t[3][0];
		if (t[3][2] > 0.0f)
			range += t[3][2];
	}
	for (axis = 0; axis < 3; axis++)
	{
		float middle = shape == LT2_SHAPE_SUN ? 0.0f : t[0][axis];

		low[axis] = middle - range;
		high[axis] = middle + range;
	}
	lt2_changed(lights, low, high);
}

/* ---------- the gels

A light's gel cube is the hit set's gel cube of its own scene texture slot
(set 1 binding 4, one entry a slot, xgpu_vulkan_rt.c): every gel a frame
names has its entry, whatever their count. Its code (row 3's y) the slot
plus one; -1 where its cube is not made yet (the light waits for it) */
static int lt2_gel(struct lt2_lights *lights, const struct lt2_lights_input *input, uint32_t texture)
{
	(void)lights;
	if (!texture || texture >= XGPU_WORLD_RT_TEXTURES || !input->gel_found ||
		!input->gel_found(input->context, texture))
		return -1;
	return (int)texture + 1;
}

/* ---------- a light's record */

static int lt2_sky_stand_in(const struct xgpu_stream_lt_light *light)
{
	return (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
		((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= LT_SKY_FILL_NARROWEST);
}

/* (matches lt/lt2_lights.glsl's LT2_LIGHT_FLAG_SUN_FLARE; sits above
xgpu_vulkan_lt2_lights_grid.h's LT2_LIGHT_STILL_COPY = 4096) */
#define LT2_LIGHT_FLAG_SUN_FLARE 8192u

/* Optional Karis MRP GGX specular comparison toggle (HALO_PT_AREA_MRP=1, default 0 =
unbiased finite-area sampling); refreshed once per frame in lt2_lights_frame. */
static int lt2_area_mrp_flag = 0;

static int lt2_area_mrp_enabled(void)
{
	const char *env = getenv("HALO_PT_AREA_MRP");

	return env && *env && strcmp(env, "0") != 0 && strcmp(env, "false") != 0 && strcmp(env, "off") != 0;
}

static int lt2_is_local_light_kind(uint32_t kind)
{
	return kind == XGPU_LT_LIGHT_POINT || kind == XGPU_LT_LIGHT_SPOT || kind == XGPU_LT_LIGHT_PANEL ||
		kind == XGPU_LT_LIGHT_RECTANGLE || kind == XGPU_LT_LIGHT_CAPSULE;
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
	/* (a light the lightmap holds: a fixture's light the tool baked, lit
	live (dynamic_lights.c's baked lights, their ids' source FIXTURE), or a
	glow standing where the lightmap lights (BAKED). Where lt2's still light
	is anchored to the lightmap it is in it already: lt/lt2_direct.comp
	leaves it out there, and lights the rest, objects among them, with it) */
	if ((light->id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_FIXTURE || (light->flags & XGPU_LT_LIGHT_BAKED))
		flags |= LT2_LIGHT_LIGHTMAP;
	if (light->flags & XGPU_LT_LIGHT_GLOWING_EMITTER)
		flags |= LT2_LIGHT_GLOWING;
	if (light->flags & XGPU_LT_LIGHT_HEADLIGHT)
		flags |= LT2_LIGHT_HEADLIGHT;
	if (light->flags & XGPU_LT_LIGHT_SUN_FLARE)
		flags |= LT2_LIGHT_FLAG_SUN_FLARE;
	if (light->flags & XGPU_LT_LIGHT_NO_VOLUME)
		flags |= LT2_LIGHT_NO_VOLUME;
	return flags;
}

/* the scale that takes a record's power back to the colour the game draws it
with (texel 7's z): a point's or spot's power is that colour's, c^2.2, by its
power_scale (lt_lights_build.c's lt_power_scale: r^2 J / w, a spot's by its
cone's ratio), so 1 over it. None (0) where the power is not the drawn
colour's: a panel's (its radiance), a fixture's (its tag's radiosity
intensity), a sun's */
static float lt2_classic_scale(const struct xgpu_stream_lt_light *light)
{
	if ((light->kind != XGPU_LT_LIGHT_POINT && light->kind != XGPU_LT_LIGHT_SPOT) ||
		(light->id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_FIXTURE || !(light->power_scale > 0.0f) ||
		!(light->power_scale < 1.0e30f))
		return 0.0f;
	return 1.0f / light->power_scale;
}

/* a point, spot, panel, rectangle or capsule record's texels (gel: its gel cube's entry plus 1,
0 none; cookie_width: the flashlight's cookie's half width, the dynamic
lights' cells', 0 none); as lt_table's row */
static void lt2_from_record(const struct xgpu_stream_lt_light *light, int gel, float cookie_width, int path_traced, uint32_t extra,
	float t[8][4])
{
	int shape = light->kind == XGPU_LT_LIGHT_SPOT ? LT2_SHAPE_SPOT :
		light->kind == XGPU_LT_LIGHT_PANEL ? LT2_SHAPE_PANEL :
		light->kind == XGPU_LT_LIGHT_RECTANGLE ? LT2_SHAPE_RECTANGLE :
		light->kind == XGPU_LT_LIGHT_CAPSULE ? LT2_SHAPE_CAPSULE :
		LT2_SHAPE_POINT;
	int has_cone = shape == LT2_SHAPE_SPOT || shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE;
	float gel_code = 0.0f, gel_width = 0.0f;
	uint32_t flags = lt2_flags(light) | extra;

	if (light->gel_slot >= XGPU_LT_GEL_TEXTURE && gel > 0)
	{
		gel_code = (float)gel;
		gel_width = light->gel_width;
	}
	else if (((light->gel_slot >= 0 && light->gel_slot < XGPU_LT_GEL_TEXTURE) ||
		(light->flags & XGPU_LT_LIGHT_FLASHLIGHT)) && (light->gel_width > 0.0f || cookie_width > 0.0f))
	{
		/* (the flashlight table's slot, or a flashlight whose gel cube is not
		there: the one cookie, di.glsl's t5.y >= 0,
		as wide as the cells' cookie is made (d3d8_device.c's
		halo_dynamic_lights_gel): the list's records carry no width, so the
		cookie went unread and the flashlight lit without its gel's rings) */
		gel_code = -1.0f;
		gel_width = light->gel_width > 0.0f ? light->gel_width : cookie_width;
	}
	else if (shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE)
	{
		/* When gel_slot < 0 (no gel), gel_width carries strip_half_len (0.5 * full_length)
		into t[3][2] (l.extent.z); gel_code stays 0 so has_gel is always false. */
		gel_width = light->gel_width > 0.0f ? light->gel_width : 0.0f;
		if (lt2_area_mrp_flag)
			flags |= LT2_LIGHT_AREA_MRP;
	}
	memset(t, 0, sizeof(float) * 8 * 4);
	lt2_set(t[0], light->emitter[0], light->emitter[1], light->emitter[2], light->range > 0.0f ? light->range : 0.0f);
	lt2_set(t[1], light->power[0], light->power[1], light->power[2], has_cone ? light->cone_outer : -1.0f);
	if (path_traced && (light->flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT))
	{
		float r = light->fixture_power_r, g = light->fixture_power_g, b = light->fixture_power_b;

		lt2_set(t[1], r * light->power_scale, g * light->power_scale, b * light->power_scale, t[1][3]);
		t[0][3] = lt_fixture_reach(fmaxf(r, fmaxf(g, b)));
	}
	lt2_set(t[2], light->forward[0], light->forward[1], light->forward[2], (float)shape);
	lt2_set(t[3], light->emitter_radius, gel_code, gel_width, has_cone ? light->cone_inner : -1.0f);
	lt2_set(t[4], light->up[0], light->up[1], light->up[2], lt2_bits_float(flags));
	lt2_set(t[5], light->left[0], light->left[1], light->left[2],
		(light->flags & (XGPU_LT_LIGHT_PROJECTILE | XGPU_LT_LIGHT_NOT_OWN_OBJECT)) &&
		(light->owner || light->object != 0xffffffffu) ?
		(float)(light->owner ? light->owner : (light->object & 0xFFFFu) + 1u) : 0.0f);
	lt2_set(t[6], light->position[0], light->position[1], light->position[2], (float)light->owner);
	lt2_set(t[7], light->object != 0xffffffffu ? (float)((light->object & 0xFFFFu) + 1u) : 0.0f,
		(float)((light->id[0] ^ light->id[1] * 0x9e3779b9u) & 0xFFFFFu), lt2_classic_scale(light),
		lt2_classic_scale(light) > 0.0f && light->spot_specular_radius > 0.0f ? light->spot_specular_radius : 0.0f);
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
	/* (its colour the game's as drawn: a point's or spot's power is it, -1) */
	lt2_set(t[7], 0.0f, (float)(0x80000u | (unsigned)row), shape == LT2_SHAPE_PANEL ? 0.0f : -1.0f, 0.0f);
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
disk/rectangle/capsule (the old pass's window is the distance from the emitter point it samples) */
static float lt2_reach(const float t[8][4])
{
	float range = t[0][3];
	int shape = (int)t[2][3];
	float pad = t[3][0] > 0.0f ? t[3][0] : 0.0f;

	if (shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE)
		pad += t[3][2] > 0.0f ? t[3][2] : 0.0f;
	return (range > 0.0f && range <= LT2_RANGE_MOST ? range : LT2_RANGE_MOST) + pad;
}

/* the emitter's point nearest p: a line's on its segment (its middle +-
t[3][2] along t[2]), a rectangle's clamped onto [-half_len, +half_len] x
[-half_width, +half_width] along (t[5], t[4]), a capsule's clamped onto
[-half_len, +half_len] along t[5], any other light's its middle
(lt/lt2_lights.glsl's lt2_light_nearest) */
static void lt2_nearest(const float t[8][4], const float p[3], float out[3])
{
	int shape = (int)t[2][3], axis;
	float h = t[3][2] > 0.0f ? t[3][2] : 0.0f;

	if (shape == LT2_SHAPE_LINE)
	{
		float along = 0.0f;

		for (axis = 0; axis < 3; axis++)
			along += (p[axis] - t[0][axis]) * t[2][axis];
		along = along < -h ? -h : along > h ? h : along;
		for (axis = 0; axis < 3; axis++)
			out[axis] = t[0][axis] + along * t[2][axis];
		return;
	}
	if (shape == LT2_SHAPE_RECTANGLE)
	{
		float hw = t[3][0] > 0.0f ? t[3][0] : 0.0f;
		float sx = 0.0f, sy = 0.0f;

		for (axis = 0; axis < 3; axis++)
		{
			float d = p[axis] - t[0][axis];

			sx += d * t[5][axis];
			sy += d * t[4][axis];
		}
		sx = sx < -h ? -h : sx > h ? h : sx;
		sy = sy < -hw ? -hw : sy > hw ? hw : sy;
		for (axis = 0; axis < 3; axis++)
			out[axis] = t[0][axis] + sx * t[5][axis] + sy * t[4][axis];
		return;
	}
	if (shape == LT2_SHAPE_CAPSULE)
	{
		float sx = 0.0f;

		for (axis = 0; axis < 3; axis++)
			sx += (p[axis] - t[0][axis]) * t[5][axis];
		sx = sx < -h ? -h : sx > h ? h : sx;
		for (axis = 0; axis < 3; axis++)
			out[axis] = t[0][axis] + sx * t[5][axis];
		return;
	}
	memcpy(out, t[0], 3 * sizeof(float));
}

/* whether a light can reach the cell c, and its strength at the cell's box */
static int lt2_reaches(const float t[8][4], const int c[3], float *strength)
{
	static const float cell_radius = 0.8660254037844386f * (LT2_CELL + 2.0f * LT2_CELL_MARGIN);
	float low[3], high[3], d2, r = lt2_reach(t), profile, window, x2;
	int shape = (int)t[2][3];
	int extended = shape == LT2_SHAPE_LINE || shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE;
	float floor2 = t[3][0] * t[3][0];
	uint32_t flags;

	low[0] = (float)c[0] * LT2_CELL - LT2_CELL_MARGIN;
	high[0] = (float)(c[0] + 1) * LT2_CELL + LT2_CELL_MARGIN;
	low[1] = (float)c[1] * LT2_CELL - LT2_CELL_MARGIN;
	high[1] = (float)(c[1] + 1) * LT2_CELL + LT2_CELL_MARGIN;
	low[2] = (float)c[2] * LT2_CELL - LT2_CELL_MARGIN;
	high[2] = (float)(c[2] + 1) * LT2_CELL + LT2_CELL_MARGIN;
	/* Fast-path non-extended lights: closest point on the AABB to t[0] is a direct
	clamp with no iterative projection. Use the 4-iter loop for LT2_SHAPE_LINE,
	LT2_SHAPE_RECTANGLE, and LT2_SHAPE_CAPSULE (matching lt2_light_nearest). */
	if (!extended)
	{
		float px = t[0][0], py = t[0][1], pz = t[0][2];
		float dx = px < low[0] ? low[0] - px : px > high[0] ? px - high[0] : 0.0f;
		float dy = py < low[1] ? low[1] - py : py > high[1] ? py - high[1] : 0.0f;
		float dz = pz < low[2] ? low[2] - pz : pz > high[2] ? pz - high[2] : 0.0f;

		d2 = dx * dx + dy * dy + dz * dz;
	}
	else
	{
		float q[3], b[3];
		int turn, axis;

		b[0] = 0.5f * (low[0] + high[0]);
		b[1] = 0.5f * (low[1] + high[1]);
		b[2] = 0.5f * (low[2] + high[2]);
		for (turn = 0; turn < 4; turn++)
		{
			lt2_nearest(t, b, q);
			for (axis = 0; axis < 3; axis++)
				b[axis] = q[axis] < low[axis] ? low[axis] : q[axis] > high[axis] ? high[axis] : q[axis];
		}
		d2 = (q[0] - b[0]) * (q[0] - b[0]) + (q[1] - b[1]) * (q[1] - b[1]) + (q[2] - b[2]) * (q[2] - b[2]);
	}
	if (d2 >= r * r)
		return 0;
	/* (a spot's cone, a panel's/rectangle's/directional capsule's front, from its emitter's middle,
	the cell's sphere grown by the emitter's bounding radius; a gel's pyramid from its origin. A
	flashlight's cone from its gel's origin too: the view's flashlight lights
	the weapon in hand from behind the eye, lt2_lights.glsl's
	lt2_light_centre, and the weapon is partly behind its lamp) */
	/* (a spot with a gel: the gel's pyramid alone, below, as the game draws it
	on the structure, its gel the shape and no cone, lt/lt2_direct_classic.glsl) */
	if (shape == LT2_SHAPE_SPOT || shape == LT2_SHAPE_PANEL || shape == LT2_SHAPE_RECTANGLE ||
		shape == LT2_SHAPE_CAPSULE || (t[3][2] > 0.0f && t[3][1] != 0.0f))
	{
		float middle[3];

		middle[0] = 0.5f * (low[0] + high[0]);
		middle[1] = 0.5f * (low[1] + high[1]);
		middle[2] = 0.5f * (low[2] + high[2]);
		if ((shape == LT2_SHAPE_SPOT && !(t[3][2] > 0.0f && t[3][1] != 0.0f)) || shape == LT2_SHAPE_PANEL)
		{
			float cosine = shape == LT2_SHAPE_SPOT && t[1][3] > 0.0f ? t[1][3] : 0.0f;

			memcpy(&flags, &t[4][3], sizeof(flags));
			if (!lt2_sphere_cone(middle, cell_radius + t[3][0], t[0], t[2], cosine) &&
				!((flags & LT2_LIGHT_FLASHLIGHT) && lt2_sphere_cone(middle, cell_radius, t[6], t[2], cosine)))
				return 0;
		}
		else if (shape == LT2_SHAPE_RECTANGLE)
		{
			float hl = t[3][2] > 0.0f ? t[3][2] : 0.0f;
			float hw = t[3][0] > 0.0f ? t[3][0] : 0.0f;
			float bound_r = sqrtf(hl * hl + hw * hw);
			float cosine = t[1][3] > 0.0f ? t[1][3] : 0.0f;

			if (!lt2_sphere_cone(middle, cell_radius + bound_r, t[0], t[2], cosine))
				return 0;
		}
		else if (shape == LT2_SHAPE_CAPSULE)
		{
			float axis2 = t[2][0] * t[2][0] + t[2][1] * t[2][1] + t[2][2] * t[2][2];

			if (axis2 > 0.25f && t[1][3] > -0.99f)
			{
				float hl = t[3][2] > 0.0f ? t[3][2] : 0.0f;
				float rad = t[3][0] > 0.0f ? t[3][0] : 0.0f;
				float cosine = t[1][3] > 0.0f ? t[1][3] : 0.0f;

				if (!lt2_sphere_cone(middle, cell_radius + hl + rad, t[0], t[2], cosine))
					return 0;
			}
		}
		if (t[3][2] > 0.0f && t[3][1] != 0.0f &&
			!lt2_sphere_cone(middle, cell_radius, t[6], t[2], 1.0f / sqrtf(1.0f + 2.0f * t[3][2] * t[3][2])))
			return 0;
	}
	if (floor2 < 0.01f)
		floor2 = 0.01f;
	profile = 1.0f / (d2 > floor2 ? d2 : floor2);
	x2 = t[0][3] > 0.0f ? d2 / (t[0][3] * t[0][3]) : 0.0f;
	window = 1.0f - x2 * x2;
	window = window > 0.0f ? window * window : 0.0f;
	memcpy(&flags, &t[4][3], sizeof(flags));
	*strength = lt2_grid_luminance(t[1], flags) * profile * window;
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
	int axis, shape = (int)t[2][3];

	if (shape == LT2_SHAPE_SUN)
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		float along = 0.0f;

		if (shape == LT2_SHAPE_LINE)
			along = fabsf(t[2][axis]) * (t[3][2] > 0.0f ? t[3][2] : 0.0f);
		else if (shape == LT2_SHAPE_RECTANGLE)
			along = fabsf(t[5][axis]) * (t[3][2] > 0.0f ? t[3][2] : 0.0f) +
				fabsf(t[4][axis]) * (t[3][0] > 0.0f ? t[3][0] : 0.0f);
		else if (shape == LT2_SHAPE_CAPSULE)
			along = fabsf(t[5][axis]) * (t[3][2] > 0.0f ? t[3][2] : 0.0f);

		if (!(t[0][axis] == t[0][axis]) || !(along == along))
			return 0;
		box[0][axis] = lt2_cell_of(t[0][axis] - along - r, axis);
		box[1][axis] = lt2_cell_of(t[0][axis] + along + r, axis);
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

/* ---------- the cells' lists (the lists' buffer: rooms of a power of two
times LT2_LIST_LEAST words, by their class) */

static int lt2_list_class(uint32_t count)
{
	int class = 0;

	while ((LT2_LIST_LEAST << class) < count)
		class++;
	return class;
}

static void lt2_list_dirty(struct lt2_lights *lights, uint32_t first, uint32_t count)
{
	uint32_t page;

	for (page = first / LT2_LIST_PAGE; count && page <= (first + count - 1u) / LT2_LIST_PAGE; page++)
		lights->list_dirty[page] = 1;
}

/* a room of class's words let go of (reused by the next list of its class) */
static void lt2_list_free(struct lt2_lights *lights, uint32_t first, uint32_t room)
{
	int class = lt2_list_class(room);

	if (!room || class >= 32)
		return;
	lights->lists_used -= room;
	if (!lt2_grow((void **)&lights->free[class], &lights->free_capacity[class], lights->free_count[class] + 1,
		sizeof(uint32_t), 64))
		return;
	lights->free[class][lights->free_count[class]++] = first;
}

/* a room for count words: its first word (and its room's size), the buffer
grown where it is full; 0xffffffff none (no memory) */
static uint32_t lt2_list_take(struct lt2_lights *lights, uint32_t count, uint32_t *room)
{
	int class = lt2_list_class(count);
	uint32_t size = LT2_LIST_LEAST << class, first;

	*room = size;
	if (lights->free_count[class] > 0)
	{
		lights->lists_used += size;
		return lights->free[class][--lights->free_count[class]];
	}
	if (lights->lists_top + size > lights->lists_capacity)
	{
		uint32_t grown = lights->lists_capacity ? lights->lists_capacity : LT2_LISTS_FIRST;
		uint32_t *words;
		unsigned char *dirty;

		while (lights->lists_top + size > grown)
			grown *= 2u;
		words = realloc(lights->lists, (size_t)grown * sizeof(uint32_t));
		if (!words)
			return 0xffffffffu;
		lights->lists = words;
		dirty = realloc(lights->list_dirty, grown / LT2_LIST_PAGE);
		if (!dirty)
			return 0xffffffffu;
		lights->list_dirty = dirty;
		memset(words + lights->lists_capacity, 0, (size_t)(grown - lights->lists_capacity) * sizeof(uint32_t));
		memset(dirty + lights->lists_capacity / LT2_LIST_PAGE, 0, (grown - lights->lists_capacity) / LT2_LIST_PAGE);
		lights->lists_capacity = grown;
		lights->lists_grown = 1;
	}
	first = lights->lists_top;
	lights->lists_top += size;
	lights->lists_used += size;
	return first;
}

struct lt2_fast_light
{
	float px, py, pz, r2, floor2, inv_range2, lum;
	int box_x0, box_x1, box_y0, box_y1, box_z0, box_z1, slot;
	uint8_t complex, prop_kind;
};

struct lt2_cell_entry
{
	float strength;
	int slot;
	uint8_t prop_kind;
};

/* a cell's candidates sorted strongest first, lower slot first between equals
(the same order from frame to frame, contiguous pairs without gather misses) */
static void lt2_sort_cell_entries(struct lt2_cell_entry *entries, int count)
{
	static const int gaps[] = { 701, 301, 132, 57, 23, 10, 4, 1 };
	int g;

	if (count <= 16)
	{
		int i;

		for (i = 1; i < count; i++)
		{
			struct lt2_cell_entry cur = entries[i];
			int j = i;

			while (j > 0)
			{
				struct lt2_cell_entry prev = entries[j - 1];

				if (prev.strength > cur.strength || (prev.strength == cur.strength && prev.slot < cur.slot))
					break;
				entries[j] = prev;
				j--;
			}
			entries[j] = cur;
		}
		return;
	}
	for (g = 0; g < (int)(sizeof(gaps) / sizeof(gaps[0])); g++)
	{
		int gap = gaps[g], i;

		if (gap >= count)
			continue;
		for (i = gap; i < count; i++)
		{
			struct lt2_cell_entry cur = entries[i];
			int j = i;

			while (j >= gap)
			{
				struct lt2_cell_entry prev = entries[j - gap];

				if (prev.strength > cur.strength || (prev.strength == cur.strength && prev.slot < cur.slot))
					break;
				entries[j] = prev;
				j -= gap;
			}
			entries[j] = cur;
		}
	}
}

/* The PT sampler lights one flashlight explicitly, then samples the other
eligible slots. Store integer cumulative masses so the shader can recover
the probability of exactly the draw it made, including quantization. */
static void lt2_cell_proposals(struct lt2_lights *lights, uint32_t first, int count)
{
	struct lt2_cell_entry *entries = lights->cell_entries;
	uint32_t *cdf = lights->lists + first + count;
	uint32_t flashlight = UINT32_MAX, end = 0;
	const uint32_t scale = 1u << 31;
	double total = 0.0, prefix = 0.0, inv_total, inv_elig;
	int k, priority = 0, eligible = 0, seen = 0, changed, flash_idx = -1;

	for (k = 0; k < count; k++)
	{
		uint8_t pk = entries[k].prop_kind;

		if (pk == 1u)
			entries[k].strength = -1.0f;
		else if (pk >= 2u)
		{
			int rank = (int)pk - 1;
			if (rank > priority)
			{
				priority = rank;
				flashlight = (uint32_t)entries[k].slot;
				flash_idx = k;
			}
		}
	}
	if (flash_idx >= 0)
		entries[flash_idx].strength = -1.0f;
	for (k = 0; k < count; k++)
	{
		float strength = entries[k].strength;
		if (strength >= 0.0f)
		{
			total += strength;
			eligible++;
		}
	}
	changed = cdf[count] != flashlight;
	cdf[count] = flashlight;
	if (eligible > 0 && total > 0.0 && isfinite(total))
	{
		inv_total = 0.875 / total;
		inv_elig = 0.125 / (double)eligible;
	}
	else
	{
		inv_total = 0.0;
		inv_elig = eligible > 0 ? 1.0 / (double)eligible : 0.0;
	}
	for (k = 0; k < count; k++)
	{
		float strength = entries[k].strength;
		if (strength >= 0.0f)
		{
			double fraction;
			seen++;
			prefix += strength;
			/* The box's estimate cannot know the surface normal or its
			glossy lobe. Give 1/8 of the mass to a uniform proposal, and
			reserve one integer per eligible light before rounding. */
			fraction = prefix * inv_total + (double)seen * inv_elig;
			end = seen == eligible ? scale : (uint32_t)seen + (uint32_t)((scale - (uint32_t)eligible) * fraction);
		}
		changed |= cdf[k] != end;
		cdf[k] = end;
	}
	if (changed)
		lt2_list_dirty(lights, first + (uint32_t)count, (uint32_t)count + 1u);
}

/* the cell c's list made again from the lights whose boxes meet its (z, y) row
(candidates: count pre-filtered fast lights): every light that reaches it,
strongest first */
static void lt2_cell_make(struct lt2_lights *lights, const int c[3], const struct lt2_fast_light *candidates,
	int candidate_count, float low0, float high0, float low1, float high1, float low2, float high2)
{
	struct lt2_cell_entry *entries = lights->cell_entries;
	int count = 0, k, row, texel, index, cx = c[0];
	uint32_t entry[4], key = lt2_key(c), *at = lt2_entry(lights, c, &row, &texel), first, room, words;

	for (index = 0; index < candidate_count; index++)
	{
		const struct lt2_fast_light *f = &candidates[index];
		float strength;

		if (cx < f->box_x0 || cx > f->box_x1)
			continue;
		if (!f->complex)
		{
			float dx = f->px < low0 ? low0 - f->px : f->px > high0 ? f->px - high0 : 0.0f;
			float dy = f->py < low1 ? low1 - f->py : f->py > high1 ? f->py - high1 : 0.0f;
			float dz = f->pz < low2 ? low2 - f->pz : f->pz > high2 ? f->pz - high2 : 0.0f;
			float d2 = dx * dx + dy * dy + dz * dz;
			float profile, x2, window;

			if (d2 >= f->r2)
				continue;
			profile = 1.0f / (d2 > f->floor2 ? d2 : f->floor2);
			x2 = d2 * f->inv_range2;
			window = 1.0f - x2 * x2;
			window = window > 0.0f ? window * window : 0.0f;
			strength = f->lum * profile * window;
			if (!(strength > 0.0f))
				strength = 0.0f;
		}
		else if (!lt2_reaches((const float (*)[4])lights->rows[lights->changing_row + f->slot], c, &strength))
			continue;
		entries[count].strength = strength;
		entries[count].slot = f->slot;
		entries[count].prop_kind = f->prop_kind;
		count++;
	}
	lights->cells_made++;
	if (count > 1)
		lt2_sort_cell_entries(entries, count);
	if (count > lights->longest)
		lights->longest = count;
	memset(entry, 0, sizeof(entry));
	if (!count)
	{
		/* (none, and the entry another cell's (the window's last) or none:
		it reads as none for this cell as it is; this cell's: its room let
		go of) */
		if (at[0] != key)
			return;
		lt2_list_free(lights, at[2], at[3]);
		memcpy(at, entry, sizeof(entry));
		lt2_dirty(lights, row, texel, texel + LT2_CELL_TEXELS);
		return;
	}
	/* (its room: its own where the list fits it and fills a quarter of it,
	else a room of its size; another cell's (the window's last) let go of) */
	first = at[2];
	room = at[3];
	words = lights->path_traced ? 2u * (uint32_t)count + 1u : (uint32_t)count;
	if (at[0] && room && (at[0] != key || words > room || (room > LT2_LIST_LEAST && words <= room / 4u)))
	{
		lt2_list_free(lights, first, room);
		room = 0;
	}
	if (!at[0] || !room)
	{
		first = lt2_list_take(lights, words, &room);
		if (first == 0xffffffffu)
		{
			/* (no memory: none listed, the entry none) */
			memcpy(at, entry, sizeof(entry));
			lt2_dirty(lights, row, texel, texel + LT2_CELL_TEXELS);
			return;
		}
	}
	entry[0] = key;
	entry[1] = (uint32_t)count;
	entry[2] = first;
	entry[3] = room;
	for (k = 0; k < count; k++)
		if (lights->lists[first + (uint32_t)k] != (uint32_t)entries[k].slot)
			break;
	if (k < count)
	{
		for (; k < count; k++)
			lights->lists[first + (uint32_t)k] = (uint32_t)entries[k].slot;
		lt2_list_dirty(lights, first, (uint32_t)count);
	}
	if (lights->path_traced)
		lt2_cell_proposals(lights, first, count);
	if (!memcmp(at, entry, sizeof(entry)))
		return;
	memcpy(at, entry, sizeof(entry));
	lt2_dirty(lights, row, texel, texel + LT2_CELL_TEXELS);
}

struct lt2_dirty_region
{
	int box[2][3];
	int has_filter;
	float filter[8][4];
};

/* fast sphere/cone reachability test for culling dirty-region cells that a
changed light never touched (skips ~48% of cells for point lights and ~85-90%
of cells for spotlights/flashlights) */
static int lt2_filter_reaches(const float t[8][4], const int c[3], float low0, float high0, float low1, float high1,
	float low2, float high2, float r2, int simple_point)
{
	if (simple_point)
	{
		float dx = t[0][0] < low0 ? low0 - t[0][0] : t[0][0] > high0 ? t[0][0] - high0 : 0.0f;
		float dy = t[0][1] < low1 ? low1 - t[0][1] : t[0][1] > high1 ? t[0][1] - high1 : 0.0f;
		float dz = t[0][2] < low2 ? low2 - t[0][2] : t[0][2] > high2 ? t[0][2] - high2 : 0.0f;

		return dx * dx + dy * dy + dz * dz < r2;
	}
	{
		float dummy;

		return lt2_reaches(t, c, &dummy);
	}
}

/* the cells of a box of cells in the window made again (each once a frame);
when filter is non-NULL, only cells actually reached by that light are rebuilt */
static void lt2_cells_make(struct lt2_lights *lights, const int box[2][3], const float (*filter)[4])
{
	struct lt2_fast_light *fast = lights->fast_lights, *fz = lights->fast_z, *fy = lights->fast_y;
	int c[3], low[3], high[3], axis, slot, candidates = 0, simple_point = 0;
	float filter_r2 = 0.0f;
	const int size[3] = { LT2_GRID_X, LT2_GRID_Y, LT2_GRID_Z };

	for (axis = 0; axis < 3; axis++)
	{
		low[axis] = box[0][axis] > lights->origin[axis] ? box[0][axis] : lights->origin[axis];
		high[axis] = box[1][axis] < lights->origin[axis] + size[axis] - 1 ? box[1][axis] :
			lights->origin[axis] + size[axis] - 1;
		if (low[axis] > high[axis])
			return;
	}
	if (filter)
	{
		float r = lt2_reach(filter);

		filter_r2 = r * r;
		simple_point = (int)filter[2][3] == LT2_SHAPE_POINT && !(filter[3][2] > 0.0f && filter[3][1] != 0.0f);
	}
	/* (the lights whose boxes meet this one: prepacked once into L1-friendly
	records so the inner cell loop avoids random row/slot fetches) */
	for (slot = 0; slot < lights->top; slot++)
	{
		const struct lt2_lights_slot *s = &lights->slots[slot];

		if (s->used && s->boxed && s->box[0][0] <= high[0] && s->box[1][0] >= low[0] && s->box[0][1] <= high[1] &&
			s->box[1][1] >= low[1] && s->box[0][2] <= high[2] && s->box[1][2] >= low[2])
		{
			const float (*t)[4] = (const float (*)[4])lights->rows[lights->changing_row + slot];
			struct lt2_fast_light *f = &fast[candidates++];
			float r = lt2_reach(t), floor2 = t[3][0] * t[3][0];
			int shape = (int)t[2][3];
			uint32_t flags;

			memcpy(&flags, &t[4][3], sizeof(flags));
			f->px = t[0][0];
			f->py = t[0][1];
			f->pz = t[0][2];
			f->r2 = r * r;
			f->floor2 = floor2 < 0.01f ? 0.01f : floor2;
			f->inv_range2 = t[0][3] > 0.0f ? 1.0f / (t[0][3] * t[0][3]) : 0.0f;
			f->lum = lt2_grid_luminance(t[1], flags);
			f->box_x0 = s->box[0][0];
			f->box_x1 = s->box[1][0];
			f->box_y0 = s->box[0][1];
			f->box_y1 = s->box[1][1];
			f->box_z0 = s->box[0][2];
			f->box_z1 = s->box[1][2];
			f->slot = slot;
			f->complex = (uint8_t)(shape != LT2_SHAPE_POINT || (t[3][2] > 0.0f && t[3][1] != 0.0f));
			if ((flags & LT2_LIGHT_STILL_COPY) || shape == LT2_SHAPE_SUN)
				f->prop_kind = 1u;
			else if (flags & LT2_LIGHT_FLASHLIGHT)
				f->prop_kind = (flags & LT2_LIGHT_FIRST_PERSON) ? 3u : 2u;
			else
				f->prop_kind = 0u;
		}
	}
	for (c[2] = low[2]; c[2] <= high[2]; c[2]++)
	{
		int z_count = 0, i, wz = lt2_wrap(c[2], LT2_GRID_Z) * LT2_GRID_Y;
		float low2 = (float)c[2] * LT2_CELL - LT2_CELL_MARGIN;
		float high2 = (float)(c[2] + 1) * LT2_CELL + LT2_CELL_MARGIN;

		if (simple_point)
		{
			float dz = filter[0][2] < low2 ? low2 - filter[0][2] : filter[0][2] > high2 ? filter[0][2] - high2 : 0.0f;

			if (dz * dz >= filter_r2)
				continue;
		}
		for (i = 0; i < candidates; i++)
			if (c[2] >= fast[i].box_z0 && c[2] <= fast[i].box_z1)
				fz[z_count++] = fast[i];
		for (c[1] = low[1]; c[1] <= high[1]; c[1]++)
		{
			int y_count = 0, wzy = (wz + lt2_wrap(c[1], LT2_GRID_Y)) * LT2_GRID_X;
			float low1 = (float)c[1] * LT2_CELL - LT2_CELL_MARGIN;
			float high1 = (float)(c[1] + 1) * LT2_CELL + LT2_CELL_MARGIN;

			if (simple_point)
			{
				float dy = filter[0][1] < low1 ? low1 - filter[0][1] : filter[0][1] > high1 ? filter[0][1] - high1 : 0.0f;
				float dz = filter[0][2] < low2 ? low2 - filter[0][2] : filter[0][2] > high2 ? filter[0][2] - high2 : 0.0f;

				if (dy * dy + dz * dz >= filter_r2)
					continue;
			}
			for (i = 0; i < z_count; i++)
				if (c[1] >= fz[i].box_y0 && c[1] <= fz[i].box_y1)
					fy[y_count++] = fz[i];
			for (c[0] = low[0]; c[0] <= high[0]; c[0]++)
			{
				uint32_t index = (uint32_t)(wzy + lt2_wrap(c[0], LT2_GRID_X));
				uint64_t mask = 1ull << (index & 63u);
				float low0, high0;

				if (lights->cell_done[index >> 6] & mask)
					continue;
				low0 = (float)c[0] * LT2_CELL - LT2_CELL_MARGIN;
				high0 = (float)(c[0] + 1) * LT2_CELL + LT2_CELL_MARGIN;
				if (filter && !lt2_filter_reaches(filter, c, low0, high0, low1, high1, low2, high2, filter_r2,
					simple_point))
					continue;
				lights->cell_done[index >> 6] |= mask;
				lt2_cell_make(lights, c, fy, y_count, low0, high0, low1, high1, low2, high2);
			}
		}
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
			lt2_list_free(lights, entry[2], entry[3]);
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
	if (lights->demoted)
		memset(lights->demoted, 0, sizeof(lights->demoted[0]) * (size_t)lights->demoted_capacity);
	lights->demoted_count = 0;
}

/* room for count still lights: their ids' and rows' (the changing lights'
rows moved up after the still lights' new room, their slots kept): FALSE
where it cannot be */
static int lt2_still_room(struct lt2_lights *lights, int count)
{
	int capacity = lights->still_capacity ? lights->still_capacity : LT2_LIGHTS_STILL_FIRST, ids = lights->still_capacity;
	int rows = lights->rows_capacity, changing;

	if (count <= lights->still_capacity && lights->still_ids)
		return 1;
	while (capacity < count)
		capacity *= 2;
	if (!lt2_grow((void **)&lights->still_ids, &ids, capacity, sizeof(lights->still_ids[0]), capacity))
		return 0;
	changing = LT2_LIGHT_ROW_STILL + capacity;
	if (!lt2_grow((void **)&lights->rows, &rows, changing + lights->slot_capacity, sizeof(lights->rows[0]),
		changing + LT2_LIGHTS_FIRST))
		return 0;
	lights->rows_capacity = rows;
	if (lights->changing_row && lights->slot_capacity)
	{
		memmove(lights->rows[changing], lights->rows[lights->changing_row],
			sizeof(lights->rows[0]) * (size_t)lights->slot_capacity);
		memset(lights->rows[LT2_LIGHT_ROW_STILL + lights->still_capacity], 0,
			sizeof(lights->rows[0]) * (size_t)(changing - LT2_LIGHT_ROW_STILL - lights->still_capacity));
	}
	lights->still_capacity = capacity;
	lights->changing_row = changing;
	return 1;
}

/* whether a light is a fixture's the lightmap holds: dynamic_lights.c's baked
lights (their ids' source FIXTURE), lit live at their light tags' radiosity,
the lightmap tool's, which never changes. The bake's still set takes them
whatever the game classed them (a light fixture a script or a device group
could reach is not classed still, nor a fixture's light datum a function
drives, though the light lit from it is its tag's radiosity): the anchor
holds the bake's light in a ratio to the lightmap's (lt/lt2_still.glsl), and
a bake without the lightmap's fixtures shaped their light by the lamps'
alone. d20's and a50's ceiling spots (110 in view of d20's BSP 3, none still)
lit the floor under them at the lightmap's 0.45 while the bake there held the
grated circuits' 0.016, 4.8 stops under it, and the floor drew the circuits'
crease along a triangle's edge as a dark line. They stay changing lights too:
lane F lights the objects with them, and where the still light is not
anchored, the structure (lt/lt2_direct.comp: held), so the probes leave them
out (lt/lt2_probes_fill.comp). One seen to change place or power is let go
of for the map, as a demoted one is */
static int lt2_lightmap_fixture(const struct xgpu_stream_lt_light *light)
{
	return (light->id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_FIXTURE && !(light->flags & XGPU_LT_LIGHT_UNSTABLE_ID);
}

/* a still light (a record of the BSP's still set, or of the list where the
stream sends no set) into the set where it is not, not demoted, there is
room and its gel is there (a gel not found yet: the light waits for it,
never baked without it, and the bake waits for the light) */
static void lt2_still_add(struct lt2_lights *lights, const struct lt2_lights_input *input,
	const struct xgpu_stream_lt_light *light)
{
	float t[8][4];
	int gel;

	if ((light->flags & XGPU_LT_LIGHT_UNSTABLE_ID) || lt2_demoted(lights, light->id) ||
		lt2_still_find(lights, light->id) >= 0 || !lt2_still_room(lights, lights->still_count + 1))
		return;
	gel = light->gel_slot >= XGPU_LT_GEL_TEXTURE ?
		lt2_gel(lights, input, (uint32_t)(light->gel_slot - XGPU_LT_GEL_TEXTURE)) : 0;
	if (gel < 0)
	{
		if (input->gel_found && !input->gel_found(input->context, (uint32_t)(light->gel_slot - XGPU_LT_GEL_TEXTURE)))
			lights->still_waiting++;
		return;
	}
	lt2_from_record(light, gel, input->cookie_width, input->path_traced, LT2_LIGHT_STILL, t);
	memcpy(lights->rows[LT2_LIGHT_ROW_STILL + lights->still_count], t, sizeof(t));
	memcpy(lights->still_ids[lights->still_count], light->id, sizeof(light->id));
	lights->still_count++;
	lt2_changed_light(lights, (const float (*)[4])t);
}

/* whether a record is one the still set takes: a point, spot or panel the
game classed still, or a fixture's light the lightmap holds
(lt2_lightmap_fixture) */
static int lt2_still_kind(const struct xgpu_stream_lt_light *light, uint32_t bits, int from_set)
{
	if (!lt2_is_local_light_kind(light->kind))
		return 0;
	return (from_set ? (light->flags & XGPU_LT_LIGHT_STILL) != 0 : (bits & SCENE_LIGHT_STILL) != 0) ||
		lt2_lightmap_fixture(light);
}

/* the still set (once a list): the BSP's still lights, every one whatever is
in view (input->still_set: lt_lights.c's still survey), so that the set, and
the bake's key, are the BSP's from its load, not what the player has looked
at (lights first seen began a bake under way again, or baked their boxes
again in play); a light of the list seen to change (demoted, a fixture's
power or place) out of it for the map. A stream that sends no set (a
recording made before it): the list's still records, as they are drawn */
static void lt2_still_take(struct lt2_lights *lights, const struct lt2_lights_input *input)
{
	int index, fresh = input->listed > 0, forget = input->emitters_new;

	lights->still_waiting = 0;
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
	/* (the list's lights seen to change: out of the set; in PT mode, stationary
	lights whose power alone pulses stay in still and update their live RGB row
	in LT2_IMAGE_LIGHTS directly so ReGIR/ReSTIR DI shades them without demoting
	them into per-pixel changing-light loops) */
	for (index = 0; index < input->listed; index++)
	{
		const struct xgpu_stream_lt_light *light = &input->list[index];
		uint32_t bits = input->bits[index];
		int at;

		if (!lt2_is_local_light_kind(light->kind))
			continue;
		if (input->path_traced)
		{
			int moved = (bits & (SCENE_LIGHT_DEMOTED_PLACE | SCENE_LIGHT_PLACE)) != 0u;

			if (moved)
			{
				lt2_demote(lights, light->id);
				at = lt2_still_find(lights, light->id);
				if (at >= 0)
					lt2_still_remove(lights, at);
			}
			else if ((bits & (SCENE_LIGHT_POWER | SCENE_LIGHT_DEMOTED)) != 0u)
			{
				at = lt2_still_find(lights, light->id);
				if (at >= 0)
				{
					float (*row)[4] = lights->rows[LT2_LIGHT_ROW_STILL + at];

					if (light->flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT)
					{
						float r = light->fixture_power_r, g = light->fixture_power_g, b = light->fixture_power_b;

						row[1][0] = r * light->power_scale;
						row[1][1] = g * light->power_scale;
						row[1][2] = b * light->power_scale;
						row[0][3] = lt_fixture_reach(fmaxf(r, fmaxf(g, b)));
					}
					else
					{
						row[1][0] = light->power[0];
						row[1][1] = light->power[1];
						row[1][2] = light->power[2];
						row[0][3] = light->range > 0.0f ? light->range : 0.0f;
					}
				}
			}
		}
		else if ((bits & SCENE_LIGHT_DEMOTED) ||
			(!(bits & SCENE_LIGHT_STILL) && lt2_lightmap_fixture(light) && (bits & (SCENE_LIGHT_POWER | SCENE_LIGHT_PLACE))))
		{
			lt2_demote(lights, light->id);
			at = lt2_still_find(lights, light->id);
			if (at >= 0)
				lt2_still_remove(lights, at);
		}
	}
	if (!input->still_set_sent)
	{
		for (index = 0; index < input->listed; index++)
		{
			if (lt2_still_kind(&input->list[index], input->bits[index], 0))
				lt2_still_add(lights, input, &input->list[index]);
		}
		return;
	}
	/* (the BSP's set not whole yet: the bake waits for it) */
	if (!input->still_set)
	{
		lights->still_waiting++;
		return;
	}
	/* (another set: a new BSP's, or one whose objects a script made or took
	away in play (d20's BSP 3 takes 12 ceiling lights away as its play
	begins, after the loading screen lets go): what is not in it let go of,
	its boxes the bake's to make again; what came taken below) */
	if (input->still_set_version != lights->still_set_version)
	{
		lights->still_set_version = input->still_set_version;
		for (index = lights->still_count - 1; index >= 0; index--)
		{
			int other;

			for (other = 0; other < input->still_set_count; other++)
			{
				if (input->still_set[other].id[0] == lights->still_ids[index][0] &&
					input->still_set[other].id[1] == lights->still_ids[index][1])
					break;
			}
			if (other == input->still_set_count)
				lt2_still_remove(lights, index);
		}
	}
	for (index = 0; index < input->still_set_count; index++)
	{
		if (lt2_still_kind(&input->still_set[index], 0u, 1))
			lt2_still_add(lights, input, &input->still_set[index]);
	}
}

/* ---------- the frame */

void lt2_lights_free(struct lt2_lights *lights)
{
	int class;

	free(lights->rows);
	free(lights->still_ids);
	free(lights->demoted);
	free(lights->slots);
	free(lights->lists);
	free(lights->list_dirty);
	for (class = 0; class < 32; class++)
		free(lights->free[class]);
	free(lights->frame);
	free(lights->gone);
	free(lights->box_slots);
	free(lights->z_slots);
	free(lights->y_slots);
	free(lights->fast_lights);
	free(lights->fast_z);
	free(lights->fast_y);
	free(lights->cell_entries);
	free(lights->regions);
	free(lights->cell_slots);
	free(lights->cell_strengths);
	free(lights->taken);
	free(lights->lamp_owners);
	free(lights->lamp_meshes);
	free(lights->lamp_groups);
	free(lights->lamp_rank);
	free(lights->lamp_chosen);
	free(lights->list_matched);
	memset(lights, 0, sizeof(*lights));
}

/* the slots' room (and the rows', the work space's by slot) for slots
lights: FALSE where it cannot be */
static int lt2_slots_room(struct lt2_lights *lights, int slots)
{
	int capacity = lights->slot_capacity, rows = lights->rows_capacity, k;

	if (slots <= capacity && lights->rows)
		return 1;
	if (!lt2_grow((void **)&lights->slots, &capacity, slots, sizeof(lights->slots[0]), LT2_LIGHTS_FIRST))
		return 0;
	/* (each slot's own room in the per-slot arrays: their capacity the slots') */
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->cell_slots, &k, capacity, sizeof(int), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->cell_strengths, &k, capacity, sizeof(float), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->taken, &k, capacity, 1, LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->gone, &k, capacity, sizeof(int), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->box_slots, &k, capacity, sizeof(int), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->z_slots, &k, capacity, sizeof(int), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow((void **)&lights->y_slots, &k, capacity, sizeof(int), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow(&lights->fast_lights, &k, capacity, sizeof(struct lt2_fast_light), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow(&lights->fast_z, &k, capacity, sizeof(struct lt2_fast_light), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow(&lights->fast_y, &k, capacity, sizeof(struct lt2_fast_light), LT2_LIGHTS_FIRST))
		return 0;
	k = lights->slot_capacity;
	if (!lt2_grow(&lights->cell_entries, &k, capacity, sizeof(struct lt2_cell_entry), LT2_LIGHTS_FIRST))
		return 0;
	if (!lt2_grow((void **)&lights->rows, &rows, lights->changing_row + capacity, sizeof(lights->rows[0]),
		lights->changing_row + LT2_LIGHTS_FIRST))
		return 0;
	lights->slot_capacity = capacity;
	lights->rows_capacity = rows;
	return 1;
}

void lt2_lights_reset(struct lt2_lights *lights)
{
	lt2_lights_free(lights);
	lt2_still_room(lights, LT2_LIGHTS_STILL_FIRST);
	lt2_slots_room(lights, LT2_LIGHTS_FIRST);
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
		/* (w its rays' reach, the tag's: lt/lt2_lights.glsl's lt2_sun_reach) */
		lt2_set(t[0], light->forward[0], light->forward[1], light->forward[2],
			light->range > 0.0f && light->range < 1.0e6f ? light->range : 0.0f);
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

static uint32_t lt2_id_hash_raw(const uint32_t id[2])
{
	uint32_t h = id[0] * 0x9e3779b1u ^ id[1] * 0x85ebca6bu;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

static int lt2_still_ht_has(const struct lt2_lights *lights, const int *ht, uint32_t mask, const uint32_t id[2])
{
	uint32_t slot;

	if (!ht)
		return lt2_still_find(lights, id) >= 0;
	slot = lt2_id_hash_raw(id) & mask;
	while (ht[slot])
	{
		int idx = ht[slot] - 1;

		if (lights->still_ids[idx][0] == id[0] && lights->still_ids[idx][1] == id[1])
			return 1;
		slot = (slot + 1u) & mask;
	}
	return 0;
}

static int lt2_changing(struct lt2_lights *lights, const struct lt2_lights_input *input,
	struct lt2_frame_light *out)
{
	int row, count = 0;
	unsigned char *matched = NULL;
	int still_ht_stack[512];
	int *still_ht = NULL, *still_ht_heap = NULL;
	uint32_t still_ht_mask = 0;

	if (lights->still_count > 0)
	{
		int cap = 64, i;

		while (cap < lights->still_count * 2)
			cap *= 2;
		if (cap <= 512)
		{
			still_ht = still_ht_stack;
			memset(still_ht, 0, (size_t)cap * sizeof(int));
		}
		else
		{
			still_ht_heap = calloc((size_t)cap, sizeof(int));
			still_ht = still_ht_heap;
		}
		if (still_ht)
		{
			still_ht_mask = (uint32_t)(cap - 1);
			for (i = 0; i < lights->still_count; i++)
			{
				uint32_t slot = lt2_id_hash_raw(lights->still_ids[i]) & still_ht_mask;

				while (still_ht[slot])
					slot = (slot + 1u) & still_ht_mask;
				still_ht[slot] = i + 1;
			}
		}
	}

	if (input->path_traced && input->list && input->listed > 0)
	{
		if ((uint32_t)input->listed > lights->list_matched_cap)
		{
			uint32_t cap = lights->list_matched_cap ? lights->list_matched_cap : 256u;
			unsigned char *grown;

			while (cap < (uint32_t)input->listed)
				cap *= 2u;
			grown = realloc(lights->list_matched, cap);
			if (grown)
			{
				lights->list_matched = grown;
				lights->list_matched_cap = cap;
			}
		}
		if (lights->list_matched && (uint32_t)input->listed <= lights->list_matched_cap)
		{
			matched = lights->list_matched;
			memset(matched, 0, (size_t)input->listed);
		}
	}

	for (row = 0; row < input->rows; row++)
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

			if (matched)
				matched[record] = 1;
			/* (still: the bake's, where its still set has it; in PT mode every
			light already in still — including stationary pulsing lights and
			lightmap fixtures — is shaded live via LT2_BAKE_LAMP_STILL / ReGIR
			and must never be duplicated into changing) */
			if ((input->path_traced || (input->bits && (input->bits[record] & SCENE_LIGHT_STILL))) &&
				lt2_still_ht_has(lights, still_ht, still_ht_mask, r->id))
				continue;
			if (r->gel_slot >= XGPU_LT_GEL_TEXTURE)
				gel = lt2_gel(lights, input, (uint32_t)(r->gel_slot - XGPU_LT_GEL_TEXTURE));
			/* (the flashlight's gel cube not there yet: its cookie meanwhile) */
			if (gel < 0 && (r->flags & XGPU_LT_LIGHT_FLASHLIGHT))
				gel = 0;
			if (gel < 0)
				continue;
			lt2_from_record(r, gel, input->cookie_width, input->path_traced,
				lt2_lightmap_fixture(r) && lt2_still_ht_has(lights, still_ht, still_ht_mask, r->id) ?
					LT2_LIGHT_STILL_COPY : 0u, light->t);
			light->identified = !(r->flags & XGPU_LT_LIGHT_UNSTABLE_ID);
			memcpy(light->id, r->id, sizeof(light->id));
			/* (a vehicle's headlight's other lamps: its copies in the list,
			the game's one row its first lamp's (lt_lights_build.c's), each a
			changing light of its own, through the same gel) */
			if (r->flags & XGPU_LT_LIGHT_HEADLIGHT)
			{
				int other;

				for (other = 0; other < input->listed; other++)
				{
					const struct xgpu_stream_lt_light *c = &input->list[other];

					if (other == record || (matched && matched[other]) ||
						!(c->flags & XGPU_LT_LIGHT_HEADLIGHT) || c->id[0] != r->id[0] ||
						(c->id[1] >> 24) != XGPU_LT_LIGHT_SOURCE_COPY)
						continue;
					if (matched)
						matched[other] = 1;
					light->slot = -1;
					light = &out[++count];
					lt2_from_record(c, gel, input->cookie_width, input->path_traced, 0u, light->t);
					light->identified = !(c->flags & XGPU_LT_LIGHT_UNSTABLE_ID);
					memcpy(light->id, c->id, sizeof(light->id));
				}
			}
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
	/* In PT mode, lift the 128-row classic dynamic-light block cap: ingest
	any remaining dynamic/combat/fixture light records from input->list that
	were beyond the 128-slot rasterizer block. */
	if (input->path_traced && input->list && input->listed > 0)
	{
		int k;

		for (k = 0; k < input->listed; k++)
		{
			const struct xgpu_stream_lt_light *r = &input->list[k];
			struct lt2_frame_light *light;
			int gel = 0;

			if (matched && matched[k])
				continue;
			if (!lt2_is_local_light_kind(r->kind))
				continue;
			if ((r->flags & XGPU_LT_LIGHT_SURVEYED) || (r->id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_EFFECT)
				continue;
			if (!(r->range > 0.0f) || !(r->power[0] > 0.0f || r->power[1] > 0.0f || r->power[2] > 0.0f))
				continue;
			if (lt2_still_ht_has(lights, still_ht, still_ht_mask, r->id))
				continue;
			if (r->gel_slot >= XGPU_LT_GEL_TEXTURE)
				gel = lt2_gel(lights, input, (uint32_t)(r->gel_slot - XGPU_LT_GEL_TEXTURE));
			if (gel < 0 && (r->flags & XGPU_LT_LIGHT_FLASHLIGHT))
				gel = 0;
			if (gel < 0)
				continue;
			light = &out[count];
			lt2_from_record(r, gel, input->cookie_width, input->path_traced,
				lt2_lightmap_fixture(r) && lt2_still_ht_has(lights, still_ht, still_ht_mask, r->id) ?
					LT2_LIGHT_STILL_COPY : 0u, light->t);
			light->identified = !(r->flags & XGPU_LT_LIGHT_UNSTABLE_ID);
			memcpy(light->id, r->id, sizeof(light->id));
			light->slot = -1;
			count++;
		}
	}
	free(still_ht_heap);
	return count;
}

/* whether a sphere (middle, radius) reaches into the view's pyramid: on the
inner side of each of its four side planes (each through the eye and two
of its corners, middle +- right +- down) and of the eye's plane, by less
than its radius */
static int lt2_sphere_in_view(const struct lt2_lights_input *input, const float middle[3], float radius)
{
	const float *m = input->view[0], *r = input->view[1], *d = input->view[2];
	float w[3], corners[4][3];
	int side, k;

	for (k = 0; k < 3; k++)
	{
		w[k] = middle[k] - input->camera[k];
		corners[0][k] = m[k] + r[k] + d[k];
		corners[1][k] = m[k] - r[k] + d[k];
		corners[2][k] = m[k] - r[k] - d[k];
		corners[3][k] = m[k] + r[k] - d[k];
	}
	if (w[0] * m[0] + w[1] * m[1] + w[2] * m[2] < -radius * sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]))
		return 0;
	for (side = 0; side < 4; side++)
	{
		const float *a = corners[side], *b = corners[(side + 1) & 3];
		float n[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
		float length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), facing;

		if (!(length > 0.0f))
			continue;
		/* (its inner side the view's middle's) */
		facing = n[0] * m[0] + n[1] * m[1] + n[2] * m[2] < 0.0f ? -1.0f : 1.0f;
		if (facing * (n[0] * w[0] + n[1] * w[1] + n[2] * w[2]) / length < -radius)
			return 0;
	}
	return 1;
}

/* the objects' glows as changing lights (the needler's crystals, plasma, a
glowing weapon dropped): each object's self-illuminated triangles one point
light at their light's middle, its disk of their whole area, its owner the
object's (its shadow rays and its own surfaces leave the object out: the
light is inside it, as a projectile's is). Its power from the triangles'
own: a triangle of radiance L and area A sends L A cos into its hemisphere,
L A / 4 over the whole sphere (L A / 2 glowing both ways), so in lt2's units
(E / pi = P / d^2) P = sum L A k / pi, k a quarter or a half. Its reach where
its light falls under LT2_LAMP_LEAST, its range window's end. The
glows all taken, none cut by a count (the eight strongest were, and a
Jackal's shield's light went off and on as it lost and won the last place:
the a50 playtest, 2026-12-06), the strongest at the eye first (P over the larger of its distance's
square and its disk's) taken; the count added to out. A lamp on no object
(owner 0: a glowing particle's sprite, a particle system's, a contrail's,
lt_lights.c's lt_gather_particle_lamps and the rest) is no object's glow
and makes no light here: grouped by their owner, every such lamp in view
made one light at their middle, its disk the size of all of them (a30's
waterfall spray and the fight's plasma, some 800 to 2000 square units), in
the air where nothing glows, its middle drifting as particles came and
went, the trees' shadows it cast sweeping over the cliffs until the
particles settled */
struct lt2_lamp_group
{
	uint32_t owner;
	float power[3], middle[3], weight, area;
	/* its glowing area's sums by area alone, for its shape (lt2_lamp_line):
	of its middles (sum of A x) and its second moments about the world's
	origin (xx, yy, zz, xy, xz, yz: sum of A E[x x^T]) */
	double shape[3], moment[6];
	/* its emitter: the glowing instance it is (LT2_GLOW_UNMET its
	owner's GLOW instances, which no ray meets; 0xffffffff its owner's
	whole, a lamp's or a glow whose instance is not known) */
	uint32_t instance, mesh;
	uint32_t first_person;
};

/* (a covariance's six: xx, yy, zz, xy, xz, yz) */
static const int lt2_pairs[6][2] = { { 0, 0 }, { 1, 1 }, { 2, 2 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };

/* a group's glowing area as a line (its light's middle already divided
out): its shape's middle (by area alone), its long axis (the area's
spread's first eigenvector), its half length past its thickness,
sqrt(3 (l1 - l2)) (a uniform segment's spread along it is h^2 / 3; what of
it its width also has, l2, is no length), its thickness, sqrt(l2 + l3) (a
tube's radius), and its emission's ramp along it: its emission per length
as 1 + ramp s / h (s from the shape's middle), the ramp 3 d / h where its
light's middle lies d along the axis from its shape's (a linear density's
middle lies a third of the ramp off), within -1 to 1. A beam whose foot
glows hottest and thins as it rises puts its light low, so does its light.
FALSE where it has no spread */
static int lt2_lamp_line(const struct lt2_lamp_group *g, float middle[3], float axis[3], float *half_length,
	float *across, float *ramp)
{
	double c[3][3], v[3] = { 0.0, 0.0, 0.0 }, w[3], l1 = 0.0, trace, minors, rest, product, l2, root, shape[3], off = 0.0;
	int k, i, step;

	if (!(g->area > 0.0f) || !(g->weight > 0.0f))
		return 0;
	for (k = 0; k < 3; k++)
		shape[k] = g->shape[k] / (double)g->area;
	for (k = 0; k < 6; k++)
	{
		int a = lt2_pairs[k][0], b = lt2_pairs[k][1];

		c[a][b] = c[b][a] = g->moment[k] / (double)g->area - shape[a] * shape[b];
	}
	trace = c[0][0] + c[1][1] + c[2][2];
	if (!(trace > 0.0) || !isfinite(trace))
		return 0;
	/* (the largest eigenvalue's vector by repeated products, begun on the
	largest diagonal's axis) */
	k = c[1][1] > c[0][0] ? (c[2][2] > c[1][1] ? 2 : 1) : (c[2][2] > c[0][0] ? 2 : 0);
	v[k] = 1.0;
	for (step = 0; step < 64; step++)
	{
		double length = 0.0;

		for (i = 0; i < 3; i++)
			w[i] = c[i][0] * v[0] + c[i][1] * v[1] + c[i][2] * v[2];
		for (i = 0; i < 3; i++)
			length += w[i] * w[i];
		length = sqrt(length);
		if (!(length > 0.0))
			return 0;
		for (i = 0; i < 3; i++)
			v[i] = w[i] / length;
		l1 = length;
	}
	/* (the other two from the trace and the principal minors: l2 + l3 and
	l2 l3) */
	minors = c[0][0] * c[1][1] - c[0][1] * c[0][1] + c[0][0] * c[2][2] - c[0][2] * c[0][2] + c[1][1] * c[2][2] -
		c[1][2] * c[1][2];
	rest = trace - l1;
	product = minors - l1 * rest;
	root = rest * rest - 4.0 * product;
	l2 = 0.5 * (rest + sqrt(root > 0.0 ? root : 0.0));
	for (i = 0; i < 3; i++)
	{
		axis[i] = (float)v[i];
		middle[i] = (float)shape[i];
		off += ((double)g->middle[i] - shape[i]) * v[i];
	}
	*half_length = (float)sqrt(3.0 * (l1 - l2 > 0.0 ? l1 - l2 : 0.0));
	*across = (float)sqrt(rest > 0.0 ? rest : 0.0);
	*ramp = *half_length > 0.0f ? (float)(3.0 * off / *half_length) : 0.0f;
	*ramp = *ramp < -1.0f ? -1.0f : *ramp > 1.0f ? 1.0f : *ramp;
	return isfinite(*half_length) && isfinite(*across) && isfinite(*ramp);
}

/* how far a group's segment as a line reaches from its light's middle (0
none: a point), for its reach's sphere about that middle */
static float lt2_lamp_half_length(const struct lt2_lamp_group *g)
{
	float middle[3], axis[3], half_length, across, ramp, d2 = 0.0f;
	int k;

	if (!lt2_lamp_line(g, middle, axis, &half_length, &across, &ramp))
		return 0.0f;
	for (k = 0; k < 3; k++)
		d2 += (middle[k] - g->middle[k]) * (middle[k] - g->middle[k]);
	return sqrtf(d2) + half_length;
}

/* the most groups the glows and lamps can make (each one at most) */
static int lt2_lamps_most(const struct lt2_lights_input *input)
{
	return (input->glows ? input->glow_count : 0) + (input->lamps ? input->lamp_count : 0);
}

struct lt2_rank_item
{
	float rank;
	int index;
};

static int lt2_rank_compare(const void *a, const void *b)
{
	const struct lt2_rank_item *x = (const struct lt2_rank_item *)a;
	const struct lt2_rank_item *y = (const struct lt2_rank_item *)b;

	if (x->rank > y->rank)
		return -1;
	if (x->rank < y->rank)
		return 1;
	return x->index < y->index ? -1 : x->index > y->index;
}

static uint32_t lt2_lamp_pair_hash(uint32_t owner, uint32_t instance)
{
	uint32_t h = owner * 0x9e3779b1u ^ instance * 0x85ebca6bu;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

static int lt2_lamps(struct lt2_lights *lights, const struct lt2_lights_input *input, struct lt2_frame_light *out)
{
	struct lt2_lamp_group *groups;
	float *rank;
	int count = 0, index, k, taken = 0, *chosen, most = lt2_lamps_most(input), capacity = lights->lamp_capacity;
	int group_ht_stack[512];
	int *group_ht = NULL, *group_ht_heap = NULL;
	uint32_t group_ht_mask = 0;

	lights->lamp_owner_count = 0;
	if (most <= 0)
		return 0;
	/* (the work space for every glow and lamp: none cut by a count) */
	if (most > lights->lamp_capacity)
	{
		int c;

		c = lights->lamp_capacity;
		if (!lt2_grow(&lights->lamp_groups, &c, most, sizeof(struct lt2_lamp_group), 256))
			return 0;
		c = lights->lamp_capacity;
		if (!lt2_grow((void **)&lights->lamp_rank, &c, most, sizeof(float), 256))
			return 0;
		c = lights->lamp_capacity;
		if (!lt2_grow((void **)&lights->lamp_chosen, &c, most, sizeof(int), 256))
			return 0;
		c = lights->lamp_capacity;
		if (!lt2_grow((void **)&lights->lamp_owners, &c, most, sizeof(uint32_t), 256))
			return 0;
		if (!lt2_grow((void **)&lights->lamp_meshes, &capacity, most, sizeof(uint32_t), 256))
			return 0;
		lights->lamp_capacity = capacity;
	}
	groups = lights->lamp_groups;
	rank = lights->lamp_rank;
	chosen = lights->lamp_chosen;
	{
		int ht_cap = 64;

		while (ht_cap < most * 2)
			ht_cap *= 2;
		if (ht_cap <= 512)
		{
			group_ht = group_ht_stack;
			memset(group_ht, 0, (size_t)ht_cap * sizeof(int));
		}
		else
		{
			group_ht_heap = calloc((size_t)ht_cap, sizeof(int));
			group_ht = group_ht_heap;
		}
		if (group_ht)
			group_ht_mask = (uint32_t)(ht_cap - 1);
	}
	for (index = 0; input->glows && index < input->glow_count; index++)
	{
		const struct lt2_glow_in *glow = &input->glows[index];
		float luminance = 0.2126f * glow->power[0] + 0.7152f * glow->power[1] + 0.0722f * glow->power[2];
		int group;

		/* (owner 0 with no instance of its own: no object's; a lightmapped
		placement's, owner 0 as the structure's, has its instance and is
		a light apart, lt2d_glows_read) */
		if ((!glow->owner && glow->instance == LT2_GLOW_UNMET) || !(luminance > 0.0f) || !(luminance < 1.0e6f) || !(glow->weight > 0.0f) || !(glow->area > 0.0f) ||
			!(glow->area < 1.0e6f) || !(glow->weight < 1.0e12f))
			continue;
		for (k = 0; k < 3 && glow->middle[k] == glow->middle[k] && fabsf(glow->middle[k]) < 1.0e6f; k++)
			;
		if (k < 3)
			continue;
		/* (one light an emitter: an instance a ray meets its own, so that
		its rays pass it and nothing else of its owner's (a vehicle's legs
		about its glowing ring, a holder about its weapon); its owner's
		glows no ray meets one light) */
		if (group_ht)
		{
			uint32_t slot = lt2_lamp_pair_hash(glow->owner, glow->instance) & group_ht_mask;

			group = count;
			while (group_ht[slot])
			{
				int g = group_ht[slot] - 1;

				if (groups[g].owner == glow->owner && groups[g].instance == glow->instance)
				{
					group = g;
					break;
				}
				slot = (slot + 1u) & group_ht_mask;
			}
			if (group == count)
			{
				memset(&groups[group], 0, sizeof(groups[group]));
				groups[group].owner = glow->owner;
				groups[group].instance = glow->instance;
				groups[group].mesh = glow->instance == LT2_GLOW_UNMET ? LT2_GLOW_UNMET : glow->mesh;
				group_ht[slot] = group + 1;
				count++;
			}
		}
		else
		{
			for (group = 0; group < count && (groups[group].owner != glow->owner ||
				groups[group].instance != glow->instance); group++)
				;
			if (group == count)
			{
				memset(&groups[group], 0, sizeof(groups[group]));
				groups[group].owner = glow->owner;
				groups[group].instance = glow->instance;
				groups[group].mesh = glow->instance == LT2_GLOW_UNMET ? LT2_GLOW_UNMET : glow->mesh;
				count++;
			}
		}
		for (k = 0; k < 3; k++)
		{
			groups[group].power[k] += glow->power[k];
			groups[group].middle[k] += glow->weight * glow->middle[k];
		}
		for (k = 0; k < 3; k++)
			groups[group].shape[k] += (double)glow->area * glow->shape[k];
		for (k = 0; k < 6; k++)
			groups[group].moment[k] += (double)glow->area * ((double)glow->spread[k] +
				(double)glow->shape[lt2_pairs[k][0]] * (double)glow->shape[lt2_pairs[k][1]]);
		groups[group].weight += glow->weight;
		groups[group].area += glow->area;
		if (glow->first_person)
			groups[group].first_person = 1u;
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
		if (!lamp->owner || !(area > 0.0f) || !(glow > 0.0f) || !(area < 1.0e6f) || !(glow < 1.0e6f))
			continue;
		if (group_ht)
		{
			uint32_t slot = lt2_lamp_pair_hash(lamp->owner, 0xffffffffu) & group_ht_mask;

			group = count;
			while (group_ht[slot])
			{
				int g = group_ht[slot] - 1;

				if (groups[g].owner == lamp->owner && groups[g].instance == 0xffffffffu)
				{
					group = g;
					break;
				}
				slot = (slot + 1u) & group_ht_mask;
			}
			if (group == count)
			{
				memset(&groups[group], 0, sizeof(groups[group]));
				groups[group].owner = lamp->owner;
				groups[group].instance = groups[group].mesh = 0xffffffffu;
				group_ht[slot] = group + 1;
				count++;
			}
		}
		else
		{
			for (group = 0; group < count && (groups[group].owner != lamp->owner ||
				groups[group].instance != 0xffffffffu); group++)
				;
			if (group == count)
			{
				memset(&groups[group], 0, sizeof(groups[group]));
				groups[group].owner = lamp->owner;
				groups[group].instance = groups[group].mesh = 0xffffffffu;
				count++;
			}
		}
		for (k = 0; k < 3; k++)
		{
			groups[group].power[k] += lamp->radiance[k] * share;
			groups[group].middle[k] += glow * area * (c[k] + c[3 + k] + c[6 + k]) / 3.0f;
		}
		/* (its middle, and a uniform triangle's E[x x^T]: its corners' v v^T
		and their sum's S S^T, over 12) */
		for (k = 0; k < 3; k++)
			groups[group].shape[k] += (double)area * ((double)c[k] + c[3 + k] + c[6 + k]) / 3.0;
		for (k = 0; k < 6; k++)
		{
			int i = lt2_pairs[k][0], j = lt2_pairs[k][1];
			double sum_i = (double)c[i] + c[3 + i] + c[6 + i], sum_j = (double)c[j] + c[3 + j] + c[6 + j];

			groups[group].moment[k] += (double)area * ((double)c[i] * c[j] + (double)c[3 + i] * c[3 + j] +
				(double)c[6 + i] * c[6 + j] + sum_i * sum_j) / 12.0;
		}
		groups[group].weight += glow * area;
		groups[group].area += area;
	}
	free(group_ht_heap);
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
		/* (none whose light no pixel of the view can show: its reach's
		sphere wholly outside the view's pyramid. A near glow behind the
		eye, or beside a scope's narrow view, took a place from the glows
		the view looks at) */
		if (input->view_on && !lt2_sphere_in_view(input, groups[index].middle, sqrtf(p / LT2_LAMP_LEAST) +
			lt2_lamp_half_length(&groups[index])))
			rank[index] = 0.0f;
	}
	/* (the strongest first: qsort preserving index order on equal rank) */
	{
		struct lt2_rank_item stack_items[256];
		struct lt2_rank_item *items = count <= 256 ? stack_items : malloc((size_t)count * sizeof(*items));

		if (items)
		{
			for (index = 0; index < count; index++)
			{
				if (!(rank[index] > 0.0f))
					continue;
				items[taken].rank = rank[index];
				items[taken].index = index;
				taken++;
			}
			if (taken > 1)
				qsort(items, (size_t)taken, sizeof(*items), lt2_rank_compare);
			for (index = 0; index < taken; index++)
				chosen[index] = items[index].index;
			if (items != stack_items)
				free(items);
		}
		else
		{
			for (index = 0; index < count; index++)
			{
				if (!(rank[index] > 0.0f))
					continue;
				for (k = taken; k > 0 && rank[chosen[k - 1]] < rank[index]; k--)
					chosen[k] = chosen[k - 1];
				chosen[k] = index;
				taken++;
			}
		}
	}
	for (index = 0; index < taken; index++)
	{
		const float *p = groups[chosen[index]].power, *m = groups[chosen[index]].middle;
		struct lt2_frame_light *light = &out[index];
		float luminance = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
		float reach = sqrtf(luminance / LT2_LAMP_LEAST), owner = (float)groups[chosen[index]].owner;

		if (reach > LT2_GLOW_RANGE_MOST)
			reach = LT2_GLOW_RANGE_MOST;

		float shape[3], axis[3], half_length, across, ramp, disk = sqrtf(groups[chosen[index]].area / 3.14159265f);

		memset(light->t, 0, sizeof(light->t));
		lt2_set(light->t[0], m[0], m[1], m[2], reach);
		lt2_set(light->t[1], p[0], p[1], p[2], -1.0f);
		/* (a glow longer than its disk is wide, a beam's, a column's: a line
		light along its long axis, its body as thick as the glow is; else a
		point with its disk, as before) */
		if (lt2_lamp_line(&groups[chosen[index]], shape, axis, &half_length, &across, &ramp) && half_length > disk)
		{
			lt2_set(light->t[0], shape[0], shape[1], shape[2], reach);
			lt2_set(light->t[2], axis[0], axis[1], axis[2], (float)LT2_SHAPE_LINE);
			lt2_set(light->t[3], across, 0.0f, half_length, ramp);
		}
		else
		{
			lt2_set(light->t[2], 0.0f, 0.0f, 1.0f, (float)LT2_SHAPE_POINT);
			lt2_set(light->t[3], disk, 0.0f, 0.0f, -1.0f);
		}
		/* (named by its emitter, the instance its rays pass and it leaves
		unlit, not its owner's whole: a held weapon's owner is its holder's,
		whose body then neither took its light nor cast its shadow (a grunt's
		needler lit the ground evenly about it); else its owner's, as a
		projectile's) */
		if (groups[chosen[index]].instance != 0xffffffffu)
		{
			uint32_t instance = groups[chosen[index]].instance;
			uint32_t is_fp_glow = groups[chosen[index]].first_person ||
				groups[chosen[index]].owner == 65535u || groups[chosen[index]].owner >= 0xFFFFF0u;
			uint32_t glow_flags = LT2_LIGHT_INSTANCES | (is_fp_glow ? LT2_LIGHT_FIRST_PERSON : 0u);

			lt2_set(light->t[4], 1.0f, 0.0f, 0.0f, lt2_bits_float(glow_flags));
			lt2_set(light->t[5], 0.0f, 1.0f, 0.0f, instance == LT2_GLOW_UNMET ? 0.0f : (float)(instance + 1u));
			lt2_set(light->t[6], m[0], m[1], m[2], 0.0f);
		}
		else
		{
			lt2_set(light->t[4], 1.0f, 0.0f, 0.0f, lt2_bits_float(LT2_LIGHT_PROJECTILE));
			lt2_set(light->t[5], 0.0f, 1.0f, 0.0f, owner);
			lt2_set(light->t[6], m[0], m[1], m[2], owner);
		}
		lt2_set(light->t[7], 0.0f, (float)(((groups[chosen[index]].owner ^ groups[chosen[index]].mesh *
			0x85ebca6bu) * 0x9e3779b9u & 0xFFFFFu)), 0.0f, 0.0f);
		/* (a lightmapped placement's, owner 0: by its instance, placements of
		one mesh apart) */
		light->id[0] = groups[chosen[index]].owner ? groups[chosen[index]].owner :
			0x80000000u | groups[chosen[index]].instance;
		light->id[1] = 0x4c414d50u ^ groups[chosen[index]].mesh;
		light->identified = 1;
		light->slot = -1;
		lights->lamp_owners[index] = groups[chosen[index]].owner;
		lights->lamp_meshes[index] = groups[chosen[index]].mesh;
	}
	lights->lamp_owner_count = taken;
	return taken;
}

/* the list's lights the game draws no row of (XGPU_LT_LIGHT_SOURCE_EFFECT:
an effect's or a contrail's glow, lt_lights.c's lt_glows_append, which
chose and budgeted them): each a changing light as its record has it; the
count added to out */
static int lt2_list_only(const struct lt2_lights_input *input, struct lt2_frame_light *out)
{
	int index, count = 0;

	for (index = 0; input->list && !input->effect_glows_off && index < input->listed; index++)
	{
		const struct xgpu_stream_lt_light *r = &input->list[index];

		if ((r->id[1] >> 24) != XGPU_LT_LIGHT_SOURCE_EFFECT || r->kind != XGPU_LT_LIGHT_POINT)
			continue;
		lt2_from_record(r, 0, 0.0f, input->path_traced, 0u, out[count].t);
		out[count].identified = 1;
		memcpy(out[count].id, r->id, sizeof(out[count].id));
		out[count].slot = -1;
		count++;
	}
	return count;
}

static uint32_t lt2_unid_hash(const float t0[4], float shape)
{
	uint32_t w[5], h;
	int i;

	memcpy(w, t0, sizeof(float) * 4u);
	memcpy(&w[4], &shape, sizeof(float));
	h = 0x811c9dc5u;
	for (i = 0; i < 5; i++)
		h = (h ^ w[i]) * 0x9e3779b1u;
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

/* the frame's lights given their slots: the same light's (its id; a light
without one, the same place, shape and reach) where it had one, else a free
one */
static void lt2_slots(struct lt2_lights *lights, struct lt2_frame_light *frame, int count, int *gone,
	int *gone_count, int compact_limit)
{
	unsigned char *taken;
	int index, slot, scan_top;

	/* (room for every light: its own slot, or a new one; the slots grow) */
	if (!lt2_slots_room(lights, lights->top + count))
		return;
	gone = lights->gone;
	taken = lights->taken;
	memset(taken, 0, (size_t)lights->slot_capacity);
	scan_top = lights->top;
	if (compact_limit > 0 && compact_limit < scan_top)
		scan_top = compact_limit;
	if (scan_top > 0 && count > 0)
	{
		int id_head_stack[1024], unid_head_stack[1024], next_stack[512];
		int *id_head = NULL, *unid_head = NULL, *next = NULL;
		int *heap_buf = NULL;
		int ht_cap = 64, has_unid = 0;
		uint32_t ht_mask = 0;

		while (ht_cap < scan_top * 2)
			ht_cap *= 2;
		if (ht_cap <= 1024 && scan_top <= 512)
		{
			id_head = id_head_stack;
			unid_head = unid_head_stack;
			next = next_stack;
		}
		else
		{
			heap_buf = malloc(((size_t)ht_cap * 2u + (size_t)scan_top) * sizeof(int));
			if (heap_buf)
			{
				id_head = heap_buf;
				unid_head = heap_buf + ht_cap;
				next = heap_buf + ht_cap * 2;
			}
		}
		if (id_head)
		{
			ht_mask = (uint32_t)(ht_cap - 1);
			memset(id_head, 0xFF, (size_t)ht_cap * sizeof(int));
			memset(unid_head, 0xFF, (size_t)ht_cap * sizeof(int));
			/* Insert from scan_top - 1 down to 0 so each bucket chain is in strictly ascending slot order. */
			for (slot = scan_top - 1; slot >= 0; slot--)
			{
				const struct lt2_lights_slot *s = &lights->slots[slot];

				if (!s->used)
					continue;
				if (s->identified)
				{
					uint32_t bucket = lt2_id_hash_raw(s->id) & ht_mask;

					next[slot] = id_head[bucket];
					id_head[bucket] = slot;
				}
				else
				{
					const float (*was)[4] = lights->rows[lights->changing_row + slot];
					uint32_t bucket = lt2_unid_hash(was[0], was[2][3]) & ht_mask;

					next[slot] = unid_head[bucket];
					unid_head[bucket] = slot;
					has_unid = 1;
				}
			}
			for (index = 0; index < count; index++)
			{
				struct lt2_frame_light *light = &frame[index];

				if (light->identified)
				{
					uint32_t bucket = lt2_id_hash_raw(light->id) & ht_mask;

					for (slot = id_head[bucket]; slot >= 0; slot = next[slot])
					{
						const struct lt2_lights_slot *s = &lights->slots[slot];

						if (!taken[slot] && s->id[0] == light->id[0] && s->id[1] == light->id[1])
						{
							light->slot = slot;
							taken[slot] = 1;
							break;
						}
					}
				}
				else if (has_unid)
				{
					uint32_t bucket = lt2_unid_hash(light->t[0], light->t[2][3]) & ht_mask;

					for (slot = unid_head[bucket]; slot >= 0; slot = next[slot])
					{
						const float (*was)[4] = lights->rows[lights->changing_row + slot];

						if (!taken[slot] && !memcmp(was[0], light->t[0], sizeof(was[0])) &&
							was[2][3] == light->t[2][3])
						{
							light->slot = slot;
							taken[slot] = 1;
							break;
						}
					}
				}
			}
			free(heap_buf);
		}
		else
		{
			for (index = 0; index < count; index++)
			{
				struct lt2_frame_light *light = &frame[index];

				for (slot = 0; slot < scan_top; slot++)
				{
					const struct lt2_lights_slot *s = &lights->slots[slot];
					const float (*was)[4] = lights->rows[lights->changing_row + slot];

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
		while (slot < lights->slot_capacity && (lights->slots[slot].used || taken[slot]))
			slot++;
		if (slot == lights->slot_capacity)
			break;
		frame[index].slot = slot;
		taken[slot] = 1;
	}
}

void lt2_lights_frame(struct lt2_lights *lights, const struct lt2_lights_input *input)
{
	struct lt2_frame_light *frame;
	int *gone, gone_count = 0, count, index, slot, axis, moved = 0, camera[3], most, room;
	struct lt2_dirty_region *regions;
	int region_count = 0, pt_changed = 0;
	const int size[3] = { LT2_GRID_X, LT2_GRID_Y, LT2_GRID_Z };

	if (!lights->rows && !lt2_slots_room(lights, LT2_LIGHTS_FIRST))
		return;
	lt2_area_mrp_flag = lt2_area_mrp_enabled();
	/* (the work space for every light the frame can have: the block's rows,
	the glows' and lamps' groups, the list's own records; none cut by a
	count) */
	most = (input->rows > 0 ? input->rows : 0) + lt2_lamps_most(input) + (input->list ? input->listed : 0);
	if (input->copies > 1)
		most *= input->copies;
	room = lights->frame_capacity;
	if (!lt2_grow((void **)&lights->frame, &room, most + 1, sizeof(lights->frame[0]), LT2_LIGHTS_FIRST))
		return;
	lights->frame_capacity = room;
	frame = lights->frame;

	lights->serial++;
	/* (the last frame's changes gone, those since kept: a forgetting
	between frames) */
	if (lights->changed_count > lights->changed_read)
		memmove(lights->changed, lights->changed[lights->changed_read],
			(size_t)(lights->changed_count - lights->changed_read) * sizeof(lights->changed[0]));
	lights->changed_count -= lights->changed_read;
	lights->changed_read = 0;
	lights->cells_made = lights->longest = 0;
	lights->light_rows[0] = lights->rows_capacity;
	lights->light_rows[1] = 0;

	if (lights->path_traced != input->path_traced)
	{
		lt2_lights_forget(lights);
		lights->list_seen = 0;
		lights->still_set_version = -1;
		lights->path_traced = input->path_traced;
		lights->origin_set = 0; /* rebuild all cell lists with this mode's layout */
		pt_changed = 1;
	}
	/* (the suns; the still set once a list) */
	lt2_suns(lights, input);
	if (input->list && (!lights->list_seen || input->list_frame != lights->list_frame))
	{
		lt2_still_take(lights, input);
		lights->list_frame = input->list_frame;
		lights->list_seen = 1;
	}

	/* (the changing lights, in their slots) */
	count = lt2_changing(lights, input, frame);
	lights->lamps_taken = lt2_lamps(lights, input, frame + count);
	lights->lamps_strongest = 0.0f;
	for (index = 0; index < lights->lamps_taken; index++)
	{
		const float *p = frame[count + index].t[1];
		float luminance = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];

		if (luminance > lights->lamps_strongest)
			lights->lamps_strongest = luminance;
	}
	count += lights->lamps_taken;
	count += lt2_list_only(input, frame + count);
	/* (checking: each light as copies lights, its light shared as the game
	shares a light among its markers, dynamic_lights_share's: the changing
	lights add in the game's gamma (lt/lt2_direct.comp, as classic draws
	them), so each copy's power is its light's by copies^2.2, the copies'
	colours adding to its own) */
	if (input->copies > 1)
	{
		int copy, made = count, axis2;
		float share = powf((float)input->copies, -2.2f);

		for (index = 0; index < made; index++)
		{
			for (axis2 = 0; axis2 < 3; axis2++)
				frame[index].t[1][axis2] *= share;
			for (copy = 1; copy < input->copies; copy++)
			{
				struct lt2_frame_light *light = &frame[count++];

				*light = frame[index];
				light->t[0][0] += 0.002f * (float)copy;
				light->id[1] ^= (uint32_t)copy * 0x01000193u;
			}
		}
	}
	lt2_slots(lights, frame, count, NULL, &gone_count, input->skip_grid && count <= 1024 ? 1024 : 0);
	gone = lights->gone;
	/* (the boxes of cells to make: a gone light's, a moved one's old and new) */
	room = lights->regions_capacity;
	if (!lt2_grow(&lights->regions, &room, gone_count + 2 * count + 1, sizeof(*regions), LT2_LIGHTS_FIRST))
		return;
	lights->regions_capacity = room;
	regions = lights->regions;
	for (index = 0; index < gone_count; index++)
	{
		struct lt2_lights_slot *s = &lights->slots[gone[index]];

		if (s->boxed)
		{
			memcpy(regions[region_count].box, s->box, sizeof(s->box));
			memcpy(regions[region_count].filter, s->grid_t, sizeof(s->grid_t));
			regions[region_count].has_filter = 1;
			region_count++;
		}
		s->boxed = 0;
		memset(lights->rows[lights->changing_row + gone[index]], 0, sizeof(lights->rows[0]));
	}
	lights->changing = 0;
	for (index = 0; index < count; index++)
	{
		struct lt2_frame_light *light = &frame[index];
		struct lt2_lights_slot *s;
		float (*row)[4];
		int fresh, place, new_box[2][3], new_boxed, new_shape, new_has_gel, old_shape, old_has_gel;
		float new_lum, new_reach;
		uint32_t new_flags, old_flags;

		if (light->slot < 0)
			continue;
		s = &lights->slots[light->slot];
		row = lights->rows[lights->changing_row + light->slot];
		fresh = !s->used;
		new_lum = 0.2126f * light->t[1][0] + 0.7152f * light->t[1][1] + 0.0722f * light->t[1][2];
		new_reach = lt2_reach((const float (*)[4])light->t);
		new_shape = (int)light->t[2][3];
		memcpy(&new_flags, &light->t[4][3], sizeof(new_flags));
		new_has_gel = light->t[3][1] != 0.0f && light->t[3][2] > 0.0f;
		old_shape = (int)s->grid_t[2][3];
		memcpy(&old_flags, &s->grid_t[4][3], sizeof(old_flags));
		old_has_gel = s->grid_t[3][1] != 0.0f && s->grid_t[3][2] > 0.0f;
		new_boxed = lt2_box((const float (*)[4])light->t, new_box);
		/* Deadband tiny position/reach/power jitter against the last grid-binned
		state so 1-ULP glow EMA updates do not rebuild thousands of cells while
		still uploading smooth light rows to the GPU every frame. */
		place = fresh || new_boxed != s->boxed ||
			(new_boxed && memcmp(new_box, s->box, sizeof(new_box)) != 0) ||
			new_shape != old_shape || new_flags != old_flags || new_has_gel != old_has_gel;
		if (!place)
		{
			float dx = light->t[0][0] - s->grid_t[0][0];
			float dy = light->t[0][1] - s->grid_t[0][1];
			float dz = light->t[0][2] - s->grid_t[0][2];
			float move = sqrtf(dx * dx + dy * dy + dz * dz);
			float reach_grow = new_reach > s->grid_reach ? new_reach - s->grid_reach : 0.0f;
			float reach_shrink = s->grid_reach > new_reach ? s->grid_reach - new_reach : 0.0f;
			float margin_used = move + reach_grow;

			if (new_shape == LT2_SHAPE_LINE)
			{
				float dax = light->t[2][0] - s->grid_t[2][0];
				float day = light->t[2][1] - s->grid_t[2][1];
				float daz = light->t[2][2] - s->grid_t[2][2];
				float h = light->t[3][2] > s->grid_t[3][2] ? light->t[3][2] : s->grid_t[3][2];

				margin_used += sqrtf(dax * dax + day * day + daz * daz) * h + fabsf(light->t[3][2] - s->grid_t[3][2]);
			}
			else if (new_shape == LT2_SHAPE_RECTANGLE || new_shape == LT2_SHAPE_CAPSULE)
			{
				float dlx = light->t[5][0] - s->grid_t[5][0];
				float dly = light->t[5][1] - s->grid_t[5][1];
				float dlz = light->t[5][2] - s->grid_t[5][2];
				float dux = light->t[4][0] - s->grid_t[4][0];
				float duy = light->t[4][1] - s->grid_t[4][1];
				float duz = light->t[4][2] - s->grid_t[4][2];
				float h = light->t[3][2] > s->grid_t[3][2] ? light->t[3][2] : s->grid_t[3][2];
				float hw = light->t[3][0] > s->grid_t[3][0] ? light->t[3][0] : s->grid_t[3][0];

				margin_used += sqrtf(dlx * dlx + dly * dly + dlz * dlz) * h + fabsf(light->t[3][2] - s->grid_t[3][2]);
				if (new_shape == LT2_SHAPE_RECTANGLE)
					margin_used += sqrtf(dux * dux + duy * duy + duz * duz) * hw + fabsf(light->t[3][0] - s->grid_t[3][0]);
			}
			if (margin_used > LT2_GRID_POS_DEADBAND || reach_shrink > 0.5f)
				place = 1;
			else if (new_shape == LT2_SHAPE_SPOT || new_shape == LT2_SHAPE_PANEL ||
				new_shape == LT2_SHAPE_RECTANGLE || new_shape == LT2_SHAPE_CAPSULE || new_has_gel)
			{
				float dax = light->t[2][0] - s->grid_t[2][0];
				float day = light->t[2][1] - s->grid_t[2][1];
				float daz = light->t[2][2] - s->grid_t[2][2];

				if (fabsf(light->t[1][3] - s->grid_t[1][3]) > 1.0e-4f ||
					fabsf(light->t[3][2] - s->grid_t[3][2]) > 1.0e-3f ||
					dax * dax + day * day + daz * daz > 1.0e-8f)
					place = 1;
			}
			if (!place && (new_has_gel || (new_flags & LT2_LIGHT_FLASHLIGHT)))
			{
				float gx = light->t[6][0] - s->grid_t[6][0];
				float gy = light->t[6][1] - s->grid_t[6][1];
				float gz = light->t[6][2] - s->grid_t[6][2];

				if (gx * gx + gy * gy + gz * gz > LT2_GRID_POS_DEADBAND * LT2_GRID_POS_DEADBAND)
					place = 1;
			}
		}
		s->used = 1;
		s->identified = light->identified;
		memcpy(s->id, light->id, sizeof(s->id));
		memcpy(row, light->t, sizeof(light->t));
		if (place)
		{
			if (!fresh && s->boxed)
			{
				memcpy(regions[region_count].box, s->box, sizeof(s->box));
				memcpy(regions[region_count].filter, s->grid_t, sizeof(s->grid_t));
				regions[region_count].has_filter = 1;
				region_count++;
			}
			s->boxed = new_boxed;
			if (new_boxed)
			{
				memcpy(s->box, new_box, sizeof(s->box));
				memcpy(regions[region_count].box, s->box, sizeof(s->box));
				memcpy(regions[region_count].filter, light->t, sizeof(light->t));
				regions[region_count].has_filter = 1;
				region_count++;
			}
			memcpy(s->grid_t, light->t, sizeof(s->grid_t));
			s->grid_reach = new_reach;
			s->grid_lum = new_lum;
		}
		else if (lights->path_traced && s->boxed)
		{
			float lum_ref = s->grid_lum > 1.0e-4f ? s->grid_lum : 1.0e-4f;

			if (fabsf(new_lum - s->grid_lum) > LT2_GRID_LUM_DEADBAND * lum_ref)
			{
				memcpy(regions[region_count].box, s->box, sizeof(s->box));
				memcpy(regions[region_count].filter, s->grid_t, sizeof(s->grid_t));
				regions[region_count].has_filter = 1;
				region_count++;
				s->grid_lum = new_lum;
			}
		}
		if (!lights->range_said && !(light->t[0][3] > 0.0f && light->t[0][3] <= LT2_RANGE_MOST))
			lights->range_said = 1;
		lights->changing++;
	}
	lights->top = 0;
	for (slot = 0; slot < lights->slot_capacity; slot++)
		if (lights->slots[slot].used)
			lights->top = slot + 1;
	if (lights->changing > lights->peak_changing)
		lights->peak_changing = lights->changing;

	/* (the window about the camera: moved where the camera left its middle half) */
	for (axis = 0; axis < 3; axis++)
	{
		camera[axis] = lt2_cell_of(input->camera[axis], axis);
		if (!lights->origin_set || abs(camera[axis] - (lights->origin[axis] + size[axis] / 2)) > size[axis] / 4)
			moved = 1;
	}
	lights->grid_dirty = moved || region_count > 0 || !lights->origin_set || pt_changed;
	if (input->skip_grid)
	{
		if (moved)
		{
			for (axis = 0; axis < 3; axis++)
				lights->origin[axis] = camera[axis] - size[axis] / 2;
			lights->origin_set = 1;
			for (slot = 0; slot < lights->top; slot++)
				if (lights->slots[slot].used && lights->slots[slot].boxed)
				{
					const float (*r)[4] = (const float (*)[4])lights->rows[lights->changing_row + slot];

					memcpy(lights->slots[slot].grid_t, r, sizeof(lights->slots[slot].grid_t));
					lights->slots[slot].grid_reach = lt2_reach(r);
					lights->slots[slot].grid_lum = 0.2126f * r[1][0] + 0.7152f * r[1][1] + 0.0722f * r[1][2];
				}
		}
	}
	else
	{
		if (moved || region_count > 0)
			memset(lights->cell_done, 0, sizeof(lights->cell_done));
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
				{
					const float (*r)[4] = (const float (*)[4])lights->rows[lights->changing_row + slot];

					memcpy(lights->slots[slot].grid_t, r, sizeof(lights->slots[slot].grid_t));
					lights->slots[slot].grid_reach = lt2_reach(r);
					lights->slots[slot].grid_lum = 0.2126f * r[1][0] + 0.7152f * r[1][1] + 0.0722f * r[1][2];
					lt2_cells_make(lights, (const int (*)[3])lights->slots[slot].box, r);
				}
		}
		for (index = 0; index < region_count; index++)
			lt2_cells_make(lights, (const int (*)[3])regions[index].box,
				regions[index].has_filter ? (const float (*)[4])regions[index].filter : NULL);
		if (lights->longest > lights->peak_longest)
			lights->peak_longest = lights->longest;
		if (lights->lists_used > lights->peak_words)
			lights->peak_words = lights->lists_used;
	}

	/* (the cookie) */
	if (input->cookie && memcmp(lights->grid[LT2_COOKIE_ROW], input->cookie, LT2_COOKIE_SIZE * LT2_COOKIE_SIZE))
	{
		memcpy(lights->grid[LT2_COOKIE_ROW], input->cookie, LT2_COOKIE_SIZE * LT2_COOKIE_SIZE);
		for (index = 0; index < LT2_COOKIE_ROWS; index++)
			lt2_dirty(lights, LT2_COOKIE_ROW + index, 0, LT2_GRID_WIDTH);
	}
	/* (the falloff, after it) */
	if (input->falloff)
	{
		uint32_t (*texels)[4] = &lights->grid[LT2_COOKIE_ROW + LT2_FALLOFF_TEXEL / LT2_GRID_WIDTH]
			[LT2_FALLOFF_TEXEL % LT2_GRID_WIDTH];

		if (memcmp(texels, input->falloff, LT2_FALLOFF_VALUES * sizeof(float)))
		{
			memcpy(texels, input->falloff, LT2_FALLOFF_VALUES * sizeof(float));
			lt2_dirty(lights, LT2_COOKIE_ROW + LT2_FALLOFF_TEXEL / LT2_GRID_WIDTH, LT2_FALLOFF_TEXEL % LT2_GRID_WIDTH,
				LT2_FALLOFF_TEXEL % LT2_GRID_WIDTH + LT2_FALLOFF_VALUES / 4);
		}
	}

	/* (the lights' rows the GPU reads this frame: the suns', the slots', the
	still ones') */
	lights->light_rows[0] = 0;
	lights->light_rows[1] = LT2_LIGHT_ROW_STILL + lights->still_count;
	if (lights->light_rows[1] < lights->changing_row + lights->top)
		lights->light_rows[1] = lights->changing_row + lights->top;
	lights->changed_read = lights->changed_count;
}

void lt2_lights_rebuild_cpu(struct lt2_lights *lights)
{
	int row, texel, slot;

	if (!lights->rows)
		return;
	memset(lights->cell_done, 0, sizeof(lights->cell_done));
	for (row = 0; row < LT2_GRID_ROWS; row++)
		for (texel = 0; texel < LT2_GRID_WIDTH; texel += LT2_CELL_TEXELS)
		{
			uint32_t *entry = lights->grid[row][texel];

			if (entry[0])
			{
				lt2_list_free(lights, entry[2], entry[3]);
				memset(entry, 0, LT2_CELL_TEXELS * 16);
			}
		}
	for (slot = 0; slot < lights->top; slot++)
		if (lights->slots[slot].used && lights->slots[slot].boxed)
		{
			const float (*r)[4] = (const float (*)[4])lights->rows[lights->changing_row + slot];

			memcpy(lights->slots[slot].grid_t, r, sizeof(lights->slots[slot].grid_t));
			lights->slots[slot].grid_reach = lt2_reach(r);
			lights->slots[slot].grid_lum = 0.2126f * r[1][0] + 0.7152f * r[1][1] + 0.0722f * r[1][2];
			lt2_cells_make(lights, (const int (*)[3])lights->slots[slot].box, r);
		}
	if (lights->longest > lights->peak_longest)
		lights->peak_longest = lights->longest;
	if (lights->lists_used > lights->peak_words)
		lights->peak_words = lights->lists_used;
	lights->all_dirty = 1;
	lights->lists_grown = 1;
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

int lt2_lights_list_regions(struct lt2_lights *lights, struct lt2_lights_words *runs, int most)
{
	uint32_t page = 0, pages = lights->lists_top / LT2_LIST_PAGE + (lights->lists_top % LT2_LIST_PAGE != 0u);
	int count = 0;

	if (!lights->list_dirty || most < 1)
		return 0;
	while (page < pages)
	{
		uint32_t end;

		if (!lights->list_dirty[page])
		{
			page++;
			continue;
		}
		for (end = page + 1u; end < pages && lights->list_dirty[end]; end++)
			;
		if (count == most)
		{
			/* (past the most: the rest in the last) */
			uint32_t last = page;

			for (; page < pages; page++)
				if (lights->list_dirty[page])
					last = page + 1u;
			runs[most - 1].count = last * LT2_LIST_PAGE - runs[most - 1].first;
			break;
		}
		runs[count].first = page * LT2_LIST_PAGE;
		runs[count].count = (end - page) * LT2_LIST_PAGE;
		count++;
		page = end;
	}
	/* (the last page's words past those given out are not sent) */
	if (count && runs[count - 1].first + runs[count - 1].count > lights->lists_top)
		runs[count - 1].count = lights->lists_top - runs[count - 1].first;
	memset(lights->list_dirty, 0, lights->lists_capacity / LT2_LIST_PAGE);
	return count;
}

int lt2_lights_at(const struct lt2_lights *lights, const float p[3], int *slots, int most)
{
	int c[3], axis, row, texel, count, k;
	const uint32_t *entry;

	for (axis = 0; axis < 3; axis++)
		c[axis] = lt2_cell_of(p[axis], axis);
	entry = lt2_entry((struct lt2_lights *)lights, c, &row, &texel);
	if (entry[0] != lt2_key(c))
		return 0;
	count = (int)entry[1];
	for (k = 0; k < count && k < most; k++)
		slots[k] = (int)lights->lists[entry[2] + (uint32_t)k];
	return count;
}
