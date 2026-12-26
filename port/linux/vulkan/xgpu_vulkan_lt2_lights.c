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
Both images are kept between frames. PT uploads only the changed span of
light rows and rebuilds the grid over current and retired light bounds.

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
#include "pt/pt_internal.h"
#include "xgpu_vulkan_lt2_lights_upload.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_lt.h"
#include "../game/lt_sky_fill.h"
#include "host.h"
#include "xgpu.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Frame-lane helper in xgpu_vulkan_lt2.c for submitting air mark + carry + air lighting
 * onto the dedicated async compute queue (returns 0 on fallback). */
extern uint64_t xgpu_vulkan_lt2_dispatch_air_async(struct xgpu_vulkan_lt2_frame *frame,
	const char *mark_kernel, const char *carry_kernel, const char *air_kernel, int buffer_slot,
	const uint32_t mark_groups[3], const void *mark_own, size_t mark_own_bytes,
	const void *air_own, size_t air_own_bytes);
extern struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_sharc(void);
extern struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_wf_vis_counts(struct xgpu_vulkan_lt2_frame *frame);

_Static_assert(sizeof(struct xgpu_vulkan_lt2_light) == 4 * 4 * sizeof(float), "a light's record: 4 texels");
_Static_assert(LT2_SHAPE_POINT == LT2_LIGHT_POINT && LT2_SHAPE_SPOT == LT2_LIGHT_SPOT &&
	LT2_SHAPE_PANEL == LT2_LIGHT_PANEL && LT2_SHAPE_SUN == LT2_LIGHT_SUN && LT2_SHAPE_LINE == LT2_LIGHT_LINE &&
	LT2_SHAPE_RECTANGLE == LT2_LIGHT_RECTANGLE && LT2_SHAPE_CAPSULE == LT2_LIGHT_CAPSULE,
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
#define LT2_AIR_CARRY_KERNEL "lt2_lights_air_carry.comp"
#define LT2_AIR_MARK_KERNEL "lt2_lights_air_mark.comp"
/* 12 header words + 2 words/col masks + primary active/carry list + overflow list + 1 word/col depth mip */
#define LT2_AIR_BUFFER_BYTES \
	(4u * (12u + 3u * XGPU_LT_GRID_WIDTH * XGPU_LT_GRID_HEIGHT + 2u * XGPU_LT_GRID_WIDTH * XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH))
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
two images in turn; and the froxels' still lighting history (AIR_HIST_NOW,
_BEFORE): 2 WIDTH x (HEIGHT DEPTH) RGBA16F, e0 + stamp at x, e1 + lamps at
x + WIDTH */
#define LT2_AIR_SUN_NOW (LT2_IMAGE_OWN_LIGHTS + 3)
#define LT2_AIR_SUN_BEFORE (LT2_IMAGE_OWN_LIGHTS + 4)
#define LT2_AIR_HIST_NOW (LT2_IMAGE_OWN_LIGHTS + 5)
#define LT2_AIR_HIST_BEFORE (LT2_IMAGE_OWN_LIGHTS + 6)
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
#define LT2_GLOW_REFRESH 2
/* animated/unsettled glows refresh at 30 Hz (every 4th frame at 120 fps, matching Halo's 30 Hz sim)
while settled glows (unchanged across 2+ GPU re-sums) refresh at a slower cadence */
#define LT2_GLOW_ANIM_INTERVAL 4u
#define LT2_GLOW_SETTLED_INTERVAL 240u
struct lt2_glow_turn
{
	struct xgpu_vulkan_buffer *buffer;
	/* its buffer's room (jobs); the submission its summaries are made in (0
	none yet), its jobs' count, their kept entries and those entries' keys
	as asked (room of them), whether it was read */
	int capacity;
	uint64_t serial;
	uint64_t async_serial;
	int count, read, room;
	int *kept;
	uint32_t (*keys)[3];
};
struct lt2_glow_kept
{
	/* owner, mesh, material (XGPU_VULKAN_RT_GLOW_ALL: a GLOW instance's);
	the frames it was last listed and last asked for (0 never); whether it
	has a summary; consecutive unchanged refreshes */
	uint32_t key[3], seen, asked;
	int has;
	uint8_t stable;
	/* (shape: its glowing area's middle, by area alone; spread: that
	area's covariance about it, xx, yy, zz, xy, xz, yz; in its mesh's
	space) */
	float power[3], middle[3], weight, area, shape[3], spread[6];
};

static struct lt2_lights lt2_lights;

static struct
{
	int made, log_read, log;
	struct xgpu_vulkan_image *lights, *grid, *air[2], *air_sun[2], *air_hist[2];
	uint32_t air_frames;
	/* the stamp the air's kernel wrote the first sun's visibility with
	this frame (lt/lt2_lights_air.comp's AIR_SUN_NOW: its a); 0 none */
	uint32_t air_stamp;
	struct xgpu_vulkan_buffer *air_buffer[2];
	int air_read, air_on, air_said, air_temporal, air_sharc, air_async_on, air_slot_fresh[2], air_transp_countdown;
	/* DLSS-RR async compute overlap state: previous frame's completed air grid
	reprojected 1 frame in lt2_volume_grid.comp while current frame's air runs
	asynchronously on vk.async_queue during DLSS Ray Reconstruction */
	int air_dlss_valid, air_dlss_parity, air_dlss_slot, air_reprojected, air_half_reused;
	uint32_t air_dlss_stamp;
	float air_dlss_camera[4][4];
	int32_t air_dlss_corners[4];
	int air_dlss_pending, air_dlss_pending_parity, air_dlss_pending_slot, air_dlss_pending_still;
	uint32_t air_dlss_pending_stamp;
	struct lt2_air_mark_own air_dlss_mark;
	struct lt2_air_own air_dlss_own;
	uint32_t air_dlss_groups[3];
	char air_dlss_carry_kernel[64];
	char air_dlss_air_kernel[64];
	float air_dlss_pending_camera[4][4];
	int32_t air_dlss_pending_corners[4];
	/* Wave 75D: converged-still air reuse & monotonic generation counters for bit-exact
	lt2_volume_grid reuse */
	uint32_t air_gen, vol_emitters_gen;
	uint64_t vol_lights_hash;
	int vol_lights_hash_valid;
	int air_idle, air_prebound;
	int air_still_converge, air_still_skip;
	int air_pending_have_sun, air_pending_suns;
	uint32_t air_pending_emitters_gen;
	float air_pending_sky[3];
	lt2_emitter_row air_pending_sun0;
	int air_last_have_sun, air_last_suns;
	uint32_t air_last_emitters_gen;
	float air_last_sky[3];
	lt2_emitter_row air_last_sun0;
	struct xgpu_vulkan_lt2_light *still;
	int still_count, still_capacity, cookie;
	/* the window's object lamps as lt2 takes them (lamps_capacity of room) */
	struct lt2_lamp_in *lamps;
	int lamps_capacity;
	/* scratch copy of the frame's light list when PT expands dynamic light ranges */
	struct xgpu_stream_lt_light *list_copy;
	int list_copy_capacity;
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
	int *kept_hash;
	int kept_hash_cap, kept_free_cursor;
	int *pos_head, *pos_next;
	int pos_head_cap, pos_next_cap;
	uint32_t glow_frame;
	uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS];
	int job_count, job_capacity, peak_jobs;
	int *job_kept;
	unsigned char *job_chosen;
	/* the cells' lists' buffer (LT2_LISTS_SLOT) and its room (words) */
	struct xgpu_vulkan_buffer *lists;
	uint32_t lists_words;
	/* GPU-computed changing-light grid (lt/lt2_lights_grid.comp) */
	struct xgpu_vulkan_buffer *gpu_grid_meta;
	lt2_emitter_row *resident;
	int resident_capacity, resident_count;
	struct lt2_brick_map bricks;
	int bricks_valid, grid_pending;
	int gpu_grid_on, gpu_grid_valid, gpu_grid_frame, gpu_grid_used_last, light_cdf_on;
	/* Wave 24A: Window 1 (Prepass/VisBuf overlap) cached state reused by lt2_draw() */
	int prepass_done_valid;
	int prepass_done_window;
	uint64_t prepass_done_frame;
	uint32_t prepass_lane[4];
	int prepass_beam_first, prepass_beam_end;
	struct lt2_brick_map prepass_cover;
	int prepass_has_cover;
} lt2d;

/* the cells' lists' buffer's slot (lt/lt2_lights.glsl's LT2_LISTS_BUFFER) */
#define LT2_LISTS_SLOT (LT2_BUFFER_OWN_LIGHTS + 2)
/* the lists' uploads a frame (more: the rest in the last) */
#define LT2_LIST_RUNS_MOST 256
#define LT2_GPU_GRID_KERNEL "lt2_lights_grid.comp"
#define LT2_GPU_GRID_MAX_LIGHTS 1024
#define LT2_GPU_GRID_LISTS_WORDS (6u * 1024u * 1024u)

/* compact 64-byte changing-light descriptor for lt/lt2_lights_grid.comp */
struct lt2_gpu_light_meta
{
	float pos[3], reach;
	float axis[3];
	uint32_t meta;
	float lum, floor2, inv_range2, rad;
	float aux;
	uint32_t box_x, box_y, box_z;
};
_Static_assert(sizeof(struct lt2_gpu_light_meta) == 64, "lt2_gpu_light_meta 64 bytes");

static uint32_t lt2d_pack_i16_pair(int lo, int hi)
{
	return (uint32_t)(uint16_t)(int16_t)lo | ((uint32_t)(uint16_t)(int16_t)hi << 16);
}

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

