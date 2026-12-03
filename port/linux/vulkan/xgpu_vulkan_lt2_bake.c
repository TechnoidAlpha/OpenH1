/*
XGPU_VULKAN_LT2_BAKE.C

lt2, lane C (xgpu_vulkan_lt2.h, docs/lt2.md): the bake of the still world's
light on the structure's triangles, its disk cache, and the still image.

THE STILL WORLD: the structure (the BSP, and the scenery placed as its
instances: world_rt.c's lightmapped placements, which a level's scenery
mostly is with the pass on) and the objects classed still
(XGPU_VULKAN_INSTANCE_STILL: scenery that can never move, by the game's
world_rt_source_still, not yet seen to move). Their set (the placements
and those objects, xgpu_vulkan_rt_store_still) is in the cache's key; the
bake waits for it to stay the same a second, so the scene's lists filling
in as the map loads come before it begins, and one that comes or goes
later (a demoted object's place too) is baked again where it stands, as
bake_changed's boxes.

THE BAKE. The light store's lattice (xgpu_vulkan_rt.c's rt_store_*: each
triangle of the level's structure a lattice of texels as fine as its
lightmap texel, xgpu_vulkan_rt_store_lattice), its texels in lt2's own
buffer (lt/lt2_still.glsl's layout). It holds, at each texel, the still
lamps' direct light with their shadows from the still world (the level's
emissive triangles: xgpu_vulkan_lt_emitters' and the structure's
self-illuminated shaders' with radiosity power; lane D's still lights),
and every bounce of all the light the still world sends: the sky's light,
the suns' bounce and the lamps' (lt/lt2_bake.glsl says what one sample
takes). The suns' own direct light is lane F's, traced per pixel; the bake
keeps each sun's visibility from the still world (lane D's first four
suns, drawn over the disk as lane F draws them), for its bounce and for
its readers' hits (lt/lt2_still.glsl's lt2_still_sun_at, _whole_at): a
bake lookup is the whole still answer at a hit, with no ray.

It converges before it is read (xgpu_vulkan_lt2_bake_ready), in slices: a
number of texel samples a frame, made from the GPU time the frame may give
it (LT2_BAKE_BUDGET_MS at least, more where the frame's GPU time leaves
room under LT2_BAKE_FRAME_MS) at the rate its own timestamps measure, so a
weaker GPU bakes over more frames, never dropping frames for it; only in
frames whose sky map is whole (#1716), or after LT2_BAKE_SKY_WAIT_SECONDS
without the sky. Its passes give every texel one sample each,
LT2_BAKE_SAMPLES of them, in five rounds: four of a tenth of them each,
then the rest. Each round ends with each texel's whole light frozen
(layer 5, lt/lt2_bake_freeze.comp) and its gather's sums started again;
the bake's own rays read only that frozen light at their hits, so each
round's gather is one bounce over the last's whole light (the first's
none: four bounces in all, past which an interior's albedos leave little)
and no sample reads a mean still filling: the bake is the same however its
passes are sliced over the frames, whatever the GPU's speed. Last, the
gather is smoothed over each texel's lattice neighbours
(lt/lt2_bake_smooth.comp). Each sample's two
gather directions are the texel's own low-discrepancy sequence
(lt/lt2_bake.glsl's R4), the lamps drawn by RIS: the noise left is well
under a display step on the gather's smooth light.

THE CACHE. A whole bake is written to the caches' folder (host_vulkan.c's:
XDG_CACHE_HOME/openh1 or ~/.cache/openh1, LOCALAPPDATA\OpenH1 on Windows;
HALO_LT2_BAKE_CACHE another, "" none) as lt2_bake/<key>.bin, the key a
hash of the bake's version, settings and kernels' code (lt2_bake_code), of
what the structure is (its
geometry, its triangles' materials' records and evaluations, the lattice)
and of its lights (the lamps' records and the suns'): a later load of the
same structure with the same lights reads it in place of baking. Its
texels as 14 half floats and the suns' four visibilities' bytes each
(lt/lt2_bake_pack.comp), read back once.

THE STILL IMAGE (lt/lt2_still.comp) and the still direction: the bake read
at each pixel of the structure that the vis names, no rays.

xgpu_vulkan_lt2_bake_changed: the texels on the triangles in the boxes
taken again from nothing (a list, its own passes), the rest kept and read
meanwhile; a full bake when there are too many.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_lights.h"
#include "host.h"
#include "../game/lt_sky_fill.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* (xgpu_vulkan_rt.c's rt_store_* section: lane C's) */
uint32_t xgpu_vulkan_rt_store_lattice(uint32_t most, uint64_t *made);
int xgpu_vulkan_rt_store_info(uint32_t *mesh, uint32_t *triangles, uint64_t hash[2]);
int xgpu_vulkan_rt_store_emitters(float (*out)[16], int most);
uint32_t xgpu_vulkan_rt_store_texels_in(const float (*boxes)[2][3], int count, uint32_t *list, uint32_t most);
int xgpu_vulkan_rt_store_still(uint64_t hash[2], float (*boxes)[2][3], int most, int reset);
float xgpu_vulkan_rt_timestamp_period(void);

/* the bake's version (a change of what a texel holds or how it is made:
the disk cache's files of another are not read) */
#define LT2_BAKE_VERSION 4u
/* (lt/lt2_still.glsl's, lt/lt2_bake.glsl's) */
#define LT2_BAKE_TEXEL_BYTES 96u
#define LT2_BAKE_SUNS 8
#define LT2_BAKE_LAMPS_AT (4u + LT2_BAKE_SUNS * 16u)
#define LT2_BAKE_LAMP_TRIANGLE 0u
#define LT2_BAKE_LAMP_STILL 3u
#define LT2_BAKE_ROW_GROUPS 16384u
#define LT2_BAKE_FROM_LIST 1u
#define LT2_BAKE_KEEP 2u
#define LT2_BAKE_GATHER 4u
/* the most lamps: the level's emitters, the structure's self-illuminated
triangles, lane D's still lights */
#define LT2_BAKE_SELF_LIT_MOST 8192
#define LT2_BAKE_STILL_LIGHTS_MOST 1024
#define LT2_BAKE_LAMPS_MOST (XGPU_VULKAN_LT_EMITTERS_MAXIMUM + LT2_BAKE_SELF_LIT_MOST + LT2_BAKE_STILL_LIGHTS_MOST)
#define LT2_BAKE_LAMP_WORDS (LT2_BAKE_LAMPS_AT + LT2_BAKE_LAMPS_MOST * 18u)
/* the settings' defaults: the texels the lattice may take (the old store's
2M: its density by the lightmap's texel, #1706), the samples a texel, the
first slice and its bounds (texel samples a frame), the frame time the
slice is kept under while it bakes, and how long the bake waits for the
level's emitters' set before it bakes without it (a level with none) */
#define LT2_BAKE_TEXELS (1u << 21)
#define LT2_BAKE_SAMPLES 640u
#define LT2_BAKE_SLICE (1u << 18)
#define LT2_BAKE_SLICE_LEAST (1u << 14)
#define LT2_BAKE_SLICE_MOST (1u << 23)
#define LT2_BAKE_FRAME_MS 16.7f
/* the GPU time a frame the bake takes at least (HALO_LT2_BAKE_MS), and at
most where the frame leaves room under LT2_BAKE_FRAME_MS (HALO_LT2_BAKE_
FRAME_MS): a GPU with room bakes in fewer frames, one without in more,
never dropping frames for it. Measured by the bake's own timestamps (its
slices' time over their samples), the slice made from it */
#define LT2_BAKE_BUDGET_MS 1.25f
#define LT2_BAKE_BUDGET_MOST_MS 8.0f
/* (the timing's slots: a timestamp pair a frame, read a few frames later) */
#define LT2_BAKE_TIMED 4
#define LT2_BAKE_WAIT_SECONDS 3.0f
/* (and for its lamps to have stayed the same this long: lane D's still
lights are found over a map's first frames) */
#define LT2_BAKE_STEADY_SECONDS 1.0f
/* how long a bake under way waits for a whole sky map before it bakes
without the sky (a level whose sky is never drawn: an interior, putput's,
ratrace's, chillout's), and baked again with it if one comes */
#define LT2_BAKE_SKY_WAIT_SECONDS 4.0f
/* (the key of a bake made without the sky: the one with it, so marked) */
#define LT2_BAKE_SKYLESS 0x736b796c6573736bull
/* the most dispatches of the bake's a frame (a list's few texels take
many passes a frame; each dispatch a descriptor set of lt2's pool, 64 a
frame for every lane) */
#define LT2_BAKE_DISPATCHES 24
/* the boxes bake_changed keeps while a bake is under way */
#define LT2_BAKE_BOXES 64
/* the cache's file: its magic and the pack image's width */
#define LT2_BAKE_MAGIC "LT2BAKE2"
#define LT2_BAKE_PACK_WIDTH 2048u

