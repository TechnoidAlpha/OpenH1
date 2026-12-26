/*
LT_LIGHTS.C

The one light-transport pass's light list (lt_lights.h; ~/dev/rt2-realtime-
design.md, W4 and contract C4). Each frame, from dynamic_lights.c's
dynamic_lights_submit (after lights_preprocess_scene: the rasterizer's
lights as drawn, the enhanced lights' copies and own lights, and each one's
key), one record a light, then one a sun, to the backend (xgpu_stream.h's
LT_LIGHTS). Render-only and read only: nothing the simulation reads.

Each record (the reading of the lights follows rt_lights_materials.c's, the
truth export's lights.json, so the two agree at a tick):
- id: dynamic_lights.c's key, stable from frame to frame: a game light's is
  its light datum's handle (index and salt), a copy's its handle and its
  number among that light's copies, an own light's light_sources.c's key; a
  sun's its sky and index.
- kind: a spot where the tag has a cone (runtime falloff cosine not -1) or an
  own light has one, a panel (light_sources.c's displays), a sun; else a point.
- position, forward and up as drawn (rasterizer_lights.lights[]); a gel's
  frame turned by its functions (rasterizer_environment_port_gel, as the gel
  pass and the enhanced flashlight have it); left = forward x up.
- emitter: the middle of what emits, the position but for a first-person
  flashlight, whose gel is projected from behind the eye
  (first_person_weapon_center_flashlight) and whose lamp is its helmet light
  (first_person_weapon_flashlight_lamp): E1's disk, its shadows' origin.
- emitter_radius: what is seen to glow there (lt_lights_inputs.h's
  visible_radius): a projectile's light its projectile's bounding sphere,
  an effect's light the spread of its effect's glowing particles and
  particle systems about it (lt_gather_visible), a sphere's; a panel's
  from its area (light_sources.c: radius squared in its cone offset);
  nothing seen, a point (0).
- power: the light's flux from the game's own light (lt_lights_build.c's
  derivation): the color as the enhanced lights draw it, taken to linear
  (^2.2), times r^2 J, J the game's distance attenuation's energy over the
  reach, a spot's times its cone's ratio; a panel's its radiance, a
  fixture's its tag's radiosity intensity. The gel is the angular profile
  alone (pow(color * gel, 2.2) = pow(color, 2.2) x pow(gel, 2.2)).
- range: the reach as drawn (the tag's radius by its modifier), the range
  window's radius; cone_inner and cone_outer: the tag's runtime falloff and
  cutoff cosines (an own light's from its cone's scale and offset); -1 none.
- gel_slot: the flashlight's slot in the backend's flashlight table (the
  order dynamic_lights.c's dynamic_lights_flashlights gives them); gel_tag
  its bitmap. A gel light that is not the flashlight (a lamp, an alarm's
  turning beams) has its gel's cube map's texture slot among the ray-traced
  scene's plus XGPU_LT_GEL_TEXTURE (world_rt.c's world_rt_gel_slot): the
  pass projects that cube map in the light's gel frame as the game's gel
  pass does.
- suns: the sky the most BSP clusters name (lights.json's "sky"), each of its
  lights: forward toward it (vector3d_from_euler_angles2d, as render_sky.c
  aims its lens flare), its angular diameter, power color x the tag's power
  x LT_TOOL_K (the radiosity tool's irradiance in the pass's unit,
  lt_light_colour.h), flagged LIGHTMAP_DIRECT.

HALO_LT_LIGHTS: 1 builds and sends the list each frame, 0 never; unset, it
is sent with the ray-traced lighting on (lt_lights_pass_on).
HALO_LT_LIGHTS_DUMP=<folder> also writes each frame's list as one JSON line
of <folder>/lt_lights.jsonl (its frame, tick, window and records), to check
against the truth export's lights.json at the same tick.
*/

#include "cseries.h"
#include "real_math.h"
#include "memory/data.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "game/game.h"
#include "render/render.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_lights.h"
#include "rasterizer/rasterizer_environment.h"
#include "interface/first_person_weapons.h"
#include "scenario/scenario.h"
#include "devices/device_light_fixtures.h"
#include "scenario/scenario_definitions.h"
#include "structures/structures.h"
#include "structures/structure_bsp_definitions.h"
#include "models/model_definitions.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "shaders/shaders.h"
#include "shaders/shader_definitions.h"
#include "tag_files/tag_groups.h"
#include "tag_files/tag_files.h"

#include "physics/collisions.h"
#include "effects/particles.h"
#include "effects/particle_systems.h"
#include "effects/particle_system_definitions.h"
#include "effects/contrails.h"
#include "effects/contrail_definitions.h"
#include "bitmaps/bitmaps.h"
#include "bitmaps/bitmap_group.h"
#include "halo_port_capacity.h"
#include "halo_dynamic_lights.h"
#include "lt_lights.h"
#include "lt_lights_inputs.h"
#include "lt_sky_fill.h"
#include "lt_sun_k.h"
#include "world_rt.h"
#include "world_proxies.h"
#include "lt_light_colour.h"
#include "network_time_of_day.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>
#include "profile_sections.h"

/* (cache_files.c) */
boolean tag_index_is_group(long tag_index, long group_tag);

/* (the C library's own fopen: the dump's folder is a whole host path, not
an Xbox path for port/linux/include/stdio.h to translate) */
#undef fopen

void platform_log(const char *format, ...);
/* (port/linux/src/xgpu_stream_encode.c: count records, xgpu_stream.h's
layout, for window) */
void xgpu_backend_lt_lights(const void *lights, int count, int window, unsigned int frame);
/* (the same: the frame's inputs, bytes of them, xgpu_stream.h's LT_INPUTS) */
void xgpu_backend_lt_inputs(const void *inputs, unsigned int bytes, int window, unsigned int frame);
/* (the same: whether the level's first tick has run, xgpu_stream.h's
LT_LEVEL_STARTED) */
void xgpu_backend_lt_level_started(int started);
/* (lt_emitters.c) */
int lt_emitters_pending_count(void);
/* (object_lights.c) */
extern struct data_array *light_data;

/* (the lights' power, the suns' and the sky's: lt_lights_build.c, where the list is built from what this
file gathers) */
/* the sky tag's outdoor ambient radiosity colour and power, a sky light's
flags (bit 0: it lights exterior clusters) */
#define LT_SKY_OUTDOOR_AMBIENT_COLOR_OFFSET 0x48
#define LT_SKY_OUTDOOR_AMBIENT_POWER_OFFSET 0x54
#define LT_SKY_LIGHT_AFFECTS_EXTERIORS_BIT 0
/* (rt_lights_materials.c's rtlm_light_definition: the light tag, as far as
its gel) */
struct lt_light_definition
{
	unsigned long flags;
	real radius;
	real radius_modifier_lower_bound;
	real radius_modifier_upper_bound;
	real falloff_angle;
	real cutoff_angle;
	real lens_flare_radius;
	real runtime_cosine_falloff_angle;
	real runtime_cosine_cutoff_angle;
	real specular_radius_multiplier;
	real runtime_sine_cutoff_angle;
	byte reserved2C[0x8];
	unsigned long color_interpolation_flags;
	real_argb_color color_lower_bound;
	real_argb_color color_upper_bound;
	byte reserved58[0xC];
	struct tag_reference gel_map;
	byte reserved74[0x38];
	struct tag_reference lens_flare;
};
typedef char lt_light_definition_gel_assert[offsetof(struct lt_light_definition, gel_map) == 0x64 ? 1 : -1];
typedef char lt_light_definition_flare_assert[offsetof(struct lt_light_definition, lens_flare) == 0xAC ? 1 : -1];
#define LT_LIGHT_TAG 0x6C696768 /* 'ligh' */
enum
{
	_lt_definition_no_specular_bit = 1,
	_lt_definition_dont_light_own_object_bit = 2,
};

/* (object_lights.c's light_datum, as far as its flags) */
struct lt_light_datum
{
	struct datum_header header;
	word flags;
};
#define LT_LIGHT_DATUM_FIRST_PERSON_BIT 3

/* (rt_lights_materials.c's rtlm_sky and rtlm_sky_light: the sky tag's lights) */
struct lt_sky_light
{
	struct tag_reference lens_flare;
	char lens_flare_marker_name[32];
	byte unused30[0x4C - 0x30];
	unsigned long flags;
	real_rgb_color color;
	real power;
	real test_distance;
	byte unused64[4];
	real_euler_angles2d direction;
	real diameter;
};
typedef char lt_sky_light_size_assert[sizeof(struct lt_sky_light) == 0x74 ? 1 : -1];
#define LT_SKY_LIGHTS_OFFSET 0xC4

static struct
{
	int wanted;
	char dump_path[1024];
	FILE *dump;
	unsigned int frame;
	/* the frame's list (lights_room of room: it grows to the frame's
	count, lt_records_room) */
	struct xgpu_stream_lt_light *lights;
	int lights_room;
	/* the frame's inputs (lt_lights_inputs.h): the header, its lights, its
	lamps, one record (inputs_room bytes of room: it grows with the
	frame's lights) */
	struct lt_inputs *inputs;
	size_t inputs_room;
	/* the lamps' room in the inputs (it doubles to the frame's lamps) */
	long lamps_room;
	/* the sky lights.json names (the most clusters'), for the BSP it was found for */
	void const *sky_bsp;
	short sky_index;
	/* whether that BSP is lit live (lt_lights_real_sky): -1 not known */
	void const *real_bsp;
	int live;
	struct lt_falloff_cache falloff_cache;
} lt = { -1 };

/* room for count records in the frame's list (lt.lights: it doubles, its
records kept): the list, NULL where memory is out */
static struct xgpu_stream_lt_light *lt_records_room(int count)
{
	if (count > lt.lights_room)
	{
		int room = lt.lights_room ? lt.lights_room : 1024;
		struct xgpu_stream_lt_light *grown;

		while (room < count)
			room *= 2;
		grown = realloc(lt.lights, (size_t)room * sizeof(*grown));
		if (!grown)
			return NULL;
		lt.lights = grown;
		lt.lights_room = room;
	}
	return lt.lights;
}

/* bytes of room for the frame's inputs (lt.inputs: what it holds kept):
FALSE where memory is out */
static boolean lt_inputs_room(size_t bytes)
{
	struct lt_inputs *grown;

	if (bytes <= lt.inputs_room)
		return TRUE;
	grown = realloc(lt.inputs, bytes);
	if (!grown)
		return FALSE;
	lt.inputs = grown;
	lt.inputs_room = bytes;
	return TRUE;
}

/* an array of count elements of size bytes at *array (*room of them: it
doubles): FALSE where memory is out */
static boolean lt_array_room(void *array, long *room, long count, size_t size)
{
	void **at = (void **)array;
	long grown_room = *room ? *room : 256;
	void *grown;

	if (count <= *room)
		return TRUE;
	while (grown_room < count)
		grown_room *= 2;
	grown = realloc(*at, (size_t)grown_room * size);
	if (!grown)
		return FALSE;
	*at = grown;
	*room = grown_room;
	return TRUE;
}

/* the effects' lights and particles (lt_lights.h's lt_lights_effect_*):
by absolute index, the datum's handle and its effect's (render-only) */
static struct
{
	long making;
	long lights[HALO_PORT_MAXIMUM_LIGHTS_PER_MAP][2];
	long particles[HALO_PORT_MAXIMUM_PARTICLES][2];
	long systems[HALO_PORT_MAXIMUM_PARTICLE_SYSTEMS][2];
	/* (each effect as it made its parts: its handle, its tag, where it was,
	whether it plays once; kept after it is gone, as an explosion's effect
	ends in the tick it made its parts and they glow on) */
	struct
	{
		long handle, definition;
		real_point3d place;
		boolean one_time;
	} made[HALO_PORT_MAXIMUM_EFFECTS];
} lt_effects = { NONE };

/* (effects.c) */
boolean effects_port_get(long effect_index, long *definition_index, real_point3d *position, boolean *one_time);
boolean effects_port_one_time(long effect_index);

static void lt_effect_made(long effect_index)
{
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(effect_index);
	long definition;
	real_point3d place;
	boolean one_time;

	if (effect_index == NONE || absolute >= HALO_PORT_MAXIMUM_EFFECTS ||
		lt_effects.made[absolute].handle == effect_index ||
		!effects_port_get(effect_index, &definition, &place, &one_time))
		return;
	lt_effects.made[absolute].handle = effect_index;
	lt_effects.made[absolute].definition = definition;
	lt_effects.made[absolute].place = place;
	lt_effects.made[absolute].one_time = one_time;
}

long lt_lights_effect_making(long effect_index)
{
	long before = lt_effects.making;

	lt_effects.making = effect_index;
	return before;
}

void lt_lights_effect_light(long light_index)
{
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(light_index);

	if (light_index == NONE || absolute >= HALO_PORT_MAXIMUM_LIGHTS_PER_MAP)
		return;
	lt_effects.lights[absolute][0] = light_index;
	lt_effects.lights[absolute][1] = lt_effects.making;
}

void lt_lights_effect_particle(long particle_index)
{
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(particle_index);

	if (particle_index == NONE || absolute >= HALO_PORT_MAXIMUM_PARTICLES)
		return;
	lt_effects.particles[absolute][0] = particle_index;
	lt_effects.particles[absolute][1] = lt_effects.making;
	lt_effect_made(lt_effects.making);
}

void lt_lights_effect_particle_system(long system_index)
{
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(system_index);

	if (system_index == NONE || absolute >= HALO_PORT_MAXIMUM_PARTICLE_SYSTEMS)
		return;
	lt_effects.systems[absolute][0] = system_index;
	lt_effects.systems[absolute][1] = lt_effects.making;
	lt_effect_made(lt_effects.making);
}

/* the effect a particle system was made by (lt_lights_effect_particle_system), NONE none */
static long lt_system_effect(long system_index)
{
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(system_index);

	if (absolute >= HALO_PORT_MAXIMUM_PARTICLE_SYSTEMS || lt_effects.systems[absolute][0] != system_index)
		return NONE;
	return lt_effects.systems[absolute][1];
}

/* the effect a light of the frame belongs to (its key): a game light's
the one whose light part made it (a copy's, its game light's), an own
light of an effect's (light_sources.c's kind 1) that effect; NONE none */
static long lt_light_effect(unsigned long long key)
{
	unsigned int source = (unsigned int)(key >> 56);
	long handle = (long)(unsigned long)(key & 0xffffffffull), absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(handle);

	if (source == XGPU_LT_LIGHT_SOURCE_OWN_FIRST)
		return handle;
	if ((source == XGPU_LT_LIGHT_SOURCE_GAME || source == XGPU_LT_LIGHT_SOURCE_COPY) &&
		absolute < HALO_PORT_MAXIMUM_LIGHTS_PER_MAP && lt_effects.lights[absolute][0] == handle)
		return lt_effects.lights[absolute][1];
	return NONE;
}

/* one draw of a system's particle: its state's sprite, its scale, colour
(as drawn, 0 to 1) and weight, at position */
struct lt_system_draw
{
	struct particle_system_type_particle_state const *state;
	short sprite_index;
	real scale, weight;
	real_argb_color colour;
	real_point3d const *position;
};

/* Whether an effect's game light datum is still bright enough to carry the
effect's illumination on its own. Once an explosion's light datum fades low,
let its glowing fireball/spark particle lamps and effect glow emit RT light
smoothly instead of staying suppressed. */
static boolean lt_light_suppresses_particles(struct lt_input_light const *light)
{
	return light->radius > 0.5f && lt_light_luminance(light->color) > 0.20f;
}

/* whether a frame's light (of lights, count) is an effect's light part's */
static boolean lt_effect_lit(long effect, struct lt_input_light const *lights, long count)
{
	long index;

	for (index = 0; effect != NONE && index < count; index++)
	{
		if (lt_light_effect(((unsigned long long)lights[index].key[1] << 32) | lights[index].key[0]) == effect &&
			lt_light_suppresses_particles(&lights[index]))
			return TRUE;
	}
	return FALSE;
}

static int lt_particle_glow(struct particle_definition const *definition);
static long lt_particle_effect(long particle_index);
static boolean lt_particle_light(long particle_index, real_point3d *position, real *radius, float radiance[3]);
static int lt_system_particle_draws(struct particle_system_type const *type_definition, struct particle_type const *type,
	struct ps_particle_datum const *particle, struct lt_system_draw draws[2]);
static boolean lt_system_glow(struct lt_system_draw const *draw, float radiance[3], real *half_width,
	real *half_height);

/* an emitter's glowing part at point (radius r, its light's luminance by
its area: its power, w) in a light's sums about middle */
static void lt_visible_add(double sums[2], float const middle[3], real_point3d const *point, real r, float radiance[3])
{
	double w = (double)r * r * lt_light_luminance(radiance), dx = point->x - middle[0], dy = point->y - middle[1],
		dz = point->z - middle[2];

	if (!(w > 0.0))
		return;
	sums[0] += w;
	sums[1] += w * (dx * dx + dy * dy + dz * dz + (double)r * r);
}

/* each light's visible radius (lt_lights_inputs.h) and whether it glows
whole: a projectile's (its bounding sphere) and a powerup's own as
gathered; an effect's light's, what of its effect glows (an explosion's
fireball, a bolt's impact flash), when anything does: its glowing particles
and its particle systems' glowing particles (lt_lights_effect_particle,
_particle_system), as drawn (the lamps' measures: lt_particle_light,
lt_system_glow), not its smoke, dust or debris. Its radius the glow's
spread about the light, each part weighed by its power: the root of the
mean, over the parts, of the distance squared from the light plus the
part's own radius squared (a sphere's second moment: a glow of one sprite
at the light its radius; a fireball of many, the ball they make). The
effect's lights are then spheres of that radius (lt/lt2_direct_classic.glsl),
and its glowing parts are not lamps as well (lt_gather_particle_lamps,
lt_gather_system_lamps) */
static void lt_gather_visible(struct lt_input_light *lights, long count)
{
	static long *effects, effects_room;
	static double (*sums)[2];
	static long sums_room;
	long index, handle, any = 0;

	if (!lt_array_room(&effects, &effects_room, count, sizeof(*effects)) ||
		!lt_array_room(&sums, &sums_room, count, sizeof(*sums)))
		return;

	for (index = 0; index < count; index++)
	{
		unsigned long long key = ((unsigned long long)lights[index].key[1] << 32) | lights[index].key[0];

		if (lights[index].visible_radius > 0.0f)
			lights[index].glowing = TRUE;
		effects[index] = lights[index].visible_radius > 0.0f ? NONE : lt_light_effect(key);
		sums[index][0] = sums[index][1] = 0.0;
		any |= effects[index] != NONE;
	}
	if (!any)
		return;
	if (particle_data && particle_data->valid && particle_data->actual_count > 0)
	for (handle = data_next_index(particle_data, NONE); handle != NONE;
		handle = data_next_index(particle_data, handle))
	{
		long effect = lt_particle_effect(handle);
		real_point3d position;
		real radius;
		float radiance[3];

		if (effect == NONE)
			continue;
		for (index = 0; index < count && effects[index] != effect; index++)
			;
		if (index == count || !lt_particle_light(handle, &position, &radius, radiance))
			continue;
		for (; index < count; index++)
		{
			if (effects[index] == effect)
				lt_visible_add(sums[index], lights[index].position, &position, radius, radiance);
		}
	}
	if (particle_systems && particle_systems->valid && particle_systems->actual_count > 0 &&
		system_particles && system_particles->valid && system_particles->actual_count > 0)
	for (handle = data_next_index(particle_systems, NONE); handle != NONE;
		handle = data_next_index(particle_systems, handle))
	{
		long effect = lt_system_effect(handle);
		struct particle_system_datum *system;
		struct particle_system_definition *definition;
		short type_index;
		long first_match;

		if (effect == NONE)
			continue;
		for (first_match = 0; first_match < count && effects[first_match] != effect; first_match++)
			;
		if (first_match == count)
			continue;
		system = particle_system_get(handle);
		definition = particle_system_definition_get(system->definition_index);
		for (type_index = 0; type_index < definition->types.count && type_index < MAXIMUM_PARTICLE_SYSTEM_TYPES_PER_SYSTEM;
			type_index++)
		{
			struct particle_system_type const *type_definition =
				TAG_BLOCK_GET_ELEMENT(&definition->types, type_index, struct particle_system_type);
			struct particle_type const *type = &system->types[type_index];
			short particle_index = (short)type->first_particle_index;

			if (type->state_index == NONE || TEST_FLAG(type_definition->flags, _particle_system_type_disabled_bit))
				continue;
			for (; particle_index != NONE; particle_index = (short)ps_particle_get(particle_index)->next_particle_index)
			{
				struct ps_particle_datum const *particle = ps_particle_get(particle_index);
				struct lt_system_draw draws[2];
				int draw_count = lt_system_particle_draws(type_definition, type, particle, draws), draw;

				for (draw = 0; draw < draw_count; draw++)
				{
					float radiance[3];
					real half_width, half_height;

					if (!lt_system_glow(&draws[draw], radiance, &half_width, &half_height))
						continue;
					for (index = first_match; index < count; index++)
					{
						if (effects[index] == effect)
							lt_visible_add(sums[index], lights[index].position, &particle->position,
								(real)sqrt((double)half_width * half_height), radiance);
					}
				}
			}
		}
	}
	for (index = 0; index < count; index++)
	{
		if (effects[index] != NONE && sums[index][0] > 0.0)
		{
			lights[index].visible_radius = (float)sqrt(sums[index][1] / sums[index][0]);
			lights[index].glowing = TRUE;
		}
	}
}

/* ---------- the list */

int config_boolean(const char *name);
int halo_world_ao_ray_queries(void);

/* an environment switch's value: -1 not given, else on (1) or off (0) */
static int lt_switch(char const *name)
{
	char const *given = getenv(name);

	if (!given || !*given)
		return -1;
	return strcmp(given, "off") && strcmp(given, "0") && strcmp(given, "false");
}

int lt_lights_pass_chosen(int lighting, int enhanced)
{
	return lighting && halo_world_ao_ray_queries() && halo_dynamic_lights_enhanced_chosen(enhanced);
}

/* (the frame's decision while one is drawn: -1 none, lt_lights_pass_frame) */
static int lt_pass_drawn = -1;

int lt_lights_pass_on(void)
{
	if (lt_pass_drawn >= 0)
		return lt_pass_drawn;
	return lt_lights_pass_chosen(config_boolean("display.ray_traced_lighting"), -1);
}

void lt_lights_pass_frame(int begun)
{
	lt_pass_drawn = -1;
	if (begun)
		lt_pass_drawn = lt_lights_pass_on() != 0;
}

/* whether the list is built and sent: HALO_LT_LIGHTS (or HALO_LT_LIGHTS_DUMP)
where given, else the pass on (lt_lights_pass_on) */
static int lt_lights_wanted(void)
{
	if (lt.wanted < 0)
	{
		char const *dump = getenv("HALO_LT_LIGHTS_DUMP");

		lt.wanted = lt_switch("HALO_LT_LIGHTS") >= 0 ? 2 + lt_switch("HALO_LT_LIGHTS") : 0;
		if (dump && *dump)
		{
			snprintf(lt.dump_path, sizeof(lt.dump_path), "%s/lt_lights.jsonl", dump);
			lt.wanted = 3;
		}
	}
	return lt.wanted ? lt.wanted == 3 : lt_lights_pass_on();
}

/* the backend told when the pass is turned on (a list with window -2, before
the first list) or off (window -1: xgpu_vulkan_lt_lights.c), once as it
changes */
static void lt_lights_announce(int sending)
{
	static int sent = 0;

	if (sending && !sent)
	{
		platform_log("lt lights: the light list sent each frame%s%s (the light-transport pass on)",
			lt.dump_path[0] ? ", dumped to " : "", lt.dump_path);
		xgpu_backend_lt_lights(NULL, 0, -2, lt.frame);
	}
	if (!sending && sent)
	{
		platform_log("lt lights: the light-transport pass off");
		xgpu_backend_lt_lights(NULL, 0, -1, lt.frame);
	}
	sent = sending;
}

void lt_lights_update(void)
{
	lt_lights_announce(lt_lights_wanted());
}

boolean lt_lights_sent(void)
{
	return lt_lights_wanted() != 0;
}

/* the sky lights.json takes: the one the most BSP clusters name */
static short lt_sky_index(void)
{
	struct structure_bsp *bsp = global_structure_bsp_get();
	struct scenario *scenario = global_scenario_get();
	long counts[32], index;
	short sky_index;

	if (bsp == lt.sky_bsp)
		return lt.sky_index;
	lt.sky_bsp = bsp;
	lt.sky_index = 0;
	memset(counts, 0, sizeof(counts));
	for (index = 0; bsp && bsp->clusters.address && index < bsp->clusters.count; index++)
	{
		struct structure_cluster const *cluster = (struct structure_cluster const *)bsp->clusters.address + index;

		if (cluster->sky_index >= 0 && cluster->sky_index < 32)
			counts[cluster->sky_index]++;
	}
	for (sky_index = 1; scenario && sky_index < scenario->sky_references.count && sky_index < 32; sky_index++)
	{
		if (counts[sky_index] > counts[lt.sky_index])
			lt.sky_index = sky_index;
	}
	return lt.sky_index;
}

short lt_lights_sky_for_light(void)
{
	struct scenario *scenario = global_scenario_get();

	if (!lt_lights_pass_on() || !scenario || scenario->sky_references.count <= 0)
		return NONE;
	return lt_sky_index();
}

