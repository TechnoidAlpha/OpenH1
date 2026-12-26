/*
HALO_REPLAY.C

The renderer's command stream replayed from a recording with the Vulkan
backend (HALO_RENDER_RECORD: port/android/host/host_render_record.h), on
the Linux builds' host: the replay of port/tools/replay/host_render_replay.h,
its options and its service (--serve), offscreen (no window: the backend
draws the frames and reads them back, as the game's does with SDL's
offscreen driver). ninja linux_replay builds it as build/<name>/halo_replay;
ninja windows_replay, with the Windows host's renderer and its POSIX
functions (tools/windows_build.py), as build/windows/halo_replay.exe.

The pipeline cache is <file>.vkpipelines (HALO_VULKAN_PIPELINE_CACHE names
another file, or none: empty); HALO_VULKAN_VALIDATION=1 turns on the
validation layers. HALO_LT_SHADER_DIR (debug) reads the ray-traced
lighting's kernels from that folder's SPIR-V (tools/vulkan_lt_shaders.py
--spv), again at each "reload" request.
*/

#include "host.h"
#include "host_render_record.h"
#include "host_render_replay.h"
#include "host_render_stream.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_pt_mean.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* ---------- what the host gives the backend, here */

/* (no window: the backend asks for none) */
void *host_sdl_handle_get(uint32_t handle, int type)
{
	(void)handle;
	(void)type;
	return NULL;
}

/* (no display: a 60 Hz one's) */
uint64_t host_vulkan_display_period(void)
{
	return 16666667;
}

/* ---------- the platform */

static int vulkan_initialize(int window, int width, int height)
{
	struct xgpu_vulkan_options options;
	static struct host_render_backend backend;
	const char *validation = getenv("HALO_VULKAN_VALIDATION"), *cache = getenv("HALO_VULKAN_PIPELINE_CACHE");

	(void)window;
	memset(&options, 0, sizeof(options));
	options.cache_path = cache && *cache ? cache : NULL;
	options.validation = validation && atoi(validation);
	/* (HALO_GPU, the game's display.gpu variable: a device's index or a part
	of its name, else auto; a rig pins it to keep off a GPU its other work
	holds, tools/rig/README.md) */
	options.gpu = getenv("HALO_GPU");
	/* (its frames' GPU times) */
	options.statistics = 1;
	if (!xgpu_vulkan_initialize(&options))
		return 0;
	xgpu_vulkan_window_resized((uint32_t)width, (uint32_t)height);
	backend = *xgpu_vulkan_stream_backend();
	/* (a world pipeline waited for, not its stand-in drawn: the frames
	played from the start have no map preparation's pipelines) */
	xgpu_vulkan_stream_wait_world(1);
	/* (and every pipeline a draw is skipped without: the first frames drew
	less while their compilers ran, so a fresh start and a play after a
	reload, its pipelines made, drew different frames) */
	xgpu_vulkan_pipelines_waited(1);
	host_render_stream_set_backend(&backend);
	host_render_record_set_shooter(xgpu_vulkan_stream_shot);
	return 1;
}

static void vulkan_frame_statistics(struct host_render_replay_statistics *to)
{
	struct xgpu_vulkan_statistics statistics;

	xgpu_vulkan_statistics(&statistics);
	to->gpu_ms = statistics.gpu_frames ? statistics.gpu_milliseconds / statistics.gpu_frames : 0.0;
	to->compile_ms = statistics.pipeline_seconds * 1000.0;
	to->draws = statistics.draws;
	to->compiles = statistics.pipelines_made;
}

static void vulkan_ids_draw(uint32_t index)
{
	xgpu_vulkan_stream_ids_draw(index);
}

/* ---------- the cost: each draw timed with timestamps about it
(xgpu_vulkan_timing_*); the service's subtraction needs only the frame's
and its passes' */

static struct host_render_replay_pass_time cost_passes[2048];

