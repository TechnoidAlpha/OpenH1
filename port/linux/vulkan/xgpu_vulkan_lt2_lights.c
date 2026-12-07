/*
XGPU_VULKAN_LT2_LIGHTS.C

lt2, lane D: the frame's suns, changing lights and still lights, and the world
grid of the changing lights that can reach each place (xgpu_vulkan_lt2.h's
lane D; the layouts and the rules in xgpu_vulkan_lt2_lights_grid.h, whose .c
does the work without Vulkan). Read from what the game already sends: the
window's light list (xgpu_vulkan_lt_lights.h: its records, the classes and
changes of #1706) and the dynamic lights' block and cells (the flashlight's
cookie, the panels' mask). lt2 skips the old pass's frame, so its light table
is never made: the rows here are made as lt_table makes them, from the same
sources, with the same power, ranges, cones and gels.

The GPU reads them through lt/lt2_lights.glsl alone:
  LT2_IMAGE_LIGHTS      RGBA32F, LT2_LIGHT_TEXELS x the rows' room: a light a
                        row (made again, larger, when the frame's lights
                        outgrow it)
  LT2_IMAGE_OWN_LIGHTS  RGBA32_UINT, LT2_GRID_WIDTH x LT2_GRID_HEIGHT: the grid's
                        entries, then the flashlight's cookie and the game's
                        distance attenuation (the cells' falloff)
  LT2_BUFFER_OWN_LIGHTS + 2  the cells' lists (a word a light: its slot; made
                        again, larger, when they outgrow it)
  the lane's row of the uniforms: x the suns, y the changing lights' slots in
  use (the highest plus 1), z the still lights, w 1 where the cookie is there
  (and the falloff: both are the dynamic lights' cells')
Both images are kept between frames; each frame uploads the lights' rows in
use and the grid's entries that changed.

The cube gels the lights name are the hit set's gel entries (set 1 binding
4: each scene texture slot's cube, so every gel has its entry).

THE LIGHT IN THE AIR (lt/lt2_lights_air.comp): the light grid the
transparents read (xgpu.h's XGPU_LT_GRID_*, the old pass's layout and
binding: xgpu_vulkan_lt_grid_set), so that a lit effect (smoke, dust, steam)
and a transparent the game lights by its model lighting take the scene's
light where they are (the suns through their shadows, lane G's probes'
still light, the changing lights near them) in place of the game's vertex
light; the draws' code is xgpu_spirv.c's as the old pass had it. Made each
frame after the lights, at every cell in front of the surfaces
(lt/lt2_lights_air_mark.comp: its readers are drawn after it, anywhere
before the surface behind them); the cells behind them not live (the
draws' classic light there). Where it is not made (no
pipeline yet), none is bound and the draws keep the classic light.
HALO_LT2_AIR=0 (checking): none made.

THE OBJECTS' GLOWS (lt/lt2_lights_glow.comp): each glowing object near the
eye (xgpu_vulkan_rt_glowing: a rigid object's model material whose
self-illumination colour is not black, a GLOW instance's additive parts, a
held weapon's too) summed on the GPU over its glowing triangles, each as a
ray meeting it sees it (its emission alone: no light it receives), into a
summary of fixed size in host memory, read once the GPU is done with it (a
frame or two later), kept in its mesh's space and placed by the instance's
transform each frame, summed again on a budget (LT2_GLOW_REFRESH), and taken
by the lights' list as a light of its own (lt2_lamps: the strongest 8 at
the eye, a point at the glow's light-weighted middle, its owner unlit by
it). Said once a map: how many were taken and the strongest's power.
Its power scene-referred: what the triangles draw (display-referred, at
most white) times its material's glow light (xgpu_vulkan_lt2_material_glow_light:
x1 but for lamps, port/assets/rt/materials.toml; emission_scale on top), so a needler's crystals, a plasma grenade or a Covenant
lamp carried about light the ground and the bodies near them as the
level's own lamps do, with their traced shadows. Its reach ends where its
light falls under LT2_LAMP_LEAST (xgpu_vulkan_lt2_lights_grid.h): a
needler's about 11 to 13 world units. On by default; HALO_LT2_GLOWS=0
turns it off.

THE EFFECTS' AND CONTRAILS' GLOWS: the list's records of their own source
(XGPU_LT_LIGHT_SOURCE_EFFECT: lt_lights.c's lt_glows_append, which places,
smooths and budgets them), each taken as a changing light as its record
says. HALO_LT2_EFFECT_GLOWS=0 (checking) leaves them out.

A held weapon's instances are its holder's (world_rt.c: its owner the
holder's), so the holder is neither lit by its own weapon's glow nor casts
its shadow: an Elite's needler lights the ground about it, not the Elite.
A dropped one is its own: it lights and is shadowed by everything about.

(The replay's crash at its exit with this on, glibc's "double free or
corruption" or a SIGSEGV in NVIDIA's SPIR-V compiler's thread, was not
the glows': the replay returned from main into exit() with the driver's
own threads still compiling; it ends with _exit now, as the game does:
tools/halo_replay.c.)

NO CAPS: every changing light the frame has gets a row, every light that
reaches a cell is in its list, every glowing instance is summed (a new one
the frame it is found) and taken: the rows, the lists, the glows' room grow
to the counts (xgpu_vulkan_lt2_lights_grid.h). HALO_LT2_LIGHTS_LOG=1
(checking): each second, the lights, the cells made and the longest list,
and the peaks since the map's start (lights, the longest list, the lists'
words, the glowing instances); with the glows on, how many were read and
taken and the strongest's power and reach. HALO_LT2_LIGHTS_COPIES=N
(checking): each changing light made N lights at its place, each with its
share of its light (in the game's gamma where it is drawn so, as the game
shares a light among its markers): the same picture from N times the
lights (none may be lost: the stress check of no caps).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_lights_grid.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_lt.h"
#include "../game/lt_sky_fill.h"
#include "host.h"
#include "xgpu.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(struct xgpu_vulkan_lt2_light) == 4 * 4 * sizeof(float), "a light's record: 4 texels");
_Static_assert(LT2_SHAPE_POINT == LT2_LIGHT_POINT && LT2_SHAPE_SPOT == LT2_LIGHT_SPOT &&
	LT2_SHAPE_PANEL == LT2_LIGHT_PANEL && LT2_SHAPE_SUN == LT2_LIGHT_SUN && LT2_SHAPE_LINE == LT2_LIGHT_LINE,
	"the shapes");
_Static_assert(LT2_COOKIE_SIZE == XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE_SIZE, "the cookie's size");
_Static_assert(LT2_FALLOFF_VALUES == XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_FALLOFF, "the falloff's values");
_Static_assert(XGPU_LT_GRID_WIDTH == 160 && XGPU_LT_GRID_HEIGHT == 90 && XGPU_LT_GRID_DEPTH == 64,
	"lt/lt2_lights_air.comp's AIR_*");

/* the light in the air: its image and the effects' rectangles (their
slots), its kernels; the lit kernel's own (lane F's two rows, which
lt2_direct.glsl declares) and the marking kernel's (its LT2_OWN); the
buffer (LT2_BUFFER_OWN_LIGHTS: the dispatch and count, each column's mask,
the list of cells) */
#define LT2_AIR_IMAGE (LT2_IMAGE_OWN_LIGHTS + 1)
#define LT2_AIR_KERNEL "lt2_lights_air.comp"
#define LT2_AIR_MARK_KERNEL "lt2_lights_air_mark.comp"
#define LT2_AIR_BUFFER_BYTES \
	(4u * (4u + 2u * XGPU_LT_GRID_WIDTH * XGPU_LT_GRID_HEIGHT + XGPU_LT_GRID_WIDTH * XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH))
