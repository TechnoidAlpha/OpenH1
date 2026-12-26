/*
LT_LIGHTS.H

The one light-transport pass's light list (~/dev/rt2-realtime-design.md,
W4, contract C4): every dynamic light as the game draws it this frame, and
the sky's suns, one record each, handed to the backend (xgpu_stream.h's
LT_LIGHTS) for the pass to light by. port/linux/game/lt_lights.c.

The record is the game's copy of xgpu_stream.h's struct
xgpu_stream_lt_light, member for member (the game does not include the
backend's headers): change both. Every member is 4 bytes, so it lays out
alike in the guest and on the host.
*/

#ifndef LT_LIGHTS_H
#define LT_LIGHTS_H

#ifndef XGPU_STREAM_LT_LIGHTS_MAXIMUM

/* a stream's sanity: a list longer is broken (the list is no fixed size:
as many records as the frame has) */
#define XGPU_STREAM_LT_LIGHTS_MAXIMUM (1 << 20)

/* a light's kind */
enum
{
	/* a sphere emitting every way */
	XGPU_LT_LIGHT_POINT,
	/* a disk facing forward, in a cone (inner and outer cosines), its gel
	(if any) the angular profile */
	XGPU_LT_LIGHT_SPOT,
	/* a one-sided Lambertian disk facing forward (a lit display:
	light_sources.c's panels) */
	XGPU_LT_LIGHT_PANEL,
	/* a sun: forward is toward it, at no distance; its angular diameter */
	XGPU_LT_LIGHT_DIRECTIONAL,
	/* one triangle of the level's static light sources (lt_emitters.c),
	not a light of the list: id[0] its index in the set, id[1] the source
	and the set's generation; object the set's triangles, owner its groups,
	gel_slot its group; position, forward and up its corners (wound to glow
	toward their normal); power its group's radiance */
	XGPU_LT_LIGHT_EMITTER,
	/* one triangle of an object's own lamps this frame (world_rt.c's
	world_rt_lamps: a model's self-illuminated triangles, where they glow,
	moved with it), not a light of the list: id[0] its index this frame,
	object the frame's count, owner its object's ray-traced owner;
	position, forward and up its corners (wound to glow toward their
	normal); power its radiance (linear, the pass's units) */
	XGPU_LT_LIGHT_OBJECT_EMITTER,
	/* the BSP's default lighting (lt_lights_inputs.h's has_default), not a
	light of the list, one a list at most: position its ambient, color and
	forward its first distant light's colour and the direction its light
	travels, power and up its second's; as the tag stores them
	(display-encoded, the lightmap's units). What the game lights an object
	with where no lightmap is under it: lt2 lights an object with it where
	there is no bake (xgpu_vulkan_lt_lights.c's xgpu_vulkan_lt_default
	_lighting) */
	XGPU_LT_LIGHT_DEFAULT_LIGHTING,
	/* a share of the BSP's still lights (lt_lights.c's still survey), not a
	light of the list: id[1] the set's generation, object its size, id[0]
	the share's first index, owner the share's count; its records follow
	it, flagged XGPU_LT_LIGHT_SURVEYED */
	XGPU_LT_LIGHT_STILL_SET,
};
/* a still set's size past which a share's head is not believed (a
sanity bound on a damaged stream, not a cap: the set is every still light
the BSP has, its storage grown to it) */
#define XGPU_STREAM_LT_STILL_MAXIMUM (1 << 20)
/* an XGPU_LT_LIGHT_OBJECT_EMITTER record's flags (xgpu_stream.h's): an
additive part drawn from both sides, which glows toward both */
#define XGPU_LT_LAMP_TWO_SIDED 1u
/* (an additive part: a glow drawn over its object, not shadowed by it) */
#define XGPU_LT_LAMP_ADDITIVE 2u

