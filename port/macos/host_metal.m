/*
HOST_METAL.M

The game's window on macOS, drawn with Metal: its layer, the Metal backend
(xgpu_metal.m) set up for it, and the presentation of frames, paced by the
display.

The guest makes the window with SDL_WINDOW_METAL (sdl_platform.c) and hands
it over (host_metal_window_open, on the main thread, which Cocoa's views
need): SDL makes a view with a CAMetalLayer, whose drawables are the
window's pixels (Retina's included; resized with the window, and in
fullscreen).

Presentation runs on a thread of its own, driven by a CAMetalDisplayLink on
its run loop: at each of the display's refreshes the link hands over a
drawable, and the thread draws the oldest frame queued (letterboxed to the
frame's shape) into it and presents it. A ProMotion display's rate follows
the frames, up to its highest (120 Hz); a fixed one's is its own. A frame's
picture becomes one of two presentation images when the frame ends
(host_metal_present_exchange): the back buffer's texture itself, whose
place the image it replaces takes for the next frame (xgpu_metal.m).

The game is paced by the display (frame_pacing.h, in the command stream's
host): each refresh takes the oldest frame queued TAKE_MARGIN_MS
before the link's deadline for it (its update's targetTimestamp), not as
the link calls, a refresh earlier. The deadline is the refresh's latch,
with the refreshes' period (the least interval between the link's
targets): the game starts each frame its budget before the latch it is
for, with at most one frame waiting. The budget is the most of the last
frames' costs, from their input read to their GPU work done
(host_metal_present_signal's host_render_stream_frame_finished: the
presentation waits for that work), and a margin the stream learns from the
frames a take found missing (host_render_stream_frame_displayed). Each
frame's time on screen goes back with its input time, for the input to
screen statistics.

With display.vsync off (host_metal_vsync, the Mac's default), the game is
not paced by the display: it draws as many frames as display.max_fps lets
it (sdl_platform.c's platform_video_swap, twice the display's rate by
default), and each frame is presented as soon as it is queued
(immediate_present), into the layer's next drawable, the layer out of sync
with the display (displaySyncEnabled NO), the link let go: as with
vsync off elsewhere, a frame's time is its own, not rounded up to the
refreshes' (at 120 Hz, frames of 17 ms had been shown for 25), and
fullscreen it may tear; in a window the window server shows the newest
frame at its next composite, without tearing. The link still draws the
loading screen and the black before the game's first frame. With
display.low_latency (auto: on), each frame then starts just in time for
the GPU, at most one before it unfinished there (host_metal_vsync), so that
a GPU-bound game queues no frames ahead of it; each second the log says the
frames in flight and the drawables pending (latency_log).

With display.vrr on (sdl_platform.c's platform_vrr: "auto" where the
window's screen has a variable refresh, host_metal_display_variable), the
display's refresh follows the frames, as Apple has it for ProMotion and
Adaptive-Sync displays: each frame is presented as soon as it is drawn
(immediate_present, the link let go, as with vsync off), but with the layer
in sync with the display (displaySyncEnabled YES), so that a plain
presentDrawable is shown at once, the display refreshing for it, within its
range, without tearing. A frame that misses 8.3 ms at 120 Hz is shown when
it is ready, not a whole refresh later. The game's frames are held under
the display's highest rate by the game's own clock (display.vrr_cap_margin,
or display.max_fps under it: sdl_platform.c's frame_interval_ns), and each
is started just in time for the GPU (HOST_RENDER_DISPLAY_VARIABLE, as VRR's
on Vulkan). No presentDrawable:afterMinimumDuration: there: with the game's
clock at the same rate, each late frame would hold back every one after it,
the frames queued for the display growing to the slowest frame's lateness.

The path to the display (present_path_note): fullscreen, macOS can show
the layer's drawables directly, without the window server's composite,
which costs a refresh. No API says whether it does, and a frame's time
from drawn to on screen does not tell it (the Metal HUD, which shows the
system's answer, said "Composited" while that time was 6 ms with VRR): the
log says, as they change, the window's conditions that bear on it (not in a
fullscreen Space, an EDR layer, a hidden cursor, another window over it,
the drawable's and the screen's sizes), and the latency line each second
the frames' median time from drawn to on screen.

HALO_METAL_UNPACED (with vsync on: the replay's measure of the GPU's and
the render thread's full speed) has the link show the newest frame queued
at each refresh, the older one dropped: nothing tears. The newest frame is
taken just before the link's deadline for the refresh (its update's
targetTimestamp, TAKE_MARGIN_MS before it), not as the link calls: the
link calls a refresh before that deadline (on an M2 at 60 Hz in a window:
the deadline 16.6 ms after the call, the frame on screen 49.9 ms after
it), so the frame shown is a refresh newer. The game starts its frames at
fixed phases of those takes (host_metal_frame_phase), one its budget
before each, so that the frame each refresh shows is always as old, and
the game's time on screen steps evenly.

Until frames come (the null renderer draws none), each refresh clears the
drawable to black and presents it.

Battery saver (display.battery_saver, port/linux/src/battery_saver.c:
host_metal_battery_saver) runs the link at a whole fraction of the display's
rate, 30 to 60 frames a second (frame_pacing.h's frame_pacing_divisor: 60
at 60 Hz, and on a 120 Hz ProMotion display, whose refreshes then slow to
it): the game is paced by the link's slower refreshes as it is by the
display's own.

display.hdr (port/linux/src/xgpu_hdr.h): while the frame is drawn in HDR on a
display with EDR headroom, the layer is half floats in extended linear sRGB
with extended dynamic range content, 1.0 the system's SDR white, and the
presentation encodes the frame for it (xgpu_hdr.c's encoding: linear, at
most the peak, times paper white); else it is BGRA8, as without HDR. The
window's screen's headroom is read on the main thread, every quarter second
and as the window moves to another screen: its potential headroom says
whether the display shows HDR (display.hdr "auto"), its headroom now is the
peak the tone map and the encoding roll off to (it changes with the
display's brightness). HALO_METAL_EDR_HEADROOM=<headroom> stands in for the
display's (both), for tests and for the replay, which has no window.

display.gamma: into a BGRA8 layer, where the setting is not 1, the
presentation draws the frame with its curve (each channel raised to one
over the setting: the frame's last pass, xgpu_metal_post_shaders.h's) in
place of the plain copy, so that it costs no pass of its own, and dithers
it to 8 bits after the curve (#1108); a half-float frame (display.hdr "on"
over an SDR layer) is drawn so too, dithered, at gamma 1. An 8-bit frame
at gamma 1 is copied as it is: it is the layer's codes already. The
loading screen's colours are curved alike. An EDR layer is never curved:
paper white is its brightness; its half floats need no dither.

HALO_METAL_STATS=<seconds> logs the pacing that often: the link's
refreshes, the frames presented, the intervals between the times the
drawables reached the screen.

The iOS app (tools/ios_build.py) builds this file too: its window is
UIKit's, its screen a UIScreen (whose EDR headroom is the HDR's), and its
layer fills the screen (the safe areas are the game's to keep its HUD
from: port/ios/README.md).
*/

#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <AppKit/AppKit.h>
#endif
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

/* (host.h's host_page_size is Mach's too: not used here) */
#define host_page_size host_page_size_of_guest_memory
#include "host.h"
#include "host_load_trace.h"
#undef host_page_size
#include "xgpu_metal_internal.h"
#include "xgpu_metal_pipeline.h"
#include "host_render_record.h"
#include "host_render_stream.h"
#include "xgpu_metal_stream.h"
#include "xgpu_metal_textures.h"
#include "loading_art.h"
#include "host_loading_capture.h"
#include "xgpu_metal_post_shaders.h"
#include "frame_pacing.h"
#define XGPU_HDR_REFERENCE
#include "xgpu_hdr.h"
#include "xgpu_astc.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>
#include <math.h>
#include <pthread.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>

#if !TARGET_OS_IPHONE
/* (host_raw_mouse.m's; not in the Metal tests, which link none) */
int host_raw_mouse_cursor_invisible(void);
#pragma weak host_raw_mouse_cursor_invisible
#endif

static void drawn_size(int *width, int *height);
/* (vsync off: immediate_present) */
static void immediate_request(void);

#define PRESENT_IMAGES 2
#define LOADING_UPLOADS 3
/* the longest a frame waits for an image before the oldest queued frame is
dropped (34 ms: two refreshes at 60 Hz; 100 ms froze an iPhone's game, which
runs on the main thread, for a fifth of a second each time its link paused) */
#define PRESENT_WAIT_MAXIMUM_NS 34000000L
/* how long before the link's deadline for a refresh its frame is taken
(the newest with vsync off, the oldest queued with it on): the
presentation's GPU work is about 0.1 ms, and waits for the frame's own if
it is still drawing. Measured on an M2 at 60 Hz in a window, vsync off:
2 to 6 ms missed no refresh (the link's deadline has room), and the
frames' input to screen (median) fell from 75 ms, taken as the link calls,
to 36 to 43 ms. */
#define TAKE_MARGIN_MS 3.0
/* (vsync off) the most the frames' start moves a refresh as their budget
changes (host_metal_frame_phase): the budget, the most of the last frames'
costs, moved by up to 8 ms at once as a long frame came or left */
#define UNPACED_PHASE_SLEW_NS 500000ull
/* (present_path_note) the steps of a frame's time from its presentation's
GPU work done to on screen, counted each second */
#define SHOWN_AFTER_STEP_MS 0.25
#define SHOWN_AFTER_STEPS 128

enum
{
	_image_free,
	_image_queued,
	/* drawn into a drawable, until that command buffer is done */
	_image_showing,
};

static struct
{
	SDL_Window *window;
	SDL_MetalView view;
	CAMetalLayer *layer;
	CAMetalDisplayLink *link;
	/* the link's last targets' intervals: its refreshes' period is the
	least of them (a ProMotion display's rate is the link's) */
	double target_intervals[32];
	uint32_t target_interval_next;
	/* the process's activity: latency critical, not napped */
	id<NSObject> activity;
	id<MTLRenderPipelineState> present_pipeline;
	id<MTLRenderPipelineState> loading_pipeline;
	/* display.hdr: the presentation's encoding for an EDR layer (half
	floats); the front end's state (drawn in HDR, the mode, paper white in
	nits, or 0 and its percent of the system's white; the UI's white in nits,
	or 0); the window's screen's potential headroom and headroom now (a
	float's bits); the layer is EDR's; HALO_METAL_EDR_HEADROOM's (0: none) */
	id<MTLRenderPipelineState> edr_pipeline, loading_edr_pipeline;
	/* display.gamma: the presentation with its curve, into an SDR layer
	(nil: none), and the setting (a float's bits; 0 or 1: none) */
	id<MTLRenderPipelineState> sdr_pipeline;
	_Atomic uint32_t gamma;
	/* display.color_filter's setting (xgpu_hdr_color_filter_value's; 0 none) */
	_Atomic uint32_t color_filter;
	_Atomic int hdr_active, hdr_mode, hdr_paper_white_nits, hdr_paper_white, hdr_ui_nits;
	/* display.hdr_sdr_curve's setting (XGPU_HDR_SDR_CURVE_*) */
	_Atomic int hdr_sdr_curve;
	/* display.hdr_peak_nits's (#1122; 0 the system's) */
	_Atomic int hdr_peak_nits;
	/* display.hdr_gamut's (#1124: 1 expanded) */
	_Atomic int hdr_gamut;
	_Atomic uint32_t edr_potential, edr_current;
	BOOL layer_edr;
	uint32_t edr_ticks;
	float edr_override;
	/* All presentation is ordered here, independently of future game work. */
	id<MTLCommandQueue> command_queue;
	id<MTLEvent> render_event;
	struct loading_presentation_frame loading;
	struct loading_art loading_art;
	id<MTLTexture> loading_texture;
	id<MTLBuffer> loading_uploads[LOADING_UPLOADS];
	BOOL loading_upload_busy[LOADING_UPLOADS];
	BOOL loading_texture_valid;
	/* the sharp frame drawn by the GPU (loading_art.h's "drawn by the
	GPU"): its programs' pipelines (the frame's, the picture's; nil: the
	processor draws it), the trail and glint, the table, the still layers,
	the words; which load's layers and which step's trail they hold; and
	whether the window can (the processor draws a wait's caption) */
	id<MTLRenderPipelineState> loading_gpu_frame, loading_gpu_picture;
	id<MTLTexture> loading_dynamic, loading_table, loading_still, loading_words;
	unsigned int loading_still_serial, loading_steps;
	BOOL loading_gpu;
	/* the caption at the drawable's pixels (loading_art_caption_shown): the
	frame this refresh's render gave (NULL: none), the caption's textures
	(each with the refreshes in flight that draw it), the one drawn last
	(its index and 1; 0: none) and its place in the frame as it is shown */
	const uint8_t *loading_pixels;
	id<MTLTexture> caption_textures[LOADING_UPLOADS];
	int caption_busy[LOADING_UPLOADS];
	int caption_drawn;
	unsigned int caption_left, caption_top;
	id<MTLSamplerState> present_sampler;
	_Atomic int active;
	/* the window's size in pixels, as SDL last reported it */
	_Atomic uint32_t pixel_width, pixel_height;
	uint32_t drawable_width, drawable_height;
	float refresh_rate;

	pthread_mutex_t lock;
	pthread_cond_t freed;
	id<MTLTexture> images[PRESENT_IMAGES];
	int image_states[PRESENT_IMAGES];
	/* queued images, oldest first */
	int queue[PRESENT_IMAGES];
	int queued;
	BOOL frames_seen;
	/* a frame waits for an image (host_metal_present_exchange) */
	_Atomic int image_waiting;
	BOOL unpaced;
	/* HALO_METAL_UNPACED: unpaced whatever display.vsync says */
	BOOL unpaced_forced;
	/* (macOS, display.vsync off: host_metal_vsync) each frame presented as
	soon as it is queued, not at the link's refreshes (immediate_present):
	a present asked of the link's thread and not yet run; no link
	while the game's frames come (the link's thread's), and the last time
	the screen's headroom was read for them */
	_Atomic int immediate, immediate_pending;
	/* (macOS, display.vrr on: host_metal_vsync) those frames presented in
	sync with the display, whose refresh follows them; and whether the
	window's screen has a variable refresh (host_metal_display_variable,
	the main thread's: screen_variable_read) */
	_Atomic int vrr, display_variable;
	BOOL link_paused;
	/* display.low_latency (host_metal_vsync): its "off", and the pacing the
	stream was last told, for the log */
	BOOL low_latency_off;
	int pacing_told;
	/* the link's delegate (HaloDisplayLinkTarget), for a link made again */
	id link_target;
	double immediate_edr_read;
	/* battery saver, as the guest asks (host_metal_battery_saver), and as the
	link's rate was last set for it (the link's thread's) */
	_Atomic int battery_saver;
	int battery_saver_set;
	/* (an iPhone) the link at half the display's rate while the frames do
	not keep up with its full rate (rate_adapt, the link's thread's) */
	int rate_halved;
	uint32_t adapt_refreshes, adapt_repeats, adapt_good_windows;
	double adapt_since, adapt_hold, adapt_hold_until;
	/* the window went to a display of another rate (display_rate_read):
	the link's rate is set again at its next refresh */
	_Atomic int rate_changed;
	/* (unpaced) the newest frame is taken this long before the link's
	deadline (seconds: TAKE_MARGIN_MS, HALO_METAL_TAKE_MARGIN_MS),
	and the latest a wait for it ended since the last log (microseconds) */
	double take_margin;
	_Atomic uint64_t take_late_most_us;
	/* (unpaced) the start of the frame the last refresh's take shows on
	the game's clock (CLOCK_MONOTONIC nanoseconds), and the refreshes'
	period (host_metal_frame_phase); the frames' budget it is started
	before the take (the link's thread's) */
	_Atomic uint64_t take_phase_ns, take_period_ns, take_budget_published_ns;
	uint64_t take_budget_ns;
	/* (unpaced) the last frames' times from their input read to queued for
	the display, microseconds (take_budget) */
	_Atomic uint32_t take_costs_us[FRAME_PACING_COSTS];
	_Atomic uint32_t take_cost_next;
	/* (iOS) the app is in the background: no GPU work, which iOS refuses
	there (host_metal_background) */
	_Atomic int background;
	/* (macOS) the window is hidden (window_visibility_read): the link's
	refreshes, seldom or none, show nothing, and hidden_refresh takes the
	frames on the grid of its last deadline (the link's thread's), from that
	thread's run loop; the refreshes so taken, and the times the
	window was hidden, since the last log */
	_Atomic int hidden;
	double last_deadline;
	CFRunLoopRef link_run_loop;
	uint32_t hidden_taken;
	_Atomic uint32_t hidden_times;

	/* pacing, since the last log */
	double stats_interval, stats_since, started;
	uint32_t ticks, frames_presented, idle_presented, skipped, waits, dropped;
	/* the refreshes without a new frame by what the render thread was doing:
	waiting for the GPU to finish a frame, for an image, playing the stream,
	or waiting for the game's */
	uint32_t skipped_gpu, skipped_image, skipped_playing, skipped_game;
	_Atomic uint32_t shown, late, intervals;
	/* (HALO_METAL_STATS) intervals over HITCH_SECONDS; the shaders and
	pipelines made by the time each queued image's frame ended, and by the
	time the frame shown last did */
	_Atomic uint32_t hitches;
	struct xgpu_metal_compile_totals compiled[PRESENT_IMAGES], compiled_before;
	_Atomic uint64_t interval_sum_us, interval_minimum_us, interval_maximum_us;
	/* the presentations' GPU time, their wait from commit to the GPU's
	start, and those shown after the refresh the link drew them for */
	_Atomic uint64_t present_gpu_ns, present_queued_ns, present_queued_most_ns;
	_Atomic uint32_t present_buffers, missed;
	/* presentations whose GPU work ended after their target time less a
	millisecond (the display's latch), and the least slack */
	_Atomic uint32_t present_gpu_late;
	_Atomic int64_t present_slack_least_us;
	double last_presented;
	/* the link's callbacks more than 1.5 refreshes after the last: with
	every drawable still to reach the screen, with some free, and those
	right after another such */
	double last_tick, last_target;
	/* of those, the ones whose target time skipped a refresh too (the link's
	choice), and those for the next refresh (delivered late) */
	uint32_t gaps_target_skipped, gaps_delivered_late;
	uint32_t gaps_starved, gaps_free, gaps_following, gaps_after_slow;
	/* the last callback's time from its start to its return, and the most */
	double last_callback_seconds, callback_most_seconds;
	BOOL last_gap;
	_Atomic int drawables_pending;
	/* (the latency line, each second: latency_log) the frames queued for
	the display since the last; at each, the game's frames handed over and
	not done on the GPU (the ring's submitted less retired), summed and the
	most; the most drawables waiting to reach the screen; the line's last
	time (the link's thread's) */
	_Atomic uint32_t second_frames, second_ahead_sum, second_ahead_most, second_drawables_most;
	double second_since;
	/* (the path to the display: present_path_note) the game's frames since
	the last line by their time from the presentation's GPU work done to on
	screen (SHOWN_AFTER_STEP_MS each, the last all later ones), and the
	seconds counted since the window's conditions were last looked at */
	_Atomic uint32_t shown_after[SHOWN_AFTER_STEPS];
	int path_seen_seconds;
	/* each queued image's frame's input time (host_render_stream_frame_input) */
	uint64_t frame_input[PRESENT_IMAGES];
	uint64_t frame_ready[PRESENT_IMAGES];
	/* (paced) the game's frames' GPU work done, on the game's clock, by
	their number (host_metal_present_signal), for the take that finds
	them (host_render_stream_frame_displayed) */
	_Atomic uint64_t frame_finished_ns[8], frame_finished_number[8];
} presentation = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.freed = PTHREAD_COND_INITIALIZER,
};

