/*
SKY_PLANETS.C

4K procedural atmospheric planets, moons & Halo ring across all levels (F8 #8):
When a map's tags load (cache_files.c), scans the scenario's sky references,
resolves each sky's model and shaders, classifies gas giants (Threshold, etc.),
rocky moons (Basis, etc.), and Halo ring sky bands from both shader/bitmap tag
paths and sky model region names, and runs a one-time CPU bitmap analysis
(< 0.2 ms per sky bitmap) to fit:
  - Billboard disc (DISC) vs wrapped sphere (SPHERE) and exact (cx, cy, r)
  - Exact sun phase / crescent lighting vector (lx, ly, lz)
  - Cloud band tilt angle (gas giant) or deterministic crater seed (moon)
  - Ring strip orientation (horizontal vs vertical), band bounds, aspect, and seed
  - Space/night vs daytime atmospheric sky veil

Also enhances ui.map's Threshold planet on the main menu alongside the
Vulkan particle galaxy / procedural starfield layers (sky_layers.c skips
its legacy CPU planet bake whenever sky_planets is enabled).
*/

#include "cseries.h"
#include "math/integer_math.h"
#include "math/real_math.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_lookup.h"
#include "cache/texture_cache.h"
#include "models/model_definitions.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "scenario/sky_definitions.h"
#include "shaders/shader_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"

#include "lt_light_colour.h"
#include "network_time_of_day.h"
#include "sky_planets.h"
#include "world_rt.h"

#include <xtl.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (port/linux/src/sdl_platform.c) */
void platform_log(char const *format, ...);
/* (source/bitmaps/bitmaps.c: palettized bitmap palette) */
extern pixel32 global_vector_palette[256];

/* (port/linux/src/xbox_texture_decode.c, matching rt_lights_materials.c) */
struct xgpu_texture_description
{
	DWORD format;
	unsigned long width, height, depth, levels;
	BOOL cube_map;
	BOOL linear;
	BOOL compressed;
	unsigned long pitch;
	BOOL hires;
	BOOL hires_coverage;
	BOOL hires_point_threshold;
	BOOL hires_msdf;
};

void xgpu_texture_describe(DWORD format_word, DWORD size_word, struct xgpu_texture_description *description);
BOOL xgpu_texture_decode_level(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, const DWORD *palette, DWORD *destination);
void xgpu_texture_decode_dxt(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, DWORD *destination);

/* ---------- constants */

enum
{
	SKY_PLANETS_MAX = 128,
	SKY_ATMO_MAX_SKIES = 32,
	SKY_PLANETS_PATH_MAX = 256,

	_sky_planet_shader_model = 4,
	_sky_planet_shader_generic = 5,
	_sky_planet_shader_chicago = 6,

	SKY_REGION_HINT_RING = 1,
	SKY_REGION_HINT_CLOUD = 2,
	SKY_REGION_HINT_DOME = 4,
	SKY_REGION_HINT_STAR = 8,
	SKY_REGION_HINT_SCENERY = 16,

	SKY_PLANET_KIND_NONE = 0,
	SKY_PLANET_KIND_GAS_GIANT = 1,
	SKY_PLANET_KIND_ROCKY_MOON = 2,
	SKY_PLANET_KIND_HALO_RING = 3,

	SKY_PLANET_CODE_GAS_DISC = 1,
	SKY_PLANET_CODE_MOON_DISC = 2,
	SKY_PLANET_CODE_GAS_SPHERE = 3,
	SKY_PLANET_CODE_MOON_SPHERE = 4,
	SKY_PLANET_CODE_HALO_RING = 5,

	SKY_PLANET_FLAG_SPACE = 16,
	SKY_PLANET_FLAG_STAGE1_MASK = 32,
	/* Sentinel bit so world_rt material indices in material[0] can never trigger sky_planet.frag */
	SKY_PLANET_FLAG_MAGIC = 16384,
	/* Bits 15..21 (7 bits, 1..127): quantized disc_rv / disc_ru in [0.375, 2.34375]
	   (0 = default 1.0, 41 = exact 1.0). Combined with SKY_PART_ROLE_MAGIC (bit 22)
	   and SKY_PART_ROLE_* (bits 11..13), kind_code < 2^23 so float32 + 0.5f is exact. */
	SKY_PLANET_ASPECT_SHIFT = 15,
	SKY_PLANET_ASPECT_MASK = 127,
};

#define SKY_PLANET_PI 3.14159265358979323846f
#define SKY_PLANET_HALF_PI 1.57079632679489661923f

/* ---------- tag layouts (verified against render_sky.c, lt_lights.c, rt_lights_materials.c) */

struct sky_planet_sky_tag
{
	struct tag_reference model;             /* 0x00 */
	struct tag_reference animation_graph;   /* 0x10 */
	byte reserved20[0x28];                  /* 0x20 */
	real_rgb_color outdoor_ambient_color;   /* 0x48 */
	real outdoor_ambient_radiosity_power;   /* 0x54 */
	struct sky_atmospheric_fog outdoor_fog; /* 0x58 */
	byte reserved78[0x4C];                  /* 0x78 */
	struct tag_block lights;                /* 0xC4 */
};

typedef char sky_planet_sky_ambient_assert[
	offsetof(struct sky_planet_sky_tag, outdoor_ambient_color) == 0x48 ? 1 : -1];
typedef char sky_planet_sky_power_assert[
	offsetof(struct sky_planet_sky_tag, outdoor_ambient_radiosity_power) == 0x54 ? 1 : -1];
typedef char sky_planet_sky_fog_assert[
	offsetof(struct sky_planet_sky_tag, outdoor_fog) == 0x58 ? 1 : -1];
typedef char sky_planet_sky_lights_assert[
	offsetof(struct sky_planet_sky_tag, lights) == 0xC4 ? 1 : -1];

struct sky_atmo_tag_light
{
	struct tag_reference lens_flare;
	char lens_flare_marker_name[32];
	byte unused30[0x4C - 0x30];
	unsigned long flags;
	real_rgb_color color;
	real power;
	real test_distance;
	byte unused64[4];
	real_euler_angles2d direction;
	real diameter;
};

typedef char sky_atmo_tag_light_size_assert[
	sizeof(struct sky_atmo_tag_light) == 0x74 ? 1 : -1];

struct sky_planet_model_shader_ref
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

typedef char sky_planet_model_shader_ref_assert[
	sizeof(struct sky_planet_model_shader_ref) == 0x20 ? 1 : -1];

struct sky_planet_model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

typedef char sky_planet_model_geometry_size_assert[
	sizeof(struct sky_planet_model_geometry) == 0x30 ? 1 : -1];

struct sky_planet_model_geometry_part
{
	unsigned long flags;
	short shader_index;
	char previous_part_index;
	char next_part_index;
	short centroid_primary_node_index;
	short centroid_secondary_node_index;
	real centroid_primary_node_weight;
	real centroid_secondary_node_weight;
	real_point3d centroid;
	struct tag_block uncompressed_vertices;
	struct tag_block compressed_vertices;
	struct tag_block triangles;
	struct triangle_buffer triangle_buffer;
	struct vertex_buffer vertex_buffer;
};

typedef char sky_planet_model_geometry_part_size_assert[
	sizeof(struct sky_planet_model_geometry_part) == 0x68 ? 1 : -1];
typedef char sky_planet_model_geometry_part_shader_assert[
	offsetof(struct sky_planet_model_geometry_part, shader_index) == 0x04 ? 1 : -1];
typedef char sky_planet_model_geometry_part_tb_assert[
	offsetof(struct sky_planet_model_geometry_part, triangle_buffer) == 0x44 ? 1 : -1];
typedef char sky_planet_model_geometry_part_vb_assert[
	offsetof(struct sky_planet_model_geometry_part, vertex_buffer) == 0x54 ? 1 : -1];

struct sky_planet_shader_model
{
	struct shader shader;
	word flags;
	short type;
	byte reserved2C[0x70];
	real map_u_scale;
	real map_v_scale;
	struct tag_reference base_map;
};

typedef char sky_planet_shader_model_base_map_assert[
	offsetof(struct sky_planet_shader_model, base_map.index) == 0xB0 ? 1 : -1];

struct sky_planet_shader_transparent
{
	struct shader_base shader;
	byte numeric_counter_limit;
	byte flags;
	short type;
	short framebuffer_blend_function;
	short framebuffer_fade_mode;
	short framebuffer_fade_source;
	short pad32;
	real lens_flare_spacing;
	struct tag_reference lens_flare;
	struct tag_block extra_layers;
	struct tag_block maps;
	struct tag_block stages;
};

typedef char sky_planet_shader_transparent_maps_assert[
	offsetof(struct sky_planet_shader_transparent, maps) == 0x54 ? 1 : -1];

struct sky_planet_generic_map
{
	word flags;
	word pad02;
	real map_u_scale;
	real map_v_scale;
	real map_u_offset;
	real map_v_offset;
	real map_rotation;
	real mipmap_bias;
	struct tag_reference map;
	struct shader_texture_animation map_animation;
};

typedef char sky_planet_generic_map_size_assert[
	sizeof(struct sky_planet_generic_map) == 0x64 ? 1 : -1];

struct sky_planet_chicago_map
{
	word flags;
	byte reserved_before_functions[42];
	short color_function;
	short alpha_function;
	byte reserved_before_map_u_scale[36];
	real map_u_scale;
	real map_v_scale;
	real map_u_offset;
	real map_v_offset;
	real map_rotation;
	real mipmap_bias;
	struct tag_reference map;
	byte reserved_after_map[40];
	struct shader_texture_animation map_animation;
};

typedef char sky_planet_chicago_map_size_assert[
	sizeof(struct sky_planet_chicago_map) == 0xDC ? 1 : -1];

/* ---------- registry state */

struct sky_planet_entry
{
	const void *shader;
	float params[8];
};

struct sky_atmo_summary
{
	int valid;
	int dome_count;
	int cloud_count;
	int star_count;
	int celestial_count;
	int scenery_count;
	int is_space_sky;
	int is_night_hint;
	int is_dusk_hint;
	int is_overcast_hint;
	int is_wispy_hint;
	unsigned int archetype;
};

static struct sky_planet_entry sky_planet_entries[SKY_PLANETS_MAX];
static int sky_planet_count = 0;
static struct sky_atmo_summary sky_atmo_summaries[SKY_ATMO_MAX_SKIES];
static unsigned int sky_atmo_map_gen = 0u;
static short sky_atmo_last_sky_index = NONE;
static unsigned int sky_atmo_active_gen = 0u;

/* ---------- helpers */

static void sky_fold_path(char const *src, char *dst, size_t dst_size)
{
	size_t i = 0;

	if (!dst || !dst_size)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	while (src[i] && i + 1 < dst_size)
	{
		char c = src[i];

		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		else if (c == '\\')
			c = '/';
		dst[i] = c;
		i++;
	}
	dst[i] = '\0';
}

static unsigned long sky_hash_string(char const *s)
{
	unsigned long h = 2166136261UL;

	if (!s)
		return h;
	while (*s)
	{
		h ^= (unsigned char)*s++;
		h *= 16777619UL;
	}
	return h;
}

static void *sky_tag_try_get(long group_tag, long tag_index)
{
	short abs_index;
	struct cache_file_tag_instance *inst;

	if (tag_index == NONE || !global_tag_instances || global_tag_count <= 0)
		return NULL;
	abs_index = (short)tag_index;
	if (abs_index < 0 || abs_index >= global_tag_count)
		return NULL;
	inst = &global_tag_instances[abs_index];
	if ((tag_index & 0xFFFF0000L) && inst->tag_index != tag_index)
		return NULL;
	if (inst->group_tag != group_tag &&
		inst->parent_group_tags[0] != group_tag &&
		inst->parent_group_tags[1] != group_tag)
		return NULL;
	return inst->base_address;
}

static char const *sky_tag_try_name(long tag_index)
{
	short abs_index;
	struct cache_file_tag_instance *inst;

	if (tag_index == NONE || !global_tag_instances || global_tag_count <= 0)
		return NULL;
	abs_index = (short)tag_index;
	if (abs_index < 0 || abs_index >= global_tag_count)
		return NULL;
	inst = &global_tag_instances[abs_index];
	if ((tag_index & 0xFFFF0000L) && inst->tag_index != tag_index)
		return NULL;
	return inst->name;
}

static int sky_contains_any(char const *text, char const *const *needles, int count)
{
	int i;

	if (!text || !text[0])
		return 0;
	for (i = 0; i < count; i++)
	{
		if (strstr(text, needles[i]))
			return 1;
	}
	return 0;
}

static int sky_is_lower_alpha(char c)
{
	return (c >= 'a' && c <= 'z') ? 1 : 0;
}

static char const *sky_path_basename(char const *path)
{
	char const *slash;

	if (!path)
		return "";
	slash = strrchr(path, '/');
	return slash ? (slash + 1) : path;
}