/* whether a sky is lit (a cluster that names it sees a lit sky, the log's
count): an exterior-lighting light with power, or an outdoor ambient dome */
static int lt_sky_lit(short sky_index)
{
	char const *sky = (char const *)scenario_get_sky(sky_index);
	struct tag_block const *block;
	real power;
	long index;

	if (!sky)
		return FALSE;
	memcpy(&power, sky + LT_SKY_OUTDOOR_AMBIENT_POWER_OFFSET, sizeof(power));
	if (power > 0.0f && power < 1.0e6f)
		return TRUE;
	block = (struct tag_block const *)(sky + LT_SKY_LIGHTS_OFFSET);
	for (index = 0; block->address && index < block->count; index++)
	{
		struct lt_sky_light const *light = (struct lt_sky_light const *)block->address + index;

		if (light->power > 0.0f && TEST_FLAG(light->flags, LT_SKY_LIGHT_AFFECTS_EXTERIORS_BIT))
			return TRUE;
	}
	return FALSE;
}

/* whether the level (its BSP) is lit live, the lightmap dropped: every BSP,
whenever the pass is on. The pass is then the whole light: the sky's lights
and dome traced everywhere (an interior cluster gets the sky's light that
reaches it through its openings, as in the world, not none and not the
bake's), the level's glowing surfaces (lt_emitters.c's one rule), the
fixtures' baked lights as lights (dynamic_lights.c), the objects' lamps,
the game's dynamic lights and the flashlight, and their bounce. The
lightmap is the offline answer key only, never a light source
(~/dev/rt2-unified-design.md). Before, a BSP was lit live only where half
its clusters saw a lit sky or it had glowing surfaces, and an outdoor
level's interiors kept their lightmap while the view was in them. The
clusters that see a lit sky are counted for the log alone.
HALO_LT_REAL_SKY=0 or 1 overrides it (checking: 0 the lightmap kept, the
pass the dynamic lights' alone) */
int lt_lights_real_sky(void)
{
	static int env_real_sky = -2;
	struct structure_bsp *bsp;
	struct scenario *scenario;
	long index, exterior = 0, total = 0;

	if (env_real_sky < -1)
	{
		char const *given = getenv("HALO_LT_REAL_SKY");

		env_real_sky = (given && *given) ? (atoi(given) != 0) : -1;
	}
	if (env_real_sky >= 0)
		return env_real_sky;
	bsp = global_structure_bsp_get();
	scenario = global_scenario_get();
	if (!bsp || !scenario)
		return FALSE;
	if (bsp == lt.real_bsp)
		return lt.live;
	lt.real_bsp = bsp;
	for (index = 0; bsp->clusters.address && index < bsp->clusters.count; index++)
	{
		struct structure_cluster const *cluster = (struct structure_cluster const *)bsp->clusters.address + index;

		total++;
		if (cluster->sky_index >= 0 && cluster->sky_index < scenario->sky_references.count &&
			lt_sky_lit(cluster->sky_index))
			exterior++;
	}
	lt.live = TRUE;
	platform_log("lt lights: %ld of the BSP's %ld clusters see a lit sky, %s: lit live (the lightmap dropped)",
		exterior, total, lt_emitters_live() ? "glowing surfaces" : "no glowing surfaces");
	return lt.live;
}

/* HALO_LT_SUN_ANGLES=<yaw>,<pitch> (degrees; checking): the sky's first
light's direction in place of the tag's. b30's bake's sun shadows do not
match its tag's sun (yaw 50, pitch 35) and could not be matched by a
direction alone (~/dev/rt2-realtime-design.md section 9.3): the tag's is
kept */
static void lt_sun_angles(short sky_index, long light_index, real_euler_angles2d *angles)
{
	static int env_parsed = 0;
	static int env_set = 0;
	static float env_yaw = 0.0f, env_pitch = 0.0f;

	(void)sky_index;
	if (!env_parsed)
	{
		char const *given = getenv("HALO_LT_SUN_ANGLES");
		float yaw, pitch;

		env_parsed = 1;
		if (given && sscanf(given, "%f,%f", &yaw, &pitch) == 2)
		{
			env_yaw = yaw * (_pi / 180.0f);
			env_pitch = pitch * (_pi / 180.0f);
			env_set = 1;
		}
	}
	if (env_set && light_index == 0)
	{
		angles->yaw = env_yaw;
		angles->pitch = env_pitch;
	}
}

/* ---------- the inputs (lt_lights_inputs.h): what the list's building reads of the game */

/* the sky's part: the sky lights.json takes, whether the level is lit live,
its lights (their directions as render_sky.c aims its lens flare) and its
outdoor ambient radiosity */
static void lt_gather_sky(struct lt_inputs *in)
{
	struct scenario *scenario = global_scenario_get();
	short sky_index;
	char const *sky;
	struct tag_block const *block;
	long index;

	in->has_sky = FALSE;
	in->sky_light_count = 0;
	if (!scenario || scenario->sky_references.count <= 0)
		return;
	sky_index = lt_sky_index();
	sky = (char const *)scenario_get_sky(sky_index);
	if (!sky)
		return;
	in->has_sky = TRUE;
	in->sky_index = sky_index;
	in->live = lt_lights_real_sky();
	block = (struct tag_block const *)(sky + LT_SKY_LIGHTS_OFFSET);
	for (index = 0; block->address && index < block->count; index++)
	{
		struct lt_sky_light const *light = (struct lt_sky_light const *)block->address + index;
		struct lt_input_sky_light *out;
		real_vector3d direction;
		real_euler_angles2d up_angles;
		real_vector3d up;
		real_euler_angles2d angles = light->direction;

		if (index >= LT_INPUTS_SKY_LIGHTS)
		{
			/* (more than the inputs hold: not built from them) */
			in->version = 0;
			break;
		}
		out = &in->sky_lights[in->sky_light_count++];
		lt_sun_angles(sky_index, index, &angles);
		vector3d_from_euler_angles2d(&direction, &angles);
		/* (an up: the direction's, a quarter turn of pitch above it) */
		up_angles.yaw = angles.yaw;
		up_angles.pitch = angles.pitch + 0.5f * _pi;
		vector3d_from_euler_angles2d(&up, &up_angles);
		out->direction[0] = direction.i;
		out->direction[1] = direction.j;
		out->direction[2] = direction.k;
		out->up[0] = up.i;
		out->up[1] = up.j;
		out->up[2] = up.k;
		out->color[0] = light->color.red;
		out->color[1] = light->color.green;
		out->color[2] = light->color.blue;
		out->power = light->power;
		out->diameter = light->diameter;
		out->flags = ((unsigned int)light->flags & ~LT_INPUT_SKY_LIGHT_SUN_FLARE) |
			(light->lens_flare.index != NONE ? LT_INPUT_SKY_LIGHT_SUN_FLARE : 0u);
		out->test_distance = light->test_distance > 0.0f && light->test_distance < 1.0e6f ? light->test_distance : 0.0f;
	}
	/* (each narrow sun at the strength the level's own bake shows it, the
	others its fills: lt_sun_k.c; 1 where the bake does not tell) */
	if (in->version)
	{
		float scales[LT_INPUTS_SKY_LIGHTS];

		for (index = 0; index < in->sky_light_count; index++)
		{
			scales[index] = in->sky_lights[index].diameter < LT_SKY_FILL_NARROWEST && in->sky_lights[index].power > 0.0f ?
				lt_sun_bake_k(sky_index, (int)index, in->sky_light_count, in->sky_lights) : 1.0f;
		}
		for (index = 0; index < in->sky_light_count; index++)
			in->sky_lights[index].power *= scales[index];
	}
	/* Time of Day (host/gameplay preset or live cycle) + Photo Mode sun override
	(applied AFTER lt_sun_bake_k so the baked calibration cache always hits the
	tag's original sun direction). */
	for (index = 0; block->address && index < in->sky_light_count; index++)
	{
		struct lt_input_sky_light *out = &in->sky_lights[index];

		if (out->diameter < LT_SKY_FILL_NARROWEST && out->power > 0.0f)
		{
			struct lt_sky_light const *light = (struct lt_sky_light const *)block->address + index;
			real_euler_angles2d angles = light->direction;

			lt_sun_angles(sky_index, index, &angles);
			if (time_of_day_sun_angles(&angles.yaw, &angles.pitch))
			{
				real_vector3d direction;
				real_euler_angles2d up_angles;
				real_vector3d up;
				float rgb_scale[3];
				float power_scale = 1.0f;

				vector3d_from_euler_angles2d(&direction, &angles);
				up_angles.yaw = angles.yaw;
				up_angles.pitch = angles.pitch + 0.5f * _pi;
				vector3d_from_euler_angles2d(&up, &up_angles);
				out->direction[0] = direction.i;
				out->direction[1] = direction.j;
				out->direction[2] = direction.k;
				out->up[0] = up.i;
				out->up[1] = up.j;
				out->up[2] = up.k;
				time_of_day_sun_tint(angles.pitch, rgb_scale, &power_scale);
				out->color[0] *= rgb_scale[0];
				out->color[1] *= rgb_scale[1];
				out->color[2] *= rgb_scale[2];
				out->power *= power_scale;
			}
		}
	}
	memcpy(in->ambient_color, sky + LT_SKY_OUTDOOR_AMBIENT_COLOR_OFFSET, sizeof(in->ambient_color));
	memcpy(&in->ambient_power, sky + LT_SKY_OUTDOOR_AMBIENT_POWER_OFFSET, sizeof(in->ambient_power));
}

/* (object_lights.c) the game's default lighting of an object */
extern struct render_lighting const default_object_lighting;

/* the BSP's default lighting, as object_lights.c's lights_distant_lighting
_at_point takes it where no lightmap is under an object: the BSP's own where
its ambient's red is not 0, else the game's; its two distant lights */
static void lt_gather_default(struct lt_inputs *in)
{
	struct structure_bsp *bsp = global_structure_bsp_get();
	struct render_lighting const *lighting;
	int light;

	in->has_default = 0;
	if (!bsp)
		return;
	lighting = bsp->default_lighting.ambient_color.red != 0.0f ? &bsp->default_lighting : &default_object_lighting;
	in->has_default = 1;
	in->default_ambient[0] = lighting->ambient_color.red;
	in->default_ambient[1] = lighting->ambient_color.green;
	in->default_ambient[2] = lighting->ambient_color.blue;
	for (light = 0; light < 2; light++)
	{
		in->default_color[light][0] = lighting->distant_lights[light].color.red;
		in->default_color[light][1] = lighting->distant_lights[light].color.green;
		in->default_color[light][2] = lighting->distant_lights[light].color.blue;
		in->default_direction[light][0] = lighting->distant_lights[light].direction.i;
		in->default_direction[light][1] = lighting->distant_lights[light].direction.j;
		in->default_direction[light][2] = lighting->distant_lights[light].direction.k;
	}
}

/* (object_lights.c) whether a light's colour and power change only with its
object, and that object */
boolean light_port_constant(long light_index, long *object_index);
/* (object_lights.c) the rasterizer light the game would submit for a constant
light, in view or not, and its enhanced lights' flags and cone */
boolean light_port_still_submit(long light_index, struct rasterizer_light_submit_parameters *parameters, long *flags,
	real *cone_scale, real *cone_offset);

/* whether a light of the frame's can never change its power, colour or
place (#1699; lt_lights_inputs.h's still): one the game's light datum is
(a game light, a copy of one on another marker, a fixture's light datum),
constant (attached, no function or change colour drives it:
light_port_constant) on an object that never moves (world_rt_source_still:
its marker's place fixed), whose gel (its tag's: definition, NULL none)
does not turn (rasterizer_environment_port_gel_turns: an alarm's beams
sweep); a fixture's attachment that has no datum (dynamic_lights.c's
datumless: its tag's colour and intensity) on such an object. Not the
port's own lights (light_sources.c's), nor one with no id. A hint: the
backend demotes one it sees change (xgpu_vulkan_lt_lights.c) */
static unsigned int lt_light_still(unsigned int source, unsigned long long key, void const *definition)
{
	long light = (long)(key & 0xffffffffull), object = NONE;

	if (definition && rasterizer_environment_port_gel_turns(definition))
		return 0;
	switch (source)
	{
	case XGPU_LT_LIGHT_SOURCE_GAME:
	case XGPU_LT_LIGHT_SOURCE_COPY:
		return light_port_constant(light, &object) && world_rt_source_still(object);
	case XGPU_LT_LIGHT_SOURCE_FIXTURE:
		/* (dynamic_lights.c's keys: a datumless attachment's its number
		plus one in bits 40 on and its object's handle, a light datum's its
		handle alone) */
		if ((key >> 40) & 0xffffu)
			return (unsigned int)world_rt_source_still(light);
		return light_port_constant(light, &object) && world_rt_source_still(object);
	default:
		return 0;
	}
}

/* one light's inputs: the light as drawn (light), its key, object, owner
and baked, and the rasterizer's light it is (drawn: the game's lights;
NULL none), and what its tag, its datum, the gel pass and its object say
of it. The frame's lights (lt_gather_lights) and the still survey's, of
lights not drawn this frame (lt_still_survey), alike */
/* a vehicle's headlight's lamps: the markers of its vehicle's lens flares
(a light attachment with a lens flare and no gel: the Warthog's
"headlights", on its grille) in front of the headlight's own place (the
game's single spot, a projector on the hood: "headlights light"), into
lamps; their count. The tags give the spot's light from one point behind
the lamps the eye sees glowing, so its beam began on the hood, apart from
them (the 2026-12-06 playtest); from the lamps, shared among them, it
leaves the lamps. The taillights' flares are behind it */
static unsigned int lt_headlight_lamps(long object_index, float const position[3], float const axis[3],
	float lamps[LT_HEADLIGHT_LAMPS_MOST][3])
{
	struct object_datum const *object = (struct object_datum const *)object_try_and_get(object_index);
	struct object_definition const *definition;
	unsigned int count = 0;
	long attachment_index;

	if (!object)
		return 0;
	definition = (struct object_definition const *)tag_get(OBJECT_DEFINITION_TAG, object->definition_index);
	if (!definition)
		return 0;
	for (attachment_index = 0; attachment_index < definition->object.attachments.count &&
		attachment_index < MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT; attachment_index++)
	{
		struct object_attachment_definition const *attachment = TAG_BLOCK_GET_ELEMENT(
			&definition->object.attachments, attachment_index, struct object_attachment_definition);
		struct lt_light_definition const *flare;
		struct object_marker markers[LT_HEADLIGHT_LAMPS_MOST];
		short found, marker;

		if (attachment->type.index == NONE || attachment->type.group_tag != LT_LIGHT_TAG)
			continue;
		flare = (struct lt_light_definition const *)tag_get(LT_LIGHT_TAG, attachment->type.index);
		if (!flare || flare->lens_flare.index == NONE || flare->gel_map.index != NONE)
			continue;
		found = object_get_marker_by_name(object_index, attachment->marker_name, markers, LT_HEADLIGHT_LAMPS_MOST);
		for (marker = 0; marker < found && count < LT_HEADLIGHT_LAMPS_MOST; marker++)
		{
			real_point3d const *at = &markers[marker].matrix.position;
			float ahead = (at->x - position[0]) * axis[0] + (at->y - position[1]) * axis[1] +
				(at->z - position[2]) * axis[2];

			if (!(ahead > 0.0f))
				continue;
			lamps[count][0] = at->x;
			lamps[count][1] = at->y;
			lamps[count][2] = at->z;
			count++;
		}
	}
	return count;
}

/* Recessed cone-fixture spotlight promotion:
Halo CE light fixtures such as b40_spotlight / dam_spotlight / car_spotlight
and b40_foglight combine a high-power emissive shader_environment lens
(radiosity.power > 0) recessed inside an opaque metal socket with a
translucent volumetric cone mesh shining into the room, while carrying only a
weak omnidirectional lens-flare 'ligh' tag (cos_cutoff == -1, low radiosity
intensity, marker tucked behind/at the socket backplate). Because the fixture
carries a 'ligh' tag, world_rt marks it WORLD_RT_INSTANCE_OWN_LIGHT and
suppresses its emissive lens triangles; meanwhile the weak point 'ligh' sits
behind the recessed metal housing and is self-occluded by persistent shadow
rays. Extracting the emissive lens, cone axis, cone half-angle, housing
clearance and collimated spotlight power from the fixture's own model geometry
(cached per scenario + object definition) promotes every such fixture across
all maps into a real, unoccluded, shadow-casting finite-aperture spotlight. */
#define LT_FIXTURE_CONE_CACHE 64
#define LT_SHADER_TYPE_ENVIRONMENT 3
#define LT_MODEL_PART_STRIPPED_BIT 0

struct lt_model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct lt_model_part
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
typedef char lt_model_part_size_assert[sizeof(struct lt_model_part) == 0x68 ? 1 : -1];

struct lt_model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

struct lt_fixture_cone
{
	long definition_index;
	unsigned char state; /* 0 empty, 1 none, 2 valid */
	short node_index;
	real_point3d lens_local;
	real_point3d emitter_local;
	real_vector3d axis_local;
	float outer_cos;
	float inner_cos;
	float power[3];
	float reach;
	float emitter_radius;
	float housing_depth;
};

static struct
{
	void const *scenario;
	struct lt_fixture_cone entries[LT_FIXTURE_CONE_CACHE];
	int count;
} lt_fixture_cones;

static struct model const *lt_object_model_get(long definition_index)
{
	struct object_definition const *object_definition;
	long model_index;

	if (definition_index == NONE || !tag_index_is_group(definition_index, OBJECT_DEFINITION_TAG))
		return NULL;
	object_definition = object_definition_get(definition_index);
	if (!object_definition)
		return NULL;
	model_index = object_definition->object.model.index;
	if (model_index == NONE || (!tag_index_is_group(model_index, MODELS_GROUP_TAG) &&
		!tag_index_is_group(model_index, 'mod2')))
		return NULL;
	return model_definition_get(model_index);
}

static long lt_model_part_vertex_stride(struct vertex_buffer const *vb)
{
	if (!vb || !vb->hardware_format || vb->count <= 0)
		return 0;
	if (vb->type == _rasterizer_vertex_type_model_compressed)
		return (long)sizeof(struct model_vertex_compressed);
	if (vb->type == _rasterizer_vertex_type_model_uncompressed)
		return (long)sizeof(struct model_vertex_uncompressed);
	return 0;
}

static struct shader const *lt_model_part_shader(struct model const *model, struct lt_model_part const *part)
{
	struct lt_model_shader_reference const *reference;

	if (!model || !part || TEST_FLAG(part->flags, LT_MODEL_PART_STRIPPED_BIT) ||
		!VALID_INDEX(part->shader_index, model->shaders.count))
		return NULL;
	reference = TAG_BLOCK_GET_ELEMENT(&model->shaders, part->shader_index, struct lt_model_shader_reference);
	if (!reference || reference->shader.index == NONE ||
		!tag_index_is_group(reference->shader.index, SHADER_DEFINITION_TAG))
		return NULL;
	return shader_definition_get(reference->shader.index);
}