/* ---------- display.hdr */

static float bits_float(uint32_t bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

static uint32_t float_bits(float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* (the main thread) the window's screen's headroom, for the presentation and
the guest (host_render_stream_display_hdr) */
static void display_hdr_read(void)
{
	float potential = 1.0f, current = 1.0f;

	if (presentation.edr_override > 0.0f)
	{
		potential = current = presentation.edr_override;
	}
	else if (presentation.window)
	{
#if TARGET_OS_IPHONE
		UIWindow *native = (__bridge UIWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(presentation.window),
			SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
		UIScreen *screen = native.windowScene.screen ? native.windowScene.screen : UIScreen.mainScreen;

		potential = (float)screen.potentialEDRHeadroom;
		current = (float)screen.currentEDRHeadroom;
#else
		NSWindow *native = (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(presentation.window),
			SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
		NSScreen *screen = native.screen ? native.screen : NSScreen.mainScreen;

		potential = (float)screen.maximumPotentialExtendedDynamicRangeColorComponentValue;
		current = (float)screen.maximumExtendedDynamicRangeColorComponentValue;
#endif
	}
	if (!(potential >= 1.0f))
		potential = 1.0f;
	if (!(current >= 1.0f))
		current = 1.0f;
	if (bits_float(atomic_load(&presentation.edr_potential)) != potential)
		host_logf(HOST_LOG_INFO, "metal: the display's EDR headroom: %.2f potential, %.2f now", potential, current);
	atomic_store(&presentation.edr_potential, float_bits(potential));
	atomic_store(&presentation.edr_current, float_bits(current));
	/* (the guest shows and logs the display's peak: its potential headroom,
	which the headroom now, the tone map's, rises toward as EDR content is
	shown; macOS and iOS give no nits: EDR's 1.0 taken as
	XGPU_HDR_EDR_WHITE_NITS) */
	host_render_stream_display_hdr(potential > XGPU_HDR_DISPLAY_HEADROOM, potential, XGPU_HDR_EDR_WHITE_NITS, 0);
}

void host_metal_hdr_override(float headroom)
{
	presentation.edr_override = headroom;
	atomic_store(&presentation.edr_potential, float_bits(headroom > 1.0f ? headroom : 1.0f));
	atomic_store(&presentation.edr_current, float_bits(headroom > 1.0f ? headroom : 1.0f));
	host_render_stream_display_hdr(headroom > XGPU_HDR_DISPLAY_HEADROOM, headroom > 1.0f ? headroom : 1.0f,
		XGPU_HDR_EDR_WHITE_NITS, 0);
}

void host_metal_hdr_state(int active, int mode, int paper_white_nits, int paper_white, int ui_nits)
{
	atomic_store(&presentation.hdr_active, active);
	atomic_store(&presentation.hdr_mode, mode);
	atomic_store(&presentation.hdr_paper_white_nits, paper_white_nits);
	atomic_store(&presentation.hdr_paper_white, paper_white);
	atomic_store(&presentation.hdr_ui_nits, ui_nits > 0 ? ui_nits : 0);
}

void host_metal_hdr_sdr_curve(int curve)
{
	atomic_store(&presentation.hdr_sdr_curve, curve);
}

void host_metal_hdr_gamut(int expanded)
{
	atomic_store(&presentation.hdr_gamut, expanded != 0);
}

void host_metal_hdr_peak_nits(int nits)
{
	atomic_store(&presentation.hdr_peak_nits, nits > 0 ? nits : 0);
}

/* the layer is EDR's while the frame is drawn in HDR and the display has
headroom at all (an SDR panel's dimmed white has some: display.hdr "on") */
static BOOL edr_wanted(void)
{
	return atomic_load(&presentation.hdr_active) && bits_float(atomic_load(&presentation.edr_potential)) > 1.0f;
}

void host_metal_hdr_frame(struct xgpu_hdr_frame *frame)
{
	float current = bits_float(atomic_load(&presentation.edr_current));
	/* (paper white over the system's SDR white, EDR's 1.0) */
	float paper_white = xgpu_hdr_paper_white_nits(atomic_load(&presentation.hdr_paper_white_nits),
		atomic_load(&presentation.hdr_paper_white), XGPU_HDR_EDR_WHITE_NITS) / XGPU_HDR_EDR_WHITE_NITS;

	if (presentation.edr_override > 0.0f && !presentation.window)
		current = presentation.edr_override;
	/* (a peak of the player's, over EDR's white: no more than the layer
	shows, which clips past its headroom) */
	if (atomic_load(&presentation.hdr_peak_nits) > 0)
	{
		float peak = xgpu_hdr_peak_headroom(atomic_load(&presentation.hdr_peak_nits), current, XGPU_HDR_EDR_WHITE_NITS);

		if (peak < current)
			current = peak;
	}
	memset(frame, 0, sizeof(*frame));
	frame->mode = atomic_load(&presentation.hdr_mode);
	frame->output = XGPU_HDR_OUTPUT_SDR;
	frame->paper_white = 1.0f;
	frame->peak = 1.0f;
	frame->ui = 1.0f;
	if (!(paper_white > 0.0f))
		paper_white = 1.0f;
	/* (the replay's, which has no window, as its layer would be) */
	if (edr_wanted() || (presentation.edr_override > 0.0f && !presentation.window && atomic_load(&presentation.hdr_active)))
	{
		/* (paper white no brighter than the display can show) */
		if (paper_white > current)
			paper_white = current;
		frame->output = XGPU_HDR_OUTPUT_EXTENDED_LINEAR;
		frame->sdr_curve = xgpu_hdr_sdr_curve_of(atomic_load(&presentation.hdr_sdr_curve), 1);
		/* (display.hdr_gamut: EDR's colour space is Display P3's, #1124) */
		frame->gamut = atomic_load(&presentation.hdr_gamut);
		frame->gamut_target = 0.0f;
		frame->paper_white = paper_white;
		frame->peak = current / paper_white;
		/* (the UI's white, no brighter than the display either) */
		frame->ui = xgpu_hdr_ui_white((float)atomic_load(&presentation.hdr_ui_nits) / XGPU_HDR_EDR_WHITE_NITS,
			paper_white, current);
	}
}

void host_metal_gamma(float gamma)
{
	atomic_store(&presentation.gamma, float_bits(gamma));
}

void host_metal_color_filter(uint32_t value)
{
	atomic_store(&presentation.color_filter, value);
}

/* display.gamma's power for an SDR drawable (one over the setting), or 0
where the setting is 1: none, the presentation's own pipeline */
static float gamma_power(void)
{
	float gamma = bits_float(atomic_load(&presentation.gamma));

	return gamma > 0.0f && gamma != 1.0f && presentation.sdr_pipeline ? 1.0f / gamma : 0.0f;
}

/* a colour's channel (the frame's values) as an EDR drawable takes it:
linear, times the UI's white; as it is for an SDR one, curved by
display.gamma as the frame is */
static float edr_value(id<CAMetalDrawable> drawable, float value)
{
	struct xgpu_hdr_frame frame;
	float power;

	if (drawable.texture.pixelFormat != MTLPixelFormatRGBA16Float)
		return (power = gamma_power()) > 0.0f && value > 0.0f ? powf(value, power) : value;
	host_metal_hdr_frame(&frame);
	return xgpu_hdr_linear(value) * (frame.output == XGPU_HDR_OUTPUT_SDR ? 1.0f : frame.paper_white * frame.ui);
}

/* the layer's colour space: extended linear sRGB for EDR, else sRGB. Never
none: a layer without one is not colour matched, so a wide-gamut (P3)
display would show the frame's sRGB in its own, wider gamut, oversaturated */
static void layer_space_set(BOOL edr)
{
	CGColorSpaceRef space = CGColorSpaceCreateWithName(edr ? kCGColorSpaceExtendedLinearSRGB : kCGColorSpaceSRGB);

	presentation.layer.colorspace = space;
	CGColorSpaceRelease(space);
}

/* (the presentation thread, before it draws into the drawable) the layer
made EDR's or SDR's as the frame wants: the next drawables are */
static void layer_hdr_choose(void)
{
	BOOL wanted = edr_wanted();

	if (wanted == presentation.layer_edr)
		return;
	presentation.layer_edr = wanted;
	presentation.layer.wantsExtendedDynamicRangeContent = wanted;
	presentation.layer.pixelFormat = wanted ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
	layer_space_set(wanted);
	host_logf(HOST_LOG_INFO, "metal: the window's layer: %s", wanted ? "EDR (half floats, extended linear sRGB)" : "SDR");
}

/* a post function (xgpu_metal_post_shaders.h), the app's library's, or
compiled from its source */
static id<MTLFunction> post_function(int which)
{
	const struct xgpu_metal_post_function *function = &xgpu_metal_post_functions[which];
	NSString *name = @(function->entry);
	id<MTLFunction> found = [xgpu_metal_library() newFunctionWithName:name];
	MTLCompileOptions *options;
	id<MTLLibrary> library;
	NSError *error = nil;

	if (found)
		return found;
	options = [MTLCompileOptions new];
	if (@available(macOS 15.0, iOS 18.0, *))
		options.mathMode = MTLMathModeSafe;
	else
		options.fastMathEnabled = NO;
	library = [xgpu_metal_device() newLibraryWithSource:[[NSString alloc] initWithBytes:function->source
		length:function->size encoding:NSUTF8StringEncoding] options:options error:&error];
	if (!library)
		host_logf(HOST_LOG_ERROR, "metal: %s: %s", function->entry, error.localizedDescription.UTF8String);
	return [library newFunctionWithName:name];
}

int host_metal_window_active(void)
{
	return atomic_load(&presentation.active);
}

void host_metal_loading_art(void *context, const uint8_t *rgba)
{
	(void)context;
	pthread_mutex_lock(&presentation.lock);
	loading_art_set(&presentation.loading_art, rgba);
	presentation.loading_texture_valid = NO;
	pthread_mutex_unlock(&presentation.lock);
}

void host_metal_loading_art_source(void *context, const uint8_t *rgba)
{
	(void)context;
	pthread_mutex_lock(&presentation.lock);
	loading_art_source(&presentation.loading_art, rgba);
	presentation.loading_texture_valid = NO;
	pthread_mutex_unlock(&presentation.lock);
}

void host_metal_loading_progress(void *context, float progress)
{
	(void)context;
	pthread_mutex_lock(&presentation.lock);
	loading_art_progress(&presentation.loading_art, progress);
	pthread_mutex_unlock(&presentation.lock);
}

void host_metal_loading_mode(void *context, int follow_progress)
{
	(void)context;
	pthread_mutex_lock(&presentation.lock);
	loading_art_follow(&presentation.loading_art, follow_progress ? 1u : 0u);
	pthread_mutex_unlock(&presentation.lock);
}

void host_metal_loading_caption(void *context, const unsigned char *coverage, uint32_t width, uint32_t height)
{
	/* (the sharp frame the GPU's but under a wait's caption, which the
	processor draws at the drawable's pixels over the processor's frame) */
	pthread_mutex_lock(&presentation.lock);
	loading_art_gpu(&presentation.loading_art, presentation.loading_gpu && !coverage);
	pthread_mutex_unlock(&presentation.lock);
	(void)context;
	pthread_mutex_lock(&presentation.lock);
	loading_art_caption(&presentation.loading_art, coverage, width, height);
	presentation.caption_drawn = 0;
	presentation.loading_texture_valid = NO;
	pthread_mutex_unlock(&presentation.lock);
}

void host_metal_loading_scene(void *context, const void *data, uint32_t bytes)
{
	(void)context;
	pthread_mutex_lock(&presentation.lock);
	loading_art_scene(&presentation.loading_art, bytes ? data : NULL, bytes);
	presentation.loading_texture_valid = NO;
	pthread_mutex_unlock(&presentation.lock);
}

static void loading_upload_initialize(void)
{
	MTLTextureDescriptor *description;
	/* (the 480 rows' widest frame, or the trail's two: larger ones as a
	frame needs them, loading_upload_buffer) */
	NSUInteger size = (NSUInteger)LOADING_ART_FRAME_MAXIMUM_WIDTH * LOADING_ART_GPU_DYNAMIC_ROWS * 4;
	int index;

	description = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
		width:LOADING_ART_FRAME_WIDTH height:LOADING_ART_FRAME_HEIGHT mipmapped:NO];
	description.storageMode = MTLStorageModePrivate;
	description.usage = MTLTextureUsageShaderRead;
	presentation.loading_texture = [xgpu_metal_device() newTextureWithDescriptor:description];
	for (index = 0; index < LOADING_UPLOADS; index++)
		presentation.loading_uploads[index] = [xgpu_metal_device() newBufferWithLength:size
			options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
}

/* an upload buffer of at least `bytes` (the one at index, made again larger
where it must be) */
static id<MTLBuffer> loading_upload_buffer(int index, NSUInteger bytes)
{
	if (!presentation.loading_uploads[index] || presentation.loading_uploads[index].length < bytes)
		presentation.loading_uploads[index] = [xgpu_metal_device() newBufferWithLength:bytes
			options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
	return presentation.loading_uploads[index];
}

/* a texture of the loading screen's (RGBA8), its texels given (NULL: none,
a target the GPU draws, private) */
static id<MTLTexture> loading_gpu_texture(NSUInteger width, NSUInteger height, const uint8_t *texels)
{
	MTLTextureDescriptor *description = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
		width:width height:height mipmapped:NO];
	id<MTLTexture> texture;

	description.usage = MTLTextureUsageShaderRead | (texels ? 0 : MTLTextureUsageRenderTarget);
	if (!texels)
		description.storageMode = MTLStorageModePrivate;
	texture = [xgpu_metal_device() newTextureWithDescriptor:description];
	if (texture && texels)
		[texture replaceRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0 withBytes:texels
			bytesPerRow:width * 4];
	return texture;
}

/* one of the programs drawn into a target over its whole */
static void loading_gpu_pass(id<MTLCommandBuffer> buffer, id<MTLRenderPipelineState> pipeline, id<MTLTexture> target,
	id<MTLTexture> const textures[4], const float uniforms[5][4])
{
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	struct xgpu_metal_post_uniforms block;
	id<MTLRenderCommandEncoder> encoder;
	int index;

	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	encoder = [buffer renderCommandEncoderWithDescriptor:pass];
	memset(&block, 0, sizeof(block));
	memcpy(block.metrics, uniforms[0], sizeof(block.metrics));
	memcpy(block.bounds, uniforms[1], sizeof(block.bounds));
	memcpy(block.hdr, uniforms[2], sizeof(block.hdr));
	memcpy(block.window, uniforms[3], sizeof(block.window));
	memcpy(block.panini, uniforms[4], sizeof(block.panini));
	[encoder setRenderPipelineState:pipeline];
	[encoder setViewport:(MTLViewport){ 0.0, 0.0, target.width, target.height, 0.0, 1.0 }];
	for (index = 0; index < 4; index++)
	{
		[encoder setFragmentTexture:textures[index] atIndex:(NSUInteger)index];
		[encoder setFragmentSamplerState:presentation.present_sampler atIndex:(NSUInteger)index];
	}
	[encoder setFragmentBytes:&block length:sizeof(block) atIndex:XGPU_METAL_BUFFER_DRAW_UNIFORMS];
	[encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[encoder endEncoding];
}

/* The sharp frame (the last render left it to the GPU) drawn into the
loading texture, its textures brought up to date first (the table once, the
still layers once a load, the trail at each step through upload buffer
`index`, which is then busy until the buffer is done); NO if it cannot be.
With the presentation's lock. */
static BOOL loading_gpu_draw(id<MTLCommandBuffer> buffer, int index, BOOL *uploaded)
{
	struct loading_art *art = &presentation.loading_art;
	struct loading_art_hd *hd = &art->hd;
	id<MTLTexture> textures[4];
	float uniforms[5][4];

	*uploaded = NO;
	if (!presentation.loading_table)
	{
		static uint8_t table[LOADING_ART_GPU_TABLE_WIDTH * LOADING_ART_GPU_TABLE_HEIGHT * 4];

		loading_art_hd_table(art, table);
		presentation.loading_table = loading_gpu_texture(LOADING_ART_GPU_TABLE_WIDTH, LOADING_ART_GPU_TABLE_HEIGHT, table);
		if (!presentation.loading_table)
			return NO;
	}
	if (!presentation.loading_still || presentation.loading_still.width != hd->width ||
		presentation.loading_still.height != hd->height)
		presentation.loading_still_serial = 0;
	if (presentation.loading_still_serial != hd->serial)
	{
		unsigned int left, top, right, bottom;
		const uint8_t *words = loading_art_hd_words(art, &left, &top, &right, &bottom);

		if (hd->packed_ready)
		{
			presentation.loading_still = loading_gpu_texture(hd->width, hd->height, hd->packed);
			loading_art_hd_packed_done(art);
		}
		else if (hd->picture)
		{
			const uint8_t *picture = art->source ? art->source : art->picture;
			unsigned int picture_width = art->source ? LOADING_ART_SOURCE_WIDTH : LOADING_ART_WIDTH;
			unsigned int picture_height = art->source ? LOADING_ART_SOURCE_HEIGHT : LOADING_ART_HEIGHT;
			id<MTLTexture> source = loading_gpu_texture(picture_width, picture_height, picture);

			memset(uniforms, 0, sizeof(uniforms));
			loading_art_hd_picture_uniforms(art, picture_width, picture_height, uniforms);
			presentation.loading_still = loading_gpu_texture(hd->width, hd->height, NULL);
			if (!source || !presentation.loading_still)
				return NO;
			textures[0] = textures[1] = textures[2] = textures[3] = source;
			loading_gpu_pass(buffer, presentation.loading_gpu_picture, presentation.loading_still, textures, uniforms);
		}
		else
			return NO;
		if (!presentation.loading_still)
			return NO;
		presentation.loading_words = words ? loading_gpu_texture(right - left, bottom - top, words) : nil;
		presentation.loading_still_serial = hd->serial;
	}
	if (!presentation.loading_dynamic || presentation.loading_dynamic.width != art->width)
	{
		presentation.loading_dynamic = loading_gpu_texture(art->width, LOADING_ART_GPU_DYNAMIC_ROWS, NULL);
		presentation.loading_steps = hd->steps - 1;
	}
	if (!presentation.loading_dynamic)
		return NO;
	if (presentation.loading_steps != hd->steps)
	{
		NSUInteger bytes = (NSUInteger)art->width * LOADING_ART_GPU_DYNAMIC_ROWS * 4;
		id<MTLBuffer> upload = loading_upload_buffer(index, bytes);
		id<MTLBlitCommandEncoder> blit;

		if (!upload)
			return NO;
		loading_art_hd_dynamic(art, upload.contents);
		blit = [buffer blitCommandEncoder];
		[blit copyFromBuffer:upload sourceOffset:0 sourceBytesPerRow:art->width * 4 sourceBytesPerImage:0
			sourceSize:MTLSizeMake(art->width, LOADING_ART_GPU_DYNAMIC_ROWS, 1) toTexture:presentation.loading_dynamic
			destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
		[blit endEncoding];
		presentation.loading_steps = hd->steps;
		*uploaded = YES;
	}
	if (!presentation.loading_texture || presentation.loading_texture.width != hd->width ||
		presentation.loading_texture.height != hd->height || !(presentation.loading_texture.usage & MTLTextureUsageRenderTarget))
		presentation.loading_texture = loading_gpu_texture(hd->width, hd->height, NULL);
	if (!presentation.loading_texture)
		return NO;
	loading_art_hd_uniforms(art, uniforms);
	textures[0] = presentation.loading_dynamic;
	textures[1] = presentation.loading_still;
	textures[2] = presentation.loading_table;
	textures[3] = presentation.loading_words ? presentation.loading_words : presentation.loading_table;
	loading_gpu_pass(buffer, presentation.loading_gpu_frame, presentation.loading_texture, textures, uniforms);
	return YES;
}

static id<MTLTexture> loading_upload(id<MTLCommandBuffer> buffer,
	const struct loading_presentation_frame *frame, NSUInteger screen_width, NSUInteger screen_height)
{
	id<MTLTexture> texture = nil;
	id<MTLBuffer> upload = nil;
	id<MTLBlitCommandEncoder> blit;
	const uint8_t *pixels;
	unsigned int width, height;
	int index;

	pthread_mutex_lock(&presentation.lock);
	/* (the frame at the screen's shape, at its rows where the loading
	screen draws them sharp: a texture of its size) */
	loading_art_width(&presentation.loading_art, (unsigned int)screen_width, (unsigned int)screen_height);
	width = loading_art_frame_width(&presentation.loading_art);
	height = loading_art_frame_height(&presentation.loading_art);
	for (index = 0; index < LOADING_UPLOADS; index++)
	{
		if (presentation.loading_uploads[index] && !presentation.loading_upload_busy[index])
			break;
	}
	pixels = presentation.loading_texture && index < LOADING_UPLOADS ?
		loading_art_render(&presentation.loading_art, frame) : NULL;
	presentation.loading_pixels = pixels;
	/* (the sharp frame the GPU's: drawn into the loading texture here) */
	if (pixels && loading_art_hd_gpu_drawn(&presentation.loading_art))
	{
		BOOL uploaded = NO;

		presentation.loading_pixels = NULL;
		presentation.loading_texture_valid = loading_gpu_draw(buffer, index, &uploaded);
		if (!presentation.loading_texture_valid)
		{
			/* (it cannot be: the processor draws it from the next frame on) */
			host_logf(HOST_LOG_WARN, "metal: the loading screen's sharp frame cannot be drawn on the GPU: "
				"the processor draws it");
			presentation.loading_gpu = NO;
			loading_art_gpu(&presentation.loading_art, 0);
		}
		texture = presentation.loading_texture_valid ? presentation.loading_texture : nil;
		if (uploaded)
			presentation.loading_upload_busy[index] = YES;
		pthread_mutex_unlock(&presentation.lock);
		if (uploaded)
			[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
				(void)done;
				pthread_mutex_lock(&presentation.lock);
				presentation.loading_upload_busy[index] = NO;
				pthread_mutex_unlock(&presentation.lock);
			}];
		return texture;
	}
	/* (what the render gave: the sharp frame's size, or, without its
	memory, the 480 rows') */
	if (pixels)
	{
		width = loading_art_output_width(&presentation.loading_art);
		height = loading_art_output_height(&presentation.loading_art);
	}
	if (presentation.loading_texture && (presentation.loading_texture.width != width ||
		presentation.loading_texture.height != height))
	{
		MTLTextureDescriptor *description = [MTLTextureDescriptor
			texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height
			mipmapped:NO];

		description.storageMode = MTLStorageModePrivate;
		description.usage = MTLTextureUsageShaderRead;
		presentation.loading_texture = [xgpu_metal_device() newTextureWithDescriptor:description];
		presentation.loading_texture_valid = NO;
	}
	if (presentation.loading_texture && index < LOADING_UPLOADS)
	{
		if (pixels && host_loading_capture_due(frame))
			host_loading_capture_write(frame, pixels, width, height, 0, 0);
		if (pixels)
			upload = loading_upload_buffer(index, (NSUInteger)width * height * 4);
		if (pixels && upload)
		{
			memcpy(upload.contents, pixels, (size_t)width * height * 4);
			presentation.loading_upload_busy[index] = YES;
			presentation.loading_texture_valid = YES;
		}
		else
		{
			presentation.loading_texture_valid = NO;
		}
	}
	if (presentation.loading_texture_valid)
		texture = presentation.loading_texture;
	pthread_mutex_unlock(&presentation.lock);
	if (!upload)
		return texture;
	/* Uploads and all sampling share the presentation queue. A later game
	aside cannot delay them, and CPU writes never reuse an in-flight buffer. */
	blit = [buffer blitCommandEncoder];
	[blit copyFromBuffer:upload sourceOffset:0 sourceBytesPerRow:width * 4
		sourceBytesPerImage:0 sourceSize:MTLSizeMake(width, height, 1)
		toTexture:texture destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
	[blit endEncoding];
	[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
		(void)done;
		pthread_mutex_lock(&presentation.lock);
		presentation.loading_upload_busy[index] = NO;
		pthread_mutex_unlock(&presentation.lock);
	}];
	return texture;
}

/* HALO_LOADING_CAPTURE_DIR's pictures of the loading screen as it is shown
(the frame scaled, the caption over it at the drawable's pixels), beside
its frames' (host_loading_capture.h): the drawable read back once drawn, as
screen-<epoch>-<serial>.ppm, every HALO_LOADING_SCREEN_EVERY frames of a
load (60: a second's; 0: none); the drawable's BGRA8 only. */
static void loading_screen_capture(id<MTLCommandBuffer> buffer, id<MTLTexture> texture,
	const struct loading_presentation_frame *frame)
{
	static int checked;
	static unsigned every;
	static const char *directory;
	id<MTLBuffer> pixels;
	id<MTLBlitCommandEncoder> blit;
	NSUInteger width = texture.width, height = texture.height;
	unsigned long long epoch = frame->epoch, serial = frame->serial;
	char *path;

	if (!checked)
	{
		const char *value = getenv("HALO_LOADING_SCREEN_EVERY");

		directory = getenv("HALO_LOADING_CAPTURE_DIR");
		every = value ? (unsigned)strtoul(value, NULL, 10) : 60;
		checked = 1;
	}
	if (!directory || !*directory || !every || frame->serial % every || texture.framebufferOnly ||
		texture.pixelFormat != MTLPixelFormatBGRA8Unorm)
		return;
	pixels = [xgpu_metal_device() newBufferWithLength:width * height * 4 options:MTLResourceStorageModeShared];
	if (!pixels || asprintf(&path, "%s/screen-%llu-%llu.ppm", directory, epoch, serial) < 0)
		return;
	blit = [buffer blitCommandEncoder];
	[blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
		sourceSize:MTLSizeMake(width, height, 1) toBuffer:pixels destinationOffset:0
		destinationBytesPerRow:width * 4 destinationBytesPerImage:width * height * 4];
	[blit endEncoding];
	[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
		FILE *file = fopen(path, "wb");
		const unsigned char *bgra = pixels.contents;
		unsigned char *row = malloc(width * 3);
		NSUInteger x, y;

		(void)done;
		if (file && row)
		{
			fprintf(file, "P6\n%lu %lu\n255\n", (unsigned long)width, (unsigned long)height);
			for (y = 0; y < height; y++)
			{
				for (x = 0; x < width; x++)
				{
					row[x * 3] = bgra[(y * width + x) * 4 + 2];
					row[x * 3 + 1] = bgra[(y * width + x) * 4 + 1];
					row[x * 3 + 2] = bgra[(y * width + x) * 4];
				}
				fwrite(row, 3, width, file);
			}
			host_load_trace("loading.screen_capture", "epoch=%llu serial=%llu path=%s", epoch, serial, path);
		}
		if (file)
			fclose(file);
		free(row);
		free(path);
	}];
}

/* The caption over the loading frame shown `shown_width` by `shown_height`
pixels: its texture, at those pixels (loading_art_caption_shown), and its
place in them; nil: none. */
static id<MTLTexture> loading_caption_upload(id<MTLCommandBuffer> buffer, NSUInteger shown_width,
	NSUInteger shown_height, unsigned int *left, unsigned int *top)
{
	id<MTLTexture> texture = nil;
	const uint8_t *tile = NULL;
	unsigned int width = 0, height = 0;
	int index = LOADING_UPLOADS;

	pthread_mutex_lock(&presentation.lock);
	if (presentation.loading_pixels)
	{
		/* (this refresh's frame: its caption made again, the background
		under it the frame's) */
		tile = loading_art_caption_shown(&presentation.loading_art, presentation.loading_pixels,
			(unsigned int)shown_width, (unsigned int)shown_height, left, top, &width, &height);
		presentation.caption_drawn = 0;
		for (index = 0; tile && index < LOADING_UPLOADS; index++)
		{
			if (!presentation.caption_busy[index])
				break;
		}
		if (tile && index < LOADING_UPLOADS)
		{
			texture = presentation.caption_textures[index];
			if (!texture || texture.width != width || texture.height != height)
			{
				MTLTextureDescriptor *description = [MTLTextureDescriptor
					texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height
					mipmapped:NO];

				description.storageMode = MTLStorageModeShared;
				description.usage = MTLTextureUsageShaderRead;
				texture = [xgpu_metal_device() newTextureWithDescriptor:description];
				presentation.caption_textures[index] = texture;
			}
			if (texture)
			{
				[texture replaceRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0 withBytes:tile
					bytesPerRow:width * 4];
				presentation.caption_drawn = index + 1;
				presentation.caption_left = *left;
				presentation.caption_top = *top;
			}
		}
	}
	else if (presentation.caption_drawn)
	{
		/* (the frame shown again: its caption too) */
		index = presentation.caption_drawn - 1;
		texture = presentation.caption_textures[index];
		*left = presentation.caption_left;
		*top = presentation.caption_top;
	}
	if (texture)
		presentation.caption_busy[index]++;
	pthread_mutex_unlock(&presentation.lock);
	if (texture)
	{
		[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
			(void)done;
			pthread_mutex_lock(&presentation.lock);
			presentation.caption_busy[index]--;
			pthread_mutex_unlock(&presentation.lock);
		}];
	}
	return texture;
}

int host_metal_loading_owned(void *context)
{
	int owned;

	(void)context;
	pthread_mutex_lock(&presentation.lock);
	owned = atomic_load(&presentation.active) && presentation.loading_pipeline &&
		presentation.loading.active && !presentation.loading.ready;
	pthread_mutex_unlock(&presentation.lock);
	return owned;
}

uint64_t host_metal_loading(void *context, const struct loading_presentation_frame *frame)
{
	uint64_t serial;
	int discarded = 0;

	(void)context;
	pthread_mutex_lock(&presentation.lock);
	if (frame->ready && !presentation.loading.ready)
	{
		/* Only images queued after readiness can be the first game picture. */
		while (presentation.queued)
		{
			presentation.image_states[presentation.queue[--presentation.queued]] = _image_free;
			discarded++;
		}
		pthread_cond_broadcast(&presentation.freed);
	}
	serial = presentation.loading.epoch == frame->epoch ? presentation.loading.serial : 0;
	presentation.loading = *frame;
	presentation.loading.serial = serial;
	pthread_mutex_unlock(&presentation.lock);
	while (discarded-- > 0)
		host_render_stream_frame_taken();
	/* (vsync off: the link, let go while the game's frames come, draws the
	loading screen's pictures) */
	if (frame->active && !frame->ready && atomic_load(&presentation.immediate))
		immediate_request();
	return presentation.refresh_rate > 0.0f ? (uint64_t)(1e9 / presentation.refresh_rate) : 16666667ull;
}

/* the picture is shown smaller than it is (supersampling) either way: the
last pass scales it down by its area (#1117) and in light (#1224), where
the sampler, 2's too, would average the codes */
static BOOL area_scaled(id<MTLTexture> picture, MTLViewport viewport)
{
	return (double)picture.width > viewport.width + 0.5 || (double)picture.height > viewport.height + 0.5;
}

/* A picture drawn into the viewport, as the drawable's layer wants it. */
static void present_draw(id<MTLRenderCommandEncoder> encoder, id<CAMetalDrawable> drawable, id<MTLTexture> picture,
	MTLViewport viewport)
{
	[encoder setViewport:viewport];
	[encoder setFragmentTexture:picture atIndex:0];
	[encoder setFragmentSamplerState:presentation.present_sampler atIndex:0];
	if (drawable.texture.pixelFormat == MTLPixelFormatRGBA16Float && presentation.edr_pipeline)
	{
		/* display.hdr: the frame encoded for the EDR layer (xgpu_hdr.c) */
		struct xgpu_metal_post_uniforms uniforms;
		struct xgpu_hdr_frame frame;

		host_metal_hdr_frame(&frame);
		memset(&uniforms, 0, sizeof(uniforms));
		uniforms.metrics[0] = (float)viewport.originX;
		uniforms.metrics[1] = (float)viewport.originY;
		uniforms.metrics[2] = 1.0f / (float)viewport.width;
		uniforms.metrics[3] = 1.0f / (float)viewport.height;
		uniforms.bounds[0] = (float)picture.width;
		uniforms.bounds[1] = (float)picture.height;
		uniforms.bounds[2] = uniforms.bounds[3] = 1.0f;
		uniforms.window[2] = 1.0f;
		uniforms.hdr[0] = frame.output == XGPU_HDR_OUTPUT_SDR ? 1.0f : frame.paper_white;
		uniforms.hdr[1] = frame.output == XGPU_HDR_OUTPUT_SDR ? 1.0f : frame.peak;
		uniforms.hdr[2] = (float)XGPU_HDR_OUTPUT_EXTENDED_LINEAR;
		uniforms.hdr[3] = frame.output == XGPU_HDR_OUTPUT_SDR ? 1.0f : frame.ui;
		uniforms.window[0] = (float)frame.sdr_curve;
		uniforms.window[3] = frame.output == XGPU_HDR_OUTPUT_SDR ? 0.0f : frame.black;
		uniforms.gamut[0] = frame.output != XGPU_HDR_OUTPUT_SDR && frame.gamut ? 1.0f : 0.0f;
		uniforms.gamut[1] = frame.gamut_target;
		(void)xgpu_hdr_color_filter_rows(atomic_load(&presentation.color_filter), uniforms.filter);
		[encoder setRenderPipelineState:presentation.edr_pipeline];
		[encoder setFragmentBytes:&uniforms length:sizeof(uniforms) atIndex:XGPU_METAL_BUFFER_DRAW_UNIFORMS];
		[encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	}
	else if (drawable.texture.pixelFormat == MTLPixelFormatBGRA8Unorm && presentation.sdr_pipeline &&
		(gamma_power() > 0.0f || atomic_load(&presentation.color_filter) || picture.pixelFormat == MTLPixelFormatRGBA16Float ||
		picture.pixelFormat == MTLPixelFormatRGBA16Unorm || area_scaled(picture, viewport)))
	{
		/* display.gamma or display.color_filter, or a half-float or 16-bit frame (display.hdr "on"
		over SDR, display.output_depth): the frame curved and dithered to 8
		bits as it is drawn into the SDR layer (no pass of its own: this is
		the frame's last, #1108); a frame larger than the viewport, scaled
		down by its area there (#1117) */
		struct xgpu_metal_post_uniforms uniforms;
		float power = gamma_power();

		memset(&uniforms, 0, sizeof(uniforms));
		uniforms.metrics[0] = (float)viewport.originX;
		uniforms.metrics[1] = (float)viewport.originY;
		uniforms.metrics[2] = 1.0f / (float)viewport.width;
		uniforms.metrics[3] = 1.0f / (float)viewport.height;
		uniforms.bounds[0] = (float)picture.width;
		uniforms.bounds[1] = (float)picture.height;
		uniforms.bounds[2] = uniforms.bounds[3] = 1.0f;
		uniforms.hdr[0] = uniforms.hdr[1] = uniforms.hdr[3] = 1.0f;
		uniforms.hdr[2] = (float)XGPU_HDR_OUTPUT_SDR;
		uniforms.window[1] = 255.0f;
		uniforms.window[2] = power > 0.0f ? power : 1.0f;
		(void)xgpu_hdr_color_filter_rows(atomic_load(&presentation.color_filter), uniforms.filter);
		[encoder setRenderPipelineState:presentation.sdr_pipeline];
		[encoder setFragmentBytes:&uniforms length:sizeof(uniforms) atIndex:XGPU_METAL_BUFFER_DRAW_UNIFORMS];
		[encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	}
	else
	{
		[encoder setRenderPipelineState:presentation.present_pipeline];
		[encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
	}
}

/* ---------- the presentation images */

static void immediate_present(void);

/* (vsync off, macOS) immediate_present asked of the link's thread, once
until it runs: for a frame queued, or for the link's state again
(link_state_apply) as the loading screen starts or vsync turns on */
static void immediate_request(void)
{
	if (!presentation.link_run_loop || atomic_exchange(&presentation.immediate_pending, 1))
		return;
	CFRunLoopPerformBlock(presentation.link_run_loop, kCFRunLoopDefaultMode, ^{ immediate_present(); });
	CFRunLoopWakeUp(presentation.link_run_loop);
}

id<MTLTexture> host_metal_present_exchange(id<MTLTexture> picture)
{
	int index, found = -1;
	id<MTLTexture> replaced;
	BOOL dropped = NO;

	pthread_mutex_lock(&presentation.lock);
	for (;;)
	{
		struct timespec until;

		for (index = 0; index < PRESENT_IMAGES && found < 0; index++)
		{
			if (presentation.image_states[index] == _image_free)
				found = index;
		}
		if (found >= 0)
			break;
		/* (HALO_METAL_UNPACED: the oldest queued is dropped at once, so that
		the game draws as fast as the GPU and the render thread can: a
		measure of their work at their full speed) */
		if (presentation.unpaced && presentation.queued)
		{
			found = presentation.queue[0];
			memmove(presentation.queue, presentation.queue + 1, sizeof(int) * (size_t)(presentation.queued - 1));
			presentation.queued--;
			presentation.dropped++;
			dropped = YES;
			break;
		}
		presentation.waits++;
		atomic_store(&presentation.image_waiting, 1);
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_nsec += PRESENT_WAIT_MAXIMUM_NS;
		if (until.tv_nsec >= 1000000000L)
		{
			until.tv_sec++;
			until.tv_nsec -= 1000000000L;
		}
		if (pthread_cond_timedwait(&presentation.freed, &presentation.lock, &until) == ETIMEDOUT &&
			presentation.queued)
		{
			/* the display takes no frames (the window minimized, covered,
			or between the desktop and fullscreen): the oldest queued is
			dropped, so that the game goes on */
			found = presentation.queue[0];
			memmove(presentation.queue, presentation.queue + 1, sizeof(int) * (size_t)(presentation.queued - 1));
			presentation.queued--;
			presentation.dropped++;
			dropped = YES;
			break;
		}
	}
	atomic_store(&presentation.image_waiting, 0);
	replaced = presentation.images[found];
	presentation.images[found] = picture;
	presentation.image_states[found] = _image_queued;
	pthread_mutex_unlock(&presentation.lock);
	/* (a frame dropped is taken: the game's pacing, frame_pacing.h) */
	if (dropped)
		host_render_stream_frame_taken();
	return replaced && replaced.width == picture.width && replaced.height == picture.height &&
		replaced.pixelFormat == picture.pixelFormat && replaced.usage == picture.usage &&
		replaced.storageMode == picture.storageMode ? replaced : nil;
}

void host_metal_present_queue(id<MTLTexture> image, uint64_t frame)
{
	int index;
	BOOL queued = NO;

	pthread_mutex_lock(&presentation.lock);
	for (index = 0; image && index < PRESENT_IMAGES; index++)
	{
		if (presentation.images[index] == image && presentation.queued < PRESENT_IMAGES)
		{
			presentation.queue[presentation.queued++] = index;
			presentation.frame_input[index] = host_render_stream_frame_input();
			if (presentation.unpaced && presentation.frame_input[index])
			{
				struct timespec monotonic;
				uint64_t now;

				clock_gettime(CLOCK_MONOTONIC, &monotonic);
				now = (uint64_t)monotonic.tv_sec * 1000000000ull + (uint64_t)monotonic.tv_nsec;
				if (now > presentation.frame_input[index] && now - presentation.frame_input[index] < 1000000000ull)
					atomic_store(&presentation.take_costs_us[atomic_fetch_add(&presentation.take_cost_next, 1) %
						FRAME_PACING_COSTS], (uint32_t)((now - presentation.frame_input[index]) / 1000u));
			}
			presentation.frame_ready[index] = frame;
			queued = YES;
			{
				const struct xgpu_stream_ring *ring = host_render_stream_ring();
				uint32_t ahead = ring ? __atomic_load_n(&ring->frames_submitted, __ATOMIC_ACQUIRE) -
					__atomic_load_n(&ring->frames_retired, __ATOMIC_ACQUIRE) : 0;

				if (ahead > 64)
					ahead = 0;
				atomic_fetch_add(&presentation.second_frames, 1);
				atomic_fetch_add(&presentation.second_ahead_sum, ahead);
				if (ahead > atomic_load(&presentation.second_ahead_most))
					atomic_store(&presentation.second_ahead_most, ahead);
			}
			if (presentation.stats_interval > 0.0)
				xgpu_metal_compile_totals(&presentation.compiled[index]);
			presentation.frames_seen = YES;
			break;
		}
	}
	pthread_mutex_unlock(&presentation.lock);
	/* (a frame with nothing to show is taken at once) */
	if (!queued)
		host_render_stream_frame_taken();
	/* (vsync off: presented now, on the link's thread) */
	else if (atomic_load(&presentation.immediate))
		immediate_request();
}

static void image_release(int index)
{
	pthread_mutex_lock(&presentation.lock);
	presentation.image_states[index] = _image_free;
	pthread_cond_broadcast(&presentation.freed);
	pthread_mutex_unlock(&presentation.lock);
}

int host_metal_present_initialize(void)
{
	if (presentation.command_queue && presentation.render_event)
		return 1;
	presentation.command_queue = [xgpu_metal_device() newCommandQueue];
	presentation.render_event = [xgpu_metal_device() newEvent];
	if (!presentation.command_queue || !presentation.render_event)
	{
		host_logf(HOST_LOG_ERROR, "metal: could not create the presentation queue and event");
		return 0;
	}
	return 1;
}

/* The renderer signals before committing its frame, then publishes the image.
No presentation wait can therefore depend on a future uncommitted frame. */
void host_metal_present_signal(id<MTLCommandBuffer> buffer, uint64_t frame)
{
	uint64_t input = host_render_stream_frame_input();

	[buffer encodeSignalEvent:presentation.render_event value:frame];
	/* (the frame's cost, its GPU's work included: the paced game's budget,
	host_render_stream_frame_finished) */
	[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
		struct timespec monotonic;
		uint64_t finished;

		if (!(done.GPUEndTime > 0.0))
			return;
		clock_gettime(CLOCK_MONOTONIC, &monotonic);
		finished = (uint64_t)((done.GPUEndTime + (double)monotonic.tv_sec + monotonic.tv_nsec / 1e9 - CACurrentMediaTime()) * 1e9);
		atomic_store(&presentation.frame_finished_ns[frame % 8], finished);
		atomic_store(&presentation.frame_finished_number[frame % 8], frame);
		if (input && !presentation.unpaced)
			host_render_stream_frame_finished(input, finished);
	}];
}

id<MTLCommandBuffer> host_metal_present_buffer(uint64_t producer_frame)
{
	id<MTLCommandBuffer> buffer = [presentation.command_queue commandBuffer];

	if (producer_frame)
		[buffer encodeWaitForEvent:presentation.render_event value:producer_frame];
	return buffer;
}

/* ---------- pacing */

static double seconds_now(void)
{
	return CACurrentMediaTime();
}

/* a frame on screen this long after the last: a hitch, which
HALO_METAL_STATS logs with the shaders and pipelines made since the last
(two refreshes at 60 Hz, a frame missed, are 33.3 ms) */
#define HITCH_SECONDS 0.033

static void presented(double when, double target, const struct xgpu_metal_compile_totals *compiled)
{
	double previous = presentation.last_presented;

	if (when <= 0.0)
		return;
	/* (a refresh's tolerance: the times are the display's) */
	if (target > 0.0 && when > target + 0.001)
		atomic_fetch_add(&presentation.missed, 1);
	presentation.last_presented = when;
	atomic_fetch_add(&presentation.shown, 1);
	if (previous > 0.0)
	{
		uint64_t interval = (uint64_t)((when - previous) * 1e6);
		uint64_t minimum = atomic_load(&presentation.interval_minimum_us);

		atomic_fetch_add(&presentation.interval_sum_us, interval);
		atomic_fetch_add(&presentation.intervals, 1);
		if (!minimum || interval < minimum)
			atomic_store(&presentation.interval_minimum_us, interval);
		if (interval > atomic_load(&presentation.interval_maximum_us))
			atomic_store(&presentation.interval_maximum_us, interval);
		if (presentation.refresh_rate > 0.0f && (double)interval > 1.5e6 / presentation.refresh_rate)
			atomic_fetch_add(&presentation.late, 1);
		if (presentation.stats_interval > 0.0 && when - previous > HITCH_SECONDS)
		{
			atomic_fetch_add(&presentation.hitches, 1);
			if (compiled)
			{
				const struct xgpu_metal_compile_totals *now = compiled, *before = &presentation.compiled_before;
				host_logf(HOST_LOG_INFO, "metal: hitch of %.1f ms at %.2f s: %u shaders compiled (%.1f ms), %u pipelines made "
					"(%.1f ms) by the frame since the frame before", (when - previous) * 1000.0,
					when - presentation.started, now->shaders - before->shaders,
					(now->shader_seconds - before->shader_seconds) * 1000.0, now->pipelines - before->pipelines,
					(now->pipeline_seconds - before->pipeline_seconds) * 1000.0);
			}
		}
	}
	if (compiled)
		presentation.compiled_before = *compiled;
}

/* the device's thermal state, in the statistics: a phone that is hot runs
the game's threads slower, on fewer of its fast cores */
static const char *thermal_state(void)
{
	switch (NSProcessInfo.processInfo.thermalState)
	{
	case NSProcessInfoThermalStateNominal:
		return "nominal";
	case NSProcessInfoThermalStateFair:
		return "fair";
	case NSProcessInfoThermalStateSerious:
		return "serious";
	case NSProcessInfoThermalStateCritical:
		return "critical";
	default:
		return "unknown";
	}
}

/* the pacing the stream is told, in words (host_metal_vsync) */
static const char *pacing_words(int paced)
{
	return paced == HOST_RENDER_DISPLAY_VARIABLE ? "on: each frame started just in time for the GPU, at most one "
		"before it unfinished there (vsync off, or VRR on)" : paced == HOST_RENDER_DISPLAY_PACED ? "on: each frame started just in "
		"time for its refresh (vsync on)" : paced == HOST_RENDER_DISPLAY_BOUNDED ? "off: each frame started as soon as "
		"at most one waits for the display (vsync on)" : "off: frames started as the GPU's two in flight allow";
}

/* (a drawable's presented handler) a game's frame's time from its
presentation's GPU work done to on screen */
static void shown_after_note(double seconds)
{
	double step = seconds * 1000.0 / SHOWN_AFTER_STEP_MS;
	uint32_t index = step <= 0.0 ? 0 : step >= SHOWN_AFTER_STEPS - 1 ? SHOWN_AFTER_STEPS - 1 : (uint32_t)step;

	atomic_fetch_add(&presentation.shown_after[index], 1);
}

#if !TARGET_OS_IPHONE
/* (the main thread) what Apple's direct path to the display needs
(fullscreen in a Space of its own, an opaque layer of RGB content, on Apple
silicon: "Managing your game window for Metal in macOS") that the window
lacks now, and what else is known to have the window server composite it
(a hidden cursor: host_raw_mouse.m; another window over it), in words */
static void present_path_reasons(char *text, size_t size)
{
	NSWindow *native = presentation.window ? (__bridge NSWindow *)SDL_GetPointerProperty(
		SDL_GetWindowProperties(presentation.window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL) : nil;
	NSScreen *screen = native.screen ? native.screen : NSScreen.mainScreen;
	CGSize native_size = screen ? [screen convertRectToBacking:screen.frame].size : CGSizeZero;
	size_t at = 0;

#define REASON(...) \
	do \
	{ \
		if (at < size) \
			at += (size_t)snprintf(text + at, size - at, "%s", at ? "; " : ""); \
		if (at < size) \
			at += (size_t)snprintf(text + at, size - at, __VA_ARGS__); \
	} while (0)
	text[0] = 0;
	if (!native)
		return;
	if (!(native.styleMask & NSWindowStyleMaskFullScreen))
		REASON(SDL_GetWindowFlags(presentation.window) & SDL_WINDOW_FULLSCREEN ? "fullscreen outside a Space of its "
			"own (display.mode \"fullscreen\")" : "in a window, not fullscreen");
	if (!presentation.layer.opaque)
		REASON("the layer is not opaque");
	if (presentation.layer.wantsExtendedDynamicRangeContent)
		REASON("the layer is EDR's (display.hdr)");
	/* (host_raw_mouse.m's way to see it) */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	if (!CGCursorIsVisible())
		REASON("the cursor is hidden");
#pragma clang diagnostic pop
	else if (host_raw_mouse_cursor_invisible && host_raw_mouse_cursor_invisible())
		REASON("the cursor is an invisible image");
	/* (the windows over it on its screen, by their apps' names: the menu
	bar's and the Dock's, a notification, an overlay) */
	{
		CFArrayRef above = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenAboveWindow |
			kCGWindowListExcludeDesktopElements, (CGWindowID)native.windowNumber);
		CGRect screen_bounds;
		CFIndex index, count = above ? CFArrayGetCount(above) : 0;
		int listed = 0;

		/* (CGWindowList's bounds are the screens' in points, the main
		screen's top left the origin) */
		screen_bounds = NSRectToCGRect(screen.frame);
		screen_bounds.origin.y = NSMaxY(NSScreen.screens.firstObject.frame) - NSMaxY(screen.frame);
		for (index = 0; index < count && listed < 4; index++)
		{
			NSDictionary *info = (__bridge NSDictionary *)CFArrayGetValueAtIndex(above, index);
			CGRect bounds;
			NSNumber *alpha = info[(__bridge NSString *)kCGWindowAlpha];
			NSString *owner = info[(__bridge NSString *)kCGWindowOwnerName];

			if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)info[(__bridge NSString *)kCGWindowBounds],
				&bounds) || (alpha && alpha.doubleValue <= 0.0) || CGRectIsEmpty(CGRectIntersection(bounds, screen_bounds)) ||
				[info[(__bridge NSString *)kCGWindowOwnerPID] intValue] == getpid())
				continue;
			REASON("a window of %s over it (%.0fx%.0f)", owner.length ? owner.UTF8String : "the system",
				bounds.size.width, bounds.size.height);
			listed++;
		}
		if (above)
			CFRelease(above);
	}
	if (at < size)
		snprintf(text + at, size - at, "%sdrawn at %ux%u, the screen %.0fx%.0f", at ? "; " : "",
			presentation.drawable_width, presentation.drawable_height, native_size.width, native_size.height);
#undef REASON
}
#endif

/* (the link's thread, with the latency line, every few seconds) what the
window has, as the frames are presented, that bears on whether macOS shows
them directly or composites them first (present_path_reasons), logged as it
changes. Whether it does, no API says, and a frame's time from drawn to on
screen does not tell (with VRR on an M1 Max the Metal HUD said
"Composited" while frames were on screen 6 ms after drawn): the Metal HUD
(MTL_HUD_ENABLED=1) shows the system's answer. */
static void present_path_note(double after_ms, uint32_t counted)
{
	(void)after_ms;
	if (counted < 10 || ++presentation.path_seen_seconds % 4)
		return;
#if !TARGET_OS_IPHONE
	dispatch_async(dispatch_get_main_queue(), ^{
		static char said[512];
		char reasons[512];

		present_path_reasons(reasons, sizeof(reasons));
		if (!strcmp(reasons, said))
			return;
		memcpy(said, reasons, sizeof(said));
		host_logf(HOST_LOG_INFO, "metal: the window's presentation (the Metal HUD, MTL_HUD_ENABLED=1, says whether "
			"macOS shows it directly or composites it): %s", reasons);
	});
#endif
}

/* (the link's thread, each second while the game's frames come, whatever
HALO_METAL_STATS says: a problem report's log has it) the frames queued
for the display, the game's frames handed over and not yet done on the
GPU as each was (its mean and most: 1 is none queued ahead of the GPU), the
most drawables waiting to reach the screen, and the input to screen times
(left to pacing_log's line where HALO_METAL_STATS logs them) */
static void present_path_note(double after_ms, uint32_t counted);

static void latency_log(double now)
{
	uint32_t frames, sum, most, drawables;
	float median = 0.0f, high = 0.0f;
	uint32_t shown = 0, counted = 0, index, below = 0;
	double after_ms = -1.0;

	if (presentation.second_since <= 0.0)
		presentation.second_since = now;
	if (now - presentation.second_since < 1.0)
		return;
	/* (the frames' median time from drawn to on screen) */
	{
		uint32_t steps[SHOWN_AFTER_STEPS];

		for (index = 0; index < SHOWN_AFTER_STEPS; index++)
		{
			steps[index] = atomic_exchange(&presentation.shown_after[index], 0);
			counted += steps[index];
		}
		for (index = 0; counted && index < SHOWN_AFTER_STEPS; index++)
		{
			below += steps[index];
			if (below * 2 >= counted)
			{
				after_ms = (index + 0.5) * SHOWN_AFTER_STEP_MS;
				break;
			}
		}
	}
	present_path_note(after_ms, counted);
	frames = atomic_exchange(&presentation.second_frames, 0);
	sum = atomic_exchange(&presentation.second_ahead_sum, 0);
	most = atomic_exchange(&presentation.second_ahead_most, 0);
	drawables = atomic_exchange(&presentation.second_drawables_most, 0);
	if (frames && presentation.stats_interval <= 0.0)
		shown = host_render_stream_latency(&median, &high);
	if (frames)
	{
		char latency[256] = "";

		if (shown)
			snprintf(latency, sizeof(latency), "; input to screen %.1f ms median, %.1f ms 95th percentile", median, high);
		/* (and before that read, the presses' and releases' wait in the
		queues: host_render_stream_input_waited) */
		if (presentation.stats_interval <= 0.0 && host_render_stream_input_wait(&median, &high))
			snprintf(latency + strlen(latency), sizeof(latency) - strlen(latency),
				"; keys and buttons waited %.1f ms median, %.1f ms 95th percentile before that read", median, high);
		if (after_ms >= 0.0)
			snprintf(latency + strlen(latency), sizeof(latency) - strlen(latency), "; on screen %.1f ms after drawn",
				after_ms);
		host_logf(HOST_LOG_INFO, "metal: %.1f s: %u frames; frames in flight %.2f mean, %u most; drawables "
			"pending %u most (of %u)%s; low latency %s", now - presentation.second_since, frames, (double)sum / frames,
			most, drawables, (unsigned)presentation.layer.maximumDrawableCount, latency, pacing_words(presentation.pacing_told));
	}
	presentation.second_since = now;
}

static void pacing_log(double now)
{
	double seconds = now - presentation.stats_since;
	uint32_t shown = atomic_exchange(&presentation.shown, 0);
	uint64_t sum = atomic_exchange(&presentation.interval_sum_us, 0);
	uint32_t intervals = atomic_exchange(&presentation.intervals, 0);
	struct xgpu_metal_statistics statistics;
	struct xgpu_metal_texture_statistics textures;
	const struct xgpu_stream_ring *ring = host_render_stream_ring();
	static uint32_t waits_before, wait_nanoseconds_before;
	uint32_t waits = ring ? ring->waits : 0, wait_nanoseconds = ring ? ring->wait_nanoseconds : 0;
	uint32_t buffers = atomic_exchange(&presentation.present_buffers, 0);

	xgpu_metal_statistics(&statistics);
	xgpu_metal_textures_statistics(&textures);
	{
		float median, high;
		uint32_t frames = host_render_stream_latency(&median, &high);

		if (frames)
			host_logf(HOST_LOG_INFO,
				"metal: input to screen (the frame's input read to the frame on screen): %.1f ms median, %.1f ms "
				"95th percentile (%.2f and %.2f refreshes), %u frames", median, high,
				median * presentation.refresh_rate / 1000.0f, high * presentation.refresh_rate / 1000.0f, frames);
	}
	if (presentation.unpaced)
		host_logf(HOST_LOG_INFO, "metal: vsync off: the newest frame taken %.1f ms before the link's deadline, at most %.2f ms late",
			presentation.take_margin * 1000.0, atomic_exchange(&presentation.take_late_most_us, 0) / 1000.0);
	else
	{
		/* (as Vulkan's pacing line, xgpu_vulkan_pacing.c) */
		struct host_render_pacing_statistics pacing;

		host_render_stream_pacing_statistics(&pacing);
		host_logf(HOST_LOG_INFO, "metal: pacing on: %u refreshes showed a frame again; %u frames taken at their refresh, "
			"%u after it (%u ran long), %u started late; margin %.2f ms, budget %.2f ms; taken %.1f ms before the "
			"link's deadline, at most %.2f ms late", presentation.skipped, pacing.kept,
			pacing.missed, pacing.overran, pacing.late_starts, (double)pacing.margin / 1e6, (double)pacing.budget / 1e6,
			presentation.take_margin * 1000.0, atomic_exchange(&presentation.take_late_most_us, 0) / 1000.0);
	}
	host_logf(HOST_LOG_INFO,
		"metal: %.1f s: %u refreshes (%.1f Hz), %u presented (%u frames, %u cleared), %u on screen (%.1f a second), "
		"intervals %.2f ms mean, %.2f min, %.2f max, %u late, %u hitches over 33 ms; %u refreshes without a new frame (the GPU %u, an image %u, "
		"playing %u, the game %u), %u callbacks late (drawables all pending %u, some free %u; after another %u, after a slow one %u, target skipped %u, delivered late %u; the slowest %.2f ms), %u waits for an image, "
		"%u frames dropped, %u shown after their refresh; "
		"%u ended on the GPU within 1 ms of their target (the least slack %.2f ms); "
		"drawable %ux%u, presentation's GPU %.3f ms a refresh, queued %.3f ms (the most %.3f); frames %u, draws %u, passes %u; "
		"thermal state %s",
		seconds, presentation.ticks, presentation.ticks / seconds, presentation.frames_presented + presentation.idle_presented,
		presentation.frames_presented, presentation.idle_presented, shown, shown / seconds,
		intervals ? (double)sum / 1000.0 / intervals : 0.0,
		atomic_exchange(&presentation.interval_minimum_us, 0) / 1000.0,
		atomic_exchange(&presentation.interval_maximum_us, 0) / 1000.0, atomic_exchange(&presentation.late, 0),
		atomic_exchange(&presentation.hitches, 0),
		presentation.skipped, presentation.skipped_gpu, presentation.skipped_image, presentation.skipped_playing,
		presentation.skipped_game, presentation.gaps_starved + presentation.gaps_free, presentation.gaps_starved,
		presentation.gaps_free, presentation.gaps_following, presentation.gaps_after_slow, presentation.gaps_target_skipped,
		presentation.gaps_delivered_late,
		presentation.callback_most_seconds * 1000.0, presentation.waits, presentation.dropped, atomic_exchange(&presentation.missed, 0),
		atomic_exchange(&presentation.present_gpu_late, 0), atomic_exchange(&presentation.present_slack_least_us, 1000000) / 1000.0,
		presentation.drawable_width, presentation.drawable_height,
		buffers ? atomic_exchange(&presentation.present_gpu_ns, 0) / 1e6 / buffers : 0.0,
		buffers ? atomic_exchange(&presentation.present_queued_ns, 0) / 1e6 / buffers : 0.0,
		atomic_exchange(&presentation.present_queued_most_ns, 0) / 1e6,
		statistics.frames, statistics.draws, statistics.passes, thermal_state());
	{
		/* (the write tracking's faults: each a trip through the kernel) */
		static uint64_t faults_before;
		uint64_t faults = host_memory_watch_faults();

		host_logf(HOST_LOG_INFO, "metal: %.1f s: %llu write-tracking faults (%.1f a frame)", seconds,
			(unsigned long long)(faults - faults_before),
			presentation.frames_presented ? (double)(faults - faults_before) / presentation.frames_presented : 0.0);
		faults_before = faults;
	}
	if (statistics.frames)
		host_logf(HOST_LOG_INFO,
			"metal: a frame: GPU busy %.2f ms (%.0f%% of the time); its command buffers' GPU time %.2f ms (%u), render thread CPU %.2f ms, %.1f draws, %.1f passes (%.1f put aside, %.1f targets renamed for it), "
			"%.1f ordered uploads (%.1f early), %.1f copies of a target drawn into, %.1f pictures restored; the last played in %.2f ms, its stream %u KB "
			"(the most %u KB); the game waited %u times (%.1f ms); textures made %u, made again %u, images %u, "
			"%.1f MB read; shaders compiled %u (%.1f ms), %u from the library, %u the combiner's specialised; pipelines made %u (%u from the archive, %.1f ms); %u pipelines missed (not prepared: made on the compilers, their draws skipped meanwhile); thermal state %s",
			statistics.gpu_busy_seconds * 1000.0 / statistics.frames, statistics.gpu_busy_seconds * 100.0 / seconds,
			statistics.gpu_seconds * 1000.0 / statistics.frames, statistics.command_buffers,
			statistics.render_cpu_seconds * 1000.0 / statistics.frames, (double)statistics.draws / statistics.frames,
			(double)statistics.passes / statistics.frames, (double)statistics.passes_aside / statistics.frames,
			(double)statistics.targets_renamed / statistics.frames, (double)statistics.uploads_ordered / statistics.frames,
			(double)statistics.uploads_early / statistics.frames,
			(double)statistics.feedback_copies / statistics.frames,
			(double)statistics.pictures_restored / statistics.frames, ring ? ring->decode_nanoseconds / 1e6 : 0.0,
			ring ? ring->frame_bytes / 1024 : 0, ring ? ring->frame_bytes_most / 1024 : 0, waits - waits_before,
			(wait_nanoseconds - wait_nanoseconds_before) / 1e6, textures.made, textures.remade, textures.images,
			textures.bytes / 1048576.0, statistics.shaders_made, statistics.shader_seconds * 1000.0,
			statistics.shaders_from_library, statistics.shaders_specialised,
			statistics.pipelines_made, statistics.pipelines_from_archive,
			statistics.pipeline_seconds * 1000.0, statistics.draws_waiting, thermal_state());
	{
		uint32_t hidden_times = atomic_exchange(&presentation.hidden_times, 0);

		if (hidden_times || presentation.hidden_taken)
			host_logf(HOST_LOG_INFO, "metal: %.1f s: the window hidden %u times, %u frames taken while hidden", seconds,
				hidden_times, presentation.hidden_taken);
		presentation.hidden_taken = 0;
	}
	waits_before = waits;
	wait_nanoseconds_before = wait_nanoseconds;
	presentation.stats_since = now;
	presentation.ticks = presentation.frames_presented = presentation.idle_presented = 0;
	presentation.skipped = presentation.waits = presentation.dropped = 0;
	presentation.gaps_starved = presentation.gaps_free = presentation.gaps_following = presentation.gaps_after_slow = 0;
	presentation.gaps_target_skipped = presentation.gaps_delivered_late = 0;
	presentation.callback_most_seconds = 0.0;
	presentation.skipped_gpu = presentation.skipped_image = presentation.skipped_playing = presentation.skipped_game = 0;
}

/* ---------- each refresh */

static CAFrameRateRange link_rate_range(int saving);

/* (vsync off) the time to give a frame before the take that shows it:
the most the last FRAME_PACING_COSTS frames took from their input read to
queued for the display, which the take can show (not frame_pacing.h's
cost, which leaves out the frame's waits for the render thread), and
FRAME_PACING_MARGIN_NS; but less than a refresh (period), less a
millisecond: the frame for the next take would else start before this
one, and could be ready for it too, and be shown instead */
static uint64_t take_budget(uint64_t period)
{
	uint64_t most = 0;
	uint32_t index;

	for (index = 0; index < FRAME_PACING_COSTS; index++)
	{
		uint64_t each = (uint64_t)atomic_load(&presentation.take_costs_us[index]) * 1000u;

		if (each > most)
			most = each;
	}
	most += FRAME_PACING_MARGIN_NS;
	return period > 2000000u && most > period - 1000000u ? period - 1000000u : most;
}

/* (the link's thread, unpaced) until a time of CACurrentMediaTime. An
ordinary timed wait ends up to 10 ms late here (macOS coalesces timers:
measured on an M2), so the thread is a time constraint thread while it
waits, as the game's is (host_render_stream.c's sleep_until) */
static void take_wait(double when)
{
	static mach_timebase_info_data_t timebase;
	thread_port_t thread = pthread_mach_thread_np(pthread_self());
	thread_time_constraint_policy_data_t constraint;
	thread_standard_policy_data_t standard;
	uint64_t late;

	if (!timebase.denom)
		mach_timebase_info(&timebase);
	/* (a refresh's period at 120 Hz, a little of it computing, woken
	within a millisecond: in the time base's units) */
	constraint.period = (uint32_t)(8333333ull * timebase.denom / timebase.numer);
	constraint.computation = (uint32_t)(500000ull * timebase.denom / timebase.numer);
	constraint.constraint = (uint32_t)(1000000ull * timebase.denom / timebase.numer);
	constraint.preemptible = 1;
	thread_policy_set(thread, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&constraint,
		THREAD_TIME_CONSTRAINT_POLICY_COUNT);
	mach_wait_until((uint64_t)(when * 1e9 * timebase.denom / timebase.numer));
	memset(&standard, 0, sizeof(standard));
	thread_policy_set(thread, THREAD_STANDARD_POLICY, (thread_policy_t)&standard, THREAD_STANDARD_POLICY_COUNT);
	late = (uint64_t)((seconds_now() - when) * 1e6);
	if (late > atomic_load(&presentation.take_late_most_us))
		atomic_store(&presentation.take_late_most_us, late);
}

/* (the link's thread) a refresh's times: its target's interval from the
last (its period, link_period), and its deadline (the hidden window's grid,
hidden_refresh) */
static void link_grid(CAMetalDisplayLinkUpdate *update)
{
	if (presentation.last_target > 0.0 && update.targetPresentationTimestamp > presentation.last_target &&
		update.targetPresentationTimestamp - presentation.last_target < 0.1)
		presentation.target_intervals[presentation.target_interval_next++ % 32] =
			update.targetPresentationTimestamp - presentation.last_target;
	presentation.last_target = update.targetPresentationTimestamp;
	presentation.last_deadline = update.targetTimestamp;
}

/* (the link's thread) the refreshes' period: the least of the link's last
targets' intervals (a ProMotion display's rate is the link's), else the
display's */
static double link_period(void)
{
	double period = 0.0;
	uint32_t interval;

	for (interval = 0; interval < 32; interval++)
	{
		double each = presentation.target_intervals[interval];

		if (each > 0.0 && (period == 0.0 || each < period))
			period = each;
	}
	return period > 0.0 ? period : 1.0 / (presentation.refresh_rate > 0.0f ? presentation.refresh_rate : 60.0f);
}

/* (the link's thread) a refresh's take, for its deadline (the link's
targetTimestamp, or the hidden window's stand-in's): until TAKE_MARGIN_MS
before it, the time the game's next frames are paced by. Paced, the
refresh's latch and the refreshes' period on the game's clock (else 0) */
static void take_time(double deadline, double now, uint64_t *latch_ns, uint64_t *period_ns)
{
	struct timespec monotonic;
	double offset, period = link_period();
	/* (vsync off) the newest frame is taken TAKE_MARGIN_MS before the
	link's deadline for this refresh, not as the link calls, a refresh
	before it: the frame on screen is that much newer */
	double take = deadline - presentation.take_margin;

	*latch_ns = *period_ns = 0;
	clock_gettime(CLOCK_MONOTONIC, &monotonic);
	offset = (double)monotonic.tv_sec + monotonic.tv_nsec / 1e9 - seconds_now();
	if (!presentation.unpaced)
	{
		/* (the refresh's latch is the link's deadline, its frame's work to
		be done by it: its GPU's too, which the presentation waits for. The
		frame is taken a little before, take_frame) */
		if (presentation.frames_seen && take > now && take - now < 0.1)
			take_wait(take);
		*latch_ns = (uint64_t)((deadline + offset) * 1e9);
		*period_ns = (uint64_t)(period * 1e9);
	}
	else
	{
		/* (the game's frames start at fixed phases of these times:
		host_metal_frame_phase) */
		uint64_t budget = take_budget((uint64_t)(period * 1e9));

		/* (the budget follows the frames' costs by UNPACED_PHASE_SLEW_NS a
		refresh at most: a jump in the frames' start would be a jump in the
		game's time on screen) */
		if (!presentation.take_budget_ns)
			presentation.take_budget_ns = budget;
		else if (budget > presentation.take_budget_ns + UNPACED_PHASE_SLEW_NS)
			presentation.take_budget_ns += UNPACED_PHASE_SLEW_NS;
		else if (budget + UNPACED_PHASE_SLEW_NS < presentation.take_budget_ns)
			presentation.take_budget_ns -= UNPACED_PHASE_SLEW_NS;
		else
			presentation.take_budget_ns = budget;
		atomic_store(&presentation.take_period_ns, (uint64_t)(period * 1e9));
		atomic_store(&presentation.take_budget_published_ns, presentation.take_budget_ns);
		atomic_store(&presentation.take_phase_ns, (uint64_t)((take + offset) * 1e9) - presentation.take_budget_ns);
		if (presentation.frames_seen && take > now && take - now < 0.1)
			take_wait(take);
	}
}

/* a refresh's take (take_frame): the image to show (index -1, nil: none
new), its frame's, and the loading screen's frame */
struct taken
{
	int index;
	id<MTLTexture> image;
	struct xgpu_metal_compile_totals compiled;
	uint64_t input, producer_frame;
	struct loading_presentation_frame loading;
	BOOL idle;
};

/* (the link's thread, at a refresh's take) the frame it shows: the oldest
queued (vsync off: the newest, those before it dropped), none while the
loading screen is shown; and the stream told (paced: the frame taken at its
latch, which says whether it came in time for the refresh it was started
for, or the latch alone, nothing new queued). hidden: a hidden window's
refresh, whose frame is shown nowhere: its image is free again at once (its
producer's later work on it is on that same queue), and the frame neither
counts as in time nor as missed */
static void take_frame(struct taken *taken, uint64_t latch_ns, uint64_t period_ns, BOOL hidden)
{
	int discarded = 0;

	*taken = (struct taken){ .index = -1 };
	pthread_mutex_lock(&presentation.lock);
	taken->loading = presentation.loading;
	if (taken->loading.ready && presentation.queued)
	{
		taken->loading.active = 0;
		presentation.loading.active = 0;
	}
	if (taken->loading.active && !hidden)
	{
		struct timespec monotonic;

		clock_gettime(CLOCK_MONOTONIC, &monotonic);
		taken->loading.elapsed_ns = (uint64_t)monotonic.tv_sec * 1000000000ull + monotonic.tv_nsec -
			taken->loading.started_ns;
		taken->loading.serial = ++presentation.loading.serial;
		loading_presentation_build(&taken->loading);
	}
	/* Progress pictures are not sampled by the owned loading scene. Their
	producer work was committed before queueing; later reuse stays on that
	same producer queue, so it needs no loading-GPU completion dependency. */
	if (taken->loading.active)
	{
		while (presentation.queued)
		{
			presentation.image_states[presentation.queue[--presentation.queued]] = _image_free;
			discarded++;
		}
		pthread_cond_broadcast(&presentation.freed);
	}
	/* (vsync off: the newest frame, those queued before it dropped) */
	while (presentation.unpaced && presentation.queued > 1)
	{
		presentation.image_states[presentation.queue[0]] = _image_free;
		memmove(presentation.queue, presentation.queue + 1, sizeof(int) * (size_t)(presentation.queued - 1));
		presentation.queued--;
		presentation.dropped++;
		discarded++;
		pthread_cond_broadcast(&presentation.freed);
	}
	if (presentation.queued)
	{
		taken->index = presentation.queue[0];
		memmove(presentation.queue, presentation.queue + 1, sizeof(int) * (size_t)(presentation.queued - 1));
		presentation.queued--;
		presentation.image_states[taken->index] = hidden ? _image_free : _image_showing;
		taken->image = presentation.images[taken->index];
		taken->compiled = presentation.compiled[taken->index];
		taken->input = presentation.frame_input[taken->index];
		taken->producer_frame = presentation.frame_ready[taken->index];
		if (hidden)
			pthread_cond_broadcast(&presentation.freed);
	}
	taken->idle = !presentation.frames_seen;
	pthread_mutex_unlock(&presentation.lock);
	while (discarded-- > 0)
		host_render_stream_frame_taken();
	if (taken->image && latch_ns && !hidden)
	{
		uint64_t finished = atomic_load(&presentation.frame_finished_number[taken->producer_frame % 8]) ==
			taken->producer_frame ? atomic_load(&presentation.frame_finished_ns[taken->producer_frame % 8]) : 0;

		host_render_stream_frame_displayed(taken->input, finished, latch_ns, 0, period_ns);
		return;
	}
	if (taken->image)
		host_render_stream_frame_taken();
	if (latch_ns)
		host_render_stream_display_latched(latch_ns, period_ns);
}

#if !TARGET_OS_IPHONE
/* ---------- the window hidden

A window on another desktop (a three-finger swipe away, or another app's
fullscreen Space), covered by others or minimized is hidden: its link calls
seldom (about once a second on an M2) or not at all, and what it presents
never reaches the screen. The game would wait for each take a refresh never
gave (frame_pacing.h's FRAME_PACING_WAIT_MAXIMUM_NS, then this file's
PRESENT_WAIT_MAXIMUM_NS), and macOS lets the timed waits of a hidden
window's process end late: measured on an M2, each of the game's frames took
100 to 190 ms while hidden (its ticks run five at a time), the pacing learned
those frames as missed refreshes (its margin from 1.75 to 5 ms, its budget
from 18 to 30 ms: frames started earlier, a refresh more of latency, after
coming back), and the first frames back were those the timed-out waits had
left queued (#646). So while the window is hidden (its occlusion state,
window_visibility_read) the link's thread takes the frames in the link's
place (hidden_refresh), at its deadlines on the grid of its last
(frame_pacing_next_latch), waiting for each as the link's takes do (take_wait,
on time whatever macOS does to other timers): the game keeps the display's
pace and phase and its own clock, draws no more than it would on screen,
counts no refresh missed, and the link's first refresh back finds the frame
started for it. The link's own calls meanwhile only keep its grid
(link_grid). */

/* (the link's thread, from its run loop as the window is hidden) the hidden
window's refreshes, until it is shown again */
static void hidden_refresh(void)
{
	while (atomic_load(&presentation.hidden))
	{
		double now = seconds_now(), period = link_period(), deadline, take;
		uint64_t latch_ns, period_ns;
		struct taken taken;

		if (presentation.last_deadline <= 0.0)
			presentation.last_deadline = now;
		deadline = (double)frame_pacing_next_latch((uint64_t)(presentation.last_deadline * 1e9),
			(uint64_t)(period * 1e9), (uint64_t)(now * 1e9), (uint64_t)(presentation.take_margin * 1e9)) / 1e9;
		take = deadline - presentation.take_margin;
		if (take > now)
			take_wait(take);
		take_time(deadline, seconds_now(), &latch_ns, &period_ns);
		take_frame(&taken, latch_ns, period_ns, YES);
		if (taken.image)
			presentation.hidden_taken++;
		presentation.last_deadline = deadline;
	}
}

/* (the main thread, as the window's occlusion changes) whether it is
hidden: the link's thread takes its frames while it is */
/* (HALO_METAL_HIDE_TEST, the window's hiding tested in a run nobody
watches: its state while window_hide_test says so, else -1) */
static int window_hide_forced = -1;

static void window_visibility_read(void)
{
	NSWindow *native = (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(presentation.window),
		SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
	/* (HALO_LOADING_CAPTURE_DIR's pictures of the screen need its frames
	drawn: a window covered by others still draws them, at the pace its
	link keeps, so that the pictures are taken whatever covers it) */
	int hidden = window_hide_forced >= 0 ? window_hide_forced :
		native && !(native.occlusionState & NSWindowOcclusionStateVisible) && !getenv("HALO_LOADING_CAPTURE_DIR");

	if (atomic_exchange(&presentation.hidden, hidden) == hidden)
		return;
	host_logf(HOST_LOG_INFO, "metal: the window is %s", hidden ? "hidden: its frames are taken on the display's "
		"refreshes, not shown" : "shown again");
	if (hidden && presentation.link_run_loop)
	{
		atomic_fetch_add(&presentation.hidden_times, 1);
		CFRunLoopPerformBlock(presentation.link_run_loop, kCFRunLoopDefaultMode, ^{ hidden_refresh(); });
		CFRunLoopWakeUp(presentation.link_run_loop);
	}
}

/* HALO_METAL_HIDE_TEST="<first>,<hidden>,<every>": the window taken as
hidden <first> seconds after it opens, for <hidden> seconds, and again every
<every> seconds (0: once), through the same path as the occlusion's
notification (window_visibility_read), on the main thread: the way back
from a hidden window measured in a run whose window is never shown */
static void window_hide_test(double hidden_seconds, double every, BOOL hide)
{
	window_hide_forced = hide ? 1 : 0;
	window_visibility_read();
	if (hide)
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(hidden_seconds * NSEC_PER_SEC)),
			dispatch_get_main_queue(), ^{ window_hide_test(hidden_seconds, every, NO); });
	else if (every > hidden_seconds)
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((every - hidden_seconds) * NSEC_PER_SEC)),
			dispatch_get_main_queue(), ^{ window_hide_test(hidden_seconds, every, YES); });
}

