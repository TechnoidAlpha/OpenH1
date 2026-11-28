/*
ACOUSTIC_AB.C (prototype)

audio.propagation's two ways side by side, through the real mixer of
dsound_sdl.c (its hand-off, HRTF, reverb and limiter; test_acoustic.py takes
them as under_test.inc) and the acoustic scene (acoustic.c): scripted scenes
of rooms, a doorway, a door and a corner, each heard as the Xbox heard it (the
game's one obstruction ray, game_sound.c compute_sound_obstruction, through
its I3DL2 source) and as "enhanced" hears it, to 16-bit WAV files.

	scene <name> xbox|enhanced|inhouse <file.wav>   a scene (scene_names)
	impulse <name> <mode> <t> <file.wav>    the scene held at t, a click 1 s in
	checks                                  the scene's own checks
	bench                                   the scene's cost, 64 voices
	bend                                    the corner's way round, a sweep (bend_reference.py)
	trace <name>                            each tick's levels, both ways
	dump <name>                             the scene and each tick, for the Steam Audio reference
*/

#include "harness.h"

#include <math.h>
#include <pthread.h>
#include <stddef.h>

typedef int BOOL;
typedef unsigned long DWORD;
typedef long LONG;
typedef unsigned long ULONG;
typedef void *LPVOID;
typedef void (*LPFNXMEDIAOBJECTCALLBACK)(void *, void *, DWORD);
typedef struct { void *lpVtbl; } IDirectSoundStream;
typedef struct { void *pvBuffer; DWORD dwMaxSize; } XMEDIAPACKET;
typedef struct
{
	LONG lRoom, lRoomHF;
	float flRoomRolloffFactor, flDecayTime, flDecayHFRatio;
	LONG lReflections;
	float flReflectionsDelay;
	LONG lReverb;
	float flReverbDelay, flDiffusion, flDensity, flHFReference;
} DSI3DL2LISTENER;
#define UNDER_TEST_I3DL2_SOURCE
typedef long HRESULT;
#define WINAPI
#define DS_OK 0
typedef struct { LONG lHFLevel; float flLFRatio; } DSI3DL2OBSTRUCTION, DSI3DL2OCCLUSION;
typedef struct
{
	LONG lDirect, lDirectHF, lRoom, lRoomHF;
	float flRoomRolloffFactor;
	DSI3DL2OBSTRUCTION Obstruction;
	DSI3DL2OCCLUSION Occlusion;
} DSI3DL2BUFFER;
typedef const DSI3DL2BUFFER *LPCDSI3DL2BUFFER;
typedef IDirectSoundStream *LPDIRECTSOUNDSTREAM;
#define DSBVOLUME_MIN (-10000)
#define DS3DMODE_NORMAL 0x00000000
#define DS3DMODE_HEADRELATIVE 0x00000001
#define DS3DMODE_DISABLE 0x00000002

typedef unsigned long long Uint64;
#define platform_log(...) ((void)0)
#define SDL_GetTicksNS() 0ull

static const char *config_string(const char *name)
{
	(void)name;
	return "";
}

static void voice_audio_mix(float *output, unsigned long frames)
{
	(void)output;
	(void)frames;
}

#include "under_test.inc"
#include "acoustic.c"

#define PI 3.14159265358979323846
#define TICK_FRAMES 1600 /* the game's 30 ticks a second */
#define BLOCK 400 /* frames a mix, four a tick */
#define SOURCE_RADIUS 0.1f /* a sound's size, world units (30 cm) */
#define EAR_HEIGHT 0.6f

static unsigned long random_state = 1;

static double random_uniform(void)
{
	random_state = random_state * 1103515245UL + 12345UL;
	return ((double)((random_state >> 8) & 0xffffff) / 8388608.0) - 1.0;
}

/* ---------- the scenes' places */

/* two rooms either side of a stone wall 60 cm thick, a doorway at its end
(a door across it if shut); the rooms are the clusters, the doorway their
portal */
static void two_rooms(struct acoustic_scene *scene, BOOL door_shut, int wall_material, BOOL doorway)
{
	float a_min[3] = { -3.0f, 0.0f, -2.0f }, a_max[3] = { 0.0f, 1.0f, 2.0f };
	float b_min[3] = { 0.0f, 0.0f, -2.0f }, b_max[3] = { 3.0f, 1.0f, 2.0f };
	int a, b;

	memset(scene, 0, sizeof(*scene));
	a = acoustic_scene_add_cluster(scene, a_min, a_max);
	b = acoustic_scene_add_cluster(scene, b_min, b_max);
	if (doorway)
	{
		float w1_min[3] = { -0.1f, 0.0f, -2.0f }, w1_max[3] = { 0.1f, 1.0f, 1.15f };
		float w2_min[3] = { -0.1f, 0.0f, 1.65f }, w2_max[3] = { 0.1f, 1.0f, 2.0f };
		float lintel_min[3] = { -0.1f, 0.8f, 1.15f }, lintel_max[3] = { 0.1f, 1.0f, 1.65f };
		float centre[3] = { 0.0f, 0.4f, 1.4f }, u[3] = { 0.0f, 0.0f, 0.25f }, v[3] = { 0.0f, 0.4f, 0.0f };
		int portal;

		acoustic_scene_add_box(scene, w1_min, w1_max, wall_material);
		acoustic_scene_add_box(scene, w2_min, w2_max, wall_material);
		acoustic_scene_add_box(scene, lintel_min, lintel_max, wall_material);
		portal = acoustic_scene_add_portal(scene, a, b, centre, u, v);
		if (door_shut)
		{
			float door_min[3] = { -0.03f, 0.0f, 1.15f }, door_max[3] = { 0.03f, 0.8f, 1.65f };

			acoustic_scene_add_box(scene, door_min, door_max, ACOUSTIC_WOOD);
			scene->portals[portal].open = 0;
		}
	}
	else
	{
		float w_min[3] = { -0.1f, 0.0f, -2.0f }, w_max[3] = { 0.1f, 1.0f, 2.0f };

		acoustic_scene_add_box(scene, w_min, w_max, wall_material);
	}
	acoustic_scene_build(scene);
}

/* a corridor turning a corner: along x, then along z, a block of stone
inside the turn; each leg a cluster, the turn their portal */
static void corner(struct acoustic_scene *scene)
{
	float a_min[3] = { 0.0f, 0.0f, 0.0f }, a_max[3] = { 4.0f, 1.0f, 1.0f };
	float b_min[3] = { 3.0f, 0.0f, 1.0f }, b_max[3] = { 4.0f, 1.0f, 5.0f };
	float block_min[3] = { -1.0f, 0.0f, 1.0f }, block_max[3] = { 3.0f, 1.0f, 5.0f };
	float centre[3] = { 3.5f, 0.5f, 1.0f }, u[3] = { 0.5f, 0.0f, 0.0f }, v[3] = { 0.0f, 0.5f, 0.0f };
	int a, b;

	memset(scene, 0, sizeof(*scene));
	a = acoustic_scene_add_cluster(scene, a_min, a_max);
	b = acoustic_scene_add_cluster(scene, b_min, b_max);
	acoustic_scene_add_box(scene, block_min, block_max, ACOUSTIC_STONE);
	acoustic_scene_add_portal(scene, a, b, centre, u, v);
	acoustic_scene_build(scene);
}

/* a box of a room, one cluster, its six sides 0.1 thick outside it (or
only its floor: open ground) */
/* (sides: a bit a side, its axis twice its number and 1 its far side;
the floor bit 2) */
static void box_room_sides(struct acoustic_scene *scene, const float minimum[3], const float maximum[3], int material,
	unsigned sides)
{
	int side;

	memset(scene, 0, sizeof(*scene));
	acoustic_scene_add_cluster(scene, minimum, maximum);
	for (side = 0; side < 6; side++)
	{
		int axis = side / 2, k;
		float low[3], high[3];

		if (!(sides & (1u << side)))
			continue;
		for (k = 0; k < 3; k++)
		{
			low[k] = minimum[k] - 0.1f;
			high[k] = maximum[k] + 0.1f;
		}
		if (side & 1)
			low[axis] = maximum[axis];
		else
			high[axis] = minimum[axis];
		acoustic_scene_add_box(scene, low, high, material);
	}
	acoustic_scene_build(scene);
}

static void box_room(struct acoustic_scene *scene, const float minimum[3], const float maximum[3], int material,
	BOOL closed)
{
	box_room_sides(scene, minimum, maximum, material, closed ? 0x3Fu : 0x04u);
}

/* ---------- the scenes' scripts */

enum { SCENE_WALL, SCENE_DOORWAY, SCENE_CORNER, SCENE_DOOR, SCENE_MATERIALS, SCENE_LEAN, SCENE_CLEAR, SCENE_NEAR, SCENES,
	/* (held still, for "impulse" alone: a sound at the player in a closed
	hall, a closed corridor, and on open ground, for the room's response
	to the player's own sounds) */
	SCENE_FIRE_HALL = SCENES, SCENE_FIRE_CORRIDOR, SCENE_FIRE_OPEN, SCENE_BSP,
	/* (survey #1: a stone yard 30 x 8 x 20 m open to the sky, a sound
	walking across it; you stand still) */
	SCENE_YARD,
	/* (survey #2: a closed room 8 x 3.5 x 6 m of thick metal, b40's
	small rooms, a sound walking across it; you stand still) */
	SCENE_METAL_ROOM,
	/* (survey #3: the stone hall, you walking from its corner to its middle
	with a sound beside you: the room first heard from the corner, or its
	bake) */
	SCENE_HALL_WALK,
	/* (survey #10: the metal room with six crates in it, which the BSP
	would not hold: as metal_room, the room heard furnished) */
	SCENE_FURNISHED_ROOM,
	/* (survey #13: the shut doorway's thick metal wall, 0.6 m, between
	you: heard as the level's typical wall (0-3 s, 6-9 s), and in a level
	whose walls are 0.2 m, a10's, as three times as thick (3-6 s)) */
	SCENE_THICK_WALL,
	/* (survey #8: a stone room 18 x 6 x 12 m whose far end (+x) is open,
	a sound walking across it; you stand still: its tail heard more from
	the opening) */
	SCENE_OPEN_SIDE, SCENES_ALL };
static const char *const scene_names[SCENES_ALL] = { "wall", "doorway", "corner", "door", "materials", "lean", "clear",
	"near", "fire_hall", "fire_corridor", "fire_open", "bsp", "yard", "metal_room", "hall_walk",
	"furnished_room", "thick_wall", "open_side" };
static const double scene_seconds[SCENES_ALL] = { 9.0, 9.0, 9.0, 9.0, 12.5, 8.0, 4.0, 8.0, 4.0, 4.0, 4.0, 4.0, 6.0, 6.0, 6.0, 6.0, 9.0, 6.0 };

struct moment
{
	const struct acoustic_scene *scene;
	float source[3], listener[3], front[3];
};

static struct acoustic_scene rooms_open, rooms_shut, corridor, panels[ACOUSTIC_MATERIALS];
static struct acoustic_scene fire_hall, fire_corridor, fire_open, yard, metal_room, furnished_room, wall_typical,
	wall_thick, open_side;
/* (its crates: bounding radii, metres) */
static const float furnished_crates[6] = { 0.8f, 0.8f, 0.6f, 0.6f, 0.5f, 1.0f };
/* ("bsp": a level's structure from its dump, bsp_load; the player at bsp_point) */
static struct acoustic_scene bsp_scene;
static float bsp_point[3];
static const int panel_order[ACOUSTIC_MATERIALS] = { ACOUSTIC_STONE, ACOUSTIC_METAL_THICK, ACOUSTIC_WOOD, ACOUSTIC_GLASS,
	ACOUSTIC_METAL_THIN };

static void scenes_build(void)
{
	int n;

	two_rooms(&rooms_open, FALSE, ACOUSTIC_STONE, TRUE);
	two_rooms(&rooms_shut, TRUE, ACOUSTIC_STONE, TRUE);
	corner(&corridor);
	for (n = 0; n < ACOUSTIC_MATERIALS; n++)
		two_rooms(&panels[n], FALSE, panel_order[n], TRUE);
	{
		/* a hall 18 x 6 x 18 m of stone, a corridor 24 x 3 x 3 m of thick
		metal, and 120 m of open ground */
		float hall_min[3] = { -3.0f, 0.0f, -3.0f }, hall_max[3] = { 3.0f, 2.0f, 3.0f };
		float corridor_min[3] = { -4.0f, 0.0f, -0.5f }, corridor_max[3] = { 4.0f, 1.0f, 0.5f };
		float open_min[3] = { -20.0f, 0.0f, -20.0f }, open_max[3] = { 20.0f, 10.0f, 20.0f };

		box_room(&fire_hall, hall_min, hall_max, ACOUSTIC_STONE, TRUE);
		box_room(&fire_corridor, corridor_min, corridor_max, ACOUSTIC_METAL_THICK, TRUE);
		box_room(&fire_open, open_min, open_max, ACOUSTIC_STONE, FALSE);
	}
	{
		float yard_min[3] = { -4.92f, 0.0f, -3.28f }, yard_max[3] = { 4.92f, 2.62f, 3.28f };

		box_room_sides(&yard, yard_min, yard_max, ACOUSTIC_STONE, 0x37u);
	}
	{
		float metal_min[3] = { -1.31f, 0.0f, -0.98f }, metal_max[3] = { 1.31f, 1.15f, 0.98f };

		box_room(&metal_room, metal_min, metal_max, ACOUSTIC_METAL_THICK, TRUE);
		box_room(&furnished_room, metal_min, metal_max, ACOUSTIC_METAL_THICK, TRUE);
	}
	{
		float side_min[3] = { -2.95f, 0.0f, -1.97f }, side_max[3] = { 2.95f, 1.97f, 1.97f };

		box_room_sides(&open_side, side_min, side_max, ACOUSTIC_STONE, 0x3Du);
	}
	/* (the levels' typical thick metal walls: none known, so unchanged; and
	a third of this wall's measured thickness) */
	two_rooms(&wall_typical, TRUE, ACOUSTIC_METAL_THICK, TRUE);
	two_rooms(&wall_thick, TRUE, ACOUSTIC_METAL_THICK, TRUE);
	wall_typical.thickness_median[ACOUSTIC_METAL_THICK] = 0.0f;
	{
		float measured = 0.0f;

		for (n = 0; wall_thick.thickness && n < wall_thick.triangle_count; n++)
		{
			if (wall_thick.triangles[n].material == ACOUSTIC_METAL_THICK && wall_thick.thickness[n] <= 2.0f &&
				wall_thick.thickness[n] > measured)
				measured = wall_thick.thickness[n];
		}
		wall_thick.thickness_median[ACOUSTIC_METAL_THICK] = measured / 3.0f;
	}
}

static void set3(float *v, float x, float y, float z)
{
	v[0] = x;
	v[1] = y;
	v[2] = z;
}

static void scene_at(int which, double t, struct moment *moment)
{
	double seconds = scene_seconds[which], f = t / seconds;

	set3(moment->front, 1.0f, 0.0f, 0.0f);
	switch (which)
	{
	case SCENE_WALL:
		/* behind the wall, walking along it to the doorway; you stand still */
		moment->scene = &rooms_open;
		set3(moment->listener, -1.2f, EAR_HEIGHT, -1.0f);
		set3(moment->source, 1.2f, EAR_HEIGHT, (float)(-1.6 + 2.6 * f));
		break;
	case SCENE_DOORWAY:
		/* you walk past the doorway; the sound stands still beyond it */
		moment->scene = &rooms_open;
		set3(moment->listener, -1.2f, EAR_HEIGHT, (float)(-1.6 + 3.5 * f));
		set3(moment->source, 1.6f, EAR_HEIGHT, 1.4f);
		break;
	case SCENE_CORNER:
		/* you walk up to a corner; the sound is round it */
		moment->scene = &corridor;
		set3(moment->listener, (float)(0.5 + 3.2 * f), EAR_HEIGHT, 0.5f);
		set3(moment->source, 3.5f, EAR_HEIGHT, 4.0f);
		break;
	case SCENE_DOOR:
		/* the door opens at 3 s and shuts at 6 s; neither of you moves, and
		the doorway is not between you */
		moment->scene = t >= 3.0 && t < 6.0 ? &rooms_open : &rooms_shut;
		set3(moment->listener, -1.2f, EAR_HEIGHT, 0.4f);
		set3(moment->source, 1.2f, EAR_HEIGHT, 1.4f);
		break;
	case SCENE_MATERIALS:
		/* a wall of stone, thick metal, wood, glass and thin metal, 2.5 s each,
		the doorway at its far end */
		moment->scene = &panels[(int)(t / 2.5) < ACOUSTIC_MATERIALS ? (int)(t / 2.5) : ACOUSTIC_MATERIALS - 1];
		set3(moment->listener, -0.6f, EAR_HEIGHT, -1.6f);
		set3(moment->source, 0.6f, EAR_HEIGHT, -1.6f);
		break;
	case SCENE_LEAN:
		/* VR: you stand at the corner and lean 25 cm out and back, every 2 s */
		moment->scene = &corridor;
		set3(moment->listener, (float)(2.84 + 0.083 * (0.5 - 0.5 * cos(2.0 * PI * t / 2.0))), EAR_HEIGHT, 0.5f);
		set3(moment->source, 3.5f, EAR_HEIGHT, 4.0f);
		break;
	case SCENE_NEAR:
		/* VR: a sound passes 25 cm from your right ear, from 1.8 m ahead to
		1.8 m behind (right is -z, facing +x); you stand still */
		moment->scene = &rooms_open;
		set3(moment->listener, -1.5f, EAR_HEIGHT, 0.0f);
		set3(moment->source, (float)(-1.5 + 0.6 - 1.2 * f), EAR_HEIGHT, -0.25f / 3.048f);
		break;
	case SCENE_FIRE_HALL:
	case SCENE_FIRE_CORRIDOR:
	case SCENE_FIRE_OPEN:
		/* the player's own sound: half a metre ahead, at the ear's height */
		moment->scene = which == SCENE_FIRE_HALL ? &fire_hall : which == SCENE_FIRE_CORRIDOR ? &fire_corridor : &fire_open;
		set3(moment->listener, 0.7f, EAR_HEIGHT, 0.1f);
		set3(moment->source, 0.7f + 0.5f / 3.048f, EAR_HEIGHT, 0.1f);
		break;
	case SCENE_YARD:
		moment->scene = &yard;
		set3(moment->listener, -2.0f, EAR_HEIGHT, 0.0f);
		set3(moment->source, (float)(-1.0 + 4.0 * f), EAR_HEIGHT, (float)(-2.0 + 4.0 * f));
		break;
	case SCENE_HALL_WALK:
		moment->scene = &fire_hall;
		set3(moment->listener, (float)(-2.7 + 2.7 * f), EAR_HEIGHT, (float)(-2.7 + 2.7 * f));
		set3(moment->source, (float)(-2.4 + 2.7 * f), EAR_HEIGHT, (float)(-2.7 + 2.7 * f));
		break;
	case SCENE_METAL_ROOM:
	case SCENE_FURNISHED_ROOM:
		moment->scene = which == SCENE_METAL_ROOM ? &metal_room : &furnished_room;
		set3(moment->listener, -0.8f, EAR_HEIGHT, 0.0f);
		set3(moment->source, (float)(-0.4 + 1.4 * f), EAR_HEIGHT, (float)(-0.6 + 1.2 * f));
		break;
	case SCENE_OPEN_SIDE:
		moment->scene = &open_side;
		set3(moment->listener, -1.5f, EAR_HEIGHT, 0.0f);
		set3(moment->source, (float)(-2.0 + 3.0 * f), EAR_HEIGHT, (float)(-1.2 + 2.4 * f));
		break;
	case SCENE_THICK_WALL:
		moment->scene = t >= 3.0 && t < 6.0 ? &wall_thick : &wall_typical;
		set3(moment->listener, -1.2f, EAR_HEIGHT, -1.0f);
		set3(moment->source, 1.2f, EAR_HEIGHT, -1.0f);
		break;
	case SCENE_BSP:
		/* the player's own sound in a level, half a metre ahead (along x) */
		moment->scene = &bsp_scene;
		set3(moment->listener, bsp_point[0], bsp_point[1], bsp_point[2]);
		set3(moment->source, bsp_point[0] + 0.5f / 3.048f, bsp_point[1], bsp_point[2]);
		break;
	default:
		/* in plain sight */
		moment->scene = &rooms_open;
		set3(moment->listener, -2.0f, EAR_HEIGHT, -1.0f);
		set3(moment->source, -0.8f, EAR_HEIGHT, 0.5f);
		break;
	}
}

