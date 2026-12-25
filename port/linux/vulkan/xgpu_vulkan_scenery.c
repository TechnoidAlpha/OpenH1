/*
XGPU_VULKAN_SCENERY.C

Host-side scenery shader classification, walkable BSP spatial grid, and
double-precision rock ground-contact plane solver (faithful port of
tools/rock_study/contact.py).
*/

#include "xgpu_vulkan_scenery.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef XGPU_SCENERY_STANDALONE
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "host.h"
#endif

#ifndef XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED
#define XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED         (1u << 10u)
#define XGPU_WORLD_RT_EVAL_BIT_SPECULAR_EXTRA_SHINY (1u << 17u)
#define XGPU_WORLD_RT_EVAL_BIT_REFLECTION           (1u << 19u)
#define XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR       (1u << 21u)
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SCENERY_SLICES 48
#define SCENERY_GRID_N 64u
#define SCENERY_GRID_CELLS (SCENERY_GRID_N * SCENERY_GRID_N)
#define SCENERY_CACHE_SLOTS 4096u
#define SCENERY_CACHE_MASK (SCENERY_CACHE_SLOTS - 1u)
#define SCENERY_MESH_SLOTS 4096u

static void scenery_plane_miss(float out_plane[4])
{
	out_plane[0] = 0.0f;
	out_plane[1] = 0.0f;
	out_plane[2] = -1.0e6f;
	out_plane[3] = 0.0f;
}

static void scenery_fold_copy(const char *src, char *dst, size_t dst_size)
{
	size_t i = 0;

	if (!dst || !dst_size)
		return;
	if (src)
	{
		for (; src[i] && i + 1u < dst_size; i++)
		{
			char c = src[i];
			dst[i] = (c == '\\') ? '/' : (char)tolower((unsigned char)c);
		}
	}
	dst[i] = '\0';
}

static int scenery_env_enabled(const char *var_name)
{
	const char *val = getenv(var_name);

	return !(val && strcmp(val, "0") == 0);
}

/* ---------- Biome detection & shader classification */

static int scenery_is_non_bsp_path(const char *folded)
{
	if (!folded || !folded[0])
		return 1;
	return strstr(folded, "devices/") != NULL || strstr(folded, "scenery/") != NULL ||
		strstr(folded, "weapons/") != NULL || strstr(folded, "vehicles/") != NULL ||
		strstr(folded, "characters/") != NULL || strstr(folded, "effects/") != NULL ||
		strstr(folded, "decals/") != NULL || strstr(folded, "sky/") != NULL ||
		strstr(folded, "ui/") != NULL || strstr(folded, "powerups/") != NULL ||
		strstr(folded, "items/") != NULL;
}

static int scenery_is_terrain_pbr_shader(const char *folded);
static int scenery_is_ground_vote_shader(const char *folded);

static int scenery_is_sep_char(char c)
{
	return c == '\0' || c == '/' || c == '_' || c == ' ' || c == '-' || c == '.';
}

/* Match whole token delimited by path/word separators (prevents e.g. "ice" matching
 * "device"/"service" or "ash" matching "flashlight"/"crashtree"). */
static int scenery_has_token(const char *s, const char *tok)
{
	size_t tlen;
	const char *p;

	if (!s || !tok || !tok[0])
		return 0;
	tlen = strlen(tok);
	p = s;
	while ((p = strstr(p, tok)) != NULL)
	{
		int left_ok = (p == s) || scenery_is_sep_char(p[-1]);
		int right_ok = scenery_is_sep_char(p[tlen]);

		if (left_ok && right_ok)
			return 1;
		p += 1;
	}
	return 0;
}

struct scenery_biome_rule
{
	const char *prefix;
	uint32_t biome;
	int is_mp;
};

static uint32_t scenery_pick_biome_tier(const struct scenery_biome_rule *rules,
	const uint32_t *votes, size_t rule_count)
{
	int has_mp = 0;
	size_t r;
	size_t best_rule = rule_count;
	uint32_t best_votes = 0u;

	for (r = 0; r < rule_count; r++)
	{
		if (rules[r].is_mp && votes[r] > 0u)
		{
			has_mp = 1;
			break;
		}
	}
	for (r = 0; r < rule_count; r++)
	{
		if (has_mp && !rules[r].is_mp)
			continue;
		if (votes[r] > best_votes)
		{
			best_votes = votes[r];
			best_rule = r;
		}
	}
	return best_rule < rule_count ? rules[best_rule].biome : UINT32_MAX;
}

uint32_t xgpu_vulkan_scenery_detect_map_biome(const char *const *names, uint32_t count)
{
	static const struct scenery_biome_rule rules[] = {
		{ "levels/d20/",                 XGPU_SCENERY_ROCK_VOLCANIC, 0 },
		{ "levels/test/dangercanyon/",   XGPU_SCENERY_ROCK_VOLCANIC, 1 },
		{ "levels/test/danger_canyon/",  XGPU_SCENERY_ROCK_VOLCANIC, 1 },
		{ "levels/test/bloodgulch/",     XGPU_SCENERY_ROCK_DESERT,   1 },
		{ "levels/test/sidewinder/",     XGPU_SCENERY_ROCK_SNOW,     1 },
		{ "levels/test/icefields/",      XGPU_SCENERY_ROCK_SNOW,     1 },
		{ "levels/test/gephyrophobia/",  XGPU_SCENERY_ROCK_SNOW,     1 },
		{ "levels/test/deathisland/",    XGPU_SCENERY_ROCK_BEACH,    1 },
		{ "levels/test/timberland/",     XGPU_SCENERY_ROCK_FOREST,   1 },
		{ "levels/test/infinity/",       XGPU_SCENERY_ROCK_FOREST,   1 },
		{ "levels/test/beavercreek/",    XGPU_SCENERY_ROCK_FOREST,   1 },
		{ "levels/test/chillout/",       XGPU_SCENERY_ROCK_DESERT,   1 },
		{ "levels/test/ratrace/",        XGPU_SCENERY_ROCK_DESERT,   1 },
		{ "levels/c40/",                 XGPU_SCENERY_ROCK_SNOW,     0 },
		{ "levels/b40/",                 XGPU_SCENERY_ROCK_SNOW,     0 },
		{ "levels/c10/",                 XGPU_SCENERY_ROCK_FOREST,   0 },
		{ "levels/a30/",                 XGPU_SCENERY_ROCK_FOREST,   0 },
		{ "levels/a50/",                 XGPU_SCENERY_ROCK_DESERT,   0 },
		{ "levels/d40/",                 XGPU_SCENERY_ROCK_DESERT,   0 },
		{ "levels/b30/",                 XGPU_SCENERY_ROCK_BEACH,    0 },
	};
	enum { RULE_COUNT = sizeof(rules) / sizeof(rules[0]) };
	uint32_t ground_votes[RULE_COUNT];
	uint32_t bsp_votes[RULE_COUNT];
	uint32_t all_votes[RULE_COUNT];
	uint32_t i, biome;
	char folded[256];

	if (!names || !count)
		return UINT32_MAX;
	memset(ground_votes, 0, sizeof(ground_votes));
	memset(bsp_votes, 0, sizeof(bsp_votes));
	memset(all_votes, 0, sizeof(all_votes));

	/* Classify map biome from the BSP's actual terrain/ground shaders first, then
	 * non-prop BSP shaders (e.g. indoor maps like ratrace), falling back to the full
	 * material table only if no BSP shaders match. Shared cross-map props/Flood/device
	 * materials (e.g. levels/c10/ referenced by c40/b40, or levels/d20/ by a50) can
	 * never hijack a map's ground biome. */
	for (i = 0u; i < count; i++)
	{
		size_t r;

		if (!names[i] || !names[i][0])
			continue;
		scenery_fold_copy(names[i], folded, sizeof(folded));
		for (r = 0; r < RULE_COUNT; r++)
		{
			if (strstr(folded, rules[r].prefix) != NULL)
			{
				all_votes[r]++;
				if (!scenery_is_non_bsp_path(folded))
				{
					bsp_votes[r]++;
					if (scenery_is_ground_vote_shader(folded))
						ground_votes[r]++;
				}
				break;
			}
		}
	}

	biome = scenery_pick_biome_tier(rules, ground_votes, RULE_COUNT);
	if (biome != UINT32_MAX)
		return biome;
	biome = scenery_pick_biome_tier(rules, bsp_votes, RULE_COUNT);
	if (biome != UINT32_MAX)
		return biome;
	return scenery_pick_biome_tier(rules, all_votes, RULE_COUNT);
}

int xgpu_vulkan_scenery_map_scope(const char *const *names, uint32_t count)
{
	static const char *const campaign_prefixes[] = {
		"levels/a10/",
		"levels/a30/",
		"levels/a50/",
		"levels/b30/",
		"levels/b40/",
		"levels/c10/",
		"levels/c20/",
		"levels/c40/",
		"levels/d20/",
		"levels/d40/",
	};
	int has_campaign = 0, has_mp = 0;
	uint32_t i;
	char folded[256];

	if (!names || !count)
		return 0;
	for (i = 0u; i < count; i++)
	{
		size_t p;

		if (!names[i] || !names[i][0])
			continue;
		scenery_fold_copy(names[i], folded, sizeof(folded));
		if (strncmp(folded, "levels/ui/", 10) == 0)
			return 0;
		if (strncmp(folded, "levels/test/", 12) == 0)
		{
			has_mp = 1;
			continue;
		}
		if (!has_campaign && strncmp(folded, "levels/", 7) == 0)
		{
			for (p = 0; p < sizeof(campaign_prefixes) / sizeof(campaign_prefixes[0]); p++)
			{
				if (strncmp(folded, campaign_prefixes[p], 11) == 0)
				{
					has_campaign = 1;
					break;
				}
			}
		}
	}
	/* Retail MP maps (e.g. bloodgulch) frequently reuse levels/b30/ or levels/a10/
	 * prop shaders alongside levels/test/<map>/. Campaign maps never reference
	 * levels/test/, and levels/ui/ already returned 0 above. */
	if (has_mp)
		return 2;
	if (has_campaign)
		return 1;
	return 0;
}

int xgpu_vulkan_scenery_is_campaign_map(const char *const *names, uint32_t count)
{
	return xgpu_vulkan_scenery_map_scope(names, count) == 1;
}

static uint32_t scenery_infer_rock_profile(const char *folded)
{
	if (strstr(folded, "snow") || scenery_has_token(folded, "ice"))
		return XGPU_SCENERY_ROCK_SNOW;
	if (strstr(folded, "moss") || strstr(folded, "swamp"))
		return XGPU_SCENERY_ROCK_FOREST;
	if (strstr(folded, "volcanic") || strstr(folded, "basalt") || strstr(folded, "lava"))
		return XGPU_SCENERY_ROCK_VOLCANIC;
	if (strstr(folded, "beach"))
		return XGPU_SCENERY_ROCK_BEACH;
	if (strstr(folded, "a50") || strstr(folded, "desert") || strstr(folded, "sand"))
		return XGPU_SCENERY_ROCK_DESERT;
	return XGPU_SCENERY_ROCK_FOREST;
}

static uint32_t scenery_resolve_rock_archetype(const char *folded, uint32_t map_biome)
{
	/* Explicit surface-authored rock identity overrides generic map defaults (e.g. mixed/CE maps). */
	if (strstr(folded, "snow") || scenery_has_token(folded, "ice"))
		return XGPU_SCENERY_ROCK_SNOW;
	if (strstr(folded, "moss") || strstr(folded, "swamp"))
		return XGPU_SCENERY_ROCK_FOREST;
	if (strstr(folded, "volcanic") || strstr(folded, "basalt") || strstr(folded, "lava"))
		return XGPU_SCENERY_ROCK_VOLCANIC;
	if (strstr(folded, "beach"))
		return XGPU_SCENERY_ROCK_BEACH;
	if (map_biome != UINT32_MAX)
		return map_biome;
	return scenery_infer_rock_profile(folded);
}

static uint32_t scenery_infer_path_biome(const char *folded)
{
	if (strstr(folded, "levels/b30/") || strstr(folded, "deathisland"))
		return XGPU_SCENERY_ROCK_BEACH;
	if (strstr(folded, "levels/b40/") || strstr(folded, "levels/c40/") ||
		strstr(folded, "sidewinder") || strstr(folded, "icefields") ||
		strstr(folded, "gephyrophobia"))
		return XGPU_SCENERY_ROCK_SNOW;
	if (strstr(folded, "levels/d20/") || strstr(folded, "dangercanyon") ||
		strstr(folded, "danger_canyon"))
		return XGPU_SCENERY_ROCK_VOLCANIC;
	if (strstr(folded, "levels/a30/") || strstr(folded, "levels/c10/") ||
		strstr(folded, "beavercreek") || strstr(folded, "timberland") ||
		strstr(folded, "infinity"))
		return XGPU_SCENERY_ROCK_FOREST;
	if (strstr(folded, "levels/a50/") || strstr(folded, "levels/d40/") ||
		strstr(folded, "bloodgulch") || strstr(folded, "ratrace") ||
		strstr(folded, "chillout"))
		return XGPU_SCENERY_ROCK_DESERT;
	return XGPU_SCENERY_ROCK_FOREST;
}

/* Resolve canonical per-surface Terrain physical archetype (0..6) from the shader's own
 * tag path first, falling back to map_biome only for generic names (e.g. "ground"). */
static uint32_t scenery_resolve_terrain_archetype(const char *folded, uint32_t map_biome)
{
	const char *slash = strrchr(folded, '/');
	const char *leaf = slash ? (slash + 1) : folded;

	/* 1. Glacial ice floors (sidewinder ice, b40_cliff_ice, b40_cliff_iceb, icefields/CE frozen lakes) */
	if (strstr(leaf, "cliff_ice") != NULL || strcmp(leaf, "sidewinder ice") == 0 ||
		scenery_has_token(leaf, "ice") || scenery_has_token(leaf, "glacier") ||
		scenery_has_token(leaf, "frozen"))
		return XGPU_SCENERY_TERRAIN_GLACIAL_ICE;

	/* 2. Swamp mud & wet riverbeds (c10 swamp_a/b, a30 riverbed, CE mud/marsh/bog) */
	if (strstr(leaf, "swamp_") != NULL || strstr(leaf, "riverbed") != NULL ||
		scenery_has_token(leaf, "swamp") || scenery_has_token(leaf, "mud") ||
		scenery_has_token(leaf, "marsh") || scenery_has_token(leaf, "bog") ||
		scenery_has_token(leaf, "mire"))
		return XGPU_SCENERY_TERRAIN_SWAMP_MUD;

	/* 3. Wind-sculpted snow drifts & b40/c40 snow canyon floors (b40_cliff_cmap*) */
	if (strstr(leaf, "b40_cliff_cmap") != NULL || strstr(leaf, "cliff_snow") != NULL ||
		scenery_has_token(leaf, "snow") || scenery_has_token(leaf, "frost") ||
		scenery_has_token(leaf, "tundra"))
		return XGPU_SCENERY_TERRAIN_SNOW_DRIFT;

	/* 4. Coastal beach sand (b30 beach, deathisland sand/beach, CE beach/shore/dune) */
	if (strstr(leaf, "beach") != NULL || scenery_has_token(leaf, "shore") ||
		scenery_has_token(leaf, "dune") ||
		(scenery_has_token(leaf, "sand") &&
			(map_biome == XGPU_SCENERY_ROCK_BEACH || strstr(folded, "deathisland") != NULL ||
			 strstr(folded, "levels/b30/") != NULL)))
		return XGPU_SCENERY_TERRAIN_BEACH_SAND;

	/* 5. Volcanic crust & ash (d20_ground*, dangercanyon, CE volcanic/lava/basalt/ash) */
	if (strstr(folded, "levels/d20/") != NULL || strstr(leaf, "volcanic") != NULL ||
		scenery_has_token(leaf, "basalt") || scenery_has_token(leaf, "lava") ||
		scenery_has_token(leaf, "ash") || scenery_has_token(leaf, "cinder") ||
		(map_biome == XGPU_SCENERY_ROCK_VOLCANIC &&
			(strstr(leaf, "ground") != NULL || scenery_has_token(leaf, "dirt") ||
			 scenery_has_token(leaf, "canyon"))))
		return XGPU_SCENERY_TERRAIN_VOLCANIC_ASH;

	/* 6. Forest loam / moss / meadow turf (c10 moss, timberland/infinity/a30/beavercreek grass/loam/dirt) */
	if (strstr(leaf, "moss") != NULL || scenery_has_token(leaf, "forest") ||
		scenery_has_token(leaf, "loam") || scenery_has_token(leaf, "meadow") ||
		scenery_has_token(leaf, "peat") || scenery_has_token(leaf, "grass") ||
		((scenery_has_token(leaf, "dirt") || scenery_has_token(leaf, "soil")) &&
			map_biome == XGPU_SCENERY_ROCK_FOREST))
		return XGPU_SCENERY_TERRAIN_FOREST_LOAM;

	/* 7. Desert hardpan / canyon silt (a50, bloodgulch, d40_terrain, CE desert/sand/dirt/clay) */
	if (strstr(leaf, "a50") != NULL || strstr(leaf, "d40_terrain") != NULL ||
		strstr(leaf, "blood") != NULL || scenery_has_token(leaf, "desert") ||
		scenery_has_token(leaf, "canyon") || scenery_has_token(leaf, "sand") ||
		scenery_has_token(leaf, "dirt") || scenery_has_token(leaf, "clay"))
		return XGPU_SCENERY_TERRAIN_DESERT_HARDPAN;

	/* 8. Generic ground names (cell01_ground, beavercreek ground, sidewinder ground, etc.):
	 * inherit map-level ground biome first, then path prefix. */
	if (map_biome != UINT32_MAX)
		return map_biome;
	return scenery_infer_path_biome(folded);
}

static int scenery_is_terrain_pbr_shader(const char *folded)
{
	static const char *const substr_words[] = {
		"ground", "riverbed", "beach", "swamp_",
		"b40_cliff_cmap", "b40_cliff_ice", "sidewinder ice",
		"c10 moss", "a50 cell01_top", "d40_terrain",
		"sand", "dirt", "grass", "mud", "soil", "snow",
	};
	const char *leaf, *slash;
	size_t i;

	if (!folded || !folded[0])
		return 0;
	/* Never tag models, devices, weapons, vehicles, effects, skyboxes, or UI as terrain. */
	if (scenery_is_non_bsp_path(folded))
		return 0;
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	/* Exclude steep/vertical cliff-only shaders and non-terrain utility shaders.
	 * Allow submerged mud beds such as c10 swamp_a_underwater / swamp_b_underwater while
	 * keeping surface water / waterfall shaders excluded. */
	if (strstr(leaf, "b40_cliff_wall") || strstr(leaf, "b40_cliff_snow") ||
		strstr(leaf, "icefall") || strstr(leaf, "ladder") ||
		(strstr(leaf, "water") && strstr(leaf, "underwater") == NULL) ||
		strstr(leaf, "glass") || strstr(leaf, "metal") ||
		strstr(leaf, "light") || strstr(leaf, "pipe"))
		return 0;
	for (i = 0; i < sizeof(substr_words) / sizeof(substr_words[0]); i++)
	{
		if (strstr(leaf, substr_words[i]) != NULL)
			return 1;
	}
	/* Token-bounded words for Custom Edition terrain (never match "device", "flashlight", etc.). */
	if (scenery_has_token(leaf, "ice") || scenery_has_token(leaf, "terrain") ||
		scenery_has_token(leaf, "moss") || scenery_has_token(leaf, "loam") ||
		scenery_has_token(leaf, "marsh") || scenery_has_token(leaf, "ash"))
		return 1;
	return 0;
}