static uint32_t lt2d_glow_hash(const uint32_t key[3])
{
	uint32_t h = key[0] * 0x9e3779b1u ^ key[1] * 0x85ebca6bu ^ key[2] * 0xc2b2ae35u;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

static void lt2d_glow_hash_insert(const uint32_t key[3], int index)
{
	uint32_t mask = (uint32_t)(lt2d.kept_hash_cap - 1);
	uint32_t slot = lt2d_glow_hash(key) & mask;

	while (lt2d.kept_hash[slot])
		slot = (slot + 1u) & mask;
	lt2d.kept_hash[slot] = index + 1;
}

static void lt2d_glow_hash_remove(const uint32_t key[3])
{
	uint32_t mask = (uint32_t)(lt2d.kept_hash_cap - 1);
	uint32_t slot = lt2d_glow_hash(key) & mask, cur, home;

	while (lt2d.kept_hash[slot])
	{
		if (!memcmp(lt2d.kept[lt2d.kept_hash[slot] - 1].key, key, sizeof(lt2d.kept[0].key)))
			break;
		slot = (slot + 1u) & mask;
	}
	if (!lt2d.kept_hash[slot])
		return;
	cur = slot;
	for (;;)
	{
		cur = (cur + 1u) & mask;
		if (!lt2d.kept_hash[cur])
			break;
		home = lt2d_glow_hash(lt2d.kept[lt2d.kept_hash[cur] - 1].key) & mask;
		if (((cur - home) & mask) >= ((cur - slot) & mask))
		{
			lt2d.kept_hash[slot] = lt2d.kept_hash[cur];
			slot = cur;
		}
	}
	lt2d.kept_hash[slot] = 0;
}

static int lt2d_glow_hash_ensure(void)
{
	int need = lt2d.kept_capacity * 2, cap = 1024, k;
	int *table;

	if (lt2d.kept_hash && lt2d.kept_hash_cap >= need)
		return 1;
	while (cap < need)
		cap *= 2;
	table = calloc((size_t)cap, sizeof(*table));
	if (!table)
		return 0;
	free(lt2d.kept_hash);
	lt2d.kept_hash = table;
	lt2d.kept_hash_cap = cap;
	for (k = 0; k < lt2d.kept_capacity; k++)
		if (lt2d.kept[k].seen)
			lt2d_glow_hash_insert(lt2d.kept[k].key, k);
	return 1;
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
	if (!lt2d_glow_hash_ensure())
	{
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
	{
		uint32_t mask = (uint32_t)(lt2d.kept_hash_cap - 1);
		uint32_t slot = lt2d_glow_hash(key) & mask;

		while (lt2d.kept_hash[slot])
		{
			k = lt2d.kept_hash[slot] - 1;
			if (lt2d.kept[k].seen && !memcmp(lt2d.kept[k].key, key, sizeof(lt2d.kept[k].key)))
				return k;
			slot = (slot + 1u) & mask;
		}
	}
	if (lt2d.kept_free_cursor < lt2d.kept_capacity && !lt2d.kept[lt2d.kept_free_cursor].seen)
		free_one = lt2d.kept_free_cursor++;
	else
	{
		for (k = 0; k < lt2d.kept_capacity; k++)
		{
			const struct lt2_glow_kept *kept = &lt2d.kept[k];

			if (kept->seen != lt2d.glow_frame && (free_one < 0 || kept->seen < lt2d.kept[free_one].seen))
				free_one = k;
		}
	}
	if (free_one < 0)
	{
		had = lt2d.kept_capacity;
		if (lt2d_grow((void **)&lt2d.kept, &lt2d.kept_capacity, had + 1, sizeof(lt2d.kept[0]), LT2_GLOW_KEPT))
		{
			free_one = had;
			lt2d.kept_free_cursor = had + 1;
		}
	}
	if (free_one >= 0)
	{
		if (lt2d.kept[free_one].seen)
			lt2d_glow_hash_remove(lt2d.kept[free_one].key);
		memset(&lt2d.kept[free_one], 0, sizeof(lt2d.kept[free_one]));
		memcpy(lt2d.kept[free_one].key, key, sizeof(lt2d.kept[free_one].key));
		if (lt2d_glow_hash_ensure())
		{
			lt2d.kept[free_one].seen = lt2d.glow_frame;
			lt2d_glow_hash_insert(lt2d.kept[free_one].key, free_one);
		}
		else
			lt2d.kept[free_one].seen = lt2d.glow_frame;
	}
	return free_one;
}

/* the newest summaries the GPU is done with, if newer than those read:
each into its kept entry (where it is still that entry's key), in its
mesh's space, its power as drawn (made scene-referred as it is placed:
its material's glow light) */
static void lt2d_glows_read(void)
{
	uint64_t done = xgpu_vulkan_completed();
	uint64_t async_done = xgpu_vulkan_async_completed();
	int order[LT2_GLOW_TURNS], ready = 0, i, j, k, axis;

	for (k = 0; k < LT2_GLOW_TURNS; k++)
	{
		const struct lt2_glow_turn *t = &lt2d.glow_turns[k];

		if (t->buffer && t->serial && !t->read && t->serial <= done &&
			(!t->async_serial || t->async_serial <= async_done))
			order[ready++] = k;
	}
	if (!ready)
		return;
	/* Apply all completed turns in ascending submission order so animated glows
	refreshed every frame never drop an intermediate turn's jobs. */
	for (i = 0; i < ready; i++)
	{
		for (j = i + 1; j < ready; j++)
		{
			if (lt2d.glow_turns[order[j]].serial < lt2d.glow_turns[order[i]].serial)
			{
				int tmp = order[i];
				order[i] = order[j];
				order[j] = tmp;
			}
		}
	}
	for (i = 0; i < ready; i++)
	{
		struct lt2_glow_turn *turn = &lt2d.glow_turns[order[i]];
		const uint32_t *words = turn->count ? xgpu_vulkan_buffer_contents(turn->buffer) : NULL;

		turn->read = 1;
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
				kept->stable = 0;
				continue;
			}
			if (kept->has)
			{
				float max_rel = 0.0f, max_pos = 0.0f, area_rel;

				for (axis = 0; axis < 3; axis++)
				{
					float ref = fabsf(kept->power[axis]) > 1.0e-4f ? fabsf(kept->power[axis]) : 1.0e-4f;
					float rel = fabsf(v[axis] - kept->power[axis]) / ref;
					float pos = fabsf(v[4 + axis] / v[7] - kept->middle[axis]);

					if (rel > max_rel)
						max_rel = rel;
					if (pos > max_pos)
						max_pos = pos;
				}
				area_rel = fabsf(v[3] - kept->area) / (kept->area > 1.0e-4f ? kept->area : 1.0e-4f);
				if (max_rel < 0.005f && max_pos < 0.002f && area_rel < 0.005f)
				{
					if (kept->stable < 4u)
						kept->stable++;
					/* Pure 1-ULP GPU reduction noise: keep exact bits untouched */
					if (max_rel < 1.0e-5f && max_pos < 1.0e-5f && area_rel < 1.0e-5f)
						continue;
				}
				else
					kept->stable = 0;
			}
			keep = kept->has ? LT2_GLOW_SMOOTHING : 0.0f;
			for (axis = 0; axis < 3; axis++)
			{
				kept->power[axis] = keep * kept->power[axis] + (1.0f - keep) * v[axis];
				kept->middle[axis] = keep * kept->middle[axis] + (1.0f - keep) * (v[4 + axis] / v[7]);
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
		glow->first_material = job[19] & 0x7FFFFFFFu;
		glow->first_person = (job[19] >> 31) & 1u;
		light = xgpu_vulkan_lt2_material_glow_light(job[15] == XGPU_VULKAN_RT_GLOW_ALL ? glow->first_material : job[15]);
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
	if (kept->asked)
	{
		uint32_t min_interval = kept->has && kept->stable >= 2u ? LT2_GLOW_SETTLED_INTERVAL : LT2_GLOW_ANIM_INTERVAL;

		if (lt2d.glow_frame - kept->asked < min_interval)
			return 0;
	}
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
/* Prepare a glow-reduction turn: select jobs, grow & upload turn->buffer (CONCURRENT when
async compute is available), and return 1 if a dispatch should run. */
static int lt2d_glows_prepare(struct lt2_glow_turn **out_turn, int *out_turn_index, int *out_count,
	uint32_t out_groups[3], uint32_t out_own[4])
{
	static uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS];
	static int jobs_capacity;
	struct lt2_glow_turn *turn = NULL;
	uint64_t done = xgpu_vulkan_completed();
	uint64_t async_done = xgpu_vulkan_async_completed();
	int count = 0, k, turn_idx = -1, j, refreshed, room, async_buf;

	if (!lt2d.glows_on || !lt2d.job_count)
		return 0;
	for (k = 0; k < LT2_GLOW_TURNS && !turn; k++)
	{
		struct lt2_glow_turn *t = &lt2d.glow_turns[k];

		if (!t->serial || (t->serial <= done && (!t->async_serial || t->async_serial <= async_done) && t->read))
		{
			turn = t;
			turn_idx = k;
		}
	}
	if (!turn)
		return 0;
	memset(lt2d.job_chosen, 0, (size_t)lt2d.job_capacity);
	/* (the room for every job: the turn's asks, the jobs' words) */
	room = jobs_capacity;
	if (!lt2d_grow((void **)&jobs, &room, lt2d.job_count, sizeof(jobs[0]), LT2_GLOW_BUFFER_JOBS))
		return 0;
	jobs_capacity = room;
	room = turn->room;
	if (!lt2d_grow((void **)&turn->kept, &room, lt2d.job_count, sizeof(int), LT2_GLOW_BUFFER_JOBS))
		return 0;
	room = turn->room;
	if (!lt2d_grow((void **)&turn->keys, &room, lt2d.job_count, sizeof(turn->keys[0]), LT2_GLOW_BUFFER_JOBS))
		return 0;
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
		return 0;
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
		async_buf = xgpu_vulkan_async_compute_available();
		if (async_buf)
			xgpu_vulkan_buffer_async_hint(1);
		turn->buffer = xgpu_vulkan_buffer_create(LT2_GLOW_BYTES(capacity));
		if (async_buf)
			xgpu_vulkan_buffer_async_hint(0);
		if (!turn->buffer)
			return 0;
		turn->capacity = capacity;
	}
	turn->read = 0;
	turn->count = 0;
	turn->async_serial = 0;
	xgpu_vulkan_buffer_write(turn->buffer, 0, jobs, (uint32_t)count * XGPU_VULKAN_RT_GLOW_JOB_WORDS * 4u, 1);
	memset(out_own, 0, sizeof(uint32_t) * 4u);
	out_own[0] = (uint32_t)count;
	out_own[1] = (uint32_t)turn->capacity * XGPU_VULKAN_RT_GLOW_JOB_WORDS;
	out_groups[0] = (uint32_t)count;
	out_groups[1] = out_groups[2] = 1u;
	*out_turn = turn;
	*out_turn_index = turn_idx;
	*out_count = count;
	return 1;
}

static void lt2d_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_glow_turn *turn = NULL;
	uint32_t groups[3], own[4];
	int turn_idx = -1, count = 0, written;

	if (!lt2d_glows_prepare(&turn, &turn_idx, &count, groups, own))
		return;
	(void)turn_idx;
	xgpu_vulkan_lt2_set_buffer(frame, LT2_GLOW_SLOT, turn->buffer);
	written = LT2_WRITES_BUFFER(LT2_GLOW_SLOT);
	if (xgpu_vulkan_lt2_dispatch(frame, LT2_GLOW_KERNEL, groups, own, sizeof(own), &written, 1))
		turn->count = count;
	/* (the submission the dispatch was recorded in: read once it is done) */
	turn->serial = xgpu_vulkan_serial();
	turn->async_serial = 0;
	xgpu_vulkan_lt2_set_buffer(frame, LT2_GLOW_SLOT, NULL);
}

void xgpu_vulkan_lt2_lights_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare(LT2_GLOW_KERNEL);
	xgpu_vulkan_lt2_kernel_prepare(LT2_GPU_GRID_KERNEL);
	xgpu_vulkan_lt2_kernel_prepare("lt2_lights_air.comp@1");
	xgpu_vulkan_lt2_kernel_prepare("lt2_lights_air.comp@3");
	xgpu_vulkan_lt2_kernel_prepare("lt2_lights_air.comp@9");
	xgpu_vulkan_lt2_kernel_prepare("lt2_lights_air.comp@b");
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
	if (!xgpu_vulkan_rt_gel_found(texture))
		xgpu_vulkan_rt_textures_find_gel(texture);
	return xgpu_vulkan_rt_gel_found(texture);
}

