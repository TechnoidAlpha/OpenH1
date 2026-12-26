/*
HOST_RENDER_STREAM.H

The host's half of the renderer's command stream (port/linux/src/xgpu_stream.h):
a render thread that plays the guest's records into a backend on the host
(Vulkan's, port/linux/vulkan; Metal's on macOS and iOS), and the guest's
imports that hand it the frames
(host_render_stream.c).

A backend is a table of functions, one for each kind of record, called on
the render thread in the records' order. Most take the record itself, in
place in the ring (4-byte aligned, valid during the call); guest addresses
in it are the host's at host_address() / host_pointer() (host.h). The
render thread keeps what the records change piece by piece (the textures'
stages, the vertex input, the draw state, the pipelines' keys) and hands
the backend the whole of it. An entry left NULL is skipped (a synchronous
record's answer is then zeros).

Inline data (in the ring, or in a buffer of its own when too large for it)
stays as it is until the backend's fence after it has been waited for: the
backend can draw from it in place, without a copy (the ring is one range
of host memory: ring and ring_size, given at open). That holds for the
vertex input's streamed data too, which the draws after set_vertices read:
the guest sends it again before a draw that a fence could come between.
What a backend keeps for later draws and frames (constants, uniforms, the
lights, mirror writes into its segments) it copies during the call. Data
named in place (textures, palettes, a synchronous record's) is the game's
and can change at any time, as on the Xbox.
*/

#ifndef __HALO_HOST_RENDER_STREAM_H
#define __HALO_HOST_RENDER_STREAM_H

#include <stdint.h>

#include "xgpu_stream.h"
#include "loading_presentation.h"

/* the vertex input a draw reads: its layout (as LAYOUT_DEFINE made it),
the streams present (bits of present) and the values of the inputs no
stream feeds (all 16, the last values sent) */
struct host_render_vertex_input
{
	const struct xgpu_stream_layout_define *layout;
	uint32_t present;
	struct xgpu_stream_vertex_stream streams[16];
	float attributes[16][4];
};

/* a stage's texture source and its levels */
struct host_render_texture_stage
{
	struct xgpu_stream_texture_stage stage;
	struct xgpu_stream_texture_level levels[XGPU_STREAM_MIP_LEVELS];
};

struct host_render_later_pixels;

struct host_render_backend
{
	void *context;

	/* the stream begins: the ring's host address and size (to wrap in a
	GPU buffer: inline data's host address less ring is its offset), and
	where the visibility tests' counts go (the backend writes slot s's
	latest count to visibility[s] whenever it learns it, from any thread) */
	void (*open)(void *context, void *ring, uint32_t ring_size, volatile uint32_t *visibility);

	/* the GPU's progress: fence marks the work recorded so far and sends
	it to the GPU (Metal: commits the command buffer; GL: glFenceSync and
	a flush), returning a number that grows; wait returns once the GPU has
	done the work of that fence and those before. Called on the render
	thread at each frame's end, and whenever the guest waits for room. */
	uint64_t (*fence)(void *context);
	void (*wait)(void *context, uint64_t fence);
	/* Optional, nonblocking completion query. A backend providing it must
	wake the render thread with host_render_stream_gpu_completed (or
	host_render_stream_gpu_passed, with the fence) after publishing
	completion, without holding locks this query acquires. */
	int (*fence_ready)(void *context, uint64_t fence);

