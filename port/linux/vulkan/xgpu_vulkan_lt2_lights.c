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
  LT2_IMAGE_LIGHTS      RGBA32F, LT2_LIGHT_TEXELS x LT2_LIGHT_ROWS: a light a row
  LT2_IMAGE_OWN_LIGHTS  RGBA32_UINT, LT2_GRID_WIDTH x LT2_GRID_HEIGHT: the grid's
                        entries, then the flashlight's cookie
  the lane's row of the uniforms: x the suns, y the changing lights' slots in
  use (the highest plus 1), z the still lights, w 1 where the cookie is there
Both images are kept between frames; each frame uploads the lights' rows in
use and the grid's entries that changed.

The cube gels the lights name are put in the hit set's gel entries
(xgpu_vulkan_rt_gels: set 1 binding 4), which the old pass's lt_table did.

THE LIGHT IN THE AIR (lt/lt2_lights_air.comp): the light grid the
transparents read (xgpu.h's XGPU_LT_GRID_*, the old pass's layout and
binding: xgpu_vulkan_lt_grid_set), so that a lit effect (smoke, dust, steam)
and a transparent the game lights by its model lighting take the scene's
light where they are (the suns through their shadows, lane G's probes'
still light, the changing lights near them) in place of the game's vertex
light; the draws' code is xgpu_spirv.c's as the old pass had it. Made each
frame after the lights, only at the cells someone reads
(lt/lt2_lights_air_mark.comp: the surfaces' shell, the effects of the frame
before, xgpu_vulkan_lt2_lights_effects, and the fog's steps lane V lights);
the rest not live (the draws' classic light there). Where it is not made (no
pipeline yet), none is bound and the draws keep the classic light.
HALO_LT2_AIR=0 (checking): none made.

THE OBJECTS' GLOWS (lt/lt2_lights_glow.comp): each glowing object near the
eye (xgpu_vulkan_rt_glowing: a rigid object's model material whose
self-illumination colour is not black, a GLOW instance's additive parts, a
held weapon's too) summed on the GPU over its glowing triangles, each as a
ray meeting it sees it (its emission alone: no light it receives), into a
summary of fixed size in host memory, read once the GPU is done with it (a
frame or two later; the last read kept until a newer one is done), and taken
by the lights' list as a light of its own (lt2_lamps: the strongest 16 at
the eye, a point at the glow's light-weighted middle, its owner unlit by
it). Said once a map: how many were taken and the strongest's power.
Off by default (HALO_LT2_GLOWS=1 on): at their true power a needler's
glow lights 3 to 5% of the night's light about it (a50's report at tick
17455), for about 0.65 ms a frame at 45 glowing objects (a50, 1080p,
RTX 4090: the kernel's 16 samples a triangle 0.39 ms, lt2_direct's 16 more
lights 0.26 ms; the samples could be spread over frames, the smoothing
already spans them).

OPEN, with it on: the replay (halo_replay, the needler's moment, 87fba3af1
and 014c96254) dies at its exit about one run in three, glibc's "double
free or corruption" or "corrupted size vs. prev_size", or SIGSEGV in
NVIDIA's SPIR-V compiler thread during exit(); none in six runs with it off.
The game's own run of the moment exited 0. Bisected with switches (four
runs each, none crashed): the jobs and kernel without the CPU's read; the
read without the kernel; no jobs: it seems to need the summaries taken as
lights, though four runs at one in three is weak. An ASan and UBSan fuzz of
xgpu_vulkan_lt2_lights_grid.c (3000 frames, 0 to 64 glows, owners and
places to 200 units off, powers to 30) is clean. Next: more runs of the
bisect, or an ASan build of the replay. The summaries' buffers are never
freed, as no lane's are: xgpu_vulkan_shutdown destroys no device, and
xgpu_vulkan_buffer_destroy only queues them.

HALO_LT2_LIGHTS_LOG=1 (checking): each second, the lights, the cells made, the
cells past the cap and the longest list.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_lights_grid.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_lt.h"
#include "host.h"
#include "xgpu.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(struct xgpu_vulkan_lt2_light) == 4 * 4 * sizeof(float), "a light's record: 4 texels");
_Static_assert(LT2_SHAPE_POINT == LT2_LIGHT_POINT && LT2_SHAPE_SPOT == LT2_LIGHT_SPOT &&
	LT2_SHAPE_PANEL == LT2_LIGHT_PANEL && LT2_SHAPE_SUN == LT2_LIGHT_SUN, "the shapes");
