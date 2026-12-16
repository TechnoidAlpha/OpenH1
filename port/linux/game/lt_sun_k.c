/*
LT_SUN_K.C

The ray-traced lighting's narrow suns at the strength the level's own bake
gave them (lt_sun_k.h).

Why. A sky light's power is the lightmap tool's input (its colour x power
the irradiance on a surface facing it: lt_light_colour.h,
lt_lights_build.c's LT_SKY_SUN_K), a reading checked on b30. It does not
hold on every level: a50's moon (grey 0.51, power 0.4) shows in a50's own
lightmap at about 0.2 of it (lt2 lit a50 2.2 stops over the classic
picture), and nothing in the tag says why. The lightmap is the tool's
answer key, so the strength is taken from it, level by level, with no
constant fitted to any one level.

The model. LT_SUN_K_SAMPLES points of the loaded BSP's lightmapped
triangles, drawn by area (a deterministic sequence of its own: the game's
random seeds untouched; a horizon's plane, hundreds of units across, left
out), each its lightmap texel's luminance y (made linear by
lt_light_colour.h's lt_image_linear, as the bake's pages are
display-encoded) as the tool lit it:

  y = a + s x + f1 x1 + ... + c sky + noise

x the sun's cosine at the triangle's normal where the tool's shadow
casters let the sun through (0 where they do not, or the point faces
away); xi each other sky light's (the fills', drawn as their middle
direction, where every render surface lets it through: the rays
section); sky the share of the hemisphere about the normal that every
surface leaves open (LT_SUN_K_SKY_RAYS cosine-distributed rays: the dome's
light and much of the bounce go with it). k is s over the tag's
luminance x power. Each term was a correction the exports asked for (the
fit must give the same k whatever the cosine's bound, as a right model
does; a plain line in x gave b30 0.87 to 0.52 as the bound went from
0.25 to 1):
- the casters: the tool's sun shadows are cast by the structure's opaque
  environment shaders alone. Water, waves and alpha-tested foliage cards
  (b30's sea, a30's tree fillers) let it through: their texels are lit
  in the lightmap. The rays are cast against those surfaces' own
  triangles, both faces (the rays section), not the collision BSP,
  which seals the level with the sky's surfaces and leaves out what
  cannot be reached (a50's mothership's hull, whose shadow the lightmap
  shows: through the collision BSP a50's k drifted 0.14 to 0.21 over
  the bounds).
- the clipping: the 8-bit pages saturate: most of a day level's sunlit
  texels have a channel at 255 (b30's 84% above a cosine of 0.3). Such a
  texel says only that y is at least what it shows, so the fit is a
  censored one (a Tobit model: those texels' likelihood that the line's
  value is above them), not a line through the clipped values, which
  bent the slope down the higher the bound.
- the sky and the fills: they rise with x where the open places face the
  sun (a30's slope 1.44 without the sky term, 1.22 with it).
With them the exports' k holds across the bounds 0.4, 0.6, 0.8 and 1
(b30 1.05 1.09 1.05 1.00; a30 1.29 1.22 1.25 1.22; a50 0.18 0.18 0.20
0.21: sixty thousand points). In the game, LT_SUN_K_SAMPLES of them, eight sky
rays each: twelve thousand left the lowest bound's fit too noisy (a50 0.157
+- 0.016 there) for the bounds' check.

The answer is the fit over every point (the bound 1); the three lower
bounds check it. Not taken, 1 kept and the reason logged, never an
extrapolation: fewer than LT_SUN_K_LIT_LEAST sunlit points, a correlation
under LT_SUN_K_R_LEAST, a slope's standard error over LT_SUN_K_ERROR_MOST
of it, a k out of (0, LT_SUN_K_MOST], or the bounds' k apart by more than
LT_SUN_K_SPREAD_MOST (the model does not hold there: d40's low sun gives
0.46 to 1.02); and 1 where the fit cannot tell k from it (within
LT_SUN_K_ERRORS standard errors). Logged with n, the sunlit points, r,
the error and the bounds' k.

Measured once a BSP and light at its first use (a level's load: its pages
read from the map as rt_export.c reads them, about a hundred thousand
rays; the log says how long), then kept until the BSP changes.
Deterministic from the map's own data, so the bake's disk cache (its key
holds the suns' powers) stays its own. Render-only: the structure's
render geometry and the map's pages read, nothing the simulation keeps.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_lookup.h"
#include "cache/cache_files.h"
#include "rasterizer/rasterizer_geometry.h"
#include "scenario/scenario.h"
#include "shaders/shader_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "structures/structures.h"
#include "tag_files/tag_groups.h"

#include "lt_light_colour.h"
#include "lt_lights_inputs.h"
#include "lt_sun_k.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_log(const char *format, ...);
boolean tag_index_is_group(long tag_index, long group_tag);
unsigned long long SDL_GetTicksNS(void);
int halo_loading_map_shown(void);
double config_real(const char *name);
int halo_fixed_step(void);

/* ---------- constants */

#define LT_SUN_K_SAMPLES 48000
#define LT_SUN_K_SKY_RAYS 8
/* the fills taken as terms at most */
#define LT_SUN_K_FILLS 6
/* the terms: 1, x, the fills, sky */
#define LT_SUN_K_TERMS (3 + LT_SUN_K_FILLS)
/* a texel clipped: a channel at its page's top */
#define LT_SUN_K_CLIPPED 253
#define LT_SUN_K_BOUNDS 4
#define LT_SUN_K_LIT_LEAST 400
#define LT_SUN_K_R_LEAST 0.1f
#define LT_SUN_K_ERROR_MOST 0.25f
#define LT_SUN_K_MOST 2.0f
/* the bounds' k apart at most (their largest over their least) */
#define LT_SUN_K_SPREAD_MOST 1.35f
/* the standard errors within which the tag's reading (k 1) stands */
#define LT_SUN_K_ERRORS 2.0f
/* a triangle left out: a horizon's plane */
#define LT_SUN_K_AREA_MOST 400.0f
#define LT_SUN_K_REACH_MOST 600.0f
/* a ray's reach */
#define LT_SUN_K_REACH 1024.0f
/* the measurements kept (a BSP's suns) */
#define LT_SUN_K_KEPT 16
/* time-sliced live mid-level BSP switch budget (ns per frame) and sample check interval */
#define LT_SUN_K_LIVE_BUDGET_NS 2000000ULL
#define LT_SUN_K_LIVE_CHUNK 64

/* (rt_export.c's: the lightmap pages' formats, the swizzled flag) */
enum
{
	_lt_sun_k_a8 = 0,
	_lt_sun_k_y8,
	_lt_sun_k_ay8,
	_lt_sun_k_a8y8,
	_lt_sun_k_r5g6b5 = 6,
	_lt_sun_k_a1r5g5b5 = 8,
	_lt_sun_k_a4r4g4b4,
	_lt_sun_k_x8r8g8b8,
	_lt_sun_k_a8r8g8b8,
	_lt_sun_k_dxt1 = 14,
	_lt_sun_k_dxt3,
	_lt_sun_k_dxt5,
	_lt_sun_k_swizzled_bit = 3,
	/* (world_rt_game.c's: a shader's type, shader_environment's flags) */
	_lt_sun_k_shader_type_environment = 3,
	_lt_sun_k_shader_environment_alpha_tested_bit = 0,
};

/* ---------- structures */

/* (world_rt_game.c's and rt_export.c's: the structure's compressed vertex) */
struct lt_sun_k_vertex
{
	real_point3d position;
	unsigned long normal, binormal, tangent;
	real_point2d texcoord;
};

typedef char lt_sun_k_vertex_size_assert[sizeof(struct lt_sun_k_vertex) == 32 ? 1 : -1];

/* (world_rt_game.c's world_rt_shader_environment: its flags) */
struct lt_sun_k_shader_environment
{
	struct shader shader;
	word flags;
};

/* a lightmapped triangle: its corners, its corners' lightmap coordinates,
its normal (the vertices' side), its page */
struct lt_sun_k_triangle
{
	float corners[3][3];
	float uv[3][2];
	float normal[3];
	long page;
};

struct lt_sun_k_page
{
	byte *rgb;
	long width, height;
};

/* a point: its texel's luminance, whether clipped, its terms */
struct lt_sun_k_point
{
	float y;
	int clipped;
	float terms[LT_SUN_K_TERMS];
};

/* a fit's answer */
struct lt_sun_k_fit
{
	int ok;
	double slope, error;
};

static struct
{
	void const *structure_bsp;
	int count, told;
	int disk_loaded;
	struct
	{
		unsigned long long key;
		float k;
	} disk[256];
	int disk_count;
	struct
	{
		void const *structure_bsp;
		long sky_index, light_index;
		float direction[3], color[3], power;
		float k;
	} kept[LT_SUN_K_KEPT];
} lt_sun_k;

static unsigned long long lt_sun_k_fnv(unsigned long long hash, void const *bytes, size_t size)
{
	unsigned char const *p = (unsigned char const *)bytes;
	size_t i;

	for (i = 0; i < size; i++)
	{
		hash ^= (unsigned long long)p[i];
		hash *= 1099511628211ULL;
	}
	return hash;
}

