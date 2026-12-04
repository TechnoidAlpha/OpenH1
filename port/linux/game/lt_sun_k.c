/*
LT_SUN_K.C

The ray-traced lighting's narrow suns at the strength the level's own bake
gave them (lt_sun_k.h).

Why. A sky light's power is the lightmap tool's input (its colour x power
the irradiance on a surface facing it: lt_light_colour.h,
lt_lights_build.c's LT_SKY_SUN_K), and that reading was measured on one
level, b30, where it holds (k about 0.9 there, a30's about 0.8). It does not
on every level: a50's moon (grey 0.51, power 0.4) shows in a50's own
lightmap at about 0.2 of it, measured on the bake the same way (lt2 lit a50
2.2 stops over the classic picture). Nothing in the tag says why. The
lightmap is the tool's answer key, so the strength is taken from it, level
by level, with no constant fitted to any one level.

How (the per-texel reading that set LT_SKY_SUN_K on b30, made general):
LT_SUN_K_SAMPLES points of the loaded BSP's lightmapped triangles, drawn by
area (a deterministic sequence of its own: the game's random seeds
untouched), each its lightmap texel (the page's, made linear by lt_light_colour.h's
lt_image_linear, as the bake's pages are display-encoded) and x, the sun's cosine at the triangle's
normal where the structure's collision does not block the sun (0 where it
does, or the point faces away). The texels' luminance is a straight line in
x, its slope the sun's irradiance per unit cosine in the bake's light; k is
that slope over the tag's luminance x power. Only x under LT_SUN_K_X_MOST
and texels under LT_SUN_K_TEXEL_MOST, where the 8-bit pages do not clip a
sunlit texel (b30's do above about 0.45 of cosine). A horizon's plane
(hundreds of units across) is left out. The rest of the light (the sky's,
the lamps', every bounce) is the line's intercept and its scatter: the fit
is weak where little of the level faces the sun unblocked, so k is taken
only with at least LT_SUN_K_LIT_LEAST sunlit points, a correlation of
LT_SUN_K_R_LEAST and the slope's standard error under LT_SUN_K_ERROR_MOST
of it, and k within (0, LT_SUN_K_MOST]; else 1, today's reading, never an
extrapolation (an interior level such as d20 or b40, which shows little of
its sun). And only where it departs from the tag's reading by more than
the method's own resolution, a stop (LT_SUN_K_RESOLUTION): the day
levels' readings (b30's, a30's) spread over most of one with the cosine's
bound, where they agree with the tag's, so they keep 1 and the levels the tag's
reading was checked on are as they were. Logged with n, the sunlit points, r
and the error.

Measured once a BSP and light at its first use (a level's load: some tens
of milliseconds, its pages read from the map as rt_export.c reads them),
then kept until the BSP changes. Deterministic from the map's own data, so
the bake's disk cache (its key holds the suns' powers) stays its own.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_lookup.h"
#include "cache/cache_files.h"
#include "physics/collisions.h"
#include "rasterizer/rasterizer_geometry.h"
#include "scenario/scenario.h"
#include "structures/structure_bsp_definitions.h"
#include "structures/structures.h"
#include "tag_files/tag_groups.h"

#include "lt_light_colour.h"
#include "lt_sun_k.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void platform_log(const char *format, ...);
boolean tag_index_is_group(long tag_index, long group_tag);

/* ---------- constants */

#define LT_SUN_K_SAMPLES 24000
#define LT_SUN_K_X_MOST 0.4f
#define LT_SUN_K_TEXEL_MOST 0.95f
#define LT_SUN_K_LIT_LEAST 400
#define LT_SUN_K_R_LEAST 0.1f
#define LT_SUN_K_ERROR_MOST 0.25f
#define LT_SUN_K_MOST 2.0f
/* the method's resolution: within a stop of the tag's reading, the
tag's (the spread of its readings on the day levels it agrees with: b30's
0.74 to 0.87, a30's 0.63 to 0.81, by the cosine's bound, where the
per-texel medians that set LT_SKY_SUN_K read 0.88 to 1.00) */
#define LT_SUN_K_RESOLUTION 0.5f
/* a triangle left out: a horizon's plane */
#define LT_SUN_K_AREA_MOST 400.0f
#define LT_SUN_K_REACH_MOST 600.0f
/* the measurements kept (a BSP's suns) */
#define LT_SUN_K_KEPT 16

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

static struct
{
	void const *structure_bsp;
	int count;
	struct
	{
		long sky_index, light_index;
		float direction[3], color[3], power;
		float k;
	} kept[LT_SUN_K_KEPT];
} lt_sun_k;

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

/* ---------- the measurement */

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