	void (*initialize)(void *context, struct xgpu_stream_capabilities *capabilities);
	/* optional: the devices it can draw with (GPUS; none without it) */
	void (*gpus)(void *context, struct xgpu_stream_gpus *gpus);
	void (*invalidate)(void *context);
	void (*flush)(void *context);
	void (*anti_aliasing_prepare)(void *context, uint32_t smaa);
	void (*anti_alias)(void *context, const struct xgpu_stream_anti_alias *record);
	/* display.hdr (xgpu_hdr.h): its state, and a 3D view's tone map */
	void (*hdr)(void *context, const struct xgpu_stream_hdr *record);
	void (*tone_map)(void *context, const struct xgpu_stream_tone_map *record);
	/* display.picture_position: the picture n pixels from the top of a
	taller window (n + 1) or centered (0) */
	void (*picture_top)(void *context, uint32_t top);
	/* display.gamma: the setting (a float's bits), from the next present on */
	void (*gamma)(void *context, uint32_t gamma);
	/* display.color_filter: the setting (xgpu_hdr_color_filter_value's;
	0 none), from the next present on; NULL where the backend has none */
	void (*color_filter)(void *context, uint32_t value);
	/* display.render_scale: a smaller frame scaled up sharply (1) or
	smoothly (0), from the next present on */
	void (*sharp_upscale)(void *context, uint32_t sharp);
	/* display.hdr_sdr_curve: the HDR encoding's SDR curve
	(XGPU_HDR_SDR_CURVE_*), from the next present on */
	void (*hdr_sdr_curve)(void *context, uint32_t curve);
	/* display.hdr_peak_nits: the display's peak in nits (0 the
	system's), from the next frame on */
	void (*hdr_peak_nits)(void *context, uint32_t value);
	/* display.hdr_gamut: the highlights' colours expanded (1) or not
	(0), from the next frame on */
	void (*hdr_gamut)(void *context, uint32_t value);
	/* debug.timings: each pass timed every so many frames (0: no more,
	but where debug.pass_times times them); NULL where the backend has
	no passes' times (Metal's) */
	void (*pass_times)(void *context, uint32_t frames);
	/* the game's renderer's category of the draws from now on
	(XGPU_STREAM_CATEGORY's value), for the GPU's timing */
	void (*category)(void *context, uint32_t category);
	/* display.panini: a 3D view drawn again through the Panini projection
	(none: not drawn) */
	void (*panini)(void *context, const struct xgpu_stream_panini *record);
	/* display.ambient_occlusion "world" (docs/world-ao.md): the block the
	opaque surfaces' ambient light reads from here on, and slices of the
	field (its bytes: host_pointer(record->data)); none: not drawn */
	void (*world_ao_window)(void *context, const struct xgpu_stream_world_ao_window *record);
	void (*world_ao_field)(void *context, const struct xgpu_stream_world_ao_field *record);
	/* ... found once a pixel (xgpu_stream.h's WORLD_AO_PREPASS); none: the
	pre-pass's draws are drawn as the surfaces' (xgpu_stream.h) */
	void (*world_ao_prepass)(void *context, const struct xgpu_stream_world_ao_prepass *record);
	/* optional: returns nonzero at WORLD_AO_PREPASS_END (with replay) when
	the pre-pass already wrote the window's depth/stencil directly and
	composed all opaque lighting so walk_replay() can be skipped */
	int (*world_ao_walk_skip)(void *context);
	/* display.temporal_aa's motion (xgpu_stream.h's MOTION); none: the
	window's objects draw as ever, and no motion is found */
	void (*motion)(void *context, const struct xgpu_stream_motion *record);
	/* display.shadows "ray_traced" (xgpu_stream.h's RT_SHADOWS: the decoder
	has checked its casters are inside the record); none: no shadows */
	void (*rt_shadows)(void *context, const struct xgpu_stream_rt_shadows *record);
	/* display.contact_shadows (xgpu_stream.h's CONTACT_SHADOWS: RT_SHADOWS'
	record, checked the same); none: no contact shadows */
	void (*contact_shadows)(void *context, const struct xgpu_stream_rt_shadows *record);
	/* display.rt_bounce (xgpu_stream.h's RT_BOUNCE: its count checked);
	none: no bounce */
	void (*rt_bounce)(void *context, const struct xgpu_stream_rt_bounce *record);
	/* the light-transport pass's light list (xgpu_stream.h's LT_LIGHTS:
	its count, window and lights inside the stream checked); none: not kept */
	void (*lt_lights)(void *context, const struct xgpu_stream_lt_lights *record);
	/* whether the level's first tick has run (xgpu_stream.h's
	LT_LEVEL_STARTED) */
	void (*lt_level_started)(void *context, int started);
	/* the light list's inputs (xgpu_stream.h's LT_INPUTS: its bytes inside
	the stream checked); none in the backends (the replay's light-list unit
	takes them) */
	void (*lt_inputs)(void *context, const struct xgpu_stream_lt_inputs *record);
	/* the light pass's fog (xgpu_stream.h's FOG); none: not kept */
	void (*fog)(void *context, const struct xgpu_stream_fog *record);
	void (*world_ao_cascades)(void *context, const struct xgpu_stream_world_ao_cascades *record);
	/* display.ambient_occlusion "ray_traced" (xgpu_stream.h's WORLD_AO_MESH,
	_INSTANCES: the decoder has checked their sizes, not the instances'
	meshes and owners); NULL where the backend has no ray queries */
	void (*world_ao_mesh)(void *context, const struct xgpu_stream_world_ao_mesh *record);
	void (*world_ao_instances)(void *context, const struct xgpu_stream_world_ao_instances *record);
	void (*world_rt_keyframes)(void *context, const struct xgpu_stream_world_rt_keyframes *record);
	/* Path Tracing Photo Mode (xgpu_stream.h's PHOTO_MODE); NULL where unsupported */
	void (*photo_mode)(void *context, const struct xgpu_stream_photo_mode *record);