enum
{
	LT2_BAKE_NONE,     /* no lattice */
	LT2_BAKE_WAITING,  /* a lattice, the lights not yet known (or the cache not yet tried) */
	LT2_BAKE_STARTING, /* to bake: its texels to empty (all, or the list's) at the frame's draw */
	LT2_BAKE_BAKING,   /* its passes under way */
	LT2_BAKE_WHOLE     /* done (or read from the cache) */
};

struct lt2_bake_file_header
{
	char magic[8];
	uint32_t version, texels, triangles, samples;
	uint64_t key[2];
};

static struct
{
	int read;
	uint32_t texels_most, samples, slice_least, slice_most;
	/* (the texels' buffer's room: the lattice's texels it was made for) */
	uint32_t room;
	float frame_ms, budget_ms;
	/* the bake's own GPU time (its slices' first and last timestamps, a
	pair a slot, read once the GPU is past them): the slots' submission
	and samples, the measured milliseconds a million samples (0: none yet),
	the frames' GPU time as the backend counts it, the last frame's */
	VkDevice device;
	VkQueryPool queries;
	PFN_vkCmdWriteTimestamp write_timestamp;
	PFN_vkCmdResetQueryPool reset_queries;
	PFN_vkGetQueryPoolResults query_results;
	int timing_tried;
	uint64_t timed_serial[LT2_BAKE_TIMED];
	uint32_t timed_samples[LT2_BAKE_TIMED];
	int timed_slot;
	double ms_per_million;
	uint64_t gpu_nanoseconds;
	double frame_gpu_ms;
	/* the buffers (the texels and the list the lattice's size, the lamps at their most) */
	struct xgpu_vulkan_buffer *texels, *lamps, *list;
	struct xgpu_vulkan_image *still, *direction;
	/* the lattice: its making's number, texels, mesh, triangles, the hash
	of what it is of */
	uint64_t made;
	uint32_t count, mesh, triangles;
	uint64_t geometry[2], still_set[2];
	/* the lamps: their words (xgpu_vulkan_lt2_bake.c's lamp_words), their
	count, hash, and what they were made from (the emitters' set's number,
	lane D's still lights' hash, the suns' hash) */
	uint32_t lamp_used, lamp_count;
	uint64_t lights[2];
	int have_emitters, lamps_uploaded, lamp_written;
	uint64_t inputs;
	float waited, steady;
	/* the key (0: none), and the key with the sky (the bake's without it
	is that, LT2_BAKE_SKYLESS marked) */
	uint64_t key[2], key_sky[2];
	/* (baked without the sky: none whole when it waited LT2_BAKE_SKY_WAIT
	_SECONDS; the seconds the bake under way has waited for it) */
	int skyless;
	float sky_waited;
	/* the bake */
	int state, ready, list_mode, save_pending, present;
	/* (xgpu_vulkan_lt2_bake_serial: one more each bake made whole) */
	uint32_t serial;
	/* the readiness and serial the frame's kernels see (the uniforms' row,
	made in _begin), which the getters say: a bake made whole in a frame's
	draw is the next frame's, for the C and the GPU alike */
	int ready_shown;
	uint32_t serial_shown;
	uint32_t pass, next, list_count, frozen;
	int end_step, refreeze;
	float slice;
	/* bake_changed's boxes kept while a bake is under way (all: too many) */
	float boxes[LT2_BAKE_BOXES][2][3];
	int boxes_count, boxes_all;
	int said_waiting, said_baking;
} bake;

static uint32_t lamp_words[LT2_BAKE_LAMP_WORDS];
static float self_lit[LT2_BAKE_SELF_LIT_MOST][16];

/* ---------- settings */

static uint32_t lt2_bake_setting(const char *name, uint32_t fallback, uint32_t least, uint32_t most)
{
	const char *given = getenv(name);
	long value;

	if (!given || !*given)
		return fallback;
	value = strtol(given, NULL, 10);
	return value < (long)least ? least : value > (long)most ? most : (uint32_t)value;
}

static void lt2_bake_settings(void)
{
	const char *given;

	if (bake.read)
		return;
	bake.read = 1;
	bake.texels_most = lt2_bake_setting("HALO_LT2_BAKE_TEXELS", LT2_BAKE_TEXELS, 1u << 16, 1u << 22);
	bake.samples = lt2_bake_setting("HALO_LT2_BAKE_SAMPLES", LT2_BAKE_SAMPLES, 16u, 1u << 16);
	bake.slice_least = LT2_BAKE_SLICE_LEAST;
	bake.slice_most = LT2_BAKE_SLICE_MOST;
	bake.slice = (float)lt2_bake_setting("HALO_LT2_BAKE_SLICE", LT2_BAKE_SLICE, LT2_BAKE_SLICE_LEAST,
		LT2_BAKE_SLICE_MOST);
	given = getenv("HALO_LT2_BAKE_MS");
	bake.budget_ms = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_BUDGET_MS;
	given = getenv("HALO_LT2_BAKE_FRAME_MS");
	bake.frame_ms = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_FRAME_MS;
}

/* ---------- hashing (FNV-1a, two bases: the key's 128 bits) */

static void lt2_bake_hash(uint64_t hash[2], const void *bytes, size_t size)
{
	const unsigned char *at = bytes;
	size_t k;

	for (k = 0; k < size; k++)
	{
		hash[0] = (hash[0] ^ at[k]) * 0x100000001b3ull;
		hash[1] = (hash[1] ^ at[k]) * 0x100000001b3ull;
	}
}

static void lt2_bake_hash_start(uint64_t hash[2])
{
	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
}

/* ---------- the lamps (lt/lt2_bake.glsl's buffer) */

