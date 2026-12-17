/*
HOST_RENDER_STREAM.C

The renderer's command stream, the host's half (host_render_stream.h,
port/linux/src/xgpu_stream.h): the decoder that plays the guest's records
into a backend, the render thread it runs on, and the guest's imports that
hand it the frames.

The guest submits records up to its ring header's committed; the render
thread plays them in order. After each frame's last record, and whenever
the guest waits for room or for a synchronous record, it asks the backend
for a fence; with nothing left to play it waits for the oldest fence and
releases the ring's bytes up to it, retiring the frames it ends. The game
so waits only when the ring is full, more than frames_in_flight frames are
unretired, or a record is synchronous: the GPU draws frame N while this
thread plays N + 1 and the game writes N + 2. A backend that says which
fence its GPU has passed (host_render_stream_gpu_passed, Vulkan's) has the
frames and bytes up to it retired then, from its own thread: a GPU-bound
game's next frame waits for the GPU, not also for this thread to finish
the frame it plays. This thread still takes each fence off its queue,
where the backend frees what it keeps.

A backend that shows the frames on a display paces the game by it
(frame_pacing.h): the game starts a frame only while at most
FRAME_PACING_QUEUED of its frames wait for the display, and not before the
budget a frame takes ahead of the display's latch it is for (or, bounded
only, without that start time; or, a display of variable refresh, two of
its frames waiting and each started its lead before the GPU is predicted
free, so that the game writes a frame while the GPU draws the one before).
A backend whose display queues its frames
(vsync's FIFO) bounds the frames ahead of its GPU as well
(host_render_stream_frames_ahead): the game starts a frame only while at
most one of its frames' work is unfinished, whatever the display says, so
that a driver whose presents queue ahead of the display without a word
(NVIDIA's on Windows, issue #274) holds no more than a frame of the game's.
Each frame's FRAME_END says when its input was read, for the time from
then to the frame on screen.
*/

#include "host.h"
#include "host_load_trace.h"
#include "host_render_record.h"
#include "host_render_stream.h"
#include "host_performance.h"
#include "frame_pacing.h"
#include "frame_gpu.h"
#ifdef HALO_VR
#include "host_vr_render.h"
#endif

#ifdef __APPLE__
/* (Mach's host_page_size is another than host.h's) */
#define host_page_size host_page_size_of_mach
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#undef host_page_size
#include <dlfcn.h>
#endif

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------- the decoder */

static uint64_t monotonic_nanoseconds(void);
static struct
{
	const struct host_render_backend *backend;
	struct loading_presentation_frame frame;
	uint64_t next;
	uint64_t costs[8];
	unsigned cost_index;
	/* when it last drew, for the longest it may wait for the stream */
	uint64_t drawn;
	int servicing, ready;
	/* monotonic progress for the active load, and whether the guest owns the caption */
	float progress;
	int guest_caption;
} loading;

/* The line the loading screen shows while a map's preparation compiles
shaders, "PREPARING SHADERS n OF m" and under it "FIRST START AFTER AN
UPDATE": lettered here from the pieces the game lettered as the map's
preparation began (xgpu_stream.h's LOADING_GLYPH: the game waits for the
preparation's end meanwhile, so it cannot letter the counts itself), the
counts the backend's (preparation_progress), shown only while the shaders
take a while to make (their caches did not hold them), and taken away as
the preparation ends. */
static struct
{
	unsigned char *coverage[XGPU_STREAM_GLYPHS];
	uint32_t width[XGPU_STREAM_GLYPHS], height[XGPU_STREAM_GLYPHS];
	uint32_t done, total;
	int shown;
} preparation_caption;

static void preparation_caption_piece(unsigned piece, const unsigned char *coverage, uint32_t width,
	uint32_t height)
{
	unsigned char *copy = malloc((size_t)width * height);

	if (!copy)
		return;
	memcpy(copy, coverage, (size_t)width * height);
	free(preparation_caption.coverage[piece]);
	preparation_caption.coverage[piece] = copy;
	preparation_caption.width[piece] = width;
	preparation_caption.height[piece] = height;
}

/* a piece put on a line at x (its rows from the line's top), the width it took */
static uint32_t preparation_caption_put(unsigned char *line, uint32_t line_width, uint32_t line_height, uint32_t x,
	unsigned piece)
{
	uint32_t row, height = preparation_caption.height[piece], width = preparation_caption.width[piece];

	if (!preparation_caption.coverage[piece])
		return 0;
	for (row = 0; row < height && row < line_height; row++)
	{
		uint32_t count = x + width <= line_width ? width : x < line_width ? line_width - x : 0;

		memcpy(line + (size_t)row * line_width + x, preparation_caption.coverage[piece] + (size_t)row * width, count);
	}
	return width;
}

/* the digits of a count, most significant first, as pieces */
static int preparation_caption_digits(uint32_t value, unsigned pieces[10])
{
	unsigned reversed[10];
	int count = 0, index;

	do
	{
		reversed[count++] = XGPU_STREAM_GLYPH_DIGIT_0 + value % 10u;
		value /= 10u;
	} while (value && count < 10);
	for (index = 0; index < count; index++)
		pieces[index] = reversed[count - 1 - index];
	return count;
}

/* the line lettered for these counts and shown (the loading screen's caption) */
static void preparation_caption_show(const struct host_render_backend *backend, uint32_t done, uint32_t total)
{
	unsigned pieces[32];
	int count = 0, index;
	uint32_t gap, width = 0, height = 0, second_width, second_height, x, rows;
	unsigned char *coverage;

	if (!preparation_caption.coverage[XGPU_STREAM_GLYPH_PREPARING] ||
		!preparation_caption.coverage[XGPU_STREAM_GLYPH_OF])
	{
		return;
	}
	pieces[count++] = XGPU_STREAM_GLYPH_PREPARING;
	count += preparation_caption_digits(done, pieces + count);
	pieces[count++] = XGPU_STREAM_GLYPH_OF;
	count += preparation_caption_digits(total, pieces + count);
	for (index = 0; index < count; index++)
		if (!preparation_caption.coverage[pieces[index]])
			return;
	/* (a word's gap: half a digit's width) */
	gap = preparation_caption.width[XGPU_STREAM_GLYPH_DIGIT_0] / 2;
	for (index = 0; index < count; index++)
	{
		width += preparation_caption.width[pieces[index]];
		if (preparation_caption.height[pieces[index]] > height)
			height = preparation_caption.height[pieces[index]];
	}
	/* (the gaps: after the words, around "OF") */
	width += 3 * gap;
	second_width = preparation_caption.coverage[XGPU_STREAM_GLYPH_FIRST_START] ?
		preparation_caption.width[XGPU_STREAM_GLYPH_FIRST_START] : 0;
	second_height = second_width ? preparation_caption.height[XGPU_STREAM_GLYPH_FIRST_START] : 0;
	rows = height + (second_height ? height / 3 + second_height : 0);
	if (second_width > width)
		width = second_width;
	if (!width || !rows || width > 8192 || rows > 512)
		return;
	coverage = calloc((size_t)width * rows, 1);
	if (!coverage)
		return;
	x = 0;
	for (index = 0; index < count; index++)
	{
		x += preparation_caption_put(coverage, width, rows, x, pieces[index]);
		/* (the gaps: after the words, before and after "OF") */
		if (pieces[index] == XGPU_STREAM_GLYPH_PREPARING || pieces[index] == XGPU_STREAM_GLYPH_OF ||
			(index + 1 < count && pieces[index + 1] == XGPU_STREAM_GLYPH_OF))
		{
			x += gap;
		}
	}
	if (second_width)
		(void)preparation_caption_put(coverage + (size_t)(height + height / 3) * width, width,
			rows - (height + height / 3), (width - second_width) / 2, XGPU_STREAM_GLYPH_FIRST_START);
	backend->loading_caption(backend->context, coverage, width, rows);
	free(coverage);
	preparation_caption.shown = 1;
	preparation_caption.done = done;
	preparation_caption.total = total;
}

/* (as the loading screen is drawn) the line shown, changed or taken away */
static void preparation_caption_update(const struct host_render_backend *backend)
{
	uint32_t done = 0, total = 0;

	if (!backend || !backend->loading_caption || !backend->preparation_progress)
		return;
	if (!backend->preparation_progress(backend->context, &done, &total))
	{
		if (preparation_caption.shown)
		{
			backend->loading_caption(backend->context, NULL, 0, 0);
			preparation_caption.shown = 0;
		}
		return;
	}
	if (!preparation_caption.shown || done != preparation_caption.done || total != preparation_caption.total)
		preparation_caption_show(backend, done, total);
	/* During a map load (when the guest has not set its own wait caption),
	drive the loading ring sweep across 55%..85% with real shader compile progress. */
	if (!loading.guest_caption && total > 0 && backend->loading_progress)
	{
		float prep = 0.55f + 0.30f * ((float)done / (float)total);

		if (prep > 0.85f)
			prep = 0.85f;
		if (prep > loading.progress)
		{
			loading.progress = prep;
			backend->loading_progress(backend->context, loading.progress);
		}
	}
}

/* The loading picture covers the stream's work while the game waits for
it, so it never makes the game wait: it is drawn when the guest waits for
nothing the render thread has yet to do and the stream is played to its
end, or once it has waited LOADING_DEFERRED_MOST_NS. Drawn on the thread
that plays the stream, a picture holds it as long as the display or the VR
runtime makes it wait: on the Steam Frame, 12 ms of its 13.9 ms period in
xrBeginFrame and xrEndFrame, which left the stream 1.5 ms of each, and
Blood Gulch's enumeration (129 MB through the 32 MB ring) took 5.3 s; so,
1.1 s. */
#define LOADING_DEFERRED_MOST_NS 100000000ull

static int loading_stream_waits(void);

int host_render_stream_loading_holds(void)
{
	return loading.frame.active && !loading.ready;
}

static void loading_service(int waiting)
{
	uint64_t now, interval, completed, maximum, budget, slack, margin;
	unsigned index;

	if (!loading.frame.active || loading.ready || loading.servicing || !loading.backend || !loading.backend->loading)
		return;
	now = monotonic_nanoseconds();
	if (now < loading.next)
		return;
	/* (deferred while the stream waits for this thread's work, not while
	this thread itself waits for the pipelines' compilers: a picture then
	holds up nothing) */
	if (!waiting && loading_stream_waits() && now - loading.drawn < LOADING_DEFERRED_MOST_NS)
		return;
	loading.servicing = 1;
	preparation_caption_update(loading.backend);
	/* Re-deliver current epoch's progress once frame 0 has established art->epoch
	so early progress updates that arrived before frame 0 are never dropped. */
	if (loading.frame.serial > 0 && loading.progress > 0.0f && loading.backend->loading_progress)
		loading.backend->loading_progress(loading.backend->context, loading.progress);
	loading.frame.elapsed_ns = now - loading.frame.started_ns;
	loading.frame.serial++;
	loading_presentation_build(&loading.frame);
	interval = loading.backend->loading(loading.backend->context, &loading.frame);
	if (!interval)
		interval = 16666667ull;
	loading.next = now + interval;
	completed = monotonic_nanoseconds();
	loading.drawn = completed;
	loading.costs[loading.cost_index++ % 8] = completed - now;
	/* A late callback must leave time for queued work. Spend the spare
	time before twice its requested service interval, using recent costs
	to allow for swap jitter. OpenXR requests 1 ms ticket polls here;
	that interval is not the headset's refresh period. */
	if (loading.next <= completed)
	{
		maximum = 0;
		for (index = 0; index < 8; index++)
			if (loading.costs[index] > maximum)
				maximum = loading.costs[index];
		budget = interval / 2;
		/* Leave a quarter interval for a slower swap than recent samples.
		The desktop driver's measured variation exceeds a millisecond. */
		margin = interval / 4;
		if (margin < 1000000ull)
			margin = 1000000ull;
		slack = interval * 2 > maximum + margin ? interval * 2 - maximum - margin : 0;
		if (budget > slack)
			budget = slack;
		/* Even a presenter slower than two intervals must not starve
		preparation. It cannot meet that cadence on this thread. */
		if (budget < 1000000ull)
			budget = 1000000ull;
		loading.next = completed + budget;
	}
	loading.servicing = 0;
}

void host_render_stream_loading_service(void)
{
	loading_service(0);
}

void host_render_stream_loading_service_waiting(void)
{
	loading_service(1);
}

static void loading_set(const struct host_render_backend *backend, int active)
{
	if (active == 2)
	{
		loading.ready = 1;
		loading.frame.ready = 1;
		host_load_trace("loading.ready", "epoch=%llu serial=%llu",
			(unsigned long long)loading.frame.epoch, (unsigned long long)loading.frame.serial);
		if (backend->loading)
			backend->loading(backend->context, &loading.frame);
#ifdef HALO_VR
		host_vr_loading_set(2);
#endif
		return;
	}
	if (active == (int)loading.frame.active)
		return;
	host_load_trace("loading.received", "active=%d", active);
	host_stall_loading(active);
	loading.backend = backend;
	loading.frame.active = active;
	loading.ready = 0;
	loading.frame.ready = 0;
	if (active)
	{
		loading.frame.epoch++;
		loading.frame.serial = 0;
		loading.progress = 0.0f;
		loading.guest_caption = 0;
		memset(loading.costs, 0, sizeof(loading.costs));
		loading.cost_index = 0;
		loading.frame.started_ns = monotonic_nanoseconds();
		loading.next = 0;
		/* The guest waits for this record (xgpu_backend_loading), so the
		first picture is deferred as every later one is: drawn once the
		guest no longer waits, or LOADING_DEFERRED_MOST_NS from now. Drawn
		here, the picture's first build (24 ms of the render thread's) was
		the load's own wait. Until then the display keeps the last frame. */
		loading.drawn = loading.frame.started_ns;
	}
#ifdef HALO_VR
	host_vr_loading_set(active);
#endif
	host_load_trace(active ? "loading.begin" : "loading.end", "epoch=%llu serial=%llu",
		(unsigned long long)loading.frame.epoch, (unsigned long long)loading.frame.serial);
	if (active)
		host_render_stream_loading_service();
	else if (backend->loading)
		backend->loading(backend->context, &loading.frame);
}

/* The state the records leave the backend's draws in, as the decoder plays
them (the definitions, programs and memory, which persist, apart): kept
where display.ambient_occlusion "world"'s walk begins and given again as
it is played a second time (walk_replay). The textures' stages, the vertex
input, immediate mode's other inputs, the draw state as they are; the
targets, the category and the pipeline as last set; the vertex constants
and the previous frame's past them, as the backends keep them
(display.temporal_aa's: the 192 copied there by each record of them once
a MOTION has come, but a render scale's stretch's) */
struct host_render_draw_state
{
	struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	struct host_render_vertex_input input;
	float immediate_attributes[16][4];
	struct xgpu_stream_dynamic_state dynamic;
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	struct xgpu_stream_set_targets targets;
	uint32_t category, pipeline;
	int targets_set, category_set, motion;
	float constants[2 * XGPU_STREAM_PREVIOUS_CONSTANTS][4];
};

struct host_render_decoder
{
	const struct host_render_backend *backend;
	void *context;
	struct xgpu_stream_ring *ring;
	unsigned char *buffer;
	uint32_t size, mask;
	volatile uint8_t *pipeline_states;

	struct host_render_draw_state state;
	/* display.ambient_occlusion "world"'s walk (xgpu_stream.h's
	WORLD_AO_PREPASS replay): being played as the pre-pass's (twins), or
	again as the surfaces' (replaying); its first record's position, and
	the state as it began (start); the record being played's position */
	struct
	{
		int twins, replaying;
		int motion_bootstrap, motion_open;
		uint32_t from;
		struct host_render_draw_state start;
		/* the walks played again, skipped, and those ended without (said once) */
		uint32_t replayed, skipped, single;
	} walk;
	uint32_t position;
	struct xgpu_stream_pipeline_define *pipelines[XGPU_STREAM_PIPELINES];
	struct xgpu_stream_layout_define *layouts[XGPU_STREAM_LAYOUTS];

	/* the records played reached a frame's end */
	int frame_ended;
	/* the frame being ended's input time and the frames' own clock at it
	(FRAME_END's; 0 unknown) */
	uint64_t frame_input, frame_clock;
	int trace_preparing;
	struct { uint64_t count; double seconds, maximum; } trace_operations[XGPU_STREAM_RECORD_TYPES];
};