/* ---------- the voice */

/* the voice's settings on the game's side as the mixer has them (as the
game's first SetPosition and the rest left them) */
static void pending_from_stream(struct sdl_stream *stream)
{
	struct voice_settings *pending = &stream->pending;

	memset(pending, 0, sizeof(*pending));
	pending->paused = stream->paused;
	pending->frequency = stream->frequency;
	pending->volume = stream->volume;
	pending->mix_left = stream->mix_left;
	pending->mix_right = stream->mix_right;
	pending->stereo_positioned = stream->stereo_positioned;
	memcpy(pending->surround_bins, stream->surround_bins, sizeof(pending->surround_bins));
	pending->mode = stream->mode;
	memcpy(pending->position, stream->position, sizeof(pending->position));
	pending->minimum_distance = stream->minimum_distance;
	pending->maximum_distance = stream->maximum_distance;
	pending->direct = stream->direct;
	pending->direct_hf = stream->direct_hf;
	pending->room = stream->room;
	pending->room_hf = stream->room_hf;
}

/* ("impulse": the scene held still at this time, s, and the voice one click
a second in, for the room's decay: EDT, RT60, C50) */
static double impulse_time = -1.0;

/* footsteps of noise, four a second, and a low hum under them */
static struct sdl_stream *voice_make(unsigned long frames)
{
	struct sdl_stream *stream = calloc(1, sizeof(*stream));
	unsigned long n;

	stream->channels = 1;
	stream->sample_rate = OUTPUT_RATE;
	stream->volume = 1.0f;
	stream->mix_left = stream->mix_right = 1.0f;
	stream->has_3d = TRUE;
	stream->mode = DS3DMODE_NORMAL;
	stream->minimum_distance = 0.5f;
	stream->maximum_distance = 30.0f;
	stream->mixing[0].samples = malloc(frames * sizeof(short));
	stream->mixing[0].frames = frames;
	random_state = 3;
	for (n = 0; n < frames; n++)
	{
		double t = (double)(n % (OUTPUT_RATE / 4)) / OUTPUT_RATE, time = (double)n / OUTPUT_RATE;
		double envelope = t < 0.002 ? t / 0.002 : t < 0.12 ? exp(-(t - 0.002) * 18.0) : 0.0;
		double hum = 0.12 * (sin(2.0 * PI * 90.0 * time) + 0.5 * sin(2.0 * PI * 180.0 * time + 0.3) +
			0.25 * sin(2.0 * PI * 270.0 * time + 1.1));

		stream->mixing[0].samples[n] = impulse_time >= 0.0 ? (short)(n == OUTPUT_RATE ? 32767 : 0) :
			(short)(22000.0 * (0.8 * envelope * random_uniform() + hum));
	}
	stream->packets[0] = stream->mixing[0];
	stream->packet_count = 1;
	stream->submitted = 1;
	stream->mixing_count = 1;
	stream->mixing_next = 1;
	resampler_reset(stream);
	pending_from_stream(stream);
	return stream;
}

/* the game's I3DL2 source from its obstruction and occlusion
(sound_dsound_xbox.c dsound_channel_set_I3DL2_properties: a spatialized
channel, its direct path at full gain, no reverb attenuation) */
static LONG volume_from_gain(float gain)
{
	LONG volume;

	if (gain <= 0.0f)
		return DSBVOLUME_MIN;
	volume = (LONG)(2000.0 * log10(gain));
	return volume < DSBVOLUME_MIN ? DSBVOLUME_MIN : volume > 0 ? 0 : volume;
}

struct tick_levels
{
	float obstruction, occlusion;
	LONG direct, direct_hf, room;
	float arrival_degrees; /* from the true direction */
	int reflections;
	float gain[ACOUSTIC_BANDS];
};

/* another engine's result to hear through the same mixer (the Steam Audio
reference): a row a tick of the three band gains and the direction heard
from, taken as the voice's levels as they stand (not smoothed) */
/* ("s3": enhanced as it was before S4, without reflections) */
static int reflections_off;
/* (S5 off: the "s3" and "s4" modes) */
static int rooms_off;
/* (S6 off: the "s3", "s4" and "s5" modes) */
static int near_off;

#ifdef COUPLED_LINES
/* S5: a cluster's room, as the game works it out (the first point a sound
or the listener is in it), kept for the scene */
static const struct acoustic_scene *room_scene;
static const struct acoustic_room *room_printed;
static struct acoustic_room room_cache[4];
static int room_cached[4];

static const struct acoustic_room *scene_room(const struct acoustic_scene *scene, int cluster, const float point[3])
{
	if (cluster < 0 || cluster >= 4)
		return NULL;
	if (room_scene != scene)
	{
		memset(room_cached, 0, sizeof(room_cached));
		room_scene = scene;
	}
	if (!room_cached[cluster])
	{
		/* (survey #3: inhouse, the cluster's baked room, as the game's;
		leave-out b, or none baked: from the first point) */
		if (!acoustic_inhouse || (getenv("HALO_ACOUSTIC_OFF") && strchr(getenv("HALO_ACOUSTIC_OFF"), 'b')) ||
			!acoustic_room_bake(scene, cluster, ACOUSTIC_BAKE_RAYS, 16, &room_cache[cluster]))
		{
			acoustic_room_estimate(scene, point, 128, 16, &room_cache[cluster]);
		}
		/* (survey #10: the furnished room's crates, inhouse; leave-out f:
		bare) */
		if (scene == &furnished_room && acoustic_inhouse &&
			!(getenv("HALO_ACOUSTIC_OFF") && strchr(getenv("HALO_ACOUSTIC_OFF"), 'f')))
		{
			float area[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };
			int n;

			for (n = 0; n < 6; n++)
				acoustic_furnish_add(furnished_crates[n], area);
			acoustic_room_furnish(&room_cache[cluster], area);
		}
		room_cached[cluster] = 1;
	}
	return &room_cache[cluster];
}
#endif
static float (*replay)[6];
static int replay_count, replay_tick;

static int replay_load(const char *path)
{
	FILE *file = fopen(path, "r");
	float row[6];

	if (!file)
		return 0;
	while (fscanf(file, "%f %f %f %f %f %f", &row[0], &row[1], &row[2], &row[3], &row[4], &row[5]) == 6)
	{
		replay = realloc(replay, (replay_count + 1) * sizeof(*replay));
		memcpy(replay[replay_count++], row, sizeof(row));
	}
	fclose(file);
	return replay_count;
}

/* a tick of the game for the voice: the listener, then its place and levels,
the Xbox's way or the enhanced one */
static void tick(struct sdl_stream *stream, const struct moment *moment, BOOL enhanced, struct acoustic_voice *state,
	struct tick_levels *levels)
{
	DSI3DL2BUFFER source;
	float obstruction, occlusion;

	memcpy(listener.position, moment->listener, sizeof(listener.position));
	memcpy(listener.front, moment->front, sizeof(listener.front));
	set3(listener.top, 0.0f, 1.0f, 0.0f);
	acoustic_xbox_obstruction(moment->scene, moment->source, moment->listener, &obstruction, &occlusion);
	memset(&source, 0, sizeof(source));
	source.Occlusion.flLFRatio = 0.2f;
	source.Obstruction.lHFLevel = volume_from_gain(1.0f - obstruction);
	source.Occlusion.lHFLevel = volume_from_gain(1.0f - occlusion);
	IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
	memcpy(stream->pending.position, moment->source, sizeof(stream->pending.position));
	stream->pending_changed = TRUE;
	levels->obstruction = obstruction;
	levels->occlusion = occlusion;
	levels->direct = stream->pending.direct;
	levels->direct_hf = stream->pending.direct_hf;
	levels->room = stream->pending.room;
	levels->arrival_degrees = 0.0f;
	levels->reflections = 0;
	if (enhanced)
	{
#ifdef HAVE_ACOUSTIC_SETTER
		struct acoustic_path path;
		struct voice_acoustic acoustic;
		long direct, direct_hf, room;
		float straight[3];
		int band;

		if (replay_count)
		{
			const float *row = replay[replay_tick < replay_count ? replay_tick : replay_count - 1];

			replay_tick++;
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				state->gain[band] = row[band];
			memcpy(state->arrival, row + 3, sizeof(state->arrival));
			state->started = 1;
		}
		else
		{
			acoustic_propagate(moment->scene, moment->source, SOURCE_RADIUS, moment->listener, &path);
			acoustic_smooth(state, &path, (float)TICK_FRAMES / OUTPUT_RATE);
		}
		memset(&acoustic, 0, sizeof(acoustic));
		acoustic_levels(state, moment->source, moment->listener, 0, acoustic.position, &direct, &direct_hf, &room);
		acoustic.on = TRUE;
		acoustic.direct = direct;
		acoustic.direct_hf = direct_hf;
		/* (ACOUSTIC_AB_SEND: a sound class's room send, millibels, as the
		game adds it: weapons -1204, the room's send halved and the class's
		at half) */
		acoustic.room = room + (getenv("ACOUSTIC_AB_SEND") ? atol(getenv("ACOUSTIC_AB_SEND")) : 0);
#ifdef ECHO_FRAMES
		/* S4: its early reflections, as the game works them out with its
		path (the replay has none) */
		acoustic.reflection_count = 0;
		if (!replay_count && !reflections_off)
		{
			struct acoustic_reflection found[ACOUSTIC_REFLECTIONS];
			int count = acoustic_early_reflections(moment->scene, moment->source, moment->listener, found,
				ACOUSTIC_REFLECTIONS), k;

			acoustic.reflection_count = count;
			for (k = 0; k < count; k++)
			{
				memcpy(acoustic.reflection_arrival[k], found[k].arrival, sizeof(found[k].arrival));
				acoustic.reflection_delay[k] = found[k].delay;
				acoustic.reflection_gain[k] = found[k].gain[1];
				acoustic.reflection_high[k] = found[k].gain[1] > 1e-6f ? found[k].gain[2] / found[k].gain[1] : 1.0f;
			}
			levels->reflections = count;
		}
#endif
#ifdef COUPLED_LINES
		/* S5: the listener's room shaped as the game shapes it, and a sound
		in the other room heard with that room's tail (as acoustic_game.c) */
		if (!replay_count && !rooms_off)
		{
			int listener_cluster = acoustic_cluster_of(moment->scene, moment->listener);
			int source_cluster = acoustic_cluster_of(moment->scene, moment->source);
			const struct acoustic_room *own = scene_room(moment->scene, listener_cluster, moment->listener);

			/* (survey #2: the room's decays held to its volume's most, each
			band by the mid's share, as acoustic_game.c) */
			float held = 1.0f;

			if (own && own->decay[1] > 0.0f && acoustic_inhouse &&
				(!getenv("HALO_ACOUSTIC_OFF") || !strchr(getenv("HALO_ACOUSTIC_OFF"), 'v')))
			{
				float most = acoustic_room_decay_most(own->volume);

				if (most > 0.0f && own->decay[1] > most)
					held = most / own->decay[1];
			}
			if (own && own->decay[1] > 0.0f && room_shape[0] != own->decay[1] * held)
			{
				room_shape[0] = own->decay[1] * held;
				room_shape[1] = own->decay[2] * held;
				room_shape[2] = own->decay[0] * held;
				room_shape[3] = 0.5f;
				environment_serial++;
			}
			if (source_cluster >= 0 && source_cluster != listener_cluster && path.portals_crossed > 0)
			{
				const struct acoustic_room *other = scene_room(moment->scene, source_cluster, moment->source);

				if (other && other->decay[1] > 0.0f)
				{
					acoustic.coupled_gain = 0.03f * sqrtf(fmaxf(state->gain[1], 0.0f));
					acoustic.coupled_decay = other->decay[1];
					acoustic.coupled_decay_hf = other->decay[2] / other->decay[1];
				}
			}
			/* inhouse: a sound in the listener's room rings it (the
			diffuse field, at the level its walls give) */
			else if (acoustic_inhouse && own && own->decay[1] > 0.0f && own->absorption_area > 0.0f && !getenv("ACOUSTIC_AB_NOLATE"))
			{
				acoustic.late_area = own->absorption_area;
				acoustic.late_decay = own->decay[1];
				acoustic.late_decay_hf = own->decay[2] / own->decay[1];
				/* (survey #2: its decay held to its volume's most, its area
				grown as much; its mean free path the tail's size, as
				acoustic_game.c) */
				if (!getenv("HALO_ACOUSTIC_OFF") || !strchr(getenv("HALO_ACOUSTIC_OFF"), 'v'))
				{
					float most = acoustic_room_decay_most(own->volume);

					if (most > 0.0f && acoustic.late_decay > most)
					{
						acoustic.late_area *= acoustic.late_decay / most;
						acoustic.late_decay = most;
					}
					acoustic.late_path = own->mean_free_path;
				}
				/* (survey #1: an open place's tail gated, its far echoes
				raised, as acoustic_game.c; no sky flag here) */
				if (!getenv("HALO_ACOUSTIC_OFF") || !strchr(getenv("HALO_ACOUSTIC_OFF"), 'o'))
				{
					float gate = acoustic_room_openness(own->open, -1, 0);
					int k;

					acoustic_room_open_tail(gate, &acoustic.late_area, &acoustic.late_decay);
					for (k = 0; k < acoustic.reflection_count; k++)
						acoustic.reflection_gain[k] = acoustic_room_open_echo(gate, acoustic.reflection_delay[k],
							acoustic.reflection_gain[k]);
				}
				/* (survey #8: heard more from where it opens, as acoustic_game.c) */
				if (!getenv("HALO_ACOUSTIC_OFF") || !strchr(getenv("HALO_ACOUSTIC_OFF"), 'p'))
					acoustic_room_tail_direction(own, acoustic.late_direction);
			}
			if (getenv("ACOUSTIC_AB_ROOM") && own && own != room_printed && (room_printed = own) != NULL)
				fprintf(stderr, "room: volume %.0f m3, area %.1f m2, decay %.2f s, mean free path %.2f m, open %.2f\n",
					own->volume, own->absorption_area, own->decay[1], own->mean_free_path, own->open);
		}
#endif
		dsound_sdl_stream_set_acoustic(&stream->object, &acoustic);
		levels->direct = direct;
		levels->direct_hf = direct_hf;
		levels->room = room;
		subtract(moment->source, moment->listener, straight);
		normalize(straight);
		levels->arrival_degrees = acosf(fminf(1.0f, dot(straight, state->arrival))) * 57.2957795f;
		for (band = 0; band < ACOUSTIC_BANDS; band++)
			levels->gain[band] = state->gain[band];
#else
		(void)state;
		fprintf(stderr, "this mixer has no audio.propagation\n");
		exit(2);
#endif
	}
}

static const DSI3DL2LISTENER hall = { -1000, -100, 0.0f, 1.49f, 0.83f, -2602, 0.007f, 200, 0.011f, 100.0f, 100.0f,
	5000.0f };

/* the scene through the mixer, both ears interleaved */
static float *scene_render(int which, BOOL enhanced, unsigned long *frames_out)
{
	unsigned long frames = (unsigned long)((impulse_time >= 0.0 ? 4.0 : scene_seconds[which]) * OUTPUT_RATE), done;
	float *output = calloc(frames * 2 + BLOCK * 2, sizeof(float));
	struct sdl_stream *stream;
	struct acoustic_voice state;
	struct tick_levels levels;
	struct moment moment;

	memset(&state, 0, sizeof(state));
	hrtf_initialize();
	resampler_initialize();
	resampler_phases_initialize();
	environment = hall;
	environment_serial++;
	reverb_initialize();
	hrtf_enabled = TRUE;
	listener.rolloff_factor = 1.0f;
	listener.distance_factor = 3.048f;
	/* (the scenes' units are the game's, as the mixer's distance factor
	says: sound's speed and the walls' range as the game gives them) */
	acoustic_speed_of_sound = 343.0f / 3.048f;
	acoustic_reflection_range = 30.0f / 3.048f;
#ifdef COUPLED_LINES
	memset(room_shape, 0, sizeof(room_shape));
	room_scene = NULL;
#endif
#ifdef NEAR_FIELD_DISTANCES
	if (enhanced && !near_off)
		near_field_initialize();
	near_field_on = enhanced && !near_off;
#endif
	stream = voice_make(frames + OUTPUT_RATE);
	scene_at(which, impulse_time >= 0.0 ? impulse_time : 0.0, &moment);
	memcpy(stream->position, moment.source, sizeof(stream->position));
	streams = stream;
	for (done = 0; done < frames; done += BLOCK)
	{
		if (done % TICK_FRAMES == 0)
		{
			scene_at(which, impulse_time >= 0.0 ? impulse_time : (double)done / OUTPUT_RATE, &moment);
			tick(stream, &moment, enhanced, &state, &levels);
		}
		mix(output + done * 2, BLOCK, TRUE);
	}
	*frames_out = frames;
	return output;
}