static unsigned long long lt_sun_k_disk_key(struct structure_bsp const *bsp, long sky_index, int which, int count,
	struct lt_input_sky_light const *lights)
{
	unsigned long long h = 14695981039346656037ULL;
	unsigned long version = 1UL;
	long lm_count = bsp->lightmaps.count;
	long lm_group = bsp->lightmap_group.index;
	long surf_count = bsp->surfaces.count;

	h = lt_sun_k_fnv(h, &version, sizeof(version));
	h = lt_sun_k_fnv(h, &bsp->world_bounds, sizeof(bsp->world_bounds));
	h = lt_sun_k_fnv(h, &lm_count, sizeof(lm_count));
	h = lt_sun_k_fnv(h, &lm_group, sizeof(lm_group));
	h = lt_sun_k_fnv(h, &surf_count, sizeof(surf_count));
	h = lt_sun_k_fnv(h, &bsp->collision_bsp.count, sizeof(bsp->collision_bsp.count));
	h = lt_sun_k_fnv(h, &sky_index, sizeof(sky_index));
	h = lt_sun_k_fnv(h, &which, sizeof(which));
	h = lt_sun_k_fnv(h, &count, sizeof(count));
	if (lights && count > 0)
		h = lt_sun_k_fnv(h, lights, (size_t)count * sizeof(lights[0]));
	return h;
}

static void lt_sun_k_disk_load(void)
{
	FILE *file;
	unsigned long magic[2];

	if (lt_sun_k.disk_loaded)
		return;
	lt_sun_k.disk_loaded = 1;
	file = fopen("z:\\prepared\\sun_k.bin", "rb");
	if (!file)
		return;
	if (fread(magic, sizeof(magic), 1, file) == 1 && magic[0] == 0x4B4E5553UL && magic[1] <= 256UL)
	{
		if (magic[1] && fread(lt_sun_k.disk, sizeof(lt_sun_k.disk[0]), magic[1], file) == magic[1])
			lt_sun_k.disk_count = (int)magic[1];
	}
	fclose(file);
}

static void lt_sun_k_disk_save(void)
{
	FILE *file = fopen("z:\\prepared\\sun_k.bin", "wb");
	unsigned long magic[2] = { 0x4B4E5553UL, (unsigned long)lt_sun_k.disk_count };

	if (!file)
		return;
	fwrite(magic, sizeof(magic), 1, file);
	if (lt_sun_k.disk_count > 0)
		fwrite(lt_sun_k.disk, sizeof(lt_sun_k.disk[0]), (size_t)lt_sun_k.disk_count, file);
	fclose(file);
}

/* ---------- the lightmap pages (rt_export.c's decoding) */

static void lt_sun_k_swizzle_masks(long width, long height, unsigned long *x_mask, unsigned long *y_mask)
{
	unsigned long bit = 1, mask_bit = 1;
	int more = TRUE;

	*x_mask = *y_mask = 0;
	while (more)
	{
		more = FALSE;
		if (bit < (unsigned long)width)
		{
			*x_mask |= mask_bit;
			mask_bit <<= 1;
			more = TRUE;
		}
		if (bit < (unsigned long)height)
		{
			*y_mask |= mask_bit;
			mask_bit <<= 1;
			more = TRUE;
		}
		bit <<= 1;
	}
}

static unsigned long lt_sun_k_swizzle_spread(unsigned long mask, unsigned long value)
{
	unsigned long result = 0, bit;

	for (bit = 1; value && bit; bit <<= 1)
	{
		if (mask & bit)
		{
			if (value & 1)
				result |= bit;
			value >>= 1;
		}
	}
	return result;
}

static unsigned long lt_sun_k_read16(byte const *bytes)
{
	return (unsigned long)bytes[0] | ((unsigned long)bytes[1] << 8);
}

static void lt_sun_k_565(unsigned long value, int rgb[3])
{
	long red = (value >> 11) & 31, green = (value >> 5) & 63, blue = value & 31;

	rgb[0] = (int)((red << 3) | (red >> 2));
	rgb[1] = (int)((green << 2) | (green >> 4));
	rgb[2] = (int)((blue << 3) | (blue >> 2));
}

static long lt_sun_k_page_size(struct bitmap_data const *bitmap)
{
	long pixels = (long)bitmap->width * bitmap->height;

	switch (bitmap->format)
	{
	case _lt_sun_k_a8: case _lt_sun_k_y8: case _lt_sun_k_ay8:
		return pixels;
	case _lt_sun_k_a8y8: case _lt_sun_k_r5g6b5: case _lt_sun_k_a1r5g5b5: case _lt_sun_k_a4r4g4b4:
		return pixels * 2;
	case _lt_sun_k_x8r8g8b8: case _lt_sun_k_a8r8g8b8:
		return pixels * 4;
	case _lt_sun_k_dxt1:
		return ((bitmap->width + 3) / 4) * ((bitmap->height + 3) / 4) * 8;
	case _lt_sun_k_dxt3: case _lt_sun_k_dxt5:
		return ((bitmap->width + 3) / 4) * ((bitmap->height + 3) / 4) * 16;
	}
	return 0;
}

static void lt_sun_k_page_decode(struct bitmap_data const *bitmap, byte const *pixels, byte *rgb)
{
	long width = bitmap->width, height = bitmap->height, x, y;
	unsigned long x_mask, y_mask;
	int swizzled = TEST_FLAG(bitmap->flags, _lt_sun_k_swizzled_bit) != 0;

	if (bitmap->format >= _lt_sun_k_dxt1)
	{
		long blocks_wide = (width + 3) / 4, block_size = bitmap->format == _lt_sun_k_dxt1 ? 8 : 16;

		for (y = 0; y < height; y++)
		{
			for (x = 0; x < width; x++)
			{
				/* (the colour block is the last 8 bytes of a DXT3 or 5 block) */
				byte const *block = pixels + ((y / 4) * blocks_wide + x / 4) * block_size + (block_size - 8);
				unsigned long first = lt_sun_k_read16(block), second = lt_sun_k_read16(block + 2);
				unsigned long bits = (unsigned long)block[4] | ((unsigned long)block[5] << 8) |
					((unsigned long)block[6] << 16) | ((unsigned long)block[7] << 24);
				int colors[4][3], channel, which = (int)((bits >> (2 * ((y & 3) * 4 + (x & 3)))) & 3);

				lt_sun_k_565(first, colors[0]);
				lt_sun_k_565(second, colors[1]);
				for (channel = 0; channel < 3; channel++)
				{
					if (bitmap->format != _lt_sun_k_dxt1 || first > second)
					{
						colors[2][channel] = (2 * colors[0][channel] + colors[1][channel]) / 3;
						colors[3][channel] = (colors[0][channel] + 2 * colors[1][channel]) / 3;
					}
					else
					{
						colors[2][channel] = (colors[0][channel] + colors[1][channel]) / 2;
						colors[3][channel] = 0;
					}
					rgb[(y * width + x) * 3 + channel] = (byte)colors[which][channel];
				}
			}
		}
		return;
	}
	lt_sun_k_swizzle_masks(width, height, &x_mask, &y_mask);
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			long at = swizzled ? (long)(lt_sun_k_swizzle_spread(x_mask, (unsigned long)x) |
				lt_sun_k_swizzle_spread(y_mask, (unsigned long)y)) : y * width + x;
			int color[3];

			switch (bitmap->format)
			{
			case _lt_sun_k_a8: case _lt_sun_k_y8: case _lt_sun_k_ay8:
				color[0] = color[1] = color[2] = pixels[at];
				break;
			case _lt_sun_k_a8y8:
				color[0] = color[1] = color[2] = pixels[at * 2];
				break;
			case _lt_sun_k_r5g6b5:
				lt_sun_k_565(lt_sun_k_read16(pixels + at * 2), color);
				break;
			case _lt_sun_k_a1r5g5b5:
			{
				unsigned long texel = lt_sun_k_read16(pixels + at * 2);

				color[0] = (int)(((texel >> 10) & 31) * 255 / 31);
				color[1] = (int)(((texel >> 5) & 31) * 255 / 31);
				color[2] = (int)((texel & 31) * 255 / 31);
				break;
			}
			case _lt_sun_k_a4r4g4b4:
			{
				unsigned long texel = lt_sun_k_read16(pixels + at * 2);

				color[0] = (int)(((texel >> 8) & 15) * 17);
				color[1] = (int)(((texel >> 4) & 15) * 17);
				color[2] = (int)((texel & 15) * 17);
				break;
			}
			default:
				color[0] = pixels[at * 4 + 2];
				color[1] = pixels[at * 4 + 1];
				color[2] = pixels[at * 4];
				break;
			}
			rgb[(y * width + x) * 3] = (byte)color[0];
			rgb[(y * width + x) * 3 + 1] = (byte)color[1];
			rgb[(y * width + x) * 3 + 2] = (byte)color[2];
		}
	}
}