static void lt_fixture_cone_extract(long definition_index, struct lt_fixture_cone *out)
{
	struct model const *model = lt_object_model_get(definition_index);
	short geom_indices[MAXIMUM_REGIONS_PER_MODEL];
	int geom_count = 0, gi, pi, channel;
	short region_index, lens_node = 0;
	float lens_area = 0.0f, lens_power_sum = 0.0f;
	float lens_center_sum[3], lens_normal_sum[3], lens_color_sum[3];
	float cone_sum[3];
	long cone_verts = 0;
	real_point3d lens_center, cone_center;
	real_vector3d axis, lens_normal;
	float dir_len, lens_n_len;
	float cone_near = 1.0e9f, cone_far = 0.0f, housing_front = 0.0f, cone_tan = 0.0f;
	float aperture_along, core_angle, outer_angle, inner_angle, omega, intensity, peak, reach, cone_reach, emitter_r;
	float lens_color[3];
	const float pi_val = 3.14159265f;

	memset(out, 0, sizeof(*out));
	out->definition_index = definition_index;
	out->state = 1;
	if (!model || !model->nodes.address || model->nodes.count <= 0 || !model->regions.address ||
		model->regions.count <= 0 || !model->geometries.address || model->geometries.count <= 0 ||
		!model->shaders.address || model->shaders.count <= 0)
		return;
	for (region_index = 0; region_index < MIN(model->regions.count, MAXIMUM_REGIONS_PER_MODEL); region_index++)
	{
		struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region);
		struct model_region_permutation const *perm;
		int lod, dup;
		short gidx = NONE;

		if (!region || region->permutations.count <= 0 || !region->permutations.address)
			continue;
		perm = TAG_BLOCK_GET_ELEMENT(&region->permutations, 0, struct model_region_permutation);
		for (lod = 4; lod >= 0; lod--)
		{
			if (VALID_INDEX(perm->geometry_indices[lod], model->geometries.count))
			{
				gidx = perm->geometry_indices[lod];
				break;
			}
		}
		if (gidx == NONE)
			continue;
		for (dup = 0; dup < geom_count; dup++)
			if (geom_indices[dup] == gidx)
				break;
		if (dup == geom_count && geom_count < MAXIMUM_REGIONS_PER_MODEL)
			geom_indices[geom_count++] = gidx;
	}
	if (geom_count == 0)
		return;

	memset(lens_center_sum, 0, sizeof(lens_center_sum));
	memset(lens_normal_sum, 0, sizeof(lens_normal_sum));
	memset(lens_color_sum, 0, sizeof(lens_color_sum));
	memset(cone_sum, 0, sizeof(cone_sum));

	/* Pass 1: find emissive shader_environment lens triangles and translucent cone centroid. */
	for (gi = 0; gi < geom_count; gi++)
	{
		struct lt_model_geometry const *geom = TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_indices[gi],
			struct lt_model_geometry);

		if (!geom || geom->parts.count <= 0 || geom->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY ||
			!geom->parts.address)
			continue;
		for (pi = 0; pi < geom->parts.count; pi++)
		{
			struct lt_model_part const *part = TAG_BLOCK_GET_ELEMENT(&geom->parts, pi, struct lt_model_part);
			struct shader const *shader = lt_model_part_shader(model, part);
			long stride;

			if (!shader)
				continue;
			stride = lt_model_part_vertex_stride(&part->vertex_buffer);
			if (stride <= 0)
				continue;
			if (shader->base.type == LT_SHADER_TYPE_ENVIRONMENT &&
				shader->base.radiosity.power > 0.0f && shader->base.radiosity.power < 1.0e6f)
			{
				struct triangle_buffer const *tb = &part->triangle_buffer;
				byte *verts = NULL;
				BYTE *inds = NULL;
				long index_count = 0, step = 1, idx;

				if (!tb->hardware_format || tb->count <= 0)
					continue;
				if (tb->type == _triangle_buffer_type_precompiled_strip)
				{
					index_count = tb->count + 2;
					step = 1;
				}
				else if (tb->type == _triangle_buffer_type_triangles)
				{
					index_count = tb->count * 3;
					step = 3;
				}
				else
					continue;
				IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
					0, 0, &verts, D3DLOCK_READONLY);
				IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)tb->hardware_format,
					0, 0, &inds, D3DLOCK_READONLY);
				if (verts && inds)
				{
					unsigned short const *list = (unsigned short const *)inds;
					float rpow = shader->base.radiosity.power;
					float rc[3];

					rc[0] = shader->base.radiosity.color_of_emitted_light.red;
					rc[1] = shader->base.radiosity.color_of_emitted_light.green;
					rc[2] = shader->base.radiosity.color_of_emitted_light.blue;
					if (!(lt_light_luminance(rc) > 0.0f))
						rc[0] = rc[1] = rc[2] = 1.0f;
					for (idx = 0; idx + 2 < index_count; idx += step)
					{
						unsigned short a = list[idx], b = list[idx + 1], c = list[idx + 2];
						real_point3d const *p0, *p1, *p2;
						real_vector3d e1, e2, cr;
						float cr_len, tri_area;

						if (a == b || b == c || a == c || a >= part->vertex_buffer.count ||
							b >= part->vertex_buffer.count || c >= part->vertex_buffer.count)
							continue;
						if (tb->type == _triangle_buffer_type_precompiled_strip && (idx & 1))
						{
							unsigned short swap = b;

							b = c;
							c = swap;
						}
						p0 = (real_point3d const *)(verts + (long)a * stride);
						p1 = (real_point3d const *)(verts + (long)b * stride);
						p2 = (real_point3d const *)(verts + (long)c * stride);
						vector_from_points3d(p0, p1, &e1);
						vector_from_points3d(p0, p2, &e2);
						cross_product3d(&e1, &e2, &cr);
						cr_len = magnitude3d(&cr);
						if (!(cr_len > 1.0e-7f) || !valid_real(cr_len))
							continue;
						tri_area = 0.5f * cr_len;
						lens_area += tri_area;
						lens_center_sum[0] += tri_area * (p0->x + p1->x + p2->x) * (1.0f / 3.0f);
						lens_center_sum[1] += tri_area * (p0->y + p1->y + p2->y) * (1.0f / 3.0f);
						lens_center_sum[2] += tri_area * (p0->z + p1->z + p2->z) * (1.0f / 3.0f);
						lens_normal_sum[0] += 0.5f * cr.i;
						lens_normal_sum[1] += 0.5f * cr.j;
						lens_normal_sum[2] += 0.5f * cr.k;
						lens_power_sum += tri_area * rpow;
						for (channel = 0; channel < 3; channel++)
							lens_color_sum[channel] += tri_area * rpow * rc[channel];
						if (VALID_INDEX(part->centroid_primary_node_index, model->nodes.count))
							lens_node = part->centroid_primary_node_index;
					}
				}
				if (verts)
					IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
				if (inds)
					IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)tb->hardware_format);
			}
			else if (shader_type_is_transparent(shader->base.type))
			{
				byte *verts = NULL;
				long vi;

				IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
					0, 0, &verts, D3DLOCK_READONLY);
				if (verts)
				{
					for (vi = 0; vi < part->vertex_buffer.count; vi++)
					{
						real_point3d const *p = (real_point3d const *)(verts + vi * stride);

						if (!valid_real(p->x) || !valid_real(p->y) || !valid_real(p->z))
							continue;
						cone_sum[0] += p->x;
						cone_sum[1] += p->y;
						cone_sum[2] += p->z;
						cone_verts++;
					}
					IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
				}
			}
		}
	}

	if (!(lens_area > 1.0e-5f) || !(lens_power_sum > 0.0f) || cone_verts <= 0)
		return;
	lens_center.x = lens_center_sum[0] / lens_area;
	lens_center.y = lens_center_sum[1] / lens_area;
	lens_center.z = lens_center_sum[2] / lens_area;
	cone_center.x = cone_sum[0] / (float)cone_verts;
	cone_center.y = cone_sum[1] / (float)cone_verts;
	cone_center.z = cone_sum[2] / (float)cone_verts;
	vector_from_points3d(&lens_center, &cone_center, &axis);
	dir_len = normalize3d(&axis);
	if (!(dir_len > 0.15f))
		return;
	lens_normal.i = lens_normal_sum[0];
	lens_normal.j = lens_normal_sum[1];
	lens_normal.k = lens_normal_sum[2];
	lens_n_len = normalize3d(&lens_normal);
	if (!(lens_n_len > 1.0e-6f) || !(fabsf(dot_product3d(&lens_normal, &axis)) > 0.5f))
		return;

	/* Pass 2: measure cone extent along axis and recessed housing front clearance. */
	for (gi = 0; gi < geom_count; gi++)
	{
		struct lt_model_geometry const *geom = TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_indices[gi],
			struct lt_model_geometry);

		if (!geom || geom->parts.count <= 0 || geom->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY ||
			!geom->parts.address)
			continue;
		for (pi = 0; pi < geom->parts.count; pi++)
		{
			struct lt_model_part const *part = TAG_BLOCK_GET_ELEMENT(&geom->parts, pi, struct lt_model_part);
			struct shader const *shader = lt_model_part_shader(model, part);
			long stride, vi;
			byte *verts = NULL;
			int is_trans, is_emissive;

			if (!shader)
				continue;
			stride = lt_model_part_vertex_stride(&part->vertex_buffer);
			if (stride <= 0)
				continue;
			is_trans = shader_type_is_transparent(shader->base.type) != FALSE;
			is_emissive = shader->base.type == LT_SHADER_TYPE_ENVIRONMENT && shader->base.radiosity.power > 0.0f;
			if (is_emissive)
				continue;
			IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
				0, 0, &verts, D3DLOCK_READONLY);
			if (verts)
			{
				for (vi = 0; vi < part->vertex_buffer.count; vi++)
				{
					real_point3d const *p = (real_point3d const *)(verts + vi * stride);
					real_vector3d rel;
					float along, r2, perp;

					if (!valid_real(p->x) || !valid_real(p->y) || !valid_real(p->z))
						continue;
					vector_from_points3d(&lens_center, p, &rel);
					along = dot_product3d(&rel, &axis);
					if (!(along > 0.0f))
						continue;
					if (is_trans)
					{
						if (along < cone_near)
							cone_near = along;
						if (along > cone_far)
							cone_far = along;
					}
					else
					{
						r2 = rel.i * rel.i + rel.j * rel.j + rel.k * rel.k - along * along;
						perp = r2 > 0.0f ? sqrtf(r2) : 0.0f;
						if (perp < 1.5f && along > housing_front)
							housing_front = along;
					}
				}
				IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
			}
		}
	}
	if (!(cone_far > 0.25f))
		return;

	/* Measure cone half-angle tangent from the outer half of the translucent cone mesh. */
	for (gi = 0; gi < geom_count; gi++)
	{
		struct lt_model_geometry const *geom = TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_indices[gi],
			struct lt_model_geometry);

		if (!geom || geom->parts.count <= 0 || geom->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY ||
			!geom->parts.address)
			continue;
		for (pi = 0; pi < geom->parts.count; pi++)
		{
			struct lt_model_part const *part = TAG_BLOCK_GET_ELEMENT(&geom->parts, pi, struct lt_model_part);
			struct shader const *shader = lt_model_part_shader(model, part);
			long stride, vi;
			byte *verts = NULL;

			if (!shader || !shader_type_is_transparent(shader->base.type))
				continue;
			stride = lt_model_part_vertex_stride(&part->vertex_buffer);
			if (stride <= 0)
				continue;
			IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
				0, 0, &verts, D3DLOCK_READONLY);
			if (verts)
			{
				for (vi = 0; vi < part->vertex_buffer.count; vi++)
				{
					real_point3d const *p = (real_point3d const *)(verts + vi * stride);
					real_vector3d rel;
					float along, r2, perp, t;

					if (!valid_real(p->x) || !valid_real(p->y) || !valid_real(p->z))
						continue;
					vector_from_points3d(&lens_center, p, &rel);
					along = dot_product3d(&rel, &axis);
					if (!(along > 0.5f * cone_far))
						continue;
					r2 = rel.i * rel.i + rel.j * rel.j + rel.k * rel.k - along * along;
					perp = r2 > 0.0f ? sqrtf(r2) : 0.0f;
					t = perp / along;
					if (t > cone_tan)
						cone_tan = t;
				}
				IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
			}
		}
	}
	if (!(cone_tan > 0.05f) || !(cone_tan < 3.0f))
		return;

	aperture_along = MAX(housing_front, cone_near < cone_far ? cone_near : 0.0f) + 0.025f;
	if (aperture_along > cone_far * 0.45f)
		aperture_along = cone_far * 0.45f;
	core_angle = atanf(cone_tan) * 1.45f;
	if (core_angle < 0.38397244f) /* 22 deg */
		core_angle = 0.38397244f;
	else if (core_angle > 0.78539816f) /* 45 deg */
		core_angle = 0.78539816f;
	/* In Halo's radiosity, the glowing shader_environment lens radiates a wide
	cosine-weighted hemisphere across the open sconce cup (~78 deg half-angle)
	illuminating adjacent pillar bases, ledges, consoles, and nearby characters,
	while the translucent cone mesh represents the collimated inner beam core
	(core_angle, 22..45 deg). Store core_angle in inner_cos and the wide cup
	spill in outer_cos so direct surface lighting gets natural wide sconce spill
	while lt2_bake_volume_spots_build() collimates the volumetric air shaft to
	inner_cos. */
	inner_angle = core_angle;
	outer_angle = 1.36135682f; /* 78 deg */
	if (outer_angle < inner_angle + 0.17453293f)
		outer_angle = inner_angle + 0.17453293f;
	out->outer_cos = cosf(outer_angle);
	out->inner_cos = cosf(inner_angle);
	if (!(out->inner_cos > out->outer_cos + 0.001f))
		out->inner_cos = MIN(out->outer_cos + 0.001f, 1.0f);

	omega = 2.0f * pi_val * (1.0f - out->inner_cos);
	intensity = lens_power_sum * (4.0f * pi_val / MAX(omega, 0.15f)) * 1.8f;
	if (intensity < 0.5f)
		intensity = 0.5f;
	else if (intensity > 24.0f)
		intensity = 24.0f;
	for (channel = 0; channel < 3; channel++)
		lens_color[channel] = lens_color_sum[channel] / lens_power_sum;
	lt_light_colour_tool(lens_color, out->power);
	for (channel = 0; channel < 3; channel++)
		out->power[channel] *= intensity * LT_TOOL_K;
	peak = MAX(out->power[0], MAX(out->power[1], out->power[2]));
	if (!(peak > 0.0f))
		return;
	reach = lt_fixture_reach(peak);
	cone_reach = MAX(cone_far * 8.0f, 14.0f);
	out->reach = reach < cone_reach ? reach : cone_reach;
	emitter_r = sqrtf(lens_area / pi_val);
	if (emitter_r < 0.05f)
		emitter_r = 0.05f;
	else if (emitter_r > 0.14f)
		emitter_r = 0.14f;

	out->node_index = lens_node;
	out->lens_local = lens_center;
	out->emitter_local.x = lens_center.x + axis.i * aperture_along;
	out->emitter_local.y = lens_center.y + axis.j * aperture_along;
	out->emitter_local.z = lens_center.z + axis.k * aperture_along;
	out->axis_local = axis;
	out->emitter_radius = emitter_r;
	out->housing_depth = MAX(housing_front, 0.25f);
	out->state = 2;
	platform_log("lt lights: recessed cone fixture %s: lens area %.4f power %.1f, cone %.1f..%.1f deg, "
		"intensity %.2f, reach %.1f, aperture +%.3f r=%.3f",
		tag_get_name(definition_index) ? tag_get_name(definition_index) : "?",
		(double)lens_area, (double)(lens_power_sum / lens_area),
		(double)(inner_angle * (180.0f / pi_val)), (double)(outer_angle * (180.0f / pi_val)),
		(double)intensity, (double)out->reach, (double)aperture_along, (double)out->emitter_radius);
}

static struct lt_fixture_cone const *lt_fixture_cone_lookup(long definition_index)
{
	void const *scenario = global_scenario_try_and_get();
	int index;

	if (lt_fixture_cones.scenario != scenario)
	{
		lt_fixture_cones.scenario = scenario;
		lt_fixture_cones.count = 0;
	}
	for (index = 0; index < lt_fixture_cones.count; index++)
	{
		if (lt_fixture_cones.entries[index].definition_index == definition_index)
			return lt_fixture_cones.entries[index].state == 2 ? &lt_fixture_cones.entries[index] : NULL;
	}
	if (lt_fixture_cones.count >= LT_FIXTURE_CONE_CACHE)
		return NULL;
	index = lt_fixture_cones.count++;
	lt_fixture_cone_extract(definition_index, &lt_fixture_cones.entries[index]);
	return lt_fixture_cones.entries[index].state == 2 ? &lt_fixture_cones.entries[index] : NULL;
}

static void lt_fixture_cone_apply(struct lt_input_light *out, long carrier, struct object_datum const *object)
{
	struct lt_fixture_cone const *cone;
	struct model const *model;
	struct model_node const *node;
	real_matrix4x3 const *node_matrix;
	real_matrix4x3 node_copy, world_from_model;
	real_point3d world_lens, world_emitter, original;
	real_vector3d world_axis, delta;
	struct location loc;
	float p0, p1, p2, max_dist, axis_len;
	int channel;

	/* Skip if already a directional spotlight or overridden by scenario placement. */
	if (out->cone_scale > 0.0f && (-out->cone_offset / out->cone_scale) > -0.99f)
		return;
	if (out->fixture.intensity > 0.0f)
		return;
	p0 = lt_image_linear(out->color[0]);
	p1 = lt_image_linear(out->color[1]);
	p2 = lt_image_linear(out->color[2]);
	if (!(MAX(p0, MAX(p1, p2)) < 0.25f))
		return;
	cone = lt_fixture_cone_lookup(object->definition_index);
	if (!cone)
		return;
	model = lt_object_model_get(object->definition_index);
	if (!model || !model->nodes.address || !VALID_INDEX(cone->node_index, model->nodes.count))
		return;
	if (!object_has_node(carrier, cone->node_index))
		return;
	node = TAG_BLOCK_GET_ELEMENT(&model->nodes, cone->node_index, struct model_node);
	node_matrix = object_get_node_matrix(carrier, cone->node_index);
	if (!node || !node_matrix)
		return;
	node_copy = *node_matrix;
	if (TEST_FLAG(object->object.flags, _object_mirrored_bit))
		negate_vector3d(&node_copy.left, &node_copy.left);
	matrix4x3_multiply(&node_copy, &node->runtime_default_inverse_matrix, &world_from_model);
	matrix4x3_transform_point(&world_from_model, &cone->lens_local, &world_lens);
	matrix4x3_transform_point(&world_from_model, &cone->emitter_local, &world_emitter);
	matrix4x3_transform_vector(&world_from_model, &cone->axis_local, &world_axis);
	axis_len = normalize3d(&world_axis);
	if (!(axis_len > 1.0e-5f))
		return;
	original.x = out->position[0];
	original.y = out->position[1];
	original.z = out->position[2];
	vector_from_points3d(&original, &world_lens, &delta);
	max_dist = MAX(0.5f, cone->housing_depth * 2.5f);
	if (magnitude3d(&delta) > max_dist)
		return;
	scenario_location_from_point(&loc, &world_emitter);
	if (loc.cluster_index == NONE)
	{
		real_point3d mid;

		mid.x = 0.5f * (world_lens.x + world_emitter.x);
		mid.y = 0.5f * (world_lens.y + world_emitter.y);
		mid.z = 0.5f * (world_lens.z + world_emitter.z);
		scenario_location_from_point(&loc, &mid);
		if (loc.cluster_index != NONE)
			world_emitter = mid;
		else
		{
			scenario_location_from_point(&loc, &world_lens);
			if (loc.cluster_index != NONE)
				world_emitter = world_lens;
			else
				world_emitter = original;
		}
	}
	out->position[0] = world_emitter.x;
	out->position[1] = world_emitter.y;
	out->position[2] = world_emitter.z;
	out->axis[0] = world_axis.i;
	out->axis[1] = world_axis.j;
	out->axis[2] = world_axis.k;
	out->radius = cone->reach;
	for (channel = 0; channel < 3; channel++)
		out->color[channel] = lt_image_encoded(cone->power[channel]);
	out->cone_scale = 1.0f / (cone->inner_cos - cone->outer_cos);
	out->cone_offset = -out->cone_scale * cone->outer_cos;
	out->visible_radius = cone->emitter_radius;
}

/* Ensure every non-gel spotlight has an orthonormal (forward, left, up) disk
frame. lt_lights_build.c defaults up to (0,0,1) when drawn == NULL (all baked
fixtures), which makes left = forward x up degenerate for vertical ceiling
spotlights and tilts disk jitter into the ceiling/housing. */
static void lt_orthonormalize_spot_frames(struct xgpu_stream_lt_light *records, int count)
{
	int index;

	for (index = 0; index < count; index++)
	{
		struct xgpu_stream_lt_light *r = &records[index];
		real_vector3d fwd, ref, left, up;
		float dot_fu, left_len2;

		if (r->kind != XGPU_LT_LIGHT_SPOT || (r->flags & XGPU_LT_LIGHT_GEL))
			continue;
		fwd.i = r->forward[0];
		fwd.j = r->forward[1];
		fwd.k = r->forward[2];
		if (!(normalize3d(&fwd) > 1.0e-5f))
			continue;
		dot_fu = fwd.i * r->up[0] + fwd.j * r->up[1] + fwd.k * r->up[2];
		left_len2 = r->left[0] * r->left[0] + r->left[1] * r->left[1] + r->left[2] * r->left[2];
		if (fabsf(dot_fu) <= 0.01f && left_len2 >= 0.5f)
			continue;
		if (fabsf(fwd.k) < 0.9f)
		{
			ref.i = 0.0f;
			ref.j = 0.0f;
			ref.k = 1.0f;
		}
		else
		{
			ref.i = 1.0f;
			ref.j = 0.0f;
			ref.k = 0.0f;
		}
		cross_product3d(&fwd, &ref, &left);
		if (!(normalize3d(&left) > 1.0e-5f))
			continue;
		cross_product3d(&left, &fwd, &up);
		if (!(normalize3d(&up) > 1.0e-5f))
			continue;
		r->left[0] = left.i;
		r->left[1] = left.j;
		r->left[2] = left.k;
		r->up[0] = up.i;
		r->up[1] = up.j;
		r->up[2] = up.k;
	}
}

static void lt_gather_one(struct lt_input_light *out, struct halo_dynamic_light const *light, unsigned long long key,
	long object_index, unsigned long owner, unsigned char baked,
	struct rasterizer_light_submit_parameters const *drawn)
{
	unsigned int source = (unsigned int)(key >> 56);
	long carrier = object_index != NONE ? object_index : (source == 2 || source == 3) ? (long)(key & 0xffffffffull) :
		NONE;
	real_vector3d forward, up, left;

	memset(out, 0, sizeof(*out));
	memcpy(out->position, light->position, sizeof(out->position));
	memcpy(out->axis, light->axis, sizeof(out->axis));
	out->radius = light->radius;
	memcpy(out->color, light->color, sizeof(out->color));
	out->flags = (unsigned int)light->flags;
	out->cone_scale = light->cone_scale;
	out->cone_offset = light->cone_offset;
	out->key[0] = (unsigned int)(key & 0xffffffffull);
	out->key[1] = (unsigned int)(key >> 32);
	out->object = (int)object_index;
	out->owner = (unsigned int)owner;
	out->baked = baked != 0;
	out->gel_index = NONE;
	if (drawn)
	{
		struct lt_light_definition const *definition =
			(struct lt_light_definition const *)(void const *)drawn->definition;

		out->has_drawn = TRUE;
		out->drawn_up[0] = drawn->up.i;
		out->drawn_up[1] = drawn->up.j;
		out->drawn_up[2] = drawn->up.k;
		if (definition)
		{
			out->has_definition = TRUE;
			out->falloff_cosine = definition->runtime_cosine_falloff_angle;
			out->cutoff_cosine = definition->runtime_cosine_cutoff_angle;
			out->definition_flags = (unsigned int)definition->flags;
			out->gel_index = (int)definition->gel_map.index;
			out->specular_radius_multiplier = definition->specular_radius_multiplier;
			out->gel_texture_slot = world_rt_gel_slot(out->gel_index);
		}
	}
	if (source == XGPU_LT_LIGHT_SOURCE_GAME && light_data)
	{
		struct lt_light_datum const *datum = datum_try_and_get(light_data, (long)out->key[0]);

		out->first_person = datum && TEST_FLAG(datum->flags, LT_LIGHT_DATUM_FIRST_PERSON_BIT);
	}
	if (drawn && rasterizer_environment_port_gel_frame(drawn, &forward, &up, &left))
	{
		real_point3d lamp;

		out->has_gel = TRUE;
		memcpy(out->gel_forward, &forward, sizeof(out->gel_forward));
		memcpy(out->gel_up, &up, sizeof(out->gel_up));
		memcpy(out->gel_left, &left, sizeof(out->gel_left));
		if ((light->flags & HALO_DYNAMIC_LIGHT_FLASHLIGHT) && object_index != NONE &&
			first_person_weapon_flashlight_lamp(object_index, &lamp))
		{
			out->has_lamp = TRUE;
			memcpy(out->lamp, &lamp, sizeof(out->lamp));
		}
	}
	if (carrier != NONE)
	{
		struct object_datum const *object = (struct object_datum const *)object_try_and_get(carrier);

		/* A datumless baked attachment on a placed light fixture. light_fixture_place
		copies the scenario-instance radiosity into its datum. Ordinary scenery,
		vehicles, dynamic lights and objects spawned without a placement keep their tag. */
		if (source == XGPU_LT_LIGHT_SOURCE_FIXTURE && ((key >> 40) & 0xffffu) && object &&
			object->object.type == _object_type_light_fixture)
		{
			struct _light_fixture_datum const *fixture = &((struct light_fixture_datum const *)object)->light_fixture;

			out->fixture.color[0] = fixture->color.red;
			out->fixture.color[1] = fixture->color.green;
			out->fixture.color[2] = fixture->color.blue;
			out->fixture.intensity = fixture->intensity;
		}
		if (source == XGPU_LT_LIGHT_SOURCE_FIXTURE && object &&
			object->object.type == _object_type_light_fixture)
			lt_fixture_cone_apply(out, carrier, object);
		out->carrier_exists = object != NULL;
		out->carrier_projectile = object && object->object.type == _object_type_projectile;
		/* bit 0: vehicle (headlight), bit 1: weapon/biped (third-person / AI handheld flashlight) */
		out->carrier_vehicle = (object && object->object.type == _object_type_vehicle ? 1u : 0u) |
			(object && (object->object.type == _object_type_weapon || object->object.type == _object_type_biped) ? 2u : 0u);
		/* (a vehicle's headlight: a spot through a gel on it, not a
		flashlight; lt_lights_build.c's XGPU_LT_LIGHT_HEADLIGHT) */
		if ((out->carrier_vehicle & 1u) && out->has_gel && out->gel_index != NONE && !(light->flags & HALO_DYNAMIC_LIGHT_FLASHLIGHT))
			out->lamp_count = lt_headlight_lamps(carrier, light->position, out->gel_forward, out->lamps);
		/* (the carrier's own instances, dynamic_lights_owner's) */
		out->carrier_owner = object ? (unsigned int)world_rt_owner(world_proxies_source_rays_object(carrier)) : 0;
		/* (a projectile's light: the projectile is what glows, its
		bounding sphere; so a powerup's own light (light_sources.c's),
		its powerup glowing whole) */
		if (out->carrier_projectile || (source == 2 && object && object->object.type == _object_type_equipment))
			out->visible_radius = object->object.bounding_sphere_radius;
	}
	out->still = lt_light_still(source, key, drawn ? (void const *)drawn->definition : NULL);
}

/* (dynamic_lights.c) a light's parameters as drawn: the window's or one past
it; NULL none */
struct rasterizer_light_submit_parameters const *dynamic_lights_drawn_parameters(long index);

/* the lights' part: each light as drawn and what its rasterizer light, its
tag, its datum, the gel pass and its object say of it */
static void lt_gather_lights(struct lt_inputs *in, struct lt_input_light *out_lights,
	struct halo_dynamic_light const *lights, unsigned long long const *keys, long const *objects,
	unsigned long const *owners, unsigned char const *baked, long game_count, long count)
{
	long index;

	in->light_count = (int)count;
	in->game_count = (int)game_count;
	for (index = 0; index < count; index++)
	{
		lt_gather_one(&out_lights[index], &lights[index], keys[index], objects[index], owners[index], baked[index],
			dynamic_lights_drawn_parameters(index));
	}
	lt_gather_visible(out_lights, count);
}

/* ---------- the BSP's still lights, whatever is in view

The ray-traced lighting's bake holds the still lights (lt2's lane D still
set, xgpu_vulkan_lt2_lights_grid.c). It took them from the frame's list
(above) as each was first drawn, so the set and its file's key were what
the player had looked at: lights_preprocess_scene draws the lights of the
clusters in view (structure_visibility_find_objects), and dynamic_lights.c
the fixtures' within some 40 world units of the camera. A light first seen
began a bake under way again (d20's lamps 5512 to 5565 as the camera
turned: the whole BSP baked again under another key), or baked its boxes
again in play, and a level's cached bake was read back only from the same
view. So every still light of the BSP goes to the backend whatever is in
view: the game's lights that are still (lt_light_still) and that
lights_preprocess_scene would draw, as it would draw them this frame
(object_lights.c's light_port_still_submit), and every light of a fixture
the lightmap holds that dynamic_lights.c lights live, wherever the camera
is (dynamic_lights_fixtures_survey), each in a cluster of the BSP; their
records built as the frame's are (lt_gather_one, lt_lights_build_list), so
a light drawn is the same record in the frame's list. Made again where what
they come from changes (lt_still_fingerprint), its generation the records'
hash. It rides in the lists as the level's light sources' triangles do, a
share a frame (LT_STILL_A_FRAME): a record of kind XGPU_LT_LIGHT_STILL_SET
(id[1] the set's generation, object its size, id[0] the share's first
index, owner the share's count), then the share's records flagged
XGPU_LT_LIGHT_SURVEYED, which the backend gathers into one set
(xgpu_vulkan_lt_lights.c); a BSP of none says so, a set of none. */
#define LT_STILL_A_FRAME 64
#define LT_STILL_BSP_CACHE 16

/* (dynamic_lights.c) every fixture's light lit live, wherever the camera is */
long dynamic_lights_fixtures_survey(struct halo_dynamic_light *lights, unsigned long long *keys, long *objects,
	long most);

struct lt_still_bsp_entry
{
	unsigned int fingerprint, generation;
	int bsp_index, count;
	long room;
	struct xgpu_stream_lt_light *records;
};

static struct
{
	unsigned int fingerprint, generation;
	int made, count, next, burst;
	/* (each array's room: they grow to the BSP's count, lt_still_room) */
	long inputs_room, built_room, records_room, fixtures_room, keys_room, objects_room;
	struct lt_input_light *inputs;
	struct xgpu_stream_lt_light *built;
	struct xgpu_stream_lt_light *records;
	struct halo_dynamic_light *fixtures;
	unsigned long long *fixture_keys;
	long *fixture_objects;
	/* per-BSP cache for the loaded scenario so switching back across a BSP
	seam restores the exact surveyed records and generation without re-surveying */
	void const *cache_scenario;
	struct lt_still_bsp_entry cache[LT_STILL_BSP_CACHE];
	/* O(1) gate for lt_still_fingerprint: skip 2048-slot object/light scan whenever
	neither light_data nor object_header_data allocated or freed any datum */
	int fp_valid;
	void const *fp_scenario;
	int fp_bsp_index, fp_live, fp_enhanced, fp_has_falloff;
	long fp_tick;
	boolean fp_light_valid, fp_obj_valid;
	short fp_light_count, fp_light_actual, fp_light_next_id, fp_light_free;
	short fp_obj_count, fp_obj_actual, fp_obj_next_id, fp_obj_free;
} lt_still;

static void lt_still_cache_invalidate(void)
{
	int index;

	lt_still.cache_scenario = NULL;
	lt_still.fp_valid = 0;
	for (index = 0; index < LT_STILL_BSP_CACHE; index++)
	{
		lt_still.cache[index].bsp_index = NONE;
		lt_still.cache[index].generation = 0u;
		lt_still.cache[index].count = 0;
	}
}