static float lt2_bake_luminance(const float c[3])
{
	return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

static void lt2_bake_put(uint32_t at, float value)
{
	memcpy(&lamp_words[at], &value, sizeof(value));
}

static float lt2_bake_get(uint32_t at)
{
	float value;

	memcpy(&value, &lamp_words[at], sizeof(value));
	return value;
}

/* a triangle lamp (its first corner, its edges wound so their cross is its
lit side, its radiance); FALSE no room or no light */
static int lt2_bake_triangle(const float c0[3], const float e1[3], const float e2[3], const float radiance[3])
{
	uint32_t at = LT2_BAKE_LAMPS_AT + bake.lamp_count * 16u, k;
	float cross[3], area, power;

	if (bake.lamp_count >= LT2_BAKE_LAMPS_MOST)
		return 0;
	cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
	cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
	cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
	area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
	power = lt2_bake_luminance(radiance) * area * 3.14159265f;
	if (!(power > 0.0f) || !isfinite(power))
		return 0;
	for (k = 0; k < 3; k++)
	{
		lt2_bake_put(at + k, c0[k]);
		lt2_bake_put(at + 4u + k, e1[k]);
		lt2_bake_put(at + 8u + k, e2[k]);
		lt2_bake_put(at + 12u + k, radiance[k]);
	}
	lamp_words[at + 3u] = LT2_BAKE_LAMP_TRIANGLE;
	lt2_bake_put(at + 7u, area);
	lt2_bake_put(at + 11u, 0.0f);
	lt2_bake_put(at + 15u, power);
	bake.lamp_count++;
	return 1;
}

/* a sun (its unit direction toward it, its disk's angular diameter, its
power: lt/indirect.glsl's sun rows), into the header's next */
static void lt2_bake_sun(const float forward[3], const float up[3], const float left[3], float diameter,
	const float power[3])
{
	uint32_t suns = lamp_words[1], at = 4u + suns * 16u, k;

	if (suns >= LT2_BAKE_SUNS || !(lt2_bake_luminance(power) > 0.0f))
		return;
	for (k = 0; k < 3; k++)
	{
		lt2_bake_put(at + k, forward[k]);
		lt2_bake_put(at + 4u + k, power[k]);
		lt2_bake_put(at + 8u + k, up[k]);
		lt2_bake_put(at + 12u + k, left[k]);
	}
	lt2_bake_put(at + 3u, cosf(0.5f * diameter));
	lamp_words[1] = suns + 1u;
}

/* lane D's still lights (point, spot and panel lights the game classed
still and never seen to change): each a record naming its index in lane
D's list, which the bake's kernel reads and evaluates with lane D's own
functions (lt/lt2_lights.glsl: its units, falloff, cone, window and gel),
drawn by its colour's luminance over the sphere */
static void lt2_bake_still_lights(void)
{
	const struct xgpu_vulkan_lt2_light *lights = NULL;
	int count = xgpu_vulkan_lt2_lights_still(&lights), index;

	if (count > LT2_BAKE_STILL_LIGHTS_MOST)
		count = LT2_BAKE_STILL_LIGHTS_MOST;
	for (index = 0; lights && index < count && bake.lamp_count < LT2_BAKE_LAMPS_MOST; index++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + bake.lamp_count * 16u;
		float power = lt2_bake_luminance(lights[index].colour) * 4.0f * 3.14159265f;

		if (!(power > 0.0f) || !isfinite(power))
			continue;
		memset(&lamp_words[at], 0, sizeof(uint32_t) * 16u);
		lamp_words[at + 3u] = LT2_BAKE_LAMP_STILL;
		lamp_words[at + 4u] = (uint32_t)index;
		lt2_bake_put(at + 15u, power);
		bake.lamp_count++;
	}
}

/* the suns of the light list, as the old pass's sun rows take them
(xgpu_vulkan_lt.c's lt_table): its directional records the lightmap lit
directly, but the sky's stand-ins (lt_sky_stand_in: the dome and the wide
fills, the sky map's light here) */
static void lt2_bake_list_suns(void)
{
	const struct xgpu_stream_lt_light *list;
	const char *sky = getenv("HALO_LT_SKY_LIGHT");
	int listed = 0, index, sky_light = !sky || strcmp(sky, "0");

	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	for (index = 0; list && index < listed; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT))
			continue;
		if (sky_light && (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
			((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= LT_SKY_FILL_NARROWEST))
			continue;
		lt2_bake_sun(light->forward, light->up, light->left, light->angular_diameter, light->power);
	}
}

/* the lamps' alias table (Walker; Vose's making), after the lamps */
static void lt2_bake_alias(void)
{
	uint32_t count = bake.lamp_count, alias_at = LT2_BAKE_LAMPS_AT + count * 16u, k, small_count = 0, large_count = 0;
	uint32_t *small, *large;
	float *scaled, total = 0.0f;

	lt2_bake_put(2u, 0.0f);
	if (!count)
		return;
	small = malloc(sizeof(uint32_t) * count);
	large = malloc(sizeof(uint32_t) * count);
	scaled = malloc(sizeof(float) * count);
	if (!small || !large || !scaled)
	{
		free(small);
		free(large);
		free(scaled);
		bake.lamp_count = 0;
		lamp_words[0] = 0;
		return;
	}
	for (k = 0; k < count; k++)
		total += lt2_bake_get(LT2_BAKE_LAMPS_AT + k * 16u + 15u);
	for (k = 0; k < count; k++)
	{
		scaled[k] = lt2_bake_get(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total * (float)count;
		if (scaled[k] < 1.0f)
			small[small_count++] = k;
		else
			large[large_count++] = k;
	}
	while (small_count && large_count)
	{
		uint32_t less = small[--small_count], more = large[--large_count];

		lt2_bake_put(alias_at + 2u * less, scaled[less]);
		lamp_words[alias_at + 2u * less + 1u] = more;
		scaled[more] = scaled[more] + scaled[less] - 1.0f;
		if (scaled[more] < 1.0f)
			small[small_count++] = more;
		else
			large[large_count++] = more;
	}
	while (large_count)
	{
		uint32_t k_left = large[--large_count];

		lt2_bake_put(alias_at + 2u * k_left, 1.0f);
		lamp_words[alias_at + 2u * k_left + 1u] = k_left;
	}
	while (small_count)
	{
		uint32_t k_left = small[--small_count];

		lt2_bake_put(alias_at + 2u * k_left, 1.0f);
		lamp_words[alias_at + 2u * k_left + 1u] = k_left;
	}
	free(small);
	free(large);
	free(scaled);
	lt2_bake_put(2u, total);
}

/* the lamps' words made again from what they come from, their hash */
static void lt2_bake_lamps_make(void)
{
	const struct xgpu_vulkan_lt_emitter *emitters;
	int count = 0, groups = 0, solved = 0, version = 0, index, lit_count;

	memset(lamp_words, 0, sizeof(uint32_t) * LT2_BAKE_LAMPS_AT);
	bake.lamp_count = 0;
	emitters = xgpu_vulkan_lt_emitters(&count, &groups, &solved, &version);
	for (index = 0; emitters && index < count; index++)
	{
		const struct xgpu_vulkan_lt_emitter *emitter = &emitters[index];
		float e1[3], e2[3];
		int k;

		for (k = 0; k < 3; k++)
		{
			e1[k] = emitter->corners[3 + k] - emitter->corners[k];
			e2[k] = emitter->corners[6 + k] - emitter->corners[k];
		}
		(void)lt2_bake_triangle(emitter->corners, e1, e2, emitter->radiance);
	}
	lit_count = xgpu_vulkan_rt_store_emitters(self_lit, LT2_BAKE_SELF_LIT_MOST);
	for (index = 0; index < lit_count; index++)
		(void)lt2_bake_triangle(self_lit[index], self_lit[index] + 4, self_lit[index] + 8, self_lit[index] + 12);
	lt2_bake_still_lights();
	lt2_bake_list_suns();
	lamp_words[0] = bake.lamp_count;
	lt2_bake_alias();
	bake.lamp_used = LT2_BAKE_LAMPS_AT + bake.lamp_count * 18u;
	lt2_bake_hash_start(bake.lights);
	lt2_bake_hash(bake.lights, lamp_words, sizeof(uint32_t) * bake.lamp_used);
	bake.lamps_uploaded = 0;
}

/* what the lamps are made from, cheaply: the emitters' set's number and
presence, lane D's still lights and the list's suns, hashed (their words
read, not made) */
static uint64_t lt2_bake_inputs(void)
{
	const struct xgpu_vulkan_lt2_light *lights = NULL;
	const struct xgpu_stream_lt_light *list;
	int count = 0, groups = 0, solved = 0, version = 0, listed = 0, index;
	uint64_t hash[2];

	lt2_bake_hash_start(hash);
	bake.have_emitters = xgpu_vulkan_lt_emitters(&count, &groups, &solved, &version) != NULL;
	lt2_bake_hash(hash, &version, sizeof(version));
	lt2_bake_hash(hash, &count, sizeof(count));
	count = xgpu_vulkan_lt2_lights_still(&lights);
	if (lights && count > 0)
		lt2_bake_hash(hash, lights, sizeof(*lights) * (size_t)(count < LT2_BAKE_STILL_LIGHTS_MOST ? count :
			LT2_BAKE_STILL_LIGHTS_MOST));
	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	for (index = 0; list && index < listed; index++)
	{
		if (list[index].kind != XGPU_LT_LIGHT_DIRECTIONAL)
			continue;
		lt2_bake_hash(hash, list[index].forward, sizeof(list[index].forward));
		lt2_bake_hash(hash, list[index].power, sizeof(list[index].power));
		lt2_bake_hash(hash, &list[index].angular_diameter, sizeof(float));
		lt2_bake_hash(hash, &list[index].flags, sizeof(uint32_t));
	}
	return hash[0] ^ (hash[1] << 1);
}

/* ---------- the disk cache */

/* the bake's kernels' code into the key: each one's SPIR-V as built in, or
HALO_LT_SHADER_DIR's file of it where one is there (a replay's reloaded
kernels), so a bake made by other code is never read back */
static void lt2_bake_code(uint64_t hash[2])
{
	static const char *const kernels[] = { "lt2_bake.comp", "lt2_bake_clear.comp", "lt2_bake_freeze.comp",
		"lt2_bake_smooth.comp", "lt2_bake_pack.comp" };
	const char *folder = getenv("HALO_LT_SHADER_DIR");
	size_t k;

	for (k = 0; k < sizeof(kernels) / sizeof(kernels[0]); k++)
	{
		const uint32_t *words;
		size_t count;
		FILE *file = NULL;

		if (folder && *folder)
		{
			char path[1100];

			snprintf(path, sizeof(path), "%s/%s.spv", folder, kernels[k]);
			file = fopen(path, "rb");
		}
		if (file)
		{
			unsigned char chunk[4096];
			size_t got;

			while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0)
				lt2_bake_hash(hash, chunk, got);
			fclose(file);
		}
		else if (xgpu_vulkan_lt2_kernel_words(kernels[k], &words, &count) && words)
			lt2_bake_hash(hash, words, count * sizeof(uint32_t));
		lt2_bake_hash(hash, kernels[k], strlen(kernels[k]));
	}
}

/* the cache's folder, made (folders as mkdir -p); FALSE none */
static int lt2_bake_folder(char *folder, size_t size)
{
	const char *chosen = getenv("HALO_LT2_BAKE_CACHE");
	char *slash;

	if (chosen)
	{
		if (!*chosen)
			return 0;
		snprintf(folder, size, "%s", chosen);
	}
	else
	{
#ifdef _WIN32
		const char *local = getenv("LOCALAPPDATA");

		if (!local || !*local)
			return 0;
		snprintf(folder, size, "%s\\OpenH1\\lt2_bake", local);
#else
		const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");

		if (cache && *cache)
			snprintf(folder, size, "%s/openh1/lt2_bake", cache);
		else if (home && *home)
			snprintf(folder, size, "%s/.cache/openh1/lt2_bake", home);
		else
			return 0;
#endif
	}
	for (slash = folder + 1; *slash; slash++)
	{
		if (*slash == '/' || *slash == '\\')
		{
			char kept = *slash;

			*slash = 0;
			mkdir(folder, 0755);
			*slash = kept;
		}
	}
	return !mkdir(folder, 0755) || errno == EEXIST;
}

static int lt2_bake_path(char *path, size_t size)
{
	char folder[1024];

	if (!lt2_bake_folder(folder, sizeof(folder)))
		return 0;
	snprintf(path, size, "%s/%016llx%016llx.bin", folder, (unsigned long long)bake.key[0],
		(unsigned long long)bake.key[1]);
	return 1;
}

static float lt2_bake_half(uint16_t h)
{
	uint32_t sign = (uint32_t)(h & 0x8000u) << 16, exponent = (h >> 10) & 0x1Fu, mantissa = h & 0x3FFu, bits;
	float value;

	if (exponent == 0)
	{
		value = ldexpf((float)mantissa, -24);
		return sign ? -value : value;
	}
	if (exponent == 31)
		bits = sign | 0x7F800000u | (mantissa << 13);
	else
		bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* a packed texel (lt/lt2_bake_pack.comp's: 14 half floats, the lamps,
the back share, the direction, the gather, its moment, then the suns'
four visibilities as unorm bytes) as the bake's 24 words, counts 1 */
static void lt2_bake_unpack(const uint32_t packed[8], float out[24])
{
	float h[14];
	int k;

	for (k = 0; k < 7; k++)
	{
		h[2 * k] = lt2_bake_half((uint16_t)(packed[k] & 0xFFFFu));
		h[2 * k + 1] = lt2_bake_half((uint16_t)(packed[k] >> 16));
	}
	for (k = 0; k < 14; k++)
		if (!isfinite(h[k]))
			h[k] = 0.0f;
	memset(out, 0, sizeof(float) * 24);
	/* (0 the lamps and a count of 1, 1 their direction and the back share,
	2 the suns' visibilities, 3 the gather and a count of 1, 4 its moment,
	5 the gather again, frozen: what a later bake of a box's texels reads) */
	out[0] = h[0];
	out[1] = h[1];
	out[2] = h[2];
	out[3] = 1.0f;
	out[4] = h[4];
	out[5] = h[5];
	out[6] = h[6];
	out[7] = h[3];
	for (k = 0; k < 4; k++)
		out[8 + k] = (float)((packed[7] >> (8 * k)) & 0xFFu) / 255.0f;
	out[12] = h[7];
	out[13] = h[8];
	out[14] = h[9];
	out[15] = 1.0f;
	out[16] = h[10];
	out[17] = h[11];
	out[18] = h[12];
	out[20] = h[7];
	out[21] = h[8];
	out[22] = h[9];
	out[23] = 1.0f;
}

/* the bake read from its file into the texels' buffer: TRUE where there
was one of this key */
static int lt2_bake_load(void)
{
	char path[1200];
	struct lt2_bake_file_header header;
	uint32_t *packed = NULL;
	float *words = NULL;
	FILE *file;
	uint32_t done, chunk = 32768u;
	int ok = 0;

	if (!lt2_bake_path(path, sizeof(path)))
		return 0;
	file = fopen(path, "rb");
	if (!file)
		return 0;
	if (fread(&header, sizeof(header), 1, file) == 1 && !memcmp(header.magic, LT2_BAKE_MAGIC, 8) &&
		header.version == LT2_BAKE_VERSION && header.texels == bake.count && header.triangles == bake.triangles &&
		header.key[0] == bake.key[0] && header.key[1] == bake.key[1])
	{
		packed = malloc(sizeof(uint32_t) * 8u * chunk);
		words = malloc(sizeof(float) * 24u * chunk);
		ok = packed && words;
		for (done = 0; ok && done < bake.count; done += chunk)
		{
			uint32_t n = bake.count - done < chunk ? bake.count - done : chunk, k;

			if (fread(packed, sizeof(uint32_t) * 8u, n, file) != n)
			{
				ok = 0;
				break;
			}
			for (k = 0; k < n; k++)
				lt2_bake_unpack(packed + 8u * k, words + 24u * k);
			xgpu_vulkan_buffer_write(bake.texels, done * LT2_BAKE_TEXEL_BYTES, words, n * LT2_BAKE_TEXEL_BYTES, 0);
		}
	}
	fclose(file);
	free(packed);
	free(words);
	if (ok)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels read from %s", bake.count, path);
	return ok;
}

/* ---------- dispatching */

static int lt2_bake_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t first, uint32_t count,
	uint32_t flags, uint32_t extra, int written)
{
	uint32_t own[4], groups[3], blocks = (count + 63u) / 64u;

	if (!count)
		return 1;
	own[0] = first;
	own[1] = count;
	own[2] = flags;
	own[3] = extra;
	groups[0] = blocks < LT2_BAKE_ROW_GROUPS ? blocks : LT2_BAKE_ROW_GROUPS;
	groups[1] = (blocks + LT2_BAKE_ROW_GROUPS - 1u) / LT2_BAKE_ROW_GROUPS;
	groups[2] = 1;
	return xgpu_vulkan_lt2_dispatch(frame, kernel, groups, own, sizeof(own), &written, 1);
}

/* the bake's work over its texels (a run of them, or the list's) */
static int lt2_bake_all(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t flags)
{
	return lt2_bake_run(frame, kernel, 0u, bake.list_mode ? bake.list_count : bake.count,
		flags | (bake.list_mode ? LT2_BAKE_FROM_LIST : 0u), 0u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL));
}

