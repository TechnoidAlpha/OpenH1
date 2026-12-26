/*
XGPU_VULKAN_LT2_MATERIALS.C

lt2's material table: one curated place to tune a shader's look under the
ray-traced lighting, so that a look's fix is an entry, not a kernel's
special case.

Halo's shaders carry no physical material data, so the lanes derive each
material's values from classic's (lane F's and H's roughness from the
specular exponent, lane H's reflection scale from the cube map's
brightness). The table (port/assets/rt/materials.toml, embedded as
xgpu_vulkan_lt2_materials_table.inc by tools/lt2_materials.py;
HALO_LT2_MATERIALS=<file> reads another in its place) sets any of seven (and glow_light, host side)
values for a shader, by its tag path: roughness, reflection_scale,
highlight_scale, emission_scale, reflectance, body, bump_scale (and
reason, a string saying why). The
game names each material as it is made
(xgpu_stream.h's LT_MATERIAL_NAMES: its evaluation's index and its shader's
tag path), and each named material's entry, where there is one, is baked into
the canonical 128-byte PbrMaterial SSBO (xgpu_pbr_material_abi.h, bound at
LT2_BUFFER_PBR_MATERIALS). A material with no override reads as derived.

The names also make the lanes' logs readable (xgpu_vulkan_lt2_material_name;
HALO_LT2_MATERIALS_LOG=1 logs each as it comes). The table is read once, at
the first names; the matching is by path, case and the slashes' direction
aside.
*/

#include "xgpu.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_pbr_material_abi.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_terrain.h"
#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_asset_manifest.h"
#include "rt_handoff_manifest.h"
#include "xgpu_vulkan_rt.h"
#include "host.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "xgpu_vulkan_lt2_materials_table.inc"

/* Compile-time consistency checks between xgpu_vulkan_scenery.h, xgpu_pbr_material_abi.h,
 * and the unified Astra asset study manifest (xgpu_vulkan_asset_manifest.h). */
_Static_assert(XGPU_ASSET_FAMILY_MAX == XGPU_SCENERY_FAMILY_FINALE,
	"XGPU_ASSET_FAMILY_MAX must track the highest XGPU_SCENERY_FAMILY_* ID");
_Static_assert(XGPU_ASSET_FAMILY_MAX <= PBR_HDR_ASTRA_FAM_MASK,
	"All Astra scenery family IDs must fit in PbrMaterial header astra_fam (8 bits)");
_Static_assert(XGPU_ASSET_HUMAN_PROFILE_MAX_ID <= PBR_HDR_ASTRA_PROF_MASK,
	"All Astra human profile IDs must fit in PbrMaterial header astra_prof (8 bits)");
_Static_assert(XGPU_SCENERY_FAMILY_FRAG_GRENADE == XGPU_ASSET_MANIFEST_FAM_FRAG_GRENADE &&
	XGPU_SCENERY_FAMILY_WARTHOG == XGPU_ASSET_MANIFEST_FAM_WARTHOG &&
	XGPU_SCENERY_FAMILY_PELICAN == XGPU_ASSET_MANIFEST_FAM_PELICAN &&
	XGPU_SCENERY_FAMILY_SCORPION == XGPU_ASSET_MANIFEST_FAM_SCORPION &&
	XGPU_SCENERY_FAMILY_JACKAL == XGPU_ASSET_MANIFEST_FAM_JACKAL &&
	XGPU_SCENERY_FAMILY_COV_SCENERY == XGPU_ASSET_MANIFEST_FAM_COV_SCENERY &&
	XGPU_SCENERY_FAMILY_GHOST == XGPU_ASSET_MANIFEST_FAM_GHOST &&
	XGPU_SCENERY_FAMILY_PICKUPS == XGPU_ASSET_MANIFEST_FAM_PICKUPS &&
	XGPU_SCENERY_FAMILY_BANSHEE == XGPU_ASSET_MANIFEST_FAM_BANSHEE &&
	XGPU_SCENERY_FAMILY_WRAITH == XGPU_ASSET_MANIFEST_FAM_WRAITH &&
	XGPU_SCENERY_FAMILY_SHADE == XGPU_ASSET_MANIFEST_FAM_SHADE &&
	XGPU_SCENERY_FAMILY_SPIRIT == XGPU_ASSET_MANIFEST_FAM_SPIRIT &&
	XGPU_SCENERY_FAMILY_BUMBLEBEE == XGPU_ASSET_MANIFEST_FAM_BUMBLEBEE &&
	XGPU_SCENERY_FAMILY_HUMAN == XGPU_ASSET_MANIFEST_FAM_HUMAN &&
	XGPU_SCENERY_FAMILY_CHIEF == XGPU_ASSET_MANIFEST_FAM_CHIEF &&
	XGPU_SCENERY_FAMILY_ELITE == XGPU_ASSET_MANIFEST_FAM_ELITE &&
	XGPU_SCENERY_FAMILY_GRUNT == XGPU_ASSET_MANIFEST_FAM_GRUNT &&
	XGPU_SCENERY_FAMILY_FLOOD == XGPU_ASSET_MANIFEST_FAM_FLOOD &&
	XGPU_SCENERY_FAMILY_HUNTER == XGPU_ASSET_MANIFEST_FAM_HUNTER &&
	XGPU_SCENERY_FAMILY_COV_WEAPONS == XGPU_ASSET_MANIFEST_FAM_COV_WEAPONS &&
	XGPU_SCENERY_FAMILY_FP_AR == XGPU_ASSET_MANIFEST_FAM_FP_AR &&
	XGPU_SCENERY_FAMILY_FORERUNNER == XGPU_ASSET_MANIFEST_FAM_FORERUNNER &&
	XGPU_SCENERY_FAMILY_FLOOD_FORMS == XGPU_ASSET_MANIFEST_FAM_FLOOD_FORMS &&
	XGPU_SCENERY_FAMILY_CAPTAIN == XGPU_ASSET_MANIFEST_FAM_CAPTAIN &&
	XGPU_SCENERY_FAMILY_COV_GEAR == XGPU_ASSET_MANIFEST_FAM_COV_GEAR &&
	XGPU_SCENERY_FAMILY_FP_HANDS == XGPU_ASSET_MANIFEST_FAM_FP_HANDS &&
	XGPU_SCENERY_FAMILY_MAGNUM == XGPU_ASSET_MANIFEST_FAM_MAGNUM &&
	XGPU_SCENERY_FAMILY_UNSC_ARSENAL == XGPU_ASSET_MANIFEST_FAM_UNSC_ARSENAL &&
	XGPU_SCENERY_FAMILY_SPECIALS == XGPU_ASSET_MANIFEST_FAM_SPECIALS &&
	XGPU_SCENERY_FAMILY_OBJECTIVES == XGPU_ASSET_MANIFEST_FAM_OBJECTIVES &&
	XGPU_SCENERY_FAMILY_LANDMARKS == XGPU_ASSET_MANIFEST_FAM_LANDMARKS &&
	XGPU_SCENERY_FAMILY_SHIP_INTERIORS == XGPU_ASSET_MANIFEST_FAM_SHIP_INTERIORS &&
	XGPU_SCENERY_FAMILY_ARENA_PROPS == XGPU_ASSET_MANIFEST_FAM_ARENA_PROPS &&
	XGPU_SCENERY_FAMILY_FINALE == XGPU_ASSET_MANIFEST_FAM_FINALE,
	"Scenery family IDs in xgpu_vulkan_scenery.h must match xgpu_vulkan_asset_manifest.h");
_Static_assert(XGPU_SCENERY_HUMAN_MARINE_HELMET == XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_HELMET &&
	XGPU_SCENERY_HUMAN_MARINE_ARMS == XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_ARMS &&
	XGPU_SCENERY_HUMAN_MARINE_LEGS == XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_LEGS &&
	XGPU_SCENERY_HUMAN_MARINE_TORSO == XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_TORSO &&
	XGPU_SCENERY_HUMAN_FIELD_BODY == XGPU_ASSET_MANIFEST_HUMAN_PROF_FIELD_BODY &&
	XGPU_SCENERY_HUMAN_FIELD_HAT == XGPU_ASSET_MANIFEST_HUMAN_PROF_FIELD_HAT &&
	XGPU_SCENERY_HUMAN_CREW_BODY == XGPU_ASSET_MANIFEST_HUMAN_PROF_CREW_BODY &&
	XGPU_SCENERY_HUMAN_PILOT_BODY == XGPU_ASSET_MANIFEST_HUMAN_PROF_PILOT_BODY,
	"Human UV-chart profile IDs in xgpu_vulkan_scenery.h must match xgpu_vulkan_asset_manifest.h");
_Static_assert(XGPU_ASSET_STUDY_MANIFEST_COUNT == 37u,
	"expected 37 integrated Astra studies in xgpu_vulkan_asset_manifest.h");
_Static_assert(
	(XGPU_ASSET_BAKE_MANIFEST_COUNT + XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT +
		XGPU_ASSET_CHIEF_BAKE_COUNT + XGPU_ASSET_ELITE_BAKE_COUNT +
		XGPU_ASSET_GRUNT_BAKE_COUNT + XGPU_ASSET_SPIRIT_BAKE_COUNT +
		XGPU_ASSET_FLOOD_BAKE_COUNT + XGPU_ASSET_HUNTER_BAKE_COUNT +
		XGPU_ASSET_COV_WEAPONS_BAKE_COUNT + XGPU_ASSET_FP_AR_BAKE_COUNT +
		XGPU_ASSET_FORERUNNER_BAKE_COUNT + XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT +
		XGPU_ASSET_CAPTAIN_BAKE_COUNT + XGPU_ASSET_BUMBLEBEE_BAKE_COUNT +
		XGPU_ASSET_COV_GEAR_BAKE_COUNT + XGPU_ASSET_FP_HANDS_BAKE_COUNT +
		XGPU_ASSET_MAGNUM_BAKE_COUNT + XGPU_ASSET_UNSC_ARSENAL_BAKE_COUNT +
		XGPU_ASSET_SPECIALS_BAKE_COUNT + XGPU_ASSET_OBJECTIVES_BAKE_COUNT +
		XGPU_ASSET_LANDMARKS_BAKE_COUNT + XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT +
		XGPU_ASSET_FINALE_BAKE_COUNT) *
		XGPU_ASSET_TRACK4_SLOTS_PER_BAKE <= XGPU_ASSET_TRACK4_BINDLESS_BUDGET,
	"Unified asset manifest Track 4 slots must fit within the 384-slot host bindless budget");

/* AN OBJECT'S GLOW'S LIGHT (glow_light, host side: lane D's objects' glows,
xgpu_vulkan_lt2_lights.c, and the bake's still objects'): its emitted
radiance over what it draws. The renderer draws a self-illuminated surface
at its emission, scene-referred, as lt2 draws everything (exposure 1), so
a surface whose emission the display does not clip IS as bright as it
draws: x1, its light that of what is seen, no more. Only a surface far
brighter than white, clipped on screen (a lamp, a plasma crystal, an
engine's flame), gives off more than it draws, and how much is the
author's: Bungie's lightmaps give their lamps x23 to x66 (the BSPs' lamp
ratios, xgpu_vulkan_lt2_bake.c's lt2_bake_glows; x48 the median). So x1 is
every object glow's light (an Elite's armor lights, a Jackal's shield, a
door's trim, a console's screen, a powerup, a Pelican's hull markings:
decoration, indicators and energy fields, drawn at their true brightness),
and the materials that are lamps say so in port/assets/rt/materials.toml
(glow_light = 48, the campaign's lamps', with their reason). x48 on every
glow (#1899 to #1909) lit a50's night 1.6 times Classic: hundreds of
decorations each lit as a lamp */
#define XGPU_VULKAN_LT2_OBJECT_GLOW_LIGHT 1.0f

/* CPU-side curated override field indices & flag bits (baked into canonical PbrMaterial) */
#define MATERIALS_FIELDS 7
#define MATERIALS_PT_TAG_POWER (1u << MATERIALS_FIELDS)
#define MATERIALS_RUBBER_METAL (1u << (MATERIALS_FIELDS + 1))
#define MATERIALS_SPECULAR_TINT (1u << (MATERIALS_FIELDS + 2))
#define MATERIALS_MOST XGPU_WORLD_RT_MATERIALS
_Static_assert(MATERIALS_MOST == PBR_MATERIALS_MAX, "MATERIALS_MOST must match PBR_MATERIALS_MAX");

/* Schema v2 PT finishes flags (mirrored in tools/pt_finishes.py) */
#define PT_FINISH_F_CONDUCTOR        (1u << 0u)
#define PT_FINISH_F_HAS_CONDUCTOR    (1u << 1u)
#define PT_FINISH_F_ARCH_SET         (1u << 2u)
#define PT_FINISH_F_ARCH_BYPASS      (1u << 3u)
#define PT_FINISH_F_HAS_COAT         (1u << 4u)
#define PT_FINISH_F_HAS_GLOW         (1u << 5u)
#define PT_FINISH_F_KIND_SOSO        (1u << 6u)

#define PT_FINISH_CH_BUMP_RGB_SPEC      (1u << 0u)
#define PT_FINISH_CH_BUMP_RGB_NORMAL    (1u << 1u)
#define PT_FINISH_CH_IGNORE_BUMP_A_SPEC (1u << 2u)
#define PT_FINISH_CH_IGNORE_BASE_A_SPEC (1u << 3u)
#define PT_FINISH_CH_IGNORE_MULTI_R_SPEC (1u << 4u)
#define PT_FINISH_CH_BUMP_A_SPEC        (1u << 5u)

#define MATERIALS_CONDUCTOR_THRESHOLD 0.2f
#define PT_MAT_FORMAT_PALETTIZED      0x0bu

static const char *const materials_fields[MATERIALS_FIELDS] = {
	"roughness", "reflection_scale", "highlight_scale", "emission_scale", "reflectance", "body",
	"bump_scale",
};

struct materials_entry
{
	char *path;
	uint32_t set;
	float values[MATERIALS_FIELDS];
	/* packed RGBA8 specular_tint (r | g<<8 | b<<16 | 255<<24), 0 when unset */
	uint32_t spec_tint_rgba8;
	/* its glow_light (host side alone: lane D's objects' glows and the
	bake's still objects'), negative none */
	float glow_light;
	/* host-side model relief parameters (lt/material_draw.frag's MODEL path):
	parallax [0, 0.1], relief_bump [0, 2.0], relief_ao [0, 1.0] */
	float parallax, relief_bump, relief_ao;
};

struct materials_curated
{
	uint32_t set;
	float values[MATERIALS_FIELDS];
	uint32_t spec_tint_rgba8;
	uint8_t finish_flags;
	uint8_t finish_arch_prof;
	uint8_t finish_ch_flags;
	float finish_coat;
};

static struct
{
	int read, logging, finish_mode;
	struct materials_entry *entries;
	int entry_count;
	char *names[MATERIALS_MOST];
	struct materials_curated curated[MATERIALS_MOST];
	/* each material's object glow light (its entry's glow_light, else the
	default) and the default (HALO_LT2_OBJECT_GLOW_LIGHT in its place) */
	float glow_light[MATERIALS_MOST], glow_light_default;
	/* each material's host-side relief parameters: parallax, relief_bump, relief_ao */
	float relief[MATERIALS_MOST][3];
	/* CPU-measured model cubemap blur & tint cache (matching lt2_reflect_cube_mean.comp) */
	uint64_t cube_version[XGPU_WORLD_RT_TEXTURES];
	float cube_r[XGPU_WORLD_RT_TEXTURES];
	uint32_t cube_tint[XGPU_WORLD_RT_TEXTURES];
	/* Scenery / FP weapon family & profile classification (packed into canonical PbrMaterial header) */
	uint8_t scenery_family[MATERIALS_MOST];
	uint8_t scenery_profile[MATERIALS_MOST];
	uint32_t map_biome;
	int is_campaign;
	int is_multiplayer;
	uint32_t scenery_gen;
	/* Domain-specific generation counters so late weapons, actors, vehicles,
	   and non-world props never rebuild terrain, refit rocks, leak rt_hit_buffer,
	   or trigger mid-play glow / beach-mask rebakes. */
	uint32_t terrain_gen;
	uint32_t arch_gen;
	uint64_t evals_serial;
	int pbr_dirty;
	/* Canonical 128-byte PbrMaterial table (xgpu_pbr_material_abi.h, 512 KB GPU buffer) */
	struct xgpu_pbr_material pbr[PBR_MATERIALS_MAX];
	uint8_t pbr_synthetic[PBR_MATERIALS_MAX];
	uint16_t pbr_synth_albedo[PBR_MATERIALS_MAX];
	uint16_t pbr_synth_norm[PBR_MATERIALS_MAX];
	uint16_t pbr_synth_orm[PBR_MATERIALS_MAX];
	uint8_t pbr_synth_family[PBR_MATERIALS_MAX];
	uint16_t pbr_reconstruct_albedo[PBR_MATERIALS_MAX];
	uint16_t pbr_reconstruct_norm[PBR_MATERIALS_MAX];
	struct xgpu_pbr_eval_input pbr_eval[PBR_MATERIALS_MAX];
	uint8_t pbr_eval_mask[PBR_MATERIALS_MAX];
	uint32_t default_slots[4]; /* 0:2d, 1:add, 2:detail, 3:bump */
	int pbr_buffer_dirty;
	struct xgpu_vulkan_buffer *pbr_buffer;
} materials;

/* a path as the table and the game are compared: lower case, forward
slashes */
static void materials_fold(char *path)
{
	for (; *path; path++)
		*path = *path == '\\' ? '/' : (char)tolower((unsigned char)*path);
}

static char *materials_trim(char *text)
{
	char *end;

	while (*text == ' ' || *text == '\t')
		text++;
	end = text + strlen(text);
	while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		*--end = 0;
	return text;
}

