/*
WEATHER_PARTICLE_SYSTEMS.C

symbols in this file:
000924D0 0040:
	_weather_particle_system_get (0000)
00092510 0050:
	_weather_particle_system_get_type (0000)
00092560 0030:
	_weather_particle_systems_initialize (0000)
00092590 0070:
	_weather_particle_systems_initialize_for_new_map (0000)
00092600 0020:
	_weather_particle_systems_dispose_from_old_map (0000)
00092620 0020:
	_weather_particle_systems_dispose (0000)
00092640 0030:
	_weather_particle_system_type_delete_particle (0000)
00092670 00a0:
	_weather_particle_system_wrap_point (0000)
00092710 0160:
	_weather_particle_system_new (0000)
00092870 0110:
	_weather_particle_system_delete (0000)
00092980 02c0:
	_weather_particle_system_new_particle (0000)
00092C40 0040:
	_weather_particle_system_box_offset_from_point3d (0000)
00092C80 02b0:
	_weather_particle_update_physics (0000)
00092F30 0100:
	_weather_particle_system_build_clipping_planes (0000)
00093030 0040:
	_weather_particle_system_transform_clip_planes_to_box (0000)
00093070 00b0:
	_weather_polyhedra_find (0000)
00093120 0130:
	_weather_particle_system_update_particle_count (0000)
00093250 0240:
	_weather_particle_system_update (0000)
00093490 0690:
	_weather_particle_system_render (0000)
00093B20 00e0:
	_weather_particle_systems_render (0000)
0025AAFC 0004:
	_one_over_char_max (0000)
0025AB00 0032:
	??_C@_0DC@LLJNAPDG@c?3?2halo?2SOURCE?2effects?2weather_p@ (0000)
0025AB34 003d:
	??_C@_0DN@CIHCKGAO@type_index?$DO?$DN0?5?$CG?$CG?5type_index?$DMdefi@ (0000)
0025AB74 0033:
	??_C@_0DD@FLIDKJLH@couldn?8t?5allocate?5weather?5partic@ (0000)
0025ABA8 0012:
	??_C@_0BC@EPMBJEML@weather?5particles?$AA@ (0000)
0025ABBC 001f:
	??_C@_0BP@EMHAEIEA@system?9?$DOdefinition_index?$DN?$DNNONE?$AA@ (0000)
0025ABDC 0024:
	??_C@_0CE@MLAKBDEP@too?5many?5weather?5polyhedra?5visib@ (0000)
0025AC00 003b:
	??_C@_0DL@JLJDEDI@box_count?$DMMAXIMUM_NUMBER_OF_VISI@ (0000)
002DDDAE 0001:
	_weather (0000)
0043D590 0274:
	_weather_particle_system_globals (0000)
*/

/* ---------- headers */

#include "effects/weather_particle_systems.h"

#include <math.h>
#include <stdlib.h> /* port: (weather_particle_systems_port_state) */
#include <string.h> /* port: (weather_particle_systems_port_state) */

#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "camera/director.h" /* port: (weather_particle_systems_port_state) */
#include "cseries/errors.h"
#include "cutscene/cinematics.h" /* port: (weather_particle_systems_port_state) */
#include "effects/weather_particle_definitions.h"
#include "math/real_math.h"
#include "networking/network_connection.h"
#include "objects/objects.h"
#include "physics/point_physics.h"
#include "render/render.h"
#include "render/render_cameras_internal.h"
#include "render/render_sprite.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h" /* port: (weather_particle_systems_port_state) */
#include "shaders/shader_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_files.h" /* port: (weather_particle_systems_port_state) */
#include "tag_files/tag_groups.h"
#include "cache/cache_files.h" /* port: (weather_particle_systems_port_enumerate) */

/* ---------- constants */

enum
{
#ifdef HALO_PORT_MAXIMUM_WEATHER_PARTICLES
	/* port: raised from the Xbox's 512 (halo_port_capacity.h) */
	MAXIMUM_NUMBER_OF_WEATHER_PARTICLES = HALO_PORT_MAXIMUM_WEATHER_PARTICLES,
#else
	MAXIMUM_NUMBER_OF_WEATHER_PARTICLES = 512,
#endif
	MAXIMUM_NUMBER_OF_WEATHER_PARTICLE_TYPES = 8,
#ifdef HALO_PORT_MAXIMUM_VISIBLE_WEATHER_POLYHEDRA
	/* port: raised from the Xbox's 8 (halo_port_capacity.h) */
	MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_POLYHEDRA = HALO_PORT_MAXIMUM_VISIBLE_WEATHER_POLYHEDRA,
#else
	MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_POLYHEDRA = 8,
#endif
#ifdef HALO_PORT_MAXIMUM_VISIBLE_WEATHER_PARTICLE_BOXES
	/* port: raised from the Xbox's 26 (halo_port_capacity.h) */
	MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_PARTICLE_BOXES = HALO_PORT_MAXIMUM_VISIBLE_WEATHER_PARTICLE_BOXES,
#else
	MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_PARTICLE_BOXES = 26,
#endif
	NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES = 5,
};

enum
{
	_weather_particle_type_interpolate_colors_in_hsv_bit = 0,
	_weather_particle_type_along_long_hue_path_bit,
	_weather_particle_type_random_rotation_bit,
	NUMBER_OF_WEATHER_PARTICLE_TYPE_FLAGS,
};

enum
{
	_weather_particle_direction_from_velocity = 0,
	_weather_particle_direction_from_acceleration,
	NUMBER_OF_WEATHER_PARTICLE_DIRECTION_SOURCES,
};

enum
{
	_weather_particle_clipping_plane_left = 0,
	_weather_particle_clipping_plane_right,
	_weather_particle_clipping_plane_top,
	_weather_particle_clipping_plane_bottom,
	_weather_particle_clipping_plane_far,
};

/* ---------- macros */

/* ---------- structures */

/*
 * January's tag-definition consumer layout.  The 0x25C stride and every field
 * used below are independently corroborated by the HCEA symbols build.
 */
struct weather_particle_type_definition
{
	char name[32];
	unsigned long flags;
	real distance_fadein_start;
	real distance_fadein_end;
	real distance_fadeout_start;
	real distance_fadeout_end;
	real height_fadein_start;
	real height_fadein_end;
	real height_fadeout_start;
	real height_fadeout_end;
	long unused[24];
	real particle_count_lower_bound;
	real particle_count_upper_bound;
	struct tag_reference physics;
	long unused2[4];
	real acceleration_lower_bound;
	real acceleration_upper_bound;
	real acceleration_turning_rate;
	real acceleration_change_rate;
	long unused3[8];
	real radius_lower_bound;
	real radius_upper_bound;
	real animation_rate_lower_bound;
	real animation_rate_upper_bound;
	real rotation_rate_lower_bound;
	real rotation_rate_upper_bound;
	long unused4[8];
	real_argb_color color_lower_bound;
	real_argb_color color_upper_bound;
	real runtime_one_over_sprite_width;
	long unused5[15];
	struct tag_reference bitmap;
	short render_mode;
	short render_direction_source;
	struct shader_effect_definition shader;
};

typedef char weather_particle_type_definition_size_assert[
	sizeof(struct weather_particle_type_definition) == 0x25C ? 1 : -1];

struct weather_particle_type
{
	real density;
	real box_width;
	short particle_count;
	word pad0A;
	long first_particle_index;
};

struct weather_particle_system
{
	long definition_index;
	real time;
	real time_delta_sec;
	real scale;
	struct location location;
	short weather_palette_index;
	boolean under_water;
	byte pad1B;
	struct weather_particle_type types[MAXIMUM_NUMBER_OF_WEATHER_PARTICLE_TYPES];
};

struct weather_particle
{
	short identifier;
	word pad02;
	real_point3d position;
	real_vector3d velocity;
	real_vector3d acceleration;
	short sequence_index;
	word pad2A;
	real sprite_index;
	real rotation;
	real_argb_color color;
	real radius;
	real rotation_rate;
	real animation_rate;
	long next_particle_index;
};