/* Matches Halo ring tokens ("ring", "halo_ring", "ring_surface", "20.ring",
   "haloring", "skyring", "ringworld") while rejecting unrelated words like
   "spring", "clearing", "string", "scattering", "shimmering". */
static int sky_contains_ring_token(char const *text)
{
	char const *p;

	if (!text || !text[0])
		return 0;
	if (strstr(text, "haloring") != NULL ||
		strstr(text, "skyring") != NULL ||
		strstr(text, "ringworld") != NULL)
	{
		return 1;
	}
	p = text;
	while ((p = strstr(p, "ring")) != NULL)
	{
		if (p == text || !sky_is_lower_alpha(p[-1]))
			return 1;
		p += 4;
	}
	return 0;
}

/* Matches Halo CE retail ring shaders/bitmaps whose tag name is "halo"
   (e.g. "sky/clear afternoon/shaders/halo", "sky/halo/bitmaps/halo_day",
   "sky/clear afternoon/bitmaps/clear afternoon halo") without matching
   unrelated map folder names or sky domes ("halo_sky", "sky_halo"). */
static int sky_contains_halo_ring_name(char const *path)
{
	char const *base;
	char const *p;

	if (!path || !path[0])
		return 0;
	if (strstr(path, "sky/halo/") != NULL)
		return 1;
	base = sky_path_basename(path);
	if (!base[0])
		return 0;
	if (strcmp(base, "halo_sky") == 0 || strcmp(base, "sky_halo") == 0)
		return 0;
	p = base;
	while ((p = strstr(p, "halo")) != NULL)
	{
		int left_ok = (p == base || !sky_is_lower_alpha(p[-1]));
		int right_ok = (!sky_is_lower_alpha(p[4]));

		if (left_ok && right_ok)
			return 1;
		p += 4;
	}
	return 0;
}

static int sky_is_ring_excluded(char const *shader_path, char const *bitmap_path)
{
	static char const *const ring_exclude[] = {
		"flare", "sun", "cloud", "star", "fog", "nebula", "horizon", "dome",
		"beam", "control", "teleporter", "portal", "galaxy", "aurora",
		"corona", "glare", "lens", "glow", "skybox"
	};

	return (sky_contains_any(shader_path, ring_exclude, (int)(sizeof(ring_exclude) / sizeof(ring_exclude[0]))) ||
		sky_contains_any(bitmap_path, ring_exclude, (int)(sizeof(ring_exclude) / sizeof(ring_exclude[0])))) ? 1 : 0;
}

static int sky_contains_token(char const *text, char const *token)
{
	size_t len;
	char const *p;

	if (!text || !text[0] || !token || !token[0])
		return 0;
	len = strlen(token);
	p = text;
	while ((p = strstr(p, token)) != NULL)
	{
		int left_ok = (p == text || !sky_is_lower_alpha(p[-1]));
		int right_ok = (!sky_is_lower_alpha(p[len]));

		if (left_ok && right_ok)
			return 1;
		p += len;
	}
	return 0;
}

static int sky_is_scenery_name(char const *text)
{
	static char const *const scenery_words[] = {
		"cruiser", "ship", "pillar", "autumn", "carrier", "corvette", "frigate",
		"dropship", "pelican", "banshee", "spirit", "wreck", "hull", "tower",
		"bridge", "building", "structure", "forerunner", "spire", "mountain",
		"mtn", "cliff", "mesa", "butte", "rock", "peak", "ridge", "hill",
		"terrain", "ground", "water", "ocean", "sea", "lake", "river", "wave",
		"beach", "shore", "tree", "pine", "forest", "foliage", "city", "wall",
		"pipe", "antenna", "crane", "ruin", "canyon_wall", "flare", "corona",
		"lens", "glare", "lightning", "flash", "explosion", "smoke", "fire",
		"debris", "asteroid", "lifepod", "beam", "control", "portal", "teleporter"
	};
	char const *base;

	if (!text || !text[0])
		return 0;
	if (sky_contains_any(text, scenery_words, (int)(sizeof(scenery_words) / sizeof(scenery_words[0]))))
		return 1;
	if (sky_contains_token(text, "sun") || sky_contains_token(text, "cov") ||
		sky_contains_token(text, "pod") || sky_contains_token(text, "island") ||
		sky_contains_token(text, "islands"))
	{
		/* Allow "sky/island_sky/..." folder names when basename is a sky dome/cloud */
		base = sky_path_basename(text);
		if (sky_contains_token(base, "sun") || sky_contains_token(base, "cov") ||
			sky_contains_token(base, "pod") || sky_contains_token(base, "island") ||
			sky_contains_token(base, "islands"))
			return 1;
	}
	return 0;
}

static int sky_is_star_name(char const *text)
{
	static char const *const star_words[] = {
		"star", "space", "nebula", "galaxy", "aurora", "milky", "cosmos", "constellation"
	};

	return sky_contains_any(text, star_words, (int)(sizeof(star_words) / sizeof(star_words[0])));
}

static int sky_is_cloud_name(char const *text)
{
	static char const *const cloud_words[] = {
		"cloud", "overcast", "storm", "wispy", "cumulus", "cirrus", "stratus",
		"nimbus", "thunderhead"
	};

	return sky_contains_any(text, cloud_words, (int)(sizeof(cloud_words) / sizeof(cloud_words[0])));
}

static int sky_is_dome_name(char const *shader_path, char const *bitmap_path, unsigned char region_hints)
{
	static char const *const dome_words[] = {
		"dome", "skydome", "skybox", "sky_box", "atmosphere", "atmo",
		"backdrop", "background", "horizon", "gradient", "zenith",
		"clear", "afternoon", "morning", "daytime", "dusk", "twilight",
		"sunset", "sunrise", "dawn", "evening", "haze", "ambient",
		"hemisphere", "sphere", "overcast", "fog", "mist", "water simple",
		"crap water"
	};
	static char const *const folder_biome_words[] = {
		"sky_a", "sky_b", "sky_c", "sky_d", "canyon", "island",
		"snow", "swamp", "desert", "night", "day", "blue", "bloodgulch",
		"beavercreek", "sidewinder", "timberland", "icefields", "infinity"
	};
	int in_sky_folder;
	char const *sbase;
	char const *bbase;

	if (region_hints & SKY_REGION_HINT_DOME)
		return 1;
	in_sky_folder = (strstr(shader_path, "sky/") != NULL || strstr(shader_path, "skies/") != NULL ||
		strstr(bitmap_path, "sky/") != NULL || strstr(bitmap_path, "skies/") != NULL);
	sbase = sky_path_basename(shader_path);
	bbase = sky_path_basename(bitmap_path);
	if (sky_contains_any(sbase, dome_words, (int)(sizeof(dome_words) / sizeof(dome_words[0]))) ||
		sky_contains_any(bbase, dome_words, (int)(sizeof(dome_words) / sizeof(dome_words[0]))))
		return 1;
	if (in_sky_folder &&
		(sky_contains_token(sbase, "sky") || sky_contains_token(bbase, "sky") ||
		 sky_contains_any(sbase, folder_biome_words, (int)(sizeof(folder_biome_words) / sizeof(folder_biome_words[0]))) ||
		 sky_contains_any(bbase, folder_biome_words, (int)(sizeof(folder_biome_words) / sizeof(folder_biome_words[0])))))
		return 1;
	return 0;
}

/* Collect per-shader region hints across all sky model regions (ring, cloud, dome, stars, scenery). */
static void sky_collect_region_hints(
	struct model const *model,
	unsigned char out_hints[MAXIMUM_SHADERS_PER_MODEL])
{
	long region_count;
	long region_i;

	memset(out_hints, 0, MAXIMUM_SHADERS_PER_MODEL);
	if (!model || !model->regions.address || model->regions.count <= 0 ||
		!model->geometries.address || model->geometries.count <= 0)
		return;

	region_count = model->regions.count;
	if (region_count > MAXIMUM_REGIONS_PER_MODEL)
		region_count = MAXIMUM_REGIONS_PER_MODEL;

	for (region_i = 0; region_i < region_count; region_i++)
	{
		struct model_region const *region = TAG_BLOCK_GET_ELEMENT(
			&model->regions, region_i, struct model_region);
		char region_name[TAG_STRING_LENGTH + 1];
		unsigned char hint = 0;
		long perm_count;
		long perm_i;

		if (!region || !region->permutations.address || region->permutations.count <= 0)
			continue;
		sky_fold_path(region->name, region_name, sizeof(region_name));
		if (sky_contains_ring_token(region_name))
			hint |= SKY_REGION_HINT_RING;
		if (sky_is_scenery_name(region_name))
			hint |= SKY_REGION_HINT_SCENERY;
		if (sky_is_star_name(region_name))
			hint |= SKY_REGION_HINT_STAR;
		if (sky_is_cloud_name(region_name))
			hint |= SKY_REGION_HINT_CLOUD;
		if (strstr(region_name, "dome") != NULL || strstr(region_name, "skybox") != NULL ||
			strstr(region_name, "backdrop") != NULL || strstr(region_name, "atmosphere") != NULL ||
			strstr(region_name, "horizon") != NULL)
			hint |= SKY_REGION_HINT_DOME;
		if (!hint)
			continue;

		perm_count = region->permutations.count;
		if (perm_count > MAXIMUM_PERMUTATIONS_PER_MODEL_REGION)
			perm_count = MAXIMUM_PERMUTATIONS_PER_MODEL_REGION;

		for (perm_i = 0; perm_i < perm_count; perm_i++)
		{
			struct model_region_permutation const *perm = TAG_BLOCK_GET_ELEMENT(
				&region->permutations, perm_i, struct model_region_permutation);
			int lod;

			if (!perm)
				continue;
			for (lod = 0; lod < 5; lod++)
			{
				short geom_idx = perm->geometry_indices[lod];
				struct sky_planet_model_geometry const *geom;
				long part_count;
				long part_i;

				if (geom_idx < 0 || geom_idx >= model->geometries.count ||
					geom_idx >= MAXIMUM_GEOMETRIES_PER_MODEL)
					continue;
				geom = TAG_BLOCK_GET_ELEMENT(
					&model->geometries, geom_idx, struct sky_planet_model_geometry);
				if (!geom || !geom->parts.address || geom->parts.count <= 0)
					continue;

				part_count = geom->parts.count;
				if (part_count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY)
					part_count = MAXIMUM_PARTS_PER_MODEL_GEOMETRY;

				for (part_i = 0; part_i < part_count; part_i++)
				{
					struct sky_planet_model_geometry_part const *part = TAG_BLOCK_GET_ELEMENT(
						&geom->parts, part_i, struct sky_planet_model_geometry_part);

					if (part && part->shader_index >= 0 && part->shader_index < MAXIMUM_SHADERS_PER_MODEL)
						out_hints[part->shader_index] |= hint;
				}
			}
		}
	}
}

static int sky_classify_part_role(
	int body_kind,
	char const *shader_path,
	char const *bitmap_path,
	unsigned char region_hints,
	int sky_is_pure_space)
{
	char const *sbase = sky_path_basename(shader_path);

	if (body_kind != SKY_PLANET_KIND_NONE)
		return SKY_PART_ROLE_CELESTIAL;
	/* Horizon fog skirts / skybox fake water skirts (e.g. b30's "water simple" / "fog band")
	   must be replaced by physical horizon haze so they don't leave a white stripe across the ocean. */
	if (!sky_is_pure_space &&
		(strstr(shader_path, "water simple") != NULL || strstr(bitmap_path, "crap water") != NULL ||
		 strstr(sbase, "fog band") != NULL))
		return SKY_PART_ROLE_DOME;
	if ((region_hints & SKY_REGION_HINT_SCENERY) ||
		sky_is_scenery_name(shader_path) ||
		sky_is_scenery_name(bitmap_path))
		return SKY_PART_ROLE_SCENERY;
	/* Explicit star/space/nebula shader layers (but NOT daytime sky domes like "sky clear blue"
	   whose detail/secondary bitmap happens to reference a star twinkle texture). */
	if (((region_hints & SKY_REGION_HINT_STAR) ||
		 sky_is_star_name(sbase) ||
		 (sky_is_star_name(bitmap_path) && !sky_is_dome_name(shader_path, "", region_hints))) &&
		!sky_is_cloud_name(shader_path) &&
		!sky_is_cloud_name(bitmap_path))
		return SKY_PART_ROLE_STARS;
	if ((region_hints & SKY_REGION_HINT_CLOUD) ||
		sky_is_cloud_name(shader_path) ||
		sky_is_cloud_name(bitmap_path))
		return SKY_PART_ROLE_CLOUD;
	if (!sky_is_pure_space && sky_is_dome_name(shader_path, bitmap_path, region_hints))
		return SKY_PART_ROLE_DOME;
	return SKY_PART_ROLE_SCENERY;
}

/* Classify shader + stage-0 bitmap path:
   1 = Gas Giant, 2 = Rocky Moon, 3 = Halo Ring, 0 = neither */