_Static_assert(LT2_COOKIE_SIZE == XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE_SIZE, "the cookie's size");
_Static_assert(LT2_LIGHTS_MOST >= XGPU_DYNAMIC_LIGHTS_MAXIMUM, "a slot for every block row");
_Static_assert(XGPU_LT_GRID_WIDTH == 160 && XGPU_LT_GRID_HEIGHT == 90 && XGPU_LT_GRID_DEPTH == 64,
	"lt/lt2_lights_air.comp's AIR_*");

/* the light in the air: its image and the effects' rectangles (their
slots), its kernels; the lit kernel's own (lane F's two rows, which
lt2_direct.glsl declares) and the marking kernel's (its LT2_OWN); the
buffer (LT2_BUFFER_OWN_LIGHTS: the dispatch and count, each column's mask,
the list of cells) */
#define LT2_AIR_IMAGE (LT2_IMAGE_OWN_LIGHTS + 1)
#define LT2_AIR_RECTS (LT2_IMAGE_OWN_LIGHTS + 2)
#define LT2_AIR_KERNEL "lt2_lights_air.comp"
#define LT2_AIR_MARK_KERNEL "lt2_lights_air_mark.comp"
#define LT2_AIR_BUFFER_BYTES \
	(4u * (4u + 2u * XGPU_LT_GRID_WIDTH * XGPU_LT_GRID_HEIGHT + XGPU_LT_GRID_WIDTH * XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH))
/* the effect groups' boxes a frame (more: the last grows), and how far an
effect may move in a frame (world units, and a share of its box's size) */
#define LT2_AIR_BOXES 512
#define LT2_AIR_MOTION 0.5f
#define LT2_AIR_MOTION_SHARE 0.25f
struct lt2_air_own
{
	uint32_t tiles[4], lists[4];
	/* x the frame's number (1 on; 0 none: no history), the sun's history's
	stamp (lt/lt2_lights_air.comp's own.air) */
	uint32_t air[4];
};
/* the first sun's visibility's history (lt/lt2_lights_air.comp's
AIR_SUN_NOW, _BEFORE): this frame's written, the frame before's read, the
two images in turn */
#define LT2_AIR_SUN_NOW (LT2_IMAGE_OWN_LIGHTS + 3)
#define LT2_AIR_SUN_BEFORE (LT2_IMAGE_OWN_LIGHTS + 4)
struct lt2_air_mark_own
{
	float plane[4], atmospheric[4], planar[4], screen[4], mode[4];
	int32_t corners[4];
};

/* the objects' glows (lt/lt2_lights_glow.comp): its buffer slot, the jobs a
frame at most (xgpu_vulkan_rt_glowing's), each job's summary's words after
the jobs, the buffers in turn (host memory: written by the CPU, the
summaries by the GPU, read once it is done) */
#define LT2_GLOW_KERNEL "lt2_lights_glow.comp"
#define LT2_GLOW_SLOT (LT2_BUFFER_OWN_LIGHTS + 1)
#define LT2_GLOW_JOBS 64
#define LT2_GLOW_SUMMARY (LT2_GLOW_JOBS * XGPU_VULKAN_RT_GLOW_JOB_WORDS)
#define LT2_GLOW_SUMMARY_WORDS 12u
#define LT2_GLOW_BYTES (4u * (LT2_GLOW_SUMMARY + LT2_GLOW_JOBS * LT2_GLOW_SUMMARY_WORDS))
#define LT2_GLOW_TURNS 4
struct lt2_glow_turn
{
	struct xgpu_vulkan_buffer *buffer;
	/* the submission its summaries are made in (0 none yet), its jobs'
	count and owners, whether it was read */
	uint64_t serial;
	int count, read;
	uint32_t owners[LT2_GLOW_JOBS];
};

static struct lt2_lights lt2_lights;