static float lt_sun_k_measure(long sky_index, long light_index, float const direction[3], float const color[3],
	float power)
{
	struct structure_bsp const *structure_bsp = global_structure_bsp_get();
	long group = structure_bsp ? structure_bsp->lightmap_group.index : NONE;
	struct lt_sun_k_triangle *triangles = NULL;
	struct lt_sun_k_page *pages = NULL;
	double *cumulative = NULL, n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0, syy = 0.0, total = 0.0;
	long triangle_count, page_count = 0, sample, index, lit = 0;
	unsigned long state = 0x9E3779B9UL ^ (unsigned long)(sky_index * 31 + light_index);
	float luminance = lt_light_luminance(color), k = 1.0f;
	char const *why = NULL;
	double slope = 0.0, r = 0.0, error = 0.0;

	if (!structure_bsp || group == NONE || !tag_index_is_group(group, BITMAP_GROUP_TAG))
	{
		platform_log("lt lights: sun %ld of sky %ld: no lightmap to measure it on: its power as the tag's (k 1)",
			light_index, sky_index);
		return 1.0f;
	}
	if (!(luminance * power > 0.0f))
		return 1.0f;
	triangle_count = lt_sun_k_triangles(structure_bsp, &triangles, &page_count);
	if (triangle_count > 0 && page_count > 0)
	{
		cumulative = malloc(sizeof(*cumulative) * (size_t)triangle_count);
		pages = calloc((size_t)page_count, sizeof(*pages));
	}
	if (cumulative && pages)
	{
		/* (each triangle's share by its area; a horizon's plane none) */
		for (index = 0; index < triangle_count; index++)
		{
			struct lt_sun_k_triangle const *t = &triangles[index];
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
			if (area >= LT_SUN_K_AREA_MOST || t->page < 0 || t->page >= page_count ||
				fabs((t->corners[0][0] + t->corners[1][0] + t->corners[2][0]) / 3.0) >= LT_SUN_K_REACH_MOST ||
				fabs((t->corners[0][1] + t->corners[1][1] + t->corners[2][1]) / 3.0) >= LT_SUN_K_REACH_MOST)
			{
				area = 0.0;
			}
			total += area;
			cumulative[index] = total;
		}
		for (sample = 0; total > 0.0 && sample < LT_SUN_K_SAMPLES; sample++)
		{
			double pick = lt_sun_k_uniform(&state) * total;
			float r1 = lt_sun_k_uniform(&state), r2 = lt_sun_k_uniform(&state), root, bary[3], uv[2], point[3], cosine;
			float x = 0.0f, y, linear[3];
			long low = 0, high = triangle_count - 1, at, column, row;
			struct lt_sun_k_triangle const *t;
			struct lt_sun_k_page *page;
			int a;

			while (low < high)
			{
				long middle = (low + high) / 2;

				if (cumulative[middle] <= pick)
					low = middle + 1;
				else
					high = middle;
			}
			t = &triangles[low];
			root = (float)sqrt(r1);
			bary[0] = 1.0f - root;
			bary[1] = root * (1.0f - r2);
			bary[2] = root * r2;
			for (a = 0; a < 3; a++)
				point[a] = bary[0] * t->corners[0][a] + bary[1] * t->corners[1][a] + bary[2] * t->corners[2][a];
			uv[0] = bary[0] * t->uv[0][0] + bary[1] * t->uv[1][0] + bary[2] * t->uv[2][0];
			uv[1] = bary[0] * t->uv[0][1] + bary[1] * t->uv[1][1] + bary[2] * t->uv[2][1];
			page = &pages[t->page];
			if (!page->rgb && !page->width)
			{
				/* (a page read once, as first needed; one that cannot be: none) */
				if (!lt_sun_k_page_read(group, t->page, page))
					page->width = -1;
			}
			if (!page->rgb)
				continue;
			column = (long)(PIN(uv[0], 0.0f, 1.0f) * (float)page->width);
			row = (long)(PIN(uv[1], 0.0f, 1.0f) * (float)page->height);
			column = PIN(column, 0, page->width - 1);
			row = PIN(row, 0, page->height - 1);
			at = (row * page->width + column) * 3;
			for (a = 0; a < 3; a++)
				linear[a] = lt_image_linear(page->rgb[at + a] / 255.0f);
			y = lt_light_luminance(linear);
			cosine = t->normal[0] * direction[0] + t->normal[1] * direction[1] + t->normal[2] * direction[2];
			if (cosine > 0.0f)
			{
				struct collision_result collision;
				real_point3d start;
				real_vector3d along;

				/* (just off the surface, toward the sun, as far as the sky) */
				start.x = point[0] + 0.02f * t->normal[0];
				start.y = point[1] + 0.02f * t->normal[1];
				start.z = point[2] + 0.02f * t->normal[2];
				along.i = 1024.0f * direction[0];
				along.j = 1024.0f * direction[1];
				along.k = 1024.0f * direction[2];
				if (!collision_test_vector(FLAG(_collision_test_structure_bit) |
					FLAG(_collision_test_front_facing_surfaces_bit), &start, &along, NONE, &collision))
				{
					x = cosine;
				}
			}
			if (x >= LT_SUN_K_X_MOST || y >= LT_SUN_K_TEXEL_MOST)
				continue;
			if (x > 0.05f)
				lit++;
			n += 1.0;
			sx += x;
			sy += y;
			sxx += (double)x * x;
			sxy += (double)x * y;
			syy += (double)y * y;
		}
	}
	if (pages)
	{
		for (index = 0; index < page_count; index++)
			free(pages[index].rgb);
	}
	free(pages);
	free(cumulative);
	free(triangles);

	if (n < 3.0)
		why = "no lightmapped points";
	else
	{
		double vxx = n * sxx - sx * sx, vxy = n * sxy - sx * sy, vyy = n * syy - sy * sy;

		if (!(vxx > 0.0) || !(vyy > 0.0))
			why = "no spread in its light";
		else
		{
			double intercept, residual;

			slope = vxy / vxx;
			r = vxy / sqrt(vxx * vyy);
			intercept = (sy - slope * sx) / n;
			residual = syy - 2.0 * intercept * sy - 2.0 * slope * sxy + n * intercept * intercept +
				2.0 * intercept * slope * sx + slope * slope * sxx;
			error = sqrt(MAX(residual, 0.0) / (n - 2.0)) / sqrt(vxx / n);
			k = (float)(slope / (luminance * power));
			if (lit < LT_SUN_K_LIT_LEAST)
				why = "too few sunlit points";
			else if (r < LT_SUN_K_R_LEAST)
				why = "too weak a correlation";
			else if (!(slope > 0.0) || error > LT_SUN_K_ERROR_MOST * slope)
				why = "too uncertain a slope";
			else if (!(k > 0.0f) || k > LT_SUN_K_MOST)
				why = "a k out of its range";
		}
	}
	if (why)
	{
		platform_log("lt lights: sun %ld of sky %ld: the bake's strength not taken (%s: n %.0f, %ld sunlit, r %.2f, "
			"k %.3f): its power as the tag's (k 1)", light_index, sky_index, why, n, lit, r, k);
		return 1.0f;
	}
	if (k > LT_SUN_K_RESOLUTION && k < 1.0f / LT_SUN_K_RESOLUTION)
	{
		platform_log("lt lights: sun %ld of sky %ld: the level's bake shows k %.3f of its tag's power (n %.0f, %ld "
			"sunlit, r %.2f, the slope's error %.0f%%), within the method's stop of the tag's reading: the tag's "
			"(k 1)", light_index, sky_index, k, n, lit, r, 100.0 * error / slope);
		return 1.0f;
	}
	platform_log("lt lights: sun %ld of sky %ld: k %.3f, the share of its tag's power the level's bake shows (n %.0f, "
		"%ld sunlit, r %.2f, the slope's error %.0f%%)", light_index, sky_index, k, n, lit, r,
		100.0 * error / slope);
	return k;
}