struct lt2_air_own
{
	uint32_t tiles[4], lists[4];
	/* x the frame's number (1 on; 0 none: no history), the sun's history's
	stamp (lt/lt2_lights_air.comp's own.air) */
	uint32_t air[4];
	/* the open air's still light past the probes: the sky tag's mean
	radiance (xgpu_vulkan_lt2_sky_tag_mean; w 0) */
	float sky[4];
};
/* the first sun's visibility's history (lt/lt2_lights_air.comp's
AIR_SUN_NOW, _BEFORE): this frame's written, the frame before's read, the
two images in turn */
#define LT2_AIR_SUN_NOW (LT2_IMAGE_OWN_LIGHTS + 3)
#define LT2_AIR_SUN_BEFORE (LT2_IMAGE_OWN_LIGHTS + 4)
struct lt2_air_mark_own
{
	float mode[4];
	int32_t corners[4];
};

/* the objects' glows (lt/lt2_lights_glow.comp): its buffer slot, the jobs
(xgpu_vulkan_rt_glowing's: every glowing instance of the frame, the room
grown to hold them), each job's summary's words after the jobs, the buffers
in turn (host memory: written by the CPU, the summaries by the GPU, read
once it is done; each grown to the jobs a frame sums, from
LT2_GLOW_BUFFER_JOBS) */
#define LT2_GLOW_KERNEL "lt2_lights_glow.comp"
#define LT2_GLOW_SLOT (LT2_BUFFER_OWN_LIGHTS + 1)
#define LT2_GLOW_JOBS_FIRST 256
#define LT2_GLOW_BUFFER_JOBS 64
#define LT2_GLOW_SUMMARY_WORDS 20u
#define LT2_GLOW_BYTES(jobs) (4u * (uint32_t)(jobs) * (XGPU_VULKAN_RT_GLOW_JOB_WORDS + LT2_GLOW_SUMMARY_WORDS))
#define LT2_GLOW_TURNS 4
/* (a glow's emitted radiance over what it draws: its material's
xgpu_vulkan_lt2_material_glow_light, the still objects' glows' in the bake
too; a GLOW instance's its first glow's material's) */
/* the glows' summaries kept (each glowing instance's mesh and material, of
its owner: its glow's power, middle, weight and area in its mesh's space,
which its instance's transform places each frame; the room grown as the
glows are many, from LT2_GLOW_KEPT), and how many are summed again a frame:
every glow new to the frame (none summed yet) the frame it is found, then
LT2_GLOW_REFRESH more of those summed longest ago: a glow's emission
changes only as its colours or its glow's animation do, so the kernel sums
each glowing instance once in about count / LT2_GLOW_REFRESH frames, not
every one every frame (0.58 ms a frame on an RTX 4090 at a50's firefight,
47 glowing objects) */
#define LT2_GLOW_KEPT 512
#define LT2_GLOW_REFRESH 8
struct lt2_glow_turn
{
	struct xgpu_vulkan_buffer *buffer;
	/* its buffer's room (jobs); the submission its summaries are made in (0
	none yet), its jobs' count, their kept entries and those entries' keys
	as asked (room of them), whether it was read */
	int capacity;
	uint64_t serial;
	int count, read, room;
	int *kept;
	uint32_t (*keys)[3];
};
struct lt2_glow_kept
{
	/* owner, mesh, material (XGPU_VULKAN_RT_GLOW_ALL: a GLOW instance's);
	the frames it was last listed and last asked for (0 never); whether it
	has a summary */
	uint32_t key[3], seen, asked;
	int has;
	/* (shape: its glowing area's middle, by area alone; spread: that
	area's covariance about it, xx, yy, zz, xy, xz, yz; in its mesh's
	space) */
	float power[3], middle[3], weight, area, shape[3], spread[6];
};

static struct lt2_lights lt2_lights;

static struct
{
	int made, log_read, log;
	struct xgpu_vulkan_image *lights, *grid, *air, *air_sun[2];
	uint32_t air_frames;
	/* the stamp the air's kernel wrote the first sun's visibility with
	this frame (lt/lt2_lights_air.comp's AIR_SUN_NOW: its a); 0 none */
	uint32_t air_stamp;
	struct xgpu_vulkan_buffer *air_buffer;
	int air_read, air_on, air_said;
	struct xgpu_vulkan_lt2_light *still;
	int still_count, still_capacity, cookie;
	/* the window's object lamps as lt2 takes them (lamps_capacity of room) */
	struct lt2_lamp_in *lamps;
	int lamps_capacity;
	float said_at;
	int said_range;
	/* the objects' glows: the buffers in turn, the last summaries read,
	whether on (HALO_LT2_GLOWS), whether the map's were said */
	struct lt2_glow_turn glow_turns[LT2_GLOW_TURNS];
	struct lt2_glow_in *glows;
	int glow_count, glows_on, glows_said, effect_glows_off, copies;
	/* the kept summaries (kept_capacity), the frame's number, its glowing
	instances (the jobs: job_capacity room) and each one's kept entry (-1
	none), the frame's chosen to be summed; the most glowing instances a
	frame had */
	struct lt2_glow_kept *kept;
	int kept_capacity;
	uint32_t glow_frame;
	uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS];
	int job_count, job_capacity, peak_jobs;
	int *job_kept;
	unsigned char *job_chosen;
	/* the cells' lists' buffer (LT2_LISTS_SLOT) and its room (words) */
	struct xgpu_vulkan_buffer *lists;
	uint32_t lists_words;
} lt2d;

