/*
STRUCTURE_CARD_EDGES.C

The structure's light cards whose texture coordinates reach the next picture
of their atlas, pulled back into the dark gap between them.

Bungie lit the levels' floors and walls with small additive cards: a lamp's
glowing face on a50's lobby floor, b30's and b40's wall lights, Damnation's
and Longest's panels. Each card shows one picture of an atlas (a50's
"covenant lights strip", 1024x256: a dozen lamps' faces side by side, with
little or no gap between them), and the cards' texture coordinates were set
by hand, often a texel or more past the picture's edge, onto the next one.
The filtering then draws a strip of the neighbour along the card's edge: on
a50's lobby discs, the top of the small ring below the disc's picture along
the step's lower edge (v 0.317, 1.5 texels into the ring) and the big
panel's border down the card's side (u 0.595, on its first column). The
original game draws the same strips (they are in the map's vertices); the
2001 tools gave no sign of them. It is fixed here, on by default.

A card is an island of a structure material's triangles (joined by shared
vertices) whose shader is a transparent one adding its single 2D map to the
frame (blend "add", black adds nothing), its map wrapping and its
animation constant with a whole turn, its texture coordinates' box inside
the map. Each side of the box whose
filtered edge is lit, by texels that go on past the edge, and that has a
gap within REACH texels inside it (lines across the whole box no brighter
than BLACK, two or more; or else one no brighter than DARK and LIT darker
than the edge) is moved into the gap: to its middle, at most two texels in
from the gap's outer line, or the dark line's centre. Two texels is as far
as the filter reaches at the second mip level (a texel of it two of the
first, its taps one of its texels either side), and the cards are seen at
the first two: a50's lobby disc, 75 texels across, covers about 250 pixels
from the player's eyes and 50 from the room's far side. Half a texel would
do for the first level alone, and a dark line has no room for more. The vertices past the
new side are put on it; the others keep their coordinates. A side moved can
open another's gap (a50's ring below is only clear of the panel's column),
so the sides are tried again until none moves. Moving a side to where it
already is moves nothing, so a bsp's copy kept as it loaded (or a Custom
Edition bsp's vertices kept compressed) is fixed again to the same.

Measured on every retail map (the same rule, in Python, on the maps'
vertices and atlases): a50 38 cards, d20 58, b30 52, b40 46, c40 46,
Damnation 22, a30 6, Longest 1, none elsewhere; each a lamp card on a
lights atlas, the largest move 6 texels of a 56-texel side (b40's blue
light, whose top edge took in its neighbour's corner), most 2 to 4. The
vertices are the drawing's alone (the simulation never reads a structure's
texture coordinates), so network games and the lightmaps are unchanged.
*/

/* ---------- headers */

#include "cseries.h"
#include "errors.h"
#include "math/real_math.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_lookup.h"
#include "cache/cache_files.h"
#include "rasterizer/rasterizer_geometry.h"
#include "shaders/shader_definitions.h"
#include "shaders/shader_texture_animation.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"

#include "mods.h"
#include "structure_card_edges.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* (cache_files.c) */
boolean tag_index_is_group(long tag_index, long group_tag);

/* ---------- constants */

#define STRUCTURE_CARD_BITMAP_GROUP_TAG 'bitm'

/* a side's texels, as their brightest channel (0 to 255): lit, and the gap's */
#define STRUCTURE_CARD_LIT 24
#define STRUCTURE_CARD_BLACK 4
#define STRUCTURE_CARD_DARK 32
/* how far inside a side its gap may be, in texels; how far inside the gap's
outer line the side goes at most */
#define STRUCTURE_CARD_REACH 8
#define STRUCTURE_CARD_GAP_INSET 2.0f
/* the smallest card (texels a side), and how far past the map's edges its box
may reach (a card that tiles is no atlas picture) */
#define STRUCTURE_CARD_SMALLEST 4.0f
#define STRUCTURE_CARD_MAP_SLACK 0.5f
/* the most times a card's sides are tried */
#define STRUCTURE_CARD_PASSES 4
/* the atlases kept while a bsp's materials are done, and the largest read */
#define STRUCTURE_CARD_ATLASES 4
#define STRUCTURE_CARD_LARGEST_MAP 4096
/* the shaders whose cards a bsp's log names */
#define STRUCTURE_CARD_SHADERS_NAMED 32