static int vulkan_cost_end(struct host_render_replay_cost *cost)
{
	struct xgpu_vulkan_timing timing;
	uint32_t index;

	if (!xgpu_vulkan_timing_wait(10.0, &timing))
		return 0;
	if (timing.pass_count > sizeof(cost_passes) / sizeof(cost_passes[0]))
		timing.pass_count = sizeof(cost_passes) / sizeof(cost_passes[0]);
	for (index = 0; index < timing.pass_count; index++)
	{
		memset(&cost_passes[index], 0, sizeof(cost_passes[index]));
		cost_passes[index].kind = timing.passes[index].kind;
		cost_passes[index].width = timing.passes[index].width;
		cost_passes[index].height = timing.passes[index].height;
		cost_passes[index].draws = timing.passes[index].draws;
		cost_passes[index].ms = timing.passes[index].ms;
		cost_passes[index].start_ms = timing.passes[index].start_ms;
	}
	cost->frame_ms = timing.frame_ms;
	cost->passes = cost_passes;
	cost->pass_count = timing.pass_count;
	cost->draw_pass = timing.draw_pass;
	cost->draw_count = timing.draw_count;
	cost->draw_ms = timing.draw_ms;
	cost->draw_method = "timestamps";
	cost->note = timing.note;
	return 1;
}

/* ---------- the CPU's time: the backend's calls of the driver, counted and
timed by kind (xgpu_vulkan_calls_watch) */

static void vulkan_calls_watch(uint64_t *ticks, uint64_t *counts)
{
	xgpu_vulkan_calls_watch(ticks, counts, ticks ? host_render_replay_ticks : NULL);
}

/* ---------- debug: lt2's views (the service's rt_view) */

/* the views' fields */
static const char *const vulkan_light_view_names[4] = { "r", "g", "b", "a" };

/* Material diagnostics decode directly from PT-native G-buffer (DI_SURF + PT_MAT +
albedo + emission) or from the ordinary guides in reference/hybrid mode.
Keep the existing light view numbers stable. */
int xgpu_vulkan_lt2_pt_native_view_read(int which, float **values, uint32_t *width, uint32_t *height);

static int vulkan_view_index(const char *name)
{
	static const char *const names[] = {
		"lt2", "lt2_mask", "lt2_reflect", "lt2_material", "lt2_normal", "lt2_face",
		"lt2_albedo", "lt2_specular", "lt2_emission"
	};
	int i;

	for (i = 0; name && i < (int)(sizeof(names) / sizeof(names[0])); i++)
		if (!strcmp(names[i], name))
			return i;
	return -1;
}

/* Request the diagnostic images, including still-light coverage for the PT mask. */
static const char *vulkan_view_setting(const char *name)
{
	return vulkan_view_index(name) >= 3 ? "HALO_LT2_VIEWS=0" : vulkan_view_index(name) >= 0 ?
		"HALO_LT2_VIEWS=1" : NULL;
}

/* "lt2": lt2's diffuse light (rgb, E / pi), "lt2_reflect" its reflections' radiance, and "lt2_mask": r the vis's kind,
g the suns' visibility, b the bake held (xgpu_vulkan_lt2.h's xgpu_vulkan_lt2_view_read; tools/lt2_reference.py; with
HALO_LT2_REFERENCE, the reference's in lt2's place) */
static int vulkan_view_read(const char *name, struct host_render_replay_view *view)
{
	uint32_t width, height;
	int which = vulkan_view_index(name);

	memset(view, 0, sizeof(*view));
	if (!vulkan_view_setting(name) ||
		(!xgpu_vulkan_lt2_view_read(which, &view->values, &width, &height) &&
		!(which >= 3 && xgpu_vulkan_lt2_pt_native_view_read(which, &view->values, &width, &height))))
		return 0;
	view->width = width;
	view->height = height;
	view->fields = 4;
	view->names = vulkan_light_view_names;
	return 1;
}

static void vulkan_shaders_reload_keep_scene(const char *folder)
{
	if (folder)
		xgpu_vulkan_lt_kernels_reload(folder);
	xgpu_vulkan_lt_settings_set();
}

static int vulkan_rt_mesh_swap(uint32_t id, const void *data, uint32_t size, int skinned)
{
	xgpu_vulkan_rt_mesh_release(id);
	xgpu_vulkan_rt_mesh_indexed(id, data, size, skinned);
	return 1;
}