static struct
{
	int made, log_read, log;
	struct xgpu_vulkan_image *lights, *grid, *air, *air_rects, *air_sun[2];
	uint32_t air_frames;
	struct xgpu_vulkan_buffer *air_buffer;
	int air_read, air_on, air_said;
	/* the effect groups' boxes: the frame's being given, and the frame
	before's; whether any frame's end came (the stream gives them) */
	float effects_next[LT2_AIR_BOXES][2][3], effects[LT2_AIR_BOXES][2][3];
	int effects_next_count, effects_count, effects_given;
	struct xgpu_vulkan_lt2_light still[LT2_LIGHTS_SUNS + LT2_LIGHTS_STILL_MOST];
	int still_count, cookie;
	float said_at;
	int said_gels, said_range;
	/* the objects' glows: the buffers in turn, the last summaries read,
	whether on (HALO_LT2_GLOWS), whether the map's were said */
	struct lt2_glow_turn glow_turns[LT2_GLOW_TURNS];
	struct lt2_glow_in glows[LT2_GLOW_JOBS];
	int glow_count, glows_on, glows_said;
} lt2d;

/* each owner's glow power smoothed over the reads (its summaries' sum,
toward this read's by LT2_GLOW_SMOOTHING a read; a new owner's taken as it
is): the kernel's 16 samples a triangle are fixed, but an animated glow's
texture and a part turning to and from the eye change its sum each frame */
#define LT2_GLOW_SMOOTHING 0.3f
static void lt2d_glows_smooth(void)
{
	static uint32_t owners[LT2_GLOW_JOBS];
	static float powers[LT2_GLOW_JOBS][3];
	static int count;
	uint32_t new_owners[LT2_GLOW_JOBS];
	float new_powers[LT2_GLOW_JOBS][3];
	int new_count = 0, index, k, axis;

	for (index = 0; index < lt2d.glow_count; index++)
	{
		for (k = 0; k < new_count && new_owners[k] != lt2d.glows[index].owner; k++)
			;
		if (k == new_count)
		{
			new_owners[new_count] = lt2d.glows[index].owner;
			memset(new_powers[new_count++], 0, sizeof(new_powers[0]));
		}
		for (axis = 0; axis < 3; axis++)
			new_powers[k][axis] += lt2d.glows[index].power[axis];
	}
	for (k = 0; k < new_count; k++)
	{
		int was;
		float now = new_powers[k][0] + new_powers[k][1] + new_powers[k][2], kept;

		for (was = 0; was < count && owners[was] != new_owners[k]; was++)
			;
		if (was == count || !(now > 0.0f))
			continue;
		kept = 0.0f;
		for (axis = 0; axis < 3; axis++)
		{
			new_powers[k][axis] = powers[was][axis] + LT2_GLOW_SMOOTHING * (new_powers[k][axis] - powers[was][axis]);
			kept += new_powers[k][axis];
		}
		/* (each of the owner's summaries by the smoothed sum over this read's) */
		for (index = 0; index < lt2d.glow_count; index++)
			if (lt2d.glows[index].owner == new_owners[k])
				for (axis = 0; axis < 3; axis++)
					lt2d.glows[index].power[axis] *= kept / now;
	}
	memcpy(owners, new_owners, sizeof(new_owners[0]) * (size_t)new_count);
	memcpy(powers, new_powers, sizeof(new_powers[0]) * (size_t)new_count);
	count = new_count;
}

/* the newest summaries the GPU is done with, if newer than those read:
each job's into lt2d.glows (the last read kept where none is newer) */
static void lt2d_glows_read(void)
{
	uint64_t done = xgpu_vulkan_completed(), newest = 0;
	const struct lt2_glow_turn *turn;
	const uint32_t *words;
	int which = -1, k;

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
	lt2d.glow_count = 0;
	for (k = 0; words && k < turn->count && k < LT2_GLOW_JOBS; k++)
	{
		struct lt2_glow_in *glow = &lt2d.glows[lt2d.glow_count];
		float v[LT2_GLOW_SUMMARY_WORDS];
		int axis;

		memcpy(v, words + LT2_GLOW_SUMMARY + (uint32_t)k * LT2_GLOW_SUMMARY_WORDS, sizeof(v));
		if (!(v[7] > 0.0f) || !(v[8] > 0.0f))
			continue;
		glow->owner = turn->owners[k];
		memcpy(glow->power, v, sizeof(glow->power));
		glow->area = v[3];
		for (axis = 0; axis < 3; axis++)
			glow->middle[axis] = v[4 + axis] / v[7];
		glow->weight = v[7];
		lt2d.glow_count++;
	}
	lt2d_glows_smooth();
}