	void (*target_create)(void *context, const struct xgpu_stream_target_create *record);
	void (*target_delete)(void *context, uint32_t target);
	void (*target_multisample)(void *context, const struct xgpu_stream_target_multisample *record);
	void (*target_resolve)(void *context, uint32_t target);
	void (*set_targets)(void *context, const struct xgpu_stream_set_targets *record);
	void (*clear)(void *context, const struct xgpu_stream_clear *record);
	void (*clear_target)(void *context, const struct xgpu_stream_clear_target *record);
	/* pixels: host_pointer(record->pixels), record->size bytes; returns
	nonzero if written */
	int (*read_target)(void *context, const struct xgpu_stream_read_target *record);
	/* the screenshot key's target (width by height) read now as it is, when
	it is display.hdr's RGBA16F back buffer: its half floats, RGBA rows from
	the top, into *halves (malloc'd, the caller's to free), for the
	screenshot's writer to tone map off the render thread. 1 read, 0 it
	cannot be read, -1 not RGBA16F (read with read_target). NULL: every
	screenshot is read with read_target */
	int (*read_target_halves)(void *context, uint32_t target, uint32_t width, uint32_t height, uint16_t **halves);
	/* the screenshot key's target (width by height) read back without the
	render thread waiting for the GPU or copying it: NULL where it cannot be
	(read with read_target_halves or read_target then). NULL: never */
	struct host_render_later_pixels *(*read_target_later)(void *context, uint32_t target, uint32_t width,
		uint32_t height);