enum
{
	/* (shaders.c's types; rasterizer_xbox_transparent_geometry.c's add) */
	_structure_card_shader_type_transparent_generic = 5,
	_structure_card_shader_type_transparent_chicago = 6,
	_structure_card_framebuffer_blend_add = 3,
	_structure_card_first_map_2d = 0,
	/* (periodic_functions.c's constant functions; the maps' clamped flags) */
	_structure_card_function_one = 0,
	_structure_card_function_zero,
	_structure_card_generic_map_u_clamped_bit = 1,
	_structure_card_generic_map_v_clamped_bit,
	_structure_card_chicago_map_u_clamped_bit = 2,
	_structure_card_chicago_map_v_clamped_bit,
	_structure_card_bitmap_type_2d = 0,

	/* (bitmaps.c's formats, the swizzled flag) */
	_structure_card_a8 = 0,
	_structure_card_y8,
	_structure_card_ay8,
	_structure_card_a8y8,
	_structure_card_r5g6b5 = 6,
	_structure_card_a1r5g5b5 = 8,
	_structure_card_a4r4g4b4,
	_structure_card_x8r8g8b8,
	_structure_card_a8r8g8b8,
	_structure_card_dxt1 = 14,
	_structure_card_dxt3,
	_structure_card_dxt5,
	_structure_card_swizzled_bit = 3,
};

/* ---------- structures */

/* (tag_schema_render.c's shader_transparent, after the shader) */
struct structure_card_shader
{
	struct shader shader;
	byte numeric_counter_limit;
	byte flags;
	short first_map_type;
	short framebuffer_blend_function;
	byte reserved2E[0x54 - 0x2E];
	struct tag_block maps;
};

/* (its shader_transparent_generic_map and _chicago_map) */
struct structure_card_generic_map
{
	word flags;
	word pad;
	real map_u_scale, map_v_scale;
	real map_u_offset, map_v_offset;
	real map_rotation;
	real mipmap_bias;
	struct tag_reference map;
	struct shader_texture_animation map_animation;
};

struct structure_card_chicago_map
{
	word flags;
	byte reserved02[0x54 - 0x02];
	real map_u_scale, map_v_scale;
	real map_u_offset, map_v_offset;
	real map_rotation;
	real mipmap_bias;
	struct tag_reference map;
	byte reserved7C[0xA4 - 0x7C];
	struct shader_texture_animation map_animation;
};

/* (rasterizer_geometry.c's environment_vertex_compressed) */
struct structure_card_vertex
{
	real_point3d position;
	unsigned long normal, binormal, tangent;
	real_point2d texcoord;
};

typedef char structure_card_shader_maps_assert[offsetof(struct structure_card_shader, maps) == 0x54 ? 1 : -1];
typedef char structure_card_shader_blend_assert[
	offsetof(struct structure_card_shader, framebuffer_blend_function) == 0x2C ? 1 : -1];
typedef char structure_card_generic_map_assert[sizeof(struct structure_card_generic_map) == 0x64 ? 1 : -1];
typedef char structure_card_chicago_map_assert[sizeof(struct structure_card_chicago_map) == 0xDC ? 1 : -1];
typedef char structure_card_vertex_assert[sizeof(struct structure_card_vertex) == 32 ? 1 : -1];

/* a card's map: its bitmap and how a vertex's coordinates reach it */
struct structure_card_map
{
	long bitmap;
	real u_scale, v_scale, u_offset, v_offset;
};

/* an atlas's texels (its first bitmap's), as their brightest channel */
struct structure_card_atlas
{
	long bitmap;
	long width, height;
	byte *texels;
};

/* ---------- globals */

static struct
{
	struct structure_card_atlas atlases[STRUCTURE_CARD_ATLASES];
	long count;
	long next;
	/* the shaders whose cards were moved, and how many of each */
	long shaders[STRUCTURE_CARD_SHADERS_NAMED];
	long shader_cards[STRUCTURE_CARD_SHADERS_NAMED];
	long shader_count;
} structure_card_globals;