static int sky_classify_body(char const *shader_path, char const *bitmap_path)
{
	static char const *const gas_include[] = { "threshold", "gas_giant", "gasgiant", "planet" };
	static char const *const gas_exclude[] = { "ring", "cloud", "star", "nebula", "sun", "halo", "dome", "horizon", "fog", "flare" };
	static char const *const moon_include[] = { "basis", "moon", "lunar" };
	static char const *const moon_exclude[] = { "ring", "cloud", "star", "flare" };

	/* Check moon first so "planets/basis" classifies as rocky moon rather than gas giant */
	if ((sky_contains_any(shader_path, moon_include, (int)(sizeof(moon_include) / sizeof(moon_include[0]))) ||
		sky_contains_any(bitmap_path, moon_include, (int)(sizeof(moon_include) / sizeof(moon_include[0])))) &&
		!sky_contains_any(shader_path, moon_exclude, (int)(sizeof(moon_exclude) / sizeof(moon_exclude[0]))) &&
		!sky_contains_any(bitmap_path, moon_exclude, (int)(sizeof(moon_exclude) / sizeof(moon_exclude[0]))))
	{
		return SKY_PLANET_KIND_ROCKY_MOON;
	}
	if ((sky_contains_any(shader_path, gas_include, (int)(sizeof(gas_include) / sizeof(gas_include[0]))) ||
		sky_contains_any(bitmap_path, gas_include, (int)(sizeof(gas_include) / sizeof(gas_include[0])))) &&
		!sky_contains_any(shader_path, gas_exclude, (int)(sizeof(gas_exclude) / sizeof(gas_exclude[0]))) &&
		!sky_contains_any(bitmap_path, gas_exclude, (int)(sizeof(gas_exclude) / sizeof(gas_exclude[0]))))
	{
		return SKY_PLANET_KIND_GAS_GIANT;
	}
	if ((sky_contains_ring_token(shader_path) ||
		sky_contains_ring_token(bitmap_path) ||
		sky_contains_halo_ring_name(shader_path) ||
		sky_contains_halo_ring_name(bitmap_path)) &&
		!sky_is_ring_excluded(shader_path, bitmap_path))
	{
		return SKY_PLANET_KIND_HALO_RING;
	}
	return SKY_PLANET_KIND_NONE;
}

static float sky_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/* Constant model-space UV aspect ratio |dP/du| / |dP/dv| computed once on CPU from the
   sky model's actual 3D vertices and UVs for `shader_index`, so stretched sky quads
   (e.g. Blood Gulch Basis moon) project as true-round circles in 3D without per-pixel
   view-dependent dFdx/dFdy warping or drift. Returns 0.0f if geometry cannot be read. */
static float sky_model_uv_aspect(
	struct model const *model,
	long shader_index,
	float u_scale,
	float v_scale)
{
	long geom_count;
	long geom_i;
	double sum_u = 0.0;
	double sum_v = 0.0;
	double sum_w = 0.0;
	float base_u;
	float base_v;

	if (!model || !model->geometries.address || model->geometries.count <= 0)
		return 0.0f;

	base_u = (fabsf(model->base_map_scale.i) > 1.0e-4f) ? model->base_map_scale.i : 1.0f;
	base_v = (fabsf(model->base_map_scale.j) > 1.0e-4f) ? model->base_map_scale.j : 1.0f;
	if (fabsf(u_scale) < 1.0e-4f)
		u_scale = 1.0f;
	if (fabsf(v_scale) < 1.0e-4f)
		v_scale = 1.0f;

	geom_count = model->geometries.count;
	if (geom_count > MAXIMUM_GEOMETRIES_PER_MODEL)
		geom_count = MAXIMUM_GEOMETRIES_PER_MODEL;

	for (geom_i = 0; geom_i < geom_count; geom_i++)
	{
		struct sky_planet_model_geometry const *geom = TAG_BLOCK_GET_ELEMENT(
			&model->geometries, geom_i, struct sky_planet_model_geometry);
		long part_count;
		long part_i;

		if (!geom || !geom->parts.address || geom->parts.count <= 0)
			continue;
		part_count = geom->parts.count;
		if (part_count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY)
			part_count = MAXIMUM_PARTS_PER_MODEL_GEOMETRY;

		for (part_i = 0; part_i < part_count; part_i++)
		{
			struct sky_planet_model_geometry_part const *part = TAG_BLOCK_GET_ELEMENT(
				&geom->parts, part_i, struct sky_planet_model_geometry_part);
			struct vertex_buffer const *vb;
			struct triangle_buffer const *tb;
			BYTE *vertices = NULL;
			BYTE *indices = NULL;
			unsigned short const *list;
			long index_count;
			long step;
			long idx;
			int is_compressed;

			if (!part || (long)part->shader_index != shader_index)
				continue;
			vb = &part->vertex_buffer;
			tb = &part->triangle_buffer;
			if (!vb->hardware_format || vb->count <= 0 || !tb->hardware_format || tb->count <= 0)
				continue;
			if (vb->type == _rasterizer_vertex_type_model_compressed)
				is_compressed = 1;
			else if (vb->type == _rasterizer_vertex_type_model_uncompressed)
				is_compressed = 0;
			else
				continue;
			if (tb->type == _triangle_buffer_type_precompiled_strip)
			{
				index_count = tb->count + 2;
				step = 1;
			}
			else if (tb->type == _triangle_buffer_type_triangles)
			{
				index_count = tb->count * 3;
				step = 3;
			}
			else
			{
				continue;
			}

			IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)vb->hardware_format, 0, 0, &vertices, D3DLOCK_READONLY);
			IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)tb->hardware_format, 0, 0, &indices, D3DLOCK_READONLY);
			if (!vertices || !indices)
			{
				if (vertices)
					IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)vb->hardware_format);
				if (indices)
					IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)tb->hardware_format);
				continue;
			}

			list = (unsigned short const *)indices;
			for (idx = 0; idx + 2 < index_count; idx += step)
			{
				unsigned short vi[3];
				float pos[3][3];
				float uv[3][2];
				float e1[3], e2[3];
				float du1, dv1, du2, dv2, det;
				float dpdu[3], dpdv[3];
				float lu, lv, wt;
				int c;

				vi[0] = list[idx];
				vi[1] = list[idx + 1];
				vi[2] = list[idx + 2];
				if (vi[0] == vi[1] || vi[1] == vi[2] || vi[0] == vi[2] ||
					(long)vi[0] >= vb->count || (long)vi[1] >= vb->count || (long)vi[2] >= vb->count)
					continue;

				for (c = 0; c < 3; c++)
				{
					if (is_compressed)
					{
						struct model_vertex_compressed const *v =
							((struct model_vertex_compressed const *)vertices) + vi[c];

						pos[c][0] = v->position.x;
						pos[c][1] = v->position.y;
						pos[c][2] = v->position.z;
						uv[c][0] = ((float)v->texcoord.x * (1.0f / 32767.0f)) * base_u * u_scale;
						uv[c][1] = ((float)v->texcoord.y * (1.0f / 32767.0f)) * base_v * v_scale;
					}
					else
					{
						struct model_vertex_uncompressed const *v =
							((struct model_vertex_uncompressed const *)vertices) + vi[c];

						pos[c][0] = v->position.x;
						pos[c][1] = v->position.y;
						pos[c][2] = v->position.z;
						uv[c][0] = v->texcoord.x * u_scale;
						uv[c][1] = v->texcoord.y * v_scale;
					}
				}

				e1[0] = pos[1][0] - pos[0][0];
				e1[1] = pos[1][1] - pos[0][1];
				e1[2] = pos[1][2] - pos[0][2];
				e2[0] = pos[2][0] - pos[0][0];
				e2[1] = pos[2][1] - pos[0][1];
				e2[2] = pos[2][2] - pos[0][2];
				du1 = uv[1][0] - uv[0][0];
				dv1 = uv[1][1] - uv[0][1];
				du2 = uv[2][0] - uv[0][0];
				dv2 = uv[2][1] - uv[0][1];
				det = du1 * dv2 - du2 * dv1;
				if (fabsf(det) <= 1.0e-7f)
					continue;

				dpdu[0] = (e1[0] * dv2 - e2[0] * dv1) / det;
				dpdu[1] = (e1[1] * dv2 - e2[1] * dv1) / det;
				dpdu[2] = (e1[2] * dv2 - e2[2] * dv1) / det;
				dpdv[0] = (e2[0] * du1 - e1[0] * du2) / det;
				dpdv[1] = (e2[1] * du1 - e1[1] * du2) / det;
				dpdv[2] = (e2[2] * du1 - e1[2] * du2) / det;
				lu = sqrtf(dpdu[0] * dpdu[0] + dpdu[1] * dpdu[1] + dpdu[2] * dpdu[2]);
				lv = sqrtf(dpdv[0] * dpdv[0] + dpdv[1] * dpdv[1] + dpdv[2] * dpdv[2]);
				if (lu <= 1.0e-6f || lv <= 1.0e-6f)
					continue;

				wt = fabsf(det);
				sum_u += (double)wt * (double)lu;
				sum_v += (double)wt * (double)lv;
				sum_w += (double)wt;
			}

			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)vb->hardware_format);
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)tb->hardware_format);
		}
	}

	if (sum_w <= 0.0 || sum_u <= 1.0e-6 || sum_v <= 1.0e-6)
		return 0.0f;
	return sky_clampf((float)(sum_u / sum_v), 0.25f, 4.0f);
}

/* Geometric below-horizon check on a sky model shader's 3D vertices:
   Skyboxes that model ground/terrain below the player (e.g. d20's swamp floor visible
   through the Truth & Reconciliation hull breach) sit strictly in the lower hemisphere
   and must be preserved as SKY_PART_ROLE_SCENERY instead of discarded as SKY_PART_ROLE_DOME. */
static int sky_model_shader_below_horizon(
	struct model const *model,
	long shader_index)
{
	long geom_count;
	long geom_i;
	float min_z = 1.0e30f;
	float max_z = -1.0e30f;
	float max_xy = 0.0f;
	long vert_total = 0;

	if (!model || !model->geometries.address || model->geometries.count <= 0)
		return 0;

	geom_count = model->geometries.count;
	if (geom_count > MAXIMUM_GEOMETRIES_PER_MODEL)
		geom_count = MAXIMUM_GEOMETRIES_PER_MODEL;

	for (geom_i = 0; geom_i < geom_count; geom_i++)
	{
		struct sky_planet_model_geometry const *geom = TAG_BLOCK_GET_ELEMENT(
			&model->geometries, geom_i, struct sky_planet_model_geometry);
		long part_count;
		long part_i;

		if (!geom || !geom->parts.address || geom->parts.count <= 0)
			continue;
		part_count = geom->parts.count;
		if (part_count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY)
			part_count = MAXIMUM_PARTS_PER_MODEL_GEOMETRY;

		for (part_i = 0; part_i < part_count; part_i++)
		{
			struct sky_planet_model_geometry_part const *part = TAG_BLOCK_GET_ELEMENT(
				&geom->parts, part_i, struct sky_planet_model_geometry_part);
			struct vertex_buffer const *vb;
			BYTE *vertices = NULL;
			long v_i;
			int is_compressed;

			if (!part || (long)part->shader_index != shader_index)
				continue;
			vb = &part->vertex_buffer;
			if (!vb->hardware_format || vb->count <= 0)
				continue;
			if (vb->type == _rasterizer_vertex_type_model_compressed)
				is_compressed = 1;
			else if (vb->type == _rasterizer_vertex_type_model_uncompressed)
				is_compressed = 0;
			else
				continue;

			IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)vb->hardware_format, 0, 0, &vertices, D3DLOCK_READONLY);
			if (!vertices)
				continue;

			for (v_i = 0; v_i < vb->count; v_i++)
			{
				float px, py, pz, rxy;

				if (is_compressed)
				{
					struct model_vertex_compressed const *v =
						((struct model_vertex_compressed const *)vertices) + v_i;
					px = v->position.x;
					py = v->position.y;
					pz = v->position.z;
				}
				else
				{
					struct model_vertex_uncompressed const *v =
						((struct model_vertex_uncompressed const *)vertices) + v_i;
					px = v->position.x;
					py = v->position.y;
					pz = v->position.z;
				}
				rxy = sqrtf(px * px + py * py);
				if (rxy > max_xy)
					max_xy = rxy;
				if (pz < min_z)
					min_z = pz;
				if (pz > max_z)
					max_z = pz;
				vert_total++;
			}

			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)vb->hardware_format);
		}
	}

	if (vert_total <= 0)
		return 0;
	/* Strictly below-horizon ground plane/terrain mesh (does not arch up into an overhead dome). */
	return (max_z <= 0.05f * max_xy && min_z < -0.02f * max_xy) ? 1 : 0;
}