static void window_hide_test_start(void)
{
	const char *test = getenv("HALO_METAL_HIDE_TEST");
	double first = 0.0, hidden_seconds = 0.0, every = 0.0;

	if (!test || sscanf(test, "%lf,%lf,%lf", &first, &hidden_seconds, &every) < 2 || hidden_seconds <= 0.0)
		return;
	host_logf(HOST_LOG_INFO, "metal: the window taken as hidden at %g s for %g s (every %g s): HALO_METAL_HIDE_TEST",
		first, hidden_seconds, every);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(first * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
		window_hide_test(hidden_seconds, every, YES);
	});
}
#endif

@interface HaloDisplayLinkTarget : NSObject <CAMetalDisplayLinkDelegate>
@end

/* ---------- an iPhone's rate: 120 while the frames keep up, else 60

A frame that misses its refresh at 120 Hz shows the one before for two
refreshes: in a busy fight, a phone's GPU or its heat makes some of the
frames late, and the picture judders between 8 and 17 ms steps. Half the
rate shows every frame for two refreshes, evenly. Each second of play, the
refreshes that showed no new frame (the game's own, not a loading screen)
are counted: more than RATE_ADAPT_REPEATS of them at the full rate halves
it; at half, the full rate is tried again after a hold that starts at
RATE_ADAPT_HOLD seconds and doubles (to RATE_ADAPT_HOLD_MOST) at each
try that fails, and starts again once the full rate has held for
RATE_ADAPT_GOOD seconds. Battery saver's and HALO_METAL_RATE's rates are
their own; HALO_METAL_ADAPTIVE_RATE=0: the full rate always. */