/* the table's text read (the form tools/lt2_materials.py checks: tables of
a quoted path, keys of the fields, numbers); what does not fit said and left
out. The entries' count */
static int materials_parse(const char *text, const char *source)
{
	char *copy = strdup(text), *line, *next;
	struct materials_entry *entry = NULL;
	int number = 0;

	if (!copy)
		return 0;
	for (line = copy; line; line = next)
	{
		char *at;

		next = strchr(line, '\n');
		if (next)
			*next++ = 0;
		number++;
		line = materials_trim(line);
		if (!*line || *line == '#')
			continue;
		if (*line == '[')
		{
			char quote, *end, **grown;

			at = materials_trim(line + 1);
			quote = *at;
			end = (quote == '"' || quote == '\'') ? strchr(at + 1, quote) : NULL;
			if (!end || !strchr(end, ']'))
			{
				host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: a table's name is a quoted path", source,
					number);
				entry = NULL;
				continue;
			}
			*end = 0;
			grown = realloc(materials.entries, sizeof(*materials.entries) * (size_t)(materials.entry_count + 1));
			if (!grown)
				break;
			materials.entries = (struct materials_entry *)grown;
			entry = &materials.entries[materials.entry_count++];
			memset(entry, 0, sizeof(*entry));
			entry->glow_light = -1.0f;
			entry->path = strdup(at + 1);
			if (entry->path)
				materials_fold(entry->path);
			continue;
		}
		at = strchr(line, '=');
		if (!at || !entry)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: not a field of a shader's table", source, number);
			continue;
		}
		*at = 0;
		{
			char *key = materials_trim(line), *value = materials_trim(at + 1), *end;
			double read;
			int field;

			/* (an entry's reason: why it is there, for its readers alone) */
			if (!strcmp(key, "reason"))
				continue;
			if (!strcmp(key, "pt_use_tag_power"))
			{
				char *comment = strchr(value, '#');

				if (comment)
					*comment = 0;
				value = materials_trim(value);
				if (!strcmp(value, "true"))
					entry->set |= MATERIALS_PT_TAG_POWER;
				else if (!strcmp(value, "false"))
					entry->set &= ~MATERIALS_PT_TAG_POWER;
				else
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: pt_use_tag_power expects true or false", source, number);
				continue;
			}
			if (!strcmp(key, "rubber_metal"))
			{
				char *comment = strchr(value, '#');

				if (comment)
					*comment = 0;
				value = materials_trim(value);
				if (!strcmp(value, "true"))
					entry->set |= MATERIALS_RUBBER_METAL;
				else if (!strcmp(value, "false"))
					entry->set &= ~MATERIALS_RUBBER_METAL;
				else
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: rubber_metal expects true or false", source, number);
				continue;
			}
			if (!strcmp(key, "specular_tint"))
			{
				float rgb[3];
				char *comment = strchr(value, '#');

				if (comment)
					*comment = 0;
				value = materials_trim(value);
				if (sscanf(value, "[ %f , %f , %f ]", &rgb[0], &rgb[1], &rgb[2]) == 3 &&
					rgb[0] >= 0.0f && rgb[0] <= 1.0f &&
					rgb[1] >= 0.0f && rgb[1] <= 1.0f &&
					rgb[2] >= 0.0f && rgb[2] <= 1.0f)
				{
					uint32_t r8 = (uint32_t)(rgb[0] * 255.0f + 0.5f) & 255u;
					uint32_t g8 = (uint32_t)(rgb[1] * 255.0f + 0.5f) & 255u;
					uint32_t b8 = (uint32_t)(rgb[2] * 255.0f + 0.5f) & 255u;

					entry->set = (entry->set & 0x3ffu) | MATERIALS_SPECULAR_TINT;
					entry->spec_tint_rgba8 = r8 | (g8 << 8u) | (b8 << 16u) | (255u << 24u);
				}
				else
				{
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: specular_tint expects [r, g, b] in 0..1", source, number);
				}
				continue;
			}
			/* Offline trials can set the second roughness endpoint in a replacement
			table. An explicit tint owns the same bits and always wins. */
			if (!strcmp(key, "pt_recess"))
			{
				read = strtod(value, &end);
				end = materials_trim(end);
				if (end == value || (*end && *end != '#') || !(read >= 0.0 && read <= 1.0))
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: invalid pt_recess", source, number);
				else if (!(entry->set & MATERIALS_SPECULAR_TINT))
					entry->set = (entry->set & 0x3ffu) | 0x80000000u | ((uint32_t)(read * 255.0 + 0.5) << 10);
				continue;
			}
			/* (an object's glow's light over what it draws: host side) */
			if (!strcmp(key, "glow_light"))
			{
				read = strtod(value, &end);
				end = materials_trim(end);
				if (end == value || (*end && *end != '#') || read < 0.0)
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: glow_light = %s left out (0 or more)",
						source, number, value);
				else
					entry->glow_light = (float)read;
				continue;
			}
			/* (model relief mapping: host side, passed via draw.material_view.xyz) */
			if (!strcmp(key, "parallax") || !strcmp(key, "relief_bump") || !strcmp(key, "relief_ao"))
			{
				double limit = !strcmp(key, "parallax") ? 0.1 : !strcmp(key, "relief_bump") ? 2.0 : 1.0;

				read = strtod(value, &end);
				end = materials_trim(end);
				if (end == value || (*end && *end != '#') || read < 0.0 || read > limit)
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: %s = %s left out (0 to %g)",
						source, number, key, value, limit);
				else if (!strcmp(key, "parallax"))
					entry->parallax = (float)read;
				else if (!strcmp(key, "relief_bump"))
					entry->relief_bump = (float)read;
				else
					entry->relief_ao = (float)read;
				continue;
			}
			for (field = 0; field < MATERIALS_FIELDS && strcmp(key, materials_fields[field]); field++)
				;
			read = strtod(value, &end);
			end = materials_trim(end);
			if (field == MATERIALS_FIELDS || end == value || (*end && *end != '#') || read < 0.0 ||
				(field != 1 && field != 2 && field != 3 && read > 1.0))
			{
				host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: %s = %s left out (the fields: roughness, "
					"reflectance, body, bump_scale 0 to 1, reflection_scale, highlight_scale, emission_scale 0 or more)", source, number, key, value);
				continue;
			}
			entry->set |= 1u << field;
			entry->values[field] = (float)read;
		}
	}
	free(copy);
	return materials.entry_count;
}

/* the table read once: HALO_LT2_MATERIALS's file where given, else the
embedded one */
static void materials_read(void)
{
	const char *path = getenv("HALO_LT2_MATERIALS");

	if (materials.read)
		return;
	materials.read = 1;
	materials.map_biome = UINT32_MAX;
	{
		const char *light = getenv("HALO_LT2_OBJECT_GLOW_LIGHT");

		materials.glow_light_default = light && *light && atof(light) >= 0.0 ? (float)atof(light) :
			XGPU_VULKAN_LT2_OBJECT_GLOW_LIGHT;
	}
	materials.logging = getenv("HALO_LT2_MATERIALS_LOG") && atoi(getenv("HALO_LT2_MATERIALS_LOG")) > 0;
	if (path && *path)
	{
		FILE *file = fopen(path, "rb");
		char *text = NULL;
		long size = -1;

		if (file && !fseek(file, 0, SEEK_END) && (size = ftell(file)) >= 0 && !fseek(file, 0, SEEK_SET) &&
			(text = malloc((size_t)size + 1)) && fread(text, 1, (size_t)size, file) == (size_t)size)
		{
			text[size] = 0;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: %d shaders' entries from %s", materials_parse(text, path),
				path);
		}
		else
			host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s cannot be read: the embedded table in its place", path);
		free(text);
		if (file)
			fclose(file);
		if (materials.entry_count)
			return;
	}
	materials_parse(lt2_materials_table, "port/assets/rt/materials.toml");
	/* An explicit replacement file above always wins. */
	{
		const char *mode = getenv("HALO_PT_MATERIAL_MODE");

		if (mode && (!strcmp(mode, "1") || !strcmp(mode, "2")))
			materials.finish_mode = atoi(mode);
	}
}

/* simple '*' wildcard matcher (every '*' matches zero or more characters,
including '/') */
static int materials_glob_match(const char *pattern, const char *text)
{
	const char *star = NULL, *retry = NULL;

	while (*text)
	{
		if (*pattern == '*')
		{
			star = ++pattern;
			retry = text;
		}
		else if (*pattern == *text)
		{
			pattern++;
			text++;
		}
		else if (star)
		{
			pattern = star;
			text = ++retry;
		}
		else
			return 0;
	}
	while (*pattern == '*')
		pattern++;
	return *pattern == 0;
}

