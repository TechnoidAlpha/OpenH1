/*
LT2_LIGHTS_TEST.C

lt2, lane D's core (xgpu_vulkan_lt2_lights_grid.c) without Vulkan or a GPU
(tools/test_lt2_lights.py): the lights classified (suns, still, changing),
the grid's lists against a brute-force reach, the cap, the incremental rule
(a moved light's cells made again, the rest kept, the uploads of what
changed), the window's move, the still set's changes for the bake, a map's
forgetting.
*/

#include "../xgpu_vulkan_lt2_lights_grid.h"
#include "../lt/scene_records.glsl"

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
static struct xgpu_stream_lt_light list[64];
static uint32_t bits[64];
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
		const float (*t)[4] = lights.rows[LT2_LIGHT_ROW_CHANGING + slot];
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
its cell's list (the list's cap not reached) */
static void check_reach(const char *what)
{
	float p[3];
	int listed[LT2_CELL_CAP], reach[LT2_LIGHTS_MOST], missing = 0;

	for (p[0] = -40.0f; p[0] <= 40.0f; p[0] += 1.37f)
		for (p[1] = -40.0f; p[1] <= 40.0f; p[1] += 1.37f)
			for (p[2] = -12.0f; p[2] <= 12.0f; p[2] += 1.37f)
			{
				int count = lt2_lights_at(&lights, p, listed), k, wanted = brute(p, reach);

				for (k = 0; k < wanted; k++)
					missing += !contains(listed, count, reach[k]);
			}
	if (missing)
		printf("%s: %d lights missing from their points' lists\n", what, missing);
	CHECK(missing == 0);
}

int main(void)
{
	struct lt2_lights_input input;
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	int slots[LT2_CELL_CAP], count, k, index;
	float p[3];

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
	CHECK(lights.rows[LT2_LIGHT_ROW_CHANGING + 1][2][3] == (float)LT2_SHAPE_SPOT);
	CHECK(lights.rows[LT2_LIGHT_ROW_CHANGING + 1][1][3] == 0.7f && lights.rows[LT2_LIGHT_ROW_CHANGING + 1][3][3] == 0.9f);
	/* the point light's own cell lists it; the still one's does not (the bake's) */
	p[0] = 1.0f;
	p[1] = 2.0f;
	p[2] = 0.5f;
	count = lt2_lights_at(&lights, p, slots);
	CHECK(count >= 1 && contains(slots, count, 0));
	p[0] = 10.0f;
	p[1] = 10.0f;
	p[2] = 0.0f;
	count = lt2_lights_at(&lights, p, slots);
	CHECK(!contains(slots, count, 2) && count <= 2);
	/* the spot points down (-z): a cell far above its apex is outside its cone */
	p[0] = -5.0f;
	p[1] = 0.0f;
	p[2] = 9.5f;
	count = lt2_lights_at(&lights, p, slots);
	CHECK(!contains(slots, count, 1));
	p[2] = -4.0f;
	count = lt2_lights_at(&lights, p, slots);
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
	CHECK(lights.cells_made > 0 && lights.slots[0].used && lights.rows[LT2_LIGHT_ROW_CHANGING][0][0] == 9.0f);
	count = lt2_lights_regions(&lights, regions, LT2_REGIONS_MOST);
	CHECK(count > 0);
	for (k = 0; k < count; k++)
		CHECK(regions[k].y + regions[k].height <= LT2_GRID_ROWS && regions[k].x + regions[k].width <= LT2_GRID_WIDTH);
	p[0] = -3.0f;
	p[1] = 2.0f;
	p[2] = 0.5f;
	count = lt2_lights_at(&lights, p, slots);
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
	count = lt2_lights_at(&lights, p, slots);
	CHECK(count >= 1);
	check_reach("a light demoted");

	/* many lights in one place: the cap, strongest first */
	for (index = 0; index < 40; index++)
	{
		record(5 + index, XGPU_LT_LIGHT_POINT, 20.0f + 0.01f * (float)index, -20.0f, 0.0f, 3.0f);
		list[5 + index].power[0] = list[5 + index].power[1] = list[5 + index].power[2] = 1.0f + (float)index;
		bits[5 + index] = SCENE_LIGHT_NEW;
		row_of(3 + index, &list[5 + index]);
	}
	input_make(&input, 45, 43, 5);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.cells_over > 0 && lights.longest == LT2_CELL_CAP);
	p[0] = 20.0f;
	p[1] = -20.0f;
	p[2] = 0.0f;
	count = lt2_lights_at(&lights, p, slots);
	CHECK(count == LT2_CELL_CAP);
	for (k = 1; k < count; k++)
	{
		const float *a = lights.rows[LT2_LIGHT_ROW_CHANGING + slots[k - 1]][1];
		const float *b = lights.rows[LT2_LIGHT_ROW_CHANGING + slots[k]][1];

		CHECK(a[0] >= b[0]);
	}

	/* lights gone: their slots freed, their cells emptied */
	input_make(&input, 5, 3, 6);
	lt2_lights_frame(&lights, &input);
	CHECK(lights.changing == 3);
	count = lt2_lights_at(&lights, p, slots);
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
	count = lt2_lights_at(&lights, p, slots);
	CHECK(count == 1);
	p[0] = 1.0f;
	p[1] = 2.0f;
	p[2] = 0.5f;
	CHECK(lt2_lights_at(&lights, p, slots) == 0);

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
	CHECK(lights.changing == 1 && lights.gels[0] == 5u && lights.rows[LT2_LIGHT_ROW_CHANGING][3][1] == 1.0f);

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
	CHECK(lights.changing == 1 && lights.rows[LT2_LIGHT_ROW_CHANGING][3][1] == -1.0f);
	p[0] = 1.0f;
	p[1] = 0.0f;
	p[2] = -0.5f;
	CHECK(lt2_lights_at(&lights, p, slots) == 1);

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
			const float (*t)[4] = lights.rows[LT2_LIGHT_ROW_CHANGING + found];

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
			lights.rows[LT2_LIGHT_ROW_CHANGING + found][0][2] == 2.0f);
	}

	/* the objects' glows summed on the GPU (lt/lt2_lights_glow.comp): one
	object's summary a light at its middle with its power, merged with its
	triangles given as lamps (the same owner: one light); the strongest said */
	{
		static struct lt2_glow_in glows[2];
		int found = -1;

		memset(glows, 0, sizeof(glows));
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
			const float (*t)[4] = lights.rows[LT2_LIGHT_ROW_CHANGING + found];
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
			fabsf(lights.rows[LT2_LIGHT_ROW_CHANGING + found][0][0] - 3.0f) < 1.0e-5f &&
			fabsf(lights.rows[LT2_LIGHT_ROW_CHANGING + found][1][0] - 0.5f) < 1.0e-6f);
	}

	if (failures)
		printf("%d failures\n", failures);
	else
		printf("lt2 lights: ok\n");
	return failures != 0;
}