/* the survey's room for count lights (games and fixtures together, the
list built from them its suns and skies more): FALSE where it cannot be */
static boolean lt_still_room(long count)
{
	return lt_array_room(&lt_still.inputs, &lt_still.inputs_room, count, sizeof(*lt_still.inputs)) &&
		lt_array_room(&lt_still.built, &lt_still.built_room, count + LT_INPUTS_SKY_LIGHTS + 2,
			sizeof(*lt_still.built)) &&
		lt_array_room(&lt_still.records, &lt_still.records_room, count, sizeof(*lt_still.records)) &&
		lt_array_room(&lt_still.fixtures, &lt_still.fixtures_room, count, sizeof(*lt_still.fixtures)) &&
		lt_array_room(&lt_still.fixture_keys, &lt_still.keys_room, count, sizeof(*lt_still.fixture_keys)) &&
		lt_array_room(&lt_still.fixture_objects, &lt_still.objects_room, count, sizeof(*lt_still.fixture_objects));
}

static unsigned int lt_still_mix(unsigned int hash, unsigned int value)
{
	return (hash ^ value) * 16777619u;
}

/* what the survey is made from: the scenario and its BSP, every light
datum and the scenery and devices (whose attachments are the datumless
fixtures), and what they are lit by (the level lit live, the enhanced
lights, the falloff) */
static unsigned int lt_still_fingerprint(struct lt_inputs const *in)
{
	struct object_iterator iterator;
	unsigned int hash = 2166136261u;
	long index;

	hash = lt_still_mix(hash, (unsigned int)(unsigned long)global_scenario_try_and_get());
	hash = lt_still_mix(hash, (unsigned int)global_structure_bsp_index);
	hash = lt_still_mix(hash, (unsigned int)in->live);
	hash = lt_still_mix(hash, (unsigned int)halo_dynamic_lights_enhanced());
	hash = lt_still_mix(hash, (unsigned int)in->has_falloff);
	for (index = light_data ? data_next_index(light_data, NONE) : NONE; index != NONE;
		index = data_next_index(light_data, index))
		hash = lt_still_mix(hash, (unsigned int)index);
	object_iterator_new(&iterator, _object_mask_scenery | _object_mask_device, 0);
	while (object_iterator_next(&iterator))
		hash = lt_still_mix(hash, (unsigned int)iterator.index);
	return hash;
}

/* how many of the survey's lights came and went since its last generation
(by id), for its log */
static void lt_still_changes(int *came, int *went)
{
	static unsigned int (*ids)[2];
	static long ids_room;
	static int count;
	int index, other;

	*came = lt_still.count;
	*went = 0;
	for (index = 0; index < count; index++)
	{
		for (other = 0; other < lt_still.count; other++)
			if (lt_still.records[other].id[0] == ids[index][0] && lt_still.records[other].id[1] == ids[index][1])
				break;
		if (other < lt_still.count)
			(*came)--;
		else
			(*went)++;
	}
	count = lt_array_room(&ids, &ids_room, lt_still.count, sizeof(*ids)) ? lt_still.count : 0;
	for (index = 0; index < count; index++)
	{
		ids[index][0] = lt_still.records[index].id[0];
		ids[index][1] = lt_still.records[index].id[1];
	}
}

/* the survey made (frame: the frame's inputs, for the falloff and the
level's live lighting); returns TRUE when completed */
static boolean lt_still_survey(struct lt_inputs const *frame)
{
	static struct lt_inputs in;
	int enhanced = halo_dynamic_lights_enhanced(), games = 0, written, index;
	long fixtures, light_index;
	unsigned int hash = 2166136261u;

	memset(&in, 0, sizeof(in));
	in.version = LT_INPUTS_VERSION;
	in.window = frame->window;
	in.live = frame->live;
	in.has_falloff = frame->has_falloff;
	memcpy(in.falloff, frame->falloff, sizeof(in.falloff));
	/* (the game's lights, as lights_preprocess_scene and dynamic_lights.c
	would make them: its flags and cone noted with the enhanced lights
	only, dynamic_lights_note) */
	for (light_index = light_data ? data_next_index(light_data, NONE) : NONE;
		light_index != NONE; light_index = data_next_index(light_data, light_index))
	{
		struct rasterizer_light_submit_parameters drawn;
		struct halo_dynamic_light light;
		struct location location;
		unsigned long long key = ((unsigned long long)XGPU_LT_LIGHT_SOURCE_GAME << 56) |
			((unsigned long long)(unsigned long)light_index & 0xffffffffull);
		long flags, object_index;
		real cone_scale, cone_offset;

		if (!light_port_still_submit(light_index, &drawn, &flags, &cone_scale, &cone_offset) ||
			!lt_light_still(XGPU_LT_LIGHT_SOURCE_GAME, key, drawn.definition))
			continue;
		scenario_location_from_point(&location, &drawn.position);
		if (location.cluster_index == NONE)
			continue;
		(void)light_port_constant(light_index, &object_index);
		light.position[0] = drawn.position.x;
		light.position[1] = drawn.position.y;
		light.position[2] = drawn.position.z;
		light.radius = drawn.radius;
		light.color[0] = drawn.color.red;
		light.color[1] = drawn.color.green;
		light.color[2] = drawn.color.blue;
		light.axis[0] = drawn.forward.i;
		light.axis[1] = drawn.forward.j;
		light.axis[2] = drawn.forward.k;
		light.flags = enhanced ? flags : 0;
		light.cone_scale = enhanced ? cone_scale : 0.0f;
		light.cone_offset = enhanced ? cone_offset : 1.0f;
		if (!lt_still_room(games + 1))
			break;
		lt_gather_one(&lt_still.inputs[games], &light, key, object_index,
			enhanced ? world_rt_owner(world_proxies_source_rays_object(object_index)) : 0, 0, &drawn);
		games++;
	}
	/* (the fixtures' lights the lightmap holds, after them) */
	/* (every one: where there was not room for them all, room made for the
	count and surveyed again) */
	if (!lt_still_room(games + 64))
		return FALSE;
	fixtures = dynamic_lights_fixtures_survey(lt_still.fixtures, lt_still.fixture_keys, lt_still.fixture_objects,
		lt_still.fixtures_room);
	if (fixtures > lt_still.fixtures_room)
	{
		if (!lt_still_room(games + fixtures))
			return FALSE;
		fixtures = dynamic_lights_fixtures_survey(lt_still.fixtures, lt_still.fixture_keys, lt_still.fixture_objects,
			lt_still.fixtures_room);
		if (fixtures > lt_still.fixtures_room)
			fixtures = lt_still.fixtures_room;
	}
	if (!lt_still_room(games + fixtures))
		return FALSE;
	for (index = 0; index < (int)fixtures; index++)
	{
		lt_gather_one(&lt_still.inputs[games + index], &lt_still.fixtures[index], lt_still.fixture_keys[index],
			lt_still.fixture_objects[index], 0, 0, NULL);
	}
	in.light_count = games + (int)fixtures;
	in.game_count = games;
	lt_gather_visible(lt_still.inputs, in.light_count);
	written = lt_lights_build_cached(&in, lt_still.inputs, lt_still.built, (int)lt_still.built_room, &lt.falloff_cache);
	lt_orthonormalize_spot_frames(lt_still.built, written);
	/* (the still ones, and every fixture's the lightmap holds, whatever the
	game classed it: what the bake's still set takes) */
	lt_still.count = 0;
	for (index = 0; index < written; index++)
	{
		struct xgpu_stream_lt_light *record = &lt_still.built[index];

		if (record->kind != XGPU_LT_LIGHT_POINT && record->kind != XGPU_LT_LIGHT_SPOT &&
			record->kind != XGPU_LT_LIGHT_PANEL)
			continue;
		if (!(record->flags & XGPU_LT_LIGHT_STILL) && (record->id[1] >> 24) != XGPU_LT_LIGHT_SOURCE_FIXTURE)
			continue;
		record->flags |= XGPU_LT_LIGHT_SURVEYED;
		lt_still.records[lt_still.count++] = *record;
	}
	for (index = 0; index < lt_still.count * (int)sizeof(lt_still.records[0]); index++)
		hash = lt_still_mix(hash, ((unsigned char const *)lt_still.records)[index]);
	hash = lt_still_mix(hash, (unsigned int)global_structure_bsp_index);
	if ((hash & 0xffffffu ? hash & 0xffffffu : 1u) != lt_still.generation)
	{
		int came, went;

		lt_still.generation = hash & 0xffffffu ? hash & 0xffffffu : 1u;
		lt_still.next = 0;
		lt_still.burst = 1;
		lt_still_changes(&came, &went);
		platform_log("lt lights: the BSP's still lights: %d (%d the game's, %ld fixtures'; %d came, %d went), "
			"generation %06x", lt_still.count, games, fixtures, came, went, lt_still.generation);
	}
	return TRUE;
}

/* prepare the BSP's still survey and return how many stream records (header + lights)
this frame will append (all still lights on Frame 0 burst of a new BSP/generation,
then LT_STILL_A_FRAME per frame afterwards) */
static int lt_still_prepare(struct lt_inputs const *frame)
{
	void const *scenario = global_scenario_try_and_get();
	int bsp_index = global_structure_bsp_index;
	int enhanced = halo_dynamic_lights_enhanced();
	long now_ticks = game_time_get();
	boolean light_valid = light_data && light_data->valid;
	short light_count = light_valid ? light_data->count : 0;
	short light_actual = light_valid ? light_data->actual_count : 0;
	short light_next_id = light_valid ? light_data->next_identifier : 0;
	short light_free = light_valid ? light_data->first_free_absolute_index : 0;
	boolean obj_valid = object_header_data && object_header_data->valid;
	short obj_count = obj_valid ? object_header_data->count : 0;
	short obj_actual = obj_valid ? object_header_data->actual_count : 0;
	short obj_next_id = obj_valid ? object_header_data->next_identifier : 0;
	short obj_free = obj_valid ? object_header_data->first_free_absolute_index : 0;
	unsigned int fingerprint;
	int share;

	if (scenario != lt_still.cache_scenario)
	{
		lt_still_cache_invalidate();
		lt_still.cache_scenario = scenario;
	}
	if (lt_still.made && lt_still.fp_valid &&
		now_ticks >= lt_still.fp_tick &&
		lt_still.fp_scenario == scenario &&
		lt_still.fp_bsp_index == bsp_index &&
		lt_still.fp_live == frame->live &&
		lt_still.fp_enhanced == enhanced &&
		lt_still.fp_has_falloff == frame->has_falloff &&
		lt_still.fp_light_valid == light_valid &&
		lt_still.fp_light_count == light_count &&
		lt_still.fp_light_actual == light_actual &&
		lt_still.fp_light_next_id == light_next_id &&
		lt_still.fp_light_free == light_free &&
		lt_still.fp_obj_valid == obj_valid &&
		lt_still.fp_obj_count == obj_count &&
		lt_still.fp_obj_actual == obj_actual &&
		lt_still.fp_obj_next_id == obj_next_id &&
		lt_still.fp_obj_free == obj_free)
	{
		lt_still.fp_tick = now_ticks;
		fingerprint = lt_still.fingerprint;
	}
	else
	{
		fingerprint = lt_still_fingerprint(frame);
		lt_still.fp_valid = 1;
		lt_still.fp_scenario = scenario;
		lt_still.fp_bsp_index = bsp_index;
		lt_still.fp_live = frame->live;
		lt_still.fp_enhanced = enhanced;
		lt_still.fp_has_falloff = frame->has_falloff;
		lt_still.fp_tick = now_ticks;
		lt_still.fp_light_valid = light_valid;
		lt_still.fp_light_count = light_count;
		lt_still.fp_light_actual = light_actual;
		lt_still.fp_light_next_id = light_next_id;
		lt_still.fp_light_free = light_free;
		lt_still.fp_obj_valid = obj_valid;
		lt_still.fp_obj_count = obj_count;
		lt_still.fp_obj_actual = obj_actual;
		lt_still.fp_obj_next_id = obj_next_id;
		lt_still.fp_obj_free = obj_free;
	}
	if (!lt_still.made || fingerprint != lt_still.fingerprint)
	{
		boolean cache_hit = FALSE;
		int was_made = lt_still.made;

		if (bsp_index >= 0 && bsp_index < LT_STILL_BSP_CACHE)
		{
			struct lt_still_bsp_entry const *entry = &lt_still.cache[bsp_index];

			if (entry->bsp_index == bsp_index && entry->fingerprint == fingerprint &&
				entry->generation != 0u &&
				(entry->count == 0 ||
					lt_array_room(&lt_still.records, &lt_still.records_room, entry->count, sizeof(*lt_still.records))))
			{
				if (entry->count > 0)
					memcpy(lt_still.records, entry->records, sizeof(lt_still.records[0]) * (size_t)entry->count);
				lt_still.count = entry->count;
				lt_still.generation = entry->generation;
				lt_still.next = 0;
				lt_still.burst = 1;
				lt_still.made = 1;
				lt_still.fingerprint = fingerprint;
				cache_hit = TRUE;
			}
		}
		if (!cache_hit)
		{
			lt_still.made = 1;
			lt_still.fingerprint = fingerprint;
			if (!was_made)
				lt_still.burst = 1;
			if (lt_still_survey(frame) && bsp_index >= 0 && bsp_index < LT_STILL_BSP_CACHE &&
				lt_still.generation != 0u)
			{
				struct lt_still_bsp_entry *entry = &lt_still.cache[bsp_index];

				if (lt_still.count == 0 ||
					lt_array_room(&entry->records, &entry->room, lt_still.count, sizeof(*entry->records)))
				{
					if (lt_still.count > 0)
						memcpy(entry->records, lt_still.records, sizeof(entry->records[0]) * (size_t)lt_still.count);
					entry->bsp_index = bsp_index;
					entry->fingerprint = fingerprint;
					entry->generation = lt_still.generation;
					entry->count = lt_still.count;
				}
			}
		}
	}
	share = lt_still.count - lt_still.next;
	if (!lt_still.burst && share > LT_STILL_A_FRAME)
		share = LT_STILL_A_FRAME;
	if (share < 0)
		share = 0;
	return share + 1;
}

/* this frame's share of the survey after count records (no more than
maximum): the count with it */
static int lt_still_append(struct xgpu_stream_lt_light *lights, int count, int maximum)
{
	struct xgpu_stream_lt_light *head;
	int share;

	if (count >= maximum)
		return count;
	head = &lights[count++];
	share = lt_still.count - lt_still.next;
	if (!lt_still.burst && share > LT_STILL_A_FRAME)
		share = LT_STILL_A_FRAME;
	if (share > maximum - count)
		share = maximum - count;
	if (share < 0)
		share = 0;
	memset(head, 0, sizeof(*head));
	head->id[0] = (unsigned int)lt_still.next;
	head->id[1] = (unsigned int)XGPU_LT_LIGHT_SOURCE_STILL_SET << 24 | lt_still.generation;
	head->kind = XGPU_LT_LIGHT_STILL_SET;
	head->object = (unsigned int)lt_still.count;
	head->owner = (unsigned int)share;
	head->gel_slot = -1;
	head->gel_tag = -1;
	if (share > 0)
		memcpy(&lights[count], &lt_still.records[lt_still.next], sizeof(lights[0]) * (size_t)share);
	count += share;
	lt_still.next = lt_still.count ? (lt_still.next + share) % lt_still.count : 0;
	if (lt_still.burst && (!lt_still.count || lt_still.next == 0))
		lt_still.burst = 0;
	return count;
}

/* ---------- the dump */

static void lt_dump_vector(FILE *file, char const *name, float const *v)
{
	fprintf(file, ",\"%s\":[%.6g,%.6g,%.6g]", name, (double)v[0], (double)v[1], (double)v[2]);
}

static void lt_dump(int count, int window)
{
	static char const *const kinds[] = { "point", "spot", "panel", "directional" };
	static char const *const sources[] = { "frame", "own", "own", "own", "game", "copy", "sun", "frame",
		"emitter", "fixture", "still_set", "effect" };
	int index;

	if (!lt.dump_path[0])
		return;
	if (!lt.dump)
	{
		lt.dump = fopen(lt.dump_path, "w");
		if (!lt.dump)
		{
			platform_log("lt lights: %s could not be written", lt.dump_path);
			lt.dump_path[0] = 0;
			return;
		}
	}
	fprintf(lt.dump, "{\"frame\":%u,\"tick\":%ld,\"tick_fraction\":%.4f,\"window\":%d,\"count\":%d,\"lights\":[",
		lt.frame, (long)game_time_get(), (double)game_time_get_tick_fraction(), window, count);
	for (index = 0; index < count; index++)
	{
		struct xgpu_stream_lt_light const *light = &lt.lights[index];
		char const *tag = light->gel_tag != -1 ? tag_get_name(light->gel_tag) : NULL;
		unsigned int source = light->id[1] >> 24;
		int placed = (light->flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT) != 0;

		fprintf(lt.dump, "%s{\"id\":\"%08x%08x\",\"source\":\"%s\",\"kind\":\"%s\",\"flags\":%u,\"object\":%d,"
			"\"owner\":%u", index ? "," : "", light->id[1], light->id[0],
			source < sizeof(sources) / sizeof(sources[0]) ? sources[source] : "?",
			light->kind < 4 ? kinds[light->kind] : "?", light->flags, (int)light->object, light->owner);
		lt_dump_vector(lt.dump, "position", light->position);
		lt_dump_vector(lt.dump, "emitter", light->emitter);
		lt_dump_vector(lt.dump, "direction", light->forward);
		lt_dump_vector(lt.dump, "up", light->up);
		lt_dump_vector(lt.dump, "left", light->left);
		lt_dump_vector(lt.dump, "color", light->color);
		lt_dump_vector(lt.dump, "power", light->power);
		if (placed)
		{
			float raw[3] = { light->fixture_power_r, light->fixture_power_g, light->fixture_power_b };
			float power[3];
			int k;

			for (k = 0; k < 3; k++)
				power[k] = raw[k] * light->power_scale;
			lt_dump_vector(lt.dump, "placement_power", power);
			fprintf(lt.dump, ",\"placement_range\":%.6g", (double)lt_fixture_reach(MAX(raw[0], MAX(raw[1], raw[2]))));
		}
		fprintf(lt.dump, ",\"power_scale\":%.6g,\"emitter_radius\":%.6g,\"radius\":%.6g,\"cone_cosines\":[%.6g,%.6g],"
			"\"angular_diameter\":%.6g,\"spot_specular_radius\":%.6g,\"gel_slot\":%d,\"gel_tag\":%d,\"gel\":\"",
			(double)light->power_scale, (double)light->emitter_radius, (double)light->range, (double)light->cone_inner,
			(double)light->cone_outer, placed ? 0.0 : (double)light->angular_diameter,
			placed ? 0.0 : (double)light->spot_specular_radius,
			light->gel_slot, light->gel_tag);
		for (; tag && *tag; tag++)
			fprintf(lt.dump, *tag == '\\' || *tag == '"' ? "\\%c" : "%c", *tag);
		fprintf(lt.dump, "\"}");
	}
	fprintf(lt.dump, "]}\n");
	fflush(lt.dump);
}

/* the object lamps' part (world_rt.c's world_rt_lamps, world_rt_lamp_sides)
and the camera their choice is by: every lamp where lt_lights_build.c ranks
them, else the first it sends */
static void lt_gather_lamps(struct lt_inputs *in, struct lt_input_lamp *out)
{
	float const (*corners)[9];
	float const (*radiance)[3];
	unsigned long const *owners;
	long lamps = world_rt_lamps(&corners, &radiance, &owners), index, taken;
	unsigned char const *sides = world_rt_lamp_sides();

	in->camera[0] = render.camera.position.x;
	in->camera[1] = render.camera.position.y;
	in->camera[2] = render.camera.position.z;
	in->lamps_in_world = (int)lamps;
	in->has_sides = sides != NULL;
	taken = lamps <= lt.lamps_room ? lamps : lt.lamps_room;
	for (index = 0; index < taken; index++)
	{
		memcpy(out[index].corners, corners[index], sizeof(out[index].corners));
		memcpy(out[index].radiance, radiance[index], sizeof(out[index].radiance));
		out[index].owner = (unsigned int)owners[index];
		out[index].sides = sides ? sides[index] : 0;
	}
	in->lamp_count = (int)taken;
}

typedef char lt_lamp_additive_assert[WORLD_RT_LAMP_ADDITIVE == 4 ? 1 : -1];

/* ---------- the glowing particles

A particle that adds light to the frame (its shader's framebuffer blend add,
3, or alpha-multiply-add, 7: render_sprite.c's) or is self-illuminated and
alpha blended (its definition's flag 9, render_particles.c's emitter: what it
shows is its own light) is light: two lamps of the frame's (world_rt.c's
object lamps' kind, glowing toward both sides), its sprite as drawn, a
square two particle radii wide (the sprite's width is the particle's
diameter: render_particles.c's scale, 2r x the definition's 1 / width)
facing the camera, its radiance what it adds as drawn, linear
(lt_light_colour.h): its colour^2.2 by its fade^2.2 (the draw's, by its age:
render_particles.c's) by its sprite's mean texel^2.2 (alpha-multiply-add:
each texel by its alpha first; self-illuminated and alpha blended: by its
coverage, the texel's alpha by the colour's and the fade, instead of the
fade^2.2). The other particles (smoke, dust, debris) reflect light and are
not light. A particle on a first-person weapon is the view model's (its
third-person twin is the light); an effect with a light of its own lights by
that light (its particles its emitter's size: lt_gather_visible), not by its
particles again. */
#define LT_PARTICLE_BLEND_ALPHA 0
#define LT_PARTICLE_BLEND_ADD 3
#define LT_PARTICLE_BLEND_ALPHA_MULTIPLY_ADD 7
#define LT_PARTICLE_SELF_ILLUMINATED_BIT 9
#define LT_PARTICLE_ATTACHED_TO_LOCAL_PLAYER_BIT 6
/* the sprites' means kept (a map's), and the texels a sprite's mean reads at
most each way of its bitmap */
#define LT_SPRITE_MEANS 512
#define LT_SPRITE_TEXELS 64

static struct
{
	long bitmap_group;
	short sequence, sprite;
	int mode;
	float mean[3];
} lt_sprite_means[LT_SPRITE_MEANS];
static int lt_sprite_mean_count;

static void lt_attached_cache_invalidate(void);
static void lt_looping_glow_cache_invalidate(void);

void lt_lights_particles_new_map(void)
{
	lt_sprite_mean_count = 0;
	lt_still_cache_invalidate();
	lt_still.made = 0;
	lt_attached_cache_invalidate();
	lt_looping_glow_cache_invalidate();
}

/* how a particle's definition glows: its blend (LT_PARTICLE_BLEND_*), -1
not at all */
static int lt_particle_glow(struct particle_definition const *definition)
{
	int blend = definition->shader.framebuffer_blend_function;

	if (blend == LT_PARTICLE_BLEND_ADD || blend == LT_PARTICLE_BLEND_ALPHA_MULTIPLY_ADD)
		return blend;
	if (blend == LT_PARTICLE_BLEND_ALPHA && TEST_FLAG(definition->flags, LT_PARTICLE_SELF_ILLUMINATED_BIT))
		return blend;
	return -1;
}

/* a sprite's mean texel^2.2 as mode weighs it (above), kept; FALSE where
its bitmap cannot be read. A sprite below 0 is frame -1 - sprite of the
sequence, its whole bitmap (a contrail's: render_contrails.c's
bitmap_group_get_bitmap_from_sequence) */
static boolean lt_sprite_mean(long bitmap_group, short sequence_index, short sprite_index, int mode, float mean[3])
{
	struct bitmap_group *group;
	struct bitmap_group_sequence const *sequence;
	struct bitmap_group_sprite const *sprite;
	struct world_rt_source_map map;
	unsigned long *texels, width = 0, height = 0, x, y, x0, x1, y0, y1, count = 0;
	double sum[3] = { 0.0, 0.0, 0.0 };
	int index, channel;

	for (index = 0; index < lt_sprite_mean_count; index++)
	{
		if (lt_sprite_means[index].bitmap_group == bitmap_group && lt_sprite_means[index].sequence == sequence_index &&
			lt_sprite_means[index].sprite == sprite_index && lt_sprite_means[index].mode == mode)
		{
			memcpy(mean, lt_sprite_means[index].mean, sizeof(lt_sprite_means[index].mean));
			return TRUE;
		}
	}
	if (bitmap_group == NONE || !(group = bitmap_group_get(bitmap_group)) || sequence_index < 0 ||
		sequence_index >= group->sequences.count)
		return FALSE;
	sequence = TAG_BLOCK_GET_ELEMENT(&group->sequences, sequence_index, struct bitmap_group_sequence);
	if (sprite_index < 0)
	{
		short frame = (short)(-1 - sprite_index);

		if (sequence->first_bitmap_index == NONE || frame >= sequence->bitmap_count)
			return FALSE;
		sprite = NULL;
		map.index = (short)(sequence->first_bitmap_index + frame);
	}
	else
	{
		if (sprite_index >= sequence->sprites.count)
			return FALSE;
		sprite = TAG_BLOCK_GET_ELEMENT(&sequence->sprites, sprite_index, struct bitmap_group_sprite);
		map.index = sprite->bitmap_index;
	}
	map.bitmap = bitmap_group;
	texels = world_rt_source_texels(&map, LT_SPRITE_TEXELS, &width, &height);
	if (!texels || !width || !height)
	{
		world_rt_source_texels_free(texels);
		return FALSE;
	}
	x0 = sprite ? (unsigned long)MAX(0.0f, floorf(sprite->bounds.x0 * (float)width)) : 0;
	x1 = sprite ? (unsigned long)MIN((float)width, ceilf(sprite->bounds.x1 * (float)width)) : width;
	y0 = sprite ? (unsigned long)MAX(0.0f, floorf(sprite->bounds.y0 * (float)height)) : 0;
	y1 = sprite ? (unsigned long)MIN((float)height, ceilf(sprite->bounds.y1 * (float)height)) : height;
	for (y = y0; y < y1; y++)
	{
		for (x = x0; x < x1; x++)
		{
			unsigned long texel = texels[y * width + x];
			float alpha = (float)((texel >> 24) & 0xFF) / 255.0f;

			for (channel = 0; channel < 3; channel++)
			{
				float value = (float)((texel >> (16 - 8 * channel)) & 0xFF) / 255.0f;

				sum[channel] += mode == LT_PARTICLE_BLEND_ALPHA_MULTIPLY_ADD ? lt_image_linear(value * alpha) :
					mode == LT_PARTICLE_BLEND_ALPHA ? lt_image_linear(value) * alpha : lt_image_linear(value);
			}
			count++;
		}
	}
	world_rt_source_texels_free(texels);
	for (channel = 0; channel < 3; channel++)
		mean[channel] = count ? (float)(sum[channel] / (double)count) : 0.0f;
	if (lt_sprite_mean_count < LT_SPRITE_MEANS)
	{
		index = lt_sprite_mean_count++;
		lt_sprite_means[index].bitmap_group = bitmap_group;
		lt_sprite_means[index].sequence = sequence_index;
		lt_sprite_means[index].sprite = sprite_index;
		lt_sprite_means[index].mode = mode;
		memcpy(lt_sprite_means[index].mean, mean, sizeof(lt_sprite_means[index].mean));
	}
	return TRUE;
}

