/*
MOD_BITMAPS.C

The bitmaps of mods (mods.c): each of a map's bitmap tags that a mod has a
tag file of (tags\...\name.bitmap) is drawn from that file instead of the
map, its textures, sprites and HUD pictures, and mods_reload reads them
again.

A tag file is Halo PC's (big-endian, version 7): the bitmap, then its
compressed color plate, its processed pixel data, its sequences, each
sequence's sprites, and its bitmaps, as the Halo Editing Kit's tool and
Invader write them (bitmap_group.c's fields). All but the pixels is read
when the map loads, and checked: every count and offset against the file,
which must end where its bitmaps do, every bitmap as the texture cache can
draw it from pixels laid out as Halo PC's are (the Custom Edition maps'
check, custom_edition_bitmap_drawable), and every sequence's and sprite's
bitmap among its bitmaps. A non-power-of-two 2D bitmap is drawn linear, as
a Custom Edition map's is. A file is also left out if what the map's other
tags ask of the bitmap it replaces is not there: as many bitmaps of the same
types, as many sequences, and each with as many sprites (a mod's bitmap is
the map's redrawn, larger or not).

A lightmap (its usage the light map's, which the lightmaps tool gives the
BSP's bitmap and no other) is tied page for page to the BSP's lightmaps,
each of which names its page by index and lays its surfaces' corners out in
it: one baked for another layout (another build of the level, Halo PC's)
lights the level wrongly. So a mod's lightmap waits, the map's drawn, until
the BSP it lights is read (as the map loads, scenario_structure_bsps_read_ahead,
or as it is switched to: mod_bitmaps_structure_bsp_read), and is then taken
or left out, once, by one of two checks (mod_lightmaps.c):
- with a layout file beside it (<name>.lightmap_layout, of the same mod),
  the fingerprint it holds must be the BSP's layout's;
- with none, it must have the map's pages, each the map's at one scale, and
  each page's picture the map's (its luminance correlated with the map's).
The game's log has a line for each, saying which check took it or left it
out, and why, with the BSP's fingerprint.

The HUD draws a bitmap at its own size (hud_draw.c), so a bitmap a redraw
made larger, every one of its sprites (or, with none, its bitmaps) by the
same ratio, has each HUD placement that draws it
(custom_edition_hud_placements_walk) scaled by the inverse: the HUD keeps
its size, sharper. A bitmap the HUD draws that is not the map's redrawn so
(its sprites made to other sizes: Halo PC's HUD is not the Xbox's) is left
out, and the map's drawn. The HUD's digits are drawn as the digits tag
says, whose bitmap's half HUD scale flag halves their size
(hud_draw_numbers): a mod's digits twice the map's size get it, of the
map's size lose it, and of any other are left out. Menus draw their bitmaps
in their widgets' bounds, whatever their size.

What the map sizes by a bitmap's texels (a particle's or sprite's
scale, runtime_oo_width; a decal's, runtime_maximum_sprite_extent; a
detail object's size; the environment's detail maps' rescaling) is
told the map's size of a mod's bitmap (mod_bitmaps_size_scale: the
HUD's ratio), so it draws at the map's size, sharper.

A bitmap's pixels are read from the file as the texture cache loads them
(mod_bitmaps_read, xbox_texture_cache.c), into its cache block, and laid out
as the hardware wants them as a Custom Edition map's are
(rasterizer_xbox_bitmap_rebuild_hardware_format); the renderer is told
which keep their channels where Halo PC does (multipurpose maps and HUD
meters: custom_edition_bitmaps.c), unless the mod's mod.toml says its keep
them where the Xbox does (channel_order = "xbox": bitmaps taken from an Xbox
map). A bitmap whose pixels are more than a quarter of the texture cache is
left out: it could not be drawn with what the map draws around it. A bitmap is drawn, not simulated: nothing a network
game's machines agree on reads one.

The built-in HD effects (display.hd_effects: port/linux/src/hd_effects.h)
are bitmap tag files too, made once from the player's maps and kept in the
data folder's hd_effects: each is played over its map's bitmap here as a
mod's is, under every mod (a mod's file for the same bitmap is drawn
instead), with mods off too, and only where the map's bitmap's pixels are
the stock ones it was made from (their CRC-32: a map's own or modded bitmap
is left as it is). They are not the mods': they are left out of the mods'
counts, and the texture cache takes the map's size plus their extra bytes,
not a mods' map's (xbox_texture_cache.c, mod_bitmaps_builtin_extra_bytes).

The map's bitmap tag takes the file's values in place, so everything that
holds the tag keeps holding it, and its own come back when the file goes.
When a reload changes any, the texture cache lets go of every texture first;
a bitmap made is kept until the map goes, as anything may still hold it.
*/

/* ---------- headers */

#include "cseries.h"
#include "errors.h"
#include "bitmaps/bitmaps.h"
#include "bitmaps/bitmap_group.h"
#include "cache/cache_files.h"
#include "cache/texture_cache.h"
#include "interface/hud_definitions.h"
#include "interface/unit_hud_interface_definition.h"
#include "main/console.h"
#include "rasterizer/rasterizer_swizzle.h"
#include "scenario/scenario.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"
#include "../src/port_mods.h" /* port: port/linux/src/port_mods.c */
#include "cache_file_formats.h"
#include "custom_edition_cache.h"
#include "mods.h"
#include "memory/zlib/zlib.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

/* the platform layer's (port/linux/src) */
void halo_custom_edition_texels_channels(void const *texels, unsigned char channel_order);

/* the game's (port) */
char *tag_get_name(long tag_index);
/* the host consumes queued draws before their textures change (mods.c) */
void xgpu_backend_consume(void);

/* ---------- constants */

/* a bitmap tag's file: tags\<its name>.bitmap; a lightmap's layout file,
beside it: tags\<its name>.lightmap_layout (mod_lightmaps.c) */
#define TAG_FILE_EXTENSION ".bitmap"
#define LAYOUT_FILE_EXTENSION ".lightmap_layout"
/* (the most a layout file is read of: a fingerprint, and a line or two of
what it is) */
#define MAXIMUM_LAYOUT_FILE_SIZE 4096
/* (bitmap_group.c's bitmap_group) */
#define BITMAP_TAG_VERSION 7

/* the sizes of a tag file's bitmap, sequence, sprite and bitmap data
(bitmap_group.h's structures, as the file has them) */
#define BITMAP_GROUP_SIZE 0x6C
#define SEQUENCE_SIZE 0x40
#define SPRITE_SIZE 0x20
#define BITMAP_DATA_SIZE 0x30

/* the tool's limits (bitmap_group.c's blocks) */
#define MAXIMUM_SEQUENCES 256
#define MAXIMUM_SPRITES_PER_SEQUENCE 64
#define MAXIMUM_BITMAPS 2048
/* the device's (d3d8_gl.c, D3DDevice_GetDeviceCaps) */
#define MAXIMUM_BITMAP_SIZE 4096
#define MAXIMUM_VOLUME_BITMAP_SIZE 512
/* the most of the texture cache one bitmap's pixels may take: a quarter of
what the cache holds for a map that plays mods' bitmaps */
#define MAXIMUM_BITMAP_PIXELS_SIZE texture_cache_mod_bitmap_size_limit()

/* bitmaps.c's bitmap types and flags, and bitmap_group.c's group types */
enum
{
	_bitmap_type_2d,
	_bitmap_type_3d,
	_bitmap_type_cube_map,
	NUMBER_OF_BITMAP_TYPES,
};

enum
{
	_bitmap_format_dxt1 = 14,
	_bitmap_format_dxt5 = 16,
	NUMBER_OF_BITMAP_FORMATS = 18,
};

enum
{
	_bitmap_has_power_of_two_dimensions_bit,
	_bitmap_compressed_bit,
	_bitmap_palettized_bit,
	_bitmap_swizzled_bit,
	_bitmap_linear_bit,
	_bitmap_v16u16_bit,
	_bitmap_allocated_bit,
	_bitmap_cached_bit,
};

enum
{
	_bitmap_group_type_sprites = 3,
	NUMBER_OF_BITMAP_GROUP_TYPES = 5,

	/* (hud_draw.c's) */
	_bitmap_group_half_hud_scale_bit = 4,
};

/* bitmap_group.c's usages: a lightmap's (the lightmaps tool's bitmap of the
BSP, and none other's) */
enum
{
	_bitmap_usage_light_map = 4,
};

/* the HUD's digits' tag (hud_draw.c): their bitmap first */
#define HUD_NUMBER_GROUP_TAG 'hud#'

typedef char verify_bitmap_group_size[sizeof(struct bitmap_group) == BITMAP_GROUP_SIZE ? 1 : -1];
typedef char verify_bitmap_group_sequence_size[sizeof(struct bitmap_group_sequence) == SEQUENCE_SIZE ? 1 : -1];
typedef char verify_bitmap_group_sprite_size[sizeof(struct bitmap_group_sprite) == SPRITE_SIZE ? 1 : -1];
typedef char verify_bitmap_data_size[sizeof(struct bitmap_data) == BITMAP_DATA_SIZE ? 1 : -1];

/* ---------- structures */