	/* (the four stages, then the material maps': XGPU_STREAM_TEXTURE_STAGES,
	which a backend may leave out) */
	void (*set_textures)(void *context, const struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES]);

	void (*set_constants)(void *context, const struct xgpu_stream_constants *record);
	void (*vertex_program)(void *context, const struct xgpu_stream_vertex_program *record);
	void (*vertex_lighting)(void *context, const struct xgpu_stream_vertex_lighting *record);
	/* a pipeline id's key, as it is defined (the backend may make it
	now, or at its first use) */
	void (*pipeline_define)(void *context, const struct xgpu_stream_pipeline_define *record);
	/* the pipeline the draws use from now on; nonzero if it is made (its
	state goes back to the guest: XGPU_STREAM_PIPELINE_*) */
	int (*pipeline)(void *context, uint32_t id, const struct xgpu_stream_pipeline_define *definition);
	/* pipeline id's stand-in (0 none; its definition): drawn with until
	id's is made, and always while a map is prepared (none: id's made as
	any other's) */
	void (*pipeline_stand_in)(void *context, uint32_t id, uint32_t stand_in,
		const struct xgpu_stream_pipeline_define *definition);
	/* the latest of each, whichever changed */
	void (*draw_state)(void *context, const struct xgpu_stream_dynamic_state *dynamic,
		const struct xgpu_stream_draw_uniforms *uniforms, uint32_t uniforms_serial);

	void (*mirror_write)(void *context, const struct xgpu_stream_mirror_write *record);
	void (*set_vertices)(void *context, const struct host_render_vertex_input *input);
	void (*draw)(void *context, const struct xgpu_stream_draw *record);
	void (*draw_indices)(void *context, const struct xgpu_stream_draw_indices *record);
	void (*draw_indexed)(void *context, const struct xgpu_stream_draw_indexed *record);
	/* attributes: the 16 registers' values outside the vertices (the last
	immediate draws sent: set_vertices' are its own) */
	void (*draw_immediate)(void *context, const struct xgpu_stream_draw_immediate *record,
		const float (*attributes)[4]);

	void (*visibility_begin)(void *context);
	void (*visibility_end)(void *context, const struct xgpu_stream_visibility_end *record);
	void (*visibility_rays)(void *context, const struct xgpu_stream_visibility_rays *record);
	/* lt2's effects (xgpu_stream.h's LT_EFFECTS) */
	void (*lt_effects)(void *context, const struct xgpu_stream_lt_effects *record);
	/* the ray-traced lighting's materials' names (xgpu_stream.h's LT_MATERIAL_NAMES) */
	void (*lt_material_names)(void *context, const struct xgpu_stream_lt_material_names *record);
	void (*visibility_frame)(void *context);

	void (*present)(void *context, uint32_t back_buffer);
	void (*frame_end)(void *context);
	/* Independent loading content; returns its refresh period in ns. */
	uint64_t (*loading)(void *context, const struct loading_presentation_frame *frame);
	/* Current ownership, independent of the callback's retry interval. */
	int (*loading_owned)(void *context);
	/* whether the loading screen is to hold for the ray-traced lighting's
	bake: XGPU_STREAM_BAKE_HOLD's reply (NULL, or 0: none) */
	uint32_t (*bake_hold)(void *context, int screen);
	/* Copy 640x480 RGBA before returning; NULL clears the owned picture. */
	void (*loading_art)(void *context, const unsigned char *rgba);
	/* after it, the picture at its own size (1600x1200 RGBA), copied before
	returning; not called without one */
	void (*loading_art_source)(void *context, const unsigned char *rgba);
	/* The menu's scene (loading_scene.h), unchecked bytes the backend
	validates; copied before returning, none clears it. */
	void (*loading_scene)(void *context, const void *data, uint32_t bytes);
	/* debug.agent_link's command to the renderer (xgpu_stream.h's
	DEV_COMMAND): its text, bytes long, not terminated, unchecked */
	void (*dev_command)(void *context, const char *text, uint32_t bytes);
	/* the load's progress, 0 to 1 (unchecked: the backend clamps it) */
	void (*loading_progress)(void *context, float progress);
	/* the sweep following the progress (1, the Xbox's) or looping (0) */
	void (*loading_mode)(void *context, int follow_progress);
	/* a line under the words: its coverage, width by height (checked;
	copied before returning); NULL clears it */
	void (*loading_caption)(void *context, const unsigned char *coverage, uint32_t width, uint32_t height);
	/* while a map's preparation has compiled shaders for a while: how many
	it has made of how many asked for so far (nonzero); 0 otherwise, or
	NULL: no line of it (host_render_stream.c's preparation caption) */
	int (*preparation_progress)(void *context, uint32_t *done, uint32_t *total);

	/* nonzero if the block and cells are made */
	int (*dynamic_lights_prepare)(void *context);
	void (*dynamic_lights_upload)(void *context, const struct xgpu_stream_dynamic_lights_upload *record);
	/* checked: the changed bytes inside the cells and the stream */
	void (*dynamic_lights_change)(void *context, const struct xgpu_stream_dynamic_lights_change *record);
	void (*dynamic_lights_halos)(void *context, const struct xgpu_stream_dynamic_lights_halos *record);
	/* the world (xgpu.h), checked: its texels inside the stream */
	void (*dynamic_lights_world)(void *context, const struct xgpu_stream_dynamic_lights_world *record);

	int (*vr_supported)(void *context);
	/* PREPARED: waits until the shaders and pipelines of the draws so far are
	made (where the backend makes them apart from its draws), and returns
	the milliseconds waited (NULL: 0) */
	uint32_t (*prepared)(void *context);
	/* the process is ending (host_exit, on the thread that ends it; NULL:
	nothing to do): what the backend keeps across runs written */
	void (*exiting)(void *context);
	/* PREPARE: the draws until PREPARED are for their shaders and pipelines
	alone (not seen) */
	void (*prepare)(void *context);
	void (*vr_initialize)(void *context, struct xgpu_stream_vr_info *info);
	void (*vr_eyes)(void *context, const struct xgpu_stream_vr_eyes *record);
	void (*vr_pass)(void *context, int32_t pass);
	void (*vr_groups_reset)(void *context);
	void (*vr_timing)(void *context, int32_t mark);
	void (*vr_compose)(void *context, const struct xgpu_stream_vr_frame *frame);
	/* the frame to OpenXR: the place to take the newest head pose */
	void (*vr_submit)(void *context, const struct xgpu_stream_vr_submit *record);
	/* the game's VR state for the next composition (xgpu_stream.h) */
	void (*vr_state)(void *context, const struct xgpu_stream_vr_state *record);
	/* what vr.c sets in the backend as it draws (vr.h): the eyes'
	transforms, the screen's corrections (with what the late latch moves them
	by: xgpu_stream.h), the sky's depth clamping, the feed (7 values) and a
	tint (3) */
	void (*vr_eye_transforms)(void *context, const struct xgpu_stream_vr_eye_transforms *record);
	void (*vr_screen_corrections)(void *context, const struct xgpu_stream_vr_screen_corrections *record);
	void (*vr_sky)(void *context, int32_t sky);
	void (*vr_eye_feed)(void *context, const float feed[7]);
	void (*vr_eye_tint)(void *context, const float tint[3]);
};