/* the page's texels as 8-bit RGB, read from the map (FALSE none) */
static int lt_sun_k_page_read(long group, long page, struct lt_sun_k_page *out)
{
	struct bitmap_data *bitmap = bitmap_group_try_and_get_bitmap(group, (short)page);
	long size = bitmap ? lt_sun_k_page_size(bitmap) : 0;
	long room = (size + 0x1FF) & ~0x1FFL;
	boolean done = FALSE;
	byte *bytes;

	out->rgb = NULL;
	out->width = out->height = 0;
	if (!size || bitmap->pixels_offset < 0 || bitmap->width <= 0 || bitmap->height <= 0)
		return FALSE;
	bytes = malloc((size_t)room);
	out->rgb = malloc((size_t)bitmap->width * bitmap->height * 3);
	if (!bytes || !out->rgb)
	{
		free(bytes);
		free(out->rgb);
		out->rgb = NULL;
		return FALSE;
	}
	cache_file_read(bitmap->tag_index, bitmap->pixels_offset, room, bytes, &done, TRUE);
	while (!done)
		cache_file_read_wait();
	if (done != TRUE)
	{
		free(bytes);
		free(out->rgb);
		out->rgb = NULL;
		return FALSE;
	}
	lt_sun_k_page_decode(bitmap, bytes, out->rgb);
	free(bytes);
	out->width = bitmap->width;
	out->height = bitmap->height;
	return TRUE;
}

/* ---------- the structure's lightmapped triangles (rt_export.c's structure_append) */

static long lt_sun_k_triangles(struct structure_bsp const *structure_bsp, struct lt_sun_k_triangle **out, long *pages)
{
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	long lightmap_vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_compressed);
	long lightmap_index, count = 0;
	struct lt_sun_k_triangle *triangles;

	*out = NULL;
	*pages = 0;
	if (!structure_bsp->lightmaps.address || !structure_bsp->surfaces.address || structure_bsp->surfaces.count <= 0)
		return 0;
	triangles = malloc(sizeof(*triangles) * (size_t)structure_bsp->surfaces.count);
	if (!triangles)
		return 0;
	for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
	{
		struct structure_lightmap const *lightmap = TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, lightmap_index,
			struct structure_lightmap);
		long material_number;

		if (lightmap->bitmap_index < 0 || !lightmap->materials.address)
			continue;
		*pages = MAX(*pages, lightmap->bitmap_index + 1);
		for (material_number = 0; material_number < lightmap->materials.count; material_number++)
		{
			struct structure_material const *material = TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_number,
				struct structure_material);
			byte const *vertices = (byte const *)material->compressed_vertex_data.address;
			long vertex_count = material->vertices.count, surface_index;
			byte const *lightmap_vertices;

			if (!vertices || vertex_count <= 0 || material->lightmap_vertices.count != vertex_count ||
				material->compressed_vertex_data.size < vertex_count * (vertex_size + lightmap_vertex_size) ||
				material->surface_count <= 0 || material->first_surface_index < 0 ||
				material->first_surface_index > structure_bsp->surfaces.count - material->surface_count)
			{
				continue;
			}
			lightmap_vertices = vertices + vertex_count * vertex_size;
			for (surface_index = 0; surface_index < material->surface_count && count < structure_bsp->surfaces.count;
				surface_index++)
			{
				struct structure_surface const *surface = TAG_BLOCK_GET_ELEMENT(&structure_bsp->surfaces,
					material->first_surface_index + surface_index, struct structure_surface);
				struct lt_sun_k_triangle *triangle = &triangles[count];
				float shaded[3] = { 0.0f, 0.0f, 0.0f }, e1[3], e2[3], length;
				int corner, k;

				if (surface->vertex_indices[0] >= vertex_count || surface->vertex_indices[1] >= vertex_count ||
					surface->vertex_indices[2] >= vertex_count)
				{
					continue;
				}
				for (corner = 0; corner < 3; corner++)
				{
					long index = surface->vertex_indices[corner];
					struct lt_sun_k_vertex const *vertex = (void const *)(vertices + index * vertex_size);
					union real_vector3d normal = uncompress_int32_to_real_vector3d(vertex->normal);
					short uv[2];

					triangle->corners[corner][0] = vertex->position.x;
					triangle->corners[corner][1] = vertex->position.y;
					triangle->corners[corner][2] = vertex->position.z;
					shaded[0] += normal.i;
					shaded[1] += normal.j;
					shaded[2] += normal.k;
					/* (its lightmap vertex: its incident radiosity's normal, then u
					and v, each short (2 s + 1) / 65535: mod_lightmaps.c) */
					memcpy(uv, lightmap_vertices + index * lightmap_vertex_size + 4, sizeof(uv));
					triangle->uv[corner][0] = (2.0f * uv[0] + 1.0f) / 65535.0f;
					triangle->uv[corner][1] = (2.0f * uv[1] + 1.0f) / 65535.0f;
				}
				for (k = 0; k < 3; k++)
				{
					e1[k] = triangle->corners[1][k] - triangle->corners[0][k];
					e2[k] = triangle->corners[2][k] - triangle->corners[0][k];
				}
				triangle->normal[0] = e1[1] * e2[2] - e1[2] * e2[1];
				triangle->normal[1] = e1[2] * e2[0] - e1[0] * e2[2];
				triangle->normal[2] = e1[0] * e2[1] - e1[1] * e2[0];
				length = (float)sqrt(triangle->normal[0] * triangle->normal[0] + triangle->normal[1] *
					triangle->normal[1] + triangle->normal[2] * triangle->normal[2]);
				if (!(length > 1.0e-6f))
					continue;
				/* (the geometric normal, on the vertices' side) */
				if (triangle->normal[0] * shaded[0] + triangle->normal[1] * shaded[1] + triangle->normal[2] * shaded[2] <
					0.0f)
				{
					length = -length;
				}
				for (k = 0; k < 3; k++)
					triangle->normal[k] /= length;
				triangle->page = lightmap->bitmap_index;
				count++;
			}
		}
	}
	*out = triangles;
	return count;
}

/* ---------- the rays: the tool's shadow casters */

/* The tool's sun shadows are cast by the structure's render surfaces of
opaque environment shaders: not water, not a transparent shader, not an
alpha-tested card (b30's sea, a30's tree cards: the texels under them are
sunlit). Its fills and its sky are cast by every render surface, those
too (b30's seabed under its sea has the sun's light but not the dome's:
with the sea letting the dome through, b30's k moved 1.03 to 0.76 over
the bounds; with it casting, 1.04 to 0.99). Neither is the collision
BSP, which seals the level with the sky's surfaces (no material) and
leaves out what cannot be reached, as a50's mothership's hull, whose
shadow the lightmap shows. So the rays are cast here against the
surfaces' own triangles, both faces, by a bounding volume hierarchy for
each set. */

struct lt_sun_k_caster
{
	float corner[3], edge1[3], edge2[3];
};

struct lt_sun_k_node
{
	float low[3], high[3];
	long first, count;
	long right;
};

struct lt_sun_k_casters
{
	struct lt_sun_k_caster *triangles;
	long *order;
	struct lt_sun_k_node *nodes;
	long count, node_count;
};

static float const *lt_sun_k_sort_centres;
static int lt_sun_k_sort_axis;

static int lt_sun_k_compare(void const *a, void const *b)
{
	float x = lt_sun_k_sort_centres[*(long const *)a * 3 + lt_sun_k_sort_axis];
	float y = lt_sun_k_sort_centres[*(long const *)b * 3 + lt_sun_k_sort_axis];

	return x < y ? -1 : x > y ? 1 : 0;
}

/* whether a shader casts the tool's sun shadows */
static int lt_sun_k_shader_casts(long shader_index)
{
	struct shader const *shader;

	if (shader_index == NONE || !tag_index_is_group(shader_index, SHADER_DEFINITION_TAG))
		return FALSE;
	shader = shader_definition_get(shader_index);
	if (!shader || shader->base.type != _lt_sun_k_shader_type_environment)
		return FALSE;
	return !TEST_FLAG(((struct lt_sun_k_shader_environment const *)shader)->flags,
		_lt_sun_k_shader_environment_alpha_tested_bit);
}