/* One-time CPU bitmap analysis (< 0.2 ms per planet bitmap):
   Fits DISC vs SPHERE, (disc_cx, disc_cy, disc_ru, disc_rv), sun phase (lx, ly, lz),
   and gas-giant cloud band tilt (or moon deterministic seed). */
static void sky_analyze_bitmap(
	long bitmap_tag_index,
	int body_kind,
	unsigned long seed_hash,
	int *out_is_sphere,
	float *out_cx,
	float *out_cy,
	float *out_ru,
	float *out_rv,
	float out_sun[3],
	float *out_band_angle)
{
	struct bitmap_data *bitmap;
	DWORD const *texture;
	D3DLOCKED_RECT locked;
	struct xgpu_texture_description desc;
	DWORD *argb = NULL;
	float *lums = NULL;
	float *alphas = NULL;
	DWORD palette[256];
	unsigned long w, h, x, y, i;
	float corner_a_sum = 0.0f, corner_l_sum = 0.0f;
	unsigned long corner_n = 0;
	float peak_lum = 0.0f, alpha_min = 1.0f, alpha_max = 0.0f;
	float corner_a_mean, corner_l_mean;
	int is_disc = 1;
	int has_alpha_mask = 0;
	float disc_cx = 0.5f, disc_cy = 0.5f, disc_ru = 0.48f, disc_rv = 0.48f;
	float lx = -0.62f, ly = -0.35f, lz = 0.70f;
	float band_angle = 0.0f;
	unsigned long hist[64];
	unsigned long disc_count = 0;

	/* Sensible defaults if bitmap cannot be decoded */
	*out_is_sphere = 0;
	*out_cx = disc_cx;
	*out_cy = disc_cy;
	*out_ru = disc_ru;
	*out_rv = disc_rv;
	out_sun[0] = lx;
	out_sun[1] = ly;
	out_sun[2] = lz;
	*out_band_angle = (body_kind == SKY_PLANET_KIND_ROCKY_MOON) ?
		((float)(seed_hash & 0xFFFFUL) * (100.0f / 65536.0f)) : 0.0f;

	if (bitmap_tag_index == NONE)
		return;
	bitmap = bitmap_group_try_and_get_bitmap(bitmap_tag_index, 0);
	if (!bitmap || bitmap->type != 0 || bitmap->width <= 0 || bitmap->height <= 0 ||
		bitmap->width > 2048 || bitmap->height > 2048)
		return;
	texture = (DWORD const *)_texture_cache_bitmap_get_hardware_format(bitmap, TRUE, TRUE);
	if (!texture || !texture[1] || texture[1] == 0xffffffffUL || !texture[3])
		return;
	memset(&locked, 0, sizeof(locked));
	IDirect3DTexture8_LockRect((D3DTexture *)texture, 0, &locked, NULL, D3DLOCK_READONLY);
	if (!locked.pBits)
		return;
	memset(&desc, 0, sizeof(desc));
	xgpu_texture_describe(texture[3], texture[4], &desc);
	if (desc.cube_map || desc.depth > 1 || desc.width < 4 || desc.height < 4 ||
		desc.width > 2048 || desc.height > 2048)
		return;

	w = desc.width;
	h = desc.height;
	argb = (DWORD *)malloc((size_t)(w * h) * sizeof(DWORD));
	lums = (float *)malloc((size_t)(w * h) * sizeof(float));
	alphas = (float *)malloc((size_t)(w * h) * sizeof(float));
	if (!argb || !lums || !alphas)
	{
		free(argb);
		free(lums);
		free(alphas);
		return;
	}
	for (i = 0; i < 256; i++)
		palette[i] = (DWORD)global_vector_palette[i];
	if (desc.compressed)
		xgpu_texture_decode_dxt(&desc, 0, (unsigned char const *)locked.pBits, argb);
	else if (!xgpu_texture_decode_level(&desc, 0, (unsigned char const *)locked.pBits, palette, argb))
	{
		free(argb);
		free(lums);
		free(alphas);
		return;
	}

	/* Pass 1: luminance, alpha, corner stats */
	{
		unsigned long cw = w / 16;
		unsigned long ch = h / 16;

		if (cw < 2) cw = 2;
		if (ch < 2) ch = 2;
		if (cw > 8) cw = 8;
		if (ch > 8) ch = 8;

		for (y = 0; y < h; y++)
		{
			for (x = 0; x < w; x++)
			{
				DWORD p = argb[y * w + x];
				float a = (float)((p >> 24) & 0xFFu) * (1.0f / 255.0f);
				float r = (float)((p >> 16) & 0xFFu) * (1.0f / 255.0f);
				float g = (float)((p >> 8) & 0xFFu) * (1.0f / 255.0f);
				float b = (float)(p & 0xFFu) * (1.0f / 255.0f);
				float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;

				lums[y * w + x] = lum;
				alphas[y * w + x] = a;
				if (lum > peak_lum)
					peak_lum = lum;
				if (a < alpha_min)
					alpha_min = a;
				if (a > alpha_max)
					alpha_max = a;
				if ((x < cw || x >= w - cw) && (y < ch || y >= h - ch))
				{
					corner_a_sum += a;
					corner_l_sum += lum;
					corner_n++;
				}
			}
		}
	}

	corner_a_mean = corner_n ? (corner_a_sum / (float)corner_n) : 1.0f;
	corner_l_mean = corner_n ? (corner_l_sum / (float)corner_n) : 0.0f;
	has_alpha_mask = (corner_a_mean < 0.30f && alpha_max > 0.70f);

	/* DISC if corners are transparent OR dark relative to planet peak */
	{
		float dark_thresh = peak_lum * 0.14f;

		if (dark_thresh < 0.08f)
			dark_thresh = 0.08f;
		is_disc = (corner_a_mean < 0.25f || corner_l_mean < dark_thresh);
	}

	if (!is_disc)
	{
		*out_is_sphere = 1;
		disc_cx = 0.5f;
		disc_cy = 0.5f;
		disc_ru = 0.5f;
		disc_rv = 0.5f;
	}
	else
	{
		float u_min = 1.0f, u_max = 0.0f, v_min = 1.0f, v_max = 0.0f;
		float lum_thresh = corner_l_mean + (peak_lum - corner_l_mean) * 0.06f;
		unsigned long mask_count = 0;

		if (lum_thresh < corner_l_mean + 0.03f)
			lum_thresh = corner_l_mean + 0.03f;

		for (y = 0; y < h; y++)
		{
			float v = ((float)y + 0.5f) / (float)h;
			for (x = 0; x < w; x++)
			{
				float a = alphas[y * w + x];
				float lum = lums[y * w + x];
				int inside = has_alpha_mask ? (a > 0.20f) : (lum > lum_thresh);

				if (inside)
				{
					float u = ((float)x + 0.5f) / (float)w;

					if (u < u_min) u_min = u;
					if (u > u_max) u_max = u;
					if (v < v_min) v_min = v;
					if (v > v_max) v_max = v;
					mask_count++;
				}
			}
		}

		if (mask_count >= 16 && u_max > u_min && v_max > v_min)
		{
			float span_u = u_max - u_min;
			float span_v = v_max - v_min;
			float span_u_px = span_u * (float)w;
			float span_v_px = span_v * (float)h;
			float min_px = span_u_px < span_v_px ? span_u_px : span_v_px;
			float max_px = span_u_px > span_v_px ? span_u_px : span_v_px;

			if (has_alpha_mask)
			{
				/* Alpha channel outlines the full disc (lit + dark side): preserve exact UV radii */
				disc_cx = 0.5f * (u_min + u_max);
				disc_cy = 0.5f * (v_min + v_max);
				disc_ru = 0.5f * span_u;
				disc_rv = 0.5f * span_v;
			}
			else if (min_px >= 0.80f * max_px)
			{
				/* Full/gibbous lit disc on black background: fit pixel-circular radius (handles w != h) */
				float r_px = 0.25f * (span_u_px + span_v_px);

				disc_cx = 0.5f * (u_min + u_max);
				disc_cy = 0.5f * (v_min + v_max);
				disc_ru = r_px / (float)w;
				disc_rv = r_px / (float)h;
			}
			else
			{
				/* Additive crescent on black background: fit outer rim in pixel-isotropic space */
				float max_wh = (float)(w > h ? w : h);
				float scale_u = (float)w / max_wh;
				float scale_v = (float)h / max_wh;
				float r_max = 0.0f;
				float r_fit;
				unsigned long r_hist[64];
				unsigned long total_lit = 0;

				memset(r_hist, 0, sizeof(r_hist));
				for (y = 0; y < h; y++)
				{
					float v = ((float)y + 0.5f) / (float)h;
					for (x = 0; x < w; x++)
					{
						if (lums[y * w + x] > lum_thresh)
						{
							float u = ((float)x + 0.5f) / (float)w;
							float du = (u - 0.5f) * scale_u;
							float dv = (v - 0.5f) * scale_v;
							float rr = sqrtf(du * du + dv * dv);
							int bin = (int)(rr * 126.0f);

							if (bin < 0) bin = 0;
							if (bin > 63) bin = 63;
							r_hist[bin]++;
							total_lit++;
							if (rr > r_max) r_max = rr;
						}
					}
				}
				disc_cx = 0.5f;
				disc_cy = 0.5f;
				r_fit = r_max;
				if (total_lit > 32)
				{
					unsigned long target = (total_lit * 98UL) / 100UL;
					unsigned long acc = 0;
					int bin;

					for (bin = 0; bin < 64; bin++)
					{
						acc += r_hist[bin];
						if (acc >= target)
						{
							r_fit = ((float)bin + 0.5f) / 126.0f;
							break;
						}
					}
				}
				disc_ru = r_fit / scale_u;
				disc_rv = r_fit / scale_v;
			}
		}

		disc_cx = sky_clampf(disc_cx, 0.15f, 0.85f);
		disc_cy = sky_clampf(disc_cy, 0.15f, 0.85f);
		disc_ru = sky_clampf(disc_ru, 0.15f, 0.495f);
		disc_rv = sky_clampf(disc_rv, 0.15f, 0.495f);
	}

	/* Pass 2: Build disc luminance histogram for dark-floor estimation */
	memset(hist, 0, sizeof(hist));
	for (y = 0; y < h; y++)
	{
		float v = ((float)y + 0.5f) / (float)h;
		for (x = 0; x < w; x++)
		{
			float u = ((float)x + 0.5f) / (float)w;
			float dx = (u - disc_cx) / disc_ru;
			float dy = (v - disc_cy) / disc_rv;

			if (!is_disc || (dx * dx + dy * dy <= 0.94f))
			{
				int bin = (int)(lums[y * w + x] * 63.0f + 0.5f);

				if (bin < 0) bin = 0;
				if (bin > 63) bin = 63;
				hist[bin]++;
				disc_count++;
			}
		}
	}

	/* Fit sun phase direction (lx, ly, lz) from luminance-weighted centroid & lit area fraction */
	if (disc_count > 16)
	{
		float dark_floor = 0.0f;
		float max_excess = 0.0f;
		float sum_x = 0.0f, sum_y = 0.0f, sum_w = 0.0f;
		unsigned long acc = 0;
		unsigned long floor_target = (disc_count * 12UL) / 100UL;
		unsigned long lit_count = 0;
		int bin;

		for (bin = 0; bin < 64; bin++)
		{
			acc += hist[bin];
			if (acc >= floor_target)
			{
				dark_floor = (float)bin / 63.0f;
				break;
			}
		}

		for (y = 0; y < h; y++)
		{
			float v = ((float)y + 0.5f) / (float)h;
			for (x = 0; x < w; x++)
			{
				float u = ((float)x + 0.5f) / (float)w;
				float dx = (u - disc_cx) / disc_ru;
				float dy = (v - disc_cy) / disc_rv;

				if (!is_disc || (dx * dx + dy * dy <= 0.94f))
				{
					float excess = lums[y * w + x] - dark_floor;

					if (excess > max_excess)
						max_excess = excess;
				}
			}
		}

		if (max_excess > 0.02f)
		{
			float lit_cut = max_excess * 0.24f;

			for (y = 0; y < h; y++)
			{
				float v = ((float)y + 0.5f) / (float)h;
				for (x = 0; x < w; x++)
				{
					float u = ((float)x + 0.5f) / (float)w;
					float dx = (u - disc_cx) / disc_ru;
					float dy = (v - disc_cy) / disc_rv;

					if (!is_disc || (dx * dx + dy * dy <= 0.94f))
					{
						float excess = lums[y * w + x] - dark_floor;

						if (excess > 0.0f)
						{
							sum_x += dx * excess;
							sum_y += dy * excess;
							sum_w += excess;
							if (excess > lit_cut)
								lit_count++;
						}
					}
				}
			}
		}

		if (sum_w > 1.0e-5f)
		{
			float mx = sum_x / sum_w;
			float my = sum_y / sum_w;
			float mlen = sqrtf(mx * mx + my * my);
			float lit_frac = (float)lit_count / (float)disc_count;
			float dir_x = -0.62f, dir_y = -0.35f;
			float xy_scale;

			if (mlen > 0.015f)
			{
				dir_x = mx / mlen;
				dir_y = my / mlen;
			}
			else
			{
				float dn = sqrtf(dir_x * dir_x + dir_y * dir_y);

				dir_x /= dn;
				dir_y /= dn;
			}
			/* Visible lit area fraction of a sphere is (1 + lz) / 2 */
			lz = sky_clampf(2.0f * lit_frac - 1.0f, -0.78f, 0.85f);
			xy_scale = sqrtf(sky_clampf(1.0f - lz * lz, 0.04f, 1.0f));
			lx = dir_x * xy_scale;
			ly = dir_y * xy_scale;
			{
				float inv_len = 1.0f / sqrtf(lx * lx + ly * ly + lz * lz);

				lx *= inv_len;
				ly *= inv_len;
				lz *= inv_len;
			}
		}

		/* Pass 3: Gas-giant cloud band tilt from high-pass 2D gradient structure tensor */
		if (body_kind == SKY_PLANET_KIND_GAS_GIANT && w >= 8 && h >= 8)
		{
			double jxx = 0.0, jxy = 0.0, jyy = 0.0;
			unsigned long step = w >= 256 ? 2 : 1;
			unsigned long hp_r = w >= 256 ? 4 : 2;
			float lit_cut = max_excess * 0.16f;

			for (y = hp_r + 1; y + hp_r + 1 < h; y += step)
			{
				float v = ((float)y + 0.5f) / (float)h;
				for (x = hp_r + 1; x + hp_r + 1 < w; x += step)
				{
					float u = ((float)x + 0.5f) / (float)w;
					float dx = (u - disc_cx) / disc_ru;
					float dy = (v - disc_cy) / disc_rv;
					float excess;

					if (is_disc && (dx * dx + dy * dy > 0.72f))
						continue;
					excess = lums[y * w + x] - dark_floor;
					if (excess < lit_cut)
						continue;
					{
						/* Band-pass finite differences reject low-frequency sun phase shading */
						float gx_fine = lums[y * w + (x + 1)] - lums[y * w + (x - 1)];
						float gy_fine = lums[(y + 1) * w + x] - lums[(y - 1) * w + x];
						float gx_wide = (lums[y * w + (x + hp_r)] - lums[y * w + (x - hp_r)]) / (float)hp_r;
						float gy_wide = (lums[(y + hp_r) * w + x] - lums[(y - hp_r) * w + x]) / (float)hp_r;
						float gx = gx_fine - gx_wide;
						float gy = gy_fine - gy_wide;
						double wt = (double)excess;

						jxx += wt * (double)(gx * gx);
						jxy += wt * (double)(gx * gy);
						jyy += wt * (double)(gy * gy);
					}
				}
			}
			if (jxx + jyy > 1.0e-8)
			{
				/* Dominant gradient is perpendicular to zonal bands */
				float grad_angle = 0.5f * atan2f((float)(2.0 * jxy), (float)(jxx - jyy));

				band_angle = grad_angle + SKY_PLANET_HALF_PI;
				while (band_angle > SKY_PLANET_HALF_PI)
					band_angle -= SKY_PLANET_PI;
				while (band_angle < -SKY_PLANET_HALF_PI)
					band_angle += SKY_PLANET_PI;
			}
		}
	}

	free(argb);
	free(lums);
	free(alphas);

	*out_cx = disc_cx;
	*out_cy = disc_cy;
	*out_ru = disc_ru;
	*out_rv = disc_rv;
	out_sun[0] = lx;
	out_sun[1] = ly;
	out_sun[2] = lz;
	if (body_kind == SKY_PLANET_KIND_GAS_GIANT)
		*out_band_angle = band_angle;
}

