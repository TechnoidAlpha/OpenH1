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

debug.audio_propagation_key: F8 switches audio.propagation for the run
(sdl_platform.c), for listening tests.
*/

#include "cseries.h"
#include "real_math.h"
#include "game/game_globals.h"
#include "objects/objects.h"
#include "scenario/scenario.h"
#include "sound/game_sound.h"
#include "sound/sound_classes.h"
#include "structures/structures.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"

#include "world_scene.h"
#include "../src/acoustic.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* (the C library's allocator, which the scene's thread may call, not the
game's debug one, cseries.h's) */
#undef malloc
#undef free
#undef realloc

/* port/linux/src/port_config.c */
const char *config_string(const char *name);
unsigned long config_changes(void);
/* port/linux/src (halo.log) */
void platform_log(const char *format, ...);
/* source/main/console.c */
void console_printf(boolean clear, const char *format, ...);
/* SDL's clock */
unsigned long long SDL_GetTicksNS(void);
/* port/linux/game/frames_clock.c */
int frames_clock(unsigned long *milliseconds);
/* port/linux/game/door_portals.c */
boolean door_portals_portal_shut(short portal_index);
/* source/sound/sound_dsound_xbox.c: a voice's path (on FALSE: the Xbox's
again); place in the voice's own space (the listener's, DirectSound's axes),
levels in millibels added to the voice's own */
void dsound_port_set_channel_acoustic(short virtual_channel_index, boolean on, float const *place,
	long direct, long direct_hf, long room, long reflection_count, float const *reflections, float const *coupled);
/* (S5) the listener's room shaped by the level's (NULL: the game's) */
void dsound_port_set_room_shape(float const *shape);
/* (S6) sounds within a meter heard near */
void dsound_port_set_near_field(boolean on);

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
	unsigned long long copied_ns, built_ns;
	int done; /* (__atomic) */
};

typedef char acoustic_game_cluster_portal_size[sizeof(struct acoustic_game_cluster_portal) == 0x40 ? 1 : -1];
/* (the host takes the scene's triangles and portals as they are) */
typedef char acoustic_game_triangle_size[sizeof(struct acoustic_triangle) == 52 ? 1 : -1];
typedef char acoustic_game_portal_size[sizeof(struct acoustic_portal) == 48 ? 1 : -1];

struct acoustic_game_channel
{
	boolean on; /* its voice told (and so to be told when it stops) */
	long sound_index;
	unsigned long long computed_at, smoothed_at;
	struct acoustic_path path;
	struct acoustic_voice voice;
	/* its early reflections (S4), worked out with its path: world space */
	int reflection_count;
	struct acoustic_reflection reflections[ACOUSTIC_REFLECTIONS];
	/* (S5) its room when it is not the listener's and heard through doorways */
	short coupled_cluster;
	/* the doors' count of changes it was last worked out with */
	unsigned long doors_seen;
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

static boolean acoustic_game_enhanced(void)
{
	if (!acoustic_game.read || acoustic_game.read_at != config_changes())
	{
		char const *value = config_string("audio.propagation");
		boolean inhouse = value && !strcmp(value, "inhouse");
		boolean enhanced = inhouse || (value && !strcmp(value, "enhanced"));

		/* (switched while playing, F8: said on the screen) */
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
					acoustic_game.channels[n].computed_at = 0;
			}
		}
		acoustic_inhouse = inhouse ? 1 : 0;
		acoustic_game.read = TRUE;
		acoustic_game.read_at = config_changes();
		acoustic_game.enhanced = enhanced;
	}
	return acoustic_game.enhanced;
}

/* ---------- the scene */

/* a collision material's kind as acoustic.c's (the stone's, by default:
dirt, sand, snow, ice, rubber, plastic) */
static int acoustic_game_material(struct structure_bsp *structure, short material_index)
{
	short type;

	if (material_index < 0 || material_index >= structure->collision_materials.count)
		return ACOUSTIC_STONE;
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
	if (!keep)
		acoustic_scene_dispose(&build->scene);
	free(build);
	acoustic_game.build = NULL;
}

static void acoustic_game_room_end(boolean keep);
static void acoustic_game_trace_end(boolean keep);

