/*
LT_EMITTERS.C

The level's static light sources for the light-transport pass (lt_lights.h's
lt_emitters_*; ~/dev/rt2-realtime-design.md section 11): its glowing
surfaces as area lights, each a group of triangles of one radiance, which the
pass samples by power and traces live (the old light pass's emitter_sample), so the
lightmap is no longer the static light where they are known.

Where they come from, for the loaded BSP: ONE rule on every map (campaign
and multiplayer), from each shader's own data, no per-level number. Every
structure surface (opaque, alpha-tested or transparent: Damnation's light
panels are transparent cards) whose shader has radiosity power (the
lightmap tool's emitter, the designers' light for the bake) glows with
radiance power x colour of emitted light x LT_TOOL_K (1 / pi: the tool's
exitance as radiance; the colour linearized keeping its luminance,
lt_light_colour.h), toward its vertex normal only, as the bake lights (a
transparent shader's two-sided flag is a draw flag, not an emission rule:
a50's and b30's bakes show no light behind a glowing card); every one,
grouped by shader and 12 wu cell. A surface whose material's evaluation
emits (an environment shader with a self-illumination map) is the
backend's light tree's instead (the old light tree: its self-illumination
pattern at its material record's intensity), so the rule leaves it out:
the rule keeps the transparents' and the shaders' with no
self-illumination map. Every BSP is lit live with the pass on
(lt_lights_real_sky): its lightmap dropped in every cluster, these its
level's own light.

The per-BSP solves (port/assets/emitters/<map>_bsp<k>.json, packed by
tools/lt_emitters_data.py into openh1.assets, lt_emitters_assets.h) are the
check only (HALO_LT_EMITTERS=solved): lamps fitted to each BSP's bake.

They reach the backend in the light list (xgpu_stream.h's LT_LIGHTS) as
records of kind XGPU_LT_LIGHT_EMITTER, LT_EMITTERS_A_FRAME of them each
frame in turn, so a replay begun at any frame has them all within a few
frames; the backend gathers them by the set's generation
(xgpu_vulkan_lt_lights.c) and builds its sampling tables once a set.

HALO_LT_EMITTERS: 0 none (checking); "solved" the per-BSP solve where one is
built in (checking against the rule).
*/

#include "cseries.h"
#include "cache/cache_files.h"
#include "real_math.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "structures/structures.h"
#include "structures/structure_bsp_definitions.h"
#include "shaders/shader_definitions.h"
#include "tag_files/tag_groups.h"
#include "tag_files/tag_files.h"

#include "halo_dynamic_lights.h"
#include "lt_emitters_assets.h"
#include "lt_light_colour.h"
#include "lt_lights.h"
#include "world_rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_log(const char *format, ...);
boolean tag_index_is_group(long tag_index, long group_tag);

/* a built-in pack's counts past which it is not believed (a sanity bound
on a damaged asset, not a cap: a BSP's set holds every triangle it has, its
room and the backend's grown to it) */
#define LT_EMITTERS_PACK_MOST (1u << 22)
/* (the one emission rule's constant is lt_light_colour.h's LT_TOOL_K: a
shader's radiosity power x colour of emitted light is the lightmap tool's
emitted exitance M, and a Lambertian emitter of exitance M has radiance
M / pi in the pass's units. Checked against the per-BSP solves
(port/assets/emitters/*.json, 2429 lamp groups' solved radiance over power
x colour): median 0.27, power-weighted 0.43, each BSP's 0.15 to 0.6) */
/* the tags' groups' cell (world units) and how far a triangle is lifted off
its surface toward its normal (the solve's) */
#define LT_EMITTERS_CELL 12.0f
#define LT_EMITTERS_LIFT 0.01f
/* (xgpu_stream.h's XGPU_WORLD_RT_EVAL_CLASS_MASK, _CLASS_ENVIRONMENT and
_BIT_SELF_ILLUMINATION: the evaluation's class and its self-illumination) */
#define LT_EMITTERS_EVAL_CLASS_MASK 0xFu
#define LT_EMITTERS_EVAL_CLASS_ENVIRONMENT 1u
#define LT_EMITTERS_EVAL_SELF_ILLUMINATION (1u << 12)