struct weather_particle_system_globals
{
	short active_system_count;
	word pad02;
	struct weather_particle_system systems[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
};

typedef char weather_particle_type_size_assert[
	sizeof(struct weather_particle_type) == 0x10 ? 1 : -1];
typedef char weather_particle_system_size_assert[
	sizeof(struct weather_particle_system) == 0x9C ? 1 : -1];
typedef char weather_particle_size_assert[
	sizeof(struct weather_particle) == 0x54 ? 1 : -1];
typedef char weather_particle_system_globals_size_assert[
	sizeof(struct weather_particle_system_globals) == 0x274 ? 1 : -1];

/*
 * These three tag-block element layouts are private here because their owner
 * headers do not publish them yet.  Their names, sizes, and accessed offsets
 * are corroborated by HCEA and sibling January consumers.
 */
struct structure_weather_palette_entry
{
	char name[32];
	struct tag_reference particle_system;
	word pad30;
	short runtime_particle_system_global_function_index;
	char particle_system_global_function_name[32];
	long particle_system_unused[11];
	struct tag_reference wind;
	real_vector3d wind_direction;
	real wind_magnitude;
	word padA0;
	short wind_global_function_index;
	char wind_global_function_name[32];
	long wind_unused[11];
};

struct structure_weather_polyhedron
{
	real_point3d bounding_sphere_center;
	real bounding_sphere_radius;
	long unused;
	struct tag_block planes;
};

typedef char structure_weather_palette_entry_size_assert[
	sizeof(struct structure_weather_palette_entry) == 0xF0 ? 1 : -1];
typedef char structure_weather_polyhedron_size_assert[
	sizeof(struct structure_weather_polyhedron) == 0x20 ? 1 : -1];
/* ---------- prototypes */

static struct weather_particle_system *weather_particle_system_get(
	short local_player_index);
static struct weather_particle_type *weather_particle_system_get_type(
	struct weather_particle_system *system,
	short type_index);
static void weather_particle_system_type_delete_particle(
	struct weather_particle_type *type);
static short weather_particle_system_type_count(
	struct weather_particle_system_definition const *definition);
static void weather_particle_system_wrap_point(
	real box_width,
	real_point3d const *point,
	real_point3d *result);
static long weather_particle_system_new_particle(
	short local_player_index,
	short type_index);
static void weather_particle_system_box_offset_from_point3d(
	real box_width,
	real_point3d const *point,
	real_point3d *offset);
/* A frame was a tick on the Xbox; the native builds draw several frames per
tick (port/linux/game/render_interpolation.c). Weather particles turn their
acceleration and drift once an update: turn once per 30 Hz tick, and drift by
the frame's share of a tick. This is the ticks the current update crosses. */
static long weather_particle_update_ticks = 1;

static void weather_particle_update_physics(
	short local_player_index,
	short type_index,
	short particle_index);
static void weather_particle_system_build_clipping_planes(
	real_plane3d *planes,
	real far_clip_distance);
static void weather_particle_system_transform_clip_planes_to_box(
	real *plane_distances,
	real_plane3d const *planes,
	real_point3d const *box_position);
static short weather_polyhedra_find(
	short *polyhedron_indices,
	real maximum_distance);
static void weather_particle_system_update_particle_count(
	short local_player_index,
	short type_index,
	real scale);
static void weather_particle_system_update(
	short local_player_index);
static void weather_particle_system_render(
	short local_player_index);

/* ---------- globals */

real const one_over_char_max = 1.f/255.f;

boolean weather = TRUE;

static struct weather_particle_system_globals weather_particle_system_globals = { 0 };
struct data_array *weather_particle_data;

/* port: cached BSP baseline outdoor weather (for open doorways) */
static struct structure_bsp const *weather_rt_cached_bsp = NULL;
static short weather_rt_cached_palette = NONE;
static long weather_rt_cached_definition = NONE;
static unsigned int weather_rt_cached_kind = _weather_particle_port_none;

static int weather_rt_enabled(void);
static unsigned int weather_rt_classify_type(
	struct weather_particle_type_definition const *type_def,
	char const *system_name,
	char const *palette_name);

/* ---------- public code */

void weather_particle_systems_initialize(
	void)
{
	weather_particle_data = data_new("weather particles", MAXIMUM_NUMBER_OF_WEATHER_PARTICLES, sizeof(struct weather_particle));
	if (!weather_particle_data)
		error(_error_immediate, "couldn't allocate weather particle system globals.");

	return;
}

void weather_particle_systems_initialize_for_new_map(
	void)
{
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		match_assert("c:\\halo\\SOURCE\\effects\\weather_particle_systems.c", 91, local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
		weather_particle_system_globals.systems[local_player_index].definition_index = NONE;
	}

	weather_particle_system_globals.active_system_count = 0;
	data_make_valid(weather_particle_data);
	weather_rt_cached_bsp = NULL;
	weather_rt_cached_palette = NONE;
	weather_rt_cached_definition = NONE;
	weather_rt_cached_kind = _weather_particle_port_none;

	return;
}

void weather_particle_systems_dispose_from_old_map(
	void)
{
	weather_rt_cached_bsp = NULL;
	weather_rt_cached_palette = NONE;
	weather_rt_cached_definition = NONE;
	weather_rt_cached_kind = _weather_particle_port_none;
	if (weather_particle_data->valid)
		data_make_invalid(weather_particle_data);

	return;
}

void weather_particle_systems_dispose(
	void)
{
	if (weather_particle_data)
	{
		data_dispose(weather_particle_data);
		weather_particle_data = NULL;
	}

	return;
}

void weather_particle_system_new(
	short local_player_index,
	long definition_index,
	real scale)
{
	struct weather_particle_system *system = weather_particle_system_get(local_player_index);
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(definition_index);
	short type_index;

	match_assert("c:\\halo\\SOURCE\\effects\\weather_particle_systems.c", 177, system->definition_index==NONE);

	system->scale = scale;
	system->definition_index = definition_index;
	system->time = 0.f;
	system->time_delta_sec = 0.f;
	weather_particle_system_globals.active_system_count+= 1;

	for (type_index = 0; type_index<weather_particle_system_type_count(definition); type_index++)
	{
		struct weather_particle_type *type = weather_particle_system_get_type(system, type_index);
		struct weather_particle_type_definition *type_definition = TAG_BLOCK_GET_ELEMENT(
			&definition->particle_types,
			type_index,
			struct weather_particle_type_definition);

		type->first_particle_index = NONE;
		type->particle_count = 0;
		type->density = real_local_random_range(
			type_definition->particle_count_lower_bound,
			type_definition->particle_count_upper_bound);
		type->box_width = type_definition->distance_fadeout_end;
	}

	return;
}

static void weather_particle_system_build_clipping_planes(
	real_plane3d *planes,
	real far_clip_distance)
{
	real_plane3d *far_plane = &planes[_weather_particle_clipping_plane_far];
	real_point3d far_point;

	far_point.x = render.camera.forward.i*far_clip_distance + render.camera.position.x;
	far_point.y = render.camera.forward.j*far_clip_distance + render.camera.position.y;
	far_point.z = render.camera.forward.k*far_clip_distance + render.camera.position.z;
	far_plane->n = render.camera.forward;
	far_plane->d = far_plane->n.i*far_point.x + far_plane->n.j*far_point.y + far_plane->n.k*far_point.z;

	planes[_weather_particle_clipping_plane_left] = render.frustum.world_planes[0];
	planes[_weather_particle_clipping_plane_right] = render.frustum.world_planes[1];
	planes[_weather_particle_clipping_plane_top] = render.frustum.world_planes[2];
	planes[_weather_particle_clipping_plane_bottom] = render.frustum.world_planes[3];

	return;
}

static void weather_particle_system_transform_clip_planes_to_box(
	real *plane_distances,
	real_plane3d const *planes,
	real_point3d const *box_position)
{
	short plane_index;

	for (plane_index = 0; plane_index<NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES; plane_index++)
	{
		plane_distances[plane_index] =
			planes[plane_index].n.i*box_position->x +
			planes[plane_index].n.j*box_position->y +
			planes[plane_index].n.k*box_position->z;
	}

	return;
}

static short weather_polyhedra_find(
	short *polyhedron_indices,
	real maximum_distance)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	short polyhedron_count = 0;
	short polyhedron_index;