/* a bitmap tag file read, and what it makes */
struct mod_bitmap
{
	struct mod_bitmap *next;
	long tag_index;
	/* the file (its index in the mods' files of the last time they were
	found; NONE: a built-in HD effect's), and its path, size and
	modification time, to tell whether it changed */
	long file;
	char *path;
	/* a built-in HD effect (hd_effects.h), not a mod's; and whether its
	channels are where the Xbox has them (a mod's mod.toml says) */
	boolean builtin;
	boolean xbox_channels;
	unsigned long file_size;
	unsigned long stamp[2];
	/* where its processed pixel data is in the file, and how much there is */
	unsigned long pixel_data_offset;
	unsigned long pixel_data_size;
	/* the definition it makes, and its sequences, sprites and bitmaps */
	struct bitmap_group group;
	struct bitmap_group_sequence *sequences;
	struct bitmap_group_sprite *sprites;
	struct bitmap_data *bitmaps;
	unsigned long kept_bytes;
	/* the map's size of what it draws to its own, the same for every
	sprite or bitmap, by which the HUD's placements that draw it are scaled
	(1: as they are; 0: not the same, which the HUD cannot draw) */
	real hud_scale;
	/* the HUD's digits, drawn as the digits tag says (not scaled) */
	boolean digits;
	/* a lightmap: waiting for the BSP it lights to be read (the map's is
	drawn meanwhile), or taken; whether an update found it again (one not
	found goes); and its layout file (NONE: none) as it was when read */
	boolean lightmap;
	boolean waiting;
	boolean seen;
	long layout_file;
	unsigned long layout_size;
	unsigned long layout_stamp[2];
};

/* a HUD placement's scale before it was scaled for a mod's bitmap */
struct hud_placement_scale
{
	real *scale;
	real original[2];
};

/* a bitmap of the map drawn from a file: the map's own definition, given
back when it goes */
struct mod_bitmap_override
{
	struct mod_bitmap *bitmap;
	struct bitmap_group map_group;
};

static struct
{
	/* by the map's tag, its override (none: the map's own) */
	struct mod_bitmap_override *overrides;
	long override_count;
	/* every bitmap made while the map is loaded */
	struct mod_bitmap *bitmaps;
	/* the HUD placements scaled for them, with their scales before */
	struct hud_placement_scale *scales;
	long scale_count;
	long scale_capacity;
	/* whether the channel orders of the mods' bitmaps were found
	(custom_edition_loaded_reordered_bitmaps_find), and a pixel read that
	failed was said */
	boolean orders_found;
	boolean read_failure_reported;
	/* the built-in HD effects played, and the bytes their pixels take more
	than the map's (bitmaps_played_count) */
	long builtin_count;
	unsigned long builtin_extra_bytes;
	/* the map's structure bsps read, each one's lightmap bitmap and the
	fingerprint of its lightmaps' layout */
	struct
	{
		boolean read;
		long lightmap_tag_index;
		unsigned long long fingerprint;
	} bsps[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
} mod_bitmaps_globals;

/* ---------- private code */

static void mod_bitmap_free(
	struct mod_bitmap *bitmap)
{
	/* (the game's free, debug_free, does not take NULL) */
	if (bitmap->path)
		free(bitmap->path);
	if (bitmap->sequences)
		free(bitmap->sequences);
	if (bitmap->sprites)
		free(bitmap->sprites);
	if (bitmap->bitmaps)
		free(bitmap->bitmaps);
	free(bitmap);

	return;
}

static boolean power_of_two(
	long value)
{
	return value > 0 && !(value & (value - 1));
}

static short floor_log2_of(
	long value)
{
	short log = 0;

	while (value > 1)
	{
		value >>= 1;
		log++;
	}

	return log;
}

/* whether a format is one bitmaps.c has (not one of the unused) */
static boolean format_known(
	short format)
{
	switch (format)
	{
	case 4: case 5: case 7: case 12: case 13:
		return FALSE;
	default:
		return format >= 0 && format < NUMBER_OF_BITMAP_FORMATS;
	}
}

/* Makes the bitmap read from `bytes` (a file's bitmap data, its pixels at
`pixels_offset` in a processed pixel data of `pixel_data_size` bytes) one
the texture cache can draw, as the tag `tag_index`'s; FALSE with *reason
saying why it cannot be. */
static boolean bitmap_data_read(
	struct bitmap_data *bitmap,
	byte const *bytes,
	long tag_index,
	unsigned long pixel_data_size,
	char const **reason)
{
	boolean compressed;
	short maximum_size;
	unsigned long end;

	memset(bitmap, 0, sizeof(*bitmap));
	bitmap->signature = mods_read_be32(bytes + offsetof(struct bitmap_data, signature));
	bitmap->width = mods_read_short(bytes + offsetof(struct bitmap_data, width));
	bitmap->height = mods_read_short(bytes + offsetof(struct bitmap_data, height));
	bitmap->depth = mods_read_short(bytes + offsetof(struct bitmap_data, depth));
	bitmap->type = mods_read_short(bytes + offsetof(struct bitmap_data, type));
	bitmap->format = mods_read_short(bytes + offsetof(struct bitmap_data, format));
	bitmap->flags = (unsigned short)mods_read_be16(bytes + offsetof(struct bitmap_data, flags));
	bitmap->registration_point.x = mods_read_short(bytes + offsetof(struct bitmap_data, registration_point));
	bitmap->registration_point.y = mods_read_short(bytes + offsetof(struct bitmap_data, registration_point) + 2);
	bitmap->mipmap_count = mods_read_short(bytes + offsetof(struct bitmap_data, mipmap_count));
	bitmap->pixels_offset = (long)mods_read_be32(bytes + offsetof(struct bitmap_data, pixels_offset));

	*reason = "a bitmap is of a type, format or size this build does not draw";
	maximum_size = bitmap->type == _bitmap_type_3d ? MAXIMUM_VOLUME_BITMAP_SIZE : MAXIMUM_BITMAP_SIZE;
	if (bitmap->signature != BITMAP_GROUP_TAG ||
		bitmap->type < 0 || bitmap->type >= NUMBER_OF_BITMAP_TYPES || !format_known(bitmap->format) ||
		bitmap->width < 1 || bitmap->width > maximum_size ||
		bitmap->height < 1 || bitmap->height > maximum_size ||
		bitmap->depth < 1 || bitmap->depth > (bitmap->type == _bitmap_type_3d ? maximum_size : 1) ||
		bitmap->mipmap_count < 0 ||
		bitmap->mipmap_count > floor_log2_of(MAX(bitmap->width, MAX(bitmap->height, bitmap->depth))))
	{
		return FALSE;
	}
	/* (what the tool says of it, the game's flags; of the rest, a map's
	build marks it cached) */
	compressed = bitmap->format >= _bitmap_format_dxt1 && bitmap->format <= _bitmap_format_dxt5;
	bitmap->flags &= FLAG(_bitmap_has_power_of_two_dimensions_bit) | FLAG(_bitmap_palettized_bit) |
		FLAG(_bitmap_linear_bit) | FLAG(_bitmap_v16u16_bit);
	SET_FLAG(bitmap->flags, _bitmap_compressed_bit, compressed);
	SET_FLAG(bitmap->flags, _bitmap_has_power_of_two_dimensions_bit,
		power_of_two(bitmap->width) && power_of_two(bitmap->height) && power_of_two(bitmap->depth));
	/* Halo PC draws a 2D bitmap of any size, this build swizzles all but
	linear ones: an uncompressed one that has not got power-of-two sides
	is drawn linear, as a Custom Edition map's is (cache_file_formats.c,
	bitmap_npot_make_linear) */
	if (bitmap->type == _bitmap_type_2d && !compressed &&
		!TEST_FLAG(bitmap->flags, _bitmap_has_power_of_two_dimensions_bit))
	{
		SET_FLAG(bitmap->flags, _bitmap_linear_bit, TRUE);
	}
	if (!bitmap_verify(bitmap, FALSE))
	{
		return FALSE;
	}
	bitmap->pixels_size = bitmap_get_pixel_data_size(bitmap);
	if (!custom_edition_bitmap_drawable(bitmap))
	{
		return FALSE;
	}
	*reason = "a bitmap's pixels are not in the file";
	if (bitmap->pixels_offset < 0 ||
		!mods_in_file((unsigned long)bitmap->pixels_offset, (unsigned long)bitmap->pixels_size, pixel_data_size))
	{
		return FALSE;
	}
	*reason = "a bitmap is larger than the texture cache can draw among others";
	/* (what the texture cache takes for it: the larger of its sizes) */
	end = (unsigned long)rasterizer_xbox_bitmap_get_pixel_data_size(bitmap);
	if (MAX(end, (unsigned long)bitmap->pixels_size) > MAXIMUM_BITMAP_PIXELS_SIZE)
	{
		return FALSE;
	}
	SET_FLAG(bitmap->flags, _bitmap_cached_bit, TRUE);
	bitmap->tag_index = tag_index;
	bitmap->cache_block_index = NONE;
	bitmap->hardware_format = NULL;
	bitmap->base_address = NULL;

	return TRUE;
}

static real difference(
	real first,
	real second)
{
	return first > second ? first - second : second - first;
}

/* the ratio of the size of the map's bitmaps, `map_group`'s, to the bitmap
read's, `bitmap`'s, the same for each of the map's (1 with none); or 0 if it
is not the same, with *differing_page (if not NULL) the first that is not at
the first's */
static real bitmaps_scale_find(
	struct bitmap_group const *map_group,
	struct mod_bitmap const *bitmap,
	long *differing_page)
{
	real scale = 0.f;
	long index;

	for (index = 0; index < map_group->bitmaps.count; index++)
	{
		struct bitmap_data const *map_bitmap = TAG_BLOCK_GET_ELEMENT(&map_group->bitmaps, index, struct bitmap_data);
		struct bitmap_data const *mod_bitmap = &bitmap->bitmaps[index];

		if (!scale)
		{
			scale = (real)map_bitmap->width / (real)mod_bitmap->width;
		}
		if ((real)map_bitmap->width != (real)mod_bitmap->width * scale ||
			(real)map_bitmap->height != (real)mod_bitmap->height * scale)
		{
			if (differing_page)
				*differing_page = index;
			return 0.f;
		}
	}

	return scale ? scale : 1.f;
}

/* the ratio of the size the map's bitmap `map_group` draws a sprite at to
the size the bitmap read, `bitmap`, draws it (both of the same sequences and
sprites: a sheet the tool made again lays them out anew), or of their
bitmaps, the same for all of them; 0 if it is not the same */
static real hud_scale_find(
	struct bitmap_group const *map_group,
	struct mod_bitmap const *bitmap)
{
	real scale = 0.f;
	boolean sprites = FALSE;
	long sequence_index;
	long index;