/* a particle's place as drawn (render_particles.c's render_particle_place):
FALSE where the object it is on is gone */
static boolean lt_particle_place(struct particle_datum const *particle, real_point3d *position)
{
	if (particle->object_index == NONE)
	{
		*position = particle->position;
		return TRUE;
	}
	if (!object_try_and_get(particle->object_index))
		return FALSE;
	matrix4x3_transform_point(object_get_node_matrix(particle->object_index, particle->node_index), &particle->position,
		position);
	return TRUE;
}

/* the effect a particle was made by (lt_lights_effect_particle), NONE none */
static long lt_particle_effect(long particle_index)
{
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(particle_index);

	if (absolute >= HALO_PORT_MAXIMUM_PARTICLES || lt_effects.particles[absolute][0] != particle_index)
		return NONE;
	return lt_effects.particles[absolute][1];
}

int lt_lights_effect_glows(long effect_index)
{
	long particle_index;

	if (effect_index == NONE || !particle_data || !lt_lights_pass_on() || !effects_port_one_time(effect_index))
		return FALSE;
	for (particle_index = data_next_index(particle_data, NONE); particle_index != NONE;
		particle_index = data_next_index(particle_data, particle_index))
	{
		struct particle_datum const *particle = particle_get(particle_index);

		if (lt_particle_effect(particle_index) == effect_index &&
			lt_particle_glow(particle_definition_get(particle->definition_index)) >= 0)
			return TRUE;
	}
	return FALSE;
}

/* the glowing particles' lamps after the inputs' lamps (room in all), two
triangles each, counted in the inputs; lights: the frame's lights (an
effect with a light of its own is lit by it) */
/* a glowing particle's light as drawn (above): its place, its radius and its
radiance (linear); FALSE where it is no light */
static boolean lt_particle_light(long particle_index, real_point3d *position, real *radius, float radiance[3])
{
	struct particle_datum const *particle = particle_get(particle_index);
	struct particle_definition const *definition = particle_definition_get(particle->definition_index);
	int mode = lt_particle_glow(definition), channel;
	float mean[3], colour[3], fade = 1.0f, remaining = particle->lifespan - particle->age, weight;

	*radius = particle_get_radius(particle_index);
	if (mode < 0 || TEST_FLAG(particle->flags, LT_PARTICLE_ATTACHED_TO_LOCAL_PLAYER_BIT) || !(*radius > 0.0f))
		return FALSE;
	if (!lt_particle_place(particle, position) ||
		!lt_sprite_mean(definition->bitmap.index, particle->sequence_index, particle->frame_index, mode, mean))
		return FALSE;
	/* (the draw's fade: render_particles.c's) */
	if (definition->fade_in_time > 0.0f && particle->age < definition->fade_in_time)
		fade = particle->age / definition->fade_in_time;
	if (definition->fade_out_time > 0.0f && remaining < definition->fade_out_time)
		fade *= remaining / definition->fade_out_time;
	colour[0] = particle->color.rgb.red;
	colour[1] = particle->color.rgb.green;
	colour[2] = particle->color.rgb.blue;
	lt_light_colour_drawn(colour, colour);
	weight = mode == LT_PARTICLE_BLEND_ALPHA ? particle->color.alpha * fade : lt_image_linear(fade);
	for (channel = 0; channel < 3; channel++)
		radiance[channel] = colour[channel] * mean[channel] * weight;
	return lt_light_luminance(radiance) > 0.0f;
}

static void lt_gather_particle_lamps(struct lt_inputs *in, struct lt_input_lamp *out, long room,
	struct lt_input_light const *lights)
{
	static long *lit, lit_room;
	real_vector3d left, up;
	long particle_index, count = in->lamp_count, lit_count = 0, index;

	if (!particle_data || !particle_data->valid || particle_data->actual_count <= 0 ||
		in->lamp_count != in->lamps_in_world ||
		!lt_array_room(&lit, &lit_room, in->light_count, sizeof(*lit)))
		return;
	for (index = 0; index < in->light_count; index++)
	{
		long effect = lt_light_effect(((unsigned long long)lights[index].key[1] << 32) | lights[index].key[0]);

		if (effect != NONE && lt_light_suppresses_particles(&lights[index]))
			lit[lit_count++] = effect;
	}
	cross_product3d(&render.camera.up, &render.camera.forward, &left);
	normalize3d(&left);
	cross_product3d(&render.camera.forward, &left, &up);
	normalize3d(&up);
	for (particle_index = data_next_index(particle_data, NONE); particle_index != NONE && count + 2 <= room;
		particle_index = data_next_index(particle_data, particle_index))
	{
		int triangle;
		long effect = lt_particle_effect(particle_index);
		float radiance[3];
		real radius;
		real_point3d position;

		for (index = 0; effect != NONE && index < lit_count && lit[index] != effect; index++)
			;
		if (effect != NONE && index < lit_count)
			continue;
		if (!lt_particle_light(particle_index, &position, &radius, radiance))
			continue;
		for (triangle = 0; triangle < 2; triangle++)
		{
			/* (the square's corners: -left -up, +left -up, +left +up; then
			-left -up, +left +up, -left +up) */
			static float const signs[2][3][2] =
				{ { { -1, -1 }, { 1, -1 }, { 1, 1 } }, { { -1, -1 }, { 1, 1 }, { -1, 1 } } };
			struct lt_input_lamp *lamp = &out[count++];
			int corner;

			for (corner = 0; corner < 3; corner++)
			{
				float a = signs[triangle][corner][0] * radius, b = signs[triangle][corner][1] * radius;

				lamp->corners[3 * corner] = position.x + a * left.i + b * up.i;
				lamp->corners[3 * corner + 1] = position.y + a * left.j + b * up.j;
				lamp->corners[3 * corner + 2] = position.z + a * left.k + b * up.k;
			}
			memcpy(lamp->radiance, radiance, sizeof(radiance));
			/* (on no object: every surface shadows it, the level's too; not an
			additive part's, whose own object alone is left out) */
			lamp->owner = 0;
			lamp->sides = 2;
		}
	}
	in->lamps_in_world += (int)(count - in->lamp_count);
	in->lamp_count = (int)count;
}

/* ---------- the glowing particle systems and contrails

As the glowing particles (above), from their own data as drawn: a particle
system's particle (particle_systems.c's particle_system_render) a sprite
of its state's bitmap, its width and height its sprite's bounds by its
bitmap's size by its scale (render_sprite.c's build_sprite_compute_scale),
its colour its state's (blended toward its transition's as the draw does),
facing the camera; drawn twice in a transition between unlike states, each
by its weight as the fade. Its blend add or alpha-multiply-add: light (an
alpha blended one is lit by its system's light, never light). A contrail
(render_contrails.c's render_contrail): each segment between two of its
points a quad as wide as the points' widths, along the segment and across
it toward the camera, its radiance the mean of its two points' (each
point's colour, its state's toward the next as the draw blends them, by
its object's change colour), by its vertex alpha as the fade (its ends' 0
where its definition fades them), by its bitmap frame's mean texel^2.2; its
shader's blend add or alpha-multiply-add (the shader's word after its
flags, at 0x2A as shader_effect's). The fade by the angle the camera sees a
sprite or ribbon at (framebuffer_fade_mode) is the view's, not the light's,
and is left out. */
#define LT_CONTRAIL_STATE_WIDTH_BIT 4
#define LT_CONTRAIL_STATE_COLOR_BIT 5
#define LT_CONTRAIL_POINT_TRANSITIONING_BIT 1
#define LT_CONTRAIL_FIRST_POINT_UNFADED_BIT 2
#define LT_CONTRAIL_LAST_POINT_UNFADED_BIT 3
#define LT_CONTRAIL_INSTANCES 4

/* a glowing blend (add, alpha-multiply-add): itself, -1 none */
static int lt_glowing_blend(int blend)
{
	return blend == LT_PARTICLE_BLEND_ADD || blend == LT_PARTICLE_BLEND_ALPHA_MULTIPLY_ADD ? blend : -1;
}