/* ---------- private code */

/* the shader's map, if it is a light card's (FALSE: not one) */
/* an animation's term (a coordinate's shift, or degrees) when it never
changes: its function one or zero and no object's function scaling it, or
no amplitude (shader_texture_animation_evaluate) */
static boolean animation_constant(
	short source,
	short function,
	real scale,
	real *value)
{
	if (scale == 0.0f || function == _structure_card_function_zero)
	{
		*value = 0.0f;
		return TRUE;
	}
	if (source != 0 || function != _structure_card_function_one)
		return FALSE;
	*value = scale;
	return TRUE;
}

static boolean card_map(
	long shader_index,
	struct structure_card_map *out)
{
	struct structure_card_shader const *shader;
	struct tag_reference const *map;
	struct shader_texture_animation const *animation;
	real rotation, u_shift, v_shift, turn;
	boolean clamped;

	if (shader_index == NONE || !tag_index_is_group(shader_index, SHADER_DEFINITION_TAG))
		return FALSE;
	shader = tag_get(SHADER_DEFINITION_TAG, shader_index);
	if (!shader ||
		(shader->shader.base.type != _structure_card_shader_type_transparent_generic &&
		shader->shader.base.type != _structure_card_shader_type_transparent_chicago) ||
		shader->framebuffer_blend_function != _structure_card_framebuffer_blend_add ||
		shader->first_map_type != _structure_card_first_map_2d ||
		shader->maps.count != 1 || !shader->maps.address)
	{
		return FALSE;
	}
	if (shader->shader.base.type == _structure_card_shader_type_transparent_generic)
	{
		struct structure_card_generic_map const *first = shader->maps.address;

		map = &first->map;
		animation = &first->map_animation;
		rotation = first->map_rotation;
		clamped = TEST_FLAG(first->flags, _structure_card_generic_map_u_clamped_bit) ||
			TEST_FLAG(first->flags, _structure_card_generic_map_v_clamped_bit);
		out->u_scale = first->map_u_scale;
		out->v_scale = first->map_v_scale;
		out->u_offset = first->map_u_offset;
		out->v_offset = first->map_v_offset;
	}
	else
	{
		struct structure_card_chicago_map const *first = shader->maps.address;

		map = &first->map;
		animation = &first->map_animation;
		rotation = first->map_rotation;
		clamped = TEST_FLAG(first->flags, _structure_card_chicago_map_u_clamped_bit) ||
			TEST_FLAG(first->flags, _structure_card_chicago_map_v_clamped_bit);
		out->u_scale = first->map_u_scale;
		out->v_scale = first->map_v_scale;
		out->u_offset = first->map_u_offset;
		out->v_offset = first->map_v_offset;
	}
	/* (shader_texture_animation_evaluate: with constant terms and the turn
	whole, a vertex's coordinates times the scale plus the offset and the
	shift. The tags' "one" functions shift by whole maps (a50's lamps: 1, 1
	and 360 degrees), which the wrapping map does not show: the offsets are
	taken less their whole maps, so that the card's box is in the map's) */
	if (map->index == NONE || !tag_index_is_group(map->index, STRUCTURE_CARD_BITMAP_GROUP_TAG) || clamped ||
		!animation_constant(animation->u_source, animation->u_function, animation->u_scale, &u_shift) ||
		!animation_constant(animation->v_source, animation->v_function, animation->v_scale, &v_shift) ||
		!animation_constant(animation->r_source, animation->r_function, animation->r_scale, &turn) ||
		fmodf(rotation + turn, 360.0f) != 0.0f || out->u_scale == 0.0f || out->v_scale == 0.0f)
	{
		return FALSE;
	}
	out->u_offset += u_shift;
	out->v_offset += v_shift;
	out->u_offset -= (real)floor(out->u_offset);
	out->v_offset -= (real)floor(out->v_offset);
	out->bitmap = map->index;

	return TRUE;
}

static unsigned long read16(
	byte const *bytes)
{
	return (unsigned long)bytes[0] | ((unsigned long)bytes[1] << 8);
}