	for (polyhedron_index = 0; polyhedron_index<structure_bsp->weather_polyhedra.count; polyhedron_index++)
	{
		struct structure_weather_polyhedron *polyhedron = TAG_BLOCK_GET_ELEMENT(
			&structure_bsp->weather_polyhedra,
			polyhedron_index,
			struct structure_weather_polyhedron);

		if (distance_squared3d(&render.camera.position, &polyhedron->bounding_sphere_center)<
			(maximum_distance + polyhedron->bounding_sphere_radius)*(maximum_distance + polyhedron->bounding_sphere_radius))
		{
			if (polyhedron_count<MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_POLYHEDRA)
			{
				polyhedron_indices[polyhedron_count++] = polyhedron_index;
			}
			else
			{
				error(_error_silent, "too many weather polyhedra visible.");
			}
		}
	}

	return polyhedron_count;
}

static void weather_particle_system_update_particle_count(
	short local_player_index,
	short type_index,
	real scale)
{
	struct weather_particle_system *system = weather_particle_system_get(local_player_index);
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);
	struct weather_particle_type *type = weather_particle_system_get_type(system, type_index);
	long target_particle_count = (long)(type->density*type->box_width*type->box_width*type->box_width*scale/weather_particle_system_globals.active_system_count);

	target_particle_count = MAX(0, target_particle_count);

	while (type->particle_count<target_particle_count)
	{
		if (weather_particle_system_new_particle(local_player_index, type_index)==NONE)
		{
			break;
		}
	}

	while (type->particle_count>target_particle_count)
	{
		weather_particle_system_type_delete_particle(type);
	}

	return;
}

static void weather_particle_system_update(
	short local_player_index)
{
	struct weather_particle_system *system = weather_particle_system_get(local_player_index);
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);
	short type_index;

	system->time_delta_sec = render.time_delta_since_tick_sec;
	system->time+= system->time_delta_sec;
	{
		static real leftover_ticks[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];

		leftover_ticks[local_player_index]+= system->time_delta_sec*TICKS_PER_SECOND;
		weather_particle_update_ticks = (long)leftover_ticks[local_player_index];
		leftover_ticks[local_player_index]-= (real)weather_particle_update_ticks;
	}

	for (type_index = 0; type_index<weather_particle_system_type_count(definition); type_index++)
	{
		struct weather_particle_type *type = weather_particle_system_get_type(system, type_index);
		struct weather_particle_type_definition *type_definition = TAG_BLOCK_GET_ELEMENT(
			&definition->particle_types,
			type_index,
			struct weather_particle_type_definition);
		struct bitmap_group *bitmap_group = bitmap_group_get(type_definition->bitmap.index);
		struct weather_particle *particle;
		real height = render.camera.position.z;
		real scale = system->scale;
		long particle_index;

		scale*= PIN(
			(height - type_definition->height_fadein_start)/(type_definition->height_fadein_end - type_definition->height_fadein_start),
			0.f, 1.f);
		scale*= 1.f - PIN(
			(height - type_definition->height_fadeout_start)/(type_definition->height_fadeout_end - type_definition->height_fadeout_start),
			0.f, 1.f);
		weather_particle_system_update_particle_count(local_player_index, type_index, scale);

		for (particle_index = type->first_particle_index; particle_index!=NONE; particle_index = particle->next_particle_index)
		{
			particle = datum_get(weather_particle_data, particle_index);
			particle->sprite_index = (real)fmod(
				particle->sprite_index+= particle->animation_rate*system->time_delta_sec,
				TAG_BLOCK_GET_ELEMENT(&bitmap_group->sequences, particle->sequence_index, struct bitmap_group_sequence)->sprites.count);
			particle->rotation+= (particle_index&1 ? -1 : 1)*particle->rotation_rate*system->time_delta_sec;
			weather_particle_update_physics(local_player_index, type_index, particle_index);
		}
	}

	return;
}

