/*
ACOUSTIC_GAME.C

audio.propagation "enhanced" (prototype; port/linux/src/acoustic.h says what
it is) in the game: the loaded structure BSP's collision triangles, each of
its collision material's kind, and its clusters joined by its cluster
portals (a door resting across one shuts it, as door_portals.c shuts it to
the lights) are the scene; each 3D sound placed in the world
(sound_manager.c, update_channels) has its path from where it is to the
listener worked out about fifteen times a second (each channel in turn,
and at once when a door opens or shuts or the channel takes a new sound),
smoothed each update, and handed to its voice (sound_dsound_xbox.c,
dsound_port_set_channel_acoustic) as the direction it is heard from and
what it loses on the way. "xbox", the default, does none of it: no voice is
told anything, and the mix is the Xbox's to the bit.

Read only: the game's sounds, clusters, doors and settings are read; what
the game simulates is untouched (its own obstruction, game_sound.c, is
still worked out and still drives the "xbox" mix and anything else that
reads it); nothing is saved or goes between machines.

debug.audio_propagation_key: Scroll Lock switches audio.propagation for the run
(sdl_platform.c), for listening tests.
*/

#include "cseries.h"
#include "ai/ai_scenario_definitions.h"
#include "objects/object_types.h"
#include "scenario/scenario_definitions.h"
#include "real_math.h"
#include "effects/weather_particle_systems.h"
#include "devices/device_machines.h"
#include "game/game_globals.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "physics/collision_bsp_definitions.h"
#include "physics/collision_model_definitions.h"
#include "physics/collision_models.h"
#include "scenario/scenario.h"
#include "shaders/shader_definitions.h"
#include "sound/game_sound.h"
#include "sound/sound_classes.h"
#include "structures/structures.h"
#include "structures/structure_bsp_definitions.h"
#include <errno.h>
#include "tag_files/tag_groups.h"

#include "world_scene.h"
#include "acoustic_gpu.h"
#include "../src/acoustic.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* (the C library's allocator, which the scene's thread may call, not the
game's debug one, cseries.h's) */
#undef malloc
#undef free
#undef calloc
#undef strdup
#undef realloc

/* port/linux/src/port_config.c */
const char *config_string(const char *name);
double config_real(const char *name);
int config_boolean(const char *name);
unsigned long config_changes(void);
/* port/linux/src (halo.log) */
void platform_log(const char *format, ...);
/* source/main/console.c */
void console_printf(boolean clear, const char *format, ...);
/* SDL's clock */
unsigned long long SDL_GetTicksNS(void);
void SDL_Delay(unsigned int milliseconds);
/* port/linux/game/frames_clock.c */
int frames_clock(unsigned long *milliseconds);
/* port/linux/game/door_portals.c */
boolean door_portals_portal_shut(short portal_index);
real door_portals_portal_covered(short portal_index);
/* source/sound/sound_dsound_xbox.c: a voice's path (on FALSE: the Xbox's
again); place in the voice's own space (the listener's, DirectSound's axes),
levels in millibels added to the voice's own */
void dsound_port_set_channel_acoustic(short virtual_channel_index, boolean on, float const *place,
	long direct, long direct_hf, long room, long reflection_count, float const *reflections, float const *coupled);
void dsound_port_set_channel_late_only(short virtual_channel_index, boolean late_only);
/* (S5) the listener's room shaped by the level's (NULL: the game's) */
void dsound_port_set_room_shape(float const *shape);
/* (S6) sounds within a meter heard near */
void dsound_port_set_near_field(boolean on);
/* (survey #15) height heard sharper through the mixer's HRTF */
void dsound_sdl_set_elevation_cues(int on);
/* (clarity F1) the HRTF equalised to its diffuse field */
void dsound_sdl_set_diffuse_eq(int on);
/* (survey #11) far sounds heard late, as far as sound takes to travel */
void dsound_sdl_set_arrival_delay(int on);
/* (survey #21) rain on the listener */
void dsound_sdl_set_rain(float amount);

enum
{
	/* the channels followed (the sound manager's, 3D and stereo, are fewer) */
	ACOUSTIC_GAME_CHANNELS = 128,
	/* the cluster portals taken (past them, none is) */
	ACOUSTIC_GAME_MAXIMUM_PORTALS = 4096,
};

/* how often a channel's path is worked out again (each in turn) */
#define ACOUSTIC_GAME_UPDATE_SECONDS (1.0f / 15.0f)
/* S5: a room's decay from rays bounced in it (acoustic_room_estimate), how
much of it the mixer's room takes over the game's I3DL2 room, and how loud
another room's tail is heard through the doorways (of the voice's direct
sound, through an open way) */
#define ACOUSTIC_GAME_ROOM_RAYS 128
#define ACOUSTIC_GAME_ROOM_BOUNCES 16
#define ACOUSTIC_GAME_ROOM_BLEND 0.5f
#define ACOUSTIC_GAME_TAIL_LEVEL 0.03f
/* inhouse (round 7 step 4): the listener's room traced from where the
listener is (acoustic_room_trace: rays from the listener, an arrival heard
back at each bounce, their decay fitted), four times a second on its own
thread; its decays smoothed (in the logarithm, a weight a trace: about a
second to settle) and the mixer's room shaped by them as they change by a
twentieth, in place of the listener's cluster's (S5). Leave-out letter t */
#define ACOUSTIC_GAME_TRACE_SECONDS 0.25f
#define ACOUSTIC_GAME_TRACE_RAYS 256
#define ACOUSTIC_GAME_TRACE_BOUNCES 6
#define ACOUSTIC_GAME_TRACE_WEIGHT 0.3f
#define ACOUSTIC_GAME_TRACE_CHANGE 0.05f
/* (the mixer's room shaped by the trace: in shaped_cluster) */
#define ACOUSTIC_GAME_TRACED_ROOM (-2)
/* (S4) the frequencies an octave band's loudness is averaged over */
#define ACOUSTIC_GAME_LOUDNESS_POINTS 16
/* a sound's size, world units (30 cm): the rays start over it */
#define ACOUSTIC_GAME_SOURCE_RADIUS 0.1f
/* inhouse: a vehicle's engine (sound class vehicle_engine) is heard as the
body it comes from, not a point: its sound spread over the vehicle's width
(world units, 6 m: a Warthog's or a Ghost's, seen from the chase camera
about 40 degrees across, narrowing with distance; the mixer, the voice's
width), and sent to the room as the world's other sounds are (wet 0.5, -12
dB) in place of the class's -26 dB, which left the driven Warthog's engine,
always dead ahead of the chase camera at one level, dry in the middle of
the head. Its place stays where the game puts it (the vehicle's origin) */
#define ACOUSTIC_GAME_ENGINE_WIDTH 2.0f
#define ACOUSTIC_GAME_ENGINE_ROOM_LIFT 1400
/* inhouse: a sound within its minimum distance (the player's own gun, 0.25
wu off the eye; footsteps, a grenade at the feet) is played at the minimum
distance's level, so its early reflections are reckoned from there (the
sound's own minimum distance in place of S4's 0.5 wu floor): a small room
answers the player's own shot as it answers a gun at that distance. No
reflection louder than the sound */
#define ACOUSTIC_GAME_REFLECTION_FLOOR 0.5f
/* inhouse (survey #1): an environment shader's type (shader_definitions'),
and a weather polyhedron as the BSP holds it (tag_schema_collision.c's): a
shelter the designers marked in an outdoor cluster, where no rain or snow
falls (weather_particle_systems.c: a point on the inside of all its planes) */
#define ACOUSTIC_GAME_SHADER_ENVIRONMENT 3
struct acoustic_game_weather_polyhedron
{
	real_point3d bounding_sphere_center;
	real bounding_sphere_radius;
	long unused;
	struct tag_block planes;
};
static int acoustic_game_left_out(char part);

/* the structure's cluster portal, as structures.c and door_portals.c have it */
struct acoustic_game_cluster_portal
{
	short cluster_indices[2];
	long plane_index;
	real_point3d centroid;
	real bounding_radius;
	unsigned long flags;
	long unused[6];
	struct tag_block vertices;
};

/* a scene built on its own thread (acoustic_game_scene): the game's thread
copies the BSP's triangles, their materials, its clusters and portals; the
thread puts the triangles in order (the hierarchy: 55 ms on a10's first
BSP, a hitch in play), and the game takes the scene once it is done, its
voices heard as "xbox" until then */
struct acoustic_game_build
{
	struct acoustic_scene scene;
	struct world_scene_triangles triangles;
	int *materials;
	/* inhouse (survey #12): each triangle's ground (ACOUSTIC_GROUND_*; NULL
	all hard) */
	unsigned char *grounds;
	unsigned long long copied_ns, built_ns;
	int done; /* (__atomic) */
};

typedef char acoustic_game_cluster_portal_size[sizeof(struct acoustic_game_cluster_portal) == 0x40 ? 1 : -1];
/* (the host takes the scene's triangles and portals as they are) */
typedef char acoustic_game_triangle_size[sizeof(struct acoustic_triangle) == 52 ? 1 : -1];
typedef char acoustic_game_portal_size[sizeof(struct acoustic_portal) == 48 ? 1 : -1];
typedef char acoustic_game_gpu_triangle_match[sizeof(struct acoustic_triangle) == sizeof(struct acoustic_gpu_triangle) ? 1 : -1];
typedef char acoustic_game_gpu_room_match[sizeof(struct acoustic_room) == sizeof(struct acoustic_gpu_room) ? 1 : -1];

struct acoustic_game_channel
{
	boolean on; /* its voice told (and so to be told when it stops) */
	boolean late_only_set; /* upgrade #5: late_only state sent to DirectSound */
	boolean has_result; /* upgrade #1: has a completed worker trace result */
	boolean needs_trace; /* upgrade #1: waiting for worker trace result */
	boolean trace_scheduled; /* upgrade #1: ever scheduled a trace for this sound */
	unsigned long long pulled_seq; /* upgrade #1: last worker batch applied */
	long sound_index;
	unsigned long long computed_at, smoothed_at;
	struct acoustic_path path;
	struct acoustic_voice voice;
	/* its early reflections (S4), worked out with its path: world space */
	int reflection_count;
	struct acoustic_reflection reflections[ACOUSTIC_REFLECTIONS];
	/* (S5) its room when it is not the listener's and heard through doorways */
	short coupled_cluster;
	/* inhouse (survey #4): the share of its room's reverberant power the
	doorways let into the listener's (acoustic_room_chain_transfer; 0 none) */
	float joined;
	/* the doors' count of changes it was last worked out with */
	unsigned long doors_seen;
	/* inhouse (survey #12): soft ground's effect on it, worked out with its
	path (grounded FALSE: none) */
	boolean grounded;
	struct acoustic_ground_effect ground;
	/* inhouse (survey #17): whether it is under water, worked out with its
	path */
	boolean underwater;
	/* inhouse (survey #18): the share of its face the vehicles between hide,
	worked out with its path (only when dynamic OBBs are inactive) */
	float occluded;
	/* inhouse (survey #22): where it and the listener were when its path
	was last worked out, and how many updates since it was kept as it was */
	float kept_source[3], kept_listener[3];
	int kept;
};

/* a cluster's room worked out on its own thread (3 ms or so: a hitch on the
game's), one at a time; the scene is only read, and kept until it is done */
struct acoustic_game_room_job
{
	struct acoustic_scene const *scene;
	float point[3];
	short cluster;
	unsigned long seed;
	struct acoustic_room room;
	unsigned long long took_ns;
	int done; /* (__atomic) */
};

static struct
{
	/* audio.propagation, read again as the settings change */
	boolean read;
	unsigned long read_at;
	boolean enhanced;
	/* (for the bench: the in-tree engine's own time, ns, and its calls:
	paths, reflections, rooms) */
	unsigned long long costs[3], cost_counts[3];
	/* inhouse (survey #22): the paths kept as they were, for the bench */
	unsigned long long kept_count;
	/* inhouse (survey #22): the paths traced with half the rays (leave-out H) */
	unsigned long long lod_count;
	/* the scene, of which BSP (NONE: none) */
	boolean built;
	short bsp_index;
	void const *structure;
	struct acoustic_scene scene;
	/* the scene being built for that BSP (its thread running: building) */
	boolean building;
	pthread_t thread;
	struct acoustic_game_build *build;
	/* the door state the portals were last given, and its count */
	unsigned long doors_changed;
	unsigned long long doors_checked_at;
	/* the listener's cluster, for the place it was found at */
	real_point3d listener_position;
	short listener_cluster;
	boolean listener_found;
	/* inhouse (survey #17): whether the listener is under water there */
	boolean listener_underwater;
	/* inhouse (survey #18): the vehicles near the listener, as bodies in
	the way, found again each update of the sound manager's */
	struct acoustic_occluder occluders[ACOUSTIC_OCCLUDERS];
	int occluder_count;
	/* inhouse (survey #21): the wind at the listener, 0 still to 1 strong
	(ACOUSTIC_GAME_WIND_STRONG), found again each update of the sound
	manager's */
	float wind;
	/* inhouse (survey #21): the rain falling on the listener, 0 none to 1
	(its share of streaks), found again each update of the sound manager's;
	heard, the same eased over about a third of a second, for the far
	sounds' masking */
	float rain, rain_heard;
	/* the walls round the listener, for the reflections: found again as the
	listener moves, at most about fifteen times a second */
	struct acoustic_walls walls;
	boolean walls_found;
	unsigned long long walls_at;
	/* S5: each cluster's room (its decay), worked out the first time a
	sound or the listener is in it, from that point (one a sound manager's
	update at most); the cluster the mixer's room is shaped by (NONE: not
	shaped) */
	struct acoustic_room *rooms;
	unsigned char *room_known;
	int room_count;
	/* the room being worked out (its thread running: room_working) */
	boolean room_working;
	pthread_t room_thread;
	struct acoustic_game_room_job *room_job;
	/* inhouse (survey #3): every cluster's room baked at load on its own
	thread (acoustic_room_bake), or read back from the local cache; the
	clusters done so far (__atomic), and a stop asked of it */
	struct acoustic_room *baked;
	/* (survey #10: each cluster's furnishing, its objects' absorption area
	by band, counted as the bake starts; the bake as traced, before it is
	furnished, as the cache keeps it) */
	float (*furnish)[ACOUSTIC_BANDS];
	struct acoustic_room *bake_raw;
	float (*bake_points)[ACOUSTIC_BAKE_POINTS][3];
	unsigned char *bake_point_count;
	int baked_done, bake_stop;
	boolean bake_working;
	/* (prebake: the bake begun for this scene while inhouse; a bake runs
	only then, its rooms traced by inhouse's rules) */
	boolean bake_tried;
	pthread_t bake_thread;
	/* inhouse (survey #20): the listener probes, baked after the rooms on
	the bake's thread (or read back from the local cache) unless left out
	(F, or b with the rooms), ready once probes_ready; how many of the
	listener's rooms they gave */
	struct acoustic_probes probes;
	int probes_ready;
	boolean probes_wanted;
	unsigned long long seeds_key; /* (the reachable-floor seeds' key, mixed into the probes' cache key) */
	unsigned long probe_heard;
	short shaped_cluster;
	boolean shaped;
	/* inhouse: the listener's room traced (its thread running:
	trace_working), when last, its decays smoothed and those the mixer's
	room was last shaped by; (for the bench) its time and count */
	struct acoustic_game_room_job *trace_job;
	boolean trace_working, trace_started, traced;
	pthread_t trace_thread;
	unsigned long long traced_at, trace_ns;
	unsigned long trace_seed, traces;
	float trace_decay[ACOUSTIC_BANDS], trace_sent[ACOUSTIC_BANDS];
	/* (survey #8: its escaped share and opening, smoothed as its decays;
	opened: they hold one, open sky's alone too; upgrade #5: mean free path
	and heard absorption area, log-smoothed for FDN sizing & level) */
	float trace_open, trace_opening[3];
	float trace_path, trace_area;
	boolean opened;
	struct acoustic_game_channel channels[ACOUSTIC_GAME_CHANNELS];
	/* each channel's sound and its class, as it started
	(acoustic_game_voice_started) */
	long class_sounds[ACOUSTIC_GAME_CHANNELS];
	short classes[ACOUSTIC_GAME_CHANNELS];
	float minimums[ACOUSTIC_GAME_CHANNELS];
} acoustic_game;

/* ---------- the clock

With the frames' time fixed (debug.fixed_step, debug.frame_time: the tests,
footage), the paths are timed by the frames' clock and the scene's and
rooms' threads are waited for, so that two runs of the same input hear the
same (frames_clock.c); otherwise by the computer's clock, not waited for */
static boolean acoustic_game_paced(void)
{
	return frames_clock(NULL) ? TRUE : FALSE;
}

static unsigned long long acoustic_game_now(void)
{
	unsigned long milliseconds;

	if (frames_clock(&milliseconds))
		return (unsigned long long)milliseconds * 1000000ULL;
	return SDL_GetTicksNS();
}

/* ---------- the setting */

static void acoustic_game_bake_mode(boolean may_start);
static boolean acoustic_game_bake_write(char const *path, void const *head, size_t head_size, void const *more,
	size_t more_size, void const *body, size_t body_size);

static boolean acoustic_game_enhanced(void)
{
	if (!acoustic_game.read || acoustic_game.read_at != config_changes())
	{
		char const *value = config_string("audio.propagation");
		boolean inhouse = value && !strcmp(value, "inhouse");
		boolean enhanced = inhouse || (value && !strcmp(value, "enhanced"));

		/* (switched while playing, Scroll Lock: said on the screen) */
		if (acoustic_game.read && (enhanced != acoustic_game.enhanced ||
			inhouse != (acoustic_inhouse != 0)))
		{
			console_printf(FALSE, "3D audio: %s", inhouse ? "inhouse" : enhanced ? "enhanced" :
				"xbox (original)");
		}
		if (!acoustic_game.read || enhanced != acoustic_game.enhanced ||
			inhouse != (acoustic_inhouse != 0))
		{
			platform_log("audio.propagation: %s", inhouse ? "inhouse" : enhanced ? "enhanced" : "xbox");
			/* (the paths worked out again the new way) */
			if (inhouse != (acoustic_inhouse != 0))
			{
				int n;

				for (n = 0; n < ACOUSTIC_GAME_CHANNELS; n++)
				{
					acoustic_game.channels[n].computed_at = 0;
					acoustic_game.channels[n].needs_trace = TRUE;
					if (!inhouse && acoustic_game.channels[n].late_only_set)
					{
						dsound_port_set_channel_late_only((short)n, FALSE);
						acoustic_game.channels[n].late_only_set = FALSE;
					}
				}
			}
		}
		acoustic_inhouse = inhouse ? 1 : 0;
		/* (prebake: a bake still going stopped, unkept, once inhouse is
		left; begun again by the scene on the way back) */
		acoustic_game_bake_mode(FALSE);
		/* (survey #13: leave-out k, every wall as its material's table has it) */
		acoustic_thickness_on = acoustic_game_left_out('k') ? 0 : 1;
		/* (survey #6: leave-out q, each sound's way searched for again) */
		acoustic_routes_on = acoustic_game_left_out('q') ? 0 : 1;
		/* (survey #19: leave-out C, first-order reflections alone) */
		acoustic_second_order_on = acoustic_game_left_out('C') ? 0 : 1;
		/* (survey #5: leave-out m, no way over a hill or rock) */
		acoustic_edges_on = acoustic_game_left_out('m') ? 0 : 1;
		acoustic_game.read = TRUE;
		acoustic_game.read_at = config_changes();
		acoustic_game.enhanced = enhanced;
	}
	return acoustic_game.enhanced;
}

/* ---------- the scene */

/* a collision material's kind as acoustic.c's (the stone's, by default:
dirt, sand, snow, ice, rubber, plastic) */
static int acoustic_game_material(struct structure_bsp *structure, short material_index, unsigned char flags)
{
	short type;

	/* (the sky's surfaces, of no collision material, and invisible ones (the
	surface's flag, bit 1): no wall, an opening ("inhouse" alone hears it so;
	r9: c10's, a30's and b30's sky lids heard as stone ceilings outdoors) */
	if (material_index < 0 || (flags & 2))
		return ACOUSTIC_OPEN;
	if (material_index >= structure->collision_materials.count)
		return ACOUSTIC_STONE;
	/* (survey #1: a two-sided sheet (bit 0) drawn alpha-tested, an
	environment shader's cut-out (its flags' bit 0, after the shader's own
	0x28 bytes): a grate or a fence, sound's opening too; a two-sided sheet
	drawn solid, b40's dome and control glass, stays a wall. Leave-out o) */
	if ((flags & 1) && !acoustic_game_left_out('o'))
	{
		struct structure_collision_material const *material = TAG_BLOCK_GET_ELEMENT(&structure->collision_materials,
			material_index, struct structure_collision_material);
		struct shader const *shader = material->shader.index != NONE ? shader_definition_get(material->shader.index) :
			NULL;

		if (shader && shader->base.type == ACOUSTIC_GAME_SHADER_ENVIRONMENT &&
			(*(unsigned short const *)((char const *)shader + sizeof(struct shader)) & 1))
		{
			return ACOUSTIC_OPEN;
		}
	}
	type = TAG_BLOCK_GET_ELEMENT(&structure->collision_materials, material_index,
		struct structure_collision_material)->runtime_physics_material_type;
	switch (type)
	{
	case _material_glass:
	case _material_force_field:
		return ACOUSTIC_GLASS;
	case _material_thin_metal:
	case _material_hollow_metal:
		return ACOUSTIC_METAL_THIN;
	case _material_thick_metal:
		return ACOUSTIC_METAL_THICK;
	case _material_wood:
		return ACOUSTIC_WOOD;
	default:
		return ACOUSTIC_STONE;
	}
}

/* inhouse (survey #12): a collision material's ground (hard but for dirt,
sand, snow and leaves) */
static int acoustic_game_ground(struct structure_bsp *structure, short material_index)
{
	if (material_index < 0 || material_index >= structure->collision_materials.count)
		return ACOUSTIC_GROUND_HARD;
	switch (TAG_BLOCK_GET_ELEMENT(&structure->collision_materials, material_index,
		struct structure_collision_material)->runtime_physics_material_type)
	{
	case _material_dirt:
		return ACOUSTIC_GROUND_DIRT;
	case _material_sand:
		return ACOUSTIC_GROUND_SAND;
	case _material_snow:
		return ACOUSTIC_GROUND_SNOW;
	case _material_leaves:
		return ACOUSTIC_GROUND_LEAVES;
	default:
		return ACOUSTIC_GROUND_HARD;
	}
}