	for (sequence_index = 0; sequence_index < map_group->sequences.count; sequence_index++)
	{
		struct bitmap_group_sequence const *map_sequence =
			TAG_BLOCK_GET_ELEMENT(&map_group->sequences, sequence_index, struct bitmap_group_sequence);
		struct bitmap_group_sequence const *sequence = &bitmap->sequences[sequence_index];

		for (index = 0; index < map_sequence->sprites.count; index++)
		{
			struct bitmap_group_sprite const *map_sprite =
				TAG_BLOCK_GET_ELEMENT(&map_sequence->sprites, index, struct bitmap_group_sprite);
			struct bitmap_group_sprite const *sprite = (struct bitmap_group_sprite const *)sequence->sprites.address + index;
			struct bitmap_data const *sprite_bitmap = &bitmap->bitmaps[sprite->bitmap_index];
			struct bitmap_data const *map_bitmap =
				TAG_BLOCK_GET_ELEMENT(&map_group->bitmaps, map_sprite->bitmap_index, struct bitmap_data);
			real map_width = (map_sprite->bounds.x1 - map_sprite->bounds.x0) * map_bitmap->width;
			real map_height = (map_sprite->bounds.y1 - map_sprite->bounds.y0) * map_bitmap->height;
			real width = (sprite->bounds.x1 - sprite->bounds.x0) * sprite_bitmap->width;
			real height = (sprite->bounds.y1 - sprite->bounds.y0) * sprite_bitmap->height;

			/* (a sprite of no size draws nothing) */
			if (map_width < 1.f || map_height < 1.f || width < 1.f || height < 1.f)
			{
				continue;
			}
			sprites = TRUE;
			if (!scale)
			{
				scale = map_width / width;
			}
			/* (to the pixel the tool rounds a sprite's bounds to) */
			if (difference(map_width, width * scale) > 1.5f * MAX(scale, 1.f) ||
				difference(map_height, height * scale) > 1.5f * MAX(scale, 1.f))
			{
				return 0.f;
			}
		}
	}
	if (sprites)
	{
		return scale;
	}