static void weather_particle_system_render(
	short local_player_index)
{
	struct weather_particle_system *system = weather_particle_system_get(local_player_index);
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);
	struct structure_bsp *structure = global_structure_bsp_get();
	int suppress_rt = lt_lights_pass_on() && weather_rt_enabled();
	char const *sys_name = NULL;
	char const *pal_name = NULL;
	short type_index;

	if (suppress_rt)
	{
		sys_name = tag_get_name(system->definition_index);
		if (system->weather_palette_index != NONE && structure &&
			system->weather_palette_index < structure->weather_palette.count)
		{
			struct structure_weather_palette_entry const *entry = TAG_BLOCK_GET_ELEMENT(
				&structure->weather_palette,
				system->weather_palette_index,
				struct structure_weather_palette_entry);
			pal_name = entry->name;
		}
	}

	weather_particle_system_update(local_player_index);

	for (type_index = 0; type_index<weather_particle_system_type_count(definition); type_index++)
	{
		struct weather_particle_type *type = &system->types[type_index];
		struct weather_particle_type_definition *type_definition = TAG_BLOCK_GET_ELEMENT(
			&definition->particle_types,
			type_index,
			struct weather_particle_type_definition);

		/* port: suppress classic flat BMP sprites only for types handled by RT rain/snow */
		if (suppress_rt &&
			weather_rt_classify_type(type_definition, sys_name, pal_name) != _weather_particle_port_none)
		{
			continue;
		}

		if (type->particle_count)
		{
			real_plane3d clip_planes[NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES];
			real_point3d box_positions[MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_PARTICLE_BOXES];
			real clip_plane_d_transforms[MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_PARTICLE_BOXES][NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES];
			short weather_polyhedra_indices[MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_POLYHEDRA];
			short visible_polyhedron_count = weather_polyhedra_find(weather_polyhedra_indices, type->box_width);
			struct build_sprite_data sprite_data;
			struct weather_particle *particle;
			real box_offsets[3];
			real_rectangle3d bounds;
			short box_count;
			short i, j, k;
			long particle_index;

			weather_particle_system_build_clipping_planes(clip_planes, type->box_width);
			weather_particle_system_box_offset_from_point3d(type->box_width, &render.camera.position, &box_positions[0]);
			weather_particle_system_transform_clip_planes_to_box(clip_plane_d_transforms[0], clip_planes, &box_positions[0]);

			bounds.x0 = box_positions[0].x;
			bounds.x1 = box_positions[0].x + type->box_width;
			bounds.y0 = box_positions[0].y;
			bounds.y1 = box_positions[0].y + type->box_width;
			bounds.z0 = box_positions[0].z;
			bounds.z1 = box_positions[0].z + type->box_width;

			box_offsets[0] = -type->box_width;
			box_offsets[1] = 0.f;
			box_offsets[2] = type->box_width;

			box_count = 1;
			for (i = 0; i<3; i++)
			{
				for (j = 0; j<3; j++)
				{
					for (k = 0; k<3; k++)
					{
						if (i!=1 || j!=1 || k!=1)
						{
							real_rectangle3d box_bounds;

							box_bounds.x0 = bounds.x0 + box_offsets[i];
							box_bounds.x1 = bounds.x1 + box_offsets[i];
							box_bounds.y0 = bounds.y0 + box_offsets[j];
							box_bounds.y1 = bounds.y1 + box_offsets[j];
							box_bounds.z0 = bounds.z0 + box_offsets[k];
							box_bounds.z1 = bounds.z1 + box_offsets[k];

							/* port: and no more boxes than the arrays hold */
							if (box_count<MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_PARTICLE_BOXES &&
								render_frustum_cube_visible(&render.frustum, &box_bounds, TRUE))
							{
								match_assert("c:\\halo\\SOURCE\\effects\\weather_particle_systems.c", 673, box_count<MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_PARTICLE_BOXES);
								box_positions[box_count].x = box_bounds.x0;
								box_positions[box_count].y = box_bounds.y0;
								box_positions[box_count].z = box_bounds.z0;
								weather_particle_system_transform_clip_planes_to_box(clip_plane_d_transforms[box_count], clip_planes, &box_positions[box_count]);
								box_count++;
							}
						}
					}
				}
			}

			render_marks_next(RENDER_MARK_WEATHER, type_definition->bitmap.index); /* port: debug.render_marks */
			/* port: lit by the ray-traced lighting's light grid where it is
			drawn, as a particle that is not self-illuminated is (render_sprite.h's
			_build_sprites_lit_bit: rain and snow are no light of their own, and
			the classic look draws them in their tint alone, unlit; tagged
			whatever the setting, which the backend reads) */
			build_sprites_begin(&sprite_data, type->particle_count, type_definition->bitmap.index, &type_definition->shader,
				FLAG(_build_sprites_lit_bit));

			for (particle_index = type->first_particle_index; particle_index!=NONE; particle_index = particle->next_particle_index)
			{
				real plane_evaluations[NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES];
				short plane_index;
				short box_index;

				particle = datum_get(weather_particle_data, particle_index);

				for (plane_index = 0; plane_index<NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES; plane_index++)
				{
					plane_evaluations[plane_index] = plane3d_distance_to_point(&clip_planes[plane_index], &particle->position);
				}

				for (box_index = 0; box_index<box_count; box_index++)
				{
					boolean visible = TRUE;

					for (plane_index = 0; plane_index<NUMBER_OF_WEATHER_PARTICLE_CLIPPING_PLANES && visible; plane_index++)
					{
						visible = clip_plane_d_transforms[box_index][plane_index] + plane_evaluations[plane_index]<0.f;
					}

					if (visible)
					{
						break;
					}
				}

				if (box_index<box_count)
				{
					real far_clip_distance = MIN(type_definition->distance_fadeout_end, type->box_width);
					real_point3d position;
					real_vector3d camera_to_position;
					real depth;

					position.x = box_positions[box_index].x + particle->position.x;
					position.y = box_positions[box_index].y + particle->position.y;
					position.z = box_positions[box_index].z + particle->position.z;
					depth = dot_product3d(vector_from_points3d(&render.camera.position, &position, &camera_to_position), &render.camera.forward);

					if (depth>type_definition->distance_fadein_start && depth<far_clip_distance)
					{
						real fade_in = PIN(
							(depth - type_definition->distance_fadein_start)/(type_definition->distance_fadein_end - type_definition->distance_fadein_start),
							0.f, 1.f);
						real fade_out = 1.f - PIN(
							(depth - type_definition->distance_fadeout_start)/(far_clip_distance - type_definition->distance_fadeout_start),
							0.f, 1.f);
						short polyhedron_index;

						for (polyhedron_index = 0; polyhedron_index<visible_polyhedron_count; polyhedron_index++)
						{
							struct structure_weather_polyhedron *polyhedron = TAG_BLOCK_GET_ELEMENT(
								&structure->weather_polyhedra,
								weather_polyhedra_indices[polyhedron_index],
								struct structure_weather_polyhedron);
							short polyhedron_plane_index;

							for (polyhedron_plane_index = 0; polyhedron_plane_index<polyhedron->planes.count; polyhedron_plane_index++)
							{
								real_plane3d *plane = TAG_BLOCK_GET_ELEMENT(&polyhedron->planes, polyhedron_plane_index, real_plane3d);

								if (plane3d_distance_to_point(plane, &position)<0.f)
								{
									break;
								}
							}

							if (polyhedron_plane_index==polyhedron->planes.count)
							{
								break;
							}
						}

						if (polyhedron_index==visible_polyhedron_count)
						{
							real_vector3d const *direction = type_definition->render_direction_source==_weather_particle_direction_from_acceleration ?
								&particle->acceleration : &particle->velocity;

							if (type_definition->render_mode!=_build_sprite_normal && magnitude_squared3d(direction)==0.f)
							{
								direction = global_up3d;
							}

							build_sprite(
								&sprite_data,
								type_definition->render_mode,
								particle->sequence_index,
								(short)particle->sprite_index,
								&position,
								direction,
								particle->rotation,
								2.f*particle->radius*type_definition->runtime_one_over_sprite_width,
								&particle->color,
								fade_in*fade_out,
								0);
						}
					}
				}
			}

			build_sprites_end(&sprite_data);
		}
	}

	return;
}

void weather_particle_systems_render(
	void)
{
	if (render_particle_systems_enabled && weather)
	{
		if (render.local_player_index!=NONE)
		{
			struct weather_particle_system *system = weather_particle_system_get(render.local_player_index);
			long definition_index = NONE;

			system->location.cluster_index = render.cluster_index;
			system->location.leaf_index = render.leaf_index;
			system->under_water = scenario_location_underwater(&system->location, &render.camera.position, &system->weather_palette_index);
			if (system->weather_palette_index!=NONE)
			{
				struct structure_weather_palette_entry *weather_palette_entry = TAG_BLOCK_GET_ELEMENT(
					&global_structure_bsp_get()->weather_palette,
					system->weather_palette_index,
					struct structure_weather_palette_entry);

				definition_index = weather_palette_entry->particle_system.index;
			}

			if (system->definition_index!=definition_index)
			{
				if (system->definition_index!=NONE)
				{
					weather_particle_system_delete(render.local_player_index);
				}
				if (definition_index!=NONE)
				{
					weather_particle_system_new(render.local_player_index, definition_index, 1.f);
				}
			}

			if (system->definition_index!=NONE)
			{
				weather_particle_system_render(render.local_player_index);
			}
		}
	}

	return;
}

void weather_particle_system_delete(
	short local_player_index)
{
	struct weather_particle_system *system = weather_particle_system_get(local_player_index);
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);
	short type_index;

	for (type_index = 0; type_index<weather_particle_system_type_count(definition); type_index++)
	{
		struct weather_particle_type *type = weather_particle_system_get_type(system, type_index);

		while (type->first_particle_index!=NONE)
		{
			weather_particle_system_type_delete_particle(type);
		}
	}

	weather_particle_system_globals.active_system_count-= 1;
	system->definition_index = NONE;

	return;
}

/* ---------- private code */

static struct weather_particle_system *weather_particle_system_get(
	short local_player_index)
{
	match_assert("c:\\halo\\SOURCE\\effects\\weather_particle_systems.c", 91, local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);

	return &weather_particle_system_globals.systems[local_player_index];
}

static struct weather_particle_type *weather_particle_system_get_type(
	struct weather_particle_system *system,
	short type_index)
{
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);

	match_assert("c:\\halo\\SOURCE\\effects\\weather_particle_systems.c", 102, type_index>=0 && type_index<definition->particle_types.count);

	return &system->types[type_index];
}

/* port: no more particle types than a system holds (the map's count; retail
systems have up to 3). The rest are not made, and that is said once. */
static short weather_particle_system_type_count(
	struct weather_particle_system_definition const *definition)
{
	if (definition->particle_types.count > MAXIMUM_NUMBER_OF_WEATHER_PARTICLE_TYPES)
	{
		static boolean reported = FALSE;

		if (!reported)
		{
			reported = TRUE;
			error(
				_error_silent,
				"weather particle system has %d particle types (only %d are made)",
				definition->particle_types.count,
				MAXIMUM_NUMBER_OF_WEATHER_PARTICLE_TYPES);
		}

		return MAXIMUM_NUMBER_OF_WEATHER_PARTICLE_TYPES;
	}

	return (short)definition->particle_types.count;
}

static void weather_particle_system_type_delete_particle(
	struct weather_particle_type *type)
{
	struct weather_particle *particle = datum_get(weather_particle_data, type->first_particle_index);
	long next_particle_index = particle->next_particle_index;

	datum_delete(weather_particle_data, type->first_particle_index);
	type->particle_count-= 1;
	type->first_particle_index = next_particle_index;

	return;
}