/* a cluster portal as a rectangle: its centroid, and half axes along its
widest way and across it, in its plane, that hold its polygon */
static void acoustic_game_add_portal(struct acoustic_scene *scene, struct acoustic_game_cluster_portal const *portal)
{
	real_point3d const *points = (real_point3d const *)portal->vertices.address;
	long count = portal->vertices.count, n;
	float centre[3] = { portal->centroid.x, portal->centroid.y, portal->centroid.z };
	float normal[3] = { 0.0f, 0.0f, 0.0f }, u[3] = { 0.0f, 0.0f, 0.0f }, v[3], u_size = 0.0f, v_size = 0.0f, size;
	int axis;

	if (!points || count < 3)
	{
		/* (no polygon: a point the size of its bounding sphere, open) */
		float r = portal->bounding_radius;
		float a[3] = { r, 0.0f, 0.0f }, b[3] = { 0.0f, 0.0f, r };

		acoustic_scene_add_portal(scene, portal->cluster_indices[0], portal->cluster_indices[1],
			centre, a, b);
		return;
	}
	/* (its normal by Newell's way, its widest way from the centroid) */
	for (n = 0; n < count; n++)
	{
		real_point3d const *p = &points[n], *q = &points[(n + 1) % count];
		float offset[3] = { p->x - centre[0], p->y - centre[1], p->z - centre[2] };
		float distance = offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2];

		normal[0] += (p->y - q->y) * (p->z + q->z);
		normal[1] += (p->z - q->z) * (p->x + q->x);
		normal[2] += (p->x - q->x) * (p->y + q->y);
		if (distance > u_size)
		{
			u_size = distance;
			memcpy(u, offset, sizeof(u));
		}
	}
	size = sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
	if (size < 1e-9f || u_size < 1e-12f)
	{
		/* (a polygon of no area: as one without) */
		float r = portal->bounding_radius;
		float a[3] = { r, 0.0f, 0.0f }, b[3] = { 0.0f, 0.0f, r };

		acoustic_scene_add_portal(scene, portal->cluster_indices[0], portal->cluster_indices[1],
			centre, a, b);
		return;
	}
	for (axis = 0; axis < 3; axis++)
	{
		normal[axis] /= size;
		u[axis] /= sqrtf(u_size);
	}
	v[0] = normal[1] * u[2] - normal[2] * u[1];
	v[1] = normal[2] * u[0] - normal[0] * u[2];
	v[2] = normal[0] * u[1] - normal[1] * u[0];
	u_size = 0.0f;
	for (n = 0; n < count; n++)
	{
		float offset[3] = { points[n].x - centre[0], points[n].y - centre[1], points[n].z - centre[2] };
		float along_u = fabsf(offset[0] * u[0] + offset[1] * u[1] + offset[2] * u[2]);
		float along_v = fabsf(offset[0] * v[0] + offset[1] * v[1] + offset[2] * v[2]);

		u_size = along_u > u_size ? along_u : u_size;
		v_size = along_v > v_size ? along_v : v_size;
	}
	for (axis = 0; axis < 3; axis++)
	{
		u[axis] *= u_size;
		v[axis] *= v_size;
	}
	acoustic_scene_add_portal(scene, portal->cluster_indices[0], portal->cluster_indices[1], centre, u, v);
}