	return bitmaps_scale_find(map_group, bitmap, NULL);
}

/* NULL if the bitmap read, `bitmap` (`bitmap_count` bitmaps), is laid out as
the map's lightmap `map_group` is: its pages, each the map's at one scale;
or why not, naming the page */
static char const *lightmap_layout_differs(
	struct bitmap_group const *map_group,
	struct mod_bitmap const *bitmap,
	unsigned long bitmap_count)
{
	static char reason[160];
	long page = NONE;

	if ((long)bitmap_count != map_group->bitmaps.count)
	{
		snprintf(reason, sizeof(reason), "its lightmap has %lu pages, not the map's %ld (another build of the level's)",
			bitmap_count, map_group->bitmaps.count);
		return reason;
	}
	if (!bitmaps_scale_find(map_group, bitmap, &page))
	{
		struct bitmap_data const *map_bitmap = TAG_BLOCK_GET_ELEMENT(&map_group->bitmaps, page, struct bitmap_data);

		snprintf(reason, sizeof(reason),
			"its lightmap page %ld is %dx%d, not the map's %dx%d at the scale of its others (another build of the level's)",
			page, bitmap->bitmaps[page].width, bitmap->bitmaps[page].height, map_bitmap->width, map_bitmap->height);
		return reason;
	}

	return NULL;
}

/* NULL if the bitmap read, `bitmap` (`bitmap_count` bitmaps and
`sequence_count` sequences), has what the map's other tags ask of the map's
bitmap `map_group`, or why not (as many sequences: what draws it keeps a
sequence's index, which must still be one when the map's bitmap comes back,
weather_particle_systems.c) */
static char const *map_requirements_differ(
	struct bitmap_group const *map_group,
	struct mod_bitmap const *bitmap,
	unsigned long bitmap_count,
	unsigned long sequence_count)
{
	char const *fewer = "it has fewer bitmaps or sprites than the map's, other sequences, or bitmaps of other types";
	unsigned long index;

	if ((long)bitmap_count < map_group->bitmaps.count || (long)sequence_count != map_group->sequences.count)
	{
		return fewer;
	}
	for (index = 0; index < (unsigned long)map_group->bitmaps.count; index++)
	{
		struct bitmap_data const *map_bitmap = TAG_BLOCK_GET_ELEMENT(&map_group->bitmaps, index, struct bitmap_data);

		if (map_bitmap->type != bitmap->bitmaps[index].type)
		{
			return fewer;
		}
	}
	for (index = 0; index < (unsigned long)map_group->sequences.count; index++)
	{
		struct bitmap_group_sequence const *map_sequence =
			TAG_BLOCK_GET_ELEMENT(&map_group->sequences, index, struct bitmap_group_sequence);
		struct bitmap_group_sequence const *sequence = &bitmap->sequences[index];

		if (sequence->sprites.count < map_sequence->sprites.count ||
			(map_sequence->bitmap_count > 0 && sequence->bitmap_count <= 0))
		{
			return fewer;
		}
	}

	/* (a lightmap's layout is checked as its BSP is read) */
	return NULL;
}

/* the layout file of the lightmap tag `tag_index` beside the mod's file
`file`, of the same mod, or NONE */
static long layout_file_find(
	long tag_index,
	long file)
{
	long layout_file = mods_tag_file_find(tag_index, LAYOUT_FILE_EXTENSION);

	return layout_file != NONE && !strcmp(port_mods_file_mod(layout_file), port_mods_file_mod(file)) ?
		layout_file : NONE;
}

/* The bitmap the tag file at `path` (the mods' file `file`, or NONE: a
built-in HD effect's) makes for the map's bitmap tag `tag_index`, whose
definition is `map_group`, or NULL with *reason saying why not. */
static struct mod_bitmap *mod_bitmap_new(
	long tag_index,
	long file,
	char const *path,
	struct bitmap_group const *map_group,
	char const **reason)
{
	byte head[MOD_TAG_FILE_HEADER_SIZE + BITMAP_GROUP_SIZE];
	byte const *root = head + MOD_TAG_FILE_HEADER_SIZE;
	struct mod_bitmap *bitmap;
	struct bitmap_group *group;
	byte *tail = NULL;
	unsigned long tail_size;
	unsigned long cursor = sizeof(head);
	unsigned long color_plate_size;
	unsigned long sequence_count;
	unsigned long bitmap_count;
	unsigned long sprite_count = 0;
	unsigned long tail_cursor;
	unsigned long index;

	*reason = "it cannot be read";
	bitmap = malloc(sizeof(*bitmap));
	if (!bitmap)
	{
		*reason = "out of memory";
		return NULL;
	}
	memset(bitmap, 0, sizeof(*bitmap));
	bitmap->tag_index = tag_index;
	bitmap->file = file;
	bitmap->builtin = file == NONE;
	bitmap->xbox_channels = file == NONE || port_mods_file_xbox_channels(file);
	bitmap->layout_file = NONE;
	group = &bitmap->group;
	bitmap->path = malloc(strlen(path) + 1);
	if (!bitmap->path)
	{
		*reason = "out of memory";
		goto refused;
	}
	strcpy(bitmap->path, path);
	if (!port_mods_path_stamp(path, &bitmap->file_size, bitmap->stamp))
	{
		goto refused;
	}
	*reason = "not a bitmap tag file of this version";
	if (bitmap->file_size < sizeof(head) || !port_mods_path_read(path, 0, head, sizeof(head)) ||
		!mods_tag_file_header_valid(head, BITMAP_GROUP_TAG, BITMAP_TAG_VERSION))
	{
		goto refused;
	}

	/* the bitmap's values */
	group->type = mods_read_short(root + offsetof(struct bitmap_group, type));
	group->format = mods_read_short(root + offsetof(struct bitmap_group, format));
	group->usage = mods_read_short(root + offsetof(struct bitmap_group, usage));
	group->flags = (unsigned short)mods_read_be16(root + offsetof(struct bitmap_group, flags));
	group->detail_fade = mods_read_real(root + offsetof(struct bitmap_group, detail_fade));
	group->sharpen_amount = mods_read_real(root + offsetof(struct bitmap_group, sharpen_amount));
	group->bump_height = mods_read_real(root + offsetof(struct bitmap_group, bump_height));
	group->sprite_budget_size = mods_read_short(root + offsetof(struct bitmap_group, sprite_budget_size));
	group->sprite_budget_count = (unsigned short)mods_read_be16(root + offsetof(struct bitmap_group, sprite_budget_count));
	group->import_width = mods_read_short(root + offsetof(struct bitmap_group, import_width));
	group->import_height = mods_read_short(root + offsetof(struct bitmap_group, import_height));
	group->smoothing_filter_size = mods_read_real(root + offsetof(struct bitmap_group, smoothing_filter_size));
	group->alpha_bias = mods_read_real(root + offsetof(struct bitmap_group, alpha_bias));
	group->mipmap_count = mods_read_short(root + offsetof(struct bitmap_group, mipmap_count));
	group->sprite_usage = mods_read_short(root + offsetof(struct bitmap_group, sprite_usage));
	group->sprite_spacing = mods_read_short(root + offsetof(struct bitmap_group, sprite_spacing));
	color_plate_size = mods_read_be32(root + offsetof(struct bitmap_group, import_bitmap.size));
	bitmap->pixel_data_size = mods_read_be32(root + offsetof(struct bitmap_group, pixel_data.size));
	sequence_count = mods_read_be32(root + offsetof(struct bitmap_group, sequences.count));
	bitmap_count = mods_read_be32(root + offsetof(struct bitmap_group, bitmaps.count));
	*reason = "a value of the bitmap is out of range";
	if (group->type < 0 || group->type >= NUMBER_OF_BITMAP_GROUP_TYPES ||
		sequence_count > MAXIMUM_SEQUENCES || bitmap_count < 1 || bitmap_count > MAXIMUM_BITMAPS)
	{
		goto refused;
	}

	/* the color plate (not read), the pixels (read as they are drawn), then
	the sequences, their sprites and the bitmaps, read whole */
	*reason = "its pixels are not in the file";
	if (!mods_in_file(cursor, color_plate_size, bitmap->file_size))
	{
		goto refused;
	}
	cursor += color_plate_size;
	if (!mods_in_file(cursor, bitmap->pixel_data_size, bitmap->file_size))
	{
		goto refused;
	}
	bitmap->pixel_data_offset = cursor;
	cursor += bitmap->pixel_data_size;
	tail_size = bitmap->file_size - cursor;
	*reason = "its sequences and bitmaps are not in the file";
	if (tail_size < sequence_count * SEQUENCE_SIZE + bitmap_count * BITMAP_DATA_SIZE ||
		tail_size > MAXIMUM_SEQUENCES * (SEQUENCE_SIZE + MAXIMUM_SPRITES_PER_SEQUENCE * SPRITE_SIZE) +
			MAXIMUM_BITMAPS * BITMAP_DATA_SIZE)
	{
		goto refused;
	}
	tail = malloc(tail_size);
	if (!tail)
	{
		*reason = "out of memory";
		goto refused;
	}
	*reason = "it cannot be read";
	if (!port_mods_path_read(path, cursor, tail, tail_size))
	{
		goto refused;
	}

	/* the sequences, then each one's sprites */
	*reason = "out of memory";
	bitmap->sequences = malloc(MAX(sequence_count, 1) * sizeof(*bitmap->sequences));
	bitmap->bitmaps = malloc(bitmap_count * sizeof(*bitmap->bitmaps));
	if (!bitmap->sequences || !bitmap->bitmaps)
	{
		goto refused;
	}
	memset(bitmap->sequences, 0, MAX(sequence_count, 1) * sizeof(*bitmap->sequences));
	*reason = "its sprites are not in the file";
	for (index = 0; index < sequence_count; index++)
	{
		byte const *bytes = tail + index * SEQUENCE_SIZE;
		unsigned long count = mods_read_be32(bytes + offsetof(struct bitmap_group_sequence, sprites.count));

		if (count > MAXIMUM_SPRITES_PER_SEQUENCE)
		{
			goto refused;
		}
		sprite_count += count;
	}
	tail_cursor = sequence_count * SEQUENCE_SIZE;
	if (!mods_in_file(tail_cursor, sprite_count * SPRITE_SIZE + bitmap_count * BITMAP_DATA_SIZE, tail_size))
	{
		goto refused;
	}
	*reason = "out of memory";
	bitmap->sprites = malloc(MAX(sprite_count, 1) * sizeof(*bitmap->sprites));
	if (!bitmap->sprites)
	{
		goto refused;
	}
	sprite_count = 0;
	for (index = 0; index < sequence_count; index++)
	{
		byte const *bytes = tail + index * SEQUENCE_SIZE;
		struct bitmap_group_sequence *sequence = &bitmap->sequences[index];
		unsigned long count = mods_read_be32(bytes + offsetof(struct bitmap_group_sequence, sprites.count));
		unsigned long sprite_index;

		memcpy(sequence->name, bytes, sizeof(sequence->name));
		sequence->name[sizeof(sequence->name) - 1] = 0;
		sequence->first_bitmap_index = mods_read_short(bytes + offsetof(struct bitmap_group_sequence, first_bitmap_index));
		sequence->bitmap_count = mods_read_short(bytes + offsetof(struct bitmap_group_sequence, bitmap_count));
		/* (a sprites group's sequences are their sprites, whatever the tool
		left in these: bitmap_group.c, postprocess_bitmap_group) */
		if (group->type == _bitmap_group_type_sprites)
		{
			sequence->first_bitmap_index = 0;
			sequence->bitmap_count = 0;
		}
		sequence->sprites.count = (long)count;
		sequence->sprites.address = count ? bitmap->sprites + sprite_count : NULL;
		sequence->sprites.definition = NULL;
		*reason = "a sequence names bitmaps it has not got";
		if (sequence->first_bitmap_index < 0 || sequence->bitmap_count < 0 ||
			(unsigned long)sequence->first_bitmap_index + (unsigned long)sequence->bitmap_count > bitmap_count)
		{
			goto refused;
		}
		for (sprite_index = 0; sprite_index < count; sprite_index++)
		{
			byte const *sprite_bytes = tail + tail_cursor;
			struct bitmap_group_sprite *sprite = &bitmap->sprites[sprite_count++];

			memset(sprite, 0, sizeof(*sprite));
			sprite->bitmap_index = mods_read_short(sprite_bytes + offsetof(struct bitmap_group_sprite, bitmap_index));
			sprite->bounds.x0 = mods_read_real(sprite_bytes + offsetof(struct bitmap_group_sprite, bounds.x0));
			sprite->bounds.x1 = mods_read_real(sprite_bytes + offsetof(struct bitmap_group_sprite, bounds.x1));
			sprite->bounds.y0 = mods_read_real(sprite_bytes + offsetof(struct bitmap_group_sprite, bounds.y0));
			sprite->bounds.y1 = mods_read_real(sprite_bytes + offsetof(struct bitmap_group_sprite, bounds.y1));
			sprite->registration_point.x = mods_read_real(sprite_bytes + offsetof(struct bitmap_group_sprite, registration_point.x));
			sprite->registration_point.y = mods_read_real(sprite_bytes + offsetof(struct bitmap_group_sprite, registration_point.y));
			tail_cursor += SPRITE_SIZE;
			*reason = "a sprite is of a bitmap it has not got, or out of range";
			if (sprite->bitmap_index < 0 || (unsigned long)sprite->bitmap_index >= bitmap_count ||
				!mods_finite_real(sprite->bounds.x0) || !mods_finite_real(sprite->bounds.x1) ||
				!mods_finite_real(sprite->bounds.y0) || !mods_finite_real(sprite->bounds.y1) ||
				!mods_finite_real(sprite->registration_point.x) || !mods_finite_real(sprite->registration_point.y))
			{
				goto refused;
			}
		}
	}

	/* the bitmaps, which must end the file */
	for (index = 0; index < bitmap_count; index++)
	{
		if (!bitmap_data_read(&bitmap->bitmaps[index], tail + tail_cursor, tag_index, bitmap->pixel_data_size, reason))
		{
			goto refused;
		}
		tail_cursor += BITMAP_DATA_SIZE;
	}
	*reason = "the file goes on past its last bitmap";
	if (tail_cursor != tail_size)
	{
		goto refused;
	}
	free(tail);
	tail = NULL;

	/* what the map's other tags ask of the bitmap, and a lightmap's layout */
	*reason = map_requirements_differ(map_group, bitmap, bitmap_count, sequence_count);
	if (*reason)
	{
		goto refused;
	}

	/* (the HUD draws it at the map's size if what it draws, its sprites or
	its bitmaps, is all larger by one ratio) */
	bitmap->hud_scale = hud_scale_find(map_group, bitmap);
	/* a lightmap waits for its BSP, with its layout file as it is now (a
	built-in is none) */
	*reason = "a built-in HD effect is not a lightmap";
	if (map_group->usage == _bitmap_usage_light_map && bitmap->builtin)
	{
		goto refused;
	}
	if (map_group->usage == _bitmap_usage_light_map)
	{
		bitmap->lightmap = TRUE;
		bitmap->waiting = TRUE;
		bitmap->layout_file = layout_file_find(tag_index, file);
		if (bitmap->layout_file != NONE &&
			!port_mods_file_stamp(bitmap->layout_file, &bitmap->layout_size, bitmap->layout_stamp))
		{
			bitmap->layout_file = NONE;
		}
	}

	group->import_bitmap.size = 0;
	group->import_bitmap.address = NULL;
	group->pixel_data.size = (long)bitmap->pixel_data_size;
	group->pixel_data.file_offset = 0;
	group->pixel_data.address = NULL;
	group->sequences.count = (long)sequence_count;
	group->sequences.address = sequence_count ? bitmap->sequences : NULL;
	group->bitmaps.count = (long)bitmap_count;
	group->bitmaps.address = bitmap->bitmaps;
	bitmap->kept_bytes = sizeof(*bitmap) + MAX(sequence_count, 1) * sizeof(*bitmap->sequences) +
		MAX(sprite_count, 1) * sizeof(*bitmap->sprites) + bitmap_count * sizeof(*bitmap->bitmaps);

	return bitmap;

refused:
	if (tail)
		free(tail);
	mod_bitmap_free(bitmap);

	return NULL;
}

/* the override of the bitmap tag `tag_index` */
static struct mod_bitmap_override *override_get(
	long tag_index)
{
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index);