/* the node of first .. first + count - 1 (of order), its children after it */
static long lt_sun_k_build(struct lt_sun_k_casters *casters, float const *centres, long first, long count)
{
	long index = casters->node_count++, at, middle;
	struct lt_sun_k_node *node = &casters->nodes[index];
	float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
	int axis, a, corner;

	for (at = first; at < first + count; at++)
	{
		struct lt_sun_k_caster const *t = &casters->triangles[casters->order[at]];

		for (corner = 0; corner < 3; corner++)
		{
			for (a = 0; a < 3; a++)
			{
				float v = t->corner[a] + (corner == 1 ? t->edge1[a] : corner == 2 ? t->edge2[a] : 0.0f);

				low[a] = MIN(low[a], v);
				high[a] = MAX(high[a], v);
			}
		}
	}
	memcpy(node->low, low, sizeof(low));
	memcpy(node->high, high, sizeof(high));
	node->first = first;
	node->count = count;
	node->right = 0;
	if (count <= 4)
		return index;
	/* (split at the midpoint of the widest axis in O(N) instead of O(N log N) qsort) */
	axis = high[0] - low[0] >= high[1] - low[1] && high[0] - low[0] >= high[2] - low[2] ? 0 :
		high[1] - low[1] >= high[2] - low[2] ? 1 : 2;
	{
		float split = 0.5f * (low[axis] + high[axis]);
		long i = first, j = first + count - 1;

		while (i <= j)
		{
			while (i <= j && centres[casters->order[i] * 3 + axis] < split)
				i++;
			while (i <= j && centres[casters->order[j] * 3 + axis] >= split)
				j--;
			if (i < j)
			{
				long tmp = casters->order[i];

				casters->order[i] = casters->order[j];
				casters->order[j] = tmp;
				i++;
				j--;
			}
		}
		middle = i - first;
		if (middle <= 0 || middle >= count)
			middle = count / 2;
	}
	node->count = 0;
	lt_sun_k_build(casters, centres, first, middle);
	casters->nodes[index].right = lt_sun_k_build(casters, centres, first + middle, count - middle);
	return index;
}

/* the loaded BSP's render surfaces as casters: the opaque ones (the sun's),
or all (the fills' and the sky's); FALSE none */
static int lt_sun_k_casters_make(struct structure_bsp const *structure_bsp, int opaque, struct lt_sun_k_casters *casters)
{
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	long lightmap_index, index;
	float *centres;

	memset(casters, 0, sizeof(*casters));
	if (!structure_bsp->lightmaps.address || !structure_bsp->surfaces.address || structure_bsp->surfaces.count <= 0)
		return FALSE;
	casters->triangles = malloc(sizeof(*casters->triangles) * (size_t)structure_bsp->surfaces.count);
	if (!casters->triangles)
		return FALSE;
	for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
	{
		struct structure_lightmap const *lightmap = TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, lightmap_index,
			struct structure_lightmap);
		long material_number;

		if (!lightmap->materials.address)
			continue;
		for (material_number = 0; material_number < lightmap->materials.count; material_number++)
		{
			struct structure_material const *material = TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_number,
				struct structure_material);
			byte const *vertices = (byte const *)material->compressed_vertex_data.address;
			long vertex_count = material->vertices.count, surface_index;

			if (!vertices || vertex_count <= 0 || material->compressed_vertex_data.size < vertex_count * vertex_size ||
				material->surface_count <= 0 || material->first_surface_index < 0 ||
				material->first_surface_index > structure_bsp->surfaces.count - material->surface_count ||
				(opaque && !lt_sun_k_shader_casts(material->shader.index)))
			{
				continue;
			}
			for (surface_index = 0; surface_index < material->surface_count &&
				casters->count < structure_bsp->surfaces.count; surface_index++)
			{
				struct structure_surface const *surface = TAG_BLOCK_GET_ELEMENT(&structure_bsp->surfaces,
					material->first_surface_index + surface_index, struct structure_surface);
				struct lt_sun_k_caster *t = &casters->triangles[casters->count];
				struct lt_sun_k_vertex const *v[3];
				int a, corner;

				if (surface->vertex_indices[0] >= vertex_count || surface->vertex_indices[1] >= vertex_count ||
					surface->vertex_indices[2] >= vertex_count)
				{
					continue;
				}
				for (corner = 0; corner < 3; corner++)
					v[corner] = (void const *)(vertices + surface->vertex_indices[corner] * vertex_size);
				t->corner[0] = v[0]->position.x;
				t->corner[1] = v[0]->position.y;
				t->corner[2] = v[0]->position.z;
				t->edge1[0] = v[1]->position.x - v[0]->position.x;
				t->edge1[1] = v[1]->position.y - v[0]->position.y;
				t->edge1[2] = v[1]->position.z - v[0]->position.z;
				t->edge2[0] = v[2]->position.x - v[0]->position.x;
				t->edge2[1] = v[2]->position.y - v[0]->position.y;
				t->edge2[2] = v[2]->position.z - v[0]->position.z;
				for (a = 0; a < 3; a++)
				{
					if (!(fabs(t->corner[a]) < 1.0e6f && fabs(t->edge1[a]) < 1.0e6f && fabs(t->edge2[a]) < 1.0e6f))
						break;
				}
				if (a == 3)
					casters->count++;
			}
		}
	}
	casters->order = malloc(sizeof(*casters->order) * (size_t)MAX(casters->count, 1));
	casters->nodes = malloc(sizeof(*casters->nodes) * (size_t)MAX(2 * casters->count, 1));
	centres = malloc(sizeof(float) * 3 * (size_t)MAX(casters->count, 1));
	if (!casters->order || !casters->nodes || !centres || casters->count <= 0)
	{
		free(centres);
		return FALSE;
	}
	for (index = 0; index < casters->count; index++)
	{
		struct lt_sun_k_caster const *t = &casters->triangles[index];
		int a;

		casters->order[index] = index;
		for (a = 0; a < 3; a++)
			centres[index * 3 + a] = t->corner[a] + (t->edge1[a] + t->edge2[a]) / 3.0f;
	}
	lt_sun_k_build(casters, centres, 0, casters->count);
	free(centres);
	return TRUE;
}

static void lt_sun_k_casters_free(struct lt_sun_k_casters *casters)
{
	free(casters->triangles);
	free(casters->order);
	free(casters->nodes);
	memset(casters, 0, sizeof(*casters));
}

/* whether a ray from origin along direction (unit) meets a caster within
reach (either face; Moller and Trumbore's test) */
static int lt_sun_k_blocked(struct lt_sun_k_casters const *casters, float const origin[3], float const direction[3],
	float reach)
{
	long stack[96];
	int depth = 0, a;
	float inverse[3];

	for (a = 0; a < 3; a++)
		inverse[a] = fabs(direction[a]) > 1.0e-12f ? 1.0f / direction[a] : (direction[a] < 0.0f ? -1.0e12f : 1.0e12f);
	stack[depth++] = 0;
	while (depth > 0)
	{
		struct lt_sun_k_node const *node = &casters->nodes[stack[--depth]];
		float near = 0.0f, far = reach;

		for (a = 0; a < 3; a++)
		{
			float t0 = (node->low[a] - origin[a]) * inverse[a], t1 = (node->high[a] - origin[a]) * inverse[a];

			if (t0 > t1)
			{
				float swap = t0;

				t0 = t1;
				t1 = swap;
			}
			near = MAX(near, t0);
			far = MIN(far, t1);
		}
		if (near > far)
			continue;
		if (node->count)
		{
			long at;

			for (at = node->first; at < node->first + node->count; at++)
			{
				struct lt_sun_k_caster const *t = &casters->triangles[casters->order[at]];
				float p[3], q[3], s[3], determinant, inverse_determinant, u, v, distance;

				p[0] = direction[1] * t->edge2[2] - direction[2] * t->edge2[1];
				p[1] = direction[2] * t->edge2[0] - direction[0] * t->edge2[2];
				p[2] = direction[0] * t->edge2[1] - direction[1] * t->edge2[0];
				determinant = t->edge1[0] * p[0] + t->edge1[1] * p[1] + t->edge1[2] * p[2];
				if (fabs(determinant) < 1.0e-12f)
					continue;
				inverse_determinant = 1.0f / determinant;
				for (a = 0; a < 3; a++)
					s[a] = origin[a] - t->corner[a];
				u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inverse_determinant;
				if (u < 0.0f || u > 1.0f)
					continue;
				q[0] = s[1] * t->edge1[2] - s[2] * t->edge1[1];
				q[1] = s[2] * t->edge1[0] - s[0] * t->edge1[2];
				q[2] = s[0] * t->edge1[1] - s[1] * t->edge1[0];
				v = (direction[0] * q[0] + direction[1] * q[1] + direction[2] * q[2]) * inverse_determinant;
				if (v < 0.0f || u + v > 1.0f)
					continue;
				distance = (t->edge2[0] * q[0] + t->edge2[1] * q[1] + t->edge2[2] * q[2]) * inverse_determinant;
				if (distance > 0.0f && distance < reach)
					return TRUE;
			}
		}
		else if (depth + 2 <= (int)(sizeof(stack) / sizeof(stack[0])))
		{
			stack[depth++] = node->right;
			stack[depth++] = (long)(node - casters->nodes) + 1;
		}
	}
	return FALSE;
}

/* whether the casters leave the way from a point of a surface along
direction open to the sky */
static int lt_sun_k_open(struct lt_sun_k_casters const *casters, float const point[3], float const normal[3],
	float const direction[3])
{
	float start[3];
	int a;

	/* (just off the surface, toward the sky) */
	for (a = 0; a < 3; a++)
		start[a] = point[a] + 0.01f * normal[a] + 0.01f * direction[a];
	return !lt_sun_k_blocked(casters, start, direction, LT_SUN_K_REACH);
}