/* One-time CPU bitmap analysis for Halo ring sky strips:
   Determines whether the strip runs along U (horizontal) or V (vertical),
   active band bounds [band_min, band_max] across the ring width, aspect ratio
   along-vs-across for isotropic procedural features, alpha-border status, and
   mean ring luminance for daytime vs twilight/night calibration. */
static void sky_analyze_ring_bitmap(
	long bitmap_tag_index,
	unsigned long seed_hash,
	int *out_is_vertical,
	float *out_band_min,
	float *out_band_max,
	float *out_aspect,
	float *out_has_alpha_edge,
	float *out_mean_lum,
	float *out_seed)
{
	struct bitmap_data *bitmap;
	DWORD const *texture;
	D3DLOCKED_RECT locked;
	struct xgpu_texture_description desc;
	DWORD *argb = NULL;
	float *lums = NULL;
	float *alphas = NULL;
	DWORD palette[256];
	unsigned long w, h, x, y, i;
	float peak_lum = 0.0f, alpha_max = 0.0f;
	float tb_alpha_sum = 0.0f, lr_alpha_sum = 0.0f;
	float tb_lum_sum = 0.0f, lr_lum_sum = 0.0f;
	float tb_alpha, lr_alpha, tb_lum, lr_lum;
	int is_vertical = 0;
	float band_min = 0.0f, band_max = 1.0f;
	float has_alpha_edge = 0.0f;
	float mean_lum = 0.45f;
	float aspect = 4.0f;

	*out_is_vertical = 0;
	*out_band_min = band_min;
	*out_band_max = band_max;
	*out_aspect = aspect;
	*out_has_alpha_edge = has_alpha_edge;
	*out_mean_lum = mean_lum;
	*out_seed = (float)(seed_hash & 0xFFFFUL) * (100.0f / 65536.0f);

	if (bitmap_tag_index == NONE)
		return;
	bitmap = bitmap_group_try_and_get_bitmap(bitmap_tag_index, 0);
	if (!bitmap || bitmap->type != 0 || bitmap->width <= 0 || bitmap->height <= 0 ||
		bitmap->width > 2048 || bitmap->height > 2048)
		return;
	texture = (DWORD const *)_texture_cache_bitmap_get_hardware_format(bitmap, TRUE, TRUE);
	if (!texture || !texture[1] || texture[1] == 0xffffffffUL || !texture[3])
		return;
	memset(&locked, 0, sizeof(locked));
	IDirect3DTexture8_LockRect((D3DTexture *)texture, 0, &locked, NULL, D3DLOCK_READONLY);
	if (!locked.pBits)
		return;
	memset(&desc, 0, sizeof(desc));
	xgpu_texture_describe(texture[3], texture[4], &desc);
	if (desc.cube_map || desc.depth > 1 || desc.width < 4 || desc.height < 4 ||
		desc.width > 2048 || desc.height > 2048)
		return;

	w = desc.width;
	h = desc.height;
	argb = (DWORD *)malloc((size_t)(w * h) * sizeof(DWORD));
	lums = (float *)malloc((size_t)(w * h) * sizeof(float));
	alphas = (float *)malloc((size_t)(w * h) * sizeof(float));
	if (!argb || !lums || !alphas)
	{
		free(argb);
		free(lums);
		free(alphas);
		return;
	}
	for (i = 0; i < 256; i++)
		palette[i] = (DWORD)global_vector_palette[i];
	if (desc.compressed)
		xgpu_texture_decode_dxt(&desc, 0, (unsigned char const *)locked.pBits, argb);
	else if (!xgpu_texture_decode_level(&desc, 0, (unsigned char const *)locked.pBits, palette, argb))
	{
		free(argb);
		free(lums);
		free(alphas);
		return;
	}

	/* Pass 1: luminance, alpha, and border averages */
	for (y = 0; y < h; y++)
	{
		for (x = 0; x < w; x++)
		{
			DWORD p = argb[y * w + x];
			float a = (float)((p >> 24) & 0xFFu) * (1.0f / 255.0f);
			float r = (float)((p >> 16) & 0xFFu) * (1.0f / 255.0f);
			float g = (float)((p >> 8) & 0xFFu) * (1.0f / 255.0f);
			float b = (float)(p & 0xFFu) * (1.0f / 255.0f);
			float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;

			lums[y * w + x] = lum;
			alphas[y * w + x] = a;
			if (lum > peak_lum)
				peak_lum = lum;
			if (a > alpha_max)
				alpha_max = a;
			if (y == 0 || y == h - 1)
			{
				tb_alpha_sum += a;
				tb_lum_sum += lum;
			}
			if (x == 0 || x == w - 1)
			{
				lr_alpha_sum += a;
				lr_lum_sum += lum;
			}
		}
	}

	tb_alpha = tb_alpha_sum / (float)(2UL * w);
	lr_alpha = lr_alpha_sum / (float)(2UL * h);
	tb_lum = tb_lum_sum / (float)(2UL * w);
	lr_lum = lr_lum_sum / (float)(2UL * h);

	/* Determine dominant strip axis (circumference along U vs along V) */
	if (tb_alpha < 0.30f && lr_alpha > 0.55f)
		is_vertical = 0;
	else if (lr_alpha < 0.30f && tb_alpha > 0.55f)
		is_vertical = 1;
	else if (w >= h * 2)
		is_vertical = 0;
	else if (h >= w * 2)
		is_vertical = 1;
	else
	{
		/* Near-square bitmap: compare cross-axis gradient energy and seamless wrap error */
		double gx2 = 0.0, gy2 = 0.0;
		double wrap_u_err = 0.0, wrap_v_err = 0.0;

		for (y = 1; y + 1 < h; y++)
		{
			for (x = 1; x + 1 < w; x++)
			{
				float dlx = lums[y * w + (x + 1)] - lums[y * w + (x - 1)];
				float dly = lums[(y + 1) * w + x] - lums[(y - 1) * w + x];
				float dax = alphas[y * w + (x + 1)] - alphas[y * w + (x - 1)];
				float day = alphas[(y + 1) * w + x] - alphas[(y - 1) * w + x];

				gx2 += (double)(dlx * dlx + 4.0f * dax * dax);
				gy2 += (double)(dly * dly + 4.0f * day * day);
			}
		}
		for (y = 0; y < h; y++)
		{
			float du = lums[y * w] - lums[y * w + (w - 1)];

			wrap_u_err += (double)(du < 0.0f ? -du : du);
		}
		for (x = 0; x < w; x++)
		{
			float dv = lums[x] - lums[(h - 1) * w + x];

			wrap_v_err += (double)(dv < 0.0f ? -dv : dv);
		}
		wrap_u_err /= (double)h;
		wrap_v_err /= (double)w;

		if (gx2 > gy2 * 1.15)
			is_vertical = 1;
		else if (gy2 > gx2 * 1.15)
			is_vertical = 0;
		else
			is_vertical = (wrap_v_err < wrap_u_err) ? 1 : 0;
	}

	/* Pass 2: across-width active band bounds & mean ring luminance */
	{
		float edge_alpha = is_vertical ? lr_alpha : tb_alpha;
		float edge_lum = is_vertical ? lr_lum : tb_lum;
		unsigned long across_n = is_vertical ? w : h;
		unsigned long along_n = is_vertical ? h : w;
		int use_alpha_bounds = (edge_alpha < 0.30f && alpha_max > 0.70f) ? 1 : 0;
		int use_lum_bounds = (!use_alpha_bounds && edge_lum < 0.04f && peak_lum > 0.15f) ? 1 : 0;
		unsigned long first_active = across_n;
		unsigned long last_active = 0;
		unsigned long slice_i, pos_i;
		double lum_sum = 0.0, lum_w = 0.0;

		has_alpha_edge = use_alpha_bounds ? 1.0f : 0.0f;

		if (use_alpha_bounds || use_lum_bounds)
		{
			for (slice_i = 0; slice_i < across_n; slice_i++)
			{
				float acc = 0.0f;
				float mean_val;

				for (pos_i = 0; pos_i < along_n; pos_i++)
				{
					unsigned long idx = is_vertical ? (pos_i * w + slice_i) : (slice_i * w + pos_i);

					acc += use_alpha_bounds ? alphas[idx] : lums[idx];
				}
				mean_val = acc / (float)along_n;
				if (mean_val > (use_alpha_bounds ? 0.12f : 0.03f))
				{
					if (slice_i < first_active)
						first_active = slice_i;
					last_active = slice_i;
				}
			}
			if (first_active <= last_active && first_active < across_n)
			{
				band_min = (float)first_active / (float)across_n;
				band_max = (float)(last_active + 1UL) / (float)across_n;
				if (band_max - band_min < 0.08f)
				{
					band_min = 0.0f;
					band_max = 1.0f;
				}
			}
		}

		for (slice_i = 0; slice_i < across_n; slice_i++)
		{
			float coord = ((float)slice_i + 0.5f) / (float)across_n;

			if (coord < band_min || coord > band_max)
				continue;
			for (pos_i = 0; pos_i < along_n; pos_i++)
			{
				unsigned long idx = is_vertical ? (pos_i * w + slice_i) : (slice_i * w + pos_i);
				float wt = use_alpha_bounds ? alphas[idx] : 1.0f;

				if (wt > 0.05f)
				{
					lum_sum += (double)(lums[idx] * wt);
					lum_w += (double)wt;
				}
			}
		}
		if (lum_w > 1.0)
			mean_lum = sky_clampf((float)(lum_sum / lum_w), 0.06f, 0.95f);

		{
			float along_px = (float)along_n;
			float across_px = (float)across_n * (band_max - band_min);

			aspect = sky_clampf(along_px / (across_px > 1.0f ? across_px : 1.0f), 0.5f, 16.0f);
		}
	}

	free(argb);
	free(lums);
	free(alphas);

	*out_is_vertical = is_vertical;
	*out_band_min = band_min;
	*out_band_max = band_max;
	*out_aspect = aspect;
	*out_has_alpha_edge = has_alpha_edge;
	*out_mean_lum = mean_lum;
}