	return absolute_index >= 0 && absolute_index < mod_bitmaps_globals.override_count ?
		&mod_bitmaps_globals.overrides[absolute_index] : NULL;
}

/* Makes the table of overrides, one for each of the map's tags up to its
last bitmap tag; FALSE when it cannot be. */
static boolean overrides_new(
	void)
{
	struct tag_iterator iterator;
	long tag_index;
	long count = 0;

	if (mod_bitmaps_globals.overrides)
	{
		return TRUE;
	}
	tag_iterator_new(&iterator, BITMAP_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		count = MAX(count, DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index) + 1);
	}
	if (count <= 0 || !(mod_bitmaps_globals.overrides = malloc((size_t)count * sizeof(struct mod_bitmap_override))))
	{
		return FALSE;
	}
	memset(mod_bitmaps_globals.overrides, 0, (size_t)count * sizeof(struct mod_bitmap_override));
	mod_bitmaps_globals.override_count = count;

	return TRUE;
}

/* the bitmap made that `bitmap` is one of the bitmaps of, played over its
tag's, or NULL (a bitmap names its tag: bitmap_data_read) */
static struct mod_bitmap *bitmap_of(
	struct bitmap_data const *bitmap)
{
	struct mod_bitmap_override const *override = override_get(bitmap->tag_index);
	struct mod_bitmap *made = override ? override->bitmap : NULL;

	return made && bitmap >= made->bitmaps && bitmap < made->bitmaps + made->group.bitmaps.count ? made : NULL;
}

/* Gives the map's bitmap tag `tag_index` its own definition back, and has
the bitmap made that was played over it not drawn (nothing should name it
now; a stale pointer to one is a bitmap with no texture). */
static void bitmap_unplug(
	long tag_index,
	struct mod_bitmap_override *override)
{
	struct mod_bitmap *made = override->bitmap;
	long index;

	memcpy(bitmap_group_get(tag_index), &override->map_group, sizeof(override->map_group));
	override->bitmap = NULL;
	for (index = 0; made && index < made->group.bitmaps.count; index++)
	{
		SET_FLAG(made->bitmaps[index].flags, _bitmap_cached_bit, FALSE);
		made->bitmaps[index].hardware_format = NULL;
	}

	return;
}

/* Plays the bitmap made `made` over the map's bitmap tag `tag_index`. */
static void bitmap_plug(
	long tag_index,
	struct mod_bitmap_override *override,
	struct mod_bitmap *made)
{
	struct bitmap_group *definition = bitmap_group_get(tag_index);
	long index;

	for (index = 0; index < made->group.bitmaps.count; index++)
	{
		SET_FLAG(made->bitmaps[index].flags, _bitmap_cached_bit, TRUE);
		made->bitmaps[index].cache_block_index = NONE;
		made->bitmaps[index].hardware_format = NULL;
		made->bitmaps[index].base_address = NULL;
	}
	memcpy(&override->map_group, definition, sizeof(*definition));
	memcpy(definition, &made->group, sizeof(*definition));
	override->bitmap = made;

	return;
}

/* Lets go of a bitmap made that was never drawn (the HUD checks', as it is
made), and of the memory it was counted. */
static void bitmap_forget(
	struct mod_bitmap *made)
{
	struct mod_bitmap **reference = &mod_bitmaps_globals.bitmaps;

	while (*reference && *reference != made)
		reference = &(*reference)->next;
	if (*reference)
		*reference = made->next;
	mods_memory_give(made->kept_bytes);
	mod_bitmap_free(made);

	return;
}

/* a bitmap made before for the tag `tag_index` from the file at `path` as
it is now (`size` bytes, modified at `stamp`), played or not, or NULL */
static struct mod_bitmap *bitmap_kept(
	long tag_index,
	char const *path,
	unsigned long size,
	unsigned long const stamp[2])
{
	struct mod_bitmap *made;

	for (made = mod_bitmaps_globals.bitmaps; made; made = made->next)
	{
		if (made->tag_index == tag_index && made->file_size == size && made->stamp[0] == stamp[0] &&
			made->stamp[1] == stamp[1] && !strcmp(made->path, path))
		{
			return made;
		}
	}

	return NULL;
}

/* how many of the map's bitmaps the mods' files play (the built-in HD
effects' counted apart, with their extra bytes) */
static long bitmaps_played_count(
	void)
{
	long played_count = 0;
	long index;

	mod_bitmaps_globals.builtin_count = 0;
	mod_bitmaps_globals.builtin_extra_bytes = 0;
	for (index = 0; index < mod_bitmaps_globals.override_count; index++)
	{
		struct mod_bitmap_override const *override = &mod_bitmaps_globals.overrides[index];
		long page;

		if (!override->bitmap)
			continue;
		if (!override->bitmap->builtin)
		{
			played_count++;
			continue;
		}
		mod_bitmaps_globals.builtin_count++;
		for (page = 0; page < override->bitmap->group.bitmaps.count; page++)
		{
			struct bitmap_data *bitmap = &override->bitmap->bitmaps[page];
			unsigned long made = MAX((unsigned long)rasterizer_xbox_bitmap_get_pixel_data_size(bitmap),
				(unsigned long)bitmap->pixels_size);
			unsigned long map = page < override->map_group.bitmaps.count ? (unsigned long)
				TAG_BLOCK_GET_ELEMENT(&override->map_group.bitmaps, page, struct bitmap_data)->pixels_size : 0;

			mod_bitmaps_globals.builtin_extra_bytes += made > map ? made - map : 0;
		}
	}

	return played_count;
}

/* whether the lightmap made `made`'s layout file, from the mod of its file
`file`, is as it was when it was made (or there is still none) */
static boolean layout_unchanged(
	struct mod_bitmap *made,
	long file)
{
	long layout_file = layout_file_find(made->tag_index, file);
	unsigned long size;
	unsigned long stamp[2];

	if (layout_file == NONE || made->layout_file == NONE)
	{
		return layout_file == made->layout_file;
	}
	if (!port_mods_file_stamp(layout_file, &size, stamp) || size != made->layout_size ||
		stamp[0] != made->layout_stamp[0] || stamp[1] != made->layout_stamp[1])
	{
		return FALSE;
	}
	made->layout_file = layout_file;

	return TRUE;
}

/* the scale of the HUD placements that draw the bitmap tag `handle` names */
static real hud_scale_of(
	long handle)
{
	struct mod_bitmap_override const *override = handle != NONE ? override_get(handle) : NULL;

	return override && override->bitmap && override->bitmap->tag_index == handle && override->bitmap->hud_scale > 0.f &&
		!override->bitmap->digits ? override->bitmap->hud_scale : 1.f;
}

static uint8_t *hud_block_elements(
	void *context,
	uint8_t const *block,
	uint32_t element_bytes,
	int32_t *count)
{
	struct tag_block const *elements = (struct tag_block const *)block;

	(void)context;
	(void)element_bytes;
	*count = elements->count;

	return elements->count > 0 && elements->address ? elements->address : NULL;
}

/* a placement drawing a mod's larger bitmap, scaled to draw it at the
map's size */
static void hud_placement_scale(
	void *context,
	uint8_t *placement,
	uint8_t const *bitmap,
	int items)
{
	struct hud_placement_definition *definition = (struct hud_placement_definition *)placement;
	real scale = bitmap ? hud_scale_of(((struct tag_reference const *)bitmap)->index) : 1.f;
	struct hud_placement_scale *scaled;

	(void)context;
	(void)items;
	if (scale == 1.f)
	{
		return;
	}
	if (mod_bitmaps_globals.scale_count == mod_bitmaps_globals.scale_capacity)
	{
		long capacity = mod_bitmaps_globals.scale_capacity ? 2 * mod_bitmaps_globals.scale_capacity : 64;
		struct hud_placement_scale *grown = malloc(capacity * sizeof(*grown));

		if (!grown)
		{
			return;
		}
		if (mod_bitmaps_globals.scales)
		{
			memcpy(grown, mod_bitmaps_globals.scales, mod_bitmaps_globals.scale_count * sizeof(*grown));
			free(mod_bitmaps_globals.scales);
		}
		mod_bitmaps_globals.scales = grown;
		mod_bitmaps_globals.scale_capacity = capacity;
	}
	scaled = &mod_bitmaps_globals.scales[mod_bitmaps_globals.scale_count++];
	scaled->scale = &definition->scale.i;
	scaled->original[0] = definition->scale.i;
	scaled->original[1] = definition->scale.j;
	definition->scale.i *= scale;
	definition->scale.j *= scale;

	return;
}