void xgpu_vulkan_lt2_lights_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_lights_input input;
	const struct xgpu_dynamic_lights_block *block = frame->block;
	const struct xgpu_stream_lt_light *orig_list;
	float positions[XGPU_DYNAMIC_LIGHTS_MAXIMUM][4];
	uint32_t *lane = frame->common->lane[LT2_LANE_LIGHTS];
	int window = xgpu_vulkan_lt_lights_window(), count = 0, index;
	uint32_t emitters_new = 0;
	static unsigned log_seen;

	memset(lane, 0, sizeof(frame->common->lane[0]));
	if (lt2d.prepass_done_valid && !frame->cut &&
		lt2d.prepass_done_frame == xgpu_vulkan_frame_number() &&
		lt2d.prepass_done_window == window)
	{
		memcpy(lane, lt2d.prepass_lane, sizeof(lt2d.prepass_lane));
		return;
	}
	lt2d.prepass_done_valid = 0;
	if (!lt2d.made)
	{
		lt2_lights_reset(&lt2_lights);
		lt2d.made = 1;
	}
	if (xgpu_vulkan_lt2_settings_fresh(&log_seen))
	{
		const char *given = getenv("HALO_LT2_LIGHTS_LOG"), *glows = getenv("HALO_LT2_GLOWS");
		const char *gpu_grid = getenv("HALO_LT2_GPU_GRID");
		const char *light_cdf = getenv("HALO_LT2_LIGHT_CDF");
		int new_light_cdf = !(light_cdf && !strcmp(light_cdf, "0"));

		if (lt2d.log_read && new_light_cdf != lt2d.light_cdf_on)
			lt2d.gpu_grid_valid = 0;
		lt2d.light_cdf_on = new_light_cdf;
		lt2d.log_read = 1;
		lt2d.log = given && atoi(given) > 0;
		lt2d.glows_on = !glows || atoi(glows) != 0;
		glows = getenv("HALO_LT2_EFFECT_GLOWS");
		lt2d.effect_glows_off = glows && atoi(glows) == 0;
		glows = getenv("HALO_LT2_LIGHTS_COPIES");
		lt2d.copies = glows ? atoi(glows) : 0;
		lt2d.gpu_grid_on = !gpu_grid || atoi(gpu_grid) != 0;
		if (!lt2d.glows_on)
			lt2d.glow_count = 0;
	}
	memset(&input, 0, sizeof(input));
	input.path_traced = xgpu_vulkan_pt_on();
	input.effect_glows_off = lt2d.effect_glows_off;
	input.copies = lt2d.copies;
	input.list = window >= 0 ? xgpu_vulkan_lt_lights(window, &input.listed, &input.list_frame) : NULL;
	orig_list = input.list;
	if (input.list)
	{
		input.bits = xgpu_vulkan_lt_light_changes(window, &count, NULL, &emitters_new);
		if (count != input.listed)
			input.bits = NULL;
	}
	/* In PT mode (physical 1/d^2 lighting, no classic T(d/range) curve):
	1. Conserve radiant flux for non-first-person flying projectile lights whose 2001 Xbox
	   ligh radii (1.0-2.0 wu) produce tiny raw power (0.034-0.135) and are excluded from
	   LT2_GLOWING_GAIN (4.5x) in lt2_lights.glsl. Smoothly taper extra boost near the eye
	   [0.35, 0.75] wu so FP-fired bolts never blow out near the camera.
	2. Expand non-panel/non-fixture/non-still dynamic light ranges to their physical 1e-3
	   cutoff up to LT2_RANGE_MOST (or LT2_DYNAMIC_RANGE_MOST). */
	if (input.path_traced && input.list && input.listed > 0 &&
		lt2d_grow((void **)&lt2d.list_copy, &lt2d.list_copy_capacity, input.listed, sizeof(lt2d.list_copy[0]), 256))
	{
		const float *cam = frame->pass ? frame->pass->camera[0] : NULL;

		memcpy(lt2d.list_copy, input.list, (size_t)input.listed * sizeof(lt2d.list_copy[0]));
		for (index = 0; index < input.listed; index++)
		{
			struct xgpu_stream_lt_light *r = &lt2d.list_copy[index];
			uint32_t src = r->id[1] >> 24;
			int is_proj_point = r->kind == XGPU_LT_LIGHT_POINT &&
				(r->flags & XGPU_LT_LIGHT_PROJECTILE) &&
				!(r->flags & (XGPU_LT_LIGHT_FIRST_PERSON | XGPU_LT_LIGHT_STILL));

			if (is_proj_point)
			{
				float peak = fmaxf(r->power[0], fmaxf(r->power[1], r->power[2]));

				if (peak > 0.0f)
				{
					float base_gain = 1.0f;
					float eye_t = 1.0f;

					if (src == XGPU_LT_LIGHT_SOURCE_GAME || src == XGPU_LT_LIGHT_SOURCE_COPY)
						base_gain = 6.5f / (1.0f + 0.45f * peak);
					else if (src == XGPU_LT_LIGHT_SOURCE_EFFECT)
						base_gain = 2.5f / (1.0f + 0.50f * peak);
					else if (src >= XGPU_LT_LIGHT_SOURCE_OWN_FIRST && src < XGPU_LT_LIGHT_SOURCE_GAME)
						base_gain = 1.85f / (1.0f + 0.60f * peak);

					if (cam && base_gain > 1.0f)
					{
						float dx = r->position[0] - cam[0];
						float dy = r->position[1] - cam[1];
						float dz = r->position[2] - cam[2];
						float d_eye = sqrtf(dx * dx + dy * dy + dz * dz);

						if (d_eye <= 0.35f)
							eye_t = 0.0f;
						else if (d_eye < 0.75f)
						{
							float t = (d_eye - 0.35f) / (0.75f - 0.35f);
							eye_t = t * t * (3.0f - 2.0f * t);
						}
					}
					if (base_gain > 1.0f)
					{
						float gain = 1.0f + (base_gain - 1.0f) * eye_t;

						r->power[0] *= gain;
						r->power[1] *= gain;
						r->power[2] *= gain;
						if (r->power_scale > 0.0f)
							r->power_scale *= gain;
					}
				}
			}

			if ((r->kind == XGPU_LT_LIGHT_POINT || r->kind == XGPU_LT_LIGHT_SPOT) &&
				src != XGPU_LT_LIGHT_SOURCE_FIXTURE && src != XGPU_LT_LIGHT_SOURCE_SUN &&
				(src != XGPU_LT_LIGHT_SOURCE_EFFECT || is_proj_point) &&
				!(r->flags & XGPU_LT_LIGHT_STILL) && r->range > 0.0f)
			{
				float peak = fmaxf(r->power[0], fmaxf(r->power[1], r->power[2]));

				if (r->flags & XGPU_LT_LIGHT_FLASHLIGHT)
					peak *= 4.0f;
				else if (r->flags & XGPU_LT_LIGHT_HEADLIGHT)
					peak *= 16.0f;
				if (peak > 0.0f)
				{
					float phys_reach = sqrtf(peak / LT2_LAMP_LEAST);
					float cap = ((r->flags & (XGPU_LT_LIGHT_FLASHLIGHT | XGPU_LT_LIGHT_HEADLIGHT)) || peak > 12.0f) ?
						LT2_RANGE_MOST : LT2_DYNAMIC_RANGE_MOST;

					if (phys_reach > cap)
						phys_reach = cap;
					if (phys_reach > r->range)
						r->range = phys_reach;
				}
			}
		}
		input.list = lt2d.list_copy;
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
		/* Keep block row 1/range in sync with records whose range was expanded in
		lt_lights_build.c (flashlights/headlights/baked) or above (PT dynamic
		lights), so lt2_record() matches by (position, range) rather than falling
		back to lt2_from_block(). */
		if (input.rows > 0 && input.list && orig_list && input.listed > 0)
		{
			int row, k, eligible = 0, ht_cap = 256, ht_ok = 0;
			uint32_t ht_mask = 0;

			memcpy(positions, block->position, (size_t)input.rows * sizeof(positions[0]));
			for (k = 0; k < input.listed; k++)
			{
				const struct xgpu_stream_lt_light *r = &orig_list[k];

				if (r->kind == XGPU_LT_LIGHT_POINT || r->kind == XGPU_LT_LIGHT_SPOT ||
					r->kind == XGPU_LT_LIGHT_PANEL)
					eligible++;
			}
			if (eligible > 0)
			{
				while (ht_cap < eligible * 2)
					ht_cap *= 2;
				if (lt2d_grow((void **)&lt2d.pos_head, &lt2d.pos_head_cap, ht_cap, sizeof(int), 256) &&
					lt2d_grow((void **)&lt2d.pos_next, &lt2d.pos_next_cap, input.listed, sizeof(int), 256))
				{
					ht_mask = (uint32_t)(ht_cap - 1);
					memset(lt2d.pos_head, 0xFF, (size_t)ht_cap * sizeof(int));
					/* Insert in reverse k order so each bucket chain is in strictly ascending k order. */
					for (k = input.listed - 1; k >= 0; k--)
					{
						const struct xgpu_stream_lt_light *r = &orig_list[k];

						if (r->kind != XGPU_LT_LIGHT_POINT && r->kind != XGPU_LT_LIGHT_SPOT &&
							r->kind != XGPU_LT_LIGHT_PANEL)
							continue;
						if (!isfinite(r->position[0]) || !isfinite(r->position[1]) || !isfinite(r->position[2]))
							continue;
						{
							int ix = (int)floorf(r->position[0] * 100.0f);
							int iy = (int)floorf(r->position[1] * 100.0f);
							int iz = (int)floorf(r->position[2] * 100.0f);
							uint32_t h = ((uint32_t)ix * 73856093u) ^ ((uint32_t)iy * 19349663u) ^
								((uint32_t)iz * 83492791u);
							uint32_t bucket = (h ^ (h >> 16)) & ht_mask;

							lt2d.pos_next[k] = lt2d.pos_head[bucket];
							lt2d.pos_head[bucket] = k;
						}
					}
					ht_ok = 1;
				}
				for (row = 0; row < input.rows; row++)
				{
					float w = positions[row][3];
					float reach = w != 0.0f ? 1.0f / fabsf(w) : 0.0f;
					int exact = -1, fallback = -1;

					if (!(reach > 0.0f))
						continue;
					if (ht_ok && isfinite(positions[row][0]) && isfinite(positions[row][1]) &&
						isfinite(positions[row][2]))
					{
						float fx = positions[row][0] * 100.0f;
						float fy = positions[row][1] * 100.0f;
						float fz = positions[row][2] * 100.0f;
						int ix = (int)floorf(fx), iy = (int)floorf(fy), iz = (int)floorf(fz);
						float rx = fx - (float)ix, ry = fy - (float)iy, rz = fz - (float)iz;
						int x0 = rx < 0.11f ? ix - 1 : ix, x1 = rx > 0.89f ? ix + 1 : ix;
						int y0 = ry < 0.11f ? iy - 1 : iy, y1 = ry > 0.89f ? iy + 1 : iy;
						int z0 = rz < 0.11f ? iz - 1 : iz, z1 = rz > 0.89f ? iz + 1 : iz;
						int cx, cy, cz;

						for (cz = z0; cz <= z1; cz++)
							for (cy = y0; cy <= y1; cy++)
								for (cx = x0; cx <= x1; cx++)
								{
									uint32_t h = ((uint32_t)cx * 73856093u) ^ ((uint32_t)cy * 19349663u) ^
										((uint32_t)cz * 83492791u);
									uint32_t bucket = (h ^ (h >> 16)) & ht_mask;

									for (k = lt2d.pos_head[bucket]; k >= 0; k = lt2d.pos_next[k])
									{
										const struct xgpu_stream_lt_light *r = &orig_list[k];
										float dx, dy, dz;

										if (exact >= 0 && k >= exact)
											break;
										dx = r->position[0] - positions[row][0];
										dy = r->position[1] - positions[row][1];
										dz = r->position[2] - positions[row][2];
										if (dx * dx + dy * dy + dz * dz >= 1.0e-6f)
											continue;
										if (fabsf(r->range - reach) <= 1.0e-3f * (reach > 1.0f ? reach : 1.0f))
										{
											exact = k;
											break;
										}
										if ((fallback < 0 || k < fallback) && input.list[k].range > reach)
											fallback = k;
									}
								}
					}
					else
					{
						for (k = 0; k < input.listed; k++)
						{
							const struct xgpu_stream_lt_light *r = &orig_list[k];
							float dx = r->position[0] - positions[row][0];
							float dy = r->position[1] - positions[row][1];
							float dz = r->position[2] - positions[row][2];

							if (r->kind != XGPU_LT_LIGHT_POINT && r->kind != XGPU_LT_LIGHT_SPOT &&
								r->kind != XGPU_LT_LIGHT_PANEL)
								continue;
							if (dx * dx + dy * dy + dz * dz >= 1.0e-6f)
								continue;
							if (fabsf(r->range - reach) <= 1.0e-3f * (reach > 1.0f ? reach : 1.0f))
							{
								exact = k;
								break;
							}
							if (fallback < 0 && input.list[k].range > reach)
								fallback = k;
						}
					}
					{
						int matched = exact >= 0 ? exact : fallback;

						if (matched >= 0 && input.list[matched].range > 0.0f &&
							fabsf(input.list[matched].range - reach) > 1.0e-3f * (reach > 1.0f ? reach : 1.0f))
						{
							positions[row][3] = (w < 0.0f ? -1.0f : 1.0f) / input.list[matched].range;
						}
					}
				}
			}
			input.position = (const float (*)[4])positions;
		}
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
	/* A bounce can land outside the camera frustum and see light from a glow there. */
	input.view_on = !input.path_traced;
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
	{
		int want_gpu = lt2d.gpu_grid_on && lt2d.copies <= 1;

		input.skip_grid = want_gpu || lt2d.gpu_grid_used_last;
		lt2_lights_frame(&lt2_lights, &input);
		if (want_gpu && lt2_lights.top <= LT2_GPU_GRID_MAX_LIGHTS)
		{
			lt2d.gpu_grid_frame = 1;
			lt2d.gpu_grid_used_last = 1;
			/* A PT view can exit before lights_draw (e.g. no opaque
			targets). Keep the change until the GPU sees the new rows. */
			if (input.path_traced && lt2_lights.grid_dirty)
				lt2d.grid_pending = 1;
		}
		else
		{
			if (input.skip_grid)
				lt2_lights_rebuild_cpu(&lt2_lights);
			lt2d.gpu_grid_frame = 0;
			lt2d.gpu_grid_used_last = 0;
			lt2d.gpu_grid_valid = 0;
		}
	}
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

static struct xgpu_vulkan_image *lt2d_image(uint8_t format, uint32_t width, uint32_t height, uint32_t extra_usage)
{
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED | extra_usage;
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

static int lt2d_air_camera_smooth(void)
{
	const struct pt_camera_continuity *cont = pt_camera_continuity_current();

	return cont && cont->initialized && !cont->is_cut;
}

static float lt2d_air_pan_factor(void)
{
	const struct pt_camera_continuity *cont = pt_camera_continuity_current();

	return (cont && cont->initialized) ? cont->pan_factor : 1.0f;
}

static int lt2d_air_async_enabled(void)
{
	if (!pt_async_post_allowed())
		return 0;
	if (!lt2d.air_read)
	{
		const char *async_env = getenv("HALO_LT2_AIR_ASYNC");

		lt2d.air_async_on = !async_env || atoi(async_env) != 0;
	}
	return lt2d.air_async_on;
}

/* Whether at least one active boxed changing light can contribute to the volumetric
 * air grid (excludes LT2_LIGHT_NO_VOLUME micro-emitters and non-FP gelled spotlights,
 * whose beams are rendered per-pixel in lt2_volume_sun.comp). */
static int lt2d_has_volume_dynamic_lights(void)
{
	int slot;

	if (!lt2_lights.rows || lt2_lights.changing <= 0)
		return 0;
	for (slot = 0; slot < lt2_lights.top; slot++)
	{
		const struct lt2_lights_slot *s = &lt2_lights.slots[slot];
		const float (*t)[4];
		uint32_t flags;
		int shape;

		if (!s->used || !s->boxed)
			continue;
		t = (const float (*)[4])lt2_lights.rows[lt2_lights.changing_row + slot];
		if (!(t[1][0] > 0.0f || t[1][1] > 0.0f || t[1][2] > 0.0f))
			continue;
		memcpy(&flags, &t[4][3], sizeof(flags));
		if (flags & LT2_LIGHT_NO_VOLUME)
			continue;
		shape = (int)t[2][3];
		if (shape == LT2_SHAPE_SPOT && t[3][1] != 0.0f && !(flags & LT2_LIGHT_FIRST_PERSON))
			continue;
		return 1;
	}
	return 0;
}

static int lt2d_enclosed_indoor(void)
{
	return xgpu_vulkan_pt_on() && lt2_pt.wavefront &&
		lt2_state.weather.wind[2] < -0.5f && lt2_pt.sun_absent_frames >= 3;
}

int xgpu_vulkan_lt2_lights_sun_absent_steady(void)
{
	return xgpu_vulkan_pt_on() && lt2_pt.wavefront &&
		lt2_lights.suns > 0 && lt2_pt.sun_absent_frames >= 3;
}

uint32_t xgpu_vulkan_lt2_lights_air_generation(void)
{
	return lt2d.air_gen;
}

static uint64_t lt2d_volume_lights_hash_now(void)
{
	uint64_t h = 14695981039346656037ull;
	uint64_t bake_gen = xgpu_vulkan_lt2_bake_lamps_generation();
	const uint8_t *bp = (const uint8_t *)&bake_gen;
	size_t i;
	int slot;

	for (i = 0; i < sizeof(bake_gen); i++)
		h = (h ^ (uint64_t)bp[i]) * 1099511628211ull;
	if (!lt2_lights.rows || lt2_lights.changing <= 0)
		return h;
	for (slot = 0; slot < lt2_lights.top; slot++)
	{
		const struct lt2_lights_slot *s = &lt2_lights.slots[slot];
		const float (*t)[4];
		const uint8_t *rp;
		uint32_t flags, slot_u = (uint32_t)slot;
		int shape;

		if (!s->used || !s->boxed)
			continue;
		t = (const float (*)[4])lt2_lights.rows[lt2_lights.changing_row + slot];
		if (!(t[1][0] > 0.0f || t[1][1] > 0.0f || t[1][2] > 0.0f))
			continue;
		memcpy(&flags, &t[4][3], sizeof(flags));
		if (flags & (LT2_LIGHT_NO_VOLUME | LT2_LIGHT_STILL | LT2_LIGHT_LIGHTMAP | LT2_LIGHT_STILL_COPY))
			continue;
		shape = (int)t[2][3];
		if (shape == LT2_SHAPE_SUN)
			continue;
		if (shape == LT2_SHAPE_SPOT && t[3][1] != 0.0f && !(flags & LT2_LIGHT_FIRST_PERSON))
			continue;
		rp = (const uint8_t *)&slot_u;
		for (i = 0; i < sizeof(slot_u); i++)
			h = (h ^ (uint64_t)rp[i]) * 1099511628211ull;
		rp = (const uint8_t *)t;
		for (i = 0; i < sizeof(lt2_emitter_row); i++)
			h = (h ^ (uint64_t)rp[i]) * 1099511628211ull;
	}
	return h;
}

uint32_t xgpu_vulkan_lt2_lights_emitters_generation(void)
{
	uint64_t h = lt2d_volume_lights_hash_now();

	if (!lt2d.vol_lights_hash_valid || h != lt2d.vol_lights_hash)
	{
		lt2d.vol_lights_hash = h;
		lt2d.vol_lights_hash_valid = 1;
		lt2d.vol_emitters_gen++;
	}
	return lt2d.vol_emitters_gen;
}

static int lt2d_air_settings_changed(void)
{
	static unsigned air_seen;

	if (!xgpu_vulkan_lt2_settings_fresh(&air_seen))
		return 0;
	{
		const char *given = getenv("HALO_LT2_AIR");
		const char *temporal = getenv("HALO_LT2_AIR_TEMPORAL");
		const char *sharc_env = getenv("HALO_AIR_SHARC");
		const char *async_env = getenv("HALO_LT2_AIR_ASYNC");
		int on = !given || atoi(given) != 0;

		/* (said as it changes: off, the transparents keep the game's
		light and lane V's fog is Halo's own, unlit) */
		if (lt2d.air_read && on != lt2d.air_on)
			lt2d.air_said = 0;
		lt2d.air_read = 1;
		lt2d.air_on = on;
		lt2d.air_temporal = !temporal || atoi(temporal) != 0;
		lt2d.air_sharc = !sharc_env || atoi(sharc_env) != 0;
		lt2d.air_async_on = !async_env || atoi(async_env) != 0;
	}
	return 1;
}

/* Whether the previous converged still-camera air grid can be reused verbatim without
 * dispatching lt2_lights_air_mark + carry + air (~88 MB/fr saved, periodic 1-in-8 refresh
 * still catches moving vehicles/doors crossing sun shafts). */
static int lt2d_air_can_skip_still(const struct xgpu_vulkan_lt2_frame *frame)
{
	float sky[3];
	int sky_culled, sun_absent_steady, have_sun, s;

	if (lt2d_air_settings_changed())
		return 0;
	if (!lt2d.air_read || !lt2d.air_on || !lt2d.air_temporal || lt2d.air_idle ||
		!lt2d.air_dlss_valid || !lt2d.made || !lt2_lights.rows || !lt2d.lights || !lt2d.grid ||
		!xgpu_vulkan_lt2_bake_lattice() || xgpu_vulkan_lt2_bake_holding() ||
		!frame || !frame->pass || frame->cut || !(frame->pass->history[0] > 0.0f))
		return 0;
	if (lt2d.air_still_converge < 16 || lt2d.air_still_skip >= 7)
		return 0;
	if (xgpu_vulkan_lt2_lights_emitters_generation() != lt2d.air_last_emitters_gen)
		return 0;
	if (!pt_camera_unjittered_equal(lt2d.air_dlss_camera, frame->pass->camera) ||
		memcmp(lt2d.air_dlss_corners, frame->pass->corners, sizeof(lt2d.air_dlss_corners)) != 0 ||
		!pt_camera_unjittered_equal(lt2d.air_dlss_camera, frame->pass->previous) ||
		memcmp(lt2d.air_dlss_corners, frame->pass->previous_corners, sizeof(lt2d.air_dlss_corners)) != 0)
		return 0;
	sky_culled = xgpu_vulkan_lt2_sky_pvs_culled() != 0;
	sun_absent_steady = xgpu_vulkan_lt2_lights_sun_absent_steady();
	have_sun = lt2_lights.suns > 0 && !sky_culled && !sun_absent_steady;
	if (have_sun != lt2d.air_last_have_sun || lt2_lights.suns != lt2d.air_last_suns)
		return 0;
	xgpu_vulkan_lt2_sky_tag_mean(sky);
	if (memcmp(sky, lt2d.air_last_sky, sizeof(sky)) != 0)
		return 0;
	if (lt2_lights.suns > 0 && memcmp(lt2_lights.rows[0], lt2d.air_last_sun0, sizeof(lt2d.air_last_sun0)) != 0)
		return 0;
	s = lt2d.air_dlss_slot & 1;
	if (!lt2d.air[s] || !lt2d.air_sun[0] || !lt2d.air_sun[1])
		return 0;
	return 1;
}

/* Prepare air-grid images, buffers, descriptor slots, and push-constant payloads
 * on the graphics thread (so any new image layout transitions or buffer zero-fills
 * are recorded before an async-compute fence). Returns 1 if ready to dispatch. */
static int lt2d_air_prepare(struct xgpu_vulkan_lt2_frame *frame, struct lt2_air_mark_own *mark,
	struct lt2_air_own *own, uint32_t groups[3], int *wcount, int *out_parity, int *out_slot,
	char carry_kernel[64], char air_kernel[64])
{
	struct xgpu_vulkan_image *was;
	int fresh, now, slot, async_ok;

	if (!lt2d.made || !lt2_lights.rows || !lt2d.lights || !lt2d.grid || !frame || !frame->pass)
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	(void)lt2d_air_settings_changed();
	if (!lt2d.air_on)
	{
		if (!lt2d.air_said)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air off (HALO_LT2_AIR=0): the transparents keep "
				"the game's light, the fog is unlit");
		lt2d.air_said = 1;
		lt2d.air_dlss_valid = 0;
		lt2d.air_dlss_pending = 0;
		lt2d.air_reprojected = 0;
		lt2d.air_half_reused = 0;
		lt2d.air_still_converge = 0;
		lt2d.air_still_skip = 0;
		lt2d.air_gen++;
		/* (turned off while it is drawn, a live setting's: its image let
		go of, so that the draws do not go on reading the last grid it
		made where lane V's does not take its place (no fog: the image's
		destroy unbinds it), and it starts whole again when turned on) */
		for (slot = 0; slot < 2; slot++)
		{
			if (lt2d.air[slot])
			{
				xgpu_vulkan_lt2_image_free(lt2d.air[slot]);
				lt2d.air[slot] = NULL;
			}
			if (lt2d.air_hist[slot])
			{
				xgpu_vulkan_lt2_image_free(lt2d.air_hist[slot]);
				lt2d.air_hist[slot] = NULL;
			}
			lt2d.air_slot_fresh[slot] = 1;
		}
		return 0;
	}
	if (!xgpu_vulkan_lt2_bake_lattice())
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	lt2d.air_idle = 0;
	if (++lt2d.air_frames == 0)
		lt2d.air_frames = 1;
	now = (int)(lt2d.air_frames & 1u);
	async_ok = lt2d_air_async_enabled();
	slot = async_ok ? now : 0;

	/* Pre-allocate both ping-pong slots when async overlap is active so the first async frame
	 * never stalls creating a fresh image/buffer, while keeping per-slot fresh-clear tracking exact. */
	if (async_ok)
	{
		int s;

		for (s = 0; s < 2; s++)
		{
			struct xgpu_vulkan_image *prev_img = lt2d.air[s];

			xgpu_vulkan_image_async_hint(1);
			lt2d.air[s] = xgpu_vulkan_lt2_image(lt2d.air[s], XGPU_VULKAN_FORMAT_RGBA16F, 2 * XGPU_LT_GRID_WIDTH,
				XGPU_LT_GRID_ROWS);
			xgpu_vulkan_image_async_hint(0);
			if (lt2d.air[s] != prev_img)
				lt2d.air_slot_fresh[s] = 1;
			if (!lt2d.air_buffer[s])
			{
				xgpu_vulkan_buffer_async_hint(1);
				lt2d.air_buffer[s] = xgpu_vulkan_lt2_buffer(LT2_AIR_BUFFER_BYTES);
				xgpu_vulkan_buffer_async_hint(0);
				lt2d.air_slot_fresh[s] = 1;
			}
		}
		fresh = lt2d.air_slot_fresh[slot];
		lt2d.air_slot_fresh[slot] = 0;
	}
	else
	{
		was = lt2d.air[slot];
		lt2d.air[slot] = xgpu_vulkan_lt2_image(lt2d.air[slot], XGPU_VULKAN_FORMAT_RGBA16F, 2 * XGPU_LT_GRID_WIDTH,
			XGPU_LT_GRID_ROWS);
		fresh = (lt2d.air[slot] != was) || lt2d.air_slot_fresh[slot];
		if (!lt2d.air_buffer[slot])
		{
			lt2d.air_buffer[slot] = xgpu_vulkan_lt2_buffer(LT2_AIR_BUFFER_BYTES);
			fresh = 1;
		}
		lt2d.air_slot_fresh[slot] = 0;
	}
	if (!lt2d.air[slot] || !lt2d.air_buffer[slot])
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air[slot]);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_LIGHTS, lt2d.air_buffer[slot]);
	/* (the sun's history: the two images in turn, the one written the
	frame before read now; none, the kernel keeps none) */
	{
		if (async_ok)
			xgpu_vulkan_image_async_hint(1);
		lt2d.air_sun[now] = xgpu_vulkan_lt2_image(lt2d.air_sun[now], XGPU_VULKAN_FORMAT_RGBA16F, XGPU_LT_GRID_WIDTH,
			XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH);
		lt2d.air_sun[now ^ 1] = xgpu_vulkan_lt2_image(lt2d.air_sun[now ^ 1], XGPU_VULKAN_FORMAT_RGBA16F,
			XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH);
		if (lt2d.air_sun[0] && lt2d.air_sun[1])
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[now]);
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[now ^ 1]);
		}
		if (lt2d.air_temporal)
		{
			lt2d.air_hist[now] = xgpu_vulkan_lt2_image(lt2d.air_hist[now], XGPU_VULKAN_FORMAT_RGBA16F,
				2 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH);
			lt2d.air_hist[now ^ 1] = xgpu_vulkan_lt2_image(lt2d.air_hist[now ^ 1], XGPU_VULKAN_FORMAT_RGBA16F,
				2 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH);
			if (lt2d.air_hist[0] && lt2d.air_hist[1])
			{
				xgpu_vulkan_lt2_set_image(frame, LT2_AIR_HIST_NOW, lt2d.air_hist[now]);
				xgpu_vulkan_lt2_set_image(frame, LT2_AIR_HIST_BEFORE, lt2d.air_hist[now ^ 1]);
			}
		}
		if (async_ok)
			xgpu_vulkan_image_async_hint(0);
	}

	memset(mark, 0, sizeof(*mark));
	mark->mode[1] = fresh ? 1.0f : 0.0f;
	memcpy(mark->corners, frame->pass->corners, sizeof(mark->corners));

	groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
	groups[1] = (XGPU_LT_GRID_HEIGHT + 1 + 7) / 8;
	groups[2] = 1;

	memset(own, 0, sizeof(*own));
	/* (the frame's number, from 1: the stamp a cell's history was written
	with; 0 without the history's images) */
	if (lt2d.air_sun[0] && lt2d.air_sun[1])
		own->air[0] = lt2d.air_frames;
	/* In pure PT (where probes are disabled), give the air grid direct access to
	 * static lamps + the 64x64x32 lamp grid so snow, smoke, and fog receive real
	 * static lamp lighting and sky occlusion instead of flat unoccluded sky ambient. */
	if (xgpu_vulkan_pt_on())
	{
		struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();
		struct xgpu_vulkan_buffer *lamp_grid = xgpu_vulkan_lt2_pt_lamp_grid();
		struct xgpu_vulkan_buffer *wf_counts = xgpu_vulkan_lt2_pt_wf_vis_counts(frame);
		struct xgpu_vulkan_buffer *sharc = lt2d.air_sharc ? xgpu_vulkan_lt2_pt_sharc() : NULL;

		own->air[1] = 1u;
		if (lamps && lamp_grid)
		{
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, lamps);
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, lamp_grid);
			own->air[1] |= 2u;
		}
		if (wf_counts)
		{
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, wf_counts);
			own->air[1] |= 8u;
		}
		if (sharc)
		{
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, sharc);
			own->air[1] |= 512u;
		}
	}
	if (xgpu_vulkan_lt2_sky_pvs_culled())
		own->air[1] |= 32u;
	int has_vol_dyn = lt2d_has_volume_dynamic_lights();
	if (has_vol_dyn)
		own->air[1] |= 128u;
	if (lt2d.gpu_grid_frame && lt2d.gpu_grid_valid)
		own->air[1] |= 1024u;
	int is_integrated = 0;
	{
		struct xgpu_vulkan_capabilities acaps;

		xgpu_vulkan_capabilities(&acaps);
		if (!acaps.pt_recommended)
		{
			own->air[1] |= 256u;
			is_integrated = 1;
		}
	}
	{
		uint32_t stride = 1u;
		int pure_pt = xgpu_vulkan_pt_on() != 0;
		int sky_culled = xgpu_vulkan_lt2_sky_pvs_culled() != 0;
		int sun_absent_steady = xgpu_vulkan_lt2_lights_sun_absent_steady();
		int have_sun = lt2_lights.suns > 0 && !sky_culled && !sun_absent_steady;
		int has_dyn = has_vol_dyn;
		uint32_t carry_spec, air_spec;

		int cam_smooth = own->air[0] != 0u && !frame->cut && frame->pass->history[0] > 0.0f &&
			lt2d_air_camera_smooth();

		if (!cam_smooth)
		{
			/* Camera snap (1P<->3P vehicle transition, FOV/clip jump, or cut):
			reset temporal air history, clear stale marked cells, and refresh 100% of froxels. */
			own->air[1] |= 16u;
			mark->mode[1] = 1.0f;
			lt2d.air_dlss_valid = 0;
		}
		else if ((own->air[0] & 1023u) <= 1u)
		{
			/* On 1024-frame stamp wrap, flush unmarked cells in both ping-pong history buffers
			so dead froxels can never collide with a wrapped prev_stamp. */
			mark->mode[1] = 1.0f;
		}
		if (lt2d.air_temporal && lt2d.air_sun[0] && lt2d.air_sun[1] && lt2d.air_hist[0] && lt2d.air_hist[1])
		{
			own->air[1] |= 4u;
			mark->mode[0] = 1.0f;
			if (cam_smooth)
			{
				float pf = lt2d_air_pan_factor();

				if (is_integrated)
				{
					if (pf < 0.15f)
						stride = 8u;
					else if (pf < 0.45f)
						stride = 4u;
					else
						stride = 1u;
				}
				else if (sky_culled || sun_absent_steady)
				{
					/* Indoor rooms (PVS-culled BSPs or steady sun_absent corridors like c40_hall):
					 * static emissive strips never move while dynamic combat lights & flashlight
					 * run live every frame in lt2_lights_air_carry.comp, so 8-frame carry halves rays. */
					if (pf < 0.15f)
						stride = 8u;
					else if (pf < 0.40f)
						stride = 4u;
					else if (pf < 0.60f)
						stride = 2u;
					else
						stride = 1u;
				}
				else
				{
					/* Discrete RT GPUs: cap temporal cadence at 4 frames (2 frames during moderate
					 * vehicle driving / Pelican motion, full 1-frame refresh only on rapid whip). */
					if (pf < 0.30f)
						stride = 4u;
					else if (pf < 0.65f)
						stride = 2u;
					else
						stride = 1u;
				}
			}
		}
		own->air[2] = stride;
		mark->mode[2] = (float)stride;
		mark->mode[3] = (float)(own->air[0] & (stride - 1u));
		carry_spec = (have_sun ? 2u : 0u) | (has_dyn ? 8u : 0u);
		air_spec = (pure_pt ? 1u : 0u) | (have_sun ? 2u : 0u) | (stride > 1u ? 4u : 0u) | (has_dyn ? 8u : 0u);
		if (carry_kernel)
		{
			if (stride > 1u)
				snprintf(carry_kernel, 64, "%s@%x", LT2_AIR_CARRY_KERNEL, carry_spec);
			else
				carry_kernel[0] = '\0';
		}
		if (air_kernel)
			snprintf(air_kernel, 64, "%s@%x", LT2_AIR_KERNEL, air_spec);
		lt2d.air_pending_have_sun = have_sun;
		lt2d.air_pending_suns = lt2_lights.suns;
		lt2d.air_pending_emitters_gen = xgpu_vulkan_lt2_lights_emitters_generation();
	}
	xgpu_vulkan_lt2_sky_tag_mean(own->sky);
	memcpy(lt2d.air_pending_sky, own->sky, sizeof(lt2d.air_pending_sky));
	if (lt2_lights.suns > 0)
		memcpy(lt2d.air_pending_sun0, lt2_lights.rows[0], sizeof(lt2d.air_pending_sun0));
	else
		memset(lt2d.air_pending_sun0, 0, sizeof(lt2d.air_pending_sun0));
	*wcount = (own->air[1] & 4u) ? 3 : 2;
	if (out_parity)
		*out_parity = now;
	if (out_slot)
		*out_slot = slot;
	return 1;
}

