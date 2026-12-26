/*
WORLD_RT_GAME.C

What display.ambient_occlusion "ray_traced"'s scene (world_rt.c) reads of
the game (world_rt.h's world_rt_source_*): the loaded structure BSP's
collision geometry, as world_scene.c fans it, and a definition's nodes'
collision geometry (the first permutation's BSP of each collision node, the
model's node of the same index, as the collision tests take them:
collision_models.c) and its bounding sphere. As drawn (debug.rt_render_geometry, by default),
the render meshes too (docs/rt-plan/1-geometry.md): the structure's, its
lightmaps' materials' surfaces over their compressed environment vertices,
sorted by the material's shader into opaque, alpha-tested and transparent
ones; and a definition's model's, its regions' permutations (the first, or
the object's own) at one level of detail for every view, read from the vertex and index buffers the game draws them from (as
object_mesh.c reads them), each vertex with its nodes. Read only;
render-only.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "models/model_definitions.h"
#include "objects/object_definitions.h"
#include "objects/object_types.h"
#include "game/players.h"
#include "physics/collision_bsp_definitions.h"
#include "physics/collision_model_definitions.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "shaders/shaders.h"
#include "scenario/scenario.h"
#include "shaders/shader_definitions.h"
#include "objects/objects.h"
#include "units/bipeds.h"
#include "units/biped_definitions.h"
#include "units/vehicles.h"
#include "items/projectiles.h"
#include "devices/devices.h"
#include "scenario/scenario_definitions.h"
#include "game/game.h"
#include "math/periodic_functions.h"
#include "structures/structure_bsp_definitions.h"
#include "physics/breakable_surfaces.h"
#include "effects/particles.h"
#include "effects/particle_systems.h"
#include "effects/contrails.h"
#include "effects/contrail_definitions.h"
#include "effects/material_effect_definitions.h"
#include "effects/weather_particle_systems.h"
#include "interface/first_person_weapons.h"
#include "tag_files/tag_groups.h"
#include "cache/cache_files.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_lookup.h"
#include "bitmaps/bitmaps.h"
#include "objects/widgets/light_volumes.h"
#include "objects/widgets/lightning.h"
#include "objects/widgets/widgets.h"
#include "camera/director.h"
#include "cutscene/cinematics.h"
#include "cache/texture_cache.h"
#include "game/game_globals.h"
#include "items/weapon_definitions.h"
#include "items/weapons.h"
#include "models/model_animation_definitions.h"
#include "view_fov.h"
#include "rasterizer/common/rasterizer_common.h"
#include "mods.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/xbox/rasterizer_xbox_pixel_shader.h"

#include "world_proxies_source.h"
#include "world_rt.h"
#include "world_scene.h"
#include "structure_bsp_cache.h"
#include "custom_edition_cache.h"
#include "mcc_cache.h"
#include "model_detail.h"
#include "render/render.h"
#include "render/render_particles.h"
#include "render/render_sprite.h"
#include "photo_mode.h"
#include "rasterizer/rasterizer_console_vars.h"
#include "lt_light_colour.h"
#include "../src/xgpu_coverage.h"
#include "../src/xgpu_stream.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

void platform_log(const char *format, ...);

/* (cache_files.c) */
boolean tag_index_is_group(long tag_index, long group_tag);
/* (mod_materials.c) a bitmap's mods' material maps (0 none) */
void mod_materials_maps(long base_map_tag_index, unsigned int *normal_map, unsigned int *orm_map);
/* (port/linux/src/xgpu_images.c) */
unsigned long xgpu_image_serial(unsigned int image);
/* (port/linux/src/d3d8_device.c) */
unsigned long halo_world_rt_vb_id(void const *vb_data);
/* (port/linux/src/xgpu_stream_encode.c) */
void xgpu_backend_world_rt_sim_agents(const void *agents, unsigned int count);
/* (source/game/players.c) */
extern boolean local_player_is_first_person(short local_player_index);

/* ---------- constants */

enum
{
	/* a shader's type (shaders.c's _shader_type_*) */
	_world_rt_shader_type_environment = 3,
	_world_rt_shader_type_model = 4,
	_world_rt_shader_type_transparent_generic = 5,
	_world_rt_shader_type_transparent_chicago = 6,
	_world_rt_shader_type_transparent_water = 7,
	_world_rt_shader_type_transparent_glass = 8,
	/* a transparent shader's flags and blend (rasterizer_xbox_transparent_
	geometry.c's): alpha-tested, a decal, two-sided; alpha-blended */
	_world_rt_shader_transparent_alpha_tested_bit = 0,
	_world_rt_shader_transparent_decal_bit = 1,
	_world_rt_shader_transparent_two_sided_bit = 2,
	_world_rt_framebuffer_blend_alpha_blend = 0,
	_world_rt_framebuffer_blend_multiply = 1,
	_world_rt_framebuffer_blend_double_multiply = 2,
	/* a transparent shader's first map's type (its type field: 2D, else a
	cube map) */
	_world_rt_transparent_first_map_2d = 0,
	/* shader_transparent_water's flags (rasterizer_xbox_water.c's) */
	_world_rt_shader_water_base_map_color_modulates_background_bit = 1,
	/* shader_environment's flags (rasterizer_xbox_environment.c's) */
	_world_rt_shader_environment_alpha_tested_bit = 0,
	_world_rt_shader_environment_bump_map_is_specular_mask_bit = 1,
	/* shader_model's (rasterizer_xbox_models.c's) */
	_world_rt_shader_model_two_sided_bit = 1,
	_world_rt_shader_model_not_alpha_tested_bit = 2,
	_world_rt_shader_model_alpha_blended_decal_bit = 3,
	/* a bitmap's type (bitmap_group.h's _bitmap_type_2d) */
	_world_rt_bitmap_type_2d = 0,
	_world_rt_bitmap_type_cube_map = 2,
};

/* ---------- structures */

/* (tag_schema_render.c's shader_environment_definition: what a hit reads) */
struct world_rt_shader_environment
{
	struct shader shader;
	word flags;
	short type;
	byte reserved2C[0x88 - 0x2C];
	struct tag_reference base_map;
	byte reserved98[0xB4 - 0x98];
	real primary_detail_map_scale;
	struct tag_reference primary_detail_map;
	byte reservedC8[0x124 - 0xC8];
	real bump_map_scale;
	struct tag_reference bump_map;
};

/* (and its shader_model_definition's) */
struct world_rt_shader_model
{
	struct shader shader;
	word flags;
	short type;
	byte reserved2C[0x70 - 0x2C];
	/* (its self-illumination: rasterizer_xbox_models.c's colour, its
	animation's bounds) */
	short self_illumination_color_source;
	short self_illumination_animation_function;
	real self_illumination_animation_period;
	real_rgb_color self_illumination_lower, self_illumination_upper;
	byte reserved90[0x9C - 0x90];
	real map_u_scale, map_v_scale;
	struct tag_reference base_map;
	byte reservedB4[0xBC - 0xB4];
	struct tag_reference multipurpose_map;
	byte reservedCC[0xD8 - 0xCC];
	real detail_map_scale;
	struct tag_reference detail_map;
};

/* (rasterizer_xbox_transparent_geometry.c's shader_transparent_generic and
_chicago, the same to their maps; and each one's map: its scales and
bitmap) */
struct world_rt_shader_transparent
{
	struct shader shader;
	byte numeric_counter_limit;
	byte flags;
	short type;
	short framebuffer_blend_function;
	byte reserved2E[0x54 - 0x2E];
	struct tag_block maps;
};

struct world_rt_transparent_generic_map
{
	word flags;
	word pad;
	real map_u_scale, map_v_scale;
	real map_u_offset, map_v_offset;
	real map_rotation;
	real mipmap_bias;
	struct tag_reference map;
	byte reserved2C[0x64 - 0x2C];
};

struct world_rt_transparent_chicago_map
{
	byte reserved00[0x54];
	real map_u_scale, map_v_scale;
	byte reserved5C[0x6C - 0x5C];
	struct tag_reference map;
	byte reserved7C[0xDC - 0x7C];
};

/* (tag_schema_render.c's shader_transparent_glass_definition, to its tint
map; and shader_transparent_water_definition, to its tints) */
struct world_rt_shader_glass
{
	struct shader shader;
	word flags;
	short pad2A;
	byte reserved2C[0x54 - 0x2C];
	real_rgb_color tint_color;
	real tint_map_scale;
	struct tag_reference tint_map;
};

struct world_rt_shader_water
{
	struct shader shader;
	word flags;
	short type;
	byte reserved2C[0x4C - 0x2C];
	struct tag_reference base_map;
	byte reserved5C[0x6C - 0x5C];
	real_argb_color view_perpendicular_tint_color;
	real_argb_color view_parallel_tint_color;
};

typedef char verify_world_rt_shader_glass_tint_map[offsetof(struct world_rt_shader_glass, tint_map) == 0x64 ? 1 : -1];
typedef char verify_world_rt_shader_water_base_map[offsetof(struct world_rt_shader_water, base_map) == 0x4C ? 1 : -1];
typedef char verify_world_rt_shader_water_tints[
	offsetof(struct world_rt_shader_water, view_parallel_tint_color) == 0x7C ? 1 : -1];
typedef char verify_world_rt_shader_transparent_maps[offsetof(struct world_rt_shader_transparent, maps) == 0x54 ? 1 : -1];
typedef char verify_world_rt_shader_transparent_blend[
	offsetof(struct world_rt_shader_transparent, framebuffer_blend_function) == 0x2C ? 1 : -1];
typedef char verify_world_rt_transparent_generic_map[sizeof(struct world_rt_transparent_generic_map) == 0x64 ? 1 : -1];
typedef char verify_world_rt_transparent_generic_map_map[
	offsetof(struct world_rt_transparent_generic_map, map) == 0x1C ? 1 : -1];
typedef char verify_world_rt_transparent_chicago_map[sizeof(struct world_rt_transparent_chicago_map) == 0xDC ? 1 : -1];

/* (rasterizer_geometry.c's environment_vertex_compressed) */
struct environment_vertex_compressed_layout
{
	real_point3d position;
	unsigned long normal, binormal, tangent;
	real_point2d texcoord;
};

typedef char verify_world_rt_shader_environment_base_map[
	offsetof(struct world_rt_shader_environment, base_map) == 0x88 ? 1 : -1];
typedef char verify_world_rt_shader_environment_detail_map[
	offsetof(struct world_rt_shader_environment, primary_detail_map) == 0xB8 ? 1 : -1];
typedef char verify_world_rt_shader_environment_bump_map[
	offsetof(struct world_rt_shader_environment, bump_map) == 0x128 ? 1 : -1];
typedef char verify_world_rt_shader_model_self_illumination[
	offsetof(struct world_rt_shader_model, self_illumination_lower) == 0x78 ? 1 : -1];
typedef char verify_world_rt_shader_model_base_map[offsetof(struct world_rt_shader_model, base_map) == 0xA4 ? 1 : -1];
typedef char verify_world_rt_shader_model_multipurpose_map[
	offsetof(struct world_rt_shader_model, multipurpose_map) == 0xBC ? 1 : -1];
typedef char verify_world_rt_shader_model_detail_map[offsetof(struct world_rt_shader_model, detail_map) == 0xDC ? 1 : -1];
typedef char verify_world_rt_environment_vertex[sizeof(struct environment_vertex_compressed_layout) == 32 ? 1 : -1];

/* this build's model geometry and part (models.c's, as object_mesh.c has
them: no header declares them) */
struct world_rt_model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct world_rt_model_part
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

struct world_rt_model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

typedef char verify_world_rt_model_part[sizeof(struct world_rt_model_part) == 0x68 ? 1 : -1];

enum
{
	/* (models.c's) a part not drawn; one whose vertices name its own nodes */
	_world_rt_model_part_stripped_bit = 0,
	_world_rt_model_part_local_nodes_bit = 1,
	/* the levels of detail (models.c's NUMBER_OF_DETAIL_LEVELS_PER_MODEL) */
	_world_rt_model_detail_levels = 5,
};

/* an object's size on the screen, as its level of detail is chosen
(source/render/render_objects.c) */
real render_objects_port_level_of_detail_pixels(long object_index);

/* ---------- private code */

/* a compressed normal (rasterizer_geometry.c's) as three floats */
static void unpacked(unsigned long compressed, float out[3])
{
	union real_vector3d vector = uncompress_int32_to_real_vector3d(compressed);

	out[0] = vector.i;
	out[1] = vector.j;
	out[2] = vector.k;
}

/* a tag reference's map, its first bitmap (none: NONE) */
static void map_of(struct tag_reference const *reference, struct world_rt_source_map *map)
{
	map->bitmap = reference->index;
	map->index = 0;
}

/* a transparent shader drawn as a cutout (a tree's leaves, a fence's
card): shader_transparent_generic or _chicago, alpha-tested and blended
by alpha, not a decal, with a first map; its first map's bitmap and
scales into material (NULL: not one) */
static boolean shader_cutout(struct shader const *shader, struct world_rt_source_material *material)
{
	struct world_rt_shader_transparent const *transparent = (void const *)shader;
	struct tag_reference const *map;
	real u_scale, v_scale;

	if (!shader || (shader->base.type != _world_rt_shader_type_transparent_generic &&
		shader->base.type != _world_rt_shader_type_transparent_chicago) ||
		!TEST_FLAG(transparent->flags, _world_rt_shader_transparent_alpha_tested_bit) ||
		TEST_FLAG(transparent->flags, _world_rt_shader_transparent_decal_bit) ||
		transparent->framebuffer_blend_function != _world_rt_framebuffer_blend_alpha_blend ||
		transparent->maps.count <= 0 || !transparent->maps.address)
	{
		return FALSE;
	}
	if (shader->base.type == _world_rt_shader_type_transparent_generic)
	{
		struct world_rt_transparent_generic_map const *first = transparent->maps.address;

		map = &first->map;
		u_scale = first->map_u_scale;
		v_scale = first->map_v_scale;
	}
	else
	{
		struct world_rt_transparent_chicago_map const *first = transparent->maps.address;

		map = &first->map;
		u_scale = first->map_u_scale;
		v_scale = first->map_v_scale;
	}
	if (map->index == NONE)
		return FALSE;
	if (material)
	{
		map_of(map, &material->maps[WORLD_RT_MAP_BASE]);
		material->flags |= WORLD_RT_MATERIAL_ALPHA_TESTED;
		if (TEST_FLAG(transparent->flags, _world_rt_shader_transparent_two_sided_bit))
			material->flags |= WORLD_RT_MATERIAL_TWO_SIDED;
		material->alpha_map = WORLD_RT_MAP_BASE;
		material->alpha_scale[0] = u_scale != 0.0f ? u_scale : 1.0f;
		material->alpha_scale[1] = v_scale != 0.0f ? v_scale : 1.0f;
	}
	return TRUE;
}

/* whether a transparent shader is drawn adding to the frame (blend 3, add, or
blend 7, alpha_multiply_add, as Halo's hologram shaders use) with a first map;
with material, that map as its base, at its scale, white self-illumination,
transparent: an object's glow (world_rt.c's GLOW instances) */
#define WORLD_RT_FRAMEBUFFER_BLEND_ADD 3
#define WORLD_RT_FRAMEBUFFER_BLEND_ALPHA_MULTIPLY_ADD 7
/* unused bit in glow->map_flags (bits 0..11 are point/u-clamp/v-clamp for maps 0..3) */
#define WORLD_RT_GLOW_FLAG_ALPHA_MULTIPLY_ADD (1u << 12)

static boolean additive_map(struct shader const *shader, struct world_rt_source_material *material)
{
	struct world_rt_shader_transparent const *transparent = (void const *)shader;
	struct tag_reference const *map;
	real u_scale, v_scale;

	if (!shader || (shader->base.type != _world_rt_shader_type_transparent_generic &&
		shader->base.type != _world_rt_shader_type_transparent_chicago) ||
		(transparent->framebuffer_blend_function != WORLD_RT_FRAMEBUFFER_BLEND_ADD &&
			transparent->framebuffer_blend_function != WORLD_RT_FRAMEBUFFER_BLEND_ALPHA_MULTIPLY_ADD) ||
		transparent->maps.count <= 0 || !transparent->maps.address)
	{
		return FALSE;
	}
	if (shader->base.type == _world_rt_shader_type_transparent_generic)
	{
		struct world_rt_transparent_generic_map const *first = transparent->maps.address;

		map = &first->map;
		u_scale = first->map_u_scale;
		v_scale = first->map_v_scale;
	}
	else
	{
		struct world_rt_transparent_chicago_map const *first = transparent->maps.address;

		map = &first->map;
		u_scale = first->map_u_scale;
		v_scale = first->map_v_scale;
	}
	if (map->index == NONE)
		return FALSE;
	if (material)
	{
		map_of(map, &material->maps[WORLD_RT_MAP_BASE]);
		material->flags |= WORLD_RT_MATERIAL_TRANSPARENT;
		/* (drawn from both sides: it adds its glow seen from either, so it
		emits toward both) */
		if (TEST_FLAG(transparent->flags, _world_rt_shader_transparent_two_sided_bit))
			material->flags |= WORLD_RT_MATERIAL_TWO_SIDED;
		material->alpha_scale[0] = u_scale != 0.0f ? u_scale : 1.0f;
		material->alpha_scale[1] = v_scale != 0.0f ? v_scale : 1.0f;
	}
	return TRUE;
}

/* a generic or chicago shader's first map: its bitmap and scales (FALSE:
none, or another shader's) */
static boolean transparent_first_map(struct shader const *shader, struct tag_reference const **map, real *u_scale,
	real *v_scale)
{
	struct world_rt_shader_transparent const *transparent = (void const *)shader;

	if (!shader || (shader->base.type != _world_rt_shader_type_transparent_generic &&
		shader->base.type != _world_rt_shader_type_transparent_chicago) ||
		transparent->maps.count <= 0 || !transparent->maps.address)
	{
		return FALSE;
	}
	if (shader->base.type == _world_rt_shader_type_transparent_generic)
	{
		struct world_rt_transparent_generic_map const *first = transparent->maps.address;

		*map = &first->map;
		*u_scale = first->map_u_scale;
		*v_scale = first->map_v_scale;
	}
	else
	{
		struct world_rt_transparent_chicago_map const *first = transparent->maps.address;

		*map = &first->map;
		*u_scale = first->map_u_scale;
		*v_scale = first->map_v_scale;
	}
	return (*map)->index != NONE;
}

/* a transmission word (world_rt.h's WORLD_RT_TRANSMISSION_*) of a colour
and mode (its bytes the encoding's range, 0 to 255 / 127) */
static unsigned int transmission_word(real red, real green, real blue, unsigned int mode)
{
	real const rgb[3] = { red, green, blue };
	unsigned int word = mode << WORLD_RT_TRANSMISSION_MODE_SHIFT;
	int channel;

	for (channel = 0; channel < 3; channel++)
	{
		real c = rgb[channel] * WORLD_RT_TRANSMISSION_SCALE + 0.5f;

		word |= (unsigned int)(c < 0.0f ? 0.0f : c > 255.0f ? 255.0f : c) << (8 * channel);
	}
	return word;
}

/* how much light a transparent shader lets through, as the game draws it
over what is behind it (the scene's rays pass its surfaces tinted so:
world_rt.h's WORLD_RT_TRANSMISSION_*), into material (NULL: whether it
has one): glass, its tint pass (rasterizer_xbox_transparent_geometry.c:
the frame times its tint colour times its tint map at the tint map's
scale, where it has either); water, its base map's colour where its
"base map color modulates background" flag is set (rasterizer_xbox_water.c:
the frame times the base map, at the vertices' coordinates); a generic or
chicago shader by its framebuffer blend on its first map (a 2D one):
multiply, the frame times its colour; double multiply, twice that. FALSE
where it blocks nothing (the adding blends, subtract, min and max; plasma
and meter; a cube first map, which a hit's 2D maps cannot read), so it is
left out; and an alpha-blended sheet (b30's waves, a30's waterfalls and
river top): a thin layer of foam or spray whose drawn alpha comes from
maps that scroll, so 1 less its static first map's alpha laid a fixed,
mottled shadow under the moving foam (#1834). Bungie's lightmap tool cast
none from them either: its lightmaps under b30's waves have 0.99 of the
light beside them, under a30's waterfalls 1.02 */
static boolean material_transmission(struct shader const *shader, struct world_rt_source_material *material)
{
	struct tag_reference const *map = NULL;
	real u_scale = 1.0f, v_scale = 1.0f;
	unsigned int word;

	if (!shader)
		return FALSE;
	if (shader->base.type == _world_rt_shader_type_transparent_glass)
	{
		struct world_rt_shader_glass const *glass = (void const *)shader;

		if (glass->tint_map.index == NONE && glass->tint_color.red == 0.0f && glass->tint_color.green == 0.0f &&
			glass->tint_color.blue == 0.0f)
		{
			return FALSE;
		}
		map = &glass->tint_map;
		u_scale = v_scale = glass->tint_map_scale;
		word = transmission_word(glass->tint_color.red, glass->tint_color.green, glass->tint_color.blue,
			WORLD_RT_TRANSMISSION_COLOUR);
	}
	else if (shader->base.type == _world_rt_shader_type_transparent_water)
	{
		struct world_rt_shader_water const *water = (void const *)shader;

		if (!TEST_FLAG(water->flags, _world_rt_shader_water_base_map_color_modulates_background_bit) ||
			water->base_map.index == NONE)
		{
			return FALSE;
		}
		map = &water->base_map;
		word = transmission_word(1.0f, 1.0f, 1.0f, WORLD_RT_TRANSMISSION_COLOUR);
	}
	else
	{
		struct world_rt_shader_transparent const *transparent = (void const *)shader;

		if (!transparent_first_map(shader, &map, &u_scale, &v_scale) ||
			transparent->type != _world_rt_transparent_first_map_2d)
		{
			return FALSE;
		}
		/* (a scale of 0 is 1, as the cutouts' first map has it: shader_cutout) */
		if (u_scale == 0.0f)
			u_scale = 1.0f;
		if (v_scale == 0.0f)
			v_scale = 1.0f;
		switch (transparent->framebuffer_blend_function)
		{
		case _world_rt_framebuffer_blend_multiply:
			word = transmission_word(1.0f, 1.0f, 1.0f, WORLD_RT_TRANSMISSION_COLOUR);
			break;
		case _world_rt_framebuffer_blend_double_multiply:
			word = transmission_word(2.0f, 2.0f, 2.0f, WORLD_RT_TRANSMISSION_COLOUR);
			break;
		default:
			return FALSE;
		}
	}
	if (material)
	{
		map_of(map, &material->maps[WORLD_RT_MAP_BASE]);
		material->alpha_map = WORLD_RT_MAP_BASE;
		material->alpha_scale[0] = u_scale;
		material->alpha_scale[1] = v_scale;
		material->transmission = word;
	}
	return TRUE;
}

/* ---------- its reflection (the light transport's: where a reflection
ray is worth its cost, the old light pass): shader_environment's specular and
reflection blocks (rt_lights_materials.c's rtlm_environment_specular,
_reflection: the specular brightness at 0x290, its tint head-on and at
grazing view at 0x2A8, 0x2B4; the reflection's brightness head-on and at
grazing view at 0x2F4, 0x2F8), shader_model's (its brightness and tint
head-on and at grazing view at 0x144 to 0x160) */
#define WORLD_RT_ENVIRONMENT_SPECULAR_BRIGHTNESS 0x290
#define WORLD_RT_ENVIRONMENT_SPECULAR_PERPENDICULAR 0x2A8
#define WORLD_RT_ENVIRONMENT_SPECULAR_PARALLEL 0x2B4
#define WORLD_RT_ENVIRONMENT_REFLECTION_PERPENDICULAR 0x2F4
#define WORLD_RT_ENVIRONMENT_REFLECTION_PARALLEL 0x2F8
#define WORLD_RT_MODEL_REFLECTION_PERPENDICULAR 0x144
#define WORLD_RT_MODEL_REFLECTION_PARALLEL 0x154

static float shader_real(void const *shader, int offset)
{
	float value;

	memcpy(&value, (char const *)shader + offset, sizeof(value));
	return value == value ? value : 0.0f;
}

static float shader_luminance(void const *shader, int offset)
{
	return 0.2126f * shader_real(shader, offset) + 0.7152f * shader_real(shader, offset + 4) +
		0.0722f * shader_real(shader, offset + 8);
}

/* a strength as the flags carry it (x 128, 0 to 255) */
static unsigned long reflection_byte(float strength)
{
	float scaled = strength * 128.0f + 0.5f;

	return scaled <= 0.0f ? 0ul : scaled >= 255.0f ? 255ul : (unsigned long)scaled;
}

/* its roughness (the light transport's GGX: ~/dev/rt2-realtime-design.md
section 10), derived from the shader's own data where it reflects, as Halo
has no roughness: the stronger the reflection, the smoother (a strength of
1 or more is a polished floor, a faint one a dull coat); an environment's
"extra shiny" specular smoother still, its flat cube map (an unbumped
mirror floor) smoother, its bumped radiosity rougher, a dynamic mirror a
mirror; a model's (Halo's model cube maps are a soft environment) between
0.2 and 0.5. The code in the flags' bits (XGPU_WORLD_RT_MATERIAL_ROUGHNESS_*,
k x 0.02) */
#define WORLD_RT_ENVIRONMENT_SPECULAR_FLAGS 0x27C
#define WORLD_RT_ENVIRONMENT_SPECULAR_EXTRA_SHINY 0x2
#define WORLD_RT_ENVIRONMENT_REFLECTION_FLAGS 0x2D0
#define WORLD_RT_ENVIRONMENT_REFLECTION_TYPE 0x2D2
#define WORLD_RT_ENVIRONMENT_REFLECTION_DYNAMIC_MIRROR 0x1
#define WORLD_RT_ENVIRONMENT_REFLECTION_FLAT 1
#define WORLD_RT_ENVIRONMENT_REFLECTION_BUMPED_RADIOSITY 2
#define WORLD_RT_ROUGHNESS_STEP 0.02f

static short shader_short(void const *shader, int offset)
{
	short value;

	memcpy(&value, (char const *)shader + offset, sizeof(value));
	return value;
}

static unsigned long material_roughness(struct shader const *shader, float strength)
{
	float s = strength < 0.0f ? 0.0f : strength > 1.0f ? 1.0f : strength, roughness;
	long code;

	if (shader->base.type == _world_rt_shader_type_environment)
	{
		unsigned short specular_flags = (unsigned short)shader_short(shader, WORLD_RT_ENVIRONMENT_SPECULAR_FLAGS);
		unsigned short reflection_flags = (unsigned short)shader_short(shader, WORLD_RT_ENVIRONMENT_REFLECTION_FLAGS);
		short type = shader_short(shader, WORLD_RT_ENVIRONMENT_REFLECTION_TYPE);

		roughness = 0.45f - 0.35f * s;
		if (specular_flags & WORLD_RT_ENVIRONMENT_SPECULAR_EXTRA_SHINY)
			roughness -= 0.08f;
		if (type == WORLD_RT_ENVIRONMENT_REFLECTION_FLAT)
			roughness -= 0.05f;
		else if (type == WORLD_RT_ENVIRONMENT_REFLECTION_BUMPED_RADIOSITY)
			roughness += 0.1f;
		if (reflection_flags & WORLD_RT_ENVIRONMENT_REFLECTION_DYNAMIC_MIRROR)
			roughness = 0.02f;
		roughness = roughness < 0.02f ? 0.02f : roughness > 0.6f ? 0.6f : roughness;
	}
	else
	{
		roughness = 0.5f - 0.3f * s;
	}
	code = (long)(roughness / WORLD_RT_ROUGHNESS_STEP + 0.5f);
	code = code < 1 ? 1 : code > WORLD_RT_MATERIAL_ROUGHNESS_MASK ? WORLD_RT_MATERIAL_ROUGHNESS_MASK : code;
	return (unsigned long)code << WORLD_RT_MATERIAL_ROUGHNESS_SHIFT;
}

/* (shader_transparent_glass's reflection: its type, its colours head-on and
at grazing view (real_argb_color, brightness first), its cube map's tag
index: rasterizer_xbox_transparent_geometry.c's
shader_transparent_glass_definition) */
#define WORLD_RT_GLASS_REFLECTION_TYPE 0x8A
#define WORLD_RT_GLASS_REFLECTION_DYNAMIC_MIRROR 2
#define WORLD_RT_GLASS_REFLECTION_PERPENDICULAR 0x8C
#define WORLD_RT_GLASS_REFLECTION_PARALLEL 0x9C
#define WORLD_RT_GLASS_REFLECTION_MAP_INDEX (0xAC + 12)

static void material_reflection(struct shader const *shader, struct world_rt_source_material *material)
{
	float perpendicular, parallel;

	if (shader->base.type == _world_rt_shader_type_environment)
	{
		float brightness = shader_real(shader, WORLD_RT_ENVIRONMENT_SPECULAR_BRIGHTNESS);

		perpendicular = brightness * shader_luminance(shader, WORLD_RT_ENVIRONMENT_SPECULAR_PERPENDICULAR) *
			shader_real(shader, WORLD_RT_ENVIRONMENT_REFLECTION_PERPENDICULAR);
		parallel = brightness * shader_luminance(shader, WORLD_RT_ENVIRONMENT_SPECULAR_PARALLEL) *
			shader_real(shader, WORLD_RT_ENVIRONMENT_REFLECTION_PARALLEL);
		if (TEST_FLAG(((struct world_rt_shader_environment const *)shader)->flags,
			_world_rt_shader_environment_bump_map_is_specular_mask_bit))
			material->flags |= WORLD_RT_MATERIAL_MASK_BUMP;
	}
	else if (shader->base.type == _world_rt_shader_type_model)
	{
		perpendicular = shader_real(shader, WORLD_RT_MODEL_REFLECTION_PERPENDICULAR) *
			shader_luminance(shader, WORLD_RT_MODEL_REFLECTION_PERPENDICULAR + 4);
		parallel = shader_real(shader, WORLD_RT_MODEL_REFLECTION_PARALLEL) *
			shader_luminance(shader, WORLD_RT_MODEL_REFLECTION_PARALLEL + 4);
		material->flags |= WORLD_RT_MATERIAL_MASK_MULTIPURPOSE;
	}
	else if (shader->base.type == _world_rt_shader_type_transparent_glass)
	{
		/* (glass: its reflection pass's colours head-on and at grazing view,
		each its brightness (alpha) times its colour's luminance, where the
		game draws the pass: a reflection map, or the ray-traced lighting's
		own mirror ray, and a brightness; lt2's traced glass reads them,
		lt/lt2_glass.comp. A mirror's, roughness none) */
		long reflection_map;

		memcpy(&reflection_map, (char const *)shader + WORLD_RT_GLASS_REFLECTION_MAP_INDEX, sizeof(reflection_map));
		perpendicular = shader_real(shader, WORLD_RT_GLASS_REFLECTION_PERPENDICULAR) *
			shader_luminance(shader, WORLD_RT_GLASS_REFLECTION_PERPENDICULAR + 4);
		parallel = shader_real(shader, WORLD_RT_GLASS_REFLECTION_PARALLEL) *
			shader_luminance(shader, WORLD_RT_GLASS_REFLECTION_PARALLEL + 4);
		if (reflection_map == NONE && shader_short(shader, WORLD_RT_GLASS_REFLECTION_TYPE) !=
			WORLD_RT_GLASS_REFLECTION_DYNAMIC_MIRROR)
			perpendicular = parallel = 0.0f;
		material->flags |= reflection_byte(perpendicular) << WORLD_RT_MATERIAL_REFLECTION_PERPENDICULAR_SHIFT |
			reflection_byte(parallel) << WORLD_RT_MATERIAL_REFLECTION_PARALLEL_SHIFT;
		if (perpendicular > 0.0f || parallel > 0.0f)
			material->flags |= 1ul << WORLD_RT_MATERIAL_ROUGHNESS_SHIFT;
		return;
	}
	else
		return;
	material->flags |= reflection_byte(perpendicular) << WORLD_RT_MATERIAL_REFLECTION_PERPENDICULAR_SHIFT |
		reflection_byte(parallel) << WORLD_RT_MATERIAL_REFLECTION_PARALLEL_SHIFT;
	if (perpendicular > 0.0f || parallel > 0.0f)
		material->flags |= material_roughness(shader, perpendicular > parallel ? perpendicular : parallel);
}

/* a shader as a render mesh's material: its type and flags, its maps, and
what its alpha test tests (rasterizer_xbox_environment.c: an alpha-tested
environment's bump map's alpha; rasterizer_xbox_models.c: a model's base
map's, unless it is not alpha-tested; both above 0x7F) */
static void material_describe(long shader_index, struct world_rt_source_material *material)
{
	struct shader const *shader = shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(shader_index) : NULL;
	int map;

	memset(material, 0, sizeof(*material));
	material->shader = shader_index;
	material->region = -1;
	material->alpha_map = -1;
	material->alpha_cutoff = 127.0f / 255.0f;
	material->alpha_scale[0] = material->alpha_scale[1] = material->detail_scale = 1.0f;
	for (map = 0; map < WORLD_RT_MAPS; map++)
	{
		material->maps[map].bitmap = NONE;
		material->maps[map].index = 0;
	}
	if (!shader)
		return;
	material->kind = (unsigned long)shader->base.type;
	if (shader->base.type == _world_rt_shader_type_environment)
	{
		struct world_rt_shader_environment const *environment = (void const *)shader;

		map_of(&environment->base_map, &material->maps[WORLD_RT_MAP_BASE]);
		map_of(&environment->primary_detail_map, &material->maps[WORLD_RT_MAP_DETAIL]);
		map_of(&environment->bump_map, &material->maps[WORLD_RT_MAP_BUMP]);
		material->detail_scale = environment->primary_detail_map_scale > 0.0f ? environment->primary_detail_map_scale :
			1.0f;
		if (TEST_FLAG(environment->flags, _world_rt_shader_environment_alpha_tested_bit))
		{
			material->flags |= WORLD_RT_MATERIAL_ALPHA_TESTED;
			material->alpha_map = TEST_FLAG(environment->flags, _world_rt_shader_environment_bump_map_is_specular_mask_bit) ?
				WORLD_RT_MAP_BASE : WORLD_RT_MAP_BUMP;
			if (material->alpha_map == WORLD_RT_MAP_BUMP && environment->bump_map_scale > 0.0f)
				material->alpha_scale[0] = material->alpha_scale[1] = environment->bump_map_scale;
		}
	}
	else if (shader->base.type == _world_rt_shader_type_model)
	{
		struct world_rt_shader_model const *model = (void const *)shader;

		map_of(&model->base_map, &material->maps[WORLD_RT_MAP_BASE]);
		map_of(&model->multipurpose_map, &material->maps[WORLD_RT_MAP_MULTIPURPOSE]);
		map_of(&model->detail_map, &material->maps[WORLD_RT_MAP_DETAIL]);
		material->detail_scale = model->detail_map_scale > 0.0f ? model->detail_map_scale : 1.0f;
		material->alpha_scale[0] = model->map_u_scale != 0.0f ? model->map_u_scale : 1.0f;
		material->alpha_scale[1] = model->map_v_scale != 0.0f ? model->map_v_scale : 1.0f;
		if (TEST_FLAG(model->flags, _world_rt_shader_model_two_sided_bit))
			material->flags |= WORLD_RT_MATERIAL_TWO_SIDED;
		/* (its self-illumination's colour, the middle of its animation's
		bounds, RGBA8 with alpha 255 where it glows: masked by the
		multipurpose map's green, the old light pass's glow) */
		{
			real_rgb_color const *lower = &model->self_illumination_lower, *upper = &model->self_illumination_upper;
			float rgb[3];
			int channel;

			rgb[0] = 0.5f * (lower->red + upper->red);
			rgb[1] = 0.5f * (lower->green + upper->green);
			rgb[2] = 0.5f * (lower->blue + upper->blue);
			if (model->multipurpose_map.index != NONE &&
				(rgb[0] + rgb[1] + rgb[2] > 1.0f / 255.0f || model->self_illumination_color_source != 0))
			{
				material->self_illumination = 0xFF000000u;
				for (channel = 0; channel < 3; channel++)
				{
					float c = rgb[channel] < 0.0f ? 0.0f : rgb[channel] > 1.0f ? 1.0f : rgb[channel];

					material->self_illumination |= (unsigned int)(c * 255.0f + 0.5f) << (8 * channel);
				}
			}
		}
		if (!TEST_FLAG(model->flags, _world_rt_shader_model_not_alpha_tested_bit))
		{
			material->flags |= WORLD_RT_MATERIAL_ALPHA_TESTED;
			material->alpha_map = WORLD_RT_MAP_BASE;
		}
	}
	/* (a transparent one drawn as a cutout: its first map's alpha tested;
	else the light it lets through) */
	else if (!shader_cutout(shader, material))
	{
		material->flags |= WORLD_RT_MATERIAL_TRANSPARENT;
		material_transmission(shader, material);
	}
	material_reflection(shader, material);
	/* (the mods' material maps of its base map: docs/mods.md) */
	if (material->maps[WORLD_RT_MAP_BASE].bitmap != NONE)
		mod_materials_maps(material->maps[WORLD_RT_MAP_BASE].bitmap, &material->normal_image, &material->orm_image);
}

/* a structure material's surfaces' kind (world_rt.h's WORLD_RT_SURFACES_*;
-1 none: no shader). A BSP material that is not a shader_environment is a
transparent one (water, glass, chicago, generic, plasma, meter); traced
(the scene's), one that blocks nothing (material_transmission) is none,
*left_out set */
static int material_surfaces(struct structure_material const *material, boolean traced, boolean *left_out)
{
	struct shader const *shader;

	*left_out = FALSE;

	if (material->shader.index == NONE || !tag_index_is_group(material->shader.index, SHADER_DEFINITION_TAG))
		return -1;
	shader = shader_definition_get(material->shader.index);
	if (!shader)
		return -1;
	if (shader->base.type != _world_rt_shader_type_environment)
	{
		if (shader_cutout(shader, NULL))
			return WORLD_RT_SURFACES_ALPHA_TESTED;
		*left_out = traced && !material_transmission(shader, NULL);
		return *left_out ? -1 : WORLD_RT_SURFACES_TRANSPARENT;
	}
	return TEST_FLAG(((struct world_rt_shader_environment const *)shader)->flags,
		_world_rt_shader_environment_alpha_tested_bit) ? WORLD_RT_SURFACES_ALPHA_TESTED : WORLD_RT_SURFACES_OPAQUE;
}

/* a tag that is a model (not an object's definition: the first-person
weapon's and hands', world_rt_source_first_person) */
static boolean definition_is_model(long definition)
{
	return tag_index_is_group(definition, MODELS_GROUP_TAG) || tag_index_is_group(definition, 'mod2');
}

/* a definition's object definition (NULL none: a model itself, or an index
that is not a loaded object's tag, which tag_get would halt on) */
static struct object_definition const *definition_object(long definition)
{
	if (definition == NONE || !tag_index_is_group(definition, OBJECT_DEFINITION_TAG))
		return NULL;
	return object_definition_get(definition);
}

/* a definition's model: a model itself (the first-person weapon's and
hands') or an object's (NULL none, or not a loaded model's tag) */
static struct model const *definition_model(long definition)
{
	struct object_definition const *object_definition;

	if (definition == NONE)
		return NULL;
	if (definition_is_model(definition))
		return model_definition_get(definition);
	object_definition = definition_object(definition);
	if (!object_definition || !definition_is_model(object_definition->object.model.index))
		return NULL;
	return model_definition_get(object_definition->object.model.index);
}

/* a definition's collision model (NULL none: a model itself, the
first-person weapon's or hands', has none) */
static struct collision_model const *definition_collision_model(long definition)
{
	struct object_definition const *object_definition;

	if (definition == NONE || definition_is_model(definition))
		return NULL;
	object_definition = definition_object(definition);
	if (!object_definition || !tag_index_is_group(object_definition->object.collision_model.index,
			'coll'))
		return NULL;
	return collision_model_definition_get(object_definition->object.collision_model.index);
}

/* a collision model's node's BSP of a permutation (NULL none) */
static struct collision_bsp const *node_collision_bsp(struct collision_model const *collision_model, short node_index,
	short permutation)
{
	struct collision_node const *collision_node;

	if (!collision_model || !collision_model->nodes.address || node_index < 0 ||
		node_index >= collision_model->nodes.count)
	{
		return NULL;
	}
	collision_node = TAG_BLOCK_GET_ELEMENT(&collision_model->nodes, node_index, struct collision_node);
	if (!collision_node->bsps.address || permutation < 0 || permutation >= collision_node->bsps.count)
		return NULL;
	return TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, permutation, struct collision_bsp);
}

/* ---------- public code */

short world_rt_source_bsp(void)
{
	return global_scenario_try_and_get() && global_collision_bsp ? global_structure_bsp_index : NONE;
}

short world_rt_source_bsp_count(void)
{
	struct scenario const *scenario = global_scenario_try_and_get();

	if (!scenario || !scenario->structure_bsp_references.address || scenario->structure_bsp_references.count <= 0)
		return 0;
	return (short)MIN(scenario->structure_bsp_references.count, MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO);
}

/* translates a pointer from an inactive cached BSP's copy into view->bytes,
or passes an active BSP's pointer through unchanged (NULL if invalid or out of
bounds) */
static void const *bsp_ptr(struct structure_bsp_cache_view const *view, int cached, void const *address, long count,
	unsigned long element_size)
{
	if (!address || count < 0)
		return NULL;
	if (!cached)
		return address;
	return structure_bsp_cache_view_at(view, address, count, element_size);
}

/* resolves either the active BSP (global_structure_bsp_get) or an inactive
BSP's cached copy (structure_bsp_cache_view_get; for Custom Edition maps, also
looks up its kept compressed vertices, returning NULL if not kept) */
static struct structure_bsp const *structure_bsp_resolve(short bsp_index, struct structure_bsp_cache_view *view,
	int *cached_out, byte const **ce_vertices, unsigned long *ce_size)
{
	struct scenario const *scenario;
	struct scenario_structure_bsp_reference const *reference;

	memset(view, 0, sizeof(*view));
	*cached_out = 0;
	if (ce_vertices)
		*ce_vertices = NULL;
	if (ce_size)
		*ce_size = 0;
	if (bsp_index < 0)
		return NULL;
	if (bsp_index == world_rt_source_bsp())
		return global_structure_bsp_get();
	scenario = global_scenario_try_and_get();
	if (!scenario || !scenario->structure_bsp_references.address || bsp_index >= scenario->structure_bsp_references.count ||
		bsp_index >= MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
		return NULL;
	reference = TAG_BLOCK_GET_ELEMENT(&scenario->structure_bsp_references, bsp_index,
		struct scenario_structure_bsp_reference);
	if (!structure_bsp_cache_view_get(reference, view))
		return NULL;
	if (custom_edition_cache_tags_loaded())
	{
		unsigned long kept_size = 0;
		byte const *kept = custom_edition_structure_bsp_kept_vertices(reference->structure_bsp.index, &kept_size);

		if (!kept)
			return NULL;
		if (ce_vertices)
			*ce_vertices = kept;
		if (ce_size)
			*ce_size = kept_size;
	}
	*cached_out = 1;
	return view->bsp;
}

long world_rt_source_structure(short bsp_index, float *triangles, long maximum)
{
	struct world_scene_triangles found;
	long count;

	if (!world_scene_static_triangles(bsp_index, &found))
		return 0;
	count = found.count;
	if (triangles)
	{
		count = MIN(count, maximum);
		if (count > 0)
			memcpy(triangles, found.positions, (size_t)count * 9 * sizeof(float));
	}
	world_scene_triangles_free(&found);
	return count;
}

enum { STRUCTURE_MESH_TRACED, STRUCTURE_MESH_ALL, STRUCTURE_MESH_LEFT_OUT };
/* (structure_mesh's pane: every material but the breakable panes', the
structure's own; every material, the panes' too) */
#define STRUCTURE_MESH_NO_PANES (-2)
#define STRUCTURE_MESH_EVERY (-1)

static long structure_mesh(short bsp_index, struct world_rt_source_mesh *mesh, int mode, short pane);

/* a structure material's breakable pane: its breakable surface's index, one
the game can break (NONE: none, or one past the breakable surfaces' flags,
which breakable_surface_extant holds whole for good: the structure's own) */
static short structure_material_pane(struct structure_bsp const *structure_bsp,
	struct structure_material const *material)
{
	short pane = material->breakable_surface_index;

	if (pane < 0 || pane >= structure_bsp->breakable_surfaces.count || pane >= MAXIMUM_BREAKABLE_SURFACES_PER_MAP)
		return NONE;
	return pane;
}

long world_rt_source_structure_mesh(short bsp_index, struct world_rt_source_mesh *mesh)
{
	return structure_mesh(bsp_index, mesh, STRUCTURE_MESH_TRACED, STRUCTURE_MESH_NO_PANES);
}

long world_rt_source_structure_mesh_all(short bsp_index, struct world_rt_source_mesh *mesh)
{
	return structure_mesh(bsp_index, mesh, STRUCTURE_MESH_ALL, STRUCTURE_MESH_EVERY);
}

short world_rt_source_pane_count(short bsp_index)
{
	struct structure_bsp_cache_view view;
	int cached;
	struct structure_bsp const *structure_bsp = structure_bsp_resolve(bsp_index, &view, &cached, NULL, NULL);

	if (!structure_bsp)
		return 0;
	return (short)MIN(structure_bsp->breakable_surfaces.count, MAXIMUM_BREAKABLE_SURFACES_PER_MAP);
}

long world_rt_source_pane_mesh(short bsp_index, short pane, struct world_rt_source_mesh *mesh)
{
	return pane >= 0 ? structure_mesh(bsp_index, mesh, STRUCTURE_MESH_TRACED, pane) : 0;
}

int world_rt_source_pane_centre(short bsp_index, short pane, float centre[3])
{
	struct structure_bsp_cache_view view;
	int cached;
	struct structure_bsp const *structure_bsp = structure_bsp_resolve(bsp_index, &view, &cached, NULL, NULL);
	struct structure_breakable_surface const *surfaces;

	if (!structure_bsp || pane < 0 || pane >= structure_bsp->breakable_surfaces.count)
		return 0;
	surfaces = bsp_ptr(&view, cached, structure_bsp->breakable_surfaces.address,
		structure_bsp->breakable_surfaces.count, sizeof(struct structure_breakable_surface));
	if (!surfaces)
		return 0;
	centre[0] = surfaces[pane].centroid.x;
	centre[1] = surfaces[pane].centroid.y;
	centre[2] = surfaces[pane].centroid.z;
	return 1;
}

/* a shard's mesh: Halo's sprite of it (build_sprite's quad: its corners at
their offsets from the registration point in the plane z 0, facing +z, its
coordinates the sprite's in its bitmap), of the pane's first traced
material (the glass it is of: world_rt_source_structure_mesh's material,
its tint and reflection) with the sprite its shape: its map the sprite's
bitmap, clear where the texel's alpha is at most WORLD_RT_SHARD_CUTOFF
(WORLD_RT_TRANSMISSION_SHAPE), the glass's tint colour elsewhere, seen from
both sides, no lightmap (a shard flies off the page its pane had); its
counts, then its data (0: none). The cutoff half the shards' alpha: b40's
sprites (effects\particles\solid\bitmaps\glass breakable large, DXT3)
are 0 around each piece and 0.2 over it, which the game blends by */
#define WORLD_RT_SHARD_CUTOFF 0.1f

long world_rt_source_shard_mesh(short bsp_index, short pane, struct world_rt_shard_sprite const *sprite,
	struct world_rt_source_mesh *mesh)
{
	struct world_rt_source_mesh found;
	long count, corner;
	int filled = mesh->vertices && mesh->triangles && mesh->triangle_materials && mesh->materials;

	memset(&found, 0, sizeof(found));
	count = sprite && sprite->bitmap != NONE ? world_rt_source_pane_mesh(bsp_index, pane, &found) : 0;
	mesh->vertex_count = mesh->triangle_count = mesh->opaque_count = mesh->material_count = mesh->left_out = 0;
	if (count <= 0 || found.material_count <= 0)
		return 0;
	/* (the pane's materials described, the first taken) */
	found.vertices = malloc(sizeof(*found.vertices) * (size_t)found.vertex_count);
	found.triangles = malloc(sizeof(*found.triangles) * (size_t)found.triangle_count);
	found.triangle_materials = malloc(sizeof(*found.triangle_materials) * (size_t)found.triangle_count);
	found.materials = malloc(sizeof(*found.materials) * (size_t)found.material_count);
	if (!found.vertices || !found.triangles || !found.triangle_materials || !found.materials ||
		world_rt_source_pane_mesh(bsp_index, pane, &found) != count)
	{
		count = 0;
	}
	if (count > 0 && filled)
	{
		struct world_rt_source_material *material = &mesh->materials[0];
		unsigned int tint = found.materials[0].transmission & ((1u << WORLD_RT_TRANSMISSION_MODE_SHIFT) - 1u);

		*material = found.materials[0];
		material->flags |= WORLD_RT_MATERIAL_TWO_SIDED;
		material->maps[WORLD_RT_MAP_LIGHTMAP].bitmap = NONE;
		material->maps[WORLD_RT_MAP_LIGHTMAP].index = NONE;
		/* (its shape the sprite's alpha, its tint the glass's colour alone) */
		material->maps[WORLD_RT_MAP_BASE].bitmap = sprite->bitmap;
		material->maps[WORLD_RT_MAP_BASE].index = sprite->bitmap_index;
		material->alpha_map = WORLD_RT_MAP_BASE;
		material->alpha_scale[0] = material->alpha_scale[1] = 1.0f;
		material->alpha_cutoff = WORLD_RT_SHARD_CUTOFF;
		material->transmission = (found.materials[0].transmission ? tint : 0x7F7F7Fu) |
			(unsigned int)WORLD_RT_TRANSMISSION_SHAPE << WORLD_RT_TRANSMISSION_MODE_SHIFT;
		for (corner = 0; corner < 4; corner++)
		{
			struct world_rt_source_vertex *out = &mesh->vertices[corner];
			/* (build_sprite's corner: its u and v, and their offsets from the
			registration point) */
			float u = (((corner >> 1) ^ corner) & 1) ? sprite->bounds[1] : sprite->bounds[0];
			float v = (corner & 2) ? sprite->bounds[2] : sprite->bounds[3];

			memset(out, 0, sizeof(*out));
			out->position[0] = u - (sprite->bounds[0] + sprite->registration[0]);
			out->position[1] = (sprite->registration[1] + sprite->bounds[2]) - v;
			out->normal[2] = 1.0f;
			out->tangent[0] = 1.0f;
			out->binormal[1] = 1.0f;
			out->uv[0] = u;
			out->uv[1] = v;
			out->weight = 1.0f;
		}
		mesh->triangles[0][0] = 0;
		mesh->triangles[0][1] = 1;
		mesh->triangles[0][2] = 2;
		mesh->triangles[1][0] = 0;
		mesh->triangles[1][1] = 2;
		mesh->triangles[1][2] = 3;
		mesh->triangle_materials[0] = mesh->triangle_materials[1] = 0;
	}
	if (count > 0)
	{
		mesh->vertex_count = 4;
		mesh->triangle_count = 2;
		/* (opaque where its pane's glass is, else past the opaque ones) */
		mesh->opaque_count = found.opaque_count > 0 ? 2 : 0;
		mesh->material_count = 1;
	}
	free(found.vertices);
	free(found.triangles);
	free(found.triangle_materials);
	free(found.materials);
	return count > 0 ? 2 : 0;
}

/* whether a particle definition is a breakable surface's shard: one of a
game material's breakable surface particle effects' particles */
static boolean shard_definition(long definition_index)
{
	struct game_globals *globals = scenario_get_game_globals();
	long material, effect;

	if (definition_index == NONE || !globals || !globals->materials.address)
		return FALSE;
	for (material = 0; material < globals->materials.count; material++)
	{
		struct material_definition const *definition = TAG_BLOCK_GET_ELEMENT(&globals->materials, material,
			struct material_definition);

		for (effect = 0; effect < definition->breakable_surface.particle_effects.count &&
			definition->breakable_surface.particle_effects.address; effect++)
		{
			struct breakable_surface_particle_effect const *particle = TAG_BLOCK_GET_ELEMENT(
				&definition->breakable_surface.particle_effects, effect, struct breakable_surface_particle_effect);

			if (particle->particle.index == definition_index)
				return TRUE;
		}
	}
	return FALSE;
}

int world_rt_source_shard_particle(long definition_index)
{
	return shard_definition(definition_index) ? 1 : 0;
}

real render_frustum_sphere_diameter_in_pixels(struct render_frustum const *frustum, real_point3d const *center,
	real radius);

/* (world_rt_source_shards) a shard particle's sprite and its corners'
basis in the world, as build_sprite draws it (render_sprite.c: its basis by
the definition's orientation in the view's space, then its spin, mirroring
and size; render_particles.c: its size from its radius, at least the
definition's least pixels, none under its cutoff): FALSE where the game
draws none */
static boolean shard_sprite(struct particle_definition const *definition, struct particle_datum const *particle,
	long particle_index, struct world_rt_shard *shard)
{
	struct bitmap_group *group;
	struct bitmap_group_sequence const *sequence;
	struct bitmap_group_sprite const *sprite;
	struct bitmap_data const *bitmap;
	real_point3d origin;
	real_vector3d direction, forward, left, world_forward, world_left;
	real radius = particle_get_radius(particle_index), diameter, scale, c = 1.0f, s = 0.0f, mx, my;
	int axis;

	if (definition->bitmap.index == NONE || !(group = bitmap_group_get(definition->bitmap.index)) ||
		particle->sequence_index < 0 || particle->sequence_index >= group->sequences.count)
		return FALSE;
	sequence = TAG_BLOCK_GET_ELEMENT(&group->sequences, particle->sequence_index, struct bitmap_group_sequence);
	if (sequence->first_bitmap_index == NONE || particle->frame_index < 0 ||
		particle->frame_index >= sequence->sprites.count)
		return FALSE;
	sprite = TAG_BLOCK_GET_ELEMENT(&sequence->sprites, particle->frame_index, struct bitmap_group_sprite);
	if (sprite->bitmap_index == NONE || sprite->bitmap_index < 0 || sprite->bitmap_index >= group->bitmaps.count)
		return FALSE;
	bitmap = TAG_BLOCK_GET_ELEMENT(&group->bitmaps, sprite->bitmap_index, struct bitmap_data);
	/* (its size: render_particles.c's) */
	diameter = render_frustum_sphere_diameter_in_pixels(&render.frustum, &particle->position, radius);
	if (!(diameter > definition->lod_cutoff))
		return FALSE;
	scale = (radius + radius) * definition->runtime_oo_width;
	if (diameter < definition->minimum_pixels)
		scale *= definition->minimum_pixels / diameter;
	scale *= (real)bitmap->width * mod_bitmaps_size_scale(bitmap);
	/* (its basis in the view's space: build_sprite_compute_basis') */
	matrix4x3_transform_point(&render.frustum.world_to_view, &particle->position, &origin);
	matrix4x3_transform_normal(&render.frustum.world_to_view, &particle->direction, &direction);
	if (definition->sprite_orientation == _build_sprite_parallel)
	{
		forward = direction;
		if (normalize3d(&forward) == 0.0f)
			return FALSE;
		cross_product3d((real_vector3d const *)&origin, &forward, &left);
		normalize3d(&left);
	}
	else if (definition->sprite_orientation == _build_sprite_perpendicular)
	{
		real_vector3d reference, up;
		real dot;

		matrix4x3_transform_normal(&render.frustum.world_to_view, global_up3d, &reference);
		dot = dot_product3d(&direction, &reference);
		if (dot * dot > magnitude_squared3d(&direction) * 0.99f)
			matrix4x3_transform_normal(&render.frustum.world_to_view, global_left3d, &reference);
		cross_product3d(&direction, &reference, &forward);
		if (normalize3d(&forward) == 0.0f)
			return FALSE;
		left = forward;
		up = direction;
		normalize3d(&up);
		rotate_vector_about_axis(&left, &up, -1.0f, 0.0f);
	}
	else
	{
		set_real_vector3d(&forward, 1.0f, 0.0f, 0.0f);
		set_real_vector3d(&left, 0.0f, 1.0f, 0.0f);
	}
	matrix4x3_transform_normal(&render.frustum.view_to_world, &forward, &world_forward);
	matrix4x3_transform_normal(&render.frustum.view_to_world, &left, &world_left);
	/* (its spin and mirroring: build_sprite's x, y of a corner's offsets) */
	if (particle->rotation != 0.0f)
	{
		s = sine(particle->rotation);
		c = cosine(particle->rotation);
	}
	mx = TEST_FLAG(particle->flags, _particle_datum_u_mirror_bit) ? -scale : scale;
	my = TEST_FLAG(particle->flags, _particle_datum_v_mirror_bit) ? -scale : scale;
	for (axis = 0; axis < 3; axis++)
	{
		real f = world_forward.n[axis], l = world_left.n[axis];

		shard->axes[0][axis] = mx * c * f + my * s * l;
		shard->axes[1][axis] = -mx * s * f + my * c * l;
		shard->position[axis] = particle->position.n[axis];
	}
	shard->sprite.bitmap = definition->bitmap.index;
	shard->sprite.bitmap_index = sprite->bitmap_index;
	shard->sprite.bounds[0] = sprite->bounds.x0;
	shard->sprite.bounds[1] = sprite->bounds.x1;
	shard->sprite.bounds[2] = sprite->bounds.y0;
	shard->sprite.bounds[3] = sprite->bounds.y1;
	shard->sprite.registration[0] = sprite->registration_point.x;
	shard->sprite.registration[1] = sprite->registration_point.y;
	return TRUE;
}

long world_rt_source_shards(struct world_rt_shard *shards, long most)
{
	long particle_index, count = 0, last_definition = NONE;
	boolean last_shard = FALSE;

	if (!particle_data)
		return 0;
	for (particle_index = data_next_index(particle_data, NONE); particle_index != NONE && count < most;
		particle_index = data_next_index(particle_data, particle_index))
	{
		struct particle_datum const *particle = particle_get(particle_index);

		if (particle->object_index != NONE)
			continue;
		if (particle->definition_index != last_definition)
		{
			last_definition = particle->definition_index;
			last_shard = shard_definition(last_definition);
		}
		if (!last_shard)
			continue;
		memset(&shards[count], 0, sizeof(shards[count]));
		if (shard_sprite(particle_definition_get(particle->definition_index), particle, particle_index,
			&shards[count]))
			count++;
	}
	return count;
}

static int casing_name_equals(char const *name, char const *target)
{
	unsigned long i = 0;

	if (!name || !target)
		return 0;
	while (name[i] && target[i])
	{
		unsigned char a = (unsigned char)name[i];
		unsigned char b = (unsigned char)target[i];

		if (a == '\\')
			a = '/';
		if (a >= 'A' && a <= 'Z')
			a = (unsigned char)(a - 'A' + 'a');
		if (a != b)
			return 0;
		i++;
	}
	return name[i] == '\0' && target[i] == '\0';
}

int world_rt_source_casing_kind(long definition_index)
{
	char const *name;

	if (definition_index == NONE)
		return WORLD_RT_CASING_NONE;
	name = tag_get_name(definition_index);
	if (!name || !name[0])
		return WORLD_RT_CASING_NONE;
	if (casing_name_equals(name, "effects/particles/solid/casing h ar bullet"))
		return WORLD_RT_CASING_AR;
	if (casing_name_equals(name, "effects/particles/solid/casing h pistol"))
		return WORLD_RT_CASING_PISTOL;
	if (casing_name_equals(name, "effects/particles/solid/casing h shotgun"))
		return WORLD_RT_CASING_SHOTGUN;
	if (casing_name_equals(name, "vehicles/warthog/warthog gun casing par"))
		return WORLD_RT_CASING_WARTHOG;
	return WORLD_RT_CASING_NONE;
}

long world_rt_source_casings(struct world_rt_casing *casings, long most)
{
	short local_player_index;
	long particle_index, count = 0, last_definition = NONE;
	int last_kind = WORLD_RT_CASING_NONE;

	if (!particle_data || !particle_data->valid || !render_particles_enabled || !casings || most <= 0)
		return 0;
	local_player_index = render.local_player_index;
	if (local_player_index == NONE || !local_player_is_first_person(local_player_index))
		local_player_index = MAXIMUM_LOCAL_PLAYERS;
	for (particle_index = data_next_index(particle_data, NONE); particle_index != NONE && count < most;
		particle_index = data_next_index(particle_data, particle_index))
	{
		struct particle_datum const *p = particle_get(particle_index);
		real_point3d wpos;
		real_vector3d wdir;
		boolean owned;
		real radius;

		if (!p || p->definition_index == NONE)
			continue;
		if (p->definition_index != last_definition)
		{
			last_definition = p->definition_index;
			last_kind = world_rt_source_casing_kind(last_definition);
		}
		if (last_kind == WORLD_RT_CASING_NONE)
			continue;
		owned = p->local_player_index == local_player_index;
		if (TEST_FLAG(p->flags, _particle_datum_dont_draw_first_person_bit) && owned)
			continue;
		if (TEST_FLAG(p->flags, _particle_datum_dont_draw_third_person_bit) && !owned)
			continue;
		if (p->object_index != NONE)
		{
			real_matrix4x3 const *nm = NULL;

			if (TEST_FLAG(p->flags, _particle_datum_attached_to_local_player_bit))
				nm = first_person_weapon_get_node_matrix(p->local_player_index, p->node_index);
			else if (object_try_and_get(p->object_index))
				nm = object_get_node_matrix(p->object_index, p->node_index);
			if (!nm)
				continue;
			matrix4x3_transform_point(nm, &p->position, &wpos);
			matrix4x3_transform_normal(nm, &p->direction, &wdir);
		}
		else
		{
			wpos = p->position;
			wdir = p->direction;
		}
		if (!isfinite(wpos.x + wpos.y + wpos.z))
			continue;
		radius = particle_get_radius(particle_index);
		if (!(radius > 1.0e-4f))
			continue;
		casings[count].definition_index = p->definition_index;
		casings[count].position[0] = wpos.x;
		casings[count].position[1] = wpos.y;
		casings[count].position[2] = wpos.z;
		casings[count].direction[0] = wdir.i;
		casings[count].direction[1] = wdir.j;
		casings[count].direction[2] = wdir.k;
		casings[count].rotation = p->rotation;
		casings[count].radius = radius;
		casings[count].age = p->age;
		casings[count].seed = (unsigned int)(unsigned short)p->header.identifier ^
			((unsigned int)(particle_index & 0xFFFFL) * 2654435761u);
		casings[count].kind = (short)last_kind;
		casings[count].at_rest = TEST_FLAG(p->flags, _particle_datum_at_rest_bit) ? 1 : 0;
		count++;
	}
	return count;
}

int world_rt_source_pane_whole(short pane)
{
	return breakable_surface_extant(pane) ? 1 : 0;
}

long world_rt_source_structure_glows(short bsp_index, struct world_rt_source_mesh *mesh)
{
	return structure_mesh(bsp_index, mesh, STRUCTURE_MESH_LEFT_OUT, STRUCTURE_MESH_EVERY);
}

/* (the structure's render surfaces: the opaque, then the alpha-tested, then
the transparent; traced, the scene's, those that block nothing left out;
all, every one: lt_emitters.c's glowing surfaces; left out, only the
transparent ones the scene leaves out, those that let all light through:
world_rt.c's structure glows) */
static long structure_mesh(short bsp_index, struct world_rt_source_mesh *mesh, int mode, short pane)
{
	boolean traced = mode != STRUCTURE_MESH_ALL;
	struct structure_bsp_cache_view view;
	int cached;
	byte const *ce_vertices = NULL;
	unsigned long ce_size = 0;
	struct structure_bsp const *structure_bsp;
	struct structure_lightmap const *lightmaps;
	struct structure_surface const *surfaces_block;
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	long lightmap_vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_compressed);
	long lightmap_index;
	int surfaces;
	int filled = mesh->vertices && mesh->triangles && mesh->triangle_materials && mesh->materials;
	long vertex_room = mesh->vertex_count, triangle_room = mesh->triangle_count, material_room = mesh->material_count;

	mesh->vertex_count = mesh->triangle_count = mesh->opaque_count = mesh->material_count = mesh->left_out = 0;
	structure_bsp = structure_bsp_resolve(bsp_index, &view, &cached, &ce_vertices, &ce_size);
	if (!structure_bsp || structure_bsp->lightmaps.count <= 0 || structure_bsp->surfaces.count <= 0)
		return 0;
	lightmaps = bsp_ptr(&view, cached, structure_bsp->lightmaps.address, structure_bsp->lightmaps.count,
		sizeof(struct structure_lightmap));
	surfaces_block = bsp_ptr(&view, cached, structure_bsp->surfaces.address, structure_bsp->surfaces.count,
		sizeof(struct structure_surface));
	if (!lightmaps || !surfaces_block)
		return 0;
	/* (the opaque materials, then the alpha-tested, then the transparent) */
	for (surfaces = WORLD_RT_SURFACES_OPAQUE; surfaces <= WORLD_RT_SURFACES_TRANSPARENT; surfaces++)
	{
		unsigned long ce_offset = 0;

		for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
		{
			struct structure_lightmap const *lightmap = &lightmaps[lightmap_index];
			struct structure_material const *materials = lightmap->materials.count > 0 ?
				bsp_ptr(&view, cached, lightmap->materials.address, lightmap->materials.count,
					sizeof(struct structure_material)) : NULL;
			long material_index;

			if (!materials)
				continue;
			for (material_index = 0; material_index < lightmap->materials.count; material_index++)
			{
				struct structure_material const *material = &materials[material_index];
				byte const *vertices = NULL;
				byte const *lightmap_vertices;
				unsigned long compressed_size = 0;
				long surface_index, vertex_index, first_vertex = mesh->vertex_count;
				long vertex_count = material->vertices.count;
				long lightmap_vertex_count = material->lightmap_vertices.count;
				boolean left_out;
				int kind;

				if (cached && ce_vertices)
				{
					unsigned long mat_bytes = 0;

					if (vertex_count >= 0 && lightmap_vertex_count >= 0)
					{
						unsigned long env_bytes = (unsigned long)vertex_count * (unsigned long)vertex_size;
						unsigned long lm_bytes = (unsigned long)lightmap_vertex_count * (unsigned long)lightmap_vertex_size;

						if ((vertex_count == 0 || env_bytes / (unsigned long)vertex_size == (unsigned long)vertex_count) &&
							(lightmap_vertex_count == 0 ||
								lm_bytes / (unsigned long)lightmap_vertex_size == (unsigned long)lightmap_vertex_count) &&
							env_bytes <= ce_size && lm_bytes <= ce_size - env_bytes)
						{
							mat_bytes = env_bytes + lm_bytes;
						}
					}
					if (mat_bytes > 0 && ce_offset <= ce_size && mat_bytes <= ce_size - ce_offset)
					{
						vertices = ce_vertices + ce_offset;
						compressed_size = mat_bytes;
					}
					ce_offset += mat_bytes;
				}
				else
				{
					compressed_size = material->compressed_vertex_data.size > 0 ?
						(unsigned long)material->compressed_vertex_data.size : 0;
					vertices = compressed_size > 0 ?
						(byte const *)bsp_ptr(&view, cached, material->compressed_vertex_data.address, 1,
							compressed_size) : NULL;
				}
				kind = material_surfaces(material, traced, &left_out);
				/* (its lightmap vertices after its own, where it has them) */
				lightmap_vertices = vertices && vertex_count > 0 && lightmap_vertex_count == vertex_count &&
					compressed_size >= (unsigned long)vertex_count * (unsigned long)(vertex_size + lightmap_vertex_size) ?
					vertices + vertex_count * vertex_size : NULL;

				/* (a breakable pane's materials its own mesh's, which the scene
				holds while the pane is whole, not the structure's) */
				if (pane != STRUCTURE_MESH_EVERY &&
					(pane == STRUCTURE_MESH_NO_PANES ? structure_material_pane(structure_bsp, material) != NONE :
						structure_material_pane(structure_bsp, material) != pane))
					continue;
				if (left_out && surfaces == WORLD_RT_SURFACES_OPAQUE)
					mesh->left_out += MAX(material->surface_count, 0);
				/* (left out: those alone, once) */
				if (mode == STRUCTURE_MESH_LEFT_OUT)
					kind = left_out && surfaces == WORLD_RT_SURFACES_OPAQUE ? surfaces : -1;
				/* (its compressed vertices there to read and its surfaces among
				the BSP's: mod_lightmaps.c's material_readable) */
				if (kind != surfaces || !vertices || vertex_count <= 0 ||
					compressed_size < (unsigned long)vertex_count * (unsigned long)vertex_size ||
					material->surface_count <= 0 || material->first_surface_index < 0 ||
					material->first_surface_index > structure_bsp->surfaces.count - material->surface_count ||
					mesh->material_count >= WORLD_RT_MATERIALS)
				{
					continue;
				}
				if (filled)
				{
					if (mesh->vertex_count + vertex_count > vertex_room || mesh->material_count >= material_room)
						return 0;
					material_describe(material->shader.index, &mesh->materials[mesh->material_count]);
					mesh->materials[mesh->material_count].permutation = material->permutation_index;
					mesh->materials[mesh->material_count].maps[WORLD_RT_MAP_LIGHTMAP].bitmap =
						lightmap->bitmap_index != NONE ? structure_bsp->lightmap_group.index : NONE;
					mesh->materials[mesh->material_count].maps[WORLD_RT_MAP_LIGHTMAP].index = lightmap->bitmap_index;
					for (vertex_index = 0; vertex_index < vertex_count; vertex_index++)
					{
						struct environment_vertex_compressed_layout const *in =
							(void const *)(vertices + vertex_index * vertex_size);
						struct world_rt_source_vertex *out = &mesh->vertices[first_vertex + vertex_index];

						memset(out, 0, sizeof(*out));
						memcpy(out->position, &in->position, sizeof(out->position));
						unpacked(in->normal, out->normal);
						unpacked(in->tangent, out->tangent);
						unpacked(in->binormal, out->binormal);
						out->uv[0] = in->texcoord.x;
						out->uv[1] = in->texcoord.y;
						if (lightmap_vertices)
						{
							short const *uv = (short const *)(lightmap_vertices + vertex_index * 8 + 4);
							unsigned int incident;

							out->lightmap_uv[0] = uv[0];
							out->lightmap_uv[1] = uv[1];
							/* (its incident radiosity, the lightmap pass's
							incident shading's: environment_lightmap_vertex_
							compressed's first word) */
							memcpy(&incident, lightmap_vertices + vertex_index * 8, sizeof(incident));
							unpacked(incident, out->incident);
						}
						out->weight = 1.0f;
					}
				}
				mesh->vertex_count += vertex_count;
				for (surface_index = 0; surface_index < material->surface_count; surface_index++)
				{
					struct structure_surface const *surface =
						&surfaces_block[material->first_surface_index + surface_index];
					short corner;

					if (surface->vertex_indices[0] >= vertex_count || surface->vertex_indices[1] >= vertex_count ||
						surface->vertex_indices[2] >= vertex_count)
					{
						continue;
					}
					if (filled)
					{
						if (mesh->triangle_count >= triangle_room)
							return 0;
						for (corner = 0; corner < 3; corner++)
						{
							mesh->triangles[mesh->triangle_count][corner] =
								(unsigned long)(first_vertex + surface->vertex_indices[corner]);
						}
						mesh->triangle_materials[mesh->triangle_count] = (unsigned short)mesh->material_count;
					}
					mesh->triangle_count++;
				}
				mesh->material_count++;
			}
		}
		if (surfaces == WORLD_RT_SURFACES_OPAQUE)
			mesh->opaque_count = mesh->triangle_count;
	}
	return mesh->triangle_count;
}

/* a model part's vertices and triangles onto the mesh (or counted), its
material the mesh's next (FALSE: it cannot be read, the mesh not used) */
static int model_part_add(struct world_rt_source_mesh *mesh, struct model const *model,
	struct world_rt_model_part const *part, short region, int surfaces, short node_count, int filled, long vertex_room,
	long triangle_room, long material_room, long part_room)
{
	struct vertex_buffer const *vertex_buffer = &part->vertex_buffer;
	struct triangle_buffer const *triangle_buffer = &part->triangle_buffer;
	struct world_rt_model_shader_reference const *reference;
	struct shader const *shader;
	byte *vertices = NULL;
	BYTE *indices = NULL;
	long stride, index_count, index, first_vertex = mesh->vertex_count;
	int kind;
	float scale[2];

	if (TEST_FLAG(part->flags, _world_rt_model_part_stripped_bit) || !VALID_INDEX(part->shader_index, model->shaders.count))
		return TRUE;
	reference = TAG_BLOCK_GET_ELEMENT(&model->shaders, part->shader_index, struct world_rt_model_shader_reference);
	shader = reference->shader.index != NONE && tag_index_is_group(reference->shader.index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(reference->shader.index) : NULL;
	if (!shader || !shader_type_is_valid_for_model(shader->base.type))
		return TRUE;
	/* (its kind: a shader_model alpha-tested unless it says not, a
	transparent one drawn as a cutout alpha-tested, any other transparent
	one left out) */
	if (shader_cutout(shader, NULL))
		kind = WORLD_RT_SURFACES_ALPHA_TESTED;
	/* (an environment shader on a model, a b30 device's metal strips and
	panels: opaque, or alpha-tested as its flag says, as on the structure) */
	else if (shader->base.type == _world_rt_shader_type_environment)
		kind = TEST_FLAG(((struct world_rt_shader_environment const *)shader)->flags,
			_world_rt_shader_environment_alpha_tested_bit) ? WORLD_RT_SURFACES_ALPHA_TESTED : WORLD_RT_SURFACES_OPAQUE;
	else if (shader_type_is_transparent(shader->base.type) || shader->base.type != _world_rt_shader_type_model)
		kind = WORLD_RT_SURFACES_TRANSPARENT;
	else if (TEST_FLAG(((struct world_rt_shader_model const *)shader)->flags,
		_world_rt_shader_model_alpha_blended_decal_bit))
		/* (alpha-blended decals draw with ZWRITE=FALSE, ALPHATEST=FALSE and are
		skipped by material_draw; tracing them in the BLAS causes self-shadowing
		blotches over the hull beneath them) */
		kind = WORLD_RT_SURFACES_TRANSPARENT;
	else
		kind = TEST_FLAG(((struct world_rt_shader_model const *)shader)->flags, _world_rt_shader_model_not_alpha_tested_bit) ?
			WORLD_RT_SURFACES_OPAQUE : WORLD_RT_SURFACES_ALPHA_TESTED;
	/* (an object's glows: a transparent shader drawn adding, its first map
what it adds) */
	if (surfaces == WORLD_RT_SURFACES_ADDITIVE)
		kind = kind == WORLD_RT_SURFACES_TRANSPARENT && additive_map(shader, NULL) ? WORLD_RT_SURFACES_ADDITIVE : -1;
	if (kind != surfaces)
		return TRUE;
	if (!vertex_buffer->hardware_format || vertex_buffer->count <= 0 || !triangle_buffer->hardware_format ||
		triangle_buffer->count <= 0)
		return TRUE;
	if (vertex_buffer->type == _rasterizer_vertex_type_model_compressed)
		stride = sizeof(struct model_vertex_compressed);
	else if (vertex_buffer->type == _rasterizer_vertex_type_model_uncompressed)
		stride = sizeof(struct model_vertex_uncompressed);
	else
		return TRUE;
	if (triangle_buffer->type == _triangle_buffer_type_precompiled_strip)
		index_count = triangle_buffer->count + 2;
	else if (triangle_buffer->type == _triangle_buffer_type_triangles)
		index_count = triangle_buffer->count * 3;
	else
		return TRUE;
	if (mesh->material_count >= WORLD_RT_MATERIALS)
		return TRUE;
	if (filled && (mesh->vertex_count + vertex_buffer->count > vertex_room || mesh->material_count >= material_room))
		return FALSE;
	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)vertex_buffer->hardware_format, 0, 0, &vertices, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)triangle_buffer->hardware_format, 0, 0, &indices, D3DLOCK_READONLY);
	if (!vertices || !indices)
	{
		if (vertices)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)vertex_buffer->hardware_format);
		if (indices)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)triangle_buffer->hardware_format);
		return TRUE;
	}
	/* (a compressed vertex's coordinates are scaled by the model's base map
	scale as it is drawn: rasterizer_model_begin_parameters') */
	scale[0] = model->base_map_scale.i != 0.0f ? model->base_map_scale.i : 1.0f;
	scale[1] = model->base_map_scale.j != 0.0f ? model->base_map_scale.j : 1.0f;
	if (filled)
	{
		byte const *local_nodes = NULL;
		short local_node_count = 0;

		if (TEST_FLAG(part->flags, _world_rt_model_part_local_nodes_bit))
		{
			byte const *mcc_nodes = NULL;
			short mcc_count;

			local_node_count = custom_edition_part_palette(vertex_buffer, &local_nodes);
			mcc_count = mcc_cache_part_palette(vertex_buffer, &mcc_nodes);
			if (mcc_count > 0 && mcc_nodes)
			{
				local_node_count = mcc_count;
				local_nodes = mcc_nodes;
			}
		}
		material_describe(reference->shader.index, &mesh->materials[mesh->material_count]);
		mesh->materials[mesh->material_count].region = region;
		/* (an environment shader on a model: drawn as a model's, its own
		material: world_rt_material_of_model) */
		mesh->materials[mesh->material_count].as_model =
			shader && shader->base.type == _world_rt_shader_type_environment;
		if (surfaces == WORLD_RT_SURFACES_ADDITIVE)
			additive_map(shader, &mesh->materials[mesh->material_count]);
		for (index = 0; index < vertex_buffer->count; index++)
		{
			struct world_rt_source_vertex *out = &mesh->vertices[first_vertex + index];
			long node0, node1;
			real weight;

			memset(out, 0, sizeof(*out));
			if (vertex_buffer->type == _rasterizer_vertex_type_model_compressed)
			{
				struct model_vertex_compressed const *in = (void const *)(vertices + index * stride);

				memcpy(out->position, &in->position, sizeof(out->position));
				unpacked(in->normal, out->normal);
				unpacked(in->tangent, out->tangent);
				unpacked(in->binormal, out->binormal);
				out->uv[0] = (float)in->texcoord.x / 32767.0f * scale[0];
				out->uv[1] = (float)in->texcoord.y / 32767.0f * scale[1];
				node0 = in->nodes[0] / 3;
				node1 = in->nodes[1] / 3;
				weight = (real)in->node_weight * (1.0f / 32767.0f);
			}
			else
			{
				struct model_vertex_uncompressed const *in = (void const *)(vertices + index * stride);

				memcpy(out->position, &in->position, sizeof(out->position));
				memcpy(out->normal, &in->normal, sizeof(out->normal));
				memcpy(out->tangent, &in->tangent, sizeof(out->tangent));
				memcpy(out->binormal, &in->binormal, sizeof(out->binormal));
				out->uv[0] = in->texcoord.x;
				out->uv[1] = in->texcoord.y;
				node0 = in->nodes[0];
				node1 = in->nodes[1];
				weight = in->node_weights[0];
			}
			/* (Custom Edition / MCC / mod >44-bone parts carry a local node
			palette mapping per-vertex indices to model node indices; remap
			through that palette so RT/unified skinning matches raster 100%,
			falling back to centroid_primary_node_index only when no palette
			is available) */
			if (TEST_FLAG(part->flags, _world_rt_model_part_local_nodes_bit))
			{
				if (local_nodes && local_node_count > 0)
				{
					node0 = VALID_INDEX(node0, local_node_count) ? (long)local_nodes[node0] : 0;
					node1 = VALID_INDEX(node1, local_node_count) ? (long)local_nodes[node1] : node0;
				}
				else
				{
					node0 = node1 = VALID_INDEX(part->centroid_primary_node_index, node_count) ?
						part->centroid_primary_node_index : 0;
					weight = 1.0f;
				}
			}
			if (!VALID_INDEX(node0, node_count))
				node0 = 0;
			if (!VALID_INDEX(node1, node_count))
			{
				node1 = node0;
				weight = 1.0f;
			}
			if (!valid_real(out->position[0]) || !valid_real(out->position[1]) || !valid_real(out->position[2]))
				out->position[0] = out->position[1] = out->position[2] = 0.0f;
			if (!valid_real(out->uv[0]) || !valid_real(out->uv[1]))
				out->uv[0] = out->uv[1] = 0.0f;
			out->nodes[0] = (short)node0;
			out->nodes[1] = (short)node1;
			out->weight = valid_real(weight) ? PIN(weight, 0.0f, 1.0f) : 1.0f;
		}
	}
	mesh->vertex_count += vertex_buffer->count;
	/* its triangles: a strip's every one (turning, its degenerate ones left
	out), or a list's */
	{
		unsigned short const *list = (unsigned short const *)indices;

		for (index = 0; index + 2 < index_count; index += triangle_buffer->type == _triangle_buffer_type_precompiled_strip ? 1 : 3)
		{
			unsigned short a = list[index], b = list[index + 1], c = list[index + 2];

			if (a == b || b == c || a == c || a >= vertex_buffer->count || b >= vertex_buffer->count ||
				c >= vertex_buffer->count)
				continue;
			/* (a strip's odd triangles turn the other way) */
			if (triangle_buffer->type == _triangle_buffer_type_precompiled_strip && (index & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			if (filled)
			{
				if (mesh->triangle_count >= triangle_room)
					break;
				mesh->triangles[mesh->triangle_count][0] = (unsigned long)(first_vertex + a);
				mesh->triangles[mesh->triangle_count][1] = (unsigned long)(first_vertex + b);
				mesh->triangles[mesh->triangle_count][2] = (unsigned long)(first_vertex + c);
				mesh->triangle_materials[mesh->triangle_count] = (unsigned short)mesh->material_count;
			}
			mesh->triangle_count++;
		}
	}
	if (filled && mesh->parts && mesh->part_count < part_room)
	{
		struct world_rt_source_part *sp = &mesh->parts[mesh->part_count];

		sp->vb_id = (unsigned int)halo_world_rt_vb_id(vertices);
		sp->first_vertex = (unsigned int)first_vertex;
		sp->vertex_count = (unsigned int)vertex_buffer->count;
	}
	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)vertex_buffer->hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)triangle_buffer->hardware_format);
	mesh->material_count++;
	mesh->part_count++;
	return TRUE;
}

/* a model's level of detail and its permutations' rules (model_detail.h)
as render_model chooses them for a size on the screen (its
level_of_detail_pixels) */
static void model_detail_drawn(struct model const *model, real pixels, short *level, short *rules)
{
	real detail_pixels = pixels * halo_model_detail_scale(TRUE);

	*level = _world_rt_model_detail_levels - 1;
	while (*level > 0 && detail_pixels < model->detail_cutoff_pixels[*level])
		(*level)--;
	if (rasterizer_debug_options.debug_model_lod != NONE)
		*level = (short)PIN(rasterizer_debug_options.debug_model_lod, 0, _world_rt_model_detail_levels - 1);
	*rules = model_detail_rules(model, pixels);
}

/* a detail's code (world_rt.h's world_rt_source_detail): its level plus
the levels' count times the rules (a base below this stride), plus the stride
times the index of its permutations' choice (world_rt_source_permutations:
0 every region's first) */
#define WORLD_RT_DETAIL_STRIDE (_world_rt_model_detail_levels * (_model_detail_rules_close_up + 1))

/* port: the ray-traced scene's mesh of an object is of its own permutations.
It was its regions' first permutations' for every object of a definition, so a
scenery rock placed as another variant (a50's boulders) was traced as a
differently shaped rock in its place; a lightmapped placement is entered as
the structure (never left out of a shadow ray), and the rays from the drawn
rock met the other variant's facets: large angular shadows and black facets.
Each definition's choices (a permutation for each region, as an object's
region_permutations hold them) are kept as the objects use them: the map's
placed objects' as it loads (world_rt_source_permutations_gather), any other
as it is first drawn; a choice's index in its definition's list is in the
detail's code, so a choice's mesh is made once and shared */
#define WORLD_RT_PERMUTATION_DEFINITIONS 1024

static struct
{
	long definition;
	short count;
	unsigned char choices[WORLD_RT_DETAIL_PERMUTATIONS][MAXIMUM_REGIONS_PER_OBJECT];
} world_rt_permutations[WORLD_RT_PERMUTATION_DEFINITIONS];
static int world_rt_permutations_said;

/* O(1) memoization cache for model_detail_key(definition, detail, choice).
 * Choices are append-only per map and cleared in world_rt_source_permutations_forget(),
 * so (definition, detail, choice) -> key is immutable for the life of the map. */
#define WORLD_RT_DETAIL_KEY_CACHE_SIZE 2048
static struct
{
	long definition;
	short detail;
	short choice;
	short key;
	unsigned char valid;
} world_rt_detail_key_cache[WORLD_RT_DETAIL_KEY_CACHE_SIZE];

/* Monotonic per-frame counter bumped in world_rt_source_still_check() for
 * per-frame guest caches (local player pinning, object shading). */
static unsigned long world_rt_frame_serial = 1UL;
static void world_rt_tag_class_reset(void);

/* a definition's list of choices (NULL: none, and none can be kept) */
static int world_rt_permutations_slot(long definition, int make)
{
	unsigned long slot = ((unsigned long)definition * 2654435761UL) & (WORLD_RT_PERMUTATION_DEFINITIONS - 1);
	long probes;

	for (probes = 0; probes < WORLD_RT_PERMUTATION_DEFINITIONS; probes++,
		slot = (slot + 1) & (WORLD_RT_PERMUTATION_DEFINITIONS - 1))
	{
		if (world_rt_permutations[slot].count > 0 && world_rt_permutations[slot].definition == definition)
			return (int)slot;
		if (world_rt_permutations[slot].count == 0)
		{
			if (!make)
				return -1;
			world_rt_permutations[slot].definition = definition;
			world_rt_permutations[slot].count = 1;
			memset(world_rt_permutations[slot].choices[0], 0, sizeof(world_rt_permutations[slot].choices[0]));
			return (int)slot;
		}
	}
	return -1;
}

/* a choice's permutations (every region's first for index 0 or none) */
static unsigned char const *world_rt_permutation_choice(long definition, short index)
{
	static unsigned char const firsts[MAXIMUM_REGIONS_PER_OBJECT];
	int slot = index > 0 ? world_rt_permutations_slot(definition, FALSE) : -1;

	return slot >= 0 && index < world_rt_permutations[slot].count ? world_rt_permutations[slot].choices[index] : firsts;
}

/* an object's choice's index in its definition's list, kept there where it
is new (0: every region's first, or no room: the first's mesh, as before) */
static short world_rt_permutation_index(long definition, struct model const *model, struct object_datum const *object)
{
	unsigned char choice[MAXIMUM_REGIONS_PER_OBJECT];
	short region_index, index;
	int slot, any = FALSE;

	memset(choice, 0, sizeof(choice));
	for (region_index = 0; region_index < MIN(model->regions.count, MAXIMUM_REGIONS_PER_OBJECT); region_index++)
	{
		struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region);
		short permutation = (signed char)object->object.region_permutations[region_index];

		if (permutation == NONE)
		{
			/* (destroyed/omitted region: rasterizer skips it, models.c:471; do not
			silently trace permutation 0 in RT) */
			choice[region_index] = 0xFFu;
			any = TRUE;
		}
		else if (region->permutations.count > 1 && permutation > 0 && permutation < region->permutations.count)
		{
			choice[region_index] = (unsigned char)permutation;
			any = TRUE;
		}
	}
	if (!any || (slot = world_rt_permutations_slot(definition, TRUE)) < 0)
		return 0;
	for (index = 0; index < world_rt_permutations[slot].count; index++)
		if (!memcmp(world_rt_permutations[slot].choices[index], choice, sizeof(choice)))
			return index;
	if (index >= WORLD_RT_DETAIL_PERMUTATIONS)
		return 0;
	memcpy(world_rt_permutations[slot].choices[index], choice, sizeof(choice));
	world_rt_permutations[slot].count++;
	if (world_rt_permutations_said < 32)
	{
		world_rt_permutations_said++;
		platform_log("world rt: %s placed with other permutations (choice %d: regions' %d %d %d %d): its own mesh",
			tag_get_name(definition), (int)index, choice[0], choice[1], choice[2], choice[3]);
	}
	return index;
}

static short model_detail_region_geometry(struct model const *model, struct model_region const *region,
	unsigned char const *choice, short region_index, short detail);

/* Pre-register distinct vehicle damage permutation combos at map load so
 * mid-combat damage (e.g. Warthog/Scorpion regions flipping to damaged
 * permutations) hits pre-built BLASes instead of triggering synchronous
 * mesh+BLAS build spikes mid-fight. */
static void world_rt_permutations_gather_vehicles(void)
{
	struct tag_iterator tag_it;
	long definition;

	tag_iterator_new(&tag_it, OBJECT_DEFINITION_TAG);
	while ((definition = tag_iterator_next(&tag_it)) != NONE)
	{
		struct object_definition const *obj_def = definition_object(definition);
		struct model const *model;
		short region_count, r, combos = 1, c;
		short reg_perms[MAXIMUM_REGIONS_PER_OBJECT];
		int slot;

		if (!obj_def || obj_def->object.type != _object_type_vehicle)
			continue;
		model = definition_model(definition);
		if (!model || !model->regions.address || !model->geometries.address)
			continue;
		region_count = (short)MIN(model->regions.count, MAXIMUM_REGIONS_PER_OBJECT);
		for (r = 0; r < region_count; r++)
		{
			struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r, struct model_region);
			short pc = region->permutations.count > 1 ? region->permutations.count : 1;

			reg_perms[r] = pc;
			if (combos * pc > 16)
			{
				combos = 0;
				break;
			}
			combos = (short)(combos * pc);
		}
		if (combos <= 1)
			continue;
		slot = world_rt_permutations_slot(definition, TRUE);
		if (slot < 0)
			continue;
		for (c = 1; c < combos && world_rt_permutations[slot].count < 8 &&
			world_rt_permutations[slot].count < WORLD_RT_DETAIL_PERMUTATIONS; c++)
		{
			unsigned char choice[MAXIMUM_REGIONS_PER_OBJECT];
			short rem = c, existing, dup = FALSE;

			memset(choice, 0, sizeof(choice));
			for (r = 0; r < region_count; r++)
			{
				if (reg_perms[r] > 1)
				{
					choice[r] = (unsigned char)(rem % reg_perms[r]);
					rem = (short)(rem / reg_perms[r]);
				}
			}
			for (existing = 0; existing < world_rt_permutations[slot].count; existing++)
			{
				short same_geom = TRUE;

				if (!memcmp(world_rt_permutations[slot].choices[existing], choice, sizeof(choice)))
				{
					dup = TRUE;
					break;
				}
				for (r = 0; r < region_count; r++)
				{
					struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r, struct model_region);
					short hero_detail = (short)(_world_rt_model_detail_levels - 1);

					if (model_detail_region_geometry(model, region, choice, r, hero_detail) !=
						model_detail_region_geometry(model, region, world_rt_permutations[slot].choices[existing], r, hero_detail))
					{
						same_geom = FALSE;
						break;
					}
				}
				if (same_geom)
				{
					dup = TRUE;
					break;
				}
			}
			if (!dup)
			{
				memcpy(world_rt_permutations[slot].choices[world_rt_permutations[slot].count], choice, sizeof(choice));
				world_rt_permutations[slot].count++;
			}
		}
	}
}

void world_rt_source_permutations_gather(void)
{
	struct object_iterator iterator;
	struct object_datum *object;

	object_iterator_new(&iterator, 0xFFFFFFFFul, 0);
	while ((object = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		struct model const *model = definition_model(object->definition_index);

		if (model && model->regions.address && model->geometries.address)
			(void)world_rt_permutation_index(object->definition_index, model, object);
	}
	world_rt_permutations_gather_vehicles();
}

static void vol_bitmap_tint_cache_reset(void);
static void world_rt_lod_cache_reset(void);

void world_rt_source_permutations_forget(void)
{
	memset(world_rt_permutations, 0, sizeof(world_rt_permutations));
	memset(world_rt_detail_key_cache, 0, sizeof(world_rt_detail_key_cache));
	world_rt_permutations_said = 0;
	vol_bitmap_tint_cache_reset();
	world_rt_lod_cache_reset();
	world_rt_tag_class_reset();
}

/* the geometry a model's region draws at a detail's code: its permutation
the code's choice's (choice: the regions' permutations), its level and rules
the base's */
static short model_detail_region_geometry(struct model const *model, struct model_region const *region,
	unsigned char const *choice, short region_index, short detail)
{
	struct model_region_permutation const *permutation;
	short base = (short)(detail % WORLD_RT_DETAIL_STRIDE), index = choice[region_index];

	if (region->permutations.count <= 0 || !region->permutations.address || index == 0xFF)
		return NONE;
	if (index >= region->permutations.count)
		index = 0;
	permutation = TAG_BLOCK_GET_ELEMENT(&region->permutations, index, struct model_region_permutation);
	return model_detail_geometry_index(model, permutation, (short)(base % _world_rt_model_detail_levels),
		(short)(base / _world_rt_model_detail_levels));
}

/* whether two codes draw the same geometry in every region */
static int model_detail_same(struct model const *model, long definition, short detail, short other)
{
	unsigned char const *these = world_rt_permutation_choice(definition, (short)(detail / WORLD_RT_DETAIL_STRIDE));
	unsigned char const *those = world_rt_permutation_choice(definition, (short)(other / WORLD_RT_DETAIL_STRIDE));
	short region_index;

	for (region_index = 0; region_index < MIN(model->regions.count, MAXIMUM_REGIONS_PER_OBJECT); region_index++)
	{
		struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region);

		if (model_detail_region_geometry(model, region, these, region_index, detail) !=
			model_detail_region_geometry(model, region, those, region_index, other))
			return FALSE;
	}
	return TRUE;
}

/* the code of the mesh a base detail and a choice draw: the first base that
draws the same geometry in every region at that choice (one mesh for the
levels and rules that draw the same), then the first choice that draws the
same there (one mesh for the choices that share their geometry) */
static short model_detail_key(struct model const *model, long definition, short detail, short choice)
{
	unsigned long slot;
	short orig_detail = detail;
	short other, offset = (short)(WORLD_RT_DETAIL_STRIDE * choice);
	short result;

	slot = (((unsigned long)definition * 2654435761UL) ^
		((unsigned long)(unsigned short)choice * 40503UL) ^
		((unsigned long)(unsigned short)detail * 2246822519UL)) &
		(WORLD_RT_DETAIL_KEY_CACHE_SIZE - 1);
	if (world_rt_detail_key_cache[slot].valid &&
		world_rt_detail_key_cache[slot].definition == definition &&
		world_rt_detail_key_cache[slot].detail == orig_detail &&
		world_rt_detail_key_cache[slot].choice == choice)
	{
		return world_rt_detail_key_cache[slot].key;
	}

	for (other = 0; other < detail; other++)
		if (model_detail_same(model, definition, (short)(detail + offset), (short)(other + offset)))
		{
			detail = other;
			break;
		}
	result = (short)(detail + offset);
	for (other = 0; other < choice; other++)
		if (model_detail_same(model, definition, (short)(detail + offset),
			(short)(detail + WORLD_RT_DETAIL_STRIDE * other)))
		{
			result = (short)(detail + WORLD_RT_DETAIL_STRIDE * other);
			break;
		}
	world_rt_detail_key_cache[slot].definition = definition;
	world_rt_detail_key_cache[slot].detail = orig_detail;
	world_rt_detail_key_cache[slot].choice = choice;
	world_rt_detail_key_cache[slot].key = result;
	world_rt_detail_key_cache[slot].valid = 1;
	return result;
}

/* ---------- Hysteretic Multi-LOD BLAS Switching (Pillar #4) ----------
Per-object LOD band hysteresis keyed by (object_index, definition) with
+-25% deadbands and a 15-tick hold cooldown, using real screen-projected
pixel size (render_objects_port_level_of_detail_pixels). Player's own
unit/vehicle/held items, active cinematic/scripted cameras, and close-up
actors (< 8 wu) stay pinned to Hero LOD0 immediately. Every returned
detail key comes from model_detail_key() over [0, WORLD_RT_DETAIL_STRIDE),
which world_rt_source_details() pre-builds at map load (0 mid-frame mesh
builds). Controlled by HALO_RT_MULTI_LOD (default 1, "0" disables) and
HALO_RT_MULTI_LOD_LOG (default 0, "1" logs periodic band telemetry). */
enum
{
	WORLD_RT_LOD_CACHE_SIZE = 2048,
	WORLD_RT_LOD_HOLD_TICKS = 15,
	WORLD_RT_LOD_BAND_HERO = 0,    /* Halo LOD slot 4 (super-high) */
	WORLD_RT_LOD_BAND_MID = 1,     /* Halo LOD slot 3 (high) */
	WORLD_RT_LOD_BAND_FAR = 2,     /* Halo LOD slot 2 (medium) */
	WORLD_RT_LOD_BAND_DISTANT = 3, /* Halo LOD slot 1 (low) */
	WORLD_RT_LOD_BAND_COUNT = 4
};

struct world_rt_lod_state
{
	long object_index;
	long definition;
	long last_switch_tick;
	short band;
	short valid;
};

static struct world_rt_lod_state world_rt_lod_cache[WORLD_RT_LOD_CACHE_SIZE];
static long world_rt_lod_log_last_tick = -1;
static unsigned long world_rt_lod_log_bands[WORLD_RT_LOD_BAND_COUNT];
static unsigned long world_rt_lod_log_switches = 0;
static unsigned long world_rt_lod_log_pinned = 0;
static unsigned long world_rt_pin_frame_serial = 0UL;
static int world_rt_pin_cinematic = 0;
static long world_rt_pin_units[MAXIMUM_LOCAL_PLAYERS];
static long world_rt_pin_vehs[MAXIMUM_LOCAL_PLAYERS];
static short world_rt_pin_count = 0;

static void world_rt_lod_cache_reset(void)
{
	memset(world_rt_lod_cache, 0, sizeof(world_rt_lod_cache));
	world_rt_lod_log_last_tick = -1;
	memset(world_rt_lod_log_bands, 0, sizeof(world_rt_lod_log_bands));
	world_rt_lod_log_switches = 0;
	world_rt_lod_log_pinned = 0;
	world_rt_pin_frame_serial = 0UL;
	world_rt_pin_cinematic = 0;
	world_rt_pin_count = 0;
}

static int world_rt_multi_lod_enabled(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *env = getenv("HALO_RT_MULTI_LOD");

		cached = (env && env[0] == '0' && env[1] == '\0') ? 0 : 1;
	}
	return cached;
}

static int world_rt_multi_lod_log_enabled(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *env = getenv("HALO_RT_MULTI_LOD_LOG");

		cached = (env && env[0] == '1' && env[1] == '\0') ? 1 : 0;
	}
	return cached;
}

static boolean world_rt_lod_object_pinned(long object_index, struct object_datum const *object, boolean in_photo_mode)
{
	short lp;
	real_point3d origin;
	real dx, dy, dz;
	real pin_dist_sq = in_photo_mode ? 144.0f : 64.0f; /* < 12.0 wu in Photo Mode, < 8.0 wu in gameplay */

	if (world_rt_pin_frame_serial != world_rt_frame_serial)
	{
		world_rt_pin_frame_serial = world_rt_frame_serial;
		world_rt_pin_cinematic = (cinematic_in_progress() ||
			director_get_perspective(0) == _director_perspective_scripted) ? 1 : 0;
		world_rt_pin_count = 0;
		if (!world_rt_pin_cinematic)
		{
			for (lp = 0; lp < MAXIMUM_LOCAL_PLAYERS; lp++)
			{
				long player_idx = local_player_get_player_index(lp);
				struct player_datum const *player;
				long veh = NONE;

				if (player_idx == NONE)
					continue;
				player = player_try_and_get(player_idx);
				if (!player || player->unit_index == NONE)
					continue;
				{
					struct object_datum const *uobj = object_try_and_get(player->unit_index);

					if (uobj && uobj->object.parent_object_index != NONE)
						veh = object_get_ultimate_parent(player->unit_index);
				}
				world_rt_pin_units[world_rt_pin_count] = player->unit_index;
				world_rt_pin_vehs[world_rt_pin_count] = veh;
				world_rt_pin_count++;
			}
		}
	}

	if (world_rt_pin_cinematic)
		return TRUE;

	for (lp = 0; lp < world_rt_pin_count; lp++)
	{
		long unit_idx = world_rt_pin_units[lp];
		long veh_idx = world_rt_pin_vehs[lp];

		if (object_index == unit_idx || object->object.parent_object_index == unit_idx)
			return TRUE;
		if (veh_idx != NONE && (object_index == veh_idx || object->object.parent_object_index == veh_idx))
			return TRUE;
	}

	if (object->object.parent_object_index == NONE)
		origin = object->object.position;
	else
		object_get_origin(object_index, &origin);
	dx = origin.x - render.camera.position.x;
	dy = origin.y - render.camera.position.y;
	dz = origin.z - render.camera.position.z;
	if (dx * dx + dy * dy + dz * dz < pin_dist_sq)
		return TRUE;

	return FALSE;
}

/* Evaluate hysteretic band for an object using 480p virtual-pixel thresholds
   calibrated for modern 1440p/4K displays, +-15-20% deadbands, and 15-tick hold:
   Hero LOD0:    init >= 70 px, enter >= 80 px, exit < 60 px
   Mid  LOD1:    init >= 32 px, enter >= 36 px, exit < 27 px
   Far  LOD2:    init >= 14 px, enter >= 16 px, exit < 12 px
   Distant LOD3: < 12 px
   In Photo Mode, simulation ticks (game_time_get) are paused, so hold-tick
   gating is bypassed completely and close/mid/zoomed subjects (>= 40 px or
   < 12 wu) upgrade immediately to Hero LOD0. */
static short world_rt_lod_select_band(long definition, long object_index, struct object_datum const *object, real pixels)
{
	unsigned long slot = (unsigned long)object_index & (WORLD_RT_LOD_CACHE_SIZE - 1);
	struct world_rt_lod_state *state = &world_rt_lod_cache[slot];
	long now_tick = game_time_get();
	boolean in_photo_mode = photo_mode_active() ? TRUE : FALSE;
	boolean pinned = world_rt_lod_object_pinned(object_index, object, in_photo_mode);
	short band, desired;

	if (!valid_real(pixels) || pixels < 0.0f)
		pinned = TRUE;

	if (in_photo_mode)
	{
		if (pinned || pixels >= 40.0f)
			desired = WORLD_RT_LOD_BAND_HERO;
		else if (pixels >= 18.0f)
			desired = WORLD_RT_LOD_BAND_MID;
		else if (pixels >= 8.0f)
			desired = WORLD_RT_LOD_BAND_FAR;
		else
			desired = WORLD_RT_LOD_BAND_DISTANT;

		if (!state->valid || state->object_index != object_index || state->definition != definition)
		{
			state->object_index = object_index;
			state->definition = definition;
			state->last_switch_tick = now_tick;
			state->band = desired;
			state->valid = 1;
		}
		else if (state->band != desired)
		{
			state->band = desired;
			state->last_switch_tick = now_tick;
			world_rt_lod_log_switches++;
		}
		band = desired;
	}
	else if (!state->valid || state->object_index != object_index || state->definition != definition)
	{
		if (pinned || pixels >= 70.0f)
			band = WORLD_RT_LOD_BAND_HERO;
		else if (pixels >= 32.0f)
			band = WORLD_RT_LOD_BAND_MID;
		else if (pixels >= 14.0f)
			band = WORLD_RT_LOD_BAND_FAR;
		else
			band = WORLD_RT_LOD_BAND_DISTANT;

		state->object_index = object_index;
		state->definition = definition;
		state->last_switch_tick = now_tick;
		state->band = band;
		state->valid = 1;
	}
	else if (pinned)
	{
		if (state->band != WORLD_RT_LOD_BAND_HERO)
		{
			state->band = WORLD_RT_LOD_BAND_HERO;
			state->last_switch_tick = now_tick;
			world_rt_lod_log_switches++;
		}
		band = WORLD_RT_LOD_BAND_HERO;
	}
	else
	{
		band = state->band;
		desired = band;

		if (band == WORLD_RT_LOD_BAND_HERO)
		{
			if (pixels < 12.0f)
				desired = WORLD_RT_LOD_BAND_DISTANT;
			else if (pixels < 27.0f)
				desired = WORLD_RT_LOD_BAND_FAR;
			else if (pixels < 60.0f)
				desired = WORLD_RT_LOD_BAND_MID;
		}
		else if (band == WORLD_RT_LOD_BAND_MID)
		{
			if (pixels >= 80.0f)
				desired = WORLD_RT_LOD_BAND_HERO;
			else if (pixels < 12.0f)
				desired = WORLD_RT_LOD_BAND_DISTANT;
			else if (pixels < 27.0f)
				desired = WORLD_RT_LOD_BAND_FAR;
		}
		else if (band == WORLD_RT_LOD_BAND_FAR)
		{
			if (pixels >= 80.0f)
				desired = WORLD_RT_LOD_BAND_HERO;
			else if (pixels >= 36.0f)
				desired = WORLD_RT_LOD_BAND_MID;
			else if (pixels < 12.0f)
				desired = WORLD_RT_LOD_BAND_DISTANT;
		}
		else
		{
			if (pixels >= 80.0f)
				desired = WORLD_RT_LOD_BAND_HERO;
			else if (pixels >= 36.0f)
				desired = WORLD_RT_LOD_BAND_MID;
			else if (pixels >= 16.0f)
				desired = WORLD_RT_LOD_BAND_FAR;
		}

		if (now_tick < state->last_switch_tick)
			state->last_switch_tick = now_tick;

		if (desired != band && (now_tick - state->last_switch_tick) >= WORLD_RT_LOD_HOLD_TICKS)
		{
			state->band = desired;
			state->last_switch_tick = now_tick;
			band = desired;
			world_rt_lod_log_switches++;
		}
	}

	if (world_rt_multi_lod_log_enabled())
	{
		if (band >= 0 && band < WORLD_RT_LOD_BAND_COUNT)
			world_rt_lod_log_bands[band]++;
		if (pinned)
			world_rt_lod_log_pinned++;
		if (world_rt_lod_log_last_tick < 0 || now_tick < world_rt_lod_log_last_tick)
			world_rt_lod_log_last_tick = now_tick;
		else if (now_tick - world_rt_lod_log_last_tick >= 150)
		{
			platform_log("world rt multi-lod: samples hero=%lu (pinned=%lu) mid=%lu far=%lu distant=%lu switches=%lu",
				world_rt_lod_log_bands[WORLD_RT_LOD_BAND_HERO],
				world_rt_lod_log_pinned,
				world_rt_lod_log_bands[WORLD_RT_LOD_BAND_MID],
				world_rt_lod_log_bands[WORLD_RT_LOD_BAND_FAR],
				world_rt_lod_log_bands[WORLD_RT_LOD_BAND_DISTANT],
				world_rt_lod_log_switches);
			world_rt_lod_log_last_tick = now_tick;
			memset(world_rt_lod_log_bands, 0, sizeof(world_rt_lod_log_bands));
			world_rt_lod_log_switches = 0;
			world_rt_lod_log_pinned = 0;
		}
	}
	return band;
}

/* Detail key for a specific Halo LOD slot [0..4] with ordinary rules (1000 px:
below close-up cutoffs). Guaranteed to be inside world_rt_source_details(). */
static short world_rt_detail_at_level(long definition, long object_index, short level, real rules_pixels)
{
	struct model const *model = definition_model(definition);
	struct object_datum *object = object_index != NONE ? object_try_and_get(object_index) : NULL;
	short rules, choice = 0;

	if (!model || !model->regions.address || !model->geometries.address)
		return 0;
	if (rasterizer_debug_options.debug_model_lod != NONE)
		level = (short)PIN(rasterizer_debug_options.debug_model_lod, 0, _world_rt_model_detail_levels - 1);
	else
		level = (short)PIN(level, 0, _world_rt_model_detail_levels - 1);
	rules = model_detail_rules(model, rules_pixels);
	if (object && object->definition_index == definition)
		choice = world_rt_permutation_index(definition, model, object);
	/* Guard custom/mod models that omit geometry across all regions at lower LODs. */
	if (level < _world_rt_model_detail_levels - 1)
	{
		unsigned char const *these = world_rt_permutation_choice(definition, choice);
		short try_level = level;

		while (try_level < _world_rt_model_detail_levels - 1)
		{
			short r, any_geom = FALSE;
			short code = (short)(try_level + _world_rt_model_detail_levels * rules);

			for (r = 0; r < MIN(model->regions.count, MAXIMUM_REGIONS_PER_OBJECT); r++)
			{
				struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r, struct model_region);

				if (model_detail_region_geometry(model, region, these, r, code) != NONE)
				{
					any_geom = TRUE;
					break;
				}
			}
			if (any_geom)
				break;
			try_level++;
		}
		level = try_level;
	}
	return model_detail_key(model, definition, (short)(level + _world_rt_model_detail_levels * rules), choice);
}

/* (an object's detail drawn at pixels on the screen, its own
permutations) */
static short world_rt_detail_at(long definition, long object_index, real pixels)
{
	struct model const *model = definition_model(definition);
	struct object_datum *object = object_index != NONE ? object_try_and_get(object_index) : NULL;
	short level, rules, choice = 0;

	if (!model || !model->regions.address || !model->geometries.address)
		return 0;
	model_detail_drawn(model, pixels, &level, &rules);
	/* (its permutations its own, as render_model draws it) */
	if (object && object->definition_index == definition)
		choice = world_rt_permutation_index(definition, model, object);
	return model_detail_key(model, definition, (short)(level + _world_rt_model_detail_levels * rules), choice);
}

short world_rt_source_detail(long definition, long object_index)
{
	real pixels = 0.0f;

	if (object_index != NONE)
	{
		struct object_datum *object = object_try_and_get(object_index);

		if (object && (object->object.type == _object_type_biped ||
			object->object.type == _object_type_vehicle ||
			object->object.type == _object_type_weapon ||
			(!halo_model_detail_stock() && object->object.type == _object_type_scenery)))
		{
			if (!world_rt_multi_lod_enabled())
			{
				pixels = 1000.0f;
			}
			else
			{
				real screen_pixels = render_objects_port_level_of_detail_pixels(object_index);
				short band = world_rt_lod_select_band(definition, object_index, object, screen_pixels);

				if (band == WORLD_RT_LOD_BAND_HERO)
					return world_rt_detail_at(definition, object_index, 1000.0f);
				if (band == WORLD_RT_LOD_BAND_MID)
					return world_rt_detail_at_level(definition, object_index, 3, 1000.0f);
				if (band == WORLD_RT_LOD_BAND_FAR)
					return world_rt_detail_at_level(definition, object_index, 2, 1000.0f);
				return world_rt_detail_at_level(definition, object_index, 1, 1000.0f);
			}
		}
		else
		{
			pixels = render_objects_port_level_of_detail_pixels(object_index);
		}
	}
	/* (an object at its size on the screen; a view model at 0, as
	first_person_weapons.c draws it) */
	return world_rt_detail_at(definition, object_index, pixels);
}

short world_rt_source_detail_most(long definition, long object_index)
{
	/* (as drawn filling any screen: the most detailed level, the rules
	of the closest view) */
	return world_rt_detail_at(definition, object_index, 1.0e9f);
}

/* Wave 22A: Exact distinct LOD tier rank (0=Near/highest, 1=Mid, 2=Crowd,
 * 3=Far, 4=SuperLow) for (definition, detail), independent of per-node
 * splitting or triangle-count heuristics. */
int world_rt_source_detail_lod_tier(long definition, short detail)
{
	struct model const *model = definition_model(definition);
	short choice, base, rules, seen[5];
	int lvl, seen_count = 0, s;

	if (!model || !model->regions.address || !model->geometries.address)
		return 0;
	choice = (short)(detail / WORLD_RT_DETAIL_STRIDE);
	base = (short)(detail % WORLD_RT_DETAIL_STRIDE);
	rules = (short)(base / _world_rt_model_detail_levels);
	for (lvl = _world_rt_model_detail_levels - 1; lvl >= 0; lvl--)
	{
		short cand = (short)(lvl + _world_rt_model_detail_levels * rules + WORLD_RT_DETAIL_STRIDE * choice);
		int dup = 0;

		if (model_detail_same(model, definition, detail, cand))
			return seen_count;
		for (s = 0; s < seen_count; s++)
		{
			if (model_detail_same(model, definition, cand, seen[s]))
			{
				dup = 1;
				break;
			}
		}
		if (!dup && seen_count < 5)
			seen[seen_count++] = cand;
	}
	return seen_count < 4 ? seen_count : 4;
}

/* Wave 22A: Underlying model ('mode') tag path for a definition (object or FP model). */
char const *world_rt_source_model_name(long definition)
{
	struct object_definition const *object_definition;

	if (definition == NONE)
		return NULL;
	if (definition_is_model(definition))
		return tag_get_name(definition);
	object_definition = definition_object(definition);
	if (object_definition && definition_is_model(object_definition->object.model.index))
		return tag_get_name(object_definition->object.model.index);
	return tag_get_name(definition);
}

/* Wave 22A: 1 if definition is registered directly as a model tag (FP hands/weapons). */
int world_rt_source_is_fp_model(long definition)
{
	return definition_is_model(definition) ? 1 : 0;
}

short world_rt_source_details(long definition, short *details, short maximum)
{
	struct model const *model = definition_model(definition);
	short detail, choice, choices, key, index, count = 0;
	int slot;

	if (!model || !model->regions.address || !model->geometries.address)
		return 0;
	if (definition_is_model(definition))
	{
		if (maximum > 0)
		{
			details[0] = world_rt_source_detail(definition, NONE);
			return 1;
		}
		return 0;
	}
	slot = world_rt_permutations_slot(definition, FALSE);
	choices = slot >= 0 ? world_rt_permutations[slot].count : 1;
	/* (each code world_rt_source_detail can give: each level and rules'
	and each kept choice's, the first of the same geometry) */
	for (choice = 0; choice < choices; choice++)
		for (detail = 0; detail < WORLD_RT_DETAIL_STRIDE && count < maximum; detail++)
		{
			key = model_detail_key(model, definition, detail, choice);
			for (index = 0; index < count && details[index] != key; index++)
				;
			if (index == count)
				details[count++] = key;
		}
	return count;
}

long world_rt_source_definitions(long *definitions, long maximum)
{
	struct tag_iterator iterator;
	struct game_globals *globals;
	long definition, count = 0, existing;
	short index;

	/* Include first-person hands and weapon viewmodels first so weapon
	switches never trigger mid-combat mesh or OMM builds. */
	globals = scenario_get_game_globals();
	for (index = 0; globals && index < (short)globals->first_person_interface.count; index++)
	{
		struct game_globals_first_person_interface const *fp = TAG_BLOCK_GET_ELEMENT(
			&globals->first_person_interface, index, struct game_globals_first_person_interface);
		long model_index = fp->hands.index;

		if (!definition_is_model(model_index))
			continue;
		for (existing = 0; definitions && existing < count && existing < maximum; existing++)
			if (definitions[existing] == model_index)
				break;
		if (definitions && existing < count && existing < maximum)
			continue;
		if (definitions && count < maximum)
			definitions[count] = model_index;
		count++;
	}
	tag_iterator_new(&iterator, WEAPON_DEFINITION_TAG);
	while ((definition = tag_iterator_next(&iterator)) != NONE)
	{
		struct weapon_definition const *weapon = weapon_definition_get(definition);
		long model_index = weapon ? weapon->weapon.interface_definition.first_person_model.index : NONE;

		if (!definition_is_model(model_index))
			continue;
		for (existing = 0; definitions && existing < count && existing < maximum; existing++)
			if (definitions[existing] == model_index)
				break;
		if (definitions && existing < count && existing < maximum)
			continue;
		if (definitions && count < maximum)
			definitions[count] = model_index;
		count++;
	}
	tag_iterator_new(&iterator, OBJECT_DEFINITION_TAG);
	while ((definition = tag_iterator_next(&iterator)) != NONE)
	{
		if (definitions && count < maximum)
			definitions[count] = definition;
		count++;
	}
	return count;
}

void const *world_rt_source_texture_now(struct world_rt_source_map const *map)
{
	struct bitmap_data *bitmap;

	if (map->bitmap == NONE || map->index < 0 || !tag_index_is_group(map->bitmap, BITMAP_GROUP_TAG))
		return NULL;
	bitmap = bitmap_group_try_and_get_bitmap(map->bitmap, map->index);
	if (!bitmap || bitmap->type != _world_rt_bitmap_type_2d)
		return NULL;
	/* (read now, waited for: world_rt_source_texture's, blocking) */
	return _texture_cache_bitmap_get_hardware_format(bitmap, TRUE, TRUE);
}

static long model_mesh(long definition, short detail, struct world_rt_source_mesh *mesh, float (*inverses)[3][4],
	int glows)
{
	struct model const *model;
	int filled = mesh->vertices && mesh->triangles && mesh->triangle_materials && mesh->materials;
	long vertex_room = mesh->vertex_count, triangle_room = mesh->triangle_count, material_room = mesh->material_count;
	long part_room = mesh->part_count;
	short region_index, node_index, node_count;
	int surfaces;

	mesh->vertex_count = mesh->triangle_count = mesh->opaque_count = mesh->material_count = mesh->left_out = 0;
	mesh->part_count = 0;
	if (definition == NONE)
		return 0;
	/* (a model itself: the first-person weapon's and hands') */
	model = definition_model(definition);
	if (!model || !model->nodes.address || model->nodes.count <= 0 || !model->regions.address ||
		!model->geometries.address || model->geometries.count <= 0)
		return 0;
	node_count = (short)MIN(model->nodes.count, WORLD_RT_NODES);
	if (inverses)
	{
		for (node_index = 0; node_index < node_count; node_index++)
		{
			struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);
			real_matrix4x3 const *matrix = &node->runtime_default_inverse_matrix;
			int row;

			/* (its columns the forward, left and up axes, scaled, then its
			position: a model point into the node's space) */
			for (row = 0; row < 3; row++)
			{
				inverses[node_index][row][0] = matrix->scale * (&matrix->forward.i)[row];
				inverses[node_index][row][1] = matrix->scale * (&matrix->left.i)[row];
				inverses[node_index][row][2] = matrix->scale * (&matrix->up.i)[row];
				inverses[node_index][row][3] = (&matrix->position.x)[row];
			}
		}
	}
	for (surfaces = glows ? WORLD_RT_SURFACES_ADDITIVE : WORLD_RT_SURFACES_OPAQUE;
		surfaces <= (glows ? WORLD_RT_SURFACES_ADDITIVE : WORLD_RT_SURFACES_TRANSPARENT); surfaces++)
	{
		long before = mesh->triangle_count;

		for (region_index = 0; region_index < MIN(model->regions.count, MAXIMUM_REGIONS_PER_OBJECT); region_index++)
		{
			struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region);
			/* (the geometry it draws at the detail drawn: none, none traced) */
			short geometry_index = model_detail_region_geometry(model, region,
				world_rt_permutation_choice(definition, (short)(detail / WORLD_RT_DETAIL_STRIDE)), region_index, detail);

			if (!VALID_INDEX(geometry_index, model->geometries.count))
				continue;
			{
				struct world_rt_model_geometry const *geometry = TAG_BLOCK_GET_ELEMENT(&model->geometries, geometry_index,
					struct world_rt_model_geometry);
				long part_index;

				if (geometry->parts.count <= 0 || geometry->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY ||
					!geometry->parts.address)
					continue;
				for (part_index = 0; part_index < geometry->parts.count; part_index++)
				{
					struct world_rt_model_part const *part = TAG_BLOCK_GET_ELEMENT(&geometry->parts, part_index,
						struct world_rt_model_part);

					/* (the transparent ones counted, left out) */
					if (surfaces == WORLD_RT_SURFACES_TRANSPARENT)
					{
						struct world_rt_source_mesh counted;

						memset(&counted, 0, sizeof(counted));
						model_part_add(&counted, model, part, region_index, surfaces, node_count, FALSE, 0, 0, 0, 0);
						mesh->left_out += counted.triangle_count;
						continue;
					}
					if (!model_part_add(mesh, model, part, region_index, surfaces, node_count, filled, vertex_room,
						triangle_room, material_room, part_room))
						return 0;
				}
			}
		}
		if (surfaces == WORLD_RT_SURFACES_OPAQUE || surfaces == WORLD_RT_SURFACES_ADDITIVE)
			mesh->opaque_count = mesh->triangle_count;
		(void)before;
	}
	return mesh->triangle_count;
}

long world_rt_source_model_mesh(long definition, short detail, struct world_rt_source_mesh *mesh,
	float (*inverses)[3][4])
{
	return model_mesh(definition, detail, mesh, inverses, FALSE);
}

long world_rt_source_model_glows(long definition, short detail, struct world_rt_source_mesh *mesh)
{
	return model_mesh(definition, detail, mesh, NULL, TRUE);
}

unsigned long world_rt_source_image(unsigned int image)
{
	return xgpu_image_serial(image);
}

unsigned long world_rt_source_texture_evictions(void)
{
	return texture_cache_port_evictions;
}

void const *world_rt_source_texture(struct world_rt_source_map const *map)
{
	struct bitmap_data *bitmap;

	if (map->bitmap == NONE || map->index < 0 || !tag_index_is_group(map->bitmap, BITMAP_GROUP_TAG))
		return NULL;
	bitmap = bitmap_group_try_and_get_bitmap(map->bitmap, map->index);
	/* (a 2D one alone: the rays' alpha maps and the rest are) */
	if (!bitmap || bitmap->type != _world_rt_bitmap_type_2d)
		return NULL;
	return _texture_cache_bitmap_get_hardware_format(bitmap, FALSE, TRUE);
}

unsigned long world_rt_source_lightmap_size(struct world_rt_source_map const *map)
{
	struct bitmap_data const *bitmap;

	if (map->bitmap == NONE || map->index < 0 || !tag_index_is_group(map->bitmap, BITMAP_GROUP_TAG))
		return 0;
	/* (the bitmap tag's own block, its texels never read: the lightmap
	page's width and height as the lightmap tool laid it out) */
	bitmap = bitmap_group_try_and_get_bitmap(map->bitmap, map->index);
	if (!bitmap || bitmap->width <= 0 || bitmap->height <= 0)
		return 0;
	return (unsigned long)(unsigned short)bitmap->width | (unsigned long)(unsigned short)bitmap->height << 16;
}

/* (world_rt_source_still) whether a name (length of it) is among the
scenario's script string constants (NUL-separated): what the scripts can
name an object or a device group by */
static int still_script_string(struct scenario const *scenario, char const *name, size_t length)
{
	char const *strings = (char const *)scenario->hs_string_constants.address, *at, *end;

	if (!strings || scenario->hs_string_constants.size <= 0 || !length)
		return 0;
	end = strings + scenario->hs_string_constants.size;
	for (at = strings; at < end; at += strnlen(at, (size_t)(end - at)) + 1)
	{
		if ((size_t)(end - at) > length && !memcmp(at, name, length) && !at[length])
			return 1;
	}
	return 0;
}

/* whether a placement's name is one the scripts name (a name out of the
table's range taken as named) */
static int still_script_named(short name_index)
{
	struct scenario *scenario = global_scenario_get();
	struct scenario_object_name const *name;

	if (name_index == NONE)
		return 0;
	if (!scenario || !scenario->object_names.address || name_index < 0 || name_index >= scenario->object_names.count)
		return 1;
	name = TAG_BLOCK_GET_ELEMENT(&scenario->object_names, name_index, struct scenario_object_name);
	return still_script_string(scenario, name->name, strnlen(name->name, sizeof(name->name)));
}

/* the scenario's device groups that can change, found once a map (devices.c:
a group's value is set by a control using it as its position group
(device_controls.c's device_group_set_desired_value), by a machine moving on
its position group (device_machines.c's doors), by the scripts by the group's
name (hs.c's device_group_set) or by a device they name (device_set_power,
device_set_position: that device's power and position groups)). A group none
of those reach keeps its initial value for the map: a light fixture on it
never changes. Devices made later than the first question are not seen here;
a light of theirs that changes is demoted by the renderer */
#define STILL_GROUPS 256
#define STILL_GROUP_BYTES 0x34
static struct
{
	void const *scenario;
	unsigned char changes[STILL_GROUPS];
} still_groups;

static void still_group_mark(short group)
{
	if (group >= 0 && group < STILL_GROUPS)
		still_groups.changes[group] = 1;
}

static int still_group_changes(short group)
{
	struct scenario *scenario = global_scenario_get();

	if (group == NONE)
		return 0;
	if (!scenario || group < 0 || group >= scenario->device_groups.count || group >= STILL_GROUPS ||
		!scenario->device_groups.address)
		return 1;
	if (still_groups.scenario != scenario)
	{
		struct object_iterator iterator;
		struct object_datum const *object;
		long index;

		memset(still_groups.changes, 0, sizeof(still_groups.changes));
		/* (by its name: scenario_device_group's first 32 bytes, devices.c) */
		for (index = 0; index < scenario->device_groups.count && index < STILL_GROUPS; index++)
		{
			char const *name = (char const *)scenario->device_groups.address + index * STILL_GROUP_BYTES;

			if (still_script_string(scenario, name, strnlen(name, 32)))
				still_groups.changes[index] = 1;
		}
		object_iterator_new(&iterator, _object_mask_device, 0);
		while ((object = (struct object_datum const *)object_iterator_next(&iterator)) != NULL)
		{
			struct device_datum const *device = (struct device_datum const *)object;

			if (object->object.type == _object_type_control || object->object.type == _object_type_machine)
				still_group_mark(device->device.position_group_index);
			if (still_script_named(object->object.name_index))
			{
				still_group_mark(device->device.power_group_index);
				still_group_mark(device->device.position_group_index);
			}
		}
		still_groups.scenario = scenario;
	}
	return still_groups.changes[group];
}

/* (its answers: by the datum's absolute index, its handle and class, 1
still, -1 not, 0 not yet asked; forgotten with the map) */
#define STILL_SLOTS 8192
static struct
{
	long handle;
	signed char still;
} still_cache[STILL_SLOTS];

static void placed_forget(void);

/* ---------- active structure BSP cluster PVS (XGPU_WORLD_AO_MESH_CLUSTER_PVS) */

extern void halo_world_rt_cluster_pvs(void const *data, unsigned long size);

static short last_pvs_bsp_index = NONE;
static unsigned long last_pvs_map_id = 0ul;
static struct structure_bsp const *last_pvs_bsp = NULL;
static int last_pvs_sent = 0;

static void world_rt_cluster_pvs_reset(void)
{
	last_pvs_bsp_index = NONE;
	last_pvs_map_id = 0ul;
	last_pvs_bsp = NULL;
}

static void world_rt_cluster_pvs_sync(void)
{
#ifndef HARNESS_H
	static uint32_t payload[XGPU_WORLD_RT_CLUSTER_PVS_MAX_WORDS];
	short bsp_index = world_rt_source_bsp();
	unsigned long map_id = cache_files_tags_generation();
	struct structure_bsp *bsp = bsp_index != NONE ? global_structure_bsp_get() : NULL;
	uint32_t cluster_count, row_words, flags, total_words, c, w, tail_mask;
	long raw_count, needed_bytes;

	if (bsp_index == last_pvs_bsp_index && map_id == last_pvs_map_id && bsp == last_pvs_bsp)
		return;
	last_pvs_bsp_index = bsp_index;
	last_pvs_map_id = map_id;
	last_pvs_bsp = bsp;
	if (!bsp || bsp_index == NONE || bsp->clusters.count <= 0 || !bsp->cluster_data.address)
	{
		if (last_pvs_sent)
		{
			halo_world_rt_cluster_pvs(NULL, 0ul);
			last_pvs_sent = 0;
		}
		return;
	}
	raw_count = bsp->clusters.count;
	flags = 0u;
	if (raw_count > (long)XGPU_WORLD_RT_CLUSTER_PVS_MAX_CLUSTERS)
	{
		cluster_count = XGPU_WORLD_RT_CLUSTER_PVS_MAX_CLUSTERS;
		flags |= 1u;
	}
	else
	{
		cluster_count = (uint32_t)raw_count;
	}
	/* Verify cluster_data holds all rows before calling
	structure_bsp_get_cluster_pvs (which asserts bounds in debug builds). */
	needed_bytes = raw_count * (long)BIT_VECTOR_SIZE_IN_BYTES(raw_count);
	if (raw_count > MAXIMUM_CLUSTERS_PER_STRUCTURE || bsp->cluster_data.size < needed_bytes)
	{
		if (last_pvs_sent)
		{
			halo_world_rt_cluster_pvs(NULL, 0ul);
			last_pvs_sent = 0;
		}
		return;
	}
	row_words = (cluster_count + 31u) / 32u;
	tail_mask = (cluster_count & 31u) ? ((1u << (cluster_count & 31u)) - 1u) : 0xffffffffu;
	payload[0] = ((uint32_t)(map_id & 0xfffful) << 16u) | ((uint32_t)(unsigned short)bsp_index & 0xffffu);
	payload[1] = cluster_count;
	payload[2] = row_words;
	payload[3] = flags;
	for (c = 0u; c < cluster_count; c++)
	{
		unsigned long *row = structure_bsp_get_cluster_pvs(bsp, (short)c);
		uint32_t *dst = &payload[XGPU_WORLD_RT_CLUSTER_PVS_HEADER_WORDS + c * row_words];

		for (w = 0u; w < row_words; w++)
		{
			uint32_t word = row ? (uint32_t)row[w] : 0u;

			if (w + 1u == row_words)
				word &= tail_mask;
			dst[w] = word;
		}
		dst[c >> 5u] |= (1u << (c & 31u));
	}
	total_words = XGPU_WORLD_RT_CLUSTER_PVS_HEADER_WORDS + cluster_count * row_words;
	halo_world_rt_cluster_pvs(payload, (unsigned long)total_words * (unsigned long)sizeof(uint32_t));
	last_pvs_sent = 1;
#endif
}

void world_rt_source_still_forget(void)
{
	memset(still_cache, 0, sizeof(still_cache));
	still_groups.scenario = NULL;
	placed_forget();
	world_rt_cluster_pvs_reset();
	world_rt_tag_class_reset();
	world_rt_pin_frame_serial = 0UL;
}

void world_rt_source_still_check(void)
{
	static long last = -1;
	long now = object_header_data && object_header_data->valid ?
		(long)(unsigned short)object_header_data->next_identifier : -1;

	/* (the objects' next handle gone back: the array emptied (its
	identifiers seeded again, data_delete_all) or a game state read, its
	next handles the same as some already answered for. a10's start gave a
	crewman the handle an exhaust of BSP 7 had had: the placed answer kept
	for the exhaust made the crewman placed, held by lt2's bake wherever a
	frame first saw him, a still set unlike any before) */
	if (last >= 0 && now >= 0 && now < last)
		world_rt_source_still_forget();
	last = now;
	world_rt_frame_serial++;
	if (world_rt_frame_serial == 0UL)
		world_rt_frame_serial = 1UL;
	world_rt_cluster_pvs_sync();
}

int world_rt_source_still(long object_index)
{
	unsigned long slot = (unsigned long)object_index & 0xffffu;
	struct object_datum const *object;
	struct object_definition const *definition;
	int still;

	if (object_index == NONE)
		return 0;
	if (slot < STILL_SLOTS && still_cache[slot].still && still_cache[slot].handle == object_index)
		return still_cache[slot].still > 0;
	object = (struct object_datum const *)object_try_and_get(object_index);
	if (!object)
		return 0;
	definition = object->definition_index != NONE ?
		(struct object_definition const *)tag_get(OBJECT_DEFINITION_TAG, object->definition_index) : NULL;
	/* (by its type: scenery, sound scenery and light fixtures alone; units,
	vehicles, items, projectiles and garbage have physics or are held, and
	machines and controls move by their device groups) */
	still = definition && (object->object.type == _object_type_scenery ||
		object->object.type == _object_type_sound_scenery || object->object.type == _object_type_light_fixture);
	/* (attached to nothing: a child moves with its parent) */
	still = still && object->object.parent_object_index == NONE;
	/* (no animation graph: scenery_new plays its definition's looping
	animation where it has one, scenery.c) */
	still = still && definition->object.animation_graph.index == NONE;
	/* (a light fixture whose device groups, if any, never change: no
	control, machine, script or scripted device sets them, still_group_changes) */
	if (still && object->object.type == _object_type_light_fixture)
	{
		struct device_datum const *device = (struct device_datum const *)object;

		still = !still_group_changes(device->device.power_group_index) &&
			!still_group_changes(device->device.position_group_index);
	}
	/* (and not named by the scripts: object_teleport, object_destroy,
	device_set_power and the like reach an object by its name) */
	still = still && !still_script_named(object->object.name_index);
	if (slot < STILL_SLOTS)
	{
		still_cache[slot].handle = object_index;
		still_cache[slot].still = still ? 1 : -1;
	}
	return still;
}

/* the scenario's placements of the kinds the lightmaps were made with
(scenery, machines, controls, light fixtures: struct scenario's blocks,
their elements' sizes tag_schema_scenario.c's, as world_sdf.c's
sdf_scenery_kinds), each one's definition and position, sorted by x: made
the first time they are asked for in a scenario, let go of with the map */
struct placed_entry
{
	long definition;
	float position[3];
};
static struct
{
	void const *scenario;
	struct placed_entry *entries;
	long count;
} placed;
/* (world_rt_source_placed's answers, as world_rt_source_still's: 1 placed,
-1 not, 0 not yet asked) */
static struct
{
	long handle;
	signed char placed;
} placed_cache[STILL_SLOTS];

static void placed_forget(void)
{
	free(placed.entries);
	memset(&placed, 0, sizeof(placed));
	memset(placed_cache, 0, sizeof(placed_cache));
}

static int placed_order(void const *a, void const *b)
{
	float x = ((struct placed_entry const *)a)->position[0], y = ((struct placed_entry const *)b)->position[0];

	return x < y ? -1 : x > y;
}

static void placed_make(struct scenario *scenario)
{
	struct tag_block const *blocks[4], *palettes[4];
	static long const sizes[4] = { 0x48, 0x40, 0x40, 0x58 };
	long room = 0, index;
	int kind;

	free(placed.entries);
	memset(&placed, 0, sizeof(placed));
	placed.scenario = scenario;
	blocks[0] = &scenario->scenery;
	palettes[0] = &scenario->scenery_palette;
	blocks[1] = &scenario->machines;
	palettes[1] = &scenario->machine_palette;
	blocks[2] = &scenario->controls;
	palettes[2] = &scenario->control_palette;
	blocks[3] = &scenario->light_fixtures;
	palettes[3] = &scenario->light_fixtures_palette;
	for (kind = 0; kind < 4; kind++)
		room += blocks[kind]->address && blocks[kind]->count > 0 ? blocks[kind]->count : 0;
	placed.entries = room ? malloc((size_t)room * sizeof(*placed.entries)) : NULL;
	for (kind = 0; placed.entries && kind < 4; kind++)
	{
		for (index = 0; blocks[kind]->address && index < blocks[kind]->count; index++)
		{
			struct scenario_object_datum const *placement = (struct scenario_object_datum const *)
				((char const *)blocks[kind]->address + index * sizes[kind]);
			struct placed_entry *entry = &placed.entries[placed.count];

			if (!palettes[kind]->address || placement->palette_entry_index < 0 ||
				placement->palette_entry_index >= palettes[kind]->count)
				continue;
			entry->definition = TAG_BLOCK_GET_ELEMENT(palettes[kind], placement->palette_entry_index,
				struct scenario_object_palette_entry)->reference.index;
			if (entry->definition == NONE)
				continue;
			entry->position[0] = placement->position.x;
			entry->position[1] = placement->position.y;
			entry->position[2] = placement->position.z;
			placed.count++;
		}
	}
	if (placed.count > 1)
		qsort(placed.entries, (size_t)placed.count, sizeof(*placed.entries), placed_order);
}

/* whether an object (scenery or a device on no other object) stands at one
of the scenario's placements of its definition */
static int placed_found(struct object_datum const *object)
{
	struct scenario *scenario = global_scenario_get();
	long low = 0, high, index;

	if (!scenario || object->object.parent_object_index != NONE || (object->object.type != _object_type_scenery &&
		object->object.type != _object_type_machine && object->object.type != _object_type_control &&
		object->object.type != _object_type_light_fixture))
		return 0;
	if (placed.scenario != scenario)
		placed_make(scenario);
	high = placed.count;
	while (low < high)
	{
		long middle = (low + high) / 2;

		if (placed.entries[middle].position[0] < object->object.position.x)
			low = middle + 1;
		else
			high = middle;
	}
	for (index = low; index < placed.count && placed.entries[index].position[0] == object->object.position.x; index++)
	{
		if (placed.entries[index].definition == object->definition_index &&
			placed.entries[index].position[1] == object->object.position.y &&
			placed.entries[index].position[2] == object->object.position.z)
			return 1;
	}
	return 0;
}

int world_rt_source_placed(long object_index)
{
	unsigned long slot = (unsigned long)object_index & 0xffffu;
	struct object_datum const *object;
	int found;

	if (object_index == NONE)
		return 0;
	if (slot < STILL_SLOTS && placed_cache[slot].placed && placed_cache[slot].handle == object_index)
		return placed_cache[slot].placed > 0;
	object = (struct object_datum const *)object_try_and_get(object_index);
	if (!object)
		return 0;
	found = placed_found(object);
	if (slot < STILL_SLOTS)
	{
		placed_cache[slot].handle = object_index;
		placed_cache[slot].placed = found ? 1 : -1;
	}
	return found;
}

void const *world_rt_source_cube_texture(struct world_rt_source_map const *map)
{
	struct bitmap_data *bitmap;

	if (map->bitmap == NONE || map->index < 0 || !tag_index_is_group(map->bitmap, BITMAP_GROUP_TAG))
		return NULL;
	bitmap = bitmap_group_try_and_get_bitmap(map->bitmap, map->index);
	/* (as the game's gel pass loads it: rasterizer_environment_port_gel_textures) */
	if (!bitmap || bitmap->type != _world_rt_bitmap_type_cube_map)
		return NULL;
	return _texture_cache_bitmap_get_hardware_format(bitmap, TRUE, TRUE);
}

void world_rt_source_texels_free(unsigned long *texels)
{
	xgpu_texture_texels_free(texels);
}

unsigned long *world_rt_source_texels(struct world_rt_source_map const *map, unsigned long largest,
	unsigned long *width, unsigned long *height)
{
	struct bitmap_group *group;
	struct bitmap_data const *bitmap;
	DWORD const *header;

	*width = *height = 0;
	if (map->bitmap == NONE || map->index < 0 || !tag_index_is_group(map->bitmap, BITMAP_GROUP_TAG) ||
		!(group = bitmap_group_get(map->bitmap)) || !group->bitmaps.address || map->index >= group->bitmaps.count)
		return NULL;
	/* (loaded as a draw loads it, and waited for: dynamic_lights_bounce.c's
	read of a base map) */
	header = texture_cache_port_load((unsigned long)map->bitmap, (unsigned long)map->index);
	bitmap = TAG_BLOCK_GET_ELEMENT(&group->bitmaps, map->index, struct bitmap_data);
	if (!header || !bitmap || !bitmap->base_address || bitmap->type != _world_rt_bitmap_type_2d)
		return NULL;
	return xgpu_texture_texels((unsigned int)header[3], (unsigned int)header[4],
		(unsigned char const *)bitmap->base_address, largest, width, height);
}

short world_rt_source_definition(long definition, float sphere[4], int *item)
{
	struct object_definition const *object_definition;
	struct model const *model;

	sphere[0] = sphere[1] = sphere[2] = sphere[3] = 0.0f;
	*item = FALSE;
	if (definition == NONE)
		return 0;
	model = definition_model(definition);
	if (definition_is_model(definition))
		return model && model->nodes.address ? (short)MIN(model->nodes.count, WORLD_RT_NODES) : 0;
	object_definition = definition_object(definition);
	if (!object_definition || !model || !model->nodes.address || model->nodes.count <= 0)
		return 0;
	sphere[0] = object_definition->object.bounding_offset.x;
	sphere[1] = object_definition->object.bounding_offset.y;
	sphere[2] = object_definition->object.bounding_offset.z;
	sphere[3] = object_definition->object.bounding_radius;
	*item = object_definition->object.type == _object_type_weapon || object_definition->object.type == _object_type_equipment ||
		object_definition->object.type == _object_type_garbage;
	return (short)MIN(model->nodes.count, WORLD_RT_NODES);
}

/* the first-person weapon's and hands' models as last drawn: each local
player's, its models and their nodes (world space), the unit holding them,
the frame drawn in, and the view's camera then (its eye, forward and up) */
static struct
{
	long model;
	long unit;
	unsigned long frame;
	short node_count;
	struct world_proxies_frame frames[WORLD_RT_NODES];
	float eye[3], forward[3], up[3];
} first_person_drawn[MAXIMUM_LOCAL_PLAYERS][2];
static unsigned long first_person_frame;

void world_rt_source_first_person_drawn(short local_player_index, int which, long model_index, long unit_index,
	real_matrix4x3 const *nodes)
{
	struct model const *model;
	short node_index;

	if (local_player_index < 0 || local_player_index >= MAXIMUM_LOCAL_PLAYERS || which < 0 || which > 1 ||
		model_index == NONE || !nodes)
		return;
	model = model_definition_get(model_index);
	if (!model || !model->nodes.address)
		return;
	first_person_drawn[local_player_index][which].model = model_index;
	first_person_drawn[local_player_index][which].unit = unit_index;
	first_person_drawn[local_player_index][which].frame = first_person_frame;
	first_person_drawn[local_player_index][which].node_count = (short)MIN(model->nodes.count, WORLD_RT_NODES);
	memcpy(first_person_drawn[local_player_index][which].eye, &render.camera.position.x, sizeof(float[3]));
	memcpy(first_person_drawn[local_player_index][which].forward, &render.camera.forward.i, sizeof(float[3]));
	memcpy(first_person_drawn[local_player_index][which].up, &render.camera.up.i, sizeof(float[3]));
	for (node_index = 0; node_index < first_person_drawn[local_player_index][which].node_count; node_index++)
	{
		struct world_proxies_frame *frame = &first_person_drawn[local_player_index][which].frames[node_index];
		real_matrix4x3 const *matrix = &nodes[node_index];
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			frame->axes[0][axis] = matrix->scale * (&matrix->forward.i)[axis];
			frame->axes[1][axis] = matrix->scale * (&matrix->left.i)[axis];
			frame->axes[2][axis] = matrix->scale * (&matrix->up.i)[axis];
			frame->position[axis] = (&matrix->position.x)[axis];
		}
	}
}

/* a camera's axes, forward, left and up, unit and square (its up made
square to its forward); FALSE where it has none */
static int first_person_axes(float const forward[3], float const up[3], float axes[3][3])
{
	float length;
	int k;

	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	if (!(length > 0.0f))
		return FALSE;
	for (k = 0; k < 3; k++)
		axes[0][k] = forward[k] / length;
	axes[1][0] = up[1] * axes[0][2] - up[2] * axes[0][1];
	axes[1][1] = up[2] * axes[0][0] - up[0] * axes[0][2];
	axes[1][2] = up[0] * axes[0][1] - up[1] * axes[0][0];
	length = sqrtf(axes[1][0] * axes[1][0] + axes[1][1] * axes[1][1] + axes[1][2] * axes[1][2]);
	if (!(length > 0.0f))
		return FALSE;
	for (k = 0; k < 3; k++)
		axes[1][k] /= length;
	axes[2][0] = axes[0][1] * axes[1][2] - axes[0][2] * axes[1][1];
	axes[2][1] = axes[0][2] * axes[1][0] - axes[0][0] * axes[1][2];
	axes[2][2] = axes[0][0] * axes[1][1] - axes[0][1] * axes[1][0];
	return TRUE;
}

/* a world vector seen from one camera's axes (then) carried to another's
(now): as the view model is, fixed in the view */
static void first_person_carry(float const then[3][3], float const now[3][3], float const v[3], float out[3])
{
	float local[3];
	int i, k;

	for (i = 0; i < 3; i++)
		local[i] = then[i][0] * v[0] + then[i][1] * v[1] + then[i][2] * v[2];
	for (k = 0; k < 3; k++)
		out[k] = now[0][k] * local[0] + now[1][k] * local[1] + now[2][k] * local[2];
}

/* Recovered animation_graph->nodes entry layout (matching first_person_weapons.c). */
struct world_rt_animation_graph_node
{
	char name[TAG_STRING_LENGTH + 1];
	byte reserved[0x20];
};
typedef char verify_world_rt_animation_graph_node_size[
	sizeof(struct world_rt_animation_graph_node) == 0x40 ? 1 : -1];

static struct
{
	int inited;
	int valid;
	long model;
	long animation_graph;
	short node_count;
	short remap[WORLD_RT_NODES];
} first_person_remap[2];

static int first_person_remap_get(int which, long model_index, long anim_graph_index, short *out_count)
{
	struct model const *model;
	struct animation_graph const *anim_graph;
	short model_nodes, graph_nodes, model_node_index, node_index;
	int valid;

	if (which < 0 || which > 1 || model_index == NONE || anim_graph_index == NONE)
		return 0;
	if (first_person_remap[which].inited &&
		first_person_remap[which].model == model_index &&
		first_person_remap[which].animation_graph == anim_graph_index)
	{
		*out_count = first_person_remap[which].node_count;
		return first_person_remap[which].valid;
	}
	model = model_definition_get(model_index);
	anim_graph = animation_graph_definition_get(anim_graph_index);
	first_person_remap[which].inited = 1;
	first_person_remap[which].valid = 0;
	first_person_remap[which].model = model_index;
	first_person_remap[which].animation_graph = anim_graph_index;
	first_person_remap[which].node_count = 0;
	if (!model || !model->nodes.address || !anim_graph || !anim_graph->nodes.address)
		return 0;
	model_nodes = (short)MIN(model->nodes.count, WORLD_RT_NODES);
	graph_nodes = (short)MIN(anim_graph->nodes.count, MAXIMUM_NODES_PER_ANIMATION);
	valid = model_nodes > 0 && graph_nodes > 0;
	for (model_node_index = 0; model_node_index < model_nodes; model_node_index++)
	{
		struct model_node const *model_node = TAG_BLOCK_GET_ELEMENT(
			&model->nodes, model_node_index, struct model_node);
		short mapped = NONE;

		for (node_index = 0; node_index < graph_nodes; node_index++)
		{
			struct world_rt_animation_graph_node const *graph_node = TAG_BLOCK_GET_ELEMENT(
				&anim_graph->nodes, node_index, struct world_rt_animation_graph_node);

			if (!strcmp(model_node->name, graph_node->name))
			{
				mapped = node_index;
				break;
			}
		}
		first_person_remap[which].remap[model_node_index] = mapped;
		if (mapped == NONE)
			valid = 0;
	}
	first_person_remap[which].node_count = model_nodes;
	first_person_remap[which].valid = valid;
	*out_count = model_nodes;
	return valid;
}

#ifndef HALO_VR
/* Zero-lag live sampling of local player 0's current-frame first-person weapon (which=0)
and hands (which=1) node matrices directly from first_person_weapon_render_update()'s fresh
node_matrices[] before world_ao_window_begin() runs, eliminating the 1-frame animation lag
of first_person_drawn[] (which is only recorded later during first_person_weapon_draw()). */
static short first_person_live_sample(int which, long *out_model, long *out_unit,
	struct world_proxies_frame *frames, short maximum, int *suppress_fallback)
{
	long player_index, unit_index, weapon_index, anim_graph_index, model_index;
	struct unit_datum const *unit;
	struct weapon_datum const *weapon;
	struct weapon_definition const *weapon_definition;
	struct animation_graph const *anim_graph;
	struct real_matrix4x3 const *graph_nodes;
	short node_count, count, node_index;

	*suppress_fallback = 0;
	if (which < 0 || which > 1 || render.local_player_index != 0)
		return 0;
	if (!viewmodel_is_visible())
	{
		*suppress_fallback = 1;
		return 0;
	}
	player_index = local_player_get_player_index(0);
	if (player_index == NONE)
		return 0;
	unit_index = player_get(player_index)->unit_index;
	if (unit_index == NONE)
		return 0;
	unit = unit_try_and_get(unit_index);
	if (!unit)
		return 0;
	if (!local_player_is_first_person(0) || unit->unit.current_zoom_level != NONE)
	{
		*suppress_fallback = 1;
		return 0;
	}
	if (rasterizer_debug_options.active_camouflage_enabled)
	{
		real super_amount;

		if (render_interpolation_unit_camouflage(unit_index, &super_amount) > 0.0f)
		{
			*suppress_fallback = 1;
			return 0;
		}
	}
	weapon_index = unit_inventory_get_weapon(unit_index, unit->unit.current_weapon_index);
	if (weapon_index == NONE || first_person_weapon_get_local_index(weapon_index) != 0)
		return 0;
	weapon = weapon_try_and_get(weapon_index);
	if (!weapon)
		return 0;
	weapon_definition = weapon_definition_get(weapon->definition_index);
	if (!weapon_definition)
		return 0;
	anim_graph_index = weapon_definition->weapon.interface_definition.first_person_animations.index;
	if (anim_graph_index == NONE)
		return 0;
	if (which == 0)
	{
		model_index = weapon_definition->weapon.interface_definition.first_person_model.index;
	}
	else
	{
		struct game_globals const *globals = scenario_get_game_globals();
		struct game_globals_first_person_interface const *fp_iface;

		if (!globals || globals->first_person_interface.count <= 0 || !globals->first_person_interface.address)
			return 0;
		fp_iface = TAG_BLOCK_GET_ELEMENT(&globals->first_person_interface, 0,
			struct game_globals_first_person_interface);
		model_index = fp_iface->hands.index;
	}
	if (model_index == NONE)
	{
		*suppress_fallback = 1;
		return 0;
	}
	anim_graph = animation_graph_definition_get(anim_graph_index);
	if (!anim_graph || anim_graph->nodes.count <= 0)
		return 0;
	if (!first_person_remap_get(which, model_index, anim_graph_index, &node_count) || node_count <= 0)
		return 0;
	graph_nodes = first_person_weapon_get_node_matrix(0, 0);
	if (!graph_nodes)
		return 0;
	count = MIN(node_count, maximum);
	for (node_index = 0; node_index < count; node_index++)
	{
		short graph_node_index = first_person_remap[which].remap[node_index];
		struct real_matrix4x3 const *matrix;
		struct world_proxies_frame *frame = &frames[node_index];
		int axis;

		if (graph_node_index < 0 || graph_node_index >= anim_graph->nodes.count ||
			graph_node_index >= MAXIMUM_NODES_PER_ANIMATION)
			return 0;
		matrix = &graph_nodes[graph_node_index];
		for (axis = 0; axis < 3; axis++)
		{
			frame->axes[0][axis] = matrix->scale * (&matrix->forward.i)[axis];
			frame->axes[1][axis] = matrix->scale * (&matrix->left.i)[axis];
			frame->axes[2][axis] = matrix->scale * (&matrix->up.i)[axis];
			frame->position[axis] = (&matrix->position.x)[axis];
		}
	}
	*out_model = model_index;
	*out_unit = unit_index;
	return count;
}
#endif

short world_rt_source_first_person(int which, long *model, long *unit, struct world_proxies_frame *frames, short maximum)
{
	short count;
	float then[3][3], now[3][3];
#ifndef HALO_VR
	int suppress_fallback = 0;

	count = first_person_live_sample(which, model, unit, frames, maximum, &suppress_fallback);
	if (count > 0)
		return count;
	if (suppress_fallback)
		return 0;
#endif
	/* (fallback: dead-spectate / VR / edge cases — the first local player's,
	drawn since world_rt_source_first_person_next) */
	if (which < 0 || which > 1 || first_person_drawn[0][which].frame != first_person_frame ||
		!first_person_drawn[0][which].node_count)
		return 0;
	if (first_person_drawn[0][which].unit != NONE && !unit_try_and_get(first_person_drawn[0][which].unit))
	{
		first_person_drawn[0][which].node_count = 0;
		first_person_drawn[0][which].unit = NONE;
		return 0;
	}
	if (rasterizer_debug_options.active_camouflage_enabled && first_person_drawn[0][which].unit != NONE)
	{
		real super_amount;

		if (render_interpolation_unit_camouflage(first_person_drawn[0][which].unit, &super_amount) > 0.0f)
			return 0;
	}
	count = MIN(first_person_drawn[0][which].node_count, maximum);
	*model = first_person_drawn[0][which].model;
	*unit = first_person_drawn[0][which].unit;
	memcpy(frames, first_person_drawn[0][which].frames, sizeof(*frames) * (size_t)count);
	/* (drawn in the frame before, fixed in that view: placed in this one's,
	where its pixels are, the view's own camera now; its animation's step
	since is the frame's alone) */
	if (render.local_player_index == 0 &&
		first_person_axes(first_person_drawn[0][which].forward, first_person_drawn[0][which].up, then) &&
		first_person_axes(&render.camera.forward.i, &render.camera.up.i, now))
	{
		short node_index;
		int axis, k;

		for (node_index = 0; node_index < count; node_index++)
		{
			float offset[3], carried[3];

			for (axis = 0; axis < 3; axis++)
			{
				first_person_carry((float const (*)[3])then, (float const (*)[3])now, frames[node_index].axes[axis],
					carried);
				memcpy(frames[node_index].axes[axis], carried, sizeof(carried));
			}
			for (k = 0; k < 3; k++)
				offset[k] = frames[node_index].position[k] - first_person_drawn[0][which].eye[k];
			first_person_carry((float const (*)[3])then, (float const (*)[3])now, offset, carried);
			for (k = 0; k < 3; k++)
				frames[node_index].position[k] = (&render.camera.position.x)[k] + carried[k];
		}
	}
	return count;
}

void world_rt_source_first_person_next(void)
{
	first_person_frame++;
}

void world_rt_source_first_person_forget(void)
{
	memset(first_person_drawn, 0, sizeof(first_person_drawn));
	memset(first_person_remap, 0, sizeof(first_person_remap));
	first_person_frame++;
}

short world_rt_source_node_permutations(long definition, short node_index)
{
	struct collision_model const *collision_model = definition_collision_model(definition);
	struct collision_node const *collision_node;

	if (!collision_model || !collision_model->nodes.address || node_index < 0 ||
		node_index >= collision_model->nodes.count)
	{
		return 0;
	}
	collision_node = TAG_BLOCK_GET_ELEMENT(&collision_model->nodes, node_index, struct collision_node);
	return collision_node->bsps.address ? (short)collision_node->bsps.count : 0;
}

long world_rt_source_node(long definition, short node_index, short permutation, float *triangles, long maximum)
{
	struct collision_bsp const *bsp = node_collision_bsp(definition_collision_model(definition), node_index,
		permutation);
	long count = bsp ? world_scene_collision_fan(bsp, NULL) : 0;

	if (!triangles || count <= 0)
		return count;
	/* (fanned whole, then: the caller's room is the count it was told) */
	if (count > maximum)
		return 0;
	return world_scene_collision_fan(bsp, triangles);
}

char const *world_rt_source_name(long definition)
{
	return definition == NONE ? "none" : tag_get_name(definition);
}

int world_rt_source_shader_type(long shader_index)
{
	return shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		(int)shader_definition_get(shader_index)->base.type : -1;
}

/* ---------- an object's shading as drawn (its additive parts' glows,
world_rt_source_glow) */

/* (render_interpolation.c: an object's shading as it is drawn) */
float const *render_interpolation_object_function_values(long object_index);
union real_rgb_color const *render_interpolation_object_change_colors(long object_index);
float render_interpolation_game_time_sec(long ticks);

int world_rt_source_shading(long id, struct world_rt_source_shading *shading)
{
	struct object_datum *object = object_try_and_get(id);
	float const *values;
	union real_rgb_color const *colours;
	int index;

	memset(shading, 0, sizeof(*shading));
	if (!object)
		return FALSE;
	values = render_interpolation_object_function_values(id);
	colours = render_interpolation_object_change_colors(id);
	for (index = 0; index < 4; index++)
	{
		union real_rgb_color const *colour = colours ? &colours[index] : &object->object.outgoing_change_colors[index];

		shading->values[index] = values ? values[index] : object->object.outgoing_function_values[index];
		shading->colours[index][0] = colour->red;
		shading->colours[index][1] = colour->green;
		shading->colours[index][2] = colour->blue;
	}
	shading->time = render_interpolation_game_time_sec(game_time_get());
	for (index = 0; index < MAXIMUM_REGIONS_PER_OBJECT && index < 8; index++)
		shading->permutations[index] = object->object.region_permutations[index];
	shading->destroyed = object->object.regions_destroyed_flags;
	return TRUE;
}

static unsigned int world_rt_eval_rgb(real_rgb_color const *color);

long world_rt_source_definition_shaders(long definition, long *shaders, long maximum)
{
	struct model const *model = definition_model(definition);
	long index, count = 0;

	if (!model || !model->shaders.address)
		return 0;
	for (index = 0; index < model->shaders.count && count < maximum; index++)
	{
		struct world_rt_model_shader_reference const *reference =
			TAG_BLOCK_GET_ELEMENT(&model->shaders, index, struct world_rt_model_shader_reference);

		if (reference->shader.index != NONE)
			shaders[count++] = reference->shader.index;
	}
	return count;
}

int world_rt_source_model_colours_with_shading(long id, long shader_index, double game_time,
	struct world_rt_source_shading const *shading, unsigned int *si, unsigned int *cc)
{
	struct shader const *shader = shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(shader_index) : NULL;
	struct world_rt_shader_model const *model = (void const *)shader;
	byte const *tag = (byte const *)shader;
	real_rgb_color colour, change;
	unsigned long seed = (unsigned long)id;
	real phase, fraction;
	short change_source, source;

	*si = 0;
	*cc = 0x00FFFFFFu;
	if (!shader)
		return FALSE;
	/* (an environment shader drawn on a model: rasterizer_xbox_models.c's
	rasterizer_model_draw_environment_shader, no self-illumination, a white
	change colour) */
	if (shader->base.type == _world_rt_shader_type_environment)
		return TRUE;
	if (shader->base.type != _world_rt_shader_type_model)
		return FALSE;
	if (!shading)
		return FALSE;
	/* (rasterizer_xbox_models.c's _rasterizer_model_draw: the
	self-illumination's phase, random by the object unless the shader says
	not, its animation's lerp at the frame's time, by its colour source;
	the change colour its source's, else white) */
	phase = TEST_FLAG(*(word const *)(tag + 0x6C), 0) ? 0.0f : real_seed_random(&seed);
	fraction = model->self_illumination_animation_period != 0.0f ?
		periodic_function_evaluate(model->self_illumination_animation_function,
			game_time / model->self_illumination_animation_period + phase) : 0.0f;
	colour.red = model->self_illumination_lower.red + (model->self_illumination_upper.red -
		model->self_illumination_lower.red) * fraction;
	colour.green = model->self_illumination_lower.green + (model->self_illumination_upper.green -
		model->self_illumination_lower.green) * fraction;
	colour.blue = model->self_illumination_lower.blue + (model->self_illumination_upper.blue -
		model->self_illumination_lower.blue) * fraction;
	source = model->self_illumination_color_source;
	if (source > 0 && source < 5)
	{
		colour.red *= shading->colours[source - 1][0];
		colour.green *= shading->colours[source - 1][1];
		colour.blue *= shading->colours[source - 1][2];
	}
	change_source = *(short const *)(tag + 0x4C);
	if (change_source > 0 && change_source < 5)
	{
		change.red = shading->colours[change_source - 1][0];
		change.green = shading->colours[change_source - 1][1];
		change.blue = shading->colours[change_source - 1][2];
		*cc = world_rt_eval_rgb(&change);
	}
	*si = world_rt_eval_rgb(&colour);
	return TRUE;
}

int world_rt_source_model_colours(long id, long shader_index, double game_time, unsigned int *si, unsigned int *cc)
{
	struct world_rt_source_shading shading;
	struct world_rt_source_shading const *shading_ptr =
		world_rt_source_shading(id, &shading) ? &shading : NULL;

	return world_rt_source_model_colours_with_shading(id, shader_index, game_time, shading_ptr, si, cc);
}

/* (rasterizer_xbox_transparent_geometry.c's: a transparent generic or
chicago shader's draw as an object's glow) */
short rasterizer_transparent_glow(struct shader *shader, struct render_animation const *animation, real game_time,
	struct pixel_shader_definition *program, long maps[4], unsigned long *map_flags, real transforms[4][2][4],
	real *fade);

static int source_glow(long shader_index, struct world_rt_source_shading const *shading, real game_time,
	struct world_rt_glow *glow, struct world_rt_source_map maps[4]);

int world_rt_source_glow(long shader_index, struct world_rt_source_shading const *shading, struct world_rt_glow *glow,
	struct world_rt_source_map maps[4])
{
	return source_glow(shader_index, shading, (real)world_rt_source_game_time(), glow, maps);
}

/* (still: at game time 0; shading an object's functions and change
colours, NULL the structure's, which its draw gives none of: no animation,
so each stage's colour its own function's, its fade 1) */
int world_rt_source_glow_still(long shader_index, struct world_rt_source_shading const *shading,
	struct world_rt_glow *glow, struct world_rt_source_map maps[4])
{
	return source_glow(shader_index, shading, 0.0f, glow, maps);
}

static int source_glow(long shader_index, struct world_rt_source_shading const *shading, real game_time,
	struct world_rt_glow *glow, struct world_rt_source_map maps[4])
{
	struct shader *shader = shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(shader_index) : NULL;
	struct shader *glow_shader = shader;
	struct
	{
		struct world_rt_shader_transparent base;
		struct tag_block stages;
	} shader_copy;
	struct pixel_shader_definition program;
	struct render_animation animation;
	real_rgb_color colours[4];
	real values[4], transforms[4][2][4], fade;
	long bitmaps[4];
	unsigned long map_flags;
	short map_count;
	int index, alpha_multiply_add = FALSE;

	if (!shader)
		return FALSE;
	if ((shader->base.type == _world_rt_shader_type_transparent_generic ||
		shader->base.type == _world_rt_shader_type_transparent_chicago) &&
		((struct world_rt_shader_transparent const *)shader)->framebuffer_blend_function ==
			WORLD_RT_FRAMEBUFFER_BLEND_ALPHA_MULTIPLY_ADD)
	{
		size_t copy_size = shader->base.type == _world_rt_shader_type_transparent_generic ?
			sizeof(shader_copy) : sizeof(shader_copy.base) + 4;

		memset(&shader_copy, 0, sizeof(shader_copy));
		memcpy(&shader_copy, shader, copy_size);
		shader_copy.base.framebuffer_blend_function = WORLD_RT_FRAMEBUFFER_BLEND_ADD;
		glow_shader = (struct shader *)&shader_copy;
		alpha_multiply_add = TRUE;
	}
	/* (an object's: its functions and change colours as drawn; none's,
	functions 0 and white) */
	for (index = 0; index < 4; index++)
	{
		values[index] = shading ? shading->values[index] : 0.0f;
		colours[index].red = shading ? shading->colours[index][0] : 1.0f;
		colours[index].green = shading ? shading->colours[index][1] : 1.0f;
		colours[index].blue = shading ? shading->colours[index][2] : 1.0f;
	}
	animation.values = values;
	animation.colors = colours;
	/* (no shading: drawn as the structure's draws are, with no animation, so
	that a stage its object's function would drive takes its own function's
	colour and a faded draw its whole light, not an object's of functions 0
	and change colours white, which took the light of a fade-sourced glow
	and the colour of a change-coloured one) */
	map_count = rasterizer_transparent_glow(glow_shader, shading ? &animation : NULL, game_time, &program, bitmaps,
		&map_flags, transforms, &fade);
	if (map_count <= 0 || map_count > 4)
		return FALSE;
	if (alpha_multiply_add)
		map_flags |= WORLD_RT_GLOW_FLAG_ALPHA_MULTIPLY_ADD;
	glow->combiner_count = (unsigned int)program.combiner_count;
	glow->final_abcd = (unsigned int)program.final_combiner_inputs_abcd;
	glow->final_efg = (unsigned int)program.final_combiner_inputs_efg;
	glow->map_count = (unsigned int)map_count;
	glow->map_flags = (unsigned int)map_flags;
	glow->fade = fade;
	for (index = 0; index < 8; index++)
	{
		glow->rgb_inputs[index] = (unsigned int)program.rgb_inputs[index];
		glow->rgb_outputs[index] = (unsigned int)program.rgb_outputs[index];
		glow->alpha_inputs[index] = (unsigned int)program.alpha_inputs[index];
		glow->alpha_outputs[index] = (unsigned int)program.alpha_outputs[index];
		glow->c0[index] = (unsigned int)program.constant_0[index];
		glow->c1[index] = (unsigned int)program.constant_1[index];
	}
	memcpy(glow->transforms, transforms, sizeof(glow->transforms));
	for (index = 0; index < 4; index++)
	{
		maps[index].bitmap = index < map_count ? bitmaps[index] : NONE;
		maps[index].index = 0;
	}
	return TRUE;
}

/* ---------- the engine's one material evaluation (~/dev/rt2-material-pass.md)

What lt/material.glsl reads of a shader's tag to compute what the original
passes combine (rasterizer_xbox_environment.c's lightmap and diffuse
texture passes' combiners, the design's section 1.1), with nothing of the
passes: the same tag fields, the same maps as the draws bind them (each a
group's bitmap of the draw's permutation, or the game's default texture of
the usage where there is none: rasterizer_set_texture's), the same scales,
and the constants quantized to the 8-bit values the combiners read. */

/* (rasterizer_xbox_environment.c's shader_environment_definition, whole) */
struct world_rt_eval_environment_diffuse
{
	word flags;
	short pad02;
	byte reserved04[0x18];
	struct tag_reference base_map;
	byte reserved2C[0x18];
	short detail_map_function;
	short pad46;
	real primary_detail_map_scale;
	struct tag_reference primary_detail_map;
	real secondary_detail_map_scale;
	struct tag_reference secondary_detail_map;
	byte reserved70[0x18];
	short micro_detail_map_function;
	short pad8A;
	real micro_detail_map_scale;
	struct tag_reference micro_detail_map;
	real_rgb_color material_color;
	byte reservedAC[0xC];
	real bump_map_scale;
	struct tag_reference bump_map;
	real_vector2d runtime_bump_map_scale;
	byte reservedD4[0x40];
};

struct world_rt_eval_environment_self_illumination
{
	word flags;
	short pad02;
	byte reserved04[0x18];
	real_rgb_color primary_on_color, primary_off_color;
	short primary_animation_function;
	short pad36;
	real primary_animation_period, primary_animation_phase;
	byte reserved40[0x18];
	real_rgb_color secondary_on_color, secondary_off_color;
	short secondary_animation_function;
	short pad72;
	real secondary_animation_period, secondary_animation_phase;
	byte reserved7C[0x18];
	real_rgb_color plasma_on_color, plasma_off_color;
	short plasma_animation_function;
	short padAE;
	real plasma_animation_period, plasma_animation_phase;
	byte reservedB8[0x18];
	real map_scale;
	struct tag_reference map;
};

struct world_rt_eval_environment_specular
{
	word flags;
	short type;
	long unused04[4];
	real brightness;
	long unused18[5];
	real_rgb_color view_perpendicular_color, view_parallel_color;
	long unused44[4];
};

struct world_rt_eval_environment_reflection
{
	word flags;
	short type;
	real lightmap_brightness_scale;
	long unused1[7];
	real view_perpendicular_brightness, view_parallel_brightness;
	long unused2[4];
	real mirror_index_of_refraction, mirror_depth;
	long unused3[4];
	struct tag_reference cube_map;
	long unused4[4];
};

struct world_rt_eval_environment
{
	struct shader shader;
	word flags;
	short type;
	real lens_flare_spacing;
	struct tag_reference lens_flare;
	long unused[11];
	struct world_rt_eval_environment_diffuse diffuse;
	struct world_rt_eval_environment_self_illumination self_illumination;
	byte reserved23C[0x18];
	struct world_rt_eval_environment_specular specular;
	struct world_rt_eval_environment_reflection reflection;
};

/* (its layout the hit's mirror's, world_rt_shader_environment, where that
has the same maps) */
/* (shader_model's: its flags, detail function and mask where M2 reads them,
rasterizer_xbox_models.c's shader_model_properties, beside the hit's
mirror's maps) */
typedef char verify_world_rt_eval_model_maps[offsetof(struct world_rt_shader_model, multipurpose_map) == 0xBC &&
	offsetof(struct world_rt_shader_model, detail_map_scale) == 0xD8 && offsetof(struct world_rt_shader_model, flags) == 0x28 ?
	1 : -1];
typedef char verify_world_rt_eval_environment_base_map[
	offsetof(struct world_rt_eval_environment, diffuse.base_map) == 0x88 ? 1 : -1];
typedef char verify_world_rt_eval_environment_primary_detail_map[
	offsetof(struct world_rt_eval_environment, diffuse.primary_detail_map) == 0xB8 ? 1 : -1];
typedef char verify_world_rt_eval_environment_bump_map[
	offsetof(struct world_rt_eval_environment, diffuse.bump_map) == 0x128 ? 1 : -1];

enum
{
	/* (rasterizer_xbox_environment.c's flags) */
	_world_rt_eval_environment_alpha_tested_bit = 0,
	_world_rt_eval_environment_bump_map_is_specular_mask_bit = 1,
	_world_rt_eval_environment_true_atmospheric_fog_bit = 2,
	_world_rt_eval_rescale_detail_maps_bit = 0,
	_world_rt_eval_self_illumination_unfiltered_bit = 0,
	_world_rt_eval_specular_overbright_bit = 0,
	_world_rt_eval_specular_extra_shiny_bit = 1,
	_world_rt_eval_specular_lightmap_bit = 2,
	_world_rt_eval_reflection_dynamic_mirror_bit = 0,
	/* (a bitmap's type, and the default textures' usages: rasterizer_
	set_texture's, as the environment's passes ask) */
	_world_rt_eval_bitmap_2d = 0,
	_world_rt_eval_bitmap_cube = 2,
	_world_rt_eval_usage_additive = 0,
	_world_rt_eval_usage_multiplicative = 1,
	_world_rt_eval_usage_detail = 2,
	_world_rt_eval_usage_bump = 3,
};

/* (bitmaps_inlines.h's real_rgb_color_to_pixel32, and decals.c's
real_a_rgb_color_to_pixel32, real_alpha_to_pixel32: the same rounding, so
the evaluation reads the combiners' own 8-bit constants) */
static unsigned int world_rt_eval_byte(real value)
{
	return (unsigned int)((long)__builtin_rint((double)value * 255.0) & 0xff);
}

static unsigned int world_rt_eval_rgb(real_rgb_color const *color)
{
	return world_rt_eval_byte(color->blue) | (world_rt_eval_byte(color->green) << 8) |
		(world_rt_eval_byte(color->red) << 16);
}

static unsigned int world_rt_eval_argb(real alpha, real_rgb_color const *color)
{
	return world_rt_eval_rgb(color) | ((unsigned int)((long)__builtin_rint((double)alpha * 255.0)) << 24);
}

/* a map as a draw binds it (rasterizer_set_texture): the tag's bitmap of
the permutation, where it has one of the type; else the default texture's
bitmap of the usage (bitmap NONE: none at all); its size (the mods'
scale in: rasterizer_bitmap_map_dimensions') */
static void world_rt_eval_map(long bitmap_group, short type, short usage, short permutation,
	struct world_rt_source_map *map, short size[2])
{
	struct bitmap_data *bitmap = NULL;

	map->bitmap = NONE;
	map->index = 0;
	size[0] = size[1] = 0;
	if (bitmap_group != NONE)
	{
		long count = bitmap_group_get(bitmap_group)->bitmaps.count;

		if (count > 0)
		{
			bitmap = bitmap_group_try_and_get_bitmap(bitmap_group, (short)(permutation % count));
			if (bitmap && bitmap->type == type)
			{
				map->bitmap = bitmap_group;
				map->index = (short)(permutation % count);
			}
			else
				bitmap = NULL;
		}
	}
	if (!bitmap)
	{
		long default_group = global_rasterizer_data->default_textures[type].index;

		if (default_group != NONE)
			bitmap = bitmap_group_try_and_get_bitmap(default_group, usage);
		if (bitmap)
		{
			map->bitmap = default_group;
			map->index = usage;
		}
	}
	if (bitmap)
	{
		real scale = mod_bitmaps_size_scale(bitmap);

		size[0] = bitmap->width;
		size[1] = bitmap->height;
		if (scale != 1.f)
		{
			size[0] = (short)((real)bitmap->width * scale + 0.5f);
			size[1] = (short)((real)bitmap->height * scale + 0.5f);
		}
	}
}

/* Returns 1 if shader_model's texture_animation (at offset 0xFC) has valid, finite,
non-zero UV scroll/rotation channels that should be evaluated per frame. */
static int world_rt_shader_model_has_texture_animation(struct shader_texture_animation const *anim)
{
	if (!anim)
		return 0;
	if (anim->u_source < 0 || anim->u_source >= NUMBER_OF_OBJECT_FUNCTION_REFERENCES ||
		anim->v_source < 0 || anim->v_source >= NUMBER_OF_OBJECT_FUNCTION_REFERENCES ||
		anim->r_source < 0 || anim->r_source >= NUMBER_OF_OBJECT_FUNCTION_REFERENCES)
		return 0;
	if (anim->u_function < 0 || anim->u_function >= NUMBER_OF_TRANSITION_FUNCTIONS ||
		anim->v_function < 0 || anim->v_function >= NUMBER_OF_TRANSITION_FUNCTIONS ||
		anim->r_function < 0 || anim->r_function >= NUMBER_OF_TRANSITION_FUNCTIONS)
		return 0;
	if (!isfinite(anim->u_period) || !isfinite(anim->u_phase) || !isfinite(anim->u_scale) ||
		!isfinite(anim->v_period) || !isfinite(anim->v_phase) || !isfinite(anim->v_scale) ||
		!isfinite(anim->r_period) || !isfinite(anim->r_phase) || !isfinite(anim->r_scale) ||
		!isfinite(anim->r_center.x) || !isfinite(anim->r_center.y))
		return 0;
	return anim->u_scale != 0.0f || anim->v_scale != 0.0f || anim->r_scale != 0.0f;
}

int world_rt_source_material_eval(long shader_index, short permutation, int as_model, struct world_rt_source_eval *eval)
{
	struct shader const *shader = shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(shader_index) : NULL;
	struct world_rt_eval_environment const *environment;
	struct world_rt_material_eval *record = &eval->record;
	short base[2], primary[2], secondary[2], micro[2], unused[2];
	real rescale[6];
	int map;

	memset(eval, 0, sizeof(*eval));
	for (map = 0; map < WORLD_RT_EVAL_MAPS; map++)
		eval->maps[map].bitmap = NONE;
	/* (every class: the shader's intensity as the lightmap tool baked it,
	its radiosity power x colour of emitted light, linearized keeping the
	tool's luminance, in the one unit: lt_emitters.c's rule, its energy
	class's factor left out; xgpu_stream.h's intensity) */
	if (shader && shader->base.radiosity.power > 0.0f && isfinite(shader->base.radiosity.power))
	{
		float colour[3];

		colour[0] = shader->base.radiosity.color_of_emitted_light.red;
		colour[1] = shader->base.radiosity.color_of_emitted_light.green;
		colour[2] = shader->base.radiosity.color_of_emitted_light.blue;
		lt_light_colour_tool(colour, record->intensity);
		for (map = 0; map < 3; map++)
			record->intensity[map] *= shader->base.radiosity.power * LT_TOOL_K;
		record->radiosity_power = shader->base.radiosity.power;
	}
	if (shader && shader->base.type == _world_rt_shader_type_model)
	{
		/* (shader_model, M2: what its pass's combiners take of the tag
		alone, its detail function and mask, whether the detail is after
		the reflection, its true atmospheric fog (rasterizer_xbox_models.c's
		set_environment_shader_pixel_shader); its maps, scales and the
		object's colours are the draw's own: lt/material_draw.frag's MODEL) */
		byte const *tag = (byte const *)shader;
		word flags = *(word const *)(tag + 0x28);
		short function = *(short const *)(tag + 0xD4), mask = *(short const *)(tag + 0xD6);

		if (function < 0 || function > 2 || mask < 0 || mask > 8)
			return 0;
		record->class_bits = 2u /* XGPU_WORLD_RT_EVAL_CLASS_MODEL */ | ((unsigned int)function << 6) |
			((unsigned int)mask << 8) | (TEST_FLAG(flags, 0) ? 1u << 12 : 0u) | (TEST_FLAG(flags, 4) ? 1u << 13 : 0u);
		if (world_rt_shader_model_has_texture_animation((struct shader_texture_animation const *)(tag + 0xFC)))
			record->class_bits |= 1u << 20; /* XGPU_WORLD_RT_EVAL_BIT_ANIMATED */
		/* (and for a ray's hit, which has no draw: the maps as the draw
		binds them, the scales and the reflection's constants of the tag,
		xgpu_stream.h's model class) */
		{
			struct world_rt_shader_model const *model = (void const *)shader;
			real_rgb_color const *perpendicular_tint = (real_rgb_color const *)(tag + 0x148);
			real_rgb_color const *parallel_tint = (real_rgb_color const *)(tag + 0x158);
			short unused[2];

			world_rt_eval_map(model->base_map.index, _world_rt_eval_bitmap_2d, _world_rt_eval_usage_multiplicative,
				permutation, &eval->maps[0], unused);
			world_rt_eval_map(model->detail_map.index, _world_rt_eval_bitmap_2d, _world_rt_eval_usage_detail,
				permutation, &eval->maps[1], unused);
			world_rt_eval_map(model->multipurpose_map.index, _world_rt_eval_bitmap_2d,
				_world_rt_eval_usage_multiplicative, permutation, &eval->maps[2], unused);
			record->detail_scale[0] = model->map_u_scale;
			record->detail_scale[1] = model->map_v_scale;
			record->detail_scale[2] = model->detail_map_scale;
			record->detail_scale[3] = model->detail_map_scale * *(real const *)(tag + 0xEC);
			record->bump_scale[0] = *(real const *)(tag + 0x13C);
			record->bump_scale[1] = *(real const *)(tag + 0x140);
			record->specular_brightness = *(real const *)(tag + 0x144);
			record->lightmap_brightness_scale = *(real const *)(tag + 0x154);
			record->reflection_perpendicular = world_rt_eval_rgb(perpendicular_tint);
			record->reflection_parallel = world_rt_eval_rgb(parallel_tint);
			/* (its reflection's cube map, for lt2's reflections to match
			classic's brightness: xgpu_vulkan_lt2_reflect_scale.c; the
			tag's reference's index, rasterizer_xbox_models.c's
			reflection_cube_map at 0x170) */
			eval->maps[6].bitmap = *(long const *)(tag + 0x170);
			eval->maps[6].index = 0;
		}
		return 1;
	}
	if (!shader || shader->base.type != _world_rt_shader_type_environment || permutation < 0)
		return 0;
	environment = (void const *)shader;
	/* (drawn on a model: rasterizer_xbox_models.c's
	rasterizer_model_draw_environment_shader, a model's combiners with the
	environment's detail function, no detail mask, no self-illumination, a
	white change colour, the reflection's mask the base and detail maps'
	alphas, the cutout the bump map's alpha; its maps the draw's own) */
	if (as_model)
	{
		if (environment->diffuse.detail_map_function < 0 || environment->diffuse.detail_map_function > 2)
			return 0;
		record->class_bits = 2u /* XGPU_WORLD_RT_EVAL_CLASS_MODEL */ |
			((unsigned int)environment->diffuse.detail_map_function << 6) |
			(TEST_FLAG(environment->flags, _world_rt_eval_environment_true_atmospheric_fog_bit) ? 1u << 13 : 0u) |
			(1u << 14) /* XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL */;
		/* (for a ray's hit, as the model class's: the draw's maps, base,
		primary detail, the bump map where alpha-tested (its stage 2), its
		scales and its reflection's constants, the reflection pass's
		brightnesses and the specular colours) */
		{
			short unused[2];

			world_rt_eval_map(environment->diffuse.base_map.index, _world_rt_eval_bitmap_2d,
				_world_rt_eval_usage_multiplicative, permutation, &eval->maps[0], unused);
			world_rt_eval_map(environment->diffuse.primary_detail_map.index, _world_rt_eval_bitmap_2d,
				_world_rt_eval_usage_detail, permutation, &eval->maps[1], unused);
			world_rt_eval_map(TEST_FLAG(environment->flags, _world_rt_eval_environment_alpha_tested_bit) ?
				environment->diffuse.bump_map.index : NONE, _world_rt_eval_bitmap_2d,
				_world_rt_eval_usage_multiplicative, permutation, &eval->maps[2], unused);
			record->detail_scale[0] = record->detail_scale[1] = 1.0f;
			record->detail_scale[2] = record->detail_scale[3] = environment->diffuse.primary_detail_map_scale;
			record->specular_brightness = environment->reflection.view_perpendicular_brightness;
			record->lightmap_brightness_scale = environment->reflection.view_parallel_brightness;
			record->reflection_perpendicular = world_rt_eval_rgb(&environment->specular.view_perpendicular_color);
			record->reflection_parallel = world_rt_eval_rgb(&environment->specular.view_parallel_color);
			/* (its reflection's cube map, as the model draw binds it:
			rasterizer_xbox_models.c's environment shader on a model) */
			eval->maps[6].bitmap = environment->reflection.cube_map.index;
			eval->maps[6].index = 0;
		}
		return 1;
	}
	/* (the passes assert these: rasterizer_xbox_environment.c) */
	if (environment->type < 0 || environment->type > 2 || environment->diffuse.detail_map_function < 0 ||
		environment->diffuse.detail_map_function > 2 || environment->diffuse.micro_detail_map_function < 0 ||
		environment->diffuse.micro_detail_map_function > 2)
		return 0;
	/* (xgpu_stream.h's XGPU_WORLD_RT_EVAL_*: the environment class, its
	type and functions, animated: its values sent every frame) */
	record->class_bits = 1u | ((unsigned int)environment->type << 4) |
		((unsigned int)environment->diffuse.detail_map_function << 6) |
		((unsigned int)environment->diffuse.micro_detail_map_function << 8) | (1u << 20);
	if (TEST_FLAG(environment->flags, _world_rt_eval_environment_alpha_tested_bit))
		record->class_bits |= 1u << 10;
	if (TEST_FLAG(environment->flags, _world_rt_eval_environment_bump_map_is_specular_mask_bit))
		record->class_bits |= 1u << 11;
	/* (the texture pass's maps: stage 0 multiplicative, 1-3 detail) */
	world_rt_eval_map(environment->diffuse.base_map.index, _world_rt_eval_bitmap_2d, _world_rt_eval_usage_multiplicative,
		permutation, &eval->maps[0], base);
	world_rt_eval_map(environment->diffuse.primary_detail_map.index, _world_rt_eval_bitmap_2d, _world_rt_eval_usage_detail,
		permutation, &eval->maps[1], primary);
	world_rt_eval_map(environment->diffuse.secondary_detail_map.index, _world_rt_eval_bitmap_2d,
		_world_rt_eval_usage_detail, permutation, &eval->maps[2], secondary);
	world_rt_eval_map(environment->diffuse.micro_detail_map.index, _world_rt_eval_bitmap_2d, _world_rt_eval_usage_detail,
		permutation, &eval->maps[3], micro);
	/* (the lightmap pass's: the bump map, none where it is the specular
	mask; the self-illumination map, additive) */
	world_rt_eval_map(TEST_FLAG(environment->flags, _world_rt_eval_environment_bump_map_is_specular_mask_bit) ? NONE :
		environment->diffuse.bump_map.index, _world_rt_eval_bitmap_2d, _world_rt_eval_usage_bump, permutation,
		&eval->maps[4], unused);
	if (environment->self_illumination.map.index != NONE)
	{
		struct world_rt_eval_environment_self_illumination const *si = &environment->self_illumination;
		int si_anim = 0;

		record->class_bits |= 1u << 12;
		if (TEST_FLAG(si->flags, _world_rt_eval_self_illumination_unfiltered_bit))
			record->class_bits |= 1u << 13;
		if (si->primary_animation_function > 1 && si->primary_animation_period != 0.0f &&
			(si->primary_on_color.red != si->primary_off_color.red ||
			si->primary_on_color.green != si->primary_off_color.green ||
			si->primary_on_color.blue != si->primary_off_color.blue))
			si_anim = 1;
		if (si->secondary_animation_function > 1 && si->secondary_animation_period != 0.0f &&
			(si->secondary_on_color.red != si->secondary_off_color.red ||
			si->secondary_on_color.green != si->secondary_off_color.green ||
			si->secondary_on_color.blue != si->secondary_off_color.blue))
			si_anim = 1;
		if (si->plasma_animation_function > 1 && si->plasma_animation_period != 0.0f &&
			(si->plasma_on_color.red > 0.0f || si->plasma_on_color.green > 0.0f ||
			si->plasma_on_color.blue > 0.0f))
			si_anim = 1;
		if (!si_anim)
		{
			real u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f, u2 = 0.0f, v2 = 0.0f;

			shader_environment_texture_animation_evaluate(shader, 0.0f, &u0, &v0);
			shader_environment_texture_animation_evaluate(shader, 0.173f, &u1, &v1);
			shader_environment_texture_animation_evaluate(shader, 0.419f, &u2, &v2);
			if (u0 != u1 || v0 != v1 || u0 != u2 || v0 != v2)
				si_anim = 1;
		}
		if (si_anim)
			record->class_bits |= 1u << 22; /* XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_ANIMATED */
		world_rt_eval_map(si->map.index, _world_rt_eval_bitmap_2d,
			_world_rt_eval_usage_additive, permutation, &eval->maps[5], unused);
	}
	/* (the reflection pass, where it draws: its brightnesses and type; its
	cube map no 2D slot (the reflected light is the traced one, the design's
	R2), but a cube's below) */
	if ((environment->reflection.view_perpendicular_brightness > 0.0f ||
		environment->reflection.view_parallel_brightness > 0.0f) && environment->reflection.cube_map.index != NONE &&
		environment->reflection.type >= 0 && environment->reflection.type <= 2)
	{
		record->class_bits |= (1u << 19) | ((unsigned int)environment->reflection.type << 14);
		/* (the cube map in its own slot all the same, XGPU_WORLD_RT_EVAL_MAP_CUBE, as a cube: what lt2's
		reflections measure classic's brightness by, xgpu_vulkan_lt2_reflect_scale.c; no hit reads it) */
		eval->maps[6].bitmap = environment->reflection.cube_map.index;
		eval->maps[6].index = 0;
	}
	/* (the mirror pass, where it draws: rasterizer_xbox_environment.c's
	_reflection_mirror_draw, by the flag and a brightness, its cube map
	none of its) */
	if (TEST_FLAG(environment->reflection.flags, _world_rt_eval_reflection_dynamic_mirror_bit) &&
		(environment->reflection.view_perpendicular_brightness > 0.0f ||
		environment->reflection.view_parallel_brightness > 0.0f))
		record->class_bits |= 1u << 21;
	if (TEST_FLAG(environment->specular.flags, _world_rt_eval_specular_overbright_bit))
		record->class_bits |= 1u << 16;
	if (TEST_FLAG(environment->specular.flags, _world_rt_eval_specular_extra_shiny_bit))
		record->class_bits |= 1u << 17;
	if (TEST_FLAG(environment->specular.flags, _world_rt_eval_specular_lightmap_bit))
		record->class_bits |= 1u << 18;
	/* (the texture pass's scales: rasterizer_xbox_environment.c's
	_diffuse_texture_draw) */
	if (TEST_FLAG(environment->diffuse.flags, _world_rt_eval_rescale_detail_maps_bit) && primary[0] && primary[1] &&
		secondary[0] && secondary[1] && micro[0] && micro[1])
	{
		rescale[0] = (real)base[0] / (real)primary[0];
		rescale[1] = (real)base[1] / (real)primary[1];
		rescale[2] = (real)base[0] / (real)secondary[0];
		rescale[3] = (real)base[1] / (real)secondary[1];
		rescale[4] = (real)base[0] / (real)micro[0];
		rescale[5] = (real)base[1] / (real)micro[1];
	}
	else
		rescale[0] = rescale[1] = rescale[2] = rescale[3] = rescale[4] = rescale[5] = 1.0f;
	record->detail_scale[0] = rescale[0] * environment->diffuse.primary_detail_map_scale;
	record->detail_scale[1] = rescale[1] * environment->diffuse.primary_detail_map_scale;
	record->detail_scale[2] = rescale[2] * environment->diffuse.secondary_detail_map_scale;
	record->detail_scale[3] = rescale[3] * environment->diffuse.secondary_detail_map_scale;
	record->detail_scale[4] = rescale[4] * environment->diffuse.micro_detail_map_scale;
	record->detail_scale[5] = rescale[5] * environment->diffuse.micro_detail_map_scale;
	/* (the lightmap pass's: _lightmap_draw) */
	record->bump_scale[0] = environment->diffuse.runtime_bump_map_scale.i;
	record->bump_scale[1] = environment->diffuse.runtime_bump_map_scale.j;
	record->illumination_scale = environment->self_illumination.map_scale;
	record->material_color = world_rt_eval_rgb(&environment->diffuse.material_color);
	record->plasma_on = world_rt_eval_rgb(&environment->self_illumination.plasma_on_color);
	record->plasma_off = world_rt_eval_rgb(&environment->self_illumination.plasma_off_color);
	/* (the reflection pass's constants: _reflection_draw; the mirror pass's
	the same, its stage 3's) */
	if (record->class_bits & ((1u << 19) | (1u << 21)))
	{
		record->reflection_perpendicular = world_rt_eval_argb(
			PIN(environment->reflection.view_perpendicular_brightness, 0.0f, 1.0f),
			&environment->specular.view_perpendicular_color);
		record->reflection_parallel = world_rt_eval_argb(PIN(environment->reflection.view_parallel_brightness, 0.0f, 1.0f),
			&environment->specular.view_parallel_color);
	}
	record->specular_brightness = environment->specular.brightness;
	record->lightmap_brightness_scale = environment->reflection.lightmap_brightness_scale;
	record->specular_perpendicular = world_rt_eval_rgb(&environment->specular.view_perpendicular_color);
	record->specular_parallel = world_rt_eval_rgb(&environment->specular.view_parallel_color);
	return 1;
}

void const *world_rt_source_shader_address(long shader_index)
{
	return shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		(void const *)shader_definition_get(shader_index) : NULL;
}

long world_rt_source_shader_index(void const *address)
{
	struct tag_iterator iterator;
	long tag_index;

	if (!address)
		return NONE;
	tag_iterator_new(&iterator, NONE);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		if (tag_index_is_group(tag_index, SHADER_DEFINITION_TAG) &&
			(void const *)shader_definition_get(tag_index) == address)
			return tag_index;
	}
	return NONE;
}

void world_rt_source_material_of_shader(long shader_index, struct world_rt_source_material *material)
{
	material_describe(shader_index, material);
}

double world_rt_source_game_time(void)
{
	return global_frame_parameters.game_time_sec;
}

/* a periodic function's mean over its period (the midpoints of
WORLD_RT_STILL_SAMPLES equal parts: its table's lookups, the same on every
machine) */
#define WORLD_RT_STILL_SAMPLES 32
static real world_rt_periodic_mean(short function)
{
	real sum = 0.0f;
	long k;

	for (k = 0; k < WORLD_RT_STILL_SAMPLES; k++)
		sum += periodic_function_evaluate(function, ((real)k + 0.5f) / (real)WORLD_RT_STILL_SAMPLES);
	return sum / (real)WORLD_RT_STILL_SAMPLES;
}

/* the self-illumination's colours at their animations' values (the lightmap
pass's lerp from the off colour to the on), packed as the frame's */
static void world_rt_illumination_colours(struct world_rt_eval_environment_self_illumination const *illumination,
	real primary_value, real secondary_value, unsigned int *primary_out, unsigned int *secondary_out)
{
	real_rgb_color primary, secondary;

	scale_vector3d((real_vector3d const *)&illumination->primary_off_color, 1.0f - primary_value,
		(real_vector3d *)&primary);
	scale_vector3d((real_vector3d const *)&illumination->secondary_off_color, 1.0f - secondary_value,
		(real_vector3d *)&secondary);
	point_from_line3d((real_point3d const *)&primary, (real_vector3d const *)&illumination->primary_on_color,
		primary_value, (real_point3d *)&primary);
	point_from_line3d((real_point3d const *)&secondary, (real_vector3d const *)&illumination->secondary_on_color,
		secondary_value, (real_point3d *)&secondary);
	*primary_out = world_rt_eval_rgb(&primary);
	*secondary_out = world_rt_eval_rgb(&secondary);
}

int world_rt_source_material_frame(long shader_index, double game_time, struct world_rt_material_frame *frame)
{
	struct shader const *shader = shader_index != NONE && tag_index_is_group(shader_index, SHADER_DEFINITION_TAG) ?
		shader_definition_get(shader_index) : NULL;
	struct world_rt_eval_environment_self_illumination const *illumination;
	real time = (real)game_time, primary_value, secondary_value, plasma_value;
	unsigned int index = frame->index;

	memset(frame, 0, sizeof(*frame));
	frame->index = index;
	if (shader && shader->base.type == _world_rt_shader_type_model)
	{
		struct shader_texture_animation const *anim =
			(struct shader_texture_animation const *)((byte const *)shader + 0xFC);
		real_vector4d u_xform, v_xform;
		float cos_v, sin_v;

		if (!world_rt_shader_model_has_texture_animation(anim))
			return 0;
		shader_texture_animation_evaluate(anim, NULL, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f,
			time, &u_xform, &v_xform);
		frame->offset[0] = u_xform.n[3];
		frame->offset[1] = v_xform.n[3];
		cos_v = u_xform.n[0];
		sin_v = v_xform.n[0];
		memcpy(&frame->primary, &cos_v, sizeof(cos_v));
		memcpy(&frame->secondary, &sin_v, sizeof(sin_v));
		frame->plasma = 0x4D555631u; /* 'MUV1': EVAL_MODEL_UV_ROT_MAGIC */
		frame->pad[0] = WORLD_RT_FRAME_STILL;
		return 1;
	}
	if (!shader || shader->base.type != _world_rt_shader_type_environment)
		return 0;
	/* (the still values given, none animating yet: WORLD_RT_FRAME_STILL) */
	frame->pad[0] = WORLD_RT_FRAME_STILL;
	/* (the base map's offset, as every environment pass has it) */
	shader_environment_texture_animation_evaluate(shader, time, &frame->offset[0], &frame->offset[1]);
	/* (the self-illumination's colours and plasma value, as the lightmap
	pass makes them: _lightmap_draw, where it has a map) */
	illumination = &((struct world_rt_eval_environment const *)shader)->self_illumination;
	if (illumination->map.index != NONE && (illumination->primary_animation_period != 0.0f ||
		illumination->secondary_animation_period != 0.0f || illumination->plasma_animation_period != 0.0f))
	{
		real primary_still, secondary_still, plasma_still;

		primary_value = illumination->primary_animation_period != 0.0f ?
			periodic_function_evaluate(illumination->primary_animation_function,
				(time + illumination->primary_animation_phase) / illumination->primary_animation_period) :
			(illumination->primary_animation_function == 0 ? 1.0f : 0.0f);
		secondary_value = illumination->secondary_animation_period != 0.0f ?
			periodic_function_evaluate(illumination->secondary_animation_function,
				(time + illumination->secondary_animation_phase) / illumination->secondary_animation_period) :
			(illumination->secondary_animation_function == 0 ? 1.0f : 0.0f);
		plasma_value = illumination->plasma_animation_period != 0.0f ?
			periodic_function_evaluate(illumination->plasma_animation_function,
				(time + illumination->plasma_animation_phase) / illumination->plasma_animation_period) :
			(illumination->plasma_animation_function == 0 ? 1.0f : 0.0f);
		world_rt_illumination_colours(illumination, primary_value, secondary_value, &frame->primary,
			&frame->secondary);
		frame->plasma = (unsigned int)((long)__builtin_rint((double)plasma_value * 255.0)) << 24;
		/* (and as still: each animation at its mean over its period, the same
		at every moment, for what the bake measures of a glow, lt/lt2_glow_measure.comp:
		a glow measured at the moment its lightmap's pages came in gave a bake
		of that moment's phase, a key that differed from load to load) */
		primary_still = illumination->primary_animation_period != 0.0f ?
			world_rt_periodic_mean(illumination->primary_animation_function) :
			(illumination->primary_animation_function == 0 ? 1.0f : 0.0f);
		secondary_still = illumination->secondary_animation_period != 0.0f ?
			world_rt_periodic_mean(illumination->secondary_animation_function) :
			(illumination->secondary_animation_function == 0 ? 1.0f : 0.0f);
		plasma_still = illumination->plasma_animation_period != 0.0f ?
			world_rt_periodic_mean(illumination->plasma_animation_function) :
			(illumination->plasma_animation_function == 0 ? 1.0f : 0.0f);
		world_rt_illumination_colours(illumination, primary_still, secondary_still, &frame->pad[0], &frame->pad[1]);
		frame->pad[0] |= WORLD_RT_FRAME_STILL;
		frame->pad[1] |= (unsigned int)((long)__builtin_rint(
			(double)plasma_still * 255.0) & 0xff) << 24;
	}
	return 1;
}

/* ---------- interactive water wakes (world_rt.h) */

#define WATER_WAKE_CACHE_SIZE 64u
#define WATER_WAKE_MAX_AGE 3.5f
#define WATER_WAKE_RANGE_SQ (64.0f * 64.0f)
#define WATER_WAKE_KIND_BODY 0u
#define WATER_WAKE_KIND_IMPACT 1u
#define WATER_WAKE_KIND_EXPLOSION 2u
#define WATER_WAKE_MAX_IMPACTS 16u
#define WATER_WAKE_IMPACT_BURST_CAP 6u
#define WATER_WAKE_IMPACT_MERGE_DIST_SQ (0.30f * 0.30f)
#define WATER_WAKE_IMPACT_MERGE_AGE 0.08f
#define WATER_WAKE_EXPLOSION_MERGE_DIST_SQ (1.20f * 1.20f)
#define WATER_WAKE_EXPLOSION_MERGE_AGE 0.14f

struct water_wake_tracker
{
	long object_id;
	float last_pos[2];
	double last_time;
	int was_submerged;
	int step_parity;
};

static struct water_wake_tracker water_wake_cache[WATER_WAKE_CACHE_SIZE];
static struct world_rt_water_wake water_wakes[WORLD_RT_WATER_WAKES];
static unsigned char water_wake_kind[WORLD_RT_WATER_WAKES];
static unsigned int water_wake_count;
static unsigned int water_wake_impact_burst_count;
static int water_wake_initialized;
static int water_wake_time_valid;
static double water_wake_last_time;
static long water_wake_last_identifier = -1;

void world_rt_source_water_wakes_reset(void)
{
	unsigned int i;

	for (i = 0; i < WATER_WAKE_CACHE_SIZE; i++)
	{
		water_wake_cache[i].object_id = NONE;
		water_wake_cache[i].last_pos[0] = 0.0f;
		water_wake_cache[i].last_pos[1] = 0.0f;
		water_wake_cache[i].last_time = 0.0;
		water_wake_cache[i].was_submerged = 0;
		water_wake_cache[i].step_parity = 0;
	}
	memset(water_wake_kind, 0, sizeof(water_wake_kind));
	water_wake_count = 0;
	water_wake_impact_burst_count = 0;
	water_wake_initialized = 1;
	water_wake_time_valid = 0;
	water_wake_last_time = 0.0;
	water_wake_last_identifier = -1;
}

static void water_wake_emit_kind(float x, float y, float z, float radius_scale, float strength,
	float wave_speed, float foam_bias, unsigned char kind, float initial_age)
{
	unsigned int target = WORLD_RT_WATER_WAKES;
	unsigned int i;
	unsigned int impact_count = 0;

	for (i = 0; i < water_wake_count; i++)
	{
		if (water_wake_kind[i] == WATER_WAKE_KIND_IMPACT)
			impact_count++;
	}

	if (kind == WATER_WAKE_KIND_IMPACT)
	{
		if (impact_count >= WATER_WAKE_MAX_IMPACTS || water_wake_count >= WORLD_RT_WATER_WAKES)
		{
			float oldest_age = -1.0f;

			for (i = 0; i < water_wake_count; i++)
			{
				if (water_wake_kind[i] == WATER_WAKE_KIND_IMPACT && water_wakes[i].age > oldest_age)
				{
					oldest_age = water_wakes[i].age;
					target = i;
				}
			}
			if (target >= WORLD_RT_WATER_WAKES)
				return;
		}
		else
		{
			target = water_wake_count++;
		}
	}
	else if (water_wake_count >= WORLD_RT_WATER_WAKES)
	{
		float oldest_age = -1.0f;

		/* reclaim oldest small projectile impact first so biped, vehicle, and
		explosion wakes are never starved by gunfire */
		for (i = 0; i < water_wake_count; i++)
		{
			if (water_wake_kind[i] == WATER_WAKE_KIND_IMPACT && water_wakes[i].age > oldest_age)
			{
				oldest_age = water_wakes[i].age;
				target = i;
			}
		}
		if (target >= WORLD_RT_WATER_WAKES)
		{
			oldest_age = -1.0f;
			target = 0;
			for (i = 0; i < water_wake_count; i++)
			{
				if (water_wakes[i].age > oldest_age)
				{
					oldest_age = water_wakes[i].age;
					target = i;
				}
			}
		}
	}
	else
	{
		target = water_wake_count++;
	}

	water_wakes[target].pos[0] = x;
	water_wakes[target].pos[1] = y;
	water_wakes[target].pos[2] = z;
	water_wakes[target].age = initial_age;
	water_wakes[target].radius_scale = radius_scale;
	water_wakes[target].strength = strength;
	water_wakes[target].wave_speed = wave_speed;
	water_wakes[target].foam_bias = foam_bias;
	water_wake_kind[target] = kind;
}

static void water_wake_emit(float x, float y, float z, float radius_scale, float strength,
	float wave_speed, float foam_bias)
{
	water_wake_emit_kind(x, y, z, radius_scale, strength, wave_speed, foam_bias,
		WATER_WAKE_KIND_BODY, 0.02f);
}

void halo_world_rt_water_impact(float x, float y, float z, float strength, float radius)
{
	float cam_dx, cam_dy, cam_dz;
	float wave_speed, foam_bias;
	int is_explosion;
	unsigned char kind;
	unsigned int i;

	if (!water_wake_initialized || !water_wake_time_valid || !global_structure_bsp_get())
		return;
	if (!(strength > 1.0e-3f) || !(radius > 1.0e-3f))
		return;

	cam_dx = x - render.camera.position.x;
	cam_dy = y - render.camera.position.y;
	cam_dz = z - render.camera.position.z;
	if (cam_dx * cam_dx + cam_dy * cam_dy + cam_dz * cam_dz > WATER_WAKE_RANGE_SQ)
		return;

	if (radius < 0.35f)
		radius = 0.35f;
	if (radius > 2.60f)
		radius = 2.60f;
	if (strength < 0.15f)
		strength = 0.15f;
	if (strength > 1.60f)
		strength = 1.60f;

	is_explosion = (radius >= 1.35f || strength >= 0.95f);
	kind = is_explosion ? WATER_WAKE_KIND_EXPLOSION : WATER_WAKE_KIND_IMPACT;

	wave_speed = 1.25f + 0.85f * radius + 0.30f * strength;
	if (wave_speed < 1.30f)
		wave_speed = 1.30f;
	if (wave_speed > 3.80f)
		wave_speed = 3.80f;

	foam_bias = 0.75f + 0.75f * strength;
	if (foam_bias < 0.75f)
		foam_bias = 0.75f;
	if (foam_bias > 2.00f)
		foam_bias = 2.00f;

	if (is_explosion)
	{
		for (i = 0; i < water_wake_count; i++)
		{
			float dx, dy, dz;

			if (water_wakes[i].age > WATER_WAKE_EXPLOSION_MERGE_AGE)
				continue;
			if (water_wake_kind[i] != WATER_WAKE_KIND_EXPLOSION &&
				water_wake_kind[i] != WATER_WAKE_KIND_IMPACT)
				continue;
			dz = z - water_wakes[i].pos[2];
			if (dz < -0.75f || dz > 0.75f)
				continue;
			dx = x - water_wakes[i].pos[0];
			dy = y - water_wakes[i].pos[1];
			if (dx * dx + dy * dy > WATER_WAKE_EXPLOSION_MERGE_DIST_SQ)
				continue;

			if (water_wake_kind[i] == WATER_WAKE_KIND_EXPLOSION)
			{
				if (radius > water_wakes[i].radius_scale)
					water_wakes[i].radius_scale = radius;
				if (strength > water_wakes[i].strength)
					water_wakes[i].strength = strength;
				if (wave_speed > water_wakes[i].wave_speed)
					water_wakes[i].wave_speed = wave_speed;
				if (foam_bias > water_wakes[i].foam_bias)
					water_wakes[i].foam_bias = foam_bias;
				if (water_wakes[i].age > 0.01f)
					water_wakes[i].age = 0.01f;
			}
			else
			{
				/* upgrade fresh projectile entry splash into its explosion shockwave */
				water_wakes[i].pos[0] = x;
				water_wakes[i].pos[1] = y;
				water_wakes[i].pos[2] = z;
				water_wakes[i].age = 0.01f;
				water_wakes[i].radius_scale = radius;
				water_wakes[i].strength = strength;
				water_wakes[i].wave_speed = wave_speed;
				water_wakes[i].foam_bias = foam_bias;
				water_wake_kind[i] = WATER_WAKE_KIND_EXPLOSION;
			}
			return;
		}
	}
	else
	{
		for (i = 0; i < water_wake_count; i++)
		{
			float dx, dy, dz;

			if (water_wakes[i].age > WATER_WAKE_IMPACT_MERGE_AGE)
				continue;
			if (water_wake_kind[i] == WATER_WAKE_KIND_BODY)
				continue;
			dz = z - water_wakes[i].pos[2];
			if (dz < -0.75f || dz > 0.75f)
				continue;
			dx = x - water_wakes[i].pos[0];
			dy = y - water_wakes[i].pos[1];
			if (dx * dx + dy * dy > WATER_WAKE_IMPACT_MERGE_DIST_SQ)
				continue;

			if (water_wake_kind[i] == WATER_WAKE_KIND_IMPACT)
			{
				float merged_strength = water_wakes[i].strength + 0.25f * strength;
				float merged_foam = water_wakes[i].foam_bias + 0.18f;

				if (merged_strength > 0.75f)
					merged_strength = 0.75f;
				if (merged_foam > 1.65f)
					merged_foam = 1.65f;
				water_wakes[i].strength = merged_strength;
				water_wakes[i].foam_bias = merged_foam;
				if (radius > water_wakes[i].radius_scale)
					water_wakes[i].radius_scale = radius;
			}
			return;
		}

		if (water_wake_impact_burst_count >= WATER_WAKE_IMPACT_BURST_CAP)
			return;
		if (water_wake_impact_burst_count >= 2u)
		{
			strength *= 0.80f;
			if (strength < 0.20f)
				strength = 0.20f;
		}
		water_wake_impact_burst_count++;
	}

	water_wake_emit_kind(x, y, z, radius, strength, wave_speed, foam_bias, kind, 0.01f);
}

unsigned int world_rt_source_water_wakes(struct world_rt_water_wake *wakes, unsigned int maximum)
{
	struct structure_bsp const *bsp;
	struct object_iterator iterator;
	struct object_datum *obj;
	double now;
	float dt;
	long cur_identifier;
	unsigned int i, out_count, copy_count;

	if (!water_wake_initialized)
		world_rt_source_water_wakes_reset();
	bsp = global_structure_bsp_get();
	if (!bsp || !object_header_data || !object_header_data->valid)
	{
		if (water_wake_count)
			world_rt_source_water_wakes_reset();
		return 0;
	}

	cur_identifier = (long)(unsigned short)object_header_data->next_identifier;
	if (water_wake_last_identifier >= 0 && cur_identifier < water_wake_last_identifier)
		world_rt_source_water_wakes_reset();
	water_wake_last_identifier = cur_identifier;

	now = world_rt_source_game_time();
	if (!water_wake_time_valid)
	{
		water_wake_last_time = now;
		water_wake_time_valid = 1;
		dt = 0.0f;
	}
	else if (now < water_wake_last_time - 0.5 || now > water_wake_last_time + 5.0)
	{
		world_rt_source_water_wakes_reset();
		water_wake_last_time = now;
		water_wake_time_valid = 1;
		water_wake_last_identifier = cur_identifier;
		dt = 0.0f;
	}
	else
	{
		dt = (float)(now - water_wake_last_time);
		if (dt < 0.0f)
			dt = 0.0f;
		if (dt > 0.1f)
			dt = 0.1f;
		water_wake_last_time = now;
	}

	/* advance active wakes and retire expired rings */
	water_wake_impact_burst_count = 0;
	out_count = 0;
	for (i = 0; i < water_wake_count; i++)
	{
		water_wakes[i].age += dt;
		if (water_wakes[i].age <= WATER_WAKE_MAX_AGE)
		{
			if (out_count != i)
			{
				water_wakes[out_count] = water_wakes[i];
				water_wake_kind[out_count] = water_wake_kind[i];
			}
			out_count++;
		}
	}
	water_wake_count = out_count;

	if (bsp->fog_planes.count <= 0)
	{
		copy_count = water_wake_count;
		if (copy_count > maximum)
			copy_count = maximum;
		if (wakes && copy_count)
			memcpy(wakes, water_wakes, copy_count * sizeof(wakes[0]));
		return copy_count;
	}

	object_iterator_new(&iterator,
		_object_mask_biped | _object_mask_vehicle |
		_object_mask_equipment | _object_mask_garbage, 0);
	while ((obj = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		real_point3d pos;
		float cam_dx, cam_dy, cam_dz;
		float water_depth, water_z;
		float fwd_x = 1.0f, fwd_y = 0.0f, left_x = 0.0f, left_y = 1.0f;
		float wheel_x[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		float wheel_y[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		int wheel_sub[4] = { 0, 0, 0, 0 };
		int sub_wheels = 0;
		int submerged = 0;
		short type;
		struct water_wake_tracker *entry;
		float dx, dy, dist_xy, dt_obj, vel_xy, move_v_xy, v_xy, strength;

		if (obj->object.parent_object_index != NONE || obj->object.location.cluster_index == NONE)
			continue;
		pos = obj->object.position;
		cam_dx = pos.x - render.camera.position.x;
		cam_dy = pos.y - render.camera.position.y;
		cam_dz = pos.z - render.camera.position.z;
		if (cam_dx * cam_dx + cam_dy * cam_dy + cam_dz * cam_dz > WATER_WAKE_RANGE_SQ)
			continue;

		type = obj->object.type;
		if (type == _object_type_biped)
		{
			water_depth = scenario_location_water_depth(&obj->object.location, &pos);
			submerged = (water_depth > 0.0f && water_depth < 1.6f);
			water_z = pos.z + water_depth;
		}
		else if (type == _object_type_vehicle)
		{
			real_vector3d fwd = obj->object.forward;
			real_vector3d up = obj->object.up;
			real_vector3d left;
			real_point3d hull_p;
			float flen, llen, drop_z, center_wd;
			float best_depth, best_z;
			int wi;
			static const float wheel_f[4] = { 0.72f, 0.72f, -0.72f, -0.72f };
			static const float wheel_l[4] = { 0.52f, -0.52f, 0.52f, -0.52f };

			flen = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j + fwd.k * fwd.k);
			if (flen > 1.0e-4f)
			{
				fwd.i /= flen;
				fwd.j /= flen;
				fwd.k /= flen;
			}
			else
			{
				fwd.i = 1.0f;
				fwd.j = 0.0f;
				fwd.k = 0.0f;
			}
			left.i = up.j * fwd.k - up.k * fwd.j;
			left.j = up.k * fwd.i - up.i * fwd.k;
			left.k = up.i * fwd.j - up.j * fwd.i;
			llen = sqrtf(left.i * left.i + left.j * left.j + left.k * left.k);
			if (llen > 1.0e-4f)
			{
				left.i /= llen;
				left.j /= llen;
				left.k /= llen;
			}
			else
			{
				left.i = -fwd.j;
				left.j = fwd.i;
				left.k = 0.0f;
			}
			fwd_x = fwd.i;
			fwd_y = fwd.j;
			left_x = left.i;
			left_y = left.j;

			/* Probe at actual tire/hull waterline height (~0.42 wu below chassis COM, always downward
			even if flipped) so Warthogs in ankle-to-knee-deep beach water register submerged while
			dry-beach vehicles remain cleanly unsubmerged. */
			drop_z = up.k >= 0.0f ? (0.42f * up.k) : (-0.42f * up.k);
			if (drop_z < 0.28f)
				drop_z = 0.28f;
			hull_p = pos;
			hull_p.z -= drop_z * 0.85f;
			center_wd = scenario_location_water_depth(&obj->object.location, &hull_p);
			best_depth = center_wd;
			best_z = hull_p.z + center_wd;
			for (wi = 0; wi < 4; wi++)
			{
				real_point3d wp;
				float wd;

				wp.x = pos.x + wheel_f[wi] * fwd.i + wheel_l[wi] * left.i;
				wp.y = pos.y + wheel_f[wi] * fwd.j + wheel_l[wi] * left.j;
				wp.z = pos.z + wheel_f[wi] * fwd.k + wheel_l[wi] * left.k - drop_z;
				wheel_x[wi] = wp.x;
				wheel_y[wi] = wp.y;
				wd = scenario_location_water_depth(&obj->object.location, &wp);
				if (wd > 0.0f && wd < 2.2f)
				{
					wheel_sub[wi] = 1;
					sub_wheels++;
					if (wd > best_depth || !(best_depth > 0.0f && best_depth < 2.2f))
					{
						best_depth = wd;
						best_z = wp.z + wd;
					}
				}
			}
			water_depth = best_depth;
			water_z = best_z;
			submerged = (sub_wheels > 0) || (center_wd > 0.0f && center_wd < 2.2f);
		}
		else
		{
			water_depth = scenario_location_water_depth(&obj->object.location, &pos);
			submerged = (water_depth > 0.0f && water_depth < 1.2f);
			water_z = pos.z + water_depth;
		}

		entry = &water_wake_cache[(unsigned int)iterator.index & (WATER_WAKE_CACHE_SIZE - 1u)];
		if (entry->object_id != iterator.index)
		{
			entry->object_id = iterator.index;
			entry->last_pos[0] = pos.x;
			entry->last_pos[1] = pos.y;
			entry->last_time = now;
			entry->was_submerged = submerged;
			entry->step_parity = 0;
			continue;
		}

		dx = pos.x - entry->last_pos[0];
		dy = pos.y - entry->last_pos[1];
		dist_xy = sqrtf(dx * dx + dy * dy);
		dt_obj = (float)(now - entry->last_time);
		if (dt_obj < 0.0f)
			dt_obj = 0.0f;
		vel_xy = sqrtf(
			obj->object.translational_velocity.i * obj->object.translational_velocity.i +
			obj->object.translational_velocity.j * obj->object.translational_velocity.j) * 30.0f;
		move_v_xy = dt_obj > 1.0e-3f ? (dist_xy / dt_obj) : 0.0f;
		v_xy = vel_xy > move_v_xy ? vel_xy : move_v_xy;

		if (type == _object_type_biped)
		{
			if (submerged)
			{
				if (!entry->was_submerged)
				{
					water_wake_emit(pos.x, pos.y, water_z, 0.55f, 0.95f, 1.95f, 0.85f);
					entry->last_pos[0] = pos.x;
					entry->last_pos[1] = pos.y;
					entry->last_time = now;
				}
				else if (dist_xy >= 0.22f && dt_obj >= 0.055f)
				{
					float dir_x, dir_y, perp_x, perp_y, side_sign;
					float foot_x, foot_y, speed_t, radius, wave_speed, foam_bias;
					float vx, vy, vlen;

					if (dist_xy > 1.0e-3f)
					{
						dir_x = dx / dist_xy;
						dir_y = dy / dist_xy;
					}
					else
					{
						vx = obj->object.translational_velocity.i;
						vy = obj->object.translational_velocity.j;
						vlen = sqrtf(vx * vx + vy * vy);
						if (vlen > 1.0e-4f)
						{
							dir_x = vx / vlen;
							dir_y = vy / vlen;
						}
						else
						{
							dir_x = 1.0f;
							dir_y = 0.0f;
						}
					}
					perp_x = -dir_y;
					perp_y = dir_x;
					side_sign = (entry->step_parity & 1) ? 1.0f : -1.0f;
					entry->step_parity++;

					/* alternating left/right footstep offset along stride axis */
					foot_x = pos.x + perp_x * (0.085f * side_sign) - dir_x * 0.04f;
					foot_y = pos.y + perp_y * (0.085f * side_sign) - dir_y * 0.04f;

					speed_t = v_xy / 2.2f;
					if (speed_t < 0.0f)
						speed_t = 0.0f;
					if (speed_t > 1.0f)
						speed_t = 1.0f;

					radius = 0.34f + 0.14f * speed_t;
					strength = 0.32f + 0.48f * v_xy;
					if (strength < 0.32f)
						strength = 0.32f;
					if (strength > 1.05f)
						strength = 1.05f;
					wave_speed = 1.15f + 0.35f * speed_t;
					foam_bias = 0.18f + 0.16f * speed_t;

					water_wake_emit(foot_x, foot_y, water_z, radius, strength, wave_speed, foam_bias);
					entry->last_pos[0] = pos.x;
					entry->last_pos[1] = pos.y;
					entry->last_time = now;
				}
				else if (dt_obj >= 0.65f)
				{
					water_wake_emit(pos.x, pos.y, water_z, 0.32f, 0.18f, 0.85f, 0.03f);
					entry->last_pos[0] = pos.x;
					entry->last_pos[1] = pos.y;
					entry->last_time = now;
				}
			}
			else
			{
				entry->last_pos[0] = pos.x;
				entry->last_pos[1] = pos.y;
			}
		}
		else if (type == _object_type_vehicle)
		{
			if (submerged)
			{
				if (v_xy > 0.08f && (!entry->was_submerged || (dist_xy >= 0.28f && dt_obj >= 0.050f) || dt_obj >= 0.085f))
				{
					int parity = entry->step_parity++;
					int li = -1, ri = -1;
					float v_norm = v_xy / 4.2f;
					float radius, wave_speed, foam_bias;

					if (v_norm < 0.0f)
						v_norm = 0.0f;
					if (v_norm > 1.0f)
						v_norm = 1.0f;

					radius = 0.54f + 0.36f * v_norm;
					strength = 0.65f + 0.58f * v_xy;
					if (strength < 0.65f)
						strength = 0.65f;
					if (strength > 1.75f)
						strength = 1.75f;
					wave_speed = 1.55f + 0.95f * v_norm;
					foam_bias = 0.80f + 0.85f * v_norm;

					/* Alternate between rear and front submerged tire pairs so all submerged wheels
					churn visible twin V-wakes; fall back to twin stern wakes for hull/hover craft. */
					if ((parity & 1) == 0)
					{
						li = wheel_sub[2] ? 2 : (wheel_sub[0] ? 0 : -1);
						ri = wheel_sub[3] ? 3 : (wheel_sub[1] ? 1 : -1);
					}
					else
					{
						li = wheel_sub[0] ? 0 : (wheel_sub[2] ? 2 : -1);
						ri = wheel_sub[1] ? 1 : (wheel_sub[3] ? 3 : -1);
					}
					if (li >= 0 || ri >= 0)
					{
						if (li >= 0)
							water_wake_emit(wheel_x[li], wheel_y[li], water_z, radius, strength, wave_speed, foam_bias);
						if (ri >= 0)
							water_wake_emit(wheel_x[ri], wheel_y[ri], water_z, radius, strength, wave_speed, foam_bias);
					}
					else
					{
						float lx = pos.x - 0.60f * fwd_x + 0.52f * left_x;
						float ly = pos.y - 0.60f * fwd_y + 0.52f * left_y;
						float rx = pos.x - 0.60f * fwd_x - 0.52f * left_x;
						float ry = pos.y - 0.60f * fwd_y - 0.52f * left_y;

						water_wake_emit(lx, ly, water_z, radius, strength, wave_speed, foam_bias);
						water_wake_emit(rx, ry, water_z, radius, strength, wave_speed, foam_bias);
					}
					if (v_xy > 0.85f && ((parity & 1) == 0))
					{
						float bx = pos.x + 0.78f * fwd_x;
						float by = pos.y + 0.78f * fwd_y;

						water_wake_emit(bx, by, water_z, 0.46f + 0.16f * v_norm, strength * 0.65f,
							wave_speed * 0.95f, foam_bias * 0.85f);
					}
					entry->last_pos[0] = pos.x;
					entry->last_pos[1] = pos.y;
					entry->last_time = now;
				}
				else if (!entry->was_submerged)
				{
					water_wake_emit(pos.x, pos.y, water_z, 0.90f, 1.25f, 2.25f, 1.05f);
					entry->last_pos[0] = pos.x;
					entry->last_pos[1] = pos.y;
					entry->last_time = now;
				}
				else if (dt_obj >= 0.42f)
				{
					/* Gentle meniscus contact ripples lapping around submerged tires/hull while idling. */
					float rx = pos.x;
					float ry = pos.y;
					int k, pick = entry->step_parity++;

					if (sub_wheels > 0)
					{
						for (k = 0; k < 4; k++)
						{
							int wi = (pick + k) & 3;
							if (wheel_sub[wi])
							{
								rx = wheel_x[wi];
								ry = wheel_y[wi];
								break;
							}
						}
					}
					water_wake_emit(rx, ry, water_z, 0.40f, 0.32f, 0.82f, 0.06f);
					entry->last_pos[0] = pos.x;
					entry->last_pos[1] = pos.y;
					entry->last_time = now;
				}
			}
			else
			{
				entry->last_pos[0] = pos.x;
				entry->last_pos[1] = pos.y;
			}
		}
		else
		{
			if (submerged && !entry->was_submerged)
			{
				water_wake_emit(pos.x, pos.y, water_z, 0.85f, 1.45f, 2.7f, 1.6f);
				entry->last_pos[0] = pos.x;
				entry->last_pos[1] = pos.y;
				entry->last_time = now;
			}
			else if (!submerged)
			{
				entry->last_pos[0] = pos.x;
				entry->last_pos[1] = pos.y;
			}
		}
		entry->was_submerged = submerged;
	}

	copy_count = water_wake_count;
	if (copy_count > maximum)
		copy_count = maximum;
	if (wakes && copy_count)
		memcpy(wakes, water_wakes, copy_count * sizeof(wakes[0]));
	return copy_count;
}
/* Engine-side portal-PVS sky visibility: returns 1 if any live-visible cluster OR any
 * 1-hop PVS neighbor of a live-visible cluster has a sky (conservative: catches sunlight
 * streaming through a doorway behind the camera onto a visible indoor floor), or if BSP
 * cluster visibility is unavailable; returns 0 when deep indoors with zero portal line of
 * sight to any sky cluster so Vulkan can compile out sun shadow rays in DI, air, and glass. */
static int world_rt_pvs_sky_visible(void)
{
	struct structure_bsp *bsp;
	unsigned long *cam_pvs;
	int use_live_vis;
	short c;

	if (render.visible_sky_index != NONE)
		return 1;
	bsp = global_structure_bsp_get();
	if (!bsp || render.cluster_index == NONE ||
		render.cluster_index < 0 || render.cluster_index >= bsp->clusters.count ||
		bsp->cluster_data.size <= 0)
	{
		return 1;
	}
	cam_pvs = structure_bsp_get_cluster_pvs(bsp, (short)render.cluster_index);
	if (!cam_pvs)
		return 1;
	use_live_vis = BIT_VECTOR_TEST_FLAG(render.visible_cluster_flags, render.cluster_index) ? 1 : 0;
	for (c = 0; c < bsp->clusters.count; c++)
	{
		struct structure_cluster const *cluster;
		unsigned long *c_pvs;
		short p;

		if (use_live_vis)
		{
			if (!BIT_VECTOR_TEST_FLAG(render.visible_cluster_flags, c))
				continue;
		}
		else if (!BIT_VECTOR_TEST_FLAG(cam_pvs, c))
		{
			continue;
		}
		cluster = TAG_BLOCK_GET_ELEMENT(&bsp->clusters, c, struct structure_cluster);
		if (cluster->sky_index != NONE)
			return 1;
		c_pvs = structure_bsp_get_cluster_pvs(bsp, c);
		if (!c_pvs)
			return 1;
		for (p = 0; p < bsp->clusters.count; p++)
		{
			struct structure_cluster const *p_cluster;

			if (!BIT_VECTOR_TEST_FLAG(c_pvs, p))
				continue;
			p_cluster = TAG_BLOCK_GET_ELEMENT(&bsp->clusters, p, struct structure_cluster);
			if (p_cluster->sky_index != NONE)
				return 1;
		}
	}
	return 0;
}

int world_rt_source_weather(struct world_rt_weather *weather)
{
	struct weather_particle_port_state state;
	unsigned int sky_flags;

	if (!weather)
		return 0;
	memset(weather, 0, sizeof(*weather));
	sky_flags = WORLD_RT_WEATHER_FLAG_SKY_VALID |
		(world_rt_pvs_sky_visible() ? WORLD_RT_WEATHER_FLAG_SKY_VISIBLE : 0u);
	if (!weather_particle_systems_port_state(&state) || state.kind == _weather_particle_port_none)
	{
		weather->flags = sky_flags;
		return 1;
	}
	weather->kind = state.kind;
	weather->precip_intensity = state.precip_intensity;
	weather->surface_intensity = state.surface_intensity;
	weather->fall_speed = state.fall_speed;
	weather->wind[0] = state.wind[0];
	weather->wind[1] = state.wind[1];
	weather->wind[2] = state.wind[2];
	weather->flake_size = state.flake_size;
	weather->tint[0] = state.tint[0];
	weather->tint[1] = state.tint[1];
	weather->tint[2] = state.tint[2];
	weather->ripple_rate = state.ripple_rate;
	weather->flags = sky_flags |
		((state.flags & _weather_particle_port_flag_visor) ? WORLD_RT_WEATHER_FLAG_VISOR : 0u);
	return 1;
}

/* ---------- procedural 3D volumetric explosions & refractive shockwaves */

#define BLAST_RANGE_SQ (180.0f * 180.0f)
#define BLAST_DEDUP_DIST_SQ (0.65f * 0.65f)
#define BLAST_DEDUP_AGE 0.08f

static struct world_rt_blast rt_blasts[WORLD_RT_BLASTS];
static unsigned int rt_blast_count;
static int rt_blast_initialized;
static int rt_blast_time_valid;
static double rt_blast_last_time;
static long rt_blast_last_identifier = -1;
static unsigned int rt_blast_seed_seq = 1u;

static int rt_blast_test_parsed;
static int rt_blast_test_mode = -1;
static float rt_blast_test_age = 0.18f;
static unsigned int rt_blast_test_loop;

static int blast_ascii_lower(int c)
{
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');
	return c;
}

static int blast_stristr(char const *haystack, char const *needle)
{
	char const *h;
	char const *n;
	char const *p;

	if (!haystack || !needle || !*needle)
		return 0;
	for (h = haystack; *h; h++)
	{
		p = h;
		n = needle;
		while (*p && *n && blast_ascii_lower((unsigned char)*p) == blast_ascii_lower((unsigned char)*n))
		{
			p++;
			n++;
		}
		if (!*n)
			return 1;
	}
	return 0;
}

static int blast_streqi(char const *a, char const *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b)
	{
		if (blast_ascii_lower((unsigned char)*a) != blast_ascii_lower((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

static unsigned int blast_classify(char const *effect_name, char const *damage_name, float cutoff_radius)
{
	if (blast_stristr(effect_name, "needler") || blast_stristr(damage_name, "needler") ||
		blast_stristr(effect_name, "super_detonation") || blast_stristr(damage_name, "super_detonation"))
		return WORLD_RT_BLAST_NEEDLER;
	if (blast_stristr(effect_name, "fuel_rod") || blast_stristr(damage_name, "fuel_rod") ||
		blast_stristr(effect_name, "fuel rod") || blast_stristr(damage_name, "fuel rod") ||
		blast_stristr(effect_name, "hunter") || blast_stristr(damage_name, "hunter") ||
		blast_stristr(effect_name, "plasma_cannon") || blast_stristr(damage_name, "plasma_cannon"))
		return WORLD_RT_BLAST_FUEL_ROD;
	if (blast_stristr(effect_name, "wraith") || blast_stristr(damage_name, "wraith") ||
		blast_stristr(effect_name, "mortar") || blast_stristr(damage_name, "mortar"))
		return WORLD_RT_BLAST_WRAITH;
	if (blast_stristr(effect_name, "plasma") || blast_stristr(damage_name, "plasma"))
		return WORLD_RT_BLAST_PLASMA;
	if (blast_stristr(effect_name, "destruction") || blast_stristr(damage_name, "destruction") ||
		cutoff_radius >= 4.5f)
		return WORLD_RT_BLAST_VEHICLE;
	return WORLD_RT_BLAST_FIRE;
}

static void blast_params_for(unsigned int kind, float cutoff_radius, float damage_upper,
	float *out_radius, float *out_duration)
{
	float r;
	float dur;

	r = 0.55f + 0.42f * cutoff_radius;
	if (damage_upper > 120.0f)
		r *= 1.08f;

	switch (kind)
	{
		case WORLD_RT_BLAST_VEHICLE:
			r *= 1.25f;
			if (r < 1.35f) r = 1.35f;
			if (r > 4.20f) r = 4.20f;
			dur = 2.15f + 0.22f * r;
			if (dur < 2.25f) dur = 2.25f;
			if (dur > 3.20f) dur = 3.20f;
			break;
		case WORLD_RT_BLAST_WRAITH:
			r *= 1.10f;
			if (r < 1.05f) r = 1.05f;
			if (r > 3.40f) r = 3.40f;
			dur = 1.45f + 0.18f * r;
			if (dur < 1.45f) dur = 1.45f;
			if (dur > 2.30f) dur = 2.30f;
			break;
		case WORLD_RT_BLAST_NEEDLER:
			r *= 0.80f;
			if (r < 0.60f) r = 0.60f;
			if (r > 1.65f) r = 1.65f;
			dur = 0.85f + 0.12f * r;
			if (dur < 0.85f) dur = 0.85f;
			if (dur > 1.30f) dur = 1.30f;
			break;
		case WORLD_RT_BLAST_PLASMA:
			r *= 0.92f;
			if (r < 0.70f) r = 0.70f;
			if (r > 2.40f) r = 2.40f;
			dur = 1.05f + 0.14f * r;
			if (dur < 1.05f) dur = 1.05f;
			if (dur > 1.70f) dur = 1.70f;
			break;
		case WORLD_RT_BLAST_FUEL_ROD:
			r *= 0.95f;
			if (r < 0.75f) r = 0.75f;
			if (r > 2.60f) r = 2.60f;
			dur = 1.20f + 0.15f * r;
			if (dur < 1.15f) dur = 1.15f;
			if (dur > 1.85f) dur = 1.85f;
			break;
		default:
			if (r < 0.75f) r = 0.75f;
			if (r > 3.20f) r = 3.20f;
			dur = 1.35f + 0.16f * r;
			if (dur < 1.35f) dur = 1.35f;
			if (dur > 2.25f) dur = 2.25f;
			break;
	}
	*out_radius = r;
	*out_duration = dur;
}

static unsigned int sim_agents_sent_count;

static void world_rt_source_sim_agents_reset(void)
{
	if (sim_agents_sent_count > 0u)
	{
		xgpu_backend_world_rt_sim_agents(NULL, 0u);
		sim_agents_sent_count = 0u;
	}
}

void world_rt_source_blasts_reset(void)
{
	memset(rt_blasts, 0, sizeof(rt_blasts));
	rt_blast_count = 0;
	rt_blast_initialized = 1;
	rt_blast_time_valid = 0;
	rt_blast_last_time = 0.0;
	rt_blast_last_identifier = -1;
	rt_blast_test_age = 0.18f;
	rt_blast_test_loop = 0u;
	world_rt_source_sim_agents_reset();
}

void halo_world_rt_blast(float x, float y, float z, float cutoff_radius, float damage_upper,
	char const *effect_name, char const *damage_name)
{
	float cam_dx, cam_dy, cam_dz;
	float radius, duration;
	unsigned int kind;
	unsigned int i, target;
	unsigned int seed;

	if (!rt_blast_initialized || !rt_blast_time_valid || !global_structure_bsp_get())
		return;
	if (!(cutoff_radius > 0.35f))
		return;

	cam_dx = x - render.camera.position.x;
	cam_dy = y - render.camera.position.y;
	cam_dz = z - render.camera.position.z;
	if (cam_dx * cam_dx + cam_dy * cam_dy + cam_dz * cam_dz > BLAST_RANGE_SQ)
		return;

	kind = blast_classify(effect_name, damage_name, cutoff_radius);
	blast_params_for(kind, cutoff_radius, damage_upper, &radius, &duration);
	/* Classify HE / frag grenades into their own blast archetype (sharp white-yellow flash +
	 * punchy billowing dusty grey-tan smoke/debris plume) and prevent their wide zero-damage
	 * physics shock wave (cutoff_radius ~8 wu) from masquerading as a huge vehicle fireball. */
	if ((kind == WORLD_RT_BLAST_FIRE || kind == WORLD_RT_BLAST_VEHICLE) &&
		(blast_stristr(effect_name, "frag") || blast_stristr(damage_name, "frag") ||
		 blast_stristr(effect_name, "grenade") || blast_stristr(damage_name, "grenade")))
	{
		float frag_cutoff = cutoff_radius;

		if (blast_stristr(damage_name, "shock") || (damage_upper <= 1.0f && frag_cutoff > 3.0f))
			frag_cutoff = 2.50f;
		kind = WORLD_RT_BLAST_FRAG;
		radius = 0.50f + 0.34f * frag_cutoff;
		if (radius < 1.10f)
			radius = 1.10f;
		if (radius > 1.75f)
			radius = 1.75f;
		duration = 0.84f + 0.08f * radius;
		if (duration < 0.90f)
			duration = 0.90f;
		if (duration > 1.05f)
			duration = 1.05f;
	}

	/* Deduplicate multi-part damage events from the same detonation: keep the
	larger radius/duration and upgrade generic FIRE to a specific kind */
	for (i = 0; i < rt_blast_count; i++)
	{
		float dx, dy, dz;

		if (rt_blasts[i].age >= BLAST_DEDUP_AGE)
			continue;
		dx = x - rt_blasts[i].pos[0];
		dy = y - rt_blasts[i].pos[1];
		dz = z - rt_blasts[i].pos[2];
		if (dx * dx + dy * dy + dz * dz >= BLAST_DEDUP_DIST_SQ)
			continue;

		if (rt_blasts[i].kind == WORLD_RT_BLAST_FRAG && kind == WORLD_RT_BLAST_FRAG)
		{
			if (radius > rt_blasts[i].radius)
				rt_blasts[i].radius = radius;
			if (duration > rt_blasts[i].duration)
				rt_blasts[i].duration = duration;
		}
		else if (kind == WORLD_RT_BLAST_FRAG &&
			(rt_blasts[i].kind == WORLD_RT_BLAST_FIRE || rt_blasts[i].kind == WORLD_RT_BLAST_VEHICLE))
		{
			rt_blasts[i].kind = WORLD_RT_BLAST_FRAG;
			rt_blasts[i].radius = radius;
			rt_blasts[i].duration = duration;
		}
		else if (rt_blasts[i].kind != WORLD_RT_BLAST_FRAG)
		{
			if (radius > rt_blasts[i].radius)
				rt_blasts[i].radius = radius;
			if (duration > rt_blasts[i].duration)
				rt_blasts[i].duration = duration;
			if (rt_blasts[i].kind == WORLD_RT_BLAST_FIRE && kind != WORLD_RT_BLAST_FIRE)
				rt_blasts[i].kind = kind;
		}
		if (rt_blasts[i].age > 0.008f)
			rt_blasts[i].age = 0.008f;
		return;
	}

	if (rt_blast_count < WORLD_RT_BLASTS)
	{
		target = rt_blast_count++;
	}
	else
	{
		float oldest_frac = -1.0f;

		target = 0;
		for (i = 0; i < rt_blast_count; i++)
		{
			float frac = rt_blasts[i].duration > 1.0e-3f ?
				(rt_blasts[i].age / rt_blasts[i].duration) : 1.0f;

			if (frac > oldest_frac)
			{
				oldest_frac = frac;
				target = i;
			}
		}
	}

	seed = (rt_blast_seed_seq++) * 2654435761u;
	seed ^= (unsigned int)((int)(x * 16.0f)) * 2246822519u;
	seed ^= (unsigned int)((int)(y * 16.0f)) * 3266489917u;
	seed ^= (unsigned int)((int)(z * 16.0f)) * 668265263u;
	if (!seed)
		seed = 1u;

	rt_blasts[target].pos[0] = x;
	rt_blasts[target].pos[1] = y;
	rt_blasts[target].pos[2] = z;
	rt_blasts[target].age = 0.008f;
	rt_blasts[target].radius = radius;
	rt_blasts[target].duration = duration;
	rt_blasts[target].kind = kind;
	rt_blasts[target].seed = seed;
}

static void blast_parse_test_env(void)
{
	char const *env;

	if (rt_blast_test_parsed)
		return;
	rt_blast_test_parsed = 1;
	env = getenv("HALO_TEST_BLAST");
	if (!env || !*env || (env[0] == '0' && env[1] == '\0'))
	{
		rt_blast_test_mode = -1;
		return;
	}
	if (blast_streqi(env, "plasma"))
		rt_blast_test_mode = (int)WORLD_RT_BLAST_PLASMA;
	else if (blast_streqi(env, "fuel_rod") || blast_streqi(env, "fuelrod"))
		rt_blast_test_mode = (int)WORLD_RT_BLAST_FUEL_ROD;
	else if (blast_streqi(env, "wraith") || blast_streqi(env, "mortar"))
		rt_blast_test_mode = (int)WORLD_RT_BLAST_WRAITH;
	else if (blast_streqi(env, "needler"))
		rt_blast_test_mode = (int)WORLD_RT_BLAST_NEEDLER;
	else if (blast_streqi(env, "vehicle"))
		rt_blast_test_mode = (int)WORLD_RT_BLAST_VEHICLE;
	else if (blast_streqi(env, "frag") || blast_streqi(env, "grenade") || blast_streqi(env, "he"))
		rt_blast_test_mode = (int)WORLD_RT_BLAST_FRAG;
	else if (blast_streqi(env, "cycle") || blast_streqi(env, "all"))
		rt_blast_test_mode = 7;
	else
		rt_blast_test_mode = (int)WORLD_RT_BLAST_FIRE;
}

/* ---------- ground-truth per-frame physics agent feed (XGPU_WORLD_AO_MESH_SIM_AGENTS) */

#define SIM_BIPED_RANGE_SQ (35.0f * 35.0f)
#define SIM_VEHICLE_RANGE_SQ (45.0f * 45.0f)
#define SIM_PROJECTILE_RANGE_SQ (30.0f * 30.0f)
#define SIM_BLAST_RANGE_SQ (90.0f * 90.0f)
#define SIM_MAX_BIPEDS 32u
#define SIM_MAX_VEHICLES 6u
#define SIM_MAX_PROJECTILES 12u
#define SIM_MAX_BLASTS 16u

enum
{
	SIM_VEH_GENERIC = 0,
	SIM_VEH_WARTHOG = 1,
	SIM_VEH_SCORPION = 2,
	SIM_VEH_GHOST = 3,
	SIM_VEH_WRAITH = 4,
	SIM_VEH_BANSHEE = 5,
	SIM_VEH_DROPSHIP = 6
};

struct sim_agent_candidate
{
	struct xgpu_world_rt_sim_agent agent;
	float dist_sq;
};

struct sim_veh_candidate
{
	struct xgpu_world_rt_sim_agent agents[5];
	unsigned int count;
	float dist_sq;
};

static int sim_classify_vehicle(char const *name)
{
	if (!name || !*name)
		return SIM_VEH_GENERIC;
	if (blast_stristr(name, "warthog") || blast_stristr(name, "rwarthog"))
		return SIM_VEH_WARTHOG;
	if (blast_stristr(name, "scorpion"))
		return SIM_VEH_SCORPION;
	if (blast_stristr(name, "ghost"))
		return SIM_VEH_GHOST;
	if (blast_stristr(name, "wraith"))
		return SIM_VEH_WRAITH;
	if (blast_stristr(name, "banshee"))
		return SIM_VEH_BANSHEE;
	if (blast_stristr(name, "pelican") || blast_stristr(name, "dropship"))
		return SIM_VEH_DROPSHIP;
	return SIM_VEH_GENERIC;
}

static int sim_classify_projectile(char const *name, float *out_radius, float *out_strength)
{
	if (!name || !*name)
		return 0;
	if (blast_stristr(name, "rocket") || blast_stristr(name, "wraith") ||
		blast_stristr(name, "mortar") || blast_stristr(name, "tank") ||
		blast_stristr(name, "shell"))
	{
		*out_radius = 0.55f;
		*out_strength = 1.6f;
		return 1;
	}
	if (blast_stristr(name, "fuel_rod") || blast_stristr(name, "fuel rod") ||
		blast_stristr(name, "plasma_cannon") || blast_stristr(name, "hunter"))
	{
		*out_radius = 0.50f;
		*out_strength = 1.5f;
		return 1;
	}
	if (blast_stristr(name, "charged") || blast_stristr(name, "overcharge"))
	{
		*out_radius = 0.45f;
		*out_strength = 1.35f;
		return 1;
	}
	if (blast_stristr(name, "plasma") || blast_stristr(name, "bolt") ||
		blast_stristr(name, "banshee") || blast_stristr(name, "ghost") ||
		blast_stristr(name, "turret") || blast_stristr(name, "flame") ||
		blast_stristr(name, "fire"))
	{
		*out_radius = 0.35f;
		*out_strength = 1.1f;
		return 1;
	}
	if (blast_stristr(name, "needle"))
	{
		*out_radius = 0.25f;
		*out_strength = 0.85f;
		return 1;
	}
	if (blast_stristr(name, "grenade"))
	{
		*out_radius = 0.30f;
		*out_strength = 1.0f;
		return 1;
	}
	if (blast_stristr(name, "bullet") || blast_stristr(name, "pellet"))
		return 0;
	*out_radius = 0.30f;
	*out_strength = 0.9f;
	return 1;
}

#define WORLD_RT_TAG_CLASS_CACHE_SIZE 64

static struct
{
	long definition;
	int vclass;
	unsigned char valid;
} sim_veh_class_cache[WORLD_RT_TAG_CLASS_CACHE_SIZE];

static struct
{
	long definition;
	int match;
	float radius;
	float strength;
	unsigned char valid;
} sim_proj_class_cache[WORLD_RT_TAG_CLASS_CACHE_SIZE];

static struct
{
	long definition;
	unsigned char is_needle;
	unsigned char valid;
} vol_needle_class_cache[WORLD_RT_TAG_CLASS_CACHE_SIZE];

static void world_rt_tag_class_reset(void)
{
	memset(sim_veh_class_cache, 0, sizeof(sim_veh_class_cache));
	memset(sim_proj_class_cache, 0, sizeof(sim_proj_class_cache));
	memset(vol_needle_class_cache, 0, sizeof(vol_needle_class_cache));
}

static int sim_classify_vehicle_cached(long definition)
{
	unsigned int slot;
	char const *tname;
	int vclass;

	if (definition == NONE)
		return SIM_VEH_GENERIC;
	slot = ((unsigned int)definition * 2654435761u) & (WORLD_RT_TAG_CLASS_CACHE_SIZE - 1u);
	if (sim_veh_class_cache[slot].valid && sim_veh_class_cache[slot].definition == definition)
		return sim_veh_class_cache[slot].vclass;
	tname = tag_get_name(definition);
	vclass = sim_classify_vehicle(tname);
	sim_veh_class_cache[slot].definition = definition;
	sim_veh_class_cache[slot].vclass = vclass;
	sim_veh_class_cache[slot].valid = 1;
	return vclass;
}

static int sim_classify_projectile_cached(long definition, float *out_radius, float *out_strength)
{
	unsigned int slot;
	char const *tname;
	float radius = 0.30f, strength = 0.9f;
	int match;

	if (definition == NONE)
		return 0;
	slot = ((unsigned int)definition * 2654435761u) & (WORLD_RT_TAG_CLASS_CACHE_SIZE - 1u);
	if (sim_proj_class_cache[slot].valid && sim_proj_class_cache[slot].definition == definition)
	{
		if (sim_proj_class_cache[slot].match)
		{
			*out_radius = sim_proj_class_cache[slot].radius;
			*out_strength = sim_proj_class_cache[slot].strength;
		}
		return sim_proj_class_cache[slot].match;
	}
	tname = tag_get_name(definition);
	match = sim_classify_projectile(tname, &radius, &strength);
	sim_proj_class_cache[slot].definition = definition;
	sim_proj_class_cache[slot].match = match;
	sim_proj_class_cache[slot].radius = radius;
	sim_proj_class_cache[slot].strength = strength;
	sim_proj_class_cache[slot].valid = 1;
	if (match)
	{
		*out_radius = radius;
		*out_strength = strength;
	}
	return match;
}

static int vol_is_needle_projectile(long definition)
{
	unsigned int slot;
	char const *ptname;
	int is_needle;

	if (definition == NONE)
		return 0;
	slot = ((unsigned int)definition * 2654435761u) & (WORLD_RT_TAG_CLASS_CACHE_SIZE - 1u);
	if (vol_needle_class_cache[slot].valid && vol_needle_class_cache[slot].definition == definition)
		return (int)vol_needle_class_cache[slot].is_needle;
	ptname = tag_get_name(definition);
	is_needle = (ptname && (blast_stristr(ptname, "needle") || blast_stristr(ptname, "shard"))) ? 1 : 0;
	vol_needle_class_cache[slot].definition = definition;
	vol_needle_class_cache[slot].is_needle = (unsigned char)is_needle;
	vol_needle_class_cache[slot].valid = 1;
	return is_needle;
}

static void sim_insert_agent_sorted(struct sim_agent_candidate *arr, unsigned int *count,
	unsigned int capacity, struct xgpu_world_rt_sim_agent const *agent, float dist_sq)
{
	unsigned int n = *count;
	unsigned int pos;

	if (capacity == 0u)
		return;
	if (n >= capacity && dist_sq >= arr[n - 1u].dist_sq)
		return;
	if (n < capacity)
	{
		pos = n;
		*count = n + 1u;
	}
	else
	{
		pos = capacity - 1u;
	}
	while (pos > 0u && dist_sq < arr[pos - 1u].dist_sq)
	{
		arr[pos] = arr[pos - 1u];
		pos--;
	}
	arr[pos].agent = *agent;
	arr[pos].dist_sq = dist_sq;
}

static void sim_insert_veh_sorted(struct sim_veh_candidate *arr, unsigned int *count,
	unsigned int capacity, struct sim_veh_candidate const *cand)
{
	unsigned int n = *count;
	unsigned int pos;

	if (capacity == 0u || cand->count == 0u)
		return;
	if (n >= capacity && cand->dist_sq >= arr[n - 1u].dist_sq)
		return;
	if (n < capacity)
	{
		pos = n;
		*count = n + 1u;
	}
	else
	{
		pos = capacity - 1u;
	}
	while (pos > 0u && cand->dist_sq < arr[pos - 1u].dist_sq)
	{
		arr[pos] = arr[pos - 1u];
		pos--;
	}
	arr[pos] = *cand;
}

static void sim_make_agent(struct xgpu_world_rt_sim_agent *a, float px, float py, float pz,
	float radius, float vx, float vy, float vz, float strength, uint32_t kind, uint32_t flags,
	float height, float param)
{
	a->pos[0] = px;
	a->pos[1] = py;
	a->pos[2] = pz;
	a->radius = radius;
	a->vel[0] = vx;
	a->vel[1] = vy;
	a->vel[2] = vz;
	a->strength = strength;
	a->kind = kind;
	a->flags = flags;
	a->height = height;
	a->param = param;
}

static void world_rt_source_sim_agents_emit(struct world_rt_blast const *blasts, unsigned int blast_count)
{
	struct xgpu_world_rt_sim_agent out[XGPU_WORLD_RT_SIM_AGENTS];
	struct sim_agent_candidate bipeds[SIM_MAX_BIPEDS];
	struct sim_veh_candidate vehicles[SIM_MAX_VEHICLES];
	struct sim_agent_candidate projs[SIM_MAX_PROJECTILES];
	struct sim_agent_candidate blast_cands[SIM_MAX_BLASTS];
	struct xgpu_world_rt_sim_agent local_biped_agent;
	int has_local_biped = 0;
	unsigned int biped_count = 0u, veh_count = 0u, proj_count = 0u, blast_cand_count = 0u;
	unsigned int out_count = 0u, i, j, reserve_proj, reserve_biped, veh_limit, biped_emitted;
	float eye[3];
	long local_unit = NONE;
	long local_vehicle = NONE;
	struct structure_bsp const *bsp;
	int bsp_has_water;
	struct object_iterator iterator;
	struct object_datum *obj;

	bsp = global_structure_bsp_get();
	if (!bsp || !object_header_data || !object_header_data->valid)
	{
		world_rt_source_sim_agents_reset();
		return;
	}
	bsp_has_water = bsp->fog_planes.count > 0 ? 1 : 0;

	eye[0] = render.camera.position.x;
	eye[1] = render.camera.position.y;
	eye[2] = render.camera.position.z;
	if (!isfinite(eye[0] + eye[1] + eye[2]))
		return;

	/* Identify local player's unit (and vehicle if seated) */
	{
		short lp = render.local_player_index;
		long player_idx;

		if (lp < 0 || lp >= MAXIMUM_LOCAL_PLAYERS)
			lp = 0;
		player_idx = local_player_get_player_index(lp);
		if (player_idx != NONE)
		{
			struct player_datum const *player = player_try_and_get(player_idx);
			if (player && player->unit_index != NONE)
			{
				struct object_datum const *uobj = object_try_and_get(player->unit_index);
				local_unit = player->unit_index;
				if (uobj && uobj->object.parent_object_index != NONE)
					local_vehicle = object_get_ultimate_parent(local_unit);
			}
		}
	}

	/* 1-3. Walk live bipeds, vehicles, and projectiles in one pass */
	object_iterator_new(&iterator,
		_object_mask_biped | _object_mask_vehicle | _object_mask_projectile, 0);
	while ((obj = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		real_point3d pos;
		float dx, dy, dz, dist_sq;
		float vx, vy, vz;
		short type;

		if (obj->object.parent_object_index != NONE || obj->object.location.cluster_index == NONE)
			continue;
		if (TEST_FLAG(obj->object.flags, _object_outside_of_map_bit))
			continue;

		pos = obj->object.position;
		if (!isfinite(pos.x + pos.y + pos.z))
			continue;
		dx = pos.x - eye[0];
		dy = pos.y - eye[1];
		dz = pos.z - eye[2];
		dist_sq = dx * dx + dy * dy + dz * dz;

		vx = obj->object.translational_velocity.i * 30.0f;
		vy = obj->object.translational_velocity.j * 30.0f;
		vz = obj->object.translational_velocity.k * 30.0f;
		if (!isfinite(vx + vy + vz))
		{
			vx = 0.0f;
			vy = 0.0f;
			vz = 0.0f;
		}

		type = obj->object.type;
		if (type == _object_type_biped)
		{
			struct biped_datum const *biped = (struct biped_datum const *)obj;
			struct biped_definition const *bdef = NULL;
			struct xgpu_world_rt_sim_agent a;
			int is_local = (local_unit != NONE && iterator.index == local_unit);
			int flying = 0, grounded = 0;
			float radius = 0.28f, strength = 1.0f, crouch = 0.0f, wd;
			uint32_t flags = 0u;

			if (!is_local)
			{
				if (dist_sq > SIM_BIPED_RANGE_SQ)
					continue;
				if (TEST_FLAG(obj->object.flags, _object_invisible_bit))
					continue;
				if (TEST_FLAG(obj->object.damage_flags, _object_dead_bit) &&
					TEST_FLAG(obj->object.flags, _object_at_rest_bit))
					continue;
			}
			if (obj->definition_index != NONE &&
				tag_index_is_group(obj->definition_index, BIPED_DEFINITION_TAG))
			{
				bdef = biped_definition_get(obj->definition_index);
			}
			if (bdef)
			{
				if (bdef->biped.collision_radius > 0.0f)
				{
					radius = bdef->biped.collision_radius;
					if (radius > 0.32f)
						strength = 1.35f;
					if (radius < 0.24f)
						radius = 0.24f;
					else if (radius > 0.34f)
						radius = 0.34f;
				}
				if (TEST_FLAG(bdef->biped.flags, _biped_pill_centered_at_origin_bit))
					pos.z -= bdef->biped.collision_radius;
				if (TEST_FLAG(bdef->biped.flags, _biped_flying_bit))
					flying = 1;
			}
			grounded = flying
				? (TEST_FLAG(obj->object.flags, _object_on_ground_bit) ? 1 : 0)
				: (!TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ? 1 : 0);
			if (grounded)
				flags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED;
			if (is_local)
				flags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER;
			wd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &pos) : REAL_MIN;
			if (wd > 0.0f && wd < 1.8f)
				flags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
			crouch = biped->biped.crouch;
			if (!isfinite(crouch) || crouch < 0.0f)
				crouch = 0.0f;
			else if (crouch > 1.0f)
				crouch = 1.0f;

			sim_make_agent(&a, pos.x, pos.y, pos.z, radius, vx, vy, vz, strength,
				XGPU_WORLD_RT_SIM_AGENT_FOOT, flags, grounded ? 0.0f : 0.6f, crouch);
			if (is_local)
			{
				local_biped_agent = a;
				has_local_biped = 1;
			}
			else
			{
				sim_insert_agent_sorted(bipeds, &biped_count, SIM_MAX_BIPEDS, &a, dist_sq);
			}
		}
		else if (type == _object_type_vehicle)
		{
			struct sim_veh_candidate vc;
			real_vector3d fwd = obj->object.forward;
			real_vector3d up_in = obj->object.up;
			real_vector3d left, up;
			float flen, llen, ulen;
			int is_local_veh = (local_vehicle != NONE && iterator.index == local_vehicle);
			int veh_grounded = TEST_FLAG(obj->object.flags, _object_on_ground_bit) ? 1 : 0;
			int vclass;
			uint32_t base_flags = is_local_veh ? XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER : 0u;
			float center_wd;
			uint32_t chassis_flags;

			if (!is_local_veh)
			{
				if (dist_sq > SIM_VEHICLE_RANGE_SQ)
					continue;
				if (TEST_FLAG(obj->object.flags, _object_invisible_bit))
					continue;
			}

			/* Orthonormal chassis basis (forward, left, up) */
			flen = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j + fwd.k * fwd.k);
			if (flen > 1.0e-4f)
			{
				fwd.i /= flen;
				fwd.j /= flen;
				fwd.k /= flen;
			}
			else
			{
				fwd.i = 1.0f;
				fwd.j = 0.0f;
				fwd.k = 0.0f;
			}
			left.i = up_in.j * fwd.k - up_in.k * fwd.j;
			left.j = up_in.k * fwd.i - up_in.i * fwd.k;
			left.k = up_in.i * fwd.j - up_in.j * fwd.i;
			llen = sqrtf(left.i * left.i + left.j * left.j + left.k * left.k);
			if (llen > 1.0e-4f)
			{
				left.i /= llen;
				left.j /= llen;
				left.k /= llen;
			}
			else
			{
				float hlen = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j);
				if (hlen > 1.0e-4f)
				{
					left.i = -fwd.j / hlen;
					left.j = fwd.i / hlen;
					left.k = 0.0f;
				}
				else
				{
					left.i = 0.0f;
					left.j = 1.0f;
					left.k = 0.0f;
				}
			}
			up.i = fwd.j * left.k - fwd.k * left.j;
			up.j = fwd.k * left.i - fwd.i * left.k;
			up.k = fwd.i * left.j - fwd.j * left.i;
			ulen = sqrtf(up.i * up.i + up.j * up.j + up.k * up.k);
			if (ulen > 1.0e-4f)
			{
				up.i /= ulen;
				up.j /= ulen;
				up.k /= ulen;
			}
			else
			{
				up.i = 0.0f;
				up.j = 0.0f;
				up.k = 1.0f;
			}

			vclass = sim_classify_vehicle_cached(obj->definition_index);
			vc.count = 0u;
			vc.dist_sq = is_local_veh ? -1.0f : dist_sq;

			center_wd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &pos) : REAL_MIN;
			chassis_flags = base_flags | (veh_grounded ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);
			if (center_wd > -0.55f && center_wd < 2.5f)
				chassis_flags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;

			if (vclass == SIM_VEH_WARTHOG)
			{
				static const float wf[4] = { 0.82f, 0.82f, -0.82f, -0.82f };
				static const float wl[4] = { 0.56f, -0.56f, 0.56f, -0.56f };
				int wi;
				int wheels_down = (veh_grounded && up.k > 0.25f) ? 1 : 0;

				for (wi = 0; wi < 4; wi++)
				{
					real_point3d wp;
					float wd;
					uint32_t wflags = base_flags | (wheels_down ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);

					wp.x = pos.x + wf[wi] * fwd.i + wl[wi] * left.i - 0.44f * up.i;
					wp.y = pos.y + wf[wi] * fwd.j + wl[wi] * left.j - 0.44f * up.j;
					wp.z = pos.z + wf[wi] * fwd.k + wl[wi] * left.k - 0.44f * up.k;
					wd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &wp) : REAL_MIN;
					if (wd > 0.0f && wd < 2.2f)
						wflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
					sim_make_agent(&vc.agents[vc.count++], wp.x, wp.y, wp.z, 0.30f, vx, vy, vz, 1.4f,
						XGPU_WORLD_RT_SIM_AGENT_WHEEL, wflags, wheels_down ? 0.0f : 0.6f, 0.0f);
				}
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, 1.15f, vx, vy, vz, 1.6f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 0.44f, 0.0f);
			}
			else if (vclass == SIM_VEH_SCORPION)
			{
				static const float tf[4] = { 1.25f, 1.25f, -1.25f, -1.25f };
				static const float tl[4] = { 0.92f, -0.92f, 0.92f, -0.92f };
				int wi;
				int treads_down = (veh_grounded && up.k > 0.25f) ? 1 : 0;

				for (wi = 0; wi < 4; wi++)
				{
					real_point3d wp;
					float wd;
					uint32_t wflags = base_flags | (treads_down ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);

					wp.x = pos.x + tf[wi] * fwd.i + tl[wi] * left.i - 0.50f * up.i;
					wp.y = pos.y + tf[wi] * fwd.j + tl[wi] * left.j - 0.50f * up.j;
					wp.z = pos.z + tf[wi] * fwd.k + tl[wi] * left.k - 0.50f * up.k;
					wd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &wp) : REAL_MIN;
					if (wd > 0.0f && wd < 2.5f)
						wflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
					sim_make_agent(&vc.agents[vc.count++], wp.x, wp.y, wp.z, 0.55f, vx, vy, vz, 2.2f,
						XGPU_WORLD_RT_SIM_AGENT_WHEEL, wflags, treads_down ? 0.0f : 0.6f, 0.0f);
				}
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, 1.80f, vx, vy, vz, 2.6f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 0.50f, 0.0f);
			}
			else if (vclass == SIM_VEH_GHOST)
			{
				real_point3d jp;
				float jwd;
				uint32_t jflags = base_flags | (veh_grounded ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);

				jp.x = pos.x + 0.15f * fwd.i - 0.15f * up.i;
				jp.y = pos.y + 0.15f * fwd.j - 0.15f * up.j;
				jp.z = pos.z + 0.15f * fwd.k - 0.15f * up.k;
				jwd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &jp) : REAL_MIN;
				if (jwd > -1.6f && jwd < 2.2f)
					jflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
				sim_make_agent(&vc.agents[vc.count++], jp.x, jp.y, jp.z, 0.95f, vx, vy, vz, 1.8f,
					XGPU_WORLD_RT_SIM_AGENT_HOVER_JET, jflags, 1.6f, 1.0f);
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, 0.95f, vx, vy, vz, 1.4f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 0.45f, 0.0f);
			}
			else if (vclass == SIM_VEH_WRAITH)
			{
				real_point3d jp;
				float jwd;
				uint32_t jflags = base_flags | (veh_grounded ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);

				jp.x = pos.x - 0.20f * up.i;
				jp.y = pos.y - 0.20f * up.j;
				jp.z = pos.z - 0.20f * up.k;
				jwd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &jp) : REAL_MIN;
				if (jwd > -2.2f && jwd < 2.5f)
					jflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
				sim_make_agent(&vc.agents[vc.count++], jp.x, jp.y, jp.z, 1.85f, vx, vy, vz, 2.8f,
					XGPU_WORLD_RT_SIM_AGENT_HOVER_JET, jflags, 2.2f, 1.3f);
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, 1.90f, vx, vy, vz, 2.8f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 0.70f, 0.0f);
			}
			else if (vclass == SIM_VEH_BANSHEE)
			{
				real_point3d jp;
				float jwd;
				uint32_t jflags = base_flags | (veh_grounded ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);

				jp.x = pos.x - 0.25f * up.i;
				jp.y = pos.y - 0.25f * up.j;
				jp.z = pos.z - 0.25f * up.k;
				jwd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &jp) : REAL_MIN;
				if (jwd > -3.5f && jwd < 2.5f)
					jflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
				sim_make_agent(&vc.agents[vc.count++], jp.x, jp.y, jp.z, 1.40f, vx, vy, vz, 2.2f,
					XGPU_WORLD_RT_SIM_AGENT_HOVER_JET, jflags, 3.5f, 1.1f);
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, 1.25f, vx, vy, vz, 1.6f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 0.50f, 0.0f);
			}
			else if (vclass == SIM_VEH_DROPSHIP)
			{
				real_point3d jp;
				float jwd;
				uint32_t jflags = base_flags | (veh_grounded ? XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED : 0u);

				jp.x = pos.x - 0.60f * up.i;
				jp.y = pos.y - 0.60f * up.j;
				jp.z = pos.z - 0.60f * up.k;
				jwd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &jp) : REAL_MIN;
				if (jwd > -5.0f && jwd < 3.0f)
					jflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
				sim_make_agent(&vc.agents[vc.count++], jp.x, jp.y, jp.z, 2.40f, vx, vy, vz, 3.2f,
					XGPU_WORLD_RT_SIM_AGENT_HOVER_JET, jflags, 5.0f, 1.5f);
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, 2.50f, vx, vy, vz, 3.0f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 1.00f, 0.0f);
			}
			else
			{
				float cr = obj->object.bounding_sphere_radius * 0.65f;
				if (!isfinite(cr) || cr < 0.75f)
					cr = 0.75f;
				else if (cr > 2.20f)
					cr = 2.20f;
				sim_make_agent(&vc.agents[vc.count++], pos.x, pos.y, pos.z, cr, vx, vy, vz, 1.5f,
					XGPU_WORLD_RT_SIM_AGENT_CHASSIS, chassis_flags, 0.45f, 0.0f);
			}

			sim_insert_veh_sorted(vehicles, &veh_count, SIM_MAX_VEHICLES, &vc);
		}
		else if (type == _object_type_projectile)
		{
			float radius = 0.30f, strength = 0.9f, wd;
			uint32_t pflags = 0u;
			struct xgpu_world_rt_sim_agent a;

			if (dist_sq > SIM_PROJECTILE_RANGE_SQ)
				continue;
			if (TEST_FLAG(obj->object.flags, _object_invisible_bit))
				continue;
			if (!sim_classify_projectile_cached(obj->definition_index, &radius, &strength))
				continue;
			if (TEST_FLAG(obj->object.flags, _object_on_ground_bit))
				pflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED;
			wd = bsp_has_water ? scenario_location_water_depth(&obj->object.location, &pos) : REAL_MIN;
			if (wd > 0.0f && wd < 2.0f)
				pflags |= XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER;
			sim_make_agent(&a, pos.x, pos.y, pos.z, radius, vx, vy, vz, strength,
				XGPU_WORLD_RT_SIM_AGENT_PROJECTILE, pflags, 0.0f, 0.0f);
			sim_insert_agent_sorted(projs, &proj_count, SIM_MAX_PROJECTILES, &a, dist_sq);
		}
	}

	/* 4. Mirror live volumetric blasts into unified BLAST agents */
	if (blasts && blast_count > 0u)
	{
		for (i = 0u; i < blast_count; i++)
		{
			float bdx, bdy, bdz, bdist_sq, norm_age, bstrength;
			struct xgpu_world_rt_sim_agent a;

			if (!isfinite(blasts[i].pos[0] + blasts[i].pos[1] + blasts[i].pos[2]))
				continue;
			bdx = blasts[i].pos[0] - eye[0];
			bdy = blasts[i].pos[1] - eye[1];
			bdz = blasts[i].pos[2] - eye[2];
			bdist_sq = bdx * bdx + bdy * bdy + bdz * bdz;
			if (bdist_sq > SIM_BLAST_RANGE_SQ)
				continue;
			norm_age = blasts[i].duration > 1.0e-3f ? (blasts[i].age / blasts[i].duration) : 1.0f;
			if (norm_age < 0.0f)
				norm_age = 0.0f;
			else if (norm_age > 1.0f)
				norm_age = 1.0f;
			switch (blasts[i].kind)
			{
				case WORLD_RT_BLAST_VEHICLE: bstrength = 4.0f; break;
				case WORLD_RT_BLAST_WRAITH: bstrength = 3.6f; break;
				case WORLD_RT_BLAST_FUEL_ROD: bstrength = 3.2f; break;
				case WORLD_RT_BLAST_PLASMA: bstrength = 2.8f; break;
				case WORLD_RT_BLAST_NEEDLER: bstrength = 2.5f; break;
				case WORLD_RT_BLAST_FRAG: bstrength = 2.9f; break;
				default: bstrength = 3.0f; break;
			}
			sim_make_agent(&a, blasts[i].pos[0], blasts[i].pos[1], blasts[i].pos[2],
				blasts[i].radius, 0.0f, 0.0f, 0.0f, bstrength,
				XGPU_WORLD_RT_SIM_AGENT_BLAST, 0u, 0.0f, norm_age);
			sim_insert_agent_sorted(blast_cands, &blast_cand_count, SIM_MAX_BLASTS, &a, bdist_sq);
		}
	}

	/* Pack prioritized feed up to XGPU_WORLD_RT_SIM_AGENTS (64) */
	if (has_local_biped && out_count < XGPU_WORLD_RT_SIM_AGENTS)
		out[out_count++] = local_biped_agent;

	for (i = 0u; i < blast_cand_count && out_count < XGPU_WORLD_RT_SIM_AGENTS && i < 12u; i++)
		out[out_count++] = blast_cands[i].agent;

	reserve_proj = proj_count < SIM_MAX_PROJECTILES ? proj_count : SIM_MAX_PROJECTILES;
	reserve_biped = biped_count < 8u ? biped_count : 8u;
	veh_limit = XGPU_WORLD_RT_SIM_AGENTS > (reserve_proj + reserve_biped) ?
		(XGPU_WORLD_RT_SIM_AGENTS - reserve_proj - reserve_biped) : 0u;
	for (i = 0u; i < veh_count; i++)
	{
		if (out_count + vehicles[i].count > veh_limit)
			break;
		for (j = 0u; j < vehicles[i].count; j++)
			out[out_count++] = vehicles[i].agents[j];
	}

	biped_emitted = 0u;
	while (biped_emitted < biped_count && out_count + reserve_proj < XGPU_WORLD_RT_SIM_AGENTS)
		out[out_count++] = bipeds[biped_emitted++].agent;

	for (i = 0u; i < proj_count && out_count < XGPU_WORLD_RT_SIM_AGENTS; i++)
		out[out_count++] = projs[i].agent;

	while (biped_emitted < biped_count && out_count < XGPU_WORLD_RT_SIM_AGENTS)
		out[out_count++] = bipeds[biped_emitted++].agent;

	if (out_count > 0u || sim_agents_sent_count > 0u)
	{
		xgpu_backend_world_rt_sim_agents(out_count ? out : NULL, out_count);
		sim_agents_sent_count = out_count;
	}
}

unsigned int world_rt_source_blasts(struct world_rt_blast *blasts, unsigned int maximum)
{
	double now;
	float dt;
	long cur_identifier;
	unsigned int i, out_count, copy_count;

	if (!rt_blast_initialized)
		world_rt_source_blasts_reset();
	if (!global_structure_bsp_get() || !object_header_data || !object_header_data->valid)
	{
		if (rt_blast_count || sim_agents_sent_count)
			world_rt_source_blasts_reset();
		return 0;
	}

	cur_identifier = (long)(unsigned short)object_header_data->next_identifier;
	if (rt_blast_last_identifier >= 0 && cur_identifier < rt_blast_last_identifier)
		world_rt_source_blasts_reset();
	rt_blast_last_identifier = cur_identifier;

	now = world_rt_source_game_time();
	if (!rt_blast_time_valid)
	{
		rt_blast_last_time = now;
		rt_blast_time_valid = 1;
		dt = 0.0f;
	}
	else if (now < rt_blast_last_time - 0.5 || now > rt_blast_last_time + 5.0)
	{
		world_rt_source_blasts_reset();
		rt_blast_last_time = now;
		rt_blast_time_valid = 1;
		rt_blast_last_identifier = cur_identifier;
		dt = 0.0f;
	}
	else
	{
		dt = (float)(now - rt_blast_last_time);
		if (dt < 0.0f)
			dt = 0.0f;
		if (dt > 0.1f)
			dt = 0.1f;
		rt_blast_last_time = now;
	}

	out_count = 0;
	for (i = 0; i < rt_blast_count; i++)
	{
		rt_blasts[i].age += dt;
		if (rt_blasts[i].age < rt_blasts[i].duration)
		{
			if (out_count != i)
				rt_blasts[out_count] = rt_blasts[i];
			out_count++;
		}
	}
	rt_blast_count = out_count;

	copy_count = rt_blast_count;
	if (copy_count > maximum)
		copy_count = maximum;
	if (blasts && copy_count)
		memcpy(blasts, rt_blasts, copy_count * sizeof(blasts[0]));

	/* Optional deterministic debug test trigger (HALO_TEST_BLAST): zero effect when unset */
	blast_parse_test_env();
	if (rt_blast_test_mode >= 0 && blasts && maximum > 0)
	{
		unsigned int test_kind;
		float test_dur, test_rad;
		float fx, fy, fz, flen;
		unsigned int slot;

		test_kind = (rt_blast_test_mode == 7) ? (rt_blast_test_loop % 7u) : (unsigned int)rt_blast_test_mode;
		test_rad = (test_kind == WORLD_RT_BLAST_VEHICLE) ? 2.65f :
			(test_kind == WORLD_RT_BLAST_NEEDLER) ? 1.25f :
			(test_kind == WORLD_RT_BLAST_FRAG) ? 1.35f : 1.85f;
		test_dur = (test_kind == WORLD_RT_BLAST_VEHICLE) ? 2.50f :
			(test_kind == WORLD_RT_BLAST_NEEDLER) ? 1.15f :
			(test_kind == WORLD_RT_BLAST_FRAG) ? 1.64f : 1.75f;
		rt_blast_test_age += dt;
		if (rt_blast_test_age >= test_dur)
		{
			rt_blast_test_age = 0.02f;
			rt_blast_test_loop++;
			if (rt_blast_test_mode == 7)
			{
				test_kind = rt_blast_test_loop % 7u;
				test_rad = (test_kind == WORLD_RT_BLAST_VEHICLE) ? 2.65f :
					(test_kind == WORLD_RT_BLAST_NEEDLER) ? 1.25f :
					(test_kind == WORLD_RT_BLAST_FRAG) ? 1.35f : 1.85f;
				test_dur = (test_kind == WORLD_RT_BLAST_VEHICLE) ? 2.50f :
					(test_kind == WORLD_RT_BLAST_NEEDLER) ? 1.15f :
					(test_kind == WORLD_RT_BLAST_FRAG) ? 1.64f : 1.75f;
			}
		}

		fx = render.camera.forward.i;
		fy = render.camera.forward.j;
		fz = render.camera.forward.k;
		flen = sqrtf(fx * fx + fy * fy + fz * fz);
		if (flen > 1.0e-4f)
		{
			fx /= flen;
			fy /= flen;
			fz /= flen;
		}
		else
		{
			fx = 1.0f;
			fy = 0.0f;
			fz = 0.0f;
		}

		slot = copy_count < maximum ? copy_count++ : (maximum - 1u);
		blasts[slot].pos[0] = render.camera.position.x + fx * 6.0f;
		blasts[slot].pos[1] = render.camera.position.y + fy * 6.0f;
		blasts[slot].pos[2] = render.camera.position.z + fz * 6.0f;
		blasts[slot].age = rt_blast_test_age;
		blasts[slot].radius = test_rad;
		blasts[slot].duration = test_dur;
		blasts[slot].kind = test_kind;
		blasts[slot].seed = 0x517cc1b7u + rt_blast_test_loop * 193u;
	}

	world_rt_source_sim_agents_emit(blasts, copy_count);
	return copy_count;
}

/* ---------- unified GPU 3D emissive & volumetric effects (Track 1)
 * Extracts active world-space light volumes (mgs2 -> CAPSULE), emissive & smoke
 * contrails (cont -> BEAM / SMOKE_TUBE), and lightning bolts (elec -> ARC) into
 * LT2_BUFFER_VOL_EFFECTS (up to WORLD_RT_VOL_EFFECTS = 512 primitives per frame).
 * Records per-datum replaced bitsets so classic 2D billboard / ribbon / strip
 * draws skip ONLY instances cleanly emitted into the 3D buffer (if budget fills,
 * remaining instances fall back to classic draw seamlessly). */

#define VOL_EFFECTS_MAX_DIST_SQ (130.0f * 130.0f)
#define VOL_LV_BITSET_WORDS ((HALO_PORT_MAXIMUM_LIGHT_VOLUMES + 31) / 32)
#define VOL_CONTRAIL_BITSET_WORDS (((HALO_PORT_MAXIMUM_CONTRAILS * 4) + 31) / 32)
#define VOL_LIGHTNING_BITSET_WORDS ((256 + 31) / 32)

extern boolean render_contrails_enabled;
extern int lt_lights_pass_on(void);

static uint32_t vol_lv_replaced[VOL_LV_BITSET_WORDS];
static uint32_t vol_contrail_replaced[VOL_CONTRAIL_BITSET_WORDS];
static uint32_t vol_lightning_replaced[VOL_LIGHTNING_BITSET_WORDS];
static int vol_effects_active_frame;
static int vol_effects_env_checked;
static int vol_effects_env_on;

#define VOL_BMP_TINT_CACHE_SIZE 128
static struct
{
	long bitmap_tag;
	short bmp_idx;
	int valid;
	float rgb[3];
} vol_bmp_tint_cache[VOL_BMP_TINT_CACHE_SIZE];

static void vol_bitmap_tint_cache_reset(void)
{
	memset(vol_bmp_tint_cache, 0, sizeof(vol_bmp_tint_cache));
}

static float vol_clampf(float v, float lo, float hi);

/* Sample bright-pixel chromaticity of an mgs2/cont bitmap once and cache it, so effects whose
 * hue lives in the bitmap texture (Shade turret purple plasma, Plasma Pistol green, Needler pink)
 * keep their exact authentic Halo color while white glow textures remain neutral (1, 1, 1). */
static void vol_bitmap_chromatic_tint(long bitmap_tag, short bmp_idx, float out_rgb[3])
{
	unsigned int slot, probe;
	struct world_rt_source_map map;
	unsigned long *texels;
	unsigned long w = 0, h = 0, i, n;
	double sr = 0.0, sg = 0.0, sb = 0.0, sw = 0.0;
	float r = 1.0f, g = 1.0f, b = 1.0f;

	out_rgb[0] = 1.0f;
	out_rgb[1] = 1.0f;
	out_rgb[2] = 1.0f;
	if (bitmap_tag == NONE || bmp_idx < 0)
		return;

	slot = (((unsigned int)bitmap_tag * 2654435761u) ^ ((unsigned int)bmp_idx * 40503u)) & (VOL_BMP_TINT_CACHE_SIZE - 1u);
	for (probe = 0; probe < VOL_BMP_TINT_CACHE_SIZE; probe++)
	{
		unsigned int idx = (slot + probe) & (VOL_BMP_TINT_CACHE_SIZE - 1u);
		if (!vol_bmp_tint_cache[idx].valid)
		{
			slot = idx;
			break;
		}
		if (vol_bmp_tint_cache[idx].bitmap_tag == bitmap_tag &&
			vol_bmp_tint_cache[idx].bmp_idx == bmp_idx)
		{
			out_rgb[0] = vol_bmp_tint_cache[idx].rgb[0];
			out_rgb[1] = vol_bmp_tint_cache[idx].rgb[1];
			out_rgb[2] = vol_bmp_tint_cache[idx].rgb[2];
			return;
		}
	}

	map.bitmap = bitmap_tag;
	map.index = bmp_idx;
	texels = world_rt_source_texels(&map, 32, &w, &h);
	if (texels && w > 0 && h > 0)
	{
		n = w * h;
		for (i = 0; i < n; i++)
		{
			unsigned long px = texels[i];
			float a = (float)((px >> 24) & 0xFFul) * (1.0f / 255.0f);
			float pr = (float)((px >> 16) & 0xFFul) * (1.0f / 255.0f);
			float pg = (float)((px >> 8) & 0xFFul) * (1.0f / 255.0f);
			float pb = (float)(px & 0xFFul) * (1.0f / 255.0f);
			float pmax = pr > pg ? (pr > pb ? pr : pb) : (pg > pb ? pg : pb);
			float pmin = pr < pg ? (pr < pb ? pr : pb) : (pg < pb ? pg : pb);
			float sat = pmax > 0.05f ? (pmax - pmin) / pmax : 0.0f;
			float wt = pmax * (a > 0.05f ? a : 1.0f) * (0.25f + 2.5f * sat);

			if (pmax > 0.08f)
			{
				sr += (double)(pr * wt);
				sg += (double)(pg * wt);
				sb += (double)(pb * wt);
				sw += (double)wt;
			}
		}
		world_rt_source_texels_free(texels);
		if (sw > 1.0e-4)
		{
			float mr = (float)(sr / sw);
			float mg = (float)(sg / sw);
			float mb = (float)(sb / sw);
			float mmax = mr > mg ? (mr > mb ? mr : mb) : (mg > mb ? mg : mb);
			if (mmax > 0.05f)
			{
				r = vol_clampf(mr / mmax, 0.0f, 1.0f);
				g = vol_clampf(mg / mmax, 0.0f, 1.0f);
				b = vol_clampf(mb / mmax, 0.0f, 1.0f);
			}
		}
	}

	if (!vol_bmp_tint_cache[slot].valid)
	{
		vol_bmp_tint_cache[slot].bitmap_tag = bitmap_tag;
		vol_bmp_tint_cache[slot].bmp_idx = bmp_idx;
		vol_bmp_tint_cache[slot].rgb[0] = r;
		vol_bmp_tint_cache[slot].rgb[1] = g;
		vol_bmp_tint_cache[slot].rgb[2] = b;
		vol_bmp_tint_cache[slot].valid = 1;
	}
	out_rgb[0] = r;
	out_rgb[1] = g;
	out_rgb[2] = b;
}

static int vol_effects_enabled(void)
{
	if (!vol_effects_env_checked)
	{
		char const *env = getenv("HALO_RT_VOL_EFFECTS");

		vol_effects_env_on = (!env || env[0] != '0') ? 1 : 0;
		vol_effects_env_checked = 1;
	}
	return vol_effects_env_on;
}

static float vol_srgb_to_linear(float c)
{
	if (!(c > 0.0f))
		return 0.0f;
	if (c > 4.0f)
		c = 4.0f;
	return powf(c, 2.2f);
}

static float vol_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static void vol_bitset_set(uint32_t *bits, unsigned int max_bits, unsigned int index)
{
	if (index < max_bits)
		bits[index >> 5] |= 1u << (index & 31u);
}

static int vol_bitset_test(uint32_t const *bits, unsigned int max_bits, unsigned int index)
{
	if (index >= max_bits)
		return 0;
	return (bits[index >> 5] & (1u << (index & 31u))) != 0u ? 1 : 0;
}

void world_rt_source_vol_effects_reset(void)
{
	memset(vol_lv_replaced, 0, sizeof(vol_lv_replaced));
	memset(vol_contrail_replaced, 0, sizeof(vol_contrail_replaced));
	memset(vol_lightning_replaced, 0, sizeof(vol_lightning_replaced));
	vol_effects_active_frame = 0;
}

int halo_world_rt_vol_light_volume_replaced(long object_index, long light_volume_index)
{
	unsigned int abs_idx;

	(void)object_index;
	if (!vol_effects_active_frame || light_volume_index == NONE)
		return 0;
	abs_idx = (unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(light_volume_index);
	return vol_bitset_test(vol_lv_replaced, HALO_PORT_MAXIMUM_LIGHT_VOLUMES, abs_idx);
}

int halo_world_rt_vol_contrail_replaced(long contrail_index, short instance_index)
{
	unsigned int abs_idx;

	if (!vol_effects_active_frame || contrail_index == NONE || instance_index < 0 || instance_index >= 4)
		return 0;
	abs_idx = (unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(contrail_index);
	if (abs_idx >= HALO_PORT_MAXIMUM_CONTRAILS)
		return 0;
	return vol_bitset_test(vol_contrail_replaced, HALO_PORT_MAXIMUM_CONTRAILS * 4u,
		abs_idx * 4u + (unsigned int)instance_index);
}

int halo_world_rt_vol_lightning_replaced(long object_index, long widget_index)
{
	unsigned int abs_idx;

	(void)object_index;
	if (!vol_effects_active_frame || widget_index == NONE)
		return 0;
	abs_idx = (unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(widget_index);
	return vol_bitset_test(vol_lightning_replaced, 256u, abs_idx);
}

static long vol_local_first_person_unit(void)
{
	short lp;
	long player_index;
	struct player_datum const *player;

	lp = render.local_player_index;
	if (lp < 0 || lp >= MAXIMUM_LOCAL_PLAYERS)
		lp = 0;
	player_index = local_player_get_player_index(lp);
	if (player_index == NONE)
		return NONE;
	if (!local_player_is_first_person(lp))
		return NONE;
	player = player_try_and_get(player_index);
	return player ? player->unit_index : NONE;
}

static int vol_object_attached_to_unit(long object_index, struct object_datum const *obj, long unit_index)
{
	int depth;
	long cur_idx;
	struct object_datum const *cur;

	if (unit_index == NONE || object_index == NONE)
		return 0;
	cur_idx = object_index;
	cur = obj;
	for (depth = 0; depth < 8 && cur_idx != NONE; depth++)
	{
		if (cur_idx == unit_index)
			return 1;
		if (!cur)
			cur = (struct object_datum const *)object_try_and_get(cur_idx);
		if (!cur)
			break;
		cur_idx = cur->object.parent_object_index;
		cur = NULL;
	}
	return 0;
}

static float vol_near_eye_fade(float dist_sq)
{
	float dist, t;

	if (dist_sq <= 0.35f * 0.35f)
		return 0.0f;
	if (dist_sq >= 0.65f * 0.65f)
		return 1.0f;
	dist = sqrtf(dist_sq);
	t = (dist - 0.35f) / (0.65f - 0.35f);
	return t * t * (3.0f - 2.0f * t);
}

static float vol_point_seg_dist_sq(float const pt[3], float const p0[3], float const p1[3])
{
	float ux = p1[0] - p0[0];
	float uy = p1[1] - p0[1];
	float uz = p1[2] - p0[2];
	float wx = pt[0] - p0[0];
	float wy = pt[1] - p0[1];
	float wz = pt[2] - p0[2];
	float len2 = ux * ux + uy * uy + uz * uz;
	float s = 0.0f;
	float dx, dy, dz;

	if (len2 > 1.0e-8f)
	{
		s = (wx * ux + wy * uy + wz * uz) / len2;
		if (s < 0.0f)
			s = 0.0f;
		else if (s > 1.0f)
			s = 1.0f;
	}
	dx = wx - ux * s;
	dy = wy - uy * s;
	dz = wz - uz * s;
	return dx * dx + dy * dy + dz * dz;
}

unsigned int world_rt_source_vol_effects(struct world_rt_vol_effect *effects, unsigned int maximum)
{
	float eye[3];
	float phase;
	long fp_unit;
	unsigned int out_count;

	world_rt_source_vol_effects_reset();
	if (!effects || maximum == 0u || !vol_effects_enabled() || !lt_lights_pass_on())
		return 0u;
	if (!global_structure_bsp_get() || !object_header_data || !object_header_data->valid)
		return 0u;
	if (maximum > WORLD_RT_VOL_EFFECTS)
		maximum = WORLD_RT_VOL_EFFECTS;

	vol_effects_active_frame = 1;
	eye[0] = render.camera.position.x;
	eye[1] = render.camera.position.y;
	eye[2] = render.camera.position.z;
	phase = (float)fmod(world_rt_source_game_time(), 1000.0);
	if (!isfinite(phase))
		phase = 0.0f;
	fp_unit = vol_local_first_person_unit();
	out_count = 0u;

	/* 1. Active world-space Light Volumes (mgs2 -> CAPSULE) and Lightning (elec -> ARC). */
	if (widget_data && widget_data->valid)
	{
		struct object_iterator obj_it;
		struct object_datum const *obj;

		object_iterator_new(&obj_it, 0xFFFFFFFFul, 0);
		while (out_count < maximum &&
			(obj = (struct object_datum const *)object_iterator_next(&obj_it)) != NULL)
		{
			long root_idx;
			float odx, ody, odz;
			long widx;

			if (obj->definition_index == NONE || obj->object.first_widget_index == NONE)
				continue;
			if (TEST_FLAG(obj->object.flags, _object_invisible_bit) || obj->object.node_matrices.size <= 0)
				continue;
			/* Never emit/fallback widgets on the local player's hidden 3P first-person biped
			 * (e.g., Needler shards or plasma grenades stuck into Chief's body right in front
			 * of the camera). Mark them replaced so direct-effects cannot fall back to 2D quads. */
			if (fp_unit != NONE && vol_object_attached_to_unit(obj_it.index, obj, fp_unit))
			{
				long sw = obj->object.first_widget_index;

				while (sw != NONE)
				{
					struct widget_datum const *wskip = (struct widget_datum const *)datum_try_and_get(widget_data, sw);

					if (!wskip)
						break;
					if (wskip->type == _widget_type_light_volume && wskip->type_datum_index != NONE)
						vol_bitset_set(vol_lv_replaced, HALO_PORT_MAXIMUM_LIGHT_VOLUMES,
							(unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(wskip->type_datum_index));
					else if (wskip->type == _widget_type_lightning && wskip->type_datum_index != NONE)
						vol_bitset_set(vol_lightning_replaced, 256u,
							(unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(wskip->type_datum_index));
					sw = wskip->next_widget_index;
				}
				continue;
			}
			root_idx = obj->object.parent_object_index != NONE ?
				object_get_ultimate_parent(obj_it.index) : obj_it.index;
			if (root_idx != NONE && root_idx != obj_it.index)
			{
				struct object_datum const *root_obj = object_try_and_get(root_idx);

				if (!root_obj || TEST_FLAG(root_obj->object.flags, _object_invisible_bit))
					continue;
			}

			odx = obj->object.bounding_sphere_center.x - eye[0];
			ody = obj->object.bounding_sphere_center.y - eye[1];
			odz = obj->object.bounding_sphere_center.z - eye[2];
			if (!isfinite(odx + ody + odz) || odx * odx + ody * ody + odz * odz > VOL_EFFECTS_MAX_DIST_SQ)
				continue;

			widx = obj->object.first_widget_index;
			while (widx != NONE && out_count < maximum)
			{
				struct widget_datum const *w = (struct widget_datum const *)datum_try_and_get(widget_data, widx);

				if (!w)
					break;
				if (w->type == _widget_type_light_volume && w->type_datum_index != NONE)
				{
					long lv_def_idx = light_volume_port_definition_index(w->type_datum_index);
					struct light_volume_definition const *lvdef;
					struct light_volume_frame const *lvframe;
					struct object_marker marker;
					float brightness;
					float r0, r1, a0, a1, len_v, avg_r, overlap, hdr_gain;
					float p0[3], p1[3];
					unsigned int abs_lv;
					struct world_rt_vol_effect *dst;

					if (lv_def_idx != NONE)
					{
						lvdef = light_volume_definition_get(lv_def_idx);
						if (lvdef && lvdef->count > 0 && lvdef->frames.count > 0 &&
							object_get_marker_by_name(obj_it.index, lvdef->attachment_marker, &marker, 1) > 0)
						{
							lvframe = TAG_BLOCK_GET_ELEMENT(&lvdef->frames, 0, struct light_volume_frame);
							{
								float vdx = marker.matrix.position.x - eye[0];
								float vdy = marker.matrix.position.y - eye[1];
								float vdz = marker.matrix.position.z - eye[2];
								float vlen = sqrtf(vdx * vdx + vdy * vdy + vdz * vdz);
								float par_dot = 0.0f;
								float par_t;

								if (vlen > 1.0e-4f)
								{
									par_dot = fabsf((vdx * marker.matrix.forward.i +
										vdy * marker.matrix.forward.j +
										vdz * marker.matrix.forward.k) / vlen);
									if (par_dot > 1.0f)
										par_dot = 1.0f;
								}
								par_t = par_dot * par_dot;
								brightness = lvdef->perpendicular_brightness_scale * (1.0f - par_t) +
									lvdef->parallel_brightness_scale * par_t;
							}
							brightness = vol_clampf(brightness, 0.0f, 1.0f);
							if (lvdef->brightness_scale_source >= 1 && lvdef->brightness_scale_source <= 4)
							{
								real ext = 1.0f;
								if (object_get_function_value(obj_it.index, (short)(lvdef->brightness_scale_source - 1), &ext))
									brightness *= ext;
							}
							if (lvdef->far_fade_distance > 0.0f)
							{
								float mdx = marker.matrix.position.x - eye[0];
								float mdy = marker.matrix.position.y - eye[1];
								float mdz = marker.matrix.position.z - eye[2];
								float dist = sqrtf(mdx * mdx + mdy * mdy + mdz * mdz);
								float span = lvdef->far_fade_distance - lvdef->near_fade_distance;

								if (dist >= lvdef->far_fade_distance)
									brightness = 0.0f;
								else if (span > 1.0e-3f && dist > lvdef->near_fade_distance)
									brightness *= vol_clampf((lvdef->far_fade_distance - dist) / span, 0.0f, 1.0f);
							}

							a0 = vol_clampf(lvframe->color_hither.alpha * brightness, 0.0f, 1.0f);
							a1 = vol_clampf(lvframe->color_yon.alpha * brightness, 0.0f, 1.0f);
							r0 = lvframe->radius_hither;
							r1 = lvframe->radius_yon;

							if ((a0 > 0.003f || a1 > 0.003f) &&
								(r0 > 1.0e-4f || r1 > 1.0e-4f) &&
								r0 <= 25.0f && r1 <= 25.0f)
							{
								float d0 = lvframe->offset_from_marker;
								float d1 = lvframe->offset_from_marker + lvframe->length;

								p0[0] = marker.matrix.position.x + marker.matrix.forward.i * d0;
								p0[1] = marker.matrix.position.y + marker.matrix.forward.j * d0;
								p0[2] = marker.matrix.position.z + marker.matrix.forward.k * d0;
								p1[0] = marker.matrix.position.x + marker.matrix.forward.i * d1;
								p1[1] = marker.matrix.position.y + marker.matrix.forward.j * d1;
								p1[2] = marker.matrix.position.z + marker.matrix.forward.k * d1;

								if (isfinite(p0[0] + p0[1] + p0[2] + p1[0] + p1[1] + p1[2]))
								{
									float bmp_tint[3] = { 1.0f, 1.0f, 1.0f };
									long bmp_group_idx = lvdef->map.index != NONE ? lvdef->map.index :
										(global_rasterizer_data ? global_rasterizer_data->glow.index : NONE);
									float near_fade = 1.0f;

									abs_lv = (unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(w->type_datum_index);
									if (obj->object.type == _object_type_projectile)
									{
										near_fade = vol_near_eye_fade(vol_point_seg_dist_sq(eye, p0, p1));
										if (near_fade <= 0.001f)
										{
											/* Suppress camera-clipping projectile volumes without falling back */
											vol_bitset_set(vol_lv_replaced, HALO_PORT_MAXIMUM_LIGHT_VOLUMES, abs_lv);
											widx = w->next_widget_index;
											continue;
										}
										/* Keep thin needle/shard light volumes razor-tight (shader expands halo 3.2x) */
										if (vol_is_needle_projectile(obj->definition_index))
										{
											r0 *= 0.45f;
											r1 *= 0.45f;
										}
										a0 *= near_fade;
										a1 *= near_fade;
									}
									if (bmp_group_idx != NONE)
										vol_bitmap_chromatic_tint(bmp_group_idx, 0, bmp_tint);

									r0 = vol_clampf(r0, 0.008f, 25.0f);
									r1 = vol_clampf(r1, 0.008f, 25.0f);
									avg_r = 0.5f * (r0 + r1);
									len_v = fabsf(lvframe->length);
									overlap = ((float)lvdef->count * avg_r) / (len_v + avg_r > 0.05f ? len_v + avg_r : 0.05f);
									overlap = vol_clampf(overlap, 0.75f, 4.0f);
									hdr_gain = 1.15f + 0.55f * sqrtf(overlap);

									dst = &effects[out_count++];
									dst->p0[0] = p0[0]; dst->p0[1] = p0[1]; dst->p0[2] = p0[2];
									dst->r0 = r0;
									dst->p1[0] = p1[0]; dst->p1[1] = p1[1]; dst->p1[2] = p1[2];
									dst->r1 = r1;
									dst->color0[0] = vol_srgb_to_linear(lvframe->color_hither.red * bmp_tint[0]) * hdr_gain;
									dst->color0[1] = vol_srgb_to_linear(lvframe->color_hither.green * bmp_tint[1]) * hdr_gain;
									dst->color0[2] = vol_srgb_to_linear(lvframe->color_hither.blue * bmp_tint[2]) * hdr_gain;
									dst->alpha0 = a0;
									dst->color1[0] = vol_srgb_to_linear(lvframe->color_yon.red * bmp_tint[0]) * hdr_gain;
									dst->color1[1] = vol_srgb_to_linear(lvframe->color_yon.green * bmp_tint[1]) * hdr_gain;
									dst->color1[2] = vol_srgb_to_linear(lvframe->color_yon.blue * bmp_tint[2]) * hdr_gain;
									dst->alpha1 = a1;
									dst->kind_flags = WORLD_RT_VOL_EFFECT_CAPSULE |
										WORLD_RT_VOL_EFFECT_FLAG_ADDITIVE |
										WORLD_RT_VOL_EFFECT_FLAG_TURBULENT;
									dst->seed = (abs_lv * 2654435761u) ^ ((unsigned int)lv_def_idx * 2246822519u) ^ 1u;
									dst->phase = phase;
									dst->param = overlap;
									vol_bitset_set(vol_lv_replaced, HALO_PORT_MAXIMUM_LIGHT_VOLUMES, abs_lv);
								}
							}
						}
					}
				}
				else if (w->type == _widget_type_lightning && w->type_datum_index != NONE)
				{
					float arc_p0[32][3], arc_p1[32][3];
					float arc_r0[32], arc_r1[32];
					float arc_c0[32][4], arc_c1[32][4];
					float arc_jit[32];
					unsigned int arc_seed[32];
					int remain = (int)(maximum - out_count);
					int cap = remain > 32 ? 32 : remain;
					int seg_n;

					if (cap > 0)
					{
						seg_n = lightning_port_extract_arcs(
							obj_it.index, w->type_datum_index,
							arc_p0, arc_p1, arc_r0, arc_r1, arc_c0, arc_c1, arc_jit, arc_seed, cap);
						if (seg_n > 0)
						{
							int s;
							unsigned int abs_ln = (unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(w->type_datum_index);

							for (s = 0; s < seg_n; s++)
							{
								struct world_rt_vol_effect *dst = &effects[out_count++];
								float dx = arc_p1[s][0] - arc_p0[s][0];
								float dy = arc_p1[s][1] - arc_p0[s][1];
								float dz = arc_p1[s][2] - arc_p0[s][2];
								float slen = sqrtf(dx * dx + dy * dy + dz * dz);
								float jit = vol_clampf(fabsf(arc_jit[s]), 0.01f, slen * 0.45f + 0.05f);

								dst->p0[0] = arc_p0[s][0]; dst->p0[1] = arc_p0[s][1]; dst->p0[2] = arc_p0[s][2];
								/* Halo's lightning thickness is full billboard quad width; the
								crackle filament inside lightning_noisy spans ~22% of the quad. */
								dst->r0 = vol_clampf(arc_r0[s] * 0.22f, 0.004f, 0.35f);
								dst->p1[0] = arc_p1[s][0]; dst->p1[1] = arc_p1[s][1]; dst->p1[2] = arc_p1[s][2];
								dst->r1 = vol_clampf(arc_r1[s] * 0.22f, 0.004f, 0.35f);
								dst->color0[0] = vol_srgb_to_linear(arc_c0[s][0]) * 1.45f;
								dst->color0[1] = vol_srgb_to_linear(arc_c0[s][1]) * 1.45f;
								dst->color0[2] = vol_srgb_to_linear(arc_c0[s][2]) * 1.45f;
								dst->alpha0 = vol_clampf(arc_c0[s][3], 0.0f, 1.0f);
								dst->color1[0] = vol_srgb_to_linear(arc_c1[s][0]) * 1.45f;
								dst->color1[1] = vol_srgb_to_linear(arc_c1[s][1]) * 1.45f;
								dst->color1[2] = vol_srgb_to_linear(arc_c1[s][2]) * 1.45f;
								dst->alpha1 = vol_clampf(arc_c1[s][3], 0.0f, 1.0f);
								dst->kind_flags = WORLD_RT_VOL_EFFECT_ARC |
									WORLD_RT_VOL_EFFECT_FLAG_ADDITIVE |
									WORLD_RT_VOL_EFFECT_FLAG_TURBULENT;
								dst->seed = arc_seed[s];
								dst->phase = phase;
								dst->param = jit * 1.65f;
							}
							vol_bitset_set(vol_lightning_replaced, 256u, abs_ln);
						}
					}
				}
				widx = w->next_widget_index;
			}
		}
	}

	/* 2. Active world-space Contrails (cont -> BEAM for additive/emissive, SMOKE_TUBE for alpha-blended). */
	if (contrail_data && contrail_data->valid && contrail_point_data && contrail_point_data->valid &&
		render_contrails_enabled && out_count < maximum)
	{
		long idx;

		for (idx = data_next_index(contrail_data, NONE);
			idx != NONE && out_count < maximum;
			idx = data_next_index(contrail_data, idx))
		{
			struct contrail_datum const *ct = (struct contrail_datum const *)datum_get(contrail_data, idx);
			struct contrail_definition const *cdef;
			struct shader_effect_definition const *sh;
			short blend;
			int is_beam;
			real_rgb_color change_color;
			float ct_bmp_tint[3] = { 1.0f, 1.0f, 1.0f };
			unsigned int abs_ct;
			int inst;

			if (!ct || ct->definition_index == NONE)
				continue;
			cdef = contrail_definition_get(ct->definition_index);
			if (!cdef || cdef->states.count <= 0)
				continue;
			/* Leave water-surface media contrails and unsupported ground contrails on classic path */
			if (cdef->render_type != _contrail_render_type_viewer &&
				cdef->render_type != _contrail_render_type_vertical &&
				cdef->render_type != _contrail_render_type_horizontal)
				continue;

			sh = (struct shader_effect_definition const *)&cdef->shader;
			blend = sh->framebuffer_blend_function;
			if (blend == 3 || blend == 6 || blend == 7)
				is_beam = 1;
			else if (blend == 0)
				is_beam = 0;
			else
				continue;

			abs_ct = (unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(idx);
			change_color.red = 1.0f;
			change_color.green = 1.0f;
			change_color.blue = 1.0f;
			if (ct->object_index != NONE)
			{
				struct object_datum const *cobj = object_try_and_get(ct->object_index);
				if (cobj && fp_unit != NONE && vol_object_attached_to_unit(ct->object_index, cobj, fp_unit))
				{
					/* Suppress contrails on projectiles stuck into the local player's 3P body */
					if (abs_ct < HALO_PORT_MAXIMUM_CONTRAILS)
					{
						for (inst = 0; inst < 4; inst++)
							vol_bitset_set(vol_contrail_replaced, HALO_PORT_MAXIMUM_CONTRAILS * 4u,
								abs_ct * 4u + (unsigned int)inst);
					}
					continue;
				}
				if (cobj && cobj->definition_index != NONE)
				{
					struct object_definition const *codef = object_definition_get(cobj->definition_index);
					if (codef && VALID_INDEX(ct->attachment_index, codef->object.attachments.count))
					{
						struct object_attachment_definition const *att = TAG_BLOCK_GET_ELEMENT(
							&codef->object.attachments, ct->attachment_index, struct object_attachment_definition);
						short cc_idx = (short)(att->change_color_reference - 1);
						if (VALID_INDEX(cc_idx, NUMBER_OF_OBJECT_CHANGE_COLORS))
							change_color = cobj->object.outgoing_change_colors[cc_idx];
					}
				}
			}

			if (cdef->bitmap.index != NONE)
				vol_bitmap_chromatic_tint(cdef->bitmap.index, 0, ct_bmp_tint);

			for (inst = 0; inst < 4 && out_count < maximum; inst++)
			{
				short pt_total = ct->contrail_point_counts[inst];
				unsigned int start_out = out_count;
				int overflow = 0;
				int near_clipped = 0;
				long pidx = ct->first_contrail_point_indices[inst];
				float prev_pos[3];
				float prev_r = 0.0f;
				float prev_rgb[3];
				float prev_a = 0.0f;
				int have_prev = 0;
				int pt_i = 0;

				if (pt_total < 2)
					continue;

				while (pidx != NONE && pt_i < 256)
				{
					struct contrail_point_datum const *pt = (struct contrail_point_datum const *)datum_get(
						contrail_point_data, pidx);
					struct contrail_point_state const *st;
					real cs, width;
					real_argb_color col;
					float cur_pos[3], cur_r, cur_rgb[3], cur_a;
					long next_pidx;

					if (!pt || !VALID_INDEX((long)pt->state_index, cdef->states.count))
						break;
					next_pidx = pt->next_contrail_point_index;
					st = TAG_BLOCK_GET_ELEMENT(&cdef->states, pt->state_index, struct contrail_point_state);
					cs = (st->scale_flags & (1u << _contrail_state_color_bit)) ? pt->density : 1.0f;
					width = st->width * ((st->scale_flags & (1u << _contrail_state_width_bit)) ? pt->density : 1.0f);
					col.alpha = (st->color_upper_bound.alpha - st->color_lower_bound.alpha) * cs + st->color_lower_bound.alpha;
					col.red = (st->color_upper_bound.red - st->color_lower_bound.red) * cs + st->color_lower_bound.red;
					col.green = (st->color_upper_bound.green - st->color_lower_bound.green) * cs + st->color_lower_bound.green;
					col.blue = (st->color_upper_bound.blue - st->color_lower_bound.blue) * cs + st->color_lower_bound.blue;

					if ((pt->flags & (1u << 1)) && VALID_INDEX((long)pt->state_index + 1, cdef->states.count))
					{
						struct contrail_point_state const *nst = TAG_BLOCK_GET_ELEMENT(
							&cdef->states, pt->state_index + 1, struct contrail_point_state);
						real tr = pt->time;
						real ncs = (nst->scale_flags & (1u << _contrail_state_color_bit)) ? pt->density : 1.0f;
						real nw = nst->width * ((nst->scale_flags & (1u << _contrail_state_width_bit)) ? pt->density : 1.0f);
						real na = (nst->color_upper_bound.alpha - nst->color_lower_bound.alpha) * ncs + nst->color_lower_bound.alpha;
						real nr = (nst->color_upper_bound.red - nst->color_lower_bound.red) * ncs + nst->color_lower_bound.red;
						real ng = (nst->color_upper_bound.green - nst->color_lower_bound.green) * ncs + nst->color_lower_bound.green;
						real nb = (nst->color_upper_bound.blue - nst->color_lower_bound.blue) * ncs + nst->color_lower_bound.blue;

						width = (nw - width) * tr + width;
						col.alpha = (na - col.alpha) * tr + col.alpha;
						col.red = (nr - col.red) * tr + col.red;
						col.green = (ng - col.green) * tr + col.green;
						col.blue = (nb - col.blue) * tr + col.blue;
					}

					col.red *= change_color.red * ct_bmp_tint[0];
					col.green *= change_color.green * ct_bmp_tint[1];
					col.blue *= change_color.blue * ct_bmp_tint[2];
					cur_a = vol_clampf(col.alpha, 0.0f, 1.0f);
					if (pt_i == 0 && !(cdef->flags & (1u << _contrail_first_point_unfaded_bit)))
						cur_a = 0.0f;
					if (next_pidx == NONE && !(cdef->flags & (1u << _contrail_last_point_unfaded_bit)))
						cur_a = 0.0f;

					cur_pos[0] = pt->position.x;
					cur_pos[1] = pt->position.y;
					cur_pos[2] = pt->position.z;
					cur_r = 0.5f * width;
					if (is_beam)
					{
						cur_rgb[0] = vol_srgb_to_linear(col.red) * 1.65f;
						cur_rgb[1] = vol_srgb_to_linear(col.green) * 1.65f;
						cur_rgb[2] = vol_srgb_to_linear(col.blue) * 1.65f;
					}
					else
					{
						cur_rgb[0] = vol_srgb_to_linear(col.red);
						cur_rgb[1] = vol_srgb_to_linear(col.green);
						cur_rgb[2] = vol_srgb_to_linear(col.blue);
					}

					if (have_prev)
					{
						float mx = 0.5f * (prev_pos[0] + cur_pos[0]) - eye[0];
						float my = 0.5f * (prev_pos[1] + cur_pos[1]) - eye[1];
						float mz = 0.5f * (prev_pos[2] + cur_pos[2]) - eye[2];
						float sx = cur_pos[0] - prev_pos[0];
						float sy = cur_pos[1] - prev_pos[1];
						float sz = cur_pos[2] - prev_pos[2];
						float slen_sq = sx * sx + sy * sy + sz * sz;
						float avg_r = 0.5f * (prev_r + cur_r);

						if (isfinite(mx + my + mz + sx + sy + sz) &&
							mx * mx + my * my + mz * mz <= VOL_EFFECTS_MAX_DIST_SQ &&
							slen_sq > 1.0e-7f && avg_r > 1.0e-4f &&
							(prev_a > 0.002f || cur_a > 0.002f))
						{
							float near_fade = is_beam ?
								vol_near_eye_fade(vol_point_seg_dist_sq(eye, prev_pos, cur_pos)) : 1.0f;

							if (near_fade <= 0.001f)
							{
								near_clipped = 1;
							}
							else if (out_count >= maximum)
							{
								overflow = 1;
								break;
							}
							else
							{
								struct world_rt_vol_effect *dst = &effects[out_count++];
								unsigned int kf;

								dst->p0[0] = prev_pos[0]; dst->p0[1] = prev_pos[1]; dst->p0[2] = prev_pos[2];
								dst->r0 = vol_clampf(prev_r, 0.005f, 12.0f);
								dst->p1[0] = cur_pos[0]; dst->p1[1] = cur_pos[1]; dst->p1[2] = cur_pos[2];
								dst->r1 = vol_clampf(cur_r, 0.005f, 12.0f);
								dst->color0[0] = prev_rgb[0]; dst->color0[1] = prev_rgb[1]; dst->color0[2] = prev_rgb[2];
								dst->alpha0 = prev_a * near_fade;
								dst->color1[0] = cur_rgb[0]; dst->color1[1] = cur_rgb[1]; dst->color1[2] = cur_rgb[2];
								dst->alpha1 = cur_a * near_fade;
								if (is_beam)
								{
									kf = WORLD_RT_VOL_EFFECT_BEAM | WORLD_RT_VOL_EFFECT_FLAG_ADDITIVE;
									if (avg_r >= 0.03f)
										kf |= WORLD_RT_VOL_EFFECT_FLAG_TURBULENT;
									dst->param = (blend == 7) ? 0.5f : 1.0f;
								}
								else
								{
									kf = WORLD_RT_VOL_EFFECT_SMOKE_TUBE;
									dst->param = pt_total > 1 ? (float)pt_i / (float)(pt_total - 1) : 0.0f;
								}
								dst->kind_flags = kf;
								dst->seed = (abs_ct * 2654435761u) ^ ((unsigned int)inst * 2246822519u) ^
									((unsigned int)ct->definition_index * 668265263u) ^ 1u;
								dst->phase = phase;
							}
						}
					}

					prev_pos[0] = cur_pos[0]; prev_pos[1] = cur_pos[1]; prev_pos[2] = cur_pos[2];
					prev_r = cur_r;
					prev_rgb[0] = cur_rgb[0]; prev_rgb[1] = cur_rgb[1]; prev_rgb[2] = cur_rgb[2];
					prev_a = cur_a;
					have_prev = 1;
					pidx = next_pidx;
					pt_i++;
				}

				if (overflow)
				{
					/* Roll back partial contrail instance so it cleanly falls back to classic draw */
					out_count = start_out;
					break;
				}
				else if ((out_count > start_out || near_clipped) && abs_ct < HALO_PORT_MAXIMUM_CONTRAILS)
				{
					vol_bitset_set(vol_contrail_replaced, HALO_PORT_MAXIMUM_CONTRAILS * 4u,
						abs_ct * 4u + (unsigned int)inst);
				}
			}
		}
	}

	/* 3. Dynamic projectile light+lens coronas without mgs2 widgets (e.g., thrown/stuck plasma
	 * grenades whose iconic cyan plasma corona is authored as ligh -> lens_flare with zero
	 * mesh self-illumination). Promoted to analytical 3D linear-HDR volumetric orbs rendered
	 * post-DLSS / pre-bloom by lt2_volumetric_effects.comp. */
	{
		extern struct data_array *light_data;

		if (light_data && light_data->valid && out_count < maximum)
		{
			struct vol_light_datum
			{
				struct datum_header header;
				word flags;
				long definition_index;
				long rasterizer_light_index;
				long marker;
				long cluster_reference;
				real_rgb_color color;
				byte reserved20[0xC];
				long object_index;
				real_point3d position;
				real_vector3d forward;
				real_vector3d up;
				real radius;
				long parent_light_index;
				short attachment_marker_index;
			};
			struct vol_light_def_hdr
			{
				byte reserved0[0x18];
				real lens_flare_radius;
				byte reserved1C[0xAC - 0x1C];
				struct tag_reference lens_flare;
			};
			struct data_iterator lit;
			struct vol_light_datum const *ld;

			data_iterator_new(&lit, light_data);
			while (out_count + 1u < maximum &&
				(ld = (struct vol_light_datum const *)data_iterator_next(&lit)) != NULL)
			{
				struct object_datum const *pobj;
				struct object_definition const *pdef;
				struct vol_light_def_hdr const *ldef;
				char const *tname;
				float lpos[3];
				float dx, dy, dz, dist_sq, near_fade;
				float phys_r, obj_scale, r_halo, r_core;
				float cr, cg, cb, cmax, intensity_mod;
				float hr, hg, hb;
				float halo_gain, core_gain, halo_alpha, core_alpha;
				float shell_off;
				unsigned int shell_flag;
				int is_needle, is_grenade, has_model;
				struct world_rt_vol_effect *dst;

				if (ld->definition_index == NONE || ld->object_index == NONE)
					continue;
				pobj = (struct object_datum const *)object_try_and_get(ld->object_index);
				if (!pobj || pobj->object.type != _object_type_projectile)
					continue;
				if (TEST_FLAG(pobj->object.flags, _object_invisible_bit))
					continue;
				/* Skip only projectiles that already emitted a light_volume (mgs2) widget in
				 * section 1; do not skip projectiles that carry non-mgs2 widgets (lightning/glow). */
				if (pobj->object.first_widget_index != NONE && widget_data && widget_data->valid)
				{
					long pw = pobj->object.first_widget_index;
					int has_lv = 0;

					while (pw != NONE)
					{
						struct widget_datum const *wchk = (struct widget_datum const *)datum_try_and_get(widget_data, pw);

						if (!wchk)
							break;
						if (wchk->type == _widget_type_light_volume && wchk->type_datum_index != NONE)
						{
							has_lv = 1;
							break;
						}
						pw = wchk->next_widget_index;
					}
					if (has_lv)
						continue;
				}
				/* Exclude projectiles attached to the local first-person player unit (e.g., stuck
				 * plasma grenades or needles on Chief's hidden 3P body) or any invisible parent. */
				if (fp_unit != NONE && vol_object_attached_to_unit(ld->object_index, pobj, fp_unit))
					continue;
				if (pobj->object.parent_object_index != NONE)
				{
					long root_idx = object_get_ultimate_parent(ld->object_index);
					struct object_datum const *root_obj = root_idx != NONE ?
						(struct object_datum const *)object_try_and_get(root_idx) : NULL;

					if (!root_obj || TEST_FLAG(root_obj->object.flags, _object_invisible_bit))
						continue;
				}
				ldef = (struct vol_light_def_hdr const *)tag_get(0x6C696768ul, ld->definition_index);
				if (!ldef || ldef->lens_flare.index == NONE)
					continue;

				/* Resolve smooth frame-interpolated marker/object position (matching object_lights.c)
				 * so flying plasma grenades and bolts never lag behind their interpolated 3D mesh. */
				lpos[0] = ld->position.x;
				lpos[1] = ld->position.y;
				lpos[2] = ld->position.z;
				if (ld->parent_light_index == NONE)
				{
					struct object_marker lmarker;
					char const *mname = object_get_attachment_marker_name(
						ld->object_index, ld->attachment_marker_index);

					if (mname && object_get_marker_by_name(ld->object_index, mname, &lmarker, 1) > 0)
					{
						lpos[0] = lmarker.matrix.position.x;
						lpos[1] = lmarker.matrix.position.y;
						lpos[2] = lmarker.matrix.position.z;
					}
					else
					{
						real_point3d interp_pos;

						render_interpolation_object_origin(ld->object_index, &interp_pos);
						lpos[0] = interp_pos.x;
						lpos[1] = interp_pos.y;
						lpos[2] = interp_pos.z;
					}
				}

				dx = lpos[0] - eye[0];
				dy = lpos[1] - eye[1];
				dz = lpos[2] - eye[2];
				dist_sq = dx * dx + dy * dy + dz * dz;
				if (!isfinite(dist_sq) || dist_sq > 160.0f * 160.0f || dist_sq <= 0.35f * 0.35f)
					continue;
				near_fade = vol_near_eye_fade(dist_sq);
				if (near_fade <= 0.001f)
					continue;
				cr = ld->color.red > 0.0f ? ld->color.red : 0.0f;
				cg = ld->color.green > 0.0f ? ld->color.green : 0.0f;
				cb = ld->color.blue > 0.0f ? ld->color.blue : 0.0f;
				cmax = cr > cg ? (cr > cb ? cr : cb) : (cg > cb ? cg : cb);
				if (cmax < 0.02f)
					continue;
				/* Preserve animated light brightness modulation while linearizing saturated plasma hue */
				intensity_mod = vol_clampf(0.50f + 0.50f * cmax, 0.50f, 1.0f);
				cr = powf(vol_clampf(cr / cmax, 0.0f, 1.0f), 1.8f);
				cg = powf(vol_clampf(cg / cmax, 0.0f, 1.0f), 1.8f);
				cb = powf(vol_clampf(cb / cmax, 0.0f, 1.0f), 1.8f);
				hr = cr;
				hg = cg;
				hb = cb;

				/* Derive physical orb size from projectile geometry/tag class (NOT 2D screen-space
				 * lens_flare_radius), conserving HDR radiant flux when tightening radius and
				 * flagging shell-wrapped emitters (e.g., plasma grenades) so their own opaque
				 * metallic shell never self-occludes the incandescent plasma core or front aura. */
				pdef = pobj->definition_index != NONE ?
					object_definition_get(pobj->definition_index) : NULL;
				tname = pobj->definition_index != NONE ?
					tag_get_name(pobj->definition_index) : NULL;
				has_model = (pdef && pdef->object.model.index != NONE) ? 1 : 0;
				obj_scale = (isfinite(pobj->object.scale) && pobj->object.scale > 0.05f &&
					pobj->object.scale < 4.0f) ? pobj->object.scale : 1.0f;
				phys_r = (pdef && isfinite(pdef->object.bounding_radius) &&
					pdef->object.bounding_radius > 0.005f) ?
					(pdef->object.bounding_radius * obj_scale) :
					((isfinite(pobj->object.bounding_sphere_radius) &&
					  pobj->object.bounding_sphere_radius > 0.005f) ?
					 pobj->object.bounding_sphere_radius : 0.08f * obj_scale);

				is_needle = (tname && (blast_stristr(tname, "needle") ||
					blast_stristr(tname, "shard") || blast_stristr(tname, "spike") ||
					blast_stristr(tname, "bullet") || blast_stristr(tname, "pellet"))) ? 1 : 0;
				is_grenade = (!is_needle && tname && blast_stristr(tname, "grenade")) ? 1 : 0;
				shell_off = 0.0f;
				shell_flag = 0u;

				if (is_needle || (!is_grenade && phys_r < 0.05f))
				{
					/* Razor-tight pinpoint ember for tiny needle/shard/fast projectiles */
					r_halo = vol_clampf(is_needle ? 0.028f * obj_scale : phys_r * 0.72f, 0.024f, 0.036f);
					r_core = vol_clampf(r_halo * 0.42f, 0.010f, 0.014f);
					halo_gain = 1.80f;
					core_gain = 4.80f;
					halo_alpha = 0.55f * near_fade;
					core_alpha = 0.90f * near_fade;
					if (has_model)
					{
						shell_off = vol_clampf(phys_r * 1.35f, 0.035f, 0.060f);
						shell_flag = 0x800u; /* VOL_FLAG_SHELL_WRAP */
					}
				}
				else if (is_grenade)
				{
					/* Authentic OG Halo 1 plasma grenade: tight crisp hot white-cyan core hugging
					 * the ~11-12 cm physical casing + subtle electric cobalt-cyan corona that pulses
					 * gently when armed/stuck (both mid-air and landed, zero oversized orb bloat). */
					float pulse = vol_clampf(ld->radius > 0.1f ? (0.88f + 0.12f * ld->radius) : 1.0f,
						0.90f, 1.15f);
					r_halo = vol_clampf(0.036f * obj_scale * pulse, 0.032f, 0.046f);
					r_core = vol_clampf(r_halo * 0.40f, 0.013f, 0.019f);
					halo_gain = 2.10f * pulse * intensity_mod;
					core_gain = 5.50f * pulse * intensity_mod;
					halo_alpha = 0.52f * near_fade;
					core_alpha = 0.88f * near_fade;
					shell_off = vol_clampf(phys_r * 0.55f, 0.035f, 0.055f);
					shell_flag = 0x800u; /* VOL_FLAG_SHELL_WRAP */
					/* Deepen outer corona toward authentic electric cobalt-cyan while core stays hot white-cyan */
					if (cb >= 0.70f && cg >= 0.70f && cr < 0.65f)
					{
						hr = cr * 0.45f;
						hg = cg * 0.78f;
						hb = cb * 1.15f;
					}
				}
				else
				{
					/* Medium/heavy plasma bolts, turret bolts, fuel rods: compact physical orb
					 * with flux-conserved HDR radiance for vivid reflections & optical bloom. */
					r_halo = vol_clampf(phys_r * 0.58f, 0.062f, 0.095f);
					r_core = vol_clampf(r_halo * 0.36f, 0.022f, 0.034f);
					halo_gain = 3.80f * intensity_mod;
					core_gain = 9.50f * intensity_mod;
					halo_alpha = 0.70f * near_fade;
					core_alpha = 0.95f * near_fade;
					if (has_model)
					{
						shell_off = vol_clampf(phys_r * 1.35f, 0.050f, 0.100f);
						shell_flag = 0x800u; /* VOL_FLAG_SHELL_WRAP */
					}
				}

				/* Outer turbulent plasma aura */
				dst = &effects[out_count++];
				dst->p0[0] = lpos[0]; dst->p0[1] = lpos[1]; dst->p0[2] = lpos[2];
				dst->p1[0] = lpos[0]; dst->p1[1] = lpos[1]; dst->p1[2] = lpos[2];
				dst->r0 = r_halo;
				dst->r1 = r_halo;
				dst->color0[0] = hr * halo_gain; dst->color0[1] = hg * halo_gain; dst->color0[2] = hb * halo_gain;
				dst->color1[0] = dst->color0[0]; dst->color1[1] = dst->color0[1]; dst->color1[2] = dst->color0[2];
				dst->alpha0 = halo_alpha;
				dst->alpha1 = halo_alpha;
				dst->kind_flags = WORLD_RT_VOL_EFFECT_CAPSULE | WORLD_RT_VOL_EFFECT_FLAG_ADDITIVE |
					WORLD_RT_VOL_EFFECT_FLAG_TURBULENT | shell_flag;
				dst->seed = ((unsigned int)ld->object_index * 2654435761u) ^ 0x504C4153u;
				dst->phase = phase;
				dst->param = shell_flag ? shell_off : 1.0f;

				/* Inner incandescent white-tinted plasma core (drives clean optical HDR bloom) */
				dst = &effects[out_count++];
				dst->p0[0] = lpos[0]; dst->p0[1] = lpos[1]; dst->p0[2] = lpos[2];
				dst->p1[0] = lpos[0]; dst->p1[1] = lpos[1]; dst->p1[2] = lpos[2];
				dst->r0 = r_core;
				dst->r1 = r_core;
				dst->color0[0] = (0.45f + 0.55f * cr) * core_gain;
				dst->color0[1] = (0.45f + 0.55f * cg) * core_gain;
				dst->color0[2] = (0.45f + 0.55f * cb) * core_gain;
				dst->color1[0] = dst->color0[0];
				dst->color1[1] = dst->color0[1];
				dst->color1[2] = dst->color0[2];
				dst->alpha0 = core_alpha;
				dst->alpha1 = core_alpha;
				dst->kind_flags = WORLD_RT_VOL_EFFECT_CAPSULE | WORLD_RT_VOL_EFFECT_FLAG_ADDITIVE | shell_flag;
				dst->seed = ((unsigned int)ld->object_index * 2246822519u) ^ 0x434F5245u;
				dst->phase = phase;
				dst->param = shell_flag ? shell_off : 1.0f;
			}
		}
	}

	return out_count;
}

/* ---------- direct current-frame 360-degree particle/effect extraction (Item 1)
 * Extracts active particles, particle systems, and contrails straight from Halo's
 * simulation tables BEFORE WORLD_AO_PREPASS_BEGIN with zero frustum culling (360°
 * around the eye, up to 64 world units), eliminating the 1-frame reflection lag
 * and behind-camera blind spot of legacy post-pass draw capture. */

extern int halo_lt2_effects_direct_wanted(void);
extern void halo_lt2_effects_direct_submit(const void *quads, unsigned long count, const float eye[3],
	const void *texture_header);
extern boolean local_player_is_first_person(short local_player_index);
extern boolean render_contrails_enabled;
extern int world_rt_particle_traced(long definition_index, long object_index);

#define WORLD_RT_EFFECTS_MAX_QUADS 2048
#define WORLD_RT_EFFECTS_MAX_BUCKETS 64
#define WORLD_RT_EFFECTS_MAX_DIST_SQ (64.0f * 64.0f)
#define WORLD_RT_FX_MAP_U_CLAMP_BIT 1
#define WORLD_RT_FX_MAP_V_CLAMP_BIT 2

static uint32_t world_rt_fx_half(float value)
{
	uint32_t bits, sign, exponent, mantissa;

	if (!(value == value))
		return 0u;
	if (value > 65504.0f)
		value = 65504.0f;
	if (value < -65504.0f)
		value = -65504.0f;
	memcpy(&bits, &value, sizeof(bits));
	sign = (bits >> 16) & 0x8000u;
	exponent = (bits >> 23) & 0xffu;
	mantissa = bits & 0x7fffffu;
	if (exponent < 103u)
		return sign;
	if (exponent < 113u)
	{
		mantissa |= 0x800000u;
		return sign | ((mantissa >> (126u - exponent)) + ((mantissa >> (125u - exponent)) & 1u));
	}
	return sign + (((exponent - 112u) << 10) | (mantissa >> 13)) + ((mantissa >> 12) & 1u);
}

static uint32_t world_rt_fx_halves(float lo, float hi)
{
	return world_rt_fx_half(lo) | (world_rt_fx_half(hi) << 16);
}

static uint32_t world_rt_fx_argb(real a, real r, real g, real b)
{
	uint32_t ca, cr, cg, cb;

	ca = a <= 0.0f ? 0u : a >= 1.0f ? 255u : (uint32_t)(a * 255.0f + 0.5f);
	cr = r <= 0.0f ? 0u : r >= 1.0f ? 255u : (uint32_t)(r * 255.0f + 0.5f);
	cg = g <= 0.0f ? 0u : g >= 1.0f ? 255u : (uint32_t)(g * 255.0f + 0.5f);
	cb = b <= 0.0f ? 0u : b >= 1.0f ? 255u : (uint32_t)(b * 255.0f + 0.5f);
	return (ca << 24) | (cr << 16) | (cg << 8) | cb;
}

static void world_rt_fx_ortho_basis(float const axis[3], float out_a[3], float out_b[3])
{
	float ref[3], len;

	if (fabsf(axis[2]) < 0.9f)
	{
		ref[0] = 0.0f; ref[1] = 0.0f; ref[2] = 1.0f;
	}
	else
	{
		ref[0] = 1.0f; ref[1] = 0.0f; ref[2] = 0.0f;
	}
	out_a[0] = axis[1] * ref[2] - axis[2] * ref[1];
	out_a[1] = axis[2] * ref[0] - axis[0] * ref[2];
	out_a[2] = axis[0] * ref[1] - axis[1] * ref[0];
	len = sqrtf(out_a[0] * out_a[0] + out_a[1] * out_a[1] + out_a[2] * out_a[2]);
	if (len > 1.0e-6f)
	{
		out_a[0] /= len; out_a[1] /= len; out_a[2] /= len;
	}
	else
	{
		out_a[0] = 1.0f; out_a[1] = 0.0f; out_a[2] = 0.0f;
	}
	out_b[0] = axis[1] * out_a[2] - axis[2] * out_a[1];
	out_b[1] = axis[2] * out_a[0] - axis[0] * out_a[2];
	out_b[2] = axis[0] * out_a[1] - axis[1] * out_a[0];
}

struct world_rt_fx_bucket
{
	void const *header;
	int first;
	int count;
};

struct world_rt_fx_collector
{
	struct xgpu_lt_effect quads[WORLD_RT_EFFECTS_MAX_QUADS];
	int next_idx[WORLD_RT_EFFECTS_MAX_QUADS];
	struct world_rt_fx_bucket buckets[WORLD_RT_EFFECTS_MAX_BUCKETS];
	struct xgpu_lt_effect ordered[WORLD_RT_EFFECTS_MAX_QUADS];
	int total;
	int bucket_count;
};

static struct world_rt_fx_collector fx_col;

static void world_rt_fx_push(void const *header, struct xgpu_lt_effect const *quad)
{
	int b, idx;

	if (!header || !quad || fx_col.total >= WORLD_RT_EFFECTS_MAX_QUADS)
		return;
	for (b = 0; b < fx_col.bucket_count; b++)
	{
		if (fx_col.buckets[b].header == header)
			break;
	}
	if (b == fx_col.bucket_count)
	{
		if (fx_col.bucket_count >= WORLD_RT_EFFECTS_MAX_BUCKETS)
			return;
		fx_col.buckets[b].header = header;
		fx_col.buckets[b].first = -1;
		fx_col.buckets[b].count = 0;
		fx_col.bucket_count++;
	}
	idx = fx_col.total++;
	fx_col.quads[idx] = *quad;
	fx_col.next_idx[idx] = fx_col.buckets[b].first;
	fx_col.buckets[b].first = idx;
	fx_col.buckets[b].count++;
}

static uint32_t world_rt_fx_shader_flags(struct shader_effect_definition const *shader, int lit)
{
	short blend = shader ? shader->framebuffer_blend_function : 0;
	uint32_t f;

	if (blend < 0 || blend > 7)
		blend = 0;
	f = (uint32_t)blend << XGPU_LT_EFFECT_BLEND_SHIFT;
	if (lit)
		f |= XGPU_LT_EFFECT_LIT;
	if (shader)
	{
		if (TEST_FLAG(shader->primary_map_flags, WORLD_RT_FX_MAP_U_CLAMP_BIT))
			f |= XGPU_LT_EFFECT_CLAMP_U;
		if (TEST_FLAG(shader->primary_map_flags, WORLD_RT_FX_MAP_V_CLAMP_BIT))
			f |= XGPU_LT_EFFECT_CLAMP_V;
	}
	return f;
}

static void world_rt_fx_sprite_quad(float const pos[3], float const dir[3], float const cam_left[3],
	float const cam_up[3], float const eye[3], short orient, float half_w, float half_h, float rotation,
	int u_mirror, int v_mirror, struct bitmap_group_sprite const *sprite, uint32_t colour, uint32_t flags,
	void const *header)
{
	struct xgpu_lt_effect q;
	float ax[3], ay[3], c = 1.0f, s = 0.0f, mw, mh;
	float u0, u1, v0, v1, um, vm, ua, va;
	uint32_t kind = XGPU_LT_EFFECT_FACING;
	int k;

	if (!(colour >> 24) || !(half_w > 1.0e-4f) || !(half_h > 1.0e-4f))
		return;
	if (orient == _build_sprite_parallel && dir)
	{
		float dlen = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
		if (dlen > 1.0e-5f)
		{
			float to_eye[3], alen;

			ax[0] = dir[0] / dlen; ax[1] = dir[1] / dlen; ax[2] = dir[2] / dlen;
			to_eye[0] = eye[0] - pos[0]; to_eye[1] = eye[1] - pos[1]; to_eye[2] = eye[2] - pos[2];
			ay[0] = to_eye[1] * ax[2] - to_eye[2] * ax[1];
			ay[1] = to_eye[2] * ax[0] - to_eye[0] * ax[2];
			ay[2] = to_eye[0] * ax[1] - to_eye[1] * ax[0];
			alen = sqrtf(ay[0] * ay[0] + ay[1] * ay[1] + ay[2] * ay[2]);
			if (alen > 1.0e-5f)
			{
				ay[0] /= alen; ay[1] /= alen; ay[2] /= alen;
				kind = XGPU_LT_EFFECT_AXIAL;
			}
			else
			{
				float tmp[3];
				world_rt_fx_ortho_basis(ax, ay, tmp);
				kind = XGPU_LT_EFFECT_AXIAL;
			}
		}
		else
		{
			memcpy(ax, cam_left, sizeof(ax));
			memcpy(ay, cam_up, sizeof(ay));
		}
	}
	else if (orient == _build_sprite_perpendicular && dir)
	{
		float dlen = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
		if (dlen > 1.0e-5f)
		{
			float dn[3];
			dn[0] = dir[0] / dlen; dn[1] = dir[1] / dlen; dn[2] = dir[2] / dlen;
			world_rt_fx_ortho_basis(dn, ax, ay);
			kind = XGPU_LT_EFFECT_FIXED;
		}
		else
		{
			memcpy(ax, cam_left, sizeof(ax));
			memcpy(ay, cam_up, sizeof(ay));
		}
	}
	else
	{
		memcpy(ax, cam_left, sizeof(ax));
		memcpy(ay, cam_up, sizeof(ay));
	}
	if (rotation != 0.0f)
	{
		s = sinf(rotation);
		c = cosf(rotation);
	}
	mw = u_mirror ? -half_w : half_w;
	mh = v_mirror ? -half_h : half_h;
	memset(&q, 0, sizeof(q));
	for (k = 0; k < 3; k++)
	{
		q.middle[k] = pos[k];
		q.along[k] = mw * (c * ax[k] + s * ay[k]);
		q.across[k] = mh * (-s * ax[k] + c * ay[k]);
	}
	q.taper = 0.0f;
	u0 = sprite ? sprite->bounds.x0 : 0.0f;
	u1 = sprite ? sprite->bounds.x1 : 1.0f;
	v0 = sprite ? sprite->bounds.y0 : 0.0f;
	v1 = sprite ? sprite->bounds.y1 : 1.0f;
	um = 0.5f * (u0 + u1);
	vm = 0.5f * (v0 + v1);
	ua = 0.5f * (u1 - u0);
	va = 0.5f * (v1 - v0);
	q.uv_middle = world_rt_fx_halves(um, vm);
	q.uv_along = world_rt_fx_halves(ua, 0.0f);
	q.uv_across = world_rt_fx_halves(0.0f, va);
	q.colour[0] = colour;
	q.colour[1] = colour;
	q.flags = kind | flags;
	world_rt_fx_push(header, &q);
}

static real world_rt_fx_pow1(real value, real exponent)
{
	if (value <= 0.0f)
		return 0.0f;
	if (exponent == 1.0f)
		return value;
	return (real)pow((double)value, (double)exponent);
}

#define WORLD_RT_FX_TEX_CACHE_SIZE 128

static struct
{
	unsigned long gen;
	long bitmap;
	short index;
	void const *header;
} fx_tex_cache[WORLD_RT_FX_TEX_CACHE_SIZE];
static unsigned long fx_tex_gen = 0UL;

static void const *world_rt_fx_texture(long bitmap, short index)
{
	unsigned int slot;
	struct world_rt_source_map map;
	void const *header;

	slot = (((unsigned int)bitmap * 2654435761u) ^ ((unsigned int)(unsigned short)index * 40503u)) &
		(WORLD_RT_FX_TEX_CACHE_SIZE - 1u);
	if (fx_tex_cache[slot].gen == fx_tex_gen &&
		fx_tex_cache[slot].bitmap == bitmap &&
		fx_tex_cache[slot].index == index)
	{
		return fx_tex_cache[slot].header;
	}
	map.bitmap = bitmap;
	map.index = index;
	header = world_rt_source_texture(&map);
	fx_tex_cache[slot].gen = fx_tex_gen;
	fx_tex_cache[slot].bitmap = bitmap;
	fx_tex_cache[slot].index = index;
	fx_tex_cache[slot].header = header;
	return header;
}

int world_rt_source_effects_extract(float const eye[3], float const forward[3], float const up[3])
{
	short local_player_index;
	long fp_unit;
	long idx;
	int b;
	float left[3], llen;

	if (!eye || !forward || !up || !halo_lt2_effects_direct_wanted())
		return 0;
	fx_tex_gen++;
	if (fx_tex_gen == 0UL)
	{
		memset(fx_tex_cache, 0, sizeof(fx_tex_cache));
		fx_tex_gen = 1UL;
	}
	left[0] = up[1] * forward[2] - up[2] * forward[1];
	left[1] = up[2] * forward[0] - up[0] * forward[2];
	left[2] = up[0] * forward[1] - up[1] * forward[0];
	llen = sqrtf(left[0] * left[0] + left[1] * left[1] + left[2] * left[2]);
	if (llen > 1.0e-5f)
	{
		left[0] /= llen; left[1] /= llen; left[2] /= llen;
	}
	else
	{
		left[0] = 1.0f; left[1] = 0.0f; left[2] = 0.0f;
	}
	fx_col.total = 0;
	fx_col.bucket_count = 0;
	local_player_index = render.local_player_index;
	if (local_player_index == NONE || !local_player_is_first_person(local_player_index))
		local_player_index = MAXIMUM_LOCAL_PLAYERS;
	fp_unit = vol_local_first_person_unit();

	/* 1. Active standalone particles (360° around eye, no frustum cull). */
	if (particle_data && particle_data->valid && render_particles_enabled)
	{
		for (idx = data_next_index(particle_data, NONE);
			idx != NONE && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS;
			idx = data_next_index(particle_data, idx))
		{
			struct particle_datum const *p = particle_get(idx);
			struct particle_definition const *def;
			struct bitmap_group const *bg;
			struct bitmap_group_sequence const *seq;
			struct bitmap_group_sprite const *spr;
			void const *header;
			real_point3d wpos;
			real_vector3d wdir;
			float pos[3], dir[3], dx, dy, dz, d2, radius, fade, rem;
			boolean owned, is_fp;
			uint32_t col, flags;

			if (!p || p->definition_index == NONE)
				continue;
			if (world_rt_particle_traced(p->definition_index, p->object_index))
				continue;
			owned = p->local_player_index == local_player_index;
			if (TEST_FLAG(p->flags, _particle_datum_dont_draw_first_person_bit) && owned)
				continue;
			if (TEST_FLAG(p->flags, _particle_datum_dont_draw_third_person_bit) && !owned)
				continue;
			is_fp = owned && (TEST_FLAG(p->flags, _particle_datum_dont_draw_third_person_bit) ||
				TEST_FLAG(p->flags, _particle_datum_attached_to_local_player_bit));

			if (p->object_index != NONE)
			{
				real_matrix4x3 const *nm = NULL;
				if (TEST_FLAG(p->flags, _particle_datum_attached_to_local_player_bit))
					nm = first_person_weapon_get_node_matrix(p->local_player_index, p->node_index);
				else if (object_try_and_get(p->object_index))
					nm = object_get_node_matrix(p->object_index, p->node_index);
				if (!nm)
					continue;
				matrix4x3_transform_point(nm, &p->position, &wpos);
				matrix4x3_transform_normal(nm, &p->direction, &wdir);
			}
			else
			{
				wpos = p->position;
				wdir = p->direction;
			}
			pos[0] = wpos.x; pos[1] = wpos.y; pos[2] = wpos.z;
			dir[0] = wdir.i; dir[1] = wdir.j; dir[2] = wdir.k;
			if (!isfinite(pos[0] + pos[1] + pos[2]))
				continue;
			dx = pos[0] - eye[0]; dy = pos[1] - eye[1]; dz = pos[2] - eye[2];
			d2 = dx * dx + dy * dy + dz * dz;
			if (d2 > WORLD_RT_EFFECTS_MAX_DIST_SQ)
				continue;
			def = particle_definition_get(p->definition_index);
			if (!def || def->bitmap.index == NONE)
				continue;
			bg = bitmap_group_get(def->bitmap.index);
			if (!bg || !VALID_INDEX(p->sequence_index, bg->sequences.count))
				continue;
			seq = TAG_BLOCK_GET_ELEMENT(&bg->sequences, p->sequence_index, struct bitmap_group_sequence);
			if (!VALID_INDEX(p->frame_index, seq->sprites.count))
				continue;
			spr = TAG_BLOCK_GET_ELEMENT(&seq->sprites, p->frame_index, struct bitmap_group_sprite);
			if (!VALID_INDEX(spr->bitmap_index, bg->bitmaps.count))
				continue;
			header = world_rt_fx_texture(def->bitmap.index, spr->bitmap_index);
			if (!header)
				continue;
			radius = particle_get_radius(idx);
			if (!(radius > 1.0e-4f))
				continue;
			fade = 1.0f;
			if (def->fade_in_time > 0.0f && p->age < def->fade_in_time)
				fade *= p->age / def->fade_in_time;
			rem = p->lifespan - p->age;
			if (def->fade_out_time > 0.0f && rem < def->fade_out_time)
				fade *= rem > 0.0f ? (rem / def->fade_out_time) : 0.0f;
			if (fade <= 0.01f)
				continue;
			col = world_rt_fx_argb(p->color.alpha * fade, p->color.red, p->color.green, p->color.blue);
			flags = world_rt_fx_shader_flags(&def->shader, 0);
			if (is_fp)
				flags |= XGPU_LT_EFFECT_FIRST_PERSON;
			world_rt_fx_sprite_quad(pos, dir, left, up, eye, def->sprite_orientation, radius, radius,
				p->rotation, TEST_FLAG(p->flags, _particle_datum_u_mirror_bit) != 0,
				TEST_FLAG(p->flags, _particle_datum_v_mirror_bit) != 0, spr, col, flags, header);
		}
	}

	/* 2. Active particle systems (explosions, fire, plasma, combat smoke, 360°). */
	if (particle_systems && particle_systems->valid && system_particles && system_particles->valid &&
		render_particle_systems_enabled)
	{
		for (idx = data_next_index(particle_systems, NONE);
			idx != NONE && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS;
			idx = data_next_index(particle_systems, idx))
		{
			struct particle_system_datum const *sys = particle_system_get(idx);
			struct particle_system_definition const *sdef;
			float sdx, sdy, sdz;
			long t_idx;

			if (!sys || sys->definition_index == NONE)
				continue;
			sdx = sys->position.x - eye[0];
			sdy = sys->position.y - eye[1];
			sdz = sys->position.z - eye[2];
			if (sdx * sdx + sdy * sdy + sdz * sdz > WORLD_RT_EFFECTS_MAX_DIST_SQ * 1.5f)
				continue;
			sdef = particle_system_definition_get(sys->definition_index);
			if (!sdef)
				continue;
			for (t_idx = 0; t_idx < sdef->types.count && t_idx < MAXIMUM_PARTICLE_SYSTEM_TYPES_PER_SYSTEM; t_idx++)
			{
				struct particle_system_type const *tdef = TAG_BLOCK_GET_ELEMENT(&sdef->types, t_idx,
					struct particle_system_type);
				long pidx = sys->types[t_idx].first_particle_index;

				while (pidx != NONE && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS)
				{
					struct ps_particle_datum const *pp = ps_particle_get(pidx);
					long next_p;

					if (!pp)
						break;
					next_p = pp->next_particle_index;
					if (pp->valid && VALID_INDEX(pp->state_index, tdef->particle_states.count))
					{
						struct particle_system_type_particle_state const *st = TAG_BLOCK_GET_ELEMENT(
							&tdef->particle_states, pp->state_index, struct particle_system_type_particle_state);
						float pos[3], dir[3], dx, dy, dz, rad;

						pos[0] = pp->position.x; pos[1] = pp->position.y; pos[2] = pp->position.z;
						dir[0] = pp->axis.i; dir[1] = pp->axis.j; dir[2] = pp->axis.k;
						dx = pos[0] - eye[0]; dy = pos[1] - eye[1]; dz = pos[2] - eye[2];
						if (isfinite(pos[0] + pos[1] + pos[2]) &&
							dx * dx + dy * dy + dz * dz <= WORLD_RT_EFFECTS_MAX_DIST_SQ &&
							st->bitmaps.index != NONE)
						{
							struct bitmap_group const *bg = bitmap_group_get(st->bitmaps.index);
							short seq_i = st->sequence_index;

							if (bg && VALID_INDEX(seq_i, bg->sequences.count))
							{
								struct bitmap_group_sequence const *seq = TAG_BLOCK_GET_ELEMENT(
									&bg->sequences, seq_i, struct bitmap_group_sequence);
								if (seq->sprites.count > 0)
								{
									short si = pp->sprite_index >= 0.0f ?
										(short)((long)pp->sprite_index % seq->sprites.count) : 0;
									struct bitmap_group_sprite const *spr;
									void const *header;

									if (si < 0)
										si += (short)seq->sprites.count;
									spr = TAG_BLOCK_GET_ELEMENT(&seq->sprites, si, struct bitmap_group_sprite);
									if (VALID_INDEX(spr->bitmap_index, bg->bitmaps.count))
									{
										header = world_rt_fx_texture(st->bitmaps.index, spr->bitmap_index);
										rad = 0.5f * pp->randomized_variables.scale * sys->scale;
										if (rad > 0.005f && rad < 25.0f && header)
										{
											real r = pp->randomized_variables.color.red * sys->color.red;
											real g = pp->randomized_variables.color.green * sys->color.green;
											real bl = pp->randomized_variables.color.blue * sys->color.blue;
											real a = pp->randomized_variables.color.alpha * sys->color.alpha;
											uint32_t col, flags;

											if (!st->shader.framebuffer_blend_function)
											{
												r *= sys->lighting.red;
												g *= sys->lighting.green;
												bl *= sys->lighting.blue;
											}
											col = world_rt_fx_argb(a, r, g, bl);
											flags = world_rt_fx_shader_flags(&st->shader,
												particle_system_sprites_lit(&st->shader) != 0);
											world_rt_fx_sprite_quad(pos, dir, left, up, eye, tdef->sprite_render_mode,
												rad, rad, pp->rotation, 0, 0, spr, col, flags, header);
										}
									}
								}
							}
						}
					}
					pidx = next_p;
				}
			}
		}
	}

	/* 3. Active contrails (rocket/grenade/plasma/Banshee ribbons, 360°). */
	if (contrail_data && contrail_data->valid && contrail_point_data && contrail_point_data->valid &&
		render_contrails_enabled)
	{
		for (idx = data_next_index(contrail_data, NONE);
			idx != NONE && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS;
			idx = data_next_index(contrail_data, idx))
		{
			struct contrail_datum const *ct = (struct contrail_datum const *)datum_get(contrail_data, idx);
			struct contrail_definition const *cdef;
			struct bitmap_group const *bg;
			struct shader_effect_definition const *sh;
			void const *header;
			real_rgb_color change_color;
			uint32_t flags;
			short bmp_idx;
			int inst;

			if (!ct || ct->definition_index == NONE)
				continue;
			cdef = contrail_definition_get(ct->definition_index);
			if (!cdef || cdef->bitmap.index == NONE || cdef->states.count <= 0)
				continue;
			bg = bitmap_group_get(cdef->bitmap.index);
			if (!bg || bg->bitmaps.count <= 0)
				continue;
			bmp_idx = 0;
			if (VALID_INDEX(ct->sequence_index, bg->sequences.count))
			{
				struct bitmap_group_sequence const *cseq = TAG_BLOCK_GET_ELEMENT(
					&bg->sequences, ct->sequence_index, struct bitmap_group_sequence);
				if (cseq->bitmap_count > 0)
				{
					short fi = ct->frame_index >= 0 ? (short)(ct->frame_index % cseq->bitmap_count) : 0;
					short cand = (short)(cseq->first_bitmap_index + fi);
					if (VALID_INDEX(cand, bg->bitmaps.count))
						bmp_idx = cand;
				}
			}
			header = world_rt_fx_texture(cdef->bitmap.index, bmp_idx);
			if (!header)
				continue;
			change_color.red = 1.0f;
			change_color.green = 1.0f;
			change_color.blue = 1.0f;
			if (ct->object_index != NONE)
			{
				struct object_datum const *cobj = object_try_and_get(ct->object_index);
				if (cobj && fp_unit != NONE && vol_object_attached_to_unit(ct->object_index, cobj, fp_unit))
					continue;
				if (cobj && cobj->definition_index != NONE)
				{
					struct object_definition const *codef = object_definition_get(cobj->definition_index);
					if (codef && VALID_INDEX(ct->attachment_index, codef->object.attachments.count))
					{
						struct object_attachment_definition const *att = TAG_BLOCK_GET_ELEMENT(
							&codef->object.attachments, ct->attachment_index, struct object_attachment_definition);
						short cc_idx = (short)(att->change_color_reference - 1);
						if (VALID_INDEX(cc_idx, NUMBER_OF_OBJECT_CHANGE_COLORS))
							change_color = cobj->object.outgoing_change_colors[cc_idx];
					}
				}
			}
			sh = (struct shader_effect_definition const *)&cdef->shader;
			flags = world_rt_fx_shader_flags(sh, 0) | XGPU_LT_EFFECT_AXIAL;
			for (inst = 0; inst < 4; inst++)
			{
				long pidx = ct->first_contrail_point_indices[inst];
				struct contrail_point_datum const *prev = NULL;
				float prev_w = 0.0f;
				uint32_t prev_col = 0u;
				int seg = 0;

				if (ct->contrail_point_counts[inst] < 2)
					continue;
				/* Skip contrail instances already emitted into LT2_BUFFER_VOL_EFFECTS */
				if (halo_world_rt_vol_contrail_replaced(idx, (short)inst))
					continue;
				while (pidx != NONE && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS)
				{
					struct contrail_point_datum const *pt = (struct contrail_point_datum const *)datum_get(
						contrail_point_data, pidx);
					struct contrail_point_state const *st;
					real cs, w;
					uint32_t col;

					if (!pt || !VALID_INDEX((long)pt->state_index, cdef->states.count))
						break;
					st = TAG_BLOCK_GET_ELEMENT(&cdef->states, pt->state_index, struct contrail_point_state);
					cs = (st->scale_flags & (1u << _contrail_state_color_bit)) ? pt->density : 1.0f;
					w = 0.5f * st->width * ((st->scale_flags & (1u << _contrail_state_width_bit)) ? pt->density : 1.0f);
					col = world_rt_fx_argb(
						(st->color_upper_bound.alpha - st->color_lower_bound.alpha) * cs + st->color_lower_bound.alpha,
						((st->color_upper_bound.red - st->color_lower_bound.red) * cs + st->color_lower_bound.red) * change_color.red,
						((st->color_upper_bound.green - st->color_lower_bound.green) * cs + st->color_lower_bound.green) * change_color.green,
						((st->color_upper_bound.blue - st->color_lower_bound.blue) * cs + st->color_lower_bound.blue) * change_color.blue);
					if (prev)
					{
						float mid[3], along[3], across[3], to_eye[3], dx, dy, dz, alen, crlen;
						float avg_w = 0.5f * (prev_w + w);

						mid[0] = 0.5f * (prev->position.x + pt->position.x);
						mid[1] = 0.5f * (prev->position.y + pt->position.y);
						mid[2] = 0.5f * (prev->position.z + pt->position.z);
						dx = mid[0] - eye[0]; dy = mid[1] - eye[1]; dz = mid[2] - eye[2];
						along[0] = 0.5f * (pt->position.x - prev->position.x);
						along[1] = 0.5f * (pt->position.y - prev->position.y);
						along[2] = 0.5f * (pt->position.z - prev->position.z);
						alen = sqrtf(along[0] * along[0] + along[1] * along[1] + along[2] * along[2]);
						if (isfinite(mid[0] + mid[1] + mid[2]) &&
							dx * dx + dy * dy + dz * dz > 0.35f * 0.35f &&
							dx * dx + dy * dy + dz * dz <= WORLD_RT_EFFECTS_MAX_DIST_SQ &&
							alen > 1.0e-4f && avg_w > 1.0e-4f && ((prev_col >> 24) || (col >> 24)))
						{
							struct xgpu_lt_effect q;
							to_eye[0] = -dx; to_eye[1] = -dy; to_eye[2] = -dz;
							across[0] = to_eye[1] * along[2] - to_eye[2] * along[1];
							across[1] = to_eye[2] * along[0] - to_eye[0] * along[2];
							across[2] = to_eye[0] * along[1] - to_eye[1] * along[0];
							crlen = sqrtf(across[0] * across[0] + across[1] * across[1] + across[2] * across[2]);
							if (crlen > 1.0e-5f)
							{
								across[0] = across[0] / crlen * avg_w;
								across[1] = across[1] / crlen * avg_w;
								across[2] = across[2] / crlen * avg_w;
							}
							else
							{
								float tmp[3];
								world_rt_fx_ortho_basis(along, across, tmp);
								across[0] *= avg_w; across[1] *= avg_w; across[2] *= avg_w;
							}
							memset(&q, 0, sizeof(q));
							memcpy(q.middle, mid, sizeof(mid));
							memcpy(q.along, along, sizeof(along));
							memcpy(q.across, across, sizeof(across));
							q.taper = (prev_w + w) > 1.0e-5f ? (w - prev_w) / (prev_w + w) : 0.0f;
							q.uv_middle = world_rt_fx_halves(0.5f, 0.5f);
							q.uv_along = world_rt_fx_halves(0.5f, 0.0f);
							q.uv_across = world_rt_fx_halves(0.0f, 0.5f);
							q.colour[0] = prev_col;
							q.colour[1] = col;
							q.flags = flags;
							world_rt_fx_push(header, &q);
						}
					}
					prev = pt;
					prev_w = w;
					prev_col = col;
					pidx = pt->next_contrail_point_index;
					if (++seg > 256)
						break;
				}
			}
		}
	}

	/* 4. Active light volumes (mgs2: Sentinel beam glow, plasma bolts, Needler, teleporters, 360°).
	 * Light volumes draw via 2D screen-projected rasterizer_widget_draw_sprite3d, so they never
	 * enter _shader_type_effect draw-capture; extracting them here makes them reflect cleanly. */
	if (fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS)
	{
		struct object_iterator obj_it;
		struct object_datum const *obj;

		object_iterator_new(&obj_it, 0xFFFFFFFFul, 0);
		while (fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS &&
			(obj = (struct object_datum const *)object_iterator_next(&obj_it)) != NULL)
		{
			struct object_definition const *odef;
			float odx, ody, odz;
			long w_idx;
			long replaced_lv_defs[8];
			int replaced_lv_count = 0;
			int replaced_lv_loaded = 0;

			if (obj->definition_index == NONE || obj->object.first_widget_index == NONE)
				continue;
			if (TEST_FLAG(obj->object.flags, _object_invisible_bit) || obj->object.node_matrices.size <= 0)
				continue;
			/* Never emit hidden 3P first-person biped or stuck-projectile light volumes */
			if (fp_unit != NONE && vol_object_attached_to_unit(obj_it.index, obj, fp_unit))
				continue;
			if (obj->object.parent_object_index != NONE)
			{
				long root_idx = object_get_ultimate_parent(obj_it.index);
				struct object_datum const *root_obj = root_idx != NONE ? object_try_and_get(root_idx) : NULL;

				if (!root_obj || TEST_FLAG(root_obj->object.flags, _object_invisible_bit))
					continue;
			}
			odx = obj->object.bounding_sphere_center.x - eye[0];
			ody = obj->object.bounding_sphere_center.y - eye[1];
			odz = obj->object.bounding_sphere_center.z - eye[2];
			if (!isfinite(odx + ody + odz) || odx * odx + ody * ody + odz * odz > WORLD_RT_EFFECTS_MAX_DIST_SQ * 1.5f)
				continue;
			odef = object_definition_get(obj->definition_index);
			if (!odef || odef->object.widgets.count <= 0)
				continue;
			for (w_idx = 0; w_idx < odef->object.widgets.count && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS; w_idx++)
			{
				struct object_definition_widget const *wref = TAG_BLOCK_GET_ELEMENT(
					&odef->object.widgets, w_idx, struct object_definition_widget);
				struct light_volume_definition const *lvdef;
				struct light_volume_frame const *lvframe;
				struct object_marker marker;
				struct bitmap_group const *bg;
				struct bitmap_group_sprite const *spr;
				void const *header;
				long bmp_group_idx;
				short bmp_idx;
				real brightness;
				int lv_count, emit_count, s;
				uint32_t lv_flags;

				if (wref->type.group_tag != 'mgs2' || wref->type.index == NONE)
					continue;
				/* Skip light volumes already emitted into LT2_BUFFER_VOL_EFFECTS */
				if (vol_effects_active_frame && widget_data && widget_data->valid &&
					obj->object.first_widget_index != NONE)
				{
					int lv_skip = 0, r_idx;

					if (!replaced_lv_loaded)
					{
						long wchk = obj->object.first_widget_index;

						replaced_lv_loaded = 1;
						while (wchk != NONE && replaced_lv_count < 8)
						{
							struct widget_datum const *wd = (struct widget_datum const *)datum_try_and_get(widget_data, wchk);
							if (!wd)
								break;
							if (wd->type == _widget_type_light_volume && wd->type_datum_index != NONE &&
								halo_world_rt_vol_light_volume_replaced(obj_it.index, wd->type_datum_index))
							{
								replaced_lv_defs[replaced_lv_count++] =
									light_volume_port_definition_index(wd->type_datum_index);
							}
							wchk = wd->next_widget_index;
						}
					}
					for (r_idx = 0; r_idx < replaced_lv_count; r_idx++)
					{
						if (replaced_lv_defs[r_idx] == wref->type.index)
						{
							lv_skip = 1;
							break;
						}
					}
					if (lv_skip)
						continue;
				}
				lvdef = light_volume_definition_get(wref->type.index);
				if (!lvdef || lvdef->count <= 0 || lvdef->frames.count <= 0)
					continue;
				brightness = lvdef->perpendicular_brightness_scale > lvdef->parallel_brightness_scale ?
					lvdef->perpendicular_brightness_scale : lvdef->parallel_brightness_scale;
				if (brightness > 1.0f)
					brightness = 1.0f;
				if (lvdef->brightness_scale_source >= 1 && lvdef->brightness_scale_source <= 4)
				{
					real ext = 1.0f;
					if (object_get_function_value(obj_it.index, (short)(lvdef->brightness_scale_source - 1), &ext))
						brightness *= ext;
				}
				if (!(brightness > 0.005f))
					continue;
				lvframe = TAG_BLOCK_GET_ELEMENT(&lvdef->frames, 0, struct light_volume_frame);
				if (!(lvframe->color_hither.alpha > 0.0f || lvframe->color_yon.alpha > 0.0f) ||
					!(lvframe->radius_hither > 0.0f || lvframe->radius_yon > 0.0f))
					continue;
				if (object_get_marker_by_name(obj_it.index, lvdef->attachment_marker, &marker, 1) <= 0)
					continue;
				bmp_group_idx = lvdef->map.index != NONE ? lvdef->map.index :
					(global_rasterizer_data ? global_rasterizer_data->glow.index : NONE);
				if (bmp_group_idx == NONE)
					continue;
				bg = bitmap_group_get(bmp_group_idx);
				if (!bg || bg->bitmaps.count <= 0)
					continue;
				spr = NULL;
				bmp_idx = 0;
				if (bg->type == 3)
				{
					if (VALID_INDEX(lvdef->sequence_index, bg->sequences.count))
					{
						struct bitmap_group_sequence const *seq = TAG_BLOCK_GET_ELEMENT(
							&bg->sequences, lvdef->sequence_index, struct bitmap_group_sequence);
						if (seq->sprites.count > 0)
						{
							spr = TAG_BLOCK_GET_ELEMENT(&seq->sprites, 0, struct bitmap_group_sprite);
							bmp_idx = spr->bitmap_index;
						}
					}
				}
				else if (VALID_INDEX(lvdef->sequence_index, bg->bitmaps.count))
				{
					bmp_idx = lvdef->sequence_index;
				}
				if (!VALID_INDEX(bmp_idx, bg->bitmaps.count))
					continue;
				header = world_rt_fx_texture(bmp_group_idx, bmp_idx);
				if (!header)
					continue;
				lv_count = (int)lvdef->count;
				emit_count = lv_count > 32 ? 32 : lv_count;
				lv_flags = (3u << XGPU_LT_EFFECT_BLEND_SHIFT) | XGPU_LT_EFFECT_CLAMP_U | XGPU_LT_EFFECT_CLAMP_V;
				for (s = 0; s < emit_count && fx_col.total < WORLD_RT_EFFECTS_MAX_QUADS; s++)
				{
					real frac = emit_count > 1 ? (real)s / (real)(emit_count - 1) : 0.0f;
					real offset_frac = world_rt_fx_pow1(frac, lvframe->offset_exponent);
					real rad_frac = world_rt_fx_pow1(offset_frac, lvframe->radius_exponent);
					real col_frac = world_rt_fx_pow1(offset_frac, lvframe->color_exponent);
					real bri_frac = world_rt_fx_pow1(offset_frac, lvframe->brightness_exponent);
					real rad = (1.0f - rad_frac) * lvframe->radius_hither + lvframe->radius_yon * rad_frac;
					real dist_along = offset_frac * lvframe->length + lvframe->offset_from_marker;
					real alpha;
					real_rgb_color rgb;
					float pos[3], dx, dy, dz;
					uint32_t col;

					if (!(rad > 1.0e-4f) || rad > 25.0f)
						continue;
					pos[0] = marker.matrix.position.x + marker.matrix.forward.i * dist_along;
					pos[1] = marker.matrix.position.y + marker.matrix.forward.j * dist_along;
					pos[2] = marker.matrix.position.z + marker.matrix.forward.k * dist_along;
					if (!isfinite(pos[0] + pos[1] + pos[2]))
						continue;
					dx = pos[0] - eye[0]; dy = pos[1] - eye[1]; dz = pos[2] - eye[2];
					if (dx * dx + dy * dy + dz * dz > WORLD_RT_EFFECTS_MAX_DIST_SQ)
						continue;
					if (obj->object.type == _object_type_projectile &&
						dx * dx + dy * dy + dz * dz <= 0.35f * 0.35f)
						continue;
					rgb_colors_interpolate(
						&rgb,
						(unsigned long)(lvdef->flags &
							(FLAG(_light_volume_color_interpolate_in_hsv_bit) |
							 FLAG(_light_volume_color_interpolate_along_farthest_hue_path_bit))),
						&lvframe->color_hither.rgb,
						&lvframe->color_yon.rgb,
						col_frac);
					alpha = ((1.0f - bri_frac) * lvframe->color_hither.alpha +
						lvframe->color_yon.alpha * bri_frac) * brightness;
					if (obj->object.type == _object_type_projectile)
						alpha *= vol_near_eye_fade(dx * dx + dy * dy + dz * dz);
					if (emit_count < lv_count)
						alpha *= (real)lv_count / (real)emit_count;
					if (alpha > 1.0f)
						alpha = 1.0f;
					if (!(alpha > 0.005f))
						continue;
					col = world_rt_fx_argb(alpha, rgb.red, rgb.green, rgb.blue);
					world_rt_fx_sprite_quad(pos, NULL, left, up, eye, _build_sprite_normal,
						rad, rad, 0.0f, 0, 0, spr, col, lv_flags, header);
				}
			}
		}
	}

	/* Flush each texture bucket as a self-contained pre-pass LT_EFFECTS record. */
	for (b = 0; b < fx_col.bucket_count; b++)
	{
		int n = 0, cur = fx_col.buckets[b].first;

		while (cur >= 0 && n < WORLD_RT_EFFECTS_MAX_QUADS)
		{
			fx_col.ordered[n++] = fx_col.quads[cur];
			cur = fx_col.next_idx[cur];
		}
		if (n > 0)
			halo_lt2_effects_direct_submit(fx_col.ordered, (unsigned long)n, eye, fx_col.buckets[b].header);
	}
	return fx_col.total;
}