struct lt_emitters_set
{
	int valid;
	/* solved (1) or the tags' (0); its generation (nonzero, 24 bits) */
	int solved;
	unsigned int generation;
	int triangle_count, group_count;
	float (*triangles)[9];
	int *group_of;
	float (*radiance)[3];
};

static struct
{
	/* the BSP the active set is for (NULL none yet) */
	void const *bsp;
	short bsp_index;
	struct lt_emitters_set const *active;
	int next;
	int burst;
	/* per-BSP cache for the current map (up to MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO = 16) */
	unsigned long cache_checksum;
	char cache_scenario[128];
	int cache_setting;
	int cache_prewarmed;
	struct lt_emitters_set cache[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
	struct lt_emitters_set uncached;
} lt_emitters = { NULL, NONE, NULL, 0, 0, 0, "", -1, 0 };

/* HALO_LT_EMITTERS: 1 (unset) the rule's, 0 none, 2 ("tags") the rule's too,
3 ("solved") a built-in per-BSP solve where there is one (the check), else
the rule's */
static int lt_emitters_setting(void)
{
	static int setting = -1;

	if (setting < 0)
	{
		char const *given = getenv("HALO_LT_EMITTERS");

		setting = !given || !*given ? 1 : !strcmp(given, "tags") ? 2 : !strcmp(given, "solved") ? 3 :
			strcmp(given, "0") && strcmp(given, "off");
	}
	return setting;
}

static void lt_emitters_set_clear(struct lt_emitters_set *set)
{
	free(set->triangles);
	free(set->group_of);
	free(set->radiance);
	memset(set, 0, sizeof(*set));
}

static void lt_emitters_cache_clear(void)
{
	short index;

	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
		lt_emitters_set_clear(&lt_emitters.cache[index]);
	lt_emitters_set_clear(&lt_emitters.uncached);
	lt_emitters.active = NULL;
	lt_emitters.bsp = NULL;
	lt_emitters.bsp_index = NONE;
	lt_emitters.next = 0;
	lt_emitters.burst = 0;
	lt_emitters.cache_prewarmed = 0;
}

/* room for the set's triangles and groups (the set cleared): FALSE where
there is not */
static int lt_emitters_set_room(struct lt_emitters_set *set, long triangles, long groups)
{
	set->triangles = malloc(sizeof(*set->triangles) * (size_t)(triangles > 0 ? triangles : 1));
	set->group_of = malloc(sizeof(*set->group_of) * (size_t)(triangles > 0 ? triangles : 1));
	set->radiance = malloc(sizeof(*set->radiance) * (size_t)(groups > 0 ? groups : 1));
	return set->triangles && set->group_of && set->radiance;
}

static unsigned int lt_emitters_word(unsigned char const *bytes)
{
	return (unsigned int)bytes[0] | (unsigned int)bytes[1] << 8 | (unsigned int)bytes[2] << 16 |
		(unsigned int)bytes[3] << 24;
}

static float lt_emitters_float(unsigned char const *bytes)
{
	unsigned int word = lt_emitters_word(bytes);
	float value;

	memcpy(&value, &word, sizeof(value));
	return value;
}

/* the built-in solve for the scenario's BSP (FALSE none): its pack
(tools/lt_emitters_data.py's form) unpacked from openh1.assets */
static int lt_emitters_solved(struct lt_emitters_set *set, char const *scenario, short bsp_index)
{
	unsigned int size = 0, group_count, triangle_count, group, triangle, first, count, value;
	unsigned char *pack;
	unsigned char const *groups, *triangles;

	size = lt_emitters_asset_size(scenario, bsp_index);
	pack = size ? malloc(size) : NULL;
	if (!pack || !lt_emitters_asset_read(scenario, bsp_index, pack, size))
	{
		free(pack);
		return FALSE;
	}
	group_count = size >= 8 ? lt_emitters_word(pack) : 0;
	triangle_count = size >= 8 ? lt_emitters_word(pack + 4) : 0;
	groups = pack + 8;
	triangles = groups + (size_t)group_count * 20;
	if (size < 8 || group_count > LT_EMITTERS_PACK_MOST || triangle_count > LT_EMITTERS_PACK_MOST ||
		(size_t)size != 8 + (size_t)group_count * 20 + (size_t)triangle_count * 36)
	{
		platform_log("lt emitters: the built-in pack for bsp %d is not whole", bsp_index);
		free(pack);
		return FALSE;
	}
	if (!lt_emitters_set_room(set, (long)triangle_count, (long)group_count))
	{
		free(pack);
		lt_emitters_set_clear(set);
		return FALSE;
	}
	for (group = 0; group < group_count; group++)
	{
		unsigned char const *source = groups + (size_t)group * 20;

		first = lt_emitters_word(source + 12);
		count = lt_emitters_word(source + 16);
		if (first > triangle_count || count > triangle_count - first ||
			set->triangle_count + (int)count > (int)triangle_count)
			break;
		for (value = 0; value < 3; value++)
			set->radiance[set->group_count][value] = lt_emitters_float(source + 4 * value);
		for (triangle = first; triangle < first + count; triangle++)
		{
			for (value = 0; value < 9; value++)
				set->triangles[set->triangle_count][value] =
					lt_emitters_float(triangles + (size_t)triangle * 36 + 4 * value);
			set->group_of[set->triangle_count++] = set->group_count;
		}
		set->group_count++;
	}
	free(pack);
	return set->group_count > 0;
}

/* a glowing triangle: its material, cell and order (grouping), its area, power
(the cap's choice: luminance x area) and its corners */
struct lt_emitters_found
{
	long material, cell, order;
	float area, power;
	float corners[9];
};

static int lt_emitters_found_order(void const *a, void const *b)
{
	struct lt_emitters_found const *x = a, *y = b;

	if (x->material != y->material)
		return x->material < y->material ? -1 : 1;
	if (x->cell != y->cell)
		return x->cell < y->cell ? -1 : 1;
	return x->order < y->order ? -1 : x->order > y->order;
}

static long lt_emitters_cell_of(float const *corners)
{
	static float const inv_three_cell = 1.0f / (3.0f * LT_EMITTERS_CELL);
	long key = 0;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float scaled = (corners[axis] + corners[3 + axis] + corners[6 + axis]) * inv_three_cell;
		long cell = (long)floorf(scaled) + 512;

		key = key * 1024 + (cell < 0 ? 0 : cell > 1023 ? 1023 : cell);
	}
	return key;
}

