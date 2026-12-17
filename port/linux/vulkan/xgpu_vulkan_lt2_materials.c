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
	int read, logging;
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

					entry->set = (entry->set & ~(0x1FFFFFu << 10u)) | MATERIALS_SPECULAR_TINT |
						(r7 << 10u) | (g7 << 17u) | (b7 << 24u);
					entry->spec_tint_rgba8 = r8 | (g8 << 8u) | (b8 << 16u) | (255u << 24u);
				}
				else
				{
					host_logf(HOST_LOG_WARN, "vulkan: lt2 materials: %s:%d: specular_tint expects [r, g, b] in 0..1", source, number);
				}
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

/* Bake words 8..15 (the unified PBR block) for one material from its curated words[0..7],
its HIT_EVALS record, and the CPU-measured cubemap stats. */
static void materials_bake_pbr_one(uint32_t material)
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
	}
	if (materials.buffer && materials.buffer_dirty)
	{
		xgpu_vulkan_buffer_write(materials.buffer, 0, materials.words, sizeof(materials.words), 0);
		materials.buffer_dirty = 0;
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
			uint32_t prof = 0u;
			uint32_t fam = materials.names[k] ? xgpu_vulkan_scenery_classify_shader(materials.names[k], new_biome, &prof) : 0u;

			if (materials.scenery_family[k] != (uint8_t)fam || materials.scenery_profile[k] != (uint8_t)prof)
			{
				materials.scenery_family[k] = (uint8_t)fam;
				materials.scenery_profile[k] = (uint8_t)prof;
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
	materials_sync_pbr();
	if (materials.buffer)
		xgpu_vulkan_lt2_set_buffer(frame, MATERIALS_BUFFER, materials.buffer);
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

void xgpu_vulkan_lt2_materials_shutdown(void)
{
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
}