/* (a sequence of the measurement's own: xorshift32) */
static float lt_sun_k_uniform(unsigned long *state)
{
	unsigned long x = *state;

	x ^= (x << 13) & 0xFFFFFFFFUL;
	x ^= x >> 17;
	x ^= (x << 5) & 0xFFFFFFFFUL;
	*state = x & 0xFFFFFFFFUL;
	return (float)((*state >> 8) & 0xFFFFFF) / 16777216.0f;
}

/* ---------- the censored fit */

/* log Phi(z) and phi(z) / Phi(z), the normal distribution's, both held
where Phi(z) is too small for a double (erfc by its Chebyshev fit, a
fractional error under 1.2e-7: Numerical Recipes' erfcc, whose exp(-u^2)
cancels against phi's) */
static void lt_sun_k_normal(double z, double *log_cdf, double *ratio)
{
	double u = fabs(z) / 1.4142135623730951, t = 1.0 / (1.0 + 0.5 * u);
	double p = -1.26551223 + t * (1.00002368 + t * (0.37409196 + t * (0.09678418 + t * (-0.18628806 + t * (0.27886807 +
		t * (-1.13520398 + t * (1.48851587 + t * (-0.82215223 + t * 0.17087277))))))));

	if (z < 0.0)
	{
		/* (Phi(z) = erfc(u) / 2 = t exp(-u^2 + p) / 2, phi(z) = exp(-u^2) / sqrt(2 pi)) */
		*log_cdf = log(0.5 * t) - u * u + p;
		*ratio = 0.7978845608028654 / t * exp(-p);
	}
	else
	{
		double upper = 0.5 * t * exp(-u * u + p), cdf = 1.0 - upper;

		*log_cdf = log(cdf);
		*ratio = 0.3989422804014327 * exp(-0.5 * z * z) / cdf;
	}
}

/* solve a (terms x terms, row-major) x = b in place (Gauss-Jordan, partial
pivoting); FALSE singular */
static int lt_sun_k_solve(double *a, double *b, int terms)
{
	int column, row, other;

	for (column = 0; column < terms; column++)
	{
		int pivot = column;
		double scale;

		for (row = column + 1; row < terms; row++)
		{
			if (fabs(a[row * terms + column]) > fabs(a[pivot * terms + column]))
				pivot = row;
		}
		if (!(fabs(a[pivot * terms + column]) > 1.0e-12))
			return FALSE;
		if (pivot != column)
		{
			for (other = 0; other < terms; other++)
			{
				double swap = a[column * terms + other];

				a[column * terms + other] = a[pivot * terms + other];
				a[pivot * terms + other] = swap;
			}
			scale = b[column];
			b[column] = b[pivot];
			b[pivot] = scale;
		}
		for (row = 0; row < terms; row++)
		{
			if (row == column)
				continue;
			scale = a[row * terms + column] / a[column * terms + column];
			for (other = column; other < terms; other++)
				a[row * terms + other] -= scale * a[column * terms + other];
			b[row] -= scale * b[column];
		}
	}
	for (row = 0; row < terms; row++)
		b[row] /= a[row * terms + row];
	return TRUE;
}

/* the censored model's log-likelihood over the points under the bound, and
(where wanted) its gradient and Hessian, in Olsen's terms (theta = beta /
sigma, h = 1 / sigma: concave, so Newton's steps hold); the parameters
theta[0 .. terms - 1], h last */
static double lt_sun_k_likelihood(struct lt_sun_k_point const *points, long count, float bound, int terms,
	double const *parameters, double *gradient, double *hessian)
{
	int size = terms + 1, a, b;
	double h = parameters[terms], total = 0.0;
	long index;

	if (gradient)
	{
		memset(gradient, 0, sizeof(double) * size);
		memset(hessian, 0, sizeof(double) * size * size);
	}
	for (index = 0; index < count; index++)
	{
		struct lt_sun_k_point const *point = &points[index];
		double mean = 0.0, x[LT_SUN_K_TERMS + 1];

		if (!(point->terms[1] < bound))
			continue;
		for (a = 0; a < terms; a++)
		{
			x[a] = point->terms[a];
			mean += parameters[a] * x[a];
		}
		if (!point->clipped)
		{
			double e = h * point->y - mean;

			total += log(h) - 0.5 * e * e;
			if (gradient)
			{
				x[terms] = -point->y;
				for (a = 0; a < terms; a++)
					gradient[a] += e * x[a];
				gradient[terms] += 1.0 / h - e * point->y;
				for (a = 0; a < size; a++)
				{
					for (b = 0; b < size; b++)
						hessian[a * size + b] -= x[a] * x[b];
				}
				hessian[terms * size + terms] -= 1.0 / (h * h);
			}
		}
		else
		{
			/* (the line's value above the texel's: Phi(mean - h y)) */
			double z = mean - h * point->y, log_cdf, ratio, curve;

			lt_sun_k_normal(z, &log_cdf, &ratio);
			total += log_cdf;
			if (gradient)
			{
				x[terms] = -point->y;
				curve = -ratio * (z + ratio);
				for (a = 0; a < size; a++)
				{
					gradient[a] += ratio * x[a];
					for (b = 0; b < size; b++)
						hessian[a * size + b] += curve * x[a] * x[b];
				}
			}
		}
	}
	return total;
}

/* the censored fit of the points whose x is under bound: the slope of x
(beta's, in y's units) and its standard error */
static struct lt_sun_k_fit lt_sun_k_censored(struct lt_sun_k_point const *points, long count, float bound, int terms)
{
	struct lt_sun_k_fit fit = { FALSE, 0.0, 0.0 };
	int size = terms + 1, a, b, step;
	double normal[LT_SUN_K_TERMS * LT_SUN_K_TERMS], right[LT_SUN_K_TERMS], parameters[LT_SUN_K_TERMS + 1];
	double gradient[LT_SUN_K_TERMS + 1], hessian[(LT_SUN_K_TERMS + 1) * (LT_SUN_K_TERMS + 1)];
	double residual = 0.0, unclipped = 0.0, last;
	long index;

	/* (a start: least squares over the unclipped texels) */
	memset(normal, 0, sizeof(normal));
	memset(right, 0, sizeof(right));
	for (index = 0; index < count; index++)
	{
		struct lt_sun_k_point const *point = &points[index];

		if (point->clipped || !(point->terms[1] < bound))
			continue;
		for (a = 0; a < terms; a++)
		{
			right[a] += point->terms[a] * point->y;
			for (b = 0; b < terms; b++)
				normal[a * terms + b] += point->terms[a] * point->terms[b];
		}
		unclipped += 1.0;
	}
	if (unclipped < (double)(terms + 2) || !lt_sun_k_solve(normal, right, terms))
		return fit;
	for (index = 0; index < count; index++)
	{
		struct lt_sun_k_point const *point = &points[index];
		double e = point->y;

		if (point->clipped || !(point->terms[1] < bound))
			continue;
		for (a = 0; a < terms; a++)
			e -= right[a] * point->terms[a];
		residual += e * e;
	}
	parameters[terms] = 1.0 / MAX(sqrt(residual / unclipped), 1.0e-4);
	for (a = 0; a < terms; a++)
		parameters[a] = right[a] * parameters[terms];
	/* (Newton's steps, each halved till the likelihood rises) */
	last = lt_sun_k_likelihood(points, count, bound, terms, parameters, NULL, NULL);
	for (step = 0; step < 50; step++)
	{
		double change[LT_SUN_K_TERMS + 1], tried[LT_SUN_K_TERMS + 1], negated[(LT_SUN_K_TERMS + 1) * (LT_SUN_K_TERMS + 1)];
		double scale = 1.0, now = last;
		int halving;

		lt_sun_k_likelihood(points, count, bound, terms, parameters, gradient, hessian);
		for (a = 0; a < size * size; a++)
			negated[a] = -hessian[a];
		memcpy(change, gradient, sizeof(double) * size);
		if (!lt_sun_k_solve(negated, change, size))
			return fit;
		for (halving = 0; halving < 30; halving++, scale *= 0.5)
		{
			for (a = 0; a < size; a++)
				tried[a] = parameters[a] + scale * change[a];
			if (tried[terms] > 0.0 && (now = lt_sun_k_likelihood(points, count, bound, terms, tried, NULL, NULL)) >= last)
				break;
		}
		if (halving == 30)
			break;
		memcpy(parameters, tried, sizeof(double) * size);
		if (now - last < 1.0e-9 * (1.0 + fabs(last)))
		{
			last = now;
			break;
		}
		last = now;
	}
	/* (beta's slope theta_x / h, its variance by the inverse of the
	information at the optimum, through the ratio's gradient) */
	{
		double information[(LT_SUN_K_TERMS + 1) * (LT_SUN_K_TERMS + 1)], g[LT_SUN_K_TERMS + 1], v[LT_SUN_K_TERMS + 1];
		double h = parameters[terms], variance = 0.0;

		lt_sun_k_likelihood(points, count, bound, terms, parameters, gradient, hessian);
		for (a = 0; a < size * size; a++)
			information[a] = -hessian[a];
		memset(g, 0, sizeof(g));
		g[1] = 1.0 / h;
		g[terms] = -parameters[1] / (h * h);
		memcpy(v, g, sizeof(double) * size);
		if (!lt_sun_k_solve(information, v, size))
			return fit;
		for (a = 0; a < size; a++)
			variance += g[a] * v[a];
		fit.ok = variance >= 0.0;
		fit.slope = parameters[1] / h;
		fit.error = sqrt(MAX(variance, 0.0));
	}
	return fit;
}