#define RATE_ADAPT_REPEATS 0.10
#define RATE_ADAPT_HOLD 5.0
#define RATE_ADAPT_HOLD_MOST 80.0
#define RATE_ADAPT_GOOD 10

/* a refresh of the game's frames (shown: a new frame); whether the link's
rate is to change */
static BOOL rate_adapt(BOOL shown, double now)
{
#if TARGET_OS_IPHONE
	static int enabled = -1;
	double share;

	if (enabled < 0)
		enabled = !getenv("HALO_METAL_RATE") && getenv("HALO_METAL_ADAPTIVE_RATE") &&
			atoi(getenv("HALO_METAL_ADAPTIVE_RATE")) != 0;
	if (!enabled || presentation.battery_saver_set || presentation.refresh_rate < 90.0f)
		return NO;
	if (presentation.adapt_since == 0.0)
		presentation.adapt_since = now;
	presentation.adapt_refreshes++;
	if (!shown)
		presentation.adapt_repeats++;
	if (now - presentation.adapt_since < 1.0)
		return NO;
	share = (double)presentation.adapt_repeats / (double)presentation.adapt_refreshes;
	presentation.adapt_refreshes = presentation.adapt_repeats = 0;
	presentation.adapt_since = now;
	if (!presentation.rate_halved)
	{
		if (share <= RATE_ADAPT_REPEATS)
		{
			if (++presentation.adapt_good_windows >= RATE_ADAPT_GOOD)
				presentation.adapt_hold = 0.0;
			return NO;
		}
		presentation.adapt_good_windows = 0;
		presentation.adapt_hold = presentation.adapt_hold > 0.0 ?
			fmin(presentation.adapt_hold * 2.0, RATE_ADAPT_HOLD_MOST) : RATE_ADAPT_HOLD;
		presentation.adapt_hold_until = now + presentation.adapt_hold;
		presentation.rate_halved = 1;
		host_logf(HOST_LOG_INFO, "metal: %.0f%% of a second's refreshes showed no new frame: the display link at %.0f Hz "
			"(the full rate tried again in %.0f s)", share * 100.0, presentation.refresh_rate / 2.0f, presentation.adapt_hold);
		return YES;
	}
	if (now < presentation.adapt_hold_until)
		return NO;
	presentation.rate_halved = 0;
	presentation.adapt_good_windows = 0;
	host_logf(HOST_LOG_INFO, "metal: the display link at %.0f Hz again", presentation.refresh_rate);
	return YES;
#else
	(void)shown;
	(void)now;
	return NO;
#endif
}