static void weather_particle_system_wrap_point(
	real box_width,
	real_point3d const *point,
	real_point3d *result)
{
	real offset;

	offset = point->x<0.f ? box_width : 0.f;
	result->x = (real)fmod(point->x, box_width) + offset;
	offset = point->y<0.f ? box_width : 0.f;
	result->y = (real)fmod(point->y, box_width) + offset;
	offset = point->z<0.f ? box_width : 0.f;
	result->z = (real)fmod(point->z, box_width) + offset;

	return;
}

static long weather_particle_system_new_particle(
	short local_player_index,
	short type_index)
{
	long particle_index = datum_new(weather_particle_data);

	if (particle_index!=NONE)
	{
		struct weather_particle_system *system = weather_particle_system_get(local_player_index);
		struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);
		struct weather_particle_type *type = weather_particle_system_get_type(system, type_index);
		struct weather_particle_type_definition *type_definition = TAG_BLOCK_GET_ELEMENT(
			&definition->particle_types,
			type_index,
			struct weather_particle_type_definition);
		struct weather_particle *particle = datum_get(weather_particle_data, particle_index);
		struct bitmap_group *bitmap_group = bitmap_group_get(type_definition->bitmap.index);
		struct bitmap_group_sequence *sequence;
		real color_interpolation;

		particle->position.x = real_local_random_range(0.f, type->box_width);
		particle->position.y = real_local_random_range(0.f, type->box_width);
		particle->position.z = real_local_random_range(0.f, type->box_width);
		particle->velocity.i = particle->velocity.j = particle->velocity.k = 0.f;
		local_random_direction3d(&particle->acceleration);
		scale_vector3d(
			&particle->acceleration,
			real_local_random_range(type_definition->acceleration_lower_bound, type_definition->acceleration_upper_bound),
			&particle->acceleration);
		particle->radius = real_local_random_range(type_definition->radius_lower_bound, type_definition->radius_upper_bound);
		particle->animation_rate = real_local_random_range(type_definition->animation_rate_lower_bound, type_definition->animation_rate_upper_bound);
		particle->rotation_rate = real_local_random_range(type_definition->rotation_rate_lower_bound, type_definition->rotation_rate_upper_bound);
		if (TEST_FLAG(type_definition->flags, _weather_particle_type_random_rotation_bit))
		{
			particle->rotation = real_local_random_range(0.f, _pi*2.f);
		}
		else
		{
			particle->rotation = 0.f;
		}
		particle->sequence_index = local_random_range(0, bitmap_group->sequences.count);
		sequence = TAG_BLOCK_GET_ELEMENT(&bitmap_group->sequences, particle->sequence_index, struct bitmap_group_sequence);
		particle->sprite_index = real_local_random_range(0.f, (real)sequence->sprites.count);
		color_interpolation = real_local_random();
		rgb_colors_interpolate(
			&particle->color.rgb,
			type_definition->flags,
			&type_definition->color_lower_bound.rgb,
			&type_definition->color_upper_bound.rgb,
			color_interpolation);
		particle->color.alpha = real_local_random_range(type_definition->color_lower_bound.alpha, type_definition->color_upper_bound.alpha);

		particle->next_particle_index = type->first_particle_index;
		type->particle_count+= 1;
		type->first_particle_index = particle_index;
	}

	return particle_index;
}

static void weather_particle_system_box_offset_from_point3d(
	real box_width,
	real_point3d const *point,
	real_point3d *offset)
{
	weather_particle_system_wrap_point(box_width, point, offset);
	offset->x = point->x - offset->x;
	offset->y = point->y - offset->y;
	offset->z = point->z - offset->z;

	return;
}

static void weather_particle_update_physics(
	short local_player_index,
	short type_index,
	short particle_index)
{
	struct weather_particle_system *system = weather_particle_system_get(local_player_index);
	struct weather_particle_system_definition *definition = weather_particle_system_definition_get(system->definition_index);
	struct weather_particle_type *type = weather_particle_system_get_type(system, type_index);
	struct weather_particle_type_definition *type_definition = TAG_BLOCK_GET_ELEMENT(
		&definition->particle_types,
		type_index,
		struct weather_particle_type_definition);
	struct weather_particle *particle = datum_get(weather_particle_data, particle_index);
	unsigned long flags;
	real_vector3d random_direction;

	if ((type_definition->acceleration_lower_bound!=0.f || type_definition->acceleration_upper_bound!=0.f) &&
		weather_particle_update_ticks<=0)
	{
		point_from_line3d((real_point3d *)&particle->velocity, &particle->acceleration, system->time_delta_sec, (real_point3d *)&particle->velocity);
	}
	else
	if (type_definition->acceleration_lower_bound!=0.f || type_definition->acceleration_upper_bound!=0.f)
	{
		real magnitude = normalize3d(&particle->acceleration);
		real inverse_turning_rate = 1.f - type_definition->acceleration_turning_rate;

		magnitude+= real_local_random_range(-type_definition->acceleration_change_rate, type_definition->acceleration_change_rate);
		magnitude = PIN(magnitude, type_definition->acceleration_lower_bound, type_definition->acceleration_upper_bound);
		local_random_direction3d(&random_direction);
		particle->acceleration.i = random_direction.i*type_definition->acceleration_turning_rate + inverse_turning_rate*particle->acceleration.i;
		particle->acceleration.j = random_direction.j*type_definition->acceleration_turning_rate + inverse_turning_rate*particle->acceleration.j;
		particle->acceleration.k = random_direction.k*type_definition->acceleration_turning_rate + inverse_turning_rate*particle->acceleration.k;
		scale_vector3d(&particle->acceleration, magnitude, &particle->acceleration);
		point_from_line3d((real_point3d *)&particle->velocity, &particle->acceleration, system->time_delta_sec, (real_point3d *)&particle->velocity);
	}

	{
		unsigned long seed = particle_index;

		flags = system->under_water ?
			FLAG(_point_physics_ignore_position_bit)|FLAG(_point_physics_ignore_position_under_water_bit)|FLAG(_point_physics_force_no_collisions_bit) :
			FLAG(_point_physics_ignore_position_bit)|FLAG(_point_physics_force_no_collisions_bit);
		point_physics_update(
			flags,
			point_physics_definition_get(type_definition->physics.index),
			&system->location,
			system->weather_palette_index,
			&particle->position,
			&particle->velocity,
			NULL,
			NULL,
			NULL,
			particle->radius,
			system->time_delta_sec);
		point_from_line3d(&particle->position, seed_random_direction3d(&seed, &random_direction), 0.001f*system->time_delta_sec*TICKS_PER_SECOND, &particle->position);
	}
	weather_particle_system_wrap_point(type->box_width, &particle->position, &particle->position);

	return;
}

/* port: every weather particle type's bitmap and shader, to draw as
weather_particle_systems_render draws them: a map's first frame drawn
through every shader (port/linux/game/render_enumerate.c) */
void weather_particle_systems_port_enumerate(
	void (*draw)(long bitmap_group_index, struct shader_effect_definition const *shader))
{
	struct tag_iterator iterator;
	long tag_index;

	tag_iterator_new(&iterator, WEATHER_PARTICLE_SYSTEM_DEFINITION_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct weather_particle_system_definition *definition = weather_particle_system_definition_get(tag_index);
		long type_index;

		for (type_index = 0; type_index < definition->particle_types.count; type_index++)
		{
			struct weather_particle_type_definition *type = TAG_BLOCK_GET_ELEMENT(
				&definition->particle_types,
				type_index,
				struct weather_particle_type_definition);

			draw(type->bitmap.index, &type->shader);
		}
	}

	return;
}