/* ---------- the measurement */

enum
{
	_lt_sun_k_job_idle = 0,
	_lt_sun_k_job_surfaces,
	_lt_sun_k_job_sample,
	_lt_sun_k_job_fit,
};

static struct
{
	int stage;
	void const *structure_bsp;
	long group;
	long sky_index;
	int which;
	unsigned long long dkey;
	float direction[3], color[3], power;
	float luminance;
	float fill_directions[LT_SUN_K_FILLS][3];
	int fill_count, terms;
	struct lt_sun_k_triangle *triangles;
	long triangle_count, page_count;
	double *cumulative;
	double total;
	struct lt_sun_k_page *pages;
	struct lt_sun_k_point *points;
	struct lt_sun_k_casters casters, surfaces;
	long sample, lit, taken;
	unsigned long state;
	double sx, sy, sxx, sxy, syy;
	int fit_bound;
	struct lt_sun_k_fit fits[LT_SUN_K_BOUNDS];
	float ks[LT_SUN_K_BOUNDS], least, most;
	double cpu_ms;
} lt_sun_k_job;

static int lt_sun_k_async_wanted(void)
{
	static int pt_mode = -1, fixed = -1;

	if (pt_mode < 0)
	{
		char const *pt = getenv("HALO_PT");
		char const *views = getenv("HALO_LT2_VIEWS");
		char const *audit = getenv("HALO_LT2_AUDIT");

		pt_mode = (!pt || strcmp(pt, "0") != 0) &&
			!(views && !strcmp(views, "1")) &&
			!(audit && *audit);
	}
	if (fixed < 0)
		fixed = config_real("debug.frame_time") > 0.0 || halo_fixed_step();
	return pt_mode && !fixed && !halo_loading_map_shown();
}

static float lt_sun_k_fallback_k(long sky_index, int which, struct lt_input_sky_light const *sun)
{
	int index;

	for (index = 0; index < lt_sun_k.count; index++)
	{
		if (lt_sun_k.kept[index].sky_index == sky_index && lt_sun_k.kept[index].light_index == which &&
			!memcmp(lt_sun_k.kept[index].direction, sun->direction, sizeof(lt_sun_k.kept[index].direction)) &&
			!memcmp(lt_sun_k.kept[index].color, sun->color, sizeof(lt_sun_k.kept[index].color)) &&
			lt_sun_k.kept[index].power == sun->power)
		{
			return lt_sun_k.kept[index].k;
		}
	}
	return 1.0f;
}

static void lt_sun_k_store(void const *structure_bsp, long sky_index, int which,
	struct lt_input_sky_light const *sun, unsigned long long dkey, float k)
{
	int index = lt_sun_k.count < LT_SUN_K_KEPT ? lt_sun_k.count++ : LT_SUN_K_KEPT - 1;

	lt_sun_k.kept[index].structure_bsp = structure_bsp;
	lt_sun_k.kept[index].sky_index = sky_index;
	lt_sun_k.kept[index].light_index = which;
	memcpy(lt_sun_k.kept[index].direction, sun->direction, sizeof(lt_sun_k.kept[index].direction));
	memcpy(lt_sun_k.kept[index].color, sun->color, sizeof(lt_sun_k.kept[index].color));
	lt_sun_k.kept[index].power = sun->power;
	lt_sun_k.kept[index].k = k;
	if (lt_sun_k.disk_count < 256)
	{
		lt_sun_k.disk[lt_sun_k.disk_count].key = dkey;
		lt_sun_k.disk[lt_sun_k.disk_count].k = k;
		lt_sun_k.disk_count++;
		lt_sun_k_disk_save();
	}
}

static void lt_sun_k_job_release_scene(void)
{
	long index;

	if (lt_sun_k_job.pages)
	{
		for (index = 0; index < lt_sun_k_job.page_count; index++)
			free(lt_sun_k_job.pages[index].rgb);
		free(lt_sun_k_job.pages);
		lt_sun_k_job.pages = NULL;
	}
	free(lt_sun_k_job.cumulative);
	lt_sun_k_job.cumulative = NULL;
	free(lt_sun_k_job.triangles);
	lt_sun_k_job.triangles = NULL;
	lt_sun_k_casters_free(&lt_sun_k_job.casters);
	lt_sun_k_casters_free(&lt_sun_k_job.surfaces);
}

static void lt_sun_k_job_free(void)
{
	lt_sun_k_job_release_scene();
	free(lt_sun_k_job.points);
	memset(&lt_sun_k_job, 0, sizeof(lt_sun_k_job));
}

static float lt_sun_k_job_finish(void)
{
	long sky_index = lt_sun_k_job.sky_index;
	int which = lt_sun_k_job.which;
	long taken = lt_sun_k_job.taken, lit = lt_sun_k_job.lit;
	float luminance = lt_sun_k_job.luminance, power = lt_sun_k_job.power;
	float k = 1.0f, ks[LT_SUN_K_BOUNDS], least = lt_sun_k_job.least, most = lt_sun_k_job.most;
	double r = 0.0, error_k = 0.0, elapsed_ms = lt_sun_k_job.cpu_ms;
	char const *why = NULL;

	memcpy(ks, lt_sun_k_job.ks, sizeof(ks));
	if (taken < 3 * LT_SUN_K_TERMS)
		why = "no lightmapped points";
	else
	{
		double n = (double)taken;
		double vxx = n * lt_sun_k_job.sxx - lt_sun_k_job.sx * lt_sun_k_job.sx;
		double vyy = n * lt_sun_k_job.syy - lt_sun_k_job.sy * lt_sun_k_job.sy;

		r = vxx > 0.0 && vyy > 0.0 ? (n * lt_sun_k_job.sxy - lt_sun_k_job.sx * lt_sun_k_job.sy) / sqrt(vxx * vyy) : 0.0;
		k = ks[LT_SUN_K_BOUNDS - 1];
		error_k = lt_sun_k_job.fits[LT_SUN_K_BOUNDS - 1].error / (luminance * power);
		if (lit < LT_SUN_K_LIT_LEAST)
			why = "too few sunlit points";
		else if (!lt_sun_k_job.fits[LT_SUN_K_BOUNDS - 1].ok)
			why = "no fit";
		else if (r < LT_SUN_K_R_LEAST)
			why = "too weak a correlation";
		else if (!(lt_sun_k_job.fits[LT_SUN_K_BOUNDS - 1].slope > 0.0) ||
			lt_sun_k_job.fits[LT_SUN_K_BOUNDS - 1].error > LT_SUN_K_ERROR_MOST * lt_sun_k_job.fits[LT_SUN_K_BOUNDS - 1].slope)
		{
			why = "too uncertain a slope";
		}
		else if (!(k > 0.0f) || k > LT_SUN_K_MOST)
			why = "a k out of its range";
		else if (!(least > 0.0f) || most > LT_SUN_K_SPREAD_MOST * least)
			why = "the model does not hold: k moves with the cosine's bound";
	}
	lt_sun_k_job_free();
	if (why)
	{
		platform_log("lt lights: sun %d of sky %ld: the bake's strength not taken (%s: n %ld, %ld sunlit, r %.2f, "
			"k %.3f, by the cosine's bounds 0.4 0.6 0.8 1: %.3f %.3f %.3f %.3f; %.0f ms): its power as the tag's (k 1)",
			which, sky_index, why, taken, lit, r, k, ks[0], ks[1], ks[2], ks[3], elapsed_ms);
		return 1.0f;
	}
	if (fabs(k - 1.0f) < LT_SUN_K_ERRORS * error_k)
	{
		platform_log("lt lights: sun %d of sky %ld: the level's bake shows k %.3f of its tag's power (error %.3f, n %ld, "
			"%ld sunlit, r %.2f, by the cosine's bounds %.3f %.3f %.3f %.3f; %.0f ms), within %.0f of its errors of the "
			"tag's reading: the tag's (k 1)", which, sky_index, k, error_k, taken, lit, r, ks[0], ks[1], ks[2], ks[3],
			elapsed_ms, LT_SUN_K_ERRORS);
		return 1.0f;
	}
	platform_log("lt lights: sun %d of sky %ld: k %.3f, the share of its tag's power the level's bake shows (error %.3f, "
		"n %ld, %ld sunlit, r %.2f, by the cosine's bounds 0.4 0.6 0.8 1: %.3f %.3f %.3f %.3f; %.0f ms)", which,
		sky_index, k, error_k, taken, lit, r, ks[0], ks[1], ks[2], ks[3], elapsed_ms);
	return k;
}