static int wav_write(const char *path, const float *output, unsigned long frames, float gain)
{
	FILE *file = fopen(path, "wb");
	unsigned char header[44];
	unsigned long bytes = frames * 4, n;

	if (!file)
		return 2;
	memcpy(header, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\x80\xbb\0\0\0\xee\x02\0\x04\0\x10\0data\0\0\0\0", 44);
	for (n = 0; n < 4; n++)
	{
		header[4 + n] = (unsigned char)((bytes + 36) >> (8 * n));
		header[40 + n] = (unsigned char)(bytes >> (8 * n));
	}
	fwrite(header, 1, 44, file);
	for (n = 0; n < frames * 2; n++)
	{
		long value = lround(output[n] * gain * 32767.0);
		unsigned char pair[2];

		value = value > 32767 ? 32767 : value < -32768 ? -32768 : value;
		pair[0] = (unsigned char)(value & 0xff);
		pair[1] = (unsigned char)((value >> 8) & 0xff);
		fwrite(pair, 1, 2, file);
	}
	fclose(file);
	return 0;
}

static int scene_index(const char *name)
{
	int n;

	for (n = 0; n < SCENES_ALL; n++)
	{
		if (!strcmp(name, scene_names[n]))
			return n;
	}
	fprintf(stderr, "no scene %s\n", name);
	exit(2);
}

/* ---------- checks */

static float decibels(float gain)
{
	return 20.0f * log10f(fmaxf(gain, 1e-6f));
}

static double seconds_now(void);

#if defined(ECHO_FRAMES) && defined(HAVE_ACOUSTIC_SETTER)

/* a voice heard only by its reflections (its direct path and room at
their least), each from arrival in the world, the listener facing front:
the left and right ears' energy over a second (stereo, or the HRTF) */
static void echo_render(const float arrival[][3], int count, const float front[3], BOOL hrtf, float *left,
	float *right)
{
	unsigned long frames = OUTPUT_RATE, done, n;
	float *output = calloc(frames * 2 + BLOCK * 2, sizeof(float));
	struct sdl_stream *stream;
	struct voice_acoustic acoustic;
	int k;

	hrtf_initialize();
	resampler_initialize();
	resampler_phases_initialize();
	environment = hall;
	environment_serial++;
	reverb_initialize();
	hrtf_enabled = hrtf;
	listener.rolloff_factor = 1.0f;
	listener.distance_factor = 3.048f;
	set3(listener.position, 0.0f, 0.0f, 0.0f);
	memcpy(listener.front, front, sizeof(listener.front));
	set3(listener.top, 0.0f, 1.0f, 0.0f);
	stream = voice_make(frames + OUTPUT_RATE);
	set3(stream->position, 0.0f, 0.0f, 1.0f);
	memcpy(stream->pending.position, stream->position, sizeof(stream->position));
	memset(&acoustic, 0, sizeof(acoustic));
	acoustic.on = TRUE;
	set3(acoustic.position, 0.0f, 0.0f, 1.0f);
	acoustic.direct = acoustic.direct_hf = acoustic.room = DSBVOLUME_MIN;
	acoustic.reflection_count = count;
	for (k = 0; k < count; k++)
	{
		memcpy(acoustic.reflection_arrival[k], arrival[k], sizeof(arrival[k]));
		acoustic.reflection_delay[k] = 0.004f + 0.003f * k;
		acoustic.reflection_gain[k] = 0.8f;
		acoustic.reflection_high[k] = 0.9f;
	}
	dsound_sdl_stream_set_acoustic(&stream->object, &acoustic);
	streams = stream;
	for (done = 0; done < frames; done += BLOCK)
		mix(output + done * 2, BLOCK, TRUE);
	*left = *right = 0.0f;
	for (n = 0; n < frames; n++)
	{
		*left += output[n * 2] * output[n * 2];
		*right += output[n * 2 + 1] * output[n * 2 + 1];
	}
	streams = NULL;
	free(stream->echo);
	free(stream->mixing[0].samples);
	free(stream);
	free(output);
}

/* S4: the reflections are heard from their walls, and turn with the head */
static int echo_checks(void)
{
	static const float east[1][3] = { { 1.0f, 0.0f, 0.0f } };
	static const float north[3] = { 0.0f, 0.0f, 1.0f }, facing_east[3] = { 1.0f, 0.0f, 0.0f };
	static const float facing_south[3] = { 0.0f, 0.0f, -1.0f };
	int failures = 0, hrtf;

	for (hrtf = 0; hrtf < 2; hrtf++)
	{
		float l0, r0, l1, r1, l2, r2;

		echo_render(east, 1, north, hrtf, &l0, &r0);
		echo_render(east, 1, facing_east, hrtf, &l1, &r1);
		echo_render(east, 1, facing_south, hrtf, &l2, &r2);
		printf("a reflection from the east (%s), right ear over left: facing north %+.1f dB, facing east %+.1f dB, "
			"facing south %+.1f dB\n", hrtf ? "HRTF" : "stereo", decibels(sqrtf(r0 / l0)), decibels(sqrtf(r1 / l1)),
			decibels(sqrtf(r2 / l2)));
		if (!(r0 > 2.0f * l0) || !(l2 > 2.0f * r2) || fabsf(decibels(sqrtf(r1 / l1))) > 3.0f || l0 + r0 < 1e-6f)
		{
			printf("FAILED: a reflection turning with the head (%s)\n", hrtf ? "HRTF" : "stereo");
			failures++;
		}
	}
	return failures;
}

/* S4's cost in the mixer: 64 voices, each with six reflections or none,
as a share of one core */
static void echo_bench(void)
{
	enum { VOICES = 64 };
	unsigned long frames = OUTPUT_RATE * 4, done;
	float *output = calloc(BLOCK * 2, sizeof(float));
	struct sdl_stream *voices[VOICES];
	double share[2] = { 1e9, 1e9 }, taken;
	int pass, v, k;

	hrtf_initialize();
	resampler_initialize();
	resampler_phases_initialize();
	environment = hall;
	environment_serial++;
	reverb_initialize();
	hrtf_enabled = TRUE;
	listener.rolloff_factor = 1.0f;
	listener.distance_factor = 3.048f;
	set3(listener.position, 0.0f, 0.0f, 0.0f);
	set3(listener.front, 0.0f, 0.0f, 1.0f);
	set3(listener.top, 0.0f, 1.0f, 0.0f);
	/* (each way three times in turn, the least kept: the machine's other work
	left out) */
	for (pass = 0; pass < 6; pass++)
	{
		double started;

		streams = NULL;
		for (v = 0; v < VOICES; v++)
		{
			struct voice_acoustic acoustic;
			float angle = 0.0981748f * v;

			voices[v] = voice_make(frames + OUTPUT_RATE);
			set3(voices[v]->position, 3.0f * sinf(angle), 0.2f, 3.0f * cosf(angle));
			memcpy(voices[v]->pending.position, voices[v]->position, sizeof(voices[v]->position));
			memset(&acoustic, 0, sizeof(acoustic));
			acoustic.on = TRUE;
			memcpy(acoustic.position, voices[v]->position, sizeof(acoustic.position));
			acoustic.reflection_count = pass % 2 ? VOICE_ACOUSTIC_REFLECTIONS : 0;
			for (k = 0; k < acoustic.reflection_count; k++)
			{
				set3(acoustic.reflection_arrival[k], k == 0 ? 1.0f : k == 1 ? -1.0f : 0.0f,
					k == 2 ? 1.0f : k == 3 ? -1.0f : 0.0f, k == 4 ? 1.0f : k == 5 ? -1.0f : 0.0f);
				acoustic.reflection_delay[k] = 0.003f + 0.004f * k + 0.0001f * v;
				acoustic.reflection_gain[k] = 0.5f;
				acoustic.reflection_high[k] = 0.8f;
			}
			dsound_sdl_stream_set_acoustic(&voices[v]->object, &acoustic);
			voices[v]->next = streams;
			streams = voices[v];
		}
		started = seconds_now();
		for (done = 0; done < frames; done += BLOCK)
			mix(output, BLOCK, TRUE);
		taken = (seconds_now() - started) / ((double)frames / OUTPUT_RATE);
		if (taken < share[pass % 2])
			share[pass % 2] = taken;
		streams = NULL;
		for (v = 0; v < VOICES; v++)
		{
			free(voices[v]->echo);
			free(voices[v]->mixing[0].samples);
			free(voices[v]);
		}
	}
	printf("mixer, %d voices: %.2f%% of a core without reflections, %.2f%% with six each (%.2f%% for them)\n",
		VOICES, 100.0 * share[0], 100.0 * share[1], 100.0 * (share[1] - share[0]));
	free(output);
}
#endif

#if defined(COUPLED_LINES) && defined(HAVE_ACOUSTIC_SETTER)
/* the decay time (seconds to fall 60 dB) of a response's energy by
Schroeder's integral, fitted from -5 dB to -5 - span dB (from the end of
the first first seconds, where given) */
static float decay_fit(const float *energy, unsigned long frames, unsigned long from, float span)
{
	double *left = malloc((frames + 1) * sizeof(double)), total;
	unsigned long n, start = 0, end = 0;
	float top;

	left[frames] = 0.0;
	for (n = frames; n-- > 0;)
		left[n] = left[n + 1] + energy[n];
	total = left[from];
	if (total <= 0.0)
	{
		free(left);
		return 0.0f;
	}
	top = (float)(10.0 * log10(left[from] / total)) - 5.0f;
	for (n = from; n < frames; n++)
	{
		float level = (float)(10.0 * log10(fmax(left[n], 1e-30) / total));

		if (!start && level <= top)
			start = n;
		if (level <= top - span)
		{
			end = n;
			break;
		}
	}
	free(left);
	return start && end > start ? 60.0f / span * (float)(end - start) / OUTPUT_RATE : 0.0f;
}

/* S5: the other room's tail decays as its room (within 10%), and with the
listener's room before it the sound decays in two slopes */
/* inhouse: the listener's room's tail gives back the energy sent to it
(acoustic_room_diffuse_ratio's share is its level), whatever its decay */
static int room_tail_checks(void)
{
	static const float decays[4] = { 0.4f, 1.0f, 2.0f, 4.0f };
	int failures = 0, n;

	for (n = 0; n < 4; n++)
	{
		unsigned long frames = (unsigned long)(decays[n] * 2.5f * OUTPUT_RATE), done, k;
		double energy = 0.0;
		int speaker;

		memset(&room_tail, 0, sizeof(room_tail));
		memset(&room_lines, 0, sizeof(room_lines));
		memset(echo_bus, 0, sizeof(echo_bus));
		for (done = 0; done < frames; done += 256)
		{
			unsigned long chunk = frames - done < 256 ? frames - done : 256;

			if (!done)
			{
				room_tail.send[0] = 1.0f;
				room_tail.sent = TRUE;
				room_tail.weight = 1.0f;
				room_tail.log_decay = logf(decays[n]);
				room_tail.log_decay_hf = 0.0f;
			}
			tail_run(&room_tail, chunk, TRUE);
			for (speaker = 0; speaker < ECHO_SPEAKERS; speaker++)
				for (k = 0; k < chunk; k++)
					energy += (double)echo_bus[speaker][k] * echo_bus[speaker][k];
			memset(echo_bus, 0, sizeof(echo_bus));
		}
		printf("the listener's room's tail, %.1f s: %.2f dB of the energy sent\n", decays[n], 10.0 * log10(energy));
		if (fabs(10.0 * log10(energy)) > 1.0)
		{
			printf("FAILED: the room's tail's level\n");
			failures++;
		}
	}
	memset(&room_tail, 0, sizeof(room_tail));
		memset(&room_lines, 0, sizeof(room_lines));
	memset(echo_bus, 0, sizeof(echo_bus));
	/* (r9: no flutter: a 3 s tail heard from one direction, its envelope in 2
	ms blocks from 0.3 to 1.3 s, its smooth decay taken out, correlates with
	itself at no lag of 16 to 150 ms by more than 0.18; one line alone to a
	direction, undiffused, was 0.33 at its 40 ms, b40's small metal rooms) */
	{
		enum { FLUTTER_BLOCK = 96, FLUTTER_FIRST = 150, FLUTTER_BLOCKS = 500 };
		static float heard[(FLUTTER_FIRST + FLUTTER_BLOCKS) * FLUTTER_BLOCK];
		double envelope[FLUTTER_BLOCKS], mean = 0.0, slope = 0.0, middle = (FLUTTER_BLOCKS - 1) * 0.5, spread = 0.0, best = 0.0;
		unsigned long done, frames = (FLUTTER_FIRST + FLUTTER_BLOCKS) * FLUTTER_BLOCK;
		int lag, best_lag = 0, k;

		memset(&room_tail, 0, sizeof(room_tail));
		memset(&room_lines, 0, sizeof(room_lines));
		memset(echo_bus, 0, sizeof(echo_bus));
		for (done = 0; done < frames; done += 256)
		{
			unsigned long chunk = frames - done < 256 ? frames - done : 256, i;

			if (!done)
			{
				room_tail.send[0] = 1.0f;
				room_tail.sent = TRUE;
				room_tail.weight = 1.0f;
				room_tail.log_decay = logf(3.0f);
				room_tail.log_decay_hf = logf(0.6f);
			}
			tail_run(&room_tail, chunk, TRUE);
			for (i = 0; i < chunk; i++)
				heard[done + i] = echo_bus[0][i];
			memset(echo_bus, 0, sizeof(echo_bus));
		}
		for (n = 0; n < FLUTTER_BLOCKS; n++)
		{
			double sum = 1e-30;

			for (k = 0; k < FLUTTER_BLOCK; k++)
				sum += (double)heard[(FLUTTER_FIRST + n) * FLUTTER_BLOCK + k] * heard[(FLUTTER_FIRST + n) * FLUTTER_BLOCK + k];
			envelope[n] = log(sum);
			mean += envelope[n] / FLUTTER_BLOCKS;
		}
		for (n = 0; n < FLUTTER_BLOCKS; n++)
		{
			slope += (n - middle) * envelope[n];
			spread += (n - middle) * (n - middle);
		}
		slope /= spread;
		for (n = 0; n < FLUTTER_BLOCKS; n++)
			envelope[n] -= mean + slope * (n - middle);
		for (lag = 8; lag <= 75; lag++)
		{
			double together = 0.0, first = 0.0, second = 0.0, r;

			for (n = 0; n + lag < FLUTTER_BLOCKS; n++)
			{
				together += envelope[n] * envelope[n + lag];
				first += envelope[n] * envelope[n];
				second += envelope[n + lag] * envelope[n + lag];
			}
			r = together / sqrt(first * second + 1e-30);
			if (r > best)
			{
				best = r;
				best_lag = lag;
			}
		}
		printf("the listener's room's tail, 3 s: its envelope's flutter %.2f at %d ms\n", best, best_lag * 2);
		if (best > 0.18)
		{
			printf("FAILED: the room's tail flutters\n");
			failures++;
		}
	}
	memset(&room_tail, 0, sizeof(room_tail));
		memset(&room_lines, 0, sizeof(room_lines));
	memset(echo_bus, 0, sizeof(echo_bus));
	echo_bus_used = echo_bus_was_used = FALSE;
	return failures;
}

/* inhouse (survey #2): the room's tail sized to its room: a small room's
and a large one's give back the energy sent and decay as asked (within 15%),
and the small one's echoes are denser in its first 50 ms */
static int room_sized_checks(void)
{
	static const float paths[3] = { 2.5f, 8.5f, 25.0f };
	static float heard[2 * OUTPUT_RATE];
	int failures = 0, n;
	float dense[3];

	if (room_network_off())
		return 0;
	for (n = 0; n < 3; n++)
	{
		unsigned long frames = 2 * OUTPUT_RATE, done, k;
		static float energy[2 * OUTPUT_RATE];
		double total = 0.0, early = 0.0, early4 = 0.0;
		int speaker;
		float decay;

		memset(&room_tail, 0, sizeof(room_tail));
		memset(&room_lines, 0, sizeof(room_lines));
		memset(echo_bus, 0, sizeof(echo_bus));
		memset(energy, 0, sizeof(energy));
		for (done = 0; done < frames; done += 256)
		{
			unsigned long chunk = frames - done < 256 ? frames - done : 256;

			if (!done)
			{
				room_tail.send[0] = 1.0f;
				room_tail.sent = TRUE;
				room_tail.weight = 1.0f;
				room_tail.log_decay = logf(0.8f);
				room_tail.log_decay_hf = 0.0f;
				room_tail.log_path = logf(paths[n]);
			}
			tail_run(&room_tail, chunk, TRUE);
			for (k = 0; k < chunk; k++)
			{
				for (speaker = 0; speaker < ECHO_SPEAKERS; speaker++)
					energy[done + k] += echo_bus[speaker][k] * echo_bus[speaker][k];
				heard[done + k] = echo_bus[0][k];
			}
			memset(echo_bus, 0, sizeof(echo_bus));
		}
		for (k = 0; k < frames; k++)
			total += energy[k];
		/* (the density: the kurtosis's inverse over 0 to 50 ms, a noise's 1/3) */
		for (k = 0; k < OUTPUT_RATE / 20; k++)
		{
			early += (double)heard[k] * heard[k];
			early4 += (double)heard[k] * heard[k] * heard[k] * heard[k];
		}
		dense[n] = early4 > 0.0 ? (float)(early * early / (early4 * (OUTPUT_RATE / 20))) : 0.0f;
		decay = decay_fit(energy, frames, 0, 30.0f);
		printf("the room's tail, a %.1f m mean free path: %.2f dB of the energy sent, T30 %.2f s (asked 0.80), density %.2f\n",
			paths[n], 10.0 * log10(total), decay, dense[n]);
		if (fabs(10.0 * log10(total)) > 1.0 || fabsf(decay - 0.8f) > 0.12f)
		{
			printf("FAILED: the sized room tail's level or decay\n");
			failures++;
		}
	}
	if (dense[0] <= dense[2])
	{
		printf("FAILED: the small room's tail is no denser than the large one's\n");
		failures++;
	}
	memset(&room_tail, 0, sizeof(room_tail));
	memset(&room_lines, 0, sizeof(room_lines));
	memset(echo_bus, 0, sizeof(echo_bus));
	echo_bus_used = echo_bus_was_used = FALSE;
	return failures;
}

/* survey #8: the room's tail sent with a direction, half of it: that
direction heard most, the energy the same as all round */
static int room_direction_checks(void)
{
	double totals[2], facing = 0.0, others = 0.0;
	int failures = 0, n;

	if (room_network_off())
		return 0;
	for (n = 0; n < 2; n++)
	{
		unsigned long frames = OUTPUT_RATE, done, k;
		int speaker;

		memset(&room_tail, 0, sizeof(room_tail));
		memset(&room_lines, 0, sizeof(room_lines));
		memset(echo_bus, 0, sizeof(echo_bus));
		totals[n] = 0.0;
		for (done = 0; done < frames; done += 256)
		{
			unsigned long chunk = frames - done < 256 ? frames - done : 256;

			room_tail.sent = TRUE;
			room_tail.weight = 1.0f;
			room_tail.log_decay = logf(0.6f);
			room_tail.log_path = logf(8.0f);
			room_tail.direction[0] = n ? 0.5f : 0.0f;
			if (!done)
				room_tail.send[0] = 1.0f;
			tail_run(&room_tail, chunk, TRUE);
			for (k = 0; k < chunk; k++)
				for (speaker = 0; speaker < ECHO_SPEAKERS; speaker++)
				{
					double e = (double)echo_bus[speaker][k] * echo_bus[speaker][k];

					totals[n] += e;
					if (n && speaker == 0)
						facing += e;
					else if (n)
						others += e / 5.0;
				}
			memset(echo_bus, 0, sizeof(echo_bus));
		}
	}
	printf("the room's tail half from +x: %.2f dB against all round, +x %.1f dB over each other way\n",
		10.0 * log10(totals[1] / totals[0]), 10.0 * log10(facing / fmax(others, 1e-30)));
	if (fabs(10.0 * log10(totals[1] / totals[0])) > 0.5 || facing < 4.0 * others)
	{
		printf("FAILED: the directed room tail\n");
		failures++;
	}
	memset(&room_tail, 0, sizeof(room_tail));
	memset(&room_lines, 0, sizeof(room_lines));
	memset(echo_bus, 0, sizeof(echo_bus));
	echo_bus_used = echo_bus_was_used = FALSE;
	return failures;
}

static int coupled_checks(void)
{
	static const float decays[2] = { 1.0f, 3.0f };
	int failures = 0, n;

	for (n = 0; n < 2; n++)
	{
		unsigned long frames = (unsigned long)(decays[n] * 1.5f * OUTPUT_RATE), done, k;
		float *energy = calloc(frames, sizeof(float)), fitted;

		memset(&coupled, 0, sizeof(coupled));
		memset(echo_bus, 0, sizeof(echo_bus));
		for (done = 0; done < frames; done += 256)
		{
			unsigned long chunk = frames - done < 256 ? frames - done : 256;

			if (!done)
			{
				coupled.send[0] = 1.0f;
				coupled.sent = TRUE;
				coupled.weight = 1.0f;
				coupled.log_decay = logf(decays[n]);
				coupled.log_decay_hf = 0.0f; /* (its high band as its mid: the whole band fitted) */
				coupled.direction[2] = 1.0f;
			}
			coupled_run(chunk);
			for (k = 0; k < chunk; k++)
				energy[done + k] = echo_bus[4][k] * echo_bus[4][k];
			memset(echo_bus, 0, sizeof(echo_bus));
		}
		fitted = decay_fit(energy, frames, 0, 30.0f);
		printf("the other room's tail, set to %.1f s: decays in %.2f s\n", decays[n], fitted);
		if (fabsf(fitted / decays[n] - 1.0f) > 0.10f)
		{
			printf("FAILED: the other room's decay\n");
			failures++;
		}
		free(energy);
	}
	memset(&coupled, 0, sizeof(coupled));
	memset(echo_bus, 0, sizeof(echo_bus));
	echo_bus_used = echo_bus_was_used = FALSE;

	/* a short burst in the next room (3 s), heard in a small one (0.5 s):
	the first slope the listener's room, the last the other's */
	{
		unsigned long frames = OUTPUT_RATE * 4, done, m;
		float *output = calloc(frames * 2 + BLOCK * 2, sizeof(float)), *energy = calloc(frames, sizeof(float));
		float early[2], late[2];
		int with;

		for (with = 0; with < 2; with++)
		{
			struct sdl_stream *stream;
			struct voice_acoustic acoustic;

			hrtf_initialize();
			resampler_initialize();
			resampler_phases_initialize();
			environment = hall;
			environment.flDecayTime = 0.5f;
			environment_serial++;
			reverb_initialize();
			hrtf_enabled = FALSE;
			listener.rolloff_factor = 1.0f;
			listener.distance_factor = 3.048f;
			set3(listener.position, 0.0f, 0.0f, 0.0f);
			set3(listener.front, 0.0f, 0.0f, 1.0f);
			set3(listener.top, 0.0f, 1.0f, 0.0f);
			stream = voice_make(OUTPUT_RATE / 10);
			set3(stream->position, 0.0f, 0.0f, 2.0f);
			memcpy(stream->pending.position, stream->position, sizeof(stream->position));
			memset(&acoustic, 0, sizeof(acoustic));
			acoustic.on = TRUE;
			set3(acoustic.position, 0.0f, 0.0f, 2.0f);
			acoustic.direct = DSBVOLUME_MIN;
			acoustic.direct_hf = DSBVOLUME_MIN;
			acoustic.room = -600;
			acoustic.coupled_gain = with ? 0.03f : 0.0f;
			acoustic.coupled_decay = 3.0f;
			acoustic.coupled_decay_hf = 0.6f;
			dsound_sdl_stream_set_acoustic(&stream->object, &acoustic);
			if (with && !stream->echo)
				printf("FAILED: no tail without reflections\n");
			streams = stream;
			memset(output, 0, (frames * 2 + BLOCK * 2) * sizeof(float));
			for (done = 0; done < frames; done += BLOCK)
				mix(output + done * 2, BLOCK, TRUE);
			for (m = 0; m < frames; m++)
				energy[m] = output[m * 2] * output[m * 2] + output[m * 2 + 1] * output[m * 2 + 1];
			/* (after the burst: the first 15 dB, and from 25 dB down 20) */
			early[with] = decay_fit(energy, frames, OUTPUT_RATE / 10, 15.0f);
			{
				double *left = malloc((frames + 1) * sizeof(double));
				unsigned long from = 0;

				left[frames] = 0.0;
				for (m = frames; m-- > 0;)
					left[m] = left[m + 1] + energy[m];
				for (m = OUTPUT_RATE / 10; m < frames; m++)
				{
					if (left[m] < left[OUTPUT_RATE / 10] * 0.00316)
					{
						from = m;
						break;
					}
				}
				late[with] = from ? decay_fit(energy, frames, from, 20.0f) : 0.0f;
				free(left);
			}
			streams = NULL;
			free(stream->echo);
			free(stream->mixing[0].samples);
			free(stream);
			memset(&coupled, 0, sizeof(coupled));
		}
		printf("a burst in the next room (3 s) heard in a small one (0.5 s): without its tail, slopes of %.2f s "
			"then %.2f s; with it, %.2f s then %.2f s\n", early[0], late[0], early[1], late[1]);
		if (!(late[1] > 2.0f * early[1]) || !(late[1] > 1.5f * late[0]) || !(late[1] > 1.5f))
		{
			printf("FAILED: a double slope\n");
			failures++;
		}
		free(output);
		free(energy);
	}

	/* the listener's room shaped: half way (geometrically) from the game's
	decay to the room's */
	{
		const DSI3DL2LISTENER *shaped;
		float expected = sqrtf(1.49f * 3.0f);

		room_shape[0] = 3.0f;
		room_shape[1] = 1.5f;
		room_shape[2] = 0.0f;
		room_shape[3] = 0.5f;
		shaped = room_shaped(&hall);
		printf("the hall (1.49 s) shaped half way to a room of 3.0 s: %.2f s, high ratio %.2f\n",
			shaped->flDecayTime, shaped->flDecayHFRatio);
		if (fabsf(shaped->flDecayTime - expected) > 0.01f || shaped == &hall)
		{
			printf("FAILED: the shaped room\n");
			failures++;
		}
		memset(room_shape, 0, sizeof(room_shape));
		if (room_shaped(&hall) != &hall)
		{
			printf("FAILED: no shape, the game's room\n");
			failures++;
		}
	}
	return failures;
}
#endif

#ifdef NEAR_FIELD_DISTANCES
/* S6: the near table against a rigid sphere's series worked out
independently (scipy's spherical Bessel functions, 0.15, 0.25 and 0.5 m;
0, 90 and 180 degrees from the ear; 250 Hz, 3.7 kHz and 16.7 kHz) within
0.1 dB; at a meter the same as the far path; and the ears' difference for a
sound beside the head growing as it nears */
static int near_checks(void)
{
	static const int rows[3] = { 2, 6, 16 }, columns[3] = { 0, 18, 36 }, bands[3] = { 0, 4, HRTF_BANDS - 1 };
	static const float reference[3][3][3] = {
		{ { 8.99f, 6.74f, 6.78f }, { -2.18f, -4.81f, -8.25f }, { -5.38f, -6.69f, -9.90f } },
		{ { 4.03f, 2.92f, 2.94f }, { -0.81f, -2.21f, -3.83f }, { -3.00f, -3.58f, -5.17f } },
		{ { 1.22f, 0.87f, 0.87f }, { -0.17f, -0.64f, -1.11f }, { -1.05f, -1.21f, -1.73f } },
	};
	static const float meters[4] = { 0.15f, 0.25f, 0.5f, 0.9f };
	struct hrtf_parameters near, far;
	float worst = 0.0f, seam = 0.0f;
	int failures = 0, d, a, b, ear, band, n;
	double started = seconds_now();

	near_field_ready = FALSE;
	near_field_initialize();
	printf("the near table worked out in %.1f ms\n", 1000.0 * (seconds_now() - started));
	for (d = 0; d < 3; d++)
		for (a = 0; a < 3; a++)
			for (b = 0; b < 3; b++)
				worst = fmaxf(worst, fabsf(near_field_table[rows[d]][columns[a]][bands[b]] - reference[d][a][b]));
	printf("the near table against the sphere's series: within %.3f dB\n", worst);
	if (worst > 0.1f)
	{
		printf("FAILED: the near table\n");
		failures++;
	}
	/* every cell finite (at 250 Hz, 10 cm the series' recursions once
	overflowed: NaN there, and every sound within a meter, then the mix,
	silent), the nearest low cells as the series' (18 dB, its limit, on the
	ear's axis; -8.10 dB opposite it) */
	{
		int bad = 0;

		for (d = 0; d < NEAR_FIELD_DISTANCES; d++)
			for (a = 0; a < NEAR_FIELD_ANGLES; a++)
				for (b = 0; b < HRTF_BANDS; b++)
					bad += !isfinite(near_field_table[d][a][b]);
		printf("the near table: %d cells not finite; nearest at 250 Hz %.2f dB on the axis, %.2f dB opposite\n", bad,
			near_field_table[0][0][0], near_field_table[0][NEAR_FIELD_ANGLES - 1][0]);
		if (bad || fabsf(near_field_table[0][0][0] - 18.0f) > 0.1f ||
			fabsf(near_field_table[0][NEAR_FIELD_ANGLES - 1][0] + 8.10f) > 0.1f)
		{
			printf("FAILED: the near table's nearest cells\n");
			failures++;
		}
	}
	/* at a meter (in the game's units, 3.048 m each), 30 degrees right and
	20 up: the near path as the far */
	listener.distance_factor = 3.048f;
	{
		float distance = 1.0f / 3.048f, right = distance * 0.5f * 0.94f, up = distance * 0.342f,
			ahead = distance * 0.866f * 0.94f;

		hrtf_place_near(right, up, ahead, distance, 0.99999f, &near);
		hrtf_place(right, up, ahead, distance, FALSE, &far);
		for (ear = 0; ear < 2; ear++)
			for (band = 0; band < HRTF_BANDS; band++)
				seam = fmaxf(seam, fabsf(near.decibels[ear][band] - far.decibels[ear][band]));
		printf("at a meter, the near path against the far: within %.3f dB (delay %.0f / %.0f against %.0f / %.0f)\n",
			seam, near.delay[0], near.delay[1], far.delay[0], far.delay[1]);
		if (seam > 0.05f || near.delay[0] != far.delay[0] || near.delay[1] != far.delay[1])
		{
			printf("FAILED: the seam at a meter\n");
			failures++;
		}
	}
	/* a sound at the right ear's side: the ears' difference in the lowest
	band, near and as today */
	for (n = 0; n < 4; n++)
	{
		float distance = meters[n] / 3.048f;
		float near_difference, far_difference;

		hrtf_place_near(distance, 0.0f, 0.0f, distance, meters[n], &near);
		hrtf_place(distance, 0.0f, 0.0f, distance, FALSE, &far);
		near_difference = near.decibels[1][0] - near.decibels[0][0];
		far_difference = far.decibels[1][0] - far.decibels[0][0];
		printf("at %.2f m beside the head, 250 Hz: the ears %.1f dB apart near (%.1f dB at 8 kHz); %.1f dB today "
			"(%.1f dB)\n", meters[n], near_difference, near.decibels[1][6] - near.decibels[0][6], far_difference,
			far.decibels[1][6] - far.decibels[0][6]);
		if (n > 0 && !(near_difference > far_difference))
		{
			printf("FAILED: the ears' difference near\n");
			failures++;
		}
	}
	/* parallax: 30 cm away, 20 degrees right of ahead: each ear's own way
	(its level differs from the middle's in the band where the head shades
	most) */
	{
		float distance = 0.3f / 3.048f, right = distance * 0.342f, ahead = distance * 0.94f;

		hrtf_place_near(right, 0.0f, ahead, distance, 0.3f, &near);
		hrtf_place(right, 0.0f, ahead, distance, FALSE, &far);
		printf("30 cm away, 20 degrees right: 8 kHz left %.1f right %.1f dB near; %.1f / %.1f today\n",
			near.decibels[0][6], near.decibels[1][6], far.decibels[0][6], far.decibels[1][6]);
	}
	/* (cost: one voice's placement) */
	{
		double best = 1e9;
		int pass, k;
		volatile float sink = 0.0f;

		for (pass = 0; pass < 3; pass++)
		{
			started = seconds_now();
			for (k = 0; k < 100000; k++)
			{
				hrtf_place_near(0.05f + 1e-7f * k, 0.01f, 0.08f, 0.095f, 0.29f, &near);
				sink += near.decibels[0][0];
			}
			best = fmin(best, (seconds_now() - started) / 100000.0);
		}
		printf("a near placement: %.2f us (64 voices at 15 Hz: %.4f%% of a core)\n", 1e6 * best,
			100.0 * best * 64.0 * 15.0);
	}
	near_field_on = FALSE;
	return failures;
}
#endif

/* S5: a shoebox's decay as the rays find it, against Eyring's from its
size and walls (within 10%), each band; and a yard with no ceiling, its
opening a wall that takes everything (within 20%: its field is not
diffuse, Eyring's assumption) */
static void shoebox(struct acoustic_scene *scene, const float inside[2][3], const int materials[6])
{
	int face;

	memset(scene, 0, sizeof(*scene));
	for (face = 0; face < 6; face++)
	{
		float minimum[3], maximum[3];
		int axis = face / 2, axis2;

		for (axis2 = 0; axis2 < 3; axis2++)
		{
			minimum[axis2] = inside[0][axis2] - 0.2f;
			maximum[axis2] = inside[1][axis2] + 0.2f;
		}
		if (face % 2)
			minimum[axis] = inside[1][axis];
		else
			maximum[axis] = inside[0][axis];
		if (materials[face] >= 0)
			acoustic_scene_add_box(scene, minimum, maximum, materials[face]);
	}
	acoustic_scene_build(scene);
}

static int room_checks(void)
{
	static const float rooms[3][2][3] = {
		{ { 0.0f, 0.0f, 0.0f }, { 10.0f, 4.0f, 6.0f } },
		{ { 0.0f, 0.0f, 0.0f }, { 30.0f, 12.0f, 20.0f } },
		{ { 0.0f, 0.0f, 0.0f }, { 4.0f, 3.0f, 25.0f } },
	};
	static const int materials[3][6] = {
		{ ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_STONE },
		{ ACOUSTIC_METAL_THICK, ACOUSTIC_METAL_THICK, ACOUSTIC_STONE, ACOUSTIC_WOOD, ACOUSTIC_GLASS,
			ACOUSTIC_METAL_THIN },
		{ ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_WOOD, ACOUSTIC_STONE, ACOUSTIC_METAL_THIN, ACOUSTIC_METAL_THIN },
	};
	/* (the walls' energy reflectance, as acoustic.c's table: 1 - absorption) */
	static const float kept[ACOUSTIC_MATERIALS][ACOUSTIC_BANDS] = {
		{ 0.95f, 0.92f, 0.89f }, { 0.97f, 0.95f, 0.94f }, { 0.97f, 0.96f, 0.95f }, { 0.97f, 0.98f, 0.98f },
		{ 0.95f, 0.96f, 0.97f },
	};
	static const float air[ACOUSTIC_BANDS] = { 0.0006f, 0.0022f, 0.0175f };
	int failures = 0, n, band, face;

	acoustic_speed_of_sound = 343.0f;
	acoustic_reflection_range = 30.0f;
	for (n = 0; n < 4; n++)
	{
		struct acoustic_scene scene;
		struct acoustic_room room;
		const float (*inside)[3] = rooms[n < 3 ? n : 0];
		int open_yard[6] = { ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_STONE, -1, ACOUSTIC_STONE, ACOUSTIC_STONE };
		const int *walls = n < 3 ? materials[n] : open_yard;
		float point[3], size[3], volume, surface = 0.0f;
		double started;

		for (band = 0; band < 3; band++)
		{
			size[band] = inside[1][band] - inside[0][band];
			point[band] = inside[0][band] + size[band] * (0.31f + 0.07f * band);
		}
		volume = size[0] * size[1] * size[2];
		shoebox(&scene, inside, walls);
		started = seconds_now();
		acoustic_room_estimate(&scene, point, 256, 32, &room);
		printf("room %d (%.0f x %.0f x %.0f m%s): mean free path %.2f m, %.2f ms; decay", n, size[0],
			size[1], size[2], n == 3 ? ", no ceiling" : "", room.mean_free_path,
			1000.0 * (seconds_now() - started));
		for (band = 0; band < ACOUSTIC_BANDS; band++)
		{
			double absorbed = 0.0, eyring;

			surface = 0.0f;
			for (face = 0; face < 6; face++)
			{
				int axis = face / 2;
				float area = size[(axis + 1) % 3] * size[(axis + 2) % 3];

				surface += area;
				absorbed += area * (walls[face] < 0 ? 1.0f : 1.0f - kept[walls[face]][band]);
			}
			eyring = 0.161 * volume / (-surface * log(1.0 - absorbed / surface) + 4.0 * air[band] * volume);
			printf(" %s %.2f s (Eyring %.2f)", band == 0 ? "low" : band == 1 ? "mid" : "high", room.decay[band],
				eyring);
			if (n < 3 && fabs(room.decay[band] / eyring - 1.0) > 0.10)
			{
				printf(" FAILED");
				failures++;
			}
			if (n == 3 && fabs(room.decay[band] / eyring - 1.0) > 0.20)
			{
				printf(" FAILED (open)");
				failures++;
			}
		}
		printf(" [4V/S %.2f, escaped %.4f, absorbed mid %.4f]\n", 4.0f * volume / surface, room.open,
			room.absorption[1]);
		/* (inhouse: the listener's room traced as the game does it, 256 rays of
		6 bounces, its T30 by band against Eyring's, within 15%; its EDT and
		C50 beside, and C50 of a pure exponential decay of that T30) */
		{
			static const float traced_air[ACOUSTIC_BANDS] = { 0.00273f / 4.3429448f, 0.00989f / 4.3429448f,
				0.04424f / 4.3429448f };
			/* (the tracer's walls: Steam's absorption presets, round 7 step 6) */
			static const float steam_kept[ACOUSTIC_MATERIALS][ACOUSTIC_BANDS] = {
				{ 0.95f, 0.93f, 0.92f }, { 0.80f, 0.93f, 0.94f }, { 0.80f, 0.93f, 0.94f }, { 0.94f, 0.97f, 0.98f },
				{ 0.89f, 0.93f, 0.94f },
			};
			struct acoustic_room traced;

			started = seconds_now();
			acoustic_room_trace(&scene, point, 256, 6, (unsigned long)n, &traced);
			printf("  traced (256 x 6, %.2f ms):", 1000.0 * (seconds_now() - started));
			for (band = 0; band < ACOUSTIC_BANDS; band++)
			{
				double absorbed = 0.0, eyring, ideal;

				for (face = 0; face < 6; face++)
				{
					int axis = face / 2;
					float area = size[(axis + 1) % 3] * size[(axis + 2) % 3];

					absorbed += area * (walls[face] < 0 ? 1.0f : 1.0f - steam_kept[walls[face]][band]);
				}
				/* (the air as the tracer has it: acoustic_air's, 5 kHz the high band) */
				eyring = 0.161 * volume / (-surface * log(1.0 - absorbed / surface) + 4.0 * traced_air[band] * volume);
				ideal = traced.decay[band] > 0.0f ? 10.0 * log10(exp(13.8155106 * 0.05 / traced.decay[band]) - 1.0) :
					0.0;
				printf(" %s T30 %.2f EDT %.2f C50 %.1f (exp %.1f) [Eyring %.2f]", band == 0 ? "low" :
					band == 1 ? "mid" : "high", traced.decay[band], traced.edt[band], traced.c50[band], ideal, eyring);
				if (n < 3 && fabs(traced.decay[band] / eyring - 1.0) > 0.15)
				{
					printf(" FAILED");
					failures++;
				}
			}
			printf("\n");
		}
		acoustic_scene_dispose(&scene);
	}
	return failures;
}

/* the map's air: ISO 9613-1 gives air_decibels' own figures at 20 C and
50%, damper or colder air absorbs as the standard's tables do, and only
inhouse hears it */
/* r9 inhouse: a sky (ACOUSTIC_OPEN: the collision's surfaces of no material,
and invisible ones) is an opening: a yard under it traces and estimates as
one with nothing over it (within 10%: that one keeps its walls' rims over the
lid's line), its energy gone (c10's sky lid, 44 units up, had outdoors heard
as a 4 s room); with stone over it the yard rings longer; and elsewhere
("enhanced") the sky is still the stone it was */
/* inhouse (survey #3): a cluster's bake is steadier than a room heard from
one point: the metal room's and the hall's from several points on the
floor, against 128-ray estimates from six points in each (the game's S5);
the bake's mid decay within the points' spread and within 10% of a 4096-ray
estimate from the middle, from four points at least; its key the same for
the same scene, another for another */
static int bake_checks(void)
{
	static const char *names[2] = { "metal room", "stone hall" };
	struct acoustic_scene *scenes[2] = { &metal_room, &fire_hall };
	int failures = 0, n, k;

	for (n = 0; n < 2; n++)
	{
		const struct acoustic_cluster *box = &scenes[n]->clusters[0];
		struct acoustic_room baked, one;
		float least = 1e9f, most = 0.0f, middle[3];
		double started = seconds_now();
		int points = acoustic_room_bake(scenes[n], 0, ACOUSTIC_BAKE_RAYS, 16, &baked);
		double took = 1000.0 * (seconds_now() - started);

		for (k = 0; k < 6; k++)
		{
			float point[3];

			point[0] = box->minimum[0] + (0.15f + 0.14f * k) * (box->maximum[0] - box->minimum[0]);
			point[1] = EAR_HEIGHT;
			point[2] = box->minimum[2] + (0.85f - 0.13f * k) * (box->maximum[2] - box->minimum[2]);
			acoustic_room_estimate(scenes[n], point, 128, 16, &one);
			least = fminf(least, one.decay[1]);
			most = fmaxf(most, one.decay[1]);
		}
		for (k = 0; k < 3; k++)
			middle[k] = 0.5f * (box->minimum[k] + box->maximum[k]);
		middle[1] = EAR_HEIGHT;
		acoustic_room_estimate(scenes[n], middle, 4096, 16, &one);
		printf("the %s's bake: %d points, mid decay %.2f s (128-ray points %.2f to %.2f; 4096 rays %.2f), "
			"mean free path %.2f, %.0f ms\n", names[n], points, baked.decay[1], least, most, one.decay[1],
			baked.mean_free_path, took);
		if (points < 4 || baked.decay[1] < least * 0.97f || baked.decay[1] > most * 1.03f ||
			fabsf(baked.decay[1] / one.decay[1] - 1.0f) > 0.10f)
		{
			printf("FAILED: the bake\n");
			failures++;
		}
	}
	if (acoustic_bake_key(&metal_room) != acoustic_bake_key(&metal_room) ||
		acoustic_bake_key(&metal_room) == acoustic_bake_key(&fire_hall))
	{
		printf("FAILED: the bake's key\n");
		failures++;
	}
	return failures;
}

/* survey #10: furnishing shortens a room's decay by its share of the
absorption area, at most by half, and leaves a bare room as it is */
static int furnish_checks(void)
{
	struct acoustic_room bare, furnished, empty, crowded;
	float area[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f }, none[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };
	float huge[ACOUSTIC_BANDS] = { 1e6f, 1e6f, 1e6f }, capped[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };
	int failures = 0, n, band;

	for (n = 0; n < 6; n++)
		acoustic_furnish_add(furnished_crates[n], area);
	acoustic_furnish_add(5.0f, capped);
	if (fabsf(area[1] - 6.0f * 3.25f * acoustic_furnish_absorption[1]) > 1e-3f ||
		fabsf(capped[1] - 6.0f * ACOUSTIC_FURNISH_RADIUS * ACOUSTIC_FURNISH_RADIUS * acoustic_furnish_absorption[1]) > 1e-3f)
	{
		printf("FAILED: the furnishing's area (%.2f, capped %.2f)\n", area[1], capped[1]);
		failures++;
	}
	float speed = acoustic_speed_of_sound;

	/* (the game's units: the room 8 x 3.5 x 6 m) */
	acoustic_speed_of_sound = 112.5f;
	acoustic_room_bake(&metal_room, 0, ACOUSTIC_BAKE_RAYS, 16, &bare);
	acoustic_speed_of_sound = speed;
	furnished = empty = crowded = bare;
	acoustic_room_furnish(&furnished, area);
	acoustic_room_furnish(&empty, none);
	acoustic_room_furnish(&crowded, huge);
	printf("the metal room furnished: mid decay %.2f -> %.2f s (area %.1f -> %.1f m2, loss a bounce %.3f -> %.3f); "
		"crowded %.2f s\n", bare.decay[1], furnished.decay[1], bare.absorption_area, furnished.absorption_area,
		bare.absorption[1], furnished.absorption[1], crowded.decay[1]);
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float share = 0.161f * bare.volume / bare.decay[band];

		share /= share + fminf(area[band], share);
		if (fabsf(furnished.decay[band] / bare.decay[band] - share) > 1e-3f ||
			fabsf(furnished.edt[band] / bare.edt[band] - share) > 1e-3f || furnished.absorption[band] <= bare.absorption[band] ||
			empty.decay[band] != bare.decay[band] || fabsf(crowded.decay[band] / bare.decay[band] - 0.5f) > 1e-3f)
		{
			printf("FAILED: the furnished room, band %d\n", band);
			failures++;
		}
	}
	if (furnished.absorption_area <= bare.absorption_area || furnished.decay[1] > 0.9f * bare.decay[1])
	{
		printf("FAILED: the furnished room's level and decay\n");
		failures++;
	}
	return failures;
}