/* the frame's glowing objects' jobs, and the kernel that sums them, in a
buffer the GPU is done with (none free: none this frame, the last read kept) */
static void lt2d_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	static uint32_t jobs[LT2_GLOW_JOBS][XGPU_VULKAN_RT_GLOW_JOB_WORDS];
	struct { uint32_t jobs[4]; } own;
	struct lt2_glow_turn *turn = NULL;
	uint64_t done = xgpu_vulkan_completed();
	uint32_t groups[3];
	int count, k, written;

	if (!lt2d.glows_on)
		return;
	for (k = 0; k < LT2_GLOW_TURNS && !turn; k++)
	{
		struct lt2_glow_turn *t = &lt2d.glow_turns[k];

		if (!t->serial || (t->serial <= done && t->read))
			turn = t;
	}
	if (!turn)
		return;
	if (!turn->buffer && !(turn->buffer = xgpu_vulkan_buffer_create(LT2_GLOW_BYTES)))
		return;
	count = xgpu_vulkan_rt_glowing(frame->pass->camera[0], jobs, LT2_GLOW_JOBS);
	turn->serial = xgpu_vulkan_serial();
	turn->read = 0;
	turn->count = 0;
	if (count <= 0)
		return;
	for (k = 0; k < count; k++)
		turn->owners[k] = jobs[k][13];
	xgpu_vulkan_buffer_write(turn->buffer, 0, jobs, (uint32_t)count * XGPU_VULKAN_RT_GLOW_JOB_WORDS * 4u, 1);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_GLOW_SLOT, turn->buffer);
	memset(&own, 0, sizeof(own));
	own.jobs[0] = (uint32_t)count;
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
		lt2d.glows_on = glows && atoi(glows) != 0;
		if (!lt2d.glows_on)
			lt2d.glow_count = 0;
	}
	memset(&input, 0, sizeof(input));
	input.list = window >= 0 ? xgpu_vulkan_lt_lights(window, &input.listed, &input.list_frame) : NULL;
	if (input.list)
	{
		input.bits = xgpu_vulkan_lt_light_changes(window, &count, NULL, &emitters_new);
		if (count != input.listed)
			input.bits = NULL;
	}
	input.emitters_new = emitters_new != 0;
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
	}
	lt2d.cookie = input.cookie != NULL;
	memcpy(input.camera, frame->pass->camera[0], sizeof(input.camera));
	input.cut = frame->cut;
	input.gel_found = lt2d_gel_found;
	/* (the objects' glows: the window's object lamps, xgpu_vulkan_lt_object_lamps) */
	if (window >= 0)
	{
		static struct lt2_lamp_in lamps[XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM];
		int lamp_count = 0, k;
		const struct xgpu_vulkan_lt_object_lamp *given = xgpu_vulkan_lt_object_lamps(window, &lamp_count);

		for (k = 0; given && k < lamp_count && k < XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM; k++)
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
		lt2d_glows_read();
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
	/* (the gels named, in the hit set before any of the frame's kernels) */
	xgpu_vulkan_rt_gels(lt2_lights.gels);

	/* (the still lights for the bake: the suns, then the lights) */
	lt2d.still_count = 0;
	for (index = 0; index < lt2_lights.suns; index++)
		memcpy(&lt2d.still[lt2d.still_count++], lt2_lights.rows[index], sizeof(lt2d.still[0]));
	for (index = 0; index < lt2_lights.still_count; index++)
		memcpy(&lt2d.still[lt2d.still_count++], lt2_lights.rows[LT2_LIGHT_ROW_STILL + index], sizeof(lt2d.still[0]));

	lane[0] = (uint32_t)lt2_lights.suns;
	lane[1] = (uint32_t)lt2_lights.top;
	lane[2] = (uint32_t)lt2_lights.still_count;
	lane[3] = (uint32_t)lt2d.cookie;

	if (lt2_lights.gels_full_said && !lt2d.said_gels)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: more than 8 gels in a frame: a light waits for room");
		lt2d.said_gels = 1;
	}
	if (lt2_lights.range_said && !lt2d.said_range)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: a light of no range or longer than %.0f world units: listed to %.0f",
			(double)LT2_RANGE_MOST, (double)LT2_RANGE_MOST);
		lt2d.said_range = 1;
	}
	if (lt2d.log && (frame->seconds - lt2d.said_at >= 1.0f || frame->seconds < lt2d.said_at))
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: lights: %d suns, %d changing (slots to %d), %d still; %d cells made, "
			"%d past %d lights, the longest %d; %d changes for the bake", lt2_lights.suns, lt2_lights.changing,
			lt2_lights.top, lt2_lights.still_count, lt2_lights.cells_made, lt2_lights.cells_over, LT2_CELL_CAP,
			lt2_lights.longest, lt2_lights.changed_count);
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