/* a material's emitted radiance by the one rule (LT_TOOL_K): its shader's
radiosity power x colour of emitted light (linearized keeping its
luminance, lt_light_colour_tool), the lightmap tool's emitter, over pi */
static void lt_emitters_rule(long shader_index, float radiance[3])
{
	struct shader const *shader = shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(shader_index) : NULL;
	struct shader_radiosity_properties const *radiosity = shader ? &shader->base.radiosity : NULL;
	float power = radiosity && radiosity->power > 0.0f && radiosity->power < 1.0e6f ? radiosity->power : 0.0f;
	int channel;

	radiance[0] = radiance[1] = radiance[2] = 0.0f;
	if (radiosity)
	{
		float colour[3];

		colour[0] = radiosity->color_of_emitted_light.red;
		colour[1] = radiosity->color_of_emitted_light.green;
		colour[2] = radiosity->color_of_emitted_light.blue;
		lt_light_colour_tool(colour, radiance);
		for (channel = 0; channel < 3; channel++)
			radiance[channel] *= power * LT_TOOL_K;
	}
}

/* the BSP's glowing surfaces by the rule: every structure surface, opaque,
alpha-tested or transparent, whose shader emits (lt_emitters_rule), lifted
off its surface toward its vertex normal (one-sided, as the bake), every
one, grouped by shader and cell. Returns TRUE if the BSP mesh was resolved
(even if it has 0 emitting triangles), FALSE if the BSP mesh was unavailable. */
static int lt_emitters_tags(struct lt_emitters_set *set, short bsp_index, int verbose)
{
	struct world_rt_source_mesh mesh;
	struct lt_emitters_found *found = NULL;
	float (*radiance)[3] = NULL;
	unsigned char *mat_emits = NULL;
	float *mat_lum = NULL;
	long triangle, count = 0, room = 0, index, kept, tree = 0;
	int any_emitting = 0, resolved = FALSE;
	double total = 0.0, total_kept = 0.0;

	memset(&mesh, 0, sizeof(mesh));
	if (world_rt_source_structure_mesh_all(bsp_index, &mesh) <= 0 || mesh.material_count <= 0)
		return FALSE;
	mesh.vertices = malloc(sizeof(*mesh.vertices) * (size_t)mesh.vertex_count);
	mesh.triangles = malloc(sizeof(*mesh.triangles) * (size_t)mesh.triangle_count);
	mesh.triangle_materials = malloc(sizeof(*mesh.triangle_materials) * (size_t)mesh.triangle_count);
	mesh.materials = malloc(sizeof(*mesh.materials) * (size_t)mesh.material_count);
	radiance = malloc(sizeof(*radiance) * (size_t)mesh.material_count);
	mat_emits = malloc((size_t)mesh.material_count);
	mat_lum = malloc(sizeof(*mat_lum) * (size_t)mesh.material_count);
	if (!mesh.vertices || !mesh.triangles || !mesh.triangle_materials || !mesh.materials || !radiance ||
		!mat_emits || !mat_lum || world_rt_source_structure_mesh_all(bsp_index, &mesh) <= 0)
	{
		goto done;
	}
	resolved = TRUE;
	for (index = 0; index < mesh.material_count; index++)
	{
		struct world_rt_source_material const *material = &mesh.materials[index];
		struct world_rt_source_eval eval;

		lt_emitters_rule(material->shader, radiance[index]);
		/* (a surface whose material's evaluation emits, an environment
		shader's with a self-illumination map: the backend's light tree's,
		at its material record's intensity (xgpu_vulkan_rt_emitters), not
		the rule's) */
		if (world_rt_source_material_eval(material->shader, material->permutation, material->as_model, &eval) &&
			(eval.record.class_bits & LT_EMITTERS_EVAL_CLASS_MASK) == LT_EMITTERS_EVAL_CLASS_ENVIRONMENT &&
			(eval.record.class_bits & LT_EMITTERS_EVAL_SELF_ILLUMINATION))
		{
			radiance[index][0] = radiance[index][1] = radiance[index][2] = 0.0f;
			tree++;
		}
		if (radiance[index][0] + radiance[index][1] + radiance[index][2] > 0.0f)
		{
			mat_emits[index] = 1;
			mat_lum[index] = 0.2126f * radiance[index][0] + 0.7152f * radiance[index][1] + 0.0722f * radiance[index][2];
			any_emitting = 1;
		}
		else
		{
			mat_emits[index] = 0;
			mat_lum[index] = 0.0f;
		}
	}
	if (!any_emitting)
		goto done;
	for (triangle = 0; triangle < mesh.triangle_count; triangle++)
	{
		if (mat_emits[mesh.triangle_materials[triangle]])
			room++;
	}
	found = room ? malloc(sizeof(*found) * (size_t)room) : NULL;
	if (!found)
		goto done;
	for (triangle = 0; triangle < mesh.triangle_count; triangle++)
	{
		long material = mesh.triangle_materials[triangle];
		float corners[9], e1[3], e2[3], normal[3], lift[3], length, inv_len_lift, area;
		int corner, axis;

		if (!mat_emits[material])
			continue;
		for (corner = 0; corner < 3; corner++)
			memcpy(corners + 3 * corner, mesh.vertices[mesh.triangles[triangle][corner]].position, sizeof(float) * 3);
		for (axis = 0; axis < 3; axis++)
		{
			e1[axis] = corners[3 + axis] - corners[axis];
			e2[axis] = corners[6 + axis] - corners[axis];
		}
		normal[0] = e1[1] * e2[2] - e1[2] * e2[1];
		normal[1] = e1[2] * e2[0] - e1[0] * e2[2];
		normal[2] = e1[0] * e2[1] - e1[1] * e2[0];
		length = sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
		if (!(length > 1.0e-8f))
			continue;
		/* (the winding's normal toward the vertices' own: the side it glows) */
		{
			float const *vertex_normal = mesh.vertices[mesh.triangles[triangle][0]].normal;

			if (normal[0] * vertex_normal[0] + normal[1] * vertex_normal[1] + normal[2] * vertex_normal[2] < 0.0f)
			{
				float swap[3];

				memcpy(swap, corners + 3, sizeof(swap));
				memcpy(corners + 3, corners + 6, sizeof(swap));
				memcpy(corners + 6, swap, sizeof(swap));
				length = -length;
			}
		}
		inv_len_lift = LT_EMITTERS_LIFT / length;
		lift[0] = normal[0] * inv_len_lift;
		lift[1] = normal[1] * inv_len_lift;
		lift[2] = normal[2] * inv_len_lift;
		area = 0.5f * fabsf(length);
		{
			float *out = found[count].corners;

			for (corner = 0; corner < 3; corner++)
			{
				out[3 * corner + 0] = corners[3 * corner + 0] + lift[0];
				out[3 * corner + 1] = corners[3 * corner + 1] + lift[1];
				out[3 * corner + 2] = corners[3 * corner + 2] + lift[2];
			}
			found[count].material = material;
			found[count].cell = lt_emitters_cell_of(out);
			found[count].order = count;
			found[count].area = area;
			found[count].power = mat_lum[material] * area;
			total += found[count].power;
			count++;
		}
	}
	/* (every one, the set's room and the backend's grown to them) */
	kept = count;
	if (!lt_emitters_set_room(set, kept, kept))
	{
		lt_emitters_set_clear(set);
		goto done;
	}
	total_kept = total;
	if (kept > 1)
		qsort(found, (size_t)kept, sizeof(*found), lt_emitters_found_order);
	for (index = 0; index < kept; index++)
	{
		if (!index || found[index].material != found[index - 1].material || found[index].cell != found[index - 1].cell)
		{
			memcpy(set->radiance[set->group_count++], radiance[found[index].material], sizeof(float) * 3);
		}
		memcpy(set->triangles[set->triangle_count], found[index].corners, sizeof(float) * 9);
		set->group_of[set->triangle_count++] = set->group_count - 1;
	}
	/* (the four strongest groups, where they are: for staging a look; reuses
	precomputed per-triangle area and power without recomputing cross products) */
	if (verbose && set->group_count > 0)
	{
		int shown, group, best, groups = set->group_count;
		float *group_power = calloc((size_t)groups, sizeof(*group_power));
		float (*group_middle)[3] = calloc((size_t)groups, sizeof(*group_middle));
		int *used = calloc((size_t)groups, sizeof(*used));
		float const inv3 = 1.0f / 3.0f;

		for (index = 0; group_power && group_middle && used && index < kept; index++)
		{
			float const *c = found[index].corners;
			float area = found[index].area;
			int g = set->group_of[index];
			int axis;

			group_power[g] += found[index].power;
			for (axis = 0; axis < 3; axis++)
				group_middle[g][axis] += area * (c[axis] + c[3 + axis] + c[6 + axis]) * inv3;
		}
		for (shown = 0; group_power && group_middle && used && shown < 4 && shown < set->group_count; shown++)
		{
			best = -1;
			for (group = 0; group < set->group_count; group++)
				if (!used[group] && (best < 0 || group_power[group] > group_power[best]))
					best = group;
			used[best] = 1;
			{
				float const *r = set->radiance[best];
				float luminance = 0.2126f * r[0] + 0.7152f * r[1] + 0.0722f * r[2];
				float area = luminance > 0.0f ? group_power[best] / luminance : 0.0f;

				platform_log("lt emitters: strong group %d: radiance %.3g %.3g %.3g, area %.3g, power %.3g, at %.1f %.1f %.1f",
					best, r[0], r[1], r[2], area, group_power[best],
					area > 0.0f ? group_middle[best][0] / area : 0.0f, area > 0.0f ? group_middle[best][1] / area : 0.0f,
					area > 0.0f ? group_middle[best][2] / area : 0.0f);
			}
		}
		free(group_power);
		free(group_middle);
		free(used);
	}
	if (verbose)
	{
		platform_log("lt emitters: the rule's glowing surfaces: %ld triangles (%ld materials, %ld the light tree's), %ld "
			"kept, %.1f%% of their power; total power %.3g", count, mesh.material_count, tree, kept,
			total > 0.0 ? 100.0 * total_kept / total : 0.0, total);
	}
done:
	free(found);
	free(mat_emits);
	free(mat_lum);
	free(radiance);
	free(mesh.vertices);
	free(mesh.triangles);
	free(mesh.triangle_materials);
	free(mesh.materials);
	return resolved;
}

