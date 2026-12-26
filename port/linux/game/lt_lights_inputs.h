/* the most lamps a vehicle's headlight is read from (the markers of its
vehicle's lens flares in front of it: a Warthog's four on its grille) */
#define LT_HEADLIGHT_LAMPS_MOST 16

/*
LT_LIGHTS_INPUTS.H

The light list's inputs: everything of the game's state the list's building
(port/linux/game/lt_lights_build.c) reads in a frame, gathered by
lt_lights.c from the game (its lights as drawn, what their tags, objects and
the level say of them, the sky, the object lamps and the camera), so that
the same building runs on them in the game and again, rebuilt and reloaded
alone, in the replay (xgpu_stream.h's LT_INPUTS, sent before the frame's
LT_LIGHTS; port/tools/replay's light-list unit, HALO_LT_UNIT).

Plain data: every member is 4 bytes and there are no pointers, so it lays
out alike in the guest and on the host. The record is the header, then
light_count struct lt_input_light, then lamp_count struct lt_input_lamp.
*/

#ifndef LT_LIGHTS_INPUTS_H
#define LT_LIGHTS_INPUTS_H

/* the layout's version: raised when a member changes (an older recording's
inputs are then not taken) */
#define LT_INPUTS_VERSION 8
/* the sky's lights taken (the sky tag's block) */
#define LT_INPUTS_SKY_LIGHTS 64
/* (the frame's lights: every one dynamic_lights_submit gives, the inputs'
room grown to them, lt_lights.c) */
/* the object lamps taken: every one, the inputs' room for them first this
many (lt_lights.c doubles it to the frame's lamps), and the most a
gatherer takes in one step (a system particle's four) */
#define LT_INPUTS_LAMPS_FIRST 4096
#define LT_INPUTS_LAMPS_STEP 4
/* the game's distance attenuation's samples, 0 to the radius
(xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_FALLOFF) */
#define LT_INPUTS_FALLOFF 32

/* one of the frame's lights (dynamic_lights_submit's: halo_dynamic_light and
its key, object, owner and baked), and what the game says of it */
struct lt_input_light
{
	/* struct halo_dynamic_light's, as drawn */
	float position[3], axis[3], radius, color[3];
	unsigned int flags;
	float cone_scale, cone_offset;
	/* dynamic_lights.c's key (low, high), the object it is on (NONE -1),
	its owner as recorded, whether baked */
	unsigned int key[2];
	int object;
	unsigned int owner, baked;
	/* the rasterizer's light at this index (rasterizer_lights.lights[]),
	where there is one: its up, and its tag's runtime falloff and cutoff
	cosines, flags, gel bitmap (NONE -1) and specular radius multiplier;
	has_definition 0 none */
	unsigned int has_drawn;
	float drawn_up[3];
	unsigned int has_definition;
	float falloff_cosine, cutoff_cosine;
	unsigned int definition_flags;
	int gel_index;
	float specular_radius_multiplier;
	/* a game light's datum flagged first-person */
	unsigned int first_person;
	/* the gel pass's frame (rasterizer_environment_port_gel, the game's
	lights only), has_gel 0 none */
	unsigned int has_gel;
	float gel_forward[3], gel_up[3], gel_left[3];
	/* the first-person weapon's flashlight lamp on its object
	(first_person_weapon_flashlight_lamp), has_lamp 0 none */
	unsigned int has_lamp;
	float lamp[3];
	/* the object it is on (its own, else the one its key names: an own
	light's, a firer's flames'): there (object_try_and_get), a projectile,
	a vehicle, and its ray-traced owner (world_rt_owner of its
	world_proxies_source_rays_object: a held weapon's holder's) */
	unsigned int carrier_exists, carrier_projectile, carrier_owner, carrier_vehicle;
	/* a vehicle's headlight's lamps (lt_lights.c's lt_headlight_lamps): the
	markers its vehicle's lens flares stand on in front of it, each a lamp
	its light is shared among (lt_lights_build.c); lamp_count 0 none, its
	light from where the game puts it */
	unsigned int lamp_count;
	union
	{
		float lamps[LT_HEADLIGHT_LAMPS_MOST][3];
		/* A fixture cannot be a vehicle headlight. Its placement occupies these
		previously zero words. A version 8 recording without it still reads as zero. */
		struct { float color[3], intensity; } fixture;
	};
	/* the radius of what is seen to glow where it is (world units; 0
	nothing seen: a point): a projectile's, its object's bounding sphere;
	an effect's light (the game's from the effect's light part, an own
	light of an effect), the effect's live particles' as one disk of their
	whole area, sqrt(sum of their radii squared) */
	float visible_radius;
	/* whether that is a glow whole about the light (lt_lights.c's
	lt_gather_visible: a projectile's, a powerup's own, an effect's glowing
	particles), its light a sphere of the visible radius */
	unsigned int glowing;
	/* its gel's texture slot among the ray-traced scene's (world_rt.c's
	world_rt_gel_slot: the gel's cube map, which the light pass projects as
	the gel pass does), 0 none */
	unsigned int gel_texture_slot;
	/* whether it can never change its power, colour or place, from its tags
	(lt_lights.c's lt_light_still; xgpu_stream.h's XGPU_LT_LIGHT_STILL: a
	hint the backend demotes where it sees a change, #1699) */
	unsigned int still;
};