/* (the link's thread) a take (take_frame) drawn into a drawable and
presented: target, the time the link's refresh is shown at (0: presented
as soon as drawn, vsync off: immediate_present) */
static void present_taken(id<CAMetalDrawable> drawable, double target, const struct taken *taken)
{
	@autoreleasepool
	{
		MTLRenderPassDescriptor *pass;
		id<MTLCommandBuffer> buffer;
		id<MTLRenderCommandEncoder> encoder;
		id<MTLTexture> image = taken->image, loading_image = nil, sampled_image;
		double committed;
		int index = taken->index;
		struct xgpu_metal_compile_totals compiled = taken->compiled;
		uint64_t input = taken->input, producer_frame = taken->producer_frame;
		struct loading_presentation_frame loading_frame = taken->loading;

		buffer = host_metal_present_buffer(image ? producer_frame : 0);
		if (loading_frame.active)
			loading_image = loading_upload(buffer, &loading_frame, drawable.texture.width, drawable.texture.height);
		sampled_image = loading_image ? loading_image : image;
		pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = drawable.texture;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		/* (a frame of the drawable's own size covers all of it: nothing to
		clear, which a tile-based GPU writes into each tile before the draw
		writes over it) */
		if (!loading_frame.active && image && image.width == drawable.texture.width &&
			image.height == drawable.texture.height)
			pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		/* (black until the game's first frame: the window opens before the
		game draws) */
		pass.colorAttachments[0].clearColor = loading_frame.active && !loading_image ?
			MTLClearColorMake(edr_value(drawable, LOADING_PRESENTATION_RED), edr_value(drawable, LOADING_PRESENTATION_GREEN),
				edr_value(drawable, LOADING_PRESENTATION_BLUE), 1.0) : MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
		encoder = [buffer renderCommandEncoderWithDescriptor:pass];
		if (loading_image || (image && !loading_frame.active))
		{
			/* letterboxed to the frame's shape (the loading screen's is the
			screen's: loading_art_width) */
			double drawable_width = drawable.texture.width, drawable_height = drawable.texture.height;
			double fit_width = drawable_width, fit_height = drawable_width * sampled_image.height / sampled_image.width;

			if (fit_height > drawable_height)
			{
				fit_height = drawable_height;
				fit_width = drawable_height * sampled_image.width / sampled_image.height;
			}
			/* (within a pixel of the screen's shape: all of it) */
			if (loading_image && fabs(fit_width - drawable_width) < sampled_image.width / 480.0 + 1.0)
				fit_width = drawable_width;
			if (loading_image && fabs(fit_height - drawable_height) < 2.0)
				fit_height = drawable_height;
			MTLViewport viewport = { floor((drawable_width - fit_width) / 2.0), floor((drawable_height - fit_height) / 2.0),
				floor(fit_width), floor(fit_height), 0.0, 1.0 };

			present_draw(encoder, drawable, sampled_image, viewport);
			/* (the loading screen's caption over it, at the drawable's
			pixels) */
			if (loading_image)
			{
				unsigned int left = 0, top = 0;
				id<MTLTexture> caption = loading_caption_upload(buffer, (NSUInteger)viewport.width,
					(NSUInteger)viewport.height, &left, &top);

				if (caption)
					present_draw(encoder, drawable, caption, (MTLViewport){ viewport.originX + left,
						viewport.originY + top, caption.width, caption.height, 0.0, 1.0 });
			}
		}
		if (loading_frame.active && !loading_image)
		{
			uint32_t rectangle_index;

			[encoder setRenderPipelineState:drawable.texture.pixelFormat == MTLPixelFormatRGBA16Float &&
				presentation.loading_edr_pipeline ? presentation.loading_edr_pipeline : presentation.loading_pipeline];
			[encoder setViewport:(MTLViewport){0.0, 0.0, drawable.texture.width, drawable.texture.height, 0.0, 1.0}];
			for (rectangle_index = 0; rectangle_index < loading_frame.count; rectangle_index++)
			{
				const struct loading_presentation_rect *rectangle = &loading_frame.rectangles[rectangle_index];
				float parameters[12] = {0};

				parameters[0] = rectangle->x * (2.0f / LOADING_PRESENTATION_WIDTH) - 1.0f;
				parameters[1] = 1.0f - rectangle->y * (2.0f / LOADING_PRESENTATION_HEIGHT);
				parameters[2] = (rectangle->x + rectangle->width) * (2.0f / LOADING_PRESENTATION_WIDTH) - 1.0f;
				parameters[3] = 1.0f - (rectangle->y + rectangle->height) * (2.0f / LOADING_PRESENTATION_HEIGHT);
				memcpy(parameters + 4, rectangle->color, sizeof(rectangle->color));
				parameters[4] = edr_value(drawable, parameters[4]);
				parameters[5] = edr_value(drawable, parameters[5]);
				parameters[6] = edr_value(drawable, parameters[6]);
				[encoder setVertexBytes:parameters length:sizeof(parameters) atIndex:0];
				[encoder setFragmentBytes:parameters length:sizeof(parameters) atIndex:0];
				[encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
			}
		}
		[encoder endEncoding];
		if (loading_image)
			loading_screen_capture(buffer, drawable.texture, &loading_frame);
		{
			uint32_t pending = (uint32_t)atomic_fetch_add(&presentation.drawables_pending, 1) + 1;

			if (pending > atomic_load(&presentation.second_drawables_most))
				atomic_store(&presentation.second_drawables_most, pending);
		}
#if TARGET_OS_SIMULATOR
		/* (the iOS simulator's drawables say nothing of their presentation:
		taken as shown once drawn, at no known time) */
		[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
			(void)done;
			atomic_fetch_sub(&presentation.drawables_pending, 1);
			presented(0.0, target, image ? &compiled : NULL);
		}];
#else
		[drawable addPresentedHandler:^(id<MTLDrawable> shown) {
			atomic_fetch_sub(&presentation.drawables_pending, 1);
			presented(shown.presentedTime, target, image ? &compiled : NULL);
			host_load_trace("metal.presented", "display_time=%.9f target=%.9f image=%d input=%llu",
				shown.presentedTime, target, image != nil, (unsigned long long)input);
			if (loading_frame.active)
				host_load_trace("loading.presented", "epoch=%llu serial=%llu elapsed_ns=%llu display_time=%.9f",
					(unsigned long long)loading_frame.epoch, (unsigned long long)loading_frame.serial,
					(unsigned long long)loading_frame.elapsed_ns, shown.presentedTime);
			if (!loading_frame.active && input && shown.presentedTime > 0.0)
			{
				/* (the display's time on the game's clock) */
				struct timespec monotonic;
				double offset;

				clock_gettime(CLOCK_MONOTONIC, &monotonic);
				offset = (double)monotonic.tv_sec + monotonic.tv_nsec / 1e9 - CACurrentMediaTime();
				host_render_stream_frame_shown(input, (uint64_t)((shown.presentedTime + offset) * 1e9));
				/* (the path to the display: its time from the drawing
				into the drawable done to on screen) */
				if (buffer.GPUEndTime > 0.0)
					shown_after_note(shown.presentedTime - buffer.GPUEndTime);
			}
		}];
#endif
		[buffer presentDrawable:drawable];
		committed = seconds_now();
		[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
			if (done.status == MTLCommandBufferStatusError)
				host_logf(HOST_LOG_ERROR, "metal: a presentation command buffer failed: %s",
					done.error.localizedDescription.UTF8String);
			if (done.GPUEndTime > done.GPUStartTime)
			{
				uint64_t queued = done.GPUStartTime > committed ? (uint64_t)((done.GPUStartTime - committed) * 1e9) : 0;

				xgpu_metal_gpu_interval(done.GPUStartTime, done.GPUEndTime);
				atomic_fetch_add(&presentation.present_gpu_ns, (uint64_t)((done.GPUEndTime - done.GPUStartTime) * 1e9));
				atomic_fetch_add(&presentation.present_queued_ns, queued);
				if (queued > atomic_load(&presentation.present_queued_most_ns))
					atomic_store(&presentation.present_queued_most_ns, queued);
				atomic_fetch_add(&presentation.present_buffers, 1);
				if (target > 0.0)
				{
					int64_t slack = (int64_t)((target - done.GPUEndTime) * 1e6);

					if (slack < 1000)
						atomic_fetch_add(&presentation.present_gpu_late, 1);
					if (slack < atomic_load(&presentation.present_slack_least_us))
						atomic_store(&presentation.present_slack_least_us, slack);
				}
			}
		}];
		if (index >= 0)
		{
			[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
				(void)done;
				image_release(index);
			}];
			presentation.frames_presented++;
		}
		else
		{
			presentation.idle_presented++;
		}
		[buffer commit];
	}
}