/* its flags: the first five are the enhanced lights' own
(halo_dynamic_lights.h's HALO_DYNAMIC_LIGHT_*), the same bits */
enum
{
	XGPU_LT_LIGHT_MODELS_ONLY = 1 << 0,
	XGPU_LT_LIGHT_HALO = 1 << 1,
	XGPU_LT_LIGHT_PROJECTILE = 1 << 2,
	XGPU_LT_LIGHT_FLASHLIGHT = 1 << 3,
	XGPU_LT_LIGHT_PANEL_FLAG = 1 << 4,
	/* lit through a gel (gel_tag; gel_slot where the backend has it) */
	XGPU_LT_LIGHT_GEL = 1 << 8,
	/* a glow standing in for light the lightmap already holds
	(light_sources.c's baked) */
	XGPU_LT_LIGHT_BAKED = 1 << 9,
	/* on the first-person weapon (the light datum's flag) */
	XGPU_LT_LIGHT_FIRST_PERSON = 1 << 10,
	/* the static lightmap already holds its direct light on the structure
	(a sun): the pass darkens only its direct share where a dynamic object
	blocks it */
	XGPU_LT_LIGHT_LIGHTMAP_DIRECT = 1 << 11,
	/* the tag's "no specular" */
	XGPU_LT_LIGHT_NO_SPECULAR = 1 << 12,
	/* the tag's "don't light own object" */
	XGPU_LT_LIGHT_NOT_OWN_OBJECT = 1 << 13,
	/* its id is this frame's alone (a light the game gave no handle) */
	XGPU_LT_LIGHT_UNSTABLE_ID = 1 << 14,
	/* (xgpu_stream.h's: a sky light of a level lit live, the sky's dome) */
	XGPU_LT_LIGHT_REAL_SKY = 1 << 15,
	XGPU_LT_LIGHT_SKY_DOME = 1 << 16,
	/* (an EMITTER's: its set solved from the lightmap, the level lit live) */
	XGPU_LT_LIGHT_EMITTER_SOLVED = 1 << 17,
	/* (xgpu_stream.h's: it can never change, from its tags, #1699) */
	XGPU_LT_LIGHT_STILL = 1 << 18,
	/* (xgpu_stream.h's: its emitter is the glowing thing itself, a sphere of
	emitter_radius: a projectile's, a powerup's) */
	XGPU_LT_LIGHT_GLOWING_EMITTER = 1 << 19,
	/* (xgpu_stream.h's: one of the BSP's still lights, after an
	XGPU_LT_LIGHT_STILL_SET record, not a light of the list) */
	XGPU_LT_LIGHT_SURVEYED = 1 << 20,
	/* (xgpu_stream.h's: a vehicle's headlight, a spot with a gel on a
	vehicle) */
	XGPU_LT_LIGHT_HEADLIGHT = 1 << 21,
	/* A nongelled fixture also carries its scenario placement's linear power. The
	three fields are otherwise unused for these lights. The tag power stays in power[]. */
	XGPU_LT_LIGHT_FIXTURE_PLACEMENT = 1 << 22,
	/* A sky directional light whose .sky tag carries a lens_flare reference. */
	XGPU_LT_LIGHT_SUN_FLARE = 1 << 23,
	/* Surface-only micro-emitter excluded from the 3D volumetric air grid and beams. */
	XGPU_LT_LIGHT_NO_VOLUME = 1 << 24,
};

/* an id's source (its high word's top byte; dynamic_lights.c's keys, as
they are, and the suns') */
enum
{
	XGPU_LT_LIGHT_SOURCE_OWN_FIRST = 1, /* 1 to 3: light_sources.c's own lights */
	XGPU_LT_LIGHT_SOURCE_GAME = 4,      /* low word: the light datum's handle (index, salt << 16) */
	XGPU_LT_LIGHT_SOURCE_COPY = 5,      /* a game light's copy on another marker: low word its handle */
	XGPU_LT_LIGHT_SOURCE_SUN = 6,       /* low word: the sky's index << 8 | the light's */
	XGPU_LT_LIGHT_SOURCE_FRAME = 7,     /* low word: the light's place this frame (UNSTABLE_ID) */
	XGPU_LT_LIGHT_SOURCE_EMITTER = 8,   /* an EMITTER's (its high word's low 24 bits the set's generation) */
	XGPU_LT_LIGHT_SOURCE_FIXTURE = 9,   /* a light fixture's (dynamic_lights.c): low word its object's handle */
	XGPU_LT_LIGHT_SOURCE_STILL_SET = 10, /* a STILL_SET record's (its high word's low 24 bits the set's generation) */
	/* an effect's glowing particles or a contrail's ribbon, which have no light
	of their own, as one glowing sphere (lt_lights.c's lt_glows_append): low
	word the effect's or contrail's handle; the high word's low 24 bits its
	kind (0 an effect, 1 + n a contrail's nth piece). A light of the list alone:
	the game draws no dynamic light for it */
	XGPU_LT_LIGHT_SOURCE_EFFECT = 11,
};