static long brightest_565(
	unsigned long value)
{
	long red = (value >> 11) & 31, green = (value >> 5) & 63, blue = value & 31;

	return MAX(MAX((red << 3) | (red >> 2), (green << 2) | (green >> 4)), (blue << 3) | (blue >> 2));
}

static void swizzle_masks(
	long width,
	long height,
	unsigned long *x_mask,
	unsigned long *y_mask)
{
	unsigned long bit = 1, mask_bit = 1;
	boolean more = TRUE;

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

static unsigned long swizzle_spread(
	unsigned long mask,
	unsigned long value)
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

/* the bytes of a bitmap's first level (0: a format not read here) */
static long first_level_size(
	struct bitmap_data const *bitmap)
{
	long texels = (long)bitmap->width * bitmap->height;

	switch (bitmap->format)
	{
	case _structure_card_y8: case _structure_card_ay8:
		return texels;
	case _structure_card_a8y8: case _structure_card_r5g6b5: case _structure_card_a1r5g5b5:
	case _structure_card_a4r4g4b4:
		return texels * 2;
	case _structure_card_x8r8g8b8: case _structure_card_a8r8g8b8:
		return texels * 4;
	case _structure_card_dxt1:
		return ((bitmap->width + 3) / 4) * ((bitmap->height + 3) / 4) * 8;
	case _structure_card_dxt3: case _structure_card_dxt5:
		return ((bitmap->width + 3) / 4) * ((bitmap->height + 3) / 4) * 16;
	}
	return 0;
}

/* the first level's texels' brightest channels (what a card adds) */
static void texels_decode(
	struct bitmap_data const *bitmap,
	byte const *pixels,
	byte *texels)
{
	long width = bitmap->width, height = bitmap->height, x, y;
	unsigned long x_mask, y_mask;
	boolean swizzled = TEST_FLAG(bitmap->flags, _structure_card_swizzled_bit) != 0;

	if (bitmap->format >= _structure_card_dxt1)
	{
		long blocks_wide = (width + 3) / 4, block_size = bitmap->format == _structure_card_dxt1 ? 8 : 16;

		for (y = 0; y < height; y++)
		{
			for (x = 0; x < width; x++)
			{
				/* (the colour block is the last 8 bytes of a DXT3 or 5 block) */
				byte const *block = pixels + ((y / 4) * blocks_wide + x / 4) * block_size + (block_size - 8);
				unsigned long first = read16(block), second = read16(block + 2);
				unsigned long bits = (unsigned long)block[4] | ((unsigned long)block[5] << 8) |
					((unsigned long)block[6] << 16) | ((unsigned long)block[7] << 24);
				int which = (int)((bits >> (2 * ((y & 3) * 4 + (x & 3)))) & 3);
				long colors[4][3], channel, brightest = 0;

				colors[0][0] = (long)((first >> 11) & 31) * 255 / 31;
				colors[0][1] = (long)((first >> 5) & 63) * 255 / 63;
				colors[0][2] = (long)(first & 31) * 255 / 31;
				colors[1][0] = (long)((second >> 11) & 31) * 255 / 31;
				colors[1][1] = (long)((second >> 5) & 63) * 255 / 63;
				colors[1][2] = (long)(second & 31) * 255 / 31;
				for (channel = 0; channel < 3; channel++)
				{
					if (bitmap->format != _structure_card_dxt1 || first > second)
					{
						colors[2][channel] = (2 * colors[0][channel] + colors[1][channel]) / 3;
						colors[3][channel] = (colors[0][channel] + 2 * colors[1][channel]) / 3;
					}
					else
					{
						colors[2][channel] = (colors[0][channel] + colors[1][channel]) / 2;
						colors[3][channel] = 0;
					}
					brightest = MAX(brightest, colors[which][channel]);
				}
				texels[y * width + x] = (byte)brightest;
			}
		}
		return;
	}
	swizzle_masks(width, height, &x_mask, &y_mask);
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			long at = swizzled ? (long)(swizzle_spread(x_mask, (unsigned long)x) |
				swizzle_spread(y_mask, (unsigned long)y)) : y * width + x;
			long brightest;

			switch (bitmap->format)
			{
			case _structure_card_y8: case _structure_card_ay8:
				brightest = pixels[at];
				break;
			case _structure_card_a8y8:
				brightest = pixels[at * 2];
				break;
			case _structure_card_r5g6b5:
				brightest = brightest_565(read16(pixels + at * 2));
				break;
			case _structure_card_a1r5g5b5:
			{
				unsigned long texel = read16(pixels + at * 2);

				brightest = (long)MAX(MAX((texel >> 10) & 31, (texel >> 5) & 31), texel & 31) * 255 / 31;
				break;
			}
			case _structure_card_a4r4g4b4:
			{
				unsigned long texel = read16(pixels + at * 2);

				brightest = (long)MAX(MAX((texel >> 8) & 15, (texel >> 4) & 15), texel & 15) * 17;
				break;
			}
			default:
				brightest = MAX(MAX(pixels[at * 4], pixels[at * 4 + 1]), pixels[at * 4 + 2]);
				break;
			}
			texels[y * width + x] = (byte)brightest;
		}
	}
}

