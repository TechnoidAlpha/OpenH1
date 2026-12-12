/*
LT2_LIGHTS_TEST.C

lt2, lane D's core (xgpu_vulkan_lt2_lights_grid.c) without Vulkan or a GPU
(tools/test_lt2_lights.py): the lights classified (suns, still, changing),
the grid's lists against a brute-force reach, no cap (every light listed,
strongest first; more lights than the first slots and lists hold), the incremental rule
(a moved light's cells made again, the rest kept, the uploads of what
changed), the window's move, the still set's changes for the bake, a map's
forgetting.
*/

#include "../xgpu_vulkan_lt2_lights_grid.h"
#include "../lt/scene_records.glsl"
#include "../../game/lt_lights_inputs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
	do \
	{ \
		if (!(condition)) \
		{ \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static struct lt2_lights lights;
#define TEST_MANY 1200
static struct xgpu_stream_lt_light list[TEST_MANY + 8];
static uint32_t bits[TEST_MANY + 8];
#define LISTED_MOST 2048
static float position[128][4], color[128][4], cone[128][4];

static int found(void *context, uint32_t texture)
{
	(void)context;
	return texture != 99u;
}

static struct xgpu_stream_lt_light *record(int index, int kind, float x, float y, float z, float range)
{
	struct xgpu_stream_lt_light *light = &list[index];

	memset(light, 0, sizeof(*light));
	light->id[0] = 1000u + (uint32_t)index;
	light->id[1] = 7u;
	light->kind = (uint32_t)kind;
	light->object = 0xffffffffu;
	light->gel_slot = -1;
	light->position[0] = light->emitter[0] = x;
	light->position[1] = light->emitter[1] = y;
	light->position[2] = light->emitter[2] = z;
	light->range = range;
	light->forward[2] = -1.0f;
	light->up[0] = 1.0f;
	light->left[1] = 1.0f;
	light->cone_inner = light->cone_outer = -1.0f;
	light->power[0] = light->power[1] = light->power[2] = 1.0f;
	return light;
}

/* whether the still set holds an id */
static int still_has(const uint32_t id[2])
{
	int index;

	for (index = 0; index < lights.still_count; index++)
		if (lights.still_ids[index][0] == id[0] && lights.still_ids[index][1] == id[1])
			return 1;
	return 0;
}

/* the block's row of a record (its place and 1 / range) */
static void row_of(int row, const struct xgpu_stream_lt_light *light)
{
	memcpy(position[row], light->position, sizeof(float) * 3);
	position[row][3] = 1.0f / light->range;
	color[row][0] = color[row][1] = color[row][2] = 1.0f;
	color[row][3] = 0.0f;
	memset(cone[row], 0, sizeof(cone[row]));
	cone[row][2] = -1.0f;
}

static void input_make(struct lt2_lights_input *input, int listed, int rows, uint32_t frame)
{
	memset(input, 0, sizeof(*input));
	input->list = list;
	input->listed = listed;
	input->bits = bits;
	input->list_frame = frame;
	input->rows = rows;
	input->position = (const float (*)[4])position;
	input->color = (const float (*)[4])color;
	input->cone = (const float (*)[4])cone;
	input->gel_found = found;
}

/* the slots that reach p by brute force: every changing slot whose sphere
(its reach) holds p */
static int brute(const float p[3], int *slots)
{
	int slot, count = 0;

	for (slot = 0; slot < lights.top; slot++)
	{
		const float (*t)[4] = lights.rows[lights.changing_row + slot];
		float dx = p[0] - t[0][0], dy = p[1] - t[0][1], dz = p[2] - t[0][2];

		if (!lights.slots[slot].used)
			continue;
		float d2 = dx * dx + dy * dy + dz * dz, along = dx * t[2][0] + dy * t[2][1] + dz * t[2][2];
		int shape = (int)t[2][3];

		if (d2 >= t[0][3] * t[0][3])
			continue;
		/* (a spot's points in its cone, a panel's before its face) */
		if (shape == LT2_SHAPE_SPOT && !(along > 0.0f && along * along > (t[1][3] > 0.0f ? t[1][3] * t[1][3] : 0.0f) * d2))
			continue;
		if (shape == LT2_SHAPE_PANEL && !(along > 0.0f))
			continue;
		slots[count++] = slot;
	}
	return count;
}

static int contains(const int *slots, int count, int slot)
{
	int k;

	for (k = 0; k < count; k++)
		if (slots[k] == slot)
			return 1;
	return 0;
}

/* every point of a lattice about the camera: each light that reaches it is in
its cell's list */
static void check_reach(const char *what)
{
	float p[3];
	static int listed[LISTED_MOST], reach[LISTED_MOST];
	int missing = 0;

	for (p[0] = -40.0f; p[0] <= 40.0f; p[0] += 1.37f)
		for (p[1] = -40.0f; p[1] <= 40.0f; p[1] += 1.37f)
			for (p[2] = -12.0f; p[2] <= 12.0f; p[2] += 1.37f)
			{
				int count = lt2_lights_at(&lights, p, listed, LISTED_MOST), k, wanted = brute(p, reach);

				for (k = 0; k < wanted; k++)
					missing += !contains(listed, count, reach[k]);
			}
	if (missing)
		printf("%s: %d lights missing from their points' lists\n", what, missing);
	CHECK(missing == 0);
}

/* The two lamps around b30's south-gate panel are instances of the same generic
light. Exercise the guest's actual record builder and both Vulkan source tables. */
static void gate_fixtures(void)
{
	struct lt_inputs game = { 0 };
	struct lt_input_light placed[3] = { 0 };
	struct lt2_lights_input input;
	const float expected[3] = { 0.12238134f, 0.12654023f, 0.07406721f };
	const float tag = 0.03183099f; /* 0.1 white / pi */
	int i, channel, mode;

	game.light_count = 3;
	for (i = 0; i < 3; i++)
	{
		struct lt_input_light *p = &placed[i];
		p->key[0] = 30u + (unsigned)i;
		p->key[1] = ((unsigned)XGPU_LT_LIGHT_SOURCE_FIXTURE << 24) | (1u << 8);
		p->position[0] = 13.1383f;
		p->position[1] = i == 0 ? -22.8815f : i == 1 ? -21.0643f : -12.0f;
		p->position[2] = 11.0f;
		p->axis[0] = 1.0f;
		p->radius = sqrtf(tag / 0.0005f);
		p->color[0] = p->color[1] = p->color[2] = powf(tag, 1.0f / 2.2f);
		if (i < 2)
		{
			p->fixture.color[0] = 196.0f / 255.0f;
			p->fixture.color[1] = 199.0f / 255.0f;
			p->fixture.color[2] = 156.0f / 255.0f;
			p->fixture.intensity = 0.5f;
		}
	}
	CHECK(lt_lights_build_list(&game, placed, list, 3) == 3);
	lt2_lights_reset(&lights);
	for (i = 0; i < 3; i++)
	{
		CHECK(((list[i].flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT) != 0) == (i < 2));
		for (channel = 0; channel < 3; channel++)
			CHECK(fabsf(list[i].power[channel] - tag) < 1e-6f);
		bits[i] = SCENE_LIGHT_NEW;
		row_of(i, &list[i]);
	}
	input_make(&input, 3, 3, 1);
	for (mode = 0; mode < 3; mode++)
	{
		input.path_traced = mode == 1;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == 3 && lights.changing == 3);
		for (i = 0; i < 3; i++)
		{
			int placed_power = input.path_traced && i < 2;
			float reach = placed_power ? 15.9085f : placed[i].radius;
			CHECK(fabsf(lights.rows[LT2_LIGHT_ROW_STILL + i][0][3] - reach) < 1e-4f);
			for (channel = 0; channel < 3; channel++)
			{
				float value = placed_power ? expected[channel] : tag;
				CHECK(fabsf(lights.rows[LT2_LIGHT_ROW_STILL + i][1][channel] - value) < 1e-6f);
				CHECK(fabsf(lights.rows[lights.changing_row + i][1][channel] - value) < 1e-6f);
			}
		}
	}
	lt2_lights_free(&lights);
}

static void changing_proposals(void)
{
	struct lt2_lights_input input;
	struct lt2_lights_words uploads[4];
	const uint32_t *entry = lights.grid[0][0], *slots, *cdf;
	uint32_t before = 0, mass[4] = { 0 }, first_mass, order[4];
	int i;

	lt2_lights_reset(&lights);
	for (i = 0; i < 4; i++)
	{
		struct xgpu_stream_lt_light *light = record(i, XGPU_LT_LIGHT_POINT, 0.5f + i * 0.5f, 1, 1, 8);
		light->power[0] = light->power[1] = light->power[2] = (float)(1 << i);
		bits[i] = SCENE_LIGHT_NEW;
		row_of(i, light);
	}
	list[3].flags = XGPU_LT_LIGHT_FLASHLIGHT;
	input_make(&input, 4, 4, 1);
	lt2_lights_frame(&lights, &input);
	input.path_traced = 1;
	lt2_lights_frame(&lights, &input);
	CHECK(entry[1] == 4 && entry[3] >= 9);
	if (entry[1] != 4 || entry[3] < 9)
		goto done;
	slots = lights.lists + entry[2];
	cdf = slots + 4;
	memcpy(order, slots, sizeof(order));
	for (i = 0; i < 4; i++)
	{
		mass[i] = cdf[i] - before;
		before = cdf[i];
	}
	CHECK(cdf[4] == slots[0] && lights.slots[slots[0]].id[0] == list[3].id[0]);
	CHECK(mass[0] == 0 && mass[1] > mass[2] && mass[2] > mass[3] && mass[3] > 0);
	CHECK(before == (1u << 31));
	first_mass = mass[1];
	(void)lt2_lights_list_regions(&lights, uploads, 4);
	lights.lists_grown = 0;
	/* Only the brightest sampled light changes power; it keeps its slot
	and rank. The uploaded probabilities must track the new power. */
	list[2].power[0] = list[2].power[1] = list[2].power[2] = 6.0f;
	lt2_lights_frame(&lights, &input);
	slots = lights.lists + entry[2];
	cdf = slots + 4;
	CHECK(!memcmp(order, slots, sizeof(order)));
	CHECK(cdf[0] == 0 && cdf[1] > first_mass && cdf[3] == (1u << 31));
	CHECK(lt2_lights_list_regions(&lights, uploads, 4) > 0);
done:
	lt2_lights_free(&lights);
}

/* PT mode lifts the 128-row classic dynamic-light block cap and bins distant
open-valley lights (e.g. x = 180 wu) into the expanded 128x128x64 grid. */
static void pt_beyond_classic_cap(void)
{
	struct lt2_lights_input input;
	static int slots[LISTED_MOST];
	float p[3] = { 180.0f, 0.0f, 1.0f };
	int i, count;

	lt2_lights_reset(&lights);
	for (i = 0; i < 160; i++)
	{
		float x = i < 128 ? 2.0f + 0.5f * (float)i :
			i < 159 ? -10.0f - 0.5f * (float)(i - 128) : 180.0f;
		float range = i == 159 ? 12.0f : 8.0f;
		struct xgpu_stream_lt_light *light = record(i, XGPU_LT_LIGHT_POINT, x, 0.0f, 1.0f, range);

		light->id[0] = 90000u + (uint32_t)i;
		light->id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_GAME << 24;
		light->power[0] = light->power[1] = light->power[2] = i == 159 ? 5.0f : 1.0f;
		bits[i] = SCENE_LIGHT_NEW;
		if (i < 128)
			row_of(i, light);
	}
	/* Classic (non-PT) still respects the 128-row block cap */
	input_make(&input, 160, 128, 70);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 128);
	CHECK(lt2_lights_at(&lights, p, slots, LISTED_MOST) == 0);

	/* PT ingests all 160 lights and bins the x = 180 wu light into the 128x128x64 grid */
	input_make(&input, 160, 128, 71);
	input.path_traced = 1;
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 160);
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count == 1 && lights.slots[slots[0]].id[0] == list[159].id[0]);

	/* skip_grid + rebuild_cpu fallback round-trip */
	input.skip_grid = 1;
	list[159].position[0] = list[159].emitter[0] = 184.0f;
	lt2_lights_frame(&lights, &input);
	CHECK(lights.grid_dirty == 1 && lights.cells_made == 0);
	lt2_lights_rebuild_cpu(&lights);
	p[0] = 184.0f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count == 1 && lights.slots[slots[0]].id[0] == list[159].id[0]);

	lt2_lights_free(&lights);
}