/* a quad's two lamps (corners a, b, c, d in turn), glowing toward both
sides, on no object (every surface shadows them): the count after */
static long lt_lamp_quad(struct lt_input_lamp *out, long count, real_point3d const corners[4], float const radiance[3])
{
	static int const order[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
	int triangle, corner;

	for (triangle = 0; triangle < 2; triangle++)
	{
		struct lt_input_lamp *lamp = &out[count++];

		for (corner = 0; corner < 3; corner++)
		{
			real_point3d const *point = &corners[order[triangle][corner]];

			lamp->corners[3 * corner] = point->x;
			lamp->corners[3 * corner + 1] = point->y;
			lamp->corners[3 * corner + 2] = point->z;
		}
		memcpy(lamp->radiance, radiance, sizeof(lamp->radiance));
		lamp->owner = 0;
		lamp->sides = 2;
	}
	return count;
}

/* point + scale x direction */
static void lt_point_along(real_point3d const *point, real_vector3d const *direction, real scale, real_point3d *out)
{
	out->x = point->x + scale * direction->i;
	out->y = point->y + scale * direction->j;
	out->z = point->z + scale * direction->k;
}

/* the camera's left and up */
static void lt_camera_axes(real_vector3d *left, real_vector3d *up)
{
	cross_product3d(&render.camera.up, &render.camera.forward, left);
	normalize3d(left);
	cross_product3d(&render.camera.forward, left, up);
	normalize3d(up);
}

/* a draw's glow: its radiance (linear) and its sprite's half width and
height (world units); FALSE where it is no light */
static boolean lt_system_glow(struct lt_system_draw const *draw, float radiance[3], real *half_width,
	real *half_height)
{
	struct particle_system_type_particle_state const *state = draw->state;
	int blend = lt_glowing_blend(state->shader.framebuffer_blend_function), channel;
	struct bitmap_group *group;
	struct bitmap_group_sequence const *sequence;
	struct bitmap_group_sprite const *sprite;
	struct bitmap_data const *bitmap;
	float mean[3], linear[3], rgb[3], fade;

	if (blend < 0 || !(draw->weight > 0.0f) || state->bitmaps.index == NONE ||
		!(group = bitmap_group_get(state->bitmaps.index)) || !VALID_INDEX(state->sequence_index, group->sequences.count))
		return FALSE;
	sequence = TAG_BLOCK_GET_ELEMENT(&group->sequences, state->sequence_index, struct bitmap_group_sequence);
	if (draw->sprite_index < 0 || draw->sprite_index >= sequence->sprites.count)
		return FALSE;
	sprite = TAG_BLOCK_GET_ELEMENT(&sequence->sprites, draw->sprite_index, struct bitmap_group_sprite);
	if (!VALID_INDEX(sprite->bitmap_index, group->bitmaps.count))
		return FALSE;
	bitmap = TAG_BLOCK_GET_ELEMENT(&group->bitmaps, sprite->bitmap_index, struct bitmap_data);
	if (!lt_sprite_mean(state->bitmaps.index, state->sequence_index, draw->sprite_index, blend, mean))
		return FALSE;
	rgb[0] = draw->colour.rgb.red;
	rgb[1] = draw->colour.rgb.green;
	rgb[2] = draw->colour.rgb.blue;
	lt_light_colour_drawn(rgb, linear);
	fade = lt_image_linear(draw->weight);
	for (channel = 0; channel < 3; channel++)
		radiance[channel] = linear[channel] * mean[channel] * fade;
	*half_width = 0.5f * (sprite->bounds.x1 - sprite->bounds.x0) * (real)bitmap->width * draw->scale;
	*half_height = 0.5f * (sprite->bounds.y1 - sprite->bounds.y0) * (real)bitmap->height * draw->scale;
	return lt_light_luminance(radiance) > 0.0f && *half_width > 0.0f && *half_height > 0.0f;
}

/* a draw's lamps, facing the camera (left, up), after count */
static long lt_system_sprite(struct lt_input_lamp *out, long count, struct lt_system_draw const *draw,
	real_vector3d const *left, real_vector3d const *up)
{
	float radiance[3];
	real half_width, half_height;
	real_point3d corners[4];
	int corner;

	if (!lt_system_glow(draw, radiance, &half_width, &half_height))
		return count;
	for (corner = 0; corner < 4; corner++)
	{
		/* (-left -up, +left -up, +left +up, -left +up) */
		real a = (corner == 1 || corner == 2 ? 1.0f : -1.0f) * half_width;
		real b = (corner >= 2 ? 1.0f : -1.0f) * half_height;

		corners[corner].x = draw->position->x + a * left->i + b * up->i;
		corners[corner].y = draw->position->y + a * left->j + b * up->j;
		corners[corner].z = draw->position->z + a * left->k + b * up->k;
	}
	return lt_lamp_quad(out, count, corners, radiance);
}

/* a system's particle's draws as particle_system_render draws it: none, one,
or two (a transition between unlike states, each by its weight as the
fade): their count */
static int lt_system_particle_draws(struct particle_system_type const *type_definition, struct particle_type const *type,
	struct ps_particle_datum const *particle, struct lt_system_draw draws[2])
{
	struct particle_system_type_particle_state const *state, *transition = NULL;
	struct particle_system_type_particle_state_interpolated_randomized_variables const *multipliers =
		&type->variables.particle_state_randomized_multipliers;
	real state_weight = 1.0f, transition_weight = 0.0f, scale;
	real_argb_color colour;
	short sprite_index;
	struct bitmap_group *group;
	int count = 0, k;

	if (!particle->valid || !VALID_INDEX(particle->state_index, type_definition->particle_states.count) ||
		particle->sprite_index < 0.0f)
		return 0;
	state = TAG_BLOCK_GET_ELEMENT(&type_definition->particle_states, particle->state_index,
		struct particle_system_type_particle_state);
	scale = particle->randomized_variables.scale;
	colour = particle->randomized_variables.color;
	if (particle->transition_state_index != NONE &&
		VALID_INDEX(particle->transition_state_index, type_definition->particle_states.count))
	{
		transition = TAG_BLOCK_GET_ELEMENT(&type_definition->particle_states, particle->transition_state_index,
			struct particle_system_type_particle_state);
		state_weight = particle->state_length > 0.0f ? particle->time_left_in_state / particle->state_length : 0.0f;
		state_weight = state_weight < 0.0f ? 0.0f : state_weight > 1.0f ? 1.0f : state_weight;
		transition_weight = 1.0f - state_weight;
		scale = particle->transition_randomized_variables.scale * transition_weight + scale * state_weight;
		colour.alpha = particle->transition_randomized_variables.color.alpha * transition_weight +
			colour.alpha * state_weight;
		colour.rgb.red = particle->transition_randomized_variables.color.red * transition_weight +
			colour.rgb.red * state_weight;
		colour.rgb.green = particle->transition_randomized_variables.color.green * transition_weight +
			colour.rgb.green * state_weight;
		colour.rgb.blue = particle->transition_randomized_variables.color.blue * transition_weight +
			colour.rgb.blue * state_weight;
		/* (one draw where the two states draw alike) */
		if (state->shader.framebuffer_blend_function == transition->shader.framebuffer_blend_function &&
			state->shader.primary_map_flags == transition->shader.primary_map_flags &&
			state->sequence_index == transition->sequence_index)
		{
			state_weight = 1.0f;
			transition_weight = 0.0f;
		}
	}
	scale *= multipliers->scale;
	colour.alpha *= multipliers->color.alpha;
	colour.rgb.red *= multipliers->color.red;
	colour.rgb.green *= multipliers->color.green;
	colour.rgb.blue *= multipliers->color.blue;
	/* (its sprite: the draw's, of the state's sequence) */
	if (state->bitmaps.index == NONE || !(group = bitmap_group_get(state->bitmaps.index)) ||
		!VALID_INDEX(state->sequence_index, group->sequences.count))
		return 0;
	{
		short sprites = (short)TAG_BLOCK_GET_ELEMENT(&group->sequences, state->sequence_index,
			struct bitmap_group_sequence)->sprites.count;

		if (sprites <= 0)
			return 0;
		sprite_index = (short)((short)particle->sprite_index % sprites);
		if (sprite_index < 0)
			sprite_index += sprites;
	}
	if (state_weight > 0.01f)
	{
		draws[count].state = state;
		draws[count].weight = state_weight;
		count++;
	}
	if (transition && transition_weight > 0.01f)
	{
		draws[count].state = transition;
		draws[count].weight = transition_weight;
		count++;
	}
	for (k = 0; k < count; k++)
	{
		draws[k].sprite_index = sprite_index;
		draws[k].scale = scale;
		draws[k].colour = colour;
		draws[k].position = &particle->position;
	}
	return count;
}

/* the glowing particle systems' particles' lamps after the inputs' (room
in all), counted in the inputs; a system an effect with a light made (an
explosion's fireball: lt_lights_effect_particle_system) is that light's
emitter (lt_gather_visible), not lamps too, as such an effect's particles
are not (lt_gather_particle_lamps) */
static void lt_gather_system_lamps(struct lt_inputs *in, struct lt_input_lamp *out, long room,
	struct lt_input_light const *lights)
{
	real_vector3d left, up;
	long system_index, count = in->lamp_count;

	if (!particle_systems || !particle_systems->valid || particle_systems->actual_count <= 0 ||
		!system_particles || !system_particles->valid || system_particles->actual_count <= 0 ||
		in->lamp_count != in->lamps_in_world)
		return;
	lt_camera_axes(&left, &up);
	for (system_index = data_next_index(particle_systems, NONE); system_index != NONE && count + 4 <= room;
		system_index = data_next_index(particle_systems, system_index))
	{
		struct particle_system_datum *system = particle_system_get(system_index);
		struct particle_system_definition *definition = particle_system_definition_get(system->definition_index);
		short type_index;

		if (lt_effect_lit(lt_system_effect(system_index), lights, in->light_count))
			continue;
		for (type_index = 0; type_index < definition->types.count && type_index < MAXIMUM_PARTICLE_SYSTEM_TYPES_PER_SYSTEM;
			type_index++)
		{
			struct particle_system_type const *type_definition =
				TAG_BLOCK_GET_ELEMENT(&definition->types, type_index, struct particle_system_type);
			struct particle_type const *type = &system->types[type_index];
			short particle_index = (short)type->first_particle_index;

			if (type->state_index == NONE || TEST_FLAG(type_definition->flags, _particle_system_type_disabled_bit))
				continue;
			for (; particle_index != NONE && count + 4 <= room;
				particle_index = (short)ps_particle_get(particle_index)->next_particle_index)
			{
				struct lt_system_draw draws[2];
				int draw_count = lt_system_particle_draws(type_definition, type, ps_particle_get(particle_index), draws),
					draw;

				for (draw = 0; draw < draw_count; draw++)
					count = lt_system_sprite(out, count, &draws[draw], &left, &up);
			}
		}
	}
	in->lamps_in_world += (int)(count - in->lamp_count);
	in->lamp_count = (int)count;
}

/* a contrail point's colour (as drawn, 0 to 1) and width, as
render_contrail has them */
static void lt_contrail_point(struct contrail_datum const *contrail, struct contrail_definition const *definition,
	struct contrail_point_datum const *point, real_argb_color *colour, real *width)
{
	struct contrail_point_state const *state =
		TAG_BLOCK_GET_ELEMENT(&definition->states, point->state_index, struct contrail_point_state);
	real scale = TEST_FLAG(state->scale_flags, LT_CONTRAIL_STATE_COLOR_BIT) ? point->density : 1.0f;

	*width = state->width * (TEST_FLAG(state->scale_flags, LT_CONTRAIL_STATE_WIDTH_BIT) ? point->density : 1.0f);
	colour->alpha = (state->color_upper_bound.alpha - state->color_lower_bound.alpha) * scale +
		state->color_lower_bound.alpha;
	colour->rgb.red = (state->color_upper_bound.red - state->color_lower_bound.red) * scale + state->color_lower_bound.red;
	colour->rgb.green = (state->color_upper_bound.green - state->color_lower_bound.green) * scale +
		state->color_lower_bound.green;
	colour->rgb.blue = (state->color_upper_bound.blue - state->color_lower_bound.blue) * scale +
		state->color_lower_bound.blue;
	if (TEST_FLAG(point->flags, LT_CONTRAIL_POINT_TRANSITIONING_BIT) &&
		VALID_INDEX(point->state_index + 1, definition->states.count))
	{
		struct contrail_point_state const *next =
			TAG_BLOCK_GET_ELEMENT(&definition->states, point->state_index + 1, struct contrail_point_state);
		real next_scale = TEST_FLAG(next->scale_flags, LT_CONTRAIL_STATE_COLOR_BIT) ? point->density : 1.0f;
		real next_width = next->width * (TEST_FLAG(next->scale_flags, LT_CONTRAIL_STATE_WIDTH_BIT) ? point->density : 1.0f);
		real t = point->time;

		*width = (next_width - *width) * t + *width;
		colour->alpha = ((next->color_upper_bound.alpha - next->color_lower_bound.alpha) * next_scale +
			next->color_lower_bound.alpha - colour->alpha) * t + colour->alpha;
		colour->rgb.red = ((next->color_upper_bound.red - next->color_lower_bound.red) * next_scale +
			next->color_lower_bound.red - colour->rgb.red) * t + colour->rgb.red;
		colour->rgb.green = ((next->color_upper_bound.green - next->color_lower_bound.green) * next_scale +
			next->color_lower_bound.green - colour->rgb.green) * t + colour->rgb.green;
		colour->rgb.blue = ((next->color_upper_bound.blue - next->color_lower_bound.blue) * next_scale +
			next->color_lower_bound.blue - colour->rgb.blue) * t + colour->rgb.blue;
	}
	/* (its object's change colour, where its attachment names one) */
	if (contrail->object_index != NONE && object_try_and_get(contrail->object_index))
	{
		struct object_datum const *object = object_get(contrail->object_index);
		struct object_definition const *object_definition = object_definition_get(object->definition_index);

		if (VALID_INDEX(contrail->attachment_index, object_definition->object.attachments.count))
		{
			struct object_attachment_definition const *attachment = TAG_BLOCK_GET_ELEMENT(
				&object_definition->object.attachments, contrail->attachment_index, struct object_attachment_definition);
			short change = attachment->change_color_reference - 1;

			if (change != NONE && VALID_INDEX(change, NUMBER_OF_OBJECT_CHANGE_COLORS))
			{
				colour->rgb.red *= object->object.outgoing_change_colors[change].red;
				colour->rgb.green *= object->object.outgoing_change_colors[change].green;
				colour->rgb.blue *= object->object.outgoing_change_colors[change].blue;
			}
		}
	}
	colour->alpha = colour->alpha < 0.0f ? 0.0f : colour->alpha > 1.0f ? 1.0f : colour->alpha;
	*width *= 0.5f;
}

/* a contrail's shader's framebuffer blend (shader_effect's place: the word
after its flags) */
static int lt_contrail_blend(struct contrail_definition const *definition)
{
	short blend;

	memcpy(&blend, definition->shader.reserved28 + 2, sizeof(blend));
	return blend;
}

/* the glowing contrails' lamps after the inputs' (room in all), counted in
the inputs */
static void lt_gather_contrail_lamps(struct lt_inputs *in, struct lt_input_lamp *out, long room)
{
	long contrail_index, count = in->lamp_count;

	if (!contrail_data || !contrail_data->valid || contrail_data->actual_count <= 0 ||
		!contrail_point_data || !contrail_point_data->valid || contrail_point_data->actual_count <= 0 ||
		in->lamp_count != in->lamps_in_world)
		return;
	for (contrail_index = data_next_index(contrail_data, NONE); contrail_index != NONE && count + 2 <= room;
		contrail_index = data_next_index(contrail_data, contrail_index))
	{
		struct contrail_datum const *contrail = datum_get(contrail_data, contrail_index);
		struct contrail_definition const *definition = contrail_definition_get(contrail->definition_index);
		int blend = lt_glowing_blend(lt_contrail_blend(definition)), instance;
		float mean[3];

		if (blend < 0 || !lt_sprite_mean(definition->bitmap.index, contrail->sequence_index,
			(short)(-1 - contrail->frame_index), blend, mean))
			continue;
		for (instance = 0; instance < LT_CONTRAIL_INSTANCES; instance++)
		{
			long point_index = contrail->first_contrail_point_indices[instance];
			short points = contrail->contrail_point_counts[instance], number = 0;
			struct contrail_point_datum const *before = NULL;
			real_argb_color before_colour;
			real before_width = 0.0f;

			for (; point_index != NONE && count + 2 <= room; number++)
			{
				struct contrail_point_datum const *point = datum_get(contrail_point_data, point_index);
				real_argb_color colour;
				real width;

				lt_contrail_point(contrail, definition, point, &colour, &width);
				/* (its ends faded out, as its definition has them) */
				if ((number == 0 && !TEST_FLAG(definition->flags, LT_CONTRAIL_FIRST_POINT_UNFADED_BIT)) ||
					(number == points - 1 && !TEST_FLAG(definition->flags, LT_CONTRAIL_LAST_POINT_UNFADED_BIT)))
					colour.alpha = 0.0f;
				if (before)
				{
					real_vector3d along, to_camera, across;
					real_point3d middle, corners[4];
					float radiance[3];
					int channel;

					vector_from_points3d(&before->position, &point->position, &along);
					middle.x = 0.5f * (before->position.x + point->position.x);
					middle.y = 0.5f * (before->position.y + point->position.y);
					middle.z = 0.5f * (before->position.z + point->position.z);
					vector_from_points3d(&middle, &render.camera.position, &to_camera);
					cross_product3d(&along, &to_camera, &across);
					if (normalize3d(&across) > 0.0f)
					{
						for (channel = 0; channel < 3; channel++)
							radiance[channel] = 0.5f * (lt_image_linear((&before_colour.rgb.red)[channel]) *
								lt_image_linear(before_colour.alpha) + lt_image_linear((&colour.rgb.red)[channel]) *
								lt_image_linear(colour.alpha)) * mean[channel];
						lt_point_along(&before->position, &across, -before_width, &corners[0]);
						lt_point_along(&before->position, &across, before_width, &corners[1]);
						lt_point_along(&point->position, &across, width, &corners[2]);
						lt_point_along(&point->position, &across, -width, &corners[3]);
						if (lt_light_luminance(radiance) > 0.0f)
							count = lt_lamp_quad(out, count, corners, radiance);
					}
				}
				before = point;
				before_colour = colour;
				before_width = width;
				point_index = point->next_contrail_point_index;
			}
		}
	}
	in->lamps_in_world += (int)(count - in->lamp_count);
	in->lamp_count = (int)count;
}

/* ---------- the glows of effects and contrails as lights

An effect's glowing particles and a contrail's glowing ribbon light their
surroundings, as the game draws them, though their tags give them no
light: 345 of the campaign's 373 glowing effects have no light part (the
plasma weapons' impacts, the fuel rods' and the Wraith mortar's blasts, a
needle bursting), and no contrail has one (a Sentinel's beam, a Banshee's
wingtip trails). Their sprites are gathered as lamps above, of no object,
and lane D lights by none of them (#1802: all of them made one light at
their moving middle, which swept the trees' shadows over a30's cliff).
Here each is one light of its own, a glowing sphere
(XGPU_LT_LIGHT_GLOWING_EMITTER, lt/lt2_direct_classic.glsl), with its own
id (XGPU_LT_LIGHT_SOURCE_EFFECT), which lane D takes as a changing light:

- an effect that plays once (effects.c's effects_port_one_time: an impact,
  an explosion; a looping one an object carries is that object's), whose
  glowing particles and particle systems' particles are alive and which has
  no light of its own in the frame's list (its light part's, or an own
  light of light_sources.c's): one light at the effect's own place
  (effects_port_next's first location, kept once the effect is gone while
  its particles live on), never its sprites' moving middle. Its radius the
  sprites' spread about it (lt_visible_add's, a sphere's second moment);
  a place on a wall leaves the sphere's half in the wall, and the sphere's
  light is clipped by each receiver's horizon (Snyder's), so the wall about
  the hit is lit by the half in front of it;
- a contrail: its ribbon cut into LT_GLOW_PIECES pieces at most (one each
  LT_GLOW_PIECE world units), each a sphere at its quads' light-weighted
  middle as wide as half the piece, on the contrail's object (its rays pass
  that object, a projectile's as a projectile's light: a Sentinel's beam).
  None on a projectile that glows itself: its glow is its light (a needle's
  crystal, lane D's object glows), and its trail no second one.

The power, scene-referred as an object's glow's (lane D's
LT2_GLOW_EMISSION, the campaign's lamps' radiance over what they draw): a
sprite of drawn radiance L and area A glows both ways, L A / 2 over the
sphere, so P = EMISSION sum L A / (2 pi) in lt2's units (E / pi = P / d^2),
as lane D's lt2_lamps sums an object's two-sided lamps. Smoothed in time
(LT_GLOW_SMOOTH seconds, the game's clock: neither the frame rate nor the
tick rate matters), so a sprite born or gone doesn't flicker the light and
a flash too short to see lights nothing much; it fades as its sprites fade,
and the effect's light goes when nothing is left of it. Its reach where its
light falls under LT_GLOW_LEAST (lane D's LT2_LAMP_LEAST), from the light it
has now (a quarter octave up: lane D's cells made again as it crosses one,
not each frame); none past its own sphere, no light.

No budget: every glow that lights is sent, and lane D's grid samples them
as it does every light (none is left out by a count; the table holds
the table grows to as many as glow, and the light list's room with it). An effect
is known by the parts it made (lt_effect_made): an explosion's effect ends
in the tick it makes its parts, which glow on, so its light is theirs, at
the place it made them. A
projectile's trail whose light a world unit is under LT_GLOW_BEAM_LEAST is
no light (a bullet's tracer: a streak too thin and brief to light
anything); a vehicle's (a Banshee's wingtips) or a device's (c20's index
platform) is. Each
light traces its shadows as every changing light does: a hit behind a wall
does not light its far side.

HALO_LT_GLOWS=0 sends none; HALO_LT_GLOWS_LOG=1 logs each second the
lights sent and the strongest. Render-only: nothing the game reads. */
/* (the table's room to start: it doubles as more glow at once; a glow
fading on past its effect's end holds its slot, so no count of effects or
contrails bounds it) */
#define LT_GLOWS_FIRST 512
#define LT_GLOW_PIECES 4
#define LT_GLOW_PIECE 8.0f
#define LT_GLOW_EMISSION 48.0f
#define LT_GLOW_LEAST 1.0e-3f
#define LT_GLOW_RANGE_MOST 64.0f
#define LT_GLOW_SMOOTH 0.05f
/* a projectile's trail's least light a world unit of it (scene-referred
power over its length): a tracer's is about 0.04 (b30's assault rifle,
measured), a Sentinel's beam's, from its tag, about 2.5 times that (twice
as wide, white not yellow) */
#define LT_GLOW_BEAM_LEAST 0.08f

struct lt_glow
{
	/* the effect's or contrail's handle (NONE: a free slot), its kind (0 an
	effect, 1 + n a contrail's nth piece) */
	long handle;
	unsigned int kind;
	/* its place, power (smoothed), radius and reach; a contrail's object
	and that object's ray-traced owner */
	float place[3], power[3], radius, range;
	unsigned int object, owner;
	/* a contrail's on a projectile */
	int projectile;
	/* its tag (the log's) */
	long definition;
	/* this frame's sums: power, the spread's (about the place), a contrail
	piece's light-weighted middle */
	int now_any;
	float now_power[3];
	double spread[2], middle[3], weight;
	real now_radius;
};

static struct
{
	/* the glows (top of them used, capacity room), the free slots below
	top, and the slots by handle and kind (hash_size of them, a power of
	two, -1 none: lt_glow_slot) */
	struct lt_glow *glows;
	int top, capacity;
	int *free_slots, free_count;
	int *hash, hash_size;
	int hash_dirty;
	int *chosen;
	double seconds, said;
	int started, sent, strongest_kind;
	float strongest;
	/* the one-time effects alive this frame and their places */
	int alive_count, effect_count;
	/* the effects with a light of their own in the frame's list (lit_room
	of room: it grows with the list) */
	long *lit, lit_room;
	int lit_count;
} lt_glows;

/* (effects.c) */
long effects_port_next(long effect_index, long *definition_index, long *object_index, boolean *going,
	real_point3d *position);

static float lt_glow_luminance(float const power[3])
{
	return 0.2126f * power[0] + 0.7152f * power[1] + 0.0722f * power[2];
}

static unsigned int lt_glow_hash(long handle, unsigned int kind)
{
	return ((unsigned int)handle * 0x9e3779b1u) ^ (kind * 0x85ebca77u);
}

static void lt_glow_hash_put(int index)
{
	unsigned int mask = (unsigned int)lt_glows.hash_size - 1u;
	unsigned int at = lt_glow_hash(lt_glows.glows[index].handle, lt_glows.glows[index].kind) & mask;

	while (lt_glows.hash[at] >= 0)
		at = (at + 1u) & mask;
	lt_glows.hash[at] = index;
	lt_glows.hash_dirty = 1;
}

/* the slots by handle and kind made again from the glows, and the free
slots: a slot freed since (its glow gone) is no longer found. Each moment
of the clock, before the glows are summed */
static void lt_glows_index(void)
{
	int index;

	if (!lt_glows.hash_dirty && lt_glows.top == 0 && lt_glows.free_count == 0)
		return;
	for (index = 0; index < lt_glows.hash_size; index++)
		lt_glows.hash[index] = -1;
	lt_glows.free_count = 0;
	lt_glows.hash_dirty = 0;
	for (index = lt_glows.top - 1; index >= 0; index--)
	{
		if (lt_glows.glows[index].handle == NONE)
			lt_glows.free_slots[lt_glows.free_count++] = index;
		else
			lt_glow_hash_put(index);
	}
}

/* room for capacity glows (and the hash twice that): FALSE where memory
is out */
static boolean lt_glows_room(int capacity)
{
	struct lt_glow *glows;
	int *free_slots, *hash, *chosen, index;

	if (capacity <= lt_glows.capacity)
		return TRUE;
	glows = realloc(lt_glows.glows, (size_t)capacity * sizeof(*glows));
	if (glows)
		lt_glows.glows = glows;
	free_slots = realloc(lt_glows.free_slots, (size_t)capacity * sizeof(*free_slots));
	if (free_slots)
		lt_glows.free_slots = free_slots;
	chosen = realloc(lt_glows.chosen, (size_t)capacity * sizeof(*chosen));
	if (chosen)
		lt_glows.chosen = chosen;
	hash = realloc(lt_glows.hash, (size_t)capacity * 2u * sizeof(*hash));
	if (hash)
		lt_glows.hash = hash;
	if (!glows || !free_slots || !chosen || !hash)
		return FALSE;
	for (index = lt_glows.capacity; index < capacity; index++)
		lt_glows.glows[index].handle = NONE;
	lt_glows.capacity = capacity;
	lt_glows.hash_size = capacity * 2;
	lt_glows.hash_dirty = 1;
	lt_glows_index();
	return TRUE;
}

/* the slot of (handle, kind), made where make (the table grows: none is
refused for room): NULL none */
static struct lt_glow *lt_glow_slot(long handle, unsigned int kind, boolean make)
{
	struct lt_glow *free_slot;
	unsigned int mask, at;
	int index;

	if (!lt_glows.hash_size && !lt_glows_room(LT_GLOWS_FIRST))
		return NULL;
	mask = (unsigned int)lt_glows.hash_size - 1u;
	for (at = lt_glow_hash(handle, kind) & mask; lt_glows.hash[at] >= 0; at = (at + 1u) & mask)
	{
		struct lt_glow *glow = &lt_glows.glows[lt_glows.hash[at]];

		if (glow->handle == handle && glow->kind == kind)
			return glow;
	}
	if (!make)
		return NULL;
	if (lt_glows.free_count > 0)
		index = lt_glows.free_slots[--lt_glows.free_count];
	else
	{
		if (lt_glows.top == lt_glows.capacity && !lt_glows_room(lt_glows.capacity * 2))
			return NULL;
		index = lt_glows.top++;
	}
	free_slot = &lt_glows.glows[index];
	memset(free_slot, 0, sizeof(*free_slot));
	free_slot->handle = handle;
	free_slot->kind = kind;
	free_slot->object = 0xffffffffu;
	free_slot->definition = NONE;
	lt_glow_hash_put(index);
	return free_slot;
}

static int lt_long_order(void const *a, void const *b)
{
	long x = *(long const *)a, y = *(long const *)b;

	return x < y ? -1 : x > y;
}

static boolean lt_str_contains_ci(char const *haystack, char const *needle)
{
	char const *p;

	if (!haystack || !needle || !*needle)
		return FALSE;
	for (p = haystack; *p; p++)
	{
		char const *a = p;
		char const *b = needle;

		while (*a && *b)
		{
			unsigned char ca = (unsigned char)*a;
			unsigned char cb = (unsigned char)*b;

			if (ca >= 'A' && ca <= 'Z')
				ca = (unsigned char)(ca + ('a' - 'A'));
			if (cb >= 'A' && cb <= 'Z')
				cb = (unsigned char)(cb + ('a' - 'A'));
			if (ca != cb)
				break;
			a++;
			b++;
		}
		if (!*b)
			return TRUE;
	}
	return FALSE;
}

/* looping cinematic/teleportation effects (such as c40's intro orange teleporter
ring) also emit RT glow lights from their particles when they have no light part */
#define LT_LOOPING_GLOW_CACHE_SIZE 64
static struct
{
	void const *scenario;
	int count;
	long def[LT_LOOPING_GLOW_CACHE_SIZE];
	unsigned char result[LT_LOOPING_GLOW_CACHE_SIZE];
} lt_looping_glow_cache;

static void lt_looping_glow_cache_invalidate(void)
{
	lt_looping_glow_cache.scenario = NULL;
	lt_looping_glow_cache.count = 0;
}

static boolean lt_effect_looping_glows(long definition_index)
{
	void const *scenario;
	char const *name;
	boolean matched;
	int index;

	if (definition_index == NONE)
		return FALSE;
	scenario = global_scenario_try_and_get();
	if (lt_looping_glow_cache.scenario != scenario)
	{
		lt_looping_glow_cache.scenario = scenario;
		lt_looping_glow_cache.count = 0;
	}
	for (index = 0; index < lt_looping_glow_cache.count; index++)
	{
		if (lt_looping_glow_cache.def[index] == definition_index)
			return lt_looping_glow_cache.result[index] != 0;
	}
	name = tag_get_name(definition_index);
	matched = name && (lt_str_contains_ci(name, "teleport") || lt_str_contains_ci(name, "cinematics\\"));
	if (lt_looping_glow_cache.count < LT_LOOPING_GLOW_CACHE_SIZE)
	{
		index = lt_looping_glow_cache.count++;
		lt_looping_glow_cache.def[index] = definition_index;
		lt_looping_glow_cache.result[index] = (unsigned char)(matched ? 1 : 0);
	}
	return matched;
}

/* an effect's slot for a sprite of it: its own, else made where the effect
plays once (or is a looping cinematic/teleportation effect) and has no light
of its own, at the place it made its parts (lt_effect_made: alive still or not) */
static struct lt_glow *lt_glow_effect(long effect)
{
	struct lt_glow *glow;
	long absolute = DATUM_INDEX_TO_ABSOLUTE_INDEX(effect);

	if (effect == NONE || absolute >= HALO_PORT_MAXIMUM_EFFECTS)
		return NULL;
	if (lt_glows.lit_count && bsearch(&effect, lt_glows.lit, (size_t)lt_glows.lit_count, sizeof(lt_glows.lit[0]),
		lt_long_order))
		return NULL;
	if ((glow = lt_glow_slot(effect, 0, FALSE)) != NULL)
		return glow;
	if (lt_effects.made[absolute].handle != effect ||
		(!lt_effects.made[absolute].one_time &&
			!lt_effect_looping_glows(lt_effects.made[absolute].definition)) ||
		!(glow = lt_glow_slot(effect, 0, TRUE)))
		return NULL;
	glow->place[0] = lt_effects.made[absolute].place.x;
	glow->place[1] = lt_effects.made[absolute].place.y;
	glow->place[2] = lt_effects.made[absolute].place.z;
	glow->definition = lt_effects.made[absolute].definition;
	return glow;
}

/* a sprite of a glow: radiance (linear, as drawn), at point, its area */
static void lt_glow_add(struct lt_glow *glow, real_point3d const *point, real r, real area, float radiance[3])
{
	int k;

	for (k = 0; k < 3; k++)
		glow->now_power[k] += LT_GLOW_EMISSION * radiance[k] * area / (2.0f * 3.14159265f);
	glow->now_any = TRUE;
	lt_visible_add(glow->spread, glow->place, point, r, radiance);
}

/* the effects' sprites this frame (their glows' sums) */
static void lt_glows_effects(int want_log)
{
	long handle, definition_index, object_index;
	boolean going;
	real_point3d position;

	lt_glows.alive_count = lt_glows.effect_count = 0;
	if (lt_glows.top > 0 || want_log)
	{
		for (handle = effects_port_next(NONE, &definition_index, &object_index, &going, &position); handle != NONE;
			handle = effects_port_next(handle, &definition_index, &object_index, &going, &position))
		{
			struct lt_glow *glow;

			lt_glows.effect_count++;
			if (!effects_port_one_time(handle) && !lt_effect_looping_glows(definition_index))
				continue;
			/* (an effect on a moving object moves with it) */
			if ((glow = lt_glow_slot(handle, 0, FALSE)) != NULL)
			{
				glow->place[0] = position.x;
				glow->place[1] = position.y;
				glow->place[2] = position.z;
			}
			lt_glows.alive_count++;
		}
	}
	if (particle_data && particle_data->valid && particle_data->actual_count > 0)
	for (handle = data_next_index(particle_data, NONE); handle != NONE;
		handle = data_next_index(particle_data, handle))
	{
		struct lt_glow *glow;
		float radiance[3];
		real radius;

		if (!(glow = lt_glow_effect(lt_particle_effect(handle))) ||
			!lt_particle_light(handle, &position, &radius, radiance))
			continue;
		lt_glow_add(glow, &position, radius, 4.0f * radius * radius, radiance);
	}
	if (particle_systems && particle_systems->valid && particle_systems->actual_count > 0 &&
		system_particles && system_particles->valid && system_particles->actual_count > 0)
	for (handle = data_next_index(particle_systems, NONE); handle != NONE;
		handle = data_next_index(particle_systems, handle))
	{
		struct lt_glow *glow = lt_glow_effect(lt_system_effect(handle));
		struct particle_system_datum *system;
		struct particle_system_definition *definition;
		short type_index;

		if (!glow)
			continue;
		system = particle_system_get(handle);
		definition = particle_system_definition_get(system->definition_index);
		for (type_index = 0; type_index < definition->types.count && type_index < MAXIMUM_PARTICLE_SYSTEM_TYPES_PER_SYSTEM;
			type_index++)
		{
			struct particle_system_type const *type_definition =
				TAG_BLOCK_GET_ELEMENT(&definition->types, type_index, struct particle_system_type);
			struct particle_type const *type = &system->types[type_index];
			short particle_index = (short)type->first_particle_index;

			if (type->state_index == NONE || TEST_FLAG(type_definition->flags, _particle_system_type_disabled_bit))
				continue;
			for (; particle_index != NONE; particle_index = (short)ps_particle_get(particle_index)->next_particle_index)
			{
				struct ps_particle_datum const *particle = ps_particle_get(particle_index);
				struct lt_system_draw draws[2];
				int draw_count = lt_system_particle_draws(type_definition, type, particle, draws), draw;

				for (draw = 0; draw < draw_count; draw++)
				{
					float radiance[3];
					real half_width, half_height;

					if (lt_system_glow(&draws[draw], radiance, &half_width, &half_height))
						lt_glow_add(glow, &particle->position, (real)sqrt((double)half_width * half_height),
							4.0f * half_width * half_height, radiance);
				}
			}
		}
	}
}

/* the contrails' ribbons this frame, in pieces (their glows' sums) */
static void lt_glows_contrails(void)
{
	long contrail_index;

	if (!contrail_data || !contrail_data->valid || contrail_data->actual_count <= 0 ||
		!contrail_point_data || !contrail_point_data->valid || contrail_point_data->actual_count <= 0)
		return;
	for (contrail_index = data_next_index(contrail_data, NONE);
		contrail_index != NONE; contrail_index = data_next_index(contrail_data, contrail_index))
	{
		struct contrail_datum const *contrail = datum_get(contrail_data, contrail_index);
		struct contrail_definition const *definition = contrail_definition_get(contrail->definition_index);
		int blend = lt_glowing_blend(lt_contrail_blend(definition)), instance, pieces, pass;
		real length = 0.0f, along = 0.0f;
		unsigned int object = 0xffffffffu, owner = 0;
		/* (one left by an object gone: a projectile's, as it may be) */
		int projectile = TRUE;
		float mean[3];

		if (blend < 0 || !lt_sprite_mean(definition->bitmap.index, contrail->sequence_index,
			(short)(-1 - contrail->frame_index), blend, mean))
			continue;
		if (contrail->object_index != NONE && object_try_and_get(contrail->object_index))
		{
			/* (a projectile that glows itself is lit by its own glow, lane D's
			object glows: a needle's trail is its crystal's light) */
			if (object_get(contrail->object_index)->object.type == _object_type_projectile &&
				world_rt_object_glows(contrail->object_index))
				continue;
			projectile = object_get(contrail->object_index)->object.type == _object_type_projectile;
			object = (unsigned int)contrail->object_index;
			owner = (unsigned int)world_rt_owner(world_proxies_source_rays_object(contrail->object_index));
		}
		/* (pass 0 its length, pass 1 its quads into its pieces) */
		for (pass = 0, pieces = 1; pass < 2; pass++)
		{
			if (pass == 1)
			{
				if (!(length > 0.0f))
					break;
				pieces = (int)ceilf(length / LT_GLOW_PIECE);
				pieces = pieces < 1 ? 1 : pieces > LT_GLOW_PIECES ? LT_GLOW_PIECES : pieces;
			}
			for (instance = 0; instance < LT_CONTRAIL_INSTANCES; instance++)
			{
				long point_index = contrail->first_contrail_point_indices[instance];
				short points = contrail->contrail_point_counts[instance], number = 0;
				struct contrail_point_datum const *before = NULL;
				real_argb_color before_colour;
				real before_width = 0.0f;

				for (; point_index != NONE; number++)
				{
					struct contrail_point_datum const *point = datum_get(contrail_point_data, point_index);
					real_argb_color colour;
					real width;

					lt_contrail_point(contrail, definition, point, &colour, &width);
					if ((number == 0 && !TEST_FLAG(definition->flags, LT_CONTRAIL_FIRST_POINT_UNFADED_BIT)) ||
						(number == points - 1 && !TEST_FLAG(definition->flags, LT_CONTRAIL_LAST_POINT_UNFADED_BIT)))
						colour.alpha = 0.0f;
					if (before)
					{
						real_vector3d step;
						real span;

						vector_from_points3d(&before->position, &point->position, &step);
						span = magnitude3d(&step);
						if (pass == 0)
							length += span;
						else
						{
							float radiance[3];
							int channel, piece = (int)((along + 0.5f * span) / length * (real)pieces);
							struct lt_glow *glow;
							real area = span * (before_width + width);
							real tube = 0.5f * (before_width + width);
							real_point3d middle;
							double w;

							piece = piece < 0 ? 0 : piece >= pieces ? pieces - 1 : piece;
							for (channel = 0; channel < 3; channel++)
								radiance[channel] = 0.5f * (lt_image_linear((&before_colour.rgb.red)[channel]) *
									lt_image_linear(before_colour.alpha) + lt_image_linear((&colour.rgb.red)[channel]) *
									lt_image_linear(colour.alpha)) * mean[channel];
							w = (double)lt_light_luminance(radiance) * area;
							if (w > 0.0 && (glow = lt_glow_slot(contrail_index, 1u + (unsigned int)piece, TRUE)) != NULL)
							{
								middle.x = 0.5f * (before->position.x + point->position.x);
								middle.y = 0.5f * (before->position.y + point->position.y);
								middle.z = 0.5f * (before->position.z + point->position.z);
								for (channel = 0; channel < 3; channel++)
									glow->now_power[channel] +=
										LT_GLOW_EMISSION * radiance[channel] * area / (2.0f * 3.14159265f);
								glow->middle[0] += w * middle.x;
								glow->middle[1] += w * middle.y;
								glow->middle[2] += w * middle.z;
								glow->weight += w;
								glow->now_any = TRUE;
								/* (a projectile's plasma trail is a thin glowing core, not a 4-unit
								sphere: keep its emitter radius to the ribbon's cross-section so
								nearby Grunts and Elites still cast crisp shadows from passing bolts) */
								glow->now_radius = projectile ? MIN(MAX(tube, 0.05f), 0.20f) :
									0.5f * length / (real)pieces;
								glow->object = object;
								glow->owner = owner;
								glow->projectile |= projectile;
								glow->definition = contrail->definition_index;
							}
							along += span;
						}
					}
					before = point;
					before_colour = colour;
					before_width = width;
					point_index = point->next_contrail_point_index;
				}
			}
		}
	}
}

/* the glows' lights after count records of the frame's list (lt.lights,
room made for every one): the count after */
static int lt_glows_append(int count, struct lt_input_light const *lights, long light_count)
{
	struct xgpu_stream_lt_light *records;
	int maximum;
	static int on = -1, log = -1;
	double seconds = ((double)game_time_get() + (double)game_time_get_tick_fraction()) / (double)TICKS_PER_SECOND;
	float dt = 0.0f, a;
	int index, k, taken[2] = { 0, 0 }, *chosen, chosen_count = 0;
	unsigned int sky = lt_lights_real_sky() ? XGPU_LT_LIGHT_REAL_SKY : 0u;

	if (on < 0)
	{
		on = lt_switch("HALO_LT_GLOWS") != 0;
		log = lt_switch("HALO_LT_GLOWS_LOG") > 0;
	}
	if (!on || !lt_glows_room(LT_GLOWS_FIRST))
		return count;
	/* (a new map, a jump back or far ahead of the clock: none kept) */
	if (!lt_glows.started || seconds < lt_glows.seconds || seconds - lt_glows.seconds > 1.0)
	{
		lt_glows.top = 0;
		lt_glows_index();
		lt_glows.started = TRUE;
		lt_glows.seconds = lt_glows.said = seconds;
	}
	else
		dt = (float)(seconds - lt_glows.seconds);
	/* (the sums once a moment of the clock: a second window's frame of the
	same moment, or a paused game, takes the glows as they are) */
	if (dt > 0.0f)
	{
		int has_sources = (particle_data && particle_data->valid && particle_data->actual_count > 0) ||
			(particle_systems && particle_systems->valid && particle_systems->actual_count > 0 &&
			 system_particles && system_particles->valid && system_particles->actual_count > 0) ||
			(contrail_data && contrail_data->valid && contrail_data->actual_count > 0 &&
			 contrail_point_data && contrail_point_data->valid && contrail_point_data->actual_count > 0);

		lt_glows.seconds = seconds;
		if (has_sources || lt_glows.top > 0 || log)
		{
			lt_glows.lit_count = 0;
			if (has_sources)
			{
				if (!lt_array_room(&lt_glows.lit, &lt_glows.lit_room, light_count, sizeof(lt_glows.lit[0])))
					light_count = 0;
				for (index = 0; index < light_count; index++)
				{
					long effect = lt_light_effect(((unsigned long long)lights[index].key[1] << 32) | lights[index].key[0]);

					if (effect != NONE && lt_light_suppresses_particles(&lights[index]))
						lt_glows.lit[lt_glows.lit_count++] = effect;
				}
				if (lt_glows.lit_count > 1)
					qsort(lt_glows.lit, (size_t)lt_glows.lit_count, sizeof(lt_glows.lit[0]), lt_long_order);
			}
			lt_glows_index();
			for (index = 0; index < lt_glows.top; index++)
			{
				struct lt_glow *glow = &lt_glows.glows[index];

				glow->now_any = FALSE;
				glow->now_power[0] = glow->now_power[1] = glow->now_power[2] = 0.0f;
				glow->spread[0] = glow->spread[1] = glow->weight = 0.0;
				glow->middle[0] = glow->middle[1] = glow->middle[2] = 0.0;
			}
			lt_glows_effects(log);
			lt_glows_contrails();
			if (lt_glows.top > 0)
			{
				a = 1.0f - expf(-dt / LT_GLOW_SMOOTH);
				for (index = 0; index < lt_glows.top; index++)
				{
					struct lt_glow *glow = &lt_glows.glows[index];
					real radius = glow->now_radius;
					float reach;

					if (glow->handle == NONE)
						continue;
					if (glow->kind == 0 && glow->spread[0] > 0.0)
						radius = (real)sqrt(glow->spread[1] / glow->spread[0]);
					if (glow->kind != 0 && glow->weight > 0.0)
					{
						for (k = 0; k < 3; k++)
							glow->place[k] = (float)(glow->middle[k] / glow->weight);
					}
					if (glow->now_any)
						glow->radius = lt_glow_luminance(glow->power) > 0.0f ? glow->radius + (radius - glow->radius) * a : radius;
					for (k = 0; k < 3; k++)
						glow->power[k] += (glow->now_power[k] - glow->power[k]) * a;
					/* (gone: its light under a hundredth of the least, nothing left) */
					if (!glow->now_any && lt_glow_luminance(glow->power) < 0.01f * LT_GLOW_LEAST)
					{
						glow->handle = NONE;
						continue;
					}
					/* (its reach the light it has now: a fading light reaches less, as
					far as its light is LT_GLOW_LEAST; up to a quarter octave, so its
					cells in lane D's grid are made again only as it crosses one) */
					reach = sqrtf(lt_glow_luminance(glow->power) / LT_GLOW_LEAST);
					reach = reach > 0.0f ? exp2f(ceilf(4.0f * log2f(reach)) / 4.0f) : 0.0f;
					glow->range = reach > LT_GLOW_RANGE_MOST ? LT_GLOW_RANGE_MOST : reach;
				}
				while (lt_glows.top > 0 && lt_glows.glows[lt_glows.top - 1].handle == NONE)
					lt_glows.top--;
			}
		}
	}
	/* (every one that lights: lane D's grid samples them as it does every
	light, none left out by a count; a projectile's trail only past a
	beam's light a world unit) */
	chosen = lt_glows.chosen;
	for (index = 0; index < lt_glows.top; index++)
	{
		struct lt_glow const *glow = &lt_glows.glows[index];
		float p = glow->handle == NONE ? 0.0f : lt_glow_luminance(glow->power);

		if (!(p > 0.0f) || !(glow->range > glow->radius) ||
			(glow->kind != 0 && glow->projectile && !(p > LT_GLOW_BEAM_LEAST * 2.0f * glow->radius)))
			continue;
		taken[glow->kind != 0]++;
		chosen[chosen_count++] = index;
	}
	if (!(records = lt_records_room(count + chosen_count)))
		return count;
	maximum = count + chosen_count;
	for (index = 0; index < chosen_count && count < maximum; index++)
	{
		struct lt_glow const *glow = &lt_glows.glows[chosen[index]];
		struct xgpu_stream_lt_light *out = &records[count++];
		float p = lt_glow_luminance(glow->power);

		memset(out, 0, sizeof(*out));
		out->id[0] = (unsigned int)glow->handle;
		out->id[1] = ((unsigned int)XGPU_LT_LIGHT_SOURCE_EFFECT << 24) | glow->kind;
		out->kind = XGPU_LT_LIGHT_POINT;
		out->flags = XGPU_LT_LIGHT_GLOWING_EMITTER | sky | (glow->projectile ? XGPU_LT_LIGHT_PROJECTILE : 0u);
		out->object = glow->object;
		out->owner = glow->owner;
		out->gel_slot = out->gel_tag = -1;
		for (k = 0; k < 3; k++)
		{
			out->position[k] = out->emitter[k] = glow->place[k];
			out->power[k] = glow->power[k];
		}
		out->emitter_radius = glow->radius;
		out->forward[2] = 1.0f;
		out->up[1] = 1.0f;
		out->left[0] = -1.0f;
		out->range = glow->range;
		out->cone_inner = out->cone_outer = -1.0f;
		if (p > lt_glows.strongest)
		{
			lt_glows.strongest = p;
			lt_glows.strongest_kind = (int)glow->kind;
		}
	}
	lt_glows.sent += chosen_count;
	if (log && seconds - lt_glows.said >= 1.0)
	{
		int kept = 0;

		for (index = 0; index < lt_glows.top; index++)
			kept += lt_glows.glows[index].handle != NONE;
		platform_log("lt lights: glows: %d kept (%d effects, %d one-time, %d with lights of their own), %d effects and %d contrail pieces sent "
			"now, %d this second; the strongest %.3g (%s)", kept, lt_glows.effect_count, lt_glows.alive_count, lt_glows.lit_count, taken[0], taken[1],
			lt_glows.sent, (double)lt_glows.strongest,
			lt_glows.strongest_kind ? "a contrail's" : "an effect's");
		for (index = 0; index < chosen_count; index++)
		{
			struct lt_glow const *glow = &lt_glows.glows[chosen[index]];

			platform_log("lt lights: glow %08lx/%u %s at %.2f %.2f %.2f power %.3g radius %.2f reach %.1f",
				(unsigned long)glow->handle, glow->kind, glow->definition != NONE ? tag_get_name(glow->definition) : "?", (double)glow->place[0], (double)glow->place[1],
				(double)glow->place[2], (double)lt_glow_luminance(glow->power), (double)glow->radius,
				(double)glow->range);
		}
		lt_glows.said = seconds;
		lt_glows.sent = 0;
		lt_glows.strongest = 0.0f;
	}
	return count;
}

int lt_lights_object_glows(long object_index)
{
	long index;

	if (object_index == NONE || !lt_lights_pass_on())
		return FALSE;
	/* (a glowing particle on it) */
	for (index = particle_data ? data_next_index(particle_data, NONE) : NONE; index != NONE;
		index = data_next_index(particle_data, index))
	{
		struct particle_datum const *particle = particle_get(index);

		if (particle->object_index == object_index &&
			lt_particle_glow(particle_definition_get(particle->definition_index)) >= 0)
			return TRUE;
	}
	/* (a particle system on it with a glowing state) */
	for (index = particle_systems ? data_next_index(particle_systems, NONE) : NONE; index != NONE;
		index = data_next_index(particle_systems, index))
	{
		struct particle_system_datum const *system = particle_system_get(index);
		struct particle_system_definition const *definition;
		short type_index, state_index;

		if (system->object_index != object_index)
			continue;
		definition = particle_system_definition_get(system->definition_index);
		for (type_index = 0; type_index < definition->types.count; type_index++)
		{
			struct particle_system_type const *type =
				TAG_BLOCK_GET_ELEMENT(&definition->types, type_index, struct particle_system_type);

			for (state_index = 0; state_index < type->particle_states.count; state_index++)
			{
				if (lt_glowing_blend(TAG_BLOCK_GET_ELEMENT(&type->particle_states, state_index,
					struct particle_system_type_particle_state)->shader.framebuffer_blend_function) >= 0)
					return TRUE;
			}
		}
	}
	/* (a glowing contrail on it) */
	for (index = contrail_data ? data_next_index(contrail_data, NONE) : NONE; index != NONE;
		index = data_next_index(contrail_data, index))
	{
		struct contrail_datum const *contrail = datum_get(contrail_data, index);

		if (contrail->object_index == object_index &&
			lt_glowing_blend(lt_contrail_blend(contrail_definition_get(contrail->definition_index))) >= 0)
			return TRUE;
	}
	/* (a glow of its in the light tree, its rigid or skinned self-illuminated
	parts, or an object lamp of its, its additive parts: its own or its
	ultimate parent's) */
	if (world_rt_object_glows(object_index) || world_rt_object_glows(object_get_ultimate_parent(object_index)))
		return TRUE;
	return FALSE;
}

/* ---------- node-attached moving dynamic emitters (First-Principles Pillar #4)

Vehicles and scenery whose authored light strips, cabin lamps, or cockpit
fixtures glow in shaders without carrying a Halo 'ligh' tag (or whose tag
lacks interior bay illumination) declare real physical dynamic emitters here
in bind-pose model space. Each frame, active matching objects transform their
attached emitters through the live node matrix
(node_copy * node->runtime_default_inverse_matrix, mirror- and scale-aware),
apply a small clearance lift along world_dir so shadow rays never self-hit
the strip housing, and append standard spot/point records into the GPU light
list sampled by ReSTIR DI and ReGIR.

HALO_LT_ATTACHED_EMITTERS: 0 disables; HALO_LT_ATTACHED_EMITTERS_LOG=1 logs
active attached emitters once a second. */

/* Must match xgpu_stream.h's enum values (added after XGPU_LT_LIGHT_STILL_SET = 7). */
#ifndef XGPU_LT_LIGHT_RECTANGLE
#define XGPU_LT_LIGHT_RECTANGLE 8u
#endif
#ifndef XGPU_LT_LIGHT_CAPSULE
#define XGPU_LT_LIGHT_CAPSULE 9u
#endif

enum lt_attached_shape
{
	LT_ATTACHED_SHAPE_POINT = 0,
	LT_ATTACHED_SHAPE_DISK = 1,
	LT_ATTACHED_SHAPE_RECTANGLE = 2,
	LT_ATTACHED_SHAPE_CAPSULE = 3,
};

enum
{
	LT_ATTACHED_FLAG_SKIP_DEAD = 1u << 0,
	LT_ATTACHED_FLAG_SKIP_INVISIBLE = 1u << 1,
	LT_ATTACHED_FLAG_NO_SPECULAR = 1u << 2,
	LT_ATTACHED_FLAG_EXCLUDE_CRASHED = 1u << 3,
	LT_ATTACHED_FLAG_ALLOW_SCENERY = 1u << 4,
	LT_ATTACHED_FLAG_NO_VOLUME = 1u << 5,
};

/* Standardized physical node-attached emitter descriptor (docs/asset-handoff-spec.md §5):
- shape: point, disk, rectangle, or capsule.
- emission_normal (forward) is kept explicitly separate from long_axis (left).
- full_length and full_width are FULL dimensions in world units (converted once at
  ingestion to strip_half_len = 0.5 * full_length and half_width = 0.5 * full_width);
  radius is the sphere/disk/capsule tube radius in world units.
- power_rgb is total linear RGB flux (flux-normalized across emitter area). */
struct lt_attached_emitter
{
	char const *model_match;
	char const *node_name;
	enum lt_attached_shape shape;
	float local_pos[3];
	float emission_normal[3];
	float long_axis[3];
	float full_length;
	float full_width;
	float radius;
	float power_rgb[3];
	float reach;
	float cone_cos_inner;
	float cone_cos_outer;
	float hull_clear_offset;
	unsigned int flags;
};

#define LT_PELICAN_BAY_FLAGS \
	(LT_ATTACHED_FLAG_SKIP_DEAD | LT_ATTACHED_FLAG_SKIP_INVISIBLE | \
	 LT_ATTACHED_FLAG_EXCLUDE_CRASHED | LT_ATTACHED_FLAG_ALLOW_SCENERY | \
	 LT_ATTACHED_FLAG_NO_VOLUME)
/* Powered hardware emitter that remains illuminated on corpses too (e.g. Jackal wrist shield
projector lens in lt/actor_jackal.glsl). Surface-only micro-emitter: excluded from volumetric air. */
#define LT_JACKAL_PROJECTOR_FLAGS \
	(LT_ATTACHED_FLAG_SKIP_INVISIBLE | LT_ATTACHED_FLAG_EXCLUDE_CRASHED | \
	 LT_ATTACHED_FLAG_NO_VOLUME)

/* Pelican R6 interior cabin lights (exact bind-pose model coordinates verified
against retail vehicles\pelican\pelican mesh and docs/asset-handoff-spec.md §5:
10 recessed troop-bay ceiling rectangles of full size 0.142 x 0.084 WU along local X/Y,
5 starboard / 5 port at [0.617 + 0.4*i, +-0.509, 1.315] (i = 0..4), emission normal
[0, -sign(y)*0.2754, -0.9613], long axis [1, 0, 0], total linear RGB power
{0.125, 0.117, 0.1045}; plus 1 separate cockpit disk wash at [4.22, 0.0, 1.36]
inside the canopy volume, total linear RGB power {0.0387, 0.0432, 0.0405}). */
static struct lt_attached_emitter const lt_attached_emitters[] = {
	/* Starboard troop-bay recessed cabin light rectangles (y = -0.509, inward +Y / -Z) */
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 0.617f, -0.509f, 1.315f }, { 0.0f, 0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 1.017f, -0.509f, 1.315f }, { 0.0f, 0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 1.417f, -0.509f, 1.315f }, { 0.0f, 0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 1.817f, -0.509f, 1.315f }, { 0.0f, 0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 2.217f, -0.509f, 1.315f }, { 0.0f, 0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	/* Port troop-bay recessed cabin light rectangles (y = +0.509, inward -Y / -Z) */
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 0.617f, 0.509f, 1.315f }, { 0.0f, -0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 1.017f, 0.509f, 1.315f }, { 0.0f, -0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 1.417f, 0.509f, 1.315f }, { 0.0f, -0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 1.817f, 0.509f, 1.315f }, { 0.0f, -0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_RECTANGLE,
		{ 2.217f, 0.509f, 1.315f }, { 0.0f, -0.2754f, -0.9613f }, { 1.0f, 0.0f, 0.0f },
		0.142f, 0.084f, 0.0f, { 0.125f, 0.117f, 0.1045f }, 5.0f, 0.25f, 0.0f, 0.025f, LT_PELICAN_BAY_FLAGS },
	/* Separate cockpit overhead dome / avionics console disk wash inside canopy volume */
	{ "vehicles\\pelican\\pelican", NULL, LT_ATTACHED_SHAPE_DISK,
		{ 4.22f, 0.0f, 1.36f }, { 0.35f, 0.0f, -0.9367f }, { 0.0f, 1.0f, 0.0f },
		0.0f, 0.0f, 0.045f, { 0.0387f, 0.0432f, 0.0405f }, 2.4f, 0.35f, 0.05f, 0.020f, LT_PELICAN_BAY_FLAGS },
	/* Covenant Jackal wrist shield projector orb (lt/actor_jackal.glsl glowing red emitter lens &
	ring on node "frame shield", bind-pose coordinates verified from retail characters\jackal\jackal
	"shield light" marker & node 26 default inverse matrix). Stays lit on dead Jackals too so
	the glowing red wrist orb casts realistic inverse-square crimson light onto dark sand/floors. */
	{ "characters\\jackal\\jackal", "frame shield", LT_ATTACHED_SHAPE_POINT,
		{ -0.0490f, -0.2430f, 0.3623f }, { -0.9860f, -0.0628f, -0.1524f }, { 0.0f, 0.0f, 0.0f },
		0.0f, 0.0f, 0.045f, { 0.140f, 0.012f, 0.003f }, 2.8f, -1.0f, -1.0f, 0.030f, LT_JACKAL_PROJECTOR_FLAGS },
};