/* the cells' lists' buffer's slot (lt/lt2_lights.glsl's LT2_LISTS_BUFFER) */
#define LT2_LISTS_SLOT (LT2_BUFFER_OWN_LIGHTS + 2)
/* the lists' uploads a frame (more: the rest in the last) */
#define LT2_LIST_RUNS_MOST 256

/* *items grown to hold need of size bytes each (doubling, from first; its
contents kept, the new room zeroed): FALSE where it cannot be */
static int lt2d_grow(void **items, int *capacity, int need, size_t size, int first)
{
	int now = *capacity, grown = now > 0 ? now : first;
	void *made;

	if (need <= now && *items)
		return 1;
	while (grown < need)
		grown *= 2;
	made = realloc(*items, (size_t)grown * size);
	if (!made)
		return 0;
	memset((unsigned char *)made + (size_t)now * size, 0, (size_t)(grown - now) * size);
	*items = made;
	*capacity = grown;
	return 1;
}

/* a kept summary's share of a new one of the same glow (an animated glow's
texture and its colours change between its sums) */
#define LT2_GLOW_SMOOTHING 0.5f

/* a kept entry's key (owner, mesh, material) of a job */
static void lt2d_glow_key(const uint32_t *job, uint32_t key[3])
{
	key[0] = job[13];
	key[1] = job[12];
	key[2] = job[15];
}

/* the kept entry of a key: its own, else a free one or the one listed
longest ago, taken for it (every one listed this frame: the room grown; -1
none, no memory) */
static int lt2d_glow_kept_of(const uint32_t key[3])
{
	int k, free_one = -1, had = lt2d.kept_capacity;

	if (!lt2d.kept && !lt2d_grow((void **)&lt2d.kept, &lt2d.kept_capacity, LT2_GLOW_KEPT, sizeof(lt2d.kept[0]),
		LT2_GLOW_KEPT))
		return -1;
	for (k = 0; k < lt2d.kept_capacity; k++)
	{
		const struct lt2_glow_kept *kept = &lt2d.kept[k];

		if (kept->seen && !memcmp(kept->key, key, sizeof(kept->key)))
			return k;
		if (kept->seen != lt2d.glow_frame && (free_one < 0 || kept->seen < lt2d.kept[free_one].seen))
			free_one = k;
	}
	if (free_one < 0 && lt2d_grow((void **)&lt2d.kept, &lt2d.kept_capacity, had + 1, sizeof(lt2d.kept[0]),
		LT2_GLOW_KEPT))
		free_one = had;
	if (free_one >= 0)
	{
		memset(&lt2d.kept[free_one], 0, sizeof(lt2d.kept[free_one]));
		memcpy(lt2d.kept[free_one].key, key, sizeof(lt2d.kept[free_one].key));
	}
	return free_one;
}