/* ---------- the bake's steps */

/* a bake to start at the frame's draw (all the texels, or the list's;
the whole one unread till it is whole, a list's texels read meanwhile) */
static void lt2_bake_start(int list_mode)
{
	bake.state = LT2_BAKE_STARTING;
	bake.list_mode = list_mode;
	bake.pass = bake.next = 0;
	bake.frozen = 0;
	bake.end_step = 0;
	bake.sky_waited = 0.0f;
	bake.save_pending = 0;
	if (!list_mode)
		bake.ready = 0;
	bake.said_baking = 0;
}

/* its texels emptied (a dispatch: the draw's) */
static void lt2_bake_empty(struct xgpu_vulkan_lt2_frame *frame)
{
	if (bake.list_mode)
	{
		if (!lt2_bake_all(frame, "lt2_bake_clear.comp", 0u))
			return;
	}
	else
		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_STILL, 0u, bake.count * LT2_BAKE_TEXEL_BYTES, 0u);
	bake.state = LT2_BAKE_BAKING;
}

/* a list bake of the boxes kept (or a whole one); its list written (in
_begin: before any of the frame's dispatches names the buffer) */
static void lt2_bake_boxes(void)
{
	uint32_t *list;
	uint32_t found;

	if (!bake.boxes_count && !bake.boxes_all)
		return;
	if (bake.boxes_all)
	{
		bake.boxes_all = bake.boxes_count = 0;
		lt2_bake_start(0);
		return;
	}
	list = malloc(sizeof(uint32_t) * bake.count);
	found = list ? xgpu_vulkan_rt_store_texels_in((const float (*)[2][3])bake.boxes, bake.boxes_count, list,
		bake.count) : bake.count + 1u;
	bake.boxes_count = 0;
	/* (more than a third of the texels: the whole bake again, cheaper than
	a list and as good) */
	if (found > bake.count / 3u)
	{
		free(list);
		lt2_bake_start(0);
		return;
	}
	if (found)
	{
		xgpu_vulkan_buffer_write(bake.list, 0, list, found * (uint32_t)sizeof(uint32_t), 0);
		bake.list_count = found;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels in the changed boxes baked again", found);
		lt2_bake_start(1);
	}
	free(list);
}