/* the backend the streams play into: set by the platform's host before
the guest starts (macOS: the Metal backend). Without one,
host_render_stream_open fails and the guest keeps its own renderer. */
void host_render_stream_set_backend(const struct host_render_backend *backend);
/* the backend set (NULL none): the replay's, which puts a table of its own
in front of it (port/tools/replay/host_render_replay.c) */
const struct host_render_backend *host_render_stream_backend(void);
/* optional desktop event pump (SDL_PumpEvents): called on the stream's owner
thread if a synchronous render-stream wait (e.g. cold shader compilation or
map preparation) stalls for 100 ms or more, keeping Wayland/X11/macOS/Win32
compositor pings answered so no "unresponsive application" dialog appears */
typedef void (*host_render_event_pump)(void);
void host_render_stream_set_event_pump(host_render_event_pump pump);

/* the screenshot key's file (XGPU_STREAM_SCREENSHOT): writes the pixels
(BGRA rows from the top) as a PNG in directory (made if it is missing), and
the file's name into name (name_size bytes); nonzero if written, else the
reason in name. Set by the platform's host with its backend
(host_screenshot_write); without one the record's answer is a failure. */
typedef int (*host_render_screenshot_writer)(unsigned char *bgra, uint32_t width, uint32_t height, const char *directory,
	char *name, uint32_t name_size);
void host_render_stream_set_screenshot_writer(host_render_screenshot_writer writer);
/* the same of a display.hdr back buffer's half floats (read_target_halves'),
which it takes (free'd, written or not), tone mapped as read_target's
tone_map is (xgpu_hdr_sdr_pixel) where the file is written: on the PNG's
thread. Set by the host with the writer; without one, HDR screenshots are
read tone mapped on the render thread as before */
typedef int (*host_render_screenshot_halves_writer)(uint16_t *halves, uint32_t width, uint32_t height,
	const char *directory, char *name, uint32_t name_size);
void host_render_stream_set_screenshot_halves_writer(host_render_screenshot_halves_writer writer);
/* a frame read back without the render thread waiting for it
(read_target_later's): its pixels, rows from the top of format's
(HOST_RENDER_LATER_*: BGRA8, display.hdr's RGBA half floats, or
display.output_depth's RGBA 16-bit channels), waited for by wait on the thread that writes
the picture (NULL if they never come: the device lost, the renderer shut
down; never on the render thread, whose work it waits for), and let go of
by release, once, waited for or not */
enum
{
	HOST_RENDER_LATER_BGRA8,
	HOST_RENDER_LATER_HALVES,
	HOST_RENDER_LATER_DEEP,
};
struct host_render_later_pixels
{
	int format;
	const void *(*wait)(struct host_render_later_pixels *pixels);
	void (*release)(struct host_render_later_pixels *pixels);
};
/* the same of such pixels, which it takes (released, written or not): 1
written, 0 not (the reason in name), -1 none of its threads free to take it
(released: read it now, through the writers above) */
typedef int (*host_render_screenshot_later_writer)(struct host_render_later_pixels *pixels, uint32_t width,
	uint32_t height, const char *directory, char *name, uint32_t name_size);
void host_render_stream_set_screenshot_later_writer(host_render_screenshot_later_writer writer);
/* READ_THUMBNAIL's writer (host_screenshot.c's host_screenshot_thumbnail):
it takes pixels (released, made or not), a frame of source_width by
source_height still being read back, and on a thread of its own waits for
them and samples their middle into rgb (width * height * 3 bytes, the
guest's), samples by samples points a texel, then stores 1 at done (2 where
they never came); 0 where no thread took it (pixels then released, done
not written) */
typedef int (*host_render_thumbnail_writer)(struct host_render_later_pixels *pixels, uint32_t source_width,
	uint32_t source_height, unsigned char *rgb, uint32_t width, uint32_t height, uint32_t samples, uint32_t *done);
void host_render_stream_set_thumbnail_writer(host_render_thumbnail_writer writer);
/* host_screenshot.c's, with SDL: YYYY-MM-DD_HH.MM.SS.png in local time
(host_screenshot_name: the how manyth of its second, collision, from 0,
adds _2, _3 and on). The name is answered at once and the file written on
a thread of its own (as <name>.part, renamed once whole): it appears a
moment later; host_screenshot_finish waits for every one being written
(at exit too) */
int host_screenshot_write(unsigned char *bgra, uint32_t width, uint32_t height, const char *directory, char *name,
	uint32_t name_size);