/* the newest summaries the GPU is done with, if newer than those read:
each into its kept entry (where it is still that entry's key), in its
mesh's space, its power as drawn (made scene-referred as it is placed:
its material's glow light) */
static void lt2d_glows_read(void)
{
	uint64_t done = xgpu_vulkan_completed(), newest = 0;
	const struct lt2_glow_turn *turn;
	const uint32_t *words;
	int which = -1, k, axis;

	for (k = 0; k < LT2_GLOW_TURNS; k++)
	{
		const struct lt2_glow_turn *t = &lt2d.glow_turns[k];

		if (t->buffer && t->serial && !t->read && t->serial <= done && t->serial > newest)
		{
			newest = t->serial;
			which = k;
		}
	}
	if (which < 0)
		return;
	for (k = 0; k < LT2_GLOW_TURNS; k++)
		if (lt2d.glow_turns[k].serial && lt2d.glow_turns[k].serial <= newest)
			lt2d.glow_turns[k].read = 1;
	turn = &lt2d.glow_turns[which];
	words = turn->count ? xgpu_vulkan_buffer_contents(turn->buffer) : NULL;
	for (k = 0; words && k < turn->count && k < turn->room; k++)
	{
		struct lt2_glow_kept *kept;
		float v[LT2_GLOW_SUMMARY_WORDS], keep;

		if (turn->kept[k] < 0 || turn->kept[k] >= lt2d.kept_capacity)
			continue;
		kept = &lt2d.kept[turn->kept[k]];
		if (memcmp(kept->key, turn->keys[k], sizeof(kept->key)))
			continue;
		memcpy(v, words + (uint32_t)turn->capacity * XGPU_VULKAN_RT_GLOW_JOB_WORDS +
			(uint32_t)k * LT2_GLOW_SUMMARY_WORDS, sizeof(v));
		/* (one that does not glow, or not now: none, kept as such) */
		if (!(v[7] > 0.0f) || !(v[3] > 0.0f) || !(v[7] < 1.0e12f) || !(v[3] < 1.0e6f))
		{
			kept->has = 0;
			continue;
		}
		keep = kept->has ? LT2_GLOW_SMOOTHING : 0.0f;
		for (axis = 0; axis < 3; axis++)
		{
			kept->power[axis] = keep * kept->power[axis] + (1.0f - keep) * v[axis];
			kept->middle[axis] = v[4 + axis] / v[7];
		}
		kept->weight = v[7];
		kept->area = v[3];
		/* (its shape's middle, words 9 to 11 over its area; the second
		moments over the area less that middle's: words 12 to 14 xx yy zz,
		16 to 18 xy xz yz; in double, the two near alike) */
		{
			static const int pairs[6][2] = { { 0, 0 }, { 1, 1 }, { 2, 2 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };
			int e;

			for (axis = 0; axis < 3; axis++)
				kept->shape[axis] = v[9 + axis] / v[3];
			for (e = 0; e < 6; e++)
			{
				double c = (double)v[e < 3 ? 12 + e : 13 + e] / (double)v[3] -
					(double)kept->shape[pairs[e][0]] * (double)kept->shape[pairs[e][1]];

				kept->spread[e] = isfinite(c) ? (float)c : 0.0f;
			}
		}
		kept->has = 1;
	}
}

/* the frame's glowing instances (the jobs), each its kept entry, and its
glow placed by its transform now: lt2d.glows (each a light's power,
middle, weight and area in the world) */
static void lt2d_glows_place(const float eye[3])
{
	int j, axis;

	lt2d.glow_count = 0;
	lt2d.job_count = 0;
	/* (every glowing instance: the room grown until the frame's fit in it,
	none left out for the nearer) */
	for (;;)
	{
		int capacity = lt2d.job_capacity;

		if (!lt2d.jobs || lt2d.job_count >= lt2d.job_capacity)
		{
			int need = lt2d.jobs ? lt2d.job_capacity * 2 : LT2_GLOW_JOBS_FIRST, c;

			if (!lt2d_grow((void **)&lt2d.jobs, &capacity, need, sizeof(lt2d.jobs[0]), LT2_GLOW_JOBS_FIRST))
				break;
			c = lt2d.job_capacity;
			if (!lt2d_grow((void **)&lt2d.glows, &c, capacity, sizeof(lt2d.glows[0]), LT2_GLOW_JOBS_FIRST))
				break;
			c = lt2d.job_capacity;
			if (!lt2d_grow((void **)&lt2d.job_kept, &c, capacity, sizeof(int), LT2_GLOW_JOBS_FIRST))
				break;
			c = lt2d.job_capacity;
			if (!lt2d_grow((void **)&lt2d.job_chosen, &c, capacity, 1, LT2_GLOW_JOBS_FIRST))
				break;
			lt2d.job_capacity = capacity;
		}
		lt2d.job_count = xgpu_vulkan_rt_glowing(eye, lt2d.jobs, lt2d.job_capacity);
		if (lt2d.job_count < 0)
			lt2d.job_count = 0;
		if (lt2d.job_count < lt2d.job_capacity)
			break;
	}
	if (lt2d.job_count > lt2d.peak_jobs)
		lt2d.peak_jobs = lt2d.job_count;
	for (j = 0; j < lt2d.job_count; j++)
	{
		const uint32_t *job = lt2d.jobs[j];
		struct lt2_glow_kept *kept;
		struct lt2_glow_in *glow;
		float t[3][4], scale2 = 0.0f, light;
		uint32_t key[3];
		int k;

		lt2d_glow_key(job, key);
		k = lt2d_glow_kept_of(key);
		lt2d.job_kept[j] = k;
		if (k < 0)
			continue;
		kept = &lt2d.kept[k];
		kept->seen = lt2d.glow_frame;
		if (!kept->has)
			continue;
		memcpy(t, job, sizeof(t));
		/* (an area's scale: the transform's columns' squared lengths'
		mean, a rigid one's 1) */
		for (axis = 0; axis < 3; axis++)
			scale2 += (t[0][axis] * t[0][axis] + t[1][axis] * t[1][axis] + t[2][axis] * t[2][axis]) / 3.0f;
		glow = &lt2d.glows[lt2d.glow_count++];
		glow->owner = kept->key[0];
		/* (a GLOW instance's, which no ray meets: its carrier's, the part
		it rides, whose body holds its light's middle (a needler's crystals'
		its gun); none, none) */
		/* (a lightmapped placement's, owner 0 as the structure's (world_rt.c):
		its own instance, so that each placement is a light apart, b30's
		hologram consoles and light fixture devices among them) */
		glow->instance = job[15] != XGPU_VULKAN_RT_GLOW_ALL ? job[14] : job[18] != 0xFFFFFFFFu ? job[18] :
			!kept->key[0] ? job[14] : LT2_GLOW_UNMET;
		glow->mesh = job[12];
		glow->material = job[15];
		glow->first_material = job[19];
		light = xgpu_vulkan_lt2_material_glow_light(job[15] == XGPU_VULKAN_RT_GLOW_ALL ? job[19] : job[15]);
		for (axis = 0; axis < 3; axis++)
		{
			glow->power[axis] = kept->power[axis] * scale2 * light;
			glow->middle[axis] = t[axis][0] * kept->middle[0] + t[axis][1] * kept->middle[1] +
				t[axis][2] * kept->middle[2] + t[axis][3];
		}
		glow->weight = kept->weight * scale2;
		glow->area = kept->area * scale2;
		/* (its shape's middle and spread in the world: A C A^T, A the
		transform's linear part) */
		for (axis = 0; axis < 3; axis++)
			glow->shape[axis] = t[axis][0] * kept->shape[0] + t[axis][1] * kept->shape[1] + t[axis][2] * kept->shape[2] +
				t[axis][3];
		{
			static const int pairs[6][2] = { { 0, 0 }, { 1, 1 }, { 2, 2 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };
			float c[3][3];
			int e, i, l;

			for (e = 0; e < 6; e++)
				c[pairs[e][0]][pairs[e][1]] = c[pairs[e][1]][pairs[e][0]] = kept->spread[e];
			for (e = 0; e < 6; e++)
			{
				double sum = 0.0;

				for (i = 0; i < 3; i++)
					for (l = 0; l < 3; l++)
						sum += (double)t[pairs[e][0]][i] * c[i][l] * (double)t[pairs[e][1]][l];
				glow->spread[e] = (float)sum;
			}
		}
	}
}

/* whether the frame's job j can be summed now: not asked for in the last
few frames (its summary still to come), and a GLOW instance's maps found
(looked for now where they are not yet: summed before, its slots read no
texel and it lit white, a flash as it came into the frame) */
static int lt2d_glow_ready(int j)
{
	const struct lt2_glow_kept *kept;

	if (lt2d.job_chosen[j] || lt2d.job_kept[j] < 0)
		return 0;
	kept = &lt2d.kept[lt2d.job_kept[j]];
	if (kept->asked && lt2d.glow_frame - kept->asked < (uint32_t)LT2_GLOW_TURNS)
		return 0;
	if (lt2d.jobs[j][15] == XGPU_VULKAN_RT_GLOW_ALL &&
		!xgpu_vulkan_rt_store_glow_maps_found(lt2d.jobs[j][16], lt2d.jobs[j][17]))
	{
		xgpu_vulkan_rt_textures_find_glows(lt2d.jobs[j][16], lt2d.jobs[j][17]);
		if (!xgpu_vulkan_rt_store_glow_maps_found(lt2d.jobs[j][16], lt2d.jobs[j][17]))
			return 0;
	}
	return 1;
}

/* the frame's job j summed this frame: its words in the jobs (its mesh's
space: the identity), its kept entry and key the turn's, asked now */
static void lt2d_glow_choose(struct lt2_glow_turn *turn, uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS], int *count,
	int j)
{
	const float one = 1.0f;
	int at = (*count)++;

	lt2d.job_chosen[j] = 1;
	memcpy(jobs[at], lt2d.jobs[j], sizeof(jobs[at]));
	memset(jobs[at], 0, 12 * sizeof(uint32_t));
	memcpy(&jobs[at][0], &one, sizeof(one));
	memcpy(&jobs[at][5], &one, sizeof(one));
	memcpy(&jobs[at][10], &one, sizeof(one));
	turn->kept[at] = lt2d.job_kept[j];
	memcpy(turn->keys[at], lt2d.kept[lt2d.job_kept[j]].key, sizeof(turn->keys[at]));
	lt2d.kept[lt2d.job_kept[j]].asked = lt2d.glow_frame;
}

/* the kernel over the frame's glowing instances in their meshes' space
(their transforms the identity): every one with no summary yet (none
asked for: each the frame it is found), then LT2_GLOW_REFRESH of those
summed longest ago; in a buffer the GPU is done with (grown to hold them;
none free: none this frame) */
static void lt2d_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	static uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS];
	static int jobs_capacity;
	struct { uint32_t jobs[4]; } own;
	struct lt2_glow_turn *turn = NULL;
	uint64_t done = xgpu_vulkan_completed();
	uint32_t groups[3];
	int count = 0, k, j, written, refreshed, room;

	if (!lt2d.glows_on || !lt2d.job_count)
		return;
	for (k = 0; k < LT2_GLOW_TURNS && !turn; k++)
	{
		struct lt2_glow_turn *t = &lt2d.glow_turns[k];

		if (!t->serial || (t->serial <= done && t->read))
			turn = t;
	}
	if (!turn)
		return;
	memset(lt2d.job_chosen, 0, (size_t)lt2d.job_capacity);
	/* (the room for every job: the turn's asks, the jobs' words) */
	room = jobs_capacity;
	if (!lt2d_grow((void **)&jobs, &room, lt2d.job_count, sizeof(jobs[0]), LT2_GLOW_BUFFER_JOBS))
		return;
	jobs_capacity = room;
	room = turn->room;
	if (!lt2d_grow((void **)&turn->kept, &room, lt2d.job_count, sizeof(int), LT2_GLOW_BUFFER_JOBS))
		return;
	room = turn->room;
	if (!lt2d_grow((void **)&turn->keys, &room, lt2d.job_count, sizeof(turn->keys[0]), LT2_GLOW_BUFFER_JOBS))
		return;
	turn->room = room;
	/* (the new ones, all of them; then the longest ago) */
	for (j = 0; j < lt2d.job_count; j++)
		if (lt2d.job_kept[j] >= 0 && !lt2d.kept[lt2d.job_kept[j]].asked && lt2d_glow_ready(j))
			lt2d_glow_choose(turn, jobs, &count, j);
	for (refreshed = 0; refreshed < LT2_GLOW_REFRESH; refreshed++)
	{
		int best = -1;

		for (j = 0; j < lt2d.job_count; j++)
		{
			const struct lt2_glow_kept *kept, *was;

			if (lt2d.job_kept[j] < 0 || lt2d.job_chosen[j])
				continue;
			kept = &lt2d.kept[lt2d.job_kept[j]];
			was = best >= 0 ? &lt2d.kept[lt2d.job_kept[best]] : NULL;
			if ((!was || kept->asked < was->asked) && lt2d_glow_ready(j))
				best = j;
		}
		if (best < 0)
			break;
		lt2d_glow_choose(turn, jobs, &count, best);
	}
	if (!count)
		return;
	/* (the turn's buffer grown to the frame's jobs: it is free, the GPU done
	with it) */
	if (!turn->buffer || count > turn->capacity)
	{
		int capacity = turn->capacity > 0 ? turn->capacity : LT2_GLOW_BUFFER_JOBS;

		while (capacity < count)
			capacity *= 2;
		if (turn->buffer)
			xgpu_vulkan_lt2_buffer_free(turn->buffer);
		turn->capacity = 0;
		if (!(turn->buffer = xgpu_vulkan_buffer_create(LT2_GLOW_BYTES(capacity))))
			return;
		turn->capacity = capacity;
	}
	turn->read = 0;
	turn->count = 0;
	xgpu_vulkan_buffer_write(turn->buffer, 0, jobs, (uint32_t)count * XGPU_VULKAN_RT_GLOW_JOB_WORDS * 4u, 1);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_GLOW_SLOT, turn->buffer);
	memset(&own, 0, sizeof(own));
	own.jobs[0] = (uint32_t)count;
	own.jobs[1] = (uint32_t)turn->capacity * XGPU_VULKAN_RT_GLOW_JOB_WORDS;
	groups[0] = (uint32_t)count;
	groups[1] = groups[2] = 1;
	written = LT2_WRITES_BUFFER(LT2_GLOW_SLOT);
	if (xgpu_vulkan_lt2_dispatch(frame, LT2_GLOW_KERNEL, groups, &own, sizeof(own), &written, 1))
		turn->count = count;
	/* (the submission the dispatch was recorded in: read once it is done) */
	turn->serial = xgpu_vulkan_serial();
	xgpu_vulkan_lt2_set_buffer(frame, LT2_GLOW_SLOT, NULL);
}