/* a gel_slot from here on: the gel's cube map, the ray-traced scene's
texture slot gel_slot - XGPU_LT_GEL_TEXTURE (world_rt.c's world_rt_gel_slot),
projected by the pass as the game's gel pass projects it */
#define XGPU_LT_GEL_TEXTURE 0x10000

/* 148 bytes. Positions in world units; directions unit length. */
struct xgpu_stream_lt_light
{
	/* stable from frame to frame: id[0] low, id[1] high (source << 24) */
	unsigned int id[2];
	/* XGPU_LT_LIGHT_* kind and flags */
	unsigned int kind, flags;
	/* the object it is on (its handle; 0xffffffff none), and that object's
	owner among the ray-traced scene's instances (world_rt_owner: the rays
	leave it out; 0 none) */
	unsigned int object, owner;
	/* the gel: its slot in the backend's flashlight table (xgpu.h's
	XGPU_DYNAMIC_LIGHTS_FLASHLIGHT, the cells' cookie), else its cube map's
	texture slot plus XGPU_LT_GEL_TEXTURE (-1 none); its bitmap tag (-1
	none) */
	int gel_slot, gel_tag;
	/* where it is drawn (a gel's projection origin), and its emitter's
	radius (world units) */
	float position[3], emitter_radius;
	/* its frame, as drawn (a gel's turned by the gel's functions; a sun's
	forward toward the sun); range: the range window's radius,
	(1 - (d / range)^4)^2; a sun's, how far its shadow rays reach (its
	sky tag's test distance; 0 not said) */
	float forward[3], range;
	/* up and the cone's inner cosine (full light; -1 none) */
	float up[3], cone_inner;
	/* left (forward x up) and the cone's outer cosine (none; -1 none) */
	float left[3], cone_outer;
	/* the emitter's middle (the flashlight's lamp on the weapon in hand;
	elsewhere position), and the power's scale k the power was given */
	float emitter[3], power_scale;
	/* linear power: the color as the game draws it, taken to linear
	(^2.2), times k (a sun: color x the tag's power x k); a sun's angular
	diameter (radians, 0 others) */
	float power[3];
	union { float angular_diameter, fixture_power_r; };
	/* the color as the game draws it (0 to 1, gamma; past 1 where the port
	brightens it), for checking; and the gel half-width (tan) where known */
	float color[3];
	union { float gel_width, fixture_power_g; };
	/* the radius of the spot specular pass the game draws it with
	(rasterizer_xbox_environment.c's rasterizer_environment_specular_spot_
	light_begin: a spot with a gel and a highlight, its tag's specular
	radius multiplier times its radius; world units), 0 none */
	union { float spot_specular_radius, fixture_power_b; };
};

typedef char lt_light_size_assert[sizeof(struct xgpu_stream_lt_light) == 148 ? 1 : -1];

#endif

/* a node-attached moving dynamic emitter (lt_lights.c's
lt_attached_emitters_append: low word the object's handle, high word's low
24 bits the emitter's table index; kept outside XGPU_STREAM_LT_LIGHTS_MAXIMUM
so host files that include xgpu_stream.h before lt_lights.h also see it) */
#ifndef XGPU_LT_LIGHT_SOURCE_ATTACHED
#define XGPU_LT_LIGHT_SOURCE_ATTACHED 12u
#endif

/* the frame's lights, from dynamic_lights.c's dynamic_lights_submit (the
enhanced lights, after lights_preprocess_scene): its lights as drawn
(count of them, the first game_count the rasterizer's, then its copies and
its own), each one's key, object, owner and whether it is baked. Builds the
list when it is wanted (HALO_LT_LIGHTS, or the ray-traced lighting on:
lt_lights_pass_on), sends it, and dumps it (HALO_LT_LIGHTS_DUMP) */
struct halo_dynamic_light;
void lt_lights_frame(struct halo_dynamic_light const *lights, unsigned long long const *keys, long const *objects,
	unsigned long const *owners, unsigned char const *baked, long game_count, long count);