/* the atlas of a bitmap, read from the map once for the bsp (NULL: it cannot
be read, or a mod's bitmap is drawn for it, whose edges are its own) */
static struct structure_card_atlas const *atlas_get(
	long bitmap_index)
{
	struct structure_card_atlas *atlas;
	struct bitmap_data *bitmap;
	long index, size;
	byte *pixels;
	boolean done = FALSE;

	for (index = 0; index < structure_card_globals.count; index++)
	{
		if (structure_card_globals.atlases[index].bitmap == bitmap_index)
			return structure_card_globals.atlases[index].texels ? &structure_card_globals.atlases[index] : NULL;
	}
	if (structure_card_globals.count < STRUCTURE_CARD_ATLASES)
	{
		atlas = &structure_card_globals.atlases[structure_card_globals.count++];
	}
	else
	{
		atlas = &structure_card_globals.atlases[structure_card_globals.next];
		structure_card_globals.next = (structure_card_globals.next + 1) % STRUCTURE_CARD_ATLASES;
		free(atlas->texels);
	}
	atlas->bitmap = bitmap_index;
	atlas->width = atlas->height = 0;
	atlas->texels = NULL;

	bitmap = bitmap_group_try_and_get_bitmap(bitmap_index, 0);
	if (!bitmap || bitmap->type != _structure_card_bitmap_type_2d || bitmap->width <= 0 || bitmap->height <= 0 ||
		bitmap->width > STRUCTURE_CARD_LARGEST_MAP || bitmap->height > STRUCTURE_CARD_LARGEST_MAP ||
		bitmap->pixels_offset < 0 || mod_bitmaps_drawn(bitmap))
	{
		return NULL;
	}
	size = first_level_size(bitmap);
	if (!size || bitmap->pixels_size < size)
		return NULL;
	/* (room for whole sectors: a read rounds its size up to them,
	cache_file_read) */
	pixels = malloc(((size_t)bitmap->pixels_size + 0x1FF) & ~(size_t)0x1FF);
	atlas->texels = malloc((size_t)bitmap->width * bitmap->height);
	if (!pixels || !atlas->texels)
	{
		free(pixels);
		free(atlas->texels);
		atlas->texels = NULL;
		return NULL;
	}
	/* (as the texture cache reads it) */
	cache_file_read(bitmap->tag_index, bitmap->pixels_offset, bitmap->pixels_size, pixels, &done, TRUE);
	while (!done)
		cache_file_read_wait();
	if (done != TRUE)
	{
		free(pixels);
		free(atlas->texels);
		atlas->texels = NULL;
		return NULL;
	}
	texels_decode(bitmap, pixels, atlas->texels);
	free(pixels);
	atlas->width = bitmap->width;
	atlas->height = bitmap->height;

	return atlas;
}

/* a texel, the atlas wrapping as the draw does (axis 0: line is x, across y;
1: line is y, across x) */
static long texel(
	struct structure_card_atlas const *atlas,
	int axis,
	long line,
	long across)
{
	long x = axis ? across : line, y = axis ? line : across;

	x %= atlas->width;
	y %= atlas->height;
	if (x < 0)
		x += atlas->width;
	if (y < 0)
		y += atlas->height;
	return atlas->texels[y * atlas->width + x];
}