/* the whole bake packed, read back and written to its file (one wait for
the GPU, once a bake) */
static void lt2_bake_save(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_image *pack;
	struct lt2_bake_file_header header;
	char path[1200], temporary[1300];
	uint32_t height = (2u * bake.count + LT2_BAKE_PACK_WIDTH - 1u) / LT2_BAKE_PACK_WIDTH, *words = NULL;
	FILE *file;
	int saved = 0;

	bake.save_pending = 0;
	if (!lt2_bake_path(path, sizeof(path)))
		return;
	pack = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH, height);
	if (!pack)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, pack);
	if (lt2_bake_run(frame, "lt2_bake_pack.comp", 0u, bake.count, 0u, LT2_BAKE_PACK_WIDTH, LT2_IMAGE_OWN_STILL) &&
		xgpu_vulkan_read_words(pack, 0, &words) > 0 && words)
	{
		memset(&header, 0, sizeof(header));
		memcpy(header.magic, LT2_BAKE_MAGIC, 8);
		header.version = LT2_BAKE_VERSION;
		header.texels = bake.count;
		header.triangles = bake.triangles;
		header.samples = bake.samples;
		header.key[0] = bake.key[0];
		header.key[1] = bake.key[1];
		/* (written whole under another name, then renamed: a process
		killed while it writes leaves no file) */
		snprintf(temporary, sizeof(temporary), "%s.tmp", path);
		file = fopen(temporary, "wb");
		if (file)
		{
			int written = fwrite(&header, sizeof(header), 1, file) == 1 &&
				fwrite(words, sizeof(uint32_t) * 8u, bake.count, file) == bake.count;

			if (!fclose(file) && written)
			{
				remove(path);
				saved = !rename(temporary, path);
			}
			if (!saved)
				remove(temporary);
		}
	}
	free(words);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
	xgpu_vulkan_image_destroy(pack);
	if (saved)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels written to %s", bake.count, path);
	else
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: not written to %s", path);
}