/* a placement drawing a mod's bitmap that is not the map's redrawn to one
ratio: the map's bitmap comes back (the texture cache holds no bitmap) */
static void hud_placement_bitmap_check(
	void *context,
	uint8_t *placement,
	uint8_t const *bitmap,
	int items)
{
	long handle = bitmap ? ((struct tag_reference const *)bitmap)->index : NONE;
	struct mod_bitmap_override *override = handle != NONE ? override_get(handle) : NULL;
	long *given_back = context;

	(void)placement;
	(void)items;
	if (override && override->bitmap && override->bitmap->tag_index == handle && override->bitmap->hud_scale <= 0.f &&
		!override->bitmap->digits)
	{
		struct mod_bitmap *made = override->bitmap;

		error(_error_silent, "mods: %s left out: the HUD draws it, and it is not the map's redrawn larger by one ratio",
			made->path);
		console_warning("mods: %s.bitmap left out: the HUD draws it, and it is not the map's redrawn larger by one ratio",
			tag_get_name(handle));
		bitmap_unplug(handle, override);
		bitmap_forget(made);
		(*given_back)++;
	}

	return;
}

/* every placement of the HUD's definitions, walked */
static void hud_placements_walk(
	struct custom_edition_hud_walk const *walk)
{
	static unsigned long const groups[] =
	{
		UNIT_HUD_INTERFACE_DEFINITION_TAG, 'wphi', 'grhi', 'hudg',
	};
	long index;

	for (index = 0; index < (long)NUMBEROF(groups); index++)
	{
		struct tag_iterator iterator;
		long tag_index;

		tag_iterator_new(&iterator, groups[index]);
		while ((tag_index = tag_iterator_next(&iterator)) != NONE)
		{
			if (tag_get_group_tag(tag_index) == groups[index])
				custom_edition_hud_placements_walk(tag_get(groups[index], tag_index), groups[index], walk);
		}
	}

	return;
}

/* Gives the map's bitmaps back where the HUD cannot draw a mod's at the
map's size: how many. */
static long hud_bitmaps_check(
	void)
{
	struct custom_edition_hud_walk walk;
	long given_back = 0;

	walk.block_elements = hud_block_elements;
	walk.placement = hud_placement_bitmap_check;
	walk.context = &given_back;
	hud_placements_walk(&walk);

	return given_back;
}

/* Gives the map's digits back where the HUD cannot draw a mod's at the
map's size, and has it draw the others at it, once each: how many were
given back. The map draws its digits at their size, or half of it with
the flag (a Custom Edition map's halved digits); a mod's twice the size get
the flag where the map's have not, a mod's of the same size the map's. */
static long hud_digits_check(
	void)
{
	struct tag_iterator iterator;
	long tag_index;
	long given_back = 0;

	tag_iterator_new(&iterator, HUD_NUMBER_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct tag_reference const *digits = tag_get(HUD_NUMBER_GROUP_TAG, tag_index);
		long handle = digits ? digits->index : NONE;
		struct mod_bitmap_override *override = handle != NONE ? override_get(handle) : NULL;
		struct mod_bitmap *made = override ? override->bitmap : NULL;

		boolean map_half;

		if (!made || made->tag_index != handle || made->digits)
		{
			continue;
		}
		map_half = TEST_FLAG(override->map_group.flags, _bitmap_group_half_hud_scale_bit);
		if (difference(made->hud_scale, 1.f) < 0.01f || (difference(made->hud_scale, 0.5f) < 0.01f && !map_half))
		{
			boolean half = map_half || difference(made->hud_scale, 0.5f) < 0.01f;

			SET_FLAG(made->group.flags, _bitmap_group_half_hud_scale_bit, half);
			SET_FLAG(bitmap_group_get(handle)->flags, _bitmap_group_half_hud_scale_bit, half);
			/* (its placements are not scaled: the digits' are their own) */
			made->digits = TRUE;
		}
		else
		{
			error(_error_silent, "mods: %s left out: the HUD draws digits at the map's size or twice it, not this one's",
				made->path);
			console_warning("mods: %s.bitmap left out: the HUD draws digits at the map's size or twice it, not this one's",
				tag_get_name(handle));
			bitmap_unplug(handle, override);
			bitmap_forget(made);
			given_back++;
		}
	}

	return given_back;
}

/* Gives the HUD's placements their scales back, then scales those that
draw the mods' bitmaps now played. */
static long hud_placements_rescale(
	void)
{
	struct custom_edition_hud_walk walk;
	long index;

	for (index = mod_bitmaps_globals.scale_count - 1; index >= 0; index--)
	{
		mod_bitmaps_globals.scales[index].scale[0] = mod_bitmaps_globals.scales[index].original[0];
		mod_bitmaps_globals.scales[index].scale[1] = mod_bitmaps_globals.scales[index].original[1];
	}
	mod_bitmaps_globals.scale_count = 0;
	walk.block_elements = hud_block_elements;
	walk.placement = hud_placement_scale;
	walk.context = NULL;
	hud_placements_walk(&walk);

	return mod_bitmaps_globals.scale_count;
}

/* the first level of the map's page `bitmap` read from the map into
`buffer` (`size` bytes, room for whole sectors): FALSE if it cannot be */
static boolean map_page_read(
	struct bitmap_data const *bitmap,
	void *buffer,
	unsigned long size)
{
	boolean read_complete = FALSE;

	if (bitmap->pixels_offset < 0)
	{
		return FALSE;
	}
	cache_file_read(bitmap->tag_index, bitmap->pixels_offset, (long)size, buffer, &read_complete, TRUE);
	while (!read_complete)
	{
		cache_file_read_wait();
	}

	return read_complete == TRUE;
}

/* NULL if each page of the mod's lightmap `made` has the picture of the
map's of the same index (`map_group`'s: of the same size, or at one scale
of it), with *lowest the lowest correlation and *lowest_page its page; or
why not, naming the page */
static char const *lightmap_pictures_differ(
	struct bitmap_group const *map_group,
	struct mod_bitmap const *made,
	real *lowest,
	long *lowest_page)
{
	static char reason[160];
	char const *result = NULL;
	long page;

	*lowest = 1.f;
	*lowest_page = NONE;
	for (page = 0; page < map_group->bitmaps.count && !result; page++)
	{
		struct bitmap_data const *map_bitmap = TAG_BLOCK_GET_ELEMENT(&map_group->bitmaps, page, struct bitmap_data);
		struct bitmap_data const *mod_bitmap = &made->bitmaps[page];
		unsigned long map_size = mod_lightmap_page_size(map_bitmap);
		unsigned long mod_size = mod_lightmap_page_size(mod_bitmap);
		/* (the map's read in whole sectors) */
		unsigned long map_room = (map_size + 0x1FF) & ~0x1FFUL;
		long map_pixels = (long)map_bitmap->width * map_bitmap->height;
		long mod_pixels = (long)mod_bitmap->width * mod_bitmap->height;
		byte *bytes;
		real *luminance;
		real correlation;

		if (!map_size || !mod_size)
		{
			snprintf(reason, sizeof(reason), "its page %ld is of a format the picture check cannot read", page);
			return reason;
		}
		bytes = malloc(MAX(map_room, mod_size));
		luminance = malloc((size_t)(map_pixels + mod_pixels) * sizeof(real));
		if (!bytes || !luminance)
		{
			snprintf(reason, sizeof(reason), "out of memory for its page %ld's picture", page);
			result = reason;
		}
		else if (!map_page_read(map_bitmap, bytes, map_room) ||
			!mod_lightmap_page_luminance(map_bitmap, bytes, luminance))
		{
			snprintf(reason, sizeof(reason), "the map's page %ld cannot be read", page);
			result = reason;
		}
		else if (mod_bitmap->pixels_offset < 0 ||
			!port_mods_file_read(made->file, made->pixel_data_offset + (unsigned long)mod_bitmap->pixels_offset, bytes,
				mod_size) ||
			!mod_lightmap_page_luminance(mod_bitmap, bytes, luminance + map_pixels))
		{
			snprintf(reason, sizeof(reason), "its page %ld cannot be read", page);
			result = reason;
		}
		else
		{
			correlation = mod_lightmap_page_correlation(luminance, map_bitmap->width, map_bitmap->height,
				luminance + map_pixels, mod_bitmap->width, mod_bitmap->height);
			if (correlation < *lowest || *lowest_page == NONE)
			{
				*lowest = correlation;
				*lowest_page = page;
			}
			if (correlation < MOD_LIGHTMAP_MINIMUM_CORRELATION)
			{
				snprintf(reason, sizeof(reason),
					"its page %ld's picture is not the map's (another build of the level's): correlation %.3f, below %.2f",
					page, correlation, MOD_LIGHTMAP_MINIMUM_CORRELATION);
				result = reason;
			}
		}
		if (bytes)
			free(bytes);
		if (luminance)
			free(luminance);
	}

	return result;
}