/* the least size of each type's record */
static const uint32_t record_minimum[XGPU_STREAM_RECORD_TYPES] =
{
	[XGPU_STREAM_LOADING] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_LOADING_OWNED] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_LOADING_ART] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_LOADING_SCENE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_DEV_COMMAND] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_LOADING_PROGRESS] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_LOADING_MODE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_LOADING_CAPTION] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_LOADING_GLYPH] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_BAKE_HOLD] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_BAKE_ASK] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_SKIP] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_INITIALIZE] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_INVALIDATE] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_FLUSH] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_ANTI_ALIASING_PREPARE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_ANTI_ALIAS] = sizeof(struct xgpu_stream_anti_alias),
	[XGPU_STREAM_HDR] = sizeof(struct xgpu_stream_hdr),
	[XGPU_STREAM_TONE_MAP] = sizeof(struct xgpu_stream_tone_map),
	[XGPU_STREAM_PICTURE_POSITION] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_CATEGORY] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_GAMMA] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_COLOR_FILTER] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_SHARP_UPSCALE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_HDR_SDR_CURVE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_HDR_PEAK_NITS] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_HDR_GAMUT] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_PASS_TIMES] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_MOTION] = sizeof(struct xgpu_stream_motion),
	[XGPU_STREAM_RT_SHADOWS] = sizeof(struct xgpu_stream_rt_shadows),
	[XGPU_STREAM_CONTACT_SHADOWS] = sizeof(struct xgpu_stream_rt_shadows),
	[XGPU_STREAM_RT_BOUNCE] = sizeof(struct xgpu_stream_rt_bounce),
	[XGPU_STREAM_LT_LIGHTS] = sizeof(struct xgpu_stream_lt_lights),
	[XGPU_STREAM_LT_INPUTS] = sizeof(struct xgpu_stream_lt_inputs),
	[XGPU_STREAM_FOG] = sizeof(struct xgpu_stream_fog),
	[XGPU_STREAM_VISIBILITY_RAYS] = sizeof(struct xgpu_stream_visibility_rays),
	[XGPU_STREAM_LT_EFFECTS] = sizeof(struct xgpu_stream_lt_effects),
	[XGPU_STREAM_LT_MATERIAL_NAMES] = sizeof(struct xgpu_stream_lt_material_names),
	[XGPU_STREAM_PANINI] = sizeof(struct xgpu_stream_panini),
	[XGPU_STREAM_WORLD_AO_WINDOW] = sizeof(struct xgpu_stream_world_ao_window),
	[XGPU_STREAM_WORLD_AO_FIELD] = sizeof(struct xgpu_stream_world_ao_field),
	[XGPU_STREAM_WORLD_AO_PREPASS] = sizeof(struct xgpu_stream_world_ao_prepass),
	[XGPU_STREAM_WORLD_AO_CASCADES] = sizeof(struct xgpu_stream_world_ao_cascades),
	[XGPU_STREAM_WORLD_AO_MESH] = sizeof(struct xgpu_stream_world_ao_mesh),
	[XGPU_STREAM_MARK_STRING] = sizeof(struct xgpu_stream_mark_string) + XGPU_STREAM_RECORD_ALIGNMENT,
	[XGPU_STREAM_MARK_VIEW] = sizeof(struct xgpu_stream_mark_view),
	[XGPU_STREAM_MARK_OWNER] = sizeof(struct xgpu_stream_mark_owner),
	[XGPU_STREAM_WORLD_AO_INSTANCES] = sizeof(struct xgpu_stream_world_ao_instances),
	[XGPU_STREAM_PIPELINE_STAND_IN] = sizeof(struct xgpu_stream_pipeline_stand_in),
	/* (and its folder's path, at least its NUL) */
	[XGPU_STREAM_SCREENSHOT] = sizeof(struct xgpu_stream_screenshot) + XGPU_STREAM_RECORD_ALIGNMENT,
	[XGPU_STREAM_TARGET_CREATE] = sizeof(struct xgpu_stream_target_create),
	[XGPU_STREAM_TARGET_DELETE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_TARGET_MULTISAMPLE] = sizeof(struct xgpu_stream_target_multisample),
	[XGPU_STREAM_TARGET_RESOLVE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_SET_TARGETS] = sizeof(struct xgpu_stream_set_targets),
	[XGPU_STREAM_CLEAR] = sizeof(struct xgpu_stream_clear),
	[XGPU_STREAM_CLEAR_TARGET] = sizeof(struct xgpu_stream_clear_target),
	[XGPU_STREAM_READ_TARGET] = sizeof(struct xgpu_stream_read_target),
	[XGPU_STREAM_READ_THUMBNAIL] = sizeof(struct xgpu_stream_read_thumbnail),
	[XGPU_STREAM_LT_LEVEL_STARTED] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_SET_TEXTURES] = sizeof(struct xgpu_stream_set_textures),
	[XGPU_STREAM_CONSTANTS] = sizeof(struct xgpu_stream_constants),
	[XGPU_STREAM_VERTEX_PROGRAM] = sizeof(struct xgpu_stream_vertex_program),
	[XGPU_STREAM_VERTEX_LIGHTING] = sizeof(struct xgpu_stream_vertex_lighting),
	[XGPU_STREAM_PIPELINE_DEFINE] = sizeof(struct xgpu_stream_pipeline_define),
	[XGPU_STREAM_PIPELINE] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_DRAW_STATE] = sizeof(struct xgpu_stream_draw_state),
	[XGPU_STREAM_MIRROR_WRITE] = sizeof(struct xgpu_stream_mirror_write),
	[XGPU_STREAM_LAYOUT_DEFINE] = sizeof(struct xgpu_stream_layout_define),
	[XGPU_STREAM_VERTICES] = sizeof(struct xgpu_stream_vertices),
	[XGPU_STREAM_DRAW] = sizeof(struct xgpu_stream_draw),
	[XGPU_STREAM_DRAW_INDICES] = sizeof(struct xgpu_stream_draw_indices),
	[XGPU_STREAM_DRAW_INDEXED] = sizeof(struct xgpu_stream_draw_indexed),
	[XGPU_STREAM_DRAW_IMMEDIATE] = sizeof(struct xgpu_stream_draw_immediate),
	[XGPU_STREAM_VISIBILITY_BEGIN] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_VISIBILITY_END] = sizeof(struct xgpu_stream_visibility_end),
	[XGPU_STREAM_VISIBILITY_FRAME] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_PRESENT] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_FRAME_END] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_DYNAMIC_LIGHTS_PREPARE] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_DYNAMIC_LIGHTS_UPLOAD] = sizeof(struct xgpu_stream_dynamic_lights_upload),
	[XGPU_STREAM_DYNAMIC_LIGHTS_CHANGE] = sizeof(struct xgpu_stream_dynamic_lights_change),
	[XGPU_STREAM_DYNAMIC_LIGHTS_HALOS] = sizeof(struct xgpu_stream_dynamic_lights_halos),
	[XGPU_STREAM_DYNAMIC_LIGHTS_WORLD] = sizeof(struct xgpu_stream_dynamic_lights_world),
	[XGPU_STREAM_VR_SUPPORTED] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_PREPARED] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_GPUS] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_PREPARE] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_VR_INITIALIZE] = sizeof(struct xgpu_stream_reply_record),
	[XGPU_STREAM_VR_EYES] = sizeof(struct xgpu_stream_vr_eyes),
	[XGPU_STREAM_VR_PASS] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_VR_GROUPS_RESET] = sizeof(struct xgpu_stream_record),
	[XGPU_STREAM_VR_TIMING] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_VR_COMPOSE] = sizeof(struct xgpu_stream_vr_frame_record),
	[XGPU_STREAM_VR_SUBMIT] = sizeof(struct xgpu_stream_vr_submit),
	[XGPU_STREAM_VR_STATE] = sizeof(struct xgpu_stream_vr_state),
	[XGPU_STREAM_VR_EYE_TRANSFORMS] = sizeof(struct xgpu_stream_vr_eye_transforms),
	[XGPU_STREAM_VR_SCREEN_CORRECTIONS] = sizeof(struct xgpu_stream_vr_screen_corrections),
	[XGPU_STREAM_VR_SKY] = sizeof(struct xgpu_stream_value),
	[XGPU_STREAM_VR_EYE_FEED] = sizeof(struct xgpu_stream_vr_values) + 7 * sizeof(float),
	[XGPU_STREAM_VR_EYE_TINT] = sizeof(struct xgpu_stream_vr_values) + 3 * sizeof(float),
	[XGPU_STREAM_WORLD_RT_KEYFRAMES] = sizeof(struct xgpu_stream_world_rt_keyframes),
	[XGPU_STREAM_PHOTO_MODE] = sizeof(struct xgpu_stream_photo_mode),
};

struct host_render_decoder *host_render_decoder_new(const struct host_render_backend *backend,
	struct xgpu_stream_ring *ring)
{
	struct host_render_decoder *decoder = calloc(1, sizeof(*decoder));

	if (!decoder)
		return NULL;
	decoder->backend = backend;
	decoder->context = backend->context;
	decoder->ring = ring;
	decoder->buffer = host_pointer(ring->buffer);
	decoder->size = ring->size;
	decoder->mask = ring->size - 1;
	decoder->pipeline_states = host_pointer(ring->pipelines);
	return decoder;
}

void host_render_decoder_free(struct host_render_decoder *decoder)
{
	uint32_t index;

	if (!decoder)
		return;
	for (index = 0; index < XGPU_STREAM_PIPELINES; index++)
		free(decoder->pipelines[index]);
	for (index = 0; index < XGPU_STREAM_LAYOUTS; index++)
		free(decoder->layouts[index]);
	free(decoder);
}

/* data a record names, bytes of it at address: in place anywhere in the
guest's memory, or if in the ring, inside the record */
static int data_inside(const struct host_render_decoder *decoder, const void *record, uint32_t record_size,
	uint32_t address, uint32_t bytes)
{
	uint32_t buffer = decoder->ring->buffer;
	uint32_t start = guest_address(record);

	if (!bytes)
		return 1;
	if (!address)
		return 0;
	if (address - buffer >= decoder->size)
		return address + bytes >= address;
	return address >= start && address - start <= record_size && bytes <= record_size - (address - start);
}

/* HALO_LOADING_SCENE_DUMP=<file>: the main menu's scene as it arrives
(loading_scene.h), for looking at the loading screen without the game */
static void host_loading_scene_dump(const void *data, uint32_t bytes)
{
	static int checked;
	static const char *path;
	FILE *file;

	if (!checked)
	{
		path = getenv("HALO_LOADING_SCENE_DUMP");
		checked = 1;
	}
	if (!path || !*path || !bytes)
		return;
	file = fopen(path, "wb");
	if (!file)
		return;
	fwrite(data, 1, bytes, file);
	fclose(file);
}

static void answer(uint32_t reply, const void *value, size_t size)
{
	if (reply)
		memcpy(host_pointer(reply), value, size);
}

static host_render_screenshot_writer screenshot_writer;

void host_render_stream_set_screenshot_writer(host_render_screenshot_writer writer)
{
	screenshot_writer = writer;
}

static host_render_screenshot_halves_writer screenshot_halves_writer;

void host_render_stream_set_screenshot_halves_writer(host_render_screenshot_halves_writer writer)
{
	screenshot_halves_writer = writer;
}

static host_render_screenshot_later_writer screenshot_later_writer;
static host_render_thumbnail_writer thumbnail_writer;

void host_render_stream_set_thumbnail_writer(host_render_thumbnail_writer writer)
{
	thumbnail_writer = writer;
}

/* XGPU_STREAM_READ_THUMBNAIL: the target's copy begun (read_target_later)
and handed to the host's thread that samples it once the GPU has made it,
which writes done; done written 2 now where there is no backend's later
read or no writer (a replay, Metal: the guest reads the target then) */
static void read_thumbnail(const struct host_render_backend *backend, void *context,
	const struct xgpu_stream_read_thumbnail *read)
{
	uint32_t failed = 2u;

	if (!read->done)
		return;
	if (backend->read_target_later && thumbnail_writer && read->pixels && read->width && read->height &&
		read->samples && read->source_width && read->source_height &&
		(uint64_t)read->width * read->height * 3u <= read->size)
	{
		struct host_render_later_pixels *later = backend->read_target_later(context, read->target,
			read->source_width, read->source_height);

		if (later && thumbnail_writer(later, read->source_width, read->source_height, host_pointer(read->pixels),
			read->width, read->height, read->samples, host_pointer(read->done)))
		{
			return;
		}
	}
	__atomic_store_n((uint32_t *)host_pointer(read->done), failed, __ATOMIC_RELEASE);
}

void host_render_stream_set_screenshot_later_writer(host_render_screenshot_later_writer writer)
{
	screenshot_later_writer = writer;
}

/* XGPU_STREAM_SCREENSHOT: the target read as READ_TARGET reads it, tone
mapped, into the guest's pixels, and written; 1 if written. Where the
backend can, its copy is only begun here (read_target_later): the writer's
thread waits for the GPU, reads it and tone maps it. A 4K display.hdr frame
read back here (66 MB, the GPU waited for and the frame copied) held the
render thread, and the game, which waits for the answer, 43 to 59 ms at each
Save Report. Else display.hdr's back buffer is read as it is and tone
mapped by the writer, on the PNG's thread: tone mapped here, a 4K frame's
held them up to a tenth of a second */
static uint32_t screenshot(const struct host_render_backend *backend, void *context,
	const struct xgpu_stream_screenshot *shot, uint32_t size)
{
	struct xgpu_stream_read_target read;
	uint32_t length = size - (uint32_t)sizeof(*shot), written;
	char *name;

	/* (the folder's path ends within the record) */
	if (!memchr(shot->directory, 0, length) || !shot->directory[0])
		return 0;
	if (!backend->read_target || !screenshot_writer || !shot->pixels || !shot->name || !shot->width || !shot->height ||
		(uint64_t)shot->width * shot->height * 4 > shot->size)
		return 0;
	memset(&read, 0, sizeof(read));
	read.header = XGPU_STREAM_HEADER(XGPU_STREAM_READ_TARGET, sizeof(read));
	read.target = shot->target;
	read.layer = -1;
	read.tone_map = 1;
	read.pixels = shot->pixels;
	read.size = shot->size;
	name = host_pointer(shot->name);
	if (backend->read_target_later && screenshot_later_writer)
	{
		struct host_render_later_pixels *later = backend->read_target_later(context, shot->target, shot->width,
			shot->height);
		int later_written;

		if (later)
		{
			name[0] = 0;
			later_written = screenshot_later_writer(later, shot->width, shot->height, shot->directory, name,
				XGPU_STREAM_SCREENSHOT_NAME);
			name[XGPU_STREAM_SCREENSHOT_NAME - 1] = 0;
			if (later_written >= 0)
				return later_written ? 1 : 0;
			/* (no thread free for it: read now) */
		}
	}
	if (backend->read_target_halves && screenshot_halves_writer)
	{
		uint16_t *halves = NULL;
		int halves_read = backend->read_target_halves(context, shot->target, shot->width, shot->height, &halves);

		if (halves_read > 0)
		{
			name[0] = 0;
			written = screenshot_halves_writer(halves, shot->width, shot->height, shot->directory, name,
				XGPU_STREAM_SCREENSHOT_NAME) ? 1 : 0;
			name[XGPU_STREAM_SCREENSHOT_NAME - 1] = 0;
			return written;
		}
		free(halves);
		if (halves_read == 0)
		{
			snprintf(name, XGPU_STREAM_SCREENSHOT_NAME, "the frame cannot be read");
			return 0;
		}
	}
	if (!backend->read_target(context, &read))
	{
		snprintf(name, XGPU_STREAM_SCREENSHOT_NAME, "the frame cannot be read");
		return 0;
	}
	name[0] = 0;
	written = screenshot_writer(host_pointer(shot->pixels), shot->width, shot->height, shot->directory, name,
		XGPU_STREAM_SCREENSHOT_NAME) ? 1 : 0;
	name[XGPU_STREAM_SCREENSHOT_NAME - 1] = 0;
	return written;
}

#define CALL(name, ...) do { if (backend->name) backend->name(context, __VA_ARGS__); } while (0)
#define CALL0(name) do { if (backend->name) backend->name(context); } while (0)

static int decode_record(struct host_render_decoder *decoder, const unsigned char *start, uint32_t type,
	uint32_t size);

/* ---------- display.ambient_occlusion "world"'s walk played twice
(xgpu_stream.h's WORLD_AO_PREPASS replay; docs/world-ao.md)

The game walks the window's opaque surfaces once. Its records, from the
BEGIN to the END, are played first as the pre-pass's (the backend draws
each draw's twin, as it did the game's own walk of the pre-pass), their
MOTION records left out; the END finds the occlusion; then the same
records are played again, from the state they began with, as the
surfaces'. Played again: the draws and the state they are drawn with, which
the game's second walk sent again before. Not: what the game sent once
(the definitions, the vertex programs, the mirror's writes, uploads), had
already, as it had them before the surfaces' walk. The ring's bytes from the
BEGIN are not released before the END is played: the guest marks the END
to be played again only where it is in the same submit as the BEGIN
(xgpu_stream_encode.c's walk). */

/* a record of the walk played again as the surfaces' */
static int walk_replayed(uint32_t type)
{
	switch (type)
	{
	case XGPU_STREAM_CATEGORY:
	case XGPU_STREAM_SET_TARGETS:
	case XGPU_STREAM_CLEAR:
	case XGPU_STREAM_CLEAR_TARGET:
	case XGPU_STREAM_SET_TEXTURES:
	case XGPU_STREAM_CONSTANTS:
	case XGPU_STREAM_PIPELINE:
	case XGPU_STREAM_PIPELINE_STAND_IN:
	case XGPU_STREAM_DRAW_STATE:
	case XGPU_STREAM_VERTICES:
	case XGPU_STREAM_DRAW:
	case XGPU_STREAM_DRAW_INDICES:
	case XGPU_STREAM_DRAW_INDEXED:
	case XGPU_STREAM_DRAW_IMMEDIATE:
	case XGPU_STREAM_VISIBILITY_BEGIN:
	case XGPU_STREAM_VISIBILITY_END:
	case XGPU_STREAM_MOTION:
		return 1;
	default:
		return 0;
	}
}