static void lt2d_air_finish_state(const struct xgpu_vulkan_lt2_frame *frame, const struct lt2_air_own *own,
	int parity, int slot)
{
	int is_still = 0;

	lt2d.air_stamp = (lt2d.air_pending_have_sun && own->air[0]) ? own->air[0] % 1024u + 1u : 0u;
	lt2d.air_reprojected = 0;
	lt2d.air_gen++;
	is_still = frame && frame->pass && !frame->cut && frame->pass->history[0] > 0.0f &&
		lt2d.air_pending_emitters_gen == lt2d.air_last_emitters_gen &&
		pt_camera_unjittered_equal(frame->pass->camera, frame->pass->previous) &&
		memcmp(frame->pass->corners, frame->pass->previous_corners, sizeof(frame->pass->corners)) == 0;
	lt2d.air_last_have_sun = lt2d.air_pending_have_sun;
	lt2d.air_last_suns = lt2d.air_pending_suns;
	lt2d.air_last_emitters_gen = lt2d.air_pending_emitters_gen;
	memcpy(lt2d.air_last_sky, lt2d.air_pending_sky, sizeof(lt2d.air_last_sky));
	memcpy(lt2d.air_last_sun0, lt2d.air_pending_sun0, sizeof(lt2d.air_last_sun0));
	lt2d.air_still_skip = 0;
	xgpu_vulkan_lt_grid_set(lt2d.air[slot]);
	if (frame && frame->pass)
	{
		lt2d.air_dlss_valid = 1;
		lt2d.air_dlss_parity = parity;
		lt2d.air_dlss_slot = slot;
		lt2d.air_dlss_stamp = lt2d.air_stamp;
		memcpy(lt2d.air_dlss_camera, frame->pass->camera, sizeof(lt2d.air_dlss_camera));
		memcpy(lt2d.air_dlss_corners, frame->pass->corners, sizeof(lt2d.air_dlss_corners));
	}
	if (is_still)
	{
		if (lt2d.air_still_converge < 64)
			lt2d.air_still_converge++;
	}
	else
		lt2d.air_still_converge = 0;
	if (!lt2d.air_said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air (%dx%dx%d cells, those before the surfaces) "
			"lights the transparents", XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT, XGPU_LT_GRID_DEPTH);
	lt2d.air_said = 1;
}