/* ---------- the effects' boxes (the frame before's: an effect group's
quads come with its draw, after lt2's frame) */

void xgpu_vulkan_lt2_lights_effects(const struct xgpu_lt_effect *quads, uint32_t count)
{
	float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
	float (*box)[3];
	uint32_t index;
	int axis;

	if (!quads || !count)
		return;
	for (index = 0; index < count; index++)
	{
		const struct xgpu_lt_effect *quad = &quads[index];
		float widen = 1.0f + fabsf(quad->taper);

		for (axis = 0; axis < 3; axis++)
		{
			float reach = fabsf(quad->along[axis]) + fabsf(quad->across[axis]) * widen;

			if (!(quad->middle[axis] == quad->middle[axis]) || !(reach == reach))
				return;
			low[axis] = fminf(low[axis], quad->middle[axis] - reach);
			high[axis] = fmaxf(high[axis], quad->middle[axis] + reach);
		}
	}
	/* (past the most: the last box grows to hold them all) */
	if (lt2d.effects_next_count < LT2_AIR_BOXES)
	{
		box = lt2d.effects_next[lt2d.effects_next_count++];
		memcpy(box[0], low, sizeof(low));
		memcpy(box[1], high, sizeof(high));
		return;
	}
	box = lt2d.effects_next[LT2_AIR_BOXES - 1];
	for (axis = 0; axis < 3; axis++)
	{
		box[0][axis] = fminf(box[0][axis], low[axis]);
		box[1][axis] = fmaxf(box[1][axis], high[axis]);
	}
}

void xgpu_vulkan_lt2_lights_effects_end(void)
{
	memcpy(lt2d.effects, lt2d.effects_next, (size_t)lt2d.effects_next_count * sizeof(lt2d.effects[0]));
	lt2d.effects_count = lt2d.effects_next_count;
	lt2d.effects_next_count = 0;
	lt2d.effects_given = 1;
}

/* (the draws' slice coordinate of view distance z, lt/lt2_lights_air_mark.comp's air_slice) */
static float lt2d_slice(float z, float near, float far)
{
	return log2f(fmaxf(z, near) / near) / log2f(far / near) * (float)XGPU_LT_GRID_DEPTH;
}

static uint32_t lt2d_clamp(int value, int high)
{
	return (uint32_t)(value < 0 ? 0 : value > high ? high : value);
}