/* survey #13: a wall's thickness measured through it, and the mass law
and coincidence on its transmission */
static int thickness_checks(void)
{
	struct acoustic_scene wall;
	float minimum[3] = { -0.1f, 0.0f, -2.0f }, maximum[3] = { 0.1f, 1.0f, 2.0f }, speed = acoustic_speed_of_sound;
	float through = 0.0f, high, mid;
	int failures = 0, n, found = 0;

	acoustic_speed_of_sound = 112.5f;
	memset(&wall, 0, sizeof(wall));
	acoustic_scene_add_box(&wall, minimum, maximum, ACOUSTIC_STONE);
	acoustic_scene_build(&wall);
	acoustic_speed_of_sound = speed;
	for (n = 0; n < wall.triangle_count; n++)
	{
		if (fabsf(wall.triangles[n].normal[0]) > 0.9f && wall.thickness)
		{
			through += wall.thickness[n];
			found++;
		}
	}
	through = found ? through / found : 0.0f;
	high = acoustic_thickness_factor(ACOUSTIC_GLASS, 0.003f, 0.006f, 2);
	mid = acoustic_thickness_factor(ACOUSTIC_GLASS, 0.003f, 0.006f, 1);
	printf("a stone wall 0.2 units thick measured %.3f m through; 3 mm glass by 6 mm's: mid x%.2f, high x%.2f\n",
		through, mid, high);
	if (found != 4 || fabsf(through - 0.2f * 3.048f) > 0.01f)
	{
		printf("FAILED: the wall's thickness\n");
		failures++;
	}
	if (acoustic_thickness_factor(ACOUSTIC_STONE, 0.0f, 0.5f, 1) != 1.0f ||
		fabsf(acoustic_thickness_factor(ACOUSTIC_STONE, 0.5f, 0.5f, 1) - 1.0f) > 1e-5f ||
		fabsf(acoustic_thickness_factor(ACOUSTIC_STONE, 1.0f, 0.5f, 1) - 0.5f) > 1e-5f ||
		fabsf(acoustic_thickness_factor(ACOUSTIC_STONE, 3.0f, 0.5f, 1) - 0.5f) > 1e-5f ||
		fabsf(acoustic_thickness_factor(ACOUSTIC_STONE, 0.25f, 0.5f, 0) - 2.0f) > 1e-5f ||
		fabsf(acoustic_thickness_factor(ACOUSTIC_GLASS, 0.006f, 0.006f, 1) - 1.0f) > 1e-5f ||
		fabsf(high - 2.0f * 1.41f) > 1e-3f || fabsf(mid - 2.0f / 1.41f) > 1e-3f)
	{
		printf("FAILED: the thickness's factor\n");
		failures++;
	}
	acoustic_scene_dispose(&wall);
	return failures;
}