static int sky_shader_already_registered(const void *shader)
{
	int i;

	for (i = 0; i < sky_planet_count; i++)
	{
		if (sky_planet_entries[i].shader == shader)
			return 1;
	}
	return 0;
}

/* ---------- public code */

/* Exact transparent projection sheets. The chip and effect volumes
 * are separate materials. Drop these pointers on every unload. */
static void const *projection_sheets[2];

int halo_projection_sheet(void const *shader)
{
    if (!shader) return 0;
    if (shader == projection_sheets[0]) return 1;
    if (shader == projection_sheets[1]) return 2;
    return 0;
}

void sky_planets_tags_unloaded(void)
{
    memset(projection_sheets, 0, sizeof(projection_sheets));
	sky_planet_count = 0;
	memset(sky_planet_entries, 0, sizeof(sky_planet_entries));
	memset(sky_atmo_summaries, 0, sizeof(sky_atmo_summaries));
	sky_atmo_last_sky_index = NONE;
}

void sky_planets_tags_loaded(void)
{
	char const *sp_env = getenv("HALO_SKY_PLANETS");
	int enhance_planets = !(sp_env && sp_env[0] == '0');
	struct scenario const *scenario = NULL;
	long tag_i;
	long sky_i;
	char summary[512];
	size_t summary_len = 0;
	int planet_enhanced_count = 0;

	sky_planets_tags_unloaded();
	sky_atmo_map_gen++;
	if (!global_tag_instances || global_tag_count <= 0)
		return;

	for (tag_i = 0; tag_i < global_tag_count; tag_i++)
	{
		char path[256];
		if (global_tag_instances[tag_i].group_tag != 'sotr')
			continue;
		sky_fold_path(global_tag_instances[tag_i].name, path, sizeof(path));
		if (!strcmp(path, "characters/cortana/shaders/cortana_body"))
			projection_sheets[0] = global_tag_instances[tag_i].base_address;
		else if (!strcmp(path, "characters/cortana/shaders/cortana_hair"))
			projection_sheets[1] = global_tag_instances[tag_i].base_address;
	}

	/* Find the loaded scenario tag (global_scenario is not assigned until after scenario_tags_load returns) */
	for (tag_i = 0; tag_i < global_tag_count; tag_i++)
	{
		if (global_tag_instances[tag_i].group_tag == SCENARIO_TAG &&
			global_tag_instances[tag_i].base_address)
		{
			scenario = (struct scenario const *)global_tag_instances[tag_i].base_address;
			break;
		}
	}
	if (!scenario || scenario->sky_references.count <= 0 || !scenario->sky_references.address)
		return;

	summary[0] = '\0';

	for (sky_i = 0; sky_i < scenario->sky_references.count; sky_i++)
	{
		struct tag_reference const *sky_ref = TAG_BLOCK_GET_ELEMENT(
			&scenario->sky_references, sky_i, struct tag_reference);
		struct sky_planet_sky_tag const *sky_tag;
		struct model const *model;
		char sky_path[SKY_PLANETS_PATH_MAX];
		unsigned char region_hints[MAXIMUM_SHADERS_PER_MODEL];
		int sky_is_space = 0;
		int sky_is_pure_space = 0;
		struct sky_atmo_summary *atmo_sum = (sky_i < SKY_ATMO_MAX_SKIES) ? &sky_atmo_summaries[sky_i] : NULL;
		long shader_i;

		if (!sky_ref || sky_ref->index == NONE)
			continue;
		sky_tag = (struct sky_planet_sky_tag const *)sky_tag_try_get(SKY_DEFINITION_TAG, sky_ref->index);
		if (!sky_tag || sky_tag->model.index == NONE)
			continue;
		model = (struct model const *)sky_tag_try_get(MODELS_GROUP_TAG, sky_tag->model.index);
		if (!model || model->shaders.count <= 0 || !model->shaders.address)
			continue;

		sky_collect_region_hints(model, region_hints);

		sky_fold_path(sky_tag_try_name(sky_ref->index), sky_path, sizeof(sky_path));
		if (strstr(sky_path, "space") != NULL ||
			strstr(sky_path, "galaxy") != NULL ||
			strstr(sky_path, "orbit") != NULL ||
			strstr(sky_path, "void") != NULL ||
			strstr(sky_path, "boarding") != NULL)
		{
			sky_is_pure_space = (sky_tag->outdoor_ambient_radiosity_power <= 0.08f) ? 1 : 0;
		}
		if (sky_is_pure_space ||
			sky_tag->outdoor_ambient_radiosity_power <= 0.05f ||
			strstr(sky_path, "night") != NULL ||
			strstr(sky_path, "dusk") != NULL ||
			strstr(sky_path, "twilight") != NULL)
		{
			sky_is_space = 1;
		}

		if (atmo_sum)
		{
			atmo_sum->valid = 1;
			atmo_sum->is_space_sky = sky_is_pure_space;
			if (strstr(sky_path, "night") != NULL || strstr(sky_path, "midnight") != NULL ||
				strstr(sky_path, "moon") != NULL)
				atmo_sum->is_night_hint = 1;
			if (strstr(sky_path, "dusk") != NULL || strstr(sky_path, "twilight") != NULL ||
				strstr(sky_path, "sunset") != NULL || strstr(sky_path, "sunrise") != NULL ||
				strstr(sky_path, "dawn") != NULL || strstr(sky_path, "evening") != NULL)
				atmo_sum->is_dusk_hint = 1;
			if (strstr(sky_path, "overcast") != NULL || strstr(sky_path, "storm") != NULL ||
				strstr(sky_path, "swamp") != NULL || strstr(sky_path, "rain") != NULL ||
				strstr(sky_path, "mist") != NULL)
				atmo_sum->is_overcast_hint = 1;
			if (strstr(sky_path, "wispy") != NULL || strstr(sky_path, "desert") != NULL ||
				strstr(sky_path, "arid") != NULL)
				atmo_sum->is_wispy_hint = 1;

			/* Curated Halo 'sky ' tag archetype classification (with programmatic fallback for CE/mods) */
			atmo_sum->archetype = WORLD_RT_SKY_ATMO_ARCH_TEMPERATE;
			if (strstr(sky_path, "a50") != NULL || strstr(sky_path, "dusk") != NULL ||
				strstr(sky_path, "twilight") != NULL || strstr(sky_path, "sunset") != NULL ||
				strstr(sky_path, "dawn") != NULL || strstr(sky_path, "evening") != NULL)
				atmo_sum->archetype = WORLD_RT_SKY_ATMO_ARCH_TWILIGHT;
			else if (strstr(sky_path, "c20") != NULL || strstr(sky_path, "c10") != NULL ||
				strstr(sky_path, "swamp") != NULL || strstr(sky_path, "overcast") != NULL ||
				strstr(sky_path, "storm") != NULL || strstr(sky_path, "mist") != NULL)
				atmo_sum->archetype = WORLD_RT_SKY_ATMO_ARCH_SWAMP;
			else if (strstr(sky_path, "b40") != NULL || strstr(sky_path, "c40") != NULL ||
				strstr(sky_path, "snow") != NULL || strstr(sky_path, "ice") != NULL ||
				strstr(sky_path, "sidewinder") != NULL || strstr(sky_path, "night") != NULL ||
				strstr(sky_path, "midnight") != NULL)
				atmo_sum->archetype = WORLD_RT_SKY_ATMO_ARCH_ALPINE;
			else if (strstr(sky_path, "desert") != NULL || strstr(sky_path, "blood") != NULL ||
				strstr(sky_path, "canyon") != NULL || strstr(sky_path, "arid") != NULL ||
				strstr(sky_path, "gephy") != NULL)
				atmo_sum->archetype = WORLD_RT_SKY_ATMO_ARCH_DESERT;
			else if (strstr(sky_path, "clear afternoon") != NULL || strstr(sky_path, "b30") != NULL ||
				strstr(sky_path, "a30") != NULL || strstr(sky_path, "deathisland") != NULL ||
				strstr(sky_path, "sky_halo") != NULL)
				atmo_sum->archetype = WORLD_RT_SKY_ATMO_ARCH_TROPICAL;
		}

		for (shader_i = 0; shader_i < model->shaders.count && sky_planet_count < SKY_PLANETS_MAX; shader_i++)
		{
			struct sky_planet_model_shader_ref const *sref = TAG_BLOCK_GET_ELEMENT(
				&model->shaders, shader_i, struct sky_planet_model_shader_ref);
			struct shader const *shader;
			char shader_path[SKY_PLANETS_PATH_MAX];
			char bitmap_path[SKY_PLANETS_PATH_MAX];
			long stage0_bitmap = NONE;
			float stage0_u_scale = 1.0f;
			float stage0_v_scale = 1.0f;
			int has_stage1_mask = 0;
			int chicago_alpha_uses_s1 = 1;
			unsigned char r_hints = (shader_i < MAXIMUM_SHADERS_PER_MODEL) ? region_hints[shader_i] : 0;
			int body_kind;
			int part_role;
			int is_sphere = 0;
			int is_space = sky_is_space;
			unsigned int kind_code;
			float disc_cx, disc_cy, disc_ru, disc_rv;
			float sun_dir[3];
			float band_angle;
			int ring_is_vertical = 0;
			float ring_band_min = 0.0f, ring_band_max = 1.0f;
			float ring_aspect = 4.0f, ring_has_alpha_edge = 0.0f, ring_mean_lum = 0.45f, ring_seed = 0.0f;
			unsigned long seed_hash;
			struct sky_planet_entry *entry;

			if (!sref || sref->shader.index == NONE)
				continue;
			shader = (struct shader const *)sky_tag_try_get(SHADER_DEFINITION_TAG, sref->shader.index);
			if (!shader)
				continue;

			if (shader->base.type == _sky_planet_shader_model)
			{
				struct sky_planet_shader_model const *sm = (struct sky_planet_shader_model const *)shader;

				stage0_bitmap = sm->base_map.index;
				stage0_u_scale = sm->map_u_scale;
				stage0_v_scale = sm->map_v_scale;
			}
			else if (shader->base.type == _sky_planet_shader_generic)
			{
				struct sky_planet_shader_transparent const *st = (struct sky_planet_shader_transparent const *)shader;

				if (st->maps.count > 0 && st->maps.address)
				{
					struct sky_planet_generic_map const *m0 = TAG_BLOCK_GET_ELEMENT(
						&st->maps, 0, struct sky_planet_generic_map);

					stage0_bitmap = m0->map.index;
					stage0_u_scale = m0->map_u_scale;
					stage0_v_scale = m0->map_v_scale;
					if (st->maps.count >= 2)
					{
						struct sky_planet_generic_map const *m1 = TAG_BLOCK_GET_ELEMENT(
							&st->maps, 1, struct sky_planet_generic_map);

						if (m1->map.index != NONE)
							has_stage1_mask = 1;
					}
				}
			}
			else if (shader->base.type == _sky_planet_shader_chicago)
			{
				struct sky_planet_shader_transparent const *st = (struct sky_planet_shader_transparent const *)shader;

				if (st->maps.count > 0 && st->maps.address)
				{
					struct sky_planet_chicago_map const *m0 = TAG_BLOCK_GET_ELEMENT(
						&st->maps, 0, struct sky_planet_chicago_map);

					stage0_bitmap = m0->map.index;
					stage0_u_scale = m0->map_u_scale;
					stage0_v_scale = m0->map_v_scale;
					chicago_alpha_uses_s1 = (m0->alpha_function != 0) ? 1 : 0;
					if (st->maps.count >= 2)
					{
						struct sky_planet_chicago_map const *m1 = TAG_BLOCK_GET_ELEMENT(
							&st->maps, 1, struct sky_planet_chicago_map);

						if (m1->map.index != NONE)
							has_stage1_mask = 1;
					}
				}
			}

			sky_fold_path(sky_tag_try_name(sref->shader.index), shader_path, sizeof(shader_path));
			sky_fold_path(stage0_bitmap != NONE ? sky_tag_try_name(stage0_bitmap) : "", bitmap_path, sizeof(bitmap_path));

			body_kind = sky_classify_body(shader_path, bitmap_path);
			if (body_kind == SKY_PLANET_KIND_NONE &&
				(r_hints & SKY_REGION_HINT_RING) != 0 &&
				!sky_is_ring_excluded(shader_path, bitmap_path))
			{
				body_kind = SKY_PLANET_KIND_HALO_RING;
			}
			part_role = sky_classify_part_role(body_kind, shader_path, bitmap_path, r_hints, sky_is_pure_space);
			/* Geometric invariant: below-horizon ground/terrain meshes (e.g. d20's swamp floor
			 * beneath the hull breach) cannot be atmospheric sky domes, except explicit horizon
			 * water/fog skirts which physical horizon haze replaces. */
			if (part_role == SKY_PART_ROLE_DOME &&
				strstr(shader_path, "water simple") == NULL &&
				strstr(bitmap_path, "crap water") == NULL &&
				strstr(shader_path, "fog band") == NULL &&
				sky_model_shader_below_horizon(model, shader_i))
			{
				part_role = SKY_PART_ROLE_SCENERY;
			}

			if (atmo_sum)
			{
				if (part_role == SKY_PART_ROLE_DOME)
					atmo_sum->dome_count++;
				else if (part_role == SKY_PART_ROLE_CLOUD)
				{
					atmo_sum->cloud_count++;
					if (strstr(shader_path, "overcast") != NULL || strstr(shader_path, "storm") != NULL ||
						strstr(bitmap_path, "overcast") != NULL || strstr(bitmap_path, "storm") != NULL)
						atmo_sum->is_overcast_hint = 1;
					if (strstr(shader_path, "wispy") != NULL || strstr(bitmap_path, "wispy") != NULL)
						atmo_sum->is_wispy_hint = 1;
				}
				else if (part_role == SKY_PART_ROLE_STARS)
					atmo_sum->star_count++;
				else if (part_role == SKY_PART_ROLE_CELESTIAL)
					atmo_sum->celestial_count++;
				else
					atmo_sum->scenery_count++;
			}

			if (sky_shader_already_registered(shader))
				continue;

			if (!enhance_planets || body_kind == SKY_PLANET_KIND_NONE || stage0_bitmap == NONE)
			{
				/* Register non-planet sky shader with its 3-bit part role alone
				   (bit 14 SKY_PLANET_FLAG_MAGIC is 0 so sky_planet.frag is never invoked). */
				entry = &sky_planet_entries[sky_planet_count++];
				memset(entry, 0, sizeof(*entry));
				entry->shader = shader;
				entry->params[0] = (float)((unsigned int)SKY_PART_ROLE_MAGIC |
					(((unsigned int)part_role & (unsigned int)SKY_PART_ROLE_MASK) << SKY_PART_ROLE_SHIFT));
				continue;
			}

			if (!is_space && (strstr(shader_path, "space") != NULL || strstr(shader_path, "night") != NULL ||
				strstr(shader_path, "dusk") != NULL || strstr(shader_path, "twilight") != NULL ||
				strstr(bitmap_path, "space") != NULL || strstr(bitmap_path, "night") != NULL ||
				strstr(bitmap_path, "dusk") != NULL || strstr(bitmap_path, "twilight") != NULL))
			{
				is_space = 1;
			}

			seed_hash = sky_hash_string(shader_path) ^ sky_hash_string(bitmap_path);

			if (body_kind == SKY_PLANET_KIND_HALO_RING)
			{
				char const *ring_env = getenv("HALO_SKY_RING");

				if (ring_env && ring_env[0] == '0')
				{
					entry = &sky_planet_entries[sky_planet_count++];
					memset(entry, 0, sizeof(*entry));
					entry->shader = shader;
					entry->params[0] = (float)((unsigned int)SKY_PART_ROLE_MAGIC |
						((unsigned int)SKY_PART_ROLE_CELESTIAL << SKY_PART_ROLE_SHIFT));
					continue;
				}
				if (shader->base.type == _sky_planet_shader_chicago && !chicago_alpha_uses_s1)
					has_stage1_mask = 0;

				sky_analyze_ring_bitmap(
					stage0_bitmap,
					seed_hash,
					&ring_is_vertical,
					&ring_band_min,
					&ring_band_max,
					&ring_aspect,
					&ring_has_alpha_edge,
					&ring_mean_lum,
					&ring_seed);

				kind_code = (unsigned int)SKY_PLANET_CODE_HALO_RING | (unsigned int)SKY_PLANET_FLAG_MAGIC |
					(unsigned int)SKY_PART_ROLE_MAGIC | ((unsigned int)SKY_PART_ROLE_CELESTIAL << SKY_PART_ROLE_SHIFT);
				if (is_space)
					kind_code |= (unsigned int)SKY_PLANET_FLAG_SPACE;
				if (has_stage1_mask)
					kind_code |= (unsigned int)SKY_PLANET_FLAG_STAGE1_MASK;

				entry = &sky_planet_entries[sky_planet_count++];
				entry->shader = shader;
				entry->params[0] = (float)kind_code;
				entry->params[1] = ring_is_vertical ? 1.0f : 0.0f;
				entry->params[2] = ring_band_min;
				entry->params[3] = ring_band_max;
				entry->params[4] = ring_aspect;
				entry->params[5] = ring_has_alpha_edge;
				entry->params[6] = ring_mean_lum;
				entry->params[7] = ring_seed;
				planet_enhanced_count++;
			}
			else
			{
				float aspect_vu;
				unsigned int aspect_q;

				sky_analyze_bitmap(
					stage0_bitmap,
					body_kind,
					seed_hash,
					&is_sphere,
					&disc_cx,
					&disc_cy,
					&disc_ru,
					&disc_rv,
					sun_dir,
					&band_angle);

				if (body_kind == SKY_PLANET_KIND_GAS_GIANT)
					kind_code = (unsigned int)(is_sphere ? SKY_PLANET_CODE_GAS_SPHERE : SKY_PLANET_CODE_GAS_DISC) |
						(unsigned int)SKY_PLANET_FLAG_MAGIC | (unsigned int)SKY_PART_ROLE_MAGIC |
						((unsigned int)SKY_PART_ROLE_CELESTIAL << SKY_PART_ROLE_SHIFT);
				else
					kind_code = (unsigned int)(is_sphere ? SKY_PLANET_CODE_MOON_SPHERE : SKY_PLANET_CODE_MOON_DISC) |
						(unsigned int)SKY_PLANET_FLAG_MAGIC | (unsigned int)SKY_PART_ROLE_MAGIC |
						((unsigned int)SKY_PART_ROLE_CELESTIAL << SKY_PART_ROLE_SHIFT);

				if (is_space)
					kind_code |= (unsigned int)SKY_PLANET_FLAG_SPACE;
				if (has_stage1_mask)
					kind_code |= (unsigned int)SKY_PLANET_FLAG_STAGE1_MASK;

				if (!is_sphere)
				{
					float geom_aspect = sky_model_uv_aspect(model, shader_i, stage0_u_scale, stage0_v_scale);

					if (geom_aspect > 0.0f)
					{
						float world_ru = disc_ru * geom_aspect;
						float world_rv = disc_rv;
						float world_r = world_ru < world_rv ? world_ru : world_rv;

						disc_ru = sky_clampf(world_r / geom_aspect, 0.08f, 0.495f);
						disc_rv = sky_clampf(world_r, 0.08f, 0.495f);
					}
				}

				aspect_vu = sky_clampf(disc_rv / (disc_ru > 0.05f ? disc_ru : 0.05f), 0.375f, 2.34375f);
				aspect_q = (unsigned int)((int)((aspect_vu - 0.375f) * 64.0f + 0.5f) + 1);
				if (aspect_q < 1u)
					aspect_q = 1u;
				if (aspect_q > (unsigned int)SKY_PLANET_ASPECT_MASK)
					aspect_q = (unsigned int)SKY_PLANET_ASPECT_MASK;
				kind_code |= (aspect_q << SKY_PLANET_ASPECT_SHIFT);

				entry = &sky_planet_entries[sky_planet_count++];
				entry->shader = shader;
				entry->params[0] = (float)kind_code;
				entry->params[1] = disc_cx;
				entry->params[2] = disc_cy;
				entry->params[3] = disc_ru;
				entry->params[4] = sun_dir[0];
				entry->params[5] = sun_dir[1];
				entry->params[6] = sun_dir[2];
				entry->params[7] = band_angle;
				planet_enhanced_count++;
			}

			if (summary_len < sizeof(summary) - 1)
			{
				char const *short_name = strrchr(bitmap_path, '/');
				int wrote;

				short_name = short_name ? (short_name + 1) : bitmap_path;
				if (body_kind == SKY_PLANET_KIND_HALO_RING)
				{
					wrote = snprintf(
						summary + summary_len,
						sizeof(summary) - summary_len,
						"%s%s[ring/%s%s b=(%.2f..%.2f) asp=%.1f s1=%d]",
						summary_len ? ", " : "",
						short_name,
						ring_is_vertical ? "vert" : "horiz",
						is_space ? ",space" : ",day",
						ring_band_min, ring_band_max, ring_aspect, has_stage1_mask);
				}
				else
				{
					wrote = snprintf(
						summary + summary_len,
						sizeof(summary) - summary_len,
						"%s%s[%s/%s%s c=(%.2f,%.2f) r=(%.2f,%.2f) s1=%d]",
						summary_len ? ", " : "",
						short_name,
						body_kind == SKY_PLANET_KIND_GAS_GIANT ? "gas" : "moon",
						is_sphere ? "sphere" : "disc",
						is_space ? ",space" : ",day",
						disc_cx, disc_cy, disc_ru, disc_rv, has_stage1_mask);
				}
				if (wrote > 0)
				{
					summary_len += (size_t)wrote;
					if (summary_len >= sizeof(summary))
						summary_len = sizeof(summary) - 1;
				}
			}
		}
	}

	if (planet_enhanced_count > 0)
		platform_log("sky_planets: enhanced %d sky bodies, classified %d total sky shaders (%s)",
			planet_enhanced_count, sky_planet_count, summary);
}