/* whether the light-transport pass draws an object's sun shadow, so that
the game's own (render_objects.c's projected shadow) is not drawn too: the
pass on with its suns (the ray-traced lighting, HALO_LT_SUN not 0), the object not
scenery, its middle in the sky's sun (no structure toward it). Render-only:
a collision test, nothing changed */
boolean lt_lights_sun_shadow(long object_index);

/* whether the list is sent (HALO_LT_LIGHTS, or the ray-traced lighting on:
lt_lights_pass_on): the frame before's registers are then kept for the pre-pass's
twins' motion too (motion_vectors.c) */
boolean lt_lights_sent(void);

/* the effects' lights' emitters (render-only notes; nothing the game
reads): the effect whose parts are being made (effects.c's effect_update,
NONE none), the frame's earlier one returned to put back after; a light
an effect's light part made (its handle, NONE none); a particle made
while an effect makes its parts. lt_lights.c then gives an effect's light
the spread of its effect's glowing particles (lt_lights_inputs.h's
visible_radius), a sphere's */
long lt_lights_effect_making(long effect_index);
void lt_lights_effect_light(long light_index);
void lt_lights_effect_particle(long particle_index);
/* ... and a particle system made while an effect makes its parts (an
explosion's fireball) */
void lt_lights_effect_particle_system(long system_index);
/* whether an effect has a glowing particle alive (one the light pass lights
by as a lamp: lt_lights.c's glowing particles), with the pass on: its light
is then its particles' own (light_sources.c leaves the effect be) */
int lt_lights_effect_glows(long effect_index);
/* whether an object has a glow of its own the pass lights by: a glowing
particle, particle system or contrail on it, or a lamp of its (world_rt.c's
object lamps, on its top parent), with the pass on (light_sources.c leaves
its hand-made lights of it be) */
int lt_lights_object_glows(long object_index);
/* a new map: the glowing particles' sprites' means found again */
void lt_lights_particles_new_map(void);

/* whether the ray-traced lighting (the light-transport pass) is on:
display.ray_traced_lighting where the GPU has ray queries and the dynamic
lights are enhanced. Off,
nothing of the pass or of the light model it brings runs: the dynamic
lights, the flashlight and the surfaces are master's */
int lt_lights_pass_on(void);
/* (render.c's render_frame) a frame's drawing begun (TRUE) or ended (FALSE):
between them lt_lights_pass_on is decided once, at the begin, not by a
setting's lookup at each of its many calls a frame (every object, draw and
light asks it); outside them, as it is now */
void lt_lights_pass_frame(int begun);
/* ... were display.ray_traced_lighting on (lighting) and display.dynamic_lights
"enhanced" (enhanced 1, 0 not, -1 as the front end took it up): the same
decision for the menus' choices before they are kept (menu_functions.c's
rt_lighting_on, which dims the older ray-traced rows it supersedes) */
int lt_lights_pass_chosen(int lighting, int enhanced);
/* whether the level is lit live with the pass on: the lightmap dropped, the
pass's lights (the sky's, the glowing surfaces', the fixtures', the
objects', the dynamic ones) and their bounce the whole light. Every BSP
(HALO_LT_REAL_SKY=0 overrides, checking) */
int lt_lights_real_sky(void);
/* the level's static light sources (lt_emitters.c): whether the loaded
BSP has glowing surfaces by the one rule (the level then lit live); whether
they are the per-BSP solve from its lightmap instead (HALO_LT_EMITTERS=
solved, the check); and this frame's share of their records, after count
records of lights (at most maximum in all, LT_EMITTERS_A_FRAME of them at
most): the count of all */
#define LT_EMITTERS_A_FRAME 192
int lt_emitters_live(void);
int lt_emitters_fitted(void);
int lt_emitters_append(struct xgpu_stream_lt_light *lights, int count, int maximum);
/* the share of the loaded level's fog the pass lights physically (lt_fog_levels.c's
table: 0 its fog at Classic's brightness, 1, every level not listed, lit
physically), sent with the window's fog (xgpu_stream.h's FOG) */
float lt_fog_level_lit(void);
/* the backend told when the pass is turned on or off: each frame, and as a
map's pipelines are prepared (d3d8_device.c's halo_gpu_prepare), so that
the light-transport variant of the shaders is the one prepared before the
first light list comes */
void lt_lights_update(void);

#endif