float lt_sun_bake_k(long sky_index, long light_index, float const direction[3], float const color[3], float power)
{
	void const *structure_bsp = global_structure_bsp_get();
	int index;

	if (!structure_bsp)
		return 1.0f;
	/* (a BSP's own: a switch measures its suns again) */
	if (structure_bsp != lt_sun_k.structure_bsp)
	{
		lt_sun_k.structure_bsp = structure_bsp;
		lt_sun_k.count = 0;
	}
	for (index = 0; index < lt_sun_k.count; index++)
	{
		if (lt_sun_k.kept[index].sky_index == sky_index && lt_sun_k.kept[index].light_index == light_index &&
			!memcmp(lt_sun_k.kept[index].direction, direction, sizeof(lt_sun_k.kept[index].direction)) &&
			!memcmp(lt_sun_k.kept[index].color, color, sizeof(lt_sun_k.kept[index].color)) &&
			lt_sun_k.kept[index].power == power)
		{
			return lt_sun_k.kept[index].k;
		}
	}
	index = lt_sun_k.count < LT_SUN_K_KEPT ? lt_sun_k.count++ : LT_SUN_K_KEPT - 1;
	lt_sun_k.kept[index].sky_index = sky_index;
	lt_sun_k.kept[index].light_index = light_index;
	memcpy(lt_sun_k.kept[index].direction, direction, sizeof(lt_sun_k.kept[index].direction));
	memcpy(lt_sun_k.kept[index].color, color, sizeof(lt_sun_k.kept[index].color));
	lt_sun_k.kept[index].power = power;
	lt_sun_k.kept[index].k = lt_sun_k_measure(sky_index, light_index, direction, color, power);
	return lt_sun_k.kept[index].k;
}