/* the effects' boxes as rectangles of the grid's columns and masks of its
slices, grown by their motion over a frame and by the draws' trilinear
read (a cell each way); count of them */
static int lt2d_rects(const struct xgpu_world_ao_pass *pass, uint32_t rects[LT2_AIR_BOXES][4])
{
	const float *eye = pass->camera[0], *middle = pass->camera[1], *right = pass->camera[2], *down = pass->camera[3];
	float near = fmaxf(pass->camera[0][3], 1.0e-4f), far = fmaxf(pass->camera[1][3], 2.0f * near);
	float rr = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	float dd = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	float off[2], axis[3], aa;
	int index, count = 0, k;

	if (!(rr > 0.0f) || !(dd > 0.0f))
		return 0;
	off[0] = (middle[0] * right[0] + middle[1] * right[1] + middle[2] * right[2]) / rr;
	off[1] = (middle[0] * down[0] + middle[1] * down[1] + middle[2] * down[2]) / dd;
	for (k = 0; k < 3; k++)
		axis[k] = middle[k] - right[k] * off[0] - down[k] * off[1];
	aa = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(aa > 0.0f))
		return 0;
	for (index = 0; index < lt2d.effects_count; index++)
	{
		const float (*box)[3] = (const float (*)[3])lt2d.effects[index];
		float grow = LT2_AIR_MOTION, along_low = 1.0e30f, along_high = 0.0f, x_low = 1.0e30f, x_high = -1.0e30f;
		float y_low = 1.0e30f, y_high = -1.0e30f;
		int corner, whole = 0, s_low, s_high, bit;
		uint32_t mask[2] = { 0, 0 };

		for (k = 0; k < 3; k++)
			grow = fmaxf(grow, LT2_AIR_MOTION_SHARE * (box[1][k] - box[0][k]));
		for (corner = 0; corner < 8; corner++)
		{
			float w[3], along, at[2];

			for (k = 0; k < 3; k++)
				w[k] = ((corner >> k) & 1 ? box[1][k] + grow : box[0][k] - grow) - eye[k];
			along = (w[0] * axis[0] + w[1] * axis[1] + w[2] * axis[2]) / aa;
			along_high = fmaxf(along_high, along);
			along_low = fminf(along_low, along);
			if (along <= near)
			{
				whole = 1;
				continue;
			}
			at[0] = (w[0] * right[0] + w[1] * right[1] + w[2] * right[2]) / rr / along - off[0];
			at[1] = (w[0] * down[0] + w[1] * down[1] + w[2] * down[2]) / dd / along - off[1];
			x_low = fminf(x_low, at[0]);
			x_high = fmaxf(x_high, at[0]);
			y_low = fminf(y_low, at[1]);
			y_high = fmaxf(y_high, at[1]);
		}
		if (along_high <= near)
			continue;
		if (whole)
		{
			x_low = y_low = -1.0f;
			x_high = y_high = 1.0f;
			along_low = near;
		}
		if (x_high < -1.0f || x_low > 1.0f || y_high < -1.0f || y_low > 1.0f || along_low >= far)
			continue;
		s_low = (int)floorf(lt2d_slice(along_low, near, far) - 0.5f);
		s_high = (int)floorf(lt2d_slice(fminf(along_high, far), near, far) - 0.5f) + 1;
		for (bit = s_low < 0 ? 0 : s_low; bit <= s_high && bit < XGPU_LT_GRID_DEPTH; bit++)
			mask[bit >> 5] |= 1u << (bit & 31);
		/* (the columns: the draws read the one about floor(c - 0.5) and the next) */
		rects[count][0] = lt2d_clamp((int)floorf((x_low + 1.0f) * 0.5f * XGPU_LT_GRID_WIDTH - 0.5f),
			XGPU_LT_GRID_WIDTH - 1) | lt2d_clamp((int)floorf((x_high + 1.0f) * 0.5f * XGPU_LT_GRID_WIDTH - 0.5f) + 1,
			XGPU_LT_GRID_WIDTH - 1) << 16;
		rects[count][1] = lt2d_clamp((int)floorf((y_low + 1.0f) * 0.5f * XGPU_LT_GRID_HEIGHT - 0.5f),
			XGPU_LT_GRID_HEIGHT - 1) | lt2d_clamp((int)floorf((y_high + 1.0f) * 0.5f * XGPU_LT_GRID_HEIGHT - 0.5f) + 1,
			XGPU_LT_GRID_HEIGHT - 1) << 16;
		rects[count][2] = mask[0];
		rects[count][3] = mask[1];
		count++;
	}
	return count;
}