/* the fingerprint the mod's lightmap `made`'s layout file holds, into
`text`: FALSE with *reason if it holds none or cannot be read */
static boolean layout_file_read(
	struct mod_bitmap const *made,
	char text[MOD_LIGHTMAP_FINGERPRINT_TEXT_SIZE],
	char const **reason)
{
	char bytes[MAXIMUM_LAYOUT_FILE_SIZE];

	*reason = "its layout file cannot be read";
	if (made->layout_size > sizeof(bytes) ||
		!port_mods_file_read(made->layout_file, 0, bytes, made->layout_size))
	{
		if (made->layout_size > sizeof(bytes))
			*reason = "its layout file is longer than a fingerprint";
		return FALSE;
	}
	*reason = "its layout file holds no lightmap fingerprint (lm1- and 16 hexadecimal digits)";
	if (!mod_lightmap_sidecar_parse(bytes, made->layout_size, text))
	{
		return FALSE;
	}
	*reason = NULL;

	return TRUE;
}

/* Takes the mod's lightmap `made` (waiting) for the BSP `structure_bsp_index`,
whose lightmaps are laid out as `fingerprint` says, or leaves it out (it
goes), by its layout file's fingerprint or, with none, by the map's pages'
sizes and pictures: one line in the log, saying which. TRUE if taken. */
static boolean lightmap_decide(
	struct mod_bitmap *made,
	short structure_bsp_index,
	unsigned long long fingerprint)
{
	struct mod_bitmap_override *override = override_get(made->tag_index);
	struct bitmap_group const *map_group = bitmap_group_get(made->tag_index);
	char map_text[MOD_LIGHTMAP_FINGERPRINT_TEXT_SIZE];
	char mod_text[MOD_LIGHTMAP_FINGERPRINT_TEXT_SIZE];
	char detail[200] = "";
	char const *check = made->layout_file != NONE ? "fingerprint" : "size and picture";
	char const *reason = NULL;
	long page = NONE;

	mod_lightmap_fingerprint_text(fingerprint, map_text);
	if (!override || override->bitmap || !map_group)
	{
		reason = "the map's lightmap is not there to replace";
	}
	else if (made->group.bitmaps.count != map_group->bitmaps.count)
	{
		snprintf(detail, sizeof(detail), "its lightmap has %ld pages, not the map's %ld (another build of the level's)",
			made->group.bitmaps.count, map_group->bitmaps.count);
		reason = detail;
	}
	else if (made->layout_file != NONE)
	{
		if (layout_file_read(made, mod_text, &reason) && strcmp(mod_text, map_text))
		{
			snprintf(detail, sizeof(detail), "it is made for the layout %s, not this BSP's", mod_text);
			reason = detail;
		}
	}
	else if (!(reason = lightmap_layout_differs(map_group, made, (unsigned long)made->group.bitmaps.count)))
	{
		real lowest = 1.f;

		reason = lightmap_pictures_differ(map_group, made, &lowest, &page);
		if (!reason && page != NONE)
		{
			snprintf(detail, sizeof(detail), " (lowest picture correlation %.3f, page %ld)", lowest, page);
		}
	}

	error(_error_silent, "mods: lightmap %s.bitmap of %s, BSP %d (layout %s): %s by the %s check%s%s",
		tag_get_name(made->tag_index), port_mods_file_mod(made->file), structure_bsp_index, map_text,
		reason ? "refused" : "accepted", check, reason ? ": " : detail, reason ? reason : "");
	if (reason)
	{
		console_warning("mods: %s.bitmap of %s left out: %s", tag_get_name(made->tag_index),
			port_mods_file_mod(made->file), reason);
		bitmap_forget(made);
		return FALSE;
	}

	/* (the map's pages held by the texture cache let go of: they come back
	if the mod's go) */
	for (page = 0; page < map_group->bitmaps.count; page++)
	{
		if (TAG_BLOCK_GET_ELEMENT(&map_group->bitmaps, page, struct bitmap_data)->cache_block_index != NONE)
		{
			xgpu_backend_consume();
			texture_cache_flush();
			break;
		}
	}
	made->waiting = FALSE;
	bitmap_plug(made->tag_index, override, made);

	return TRUE;
}