/* the vertex constants as a record of them sets them (as the backends do:
the previous frame's past the 192, copied there with them once a MOTION
has come) */
static void constants_kept(struct host_render_draw_state *state, const struct xgpu_stream_constants *record)
{
	uint32_t first = record->first, count = record->count;

	if (first >= XGPU_STREAM_PREVIOUS_CONSTANTS)
	{
		if (count > 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - first)
			count = 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - first;
		memcpy(state->constants[first], record->values, (size_t)count * sizeof(state->constants[0]));
		return;
	}
	if (count > XGPU_STREAM_PREVIOUS_CONSTANTS - first)
		count = XGPU_STREAM_PREVIOUS_CONSTANTS - first;
	if (state->motion)
		memcpy(state->constants[XGPU_STREAM_PREVIOUS_CONSTANTS + first], record->values,
			(size_t)count * sizeof(state->constants[0]));
	memcpy(state->constants[first], record->values, (size_t)count * sizeof(state->constants[0]));
}

/* the walk's records played again, from its first to the END at to, from
the state they began with (given to the backend again first) */
static int walk_replay(struct host_render_decoder *decoder, uint32_t to)
{
	const struct host_render_backend *backend = decoder->backend;
	void *context = decoder->context;
	struct host_render_draw_state *state = &decoder->state;
	uint32_t constants_words[(sizeof(struct xgpu_stream_constants) +
		XGPU_STREAM_PREVIOUS_CONSTANTS * 4 * sizeof(float)) / sizeof(uint32_t)];
	struct xgpu_stream_constants *constants = (struct xgpu_stream_constants *)(void *)constants_words;
	uint32_t position = decoder->walk.from, bank;
	int error = XGPU_STREAM_ERROR_NONE;

	*state = decoder->walk.start;
	if (state->targets_set)
		CALL(set_targets, &state->targets);
	if (state->category_set)
		CALL(category, state->category);
	if (state->pipeline && decoder->pipelines[state->pipeline] && backend->pipeline)
		(void)backend->pipeline(context, state->pipeline, decoder->pipelines[state->pipeline]);
	CALL(set_textures, state->stages);
	/* (this frame's, then the previous frame's where they are apart) */
	for (bank = 0; bank < (state->motion ? 2u : 1u); bank++)
	{
		constants->header = XGPU_STREAM_HEADER(XGPU_STREAM_CONSTANTS, sizeof(constants_words));
		constants->first = bank * XGPU_STREAM_PREVIOUS_CONSTANTS;
		constants->count = XGPU_STREAM_PREVIOUS_CONSTANTS;
		memcpy(constants->values, state->constants[bank * XGPU_STREAM_PREVIOUS_CONSTANTS],
			XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(state->constants[0]));
		CALL(set_constants, constants);
	}
	CALL(draw_state, &state->dynamic, &state->uniforms, state->uniforms_serial);
	if (state->input.layout)
		CALL(set_vertices, &state->input);

	decoder->walk.replaying = 1;
	while (position != to)
	{
		uint32_t offset = position & decoder->mask;
		const unsigned char *start = decoder->buffer + offset;
		uint32_t header = *(const uint32_t *)start;
		uint32_t type = XGPU_STREAM_HEADER_TYPE(header), size = XGPU_STREAM_HEADER_SIZE(header);

		if (type == XGPU_STREAM_SKIP && !size)
			size = decoder->size - offset;
		if (size > to - position || size > decoder->size - offset)
		{
			error = XGPU_STREAM_ERROR_BOUNDS;
			break;
		}
		if (type >= XGPU_STREAM_RECORD_TYPES || size < record_minimum[type] || size % XGPU_STREAM_RECORD_ALIGNMENT)
		{
			error = XGPU_STREAM_ERROR_RECORD;
			break;
		}
		if (walk_replayed(type))
		{
			decoder->position = position;
			error = decode_record(decoder, start, type, size);
			if (error)
				break;
		}
		position += size;
	}
	decoder->walk.replaying = 0;
	decoder->position = to;
	if (!error && !decoder->walk.replayed++)
		host_logf(HOST_LOG_INFO, "render stream: display.ambient_occlusion \"world\"'s walk played twice, as the "
			"pre-pass's and as the surfaces'");
	return error;
}