static void acoustic_game_rooms_free(void)
{
	acoustic_game_room_end(FALSE);
	acoustic_game_trace_end(FALSE);
	acoustic_game.trace_started = FALSE;
	acoustic_game.traced = FALSE;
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
			return TRUE;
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
		acoustic_game.walls_found = FALSE;
		acoustic_game_rooms_free();
		acoustic_game.room_count = acoustic_game.scene.cluster_count;
		acoustic_game.rooms = calloc(acoustic_game.room_count ? acoustic_game.room_count : 1, sizeof(struct acoustic_room));
		acoustic_game.room_known = calloc(acoustic_game.room_count ? acoustic_game.room_count : 1, 1);
		acoustic_game.listener_found = FALSE;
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
			build->triangles.materials ? build->triangles.materials[n] : -1);
	}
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

/* the portals the doors shut this frame closed (door_portals.c): whether
any changed */
static boolean acoustic_game_doors(void)
{
	boolean changed = FALSE;
	int n;

	/* (portals added in order, one each cluster portal: the same index) */
	if (acoustic_game.scene.portal_count != MIN(((struct structure_bsp *)acoustic_game.structure)->cluster_portals.count,
		ACOUSTIC_GAME_MAXIMUM_PORTALS))
		return FALSE;
	for (n = 0; n < acoustic_game.scene.portal_count; n++)
	{
		int open = !door_portals_portal_shut((short)n);

		if (acoustic_game.scene.portals[n].open != open)
		{
			acoustic_game.scene.portals[n].open = open;
			changed = TRUE;
		}
	}
	if (changed)
		acoustic_game.doors_changed++;
	return changed;
}

static short acoustic_game_cluster(real_point3d const *point)
{
	struct location location;

	scenario_location_from_point(&location, point);
	return location.cluster_index;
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

/* the cluster's room: NULL while unknown (worked out from point on its own
thread, one at a time, the first time it is asked for) */
static struct acoustic_room const *acoustic_game_room(short cluster, float const *point)
{
	struct acoustic_game_room_job *job = acoustic_game.room_job;

	if (cluster < 0 || cluster >= acoustic_game.room_count || !acoustic_game.rooms)
		return NULL;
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
		float shape[4];

		shape[0] = room->decay[1];
		shape[1] = room->decay[2];
		shape[2] = room->decay[0];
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
		int band;

		for (band = 0; band < ACOUSTIC_BANDS; band++)
		{
			float decay = job->room.decay[band];

			decay = decay < 0.05f ? 0.05f : decay > 20.0f ? 20.0f : decay;
			acoustic_game.trace_decay[band] = acoustic_game.traced ?
				expf((1.0f - ACOUSTIC_GAME_TRACE_WEIGHT) * logf(acoustic_game.trace_decay[band]) +
					ACOUSTIC_GAME_TRACE_WEIGHT * logf(decay)) : decay;
		}
		acoustic_game.traced = TRUE;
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

			platform_log("audio.propagation: room trace: cl %d T30 %.2f %.2f %.2f EDT %.2f %.2f %.2f C50 %.1f %.1f %.1f "
				"open %.2f mfp %.1f smoothed %.2f %.2f %.2f | s5 %.2f %.2f %.2f | %.2f ms",
				cluster, job->room.decay[0], job->room.decay[1], job->room.decay[2], job->room.edt[0],
				job->room.edt[1], job->room.edt[2], job->room.c50[0], job->room.c50[1], job->room.c50[2],
				job->room.open, job->room.mean_free_path, acoustic_game.trace_decay[0], acoustic_game.trace_decay[1],
				acoustic_game.trace_decay[2], s5 ? s5->decay[0] : 0.0f, s5 ? s5->decay[1] : 0.0f,
				s5 ? s5->decay[2] : 0.0f,
				(double)job->took_ns / 1e6);
		}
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
(inhouse: 20 C and 50% everywhere) */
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
}

/* ---------- each channel */

static void acoustic_game_off(struct acoustic_game_channel *state, short channel_index)
{
	if (state->on)
		dsound_port_set_channel_acoustic(channel_index, FALSE, NULL, 0, 0, 0, 0, NULL, NULL);
	state->on = FALSE;
	state->sound_index = NONE;
}