/* Takes or leaves out each lightmap waiting whose BSP has been read (of
the BSP `structure_bsp_index`, or of any with NONE), counting them: TRUE if
any was taken. */
static boolean lightmaps_decide(
	short structure_bsp_index,
	long *taken,
	long *left_out)
{
	struct mod_bitmap *made = mod_bitmaps_globals.bitmaps;
	boolean any = FALSE;

	while (made)
	{
		struct mod_bitmap *next = made->next;
		short index;

		for (index = 0; made->waiting && index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
		{
			if (mod_bitmaps_globals.bsps[index].read &&
				(structure_bsp_index == NONE || structure_bsp_index == index) &&
				mod_bitmaps_globals.bsps[index].lightmap_tag_index == made->tag_index)
			{
				if (lightmap_decide(made, index, mod_bitmaps_globals.bsps[index].fingerprint))
				{
					(*taken)++;
					any = TRUE;
				}
				else
				{
					(*left_out)++;
				}
				break;
			}
		}
		made = next;
	}

	return any;
}

/* ---------- public code */

/* the built-in HD effect's or MCC import's file for the map's bitmap tag
`tag_index` (`definition`, the map's own), into `path`, if there is one and
the map's bitmap is the stock one it was made from: its pages' pixels, read
from the map, have its CRC-32 */
static boolean builtin_file_find(
	long tag_index,
	struct bitmap_group const *definition,
	char *path,
	unsigned long size)
{
	unsigned int stock_crc;
	unsigned long crc = 0;
	long page;

	if ((!hd_effects_bitmap_file(tag_get_name(tag_index), path, size, &stock_crc) &&
		!mcc_import_bitmap_file(tag_get_name(tag_index), path, size, &stock_crc)) ||
		definition->bitmaps.count < 1 || custom_edition_cache_tags_loaded())
	{
		return FALSE;
	}
	for (page = 0; page < definition->bitmaps.count; page++)
	{
		struct bitmap_data const *bitmap = TAG_BLOCK_GET_ELEMENT(&definition->bitmaps, page, struct bitmap_data);
		/* (the map's read in whole sectors) */
		unsigned long room = ((unsigned long)bitmap->pixels_size + 0x1FF) & ~0x1FFUL;
		byte *bytes;
		boolean read;

		if (bitmap->pixels_size <= 0 || room > 16UL * 1024 * 1024 || !(bytes = malloc(room)))
		{
			return FALSE;
		}
		read = map_page_read(bitmap, bytes, room);
		if (read)
			crc = crc32(crc, bytes, (uInt)bitmap->pixels_size);
		free(bytes);
		if (!read)
		{
			return FALSE;
		}
	}
	if (crc != stock_crc)
	{
		error(_error_silent, "built-ins: %s is not the stock bitmap (CRC %08lx): drawn as it is",
			tag_get_name(tag_index), crc);
		return FALSE;
	}

	return TRUE;
}

long mod_bitmaps_update(
	boolean remove_all,
	boolean at_load)
{
	struct tag_iterator iterator;
	long tag_index;
	long loaded_count = 0;
	long removed_count = 0;
	long refused_count = 0;
	long played_count = 0;
	boolean flushed = FALSE;
	/* (whether a bitmap played changed: the HUD's placements and the
	channels' orders are found again) */
	boolean changed = FALSE;
	struct mod_bitmap *made_before;

	if (!mods_map_loaded() || !overrides_new())
	{
		return 0;
	}

	/* (the lightmaps waiting that this update does not find again go) */
	for (made_before = mod_bitmaps_globals.bitmaps; made_before; made_before = made_before->next)
		made_before->seen = FALSE;
	tag_iterator_new(&iterator, BITMAP_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct mod_bitmap_override *override = override_get(tag_index);
		long file = remove_all ? NONE : mods_tag_file_find(tag_index, TAG_FILE_EXTENSION);
		struct bitmap_group *definition = bitmap_group_get(tag_index);
		struct mod_bitmap *made = NULL;
		boolean made_now = FALSE;
		char const *reason = NULL;
		/* the file played: the mod's, else the built-in HD effect's (none
		with a mod's; at most one of them in a map) */
		char builtin_path[1024];
		char const *path = NULL;

		if (!override || !definition)
		{
			continue;
		}
		if (file != NONE)
		{
			path = port_mods_file_path(file);
		}
		else if (mods_builtins_played() &&
			builtin_file_find(tag_index, override->bitmap ? &override->map_group : definition, builtin_path,
				sizeof(builtin_path)))
		{
			path = builtin_path;
		}
		if (path)
		{
			unsigned long size;
			unsigned long stamp[2];

			/* (one made before from the file as it is: only where it is in the
			mods' files changes) */
			if (port_mods_path_stamp(path, &size, stamp))
				made = bitmap_kept(tag_index, path, size, stamp);
			/* (a lightmap whose layout file changed is made again) */
			if (made && made->lightmap && !layout_unchanged(made, file))
				made = NULL;
			if (made)
			{
				made->file = file;
				made->seen = TRUE;
			}
			if (made && made == override->bitmap)
				continue;
		}
		if (path && !made)
		{
			made = mod_bitmap_new(tag_index, file, path, override->bitmap ? &override->map_group : definition, &reason);
			if (made && !mods_memory_take(made->kept_bytes))
			{
				reason = "the mods' tags already hold too much memory";
				mod_bitmap_free(made);
				made = NULL;
			}
			if (!made)
			{
				error(_error_silent, "mods: %s left out: %s", path, reason);
				console_warning("mods: %s.bitmap of %s left out: %s", tag_get_name(tag_index),
					file != NONE ? port_mods_file_mod(file) : "the built-ins", reason);
				refused_count++;
			}
			else
			{
				made->seen = TRUE;
			}
			made_now = made != NULL;
		}
		/* (a bitmap whose file is gone or changed, read again or not, is the
		map's until another is made: its pixels are read from its file) */
		if (!made && !override->bitmap)
		{
			continue;
		}
		/* (a lightmap waits for its BSP, the map's drawn meanwhile: one of
		the mod's played before is given back) */
		if (made && made->waiting)
		{
			if (made_now)
			{
				made->next = mod_bitmaps_globals.bitmaps;
				mod_bitmaps_globals.bitmaps = made;
			}
			if (!override->bitmap)
				continue;
		}

		/* a change: no texture holds a bitmap while it is made */
		if (!flushed && !at_load)
		{
			texture_cache_flush();
			flushed = TRUE;
		}
		if (override->bitmap)
		{
			bitmap_unplug(tag_index, override);
			changed = TRUE;
			if (!made || made->waiting)
				removed_count++;
		}
		if (made && made->waiting)
		{
			continue;
		}
		if (made)
		{
			bitmap_plug(tag_index, override, made);
			changed = TRUE;
			if (made_now)
			{
				made->next = mod_bitmaps_globals.bitmaps;
				mod_bitmaps_globals.bitmaps = made;
			}
			loaded_count++;
		}
	}

	/* (those the HUD cannot draw at the map's size go: no texture holds
	them yet) */
	if (loaded_count)
	{
		long given_back = hud_digits_check() + hud_bitmaps_check();

		loaded_count -= given_back;
		refused_count += given_back;
	}
	/* the lightmaps waiting that were not found again go (their file gone,
	changed, or the mods given back); those whose BSP was read are taken or
	left out now */
	made_before = mod_bitmaps_globals.bitmaps;
	while (made_before)
	{
		struct mod_bitmap *next = made_before->next;

		if (made_before->waiting && !made_before->seen)
			bitmap_forget(made_before);
		made_before = next;
	}
	{
		long taken = 0;
		long left_out = 0;

		if (lightmaps_decide(NONE, &taken, &left_out))
			changed = TRUE;
		loaded_count += taken;
		refused_count += left_out;
	}
	played_count = bitmaps_played_count();
	/* which of them keep their channels where Halo PC does, found again
	with them in the map's tags (a Custom Edition map's own bitmaps, all Halo
	PC's, are found again too: they are drawn by the same table) */
	if (changed && (played_count || custom_edition_cache_tags_loaded()))
	{
		mod_bitmaps_globals.orders_found = custom_edition_loaded_reordered_bitmaps_find();
	}
	if (changed)
	{
		long scaled_count = hud_placements_rescale();

		if (scaled_count)
			error(_error_silent, "mods: %ld HUD placements scaled to draw larger bitmaps at the map's size", scaled_count);
	}
	if (mod_bitmaps_globals.builtin_count)
		error(_error_silent, "hd effects: %ld bitmaps drawn sharper (%lu KB more of the texture cache)",
			mod_bitmaps_globals.builtin_count, mod_bitmaps_globals.builtin_extra_bytes >> 10);
	if (!at_load || loaded_count || refused_count)
	{
		error(_error_silent, "mods: %ld bitmaps from their files (%ld new), %ld given back, %ld left out",
			played_count, loaded_count, removed_count, refused_count);
		if (!at_load && mods_say())
		{
			console_printf(FALSE, "mods: %ld bitmaps from their files (%ld new), %ld given back, %ld left out",
				played_count, loaded_count, removed_count, refused_count);
		}
	}

	return played_count;
}

long mod_bitmaps_structure_bsp_read(
	short structure_bsp_index,
	struct structure_bsp const *structure_bsp)
{
	long taken = 0;
	long left_out = 0;
	long played_count = 0;
	long index;

	if (structure_bsp_index < 0 || structure_bsp_index >= MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
	{
		return 0;
	}
	/* (its layout is the same each time it is read: found once) */
	if (!mod_bitmaps_globals.bsps[structure_bsp_index].read)
	{
		mod_bitmaps_globals.bsps[structure_bsp_index].lightmap_tag_index = structure_bsp->lightmap_group.index;
		mod_bitmaps_globals.bsps[structure_bsp_index].fingerprint = mod_lightmap_fingerprint(structure_bsp);
		mod_bitmaps_globals.bsps[structure_bsp_index].read = TRUE;
	}
	/* (each taken or left out says so in the log: lightmap_decide) */
	if (lightmaps_decide(structure_bsp_index, &taken, &left_out))
	{
		mod_bitmaps_globals.orders_found = custom_edition_loaded_reordered_bitmaps_find();
	}
	played_count = bitmaps_played_count();
	(void)index;

	return played_count;
}

long mod_bitmaps_waiting_count(
	void)
{
	struct mod_bitmap *made;
	long count = 0;

	for (made = mod_bitmaps_globals.bitmaps; made; made = made->next)
	{
		if (made->waiting)
			count++;
	}

	return count;
}

/* (once the texture cache is closed: no block holds a bitmap) */
void mod_bitmaps_tags_unloaded(
	void)
{
	struct mod_bitmap *made = mod_bitmaps_globals.bitmaps;

	while (made)
	{
		struct mod_bitmap *next = made->next;

		mod_bitmap_free(made);
		made = next;
	}
	if (mod_bitmaps_globals.overrides)
		free(mod_bitmaps_globals.overrides);
	if (mod_bitmaps_globals.scales)
		free(mod_bitmaps_globals.scales);
	/* (a Custom Edition map's are its own, which it forgets as it goes) */
	if (mod_bitmaps_globals.orders_found && !custom_edition_cache_tags_loaded())
		custom_edition_bitmaps_dispose();
	memset(&mod_bitmaps_globals, 0, sizeof(mod_bitmaps_globals));

	return;
}

unsigned long mod_bitmaps_builtin_extra_bytes(
	void)
{
	return mod_bitmaps_globals.builtin_extra_bytes;
}

boolean mod_bitmaps_contain(
	struct bitmap_data const *bitmap)
{
	return bitmap_of(bitmap) != NULL;
}

real mod_bitmaps_size_scale(
	struct bitmap_data const *bitmap)
{
	struct mod_bitmap const *made = bitmap ? bitmap_of(bitmap) : NULL;
	struct mod_bitmap_override const *override;
	long index;

	if (!made)
	{
		return 1.f;
	}
	/* (its sprites' ratio to the map's, the same for all of them, or with
	none its pages': what the HUD scales its placements by) */
	if (made->hud_scale > 0.f)
	{
		return made->hud_scale;
	}
	/* (sprites at other ratios: this page's own, as the map lays its
	sprites out on it) */
	override = override_get(made->tag_index);
	index = (long)(bitmap - made->bitmaps);
	if (override && index < override->map_group.bitmaps.count && bitmap->width > 0)
	{
		struct bitmap_data const *map_bitmap =
			TAG_BLOCK_GET_ELEMENT(&override->map_group.bitmaps, index, struct bitmap_data);

		return (real)map_bitmap->width / (real)bitmap->width;
	}

	return 1.f;
}

boolean mod_bitmaps_drawn(
	struct bitmap_data const *bitmap)
{
	return bitmap_of(bitmap) != NULL;
}

boolean mod_bitmaps_read(
	struct bitmap_data *bitmap,
	void *buffer)
{
	struct mod_bitmap *made = bitmap_of(bitmap);
	unsigned long size;
	unsigned long stamp[2];

	if (!made)
	{
		/* (the renderer keeps each address's channel order until it is told
		another: an Xbox map's bitmap where a mod's was has the Xbox's) */
		if (mod_bitmaps_globals.orders_found && !custom_edition_cache_tags_loaded())
			halo_custom_edition_texels_channels(buffer, _custom_edition_channels_xbox);
		return FALSE;
	}
	/* (a file changed since it was read is read again by mods_reload: until
	then its bitmaps are black) */
	if (!port_mods_path_stamp(made->path, &size, stamp) || size != made->file_size ||
		stamp[0] != made->stamp[0] || stamp[1] != made->stamp[1] ||
		!port_mods_path_read(made->path, made->pixel_data_offset + (unsigned long)bitmap->pixels_offset, buffer,
			(unsigned long)bitmap->pixels_size))
	{
		if (!mod_bitmaps_globals.read_failure_reported)
		{
			error(_error_silent, "mods: the pixels of %s cannot be read from %s (mods_reload reads it again)",
				tag_get_name(made->tag_index), made->path);
			mod_bitmaps_globals.read_failure_reported = TRUE;
		}
		memset(buffer, 0, (size_t)bitmap->pixels_size);
	}
	halo_custom_edition_texels_channels(
		buffer,
		!made->xbox_channels &&
		(mod_bitmaps_globals.orders_found || custom_edition_cache_tags_loaded()) ?
			(unsigned char)custom_edition_bitmap_channel_order(made->tag_index, (long)(bitmap - made->bitmaps)) :
			_custom_edition_channels_xbox);
	/* (on failure it logs, and the texture shows the pixels as read) */
	rasterizer_xbox_bitmap_rebuild_hardware_format(bitmap);

	return TRUE;
}