static void lt2d_air_dispatch_inline(struct xgpu_vulkan_lt2_frame *frame, const struct lt2_air_mark_own *mark,
	const struct lt2_air_own *own, const uint32_t groups[3], int wcount, int parity, int slot,
	const char *carry_kernel, const char *air_kernel)
{
	int written[4];
	int split = carry_kernel && carry_kernel[0];

	/* Disjoint 12-word header {0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0} */
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 0, 4, 0);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 4, 8, 1);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 12, 16, 0);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 28, 8, 1);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_LIGHTS, 36, 12, 0);
	written[0] = LT2_AIR_IMAGE;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_LIGHTS);
	if (mark->mode[0] > 0.5f)
	{
		written[2] = LT2_AIR_SUN_NOW;
		written[3] = LT2_AIR_HIST_NOW;
	}
	if (!xgpu_vulkan_lt2_dispatch(frame, LT2_AIR_MARK_KERNEL, groups, mark, sizeof(*mark), written,
		mark->mode[0] > 0.5f ? 4 : 2))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		lt2d.air_dlss_valid = 0;
		return;
	}
	if (split)
	{
		written[0] = LT2_AIR_IMAGE;
		written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_LIGHTS);
		written[2] = LT2_AIR_SUN_NOW;
		written[3] = LT2_AIR_HIST_NOW;
		if (!xgpu_vulkan_lt2_dispatch_indirect(frame, carry_kernel, LT2_BUFFER_OWN_LIGHTS, 0, own, sizeof(*own),
			written, wcount + 1))
		{
			xgpu_vulkan_lt_grid_set(NULL);
			lt2d.air_dlss_valid = 0;
			return;
		}
	}
	written[0] = LT2_AIR_IMAGE;
	written[1] = LT2_AIR_SUN_NOW;
	written[2] = LT2_AIR_HIST_NOW;
	if (!xgpu_vulkan_lt2_dispatch_indirect(frame, air_kernel, LT2_BUFFER_OWN_LIGHTS, split ? 24u : 0u, own,
		sizeof(*own), written, wcount))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		lt2d.air_dlss_valid = 0;
		return;
	}
	lt2d_air_finish_state(frame, own, parity, slot);
}

/* the light in the air: its cells read marked (lt/lt2_lights_air_mark.comp)
and lit (lt/lt2_lights_air.comp), bound for the draws as the light grid;
none bound where it is not made */
void xgpu_vulkan_lt2_lights_air_prebind(struct xgpu_vulkan_lt2_frame *frame)
{
	int slot = lt2d_air_async_enabled() ? (int)((lt2d.air_frames + 1u) & 1u) : 0;

	if (!frame || !lt2d.air_on || !xgpu_vulkan_lt2_bake_lattice())
		return;
	if (lt2d.air_idle)
	{
		if (lt2d.air_prebound)
		{
			lt2d.air_prebound = 0;
			lt2d.air_gen++;
		}
		return;
	}
	if (lt2d.air[slot])
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air[slot]);
		lt2d.air_prebound = 1;
	}
	if (lt2d.air_sun[0] && lt2d.air_sun[1])
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[0]);
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[1]);
	}
	if (lt2d.air_temporal && lt2d.air_hist[0] && lt2d.air_hist[1])
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_HIST_NOW, lt2d.air_hist[0]);
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_HIST_BEFORE, lt2d.air_hist[1]);
	}
}

void xgpu_vulkan_lt2_lights_air(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_air_mark_own mark;
	struct lt2_air_own own;
	struct xgpu_vulkan_capabilities caps;
	uint32_t groups[3];
	char carry_kernel[64], air_kernel[64];
	int wcount, parity = 0, slot = 0;

	lt2d.air_stamp = 0;
	lt2d.air_reprojected = 0;
	/* Wave 75D: On converged stationary frames with zero dynamic volume lights and
	 * unchanged sun/sky/camera, reuse the exact prior air grid directly (up to 7 of 8
	 * frames) without dispatching air_mark + air_carry + air (~88 MB/fr saved). */
	if (lt2d_air_can_skip_still(frame))
	{
		int p = lt2d.air_dlss_parity & 1;
		int s = lt2d.air_dlss_slot & 1;

		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air[s]);
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[p]);
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[p ^ 1]);
		lt2d.air_stamp = lt2d.air_dlss_stamp;
		lt2d.air_reprojected = 0;
		lt2d.air_still_skip++;
		xgpu_vulkan_lt_grid_set(lt2d.air[s]);
		return;
	}
	/* On integrated / mobile GPUs (!caps.pt_recommended), alternate inline volumetric
	 * air updates every 2nd frame under smooth camera motion, reusing the prior frame's
	 * air grid via lt2_volume_grid.comp's exact 1-frame temporal reprojection path. */
	xgpu_vulkan_capabilities(&caps);
	if (!caps.pt_recommended && !lt2d.air_half_reused && lt2d.air_dlss_valid && lt2d.air_on &&
		lt2d.made && lt2_lights.rows && lt2d.lights && lt2d.grid &&
		xgpu_vulkan_lt2_bake_lattice() && !xgpu_vulkan_lt2_bake_holding() &&
		frame && frame->pass && !frame->cut && frame->pass->history[0] > 0.0f &&
		pt_camera_unjittered_equal(lt2d.air_dlss_camera, frame->pass->previous) &&
		memcmp(lt2d.air_dlss_corners, frame->pass->previous_corners, sizeof(lt2d.air_dlss_corners)) == 0 &&
		lt2d_air_camera_smooth() &&
		lt2d_air_pan_factor() < 0.25f)
	{
		int p = lt2d.air_dlss_parity & 1;
		int s = lt2d.air_dlss_slot & 1;

		if (lt2d.air[s] && lt2d.air_sun[0] && lt2d.air_sun[1])
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air[s]);
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[p]);
			xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[p ^ 1]);
			lt2d.air_stamp = lt2d.air_dlss_stamp;
			lt2d.air_reprojected = 1;
			lt2d.air_half_reused = 1;
			xgpu_vulkan_lt_grid_set(lt2d.air[s]);
			return;
		}
	}
	lt2d.air_half_reused = 0;
	if (!lt2d_air_prepare(frame, &mark, &own, groups, &wcount, &parity, &slot, carry_kernel, air_kernel))
		return;
	lt2d_air_dispatch_inline(frame, &mark, &own, groups, wcount, parity, slot, carry_kernel, air_kernel);
}

/* Reuse the prior frame's async-computed air grid (reprojected 1 frame in lt2_volume_grid.comp)
 * when async compute is active and camera motion is smooth. Returns 1 if reused (caller skips
 * inline air and queues this frame's air for DLSS-RR async compute), 0 to run inline. */
int xgpu_vulkan_lt2_lights_air_use_async(struct xgpu_vulkan_lt2_frame *frame)
{
	int p, slot, cam_exact;

	lt2d.air_reprojected = 0;
	if (!lt2d_air_async_enabled() || !lt2d.air_dlss_valid || !lt2d.air_on ||
		!lt2d.made || !lt2_lights.rows || !lt2d.lights || !lt2d.grid ||
		!xgpu_vulkan_lt2_bake_lattice() || xgpu_vulkan_lt2_bake_holding() ||
		!frame || !frame->pass || frame->cut || !(frame->pass->history[0] > 0.0f))
		return 0;
	p = lt2d.air_dlss_parity & 1;
	slot = lt2d.air_dlss_slot & 1;
	if (!lt2d.air[slot] || !lt2d.air_sun[0] || !lt2d.air_sun[1])
		return 0;
	if (!pt_camera_unjittered_equal(lt2d.air_dlss_camera, frame->pass->previous) ||
		memcmp(lt2d.air_dlss_corners, frame->pass->previous_corners, sizeof(lt2d.air_dlss_corners)) != 0)
		return 0;
	if (!lt2d_air_camera_smooth())
		return 0;
	cam_exact =
		pt_camera_unjittered_equal(lt2d.air_dlss_camera, frame->pass->camera) &&
		memcmp(lt2d.air_dlss_corners, frame->pass->corners, sizeof(lt2d.air_dlss_corners)) == 0;
	xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air[slot]);
	if (cam_exact)
	{
		/* Stationary camera: air_sun[p] already matches this frame's froxel coordinates --
		 * bind directly to LT2_AIR_SUN_NOW with reprojected = 0 to skip the 7.4 MB/fr
		 * VOLUME_AIR_SUN copy in lt2_volume_grid.comp (and allow exact grid reuse). */
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[p]);
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[p ^ 1]);
		lt2d.air_reprojected = 0;
	}
	else
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_BEFORE, lt2d.air_sun[p]);
		xgpu_vulkan_lt2_set_image(frame, LT2_AIR_SUN_NOW, lt2d.air_sun[p ^ 1]);
		lt2d.air_reprojected = 1;
	}
	lt2d.air_stamp = lt2d.air_dlss_stamp;
	xgpu_vulkan_lt_grid_set(lt2d.air[slot]);
	return 1;
}

/* Prepare this frame's volumetric air pass on a private snapshot of frame so it can be
 * kicked onto vk.async_queue right before DLSS Ray Reconstruction (overlapping RT Cores
 * with Tensor Cores instead of Wavefront PT). */
int xgpu_vulkan_lt2_lights_air_queue_dlss(struct xgpu_vulkan_lt2_frame *frame)
{
	int wcount = 0, parity = 0, slot = 0;

	lt2d.air_dlss_pending = 0;
	if (!lt2d_air_async_enabled() || !frame || !frame->pass)
		return 0;
	/* Wave 75D: Decline async air dispatch on converged still frames (up to 7 of 8 frames)
	 * when camera, sun, and sky are unchanged and zero volume dynamic lights are active.
	 * pt_async_graph strips air-only slots while keeping sharc/regir/precursors intact. */
	if (lt2d_air_can_skip_still(frame))
	{
		lt2d.air_still_skip++;
		return 0;
	}
	if (!lt2d_air_prepare(frame, &lt2d.air_dlss_mark, &lt2d.air_dlss_own, lt2d.air_dlss_groups,
		&wcount, &parity, &slot, lt2d.air_dlss_carry_kernel, lt2d.air_dlss_air_kernel))
		return 0;
	lt2d.air_dlss_pending = 1;
	lt2d.air_dlss_pending_parity = parity;
	lt2d.air_dlss_pending_slot = slot;
	lt2d.air_dlss_pending_stamp = (lt2d.air_pending_have_sun && lt2d.air_dlss_own.air[0]) ?
		lt2d.air_dlss_own.air[0] % 1024u + 1u : 0u;
	lt2d.air_dlss_pending_still = !frame->cut &&
		lt2d.air_pending_emitters_gen == lt2d.air_last_emitters_gen &&
		frame->pass->history[0] > 0.0f &&
		pt_camera_unjittered_equal(frame->pass->camera, frame->pass->previous) &&
		memcmp(frame->pass->corners, frame->pass->previous_corners, sizeof(frame->pass->corners)) == 0;
	memcpy(lt2d.air_dlss_pending_camera, frame->pass->camera, sizeof(lt2d.air_dlss_pending_camera));
	memcpy(lt2d.air_dlss_pending_corners, frame->pass->corners, sizeof(lt2d.air_dlss_pending_corners));
	return 1;
}