static int lt_sun_k_job_start(struct structure_bsp const *structure_bsp, long sky_index, int which, int count,
	struct lt_input_sky_light const *lights, unsigned long long dkey, float *immediate)
{
	long group = structure_bsp ? structure_bsp->lightmap_group.index : NONE;
	struct lt_input_sky_light const *sun = &lights[which];
	unsigned long long started = SDL_GetTicksNS();
	float luminance = lt_light_luminance(sun->color);
	long index;

	if (!structure_bsp || group == NONE || !tag_index_is_group(group, BITMAP_GROUP_TAG))
	{
		/* (not kept: tried again at the next gather, told once a BSP) */
		if (!lt_sun_k.told)
		{
			platform_log("lt lights: sun %d of sky %ld: no lightmap to measure it on yet (its bitmap %08lx): its power "
				"as the tag's (k 1) till there is", which, sky_index, (unsigned long)group);
			lt_sun_k.told = TRUE;
		}
		*immediate = -1.0f;
		return TRUE;
	}
	if (!(luminance * sun->power > 0.0f))
	{
		*immediate = 1.0f;
		return TRUE;
	}
	lt_sun_k_job_free();
	lt_sun_k_job.structure_bsp = structure_bsp;
	lt_sun_k_job.group = group;
	lt_sun_k_job.sky_index = sky_index;
	lt_sun_k_job.which = which;
	lt_sun_k_job.dkey = dkey;
	memcpy(lt_sun_k_job.direction, sun->direction, sizeof(lt_sun_k_job.direction));
	memcpy(lt_sun_k_job.color, sun->color, sizeof(lt_sun_k_job.color));
	lt_sun_k_job.power = sun->power;
	lt_sun_k_job.luminance = luminance;
	lt_sun_k_job.state = 0x9E3779B9UL ^ (unsigned long)(sky_index * 31 + which);
	/* (the other sky lights with power: the fills' terms) */
	for (index = 0; index < count && lt_sun_k_job.fill_count < LT_SUN_K_FILLS; index++)
	{
		if (index != which && lights[index].power > 0.0f)
		{
			memcpy(lt_sun_k_job.fill_directions[lt_sun_k_job.fill_count], lights[index].direction,
				sizeof(lt_sun_k_job.fill_directions[0]));
			lt_sun_k_job.fill_count++;
		}
	}
	lt_sun_k_job.terms = 3 + lt_sun_k_job.fill_count;
	lt_sun_k_job.triangle_count = lt_sun_k_triangles(structure_bsp, &lt_sun_k_job.triangles, &lt_sun_k_job.page_count);
	if (lt_sun_k_job.triangle_count > 0 && lt_sun_k_job.page_count > 0)
	{
		lt_sun_k_job.cumulative = malloc(sizeof(*lt_sun_k_job.cumulative) * (size_t)lt_sun_k_job.triangle_count);
		/* (the game's malloc and free are its debug memory's: no calloc) */
		lt_sun_k_job.pages = malloc(sizeof(*lt_sun_k_job.pages) * (size_t)lt_sun_k_job.page_count);
		if (lt_sun_k_job.pages)
			memset(lt_sun_k_job.pages, 0, sizeof(*lt_sun_k_job.pages) * (size_t)lt_sun_k_job.page_count);
		lt_sun_k_job.points = malloc(sizeof(*lt_sun_k_job.points) * LT_SUN_K_SAMPLES);
	}
	if (!lt_sun_k_job.cumulative || !lt_sun_k_job.pages || !lt_sun_k_job.points ||
		!lt_sun_k_casters_make(structure_bsp, TRUE, &lt_sun_k_job.casters))
	{
		lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - started) / 1.0e6;
		*immediate = lt_sun_k_job_finish();
		return TRUE;
	}
	/* (each triangle's share by its area; a horizon's plane none) */
	for (index = 0; index < lt_sun_k_job.triangle_count; index++)
	{
		struct lt_sun_k_triangle const *t = &lt_sun_k_job.triangles[index];
		double e1[3], e2[3], c[3], area;
		int a;

		for (a = 0; a < 3; a++)
		{
			e1[a] = t->corners[1][a] - t->corners[0][a];
			e2[a] = t->corners[2][a] - t->corners[0][a];
		}
		c[0] = e1[1] * e2[2] - e1[2] * e2[1];
		c[1] = e1[2] * e2[0] - e1[0] * e2[2];
		c[2] = e1[0] * e2[1] - e1[1] * e2[0];
		area = 0.5 * sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
		if (area >= LT_SUN_K_AREA_MOST || t->page < 0 || t->page >= lt_sun_k_job.page_count ||
			fabs((t->corners[0][0] + t->corners[1][0] + t->corners[2][0]) / 3.0) >= LT_SUN_K_REACH_MOST ||
			fabs((t->corners[0][1] + t->corners[1][1] + t->corners[2][1]) / 3.0) >= LT_SUN_K_REACH_MOST)
		{
			area = 0.0;
		}
		lt_sun_k_job.total += area;
		lt_sun_k_job.cumulative[index] = lt_sun_k_job.total;
	}
	lt_sun_k_job.stage = _lt_sun_k_job_surfaces;
	lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - started) / 1.0e6;
	return FALSE;
}