void xgpu_vulkan_lt2_lights_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare(LT2_GLOW_KERNEL);
	lt2d.glows_said = 0;
}

/* a texel past the cells' grid (xgpu_vulkan_lt.c's lt_texel) */
static const unsigned char *lt2d_texel(const unsigned char *cells, int index)
{
	return cells + ((size_t)(XGPU_DYNAMIC_LIGHTS_GRID_X * XGPU_DYNAMIC_LIGHTS_GRID_Y * XGPU_DYNAMIC_LIGHTS_GRID_Z) +
		(size_t)index) * 16;
}

static int lt2d_gel_found(void *context, uint32_t texture)
{
	(void)context;
	return xgpu_vulkan_rt_gel_found(texture);
}

void xgpu_vulkan_lt2_lights_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_lights_input input;
	const struct xgpu_dynamic_lights_block *block = frame->block;
	uint32_t *lane = frame->common->lane[LT2_LANE_LIGHTS];
	int window = xgpu_vulkan_lt_lights_window(), count = 0, index;
	uint32_t emitters_new = 0;
	static unsigned log_seen;

	memset(lane, 0, sizeof(frame->common->lane[0]));
	if (!lt2d.made)
	{
		lt2_lights_reset(&lt2_lights);
		lt2d.made = 1;
	}
	if (xgpu_vulkan_lt2_settings_fresh(&log_seen))
	{
		const char *given = getenv("HALO_LT2_LIGHTS_LOG"), *glows = getenv("HALO_LT2_GLOWS");

		lt2d.log_read = 1;
		lt2d.log = given && atoi(given) > 0;
		lt2d.glows_on = !glows || atoi(glows) != 0;
		glows = getenv("HALO_LT2_EFFECT_GLOWS");
		lt2d.effect_glows_off = glows && atoi(glows) == 0;
		glows = getenv("HALO_LT2_LIGHTS_COPIES");
		lt2d.copies = glows ? atoi(glows) : 0;
		if (!lt2d.glows_on)
			lt2d.glow_count = 0;
	}
	memset(&input, 0, sizeof(input));
	input.effect_glows_off = lt2d.effect_glows_off;
	input.copies = lt2d.copies;
	input.list = window >= 0 ? xgpu_vulkan_lt_lights(window, &input.listed, &input.list_frame) : NULL;
	if (input.list)
	{
		input.bits = xgpu_vulkan_lt_light_changes(window, &count, NULL, &emitters_new);
		if (count != input.listed)
			input.bits = NULL;
	}
	input.emitters_new = emitters_new != 0;
	input.still_set = xgpu_vulkan_lt_still_set(&input.still_set_count, &input.still_set_version,
		&input.still_set_sent);
	if (block)
	{
		input.rows = (int)block->grid[0][3];
		input.rows = input.rows < 0 ? 0 : input.rows > XGPU_DYNAMIC_LIGHTS_MAXIMUM ? XGPU_DYNAMIC_LIGHTS_MAXIMUM :
			input.rows;
		input.position = (const float (*)[4])block->position;
		input.color = (const float (*)[4])block->color;
		input.cone = (const float (*)[4])block->cone;
	}
	if (frame->cells)
	{
		input.panels = (const uint32_t *)(const void *)lt2d_texel(frame->cells, XGPU_DYNAMIC_LIGHTS_PANELS);
		input.cookie = lt2d_texel(frame->cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE);
		memcpy(&input.cookie_width, lt2d_texel(frame->cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 1) + 4,
			sizeof(input.cookie_width));
		if (!(input.cookie_width > 0.0f && input.cookie_width < 16.0f))
			input.cookie_width = 0.0f;
		input.falloff = (const float *)(const void *)lt2d_texel(frame->cells, XGPU_DYNAMIC_LIGHTS_ATTENUATION);
	}
	lt2d.cookie = input.cookie != NULL;
	memcpy(input.camera, frame->pass->camera[0], sizeof(input.camera));
	for (index = 0; index < 3; index++)
		memcpy(input.view[index], frame->pass->camera[1 + index], sizeof(input.view[index]));
	input.view_on = 1;
	input.cut = frame->cut;
	input.gel_found = lt2d_gel_found;
	/* (the objects' glows: the window's object lamps, xgpu_vulkan_lt_object_lamps) */
	if (window >= 0)
	{
		int lamp_count = 0, k;
		const struct xgpu_vulkan_lt_object_lamp *given = xgpu_vulkan_lt_object_lamps(window, &lamp_count);
		struct lt2_lamp_in *lamps;

		if (given && !lt2d_grow((void **)&lt2d.lamps, &lt2d.lamps_capacity, lamp_count, sizeof(lt2d.lamps[0]), 512))
			given = NULL;
		lamps = lt2d.lamps;
		for (k = 0; given && k < lamp_count; k++)
		{
			memcpy(lamps[k].corners, given[k].corners, sizeof(lamps[k].corners));
			memcpy(lamps[k].radiance, given[k].radiance, sizeof(lamps[k].radiance));
			lamps[k].owner = given[k].owner;
			lamps[k].both_sides = given[k].two_sided || given[k].additive;
		}
		input.lamps = given ? lamps : NULL;
		input.lamp_count = given ? k : 0;
	}
	/* (the objects' glows summed on the GPU, the newest done) */
	if (lt2d.glows_on)
	{
		if (++lt2d.glow_frame == 0)
			lt2d.glow_frame = 1;
		lt2d_glows_read();
		lt2d_glows_place(frame->pass->camera[0]);
		input.glows = lt2d.glow_count ? lt2d.glows : NULL;
		input.glow_count = lt2d.glow_count;
	}
	lt2_lights_frame(&lt2_lights, &input);
	if (lt2_lights.lamps_taken > 0 && !lt2d.glows_said)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the objects' glows: %d taken as lights (of %d glowing objects), the "
			"strongest's power %.4g (E / pi units, its reach %.1f)", lt2_lights.lamps_taken, lt2d.glow_count,
			(double)lt2_lights.lamps_strongest, sqrt((double)lt2_lights.lamps_strongest / LT2_LAMP_LEAST));
		lt2d.glows_said = 1;
	}

	/* (the still lights for the bake: the suns, then the lights) */
	lt2d.still_count = 0;
	if (lt2d_grow((void **)&lt2d.still, &lt2d.still_capacity, lt2_lights.suns + lt2_lights.still_count,
		sizeof(lt2d.still[0]), LT2_LIGHTS_SUNS + LT2_LIGHTS_STILL_FIRST))
	{
		for (index = 0; index < lt2_lights.suns; index++)
			memcpy(&lt2d.still[lt2d.still_count++], lt2_lights.rows[index], sizeof(lt2d.still[0]));
		for (index = 0; index < lt2_lights.still_count; index++)
			memcpy(&lt2d.still[lt2d.still_count++], lt2_lights.rows[LT2_LIGHT_ROW_STILL + index], sizeof(lt2d.still[0]));
	}

	lane[0] = (uint32_t)lt2_lights.suns;
	lane[1] = (uint32_t)lt2_lights.top;
	lane[2] = (uint32_t)lt2_lights.still_count;
	/* (w: the changing lights' first row over 1 bit, the cookie's:
	lt/lt2_lights.glsl's LT2_LIGHT_ROW_CHANGING, LT2_LIGHTS_COOKIE_ON) */
	lane[3] = (uint32_t)lt2_lights.changing_row << 1 | (uint32_t)(lt2d.cookie != 0);

	if (lt2_lights.range_said && !lt2d.said_range)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: a light of no range or longer than %.0f world units: listed to %.0f",
			(double)LT2_RANGE_MOST, (double)LT2_RANGE_MOST);
		lt2d.said_range = 1;
	}
	if (lt2d.log && (frame->seconds - lt2d.said_at >= 1.0f || frame->seconds < lt2d.said_at))
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: lights: %d suns, %d changing (slots to %d of %d), %d still; %d cells "
			"made, the longest list %d; %d changes for the bake; peaks: %d changing, the longest list %d, %u list "
			"words (%u room), %d glowing instances", lt2_lights.suns, lt2_lights.changing, lt2_lights.top,
			lt2_lights.slot_capacity, lt2_lights.still_count, lt2_lights.cells_made, lt2_lights.longest,
			lt2_lights.changed_count, lt2_lights.peak_changing, lt2_lights.peak_longest, lt2_lights.peak_words,
			lt2_lights.lists_capacity, lt2d.peak_jobs);
		if (lt2d.glows_on)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: glows: %d glowing objects read, %d taken as lights, the strongest's "
				"power %.4g (its reach %.1f)", lt2d.glow_count, lt2_lights.lamps_taken,
				(double)lt2_lights.lamps_strongest, sqrt((double)lt2_lights.lamps_strongest / LT2_LAMP_LEAST));
		/* (each glow read: its owner, instance, middle, power, area, and
		whether its owner's light was taken) */
		for (int index = 0; lt2d.glows_on && index < lt2d.glow_count; index++)
		{
			const struct lt2_glow_in *glow = &lt2d.glows[index];
			int taken = 0, k;

			for (k = 0; k < lt2_lights.lamp_owner_count; k++)
				taken |= lt2_lights.lamp_owners[k] == glow->owner &&
					(lt2_lights.lamp_meshes[k] == glow->mesh || lt2_lights.lamp_meshes[k] == LT2_GLOW_UNMET);
			host_logf(HOST_LOG_INFO, "vulkan: lt2: glow %d: owner %u instance %u at (%.2f %.2f %.2f) power (%.3g %.3g "
				"%.3g) area %.3g%s %s %s", index, glow->owner, glow->instance, (double)glow->middle[0],
				(double)glow->middle[1], (double)glow->middle[2], (double)glow->power[0], (double)glow->power[1],
				(double)glow->power[2], (double)glow->area, taken ? " (a light)" : "",
				glow->material == XGPU_VULKAN_RT_GLOW_ALL ? "(additive parts)" : "",
				xgpu_vulkan_lt2_material_name(glow->material == XGPU_VULKAN_RT_GLOW_ALL ? glow->first_material :
				glow->material));
		}
		lt2d.said_at = frame->seconds;
	}
}