static int scenery_is_ground_vote_shader(const char *folded)
{
	const char *slash, *leaf;

	if (scenery_is_terrain_pbr_shader(folded))
		return 1;
	if (!folded || scenery_is_non_bsp_path(folded))
		return 0;
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	/* b40_cliff_snow is half walkable snowbanks / half snow ledges; count it as an outdoor
	 * ground vote so b40/c40 never lose Tier 1 map-biome detection to shared interior tags. */
	return strstr(leaf, "cliff_snow") != NULL;
}

/* Classify vertical/steep canyon & cliff walls and resolve canonical per-surface Cliff archetype:
 *   0 = COASTAL_SANDSTONE (b30)
 *   1 = SANDSTONE         (a50, bloodgulch)
 *   2 = GRANITE_SLATE     (a30, beavercreek)
 *   3 = SNOW_ROCK         (b40_cliff_wall)
 *   4 = BASALT            (d20)
 *   5 = CLIFF_ICE         (sidewinder cliff)
 *   6 = SNOW_LEDGE        (b40_cliff_snow)
 * Note: flat walkable canyon floors b40_cliff_cmap* and frozen lakes b40_cliff_ice* are
 * intentionally routed to XGPU_SCENERY_FAMILY_TERRAIN, not CLIFF. */
static int scenery_classify_cliff_shader(const char *folded, uint32_t map_biome, uint32_t *out_profile)
{
	const char *slash, *leaf;
	uint32_t prof;

	if (out_profile)
		*out_profile = 0u;
	if (!folded || strncmp(folded, "levels/", 7) != 0 || scenery_is_non_bsp_path(folded))
		return 0;
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;

	/* Retail canonical cliffs with exact per-surface archetypes */
	if (strcmp(folded, "levels/a30/shaders/cliff rock") == 0 ||
		strcmp(folded, "levels/a30/shaders/cliff rock fallen") == 0 ||
		strcmp(folded, "levels/a30/shaders/cliff rock tiled") == 0 ||
		strcmp(folded, "levels/test/beavercreek/shaders/beavercreek cliffs") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_GRANITE_SLATE;
		return 1;
	}
	if (strcmp(folded, "levels/a50/shaders/a50 cliff_inner") == 0 ||
		strcmp(folded, "levels/a50/shaders/a50 cliff_innerb") == 0 ||
		strcmp(folded, "levels/a50/shaders/a50 cliff_outer") == 0)
	{
		/* d20 (Keyes) reuses levels/a50/shaders/a50 cliff_inner in the Flood-corrupted night canyon */
		if (out_profile)
			*out_profile = (map_biome == XGPU_SCENERY_ROCK_VOLCANIC)
				? XGPU_SCENERY_CLIFF_BASALT : XGPU_SCENERY_CLIFF_SANDSTONE;
		return 1;
	}
	if (strcmp(folded, "levels/d20/shaders/a50 cliffs_innerb") == 0 ||
		strcmp(folded, "levels/d20/shaders/a50 cliffs_innerc") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_BASALT;
		return 1;
	}
	if (strcmp(folded, "levels/test/beavercreek/shaders/beavercreek boulder") == 0)
	{
		/* Shared BSP rock outcrop used by both bloodgulch (sandstone) and beavercreek (granite). */
		if (out_profile)
			*out_profile = (map_biome != UINT32_MAX) ? map_biome : XGPU_SCENERY_CLIFF_GRANITE_SLATE;
		return 1;
	}
	if (strcmp(folded, "levels/test/bloodgulch/shaders/cap_cliff01b") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_SANDSTONE;
		return 1;
	}
	if (strcmp(folded, "levels/b30/shaders/cliffs") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_COASTAL_SANDSTONE;
		return 1;
	}
	if (strcmp(folded, "levels/b40/shaders/b40_cliff_wall") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_SNOW_ROCK;
		return 1;
	}
	if (strcmp(folded, "levels/b40/shaders/b40_cliff_snow") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_SNOW_LEDGE;
		return 1;
	}
	if (strcmp(folded, "levels/test/sidewinder/shaders/sidewinder cliff") == 0)
	{
		if (out_profile)
			*out_profile = XGPU_SCENERY_CLIFF_ICE;
		return 1;
	}

	/* Flat walkable b40_cliff_cmap* and frozen lakes b40_cliff_ice* belong to TERRAIN, not CLIFF. */
	if (strstr(leaf, "b40_cliff_cmap") != NULL || strstr(leaf, "b40_cliff_ice") != NULL)
		return 0;

	/* Halo PC MP & Custom Edition fallback: canyon/cliff/rock wall & boulder shaders under levels/ */
	if ((strstr(leaf, "cliff") != NULL || scenery_has_token(leaf, "rock") ||
		 scenery_has_token(leaf, "rocks") || scenery_has_token(leaf, "boulder")) &&
		strstr(leaf, "metal") == NULL && strstr(leaf, "ladder") == NULL &&
		strstr(leaf, "icefall") == NULL && strstr(leaf, "water") == NULL &&
		strstr(leaf, "glass") == NULL && strstr(leaf, "light") == NULL &&
		strstr(leaf, "pipe") == NULL && strstr(leaf, "ground") == NULL &&
		strstr(leaf, "floor") == NULL && strstr(leaf, "panel") == NULL)
	{
		if (scenery_has_token(leaf, "ice") || strstr(leaf, "glacier") != NULL)
			prof = XGPU_SCENERY_CLIFF_ICE;
		else if (scenery_has_token(leaf, "snow") || scenery_has_token(leaf, "frost"))
			prof = XGPU_SCENERY_CLIFF_SNOW_LEDGE;
		else if (strstr(leaf, "volcanic") != NULL || scenery_has_token(leaf, "basalt") ||
			scenery_has_token(leaf, "lava") || strstr(folded, "dangercanyon") != NULL ||
			strstr(folded, "danger_canyon") != NULL)
			prof = XGPU_SCENERY_CLIFF_BASALT;
		else if (strstr(leaf, "granite") != NULL || strstr(leaf, "slate") != NULL ||
			strstr(leaf, "moss") != NULL || strstr(leaf, "forest") != NULL)
			prof = XGPU_SCENERY_CLIFF_GRANITE_SLATE;
		else if (strstr(leaf, "beach") != NULL || strstr(leaf, "coastal") != NULL ||
			strstr(folded, "deathisland") != NULL)
			prof = XGPU_SCENERY_CLIFF_COASTAL_SANDSTONE;
		else if (strstr(leaf, "sand") != NULL || strstr(leaf, "desert") != NULL)
			prof = XGPU_SCENERY_CLIFF_SANDSTONE;
		else if (map_biome != UINT32_MAX)
			prof = map_biome;
		else
			prof = scenery_infer_path_biome(folded);

		if (out_profile)
			*out_profile = prof;
		return 1;
	}
	return 0;
}