static float materials_clampf(float x, float lo, float hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

static float materials_smoothstep(float edge0, float edge1, float x)
{
	float t = materials_clampf((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);

	return t * t * (3.0f - 2.0f * t);
}

static int materials_readable(uint32_t address, uint32_t size)
{
	uint64_t page = host_page_size();
	uint64_t first = address & ~(page - 1u), last = ((uint64_t)address + size + page - 1u) & ~(page - 1u);

	if (!address || last > 0xffffffffu)
		return 0;
#ifdef HALO_GUEST_BASE
	{
		uint32_t start, end;

		return host_memory_readable_extent(address, size, (uint32_t)first, (uint32_t)last, &start, &end) != 0;
	}
#else
	if ((uint64_t)address >= HALO_GUEST_WINDOW_BASE &&
		(uint64_t)address + size <= (uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE)
		return 1;
	if (host_low_owns(host_address((uint32_t)first), (size_t)(last - first)))
		return 1;
	{
		unsigned char residency[64];
		uint64_t at;

		for (at = first; at < last; at += page * sizeof(residency))
		{
			uint64_t length = last - at < page * sizeof(residency) ? last - at : page * sizeof(residency);

			if (mincore(host_pointer((uint32_t)at), (size_t)length, residency) != 0)
				return 0;
		}
		return 1;
	}
#endif
}

static void materials_texel_rgb(DWORD argb, uint32_t channels, float out[3])
{
	float rgba[4];

	rgba[0] = (float)((argb >> 16u) & 255u) * (1.0f / 255.0f);
	rgba[1] = (float)((argb >> 8u) & 255u) * (1.0f / 255.0f);
	rgba[2] = (float)(argb & 255u) * (1.0f / 255.0f);
	rgba[3] = (float)((argb >> 24u) & 255u) * (1.0f / 255.0f);
	if (channels & 0x100u)
	{
		out[0] = rgba[channels & 3u];
		out[1] = rgba[(channels >> 2u) & 3u];
		out[2] = rgba[(channels >> 4u) & 3u];
	}
	else
	{
		out[0] = rgba[0];
		out[1] = rgba[1];
		out[2] = rgba[2];
	}
}

static void materials_sample_cube(const DWORD *faces_argb, uint32_t width, uint32_t height, uint32_t channels,
	float dx, float dy, float dz, float out[3])
{
	float ax = fabsf(dx), ay = fabsf(dy), az = fabsf(dz);
	float sc, tc, ma, inv_ma, u, v, fx, fy, tx, ty;
	int face, x0, y0, x1, y1, c;
	const DWORD *pixels;
	float c00[3], c10[3], c01[3], c11[3];

	if (ax >= ay && ax >= az)
	{
		face = dx >= 0.0f ? 0 : 1;
		ma = ax;
		sc = dx >= 0.0f ? -dz : dz;
		tc = -dy;
	}
	else if (ay >= az)
	{
		face = dy >= 0.0f ? 2 : 3;
		ma = ay;
		sc = dx;
		tc = dy >= 0.0f ? dz : -dz;
	}
	else
	{
		face = dz >= 0.0f ? 4 : 5;
		ma = az;
		sc = dz >= 0.0f ? dx : -dx;
		tc = -dy;
	}
	inv_ma = 1.0f / (ma > 1.0e-6f ? ma : 1.0e-6f);
	u = 0.5f * (sc * inv_ma + 1.0f);
	v = 0.5f * (tc * inv_ma + 1.0f);
	fx = u * (float)width - 0.5f;
	fy = v * (float)height - 0.5f;
	x0 = (int)floorf(fx);
	y0 = (int)floorf(fy);
	tx = fx - (float)x0;
	ty = fy - (float)y0;
	x1 = x0 + 1;
	y1 = y0 + 1;
	if (x0 < 0)
		x0 = 0;
	else if (x0 >= (int)width)
		x0 = (int)width - 1;
	if (x1 < 0)
		x1 = 0;
	else if (x1 >= (int)width)
		x1 = (int)width - 1;
	if (y0 < 0)
		y0 = 0;
	else if (y0 >= (int)height)
		y0 = (int)height - 1;
	if (y1 < 0)
		y1 = 0;
	else if (y1 >= (int)height)
		y1 = (int)height - 1;
	pixels = faces_argb + (size_t)face * (size_t)width * (size_t)height;
	materials_texel_rgb(pixels[(size_t)y0 * width + (size_t)x0], channels, c00);
	materials_texel_rgb(pixels[(size_t)y0 * width + (size_t)x1], channels, c10);
	materials_texel_rgb(pixels[(size_t)y1 * width + (size_t)x0], channels, c01);
	materials_texel_rgb(pixels[(size_t)y1 * width + (size_t)x1], channels, c11);
	for (c = 0; c < 3; c++)
	{
		float top = c00[c] + (c10[c] - c00[c]) * tx;
		float bot = c01[c] + (c11[c] - c01[c]) * tx;

		out[c] = materials_clampf(top + (bot - top) * ty, 0.0f, 1.0f);
	}
}

/* Measure a model cubemap's angular blur (cube_r) and perceptual hue/weight tint (cube_tint)
on CPU, matching lt/lt2_reflect_cube_mean.comp (own.cube.y == 1u) with zero GPU stalls. */
static int materials_measure_cube_cpu(uint32_t slot, float *out_r, uint32_t *out_tint)
{
	const struct xgpu_stream_texture_stage *stage = xgpu_vulkan_rt_texture_stage(slot);
	const uint32_t *header;
	uint32_t data, format_word, size_word, address, width, height;
	int palettized;
	const D3DCOLOR *palette;
	struct xgpu_texture_description desc;
	unsigned long face_size, level, mip_offset, mip_bytes, face;
	uint64_t total_size;
	const unsigned char *base;
	size_t face_texels;
	DWORD *faces_argb;
	float first = 0.0f, second = 0.0f, rgb_sum[3] = { 0.0f, 0.0f, 0.0f };
	float differences[8];
	uint32_t k;
	int a;
	float mean, variance, angle, alpha, roughness;
	float mean_rgb[3], mx, mn, sat, hue[3], weight;
	uint32_t r8, g8, b8, a8;

	*out_r = 0.0f;
	*out_tint = 0u;
	if (!stage || stage->source != XGPU_STREAM_SOURCE_TEXTURE || !stage->resource ||
		!materials_readable(stage->resource, 5u * sizeof(uint32_t)))
		return 0;
	header = host_pointer(stage->resource);
	if (!header || !header[1])
		return 0;
	data = header[1];
	format_word = stage->resource_format;
	size_word = stage->resource_size;
	xgpu_texture_describe(format_word, size_word, &desc);
	if (!desc.cube_map || !xgpu_texture_size_supported(&desc) || !desc.width || !desc.height || !desc.levels)
		return 0;
	face_size = xgpu_texture_face_size(&desc);
	total_size = (uint64_t)face_size * 6u;
	address = HALO_GUEST_WINDOW_BASE | data;
	if (!total_size || address < HALO_GUEST_WINDOW_BASE ||
		(uint64_t)address + total_size > (uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE ||
		!materials_readable(address, (uint32_t)total_size))
		return 0;
	base = host_pointer(address);
	if (!base)
		return 0;
	palettized = ((format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == PT_MAT_FORMAT_PALETTIZED;
	palette = palettized && materials_readable(stage->palette, 256u * sizeof(D3DCOLOR)) ?
		host_pointer(stage->palette) : NULL;
	level = 0;
	while (level + 1u < desc.levels && xgpu_texture_level_dimension(desc.width, level) > 64ul)
		level++;
	width = (uint32_t)xgpu_texture_level_dimension(desc.width, level);
	height = (uint32_t)xgpu_texture_level_dimension(desc.height, level);
	mip_offset = xgpu_texture_level_offset(&desc, level);
	mip_bytes = xgpu_texture_level_size(&desc, level);
	if (!width || !height || !mip_bytes || mip_offset + mip_bytes > face_size)
		return 0;
	face_texels = (size_t)width * (size_t)height;
	faces_argb = malloc(6u * face_texels * sizeof(DWORD));
	if (!faces_argb)
		return 0;
	for (face = 0; face < 6u; face++)
	{
		const unsigned char *face_src = base + face * face_size + mip_offset;
		DWORD *face_dst = faces_argb + face * face_texels;

		if (desc.compressed)
			xgpu_texture_decode_dxt(&desc, level, face_src, face_dst);
		else if (!xgpu_texture_decode_level(&desc, level, face_src, palette, face_dst))
		{
			free(faces_argb);
			return 0;
		}
	}
	memset(differences, 0, sizeof(differences));
	for (k = 0; k < 1024u; k++)
	{
		float z = 1.0f - (2.0f * (float)k + 1.0f) * (1.0f / 1024.0f);
		float r = sqrtf(fmaxf(1.0f - z * z, 0.0f));
		float phi = 2.39996323f * (float)k;
		float dx = r * cosf(phi), dy = r * sinf(phi), dz = z;
		float col[3], seen;
		float a0x, a0y, a0z, a0_inv, b0x, b0y, b0z;
		float turn, ct, st, acx, acy, acz;

		materials_sample_cube(faces_argb, width, height, stage->target, dx, dy, dz, col);
		rgb_sum[0] += col[0];
		rgb_sum[1] += col[1];
		rgb_sum[2] += col[2];
		seen = 0.2126f * col[0] + 0.7152f * col[1] + 0.0722f * col[2];
		first += seen;
		second += seen * seen;
		if (fabsf(dz) < 0.9f)
		{
			a0x = dy;
			a0y = -dx;
			a0z = 0.0f;
		}
		else
		{
			a0x = 0.0f;
			a0y = dz;
			a0z = -dy;
		}
		a0_inv = 1.0f / sqrtf(fmaxf(a0x * a0x + a0y * a0y + a0z * a0z, 1.0e-24f));
		a0x *= a0_inv;
		a0y *= a0_inv;
		a0z *= a0_inv;
		b0x = dy * a0z - dz * a0y;
		b0y = dz * a0x - dx * a0z;
		b0z = dx * a0y - dy * a0x;
		turn = 0.7548777f * (float)k * 6.2831853f;
		ct = cosf(turn);
		st = sinf(turn);
		acx = a0x * ct + b0x * st;
		acy = a0y * ct + b0y * st;
		acz = a0z * ct + b0z * st;
		for (a = 0; a < 8; a++)
		{
			float t = 0.01f * (float)(1u << (unsigned)a);
			float c_ang = cosf(t), s_ang = sinf(t);
			float there_col[3], there, diff;

			materials_sample_cube(faces_argb, width, height, stage->target,
				dx * c_ang + acx * s_ang, dy * c_ang + acy * s_ang, dz * c_ang + acz * s_ang, there_col);
			there = 0.2126f * there_col[0] + 0.7152f * there_col[1] + 0.0722f * there_col[2];
			diff = seen - there;
			differences[a] += diff * diff;
		}
	}
	free(faces_argb);
	mean = first * (1.0f / 1024.0f);
	variance = fmaxf(second * (1.0f / 1024.0f) - mean * mean, 0.0f);
	angle = 0.01f * 128.0f;
	if (variance > 1.0e-6f)
	{
		float before = 0.0f, before_t = 0.0f;

		for (a = 0; a < 8; a++)
		{
			float s = differences[a] * (1.0f / 1024.0f);
			float t = 0.01f * (float)(1u << (unsigned)a);

			if (s >= variance)
			{
				if (a == 0)
					angle = t;
				else
				{
					float frac = materials_clampf((variance - before) / fmaxf(s - before, 1.0e-12f), 0.0f, 1.0f);

					angle = exp2f(log2f(before_t) + (log2f(t) - log2f(before_t)) * frac);
				}
				break;
			}
			before = s;
			before_t = t;
		}
	}
	alpha = angle / 1.665f / 1.41421356f;
	roughness = variance > 1.0e-6f ? materials_clampf(sqrtf(alpha), 0.0f, 1.0f) : 1.0f;
	if (variance > 1.0e-6f)
	{
		float ss = materials_smoothstep(0.14f, 0.50f, roughness);

		roughness = roughness * 0.55f * (1.0f - ss) + roughness * ss;
	}
	*out_r = fmaxf(roughness, 1.0e-3f);
	mean_rgb[0] = fmaxf(rgb_sum[0] * (1.0f / 1024.0f), 0.0f);
	mean_rgb[1] = fmaxf(rgb_sum[1] * (1.0f / 1024.0f), 0.0f);
	mean_rgb[2] = fmaxf(rgb_sum[2] * (1.0f / 1024.0f), 0.0f);
	mx = fmaxf(mean_rgb[0], fmaxf(mean_rgb[1], mean_rgb[2]));
	mn = fminf(mean_rgb[0], fminf(mean_rgb[1], mean_rgb[2]));
	sat = mx > 1.0e-4f ? (mx - mn) / mx : 0.0f;
	if (mx > 1.0e-4f)
	{
		hue[0] = fmaxf(materials_clampf(mean_rgb[0] / mx, 0.0f, 1.0f), 0.25f);
		hue[1] = fmaxf(materials_clampf(mean_rgb[1] / mx, 0.0f, 1.0f), 0.25f);
		hue[2] = fmaxf(materials_clampf(mean_rgb[2] / mx, 0.0f, 1.0f), 0.25f);
	}
	else
	{
		hue[0] = hue[1] = hue[2] = 1.0f;
	}
	weight = materials_smoothstep(0.42f, 0.72f, sat);
	r8 = (uint32_t)floorf(materials_clampf(hue[0], 0.0f, 1.0f) * 255.0f + 0.5f) & 255u;
	g8 = (uint32_t)floorf(materials_clampf(hue[1], 0.0f, 1.0f) * 255.0f + 0.5f) & 255u;
	b8 = (uint32_t)floorf(materials_clampf(hue[2], 0.0f, 1.0f) * 255.0f + 0.5f) & 255u;
	a8 = (uint32_t)floorf(materials_clampf(weight, 0.0f, 1.0f) * 255.0f + 0.5f) & 255u;
	*out_tint = r8 | (g8 << 8u) | (b8 << 16u) | (a8 << 24u);
	return 1;
}

static int materials_update_cubes(void)
{
	uint32_t slot;
	int changed = 0;

	for (slot = 1u; slot < XGPU_WORLD_RT_TEXTURES; slot++)
	{
		uint64_t version = xgpu_vulkan_rt_cube_version(slot);

		if (version == materials.cube_version[slot])
			continue;
		materials.cube_version[slot] = version;
		if (!version)
		{
			if (materials.cube_r[slot] != 0.0f || materials.cube_tint[slot] != 0u)
			{
				materials.cube_r[slot] = 0.0f;
				materials.cube_tint[slot] = 0u;
				changed = 1;
			}
		}
		else
		{
			float r = 0.0f;
			uint32_t tint = 0u;

			(void)materials_measure_cube_cpu(slot, &r, &tint);
			if (r != materials.cube_r[slot] || tint != materials.cube_tint[slot])
			{
				materials.cube_r[slot] = r;
				materials.cube_tint[slot] = tint;
				changed = 1;
			}
		}
	}
	return changed;
}

/* IEEE-754 float32 -> float16 (round-to-nearest-even; clamps finite overflow to 65504.0). */
static uint16_t pbr_f32_to_f16(float value)
{
	uint32_t bits, sign, exp, mant;

	memcpy(&bits, &value, sizeof(bits));
	sign = (bits >> 16u) & 0x8000u;
	exp = (bits >> 23u) & 0xFFu;
	mant = bits & 0x007FFFFFu;
	if (exp == 255u)
	{
		if (mant != 0u)
			return (uint16_t)(sign | 0x7E00u | (mant >> 13u));
		return (uint16_t)(sign | 0x7C00u);
	}
	if (exp > 142u)
		return (uint16_t)(sign | 0x7BFFu);
	if (exp < 113u)
	{
		uint32_t shift, sub, rem, half;

		if (exp < 102u)
			return (uint16_t)sign;
		mant |= 0x00800000u;
		shift = 126u - exp; /* 14..24 */
		sub = mant >> shift;
		rem = mant & ((1u << shift) - 1u);
		half = 1u << (shift - 1u);
		if (rem > half || (rem == half && (sub & 1u) != 0u))
			sub++;
		return (uint16_t)(sign | sub);
	}
	{
		uint32_t h_exp = (exp - 112u) << 10u;
		uint32_t h_mant = mant >> 13u;
		uint32_t rem = mant & 0x1FFFu;
		uint32_t h = h_exp | h_mant;

		if (rem > 0x1000u || (rem == 0x1000u && (h_mant & 1u) != 0u))
			h++;
		if (h >= 0x7C00u)
			h = 0x7BFFu;
		return (uint16_t)(sign | h);
	}
}

static uint32_t pbr_pack_f16x2(float lo, float hi)
{
	return (uint32_t)pbr_f32_to_f16(lo) | ((uint32_t)pbr_f32_to_f16(hi) << 16u);
}

static float pbr_f16_to_f32(uint16_t h)
{
	uint32_t sign = ((uint32_t)(h & 0x8000u)) << 16u;
	uint32_t exp = (uint32_t)((h >> 10u) & 0x1Fu);
	uint32_t mant = (uint32_t)(h & 0x03FFu);
	uint32_t bits;
	float out;

	if (exp == 0u)
	{
		if (mant == 0u)
			bits = sign;
		else
		{
			exp = 1u;
			while ((mant & 0x0400u) == 0u)
			{
				mant <<= 1u;
				exp--;
			}
			mant &= 0x03FFu;
			bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
		}
	}
	else if (exp == 31u)
		bits = sign | 0x7F800000u | (mant << 13u);
	else
		bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
	memcpy(&out, &bits, sizeof(out));
	return out;
}

static void pbr_d3d_to_rgba(uint32_t argb, float out[4])
{
	out[0] = (float)((argb >> 16u) & 255u) * (1.0f / 255.0f);
	out[1] = (float)((argb >> 8u) & 255u) * (1.0f / 255.0f);
	out[2] = (float)(argb & 255u) * (1.0f / 255.0f);
	out[3] = (float)((argb >> 24u) & 255u) * (1.0f / 255.0f);
}

static uint32_t pbr_d3d_to_rgba8_rlow(uint32_t argb)
{
	uint32_t r = (argb >> 16u) & 255u;
	uint32_t g = (argb >> 8u) & 255u;
	uint32_t b = argb & 255u;
	uint32_t a = (argb >> 24u) & 255u;

	return r | (g << 8u) | (b << 16u) | (a << 24u);
}

static float pbr_gamma22_to_lin(float c)
{
	float clamped = materials_clampf(c, 0.0f, 1.0f);

	return clamped > 0.0f ? powf(clamped, 2.2f) : 0.0f;
}

static void pbr_linearize_model_f0(const float tint_gamma[3], float brightness, float out_lin[3])
{
	float r = materials_clampf(tint_gamma[0], 0.0f, 1.0f);
	float g = materials_clampf(tint_gamma[1], 0.0f, 1.0f);
	float b = materials_clampf(tint_gamma[2], 0.0f, 1.0f);
	float mx = fmaxf(r, fmaxf(g, b));
	float br = materials_clampf(brightness, 0.0f, 1.0f);
	float br_lin = br > 0.0f ? powf(br, 2.2f) : 0.0f;

	if (mx > 1.0e-4f && br_lin > 0.0f)
	{
		float base = powf(mx, 2.2f) * br_lin;

		out_lin[0] = materials_clampf(base * powf(r / mx, 1.35f), 0.0f, 1.0f);
		out_lin[1] = materials_clampf(base * powf(g / mx, 1.35f), 0.0f, 1.0f);
		out_lin[2] = materials_clampf(base * powf(b / mx, 1.35f), 0.0f, 1.0f);
	}
	else
	{
		out_lin[0] = out_lin[1] = out_lin[2] = 0.0f;
	}
}

static uint32_t pbr_strip_default(uint32_t slot, uint32_t def_a, uint32_t def_b)
{
	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
		return 0u;
	if ((def_a && slot == def_a) || (def_b && slot == def_b))
		return 0u;
	return slot;
}

static void pbr_fold_name(const char *src, char *dst, size_t dst_size)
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

/* Strictly opaque woody/stem/trunk/bark/branch/log/root parts never get PBR_SURF_FOLIAGE_THIN
 * (docs/asset-handoff-spec.md §3: leaf tissue only; alpha coverage remains independent). */
static int pbr_is_woody_or_stem(const char *folded)
{
	const char *slash, *leaf;

	if (!folded || !folded[0])
		return 0;
	if (strstr(folded, "fallentrunk") != NULL ||
		strstr(folded, "_stump") != NULL ||
		strstr(folded, "/stump") != NULL ||
		strstr(folded, "tree_desert_dead") != NULL)
		return 1;
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	if (strstr(leaf, "bark") != NULL ||
		strstr(leaf, "trunk") != NULL ||
		strstr(leaf, "stump") != NULL ||
		strstr(leaf, "stem") != NULL ||
		strstr(leaf, "wood") != NULL ||
		strstr(leaf, "branch") != NULL ||
		strstr(leaf, "root") != NULL)
		return 1;
	if (strstr(leaf, "log") != NULL &&
		strstr(leaf, "logo") == NULL &&
		strstr(leaf, "holog") == NULL &&
		strstr(leaf, "halog") == NULL)
		return 1;
	return 0;
}

/* Energy-conserving thin-sheet foliage transmitted diffuse share:
 *   0.36 = grass (procedural grass blades & grass cards)
 *   0.34 = shrubs / ferns / deciduous broadleaf canopies (tree_leafy*, fern*, bush*, shrub*, broadleaf*)
 *   0.28 = palm fronds (palm*, frond*)
 *   0.18 = pine / conifer needles (pine*, conifer*, needle*)
 *   0.00 = opaque (stems, bark, trunks, logs, branches, roots, non-leaf materials, solid terrain) */
static float pbr_foliage_species_trans(const char *folded, uint32_t astra_fam,
	uint32_t domain, int two_sided_alpha_model)
{
	const char *scope, *sc_pos, *slash;
	int is_flora_leaf = (astra_fam == XGPU_SCENERY_FAMILY_FLORA_LEAF);

	if (astra_fam != 0u && !is_flora_leaf)
		return 0.0f;
	if (folded && folded[0] && pbr_is_woody_or_stem(folded))
		return 0.0f;
	if (domain == PBR_DOMAIN_SWAT || domain == PBR_DOMAIN_SGLA)
		return 0.0f;
	if (!folded || !folded[0])
		return (is_flora_leaf || two_sided_alpha_model) ? 0.34f : 0.0f;

	/* Scope species matching to scenery/... subtree if present, else shader basename,
	 * so map folder names (e.g. levels/grasslands/...) never pollute classification. */
	sc_pos = strstr(folded, "scenery/");
	if (sc_pos)
		scope = sc_pos;
	else
	{
		slash = strrchr(folded, '/');
		scope = slash ? (slash + 1) : folded;
	}

	/* 1. Pine / conifer / needles -> 18% (before generic 'leaf'/'leaves' since Halo CE tags
	 *    pine foliage as tree_pine_leaves / tree_pine_snow_leaves). */
	if (strstr(scope, "pine") != NULL ||
		strstr(scope, "conifer") != NULL ||
		strstr(scope, "needle") != NULL ||
		strstr(scope, "spruce") != NULL ||
		strstr(scope, "cedar") != NULL)
	{
		if (is_flora_leaf || two_sided_alpha_model || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_CUTOUT)
			return 0.18f;
	}

	/* 2. Palm fronds -> 28% (before generic 'leaf'/'leaves'). */
	if (strstr(scope, "palm") != NULL)
	{
		if (is_flora_leaf || two_sided_alpha_model || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_CUTOUT)
			return 0.28f;
	}

	/* 3. Grass cards -> 36% (never solid opaque BSP terrain ground). */
	if ((is_flora_leaf || two_sided_alpha_model || domain != PBR_DOMAIN_SENV) &&
		(strstr(scope, "grass") != NULL ||
		 strstr(scope, "reed") != NULL ||
		 strstr(scope, "sedge") != NULL ||
		 strstr(scope, "tuft") != NULL ||
		 strstr(scope, "weed") != NULL))
		return 0.36f;

	/* 4. Ferns -> 34% (before generic 'frond' so fern_frond stays 0.34). */
	if (strstr(scope, "fern") != NULL)
	{
		if (is_flora_leaf || two_sided_alpha_model || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_CUTOUT)
			return 0.34f;
	}

	/* 5. Non-fern fronds -> 28%. */
	if (strstr(scope, "frond") != NULL)
	{
		if (is_flora_leaf || two_sided_alpha_model || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_CUTOUT)
			return 0.28f;
	}

	/* 6. Shrubs / deciduous broadleaf canopies / leafy foliage -> 34%. */
	if (is_flora_leaf ||
		strstr(scope, "tree_leafy") != NULL ||
		strstr(scope, "leafy") != NULL ||
		strstr(scope, "broadleaf") != NULL ||
		strstr(scope, "leaves") != NULL ||
		strstr(scope, "leaf") != NULL ||
		strstr(scope, "bush") != NULL ||
		strstr(scope, "shrub") != NULL ||
		strstr(scope, "foliage") != NULL ||
		strstr(scope, "plant") != NULL ||
		strstr(scope, "vine") != NULL ||
		strstr(scope, "ivy") != NULL ||
		strstr(scope, "hedge") != NULL ||
		strstr(scope, "canopy") != NULL ||
		strstr(scope, "sapling") != NULL ||
		strstr(scope, "bramble") != NULL)
	{
		if (is_flora_leaf || two_sided_alpha_model || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_CUTOUT)
			return 0.34f;
	}

	return 0.0f;
}

static int pbr_is_casing_material(const char *folded_name)
{
	if (!folded_name || !folded_name[0])
		return 0;
	return strcmp(folded_name, "effects/particles/solid/casing h ar bullet") == 0 ||
		strcmp(folded_name, "effects/particles/solid/casing h pistol") == 0 ||
		strcmp(folded_name, "effects/particles/solid/casing h shotgun") == 0 ||
		strcmp(folded_name, "vehicles/warthog/warthog gun casing par") == 0;
}

/* Bake one canonical 128-byte struct xgpu_pbr_material (xgpu_pbr_material_abi.h).
 * Never clobbers synthetic entries (e.g. terrain clutter 4080..4083) and preserves Track 4
 * synth normal/ORM bindless slot attachments across re-bakes. */
static void materials_bake_canonical_pbr_one(uint32_t mid)
{
	struct xgpu_pbr_material out;
	const struct materials_curated *cur;
	const struct xgpu_pbr_eval_input *ev;
	char folded_name[256];
	uint8_t ev_mask;
	int has_mat, has_eval, legacy_eval_ok = 0;
	int is_woody = 0, two_sided_alpha_model = 0;
	uint32_t set, eval_bits = 0u, eval_cls = 0u, mat_kind = 0u, mat_flags = 0u;
	uint32_t legacy_bits = 0u, legacy_cube = 0u;
	float legacy_perp_a = 0.0f, legacy_para_a = 0.0f;
	float spec_bright = 0.0f, para_bright = 0.0f;
	uint32_t domain = PBR_DOMAIN_NONE, surf = PBR_SURF_OPAQUE, subtype = 0u;
	uint32_t astra_fam = 0u, astra_prof = 0u, combiner = 0u, trans_mode = 0u;
	uint32_t flags = 0u;
	uint32_t def_2d, def_add, def_det, def_bmp;
	uint32_t albedo_slot = 0u, detail_slot = 0u, detail2_slot = 0u, micro_slot = 0u;
	uint32_t normal_slot = 0u, orm_slot = 0u, multi_slot = 0u, illum_slot = 0u;
	uint32_t cube_slot = 0u, alpha_slot = 0u;
	float f0_perp_lin[3] = { 0.0f, 0.0f, 0.0f };
	float f0_para_lin[3] = { 0.0f, 0.0f, 0.0f };
	float base_tint_lin[3] = { 1.0f, 1.0f, 1.0f };
	float base_roughness = 1.0f, cube_r = 0.0f, ior = 1.5f;
	float curated_rough = -1.0f, curated_refl = -1.0f;
	float emission_scale = 1.0f, body = 0.0f, bump_scale = 1.0f, foliage_trans = 0.0f;
	float alpha_cutoff = 127.0f / 255.0f;
	float emit_rad[3] = { 0.0f, 0.0f, 0.0f };
	float radiosity_power = 0.0f;
	const struct rt_handoff_material_record *handoff_mat = NULL;
	uint32_t spec_tint = 0u, cube_tint = 0u;
	uint32_t plasma_on = 0u, plasma_off = 0u, channel_flags = 0u;

	if (mid >= PBR_MATERIALS_MAX || materials.pbr_synthetic[mid])
		return;

	memset(&out, 0, sizeof(out));
	pbr_fold_name(materials.names[mid], folded_name, sizeof(folded_name));
	cur = &materials.curated[mid];
	set = cur->set;
	ev = &materials.pbr_eval[mid];
	ev_mask = materials.pbr_eval_mask[mid];
	has_mat = (ev_mask & XGPU_PBR_EVAL_HAS_MATERIAL) != 0u;
	has_eval = (ev_mask & XGPU_PBR_EVAL_HAS_EVAL) != 0u;

	/* 3D ejected bullet & shotgun casings (Wave 35 Item F): untextured physical PBR
	 * routed through zero-fetch PBR_DOMAIN_CLUTTER (no Cold CL1 load, no bindless slots).
	 * detail_scale selects part style: 1=brass, 2=crimson shotgun hull, 3=soot bore, 4=primer. */
	if (has_mat && pbr_is_casing_material(folded_name))
	{
		float style = ev->detail_scale;
		uint32_t cflags = PBR_MAT_VALID | PBR_MAT_HAS_SPECULAR | PBR_MAT_CAN_SHARC_CACHE;
		float cdiff[3], cf0[3], crough;

		if (style >= 3.5f)
		{
			/* Recessed nickel-silver primer cap */
			cflags |= PBR_MAT_IS_CONDUCTOR;
			cdiff[0] = 0.0f; cdiff[1] = 0.0f; cdiff[2] = 0.0f;
			cf0[0] = 0.68f; cf0[1] = 0.67f; cf0[2] = 0.65f;
			crough = 0.28f;
		}
		else if (style >= 2.5f)
		{
			/* Dark gunpowder-soot hollow inner bore */
			cdiff[0] = 0.022f; cdiff[1] = 0.019f; cdiff[2] = 0.017f;
			cf0[0] = 0.030f; cf0[1] = 0.030f; cf0[2] = 0.030f;
			crough = 0.78f;
		}
		else if (style >= 1.5f)
		{
			/* M90 Shotgun 8-gauge satin crimson polymer hull */
			cdiff[0] = 0.36f; cdiff[1] = 0.016f; cdiff[2] = 0.014f;
			cf0[0] = 0.042f; cf0[1] = 0.042f; cf0[2] = 0.042f;
			crough = 0.36f;
		}
		else
		{
			/* Spun golden cartridge brass (conductor) */
			cflags |= PBR_MAT_IS_CONDUCTOR;
			cdiff[0] = 0.0f; cdiff[1] = 0.0f; cdiff[2] = 0.0f;
			cf0[0] = 0.91f; cf0[1] = 0.76f; cf0[2] = 0.36f;
			crough = 0.22f;
		}
		out.header =
			((PBR_DOMAIN_CLUTTER & PBR_HDR_DOMAIN_MASK) << PBR_HDR_DOMAIN_SHIFT) |
			((PBR_SURF_OPAQUE    & PBR_HDR_SURF_MASK)   << PBR_HDR_SURF_SHIFT);
		out.flags = cflags;
		out.f0_perp_rg = pbr_pack_f16x2(cf0[0], cf0[1]);
		out.f0_perp_b_rough = pbr_pack_f16x2(cf0[2], crough);
		out.f0_para_rg = pbr_pack_f16x2(1.0f, 1.0f);
		out.f0_para_b_cube_r = pbr_pack_f16x2(1.0f, 0.0f);
		out.curated_rr = pbr_pack_f16x2(-1.0f, -1.0f);
		out.base_tint_rg = pbr_pack_f16x2(cdiff[0], cdiff[1]);
		out.base_tint_b_ior = pbr_pack_f16x2(cdiff[2], 1.5f);
		out.uv_scale_0[0] = out.uv_scale_0[1] = 1.0f;
		out.uv_scale_1[0] = out.uv_scale_1[1] = 1.0f;
		out.uv_scale_2[0] = out.uv_scale_2[1] = 1.0f;
		out.uv_scale_3[0] = out.uv_scale_3[1] = 1.0f;
		out.uv_scale_4 = 1.0f;
		out.emit_rad_b_scale = pbr_pack_f16x2(0.0f, 1.0f);
		out.relief_ao_cutoff = pbr_pack_f16x2(0.0f, 127.0f / 255.0f);
		out.coat_bump_scale = pbr_pack_f16x2(0.0f, 1.0f);
		materials.pbr[mid] = out;
		return;
	}

	def_2d = ev->default_2d_slot ? ev->default_2d_slot : materials.default_slots[0];
	def_add = ev->default_add_slot ? ev->default_add_slot : materials.default_slots[1];
	def_det = ev->default_detail_slot ? ev->default_detail_slot : materials.default_slots[2];
	def_bmp = ev->default_bump_slot ? ev->default_bump_slot : materials.default_slots[3];

	/* Curated materials.toml overrides */
	if ((set & (1u << 0u)) != 0u)
	{
		flags |= PBR_MAT_HAS_CURATED_ROUGH;
		curated_rough = materials_clampf(cur->values[0], 0.0f, 1.0f);
	}
	if ((set & (1u << 4u)) != 0u)
	{
		flags |= PBR_MAT_HAS_CURATED_REFL;
		curated_refl = materials_clampf(cur->values[4], 0.0f, 1.0f);
		if ((cur->finish_flags & PT_FINISH_F_HAS_CONDUCTOR) != 0u)
		{
			if ((cur->finish_flags & PT_FINISH_F_CONDUCTOR) != 0u)
				flags |= PBR_MAT_IS_CONDUCTOR;
			else
				flags &= ~PBR_MAT_IS_CONDUCTOR;
		}
		else if (curated_refl >= MATERIALS_CONDUCTOR_THRESHOLD)
			flags |= PBR_MAT_IS_CONDUCTOR;
	}
	if ((cur->finish_flags & PT_FINISH_F_HAS_CONDUCTOR) != 0u && (set & (1u << 4u)) == 0u)
	{
		if ((cur->finish_flags & PT_FINISH_F_CONDUCTOR) != 0u)
			flags |= PBR_MAT_IS_CONDUCTOR;
		else
			flags &= ~PBR_MAT_IS_CONDUCTOR;
	}
	if ((set & (1u << 3u)) != 0u)
		emission_scale = cur->values[3] >= 0.0f ? cur->values[3] : 1.0f;
	if ((set & (1u << 5u)) != 0u)
		body = materials_clampf(cur->values[5], 0.0f, 1.0f);
	if ((set & (1u << 6u)) != 0u)
		bump_scale = materials_clampf(cur->values[6], 0.0f, 1.0f);
	if ((set & MATERIALS_SPECULAR_TINT) != 0u)
	{
		flags |= PBR_MAT_HAS_SPEC_TINT;
		spec_tint = cur->spec_tint_rgba8;
	}
	if ((set & MATERIALS_RUBBER_METAL) != 0u)
		flags |= PBR_MAT_RUBBER_METAL;
	if ((set & MATERIALS_PT_TAG_POWER) != 0u)
		flags |= PBR_MAT_PT_TAG_POWER;
	if (materials.relief[mid][0] > 0.0f || materials.relief[mid][1] > 0.0f || materials.relief[mid][2] > 0.0f)
		flags |= PBR_MAT_HAS_RELIEF;

	/* Gather HIT_MATERIALS & HIT_EVALS (falling back to xgpu_vulkan_rt_material_eval_pbr if needed) */
	if (has_mat)
	{
		mat_kind = ev->mat_kind;
		mat_flags = ev->mat_flags;
		alpha_cutoff = ev->alpha_cutoff;
	}
	if (has_eval)
	{
		eval_bits = ev->eval_class_bits;
		eval_cls = eval_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK;
		spec_bright = ev->eval_specular_brightness;
		para_bright = ev->eval_lightmap_brightness_scale;
		cube_slot = ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_CUBE];
		radiosity_power = ev->eval_radiosity_power;
		emit_rad[0] = fmaxf(ev->eval_intensity[0], 0.0f) * emission_scale;
		emit_rad[1] = fmaxf(ev->eval_intensity[1], 0.0f) * emission_scale;
		emit_rad[2] = fmaxf(ev->eval_intensity[2], 0.0f) * emission_scale;
	}
	else if (xgpu_vulkan_rt_material_eval_pbr(mid, &legacy_bits, &legacy_cube, &legacy_perp_a, &legacy_para_a))
	{
		legacy_eval_ok = 1;
		eval_bits = legacy_bits;
		eval_cls = eval_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK;
		spec_bright = legacy_perp_a;
		para_bright = legacy_para_a;
		cube_slot = legacy_cube;
	}
	if (cube_slot >= XGPU_WORLD_RT_TEXTURES)
		cube_slot = 0u;

	if (has_mat || has_eval || legacy_eval_ok)
		flags |= PBR_MAT_VALID;

	/* Domain classification */
	if (eval_cls == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
		domain = PBR_DOMAIN_SENV;
	else if (eval_cls == XGPU_WORLD_RT_EVAL_CLASS_MODEL)
	{
		domain = (eval_bits & XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL) != 0u ?
			PBR_DOMAIN_SENV_ON_MODEL : PBR_DOMAIN_SOSO;
		/* shader_environment drawn on a model runs Halo's shader_model combiner
		 * without self-illumination maps or BSP radiosity emission (lt/material.glsl):
		 * never flood SENV_ON_MODEL scenery (e.g. a10 cryo computer cabinets) with
		 * flat BSP radiosity emit_rad. */
		if (domain == PBR_DOMAIN_SENV_ON_MODEL)
			emit_rad[0] = emit_rad[1] = emit_rad[2] = 0.0f;
	}
	else if (has_mat)
	{
		if (mat_kind == 8u) /* _shader_type_transparent_glass */
			domain = PBR_DOMAIN_SGLA;
		else if (mat_kind == 7u) /* _shader_type_transparent_water */
			domain = PBR_DOMAIN_SWAT;
		else if (mat_kind == 3u) /* _shader_type_environment */
			domain = PBR_DOMAIN_SENV;
		else if (mat_kind == 4u) /* _shader_type_model */
			domain = PBR_DOMAIN_SOSO;
		else if (mat_kind == 5u || mat_kind == 6u || (mat_flags & XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED) != 0u)
			domain = PBR_DOMAIN_CUTOUT;
	}

	/* Two-sided, alpha-tested, foliage, transparent transmission mode */
	if ((mat_flags & XGPU_WORLD_RT_MATERIAL_TWO_SIDED) != 0u)
		flags |= PBR_MAT_TWO_SIDED;
	if ((mat_flags & XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED) != 0u ||
		(domain == PBR_DOMAIN_SENV && (eval_bits & XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED) != 0u))
		flags |= PBR_MAT_ALPHA_TESTED;
	two_sided_alpha_model = (has_mat && mat_kind == 4u &&
		(mat_flags & (XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED | XGPU_WORLD_RT_MATERIAL_TWO_SIDED)) ==
		(XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED | XGPU_WORLD_RT_MATERIAL_TWO_SIDED)) ||
		((domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_SENV_ON_MODEL || domain == PBR_DOMAIN_CUTOUT) &&
		 (flags & (PBR_MAT_ALPHA_TESTED | PBR_MAT_TWO_SIDED)) == (PBR_MAT_ALPHA_TESTED | PBR_MAT_TWO_SIDED));
	/* Note: PBR_MAT_INSTANCE_TINT is strictly for PBR_DOMAIN_CLUTTER (packed RGBA8
	 * SCENE_INSTANCE_CLUSTER tint). Do NOT set it on PBR_DOMAIN_SOSO, because secondary RT
	 * shaders (lt2_pt_ser_shade_core.glsl, lt2_pt_wf_shade_model.comp) skip instance_colours()
	 * (ctx.inst_si / ctx.inst_cc) whenever PBR_MAT_INSTANCE_TINT is set! */
	if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_ANIMATED) != 0u)
		flags |= PBR_MAT_HAS_TEX_ANIM;
	if (has_mat && (mat_flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) != 0u)
		trans_mode = (ev->self_illumination >> XGPU_WORLD_RT_TRANSMISSION_MODE_SHIFT) & PBR_HDR_TRANS_MODE_MASK;

	/* Astra scenery family & widened 8-bit profile (0..255) */
	if (materials.scenery_family[mid] != 0u)
	{
		uint32_t sc_fam = (uint32_t)materials.scenery_family[mid];

		/* Wave 4/5/6 tiled Track 4 studies publish their family atomically with their baked
		 * tiled pair so legacy/stock maps can never be combined with a tiled lookup profile. */
		if ((sc_fam == XGPU_SCENERY_FAMILY_COV_WEAPONS ||
			 sc_fam == XGPU_SCENERY_FAMILY_FP_AR ||
			 sc_fam == XGPU_SCENERY_FAMILY_FORERUNNER ||
			 sc_fam == XGPU_SCENERY_FAMILY_FLOOD_FORMS ||
			 sc_fam == XGPU_SCENERY_FAMILY_CAPTAIN ||
			 sc_fam == XGPU_SCENERY_FAMILY_BUMBLEBEE ||
			 sc_fam == XGPU_SCENERY_FAMILY_COV_GEAR ||
			 sc_fam == XGPU_SCENERY_FAMILY_FP_HANDS ||
			 sc_fam == XGPU_SCENERY_FAMILY_MAGNUM ||
			 sc_fam == XGPU_SCENERY_FAMILY_UNSC_ARSENAL ||
			 sc_fam == XGPU_SCENERY_FAMILY_SPECIALS ||
			 sc_fam == XGPU_SCENERY_FAMILY_OBJECTIVES ||
			 sc_fam == XGPU_SCENERY_FAMILY_LANDMARKS ||
			 sc_fam == XGPU_SCENERY_FAMILY_SHIP_INTERIORS ||
			 (sc_fam == XGPU_SCENERY_FAMILY_FINALE && materials.scenery_profile[mid] <= 13u)) &&
			(uint32_t)materials.pbr_synth_family[mid] != sc_fam)
		{
			sc_fam = 0u;
		}
		if (sc_fam != 0u &&
			((sc_fam != XGPU_SCENERY_FAMILY_TERRAIN && sc_fam != XGPU_SCENERY_FAMILY_CLIFF) ||
			!(flags & PBR_MAT_VALID) || domain == PBR_DOMAIN_SENV))
		{
			astra_fam = sc_fam & PBR_HDR_ASTRA_FAM_MASK;
			astra_prof = (uint32_t)materials.scenery_profile[mid] & PBR_HDR_ASTRA_PROF_MASK;
		}
	}
	is_woody = (astra_fam == XGPU_SCENERY_FAMILY_FLORA_BARK) ||
		(folded_name[0] != '\0' && pbr_is_woody_or_stem(folded_name));
	if (is_woody && astra_fam == XGPU_SCENERY_FAMILY_FLORA_LEAF)
		astra_fam = XGPU_SCENERY_FAMILY_FLORA_BARK;

	/* Data-driven Astra handoff material overrides (compiled built-in table + HALO_HANDOFF_DIR).
	 * Uses variant-aware lookup (Campaign / Multiplayer / Menu, plus First-Person for weapon shaders)
	 * so Campaign Chief, MP Spartans, UI preview, and FP weapons never collide. */
	{
		uint32_t map_variant = materials.is_campaign ? RT_HANDOFF_VARIANT_CAMPAIGN :
			(materials.is_multiplayer ? RT_HANDOFF_VARIANT_MULTIPLAYER : RT_HANDOFF_VARIANT_MENU);

		handoff_mat = folded_name[0] != '\0' ? rt_handoff_find_material_variant(folded_name, map_variant) : NULL;
		if (!handoff_mat && folded_name[0] != '\0' && strncmp(folded_name, "weapons/", 8) == 0)
			handoff_mat = rt_handoff_find_material_variant(folded_name, RT_HANDOFF_VARIANT_FIRST_PERSON);
	}
	if (handoff_mat)
	{
		uint32_t hf = handoff_mat->flags;

		if ((hf & RT_HANDOFF_MAT_HAS_ROUGHNESS) != 0u)
		{
			flags |= PBR_MAT_HAS_CURATED_ROUGH;
			curated_rough = materials_clampf(handoff_mat->roughness_min, 0.0f, 1.0f);
		}
		if ((hf & RT_HANDOFF_MAT_HAS_F0) != 0u)
		{
			float fr = materials_clampf(handoff_mat->f0_rgb[0], 0.0f, 1.0f);
			float fg = materials_clampf(handoff_mat->f0_rgb[1], 0.0f, 1.0f);
			float fb = materials_clampf(handoff_mat->f0_rgb[2], 0.0f, 1.0f);
			float fmax = fmaxf(fr, fmaxf(fg, fb));

			flags |= PBR_MAT_HAS_CURATED_REFL;
			curated_refl = fmax;
			if ((hf & RT_HANDOFF_MAT_IS_CONDUCTOR) != 0u || fmax >= MATERIALS_CONDUCTOR_THRESHOLD)
				flags |= PBR_MAT_IS_CONDUCTOR;
			if (fmax > 1e-4f && (fabsf(fr - fg) > 1e-3f || fabsf(fg - fb) > 1e-3f || fabsf(fr - fb) > 1e-3f))
			{
				uint32_t tr = (uint32_t)lroundf(materials_clampf(fr / fmax, 0.0f, 1.0f) * 255.0f);
				uint32_t tg = (uint32_t)lroundf(materials_clampf(fg / fmax, 0.0f, 1.0f) * 255.0f);
				uint32_t tb = (uint32_t)lroundf(materials_clampf(fb / fmax, 0.0f, 1.0f) * 255.0f);

				spec_tint = (tr & 255u) | ((tg & 255u) << 8u) | ((tb & 255u) << 16u) | (255u << 24u);
				flags |= PBR_MAT_HAS_SPEC_TINT;
			}
		}
		if ((hf & RT_HANDOFF_MAT_HAS_METALNESS) != 0u && handoff_mat->metalness_min >= 0.5f)
			flags |= PBR_MAT_IS_CONDUCTOR;
		if ((hf & RT_HANDOFF_MAT_IS_CONDUCTOR) != 0u)
			flags |= PBR_MAT_IS_CONDUCTOR;
		if ((hf & RT_HANDOFF_MAT_HAS_COAT) != 0u && (hf & RT_HANDOFF_MAT_FOLIAGE) == 0u)
		{
			body = materials_clampf(handoff_mat->coat, 0.0f, 1.0f);
			if (body > 0.001f)
				channel_flags |= PBR_CHAN_HAS_COAT;
		}
		if ((hf & RT_HANDOFF_MAT_HAS_EMISSION) != 0u)
		{
			emit_rad[0] = fmaxf(handoff_mat->emission_rgb[0], 0.0f);
			emit_rad[1] = fmaxf(handoff_mat->emission_rgb[1], 0.0f);
			emit_rad[2] = fmaxf(handoff_mat->emission_rgb[2], 0.0f);
		}
		if ((hf & RT_HANDOFF_MAT_TWO_SIDED) != 0u)
			flags |= PBR_MAT_TWO_SIDED;
		if ((hf & RT_HANDOFF_MAT_ALPHA_TESTED) != 0u)
			flags |= PBR_MAT_ALPHA_TESTED;
		if ((hf & RT_HANDOFF_MAT_DISABLE_LEGACY_RELIEF) != 0u)
			flags &= ~PBR_MAT_HAS_RELIEF;
	}
	/* Covenant Scenery R3 (c_storage, c_uplink, c_field_generator, c_metalwide, b40_metaldamaged, b40_ctorch):
	 * disable legacy low-res bitmap Sobel/POM relief so raw 2001 DXT pixels never perturb shaded_n
	 * before scenery_covenant.glsl, and anchor canonical secondary-bounce roughness for PBR_EVAL_NO_SCENERY. */
	if (astra_fam == XGPU_SCENERY_FAMILY_COV_SCENERY)
	{
		flags &= ~PBR_MAT_HAS_RELIEF;
		if (astra_prof != XGPU_SCENERY_COV_FIELD_SHIELD &&
			(flags & (PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_ORM_MAP)) == 0u)
		{
			flags |= PBR_MAT_HAS_CURATED_ROUGH;
			if (astra_prof == XGPU_SCENERY_COV_STORAGE ||
				astra_prof == XGPU_SCENERY_COV_STORAGE_LARGE ||
				astra_prof == XGPU_SCENERY_COV_UPLINK_CASING)
				curated_rough = 0.38f;
			else if (astra_prof == XGPU_SCENERY_COV_METAL)
				curated_rough = 0.42f;
			else
				curated_rough = 0.36f;
		}
	}
	/* Master Chief R15 (Campaign & Multiplayer): disable legacy POM/relief on both armor and visor,
	 * and guarantee identical opaque reflective gold visor optical constants on MP maps even if the
	 * built-in handoff record is campaign-scoped (keeps primary + secondary RT visor reflections identical). */
	if (astra_fam == XGPU_SCENERY_FAMILY_CHIEF)
	{
		flags &= ~PBR_MAT_HAS_RELIEF;
		if (astra_prof == XGPU_SCENERY_CHIEF_VISOR && !handoff_mat)
		{
			flags |= PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL |
				PBR_MAT_IS_CONDUCTOR | PBR_MAT_HAS_SPEC_TINT;
			flags &= ~PBR_MAT_HAS_RADIOSITY_EMIT;
			curated_rough = 0.254f;
			curated_refl = 0.76f;
			spec_tint = 255u | (156u << 8u) | (21u << 16u) | (255u << 24u);
			body = 0.074f;
			emit_rad[0] = emit_rad[1] = emit_rad[2] = 0.0f;
		}
	}

	/* Subtype, combiner, UV scales, colors, F0, base roughness, and texture slot routing */
	out.uv_scale_0[0] = out.uv_scale_0[1] = 1.0f;
	out.uv_scale_1[0] = out.uv_scale_1[1] = 1.0f;
	out.uv_scale_2[0] = out.uv_scale_2[1] = 1.0f;
	out.uv_scale_3[0] = out.uv_scale_3[1] = 1.0f;
	out.uv_scale_4 = 1.0f;

	if (domain == PBR_DOMAIN_SENV)
	{
		uint32_t type = (eval_bits >> XGPU_WORLD_RT_EVAL_SHIFT_TYPE) & 3u;
		uint32_t det_fn = (eval_bits >> XGPU_WORLD_RT_EVAL_SHIFT_DETAIL_FUNCTION) & 3u;
		uint32_t mic_fn = (eval_bits >> XGPU_WORLD_RT_EVAL_SHIFT_MICRO_FUNCTION) & 3u;
		uint32_t refl_type = (eval_bits >> XGPU_WORLD_RT_EVAL_SHIFT_REFLECTION_TYPE) & 3u;

		subtype = type;
		combiner = (det_fn & 3u) | ((mic_fn & 3u) << 2u) | ((refl_type & 3u) << 4u);
		if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_ANIMATED) != 0u)
			flags |= PBR_MAT_HAS_TEX_ANIM;
		if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR) != 0u)
			flags |= PBR_MAT_IS_DYNAMIC_MIRROR;
		if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK) != 0u)
			flags |= PBR_MAT_BUMP_IS_SPEC_MASK;
		if ((cur->finish_ch_flags & PT_FINISH_CH_BUMP_RGB_SPEC) != 0u)
			flags |= PBR_MAT_BUMP_IS_SPEC_MASK;
		else if ((cur->finish_ch_flags & PT_FINISH_CH_BUMP_RGB_NORMAL) != 0u)
			flags &= ~PBR_MAT_BUMP_IS_SPEC_MASK;

		albedo_slot = has_mat ? pbr_strip_default(ev->base_map, def_2d, 0u) :
			(has_eval ? pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_BASE], def_2d, 0u) : 0u);
		detail_slot = has_mat ? pbr_strip_default(ev->detail_map, def_det, def_2d) :
			(has_eval ? pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_PRIMARY_DETAIL], def_det, def_2d) : 0u);
		if (has_eval)
		{
			detail2_slot = pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_SECONDARY_DETAIL], def_det, def_2d);
			micro_slot = pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_MICRO_DETAIL], def_det, def_2d);
			out.uv_scale_0[0] = ev->eval_detail_scale[0];
			out.uv_scale_0[1] = ev->eval_detail_scale[1];
			out.uv_scale_1[0] = ev->eval_detail_scale[2];
			out.uv_scale_1[1] = ev->eval_detail_scale[3];
			out.uv_scale_2[0] = ev->eval_detail_scale[4];
			out.uv_scale_2[1] = ev->eval_detail_scale[5];
			out.uv_scale_3[0] = ev->eval_bump_scale[0];
			out.uv_scale_3[1] = ev->eval_bump_scale[1];
			out.uv_scale_4 = ev->eval_illumination_scale;
			{
				float mc[4];

				pbr_d3d_to_rgba(ev->eval_material_color, mc);
				base_tint_lin[0] = pbr_gamma22_to_lin(mc[0]);
				base_tint_lin[1] = pbr_gamma22_to_lin(mc[1]);
				base_tint_lin[2] = pbr_gamma22_to_lin(mc[2]);
			}
			plasma_on = pbr_d3d_to_rgba8_rlow(ev->eval_plasma_on);
			plasma_off = pbr_d3d_to_rgba8_rlow(ev->eval_plasma_off);
		}
		if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) != 0u)
		{
			if (has_eval)
				illum_slot = pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_SELF_ILLUMINATION], def_add, def_2d);
			if (illum_slot != 0u)
				flags |= PBR_MAT_HAS_ILLUM_MAP;
			if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_UNFILTERED) != 0u)
				flags |= PBR_MAT_ILLUM_UNFILTERED;
			if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_ANIMATED) != 0u)
				flags |= PBR_MAT_ILLUM_ANIMATED;
		}
		if ((flags & PBR_MAT_BUMP_IS_SPEC_MASK) != 0u)
		{
			/* Route bump-as-specular-mask into multi_slot so normal_slot stays strictly a normal map */
			multi_slot = (has_mat && ev->bump_map) ? pbr_strip_default(ev->bump_map, def_bmp, def_2d) :
				(has_eval ? pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_BUMP], def_bmp, def_2d) : 0u);
		}
		/* Environment base roughness & pre-linearized F0 */
		if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR) != 0u)
			base_roughness = 0.0f;
		else if (spec_bright > 0.0f)
		{
			float base_a2 = (eval_bits & XGPU_WORLD_RT_EVAL_BIT_SPECULAR_EXTRA_SHINY) != 0u ?
				(2.0f / 130.0f) : (2.0f / 34.0f);

			base_roughness = sqrtf(sqrtf(base_a2));
		}
		else if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_REFLECTION) != 0u)
			base_roughness = 0.0f;
		else
			base_roughness = 1.0f;

		if ((eval_bits & (XGPU_WORLD_RT_EVAL_BIT_REFLECTION | XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR)) != 0u)
		{
			flags |= PBR_MAT_HAS_SPECULAR;
			if (has_eval)
			{
				float perp[4], para[4];

				pbr_d3d_to_rgba(ev->eval_reflection_perpendicular, perp);
				pbr_d3d_to_rgba(ev->eval_reflection_parallel, para);
				f0_perp_lin[0] = pbr_gamma22_to_lin(perp[0] * perp[3]);
				f0_perp_lin[1] = pbr_gamma22_to_lin(perp[1] * perp[3]);
				f0_perp_lin[2] = pbr_gamma22_to_lin(perp[2] * perp[3]);
				f0_para_lin[0] = pbr_gamma22_to_lin(para[0] * para[3]);
				f0_para_lin[1] = pbr_gamma22_to_lin(para[1] * para[3]);
				f0_para_lin[2] = pbr_gamma22_to_lin(para[2] * para[3]);
			}
			else if (spec_bright > 0.0f)
			{
				float f0 = pbr_gamma22_to_lin(spec_bright);

				f0_perp_lin[0] = f0_perp_lin[1] = f0_perp_lin[2] = f0;
				f0_para_lin[0] = f0_para_lin[1] = f0_para_lin[2] = f0;
			}
		}
		else if (spec_bright > 0.0f)
		{
			flags |= PBR_MAT_HAS_SPECULAR;
			if (has_eval)
			{
				float perp[4], para[4];

				pbr_d3d_to_rgba(ev->eval_specular_perpendicular, perp);
				pbr_d3d_to_rgba(ev->eval_specular_parallel, para);
				f0_perp_lin[0] = pbr_gamma22_to_lin(perp[0] * spec_bright);
				f0_perp_lin[1] = pbr_gamma22_to_lin(perp[1] * spec_bright);
				f0_perp_lin[2] = pbr_gamma22_to_lin(perp[2] * spec_bright);
				f0_para_lin[0] = pbr_gamma22_to_lin(para[0] * spec_bright);
				f0_para_lin[1] = pbr_gamma22_to_lin(para[1] * spec_bright);
				f0_para_lin[2] = pbr_gamma22_to_lin(para[2] * spec_bright);
			}
			else
			{
				float f0 = pbr_gamma22_to_lin(spec_bright);

				f0_perp_lin[0] = f0_perp_lin[1] = f0_perp_lin[2] = f0;
				f0_para_lin[0] = f0_para_lin[1] = f0_para_lin[2] = f0;
			}
		}
	}
	else if (domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_SENV_ON_MODEL)
	{
		uint32_t det_fn = (eval_bits >> XGPU_WORLD_RT_EVAL_SHIFT_DETAIL_FUNCTION) & 3u;
		uint32_t mask_kind = (eval_bits >> XGPU_WORLD_RT_EVAL_SHIFT_DETAIL_MASK) & 15u;

		subtype = ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_DETAIL_AFTER_REFLECTION) != 0u ? 1u : 0u) |
			((eval_bits & XGPU_WORLD_RT_EVAL_BIT_TRUE_ATMOSPHERIC_FOG) != 0u ? 2u : 0u);
		combiner = (det_fn & 3u) | ((mask_kind & 15u) << 2u);

		albedo_slot = has_mat ? pbr_strip_default(ev->base_map, def_2d, 0u) :
			(has_eval ? pbr_strip_default(ev->eval_slots[0], def_2d, 0u) : 0u);
		detail_slot = has_mat ? pbr_strip_default(ev->detail_map, def_det, def_2d) :
			(has_eval ? pbr_strip_default(ev->eval_slots[1], def_det, def_2d) : 0u);
		/* PBR_MAT_HAS_MULTI_MAP strictly ONLY when hit_material.multipurpose_map != 0 */
		if (domain == PBR_DOMAIN_SOSO && has_mat)
		{
			multi_slot = pbr_strip_default(ev->multipurpose_map, def_2d, 0u);
			if (multi_slot != 0u)
				flags |= PBR_MAT_HAS_MULTI_MAP;
		}
		if (has_eval)
		{
			out.uv_scale_0[0] = ev->eval_detail_scale[0];
			out.uv_scale_0[1] = ev->eval_detail_scale[1];
			out.uv_scale_1[0] = ev->eval_detail_scale[2];
			out.uv_scale_1[1] = ev->eval_detail_scale[3];
			out.uv_scale_3[0] = ev->eval_bump_scale[0];
			out.uv_scale_3[1] = ev->eval_bump_scale[1];
		}
		else if (has_mat)
		{
			out.uv_scale_0[0] = ev->alpha_scale[0] != 0.0f ? ev->alpha_scale[0] : 1.0f;
			out.uv_scale_0[1] = ev->alpha_scale[1] != 0.0f ? ev->alpha_scale[1] : 1.0f;
			out.uv_scale_1[0] = ev->detail_scale > 0.0f ? ev->detail_scale : 1.0f;
			out.uv_scale_1[1] = out.uv_scale_1[0];
		}
		if (cube_slot > 0u && cube_slot < XGPU_WORLD_RT_TEXTURES)
		{
			cube_r = materials.cube_r[cube_slot];
			cube_tint = materials.cube_tint[cube_slot];
			if ((cube_tint >> 24u) != 0u)
				flags |= PBR_MAT_HAS_CUBE_TINT;
		}
		if (fmaxf(spec_bright, para_bright) > 0.0f)
		{
			flags |= PBR_MAT_HAS_SPECULAR;
			base_roughness = 0.0f;
			if (has_eval)
			{
				float perp[4], para[4];

				pbr_d3d_to_rgba(ev->eval_reflection_perpendicular, perp);
				pbr_d3d_to_rgba(ev->eval_reflection_parallel, para);
				pbr_linearize_model_f0(perp, spec_bright, f0_perp_lin);
				pbr_linearize_model_f0(para, para_bright, f0_para_lin);
			}
			else
			{
				float fp = pbr_gamma22_to_lin(spec_bright);
				float fa = pbr_gamma22_to_lin(para_bright);

				f0_perp_lin[0] = f0_perp_lin[1] = f0_perp_lin[2] = fp;
				f0_para_lin[0] = f0_para_lin[1] = f0_para_lin[2] = fa;
			}
		}
		else
			base_roughness = 1.0f;
	}
	else if (domain == PBR_DOMAIN_SGLA || domain == PBR_DOMAIN_SWAT || domain == PBR_DOMAIN_CUTOUT)
	{
		if (has_mat)
		{
			albedo_slot = pbr_strip_default(ev->base_map, def_2d, 0u);
			detail_slot = pbr_strip_default(ev->detail_map, def_det, def_2d);
			out.uv_scale_0[0] = ev->alpha_scale[0] != 0.0f ? ev->alpha_scale[0] : 1.0f;
			out.uv_scale_0[1] = ev->alpha_scale[1] != 0.0f ? ev->alpha_scale[1] : 1.0f;
			out.uv_scale_1[0] = ev->detail_scale > 0.0f ? ev->detail_scale : 1.0f;
			out.uv_scale_1[1] = out.uv_scale_1[0];
			if (trans_mode != 0u)
			{
				float tr = (float)(ev->self_illumination & 255u) * (1.0f / XGPU_WORLD_RT_TRANSMISSION_SCALE);
				float tg = (float)((ev->self_illumination >> 8u) & 255u) * (1.0f / XGPU_WORLD_RT_TRANSMISSION_SCALE);
				float tb = (float)((ev->self_illumination >> 16u) & 255u) * (1.0f / XGPU_WORLD_RT_TRANSMISSION_SCALE);

				base_tint_lin[0] = tr > 0.0f ? powf(tr, 2.2f) : 0.0f;
				base_tint_lin[1] = tg > 0.0f ? powf(tg, 2.2f) : 0.0f;
				base_tint_lin[2] = tb > 0.0f ? powf(tb, 2.2f) : 0.0f;
			}
		}
		if (domain == PBR_DOMAIN_SGLA)
		{
			ior = 1.5f;
			base_roughness = 0.04f;
			f0_perp_lin[0] = f0_perp_lin[1] = f0_perp_lin[2] = 0.04f;
			f0_para_lin[0] = f0_para_lin[1] = f0_para_lin[2] = 0.04f;
			flags |= PBR_MAT_HAS_SPECULAR;
		}
		else if (domain == PBR_DOMAIN_SWAT)
		{
			ior = 1.333f;
			base_roughness = 0.02f;
			f0_perp_lin[0] = f0_perp_lin[1] = f0_perp_lin[2] = 0.02f;
			f0_para_lin[0] = f0_para_lin[1] = f0_para_lin[2] = 0.02f;
			flags |= PBR_MAT_HAS_SPECULAR;
		}
	}

	/* Save original albedo slot so alpha-tested cutouts always retain exact retail
	 * hardware OMM/anyhit coverage even when shaded albedo is reconstructed. */
	uint32_t orig_albedo_slot = albedo_slot;
	int has_track4_synth = (materials.pbr_synth_norm[mid] != 0u ||
		materials.pbr_synth_orm[mid] != 0u ||
		materials.pbr_synth_albedo[mid] != 0u);

	/* Normal map routing: Track 4 synth > Strike 1 reconstructed > MCC/mod normal_map > senv bump_map */
	if (materials.pbr_synth_norm[mid] != 0u)
	{
		normal_slot = materials.pbr_synth_norm[mid];
		flags |= PBR_MAT_HAS_NORMAL_MAP | PBR_MAT_NORMAL_IS_DX_TANGENT;
	}
	else if (!has_track4_synth && materials.pbr_reconstruct_norm[mid] != 0u)
	{
		normal_slot = materials.pbr_reconstruct_norm[mid];
		flags |= PBR_MAT_HAS_NORMAL_MAP | PBR_MAT_NORMAL_IS_DX_TANGENT;
		channel_flags |= PBR_CHAN_RECONSTRUCT_SPEC;
	}
	else if (has_mat && ev->normal_map != 0u && ev->normal_map < XGPU_WORLD_RT_TEXTURES)
	{
		normal_slot = ev->normal_map;
		flags |= PBR_MAT_HAS_NORMAL_MAP | PBR_MAT_NORMAL_IS_DX_TANGENT;
	}
	else if (domain == PBR_DOMAIN_SENV && (flags & PBR_MAT_BUMP_IS_SPEC_MASK) == 0u)
	{
		uint32_t bslot = has_mat ? pbr_strip_default(ev->bump_map, def_bmp, def_2d) :
			(has_eval ? pbr_strip_default(ev->eval_slots[XGPU_WORLD_RT_EVAL_MAP_BUMP], def_bmp, def_2d) : 0u);

		if (bslot != 0u)
		{
			normal_slot = bslot;
			flags |= PBR_MAT_HAS_NORMAL_MAP;
		}
	}

	/* ORM map routing: Track 4 synth > MCC/mod orm_map */
	if (materials.pbr_synth_orm[mid] != 0u)
	{
		orm_slot = materials.pbr_synth_orm[mid];
		flags |= PBR_MAT_HAS_ORM_MAP | PBR_MAT_ORM_IS_SYNTH;
	}
	else if (has_mat && ev->orm_map != 0u && ev->orm_map < XGPU_WORLD_RT_TEXTURES)
	{
		orm_slot = ev->orm_map;
		flags |= PBR_MAT_HAS_ORM_MAP;
	}

	/* 2K CAD synthesized albedo override (clean opaque hero BSP tiles) > Strike 1 reconstructed albedo */
	if (materials.pbr_synth_albedo[mid] != 0u && (flags & PBR_MAT_ALPHA_TESTED) == 0u)
	{
		albedo_slot = materials.pbr_synth_albedo[mid];
		channel_flags |= PBR_CHAN_SYNTH_ALBEDO;
	}
	else if (!has_track4_synth && materials.pbr_reconstruct_albedo[mid] != 0u)
	{
		albedo_slot = materials.pbr_reconstruct_albedo[mid];
	}

	/* Alpha-test cutout map slot (always keeps original retail texture for exact coverage) */
	if (has_mat && ev->alpha_map != 0u && ev->alpha_map < XGPU_WORLD_RT_TEXTURES)
		alpha_slot = pbr_strip_default(ev->alpha_map, def_2d, 0u);
	else if (domain == PBR_DOMAIN_SENV_ON_MODEL && (flags & PBR_MAT_ALPHA_TESTED) != 0u && has_eval)
		alpha_slot = pbr_strip_default(ev->eval_slots[2], def_2d, 0u);
	else if ((flags & PBR_MAT_ALPHA_TESTED) != 0u)
		alpha_slot = orig_albedo_slot;

	/* Presence flags */
	if (albedo_slot != 0u)
		flags |= PBR_MAT_HAS_ALBEDO_MAP;
	if (detail_slot != 0u)
		flags |= PBR_MAT_HAS_DETAIL_MAP;
	if (detail2_slot != 0u)
		flags |= PBR_MAT_HAS_DETAIL2_MAP;
	if (micro_slot != 0u)
		flags |= PBR_MAT_HAS_MICRO_MAP;
	if ((flags & PBR_MAT_HAS_CURATED_REFL) != 0u ||
		((flags & PBR_MAT_HAS_ORM_MAP) != 0u &&
		 !(astra_fam == XGPU_SCENERY_FAMILY_ARCH && (flags & PBR_MAT_ORM_IS_SYNTH) != 0u)))
		flags |= PBR_MAT_HAS_SPECULAR;
	if (emit_rad[0] > 0.0f || emit_rad[1] > 0.0f || emit_rad[2] > 0.0f)
		flags |= PBR_MAT_HAS_RADIOSITY_EMIT;

	/* SHaRC world-space irradiance cache eligibility (matching lt2_pt_wf_trace.comp).
	 * Note: bit 12 is XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION only on PBR_DOMAIN_SENV;
	 * on PBR_DOMAIN_SOSO bit 12 is XGPU_WORLD_RT_EVAL_BIT_DETAIL_AFTER_REFLECTION, so
	 * model self-illumination is tracked via ev->self_illumination and emission_scale. */
	if ((domain == PBR_DOMAIN_SENV || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_SENV_ON_MODEL) &&
		(flags & (PBR_MAT_IS_DYNAMIC_MIRROR | PBR_MAT_HAS_RADIOSITY_EMIT)) == 0u &&
		!(radiosity_power > 0.0f) &&
		!(domain == PBR_DOMAIN_SENV && (eval_bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) != 0u) &&
		!(domain == PBR_DOMAIN_SOSO && (ev->self_illumination != 0u || emission_scale > 1.001f)))
	{
		flags |= PBR_MAT_CAN_SHARC_CACHE;
	}

	/* Close-range micro-rock eligibility (matching lt/material_relief.glsl::env_apply_micro_rock) */
	if (domain == PBR_DOMAIN_SENV &&
		astra_fam != XGPU_SCENERY_FAMILY_TERRAIN && astra_fam != XGPU_SCENERY_FAMILY_CLIFF &&
		(eval_bits & (XGPU_WORLD_RT_EVAL_BIT_REFLECTION | XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR |
			XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION | XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED)) == 0u &&
		!(spec_bright > 0.0f) && base_roughness >= 0.85f &&
		(!(flags & PBR_MAT_HAS_CURATED_ROUGH) || curated_rough >= 0.85f))
	{
		flags |= PBR_MAT_ALLOW_MICRO_ROCK;
	}

	/* Foliage thin-sheet species classification (leaf tissue only; stems/bark/trunks/logs/branches
	 * stay strictly opaque PBR_SURF_OPAQUE with clearcoat_or_trans = 0.0). */
	if (handoff_mat && (handoff_mat->flags & RT_HANDOFF_MAT_FOLIAGE) != 0u &&
		(handoff_mat->flags & RT_HANDOFF_MAT_HAS_TRANSMISSION) != 0u)
	{
		foliage_trans = materials_clampf(handoff_mat->transmission_share, 0.0f, 1.0f);
	}
	else if (!is_woody && (flags & (PBR_MAT_IS_DYNAMIC_MIRROR | PBR_MAT_HAS_RADIOSITY_EMIT)) == 0u)
	{
		foliage_trans = pbr_foliage_species_trans(folded_name, astra_fam, domain, two_sided_alpha_model);
	}
	if (foliage_trans > 0.0f)
	{
		flags |= PBR_MAT_FOLIAGE;
		body = foliage_trans;
		channel_flags &= ~PBR_CHAN_HAS_COAT;
	}
	else
	{
		flags &= ~PBR_MAT_FOLIAGE;
		if (is_woody)
		{
			body = 0.0f;
			channel_flags &= ~PBR_CHAN_HAS_COAT;
		}
	}

	/* Channel semantics derived from Schema v2 PT finishes */
	if ((cur->finish_ch_flags & PT_FINISH_CH_IGNORE_BASE_A_SPEC) != 0u)
		channel_flags |= PBR_CHAN_IGNORE_BASE_A_SPEC;
	if ((cur->finish_ch_flags & PT_FINISH_CH_IGNORE_BUMP_A_SPEC) != 0u)
		channel_flags |= PBR_CHAN_IGNORE_BUMP_A_SPEC;
	else if ((cur->finish_ch_flags & PT_FINISH_CH_BUMP_A_SPEC) != 0u)
		channel_flags &= ~PBR_CHAN_IGNORE_BUMP_A_SPEC;
	if ((cur->finish_ch_flags & PT_FINISH_CH_IGNORE_MULTI_R_SPEC) != 0u)
		channel_flags |= PBR_CHAN_IGNORE_MULTI_R_SPEC;

	/* Phase B handoff overrides that take precedence over domain defaults */
	if (handoff_mat)
	{
		if ((handoff_mat->flags & RT_HANDOFF_MAT_HAS_ALBEDO_TINT) != 0u)
		{
			base_tint_lin[0] = fmaxf(handoff_mat->albedo_tint[0], 0.0f);
			base_tint_lin[1] = fmaxf(handoff_mat->albedo_tint[1], 0.0f);
			base_tint_lin[2] = fmaxf(handoff_mat->albedo_tint[2], 0.0f);
		}
		if ((handoff_mat->flags & RT_HANDOFF_MAT_HAS_IOR) != 0u && handoff_mat->ior >= 1.0f)
			ior = handoff_mat->ior;
		if ((handoff_mat->flags & RT_HANDOFF_MAT_HAS_EMISSION) != 0u &&
			emit_rad[0] <= 0.0f && emit_rad[1] <= 0.0f && emit_rad[2] <= 0.0f)
			flags &= ~PBR_MAT_HAS_RADIOSITY_EMIT;
	}

	/* Surface classification */
	if (domain == PBR_DOMAIN_SWAT)
		surf = PBR_SURF_WATER;
	else if (domain == PBR_DOMAIN_SGLA ||
		(handoff_mat && (handoff_mat->flags & RT_HANDOFF_MAT_GLASS_DIELECTRIC) != 0u))
		surf = PBR_SURF_GLASS_DIELECTRIC;
	else if ((flags & PBR_MAT_IS_DYNAMIC_MIRROR) != 0u)
		surf = PBR_SURF_MIRROR;
	else if ((flags & PBR_MAT_FOLIAGE) != 0u)
		surf = PBR_SURF_FOLIAGE_THIN;
	else if (is_woody)
		surf = PBR_SURF_OPAQUE;
	else if ((flags & PBR_MAT_ALPHA_TESTED) != 0u)
		surf = PBR_SURF_ALPHA_TEST;
	else if ((flags & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u)
		surf = PBR_SURF_EMISSIVE_LAMP;
	else
		surf = PBR_SURF_OPAQUE;

	/* Schema v2 clearcoat (strictly rejected on foliage/transmissive surfaces to avoid w[31] conflict) */
	if ((cur->finish_flags & PT_FINISH_F_HAS_COAT) != 0u && cur->finish_coat > 0.001f && !handoff_mat)
	{
		if (surf == PBR_SURF_OPAQUE || surf == PBR_SURF_ALPHA_TEST)
		{
			body = materials_clampf(cur->finish_coat, 0.0f, 1.0f);
			channel_flags |= PBR_CHAN_HAS_COAT;
		}
		else if (materials.logging)
		{
			host_logf(HOST_LOG_WARN,
				"vulkan: lt2 materials: ignoring coat on non-opaque/transmissive shader '%s' (surf=%u)",
				folded_name[0] ? folded_name : "<unnamed>", surf);
		}
	}
	if (surf != PBR_SURF_OPAQUE && surf != PBR_SURF_ALPHA_TEST)
		channel_flags &= ~PBR_CHAN_HAS_COAT;

	/* Deterministic Halo Architecture classification (BSP PBR_DOMAIN_SENV plus structural
	 * architectural doors/platforms/bridges/housings on PBR_DOMAIN_SENV_ON_MODEL and PBR_DOMAIN_SOSO;
	 * never overrides TERRAIN, CLIFF, WATER, MIRROR, GLASS, EMISSIVE_LAMP, FOLIAGE_THIN, or any
	 * classified actor/vehicle/weapon/pickup/scenery study). */
	if ((domain == PBR_DOMAIN_SENV || domain == PBR_DOMAIN_SENV_ON_MODEL || domain == PBR_DOMAIN_SOSO) &&
		astra_fam == XGPU_SCENERY_FAMILY_NONE &&
		!handoff_mat &&
		(surf == PBR_SURF_OPAQUE || surf == PBR_SURF_ALPHA_TEST) &&
		materials.names[mid] && materials.names[mid][0])
	{
		if ((cur->finish_flags & PT_FINISH_F_ARCH_BYPASS) != 0u)
		{
			/* Explicit none/none bypasses heuristic architecture classification */
		}
		else if ((cur->finish_flags & PT_FINISH_F_ARCH_SET) != 0u)
		{
			astra_fam = XGPU_SCENERY_FAMILY_ARCH & PBR_HDR_ASTRA_FAM_MASK;
			astra_prof = (uint32_t)cur->finish_arch_prof & PBR_HDR_ASTRA_PROF_MASK;
			flags &= ~(PBR_MAT_ALLOW_MICRO_ROCK | PBR_MAT_HAS_RELIEF);
		}
		else
		{
			uint32_t arch_prof = 0u;
			uint32_t arch_eval_bits = eval_bits;

			if ((flags & PBR_MAT_ALPHA_TESTED) != 0u)
				arch_eval_bits |= XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED;
			if (xgpu_vulkan_scenery_classify_arch_shader(materials.names[mid], arch_eval_bits,
				spec_bright, normal_slot != 0u, &arch_prof))
			{
				astra_fam = XGPU_SCENERY_FAMILY_ARCH & PBR_HDR_ASTRA_FAM_MASK;
				astra_prof = arch_prof & PBR_HDR_ASTRA_PROF_MASK;
				flags &= ~(PBR_MAT_ALLOW_MICRO_ROCK | PBR_MAT_HAS_RELIEF);
			}
		}
	}

	/* Pack Cache Line 0 (bytes 0..63) */
	out.header =
		((domain     & PBR_HDR_DOMAIN_MASK)     << PBR_HDR_DOMAIN_SHIFT)     |
		((surf       & PBR_HDR_SURF_MASK)       << PBR_HDR_SURF_SHIFT)       |
		((subtype    & PBR_HDR_SUBTYPE_MASK)    << PBR_HDR_SUBTYPE_SHIFT)    |
		((astra_fam  & PBR_HDR_ASTRA_FAM_MASK)  << PBR_HDR_ASTRA_FAM_SHIFT)  |
		((astra_prof & PBR_HDR_ASTRA_PROF_MASK) << PBR_HDR_ASTRA_PROF_SHIFT) |
		((combiner   & PBR_HDR_COMBINER_MASK)   << PBR_HDR_COMBINER_SHIFT)   |
		((trans_mode & PBR_HDR_TRANS_MODE_MASK) << PBR_HDR_TRANS_MODE_SHIFT);
	out.flags = flags;
	out.slots_01 = (albedo_slot & 0xFFFFu) | ((detail_slot & 0xFFFFu) << 16u);
	out.slots_23 = (detail2_slot & 0xFFFFu) | ((micro_slot & 0xFFFFu) << 16u);
	out.slots_45 = (normal_slot & 0xFFFFu) | ((orm_slot & 0xFFFFu) << 16u);
	out.slots_67 = (multi_slot & 0xFFFFu) | ((illum_slot & 0xFFFFu) << 16u);
	out.slots_89 = (cube_slot & 0xFFFFu) | ((alpha_slot & 0xFFFFu) << 16u);
	out.f0_perp_rg = pbr_pack_f16x2(f0_perp_lin[0], f0_perp_lin[1]);
	out.f0_perp_b_rough = pbr_pack_f16x2(f0_perp_lin[2], base_roughness);
	out.f0_para_rg = pbr_pack_f16x2(f0_para_lin[0], f0_para_lin[1]);
	out.f0_para_b_cube_r = pbr_pack_f16x2(f0_para_lin[2], cube_r);
	out.curated_rr = pbr_pack_f16x2(curated_rough, curated_refl);
	out.base_tint_rg = pbr_pack_f16x2(base_tint_lin[0], base_tint_lin[1]);
	out.base_tint_b_ior = pbr_pack_f16x2(base_tint_lin[2], ior);
	out.spec_tint_rgba8 = (flags & PBR_MAT_HAS_SPEC_TINT) ? spec_tint :
		((set & 0x80000000u) ? (set & (0x80000000u | (255u << 10u))) : 0u);
	out.cube_tint_rgba8 = cube_tint;

	/* Pack Cache Line 1 (bytes 64..127) */
	out.emit_rad_rg = pbr_pack_f16x2(emit_rad[0], emit_rad[1]);
	out.emit_rad_b_scale = pbr_pack_f16x2(emit_rad[2], emission_scale);
	out.plasma_on_rgba8 = (plasma_on & 0x00FFFFFFu) | ((channel_flags & 0xFFu) << 24u);
	out.plasma_off_rgba8 = plasma_off;
	out.relief_pom_bump = pbr_pack_f16x2(materials.relief[mid][0], materials.relief[mid][1]);
	out.relief_ao_cutoff = pbr_pack_f16x2(materials.relief[mid][2], alpha_cutoff);
	out.coat_bump_scale = pbr_pack_f16x2(body, bump_scale);

	{
		uint32_t old_hdr = materials.pbr[mid].header;
		uint32_t old_fam = (old_hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK;
		uint32_t old_prof = (old_hdr >> PBR_HDR_ASTRA_PROF_SHIFT) & PBR_HDR_ASTRA_PROF_MASK;
		uint32_t new_fam = (out.header >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK;
		uint32_t new_prof = (out.header >> PBR_HDR_ASTRA_PROF_SHIFT) & PBR_HDR_ASTRA_PROF_MASK;

		if ((old_fam == XGPU_SCENERY_FAMILY_ARCH || new_fam == XGPU_SCENERY_FAMILY_ARCH) &&
			(old_fam != new_fam || old_prof != new_prof))
			materials.arch_gen++;
	}
	materials.pbr[mid] = out;
}

static void materials_sync_pbr(void)
{
	uint64_t evals_serial;
	uint32_t material;

	materials_read();
	if (materials_update_cubes())
		materials.pbr_dirty = 1;
	evals_serial = xgpu_vulkan_rt_material_evals_serial();
	if (evals_serial != materials.evals_serial)
	{
		materials.evals_serial = evals_serial;
		materials.pbr_dirty = 1;
	}
	if (materials.pbr_dirty)
	{
		for (material = 0u; material < MATERIALS_MOST; material++)
			materials_bake_canonical_pbr_one(material);
		materials.pbr_dirty = 0;
		materials.pbr_buffer_dirty = 1;
	}
	if (materials.pbr_buffer && materials.pbr_buffer_dirty)
	{
		xgpu_vulkan_buffer_write(materials.pbr_buffer, 0, materials.pbr, sizeof(materials.pbr), 0);
		materials.pbr_buffer_dirty = 0;
	}
}

/* One-time runtime consistency check of the declarative Astra asset study manifest
 * (xgpu_vulkan_asset_manifest.h) against docs/asset-handoff-spec.md invariants. */
static void materials_validate_asset_manifest_once(void)
{
	static int validated = 0;
	uint32_t i, study_reserved_slots = 0u, total_bake_slots;
	uint32_t warnings = 0u;

	if (validated)
		return;
	validated = 1;

	for (i = 0u; i < XGPU_ASSET_STUDY_MANIFEST_COUNT; i++)
	{
		const struct xgpu_asset_study_manifest *st = &xgpu_asset_study_manifest[i];
		uint32_t expected_bucket = xgpu_asset_manifest_family_bucket(st->scenery_family);

		if (st->scenery_family == XGPU_SCENERY_FAMILY_NONE || st->scenery_family > XGPU_ASSET_FAMILY_MAX ||
			st->shade_bucket != expected_bucket || st->bake_mode >= (uint32_t)XGPU_ASSET_BAKE_MODE_COUNT)
		{
			host_logf(HOST_LOG_WARN,
				"vulkan: asset manifest mismatch for study '%s' (family=%u bucket=%s expected=%s mode=%s)",
				st->study_name ? st->study_name : "<null>", st->scenery_family,
				xgpu_asset_manifest_bucket_name(st->shade_bucket),
				xgpu_asset_manifest_bucket_name(expected_bucket),
				xgpu_asset_manifest_bake_mode_name(st->bake_mode));
			warnings++;
		}
		study_reserved_slots += st->bake_slots_reserved;
	}
	for (i = 0u; i < XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT; i++)
	{
		const struct xgpu_asset_human_profile_entry *hp = &xgpu_asset_human_profile_manifest[i];

		if (hp->profile_id > XGPU_ASSET_HUMAN_PROFILE_MAX_ID ||
			!xgpu_asset_is_power_of_two(hp->bake_size) || !hp->toksvig_mips)
		{
			host_logf(HOST_LOG_WARN,
				"vulkan: asset manifest invalid human profile %u (%s, bake_size=%u, toksvig=%d)",
				hp->profile_id, hp->study_name ? hp->study_name : "<null>",
				hp->bake_size, hp->toksvig_mips);
			warnings++;
		}
	}
	for (i = 0u; i < XGPU_ASSET_BAKE_MANIFEST_COUNT; i++)
	{
		const struct xgpu_asset_bake_entry *be = &xgpu_asset_bake_manifest[i];

		if (!be->material_name || !be->material_name[0] ||
			be->recipe_id < XGPU_ASSET_RECIPE_ID_MIN || be->recipe_id > XGPU_ASSET_RECIPE_ID_MAX ||
			!xgpu_asset_is_power_of_two(be->bake_width) || !xgpu_asset_is_power_of_two(be->bake_height) ||
			!be->toksvig_mips)
		{
			host_logf(HOST_LOG_WARN,
				"vulkan: asset manifest invalid bake entry %u (%s, recipe=%u, %ux%u, toksvig=%d)",
				i, be->material_name ? be->material_name : "<null>",
				be->recipe_id, be->bake_width, be->bake_height, be->toksvig_mips);
			warnings++;
		}
	}
	total_bake_slots = (XGPU_ASSET_BAKE_MANIFEST_COUNT + XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT +
		XGPU_ASSET_CHIEF_BAKE_COUNT + XGPU_ASSET_ELITE_BAKE_COUNT +
		XGPU_ASSET_GRUNT_BAKE_COUNT + XGPU_ASSET_SPIRIT_BAKE_COUNT +
		XGPU_ASSET_FLOOD_BAKE_COUNT + XGPU_ASSET_HUNTER_BAKE_COUNT) * XGPU_ASSET_TRACK4_SLOTS_PER_BAKE;
	if (study_reserved_slots != (XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT + XGPU_ASSET_CHIEF_BAKE_COUNT +
			XGPU_ASSET_ELITE_BAKE_COUNT + XGPU_ASSET_GRUNT_BAKE_COUNT + XGPU_ASSET_SPIRIT_BAKE_COUNT +
			XGPU_ASSET_FLOOD_BAKE_COUNT + XGPU_ASSET_HUNTER_BAKE_COUNT) *
			XGPU_ASSET_TRACK4_SLOTS_PER_BAKE ||
		total_bake_slots > XGPU_ASSET_TRACK4_BINDLESS_BUDGET)
	{
		host_logf(HOST_LOG_WARN,
			"vulkan: asset manifest Track 4 slot budget mismatch (study=%u total=%u budget=%u)",
			study_reserved_slots, total_bake_slots, XGPU_ASSET_TRACK4_BINDLESS_BUDGET);
		warnings++;
	}
	if (materials.logging && warnings == 0u)
	{
		const struct xgpu_asset_study_manifest *human_study =
			xgpu_asset_manifest_find_study_by_family(XGPU_SCENERY_FAMILY_HUMAN);

		host_logf(HOST_LOG_INFO,
			"vulkan: asset manifest verified (%u studies, %u FP bakes, %u human profiles, %u/%u Track 4 slots, human=%s)",
			XGPU_ASSET_STUDY_MANIFEST_COUNT, XGPU_ASSET_BAKE_MANIFEST_COUNT,
			XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT, total_bake_slots, XGPU_ASSET_TRACK4_BINDLESS_BUDGET,
			human_study ? xgpu_asset_manifest_bake_mode_name(human_study->bake_mode) : "none");
	}
}

/* Overlay Schema v2 reviewed finishes, preserving existing lamp power and relief unless
explicitly specified. The ordinary table stays in force for every unreviewed shader. The upper
bits of set are available only on materials without an explicit specular tint. */
static void materials_finish(const char *path, struct materials_curated *cur, float *glow_light_out)
{
	static const struct
	{
		const char *path;
		uint16_t f0;
		uint8_t polished, recess, coat, flags, arch_prof, ch_flags;
		float glow_light;
	} finishes[] = {
#include "xgpu_vulkan_pt_finishes.inc"
	};
	int start = 0, end = (int)(sizeof(finishes) / sizeof(finishes[0]));

	while (start < end)
	{
		int mid = (start + end) / 2;
		int order = strcmp(path, finishes[mid].path);

		if (order < 0)
			end = mid;
		else if (order > 0)
			start = mid + 1;
		else
		{
			float r = finishes[mid].polished / 255.0f, f0 = finishes[mid].f0 / 65535.0f;

			cur->set |= (1u << 0) | (1u << 4);
			cur->values[0] = r;
			cur->values[4] = f0;
			cur->finish_flags = finishes[mid].flags;
			cur->finish_arch_prof = finishes[mid].arch_prof;
			cur->finish_ch_flags = finishes[mid].ch_flags;
			cur->finish_coat = finishes[mid].coat / 255.0f;
			if ((finishes[mid].flags & PT_FINISH_F_HAS_GLOW) != 0u && finishes[mid].glow_light >= 0.0f &&
				glow_light_out)
				*glow_light_out = finishes[mid].glow_light;
			if (materials.finish_mode == 2 && finishes[mid].polished != finishes[mid].recess &&
				!(cur->set & MATERIALS_SPECULAR_TINT))
				cur->set = (cur->set & ~(0x80000000u | (255u << 10u))) |
					0x80000000u | ((uint32_t)finishes[mid].recess << 10u);
			return;
		}
	}
}

/* the material's curated overrides from its name's entry (none: zeros); whether it has
one. Exact path matches take precedence over '*' wildcard entries; among
wildcards, the entry with the most literal characters wins. */
static int materials_match(uint32_t material)
{
	struct materials_curated *cur = &materials.curated[material];
	char *folded;
	int k, field, best = -1, best_score = -1;

	memset(cur, 0, sizeof(*cur));
	materials.glow_light[material] = materials.glow_light_default;
	materials.relief[material][0] = 0.0f;
	materials.relief[material][1] = 0.0f;
	materials.relief[material][2] = 0.0f;
	if (!materials.names[material] || !materials.entry_count || !(folded = strdup(materials.names[material])))
	{
		materials_bake_canonical_pbr_one(material);
		return 0;
	}
	materials_fold(folded);
	for (k = 0; k < materials.entry_count; k++)
	{
		const char *path = materials.entries[k].path;

		if (!path)
			continue;
		if (!strchr(path, '*'))
		{
			if (!strcmp(path, folded))
			{
				best = k;
				break;
			}
		}
		else if (materials_glob_match(path, folded))
		{
			int score = 0;
			const char *p;

			for (p = path; *p; p++)
				if (*p != '*')
					score++;
			if (score > best_score)
			{
				best = k;
				best_score = score;
			}
		}
	}
	if (best >= 0)
	{
		cur->set = materials.entries[best].set;
		cur->spec_tint_rgba8 = materials.entries[best].spec_tint_rgba8;
		for (field = 0; field < MATERIALS_FIELDS; field++)
			cur->values[field] = materials.entries[best].values[field];
		if (materials.entries[best].glow_light >= 0.0f)
			materials.glow_light[material] = materials.entries[best].glow_light;
		materials.relief[material][0] = materials.entries[best].parallax;
		materials.relief[material][1] = materials.entries[best].relief_bump;
		materials.relief[material][2] = materials.entries[best].relief_ao;
	}
	if (materials.finish_mode && xgpu_vulkan_pt_on())
		materials_finish(folded, cur, &materials.glow_light[material]);
	materials_bake_canonical_pbr_one(material);
	free(folded);
	return cur->set != 0u || materials.glow_light[material] != materials.glow_light_default ||
		materials.relief[material][0] > 0.0f || materials.relief[material][1] > 0.0f ||
		materials.relief[material][2] > 0.0f;
}

static int materials_is_terrain_family(uint8_t fam)
{
	return fam == XGPU_SCENERY_FAMILY_TERRAIN ||
		fam == XGPU_SCENERY_FAMILY_CLIFF ||
		fam == XGPU_SCENERY_FAMILY_ROCK ||
		fam == XGPU_SCENERY_FAMILY_FLORA_BARK ||
		fam == XGPU_SCENERY_FAMILY_FLORA_LEAF;
}

void xgpu_vulkan_lt2_materials_names(const struct xgpu_stream_lt_material_names *record, const void *data)
{
	const struct xgpu_lt_material_name *names = data;
	uint32_t k, low = MATERIALS_MOST, high = 0;
	int terrain_named = 0;

	/* (kept whatever the lighting now: the names come as the map's
	materials are made, before the game's first light list turns the
	ray-traced lighting on) */
	if (!record)
		return;
	materials_read();
	rt_handoff_init();
	materials_validate_asset_manifest_once();
	/* (none: the map's names let go of, and their overrides) */
	if (!record->count)
	{
		xgpu_vulkan_surface_synth_reset();
		xgpu_vulkan_scenery_reset();
		for (k = 0; k < MATERIALS_MOST; k++)
		{
			free(materials.names[k]);
			materials.names[k] = NULL;
		}
		memset(materials.curated, 0, sizeof(materials.curated));
		memset(materials.relief, 0, sizeof(materials.relief));
		memset(materials.cube_version, 0, sizeof(materials.cube_version));
		memset(materials.cube_r, 0, sizeof(materials.cube_r));
		memset(materials.cube_tint, 0, sizeof(materials.cube_tint));
		memset(materials.scenery_family, 0, sizeof(materials.scenery_family));
		memset(materials.scenery_profile, 0, sizeof(materials.scenery_profile));
		materials.map_biome = UINT32_MAX;
		materials.is_campaign = 0;
		materials.is_multiplayer = 0;
		materials.scenery_gen++;
		materials.terrain_gen++;
		materials.arch_gen++;
		xgpu_vulkan_lt2_materials_reset();
		return;
	}
	if (!names)
		return;
	for (k = 0; k < record->count; k++)
	{
		uint32_t material = names[k].index;
		char name[XGPU_LT_MATERIAL_NAME_BYTES];
		int name_changed;

		if (material >= MATERIALS_MOST)
			continue;
		memcpy(name, names[k].name, sizeof(name));
		name[sizeof(name) - 1] = 0;
		name_changed = (!materials.names[material] || strcmp(materials.names[material], name) != 0);
		if (name_changed && ((materials.names[material] && xgpu_vulkan_terrain_shader_shapes(materials.names[material])) ||
			xgpu_vulkan_terrain_shader_shapes(name)))
			terrain_named = 1;
		free(materials.names[material]);
		materials.names[material] = strdup(name);
		if (materials_match(material))
		{
			const struct materials_curated *cur = &materials.curated[material];
			char said[256];
			int field, at = 0;

			said[0] = 0;
			for (field = 0; field < MATERIALS_FIELDS && at < (int)sizeof(said); field++)
				if (cur->set & (1u << field))
					at += snprintf(said + at, sizeof(said) - (size_t)at, " %s %g",
						materials_fields[field], (double)cur->values[field]);
			if (materials.glow_light[material] != materials.glow_light_default && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " glow_light %g", (double)materials.glow_light[material]);
			if (materials.relief[material][0] > 0.0f && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " parallax %g", (double)materials.relief[material][0]);
			if (materials.relief[material][1] > 0.0f && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " relief_bump %g", (double)materials.relief[material][1]);
			if (materials.relief[material][2] > 0.0f && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " relief_ao %g", (double)materials.relief[material][2]);
			if ((cur->set & MATERIALS_RUBBER_METAL) != 0u && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " rubber_metal");
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: material %u (%s):%s", material, name, said);
		}
		else if (materials.logging)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: material %u is %s", material, name);
		low = material < low ? material : low;
		high = material > high ? material : high;
	}
	/* Re-detect map biome & campaign/multiplayer scope across all loaded names (multiple batches may arrive)
	and refresh canonical PbrMaterial Astra header bits on all classified materials. */
	{
		uint32_t new_biome = xgpu_vulkan_scenery_detect_map_biome((const char *const *)materials.names, MATERIALS_MOST);
		int map_scope = xgpu_vulkan_scenery_map_scope((const char *const *)materials.names, MATERIALS_MOST);
		int new_campaign = (map_scope == 1);
		int new_multiplayer = (map_scope == 2);
		int scope_changed = (new_biome != materials.map_biome ||
			new_campaign != materials.is_campaign ||
			new_multiplayer != materials.is_multiplayer);
		int scenery_changed = scope_changed;
		int terrain_changed = scope_changed || terrain_named;

		materials.map_biome = new_biome;
		materials.is_campaign = new_campaign;
		materials.is_multiplayer = new_multiplayer;
		for (k = 0; k < MATERIALS_MOST; k++)
		{
			uint8_t fam = 0u, prof = 0u;

			if (materials.names[k])
			{
				xgpu_vulkan_scenery_classify_shader_ex_u8(materials.names[k], new_biome, map_scope, &fam, &prof);
				if (fam == XGPU_SCENERY_FAMILY_NONE)
				{
					const char *cov_env = getenv("HALO_SCENERY_COVENANT");

					if (!(cov_env && strcmp(cov_env, "0") == 0))
					{
						char folded_sc[256];

						pbr_fold_name(materials.names[k], folded_sc, sizeof(folded_sc));
						if (strcmp(folded_sc, "levels/b40/scenery/b40_metal_wide/shaders/b40_metaldamaged") == 0 ||
							strcmp(folded_sc, "levels/b40/scenery/b40_ctorch/shaders/ctorch") == 0)
						{
							fam = (uint8_t)XGPU_SCENERY_FAMILY_COV_SCENERY;
							prof = (uint8_t)XGPU_SCENERY_COV_METAL;
						}
					}
				}
			}
			if (materials.scenery_family[k] != fam || materials.scenery_profile[k] != prof)
			{
				uint8_t old_fam = materials.scenery_family[k];

				if (old_fam == XGPU_SCENERY_FAMILY_CHIEF && fam != XGPU_SCENERY_FAMILY_CHIEF)
				{
					materials.pbr_synth_norm[k] = 0u;
					materials.pbr_synth_orm[k] = 0u;
				}
				if (materials_is_terrain_family(old_fam) || materials_is_terrain_family(fam))
					terrain_changed = 1;
				materials.scenery_family[k] = fam;
				materials.scenery_profile[k] = prof;
				scenery_changed = 1;
			}
		}
		if (scenery_changed)
		{
			for (k = 0; k < MATERIALS_MOST; k++)
			{
				if (materials.names[k] || materials.scenery_family[k])
					materials_bake_canonical_pbr_one(k);
			}
			materials.scenery_gen++;
			if (terrain_changed)
				materials.terrain_gen++;
			if (scope_changed)
				materials.arch_gen++;
			materials.pbr_dirty = 1;
			materials.pbr_buffer_dirty = 1;
			low = 0u;
			high = MATERIALS_MOST - 1u;
		}
		else if (low <= high)
		{
			for (k = low; k <= high; k++)
			{
				if (materials.scenery_family[k])
					materials_bake_canonical_pbr_one(k);
			}
			materials.scenery_gen++;
			if (terrain_changed)
				materials.terrain_gen++;
		}
	}
	if (low <= high)
	{
		if (materials.pbr_buffer)
		{
			if (materials.pbr_buffer_dirty)
			{
				xgpu_vulkan_buffer_write(materials.pbr_buffer, 0, materials.pbr, sizeof(materials.pbr), 0);
				materials.pbr_buffer_dirty = 0;
			}
			else
			{
				xgpu_vulkan_buffer_write(materials.pbr_buffer,
					low * (uint32_t)sizeof(materials.pbr[0]), &materials.pbr[low],
					(high - low + 1u) * (uint32_t)sizeof(materials.pbr[0]), 0);
			}
		}
		else
			materials.pbr_buffer_dirty = 1;
	}
}

const char *xgpu_vulkan_lt2_material_name(uint32_t material)
{
	return material < MATERIALS_MOST && materials.names[material] ? materials.names[material] : "";
}

uint32_t xgpu_vulkan_lt2_material_scenery(uint32_t material, uint32_t *out_profile)
{
	if (material >= MATERIALS_MOST)
	{
		if (out_profile)
			*out_profile = 0u;
		return 0u;
	}
	if (materials.scenery_family[material] != 0u)
	{
		if (out_profile)
			*out_profile = (uint32_t)materials.scenery_profile[material];
		return (uint32_t)materials.scenery_family[material];
	}
	if (!materials.pbr_synthetic[material])
	{
		uint32_t hdr = materials.pbr[material].header;
		uint32_t fam = (hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK;

		if (fam == XGPU_SCENERY_FAMILY_ARCH)
		{
			if (out_profile)
				*out_profile = (hdr >> PBR_HDR_ASTRA_PROF_SHIFT) & PBR_HDR_ASTRA_PROF_MASK;
			return fam;
		}
	}
	if (out_profile)
		*out_profile = 0u;
	return 0u;
}

uint32_t xgpu_vulkan_lt2_materials_scenery_gen(void)
{
	return materials.scenery_gen;
}

uint32_t xgpu_vulkan_lt2_materials_terrain_gen(void)
{
	return materials.terrain_gen;
}

uint32_t xgpu_vulkan_lt2_materials_arch_gen(void)
{
	return materials.arch_gen;
}

uint32_t xgpu_vulkan_lt2_materials_class_gen(void)
{
	return materials.terrain_gen;
}

uint32_t xgpu_vulkan_lt2_materials_map_biome(void)
{
	return materials.map_biome;
}

void xgpu_vulkan_lt2_materials_frame(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_buffer *pbr_buf = xgpu_vulkan_lt2_materials_pbr_buffer();

	if (pbr_buf)
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PBR_MATERIALS, pbr_buf);
}

/* a material's emission_scale, the table's where its entry sets it, else 1
(the bake's glows' light, xgpu_vulkan_lt2_bake.c's lt2_bake_glows) */
float xgpu_vulkan_lt2_material_emission_scale(uint32_t material)
{
	uint32_t w26;

	if (material >= PBR_MATERIALS_MAX)
		return 1.0f;
	w26 = materials.pbr[material].emit_rad_b_scale;
	if (w26 == 0u && materials.pbr[material].base_tint_b_ior == 0u)
		return 1.0f;
	return pbr_f16_to_f32((uint16_t)(w26 >> 16u));
}

/* whether a material's entry sets its emission_scale (an authored choice:
the bake's additive surfaces with no lamp emit only so, xgpu_vulkan_lt2_
bake.c's lt2_bake_glows_decide) */
int xgpu_vulkan_lt2_material_emission_set(uint32_t material)
{
	return material < MATERIALS_MOST && (materials.curated[material].set & (1u << 3u)) != 0u;
}

int xgpu_vulkan_lt2_material_pt_uses_tag_power(uint32_t material)
{
	return material < PBR_MATERIALS_MAX && (materials.pbr[material].flags & PBR_MAT_PT_TAG_POWER) != 0u;
}

float xgpu_vulkan_lt2_material_glow_light(uint32_t material)
{
	materials_read();
	return material < MATERIALS_MOST && materials.names[material] ? materials.glow_light[material] :
		materials.glow_light_default;
}

int xgpu_vulkan_lt2_material_relief(uint32_t material, float *parallax, float *bump, float *ao)
{
	float p = 0.0f, b = 0.0f, a = 0.0f;
	int rubber_metal = 0;

	materials_read();
	if (material < PBR_MATERIALS_MAX && materials.names[material])
	{
		const struct xgpu_pbr_material *pm = &materials.pbr[material];

		p = pbr_f16_to_f32((uint16_t)(pm->relief_pom_bump & 0xFFFFu));
		b = pbr_f16_to_f32((uint16_t)(pm->relief_pom_bump >> 16u));
		a = pbr_f16_to_f32((uint16_t)(pm->relief_ao_cutoff & 0xFFFFu));
		rubber_metal = (pm->flags & PBR_MAT_RUBBER_METAL) != 0u;
	}
	if (rubber_metal)
		a += XGPU_VULKAN_LT2_RELIEF_RUBBER_METAL_BIAS;
	if (parallax)
		*parallax = p;
	if (bump)
		*bump = b;
	if (ao)
		*ao = a;
	return p > 0.0f || b > 0.0f || a > 0.0f;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_materials_pbr_buffer(void)
{
	materials_sync_pbr();
	if (!materials.pbr_buffer)
	{
		materials.pbr_buffer = xgpu_vulkan_lt2_buffer((uint32_t)(PBR_MATERIALS_MAX * sizeof(struct xgpu_pbr_material)));
		if (materials.pbr_buffer)
			materials.pbr_buffer_dirty = 1;
	}
	if (materials.pbr_buffer && materials.pbr_buffer_dirty)
	{
		xgpu_vulkan_buffer_write(materials.pbr_buffer, 0, materials.pbr, sizeof(materials.pbr), 0);
		materials.pbr_buffer_dirty = 0;
	}
	return materials.pbr_buffer;
}

void xgpu_vulkan_lt2_materials_attach_synth_family(uint32_t mat_id, uint16_t norm_slot, uint16_t orm_slot,
	uint8_t synth_family)
{
	if (mat_id >= PBR_MATERIALS_MAX)
		return;
	if (materials.pbr_synth_albedo[mat_id] == 0u &&
		materials.pbr_synth_norm[mat_id] == norm_slot &&
		materials.pbr_synth_orm[mat_id] == orm_slot &&
		materials.pbr_synth_family[mat_id] == synth_family)
		return;
	materials.pbr_synth_albedo[mat_id] = 0u;
	materials.pbr_synth_norm[mat_id] = norm_slot;
	materials.pbr_synth_orm[mat_id] = orm_slot;
	materials.pbr_synth_family[mat_id] = synth_family;
	materials_bake_canonical_pbr_one(mat_id);
	materials.pbr_buffer_dirty = 1;
}

void xgpu_vulkan_lt2_materials_attach_synth_albedo(uint32_t mat_id, uint16_t albedo_slot,
	uint16_t norm_slot, uint16_t orm_slot, uint8_t synth_family)
{
	if (mat_id >= PBR_MATERIALS_MAX)
		return;
	if (materials.pbr_synth_albedo[mat_id] == albedo_slot &&
		materials.pbr_synth_norm[mat_id] == norm_slot &&
		materials.pbr_synth_orm[mat_id] == orm_slot &&
		materials.pbr_synth_family[mat_id] == synth_family)
		return;
	materials.pbr_synth_albedo[mat_id] = albedo_slot;
	materials.pbr_synth_norm[mat_id] = norm_slot;
	materials.pbr_synth_orm[mat_id] = orm_slot;
	materials.pbr_synth_family[mat_id] = synth_family;
	materials_bake_canonical_pbr_one(mat_id);
	materials.pbr_buffer_dirty = 1;
}

void xgpu_vulkan_lt2_materials_attach_synth(uint32_t mat_id, uint16_t norm_slot, uint16_t orm_slot)
{
	xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, norm_slot, orm_slot, 0u);
}

void xgpu_vulkan_lt2_materials_clear_synth_family(uint8_t synth_family)
{
	uint32_t mat_id;
	int changed = 0;

	if (synth_family == 0u)
		return;
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		if (materials.pbr_synth_family[mat_id] == synth_family)
		{
			materials.pbr_synth_albedo[mat_id] = 0u;
			materials.pbr_synth_norm[mat_id] = 0u;
			materials.pbr_synth_orm[mat_id] = 0u;
			materials.pbr_synth_family[mat_id] = 0u;
			materials_bake_canonical_pbr_one(mat_id);
			changed = 1;
		}
	}
	if (changed)
		materials.pbr_buffer_dirty = 1;
}

int xgpu_vulkan_lt2_material_reconstruct_info(uint32_t mat_id, struct xgpu_pbr_reconstruct_info *out)
{
	const struct xgpu_pbr_material *pm;
	uint32_t hdr, flags, domain, fam;
	uint32_t norm_slot, albedo_slot;

	if (mat_id >= PBR_MATERIALS_MAX || !out)
		return 0;
	if (materials.pbr_dirty)
		materials_sync_pbr();
	memset(out, 0, sizeof(*out));
	if (materials.pbr_synthetic[mat_id])
		return 0;
	if (materials.pbr_synth_norm[mat_id] != 0u ||
		materials.pbr_synth_orm[mat_id] != 0u ||
		materials.pbr_synth_albedo[mat_id] != 0u)
		return 0;
	pm = &materials.pbr[mat_id];
	flags = pm->flags;
	if ((flags & PBR_MAT_VALID) == 0u)
		return 0;
	/* Never override dynamic mirrors, pre-authored ORM maps, or bump-as-spec-mask.
	 * Note: PBR_MAT_HAS_TEX_ANIM is UV-scroll / plasma animation on static bitmaps,
	 * which stays 100% periodic and valid on reconstructed textures. */
	if ((flags & (PBR_MAT_IS_DYNAMIC_MIRROR |
		PBR_MAT_HAS_ORM_MAP | PBR_MAT_ORM_IS_SYNTH | PBR_MAT_BUMP_IS_SPEC_MASK)) != 0u)
		return 0;
	hdr = pm->header;
	domain = (hdr >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK;
	fam = (hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK;
	if (domain == PBR_DOMAIN_SENV || domain == PBR_DOMAIN_SENV_ON_MODEL)
	{
		/* Skip outdoor terrain/cliff/rock/flora (dedicated procedural PBR evaluators) */
		if (fam == XGPU_SCENERY_FAMILY_TERRAIN || fam == XGPU_SCENERY_FAMILY_CLIFF ||
			fam == XGPU_SCENERY_FAMILY_ROCK || fam == XGPU_SCENERY_FAMILY_FLORA_BARK ||
			fam == XGPU_SCENERY_FAMILY_FLORA_LEAF)
			return 0;
	}
	else if (domain == PBR_DOMAIN_SOSO)
	{
		/* Extend Strike 1 to un-baked architectural scenery/doors/consoles only:
		 * never touch foliage, dedicated Track 4 actor/vehicle/weapon families, or
		 * materials with authored Sobel/POM relief maps. */
		if ((flags & (PBR_MAT_FOLIAGE | PBR_MAT_HAS_RELIEF)) != 0u)
			return 0;
		if (fam != XGPU_SCENERY_FAMILY_NONE && fam != XGPU_SCENERY_FAMILY_ARCH &&
			fam != XGPU_SCENERY_FAMILY_COV_SCENERY)
			return 0;
	}
	else
	{
		return 0;
	}
	albedo_slot = pm->slots_01 & 0xFFFFu;
	if ((flags & PBR_MAT_HAS_ALBEDO_MAP) == 0u || albedo_slot == 0u)
		return 0;
	norm_slot = pm->slots_45 & 0xFFFFu;
	out->domain = (uint8_t)domain;
	out->astra_fam = (uint8_t)fam;
	out->has_albedo = 1u;
	out->has_bump = ((flags & PBR_MAT_HAS_NORMAL_MAP) != 0u && norm_slot != 0u) ? 1u : 0u;
	out->bump_is_dx = ((flags & PBR_MAT_NORMAL_IS_DX_TANGENT) != 0u) ? 1u : 0u;
	out->bump_uv_matches_base = (!out->has_bump ||
		((pm->uv_scale_3[0] == 0.0f || fabsf(pm->uv_scale_3[0] - 1.0f) < 1.0e-3f) &&
		 (pm->uv_scale_3[1] == 0.0f || fabsf(pm->uv_scale_3[1] - 1.0f) < 1.0e-3f))) ? 1u : 0u;
	out->alpha_tested = ((flags & PBR_MAT_ALPHA_TESTED) != 0u) ? 1u : 0u;
	out->is_arch = (fam == XGPU_SCENERY_FAMILY_ARCH) ? 1u : 0u;
	return 1;
}

void xgpu_vulkan_lt2_materials_attach_reconstructed(uint32_t mat_id, uint16_t albedo_slot, uint16_t norm_slot)
{
	if (mat_id >= PBR_MATERIALS_MAX)
		return;
	if (materials.pbr_reconstruct_albedo[mat_id] == albedo_slot &&
		materials.pbr_reconstruct_norm[mat_id] == norm_slot)
		return;
	materials.pbr_reconstruct_albedo[mat_id] = albedo_slot;
	materials.pbr_reconstruct_norm[mat_id] = norm_slot;
	materials_bake_canonical_pbr_one(mat_id);
	materials.pbr_buffer_dirty = 1;
}

void xgpu_vulkan_lt2_materials_clear_reconstructed(void)
{
	uint32_t mat_id;
	int changed = 0;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		if (materials.pbr_reconstruct_albedo[mat_id] != 0u ||
			materials.pbr_reconstruct_norm[mat_id] != 0u)
		{
			materials.pbr_reconstruct_albedo[mat_id] = 0u;
			materials.pbr_reconstruct_norm[mat_id] = 0u;
			materials_bake_canonical_pbr_one(mat_id);
			changed = 1;
		}
	}
	if (changed)
		materials.pbr_buffer_dirty = 1;
}

void xgpu_vulkan_lt2_materials_set_synthetic(uint32_t mat_id, const struct xgpu_pbr_material *mat)
{
	struct xgpu_pbr_material patched;

	if (mat_id >= PBR_MATERIALS_MAX || !mat)
		return;
	patched = *mat;
	if (((patched.header >> PBR_HDR_SURF_SHIFT) & PBR_HDR_SURF_MASK) == PBR_SURF_FOLIAGE_THIN &&
		(patched.coat_bump_scale & 0xFFFFu) == 0u)
	{
		patched.coat_bump_scale = (patched.coat_bump_scale & 0xFFFF0000u) |
			(uint32_t)pbr_f32_to_f16(0.24f);
	}
	materials.pbr[mat_id] = patched;
	materials.pbr_synthetic[mat_id] = 1u;
	materials.pbr_buffer_dirty = 1;
}

int xgpu_vulkan_lt2_materials_clone_synth_profile(uint32_t dst_mat_id, uint32_t src_mat_id,
	uint16_t norm_slot, uint16_t orm_slot, uint8_t astra_fam, uint8_t astra_prof)
{
	struct xgpu_pbr_material cloned;
	uint32_t hdr;

	if (dst_mat_id >= PBR_MATERIALS_MAX || src_mat_id >= PBR_MATERIALS_MAX ||
		norm_slot == 0u || orm_slot == 0u)
		return 0;
	materials_bake_canonical_pbr_one(src_mat_id);
	cloned = materials.pbr[src_mat_id];
	if ((cloned.flags & PBR_MAT_VALID) == 0u)
		return 0;
	hdr = cloned.header;
	hdr &= ~(PBR_HDR_ASTRA_FAM_MASK << PBR_HDR_ASTRA_FAM_SHIFT);
	hdr &= ~(PBR_HDR_ASTRA_PROF_MASK << PBR_HDR_ASTRA_PROF_SHIFT);
	hdr |= ((uint32_t)astra_fam & PBR_HDR_ASTRA_FAM_MASK) << PBR_HDR_ASTRA_FAM_SHIFT;
	hdr |= ((uint32_t)astra_prof & PBR_HDR_ASTRA_PROF_MASK) << PBR_HDR_ASTRA_PROF_SHIFT;
	cloned.header = hdr;
	cloned.flags |= PBR_MAT_VALID | PBR_MAT_HAS_NORMAL_MAP | PBR_MAT_NORMAL_IS_DX_TANGENT |
		PBR_MAT_HAS_ORM_MAP | PBR_MAT_ORM_IS_SYNTH;
	cloned.slots_45 = (uint32_t)norm_slot | ((uint32_t)orm_slot << 16u);
	xgpu_vulkan_lt2_materials_set_synthetic(dst_mat_id, &cloned);
	return 1;
}

void xgpu_vulkan_lt2_materials_set_eval_fields(uint32_t mat_id, const struct xgpu_pbr_eval_input *in)
{
	struct xgpu_pbr_eval_input *dst;
	uint32_t mask;

	if (mat_id >= PBR_MATERIALS_MAX || !in)
		return;
	dst = &materials.pbr_eval[mat_id];
	mask = in->present_mask ? in->present_mask :
		(XGPU_PBR_EVAL_HAS_MATERIAL | XGPU_PBR_EVAL_HAS_EVAL | XGPU_PBR_EVAL_HAS_DEFAULTS);
	if ((mask & XGPU_PBR_EVAL_HAS_MATERIAL) != 0u)
	{
		dst->mat_kind = in->mat_kind;
		dst->mat_flags = in->mat_flags;
		dst->alpha_cutoff = in->alpha_cutoff;
		dst->alpha_map = in->alpha_map;
		dst->alpha_scale[0] = in->alpha_scale[0];
		dst->alpha_scale[1] = in->alpha_scale[1];
		dst->base_map = in->base_map;
		dst->detail_map = in->detail_map;
		dst->detail_scale = in->detail_scale;
		dst->multipurpose_map = in->multipurpose_map;
		dst->bump_map = in->bump_map;
		dst->normal_map = in->normal_map;
		dst->orm_map = in->orm_map;
		dst->lightmap = in->lightmap;
		dst->self_illumination = in->self_illumination;
		materials.pbr_eval_mask[mat_id] |= XGPU_PBR_EVAL_HAS_MATERIAL;
	}
	if ((mask & XGPU_PBR_EVAL_HAS_EVAL) != 0u)
	{
		dst->eval_class_bits = in->eval_class_bits;
		memcpy(dst->eval_slots, in->eval_slots, sizeof(dst->eval_slots));
		memcpy(dst->eval_detail_scale, in->eval_detail_scale, sizeof(dst->eval_detail_scale));
		memcpy(dst->eval_bump_scale, in->eval_bump_scale, sizeof(dst->eval_bump_scale));
		dst->eval_illumination_scale = in->eval_illumination_scale;
		dst->eval_material_color = in->eval_material_color;
		dst->eval_plasma_on = in->eval_plasma_on;
		dst->eval_plasma_off = in->eval_plasma_off;
		dst->eval_reflection_perpendicular = in->eval_reflection_perpendicular;
		dst->eval_reflection_parallel = in->eval_reflection_parallel;
		dst->eval_specular_brightness = in->eval_specular_brightness;
		dst->eval_lightmap_brightness_scale = in->eval_lightmap_brightness_scale;
		dst->eval_specular_perpendicular = in->eval_specular_perpendicular;
		dst->eval_specular_parallel = in->eval_specular_parallel;
		memcpy(dst->eval_intensity, in->eval_intensity, sizeof(dst->eval_intensity));
		dst->eval_radiosity_power = in->eval_radiosity_power;
		materials.pbr_eval_mask[mat_id] |= XGPU_PBR_EVAL_HAS_EVAL;
	}
	if ((mask & XGPU_PBR_EVAL_HAS_DEFAULTS) != 0u)
	{
		dst->default_2d_slot = in->default_2d_slot;
		dst->default_add_slot = in->default_add_slot;
		dst->default_detail_slot = in->default_detail_slot;
		dst->default_bump_slot = in->default_bump_slot;
		if (in->default_2d_slot)
			materials.default_slots[0] = in->default_2d_slot;
		if (in->default_add_slot)
			materials.default_slots[1] = in->default_add_slot;
		if (in->default_detail_slot)
			materials.default_slots[2] = in->default_detail_slot;
		if (in->default_bump_slot)
			materials.default_slots[3] = in->default_bump_slot;
	}
	materials_bake_canonical_pbr_one(mat_id);
	materials.pbr_buffer_dirty = 1;
}

void xgpu_vulkan_lt2_materials_reset(void)
{
	memset(materials.pbr, 0, sizeof(materials.pbr));
	memset(materials.pbr_synthetic, 0, sizeof(materials.pbr_synthetic));
	memset(materials.pbr_synth_albedo, 0, sizeof(materials.pbr_synth_albedo));
	memset(materials.pbr_synth_norm, 0, sizeof(materials.pbr_synth_norm));
	memset(materials.pbr_synth_orm, 0, sizeof(materials.pbr_synth_orm));
	memset(materials.pbr_synth_family, 0, sizeof(materials.pbr_synth_family));
	memset(materials.pbr_reconstruct_albedo, 0, sizeof(materials.pbr_reconstruct_albedo));
	memset(materials.pbr_reconstruct_norm, 0, sizeof(materials.pbr_reconstruct_norm));
	memset(materials.pbr_eval, 0, sizeof(materials.pbr_eval));
	memset(materials.pbr_eval_mask, 0, sizeof(materials.pbr_eval_mask));
	memset(materials.default_slots, 0, sizeof(materials.default_slots));
	materials.scenery_gen++;
	materials.terrain_gen++;
	materials.arch_gen++;
	materials.pbr_dirty = 1;
	materials.pbr_buffer_dirty = 0;
	if (materials.pbr_buffer)
		xgpu_vulkan_buffer_write(materials.pbr_buffer, 0, materials.pbr, sizeof(materials.pbr), 0);
}

void xgpu_vulkan_lt2_materials_shutdown(void)
{
	if (materials.pbr_buffer)
	{
		xgpu_vulkan_lt2_buffer_free(materials.pbr_buffer);
		materials.pbr_buffer = NULL;
	}
	memset(materials.cube_version, 0, sizeof(materials.cube_version));
	memset(materials.cube_r, 0, sizeof(materials.cube_r));
	memset(materials.cube_tint, 0, sizeof(materials.cube_tint));
	materials.evals_serial = 0;
	materials.pbr_dirty = 1;
	materials.pbr_buffer_dirty = 0;
	rt_handoff_shutdown();
}