static struct xgpu_vulkan_image *lt2d_image(uint8_t format, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

/* the sky's lights as the bake lists them (xgpu_vulkan_lt2_bake.c's
lt2_bake_sky_light, lt2_bake_list_suns: the dome, the wide fills), their
radiance by the share of the sphere each fills */
void xgpu_vulkan_lt2_sky_tag_mean(float mean[3])
{
	static float kept[3];
	const struct xgpu_stream_lt_light *list;
	float sum[3] = { 0.0f, 0.0f, 0.0f };
	int window = xgpu_vulkan_lt_lights_window(), listed = 0, index, skies = 0, k;

	list = window >= 0 ? xgpu_vulkan_lt_lights(window, &listed, NULL) : NULL;
	if (list)
	{
		for (index = 0; index < listed && skies < 8; index++)
		{
			const struct xgpu_stream_lt_light *light = &list[index];
			int dome = (light->flags & XGPU_LT_LIGHT_SKY_DOME) != 0;
			float scale = light->power_scale, luminance, along, share;

			if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT) ||
				!(light->flags & XGPU_LT_LIGHT_REAL_SKY) || !(dome || light->angular_diameter >= LT_SKY_FILL_NARROWEST))
				continue;
			luminance = 0.2126f * light->power[0] + 0.7152f * light->power[1] + 0.0722f * light->power[2];
			along = light->forward[0] * light->forward[0] + light->forward[1] * light->forward[1] +
				light->forward[2] * light->forward[2];
			if (!(scale > 0.0f) || !(luminance > 0.0f) || !isfinite(luminance / scale) || (!dome && !(along > 0.0f)))
				continue;
			/* (the dome the whole sphere, the tool's uniform sky; a fill its
			disk's, (1 - cos h) / 2) */
			share = dome ? 1.0f : 0.5f * (1.0f - cosf(0.5f * light->angular_diameter));
			for (k = 0; k < 3; k++)
				sum[k] += light->power[k] / scale * share;
			skies++;
		}
		memcpy(kept, sum, sizeof(kept));
	}
	memcpy(mean, kept, sizeof(kept));
}