/* a 3D channel's sound, placed in the world (location NULL: about the
listener, a first-person sound, which is heard as it was), each update
(sound_manager.c, update_channels): its path to the listener (listener: the
listener's matrix, its world space) */
void acoustic_game_channel(
	short channel_index,
	long sound_index,
	struct sound_location const *location,
	real_matrix4x3 const *listener)
{
	struct acoustic_game_channel *state;
	unsigned long long now;
	short source_cluster;
	float source[3], heard_from[3], place[3];
	long direct, direct_hf, room;
	real_point3d place_point, relative;
	boolean doors_changed = FALSE;
	float reflections[ACOUSTIC_REFLECTIONS * 6], coupled[9];
	struct acoustic_room const *coupled_room;
	int n;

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
	if (!acoustic_game_enhanced() || !location || !listener || !acoustic_game_scene())
	{
		acoustic_game_off(state, channel_index);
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
	/* (the doors looked at once an update of the sound manager's) */
	if (acoustic_game.doors_checked_at != now)
	{
		acoustic_game.doors_checked_at = now;
		acoustic_game_doors();
	}
	if (!acoustic_game.listener_found || memcmp(&acoustic_game.listener_position, &listener->position,
		sizeof(real_point3d)))
	{
		acoustic_game.listener_position = listener->position;
		acoustic_game.listener_cluster = acoustic_game_cluster(&listener->position);
		acoustic_game.listener_found = TRUE;
	}
	source[0] = location->position.x;
	source[1] = location->position.y;
	source[2] = location->position.z;
	heard_from[0] = listener->position.x;
	heard_from[1] = listener->position.y;
	heard_from[2] = listener->position.z;
	if (state->sound_index != sound_index)
	{
		memset(state, 0, sizeof(*state));
		state->sound_index = sound_index;
		state->doors_seen = acoustic_game.doors_changed;
	}
	/* (each voice worked out again at once when a door has moved since its
	last: not only the first one asked after it) */
	doors_changed = state->doors_seen != acoustic_game.doors_changed;
	state->doors_seen = acoustic_game.doors_changed;
	/* its path again: a new sound, each in turn about fifteen times a
	second (the channels spread over the updates), or a door moved */
	if (!state->voice.started || doors_changed ||
		now - state->computed_at >= (unsigned long long)(ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f))
	{
		source_cluster = location->game_location.cluster_index;
		if (source_cluster == NONE)
			source_cluster = acoustic_game_cluster(&location->position);
		unsigned long long started = SDL_GetTicksNS(), reflected;

		acoustic_propagate_clusters(&acoustic_game.scene, source, source_cluster,
			acoustic_game_source_radius(channel_index, sound_index),
			heard_from, acoustic_game.listener_cluster, &state->path);
		reflected = SDL_GetTicksNS();
		acoustic_game.costs[0] += reflected - started;
		acoustic_game.cost_counts[0]++;
		if (!acoustic_game.walls_found || (memcmp(acoustic_game.walls.listener, heard_from, sizeof(heard_from)) &&
			now - acoustic_game.walls_at >= (unsigned long long)(ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f)))
		{
			acoustic_listener_walls(&acoustic_game.scene, heard_from, &acoustic_game.walls);
			acoustic_game.walls_found = TRUE;
			acoustic_game.walls_at = now;
		}
		state->reflection_count = acoustic_early_reflections_from(&acoustic_game.scene, &acoustic_game.walls, source,
			state->reflections, ACOUSTIC_REFLECTIONS);
		if (acoustic_game_left_out('r'))
			state->reflection_count = 0;
		/* (inhouse) the way round's reflected share, from the sound's own
		room once it is known: one more reflection, from the doorway */
		if (acoustic_inhouse && state->path.portals_crossed == 1 && !acoustic_game_left_out('w'))
		{
			struct acoustic_reflection tap;

			if (acoustic_reflected_around(&acoustic_game.scene, source, heard_from,
				acoustic_game_room(source_cluster, source), &state->path, &tap))
			{
				acoustic_reflection_add(state->reflections, &state->reflection_count, ACOUSTIC_REFLECTIONS, &tap);
			}
		}
		started = SDL_GetTicksNS();
		acoustic_game.costs[1] += started - reflected;
		acoustic_game.cost_counts[1]++;
		/* S5: the listener's room, and the sound's own when it is in
		another, heard through the doorways */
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
		state->coupled_cluster = NONE;
		if (!acoustic_game_left_out('c') && source_cluster != NONE && source_cluster != acoustic_game.listener_cluster &&
			state->path.portals_crossed > 0 && acoustic_game_room(source_cluster, source))
		{
			state->coupled_cluster = source_cluster;
		}
		acoustic_game.costs[2] += SDL_GetTicksNS() - started;
		if (++acoustic_game.cost_counts[2] % 2000 == 0)
			acoustic_game_log_costs();
		acoustic_game_trace(channel_index, sound_index, source, source_cluster, heard_from, &state->path, now);
		/* (the next a little sooner or later by channel, so they spread) */
		state->computed_at = state->voice.started ? now :
			now - (unsigned long long)((channel_index % 4) * (ACOUSTIC_GAME_UPDATE_SECONDS * 1e9f) / 4.0f);
	}
	acoustic_smooth(&state->voice, &state->path,
		state->voice.started ? (float)((double)(now - state->smoothed_at) / 1e9) : 0.0f);
	state->smoothed_at = now;
	acoustic_levels(&state->voice, source, heard_from, 0, place, &direct, &direct_hf, &room);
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
	/* S4's reflections share the voice's early sound, they do not add to it:
	an open voice's direct sound and its first reflections together carry
	the energy the Xbox's direct sound carries alone (the ear sums the first
	80 ms or so into one loudness), direct and reflections lowered by the
	same share. The sum is the response's own, |1 + sum g e^(-i w delay)|^2,
	averaged per octave (equal energy an octave) over the mixer's two bands,
	20 Hz to its 5 kHz HF reference for the direct level and 5-12 kHz for its
	high one: a reflection a few milliseconds late adds in phase at low
	frequencies, so its energy alone undercounts it. Added on top, the
	reflections made "enhanced" 2.1 dB louder than "xbox" on a10 and
	clipped it (108 samples against 12); the room's late send is left as
	it was */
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
	coupled_room = state->coupled_cluster != NONE && state->coupled_cluster < acoustic_game.room_count &&
		acoustic_game.room_known[state->coupled_cluster] ? &acoustic_game.rooms[state->coupled_cluster] : NULL;
	if (coupled_room && coupled_room->decay[1] > 0.0f)
	{
		/* (its tail as loud as the way through the doorways lets it,
		ACOUSTIC_GAME_TAIL_LEVEL of the voice's direct sound at most) */
		coupled[0] = ACOUSTIC_GAME_TAIL_LEVEL * sqrtf(fmaxf(state->voice.gain[1], 0.0f));
		coupled[1] = coupled_room->decay[1];
		coupled[2] = coupled_room->decay[2] / coupled_room->decay[1];
	}
	else
		coupled[0] = coupled[1] = coupled[2] = 0.0f;
	/* inhouse: the listener's own room rings with every sound in it, at the
	level its size and walls give (the diffuse field: the mixer sets the
	share from the voice's distance, acoustic_room_diffuse_ratio's); a
	sound in another room rings there (the coupled tail) */
	coupled[3] = coupled[4] = coupled[5] = coupled[6] = 0.0f;
	if (acoustic_inhouse && !acoustic_game_left_out('l') &&
		state->coupled_cluster == NONE && acoustic_game.listener_cluster != NONE &&
		acoustic_game.listener_cluster < acoustic_game.room_count &&
		acoustic_game.room_known[acoustic_game.listener_cluster])
	{
		struct acoustic_room const *own = &acoustic_game.rooms[acoustic_game.listener_cluster];

		if (own->decay[1] > 0.0f && own->absorption_area > 0.0f)
		{
			static int tracing = -1;
			static short traced_cluster = NONE;

			coupled[3] = own->absorption_area;
			coupled[4] = own->decay[1];
			coupled[5] = own->decay[2] / own->decay[1];
			/* (its distance, world units: the setter's headroom share) */
			coupled[6] = sqrtf((source[0] - heard_from[0]) * (source[0] - heard_from[0]) +
				(source[1] - heard_from[1]) * (source[1] - heard_from[1]) +
				(source[2] - heard_from[2]) * (source[2] - heard_from[2]));
			if (tracing < 0)
				tracing = getenv("HALO_ACOUSTIC_TRACE") && *getenv("HALO_ACOUSTIC_TRACE") ? 1 : 0;
			if (tracing && traced_cluster != acoustic_game.listener_cluster)
			{
				traced_cluster = acoustic_game.listener_cluster;
				platform_log("acoustic room: cl %d volume %.0f m3 area %.1f m2 decay %.2f s open %.2f diffuse at 3 m %.1f dB",
					traced_cluster, own->volume, own->absorption_area, own->decay[1], own->open,
					10.0 * log10(fmax(acoustic_room_diffuse_ratio(own, 3.0f), 1e-6)));
			}
		}
	}
	/* inhouse: a vehicle's engine as a body in the room
	(ACOUSTIC_GAME_ENGINE_WIDTH) */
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
	state->on = TRUE;
}

/* inhouse: whether audio.propagation is "inhouse" (not "xbox" or
"enhanced"): the sounds it places that the Xbox played in the head
(sound_manager.c, sound_stereo_placed; game_sound.c) */
boolean acoustic_game_inhouse(void)
{
	return acoustic_game_enhanced() && acoustic_inhouse ? TRUE : FALSE;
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
	}
	acoustic_game_dispose_scene();
	memset(acoustic_game.channels, 0, sizeof(acoustic_game.channels));
}