int host_screenshot_write_halves(uint16_t *halves, uint32_t width, uint32_t height, const char *directory, char *name,
	uint32_t name_size);
int host_screenshot_write_later(struct host_render_later_pixels *pixels, uint32_t width, uint32_t height,
	const char *directory, char *name, uint32_t name_size);
void host_screenshot_finish(void);
int host_screenshot_thumbnail(struct host_render_later_pixels *pixels, uint32_t source_width, uint32_t source_height,
	unsigned char *rgb, uint32_t width, uint32_t height, uint32_t samples, uint32_t *done);
void host_screenshot_name(char *name, uint32_t name_size, int year, int month, int day, int hour, int minute,
	int second, unsigned collision);

/* GPU completion may release ring space even when no more records arrive.
Called from any thread, after publishing the backend's completed fence. */
void host_render_stream_gpu_completed(void);
/* The same, from a backend that says which fence the GPU has passed: the
frames and bytes of the fences up to it are retired at once, even while the
render thread is busy (playing a frame, or held by the display), which then
calls the backend's wait for them only to free what the backend keeps. Any
thread; fences grow, so an older one than the last said is no news. */
void host_render_stream_gpu_passed(uint64_t fence);

/* ---------- the guest's imports (guest_host.h) */

/* the stream at the guest's ring header (xgpu_stream_ring): checks it,
starts the render thread; 0, or -1 (no backend, a header of another
version, a ring the wrong size or out of place) */
int host_render_stream_open(uint32_t ring);
/* the records up to the header's committed are written: XGPU_STREAM_SUBMIT_* */
void host_render_stream_submit(uint32_t flags);
/* returns once the host has released up to position */
void host_render_stream_wait(uint32_t position);
/* (display.step_in_wait) a step of the game's clock the next wait for the
display may wake for (cost 0: none); whether the last wait woke for it,
once; the rest of the wait after a frame woken so, whether it woke again
(host_render_stream.c) */
void host_render_stream_step(int left_microseconds, unsigned int whole_microseconds, unsigned int cost_microseconds);
int host_render_stream_step_woken(void);
int host_render_stream_step_wait(void);
/* ends the render thread after the records submitted (at exit) */
void host_render_stream_close(void);
/* tells the backend the process is ending (host_exit) */
void host_render_stream_exiting(void);
/* Render thread only, also while asynchronous preparation is pending. */
void host_render_stream_loading_service(void);
/* the same, called while the render thread waits for no work of its own (a
map's pipelines being compiled on other threads): the loading picture drawn
at its own pace, not deferred for the stream's work as the call above
defers it (up to LOADING_DEFERRED_MOST_NS: a picture each 107 ms through a
preparation's waits for the compilers, the screen seen as stopped) */
void host_render_stream_loading_service_waiting(void);
int host_render_stream_loading_holds(void);

/* runs function(argument) on the render thread, after the records
submitted so far, and returns once it has (the backend's context is current
there: OpenXR's session is made so); on the calling thread while no stream
is open */
void host_render_stream_call(void (*function)(void *argument), void *argument);

/* the guest's ring header while a stream is open, else NULL: its
statistics, for the host's logs (read as they are, racing with their
writers) */
const struct xgpu_stream_ring *host_render_stream_ring(void);
/* (render thread) the display holds the render thread from now (1), or no
longer (0): a call that waits for the display's pacing (a FIFO swapchain's
vkAcquireNextImageKHR or vkQueuePresentKHR). That time is no work of the
thread's (the ring's render_microseconds leave it out), and a guest's wait
for the render thread or the GPU meanwhile is the display's pacing
(paced_microseconds: a report's) */
void host_render_stream_display_blocking(int blocking);
/* the backend's GPU time on the frames so far, in nanoseconds (a running
total; at a frame's end, on the render thread): written into the ring for
the guest (gpu_microseconds: a report's) */
void host_render_stream_gpu_time(uint64_t nanoseconds);
/* (render thread) the number of the frame being played, as the guest's
frames_submitted counts it: a backend tags the frame's GPU timestamps with
it as it ends the frame (its frame_end), and once they are read gives the
frame's own GPU time under it (host_render_stream_gpu_frame, from one
thread: the render thread's, or a backend's completions'), into the ring's
xgpu_stream_gpu_frames for the guest (port/linux/src/frame_gpu.h: each
frame's row, its GPU time its own, not a running count's change).
host_render_stream_gpu_frames(0): none given (a replay: its ring is a
recording's, whose memory after the pipelines' states may be no table) */
uint32_t host_render_stream_frame_playing(void);
typedef void (*host_render_stream_gpu_frame_fn)(uint32_t frame, uint64_t nanoseconds);
void host_render_stream_set_gpu_frame_listener(host_render_stream_gpu_frame_fn listener);
void host_render_stream_gpu_frame(uint32_t frame, uint64_t nanoseconds);
void host_render_stream_gpu_frames(int on);
/* (display.frame_generation) a frame the backend generated presented
(render thread, or its presenting thread), and the guest's read of the
running count of them, modulo 2^32 (guest_host.h's import): the frames
shown that the game did not draw, for its frame rates (the performance
overlay, display.stats_log, debug.frame_log) */
void host_render_stream_frame_generated(void);
unsigned int host_render_stream_frames_generated(void);

