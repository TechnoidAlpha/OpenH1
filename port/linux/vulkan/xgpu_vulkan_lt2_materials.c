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

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "host.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#define MATERIALS_WORDS 8u
#define MATERIALS_FIELDS 7
#define MATERIALS_MOST XGPU_WORLD_RT_MATERIALS

static const char *const materials_fields[MATERIALS_FIELDS] = {
	"roughness", "reflection_scale", "highlight_scale", "emission_scale", "reflectance", "body",
	"bump_scale",
};

struct materials_entry
{
	char *path;
	uint32_t set;
	float values[MATERIALS_FIELDS];
	/* its glow_light (host side alone: lane D's objects' glows and the
	bake's still objects'), negative none */
	float glow_light;
};

static struct
{
	int read, logging;
	struct materials_entry *entries;
	int entry_count;
	char *names[MATERIALS_MOST];
	uint32_t words[MATERIALS_MOST * MATERIALS_WORDS];
	/* each material's object glow light (its entry's glow_light, else the
	default) and the default (HALO_LT2_OBJECT_GLOW_LIGHT in its place) */
	float glow_light[MATERIALS_MOST], glow_light_default;
	struct xgpu_vulkan_buffer *buffer;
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

/* the material's words from its name's entry (none: zeros); whether it has
one */
static int materials_match(uint32_t material)
{
	uint32_t *words = &materials.words[material * MATERIALS_WORDS];
	char *folded;
	int k, field;

	memset(words, 0, MATERIALS_WORDS * sizeof(words[0]));
	materials.glow_light[material] = materials.glow_light_default;
	if (!materials.names[material] || !materials.entry_count || !(folded = strdup(materials.names[material])))
		return 0;
	materials_fold(folded);
	for (k = 0; k < materials.entry_count; k++)
		if (materials.entries[k].path && !strcmp(materials.entries[k].path, folded))
		{
			words[0] = materials.entries[k].set;
			for (field = 0; field < MATERIALS_FIELDS; field++)
				memcpy(&words[1 + field], &materials.entries[k].values[field], sizeof(float));
			if (materials.entries[k].glow_light >= 0.0f)
				materials.glow_light[material] = materials.entries[k].glow_light;
			break;
		}
	free(folded);
	return words[0] != 0 || materials.glow_light[material] != materials.glow_light_default;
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
		materials.buffer = xgpu_vulkan_lt2_buffer(sizeof(materials.words));
	/* (none: the map's names let go of, and their overrides) */
	if (!record->count)
	{
		for (k = 0; k < MATERIALS_MOST; k++)
		{
			free(materials.names[k]);
			materials.names[k] = NULL;
		}
		memset(materials.words, 0, sizeof(materials.words));
		if (materials.buffer)
			xgpu_vulkan_buffer_write(materials.buffer, 0, materials.words, sizeof(materials.words), 0);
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
			char said[160];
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
				snprintf(said + at, sizeof(said) - (size_t)at, " glow_light %g", (double)materials.glow_light[material]);
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: material %u (%s):%s", material, name, said);
		}
		else if (materials.logging)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 materials: material %u is %s", material, name);
		low = material < low ? material : low;
		high = material > high ? material : high;
	}
	/* (the named run's words, in the stream's order: lt2's frames from now
	read them) */
	if (materials.buffer && low <= high)
		xgpu_vulkan_buffer_write(materials.buffer, low * MATERIALS_WORDS * 4u, &materials.words[low * MATERIALS_WORDS],
			(high - low + 1) * MATERIALS_WORDS * 4u, 0);
}

const char *xgpu_vulkan_lt2_material_name(uint32_t material)
{
	return material < MATERIALS_MOST && materials.names[material] ? materials.names[material] : "";
}

void xgpu_vulkan_lt2_materials_frame(struct xgpu_vulkan_lt2_frame *frame)
{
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

float xgpu_vulkan_lt2_material_glow_light(uint32_t material)
{
	materials_read();
	return material < MATERIALS_MOST && materials.names[material] ? materials.glow_light[material] :
		materials.glow_light_default;
}