void xgpu_vulkan_lt2_lights_air_kick_dlss(struct xgpu_vulkan_lt2_frame *kept_frame)
{
	uint64_t async_serial;

	if (!lt2d.air_dlss_pending)
		return;
	lt2d.air_dlss_pending = 0;
	if (!kept_frame || !lt2d_air_async_enabled())
	{
		lt2d.air_dlss_valid = 0;
		lt2d.air_still_converge = 0;
		lt2d.air_still_skip = 0;
		lt2d.air_gen++;
		return;
	}
	async_serial = xgpu_vulkan_lt2_dispatch_air_async(kept_frame, LT2_AIR_MARK_KERNEL,
		lt2d.air_dlss_carry_kernel[0] ? lt2d.air_dlss_carry_kernel : NULL, lt2d.air_dlss_air_kernel,
		LT2_BUFFER_OWN_LIGHTS, lt2d.air_dlss_groups, &lt2d.air_dlss_mark, sizeof(lt2d.air_dlss_mark),
		&lt2d.air_dlss_own, sizeof(lt2d.air_dlss_own));
	if (async_serial)
	{
		lt2d.air_dlss_valid = 1;
		lt2d.air_dlss_parity = lt2d.air_dlss_pending_parity;
		lt2d.air_dlss_slot = lt2d.air_dlss_pending_slot;
		lt2d.air_dlss_stamp = lt2d.air_dlss_pending_stamp;
		lt2d.air_gen++;
		lt2d.air_last_have_sun = lt2d.air_pending_have_sun;
		lt2d.air_last_suns = lt2d.air_pending_suns;
		lt2d.air_last_emitters_gen = lt2d.air_pending_emitters_gen;
		memcpy(lt2d.air_last_sky, lt2d.air_pending_sky, sizeof(lt2d.air_last_sky));
		memcpy(lt2d.air_last_sun0, lt2d.air_pending_sun0, sizeof(lt2d.air_last_sun0));
		if (lt2d.air_dlss_pending_still)
		{
			if (lt2d.air_still_converge < 64)
				lt2d.air_still_converge++;
		}
		else
			lt2d.air_still_converge = 0;
		lt2d.air_still_skip = 0;
		memcpy(lt2d.air_dlss_camera, lt2d.air_dlss_pending_camera, sizeof(lt2d.air_dlss_camera));
		memcpy(lt2d.air_dlss_corners, lt2d.air_dlss_pending_corners, sizeof(lt2d.air_dlss_corners));
		if (!lt2d.air_said)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air (%dx%dx%d cells, those before the surfaces) "
				"lights the transparents", XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT, XGPU_LT_GRID_DEPTH);
		lt2d.air_said = 1;
	}
	else
	{
		lt2d.air_dlss_valid = 0;
		lt2d.air_still_converge = 0;
		lt2d.air_still_skip = 0;
		lt2d.air_gen++;
	}
}

void xgpu_vulkan_lt2_lights_air_cancel_dlss(void)
{
	if (!lt2d.air_dlss_pending)
		return;
	lt2d.air_dlss_pending = 0;
	lt2d.air_dlss_valid = 0;
	lt2d.air_still_converge = 0;
	lt2d.air_still_skip = 0;
	lt2d.air_gen++;
	if (lt2d.air_frames > 1u)
		lt2d.air_frames--;
}

int xgpu_vulkan_lt2_lights_air_reprojected(void)
{
	return lt2d.air_reprojected;
}

uint32_t xgpu_vulkan_lt2_lights_air_stamp(void)
{
	return lt2d.air_stamp;
}

int xgpu_vulkan_lt2_lights_sun_count(void)
{
	return lt2_lights.suns;
}

int xgpu_vulkan_lt2_lights_changing_count(void)
{
	return lt2_lights.changing;
}

static void lt2_cross3(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float lt2_dot3(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Conservative camera-frustum cull over active changing lights for Primary DI specialization:
 * returns 0 only when NO active changing light's bounding sphere overlaps the primary camera
 * frustum (allowing di_shade_unified_decoupled / di_vis to compile without changing-light
 * VGPR pressure while secondary bounce shaders still use full xgpu_vulkan_lt2_lights_changing_count()). */
int xgpu_vulkan_lt2_lights_changing_visible_count(const float camera[4][4])
{
	float eye[3], fwd[3], planes[5][3];
	int plane_n = 0;
	int slot;

	if (lt2_lights.changing <= 0)
		return 0;
	if (!lt2_lights.rows || !camera)
		return lt2_lights.changing;
	{
		float c00[3], c10[3], c01[3], c11[3];
		float raw[5][3];
		float f_len;
		int k;

		eye[0] = camera[0][0];
		eye[1] = camera[0][1];
		eye[2] = camera[0][2];
		f_len = sqrtf(lt2_dot3(camera[1], camera[1]));
		if (!(f_len > 1.0e-6f))
			return lt2_lights.changing;
		fwd[0] = camera[1][0] / f_len;
		fwd[1] = camera[1][1] / f_len;
		fwd[2] = camera[1][2] / f_len;
		for (k = 0; k < 3; k++)
		{
			c00[k] = camera[1][k] - camera[2][k] - camera[3][k];
			c10[k] = camera[1][k] + camera[2][k] - camera[3][k];
			c01[k] = camera[1][k] - camera[2][k] + camera[3][k];
			c11[k] = camera[1][k] + camera[2][k] + camera[3][k];
		}
		lt2_cross3(c00, c01, raw[0]);
		lt2_cross3(c11, c10, raw[1]);
		lt2_cross3(c10, c00, raw[2]);
		lt2_cross3(c01, c11, raw[3]);
		raw[4][0] = fwd[0];
		raw[4][1] = fwd[1];
		raw[4][2] = fwd[2];
		for (k = 0; k < 5; k++)
		{
			float len = sqrtf(lt2_dot3(raw[k], raw[k]));
			float sgn;

			if (!(len > 1.0e-6f))
				return lt2_lights.changing;
			sgn = lt2_dot3(raw[k], fwd) < 0.0f ? -1.0f : 1.0f;
			planes[plane_n][0] = (raw[k][0] / len) * sgn;
			planes[plane_n][1] = (raw[k][1] / len) * sgn;
			planes[plane_n][2] = (raw[k][2] / len) * sgn;
			plane_n++;
		}
	}
	for (slot = 0; slot < lt2_lights.top; slot++)
	{
		const struct lt2_lights_slot *s = &lt2_lights.slots[slot];
		const float (*t)[4];
		float reach, d[3];
		int shape, k, vis = 1;
		uint32_t flags;

		if (!s->used)
			continue;
		t = (const float (*)[4])lt2_lights.rows[lt2_lights.changing_row + slot];
		shape = (int)t[2][3];
		memcpy(&flags, &t[4][3], sizeof(flags));
		if (shape == LT2_SHAPE_SUN ||
			(flags & (LT2_LIGHT_FLASHLIGHT | LT2_LIGHT_FIRST_PERSON)) != 0u)
			return 1;
		reach = t[0][3] > 0.0f ? t[0][3] : LT2_RANGE_MOST;
		if (reach > LT2_RANGE_MOST)
			reach = LT2_RANGE_MOST;
		reach += 1.0f;
		d[0] = t[0][0] - eye[0];
		d[1] = t[0][1] - eye[1];
		d[2] = t[0][2] - eye[2];
		for (k = 0; k < plane_n; k++)
		{
			if (lt2_dot3(d, planes[k]) < -reach)
			{
				vis = 0;
				break;
			}
		}
		if (vis)
			return 1;
	}
	return 0;
}

void xgpu_vulkan_lt2_lights_air_mark_used(void)
{
	lt2d.air_transp_countdown = 30;
}

int xgpu_vulkan_lt2_lights_air_needed(const struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_capabilities caps;
	float fog[4][4];
	float screen[4];
	int has_fog = 0;
	int weather_on = xgpu_vulkan_lt2_weather_kind() != 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
		!lt2d_enclosed_indoor();
	int transp = lt2d.air_transp_countdown > 0;

	if (lt2d.air_transp_countdown > 0)
		lt2d.air_transp_countdown--;
	if (frame && frame->pass)
	{
		int fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);

		xgpu_vulkan_lt_fog_screen_now(screen);
		has_fog = fogged || (screen[2] > 0.0f) || (screen[1] > screen[0]);
	}
	xgpu_vulkan_capabilities(&caps);
	if (has_fog || weather_on || (transp && caps.pt_recommended))
		return 1;
	if (!lt2d.air_idle)
		lt2d.air_gen++;
	lt2d.air_idle = 1;
	lt2d.air_stamp = 0;
	lt2d.air_reprojected = 0;
	lt2d.air_dlss_valid = 0;
	lt2d.air_still_converge = 0;
	lt2d.air_still_skip = 0;
	xgpu_vulkan_lt_grid_set(NULL);
	return 0;
}

static void lt2d_upload_cpu_grid_and_lists(void)
{
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	struct lt2_lights_words runs[LT2_LIST_RUNS_MOST];
	int count, index;

	count = lt2_lights_list_regions(&lt2_lights, runs, LT2_LIST_RUNS_MOST);
	if (lt2_lights.lists_grown)
	{
		lt2_lights.lists_grown = 0;
		if (lt2_lights.lists_top && lt2d.lists)
			xgpu_vulkan_buffer_write(lt2d.lists, 0, lt2_lights.lists, lt2_lights.lists_top * 4u, 0);
	}
	else if (count > 0 && lt2d.lists)
	{
		struct xgpu_vulkan_buffer_region list_regions[LT2_LIST_RUNS_MOST];

		for (index = 0; index < count; index++)
		{
			list_regions[index].offset = runs[index].first * 4u;
			list_regions[index].bytes = lt2_lights.lists + runs[index].first;
			list_regions[index].size = runs[index].count * 4u;
		}
		(void)xgpu_vulkan_buffer_write_ordered_batch(lt2d.lists, list_regions, (uint32_t)count);
	}
	count = lt2_lights_regions(&lt2_lights, regions, LT2_REGIONS_MOST);
	for (index = 0; index < count; index++)
	{
		const struct lt2_lights_region *region = &regions[index];

		xgpu_vulkan_image_upload(lt2d.grid, 0, 0, region->x, region->y, 0, region->width, region->height, 1,
			lt2_lights.grid[region->y][region->x], LT2_GRID_WIDTH * 16, LT2_GRID_WIDTH * 16 * region->height);
	}
}

/* Pack and upload lt2d.gpu_grid_meta for lt/lt2_lights_grid.comp.
Returns: 1 if a dispatch is needed (filling out_groups/out_origin_count/out_flags_cap/out_cover),
0 if zero bricks need work, or -1 if compute grid allocation/upload failed. */
static int lt2d_gpu_grid_prepare(struct xgpu_vulkan_lt2_frame *frame, uint32_t out_groups[3],
	int32_t out_origin_count[4], uint32_t out_flags_cap[4], struct lt2_brick_map *out_cover, int *out_sparse)
{
	/* One upload for the compact descriptors and optional brick indices. */
	static struct lt2_gpu_light_meta packed[LT2_GPU_GRID_MAX_LIGHTS];
	static uint32_t work[LT2_BRICKS];
	struct xgpu_vulkan_buffer_region uploads[2];
	struct lt2_brick_map cover = { 0 };
	uint32_t brick_count;
	int slot, active_count = 0;
	int sparse = lt2_lights.path_traced;

	if (!lt2d.gpu_grid_meta)
	{
		int async_buf = xgpu_vulkan_async_compute_available();

		if (async_buf)
			xgpu_vulkan_buffer_async_hint(1);
		lt2d.gpu_grid_meta = xgpu_vulkan_buffer_create_dynamic(sizeof(packed) + sizeof(work),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
		if (async_buf)
			xgpu_vulkan_buffer_async_hint(0);
	}
	if (!lt2d.gpu_grid_meta || !lt2d.lists || lt2d.lists_words < LT2_GPU_GRID_LISTS_WORDS)
		return -1;

	memcpy(cover.origin, lt2_lights.origin, sizeof(cover.origin));
	for (slot = 0; slot < lt2_lights.top && active_count < LT2_GPU_GRID_MAX_LIGHTS; slot++)
	{
		const struct lt2_lights_slot *s = &lt2_lights.slots[slot];
		const float (*t)[4];
		struct lt2_gpu_light_meta *m;
		float range, reach, floor2, aux = 0.0f;
		int shape, has_gel, is_flashlight;
		uint32_t flags, prop_kind;

		if (!s->used || !s->boxed)
			continue;
		t = (const float (*)[4])lt2_lights.rows[lt2_lights.changing_row + slot];
		shape = (int)t[2][3];
		range = t[0][3];
		{
			float pad = t[3][0] > 0.0f ? t[3][0] : 0.0f;

			if (shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE)
				pad += t[3][2] > 0.0f ? t[3][2] : 0.0f;
			reach = (range > 0.0f && range <= LT2_RANGE_MOST ? range : LT2_RANGE_MOST) + pad;
		}
		memcpy(&flags, &t[4][3], sizeof(flags));
		if (shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE)
			floor2 = lt2_grid_floor2(shape, t[3][0], flags);
		else
		{
			floor2 = t[3][0] * t[3][0];
			if (floor2 < 0.01f)
				floor2 = 0.01f;
		}
		has_gel = shape != LT2_SHAPE_LINE && shape != LT2_SHAPE_RECTANGLE && shape != LT2_SHAPE_CAPSULE &&
			t[3][2] > 0.0f && t[3][1] != 0.0f;
		is_flashlight = (flags & LT2_LIGHT_FLASHLIGHT) != 0u;
		if ((flags & LT2_LIGHT_STILL_COPY) || shape == LT2_SHAPE_SUN)
			prop_kind = 1u;
		else if (is_flashlight)
			prop_kind = (flags & LT2_LIGHT_FIRST_PERSON) ? 3u : 2u;
		else
			prop_kind = 0u;

		if (shape == LT2_SHAPE_LINE || shape == LT2_SHAPE_RECTANGLE || shape == LT2_SHAPE_CAPSULE)
			aux = t[3][2] > 0.0f ? t[3][2] : 0.0f;
		else if (has_gel)
			aux = 1.0f / sqrtf(1.0f + 2.0f * t[3][2] * t[3][2]);
		else if (shape == LT2_SHAPE_SPOT)
			aux = t[1][3] > 0.0f ? t[1][3] : 0.0f;

		m = &packed[active_count++];
		m->pos[0] = t[0][0];
		m->pos[1] = t[0][1];
		m->pos[2] = t[0][2];
		m->reach = reach;
		m->axis[0] = t[2][0];
		m->axis[1] = t[2][1];
		m->axis[2] = t[2][2];
		{
			int is_air_eligible = !(flags & LT2_LIGHT_NO_VOLUME) &&
				!(shape == LT2_SHAPE_SPOT && t[3][1] != 0.0f && !(flags & LT2_LIGHT_FIRST_PERSON)) &&
				(t[1][0] > 0.0f || t[1][1] > 0.0f || t[1][2] > 0.0f);

			m->meta = ((uint32_t)slot & 0x3ffu) | (((uint32_t)shape & 7u) << 10) |
				((prop_kind & 3u) << 13) | ((uint32_t)(has_gel != 0) << 15) |
				((uint32_t)(is_flashlight != 0) << 16) | ((uint32_t)(is_air_eligible != 0) << 17);
		}
		m->lum = lt2_grid_luminance(t[1], flags);
		m->floor2 = floor2;
		m->inv_range2 = range > 0.0f ? 1.0f / (range * range) : 0.0f;
		m->rad = t[3][0];
		m->aux = aux;
		m->box_x = lt2d_pack_i16_pair(s->box[0][0], s->box[1][0]);
		m->box_y = lt2d_pack_i16_pair(s->box[0][1], s->box[1][1]);
		m->box_z = lt2d_pack_i16_pair(s->box[0][2], s->box[1][2]);
		if (sparse)
			lt2_brick_cover(&cover, s->box);
	}

	brick_count = sparse ? lt2_brick_work(&cover,
		lt2d.gpu_grid_valid && lt2d.bricks_valid ? &lt2d.bricks : NULL, work) : LT2_BRICKS;
	if (!brick_count)
		return 0;
	uploads[0].offset = 0;
	uploads[0].bytes = packed;
	uploads[0].size = (uint32_t)active_count * (uint32_t)sizeof(packed[0]);
	uploads[1].offset = uploads[0].size;
	uploads[1].bytes = work;
	uploads[1].size = brick_count < LT2_BRICKS ? brick_count * 4u : 0u;
	if (!xgpu_vulkan_lt2_buffer_write(frame, lt2d.gpu_grid_meta, uploads[0].offset, uploads[0].bytes, uploads[0].size) ||
		(uploads[1].size && !xgpu_vulkan_lt2_buffer_write(frame, lt2d.gpu_grid_meta, uploads[1].offset, uploads[1].bytes, uploads[1].size)))
		return -1;

	out_origin_count[0] = lt2_lights.origin[0];
	out_origin_count[1] = lt2_lights.origin[1];
	out_origin_count[2] = lt2_lights.origin[2];
	out_origin_count[3] = active_count;
	out_flags_cap[0] = (uint32_t)(lt2_lights.path_traced != 0);
	out_flags_cap[1] = lt2d.lists_words;
	out_flags_cap[2] = (uint32_t)(lt2d.light_cdf_on != 0);
	out_flags_cap[3] = brick_count < LT2_BRICKS;
	out_groups[0] = out_flags_cap[3] ? brick_count : LT2_GRID_X / 4u;
	out_groups[1] = out_flags_cap[3] ? 1u : LT2_GRID_Y / 4u;
	out_groups[2] = out_flags_cap[3] ? 1u : LT2_GRID_Z / 4u;
	*out_cover = cover;
	*out_sparse = sparse;
	return 1;
}

/* Dispatch lt/lt2_lights_grid.comp to compute the 128x128x64 changing-light grid on the GPU.
Returns 1 on success, 0 if compute dispatch failed (caller falls back to CPU). */
static int lt2d_gpu_grid_dispatch(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_brick_map cover = { 0 };
	struct
	{
		int32_t origin_count[4];
		uint32_t flags_cap[4];
	} own;
	uint32_t groups[3];
	int written[2], sparse = 0, prep, ok;

	prep = lt2d_gpu_grid_prepare(frame, groups, own.origin_count, own.flags_cap, &cover, &sparse);
	if (prep < 0)
		return 0;
	if (prep == 0)
		return 1;
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_LIGHTS, lt2d.gpu_grid_meta);
	xgpu_vulkan_lt2_fill(frame, LT2_LISTS_SLOT, 0, 4, 1u);
	written[0] = LT2_IMAGE_OWN_LIGHTS;
	written[1] = LT2_WRITES_BUFFER(LT2_LISTS_SLOT);
	ok = xgpu_vulkan_lt2_dispatch(frame, LT2_GPU_GRID_KERNEL, groups, &own, sizeof(own), written, 2);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_LIGHTS, NULL);
	lt2d.bricks_valid = ok && sparse;
	if (lt2d.bricks_valid)
		lt2d.bricks = cover;
	return ok;
}

