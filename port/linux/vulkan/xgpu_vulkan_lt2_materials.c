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
tag path), and each named material's entry, where there is one, goes into a
buffer of eight words a material (lt/lt2_material.glsl's
LT2_MATERIALS_BUFFER, lane I's third buffer slot): word 0 a bit for each
value set (LT2_MATERIAL_*), words 1 to 7 the values. A material with none
reads as none: each lane's derived value (an empty slot reads as zeros).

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
#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_rt.h"
#include "host.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "xgpu_vulkan_lt2_materials_table.inc"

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

/* (lt2_material.glsl's) */
#define MATERIALS_BUFFER (LT2_BUFFER_OWN_EFFECTS + 2)
#define MATERIALS_WORDS 16u
#define MATERIALS_FIELDS 7
#define MATERIALS_PT_TAG_POWER (1u << MATERIALS_FIELDS)
#define MATERIALS_RUBBER_METAL (1u << (MATERIALS_FIELDS + 1))
#define MATERIALS_SPECULAR_TINT (1u << (MATERIALS_FIELDS + 2))
#define MATERIALS_MOST XGPU_WORLD_RT_MATERIALS
_Static_assert(MATERIALS_MOST == PBR_MATERIALS_MAX, "MATERIALS_MOST must match PBR_MATERIALS_MAX");

/* Pre-baked unified PBR block (words 8..15 of each 64-byte material entry;
must match lt/lt2_material.glsl's PT_MAT_WORD_* and PT_MAT_FLAG_* exactly) */
#define PT_MAT_WORD_FLAGS           8u
#define PT_MAT_WORD_CUBE_R          9u
#define PT_MAT_WORD_CUBE_TINT       10u
#define PT_MAT_WORD_ENV_BASE_A2_Q   11u
#define PT_MAT_WORD_CURATED_ROUGH   12u
#define PT_MAT_WORD_CURATED_REFL    13u
#define PT_MAT_WORD_EMISSION_SCALE  14u
#define PT_MAT_WORD_SPEC_TINT       15u

#define PT_MAT_FLAG_VALID               (1u << 0u)
#define PT_MAT_FLAG_IS_MODEL            (1u << 1u)
#define PT_MAT_FLAG_IS_ENV              (1u << 2u)
#define PT_MAT_FLAG_HAS_REFL            (1u << 3u)
#define PT_MAT_FLAG_ENV_TOKSVIG         (1u << 4u)
#define PT_MAT_FLAG_HAS_CURATED_ROUGH   (1u << 5u)
#define PT_MAT_FLAG_HAS_CURATED_REFL    (1u << 6u)
#define PT_MAT_FLAG_HAS_CUBE_TINT       (1u << 7u)
#define PT_MAT_FLAG_HAS_SPEC_TINT       (1u << 8u)
#define PT_MAT_FLAG_IS_CONDUCTOR        (1u << 9u)
#define PT_MAT_SCENERY_FAMILY_SHIFT     XGPU_SCENERY_FAMILY_SHIFT
#define PT_MAT_SCENERY_FAMILY_MASK      XGPU_SCENERY_FAMILY_MASK
#define PT_MAT_SCENERY_PROFILE_SHIFT    XGPU_SCENERY_PROFILE_SHIFT
#define PT_MAT_SCENERY_PROFILE_MASK     XGPU_SCENERY_PROFILE_MASK

/* (HIT_EVALS class/flag bits, matching lt/lt2_pt_material.glsl) */
#define PT_MAT_EVAL_CLASS_ENVIRONMENT    1u
#define PT_MAT_EVAL_CLASS_MODEL          2u
#define PT_MAT_EVAL_BUMP_IS_SPECULAR_MASK (1u << 11)
#define PT_MAT_EVAL_SPECULAR_EXTRA_SHINY (1u << 17)
#define PT_MAT_EVAL_REFLECTION           (1u << 19)
#define PT_MAT_EVAL_DYNAMIC_MIRROR       (1u << 21)
#define PT_MAT_CONDUCTOR_THRESHOLD       0.2f
#define PT_MAT_FORMAT_PALETTIZED         0x0bu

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

static struct
{
	int read, logging, finish_mode;
	struct materials_entry *entries;
	int entry_count;
	char *names[MATERIALS_MOST];
	uint32_t words[MATERIALS_MOST * MATERIALS_WORDS];
	uint32_t spec_tint[MATERIALS_MOST];
	/* each material's object glow light (its entry's glow_light, else the
	default) and the default (HALO_LT2_OBJECT_GLOW_LIGHT in its place) */
	float glow_light[MATERIALS_MOST], glow_light_default;
	/* each material's host-side relief parameters: parallax, relief_bump, relief_ao */
	float relief[MATERIALS_MOST][3];
	/* GPU relief table (4096 x float[4]): { pom_depth, relief_bump, relief_ao, uintBitsToFloat(flags) }
	where flags bit 0 = rubber_metal, bit 1 = body */
	uint32_t relief_words[MATERIALS_MOST * 4u];
	/* CPU-measured model cubemap blur & tint cache (matching lt2_reflect_cube_mean.comp) */
	uint64_t cube_version[XGPU_WORLD_RT_TEXTURES];
	float cube_r[XGPU_WORLD_RT_TEXTURES];
	uint32_t cube_tint[XGPU_WORLD_RT_TEXTURES];
	/* Scenery / FP weapon family & profile classification (bits 16..27 of PT_MAT_WORD_FLAGS) */
	uint8_t scenery_family[MATERIALS_MOST];
	uint8_t scenery_profile[MATERIALS_MOST];
	uint32_t map_biome;
	uint32_t scenery_gen;
	uint64_t evals_serial;
	int pbr_dirty, buffer_dirty;
	struct xgpu_vulkan_buffer *buffer;
	struct xgpu_vulkan_buffer *relief_buffer;
	/* Canonical 128-byte PbrMaterial table (xgpu_pbr_material_abi.h, 512 KB GPU buffer) */
	struct xgpu_pbr_material pbr[PBR_MATERIALS_MAX];
	uint8_t pbr_synthetic[PBR_MATERIALS_MAX];
	uint16_t pbr_synth_norm[PBR_MATERIALS_MAX];
	uint16_t pbr_synth_orm[PBR_MATERIALS_MAX];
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
					uint32_t r7 = (uint32_t)(rgb[0] * 127.0f + 0.5f) & 127u;
					uint32_t g7 = (uint32_t)(rgb[1] * 127.0f + 0.5f) & 127u;
					uint32_t b7 = (uint32_t)(rgb[2] * 127.0f + 0.5f) & 127u;
					uint32_t r8 = (uint32_t)(rgb[0] * 255.0f + 0.5f) & 255u;
					uint32_t g8 = (uint32_t)(rgb[1] * 255.0f + 0.5f) & 255u;
					uint32_t b8 = (uint32_t)(rgb[2] * 255.0f + 0.5f) & 255u;

					entry->set = (entry->set & 0x3ffu) | MATERIALS_SPECULAR_TINT |
						(r7 << 10u) | (g7 << 17u) | (b7 << 24u);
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

/* Bake words 8..15 (the legacy 64B unified PBR block) for one material from its curated words[0..7],
its HIT_EVALS record, and the CPU-measured cubemap stats. */
static void materials_bake_legacy_pbr_one(uint32_t material)
{
	uint32_t *words = &materials.words[material * MATERIALS_WORDS];
	uint32_t set = words[0];
	uint32_t bits = 0u, cube = 0u, flags = 0u, cube_tint = 0u, spec_tint = 0u;
	float perp_a = 0.0f, para_a = 0.0f;
	float cube_r = 0.0f, base_a2_q = 0.0f;
	float curated_rough = -1.0f, curated_refl = -1.0f, emission_scale = 1.0f;

	if ((set & (1u << 0u)) != 0u)
	{
		flags |= PT_MAT_FLAG_HAS_CURATED_ROUGH;
		memcpy(&curated_rough, &words[1u + 0u], sizeof(curated_rough));
		curated_rough = materials_clampf(curated_rough, 0.0f, 1.0f);
	}
	if ((set & (1u << 4u)) != 0u)
	{
		flags |= PT_MAT_FLAG_HAS_CURATED_REFL;
		memcpy(&curated_refl, &words[1u + 4u], sizeof(curated_refl));
		curated_refl = materials_clampf(curated_refl, 0.0f, 1.0f);
		if (curated_refl >= PT_MAT_CONDUCTOR_THRESHOLD)
			flags |= PT_MAT_FLAG_IS_CONDUCTOR;
	}
	if ((set & (1u << 3u)) != 0u)
	{
		float em = 1.0f;

		memcpy(&em, &words[1u + 3u], sizeof(em));
		emission_scale = em >= 0.0f ? em : 1.0f;
	}
	if ((set & MATERIALS_SPECULAR_TINT) != 0u)
	{
		flags |= PT_MAT_FLAG_HAS_SPEC_TINT;
		spec_tint = materials.spec_tint[material];
	}
	if (xgpu_vulkan_rt_material_eval_pbr(material, &bits, &cube, &perp_a, &para_a))
	{
		uint32_t cls = bits & 15u;

		flags |= PT_MAT_FLAG_VALID;
		if (cls == PT_MAT_EVAL_CLASS_MODEL)
		{
			flags |= PT_MAT_FLAG_IS_MODEL;
			if (fmaxf(perp_a, para_a) > 0.0f)
				flags |= PT_MAT_FLAG_HAS_REFL;
			if (cube > 0u && cube < XGPU_WORLD_RT_TEXTURES)
			{
				cube_r = materials.cube_r[cube];
				cube_tint = materials.cube_tint[cube];
				if ((cube_tint >> 24u) != 0u)
					flags |= PT_MAT_FLAG_HAS_CUBE_TINT;
			}
		}
		else if (cls == PT_MAT_EVAL_CLASS_ENVIRONMENT)
		{
			flags |= PT_MAT_FLAG_IS_ENV;
			if ((bits & (PT_MAT_EVAL_DYNAMIC_MIRROR | PT_MAT_EVAL_BUMP_IS_SPECULAR_MASK)) == 0u)
			{
				int has_spec_hi = perp_a > 0.0f;

				if (has_spec_hi || (bits & PT_MAT_EVAL_REFLECTION) != 0u)
				{
					float base_a2 = has_spec_hi
						? ((bits & PT_MAT_EVAL_SPECULAR_EXTRA_SHINY) != 0u ? (2.0f / 130.0f) : (2.0f / 34.0f))
						: 0.0f;
					float base_rq = base_a2 > 0.0f
						? floorf(sqrtf(sqrtf(base_a2)) * 255.0f + 0.5f) * (1.0f / 255.0f)
						: 0.0f;
					float base_rq2 = base_rq * base_rq;

					flags |= PT_MAT_FLAG_ENV_TOKSVIG;
					base_a2_q = fmaxf(base_a2, base_rq2 * base_rq2);
				}
			}
		}
	}
	if (materials.scenery_family[material] != 0u)
	{
		uint32_t sc_fam = (uint32_t)materials.scenery_family[material];

		/* XGPU_SCENERY_FAMILY_TERRAIN and _CLIFF apply strictly to environment (senv) shaders once eval class is known. */
		if ((sc_fam != XGPU_SCENERY_FAMILY_TERRAIN && sc_fam != XGPU_SCENERY_FAMILY_CLIFF) ||
			!(flags & PT_MAT_FLAG_VALID) || (flags & PT_MAT_FLAG_IS_ENV))
		{
			flags |= ((sc_fam & PT_MAT_SCENERY_FAMILY_MASK) << PT_MAT_SCENERY_FAMILY_SHIFT) |
				(((uint32_t)materials.scenery_profile[material] & PT_MAT_SCENERY_PROFILE_MASK) << PT_MAT_SCENERY_PROFILE_SHIFT);
		}
	}
	words[PT_MAT_WORD_FLAGS] = flags;
	memcpy(&words[PT_MAT_WORD_CUBE_R], &cube_r, sizeof(cube_r));
	words[PT_MAT_WORD_CUBE_TINT] = cube_tint;
	memcpy(&words[PT_MAT_WORD_ENV_BASE_A2_Q], &base_a2_q, sizeof(base_a2_q));
	memcpy(&words[PT_MAT_WORD_CURATED_ROUGH], &curated_rough, sizeof(curated_rough));
	memcpy(&words[PT_MAT_WORD_CURATED_REFL], &curated_refl, sizeof(curated_refl));
	memcpy(&words[PT_MAT_WORD_EMISSION_SCALE], &emission_scale, sizeof(emission_scale));
	words[PT_MAT_WORD_SPEC_TINT] = spec_tint;
}

/* Bake one canonical 128-byte struct xgpu_pbr_material (xgpu_pbr_material_abi.h).
 * Never clobbers synthetic entries (e.g. terrain clutter 4080..4083) and preserves Track 4
 * synth normal/ORM bindless slot attachments across re-bakes. */
static void materials_bake_canonical_pbr_one(uint32_t mid)
{
	struct xgpu_pbr_material out;
	const uint32_t *words;
	const struct xgpu_pbr_eval_input *ev;
	uint8_t ev_mask;
	int has_mat, has_eval, legacy_eval_ok = 0;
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
	float emission_scale = 1.0f, body = 0.0f, bump_scale = 1.0f;
	float alpha_cutoff = 127.0f / 255.0f;
	float emit_rad[3] = { 0.0f, 0.0f, 0.0f };
	float radiosity_power = 0.0f;
	uint32_t spec_tint = 0u, cube_tint = 0u;
	uint32_t plasma_on = 0u, plasma_off = 0u;

	if (mid >= PBR_MATERIALS_MAX || materials.pbr_synthetic[mid])
		return;

	memset(&out, 0, sizeof(out));
	words = &materials.words[mid * MATERIALS_WORDS];
	set = words[0];
	ev = &materials.pbr_eval[mid];
	ev_mask = materials.pbr_eval_mask[mid];
	has_mat = (ev_mask & XGPU_PBR_EVAL_HAS_MATERIAL) != 0u;
	has_eval = (ev_mask & XGPU_PBR_EVAL_HAS_EVAL) != 0u;

	def_2d = ev->default_2d_slot ? ev->default_2d_slot : materials.default_slots[0];
	def_add = ev->default_add_slot ? ev->default_add_slot : materials.default_slots[1];
	def_det = ev->default_detail_slot ? ev->default_detail_slot : materials.default_slots[2];
	def_bmp = ev->default_bump_slot ? ev->default_bump_slot : materials.default_slots[3];

	/* Curated materials.toml overrides */
	if ((set & (1u << 0u)) != 0u)
	{
		flags |= PBR_MAT_HAS_CURATED_ROUGH;
		memcpy(&curated_rough, &words[1u + 0u], sizeof(curated_rough));
		curated_rough = materials_clampf(curated_rough, 0.0f, 1.0f);
	}
	if ((set & (1u << 4u)) != 0u)
	{
		flags |= PBR_MAT_HAS_CURATED_REFL;
		memcpy(&curated_refl, &words[1u + 4u], sizeof(curated_refl));
		curated_refl = materials_clampf(curated_refl, 0.0f, 1.0f);
		if (curated_refl >= PT_MAT_CONDUCTOR_THRESHOLD)
			flags |= PBR_MAT_IS_CONDUCTOR;
	}
	if ((set & (1u << 3u)) != 0u)
	{
		float em = 1.0f;

		memcpy(&em, &words[1u + 3u], sizeof(em));
		emission_scale = em >= 0.0f ? em : 1.0f;
	}
	if ((set & (1u << 5u)) != 0u)
	{
		memcpy(&body, &words[1u + 5u], sizeof(body));
		body = materials_clampf(body, 0.0f, 1.0f);
	}
	if ((set & (1u << 6u)) != 0u)
	{
		memcpy(&bump_scale, &words[1u + 6u], sizeof(bump_scale));
		bump_scale = materials_clampf(bump_scale, 0.0f, 1.0f);
	}
	if ((set & MATERIALS_SPECULAR_TINT) != 0u)
	{
		flags |= PBR_MAT_HAS_SPEC_TINT;
		spec_tint = materials.spec_tint[mid];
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
		domain = (eval_bits & XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL) != 0u ?
			PBR_DOMAIN_SENV_ON_MODEL : PBR_DOMAIN_SOSO;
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
	if (has_mat && mat_kind == 4u &&
		(mat_flags & (XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED | XGPU_WORLD_RT_MATERIAL_TWO_SIDED)) ==
		(XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED | XGPU_WORLD_RT_MATERIAL_TWO_SIDED))
		flags |= PBR_MAT_FOLIAGE;
	if (domain == PBR_DOMAIN_SOSO)
		flags |= PBR_MAT_INSTANCE_TINT;
	if ((eval_bits & XGPU_WORLD_RT_EVAL_BIT_ANIMATED) != 0u)
		flags |= PBR_MAT_HAS_TEX_ANIM;
	if (has_mat && (mat_flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) != 0u)
		trans_mode = (ev->self_illumination >> XGPU_WORLD_RT_TRANSMISSION_MODE_SHIFT) & PBR_HDR_TRANS_MODE_MASK;

	/* Astra scenery family & widened 8-bit profile (0..255) */
	if (materials.scenery_family[mid] != 0u)
	{
		uint32_t sc_fam = (uint32_t)materials.scenery_family[mid];

		if ((sc_fam != XGPU_SCENERY_FAMILY_TERRAIN && sc_fam != XGPU_SCENERY_FAMILY_CLIFF) ||
			!(flags & PBR_MAT_VALID) || domain == PBR_DOMAIN_SENV)
		{
			astra_fam = sc_fam & PBR_HDR_ASTRA_FAM_MASK;
			astra_prof = (uint32_t)materials.scenery_profile[mid] & PBR_HDR_ASTRA_PROF_MASK;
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

	/* Normal map routing: Track 4 synth > MCC/mod normal_map > senv bump_map (unless BUMP_IS_SPEC_MASK) */
	if (materials.pbr_synth_norm[mid] != 0u)
	{
		normal_slot = materials.pbr_synth_norm[mid];
		flags |= PBR_MAT_HAS_NORMAL_MAP | PBR_MAT_NORMAL_IS_DX_TANGENT;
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

	/* Alpha-test cutout map slot */
	if (has_mat && ev->alpha_map != 0u && ev->alpha_map < XGPU_WORLD_RT_TEXTURES)
		alpha_slot = pbr_strip_default(ev->alpha_map, def_2d, 0u);
	else if (domain == PBR_DOMAIN_SENV_ON_MODEL && (flags & PBR_MAT_ALPHA_TESTED) != 0u && has_eval)
		alpha_slot = pbr_strip_default(ev->eval_slots[2], def_2d, 0u);
	else if ((flags & PBR_MAT_ALPHA_TESTED) != 0u)
		alpha_slot = albedo_slot;

	/* Presence flags */
	if (albedo_slot != 0u)
		flags |= PBR_MAT_HAS_ALBEDO_MAP;
	if (detail_slot != 0u)
		flags |= PBR_MAT_HAS_DETAIL_MAP;
	if (detail2_slot != 0u)
		flags |= PBR_MAT_HAS_DETAIL2_MAP;
	if (micro_slot != 0u)
		flags |= PBR_MAT_HAS_MICRO_MAP;
	if ((flags & (PBR_MAT_HAS_CURATED_REFL | PBR_MAT_HAS_ORM_MAP)) != 0u)
		flags |= PBR_MAT_HAS_SPECULAR;
	if (emit_rad[0] > 0.0f || emit_rad[1] > 0.0f || emit_rad[2] > 0.0f)
		flags |= PBR_MAT_HAS_RADIOSITY_EMIT;

	/* SHaRC world-space irradiance cache eligibility (matching lt2_pt_wf_trace.comp) */
	if ((domain == PBR_DOMAIN_SENV || domain == PBR_DOMAIN_SOSO || domain == PBR_DOMAIN_SENV_ON_MODEL) &&
		(flags & (PBR_MAT_IS_DYNAMIC_MIRROR | PBR_MAT_HAS_RADIOSITY_EMIT)) == 0u &&
		!(radiosity_power > 0.0f) &&
		!(domain == PBR_DOMAIN_SENV && (eval_bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) != 0u))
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

	/* Surface classification */
	if (domain == PBR_DOMAIN_SWAT)
		surf = PBR_SURF_WATER;
	else if (domain == PBR_DOMAIN_SGLA)
		surf = PBR_SURF_GLASS_DIELECTRIC;
	else if ((flags & PBR_MAT_IS_DYNAMIC_MIRROR) != 0u)
		surf = PBR_SURF_MIRROR;
	else if ((flags & PBR_MAT_FOLIAGE) != 0u)
		surf = PBR_SURF_FOLIAGE_THIN;
	else if ((flags & PBR_MAT_ALPHA_TESTED) != 0u)
		surf = PBR_SURF_ALPHA_TEST;
	else if ((flags & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u)
		surf = PBR_SURF_EMISSIVE_LAMP;
	else
		surf = PBR_SURF_OPAQUE;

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
		((words[0] & 0x80000000u) ? (words[0] & (0x80000000u | (255u << 10u))) : 0u);
	out.cube_tint_rgba8 = cube_tint;

	/* Pack Cache Line 1 (bytes 64..127) */
	out.emit_rad_rg = pbr_pack_f16x2(emit_rad[0], emit_rad[1]);
	out.emit_rad_b_scale = pbr_pack_f16x2(emit_rad[2], emission_scale);
	out.plasma_on_rgba8 = plasma_on;
	out.plasma_off_rgba8 = plasma_off;
	out.relief_pom_bump = pbr_pack_f16x2(materials.relief[mid][0], materials.relief[mid][1]);
	out.relief_ao_cutoff = pbr_pack_f16x2(materials.relief[mid][2], alpha_cutoff);
	out.coat_bump_scale = pbr_pack_f16x2(body, bump_scale);

	materials.pbr[mid] = out;
}

static void materials_bake_pbr_one(uint32_t material)
{
	materials_bake_legacy_pbr_one(material);
	materials_bake_canonical_pbr_one(material);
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
	if (!materials.buffer)
	{
		materials.buffer = xgpu_vulkan_lt2_buffer(sizeof(materials.words));
		if (materials.buffer)
		{
			materials.pbr_dirty = 1;
			materials.buffer_dirty = 1;
		}
	}
	if (materials.pbr_dirty)
	{
		for (material = 0u; material < MATERIALS_MOST; material++)
			materials_bake_pbr_one(material);
		materials.pbr_dirty = 0;
		materials.buffer_dirty = 1;
		materials.pbr_buffer_dirty = 1;
	}
	if (materials.buffer && materials.buffer_dirty)
	{
		xgpu_vulkan_buffer_write(materials.buffer, 0, materials.words, sizeof(materials.words), 0);
		materials.buffer_dirty = 0;
	}
	if (materials.pbr_buffer && materials.pbr_buffer_dirty)
	{
		xgpu_vulkan_buffer_write(materials.pbr_buffer, 0, materials.pbr, sizeof(materials.pbr), 0);
		materials.pbr_buffer_dirty = 0;
	}
}

/* Overlay only optical fields, preserving lamp power and relief. The
ordinary table stays in force for every unreviewed shader. The upper
bits are available only on materials without an explicit specular tint. */
static void materials_finish(const char *path, uint32_t *words)
{
	static const struct
	{
		const char *path;
		uint16_t f0;
		uint8_t polished, recess;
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

			words[0] |= (1u << 0) | (1u << 4);
			memcpy(&words[1], &r, sizeof(r));
			memcpy(&words[5], &f0, sizeof(f0));
			if (materials.finish_mode == 2 && finishes[mid].polished != finishes[mid].recess &&
				!(words[0] & MATERIALS_SPECULAR_TINT))
				words[0] |= 0x80000000u | ((uint32_t)finishes[mid].recess << 10);
			return;
		}
	}
}

/* the material's words from its name's entry (none: zeros); whether it has
one. Exact path matches take precedence over '*' wildcard entries; among
wildcards, the entry with the most literal characters wins. */
static int materials_match(uint32_t material)
{
	uint32_t *words = &materials.words[material * MATERIALS_WORDS];
	char *folded;
	int k, field, best = -1, best_score = -1;

	memset(words, 0, MATERIALS_WORDS * sizeof(words[0]));
	materials.spec_tint[material] = 0u;
	memset(&materials.relief_words[material * 4u], 0, 4u * sizeof(materials.relief_words[0]));
	materials.glow_light[material] = materials.glow_light_default;
	materials.relief[material][0] = 0.0f;
	materials.relief[material][1] = 0.0f;
	materials.relief[material][2] = 0.0f;
	if (!materials.names[material] || !materials.entry_count || !(folded = strdup(materials.names[material])))
	{
		materials_bake_pbr_one(material);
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
		words[0] = materials.entries[best].set;
		materials.spec_tint[material] = materials.entries[best].spec_tint_rgba8;
		for (field = 0; field < MATERIALS_FIELDS; field++)
			memcpy(&words[1 + field], &materials.entries[best].values[field], sizeof(float));
		if (materials.entries[best].glow_light >= 0.0f)
			materials.glow_light[material] = materials.entries[best].glow_light;
		materials.relief[material][0] = materials.entries[best].parallax;
		materials.relief[material][1] = materials.entries[best].relief_bump;
		materials.relief[material][2] = materials.entries[best].relief_ao;
		{
			uint32_t *rwords = &materials.relief_words[material * 4u];
			uint32_t rflags = 0u;

			if (words[0] & MATERIALS_RUBBER_METAL)
				rflags |= 1u;
			if (words[0] & (1u << 5))
				rflags |= 2u;
			memcpy(&rwords[0], &materials.relief[material][0], sizeof(float));
			memcpy(&rwords[1], &materials.relief[material][1], sizeof(float));
			memcpy(&rwords[2], &materials.relief[material][2], sizeof(float));
			rwords[3] = rflags;
		}
	}
	if (materials.finish_mode && xgpu_vulkan_pt_on())
		materials_finish(folded, words);
	materials_bake_pbr_one(material);
	free(folded);
	return words[0] != 0 || materials.glow_light[material] != materials.glow_light_default ||
		materials.relief[material][0] > 0.0f || materials.relief[material][1] > 0.0f ||
		materials.relief[material][2] > 0.0f;
}

void xgpu_vulkan_lt2_materials_names(const struct xgpu_stream_lt_material_names *record, const void *data)
{
	const struct xgpu_lt_material_name *names = data;
	uint32_t k, low = MATERIALS_MOST, high = 0;

	/* (kept whatever the lighting now: the names come as the map's
	materials are made, before the game's first light list turns the
	ray-traced lighting on) */
	if (!record)
		return;
	materials_read();
	if (!materials.buffer)
	{
		materials.buffer = xgpu_vulkan_lt2_buffer(sizeof(materials.words));
		if (materials.buffer)
		{
			materials.pbr_dirty = 1;
			materials.buffer_dirty = 1;
		}
	}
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
		memset(materials.words, 0, sizeof(materials.words));
		memset(materials.spec_tint, 0, sizeof(materials.spec_tint));
		memset(materials.relief, 0, sizeof(materials.relief));
		memset(materials.relief_words, 0, sizeof(materials.relief_words));
		memset(materials.cube_version, 0, sizeof(materials.cube_version));
		memset(materials.cube_r, 0, sizeof(materials.cube_r));
		memset(materials.cube_tint, 0, sizeof(materials.cube_tint));
		memset(materials.scenery_family, 0, sizeof(materials.scenery_family));
		memset(materials.scenery_profile, 0, sizeof(materials.scenery_profile));
		materials.map_biome = UINT32_MAX;
		materials.scenery_gen++;
		materials.pbr_dirty = 1;
		materials.buffer_dirty = 0;
		if (materials.buffer)
			xgpu_vulkan_buffer_write(materials.buffer, 0, materials.words, sizeof(materials.words), 0);
		if (materials.relief_buffer)
			xgpu_vulkan_buffer_write(materials.relief_buffer, 0, materials.relief_words, sizeof(materials.relief_words), 0);
		xgpu_vulkan_lt2_materials_reset();
		return;
	}
	if (!names)
		return;
	for (k = 0; k < record->count; k++)
	{
		uint32_t material = names[k].index;
		char name[XGPU_LT_MATERIAL_NAME_BYTES];

		if (material >= MATERIALS_MOST)
			continue;
		memcpy(name, names[k].name, sizeof(name));
		name[sizeof(name) - 1] = 0;
		free(materials.names[material]);
		materials.names[material] = strdup(name);
		if (materials_match(material))
		{
			const uint32_t *words = &materials.words[material * MATERIALS_WORDS];
			char said[256];
			int field, at = 0;

			said[0] = 0;
			for (field = 0; field < MATERIALS_FIELDS && at < (int)sizeof(said); field++)
				if (words[0] & (1u << field))
				{
					float value;

					memcpy(&value, &words[1 + field], sizeof(value));
					at += snprintf(said + at, sizeof(said) - (size_t)at, " %s %g", materials_fields[field], value);
				}
			if (materials.glow_light[material] != materials.glow_light_default && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " glow_light %g", (double)materials.glow_light[material]);
			if (materials.relief[material][0] > 0.0f && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " parallax %g", (double)materials.relief[material][0]);
			if (materials.relief[material][1] > 0.0f && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " relief_bump %g", (double)materials.relief[material][1]);
			if (materials.relief[material][2] > 0.0f && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " relief_ao %g", (double)materials.relief[material][2]);
			if ((words[0] & MATERIALS_RUBBER_METAL) != 0u && at < (int)sizeof(said))
				at += snprintf(said + at, sizeof(said) - (size_t)at, " rubber_metal");
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: material %u (%s):%s", material, name, said);
		}
		else if (materials.logging)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: material %u is %s", material, name);
		low = material < low ? material : low;
		high = material > high ? material : high;
	}
	/* Re-detect map biome across all loaded names (multiple batches may arrive)
	and refresh PT_MAT_WORD_FLAGS on all classified materials. */
	{
		uint32_t new_biome = xgpu_vulkan_scenery_detect_map_biome((const char *const *)materials.names, MATERIALS_MOST);
		int scenery_changed = (new_biome != materials.map_biome);

		materials.map_biome = new_biome;
		for (k = 0; k < MATERIALS_MOST; k++)
		{
			uint8_t fam = 0u, prof = 0u;

			if (materials.names[k])
				xgpu_vulkan_scenery_classify_shader_u8(materials.names[k], new_biome, &fam, &prof);
			if (materials.scenery_family[k] != fam || materials.scenery_profile[k] != prof)
			{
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
					materials_bake_pbr_one(k);
			}
			materials.scenery_gen++;
			materials.pbr_dirty = 1;
			materials.buffer_dirty = 1;
			low = 0u;
			high = MATERIALS_MOST - 1u;
		}
		else if (low <= high)
		{
			for (k = low; k <= high; k++)
			{
				if (materials.scenery_family[k])
					materials_bake_pbr_one(k);
			}
			materials.scenery_gen++;
		}
	}
	/* (the named run's words, in the stream's order: lt2's frames from now
	read them) */
	if (materials.buffer && low <= high)
		xgpu_vulkan_buffer_write(materials.buffer, low * MATERIALS_WORDS * 4u, &materials.words[low * MATERIALS_WORDS],
			(high - low + 1) * MATERIALS_WORDS * 4u, 0);
	if (materials.relief_buffer && low <= high)
		xgpu_vulkan_buffer_write(materials.relief_buffer, low * 4u * 4u, &materials.relief_words[low * 4u],
			(high - low + 1) * 4u * 4u, 0);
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
	if (out_profile)
		*out_profile = (uint32_t)materials.scenery_profile[material];
	return (uint32_t)materials.scenery_family[material];
}

uint32_t xgpu_vulkan_lt2_materials_scenery_gen(void)
{
	return materials.scenery_gen;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_materials_buffer(void)
{
	materials_sync_pbr();
	return materials.buffer;
}

void xgpu_vulkan_lt2_materials_frame(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_buffer *pbr_buf;

	materials_sync_pbr();
	if (materials.buffer)
		xgpu_vulkan_lt2_set_buffer(frame, MATERIALS_BUFFER, materials.buffer);
	pbr_buf = xgpu_vulkan_lt2_materials_pbr_buffer();
	if (pbr_buf)
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PBR_MATERIALS, pbr_buf);
}

/* a material's emission_scale, the table's where its entry sets it, else 1
(the bake's glows' light, xgpu_vulkan_lt2_bake.c's lt2_bake_glows) */
float xgpu_vulkan_lt2_material_emission_scale(uint32_t material)
{
	const uint32_t *words;
	float value;

	if (material >= MATERIALS_MOST)
		return 1.0f;
	words = &materials.words[material * MATERIALS_WORDS];
	if (!(words[0] & (1u << 3)))
		return 1.0f;
	memcpy(&value, &words[1 + 3], sizeof(value));
	return value >= 0.0f ? value : 1.0f;
}

/* whether a material's entry sets its emission_scale (an authored choice:
the bake's additive surfaces with no lamp emit only so, xgpu_vulkan_lt2_
bake.c's lt2_bake_glows_decide) */
int xgpu_vulkan_lt2_material_emission_set(uint32_t material)
{
	return material < MATERIALS_MOST && (materials.words[material * MATERIALS_WORDS] & (1u << 3)) != 0u;
}

int xgpu_vulkan_lt2_material_pt_uses_tag_power(uint32_t material)
{
	return material < MATERIALS_MOST && (materials.words[material * MATERIALS_WORDS] & MATERIALS_PT_TAG_POWER) != 0;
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
	if (material < MATERIALS_MOST && materials.names[material])
	{
		p = materials.relief[material][0];
		b = materials.relief[material][1];
		a = materials.relief[material][2];
		rubber_metal = (materials.words[material * MATERIALS_WORDS] & MATERIALS_RUBBER_METAL) != 0u;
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

uint32_t xgpu_vulkan_lt2_material_pt_info(uint32_t material, float *out_roughness, float *out_reflectance)
{
	const uint32_t *words;
	uint32_t set;
	float r = -1.0f, refl = -1.0f;

	if (material < MATERIALS_MOST)
	{
		words = &materials.words[material * MATERIALS_WORDS];
		set = words[0];
		if (set & (1u << 0))
			memcpy(&r, &words[1 + 0], sizeof(r));
		if (set & (1u << 4))
			memcpy(&refl, &words[1 + 4], sizeof(refl));
	}
	else
		set = 0u;
	if (out_roughness)
		*out_roughness = r;
	if (out_reflectance)
		*out_reflectance = refl;
	return set;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_materials_relief_buffer(void)
{
	if (!materials.relief_buffer)
	{
		materials.relief_buffer = xgpu_vulkan_lt2_buffer(sizeof(materials.relief_words));
		if (materials.relief_buffer)
			xgpu_vulkan_buffer_write(materials.relief_buffer, 0, materials.relief_words,
				sizeof(materials.relief_words), 0);
	}
	return materials.relief_buffer;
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

void xgpu_vulkan_lt2_materials_attach_synth(uint32_t mat_id, uint16_t norm_slot, uint16_t orm_slot)
{
	if (mat_id >= PBR_MATERIALS_MAX)
		return;
	if (materials.pbr_synth_norm[mat_id] == norm_slot && materials.pbr_synth_orm[mat_id] == orm_slot)
		return;
	materials.pbr_synth_norm[mat_id] = norm_slot;
	materials.pbr_synth_orm[mat_id] = orm_slot;
	materials_bake_canonical_pbr_one(mat_id);
	materials.pbr_buffer_dirty = 1;
}

void xgpu_vulkan_lt2_materials_set_synthetic(uint32_t mat_id, const struct xgpu_pbr_material *mat)
{
	if (mat_id >= PBR_MATERIALS_MAX || !mat)
		return;
	materials.pbr[mat_id] = *mat;
	materials.pbr_synthetic[mat_id] = 1u;
	materials.pbr_buffer_dirty = 1;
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
	memset(materials.pbr_synth_norm, 0, sizeof(materials.pbr_synth_norm));
	memset(materials.pbr_synth_orm, 0, sizeof(materials.pbr_synth_orm));
	memset(materials.pbr_eval, 0, sizeof(materials.pbr_eval));
	memset(materials.pbr_eval_mask, 0, sizeof(materials.pbr_eval_mask));
	memset(materials.default_slots, 0, sizeof(materials.default_slots));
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
	if (materials.relief_buffer)
	{
		xgpu_vulkan_lt2_buffer_free(materials.relief_buffer);
		materials.relief_buffer = NULL;
	}
	if (materials.buffer)
	{
		xgpu_vulkan_lt2_buffer_free(materials.buffer);
		materials.buffer = NULL;
	}
	memset(materials.cube_version, 0, sizeof(materials.cube_version));
	memset(materials.cube_r, 0, sizeof(materials.cube_r));
	memset(materials.cube_tint, 0, sizeof(materials.cube_tint));
	materials.evals_serial = 0;
	materials.pbr_dirty = 1;
	materials.buffer_dirty = 0;
	materials.pbr_buffer_dirty = 0;
}