/* (the link's thread) a new size of the window is the next drawable's */
static void drawable_size_apply(void)
{
	uint32_t width = atomic_load(&presentation.pixel_width), height = atomic_load(&presentation.pixel_height);

	if (width && height && (width != presentation.drawable_width || height != presentation.drawable_height))
	{
		presentation.layer.drawableSize = CGSizeMake(width, height);
		presentation.drawable_width = width;
		presentation.drawable_height = height;
	}
}

/* (the link's thread) the link and the layer as the presentation asks.
Vsync off (presentation.immediate, macOS): the game's frames are presented
as they come (immediate_present), the layer not waiting for the display's
refresh (displaySyncEnabled NO: a frame may tear, as with vsync off
elsewhere; with display.vrr on, YES: the display refreshes for each
frame), and no link, but for the loading screen (loading: its
pictures are the link's refreshes') and before the game's first frame (the
window's black): a layer with a link refuses nextDrawable (an exception,
even with the link paused), so the link is invalidated, and made again
when it is wanted. Else the link presents at the display's refreshes, the
layer in sync with them, as ever */
static void link_make(void);

static void link_state_apply(BOOL loading)
{
	BOOL immediate = atomic_load(&presentation.immediate) != 0;
	BOOL paused = immediate && !loading && presentation.frames_seen;

#if !TARGET_OS_IPHONE
	/* (display.vrr: in sync, the display refreshing for each frame) */
	BOOL sync = !immediate || atomic_load(&presentation.vrr) != 0;

	if (presentation.layer.displaySyncEnabled != sync)
		presentation.layer.displaySyncEnabled = sync;
#endif
	if (!presentation.link_target || paused == presentation.link_paused)
		return;
	presentation.link_paused = paused;
	/* (the link's first refresh back is no gap: refresh:'s statistics; its
	period measured again) */
	presentation.last_tick = 0.0;
	presentation.last_target = 0.0;
	if (paused)
	{
		[presentation.link invalidate];
		presentation.link = nil;
	}
	else
		link_make();
}

/* (the link's thread, as a frame is queued with vsync off:
host_metal_present_queue) the newest frame queued, those before it
dropped, drawn into the layer's next drawable and presented at once. The
game is not paced by the display then (host_metal_frame_phase gives no
phase): a frame is on screen as soon as it is drawn, whatever the
refreshes' times, and its time is its own (a frame of 17 ms at 120 Hz is
not held to the refresh after, 25 ms). While the window is hidden, the
frames are hidden_refresh's */
static void immediate_present(void)
{
	struct taken taken;
	BOOL loading;
	double now = seconds_now();
	id<CAMetalDrawable> drawable;

	atomic_store(&presentation.immediate_pending, 0);
	if (!atomic_load(&presentation.immediate) || atomic_load(&presentation.background) ||
		atomic_load(&presentation.hidden))
	{
		link_state_apply(NO);
		return;
	}
	pthread_mutex_lock(&presentation.lock);
	loading = presentation.loading.active && !(presentation.loading.ready && presentation.queued);
	pthread_mutex_unlock(&presentation.lock);
	link_state_apply(loading);
	if (loading)
		return;
	@autoreleasepool
	{
		/* (display.hdr: the screen's headroom, four times a second, as the
		link's refreshes read it) */
		if (now - presentation.immediate_edr_read >= 0.25)
		{
			presentation.immediate_edr_read = now;
			dispatch_async(dispatch_get_main_queue(), ^{ display_hdr_read(); });
		}
		layer_hdr_choose();
		if (presentation.stats_interval > 0.0 && now - presentation.stats_since >= presentation.stats_interval)
			pacing_log(now);
		latency_log(now);
		drawable_size_apply();
		/* (the drawable first, then the frame: a wait for a drawable, all
		of them on their way to the screen, then shows the newest frame
		queued by its end, not the one queued before it) */
		drawable = presentation.link ? nil : [presentation.layer nextDrawable];
		take_frame(&taken, 0, 0, NO);
		if (!taken.image)
			return;
		presentation.ticks++;
		if (!drawable)
		{
			image_release(taken.index);
			return;
		}
		present_taken(drawable, 0.0, &taken);
	}
}