/* port: (inhouse audio, survey #21: rain heard) the share of a weather
palette entry's particles that fall as streaks along their way (rain)
rather than as flakes facing the eye (snow), 0 to 1, by its types' most
particles; 0 for NONE or no particle system. Read only, so nothing seen or
simulated changes */
real weather_particle_system_port_streaks(
	short weather_palette_index)
{
	long definition_index;
	struct weather_particle_system_definition *definition;
	real streaks = 0.f, all = 0.f;
	long type_index;

	if (weather_palette_index == NONE)
	{
		return 0.f;
	}
	definition_index = TAG_BLOCK_GET_ELEMENT(
		&global_structure_bsp_get()->weather_palette,
		weather_palette_index,
		struct structure_weather_palette_entry)->particle_system.index;
	if (definition_index == NONE)
	{
		return 0.f;
	}
	definition = weather_particle_system_definition_get(definition_index);
	for (type_index = 0; type_index < definition->particle_types.count; type_index++)
	{
		struct weather_particle_type_definition *type = TAG_BLOCK_GET_ELEMENT(
			&definition->particle_types,
			type_index,
			struct weather_particle_type_definition);
		real count = type->particle_count_upper_bound > 0.f ? type->particle_count_upper_bound : 0.f;

		all += count;
		if (type->render_mode == _build_sprite_parallel)
		{
			streaks += count;
		}
	}

	return all > 0.f ? streaks / all : 0.f;
}

/* ---------- port: unified RT weather classification & state */

static int weather_rt_str_contains_ci(
	char const *haystack,
	char const *needle)
{
	size_t nlen;
	char const *p;

	if (!haystack || !needle || !*needle)
		return 0;
	nlen = strlen(needle);
	for (p = haystack; *p; p++)
	{
		size_t i;

		for (i = 0; i < nlen; i++)
		{
			unsigned char a = (unsigned char)p[i];
			unsigned char b = (unsigned char)needle[i];

			if (!a)
				return 0;
			if (a >= 'A' && a <= 'Z')
				a = (unsigned char)(a + ('a' - 'A'));
			if (b >= 'A' && b <= 'Z')
				b = (unsigned char)(b + ('a' - 'A'));
			if (a != b)
				break;
		}
		if (i == nlen)
			return 1;
	}
	return 0;
}

static int weather_rt_match_list(
	char const *text,
	char const *const *keywords,
	int count)
{
	int i;

	if (!text || !*text)
		return 0;
	for (i = 0; i < count; i++)
	{
		if (weather_rt_str_contains_ci(text, keywords[i]))
			return 1;
	}
	return 0;
}

static int weather_rt_enabled(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *env = getenv("HALO_RT_WEATHER");
		cached = (env && env[0] == '0') ? 0 : 1;
	}
	return cached;
}

static unsigned int weather_rt_force_kind(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *env = getenv("HALO_RT_WEATHER_FORCE");

		cached = _weather_particle_port_none;
		if (env && *env)
		{
			if (weather_rt_str_contains_ci(env, "rain"))
				cached = _weather_particle_port_rain;
			else if (weather_rt_str_contains_ci(env, "snow"))
				cached = _weather_particle_port_snow;
		}
	}
	return (unsigned int)cached;
}

/* 3-tier weather particle classifier:
   Tier 1: exclusions (ash, ember, spark, dust, sand, spore, pollen, leaf, bug, mist, bubble, underwater) -> none
   Tier 2: explicit rain/snow name match
   Tier 3: structural fallback (render_mode + gravity + air_friction / cool tint + radius) */
static unsigned int weather_rt_classify_type(
	struct weather_particle_type_definition const *type_def,
	char const *system_name,
	char const *palette_name)
{
	static char const *const exclusions[] = {
		"ash", "ember", "spark", "dust", "sand", "spore", "pollen",
		"leaf", "leaves", "bug", "firefly", "mist", "bubble", "underwater"
	};
	static char const *const snow_words[] = {
		"snow", "blizzard", "sleet", "flurr", "frost", "ice"
	};
	static char const *const rain_words[] = {
		"rain", "storm", "drizzle", "downpour", "shower"
	};
	int const excl_count = (int)(sizeof(exclusions) / sizeof(exclusions[0]));
	int const snow_count = (int)(sizeof(snow_words) / sizeof(snow_words[0]));
	int const rain_count = (int)(sizeof(rain_words) / sizeof(rain_words[0]));
	struct point_physics_definition const *physics = NULL;
	int has_gravity = 0;
	real air_friction = 0.f;

	if (!type_def)
		return _weather_particle_port_none;

	/* Tier 1: exclusions on particle type name take absolute priority */
	if (weather_rt_match_list(type_def->name, exclusions, excl_count))
		return _weather_particle_port_none;

	/* Tier 2a: direct particle type name match */
	if (weather_rt_match_list(type_def->name, snow_words, snow_count))
		return _weather_particle_port_snow;
	if (weather_rt_match_list(type_def->name, rain_words, rain_count))
		return _weather_particle_port_rain;

	/* Tier 1b / 2b: tag & palette name exclusions then match */
	if (weather_rt_match_list(system_name, exclusions, excl_count) ||
		weather_rt_match_list(palette_name, exclusions, excl_count))
		return _weather_particle_port_none;
	if (weather_rt_match_list(system_name, snow_words, snow_count) ||
		weather_rt_match_list(palette_name, snow_words, snow_count))
		return _weather_particle_port_snow;
	if (weather_rt_match_list(system_name, rain_words, rain_count) ||
		weather_rt_match_list(palette_name, rain_words, rain_count))
		return _weather_particle_port_rain;

	/* Tier 3: structural fallback */
	if (type_def->physics.index != NONE)
		physics = point_physics_definition_get(type_def->physics.index);
	if (physics)
	{
		has_gravity = !TEST_FLAG(physics->flags, _point_physics_no_gravity_bit);
		air_friction = physics->air_friction;
	}
	if (type_def->render_mode == _build_sprite_parallel && has_gravity && air_friction < 2.0f)
		return _weather_particle_port_rain;
	if (type_def->render_mode == _build_sprite_normal && has_gravity &&
		type_def->radius_upper_bound > 0.f && type_def->radius_upper_bound < 0.15f)
	{
		real r = 0.5f * (type_def->color_lower_bound.rgb.red + type_def->color_upper_bound.rgb.red);
		real g = 0.5f * (type_def->color_lower_bound.rgb.green + type_def->color_upper_bound.rgb.green);
		real b = 0.5f * (type_def->color_lower_bound.rgb.blue + type_def->color_upper_bound.rgb.blue);
		real min_c = MIN(r, MIN(g, b));

		if (min_c > 0.65f)
			return _weather_particle_port_snow;
	}
	return _weather_particle_port_none;
}

static unsigned int weather_rt_classify_definition(
	long definition_index,
	char const *palette_name,
	real *weight_out)
{
	struct weather_particle_system_definition *definition;
	char const *sys_name;
	real rain_weight = 0.f, snow_weight = 0.f;
	short type_index, count;

	if (weight_out)
		*weight_out = 0.f;
	if (definition_index == NONE)
		return _weather_particle_port_none;
	definition = weather_particle_system_definition_get(definition_index);
	if (!definition)
		return _weather_particle_port_none;
	sys_name = tag_get_name(definition_index);
	count = weather_particle_system_type_count(definition);
	for (type_index = 0; type_index < count; type_index++)
	{
		struct weather_particle_type_definition const *type_def = TAG_BLOCK_GET_ELEMENT(
			&definition->particle_types,
			type_index,
			struct weather_particle_type_definition);
		unsigned int k = weather_rt_classify_type(type_def, sys_name, palette_name);
		real w = type_def->particle_count_upper_bound > 0.f ? type_def->particle_count_upper_bound : 1.f;

		if (k == _weather_particle_port_rain)
			rain_weight += w;
		else if (k == _weather_particle_port_snow)
			snow_weight += w;
	}
	if (rain_weight > 0.f && rain_weight >= snow_weight)
	{
		if (weight_out)
			*weight_out = rain_weight;
		return _weather_particle_port_rain;
	}
	if (snow_weight > 0.f)
	{
		if (weight_out)
			*weight_out = snow_weight;
		return _weather_particle_port_snow;
	}
	return _weather_particle_port_none;
}

static void weather_rt_scan_bsp_baseline(
	struct structure_bsp const *bsp)
{
	short index;
	real best_weight = 0.f;