uint32_t xgpu_vulkan_scenery_classify_shader_ex(const char *name, uint32_t map_biome,
	int is_campaign, uint32_t *out_profile)
{
	char folded[256];
	uint32_t cliff_prof = 0u;

	if (out_profile)
		*out_profile = 0u;
	if (!name || !name[0])
		return XGPU_SCENERY_FAMILY_NONE;
	scenery_fold_copy(name, folded, sizeof(folded));

	if (strncmp(folded, "scenery/rocks/", 14) == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_ROCKS"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = scenery_resolve_rock_archetype(folded, map_biome);
		return XGPU_SCENERY_FAMILY_ROCK;
	}
	{
		int is_flora = (strncmp(folded, "scenery/trees/", 14) == 0 ||
			strncmp(folded, "scenery/plants/", 15) == 0 ||
			(strstr(folded, "/scenery/") != NULL &&
				(strstr(folded, "snowbush") != NULL ||
				 strstr(folded, "c10_bigplant") != NULL ||
				 strstr(folded, "c10_smallplant") != NULL ||
				 strstr(folded, "c10_plantclump") != NULL)));
		if (is_flora)
		{
			const char *slash = strrchr(folded, '/');
			const char *leaf = slash ? (slash + 1) : folded;
			size_t llen = strlen(leaf);
			int is_bark = (strstr(leaf, "trunk") != NULL ||
				strstr(leaf, "stump") != NULL ||
				(llen >= 4 && strcmp(leaf + llen - 4, "bark") == 0));

			if (!scenery_env_enabled("HALO_SCENERY_FLORA"))
				return XGPU_SCENERY_FAMILY_NONE;
			if (out_profile)
				*out_profile = (map_biome != UINT32_MAX) ? map_biome : scenery_infer_rock_profile(folded);
			return is_bark ? XGPU_SCENERY_FAMILY_FLORA_BARK : XGPU_SCENERY_FAMILY_FLORA_LEAF;
		}
	}
	if ((strncmp(folded, "weapons/shotgun/shaders/", 24) == 0 ||
		 strncmp(folded, "weapons/sniper rifle/shaders/", 29) == 0 ||
		 strncmp(folded, "weapons/rocket launcher/", 24) == 0) &&
		scenery_env_enabled("HALO_UNSC_ARSENAL_R1"))
	{
		uint32_t prof = UINT32_MAX;

		if (strcmp(folded, "weapons/shotgun/shaders/shotgun gun") == 0)
			prof = XGPU_SCENERY_UNSC_SG_GUN;
		else if (strcmp(folded, "weapons/shotgun/shaders/shotgun light") == 0)
			prof = XGPU_SCENERY_UNSC_SG_LIGHT;
		else if (strcmp(folded, "weapons/shotgun/shaders/shotgun shell") == 0)
			prof = XGPU_SCENERY_UNSC_SG_SHELL;
		else if (strcmp(folded, "weapons/shotgun/shaders/shotgun_card") == 0)
			prof = XGPU_SCENERY_UNSC_SG_CARD;
		else if (strcmp(folded, "weapons/shotgun/shaders/shotgun decal") == 0)
			prof = XGPU_SCENERY_UNSC_SG_DECAL;
		else if (strcmp(folded, "weapons/sniper rifle/shaders/sniper rifle decal") == 0)
			prof = XGPU_SCENERY_UNSC_SR_DECAL;
		else if (strcmp(folded, "weapons/sniper rifle/shaders/sniper rifle metal") == 0)
			prof = XGPU_SCENERY_UNSC_SR_METAL;
		else if (strcmp(folded, "weapons/sniper rifle/shaders/sniper rifle grip") == 0)
			prof = XGPU_SCENERY_UNSC_SR_GRIP;
		else if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher body") == 0)
			prof = XGPU_SCENERY_UNSC_RL_BODY;
		else if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher tubes") == 0)
			prof = XGPU_SCENERY_UNSC_RL_TUBES;
		else if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher grip") == 0)
			prof = XGPU_SCENERY_UNSC_RL_GRIP;
		else if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher ends") == 0)
			prof = XGPU_SCENERY_UNSC_RL_ENDS;
		else if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher decal") == 0)
			prof = XGPU_SCENERY_UNSC_RL_DECAL;
		else if (strcmp(folded, "weapons/rocket launcher/projectile/shaders/rocket launcher hull") == 0)
			prof = XGPU_SCENERY_UNSC_RL_HULL;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_UNSC_ARSENAL;
		}
	}
	if (strcmp(folded, "weapons/shotgun/shaders/shotgun gun") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		return XGPU_SCENERY_FAMILY_FP_SHOTGUN;
	}
	if (strncmp(folded, "weapons/pistol/", 15) == 0 && scenery_env_enabled("HALO_MAGNUM_R1"))
	{
		uint32_t prof;

		if (strcmp(folded, "weapons/pistol/fp/shaders/silver") == 0)
			prof = XGPU_SCENERY_MAGNUM_SILVER;
		else if (strcmp(folded, "weapons/pistol/fp/shaders/black") == 0)
			prof = XGPU_SCENERY_MAGNUM_BLACK;
		else if (strcmp(folded, "weapons/pistol/fp/shaders/bullet") == 0)
			prof = XGPU_SCENERY_MAGNUM_BULLET;
		else if (strcmp(folded, "weapons/pistol/shaders/p lod") == 0)
			prof = XGPU_SCENERY_MAGNUM_LOD;
		else
			prof = UINT32_MAX;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_MAGNUM;
		}
	}
	if (strcmp(folded, "weapons/pistol/fp/shaders/silver") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_PISTOL_SILVER;
		return XGPU_SCENERY_FAMILY_FP_PISTOL;
	}
	if (strcmp(folded, "weapons/pistol/fp/shaders/black") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_PISTOL_BLACK;
		return XGPU_SCENERY_FAMILY_FP_PISTOL;
	}
	if (strncmp(folded, "characters/cyborg/fp/shaders/", 29) == 0)
	{
		const char *leaf = folded + 29;
		const int is_mp = (is_campaign == 2);

		if (scenery_env_enabled("HALO_FP_HANDS_R1"))
		{
			if (strcmp(leaf, "armor hands") == 0)
			{
				if (out_profile)
					*out_profile = (is_mp && scenery_env_enabled("HALO_ACTOR_CHIEF_MP_R15")) ?
						XGPU_SCENERY_FP_HANDS_ARMOR_MP : XGPU_SCENERY_FP_HANDS_ARMOR;
				return XGPU_SCENERY_FAMILY_FP_HANDS;
			}
			if (strcmp(leaf, "rubber hands") == 0)
			{
				if (out_profile)
					*out_profile = XGPU_SCENERY_FP_HANDS_RUBBER;
				return XGPU_SCENERY_FAMILY_FP_HANDS;
			}
		}
	}
	if (strcmp(folded, "characters/cyborg/fp/shaders/rubber hands") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		return XGPU_SCENERY_FAMILY_FP_GLOVE;
	}
	/* Master Chief R15 variant-aware material gate:
	 *   is_campaign == 1: Campaign Chief (characters/cyborg/shaders/armor -> profile 0, visor -> 1)
	 *   is_campaign == 2: Multiplayer Spartans (armor -> profile 2 [MP per-instance paint], visor -> 1)
	 *   is_campaign == 0: UI / menu preview / unrecognized maps (strictly excluded -> NONE)
	 * Energy shield passes (light shield, light shield generator) and characters/cyborg/fp/shaders/
	 * are always strictly excluded. */
	if (is_campaign != 0 && strncmp(folded, "characters/cyborg/shaders/", 26) == 0)
	{
		const char *leaf = folded + 26;
		const int is_mp = (is_campaign == 2);

		if (!scenery_env_enabled("HALO_ACTOR_CHIEF_R15"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (is_mp && !scenery_env_enabled("HALO_ACTOR_CHIEF_MP_R15"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "armor") == 0)
		{
			if (out_profile)
				*out_profile = is_mp ? 2u : XGPU_SCENERY_CHIEF_ARMOR;
			return XGPU_SCENERY_FAMILY_CHIEF;
		}
		if (strcmp(leaf, "visor") == 0)
		{
			if (out_profile)
				*out_profile = XGPU_SCENERY_CHIEF_VISOR;
			return XGPU_SCENERY_FAMILY_CHIEF;
		}
		return XGPU_SCENERY_FAMILY_NONE;
	}
	if (strcmp(folded, "weapons/frag grenade/shaders/frag metal") == 0)
	{
		if (!scenery_env_enabled("HALO_FRAG_GRENADE_R2"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_FRAG_BODY;
		return XGPU_SCENERY_FAMILY_FRAG_GRENADE;
	}
	if (strcmp(folded, "weapons/frag grenade/shaders/frag plastic") == 0)
	{
		if (!scenery_env_enabled("HALO_FRAG_GRENADE_R2"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_FRAG_UPPER;
		return XGPU_SCENERY_FAMILY_FRAG_GRENADE;
	}
	if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher grip") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_LAUNCHER_R5") || !scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_LAUNCHER_GRIP;
		return XGPU_SCENERY_FAMILY_FP_LAUNCHER;
	}
	if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher body") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_LAUNCHER_R5") || !scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_LAUNCHER_BODY;
		return XGPU_SCENERY_FAMILY_FP_LAUNCHER;
	}
	if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher tubes") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_LAUNCHER_R5") || !scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_LAUNCHER_TUBES;
		return XGPU_SCENERY_FAMILY_FP_LAUNCHER;
	}
	if (strcmp(folded, "weapons/sniper rifle/shaders/sniper rifle metal") == 0 ||
		strcmp(folded, "weapons/sniper rifle/fp/shaders/sniper rifle metal") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_SNIPER_METAL;
		return XGPU_SCENERY_FAMILY_FP_SNIPER;
	}
	if (strcmp(folded, "weapons/sniper rifle/shaders/sniper rifle grip") == 0 ||
		strcmp(folded, "weapons/sniper rifle/fp/shaders/sniper rifle grip") == 0)
	{
		if (!scenery_env_enabled("HALO_FP_FINISH"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_SNIPER_GRIP;
		return XGPU_SCENERY_FAMILY_FP_SNIPER;
	}
	if (strncmp(folded, "vehicles/warthog/shaders/", 25) == 0 ||
		strncmp(folded, "vehicles/rwarthog/shaders/", 26) == 0)
	{
		const char *leaf = strrchr(folded, '/');
		leaf = leaf ? (leaf + 1) : folded;
		if (!scenery_env_enabled("HALO_VEHICLE_WARTHOG"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "warthog chain gun_blur") == 0)
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "warthog hull") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_HULL; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "warthog tires") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_TIRES; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "warthog chain gun") == 0 || strcmp(leaf, "rwarthog gun") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_TURRET; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "warthog lights") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_LIGHTS; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "warthog windshield") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_WINDSHIELD; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "decal speedometer") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_DECAL_SPEED; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "decal buttons") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_DECAL_BUTTONS; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "decal sensor") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_DECAL_SENSOR; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "decal velocity") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_DECAL_VELOCITY; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "meter engine") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_METER_ENGINE; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "meter sensor") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_METER_SENSOR; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "meter speedometer") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_METER_SPEED; return XGPU_SCENERY_FAMILY_WARTHOG; }
		if (strcmp(leaf, "chain gun belt ammo") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WARTHOG_AMMO_BELT; return XGPU_SCENERY_FAMILY_WARTHOG; }
	}
	if (strncmp(folded, "vehicles/pelican/shaders/", 25) == 0)
	{
		const char *leaf = folded + 25;
		uint32_t pprof = UINT32_MAX;

		if (!scenery_env_enabled("HALO_VEHICLE_PELICAN"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "hull") == 0)
			pprof = XGPU_SCENERY_PELICAN_HULL;
		else if (strcmp(leaf, "pelican_bay") == 0)
			pprof = XGPU_SCENERY_PELICAN_BAY;
		else if (strcmp(leaf, "bay_floor") == 0)
			pprof = XGPU_SCENERY_PELICAN_BAY_FLOOR;
		else if (strcmp(leaf, "bay_cargo_net") == 0)
			pprof = XGPU_SCENERY_PELICAN_BAY_SEAT_NET;
		else if (strcmp(leaf, "decals") == 0)
			pprof = XGPU_SCENERY_PELICAN_DECALS;
		else if (strcmp(leaf, "cockpit") == 0)
			pprof = XGPU_SCENERY_PELICAN_COCKPIT;
		else if (strcmp(leaf, "pelican_glass") == 0)
			pprof = XGPU_SCENERY_PELICAN_GLASS;
		if (pprof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = pprof;
			return XGPU_SCENERY_FAMILY_PELICAN;
		}
	}
	if (strncmp(folded, "vehicles/scorpion/shaders/", 26) == 0)
	{
		if (!scenery_env_enabled("HALO_VEHICLE_SCORPION_R4"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "vehicles/scorpion/shaders/hull_reflective") == 0 ||
			strcmp(folded, "vehicles/scorpion/shaders/hull_non_reflective") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SCORPION_HULL; return XGPU_SCENERY_FAMILY_SCORPION; }
		if (strcmp(folded, "vehicles/scorpion/shaders/hull_darkened") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SCORPION_HULL_DARKENED; return XGPU_SCENERY_FAMILY_SCORPION; }
		if (strcmp(folded, "vehicles/scorpion/shaders/hull_double%") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SCORPION_HULL_DOUBLE; return XGPU_SCENERY_FAMILY_SCORPION; }
		if (strcmp(folded, "vehicles/scorpion/shaders/headlight") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SCORPION_HEADLIGHT; return XGPU_SCENERY_FAMILY_SCORPION; }
		if (strcmp(folded, "vehicles/scorpion/shaders/tread_left") == 0 ||
			strcmp(folded, "vehicles/scorpion/shaders/tread_right") == 0 ||
			strcmp(folded, "vehicles/scorpion/shaders/scorpion treads") == 0 ||
			strcmp(folded, "vehicles/scorpion/shaders/treads") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SCORPION_TREAD; return XGPU_SCENERY_FAMILY_SCORPION; }
	}
	if (strncmp(folded, "vehicles/ghost/shaders/", 23) == 0)
	{
		const char *leaf = folded + 23;

		if (!scenery_env_enabled("HALO_VEHICLE_GHOST_R7"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "ghost hull metal") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_GHOST_HULL; return XGPU_SCENERY_FAMILY_GHOST; }
		if (strcmp(leaf, "ghost self illuminated") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_GHOST_SELF_ILLUM; return XGPU_SCENERY_FAMILY_GHOST; }
		if (strcmp(leaf, "ghost hull diffuse shine") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_GHOST_DIFFUSE_SHINE; return XGPU_SCENERY_FAMILY_GHOST; }
	}
	if (strncmp(folded, "powerups/", 9) == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_PICKUPS"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "powerups/healthpack/shaders/healthpack") == 0 ||
			strcmp(folded, "powerups/health pack/shaders/healthpack") == 0 ||
			strcmp(folded, "powerups/health pack/shaders/health pack") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_PICKUP_HEALTH_PACK; return XGPU_SCENERY_FAMILY_PICKUPS; }
		/* Retail Bungie swap: "over shield" tag = Active Camouflage (blue pyramid);
		 * "active camoflage" tag = Overshield (red/coral cube). */
		if (strcmp(folded, "powerups/over shield/shaders/over shield") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_PICKUP_CAMO_CORE; return XGPU_SCENERY_FAMILY_PICKUPS; }
		if (strcmp(folded, "powerups/over shield/shaders/powerup glass") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_PICKUP_CAMO_GLASS; return XGPU_SCENERY_FAMILY_PICKUPS; }
		if (strcmp(folded, "powerups/active camoflage/shaders/active camoflage") == 0 ||
			strcmp(folded, "powerups/active camouflage/shaders/active camouflage") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_PICKUP_SHIELD_CORE; return XGPU_SCENERY_FAMILY_PICKUPS; }
		if (strcmp(folded, "powerups/active camoflage/shaders/powerup glass") == 0 ||
			strcmp(folded, "powerups/active camouflage/shaders/powerup glass") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_PICKUP_SHIELD_GLASS; return XGPU_SCENERY_FAMILY_PICKUPS; }
		if (strcmp(folded, "powerups/active camoflage/shaders/powerup edge") == 0 ||
			strcmp(folded, "powerups/active camouflage/shaders/powerup edge") == 0 ||
			strcmp(folded, "powerups/over shield/shaders/powerup edge") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_PICKUP_SHIELD_EDGE; return XGPU_SCENERY_FAMILY_PICKUPS; }
	}
	if (strncmp(folded, "vehicles/banshee/shaders/", 25) == 0)
	{
		const char *leaf = folded + 25;

		if (!scenery_env_enabled("HALO_VEHICLE_BANSHEE_R3"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "banshee") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_BANSHEE_HULL; return XGPU_SCENERY_FAMILY_BANSHEE; }
		if (strcmp(leaf, "banshee_burned") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_BANSHEE_BURNED; return XGPU_SCENERY_FAMILY_BANSHEE; }
	}
	if (strncmp(folded, "vehicles/wraith/shaders/", 24) == 0)
	{
		const char *leaf = folded + 24;

		if (!scenery_env_enabled("HALO_VEHICLE_WRAITH_R4"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "wraith shiny") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WRAITH_SHINY; return XGPU_SCENERY_FAMILY_WRAITH; }
		if (strcmp(leaf, "wraith diffuse") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_WRAITH_DIFFUSE; return XGPU_SCENERY_FAMILY_WRAITH; }
	}
	if (strncmp(folded, "vehicles/c gun turret/shaders/", 30) == 0 ||
		strncmp(folded, "vehicles/c_gun_turret/shaders/", 30) == 0)
	{
		const char *leaf = folded + 30;

		if (!scenery_env_enabled("HALO_VEHICLE_SHADE_R5"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "gun turret base") == 0 || strcmp(leaf, "gun_turret_base") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SHADE_BASE; return XGPU_SCENERY_FAMILY_SHADE; }
		if (strcmp(leaf, "gun turret weapon") == 0 || strcmp(leaf, "gun_turret_weapon") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SHADE_WEAPON; return XGPU_SCENERY_FAMILY_SHADE; }
		if (strcmp(leaf, "beam tendril") == 0 || strcmp(leaf, "beam_tendril") == 0)
			{ if (out_profile) *out_profile = XGPU_SCENERY_SHADE_BEAM; return XGPU_SCENERY_FAMILY_SHADE; }
	}
	if (strncmp(folded, "characters/jackal/shaders/", 26) == 0)
	{
		const char *leaf = folded + 26;
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_JACKAL_R4"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "jackal teeth and spikes") == 0)
			prof = XGPU_SCENERY_JACKAL_TEETH;
		else if (strcmp(leaf, "jackal head") == 0)
			prof = XGPU_SCENERY_JACKAL_HEAD;
		else if (strcmp(leaf, "jackal eyes") == 0)
			prof = XGPU_SCENERY_JACKAL_EYES;
		else if (strcmp(leaf, "jackal arms") == 0)
			prof = XGPU_SCENERY_JACKAL_ARMS;
		else if (strcmp(leaf, "jackal torso") == 0)
			prof = XGPU_SCENERY_JACKAL_TORSO;
		else if (strcmp(leaf, "jackal legs") == 0)
			prof = XGPU_SCENERY_JACKAL_LEGS;
		else if (strcmp(leaf, "jackal shield") == 0)
			prof = XGPU_SCENERY_JACKAL_SHIELD;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_JACKAL;
	}
	if (strncmp(folded, "characters/marine_armored/shaders/", 34) == 0 ||
		strncmp(folded, "characters/marine armored/shaders/", 34) == 0)
	{
		const char *leaf = folded + 34;
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_HUMAN_R6"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "marine_helmet") == 0 || strcmp(leaf, "marine_helmet_hires") == 0)
			prof = XGPU_SCENERY_HUMAN_MARINE_HELMET;
		else if (strcmp(leaf, "marine_hud") == 0 || strcmp(leaf, "marine_helmet_hud_hires") == 0)
			prof = XGPU_SCENERY_HUMAN_MARINE_HUD;
		else if (strcmp(leaf, "marine_arms") == 0 || strcmp(leaf, "marine_arms_johnson") == 0)
			prof = XGPU_SCENERY_HUMAN_MARINE_ARMS;
		else if (strcmp(leaf, "marine_legs") == 0)
			prof = XGPU_SCENERY_HUMAN_MARINE_LEGS;
		else if (strcmp(leaf, "marine_torso") == 0)
			prof = XGPU_SCENERY_HUMAN_MARINE_TORSO;
		else if (strncmp(leaf, "face_", 5) == 0)
			prof = XGPU_SCENERY_HUMAN_FACE;
		else if (strncmp(leaf, "eyes_", 5) == 0)
			prof = XGPU_SCENERY_HUMAN_EYES;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_HUMAN;
	}
	if (strncmp(folded, "characters/marine/shaders/", 26) == 0)
	{
		const char *leaf = folded + 26;
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_HUMAN_R6"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "marine_body") == 0 || strcmp(leaf, "marine_body johnson") == 0 ||
			strcmp(leaf, "marine_body_johnson") == 0)
			prof = XGPU_SCENERY_HUMAN_FIELD_BODY;
		else if (strcmp(leaf, "marine_hats") == 0)
			prof = XGPU_SCENERY_HUMAN_FIELD_HAT;
		else if (strncmp(leaf, "face_", 5) == 0)
			prof = XGPU_SCENERY_HUMAN_FACE;
		else if (strncmp(leaf, "eyes_", 5) == 0)
			prof = XGPU_SCENERY_HUMAN_EYES;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_HUMAN;
	}
	if (strncmp(folded, "characters/crewman/shaders/", 27) == 0)
	{
		const char *leaf = folded + 27;

		if (!scenery_env_enabled("HALO_ACTOR_HUMAN_R6"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "crewman_body") == 0 || strcmp(leaf, "crewman_body_flesh") == 0)
		{
			if (out_profile)
				*out_profile = XGPU_SCENERY_HUMAN_CREW_BODY;
			return XGPU_SCENERY_FAMILY_HUMAN;
		}
		return XGPU_SCENERY_FAMILY_NONE;
	}
	if (strncmp(folded, "characters/pilot/shaders/", 25) == 0)
	{
		const char *leaf = folded + 25;
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_HUMAN_R6"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(leaf, "pilot_body") == 0)
			prof = XGPU_SCENERY_HUMAN_PILOT_BODY;
		else if (strcmp(leaf, "teeth pilot") == 0 || strcmp(leaf, "teeth_pilot") == 0)
			prof = XGPU_SCENERY_HUMAN_TEETH;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_HUMAN;
	}
	if (strncmp(folded, "characters/elite/", 17) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_ELITE_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "characters/elite/elite_special/shaders/elite special body") == 0)
			prof = XGPU_SCENERY_ELITE_SPECIAL;
		else if (strcmp(folded, "characters/elite/shaders/elite arms") == 0)
			prof = XGPU_SCENERY_ELITE_ARMS;
		else if (strcmp(folded, "characters/elite/shaders/elite head") == 0)
			prof = XGPU_SCENERY_ELITE_HEAD;
		else if (strcmp(folded, "characters/elite/shaders/elite heada") == 0)
			prof = XGPU_SCENERY_ELITE_HEADA;
		else if (strcmp(folded, "characters/elite/shaders/elite legs") == 0)
			prof = XGPU_SCENERY_ELITE_LEGS;
		else if (strcmp(folded, "characters/elite/shaders/elite legsa") == 0)
			prof = XGPU_SCENERY_ELITE_LEGSA;
		else if (strcmp(folded, "characters/elite/shaders/elite torso") == 0)
			prof = XGPU_SCENERY_ELITE_TORSO;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_ELITE;
	}
	if (strncmp(folded, "characters/grunt/shaders/", 25) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_GRUNT_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "characters/grunt/shaders/grunt arms and legs") == 0)
			prof = XGPU_SCENERY_GRUNT_ARMS_LEGS;
		else if (strcmp(folded, "characters/grunt/shaders/grunt diffuse") == 0)
			prof = XGPU_SCENERY_GRUNT_DIFFUSE;
		else if (strcmp(folded, "characters/grunt/shaders/grunt head and back") == 0)
			prof = XGPU_SCENERY_GRUNT_HEAD_BACK;
		else if (strcmp(folded, "characters/grunt/shaders/grunt torso") == 0)
			prof = XGPU_SCENERY_GRUNT_TORSO;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_GRUNT;
	}
	if (strncmp(folded, "vehicles/c_dropship/shaders/", 28) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_VEHICLE_SPIRIT_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "vehicles/c_dropship/shaders/c_dropship") == 0)
			prof = XGPU_SCENERY_SPIRIT_HULL;
		else if (strcmp(folded, "vehicles/c_dropship/shaders/c_dropship_fresnel") == 0)
			prof = XGPU_SCENERY_SPIRIT_FRESNEL;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_SPIRIT;
	}
	if (strncmp(folded, "characters/floodcombat", 22) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_FLOOD_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "characters/floodcombat elite/shaders/floodcombat elite skin") == 0)
			prof = XGPU_SCENERY_FLOOD_ELITE;
		else if (strcmp(folded, "characters/floodcombat elite/shaders/floodelite_damaged") == 0)
			prof = XGPU_SCENERY_FLOOD_ELITE_DAMAGED;
		else if (strcmp(folded, "characters/floodcombat_human/shaders/floodhuman") == 0)
			prof = XGPU_SCENERY_FLOOD_HUMAN;
		else if (strcmp(folded, "characters/floodcombat_human/shaders/floodhuman_damaged") == 0)
			prof = XGPU_SCENERY_FLOOD_HUMAN_DAMAGED;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_FLOOD;
	}
	if (strncmp(folded, "characters/hunter/shaders/", 26) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_HUNTER_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "characters/hunter/shaders/fuel_gun") == 0)
			prof = XGPU_SCENERY_HUNTER_GUN;
		else if (strcmp(folded, "characters/hunter/shaders/hunter arm and legs") == 0)
			prof = XGPU_SCENERY_HUNTER_LIMBS;
		else if (strcmp(folded, "characters/hunter/shaders/hunter arm huge") == 0)
			prof = XGPU_SCENERY_HUNTER_SHIELD;
		else if (strcmp(folded, "characters/hunter/shaders/hunter head") == 0)
			prof = XGPU_SCENERY_HUNTER_HEAD;
		else if (strcmp(folded, "characters/hunter/shaders/hunter torso") == 0)
			prof = XGPU_SCENERY_HUNTER_TORSO;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_HUNTER;
	}
	if (strncmp(folded, "weapons/plasma rifle/", 21) == 0 ||
		strncmp(folded, "weapons/plasma pistol/", 22) == 0 ||
		strncmp(folded, "weapons/needler/", 16) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_COV_WEAPONS_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "weapons/plasma rifle/fp/shaders/gun") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PR_GUN;
		else if (strcmp(folded, "weapons/plasma rifle/fp/shaders/dull") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PR_DULL;
		else if (strcmp(folded, "weapons/plasma rifle/fp/shaders/luminous") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PR_LUMINOUS;
		else if (strcmp(folded, "weapons/plasma rifle/fp/shaders/amber") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PR_AMBER;
		else if (strcmp(folded, "weapons/plasma rifle/shaders/pr lod") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PR_LOD;
		else if (strcmp(folded, "weapons/plasma pistol/shaders/pp shiney") == 0 ||
			strcmp(folded, "weapons/plasma pistol/fp/shaders/pp shiney") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PP_SHINEY;
		else if (strcmp(folded, "weapons/plasma pistol/shaders/pp dull") == 0 ||
			strcmp(folded, "weapons/plasma pistol/fp/shaders/pp dull") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PP_DULL;
		else if (strcmp(folded, "weapons/plasma pistol/shaders/pp luminous") == 0 ||
			strcmp(folded, "weapons/plasma pistol/fp/shaders/pp luminous") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PP_LUMINOUS;
		else if (strcmp(folded, "weapons/plasma pistol/shaders/pp lod") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_PP_LOD;
		else if (strcmp(folded, "weapons/needler/shaders/needler gun") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_ND_GUN;
		else if (strcmp(folded, "weapons/needler/shaders/needler dull") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_ND_DULL;
		else if (strcmp(folded, "weapons/needler/shaders/needler lod") == 0)
			prof = XGPU_SCENERY_COV_WEAPONS_ND_LOD;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_COV_WEAPONS;
	}
	if (strncmp(folded, "weapons/assault rifle/", 22) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_FP_AR_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "weapons/assault rifle/fp/shaders/gun") == 0)
			prof = XGPU_SCENERY_FP_AR_GUN;
		else if (strcmp(folded, "weapons/assault rifle/fp/shaders/grip") == 0)
			prof = XGPU_SCENERY_FP_AR_GRIP;
		else if (strcmp(folded, "weapons/assault rifle/fp/shaders/display") == 0)
			prof = XGPU_SCENERY_FP_AR_DISPLAY;
		else if (strcmp(folded, "weapons/assault rifle/shaders/ar lod") == 0)
			prof = XGPU_SCENERY_FP_AR_LOD;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_FP_AR;
	}
	if (strcmp(folded, "characters/monitor/shaders/monitor") == 0 ||
		strcmp(folded, "characters/sentinel/shaders/sentinel_metal") == 0)
	{
		if (!scenery_env_enabled("HALO_ACTOR_FORERUNNER_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = (folded[11] == 'm') ? XGPU_SCENERY_FORERUNNER_MONITOR : XGPU_SCENERY_FORERUNNER_SENTINEL;
		return XGPU_SCENERY_FAMILY_FORERUNNER;
	}
	if (strncmp(folded, "characters/flood", 16) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_FLOOD_FORMS_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "characters/floodcarrier/shaders/floodcarrier skin") == 0)
			prof = XGPU_SCENERY_FLOOD_FORMS_CARRIER;
		else if (strcmp(folded, "characters/flood_captain/shaders/flood_captain") == 0)
			prof = XGPU_SCENERY_FLOOD_FORMS_CAPTAIN;
		else if (strcmp(folded, "characters/flood_infection/shaders/flood_infection") == 0)
			prof = XGPU_SCENERY_FLOOD_FORMS_INFECTION;
		else if (strcmp(folded, "characters/flood_infection/shaders/infection_tentacles") == 0)
			prof = XGPU_SCENERY_FLOOD_FORMS_TENTACLES;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_FLOOD_FORMS;
	}
	if (strncmp(folded, "characters/captain/shaders/", 27) == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_ACTOR_CAPTAIN_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "characters/captain/shaders/captain_body") == 0)
			prof = XGPU_SCENERY_CAPTAIN_BODY;
		else if (strcmp(folded, "characters/captain/shaders/captain_head") == 0)
			prof = XGPU_SCENERY_CAPTAIN_HEAD;
		else if (strcmp(folded, "characters/captain/shaders/captain_eyes") == 0)
			prof = XGPU_SCENERY_CAPTAIN_EYES;
		else if (strcmp(folded, "characters/captain/shaders/captain_patches") == 0)
			prof = XGPU_SCENERY_CAPTAIN_PATCHES;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_CAPTAIN;
	}
	if (strncmp(folded, "vehicles/lifepod", 16) == 0 ||
		strcmp(folded, "scenery/vehicles/lifepod_crashed/shaders/lifepod_hull_crashed") == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_VEHICLE_BUMBLEBEE_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "vehicles/lifepod/shaders/lifepod_hull") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_HULL;
		else if (strcmp(folded, "vehicles/lifepod/shaders/lifepod_hull_lod") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_HULL_LOD;
		else if (strcmp(folded, "vehicles/lifepod_entry/shaders/lifepod_burn") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_BURN;
		else if (strcmp(folded, "scenery/vehicles/lifepod_crashed/shaders/lifepod_hull_crashed") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_CRASHED;
		else if (strcmp(folded, "vehicles/lifepod/shaders/interior_metal") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_INT_METAL;
		else if (strcmp(folded, "vehicles/lifepod/shaders/interior_seats") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_INT_SEATS;
		else if (strcmp(folded, "vehicles/lifepod/shaders/interior_vinyl") == 0)
			prof = XGPU_SCENERY_BUMBLEBEE_INT_VINYL;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_BUMBLEBEE;
	}
	if (strncmp(folded, "weapons/plasma grenade/shaders/", 31) == 0 ||
		strcmp(folded, "weapons/energy sword/shaders/es handle") == 0)
	{
		uint32_t prof;

		if (!scenery_env_enabled("HALO_COV_GEAR_R1"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (strcmp(folded, "weapons/plasma grenade/shaders/pg body") == 0)
			prof = XGPU_SCENERY_COV_GEAR_PG_BODY;
		else if (strcmp(folded, "weapons/plasma grenade/shaders/pg button") == 0)
			prof = XGPU_SCENERY_COV_GEAR_PG_BUTTON;
		else if (strcmp(folded, "weapons/plasma grenade/shaders/pg light") == 0)
			prof = XGPU_SCENERY_COV_GEAR_PG_LIGHT;
		else if (strcmp(folded, "weapons/energy sword/shaders/es handle") == 0)
			prof = XGPU_SCENERY_COV_GEAR_ES_HANDLE;
		else
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = prof;
		return XGPU_SCENERY_FAMILY_COV_GEAR;
	}
	if ((strncmp(folded, "weapons/flamethrower/shaders/", 29) == 0 ||
		 strncmp(folded, "weapons/fuel rod gun/shaders/", 29) == 0 ||
		 strcmp(folded, "powerups/flamethrower ammo/shaders/ft ammo metal") == 0 ||
		 strcmp(folded, "scenery/cortana_chip/shaders/cortana_chip") == 0) &&
		scenery_env_enabled("HALO_SPECIALS_R1"))
	{
		uint32_t prof = UINT32_MAX;

		if (strcmp(folded, "weapons/flamethrower/shaders/ft gun") == 0)
			prof = XGPU_SCENERY_SPECIALS_FT_GUN;
		else if (strcmp(folded, "weapons/flamethrower/shaders/ft ammo") == 0)
			prof = XGPU_SCENERY_SPECIALS_FT_AMMO;
		else if (strcmp(folded, "weapons/fuel rod gun/shaders/fuel rod metal") == 0)
			prof = XGPU_SCENERY_SPECIALS_FR_METAL;
		else if (strcmp(folded, "weapons/fuel rod gun/shaders/fuel rod dull") == 0)
			prof = XGPU_SCENERY_SPECIALS_FR_DULL;
		else if (strcmp(folded, "weapons/fuel rod gun/shaders/fuel rod case") == 0)
			prof = XGPU_SCENERY_SPECIALS_FR_CASE;
		else if (strcmp(folded, "weapons/fuel rod gun/shaders/fuel rod ammo") == 0)
			prof = XGPU_SCENERY_SPECIALS_FR_AMMO;
		else if (strcmp(folded, "weapons/flamethrower/shaders/ft decals") == 0)
			prof = XGPU_SCENERY_SPECIALS_FT_DECALS;
		else if (strcmp(folded, "powerups/flamethrower ammo/shaders/ft ammo metal") == 0)
			prof = XGPU_SCENERY_SPECIALS_FT_METAL;
		else if (strcmp(folded, "scenery/cortana_chip/shaders/cortana_chip") == 0)
			prof = XGPU_SCENERY_SPECIALS_AI_CHIP;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_SPECIALS;
		}
	}
	if ((strcmp(folded, "weapons/ball/shaders/bone") == 0 ||
		 strncmp(folded, "weapons/flag/", 13) == 0 ||
		 strncmp(folded, "powerups/", 9) == 0) &&
		scenery_env_enabled("HALO_OBJECTIVES_R1"))
	{
		uint32_t prof = UINT32_MAX;

		if (strcmp(folded, "weapons/ball/shaders/bone") == 0)
			prof = XGPU_SCENERY_OBJ_BALL_BONE;
		else if (strcmp(folded, "weapons/flag/fp/shaders/flag fp") == 0)
			prof = XGPU_SCENERY_OBJ_FLAG_FP;
		else if (strcmp(folded, "weapons/flag/shaders/flag blade") == 0)
			prof = XGPU_SCENERY_OBJ_FLAG_BLADE;
		else if (strcmp(folded, "weapons/flag/shaders/flag brightmetal") == 0)
			prof = XGPU_SCENERY_OBJ_FLAG_BRIGHT;
		else if (strcmp(folded, "weapons/flag/shaders/flag handle") == 0)
			prof = XGPU_SCENERY_OBJ_FLAG_HANDLE;
		else if (strcmp(folded, "powerups/rocket launcher ammo/shaders/rl ammo body") == 0)
			prof = XGPU_SCENERY_OBJ_RL_BODY;
		else if (strcmp(folded, "powerups/rocket launcher ammo/shaders/rl ammo tubes") == 0)
			prof = XGPU_SCENERY_OBJ_RL_TUBES;
		else if (strcmp(folded, "powerups/rocket launcher ammo/shaders/rl ammo decal") == 0)
			prof = XGPU_SCENERY_OBJ_RL_DECAL;
		else if (strcmp(folded, "powerups/shotgun ammo/shaders/sg ammo metal") == 0)
			prof = XGPU_SCENERY_OBJ_SG_METAL;
		else if (strcmp(folded, "powerups/shotgun ammo/shaders/sg ammo decal") == 0)
			prof = XGPU_SCENERY_OBJ_SG_DECAL;
		else if (strcmp(folded, "powerups/sniper rifle ammo/shaders/sr ammo metal") == 0)
			prof = XGPU_SCENERY_OBJ_SR_METAL;
		else if (strcmp(folded, "powerups/sniper rifle ammo/shaders/sr ammo decal") == 0)
			prof = XGPU_SCENERY_OBJ_SR_DECAL;
		else if (strcmp(folded, "powerups/assault rifle ammo/shaders/ar ammo bag") == 0)
			prof = XGPU_SCENERY_OBJ_AR_BAG;
		else if (strcmp(folded, "powerups/assault rifle ammo/shaders/ar ammo handle") == 0)
			prof = XGPU_SCENERY_OBJ_AR_HANDLE;
		else if (strcmp(folded, "powerups/assault rifle ammo/shaders/ar ammo decal") == 0)
			prof = XGPU_SCENERY_OBJ_AR_DECAL;
		else if (strcmp(folded, "powerups/pistol ammo/shaders/p ammo bag") == 0)
			prof = XGPU_SCENERY_OBJ_P_BAG;
		else if (strcmp(folded, "powerups/pistol ammo/shaders/p ammo handle") == 0)
			prof = XGPU_SCENERY_OBJ_P_HANDLE;
		else if (strcmp(folded, "powerups/pistol ammo/shaders/p ammo decal") == 0)
			prof = XGPU_SCENERY_OBJ_P_DECAL;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_OBJECTIVES;
		}
	}
	if (strncmp(folded, "levels/", 7) == 0 && scenery_env_enabled("HALO_LANDMARKS_R1"))
	{
		uint32_t prof = UINT32_MAX;

		if (strcmp(folded, "levels/a10/shaders/obj-door cryo") == 0)
			prof = XGPU_SCENERY_LM_A10_CRYO_DOOR;
		else if (strcmp(folded, "levels/a10/shaders/obj-door small") == 0)
			prof = XGPU_SCENERY_LM_A10_SMALL_DOOR;
		else if (strcmp(folded, "levels/a10/shaders/obj-tech rack mount") == 0)
			prof = XGPU_SCENERY_LM_A10_TECH_RACK;
		else if (strcmp(folded, "levels/a10/shaders/obj oxy tank") == 0)
			prof = XGPU_SCENERY_LM_A10_OXY_TANK;
		else if (strcmp(folded, "levels/b30/devices/doors/door small/shaders/door lock light") == 0)
			prof = XGPU_SCENERY_LM_B30_DOOR_LOCK;
		else if (strcmp(folded, "levels/b30/devices/light fixtures/shaders/light frame") == 0)
			prof = XGPU_SCENERY_LM_B30_LIGHT_FRAME;
		else if (strcmp(folded, "levels/b40/devices/b40_outerdoor/shaders/b40_doorlock") == 0)
			prof = XGPU_SCENERY_LM_B40_DOORLOCK;
		else if (strcmp(folded, "levels/b40/scenery/b40_metal_wide/shaders/b40_metaldamaged") == 0)
			prof = XGPU_SCENERY_LM_B40_DAMAGED;
		else if (strcmp(folded, "levels/a30/devices/torpedo_bridge/shaders/metal flat generic bridge") == 0)
			prof = XGPU_SCENERY_LM_A30_BRIDGE_FLAT;
		else if (strcmp(folded, "levels/a30/devices/torpedo_bridge/shaders/metal strips narrow bridge") == 0)
			prof = XGPU_SCENERY_LM_A30_BRIDGE_STRIP;
		else if (strcmp(folded, "levels/c20/devices/platform/shaders/c20 platform") == 0)
			prof = XGPU_SCENERY_LM_C20_PLATFORM;
		else if (strcmp(folded, "levels/c20/devices/door_mainshaft/shaders/door_mainshaft") == 0)
			prof = XGPU_SCENERY_LM_C20_MAINSHAFT;
		else if (strcmp(folded, "levels/c20/devices/door_large/shaders/metal flat gen-copper a door") == 0)
			prof = XGPU_SCENERY_LM_C20_COPPER_A;
		else if (strcmp(folded, "levels/c20/devices/door_large/shaders/metal flat generic-copper door") == 0)
			prof = XGPU_SCENERY_LM_C20_COPPER_GEN;
		else if (strcmp(folded, "levels/c20/devices/door_large/shaders/metal panels gen-copper door") == 0)
			prof = XGPU_SCENERY_LM_C20_PANELS_COP;
		else if (strcmp(folded, "levels/c20/devices/door_large/shaders/metal panels generic door") == 0)
			prof = XGPU_SCENERY_LM_C20_PANELS_GEN;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_LANDMARKS;
		}
	}
	if ((strncmp(folded, "levels/a50/devices/", 19) == 0 ||
		 strncmp(folded, "cinematics/scenery/pipe/", 24) == 0) &&
		scenery_env_enabled("HALO_SHIP_INTERIORS_R1"))
	{
		uint32_t prof = UINT32_MAX;

		if (strcmp(folded, "levels/a50/devices/small door/shaders/covenant small door") == 0)
			prof = XGPU_SCENERY_SH9_SMALL_DOOR;
		else if (strcmp(folded, "levels/a50/devices/mustering_door/shaders/mustering door") == 0)
			prof = XGPU_SCENERY_SH9_MUSTERING_DOOR;
		else if (strcmp(folded, "levels/a50/devices/light_ceiling/shaders/light fixture metal") == 0)
			prof = XGPU_SCENERY_SH9_LIGHT_CEILING;
		else if (strcmp(folded, "levels/a50/devices/light_ground/shaders/light fixture ground") == 0)
			prof = XGPU_SCENERY_SH9_LIGHT_GROUND;
		else if (strcmp(folded, "levels/a50/devices/small door/shaders/floor levels symbols") == 0)
			prof = XGPU_SCENERY_SH9_FLOOR_SYMBOLS;
		else if (strcmp(folded, "cinematics/scenery/pipe/shaders/pipe") == 0)
			prof = XGPU_SCENERY_SH9_PIPE;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_SHIP_INTERIORS;
		}
	}
	if ((strcmp(folded, "levels/test/wizard/devices/wiz_alert_light/wizard light siren") == 0 ||
		 strcmp(folded, "levels/a10/shaders/light siren") == 0) &&
		scenery_env_enabled("HALO_ARENA_PROPS_R1"))
	{
		if (out_profile)
			*out_profile = (folded[7] == 't') ? XGPU_SCENERY_AR9_WIZARD_SIREN : XGPU_SCENERY_AR9_A10_SIREN;
		return XGPU_SCENERY_FAMILY_ARENA_PROPS;
	}
	if ((strncmp(folded, "scenery/", 8) == 0 || strncmp(folded, "levels/", 7) == 0) &&
		scenery_env_enabled("HALO_FINALE_R1"))
	{
		uint32_t prof = UINT32_MAX;

		if (strcmp(folded, "scenery/halo_destroyed/shaders/halo guts destroyed") == 0)
			prof = XGPU_SCENERY_FN9_HALO_GUTS;
		else if (strcmp(folded, "scenery/halo_destroyed/shaders/halo outer ring destroyed") == 0)
			prof = XGPU_SCENERY_FN9_HALO_OUTER;
		else if (strcmp(folded, "levels/a10/shaders/bulletin board") == 0)
			prof = XGPU_SCENERY_FN9_BULLETIN_BOARD;
		else if (strcmp(folded, "scenery/halo_destroyed/shaders/halo inner ring destroyed") == 0)
			prof = XGPU_SCENERY_FN9_HALO_INNER;
		else if (strcmp(folded, "levels/a10/shaders/obj-chair") == 0)
			prof = XGPU_SCENERY_FN9_OBJ_CHAIR;
		else if (strcmp(folded, "levels/a10/shaders/light-eye test") == 0)
			prof = XGPU_SCENERY_FN9_EYE_TEST;
		else if (strcmp(folded, "levels/b40/scenery/b40_ctorch/shaders/ctorch") == 0)
			prof = XGPU_SCENERY_FN9_B40_CTORCH;
		else if (strcmp(folded, "scenery/index/shaders/index") == 0)
			prof = XGPU_SCENERY_FN9_INDEX;
		else if (strcmp(folded, "scenery/baton/shaders/baton_cutscene") == 0)
			prof = XGPU_SCENERY_FN9_BATON;
		else if (strcmp(folded, "scenery/tubewire/shaders/tubewire") == 0)
			prof = XGPU_SCENERY_FN9_TUBEWIRE;
		else if (strcmp(folded, "scenery/lockpick/shaders/lockpick") == 0)
			prof = XGPU_SCENERY_FN9_LOCKPICK;
		else if (strcmp(folded, "scenery/helmet_chip/shaders/helmet_chip") == 0)
			prof = XGPU_SCENERY_FN9_HELMET_CHIP;
		else if (strcmp(folded, "scenery/cutscene_small_rock/shaders/cutscene small rock") == 0)
			prof = XGPU_SCENERY_FN9_SMALL_ROCK;
		else if (strcmp(folded, "levels/c10/scenery/c10_lilypad/shaders/c10_lilypad") == 0)
			prof = XGPU_SCENERY_FN9_C10_LILYPAD;
		else if (strcmp(folded, "levels/a10/shaders/obj-light lock") == 0)
			prof = XGPU_SCENERY_FN9_LOCK_LIGHT;
		else if (strcmp(folded, "levels/a10/shaders/light signal") == 0)
			prof = XGPU_SCENERY_FN9_SIGNAL_LIGHT;
		if (prof != UINT32_MAX)
		{
			if (out_profile)
				*out_profile = prof;
			return XGPU_SCENERY_FAMILY_FINALE;
		}
	}
	if (strcmp(folded, "scenery/c_storage/shaders/c_storage") == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_COVENANT"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_COV_STORAGE;
		return XGPU_SCENERY_FAMILY_COV_SCENERY;
	}
	if (strcmp(folded, "scenery/c_uplink/shaders/c_uplink") == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_COVENANT"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_COV_UPLINK_MAST;
		return XGPU_SCENERY_FAMILY_COV_SCENERY;
	}
	if (strcmp(folded, "scenery/c_field_generator/shaders/generator engine") == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_COVENANT"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_COV_FIELD_ENGINE;
		return XGPU_SCENERY_FAMILY_COV_SCENERY;
	}
	if (strcmp(folded, "scenery/c_field_generator/shaders/generator shell") == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_COVENANT"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_COV_FIELD_SHELL;
		return XGPU_SCENERY_FAMILY_COV_SCENERY;
	}
	if (strcmp(folded, "scenery/c_field_generator/shaders/generator shield") == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_COVENANT"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_COV_FIELD_SHIELD;
		return XGPU_SCENERY_FAMILY_COV_SCENERY;
	}
	if (strcmp(folded, "scenery/c_metalwide/shaders/c_metal") == 0)
	{
		if (!scenery_env_enabled("HALO_SCENERY_COVENANT"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = XGPU_SCENERY_COV_METAL;
		return XGPU_SCENERY_FAMILY_COV_SCENERY;
	}
	if (scenery_classify_cliff_shader(folded, map_biome, &cliff_prof))
	{
		if (!scenery_env_enabled("HALO_SCENERY_CLIFFS"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = cliff_prof;
		return XGPU_SCENERY_FAMILY_CLIFF;
	}
	if (scenery_is_terrain_pbr_shader(folded))
	{
		if (!scenery_env_enabled("HALO_SCENERY_TERRAIN"))
			return XGPU_SCENERY_FAMILY_NONE;
		if (out_profile)
			*out_profile = scenery_resolve_terrain_archetype(folded, map_biome);
		return XGPU_SCENERY_FAMILY_TERRAIN;
	}
	return XGPU_SCENERY_FAMILY_NONE;
}

uint32_t xgpu_vulkan_scenery_classify_shader(const char *name, uint32_t map_biome, uint32_t *out_profile)
{
	return xgpu_vulkan_scenery_classify_shader_ex(name, map_biome, 0, out_profile);
}

void xgpu_vulkan_scenery_classify_shader_ex_u8(const char *name, uint32_t map_biome,
	int is_campaign, uint8_t *out_family, uint8_t *out_profile)
{
	uint32_t prof = 0u;
	uint32_t fam = xgpu_vulkan_scenery_classify_shader_ex(name, map_biome, is_campaign, &prof);

	if (out_family)
		*out_family = (uint8_t)(fam & XGPU_SCENERY_FAMILY_MASK);
	if (out_profile)
		*out_profile = (uint8_t)(prof & XGPU_SCENERY_PROFILE_MASK_8BIT);
}

void xgpu_vulkan_scenery_classify_shader_u8(const char *name, uint32_t map_biome,
	uint8_t *out_family, uint8_t *out_profile)
{
	xgpu_vulkan_scenery_classify_shader_ex_u8(name, map_biome, 0, out_family, out_profile);
}

/* ---------- Deterministic Halo CE Architecture Classifier (XGPU_SCENERY_FAMILY_ARCH = 26u) */

/* Return 1 if a devices/ or scenery/ path is an architectural structural surface (doors,
 * platforms, elevators, bridges, metallic light housings, MP flag/teleporter bases),
 * strictly excluding characters, weapons, vehicles, pickups, foliage, rocks, and non-arch props. */
static int scenery_is_arch_device_or_base(const char *folded, const char *leaf)
{
	if (strstr(folded, "scenery/flag_base/") != NULL ||
		strstr(folded, "scenery/teleporter_base/") != NULL)
		return 1;
	if (strstr(folded, "devices/") != NULL)
	{
		if (strstr(folded, "door") != NULL || strstr(folded, "gate") != NULL ||
			strstr(folded, "hatch") != NULL || strstr(folded, "lift") != NULL ||
			strstr(folded, "elevator") != NULL || strstr(folded, "platform") != NULL ||
			strstr(folded, "bridge") != NULL || strstr(folded, "ramp") != NULL ||
			strstr(folded, "piston") != NULL || strstr(folded, "louvre") != NULL ||
			strstr(folded, "light fixture") != NULL || strstr(folded, "light_ceiling") != NULL ||
			strstr(folded, "light_ground") != NULL ||
			strstr(leaf, "door") != NULL || strstr(leaf, "frame") != NULL ||
			strstr(leaf, "fixture") != NULL || strstr(leaf, "panel") != NULL ||
			strstr(leaf, "metal") != NULL || strstr(leaf, "strip") != NULL ||
			strstr(leaf, "platform") != NULL || strstr(leaf, "bridge") != NULL ||
			strstr(leaf, "bulkhead") != NULL)
			return 1;
	}
	return 0;
}

static int scenery_is_arch_excluded(const char *folded, const char *leaf)
{
	int is_light_housing;

	if (!folded || !folded[0] || !leaf || !leaf[0])
		return 1;
	/* Never classify actors, weapons, vehicles, pickups, VFX, decals, sky, UI, or cinematics. */
	if (strstr(folded, "weapons/") != NULL || strstr(folded, "vehicles/") != NULL ||
		strstr(folded, "characters/") != NULL || strstr(folded, "effects/") != NULL ||
		strstr(folded, "decals/") != NULL || strstr(folded, "sky/") != NULL ||
		strstr(folded, "ui/") != NULL || strstr(folded, "powerups/") != NULL ||
		strstr(folded, "items/") != NULL || strstr(folded, "cinematics/") != NULL ||
		strncmp(folded, "levels/ui/", 10) == 0)
		return 1;
	/* For devices/ and scenery/, admit ONLY explicit structural architectural doors/platforms/
	 * bridges/housings/bases; reject all flora, rocks, Covenant R3 props, and decorative clutter. */
	if (strstr(folded, "devices/") != NULL || strstr(folded, "scenery/") != NULL)
	{
		if (!scenery_is_arch_device_or_base(folded, leaf))
			return 1;
	}
	/* Reject non-architectural object/prop shader leaves (e.g. a10 props under levels/a10/shaders/). */
	if (scenery_has_token(leaf, "chair") || strstr(leaf, "oxy tank") != NULL ||
		strstr(leaf, "bulletin") != NULL || strstr(leaf, "eye test") != NULL ||
		strstr(leaf, "symbols") != NULL || strstr(leaf, "blinker") != NULL ||
		strstr(leaf, "screen") != NULL || strstr(leaf, "display") != NULL ||
		strstr(leaf, "monitor") != NULL || scenery_has_token(leaf, "crate") ||
		scenery_has_token(leaf, "barrel") || strstr(leaf, "debris") != NULL ||
		scenery_has_token(leaf, "pod") || strstr(leaf, "casket") != NULL ||
		strstr(leaf, "baton") != NULL || strstr(leaf, "implant") != NULL ||
		scenery_has_token(leaf, "chip") || strstr(leaf, "lockpick") != NULL ||
		strstr(leaf, "tubewire") != NULL || strstr(leaf, "invisible") != NULL ||
		strstr(leaf, "snowbush") != NULL || strstr(leaf, "lilypad") != NULL ||
		strstr(leaf, "plantclump") != NULL || strstr(leaf, "ctorch") != NULL ||
		strstr(leaf, "metaldamaged") != NULL)
		return 1;
	/* Never override sky, backdrop, water, glass, mirrors, energy fields, or lamp fixtures. */
	if (strstr(leaf, "domesky") != NULL || strstr(leaf, "skybox") != NULL ||
		strstr(leaf, "backdrop") != NULL || scenery_has_token(leaf, "sky"))
		return 1;
	if (strstr(leaf, "water") != NULL || strstr(leaf, "icefall") != NULL ||
		strstr(leaf, "coolant") != NULL)
		return 1;
	if (strstr(leaf, "glass") != NULL || strstr(leaf, "window") != NULL ||
		strstr(leaf, "mirror") != NULL)
		return 1;
	if (strstr(leaf, "shaftenergy") != NULL || strstr(leaf, "tubeenergy") != NULL ||
		strstr(leaf, "forcefield") != NULL || strstr(leaf, "holo") != NULL ||
		strstr(leaf, "volumetric") != NULL ||
		scenery_has_token(leaf, "energy") || scenery_has_token(leaf, "shield"))
		return 1;
	/* Metallic light-fixture housings (light frame, light fixture metal/ground) and
	 * light-colored steel ("steel light") get Arch metal; glowing bulbs, lock lights,
	 * sirens, and area lights stay strictly excluded. */
	is_light_housing = (strstr(leaf, "light frame") != NULL ||
		strstr(leaf, "light fixture") != NULL ||
		strcmp(leaf, "steel light") == 0);
	if (!is_light_housing &&
		(scenery_has_token(leaf, "light") || scenery_has_token(leaf, "lights") ||
		 strstr(leaf, "light_") != NULL || strstr(leaf, "_light") != NULL ||
		 strstr(leaf, "c10light") != NULL || strstr(leaf, "c20light") != NULL ||
		 strstr(leaf, "a30light") != NULL || strstr(leaf, "greenlight") != NULL ||
		 strstr(leaf, "circlelight") != NULL || strstr(leaf, "spacelight") != NULL ||
		 strstr(leaf, "pitlights") != NULL || strstr(leaf, "crevlight") != NULL ||
		 strstr(leaf, "flashlight") != NULL || strstr(leaf, "foglamp") != NULL ||
		 strstr(leaf, "flourescent") != NULL || strstr(leaf, "fluorescent") != NULL ||
		 strstr(leaf, "halogen") != NULL || strstr(leaf, "siren") != NULL ||
		 scenery_has_token(leaf, "signal") || strstr(leaf, "flare") != NULL))
		return 1;
	/* Never hijack outdoor terrain or cliff shaders even if HALO_SCENERY_TERRAIN/CLIFFS=0. */
	if (scenery_is_terrain_pbr_shader(folded) || scenery_classify_cliff_shader(folded, UINT32_MAX, NULL))
		return 1;
	return 0;
}

static uint32_t scenery_resolve_arch_faction(const char *folded, const char *leaf)
{
	static const char *const cov_prefixes[] = {
		"levels/a50/",
		"levels/d20/",
		"levels/test/chillout/",
		"levels/test/boardingaction/",
	};
	static const char *const unsc_prefixes[] = {
		"levels/a10/",
		"levels/d40/",
		"levels/test/longest/",
		"levels/test/ratrace/",
		"levels/test/prisoner/",
		"levels/test/hangemhigh/",
	};
	static const char *const forerunner_prefixes[] = {
		"levels/a30/",
		"levels/b30/",
		"levels/b40/",
		"levels/c10/",
		"levels/c20/",
		"levels/c40/",
		"levels/test/bloodgulch/",
		"levels/test/sidewinder/",
		"levels/test/beavercreek/",
		"levels/test/battlecreek/",
		"levels/test/wizard/",
		"levels/test/carousel/",
		"levels/test/derelict/",
		"levels/test/damnation/",
		"levels/test/icefields/",
		"levels/test/timberland/",
		"levels/test/infinity/",
		"levels/test/deathisland/",
		"levels/test/gephyrophobia/",
		"levels/test/dangercanyon/",
		"levels/test/danger_canyon/",
	};
	size_t i;

	/* 1. Flood biomass (highest priority; overrides c10/c20/d20 host prefixes, never bloodgulch/). */
	if (strstr(leaf, "flood") != NULL || strstr(folded, "/flood") != NULL ||
		strstr(leaf, "flesh") != NULL || strstr(leaf, "biomass") != NULL ||
		strstr(leaf, "tendril") != NULL || strstr(leaf, "pustule") != NULL ||
		strstr(leaf, "slime") != NULL || strstr(leaf, "organic") != NULL ||
		strstr(leaf, "spore") != NULL || strstr(leaf, "infection") != NULL ||
		strstr(leaf, "infest") != NULL || scenery_has_token(leaf, "guts") ||
		scenery_has_token(leaf, "meat"))
		return XGPU_ARCH_FACTION_FLOOD;

	/* 2. Explicit unambiguous faction shader tokens override level prefix. */
	if (strstr(leaf, "covenant") != NULL || strstr(leaf, "cov_") != NULL ||
		strstr(leaf, "cov ") != NULL || strstr(leaf, "c_metal") != NULL ||
		strstr(leaf, "c_floor") != NULL || strstr(leaf, "c_wall") != NULL ||
		strstr(leaf, "c_trim") != NULL || strstr(leaf, "purple") != NULL ||
		strstr(leaf, "plasma") != NULL || strstr(leaf, "chillout") != NULL ||
		strstr(leaf, "boardingaction") != NULL || strstr(leaf, "boarding ") != NULL)
		return XGPU_ARCH_FACTION_COVENANT;

	if (scenery_has_token(leaf, "human") || scenery_has_token(leaf, "unsc") ||
		scenery_has_token(leaf, "poa") || strstr(leaf, "autumn") != NULL ||
		strstr(leaf, "bulkhead") != NULL || strstr(leaf, "cargo") != NULL ||
		strstr(leaf, "hangar") != NULL || strstr(leaf, "cryo") != NULL ||
		strstr(leaf, "cafeteria") != NULL || strstr(leaf, "armory") != NULL ||
		scenery_has_token(leaf, "steel") || strstr(leaf, "diamond") != NULL ||
		strstr(leaf, "tread") != NULL || scenery_has_token(leaf, "duct") ||
		scenery_has_token(leaf, "vent") || strstr(leaf, "hazard") != NULL ||
		strstr(leaf, "stripe") != NULL || strstr(leaf, "caution") != NULL ||
		strstr(leaf, "longest") != NULL || strstr(leaf, "ratrace") != NULL ||
		strstr(leaf, "prisoner") != NULL)
		return XGPU_ARCH_FACTION_UNSC;

	if (strstr(leaf, "forerunner") != NULL || strstr(leaf, "basalt") != NULL ||
		strstr(leaf, "obelisk") != NULL || strstr(leaf, "teleporter") != NULL ||
		strstr(leaf, "library") != NULL || strstr(leaf, "copper") != NULL)
		return XGPU_ARCH_FACTION_FORERUNNER;

	/* 3. Level-prefix architectural faction prior. */
	for (i = 0; i < sizeof(cov_prefixes) / sizeof(cov_prefixes[0]); i++)
	{
		if (strstr(folded, cov_prefixes[i]) != NULL)
			return XGPU_ARCH_FACTION_COVENANT;
	}
	for (i = 0; i < sizeof(unsc_prefixes) / sizeof(unsc_prefixes[0]); i++)
	{
		if (strstr(folded, unsc_prefixes[i]) != NULL)
			return XGPU_ARCH_FACTION_UNSC;
	}
	for (i = 0; i < sizeof(forerunner_prefixes) / sizeof(forerunner_prefixes[0]); i++)
	{
		if (strstr(folded, forerunner_prefixes[i]) != NULL)
			return XGPU_ARCH_FACTION_FORERUNNER;
	}

	/* 4. Secondary architectural tokens (Custom Edition maps without retail level prefixes). */
	if (scenery_has_token(leaf, "pillar") || scenery_has_token(leaf, "deck") ||
		scenery_has_token(leaf, "bridge") || strstr(leaf, "corridor") != NULL ||
		scenery_has_token(leaf, "pipe") || scenery_has_token(leaf, "pipes"))
		return XGPU_ARCH_FACTION_UNSC;

	if (strstr(leaf, "metal plate") != NULL || strstr(leaf, "metal flat") != NULL ||
		strstr(leaf, "metal panels") != NULL || strstr(leaf, "metal strips") != NULL ||
		strstr(leaf, "metal_") != NULL || scenery_has_token(leaf, "ramp") ||
		scenery_has_token(leaf, "base") || scenery_has_token(leaf, "pad") ||
		strstr(leaf, "control") != NULL || strstr(leaf, "shaft") != NULL ||
		scenery_has_token(leaf, "gold") || scenery_has_token(leaf, "trim") ||
		strstr(leaf, "bevel") != NULL || scenery_has_token(leaf, "beam") ||
		strstr(leaf, "concrete") != NULL)
		return XGPU_ARCH_FACTION_FORERUNNER;

	return XGPU_ARCH_FACTION_FORERUNNER;
}

static uint32_t scenery_resolve_arch_archetype(const char *leaf, uint32_t faction,
	uint32_t eval_bits, float spec_bright, int has_normal)
{
	int is_alpha_tested = (eval_bits & XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED) != 0u;
	int is_reflective = (eval_bits & (XGPU_WORLD_RT_EVAL_BIT_REFLECTION |
		XGPU_WORLD_RT_EVAL_BIT_SPECULAR_EXTRA_SHINY)) != 0u || spec_bright > 0.02f;
	int has_masonry_word = strstr(leaf, "concrete") != NULL || strstr(leaf, "stone") != NULL ||
		strstr(leaf, "brick") != NULL || strstr(leaf, "cement") != NULL ||
		strstr(leaf, "plaster") != NULL || strstr(leaf, "stucco") != NULL ||
		scenery_has_token(leaf, "tile") || strstr(leaf, "masonry") != NULL;

	/* 1. Flood organic biomass */
	if (faction == XGPU_ARCH_FACTION_FLOOD)
		return XGPU_ARCH_TYPE_BIOMASS_FLESH;

	/* 2. Alpha-tested grates, catwalks, grills, railings, fences */
	if (is_alpha_tested || strstr(leaf, "grate") != NULL || strstr(leaf, "grill") != NULL ||
		scenery_has_token(leaf, "mesh") || strstr(leaf, "catwalk") != NULL ||
		strstr(leaf, "fence") != NULL || strstr(leaf, "railing") != NULL ||
		strstr(leaf, "alpha test") != NULL || strstr(leaf, "alpha_test") != NULL)
		return XGPU_ARCH_TYPE_GRATE_CUTOUT;

	/* 3. Forerunner copper/bronze/gold alloy panels (e.g. c20) */
	if (strstr(leaf, "copper") != NULL || strstr(leaf, "bronze") != NULL ||
		scenery_has_token(leaf, "gold"))
		return XGPU_ARCH_TYPE_COPPER_ALLOY;

	/* 4. Reflective/metallic floors, decks, pads, landings — honor Bungie's reflection flag so
	 * non-reflective stone/concrete roofs/floors (e.g. Blood Gulch base roof) stay matte stone! */
	if (!has_masonry_word && is_reflective &&
		(strstr(leaf, "floor") != NULL || scenery_has_token(leaf, "deck") ||
		 scenery_has_token(leaf, "pad") || strstr(leaf, "landing") != NULL))
		return XGPU_ARCH_TYPE_POLISHED_FLOOR;

	/* 5. Structural trim strips, beams, girders, columns, conduits, pipes, fixture frames */
	if (strstr(leaf, "light frame") != NULL || strstr(leaf, "rack") != NULL ||
		((is_reflective || strstr(leaf, "metal") != NULL || strstr(leaf, "steel") != NULL ||
		  strstr(leaf, "pipe") != NULL || strstr(leaf, "conduit") != NULL ||
		  strstr(leaf, "girder") != NULL || strstr(leaf, "beam") != NULL) &&
		 (strstr(leaf, "strip") != NULL || scenery_has_token(leaf, "trim") ||
		  strstr(leaf, "border") != NULL || strstr(leaf, "frame") != NULL ||
		  strstr(leaf, "bezel") != NULL || scenery_has_token(leaf, "beam") ||
		  strstr(leaf, "girder") != NULL || strstr(leaf, "strut") != NULL ||
		  strstr(leaf, "column") != NULL || scenery_has_token(leaf, "pillar") ||
		  strstr(leaf, "conduit") != NULL || scenery_has_token(leaf, "pipe") ||
		  scenery_has_token(leaf, "pipes") || scenery_has_token(leaf, "duct") ||
		  scenery_has_token(leaf, "vent"))))
		return XGPU_ARCH_TYPE_TRIM_STRIP;

	/* 6. Concrete, stone, masonry, Blood Gulch bases/roofs/teleporters */
	if (has_masonry_word || strstr(leaf, "foundation") != NULL ||
		strstr(leaf, "base_wall") != NULL || strstr(leaf, "base wall") != NULL ||
		scenery_has_token(leaf, "roof") || strstr(leaf, "teleporter") != NULL ||
		(scenery_has_token(leaf, "base") && !is_reflective) ||
		(scenery_has_token(leaf, "ramp") && !is_reflective))
		return XGPU_ARCH_TYPE_CONCRETE_STONE;

	/* 7. Architectural metal panels, walls, bulkheads, doors, platforms, bridges, ceilings, hull plates.
	 * Require Bungie's retail reflection/specular flag (or explicit metal/steel/hull/bulkhead/door/
	 * platform/fixture/bridge) so non-reflective weathered stone/concrete walls stay matte stone while
	 * SOSO doors & platforms (which carry no bump_map) always receive crisp metallic panel PBR. */
	if (is_reflective ||
		strstr(leaf, "metal") != NULL || scenery_has_token(leaf, "steel") ||
		strstr(leaf, "bulkhead") != NULL || strstr(leaf, "hull") != NULL ||
		strstr(leaf, "generator") != NULL || strstr(leaf, "door") != NULL ||
		strstr(leaf, "platform") != NULL || strstr(leaf, "fixture") != NULL ||
		scenery_has_token(leaf, "bridge") ||
		(has_normal && strstr(leaf, "panel") != NULL))
		return XGPU_ARCH_TYPE_METAL_PANEL;

	/* 8. Matte structural / weathered stone fallback (preserves Bungie Sobel seams + micro-grain) */
	if (faction == XGPU_ARCH_FACTION_FORERUNNER)
		return XGPU_ARCH_TYPE_CONCRETE_STONE;
	return XGPU_ARCH_TYPE_MATTE_STRUCT;
}

int xgpu_vulkan_scenery_classify_arch_shader(const char *name, uint32_t eval_bits,
	float spec_bright, int has_normal, uint32_t *out_profile)
{
	char folded[256];
	const char *slash, *leaf;
	uint32_t faction, archetype;

	if (out_profile)
		*out_profile = 0u;
	if (!scenery_env_enabled("HALO_SCENERY_ARCH"))
		return 0;
	if (!name || !name[0])
		return 0;
	if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR) != 0u)
		return 0;

	scenery_fold_copy(name, folded, sizeof(folded));
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	if (scenery_is_arch_excluded(folded, leaf))
		return 0;

	faction = scenery_resolve_arch_faction(folded, leaf);
	archetype = scenery_resolve_arch_archetype(leaf, faction, eval_bits, spec_bright, has_normal);
	if (out_profile)
		*out_profile = XGPU_ARCH_PACK_PROFILE(faction, archetype);
	return 1;
}

uint32_t xgpu_vulkan_scenery_hero_bsp_unsc_profile(const char *name, int *out_is_burn)
{
	char folded[256];
	int is_burn = 0;
	uint32_t prof = XGPU_HERO_BSP_UNSC_NONE;

	if (out_is_burn)
		*out_is_burn = 0;
	if (!name || !name[0])
		return XGPU_HERO_BSP_UNSC_NONE;

	scenery_fold_copy(name, folded, sizeof(folded));
	if (strncmp(folded, "levels/a10/shaders/", 19) == 0)
	{
		const char *leaf = folded + 19;

		if (strcmp(leaf, "steel light") == 0)
			prof = 0u;
		else if (strcmp(leaf, "steel") == 0)
			prof = 1u;
		else if (strcmp(leaf, "burn steel") == 0)
			{ prof = 1u; is_burn = 1; }
		else if (strcmp(leaf, "panel scuff") == 0)
			prof = 2u;
		else if (strcmp(leaf, "burn panel scuff") == 0)
			{ prof = 2u; is_burn = 1; }
		else if (strcmp(leaf, "panel strip") == 0 || strcmp(leaf, "pipes") == 0)
			prof = 3u;
		else if (strcmp(leaf, "burn panels") == 0 || strcmp(leaf, "burn pipes") == 0)
			{ prof = 3u; is_burn = 1; }
		else if (strcmp(leaf, "tech rack plate") == 0)
			prof = 4u;
		else if (strcmp(leaf, "burn tech plate") == 0)
			{ prof = 4u; is_burn = 1; }
		else if (strcmp(leaf, "panel generic") == 0)
			prof = 5u;
		else if (strcmp(leaf, "burn panel generic") == 0)
			{ prof = 5u; is_burn = 1; }
		else if (strcmp(leaf, "alpha test") == 0)
			prof = 6u;
		else if (strcmp(leaf, "burn alpha test") == 0)
			{ prof = 6u; is_burn = 1; }
		else if (strcmp(leaf, "panels airlock") == 0)
			prof = 7u;
		else if (strcmp(leaf, "burn panels airlock") == 0)
			{ prof = 7u; is_burn = 1; }
		else if (strcmp(leaf, "detail strips") == 0)
			prof = 8u;
		else if (strcmp(leaf, "burn detail strips") == 0)
			{ prof = 8u; is_burn = 1; }
	}
	else if (strncmp(folded, "levels/d40/shaders/", 19) == 0)
	{
		const char *leaf = folded + 19;

		if (strcmp(leaf, "d40_metal_grate") == 0)
			prof = 6u;
		else if (strcmp(leaf, "large lt steel") == 0)
			prof = 9u;
	}
	if (out_is_burn)
		*out_is_burn = is_burn;
	return prof;
}

/* Unified all-faction Hero BSP 2K CAD-tile profile classifier:
 *   0..9   : UNSC Pillar of Autumn / Maw (a10, d40 — 10/10 complete via Wave 12A)
 *   10..19 : Forerunner structures (b30, b40, c10, c20, c40 — 10/10 exact routing via Wave 12B)
 *   20..27 : Covenant ship interiors (a50, c20 — reserved for Wave 12C) */
uint32_t xgpu_vulkan_scenery_hero_bsp_profile(const char *name, int *out_is_burn)
{
	char folded[256];
	uint32_t prof;

	if (out_is_burn)
		*out_is_burn = 0;
	if (!name || !name[0])
		return XGPU_HERO_BSP_NONE;

	prof = xgpu_vulkan_scenery_hero_bsp_unsc_profile(name, out_is_burn);
	if (prof != XGPU_HERO_BSP_UNSC_NONE)
		return prof;

	/* Opt-in only (OFF by default): ornate Forerunner & Covenant shaders carry hand-authored
	 * Bungie bump_map carvings & bump_map.a specular masks that vector CAD replacement erases
	 * and degrades reflective floors; keep them on calibrated arch_pbr_eval() + Wave 11A until
	 * a non-destructive generic load-time reconstructor replaces per-tile CAD overrides. */
	{
		const char *alien_env = getenv("HALO_HERO_BSP_ALIEN");
		if (!alien_env || alien_env[0] == '\0' || strcmp(alien_env, "0") == 0)
			return XGPU_HERO_BSP_NONE;
	}

	scenery_fold_copy(name, folded, sizeof(folded));
	if (strncmp(folded, "levels/", 7) != 0)
		return XGPU_HERO_BSP_NONE;

	/* Wave 12B exact Forerunner shader path routing (profiles 10..19):
	 * ALWAYS preserve Bungie's authentic weathered retail albedo + Halo detail_map (*out_is_burn = 1)
	 * so ancient rain streaks, mineral staining, bronze seams, and moss stay 100% intact while
	 * arch_pbr_eval() upgrades geometric relief, cavity AO, and bevel highlights to 2K CAD precision! */
	if (out_is_burn)
		*out_is_burn = 1;
	if (strcmp(folded, "levels/b30/shaders/metal flat generic") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 0u;
	if (strcmp(folded, "levels/b30/shaders/metal plate floor") == 0 ||
		strcmp(folded, "levels/b30/shaders/metal plate floor ext") == 0 ||
		strcmp(folded, "levels/b40/shaders/b40_metal plate floor ext") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 1u;
	if (strcmp(folded, "levels/b30/shaders/metal strips wide") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 2u;
	if (strcmp(folded, "levels/b30/shaders/metal strips narrow") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 3u;
	if (strcmp(folded, "levels/b30/shaders/metal strips narrow ext") == 0 ||
		strcmp(folded, "levels/b40/shaders/b40_metal strips narrow ext") == 0)
		return XGPU_HERO_BSP_FORERUNNER_NARROW_EXT;
	if (strcmp(folded, "levels/b30/shaders/metal panels generic ext") == 0 ||
		strcmp(folded, "levels/b40/shaders/b40_panels generic ext") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 4u;
	if (strcmp(folded, "levels/c20/shaders/metal flat generic-copper") == 0 ||
		strcmp(folded, "levels/c20/shaders/metal flat generic-copper a") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 5u;
	if (strcmp(folded, "levels/b40/shaders/b40_cliffmetal") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 6u;
	if (strcmp(folded, "levels/b30/shaders/metal strips wide a") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 7u;
	if (strcmp(folded, "levels/b30/shaders/metal panels generator") == 0 ||
		strcmp(folded, "levels/b40/shaders/b40_metal panels generator") == 0 ||
		strcmp(folded, "levels/b40/shaders/b40_generator broken") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 8u;
	if (strcmp(folded, "levels/c20/shaders/metal panels generator-copper") == 0)
		return XGPU_HERO_BSP_FORERUNNER_BASE + 9u;

	/* Wave 12C exact Covenant ship interior shader path routing (profiles 20..27, a50 & d20):
	 * Preserve Bungie's retail burgundy/purple micro-circuitry, glowing border lights, alpha grates
	 * (23), and active circuit emission/percentage variants (25) via *out_is_burn = 1, layering
	 * 2K CAD relief + POM + Wave 11A Covenant thin-film iridescence on top! */
	if (strcmp(folded, "levels/a50/shaders/covenant metal generic") == 0 ||
		strcmp(folded, "levels/a50/shaders/covenant plate floor") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 0u;
	if (strcmp(folded, "levels/a50/shaders/covenant metal strips wide") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 1u;
	if (strcmp(folded, "levels/a50/shaders/covenant metal panel") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 2u;
	if (strcmp(folded, "levels/a50/shaders/covenant alpha grate") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 3u;
	if (strcmp(folded, "levels/a50/shaders/covenant metal strips narrow") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 4u;
	if (strcmp(folded, "levels/a50/shaders/covenant circuits") == 0 ||
		strcmp(folded, "levels/a50/shaders/covenant circuits 0percent") == 0 ||
		strcmp(folded, "levels/a50/shaders/covenant circuits 25percent") == 0 ||
		strcmp(folded, "levels/a50/shaders/covenant circuits 50percent") == 0 ||
		strcmp(folded, "levels/a50/shaders/cov circuits orng 25per") == 0 ||
		strcmp(folded, "levels/a50/shaders/cov circuits purp 25per") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 5u;
	if (strcmp(folded, "levels/a50/shaders/covenant cor floor") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 6u;
	if (strcmp(folded, "levels/a50/shaders/covenant rounded caripace") == 0)
		return XGPU_HERO_BSP_COVENANT_BASE + 7u;

	if (out_is_burn)
		*out_is_burn = 0;
	return XGPU_HERO_BSP_NONE;
}

int xgpu_vulkan_scenery_is_ground_shader(const char *name)
{
	static const char *const words[] = {
		/* tools/pt_rocks.py::ground_material() */
		"ground", "riverbed", "beach", "swamp_", "cliff_snow",
		"cliff_ice", "b40_cliff_cmap", "b40_cliff_wall",
		"sidewinder ice", "c10 moss", "a50 cell01_top",
		/* generic Custom Edition terrain words */
		"sand", "dirt", "grass", "mud", "soil", "snow",
	};
	char folded[256];
	const char *leaf, *slash;
	size_t i;

	if (!name || !name[0])
		return 0;
	scenery_fold_copy(name, folded, sizeof(folded));
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	for (i = 0; i < sizeof(words) / sizeof(words[0]); i++)
	{
		if (strstr(leaf, words[i]) != NULL)
			return 1;
	}
	return 0;
}

/* ---------- Double-precision rock ground-contact solver (contact.py port) */

struct scenery_seg
{
	double p0[3];
	double p1[3];
};

struct scenery_ground_tri
{
	double v[3][3];
	double lo[3];
	double hi[3];
	double n[3];      /* normalized by nz: (nx/nz, ny/nz, 1.0) */
	double edge[3][2];
	double scale[3];
};

struct scenery_rock_tri
{
	double v[3][3];
	double lo[3];
	double hi[3];
};

static double scenery_cross2(double ax, double ay, double bx, double by)
{
	return ax * by - ay * bx;
}

static int scenery_cmp_double(const void *a, const void *b)
{
	double da = *(const double *)a;
	double db = *(const double *)b;

	return (da > db) - (da < db);
}

/* Symmetric 3x3 Jacobi eigendecomposition: A = V * diag(evals) * V^T.
 * Returns 1 if rank == 3 under numpy lstsq rcond tolerance, solving A * x = rhs. */
static int scenery_solve_plane_3x3(double A[3][3], const double rhs[3], size_t row_count, double out_x[3])
{
	double M[3][3];
	double V[3][3] = {
		{ 1.0, 0.0, 0.0 },
		{ 0.0, 1.0, 0.0 },
		{ 0.0, 0.0, 1.0 },
	};
	double evals[3];
	double s_max, s_min, rcond;
	int iter, i, j, k;

	memcpy(M, A, sizeof(M));
	for (iter = 0; iter < 50; iter++)
	{
		int p = 0, q = 1;
		double max_off = fabs(M[0][1]);
		double app, aqq, apq, tau, t, c, s;

		if (fabs(M[0][2]) > max_off)
		{
			max_off = fabs(M[0][2]);
			p = 0;
			q = 2;
		}
		if (fabs(M[1][2]) > max_off)
		{
			max_off = fabs(M[1][2]);
			p = 1;
			q = 2;
		}
		if (max_off <= 1.0e-15 * (fabs(M[0][0]) + fabs(M[1][1]) + fabs(M[2][2]) + 1.0e-30))
			break;
		app = M[p][p];
		aqq = M[q][q];
		apq = M[p][q];
		tau = (aqq - app) / (2.0 * apq);
		t = (tau >= 0.0) ? (1.0 / (tau + sqrt(1.0 + tau * tau)))
		                 : (-1.0 / (-tau + sqrt(1.0 + tau * tau)));
		c = 1.0 / sqrt(1.0 + t * t);
		s = t * c;

		M[p][p] = app - t * apq;
		M[q][q] = aqq + t * apq;
		M[p][q] = M[q][p] = 0.0;
		for (k = 0; k < 3; k++)
		{
			if (k != p && k != q)
			{
				double mkp = M[k][p], mkq = M[k][q];

				M[k][p] = M[p][k] = c * mkp - s * mkq;
				M[k][q] = M[q][k] = s * mkp + c * mkq;
			}
		}
		for (k = 0; k < 3; k++)
		{
			double vkp = V[k][p], vkq = V[k][q];

			V[k][p] = c * vkp - s * vkq;
			V[k][q] = s * vkp + c * vkq;
		}
	}

	s_max = 0.0;
	s_min = DBL_MAX;
	for (i = 0; i < 3; i++)
	{
		double lam = M[i][i] > 0.0 ? M[i][i] : 0.0;
		double sig = sqrt(lam);

		evals[i] = lam;
		if (sig > s_max)
			s_max = sig;
		if (sig < s_min)
			s_min = sig;
	}
	rcond = (double)(row_count > 3u ? row_count : 3u) * DBL_EPSILON;
	if (s_max <= 0.0 || s_min <= rcond * s_max)
		return 0;

	out_x[0] = out_x[1] = out_x[2] = 0.0;
	for (i = 0; i < 3; i++)
	{
		double dot_vr = V[0][i] * rhs[0] + V[1][i] * rhs[1] + V[2][i] * rhs[2];
		double coeff = dot_vr / evals[i];

		for (j = 0; j < 3; j++)
			out_x[j] += coeff * V[j][i];
	}
	return isfinite(out_x[0]) && isfinite(out_x[1]) && isfinite(out_x[2]);
}

static int scenery_fit_contour(const struct scenery_seg *segs, size_t seg_count, double eps,
	float out_plane[4], float out_footprint[4])
{
	static int dirs_init = 0;
	static double dirs[SCENERY_SLICES][2];
	double *lengths = NULL;
	double len_sum = 0.0;
	double cx = 0.0, cy = 0.0;
	double far_r[SCENERY_SLICES], far_sorted[SCENERY_SLICES];
	double max_spread = 0.0, width;
	double A[3][3] = { { 0 } };
	double rhs[3] = { 0.0, 0.0, 0.0 };
	double plane[3];
	size_t i;
	int s;

	if (!seg_count)
		return 0;
	if (!dirs_init)
	{
		for (s = 0; s < SCENERY_SLICES; s++)
		{
			double ang = (double)s * (2.0 * M_PI / (double)SCENERY_SLICES);

			dirs[s][0] = cos(ang);
			dirs[s][1] = sin(ang);
		}
		dirs_init = 1;
	}

	lengths = (double *)malloc(seg_count * sizeof(*lengths));
	if (!lengths)
		return 0;
	for (i = 0; i < seg_count; i++)
	{
		double dx = segs[i].p1[0] - segs[i].p0[0];
		double dy = segs[i].p1[1] - segs[i].p0[1];
		double l = hypot(dx, dy);

		lengths[i] = l;
		len_sum += l;
		cx += 0.5 * (segs[i].p0[0] + segs[i].p1[0]) * l;
		cy += 0.5 * (segs[i].p0[1] + segs[i].p1[1]) * l;
	}
	if (len_sum <= eps)
	{
		free(lengths);
		return 0;
	}
	cx /= len_sum;
	cy /= len_sum;

	for (s = 0; s < SCENERY_SLICES; s++)
	{
		double dx_dir = dirs[s][0], dy_dir = dirs[s][1];
		double best_far = -DBL_MAX, best_near = DBL_MAX;
		int any_hit = 0;

		for (i = 0; i < seg_count; i++)
		{
			double ax = segs[i].p0[0] - cx;
			double ay = segs[i].p0[1] - cy;
			double delx = segs[i].p1[0] - segs[i].p0[0];
			double dely = segs[i].p1[1] - segs[i].p0[1];
			double det = scenery_cross2(dx_dir, dy_dir, delx, dely);

			if (fabs(det) > eps)
			{
				double r = scenery_cross2(ax, ay, delx, dely) / det;
				double t = scenery_cross2(ax, ay, dx_dir, dy_dir) / det;

				if (r > eps && t >= -1.0e-6 && t <= 1.0 + 1.0e-6)
				{
					any_hit = 1;
					if (r > best_far)
						best_far = r;
					if (r < best_near)
						best_near = r;
				}
			}
		}
		if (!any_hit)
		{
			free(lengths);
			return 0;
		}
		far_r[s] = best_far;
		if (best_far - best_near > max_spread)
			max_spread = best_far - best_near;
	}

	memcpy(far_sorted, far_r, sizeof(far_sorted));
	qsort(far_sorted, SCENERY_SLICES, sizeof(double), scenery_cmp_double);
	width = 0.5 * (far_sorted[SCENERY_SLICES / 2 - 1] + far_sorted[SCENERY_SLICES / 2]);
	if (max_spread > 0.25 * width)
	{
		free(lengths);
		return 0;
	}

	for (i = 0; i < seg_count; i++)
	{
		double w2 = lengths[i];
		int end;

		for (end = 0; end < 2; end++)
		{
			const double *pt = end == 0 ? segs[i].p0 : segs[i].p1;
			double d0 = pt[0] - cx;
			double d1 = pt[1] - cy;
			double z = pt[2];

			A[0][0] += w2 * d0 * d0;
			A[0][1] += w2 * d0 * d1;
			A[0][2] += w2 * d0;
			A[1][1] += w2 * d1 * d1;
			A[1][2] += w2 * d1;
			A[2][2] += w2;

			rhs[0] += w2 * d0 * z;
			rhs[1] += w2 * d1 * z;
			rhs[2] += w2 * z;
		}
	}
	A[1][0] = A[0][1];
	A[2][0] = A[0][2];
	A[2][1] = A[1][2];

	if (!scenery_solve_plane_3x3(A, rhs, seg_count * 2u, plane))
	{
		free(lengths);
		return 0;
	}

	for (i = 0; i < seg_count; i++)
	{
		int end;

		for (end = 0; end < 2; end++)
		{
			const double *pt = end == 0 ? segs[i].p0 : segs[i].p1;
			double pred = plane[0] * (pt[0] - cx) + plane[1] * (pt[1] - cy) + plane[2];

			if (fabs(pred - pt[2]) > 0.15 * width)
			{
				free(lengths);
				return 0;
			}
		}
	}

	free(lengths);
	out_plane[0] = (float)plane[0];
	out_plane[1] = (float)plane[1];
	out_plane[2] = (float)(plane[2] - plane[0] * cx - plane[1] * cy);
	out_plane[3] = 1.0f;
	if (out_footprint)
	{
		/* 75th-percentile contour radius matches exact radius on circular rocks and sits cleanly
		 * on the outer shoulder of oblong boulders for sand-collar & clutter clearance. */
		double r_foot = far_sorted[(SCENERY_SLICES * 3) / 4];

		out_footprint[0] = (float)cx;
		out_footprint[1] = (float)cy;
		out_footprint[2] = (float)plane[2];
		out_footprint[3] = (float)(r_foot > 0.01 ? r_foot : width);
	}
	return 1;
}

static int scenery_fit_rock_contact_ex(
	const float *rock_tris_xyz, uint32_t rock_tri_count,
	const float *ground_tris_xyz, uint32_t ground_tri_count,
	float out_plane[4], float out_footprint[4])
{
	struct scenery_rock_tri *rocks = NULL;
	struct scenery_ground_tri *grounds = NULL;
	struct scenery_seg *cuts = NULL;
	size_t ground_kept = 0, cut_count = 0, cut_cap = 0;
	double bounds_lo[3] = { DBL_MAX, DBL_MAX, DBL_MAX };
	double bounds_hi[3] = { -DBL_MAX, -DBL_MAX, -DBL_MAX };
	double max_span, eps;
	uint32_t r, g, c, a;
	int has_pos = 0, has_neg = 0, ok = 0;

	scenery_plane_miss(out_plane);
	if (out_footprint)
		out_footprint[0] = out_footprint[1] = out_footprint[2] = out_footprint[3] = 0.0f;
	if (!rock_tris_xyz || !rock_tri_count || !ground_tris_xyz || !ground_tri_count)
		return 0;

	rocks = (struct scenery_rock_tri *)malloc((size_t)rock_tri_count * sizeof(*rocks));
	if (!rocks)
		return 0;

	for (r = 0; r < rock_tri_count; r++)
	{
		const float *src = rock_tris_xyz + (size_t)r * 9u;
		struct scenery_rock_tri *rtri = &rocks[r];

		for (a = 0; a < 3; a++)
		{
			rtri->lo[a] = DBL_MAX;
			rtri->hi[a] = -DBL_MAX;
		}
		for (c = 0; c < 3; c++)
		{
			for (a = 0; a < 3; a++)
			{
				double val = (double)src[c * 3u + a];

				if (!isfinite(val))
				{
					free(rocks);
					return 0;
				}
				rtri->v[c][a] = val;
				if (val < rtri->lo[a])
					rtri->lo[a] = val;
				if (val > rtri->hi[a])
					rtri->hi[a] = val;
			}
		}
		for (a = 0; a < 3; a++)
		{
			if (rtri->lo[a] < bounds_lo[a])
				bounds_lo[a] = rtri->lo[a];
			if (rtri->hi[a] > bounds_hi[a])
				bounds_hi[a] = rtri->hi[a];
		}
	}

	max_span = bounds_hi[0] - bounds_lo[0];
	if (bounds_hi[1] - bounds_lo[1] > max_span)
		max_span = bounds_hi[1] - bounds_lo[1];
	if (bounds_hi[2] - bounds_lo[2] > max_span)
		max_span = bounds_hi[2] - bounds_lo[2];
	eps = fmax(1.0e-10, max_span * 1.0e-8);

	grounds = (struct scenery_ground_tri *)malloc((size_t)ground_tri_count * sizeof(*grounds));
	if (!grounds)
	{
		free(rocks);
		return 0;
	}

	for (g = 0; g < ground_tri_count; g++)
	{
		const float *src = ground_tris_xyz + (size_t)g * 9u;
		struct scenery_ground_tri gt;
		double e1[3], e2[3], nx, ny, nz, nlen, orient;

		for (a = 0; a < 3; a++)
		{
			gt.lo[a] = DBL_MAX;
			gt.hi[a] = -DBL_MAX;
		}
		for (c = 0; c < 3; c++)
		{
			for (a = 0; a < 3; a++)
			{
				double val = (double)src[c * 3u + a];

				if (!isfinite(val))
				{
					free(grounds);
					free(rocks);
					return 0;
				}
				gt.v[c][a] = val;
				if (val < gt.lo[a])
					gt.lo[a] = val;
				if (val > gt.hi[a])
					gt.hi[a] = val;
			}
		}
		if (gt.hi[0] < bounds_lo[0] - eps || gt.lo[0] > bounds_hi[0] + eps ||
			gt.hi[1] < bounds_lo[1] - eps || gt.lo[1] > bounds_hi[1] + eps ||
			gt.hi[2] < bounds_lo[2] - eps || gt.lo[2] > bounds_hi[2] + eps)
			continue;

		for (a = 0; a < 3; a++)
		{
			e1[a] = gt.v[1][a] - gt.v[0][a];
			e2[a] = gt.v[2][a] - gt.v[0][a];
		}
		nx = e1[1] * e2[2] - e1[2] * e2[1];
		ny = e1[2] * e2[0] - e1[0] * e2[2];
		nz = e1[0] * e2[1] - e1[1] * e2[0];
		nlen = sqrt(nx * nx + ny * ny + nz * nz);
		if (!(fabs(nz) > 0.5 * nlen))
			continue;

		gt.n[0] = nx / nz;
		gt.n[1] = ny / nz;
		gt.n[2] = 1.0;

		for (c = 0; c < 3; c++)
		{
			uint32_t next = (c + 1u) % 3u;

			gt.edge[c][0] = gt.v[next][0] - gt.v[c][0];
			gt.edge[c][1] = gt.v[next][1] - gt.v[c][1];
		}
		orient = scenery_cross2(gt.edge[0][0], gt.edge[0][1], gt.edge[1][0], gt.edge[1][1]);
		orient = (orient > 0.0) ? 1.0 : (orient < 0.0 ? -1.0 : 0.0);
		for (c = 0; c < 3; c++)
		{
			double elen = hypot(gt.edge[c][0], gt.edge[c][1]);

			gt.scale[c] = elen > 0.0 ? (orient / elen) : 0.0;
		}
		grounds[ground_kept++] = gt;
	}

	if (!ground_kept)
	{
		free(grounds);
		free(rocks);
		return 0;
	}

	cut_cap = 256u;
	cuts = (struct scenery_seg *)malloc(cut_cap * sizeof(*cuts));
	if (!cuts)
	{
		free(grounds);
		free(rocks);
		return 0;
	}

	for (g = 0; g < (uint32_t)ground_kept; g++)
	{
		const struct scenery_ground_tri *gt = &grounds[g];

		for (r = 0; r < rock_tri_count; r++)
		{
			const struct scenery_rock_tri *rtri = &rocks[r];
			double d[3], ends[2][3];
			int n_below = 0, n_above = 0, below, anchor, k;
			double height, enter = 0.0, leave = 1.0;
			int rejected = 0;

			if (rtri->lo[0] > gt->hi[0] + eps || rtri->hi[0] < gt->lo[0] - eps ||
				rtri->lo[1] > gt->hi[1] + eps || rtri->hi[1] < gt->lo[1] - eps ||
				rtri->lo[2] > gt->hi[2] + eps || rtri->hi[2] < gt->lo[2] - eps)
				continue;

			for (c = 0; c < 3; c++)
			{
				double dv = (rtri->v[c][0] - gt->v[0][0]) * gt->n[0] +
				            (rtri->v[c][1] - gt->v[0][1]) * gt->n[1] +
				            (rtri->v[c][2] - gt->v[0][2]) * gt->n[2];

				if (fabs(dv) <= eps)
					dv = 0.0;
				d[c] = dv;
				if (dv < 0.0)
					n_below++;
				else if (dv > 0.0)
					n_above++;
			}
			below = (n_below == 1);
			if (!below && n_above != 1)
				continue;

			if (below)
			{
				anchor = 0;
				if (d[1] < d[anchor])
					anchor = 1;
				if (d[2] < d[anchor])
					anchor = 2;
			}
			else
			{
				anchor = 0;
				if (d[1] > d[anchor])
					anchor = 1;
				if (d[2] > d[anchor])
					anchor = 2;
			}
			height = d[anchor];
			for (k = 1; k <= 2; k++)
			{
				int j = (anchor + k) % 3;
				double t = height / (height - d[j]);

				for (a = 0; a < 3; a++)
					ends[k - 1][a] = rtri->v[anchor][a] + t * (rtri->v[j][a] - rtri->v[anchor][a]);
			}

			for (c = 0; c < 3; c++)
			{
				double s_val = scenery_cross2(gt->edge[c][0], gt->edge[c][1],
					ends[0][0] - gt->v[c][0], ends[0][1] - gt->v[c][1]) * gt->scale[c];
				double e_val = scenery_cross2(gt->edge[c][0], gt->edge[c][1],
					ends[1][0] - gt->v[c][0], ends[1][1] - gt->v[c][1]) * gt->scale[c];
				double t_clip;

				if (fabs(s_val) < eps)
					s_val = 0.0;
				if (fabs(e_val) < eps)
					e_val = 0.0;
				if (s_val < 0.0 && e_val < 0.0)
				{
					rejected = 1;
					break;
				}
				t_clip = (s_val != e_val) ? (s_val / (s_val - e_val)) : 0.0;
				if (s_val < 0.0 && t_clip > enter)
					enter = t_clip;
				if (e_val < 0.0 && t_clip < leave)
					leave = t_clip;
			}
			if (rejected || !(leave > enter))
				continue;

			if (cut_count == cut_cap)
			{
				size_t next_cap = cut_cap * 2u;
				struct scenery_seg *grown = (struct scenery_seg *)realloc(cuts, next_cap * sizeof(*cuts));

				if (!grown)
				{
					free(cuts);
					free(grounds);
					free(rocks);
					return 0;
				}
				cuts = grown;
				cut_cap = next_cap;
			}
			for (a = 0; a < 3; a++)
			{
				double span = ends[1][a] - ends[0][a];

				cuts[cut_count].p0[a] = ends[0][a] + enter * span;
				cuts[cut_count].p1[a] = ends[0][a] + leave * span;
			}
			cut_count++;
			if (d[0] > 0.0 || d[1] > 0.0 || d[2] > 0.0)
				has_pos = 1;
			if (d[0] < 0.0 || d[1] < 0.0 || d[2] < 0.0)
				has_neg = 1;
		}
	}

	if (has_pos && has_neg && cut_count > 0)
		ok = scenery_fit_contour(cuts, cut_count, eps, out_plane, out_footprint);

	free(cuts);
	free(grounds);
	free(rocks);
	return ok;
}

int xgpu_vulkan_scenery_fit_rock_contact(
	const float *rock_tris_xyz, uint32_t rock_tri_count,
	const float *ground_tris_xyz, uint32_t ground_tri_count,
	float out_plane[4])
{
	return scenery_fit_rock_contact_ex(rock_tris_xyz, rock_tri_count,
		ground_tris_xyz, ground_tri_count, out_plane, NULL);
}

#ifndef XGPU_SCENERY_STANDALONE

/* ---------- Host BSP 2D XY spatial grid + rock ground-contact cache */

struct scenery_cache_slot
{
	uint32_t object_key;
	uint32_t mesh_id;
	uint64_t transform_hash;
	uint32_t bsp_gen;
	uint8_t used;
	uint8_t solved;
	float cx, cy, cz, radius;
	float plane[4];
};

static struct
{
	/* Active BSP walkable ground triangle soup + 2D XY spatial grid */
	uint32_t bsp_mesh_id;
	uint32_t bsp_tri_count;
	uint32_t mat_gen;
	uint32_t bsp_gen;
	float *ground_tris;       /* ground_count * 9 floats */
	float *ground_z_minmax;   /* ground_count * 2 floats (min_z, max_z) */
	uint32_t ground_count;
	float grid_min[2];
	float grid_inv_cell[2];
	uint32_t cell_offsets[SCENERY_GRID_CELLS + 1u];
	uint32_t *cell_indices;
	uint32_t *seen_stamp;
	uint32_t current_stamp;

	/* Reusable scratch buffers for rock solve */
	float *scratch_rock;
	uint32_t scratch_rock_cap;
	float *scratch_ground;
	uint32_t scratch_ground_cap;

	/* Per-mesh flag cache: 0 = unknown, 1 = non-rock, 2 = rock */
	uint8_t mesh_rock_state[SCENERY_MESH_SLOTS];
	uint32_t mesh_rock_count[SCENERY_MESH_SLOTS];

	/* Open-addressing instance cache keyed by object_key */
	struct scenery_cache_slot cache[SCENERY_CACHE_SLOTS];

	/* One-time per-BSP summary logging */
	int bsp_logged;
	uint32_t bsp_rocks_seen;
	uint32_t bsp_rocks_grounded;
	int has_water_z;
	float water_z;
} scenery;

static uint64_t scenery_hash_transform(const float t[3][4])
{
	uint64_t h = 14695981039346656037ULL;
	uint32_t words[12];
	int i;

	memcpy(words, t, sizeof(words));
	for (i = 0; i < 12; i++)
	{
		uint32_t w = words[i];
		/* Normalize -0.0f to +0.0f */
		if (w == 0x80000000u)
			w = 0u;
		h ^= (uint64_t)w;
		h *= 1099511628211ULL;
	}
	return h;
}

static uint32_t scenery_key_hash(uint32_t key)
{
	key ^= key >> 16;
	key *= 0x7feb352du;
	key ^= key >> 15;
	key *= 0x846ca68bu;
	key ^= key >> 16;
	return key;
}

static void scenery_bsp_free(void)
{
	free(scenery.ground_tris);
	free(scenery.ground_z_minmax);
	free(scenery.cell_indices);
	free(scenery.seen_stamp);
	scenery.ground_tris = NULL;
	scenery.ground_z_minmax = NULL;
	scenery.cell_indices = NULL;
	scenery.seen_stamp = NULL;
	scenery.ground_count = 0;
	scenery.current_stamp = 0;
	scenery.has_water_z = 0;
	scenery.water_z = 0.0f;
	memset(scenery.cell_offsets, 0, sizeof(scenery.cell_offsets));
}

void xgpu_vulkan_scenery_reset(void)
{
	scenery_bsp_free();
	free(scenery.scratch_rock);
	free(scenery.scratch_ground);
	scenery.scratch_rock = NULL;
	scenery.scratch_rock_cap = 0;
	scenery.scratch_ground = NULL;
	scenery.scratch_ground_cap = 0;
	scenery.bsp_mesh_id = 0;
	scenery.bsp_tri_count = 0;
	scenery.mat_gen = 0;
	scenery.bsp_gen++;
	memset(scenery.mesh_rock_state, 0, sizeof(scenery.mesh_rock_state));
	memset(scenery.mesh_rock_count, 0, sizeof(scenery.mesh_rock_count));
	memset(scenery.cache, 0, sizeof(scenery.cache));
	scenery.bsp_logged = 0;
	scenery.bsp_rocks_seen = 0;
	scenery.bsp_rocks_grounded = 0;
}

static int scenery_is_water_surface_shader(const char *name)
{
	char folded[256];
	const char *slash, *leaf;

	if (!name || !name[0])
		return 0;
	scenery_fold_copy(name, folded, sizeof(folded));
	if (scenery_is_non_bsp_path(folded))
		return 0;
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	if (strstr(leaf, "underwater") != NULL || strstr(leaf, "waterfall") != NULL ||
		strstr(leaf, "icefall") != NULL || strstr(leaf, "pipe") != NULL)
		return 0;
	return strstr(leaf, "water") != NULL || scenery_has_token(leaf, "ocean") ||
		scenery_has_token(leaf, "sea") || scenery_has_token(leaf, "pond");
}

static void scenery_build_bsp_grid(const uint32_t *hit_words, uint32_t hit_words_count,
	uint32_t hit_mesh_base, uint32_t bsp_mesh_id, uint32_t bsp_tri_count)
{
	const uint32_t *record;
	uint32_t corners, attributes, materials, positions, t;
	int8_t mat_ground[4096];
	int8_t mat_water[4096];
	double water_z_sum = 0.0;
	uint32_t water_z_count = 0u;
	uint32_t cap = 0, kept = 0;
	float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
	uint32_t cell_counts[SCENERY_GRID_CELLS];
	uint32_t total_refs = 0, cell;

	scenery_bsp_free();
	if (!hit_words || !bsp_mesh_id || !bsp_tri_count ||
		hit_mesh_base + bsp_mesh_id * 4u + 4u > hit_words_count)
		return;
	record = hit_words + hit_mesh_base + bsp_mesh_id * 4u;
	corners = record[0];
	attributes = record[1];
	materials = record[2];
	if (!corners || !attributes || !materials)
		return;
	positions = materials + (bsp_tri_count + 1u) / 2u;
	if (corners + bsp_tri_count * 3u > hit_words_count || positions > hit_words_count)
		return;

	memset(mat_ground, -1, sizeof(mat_ground));
	memset(mat_water, -1, sizeof(mat_water));

	for (t = 0; t < bsp_tri_count; t++)
	{
		uint32_t mat = (hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu;
		float v[3][3];
		double e1x, e1y, e1z, e2x, e2y, e2z, nx, ny, nz, nlen;
		uint32_t c;
		int is_ground, is_water;

		if (mat >= 4096u)
			continue;
		if (mat_ground[mat] < 0)
		{
			const char *mname = xgpu_vulkan_lt2_material_name(mat);
			mat_ground[mat] = (int8_t)xgpu_vulkan_scenery_is_ground_shader(mname);
			mat_water[mat] = (int8_t)scenery_is_water_surface_shader(mname);
		}
		is_ground = mat_ground[mat];
		is_water = mat_water[mat];
		if (!is_ground && !is_water)
			continue;

		for (c = 0; c < 3u; c++)
		{
			uint32_t vi = hit_words[corners + t * 3u + c];
			uint32_t p_at = positions + vi * 3u;

			if (p_at + 3u > hit_words_count)
				break;
			memcpy(v[c], hit_words + p_at, 3u * sizeof(float));
		}
		if (c < 3u)
			continue;

		e1x = (double)v[1][0] - (double)v[0][0];
		e1y = (double)v[1][1] - (double)v[0][1];
		e1z = (double)v[1][2] - (double)v[0][2];
		e2x = (double)v[2][0] - (double)v[0][0];
		e2y = (double)v[2][1] - (double)v[0][1];
		e2z = (double)v[2][2] - (double)v[0][2];
		nx = e1y * e2z - e1z * e2y;
		ny = e1z * e2x - e1x * e2z;
		nz = e1x * e2y - e1y * e2x;
		nlen = sqrt(nx * nx + ny * ny + nz * nz);
		if (is_water && fabs(nz) > 0.85 * nlen)
		{
			water_z_sum += ((double)v[0][2] + (double)v[1][2] + (double)v[2][2]) * (1.0 / 3.0);
			water_z_count++;
		}
		if (!is_ground || !(fabs(nz) > 0.5 * nlen))
			continue;

		if (kept == cap)
		{
			uint32_t next_cap = cap ? cap * 2u : 1024u;
			float *new_tris = (float *)realloc(scenery.ground_tris, (size_t)next_cap * 9u * sizeof(float));
			float *new_z = (float *)realloc(scenery.ground_z_minmax, (size_t)next_cap * 2u * sizeof(float));

			if (!new_tris || !new_z)
			{
				if (new_tris)
					scenery.ground_tris = new_tris;
				if (new_z)
					scenery.ground_z_minmax = new_z;
				scenery_bsp_free();
				return;
			}
			scenery.ground_tris = new_tris;
			scenery.ground_z_minmax = new_z;
			cap = next_cap;
		}
		memcpy(scenery.ground_tris + (size_t)kept * 9u, v, 9u * sizeof(float));
		{
			float zmin = fminf(v[0][2], fminf(v[1][2], v[2][2]));
			float zmax = fmaxf(v[0][2], fmaxf(v[1][2], v[2][2]));

			scenery.ground_z_minmax[kept * 2u + 0u] = zmin;
			scenery.ground_z_minmax[kept * 2u + 1u] = zmax;
		}
		for (c = 0; c < 3u; c++)
		{
			if (v[c][0] < min_x) min_x = v[c][0];
			if (v[c][0] > max_x) max_x = v[c][0];
			if (v[c][1] < min_y) min_y = v[c][1];
			if (v[c][1] > max_y) max_y = v[c][1];
		}
		kept++;
	}

	if (water_z_count > 0u)
	{
		scenery.has_water_z = 1;
		scenery.water_z = (float)(water_z_sum / (double)water_z_count);
	}
	scenery.ground_count = kept;
	if (!kept)
		return;

	{
		float span_x = fmaxf(max_x - min_x, 1.0f);
		float span_y = fmaxf(max_y - min_y, 1.0f);

		scenery.grid_min[0] = min_x;
		scenery.grid_min[1] = min_y;
		scenery.grid_inv_cell[0] = (float)SCENERY_GRID_N / span_x;
		scenery.grid_inv_cell[1] = (float)SCENERY_GRID_N / span_y;
	}

	memset(cell_counts, 0, sizeof(cell_counts));
	for (t = 0; t < kept; t++)
	{
		const float *tri = scenery.ground_tris + (size_t)t * 9u;
		float tx0 = fminf(tri[0], fminf(tri[3], tri[6]));
		float tx1 = fmaxf(tri[0], fmaxf(tri[3], tri[6]));
		float ty0 = fminf(tri[1], fminf(tri[4], tri[7]));
		float ty1 = fmaxf(tri[1], fmaxf(tri[4], tri[7]));
		int cx0 = (int)floorf((tx0 - scenery.grid_min[0]) * scenery.grid_inv_cell[0]);
		int cx1 = (int)floorf((tx1 - scenery.grid_min[0]) * scenery.grid_inv_cell[0]);
		int cy0 = (int)floorf((ty0 - scenery.grid_min[1]) * scenery.grid_inv_cell[1]);
		int cy1 = (int)floorf((ty1 - scenery.grid_min[1]) * scenery.grid_inv_cell[1]);
		int cx, cy;

		if (cx0 < 0) cx0 = 0;
		if (cy0 < 0) cy0 = 0;
		if (cx1 >= (int)SCENERY_GRID_N) cx1 = (int)SCENERY_GRID_N - 1;
		if (cy1 >= (int)SCENERY_GRID_N) cy1 = (int)SCENERY_GRID_N - 1;
		for (cy = cy0; cy <= cy1; cy++)
			for (cx = cx0; cx <= cx1; cx++)
				cell_counts[(uint32_t)cy * SCENERY_GRID_N + (uint32_t)cx]++;
	}

	for (cell = 0; cell < SCENERY_GRID_CELLS; cell++)
	{
		scenery.cell_offsets[cell] = total_refs;
		total_refs += cell_counts[cell];
	}
	scenery.cell_offsets[SCENERY_GRID_CELLS] = total_refs;

	scenery.cell_indices = (uint32_t *)malloc((size_t)(total_refs ? total_refs : 1u) * sizeof(uint32_t));
	scenery.seen_stamp = (uint32_t *)calloc((size_t)kept, sizeof(uint32_t));
	if (!scenery.cell_indices || !scenery.seen_stamp)
	{
		scenery_bsp_free();
		return;
	}

	memset(cell_counts, 0, sizeof(cell_counts));
	for (t = 0; t < kept; t++)
	{
		const float *tri = scenery.ground_tris + (size_t)t * 9u;
		float tx0 = fminf(tri[0], fminf(tri[3], tri[6]));
		float tx1 = fmaxf(tri[0], fmaxf(tri[3], tri[6]));
		float ty0 = fminf(tri[1], fminf(tri[4], tri[7]));
		float ty1 = fmaxf(tri[1], fmaxf(tri[4], tri[7]));
		int cx0 = (int)floorf((tx0 - scenery.grid_min[0]) * scenery.grid_inv_cell[0]);
		int cx1 = (int)floorf((tx1 - scenery.grid_min[0]) * scenery.grid_inv_cell[0]);
		int cy0 = (int)floorf((ty0 - scenery.grid_min[1]) * scenery.grid_inv_cell[1]);
		int cy1 = (int)floorf((ty1 - scenery.grid_min[1]) * scenery.grid_inv_cell[1]);
		int cx, cy;

		if (cx0 < 0) cx0 = 0;
		if (cy0 < 0) cy0 = 0;
		if (cx1 >= (int)SCENERY_GRID_N) cx1 = (int)SCENERY_GRID_N - 1;
		if (cy1 >= (int)SCENERY_GRID_N) cy1 = (int)SCENERY_GRID_N - 1;
		for (cy = cy0; cy <= cy1; cy++)
			for (cx = cx0; cx <= cx1; cx++)
			{
				uint32_t idx = (uint32_t)cy * SCENERY_GRID_N + (uint32_t)cx;
				uint32_t pos = scenery.cell_offsets[idx] + cell_counts[idx]++;

				scenery.cell_indices[pos] = t;
			}
	}
}

void xgpu_vulkan_scenery_scene_begin(const uint32_t *hit_words, uint32_t hit_words_count,
	uint32_t hit_mesh_base, uint32_t bsp_mesh_id, uint32_t bsp_tri_count, uint32_t mat_gen)
{
	if (bsp_mesh_id == scenery.bsp_mesh_id && bsp_tri_count == scenery.bsp_tri_count &&
		mat_gen == scenery.mat_gen)
		return;

	scenery.bsp_mesh_id = bsp_mesh_id;
	scenery.bsp_tri_count = bsp_tri_count;
	scenery.mat_gen = mat_gen;
	scenery.bsp_gen++;
	memset(scenery.mesh_rock_state, 0, sizeof(scenery.mesh_rock_state));
	memset(scenery.mesh_rock_count, 0, sizeof(scenery.mesh_rock_count));
	memset(scenery.cache, 0, sizeof(scenery.cache));
	scenery.bsp_logged = 0;
	scenery.bsp_rocks_seen = 0;
	scenery.bsp_rocks_grounded = 0;

	if (bsp_mesh_id && bsp_tri_count)
		scenery_build_bsp_grid(hit_words, hit_words_count, hit_mesh_base, bsp_mesh_id, bsp_tri_count);
	else
		scenery_bsp_free();
}

static int scenery_mesh_is_rock(const uint32_t *hit_words, uint32_t hit_words_count,
	uint32_t hit_mesh_base, uint32_t mesh_id, uint32_t tri_count)
{
	const uint32_t *record;
	uint32_t materials, t;

	if (!mesh_id || mesh_id >= SCENERY_MESH_SLOTS || !tri_count)
		return 0;
	if (scenery.mesh_rock_state[mesh_id] != 0u && scenery.mesh_rock_count[mesh_id] == tri_count)
		return scenery.mesh_rock_state[mesh_id] == 2u;

	scenery.mesh_rock_state[mesh_id] = 1u;
	scenery.mesh_rock_count[mesh_id] = tri_count;
	if (!hit_words || hit_mesh_base + mesh_id * 4u + 4u > hit_words_count)
		return 0;
	record = hit_words + hit_mesh_base + mesh_id * 4u;
	materials = record[2];
	if (!record[0] || !record[1] || !materials || materials + (tri_count + 1u) / 2u > hit_words_count)
		return 0;

	for (t = 0; t < tri_count; t++)
	{
		uint32_t mat = (hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu;

		if (xgpu_vulkan_lt2_material_scenery(mat, NULL) == XGPU_SCENERY_FAMILY_ROCK)
		{
			scenery.mesh_rock_state[mesh_id] = 2u;
			return 1;
		}
	}
	return 0;
}

static struct scenery_cache_slot *scenery_cache_find(uint32_t object_key, int create)
{
	uint32_t slot = scenery_key_hash(object_key) & SCENERY_CACHE_MASK;
	uint32_t probe;

	for (probe = 0; probe < SCENERY_CACHE_SLOTS; probe++)
	{
		struct scenery_cache_slot *e = &scenery.cache[(slot + probe) & SCENERY_CACHE_MASK];

		if (!e->used)
		{
			if (!create)
				return NULL;
			e->used = 1;
			e->object_key = object_key;
			e->bsp_gen = 0;
			e->solved = 0;
			e->cx = 0.0f;
			e->cy = 0.0f;
			e->cz = 0.0f;
			e->radius = 0.0f;
			scenery_plane_miss(e->plane);
			return e;
		}
		if (e->object_key == object_key)
			return e;
	}
	return NULL;
}

void xgpu_vulkan_scenery_instance(const uint32_t *hit_words, uint32_t hit_words_count,
	uint32_t hit_mesh_base, uint32_t object_key, uint32_t mesh_id, uint32_t mesh_tri_count,
	const float transform[3][4])
{
	struct scenery_cache_slot *slot;
	uint64_t t_hash;
	const uint32_t *record;
	uint32_t corners, materials, positions, t, c, valid_rock_tris = 0, cand_count = 0;
	float rmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
	float rmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
	float plane[4];
	float footprint[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	int solved = 0;

	if (!scenery.ground_count || !hit_words || !object_key || object_key == 0xFFFFFFFFu ||
		!mesh_id || mesh_id == scenery.bsp_mesh_id || !mesh_tri_count)
		return;
	if (!scenery_mesh_is_rock(hit_words, hit_words_count, hit_mesh_base, mesh_id, mesh_tri_count))
		return;

	t_hash = scenery_hash_transform(transform);
	slot = scenery_cache_find(object_key, 1);
	if (!slot)
		return;
	if (slot->bsp_gen == scenery.bsp_gen && slot->mesh_id == mesh_id && slot->transform_hash == t_hash)
		return;

	if (mesh_tri_count > scenery.scratch_rock_cap)
	{
		float *grown = (float *)realloc(scenery.scratch_rock, (size_t)mesh_tri_count * 9u * sizeof(float));

		if (!grown)
			return;
		scenery.scratch_rock = grown;
		scenery.scratch_rock_cap = mesh_tri_count;
	}

	record = hit_words + hit_mesh_base + mesh_id * 4u;
	corners = record[0];
	materials = record[2];
	positions = materials + (mesh_tri_count + 1u) / 2u;
	if (corners + mesh_tri_count * 3u > hit_words_count || positions > hit_words_count)
		return;

	for (t = 0; t < mesh_tri_count; t++)
	{
		float *dst = scenery.scratch_rock + (size_t)valid_rock_tris * 9u;

		for (c = 0; c < 3u; c++)
		{
			uint32_t vi = hit_words[corners + t * 3u + c];
			uint32_t p_at = positions + vi * 3u;
			float lv[3], wx, wy, wz;

			if (p_at + 3u > hit_words_count)
				break;
			memcpy(lv, hit_words + p_at, sizeof(lv));
			wx = transform[0][0] * lv[0] + transform[0][1] * lv[1] + transform[0][2] * lv[2] + transform[0][3];
			wy = transform[1][0] * lv[0] + transform[1][1] * lv[1] + transform[1][2] * lv[2] + transform[1][3];
			wz = transform[2][0] * lv[0] + transform[2][1] * lv[1] + transform[2][2] * lv[2] + transform[2][3];
			dst[c * 3u + 0u] = wx;
			dst[c * 3u + 1u] = wy;
			dst[c * 3u + 2u] = wz;
			if (wx < rmin[0]) rmin[0] = wx;
			if (wx > rmax[0]) rmax[0] = wx;
			if (wy < rmin[1]) rmin[1] = wy;
			if (wy > rmax[1]) rmax[1] = wy;
			if (wz < rmin[2]) rmin[2] = wz;
			if (wz > rmax[2]) rmax[2] = wz;
		}
		if (c == 3u)
			valid_rock_tris++;
	}

	if (valid_rock_tris > 0)
	{
		int cx0 = (int)floorf((rmin[0] - scenery.grid_min[0]) * scenery.grid_inv_cell[0]);
		int cx1 = (int)floorf((rmax[0] - scenery.grid_min[0]) * scenery.grid_inv_cell[0]);
		int cy0 = (int)floorf((rmin[1] - scenery.grid_min[1]) * scenery.grid_inv_cell[1]);
		int cy1 = (int)floorf((rmax[1] - scenery.grid_min[1]) * scenery.grid_inv_cell[1]);
		int cx, cy;

		if (cx1 >= 0 && cy1 >= 0 && cx0 < (int)SCENERY_GRID_N && cy0 < (int)SCENERY_GRID_N)
		{
			uint32_t stamp;

			if (cx0 < 0) cx0 = 0;
			if (cy0 < 0) cy0 = 0;
			if (cx1 >= (int)SCENERY_GRID_N) cx1 = (int)SCENERY_GRID_N - 1;
			if (cy1 >= (int)SCENERY_GRID_N) cy1 = (int)SCENERY_GRID_N - 1;

			scenery.current_stamp++;
			if (!scenery.current_stamp)
			{
				memset(scenery.seen_stamp, 0, (size_t)scenery.ground_count * sizeof(uint32_t));
				scenery.current_stamp = 1u;
			}
			stamp = scenery.current_stamp;

			for (cy = cy0; cy <= cy1; cy++)
			{
				for (cx = cx0; cx <= cx1; cx++)
				{
					uint32_t cell = (uint32_t)cy * SCENERY_GRID_N + (uint32_t)cx;
					uint32_t start = scenery.cell_offsets[cell];
					uint32_t end = scenery.cell_offsets[cell + 1u];
					uint32_t k;

					for (k = start; k < end; k++)
					{
						uint32_t gidx = scenery.cell_indices[k];

						if (scenery.seen_stamp[gidx] == stamp)
							continue;
						scenery.seen_stamp[gidx] = stamp;
						if (scenery.ground_z_minmax[gidx * 2u + 1u] < rmin[2] - 0.1f ||
							scenery.ground_z_minmax[gidx * 2u + 0u] > rmax[2] + 0.1f)
							continue;
						if (cand_count == scenery.scratch_ground_cap)
						{
							uint32_t next_cap = scenery.scratch_ground_cap ? scenery.scratch_ground_cap * 2u : 256u;
							float *grown = (float *)realloc(scenery.scratch_ground, (size_t)next_cap * 9u * sizeof(float));

							if (!grown)
								break;
							scenery.scratch_ground = grown;
							scenery.scratch_ground_cap = next_cap;
						}
						memcpy(scenery.scratch_ground + (size_t)cand_count * 9u,
							scenery.ground_tris + (size_t)gidx * 9u, 9u * sizeof(float));
						cand_count++;
					}
				}
			}
		}
	}

	scenery_plane_miss(plane);
	if (valid_rock_tris > 0 && cand_count > 0)
		solved = scenery_fit_rock_contact_ex(scenery.scratch_rock, valid_rock_tris,
			scenery.scratch_ground, cand_count, plane, footprint);

	slot->mesh_id = mesh_id;
	slot->transform_hash = t_hash;
	slot->bsp_gen = scenery.bsp_gen;
	slot->solved = (uint8_t)(solved ? 1u : 0u);
	slot->cx = footprint[0];
	slot->cy = footprint[1];
	slot->cz = footprint[2];
	slot->radius = footprint[3];
	memcpy(slot->plane, plane, sizeof(plane));
	scenery.bsp_rocks_seen++;
	if (solved)
		scenery.bsp_rocks_grounded++;
}

void xgpu_vulkan_scenery_scene_end(void)
{
	if (scenery.bsp_logged || !scenery.bsp_mesh_id)
		return;
	scenery.bsp_logged = 1;
	host_logf(HOST_LOG_INFO, "vulkan: scenery: BSP mesh %u (%u walkable ground tris), %u rocks (%u grounded)",
		scenery.bsp_mesh_id, scenery.ground_count, scenery.bsp_rocks_seen, scenery.bsp_rocks_grounded);
}

int xgpu_vulkan_scenery_ground_plane(uint32_t object_key, float out_plane[4])
{
	const struct scenery_cache_slot *slot;

	scenery_plane_miss(out_plane);
	if (!object_key || object_key == 0xFFFFFFFFu || !scenery.bsp_gen)
		return 0;
	slot = scenery_cache_find(object_key, 0);
	if (!slot || slot->bsp_gen != scenery.bsp_gen || !slot->solved)
		return 0;
	memcpy(out_plane, slot->plane, sizeof(slot->plane));
	return 1;
}

int xgpu_vulkan_scenery_water_z(float *out_water_z)
{
	if (!scenery.has_water_z)
		return 0;
	if (out_water_z)
		*out_water_z = scenery.water_z;
	return 1;
}

uint32_t xgpu_vulkan_scenery_get_rocks(struct xgpu_scenery_rock_footprint *out, uint32_t max_out)
{
	uint32_t i, count = 0u;

	if (!scenery.bsp_gen)
		return 0u;
	for (i = 0u; i < SCENERY_CACHE_SLOTS; i++)
	{
		const struct scenery_cache_slot *e = &scenery.cache[i];

		if (!e->used || e->bsp_gen != scenery.bsp_gen || !e->solved || !(e->radius > 0.0f))
			continue;
		if (out)
		{
			if (count >= max_out)
				break;
			out[count].cx = e->cx;
			out[count].cy = e->cy;
			out[count].cz = e->cz;
			out[count].radius = e->radius;
			memcpy(out[count].plane, e->plane, sizeof(out[count].plane));
		}
		count++;
	}
	return count;
}

#else

uint32_t xgpu_vulkan_scenery_get_rocks(struct xgpu_scenery_rock_footprint *out, uint32_t max_out)
{
	(void)out;
	(void)max_out;
	return 0u;
}

#endif