/* a line's brightest texel over the box's other axis */
static long line_brightest(
	struct structure_card_atlas const *atlas,
	int axis,
	long line,
	real across0,
	real across1)
{
	long across, last = (long)ceil(across1), brightest = 0;

	for (across = (long)floor(across0); across < last; across++)
		brightest = MAX(brightest, texel(atlas, axis, line, across));
	return brightest;
}

/* the brightest the filtered edge at coordinate is, over the box's other axis */
static real edge_brightest(
	struct structure_card_atlas const *atlas,
	int axis,
	real coordinate,
	real across0,
	real across1)
{
	long line = (long)floor(coordinate - 0.5f), across, last = (long)ceil(across1);
	real weight = coordinate - 0.5f - (real)line, brightest = 0.0f;

	for (across = (long)floor(across0); across < last; across++)
	{
		real value = (1.0f - weight) * (real)texel(atlas, axis, line, across) +
			weight * (real)texel(atlas, axis, line + 1, across);

		brightest = MAX(brightest, value);
	}
	return brightest;
}

/* where a side of the box [low, high] (along axis; [across0, across1] the
other) goes: into the gap inside it, when its edge shows the next picture;
else where it is. high: the high side, else the low */
static real side_moved(
	struct structure_card_atlas const *atlas,
	int axis,
	boolean high,
	real low,
	real high_edge,
	real across0,
	real across1)
{
	real edge = high ? high_edge : low, middle = (low + high_edge) / 2.0f, target;
	long step = high ? -1 : 1;
	/* (the edge's inner tap: the first line inside it) */
	long first = high ? (long)floor(edge - 0.5f) : (long)floor(edge - 0.5f) + 1;
	long line, outer = NONE, inner = NONE, darkest_line = NONE, darkest = 256, n;
	real lit = edge_brightest(atlas, axis, edge, across0, across1);

	/* (its edge lit, by texels that go on past it) */
	if (lit < STRUCTURE_CARD_LIT ||
		MAX(line_brightest(atlas, axis, first - step, across0, across1),
		line_brightest(atlas, axis, first - 2 * step, across0, across1)) < STRUCTURE_CARD_LIT)
	{
		return edge;
	}
	for (n = 0, line = first; n < STRUCTURE_CARD_REACH; n++, line += step)
	{
		long brightest;

		/* (no further than the box's middle) */
		if (high ? (real)line <= middle : (real)(line + 1) >= middle)
			break;
		brightest = line_brightest(atlas, axis, line, across0, across1);
		if (brightest <= STRUCTURE_CARD_BLACK)
		{
			if (outer == NONE)
				outer = line;
			inner = line;
		}
		else if (outer != NONE)
		{
			if (inner != outer)
				break;
			outer = inner = NONE;
		}
		if (brightest < darkest)
		{
			darkest = brightest;
			darkest_line = line;
		}
	}
	if (outer != NONE && inner != outer)
	{
		/* (the gap's middle, at most STRUCTURE_CARD_GAP_INSET inside it) */
		target = (real)(MIN(outer, inner) + MAX(outer, inner) + 1) / 2.0f;
		target = high ? MAX(target, (real)outer + 0.5f - STRUCTURE_CARD_GAP_INSET) :
			MIN(target, (real)outer + 0.5f + STRUCTURE_CARD_GAP_INSET);
	}
	else if (darkest_line != NONE && darkest <= STRUCTURE_CARD_DARK && lit >= (real)(darkest + STRUCTURE_CARD_LIT))
	{
		target = (real)darkest_line + 0.5f;
	}
	else
	{
		return edge;
	}
	/* (a side already there stays) */
	return high ? (target < edge - 0.25f ? target : edge) : (target > edge + 0.25f ? target : edge);
}

/* (qsort: the card's vertices by their island) */
static int island_order(
	void const *a,
	void const *b)
{
	long const *left = a, *right = b;

	return left[0] != right[0] ? (left[0] < right[0] ? -1 : 1) : (left[1] < right[1] ? -1 : left[1] > right[1]);
}