/* survey #8: a room open at one end leaves by it; a closed one's tail
stays all round */
static int opening_checks(void)
{
	struct acoustic_scene room, shut;
	float minimum[3] = { -2.95f, 0.0f, -1.97f }, maximum[3] = { 2.95f, 1.97f, 1.97f }, centre[3] = { 0.0f, EAR_HEIGHT, 0.0f };
	float way[3], none[3];
	struct acoustic_room heard;
	int failures = 0;

	box_room_sides(&room, minimum, maximum, ACOUSTIC_STONE, 0x3Du);
	box_room_sides(&shut, minimum, maximum, ACOUSTIC_STONE, 0x3Fu);
	acoustic_room_estimate(&room, centre, 2048, 16, &heard);
	acoustic_room_tail_direction(&heard, way);
	printf("a room open at its +x end: opening %.2f %.2f %.2f (open %.2f), its tail's share that way %.2f\n",
		heard.opening[0], heard.opening[1], heard.opening[2], heard.open, sqrtf(dot(way, way)));
	if (heard.opening[0] < 0.5f || fabsf(heard.opening[1]) > 0.25f || fabsf(heard.opening[2]) > 0.25f ||
		sqrtf(dot(way, way)) < 0.05f || sqrtf(dot(way, way)) > ACOUSTIC_DIRECTION_MOST + 1e-5f)
	{
		printf("FAILED: the open room's opening\n");
		failures++;
	}
	acoustic_room_estimate(&shut, centre, 2048, 16, &heard);
	acoustic_room_tail_direction(&heard, none);
	printf("the same room closed: its tail's share any way %.4f (open %.4f)%c", sqrtf(dot(none, none)), heard.open, 10);
	if (sqrtf(dot(none, none)) > 0.01f)
	{
		printf("FAILED: a closed room's tail has a direction\n");
		failures++;
	}
	acoustic_scene_dispose(&room);
	acoustic_scene_dispose(&shut);
	return failures;
}

static int sky_checks(void)
{
	static const float yard[2][3] = { { 0.0f, 0.0f, 0.0f }, { 30.0f, 20.0f, 8.0f } };
	static const int lids[3] = { ACOUSTIC_OPEN, -1, ACOUSTIC_STONE };
	struct acoustic_room traced[3], estimated[3], enhanced[2];
	float point[3] = { 9.3f, 7.4f, 1.6f };
	int failures = 0, n, band, saved = acoustic_inhouse;

	acoustic_speed_of_sound = 343.0f;
	for (n = 0; n < 3; n++)
	{
		struct acoustic_scene scene;
		int walls[6] = { ACOUSTIC_METAL_THICK, ACOUSTIC_METAL_THICK, ACOUSTIC_STONE, ACOUSTIC_STONE, ACOUSTIC_STONE,
			lids[n] };

		shoebox(&scene, yard, walls);
		acoustic_inhouse = 1;
		acoustic_room_trace(&scene, point, 256, 6, 7, &traced[n]);
		acoustic_room_estimate(&scene, point, 128, 16, &estimated[n]);
		if (n != 1)
		{
			acoustic_inhouse = 0;
			acoustic_room_estimate(&scene, point, 128, 16, &enhanced[n / 2]);
		}
		acoustic_scene_dispose(&scene);
	}
	acoustic_inhouse = saved;
	for (n = 0; n < 3; n++)
	{
		printf("sky: yard under %s: traced T30 %.2f %.2f %.2f open %.2f | estimate %.2f %.2f %.2f open %.2f\n",
			n == 0 ? "the sky" : n == 1 ? "nothing" : "stone", traced[n].decay[0], traced[n].decay[1],
			traced[n].decay[2], traced[n].open, estimated[n].decay[0], estimated[n].decay[1], estimated[n].decay[2],
			estimated[n].open);
	}
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		if (fabsf(traced[0].decay[band] - traced[1].decay[band]) > 0.10f * traced[1].decay[band] ||
			fabsf(estimated[0].decay[band] - estimated[1].decay[band]) > 0.10f * estimated[1].decay[band])
		{
			printf("FAILED: the sky not an opening (band %d)\n", band);
			failures++;
		}
		if (traced[2].decay[band] < 1.5f * traced[0].decay[band])
		{
			printf("FAILED: a stone lid no longer than the sky (band %d)\n", band);
			failures++;
		}
		if (enhanced[0].decay[band] != enhanced[1].decay[band])
		{
			printf("FAILED: the sky not stone in \"enhanced\" (band %d)\n", band);
			failures++;
		}
	}
	if (traced[0].open < 0.3f || estimated[0].open < 0.3f)
	{
		printf("FAILED: the sky's yard not open\n");
		failures++;
	}
	/* (survey #1: the openness gate: the open yard's tail half gone (a
	courtyard keeps some), open ground's all, the stone-lidded one's kept whole; the sky's flag opens a half-open place
	further, a weather polyhedron's shelter closes it) */
	{
		float open_gate = acoustic_room_openness(estimated[0].open, -1, 0);
		float shut_gate = acoustic_room_openness(estimated[2].open, -1, 0);
		float area = 100.0f, decay = 2.0f, half = acoustic_room_openness(0.5f, -1, 0);

		printf("sky: openness gate: open yard %.2f (open %.2f), stone lid %.2f (open %.2f); at 0.5 open %.2f, "
			"with the sky %.2f, sheltered %.2f\n", open_gate, estimated[0].open, shut_gate, estimated[2].open, half,
			acoustic_room_openness(0.5f, 1, 0), acoustic_room_openness(0.5f, 1, 1));
		if (open_gate < 0.3f || open_gate > 0.7f || shut_gate > 0.05f || acoustic_room_openness(0.67f, -1, 0) < 0.99f)
		{
			printf("FAILED: the openness gate (open yard %.2f, stone lid %.2f)\n", open_gate, shut_gate);
			failures++;
		}
		if (!(acoustic_room_openness(0.5f, 1, 0) > half && acoustic_room_openness(0.5f, 1, 1) < half))
		{
			printf("FAILED: the sky's flag or the shelter not heard in the gate\n");
			failures++;
		}
		acoustic_room_open_tail(0.0f, &area, &decay);
		if (area != 100.0f || decay != 2.0f)
		{
			printf("FAILED: a closed room's tail gated\n");
			failures++;
		}
		acoustic_room_open_tail(0.5f, &area, &decay);
		if (fabsf(area - 400.0f) > 0.1f || fabsf(decay - 1.5f) > 1e-3f)
		{
			printf("FAILED: the half-gated tail (area %.1f, decay %.2f)\n", area, decay);
			failures++;
		}
		acoustic_room_open_tail(1.0f, &area, &decay);
		if (area != 0.0f || acoustic_room_open_echo(1.0f, 0.05f, 0.4f) != 0.4f ||
			fabsf(acoustic_room_open_echo(1.0f, 0.2f, 0.4f) - 0.6f) > 1e-6f)
		{
			printf("FAILED: the open place's tail or its far echoes\n");
			failures++;
		}
	}
	return failures;
}