static const struct host_render_replay_platform vulkan_platform =
{
	.backend = "vulkan",
	.initialize = vulkan_initialize,
	.shutdown = xgpu_vulkan_shutdown,
	.frame_statistics = vulkan_frame_statistics,
	.gpu_time_drain = xgpu_vulkan_gpu_time_drain,
	.read_target = xgpu_vulkan_stream_read,
	.read_halves = xgpu_vulkan_stream_read_halves,
	.lt2_baked = xgpu_vulkan_lt2_bake_settled,
	.lt_settings_changed = xgpu_vulkan_lt_settings_set,
	.ids_begin = xgpu_vulkan_stream_ids_begin,
	.ids_draw = vulkan_ids_draw,
	.ids_read = xgpu_vulkan_stream_ids_read,
	.ids_end = xgpu_vulkan_stream_ids_end,
	.cost_begin = xgpu_vulkan_timing_begin,
	.cost_draw_method = "timestamps",
	.cost_draw = xgpu_vulkan_timing_draw,
	.cost_end = vulkan_cost_end,
	.call_kinds = XGPU_VULKAN_CALL_KINDS,
	.call_kind_names = xgpu_vulkan_call_kind_names,
	.calls_watch = vulkan_calls_watch,
	/* (debug: the ray-traced lighting's kernels from HALO_LT_SHADER_DIR's
	SPIR-V, read again on "reload") */
	.shaders_reload = xgpu_vulkan_lt_shaders_reload,
	.shaders_reload_keep_scene = vulkan_shaders_reload_keep_scene,
	.rt_mesh_swap_begin = xgpu_vulkan_rt_mesh_swap_begin,
	.rt_mesh_swap = vulkan_rt_mesh_swap,
	.rt_mesh_swap_end = xgpu_vulkan_rt_mesh_swap_end,
	/* (debug: lt2's views, rt_view) */
	.view_read = vulkan_view_read,
	.view_setting = vulkan_view_setting,
	/* (debug: the light list built again by the light-list unit) */
	.lt_lights_take = xgpu_vulkan_lt_lights_take,
	/* (an image or buffer the device had no memory for: the replay fails) */
	.failed = xgpu_vulkan_failed,
	.pt_mean_begin = xgpu_vulkan_pt_mean_begin,
	.pt_mean_end = xgpu_vulkan_pt_mean_end,
};

int main(int argc, char *argv[])
{
	char cache[4200];
	int index;

	/* (debug.pass_times, as the game reads it: each pass's GPU time logged,
	every so many frames; port/tools/replay's host_pass_times) */
	if (getenv("HALO_PASS_TIMES") && atoi(getenv("HALO_PASS_TIMES")) > 0)
		host_pass_times = atoi(getenv("HALO_PASS_TIMES"));
	/* (the pipeline cache beside the recording, as Metal's archive is) */
	for (index = 1; index < argc; index++)
	{
		if (!strcmp(argv[index], "--compare"))
			break;
		if (argv[index][0] != '-' && (index == 1 || argv[index - 1][0] != '-' || !strcmp(argv[index - 1], "--serve") ||
			!strcmp(argv[index - 1], "--quiet") || !strcmp(argv[index - 1], "--verbose") ||
			!strcmp(argv[index - 1], "--unpaced")))
		{
			snprintf(cache, sizeof(cache), "%s.vkpipelines", argv[index]);
#ifdef _WIN32
			if (!getenv("HALO_VULKAN_PIPELINE_CACHE"))
				_putenv_s("HALO_VULKAN_PIPELINE_CACHE", cache);
#else
			setenv("HALO_VULKAN_PIPELINE_CACHE", cache, 0);
#endif
			break;
		}
	}
	index = host_render_replay_main(argc, argv, &vulkan_platform);
#ifndef _WIN32
	/* (ended as the game ends, host_exit's _exit: the backend's shutdown
	destroys no device, so the driver's own threads may still run (NVIDIA's
	compiles a pipeline again, optimized, on threads of its own after it
	is made); exit()'s teardown of the libraries under them crashed about
	one replay in three as it ended, SIGSEGV in NVIDIA's SPIR-V compiler's
	thread, or glibc's "double free or corruption", after a whole replay,
	its pictures and numbers already out) */
	fflush(NULL);
	_exit(index);
#else
	return index;
#endif
}