/* the light in the air: its cells read marked (lt/lt2_lights_air_mark.comp)
and lit (lt/lt2_lights_air.comp), bound for the draws as the light grid;
none bound where it is not made */
static void lt2d_air(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_air_mark_own mark;
	struct lt2_air_own own;
	struct xgpu_vulkan_image *was;
	uint32_t groups[3];
	int written[2], fresh;
	static unsigned air_seen;

	lt2d.air_stamp = 0;
	if (xgpu_vulkan_lt2_settings_fresh(&air_seen))
	{
		const char *given = getenv("HALO_LT2_AIR");
		int on = !given || atoi(given) != 0;

		/* (said as it changes: off, the transparents keep the game's
		light and lane V's fog is Halo's own, unlit) */
		if (lt2d.air_read && on != lt2d.air_on)
			lt2d.air_said = 0;
		lt2d.air_read = 1;
		lt2d.air_on = on;
	}
	if (!lt2d.air_on)
	{
		if (!lt2d.air_said)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air off (HALO_LT2_AIR=0): the transparents keep "
				"the game's light, the fog is unlit");
		lt2d.air_said = 1;
		/* (turned off while it is drawn, a live setting's: its image let
		go of, so that the draws do not go on reading the last grid it
		made where lane V's does not take its place (no fog: the image's
		destroy unbinds it), and it starts whole again when turned on) */
		if (lt2d.air)
		{
			xgpu_vulkan_lt2_image_free(lt2d.air);
			lt2d.air = NULL;
		}
		return;
	}
	was = lt2d.air;
	lt2d.air = xgpu_vulkan_lt2_image(lt2d.air, XGPU_VULKAN_FORMAT_RGBA32F, 2 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_ROWS);
	fresh = lt2d.air != was;
	if (!lt2d.air_buffer)
	{
		lt2d.air_buffer = xgpu_vulkan_lt2_buffer(LT2_AIR_BUFFER_BYTES);
		fresh = 1;
	}
	if (!lt2d.air || !lt2d.air_buffer)
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_LIGHTS, lt2d.air_buffer);
	/* (the sun's history: the two images in turn, the one written the
	frame before read now; none, the kernel keeps none) */
	{
		int now;

		if (++lt2d.air_frames == 0)
			lt2d.air_frames = 1;
		now = (int)(lt2d.air_frames & 1u);

		lt2d.air_sun[now] = xgpu_vulkan_lt2_image(lt2d.air_sun[now], XGPU_VULKAN_FORMAT_RGBA16F, XGPU_LT_GRID_WIDTH,
			XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH);
		lt2d.air_sun[now ^ 1] = xgpu_vulkan_lt2_image(lt2d.air_sun[now ^ 1], XGPU_VULKAN_FORMAT_RGBA16F,
			XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH);
		if (lt2d.air_sun[0] && lt2d.air_sun[1])
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[now]);
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[now ^ 1]);
		}
	}

	memset(&mark, 0, sizeof(mark));
	mark.mode[1] = fresh ? 1.0f : 0.0f;
	memcpy(mark.corners, frame->pass->corners, sizeof(mark.corners));

	/* (the list's count and the lit kernel's dispatch: 0, 1, 1) */
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 0, 16, 0);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 4, 8, 1);
	groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
	groups[1] = (XGPU_LT_GRID_HEIGHT + 1 + 7) / 8;
	groups[2] = 1;
	written[0] = LT2_AIR_IMAGE;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_LIGHTS);
	if (!xgpu_vulkan_lt2_dispatch(frame, LT2_AIR_MARK_KERNEL, groups, &mark, sizeof(mark), written, 2))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	memset(&own, 0, sizeof(own));
	/* (the frame's number, from 1: the stamp a cell's history was written
	with; 0 without the history's images) */
	if (lt2d.air_sun[0] && lt2d.air_sun[1])
		own.air[0] = lt2d.air_frames;
	xgpu_vulkan_lt2_sky_tag_mean(own.sky);
	written[1] = LT2_AIR_SUN_NOW;
	if (!xgpu_vulkan_lt2_dispatch_indirect(frame, LT2_AIR_KERNEL, LT2_BUFFER_OWN_LIGHTS, 0, &own, sizeof(own), written,
		2))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	lt2d.air_stamp = own.air[0] ? own.air[0] % 1024u + 1u : 0u;
	xgpu_vulkan_lt_grid_set(lt2d.air);
	if (!lt2d.air_said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air (%dx%dx%d cells, those before the surfaces) "
			"lights the transparents", XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT, XGPU_LT_GRID_DEPTH);
	lt2d.air_said = 1;
}