#define LT_ATTACHED_EMITTER_COUNT ((int)(sizeof(lt_attached_emitters) / sizeof(lt_attached_emitters[0])))
#define LT_ATTACHED_DEF_CACHE_SIZE 128
#define LT_ATTACHED_DEF_MAX_MATCHES 24
#define LT_ATTACHED_ACTIVE_MAX 128
#define LT_ATTACHED_CAMERA_RANGE 120.0f

struct lt_attached_def_entry
{
	long definition_index;
	short match_count;
	unsigned char emitter_indices[LT_ATTACHED_DEF_MAX_MATCHES];
	short node_indices[LT_ATTACHED_DEF_MAX_MATCHES];
};

static struct
{
	void const *scenario;
	void const *tag_instances;
	long tag_count;
	int scanned;
	int has_any_def;
	unsigned long matched_mask;
	int count;
	struct lt_attached_def_entry entries[LT_ATTACHED_DEF_CACHE_SIZE];
	/* per-tick active matching object list (rebuilt only when object table changes) */
	int active_valid;
	long active_tick;
	short active_obj_count, active_obj_actual, active_obj_next_id, active_obj_free;
	int active_count;
	long active_objects[LT_ATTACHED_ACTIVE_MAX];
	short active_def_indices[LT_ATTACHED_ACTIVE_MAX];
	double said;
} lt_attached_cache;

static void lt_attached_cache_invalidate(void)
{
	lt_attached_cache.scenario = NULL;
	lt_attached_cache.tag_instances = NULL;
	lt_attached_cache.tag_count = 0;
	lt_attached_cache.scanned = 0;
	lt_attached_cache.has_any_def = 0;
	lt_attached_cache.matched_mask = 0u;
	lt_attached_cache.count = 0;
	lt_attached_cache.active_valid = 0;
	lt_attached_cache.active_count = 0;
}

static boolean lt_attached_finite(float x)
{
	return x == x && x >= -1.0e30f && x <= 1.0e30f;
}

static boolean lt_path_contains_ci(char const *haystack, char const *needle)
{
	char const *p;

	if (!haystack || !needle || !*needle)
		return FALSE;
	for (p = haystack; *p; p++)
	{
		char const *a = p;
		char const *b = needle;

		while (*a && *b)
		{
			unsigned char ca = (unsigned char)*a;
			unsigned char cb = (unsigned char)*b;

			if (ca == '/')
				ca = '\\';
			else if (ca >= 'A' && ca <= 'Z')
				ca = (unsigned char)(ca + ('a' - 'A'));
			if (cb == '/')
				cb = '\\';
			else if (cb >= 'A' && cb <= 'Z')
				cb = (unsigned char)(cb + ('a' - 'A'));
			if (ca != cb)
				break;
			a++;
			b++;
		}
		if (!*b)
			return TRUE;
	}
	return FALSE;
}