/* high bit carried in struct lt_input_sky_light.flags when the sky tag's light
has a lens_flare reference (preserves LT_INPUTS_VERSION 8 layout) */
#define LT_INPUT_SKY_LIGHT_SUN_FLARE (1u << 31)

/* one of the sky's lights, as the tag has it, its direction worked out (the
game's vector3d_from_euler_angles2d, HALO_LT_SUN_ANGLES applied) */
struct lt_input_sky_light
{
	float direction[3], up[3];
	float color[3], power, diameter;
	unsigned int flags;
	/* the tag's test distance: how far the lightmap tool traced the
	light's shadow rays (world units) */
	float test_distance;
};

/* one object lamp (world_rt.c's world_rt_lamps, world_rt_lamp_sides) */
struct lt_input_lamp
{
	float corners[9], radiance[3];
	unsigned int owner, sides;
};

struct lt_inputs
{
	unsigned int version, bytes;
	/* the frame's lights: count, and the first game_count the game's (the
	rasterizer's window's, then those past it: dynamic_lights_beyond);
	the window */
	int light_count, game_count, window;
	/* the sky (the one the most BSP clusters name): there, its index, lit
	live (lt_lights_real_sky), its lights, its outdoor ambient color and
	power */
	int has_sky, sky_index, live, sky_light_count;
	struct lt_input_sky_light sky_lights[LT_INPUTS_SKY_LIGHTS];
	float ambient_color[3], ambient_power;
	/* the camera (render.camera.position), the object lamps: their count
	in the world, those taken, whether the sides are known */
	float camera[3];
	int lamps_in_world, lamp_count, has_sides;
	/* the game's distance attenuation (globals' rasterizer data: the
	volume every light's diffuse pass samples at d / radius), as stored
	(gamma), at d / radius = i / (LT_INPUTS_FALLOFF - 1): d3d8_device.c's
	reading of it; has_falloff 0 not read */
	int has_falloff;
	float falloff[LT_INPUTS_FALLOFF];
	/* the BSP's default lighting: what the game lights an object with where
	no lightmap is under it (object_lights.c's lights_distant_lighting_at
	_point: the BSP's own where its ambient's red is not 0, else the game's
	default_object_lighting), as the tag stores it (display-encoded, the
	lightmap's units): its ambient, its two distant lights' colours and the
	directions their light travels; has_default 0 none */
	int has_default;
	float default_ambient[3], default_color[2][3], default_direction[2][3];
};

/* (lt_lights_build.c) the lights' records and the suns' after them, every
float finite, into records (maximum of room: LT_LIGHTS_BUILD_MOST holds
every one): their count; then the object lamps after count of them, no
more than maximum: the count with them */
#define LT_LIGHTS_BUILD_MOST(in) ((in)->light_count + (in)->sky_light_count + 2)
struct xgpu_stream_lt_light;
/* Owned by the gathering context, never part of a recorded input. */
struct lt_falloff_cache
{
	int valid;
	float falloff[LT_INPUTS_FALLOFF], energy;
};
int lt_lights_build_most(struct lt_inputs const *in, struct lt_input_light const *lights);
int lt_lights_build_cached(struct lt_inputs const *in, struct lt_input_light const *lights,
	struct xgpu_stream_lt_light *records, int maximum, struct lt_falloff_cache *cache);
int lt_lights_build_list(struct lt_inputs const *in, struct lt_input_light const *lights,
	struct xgpu_stream_lt_light *records, int maximum);
int lt_lights_build_lamps(struct lt_inputs const *in, struct lt_input_lamp const *lamps,
	struct xgpu_stream_lt_light *lights, int count, int maximum);

#endif