static int air_checks(void)
{
	static const float frequencies[ACOUSTIC_BANDS] = { 500.0f, 2000.0f, 5000.0f };
	static const float standard[ACOUSTIC_BANDS] = { 0.00273f, 0.00989f, 0.04424f };
	float before[ACOUSTIC_BANDS], after[ACOUSTIC_BANDS], distance = 100.0f / (343.0f / acoustic_speed_of_sound);
	int failures = 0, band, inhouse = acoustic_inhouse;

	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float decibels = acoustic_air_decibels(frequencies[band], 20.0f, 50.0f);

		if (fabsf(decibels / standard[band] - 1.0f) > 0.03f)
		{
			printf("air: %.0f Hz at 20 C, 50%%: %.5f dB/m, the table %.5f\n", frequencies[band], decibels, standard[band]);
			failures++;
		}
	}
	/* (ISO 9613-2's table 2: 2 kHz, 10 C, 70%: 9.7 dB/km; 20 C, 70%: 9.0 dB/km) */
	if (fabsf(acoustic_air_decibels(2000.0f, 10.0f, 70.0f) - 0.0097f) > 0.0005f ||
		fabsf(acoustic_air_decibels(2000.0f, 20.0f, 70.0f) - 0.0090f) > 0.0005f)
	{
		printf("air: 2 kHz %.4f dB/m at 10 C 70%%, %.4f at 20 C 70%%\n", acoustic_air_decibels(2000.0f, 10.0f, 70.0f),
			acoustic_air_decibels(2000.0f, 20.0f, 70.0f));
		failures++;
	}
	acoustic_set_air(-5.0f, 70.0f);
	acoustic_inhouse = 0;
	acoustic_air(distance, before);
	acoustic_inhouse = 1;
	acoustic_air(distance, after);
	acoustic_set_air(0.0f, 0.0f);
	acoustic_inhouse = inhouse;
	if (fabsf(before[2] - powf(10.0f, -standard[2] * 100.0f / 20.0f)) > 1e-5f || fabsf(after[2] - before[2]) < 1e-4f)
	{
		printf("air: 100 m at 5 kHz, %.4f not inhouse, %.4f inhouse in -5 C 70%%\n", before[2], after[2]);
		failures++;
	}
	return failures;
}

static int checks(void)
{
	int failures = 0, n;
	struct acoustic_scene big;
	struct acoustic_path path;

	/* the hierarchy finds what trying every triangle finds */
	memset(&big, 0, sizeof(big));
	random_state = 11;
	for (n = 0; n < 400; n++)
	{
		float minimum[3], maximum[3];
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			minimum[axis] = (float)(10.0 * random_uniform());
			maximum[axis] = minimum[axis] + (float)(0.2 + 0.6 * fabs(random_uniform()));
		}
		acoustic_scene_add_box(&big, minimum, maximum, n % ACOUSTIC_MATERIALS);
	}
	acoustic_scene_build(&big);
	{
		int mismatches = 0, total = 0;

		for (n = 0; n < 20000; n++)
		{
			float from[3], to[3];
			int axis, fast, slow;

			for (axis = 0; axis < 3; axis++)
			{
				from[axis] = (float)(11.0 * random_uniform());
				to[axis] = (float)(11.0 * random_uniform());
			}
			fast = acoustic_segment(&big, from, to, 0, NULL);
			slow = acoustic_segment_brute(&big, from, to);
			mismatches += fast != slow;
			total += slow;
		}
		printf("hierarchy: %d of 20000 segments differ from every triangle tried (%d surfaces crossed)\n", mismatches, total);
		failures += mismatches != 0;
	}
	acoustic_scene_dispose(&big);
	scenes_build();
	/* stone darker than every other material in every band */
	{
		float listener_at[3] = { -0.6f, EAR_HEIGHT, -1.6f }, source_at[3] = { 0.6f, EAR_HEIGHT, -1.6f };
		float through[ACOUSTIC_MATERIALS][ACOUSTIC_BANDS];
		int band;

		for (n = 0; n < ACOUSTIC_MATERIALS; n++)
		{
			acoustic_propagate(&panels[n], source_at, SOURCE_RADIUS, listener_at, &path);
			memcpy(through[n], path.gain, sizeof(through[n]));
			printf("through %-11s %6.1f %6.1f %6.1f dB (low, mid, high)\n", acoustic_materials[panel_order[n]].name,
				decibels(path.gain[0]), decibels(path.gain[1]), decibels(path.gain[2]));
		}
		for (n = 1; n < ACOUSTIC_MATERIALS; n++)
		{
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				failures += through[n][band] <= through[0][band];
		}
	}
	/* behind the wall, heard from the doorway */
	{
		float listener_at[3] = { -1.2f, EAR_HEIGHT, -1.0f }, source_at[3] = { 1.2f, EAR_HEIGHT, -1.0f };
		float door[3] = { 0.0f, EAR_HEIGHT, 1.4f }, toward[3], degrees, obstruction, occlusion;

		acoustic_propagate(&rooms_open, source_at, SOURCE_RADIUS, listener_at, &path);
		subtract(door, listener_at, toward);
		normalize(toward);
		degrees = acosf(fminf(1.0f, dot(toward, path.arrival))) * 57.2957795f;
		acoustic_xbox_obstruction(&rooms_open, source_at, listener_at, &obstruction, &occlusion);
		printf("behind the wall: heard %.0f degrees from the doorway (%.0f from the sound), %.1f %.1f %.1f dB; "
			"the Xbox's obstruction %.2f occlusion %.2f\n", degrees,
			acosf(fminf(1.0f, path.arrival[0])) * 57.2957795f, decibels(path.gain[0]), decibels(path.gain[1]),
			decibels(path.gain[2]), obstruction, occlusion);
		failures += degrees > 10.0f;
	}
	/* in plain sight: as the Xbox */
	{
		struct moment moment;
		float obstruction, occlusion;

		scene_at(SCENE_CLEAR, 0.0, &moment);
		acoustic_propagate(moment.scene, moment.source, SOURCE_RADIUS, moment.listener, &path);
		acoustic_xbox_obstruction(moment.scene, moment.source, moment.listener, &obstruction, &occlusion);
		printf("in plain sight: %.3f %.3f %.3f (1 is the Xbox's), the Xbox's obstruction %.2f\n", path.gain[0],
			path.gain[1], path.gain[2], obstruction);
		failures += path.gain[0] != 1.0f || path.gain[2] != 1.0f || obstruction != 0.0f;
	}
	/* round the corner a centimetre at a time: the largest step in level
	every 10 cm, raw and as the Xbox's I3DL2 levels */
	{
		float worst = 0.0f, worst_xbox = 0.0f, previous = 0.0f, previous_xbox = 0.0f;
		float source_at[3] = { 3.5f, EAR_HEIGHT, 4.0f };
		int step;

		for (step = 0; step <= 300; step++)
		{
			float listener_at[3] = { 2.0f + step * 0.00328f, EAR_HEIGHT, 0.5f }, obstruction, occlusion, level, level_xbox;

			acoustic_propagate(&corridor, source_at, SOURCE_RADIUS, listener_at, &path);
			acoustic_xbox_obstruction(&corridor, source_at, listener_at, &obstruction, &occlusion);
			level = decibels(path.gain[2]);
			level_xbox = (volume_from_gain(1.0f - obstruction) + volume_from_gain(1.0f - occlusion)) / 100.0f;
			if (step >= 10 && step % 10 == 0)
			{
				worst = fmaxf(worst, fabsf(level - previous));
				worst_xbox = fmaxf(worst_xbox, fabsf(level_xbox - previous_xbox));
			}
			if (step % 10 == 0)
			{
				previous = level;
				previous_xbox = level_xbox;
			}
		}
		printf("round the corner: the high band's largest step every 10 cm %.1f dB (before smoothing); "
			"the Xbox's %.1f dB at once\n", worst, worst_xbox);
	}
	/* S4: in a shoebox (6 x 3 x 4 m inside, stone slabs), the six first
	order reflections, each as its image source gives it */
	{
		static const float inside[2][3] = { { 0.0f, 0.0f, 0.0f }, { 6.0f, 3.0f, 4.0f } };
		struct acoustic_scene room;
		struct acoustic_reflection found[ACOUSTIC_REFLECTIONS];
		float source_at[3] = { 1.5f, 1.2f, 1.0f }, listener_at[3] = { 4.0f, 1.7f, 2.5f };
		int count, face, matched = 0;

		memset(&room, 0, sizeof(room));
		for (face = 0; face < 6; face++)
		{
			float minimum[3], maximum[3];
			int axis = face / 2, axis2;

			for (axis2 = 0; axis2 < 3; axis2++)
			{
				minimum[axis2] = inside[0][axis2] - 0.2f;
				maximum[axis2] = inside[1][axis2] + 0.2f;
			}
			if (face % 2)
				minimum[axis] = inside[1][axis];
			else
				maximum[axis] = inside[0][axis];
			acoustic_scene_add_box(&room, minimum, maximum, ACOUSTIC_STONE);
		}
		acoustic_scene_build(&room);
		count = acoustic_early_reflections(&room, source_at, listener_at, found, ACOUSTIC_REFLECTIONS);
		for (face = 0; face < 6; face++)
		{
			int axis = face / 2, k;
			float image[3], length = 0.0f, direct = 0.0f, delay;

			memcpy(image, source_at, sizeof(image));
			image[axis] = 2.0f * inside[face % 2][axis] - source_at[axis];
			for (k = 0; k < 3; k++)
			{
				length += (image[k] - listener_at[k]) * (image[k] - listener_at[k]);
				direct += (source_at[k] - listener_at[k]) * (source_at[k] - listener_at[k]);
			}
			delay = (sqrtf(length) - sqrtf(direct)) / 343.0f;
			for (k = 0; k < count; k++)
			{
				if (fabsf(found[k].delay - delay) < 1.0e-4f &&
					fabsf(found[k].gain[0] - sqrtf(direct / length) * 0.95f) < 1.0e-3f)
				{
					matched++;
					break;
				}
			}
		}
		printf("shoebox: %d reflections found, %d of 6 as their image sources\n", count, matched);
		if (count != 6 || matched != 6)
		{
			printf("FAILED: the shoebox's first order reflections\n");
			failures++;
		}
		/* (none from outside the room: the source behind a wall) */
		{
			float outside_at[3] = { -3.0f, 1.2f, 1.0f };

			count = acoustic_early_reflections(&room, outside_at, listener_at, found, ACOUSTIC_REFLECTIONS);
			printf("shoebox, source outside: %d reflections\n", count);
			if (count)
			{
				printf("FAILED: a reflection of a source outside the room\n");
				failures++;
			}
		}
		acoustic_scene_dispose(&room);
	}
#if defined(ECHO_FRAMES) && defined(HAVE_ACOUSTIC_SETTER)
	failures += echo_checks();
#endif
	failures += room_checks();
	failures += sky_checks();
	failures += bake_checks();
	failures += furnish_checks();
	failures += thickness_checks();
	failures += opening_checks();
	failures += air_checks();
#if defined(COUPLED_LINES) && defined(HAVE_ACOUSTIC_SETTER)
	failures += coupled_checks();
	failures += room_tail_checks();
	failures += room_sized_checks();
	failures += room_direction_checks();
#endif
#ifdef NEAR_FIELD_DISTANCES
	failures += near_checks();
#endif
	printf(failures ? "FAILED %d\n" : "all checks pass\n", failures);
	return failures != 0;
}

/* ---------- the cost */

static double seconds_now(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + now.tv_nsec * 1e-9;
}

/* the configurations the bench tries: adaptive rays, and a voice updated
every so many ticks (staggered, its smoothing over the longer step) */
struct bench_config
{
	const char *name;
	int adaptive, every;
};

static const struct bench_config bench_configs[] = {
	{ "16 rays, 30 Hz", 0, 1 }, { "adaptive, 30 Hz", 1, 1 }, { "16 rays, 15 Hz", 0, 2 }, { "adaptive, 15 Hz", 1, 2 },
	{ "adaptive, 10 Hz", 1, 3 } };
#define BENCH_CONFIGS (int)(sizeof(bench_configs) / sizeof(bench_configs[0]))

static void bench_scene(const char *name, const struct acoustic_scene *scene, const float *low, const float *high)
{
	int voices = 64, ticks = 300, t, v, c;
	static struct acoustic_voice states[64];
	struct acoustic_path path;
	double start, elapsed, xbox_elapsed;
	float obstruction, occlusion;

	for (c = 0; c < BENCH_CONFIGS; c++)
	{
		memset(states, 0, sizeof(states));
		acoustic_adaptive_rays = bench_configs[c].adaptive;
		acoustic_rays_traced = 0;
		random_state = 5;
		start = seconds_now();
		for (t = 0; t < ticks; t++)
		{
			for (v = 0; v < voices; v++)
			{
				float source[3], listener_at[3];
				int axis;

				for (axis = 0; axis < 3; axis++)
				{
					source[axis] = low[axis] + (high[axis] - low[axis]) * (float)(0.5 + 0.5 * random_uniform());
					listener_at[axis] = low[axis] + (high[axis] - low[axis]) * (float)(0.5 + 0.5 * random_uniform());
				}
				if ((t + v) % bench_configs[c].every)
					continue;
				acoustic_propagate(scene, source, SOURCE_RADIUS, listener_at, &path);
				acoustic_smooth(&states[v], &path, bench_configs[c].every / 30.0f);
			}
		}
		elapsed = seconds_now() - start;
		printf("%s (%d triangles), %s: %d voices, %.3f ms a tick, %.2f%% of a core, %.1f rays a voice update\n", name,
			scene->triangle_count, bench_configs[c].name, voices, elapsed * 1000.0 / ticks, elapsed / ticks * 30.0 * 100.0,
			(double)acoustic_rays_traced / (voices * ticks / bench_configs[c].every));
	}
	acoustic_adaptive_rays = 0;
	random_state = 5;
	start = seconds_now();
	for (t = 0; t < ticks; t++)
	{
		for (v = 0; v < voices; v++)
		{
			float source[3], listener_at[3];
			int axis;

			for (axis = 0; axis < 3; axis++)
			{
				source[axis] = low[axis] + (high[axis] - low[axis]) * (float)(0.5 + 0.5 * random_uniform());
				listener_at[axis] = low[axis] + (high[axis] - low[axis]) * (float)(0.5 + 0.5 * random_uniform());
			}
			acoustic_xbox_obstruction(scene, source, listener_at, &obstruction, &occlusion);
		}
	}
	xbox_elapsed = seconds_now() - start;
	printf("%s: the Xbox's one ray %.3f ms a tick (%.2f%% of a core)\n", name, xbox_elapsed * 1000.0 / ticks,
		xbox_elapsed / ticks * 30.0 * 100.0);
}

/* what each configuration costs in sound on the scripted scenes, against 16
rays at 30 Hz: the largest high-band step a tick and the largest gap (dB) */
static void bench_quality(void)
{
	int which, c;

	for (c = 1; c < BENCH_CONFIGS; c++)
	{
		float worst_gap = 0.0f, worst_step = 0.0f, reference_step = 0.0f;

		for (which = 0; which < SCENES; which++)
		{
			float scene_gap = 0.0f, scene_step = 0.0f, scene_reference_step = 0.0f;
			struct acoustic_voice reference, tried;
			struct acoustic_path path;
			struct moment moment;
			float last = 0.0f, last_reference = 0.0f;
			int tick_n, ticks = (int)(scene_seconds[which] * 30.0);

			memset(&reference, 0, sizeof(reference));
			memset(&tried, 0, sizeof(tried));
			for (tick_n = 0; tick_n < ticks; tick_n++)
			{
				float now, now_reference;
				int band;

				scene_at(which, tick_n / 30.0, &moment);
				acoustic_adaptive_rays = 0;
				acoustic_propagate(moment.scene, moment.source, SOURCE_RADIUS, moment.listener, &path);
				acoustic_smooth(&reference, &path, 1.0f / 30.0f);
				acoustic_adaptive_rays = bench_configs[c].adaptive;
				if (tick_n % bench_configs[c].every == 0)
				{
					acoustic_propagate(moment.scene, moment.source, SOURCE_RADIUS, moment.listener, &path);
					acoustic_smooth(&tried, &path, bench_configs[c].every / 30.0f);
				}
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					scene_gap = fmaxf(scene_gap, fabsf(decibels(tried.gain[band]) - decibels(reference.gain[band])));
				now = decibels(tried.gain[2]);
				now_reference = decibels(reference.gain[2]);
				if (tick_n)
				{
					scene_step = fmaxf(scene_step, fabsf(now - last));
					scene_reference_step = fmaxf(scene_reference_step, fabsf(now_reference - last_reference));
				}
				last = now;
				last_reference = now_reference;
			}
			printf("  %s, scene %d: gap %.2f dB, step %.2f dB (reference %.2f dB)\n", bench_configs[c].name, which,
				scene_gap, scene_step, scene_reference_step);
			worst_gap = fmaxf(worst_gap, scene_gap);
			worst_step = fmaxf(worst_step, scene_step);
			reference_step = fmaxf(reference_step, scene_reference_step);
		}
		printf("quality, %s: largest gap from 16 rays at 30 Hz %.2f dB; largest high-band step a tick %.2f dB "
			"(16 rays at 30 Hz %.2f dB)\n", bench_configs[c].name, worst_gap, worst_step, reference_step);
	}
	acoustic_adaptive_rays = 0;
}