static long island_root(
	long *parents,
	long vertex)
{
	while (parents[vertex] != vertex)
	{
		parents[vertex] = parents[parents[vertex]];
		vertex = parents[vertex];
	}
	return vertex;
}

/* one card's vertices (count of them, their indices) put inside its box's
sides moved; TRUE if any was */
static boolean card_fix(
	struct structure_card_atlas const *atlas,
	struct structure_card_map const *map,
	byte *vertices,
	long const *members,
	long count)
{
	real box[2][2], moved[2][2];
	long index, pass;
	int axis;
	boolean changed = FALSE;

	/* (the box in texels: the coordinates times the scale plus the offset) */
	for (index = 0; index < count; index++)
	{
		struct structure_card_vertex vertex;
		real x, y;

		memcpy(&vertex, vertices + members[index] * sizeof(vertex), sizeof(vertex));
		x = (vertex.texcoord.x * map->u_scale + map->u_offset) * (real)atlas->width;
		y = (vertex.texcoord.y * map->v_scale + map->v_offset) * (real)atlas->height;
		if (!index)
		{
			box[0][0] = box[0][1] = x;
			box[1][0] = box[1][1] = y;
		}
		box[0][0] = MIN(box[0][0], x);
		box[0][1] = MAX(box[0][1], x);
		box[1][0] = MIN(box[1][0], y);
		box[1][1] = MAX(box[1][1], y);
	}
	if (!(box[0][1] - box[0][0] >= STRUCTURE_CARD_SMALLEST) || !(box[1][1] - box[1][0] >= STRUCTURE_CARD_SMALLEST) ||
		box[0][0] < -STRUCTURE_CARD_MAP_SLACK || box[0][1] > (real)atlas->width + STRUCTURE_CARD_MAP_SLACK ||
		box[1][0] < -STRUCTURE_CARD_MAP_SLACK || box[1][1] > (real)atlas->height + STRUCTURE_CARD_MAP_SLACK)
	{
		return FALSE;
	}
	memcpy(moved, box, sizeof(moved));
	for (pass = 0; pass < STRUCTURE_CARD_PASSES; pass++)
	{
		boolean moved_one = FALSE;
		int side;

		for (axis = 0; axis < 2 && !moved_one; axis++)
		{
			for (side = 1; side >= 0 && !moved_one; side--)
			{
				real to = side_moved(atlas, axis, side == 1, moved[axis][0], moved[axis][1],
					moved[!axis][0], moved[!axis][1]);

				if (to != moved[axis][side])
				{
					moved[axis][side] = to;
					moved_one = TRUE;
				}
			}
		}
		if (!moved_one)
			break;
	}
	for (index = 0; index < count; index++)
	{
		struct structure_card_vertex vertex;
		real x, y;
		boolean vertex_moved = FALSE;

		memcpy(&vertex, vertices + members[index] * sizeof(vertex), sizeof(vertex));
		x = (vertex.texcoord.x * map->u_scale + map->u_offset) * (real)atlas->width;
		y = (vertex.texcoord.y * map->v_scale + map->v_offset) * (real)atlas->height;
		if (x < moved[0][0] || x > moved[0][1])
		{
			x = PIN(x, moved[0][0], moved[0][1]);
			vertex.texcoord.x = (x / (real)atlas->width - map->u_offset) / map->u_scale;
			vertex_moved = TRUE;
		}
		if (y < moved[1][0] || y > moved[1][1])
		{
			y = PIN(y, moved[1][0], moved[1][1]);
			vertex.texcoord.y = (y / (real)atlas->height - map->v_offset) / map->v_scale;
			vertex_moved = TRUE;
		}
		if (vertex_moved)
		{
			memcpy(vertices + members[index] * sizeof(vertex), &vertex, sizeof(vertex));
			changed = TRUE;
		}
	}

	return changed;
}

/* ---------- public code */

long structure_card_edges_material(
	struct structure_bsp const *structure_bsp,
	struct structure_material *material)
{
	struct structure_card_map map;
	struct structure_card_atlas const *atlas;
	struct structure_surface const *surfaces;
	byte *vertices = material->compressed_vertex_data.address;
	long vertex_count = material->vertices.count;
	long *parents, *order, used = 0, index, start, cards = 0;