static int lt_sun_k_job_step(unsigned long long budget_ns, float *result)
{
	static float const bounds[LT_SUN_K_BOUNDS] = { 0.4f, 0.6f, 0.8f, 1.01f };
	struct structure_bsp const *structure_bsp = global_structure_bsp_get();
	unsigned long long step_start = SDL_GetTicksNS();

	if (lt_sun_k_job.stage == _lt_sun_k_job_surfaces)
	{
		if (!structure_bsp || !lt_sun_k_casters_make(structure_bsp, FALSE, &lt_sun_k_job.surfaces))
		{
			lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
			*result = lt_sun_k_job_finish();
			return TRUE;
		}
		lt_sun_k_job.stage = _lt_sun_k_job_sample;
		if (budget_ns > 0)
		{
			lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
			return FALSE;
		}
	}
	if (lt_sun_k_job.stage == _lt_sun_k_job_sample)
	{
		long chunk = 0;

		while (lt_sun_k_job.total > 0.0 && lt_sun_k_job.sample < LT_SUN_K_SAMPLES)
		{
			double pick = lt_sun_k_uniform(&lt_sun_k_job.state) * lt_sun_k_job.total;
			float r1 = lt_sun_k_uniform(&lt_sun_k_job.state), r2 = lt_sun_k_uniform(&lt_sun_k_job.state);
			float root, bary[3], uv[2], point[3];
			float linear[3], tangent[3], bitangent[3], length, open = 0.0f;
			long low = 0, high = lt_sun_k_job.triangle_count - 1, at, column, row;
			struct lt_sun_k_triangle const *t;
			struct lt_sun_k_page *page;
			struct lt_sun_k_point *out = &lt_sun_k_job.points[lt_sun_k_job.taken];
			int a, ray, fill, clipped = FALSE;

			lt_sun_k_job.sample++;
			chunk++;
			while (low < high)
			{
				long middle = (low + high) / 2;

				if (lt_sun_k_job.cumulative[middle] <= pick)
					low = middle + 1;
				else
					high = middle;
			}
			t = &lt_sun_k_job.triangles[low];
			root = (float)sqrt(r1);
			bary[0] = 1.0f - root;
			bary[1] = root * (1.0f - r2);
			bary[2] = root * r2;
			for (a = 0; a < 3; a++)
				point[a] = bary[0] * t->corners[0][a] + bary[1] * t->corners[1][a] + bary[2] * t->corners[2][a];
			uv[0] = bary[0] * t->uv[0][0] + bary[1] * t->uv[1][0] + bary[2] * t->uv[2][0];
			uv[1] = bary[0] * t->uv[0][1] + bary[1] * t->uv[1][1] + bary[2] * t->uv[2][1];
			page = &lt_sun_k_job.pages[t->page];
			if (!page->rgb && !page->width)
			{
				/* (a page read once, as first needed; one that cannot be: none) */
				if (!lt_sun_k_page_read(lt_sun_k_job.group, t->page, page))
					page->width = -1;
			}
			if (page->rgb)
			{
				column = (long)(PIN(uv[0], 0.0f, 1.0f) * (float)page->width);
				row = (long)(PIN(uv[1], 0.0f, 1.0f) * (float)page->height);
				column = PIN(column, 0, page->width - 1);
				row = PIN(row, 0, page->height - 1);
				at = (row * page->width + column) * 3;
				for (a = 0; a < 3; a++)
				{
					linear[a] = lt_image_linear(page->rgb[at + a] / 255.0f);
					if (page->rgb[at + a] >= LT_SUN_K_CLIPPED)
						clipped = TRUE;
				}
				out->y = lt_light_luminance(linear);
				out->clipped = clipped;
				/* (the terms: 1, the sun's, the fills', the sky's) */
				memset(out->terms, 0, sizeof(out->terms));
				out->terms[0] = 1.0f;
				for (fill = -1; fill < lt_sun_k_job.fill_count; fill++)
				{
					float const *direction = fill < 0 ? lt_sun_k_job.direction : lt_sun_k_job.fill_directions[fill];
					float cosine = t->normal[0] * direction[0] + t->normal[1] * direction[1] + t->normal[2] * direction[2];

					if (cosine > 0.0f && lt_sun_k_open(fill < 0 ? &lt_sun_k_job.casters : &lt_sun_k_job.surfaces,
						point, t->normal, direction))
						out->terms[2 + fill] = cosine;
				}
				/* (the sky: cosine-distributed rays about the normal, on a
				basis of the normal's) */
				if (fabs(t->normal[2]) < 0.9f)
				{
					tangent[0] = -t->normal[1];
					tangent[1] = t->normal[0];
					tangent[2] = 0.0f;
				}
				else
				{
					tangent[0] = 0.0f;
					tangent[1] = -t->normal[2];
					tangent[2] = t->normal[1];
				}
				length = (float)sqrt(tangent[0] * tangent[0] + tangent[1] * tangent[1] + tangent[2] * tangent[2]);
				for (a = 0; a < 3; a++)
					tangent[a] /= length;
				bitangent[0] = t->normal[1] * tangent[2] - t->normal[2] * tangent[1];
				bitangent[1] = t->normal[2] * tangent[0] - t->normal[0] * tangent[2];
				bitangent[2] = t->normal[0] * tangent[1] - t->normal[1] * tangent[0];
				for (ray = 0; ray < LT_SUN_K_SKY_RAYS; ray++)
				{
					float u1 = lt_sun_k_uniform(&lt_sun_k_job.state), u2 = lt_sun_k_uniform(&lt_sun_k_job.state);
					float radius = (float)sqrt(u1), angle = 6.2831853f * u2, up = (float)sqrt(MAX(1.0f - u1, 0.0f));
					float direction[3];

					for (a = 0; a < 3; a++)
					{
						direction[a] = tangent[a] * radius * (float)cos(angle) + bitangent[a] * radius * (float)sin(angle) +
							t->normal[a] * up;
					}
					if (lt_sun_k_open(&lt_sun_k_job.surfaces, point, t->normal, direction))
						open += 1.0f;
				}
				out->terms[2 + lt_sun_k_job.fill_count] = open / LT_SUN_K_SKY_RAYS;
				/* (the sun's term second: the fills' after it, the sky last) */
				{
					float x = out->terms[1];

					if (x > 0.05f)
						lt_sun_k_job.lit++;
					lt_sun_k_job.sx += x;
					lt_sun_k_job.sy += out->y;
					lt_sun_k_job.sxx += (double)x * x;
					lt_sun_k_job.sxy += (double)x * out->y;
					lt_sun_k_job.syy += (double)out->y * out->y;
				}
				lt_sun_k_job.taken++;
			}
			if (budget_ns > 0 && (chunk & (LT_SUN_K_LIVE_CHUNK - 1)) == 0 &&
				(SDL_GetTicksNS() - step_start) >= budget_ns)
			{
				lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
				return FALSE;
			}
		}
		lt_sun_k_job_release_scene();
		if (lt_sun_k_job.taken < 3 * LT_SUN_K_TERMS)
		{
			lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
			*result = lt_sun_k_job_finish();
			return TRUE;
		}
		lt_sun_k_job.stage = _lt_sun_k_job_fit;
		lt_sun_k_job.fit_bound = 0;
		if (budget_ns > 0)
		{
			lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
			return FALSE;
		}
	}
	if (lt_sun_k_job.stage == _lt_sun_k_job_fit)
	{
		while (lt_sun_k_job.fit_bound < LT_SUN_K_BOUNDS)
		{
			int bound = lt_sun_k_job.fit_bound++;

			lt_sun_k_job.fits[bound] = lt_sun_k_censored(lt_sun_k_job.points, lt_sun_k_job.taken,
				bounds[bound], lt_sun_k_job.terms);
			lt_sun_k_job.ks[bound] = lt_sun_k_job.fits[bound].ok ?
				(float)(lt_sun_k_job.fits[bound].slope / (lt_sun_k_job.luminance * lt_sun_k_job.power)) : 0.0f;
			if (bound == 0 || lt_sun_k_job.ks[bound] < lt_sun_k_job.least)
				lt_sun_k_job.least = lt_sun_k_job.ks[bound];
			if (bound == 0 || lt_sun_k_job.ks[bound] > lt_sun_k_job.most)
				lt_sun_k_job.most = lt_sun_k_job.ks[bound];
			if (budget_ns > 0 && lt_sun_k_job.fit_bound < LT_SUN_K_BOUNDS)
			{
				lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
				return FALSE;
			}
		}
		lt_sun_k_job.cpu_ms += (double)(SDL_GetTicksNS() - step_start) / 1.0e6;
		*result = lt_sun_k_job_finish();
		return TRUE;
	}
	*result = 1.0f;
	return TRUE;
}

float lt_sun_bake_k(long sky_index, int which, int count, struct lt_input_sky_light const *lights)
{
	struct structure_bsp const *structure_bsp = global_structure_bsp_get();
	struct lt_input_sky_light const *sun;
	unsigned long long dkey;
	float result = 1.0f;
	int index;

	if (!structure_bsp || which < 0 || which >= count)
		return 1.0f;
	sun = &lights[which];
	if (structure_bsp != lt_sun_k.structure_bsp)
	{
		lt_sun_k.structure_bsp = structure_bsp;
		lt_sun_k.told = FALSE;
	}
	if (lt_sun_k_job.stage != _lt_sun_k_job_idle &&
		(lt_sun_k_job.structure_bsp != structure_bsp || lt_sun_k_job.group != structure_bsp->lightmap_group.index))
	{
		lt_sun_k_job_free();
	}
	for (index = 0; index < lt_sun_k.count; index++)
	{
		if (lt_sun_k.kept[index].structure_bsp == structure_bsp &&
			lt_sun_k.kept[index].sky_index == sky_index && lt_sun_k.kept[index].light_index == which &&
			!memcmp(lt_sun_k.kept[index].direction, sun->direction, sizeof(lt_sun_k.kept[index].direction)) &&
			!memcmp(lt_sun_k.kept[index].color, sun->color, sizeof(lt_sun_k.kept[index].color)) &&
			lt_sun_k.kept[index].power == sun->power)
		{
			return lt_sun_k.kept[index].k;
		}
	}
	lt_sun_k_disk_load();
	dkey = lt_sun_k_disk_key(structure_bsp, sky_index, which, count, lights);
	for (index = 0; index < lt_sun_k.disk_count; index++)
	{
		if (lt_sun_k.disk[index].key == dkey)
		{
			int slot = lt_sun_k.count < LT_SUN_K_KEPT ? lt_sun_k.count++ : LT_SUN_K_KEPT - 1;

			lt_sun_k.kept[slot].structure_bsp = structure_bsp;
			lt_sun_k.kept[slot].sky_index = sky_index;
			lt_sun_k.kept[slot].light_index = which;
			memcpy(lt_sun_k.kept[slot].direction, sun->direction, sizeof(lt_sun_k.kept[slot].direction));
			memcpy(lt_sun_k.kept[slot].color, sun->color, sizeof(lt_sun_k.kept[slot].color));
			lt_sun_k.kept[slot].power = sun->power;
			lt_sun_k.kept[slot].k = lt_sun_k.disk[index].k;
			platform_log("lt lights: sun %d of sky %ld: k %.3f (cached)", which, sky_index, lt_sun_k.disk[index].k);
			return lt_sun_k.disk[index].k;
		}
	}
	/* (under live Pure PT mid-level BSP switches, time-slice the 48k-sample
	measurement across frames instead of stalling the game thread for ~470 ms) */
	if (lt_sun_k_async_wanted())
	{
		if (lt_sun_k_job.stage != _lt_sun_k_job_idle && lt_sun_k_job.dkey != dkey)
			return lt_sun_k_fallback_k(sky_index, which, sun);
		if (lt_sun_k_job.stage == _lt_sun_k_job_idle)
		{
			if (!lt_sun_k_job_start(structure_bsp, sky_index, which, count, lights, dkey, &result))
				return lt_sun_k_fallback_k(sky_index, which, sun);
		}
		else if (!lt_sun_k_job_step(LT_SUN_K_LIVE_BUDGET_NS, &result))
		{
			return lt_sun_k_fallback_k(sky_index, which, sun);
		}
	}
	else
	{
		if (lt_sun_k_job.stage != _lt_sun_k_job_idle && lt_sun_k_job.dkey != dkey)
			lt_sun_k_job_free();
		if (lt_sun_k_job.stage == _lt_sun_k_job_idle)
		{
			if (!lt_sun_k_job_start(structure_bsp, sky_index, which, count, lights, dkey, &result))
				(void)lt_sun_k_job_step(0ULL, &result);
		}
		else
		{
			(void)lt_sun_k_job_step(0ULL, &result);
		}
	}
	if (result < 0.0f)
		return 1.0f;
	lt_sun_k_store(structure_bsp, sky_index, which, sun, dkey, result);
	return result;
}