static boolean lt_str_eq_ci(char const *a, char const *b)
{
	if (!a || !b)
		return FALSE;
	while (*a && *b)
	{
		unsigned char ca = (unsigned char)*a;
		unsigned char cb = (unsigned char)*b;

		if (ca >= 'A' && ca <= 'Z')
			ca = (unsigned char)(ca + ('a' - 'A'));
		if (cb >= 'A' && cb <= 'Z')
			cb = (unsigned char)(cb + ('a' - 'A'));
		if (ca != cb)
			return FALSE;
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

static short lt_attached_resolve_node(struct model const *model, char const *node_name)
{
	short index;

	if (!model || !model->nodes.address || model->nodes.count <= 0)
		return 0;
	if (!node_name || !*node_name)
		return 0;
	for (index = 0; index < model->nodes.count; index++)
	{
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, index, struct model_node);

		if (node && lt_str_eq_ci(node->name, node_name))
			return index;
	}
	return 0;
}

static int lt_attached_match_def(long definition_index, struct lt_attached_def_entry *entry)
{
	struct object_definition const *object_def;
	struct model const *model;
	char const *obj_name;
	char const *model_name = NULL;
	boolean is_wreck;
	int i;

	entry->definition_index = definition_index;
	entry->match_count = 0;
	obj_name = tag_get_name(definition_index);
	object_def = (struct object_definition const *)tag_get(OBJECT_DEFINITION_TAG, definition_index);
	if (object_def && object_def->object.model.index != NONE)
		model_name = tag_get_name(object_def->object.model.index);
	model = lt_object_model_get(definition_index);
	is_wreck = lt_path_contains_ci(obj_name, "crashed") || lt_path_contains_ci(obj_name, "wreck") ||
		lt_path_contains_ci(obj_name, "destroyed") || lt_path_contains_ci(model_name, "crashed") ||
		lt_path_contains_ci(model_name, "wreck") || lt_path_contains_ci(model_name, "destroyed");
	for (i = 0; i < LT_ATTACHED_EMITTER_COUNT && entry->match_count < LT_ATTACHED_DEF_MAX_MATCHES; i++)
	{
		struct lt_attached_emitter const *em = &lt_attached_emitters[i];
		boolean matched = FALSE;

		if ((em->flags & LT_ATTACHED_FLAG_EXCLUDE_CRASHED) && is_wreck)
			continue;
		if (model_name && lt_path_contains_ci(model_name, em->model_match))
			matched = TRUE;
		else if (!model_name && obj_name && lt_path_contains_ci(obj_name, em->model_match))
			matched = TRUE;
		if (!matched)
			continue;
		entry->emitter_indices[entry->match_count] = (unsigned char)i;
		entry->node_indices[entry->match_count] = lt_attached_resolve_node(model, em->node_name);
		entry->match_count++;
	}
	return entry->match_count;
}

/* Scan the loaded scenario's vehicle & scenery tags once per map load so maps
with zero matching definitions (Blood Gulch, Pillar of Autumn, etc.) early-out
in O(1) without walking object_header_data on every 120 Hz frame. */
static void lt_attached_prepare_scenario(void)
{
	void const *scenario = global_scenario_try_and_get();
	long tag_i;

	if (lt_attached_cache.scanned &&
		lt_attached_cache.scenario == scenario &&
		lt_attached_cache.tag_instances == (void const *)global_tag_instances &&
		lt_attached_cache.tag_count == global_tag_count)
		return;
	lt_attached_cache_invalidate();
	lt_attached_cache.scenario = scenario;
	lt_attached_cache.tag_instances = (void const *)global_tag_instances;
	lt_attached_cache.tag_count = global_tag_count;
	lt_attached_cache.scanned = 1;
	if (!scenario || !global_tag_instances || global_tag_count <= 0)
		return;
	for (tag_i = 0; tag_i < global_tag_count && lt_attached_cache.count < LT_ATTACHED_DEF_CACHE_SIZE; tag_i++)
	{
		struct cache_file_tag_instance const *ti = &global_tag_instances[tag_i];
		struct lt_attached_def_entry candidate;

		if (!ti->base_address)
			continue;
		if (ti->group_tag != 'vehi' && ti->group_tag != 'scen' && ti->group_tag != 'bipd')
			continue;
		if (lt_attached_match_def(ti->tag_index, &candidate) > 0)
		{
			lt_attached_cache.entries[lt_attached_cache.count++] = candidate;
			lt_attached_cache.has_any_def = 1;
			if (ti->group_tag == 'vehi')
				lt_attached_cache.matched_mask |= _object_mask_vehicle;
			else if (ti->group_tag == 'bipd')
				lt_attached_cache.matched_mask |= _object_mask_biped;
			else
				lt_attached_cache.matched_mask |= _object_mask_scenery;
		}
	}
}

static int lt_attached_find_matched_def(long definition_index)
{
	int i;

	for (i = 0; i < lt_attached_cache.count; i++)
	{
		if (lt_attached_cache.entries[i].definition_index == definition_index)
			return i;
	}
	return -1;
}

static int lt_attached_emitters_append(int count)
{
	static int on = -1, log = -1;
	unsigned int sky;
	int emitted = 0, objects_matched = 0, a_idx;
	real_point3d cam = render.camera.position;

	if (on < 0)
	{
		on = lt_switch("HALO_LT_ATTACHED_EMITTERS") != 0;
		log = lt_switch("HALO_LT_ATTACHED_EMITTERS_LOG") > 0;
	}
	if (!on || LT_ATTACHED_EMITTER_COUNT <= 0)
		return count;
	lt_attached_prepare_scenario();
	if (!lt_attached_cache.has_any_def || !object_header_data || !object_header_data->valid)
	{
		if (log)
		{
			double seconds = ((double)game_time_get() + (double)game_time_get_tick_fraction()) / (double)TICKS_PER_SECOND;

			if (seconds < lt_attached_cache.said || seconds - lt_attached_cache.said >= 1.0)
			{
				platform_log("lt lights: attached emitters: 0 objects, 0 lights emitted");
				lt_attached_cache.said = seconds;
			}
		}
		return count;
	}
	/* Refresh active matching object handles only when object_header_data changes
	(at most once per 30 Hz tick); live node matrices still evaluate at full 120+ Hz. */
	{
		long now_ticks = game_time_get();

		if (!lt_attached_cache.active_valid ||
			now_ticks < lt_attached_cache.active_tick ||
			lt_attached_cache.active_obj_count != object_header_data->count ||
			lt_attached_cache.active_obj_actual != object_header_data->actual_count ||
			lt_attached_cache.active_obj_next_id != object_header_data->next_identifier ||
			lt_attached_cache.active_obj_free != object_header_data->first_free_absolute_index)
		{
			struct object_iterator iterator;
			struct object_datum *obj;

			lt_attached_cache.active_count = 0;
			object_iterator_new(&iterator, lt_attached_cache.matched_mask, 0);
			while ((obj = object_iterator_next(&iterator)) != NULL)
			{
				int def_idx = lt_attached_find_matched_def(obj->definition_index);

				if (def_idx < 0)
					continue;
				if (lt_attached_cache.active_count < LT_ATTACHED_ACTIVE_MAX)
				{
					lt_attached_cache.active_objects[lt_attached_cache.active_count] = iterator.index;
					lt_attached_cache.active_def_indices[lt_attached_cache.active_count] = (short)def_idx;
					lt_attached_cache.active_count++;
				}
			}
			lt_attached_cache.active_valid = 1;
			lt_attached_cache.active_tick = now_ticks;
			lt_attached_cache.active_obj_count = object_header_data->count;
			lt_attached_cache.active_obj_actual = object_header_data->actual_count;
			lt_attached_cache.active_obj_next_id = object_header_data->next_identifier;
			lt_attached_cache.active_obj_free = object_header_data->first_free_absolute_index;
		}
	}
	if (lt_attached_cache.active_count <= 0)
	{
		if (log)
		{
			double seconds = ((double)game_time_get() + (double)game_time_get_tick_fraction()) / (double)TICKS_PER_SECOND;

			if (seconds < lt_attached_cache.said || seconds - lt_attached_cache.said >= 1.0)
			{
				platform_log("lt lights: attached emitters: 0 objects, 0 lights emitted");
				lt_attached_cache.said = seconds;
			}
		}
		return count;
	}
	sky = lt_lights_real_sky() ? XGPU_LT_LIGHT_REAL_SKY : 0u;
	for (a_idx = 0; a_idx < lt_attached_cache.active_count; a_idx++)
	{
		long object_index = lt_attached_cache.active_objects[a_idx];
		struct object_datum *object = (struct object_datum *)object_try_and_get(object_index);
		struct lt_attached_def_entry const *def_entry =
			&lt_attached_cache.entries[lt_attached_cache.active_def_indices[a_idx]];
		struct model const *model;
		boolean is_scenery, is_dead, is_invisible, is_mirrored;
		float dx, dy, dz, max_d;
		short cached_node = NONE;
		real_matrix4x3 world_from_model;
		int m;

		if (!object || object->object.node_matrices.size <= 0)
			continue;
		if (TEST_FLAG(object->object.flags, _object_outside_of_map_bit))
			continue;
		dx = object->object.bounding_sphere_center.x - cam.x;
		dy = object->object.bounding_sphere_center.y - cam.y;
		dz = object->object.bounding_sphere_center.z - cam.z;
		max_d = LT_ATTACHED_CAMERA_RANGE + object->object.bounding_sphere_radius;
		if (dx * dx + dy * dy + dz * dz > max_d * max_d)
			continue;
		model = lt_object_model_get(object->definition_index);
		if (!model || !model->nodes.address || model->nodes.count <= 0)
			continue;
		is_scenery = (object->object.type == _object_type_scenery);
		is_dead = TEST_FLAG(object->object.damage_flags, _object_dead_bit);
		is_invisible = TEST_FLAG(object->object.flags, _object_invisible_bit);
		is_mirrored = TEST_FLAG(object->object.flags, _object_mirrored_bit);
		if (!lt_records_room(count + def_entry->match_count))
			break;
		objects_matched++;
		for (m = 0; m < def_entry->match_count; m++)
		{
			unsigned int table_idx = (unsigned int)def_entry->emitter_indices[m];
			struct lt_attached_emitter const *em = &lt_attached_emitters[table_idx];
			short node_index = def_entry->node_indices[m];
			real_point3d local_pos, world_pos;
			real_vector3d local_dir, world_dir, local_long, world_long, left, up;
			float scale, dir_len2, long_len2, dot_ld, peak_power, inv_peak;
			boolean has_dir;
			struct xgpu_stream_lt_light *out;

			if (is_scenery && !(em->flags & LT_ATTACHED_FLAG_ALLOW_SCENERY))
				continue;
			if ((em->flags & LT_ATTACHED_FLAG_SKIP_DEAD) && is_dead)
				continue;
			if ((em->flags & LT_ATTACHED_FLAG_SKIP_INVISIBLE) && is_invisible)
				continue;
			if (node_index != cached_node)
			{
				struct model_node const *node;
				real_matrix4x3 const *node_matrix;
				real_matrix4x3 node_copy;

				if (!VALID_INDEX(node_index, model->nodes.count) || !object_has_node(object_index, node_index))
					continue;
				node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);
				node_matrix = object_get_node_matrix(object_index, node_index);
				if (!node || !node_matrix)
					continue;
				node_copy = *node_matrix;
				if (is_mirrored)
					negate_vector3d(&node_copy.left, &node_copy.left);
				matrix4x3_multiply(&node_copy, &node->runtime_default_inverse_matrix, &world_from_model);
				cached_node = node_index;
			}
			local_pos.x = em->local_pos[0];
			local_pos.y = em->local_pos[1];
			local_pos.z = em->local_pos[2];
			matrix4x3_transform_point(&world_from_model, &local_pos, &world_pos);
			scale = world_from_model.scale > 0.0f ? world_from_model.scale : 1.0f;
			if (scale < 0.1f)
				scale = 0.1f;
			else if (scale > 4.0f)
				scale = 4.0f;

			dir_len2 = em->emission_normal[0] * em->emission_normal[0] +
				em->emission_normal[1] * em->emission_normal[1] +
				em->emission_normal[2] * em->emission_normal[2];
			long_len2 = em->long_axis[0] * em->long_axis[0] +
				em->long_axis[1] * em->long_axis[1] +
				em->long_axis[2] * em->long_axis[2];
			has_dir = FALSE;
			world_dir.i = world_dir.j = world_dir.k = 0.0f;
			left.i = 1.0f; left.j = 0.0f; left.k = 0.0f;
			up.i = 0.0f; up.j = 1.0f; up.k = 0.0f;

			if (dir_len2 > 1.0e-6f)
			{
				local_dir.i = em->emission_normal[0];
				local_dir.j = em->emission_normal[1];
				local_dir.k = em->emission_normal[2];
				matrix4x3_transform_vector(&world_from_model, &local_dir, &world_dir);
				if (normalize3d(&world_dir) > 1.0e-5f)
					has_dir = TRUE;
			}
			if (em->shape == LT_ATTACHED_SHAPE_CAPSULE)
			{
				/* Capsule: long_axis (left) is primary; emission_normal (forward) is optional. */
				if (!(long_len2 > 1.0e-6f))
					continue;
				local_long.i = em->long_axis[0];
				local_long.j = em->long_axis[1];
				local_long.k = em->long_axis[2];
				matrix4x3_transform_vector(&world_from_model, &local_long, &left);
				if (!(normalize3d(&left) > 1.0e-5f))
					continue;
				if (has_dir)
				{
					dot_ld = dot_product3d(&world_dir, &left);
					world_dir.i -= left.i * dot_ld;
					world_dir.j -= left.j * dot_ld;
					world_dir.k -= left.k * dot_ld;
					if (!(normalize3d(&world_dir) > 1.0e-5f))
					{
						world_dir.i = world_dir.j = world_dir.k = 0.0f;
						has_dir = FALSE;
					}
				}
				if (has_dir)
				{
					cross_product3d(&left, &world_dir, &up);
					if (!(normalize3d(&up) > 1.0e-5f))
						continue;
				}
				else
				{
					real_vector3d ref;

					if (fabsf(left.k) < 0.9f)
					{
						ref.i = 0.0f;
						ref.j = 0.0f;
						ref.k = 1.0f;
					}
					else
					{
						ref.i = 1.0f;
						ref.j = 0.0f;
						ref.k = 0.0f;
					}
					cross_product3d(&left, &ref, &up);
					if (!(normalize3d(&up) > 1.0e-5f))
						continue;
				}
			}
			else if (em->shape == LT_ATTACHED_SHAPE_DISK || em->shape == LT_ATTACHED_SHAPE_RECTANGLE)
			{
				/* Directional finite-area emitters (disk / rectangle): emission_normal (forward)
				and long_axis (left) are orthonormalized with up = left x forward. */
				if (!has_dir)
					continue;
				if (long_len2 > 1.0e-6f)
				{
					local_long.i = em->long_axis[0];
					local_long.j = em->long_axis[1];
					local_long.k = em->long_axis[2];
					matrix4x3_transform_vector(&world_from_model, &local_long, &world_long);
					dot_ld = dot_product3d(&world_long, &world_dir);
					left.i = world_long.i - world_dir.i * dot_ld;
					left.j = world_long.j - world_dir.j * dot_ld;
					left.k = world_long.k - world_dir.k * dot_ld;
				}
				else
				{
					left.i = left.j = left.k = 0.0f;
				}
				if (!(normalize3d(&left) > 1.0e-5f))
				{
					real_vector3d ref;

					if (fabsf(world_dir.k) < 0.9f)
					{
						ref.i = 0.0f;
						ref.j = 0.0f;
						ref.k = 1.0f;
					}
					else
					{
						ref.i = 1.0f;
						ref.j = 0.0f;
						ref.k = 0.0f;
					}
					cross_product3d(&world_dir, &ref, &left);
					if (!(normalize3d(&left) > 1.0e-5f))
						continue;
				}
				cross_product3d(&left, &world_dir, &up);
				if (!(normalize3d(&up) > 1.0e-5f))
					continue;
			}

			if (em->hull_clear_offset > 0.0f && has_dir)
			{
				float lift = em->hull_clear_offset * scale;

				world_pos.x += world_dir.i * lift;
				world_pos.y += world_dir.j * lift;
				world_pos.z += world_dir.k * lift;
			}
			if (!lt_attached_finite(world_pos.x) || !lt_attached_finite(world_pos.y) ||
				!lt_attached_finite(world_pos.z) || !lt_attached_finite(world_dir.i) ||
				!lt_attached_finite(world_dir.j) || !lt_attached_finite(world_dir.k) ||
				!lt_attached_finite(left.i) || !lt_attached_finite(left.j) || !lt_attached_finite(left.k) ||
				!lt_attached_finite(up.i) || !lt_attached_finite(up.j) || !lt_attached_finite(up.k))
				continue;

			out = &lt.lights[count++];
			memset(out, 0, sizeof(*out));
			out->id[0] = (unsigned int)object_index;
			out->id[1] = ((unsigned int)XGPU_LT_LIGHT_SOURCE_ATTACHED << 24) | (table_idx & 0xffffffu);
			out->flags = sky |
				((em->flags & LT_ATTACHED_FLAG_NO_SPECULAR) ? XGPU_LT_LIGHT_NO_SPECULAR : 0u) |
				((em->flags & LT_ATTACHED_FLAG_NO_VOLUME) ? XGPU_LT_LIGHT_NO_VOLUME : 0u);
			/* Keep object/owner unset so the vehicle's own interior surfaces receive light
			and its opaque hull, bulkheads, and benches cast watertight physical shadows. */
			out->object = 0xffffffffu;
			out->owner = 0u;
			out->gel_slot = -1;
			out->gel_tag = -1;
			out->position[0] = out->emitter[0] = world_pos.x;
			out->position[1] = out->emitter[1] = world_pos.y;
			out->position[2] = out->emitter[2] = world_pos.z;
			out->forward[0] = world_dir.i;
			out->forward[1] = world_dir.j;
			out->forward[2] = world_dir.k;
			out->up[0] = up.i;
			out->up[1] = up.j;
			out->up[2] = up.k;
			out->left[0] = left.i;
			out->left[1] = left.j;
			out->left[2] = left.k;
			out->range = em->reach * scale;

			/* Convert full dimensions (WU) to half-extents once here. */
			if (em->shape == LT_ATTACHED_SHAPE_RECTANGLE)
			{
				out->kind = XGPU_LT_LIGHT_RECTANGLE;
				out->emitter_radius = 0.5f * em->full_width * scale;
				out->gel_width = 0.5f * em->full_length * scale;
				out->cone_inner = em->cone_cos_inner;
				out->cone_outer = em->cone_cos_outer;
			}
			else if (em->shape == LT_ATTACHED_SHAPE_CAPSULE)
			{
				out->kind = XGPU_LT_LIGHT_CAPSULE;
				out->emitter_radius = em->radius * scale;
				out->gel_width = 0.5f * em->full_length * scale;
				out->cone_inner = has_dir ? em->cone_cos_inner : -1.0f;
				out->cone_outer = has_dir ? em->cone_cos_outer : -1.0f;
			}
			else if (em->shape == LT_ATTACHED_SHAPE_DISK)
			{
				out->kind = XGPU_LT_LIGHT_SPOT;
				out->emitter_radius = em->radius * scale;
				out->gel_width = 0.0f;
				out->cone_inner = em->cone_cos_inner;
				out->cone_outer = em->cone_cos_outer;
			}
			else
			{
				out->kind = XGPU_LT_LIGHT_POINT;
				out->emitter_radius = em->radius * scale;
				out->gel_width = 0.0f;
				out->cone_inner = -1.0f;
				out->cone_outer = -1.0f;
			}

			out->power_scale = 0.0f;
			out->power[0] = em->power_rgb[0];
			out->power[1] = em->power_rgb[1];
			out->power[2] = em->power_rgb[2];
			peak_power = em->power_rgb[0];
			if (em->power_rgb[1] > peak_power)
				peak_power = em->power_rgb[1];
			if (em->power_rgb[2] > peak_power)
				peak_power = em->power_rgb[2];
			inv_peak = peak_power > 0.0f ? 1.0f / peak_power : 0.0f;
			out->color[0] = em->power_rgb[0] * inv_peak;
			out->color[1] = em->power_rgb[1] * inv_peak;
			out->color[2] = em->power_rgb[2] * inv_peak;
			emitted++;
		}
	}
	if (log)
	{
		double seconds = ((double)game_time_get() + (double)game_time_get_tick_fraction()) / (double)TICKS_PER_SECOND;

		if (seconds < lt_attached_cache.said || seconds - lt_attached_cache.said >= 1.0)
		{
			platform_log("lt lights: attached emitters: %d objects, %d lights emitted", objects_matched, emitted);
			lt_attached_cache.said = seconds;
		}
	}
	return count;
}



/* whether the inputs ride in the stream (xgpu_stream.h's LT_INPUTS): while
the frames are recorded (HALO_RENDER_RECORD), for the replay to build the
list again, or HALO_LT_INPUTS=1 */
static int lt_inputs_sent(void)
{
	static int sent = -1;

	if (sent < 0)
	{
		char const *record = getenv("HALO_RENDER_RECORD");

		sent = lt_switch("HALO_LT_INPUTS") >= 0 ? lt_switch("HALO_LT_INPUTS") : record && *record;
	}
	return sent;
}

/* ---------- public code */

static void lt_lights_frame_timed(struct halo_dynamic_light const *lights, unsigned long long const *keys, long const *objects,
	unsigned long const *owners, unsigned char const *baked, long game_count, long count)
{
	int written, total, window = render.window_index;
	size_t bytes;
	struct lt_inputs *in;
	struct lt_input_light *in_lights;
	struct lt_input_lamp *in_lamps;

	lt_lights_announce(lt_lights_wanted());
	if (!lt_lights_wanted())
		return;
	/* (room for the inputs of every light the frame has, and its lamps':
	lt_lights_room) */
	if (!lt.lamps_room)
		lt.lamps_room = LT_INPUTS_LAMPS_FIRST;
	bytes = sizeof(struct lt_inputs) + (size_t)count * sizeof(struct lt_input_light) +
		(size_t)lt.lamps_room * sizeof(struct lt_input_lamp);
	if (!lt_inputs_room(bytes))
		return;
	in = lt.inputs;
	in_lights = (struct lt_input_light *)(in + 1);
	/* (what the building reads of the game, then the list built from it
	alone: lt_lights_build.c) */
	memset(in, 0, sizeof(*in));
	in->version = LT_INPUTS_VERSION;
	in->window = window;
	lt_gather_sky(in);
	lt_gather_lights(in, in_lights, lights, keys, objects, owners, baked, game_count, count);
	/* (every lamp: where the room ran short of one (each gatherer's
	steps are no more than LT_INPUTS_LAMPS_STEP), the room doubled and the
	lamps taken again, the lights before them kept) */
	for (;;)
	{
		in_lamps = (struct lt_input_lamp *)(in_lights + in->light_count);
		lt_gather_lamps(in, in_lamps);
		lt_gather_particle_lamps(in, in_lamps, lt.lamps_room, in_lights);
		lt_gather_system_lamps(in, in_lamps, lt.lamps_room, in_lights);
		lt_gather_contrail_lamps(in, in_lamps, lt.lamps_room);
		if (in->lamps_in_world <= lt.lamps_room - LT_INPUTS_LAMPS_STEP &&
			in->lamp_count <= lt.lamps_room - LT_INPUTS_LAMPS_STEP)
			break;
		bytes = sizeof(struct lt_inputs) + (size_t)in->light_count * sizeof(struct lt_input_light) +
			(size_t)lt.lamps_room * 2 * sizeof(struct lt_input_lamp);
		if (lt.lamps_room > (1L << 24) || !lt_inputs_room(bytes))
			break;
		lt.lamps_room *= 2;
		in = lt.inputs;
		in_lights = (struct lt_input_light *)(in + 1);
	}
	/* (the game's distance attenuation, the lights' falloff: d3d8_device.c's
	reading of the globals' texture) */
	in->has_falloff = halo_dynamic_lights_falloff(in->falloff, LT_INPUTS_FALLOFF);
	lt_gather_default(in);
	in->bytes = (unsigned int)(sizeof(*in) + in->light_count * sizeof(*in_lights) + in->lamp_count * sizeof(*in_lamps));
	{
		int build_most = lt_lights_build_most(in, in_lights);

		if (!lt_records_room(build_most))
			return;
		written = lt_lights_build_cached(in, in_lights, lt.lights, build_most, &lt.falloff_cache);
		lt_orthonormalize_spot_frames(lt.lights, written);
	}
	lt.frame++;
	if (lt_inputs_sent())
		xgpu_backend_lt_inputs(in, in->bytes, window, lt.frame);
	/* (whether the list is of the level as it starts: its first tick run,
	which may place lights; lt2's bake waits for such a list) */
	xgpu_backend_lt_level_started(game_time_get() >= 1);
	/* (and this frame's share of the level's light sources' triangles, after
	the lights, and of the BSP's still lights, the glows and the object
	lamps: not in the dump; the list's room made for each first, as much as
	it may write) */
	total = written;
	{
		int emitter_need = lt_emitters_pending_count();
		int emitter_room = emitter_need > LT_EMITTERS_A_FRAME ? emitter_need : LT_EMITTERS_A_FRAME + 1;
		int still_need;
		int still_room;
		int limit = XGPU_STREAM_LT_LIGHTS_MAXIMUM - 16384;

		if (total + emitter_room > limit)
			emitter_room = limit - total;
		if (emitter_room > 0 && lt_records_room(total + emitter_room))
			total = lt_emitters_append(lt.lights, total, total + emitter_room);
		still_need = lt_still_prepare(in);
		still_room = still_need > LT_STILL_A_FRAME + 1 ? still_need : LT_STILL_A_FRAME + 1;
		if (total + still_room > limit)
			still_room = limit - total;
		if (still_room > 0 && lt_records_room(total + still_room))
			total = lt_still_append(lt.lights, total, total + still_room);
	}
	total = lt_glows_append(total, in_lights, in->light_count);
	total = lt_attached_emitters_append(total);
	if (lt_records_room(total + in->lamp_count))
		total = lt_lights_build_lamps(in, in_lamps, lt.lights, total, total + in->lamp_count);
	xgpu_backend_lt_lights(lt.lights, total, window, lt.frame);
	lt_dump(written, window);
}

/* (the profiling build's section around it: profile_sections.h) */
PROFILE_SECTION(lt_lights_frame_section, "lt_lights_frame")

void lt_lights_frame(struct halo_dynamic_light const *lights, unsigned long long const *keys, long const *objects,
	unsigned long const *owners, unsigned char const *baked, long game_count, long count)
{
	profile_scope(lt_lights_frame_section, lt_lights_frame_timed(lights, keys, objects, owners, baked, game_count, count);)
}

/* ---------- the objects' sun shadows */

boolean lt_lights_sun_shadow(long object_index)
{
	static int pass_sun = -1;
	struct scenario *scenario;
	struct object_datum const *object;
	struct tag_block const *block;
	char const *sky;
	struct lt_sky_light const *sun = NULL;
	real_vector3d toward, along;
	real_point3d center;
	real radius, reach = 1024.0f;
	long index;
	struct collision_result collision;

	if (pass_sun < 0)
	{
		char const *given = getenv("HALO_LT_SUN");

		pass_sun = !(given && !strcmp(given, "0"));
	}
	if (!pass_sun || object_index == NONE || !lt_lights_pass_on())
		return FALSE;
	/* (a level lit live: every shadow the traced sun's and sky's, never the
	game's projected one, whatever the object's shape in the scene) */
	if (lt_lights_real_sky())
		return object_try_and_get(object_index) != NULL;
	/* (only an object the ray-traced scene holds with a shape of its own,
	which the pass's sun rays meet at any height (the old light pass's sun_share):
	not scenery baked as the structure is, not an item's box, not what the
	scene leaves out (a held weapon, a projectile); the others keep the
	game's shadow) */
	object = object_get(object_index);
	if (!object || object->object.type == _object_type_scenery || !world_rt_object_traced(object_index))
		return FALSE;
	/* (the sky's sun: its narrowest light) */
	scenario = global_scenario_get();
	if (!scenario || scenario->sky_references.count <= 0)
		return FALSE;
	sky = (char const *)scenario_get_sky(lt_sky_index());
	if (!sky)
		return FALSE;
	block = (struct tag_block const *)(sky + LT_SKY_LIGHTS_OFFSET);
	for (index = 0; block->address && index < block->count; index++)
	{
		struct lt_sky_light const *light = (struct lt_sky_light const *)block->address + index;

		if (light->power > 0.0f && (!sun || light->diameter < sun->diameter))
			sun = light;
	}
	if (!sun)
		return FALSE;
	/* (the object's middle in the sun, the structure between them none) */
	vector3d_from_euler_angles2d(&toward, &sun->direction);
	object_get_bounding_sphere(object_index, &center, &radius);
	/* (the structure's surfaces of no material are the sky's, which seal
	the level: the sun comes through them, so the ray goes on past) */
	for (index = 0; index < 8; index++)
	{
		along = toward;
		scale_vector3d(&along, reach, &along);
		if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
			&center, &along, NONE, &collision))
		{
			return TRUE;
		}
		if (collision.type != _collision_result_structure || collision.material_index >= 0)
			return FALSE;
		reach -= collision.t * reach + 0.01f;
		if (reach <= 0.0f)
			return TRUE;
		center = collision.point;
		center.x += 0.01f * toward.i;
		center.y += 0.01f * toward.j;
		center.z += 0.01f * toward.k;
	}
	return FALSE;
}

/* In pure PT (default for display.ray_traced_lighting unless HALO_PT=0), real
 * ray-traced shadowed volumetric spotlight cones replace Halo's flat unshadowed
 * 2D billboard cone meshes (b40_foglamp, b40_volumelight, etc.).
 * Cached once per map so per-draw checks are O(1) pointer comparisons. */
int lt_lights_skip_fake_volume_cone(void const *shader)
{
	static int pt_state = 0;
	static void const *cached_map = NULL;
	static void const *skip_ptrs[6];
	static int skip_count = 0;
	int i;

	if (!shader || !lt_lights_pass_on())
		return 0;
	if (!pt_state)
	{
		char const *pt = getenv("HALO_PT");
		char const *spots = getenv("HALO_PT_VOLUME_SPOTS");

		pt_state = ((!pt || strcmp(pt, "0") != 0) && (!spots || spots[0] != '0')) ? 1 : -1;
	}
	if (pt_state < 0)
		return 0;
	if (cached_map != (void const *)global_scenario_get())
	{
		static char const *const names[6] = {
			"levels\\b40\\shaders\\b40_foglamp",
			"levels\\b40\\shaders\\b40_foglamp_fake",
			"levels\\b40\\shaders\\b40_volumelight",
			"levels\\b40\\shaders\\b40_invisconelight",
			"levels\\b30\\devices\\light fixtures\\shaders\\light fixture vol",
			"levels\\a10\\shaders\\volume light hot"
		};
		static tag const groups[3] = { 'schi', 'sotr', 'scex' };
		int g;

		cached_map = (void const *)global_scenario_get();
		skip_count = 0;
		for (i = 0; i < 6; i++)
		{
			for (g = 0; g < 3; g++)
			{
				long idx = tag_loaded(groups[g], names[i]);

				if (idx != NONE && skip_count < 6)
				{
					skip_ptrs[skip_count++] = tag_get(groups[g], idx);
					break;
				}
			}
		}
	}
	for (i = 0; i < skip_count; i++)
		if (skip_ptrs[i] == shader)
			return 1;
	return 0;
}