	if (!vertices || vertex_count <= 0 || material->surface_count <= 0 || material->first_surface_index < 0 ||
		material->first_surface_index > structure_bsp->surfaces.count - material->surface_count ||
		material->compressed_vertex_data.size < vertex_count * (long)sizeof(struct structure_card_vertex) ||
		!structure_bsp->surfaces.address || !card_map(material->shader.index, &map))
	{
		return 0;
	}
	atlas = atlas_get(map.bitmap);
	if (!atlas)
		return 0;
	surfaces = (struct structure_surface const *)structure_bsp->surfaces.address + material->first_surface_index;
	parents = malloc(sizeof(long) * (size_t)vertex_count);
	order = malloc(sizeof(long) * 2 * (size_t)vertex_count);
	if (!parents || !order)
	{
		free(parents);
		free(order);
		return 0;
	}
	/* (its islands: the vertices joined by its surfaces; -1 one no surface
	names) */
	for (index = 0; index < vertex_count; index++)
		parents[index] = -1;
	for (index = 0; index < material->surface_count; index++)
	{
		word const *corners = surfaces[index].vertex_indices;
		int corner;

		if (corners[0] >= vertex_count || corners[1] >= vertex_count || corners[2] >= vertex_count)
			continue;
		for (corner = 0; corner < 3; corner++)
		{
			if (parents[corners[corner]] < 0)
				parents[corners[corner]] = corners[corner];
		}
		for (corner = 1; corner < 3; corner++)
		{
			long a = island_root(parents, corners[0]), b = island_root(parents, corners[corner]);

			if (a != b)
				parents[a] = b;
		}
	}
	for (index = 0; index < vertex_count; index++)
	{
		if (parents[index] >= 0)
		{
			order[2 * used] = island_root(parents, index);
			order[2 * used + 1] = index;
			used++;
		}
	}
	qsort(order, (size_t)used, 2 * sizeof(long), island_order);
	/* (each island's vertices, in parents' room: no longer needed) */
	for (start = 0; start < used; )
	{
		long end = start;

		while (end < used && order[2 * end] == order[2 * start])
		{
			parents[end - start] = order[2 * end + 1];
			end++;
		}
		if (card_fix(atlas, &map, vertices, parents, end - start))
			cards++;
		start = end;
	}
	free(parents);
	free(order);
	if (cards)
	{
		for (index = 0; index < structure_card_globals.shader_count &&
			structure_card_globals.shaders[index] != material->shader.index; index++)
			;
		if (index < structure_card_globals.shader_count)
		{
			structure_card_globals.shader_cards[index] += cards;
		}
		else if (index < STRUCTURE_CARD_SHADERS_NAMED)
		{
			structure_card_globals.shaders[index] = material->shader.index;
			structure_card_globals.shader_cards[index] = cards;
			structure_card_globals.shader_count++;
		}
	}

	return cards;
}

void structure_card_edges_done(
	void)
{
	long index;

	/* (debug.txt: which cards were moved, to check that each is a lamp's or a
	decal's card on an atlas) */
	for (index = 0; index < structure_card_globals.shader_count; index++)
	{
		error(_error_silent, "structure: %ld light cards of %s kept off their atlas's next picture",
			structure_card_globals.shader_cards[index], tag_get_name(structure_card_globals.shaders[index]));
	}
	for (index = 0; index < structure_card_globals.count; index++)
		free(structure_card_globals.atlases[index].texels);
	csmemset(&structure_card_globals, 0, sizeof(structure_card_globals));

	return;
}

void structure_card_edges_fix(
	struct structure_bsp *structure_bsp)
{
	long lightmap_index;

	if (!structure_bsp || !structure_bsp->lightmaps.address)
		return;
	for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
	{
		struct structure_lightmap *lightmap = TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, lightmap_index,
			struct structure_lightmap);
		long material_index;

		if (!lightmap->materials.address)
			continue;
		for (material_index = 0; material_index < lightmap->materials.count; material_index++)
		{
			structure_card_edges_material(structure_bsp,
				TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_index, struct structure_material));
		}
	}
	structure_card_edges_done();

	return;
}