	weather_rt_cached_bsp = bsp;
	weather_rt_cached_palette = NONE;
	weather_rt_cached_definition = NONE;
	weather_rt_cached_kind = _weather_particle_port_none;
	if (!bsp || bsp->weather_palette.count <= 0)
		return;
	for (index = 0; index < bsp->weather_palette.count; index++)
	{
		struct structure_weather_palette_entry const *entry = TAG_BLOCK_GET_ELEMENT(
			&bsp->weather_palette,
			index,
			struct structure_weather_palette_entry);
		real weight = 0.f;
		unsigned int kind = weather_rt_classify_definition(entry->particle_system.index, entry->name, &weight);

		if (kind != _weather_particle_port_none && weight > best_weight)
		{
			best_weight = weight;
			weather_rt_cached_palette = index;
			weather_rt_cached_definition = entry->particle_system.index;
			weather_rt_cached_kind = kind;
		}
	}
}

static boolean weather_rt_camera_in_polyhedron(
	struct structure_bsp *bsp)
{
	short indices[MAXIMUM_NUMBER_OF_VISIBLE_WEATHER_POLYHEDRA];
	short count;
	short i;

	if (!bsp || bsp->weather_polyhedra.count <= 0)
		return FALSE;
	count = weather_polyhedra_find(indices, 0.25f);
	for (i = 0; i < count; i++)
	{
		struct structure_weather_polyhedron *polyhedron = TAG_BLOCK_GET_ELEMENT(
			&bsp->weather_polyhedra,
			indices[i],
			struct structure_weather_polyhedron);
		short plane_index;

		if (polyhedron->planes.count <= 0)
			continue;
		for (plane_index = 0; plane_index < polyhedron->planes.count; plane_index++)
		{
			real_plane3d *plane = TAG_BLOCK_GET_ELEMENT(
				&polyhedron->planes,
				plane_index,
				real_plane3d);

			if (plane3d_distance_to_point(plane, &render.camera.position) < 0.f)
				break;
		}
		if (plane_index == polyhedron->planes.count)
			return TRUE;
	}
	return FALSE;
}

static boolean weather_rt_pvs_has_exterior_weather(
	struct structure_bsp *bsp,
	short *palette_out,
	long *definition_out,
	unsigned int *kind_out)
{
	unsigned long *cluster_pvs;
	short cluster_index;
	boolean saw_sky_cluster = FALSE;
	boolean use_live_vis;

	if (!bsp || render.cluster_index == NONE ||
		render.cluster_index < 0 || render.cluster_index >= bsp->clusters.count ||
		bsp->cluster_data.size <= 0)
	{
		return FALSE;
	}
	cluster_pvs = structure_bsp_get_cluster_pvs(bsp, (short)render.cluster_index);
	if (!cluster_pvs)
		return FALSE;
	/* Prefer Halo's live frustum+portal-clipped visible_cluster_flags (populated by
	 * structure_visibility_compute() before world_rt_frame()) so indoor hallways turned away
	 * from outdoor canyons or behind closed blast doors skip all GPU weather passes cleanly. */
	use_live_vis = BIT_VECTOR_TEST_FLAG(render.visible_cluster_flags, render.cluster_index) ? TRUE : FALSE;

	for (cluster_index = 0; cluster_index < bsp->clusters.count; cluster_index++)
	{
		struct structure_cluster const *cluster;
		short pal;

		if (use_live_vis)
		{
			if (!BIT_VECTOR_TEST_FLAG(render.visible_cluster_flags, cluster_index))
				continue;
		}
		else if (!BIT_VECTOR_TEST_FLAG(cluster_pvs, cluster_index))
		{
			continue;
		}
		cluster = TAG_BLOCK_GET_ELEMENT(
			&bsp->clusters,
			cluster_index,
			struct structure_cluster);
		pal = cluster->weather_palette_index;
		if (pal != NONE && pal < bsp->weather_palette.count)
		{
			struct structure_weather_palette_entry const *entry = TAG_BLOCK_GET_ELEMENT(
				&bsp->weather_palette,
				pal,
				struct structure_weather_palette_entry);
			unsigned int k = weather_rt_classify_definition(entry->particle_system.index, entry->name, NULL);

			if (k != _weather_particle_port_none && entry->particle_system.index != NONE)
			{
				if (palette_out)
					*palette_out = pal;
				if (definition_out)
					*definition_out = entry->particle_system.index;
				if (kind_out)
					*kind_out = k;
				return TRUE;
			}
		}
		if (cluster->sky_index != NONE)
			saw_sky_cluster = TRUE;
	}

	if (saw_sky_cluster &&
		weather_rt_cached_kind != _weather_particle_port_none &&
		weather_rt_cached_definition != NONE)
	{
		if (palette_out)
			*palette_out = weather_rt_cached_palette;
		if (definition_out)
			*definition_out = weather_rt_cached_definition;
		if (kind_out)
			*kind_out = weather_rt_cached_kind;
		return TRUE;
	}
	return FALSE;
}