/* the bake's timestamps' pool and functions, once (FALSE: no timing: the
slice its least budget's at a guessed rate) */
static int lt2_bake_timing(void)
{
	struct xgpu_vulkan_fsr_device device;
	PFN_vkCreateQueryPool create;
	VkQueryPoolCreateInfo info;

	if (bake.queries || bake.timing_tried)
		return bake.queries != VK_NULL_HANDLE;
	bake.timing_tried = 1;
	if (!(xgpu_vulkan_rt_timestamp_period() > 0.0f))
		return 0;
	xgpu_vulkan_lt2_device(&device);
	bake.device = device.device;
	create = (PFN_vkCreateQueryPool)device.get_device_proc_addr(device.device, "vkCreateQueryPool");
	bake.write_timestamp = (PFN_vkCmdWriteTimestamp)device.get_device_proc_addr(device.device, "vkCmdWriteTimestamp");
	bake.reset_queries = (PFN_vkCmdResetQueryPool)device.get_device_proc_addr(device.device, "vkCmdResetQueryPool");
	bake.query_results = (PFN_vkGetQueryPoolResults)device.get_device_proc_addr(device.device,
		"vkGetQueryPoolResults");
	if (!create || !bake.write_timestamp || !bake.reset_queries || !bake.query_results)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	info.queryType = VK_QUERY_TYPE_TIMESTAMP;
	info.queryCount = 2u * LT2_BAKE_TIMED;
	if (create(bake.device, &info, NULL, &bake.queries) != VK_SUCCESS)
		bake.queries = VK_NULL_HANDLE;
	return bake.queries != VK_NULL_HANDLE;
}

/* a timestamp of the slot's (0 its first, 1 its last), outside the passes,
in the stream's order (the first resets the pair) */
static void lt2_bake_stamp(int slot, int last)
{
	VkCommandBuffer commands;

	xgpu_vulkan_outside_kernel("lt2 bake time");
	commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	if (!last)
		bake.reset_queries(commands, bake.queries, (uint32_t)(2 * slot), 2);
	bake.write_timestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, bake.queries, (uint32_t)(2 * slot + last));
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_outside_kernel(NULL);
}

/* the slots the GPU is past read: each one's milliseconds a million samples,
the measure kept as a mean that follows the last few */
static void lt2_bake_timing_read(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	int slot;

	for (slot = 0; slot < LT2_BAKE_TIMED; slot++)
	{
		uint64_t stamps[2];
		double ms;

		if (!bake.timed_serial[slot] || bake.timed_serial[slot] > completed)
			continue;
		if (bake.query_results(bake.device, bake.queries, (uint32_t)(2 * slot), 2, sizeof(stamps), stamps,
			sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && stamps[1] > stamps[0] &&
			bake.timed_samples[slot])
		{
			ms = (double)(stamps[1] - stamps[0]) * (double)xgpu_vulkan_rt_timestamp_period() * 1.0e-6;
			ms = ms * 1.0e6 / (double)bake.timed_samples[slot];
			bake.ms_per_million = bake.ms_per_million > 0.0 ? 0.7 * bake.ms_per_million + 0.3 * ms : ms;
		}
		bake.timed_serial[slot] = 0;
	}
}

/* this frame's slice of the bake: passes of one sample a texel, the
rounds' freezes at their starts, the smoothing at the end */
static void lt2_bake_slice(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t work = bake.list_mode ? bake.list_count : bake.count, round = bake.samples / 10u;
	uint32_t budget, done = 0;
	int dispatches = 0, timed = lt2_bake_timing(), slot = bake.timed_slot;
	uint64_t nanoseconds;
	int measured;

	/* (the slice from the GPU time it may take: its least budget, more
	where the frame (the backend's GPU time a frame, less the bake's own)
	leaves room under the frame's time; at the measured rate, the first
	slices at a guessed one) */
	if (timed)
		lt2_bake_timing_read();
	nanoseconds = xgpu_vulkan_gpu_nanoseconds(&measured);
	if (measured && bake.gpu_nanoseconds && nanoseconds > bake.gpu_nanoseconds)
		bake.frame_gpu_ms = (double)(nanoseconds - bake.gpu_nanoseconds) * 1.0e-6;
	bake.gpu_nanoseconds = measured ? nanoseconds : 0;
	if (bake.ms_per_million > 0.0)
	{
		double own = bake.ms_per_million * bake.slice * 1.0e-6, room = bake.budget_ms;

		if (bake.frame_gpu_ms > 0.0)
		{
			double rest = bake.frame_gpu_ms - own, spare = (double)bake.frame_ms - rest;

			room = spare > room ? spare : room;
			room = room > LT2_BAKE_BUDGET_MOST_MS ? LT2_BAKE_BUDGET_MOST_MS : room;
		}
		bake.slice = (float)(room / bake.ms_per_million * 1.0e6);
	}
	bake.slice = bake.slice < (float)bake.slice_least ? (float)bake.slice_least :
		bake.slice > (float)bake.slice_most ? (float)bake.slice_most : bake.slice;
	budget = (uint32_t)bake.slice;
	if (timed && !bake.timed_serial[slot])
		lt2_bake_stamp(slot, 0);
	else
		timed = 0;
	if (!bake.said_baking)
	{
		bake.said_baking = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels%s, %u samples each, %u lamps, %u suns", work,
			bake.list_mode ? " (changed)" : "", bake.samples, bake.lamp_count, lamp_words[1]);
	}
	while (budget && bake.state == LT2_BAKE_BAKING && dispatches++ < LT2_BAKE_DISPATCHES)
	{
		uint32_t n;

		if (!bake.next)
		{
			if (bake.pass == bake.samples)
			{
				/* (the gather's means copied, then smoothed from the copy,
				then the whole light frozen from it for a later bake of
				boxes to read: each step once, the next frame on from the
				one not done) */
				if (bake.end_step == 0 && lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP | LT2_BAKE_GATHER))
					bake.end_step = 1;
				if (bake.end_step == 1 && lt2_bake_all(frame, "lt2_bake_smooth.comp", 0u))
					bake.end_step = 2;
				if (bake.end_step == 2 && lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP))
					bake.end_step = 3;
				if (bake.end_step != 3)
					break;
				bake.state = LT2_BAKE_WHOLE;
				bake.serial++;
				bake.save_pending = !bake.list_mode;
				bake.ready = 1;
				bake.list_mode = 0;
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: whole");
				break;
			}
			/* (the rounds: four freezes, a tenth of the samples apart, each
			round's gather one bounce over the last's whole light; the
			first's reads none) */
			if (bake.pass && round && bake.frozen != bake.pass && bake.pass % round == 0u && bake.pass <= 4u * round)
			{
				if (!lt2_bake_all(frame, "lt2_bake_freeze.comp", 0u))
					break;
				bake.frozen = bake.pass;
			}
		}
		n = work - bake.next < budget ? work - bake.next : budget;
		if (!lt2_bake_run(frame, "lt2_bake.comp", bake.next, n, bake.list_mode ? LT2_BAKE_FROM_LIST : 0u, 0u,
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
			break;
		budget -= n;
		done += n;
		bake.next += n;
		if (bake.next == work)
		{
			bake.next = 0;
			bake.pass++;
		}
	}
	if (timed)
	{
		lt2_bake_stamp(slot, 1);
		bake.timed_serial[slot] = xgpu_vulkan_serial();
		bake.timed_samples[slot] = done;
		bake.timed_slot = (slot + 1) % LT2_BAKE_TIMED;
	}
}

/* ---------- the lane's entries */