uint32_t xgpu_vulkan_lt2_lights_air_stamp(void)
{
	return lt2d.air_stamp;
}

void xgpu_vulkan_lt2_lights_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	struct lt2_lights_words runs[LT2_LIST_RUNS_MOST];
	int count, index;

	if (!lt2d.made || !lt2_lights.rows)
		return;
	/* (the rows' image as tall as the rows' room: made again, larger, as the
	frame's lights outgrow it; every row in use is uploaded each frame) */
	if (lt2d.lights && xgpu_vulkan_image_description(lt2d.lights)->height < (uint32_t)lt2_lights.rows_capacity)
	{
		xgpu_vulkan_lt2_image_free(lt2d.lights);
		lt2d.lights = NULL;
	}
	if (!lt2d.lights)
		lt2d.lights = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32F, LT2_LIGHT_TEXELS, (uint32_t)lt2_lights.rows_capacity);
	if (!lt2d.grid)
	{
		lt2d.grid = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_GRID_WIDTH, LT2_GRID_HEIGHT);
		/* (a new image: all of it, its texels' first) */
		lt2_lights.all_dirty = 1;
	}
	/* (the lists' buffer as large as the lists' room: made again, larger,
	and all of it sent, as they outgrow it) */
	if (lt2d.lists && lt2d.lists_words < lt2_lights.lists_capacity)
	{
		xgpu_vulkan_lt2_buffer_free(lt2d.lists);
		lt2d.lists = NULL;
	}
	if (!lt2d.lists && lt2_lights.lists_capacity)
	{
		lt2d.lists = xgpu_vulkan_lt2_buffer(lt2_lights.lists_capacity * 4u);
		lt2d.lists_words = lt2d.lists ? lt2_lights.lists_capacity : 0u;
		lt2_lights.lists_grown = 1;
	}
	if (!lt2d.lights || !lt2d.grid || (lt2_lights.lists_capacity && !lt2d.lists))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	if (lt2_lights.light_rows[1] > 0)
		xgpu_vulkan_image_upload(lt2d.lights, 0, 0, 0, 0, 0, LT2_LIGHT_TEXELS, (uint32_t)lt2_lights.light_rows[1], 1,
			lt2_lights.rows, LT2_LIGHT_TEXELS * 16, LT2_LIGHT_TEXELS * 16 * (uint32_t)lt2_lights.light_rows[1]);
	count = lt2_lights_list_regions(&lt2_lights, runs, LT2_LIST_RUNS_MOST);
	if (lt2_lights.lists_grown)
	{
		lt2_lights.lists_grown = 0;
		if (lt2_lights.lists_top)
			xgpu_vulkan_buffer_write(lt2d.lists, 0, lt2_lights.lists, lt2_lights.lists_top * 4u, 0);
	}
	else
		for (index = 0; index < count; index++)
			xgpu_vulkan_buffer_write(lt2d.lists, runs[index].first * 4u, lt2_lights.lists + runs[index].first,
				runs[index].count * 4u, 0);
	count = lt2_lights_regions(&lt2_lights, regions, LT2_REGIONS_MOST);
	for (index = 0; index < count; index++)
	{
		const struct lt2_lights_region *region = &regions[index];

		xgpu_vulkan_image_upload(lt2d.grid, 0, 0, region->x, region->y, 0, region->width, region->height, 1,
			lt2_lights.grid[region->y][region->x], LT2_GRID_WIDTH * 16, LT2_GRID_WIDTH * 16 * region->height);
	}
	frame->lights = lt2d.lights;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_LIGHTS, lt2d.lights);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_LIGHTS, lt2d.grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_LISTS_SLOT, lt2d.lists);
	lt2d_glows(frame);
	/* (no air while the loading screen holds for the bake: no picture reads it) */
	if (!xgpu_vulkan_lt2_bake_holding())
		lt2d_air(frame);
}

int xgpu_vulkan_lt2_lights_still(const struct xgpu_vulkan_lt2_light **lights)
{
	*lights = lt2d.still_count ? lt2d.still : NULL;
	return lt2d.still_count;
}

int xgpu_vulkan_lt2_lights_still_whole(void)
{
	return !lt2d.made || !lt2_lights.still_waiting;
}

int xgpu_vulkan_lt2_lights_changed(const float (**boxes)[2][3])
{
	*boxes = lt2_lights.changed_count ? (const float (*)[2][3])lt2_lights.changed : NULL;
	return lt2_lights.changed_count;
}

/* (a map let go of: the still lights forgotten, their boxes the next frame's
changes. Not in the contract's header: for the frame lane to call where
xgpu_vulkan_rt.c calls xgpu_vulkan_lt_lights_forget; without it, a map's
change is seen from the light list, lt2_still_take) */
void xgpu_vulkan_lt2_lights_forget(void)
{
	if (lt2d.made)
		lt2_lights_forget(&lt2_lights);
}