@implementation HaloDisplayLinkTarget

- (void)metalDisplayLink:(CAMetalDisplayLink *)link needsUpdate:(CAMetalDisplayLinkUpdate *)update
{
	double start = seconds_now();

	if (atomic_load(&presentation.background))
		return;
	/* (the window hidden: the drawable would not reach the screen, and the
	frames are taken by hidden_refresh; the link's times keep its grid) */
	if (atomic_load(&presentation.hidden))
	{
		link_grid(update);
		presentation.last_tick = 0.0;
		return;
	}
	[self refresh:update];
	presentation.last_callback_seconds = seconds_now() - start;
	if (presentation.last_callback_seconds > presentation.callback_most_seconds)
		presentation.callback_most_seconds = presentation.last_callback_seconds;
	(void)link;
}

- (void)refresh:(CAMetalDisplayLinkUpdate *)update
{
	CAMetalDisplayLink *link = presentation.link;

	/* (vsync off: the game's frames are immediate_present's, the link
	let go, once they come and while no loading screen is up) */
	if (atomic_load(&presentation.immediate) && presentation.frames_seen)
	{
		BOOL loading;

		pthread_mutex_lock(&presentation.lock);
		loading = presentation.loading.active && !(presentation.loading.ready && presentation.queued);
		pthread_mutex_unlock(&presentation.lock);
		if (!loading)
		{
			link_state_apply(NO);
			immediate_request();
			return;
		}
	}

	/* (battery saver turned on or off, or the window on a display of
	another rate: the link's rate, from its next refresh, and its period
	measured again) */
	if (atomic_load(&presentation.battery_saver) != presentation.battery_saver_set ||
		atomic_exchange(&presentation.rate_changed, 0))
	{
		presentation.battery_saver_set = atomic_load(&presentation.battery_saver);
		link.preferredFrameRateRange = link_rate_range(presentation.battery_saver_set);
		memset(presentation.target_intervals, 0, sizeof(presentation.target_intervals));
	}

	@autoreleasepool
	{
		id<CAMetalDrawable> drawable = update.drawable;
		id<MTLTexture> image;
		double now = seconds_now(), target = update.targetPresentationTimestamp;
		BOOL idle;
		struct taken taken;
		/* (paced) the take's time and the refreshes' period, on the game's
		clock */
		uint64_t latch_ns = 0, period_ns = 0;
		struct loading_presentation_frame loading_frame;

		(void)link;
		presentation.ticks++;
		/* (display.hdr: the screen's headroom looked at four times a second,
		on the main thread, NSScreen's) */
		if (presentation.edr_ticks++ % 15 == 0)
			dispatch_async(dispatch_get_main_queue(), ^{ display_hdr_read(); });
		layer_hdr_choose();
		if (presentation.last_tick > 0.0 && presentation.refresh_rate > 0.0f &&
			now - presentation.last_tick > 1.5 / presentation.refresh_rate)
		{
			if (atomic_load(&presentation.drawables_pending) >= (int)presentation.layer.maximumDrawableCount - 1)
				presentation.gaps_starved++;
			else
				presentation.gaps_free++;
			if (presentation.last_gap)
				presentation.gaps_following++;
			if (presentation.last_callback_seconds > 1.0 / presentation.refresh_rate)
				presentation.gaps_after_slow++;
			if (update.targetPresentationTimestamp - presentation.last_target > 1.5 / presentation.refresh_rate)
				presentation.gaps_target_skipped++;
			else
				presentation.gaps_delivered_late++;
			presentation.last_gap = YES;
		}
		else
		{
			presentation.last_gap = NO;
		}
		presentation.last_tick = now;
		link_grid(update);
		if (presentation.stats_interval > 0.0 && now - presentation.stats_since >= presentation.stats_interval)
			pacing_log(now);
		latency_log(now);
		/* the frame is latched now (the link calls about two refreshes before
		the frame is on screen; one taken later, nearer the link's deadline,
		misses its refresh): the game starts each frame to be ready by the
		next latch (frame_pacing.h) */
		take_time(update.targetTimestamp, now, &latch_ns, &period_ns);
		drawable_size_apply();
		take_frame(&taken, latch_ns, period_ns, NO);
		image = taken.image;
		loading_frame = taken.loading;
		idle = taken.idle;
		if (!idle && !loading_frame.active && rate_adapt(image != nil, now))
		{
			link.preferredFrameRateRange = link_rate_range(presentation.battery_saver_set);
			memset(presentation.target_intervals, 0, sizeof(presentation.target_intervals));
		}
		if (!image && !idle && !loading_frame.active)
		{
			/* (the frame shown stays: nothing new to present) */
			presentation.skipped++;
			if (xgpu_metal_frame_waiting())
				presentation.skipped_gpu++;
			else if (atomic_load(&presentation.image_waiting))
				presentation.skipped_image++;
			else if (host_render_stream_playing())
				presentation.skipped_playing++;
			else
				presentation.skipped_game++;
			return;
		}

		present_taken(drawable, target, &taken);
	}
}

@end

/* the link's rate: a ProMotion display's follows the frames, up to its
highest; HALO_METAL_RATE, the link at a rate of its own (the pacing of
another display, tested on this one); battery saver (saving), a whole
fraction of the display's, 30 to 60 frames a second (frame_pacing.h). An
iPhone's is its highest alone: given a range, iOS chose 80 Hz on an iPhone
15 Pro Max that held 120 with its GPU half idle */
static CAFrameRateRange link_rate_range(int saving)
{
	float rate = presentation.refresh_rate > 0.0f ? presentation.refresh_rate : 60.0f;

#if TARGET_OS_IPHONE
	if (presentation.rate_halved && !saving && !getenv("HALO_METAL_RATE"))
	{
		rate /= 2.0f;
		return CAFrameRateRangeMake(rate, rate, rate);
	}
#endif

	if (getenv("HALO_METAL_RATE"))
		rate = (float)atof(getenv("HALO_METAL_RATE"));
	if (saving)
	{
		rate /= (float)frame_pacing_divisor(rate, BATTERY_SAVER_LEAST, BATTERY_SAVER_MOST);
		host_logf(HOST_LOG_INFO, "metal: battery saver: the display link at %.0f Hz", rate);
		return CAFrameRateRangeMake(rate, rate, rate);
	}
#if TARGET_OS_IPHONE
	/* (its highest alone: given a range, iOS slows the link to save power,
	to 80 Hz on an iPhone 15 Pro Max whose frames kept 120; rate_adapt's
	halving is off by default, its changes pausing the link) */
	return CAFrameRateRangeMake(rate, rate, rate);
#else
	return getenv("HALO_METAL_RATE") ? CAFrameRateRangeMake(rate, rate, rate) :
		CAFrameRateRangeMake(rate < 60.0f ? rate : 30.0f, rate, rate);
#endif
}

/* (the link's thread) the display link, on its run loop */
static void link_make(void)
{
	CAMetalDisplayLink *link = [[CAMetalDisplayLink alloc] initWithMetalLayer:presentation.layer];

	link.delegate = presentation.link_target;
	presentation.battery_saver_set = atomic_load(&presentation.battery_saver);
	link.preferredFrameRateRange = link_rate_range(presentation.battery_saver_set);
	link.preferredFrameLatency = 1.0f;
	presentation.link = link;
	[link addToRunLoop:[NSRunLoop currentRunLoop] forMode:NSDefaultRunLoopMode];
}

static void *presentation_thread(void *context)
{
	HaloDisplayLinkTarget *target = (__bridge_transfer HaloDisplayLinkTarget *)context;

	pthread_setname_np("metal presentation");
	@autoreleasepool
	{
		presentation.link_target = target;
		link_make();
		/* (a port of its own keeps the run loop waiting, not spinning,
		while there is no link: link_state_apply) */
		[[NSRunLoop currentRunLoop] addPort:[NSMachPort port] forMode:NSDefaultRunLoopMode];
#if !TARGET_OS_IPHONE
		/* (the hidden window's refreshes: hidden_refresh, from here; the
		window hidden before the thread was up) */
		presentation.link_run_loop = (CFRunLoopRef)CFRetain(CFRunLoopGetCurrent());
		if (atomic_load(&presentation.hidden))
			CFRunLoopPerformBlock(presentation.link_run_loop, kCFRunLoopDefaultMode, ^{ hidden_refresh(); });
#endif
	}
	for (;;)
	{
		@autoreleasepool
		{
			[[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate distantFuture]];
		}
	}
	return NULL;
}

/* (the main thread, as SDL reports the window's events) */
static bool SDLCALL window_event(void *userdata, SDL_Event *event)
{
	(void)userdata;
	if (event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED &&
		SDL_GetWindowFromID(event->window.windowID) == presentation.window)
	{
		int width = event->window.data1, height = event->window.data2;

		drawn_size(&width, &height);
		atomic_store(&presentation.pixel_width, (uint32_t)width);
		atomic_store(&presentation.pixel_height, (uint32_t)height);
	}
	return true;
}

#if !TARGET_OS_IPHONE
/* whether a screen's refresh is variable: ProMotion, or an Adaptive-Sync
display set to a variable rate in System Settings > Displays (its least
refresh interval well under its most; a fixed display's are the same) */
static BOOL screen_is_variable(NSScreen *screen)
{
	return screen && screen.minimumRefreshInterval > 0.0 &&
		screen.maximumRefreshInterval > screen.minimumRefreshInterval * 1.25;
}

/* (the main thread: the window opened, moved to another screen, or the
screens' settings changed) whether the window's screen is variable, for
display.vrr's auto (host_metal_display_variable), logged as it changes */
static void screen_variable_read(NSScreen *screen)
{
	int variable = screen_is_variable(screen) ? 1 : 0;

	if (atomic_exchange(&presentation.display_variable, variable) == variable)
		return;
	if (variable)
		host_logf(HOST_LOG_INFO, "metal: %s has a variable refresh, %.1f to %.1f Hz", screen.localizedName.UTF8String,
			1.0 / screen.maximumRefreshInterval, 1.0 / screen.minimumRefreshInterval);
	else
		host_logf(HOST_LOG_INFO, "metal: the window's screen has a fixed refresh");
}