int sky_planets_shader_params(const void *shader, float out_params[8])
{
	int i;

	if (sky_planet_count <= 0 || !shader || !out_params)
		return 0;
	for (i = 0; i < sky_planet_count; i++)
	{
		if (sky_planet_entries[i].shader == shader)
		{
			memcpy(out_params, sky_planet_entries[i].params, sizeof(sky_planet_entries[i].params));
			return 1;
		}
	}
	return 0;
}

int sky_planets_build_atmo(struct world_rt_sky_atmo *out)
{
	char const *env = getenv("HALO_RT_PHYSICAL_SKY");
	short sky_index;
	struct sky_planet_sky_tag const *sky;
	struct sky_atmo_summary const *sum;
	struct sky_atmo_tag_light const *sun = NULL;
	long light_i;
	float amb_raw[3], amb_lin[3], amb_power, amb_lum;
	float fog_lin[3], fog_density, fog_opaque;
	float sun_raw[3], sun_lin[3], sun_dir[3], sun_power, sun_radius, sun_lum;
	float night_factor;
	int has_sun = 0;
	int sun_overridden = 0;
	int overcast = 0;
	int clouds_on = 0;
	unsigned int flags = 0u;
	unsigned int archetype = WORLD_RT_SKY_ATMO_ARCH_TEMPERATE;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (env && env[0] == '0')
		return 0;

	sky_index = lt_lights_sky_for_light();
	if (sky_index == NONE || sky_index < 0 || sky_index >= SKY_ATMO_MAX_SKIES)
		return 0;
	sum = &sky_atmo_summaries[sky_index];
	if (!sum->valid || sum->is_space_sky)
		return 0;
	if (sum->dome_count == 0 && sum->cloud_count == 0)
		return 0;

	sky = (struct sky_planet_sky_tag const *)scenario_get_sky(sky_index);
	if (!sky)
		return 0;

	/* Select primary outdoor sun (narrowest exterior light with positive power). */
	if (sky->lights.address && sky->lights.count > 0)
	{
		for (light_i = 0; light_i < sky->lights.count; light_i++)
		{
			struct sky_atmo_tag_light const *l =
				((struct sky_atmo_tag_light const *)sky->lights.address) + light_i;

			if (l->power <= 0.0f || !(l->flags & 1UL))
				continue;
			if (!sun)
				sun = l;
			else if ((l->diameter < 0.35f) != (sun->diameter < 0.35f))
			{
				if (l->diameter < 0.35f)
					sun = l;
			}
			else if (l->diameter < sun->diameter)
				sun = l;
		}
	}

	amb_raw[0] = sky_clampf(sky->outdoor_ambient_color.red, 0.0f, 4.0f);
	amb_raw[1] = sky_clampf(sky->outdoor_ambient_color.green, 0.0f, 4.0f);
	amb_raw[2] = sky_clampf(sky->outdoor_ambient_color.blue, 0.0f, 4.0f);
	lt_light_colour_tool(amb_raw, amb_lin);
	amb_power = (sky->outdoor_ambient_radiosity_power > 0.0f && sky->outdoor_ambient_radiosity_power < 1.0e5f) ?
		sky->outdoor_ambient_radiosity_power : 0.0f;
	amb_lum = (0.2126f * amb_lin[0] + 0.7152f * amb_lin[1] + 0.0722f * amb_lin[2]) * amb_power;

	/* Disable on indoor-only skies with zero outdoor lighting and no dome. */
	if (amb_power <= 0.001f && !sun && sum->dome_count == 0)
		return 0;

	fog_lin[0] = powf(sky_clampf(sky->outdoor_fog.color.red, 0.0f, 1.0f), 2.2f);
	fog_lin[1] = powf(sky_clampf(sky->outdoor_fog.color.green, 0.0f, 1.0f), 2.2f);
	fog_lin[2] = powf(sky_clampf(sky->outdoor_fog.color.blue, 0.0f, 1.0f), 2.2f);
	fog_density = sky_clampf(sky->outdoor_fog.maximum_density, 0.0f, 1.0f);
	fog_opaque = sky->outdoor_fog.opaque_distance > 1.0f ? sky->outdoor_fog.opaque_distance : 1000.0f;

	sun_dir[0] = 0.35f;
	sun_dir[1] = 0.25f;
	sun_dir[2] = 0.90f;
	sun_lin[0] = 1.0f;
	sun_lin[1] = 0.96f;
	sun_lin[2] = 0.90f;
	sun_power = 0.0f;
	sun_radius = 0.012f;
	sun_lum = 0.0f;
	if (sun)
	{
		real_euler_angles2d sun_angles = sun->direction;
		real_vector3d d;
		float len;
		float sun_tint[3] = { 1.0f, 1.0f, 1.0f };
		float sun_p_scale = 1.0f;

		if (time_of_day_sun_angles(&sun_angles.yaw, &sun_angles.pitch))
		{
			sun_overridden = 1;
			time_of_day_sun_tint(sun_angles.pitch, sun_tint, &sun_p_scale);
		}
		vector3d_from_euler_angles2d(&d, &sun_angles);
		len = sqrtf(d.i * d.i + d.j * d.j + d.k * d.k);
		if (len > 1.0e-5f)
		{
			sun_dir[0] = d.i / len;
			sun_dir[1] = d.j / len;
			sun_dir[2] = d.k / len;
		}
		sun_raw[0] = sky_clampf(sun->color.red * sun_tint[0], 0.0f, 4.0f);
		sun_raw[1] = sky_clampf(sun->color.green * sun_tint[1], 0.0f, 4.0f);
		sun_raw[2] = sky_clampf(sun->color.blue * sun_tint[2], 0.0f, 4.0f);
		lt_light_colour_tool(sun_raw, sun_lin);
		sun_power = sun->power * sun_p_scale;
		sun_radius = sky_clampf(0.5f * sun->diameter, 0.006f, 0.055f);
		sun_lum = (0.2126f * sun_lin[0] + 0.7152f * sun_lin[1] + 0.0722f * sun_lin[2]) * sun_power;
		has_sun = 1;
	}

	/* Derive night_factor [0 = bright day, 1 = starlit night] from sky tag lighting & mood. */
	night_factor = 0.0f;
	if (sun_overridden)
	{
		/* Photo Mode Time of Day: sun elevation smoothly drives bright noon <-> golden sunset <-> twilight. */
		if (sun_dir[2] < 0.26f)
			night_factor = sky_clampf((0.26f - sun_dir[2]) / 0.30f, 0.0f, 0.88f);
	}
	else
	{
		if (amb_lum < 0.08f)
			night_factor = sky_clampf((0.08f - amb_lum) / 0.075f, 0.0f, 1.0f);
		if (has_sun && sun_dir[2] < 0.25f)
		{
			float elev_t = sky_clampf((0.25f - sun_dir[2]) / 0.35f, 0.0f, 1.0f);

			if (elev_t * 0.65f > night_factor)
				night_factor = elev_t * 0.65f;
		}
		if (sum->is_dusk_hint && night_factor < 0.42f)
			night_factor = 0.42f;
		if (sum->star_count > 0 && amb_lum < 0.16f && night_factor < 0.55f)
			night_factor = 0.55f;
		if (sum->is_night_hint && night_factor < 0.80f)
			night_factor = 0.80f;
		if (!has_sun && amb_lum < 0.05f && night_factor < 0.85f)
			night_factor = 0.85f;
		/* Strong high daytime sun overrides mild ambient dimness & daytime starfield tags unless explicitly night/dusk. */
		if (has_sun && sun_dir[2] > 0.30f && sun_lum > 1.0f && !sum->is_night_hint && !sum->is_dusk_hint)
			night_factor = 0.0f;
	}
	night_factor = sky_clampf(night_factor, 0.0f, 1.0f);

	overcast = (sum->is_overcast_hint ||
		(fog_density >= 0.72f && fog_opaque < 180.0f) ||
		(!has_sun && sum->cloud_count > 0 && amb_lum > 0.04f)) ? 1 : 0;

	clouds_on = (sum->cloud_count > 0 || (sum->dome_count > 0 && night_factor < 0.85f)) ? 1 : 0;

	if (sky_index != sky_atmo_last_sky_index)
	{
		sky_atmo_last_sky_index = sky_index;
		sky_atmo_active_gen++;
	}

	archetype = sum->archetype;
	/* Programmatic archetype fallback for CE/mod maps whose sky tag path has no stock keyword */
	if (archetype == WORLD_RT_SKY_ATMO_ARCH_TEMPERATE)
	{
		if (overcast)
			archetype = WORLD_RT_SKY_ATMO_ARCH_SWAMP;
		else if (night_factor >= 0.72f)
			archetype = WORLD_RT_SKY_ATMO_ARCH_ALPINE;
		else if (night_factor >= 0.36f)
			archetype = WORLD_RT_SKY_ATMO_ARCH_TWILIGHT;
		else if (sum->is_wispy_hint || (has_sun && fog_lin[0] > fog_lin[2] * 1.15f && fog_density < 0.45f))
			archetype = WORLD_RT_SKY_ATMO_ARCH_DESERT;
	}

	flags = WORLD_RT_SKY_ATMO_FLAG_ON |
		((archetype & WORLD_RT_SKY_ATMO_ARCHETYPE_MASK) << WORLD_RT_SKY_ATMO_ARCHETYPE_SHIFT);
	if (clouds_on)
		flags |= WORLD_RT_SKY_ATMO_FLAG_CLOUDS;
	if (night_factor >= 0.35f)
		flags |= WORLD_RT_SKY_ATMO_FLAG_NIGHT;
	if (overcast)
		flags |= WORLD_RT_SKY_ATMO_FLAG_OVERCAST;
	if (has_sun)
		flags |= WORLD_RT_SKY_ATMO_FLAG_HAS_SUN;

	out->enabled_flags = flags;
	out->sky_gen = (sky_atmo_map_gen << 16) ^ sky_atmo_active_gen;
	out->time_sec = 0.0f; /* Host fills monotonic frame.seconds for smooth display-rate drift */
	out->night_factor = night_factor;
	out->sun_dir[0] = sun_dir[0];
	out->sun_dir[1] = sun_dir[1];
	out->sun_dir[2] = sun_dir[2];
	out->sun_angular_radius = sun_radius;
	out->sun_color[0] = sun_lin[0];
	out->sun_color[1] = sun_lin[1];
	out->sun_color[2] = sun_lin[2];
	out->sun_power = sun_power;
	out->ambient_tint[0] = amb_lin[0];
	out->ambient_tint[1] = amb_lin[1];
	out->ambient_tint[2] = amb_lin[2];
	out->ambient_power = amb_power;
	out->horizon_fog_color[0] = fog_lin[0];
	out->horizon_fog_color[1] = fog_lin[1];
	out->horizon_fog_color[2] = fog_lin[2];
	out->fog_density = fog_density;

	/* Physical Hillaire scattering scales + curated Halo archetype cloud decks */
	out->rayleigh_scale = overcast ? 0.85f : 1.18f;
	out->mie_scale = overcast ? 2.40f : sky_clampf(0.84f + 1.15f * fog_density, 0.76f, 2.2f);
	out->ozone_scale = (has_sun && sun_dir[2] < 0.28f) ? 1.50f : 1.30f;
	out->mie_g = overcast ? 0.64f : sky_clampf(0.79f - 0.10f * fog_density, 0.66f, 0.83f);

	switch (archetype)
	{
	case WORLD_RT_SKY_ATMO_ARCH_TROPICAL:
		/* Silent Cartographer (b30) / Halo (a30): airy sweeping tropical stratocumulus streaks,
		   wide cobalt sky windows for the Halo Ring, warm sunlit cream-gold horizon. */
		out->rayleigh_scale = 1.28f;
		out->mie_scale = sky_clampf(0.68f + 0.72f * fog_density, 0.62f, 1.50f);
		out->ozone_scale = 1.40f;
		out->cloud_coverage = 0.32f;
		out->cloud_density = 0.34f;
		out->cloud_altitude = 2.0f;
		out->cloud_thickness = 2.2f;
		break;
	case WORLD_RT_SKY_ATMO_ARCH_DESERT:
		/* Blood Gulch / arid canyons: dry, high, airy windswept altocumulus & cirrus bands,
		   warm dusty horizon & stark desert zenith. */
		out->rayleigh_scale = 1.20f;
		out->mie_scale = sky_clampf(0.82f + 0.85f * fog_density, 0.72f, 1.85f);
		out->ozone_scale = 1.32f;
		out->cloud_coverage = 0.28f;
		out->cloud_density = 0.30f;
		out->cloud_altitude = 2.9f;
		out->cloud_thickness = 2.0f;
		break;
	case WORLD_RT_SKY_ATMO_ARCH_TWILIGHT:
		/* Truth and Reconciliation (a50) & dusk skies: deep starlit violet-indigo night
		   (when night_factor >= 0.65) or moody backlit dusk stratocumulus. */
		out->rayleigh_scale = 1.05f;
		out->mie_scale = (night_factor >= 0.65f) ? 0.85f : 1.25f;
		out->ozone_scale = 1.55f;
		out->cloud_coverage = (night_factor >= 0.65f) ? 0.28f : 0.42f;
		out->cloud_density = (night_factor >= 0.65f) ? 0.22f : 0.34f;
		out->cloud_altitude = 2.4f;
		out->cloud_thickness = 1.9f;
		break;
	case WORLD_RT_SKY_ATMO_ARCH_ALPINE:
		/* Assault on the Control Room (b40) / Two Betrayals (c40) / Sidewinder:
		   crisp freezing indigo night with thin high frost-wisps, clear stars & Ring. */
		out->rayleigh_scale = 1.05f;
		out->mie_scale = 0.90f;
		out->ozone_scale = 1.35f;
		out->cloud_coverage = sum->cloud_count > 0 ? 0.26f : 0.18f;
		out->cloud_density = 0.22f;
		out->cloud_altitude = 3.2f;
		out->cloud_thickness = 1.7f;
		break;
	case WORLD_RT_SKY_ATMO_ARCH_SWAMP:
		/* 343 Guilty Spark (c20) / overcast skies: brooding low murky swamp mist deck. */
		out->rayleigh_scale = 0.82f;
		out->mie_scale = 2.45f;
		out->ozone_scale = 1.10f;
		out->cloud_coverage = 0.78f;
		out->cloud_density = 0.56f;
		out->cloud_altitude = 1.25f;
		out->cloud_thickness = 2.7f;
		break;
	default:
		/* Temperate fallback for Timberland, Beaver Creek, Wizard, CE maps & mods. */
		out->cloud_coverage = (sum->cloud_count >= 2) ? 0.48f : (sum->cloud_count == 1 ? 0.44f : 0.30f);
		out->cloud_density = 0.42f;
		out->cloud_altitude = 1.8f;
		out->cloud_thickness = 2.5f;
		break;
	}
	/* Neutral luminous clouds by day; richer sky-ambient harmony at dusk/night (e.g. a50 violet twilight) */
	{
		float amb_max = amb_lin[0] > amb_lin[1] ? amb_lin[0] : amb_lin[1];
		float tint_w = 0.22f + 0.56f * night_factor;

		if (amb_lin[2] > amb_max)
			amb_max = amb_lin[2];
		if (amb_max > 0.05f)
		{
			out->cloud_tint[0] = (1.0f - tint_w) + tint_w * (amb_lin[0] / amb_max);
			out->cloud_tint[1] = (1.0f - tint_w) + tint_w * (amb_lin[1] / amb_max);
			out->cloud_tint[2] = (1.0f - tint_w) + tint_w * (amb_lin[2] / amb_max);
		}
		else
		{
			out->cloud_tint[0] = 0.92f;
			out->cloud_tint[1] = 0.95f;
			out->cloud_tint[2] = 1.00f;
		}
	}
	out->wind_speed = overcast ? 0.045f : 0.024f;
	return 1;
}
