/*
ACOUSTIC_AB.C (prototype)

audio.propagation's two ways side by side, through the real mixer of
dsound_sdl.c (its hand-off, HRTF, reverb and limiter; test_acoustic.py takes
them as under_test.inc) and the acoustic scene (acoustic.c): scripted scenes
of rooms, a doorway, a door and a corner, each heard as the Xbox heard it (the
game's one obstruction ray, game_sound.c compute_sound_obstruction, through
its I3DL2 source) and as "enhanced" hears it, to 16-bit WAV files.

	scene <name> xbox|enhanced <file.wav>   a scene (scene_names)
	checks                                  the scene's own checks
	bench                                   the scene's cost, 64 voices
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

/* ---------- the scenes' scripts */

enum { SCENE_WALL, SCENE_DOORWAY, SCENE_CORNER, SCENE_DOOR, SCENE_MATERIALS, SCENE_LEAN, SCENE_CLEAR, SCENE_NEAR, SCENES };
static const char *const scene_names[SCENES] = { "wall", "doorway", "corner", "door", "materials", "lean", "clear", "near" };
static const double scene_seconds[SCENES] = { 9.0, 9.0, 9.0, 9.0, 12.5, 8.0, 4.0, 8.0 };

struct moment
{
	const struct acoustic_scene *scene;
	float source[3], listener[3], front[3];
};

static struct acoustic_scene rooms_open, rooms_shut, corridor, panels[ACOUSTIC_MATERIALS];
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

		stream->mixing[0].samples[n] = (short)(22000.0 * (0.8 * envelope * random_uniform() + hum));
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
		acoustic_room_estimate(scene, point, 128, 16, &room_cache[cluster]);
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
		acoustic.room = room;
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

			if (own && own->decay[1] > 0.0f && room_shape[0] != own->decay[1])
			{
				room_shape[0] = own->decay[1];
				room_shape[1] = own->decay[2];
				room_shape[2] = own->decay[0];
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
	unsigned long frames = (unsigned long)(scene_seconds[which] * OUTPUT_RATE), done;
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
	scene_at(which, 0.0, &moment);
	memcpy(stream->position, moment.source, sizeof(stream->position));
	streams = stream;
	for (done = 0; done < frames; done += BLOCK)
	{
		if (done % TICK_FRAMES == 0)
		{
			scene_at(which, (double)done / OUTPUT_RATE, &moment);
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

	for (n = 0; n < SCENES; n++)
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
		acoustic_scene_dispose(&scene);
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
#if defined(COUPLED_LINES) && defined(HAVE_ACOUSTIC_SETTER)
	failures += coupled_checks();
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

int main(int argc, char **argv)
{
	if (argc >= 5 && !strcmp(argv[1], "scene"))
	{
		unsigned long frames, n;
		float *output, peak = 0.0f;
		int which = scene_index(argv[2]);

		scenes_build();
		if (!strncmp(argv[3], "replay:", 7) && !replay_load(argv[3] + 7))
			return 2;
		reflections_off = !strcmp(argv[3], "s3");
		rooms_off = reflections_off || !strcmp(argv[3], "s4");
		near_off = rooms_off || !strcmp(argv[3], "s5");
		output = scene_render(which, strcmp(argv[3], "xbox") != 0, &frames);
		for (n = 0; n < frames * 2; n++)
			peak = fmaxf(peak, fabsf(output[n]));
		printf("%s %s: peak %.3f\n", argv[2], argv[3], peak);
		return wav_write(argv[4], output, frames, argc > 5 ? (float)atof(argv[5]) : 1.0f);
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
	fprintf(stderr, "scene <name> xbox|s3|s4|s5|enhanced|replay:<rows> <file.wav> [gain] | raw <name> <file> | checks | bench | trace <name>\n");
	return 2;
}