/* (the main thread, as the window moves to another screen) the screen's
highest rate: the link's (link_rate_range), from its next refresh. The
guest's frames follow SDL's rate for the window's display by themselves
(sdl_platform.c's frame_interval_ns). */
static void display_rate_read(void)
{
	NSWindow *native = (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(presentation.window),
		SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
	NSScreen *screen = native.screen;
	float rate = screen ? (float)screen.maximumFramesPerSecond : 0.0f;

	screen_variable_read(screen);
	if (rate <= 0.0f || rate == presentation.refresh_rate)
		return;
	host_logf(HOST_LOG_INFO, "metal: the window is on %s, at up to %.0f Hz%s", screen.localizedName.UTF8String, rate,
		screen.minimumRefreshInterval < screen.maximumRefreshInterval ? " (variable)" : "");
	presentation.refresh_rate = rate;
	atomic_store(&presentation.rate_changed, 1);
}
#endif

/* the shaders built ahead of time (tools/macos_build.py): the app's
resource, or the file beside a bare executable (HALO_METAL_LIBRARY: another,
"" none) */
static const char *shader_library_path(void)
{
	static char path[1024];
	const char *chosen = getenv("HALO_METAL_LIBRARY");
	NSString *found;

	if (chosen)
		return *chosen ? chosen : NULL;
	found = [[NSBundle mainBundle] pathForResource:@"shaders" ofType:@"metallib"];
	if (!found)
		return NULL;
	snprintf(path, sizeof(path), "%s", found.fileSystemRepresentation);
	return path;
}

/* ---------- the caches the player clears (host_caches, guest_host.h)

The pipelines' archive and the ASTC textures' files are made again as the
game plays. Settings' CLEAR CACHES asks for them to go at the next start
(CACHES_REQUEST, a file in the app's caches folder), and they go as the
backend is set up, before it reads them (host_metal_initialize). */

#define CACHES_FOLDER "Library/Caches/OpenH1"
#define CACHES_REQUEST "clear_caches"

/* the pipelines' archive: HALO_METAL_ARCHIVE ("" none), or the app's caches
folder's, into path; NULL for none */
static const char *metal_archive_path(char *path, size_t size)
{
	const char *archive = getenv("HALO_METAL_ARCHIVE"), *home = getenv("HOME");

	if (!archive && home)
	{
		snprintf(path, size, "%s/" CACHES_FOLDER "/metal_pipelines.bin", home);
		archive = path;
	}
	return archive && *archive ? archive : NULL;
}

/* the caches' bytes, each file deleted with clear */
static unsigned long long caches_bytes(int clear)
{
	char path[1024], folder[1024];
	unsigned long long total = 0;
	struct stat status;
	const char *archive = metal_archive_path(path, sizeof(path));
	const char *astc = xgpu_metal_textures_astc_folder(folder, sizeof(folder));

	if (archive && !stat(archive, &status))
	{
		total += (unsigned long long)status.st_size;
		if (clear)
			remove(archive);
	}
	return total + xgpu_astc_cache_files(astc && *astc ? astc : NULL, clear);
}

/* the request's file, into path; NULL without a home */
static const char *caches_request_path(char *path, size_t size)
{
	const char *home = getenv("HOME");

	if (!home || !*home)
		return NULL;
	snprintf(path, size, "%s/" CACHES_FOLDER "/" CACHES_REQUEST, home);
	return path;
}

/* (a host import: menu_functions.c's CLEAR CACHES, by game_caches.c) the
caches' kilobytes; with what 1 their clearing asked for at the next start,
2 that asked for no longer */
unsigned int host_caches(int what)
{
	char path[1100];
	unsigned long long kilobytes;

	if ((what == 1 || what == 2) && caches_request_path(path, sizeof(path)))
	{
		if (what == 1)
		{
			FILE *file = fopen(path, "wb");

			if (file)
				fclose(file);
		}
		else
		{
			remove(path);
		}
	}
	kilobytes = caches_bytes(0) / 1024ULL;
	return kilobytes > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (unsigned int)kilobytes;
}

/* the backend, set up for this process (once; host_main.c, before the
guest starts, so that the command stream finds it) */
#if !TARGET_OS_IPHONE
static void metal_event_pump(void)
{
	SDL_PumpEvents();
}
#endif

int host_metal_initialize(void)
{
	static int result = -1;
	const char *edr = getenv("HALO_METAL_EDR_HEADROOM");
	struct xgpu_metal_options options;
	char path[1024];
	struct stat status;

	if (result >= 0)
		return result;
	/* (the caches gone first, if the player asked for it at the last run) */
	if (caches_request_path(path, sizeof(path)) && !stat(path, &status))
	{
		host_logf(HOST_LOG_INFO, "metal: the caches cleared, as Settings asked: %llu KB",
			caches_bytes(1) / 1024ULL);
		remove(path);
	}
	atomic_store(&presentation.edr_potential, float_bits(1.0f));
	atomic_store(&presentation.edr_current, float_bits(1.0f));
	atomic_store(&presentation.hdr_paper_white_nits, 0);
	atomic_store(&presentation.hdr_paper_white, 100);
	atomic_store(&presentation.hdr_ui_nits, 0);
	if (edr && atof(edr) > 0.0)
		host_metal_hdr_override((float)atof(edr));
	memset(&options, 0, sizeof(options));
	options.archive_path = metal_archive_path(path, sizeof(path));
#if TARGET_OS_SIMULATOR
	/* (the iOS simulator's GPU has no binary archives: Metal stops the
	process at the first pipeline made with one) */
	options.archive_path = NULL;
#endif
	options.library_path = shader_library_path();
	options.page_size = (uint32_t)getpagesize();
	/* (the 3D view in one pass on iOS, whose GPUs pay the most for a pass's
	stores and loads: xgpu_metal.h; HALO_METAL_ASIDE_BREAK=1 or 0 chooses) */
#if TARGET_OS_IPHONE
	options.aside_continue = 1;
#endif
	if (getenv("HALO_METAL_ASIDE_BREAK") && *getenv("HALO_METAL_ASIDE_BREAK"))
		options.aside_continue = !atoi(getenv("HALO_METAL_ASIDE_BREAK"));
	options.guest_extent = host_memory_readable_extent;
	result = xgpu_metal_initialize(&options);
	if (result)
	{
		host_memory_remapped = xgpu_metal_guest_remapped;
		host_render_stream_set_backend(xgpu_metal_stream_backend());
#if !TARGET_OS_IPHONE
		host_render_stream_set_event_pump(metal_event_pump);
#endif
		xgpu_metal_stream_set_shaders(xgpu_metal_shaders());
		host_render_record_set_shooter(xgpu_metal_stream_shot);
		host_render_stream_set_screenshot_writer(host_screenshot_write);
		host_render_stream_set_screenshot_halves_writer(host_screenshot_write_halves);
	}
	return result;
}

/* (a host import: the guest's sdl_platform.c, as battery saver turns on or
off) the link's rate, set on its thread at its next refresh */
void host_metal_battery_saver(int on)
{
	atomic_store(&presentation.battery_saver, on ? 1 : 0);
}

/* (a host import: the guest's sdl_platform.c, as the window opens and as
display.vsync or display.low_latency changes; mode: 1 vsync on, 2
display.low_latency "off") vsync on, the game is paced by the link's
refreshes; off, it draws as fast as its own clock lets it (display.max_fps,
sdl_platform.c's platform_video_swap) and (macOS) each frame is presented as
it comes, unsynced (immediate_present); iOS's refreshes show the newest
frame, those queued before it dropped (as HALO_METAL_UNPACED).

display.low_latency ("auto" and "on"; frame_pacing.h): with vsync on, each
frame is started just in time for the refresh it is for (as before). With
vsync off (macOS) each frame is started just in time for the GPU
(HOST_RENDER_DISPLAY_VARIABLE, as VRR's on Vulkan): at most one frame
before it still unfinished on the GPU (host_render_stream_frames_ahead(1)),
its start its lead before the GPU is predicted free of that one
(xgpu_metal.m tells the stream each command buffer's completion:
host_render_stream_gpu_passed). The game writes a frame while the GPU draws
the one before, so the frame rate is the longer of the two, as before; but
a GPU-bound game no longer runs two frames ahead of it. Before (the
stream's frames_in_flight, 2), a frame's input was read once the frame
three before it was done: GPU-bound at 120 Hz (an M1 Max at its full
8.3 ms), each picture was about three of the GPU's frames, 25 ms, old when
shown, where now it is one and the game's lead. "off": vsync on, the
frames bounded by the display alone (HOST_RENDER_DISPLAY_BOUNDED); vsync
off, the stream's frames in flight, as before.

mode 4, display.vrr on (macOS; the guest gives vsync too): the display's
refresh follows the frames. Each is presented as it comes, as with vsync
off, but in sync with the display (link_state_apply's displaySyncEnabled):
a variable display shows it as soon as it is ready, within its range, and
never tears. The display does not pace the game (no link, no phase:
host_metal_frame_phase); the guest's clock holds the frames under its
highest rate (frame_interval_ns), and each is started just in time for the
GPU, whatever display.low_latency says (as VRR on Vulkan), so that none
queues for the display while the GPU is the slower. */
void host_metal_vsync(int mode)
{
#if TARGET_OS_IPHONE
	BOOL vrr = NO;
#else
	BOOL vrr = (mode & 4) != 0;
#endif
	BOOL on = (mode & 1) != 0 && !vrr;
	BOOL unpaced = !on || presentation.unpaced_forced;
	int paced;

	pthread_mutex_lock(&presentation.lock);
	presentation.unpaced = unpaced;
	presentation.low_latency_off = (mode & 2) != 0;
	pthread_cond_broadcast(&presentation.freed);
	pthread_mutex_unlock(&presentation.lock);
	paced = !unpaced ? (presentation.low_latency_off ? HOST_RENDER_DISPLAY_BOUNDED : HOST_RENDER_DISPLAY_PACED) : 0;
#if !TARGET_OS_IPHONE
	if (!on && !presentation.unpaced_forced && (!presentation.low_latency_off || vrr))
		paced = HOST_RENDER_DISPLAY_VARIABLE;
#endif
	host_render_stream_frames_ahead(paced == HOST_RENDER_DISPLAY_VARIABLE ? 1 : -1);
	/* (display.low_latency, auto on: each frame's lead the last frame's,
	its wait on the GPU driven to nothing; off, with VRR: the most of the
	last frames', the GPU never left waiting: frame_pacing.h) */
	host_render_stream_variable_latency(!presentation.low_latency_off);
	host_render_stream_display_paced(paced);
	if (vrr != (atomic_load(&presentation.vrr) != 0))
		host_logf(HOST_LOG_INFO, vrr ? "metal: variable refresh on: each frame presented in sync with the display as "
			"soon as it is ready, the display refreshing for it" : "metal: variable refresh off");
	if (paced != presentation.pacing_told)
		host_logf(HOST_LOG_INFO, "metal: low latency %s", pacing_words(paced));
	presentation.pacing_told = paced;
#if !TARGET_OS_IPHONE
	/* (each frame presented as it comes: immediate_present, the layer out
	of sync with the display, or in sync with VRR on; the link and the
	layer as before, with vsync on) */
	atomic_store(&presentation.vrr, vrr ? 1 : 0);
	atomic_store(&presentation.immediate, !on);
	immediate_request();
#endif
}

/* (port/macos/xgpu_metal_temporal.m) 1 MetalFX's temporal scaler, 2 its
spatial one alone, 0 neither */
int xgpu_metal_metalfx_supported(void);

/* (a host import: the guest's port_config.c, display.temporal_aa's and
display.render_scale's defaults) whether the GPU has MetalFX's temporal
scaler (Apple silicon, an iPhone or iPad of an A14 or later): "metalfx" is
the default there; elsewhere (an Intel Mac's GPU without it, an older
device, or one with the spatial scaler alone) "off", the picture as before */
int host_metal_metalfx_temporal(void)
{
	return xgpu_metal_metalfx_supported() == 1;
}

/* (a host import: the guest's port_config.c, display.vsync's default)
whether the main display's refresh is variable (ProMotion, an adaptive
sync display: its least refresh interval under its most): display.vsync
is on there by default, the link's rate following the frames
(link_rate_range). Read once, on the main thread (the guest's) */
int host_metal_display_adaptive(void)
{
#if TARGET_OS_IPHONE
	return 0;
#else
	static int adaptive = -1;

	if (adaptive < 0)
	{
		NSScreen *screen = NSScreen.mainScreen ? NSScreen.mainScreen : NSScreen.screens.firstObject;

		adaptive = screen_is_variable(screen);
		host_logf(HOST_LOG_INFO, "metal: the display's refresh is %s (%.1f to %.1f Hz): display.vsync %s by default",
			adaptive ? "variable" : "fixed", screen && screen.maximumRefreshInterval > 0.0 ?
			1.0 / screen.maximumRefreshInterval : 0.0, screen && screen.minimumRefreshInterval > 0.0 ?
			1.0 / screen.minimumRefreshInterval : 0.0, adaptive ? "on" : "off");
	}
	return adaptive;
#endif
}

/* (a host import: the guest's sdl_platform.c, display.vrr's auto, any
thread) whether the window's screen has a variable refresh now (ProMotion,
an Adaptive-Sync display set to a variable rate), as the main thread last
read it (screen_variable_read: the window opened, moved to another screen,
the screens' settings changed); iOS's, none */
int host_metal_display_variable(void)
{
#if TARGET_OS_IPHONE
	return 0;
#else
	return atomic_load(&presentation.display_variable);
#endif
}

/* (a host import: the guest's sdl_platform.c, on the main thread) whether
the window's screen has a camera housing (its safe area short of the top):
a fullscreen Space is put below it, so the game's fullscreen is a window over
the screen's whole frame there (platform_fullscreen_kind_apply). 0 on iOS,
whose layer fills the screen already */
int host_metal_screen_housing(uint32_t window)
{
#if TARGET_OS_IPHONE
	(void)window;
	return 0;
#else
	SDL_Window *object = host_sdl_handle_get(window, _handle_window);
	NSWindow *native = object ? (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(object),
		SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL) : nil;
	NSScreen *screen = native.screen ? native.screen : NSScreen.mainScreen;

	if (@available(macOS 12.0, *))
		return screen && screen.safeAreaInsets.top > 0.0 ? 1 : 0;
	return 0;
#endif
}

/* (host imports: the guest's sdl_platform.c, before each frame with vsync
off) the game starts its frames at fixed phases of the display's
refreshes, so that the newest frame each refresh takes is always as old:
one starts its budget (the most a frame has taken from its input read to
queued, take_budget) before a refresh's take, the others (two frames a
refresh at display.max_fps's twice the refresh rate) whole steps after it
but none before the take (sdl_platform.c's platform_frame_slot). Frames
on a clock of their own
beat against the display's: the frame shown was then one just drawn or one
an interval older, and the game's time on screen stepped unevenly (on an
M2 at 60 Hz, up to 20% of the refreshes by more than 4 ms). The phase is
a start time on the game's clock (CLOCK_MONOTONIC nanoseconds), any of
whose refreshes' periods later or earlier is one too; 0 while the display
paces the game, or before its first refresh. */
unsigned long long host_metal_frame_phase(void)
{
	/* (none where each frame is presented as it comes: immediate_present) */
	if (!presentation.unpaced || atomic_load(&presentation.immediate) || !atomic_load(&presentation.take_period_ns))
		return 0;
	return atomic_load(&presentation.take_phase_ns);
}

/* the refreshes' period in nanoseconds (0: not known yet) */
unsigned int host_metal_frame_period(void)
{
	return (unsigned int)atomic_load(&presentation.take_period_ns);
}

/* the time in nanoseconds from the phase to the refresh's take: the
shown frame's budget; a frame started in it, after the shown one, could be
ready for the take too, and be shown instead (as the frame's cost varies:
uneven again) */
unsigned int host_metal_frame_budget(void)
{
	return (unsigned int)atomic_load(&presentation.take_budget_published_ns);
}

/* until a frame's start (CLOCK_MONOTONIC nanoseconds), on time: the
guest's own timed waits ended up to 8 ms late (an M2), each such frame
missing its refresh's take */
void host_metal_sleep_until(unsigned long long when)
{
	host_render_stream_sleep_until(when);
}

#if TARGET_OS_IPHONE
/* port/ios/touch_controls.m */
void host_touch_overlay_install(void *window);
/* port/ios/host_app.m: display.render_scale */
float host_app_render_scale(void);
#endif

/* the window's pixels the game draws, and the drawables are made: on iOS
display.render_scale of them, which the display scales up */
static void drawn_size(int *width, int *height)
{
#if TARGET_OS_IPHONE
	*width = (int)(*width * host_app_render_scale() + 0.5f) & ~1;
	*height = (int)(*height * host_app_render_scale() + 0.5f) & ~1;
#else
	(void)width;
	(void)height;
#endif
}

/* (iOS: port/ios/host_app.m, as the app goes to the background and comes
back) nothing presented while away */
void host_metal_background(int away)
{
	atomic_store(&presentation.background, away ? 1 : 0);
}

/* (the replay's: port/macos/tools/halo_replay.m) */
void host_metal_set_unpaced(int unpaced)
{
	presentation.unpaced = unpaced ? YES : NO;
}

/* (a host import: the guest's sdl_platform.c, on the main thread) */
int host_metal_window_open(uint32_t window)
{
	SDL_Window *object = host_sdl_handle_get(window, _handle_window);
	id<MTLLibrary> library;
	MTLRenderPipelineDescriptor *descriptor;
	MTLSamplerDescriptor *sampler;
	NSError *error = nil;
	pthread_t thread;
	pthread_attr_t attributes;
	int width = 0, height = 0, created;
	const char *stats = getenv("HALO_METAL_STATS");

	if (!object || presentation.window || !host_metal_initialize())
		return 0;
	presentation.view = SDL_Metal_CreateView(object);
	if (!presentation.view)
	{
		host_logf(HOST_LOG_ERROR, "metal: cannot make the window's view: %s", SDL_GetError());
		return 0;
	}
	presentation.window = object;
	/* (in front: a window started behind others, as one from a terminal
	can be, shows nothing until it is brought forward, and the drawables
	presented meanwhile never reach the screen) */
	SDL_RaiseWindow(object);
#if TARGET_OS_IPHONE
	/* (the touch controls over the game's view: port/ios/touch_controls.m) */
	host_touch_overlay_install(SDL_GetPointerProperty(SDL_GetWindowProperties(object),
		SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL));
#endif
	presentation.layer = (__bridge CAMetalLayer *)SDL_Metal_GetLayer(presentation.view);
	presentation.layer.device = xgpu_metal_device();
	presentation.layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
	layer_space_set(NO);
	/* (read back for HALO_LOADING_CAPTURE_DIR's pictures of the screen:
	loading_screen_capture) */
	presentation.layer.framebufferOnly = !getenv("HALO_LOADING_CAPTURE_DIR");
	/* (the presentation writes every pixel, alpha 1: the window server
	need not draw what is behind the window, nor blend the window over it) */
	presentation.layer.opaque = YES;
	presentation.layer.maximumDrawableCount = 3;
	SDL_GetWindowSizeInPixels(object, &width, &height);
	drawn_size(&width, &height);
	atomic_store(&presentation.pixel_width, (uint32_t)width);
	atomic_store(&presentation.pixel_height, (uint32_t)height);
	presentation.layer.drawableSize = CGSizeMake(width, height);
	presentation.drawable_width = (uint32_t)width;
	presentation.drawable_height = (uint32_t)height;
	{
#if TARGET_OS_IPHONE
		UIWindow *native = (__bridge UIWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(object),
			SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
		UIScreen *screen = native.windowScene.screen ? native.windowScene.screen : UIScreen.mainScreen;

		presentation.refresh_rate = (float)screen.maximumFramesPerSecond;
		host_logf(HOST_LOG_INFO, "metal: window %dx%d pixels (scale %.1f), display at up to %ld Hz", width, height,
			screen.nativeScale, (long)screen.maximumFramesPerSecond);
#else
		NSWindow *native = (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(object),
			SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
		NSScreen *screen = native.screen ? native.screen : NSScreen.mainScreen;

		presentation.refresh_rate = (float)screen.maximumFramesPerSecond;
		host_logf(HOST_LOG_INFO, "metal: window %dx%d pixels (scale %.1f), display %s at up to %ld Hz%s", width, height,
			screen.backingScaleFactor, screen.localizedName.UTF8String, (long)screen.maximumFramesPerSecond,
			screen.minimumRefreshInterval < screen.maximumRefreshInterval ? " (variable)" : "");
		screen_variable_read(screen);
#endif
	}

	if (!host_metal_present_initialize())
		return 0;
	library = xgpu_metal_fixed_library();
	descriptor = xgpu_metal_present_descriptor();
	descriptor.vertexFunction = [library newFunctionWithName:@"halo_present_vertex"];
	descriptor.fragmentFunction = [library newFunctionWithName:@"halo_present_fragment"];
	presentation.present_pipeline = library ? [xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor
		error:&error] : nil;
	if (!presentation.present_pipeline)
	{
		host_logf(HOST_LOG_ERROR, "metal: the presentation's pipeline: %s", error.localizedDescription.UTF8String);
		return 0;
	}
	descriptor = xgpu_metal_present_descriptor();
	descriptor.vertexFunction = [library newFunctionWithName:@"xgpu_clear_vertex"];
	descriptor.fragmentFunction = [library newFunctionWithName:@"xgpu_clear_fragment"];
	presentation.loading_pipeline = [xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor error:&error];
	if (!presentation.loading_pipeline)
	{
		host_logf(HOST_LOG_ERROR, "metal: the loading presentation's pipeline: %s", error.localizedDescription.UTF8String);
		return 0;
	}
	/* (and into an EDR layer: display.hdr) */
	descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
	presentation.loading_edr_pipeline = [xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor error:&error];
	/* the loading screen's sharp frame's programs (loading_art.h's "drawn
	by the GPU"), into RGBA8 textures; without them the processor draws it */
	descriptor = [MTLRenderPipelineDescriptor new];
	descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
	descriptor.vertexFunction = post_function(XGPU_METAL_POST_VERTEX);
	descriptor.fragmentFunction = post_function(XGPU_METAL_POST_LOADING);
	presentation.loading_gpu_frame = descriptor.vertexFunction && descriptor.fragmentFunction ?
		[xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor error:&error] : nil;
	descriptor.fragmentFunction = post_function(XGPU_METAL_POST_LOADING_PICTURE);
	presentation.loading_gpu_picture = descriptor.vertexFunction && descriptor.fragmentFunction ?
		[xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor error:&error] : nil;
	presentation.loading_gpu = presentation.loading_gpu_frame && presentation.loading_gpu_picture;
	if (presentation.loading_gpu)
		loading_art_gpu(&presentation.loading_art, 1);
	else
		host_logf(HOST_LOG_WARN, "metal: the loading screen's sharp frame's pipelines cannot be made: "
			"the processor draws it");
	/* display.hdr: the presentation into an EDR layer (its encoding, from
	xgpu_hdr.c's GLSL: xgpu_metal_post_shaders.h) */
	descriptor = [MTLRenderPipelineDescriptor new];
	descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
	descriptor.vertexFunction = post_function(XGPU_METAL_POST_VERTEX);
	descriptor.fragmentFunction = post_function(XGPU_METAL_POST_HDR_ENCODE);
	presentation.edr_pipeline = descriptor.vertexFunction && descriptor.fragmentFunction ?
		[xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor error:&error] : nil;
	if (!presentation.edr_pipeline)
		host_logf(HOST_LOG_WARN, "metal: no HDR presentation (%s): the window stays SDR",
			error ? error.localizedDescription.UTF8String : "its functions");
	/* display.gamma and the dither: the presentation into an SDR layer by
	the frame's last pass (xgpu_hdr.c's GLSL: xgpu_metal_post_shaders.h) */
	error = nil;
	descriptor = xgpu_metal_present_descriptor();
	descriptor.vertexFunction = post_function(XGPU_METAL_POST_VERTEX);
	descriptor.fragmentFunction = post_function(XGPU_METAL_POST_HDR_ENCODE);
	presentation.sdr_pipeline = descriptor.vertexFunction && descriptor.fragmentFunction ?
		[xgpu_metal_device() newRenderPipelineStateWithDescriptor:descriptor error:&error] : nil;
	if (!presentation.sdr_pipeline)
		host_logf(HOST_LOG_WARN, "metal: no display.gamma (%s): the frame is shown as drawn",
			error ? error.localizedDescription.UTF8String : "its functions");
	display_hdr_read();
#if !TARGET_OS_IPHONE
	[[NSNotificationCenter defaultCenter] addObserverForName:NSWindowDidChangeScreenNotification object:nil
		queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) {
			(void)note;
			display_hdr_read();
			display_rate_read();
		}];
	/* (a display's refresh set to variable or fixed in System Settings >
	Displays, the window staying on it: display.vrr's auto) */
	[[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidChangeScreenParametersNotification
		object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) {
			(void)note;
			display_rate_read();
		}];
	{
		NSWindow *native = (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(object),
			SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);

		[[NSNotificationCenter defaultCenter] addObserverForName:NSWindowDidChangeOcclusionStateNotification
			object:native queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) {
				(void)note;
				window_visibility_read();
			}];
		window_hide_test_start();
	}
#endif
	sampler = [MTLSamplerDescriptor new];
	sampler.minFilter = MTLSamplerMinMagFilterLinear;
	sampler.magFilter = MTLSamplerMinMagFilterLinear;
	presentation.present_sampler = [xgpu_metal_device() newSamplerStateWithDescriptor:sampler];
	loading_upload_initialize();

	/* (macOS delays the timers of a process it thinks in the background,
	by tens of milliseconds: the game's waits for the display's refreshes
	are each a few milliseconds, frame_pacing.h) */
	presentation.activity = [[NSProcessInfo processInfo]
		beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
		reason:@"The game draws a frame for each of the display's refreshes"];
	SDL_AddEventWatch(window_event, NULL);
	presentation.stats_interval = stats ? atof(stats) : 0.0;
	presentation.take_margin = (getenv("HALO_METAL_TAKE_MARGIN_MS") ? atof(getenv("HALO_METAL_TAKE_MARGIN_MS")) :
		TAKE_MARGIN_MS) / 1000.0;
	presentation.unpaced = presentation.unpaced_forced =
		getenv("HALO_METAL_UNPACED") && atoi(getenv("HALO_METAL_UNPACED"));
	/* (the game starts each frame as the display takes the last: frame_pacing.h) */
	host_render_stream_display_paced(!presentation.unpaced);
	presentation.pacing_told = presentation.unpaced ? 0 : HOST_RENDER_DISPLAY_PACED;
	presentation.stats_since = presentation.started = seconds_now();
	atomic_store(&presentation.present_slack_least_us, 1000000);
	atomic_store(&presentation.active, 1);
	/* (the display's deadlines are each refresh's: the scheduler runs it
	first, as it does the main threads of apps in front) */
	pthread_attr_init(&attributes);
	pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
	created = pthread_create(&thread, &attributes, presentation_thread, (__bridge_retained void *)[HaloDisplayLinkTarget new]);
	pthread_attr_destroy(&attributes);
	if (created != 0)
	{
		atomic_store(&presentation.active, 0);
		host_logf(HOST_LOG_ERROR, "metal: cannot start the presentation thread");
		return 0;
	}
	pthread_detach(thread);
	return 1;
}