/* ---------- pacing by the display (frame_pacing.h)

A backend that shows frames on a display it knows the refreshes of paces
the game by it: host_render_stream_display_paced(1), and then, for each
frame it ends, once, host_render_stream_frame_taken when its display takes
it (shows it, or drops it; at once for a frame it has nothing to show of).
The game then starts a frame only while at most FRAME_PACING_QUEUED of its
frames wait for the display. HOST_RENDER_DISPLAY_BOUNDED in place of 1
keeps that bound alone: the frames are started as soon as it lets them, not
just in time for their refresh. HOST_RENDER_DISPLAY_VARIABLE, a display of
variable refresh (VRR), lets FRAME_PACING_VARIABLE_QUEUED frames wait for
it and starts each just in time for the GPU, which the backend says has
finished a frame by host_render_stream_gpu_passed: the game writes a frame
while the GPU draws the one before. host_render_stream_frame_shown gives the time
the frame reached the screen with its input time
(host_render_stream_frame_input, while the backend ends it), for
host_render_stream_latency: nanoseconds of CLOCK_MONOTONIC, the game's. */
#define HOST_RENDER_DISPLAY_PACED 1
#define HOST_RENDER_DISPLAY_BOUNDED 2
#define HOST_RENDER_DISPLAY_VARIABLE 3
void host_render_stream_display_paced(int paced);
/* (any thread; HOST_RENDER_DISPLAY_VARIABLE's) display.low_latency: least
(on, and auto, which is on: the default) gives each frame the lead the last
frame measured, so that its wait on the GPU behind the frame before is
driven to nothing; 0 (off) the most of the last frames', so that the GPU is
never left waiting for a frame whose work ran long (frame_pacing.h's
frame_pacing_lead) */
void host_render_stream_variable_latency(int least);
/* (any thread) the most frames whose work (the GPU's included) may be
unfinished, besides the one the game has just given, when it starts the
next: 0 for a display that queues the frames presented (vsync's FIFO), so
that the game starts a frame only once the one before is done, and is never
more than a frame ahead of the display, whatever the display says; -1, the
ring's frames_in_flight (the guest's) */
void host_render_stream_frames_ahead(int frames);
/* display.hdr: the display shows HDR (xgpu_hdr.h's XGPU_HDR_DISPLAY_HEADROOM),
its headroom (1 for none: now, or the display's potential, its peak), and
its SDR white in nits (the system's,
white_reported, or the one the encoding takes where it gives none), for the
guest to read between frames (the ring's display_hdr, display_headroom,
display_white and display_white_reported: any thread, at any time, before
or while a stream is open) */
void host_render_stream_display_hdr(int hdr, float headroom, float white_nits, int white_reported);
uint64_t host_render_stream_frame_input(void);
/* (the render thread, while it plays a frame) the frames' own clock at the
last frame ended, microseconds plus one (its FRAME_END's; 0 unknown: a
stream before it): the sum of the frames' times as the game ran them, which
a recording carries */
uint64_t host_render_stream_frame_clock(void);
void host_render_stream_frame_taken(void);
/* the display has latched a refresh's frame (taken one or not) at latch;
its refreshes are period apart: the game then starts each frame its
budget before the latch it is for (frame_pacing_start_time) */
void host_render_stream_display_latched(uint64_t latch, uint64_t period);
/* sleeps until a time of CLOCK_MONOTONIC, woken within a millisecond or so
(on Apple's systems a time constraint thread while it sleeps: an ordinary
timed wait there can end tens of milliseconds late) */
void host_render_stream_sleep_until(uint64_t when);
void host_render_stream_frame_shown(uint64_t input, uint64_t shown);
/* A backend that knows when each frame reached the screen (Vulkan's,
xgpu_vulkan_pacing.c) says so in place of host_render_stream_frame_taken,
host_render_stream_display_latched and host_render_stream_frame_shown:
once for each frame it ends, in order, its input time, when its work was
done (0: not known), when the display latched it (took it for the refresh
it is shown at, which a compositor does some milliseconds before: 0, not
known, then shown's), when it was shown (0: not shown, or not known) and
the refreshes' period (0: not known). The stream then learns the margin it
starts the frames with (frame_pacing.h's frame_pacing_margin_missed), by
the refresh each was started for. Before
it paces the game (host_render_stream_display_paced(1)) it counts the
frames played so far as taken (host_render_stream_frames_taken_reset), and
the next frame it ends is its to say. */
void host_render_stream_frames_taken_reset(void);
/* (before host_render_stream_frame_displayed) the frame it says of is this
one (host_render_stream_frame_playing's number as the backend ended it):
the frames before it are all the display has taken, whatever was counted
before. A count that only went up drifted for good: display_wait counts
the frames a stalled display has not taken as taken, so that the game goes
on, and the ones still in a FIFO swapchain's queue then were each a
refresh more from the input to the screen for the rest of the game (on a
Steam Deck, 49 ms in place of 10 ms in one launch in two) */
void host_render_stream_frame_taking(uint32_t frame);
void host_render_stream_frame_displayed(uint64_t input, uint64_t finished, uint64_t latched, uint64_t shown,
	uint64_t period);