static void lt2d_upload_emitters(void)
{
	int count = lt2_lights.light_rows[1], first = 0, end = count;
	int keep = lt2_lights.path_traced && lt2d_grow((void **)&lt2d.resident, &lt2d.resident_capacity,
		count, sizeof(lt2_emitter_row), LT2_LIGHTS_STILL_FIRST);
	uint64_t before;

	if (!keep)
		lt2d.resident_count = 0;
	else
		lt2_emitter_span(lt2_lights.rows, count, lt2d.resident, lt2d.resident_count, &first, &end);
	if (first == end)
		return;
	before = xgpu_vulkan_image_content(lt2d.lights);
	xgpu_vulkan_image_upload(lt2d.lights, 0, 0, 0, (uint32_t)first, 0, LT2_LIGHT_TEXELS,
		(uint32_t)(end - first), 1, lt2_lights.rows[first], sizeof(lt2_emitter_row), 0);
	if (keep && before != xgpu_vulkan_image_content(lt2d.lights))
	{
		memcpy(lt2d.resident[first], lt2_lights.rows[first], (size_t)(end - first) * sizeof(lt2_emitter_row));
		lt2d.resident_count = count;
	}
}

static void lt2d_lights_draw_core(struct xgpu_vulkan_lt2_frame *frame, int run_air)
{
	int index, async_lights;
	uint32_t want_lists_words;

	if (!lt2d.made || !lt2_lights.rows)
		return;
	if (lt2d.prepass_done_valid && !frame->cut &&
		lt2d.prepass_done_frame == xgpu_vulkan_frame_number() &&
		lt2d.prepass_done_window == xgpu_vulkan_lt_lights_window() &&
		lt2d.lights && lt2d.grid && lt2d.lists)
	{
		lt2d.prepass_done_valid = 0;
		frame->lights = lt2d.lights;
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_LIGHTS, lt2d.lights);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_LIGHTS, lt2d.grid);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_LISTS_SLOT, lt2d.lists);
		frame->beam_first = lt2d.prepass_beam_first;
		frame->beam_end = lt2d.prepass_beam_end;
		if (run_air && !xgpu_vulkan_lt2_bake_holding())
			xgpu_vulkan_lt2_lights_air(frame);
		return;
	}
	lt2d.prepass_done_valid = 0;
	async_lights = lt2d_air_async_enabled();
	/* (the rows' image as tall as the rows' room: made again, larger, as the
	frame's lights outgrow it) */
	if (lt2d.lights && xgpu_vulkan_image_description(lt2d.lights)->height < (uint32_t)lt2_lights.rows_capacity)
	{
		xgpu_vulkan_lt2_image_free(lt2d.lights);
		lt2d.lights = NULL;
	}
	if (!lt2d.lights)
	{
		lt2d.resident_count = 0;
		if (async_lights)
			xgpu_vulkan_image_async_hint(1);
		lt2d.lights = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32F, LT2_LIGHT_TEXELS, (uint32_t)lt2_lights.rows_capacity, 0u);
		if (async_lights)
			xgpu_vulkan_image_async_hint(0);
	}
	if (!lt2d.grid)
	{
		if (async_lights)
			xgpu_vulkan_image_async_hint(1);
		lt2d.grid = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_GRID_WIDTH, LT2_GRID_HEIGHT,
			XGPU_VULKAN_USAGE_COMPUTE);
		if (async_lights)
			xgpu_vulkan_image_async_hint(0);
		/* (a new image: all of it, its texels' first) */
		lt2_lights.all_dirty = 1;
		lt2d.gpu_grid_valid = 0;
	}
	/* (the lists' buffer as large as the lists' room: pre-allocated to 16 MiB
	when GPU grid is active, else grown to CPU lists_capacity) */
	want_lists_words = lt2d.gpu_grid_frame ? LT2_GPU_GRID_LISTS_WORDS : lt2_lights.lists_capacity;
	if (lt2d.lists && lt2d.lists_words < want_lists_words)
	{
		xgpu_vulkan_lt2_buffer_free(lt2d.lists);
		lt2d.lists = NULL;
		lt2d.lists_words = 0u;
	}
	if (!lt2d.lists && want_lists_words)
	{
		if (async_lights)
			xgpu_vulkan_buffer_async_hint(1);
		lt2d.lists = xgpu_vulkan_lt2_buffer(want_lists_words * 4u);
		if (async_lights)
			xgpu_vulkan_buffer_async_hint(0);
		lt2d.lists_words = lt2d.lists ? want_lists_words : 0u;
		if (lt2d.gpu_grid_frame)
			lt2d.gpu_grid_valid = 0;
		else
			lt2_lights.lists_grown = 1;
	}
	if (!lt2d.lights || !lt2d.grid || (want_lists_words && !lt2d.lists))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	lt2d_upload_emitters();

	frame->lights = lt2d.lights;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_LIGHTS, lt2d.lights);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_LIGHTS, lt2d.grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_LISTS_SLOT, lt2d.lists);

	if (lt2d.gpu_grid_frame)
	{
		struct lt2_lights_region regions[LT2_REGIONS_MOST];
		int count = lt2_lights_regions(&lt2_lights, regions, LT2_REGIONS_MOST);

		/* Only upload cookie/falloff rows (y >= LT2_COOKIE_ROW); GPU compute owns y < LT2_COOKIE_ROW. */
		for (index = 0; index < count; index++)
		{
			uint32_t y0 = regions[index].y;
			uint32_t y1 = y0 + regions[index].height;

			if (y1 <= (uint32_t)LT2_COOKIE_ROW)
				continue;
			if (y0 < (uint32_t)LT2_COOKIE_ROW)
				y0 = (uint32_t)LT2_COOKIE_ROW;
			xgpu_vulkan_image_upload(lt2d.grid, 0, 0, regions[index].x, y0, 0, regions[index].width, y1 - y0, 1,
				lt2_lights.grid[y0][regions[index].x], LT2_GRID_WIDTH * 16, LT2_GRID_WIDTH * 16 * (y1 - y0));
		}
		if (lt2d.grid_pending || lt2_lights.grid_dirty || !lt2d.gpu_grid_valid)
		{
			if (lt2d_gpu_grid_dispatch(frame))
			{
				lt2d.gpu_grid_valid = 1;
				lt2d.grid_pending = 0;
			}
			else
			{
				/* Compute grid unavailable (e.g. non-compute or pipeline missing): fall back to CPU cleanly. */
				lt2d.gpu_grid_on = 0;
				lt2d.gpu_grid_frame = 0;
				lt2d.gpu_grid_used_last = 0;
				lt2d.gpu_grid_valid = 0;
				lt2_lights_rebuild_cpu(&lt2_lights);
				if (lt2_lights.lists_capacity && (!lt2d.lists || lt2d.lists_words < lt2_lights.lists_capacity))
				{
					xgpu_vulkan_lt2_buffer_free(lt2d.lists);
					if (async_lights)
						xgpu_vulkan_buffer_async_hint(1);
					lt2d.lists = xgpu_vulkan_lt2_buffer(lt2_lights.lists_capacity * 4u);
					if (async_lights)
						xgpu_vulkan_buffer_async_hint(0);
					lt2d.lists_words = lt2d.lists ? lt2_lights.lists_capacity : 0u;
					xgpu_vulkan_lt2_set_buffer(frame, LT2_LISTS_SLOT, lt2d.lists);
				}
				lt2d_upload_cpu_grid_and_lists();
			}
		}
	}
	else
	{
		lt2d_upload_cpu_grid_and_lists();
	}
	/* Keep the pixel pass off clear views with no projected beam. The local
	flashlight lights the fog through the air grid from its gel projector. */
	for (index = 0; index < lt2_lights.top; index++)
	{
		int row = lt2_lights.changing_row + index;
		const float (*light)[4] = lt2_lights.rows[row];
		uint32_t flags;

		if (light[2][3] != LT2_SHAPE_SPOT || light[3][1] == 0.0f ||
			!(light[1][0] > 0.0f || light[1][1] > 0.0f || light[1][2] > 0.0f))
			continue;
		memcpy(&flags, &light[4][3], sizeof(flags));
		if (flags & (LT2_LIGHT_FIRST_PERSON | LT2_LIGHT_NO_VOLUME))
			continue;
		if (!frame->beam_end)
			frame->beam_first = row;
		frame->beam_end = row + 1;
	}
	lt2d_glows(frame);
	/* (no air while the loading screen holds for the bake: no picture reads it) */
	if (run_air && !xgpu_vulkan_lt2_bake_holding())
		xgpu_vulkan_lt2_lights_air(frame);
}

void xgpu_vulkan_lt2_lights_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	lt2d_lights_draw_core(frame, 1);
}

void xgpu_vulkan_lt2_lights_draw_deferred(struct xgpu_vulkan_lt2_frame *frame)
{
	lt2d_lights_draw_core(frame, 0);
}