static void check_light_inputs(void)
{
	struct lt_falloff_cache cache = { 0 };
	struct lt_inputs input = { 0 };
	float white[4] = { 1, 1, 1, 0 };
	float first;

	CHECK(lt2_grid_luminance(white, LT2_LIGHT_FLASHLIGHT) == 4.0f);
	CHECK(lt2_grid_luminance(white, LT2_LIGHT_HEADLIGHT) == 16.0f);
	CHECK(lt2_grid_luminance(white, LT2_LIGHT_GLOWING) == 4.5f);
	CHECK(lt2_grid_luminance(white, LT2_LIGHT_GLOWING | LT2_LIGHT_PROJECTILE) == 1.0f);
	input.has_falloff = 1;
	input.falloff[15] = 1.0f;
	lt_lights_build_cached(&input, NULL, list, 0, &cache);
	first = cache.energy;
	CHECK(cache.valid && first > 0.0f);
	lt_lights_build_cached(&input, NULL, list, 0, &cache);
	CHECK(cache.energy == first);
	input.falloff[15] = 0.5f;
	lt_lights_build_cached(&input, NULL, list, 0, &cache);
	CHECK(cache.energy > 0.0f && cache.energy < first);
}

int main(void)
{
	struct lt2_lights_input input;
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	static int slots[LISTED_MOST];
	int count, k, index;
	float p[3];

	check_light_inputs();
	lt2_lights_reset(&lights);

	/* a sun, a sky dome (no light: the sky map's), a still light, two changing ones */
	record(0, XGPU_LT_LIGHT_DIRECTIONAL, 0, 0, 0, 0)->flags = XGPU_LT_LIGHT_LIGHTMAP_DIRECT | XGPU_LT_LIGHT_REAL_SKY;
	list[0].forward[2] = 1.0f;
	list[0].angular_diameter = 0.01f;
	record(1, XGPU_LT_LIGHT_DIRECTIONAL, 0, 0, 0, 0)->flags = XGPU_LT_LIGHT_LIGHTMAP_DIRECT | XGPU_LT_LIGHT_REAL_SKY |
		XGPU_LT_LIGHT_SKY_DOME;
	record(2, XGPU_LT_LIGHT_POINT, 10, 10, 0, 5)->flags = XGPU_LT_LIGHT_STILL;
	bits[2] = SCENE_LIGHT_NEW | SCENE_LIGHT_STILL;
	record(3, XGPU_LT_LIGHT_POINT, 1, 2, 0.5f, 6);
	bits[3] = SCENE_LIGHT_NEW;
	record(4, XGPU_LT_LIGHT_SPOT, -5, 0, 2, 8)->cone_outer = 0.7f;
	list[4].cone_inner = 0.9f;
	bits[4] = SCENE_LIGHT_NEW;
	bits[0] = bits[1] = SCENE_LIGHT_NEW | SCENE_LIGHT_STILL;
	row_of(0, &list[2]);
	row_of(1, &list[3]);
	row_of(2, &list[4]);
	input_make(&input, 5, 3, 1);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.suns == 1);
	CHECK(lights.rows[0][2][3] == (float)LT2_SHAPE_SUN && lights.rows[0][0][2] == 1.0f);
	/* (the sun's disk: its half angle's cosine) */
	CHECK(fabsf(lights.rows[0][1][3] - cosf(0.005f)) < 1.0e-6f);
	CHECK(lights.still_count == 1 && lights.still_ids[0][0] == 1002u);
	CHECK(lights.changing == 2);
	/* (the still light's box and the suns' every place, for the bake) */
	CHECK(lights.changed_count == 2);
	/* the spot's power and cone as the record's */
	CHECK(lights.rows[lights.changing_row + 1][2][3] == (float)LT2_SHAPE_SPOT);
	CHECK(lights.rows[lights.changing_row + 1][1][3] == 0.7f && lights.rows[lights.changing_row + 1][3][3] == 0.9f);
	/* the point light's own cell lists it; the still one's does not (the bake's) */
	p[0] = 1.0f;
	p[1] = 2.0f;
	p[2] = 0.5f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count >= 1 && contains(slots, count, 0));
	p[0] = 10.0f;
	p[1] = 10.0f;
	p[2] = 0.0f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(!contains(slots, count, 2) && count <= 2);
	/* the spot points down (-z): a cell far above its apex is outside its cone */
	p[0] = -5.0f;
	p[1] = 0.0f;
	p[2] = 9.5f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(!contains(slots, count, 1));
	p[2] = -4.0f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(contains(slots, count, 1));
	check_reach("first frame");
	/* the first upload: the whole grid */
	count = lt2_lights_regions(&lights, regions, LT2_REGIONS_MOST);
	CHECK(count == 1 && regions[0].height == LT2_GRID_HEIGHT);

	/* the same lights again: nothing made, nothing uploaded */
	for (index = 0; index < 5; index++)
		bits[index] &= ~SCENE_LIGHT_NEW;
	input_make(&input, 5, 3, 2);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.cells_made == 0);
	CHECK(lt2_lights_regions(&lights, regions, LT2_REGIONS_MOST) == 0);
	CHECK(lights.changed_count == 0);

	/* the point light moves: its old and new cells made, it keeps its slot */
	list[3].position[0] = list[3].emitter[0] = 9.0f;
	bits[3] = SCENE_LIGHT_PLACE;
	row_of(1, &list[3]);
	input_make(&input, 5, 3, 3);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.cells_made > 0 && lights.slots[0].used && lights.rows[lights.changing_row][0][0] == 9.0f);
	count = lt2_lights_regions(&lights, regions, LT2_REGIONS_MOST);
	CHECK(count > 0);
	for (k = 0; k < count; k++)
		CHECK(regions[k].y + regions[k].height <= LT2_GRID_ROWS && regions[k].x + regions[k].width <= LT2_GRID_WIDTH);
	p[0] = -3.0f;
	p[1] = 2.0f;
	p[2] = 0.5f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(!contains(slots, count, 0));
	check_reach("a light moved");

	/* the still light demoted: out of the still set, a changing light, its box a change */
	bits[2] = SCENE_LIGHT_DEMOTED | SCENE_LIGHT_POWER;
	bits[3] = 0;
	input_make(&input, 5, 3, 4);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.still_count == 0);
	CHECK(lights.changing == 3);
	CHECK(lights.changed_count == 1);
	CHECK(lights.changed[0][0][0] < 10.0f && lights.changed[0][1][0] > 10.0f);
	p[0] = 10.0f;
	p[1] = 10.0f;
	p[2] = 0.0f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count >= 1);
	check_reach("a light demoted");

	/* many lights in one place: every one listed, strongest first */
	for (index = 0; index < 70; index++)
	{
		record(5 + index, XGPU_LT_LIGHT_POINT, 20.0f + 0.01f * (float)index, -20.0f, 0.0f, 3.0f);
		list[5 + index].power[0] = list[5 + index].power[1] = list[5 + index].power[2] = 1.0f + (float)index;
		bits[5 + index] = SCENE_LIGHT_NEW;
		row_of(3 + index, &list[5 + index]);
	}
	input_make(&input, 75, 73, 5);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.longest == 70);
	p[0] = 20.0f;
	p[1] = -20.0f;
	p[2] = 0.0f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count == 70);
	for (k = 1; k < count; k++)
	{
		const float *a = lights.rows[lights.changing_row + slots[k - 1]][1];
		const float *b = lights.rows[lights.changing_row + slots[k]][1];

		CHECK(a[0] >= b[0]);
	}

	/* lights gone: their slots freed, their cells emptied */
	input_make(&input, 5, 3, 6);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 3);
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count == 0);
	check_reach("lights gone");

	/* the camera far away: the window moves; a light there listed, those
	left behind read as none */
	record(5, XGPU_LT_LIGHT_POINT, 600.0f, 0.0f, 0.0f, 4.0f);
	bits[5] = SCENE_LIGHT_NEW;
	row_of(3, &list[5]);
	input_make(&input, 6, 4, 7);
	input.camera[0] = 600.0f;
	lt2_lights_frame(&lights, &input);
	p[0] = 601.0f;
	p[1] = 0.0f;
	p[2] = 0.0f;
	count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
	CHECK(count == 1);
	p[0] = 1.0f;
	p[1] = 2.0f;
	p[2] = 0.5f;
	CHECK(lt2_lights_at(&lights, p, slots, LISTED_MOST) == 0);

	/* back: the old lights' cells made again */
	input_make(&input, 6, 4, 8);
	lt2_lights_frame(&lights, &input);
	check_reach("the window back");

	/* a map's change: a fresh list at a cut, a still light again: the set
	starts over, the old ones' boxes changes */
	record(2, XGPU_LT_LIGHT_POINT, 10, 10, 0, 5)->flags = XGPU_LT_LIGHT_STILL;
	bits[2] = SCENE_LIGHT_NEW | SCENE_LIGHT_STILL;
	record(3, XGPU_LT_LIGHT_POINT, 30, 30, 0, 5)->flags = XGPU_LT_LIGHT_STILL;
	list[3].id[0] = 5000u;
	bits[3] = SCENE_LIGHT_NEW | SCENE_LIGHT_STILL;
	input_make(&input, 4, 0, 9);
	lt2_lights_frame(&lights, &input);
	/* (light 2 was seen demoted: classed still again, the map was let go of) */
	CHECK(lights.still_count == 2);
	lt2_lights_forget(&lights);
	CHECK(lights.still_count == 0);
	/* (the forgetting's boxes kept for the next frame) */
	input_make(&input, 0, 0, 9);
	input.list = NULL;
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changed_count == 2);
	input_make(&input, 0, 0, 9);
	input.list = NULL;
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changed_count == 0);

	/* a gel cube not found yet: the light waits, dark */
	record(0, XGPU_LT_LIGHT_SPOT, 0, 0, 0, 5)->gel_slot = XGPU_LT_GEL_TEXTURE + 99;
	list[0].gel_width = 0.5f;
	bits[0] = SCENE_LIGHT_NEW;
	row_of(0, &list[0]);
	input_make(&input, 1, 1, 10);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 0);
	list[0].gel_slot = XGPU_LT_GEL_TEXTURE + 5;
	input_make(&input, 1, 1, 11);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 1 && lights.rows[lights.changing_row][3][1] == 6.0f);

	/* the view's flashlight: its lamp ahead on the barrel, its gel from behind
	the eye; the weapon's points behind the lamp still listed (lt2_light_centre) */
	record(0, XGPU_LT_LIGHT_SPOT, 0, 0, 0, 20)->flags = XGPU_LT_LIGHT_FLASHLIGHT;
	list[0].forward[0] = 1.0f;
	list[0].forward[2] = 0.0f;
	list[0].up[0] = 0.0f;
	list[0].up[2] = 1.0f;
	list[0].cone_outer = 0.8f;
	list[0].cone_inner = 0.9f;
	list[0].gel_slot = 0;
	list[0].gel_width = 0.6f;
	list[0].position[0] = -0.3f;
	list[0].emitter[0] = 9.0f;
	list[0].id[0] = 77u;
	bits[0] = SCENE_LIGHT_NEW;
	row_of(0, &list[0]);
	input_make(&input, 1, 1, 12);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 1 && lights.rows[lights.changing_row][3][1] == -1.0f);
	p[0] = 1.0f;
	p[1] = 0.0f;
	p[2] = -0.5f;
	CHECK(lt2_lights_at(&lights, p, slots, LISTED_MOST) == 1);

	/* the objects' glows: two triangles of one object (a needler's crystals) one
	point light at their middle, its power L A / (4 pi) each, its owner the
	object's; another object's too; their slots kept from frame to frame */
	{
		static struct lt2_lamp_in lamps[3];
		float area = 0.5f, power;
		int found = -1;

		memset(lamps, 0, sizeof(lamps));
		for (index = 0; index < 3; index++)
		{
			float x = index == 2 ? 30.0f : (float)index;
			float corners[9] = { x, 0, 1, x + 1, 0, 1, x, 1, 1 };

			memcpy(lamps[index].corners, corners, sizeof(corners));
			lamps[index].radiance[0] = lamps[index].radiance[1] = lamps[index].radiance[2] = 2.0f;
			lamps[index].owner = index == 2 ? 9u : 4u;
		}
		input_make(&input, 0, 0, 13);
		input.list = NULL;
		input.lamps = lamps;
		input.lamp_count = 3;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == 2);
		for (index = 0; index < lights.top; index++)
			if (lights.slots[index].used && lights.slots[index].id[0] == 4u)
				found = index;
		CHECK(found >= 0);
		if (found >= 0)
		{
			const float (*t)[4] = lights.rows[lights.changing_row + found];

			power = 2.0f * 2.0f * area * 0.25f / 3.14159265f;
			CHECK(fabsf(t[1][0] - power) < 1.0e-5f);
			CHECK(fabsf(t[0][0] - 1.0f) < 0.2f && t[0][2] == 1.0f);
			CHECK(t[6][3] == 4.0f && t[5][3] == 4.0f);
			CHECK(fabsf(t[0][3] - sqrtf(power / LT2_LAMP_LEAST)) < 1.0e-3f);
		}
		/* (the next frame, moved: the same slot) */
		for (index = 0; index < 2; index++)
			lamps[index].corners[2] = lamps[index].corners[5] = lamps[index].corners[8] = 2.0f;
		lt2_lights_frame(&lights, &input);
		CHECK(found >= 0 && lights.slots[found].used && lights.slots[found].id[0] == 4u &&
			lights.rows[lights.changing_row + found][0][2] == 2.0f);
		/* (lamps on no object, particles' sprites: no light, not one at
		their middle) */
		lamps[0].owner = lamps[1].owner = 0u;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == 1);
		for (index = 0; index < lights.top; index++)
			CHECK(!lights.slots[index].used || lights.slots[index].id[0] != 0u);
		lamps[0].owner = lamps[1].owner = 4u;
	}

	/* the objects' glows summed on the GPU (lt/lt2_lights_glow.comp): one
	object's summary a light at its middle with its power, merged with its
	triangles given as lamps (the same owner: one light); the strongest said */
	{
		static struct lt2_glow_in glows[2];
		int found = -1;

		memset(glows, 0, sizeof(glows));
		/* (instances not known: one light its owner's, its lamps with it) */
		glows[0].instance = glows[1].instance = 0xffffffffu;
		glows[0].owner = 4u;
		glows[0].power[0] = glows[0].power[1] = glows[0].power[2] = 0.5f;
		glows[0].middle[0] = 3.0f;
		glows[0].middle[1] = 0.0f;
		glows[0].middle[2] = 2.0f;
		glows[0].weight = 1.0e-9f;
		glows[0].area = 0.25f;
		/* (no light: no weight) */
		glows[1].owner = 11u;
		glows[1].power[0] = 1.0f;
		glows[1].area = 1.0f;
		input.glows = glows;
		input.glow_count = 2;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == 2 && lights.lamps_taken == 2);
		for (index = 0; index < lights.top; index++)
			if (lights.slots[index].used && lights.slots[index].id[0] == 4u)
				found = index;
		CHECK(found >= 0);
		if (found >= 0)
		{
			const float (*t)[4] = lights.rows[lights.changing_row + found];
			float power = 0.5f + 2.0f * 2.0f * 0.5f * 0.25f / 3.14159265f;

			CHECK(fabsf(t[1][0] - power) < 1.0e-5f);
			CHECK(fabsf(lights.lamps_strongest - power) < 1.0e-4f);
		}
		/* (the summaries alone, no lamps) */
		input.lamps = NULL;
		input.lamp_count = 0;
		glows[0].weight = 1.0f;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == 1 && lights.lamps_taken == 1);
		CHECK(found >= 0 && lights.slots[found].used && lights.slots[found].id[0] == 4u &&
			fabsf(lights.rows[lights.changing_row + found][0][0] - 3.0f) < 1.0e-5f &&
			fabsf(lights.rows[lights.changing_row + found][1][0] - 0.5f) < 1.0e-6f);
		/* (its emitter, not its owner, is what its rays pass and it leaves
		unlit: a held weapon's owner is its holder's, whose body must take
		its light and cast its shadow; a vehicle's legs about its glowing
		ring are its owner's too) */
		glows[0].instance = 7u;
		lt2_lights_frame(&lights, &input);
		found = -1;
		for (index = 0; index < lights.top; index++)
			if (lights.slots[index].used && lights.slots[index].id[0] == 4u)
				found = index;
		CHECK(found >= 0);
		if (found >= 0)
		{
			const float (*t)[4] = lights.rows[lights.changing_row + found];
			uint32_t flags;

			memcpy(&flags, &t[4][3], sizeof(flags));
			CHECK((flags & LT2_LIGHT_INSTANCES) && !(flags & LT2_LIGHT_PROJECTILE));
			CHECK(t[5][3] == 8.0f && t[6][3] == 0.0f);
		}
		/* (two emitters of one owner, two lights: each passes its own
		alone; one no ray meets names none) */
		glows[1] = glows[0];
		glows[1].instance = LT2_GLOW_UNMET;
		glows[1].mesh = 3u;
		input.glow_count = 2;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.lamps_taken == 2);
		{
			int named = 0, none = 0;

			for (index = 0; index < lights.top; index++)
			{
				const float (*t)[4] = lights.rows[lights.changing_row + index];

				if (!lights.slots[index].used || lights.slots[index].id[0] != 4u)
					continue;
				named += t[5][3] == 8.0f;
				none += t[5][3] == 0.0f;
			}
			CHECK(named == 1 && none == 1);
		}
		/* (lightmapped placements, owner 0 as the structure's: each with its
		instance a light apart, one mesh's two placements two lights; owner
		0 with no instance, no object's, none) */
		glows[0].owner = glows[1].owner = 0u;
		glows[0].instance = 20u;
		glows[1].instance = 21u;
		glows[1].mesh = glows[0].mesh;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.lamps_taken == 2);
		glows[1].instance = LT2_GLOW_UNMET;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.lamps_taken == 1);
	}

	/* a fixture's light the lightmap holds (its id's source FIXTURE), not
	classed still: in the still set for the bake, and a changing light too;
	seen to change power, let go of for the map */
	lt2_lights_reset(&lights);
	record(0, XGPU_LT_LIGHT_SPOT, 2, 3, 4, 6)->id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_FIXTURE << 24 | 1u;
	list[0].cone_inner = 0.9f;
	list[0].cone_outer = 0.5f;
	bits[0] = SCENE_LIGHT_NEW;
	row_of(0, &list[0]);
	input_make(&input, 1, 1, 20);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.still_count == 1 && lights.still_ids[0][0] == 1000u);
	CHECK(lights.changing == 1);
	bits[0] = SCENE_LIGHT_POWER;
	input_make(&input, 1, 1, 21);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.still_count == 0 && lights.changing == 1);
	bits[0] = 0;
	input_make(&input, 1, 1, 22);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.still_count == 0);

	/* the BSP's still set (the stream's, lt_lights.c's still survey): every
	still light from the set whatever the list has, none before the set is
	whole (the bake waits); a light of the list seen to change let go of; a
	still light listed but not in the set (its gel not there) a changing
	light; another set: what came taken, what went let go of */
	{
		static struct xgpu_stream_lt_light set[4];
		uint32_t list_id_2002[2];
		int k;

		lt2_lights_reset(&lights);
		for (k = 0; k < 4; k++)
		{
			set[k] = *record(k, XGPU_LT_LIGHT_POINT, (float)(10 * k), 0, 2, 5);
			set[k].id[0] = 2000u + (uint32_t)k;
			set[k].flags = XGPU_LT_LIGHT_STILL;
		}
		/* (a fixture's light the lightmap holds, not classed still) */
		set[3].flags = 0;
		set[3].id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_FIXTURE << 24 | 1u;
		/* (the set not whole yet: none taken, the bake waits) */
		record(0, XGPU_LT_LIGHT_POINT, 0, 0, 2, 5)->id[0] = 2000u;
		list[0].flags = XGPU_LT_LIGHT_STILL;
		bits[0] = SCENE_LIGHT_NEW | SCENE_LIGHT_STILL;
		row_of(0, &list[0]);
		input_make(&input, 1, 1, 30);
		input.still_set_sent = 1;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == 0 && lights.still_waiting > 0);
		CHECK(lights.changing == 1);
		/* (whole: all four, the one in view no changing light) */
		input_make(&input, 1, 1, 31);
		input.still_set_sent = 1;
		input.still_set = set;
		input.still_set_count = 4;
		input.still_set_version = 1;
		bits[0] = SCENE_LIGHT_STILL;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == 4 && lights.still_waiting == 0);
		CHECK(lights.changing == 0);
		/* (the same set again, the list empty: kept) */
		input_make(&input, 0, 0, 32);
		input.still_set_sent = 1;
		input.still_set = set;
		input.still_set_count = 4;
		input.still_set_version = 1;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == 4);
		/* (the light in view seen to change: let go of for the map, a
		changing light) */
		bits[0] = SCENE_LIGHT_DEMOTED | SCENE_LIGHT_POWER;
		list[0].power[0] = 2.0f;
		input_make(&input, 1, 1, 33);
		input.still_set_sent = 1;
		input.still_set = set;
		input.still_set_count = 4;
		input.still_set_version = 1;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == 3 && !still_has(set[0].id));
		CHECK(lights.changing == 1);
		/* (another set, set[2]'s object gone and a light come: the gone one
		let go of, the new one taken; the demoted kept out) */
		list_id_2002[0] = set[2].id[0];
		list_id_2002[1] = set[2].id[1];
		set[2] = set[3];
		set[3] = *record(5, XGPU_LT_LIGHT_POINT, 50, 0, 2, 5);
		set[3].id[0] = 2009u;
		set[3].flags = XGPU_LT_LIGHT_STILL;
		input_make(&input, 0, 0, 34);
		input.still_set_sent = 1;
		input.still_set = set;
		input.still_set_count = 4;
		input.still_set_version = 2;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == 3 && !still_has(set[0].id) && still_has(set[3].id) && !still_has(list_id_2002));
	}

	/* an effect's glow (lt_lights.c's lt_glows_append): a list record the game
	draws no row of, a changing light as its record says, a glowing sphere;
	its slot kept while its power changes; gone with its record. A record of
	the game's source with no row is still no light */
	{
		struct lt2_lights_input input;
		struct xgpu_stream_lt_light *glow = record(0, XGPU_LT_LIGHT_POINT, 5, 5, 1, 12), *other;
		int found = -1, changing;

		glow->id[0] = 0x00120034u;
		glow->id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_EFFECT << 24;
		glow->flags = XGPU_LT_LIGHT_GLOWING_EMITTER;
		glow->emitter_radius = 0.75f;
		glow->power[0] = 2.0f;
		other = record(1, XGPU_LT_LIGHT_POINT, -5, 5, 1, 12);
		(void)other;
		input_make(&input, 0, 0, 40);
		lt2_lights_frame(&lights, &input);
		changing = lights.changing;
		input_make(&input, 2, 0, 41);
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == changing + 1);
		for (index = 0; index < lights.top; index++)
			if (lights.slots[index].used && lights.slots[index].id[0] == glow->id[0] &&
				lights.slots[index].id[1] == glow->id[1])
				found = index;
		CHECK(found >= 0);
		if (found >= 0)
		{
			const float (*t)[4] = lights.rows[lights.changing_row + found];
			uint32_t flags;

			memcpy(&flags, &t[4][3], sizeof(flags));
			CHECK(t[0][0] == 5.0f && t[0][3] == 12.0f && t[1][0] == 2.0f && t[3][0] == 0.75f);
			CHECK((flags & LT2_LIGHT_GLOWING) != 0 && t[7][2] == 0.0f);
			glow->power[0] = 1.0f;
			input_make(&input, 2, 0, 42);
			lt2_lights_frame(&lights, &input);
			CHECK(lights.slots[found].used && lights.slots[found].id[0] == glow->id[0] &&
				lights.rows[lights.changing_row + found][1][0] == 1.0f);
		}
		input_make(&input, 0, 0, 43);
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == changing);
	}

	/* the view's flashlight lit through its gel cube itself where the scene
	has it (its rings whole), its cookie while the cube is not there yet */
	{
		int k, cookie = 0, cube = 0;

		record(0, XGPU_LT_LIGHT_SPOT, 0, 0, 0, 20)->flags = XGPU_LT_LIGHT_FLASHLIGHT;
		list[0].cone_outer = 0.8f;
		list[0].cone_inner = 0.9f;
		list[0].gel_slot = XGPU_LT_GEL_TEXTURE + 99;
		list[0].gel_width = 0.6f;
		list[0].id[0] = 78u;
		bits[0] = SCENE_LIGHT_NEW;
		row_of(0, &list[0]);
		input_make(&input, 1, 1, 35);
		lt2_lights_frame(&lights, &input);
		for (k = 0; k < (int)lights.changing; k++)
			cookie |= lights.rows[lights.changing_row + k][3][1] == -1.0f;
		CHECK(cookie);
		list[0].gel_slot = XGPU_LT_GEL_TEXTURE + 6;
		input_make(&input, 1, 1, 36);
		lt2_lights_frame(&lights, &input);
		for (k = 0; k < (int)lights.changing; k++)
			cube |= lights.rows[lights.changing_row + k][3][1] > 0.0f;
		CHECK(cube);
	}

	/* far more lights than the first slots (LT2_LIGHTS_FIRST) and the first
	lists' buffer hold, all in reach of one place: every one has a slot and
	is listed there, strongest first; the buffer grew; then all gone, their
	rooms let go of and reused */
	{
		struct lt2_lights_input input;
		struct lt2_lights_words runs[64];
		uint32_t top;
		int k, sorted = 1;

		lt2_lights_reset(&lights);
		for (index = 0; index < TEST_MANY; index++)
		{
			struct xgpu_stream_lt_light *many = record(index, XGPU_LT_LIGHT_POINT, 0.003f * (float)index, 1.0f,
				0.5f, 12.0f);

			many->id[0] = 50000u + (uint32_t)index;
			many->id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_EFFECT << 24;
			many->power[0] = many->power[1] = many->power[2] = 1.0f + (float)(index % 37);
			bits[index] = SCENE_LIGHT_NEW;
		}
		input_make(&input, TEST_MANY, 0, 50);
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == TEST_MANY && lights.top == TEST_MANY);
		CHECK(lights.slot_capacity >= TEST_MANY && lights.rows_capacity >= lights.changing_row + TEST_MANY);
		CHECK(lights.longest == TEST_MANY && lights.peak_longest == TEST_MANY);
		CHECK(lights.lists_grown && lights.lists_capacity > LT2_LISTS_FIRST);
		p[0] = 1.0f;
		p[1] = 1.0f;
		p[2] = 0.5f;
		count = lt2_lights_at(&lights, p, slots, LISTED_MOST);
		CHECK(count == TEST_MANY);
		for (k = 1; k < count && k < LISTED_MOST; k++)
			sorted &= lights.rows[lights.changing_row + slots[k - 1]][1][0] >=
				lights.rows[lights.changing_row + slots[k]][1][0];
		CHECK(sorted);
		check_reach("many lights");
		count = lt2_lights_list_regions(&lights, runs, 64);
		CHECK(count >= 1 && runs[count - 1].first + runs[count - 1].count <= lights.lists_top);
		lights.lists_grown = 0;
		top = lights.lists_top;
		/* (the same again: nothing written) */
		for (index = 0; index < TEST_MANY; index++)
			bits[index] = 0;
		input_make(&input, TEST_MANY, 0, 51);
		lt2_lights_frame(&lights, &input);
		CHECK(lt2_lights_list_regions(&lights, runs, 64) == 0);
		/* (all gone, then back: the rooms reused, the buffer no larger) */
		input_make(&input, 0, 0, 52);
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == 0 && lights.lists_used == 0);
		input_make(&input, TEST_MANY, 0, 53);
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == TEST_MANY && lights.lists_top == top && !lights.lists_grown);
		lt2_lights_free(&lights);
	}

	/* a still set far past the still rows' first room
	(LT2_LIGHTS_STILL_FIRST): every one taken, the rows grown, and a
	changing light already slotted moved up with its slot and record */
	{
		static struct xgpu_stream_lt_light set[TEST_MANY];
		struct lt2_lights_input input;
		int k, first;

		lt2_lights_reset(&lights);
		first = lights.changing_row;
		record(0, XGPU_LT_LIGHT_POINT, 7.0f, 1.0f, 0.5f, 12.0f)->id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_EFFECT << 24;
		bits[0] = SCENE_LIGHT_NEW;
		input_make(&input, 1, 0, 60);
		lt2_lights_frame(&lights, &input);
		CHECK(lights.changing == 1 && lights.slots[0].used && lights.rows[first][0][0] == 7.0f);
		for (k = 0; k < TEST_MANY; k++)
		{
			set[k] = *record(1, XGPU_LT_LIGHT_POINT, 0.01f * (float)k, 40.0f, 2.0f, 5.0f);
			set[k].id[0] = 70000u + (uint32_t)k;
			set[k].flags = XGPU_LT_LIGHT_STILL;
		}
		bits[0] = 0;
		input_make(&input, 1, 0, 61);
		input.still_set_sent = 1;
		input.still_set = set;
		input.still_set_count = TEST_MANY;
		input.still_set_version = 1;
		lt2_lights_frame(&lights, &input);
		CHECK(lights.still_count == TEST_MANY && lights.still_capacity >= TEST_MANY);
		CHECK(lights.changing_row == LT2_LIGHT_ROW_STILL + lights.still_capacity && lights.changing_row > first);
		CHECK(lights.rows_capacity >= lights.changing_row + lights.slot_capacity);
		CHECK(lights.changing == 1 && lights.slots[0].used && lights.rows[lights.changing_row][0][0] == 7.0f);
		CHECK(lights.rows[LT2_LIGHT_ROW_STILL + TEST_MANY - 1][0][1] == 40.0f);
		CHECK(lights.light_rows[1] >= lights.changing_row + lights.top);
		lt2_lights_free(&lights);
	}

	gate_fixtures();
	changing_proposals();
	pt_beyond_classic_cap();
	if (failures)
		printf("%d failures\n", failures);
	else
		printf("lt2 lights: ok\n");
	return failures != 0;
}