int weather_particle_systems_port_state(
	struct weather_particle_port_state *out)
{
	struct structure_bsp *bsp;
	unsigned int force_kind;
	unsigned int kind = _weather_particle_port_none;
	short palette_index = NONE;
	long definition_index = NONE;
	boolean under_water = FALSE;
	boolean camera_in_polyhedron = FALSE;
	boolean camera_cluster_has_weather = FALSE;
	boolean camera_cluster_indoors = FALSE;
	boolean bsp_has_weather = FALSE;
	int visor_active = 0;
	real wind_x = 0.f, wind_y = 0.f;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!lt_lights_pass_on() || !weather_rt_enabled())
		return 0;

	if (global_structure_bsp_index == NONE)
		return 0;
	bsp = global_structure_bsp_get();
	if (!bsp)
		return 0;
	if (bsp != weather_rt_cached_bsp)
		weather_rt_scan_bsp_baseline(bsp);
	bsp_has_weather = (weather_rt_cached_kind != _weather_particle_port_none &&
		weather_rt_cached_definition != NONE) ? TRUE : FALSE;

	/* Determine underwater + active cluster weather palette (read-only) */
	if (render.cluster_index != NONE)
	{
		struct location loc;

		loc.cluster_index = (short)render.cluster_index;
		loc.leaf_index = (short)render.leaf_index;
		under_water = scenario_location_underwater(&loc, &render.camera.position, &palette_index);
	}
	else if (render.local_player_index != NONE)
	{
		struct weather_particle_system *sys = weather_particle_system_get(render.local_player_index);

		palette_index = sys->weather_palette_index;
		under_water = sys->under_water;
	}
	camera_in_polyhedron = weather_rt_camera_in_polyhedron(bsp);

	/* First-person visor gate: 1st-person gameplay only (no 3P/vehicles, cinematics, UI map, or underwater) */
	if (!under_water &&
		(!cinematic_globals || !cinematic_in_progress()) &&
		global_scenario && global_scenario->type != _scenario_type_main_menu &&
		render.local_player_index != NONE &&
		director_get_perspective(render.local_player_index) == _director_perspective_first_person)
	{
		visor_active = 1;
	}

	force_kind = weather_rt_force_kind();
	if (force_kind != _weather_particle_port_none)
	{
		if (camera_in_polyhedron)
			visor_active = 0;
		out->kind = force_kind;
		out->precip_intensity = under_water ? 0.f : (force_kind == _weather_particle_port_rain ? 0.85f : 0.80f);
		out->surface_intensity = force_kind == _weather_particle_port_rain ? 0.85f : 0.80f;
		out->fall_speed = force_kind == _weather_particle_port_rain ? 16.0f : 2.5f;
		out->wind[0] = force_kind == _weather_particle_port_rain ? 1.8f : 1.6f;
		out->wind[1] = force_kind == _weather_particle_port_rain ? -0.8f : -0.7f;
		/* Encode indoor-camera hint in wind[2] (< -0.5 indoors, >= 0 outdoors) without changing C ABI */
		out->wind[2] = camera_in_polyhedron ? -1.0f : 1.0f;
		out->flake_size = force_kind == _weather_particle_port_rain ? 0.025f : 0.013f;
		if (force_kind == _weather_particle_port_rain)
		{
			out->tint[0] = 0.82f;
			out->tint[1] = 0.88f;
			out->tint[2] = 0.96f;
			out->ripple_rate = 1.1f;
		}
		else
		{
			out->tint[0] = 0.94f;
			out->tint[1] = 0.97f;
			out->tint[2] = 1.0f;
			out->ripple_rate = 0.f;
		}
		out->flags = visor_active ? _weather_particle_port_flag_visor : 0u;
		return 1;
	}

	if (!render_particle_systems_enabled || !weather)
		return 0;

	/* Check whether the camera's own cluster has an active rain/snow palette */
	if (palette_index != NONE && palette_index < bsp->weather_palette.count)
	{
		struct structure_weather_palette_entry const *entry = TAG_BLOCK_GET_ELEMENT(
			&bsp->weather_palette,
			palette_index,
			struct structure_weather_palette_entry);
		unsigned int k = weather_rt_classify_definition(entry->particle_system.index, entry->name, NULL);

		if (k != _weather_particle_port_none && entry->particle_system.index != NONE)
		{
			kind = k;
			definition_index = entry->particle_system.index;
			camera_cluster_has_weather = TRUE;
		}
	}

	/* Distinguish camera_cluster_indoors vs bsp_has_weather:
	 * If the camera's own cluster has no weather (palette_index == NONE) OR is inside a
	 * weather-blocking polyhedron, NEVER allow visor weather. Only allow exterior weather
	 * to remain active when looking out through open doorways/windows into a visible outdoor
	 * weather cluster (with strict GPU roof occlusion blocking everything indoors). */
	camera_cluster_indoors = (!camera_cluster_has_weather || camera_in_polyhedron) ? TRUE : FALSE;
	if (camera_cluster_indoors)
		visor_active = 0;

	if (!camera_cluster_has_weather)
	{
		short pvs_palette = NONE;
		long pvs_definition = NONE;
		unsigned int pvs_kind = _weather_particle_port_none;

		if (!bsp_has_weather)
			return 0;
		if (render.cluster_index != NONE)
		{
			if (!weather_rt_pvs_has_exterior_weather(bsp, &pvs_palette, &pvs_definition, &pvs_kind))
				return 0;
			kind = pvs_kind;
			palette_index = pvs_palette;
			definition_index = pvs_definition;
		}
		else
		{
			kind = weather_rt_cached_kind;
			palette_index = weather_rt_cached_palette;
			definition_index = weather_rt_cached_definition;
		}
	}
	if (kind == _weather_particle_port_none || definition_index == NONE)
		return 0;

	/* Fetch live wind from weather palette */
	if (palette_index != NONE)
	{
		real_vector3d current;

		scenario_get_current_from_weather_palette(&render.camera.position, &current, 0, palette_index);
		wind_x = current.i;
		wind_y = current.j;
	}

	/* Extract physical parameters from classified particle types */
	{
		struct weather_particle_system_definition *definition = weather_particle_system_definition_get(definition_index);
		char const *sys_name = tag_get_name(definition_index);
		char const *pal_name = NULL;
		real density_sum = 0.f, radius_sum = 0.f, weight_sum = 0.f;
		real tint_r = 0.f, tint_g = 0.f, tint_b = 0.f;
		real friction_sum = 0.f, friction_weight = 0.f;
		real intensity, speed, w_horiz;
		short type_index, count;

		if (palette_index != NONE && palette_index < bsp->weather_palette.count)
		{
			struct structure_weather_palette_entry const *entry = TAG_BLOCK_GET_ELEMENT(
				&bsp->weather_palette,
				palette_index,
				struct structure_weather_palette_entry);
			pal_name = entry->name;
		}
		count = definition ? weather_particle_system_type_count(definition) : 0;
		for (type_index = 0; type_index < count; type_index++)
		{
			struct weather_particle_type_definition const *type_def = TAG_BLOCK_GET_ELEMENT(
				&definition->particle_types,
				type_index,
				struct weather_particle_type_definition);
			real w, rad, cr, cg, cb;

			if (weather_rt_classify_type(type_def, sys_name, pal_name) != kind)
				continue;
			w = 0.5f * (type_def->particle_count_lower_bound + type_def->particle_count_upper_bound);
			if (w < 0.05f)
				w = 0.25f;
			density_sum += w;
			rad = 0.5f * (type_def->radius_lower_bound + type_def->radius_upper_bound);
			radius_sum += rad * w;
			cr = 0.5f * (type_def->color_lower_bound.rgb.red + type_def->color_upper_bound.rgb.red);
			cg = 0.5f * (type_def->color_lower_bound.rgb.green + type_def->color_upper_bound.rgb.green);
			cb = 0.5f * (type_def->color_lower_bound.rgb.blue + type_def->color_upper_bound.rgb.blue);
			tint_r += cr * w;
			tint_g += cg * w;
			tint_b += cb * w;
			weight_sum += w;
			if (type_def->physics.index != NONE)
			{
				struct point_physics_definition const *phys = point_physics_definition_get(type_def->physics.index);
				if (phys && phys->air_friction > 0.001f)
				{
					friction_sum += phys->air_friction * w;
					friction_weight += w;
				}
			}
		}

		intensity = kind == _weather_particle_port_rain ?
			PIN(0.45f + density_sum * 0.25f, 0.40f, 1.0f) :
			PIN(0.45f + density_sum * 0.20f, 0.40f, 1.0f);

		if (kind == _weather_particle_port_rain)
		{
			speed = friction_weight > 0.f ?
				PIN(16.0f / (0.6f + 0.4f * (friction_sum / friction_weight)), 12.0f, 22.0f) : 16.0f;
			out->flake_size = weight_sum > 0.f ? PIN(radius_sum / weight_sum, 0.015f, 0.045f) : 0.025f;
		}
		else
		{
			speed = friction_weight > 0.f ?
				PIN(3.2f / (0.6f + 0.35f * (friction_sum / friction_weight)), 1.6f, 3.8f) : 2.5f;
			out->flake_size = weight_sum > 0.f ?
				PIN((radius_sum / weight_sum) * 0.25f, 0.008f, 0.022f) : 0.013f;
		}

		/* Clamp horizontal wind speed to keep streaks/flakes natural; add subtle breeze if zero */
		w_horiz = (real)sqrt((double)(wind_x * wind_x + wind_y * wind_y));
		if (w_horiz < 0.15f)
		{
			wind_x = kind == _weather_particle_port_rain ? 1.2f : 1.0f;
			wind_y = -0.5f;
		}
		else
		{
			real max_w = kind == _weather_particle_port_rain ? 7.5f : 5.5f;
			if (w_horiz > max_w)
			{
				real s = max_w / w_horiz;
				wind_x *= s;
				wind_y *= s;
			}
		}

		if (weight_sum > 0.f)
		{
			real r = PIN(tint_r / weight_sum, 0.55f, 1.0f);
			real g = PIN(tint_g / weight_sum, 0.55f, 1.0f);
			real b = PIN(tint_b / weight_sum, 0.55f, 1.0f);
			/* sRGB tag tint -> linear */
			out->tint[0] = (real)pow((double)r, 2.2);
			out->tint[1] = (real)pow((double)g, 2.2);
			out->tint[2] = (real)pow((double)b, 2.2);
		}
		else
		{
			out->tint[0] = kind == _weather_particle_port_rain ? 0.82f : 0.94f;
			out->tint[1] = kind == _weather_particle_port_rain ? 0.88f : 0.97f;
			out->tint[2] = kind == _weather_particle_port_rain ? 0.96f : 1.0f;
		}

		out->kind = kind;
		out->precip_intensity = under_water ? 0.f : intensity;
		out->surface_intensity = intensity;
		out->fall_speed = speed;
		out->wind[0] = wind_x;
		out->wind[1] = wind_y;
		/* Encode indoor-camera hint in wind[2] (< -0.5 indoors, >= 0 outdoors) without changing C ABI */
		out->wind[2] = camera_cluster_indoors ? -1.0f : 1.0f;
		out->ripple_rate = kind == _weather_particle_port_rain ? (0.65f + 0.75f * intensity) : 0.f;
		out->flags = visor_active ? _weather_particle_port_flag_visor : 0u;
	}
	return 1;
}