void xgpu_vulkan_lt2_bake_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *row = frame->common->lane[LT2_LANE_STILL], texels;
	struct xgpu_vulkan_image *sky = xgpu_vulkan_lt_sky_image();
	uint64_t made = 0, inputs;

	memset(row, 0, sizeof(frame->common->lane[0]));
	bake.present = 0;
	bake.ready_shown = 0;
	lt2_bake_settings();
	if (sky)
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY, sky);
	/* (no lattice this frame (no structure in its scene: a load's frames):
	the bake kept as it is, unread, till it is back) */
	texels = xgpu_vulkan_rt_store_lattice(bake.texels_most, &made);
	if (!texels)
		return;
	/* (the texels' and the list's buffers the lattice's size, made again
	for another's: the old ones freed once the GPU is past them) */
	if (bake.texels && bake.room != texels)
	{
		xgpu_vulkan_lt2_buffer_free(bake.texels);
		xgpu_vulkan_lt2_buffer_free(bake.list);
		bake.texels = bake.list = NULL;
	}
	if (!bake.texels)
	{
		bake.texels = xgpu_vulkan_lt2_buffer(texels * LT2_BAKE_TEXEL_BYTES);
		bake.list = xgpu_vulkan_lt2_buffer(texels * (uint32_t)sizeof(uint32_t));
		bake.room = texels;
		/* (a buffer new: whatever bake was in the old one gone) */
		bake.made = 0;
	}
	if (!bake.lamps)
		bake.lamps = xgpu_vulkan_lt2_buffer(LT2_BAKE_LAMP_WORDS * (uint32_t)sizeof(uint32_t));
	if (!bake.texels || !bake.lamps || !bake.list)
		return;
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL, bake.texels);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
	/* (a new lattice: a new structure, or the same made again; its bake
	from its cache or made) */
	if (made != bake.made || texels != bake.count)
	{
		bake.made = made;
		bake.count = texels;
		bake.state = LT2_BAKE_WAITING;
		bake.ready = 0;
		bake.waited = bake.steady = 0.0f;
		bake.inputs = 0;
		bake.key[0] = bake.key[1] = 0;
		bake.boxes_count = bake.boxes_all = 0;
		bake.said_waiting = 0;
		if (!xgpu_vulkan_rt_store_info(&bake.mesh, &bake.triangles, bake.geometry))
		{
			bake.state = LT2_BAKE_NONE;
			return;
		}
	}
	/* (the still objects, XGPU_VULKAN_INSTANCE_STILL: their set in the
	key; those that came or went since the last frame baked again, a
	demoted one's place too; a set that changes before the bake begins
	keeps it waiting) */
	{
		float still_boxes[LT2_BAKE_BOXES][2][3];
		uint64_t before[2];
		int changes;

		memcpy(before, bake.still_set, sizeof(before));
		changes = xgpu_vulkan_rt_store_still(bake.still_set, still_boxes, LT2_BAKE_BOXES, bake.state == LT2_BAKE_WAITING);
		if (memcmp(before, bake.still_set, sizeof(before)))
			bake.steady = 0.0f;
		if (changes > LT2_BAKE_BOXES)
		{
			if (bake.state == LT2_BAKE_BAKING || bake.state == LT2_BAKE_WHOLE)
				bake.boxes_all = 1;
		}
		else if (changes > 0)
			xgpu_vulkan_lt2_bake_changed((const float (*)[2][3])still_boxes, changes);
	}
	bake.waited += frame->delta > 0.0f ? frame->delta : 0.0f;
	bake.steady += frame->delta > 0.0f ? frame->delta : 0.0f;
	/* (the lamps made again where what they come from changed; the bake
	again only where they did: a set sent again the same is the same) */
	inputs = lt2_bake_inputs() ^ bake.made;
	if (inputs != bake.inputs)
	{
		uint64_t before[2];

		bake.inputs = inputs;
		memcpy(before, bake.lights, sizeof(before));
		lt2_bake_lamps_make();
		if (!memcmp(before, bake.lights, sizeof(before)) && bake.lamp_written)
			bake.lamps_uploaded = 1;
		bake.lamp_written = 1;
		/* (a whole bake under way begun again; a whole one kept: what a
		light's change reaches is lane D's boxes', baked again from them,
		lt2_bake_boxes) */
		if (memcmp(before, bake.lights, sizeof(before)))
		{
			bake.steady = 0.0f;
			if ((bake.state == LT2_BAKE_STARTING || bake.state == LT2_BAKE_BAKING) && !bake.list_mode)
			{
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still lights changed while it baked: begun again");
				bake.state = LT2_BAKE_WAITING;
				bake.ready = 0;
			}
		}
	}
	/* (the buffers' writes here, before the frame's dispatches name them:
a buffer a submission has read is renamed by a write, a whole copy) */
	if (!bake.lamps_uploaded)
	{
		xgpu_vulkan_buffer_write(bake.lamps, 0, lamp_words, bake.lamp_used * (uint32_t)sizeof(uint32_t), 0);
		bake.lamps_uploaded = 1;
	}
	/* (waiting: for the level's emitters' set (a few frames' records), or a
	while for a level with none; then the cache, else a bake) */
	if (bake.state == LT2_BAKE_WAITING && (bake.have_emitters || bake.waited >= LT2_BAKE_WAIT_SECONDS) &&
		bake.steady >= LT2_BAKE_STEADY_SECONDS)
	{
		uint32_t settings[3];
		int loaded;

		/* (what changed before it begins is in it) */
		bake.boxes_count = bake.boxes_all = 0;
		lt2_bake_hash_start(bake.key);
		settings[0] = LT2_BAKE_VERSION;
		settings[1] = bake.samples;
		settings[2] = bake.count;
		lt2_bake_hash(bake.key, settings, sizeof(settings));
		lt2_bake_hash(bake.key, bake.geometry, sizeof(bake.geometry));
		lt2_bake_hash(bake.key, bake.lights, sizeof(bake.lights));
		lt2_bake_hash(bake.key, bake.still_set, sizeof(bake.still_set));
		lt2_bake_code(bake.key);
		memcpy(bake.key_sky, bake.key, sizeof(bake.key));
		bake.skyless = 0;
		/* (the cache: the bake with the sky, or where there is no whole sky
		map now, one made without it, a level whose sky is never drawn) */
		loaded = lt2_bake_load();
		if (!loaded && !frame->common->sky[0])
		{
			bake.key[0] ^= LT2_BAKE_SKYLESS;
			loaded = bake.skyless = lt2_bake_load();
			if (!loaded)
				memcpy(bake.key, bake.key_sky, sizeof(bake.key));
		}
		if (loaded)
		{
			/* (its texels' whole light frozen from what was read, layer 5,
			for a later bake of boxes to read: at the draw) */
			bake.refreeze = 1;
			bake.state = LT2_BAKE_WHOLE;
			bake.serial++;
			bake.ready = 1;
			bake.save_pending = 0;
		}
		else
			lt2_bake_start(0);
	}
	if (bake.state == LT2_BAKE_WHOLE && !bake.save_pending)
		lt2_bake_boxes();
	bake.present = bake.state != LT2_BAKE_NONE;
	bake.ready_shown = bake.ready && bake.present;
	bake.serial_shown = bake.serial;
	row[0] = (uint32_t)bake.ready_shown;
	row[1] = bake.count;
	row[2] = bake.mesh;
}