int xgpu_vulkan_lt2_lights_prepass_prepare(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_lt2_lights_prepass_job *out)
{
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	struct lt2_brick_map cover = { 0 };
	struct lt2_glow_turn *turn = NULL;
	int count, index, sparse = 0, prep = 0, async_lights;
	int turn_idx = -1, glow_count = 0;
	uint32_t want_lists_words;

	if (!frame || !frame->common || !frame->pass || !out || !xgpu_vulkan_async_images_available())
		return 0;
	memset(out, 0, sizeof(*out));
	out->glow_turn_index = -1;
	lt2d.prepass_done_valid = 0;
	xgpu_vulkan_lt2_lights_begin(frame);
	if (!lt2d.made || !lt2_lights.rows || !lt2d.gpu_grid_frame)
		return 0;
	async_lights = lt2d_air_async_enabled();
	if (lt2d.lights && xgpu_vulkan_image_description(lt2d.lights)->height < (uint32_t)lt2_lights.rows_capacity)
	{
		xgpu_vulkan_lt2_image_free(lt2d.lights);
		lt2d.lights = NULL;
	}
	if (!lt2d.lights)
	{
		lt2d.resident_count = 0;
		if (async_lights)
			xgpu_vulkan_image_async_hint(1);
		lt2d.lights = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32F, LT2_LIGHT_TEXELS, (uint32_t)lt2_lights.rows_capacity, 0u);
		if (async_lights)
			xgpu_vulkan_image_async_hint(0);
	}
	if (!lt2d.grid)
	{
		if (async_lights)
			xgpu_vulkan_image_async_hint(1);
		lt2d.grid = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_GRID_WIDTH, LT2_GRID_HEIGHT,
			XGPU_VULKAN_USAGE_COMPUTE);
		if (async_lights)
			xgpu_vulkan_image_async_hint(0);
		lt2_lights.all_dirty = 1;
		lt2d.gpu_grid_valid = 0;
	}
	want_lists_words = LT2_GPU_GRID_LISTS_WORDS;
	if (lt2d.lists && lt2d.lists_words < want_lists_words)
	{
		xgpu_vulkan_lt2_buffer_free(lt2d.lists);
		lt2d.lists = NULL;
		lt2d.lists_words = 0u;
	}
	if (!lt2d.lists)
	{
		if (async_lights)
			xgpu_vulkan_buffer_async_hint(1);
		lt2d.lists = xgpu_vulkan_lt2_buffer(want_lists_words * 4u);
		if (async_lights)
			xgpu_vulkan_buffer_async_hint(0);
		lt2d.lists_words = lt2d.lists ? want_lists_words : 0u;
		lt2d.gpu_grid_valid = 0;
	}
	if (!lt2d.lights || !lt2d.grid || !lt2d.lists)
		return 0;
	lt2d_upload_emitters();
	frame->lights = lt2d.lights;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_LIGHTS, lt2d.lights);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_LIGHTS, lt2d.grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_LISTS_SLOT, lt2d.lists);

	count = lt2_lights_regions(&lt2_lights, regions, LT2_REGIONS_MOST);
	for (index = 0; index < count; index++)
	{
		uint32_t y0 = regions[index].y;
		uint32_t y1 = y0 + regions[index].height;

		if (y1 <= (uint32_t)LT2_COOKIE_ROW)
			continue;
		if (y0 < (uint32_t)LT2_COOKIE_ROW)
			y0 = (uint32_t)LT2_COOKIE_ROW;
		xgpu_vulkan_image_upload(lt2d.grid, 0, 0, regions[index].x, y0, 0, regions[index].width, y1 - y0, 1,
			lt2_lights.grid[y0][regions[index].x], LT2_GRID_WIDTH * 16, LT2_GRID_WIDTH * 16 * (y1 - y0));
	}
	if (lt2d.grid_pending || lt2_lights.grid_dirty || !lt2d.gpu_grid_valid)
	{
		prep = lt2d_gpu_grid_prepare(frame, out->grid_groups, out->grid_origin_count, out->grid_flags_cap,
			&cover, &sparse);
		if (prep < 0)
			return 0;
		if (prep > 0)
		{
			out->has_grid = 1;
			out->grid_meta = lt2d.gpu_grid_meta;
			out->lists_buf = lt2d.lists;
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_LIGHTS, lt2d.gpu_grid_meta);
			lt2d.prepass_cover = cover;
			lt2d.prepass_has_cover = sparse;
		}
		else
		{
			lt2d.gpu_grid_valid = 1;
			lt2d.grid_pending = 0;
			lt2d.prepass_has_cover = 0;
		}
	}
	for (index = 0; index < lt2_lights.top; index++)
	{
		int row = lt2_lights.changing_row + index;
		const float (*light)[4] = lt2_lights.rows[row];
		uint32_t flags;

		if (light[2][3] != LT2_SHAPE_SPOT || light[3][1] == 0.0f ||
			!(light[1][0] > 0.0f || light[1][1] > 0.0f || light[1][2] > 0.0f))
			continue;
		memcpy(&flags, &light[4][3], sizeof(flags));
		if (flags & (LT2_LIGHT_FIRST_PERSON | LT2_LIGHT_NO_VOLUME))
			continue;
		if (!frame->beam_end)
			frame->beam_first = row;
		frame->beam_end = row + 1;
	}
	if (lt2d_glows_prepare(&turn, &turn_idx, &glow_count, out->glow_groups, out->glow_own))
	{
		out->has_glow = 1;
		out->glow_buf = turn->buffer;
		out->glow_turn_index = turn_idx;
		out->glow_count = glow_count;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_GLOW_SLOT, turn->buffer);
	}
	lt2d.prepass_done_valid = 1;
	lt2d.prepass_done_window = xgpu_vulkan_lt_lights_window();
	lt2d.prepass_done_frame = xgpu_vulkan_frame_number();
	memcpy(lt2d.prepass_lane, frame->common->lane[LT2_LANE_LIGHTS], sizeof(lt2d.prepass_lane));
	lt2d.prepass_beam_first = frame->beam_first;
	lt2d.prepass_beam_end = frame->beam_end;
	return 1;
}

void xgpu_vulkan_lt2_lights_prepass_finish(uint64_t async_serial,
	const struct xgpu_vulkan_lt2_lights_prepass_job *job)
{
	if (!job)
		return;
	if (async_serial)
	{
		if (job->has_grid)
		{
			lt2d.gpu_grid_valid = 1;
			lt2d.grid_pending = 0;
			lt2d.bricks_valid = lt2d.prepass_has_cover;
			if (lt2d.bricks_valid)
				lt2d.bricks = lt2d.prepass_cover;
		}
		if (job->has_glow && job->glow_turn_index >= 0 && job->glow_turn_index < LT2_GLOW_TURNS)
		{
			struct lt2_glow_turn *turn = &lt2d.glow_turns[job->glow_turn_index];

			turn->count = job->glow_count;
			turn->serial = xgpu_vulkan_serial();
			turn->async_serial = async_serial;
		}
		return;
	}
	/* Cancelled or async submit failed: drop prepass cache so lt2_draw() runs normally
	 * and release the reserved glow turn cleanly. */
	lt2d.prepass_done_valid = 0;
	if (job->has_glow && job->glow_turn_index >= 0 && job->glow_turn_index < LT2_GLOW_TURNS)
	{
		struct lt2_glow_turn *turn = &lt2d.glow_turns[job->glow_turn_index];

		turn->read = 1;
		turn->count = 0;
		turn->serial = 0;
		turn->async_serial = 0;
	}
}

int xgpu_vulkan_lt2_lights_still(const struct xgpu_vulkan_lt2_light **lights)
{
	*lights = lt2d.still_count ? lt2d.still : NULL;
	return lt2d.still_count;
}

int xgpu_vulkan_lt2_lights_changing_beams(struct xgpu_vulkan_lt2_volume_spot *out, int capacity)
{
	int index, count = 0;

	if (!lt2d.made || !lt2_lights.rows || !out || capacity <= 0)
		return 0;
	for (index = 0; index < lt2_lights.top && count < capacity; index++)
	{
		int row = lt2_lights.changing_row + index;
		const float (*light)[4] = lt2_lights.rows[row];
		uint32_t flags;
		struct xgpu_vulkan_lt2_volume_spot *b;

		if (light[2][3] != LT2_SHAPE_SPOT || light[3][1] == 0.0f ||
			!(light[1][0] > 0.0f || light[1][1] > 0.0f || light[1][2] > 0.0f))
			continue;
		memcpy(&flags, &light[4][3], sizeof(flags));
		if (flags & LT2_LIGHT_NO_VOLUME)
			continue;
		b = &out[count++];
		memset(b, 0, sizeof(*b));
		b->pos[0] = light[0][0];
		b->pos[1] = light[0][1];
		b->pos[2] = light[0][2];
		b->range = light[0][3] > 0.0f ? (light[0][3] < LT2_RANGE_MOST ? light[0][3] : LT2_RANGE_MOST) : LT2_RANGE_MOST;
		b->color[0] = light[1][0];
		b->color[1] = light[1][1];
		b->color[2] = light[1][2];
		b->outer_cos = light[1][3] > 0.05f ? light[1][3] : 0.5f;
		b->axis[0] = light[2][0];
		b->axis[1] = light[2][1];
		b->axis[2] = light[2][2];
		b->inner_cos = light[3][3] > b->outer_cos ? light[3][3] : b->outer_cos;
		b->radius = light[3][0] > 0.0f ? light[3][0] : 0.05f;
		if (flags & LT2_LIGHT_FIRST_PERSON)
		{
			/* Player flashlight: atmospheric volumetric dust/fog cone starting past
			 * the weapon muzzle so it cuts cleanly through c10 swamp / a50 night mist
			 * and dark corridors without blinding the crosshair. */
			b->density_scale = 0.55f;
			b->t_near = 0.65f;
			b->meta = ((uint32_t)row & 0xFFFFu) | 0x30000u; /* has_gel | first_person_flashlight */
		}
		else
		{
			b->density_scale = 1.0f;
			b->t_near = 0.0f;
			b->meta = ((uint32_t)row & 0xFFFFu) | 0x10000u; /* has_gel */
		}
	}
	return count;
}

/* Gather strongest dynamic combat point/sphere lights (plasma bolts, grenades,
 * explosions, Needler bursts, muzzle flashes) for analytical volumetric air glow. */
int xgpu_vulkan_lt2_lights_changing_point_glows(const float eye[3], const float fwd[3],
	struct xgpu_vulkan_lt2_volume_spot *out, int capacity)
{
	float scores[24];
	int index, count = 0;

	if (!lt2d.made || !lt2_lights.rows || !out || capacity <= 0 || !eye || !fwd)
		return 0;
	if (capacity > 24)
		capacity = 24;
	for (index = 0; index < lt2_lights.top; index++)
	{
		int row = lt2_lights.changing_row + index;
		const float (*light)[4] = lt2_lights.rows[row];
		uint32_t flags;
		float r, g, b, lum, range, glow_range, dx, dy, dz, along, d2, score;
		int is_proj, is_fp;
		struct xgpu_vulkan_lt2_volume_spot entry;

		if (light[2][3] != LT2_SHAPE_POINT)
			continue;
		r = light[1][0];
		g = light[1][1];
		b = light[1][2];
		lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
		if (!(lum > 0.15f))
			continue;
		memcpy(&flags, &light[4][3], sizeof(flags));
		if (flags & (LT2_LIGHT_STILL | LT2_LIGHT_STILL_COPY | LT2_LIGHT_LIGHTMAP | LT2_LIGHT_SKY | LT2_LIGHT_NO_VOLUME))
			continue;
		is_proj = (flags & LT2_LIGHT_PROJECTILE) != 0u;
		is_fp = (flags & LT2_LIGHT_FIRST_PERSON) != 0u;
		/* Keep projectiles from lum > 0.15 (Needler/plasma bolts) and compact dynamic
		 * combat point lights (explosions, muzzle flashes, grenades) from lum > 0.35.
		 * Exclude oversized non-projectile ambient/vehicle point lights (e.g. Pelican
		 * undercarriage lights in heavy chasm fog) so they do not form floating fog orbs. */
		if (!is_proj && lum < 0.35f)
			continue;
		range = light[0][3] > 0.0f ? light[0][3] : 6.0f;
		if (!is_proj && (range < 0.25f || range > 10.0f))
			continue;
		glow_range = range < 1.5f ? 1.5f : (is_proj ? (range > 18.0f ? 18.0f : range) : (range > 7.0f ? 7.0f : range));
		dx = light[0][0] - eye[0];
		dy = light[0][1] - eye[1];
		dz = light[0][2] - eye[2];
		along = dx * fwd[0] + dy * fwd[1] + dz * fwd[2];
		d2 = dx * dx + dy * dy + dz * dz;
		if (along + glow_range < 0.0f || d2 > (200.0f + glow_range) * (200.0f + glow_range))
			continue;
		score = lum * (is_proj ? 2.0f : 1.0f) / (d2 + 4.0f);
		memset(&entry, 0, sizeof(entry));
		entry.pos[0] = light[0][0];
		entry.pos[1] = light[0][1];
		entry.pos[2] = light[0][2];
		entry.range = glow_range;
		entry.color[0] = r;
		entry.color[1] = g;
		entry.color[2] = b;
		entry.outer_cos = -1.0f;
		entry.inner_cos = -1.0f;
		entry.radius = light[3][0] > 0.05f ? light[3][0] : 0.12f;
		entry.density_scale = is_fp ? 0.25f : is_proj ? 0.38f : 0.55f;
		entry.t_near = is_fp ? 0.55f : 0.0f;
		entry.meta = ((uint32_t)row & 0xFFFFu) | 0x40000u | (is_fp ? 0x20000u : 0u) | (is_proj ? 0x80000u : 0u);
		if (count < capacity)
		{
			out[count] = entry;
			scores[count] = score;
			count++;
		}
		else
		{
			int worst = 0, j;
			for (j = 1; j < capacity; j++)
				if (scores[j] < scores[worst])
					worst = j;
			if (score > scores[worst])
			{
				out[worst] = entry;
				scores[worst] = score;
			}
		}
	}
	return count;
}

int xgpu_vulkan_lt2_lights_fog_impulses(const float center[3], float max_horiz_dist,
	float z_min, float z_max, struct xgpu_vulkan_lt2_fog_light *out, int capacity)
{
	int index, count = 0;
	float max_d2 = max_horiz_dist * max_horiz_dist;

	if (!lt2d.made || !lt2_lights.rows || !out || capacity <= 0 || !center)
		return 0;
	for (index = 0; index < lt2_lights.top && count < capacity; index++)
	{
		int row = lt2_lights.changing_row + index;
		const float (*light)[4] = lt2_lights.rows[row];
		uint32_t flags;
		float lum, dx, dy, pz, range;
		int is_proj, is_fp;

		if (light[2][3] != LT2_SHAPE_POINT && light[2][3] != LT2_SHAPE_LINE)
			continue;
		lum = 0.2126f * light[1][0] + 0.7152f * light[1][1] + 0.0722f * light[1][2];
		if (!(lum > 0.20f))
			continue;
		memcpy(&flags, &light[4][3], sizeof(flags));
		if (flags & (LT2_LIGHT_STILL | LT2_LIGHT_STILL_COPY | LT2_LIGHT_LIGHTMAP | LT2_LIGHT_SKY | LT2_LIGHT_NO_VOLUME))
			continue;
		is_proj = (flags & LT2_LIGHT_PROJECTILE) != 0u;
		is_fp = (flags & LT2_LIGHT_FIRST_PERSON) != 0u;
		if (is_fp)
			continue;
		if (!is_proj && lum < 1.25f)
			continue;
		dx = light[0][0] - center[0];
		dy = light[0][1] - center[1];
		pz = light[0][2];
		if (dx * dx + dy * dy > max_d2 || pz < z_min || pz > z_max)
			continue;
		range = light[0][3] > 0.0f ? light[0][3] : 3.0f;
		if (!is_proj && range > 12.0f)
			continue;
		out[count].pos[0] = light[0][0];
		out[count].pos[1] = light[0][1];
		out[count].pos[2] = light[0][2];
		out[count].radius = range;
		out[count].lum = lum;
		out[count].flags = (is_proj ? 1u : 0u);
		count++;
	}
	return count;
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
	lt2d.gpu_grid_valid = 0;
	lt2d.prepass_done_valid = 0;
	lt2d.air_dlss_valid = 0;
	lt2d.air_dlss_pending = 0;
	lt2d.air_reprojected = 0;
	lt2d.air_idle = 0;
	lt2d.air_prebound = 0;
	lt2d.air_still_converge = 0;
	lt2d.air_still_skip = 0;
	lt2d.air_gen++;
	lt2d.vol_emitters_gen++;
	lt2d.vol_lights_hash_valid = 0;
}