/* (any thread) a frame's work done, its GPU's included, at finished: its
cost, from its input read (frame_pacing_cost_add), with the render
thread's own */
void host_render_stream_frame_finished(uint64_t input, uint64_t finished);
/* the pacing's counts since the last call: frames shown at the refresh
they were started for (kept) or after it (missed; overran: of those, the
frames whose work ran past the margin), frames that started after their
time (late_starts: the game or the frame before ran long); and the margin
and budget now, in nanoseconds */
struct host_render_pacing_statistics
{
	uint32_t kept, missed, overran, late_starts;
	uint64_t margin, budget;
};
void host_render_stream_pacing_statistics(struct host_render_pacing_statistics *statistics);
/* (the render thread, as it plays a frame's records) the frame is ready
for the display now: its cost (frame_pacing_cost_add) ends here, not as its
records end (a backend that then waits for the display to take it) */
void host_render_stream_frame_ready(void);
/* the input to screen times since the last call: median and 95th
percentile in milliseconds; returns how many */
uint32_t host_render_stream_latency(float *median, float *high);
/* (host_sdl.c, as the game takes a key's or a mouse button's press or
release) the event's time, as the system stamped it, and now, both of
SDL_GetTicksNS: its wait in the queues before the game read it, which the
input to screen times (from the frame's input read) leave out. And those
waits since the last call, as host_render_stream_latency's */
void host_render_stream_input_waited(uint64_t sent, uint64_t read);
uint32_t host_render_stream_input_wait(float *median, float *high);
/* the render thread is playing the stream (1), or waits for more (0) */
int host_render_stream_playing(void);
/* optional backend low-latency callbacks (NVIDIA Reflex / VK_NV_low_latency2):
sim_end(frame_id) runs on the guest thread as a frame is submitted; sleep(next_frame_id, do_sleep)
runs right before the guest starts the next frame (do_sleep 0 when display_wait already paced it). */
typedef void (*host_render_stream_latency_sleep_fn)(uint64_t next_frame_id, int do_sleep);
typedef void (*host_render_stream_latency_end_fn)(uint64_t frame_id);
void host_render_stream_latency_hooks(host_render_stream_latency_sleep_fn sleep_fn,
	host_render_stream_latency_end_fn sim_end_fn);

/* ---------- for tests: the decoder alone, on the calling thread

Plays the records of [from, to) of a ring (the header's buffer and size)
into the backend; returns the position reached (to, or where a malformed
record stopped it, with ring->error set). */
struct host_render_decoder;
struct host_render_decoder *host_render_decoder_new(const struct host_render_backend *backend,
	struct xgpu_stream_ring *ring);
uint32_t host_render_decode(struct host_render_decoder *decoder, uint32_t from, uint32_t to);
void host_render_decoder_free(struct host_render_decoder *decoder);

#endif