/* plays one record; 0, or an XGPU_STREAM_ERROR_* */
static int decode_record(struct host_render_decoder *decoder, const unsigned char *start, uint32_t type, uint32_t size)
{
	const struct host_render_backend *backend = decoder->backend;
	void *context = decoder->context;
	const struct xgpu_stream_value *value = (const void *)start;

	switch (type)
	{
	case XGPU_STREAM_LOADING_ART:
		if ((value->value != 0 && value->value != XGPU_STREAM_LOADING_ART_BYTES &&
				value->value != XGPU_STREAM_LOADING_ART_BYTES + XGPU_STREAM_LOADING_ART_SOURCE_BYTES) ||
			size - sizeof(*value) != value->value)
			return XGPU_STREAM_ERROR_RECORD;
		CALL(loading_art, value->value ? start + sizeof(*value) : NULL);
		if (value->value > XGPU_STREAM_LOADING_ART_BYTES)
			CALL(loading_art_source, start + sizeof(*value) + XGPU_STREAM_LOADING_ART_BYTES);
		break;
	case XGPU_STREAM_LOADING_SCENE:
		if (size - sizeof(*value) != value->value)
			return XGPU_STREAM_ERROR_RECORD;
		host_loading_scene_dump(start + sizeof(*value), value->value);
		CALL(loading_scene, start + sizeof(*value), value->value);
		break;
	case XGPU_STREAM_DEV_COMMAND:
		if (value->value > size - sizeof(*value) || value->value > XGPU_STREAM_DEV_COMMAND_MOST)
			return XGPU_STREAM_ERROR_RECORD;
		CALL(dev_command, (const char *)(start + sizeof(*value)), value->value);
		break;
	case XGPU_STREAM_LOADING_PROGRESS:
	{
		float progress;

		memcpy(&progress, &value->value, sizeof(progress));
		host_load_trace("loading.progress", "progress=%.3f", (double)progress);
		if (progress == progress)
			loading.progress = progress < 0.0f ? 0.0f : progress > 1.0f ? 1.0f : progress;
		CALL(loading_progress, progress);
		break;
	}
	case XGPU_STREAM_LOADING_MODE:
		if (value->value > 1)
			return XGPU_STREAM_ERROR_RECORD;
		CALL(loading_mode, (int)value->value);
		break;
	case XGPU_STREAM_LOADING_CAPTION:
	{
		uint32_t extent[2] = { 0, 0 };

		/* (the record padded to its alignment: a line of any width) */
		if (value->value > size - sizeof(*value) || size - sizeof(*value) - value->value >= XGPU_STREAM_RECORD_ALIGNMENT ||
			(value->value && value->value < sizeof(extent)))
			return XGPU_STREAM_ERROR_RECORD;
		if (value->value)
		{
			memcpy(extent, start + sizeof(*value), sizeof(extent));
			if (!extent[0] || !extent[1] || extent[0] > 8192 || extent[1] > 512 ||
				(uint64_t)extent[0] * extent[1] != value->value - sizeof(extent))
				return XGPU_STREAM_ERROR_RECORD;
		}
		loading.guest_caption = value->value ? 1 : 0;
		CALL(loading_caption, value->value ? start + sizeof(*value) + sizeof(extent) : NULL, extent[0], extent[1]);
		break;
	}
	case XGPU_STREAM_LOADING_GLYPH:
	{
		uint32_t head[3];

		/* (the record padded to its alignment: a piece of any width) */
		if (value->value < sizeof(head) || value->value > size - sizeof(*value) ||
			size - sizeof(*value) - value->value >= XGPU_STREAM_RECORD_ALIGNMENT)
		{
			return XGPU_STREAM_ERROR_RECORD;
		}
		memcpy(head, start + sizeof(*value), sizeof(head));
		if (head[0] >= XGPU_STREAM_GLYPHS || !head[1] || !head[2] || head[1] > 8192 || head[2] > 256 ||
			(uint64_t)head[1] * head[2] != value->value - sizeof(head))
		{
			return XGPU_STREAM_ERROR_RECORD;
		}
		preparation_caption_piece(head[0], start + sizeof(*value) + sizeof(head), head[1], head[2]);
		break;
	}
	case XGPU_STREAM_BAKE_HOLD:
	case XGPU_STREAM_BAKE_ASK:
	{
		uint32_t hold = backend->bake_hold ? backend->bake_hold(context, type == XGPU_STREAM_BAKE_HOLD) : 0u;

		answer(((const struct xgpu_stream_reply_record *)start)->reply, &hold, sizeof(hold));
		break;
	}
	case XGPU_STREAM_LOADING_OWNED:
	{
		uint32_t owned = host_render_stream_loading_holds() && backend->loading_owned &&
			backend->loading_owned(context);

		answer(((const struct xgpu_stream_reply_record *)start)->reply, &owned, sizeof(owned));
		break;
	}
	case XGPU_STREAM_LOADING:
		if (value->value > 2)
			return XGPU_STREAM_ERROR_RECORD;
		loading_set(backend, (int)((const struct xgpu_stream_value *)start)->value);
		break;
	case XGPU_STREAM_SKIP:
		break;
	case XGPU_STREAM_INITIALIZE:
	{
		struct xgpu_stream_capabilities capabilities;

		memset(&capabilities, 0, sizeof(capabilities));
		CALL(initialize, &capabilities);
		answer(((const struct xgpu_stream_reply_record *)start)->reply, &capabilities, sizeof(capabilities));
		break;
	}
	case XGPU_STREAM_INVALIDATE:
		CALL0(invalidate);
		break;
	case XGPU_STREAM_FLUSH:
		CALL0(flush);
		break;
	case XGPU_STREAM_ANTI_ALIASING_PREPARE:
		CALL(anti_aliasing_prepare, value->value);
		break;
	case XGPU_STREAM_ANTI_ALIAS:
		CALL(anti_alias, (const void *)start);
		break;
	case XGPU_STREAM_HDR:
		CALL(hdr, (const void *)start);
		break;
	case XGPU_STREAM_TONE_MAP:
		CALL(tone_map, (const void *)start);
		break;
	case XGPU_STREAM_PICTURE_POSITION:
		CALL(picture_top, value->value);
		break;
	case XGPU_STREAM_GAMMA:
		CALL(gamma, value->value);
		break;
	case XGPU_STREAM_COLOR_FILTER:
		CALL(color_filter, value->value);
		break;
	case XGPU_STREAM_SHARP_UPSCALE:
		CALL(sharp_upscale, value->value);
		break;
	case XGPU_STREAM_HDR_SDR_CURVE:
		CALL(hdr_sdr_curve, value->value);
		break;
	case XGPU_STREAM_HDR_PEAK_NITS:
		CALL(hdr_peak_nits, value->value);
		break;
	case XGPU_STREAM_HDR_GAMUT:
		CALL(hdr_gamut, value->value);
		break;
	case XGPU_STREAM_PASS_TIMES:
		CALL(pass_times, value->value);
		break;
	/* (debug.render_marks: the replay's, which reads them from its
	recording; nothing to play) */
	case XGPU_STREAM_MARK_STRING:
	case XGPU_STREAM_MARK_VIEW:
	case XGPU_STREAM_MARK_OWNER:
		break;
	case XGPU_STREAM_CATEGORY:
		decoder->state.category = value->value;
		decoder->state.category_set = 1;
		CALL(category, value->value);
		break;
	case XGPU_STREAM_PANINI:
		CALL(panini, (const void *)start);
		break;
	case XGPU_STREAM_WORLD_AO_WINDOW:
		CALL(world_ao_window, (const void *)start);
		break;
	case XGPU_STREAM_WORLD_AO_FIELD:
	{
		const struct xgpu_stream_world_ao_field *field = (const void *)start;

		if (field->width && (field->part > XGPU_STREAM_WORLD_AO_OBJECTS || field->z_count > field->depth ||
			field->z_first > field->depth - field->z_count ||
			(uint64_t)field->width * field->height * field->z_count * XGPU_STREAM_WORLD_AO_TEXEL(field->part) !=
			field->size ||
			!data_inside(decoder, start, size, field->data, field->size)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(world_ao_field, field);
		break;
	}
	case XGPU_STREAM_MOTION:
	{
		const struct xgpu_stream_motion *motion = (const void *)start;
		struct xgpu_temporal_pass upscale;

		if (motion->phase > XGPU_MOTION_UPSCALE)
			return XGPU_STREAM_ERROR_BOUNDS;
		/* (none in the walk played as the pre-pass's) */
		if (decoder->walk.twins)
		{
			if (motion->phase == XGPU_MOTION_OBJECTS_BEGIN)
			{
				decoder->walk.motion_open = 1;
				if (!decoder->state.motion)
					decoder->walk.motion_bootstrap = 1;
			}
			else if (motion->phase == XGPU_MOTION_OBJECTS_END)
			{
				decoder->walk.motion_open = 0;
			}
			else
			{
				decoder->walk.motion_bootstrap = 1;
			}
			break;
		}
		/* (the previous frame's constants this frame's, from the first but
		a render scale's stretch's, as the backends keep them) */
		memcpy(&upscale, &motion->pass, sizeof(upscale));
		if (!(motion->phase == XGPU_MOTION_UPSCALE && upscale.technique == 0))
		{
			if (!decoder->state.motion)
				memcpy(decoder->state.constants[XGPU_STREAM_PREVIOUS_CONSTANTS], decoder->state.constants[0],
					XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(decoder->state.constants[0]));
			decoder->state.motion = 1;
		}
		CALL(motion, motion);
		break;
	}
	case XGPU_STREAM_RT_SHADOWS:
	case XGPU_STREAM_CONTACT_SHADOWS:
	{
		const struct xgpu_stream_rt_shadows *shadows = (const void *)start;

		if (shadows->count < 0 || shadows->count > XGPU_STREAM_RT_SHADOWS_CASTERS ||
			(uint32_t)shadows->count * sizeof(shadows->casters[0]) > size - sizeof(*shadows))
			return XGPU_STREAM_ERROR_RECORD;
		if (type == XGPU_STREAM_RT_SHADOWS)
			CALL(rt_shadows, shadows);
		else
			CALL(contact_shadows, shadows);
		break;
	}
	case XGPU_STREAM_RT_BOUNCE:
	{
		const struct xgpu_stream_rt_bounce *bounce = (const void *)start;

		if (bounce->count < 0 || bounce->count > XGPU_STREAM_RT_BOUNCE_LIGHTS)
			return XGPU_STREAM_ERROR_RECORD;
		CALL(rt_bounce, bounce);
		break;
	}
	case XGPU_STREAM_LT_LIGHTS:
	{
		const struct xgpu_stream_lt_lights *list = (const void *)start;

		/* (window -1, no lights: the pass turned off; -2, none: on, its
		lists to come) */
		if (list->count > XGPU_STREAM_LT_LIGHTS_MAXIMUM || list->window < -2 || list->window > 3 ||
			(list->window < 0 && list->count) ||
			(list->count && !data_inside(decoder, start, size, list->lights,
				list->count * (uint32_t)sizeof(struct xgpu_stream_lt_light))))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(lt_lights, list);
		break;
	}
	case XGPU_STREAM_LT_LEVEL_STARTED:
		CALL(lt_level_started, ((const struct xgpu_stream_value *)start)->value != 0);
		break;
	case XGPU_STREAM_FOG:
		CALL(fog, (const void *)start);
		break;
	case XGPU_STREAM_LT_INPUTS:
	{
		const struct xgpu_stream_lt_inputs *inputs = (const void *)start;

		if (!inputs->bytes || inputs->bytes > XGPU_STREAM_LT_INPUTS_MOST || inputs->window < 0 || inputs->window > 3 ||
			!data_inside(decoder, start, size, inputs->inputs, inputs->bytes))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(lt_inputs, inputs);
		break;
	}
	case XGPU_STREAM_WORLD_AO_PREPASS:
	{
		const struct xgpu_stream_world_ao_prepass *prepass = (const void *)start;

		if (prepass->phase > XGPU_WORLD_AO_PREPASS_TWINS)
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(world_ao_prepass, prepass);
		/* (the window's walk, played twice: walk_replay) */
		if (prepass->phase == XGPU_WORLD_AO_PREPASS_BEGIN && prepass->replay)
		{
			decoder->walk.twins = 1;
			decoder->walk.motion_bootstrap = 0;
			decoder->walk.motion_open = 0;
			decoder->walk.from = decoder->position + size;
			decoder->walk.start = decoder->state;
		}
		else if (decoder->walk.twins)
		{
			decoder->walk.twins = 0;
			if (prepass->phase == XGPU_WORLD_AO_PREPASS_END && prepass->replay)
			{
				if (!decoder->walk.motion_bootstrap && !decoder->walk.motion_open &&
					backend->world_ao_walk_skip && backend->world_ao_walk_skip(context))
				{
					if (!decoder->walk.skipped++)
						host_logf(HOST_LOG_INFO, "render stream: display.ambient_occlusion \"world\"'s walk "
							"skipped second pass (direct depth + compose)");
					break;
				}
				return walk_replay(decoder, decoder->position);
			}
			if (!decoder->walk.single++)
				host_logf(HOST_LOG_INFO, "render stream: display.ambient_occlusion \"world\"'s walk handed over "
					"in parts: walked again by the game");
		}
		break;
	}
	case XGPU_STREAM_WORLD_AO_CASCADES:
	{
		const struct xgpu_stream_world_ao_cascades *box = (const void *)start;

		if (box->width && (box->x >= XGPU_STREAM_WORLD_AO_CASCADES_SIDE ||
			box->width > XGPU_STREAM_WORLD_AO_CASCADES_SIDE - box->x || box->y >= XGPU_STREAM_WORLD_AO_CASCADES_SIDE ||
			box->height > XGPU_STREAM_WORLD_AO_CASCADES_SIDE - box->y || box->z >= XGPU_STREAM_WORLD_AO_CASCADES_DEPTH ||
			box->depth > XGPU_STREAM_WORLD_AO_CASCADES_DEPTH - box->z || !box->height || !box->depth ||
			(uint64_t)box->width * box->height * box->depth * 2u != box->size ||
			!data_inside(decoder, start, size, box->data, box->size)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(world_ao_cascades, box);
		break;
	}
	case XGPU_STREAM_WORLD_AO_MESH:
	{
		const struct xgpu_stream_world_ao_mesh *mesh = (const void *)start;

		/* (id 0's own kinds: the textures' slots, the poses, the
		materials' evaluations and animated values, the instances' colours
		and moves, the glows, the facts, the water wakes, the weather, the
		volumetric blasts) */
		int whole_map = mesh->kind == XGPU_WORLD_AO_MESH_TEXTURES || mesh->kind == XGPU_WORLD_AO_MESH_POSES ||
			mesh->kind == XGPU_WORLD_AO_MESH_MATERIALS || mesh->kind == XGPU_WORLD_AO_MESH_MATERIAL_FRAME ||
			mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_COLOURS || mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_MOVES ||
			mesh->kind == XGPU_WORLD_AO_MESH_GLOWS || mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_FACTS ||
			mesh->kind == XGPU_WORLD_AO_MESH_TEXTURE_FACTS || mesh->kind == XGPU_WORLD_AO_MESH_WATER_WAKES ||
			mesh->kind == XGPU_WORLD_AO_MESH_WEATHER || mesh->kind == XGPU_WORLD_AO_MESH_BLASTS ||
			mesh->kind == XGPU_WORLD_AO_MESH_CLUSTER_PVS || mesh->kind == XGPU_WORLD_AO_MESH_VOL_EFFECTS ||
			mesh->kind == XGPU_WORLD_AO_MESH_SKY_ATMO || mesh->kind == XGPU_WORLD_AO_MESH_BLOOD_DECALS ||
			mesh->kind == XGPU_WORLD_AO_MESH_SIM_AGENTS;

		if (mesh->id >= XGPU_STREAM_WORLD_AO_MESHES || mesh->count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES ||
			(!mesh->id && !whole_map && (mesh->count || mesh->kind != XGPU_WORLD_AO_MESH_TRIANGLES)) ||
			(mesh->id && whole_map) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_MATERIALS && (mesh->count > XGPU_WORLD_RT_MATERIALS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_material_eval) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_MATERIAL_FRAME && (mesh->count > XGPU_WORLD_RT_MATERIALS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_material_frame) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_COLOURS && (mesh->count > 2u * XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM +
				3u * XGPU_WORLD_RT_INSTANCE_COLOUR_ENTRIES || (uint64_t)mesh->count * 4u != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_TRIANGLES && (uint64_t)mesh->count * 36u != mesh->size) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_RELEASE && (mesh->count || mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_TEXTURES &&
				(mesh->count > XGPU_WORLD_RT_TEXTURES || (uint64_t)mesh->count * sizeof(struct xgpu_world_rt_texture) !=
					mesh->size)) ||
			((mesh->kind == XGPU_WORLD_AO_MESH_INDEXED || mesh->kind == XGPU_WORLD_AO_MESH_SKINNED) &&
				mesh->size < sizeof(struct xgpu_world_rt_mesh)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_POSES &&
				(mesh->count > XGPU_WORLD_RT_POSES || (uint64_t)mesh->count * sizeof(struct xgpu_world_rt_pose) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_MOVES && (mesh->count > XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_ao_instance_move) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_GLOWS && (mesh->count > XGPU_WORLD_RT_GLOWS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_glow) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_FACTS && (mesh->count > XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM ||
				(uint64_t)mesh->count * 8u != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_TEXTURE_FACTS && (mesh->count > XGPU_WORLD_RT_TEXTURES ||
				(uint64_t)mesh->count * 8u != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_WATER_WAKES && (mesh->count > XGPU_WORLD_RT_WATER_WAKES ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_water_wake) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_WEATHER && (mesh->count > 1u ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_weather) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_BLASTS && (mesh->count > XGPU_WORLD_RT_BLASTS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_blast) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_CLUSTER_PVS && (mesh->count > XGPU_WORLD_RT_CLUSTER_PVS_MAX_WORDS ||
				(uint64_t)mesh->count * 4u != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_SKINNED_PARTS && (mesh->count > XGPU_WORLD_RT_SKINNED_PARTS_MAX ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_skinned_part) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_VOL_EFFECTS && (mesh->count > XGPU_WORLD_RT_VOL_EFFECTS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_vol_effect) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_SKY_ATMO && (mesh->count > 1u ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_sky_atmo) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_BLOOD_DECALS && (mesh->count > XGPU_WORLD_RT_BLOOD_DECALS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_blood_decal) != mesh->size)) ||
			(mesh->kind == XGPU_WORLD_AO_MESH_SIM_AGENTS && (mesh->count > XGPU_WORLD_RT_SIM_AGENTS ||
				(uint64_t)mesh->count * sizeof(struct xgpu_world_rt_sim_agent) != mesh->size)) ||
			mesh->kind > XGPU_WORLD_AO_MESH_SIM_AGENTS ||
			(mesh->size && !data_inside(decoder, start, size, mesh->data, mesh->size)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(world_ao_mesh, mesh);
		break;
	}
	case XGPU_STREAM_WORLD_AO_INSTANCES:
	{
		const struct xgpu_stream_world_ao_instances *instances = (const void *)start;

		/* (each instance's mesh and owner checked by the backend, which
		leaves out one it has not) */
		if (instances->count > XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM ||
			(uint64_t)instances->count * sizeof(struct xgpu_world_ao_instance) != instances->size ||
			(instances->size && !data_inside(decoder, start, size, instances->data, instances->size)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(world_ao_instances, instances);
		break;
	}
	case XGPU_STREAM_WORLD_RT_KEYFRAMES:
	{
		const struct xgpu_stream_world_rt_keyframes *kf = (const void *)start;
		uint64_t expected;

		if (kf->count > XGPU_WORLD_RT_POSES ||
			kf->trs_count > XGPU_WORLD_RT_POSES * XGPU_WORLD_RT_POSE_NODES * 2u)
			return XGPU_STREAM_ERROR_BOUNDS;
		expected = (uint64_t)kf->count * sizeof(struct xgpu_world_rt_keyframe_header) +
			(uint64_t)kf->trs_count * sizeof(struct xgpu_world_rt_trs);
		if (expected != kf->size ||
			(kf->size && !data_inside(decoder, start, size, kf->data, kf->size)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(world_rt_keyframes, kf);
		break;
	}
	case XGPU_STREAM_PHOTO_MODE:
		CALL(photo_mode, (const void *)start);
		break;
	case XGPU_STREAM_TARGET_CREATE:
		CALL(target_create, (const void *)start);
		break;
	case XGPU_STREAM_TARGET_DELETE:
		CALL(target_delete, value->value);
		break;
	case XGPU_STREAM_TARGET_MULTISAMPLE:
		CALL(target_multisample, (const void *)start);
		break;
	case XGPU_STREAM_TARGET_RESOLVE:
		CALL(target_resolve, value->value);
		break;
	case XGPU_STREAM_SET_TARGETS:
		memcpy(&decoder->state.targets, start, sizeof(decoder->state.targets));
		decoder->state.targets_set = 1;
		CALL(set_targets, (const void *)start);
		break;
	case XGPU_STREAM_CLEAR:
	{
		const struct xgpu_stream_clear *clear = (const void *)start;

		if (clear->count > (size - sizeof(*clear)) / sizeof(clear->rectangles[0]))
			return XGPU_STREAM_ERROR_RECORD;
		CALL(clear, clear);
		break;
	}
	case XGPU_STREAM_CLEAR_TARGET:
		CALL(clear_target, (const void *)start);
		break;
	case XGPU_STREAM_READ_TARGET:
	{
		const struct xgpu_stream_read_target *read = (const void *)start;
		uint32_t written = 0;

		if (backend->read_target && read->pixels && read->size)
			written = backend->read_target(context, read) ? 1 : 0;
		answer(read->reply, &written, sizeof(written));
		break;
	}
	case XGPU_STREAM_READ_THUMBNAIL:
		read_thumbnail(backend, context, (const void *)start);
		break;
	case XGPU_STREAM_SCREENSHOT:
	{
		const struct xgpu_stream_screenshot *shot = (const void *)start;
		uint32_t written = screenshot(backend, context, shot, size);

		answer(shot->reply, &written, sizeof(written));
		break;
	}
	case XGPU_STREAM_SET_TEXTURES:
	{
		const struct xgpu_stream_set_textures *textures = (const void *)start;
		const unsigned char *place = (const unsigned char *)(textures + 1);
		const unsigned char *end = start + size;
		int stage;

		for (stage = 0; stage < XGPU_STREAM_TEXTURE_STAGES; stage++)
		{
			struct host_render_texture_stage *to = &decoder->state.stages[stage];
			uint32_t level_bytes;

			if (!(textures->changed & (1u << stage)))
				continue;
			if ((size_t)(end - place) < sizeof(to->stage))
				return XGPU_STREAM_ERROR_RECORD;
			memcpy(&to->stage, place, sizeof(to->stage));
			place += sizeof(to->stage);
			if (to->stage.level_count > XGPU_STREAM_MIP_LEVELS)
				return XGPU_STREAM_ERROR_RECORD;
			level_bytes = to->stage.level_count * sizeof(to->levels[0]);
			if ((size_t)(end - place) < level_bytes)
				return XGPU_STREAM_ERROR_RECORD;
			memset(to->levels, 0, sizeof(to->levels));
			memcpy(to->levels, place, level_bytes);
			place += level_bytes;
		}
		CALL(set_textures, decoder->state.stages);
		break;
	}
	case XGPU_STREAM_CONSTANTS:
	{
		const struct xgpu_stream_constants *constants = (const void *)start;

		if (constants->count > (size - sizeof(*constants)) / sizeof(constants->values[0]) ||
			constants->first > 2 * XGPU_STREAM_PREVIOUS_CONSTANTS ||
			constants->count > 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - constants->first)
			return XGPU_STREAM_ERROR_RECORD;
		constants_kept(&decoder->state, constants);
		CALL(set_constants, constants);
		break;
	}
	case XGPU_STREAM_VERTEX_PROGRAM:
	{
		const struct xgpu_stream_vertex_program *program = (const void *)start;

		if (program->instruction_count > XGPU_STREAM_VERTEX_PROGRAM_MAXIMUM ||
			program->instruction_count > (size - sizeof(*program)) / XGPU_STREAM_VERTEX_INSTRUCTION_SIZE)
			return XGPU_STREAM_ERROR_RECORD;
		CALL(vertex_program, program);
		break;
	}
	case XGPU_STREAM_VERTEX_LIGHTING:
		CALL(vertex_lighting, (const void *)start);
		break;
	case XGPU_STREAM_PIPELINE_DEFINE:
	{
		const struct xgpu_stream_pipeline_define *define = (const void *)start;
		struct xgpu_stream_pipeline_define **slot;

		if (!define->id || define->id >= XGPU_STREAM_PIPELINES)
			return XGPU_STREAM_ERROR_ID;
		slot = &decoder->pipelines[define->id];
		if (!*slot && !(*slot = malloc(sizeof(**slot))))
			return XGPU_STREAM_ERROR_ID;
		memcpy(*slot, define, sizeof(**slot));
		__atomic_store_n(&decoder->pipeline_states[define->id], XGPU_STREAM_PIPELINE_UNKNOWN, __ATOMIC_RELAXED);
		CALL(pipeline_define, *slot);
		break;
	}
	case XGPU_STREAM_PIPELINE:
	{
		uint32_t id = value->value;
		int made = 1;

		if (!id || id >= XGPU_STREAM_PIPELINES || !decoder->pipelines[id])
			return XGPU_STREAM_ERROR_ID;
		decoder->state.pipeline = id;
		if (backend->pipeline)
			made = backend->pipeline(context, id, decoder->pipelines[id]);
		if (__atomic_load_n(&decoder->pipeline_states[id], __ATOMIC_RELAXED) == XGPU_STREAM_PIPELINE_UNKNOWN)
			__atomic_store_n(&decoder->pipeline_states[id], made ? XGPU_STREAM_PIPELINE_MADE : XGPU_STREAM_PIPELINE_FAILED,
				__ATOMIC_RELAXED);
		break;
	}
	case XGPU_STREAM_PIPELINE_STAND_IN:
	{
		const struct xgpu_stream_pipeline_stand_in *stand_in = (const void *)start;

		if (!stand_in->id || stand_in->id >= XGPU_STREAM_PIPELINES || !decoder->pipelines[stand_in->id] ||
			stand_in->stand_in >= XGPU_STREAM_PIPELINES || (stand_in->stand_in && !decoder->pipelines[stand_in->stand_in]))
			return XGPU_STREAM_ERROR_ID;
		CALL(pipeline_stand_in, stand_in->id, stand_in->stand_in,
			stand_in->stand_in ? decoder->pipelines[stand_in->stand_in] : NULL);
		break;
	}
	case XGPU_STREAM_DRAW_STATE:
	{
		const struct xgpu_stream_draw_state *state = (const void *)start;
		const unsigned char *place = (const unsigned char *)(state + 1);
		unsigned char *uniforms = (unsigned char *)&decoder->state.uniforms;
		uint32_t pieces = (uint32_t)__builtin_popcount(state->pieces[0]) + (uint32_t)__builtin_popcount(state->pieces[1]);
		uint32_t needed = sizeof(*state) + (state->parts & XGPU_STREAM_DRAW_DYNAMIC ? sizeof(decoder->state.dynamic) : 0) +
			pieces * 16;
		uint32_t piece;

		if (needed > size || (XGPU_STREAM_UNIFORM_PIECES < 64 && state->pieces[1] >> (XGPU_STREAM_UNIFORM_PIECES - 32)))
			return XGPU_STREAM_ERROR_RECORD;
		if (state->parts & XGPU_STREAM_DRAW_DYNAMIC)
		{
			memcpy(&decoder->state.dynamic, place, sizeof(decoder->state.dynamic));
			place += sizeof(decoder->state.dynamic);
		}
		for (piece = 0; piece < XGPU_STREAM_UNIFORM_PIECES; piece++)
		{
			uint32_t offset = piece * 16;

			if (!(state->pieces[piece / 32] & (1u << (piece % 32))))
				continue;
			memcpy(uniforms + offset, place, sizeof(decoder->state.uniforms) - offset < 16 ? sizeof(decoder->state.uniforms) - offset : 16);
			place += 16;
		}
		if (state->parts & XGPU_STREAM_DRAW_UNIFORMS)
			decoder->state.uniforms_serial = state->uniforms_serial;
		CALL(draw_state, &decoder->state.dynamic, &decoder->state.uniforms, decoder->state.uniforms_serial);
		break;
	}
	case XGPU_STREAM_MIRROR_WRITE:
	{
		const struct xgpu_stream_mirror_write *write = (const void *)start;

		if (!data_inside(decoder, start, size, write->data, write->size))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(mirror_write, write);
		break;
	}
	case XGPU_STREAM_LAYOUT_DEFINE:
	{
		const struct xgpu_stream_layout_define *define = (const void *)start;
		struct xgpu_stream_layout_define **slot;

		if (!define->id || define->id >= XGPU_STREAM_LAYOUTS)
			return XGPU_STREAM_ERROR_ID;
		if (define->element_count > 16 ||
			define->element_count > (size - sizeof(*define)) / sizeof(define->elements[0]))
			return XGPU_STREAM_ERROR_RECORD;
		slot = &decoder->layouts[define->id];
		if (!*slot && !(*slot = malloc(sizeof(**slot) + 16 * sizeof(define->elements[0]))))
			return XGPU_STREAM_ERROR_ID;
		memcpy(*slot, define, sizeof(*define) + define->element_count * sizeof(define->elements[0]));
		break;
	}
	case XGPU_STREAM_VERTICES:
	{
		const struct xgpu_stream_vertices *vertices = (const void *)start;
		const struct xgpu_stream_vertex_stream *streams = (const void *)(vertices + 1);
		struct host_render_vertex_input *input = &decoder->state.input;
		uint32_t stream_count = (uint32_t)__builtin_popcount(vertices->streams);
		uint32_t attribute_count = (uint32_t)__builtin_popcount(vertices->attributes);
		const float (*values)[4];
		uint32_t bits;

		if (!vertices->layout || vertices->layout >= XGPU_STREAM_LAYOUTS || !decoder->layouts[vertices->layout])
			return XGPU_STREAM_ERROR_ID;
		if (sizeof(*vertices) + stream_count * sizeof(*streams) + attribute_count * 16 > size)
			return XGPU_STREAM_ERROR_RECORD;
		input->layout = decoder->layouts[vertices->layout];
		/* Draws usually bind a single stream. Clear the slots that disappeared
		and apply only the wire records that follow, in register order. */
		for (bits = input->present & ~vertices->streams; bits; bits &= bits - 1u)
			memset(&input->streams[__builtin_ctz(bits)], 0, sizeof(input->streams[0]));
		input->present = vertices->streams;
		for (bits = vertices->streams; bits; bits &= bits - 1u)
		{
			if (streams->segment < 0 && !data_inside(decoder, start, size, streams->data, streams->bytes))
				return XGPU_STREAM_ERROR_BOUNDS;
			input->streams[__builtin_ctz(bits)] = *streams++;
		}
		values = (const void *)streams;
		for (bits = vertices->attributes; bits; bits &= bits - 1u)
			memcpy(input->attributes[__builtin_ctz(bits)], *values++, sizeof(input->attributes[0]));
		CALL(set_vertices, input);
		break;
	}
	case XGPU_STREAM_DRAW:
		CALL(draw, (const void *)start);
		break;
	case XGPU_STREAM_DRAW_INDICES:
	{
		const struct xgpu_stream_draw_indices *draw = (const void *)start;

		if (draw->count > 0x7fffffffu || !data_inside(decoder, start, size, draw->indices, draw->count * 2))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(draw_indices, draw);
		break;
	}
	case XGPU_STREAM_DRAW_INDEXED:
	{
		const struct xgpu_stream_draw_indexed *draw = (const void *)start;

		if (draw->segment < 0 &&
			(draw->count > 0x7fffffffu || !data_inside(decoder, start, size, draw->indices, draw->count * 2)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(draw_indexed, draw);
		break;
	}
	case XGPU_STREAM_DRAW_IMMEDIATE:
	{
		const struct xgpu_stream_draw_immediate *draw = (const void *)start;
		const float (*values)[4] = (const void *)(draw + 1);
		uint64_t vertex_bytes = (uint64_t)draw->count * (uint32_t)__builtin_popcount(draw->written) * 16;
		int reg;

		if (sizeof(*draw) + (uint32_t)__builtin_popcount(draw->attributes) * 16 > size)
			return XGPU_STREAM_ERROR_RECORD;
		if (vertex_bytes > 0xffffffffu || !data_inside(decoder, start, size, draw->vertices, (uint32_t)vertex_bytes) ||
			draw->index_count > 0x7fffffffu || !data_inside(decoder, start, size, draw->indices, draw->index_count * 2))
			return XGPU_STREAM_ERROR_BOUNDS;
		for (reg = 0; reg < 16; reg++)
		{
			if (draw->attributes & (1u << reg))
				memcpy(decoder->state.immediate_attributes[reg], *values++, 16);
		}
		CALL(draw_immediate, draw, (const float (*)[4])decoder->state.immediate_attributes);
		break;
	}
	case XGPU_STREAM_VISIBILITY_BEGIN:
		CALL0(visibility_begin);
		break;
	case XGPU_STREAM_VISIBILITY_END:
		if (((const struct xgpu_stream_visibility_end *)start)->slot >= XGPU_STREAM_VISIBILITY_SLOTS)
			return XGPU_STREAM_ERROR_ID;
		CALL(visibility_end, (const void *)start);
		break;
	case XGPU_STREAM_VISIBILITY_RAYS:
	{
		const struct xgpu_stream_visibility_rays *rays = (const void *)start;

		if (rays->slot >= XGPU_STREAM_VISIBILITY_SLOTS || !rays->width || !rays->height ||
			(uint64_t)rays->width * rays->height > XGPU_STREAM_VISIBILITY_RAYS_MOST)
			return XGPU_STREAM_ERROR_ID;
		CALL(visibility_rays, rays);
		break;
	}
	case XGPU_STREAM_LT_EFFECTS:
	{
		const struct xgpu_stream_lt_effects *effects = (const void *)start;

		if (!effects->count || effects->count > XGPU_STREAM_LT_EFFECTS_MOST ||
			(uint64_t)effects->count * sizeof(struct xgpu_lt_effect) != effects->size ||
			!data_inside(decoder, start, size, effects->data, effects->size))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(lt_effects, effects);
		break;
	}
	case XGPU_STREAM_LT_MATERIAL_NAMES:
	{
		const struct xgpu_stream_lt_material_names *names = (const void *)start;

		if (names->count > XGPU_STREAM_LT_MATERIAL_NAMES_MOST ||
			(uint64_t)names->count * sizeof(struct xgpu_lt_material_name) != names->size ||
			!data_inside(decoder, start, size, names->data, names->size))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(lt_material_names, names);
		break;
	}
	case XGPU_STREAM_VISIBILITY_FRAME:
		CALL0(visibility_frame);
		break;
	case XGPU_STREAM_PRESENT:
		CALL(present, value->value);
		break;
	case XGPU_STREAM_FRAME_END:
		decoder->frame_input = 0;
		decoder->frame_clock = 0;
		if (size >= offsetof(struct xgpu_stream_frame_end, clock_low))
		{
			const struct xgpu_stream_frame_end *end = (const void *)start;

			decoder->frame_input = (uint64_t)end->input_high << 32 | end->input_low;
			if (size >= sizeof(struct xgpu_stream_frame_end))
				decoder->frame_clock = (uint64_t)end->clock_high << 32 | end->clock_low;
		}
		CALL0(frame_end);
		decoder->frame_ended = 1;
		break;
	case XGPU_STREAM_DYNAMIC_LIGHTS_PREPARE:
		if (backend->dynamic_lights_prepare)
			backend->dynamic_lights_prepare(context);
		break;
	case XGPU_STREAM_DYNAMIC_LIGHTS_UPLOAD:
	{
		const struct xgpu_stream_dynamic_lights_upload *upload = (const void *)start;

		if (upload->count > XGPU_STREAM_DYNAMIC_LIGHTS_MAXIMUM ||
			!data_inside(decoder, start, size, upload->cells, upload->size))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(dynamic_lights_upload, upload);
		break;
	}
	case XGPU_STREAM_DYNAMIC_LIGHTS_CHANGE:
	{
		const struct xgpu_stream_dynamic_lights_change *change = (const void *)start;

		if (change->count > XGPU_STREAM_DYNAMIC_LIGHTS_MAXIMUM || (change->offset & 15) || (change->size & 15) ||
			change->offset > XGPU_STREAM_DYNAMIC_LIGHTS_CELLS_BYTES ||
			change->size > XGPU_STREAM_DYNAMIC_LIGHTS_CELLS_BYTES - change->offset ||
			(change->size && !data_inside(decoder, start, size, change->cells, change->size)))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(dynamic_lights_change, change);
		break;
	}
	case XGPU_STREAM_DYNAMIC_LIGHTS_WORLD:
	{
		const struct xgpu_stream_dynamic_lights_world *world = (const void *)start;

		if (world->count < 1 || world->count > XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS ||
			!data_inside(decoder, start, size, world->texels, world->count * 16))
			return XGPU_STREAM_ERROR_BOUNDS;
		CALL(dynamic_lights_world, world);
		break;
	}
	case XGPU_STREAM_DYNAMIC_LIGHTS_HALOS:
	{
		const struct xgpu_stream_dynamic_lights_halos *halos = (const void *)start;

		if (halos->count < 0 || halos->count > XGPU_STREAM_DYNAMIC_LIGHTS_MAXIMUM ||
			(uint32_t)halos->count * 32 > size - sizeof(*halos))
			return XGPU_STREAM_ERROR_RECORD;
		CALL(dynamic_lights_halos, halos);
		break;
	}
	case XGPU_STREAM_PREPARE:
		host_load_trace("prepare.begin", "stream");
		CALL0(prepare);
		break;
	case XGPU_STREAM_PREPARED:
	{
		uint32_t milliseconds;

		host_load_trace("prepare.wait.begin", "stream");
		milliseconds = backend->prepared ? backend->prepared(context) : 0;
		host_load_trace("prepare.end", "wait_ms=%u", milliseconds);

		answer(((const struct xgpu_stream_reply_record *)start)->reply, &milliseconds, sizeof(milliseconds));
		break;
	}
	case XGPU_STREAM_GPUS:
	{
		struct xgpu_stream_gpus gpus;

		memset(&gpus, 0, sizeof(gpus));
		gpus.chosen = -1;
		if (backend->gpus)
			backend->gpus(context, &gpus);
		if (gpus.count < 0 || gpus.count > XGPU_STREAM_GPUS_MOST)
			gpus.count = 0;
		answer(((const struct xgpu_stream_reply_record *)start)->reply, &gpus, sizeof(gpus));
		break;
	}
	case XGPU_STREAM_VR_SUPPORTED:
	{
		uint32_t supported = backend->vr_supported ? (backend->vr_supported(context) ? 1 : 0) : 0;

		answer(((const struct xgpu_stream_reply_record *)start)->reply, &supported, sizeof(supported));
		break;
	}
	case XGPU_STREAM_VR_INITIALIZE:
	{
		uint32_t reply = ((const struct xgpu_stream_reply_record *)start)->reply;
		struct xgpu_stream_vr_info info;

		if (!reply)
			break;
		memcpy(&info, host_pointer(reply), sizeof(info));
		CALL(vr_initialize, &info);
		answer(reply, &info, sizeof(info));
		break;
	}
	case XGPU_STREAM_VR_EYES:
		CALL(vr_eyes, (const void *)start);
		break;
	case XGPU_STREAM_VR_PASS:
		CALL(vr_pass, (int32_t)value->value);
		break;
	case XGPU_STREAM_VR_GROUPS_RESET:
		CALL0(vr_groups_reset);
		break;
	case XGPU_STREAM_VR_TIMING:
		CALL(vr_timing, (int32_t)value->value);
		break;
	case XGPU_STREAM_VR_COMPOSE:
		CALL(vr_compose, &((const struct xgpu_stream_vr_frame_record *)start)->frame);
		break;
	case XGPU_STREAM_VR_SUBMIT:
		CALL(vr_submit, (const void *)start);
		break;
	case XGPU_STREAM_VR_STATE:
		CALL(vr_state, (const void *)start);
		break;
	case XGPU_STREAM_VR_EYE_TRANSFORMS:
		CALL(vr_eye_transforms, (const void *)start);
		break;
	case XGPU_STREAM_VR_SCREEN_CORRECTIONS:
		CALL(vr_screen_corrections, (const void *)start);
		break;
	case XGPU_STREAM_VR_SKY:
		CALL(vr_sky, (int32_t)value->value);
		break;
	case XGPU_STREAM_VR_EYE_FEED:
		CALL(vr_eye_feed, ((const struct xgpu_stream_vr_values *)start)->values);
		break;
	case XGPU_STREAM_VR_EYE_TINT:
		CALL(vr_eye_tint, ((const struct xgpu_stream_vr_values *)start)->values);
		break;
	default:
		return XGPU_STREAM_ERROR_RECORD;
	}
	return XGPU_STREAM_ERROR_NONE;
}

uint32_t host_render_decode(struct host_render_decoder *decoder, uint32_t from, uint32_t to)
{
	struct xgpu_stream_ring *ring = decoder->ring;
	uint32_t position = from;

	decoder->frame_ended = 0;
	while (position != to && !decoder->frame_ended)
	{
		uint32_t offset = position & decoder->mask;
		uint32_t available = to - position;
		const unsigned char *start = decoder->buffer + offset;
		uint32_t header, type, size;
		int error;
		double trace_start = -1.0;

		header = *(const uint32_t *)start;
		type = XGPU_STREAM_HEADER_TYPE(header);
		size = XGPU_STREAM_HEADER_SIZE(header);
		if (type == XGPU_STREAM_PREPARE)
		{
			decoder->trace_preparing = host_load_trace_enabled();
			memset(decoder->trace_operations, 0, sizeof(decoder->trace_operations));
		}
		if (decoder->trace_preparing)
			trace_start = host_load_trace_clock(CLOCK_MONOTONIC);
		if (type == XGPU_STREAM_SKIP && !size)
			size = decoder->size - offset;
		decoder->position = position;
		if (size > available || size > decoder->size - offset)
		{
			error = XGPU_STREAM_ERROR_BOUNDS;
		}
		else if (type >= XGPU_STREAM_RECORD_TYPES || size < record_minimum[type] || size % XGPU_STREAM_RECORD_ALIGNMENT)
		{
			error = XGPU_STREAM_ERROR_RECORD;
		}
		else if (host_render_record_active)
		{
			/* (recorded, or the replay's memory restored: host_render_record.h) */
			host_render_record_before(ring, position, start, type, size);
			error = decode_record(decoder, start, type, size);
			host_render_record_after();
		}
		else
		{
			error = decode_record(decoder, start, type, size);
		}
		if (trace_start >= 0.0 && type < XGPU_STREAM_RECORD_TYPES)
		{
			double elapsed = host_load_trace_clock(CLOCK_MONOTONIC) - trace_start;

			if (elapsed >= 0.0)
			{
				decoder->trace_operations[type].count++;
				decoder->trace_operations[type].seconds += elapsed;
				if (elapsed > decoder->trace_operations[type].maximum)
					decoder->trace_operations[type].maximum = elapsed;
			}
		}
		if (type == XGPU_STREAM_PREPARED && decoder->trace_preparing)
		{
			uint32_t operation;

			decoder->trace_preparing = 0;
			for (operation = 0; operation < XGPU_STREAM_RECORD_TYPES; operation++)
			{
				if (decoder->trace_operations[operation].count)
					host_load_trace("prepare.operation", "opcode=%u count=%llu seconds=%.6f maximum=%.6f", operation,
						(unsigned long long)decoder->trace_operations[operation].count,
						decoder->trace_operations[operation].seconds, decoder->trace_operations[operation].maximum);
			}
		}
		if (error)
		{
			ring->error = (uint32_t)error;
			ring->error_position = position;
			host_logf(HOST_LOG_ERROR, "render stream: record %u of %u bytes at %u: error %d", type, size, position,
				error);
			return position;
		}
		position += size;
		__atomic_store_n(&ring->decoded, position, __ATOMIC_RELEASE);
		host_render_stream_loading_service();
	}
	return position;
}

/* ---------- the render thread */

#define FENCE_QUEUE 64

struct fence_entry
{
	/* the ring's bytes it covers, to there; the frames it ends */
	uint32_t position;
	uint32_t frames;
	uint64_t fence;
};

static const struct host_render_backend *render_backend;
static host_render_event_pump render_event_pump;

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t work;    /* for the render thread: records, a waiting guest, the end */
	pthread_cond_t done;    /* for the guest: bytes released, frames retired */
	pthread_t thread;
	pthread_t owner_thread;
	int owner_thread_valid, pumping_events;
	uint64_t last_event_pump;
	int running, stopping;
	struct xgpu_stream_ring *ring;
	struct host_render_decoder *decoder;
	uint32_t committed, decoded;
	/* positions the guest waits to see released (room, or a synchronous
	record), while it does */
	int guest_waiting;
	struct fence_entry fences[FENCE_QUEUE];
	uint32_t fence_first, fence_count;
	/* the position the last fence covers, the frames played and not yet
	in a fence */
	uint32_t fenced;
	uint32_t frames_unfenced;
	/* the frames retired: their GPU work done, said by the backend
	(host_render_stream_gpu_passed) or found by this thread; and those
	this thread has taken off the queue, which the frames ahead of a
	display that queues them (frames_ahead) are counted by. Of the queue's
	fences from its first, those the GPU's word has retired already
	(fences_passed: this thread still takes them off, its backend's wait
	freeing the backend's own), and the newest fence it has passed */
	uint32_t retired_frames, taken_off_frames;
	uint32_t fences_passed;
	uint64_t passed;
	uint64_t frame_started;
	/* the render thread's time playing records, and the guest's waits for
	the display's pacing (the ring's render_microseconds and
	paced_microseconds: a report's) */
	uint64_t render_nanoseconds, paced_nanoseconds;
	/* the render thread's time held by the display so far, and since when
	it is (0: it is not; host_render_stream_display_blocking), under their
	own lock: the guest reads them as it waits; and the time so far as the
	guest's wait began (guest_wait) */
	pthread_mutex_t blocked_lock;
	uint64_t blocked_nanoseconds, blocked_since, guest_blocked;
	/* (the render thread's: the GPU's time so far, and at the last frame's
	performance hint) */
	uint64_t gpu_nanoseconds, gpu_reported;
	/* each frame's own GPU time not given the guest (a replay's ring, a
	recording's, may have no room for it: host_render_stream_gpu_frames) */
	int gpu_frames_off;
	/* (frame_pacing.h) the backend paces the game by its display; the
	frames the display has taken (shown, or dropped); its last latch and its
	refreshes' period (nanoseconds of the game's clock); the frames' costs,
	their input read to ready for the display */
	int display_paced;
	uint32_t frames_taken;
	/* the most frames whose work may be unfinished, besides the one it has
	just given, when the game starts one, and one (0: the ring's
	frames_in_flight; host_render_stream_frames_ahead) */
	uint32_t frames_ahead;
	uint64_t latch, period;
	struct frame_pacing_costs costs;
	/* (HOST_RENDER_DISPLAY_VARIABLE, VRR's) the leads measured of the last
	frames the GPU finished (frame_pacing_variable_lead); the GPU's time on
	the last; when the GPU finished the last frame it has
	(0: not known); and when each of the last frames was handed to it, and
	its input read, by its number (as frames_submitted counts it) */
	struct frame_pacing_leads leads;
	/* (VRR's) the lead given: the last frame's (display.low_latency on and
	auto, 1: the least latency) or the most of the last (off, 0: the most
	frames), host_render_stream_variable_latency; the frames' waits on the
	GPU since the last line of the log, its start (0: none yet), and the
	line ready for the game's thread to write (waits_told) */
	int variable_last;
	struct frame_pacing_waits waits, waits_told;
	uint64_t waits_since;
	int waits_ready;
	struct frame_pacing_gpu gpu_times;
	uint64_t gpu_done;
	struct
	{
		uint32_t frame;
		uint64_t time, input;
	} handed[8];
	/* the refresh each of the last frames was started for (by its number,
	as frames_submitted counts it), and whether it waited for its start;
	(VRR's) the GPU's free time predicted as it was started (0: free);
	the frames played when the stream opened, and frames_submitted then */
	struct
	{
		uint32_t frame;
		int waited;
		uint64_t target, margin, free;
	} targets[8];
	uint32_t played_at_open, submitted_at_open;
	/* the margin fixed by HALO_FRAME_PACING_MARGIN_MS (milliseconds; for
	tests of a display's lead: not learned then) */
	int margin_fixed;
	struct host_render_pacing_statistics pacing_statistics;
	/* (the render thread's) when the frame played was ready, if the
	backend said (host_render_stream_frame_ready); when each of the last
	frames was submitted (by the frames submitted, and played, since the
	stream opened), for the time it waited for the render thread */
	uint64_t frame_ready;
	uint64_t frame_submitted[8];
	uint32_t frames_committed, frames_played;
	/* a function to run on the render thread once the records before it
	are played (host_render_stream_call), and the calls run so far */
	void (*call)(void *argument);
	void *call_argument;
	uint32_t call_position;
	uint64_t calls_run;
	/* (display.step_in_wait; the game's thread only, under render.lock) a
	step of the game's clock the next display_wait may wake for, told by
	host_render_stream_step (due 0: none; taken by the wait that reads
	it), and whether the last wait woke for it (host_render_stream_step_woken
	reads it once) */
	struct
	{
		uint64_t due, whole, cost;
	} step;
	int step_woken;
	/* optional low-latency hooks (VK_NV_low_latency2 / Reflex; atomic reads on guest thread) */
	host_render_stream_latency_sleep_fn latency_sleep;
	host_render_stream_latency_end_fn latency_sim_end;
	host_render_stream_gpu_frame_fn gpu_frame_listener;
} render =
{
	.variable_last = 1,
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.blocked_lock = PTHREAD_MUTEX_INITIALIZER,
	.work = PTHREAD_COND_INITIALIZER,
	.done = PTHREAD_COND_INITIALIZER,
};

static uint64_t monotonic_nanoseconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

void host_render_stream_display_blocking(int blocking)
{
	uint64_t now = monotonic_nanoseconds();

	pthread_mutex_lock(&render.blocked_lock);
	if (blocking && !render.blocked_since)
		render.blocked_since = now;
	else if (!blocking && render.blocked_since)
	{
		render.blocked_nanoseconds += now - render.blocked_since;
		render.blocked_since = 0;
	}
	pthread_mutex_unlock(&render.blocked_lock);
}

/* the render thread's time held by the display so far, to now */
static uint64_t display_blocked(void)
{
	uint64_t blocked;

	pthread_mutex_lock(&render.blocked_lock);
	blocked = render.blocked_nanoseconds + (render.blocked_since ? monotonic_nanoseconds() - render.blocked_since : 0);
	pthread_mutex_unlock(&render.blocked_lock);
	return blocked;
}

void host_render_stream_set_backend(const struct host_render_backend *backend)
{
	render_backend = backend;
}

const struct host_render_backend *host_render_stream_backend(void)
{
	return render_backend;
}

void host_render_stream_set_event_pump(host_render_event_pump pump)
{
	render_event_pump = pump;
}

void host_render_stream_gpu_completed(void)
{
	pthread_mutex_lock(&render.lock);
	pthread_cond_signal(&render.work);
	pthread_mutex_unlock(&render.lock);
}

/* (render.lock held) a fence's frames retired and its bytes released */
static void fence_account(const struct fence_entry *entry)
{
	/* (VRR's prediction of the GPU: the frame's time on it, from when it
	was handed to it or the GPU finished the frame before, to now, which
	the GPU's word on it is told at; the frames of one fence share it. And
	a frame alone in its fence, its lead: its wait on the GPU, from handed
	over to the GPU done with the frame before, against the free time
	predicted as it started, frame_pacing_variable_lead) */
	if (entry->frames)
	{
		uint32_t frame = render.retired_frames + entry->frames;
		uint64_t now = monotonic_nanoseconds(), start = render.gpu_done;
		int handed = render.handed[frame % 8].frame == frame;

		if (handed && entry->frames == 1 && render.gpu_done && render.handed[frame % 8].input &&
			render.targets[frame % 8].frame == frame && render.targets[frame % 8].free)
		{
			int64_t wait = (int64_t)(render.gpu_done - render.handed[frame % 8].time);
			int64_t lead;

			if (render.variable_last)
			{
				/* Avoid injecting raw 1-frame GPU prediction error (G_{k-2} - G_{k-1})
				into render.leads: track actual CPU work (handed - input) plus a
				modest 0.5 ms margin so GPU frame-time swings never drive lead
				negative and force display_wait() to oversleep. */
				int64_t cpu_work = render.handed[frame % 8].time > render.handed[frame % 8].input ?
					(int64_t)(render.handed[frame % 8].time - render.handed[frame % 8].input) : 0;

				lead = cpu_work + 500000ll;
			}
			else
			{
				lead = frame_pacing_variable_lead(render.targets[frame % 8].free,
					render.handed[frame % 8].input, wait);
			}
			frame_pacing_lead_add(&render.leads, lead);
			/* (the log's line each second: host_render_stream_submit writes it) */
			frame_pacing_wait_add(&render.waits, wait);
			if (!render.waits_since)
				render.waits_since = now;
			else if (now - render.waits_since >= 1000000000ull && !render.waits_ready)
			{
				render.waits_told = render.waits;
				render.waits_ready = 1;
				memset(&render.waits, 0, sizeof(render.waits));
				render.waits_since = now;
			}
		}
		if (handed && render.handed[frame % 8].time > start)
			start = render.handed[frame % 8].time;
		if (start && now > start)
			frame_pacing_gpu_add(&render.gpu_times, (now - start) / entry->frames);
		render.gpu_done = now;
	}
	render.retired_frames += entry->frames;
	__atomic_store_n(&render.ring->frames_retired, render.retired_frames, __ATOMIC_RELEASE);
	__atomic_store_n(&render.ring->released, entry->position, __ATOMIC_RELEASE);
}

/* (render.lock held) the queue's fences the GPU has passed retired, in
order, from the first not yet: the game may start frames past them and
write over their bytes while this thread is still busy, playing a frame
or held by the display. They stay on the queue for fence_retire, on this
thread, which alone takes fences off it */
static void fences_passed_retire(void)
{
	int retired = 0;

	while (render.fences_passed < render.fence_count)
	{
		const struct fence_entry *entry = &render.fences[(render.fence_first + render.fences_passed) % FENCE_QUEUE];

		if (entry->fence > render.passed)
			break;
		fence_account(entry);
		render.fences_passed++;
		retired = 1;
	}
	if (retired)
		pthread_cond_broadcast(&render.done);
}

void host_render_stream_gpu_passed(uint64_t fence)
{
	pthread_mutex_lock(&render.lock);
	if (fence > render.passed)
	{
		render.passed = fence;
		fences_passed_retire();
	}
	pthread_cond_signal(&render.work);
	pthread_mutex_unlock(&render.lock);
}

/* (render.lock held) a fence over what has been played, unless there is
nothing new */
static void fence_push(void)
{
	const struct host_render_backend *backend = render_backend;
	struct fence_entry *entry;
	uint64_t fence;

	if (render.fenced == render.decoded && !render.frames_unfenced)
		return;
	if (render.fence_count == FENCE_QUEUE)
		return;
	pthread_mutex_unlock(&render.lock);
	fence = backend->fence ? backend->fence(backend->context) : 0;
	pthread_mutex_lock(&render.lock);
	entry = &render.fences[(render.fence_first + render.fence_count) % FENCE_QUEUE];
	entry->position = render.decoded;
	entry->frames = render.frames_unfenced;
	entry->fence = fence;
	render.fence_count++;
	render.fenced = render.decoded;
	render.frames_unfenced = 0;
	/* (the GPU may have passed it already: said before it was queued) */
	fences_passed_retire();
}

/* (render.lock held) waits for the oldest fence and takes it off the
queue; its bytes released, its frames retired, unless the GPU's word has
retired them already (fences_passed_retire). Only this thread takes
fences off, so the first is still the one waited for */
static void fence_retire(void)
{
	const struct host_render_backend *backend = render_backend;
	struct fence_entry entry = render.fences[render.fence_first];

	pthread_mutex_unlock(&render.lock);
	if (backend->wait)
		backend->wait(backend->context, entry.fence);
	pthread_mutex_lock(&render.lock);
	render.fence_first = (render.fence_first + 1) % FENCE_QUEUE;
	render.fence_count--;
	if (render.fences_passed)
		render.fences_passed--;
	else
		fence_account(&entry);
	render.taken_off_frames += entry.frames;
	pthread_cond_broadcast(&render.done);
}

/* after a malformed record: nothing more is played, and nothing waits */
static void stream_failed(void)
{
	render.decoded = render.fenced = render.committed;
	render.fence_count = render.fences_passed = 0;
	render.retired_frames = render.taken_off_frames = render.ring->frames_submitted;
	__atomic_store_n(&render.ring->frames_retired, render.retired_frames, __ATOMIC_RELEASE);
	__atomic_store_n(&render.ring->released, render.committed, __ATOMIC_RELEASE);
	pthread_cond_broadcast(&render.done);
}

static _Atomic int render_playing;

#ifdef __APPLE__
/* The render thread's autorelease pool (Apple's), drained after each run of
records played. A thread of its own has none: what Metal's backend
autoreleases (its encoders, buffers, the descriptors and keys it makes) was
kept until the thread ended, some 9,000 objects a second on an M1 Max in
a busy game. The runtime's functions are found as the thread starts (none
where the Objective-C runtime is not loaded: the stream's tests). */
static struct
{
	void *(*push)(void);
	void (*pop)(void *pool);
} autorelease;

static void *autorelease_push(void)
{
	return autorelease.push ? autorelease.push() : NULL;
}

static void autorelease_pop(void *pool)
{
	if (pool)
		autorelease.pop(pool);
}
#endif

int host_render_stream_playing(void)
{
	return atomic_load(&render_playing);
}

/* (the render thread's, the loading picture up) how long the thread sleeps
when it has nothing to play: until the next picture is due, not every
millisecond. Once it is due and the stream keeps it back (the guest waits,
or there is more to play), it asks every LOADING_HELD_POLL_NS, as a guest
that stops waiting for the GPU says nothing to this thread; nothing to
draw (the picture's last drawn, or no backend's), every
LOADING_IDLE_POLL_NS */
#define LOADING_DUE_POLL_NS 1000000ull
#define LOADING_HELD_POLL_NS 4000000ull
#define LOADING_IDLE_POLL_NS 16000000ull
static uint64_t loading_wait_ns(void)
{
	uint64_t now;

	if (loading.ready || !loading.backend || !loading.backend->loading)
		return LOADING_IDLE_POLL_NS;
	now = monotonic_nanoseconds();
	if (loading.next > now + LOADING_DUE_POLL_NS)
		return loading.next - now < LOADING_IDLE_POLL_NS * 4 ? loading.next - now : LOADING_IDLE_POLL_NS * 4;
	if (loading.next <= now && loading_stream_waits() && now - loading.drawn < LOADING_DEFERRED_MOST_NS)
	{
		uint64_t deferred = loading.drawn + LOADING_DEFERRED_MOST_NS - now;

		return deferred < LOADING_HELD_POLL_NS ? deferred : LOADING_HELD_POLL_NS;
	}
	return LOADING_DUE_POLL_NS;
}

static void *render_thread(void *argument)
{
	const struct host_render_backend *backend = render_backend;
#ifdef __APPLE__
	void *pool;

	autorelease.push = (void *(*)(void))dlsym(RTLD_DEFAULT, "objc_autoreleasePoolPush");
	autorelease.pop = (void (*)(void *))dlsym(RTLD_DEFAULT, "objc_autoreleasePoolPop");
	if (!autorelease.pop)
		autorelease.push = NULL;
	pool = autorelease_push();
#endif

	(void)argument;
	host_performance_thread();
	host_stall_render_thread();
	pthread_mutex_lock(&render.lock);
	for (;;)
	{
		if (loading.frame.active)
		{
			pthread_mutex_unlock(&render.lock);
			host_render_stream_loading_service();
			pthread_mutex_lock(&render.lock);
		}
		if (render.ring->error)
		{
			stream_failed();
			if (render.stopping)
				break;
			pthread_cond_wait(&render.work, &render.lock);
			continue;
		}
		if (render.call && (int32_t)(render.decoded - render.call_position) >= 0)
		{
			void (*function)(void *) = render.call;
			void *argument = render.call_argument;

			pthread_mutex_unlock(&render.lock);
			function(argument);
			pthread_mutex_lock(&render.lock);
			render.call = NULL;
			render.calls_run++;
			pthread_cond_broadcast(&render.done);
			continue;
		}
		/* Release completed work before playing more. While the GPU is busy,
		keep accepting records instead of blocking in the oldest fence's wait.
		The completion notification takes render.lock, so it cannot be lost
		between this query and the condition wait below. */
		if (render.fence_count && backend->fence_ready &&
			backend->fence_ready(backend->context, render.fences[render.fence_first].fence))
		{
			fence_retire();
			continue;
		}
		if (render.decoded != render.committed)
		{
			uint32_t from = render.decoded, to = render.committed, reached;
			int frame_ended;
			uint64_t played, blocked;

			pthread_mutex_unlock(&render.lock);
			played = monotonic_nanoseconds();
			blocked = display_blocked();
			if (!render.frame_started)
				render.frame_started = played;
			atomic_store(&render_playing, 1);
			reached = host_render_decode(render.decoder, from, to);
			atomic_store(&render_playing, 0);
#ifdef __APPLE__
			/* (what the records, and the fences and calls since the last,
			autoreleased) */
			autorelease_pop(pool);
			pool = autorelease_push();
#endif
			/* (less the time the display held it: no work, its pacing) */
			blocked = display_blocked() - blocked;
			played = monotonic_nanoseconds() - played;
			render.render_nanoseconds += played > blocked ? played - blocked : 0;
			__atomic_store_n(&render.ring->render_microseconds, (uint32_t)(render.render_nanoseconds / 1000u),
				__ATOMIC_RELEASE);
			frame_ended = render.decoder->frame_ended;
			if (frame_ended)
			{
				uint64_t ready = render.frame_ready ? render.frame_ready : monotonic_nanoseconds();
				uint64_t submitted, input = render.decoder->frame_input, period, gpu, read = input;

				/* (a frame's cost is its own work: the game's, and the render
				thread's once it is free; not its wait for the thread, playing
				or showing the frame before, which the frame's start in time
				avoids) */
				pthread_mutex_lock(&render.lock);
				submitted = render.frame_submitted[++render.frames_played % 8];
				if (input && submitted > input && render.frame_started > submitted)
					input += render.frame_started - submitted;
				frame_pacing_cost_add(&render.costs, input, ready);
				/* (VRR's: when the frame was handed to the GPU, and its input
				read, its start) */
				{
					uint32_t frame = render.submitted_at_open + (render.frames_played - render.played_at_open);

					render.handed[frame % 8].frame = frame;
					render.handed[frame % 8].time = ready;
					render.handed[frame % 8].input = read;
				}
				period = render.period;
				pthread_mutex_unlock(&render.lock);
				/* (the frame's work, from its input to the frame handed to the
				GPU, and the GPU's time since the last, against the display's
				refresh: the clocks that keep it in time, Android's) */
				gpu = render.gpu_nanoseconds - render.gpu_reported;
				render.gpu_reported = render.gpu_nanoseconds;
				host_performance_frame(input, input && ready > input ? ready - input : 0, gpu, period);
				render.frame_ready = 0;
				render.ring->decode_nanoseconds = (uint32_t)(monotonic_nanoseconds() - render.frame_started);
				render.frame_started = 0;
			}
			pthread_mutex_lock(&render.lock);
			if (render.ring->error)
				continue;
			render.decoded = reached;
			if (frame_ended)
			{
				render.frames_unfenced++;
				fence_push();
			}
			continue;
		}
		else if (render.guest_waiting && render.fenced != render.decoded && render.fence_count < FENCE_QUEUE)
		{
			/* the guest waits on what is played and not yet fenced */
			fence_push();
			continue;
		}
		else if (render.fence_count && (!backend->fence_ready || render.stopping))
		{
			/* Drain at shutdown; backends without completion notifications
			still wait here when there is nothing to play. */
			fence_retire();
			continue;
		}
		if (render.stopping)
			break;
		if (loading.frame.active)
		{
			struct timespec until;
			uint64_t wait = loading_wait_ns();

			clock_gettime(CLOCK_REALTIME, &until);
			until.tv_sec += (time_t)(wait / 1000000000ull);
			until.tv_nsec += (long)(wait % 1000000000ull);
			if (until.tv_nsec >= 1000000000)
			{
				until.tv_sec++;
				until.tv_nsec -= 1000000000;
			}
			pthread_cond_timedwait(&render.work, &render.lock, &until);
		}
		else
			pthread_cond_wait(&render.work, &render.lock);
	}
	pthread_mutex_unlock(&render.lock);
	if (loading.frame.active)
		loading_set(loading.backend, 0);
#ifdef __APPLE__
	autorelease_pop(pool);
#endif
	return NULL;
}

/* the render thread; on macOS, at the QoS of an app's user interface: each
frame is the display's (pthread_attr_set_qos_class_np) */
static int render_thread_start(void)
{
	pthread_attr_t attributes;
	int result;

	pthread_attr_init(&attributes);
#ifdef __APPLE__
	pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
#endif
	result = pthread_create(&render.thread, &attributes, render_thread, NULL);
	pthread_attr_destroy(&attributes);
	return result;
}

int host_render_stream_open(uint32_t ring_address)
{
	const struct host_render_backend *backend = render_backend;
	struct xgpu_stream_ring *ring = host_pointer(ring_address);

	if (!backend || !ring || render.running)
		return -1;
	if (ring->magic != XGPU_STREAM_MAGIC || ring->version != XGPU_STREAM_VERSION ||
		ring->header_size != sizeof(*ring))
	{
		host_logf(HOST_LOG_ERROR, "render stream: the guest's ring is of another version (%u)", ring->version);
		return -1;
	}
	if (ring->size < 0x10000 || (ring->size & (ring->size - 1)) || ring->buffer % XGPU_STREAM_RING_ALIGNMENT ||
		ring->buffer + ring->size < ring->buffer || !ring->frames_in_flight || ring->frames_in_flight > 8 ||
		!ring->visibility || !ring->pipelines)
	{
		host_logf(HOST_LOG_ERROR, "render stream: the guest's ring is out of place");
		return -1;
	}
	render.ring = ring;
	host_render_stream_display_hdr(-1, 0.0f, 0.0f, 0);
	render.decoder = host_render_decoder_new(backend, ring);
	if (!render.decoder)
		return -1;
	render.committed = render.decoded = render.fenced = ring->committed;
	render.fence_first = render.fence_count = render.fences_passed = 0;
	render.passed = 0;
	render.frames_unfenced = 0;
	render.retired_frames = render.taken_off_frames = ring->frames_retired = ring->frames_submitted;
	ring->released = ring->committed;
	render.frames_taken = ring->frames_submitted;
	render.played_at_open = render.frames_played;
	render.submitted_at_open = ring->frames_submitted;
	render.gpu_done = 0;
	memset(&render.leads, 0, sizeof(render.leads));
	memset(&render.waits, 0, sizeof(render.waits));
	render.waits_since = 0;
	render.waits_ready = 0;
	memset(&render.gpu_times, 0, sizeof(render.gpu_times));
	memset(render.handed, 0, sizeof(render.handed));
	memset(render.targets, 0, sizeof(render.targets));
	if (getenv("HALO_FRAME_PACING_MARGIN_MS") && atof(getenv("HALO_FRAME_PACING_MARGIN_MS")) > 0.0)
	{
		render.costs.margin = (uint64_t)(atof(getenv("HALO_FRAME_PACING_MARGIN_MS")) * 1e6);
		render.margin_fixed = 1;
	}
	ring->error = 0;
	render.stopping = 0;
	if (backend->open)
		backend->open(backend->context, host_pointer(ring->buffer), ring->size, host_pointer(ring->visibility));
	host_render_record_start(ring);
	if (render_thread_start())
	{
		host_render_decoder_free(render.decoder);
		render.decoder = NULL;
		return -1;
	}
	render.owner_thread = pthread_self();
	render.owner_thread_valid = 1;
	render.pumping_events = 0;
	render.last_event_pump = monotonic_nanoseconds();
	render.running = 1;
	return 0;
}

/* (render.lock held) the guest waits for done, counted in its statistics */
/* ---------- display.hdr's display */

/* what the backend last said of its display (headroom, white: a float's
bits) */
static _Atomic uint32_t display_hdr, display_headroom = 0x3f800000u, display_white, display_white_reported;

void host_render_stream_display_hdr(int hdr, float headroom, float white_nits, int white_reported)
{
	struct xgpu_stream_ring *ring = render.ring;

	/* (-1: as last said, into a ring just opened) */
	if (hdr >= 0)
	{
		uint32_t bits, white_bits;

		if (!(headroom >= 1.0f))
			headroom = 1.0f;
		if (!(white_nits > 0.0f))
			white_nits = 0.0f;
		memcpy(&bits, &headroom, sizeof(bits));
		memcpy(&white_bits, &white_nits, sizeof(white_bits));
		atomic_store(&display_white, white_bits);
		atomic_store(&display_white_reported, white_reported ? 1u : 0u);
		atomic_store(&display_hdr, hdr ? 1u : 0u);
		atomic_store(&display_headroom, bits);
	}
	if (ring)
	{
		__atomic_store_n(&ring->display_white, atomic_load(&display_white), __ATOMIC_RELEASE);
		__atomic_store_n(&ring->display_white_reported, atomic_load(&display_white_reported), __ATOMIC_RELEASE);
		__atomic_store_n(&ring->display_headroom, atomic_load(&display_headroom), __ATOMIC_RELEASE);
		__atomic_store_n(&ring->display_hdr, atomic_load(&display_hdr), __ATOMIC_RELEASE);
	}
}

/* ---------- pacing by the display (frame_pacing.h) */

static struct frame_pacing_latency latency;

void host_render_stream_display_paced(int paced)
{
	pthread_mutex_lock(&render.lock);
	render.display_paced = paced;
	pthread_cond_broadcast(&render.done);
	pthread_mutex_unlock(&render.lock);
}

uint64_t host_render_stream_frame_input(void)
{
	return render.decoder ? render.decoder->frame_input : 0;
}

uint64_t host_render_stream_frame_clock(void)
{
	return render.decoder ? render.decoder->frame_clock : 0;
}

void host_render_stream_variable_latency(int least)
{
	int next = least ? 1 : 0;

	pthread_mutex_lock(&render.lock);
	if (render.variable_last != next)
	{
		render.variable_last = next;
		memset(&render.leads, 0, sizeof(render.leads));
	}
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_frames_ahead(int frames)
{
	pthread_mutex_lock(&render.lock);
	render.frames_ahead = frames >= 0 ? (uint32_t)frames + 1 : 0;
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_frame_taking(uint32_t frame)
{
	pthread_mutex_lock(&render.lock);
	render.frames_taken = frame - 1;
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_frame_taken(void)
{
	pthread_mutex_lock(&render.lock);
	render.frames_taken++;
	pthread_cond_broadcast(&render.done);
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_display_latched(uint64_t latch, uint64_t period)
{
	pthread_mutex_lock(&render.lock);
	render.latch = latch;
	render.period = period;
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_frames_taken_reset(void)
{
	pthread_mutex_lock(&render.lock);
	render.frames_taken = render.submitted_at_open + (render.frames_played - render.played_at_open);
	pthread_cond_broadcast(&render.done);
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_frame_displayed(uint64_t input, uint64_t finished, uint64_t latched, uint64_t shown,
	uint64_t period)
{
	uint32_t frame;

	pthread_mutex_lock(&render.lock);
	/* (never more than the frames played, and the one playing: after
	display_wait's own count, of a display that took nothing for
	FRAME_PACING_WAIT_MAXIMUM_NS) */
	frame = render.submitted_at_open + (render.frames_played - render.played_at_open) + 1;
	if ((int32_t)(frame - render.frames_taken) <= 0)
		render.frames_taken = frame - 1;
	frame = ++render.frames_taken;
	if (!latched)
		latched = shown;
	if (latched)
	{
		/* (taken a refresh or more after the one it was started for: a
		miss. The margin is widened for a frame that started at its time and
		whose work was done by the margin before that refresh (or not
		known): the display wants its frames sooner than the margin gives.
		A frame whose work ran past it took longer than any of the last
		ones, which its cost, now counted, gives the frames after it) */
		if (render.targets[frame % 8].frame == frame && render.targets[frame % 8].target && period &&
			latched < render.targets[frame % 8].target + 4 * period)
		{
			if (latched > render.targets[frame % 8].target + period / 2)
			{
				render.pacing_statistics.missed++;
				if (render.targets[frame % 8].waited && (!finished || finished + render.targets[frame % 8].margin <=
					render.targets[frame % 8].target + FRAME_PACING_MARGIN_STEP_NS / 4))
				{
					/* (once for the margin it started with: the frames started
					before a miss widened it, already on their way, miss too) */
					if (!render.margin_fixed && render.targets[frame % 8].margin >=
						(render.costs.margin ? render.costs.margin : FRAME_PACING_MARGIN_NS))
						frame_pacing_margin_missed(&render.costs, period);
				}
				else
				{
					render.pacing_statistics.overran++;
				}
			}
			else
			{
				render.pacing_statistics.kept++;
				if (!render.margin_fixed)
					frame_pacing_margin_kept(&render.costs);
			}
		}
		render.latch = latched;
		if (period)
			render.period = period;
	}
	pthread_cond_broadcast(&render.done);
	pthread_mutex_unlock(&render.lock);
	if (shown)
		frame_pacing_latency_add(&latency, input, shown);
}

void host_render_stream_frame_finished(uint64_t input, uint64_t finished)
{
	pthread_mutex_lock(&render.lock);
	frame_pacing_cost_add(&render.costs, input, finished);
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_pacing_statistics(struct host_render_pacing_statistics *statistics)
{
	pthread_mutex_lock(&render.lock);
	*statistics = render.pacing_statistics;
	statistics->margin = render.costs.margin ? render.costs.margin : FRAME_PACING_MARGIN_NS;
	statistics->budget = frame_pacing_budget(&render.costs, render.period);
	memset(&render.pacing_statistics, 0, sizeof(render.pacing_statistics));
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_frame_ready(void)
{
	render.frame_ready = monotonic_nanoseconds();
}

void host_render_stream_frame_shown(uint64_t input, uint64_t shown)
{
	frame_pacing_latency_add(&latency, input, shown);
}

uint32_t host_render_stream_latency(float *median, float *high)
{
	return frame_pacing_latency_take(&latency, median, high);
}

/* (the input events' wait in the queue: SDL's clock, any thread) */
static struct frame_pacing_latency input_wait;

void host_render_stream_input_waited(uint64_t sent, uint64_t read)
{
	frame_pacing_latency_add(&input_wait, sent, read);
}

uint32_t host_render_stream_input_wait(float *median, float *high)
{
	return frame_pacing_latency_take(&input_wait, median, high);
}

/* sleeps until a time of CLOCK_MONOTONIC. On Apple's systems a thread's
timed waits can end tens of milliseconds late (the system coalesces timers:
5 ms slept 39 on an M1 Max with the person away), but not a time constraint
thread's: the thread is one while it waits, and standard again after */
static void sleep_until(uint64_t when)
{
#ifdef __APPLE__
	static mach_timebase_info_data_t timebase;
	thread_port_t thread = pthread_mach_thread_np(pthread_self());
	thread_time_constraint_policy_data_t constraint;
	thread_standard_policy_data_t standard;
	uint64_t now = monotonic_nanoseconds();

	if (when <= now)
		return;
	if (!timebase.denom)
		mach_timebase_info(&timebase);
	/* (a refresh's period, a little of it computing, woken within a
	millisecond: in the time base's units) */
	constraint.period = (uint32_t)(8333333ull * timebase.denom / timebase.numer);
	constraint.computation = (uint32_t)(500000ull * timebase.denom / timebase.numer);
	constraint.constraint = (uint32_t)(1000000ull * timebase.denom / timebase.numer);
	constraint.preemptible = 1;
	thread_policy_set(thread, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&constraint,
		THREAD_TIME_CONSTRAINT_POLICY_COUNT);
	mach_wait_until(mach_absolute_time() + (when - now) * timebase.denom / timebase.numer);
	memset(&standard, 0, sizeof(standard));
	thread_policy_set(thread, THREAD_STANDARD_POLICY, (thread_policy_t)&standard, THREAD_STANDARD_POLICY_COUNT);
#else
	struct timespec until;

	until.tv_sec = (time_t)(when / 1000000000ull);
	until.tv_nsec = (long)(when % 1000000000ull);
	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR)
		;
#endif
}

void host_render_stream_sleep_until(uint64_t when)
{
	sleep_until(when);
}

/* (render.lock held) the game waits until the display has taken its frames
but FRAME_PACING_QUEUED (FRAME_PACING_WAIT_MAXIMUM_NS at most: a display
that takes none must not stop the game), then until its frame's start
time, its budget before the latch the frame is for */
static void display_wait(uint64_t *start)
{
	struct timespec until;
	uint64_t start_time, now, budget, extra;
	/* (VRR: the frame the GPU draws and the one done may both wait for the
	display, whose word on a frame comes only after its GPU work: the game
	writes the next frame meanwhile) */
	uint32_t queued = render.display_paced == HOST_RENDER_DISPLAY_VARIABLE ? FRAME_PACING_VARIABLE_QUEUED :
		FRAME_PACING_QUEUED;
	/* (display.step_in_wait: the step told for this wait, taken by it;
	frame_pacing_step_wake) */
	uint64_t step_due = render.step.due, step_whole = render.step.whole, step_cost = render.step.cost, wake;

	render.step.due = 0;
	render.step_woken = 0;
	if (!render.display_paced)
		return;
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += (time_t)(FRAME_PACING_WAIT_MAXIMUM_NS / 1000000000ull);
	until.tv_nsec += (long)(FRAME_PACING_WAIT_MAXIMUM_NS % 1000000000ull);
	if (until.tv_nsec >= 1000000000L)
	{
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}
	while (!render.ring->error && render.display_paced &&
		!frame_pacing_may_start(render.ring->frames_submitted, render.frames_taken, queued))
	{
		if (!*start)
		{
			*start = monotonic_nanoseconds();
			render.ring->waits++;
		}
		if (pthread_cond_timedwait(&render.done, &render.lock, &until) == ETIMEDOUT)
		{
			/* (the display takes no frames: those it has not taken are
			counted taken, so that the game goes on) */
			render.frames_taken = render.ring->frames_submitted - queued;
			break;
		}
	}
	if (render.ring->error || !render.display_paced)
		return;
	/* (bounded only: no start time, and no refresh the frame is for) */
	if (render.display_paced == HOST_RENDER_DISPLAY_BOUNDED)
	{
		uint32_t next = render.ring->frames_submitted + 1;

		render.targets[next % 8].frame = next;
		render.targets[next % 8].target = 0;
		render.targets[next % 8].free = 0;
		return;
	}
	/* (and the time the guest says the next frame takes more than its
	frames do, a load zone's switch: its start so much earlier, within a
	refresh) */
	extra = (uint64_t)__atomic_load_n(&render.ring->frame_extra_microseconds, __ATOMIC_RELAXED) * 1000ull;
	/* (VRR: no refresh the frame is for; started its lead, the last
	frame's measured, before the GPU is predicted free of the frames it
	has; at once until a lead is measured) */
	if (render.display_paced == HOST_RENDER_DISPLAY_VARIABLE)
	{
		uint32_t next = render.ring->frames_submitted + 1, first = render.retired_frames + 1;
		uint32_t pending = render.ring->frames_submitted - render.retired_frames;
		uint64_t handed = render.handed[first % 8].frame == first ? render.handed[first % 8].time : 0;
		uint64_t gpu_free;
		int64_t lead;

		now = monotonic_nanoseconds();
		gpu_free = frame_pacing_gpu_free(render.gpu_done, handed, (int32_t)pending > 0 ? pending : 0,
			frame_pacing_gpu_time(&render.gpu_times), now);
		render.targets[next % 8].frame = next;
		render.targets[next % 8].target = 0;
		render.targets[next % 8].free = gpu_free;
		start_time = (render.variable_last ? frame_pacing_lead_recent(&render.leads, 4, &lead) :
			frame_pacing_lead(&render.leads, 0, &lead)) ?
			frame_pacing_variable_start_time(gpu_free, lead +
			(int64_t)(extra < FRAME_PACING_WAIT_MAXIMUM_NS ? extra : FRAME_PACING_WAIT_MAXIMUM_NS)) : 0;
		/* (no longer than the longest wait for the display: a GPU that
		stopped says nothing more) */
		if (start_time > now && start_time - now < FRAME_PACING_WAIT_MAXIMUM_NS)
		{
			if (!*start)
			{
				*start = now;
				render.ring->waits++;
			}
			/* (or until a step of the game's clock falls due first: the
			game runs it in a frame that draws nothing, then waits on,
			host_render_stream_step_wait) */
			wake = frame_pacing_step_wake(now, start_time, step_due, step_whole, step_cost);
			pthread_mutex_unlock(&render.lock);
			sleep_until(wake ? wake : start_time);
			pthread_mutex_lock(&render.lock);
			render.step_woken = wake != 0;
		}
		return;
	}
	budget = frame_pacing_budget(&render.costs, render.period) + (extra < render.period ? extra : render.period);
	start_time = frame_pacing_start_time(render.latch, render.period,
		render.ring->frames_submitted - render.frames_taken, budget);
	now = monotonic_nanoseconds();
	/* (the refresh the next frame is for: host_render_stream_frame_displayed
	tells a miss by it) */
	{
		uint32_t next = render.ring->frames_submitted + 1;

		render.targets[next % 8].frame = next;
		render.targets[next % 8].target = start_time ? start_time + budget : 0;
		render.targets[next % 8].waited = start_time > now && start_time - now < 4 * render.period;
		render.targets[next % 8].margin = render.costs.margin ? render.costs.margin : FRAME_PACING_MARGIN_NS;
		render.targets[next % 8].free = 0;
		if (start_time && !render.targets[next % 8].waited)
			render.pacing_statistics.late_starts++;
	}
	/* (a start further off than a few refreshes is a stale latch: the
	display has stopped) */
	if (start_time > now && start_time - now < 4 * render.period)
	{
		if (!*start)
		{
			*start = now;
			render.ring->waits++;
		}
		/* (or until a step falls due first, as above) */
		wake = frame_pacing_step_wake(now, start_time, step_due, step_whole, step_cost);
		pthread_mutex_unlock(&render.lock);
		sleep_until(wake ? wake : start_time);
		pthread_mutex_lock(&render.lock);
		render.step_woken = wake != 0;
	}
}

static void guest_waited(uint64_t start);

/* (display.step_in_wait, the game's thread) a step of the game's clock
that the next wait for the display (this frame's submit's, or
host_render_stream_step_wait's) may wake for: due left microseconds from
now (0 or less: due already), the frame that runs it whole microseconds
long and cost of them beside the step, each with its margin (main.c's
main_frame_step_lead); cost 0: none. The guest tells it before each wait,
as it has none to tell or one */
void host_render_stream_step(int left_microseconds, unsigned int whole_microseconds, unsigned int cost_microseconds)
{
	uint64_t now = monotonic_nanoseconds();

	pthread_mutex_lock(&render.lock);
	render.step.due = !cost_microseconds ? 0 : left_microseconds > 0 ?
		now + (uint64_t)left_microseconds * 1000ull : now;
	render.step.whole = (uint64_t)whole_microseconds * 1000ull;
	render.step.cost = (uint64_t)cost_microseconds * 1000ull;
	pthread_mutex_unlock(&render.lock);
}

/* whether the last wait for the display woke for a step before the frame's
start, once */
int host_render_stream_step_woken(void)
{
	int woken;

	pthread_mutex_lock(&render.lock);
	woken = render.step_woken;
	render.step_woken = 0;
	pthread_mutex_unlock(&render.lock);
	return woken;
}

/* (a frame woken for a step, which drew nothing) the rest of the wait for
the display, to the next frame's start, which a step told first
(host_render_stream_step) may wake again: whether it did */
int host_render_stream_step_wait(void)
{
	uint64_t start = 0, paced;
	int woken;

	if (!render.running)
		return 0;
	pthread_mutex_lock(&render.lock);
	paced = render.display_paced ? monotonic_nanoseconds() : 0;
	display_wait(&start);
	if (paced)
	{
		render.paced_nanoseconds += monotonic_nanoseconds() - paced;
		__atomic_store_n(&render.ring->paced_microseconds, (uint32_t)(render.paced_nanoseconds / 1000u),
			__ATOMIC_RELEASE);
	}
	guest_waited(start);
	woken = render.step_woken;
	render.step_woken = 0;
	pthread_mutex_unlock(&render.lock);
	return woken;
}

/* whether the game waits for the render thread, or will: a guest waiting,
or records committed and not yet played */
static int loading_stream_waits(void)
{
	struct xgpu_stream_ring *ring = render.ring;

	if (__atomic_load_n(&render.guest_waiting, __ATOMIC_RELAXED))
		return 1;
	return ring && __atomic_load_n(&ring->committed, __ATOMIC_ACQUIRE) !=
		__atomic_load_n(&ring->decoded, __ATOMIC_ACQUIRE);
}

/* (render.lock held) if a desktop event pump is registered, we are on the
stream's owning UI thread, and >= 100 ms has elapsed since the last frame
submit or pump, unlock and pump OS/compositor events (Wayland xdg_wm_base.ping,
X11 _NET_WM_PING, Win32, AppKit) so neither long waits nor bursts of short
submits during cold map/shader preparation trigger an "unresponsive" dialog. */
static void pump_events_if_due_locked(void)
{
	host_render_event_pump pump = render_event_pump;
	uint64_t now;

	if (!pump || !render.owner_thread_valid || !pthread_equal(pthread_self(), render.owner_thread) ||
		render.pumping_events)
	{
		return;
	}
	now = monotonic_nanoseconds();
	if (now - render.last_event_pump < 100000000ULL)
		return;
	render.last_event_pump = now;
	render.pumping_events = 1;
	pthread_mutex_unlock(&render.lock);
	pump();
	pthread_mutex_lock(&render.lock);
	render.pumping_events = 0;
	render.last_event_pump = monotonic_nanoseconds();
}

static void wait_done_pumping(void)
{
	host_render_event_pump pump = render_event_pump;

	if (pump && render.owner_thread_valid && pthread_equal(pthread_self(), render.owner_thread) &&
		!render.pumping_events)
	{
		struct timespec until;

		pump_events_if_due_locked();
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_nsec += 100000000L;
		if (until.tv_nsec >= 1000000000L)
		{
			until.tv_sec++;
			until.tv_nsec -= 1000000000L;
		}
		if (pthread_cond_timedwait(&render.done, &render.lock, &until) == ETIMEDOUT)
			pump_events_if_due_locked();
		return;
	}
	pthread_cond_wait(&render.done, &render.lock);
}

static void guest_wait(uint64_t *start)
{
	if (!*start)
	{
		*start = monotonic_nanoseconds();
		render.guest_blocked = display_blocked();
		render.ring->waits++;
	}
	/* (read by the render thread's loading picture without the lock) */
	__atomic_add_fetch(&render.guest_waiting, 1, __ATOMIC_RELAXED);
	pthread_cond_signal(&render.work);
	wait_done_pumping();
	__atomic_sub_fetch(&render.guest_waiting, 1, __ATOMIC_RELAXED);
}

static void guest_waited(uint64_t start)
{
	if (start)
		render.ring->wait_nanoseconds += (uint32_t)(monotonic_nanoseconds() - start);
}

/* (render.lock held) the guest's wait from start (0: none) for the render
thread or the GPU: the part of it the display held the render thread for,
its pacing (a FIFO swapchain's image or present), counted as the pacing's */
static void guest_paced(uint64_t start)
{
	uint64_t waited, blocked;

	if (!start)
		return;
	waited = monotonic_nanoseconds() - start;
	blocked = display_blocked() - render.guest_blocked;
	render.paced_nanoseconds += blocked < waited ? blocked : waited;
	__atomic_store_n(&render.ring->paced_microseconds, (uint32_t)(render.paced_nanoseconds / 1000u), __ATOMIC_RELEASE);
}

void host_render_stream_submit(uint32_t flags)
{
	struct xgpu_stream_ring *ring = render.ring;
	uint64_t start = 0, submitted_frame = 0;
	int do_reflex_sleep = 0;

	if (!render.running)
		return;
	if (flags & XGPU_STREAM_SUBMIT_FRAME)
	{
		host_render_stream_latency_end_fn sim_end = __atomic_load_n(&render.latency_sim_end, __ATOMIC_ACQUIRE);

		submitted_frame = (uint64_t)__atomic_load_n(&ring->frames_submitted, __ATOMIC_RELAXED);
		if (sim_end && submitted_frame)
			sim_end(submitted_frame);
		host_performance_thread();
		host_stall_frame();
	}
	pthread_mutex_lock(&render.lock);
	render.committed = __atomic_load_n(&ring->committed, __ATOMIC_ACQUIRE);
	if (flags & XGPU_STREAM_SUBMIT_FRAME)
	{
		uint64_t now = monotonic_nanoseconds();

		render.frame_submitted[++render.frames_committed % 8] = now;
		render.last_event_pump = now;
	}
	else
		pump_events_if_due_locked();
	pthread_cond_signal(&render.work);
	while (!ring->error)
	{
		/* (a display that queues the frames: those this thread has taken
		off, so that its own wait for the display, an image or a present,
		holds the game's next frame too; for VRR, gate on retired_frames
		updated immediately by the timeline watcher thread instead of
		taken_off_frames which lags until RENDER finishes decoding) */
		if ((flags & XGPU_STREAM_SUBMIT_FRAME) && ring->frames_submitted -
			(render.frames_ahead && render.display_paced != HOST_RENDER_DISPLAY_VARIABLE ?
			render.taken_off_frames : render.retired_frames) >
			(render.frames_ahead && render.frames_ahead <= ring->frames_in_flight ? render.frames_ahead - 1 :
			ring->frames_in_flight))
			guest_wait(&start);
		else if ((flags & XGPU_STREAM_SUBMIT_SYNC) && (int32_t)(ring->released - render.committed) < 0)
			guest_wait(&start);
		else
			break;
	}
	guest_paced(start);
	if (flags & XGPU_STREAM_SUBMIT_FRAME)
	{
		/* (the time paced counted apart as well: a report's) */
		uint64_t paced = render.display_paced ? monotonic_nanoseconds() : 0;

		display_wait(&start);
		if (paced)
		{
			render.paced_nanoseconds += monotonic_nanoseconds() - paced;
			__atomic_store_n(&ring->paced_microseconds, (uint32_t)(render.paced_nanoseconds / 1000u), __ATOMIC_RELEASE);
		}
		/* (avoid double-pacing with display_wait when HOST_RENDER_DISPLAY_BOUNDED
		or another display pacing mode is already active) */
		do_reflex_sleep = !render.display_paced;
	}
	guest_waited(start);
	/* (VRR's: the frames' waits on the GPU in the last second, written
	here, on the game's thread, outside the lock) */
	if (render.waits_ready)
	{
		struct frame_pacing_waits waits = render.waits_told;
		int last = render.variable_last;

		render.waits_ready = 0;
		pthread_mutex_unlock(&render.lock);
		if (waits.frames)
			host_logf(HOST_LOG_INFO, "render stream: VRR pacing: %u frames; %u waited on the GPU behind the frame "
				"before, %.2f ms a frame on average, %.2f ms the most; the GPU idle %.2f ms a frame before the others; "
				"lead %s", waits.frames, waits.waited_frames, (double)waits.waited / waits.frames / 1e6,
				(double)waits.most / 1e6, (double)waits.idle / waits.frames / 1e6,
				last ? "the last frame's (low latency on)" : "the most of the last frames' (low latency off)");
	}
	else
		pthread_mutex_unlock(&render.lock);
	if ((flags & XGPU_STREAM_SUBMIT_FRAME) && !ring->error)
	{
		host_render_stream_latency_sleep_fn sleep_fn = __atomic_load_n(&render.latency_sleep, __ATOMIC_ACQUIRE);

		if (sleep_fn)
		{
			uint64_t sleep_start = monotonic_nanoseconds(), sleep_elapsed;

			sleep_fn(submitted_frame + 1ull, do_reflex_sleep);
			sleep_elapsed = monotonic_nanoseconds() - sleep_start;
			ring->wait_nanoseconds += (uint32_t)sleep_elapsed;
			render.paced_nanoseconds += sleep_elapsed;
			__atomic_store_n(&ring->paced_microseconds, (uint32_t)(render.paced_nanoseconds / 1000u), __ATOMIC_RELEASE);
		}
	}
}

void host_render_stream_wait(uint32_t position)
{
	struct xgpu_stream_ring *ring = render.ring;
	uint64_t start = 0;

	if (!render.running)
		return;
	pthread_mutex_lock(&render.lock);
	while (!ring->error && (int32_t)(ring->released - position) < 0)
		guest_wait(&start);
	guest_paced(start);
	guest_waited(start);
	pthread_mutex_unlock(&render.lock);
}

void host_render_stream_call(void (*function)(void *argument), void *argument)
{
	uint64_t run;

	if (!render.running)
	{
		function(argument);
		return;
	}
	pthread_mutex_lock(&render.lock);
	while (render.call && !render.ring->error)
		wait_done_pumping();
	if (render.ring->error)
	{
		/* (no records are played after a malformed one: nor is this) */
		pthread_mutex_unlock(&render.lock);
		host_logf(HOST_LOG_ERROR, "render stream: a call for the render thread after the stream failed");
		return;
	}
	render.call = function;
	render.call_argument = argument;
	render.call_position = render.committed;
	run = render.calls_run;
	pthread_cond_signal(&render.work);
	while (render.calls_run == run && !render.ring->error)
		wait_done_pumping();
	pthread_mutex_unlock(&render.lock);
}

const struct xgpu_stream_ring *host_render_stream_ring(void)
{
	return render.running ? render.ring : NULL;
}

void host_render_stream_gpu_time(uint64_t nanoseconds)
{
	struct xgpu_stream_ring *ring = render.ring;

	if (!ring)
		return;
	render.gpu_nanoseconds = nanoseconds;
	__atomic_store_n(&ring->gpu_microseconds, (uint32_t)(nanoseconds / 1000u), __ATOMIC_RELEASE);
	__atomic_store_n(&ring->gpu_measured, 1u, __ATOMIC_RELEASE);
}

/* (display.frame_generation) the frames generated presented: a running
count, read by the guest at any time */
static uint32_t frames_generated;

void host_render_stream_frame_generated(void)
{
	__atomic_add_fetch(&frames_generated, 1u, __ATOMIC_RELEASE);
}

unsigned int host_render_stream_frames_generated(void)
{
	return __atomic_load_n(&frames_generated, __ATOMIC_ACQUIRE);
}

uint32_t host_render_stream_frame_playing(void)
{
	return render.submitted_at_open + (render.frames_played - render.played_at_open) + 1;
}

void host_render_stream_latency_hooks(host_render_stream_latency_sleep_fn sleep_fn,
	host_render_stream_latency_end_fn sim_end_fn)
{
	__atomic_store_n(&render.latency_sleep, sleep_fn, __ATOMIC_RELEASE);
	__atomic_store_n(&render.latency_sim_end, sim_end_fn, __ATOMIC_RELEASE);
}

void host_render_stream_set_gpu_frame_listener(host_render_stream_gpu_frame_fn listener)
{
	__atomic_store_n(&render.gpu_frame_listener, listener, __ATOMIC_RELEASE);
}

void host_render_stream_gpu_frame(uint32_t frame, uint64_t nanoseconds)
{
	struct xgpu_stream_ring *ring = render.ring;
	host_render_stream_gpu_frame_fn listener = __atomic_load_n(&render.gpu_frame_listener, __ATOMIC_ACQUIRE);
	uint64_t microseconds = nanoseconds / 1000u;

	if (listener)
		listener(frame, nanoseconds);
	if (!ring || !ring->pipelines || render.gpu_frames_off)
		return;
	frame_gpu_publish((struct xgpu_stream_gpu_frames *)((uint8_t *)host_pointer(ring->pipelines) +
		XGPU_STREAM_PIPELINES), frame, microseconds < 0xFFFFFFFEu ? (uint32_t)microseconds : 0xFFFFFFFEu);
}

void host_render_stream_gpu_frames(int on)
{
	render.gpu_frames_off = !on;
}

void host_render_stream_exiting(void)
{
	host_stall_summary();
	if (render_backend && render_backend->exiting)
		render_backend->exiting(render_backend->context);
}

void host_render_stream_close(void)
{
	if (!render.running)
		return;
	pthread_mutex_lock(&render.lock);
	render.stopping = 1;
	pthread_cond_signal(&render.work);
	pthread_mutex_unlock(&render.lock);
	pthread_join(render.thread, NULL);
	host_render_record_stop();
	host_render_decoder_free(render.decoder);
	render.decoder = NULL;
	render.owner_thread_valid = 0;
	render.pumping_events = 0;
	render.running = 0;
}