static int bench(void)
{
	struct acoustic_scene big;
	int n;

	scenes_build();
	{
		float low[3] = { -2.9f, 0.1f, -1.9f }, high[3] = { 2.9f, 0.9f, 1.9f };

		bench_scene("two rooms", &rooms_open, low, high);
	}
	/* a level's worth: 3000 boxes, 36000 triangles, in four clusters */
	memset(&big, 0, sizeof(big));
	random_state = 13;
	for (n = 0; n < 3000; n++)
	{
		float minimum[3], maximum[3];
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			minimum[axis] = (float)(40.0 * random_uniform());
			maximum[axis] = minimum[axis] + (float)(0.2 + 1.5 * fabs(random_uniform()));
		}
		acoustic_scene_add_box(&big, minimum, maximum, n % ACOUSTIC_MATERIALS);
	}
	{
		float q[4][2][3] = {
			{ { -41, -41, -41 }, { 0, 41, 0 } }, { { 0, -41, -41 }, { 41, 41, 0 } },
			{ { -41, -41, 0 }, { 0, 41, 41 } }, { { 0, -41, 0 }, { 41, 41, 41 } } };
		float u[3] = { 0, 0, 5 }, v[3] = { 0, 5, 0 }, w[3] = { 5, 0, 0 };
		float c01[3] = { 0, 0, -20 }, c23[3] = { 0, 0, 20 }, c02[3] = { -20, 0, 0 }, c13[3] = { 20, 0, 0 };
		float low[3] = { -40, -40, -40 }, high[3] = { 40, 40, 40 };

		for (n = 0; n < 4; n++)
			acoustic_scene_add_cluster(&big, q[n][0], q[n][1]);
		acoustic_scene_add_portal(&big, 0, 1, c01, u, v);
		acoustic_scene_add_portal(&big, 2, 3, c23, u, v);
		acoustic_scene_add_portal(&big, 0, 2, c02, w, v);
		acoustic_scene_add_portal(&big, 1, 3, c13, w, v);
		acoustic_scene_build(&big);
		bench_scene("a level's worth", &big, low, high);
	}
	acoustic_scene_dispose(&big);
	bench_quality();
#if defined(ECHO_FRAMES) && defined(HAVE_ACOUSTIC_SETTER)
	echo_bench();
#endif
#if defined(COUPLED_LINES) && defined(HAVE_ACOUSTIC_SETTER)
	/* S5's cost: the other room's tail running (its eight lines and its
	directions), a share of one core, best of three */
	{
		double best = 1e9;
		int pass;

		for (pass = 0; pass < 3; pass++)
		{
			unsigned long frames = OUTPUT_RATE * 4, done;
			double started;

			memset(&coupled, 0, sizeof(coupled));
			started = seconds_now();
			for (done = 0; done < frames; done += 256)
			{
				coupled.send[0] = 1.0f;
				coupled.sent = TRUE;
				coupled.weight = 1.0f;
				coupled.log_decay = logf(3.0f);
				coupled.log_decay_hf = logf(0.6f);
				coupled.direction[0] = 0.6f;
				coupled.direction[2] = 0.8f;
				coupled_run(256);
				memset(echo_bus, 0, sizeof(echo_bus));
			}
			best = fmin(best, (seconds_now() - started) / ((double)frames / OUTPUT_RATE));
		}
		memset(&coupled, 0, sizeof(coupled));
		printf("the other room's tail: %.2f%% of a core\n", 100.0 * best);
	}
#endif
	return 0;
}

static int trace(int which)
{
	unsigned long t;
	struct sdl_stream *stream;
	struct acoustic_voice state;
	struct tick_levels xbox, enhanced;
	struct moment moment;
	unsigned long frames = (unsigned long)(scene_seconds[which] * OUTPUT_RATE);

	stream = voice_make(OUTPUT_RATE);
	memset(&state, 0, sizeof(state));
	printf("seconds\txbox_direct\txbox_direct_hf\tenh_direct\tenh_direct_hf\tenh_room\tarrival_off_degrees\n");
	for (t = 0; t < frames; t += TICK_FRAMES)
	{
		scene_at(which, (double)t / OUTPUT_RATE, &moment);
		tick(stream, &moment, FALSE, &state, &xbox);
		tick(stream, &moment, TRUE, &state, &enhanced);
		printf("%.3f\t%ld\t%ld\t%ld\t%ld\t%ld\t%.1f\n", (double)t / OUTPUT_RATE, (long)xbox.direct, (long)xbox.direct_hf,
			(long)enhanced.direct, (long)enhanced.direct_hf, (long)enhanced.room, enhanced.arrival_degrees);
	}
	return 0;
}

/* the scene for another renderer (the Steam Audio reference): the triangles
of each scene the script uses (S index material ax ay az bx by bz cx cy cz),
each cluster (C index minimum maximum), then each tick (K seconds scene source
listener, the unsmoothed path's direct, around and gain by band, its open share
and arrival, and the Xbox's obstruction and occlusion) */
static int dump(int which)
{
	const struct acoustic_scene *all[3 + ACOUSTIC_MATERIALS];
	unsigned long t, frames = (unsigned long)(scene_seconds[which] * OUTPUT_RATE);
	int used[3 + ACOUSTIC_MATERIALS] = { 0 }, n, i;
	struct moment moment;

	all[0] = &rooms_open;
	all[1] = &rooms_shut;
	all[2] = &corridor;
	for (n = 0; n < ACOUSTIC_MATERIALS; n++)
		all[3 + n] = &panels[n];
	for (t = 0; t < frames; t += TICK_FRAMES)
	{
		scene_at(which, (double)t / OUTPUT_RATE, &moment);
		for (n = 0; n < 3 + ACOUSTIC_MATERIALS; n++)
			if (all[n] == moment.scene)
				used[n] = 1;
	}
	for (n = 0; n < 3 + ACOUSTIC_MATERIALS; n++)
	{
		if (!used[n])
			continue;
		for (i = 0; i < all[n]->triangle_count; i++)
		{
			const struct acoustic_triangle *k = &all[n]->triangles[i];

			printf("S %d %d %g %g %g %g %g %g %g %g %g\n", n, k->material, k->a[0], k->a[1], k->a[2], k->b[0], k->b[1],
				k->b[2], k->c[0], k->c[1], k->c[2]);
		}
		for (i = 0; i < all[n]->cluster_count; i++)
			printf("C %d %g %g %g %g %g %g\n", n, all[n]->clusters[i].minimum[0], all[n]->clusters[i].minimum[1],
				all[n]->clusters[i].minimum[2], all[n]->clusters[i].maximum[0], all[n]->clusters[i].maximum[1],
				all[n]->clusters[i].maximum[2]);
	}
	for (t = 0; t < frames; t += TICK_FRAMES)
	{
		struct acoustic_path path;
		float obstruction, occlusion;
		int scene = 0;

		scene_at(which, (double)t / OUTPUT_RATE, &moment);
		for (n = 0; n < 3 + ACOUSTIC_MATERIALS; n++)
			if (all[n] == moment.scene)
				scene = n;
		acoustic_propagate(moment.scene, moment.source, SOURCE_RADIUS, moment.listener, &path);
		acoustic_xbox_obstruction(moment.scene, moment.source, moment.listener, &obstruction, &occlusion);
		printf("K %.4f %d %g %g %g %g %g %g", (double)t / OUTPUT_RATE, scene, moment.source[0], moment.source[1],
			moment.source[2], moment.listener[0], moment.listener[1], moment.listener[2]);
		for (n = 0; n < ACOUSTIC_BANDS; n++)
			printf(" %g", path.direct[n]);
		for (n = 0; n < ACOUSTIC_BANDS; n++)
			printf(" %g", path.around[n]);
		for (n = 0; n < ACOUSTIC_BANDS; n++)
			printf(" %g", path.gain[n]);
		printf(" %g %g %g %g %g %g\n", path.open, path.arrival[0], path.arrival[1], path.arrival[2], obstruction, occlusion);
	}
	return 0;
}

/* ("distant_echo") a cliff's echo: open stone ground, one cliff 20 m high
across the way at 40, 60 and 90 m, a sound 2 and 10 m from the listener;
inhouse with its distant walls (acoustic_echo_range 95 m) against the
cliff's own image (specular: R direct / the image's way, its delay), and
the near walls alone */
static int distant_echo(void)
{
	static const float cliffs[] = { 40.0f, 60.0f, 90.0f }, sources[] = { 2.0f, 10.0f };
	int c, k, n;

	acoustic_inhouse = 1;
	acoustic_echo_range = 95.0f;
	acoustic_up_axis = 1;
	for (c = 0; c < 3; c++)
	{
		struct acoustic_scene scene;
		float ground_min[3] = { -150.0f, -1.0f, -150.0f }, ground_max[3] = { 150.0f, 0.0f, 150.0f };
		float cliff_min[3] = { cliffs[c], 0.0f, -100.0f }, cliff_max[3] = { cliffs[c] + 5.0f, 20.0f, 100.0f };
		float space_min[3] = { -150.0f, 0.0f, -150.0f }, space_max[3] = { 150.0f, 40.0f, 150.0f };

		memset(&scene, 0, sizeof(scene));
		acoustic_scene_add_cluster(&scene, space_min, space_max);
		acoustic_scene_add_box(&scene, ground_min, ground_max, ACOUSTIC_STONE);
		acoustic_scene_add_box(&scene, cliff_min, cliff_max, ACOUSTIC_STONE);
		acoustic_scene_build(&scene);
		for (k = 0; k < 2; k++)
		{
			struct acoustic_walls walls;
			struct acoustic_reflection found[ACOUSTIC_REFLECTIONS];
			float listener[3], source[3], image[3], direct, way;
			int count;

			set3(listener, 0.0f, 1.7f, 0.0f);
			set3(source, -sources[k] * 0.6f, 1.7f, sources[k] * 0.8f);
			set3(image, 2.0f * cliffs[c] - source[0], source[1], source[2]);
			direct = distance_between(source, listener);
			way = distance_between(image, listener);
			acoustic_listener_walls(&scene, listener, &walls);
			count = acoustic_early_reflections_from(&scene, &walls, source, found, ACOUSTIC_REFLECTIONS);
			printf("cliff %g m source %g m: %d far probes; image %.1f ms %+.1f dB (mid)\n", cliffs[c], sources[k],
				walls.far_count, 1000.0f * (way - direct) / acoustic_speed_of_sound,
				20.0f * log10f(0.92f * direct / way));
			for (n = 0; n < count; n++)
			{
				printf("  tap %.1f ms  %+.1f %+.1f %+.1f dB  from %+.2f %+.2f %+.2f\n", 1000.0f * found[n].delay,
					20.0f * log10f(fmaxf(found[n].gain[0], 1e-9f)), 20.0f * log10f(fmaxf(found[n].gain[1], 1e-9f)),
					20.0f * log10f(fmaxf(found[n].gain[2], 1e-9f)), found[n].arrival[0], found[n].arrival[1],
					found[n].arrival[2]);
			}
			/* (the cost: the listener's walls, and a sound's reflections off
			them, with the distant walls and without) */
			{
				double started, walls_ms, each_ms, near_ms;
				int repeat;

				started = seconds_now();
				for (repeat = 0; repeat < 200; repeat++)
					acoustic_listener_walls(&scene, listener, &walls);
				walls_ms = (seconds_now() - started) * 1000.0 / 200;
				started = seconds_now();
				for (repeat = 0; repeat < 2000; repeat++)
					acoustic_early_reflections_from(&scene, &walls, source, found, ACOUSTIC_REFLECTIONS);
				each_ms = (seconds_now() - started) * 1000.0 / 2000;
				walls.far_count = 0;
				started = seconds_now();
				for (repeat = 0; repeat < 2000; repeat++)
					acoustic_early_reflections_from(&scene, &walls, source, found, ACOUSTIC_REFLECTIONS);
				near_ms = (seconds_now() - started) * 1000.0 / 2000;
				printf("  cost: walls %.3f ms (once a listener move), a sound %.4f ms (near only %.4f)\n", walls_ms,
					each_ms, near_ms);
			}
		}
		acoustic_scene_dispose(&scene);
	}
	acoustic_echo_range = 0.0f;
	acoustic_up_axis = 2;
	acoustic_inhouse = 0;
	return 0;
}

/* ("corner_energy") is the sound round a corner carried by its reflections
as well as by the edge? The corner's corridor closed (floor, ceiling and
walls of stone, 3 m wide and high), a sound in its second leg and listeners
along its first. A reference: a million rays from the sound, bounced off the
walls (their reflectance, each bounce a share diffuse) into a sphere at the
listener, their energy by the bounces they took, against the free field's at
the straight distance (the units of the path's gains, squared). Beside it the
engine's way round (the edge's diffraction) and S4's first reflections
(acoustic_early_reflections), as energies, dB */
static void closed_corner(struct acoustic_scene *scene)
{
	static const float boxes[][6] = {
		{ -0.1f, -0.1f, -0.1f, 4.1f, 0.0f, 5.1f }, /* floor */
		{ -0.1f, 1.0f, -0.1f, 4.1f, 1.1f, 5.1f }, /* ceiling */
		{ -0.1f, 0.0f, -0.1f, 4.1f, 1.0f, 0.0f }, /* the first leg's long wall */
		{ -0.1f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f }, /* its end */
		{ 4.0f, 0.0f, 0.0f, 4.1f, 1.0f, 5.1f }, /* the outer wall, both legs */
		{ 3.0f, 0.0f, 5.0f, 4.0f, 1.0f, 5.1f }, /* the second leg's end */
		{ 0.0f, 0.0f, 1.0f, 3.0f, 1.0f, 5.0f }, /* the block inside the turn */
	};
	float a_min[3] = { 0.0f, 0.0f, 0.0f }, a_max[3] = { 4.0f, 1.0f, 1.0f };
	float b_min[3] = { 3.0f, 0.0f, 1.0f }, b_max[3] = { 4.0f, 1.0f, 5.0f };
	float centre[3] = { 3.5f, 0.5f, 1.0f }, u[3] = { 0.5f, 0.0f, 0.0f }, v[3] = { 0.0f, 0.5f, 0.0f };
	int a, b, n;

	memset(scene, 0, sizeof(*scene));
	a = acoustic_scene_add_cluster(scene, a_min, a_max);
	b = acoustic_scene_add_cluster(scene, b_min, b_max);
	for (n = 0; n < (int)(sizeof(boxes) / sizeof(boxes[0])); n++)
		acoustic_scene_add_box(scene, boxes[n], boxes[n] + 3, ACOUSTIC_STONE);
	acoustic_scene_add_portal(scene, a, b, centre, u, v);
	acoustic_scene_build(scene);
}

#define CORNER_ORDERS 4 /* 1, 2, 3, 4 or more bounces */

/* the reference's energy at the listener by bounces (and the part within
window seconds of the way round's arrival), over the free field's at the
straight distance */
static void corner_reference(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	long rays, float scattering, float arrival, float window, double energy[CORNER_ORDERS], double early[CORNER_ORDERS])
{
	const float radius = 0.1f, far = 40.0f;
	float straight = distance_between(source, listener);
	double free_field = (double)rays * radius * radius / (4.0 * straight * straight) * (4.0 * radius / 3.0);
	unsigned long state = 777;
	long ray;
	int order;

	for (order = 0; order < CORNER_ORDERS; order++)
		energy[order] = early[order] = 0.0;
	for (ray = 0; ray < rays; ray++)
	{
		float z = 1.0f - 2.0f * (ray + 0.5f) / rays, r = sqrtf(fmaxf(0.0f, 1.0f - z * z));
		float angle = 2.39996323f * ray, from[3], direction[3], weight = 1.0f, travelled = 0.0f;
		int bounce;

		memcpy(from, source, sizeof(from));
		set3(direction, r * cosf(angle), z, r * sinf(angle));
		for (bounce = 0; bounce <= 12 && weight > 1e-4f; bounce++)
		{
			const struct acoustic_triangle *wall;
			float to[3], offset[3], fraction, leg, b, c, d;
			int hit, k;

			for (k = 0; k < 3; k++)
				to[k] = from[k] + direction[k] * far;
			hit = acoustic_nearest(scene, from, to, &fraction);
			leg = (hit < 0 ? 1.0f : fraction) * far;
			/* (through the listener's sphere on this leg, after a bounce) */
			subtract(from, listener, offset);
			b = dot(offset, direction);
			c = dot(offset, offset) - radius * radius;
			d = b * b - c;
			if (bounce > 0 && d > 0.0f)
			{
				float t0 = fmaxf(-b - sqrtf(d), 0.0f), t1 = fminf(-b + sqrtf(d), leg);

				if (t1 > t0)
				{
					int slot = bounce < CORNER_ORDERS ? bounce - 1 : CORNER_ORDERS - 1;
					double share = weight * (t1 - t0) / free_field;

					energy[slot] += share;
					if ((travelled + t0) / acoustic_speed_of_sound <= arrival + window)
						early[slot] += share;
				}
			}
			if (hit < 0)
				break;
			wall = &scene->triangles[hit];
			travelled += leg;
			weight *= reflectance[wall->material][1];
			for (k = 0; k < 3; k++)
				from[k] += direction[k] * leg + wall->normal[k] * 1e-3f;
			if (room_random(&state) < scattering)
			{
				float tangent[3], other[3], axis[3] = { 1.0f, 0.0f, 0.0f }, u = room_random(&state);
				float phi = 6.28318531f * room_random(&state), s = sqrtf(u), h = sqrtf(1.0f - u);

				if (fabsf(wall->normal[0]) > 0.9f)
					set3(axis, 0.0f, 1.0f, 0.0f);
				cross(wall->normal, axis, tangent);
				normalize(tangent);
				cross(wall->normal, tangent, other);
				for (k = 0; k < 3; k++)
					direction[k] = tangent[k] * s * cosf(phi) + other[k] * s * sinf(phi) + wall->normal[k] * h;
			}
			else
			{
				float along = dot(direction, wall->normal);

				for (k = 0; k < 3; k++)
					direction[k] -= 2.0f * along * wall->normal[k];
			}
		}
	}
}

static float energy_decibels(double energy)
{
	return (float)(10.0 * log10(fmax(energy, 1e-12)));
}