/* the light in the air: its cells read marked (lt/lt2_lights_air_mark.comp)
and lit (lt/lt2_lights_air.comp), bound for the draws as the light grid;
none bound where it is not made */
static void lt2d_air(struct xgpu_vulkan_lt2_frame *frame)
{
	static uint32_t rects[LT2_AIR_BOXES][4];
	struct lt2_air_mark_own mark;
	struct lt2_air_own own;
	struct xgpu_vulkan_image *was;
	float fog[4][4];
	uint32_t groups[3];
	int written[2], count, fresh;
	static unsigned air_seen;

	if (xgpu_vulkan_lt2_settings_fresh(&air_seen))
	{
		const char *given = getenv("HALO_LT2_AIR");

		lt2d.air_read = 1;
		lt2d.air_on = !given || atoi(given) != 0;
	}
	if (!lt2d.air_on)
		return;
	was = lt2d.air;
	lt2d.air = xgpu_vulkan_lt2_image(lt2d.air, XGPU_VULKAN_FORMAT_RGBA32F, 2 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_ROWS);
	fresh = lt2d.air != was;
	if (!lt2d.air_buffer)
	{
		lt2d.air_buffer = xgpu_vulkan_lt2_buffer(LT2_AIR_BUFFER_BYTES);
		fresh = 1;
	}
	if (!lt2d.air_rects)
		lt2d.air_rects = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_AIR_BOXES, 1);
	if (!lt2d.air || !lt2d.air_buffer || !lt2d.air_rects)
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air);
	xgpu_vulkan_lt2_set_image(frame, LT2_AIR_RECTS, lt2d.air_rects);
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

	/* (what is read: the effects' rectangles, the fog lane V draws) */
	memset(&mark, 0, sizeof(mark));
	count = lt2d.effects_given ? lt2d_rects(frame->pass, rects) : 0;
	if (count)
		xgpu_vulkan_image_upload(lt2d.air_rects, 0, 0, 0, 0, 0, (uint32_t)count, 1, 1, rects, sizeof(rects),
			sizeof(rects));
	if (xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog))
	{
		memcpy(mark.plane, fog[0], sizeof(mark.plane));
		memcpy(mark.atmospheric, fog[1], sizeof(mark.atmospheric));
		memcpy(mark.planar, fog[2], sizeof(mark.planar));
		mark.mode[0] = 1.0f;
	}
	xgpu_vulkan_lt_fog_screen_now(mark.screen);
	if (mark.screen[2] > 0.0f)
		mark.mode[0] = 1.0f;
	mark.mode[1] = fresh ? 1.0f : 0.0f;
	mark.mode[2] = lt2d.effects_given ? 1.0f : 0.0f;
	mark.mode[3] = (float)count;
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
	written[1] = LT2_AIR_SUN_NOW;
	if (!xgpu_vulkan_lt2_dispatch_indirect(frame, LT2_AIR_KERNEL, LT2_BUFFER_OWN_LIGHTS, 0, &own, sizeof(own), written,
		2))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	xgpu_vulkan_lt_grid_set(lt2d.air);
	if (!lt2d.air_said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air (%dx%dx%d cells, those read) lights the "
			"transparents%s", XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT, XGPU_LT_GRID_DEPTH, lt2d.effects_given ? "" :
			" (no effects given yet: every cell)");
	lt2d.air_said = 1;
}

void xgpu_vulkan_lt2_lights_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	int count, index;

	if (!lt2d.made)
		return;
	if (!lt2d.lights)
		lt2d.lights = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32F, LT2_LIGHT_TEXELS, LT2_LIGHT_ROWS);
	if (!lt2d.grid)
	{
		lt2d.grid = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_GRID_WIDTH, LT2_GRID_HEIGHT);
		/* (a new image: all of it, its texels' first) */
		lt2_lights.all_dirty = 1;
	}
	if (!lt2d.lights || !lt2d.grid)
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	if (lt2_lights.light_rows[1] > 0)
		xgpu_vulkan_image_upload(lt2d.lights, 0, 0, 0, 0, 0, LT2_LIGHT_TEXELS, (uint32_t)lt2_lights.light_rows[1], 1,
			lt2_lights.rows, LT2_LIGHT_TEXELS * 16, LT2_LIGHT_TEXELS * 16 * (uint32_t)lt2_lights.light_rows[1]);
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
	lt2d_glows(frame);
	lt2d_air(frame);
}

int xgpu_vulkan_lt2_lights_still(const struct xgpu_vulkan_lt2_light **lights)
{
	*lights = lt2d.still_count ? lt2d.still : NULL;
	return lt2d.still_count;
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