static int lt_emitters_build_set(struct lt_emitters_set *set, char const *scenario, short bsp_index, int setting,
	int require_mesh, int verbose)
{
	unsigned int hash = 2166136261u;
	char const *cursor;

	lt_emitters_set_clear(set);
	if (setting == 3)
		set->solved = lt_emitters_solved(set, scenario, bsp_index);
	if (!set->solved)
	{
		int ok = lt_emitters_tags(set, bsp_index, verbose);

		if (require_mesh && !ok)
		{
			lt_emitters_set_clear(set);
			return FALSE;
		}
	}
	/* (the set's generation: its source, scenario, BSP and size) */
	for (cursor = scenario; cursor && *cursor; cursor++)
		hash = (hash ^ (unsigned char)*cursor) * 16777619u;
	hash = (hash ^ (unsigned int)bsp_index) * 16777619u;
	hash = (hash ^ (unsigned int)set->triangle_count) * 16777619u;
	hash = (hash ^ (unsigned int)set->solved) * 16777619u;
	set->generation = (hash & 0xffffffu) | (hash & 0xffffffu ? 0u : 1u);
	set->valid = 1;
	return TRUE;
}

/* the loaded BSP's set, served from the per-BSP cache when available and
prewarmed across all cached BSPs of the current map on initial load */
static void lt_emitters_update(void)
{
	void const *bsp = global_structure_bsp_get();
	short bsp_index = global_structure_bsp_index;
	char const *scenario;
	unsigned long checksum;
	int setting = lt_emitters_setting();
	struct lt_emitters_set *target;
	int cached_hit = 0;

	if (bsp == lt_emitters.bsp && bsp_index == lt_emitters.bsp_index)
		return;
	if (!bsp || !setting || !global_scenario_try_and_get())
	{
		lt_emitters.bsp = bsp;
		lt_emitters.bsp_index = bsp_index;
		lt_emitters.active = NULL;
		lt_emitters.next = 0;
		lt_emitters.burst = 0;
		return;
	}
	scenario = global_scenario_index != NONE ? tag_get_name(global_scenario_index) : "";
	checksum = cache_files_get_checksum();
	if (checksum != lt_emitters.cache_checksum || setting != lt_emitters.cache_setting ||
		strncmp(lt_emitters.cache_scenario, scenario ? scenario : "", sizeof(lt_emitters.cache_scenario) - 1) != 0)
	{
		lt_emitters_cache_clear();
		lt_emitters.cache_checksum = checksum;
		lt_emitters.cache_setting = setting;
		strncpy(lt_emitters.cache_scenario, scenario ? scenario : "", sizeof(lt_emitters.cache_scenario) - 1);
		lt_emitters.cache_scenario[sizeof(lt_emitters.cache_scenario) - 1] = '\0';
	}
	lt_emitters.bsp = bsp;
	lt_emitters.bsp_index = bsp_index;
	lt_emitters.next = 0;
	if (bsp_index >= 0 && bsp_index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
	{
		target = &lt_emitters.cache[bsp_index];
		if (target->valid)
			cached_hit = 1;
		else
			lt_emitters_build_set(target, scenario, bsp_index, setting, 0, 1);
	}
	else
	{
		target = &lt_emitters.uncached;
		lt_emitters_build_set(target, scenario, bsp_index, setting, 0, 1);
	}
	lt_emitters.active = target;
	lt_emitters.burst = 1;
	platform_log("lt emitters: %d triangles in %d groups, %s%s", target->triangle_count, target->group_count,
		target->solved ? "solved from the lightmap (the check: HALO_LT_EMITTERS=solved)" :
		"the shaders' own emission (the one rule)", cached_hit ? " (cached)" : "");
	/* Prewarm inactive BSPs once per map load so switching BSPs mid-level is 0 ms. */
	if (!lt_emitters.cache_prewarmed)
	{
		short bsp_count = world_rt_source_bsp_count();
		short other;

		lt_emitters.cache_prewarmed = 1;
		if (bsp_count > MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
			bsp_count = MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO;
		for (other = 0; other < bsp_count; other++)
		{
			if (other == bsp_index || lt_emitters.cache[other].valid)
				continue;
			lt_emitters_build_set(&lt_emitters.cache[other], scenario, other, setting, 1, 0);
		}
	}
}

/* ---------- public code */

int lt_emitters_live(void)
{
	lt_emitters_update();
	return lt_emitters.active && lt_emitters.active->triangle_count > 0;
}

int lt_emitters_fitted(void)
{
	lt_emitters_update();
	return lt_emitters.active && lt_emitters.active->solved && lt_emitters.active->triangle_count > 0;
}

int lt_emitters_pending_count(void)
{
	lt_emitters_update();
	if (!lt_emitters.active)
		return 0;
	if (!lt_emitters.active->triangle_count)
		return 1;
	return lt_emitters.burst ? lt_emitters.active->triangle_count : LT_EMITTERS_A_FRAME;
}

int lt_emitters_append(struct xgpu_stream_lt_light *lights, int count, int maximum)
{
	struct lt_emitters_set const *set;
	int sent, limit;

	lt_emitters_update();
	set = lt_emitters.active;
	if (!set)
		return count;
	/* (a BSP of no glowing surfaces says so, a record of none: else the
	backend kept the last BSP's set, which a level's switch back to a BSP
	of none (a10's 0, from its 6) baked and lit with) */
	if (!set->triangle_count && set->generation && count < maximum)
	{
		struct xgpu_stream_lt_light *out = &lights[count++];

		memset(out, 0, sizeof(*out));
		out->id[1] = (unsigned int)XGPU_LT_LIGHT_SOURCE_EMITTER << 24 | set->generation;
		out->kind = XGPU_LT_LIGHT_EMITTER;
		out->gel_slot = -1;
		out->gel_tag = -1;
		lt_emitters.burst = 0;
		return count;
	}
	limit = lt_emitters.burst ? set->triangle_count : LT_EMITTERS_A_FRAME;
	for (sent = 0; sent < limit && sent < set->triangle_count && count < maximum; sent++)
	{
		struct xgpu_stream_lt_light *out = &lights[count++];
		int index = lt_emitters.next;
		float const *corners = set->triangles[index];

		lt_emitters.next = (index + 1) % set->triangle_count;
		memset(out, 0, sizeof(*out));
		out->id[0] = (unsigned int)index;
		out->id[1] = (unsigned int)XGPU_LT_LIGHT_SOURCE_EMITTER << 24 | set->generation;
		out->kind = XGPU_LT_LIGHT_EMITTER;
		/* (radiosity power from its shader: never changes, #1699) */
		out->flags = XGPU_LT_LIGHT_EMITTER_SOLVED | XGPU_LT_LIGHT_STILL;
		out->object = (unsigned int)set->triangle_count;
		out->owner = (unsigned int)set->group_count;
		out->gel_slot = set->group_of[index];
		out->gel_tag = -1;
		memcpy(out->position, corners, sizeof(float) * 3);
		memcpy(out->forward, corners + 3, sizeof(float) * 3);
		memcpy(out->up, corners + 6, sizeof(float) * 3);
		memcpy(out->power, set->radiance[set->group_of[index]], sizeof(float) * 3);
		out->cone_inner = out->cone_outer = -1.0f;
		out->power_scale = 1.0f;
	}
	if (lt_emitters.burst && (sent >= set->triangle_count || lt_emitters.next == 0))
		lt_emitters.burst = 0;
	return count;
}