static int corner_energy(void)
{
	static const float listeners[][2] = { { 0.5f, 0.5f }, { 1.5f, 0.5f }, { 2.5f, 0.5f }, { 2.8f, 0.5f }, { 2.0f, 0.2f },
		{ 2.0f, 0.8f } };
	static const float sources[][2] = { { 3.5f, 4.0f }, { 3.5f, 2.0f } };
	static const float scatterings[] = { 0.05f, 0.5f };
	struct acoustic_scene closed;
	int s, l, k;

	closed_corner(&closed);
	acoustic_speed_of_sound = 343.0f / 3.048f;
	acoustic_reflection_range = 30.0f / 3.048f;
	acoustic_inhouse = 1;
	printf("closed corner (stone), the sound's energy at the listener over the free field's at the straight distance, "
		"dB, mid band\n");
	printf("source   listener   way round, its reflected floor | S4 taps (n) | reference by bounces 1 / 2 / 3 / 4+, "
		"all; early 50 ms (scattering)\n");
	for (s = 0; s < (int)(sizeof(sources) / sizeof(sources[0])); s++)
	{
		for (l = 0; l < (int)(sizeof(listeners) / sizeof(listeners[0])); l++)
		{
			struct acoustic_path path, floored;
			struct acoustic_reflection found[ACOUSTIC_REFLECTIONS], tap;
			struct acoustic_room room;
			float source[3], listener[3], taps = 0.0f;
			int count, n;

			set3(source, sources[s][0], EAR_HEIGHT, sources[s][1]);
			set3(listener, listeners[l][0], EAR_HEIGHT, listeners[l][1]);
			acoustic_propagate(&closed, source, 0.001f, listener, &path);
			acoustic_room_estimate(&closed, source, 128, 16, &room);
			floored = path;
			/* (the edge's and the doorway tap's energy together, as before) */
			if (acoustic_reflected_around(&closed, source, listener, &room, &path, &tap))
				floored.around[1] = sqrtf(path.around[1] * path.around[1] + tap.gain[1] * tap.gain[1]);
			count = acoustic_early_reflections(&closed, source, listener, found, ACOUSTIC_REFLECTIONS);
			for (n = 0; n < count; n++)
				taps += found[n].gain[1] * found[n].gain[1];
			printf("%.1f %.1f  %.1f %.1f  %6.1f %6.1f | %6.1f (%d)", source[0], source[2], listener[0], listener[2],
				energy_decibels((double)path.around[1] * path.around[1]),
				energy_decibels((double)floored.around[1] * floored.around[1]), energy_decibels(taps), count);
			for (k = 0; k < (int)(sizeof(scatterings) / sizeof(scatterings[0])); k++)
			{
				double energy[CORNER_ORDERS], early[CORNER_ORDERS], all = 0.0, all_early = 0.0;
				int order;

				corner_reference(&closed, source, listener, 1000000, scatterings[k],
					path.path_length / acoustic_speed_of_sound, 0.05f, energy, early);
				printf(" |");
				for (order = 0; order < CORNER_ORDERS; order++)
				{
					all += energy[order];
					all_early += early[order];
					printf(" %6.1f", energy_decibels(energy[order]));
				}
				printf(", %6.1f; %6.1f (%.2f)", energy_decibels(all), energy_decibels(all_early), scatterings[k]);
			}
			printf("\n");
		}
	}
	acoustic_scene_dispose(&closed);
	acoustic_inhouse = 0;
	return 0;
}

/* ("bend") the corner's way round, a sweep of sounds in its second leg and
listeners in its first (world units, x z): each mode's around gain, its open
share and the two lengths, for bend_reference.py to set against an exact
wedge */
/* (round 7 step 5) a sound swept across the corner's edge, seen from the
first arm: its open share step by step at sizes 0.1 and 0.5 (inhouse: 32
rays while graded), the largest step and the distinct shares */
static int graded(void)
{
	static const float radii[] = { 0.1f, 0.5f };
	struct acoustic_scene scene;
	int r, step;

	corner(&scene);
	acoustic_speed_of_sound = 343.0f / 3.048f;
	acoustic_inhouse = 1;
	for (r = 0; r < 2; r++)
	{
		float last = -1.0f, largest = 0.0f, seen[64];
		int distinct = 0, k;
		long before = acoustic_rays_traced;

		for (step = 0; step <= 60; step++)
		{
			struct acoustic_path path;
			float source[3], listener[3];

			set3(listener, 0.5f, 0.5f, 0.5f);
			set3(source, 3.5f, 0.5f, 1.05f + step * 0.03f);
			acoustic_propagate(&scene, source, radii[r], listener, &path);
			if (last >= 0.0f && fabsf(path.open - last) > largest)
				largest = fabsf(path.open - last);
			last = path.open;
			for (k = 0; k < distinct && seen[k] != path.open; k++)
				;
			if (k == distinct && distinct < 64)
				seen[distinct++] = path.open;
			printf("graded radius %.1f z %.2f open %.4f direct %.3f around %.3f\n", radii[r], source[2], path.open,
				path.direct[1], path.around[1]);
		}
		printf("graded radius %.1f: largest step %.4f, %d distinct shares, %.1f rays a path\n", radii[r], largest,
			distinct, (double)(acoustic_rays_traced - before) / 61.0);
	}
	acoustic_inhouse = 0;
	acoustic_scene_dispose(&scene);
	return 0;
}

static int bend(void)
{
	static const float sources[][2] = { { 3.5f, 4.0f }, { 3.2f, 2.0f }, { 3.8f, 1.6f }, { 3.5f, 3.0f } };
	static const float listeners[][2] = { { 0.5f, 0.5f }, { 1.5f, 0.5f }, { 2.5f, 0.5f }, { 2.9f, 0.5f }, { 3.0f, 0.5f },
		{ 1.0f, 0.2f }, { 2.0f, 0.8f }, { 2.8f, 0.9f }, { 0.5f, 0.9f }, { 2.0f, 0.2f } };
	int s, l, mode;

	scenes_build();
	acoustic_speed_of_sound = 343.0f / 3.048f;
	for (mode = 0; mode < 2; mode++)
	{
		acoustic_inhouse = mode;
		for (s = 0; s < (int)(sizeof(sources) / sizeof(sources[0])); s++)
		{
			for (l = 0; l < (int)(sizeof(listeners) / sizeof(listeners[0])); l++)
			{
				struct acoustic_path path;
				float source[3], listener[3];

				set3(source, sources[s][0], EAR_HEIGHT, sources[s][1]);
				set3(listener, listeners[l][0], EAR_HEIGHT, listeners[l][1]);
				acoustic_propagate(&corridor, source, 0.001f, listener, &path);
				printf("bend %s %g %g %g %g open %g portals %d length %g distance %g around %g %g %g\n",
					mode ? "inhouse" : "enhanced", source[0], source[2], listener[0], listener[2], path.open,
					path.portals_crossed, path.path_length, distance_between(source, listener), path.around[0],
					path.around[1], path.around[2]);
			}
		}
	}
	/* a thin wall's edge (6 cm of stone along z = 0 for x < 0, the doorway
	beside it): the half-plane of bend_reference.py's screen cases */
	{
		static const float screen_sources[][2] = { { -1.0f, 1.0f }, { -0.3f, 1.5f }, { -1.5f, 0.3f } };
		static const float screen_listeners[][2] = { { -1.0f, -1.0f }, { -0.3f, -1.5f }, { -1.5f, -0.3f },
			{ -0.05f, -1.0f }, { 0.5f, -1.0f }, { -2.0f, -0.1f } };
		float wall_min[3] = { -6.0f, -1.0f, -0.01f }, wall_max[3] = { 0.0f, 2.0f, 0.01f };
		float a_min[3] = { -6.0f, -1.0f, 0.0f }, a_max[3] = { 6.0f, 2.0f, 6.0f };
		float b_min[3] = { -6.0f, -1.0f, -6.0f }, b_max[3] = { 6.0f, 2.0f, 0.0f };
		float centre[3] = { 3.0f, 0.5f, 0.0f }, u[3] = { 3.0f, 0.0f, 0.0f }, v[3] = { 0.0f, 1.5f, 0.0f };
		struct acoustic_scene screen;
		int a, b;

		memset(&screen, 0, sizeof(screen));
		a = acoustic_scene_add_cluster(&screen, a_min, a_max);
		b = acoustic_scene_add_cluster(&screen, b_min, b_max);
		acoustic_scene_add_box(&screen, wall_min, wall_max, ACOUSTIC_STONE);
		acoustic_scene_add_portal(&screen, a, b, centre, u, v);
		acoustic_scene_build(&screen);
		printf("wedge found %d n %g\n", screen.wedges[0].found, screen.wedges[0].n);
		for (mode = 0; mode < 2; mode++)
		{
			acoustic_inhouse = mode;
			for (s = 0; s < (int)(sizeof(screen_sources) / sizeof(screen_sources[0])); s++)
			{
				for (l = 0; l < (int)(sizeof(screen_listeners) / sizeof(screen_listeners[0])); l++)
				{
					struct acoustic_path path;
					float source[3], listener[3];

					set3(source, screen_sources[s][0], EAR_HEIGHT, screen_sources[s][1]);
					set3(listener, screen_listeners[l][0], EAR_HEIGHT, screen_listeners[l][1]);
					acoustic_propagate(&screen, source, 0.001f, listener, &path);
					printf("screen %s %g %g %g %g open %g portals %d length %g distance %g around %g %g %g\n",
						mode ? "inhouse" : "enhanced", source[0], source[2], listener[0], listener[2], path.open,
						path.portals_crossed, path.path_length, distance_between(source, listener), path.around[0],
						path.around[1], path.around[2]);
				}
			}
		}
		acoustic_scene_dispose(&screen);
	}
	for (s = 0; s < 4; s++)
		printf("wedge %d found %d n %g (corner)\n", s, corridor.wedges[s].found, corridor.wedges[s].n);
	acoustic_inhouse = 0;
	return 0;
}

/* ("bsp": a structure's triangles as the game takes them, from its dump,
HALO_ACOUSTIC_DUMP: "AD01", the count, each triangle's 9 floats, acoustic
material, collision material and surface flags; one cluster round it all) */

static int bsp_load(const char *path)
{
	FILE *file = fopen(path, "rb");
	char magic[4];
	long count = 0, n;

	if (!file || fread(magic, 1, 4, file) != 4 || memcmp(magic, "AD01", 4) || fread(&count, sizeof(long), 1, file) != 1)
	{
		fprintf(stderr, "%s: not a dump\n", path);
		return 0;
	}
	for (n = 0; n < count; n++)
	{
		float p[9];
		signed char material;
		short collision;
		unsigned char flags;

		if (fread(p, sizeof(float), 9, file) != 9 || fread(&material, 1, 1, file) != 1 ||
			fread(&collision, sizeof(short), 1, file) != 1 || fread(&flags, 1, 1, file) != 1)
			break;
		/* (acoustic_game_material's openings, for dumps made before them) */
		acoustic_scene_add_triangle(&bsp_scene, p, p + 3, p + 6,
			(collision < 0 || (flags & 2)) && !getenv("ACOUSTIC_AB_SKYSTONE") ? ACOUSTIC_OPEN : material);
	}
	fclose(file);
	{
		float low[3] = { -1e5f, -1e5f, -1e5f }, high[3] = { 1e5f, 1e5f, 1e5f };

		acoustic_scene_add_cluster(&bsp_scene, low, high);
	}
	acoustic_scene_build(&bsp_scene);
	acoustic_speed_of_sound = 343.0f / 3.048f;
	acoustic_reflection_range = 30.0f / 3.048f;
	return n == count;
}

/* bsp <dump> rooms x y z ...: at each point (world units) the traced room
(8 traces, as the game's: 256 rays x 6 bounces) and the cluster's estimate
(128 x 16) */
static int bsp_rooms(int count, char **points)
{
	int n, seed, band;

	acoustic_inhouse = 1;
	printf("point\tT30 low mid high (8 traces' median)\tEDT mid\tC50 mid\topen\tmfp m\tvolume m3\t| estimate decay "
		"low mid high\topen\tmfp\tarea m2\n");
	for (n = 0; n + 2 < count; n += 3)
	{
		float point[3] = { (float)atof(points[n]), (float)atof(points[n + 1]), (float)atof(points[n + 2]) };
		struct acoustic_room traced[8], estimate;
		float decay[ACOUSTIC_BANDS][8];

		for (seed = 0; seed < 8; seed++)
		{
			acoustic_room_trace(&bsp_scene, point, 256, 6, (unsigned long)seed + 1, &traced[seed]);
			for (band = 0; band < ACOUSTIC_BANDS; band++)
			{
				int k = seed;

				/* (sorted as they come) */
				while (k > 0 && decay[band][k - 1] > traced[seed].decay[band])
				{
					decay[band][k] = decay[band][k - 1];
					k--;
				}
				decay[band][k] = traced[seed].decay[band];
			}
		}
		acoustic_room_estimate(&bsp_scene, point, 128, 16, &estimate);
		printf("%.1f %.1f %.1f\t%.2f %.2f %.2f\t%.2f\t%.1f\t%.2f\t%.1f\t%.0f\t| %.2f %.2f %.2f\t%.2f\t%.1f\t%.0f\t| %.0f %.0f\n", point[0],
			point[1], point[2], decay[0][4], decay[1][4], decay[2][4], traced[0].edt[1], traced[0].c50[1],
			traced[0].open, traced[0].mean_free_path, traced[0].volume, estimate.decay[0], estimate.decay[1],
			estimate.decay[2], estimate.open, estimate.mean_free_path, estimate.absorption_area, traced[0].absorption_area,
			traced[0].heard_area);
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 4 && !strcmp(argv[1], "bsp"))
	{
		if (argc >= 9 && !strcmp(argv[3], "impulse"))
		{
			/* bsp <dump> impulse x y z mode out.wav: the player's click there and what follows */
			unsigned long frames, from = OUTPUT_RATE - OUTPUT_RATE / 20;
			float *output;

			scenes_build();
			if (!bsp_load(argv[2]))
				return 2;
			set3(bsp_point, (float)atof(argv[4]), (float)atof(argv[5]), (float)atof(argv[6]));
			impulse_time = 0.0;
			acoustic_inhouse = !strcmp(argv[7], "inhouse");
			output = scene_render(SCENE_BSP, strcmp(argv[7], "xbox") != 0, &frames);
			return wav_write(argv[8], output + from * 2, frames - from, 1.0f);
		}
		if (!bsp_load(argv[2]))
			return 2;
		if (!strcmp(argv[3], "rooms"))
			return bsp_rooms(argc - 4, argv + 4);
		/* (survey #3: every cluster baked, its time; then each point's
		cluster's bake beside a 128-ray estimate from the point) */
		if (!strcmp(argv[3], "bake"))
		{
			double started = seconds_now();
			int cluster, k, baked = 0;
			struct acoustic_room *rooms = calloc((size_t)bsp_scene.cluster_count + 1, sizeof(*rooms));

			for (cluster = 0; cluster < bsp_scene.cluster_count; cluster++)
				baked += acoustic_room_bake(&bsp_scene, cluster, ACOUSTIC_BAKE_RAYS, 16, &rooms[cluster]) > 0;
			printf("baked %d of %d clusters in %.1f s, key %016llx\n", baked, bsp_scene.cluster_count,
				seconds_now() - started, acoustic_bake_key(&bsp_scene));
			for (k = 4; k + 2 < argc; k += 3)
			{
				float point[3] = { (float)atof(argv[k]), (float)atof(argv[k + 1]), (float)atof(argv[k + 2]) };
				struct acoustic_room one;

				cluster = acoustic_cluster_of(&bsp_scene, point);
				acoustic_room_estimate(&bsp_scene, point, 128, 16, &one);
				if (cluster >= 0)
					printf("%.1f %.1f %.1f: cluster %d baked decay %.2f mfp %.1f open %.2f volume %.0f | point %.2f mfp %.1f open %.2f volume %.0f\n",
						point[0], point[1], point[2], cluster, rooms[cluster].decay[1], rooms[cluster].mean_free_path,
						rooms[cluster].open, rooms[cluster].volume, one.decay[1], one.mean_free_path, one.open, one.volume);
			}
			free(rooms);
			return 0;
		}
		return 2;
	}
	if (argc >= 5 && !strcmp(argv[1], "scene"))
	{
		unsigned long frames, n;
		float *output, peak = 0.0f;
		int which = scene_index(argv[2]);

		scenes_build();
		if (!strncmp(argv[3], "replay:", 7) && !replay_load(argv[3] + 7))
			return 2;
		acoustic_inhouse = !strcmp(argv[3], "inhouse");
		reflections_off = !strcmp(argv[3], "s3");
		rooms_off = reflections_off || !strcmp(argv[3], "s4");
		near_off = rooms_off || !strcmp(argv[3], "s5");
		output = scene_render(which, strcmp(argv[3], "xbox") != 0, &frames);
		for (n = 0; n < frames * 2; n++)
			peak = fmaxf(peak, fabsf(output[n]));
		printf("%s %s: peak %.3f\n", argv[2], argv[3], peak);
		return wav_write(argv[4], output, frames, argc > 5 ? (float)atof(argv[5]) : 1.0f);
	}
	if (argc >= 6 && !strcmp(argv[1], "impulse"))
	{
		/* the click and what follows it, 0.05 s before it on */
		unsigned long frames, from = OUTPUT_RATE - OUTPUT_RATE / 20;
		float *output;

		scenes_build();
		impulse_time = atof(argv[4]);
		acoustic_inhouse = !strcmp(argv[3], "inhouse");
		output = scene_render(scene_index(argv[2]), strcmp(argv[3], "xbox") != 0, &frames);
		return wav_write(argv[5], output + from * 2, frames - from, 1.0f);
	}
	if (argc >= 4 && !strcmp(argv[1], "raw"))
	{
		/* the scene's mix the Xbox's way as raw floats, to compare one mixer
		with another */
		unsigned long frames;
		float *output;
		FILE *file = fopen(argv[3], "wb");

		if (!file)
			return 2;
		scenes_build();
		output = scene_render(scene_index(argv[2]), FALSE, &frames);
		fwrite(output, sizeof(float), frames * 2, file);
		fclose(file);
		return 0;
	}
	if (argc >= 2 && !strcmp(argv[1], "checks"))
		return checks();
	if (argc >= 2 && !strcmp(argv[1], "bench"))
		return bench();
	if (argc >= 2 && !strcmp(argv[1], "distant_echo"))
		return distant_echo();
	if (argc >= 2 && !strcmp(argv[1], "corner_energy"))
		return corner_energy();
	if (argc >= 2 && !strcmp(argv[1], "graded"))
		return graded();
	if (argc >= 2 && !strcmp(argv[1], "bend"))
		return bend();
	if (argc >= 3 && !strcmp(argv[1], "dump"))
	{
		scenes_build();
		return dump(scene_index(argv[2]));
	}
	if (argc >= 3 && !strcmp(argv[1], "trace"))
	{
		scenes_build();
		return trace(scene_index(argv[2]));
	}
	fprintf(stderr, "scene <name> xbox|s3|s4|s5|enhanced|inhouse|replay:<rows> <file.wav> [gain] | impulse <name> <mode> <t> <file.wav> | raw <name> <file> | checks | bench | trace <name>\n");
	return 2;
}