/* (the scene's own thread) the triangles in, in order */
static void *acoustic_game_build_thread(void *argument)
{
	struct acoustic_game_build *build = argument;
	unsigned long long started = SDL_GetTicksNS();
	long n;

	for (n = 0; n < build->triangles.count; n++)
	{
		float const *p = &build->triangles.positions[n * 9];

		if (build->grounds)
			acoustic_scene_set_ground(&build->scene, build->grounds[n]);
		acoustic_scene_add_triangle(&build->scene, p, p + 3, p + 6, build->materials[n]);
	}
	acoustic_scene_build(&build->scene);
	build->built_ns = SDL_GetTicksNS() - started;
	__atomic_store_n(&build->done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* the build let go of (waited for, if its thread runs); keep: its scene
kept by the caller */
static void acoustic_game_build_end(boolean keep)
{
	struct acoustic_game_build *build = acoustic_game.build;

	if (!build)
		return;
	if (acoustic_game.building)
		pthread_join(acoustic_game.thread, NULL);
	acoustic_game.building = FALSE;
	world_scene_triangles_free(&build->triangles);
	free(build->materials);
	free(build->grounds);
	if (!keep)
		acoustic_scene_dispose(&build->scene);
	free(build);
	acoustic_game.build = NULL;
}

static void acoustic_game_room_end(boolean keep);
static void acoustic_game_trace_end(boolean keep);
static void acoustic_game_bake_start(void);
static void acoustic_game_bake_end(void);
static void acoustic_game_ray_start(void);
static void acoustic_game_ray_stop(void);
static void acoustic_game_obb_cache_reset(void);

static void acoustic_game_rooms_free(void)
{
	acoustic_game_bake_end();
	acoustic_game.bake_tried = FALSE;
	acoustic_game_room_end(FALSE);
	acoustic_game_trace_end(FALSE);
	acoustic_game.trace_started = FALSE;
	acoustic_game.traced = FALSE;
	acoustic_game.opened = FALSE;
	acoustic_game.trace_path = 0.0f;
	acoustic_game.trace_area = 0.0f;
	free(acoustic_game.rooms);
	free(acoustic_game.room_known);
	acoustic_game.rooms = NULL;
	acoustic_game.room_known = NULL;
	acoustic_game.room_count = 0;
	if (acoustic_game.shaped)
		dsound_port_set_room_shape(NULL);
	acoustic_game.shaped = FALSE;
	acoustic_game.shaped_cluster = NONE;
}

static void acoustic_game_dispose_scene(void)
{
	acoustic_game_ray_stop();
	acoustic_game_obb_cache_reset();
	acoustic_game_build_end(FALSE);
	acoustic_game_rooms_free();
	acoustic_scene_dispose(&acoustic_game.scene);
	acoustic_game.built = FALSE;
	acoustic_game.structure = NULL;
	acoustic_game.bsp_index = NONE;
}

/* inhouse: each campaign map's air, Celsius and percent humidity, from what
it shows (the Autumn's decks; the ring's grass, snow, swamp and canyons); any
other map, 20 C and 50% (acoustic.c, air_decibels). Leave-out a: all maps
the default */
static void acoustic_game_air(void)
{
	static struct
	{
		char const *map;
		float celsius, humidity;
	} const climates[] =
	{
		{ "levels\\a10\\a10", 20.0f, 40.0f }, /* the Autumn: ship's air */
		{ "levels\\a30\\a30", 18.0f, 60.0f }, /* the ring's grassland */
		{ "levels\\a50\\a50", 15.0f, 60.0f }, /* night canyon, the Covenant ship */
		{ "levels\\b30\\b30", 28.0f, 80.0f }, /* tropical island */
		{ "levels\\b40\\b40", -5.0f, 70.0f }, /* snow */
		{ "levels\\c10\\c10", 18.0f, 95.0f }, /* swamp */
		{ "levels\\c20\\c20", 15.0f, 50.0f }, /* the Library */
		{ "levels\\c40\\c40", -5.0f, 70.0f }, /* snow */
		{ "levels\\d20\\d20", 20.0f, 60.0f }, /* the Covenant ship, crashed in the swamp */
		{ "levels\\d40\\d40", 20.0f, 40.0f }, /* the Autumn's engines */
	};
	char const *name = global_scenario_index != NONE ? tag_get_name(global_scenario_index) : NULL;
	size_t k;

	acoustic_set_air(0.0f, 0.0f);
	for (k = 0; name && !acoustic_game_left_out('a') && k < sizeof(climates) / sizeof(climates[0]); k++)
		if (!csstrcasecmp(name, climates[k].map))
		{
			acoustic_set_air(climates[k].celsius, climates[k].humidity);
			platform_log("audio.propagation: %s's air (inhouse) %.0f C, %.0f%% humidity: %.4f dB/m at 5 kHz", name,
				(double)climates[k].celsius, (double)climates[k].humidity,
				(double)acoustic_air_decibels(5000.0f, climates[k].celsius, climates[k].humidity));
			break;
		}
}

/* the scene of the loaded BSP (built the first time it is wanted, again
when the BSP changes, on its own thread): FALSE while there is none */
/* HALO_ACOUSTIC_DUMP=<prefix>: the scene's triangles written to
<prefix>_bsp<n>.bin as the acoustics take them (an investigation's: "AD01",
the count, then each triangle's 9 floats, its acoustic material, its
collision material and its surface's flags), and its collision materials
and clusters logged */
static void acoustic_game_dump(struct structure_bsp *structure, short bsp_index, struct acoustic_game_build const *build)
{
	char const *prefix = getenv("HALO_ACOUSTIC_DUMP");
	char path[1024];
	FILE *file;
	long n;

	if (!prefix || !*prefix)
		return;
	for (n = 0; n < structure->collision_materials.count; n++)
	{
		struct structure_collision_material const *material = TAG_BLOCK_GET_ELEMENT(&structure->collision_materials, n,
			struct structure_collision_material);

		platform_log("audio.propagation: dump: bsp %d collision material %ld type %d shader %s", bsp_index, n,
			material->runtime_physics_material_type, material->shader.name ? material->shader.name : "(none)");
	}
	for (n = 0; n < structure->clusters.count; n++)
	{
		struct structure_cluster const *cluster = TAG_BLOCK_GET_ELEMENT(&structure->clusters, n, struct structure_cluster);

		platform_log("audio.propagation: dump: bsp %d cluster %ld sky %d sound environment %d", bsp_index, n,
			cluster->sky_index, cluster->sound_environment_palette_index);
	}
	snprintf(path, sizeof(path), "%s_bsp%d.bin", prefix, bsp_index);
	file = fopen(path, "wb");
	if (!file)
		return;
	fwrite("AD01", 1, 4, file);
	fwrite(&build->triangles.count, sizeof(long), 1, file);
	for (n = 0; n < build->triangles.count; n++)
	{
		signed char material = (signed char)build->materials[n];
		short collision = build->triangles.materials ? build->triangles.materials[n] : -1;
		unsigned char flags = build->triangles.flags ? build->triangles.flags[n] : 0;

		fwrite(&build->triangles.positions[n * 9], sizeof(float), 9, file);
		fwrite(&material, 1, 1, file);
		fwrite(&collision, sizeof(short), 1, file);
		fwrite(&flags, 1, 1, file);
	}
	fclose(file);
	platform_log("audio.propagation: dump: %ld triangles written to %s", build->triangles.count, path);
}


/* inhouse: the reachable-floor filter's seeds (acoustic_probes_seeds), on
the game's thread as the scene is built: where the scenario's players start
(its own and its encounters'), where its bipeds, vehicles, weapons and
equipment are placed, and where its AI start and stand (squads' starting
locations, firing positions); a seed no place is near (another bsp's) finds
none. Leave-out R: none (every place probed). Returns the seeds' key for
the probes' cache, 0 none */
static void acoustic_game_seed_add(float **seeds, int *count, int *capacity, real_point3d const *at)
{
	if (*count >= *capacity)
	{
		int grown_capacity = *capacity ? *capacity * 2 : 256;
		float *grown = realloc(*seeds, (size_t)grown_capacity * 3 * sizeof(*grown));

		if (!grown)
			return;
		*seeds = grown;
		*capacity = grown_capacity;
	}
	(*seeds)[*count * 3 + 0] = at->x;
	(*seeds)[*count * 3 + 1] = at->y;
	(*seeds)[*count * 3 + 2] = at->z;
	(*count)++;
}

static unsigned long long acoustic_game_seeds(void)
{
	static const short types[] = { _object_type_biped, _object_type_vehicle, _object_type_weapon, _object_type_equipment };
	struct scenario *scenario = global_scenario_try_and_get();
	float *seeds = NULL;
	int count = 0, capacity = 0, players = 0, objects = 0, ai = 0;
	unsigned long long key = 1469598103934665603ULL;
	long n, m, k;
	size_t b;

	if (!scenario || acoustic_game_left_out('R'))
	{
		acoustic_probes_seeds(NULL, 0);
		return 0;
	}
	for (n = 0; n < scenario->players.count; n++)
		acoustic_game_seed_add(&seeds, &count, &capacity,
			&TAG_BLOCK_GET_ELEMENT(&scenario->players, n, struct player_starting_location)->position);
	players = count;
	for (k = 0; k < (long)NUMBEROF(types); k++)
	{
		long size = 0;
		struct tag_block *block = scenario_get_object_type_scenario_datums(scenario, types[k], &size);

		for (n = 0; block && size > 0 && n < block->count; n++)
			acoustic_game_seed_add(&seeds, &count, &capacity,
				&((struct scenario_object_datum *)tag_block_get_element_with_size(block, n, size))->position);
	}
	objects = count - players;
	for (n = 0; n < scenario->ai_encounters.count; n++)
	{
		struct encounter_definition *encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, n,
			struct encounter_definition);

		for (m = 0; m < encounter->squads.count; m++)
		{
			struct squad_definition *squad = TAG_BLOCK_GET_ELEMENT(&encounter->squads, m, struct squad_definition);

			for (k = 0; k < squad->starting_locations.count; k++)
				acoustic_game_seed_add(&seeds, &count, &capacity,
					&TAG_BLOCK_GET_ELEMENT(&squad->starting_locations, k, struct actor_starting_location)->position);
		}
		for (m = 0; m < encounter->firing_positions.count; m++)
			acoustic_game_seed_add(&seeds, &count, &capacity,
				&TAG_BLOCK_GET_ELEMENT(&encounter->firing_positions, m, struct firing_position_definition)->position);
		for (m = 0; m < encounter->player_starting_locations.count; m++)
			acoustic_game_seed_add(&seeds, &count, &capacity,
				&TAG_BLOCK_GET_ELEMENT(&encounter->player_starting_locations, m,
					struct encounter_player_starting_location)->position);
	}
	ai = count - players - objects;
	if (!acoustic_probes_seeds(seeds, count))
		count = 0;
	for (b = 0; b < (size_t)count * 3 * sizeof(float); b++)
		key = (key ^ ((unsigned char const *)seeds)[b]) * 1099511628211ULL;
	free(seeds);
	platform_log("audio.propagation: reachable-floor seeds: %d (%d players' starts, %d placed objects, %d AI)", count,
		players, objects, ai);
	return count > 0 ? key : 0;
}

static boolean acoustic_game_scene(void)
{
	struct structure_bsp *structure = global_scenario_try_and_get() ? global_structure_bsp_get() : NULL;
	short bsp_index = structure ? global_structure_bsp_index : NONE;
	struct acoustic_game_build *build;
	unsigned long long started;
	long n;

	if (acoustic_game.structure == structure && acoustic_game.bsp_index == bsp_index &&
		(acoustic_game.built || acoustic_game.build))
	{
		if (acoustic_game.built)
		{
			acoustic_game_bake_mode(TRUE);
			return TRUE;
		}
		/* (its thread done: the scene taken) */
		build = acoustic_game.build;
		if (acoustic_game.building && !__atomic_load_n(&build->done, __ATOMIC_ACQUIRE))
		{
			/* (in step with the frames: waited for) */
			if (!acoustic_game_paced())
				return FALSE;
			pthread_join(acoustic_game.thread, NULL);
			acoustic_game.building = FALSE;
		}
		acoustic_game.scene = build->scene;
		platform_log("audio.propagation: bsp %d, %d triangles, %d clusters, %d portals (copied in %.1f ms on the "
			"game's thread, built in %.1f ms on its own)", bsp_index, acoustic_game.scene.triangle_count,
			acoustic_game.scene.cluster_count, acoustic_game.scene.portal_count, (double)build->copied_ns / 1e6,
			(double)build->built_ns / 1e6);
		{
			float median[ACOUSTIC_MATERIALS];
			int count[ACOUSTIC_MATERIALS];

			acoustic_thickness_medians(&acoustic_game.scene, median, count);
			platform_log("audio.propagation: walls' median thickness (m, of walls known): stone %.2f (%d), thick metal %.2f (%d), "
				"thin metal %.2f (%d), glass %.3f (%d), wood %.2f (%d)", median[0], count[0], median[1], count[1], median[2],
				count[2], median[3], count[3], median[4], count[4]);
		}
		acoustic_game_build_end(TRUE);
		acoustic_adaptive_rays = 1;
		/* (a world unit is 10 feet: sound's 343 m/s, and the walls looked for
		to 30 m; inhouse, distant walls' echoes to 95 m, the mixer's longest
		echo, ACOUSTIC_ECHO_SECONDS, there and back) */
		acoustic_speed_of_sound = 343.0f / 3.048f;
		acoustic_reflection_range = 30.0f / 3.048f;
		acoustic_echo_range = acoustic_game_left_out('d') ? 0.0f : 95.0f / 3.048f;
		acoustic_game_air();
		acoustic_game.built = TRUE;
		acoustic_game.seeds_key = acoustic_game_seeds();
		acoustic_game.walls_found = FALSE;
		acoustic_game_rooms_free();
		acoustic_game.room_count = acoustic_game.scene.cluster_count;
		acoustic_game.rooms = calloc(acoustic_game.room_count ? acoustic_game.room_count : 1, sizeof(struct acoustic_room));
		acoustic_game.room_known = calloc(acoustic_game.room_count ? acoustic_game.room_count : 1, 1);
		acoustic_game.bake_tried = FALSE;
		acoustic_game_bake_mode(TRUE);
		acoustic_game.listener_found = FALSE;
		acoustic_game_ray_start();
		return TRUE;
	}
	acoustic_game_dispose_scene();
	started = SDL_GetTicksNS();
	build = structure ? calloc(1, sizeof(*build)) : NULL;
	if (!build)
		return FALSE;
	if ( !world_scene_static_triangles(bsp_index, &build->triangles))
	{
		static short logged_bsp_index = -2;

		if (structure && logged_bsp_index != bsp_index)
			platform_log("audio.propagation: bsp %d has no collision geometry (heard as \"xbox\")", bsp_index);
		logged_bsp_index = structure ? bsp_index : -2;
		free(build);
		return FALSE;
	}
	build->materials = malloc((size_t)(build->triangles.count ? build->triangles.count : 1) * sizeof(int));
	if (!build->materials)
	{
		world_scene_triangles_free(&build->triangles);
		free(build);
		return FALSE;
	}
	for (n = 0; n < build->triangles.count; n++)
	{
		build->materials[n] = acoustic_game_material(structure,
			build->triangles.materials ? build->triangles.materials[n] : -1,
			build->triangles.flags ? build->triangles.flags[n] : 0);
	}
	build->grounds = malloc((size_t)(build->triangles.count ? build->triangles.count : 1));
	for (n = 0; build->grounds && n < build->triangles.count; n++)
		build->grounds[n] = (unsigned char)acoustic_game_ground(structure,
			build->triangles.materials ? build->triangles.materials[n] : -1);
	acoustic_game_dump(structure, bsp_index, build);
	/* (the clusters are the game's, given with each path: none is found by
	its box) */
	for (n = 0; n < structure->clusters.count; n++)
	{
		float empty_minimum[3] = { 1.0f, 1.0f, 1.0f }, empty_maximum[3] = { -1.0f, -1.0f, -1.0f };

		acoustic_scene_add_cluster(&build->scene, empty_minimum, empty_maximum);
	}
	for (n = 0; n < MIN(structure->cluster_portals.count, ACOUSTIC_GAME_MAXIMUM_PORTALS); n++)
	{
		acoustic_game_add_portal(&build->scene, TAG_BLOCK_GET_ELEMENT(&structure->cluster_portals, n,
			struct acoustic_game_cluster_portal));
	}
	build->copied_ns = SDL_GetTicksNS() - started;
	acoustic_game.build = build;
	acoustic_game.structure = structure;
	acoustic_game.bsp_index = bsp_index;
	acoustic_game.building = pthread_create(&acoustic_game.thread, NULL, acoustic_game_build_thread, build) == 0;
	/* (no thread to be had: built here, the hitch and all) */
	if (!acoustic_game.building)
		acoustic_game_build_thread(build);
	/* (in step with the frames: taken at once, waited for) */
	return acoustic_game_paced() ? acoustic_game_scene() : FALSE;
}

/* (door state is polled into ray_staging on the main thread and applied +
Dijkstra'd on the async ray worker thread; see acoustic_game_doors_poll) */

static short acoustic_game_cluster(real_point3d const *point)
{
	struct location location;

	scenario_location_from_point(&location, point);
	return location.cluster_index;
}

/* inhouse (survey #18; leave-out B): the vehicles within
ACOUSTIC_GAME_OCCLUDER_RANGE of the listener as bodies in the way: each its
bounding sphere, ACOUSTIC_GAME_OCCLUDER_SHRINK of it (a sphere round a
vehicle is mostly air above and about it) */
#define ACOUSTIC_GAME_OCCLUDER_RANGE (60.0f / 3.048f)
#define ACOUSTIC_GAME_OCCLUDER_SHRINK 0.5f

/* inhouse (survey #22): how many updates in turn a still sound's path is
kept (15: a second), and how far (world units, summed over the axes: 3 cm)
it or the listener may have moved for it to count as still */
#define ACOUSTIC_GAME_KEEP_MOST 15
#define ACOUSTIC_GAME_KEEP_MOVED 0.01f

/* inhouse (survey #22; leave-out H): past how many times its minimum
distance a voice's path is traced with half the rays (8: about 18 dB
under its loudest) */
#define ACOUSTIC_GAME_LOD_FAR 8.0f

/* inhouse (survey #21): the wind in the listener's cluster (its weather
palette's, wind.c's, read only), as a share of a strong wind
(ACOUSTIC_GAME_WIND_STRONG world units a second: about 15 m/s); 0 where the
cluster has no weather or leave-out D */
#define ACOUSTIC_GAME_WIND_STRONG 5.0f
static void acoustic_game_wind(real_point3d const *listener)
{
	struct structure_bsp const *structure = acoustic_game.structure;
	short cluster = acoustic_game.listener_cluster, palette;
	real_vector3d wind;
	float speed;

	acoustic_game.wind = 0.0f;
	if (!acoustic_inhouse || acoustic_game_left_out('D') || !structure || cluster < 0 ||
		cluster >= structure->clusters.count)
	{
		return;
	}
	palette = TAG_BLOCK_GET_ELEMENT(&structure->clusters, cluster, struct structure_cluster)->weather_palette_index;
	if (palette == NONE)
		return;
	scenario_get_current_from_weather_palette(listener, &wind, FLAG(_scenario_current_simple_bit), palette);
	speed = sqrtf(wind.i * wind.i + wind.j * wind.j + wind.k * wind.k) / ACOUSTIC_GAME_WIND_STRONG;
	acoustic_game.wind = speed > 1.0f ? 1.0f : speed;
}
/* inhouse (survey #1, #21): whether a point is in one of the weather
polyhedra, the shelters the designers marked in outdoor clusters where no
rain or snow falls */
static int acoustic_game_sheltered(real_point3d const *point)
{
	struct structure_bsp const *structure = acoustic_game.structure;
	long n;

	for (n = 0; structure && n < structure->weather_polyhedra.count; n++)
	{
		struct acoustic_game_weather_polyhedron const *polyhedron = TAG_BLOCK_GET_ELEMENT(&structure->weather_polyhedra,
			n, struct acoustic_game_weather_polyhedron);
		real radius = polyhedron->bounding_sphere_radius;
		long k;

		if (distance_squared3d(point, &polyhedron->bounding_sphere_center) > radius * radius)
			continue;
		for (k = 0; k < polyhedron->planes.count; k++)
		{
			if (plane3d_distance_to_point(TAG_BLOCK_GET_ELEMENT(&polyhedron->planes, k, real_plane3d), point) < 0.0f)
				break;
		}
		if (k == polyhedron->planes.count && k > 0)
			return 1;
	}
	return 0;
}

/* inhouse (survey #21): audio.inhouse_rain_level, how loud rain is heard
where it falls on the listener, 0 (none) to 1; 0.25, a soft hiss under the
game (about -46 dBFS), until the user's listening says otherwise */
#define ACOUSTIC_GAME_RAIN_LEVEL 0.25f
static float acoustic_game_rain_level(void)
{
	static unsigned long read_at;
	static float level = ACOUSTIC_GAME_RAIN_LEVEL;
	static int read;

	if (!read || read_at != config_changes())
	{
		double value = config_real("audio.inhouse_rain_level");

		level = value > 1.0 ? 1.0f : value > 0.0 ? (float)value : 0.0f;
		read_at = config_changes();
		read = 1;
	}
	return level;
}

/* inhouse (survey #21): the rain on the listener: its cluster's weather
(read only) falling as streaks (weather_particle_system_port_streaks: rain,
not snow), outside the weather polyhedra; to the mixer as its bed's level
(dsound_sdl_set_rain). 0 where none falls, in every mode but inhouse, or
leave-out G */
static float acoustic_game_rain_given = -1.0f;
static void acoustic_game_rain(real_point3d const *listener)
{
	struct structure_bsp const *structure = acoustic_game.structure;
	short cluster = acoustic_game.listener_cluster, palette;
	float rain = 0.0f, level = acoustic_game_rain_level(), heard;
	static struct structure_bsp const *listed;

	/* (traced: each weather's rain share, once a BSP) */
	if (structure && structure != listed && getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE"))
	{
		long n;

		for (n = 0; n < structure->weather_palette.count; n++)
			platform_log("acoustic rain: weather %ld streaks %.2f", n, (double)weather_particle_system_port_streaks((short)n));
		platform_log("acoustic rain: %ld weathers, %ld shelters", (long)structure->weather_palette.count,
			(long)structure->weather_polyhedra.count);
		listed = structure;
	}
	if (acoustic_inhouse && !acoustic_game_left_out('G') && level > 0.0f && structure &&
		cluster >= 0 && cluster < structure->clusters.count)
	{
		palette = TAG_BLOCK_GET_ELEMENT(&structure->clusters, cluster, struct structure_cluster)->weather_palette_index;
		if (palette != NONE && palette < structure->weather_palette.count)
		{
			rain = (float)weather_particle_system_port_streaks(palette);
			if (rain > 0.0f && acoustic_game_sheltered(listener))
				rain = 0.0f;
		}
	}
	if (rain != acoustic_game.rain && getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE"))
		platform_log("acoustic rain: cl %d rain %.2f level %.2f", cluster, rain, level);
	acoustic_game.rain = rain;
	acoustic_game.rain_heard += (rain - acoustic_game.rain_heard) * 0.1f;
	if (acoustic_game.rain_heard < 1e-3f && rain <= 0.0f)
		acoustic_game.rain_heard = 0.0f;
	heard = rain * level;
	if (heard != acoustic_game_rain_given)
	{
		dsound_sdl_set_rain(heard);
		acoustic_game_rain_given = heard;
	}
}
/* (none heard: the setting turned off, or no scene, as between levels) */
static void acoustic_game_rain_off(void)
{
	acoustic_game.rain = acoustic_game.rain_heard = 0.0f;
	if (acoustic_game_rain_given != 0.0f)
	{
		dsound_sdl_set_rain(0.0f);
		acoustic_game_rain_given = 0.0f;
	}
}
/* upgrade #3: cached local-space model AABBs and dynamic OBB collector
(vehicles, doors, lifts/platforms within 60 world units of the listener) */
#define ACOUSTIC_GAME_OBB_RANGE 60.0f
#define ACOUSTIC_GAME_OBB_CACHE 128

struct acoustic_obb_bounds
{
	long definition_index;
	float center[3];
	float half[3];
	int material;
	boolean valid;
};

static struct acoustic_obb_bounds acoustic_obb_cache[ACOUSTIC_GAME_OBB_CACHE];
static int acoustic_obb_cache_count;

static void acoustic_game_obb_cache_reset(void)
{
	acoustic_obb_cache_count = 0;
}

static struct acoustic_obb_bounds const *acoustic_game_obb_bounds(long definition_index, real fallback_radius)
{
	struct object_definition const *def;
	struct acoustic_obb_bounds *entry;
	float mn[3], mx[3], r;
	boolean has_box = FALSE;
	int i, k;

	for (i = 0; i < acoustic_obb_cache_count; i++)
	{
		if (acoustic_obb_cache[i].definition_index == definition_index)
			return &acoustic_obb_cache[i];
	}
	if (acoustic_obb_cache_count < ACOUSTIC_GAME_OBB_CACHE)
		entry = &acoustic_obb_cache[acoustic_obb_cache_count++];
	else
		entry = &acoustic_obb_cache[(unsigned long)definition_index % ACOUSTIC_GAME_OBB_CACHE];
	memset(entry, 0, sizeof(*entry));
	entry->definition_index = definition_index;
	entry->material = ACOUSTIC_METAL_THICK;
	def = object_definition_get(definition_index);
	if (def && def->object.collision_model.index != NONE)
	{
		struct collision_model const *coll = collision_model_definition_get(def->object.collision_model.index);

		if (coll)
		{
			real_rectangle3d const *pf = &coll->pathfinding_box;

			if (pf->x0 < pf->x1 && pf->y0 < pf->y1 && pf->z0 < pf->z1 &&
				(pf->x1 - pf->x0) > 1.0e-4f && (pf->y1 - pf->y0) > 1.0e-4f && (pf->z1 - pf->z0) > 1.0e-4f)
			{
				mn[0] = pf->x0; mx[0] = pf->x1;
				mn[1] = pf->y0; mx[1] = pf->y1;
				mn[2] = pf->z0; mx[2] = pf->z1;
				has_box = TRUE;
			}
			else if (coll->nodes.count > 0)
			{
				long n_idx, v_idx;

				mn[0] = mn[1] = mn[2] = 1.0e30f;
				mx[0] = mx[1] = mx[2] = -1.0e30f;
				for (n_idx = 0; n_idx < coll->nodes.count; n_idx++)
				{
					struct collision_node const *node = TAG_BLOCK_GET_ELEMENT(&coll->nodes, n_idx, struct collision_node);

					if (node->bsps.count <= 0)
						continue;
					{
						struct collision_bsp const *bsp = TAG_BLOCK_GET_ELEMENT(&node->bsps, 0, struct collision_bsp);

						for (v_idx = 0; v_idx < bsp->vertices.count; v_idx++)
						{
							struct collision_vertex const *v = TAG_BLOCK_GET_ELEMENT(&bsp->vertices, v_idx,
								struct collision_vertex);

							if (v->point.x < mn[0]) mn[0] = v->point.x;
							if (v->point.y < mn[1]) mn[1] = v->point.y;
							if (v->point.z < mn[2]) mn[2] = v->point.z;
							if (v->point.x > mx[0]) mx[0] = v->point.x;
							if (v->point.y > mx[1]) mx[1] = v->point.y;
							if (v->point.z > mx[2]) mx[2] = v->point.z;
							has_box = TRUE;
						}
					}
					/* (node 0 is the primary hull; only scan other nodes if node 0 had no vertices) */
					if (has_box)
						break;
				}
			}
		}
	}
	if (has_box)
	{
		for (k = 0; k < 3; k++)
		{
			entry->center[k] = 0.5f * (mn[k] + mx[k]);
			entry->half[k] = 0.5f * (mx[k] - mn[k]);
		}
	}
	else
	{
		r = def && def->object.bounding_radius > 0.0f ? def->object.bounding_radius : fallback_radius;
		r *= 0.6f;
		if (def)
		{
			entry->center[0] = def->object.bounding_offset.x;
			entry->center[1] = def->object.bounding_offset.y;
			entry->center[2] = def->object.bounding_offset.z;
		}
		entry->half[0] = entry->half[1] = entry->half[2] = r;
	}
	for (k = 0; k < 3; k++)
	{
		if (entry->half[k] < 0.02f)
			entry->half[k] = 0.02f;
	}
	entry->valid = TRUE;
	return entry;
}

static int acoustic_game_collect_obbs(real_point3d const *listener, struct acoustic_obb *out, int max_count)
{
	struct object_iterator iterator;
	float dists[ACOUSTIC_DYNAMIC_OBBS];
	float range_sq = ACOUSTIC_GAME_OBB_RANGE * ACOUSTIC_GAME_OBB_RANGE;
	int count = 0;

	if (!acoustic_inhouse || acoustic_game_left_out('B') || !listener || !out || max_count <= 0)
		return 0;
	if (max_count > ACOUSTIC_DYNAMIC_OBBS)
		max_count = ACOUSTIC_DYNAMIC_OBBS;
	object_iterator_new(&iterator, _object_mask_vehicle | _object_mask_machine, 0);
	while (object_iterator_next(&iterator))
	{
		struct object_datum *object = object_get(iterator.index);
		struct object_definition const *def;
		struct acoustic_obb_bounds const *bounds;
		real_point3d const *sphere_c;
		float dx, dy, dz, dist_sq;
		real_point3d origin;
		real_vector3d fwd_v, up_v;
		float fwd[3], left[3], up[3], len, scale;
		struct acoustic_obb obb;
		int slot, k;

		if (!object || TEST_FLAG(object->object.flags, _object_no_collisions_bit))
			continue;
		def = object_definition_get(object->definition_index);
		if (!def || def->object.collision_model.index == NONE)
			continue;
		sphere_c = &object->object.bounding_sphere_center;
		dx = sphere_c->x - listener->x;
		dy = sphere_c->y - listener->y;
		dz = sphere_c->z - listener->z;
		dist_sq = dx * dx + dy * dy + dz * dz;
		if (dist_sq > range_sq)
			continue;
		/* (skip completely open/retracted doors) */
		if (object->object.type == _object_type_machine)
		{
			struct machine_definition const *mdef = machine_definition_get(object->definition_index);
			struct machine_datum const *mach = machine_get(iterator.index);

			if (mdef && mach && mdef->machine.type == 0 &&
				TEST_FLAG(mdef->machine.flags, _machine_is_not_pathfinding_obstacle_when_open_bit))
			{
				boolean rev = TEST_FLAG(mach->device.flags, _scenario_device_position_reversed_bit) ? TRUE : FALSE;
				float open_pos = rev ? (1.0f - mach->device.position) : mach->device.position;

				if (open_pos >= 0.99f)
					continue;
			}
		}
		if (count >= max_count)
		{
			int worst = 0;

			for (k = 1; k < count; k++)
			{
				if (dists[k] > dists[worst])
					worst = k;
			}
			if (dist_sq >= dists[worst])
				continue;
			slot = worst;
		}
		else
			slot = count++;
		bounds = acoustic_game_obb_bounds(object->definition_index, object->object.bounding_sphere_radius);
		if (object->object.type == _object_type_machine)
		{
			struct machine_definition const *mdef = machine_definition_get(object->definition_index);
			real_matrix4x3 const *mats = object_get_node_matrices(iterator.index);

			if (mdef && mats && TEST_FLAG(mdef->machine.flags, _machine_is_elevator_bit) &&
				mdef->machine.elevator_node_index >= 0)
			{
				real_matrix4x3 const *m = &mats[mdef->machine.elevator_node_index];

				origin = m->position;
				fwd_v = m->forward;
				up_v = m->up;
			}
			else
			{
				object_get_origin(iterator.index, &origin);
				object_get_orientation(iterator.index, &fwd_v, &up_v);
			}
		}
		else
		{
			object_get_origin(iterator.index, &origin);
			object_get_orientation(iterator.index, &fwd_v, &up_v);
		}
		fwd[0] = fwd_v.i; fwd[1] = fwd_v.j; fwd[2] = fwd_v.k;
		len = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
		if (len > 1.0e-6f)
		{
			fwd[0] /= len; fwd[1] /= len; fwd[2] /= len;
		}
		else
		{
			fwd[0] = 1.0f; fwd[1] = 0.0f; fwd[2] = 0.0f;
		}
		/* right-handed Halo frame: left = up x forward, then up = forward x left */
		left[0] = up_v.j * fwd[2] - up_v.k * fwd[1];
		left[1] = up_v.k * fwd[0] - up_v.i * fwd[2];
		left[2] = up_v.i * fwd[1] - up_v.j * fwd[0];
		len = sqrtf(left[0] * left[0] + left[1] * left[1] + left[2] * left[2]);
		if (len > 1.0e-6f)
		{
			left[0] /= len; left[1] /= len; left[2] /= len;
		}
		else
		{
			left[0] = 0.0f; left[1] = 1.0f; left[2] = 0.0f;
		}
		up[0] = fwd[1] * left[2] - fwd[2] * left[1];
		up[1] = fwd[2] * left[0] - fwd[0] * left[2];
		up[2] = fwd[0] * left[1] - fwd[1] * left[0];
		scale = object->object.scale > 0.0f ? object->object.scale : 1.0f;
		obb.centre[0] = origin.x + scale * (bounds->center[0] * fwd[0] + bounds->center[1] * left[0] + bounds->center[2] * up[0]);
		obb.centre[1] = origin.y + scale * (bounds->center[0] * fwd[1] + bounds->center[1] * left[1] + bounds->center[2] * up[1]);
		obb.centre[2] = origin.z + scale * (bounds->center[0] * fwd[2] + bounds->center[1] * left[2] + bounds->center[2] * up[2]);
		memcpy(obb.axes[0], fwd, sizeof(fwd));
		memcpy(obb.axes[1], left, sizeof(left));
		memcpy(obb.axes[2], up, sizeof(up));
		obb.half[0] = bounds->half[0] * scale;
		obb.half[1] = bounds->half[1] * scale;
		obb.half[2] = bounds->half[2] * scale;
		obb.radius_sq = obb.half[0] * obb.half[0] + obb.half[1] * obb.half[1] + obb.half[2] * obb.half[2];
		obb.material = bounds->material;
		out[slot] = obb;
		dists[slot] = dist_sq;
	}
	return count;
}

/* inhouse (survey #17): whether a point is below a water fog plane (as the
game finds the camera's, sound_manager.c), its location the one known, or
found when it has none */
static boolean acoustic_game_underwater(struct location const *known, real_point3d const *point)
{
	struct location location;

	if (known && known->cluster_index != NONE)
		location = *known;
	else
		scenario_location_from_point(&location, point);
	return location.cluster_index != NONE && scenario_location_underwater(&location, point, NULL);
}

/* inhouse (round 7 step 5): a sound's size by its class, world units, the
disc its occlusion is graded over: a vehicle, a door, a machine or a
waterfall half a unit (1.5 m) across the middle, an explosion 0.3 (as
Steam's volumetric occlusion is given here), a console 0.2; the rest (a
gun, a voice, a footstep, an impact) ACOUSTIC_GAME_SOURCE_RADIUS. The
classes are the sound tag's (mod_sounds.c); the size the class's, not the
object's, so a sound keeps one size as it plays */
static float acoustic_game_source_radius(short channel_index, long sound_index)
{
	if (!acoustic_inhouse || acoustic_game.class_sounds[channel_index] != sound_index)
		return ACOUSTIC_GAME_SOURCE_RADIUS;
	switch (acoustic_game.classes[channel_index])
	{
	case 22: /* vehicle collision */
	case 23: /* vehicle engine */
	case 26: /* device door */
	case 27: /* device force field */
	case 28: /* device machinery */
	case 29: /* device nature */
	case 33: /* ambient nature */
	case 34: /* ambient machinery */
		return 0.5f;
	case 1: /* projectile detonation */
		return 0.3f;
	case 30: /* device computers */
	case 35: /* ambient computers */
		return 0.2f;
	default:
		return ACOUSTIC_GAME_SOURCE_RADIUS;
	}
}

/* ---------- rooms (S5) */

/* (the room's own thread) */
static void *acoustic_game_room_thread(void *argument)
{
	struct acoustic_game_room_job *job = argument;
	unsigned long long started = SDL_GetTicksNS();

	acoustic_room_estimate(job->scene, job->point, ACOUSTIC_GAME_ROOM_RAYS, ACOUSTIC_GAME_ROOM_BOUNCES, &job->room);
	job->took_ns = SDL_GetTicksNS() - started;
	__atomic_store_n(&job->done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* the room job let go of (waited for, if its thread runs); keep: its room
kept as its cluster's */
static void acoustic_game_room_end(boolean keep)
{
	struct acoustic_game_room_job *job = acoustic_game.room_job;

	if (!job)
		return;
	if (acoustic_game.room_working)
		pthread_join(acoustic_game.room_thread, NULL);
	acoustic_game.room_working = FALSE;
	if (keep && acoustic_game.rooms && job->cluster >= 0 && job->cluster < acoustic_game.room_count)
	{
		acoustic_game.rooms[job->cluster] = job->room;
		acoustic_game.room_known[job->cluster] = 1;
		platform_log("audio.propagation: cluster %d's room: decay %.2f / %.2f / %.2f s, mean free path %.1f m, "
			"%.0f%% open (%.2f ms on its own thread)", job->cluster, job->room.decay[0], job->room.decay[1],
			job->room.decay[2], job->room.mean_free_path, 100.0f * job->room.open, (double)job->took_ns / 1e6);
	}
	free(job);
	acoustic_game.room_job = NULL;
}

/* inhouse (survey #3): the bake's cache file for the scene (its key in
the name) on the Xbox's cache drive, z: (the save root's z folder, as the
game's own fopen names it), or in HALO_ACOUSTIC_CACHE's Xbox folder ("off":
none); retail-derived, so it is only ever written locally */
static boolean acoustic_game_bake_path(char *path, size_t size, unsigned long long key)
{
	char const *folder = getenv("HALO_ACOUSTIC_CACHE");

	if (folder && !strcmp(folder, "off"))
		return FALSE;
	snprintf(path, size, "%s\\acoustic-bake-%016llx.bin", folder && *folder ? folder : "z:", key);
	return TRUE;
}

#define ACOUSTIC_GAME_BAKE_MAGIC 0x42314F48u /* "HO1B" */
#define ACOUSTIC_GAME_BAKE_FLOORS 4000
#define ACOUSTIC_GAME_PROBE_MAGIC 0x50314F48u /* "HO1P" */

/* (the bake's workers: the bake's own thread and up to
ACOUSTIC_GAME_BAKE_WORKERS - 1 more (HALO_BAKE_WORKERS, 1-8: 1 is one
cluster after another, as the bake was), each taking the next cluster. A
cluster's room is its own (its rays seeded alone, the scene only read), so
the rooms are the same, only sooner; baked_done stays the count baked from
the first on, so they come into use in the order they did. The listener
probes' workers are as many (inhouse-perf f96921a1c, ported). Unset, it
is a quarter of the processors (at least 1, at most 4): the workers slow the
game by sharing its caches, not by taking its turns, so more than 4 only
bake sooner (b30, 12 threads: 4 workers 43 s, 8 workers 27 s) while each
game frame's audio costs more. Every bake thread runs at the lowest
priority, so the game's frames come first; the bake may finish later, what
it bakes is the same) */
#define ACOUSTIC_GAME_BAKE_WORKERS_MOST 16
#define ACOUSTIC_GAME_BAKE_WORKERS_DEFAULT_MOST 8

long __guest_syscall(long long number, long long a, long long b, long long c, long long d, long long e, long long f);

/* the calling thread at the lowest priority: setpriority(PRIO_PROCESS, 0, 19)
through the runtime's dispatcher, as world_sdf.c's sdf_thread_background
(Windows: background mode) */
static boolean acoustic_game_prebake_wait(void);

static void acoustic_game_bake_background(void)
{
	/* (prebake "wait": the game waits for it, so it is not held back) */
	if (acoustic_game_prebake_wait())
		return;
	__guest_syscall(140, 0, 0, 19, 0, 0, 0);
}

/* prebake (audio.inhouse_prebake, off by default): the game's thread
waits for the scene's whole bake (rooms and probes) where it is begun, at
the level's load or a bsp switch, so none of it runs in play; its workers
all but two processors (at most 8) unless HALO_BAKE_WORKERS says. Read
once per bake, as it is begun (acoustic_game_bake_mode), so the bake's
thread and the game's agree on it */
static int acoustic_game_prebake;

static boolean acoustic_game_prebake_wait(void)
{
	return acoustic_game_prebake ? TRUE : FALSE;
}

static pthread_mutex_t acoustic_game_bake_lock = PTHREAD_MUTEX_INITIALIZER;
static int acoustic_game_bake_next;
static unsigned char *acoustic_game_bake_finished;

static int acoustic_game_bake_workers(void)
{
	char const *text = getenv("HALO_BAKE_WORKERS");
	int workers;

	if (text && *text)
		workers = atoi(text);
	else if (acoustic_game_prebake_wait())
		workers = (int)sysconf(_SC_NPROCESSORS_ONLN) - 2;
	else
	{
		int cores = (int)sysconf(_SC_NPROCESSORS_ONLN);

		workers = cores / 3;
		if (workers < 2)
			workers = 2;
		if (workers > ACOUSTIC_GAME_BAKE_WORKERS_DEFAULT_MOST)
			workers = ACOUSTIC_GAME_BAKE_WORKERS_DEFAULT_MOST;
		if (cores > 0 && workers > cores)
			workers = cores;
	}
	return workers < 1 ? 1 : workers > ACOUSTIC_GAME_BAKE_WORKERS_MOST ? ACOUSTIC_GAME_BAKE_WORKERS_MOST : workers;
}

static void *acoustic_game_bake_worker(void *argument)
{
	struct acoustic_room *baked = acoustic_game.baked, *raw = acoustic_game.bake_raw;
	int count = acoustic_game.room_count, cluster, done;

	(void)argument;
	acoustic_game_bake_background();
	while (!__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE) &&
		(cluster = __atomic_fetch_add(&acoustic_game_bake_next, 1, __ATOMIC_ACQ_REL)) < count)
	{
		acoustic_room_bake_at(&acoustic_game.scene, (float const (*)[3])acoustic_game.bake_points[cluster],
			acoustic_game.bake_point_count[cluster], ACOUSTIC_BAKE_RAYS, ACOUSTIC_GAME_ROOM_BOUNCES, &raw[cluster]);
		baked[cluster] = raw[cluster];
		acoustic_room_furnish(&baked[cluster], acoustic_game.furnish[cluster]);
		pthread_mutex_lock(&acoustic_game_bake_lock);
		acoustic_game_bake_finished[cluster] = 1;
		for (done = acoustic_game.baked_done; done < count && acoustic_game_bake_finished[done]; done++)
			;
		__atomic_store_n(&acoustic_game.baked_done, done, __ATOMIC_RELEASE);
		pthread_mutex_unlock(&acoustic_game_bake_lock);
	}
	return NULL;
}

/* inhouse (survey #20): the probes' workers, as many as the rooms'
(HALO_BAKE_WORKERS), each tracing the spots in turn; their seeds come from
the spots, so how many there are changes nothing heard */
#define ACOUSTIC_GAME_PROBE_WORKERS_MOST ACOUSTIC_GAME_BAKE_WORKERS_MOST
struct acoustic_game_probe_worker
{
	struct acoustic_probes_work *work;
	struct acoustic_probes_kept *kept;
	pthread_t thread;
	int started, done;
};

static void *acoustic_game_probe_worker(void *argument)
{
	struct acoustic_game_probe_worker *worker = argument;

	acoustic_game_bake_background();
	acoustic_probes_work(worker->work, worker->kept);
	__atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* upgrade #6B: GPU-accelerated Vulkan RT acoustic probe & room baker with
automatic CPU fallback when acoustic_gpu_bake() returns 0 */
static void acoustic_game_gpu_params_fill(struct acoustic_gpu_params *params, unsigned int bounces,
	unsigned int quick_rays, unsigned int full_rays)
{
	float amp[ACOUSTIC_BANDS];
	int band;

	memset(params, 0, sizeof(*params));
	params->far_distance = acoustic_reflection_range * 4.0f;
	params->metres = 343.0f / acoustic_speed_of_sound;
	params->speed = acoustic_speed_of_sound;
	acoustic_air(1.0f / params->metres, amp);
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float a = amp[band] > 1.0e-6f ? amp[band] : 1.0e-6f;

		params->air[band] = -20.0f * log10f(a);
	}
	params->bounces = bounces;
	params->quick_rays = quick_rays;
	params->full_rays = full_rays;
}

static int acoustic_game_gpu_trace_spots(struct acoustic_probe_spot const *spots, int count, int most,
	struct acoustic_probes_kept *kept, int *taken_out, unsigned long long *gpu_ns_out)
{
	struct acoustic_gpu_spot *gpu_spots;
	struct acoustic_room *gpu_rooms;
	unsigned char *gpu_status;
	struct acoustic_gpu_params params;
	unsigned long long started;
	int i, ok;

	if (count <= 0 || acoustic_game.scene.triangle_count <= 0 ||
		__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
	{
		return 0;
	}
	gpu_spots = malloc((size_t)count * sizeof(*gpu_spots));
	gpu_rooms = malloc((size_t)count * sizeof(*gpu_rooms));
	gpu_status = malloc((size_t)count);
	if (!gpu_spots || !gpu_rooms || !gpu_status)
	{
		free(gpu_spots);
		free(gpu_rooms);
		free(gpu_status);
		return 0;
	}
	for (i = 0; i < count; i++)
	{
		gpu_spots[i].point[0] = spots[i].point[0];
		gpu_spots[i].point[1] = spots[i].point[1];
		gpu_spots[i].point[2] = spots[i].point[2];
		gpu_spots[i].index = (uint32_t)spots[i].index;
	}
	acoustic_game_gpu_params_fill(&params, ACOUSTIC_PROBE_BOUNCES, ACOUSTIC_PROBE_QUICK_RAYS, ACOUSTIC_PROBE_RAYS);
	started = SDL_GetTicksNS();
	ok = acoustic_gpu_bake((struct acoustic_gpu_triangle const *)acoustic_game.scene.triangles,
		(unsigned int)acoustic_game.scene.triangle_count, gpu_spots, (unsigned int)count, &params,
		gpu_rooms, gpu_status, &acoustic_game.bake_stop);
	if (ok)
	{
		for (i = 0; i < count; i++)
		{
			unsigned char st = gpu_status[i];

			kept->traced += st > 0;
			kept->solid += st == 2;
			if (st < 2)
			{
				if (!acoustic_probes_kept_open(kept, spots[i].point))
				{
					kept->failed = 1;
					break;
				}
				continue;
			}
			if (st < 3)
				continue;
			if (kept->count >= kept->capacity)
			{
				int capacity = kept->capacity ? kept->capacity * 2 : 256;
				struct acoustic_probe_kept_one *grown = realloc(kept->probes, (size_t)capacity * sizeof(*grown));

				if (!grown)
				{
					kept->failed = 1;
					break;
				}
				kept->probes = grown;
				kept->capacity = capacity;
			}
			kept->probes[kept->count].index = spots[i].index;
			memcpy(kept->probes[kept->count].probe.point, spots[i].point, sizeof(spots[i].point));
			kept->probes[kept->count].probe.cell = spots[i].cell;
			kept->probes[kept->count].probe.room = gpu_rooms[i];
			kept->count++;
			if (kept->count >= most)
			{
				i++;
				break;
			}
		}
		if (taken_out)
			*taken_out = i;
		if (gpu_ns_out)
			*gpu_ns_out = SDL_GetTicksNS() - started;
	}
	free(gpu_spots);
	free(gpu_rooms);
	free(gpu_status);
	return ok;
}

static int acoustic_game_gpu_bake_clusters(int count, struct acoustic_room *raw, struct acoustic_room *baked)
{
	static float const air_absorption[ACOUSTIC_BANDS] = { 0.0006f, 0.0022f, 0.0175f };
	struct acoustic_gpu_spot *gpu_spots;
	struct acoustic_room *gpu_rooms;
	unsigned char *gpu_status;
	struct acoustic_gpu_params params;
	unsigned long long started;
	int cluster, k, total = 0, pt = 0, ok;

	if (count <= 0 || acoustic_game.scene.triangle_count <= 0 ||
		__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
	{
		return 0;
	}
	for (cluster = 0; cluster < count; cluster++)
		total += acoustic_game.bake_point_count[cluster];
	if (total <= 0)
		return 0;
	gpu_spots = malloc((size_t)total * sizeof(*gpu_spots));
	gpu_rooms = malloc((size_t)total * sizeof(*gpu_rooms));
	gpu_status = malloc((size_t)total);
	if (!gpu_spots || !gpu_rooms || !gpu_status)
	{
		free(gpu_spots);
		free(gpu_rooms);
		free(gpu_status);
		return 0;
	}
	for (cluster = 0; cluster < count; cluster++)
	{
		int pts = acoustic_game.bake_point_count[cluster];

		for (k = 0; k < pts; k++)
		{
			gpu_spots[pt].point[0] = acoustic_game.bake_points[cluster][k][0];
			gpu_spots[pt].point[1] = acoustic_game.bake_points[cluster][k][1];
			gpu_spots[pt].point[2] = acoustic_game.bake_points[cluster][k][2];
			gpu_spots[pt].index = (uint32_t)pt;
			pt++;
		}
	}
	acoustic_game_gpu_params_fill(&params, ACOUSTIC_GAME_ROOM_BOUNCES, 0u, ACOUSTIC_BAKE_RAYS);
	started = SDL_GetTicksNS();
	ok = acoustic_gpu_bake((struct acoustic_gpu_triangle const *)acoustic_game.scene.triangles,
		(unsigned int)acoustic_game.scene.triangle_count, gpu_spots, (unsigned int)total, &params,
		gpu_rooms, gpu_status, &acoustic_game.bake_stop);
	if (ok)
	{
		pt = 0;
		for (cluster = 0; cluster < count; cluster++)
		{
			double alpha[ACOUSTIC_BANDS] = { 0.0, 0.0, 0.0 };
			double path = 0.0, volume = 0.0, open = 0.0, way[3] = { 0.0, 0.0, 0.0 };
			double heard_inv = 0.0;
			int pts = acoustic_game.bake_point_count[cluster], used = 0, heard_used = 0, band;
			struct acoustic_room *room = &raw[cluster];

			memset(room, 0, sizeof(*room));
			for (k = 0; k < pts; k++, pt++)
			{
				struct acoustic_room const *one = &gpu_rooms[pt];

				if (one->decay[1] <= 0.0f || one->mean_free_path < 0.3f)
					continue;
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					alpha[band] += one->absorption[band];
				path += one->mean_free_path;
				volume += one->volume;
				open += one->open;
				for (band = 0; band < 3; band++)
					way[band] += one->open * one->opening[band];
				if (one->heard_area > 0.0f)
				{
					heard_inv += 1.0 / one->heard_area;
					heard_used++;
				}
				used++;
			}
			if (used > 0)
			{
				room->rays = ACOUSTIC_BAKE_RAYS * used;
				room->open = (float)(open / used);
				for (band = 0; band < 3 && open > 0.0; band++)
					room->opening[band] = (float)(way[band] / open);
				room->mean_free_path = (float)(path / used);
				room->volume = (float)(volume / used);
				for (band = 0; band < ACOUSTIC_BANDS; band++)
				{
					double a = alpha[band] / used;
					double loss = -log(fmax(1.0 - a, 1.0e-6)) + air_absorption[band] * room->mean_free_path;

					room->absorption[band] = (float)a;
					room->decay[band] = (float)(0.161 * room->mean_free_path / 4.0 / loss);
					if (band == 1)
						room->absorption_area = (float)(4.0 * room->volume * loss / room->mean_free_path);
				}
				if (heard_used > 0 && heard_inv > 0.0)
					room->heard_area = (float)((double)heard_used / heard_inv);
			}
			baked[cluster] = *room;
			acoustic_room_furnish(&baked[cluster], acoustic_game.furnish[cluster]);
			__atomic_store_n(&acoustic_game.baked_done, cluster + 1, __ATOMIC_RELEASE);
		}
		platform_log("acoustic: baked %d cluster rooms (%d points) on GPU in %.1f ms",
			count, total, (double)(SDL_GetTicksNS() - started) / 1e6);
	}
	free(gpu_spots);
	free(gpu_rooms);
	free(gpu_status);
	return ok;
}

/* the set at metres apart, by the workers (the bake's thread logging how
far they are); returns how many spots were taken, -1 stopped or out of
memory */
static int acoustic_game_probes_build(float metres, struct acoustic_probes *set, int *spots_found, int *traced,
	int *solid, int *workers_used)
{
	struct acoustic_game_probe_worker workers[ACOUSTIC_GAME_PROBE_WORKERS_MOST];
	struct acoustic_probes_kept kept[ACOUSTIC_GAME_PROBE_WORKERS_MOST];
	struct acoustic_probes_work work;
	struct acoustic_probe_spot *spots;
	int count, places, n, many = acoustic_game_bake_workers(), running = 0, result, gpu_ok = 0, gpu_taken = 0;
	unsigned long long started = SDL_GetTicksNS(), logged = started, gpu_ns = 0;

	memset(set, 0, sizeof(*set));
	memset(kept, 0, sizeof(kept));
	/* (the bare planes' open-sky markers with the first worker's) */
	count = acoustic_probes_spots_open(&acoustic_game.scene, metres, &spots, &places, &kept[0].open,
		&kept[0].open_count);
	if (count < 0)
		return -1;
	if (acoustic_probes_reach_last.seeds > 0)
		platform_log("audio.propagation: reachable-floor filter: %d of %d seeds on a place; %d of %d places reached, %d coarse "
			"ones kept of the rest; %.1f MB listed, %.0f ms", acoustic_probes_reach_last.seeded,
			acoustic_probes_reach_last.seeds, acoustic_probes_reach_last.reached, acoustic_probes_reach_last.places,
			acoustic_probes_reach_last.coarse, (double)acoustic_probes_reach_last.bytes / 1048576.0,
			(double)(SDL_GetTicksNS() - started) / 1e6);
	kept[0].open_capacity = kept[0].open_count;
	gpu_ok = acoustic_game_gpu_trace_spots(spots, count, ACOUSTIC_PROBE_MOST, &kept[0], &gpu_taken, &gpu_ns);
	if (gpu_ok)
	{
		platform_log("acoustic: baked %d probes on GPU in %.1f ms (%d kept, %d open sky, %d solid)",
			count, (double)gpu_ns / 1e6, kept[0].count, kept[0].open_count, kept[0].solid);
		result = gpu_taken >= count ? places : gpu_taken > 0 ? spots[gpu_taken - 1].index + 1 : 0;
		many = 1;
		running = 0;
	}
	else if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
	{
		free(spots);
		free(kept[0].probes);
		free(kept[0].open);
		return -1;
	}
	else
	{
		memset(&work, 0, sizeof(work));
		memset(workers, 0, sizeof(workers));
		work.scene = &acoustic_game.scene;
		work.spots = spots;
		work.count = count;
		work.most = ACOUSTIC_PROBE_MOST;
		work.stop = &acoustic_game.bake_stop;
		for (n = 0, running = 0; n < many; n++)
		{
			workers[n].work = &work;
			workers[n].kept = &kept[n];
			workers[n].started = pthread_create(&workers[n].thread, NULL, acoustic_game_probe_worker, &workers[n]) == 0;
			running += workers[n].started;
		}
		platform_log("audio.propagation: listener probes: %d places %.1f m apart, %d on bare planes, found in %.0f ms; %d "
			"workers tracing the rest", places, metres, places - count, (double)(SDL_GetTicksNS() - started) / 1e6, running);
		if (!running)
		{
			/* (no thread: this one does it all) */
			acoustic_probes_work(&work, &kept[0]);
			running = 1;
			workers[0].started = 0;
		}
		else
		{
			for (;;)
			{
				int done = 0;
				unsigned long long now;

				for (n = 0; n < many; n++)
					done += !workers[n].started || __atomic_load_n(&workers[n].done, __ATOMIC_ACQUIRE);
				if (done == many)
					break;
				SDL_Delay(50);
				now = SDL_GetTicksNS();
				if (now - logged >= 10000000000ULL)
				{
					logged = now;
					platform_log("audio.propagation: listener probes: %d of %d spots taken, %d kept, %.0f ms",
						__atomic_load_n(&work.next, __ATOMIC_ACQUIRE), count, __atomic_load_n(&work.kept, __ATOMIC_ACQUIRE),
						(double)(now - started) / 1e6);
				}
			}
			for (n = 0; n < many; n++)
				if (workers[n].started)
					pthread_join(workers[n].thread, NULL);
		}
		result = work.next >= count ? places : work.next > 0 ? spots[work.next - 1].index + 1 : 0;
	}
	free(spots);
	*spots_found = places;
	*traced = *solid = 0;
	for (n = 0; n < many; n++)
	{
		*traced += kept[n].traced;
		*solid += kept[n].solid;
	}
	*workers_used = running;
	if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE) ||
		acoustic_probes_keep(set, kept, many, ACOUSTIC_PROBE_MOST, metres) < 0)
	{
		for (n = 0; n < many; n++)
		{
			free(kept[n].probes);
			free(kept[n].open);
		}
		free(set->probes);
		free(set->open);
		memset(set, 0, sizeof(*set));
		return -1;
	}
	return result;
}

/* inhouse: the adaptive refinement's spots (acoustic_probes_refine_spots)
traced by the workers and merged into the set; returns the probes added,
-1 stopped or out of memory (the set as it was) */
#define ACOUSTIC_GAME_REFINE_KEY 0x9e3779b97f4a7c15ull
static int acoustic_game_probes_refine(float metres, struct acoustic_probes *set)
{
	struct acoustic_game_probe_worker workers[ACOUSTIC_GAME_PROBE_WORKERS_MOST];
	struct acoustic_probes_kept kept[ACOUSTIC_GAME_PROBE_WORKERS_MOST];
	struct acoustic_probes_work work;
	struct acoustic_probes extra;
	struct acoustic_probe_spot *spots;
	int count, pairs, n, many = acoustic_game_bake_workers(), running = 0, added, markers, gpu_ok = 0;
	unsigned long long started = SDL_GetTicksNS(), gpu_ns = 0;
	double found;

	count = acoustic_probes_refine_spots(&acoustic_game.scene, set, &spots, &pairs);
	found = (double)(SDL_GetTicksNS() - started) / 1e6;
	if (count <= 0)
	{
		platform_log("audio.propagation: refinement: %d disagreeing pairs, nothing added, %.0f ms", pairs, found);
		return count;
	}
	memset(kept, 0, sizeof(kept));
	gpu_ok = acoustic_game_gpu_trace_spots(spots, count, count, &kept[0], NULL, &gpu_ns);
	if (gpu_ok)
	{
		platform_log("acoustic: baked %d refinement probes on GPU in %.1f ms (%d kept)",
			count, (double)gpu_ns / 1e6, kept[0].count);
		many = 1;
	}
	else if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
	{
		free(spots);
		free(kept[0].probes);
		free(kept[0].open);
		return -1;
	}
	else
	{
		memset(&work, 0, sizeof(work));
		memset(workers, 0, sizeof(workers));
		work.scene = &acoustic_game.scene;
		work.spots = spots;
		work.count = count;
		work.most = count;
		work.stop = &acoustic_game.bake_stop;
		for (n = 0; n < many; n++)
		{
			workers[n].work = &work;
			workers[n].kept = &kept[n];
			workers[n].started = pthread_create(&workers[n].thread, NULL, acoustic_game_probe_worker, &workers[n]) == 0;
			running += workers[n].started;
		}
		if (!running)
			acoustic_probes_work(&work, &kept[0]);
		for (n = 0; n < many; n++)
			if (workers[n].started)
				pthread_join(workers[n].thread, NULL);
	}
	free(spots);
	if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE) ||
		acoustic_probes_keep(&extra, kept, many, count, metres) < 0)
	{
		for (n = 0; n < many; n++)
		{
			free(kept[n].probes);
			free(kept[n].open);
		}
		return -1;
	}
	added = extra.count;
	markers = extra.open_count;
	if (!acoustic_probes_merge(set, &extra))
	{
		free(extra.probes);
		free(extra.open);
		return -1;
	}
	platform_log("audio.propagation: refinement: %d disagreeing pairs, %d spots (found in %.0f ms), %d probes and %d "
		"open-sky markers added (%.2f MB more), %.0f ms on %s", pairs, count, found, added, markers,
		(double)added * sizeof(struct acoustic_probe) / 1048576.0 +
		(double)markers * sizeof(struct acoustic_probe_open) / 1048576.0,
		(double)(SDL_GetTicksNS() - started) / 1e6, gpu_ok ? "GPU" : "CPU");
	return added;
}

/* inhouse (survey #20; the bake's own thread): the listener probes placed
(ACOUSTIC_PROBE_SPACING apart, ACOUSTIC_PROBE_WIDE where that would be too
many) and each traced, or read back from the local cache (next to the
rooms', retail-derived, so only ever written locally); FALSE: stopped */
static boolean acoustic_game_probes_bake(unsigned long long key)
{
	struct acoustic_probes *set = &acoustic_game.probes;
	unsigned long long started = SDL_GetTicksNS();
	char path[1024], open_path[1024];
	boolean cached = FALSE, can = acoustic_game_bake_path(path, sizeof(path), key);
	FILE *file;
	float metres = ACOUSTIC_PROBE_SPACING;
	int baked = 0, spots = 0, traced = 0, solid = 0, workers = 0, refined = 0;

	memset(set, 0, sizeof(*set));
	if (can)
	{
		char *name = strstr(path, "acoustic-bake-");

		if (name)
			memcpy(name, "acoustic-prob", 13);
		/* (the open-sky markers beside them, acoustic-open-) */
		memcpy(open_path, path, sizeof(open_path));
		name = strstr(open_path, "acoustic-prob");
		if (name)
			memcpy(name, "acoustic-open", 13);
	}
	if (can && (file = fopen(path, "rb")) != NULL)
	{
		unsigned int head[4];
		float spacing;

		if (fread(head, sizeof(head), 1, file) == 1 && head[0] == ACOUSTIC_GAME_PROBE_MAGIC &&
			head[1] == (unsigned int)sizeof(struct acoustic_probe) && head[2] > 0 && head[2] <= ACOUSTIC_PROBE_MOST &&
			head[3] == ACOUSTIC_PROBE_VERSION && fread(&spacing, sizeof(spacing), 1, file) == 1 &&
			(set->probes = malloc(head[2] * sizeof(*set->probes))) != NULL)
		{
			if (fread(set->probes, sizeof(*set->probes), head[2], file) == head[2])
			{
				set->count = (int)head[2];
				set->spacing = spacing;
				cached = TRUE;
			}
			else
			{
				free(set->probes);
				set->probes = NULL;
			}
		}
		fclose(file);
		/* (no markers read: open sky then from the live trace) */
		if (cached && (file = fopen(open_path, "rb")) != NULL)
		{
			if (fread(head, sizeof(head), 1, file) == 1 && head[0] == ACOUSTIC_GAME_PROBE_MAGIC &&
				head[1] == (unsigned int)sizeof(struct acoustic_probe_open) && head[2] > 0 &&
				head[3] == ACOUSTIC_PROBE_VERSION && fread(&spacing, sizeof(spacing), 1, file) == 1 &&
				spacing == set->spacing && (set->open = malloc(head[2] * sizeof(*set->open))) != NULL)
			{
				if (fread(set->open, sizeof(*set->open), head[2], file) == head[2])
				{
					set->open_count = (int)head[2];
					acoustic_probes_open_order(set);
				}
				else
				{
					free(set->open);
					set->open = NULL;
				}
			}
			fclose(file);
		}
	}
	if (!cached)
	{
		/* (ACOUSTIC_PROBE_WIDE where the closer ones that traced a room
		would be too many) */
		baked = acoustic_game_probes_build(metres, set, &spots, &traced, &solid, &workers);
		if (baked >= 0 && set->count >= ACOUSTIC_PROBE_MOST)
		{
			free(set->probes);
			free(set->open);
			metres = ACOUSTIC_PROBE_WIDE;
			baked = acoustic_game_probes_build(metres, set, &spots, &traced, &solid, &workers);
		}
		if (baked < 0)
			return FALSE;
		/* (halfway probes where neighbours disagree: a room's edge) */
		if (!acoustic_game_left_out('P') && set->count > 0 && (refined = acoustic_game_probes_refine(metres, set)) < 0)
		{
			if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
				return FALSE;
			refined = 0;
		}
		if (can && set->count > 0)
		{
			unsigned int head[4] = { ACOUSTIC_GAME_PROBE_MAGIC, (unsigned int)sizeof(struct acoustic_probe),
				(unsigned int)set->count, ACOUSTIC_PROBE_VERSION };

			if (!acoustic_game_bake_write(path, head, sizeof(head), &set->spacing, sizeof(set->spacing), set->probes,
				sizeof(*set->probes) * (size_t)set->count))
			{
				platform_log("audio.propagation: the probes' cache %s could not be written (errno %d)", path, errno);
			}
			else if (set->open_count > 0)
			{
				head[1] = (unsigned int)sizeof(struct acoustic_probe_open);
				head[2] = (unsigned int)set->open_count;
				if (!acoustic_game_bake_write(open_path, head, sizeof(head), &set->spacing, sizeof(set->spacing), set->open,
					sizeof(*set->open) * (size_t)set->open_count))
				{
					platform_log("audio.propagation: the open-sky markers' cache %s could not be written (errno %d)",
						open_path, errno);
				}
			}
		}
	}
	__atomic_store_n(&acoustic_game.probes_ready, 1, __ATOMIC_RELEASE);
	if (cached)
		platform_log("audio.propagation: listener probes: %d and %d open-sky markers, %.1f m apart, from the local cache, "
			"%.0f ms", set->count, set->open_count, set->spacing * 343.0f / acoustic_speed_of_sound,
			(double)(SDL_GetTicksNS() - started) / 1e6);
	else
		platform_log("audio.propagation: listener probes: %d kept (%d halfway) and %d open-sky markers, %.1f m apart%s; of "
			"%d spots %d taken, %d open sky (quick trace), %d no room, %d solid; %d workers, %.0f ms", set->count, refined, set->open_count,
			set->spacing * 343.0f / acoustic_speed_of_sound,
			set->count >= ACOUSTIC_PROBE_MOST ? " (full: the rest unprobed)" : "", spots, baked, baked - traced,
			traced - solid - (set->count - refined), solid, workers, (double)(SDL_GetTicksNS() - started) / 1e6);
	return TRUE;
}

/* prebake: the scene's key (acoustic_bake_key) with the game's own bake
constants in it, so a cache kept by a build that bakes otherwise is not
read back */
static unsigned long long acoustic_game_bake_key(void)
{
	static const int constants[] = { ACOUSTIC_GAME_ROOM_BOUNCES, ACOUSTIC_GAME_BAKE_FLOORS, ACOUSTIC_BAKE_RAYS,
		ACOUSTIC_BAKE_POINTS, ACOUSTIC_PROBE_VERSION };
	unsigned long long key = acoustic_bake_key(&acoustic_game.scene);
	const unsigned char *bytes = (const unsigned char *)constants;
	size_t n;

	for (n = 0; n < sizeof(constants); n++)
		key = (key ^ bytes[n]) * 1099511628211ULL;
	return key;
}

/* prebake: a cache file written whole or not at all (a .tmp renamed over
it), so a game closed mid-write leaves none half-written */
static boolean acoustic_game_bake_write(char const *path, void const *head, size_t head_size, void const *more,
	size_t more_size, void const *body, size_t body_size)
{
	char temporary[1100];
	FILE *file;
	boolean written;

	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	if ((file = fopen(temporary, "wb")) == NULL)
		return FALSE;
	written = fwrite(head, 1, head_size, file) == head_size && (!more_size || fwrite(more, 1, more_size, file) == more_size) &&
		fwrite(body, 1, body_size, file) == body_size;
	written = fclose(file) == 0 && written;
	if (written)
	{
		remove(path);
		written = rename(temporary, path) == 0;
	}
	if (!written)
		remove(temporary);
	return written;
}

/* (the bake's own thread) */
static void *acoustic_game_bake_thread(void *argument)
{
	struct acoustic_room *baked = acoustic_game.baked, *raw = acoustic_game.bake_raw;
	int count = acoustic_game.room_count, cluster, from_cache = 0;
	unsigned long long started = SDL_GetTicksNS(), key = acoustic_game_bake_key();
	char path[1024];
	FILE *file;

	(void)argument;
	acoustic_game_bake_background();
	if (acoustic_game_bake_path(path, sizeof(path), key) && (file = fopen(path, "rb")) != NULL)
	{
		unsigned int head[3];

		if (fread(head, sizeof(head), 1, file) == 1 && head[0] == ACOUSTIC_GAME_BAKE_MAGIC &&
			head[1] == (unsigned int)sizeof(struct acoustic_room) && head[2] == (unsigned int)count &&
			fread(raw, sizeof(*raw), (size_t)count, file) == (size_t)count)
		{
			from_cache = 1;
		}
		fclose(file);
	}
	if (from_cache)
	{
		for (cluster = 0; cluster < count; cluster++)
		{
			baked[cluster] = raw[cluster];
			acoustic_room_furnish(&baked[cluster], acoustic_game.furnish[cluster]);
		}
	}
	if (!from_cache)
	{
		int gpu_clusters = acoustic_game_gpu_bake_clusters(count, raw, baked);

		if (gpu_clusters)
			cluster = count;
		else if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
			return NULL;
		else if (acoustic_game_bake_workers() > 1 &&
			(acoustic_game_bake_finished = calloc((size_t)count, 1)) != NULL)
		{
			pthread_t helpers[ACOUSTIC_GAME_BAKE_WORKERS_MOST - 1];
			int workers = acoustic_game_bake_workers(), helping = 0, n;

			acoustic_game_bake_next = 0;
			for (n = 1; n < workers; n++)
			{
				if (pthread_create(&helpers[helping], NULL, acoustic_game_bake_worker, NULL) == 0)
					helping++;
			}
			acoustic_game_bake_worker(NULL);
			for (n = 0; n < helping; n++)
				pthread_join(helpers[n], NULL);
			free(acoustic_game_bake_finished);
			acoustic_game_bake_finished = NULL;
			if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
				return NULL;
			cluster = count;
		}
		else
			cluster = 0;
		for (; cluster < count; cluster++)
		{
			if (__atomic_load_n(&acoustic_game.bake_stop, __ATOMIC_ACQUIRE))
				return NULL;
			acoustic_room_bake_at(&acoustic_game.scene, (float const (*)[3])acoustic_game.bake_points[cluster],
				acoustic_game.bake_point_count[cluster], ACOUSTIC_BAKE_RAYS, ACOUSTIC_GAME_ROOM_BOUNCES, &raw[cluster]);
			baked[cluster] = raw[cluster];
			acoustic_room_furnish(&baked[cluster], acoustic_game.furnish[cluster]);
			__atomic_store_n(&acoustic_game.baked_done, cluster + 1, __ATOMIC_RELEASE);
		}
		if (acoustic_game_bake_path(path, sizeof(path), key))
		{
			unsigned int head[3] = { ACOUSTIC_GAME_BAKE_MAGIC, (unsigned int)sizeof(struct acoustic_room), (unsigned int)count };

			if (!acoustic_game_bake_write(path, head, sizeof(head), NULL, 0, raw, sizeof(*raw) * (size_t)count))
				platform_log("audio.propagation: the bake's cache %s could not be written (errno %d)", path, errno);
		}
	}
	__atomic_store_n(&acoustic_game.baked_done, count, __ATOMIC_RELEASE);
	platform_log("audio.propagation: rooms baked: %d clusters, %s, %.0f ms on %d workers %s",
		count, from_cache ? "from the local cache" : "traced", (double)(SDL_GetTicksNS() - started) / 1e6,
		acoustic_game_bake_workers(),
		acoustic_game_prebake_wait() ? "at normal priority, the game waiting (prebake)" : "at the lowest priority");
	if (acoustic_game.probes_wanted)
		acoustic_game_probes_bake(key ^ acoustic_game.seeds_key ^
			(acoustic_game_left_out('P') ? 0ull : ACOUSTIC_GAME_REFINE_KEY));
	return NULL;
}

/* the bake started for the scene just built, whatever the mode (Scroll Lock may
turn to inhouse; only inhouse hears it). Leave-out b: none, each cluster's
room from where it is first heard (S5) */
static void acoustic_game_bake_start(void)
{
	struct acoustic_scene const *scene = &acoustic_game.scene;
	float ear = 1.8f / 3.048f;
	int floors = 0, stride, n, k;

	if (acoustic_game_left_out('b') || acoustic_game.room_count <= 0)
		return;
	acoustic_game.baked = calloc((size_t)acoustic_game.room_count, sizeof(struct acoustic_room));
	acoustic_game.bake_points = calloc((size_t)acoustic_game.room_count, sizeof(*acoustic_game.bake_points));
	acoustic_game.bake_point_count = calloc((size_t)acoustic_game.room_count, 1);
	acoustic_game.furnish = calloc((size_t)acoustic_game.room_count, sizeof(*acoustic_game.furnish));
	acoustic_game.bake_raw = calloc((size_t)acoustic_game.room_count, sizeof(struct acoustic_room));
	if (!acoustic_game.baked || !acoustic_game.bake_points || !acoustic_game.bake_point_count || !acoustic_game.furnish ||
		!acoustic_game.bake_raw)
	{
		acoustic_game_bake_end();
		return;
	}
	/* (survey #10: the furnishing, the scenery and machines that collide,
	each in the cluster its middle is in; leave-out f: none) */
	if (!acoustic_game_left_out('f'))
	{
		struct object_iterator iterator;
		int furnished = 0, seen = 0;

		object_iterator_new(&iterator, _object_mask_scenery | _object_mask_machine, 0);
		while (object_iterator_next(&iterator))
		{
			struct object_datum *object = object_get(iterator.index);
			short cluster;

			seen++;
			if (object_definition_get(object->definition_index)->object.collision_model.index == NONE)
				continue;
			cluster = acoustic_game_cluster(&object->object.bounding_sphere_center);
			if (cluster < 0 || cluster >= acoustic_game.room_count)
				continue;
			acoustic_furnish_add(object->object.bounding_sphere_radius * 3.048f, acoustic_game.furnish[cluster]);
			furnished++;
		}
		platform_log("audio.propagation: rooms furnished by %d objects (of %d scenery and machines)", furnished, seen);
	}
	/* (its points: over floors (walls facing up), the ear's height above
	them, each in the game's own cluster there, two metres apart at least,
	at most ACOUSTIC_BAKE_POINTS a cluster; some 4,000 floors looked at, so
	the game's thread is held a few milliseconds) */
	for (n = 0; n < scene->triangle_count; n++)
		floors += scene->triangles[n].normal[2] > 0.7f;
	stride = floors > ACOUSTIC_GAME_BAKE_FLOORS ? floors / ACOUSTIC_GAME_BAKE_FLOORS : 1;
	for (n = 0, floors = 0; n < scene->triangle_count; n++)
	{
		struct acoustic_triangle const *floor = &scene->triangles[n];
		real_point3d point;
		short cluster;
		int count;

		if (floor->normal[2] <= 0.7f || floors++ % stride)
			continue;
		point.x = (floor->a[0] + floor->b[0] + floor->c[0]) / 3.0f;
		point.y = (floor->a[1] + floor->b[1] + floor->c[1]) / 3.0f;
		point.z = (floor->a[2] + floor->b[2] + floor->c[2]) / 3.0f + ear;
		cluster = acoustic_game_cluster(&point);
		if (cluster < 0 || cluster >= acoustic_game.room_count ||
			(count = acoustic_game.bake_point_count[cluster]) >= ACOUSTIC_BAKE_POINTS)
		{
			continue;
		}
		for (k = 0; k < count; k++)
		{
			float const *other = acoustic_game.bake_points[cluster][k];

			if ((other[0] - point.x) * (other[0] - point.x) + (other[1] - point.y) * (other[1] - point.y) +
				(other[2] - point.z) * (other[2] - point.z) < (2.0f / 3.048f) * (2.0f / 3.048f))
			{
				break;
			}
		}
		if (k < count)
			continue;
		acoustic_game.bake_points[cluster][count][0] = point.x;
		acoustic_game.bake_points[cluster][count][1] = point.y;
		acoustic_game.bake_points[cluster][count][2] = point.z;
		acoustic_game.bake_point_count[cluster] = (unsigned char)(count + 1);
	}
	acoustic_game.baked_done = 0;
	acoustic_game.bake_stop = 0;
	acoustic_game.probes_wanted = !acoustic_game_left_out('F');
	acoustic_game.bake_working = pthread_create(&acoustic_game.bake_thread, NULL, acoustic_game_bake_thread, NULL) == 0;
	if (!acoustic_game.bake_working)
	{
		free(acoustic_game.baked);
		acoustic_game.baked = NULL;
	}
}

/* the bake stopped (between clusters) and let go of */
static void acoustic_game_bake_end(void)
{
	if (acoustic_game.bake_working)
	{
		__atomic_store_n(&acoustic_game.bake_stop, 1, __ATOMIC_RELEASE);
		pthread_join(acoustic_game.bake_thread, NULL);
	}
	acoustic_game.bake_working = FALSE;
	free(acoustic_game.baked);
	free(acoustic_game.bake_points);
	free(acoustic_game.bake_point_count);
	free(acoustic_game.furnish);
	free(acoustic_game.bake_raw);
	acoustic_game.furnish = NULL;
	acoustic_game.bake_raw = NULL;
	acoustic_game.baked = NULL;
	acoustic_game.bake_points = NULL;
	acoustic_game.bake_point_count = NULL;
	acoustic_game.baked_done = 0;
	free(acoustic_game.probes.probes);
	free(acoustic_game.probes.open);
	memset(&acoustic_game.probes, 0, sizeof(acoustic_game.probes));
	acoustic_game.probes_ready = 0;
}

/* prebake: the bake only while inhouse is heard. Its rooms and probes are
traced by the mode's own rules (acoustic_inhouse: openings, absorption),
so a bake begun in "enhanced" traced inhouse's rooms otherwise
and kept them in the cache under the same key, which inhouse then read
back; and only inhouse hears them. may_start: begun if inhouse and not
yet (the game's thread, the scene built); a bake still going once
inhouse is left is stopped, unkept, and begun again on the way back. With
audio.inhouse_prebake the game's thread waits for it here */
static void acoustic_game_bake_mode(boolean may_start)
{
	if (acoustic_inhouse && may_start && acoustic_game.built && !acoustic_game.bake_tried)
	{
		acoustic_game.bake_tried = TRUE;
		acoustic_game_prebake = config_boolean("audio.inhouse_prebake") ? 1 : 0;
		acoustic_game_bake_start();
		if (acoustic_game.bake_working && acoustic_game_prebake_wait())
		{
			unsigned long long started = SDL_GetTicksNS();

			pthread_join(acoustic_game.bake_thread, NULL);
			acoustic_game.bake_working = FALSE;
			platform_log("audio.propagation: prebake: the game waited %.0f ms for the bake",
				(double)(SDL_GetTicksNS() - started) / 1e6);
		}
	}
	else if (!acoustic_inhouse && acoustic_game.bake_tried && acoustic_game.bake_working &&
		(__atomic_load_n(&acoustic_game.baked_done, __ATOMIC_ACQUIRE) < acoustic_game.room_count ||
		(acoustic_game.probes_wanted && !__atomic_load_n(&acoustic_game.probes_ready, __ATOMIC_ACQUIRE))))
	{
		acoustic_game_bake_end();
		acoustic_game.bake_tried = FALSE;
		platform_log("audio.propagation: prebake: the bake stopped unkept (inhouse left)");
	}
}

/* the cluster's room if it is known (baked, for inhouse, or worked out
already), NULL if not: never asks for it */
static struct acoustic_room const *acoustic_game_known_room(short cluster)
{
	if (cluster < 0 || cluster >= acoustic_game.room_count || !acoustic_game.rooms)
		return NULL;
	if (acoustic_inhouse && acoustic_game.baked &&
		cluster < __atomic_load_n(&acoustic_game.baked_done, __ATOMIC_ACQUIRE) && acoustic_game.baked[cluster].decay[1] > 0.0f)
	{
		return &acoustic_game.baked[cluster];
	}
	return acoustic_game.room_known[cluster] ? &acoustic_game.rooms[cluster] : NULL;
}

/* (survey #4: a known room's absorption area, m^2, 0 not known) */
static float acoustic_game_room_area(int cluster, void *context)
{
	struct acoustic_room const *room = acoustic_game_known_room((short)cluster);

	(void)context;
	return room && room->decay[1] > 0.0f ? room->absorption_area : 0.0f;
}

/* the cluster's room: NULL while unknown (survey #3: its baked one once
the bake has it; else worked out from point on its own thread, one at a
time, the first time it is asked for) */
static struct acoustic_room const *acoustic_game_room(short cluster, float const *point)
{
	struct acoustic_game_room_job *job = acoustic_game.room_job;

	if (cluster < 0 || cluster >= acoustic_game.room_count || !acoustic_game.rooms)
		return NULL;
	if (acoustic_inhouse && acoustic_game.baked &&
		cluster < __atomic_load_n(&acoustic_game.baked_done, __ATOMIC_ACQUIRE) && acoustic_game.baked[cluster].decay[1] > 0.0f)
	{
		return &acoustic_game.baked[cluster];
	}
	if (acoustic_game.room_known[cluster])
		return &acoustic_game.rooms[cluster];
	/* (one done: taken) */
	if (job && (!acoustic_game.room_working || __atomic_load_n(&job->done, __ATOMIC_ACQUIRE)))
	{
		acoustic_game_room_end(TRUE);
		job = NULL;
		if (acoustic_game.room_known[cluster])
			return &acoustic_game.rooms[cluster];
	}
	if (!job)
	{
		job = calloc(1, sizeof(*job));
		if (!job)
			return NULL;
		job->scene = &acoustic_game.scene;
		memcpy(job->point, point, sizeof(job->point));
		job->cluster = cluster;
		acoustic_game.room_job = job;
		acoustic_game.room_working = pthread_create(&acoustic_game.room_thread, NULL, acoustic_game_room_thread, job) == 0;
		/* (no thread to be had: worked out here; in step with the frames:
		waited for) */
		if (!acoustic_game.room_working || acoustic_game_paced())
		{
			if (!acoustic_game.room_working)
				acoustic_game_room_thread(job);
			acoustic_game_room_end(TRUE);
			return &acoustic_game.rooms[cluster];
		}
	}
	return NULL;
}

/* inhouse (survey #2): a room's decays held to its volume's most
(acoustic_room_decay_most): each band's by the mid band's share, so its
colour is kept. Returns the share (1 when none is held, or left out: v) */
static float acoustic_game_decay_held(float volume, float *decays, int count)
{
	float most, share;
	int band;

	if (!acoustic_inhouse || acoustic_game_left_out('v') || count < 2 || decays[1] <= 0.0f)
		return 1.0f;
	most = acoustic_room_decay_most(volume);
	if (most <= 0.0f || decays[1] <= most)
		return 1.0f;
	share = most / decays[1];
	for (band = 0; band < count; band++)
		decays[band] *= share;
	return share;
}

/* the mixer's room shaped by the listener's (once it is known) */
static void acoustic_game_shape_room(float const *listener_point)
{
	struct acoustic_room const *room;
	short cluster = acoustic_game.listener_cluster;

	if (acoustic_game.shaped && acoustic_game.shaped_cluster == cluster)
		return;
	room = acoustic_game_room(cluster, listener_point);
	if (room && room->decay[1] > 0.0f)
	{
		float shape[4], decays[ACOUSTIC_BANDS];

		memcpy(decays, room->decay, sizeof(decays));
		acoustic_game_decay_held(room->volume, decays, ACOUSTIC_BANDS);
		shape[0] = decays[1];
		shape[1] = decays[2];
		shape[2] = decays[0];
		shape[3] = ACOUSTIC_GAME_ROOM_BLEND;
		dsound_port_set_room_shape(shape);
		acoustic_game.shaped = TRUE;
		acoustic_game.shaped_cluster = cluster;
	}
	else if (!room && cluster == NONE && acoustic_game.shaped)
	{
		dsound_port_set_room_shape(NULL);
		acoustic_game.shaped = FALSE;
		acoustic_game.shaped_cluster = NONE;
	}
}

/* inhouse (survey #1): the listener's openness gate for its room's late
tail (acoustic_room_openness): the room's escaped share, its cluster's sky
and the weather polyhedra's shelter at the listener; 0 while the room is
unknown, or leave-out o. Worked out again as the listener moves */
static float acoustic_game_open_gate(struct acoustic_room const *own)
{
	static real_point3d at;
	static short cluster = NONE;
	static float open = -1.0f, gate;
	struct structure_bsp const *structure = acoustic_game.structure;
	short listener_cluster = acoustic_game.listener_cluster;
	boolean use_trace = (acoustic_game.traced || acoustic_game.opened) && !acoustic_game_left_out('t');
	float room_open;
	int sky = -1, sheltered;

	if ((!own && !use_trace) || acoustic_game_left_out('o') || !structure)
		return 0.0f;
	room_open = use_trace ? acoustic_game.trace_open : own->open;
	room_open = room_open < 0.0f ? 0.0f : room_open > 1.0f ? 1.0f : room_open;
	if (cluster == listener_cluster && open == room_open && !memcmp(&at, &acoustic_game.listener_position, sizeof(at)))
		return gate;
	if (listener_cluster >= 0 && listener_cluster < structure->clusters.count)
	{
		sky = TAG_BLOCK_GET_ELEMENT(&structure->clusters, listener_cluster, struct structure_cluster)->sky_index !=
			NONE ? 1 : 0;
	}
	sheltered = acoustic_game_sheltered(&acoustic_game.listener_position);
	at = acoustic_game.listener_position;
	cluster = listener_cluster;
	open = room_open;
	gate = acoustic_room_openness(room_open, sky, sheltered);
	if (getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE"))
		platform_log("acoustic open: cl %d open %.2f sky %d sheltered %d gate %.2f", cluster, open, sky, sheltered, gate);
	return gate;
}

/* (inhouse: the trace's own thread) */
static void *acoustic_game_trace_thread(void *argument)
{
	struct acoustic_game_room_job *job = argument;
	unsigned long long started = SDL_GetTicksNS();

	acoustic_room_trace(job->scene, job->point, ACOUSTIC_GAME_TRACE_RAYS, ACOUSTIC_GAME_TRACE_BOUNCES, job->seed,
		&job->room);
	job->took_ns = SDL_GetTicksNS() - started;
	__atomic_store_n(&job->done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* the trace let go of (waited for, if its thread runs); keep: its decays
taken into the smoothed ones */
static void acoustic_game_trace_end(boolean keep)
{
	struct acoustic_game_room_job *job = acoustic_game.trace_job;

	if (!job)
		return;
	if (acoustic_game.trace_working)
		pthread_join(acoustic_game.trace_thread, NULL);
	acoustic_game.trace_working = FALSE;
	if (keep && job->room.decay[1] > 0.0f)
	{
		float held, area, mfp;
		int band;

		/* (survey #10: furnished as its cluster's baked room is) */
		if (acoustic_game.furnish && job->cluster >= 0 && job->cluster < acoustic_game.room_count)
			acoustic_room_furnish(&job->room, acoustic_game.furnish[job->cluster]);
		/* (survey #2: held to the room's volume first) */
		held = acoustic_game_decay_held(job->room.volume, job->room.decay, ACOUSTIC_BANDS);
		/* (upgrade #5: Sabine-scaled heard absorption area and mean free path) */
		area = job->room.heard_area > 0.0f ? job->room.heard_area : job->room.absorption_area;
		if (area > 0.0f && held > 0.0f)
			area /= held;
		mfp = job->room.mean_free_path;
		/* (survey #3: the first trace in a place refines its cluster's baked
		room, not starts afresh) */
		if (!acoustic_game.traced && acoustic_game.baked && !acoustic_game_left_out('b'))
		{
			struct acoustic_room const *baked = acoustic_game_known_room(acoustic_game.listener_cluster);

			if (baked && baked == &acoustic_game.baked[acoustic_game.listener_cluster])
			{
				float decays[ACOUSTIC_BANDS];
				float baked_held, baked_area;

				memcpy(decays, baked->decay, sizeof(decays));
				baked_held = acoustic_game_decay_held(baked->volume, decays, ACOUSTIC_BANDS);
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					acoustic_game.trace_decay[band] = decays[band] < 0.05f ? 0.05f : decays[band] > 20.0f ? 20.0f : decays[band];
				baked_area = baked->heard_area > 0.0f ? baked->heard_area : baked->absorption_area;
				if (baked_area > 0.0f && baked_held > 0.0f)
					baked_area /= baked_held;
				acoustic_game.trace_area = baked_area >= 1.0f ? (baked_area > 1.0e6f ? 1.0e6f : baked_area) : 0.0f;
				acoustic_game.trace_path = baked->mean_free_path >= 0.5f ?
					(baked->mean_free_path > 100.0f ? 100.0f : baked->mean_free_path) : 0.0f;
				acoustic_game.trace_open = baked->open;
				memcpy(acoustic_game.trace_opening, baked->opening, sizeof(acoustic_game.trace_opening));
				acoustic_game.traced = TRUE;
			}
		}
		for (band = 0; band < ACOUSTIC_BANDS; band++)
		{
			float decay = job->room.decay[band];

			decay = decay < 0.05f ? 0.05f : decay > 20.0f ? 20.0f : decay;
			acoustic_game.trace_decay[band] = acoustic_game.traced ?
				expf((1.0f - ACOUSTIC_GAME_TRACE_WEIGHT) * logf(acoustic_game.trace_decay[band]) +
					ACOUSTIC_GAME_TRACE_WEIGHT * logf(decay)) : decay;
		}
		if (area > 0.0f)
		{
			float clamped_area = area < 1.0f ? 1.0f : area > 1.0e6f ? 1.0e6f : area;

			acoustic_game.trace_area = (acoustic_game.traced && acoustic_game.trace_area > 0.0f) ?
				expf((1.0f - ACOUSTIC_GAME_TRACE_WEIGHT) * logf(acoustic_game.trace_area) +
					ACOUSTIC_GAME_TRACE_WEIGHT * logf(clamped_area)) : clamped_area;
		}
		if (mfp > 0.0f)
		{
			float clamped_mfp = mfp < 0.5f ? 0.5f : mfp > 100.0f ? 100.0f : mfp;

			acoustic_game.trace_path = (acoustic_game.traced && acoustic_game.trace_path > 0.0f) ?
				expf((1.0f - ACOUSTIC_GAME_TRACE_WEIGHT) * logf(acoustic_game.trace_path) +
					ACOUSTIC_GAME_TRACE_WEIGHT * logf(clamped_mfp)) : clamped_mfp;
		}
		{
			float keep_w = acoustic_game.traced ? 1.0f - ACOUSTIC_GAME_TRACE_WEIGHT : 0.0f;
			int k;

			acoustic_game.trace_open = keep_w * acoustic_game.trace_open + (1.0f - keep_w) * job->room.open;
			for (k = 0; k < 3; k++)
				acoustic_game.trace_opening[k] = keep_w * acoustic_game.trace_opening[k] + (1.0f - keep_w) * job->room.opening[k];
		}
		acoustic_game.traced = TRUE;
		acoustic_game.opened = TRUE;
		acoustic_game.trace_ns += job->took_ns;
		if (++acoustic_game.traces % 40 == 0)
		{
			platform_log("audio.propagation: room traces: %lu, %.2f ms each on their own thread", acoustic_game.traces,
				(double)acoustic_game.trace_ns / 1e6 / (double)acoustic_game.traces);
		}
		/* (for the comparison: the trace beside the cluster's room, S5) */
		if (getenv("HALO_ACOUSTIC_TRACE"))
		{
			short cluster = acoustic_game.listener_cluster;
			struct acoustic_room const *s5 = cluster >= 0 && cluster < acoustic_game.room_count && acoustic_game.rooms &&
				acoustic_game.room_known[cluster] ? &acoustic_game.rooms[cluster] : NULL;

			platform_log("audio.propagation: room trace: cl %d at %.1f %.1f %.1f T30 %.2f %.2f %.2f EDT %.2f %.2f %.2f C50 %.1f %.1f %.1f "
				"open %.2f mfp %.1f smoothed %.2f %.2f %.2f | s5 %.2f %.2f %.2f | %.2f ms",
				cluster, job->point[0], job->point[1], job->point[2], job->room.decay[0], job->room.decay[1], job->room.decay[2], job->room.edt[0],
				job->room.edt[1], job->room.edt[2], job->room.c50[0], job->room.c50[1], job->room.c50[2],
				job->room.open, job->room.mean_free_path, acoustic_game.trace_decay[0], acoustic_game.trace_decay[1],
				acoustic_game.trace_decay[2], s5 ? s5->decay[0] : 0.0f, s5 ? s5->decay[1] : 0.0f,
				s5 ? s5->decay[2] : 0.0f,
				(double)job->took_ns / 1e6);
		}
	}
	/* inhouse: open sky, no room traced (a beach, the markers): its
	openness taken in all the same, so the cluster's room's tail is let
	through as the place is open, not as open as the last room heard */
	else if (keep && job->room.rays + job->room.open > 0.0f && !acoustic_game_left_out('O'))
	{
		float hold = acoustic_game.opened ? 1.0f - ACOUSTIC_GAME_TRACE_WEIGHT : 0.0f;
		int k;

		acoustic_game.trace_open = hold * acoustic_game.trace_open + (1.0f - hold) * job->room.open;
		for (k = 0; k < 3; k++)
			acoustic_game.trace_opening[k] = hold * acoustic_game.trace_opening[k] + (1.0f - hold) * job->room.opening[k];
		acoustic_game.opened = TRUE;
		if (getenv("HALO_ACOUSTIC_TRACE"))
			platform_log("audio.propagation: open sky: cl %d at %.1f %.1f %.1f open %.2f smoothed %.2f | %.2f ms",
				acoustic_game.listener_cluster, job->point[0], job->point[1], job->point[2], job->room.open,
				acoustic_game.trace_open, (double)job->took_ns / 1e6);
	}
	free(job);
	acoustic_game.trace_job = NULL;
}

/* inhouse: the listener's room traced again from where the listener is,
ACOUSTIC_GAME_TRACE_SECONDS apart (one at a time; in step with the frames:
waited for) */
static void acoustic_game_trace_room(float const *listener_point, unsigned long long now)
{
	struct acoustic_game_room_job *job = acoustic_game.trace_job;

	if (job && (!acoustic_game.trace_working || __atomic_load_n(&job->done, __ATOMIC_ACQUIRE)))
	{
		acoustic_game_trace_end(TRUE);
		job = NULL;
	}
	if (job || (acoustic_game.trace_started &&
		now - acoustic_game.traced_at < (unsigned long long)(ACOUSTIC_GAME_TRACE_SECONDS * 1e9f)))
	{
		return;
	}
	job = calloc(1, sizeof(*job));
	if (!job)
		return;
	job->scene = &acoustic_game.scene;
	memcpy(job->point, listener_point, sizeof(job->point));
	job->cluster = acoustic_game.listener_cluster;
	/* inhouse (survey #20; leave-out F): once the probes are baked, the
	room here from those near that see it, in place of a trace (one where
	none does) */
	if (acoustic_inhouse && __atomic_load_n(&acoustic_game.probes_ready, __ATOMIC_ACQUIRE))
	{
		unsigned long long started = SDL_GetTicksNS();

		/* (open-sky markers alone: open sky, heard as such, no trace) */
		if (acoustic_probes_at(&acoustic_game.scene, &acoustic_game.probes, listener_point, &job->room) &&
			(job->room.decay[1] > 0.0f || job->room.open >= 1.0f))
		{
			job->took_ns = SDL_GetTicksNS() - started;
			job->done = 1;
			acoustic_game.trace_job = job;
			acoustic_game.trace_started = TRUE;
			acoustic_game.traced_at = now;
			acoustic_game.trace_working = FALSE;
			acoustic_game.probe_heard++;
			acoustic_game_trace_end(TRUE);
			return;
		}
		memset(&job->room, 0, sizeof(job->room));
	}
	job->seed = ++acoustic_game.trace_seed;
	acoustic_game.trace_job = job;
	acoustic_game.trace_started = TRUE;
	acoustic_game.traced_at = now;
	acoustic_game.trace_working = pthread_create(&acoustic_game.trace_thread, NULL, acoustic_game_trace_thread,
		job) == 0;
	if (!acoustic_game.trace_working || acoustic_game_paced())
	{
		if (!acoustic_game.trace_working)
			acoustic_game_trace_thread(job);
		acoustic_game_trace_end(TRUE);
	}
}

/* inhouse: the mixer's room shaped by the traced decays (again as one
changes by a twentieth); FALSE: none traced yet */
static boolean acoustic_game_shape_traced(void)
{
	float shape[4];
	int band;

	if (!acoustic_game.traced)
		return FALSE;
	if (acoustic_game.shaped && acoustic_game.shaped_cluster == ACOUSTIC_GAME_TRACED_ROOM)
	{
		for (band = 0; band < ACOUSTIC_BANDS; band++)
		{
			if (fabsf(acoustic_game.trace_decay[band] - acoustic_game.trace_sent[band]) >
				ACOUSTIC_GAME_TRACE_CHANGE * acoustic_game.trace_sent[band])
			{
				break;
			}
		}
		if (band == ACOUSTIC_BANDS)
			return TRUE;
	}
	shape[0] = acoustic_game.trace_decay[1];
	shape[1] = acoustic_game.trace_decay[2];
	shape[2] = acoustic_game.trace_decay[0];
	shape[3] = ACOUSTIC_GAME_ROOM_BLEND;
	dsound_port_set_room_shape(shape);
	memcpy(acoustic_game.trace_sent, acoustic_game.trace_decay, sizeof(acoustic_game.trace_sent));
	acoustic_game.shaped = TRUE;
	acoustic_game.shaped_cluster = ACOUSTIC_GAME_TRACED_ROOM;
	return TRUE;
}

/* ---------- the bench's switches and logs */

/* HALO_ACOUSTIC_OFF (the bench's level check): the parts of "enhanced" and
"inhouse" its letters name left out, r the early reflections, c the coupled
tail, n the near field, s the room's shape, l the listener's room's own
tail (inhouse), e the vehicles' engines' width and room (inhouse), g
reflections from a sound's minimum distance (inhouse), w the way round's
reflected share (inhouse), d distant walls' echoes (inhouse), t the traced
room (inhouse: the cluster's, S5, in its place), a the map's own air
(inhouse: 20 C and 50% everywhere), o the openness gate (inhouse: open
places' tails as closed rooms', grates walls), v the room's tail sized to
it (inhouse: its eight lines, the largest room's, its decay unheld), b the
rooms' bake (inhouse: each cluster's room from where it is first heard), f
the rooms' furnishing (inhouse: bare shells, as the BSP has them), k the
walls' thickness (inhouse: every wall its material's typical one), p the
tail's direction (inhouse: the room's tail all round, open or not), q the
portals' ways worked out at load (inhouse: searched for each time), h
doors part open as they move (inhouse: a moving door open), j the
listener's room rung by sounds in others (inhouse: by its own only), m
sounds over hills and rocks where no doorway leads (inhouse: through them
only), i the tail's ears made alike as a diffuse field's (inhouse, the
mixer's own: the six lines as panned), u height heard sharper (inhouse:
the table's elevation as the Xbox's), x guns and talkers heard by where
they face (inhouse: all round alike), y far sounds heard as late as they
arrive, past 30 m and at most 0.2 s (inhouse: at once), z soft ground's
dip (dirt, sand, snow, leaves) in far sounds over it (inhouse: its floor
bounce as hard ground's), G rain heard where it falls on the listener, its
hiss and far sounds' highs masked by it (inhouse: dry), H a far voice's
path traced with half the rays (inhouse: all of them for every voice), P
the listener probes 3 m apart throughout (inhouse: halfway ones added
where neighbours disagree, acoustic_probes_refine_spots), R a probe at
every floor place (inhouse: the reachable-floor filter, coarse ones out of
bounds), Q the HRTF equalised to its diffuse field (enhanced and inhouse:
the table as the Xbox's), T a gun's or a talker's room tail fed by
what it radiates all round (inhouse: by what it sends ahead) */
static int acoustic_game_left_out(char part)
{
	static char const *off = (char const *)-1;

	if (off == (char const *)-1)
		off = getenv("HALO_ACOUSTIC_OFF");
	return off && strchr(off, part) ? 1 : 0;
}

/* HALO_ACOUSTIC_TRACE set: each channel's path in "enhanced" or "inhouse"
as it is worked out, a quarter second apart at most */
static void acoustic_game_trace(short channel_index, long sound_index, float const *source, short source_cluster,
	float const *listener, struct acoustic_path const *path, unsigned long long now)
{
	static int tracing = -1;
	static unsigned long long logged_at[ACOUSTIC_GAME_CHANNELS];
	float distance, air[ACOUSTIC_BANDS] = { 1.0f, 1.0f, 1.0f };

	if (tracing < 0)
		tracing = getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE") ? 1 : 0;
	if (!tracing || now - logged_at[channel_index] < 250000000ull)
		return;
	logged_at[channel_index] = now;
	distance = sqrtf((source[0] - listener[0]) * (source[0] - listener[0]) +
		(source[1] - listener[1]) * (source[1] - listener[1]) + (source[2] - listener[2]) * (source[2] - listener[2]));
	if (acoustic_inhouse)
		acoustic_air(path->portals_crossed > 0 ? path->path_length : distance, air);
	platform_log("acoustic trace: mode %s t %.3f ch %d sound %ld at %.2f %.2f %.2f cl %d/%d dist %.2f -> gain %.3f %.3f "
		"%.3f open %.2f portals %d air %.3f %.3f %.3f", acoustic_inhouse ? "inhouse" : "enhanced", (double)now / 1e9,
		channel_index, sound_index, source[0], source[1], source[2], source_cluster, acoustic_game.listener_cluster,
		distance, path->gain[0], path->gain[1], path->gain[2], path->open, path->portals_crossed, air[0], air[1], air[2]);
}

/* (the in-tree engine's own time so far, for the bench: every 2000 paths
and when the map goes) */
static void acoustic_game_log_costs(void)
{
	platform_log("audio.propagation: %s's costs: paths %.1f ms in %llu, reflections %.1f ms in %llu, rooms %.1f ms "
		"in %llu", acoustic_inhouse ? "inhouse" : "enhanced", acoustic_game.costs[0] / 1e6, acoustic_game.cost_counts[0],
		acoustic_game.costs[1] / 1e6, acoustic_game.cost_counts[1], acoustic_game.costs[2] / 1e6,
		acoustic_game.cost_counts[2]);
	if (acoustic_inhouse)
		platform_log("audio.propagation: inhouse kept %llu still paths as they were; the probes gave the room %lu "
			"times; %llu paths with half the rays", acoustic_game.kept_count, acoustic_game.probe_heard,
			acoustic_game.lod_count);
}

/* ---------- async ray-tracing & off-thread door Dijkstra (upgrade #1) */

struct acoustic_ray_job
{
	short channel_index;
	short source_cluster;
	long sound_index;
	float source[3];
	float radius;
	int lod;
	boolean has_source_room;
	struct acoustic_room source_room;
};

struct acoustic_ray_input
{
	unsigned long long seq;
	unsigned long long now;
	float listener[3];
	short listener_cluster;
	int inhouse;
	int left_out_r, left_out_w, left_out_z, left_out_c, left_out_j;
	int portal_count;
	unsigned long doors_gen;
	unsigned char portal_open[ACOUSTIC_GAME_MAXIMUM_PORTALS];
	float portal_covered[ACOUSTIC_GAME_MAXIMUM_PORTALS];
	struct acoustic_obb obbs[ACOUSTIC_DYNAMIC_OBBS];
	int obb_count;
	int cluster_area_count;
	float cluster_areas[MAXIMUM_CLUSTERS_PER_STRUCTURE];
	int job_count;
	struct acoustic_ray_job jobs[ACOUSTIC_GAME_CHANNELS];
};

struct acoustic_ray_output
{
	unsigned long long seq;
	unsigned long long now;
	long sound_index;
	unsigned long doors_gen;
	short source_cluster;
	float source[3];
	float listener[3];
	struct acoustic_path path;
	int reflection_count;
	struct acoustic_reflection reflections[ACOUSTIC_REFLECTIONS];
	short coupled_cluster;
	float joined;
	boolean grounded;
	struct acoustic_ground_effect ground;
};

struct acoustic_apply_entry
{
	short channel_index;
	long sound_index;
	struct sound_location location;
	real_matrix4x3 listener;
	unsigned long long now;
};

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_cond_t done_cond;
	pthread_t thread;
	boolean running;
	boolean stop;
	/* worker-owned scene overlay: shares immutable BVH/triangles/wedges/packed
	with acoustic_game.scene, owns mutable portals, portal_covered, and
	route_distance[1]/route_next[1] */
	struct acoustic_scene scene;
	struct acoustic_walls walls;
	boolean walls_found;
	unsigned long long walls_at;
	/* pending latest input (overwritten on main thread without blocking) */
	struct acoustic_ray_input pending;
	boolean pending_valid;
	unsigned long long pending_seq;
	/* worker private copy while running */
	struct acoustic_ray_input active_input;
	struct acoustic_ray_output batch_out[ACOUSTIC_GAME_CHANNELS];
	/* committed per-channel latest outputs */
	unsigned long long completed_seq;
	struct acoustic_ray_output results[ACOUSTIC_GAME_CHANNELS];
	unsigned long long costs[3], cost_counts[3], lod_count;
} acoustic_ray_worker = {
	PTHREAD_MUTEX_INITIALIZER,
	PTHREAD_COND_INITIALIZER,
	PTHREAD_COND_INITIALIZER
};

static struct
{
	boolean active;
	boolean doors_dirty;
	unsigned long long next_seq;
	unsigned long long pulled_seq;
	unsigned char main_portal_open[ACOUSTIC_GAME_MAXIMUM_PORTALS];
	float main_portal_covered[ACOUSTIC_GAME_MAXIMUM_PORTALS];
	struct acoustic_ray_input input;
	int apply_count;
	struct acoustic_apply_entry applies[ACOUSTIC_GAME_CHANNELS];
} acoustic_ray_staging;

static float acoustic_game_worker_room_area(int cluster, void *context)
{
	struct acoustic_ray_input const *in = (struct acoustic_ray_input const *)context;

	if (!in || cluster < 0 || cluster >= in->cluster_area_count)
		return 0.0f;
	return in->cluster_areas[cluster];
}

static void acoustic_game_ray_run_pass(struct acoustic_ray_input const *in)
{
	struct acoustic_scene *wscene = &acoustic_ray_worker.scene;
	unsigned long long batch_costs[3] = { 0, 0, 0 };
	unsigned long long batch_counts[3] = { 0, 0, 0 };
	unsigned long long batch_lod = 0;
	int pcount = wscene->portal_count < in->portal_count ? wscene->portal_count : in->portal_count;
	boolean opened = FALSE;
	int n, j;

	/* (apply door open/covered changes and run all-pairs Dijkstra off-thread) */
	for (n = 0; n < pcount; n++)
	{
		int open = in->portal_open[n] ? 1 : 0;

		if (wscene->portals && wscene->portals[n].open != open)
		{
			wscene->portals[n].open = open;
			opened = TRUE;
		}
		if (wscene->portal_covered && wscene->portal_covered[n] != in->portal_covered[n])
			wscene->portal_covered[n] = in->portal_covered[n];
	}
	if (opened)
		acoustic_scene_routes_open(wscene);

	/* (upgrade #3: attach dynamic OBBs for vehicles, doors, and lifts/platforms) */
	wscene->dynamic_obbs = in->obb_count > 0 ? in->obbs : NULL;
	wscene->dynamic_obb_count = in->obb_count;

	if (in->job_count > 0)
	{
		if (!acoustic_ray_worker.walls_found ||
			((memcmp(acoustic_ray_worker.walls.listener, in->listener, sizeof(in->listener)) || in->obb_count > 0) &&
			in->now - acoustic_ray_worker.walls_at >= (unsigned long long)(ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f)))
		{
			acoustic_listener_walls(wscene, in->listener, &acoustic_ray_worker.walls);
			acoustic_ray_worker.walls_found = TRUE;
			acoustic_ray_worker.walls_at = in->now;
		}
	}

	for (j = 0; j < in->job_count; j++)
	{
		struct acoustic_ray_job const *job = &in->jobs[j];
		struct acoustic_ray_output *out = &acoustic_ray_worker.batch_out[j];
		unsigned long long started, reflected, done_ns;

		memset(out, 0, sizeof(*out));
		out->seq = in->seq;
		out->now = in->now;
		out->sound_index = job->sound_index;
		out->doors_gen = in->doors_gen;
		out->source_cluster = job->source_cluster;
		memcpy(out->source, job->source, sizeof(out->source));
		memcpy(out->listener, in->listener, sizeof(out->listener));
		out->coupled_cluster = NONE;

		started = SDL_GetTicksNS();
		acoustic_propagate_clusters_lod(wscene, job->source, job->source_cluster, job->radius,
			in->listener, in->listener_cluster, &out->path, job->lod);
		batch_lod += (unsigned long long)(job->lod ? 1 : 0);
		reflected = SDL_GetTicksNS();
		batch_costs[0] += reflected - started;
		batch_counts[0]++;

		out->reflection_count = in->left_out_r ? 0 :
			acoustic_early_reflections_from(wscene, &acoustic_ray_worker.walls, job->source,
				out->reflections, ACOUSTIC_REFLECTIONS);
		if (in->inhouse && out->path.portals_crossed == 1 && !in->left_out_w && job->has_source_room)
		{
			struct acoustic_reflection tap;

			if (acoustic_reflected_around(wscene, job->source, in->listener, &job->source_room, &out->path, &tap))
				acoustic_reflection_add(out->reflections, &out->reflection_count, ACOUSTIC_REFLECTIONS, &tap);
		}
		if (in->inhouse && !in->left_out_z && out->path.open >= 0.5f &&
			acoustic_ground(wscene, job->source, in->listener, &out->ground))
		{
			out->reflection_count = acoustic_ground_floor(&out->ground, in->listener, out->reflections,
				out->reflection_count);
			out->grounded = TRUE;
		}
		started = SDL_GetTicksNS();
		batch_costs[1] += started - reflected;
		batch_counts[1]++;

		if (!in->left_out_c && job->source_cluster != NONE && job->source_cluster != in->listener_cluster &&
			out->path.portals_crossed > 0 && job->has_source_room)
		{
			out->coupled_cluster = job->source_cluster;
			if (in->inhouse && !in->left_out_j)
			{
				out->joined = acoustic_room_chain_transfer(wscene, job->source, job->source_cluster,
					in->listener, in->listener_cluster, acoustic_game_worker_room_area, (void *)in);
			}
		}
		done_ns = SDL_GetTicksNS();
		batch_costs[2] += done_ns - started;
		batch_counts[2]++;
	}

	wscene->dynamic_obbs = NULL;
	wscene->dynamic_obb_count = 0;

	pthread_mutex_lock(&acoustic_ray_worker.lock);
	for (j = 0; j < in->job_count; j++)
	{
		short ch = in->jobs[j].channel_index;

		if (ch >= 0 && ch < ACOUSTIC_GAME_CHANNELS)
			acoustic_ray_worker.results[ch] = acoustic_ray_worker.batch_out[j];
	}
	for (n = 0; n < 3; n++)
	{
		acoustic_ray_worker.costs[n] += batch_costs[n];
		acoustic_ray_worker.cost_counts[n] += batch_counts[n];
	}
	acoustic_ray_worker.lod_count += batch_lod;
	acoustic_ray_worker.completed_seq = in->seq;
	pthread_cond_broadcast(&acoustic_ray_worker.done_cond);
	pthread_mutex_unlock(&acoustic_ray_worker.lock);
}

static void *acoustic_game_ray_thread(void *argument)
{
	(void)argument;
	for (;;)
	{
		pthread_mutex_lock(&acoustic_ray_worker.lock);
		while (!acoustic_ray_worker.stop && !acoustic_ray_worker.pending_valid)
			pthread_cond_wait(&acoustic_ray_worker.cond, &acoustic_ray_worker.lock);
		if (acoustic_ray_worker.stop)
		{
			pthread_mutex_unlock(&acoustic_ray_worker.lock);
			break;
		}
		acoustic_ray_worker.active_input = acoustic_ray_worker.pending;
		acoustic_ray_worker.pending_valid = FALSE;
		pthread_mutex_unlock(&acoustic_ray_worker.lock);

		acoustic_game_ray_run_pass(&acoustic_ray_worker.active_input);
	}
	return NULL;
}

static void acoustic_game_ray_start(void)
{
	struct acoustic_scene const *src = &acoustic_game.scene;
	struct acoustic_scene *dst = &acoustic_ray_worker.scene;
	int pcount = src->portal_count;
	int rcount = src->route_portals;
	int n;

	acoustic_game_ray_stop();
	memset(dst, 0, sizeof(*dst));
	*dst = *src;
	dst->portals = NULL;
	dst->portal_covered = NULL;
	dst->route_distance[1] = NULL;
	dst->route_next[1] = NULL;
	dst->dynamic_obbs = NULL;
	dst->dynamic_obb_count = 0;
	if (pcount > 0 && src->portals)
	{
		dst->portals = malloc((size_t)pcount * sizeof(*dst->portals));
		if (dst->portals)
			memcpy(dst->portals, src->portals, (size_t)pcount * sizeof(*dst->portals));
		for (n = 0; n < pcount && n < ACOUSTIC_GAME_MAXIMUM_PORTALS; n++)
			acoustic_ray_staging.main_portal_open[n] = src->portals[n].open ? 1 : 0;
	}
	if (pcount > 0 && src->portal_covered)
	{
		dst->portal_covered = calloc((size_t)pcount, sizeof(float));
		if (dst->portal_covered)
			memcpy(dst->portal_covered, src->portal_covered, (size_t)pcount * sizeof(float));
		for (n = 0; n < pcount && n < ACOUSTIC_GAME_MAXIMUM_PORTALS; n++)
			acoustic_ray_staging.main_portal_covered[n] = src->portal_covered[n];
	}
	if (rcount > 0 && src->route_distance[1] && src->route_next[1])
	{
		size_t cells = (size_t)rcount * (size_t)rcount;

		dst->route_distance[1] = malloc(cells * sizeof(float));
		dst->route_next[1] = malloc(cells * sizeof(unsigned short));
		if (dst->route_distance[1] && dst->route_next[1])
		{
			memcpy(dst->route_distance[1], src->route_distance[1], cells * sizeof(float));
			memcpy(dst->route_next[1], src->route_next[1], cells * sizeof(unsigned short));
		}
		else
		{
			free(dst->route_distance[1]);
			free(dst->route_next[1]);
			dst->route_distance[1] = NULL;
			dst->route_next[1] = NULL;
			dst->route_portals = 0;
		}
	}
	acoustic_ray_worker.walls_found = FALSE;
	acoustic_ray_worker.walls_at = 0;
	acoustic_ray_worker.stop = FALSE;
	acoustic_ray_worker.pending_valid = FALSE;
	acoustic_ray_worker.pending_seq = 0;
	acoustic_ray_worker.completed_seq = 0;
	memset(acoustic_ray_worker.results, 0, sizeof(acoustic_ray_worker.results));
	memset(acoustic_ray_worker.costs, 0, sizeof(acoustic_ray_worker.costs));
	memset(acoustic_ray_worker.cost_counts, 0, sizeof(acoustic_ray_worker.cost_counts));
	acoustic_ray_worker.lod_count = 0;
	acoustic_ray_staging.active = FALSE;
	acoustic_ray_staging.doors_dirty = FALSE;
	acoustic_ray_staging.next_seq = 0;
	acoustic_ray_staging.pulled_seq = 0;
	acoustic_ray_staging.apply_count = 0;
	acoustic_ray_staging.input.job_count = 0;
	acoustic_ray_worker.running = pthread_create(&acoustic_ray_worker.thread, NULL, acoustic_game_ray_thread, NULL) == 0;
}

static void acoustic_game_ray_stop(void)
{
	if (acoustic_ray_worker.running)
	{
		pthread_mutex_lock(&acoustic_ray_worker.lock);
		acoustic_ray_worker.stop = TRUE;
		pthread_cond_signal(&acoustic_ray_worker.cond);
		pthread_mutex_unlock(&acoustic_ray_worker.lock);
		pthread_join(acoustic_ray_worker.thread, NULL);
		acoustic_ray_worker.running = FALSE;
	}
	acoustic_ray_worker.stop = FALSE;
	acoustic_ray_worker.pending_valid = FALSE;
	free(acoustic_ray_worker.scene.portals);
	free(acoustic_ray_worker.scene.portal_covered);
	free(acoustic_ray_worker.scene.route_distance[1]);
	free(acoustic_ray_worker.scene.route_next[1]);
	memset(&acoustic_ray_worker.scene, 0, sizeof(acoustic_ray_worker.scene));
	acoustic_ray_worker.walls_found = FALSE;
	acoustic_ray_staging.active = FALSE;
	acoustic_ray_staging.doors_dirty = FALSE;
	acoustic_ray_staging.apply_count = 0;
	acoustic_ray_staging.input.job_count = 0;
}

/* poll door open/covered states on the main thread without mutating scene or
running Dijkstra (the worker thread diffs and runs acoustic_scene_routes_open) */
static boolean acoustic_game_doors_poll(void)
{
	boolean changed = FALSE;
	int pcount = acoustic_game.scene.portal_count;
	int n;

	if (!acoustic_game.structure || pcount != MIN(((struct structure_bsp *)acoustic_game.structure)->cluster_portals.count,
		ACOUSTIC_GAME_MAXIMUM_PORTALS))
	{
		return FALSE;
	}
	for (n = 0; n < pcount; n++)
	{
		int open = !door_portals_portal_shut((short)n);
		float covered = acoustic_inhouse && open && acoustic_game.scene.portal_covered && !acoustic_game_left_out('h') ?
			floorf(door_portals_portal_covered((short)n) * 8.0f + 0.5f) / 8.0f : 0.0f;

		if (covered >= 1.0f)
		{
			open = 0;
			covered = 0.0f;
		}
		if (acoustic_ray_staging.main_portal_open[n] != (unsigned char)(open ? 1 : 0))
		{
			acoustic_ray_staging.main_portal_open[n] = (unsigned char)(open ? 1 : 0);
			changed = TRUE;
		}
		if (acoustic_ray_staging.main_portal_covered[n] != covered)
		{
			acoustic_ray_staging.main_portal_covered[n] = covered;
			changed = TRUE;
		}
	}
	if (changed)
	{
		acoustic_game.doors_changed++;
		acoustic_ray_staging.doors_dirty = TRUE;
	}
	return changed;
}

/* pull any newly completed voice results from the ray worker into main-thread
channel state (microsecond lock + copy of only updated channels) */
static void acoustic_game_ray_pull(void)
{
	unsigned long long completed;
	int ch, n;

	pthread_mutex_lock(&acoustic_ray_worker.lock);
	completed = acoustic_ray_worker.completed_seq;
	if (completed == acoustic_ray_staging.pulled_seq)
	{
		pthread_mutex_unlock(&acoustic_ray_worker.lock);
		return;
	}
	for (ch = 0; ch < ACOUSTIC_GAME_CHANNELS; ch++)
	{
		struct acoustic_ray_output const *res = &acoustic_ray_worker.results[ch];
		struct acoustic_game_channel *state = &acoustic_game.channels[ch];

		if (res->seq <= state->pulled_seq || res->sound_index != state->sound_index)
			continue;
		state->pulled_seq = res->seq;
		state->path = res->path;
		state->reflection_count = res->reflection_count;
		if (res->reflection_count > 0)
			memcpy(state->reflections, res->reflections, (size_t)res->reflection_count * sizeof(state->reflections[0]));
		state->coupled_cluster = res->coupled_cluster;
		state->joined = res->joined;
		state->grounded = res->grounded;
		state->ground = res->ground;
		state->occluded = 0.0f;
		state->computed_at = state->has_result ? res->now :
			res->now - (unsigned long long)((ch % 4) * (ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f) / 4.0f);
		state->has_result = TRUE;
		if (res->doors_gen == acoustic_game.doors_changed)
			state->needs_trace = FALSE;
		acoustic_game_trace((short)ch, res->sound_index, res->source, res->source_cluster, res->listener,
			&state->path, res->now);
	}
	for (n = 0; n < 3; n++)
	{
		acoustic_game.costs[n] += acoustic_ray_worker.costs[n];
		acoustic_game.cost_counts[n] += acoustic_ray_worker.cost_counts[n];
		acoustic_ray_worker.costs[n] = 0;
		acoustic_ray_worker.cost_counts[n] = 0;
	}
	acoustic_game.lod_count += acoustic_ray_worker.lod_count;
	acoustic_ray_worker.lod_count = 0;
	acoustic_ray_staging.pulled_seq = completed;
	pthread_mutex_unlock(&acoustic_ray_worker.lock);

	if (acoustic_game.cost_counts[2] > 0 && (acoustic_game.cost_counts[2] % 2000) == 0)
		acoustic_game_log_costs();
}

/* ---------- each channel */

static void acoustic_game_off(struct acoustic_game_channel *state, short channel_index)
{
	if (state->on)
		dsound_port_set_channel_acoustic(channel_index, FALSE, NULL, 0, 0, 0, 0, NULL, NULL);
	if (state->late_only_set)
		dsound_port_set_channel_late_only(channel_index, FALSE);
	state->on = FALSE;
	state->late_only_set = FALSE;
	state->has_result = FALSE;
	state->needs_trace = FALSE;
	state->trace_scheduled = FALSE;
	state->sound_index = NONE;
}

static void acoustic_game_apply_channel(
	short channel_index,
	long sound_index,
	struct sound_location const *location,
	real_matrix4x3 const *listener,
	unsigned long long now)
{
	struct acoustic_game_channel *state = &acoustic_game.channels[channel_index];
	float source[3], heard_from[3], place[3];
	float dx, dy, dz;
	long direct, direct_hf, room;
	real_point3d place_point, relative;
	float reflections[ACOUSTIC_REFLECTIONS * 6], coupled[17];
	struct acoustic_room const *coupled_room;
	boolean want_late_only;
	int n;

	if (!state->has_result || state->sound_index != sound_index)
	{
		/* (brand-new voice awaiting first async worker pass: still bypass
		redundant Xbox I3DL2 reverb in inhouse mode) */
		want_late_only = acoustic_inhouse && !acoustic_game_left_out('l') ? TRUE : FALSE;
		if (want_late_only != state->late_only_set)
		{
			dsound_port_set_channel_late_only(channel_index, want_late_only);
			state->late_only_set = want_late_only;
		}
		return;
	}
	source[0] = location->position.x;
	source[1] = location->position.y;
	source[2] = location->position.z;
	heard_from[0] = listener->position.x;
	heard_from[1] = listener->position.y;
	heard_from[2] = listener->position.z;
	acoustic_smooth(&state->voice, &state->path,
		state->voice.started ? (float)((double)(now - state->smoothed_at) / 1e9) : 0.0f);
	state->smoothed_at = now;
	acoustic_levels(&state->voice, source, heard_from, 0, place, &direct, &direct_hf, &room);
	/* (unobstructed sounds right next to the listener - gunshots, hands,
	footsteps - follow the live source position instead of lagging behind the
	smoothed world-space arrival vector when turning quickly) */
	dx = source[0] - heard_from[0];
	dy = source[1] - heard_from[1];
	dz = source[2] - heard_from[2];
	if (state->path.open >= 0.99f && dx * dx + dy * dy + dz * dz < 0.6f * 0.6f)
	{
		place[0] = source[0];
		place[1] = source[1];
		place[2] = source[2];
	}
	/* (heard from in the listener's space, as the voice's position is
	given: sound_dsound_xbox.c, DSOUND_POINT3D's axes) */
	place_point.x = place[0];
	place_point.y = place[1];
	place_point.z = place[2];
	matrix4x3_inverse_transform_point(listener, &place_point, &relative);
	place[0] = relative.x;
	place[1] = relative.z;
	place[2] = relative.y;
	/* (its reflections' directions in the same space: turned as the place
	is, without its offset) */
	for (n = 0; n < state->reflection_count; n++)
	{
		struct acoustic_reflection const *reflection = &state->reflections[n];
		float *to = &reflections[n * 6];
		real_point3d tip;
		float size;

		tip.x = listener->position.x + reflection->arrival[0];
		tip.y = listener->position.y + reflection->arrival[1];
		tip.z = listener->position.z + reflection->arrival[2];
		matrix4x3_inverse_transform_point(listener, &tip, &relative);
		to[0] = relative.x;
		to[1] = relative.z;
		to[2] = relative.y;
		size = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
		if (size > 1e-6f)
		{
			to[0] /= size;
			to[1] /= size;
			to[2] /= size;
		}
		to[3] = reflection->delay;
		to[4] = reflection->gain[1];
		to[5] = reflection->gain[1] > 1e-6f ? reflection->gain[2] / reflection->gain[1] : 1.0f;
	}
	/* inhouse (survey #1): open space's far echoes in place of the tail */
	if (state->reflection_count > 0 && acoustic_inhouse &&
		((acoustic_game.traced || acoustic_game.opened) || acoustic_game_known_room(acoustic_game.listener_cluster)))
	{
		float gate = acoustic_game_open_gate(acoustic_game_known_room(acoustic_game.listener_cluster));

		for (n = 0; n < state->reflection_count && gate > 0.0f; n++)
			reflections[n * 6 + 4] = acoustic_room_open_echo(gate, reflections[n * 6 + 3], reflections[n * 6 + 4]);
	}
	if (state->reflection_count > 0 && acoustic_inhouse && !acoustic_game_left_out('g'))
	{
		float distance = sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
			(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
			(source[2] - heard_from[2]) * (source[2] - heard_from[2]));
		float floored = distance > ACOUSTIC_GAME_REFLECTION_FLOOR ? distance : ACOUSTIC_GAME_REFLECTION_FLOOR;
		float level = distance > acoustic_game.minimums[channel_index] ? distance : acoustic_game.minimums[channel_index];

		if (level > floored)
		{
			for (n = 0; n < state->reflection_count; n++)
			{
				float gain = reflections[n * 6 + 4] * level / floored;

				reflections[n * 6 + 4] = gain < 1.0f ? gain : 1.0f;
			}
		}
	}
	if (state->reflection_count > 0)
	{
		static float const edges[2][2] = { { 20.0f, 5000.0f }, { 5000.0f, 12000.0f } };
		float share[2];
		long trim[2];
		int part, k;

		for (part = 0; part < 2; part++)
		{
			float energy = 0.0f;

			for (k = 0; k < ACOUSTIC_GAME_LOUDNESS_POINTS; k++)
			{
				float frequency = edges[part][0] * powf(edges[part][1] / edges[part][0],
					(k + 0.5f) / ACOUSTIC_GAME_LOUDNESS_POINTS), w = 6.28318531f * frequency, re = 1.0f, im = 0.0f;

				for (n = 0; n < state->reflection_count; n++)
				{
					float g = reflections[n * 6 + 4] * (part ? reflections[n * 6 + 5] : 1.0f);

					re += g * cosf(w * reflections[n * 6 + 3]);
					im -= g * sinf(w * reflections[n * 6 + 3]);
				}
				energy += re * re + im * im;
			}
			share[part] = 1.0f / sqrtf(fmaxf(energy / ACOUSTIC_GAME_LOUDNESS_POINTS, 1.0f));
			trim[part] = (long)(2000.0f * log10f(share[part]));
		}
		for (n = 0; n < state->reflection_count; n++)
		{
			reflections[n * 6 + 4] *= share[0];
			reflections[n * 6 + 5] *= share[1] / share[0];
		}
		direct = direct + trim[0] < -10000 ? -10000 : direct + trim[0];
		direct_hf = direct_hf + trim[1] < -10000 ? -10000 : direct_hf + trim[1];
	}
	/* inhouse (survey #16): a gun's or a talker's sound by where it faces */
	if (acoustic_inhouse && !acoustic_game_left_out('x') &&
		acoustic_game.class_sounds[channel_index] == sound_index)
	{
		short sound_class = acoustic_game.classes[channel_index];
		int kind = sound_class == _sound_class_weapon_fire ? ACOUSTIC_DIRECTIVITY_WEAPON :
			sound_class == _sound_class_unit_dialog || sound_class == _sound_class_scripted_dialog_to_other ?
			ACOUSTIC_DIRECTIVITY_SPEECH : ACOUSTIC_DIRECTIVITY_NONE;

		if (kind != ACOUSTIC_DIRECTIVITY_NONE)
		{
			float forward[3], toward[3], low, high, metres;
			int axis, portal = state->path.first_portal;

			forward[0] = location->forward.i;
			forward[1] = location->forward.j;
			forward[2] = location->forward.k;
			for (axis = 0; axis < 3; axis++)
				toward[axis] = (state->path.open < 0.5f && portal >= 0 && portal < acoustic_game.scene.portal_count ?
					acoustic_game.scene.portals[portal].centre[axis] : heard_from[axis]) - source[axis];
			metres = 3.048f * sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
				(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
				(source[2] - heard_from[2]) * (source[2] - heard_from[2]));
			acoustic_directivity(kind, forward, toward, metres, &low, &high);
			direct = direct + (long)(100.0f * low) < -10000 ? -10000 : direct + (long)(100.0f * low);
			direct_hf = direct_hf + (long)(100.0f * high) < -10000 ? -10000 : direct_hf + (long)(100.0f * high);
			for (n = 0; n < state->reflection_count; n++)
			{
				acoustic_reflection_departure(source, heard_from, state->reflections[n].arrival,
					state->reflections[n].delay, toward);
				acoustic_directivity(kind, forward, toward, metres, &low, &high);
				reflections[n * 6 + 4] *= powf(10.0f, low / 20.0f);
				reflections[n * 6 + 5] *= powf(10.0f, (high - low) / 20.0f);
			}
		}
	}
	coupled_room = acoustic_game_known_room(state->coupled_cluster);
	if (coupled_room && coupled_room->decay[1] > 0.0f)
	{
		coupled[0] = ACOUSTIC_GAME_TAIL_LEVEL * sqrtf(fmaxf(state->voice.gain[1], 0.0f));
		coupled[1] = coupled_room->decay[1];
		coupled[2] = coupled_room->decay[2] / coupled_room->decay[1];
	}
	else
		coupled[0] = coupled[1] = coupled[2] = 0.0f;
	/* inhouse: the listener's own room's 16-line FDN tail (upgrade #5: wired
	with log-smoothed probe mean_free_path & heard_area) */
	coupled[3] = coupled[4] = coupled[5] = coupled[6] = coupled[9] = 0.0f;
	coupled[10] = coupled[11] = coupled[12] = coupled[13] = coupled[14] = coupled[15] = coupled[16] = 0.0f;
	if (acoustic_inhouse && !acoustic_game_left_out('l') &&
		(state->coupled_cluster == NONE || state->joined > 0.0f))
	{
		struct acoustic_room const *own = acoustic_game_known_room(acoustic_game.listener_cluster);
		boolean use_traced = acoustic_game.traced && !acoustic_game_left_out('t') &&
			acoustic_game.trace_decay[1] > 0.0f;
		boolean have_room = (use_traced && (acoustic_game.trace_area > 0.0f || (own && own->absorption_area > 0.0f))) ||
			(own && own->decay[1] > 0.0f && own->absorption_area > 0.0f);

		if (have_room)
		{
			static int tracing = -1;
			static short traced_cluster = NONE;

			if (use_traced)
			{
				float decay = acoustic_game.trace_decay[1];
				float ratio = acoustic_game.trace_decay[2] / decay;

				decay = decay < 0.1f ? 0.1f : decay > 20.0f ? 20.0f : decay;
				ratio = ratio < 0.1f ? 0.1f : ratio > 1.0f ? 1.0f : ratio;
				if (acoustic_game.trace_area > 0.0f)
					coupled[3] = acoustic_game.trace_area;
				else if (own && own->absorption_area > 0.0f)
				{
					float scale = own->decay[1] / decay;

					scale = scale < 0.25f ? 0.25f : scale > 4.0f ? 4.0f : scale;
					coupled[3] = own->absorption_area * scale;
				}
				coupled[4] = decay;
				coupled[5] = ratio;
				if (!acoustic_game_left_out('v'))
					coupled[9] = acoustic_game.trace_path > 0.0f ? acoustic_game.trace_path :
						(own ? own->mean_free_path : 0.0f);
			}
			else if (own)
			{
				float decays[ACOUSTIC_BANDS];
				float own_area = own->heard_area > 0.0f ? own->heard_area : own->absorption_area;

				memcpy(decays, own->decay, sizeof(decays));
				coupled[3] = own_area / acoustic_game_decay_held(own->volume, decays, ACOUSTIC_BANDS);
				coupled[4] = decays[1];
				coupled[5] = own->decay[2] / own->decay[1];
				if (!acoustic_game_left_out('v'))
					coupled[9] = own->mean_free_path;
			}
			acoustic_room_open_tail(acoustic_game_open_gate(own), &coupled[3], &coupled[4]);
			/* (clarity F2: a gun's or a talker's tail fed by what it radiates all round) */
			if (!acoustic_game_left_out('x') && !acoustic_game_left_out('T') &&
				acoustic_game.class_sounds[channel_index] == sound_index)
			{
				short sound_class = acoustic_game.classes[channel_index];
				int kind = sound_class == _sound_class_weapon_fire ? ACOUSTIC_DIRECTIVITY_WEAPON :
					sound_class == _sound_class_unit_dialog || sound_class == _sound_class_scripted_dialog_to_other ?
					ACOUSTIC_DIRECTIVITY_SPEECH : ACOUSTIC_DIRECTIVITY_NONE;
				float metres = 3.048f * sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
					(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
					(source[2] - heard_from[2]) * (source[2] - heard_from[2]));

				acoustic_directivity_power(kind, metres, &coupled[15], &coupled[16]);
			}
			/* (survey #4: a sound in another room, as much as reaches here) */
			if (state->coupled_cluster != NONE)
				coupled[3] /= state->joined;
			/* (survey #8: heard more from where it opens) */
			if (!acoustic_game_left_out('p'))
			{
				struct acoustic_room heard;
				float direction[3];
				real_vector3d world_dir, local_dir;

				if (own)
					heard = *own;
				else
					memset(&heard, 0, sizeof(heard));
				if (acoustic_game.traced || acoustic_game.opened)
				{
					heard.open = acoustic_game.trace_open;
					memcpy(heard.opening, acoustic_game.trace_opening, sizeof(heard.opening));
				}
				acoustic_room_tail_direction(&heard, direction);
				world_dir.i = direction[0];
				world_dir.j = direction[1];
				world_dir.k = direction[2];
				matrix4x3_inverse_transform_vector(listener, &world_dir, &local_dir);
				coupled[10] = local_dir.i;
				coupled[11] = local_dir.k;
				coupled[12] = local_dir.j;
			}
			coupled[6] = sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
				(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
				(source[2] - heard_from[2]) * (source[2] - heard_from[2]));
			if (tracing < 0)
				tracing = getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE") ? 1 : 0;
			if (tracing && own && traced_cluster != acoustic_game.listener_cluster)
			{
				traced_cluster = acoustic_game.listener_cluster;
				platform_log("acoustic room: cl %d volume %.0f m3 area %.1f m2 decay %.2f s mfp %.1f m open %.2f diffuse at 3 m %.1f dB",
					traced_cluster, own->volume, coupled[3], coupled[4], coupled[9], own->open,
					10.0 * log10(fmax(acoustic_room_diffuse_ratio(own, 3.0f), 1e-6)));
			}
		}
	}
	/* inhouse (survey #12): soft ground's low and high bands and its dip */
	coupled[13] = coupled[14] = 0.0f;
	if (acoustic_inhouse && state->grounded)
	{
		direct = direct + (long)(100.0f * state->ground.low) < -10000 ? -10000 :
			direct + (long)(100.0f * state->ground.low);
		direct_hf = direct_hf + (long)(100.0f * state->ground.high) < -10000 ? -10000 :
			direct_hf + (long)(100.0f * state->ground.high);
		coupled[13] = state->ground.dip_frequency;
		coupled[14] = state->ground.dip_depth;
	}
	/* inhouse (survey #21): air turbulence on far sounds */
	if (acoustic_inhouse && !acoustic_game_left_out('D'))
	{
		float low, high, straight = state->path.open < 1.0f ? state->path.open : 1.0f;
		float metres = 3.048f * sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
			(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
			(source[2] - heard_from[2]) * (source[2] - heard_from[2]));

		if (metres > ACOUSTIC_TURBULENCE_FROM && straight > 0.0f)
		{
			acoustic_turbulence(metres, acoustic_game.wind, (double)now / 1e9, (unsigned)channel_index * 2654435761u + 1u,
				&low, &high);
			direct = direct + (long)(100.0f * low * straight) < -10000 ? -10000 : direct + (long)(100.0f * low * straight);
			direct_hf = direct_hf + (long)(100.0f * high * straight) < -10000 ? -10000 :
				direct_hf + (long)(100.0f * high * straight);
		}
	}
	/* inhouse (survey #21): rain masking on far sounds */
	if (acoustic_game.rain_heard > 0.0f && acoustic_inhouse && !acoustic_game_left_out('G'))
	{
		float metres = 3.048f * sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
			(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
			(source[2] - heard_from[2]) * (source[2] - heard_from[2]));
		long mask = acoustic_rain_mask(metres, acoustic_game.rain_heard, acoustic_game_rain_level() / ACOUSTIC_GAME_RAIN_LEVEL);

		direct_hf = direct_hf - mask < -10000 ? -10000 : direct_hf - mask;
	}
	/* inhouse (survey #17): water between */
	if (acoustic_inhouse && !acoustic_game_left_out('A') &&
		(acoustic_game.listener_underwater || state->underwater))
	{
		float low, high, room_db, reflection, reflection_high;

		acoustic_underwater(acoustic_game.listener_underwater, state->underwater, &low, &high, &room_db, &reflection,
			&reflection_high);
		direct = direct + (long)(100.0f * low) < -10000 ? -10000 : direct + (long)(100.0f * low);
		direct_hf = direct_hf + (long)(100.0f * high) < -10000 ? -10000 : direct_hf + (long)(100.0f * high);
		room = room + (long)(100.0f * room_db) < -10000 ? -10000 : room + (long)(100.0f * room_db);
		for (n = 0; n < state->reflection_count; n++)
		{
			reflections[n * 6 + 4] *= powf(10.0f, reflection / 20.0f);
			reflections[n * 6 + 5] *= powf(10.0f, reflection_high / 20.0f);
		}
	}
	/* inhouse: a vehicle's engine as a body in the room */
	coupled[7] = 0.0f;
	if (acoustic_inhouse && !acoustic_game_left_out('e') &&
		acoustic_game.class_sounds[channel_index] == sound_index &&
		acoustic_game.classes[channel_index] == _sound_class_vehicle_engine)
	{
		coupled[7] = ACOUSTIC_GAME_ENGINE_WIDTH;
		room = room + ACOUSTIC_GAME_ENGINE_ROOM_LIFT > 0 ? 0 : room + ACOUSTIC_GAME_ENGINE_ROOM_LIFT;
	}
	/* inhouse: distant walls' echoes come late (acoustic_echo_range) */
	coupled[8] = acoustic_inhouse ? ACOUSTIC_ECHO_SECONDS : 0.0f;
	dsound_port_set_channel_acoustic(channel_index, TRUE, place, direct, direct_hf, room, state->reflection_count,
		reflections, coupled);
	/* upgrade #5: cleanly bypass the legacy 2001 Xbox I3DL2 reverberator in
	inhouse mode (even under open sky where late_area == 0) */
	want_late_only = acoustic_inhouse && !acoustic_game_left_out('l') ? TRUE : FALSE;
	dsound_port_set_channel_late_only(channel_index, want_late_only);
	state->late_only_set = want_late_only;
	state->on = TRUE;
}

/* a 3D channel's sound, placed in the world (location NULL: about the
listener, a first-person sound, which is heard as it was), each update
(sound_manager.c, update_channels): stages ray-tracing work for the async
worker and applies the latest completed result without blocking the game
thread (paced mode flushes synchronously in acoustic_game_frame_end) */
void acoustic_game_channel(
	short channel_index,
	long sound_index,
	struct sound_location const *location,
	real_matrix4x3 const *listener)
{
	struct acoustic_game_channel *state;
	unsigned long long now;
	short source_cluster;
	float source[3], heard_from[3];
	boolean doors_changed = FALSE, need_trace;

	if (channel_index < 0 || channel_index >= ACOUSTIC_GAME_CHANNELS)
		return;
	state = &acoustic_game.channels[channel_index];
	/* S6: near sounds with the setting (whether or not there is a scene) */
	{
		static int near_field = -1;
		int enhanced = acoustic_game_enhanced() && !acoustic_game_left_out('n') ? 1 : 0;

		if (enhanced != near_field)
		{
			dsound_port_set_near_field(enhanced);
			near_field = enhanced;
			platform_log("audio.propagation: near field %s", enhanced ? "on" : "off");
		}
	}
	/* inhouse (survey #15): height heard sharper */
	{
		static int elevation_cues = -1;
		int sharper = acoustic_game_enhanced() && acoustic_inhouse &&
			!acoustic_game_left_out('u') ? 1 : 0;

		if (sharper != elevation_cues)
		{
			dsound_sdl_set_elevation_cues(sharper);
			elevation_cues = sharper;
			platform_log("audio.propagation: elevation cues %s", sharper ? "on" : "off");
		}
	}
	/* enhanced and inhouse (clarity F1): the HRTF equalised to its diffuse field */
	{
		static int diffuse_eq = -1;
		int equalised = acoustic_game_enhanced() && !acoustic_game_left_out('Q') ? 1 : 0;

		if (equalised != diffuse_eq)
		{
			dsound_sdl_set_diffuse_eq(equalised);
			diffuse_eq = equalised;
			platform_log("audio.propagation: HRTF diffuse-field equalised %s", equalised ? "on" : "off");
		}
	}
	/* inhouse (survey #11): far sounds heard late */
	{
		static int arrival_delay = -1;
		int late = acoustic_game_enhanced() && acoustic_inhouse &&
			!acoustic_game_left_out('y') ? 1 : 0;

		if (late != arrival_delay)
		{
			dsound_sdl_set_arrival_delay(late);
			arrival_delay = late;
			platform_log("audio.propagation: arrival delay %s", late ? "on" : "off");
		}
	}
	if (!acoustic_game_enhanced() || !location || !listener || !acoustic_game_scene())
	{
		acoustic_game_off(state, channel_index);
		if (!acoustic_game_enhanced() || !acoustic_game.built)
			acoustic_game_rain_off();
		/* (the room as the game's again, the setting turned off) */
		if (acoustic_game.shaped && !acoustic_game_enhanced())
		{
			dsound_port_set_room_shape(NULL);
			acoustic_game.shaped = FALSE;
			acoustic_game.shaped_cluster = NONE;
		}
		return;
	}
	now = acoustic_game_now();
	source[0] = location->position.x;
	source[1] = location->position.y;
	source[2] = location->position.z;
	heard_from[0] = listener->position.x;
	heard_from[1] = listener->position.y;
	heard_from[2] = listener->position.z;
	/* (once per sound manager update: pull completed async results, poll doors,
	collect dynamic OBBs, update weather & listener room trace) */
	if (!acoustic_ray_staging.active)
	{
		int c, n_clusters;

		acoustic_game.doors_checked_at = now;
		acoustic_game_ray_pull();
		acoustic_game_doors_poll();
		acoustic_ray_staging.input.obb_count = acoustic_game_collect_obbs(&listener->position,
			acoustic_ray_staging.input.obbs, ACOUSTIC_DYNAMIC_OBBS);
		if (!acoustic_game.listener_found || memcmp(&acoustic_game.listener_position, &listener->position,
			sizeof(real_point3d)))
		{
			acoustic_game.listener_position = listener->position;
			acoustic_game.listener_cluster = acoustic_game_cluster(&listener->position);
			acoustic_game.listener_found = TRUE;
			acoustic_game.listener_underwater = acoustic_inhouse &&
				acoustic_game_underwater(NULL, &listener->position);
		}
		acoustic_game_wind(&listener->position);
		acoustic_game_rain(&listener->position);
		if (!acoustic_game_left_out('s'))
		{
			boolean traced = FALSE;

			if (acoustic_inhouse && !acoustic_game_left_out('t'))
			{
				acoustic_game_trace_room(heard_from, now);
				traced = acoustic_game_shape_traced();
			}
			if (!traced)
				acoustic_game_shape_room(heard_from);
		}
		/* (populate frame staging header for the async ray worker) */
		acoustic_ray_staging.active = TRUE;
		acoustic_ray_staging.input.job_count = 0;
		acoustic_ray_staging.apply_count = 0;
		acoustic_ray_staging.input.now = now;
		memcpy(acoustic_ray_staging.input.listener, heard_from, sizeof(heard_from));
		acoustic_ray_staging.input.listener_cluster = acoustic_game.listener_cluster;
		acoustic_ray_staging.input.inhouse = acoustic_inhouse;
		acoustic_ray_staging.input.left_out_r = acoustic_game_left_out('r');
		acoustic_ray_staging.input.left_out_w = acoustic_game_left_out('w');
		acoustic_ray_staging.input.left_out_z = acoustic_game_left_out('z');
		acoustic_ray_staging.input.left_out_c = acoustic_game_left_out('c');
		acoustic_ray_staging.input.left_out_j = acoustic_game_left_out('j');
		acoustic_ray_staging.input.portal_count = acoustic_game.scene.portal_count < ACOUSTIC_GAME_MAXIMUM_PORTALS ?
			acoustic_game.scene.portal_count : ACOUSTIC_GAME_MAXIMUM_PORTALS;
		acoustic_ray_staging.input.doors_gen = acoustic_game.doors_changed;
		if (acoustic_ray_staging.input.portal_count > 0)
		{
			memcpy(acoustic_ray_staging.input.portal_open, acoustic_ray_staging.main_portal_open,
				(size_t)acoustic_ray_staging.input.portal_count);
			memcpy(acoustic_ray_staging.input.portal_covered, acoustic_ray_staging.main_portal_covered,
				(size_t)acoustic_ray_staging.input.portal_count * sizeof(float));
		}
		n_clusters = acoustic_game.room_count < MAXIMUM_CLUSTERS_PER_STRUCTURE ?
			acoustic_game.room_count : MAXIMUM_CLUSTERS_PER_STRUCTURE;
		acoustic_ray_staging.input.cluster_area_count = n_clusters;
		for (c = 0; c < n_clusters; c++)
			acoustic_ray_staging.input.cluster_areas[c] = acoustic_game_room_area(c, NULL);
	}
	else if (!acoustic_game.listener_found || memcmp(&acoustic_game.listener_position, &listener->position,
		sizeof(real_point3d)))
	{
		acoustic_game.listener_position = listener->position;
		acoustic_game.listener_cluster = acoustic_game_cluster(&listener->position);
		acoustic_game.listener_found = TRUE;
		acoustic_game.listener_underwater = acoustic_inhouse &&
			acoustic_game_underwater(NULL, &listener->position);
		memcpy(acoustic_ray_staging.input.listener, heard_from, sizeof(heard_from));
		acoustic_ray_staging.input.listener_cluster = acoustic_game.listener_cluster;
	}
	if (state->sound_index != sound_index)
	{
		boolean prev_late = state->late_only_set;
		unsigned long long prev_pulled = state->pulled_seq;

		memset(state, 0, sizeof(*state));
		state->sound_index = sound_index;
		state->doors_seen = acoustic_game.doors_changed;
		state->late_only_set = prev_late;
		state->pulled_seq = prev_pulled;
		state->needs_trace = TRUE;
	}
	/* (each voice worked out again at once when a door has moved since its last) */
	doors_changed = state->doors_seen != acoustic_game.doors_changed;
	state->doors_seen = acoustic_game.doors_changed;
	if (doors_changed)
		state->needs_trace = TRUE;
	/* inhouse (survey #22; leave-out E): a sound that has not moved, heard by
	a listener who has not either, with no door moved and no dynamic OBB near,
	keeps its path */
	if (acoustic_inhouse && !acoustic_game_left_out('E') && state->has_result &&
		!state->needs_trace && acoustic_ray_staging.input.obb_count == 0 &&
		state->kept < ACOUSTIC_GAME_KEEP_MOST &&
		now - state->computed_at >= (unsigned long long)(ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f) &&
		fabsf(source[0] - state->kept_source[0]) + fabsf(source[1] - state->kept_source[1]) +
		fabsf(source[2] - state->kept_source[2]) < ACOUSTIC_GAME_KEEP_MOVED &&
		fabsf(heard_from[0] - state->kept_listener[0]) + fabsf(heard_from[1] - state->kept_listener[1]) +
		fabsf(heard_from[2] - state->kept_listener[2]) < ACOUSTIC_GAME_KEEP_MOVED)
	{
		state->kept++;
		state->computed_at = now;
		acoustic_game.kept_count++;
	}
	need_trace = !state->has_result || state->needs_trace ||
		now - state->computed_at >= (unsigned long long)(ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f);
	if (need_trace && acoustic_ray_staging.input.job_count < ACOUSTIC_GAME_CHANNELS)
	{
		struct acoustic_ray_job *job = &acoustic_ray_staging.input.jobs[acoustic_ray_staging.input.job_count++];
		struct acoustic_room const *sroom = NULL;
		float minimum = acoustic_game.minimums[channel_index] > 0.0f ? acoustic_game.minimums[channel_index] : 1.0f;
		float apart = sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
			(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
			(source[2] - heard_from[2]) * (source[2] - heard_from[2]));

		memcpy(state->kept_source, source, sizeof(state->kept_source));
		memcpy(state->kept_listener, heard_from, sizeof(state->kept_listener));
		state->kept = 0;
		source_cluster = location->game_location.cluster_index;
		if (source_cluster == NONE)
			source_cluster = acoustic_game_cluster(&location->position);
		state->underwater = acoustic_inhouse && !acoustic_game_left_out('A') &&
			acoustic_game_underwater(&location->game_location, &location->position);
		if (source_cluster != NONE && source_cluster != acoustic_game.listener_cluster)
			sroom = acoustic_game_room(source_cluster, source);
		job->channel_index = channel_index;
		job->source_cluster = source_cluster;
		job->sound_index = sound_index;
		memcpy(job->source, source, sizeof(job->source));
		job->radius = acoustic_game_source_radius(channel_index, sound_index);
		job->lod = acoustic_inhouse && !acoustic_game_left_out('H') && apart > ACOUSTIC_GAME_LOD_FAR * minimum;
		job->has_source_room = sroom != NULL ? TRUE : FALSE;
		if (sroom)
			job->source_room = *sroom;
		state->trace_scheduled = TRUE;
		state->needs_trace = TRUE;
	}
	if (acoustic_game_paced())
	{
		/* (paced mode / demos / tests: defer DirectSound apply to
		acoustic_game_frame_end after the worker completes synchronously) */
		if (acoustic_ray_staging.apply_count < ACOUSTIC_GAME_CHANNELS)
		{
			struct acoustic_apply_entry *app = &acoustic_ray_staging.applies[acoustic_ray_staging.apply_count++];

			app->channel_index = channel_index;
			app->sound_index = sound_index;
			app->location = *location;
			app->listener = *listener;
			app->now = now;
		}
		acoustic_ray_staging.active = TRUE;
	}
	else
	{
		acoustic_game_apply_channel(channel_index, sound_index, location, listener, now);
	}
}

/* called once per sound_manager update_channels() pass after all
acoustic_game_channel() calls finish: submits the staged frame to the async
ray worker (non-blocking in real-time play; synchronous wait + apply in paced
mode for 100% deterministic demos & tests) */
void acoustic_game_frame_end(void)
{
	boolean paced;

	if (!acoustic_game.built || !acoustic_ray_staging.active)
		return;
	paced = acoustic_game_paced();
	if (acoustic_ray_staging.input.job_count > 0 || acoustic_ray_staging.doors_dirty)
	{
		unsigned long long seq = ++acoustic_ray_staging.next_seq;

		acoustic_ray_staging.input.seq = seq;
		if (acoustic_ray_worker.running)
		{
			pthread_mutex_lock(&acoustic_ray_worker.lock);
			acoustic_ray_worker.pending = acoustic_ray_staging.input;
			acoustic_ray_worker.pending_valid = TRUE;
			acoustic_ray_worker.pending_seq = seq;
			pthread_cond_signal(&acoustic_ray_worker.cond);
			if (paced)
			{
				while (acoustic_ray_worker.completed_seq < seq && !acoustic_ray_worker.stop)
					pthread_cond_wait(&acoustic_ray_worker.done_cond, &acoustic_ray_worker.lock);
			}
			pthread_mutex_unlock(&acoustic_ray_worker.lock);
		}
		else
		{
			acoustic_game_ray_run_pass(&acoustic_ray_staging.input);
		}
	}
	if (paced)
	{
		int i;

		acoustic_game_ray_pull();
		for (i = 0; i < acoustic_ray_staging.apply_count; i++)
		{
			struct acoustic_apply_entry const *app = &acoustic_ray_staging.applies[i];

			acoustic_game_apply_channel(app->channel_index, app->sound_index, &app->location, &app->listener, app->now);
		}
	}
	acoustic_ray_staging.active = FALSE;
	acoustic_ray_staging.doors_dirty = FALSE;
	acoustic_ray_staging.input.job_count = 0;
	acoustic_ray_staging.apply_count = 0;
}

/* inhouse: whether audio.propagation is "inhouse" (not "xbox" or
"enhanced"): the sounds it places that the Xbox played in the head
(sound_manager.c, sound_stereo_placed; game_sound.c) */
boolean acoustic_game_inhouse(void)
{
	return acoustic_game_enhanced() && acoustic_inhouse ? TRUE : FALSE;
}

/* inhouse (the user's idea, 2026-11-21): how much farther than its own
maximum distance a sound is started and kept, audio.inhouse_sound_reach
(1 to 4; 1, the Xbox's reach, until the user's listening says otherwise).
Past its maximum distance a sound goes on fading as it did inside it
(DirectSound's inverse distance, dsound_sdl.c distance_attenuation, the
game giving no maximum), with the air's absorption, occlusion and
reflections as any other: far gunfire dull rather than gone. The loud
ones take all of it (impacts, detonations, weapon fire, vehicles), voices
half (shouts carry), the rest none (footsteps, weapons' handling, devices,
ambience, music, scripted). The channels go to the nearer and more
important sounds first, as they did (sound_manager.c) */
real acoustic_game_sound_reach(short sound_class)
{
	static unsigned long read_at;
	static float reach = 1.0f;
	static int read;

	if (!read || read_at != config_changes())
	{
		double value = config_real("audio.inhouse_sound_reach");

		reach = value > 4.0 ? 4.0f : value > 1.0 ? (float)value : 1.0f;
		read_at = config_changes();
		read = 1;
	}
	if (reach <= 1.0f || !acoustic_game_inhouse())
		return 1.0f;
	switch (sound_class)
	{
	case 0: /* projectile impact */
	case 1: /* projectile detonation */
	case 4: /* weapon fire */
	case 22: /* vehicle collision */
	case 23: /* vehicle engine */
		return reach;
	case 19: /* unit dialog */
		return 1.0f + (reach - 1.0f) * 0.5f;
	default:
		return 1.0f;
	}
}

/* a channel's sound started (sound_manager.c): its class kept for its path
(the vehicles' engines, inhouse), and with HALO_ACOUSTIC_TRACE logged */
void acoustic_game_voice_started(short channel_index, long sound_index, char const *name, short sound_class,
	short encoding, short spatialization_mode, unsigned long channel_type_flags, float minimum_distance)
{
	static int tracing = -1;

	if (channel_index >= 0 && channel_index < ACOUSTIC_GAME_CHANNELS)
	{
		acoustic_game.class_sounds[channel_index] = sound_index;
		acoustic_game.classes[channel_index] = sound_class;
		acoustic_game.minimums[channel_index] = minimum_distance;
	}
	if (tracing < 0)
		tracing = getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE") ? 1 : 0;
	if (!tracing)
		return;
	platform_log("acoustic voice: t %.3f ch %d sound %ld class %d encoding %d spatialization %d flags 0x%lx %s",
		(double)acoustic_game_now() / 1e9, channel_index, sound_index, sound_class, encoding, spatialization_mode,
		channel_type_flags, name ? name : "?");
}

/* the map unloaded: the scene let go (the voices are stopped with it) */
void acoustic_game_dispose(void)
{
	if (acoustic_game.cost_counts[0])
	{
		acoustic_game_log_costs();
		memset(acoustic_game.costs, 0, sizeof(acoustic_game.costs));
		memset(acoustic_game.cost_counts, 0, sizeof(acoustic_game.cost_counts));
		acoustic_game.kept_count = 0;
		acoustic_game.lod_count = 0;
		acoustic_game.probe_heard = 0;
	}
	acoustic_game_rain_off();
	acoustic_game_dispose_scene();
	memset(acoustic_game.channels, 0, sizeof(acoustic_game.channels));
}