void xgpu_vulkan_lt2_still_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3];
	int written[2] = { LT2_IMAGE_STILL, LT2_IMAGE_STILL_DIRECTION };

	if (bake.present && bake.texels && bake.lamps && bake.list)
	{
		const float (*boxes)[2][3] = NULL;
		int changed = xgpu_vulkan_lt2_lights_changed(&boxes);

		/* (what lane D's lights' changes reach this frame: baked again
		once the bake is whole, lt2_bake_boxes) */
		if (changed > 0 && boxes)
			xgpu_vulkan_lt2_bake_changed(boxes, changed);
		if (bake.state == LT2_BAKE_WHOLE && bake.refreeze && !bake.list_mode &&
			lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP))
			bake.refreeze = 0;
		if (bake.state == LT2_BAKE_STARTING)
			lt2_bake_empty(frame);
		/* (the sky: a bake made without it (none whole when it waited) made
		again, all of it, once the sky map is whole) */
		if (bake.skyless && frame->common->sky[0] &&
			(bake.state == LT2_BAKE_BAKING || bake.state == LT2_BAKE_WHOLE) && !bake.list_mode)
		{
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the sky map whole: baked again with the sky");
			bake.skyless = 0;
			memcpy(bake.key, bake.key_sky, sizeof(bake.key));
			lt2_bake_start(0);
			lt2_bake_empty(frame);
		}
		if (bake.state == LT2_BAKE_BAKING)
		{
			/* (samples only from frames whose sky map is whole (#1716); a
			level whose sky never is, an interior's, baked without the sky
			after LT2_BAKE_SKY_WAIT_SECONDS: its rays that leave the scene
			read no sky (lt2_sky_made: the frame's whole bit), the light a
			level with no visible sky has) */
			if (frame->common->sky[0] || bake.skyless)
				lt2_bake_slice(frame);
			else
			{
				bake.sky_waited += frame->delta > 0.0f ? frame->delta : 0.0f;
				if (!bake.said_waiting)
				{
					bake.said_waiting = 1;
					host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: no samples until the sky map is whole (at most %.0f s)",
						(double)LT2_BAKE_SKY_WAIT_SECONDS);
				}
				if (bake.sky_waited >= LT2_BAKE_SKY_WAIT_SECONDS && !bake.list_mode)
				{
					host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: no whole sky map in %.0f s: baked without the sky",
						(double)LT2_BAKE_SKY_WAIT_SECONDS);
					bake.skyless = 1;
					bake.key[0] = bake.key_sky[0] ^ LT2_BAKE_SKYLESS;
					bake.key[1] = bake.key_sky[1];
					lt2_bake_slice(frame);
				}
				else if (bake.sky_waited >= LT2_BAKE_SKY_WAIT_SECONDS)
					lt2_bake_slice(frame);
			}
		}
		if (bake.state == LT2_BAKE_WHOLE && bake.save_pending)
			lt2_bake_save(frame);
	}

	bake.still = xgpu_vulkan_lt2_image(bake.still, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	bake.direction = xgpu_vulkan_lt2_image(bake.direction, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!bake.still || !bake.direction)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL, bake.still);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL_DIRECTION, bake.direction);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (xgpu_vulkan_lt2_dispatch(frame, "lt2_still.comp", groups, NULL, 0, written, 2))
		frame->still = bake.still;
}

void xgpu_vulkan_lt2_bake_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_still.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_clear.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_freeze.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_smooth.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_pack.comp");
}

/* (not yet in the contract's header: lane G's) one more each time a bake is
made whole: a whole one (or read from the cache), or the texels of
bake_changed's boxes baked again; a reader that saw a change compares it
with the number it had then */
/* (as the frame's kernels see the bake: _begin's. A reader that starts work
on the bake's readiness in its draw (lane H's reflection scales measured
from it, lane G's probes filled) reads it with its kernels, whose uniforms'
row was made in _begin: a bake made whole later in the frame (its last
slice, in _still_draw) is no bake to them until the next frame's) */
uint32_t xgpu_vulkan_lt2_bake_serial(void)
{
	return bake.serial_shown;
}

int xgpu_vulkan_lt2_bake_ready(void)
{
	return bake.ready_shown;
}

void xgpu_vulkan_lt2_bake_changed(const float (*boxes)[2][3], int count)
{
	int index;

	/* (a bake not yet begun takes the world as it is when it begins) */
	if (!boxes || count <= 0 || bake.state == LT2_BAKE_NONE || bake.state == LT2_BAKE_WAITING ||
		(bake.state == LT2_BAKE_STARTING && !bake.list_mode))
		return;
	/* (kept until the bake under way is whole: then baked again, the
	texels in them alone) */
	for (index = 0; index < count; index++)
	{
		if (bake.boxes_count >= LT2_BAKE_BOXES)
		{
			bake.boxes_all = 1;
			break;
		}
		memcpy(bake.boxes[bake.boxes_count++], boxes[index], sizeof(bake.boxes[0]));
	}
}

/* ---------- the replay's views of lt2 (xgpu_vulkan_lt2.h's) */

static struct
{
	struct xgpu_vulkan_image *light, *vis, *direct, *still;
} lt2_view;

void xgpu_vulkan_lt2_view_keep(const struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *light)
{
	lt2_view.light = light;
	lt2_view.vis = frame->vis;
	lt2_view.direct = frame->direct;
	lt2_view.still = frame->still;
}

int xgpu_vulkan_lt2_view_read(int which, float **values, uint32_t *width, uint32_t *height)
{
	float *light = NULL;
	uint32_t *vis = NULL;
	uint16_t *direct = NULL, *still = NULL;
	uint32_t w, h, x, y, light_width;
	int ok = 0;

	*values = NULL;
	if (!lt2_view.light || !lt2_view.vis)
		return 0;
	w = xgpu_vulkan_image_description(lt2_view.vis)->width;
	h = xgpu_vulkan_image_description(lt2_view.vis)->height;
	light_width = xgpu_vulkan_image_description(lt2_view.light)->width;
	if (light_width < 2u * w || xgpu_vulkan_image_description(lt2_view.light)->height < h)
		return 0;
	/* (the lanes' images at the vis's size, else left out) */
	if (lt2_view.direct && (xgpu_vulkan_image_description(lt2_view.direct)->width != w ||
		xgpu_vulkan_image_description(lt2_view.direct)->height != h))
		lt2_view.direct = NULL;
	if (lt2_view.still && (xgpu_vulkan_image_description(lt2_view.still)->width != w ||
		xgpu_vulkan_image_description(lt2_view.still)->height != h))
		lt2_view.still = NULL;
	if (which == 0 ? xgpu_vulkan_read_floats(lt2_view.light, 0, &light) != 1 :
		xgpu_vulkan_read_words(lt2_view.vis, 0, &vis) != 1 ||
		(lt2_view.direct && xgpu_vulkan_read_halves(lt2_view.direct, 0, &direct) != 1) ||
		(lt2_view.still && xgpu_vulkan_read_halves(lt2_view.still, 0, &still) != 1))
		goto done;
	*values = malloc((size_t)w * h * 4 * sizeof(float));
	if (!*values)
		goto done;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
		{
			size_t at = (size_t)y * w + x;
			float *out = *values + at * 4;

			if (which == 0)
			{
				memcpy(out, light + ((size_t)y * light_width + x) * 4, 3 * sizeof(float));
				out[3] = 1.0f;
				continue;
			}
			out[0] = vis[at * 4] == LT2_VIS_NONE ? (float)LT2_VIS_KIND_NONE : (float)(vis[at * 4 + 3] >> 24);
			out[1] = direct ? lt2_bake_half(direct[at * 4 + 3]) : 0.0f;
			out[2] = still && lt2_bake_half(still[at * 4 + 3]) > 0.0f ? 1.0f : 0.0f;
			out[3] = 0.0f;
		}
	*width = w;
	*height = h;
	ok = 1;
done:
	if (!ok)
	{
		free(*values);
		*values = NULL;
	}
	free(light);
	free(vis);
	free(direct);
	free(still);
	return ok;
}
