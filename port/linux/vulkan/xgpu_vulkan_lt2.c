/*
XGPU_VULKAN_LT2.C

The new ray-traced lighting pipeline's frame and its kernels' dispatch
(xgpu_vulkan_lt2.h, docs/lt2.md): the frame lane's. Its kernels are compute
kernels with a pipeline layout of their own (lt/lt2_common.glsl), not draws of
the game's draw path: every image and buffer by its slot, written as storage,
the counts of a sparse pass's launch the GPU's own (an indirect dispatch).
*/

#include "xgpu_vulkan_lt2.h"
#include "pt/pt_registry.h"
#include "pt/pt_cluster_pvs.h"
#include "xgpu_vulkan_lt2_visibility.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_exposure.h"
#include "xgpu_vulkan_pt_resolve.h"
#include "xgpu_vulkan_pt_mean.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_sky_atmo.h"
#include "host.h"
#include "host_render_stream.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lt/lt2_blue_noise.inc"

/* Lane D helpers in xgpu_vulkan_lt2_lights.c for overlapping air-grid compute on async queue during DLSS RR. */
extern void xgpu_vulkan_lt2_lights_draw_deferred(struct xgpu_vulkan_lt2_frame *frame);
extern void xgpu_vulkan_lt2_lights_air(struct xgpu_vulkan_lt2_frame *frame);
extern int xgpu_vulkan_lt2_lights_air_needed(const struct xgpu_vulkan_lt2_frame *frame);
extern int xgpu_vulkan_lt2_lights_air_use_async(struct xgpu_vulkan_lt2_frame *frame);
extern int xgpu_vulkan_lt2_lights_air_queue_dlss(struct xgpu_vulkan_lt2_frame *frame);
extern void xgpu_vulkan_lt2_lights_air_kick_dlss(struct xgpu_vulkan_lt2_frame *kept_frame);
extern void xgpu_vulkan_lt2_lights_air_cancel_dlss(void);
extern int xgpu_vulkan_lt2_lights_sun_count(void);
extern int xgpu_vulkan_lt2_lights_changing_count(void);

/* Tracks a descriptor set pinned for an in-flight async compute submission. */
struct lt2_async_set_ref
{
	int persistent_index;
	int kept_index;
	int pool_index;
};

_Static_assert(sizeof(struct xgpu_world_ao_pass) == 15 * 16, "the world AO pass as lt2_common.glsl's rows");
_Static_assert(sizeof(struct xgpu_vulkan_lt2_common) == (15 + 6 + LT2_LANES + 4) * 16, "the uniforms as lt2_common.glsl's");

#define LT2_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
	F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateSampler) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdDispatchIndirect) \
	F(vkCmdFillBuffer) F(vkCmdCopyBuffer) F(vkCmdPipelineBarrier) F(vkFreeDescriptorSets) F(vkDestroyPipeline)

/* the descriptor pools in turn: one a frame in flight and more, each reset
once the GPU is done with the submission that last used it */
#define LT2_POOLS 8
#define LT2_POOL_SETS 256
#define LT2_KERNELS_MOST 320
/* the sets kept by their slots (a frame's dispatches find the frame
before's): each made once, reused in place once the GPU is done with it */
#define LT2_CACHE 2048
#define LT2_CACHE_HASH 4096
/* persistent descriptor sets allocated once and updated in place via targeted slot diffs
when idle (not bound in the current submission, not pinned, and GPU completed) */
#define LT2_PERSISTENT_SETS 32
/* lt2_section / lt2_dispatch_any flag: omit preceding barrier to overlap disjoint dispatches */
#define LT2_DISPATCH_NO_BARRIER 1u

static struct
{
	int on, view;
	int made, failed;
	VkDevice device;
	VkPipelineCache cache;
	VkDeviceSize local_vram;
	uint32_t max_storage_buffer_range;
#define X(name) PFN_##name name;
	LT2_FUNCTIONS(X)
#undef X
	VkDescriptorSetLayout layout;
	VkPipelineLayout pipeline_layout;
	VkSampler sampler;
	VkDescriptorPool pools[LT2_POOLS];
	uint64_t pool_used[LT2_POOLS];
	uint8_t pool_pinned[LT2_POOLS];
	int pool;
	int persistent_enabled;
	VkDescriptorPool persistent_pool;
	struct
	{
		VkDescriptorSet set;
		int initialized;
		uint64_t key, used;
		uint8_t pinned;
		VkBuffer ubo_buffer;
		VkAccelerationStructureKHR structure, effects;
		VkDeviceAddress addresses[2];
		VkImageView views[4][LT2_IMAGES];
		VkBuffer buffers[LT2_BUFFERS];
	} persistent[LT2_PERSISTENT_SETS];
	uint64_t cache_epoch;
	struct
	{
		const char *source;
		char source_storage[96];
		VkShaderModule module;
		VkPipeline pipeline;
		/* (the module its pipeline was last made from, and the stamp its
		change to another was given: xgpu_vulkan_lt2_kernels_stamp) */
		VkShaderModule drawn;
		unsigned stamp;
	} kernels[LT2_KERNELS_MOST];
	/* the stamps given so far (xgpu_vulkan_lt2_kernels_stamp) */
	unsigned stamps;
	/* a reload's (xgpu_vulkan_lt_shaders_reloads): the reloads seen, and
	the pipelines it let go of, each destroyed once the GPU is done with
	the submission it was last recorded in */
	unsigned reloads_seen;
	struct
	{
		VkPipeline pipeline;
		uint64_t serial;
	} dropped[LT2_KERNELS_MOST * 2];
	int dropped_count;
	/* the kernels whose words a reload changed, their pipelines made apart
	(lt2_kernels_making) while the ones before draw; taken at a frame's
	start once all are made, never a frame waiting for a compiler */
	struct
	{
		int index;
		VkShaderModule module;
		VkPipeline pipeline;
	} making[LT2_KERNELS_MOST];
	int making_count, making_running, making_done;
	pthread_t making_thread;
	struct timespec making_start;
	/* the stand-ins of an empty slot, and the buffer's */
	struct xgpu_vulkan_image *blank_float, *blank_uint, *blue_noise;
	struct xgpu_vulkan_buffer *blank_buffer;
	struct xgpu_vulkan_image *final, *meta;
	/* the eye's exposure and its meter, kept from frame to frame
	(lt/lt2_final.comp's LT2_BUFFER_EXPOSURE); the frames drawn, its parity */
	struct xgpu_vulkan_buffer *exposure;
	unsigned exposure_frames;
	int said_none, said_drawn, said_full;
	/* the kept sets (lt2_set): each its key, its last submission, and the
	scene's and the effects' structures' addresses it was written with */
	VkDescriptorPool cache_pool;
	int cache_cap, kept_count;
	struct
	{
		uint64_t key, used;
		VkDescriptorSet set;
		VkDeviceAddress addresses[2];
		uint8_t pinned;
	} kept[LT2_CACHE];
	uint16_t kept_hash[LT2_CACHE_HASH];
	/* (kept sets found naming a structure let go of: #1765) */
	unsigned stale_sets;
	/* (BSP transition detection: hold exposure adaptation across seamless BSP switches) */
	uint32_t last_bsp_mesh;
	uint64_t last_lamp_gen;
	int bsp_exposure_hold;
	/* the frame's dispatches in one piece of outside work (lt2_section): its
	commands, the images it named, its submission, narrow hazard tracking, and
	currently bound descriptor sets */
	VkCommandBuffer section;
	int open;
	struct xgpu_vulkan_image *named[LT2_IMAGES];
	int named_count;
	uint64_t section_serial;
	VkPipelineStageFlags pending_src_stages;
	VkAccessFlags pending_src_access;
	VkDescriptorSet bound_set0, bound_set1;
	uint32_t bound_dynamic;
	int bound_valid;
	/* the lighting scale's: the lanes' inputs, guides and materials at the
	lighting's resolution */
	struct xgpu_vulkan_image *low[5];
	/* lane V made and bound the fog grid this frame */
	int volume;
	/* lt2's light as its readers read it this frame (lt/lt2_light_read.glsl:
	xgpu_vulkan_lt2_light_read), valid where light_read_valid */
	struct xgpu_vulkan_lt2_light_read light_read;
	int light_read_valid;
	/* the slots a dispatch wrote whose image is no storage image, said
	once each */
	uint32_t said_unwritable[(LT2_IMAGES + 31) / 32];
	/* a piece of dispatches found left open into a pass, said once
	(lt2_section_close) */
	int said_unended;
	/* the kernel the piece's last dispatch ran (said with it) */
	const char *section_kernel;
	/* HALO_LT2_VIEW=cycle: every view in one run, each held cycle_hold frames
	(so DLSS's history settles), in views[]' order from none; 0 off */
	unsigned cycle_hold;
	unsigned long cycle_frames;
	/* the loading screen's hold for the bake (xgpu_vulkan_lt2_bake.c): this
	window's frame was one of it, its lanes left out and no light drawn
	(xgpu_vulkan_lt2_held); lt2's frames drawn whole (every lane, the light)
	in a row since its last such frame, which the hold waits for before it
	lets go (xgpu_vulkan_lt2_whole_frames: LT2_WHOLE_NONE_HELD while none
	has been held); and its frames drawn whole in all */
	int held;
	uint32_t whole_frames;
	uint64_t drawn_frames;
	/* unified RT weather state (xgpu_stream.h's XGPU_WORLD_AO_MESH_WEATHER) */
	struct xgpu_world_rt_weather weather;
	int weather_active;
	int sky_pvs_culled;
	int upscaler_recent;
	int weather_visor_env;
	struct xgpu_vulkan_image *weather_roof;
	/* dedicated async compute queue overlap state (weather roof & air grid) */
	uint64_t weather_roof_async_serial;
	struct lt2_async_set_ref weather_roof_async_set;
	uint64_t air_async_serial;
	int air_async_has_air;
	struct lt2_async_set_ref air_async_set;
	int async_logged;
	int prev_volume_sun;
	/* NVIDIA Hardware SER (VK_KHR_ray_tracing_pipeline + VK_NV_ray_tracing_invocation_reorder) */
	VkShaderStageFlags push_stages;
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	PFN_vkCreateRayTracingPipelinesKHR vkCreateRayTracingPipelinesKHR;
	PFN_vkGetRayTracingShaderGroupHandlesKHR vkGetRayTracingShaderGroupHandlesKHR;
	PFN_vkCmdTraceRaysIndirectKHR vkCmdTraceRaysIndirectKHR;
	VkPipeline ser_pipeline;
	VkBuffer ser_sbt_buf, ser_indirect_buf;
	VkDeviceMemory ser_sbt_mem, ser_indirect_mem;
	VkDeviceAddress ser_sbt_addr, ser_indirect_addr;
	VkStridedDeviceAddressRegionKHR ser_rgen_sbt, ser_miss_sbt, ser_hit_sbt;
	uint8_t *ser_hit_mapped;
	uint8_t ser_bsp_handle[64], ser_model_handle[64];
	uint32_t ser_handle_size, ser_hit_stride, ser_hit_offset, ser_bsp_mesh;
	int ser_tried, ser_ready;
#endif
} lt2 = {
	.whole_frames = LT2_WHOLE_NONE_HELD,
	.weather_roof_async_set = { -1, -1, -1 },
	.air_async_set = { -1, -1, -1 },
};

static void lt2_cache_forget(void);
static void lt2_section_close(void);

/* the frame lane's per-frame state (frame->internal) */
struct lt2_internal
{
	struct xgpu_vulkan_image *images[LT2_IMAGES];
	struct xgpu_vulkan_buffer *buffers[LT2_BUFFERS];
	struct xgpu_vulkan_range uniforms;
	uint64_t uniforms_serial;
	int uniforms_ok;
	uint64_t cached_key, cached_key_epoch;
	int key_dirty;
	VkAccelerationStructureKHR cached_key_structure, cached_key_effects;
	VkBuffer cached_key_uniforms;
	VkAccelerationStructureKHR cached_structure, cached_effects;
	VkDeviceAddress cached_structure_address, cached_effects_address;
};

/* Private snapshot of frame/common/internal for kicking volumetric air onto vk.async_queue
right before DLSS Ray Reconstruction (zero EXCLUSIVE resources bound). */
static struct xgpu_vulkan_lt2_frame lt2_air_kept;
static struct xgpu_vulkan_lt2_common lt2_air_kept_common;
static struct lt2_internal lt2_air_kept_internal;
static int lt2_air_kept_valid;

int xgpu_vulkan_lt2_settings_fresh(unsigned *seen)
{
	unsigned now = xgpu_vulkan_lt_settings_generation();

	if (*seen == now)
		return 0;
	*seen = now;
	return 1;
}

enum pt_secondary_mode { PT_SECONDARY_OFF, PT_SECONDARY_GUIDED, PT_SECONDARY_CONTROL, PT_SECONDARY_BUDGET };

struct pt_trace_args
{
	uint32_t seed[4];
	int32_t full_corners[4], read[4];
};

struct pt_wf_args
{
	uint32_t seed[4];
	int32_t full_corners[4], read[4];
	uint32_t wf[4]; /* stripe bounds, shared ray capacity, optional probe pixel */
};

static struct
{
	int enabled, reference, rr, bounces, samples, no_materials, replay_views;
	int wavefront, wavefront_logged, sharc_on, sharc_valid, restir_gi_on, restir_gi_explicit, gi_valid,
		restir_spec_on, restir_spec_explicit, spec_valid,
		light_cdf_on, ray_sort_on, rough_spec_fold_on, unified_di_on, fused_resolve_on, fused_di_on,
		checker_di_on, rr_checker_di_on, quad_di_on, clean_guides_on, lamp_grid_valid, lamp_grid_slice;
	uint32_t spec_max_m;
	int lamp_grid_c0_valid, lamp_grid_c0_building, lamp_grid_c0_slice, lamp_grid_c0_slot, lamp_grid_fast;
	int sharc_adapt_frames;
	float lamp_grid_c0_center[3], lamp_grid_c0_build_min[3];
	uint64_t sharc_generation, lamp_grid_generation;
	uint32_t sharc_mesh;
	uint32_t probe_xy;
	struct xgpu_vulkan_buffer *probe[4];
	uint64_t probe_serial[4];
	uint32_t wf_stripe_rows, wf_stripe_pixels, wf_stripe_rays, wf_stripe_hits, wf_ray_order_rays;
	int wf_stripe_explicit;
	uint32_t logged_width, logged_height, logged_full_width, logged_full_height;
	uint32_t number;
	struct xgpu_vulkan_buffer *cube_roughness;
	uint64_t cube_version[XGPU_WORLD_RT_TEXTURES];
	struct xgpu_vulkan_image *rr_guides[4], *rr_distance[2], *rr_depth, *rr_pre_transp;
	struct xgpu_vulkan_image *di_res[2], *di_res_temp, *di_surf[2], *half_surf[2], *wf_mat, *wf_prim_rad, *wf_indirect_half;
	struct xgpu_vulkan_image *gi_res_pos[2];
	struct xgpu_vulkan_image *spec_res_pos[2], *spec_res_rad[2];
	int di_parity, di_valid, di_half_res, di_checker, di_quad;
	uint64_t di_frame, di_generation;
	int32_t di_corners[4];
	float di_camera[4][4];
	uint32_t di_width, di_height;
	int di_scale;
	struct xgpu_vulkan_buffer *wf_counts, *wf_pixel_map, *wf_rays, *wf_ray_order, *wf_hits, *wf_model_meta,
		*wf_results, *sharc, *lamp_grid, *regir, *regir_cell_pvs, *regir_vis[2];
	struct xgpu_vulkan_buffer *vis_rb[4];
	uint64_t vis_rb_serial[4];
	int vis_rb_probed[4];
	int sun_absent_frames, sun_absent_this_frame;
	uint32_t sun_probe_frame;
	float sun_cam_prev[3], sun_fwd_prev[3];
	int regir_on;
	int regir_vis_parity, regir_vis_valid, regir_vis_window_frames;
	int32_t regir_vis_c0[3], regir_vis_c1[3], regir_vis_curr_c0[3], regir_vis_curr_c1[3];
	uint32_t regir_vis_mesh, regir_vis_lamps, regir_vis_curr_mesh, regir_vis_curr_lamps;
	uint64_t regir_vis_gen, regir_vis_curr_gen;
	int regir_pvs_valid;
	uint32_t regir_pvs_gen;
	int32_t regir_pvs_c0[3], regir_pvs_c1[3];
	int sharc_async_pending;
	uint32_t sharc_async_params[4];
	int regir_async_pending, regir_async_in_flight, regir_async_ready;
	int regir_inline_valid, regir_inline_age;
	int32_t regir_inline_c0[3];
	uint32_t regir_inline_mesh, regir_inline_lamps, regir_inline_pvs_gen;
	uint64_t regir_inline_gen;
	uint32_t regir_async_own[16];
	float regir_async_eye[3];
	uint32_t regir_async_mesh, regir_async_lamps, regir_async_pvs_gen;
	uint64_t regir_async_gen;
	struct xgpu_vulkan_buffer *regir_async_vis_buf;
	int regir_async_has_pvs;
	int native_gbuf_on;
	int wf_ran_this_frame, wf_half_resolve_this_frame, wf_checker_this_frame, wf_quad_this_frame,
		wf_interleaved_this_frame;
	uint32_t wf_half_max_rays, wf_checker_seed;
	struct xgpu_vulkan_image *compose_into;
	int compose_clear, composed_in_lt2;
	int feedback_mode, feedback_candidates, feedback_valid, feedback_logged;
	uint64_t feedback_frame, feedback_generation;
	int32_t feedback_corners[4];
	float feedback_camera[4][4];
	uint32_t feedback_width, feedback_height;
	int feedback_scale;
	struct xgpu_vulkan_image *feedback_samples, *feedback_tiles;
	enum pt_secondary_mode secondary_mode;
	int secondary_candidates, secondary_force, native_width;
	uint32_t native_pixels;
	struct xgpu_vulkan_buffer *native_queue;
	struct xgpu_vulkan_buffer *secondary_read, *secondary_write;
} pt;

static struct
{
	uint32_t active;
	uint32_t sample_index;
	uint32_t bounces;
	uint32_t flags;
} photo_mode;

void xgpu_vulkan_lt2_photo_mode(uint32_t active, uint32_t sample_index, uint32_t bounces, uint32_t flags)
{
	if (!active)
	{
		if (photo_mode.active)
			xgpu_vulkan_pt_mean_photo_free();
		memset(&photo_mode, 0, sizeof(photo_mode));
		return;
	}
	photo_mode.active = 1u;
	photo_mode.sample_index = sample_index;
	photo_mode.bounces = bounces < 1u ? 1u : bounces > 8u ? 8u : bounces;
	photo_mode.flags = flags;
}

static int pt_count(const char *name, int fallback, int low, int high)
{
	const char *value = getenv(name);
	char *end;
	long parsed;

	if (!value || !*value)
		return fallback;
	parsed = strtol(value, &end, 10);
	if (*end)
		return fallback;
	return parsed < low ? low : parsed > high ? high : (int)parsed;
}

int xgpu_vulkan_pt_on(void)
{
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *mode = getenv("HALO_PT");
		const char *reference = getenv("HALO_PT_REFERENCE");
		const char *rr = getenv("HALO_PT_RR");
		const char *samples = getenv("HALO_PT_SPP");
		const char *feedback = getenv("HALO_PT_FEEDBACK");
		const char *secondary = getenv("HALO_PT_SECONDARY");
		const char *wavefront = getenv("HALO_PT_WAVEFRONT");
		const char *sharc = getenv("HALO_PT_SHARC");
		const char *restir_gi = getenv("HALO_PT_RESTIR_GI");
		const char *restir_spec = getenv("HALO_PT_RESTIR_SPEC");
		const char *light_cdf = getenv("HALO_LT2_LIGHT_CDF");
		const char *ray_sort = getenv("HALO_PT_RAY_SORT");
		const char *rough_spec_fold = getenv("HALO_PT_ROUGH_SPEC_FOLD");
		const char *unified_di = getenv("HALO_PT_UNIFIED_DI");
		const char *wf_stripe = getenv("HALO_PT_WAVEFRONT_STRIPE");
		const char *probe = getenv("HALO_PT_PROBE");
		unsigned probe_x, probe_y;
		int new_light_cdf;

		pt.enabled = !(mode && !strcmp(mode, "0"));
		pt.logged_width = 0;
		pt.reference = reference && !strcmp(reference, "1");
		pt.rr = pt.enabled && !pt.reference && !(rr && !strcmp(rr, "0"));
		pt.secondary_mode = PT_SECONDARY_OFF;
		pt.secondary_force = 0;
		if (pt.enabled && !pt.reference)
		{
			if (!secondary || !*secondary)
			{
				if (!feedback || !*feedback || !strcmp(feedback, "0"))
					pt.secondary_mode = PT_SECONDARY_GUIDED;
			}
			else if (!strcmp(secondary, "1")) pt.secondary_mode = PT_SECONDARY_GUIDED;
			else if (!strcmp(secondary, "force")) { pt.secondary_mode = PT_SECONDARY_GUIDED; pt.secondary_force = 1; }
			else if (!strcmp(secondary, "control")) pt.secondary_mode = PT_SECONDARY_CONTROL;
			else if (!strcmp(secondary, "budget")) pt.secondary_mode = PT_SECONDARY_BUDGET;
		}
		pt.native_width = pt_count("HALO_PT_NATIVE_GROUP", 0, 0, 16);
		pt.native_width = pt.native_width == 4 ? 2 : pt.native_width == 8 ? 4 : pt.native_width == 16 ? 8 : 0;
		if (!pt.enabled || pt.reference || !pt.native_width || !pt.secondary_mode)
		{
			pt.native_width = 0;
			xgpu_vulkan_lt2_buffer_free(pt.native_queue);
			pt.native_queue = NULL;
			pt.native_pixels = 0;
		}
		pt.secondary_candidates = pt_count("HALO_PT_SECONDARY_CANDIDATES", 4, 1, 8);
		if (pt.secondary_mode != PT_SECONDARY_GUIDED && pt.secondary_mode != PT_SECONDARY_CONTROL)
		{
			xgpu_vulkan_lt2_buffer_free(pt.secondary_read);
			xgpu_vulkan_lt2_buffer_free(pt.secondary_write);
			pt.secondary_read = pt.secondary_write = NULL;
		}
		pt.feedback_mode = !pt.reference && !pt.secondary_mode && feedback ?
			(!strcmp(feedback, "1") ? 2 : !strcmp(feedback, "control")) : 0;
		pt.feedback_candidates = pt_count("HALO_PT_FEEDBACK_CANDIDATES", 8, 1, 8);
		pt.feedback_valid = pt.feedback_logged = 0;
		if (!pt.enabled || !pt.feedback_mode)
		{
			xgpu_vulkan_lt2_image_free(pt.feedback_samples);
			xgpu_vulkan_lt2_image_free(pt.feedback_tiles);
			pt.feedback_samples = pt.feedback_tiles = NULL;
		}
		pt.replay_views = pt_count("HALO_LT2_VIEWS", 0, 0, 1);
		pt.bounces = pt_count("HALO_PT_BOUNCES", 1, 1, 8);
		/* Zero selects the playable per-material path budget. A reference
		always uses a fixed count, one unless the caller supplies it. */
		pt.samples = !pt.reference && (!samples || !strcmp(samples, "auto")) ? 0 :
			pt_count("HALO_PT_SPP", 1, 1, 16);
		pt.wavefront = pt.enabled && !pt.reference && pt.bounces == 1 && !pt.feedback_mode &&
			!pt.native_width && pt.samples <= 3 && !(wavefront && !strcmp(wavefront, "0"));
		pt.sharc_on = pt.wavefront && !(sharc && !strcmp(sharc, "0"));
		/* Under DLSS-RR, ReSTIR GI + Glossy create double temporal accumulation and cost
		 * +0.7-1.4 ms/frame on RTX 4090. Default both OFF when DLSS-RR is active (pure
		 * 1-spp STBN + SHaRC straight into DLSS-RR via lt2_pt_wf_compose_rr.comp), while
		 * keeping them ON for non-RR local denoising and explicit HALO_PT_RESTIR_*=1 overrides. */
		pt.restir_gi_explicit = restir_gi && *restir_gi ? 1 : 0;
		pt.restir_spec_explicit = restir_spec && *restir_spec ? 1 : 0;
		pt.restir_gi_on = pt.wavefront && !(restir_gi && !strcmp(restir_gi, "0"));
		pt.restir_spec_on = pt.wavefront && !(restir_spec && !strcmp(restir_spec, "0"));
		new_light_cdf = !(light_cdf && !strcmp(light_cdf, "0"));
		if (new_light_cdf != pt.light_cdf_on)
		{
			pt.lamp_grid_valid = pt.lamp_grid_slice = 0;
			pt.lamp_grid_c0_valid = pt.lamp_grid_c0_building = pt.lamp_grid_c0_slice = pt.lamp_grid_c0_slot = 0;
			pt.lamp_grid_fast = 0;
			pt.lamp_grid_generation = 0;
		}
		pt.light_cdf_on = new_light_cdf;
		/* Global 128-bin ray sort is opt-in (HALO_PT_RAY_SORT=1): live 4K A/B showed
		keeping the 8x8 tile LDS Compute-SER (spatial origin locality + zero extra passes)
		wins on both c10 (8.48 vs 8.55 ms GPU, +5.6 FPS 1% low) and c40 (8.22 vs 8.25 ms). */
		pt.ray_sort_on = pt.wavefront && ray_sort && !strcmp(ray_sort, "1");
		pt.rough_spec_fold_on = pt.wavefront && !(rough_spec_fold && !strcmp(rough_spec_fold, "0"));
		pt.unified_di_on = pt.wavefront && !(unified_di && !strcmp(unified_di, "0"));
		{
			const char *fused_resolve = getenv("HALO_PT_FUSED_RESOLVE");
			const char *fused_di = getenv("HALO_PT_FUSED_DI");
			const char *checker_di = getenv("HALO_PT_CHECKER_DI");
			const char *rr_checker_di = getenv("HALO_PT_RR_CHECKER_DI");
			const char *quad_di = getenv("HALO_PT_QUAD_DI");
			const char *clean_guides = getenv("HALO_PT_RR_CLEAN_GUIDES");
			pt.fused_resolve_on = pt.wavefront && !(fused_resolve && !strcmp(fused_resolve, "0"));
			/* Keep fused DI opt-in (HALO_PT_FUSED_DI=1): Wave 41 A/B proved split di_unified +
			 * di_shade_unified beats fused DI by 1.34-1.71 ms on RTX 4090 due to Ada VGPR occupancy. */
			pt.fused_di_on = pt.wavefront && pt.unified_di_on && fused_di && !strcmp(fused_di, "1");
			pt.checker_di_on = pt.wavefront && pt.unified_di_on && !pt.fused_di_on &&
				!(checker_di && !strcmp(checker_di, "0"));
			/* DLSS-RR 2x1 checkerboard DI:
			 *   -1 = auto (OFF on discrete RT GPUs so DLSS 4.5 RR receives clean full-res
			 *              per-pixel DI/sun/bounce without 2x1 correlated bars or shadow-edge
			 *              neighbor averaging; ON on integrated GPUs where render budget is tight),
			 *    1 = force on (for A/B comparison), 0 = force off. */
			pt.rr_checker_di_on = (!rr_checker_di || !*rr_checker_di) ? -1 :
				(strcmp(rr_checker_di, "0") != 0 ? 1 : 0);
			/* Wave 65 / Beta 2: 2x2 rotating-quad unified (W/2 x H/2) lighting grid:
			 *   -1 = auto (0.50 spp checker_di on discrete RT GPUs for crisp native quality;
			 *              0.25 spp quad_di on integrated/mobile GPUs when >= 1600x900),
			 *    1 = force on, 0 = off. */
			pt.quad_di_on = (!quad_di || !*quad_di) ? -1 : (strcmp(quad_di, "0") != 0 ? 1 : 0);
			pt.clean_guides_on = !(clean_guides && !strcmp(clean_guides, "0"));
			pt.spec_max_m = (uint32_t)pt_count("HALO_PT_SPEC_MAX_M", 12, 1, 30);
		}
		if (!pt.ray_sort_on)
		{
			xgpu_vulkan_lt2_buffer_free(pt.wf_ray_order);
			pt.wf_ray_order = NULL;
			pt.wf_ray_order_rays = 0;
		}
		pt.probe_xy = 0;
		if (probe && sscanf(probe, "%5u,%5u", &probe_x, &probe_y) == 2 && probe_x < 16384 && probe_y < 16384)
			pt.probe_xy = 0x80000000u | (probe_y << 16) | probe_x;
		pt.regir_on = !getenv("HALO_PT_REGIR") || atoi(getenv("HALO_PT_REGIR")) != 0;
		pt.native_gbuf_on = !getenv("HALO_PT_NATIVE_GBUF") || atoi(getenv("HALO_PT_NATIVE_GBUF")) != 0;
		pt.wf_stripe_explicit = wf_stripe && *wf_stripe ? 1 : 0;
		pt.wf_stripe_rows = (uint32_t)((pt_count("HALO_PT_WAVEFRONT_STRIPE", 360, 64, 2160) + 7) & ~7);
		pt.wavefront_logged = 0;
		pt.di_valid = pt.sharc_valid = pt.gi_valid = pt.spec_valid = 0;
		if (!pt.restir_gi_on)
		{
			int k;

			for (k = 0; k < 2; k++)
			{
				xgpu_vulkan_lt2_image_free(pt.gi_res_pos[k]);
				pt.gi_res_pos[k] = NULL;
			}
		}
		if (!pt.restir_spec_on)
		{
			int k;

			for (k = 0; k < 2; k++)
			{
				xgpu_vulkan_lt2_image_free(pt.spec_res_pos[k]);
				xgpu_vulkan_lt2_image_free(pt.spec_res_rad[k]);
				pt.spec_res_pos[k] = pt.spec_res_rad[k] = NULL;
			}
		}
		if (!pt.wavefront)
		{
			int k;

			for (k = 0; k < 2; k++)
			{
				xgpu_vulkan_lt2_image_free(pt.di_res[k]);
				xgpu_vulkan_lt2_image_free(pt.di_surf[k]);
				xgpu_vulkan_lt2_image_free(pt.half_surf[k]);
				pt.di_res[k] = pt.di_surf[k] = pt.half_surf[k] = NULL;
			}
			xgpu_vulkan_lt2_image_free(pt.di_res_temp);
			xgpu_vulkan_lt2_image_free(pt.wf_indirect_half);
			pt.di_res_temp = pt.wf_indirect_half = NULL;
			for (k = 0; k < 4; ++k)
			{
				xgpu_vulkan_lt2_buffer_free(pt.probe[k]);
				pt.probe[k] = NULL;
				pt.probe_serial[k] = 0;
				xgpu_vulkan_lt2_buffer_free(pt.vis_rb[k]);
				pt.vis_rb[k] = NULL;
				pt.vis_rb_serial[k] = 0;
				pt.vis_rb_probed[k] = 0;
			}
			pt.sun_absent_frames = 0;
			pt.sun_absent_this_frame = 0;
			pt.sun_probe_frame = 0;
			xgpu_vulkan_lt2_buffer_free(pt.wf_counts);
			xgpu_vulkan_lt2_buffer_free(pt.wf_pixel_map);
			xgpu_vulkan_lt2_buffer_free(pt.wf_rays);
			xgpu_vulkan_lt2_buffer_free(pt.wf_ray_order);
			xgpu_vulkan_lt2_buffer_free(pt.wf_hits);
			xgpu_vulkan_lt2_buffer_free(pt.wf_model_meta);
			xgpu_vulkan_lt2_buffer_free(pt.wf_results);
			xgpu_vulkan_lt2_buffer_free(pt.sharc);
			xgpu_vulkan_lt2_buffer_free(pt.lamp_grid);
			xgpu_vulkan_lt2_buffer_free(pt.regir);
			xgpu_vulkan_lt2_buffer_free(pt.regir_cell_pvs);
			xgpu_vulkan_lt2_buffer_free(pt.regir_vis[0]);
			xgpu_vulkan_lt2_buffer_free(pt.regir_vis[1]);
			pt.wf_counts = pt.wf_pixel_map = pt.wf_rays = pt.wf_ray_order = pt.wf_hits = pt.wf_model_meta =
				pt.wf_results = pt.sharc = pt.lamp_grid = pt.regir = pt.regir_cell_pvs = NULL;
			pt.regir_vis[0] = pt.regir_vis[1] = pt.regir_async_vis_buf = NULL;
			pt.regir_vis_parity = pt.regir_vis_valid = pt.regir_vis_window_frames = pt.regir_pvs_valid = 0;
			pt.regir_async_has_pvs = 0;
			pt.regir_async_pvs_gen = pt.regir_pvs_gen = 0;
			pt.wf_stripe_pixels = pt.wf_stripe_rays = pt.wf_stripe_hits = pt.wf_ray_order_rays = 0;
			pt.di_valid = pt.sharc_valid = pt.lamp_grid_valid = pt.lamp_grid_slice = 0;
			pt.lamp_grid_c0_valid = pt.lamp_grid_c0_building = pt.lamp_grid_c0_slice = pt.lamp_grid_c0_slot = 0;
			pt.lamp_grid_fast = pt.sharc_adapt_frames = 0;
			pt.sharc_async_pending = pt.regir_async_pending = 0;
			pt.regir_async_in_flight = pt.regir_async_ready = 0;
			pt.regir_inline_valid = pt.regir_inline_age = 0;
			pt.lamp_grid_c0_center[0] = pt.lamp_grid_c0_center[1] = pt.lamp_grid_c0_center[2] = 0.0f;
			pt.lamp_grid_c0_build_min[0] = pt.lamp_grid_c0_build_min[1] = pt.lamp_grid_c0_build_min[2] = 0.0f;
			pt.lamp_grid_generation = 0;
		}
		if (pt.enabled && !pt.samples)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing enabled, automatic 1/2/3 samples, %d bounce(s), playable%s",
				pt.bounces, pt.wavefront ? " (wavefront + ReSTIR DI)" : "");
		else if (pt.enabled)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing enabled, %d sample(s), %d bounce(s), %s%s",
				pt.samples, pt.bounces, pt.reference ? "raw reference" : "playable",
				pt.wavefront ? " (wavefront + ReSTIR DI)" : "");
	}
	return pt.enabled && xgpu_vulkan_lt_mode() != 0;
}

int xgpu_vulkan_pt_sources_only(void)
{
	return xgpu_vulkan_pt_on() && !pt.replay_views;
}

int xgpu_vulkan_pt_wavefront(void)
{
	return xgpu_vulkan_pt_on() && pt.wavefront;
}

int xgpu_vulkan_lt2_pt_native_gbuffer_wanted(void)
{
	return xgpu_vulkan_pt_wavefront() && pt.native_gbuf_on && !photo_mode.active && !pt.reference &&
		pt.bounces == 1 && !pt.feedback_mode && !pt.native_width && pt.samples <= 3 &&
		pt.unified_di_on;
}

int xgpu_vulkan_lt2_pt_native_gbuffer(void)
{
	return xgpu_vulkan_lt2_pt_native_gbuffer_wanted() && xgpu_vulkan_lt2_bake_lattice() != 0;
}

uint32_t xgpu_vulkan_lt2_pt_native_flags(void)
{
	uint32_t flags = 0u;

	if (!pt.reference)
		flags |= 1u; /* playable */
	if (pt.rough_spec_fold_on)
		flags |= 2u; /* rough_spec_fold */
	return flags;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_lamp_grid(void)
{
	struct xgpu_vulkan_buffer *bvh = xgpu_vulkan_lt2_bake_lamp_bvh();

	if (bvh)
		return bvh;
	return (pt.lamp_grid && (pt.lamp_grid_valid || pt.lamp_grid_c0_valid) &&
		pt.lamp_grid_generation == xgpu_vulkan_lt2_bake_grid_generation()) ? pt.lamp_grid : NULL;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_regir(void)
{
	return (pt.regir_on && pt.regir) ? pt.regir : NULL;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_wf_counts(void)
{
	return (pt.wf_ran_this_frame && pt.wf_counts) ? pt.wf_counts : NULL;
}

int xgpu_vulkan_lt2_pt_wf_scratch(struct xgpu_vulkan_buffer **counts,
	struct xgpu_vulkan_buffer **rays, struct xgpu_vulkan_buffer **hits, uint32_t *max_rays)
{
	if (!pt.wf_ran_this_frame || !pt.wf_counts || !pt.wf_rays || !pt.wf_hits || !pt.wf_stripe_rays)
		return 0;
	if (counts)
		*counts = pt.wf_counts;
	if (rays)
		*rays = pt.wf_rays;
	if (hits)
		*hits = pt.wf_hits;
	if (max_rays)
		*max_rays = pt.wf_stripe_rays;
	return 1;
}

void xgpu_vulkan_lt2_compose_target(struct xgpu_vulkan_image *into, int clear)
{
	pt.compose_into = into;
	pt.compose_clear = clear != 0;
}

int xgpu_vulkan_lt2_composed_inline(void)
{
	return pt.composed_in_lt2;
}

static struct xgpu_vulkan_image *pt_decal_light;

void xgpu_vulkan_lt2_set_decal_light(struct xgpu_vulkan_image *decal_light)
{
	pt_decal_light = decal_light;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_decal_light(void)
{
	return pt_decal_light;
}

int xgpu_vulkan_lt2_on(void)
{
	static unsigned seen;

	int on = xgpu_vulkan_lt_mode() != 0;

	/* (the ray-traced lighting is lt2: on while the game sends its light
	lists, xgpu_vulkan_lt_mode; the view read again each time the settings
	change, and said with the lighting's turning on) */
	if (xgpu_vulkan_lt2_settings_fresh(&seen) || on != lt2.on)
	{
		const char *view = getenv("HALO_LT2_VIEW");
		static const char *const views[] = { "none", "vis", "still", "direct", "movers", "reflect", "lights", "volume",
			"upsample", "pose" };
		int k;

		lt2.on = on;
		lt2.view = 0;
		lt2.cycle_hold = 0;
		for (k = 0; view && k < (int)(sizeof(views) / sizeof(views[0])); k++)
			if (!strcmp(view, views[k]))
				lt2.view = k;
		/* (cycle[:<frames held>]: the checkpoints' pictures of every view from one run) */
		if (view && !strncmp(view, "cycle", 5))
			lt2.cycle_hold = view[5] == ':' && atoi(view + 6) > 0 ? (unsigned)atoi(view + 6) : 32u;
		if (lt2.on)
			host_logf(HOST_LOG_INFO, "vulkan: the ray-traced lighting (lt2)%s%s%s", lt2.view ? ", view " : "",
				lt2.view ? views[lt2.view] : "", lt2.cycle_hold ? ", every view in turn" : "");
	}
	return lt2.on;
}

int xgpu_vulkan_lt2_view(void)
{
	(void)xgpu_vulkan_lt2_on();
	if (lt2.cycle_hold)
		return (int)((lt2.cycle_frames / lt2.cycle_hold) % (LT2_VIEW_VOLUME + 1));
	return lt2.view;
}

void xgpu_vulkan_lt2_weather_set(const struct xgpu_world_rt_weather *weather)
{
	if (!weather)
	{
		memset(&lt2.weather, 0, sizeof(lt2.weather));
		lt2.weather_active = 0;
		lt2.sky_pvs_culled = 0;
		return;
	}
	lt2.sky_pvs_culled = ((weather->flags & XGPU_WORLD_RT_WEATHER_FLAG_SKY_VALID) != 0u) &&
		((weather->flags & XGPU_WORLD_RT_WEATHER_FLAG_SKY_VISIBLE) == 0u);
	if (weather->kind == XGPU_WORLD_RT_WEATHER_NONE)
	{
		memset(&lt2.weather, 0, sizeof(lt2.weather));
		lt2.weather.flags = weather->flags;
		lt2.weather_active = 0;
		return;
	}
	lt2.weather = *weather;
	lt2.weather_active = 1;
}

int xgpu_vulkan_lt2_weather_kind(void)
{
	return (lt2.weather_active && !lt2.sky_pvs_culled) ? (int)lt2.weather.kind : 0;
}

int xgpu_vulkan_lt2_sky_pvs_culled(void)
{
	return lt2.sky_pvs_culled;
}

int xgpu_vulkan_lt2_sun_absent(void)
{
	return pt.sun_absent_this_frame;
}

/* ---------- the layout, made once */

static int lt2_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkDescriptorSetLayoutBinding bindings[9];
	VkDescriptorSetLayoutCreateInfo layout_info;
	VkDescriptorSetLayout layouts[2];
	VkPipelineLayoutCreateInfo pipeline_info;
	VkPushConstantRange push;
	VkSamplerCreateInfo sampler_info;
	struct xgpu_vulkan_image_description description;
	int k;

	if (lt2.made || lt2.failed)
		return lt2.made;
	lt2.failed = 1;
	xgpu_vulkan_lt2_device(&device);
	lt2.device = device.device;
	lt2.cache = device.cache;
	lt2.local_vram = 0;
	lt2.max_storage_buffer_range = device.max_storage_buffer_range;
	for (k = 0; k < (int)device.memory.memoryHeapCount; k++)
	{
		if (device.memory.memoryHeaps[k].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			lt2.local_vram += device.memory.memoryHeaps[k].size;
	}
#define X(name) lt2.name = (PFN_##name)device.get_device_proc_addr(device.device, #name); if (!lt2.name) return 0;
	LT2_FUNCTIONS(X)
#undef X
	lt2.push_stages = VK_SHADER_STAGE_COMPUTE_BIT;
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		if (caps.ray_tracing_ser)
		{
			lt2.vkCreateRayTracingPipelinesKHR = (PFN_vkCreateRayTracingPipelinesKHR)
				device.get_device_proc_addr(device.device, "vkCreateRayTracingPipelinesKHR");
			lt2.vkGetRayTracingShaderGroupHandlesKHR = (PFN_vkGetRayTracingShaderGroupHandlesKHR)
				device.get_device_proc_addr(device.device, "vkGetRayTracingShaderGroupHandlesKHR");
			lt2.vkCmdTraceRaysIndirectKHR = (PFN_vkCmdTraceRaysIndirectKHR)
				device.get_device_proc_addr(device.device, "vkCmdTraceRaysIndirectKHR");
			if (lt2.vkCreateRayTracingPipelinesKHR && lt2.vkGetRayTracingShaderGroupHandlesKHR &&
				lt2.vkCmdTraceRaysIndirectKHR)
				lt2.push_stages |= VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
					VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR;
		}
	}
#endif
	if (!xgpu_vulkan_rt_hit_layout())
		return 0;
	memset(bindings, 0, sizeof(bindings));
	for (k = 0; k < 9; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = lt2.push_stages;
	}
	/* (the uniforms at a dynamic offset: a set kept for its slots serves
	every frame's uniforms) */
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[2].descriptorCount = LT2_IMAGES;
	bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[3].descriptorCount = LT2_IMAGES;
	bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[4].descriptorCount = LT2_IMAGES;
	bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[5].descriptorCount = LT2_IMAGES;
	bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[6].descriptorCount = LT2_BUFFERS;
	bindings[7].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout_info.bindingCount = 9;
	layout_info.pBindings = bindings;
	if (lt2.vkCreateDescriptorSetLayout(lt2.device, &layout_info, NULL, &lt2.layout) != VK_SUCCESS)
		return 0;
	layouts[0] = lt2.layout;
	layouts[1] = xgpu_vulkan_rt_hit_layout();
	memset(&push, 0, sizeof(push));
	push.stageFlags = lt2.push_stages;
	push.size = LT2_OWN_BYTES;
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_info.setLayoutCount = 2;
	pipeline_info.pSetLayouts = layouts;
	pipeline_info.pushConstantRangeCount = 1;
	pipeline_info.pPushConstantRanges = &push;
	if (lt2.vkCreatePipelineLayout(lt2.device, &pipeline_info, NULL, &lt2.pipeline_layout) != VK_SUCCESS)
		return 0;
	memset(&sampler_info, 0, sizeof(sampler_info));
	sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
		VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.maxLod = 16.0f;
	if (lt2.vkCreateSampler(lt2.device, &sampler_info, NULL, &lt2.sampler) != VK_SUCCESS)
		return 0;
	for (k = 0; k < LT2_POOLS; k++)
	{
		VkDescriptorPoolSize sizes[5];
		VkDescriptorPoolCreateInfo pool_info;

		sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		sizes[0].descriptorCount = LT2_POOL_SETS;
		sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		sizes[1].descriptorCount = LT2_POOL_SETS * 2;
		sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		sizes[2].descriptorCount = LT2_POOL_SETS * LT2_IMAGES * 2;
		sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		sizes[3].descriptorCount = LT2_POOL_SETS * LT2_IMAGES * 2;
		sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		sizes[4].descriptorCount = LT2_POOL_SETS * LT2_BUFFERS;
		memset(&pool_info, 0, sizeof(pool_info));
		pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		pool_info.maxSets = LT2_POOL_SETS;
		pool_info.poolSizeCount = 5;
		pool_info.pPoolSizes = sizes;
		/* (the sampler's) */
		{
			VkDescriptorPoolSize all[6];

			memcpy(all, sizes, sizeof(sizes));
			all[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
			all[5].descriptorCount = LT2_POOL_SETS;
			pool_info.poolSizeCount = 6;
			pool_info.pPoolSizes = all;
			if (lt2.vkCreateDescriptorPool(lt2.device, &pool_info, NULL, &lt2.pools[k]) != VK_SUCCESS)
				return 0;
		}
	}
	/* (the kept sets' pool: sized to LT2_CACHE, falling back to 512 on small devices) */
	{
		int cap;

		lt2.cache_cap = 0;
		for (cap = LT2_CACHE; cap >= 512 && !lt2.cache_cap; cap = (cap == 512) ? 0 : 512)
		{
			VkDescriptorPoolSize sizes[6];
			VkDescriptorPoolCreateInfo pool_info;

			sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
			sizes[0].descriptorCount = (uint32_t)cap;
			sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			sizes[1].descriptorCount = (uint32_t)cap * 2u;
			sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
			sizes[2].descriptorCount = (uint32_t)cap * LT2_IMAGES * 2u;
			sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			sizes[3].descriptorCount = (uint32_t)cap * LT2_IMAGES * 2u;
			sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			sizes[4].descriptorCount = (uint32_t)cap * LT2_BUFFERS;
			sizes[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
			sizes[5].descriptorCount = (uint32_t)cap;
			memset(&pool_info, 0, sizeof(pool_info));
			pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
			pool_info.maxSets = (uint32_t)cap;
			pool_info.poolSizeCount = 6;
			pool_info.pPoolSizes = sizes;
			if (lt2.vkCreateDescriptorPool(lt2.device, &pool_info, NULL, &lt2.cache_pool) == VK_SUCCESS)
				lt2.cache_cap = cap;
		}
		if (!lt2.cache_cap)
			return 0;
	}
	/* (persistent descriptor sets updated in place via targeted slot diffs when idle;
	avoids full 381-descriptor rewrites and transient pool churn across all GPUs) */
	{
		const char *persist_env = getenv("HALO_LT2_PERSISTENT_DESC");

		lt2.persistent_enabled = 0;
		if (!(persist_env && !strcmp(persist_env, "0")))
		{
			VkDescriptorPoolSize sizes[6];
			VkDescriptorPoolCreateInfo pool_info;

			sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
			sizes[0].descriptorCount = LT2_PERSISTENT_SETS;
			sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			sizes[1].descriptorCount = LT2_PERSISTENT_SETS * 2u;
			sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
			sizes[2].descriptorCount = LT2_PERSISTENT_SETS * LT2_IMAGES * 2u;
			sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			sizes[3].descriptorCount = LT2_PERSISTENT_SETS * LT2_IMAGES * 2u;
			sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			sizes[4].descriptorCount = LT2_PERSISTENT_SETS * LT2_BUFFERS;
			sizes[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
			sizes[5].descriptorCount = LT2_PERSISTENT_SETS;
			memset(&pool_info, 0, sizeof(pool_info));
			pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			pool_info.maxSets = LT2_PERSISTENT_SETS;
			pool_info.poolSizeCount = 6;
			pool_info.pPoolSizes = sizes;
			if (lt2.vkCreateDescriptorPool(lt2.device, &pool_info, NULL, &lt2.persistent_pool) == VK_SUCCESS)
			{
				VkDescriptorSetLayout set_layouts[LT2_PERSISTENT_SETS];
				VkDescriptorSet sets[LT2_PERSISTENT_SETS];
				VkDescriptorSetAllocateInfo alloc;

				for (k = 0; k < LT2_PERSISTENT_SETS; k++)
					set_layouts[k] = lt2.layout;
				memset(&alloc, 0, sizeof(alloc));
				alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
				alloc.descriptorPool = lt2.persistent_pool;
				alloc.descriptorSetCount = LT2_PERSISTENT_SETS;
				alloc.pSetLayouts = set_layouts;
				if (lt2.vkAllocateDescriptorSets(lt2.device, &alloc, sets) == VK_SUCCESS)
				{
					for (k = 0; k < LT2_PERSISTENT_SETS; k++)
					{
						memset(&lt2.persistent[k], 0, sizeof(lt2.persistent[k]));
						lt2.persistent[k].set = sets[k];
					}
					lt2.persistent_enabled = 1;
				}
			}
		}
	}
	/* (the stand-ins: 1x1, zeros, sampled and storage) */
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = description.height = 1;
	description.depth_or_layers = description.levels = 1;
	description.format = XGPU_VULKAN_FORMAT_RGBA16F;
	xgpu_vulkan_image_async_hint(1);
	lt2.blank_float = xgpu_vulkan_image_create(&description);
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	lt2.blank_uint = xgpu_vulkan_image_create(&description);
	xgpu_vulkan_image_async_hint(0);
	xgpu_vulkan_buffer_async_hint(1);
	lt2.blank_buffer = xgpu_vulkan_buffer_create_device(256);
	xgpu_vulkan_buffer_async_hint(0);
	/* 64x128 RGBA8 Ulichney Void-and-Cluster spatial blue noise (8 independent channels) */
	description.width = 64;
	description.height = 128;
	description.format = XGPU_VULKAN_FORMAT_RGBA8;
	lt2.blue_noise = xgpu_vulkan_image_create(&description);
	if (!lt2.blank_float || !lt2.blank_uint || !lt2.blank_buffer || !lt2.blue_noise)
		return 0;
	xgpu_vulkan_image_upload(lt2.blue_noise, 0, 0, 0, 0, 0, 64, 128, 1, lt2_blue_noise_rgba8, 64 * 4, 64 * 128 * 4);
	lt2.failed = 0;
	lt2.made = 1;
	return 1;
}

/* whether an image's texels are unsigned integers (the uint arrays') */
static int lt2_uint(const struct xgpu_vulkan_image *image)
{
	VkFormat format = xgpu_vulkan_image_format(image);

	return format == VK_FORMAT_R32G32B32A32_UINT || format == VK_FORMAT_R32G32_UINT || format == VK_FORMAT_R32_UINT ||
		format == VK_FORMAT_R16G16B16A16_UINT || format == VK_FORMAT_R8G8B8A8_UINT || format == VK_FORMAT_R8_UINT;
}

/* ---------- kernels */

/* kernel k's pipeline made from module: a stamp given where it was made
from another before (a reload's words drawn from now) */
static void lt2_kernel_drawn(int k, VkShaderModule module)
{
	if (lt2.kernels[k].drawn && lt2.kernels[k].drawn != module)
		lt2.kernels[k].stamp = ++lt2.stamps;
	lt2.kernels[k].drawn = module;
	if (xgpu_vulkan_pipeline_stats_on())
		xgpu_vulkan_pipeline_stats_log(lt2.kernels[k].pipeline, lt2.kernels[k].source);
}

unsigned xgpu_vulkan_lt2_kernels_stamp(const char *const *sources, int count)
{
	unsigned most = 0;
	int k, s;

	for (s = 0; s < count; s++)
		for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
			if (!strcmp(lt2.kernels[k].source, sources[s]) && lt2.kernels[k].stamp > most)
				most = lt2.kernels[k].stamp;
	return most;
}

/* a map's preparation's kernels being made on threads of their own
(xgpu_vulkan_lt2_kernel_prepare, below) */
#define LT2_PREPARE_THREADS_MOST 8
static struct
{
	int batching;
	int kernels[LT2_KERNELS_MOST];
	int count;
	int next, done, stop;
	/* (threads started and not yet joined; 1 while they make the batch) */
	int running;
	pthread_t threads[LT2_PREPARE_THREADS_MOST];
	VkPipelineCache worker_caches[LT2_PREPARE_THREADS_MOST];
	unsigned char worker_dirty[LT2_PREPARE_THREADS_MOST];
	int started;
	struct timespec began;
	int said_classic;
} lt2_prepare_batch;
/* (by kernel: in the batch the threads are making) */
static unsigned char lt2_prepare_queued[LT2_KERNELS_MOST];

/* Parse optional "@<hex>" specialization suffix on a kernel key (e.g. "lt2_pt_wf_di_unified.comp@2")
 * so multiple specialized VkPipelines share one compiled SPIR-V VkShaderModule with dead branches
 * eliminated at driver compile time. */
static int lt2_kernel_parse_spec(const char *key, char *base, size_t base_cap, uint32_t *spec_flags)
{
	const char *at = key ? strchr(key, '@') : NULL;
	size_t len;

	if (spec_flags)
		*spec_flags = 0u;
	if (!at)
	{
		if (base && base_cap)
			snprintf(base, base_cap, "%s", key ? key : "");
		return 0;
	}
	len = (size_t)(at - key);
	if (base && base_cap)
	{
		if (len >= base_cap)
			len = base_cap - 1u;
		memcpy(base, key, len);
		base[len] = '\0';
	}
	if (spec_flags)
		*spec_flags = (uint32_t)strtoul(at + 1, NULL, 16);
	return 1;
}

/* On AMD RDNA (Vulkan 1.3 subgroupSizeControl), request Wave32 on divergent ray-query
 * and BVH-traversal compute shaders to halve ray-tail divergence stalls and improve VGPR
 * occupancy in LPDDR5X (can be disabled via HALO_VK_WAVE32=0 for A/B testing). */
static void lt2_stage_wave32_setup(const char *base_name, VkPipelineShaderStageCreateInfo *stage,
	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *sg_info)
{
	if (!xgpu_vulkan_prefer_wave32() || !base_name || !stage || !sg_info)
		return;
	if (pt_kernel_wants_wave32(base_name))
	{
		memset(sg_info, 0, sizeof(*sg_info));
		sg_info->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
		sg_info->requiredSubgroupSize = 32u;
		sg_info->pNext = (void *)stage->pNext;
		stage->pNext = sg_info;
	}
}

static int lt2_kernel_index(const char *kernel, int make)
{
	int k;

	for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
		if (!strcmp(lt2.kernels[k].source, kernel))
			break;
	if (k == LT2_KERNELS_MOST)
		return -1;
	if (!lt2.kernels[k].source)
	{
		if (!make)
			return -1;
		snprintf(lt2.kernels[k].source_storage, sizeof(lt2.kernels[k].source_storage), "%s", kernel);
		lt2.kernels[k].source = lt2.kernels[k].source_storage;
	}
	/* (one the preparation's threads are making: none until they are done,
	never made again here meanwhile: lt2_prepare_batch) */
	if (lt2_prepare_queued[k] && __atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return -1;
	if (!lt2.kernels[k].pipeline && make && lt2_make())
	{
		VkComputePipelineCreateInfo info;
		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
		VkSpecializationMapEntry spec_entry;
		VkSpecializationInfo spec_info;
		char base_name[128];
		uint32_t spec_flags = 0u;
		int has_spec = lt2_kernel_parse_spec(kernel, base_name, sizeof(base_name), &spec_flags);

		lt2.kernels[k].module = xgpu_vulkan_lt2_kernel(base_name);
		if (!lt2.kernels[k].module)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: no kernel %s", kernel);
			return -1;
		}
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		if (xgpu_vulkan_pipeline_stats_on())
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2.kernels[k].module;
		info.stage.pName = "main";
		lt2_stage_wave32_setup(base_name, &info.stage, &sg_info);
		if (has_spec)
		{
			memset(&spec_entry, 0, sizeof(spec_entry));
			memset(&spec_info, 0, sizeof(spec_info));
			spec_entry.constantID = 0u;
			spec_entry.offset = 0u;
			spec_entry.size = sizeof(spec_flags);
			spec_info.mapEntryCount = 1u;
			spec_info.pMapEntries = &spec_entry;
			spec_info.dataSize = sizeof(spec_flags);
			spec_info.pData = &spec_flags;
			info.stage.pSpecializationInfo = &spec_info;
		}
		info.layout = lt2.pipeline_layout;
		if (lt2.vkCreateComputePipelines(lt2.device, xgpu_vulkan_pipeline_stats_on() ? VK_NULL_HANDLE : lt2.cache,
			1, &info, NULL, &lt2.kernels[k].pipeline) != VK_SUCCESS)
		{
			/* (a reload's file whose pipeline cannot be made: the build's
			own kernel kept) */
			VkShaderModule built_in = xgpu_vulkan_lt2_kernel_built_in(base_name);

			lt2.kernels[k].pipeline = VK_NULL_HANDLE;
			info.stage.module = built_in;
			if (built_in && built_in != lt2.kernels[k].module &&
				lt2.vkCreateComputePipelines(lt2.device, xgpu_vulkan_pipeline_stats_on() ? VK_NULL_HANDLE : lt2.cache,
					1, &info, NULL, &lt2.kernels[k].pipeline) == VK_SUCCESS)
			{
				host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: the reload's pipeline not made: built in", kernel);
				lt2.kernels[k].module = built_in;
				lt2_kernel_drawn(k, built_in);
				return k;
			}
			host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: its pipeline not made", kernel);
			lt2.kernels[k].pipeline = VK_NULL_HANDLE;
			return -1;
		}
		lt2_kernel_drawn(k, lt2.kernels[k].module);
	}
	return lt2.kernels[k].pipeline ? k : -1;
}

/* the thread of a reload's pipelines (lt2.making): each made from its new
module; a pipeline cache is safe to share across threads (the render thread's
are made in it meanwhile) */
static void *lt2_kernels_making(void *unused)
{
	int k;

	(void)unused;
	for (k = 0; k < lt2.making_count; k++)
	{
		VkComputePipelineCreateInfo info;
		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
		VkSpecializationMapEntry spec_entry;
		VkSpecializationInfo spec_info;
		char base_name[128];
		uint32_t spec_flags = 0u;
		int idx = lt2.making[k].index;
		int has_spec = lt2_kernel_parse_spec(lt2.kernels[idx].source, base_name, sizeof(base_name), &spec_flags);

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		if (xgpu_vulkan_pipeline_stats_on())
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2.making[k].module;
		info.stage.pName = "main";
		lt2_stage_wave32_setup(base_name, &info.stage, &sg_info);
		if (has_spec)
		{
			memset(&spec_entry, 0, sizeof(spec_entry));
			memset(&spec_info, 0, sizeof(spec_info));
			spec_entry.constantID = 0u;
			spec_entry.offset = 0u;
			spec_entry.size = sizeof(spec_flags);
			spec_info.mapEntryCount = 1u;
			spec_info.pMapEntries = &spec_entry;
			spec_info.dataSize = sizeof(spec_flags);
			spec_info.pData = &spec_flags;
			info.stage.pSpecializationInfo = &spec_info;
		}
		info.layout = lt2.pipeline_layout;
		if (lt2.vkCreateComputePipelines(lt2.device, xgpu_vulkan_pipeline_stats_on() ? VK_NULL_HANDLE : lt2.cache,
			1, &info, NULL, &lt2.making[k].pipeline) != VK_SUCCESS)
			lt2.making[k].pipeline = VK_NULL_HANDLE;
	}
	__atomic_store_n(&lt2.making_done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* a reload's pipelines made (lt2.making) taken in the ones before's place,
those let go of; one line says how many and how long they took apart */
static void lt2_kernels_taken(void)
{
	struct timespec now;
	int k, made = 0;

	lt2.making_running = 0;
	for (k = 0; k < lt2.making_count; k++)
	{
		int index = lt2.making[k].index;

		if (!lt2.making[k].pipeline)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: the reload's pipeline not made: the one before kept",
				lt2.kernels[index].source);
			continue;
		}
		if (lt2.kernels[index].pipeline && lt2.dropped_count < (int)(sizeof(lt2.dropped) / sizeof(lt2.dropped[0])))
		{
			lt2.dropped[lt2.dropped_count].pipeline = lt2.kernels[index].pipeline;
			lt2.dropped[lt2.dropped_count].serial = xgpu_vulkan_serial();
			lt2.dropped_count++;
		}
		lt2.kernels[index].pipeline = lt2.making[k].pipeline;
		lt2.kernels[index].module = lt2.making[k].module;
		lt2_kernel_drawn(index, lt2.making[k].module);
		made++;
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: the reload's kernels drawn from this frame: %d of %d changed made "
		"(%.0f ms apart, the ones before drawn meanwhile)", made, lt2.making_count,
		(double)(now.tv_sec - lt2.making_start.tv_sec) * 1000.0 +
		(double)(now.tv_nsec - lt2.making_start.tv_nsec) / 1.0e6);
	lt2.making_count = 0;
}

/* a reload's (xgpu_vulkan_lt_shaders_reloads, debug.agent_link's "reload"):
the kernels whose words changed made again from the reload's files apart, on
a thread (lt2_kernels_making), the ones before drawn until all are made; one
not yet made at all is made from the files at its first dispatch; and the
pipelines let go of destroyed once the GPU is done with them */
static void lt2_kernels_reload(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	int k, kept = 0;

	for (k = 0; k < lt2.dropped_count; k++)
	{
		if (lt2.dropped[k].serial <= completed && lt2.vkDestroyPipeline)
			lt2.vkDestroyPipeline(lt2.device, lt2.dropped[k].pipeline, NULL);
		else
			lt2.dropped[kept++] = lt2.dropped[k];
	}
	lt2.dropped_count = kept;
	if (lt2.making_running)
	{
		if (!__atomic_load_n(&lt2.making_done, __ATOMIC_ACQUIRE))
			return;
		pthread_join(lt2.making_thread, NULL);
		lt2_kernels_taken();
	}
	/* (a reload while one is being made: taken once that one is) */
	if (lt2.reloads_seen == reloads)
		return;
	/* (and while a map's preparation's kernels are made on their threads
	(lt2_prepare_batch): taken once they are, so a thread never makes a
	pipeline from a module this reload let go of, nor one left with no module
	named (its stamp then given from none, the reload's kernel never made) */
	if (__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return;
	lt2.reloads_seen = reloads;
	lt2.making_count = 0;
	for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
	{
		VkShaderModule module;

		if (!lt2.kernels[k].pipeline)
		{
			/* (none made yet: made from the reload's at its first dispatch) */
			lt2.kernels[k].module = VK_NULL_HANDLE;
			continue;
		}
		/* (one whose words are the same kept: a module is the same for the
		same words, xgpu_vulkan_shader) */
		{
			char base_name[128];

			(void)lt2_kernel_parse_spec(lt2.kernels[k].source, base_name, sizeof(base_name), NULL);
			module = xgpu_vulkan_lt2_kernel(base_name);
		}
		if (!module || module == lt2.kernels[k].module)
			continue;
		lt2.making[lt2.making_count].index = k;
		lt2.making[lt2.making_count].module = module;
		lt2.making[lt2.making_count].pipeline = VK_NULL_HANDLE;
		lt2.making_count++;
	}
	if (!lt2.making_count)
		return;
	clock_gettime(CLOCK_MONOTONIC, &lt2.making_start);
	lt2.making_done = 0;
	if (pthread_create(&lt2.making_thread, NULL, lt2_kernels_making, NULL) == 0)
	{
		lt2.making_running = 1;
		return;
	}
	/* (no thread: made here, this frame) */
	(void)lt2_kernels_making(NULL);
	lt2_kernels_taken();
}

/* A map's preparation's kernels (xgpu_vulkan_lt2_prepare), made on threads
of their own, which no load waits for. Each kernel's pipeline was made where
it was asked for, one after another on the stream's thread, with nothing
drawn meanwhile: lt2's kernels are large (ray queries, the bake's and the
reflections' walks), and where the driver compiles them slowly and the caches
hold none of them (a first start, or the first after an update changed them:
RADV on a Steam Deck), the menu waited on them in turn, the loading screen
stopped. Now the kernels' modules are made on the stream's thread (lt_named
is not shared) and their pipelines on one fewer threads than the processors
(LT2_PREPARE_THREADS_MOST at most), and the map plays meanwhile: lt2 draws
nothing until all are made (xgpu_vulkan_lt2_draw returns 0: the game's own
lighting, as with lt2 off), then draws as before. A pipeline cache is shared
across threads (Vulkan synchronizes one not made externally synchronized); a
kernel whose pipeline a thread could not make is made again in turn as before
(its built-in one, or its warning). A preparation while the threads still
make the one before's waits for them first, drawing the loading screen
(xgpu_vulkan_preparation_serve); the backend's shutdown stops them between
kernels (xgpu_vulkan_lt2_kernels_stop) before the cache is saved. */
static void *lt2_prepare_worker(void *argument)
{
	int slot = (int)(intptr_t)argument;
	VkPipelineCache worker_cache = slot >= 0 && slot < LT2_PREPARE_THREADS_MOST ?
		lt2_prepare_batch.worker_caches[slot] : VK_NULL_HANDLE;
	int capture_stats = xgpu_vulkan_pipeline_stats_on();
	int probe_shared = !capture_stats && worker_cache != VK_NULL_HANDLE && xgpu_vulkan_pipeline_cache_probe_ok();

	for (;;)
	{
		int index;
		VkComputePipelineCreateInfo info;
		VkPipeline pipeline = VK_NULL_HANDLE;
		VkPipelineCache compile_cache;
		int k;

		if (__atomic_load_n(&lt2_prepare_batch.stop, __ATOMIC_ACQUIRE))
			break;
		index = __atomic_fetch_add(&lt2_prepare_batch.next, 1, __ATOMIC_ACQ_REL);
		if (index >= lt2_prepare_batch.count)
			break;
		k = lt2_prepare_batch.kernels[index];
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		if (capture_stats)
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2.kernels[k].module;
		info.stage.pName = "main";
		{
			VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
			VkSpecializationMapEntry spec_entry;
			VkSpecializationInfo spec_info;
			char base_name[128];
			uint32_t spec_flags = 0u;
			int has_spec = lt2_kernel_parse_spec(lt2.kernels[k].source, base_name, sizeof(base_name), &spec_flags);

			lt2_stage_wave32_setup(base_name, &info.stage, &sg_info);

			if (has_spec)
			{
				memset(&spec_entry, 0, sizeof(spec_entry));
				memset(&spec_info, 0, sizeof(spec_info));
				spec_entry.constantID = 0u;
				spec_entry.offset = 0u;
				spec_entry.size = sizeof(spec_flags);
				spec_info.mapEntryCount = 1u;
				spec_info.pMapEntries = &spec_entry;
				spec_info.dataSize = sizeof(spec_flags);
				spec_info.pData = &spec_flags;
				info.stage.pSpecializationInfo = &spec_info;
			}
			info.layout = lt2.pipeline_layout;
			if (probe_shared && lt2.cache)
			{
				VkComputePipelineCreateInfo probe = info;

				probe.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
				if (lt2.vkCreateComputePipelines(lt2.device, lt2.cache, 1, &probe, NULL, &pipeline) != VK_SUCCESS)
					pipeline = VK_NULL_HANDLE;
			}
			if (pipeline == VK_NULL_HANDLE)
			{
				compile_cache = capture_stats ? VK_NULL_HANDLE : (worker_cache ? worker_cache : lt2.cache);
				if (lt2.vkCreateComputePipelines(lt2.device, compile_cache, 1, &info, NULL, &pipeline) != VK_SUCCESS)
					pipeline = VK_NULL_HANDLE;
				else if (compile_cache == worker_cache && worker_cache && slot >= 0 && slot < LT2_PREPARE_THREADS_MOST)
					lt2_prepare_batch.worker_dirty[slot] = 1;
			}
		}
		/* (each kernel a thread's alone; read once all are done) */
		lt2.kernels[k].pipeline = pipeline;
		__atomic_add_fetch(&lt2_prepare_batch.done, 1, __ATOMIC_ACQ_REL);
	}
	return NULL;
}

/* the batch's threads started, its kernels left to them */
static void lt2_prepare_batch_start(void)
{
	long processors = sysconf(_SC_NPROCESSORS_ONLN);
	int wanted = processors > 1 ? (int)processors - 1 : 1;
	int slot;

	if (!lt2_prepare_batch.count)
		return;
	if (wanted > LT2_PREPARE_THREADS_MOST)
		wanted = LT2_PREPARE_THREADS_MOST;
	if (wanted > lt2_prepare_batch.count)
		wanted = lt2_prepare_batch.count;
	clock_gettime(CLOCK_MONOTONIC, &lt2_prepare_batch.began);
	lt2_prepare_batch.next = lt2_prepare_batch.done = lt2_prepare_batch.stop = 0;
	lt2_prepare_batch.started = 0;
	lt2_prepare_batch.said_classic = 0;
	memset(lt2_prepare_batch.worker_caches, 0, sizeof(lt2_prepare_batch.worker_caches));
	memset(lt2_prepare_batch.worker_dirty, 0, sizeof(lt2_prepare_batch.worker_dirty));
	for (slot = 0; slot < wanted; slot++)
		lt2_prepare_batch.worker_caches[slot] = xgpu_vulkan_worker_cache_make();
	__atomic_store_n(&lt2_prepare_batch.running, 1, __ATOMIC_RELEASE);
	while (lt2_prepare_batch.started < wanted &&
		pthread_create(&lt2_prepare_batch.threads[lt2_prepare_batch.started], NULL, lt2_prepare_worker,
			(void *)(intptr_t)lt2_prepare_batch.started) == 0)
	{
		lt2_prepare_batch.started++;
	}
	/* (no thread: made here, as before) */
	if (!lt2_prepare_batch.started)
		(void)lt2_prepare_worker((void *)(intptr_t)0);
}

void xgpu_vulkan_lt2_prepare_progress(uint32_t *done, uint32_t *total)
{
	if (done)
		*done = 0;
	if (total)
		*total = 0;
	if (!__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE) || !lt2_prepare_batch.count)
		return;
	if (done)
	{
		int finished = __atomic_load_n(&lt2_prepare_batch.done, __ATOMIC_ACQUIRE);

		*done = (uint32_t)(finished < 0 ? 0 : finished > lt2_prepare_batch.count ? lt2_prepare_batch.count : finished);
	}
	if (total)
		*total = (uint32_t)lt2_prepare_batch.count;
}

/* whether the batch's threads are done (joined, and their kernels taken, if
so); wait: until they are, drawing the loading screen meanwhile */
static int lt2_prepare_batch_finish(int wait)
{
	struct timespec now;
	int k, made, threads;
	VkPipelineCache dirty[LT2_PREPARE_THREADS_MOST];
	uint32_t dirty_count = 0;

	if (!__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE) && !lt2_prepare_batch.count)
		return 1;
	while (__atomic_load_n(&lt2_prepare_batch.done, __ATOMIC_ACQUIRE) < lt2_prepare_batch.count &&
		!__atomic_load_n(&lt2_prepare_batch.stop, __ATOMIC_ACQUIRE))
	{
		struct timespec pause = { 0, 2000000 };

		if (!wait)
			return 0;
		xgpu_vulkan_preparation_serve();
		nanosleep(&pause, NULL);
	}
	for (k = 0; k < lt2_prepare_batch.started; k++)
		pthread_join(lt2_prepare_batch.threads[k], NULL);
	threads = lt2_prepare_batch.started;
	lt2_prepare_batch.started = 0;
	__atomic_store_n(&lt2_prepare_batch.running, 0, __ATOMIC_RELEASE);
	for (k = 0; k < LT2_PREPARE_THREADS_MOST; k++)
	{
		if (lt2_prepare_batch.worker_dirty[k] && lt2_prepare_batch.worker_caches[k])
			dirty[dirty_count++] = lt2_prepare_batch.worker_caches[k];
	}
	if (dirty_count)
		xgpu_vulkan_worker_caches_merge(dirty, dirty_count);
	for (k = 0; k < LT2_PREPARE_THREADS_MOST; k++)
	{
		if (lt2_prepare_batch.worker_caches[k])
		{
			xgpu_vulkan_worker_cache_destroy(lt2_prepare_batch.worker_caches[k]);
			lt2_prepare_batch.worker_caches[k] = VK_NULL_HANDLE;
		}
		lt2_prepare_batch.worker_dirty[k] = 0;
	}
	made = 0;
	for (k = 0; k < lt2_prepare_batch.count; k++)
	{
		int index = lt2_prepare_batch.kernels[k];

		lt2_prepare_queued[index] = 0;
		/* (its stamp given here, on the stream's thread, as where a pipeline
		is made in turn: lt2_kernel_drawn) */
		if (lt2.kernels[index].pipeline != VK_NULL_HANDLE)
		{
			lt2_kernel_drawn(index, lt2.kernels[index].module);
			made++;
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: %d of %d kernels made in %.2f s on %d threads%s", made,
		lt2_prepare_batch.count, (double)(now.tv_sec - lt2_prepare_batch.began.tv_sec) +
		(double)(now.tv_nsec - lt2_prepare_batch.began.tv_nsec) / 1.0e9,
		threads ? threads : 1,
		lt2_prepare_batch.stop ? " (stopped)" : wait ? "" : ", lt2 drawn from now");
	/* (the pipeline cache's next save writes them: a map's preparation's, which
	saves only where pipelines are new, and the exit's) */
	xgpu_vulkan_pipeline_cache_grew((unsigned)made);
	/* (one not made: in turn, as before, its built-in one tried and its warning
	said; none while stopping) */
	if (!lt2_prepare_batch.stop)
		for (k = 0; k < lt2_prepare_batch.count; k++)
			if (!lt2.kernels[lt2_prepare_batch.kernels[k]].pipeline)
				(void)lt2_kernel_index(lt2.kernels[lt2_prepare_batch.kernels[k]].source, 1);
	lt2_prepare_batch.count = 0;
	/* (and saved now, once: a game the system ends before its next save, or
	without a clean exit, keeps them) */
	if (!lt2_prepare_batch.stop && made)
		xgpu_vulkan_pipeline_cache_save_async();
	return 1;
}

void xgpu_vulkan_lt2_primary_shutdown(void);
int xgpu_vulkan_lt2_primary_mode(void);
void xgpu_vulkan_lt2_materials_shutdown(void);

void xgpu_vulkan_lt2_kernels_stop(void)
{
	xgpu_vulkan_pt_mean_photo_free();
	xgpu_vulkan_lt2_blasts_shutdown();
	xgpu_vulkan_lt2_vol_effects_shutdown();
	xgpu_vulkan_lt2_blood_decals_shutdown();
	xgpu_vulkan_lt2_fog_sim_shutdown();
	xgpu_vulkan_lt2_surface_sim_shutdown();
	xgpu_vulkan_lt_sky_atmo_shutdown();
	xgpu_vulkan_acoustic_shutdown();
	xgpu_vulkan_lt2_primary_shutdown();
	xgpu_vulkan_lt2_materials_shutdown();
	if (!__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return;
	__atomic_store_n(&lt2_prepare_batch.stop, 1, __ATOMIC_RELEASE);
	(void)lt2_prepare_batch_finish(1);
}

void xgpu_vulkan_lt2_kernel_prepare(const char *kernel)
{
	int k;

	if (!lt2_prepare_batch.batching || !lt2_make())
	{
		(void)lt2_kernel_index(kernel, 1);
		return;
	}
	/* (a map's preparation's: its module now, its pipeline with the batch's) */
	for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
		if (!strcmp(lt2.kernels[k].source, kernel))
			break;
	if (k == LT2_KERNELS_MOST)
		return;
	if (!lt2.kernels[k].source)
	{
		snprintf(lt2.kernels[k].source_storage, sizeof(lt2.kernels[k].source_storage), "%s", kernel);
		lt2.kernels[k].source = lt2.kernels[k].source_storage;
	}
	if (lt2.kernels[k].pipeline)
		return;
	{
		int queued;

		for (queued = 0; queued < lt2_prepare_batch.count; queued++)
			if (lt2_prepare_batch.kernels[queued] == k)
				return;
	}
	{
		char base_name[128];

		(void)lt2_kernel_parse_spec(kernel, base_name, sizeof(base_name), NULL);
		lt2.kernels[k].module = xgpu_vulkan_lt2_kernel(base_name);
	}
	if (!lt2.kernels[k].module)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: no kernel %s", kernel);
		return;
	}
	lt2_prepare_batch.kernels[lt2_prepare_batch.count++] = k;
	lt2_prepare_queued[k] = 1;
}

void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_IMAGES && internal->images[slot] != image)
	{
		internal->images[slot] = image;
		internal->key_dirty = 1;
	}
}

void xgpu_vulkan_lt2_set_effects_structure(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure)
{
	if (frame->effects != structure)
	{
		struct lt2_internal *internal = frame->internal;

		frame->effects = structure;
		if (internal)
			internal->key_dirty = 1;
	}
}

void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_buffer *buffer)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_BUFFERS && internal->buffers[slot] != buffer)
	{
		internal->buffers[slot] = buffer;
		internal->key_dirty = 1;
	}
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image)
	{
		const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(image);

		if (had->width == width && had->height == height && had->format == format)
			return image;
		/* (its view may be another image's later: no kept set names it) */
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

int xgpu_vulkan_lt2_rain_active(void)
{
	return lt2.weather.kind == 1;
}

static struct xgpu_vulkan_image *lt2_pt_gbuf_image(struct xgpu_vulkan_image *image, uint32_t width, uint32_t height,
	int async_hint, int need_storage)
{
	struct xgpu_vulkan_image_description description;
	struct xgpu_vulkan_image *made;

	if (image)
	{
		const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(image);

		if (had->width == width && had->height == height && had->format == XGPU_VULKAN_FORMAT_RGBA32_UINT &&
			(xgpu_vulkan_image_storage(image) != 0) == (need_storage != 0))
			return image;
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	/* Wave 67: Omit STORAGE_BIT on dry-map PT-native raster G-buffers to restore hardware DCC/FBC. */
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET |
		(need_storage ? XGPU_VULKAN_USAGE_COMPUTE : 0);
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	if (async_hint)
		xgpu_vulkan_image_async_hint(1);
	made = xgpu_vulkan_image_create(&description);
	if (async_hint)
		xgpu_vulkan_image_async_hint(0);
	return made;
}

int xgpu_vulkan_lt2_pt_native_targets(uint32_t width, uint32_t height,
	struct xgpu_vulkan_image **out_surf, struct xgpu_vulkan_image **out_mat)
{
	int k, curr_idx = pt.di_parity ^ 1;
	int need_storage = xgpu_vulkan_lt2_rain_active() || xgpu_vulkan_lt2_primary_mode() > 0;

	if (!xgpu_vulkan_lt2_pt_native_gbuffer() || !width || !height)
		return 0;
	for (k = 0; k < 2; k++)
	{
		pt.di_surf[k] = lt2_pt_gbuf_image(pt.di_surf[k], width, height, 1, need_storage);
		if (!pt.di_surf[k] || (need_storage && !xgpu_vulkan_image_storage(pt.di_surf[k])))
			return 0;
	}
	pt.wf_mat = lt2_pt_gbuf_image(pt.wf_mat, width, height, 0, need_storage);
	if (!pt.wf_mat || (need_storage && !xgpu_vulkan_image_storage(pt.wf_mat)))
		return 0;
	*out_surf = pt.di_surf[curr_idx];
	*out_mat = pt.wf_mat;
	return 1;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t size)
{
	return xgpu_vulkan_buffer_create_device(size);
}

void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *image)
{
	if (!image)
		return;
	/* (its view may be another image's later: no kept set names it) */
	lt2_cache_forget();
	lt2_section_close();
	xgpu_vulkan_image_destroy(image);
}

void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer)
		return;
	/* (its handle may be another buffer's later: no kept set names it) */
	lt2_cache_forget();
	xgpu_vulkan_buffer_destroy(buffer);
}

/* the slots' key: every image's view, size and kinds, every buffer, the
uniforms' buffer and the scene (fast 64-bit word mixing) */
static uint64_t lt2_key_add(uint64_t key, uint64_t value)
{
	key ^= value + 0x9e3779b97f4a7c15ull + (key << 6) + (key >> 2);
	key *= 0xbf58476d1ce4e5b9ull;
	key ^= key >> 31;
	return key;
}

static uint64_t lt2_key(const struct lt2_internal *internal, VkAccelerationStructureKHR structure,
	VkAccelerationStructureKHR effects)
{
	uint64_t key = 0xcbf29ce484222325ull;
	int k;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		const struct xgpu_vulkan_image *image = internal->images[k];
		const struct xgpu_vulkan_image_description *d = image ? xgpu_vulkan_image_description(image) : NULL;

		key = lt2_key_add(key, image ? (uint64_t)(uintptr_t)xgpu_vulkan_image_view(image) : 0);
		key = lt2_key_add(key, d ? (uint64_t)d->width | (uint64_t)d->height << 20 | (uint64_t)d->format << 40 |
			(uint64_t)xgpu_vulkan_image_storage(image) << 48 : 0);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
		key = lt2_key_add(key, internal->buffers[k] ?
			(uint64_t)(uintptr_t)xgpu_vulkan_buffer_handle(internal->buffers[k]) : 0);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)internal->uniforms.buffer);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)structure);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)effects);
	return key ? key : 1;
}

static uint32_t lt2_kept_hash_slot(uint64_t key)
{
	uint64_t h = key ^ (key >> 32);

	return (uint32_t)h & (LT2_CACHE_HASH - 1u);
}

static void lt2_kept_hash_insert(uint64_t key, int index)
{
	uint32_t mask = LT2_CACHE_HASH - 1u;
	uint32_t slot = lt2_kept_hash_slot(key);

	while (lt2.kept_hash[slot])
		slot = (slot + 1u) & mask;
	lt2.kept_hash[slot] = (uint16_t)(index + 1);
}

static void lt2_kept_hash_remove(uint64_t key, int index)
{
	uint32_t mask = LT2_CACHE_HASH - 1u;
	uint32_t slot = lt2_kept_hash_slot(key), cur, home;

	while (lt2.kept_hash[slot])
	{
		if (lt2.kept_hash[slot] == (uint16_t)(index + 1))
			break;
		slot = (slot + 1u) & mask;
	}
	if (!lt2.kept_hash[slot])
		return;
	cur = slot;
	for (;;)
	{
		cur = (cur + 1u) & mask;
		if (!lt2.kept_hash[cur])
			break;
		home = lt2_kept_hash_slot(lt2.kept[lt2.kept_hash[cur] - 1].key);
		if (((cur - home) & mask) >= ((cur - slot) & mask))
		{
			lt2.kept_hash[slot] = lt2.kept_hash[cur];
			slot = cur;
		}
	}
	lt2.kept_hash[slot] = 0u;
}

/* every kept set forgotten (an image of lt2's let go: its view may be
another's later); each reused once the GPU is done with it, in lt2_set */
static void lt2_cache_forget(void)
{
	int k, cap = lt2.cache_cap ? lt2.cache_cap : LT2_CACHE;

	lt2.cache_epoch++;
	for (k = 0; k < LT2_PERSISTENT_SETS; k++)
	{
		lt2.persistent[k].key = 0;
		lt2.persistent[k].initialized = 0;
	}
	for (k = 0; k < cap; k++)
		lt2.kept[k].key = 0;
	memset(lt2.kept_hash, 0, sizeof(lt2.kept_hash));
	lt2.bound_valid = 0;
	lt2.bound_set0 = VK_NULL_HANDLE;
	if (!photo_mode.active)
		xgpu_vulkan_pt_mean_photo_free();
}

static int lt2_named(const struct xgpu_vulkan_image *image);

void xgpu_vulkan_lt2_cache_forget(void)
{
	if (lt2.made)
		lt2_cache_forget();
}

void xgpu_vulkan_lt2_image_destroyed(const struct xgpu_vulkan_image *image)
{
	if (image && pt_decal_light == image)
		pt_decal_light = NULL;
	if (!lt2.made)
		return;
	lt2_cache_forget();
	if (lt2.open && image && lt2_named(image))
		lt2_section_close();
}

static void lt2_set_write(struct xgpu_vulkan_lt2_frame *frame, VkDescriptorSet set, VkAccelerationStructureKHR structure);
static VkDescriptorSet lt2_set_once_ex(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure,
	struct lt2_async_set_ref *async_ref);

static void lt2_async_set_release(struct lt2_async_set_ref *ref, uint64_t serial)
{
	if (!ref)
		return;
	if (ref->persistent_index >= 0 && ref->persistent_index < LT2_PERSISTENT_SETS)
	{
		if (lt2.persistent[ref->persistent_index].pinned > 0)
			lt2.persistent[ref->persistent_index].pinned--;
		if (lt2.persistent[ref->persistent_index].used < serial)
			lt2.persistent[ref->persistent_index].used = serial;
	}
	if (ref->kept_index >= 0 && ref->kept_index < LT2_CACHE)
	{
		if (lt2.kept[ref->kept_index].pinned > 0)
			lt2.kept[ref->kept_index].pinned--;
		if (lt2.kept[ref->kept_index].used < serial)
			lt2.kept[ref->kept_index].used = serial;
	}
	if (ref->pool_index >= 0 && ref->pool_index < LT2_POOLS)
	{
		if (lt2.pool_pinned[ref->pool_index] > 0)
			lt2.pool_pinned[ref->pool_index]--;
		if (lt2.pool_used[ref->pool_index] < serial)
			lt2.pool_used[ref->pool_index] = serial;
	}
	ref->persistent_index = -1;
	ref->kept_index = -1;
	ref->pool_index = -1;
}

/* update an idle persistent descriptor set in place, writing only changed slots
(or initializing all 9 bindings once on first use) */
static void lt2_set_persistent_write(struct xgpu_vulkan_lt2_frame *frame, int index,
	VkAccelerationStructureKHR structure, const VkDeviceAddress addresses[2])
{
	struct lt2_internal *internal = frame->internal;
	static VkDescriptorImageInfo images[4][LT2_IMAGES];
	static VkDescriptorBufferInfo buffers[LT2_BUFFERS];
	static VkWriteDescriptorSet writes[320];
	VkDescriptorBufferInfo uniforms;
	VkWriteDescriptorSetAccelerationStructureKHR structure_write, effects_write;
	VkAccelerationStructureKHR effects = frame->effects ? frame->effects : structure;
	uint32_t write_count = 0;
	int k, b;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		struct xgpu_vulkan_image *image = internal->images[k];
		int is_uint = image && lt2_uint(image), storage = image && xgpu_vulkan_image_storage(image);

		images[0][k].sampler = images[1][k].sampler = images[2][k].sampler = images[3][k].sampler = VK_NULL_HANDLE;
		images[0][k].imageLayout = images[1][k].imageLayout = images[2][k].imageLayout = images[3][k].imageLayout =
			VK_IMAGE_LAYOUT_GENERAL;
		images[0][k].imageView = xgpu_vulkan_image_view(image && !is_uint ? image : lt2.blank_float);
		images[1][k].imageView = xgpu_vulkan_image_view(image && is_uint ? image : lt2.blank_uint);
		images[2][k].imageView = xgpu_vulkan_image_view(image && !is_uint && storage ? image : lt2.blank_float);
		images[3][k].imageView = xgpu_vulkan_image_view(image && is_uint && storage ? image : lt2.blank_uint);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
	{
		buffers[k].buffer = xgpu_vulkan_buffer_handle(internal->buffers[k] ? internal->buffers[k] : lt2.blank_buffer);
		buffers[k].offset = 0;
		buffers[k].range = VK_WHOLE_SIZE;
	}
	if (!lt2.persistent[index].initialized)
	{
		lt2_set_write(frame, lt2.persistent[index].set, structure);
		for (b = 0; b < 4; b++)
			for (k = 0; k < LT2_IMAGES; k++)
				lt2.persistent[index].views[b][k] = images[b][k].imageView;
		for (k = 0; k < LT2_BUFFERS; k++)
			lt2.persistent[index].buffers[k] = buffers[k].buffer;
		lt2.persistent[index].ubo_buffer = internal->uniforms.buffer;
		lt2.persistent[index].structure = structure;
		lt2.persistent[index].effects = effects;
		memcpy(lt2.persistent[index].addresses, addresses, sizeof(lt2.persistent[index].addresses));
		lt2.persistent[index].initialized = 1;
		return;
	}
	if (lt2.persistent[index].ubo_buffer != internal->uniforms.buffer)
	{
		VkWriteDescriptorSet *w = &writes[write_count++];

		uniforms.buffer = internal->uniforms.buffer;
		uniforms.offset = 0;
		uniforms.range = sizeof(struct xgpu_vulkan_lt2_common);
		memset(w, 0, sizeof(*w));
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = lt2.persistent[index].set;
		w->dstBinding = 0;
		w->descriptorCount = 1;
		w->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		w->pBufferInfo = &uniforms;
		lt2.persistent[index].ubo_buffer = internal->uniforms.buffer;
	}
	if (lt2.persistent[index].structure != structure || lt2.persistent[index].addresses[0] != addresses[0])
	{
		VkWriteDescriptorSet *w = &writes[write_count++];

		memset(&structure_write, 0, sizeof(structure_write));
		structure_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		structure_write.accelerationStructureCount = 1;
		structure_write.pAccelerationStructures = &structure;
		memset(w, 0, sizeof(*w));
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = lt2.persistent[index].set;
		w->dstBinding = 1;
		w->descriptorCount = 1;
		w->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		w->pNext = &structure_write;
		lt2.persistent[index].structure = structure;
		lt2.persistent[index].addresses[0] = addresses[0];
	}
	for (b = 0; b < 4; b++)
	{
		int start = -1;

		for (k = 0; k <= LT2_IMAGES; k++)
		{
			int changed = k < LT2_IMAGES && images[b][k].imageView != lt2.persistent[index].views[b][k];

			if (changed)
			{
				lt2.persistent[index].views[b][k] = images[b][k].imageView;
				if (start < 0)
					start = k;
			}
			else if (start >= 0)
			{
				VkWriteDescriptorSet *w = &writes[write_count++];

				memset(w, 0, sizeof(*w));
				w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				w->dstSet = lt2.persistent[index].set;
				w->dstBinding = (uint32_t)(2 + b);
				w->dstArrayElement = (uint32_t)start;
				w->descriptorCount = (uint32_t)(k - start);
				w->descriptorType = b < 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				w->pImageInfo = &images[b][start];
				start = -1;
			}
		}
	}
	{
		int start = -1;

		for (k = 0; k <= LT2_BUFFERS; k++)
		{
			int changed = k < LT2_BUFFERS && buffers[k].buffer != lt2.persistent[index].buffers[k];

			if (changed)
			{
				lt2.persistent[index].buffers[k] = buffers[k].buffer;
				if (start < 0)
					start = k;
			}
			else if (start >= 0)
			{
				VkWriteDescriptorSet *w = &writes[write_count++];

				memset(w, 0, sizeof(*w));
				w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				w->dstSet = lt2.persistent[index].set;
				w->dstBinding = 6;
				w->dstArrayElement = (uint32_t)start;
				w->descriptorCount = (uint32_t)(k - start);
				w->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
				w->pBufferInfo = &buffers[start];
				start = -1;
			}
		}
	}
	if (lt2.persistent[index].effects != effects || lt2.persistent[index].addresses[1] != addresses[1])
	{
		VkWriteDescriptorSet *w = &writes[write_count++];

		memset(&effects_write, 0, sizeof(effects_write));
		effects_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		effects_write.accelerationStructureCount = 1;
		effects_write.pAccelerationStructures = &effects;
		memset(w, 0, sizeof(*w));
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = lt2.persistent[index].set;
		w->dstBinding = 8;
		w->descriptorCount = 1;
		w->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		w->pNext = &effects_write;
		lt2.persistent[index].effects = effects;
		lt2.persistent[index].addresses[1] = addresses[1];
	}
	if (write_count > 0)
		lt2.vkUpdateDescriptorSets(lt2.device, write_count, writes, 0, NULL);
}

/* the dispatch's set 0 for the frame's slots: the one kept for them, else
made or reused in place (kept where there is room). When async_ref is non-NULL,
the returned set (or transient pool) is pinned until lt2_async_set_release(). */
static VkDescriptorSet lt2_set_ex(struct xgpu_vulkan_lt2_frame *frame, struct lt2_async_set_ref *async_ref)
{
	struct lt2_internal *internal = frame->internal;
	VkAccelerationStructureKHR structure = xgpu_vulkan_rt_scene();
	uint64_t key, completed = xgpu_vulkan_completed(), serial = xgpu_vulkan_serial();
	VkDeviceAddress addresses[2];
	uint32_t mask = LT2_CACHE_HASH - 1u, slot;
	int k, victim = -1, cap = lt2.cache_cap;

	if (async_ref)
	{
		async_ref->persistent_index = -1;
		async_ref->kept_index = -1;
		async_ref->pool_index = -1;
	}
	if (!structure || !internal->uniforms_ok)
		return VK_NULL_HANDLE;
	if (!internal->key_dirty && internal->cached_key_epoch == lt2.cache_epoch &&
		internal->cached_key_structure == structure && internal->cached_key_effects == frame->effects &&
		internal->cached_key_uniforms == internal->uniforms.buffer)
	{
		key = internal->cached_key;
	}
	else
	{
		key = lt2_key(internal, structure, frame->effects);
		internal->cached_key = key;
		internal->cached_key_epoch = lt2.cache_epoch;
		internal->cached_key_structure = structure;
		internal->cached_key_effects = frame->effects;
		internal->cached_key_uniforms = internal->uniforms.buffer;
		internal->key_dirty = 0;
	}
	if (internal->cached_structure != structure)
	{
		internal->cached_structure = structure;
		internal->cached_structure_address = xgpu_vulkan_rt_structure_address(structure);
	}
	addresses[0] = internal->cached_structure_address;
	if (!frame->effects)
		addresses[1] = addresses[0];
	else
	{
		if (internal->cached_effects != frame->effects)
		{
			internal->cached_effects = frame->effects;
			internal->cached_effects_address = xgpu_vulkan_rt_structure_address(frame->effects);
		}
		addresses[1] = internal->cached_effects_address;
	}
	if (lt2.persistent_enabled)
	{
		int p_victim = -1;

		for (k = 0; k < LT2_PERSISTENT_SETS; k++)
		{
			if (!lt2.persistent[k].set)
				continue;
			if (lt2.persistent[k].initialized && lt2.persistent[k].key == key)
			{
				if (memcmp(lt2.persistent[k].addresses, addresses, sizeof(addresses)))
				{
					if (lt2.stale_sets++ < 8)
						host_logf(HOST_LOG_INFO, "vulkan: lt2: a kept set named a structure let go of, its handle "
							"another's now: written again (%u so far)", lt2.stale_sets);
					lt2.persistent[k].key = 0;
					lt2.persistent[k].initialized = 0;
					continue;
				}
				if (lt2.persistent[k].used < serial)
					lt2.persistent[k].used = serial;
				if (async_ref)
				{
					lt2.persistent[k].pinned++;
					async_ref->persistent_index = k;
				}
				return lt2.persistent[k].set;
			}
			if (lt2.persistent[k].pinned || lt2.persistent[k].used > completed || lt2.persistent[k].used == serial)
				continue;
			if (p_victim < 0 ||
				(!lt2.persistent[k].initialized && lt2.persistent[p_victim].initialized) ||
				(lt2.persistent[k].initialized == lt2.persistent[p_victim].initialized &&
					((!lt2.persistent[k].key && lt2.persistent[p_victim].key) ||
					((!lt2.persistent[k].key) == (!lt2.persistent[p_victim].key) &&
						lt2.persistent[k].used < lt2.persistent[p_victim].used))))
				p_victim = k;
		}
		if (p_victim >= 0)
		{
			lt2_set_persistent_write(frame, p_victim, structure, addresses);
			lt2.persistent[p_victim].key = key;
			lt2.persistent[p_victim].used = serial;
			if (async_ref)
			{
				lt2.persistent[p_victim].pinned++;
				async_ref->persistent_index = p_victim;
			}
			return lt2.persistent[p_victim].set;
		}
	}
	slot = lt2_kept_hash_slot(key);
	while (lt2.kept_hash[slot])
	{
		k = (int)lt2.kept_hash[slot] - 1;
		if (lt2.kept[k].key == key && lt2.kept[k].set)
		{
			/* (a set written for a structure let go of since, whose handle
			another has now: the key holds handles, and a scene's top level
			made again (rt_scene_room) may come back with one let go of. Its
			descriptor holds the old structure's address, which its walk read
			freed: #1765's page fault. Forgotten, reused once the GPU is done
			with it, and one written for the structure now) */
			if (memcmp(lt2.kept[k].addresses, addresses, sizeof(addresses)))
			{
				if (lt2.stale_sets++ < 8)
					host_logf(HOST_LOG_INFO, "vulkan: lt2: a kept set named a structure let go of, its handle "
						"another's now: written again (%u so far)", lt2.stale_sets);
				lt2_kept_hash_remove(key, k);
				lt2.kept[k].key = 0;
				break;
			}
			if (lt2.kept[k].used < serial)
				lt2.kept[k].used = serial;
			if (async_ref)
			{
				lt2.kept[k].pinned++;
				async_ref->kept_index = k;
			}
			return lt2.kept[k].set;
		}
		slot = (slot + 1u) & mask;
	}
	/* (room: an empty entry, else an invalidated entry or the true least
	recently used entry the GPU is done with, reused in place) */
	if (lt2.kept_count < cap && !lt2.kept[lt2.kept_count].set)
		victim = lt2.kept_count++;
	else
	{
		for (k = 0; k < cap; k++)
		{
			if (!lt2.kept[k].set)
			{
				victim = k;
				break;
			}
			if (lt2.kept[k].pinned || lt2.kept[k].used > completed || lt2.kept[k].used == serial)
				continue;
			if (victim < 0 || (!lt2.kept[k].key && lt2.kept[victim].key) ||
				((!lt2.kept[k].key) == (!lt2.kept[victim].key) && lt2.kept[k].used < lt2.kept[victim].used))
				victim = k;
		}
	}
	if (victim >= 0)
	{
		if (lt2.kept[victim].key)
		{
			lt2_kept_hash_remove(lt2.kept[victim].key, victim);
			lt2.kept[victim].key = 0;
		}
		if (!lt2.kept[victim].set)
		{
			VkDescriptorSetAllocateInfo allocate;

			memset(&allocate, 0, sizeof(allocate));
			allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			allocate.descriptorPool = lt2.cache_pool;
			allocate.descriptorSetCount = 1;
			allocate.pSetLayouts = &lt2.layout;
			if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &lt2.kept[victim].set) != VK_SUCCESS)
				lt2.kept[victim].set = VK_NULL_HANDLE;
		}
		if (lt2.kept[victim].set)
		{
			lt2_set_write(frame, lt2.kept[victim].set, structure);
			lt2.kept[victim].key = key;
			lt2.kept[victim].used = serial;
			if (async_ref)
			{
				lt2.kept[victim].pinned++;
				async_ref->kept_index = victim;
			}
			memcpy(lt2.kept[victim].addresses, addresses, sizeof(addresses));
			lt2_kept_hash_insert(key, victim);
			return lt2.kept[victim].set;
		}
	}
	return lt2_set_once_ex(frame, structure, async_ref);
}

static VkDescriptorSet lt2_set(struct xgpu_vulkan_lt2_frame *frame)
{
	return lt2_set_ex(frame, NULL);
}

/* a set for this submission alone, from the pools in turn (the kept sets
all in use) */
static VkDescriptorSet lt2_set_once_ex(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure,
	struct lt2_async_set_ref *async_ref)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorSet set;
	uint64_t serial = xgpu_vulkan_serial();

	/* (a pool the GPU is done with, reset as it is taken) */
	if (lt2.pool_pinned[lt2.pool] || lt2.pool_used[lt2.pool] != serial)
	{
		uint64_t completed = xgpu_vulkan_completed();
		int tries, found = -1;

		for (tries = 1; tries <= LT2_POOLS; tries++)
		{
			int cand = (lt2.pool + tries) % LT2_POOLS;

			if (!lt2.pool_pinned[cand] && (!lt2.pool_used[cand] || completed >= lt2.pool_used[cand]))
			{
				found = cand;
				break;
			}
		}
		if (found < 0)
			return VK_NULL_HANDLE;
		lt2.pool = found;
		lt2.vkResetDescriptorPool(lt2.device, lt2.pools[lt2.pool], 0);
		lt2.pool_used[lt2.pool] = serial;
	}
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = lt2.pools[lt2.pool];
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &lt2.layout;
	/* (a full pool: the next one the GPU is done with, its sets this
	submission's from now; none free, the dispatch not drawn, said once) */
	if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &set) != VK_SUCCESS)
	{
		uint64_t completed = xgpu_vulkan_completed();
		int tries, found = -1;

		for (tries = 1; tries < LT2_POOLS; tries++)
		{
			int cand = (lt2.pool + tries) % LT2_POOLS;

			if (!lt2.pool_pinned[cand] && (!lt2.pool_used[cand] || completed >= lt2.pool_used[cand]))
			{
				found = cand;
				break;
			}
		}
		if (found < 0)
		{
			if (!lt2.said_full)
				host_logf(HOST_LOG_WARN, "vulkan: lt2: every descriptor pool in use: a dispatch not drawn");
			lt2.said_full = 1;
			return VK_NULL_HANDLE;
		}
		lt2.pool = found;
		lt2.vkResetDescriptorPool(lt2.device, lt2.pools[lt2.pool], 0);
		lt2.pool_used[lt2.pool] = serial;
		allocate.descriptorPool = lt2.pools[lt2.pool];
		if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &set) != VK_SUCCESS)
			return VK_NULL_HANDLE;
	}
	lt2_set_write(frame, set, structure);
	if (async_ref)
	{
		lt2.pool_pinned[lt2.pool]++;
		async_ref->pool_index = lt2.pool;
	}
	return set;
}

/* the set's descriptors: every slot (a stand-in where empty or of the other
kind), the uniforms (offset 0: the dispatch's own offset is dynamic), the
scene, the sampler */
static void lt2_set_write(struct xgpu_vulkan_lt2_frame *frame, VkDescriptorSet set, VkAccelerationStructureKHR structure)
{
	struct lt2_internal *internal = frame->internal;
	static VkDescriptorImageInfo images[4][LT2_IMAGES];
	static VkDescriptorBufferInfo buffers[LT2_BUFFERS];
	VkDescriptorBufferInfo uniforms;
	VkDescriptorImageInfo sampler;
	VkWriteDescriptorSetAccelerationStructureKHR structure_write, effects_write;
	VkAccelerationStructureKHR effects = frame->effects ? frame->effects : structure;
	VkWriteDescriptorSet writes[9];
	int k;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		struct xgpu_vulkan_image *image = internal->images[k];
		int is_uint = image && lt2_uint(image), storage = image && xgpu_vulkan_image_storage(image);

		images[0][k].sampler = images[1][k].sampler = images[2][k].sampler = images[3][k].sampler = VK_NULL_HANDLE;
		images[0][k].imageLayout = images[1][k].imageLayout = images[2][k].imageLayout = images[3][k].imageLayout =
			VK_IMAGE_LAYOUT_GENERAL;
		images[0][k].imageView = xgpu_vulkan_image_view(image && !is_uint ? image : lt2.blank_float);
		images[1][k].imageView = xgpu_vulkan_image_view(image && is_uint ? image : lt2.blank_uint);
		images[2][k].imageView = xgpu_vulkan_image_view(image && !is_uint && storage ? image : lt2.blank_float);
		images[3][k].imageView = xgpu_vulkan_image_view(image && is_uint && storage ? image : lt2.blank_uint);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
	{
		buffers[k].buffer = xgpu_vulkan_buffer_handle(internal->buffers[k] ? internal->buffers[k] : lt2.blank_buffer);
		buffers[k].offset = 0;
		buffers[k].range = VK_WHOLE_SIZE;
	}
	uniforms.buffer = internal->uniforms.buffer;
	uniforms.offset = 0;
	uniforms.range = sizeof(struct xgpu_vulkan_lt2_common);
	sampler.sampler = lt2.sampler;
	sampler.imageView = VK_NULL_HANDLE;
	sampler.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	memset(&structure_write, 0, sizeof(structure_write));
	structure_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	structure_write.accelerationStructureCount = 1;
	structure_write.pAccelerationStructures = &structure;
	effects_write = structure_write;
	effects_write.pAccelerationStructures = &effects;
	memset(writes, 0, sizeof(writes));
	for (k = 0; k < 9; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = (uint32_t)k;
		writes[k].descriptorCount = 1;
	}
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	writes[0].pBufferInfo = &uniforms;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	writes[1].pNext = &structure_write;
	for (k = 0; k < 4; k++)
	{
		writes[2 + k].descriptorType = k < 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[2 + k].descriptorCount = LT2_IMAGES;
		writes[2 + k].pImageInfo = images[k];
	}
	writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[6].descriptorCount = LT2_BUFFERS;
	writes[6].pBufferInfo = buffers;
	writes[7].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	writes[7].pImageInfo = &sampler;
	/* (the effects' structure, lane I's: the scene's where there is none) */
	writes[8].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	writes[8].pNext = &effects_write;
	lt2.vkUpdateDescriptorSets(lt2.device, 9, writes, 0, NULL);
}


/* ---------- the frame's dispatches in one piece of outside work

The backend's outside work (xgpu_vulkan_outside_begin and _end) puts a full
barrier before and after each piece. lt2's dispatches mostly follow one
another (vis, then still, direct, final), so they run as one piece: its
images named to the backend once, a narrow barrier (compute and transfer
writes before compute, indirect and transfer reads after) between them, each
timed under its kernel's name. The piece is begun again (its full barriers)
only where a slot holds an image it did not name, about once a lane a frame,
and ended at the frame's end (lt2_section_close). */

static void lt2_section_close(void)
{
	if (!lt2.open)
		return;
	/* (not where the piece's commands were submitted since it began: an
	upload a lane made while it was open (an image's, a buffer's) can submit
	where the upload ring is short, and its command buffer is then another
	submission's, no longer recording (VUID-vkCmdPipelineBarrier-
	commandBuffer-recording: the end's barrier recorded into it). The
	submission ended the piece: the next begins with its full barrier) */
	if (lt2.section_serial == xgpu_vulkan_serial())
	{
		/* (but not into a pass begun since in the same command buffer (a
		draw after a dispatch made between draws, the piece not ended there:
		xgpu_vulkan_lt2_section_end): a dynamic rendering instance, where a
		barrier of every stage is undefined (VUID-vkCmdPipelineBarrier-
		srcStageMask-09556, an NVIDIA GPU's device lost). Said once: a caller
		that should end its piece) */
		if (!xgpu_vulkan_inside_pass(lt2.section))
			xgpu_vulkan_outside_end(lt2.section);
		else if (!lt2.said_unended)
		{
			lt2.said_unended = 1;
			host_logf(HOST_LOG_WARN, "vulkan: lt2: a piece of dispatches left open into a pass begun since, its last "
				"%s: its end's barrier not recorded there", lt2.section_kernel ? lt2.section_kernel : "(none)");
		}
	}
	lt2.open = 0;
	lt2.named_count = 0;
	lt2.pending_src_stages = 0;
	lt2.pending_src_access = 0;
	lt2.bound_valid = 0;
	lt2.bound_set0 = VK_NULL_HANDLE;
	lt2.bound_set1 = VK_NULL_HANDLE;
	lt2.bound_dynamic = 0;
	xgpu_vulkan_outside_close_before_pass(NULL);
}

void xgpu_vulkan_lt2_section_end(void)
{
	lt2_section_close();
}

static int lt2_named(const struct xgpu_vulkan_image *image)
{
	int k;

	for (k = 0; k < lt2.named_count; k++)
		if (lt2.named[k] == image)
			return 1;
	return 0;
}

/* the piece's commands for the next work, recording only the narrow stage/access
barrier needed for pending producers (or none when LT2_DISPATCH_NO_BARRIER is set) */
static VkCommandBuffer lt2_section(struct xgpu_vulkan_lt2_frame *frame,
	VkPipelineStageFlags dst_stages, VkAccessFlags dst_access, uint32_t flags)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_image *read[LT2_IMAGES], *wrote[LT2_IMAGES];
	uint32_t reads = 0, writes = 0;
	/* (the piece still the backend's outside work: nothing recorded through
	it since, no pass begun; else begun again) */
	int k, all = lt2.open && lt2.section_serial == xgpu_vulkan_serial() && xgpu_vulkan_outside_current(lt2.section);

	for (k = 0; all && k < LT2_IMAGES; k++)
		if (internal->images[k] && !lt2_named(internal->images[k]))
			all = 0;
	if (all)
	{
		if (!(flags & LT2_DISPATCH_NO_BARRIER) && lt2.pending_src_stages != 0)
		{
			VkMemoryBarrier barrier;

			memset(&barrier, 0, sizeof(barrier));
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = lt2.pending_src_access;
			barrier.dstAccessMask = dst_access;
			lt2.vkCmdPipelineBarrier(lt2.section, lt2.pending_src_stages, dst_stages,
				0, 1, &barrier, 0, NULL, 0, NULL);
			if (dst_stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
			{
				lt2.pending_src_stages = 0;
				lt2.pending_src_access = 0;
			}
			else
			{
				lt2.pending_src_stages &= ~VK_PIPELINE_STAGE_TRANSFER_BIT;
				lt2.pending_src_access &= ~VK_ACCESS_TRANSFER_WRITE_BIT;
			}
		}
		return lt2.section;
	}
	lt2_section_close();
	/* (every slot's image named: read, and written where lt2 may write it,
	a storage image) */
	for (k = 0; k < LT2_IMAGES; k++)
		if (internal->images[k] && !lt2_named(internal->images[k]))
		{
			lt2.named[lt2.named_count++] = internal->images[k];
			read[reads++] = internal->images[k];
			if (xgpu_vulkan_image_storage(internal->images[k]))
				wrote[writes++] = internal->images[k];
		}
	xgpu_vulkan_outside_kernel(NULL);
	lt2.section = xgpu_vulkan_outside_begin(read, reads, wrote, writes);
	lt2.section_serial = xgpu_vulkan_serial();
	lt2.open = 1;
	lt2.pending_src_stages = 0;
	lt2.pending_src_access = 0;
	lt2.bound_valid = 0;
	lt2.bound_set0 = VK_NULL_HANDLE;
	lt2.bound_set1 = VK_NULL_HANDLE;
	lt2.bound_dynamic = 0;
	/* (ended before the next pass begins, wherever the dispatches' caller
	leaves it open: no pass inside it, none after it without its barrier) */
	xgpu_vulkan_outside_close_before_pass(lt2_section_close);
	return lt2.section;
}

static int lt2_ensure_uniforms(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *internal = frame ? frame->internal : NULL;

	if (!internal || !internal->uniforms_ok)
		return 0;
	if (internal->uniforms_serial != xgpu_vulkan_serial() && frame->common)
	{
		VkBuffer prev_buf = internal->uniforms.buffer;
		unsigned char *bytes = xgpu_vulkan_upload(sizeof(*frame->common), 256, &internal->uniforms);

		if (!bytes)
			return 0;
		memcpy(bytes, frame->common, sizeof(*frame->common));
		internal->uniforms_serial = xgpu_vulkan_serial();
		if (internal->uniforms.buffer != prev_buf)
			internal->key_dirty = 1;
	}
	return 1;
}

static void lt2_async_log_once(void)
{
	if (!lt2.async_logged)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: async compute queue overlap active for weather roof & air grid");
		lt2.async_logged = 1;
	}
}

static int lt2_weather_roof_async(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	int k;
	VkDescriptorSet sets[2];
	struct lt2_async_set_ref set_ref;
	VkCommandBuffer acmd;
	uint64_t g_serial, async_serial;
	uint32_t dynamic;

	if (!xgpu_vulkan_async_images_available() || !internal || !lt2_make() || !lt2.weather_roof)
		return 0;
	k = lt2_kernel_index("lt2_weather_roof.comp", 1);
	if (k < 0)
		return 0;
	/* Flush prior graphics work (TLAS build, pre-pass, new weather_roof layout transition)
	 * so async compute waits on a submitted graphics serial. */
	lt2_section_close();
	g_serial = xgpu_vulkan_fence();
	if (!lt2_ensure_uniforms(frame))
		return 0;
	sets[0] = lt2_set_ex(frame, &set_ref);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		lt2_async_set_release(&set_ref, xgpu_vulkan_serial());
		return 0;
	}
	acmd = xgpu_vulkan_async_compute_begin();
	if (!acmd)
	{
		lt2_async_set_release(&set_ref, xgpu_vulkan_serial());
		return 0;
	}
	dynamic = (uint32_t)internal->uniforms.offset;
	lt2.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k].pipeline);
	lt2.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
	lt2.vkCmdDispatch(acmd, 32u, 32u, 1u);
	async_serial = xgpu_vulkan_async_compute_submit(acmd, g_serial);
	if (!async_serial)
	{
		lt2_async_set_release(&set_ref, xgpu_vulkan_serial());
		return 0;
	}
	lt2.weather_roof_async_serial = async_serial;
	lt2.weather_roof_async_set = set_ref;
	lt2_async_log_once();
	return 1;
}

static void lt2_weather_roof_wait(VkPipelineStageFlags dst_stage)
{
	if (!lt2.weather_roof_async_serial)
		return;
	/* Submit overlapped graphics batch first so both queues execute concurrently,
	 * then arm the timeline wait for the consumer batch that follows. */
	lt2_section_close();
	(void)xgpu_vulkan_fence();
	xgpu_vulkan_async_compute_wait_main(lt2.weather_roof_async_serial, dst_stage);
	lt2_async_set_release(&lt2.weather_roof_async_set, xgpu_vulkan_serial());
	lt2.weather_roof_async_serial = 0;
}

static void lt2_weather_wet_albedo(struct xgpu_vulkan_lt2_frame *frame, const struct xgpu_world_ao_pass *pass,
	int *pending, int pt_native_gbuf)
{
	struct
	{
		int32_t rect[4];
		int32_t corners[4];
		uint32_t flags[4];
	} wet_own;
	uint32_t wet_groups[3];
	int wet_written[3] = { LT2_IMAGE_FULL_DIFFUSE_ALBEDO, LT2_IMAGE_FULL_INPUTS, LT2_IMAGE_FULL_GUIDES };

	if (!pending || !*pending)
		return;
	*pending = 0;
	/* Wave 67: On the 1 transition frame where rain starts after PREPASS_BEGIN allocated
	 * non-storage dry G-buffers, skip wet_albedo; next frame's PREPASS_BEGIN recreates with STORAGE_BIT. */
	{
		struct lt2_internal *in = frame->internal;

		if (!in || !in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] ||
			!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO]) ||
			(pt_native_gbuf && (!in->images[LT2_IMAGE_FULL_INPUTS] ||
				!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_INPUTS]) ||
				!in->images[LT2_IMAGE_FULL_GUIDES] ||
				!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_GUIDES]))))
			return;
	}
	memset(&wet_own, 0, sizeof(wet_own));
	memcpy(wet_own.rect, frame->full_rectangle, sizeof(wet_own.rect));
	memcpy(wet_own.corners, pass->corners, sizeof(wet_own.corners));
	wet_own.flags[0] = pt_native_gbuf ? (1u | (xgpu_vulkan_lt2_pt_native_flags() << 1)) : 0u;
	wet_groups[0] = (uint32_t)(frame->full_rectangle[2] - frame->full_rectangle[0] + 7) / 8u;
	wet_groups[1] = (uint32_t)(frame->full_rectangle[3] - frame->full_rectangle[1] + 7) / 8u;
	wet_groups[2] = 1u;
	(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_weather_wet_albedo.comp", wet_groups, &wet_own,
		sizeof(wet_own), wet_written, pt_native_gbuf ? 3 : 1);
}

static void lt2_pbr_blood_apply(struct xgpu_vulkan_lt2_frame *frame, const struct xgpu_world_ao_pass *pass,
	int pt_native_gbuf)
{
	struct
	{
		int32_t rect[4];
		int32_t corners[4];
		uint32_t flags[4];
	} blood_own;
	uint32_t blood_groups[3];
	int blood_written[4] = {
		LT2_IMAGE_FULL_DIFFUSE_ALBEDO,
		LT2_IMAGE_FULL_EMISSION,
		LT2_IMAGE_FULL_INPUTS,
		LT2_IMAGE_FULL_GUIDES
	};
	uint32_t count;
	struct lt2_internal *in;
	int have_em;

	count = xgpu_vulkan_lt2_blood_decals_bind(frame);
	if (count == 0u)
		return;
	in = frame->internal;
	if (!in || !in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] ||
		!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO]) ||
		(pt_native_gbuf && (!in->images[LT2_IMAGE_FULL_INPUTS] ||
			!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_INPUTS]) ||
			!in->images[LT2_IMAGE_FULL_GUIDES] ||
			!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_GUIDES]))))
		return;
	have_em = in->images[LT2_IMAGE_FULL_EMISSION] &&
		xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_EMISSION]);
	{
		int have_guides = !pt_native_gbuf && in->images[LT2_IMAGE_FULL_GUIDES] &&
			xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_GUIDES]);

		memset(&blood_own, 0, sizeof(blood_own));
		memcpy(blood_own.rect, frame->full_rectangle, sizeof(blood_own.rect));
		memcpy(blood_own.corners, pass->corners, sizeof(blood_own.corners));
		blood_own.flags[0] = (pt_native_gbuf ? (1u | (xgpu_vulkan_lt2_pt_native_flags() << 1)) : 0u) |
			(have_em ? 16u : 0u) | (have_guides ? 32u : 0u);
		blood_own.flags[1] = count;
		blood_groups[0] = (uint32_t)(frame->full_rectangle[2] - frame->full_rectangle[0] + 7) / 8u;
		blood_groups[1] = (uint32_t)(frame->full_rectangle[3] - frame->full_rectangle[1] + 7) / 8u;
		blood_groups[2] = 1u;
		if (pt_native_gbuf)
		{
			if (have_em)
				(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_pbr_blood.comp", blood_groups, &blood_own,
					sizeof(blood_own), blood_written, 4);
			else
			{
				int w3[3] = { LT2_IMAGE_FULL_DIFFUSE_ALBEDO, LT2_IMAGE_FULL_INPUTS, LT2_IMAGE_FULL_GUIDES };
				(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_pbr_blood.comp", blood_groups, &blood_own,
					sizeof(blood_own), w3, 3);
			}
		}
		else
		{
			int w_non[3];
			int wc = 0;

			w_non[wc++] = LT2_IMAGE_FULL_DIFFUSE_ALBEDO;
			if (have_em)
				w_non[wc++] = LT2_IMAGE_FULL_EMISSION;
			if (have_guides)
				w_non[wc++] = LT2_IMAGE_FULL_GUIDES;
			(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_pbr_blood.comp", blood_groups, &blood_own,
				sizeof(blood_own), w_non, wc);
		}
	}
}

static void lt2_record_pt_async_post(VkCommandBuffer acmd, VkDescriptorSet sets[2], uint32_t dynamic)
{
	if (pt.sharc_async_pending)
	{
		int k_sharc = lt2_kernel_index("lt2_pt_sharc_resolve.comp", 1);

		if (k_sharc >= 0)
		{
			lt2.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k_sharc].pipeline);
			lt2.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
			lt2.vkCmdPushConstants(acmd, lt2.pipeline_layout, lt2.push_stages, 0,
				(uint32_t)sizeof(pt.sharc_async_params), pt.sharc_async_params);
			lt2.vkCmdDispatch(acmd, 262144u / 64u, 1u, 1u);
		}
		pt.sharc_async_pending = 0;
	}
	if (pt.regir_async_pending)
	{
		int k_regir = lt2_kernel_index("lt2_pt_regir_build.comp", 1);

		if (k_regir >= 0)
		{
			lt2.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k_regir].pipeline);
			lt2.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
			lt2.vkCmdPushConstants(acmd, lt2.pipeline_layout, lt2.push_stages, 0,
				(uint32_t)sizeof(pt.regir_async_own), pt.regir_async_own);
			lt2.vkCmdDispatch(acmd, (4096u * 64u) / 64u, 1u, 1u);
			pt.regir_async_in_flight = 1;
		}
		pt.regir_async_pending = 0;
	}
}

uint64_t xgpu_vulkan_lt2_dispatch_air_async(struct xgpu_vulkan_lt2_frame *frame,
	const char *mark_kernel, const char *carry_kernel, const char *air_kernel, int buffer_slot,
	const uint32_t mark_groups[3], const void *mark_own, size_t mark_own_bytes,
	const void *air_own, size_t air_own_bytes)
{
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	struct xgpu_vulkan_buffer *air_buf;
	VkBuffer air_buf_handle;
	int k_mark, k_carry = -1, k_air;
	VkDescriptorSet sets[2];
	struct lt2_async_set_ref set_ref;
	VkCommandBuffer acmd;
	VkMemoryBarrier barrier;
	uint64_t g_serial, async_serial;
	uint32_t dynamic;

	if (!xgpu_vulkan_async_images_available() || !internal || !lt2_make() ||
		mark_own_bytes > LT2_OWN_BYTES || air_own_bytes > LT2_OWN_BYTES ||
		buffer_slot < 0 || buffer_slot >= LT2_BUFFERS)
		return 0;
	air_buf = internal->buffers[buffer_slot];
	if (!air_buf || !(air_buf_handle = xgpu_vulkan_buffer_handle(air_buf)))
		return 0;
	k_mark = lt2_kernel_index(mark_kernel, 1);
	if (carry_kernel && carry_kernel[0])
		k_carry = lt2_kernel_index(carry_kernel, 1);
	k_air = lt2_kernel_index(air_kernel, 1);
	if (k_mark < 0 || k_air < 0 || (carry_kernel && carry_kernel[0] && k_carry < 0))
		return 0;
	/* Flush prior graphics work (lights upload, GPU grid, lamp grid, new air image/buffer
	 * init transitions) so the async queue waits on a submitted graphics serial. */
	lt2_section_close();
	g_serial = xgpu_vulkan_fence();
	if (!lt2_ensure_uniforms(frame))
		return 0;
	sets[0] = lt2_set_ex(frame, &set_ref);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		lt2_async_set_release(&set_ref, xgpu_vulkan_serial());
		return 0;
	}
	acmd = xgpu_vulkan_async_compute_begin();
	if (!acmd)
	{
		lt2_async_set_release(&set_ref, xgpu_vulkan_serial());
		return 0;
	}
	dynamic = (uint32_t)internal->uniforms.offset;
	/* Chain timeline semaphore wait (COMPUTE_SHADER_BIT) to TRANSFER_BIT before vkCmdFillBuffer. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = 0;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	lt2.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
	/* Disjoint fills for 12-word header {0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0} (zero WAW overlap). */
	lt2.vkCmdFillBuffer(acmd, air_buf_handle, 0, 4, 0);
	lt2.vkCmdFillBuffer(acmd, air_buf_handle, 4, 8, 1);
	lt2.vkCmdFillBuffer(acmd, air_buf_handle, 12, 16, 0);
	lt2.vkCmdFillBuffer(acmd, air_buf_handle, 28, 8, 1);
	lt2.vkCmdFillBuffer(acmd, air_buf_handle, 36, 12, 0);
	/* TRANSFER_WRITE -> COMPUTE_SHADER read/write */
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	lt2.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
	/* Dispatch 1: lt2_lights_air_mark.comp */
	lt2.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k_mark].pipeline);
	lt2.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
	if (mark_own && mark_own_bytes)
		lt2.vkCmdPushConstants(acmd, lt2.pipeline_layout, lt2.push_stages, 0,
			(uint32_t)mark_own_bytes, mark_own);
	lt2.vkCmdDispatch(acmd, mark_groups[0] ? mark_groups[0] : 1u, mark_groups[1] ? mark_groups[1] : 1u,
		mark_groups[2] ? mark_groups[2] : 1u);
	/* COMPUTE_SHADER write -> COMPUTE_SHADER + DRAW_INDIRECT read/write */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
		VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
	lt2.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
	/* Optional Dispatch 2a: zero-rayQueryEXT lt2_lights_air_carry.comp (indirect offset 0) */
	if (k_carry >= 0)
	{
		lt2.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k_carry].pipeline);
		lt2.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
		if (air_own && air_own_bytes)
			lt2.vkCmdPushConstants(acmd, lt2.pipeline_layout, lt2.push_stages, 0,
				(uint32_t)air_own_bytes, air_own);
		lt2.vkCmdDispatchIndirect(acmd, air_buf_handle, 0);
		lt2.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
	}
	/* Dispatch 2b: specialized lt2_lights_air.comp (indirect offset 24 when split, else 0) */
	lt2.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k_air].pipeline);
	lt2.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
	if (air_own && air_own_bytes)
		lt2.vkCmdPushConstants(acmd, lt2.pipeline_layout, lt2.push_stages, 0,
			(uint32_t)air_own_bytes, air_own);
	lt2.vkCmdDispatchIndirect(acmd, air_buf_handle, k_carry >= 0 ? 24u : 0u);
	/* Execution barrier before lt2_record_pt_async_post so lt2_pt_regir_build.comp never
	 * overwrites pt.regir while lt2_lights_air.comp is reading it. */
	if (pt.regir_async_pending)
	{
		barrier.srcAccessMask = 0;
		barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		lt2.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
	}
	/* Wave 63C: Batch steady-state sharc_resolve + next-frame regir_build into the same
	 * async command buffer. */
	lt2_record_pt_async_post(acmd, sets, dynamic);
	xgpu_vulkan_lt2_effects_used(frame->effects);
	async_serial = xgpu_vulkan_async_compute_submit(acmd, g_serial);
	if (!async_serial)
	{
		lt2_async_set_release(&set_ref, xgpu_vulkan_serial());
		pt.regir_async_in_flight = 0;
		return 0;
	}
	lt2.air_async_serial = async_serial;
	lt2.air_async_has_air = 1;
	lt2.air_async_set = set_ref;
	lt2_async_log_once();
	return async_serial;
}

void xgpu_vulkan_lt2_air_async_kick(void)
{
	if (lt2_air_kept_valid)
	{
		lt2_air_kept_valid = 0;
		xgpu_vulkan_lt2_lights_air_kick_dlss(&lt2_air_kept);
	}
}

void xgpu_vulkan_lt2_air_async_wait_prepass(void)
{
	/* Wave 70: Only wait at PREPASS_BEGIN when the async batch touched prepass images
	 * (lt2_lights_air). Buffer-only batches (sharc_resolve + next-frame regir_build)
	 * touch zero prepass targets and overlap the entire raster G-buffer prepass + AS build! */
	if (!lt2.air_async_serial || !lt2.air_async_has_air)
		return;
	xgpu_vulkan_async_compute_wait_main(lt2.air_async_serial,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
		VK_PIPELINE_STAGE_TRANSFER_BIT);
	lt2_async_set_release(&lt2.air_async_set, xgpu_vulkan_serial());
	lt2.air_async_serial = 0;
	lt2.air_async_has_air = 0;
	if (pt.regir_async_in_flight)
	{
		pt.regir_async_ready = 1;
		pt.regir_async_in_flight = 0;
	}
}

void xgpu_vulkan_lt2_air_async_wait(void)
{
	if (!lt2.air_async_serial)
	{
		pt.regir_async_in_flight = 0;
		return;
	}
	xgpu_vulkan_async_compute_wait_main(lt2.air_async_serial,
		lt2.air_async_has_air ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
	lt2_async_set_release(&lt2.air_async_set, xgpu_vulkan_serial());
	lt2.air_async_serial = 0;
	lt2.air_async_has_air = 0;
	if (pt.regir_async_in_flight)
	{
		pt.regir_async_ready = 1;
		pt.regir_async_in_flight = 0;
	}
}

void xgpu_vulkan_lt2_air_async_cancel(void)
{
	/* Cancel ONLY un-kicked pending async snapshots (e.g. menu/native transitions);
	 * never wipe pt.regir_async_in_flight or pt.regir_async_ready, because PREPASS_BEGIN
	 * calls cancel() right before wait() on every frame to drop un-kicked work while
	 * still awaiting and harvesting the already-kicked prior frame's async compute! */
	pt.sharc_async_pending = 0;
	pt.regir_async_pending = 0;
	if (!lt2_air_kept_valid)
		return;
	lt2_air_kept_valid = 0;
	xgpu_vulkan_lt2_lights_air_cancel_dlss();
}

void xgpu_vulkan_lt2_upscaler_seen(void)
{
	lt2.upscaler_recent = 4;
}

#define SER_HIT_MESHES 4096u

static int lt2_ser_ensure(void)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	VkShaderModule m_rgen, m_miss, m_rahit, m_bsp, m_model;
	VkPipelineShaderStageCreateInfo stages[5];
	VkRayTracingShaderGroupCreateInfoKHR groups[4];
	VkRayTracingPipelineCreateInfoKHR info;
	uint32_t handle_size = 0, base_align = 0, handle_align = 0;
	uint32_t rgen_size, miss_size, hit_stride, hit_size, sbt_total, m;
	uint8_t handles[4 * 64];
	void *sbt_mapped = NULL, *ind_mapped = NULL;
	uint32_t init_cmd[4] = { 0u, 1u, 1u, 0u };

	if (lt2.ser_ready)
		return 1;
	if (lt2.ser_tried || !(lt2.push_stages & VK_SHADER_STAGE_RAYGEN_BIT_KHR) || !lt2.vkCreateRayTracingPipelinesKHR)
		return 0;
	lt2.ser_tried = 1;
	xgpu_vulkan_rt_pipeline_properties(&handle_size, &base_align, &handle_align);
	if (!handle_size || !base_align || !handle_align || handle_size > 64u)
		return 0;
	m_rgen = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bounce.rgen");
	m_miss = xgpu_vulkan_lt2_kernel("lt2_pt_ser_miss.rmiss");
	m_rahit = xgpu_vulkan_lt2_kernel("lt2_pt_ser_anyhit.rahit");
	m_bsp = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp.rchit");
	m_model = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model.rchit");
	if (!m_rgen || !m_miss || !m_rahit || !m_bsp || !m_model)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: missing multi-stage SER shader modules");
		return 0;
	}
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
	stages[0].module = m_rgen;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_MISS_BIT_KHR;
	stages[1].module = m_miss;
	stages[1].pName = "main";
	stages[2].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[2].stage = VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
	stages[2].module = m_rahit;
	stages[2].pName = "main";
	stages[3].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[3].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
	stages[3].module = m_bsp;
	stages[3].pName = "main";
	stages[4].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[4].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
	stages[4].module = m_model;
	stages[4].pName = "main";

	memset(groups, 0, sizeof(groups));
	for (m = 0; m < 4; m++)
	{
		groups[m].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
		groups[m].generalShader = VK_SHADER_UNUSED_KHR;
		groups[m].closestHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].anyHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].intersectionShader = VK_SHADER_UNUSED_KHR;
	}
	/* Group 0: RayGen; Group 1: Miss; Group 2: BSP HitGroup; Group 3: Model HitGroup */
	groups[0].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
	groups[0].generalShader = 0;
	groups[1].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
	groups[1].generalShader = 1;
	groups[2].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
	groups[2].closestHitShader = 3;
	groups[2].anyHitShader = 2;
	groups[3].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
	groups[3].closestHitShader = 4;
	groups[3].anyHitShader = 2;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
	info.stageCount = 5;
	info.pStages = stages;
	info.groupCount = 4;
	info.pGroups = groups;
	info.maxPipelineRayRecursionDepth = 1;
	info.layout = lt2.pipeline_layout;
	if (lt2.vkCreateRayTracingPipelinesKHR(lt2.device, VK_NULL_HANDLE, lt2.cache, 1, &info, NULL,
		&lt2.ser_pipeline) != VK_SUCCESS || !lt2.ser_pipeline)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: multi-stage SER RT pipeline creation failed; using compute wavefront");
		lt2.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	if (lt2.vkGetRayTracingShaderGroupHandlesKHR(lt2.device, lt2.ser_pipeline, 0, 4, 4u * handle_size, handles) !=
		VK_SUCCESS)
	{
		if (lt2.vkDestroyPipeline)
			lt2.vkDestroyPipeline(lt2.device, lt2.ser_pipeline, NULL);
		lt2.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	rgen_size = (handle_size + base_align - 1u) & ~(base_align - 1u);
	miss_size = (handle_size + base_align - 1u) & ~(base_align - 1u);
	hit_stride = ((handle_size + 4u) + handle_align - 1u) & ~(handle_align - 1u);
	hit_size = SER_HIT_MESHES * hit_stride;
	sbt_total = rgen_size + miss_size + hit_size;
	if (!xgpu_vulkan_device_addr_buffer_create(sbt_total,
		VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1,
		&lt2.ser_sbt_buf, &lt2.ser_sbt_mem, &lt2.ser_sbt_addr, &sbt_mapped) || !sbt_mapped)
	{
		if (lt2.vkDestroyPipeline)
			lt2.vkDestroyPipeline(lt2.device, lt2.ser_pipeline, NULL);
		lt2.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	memset(sbt_mapped, 0, sbt_total);
	/* Region 0: RayGen */
	memcpy((uint8_t *)sbt_mapped, handles + 0u * handle_size, handle_size);
	/* Region 1: Miss */
	memcpy((uint8_t *)sbt_mapped + rgen_size, handles + 1u * handle_size, handle_size);
	/* Region 2: 4096-entry Hit SBT (default Model HitGroup + inline uint32_t mesh record) */
	memcpy(lt2.ser_bsp_handle, handles + 2u * handle_size, handle_size);
	memcpy(lt2.ser_model_handle, handles + 3u * handle_size, handle_size);
	lt2.ser_hit_mapped = (uint8_t *)sbt_mapped + rgen_size + miss_size;
	lt2.ser_handle_size = handle_size;
	lt2.ser_hit_stride = hit_stride;
	lt2.ser_hit_offset = rgen_size + miss_size;
	lt2.ser_bsp_mesh = UINT32_MAX;
	for (m = 0; m < SER_HIT_MESHES; m++)
	{
		uint8_t *slot = lt2.ser_hit_mapped + m * hit_stride;
		memcpy(slot, lt2.ser_model_handle, handle_size);
		memcpy(slot + handle_size, &m, sizeof(uint32_t));
	}
	lt2.ser_rgen_sbt.deviceAddress = lt2.ser_sbt_addr;
	lt2.ser_rgen_sbt.stride = rgen_size;
	lt2.ser_rgen_sbt.size = rgen_size;
	lt2.ser_miss_sbt.deviceAddress = lt2.ser_sbt_addr + rgen_size;
	lt2.ser_miss_sbt.stride = miss_size;
	lt2.ser_miss_sbt.size = miss_size;
	lt2.ser_hit_sbt.deviceAddress = lt2.ser_sbt_addr + rgen_size + miss_size;
	lt2.ser_hit_sbt.stride = hit_stride;
	lt2.ser_hit_sbt.size = hit_size;
	if (!xgpu_vulkan_device_addr_buffer_create(16u,
		VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1,
		&lt2.ser_indirect_buf, &lt2.ser_indirect_mem, &lt2.ser_indirect_addr, &ind_mapped) || !ind_mapped)
	{
		xgpu_vulkan_device_addr_buffer_destroy(lt2.ser_sbt_buf, lt2.ser_sbt_mem);
		lt2.ser_sbt_buf = VK_NULL_HANDLE;
		lt2.ser_sbt_mem = VK_NULL_HANDLE;
		lt2.ser_hit_mapped = NULL;
		if (lt2.vkDestroyPipeline)
			lt2.vkDestroyPipeline(lt2.device, lt2.ser_pipeline, NULL);
		lt2.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	memcpy(ind_mapped, init_cmd, sizeof(init_cmd));
	lt2.ser_ready = 1;
	host_logf(HOST_LOG_INFO, "vulkan: lt2: Multi-stage Hardware SER pipeline active (rgen+rahit+bsp/model.rchit, hit stride %u)",
		hit_stride);
	return 1;
#else
	return 0;
#endif
}

static int lt2_dispatch_ser_bounce(struct xgpu_vulkan_lt2_frame *frame, int counts_slot,
	const void *own, size_t own_bytes)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	struct xgpu_vulkan_buffer *counts_buf;
	VkBuffer counts_handle;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkBufferCopy copy;
	VkMemoryBarrier mb;
	VkStridedDeviceAddressRegionKHR empty_sbt;
	uint32_t dynamic, bsp_mesh;

	if (!internal || !lt2_ser_ensure() || counts_slot < 0 || counts_slot >= LT2_BUFFERS ||
		own_bytes > LT2_OWN_BYTES)
		return 0;
	counts_buf = internal->buffers[counts_slot];
	if (!counts_buf || !(counts_handle = xgpu_vulkan_buffer_handle(counts_buf)))
		return 0;
	if (internal->uniforms_ok && !lt2_ensure_uniforms(frame))
		return 0;
	sets[0] = lt2_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
		return 0;
	commands = lt2_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	lt2.section_kernel = "lt2_pt_ser_bounce.rgen";
	/* Keep the Hit SBT's single BSP mesh entry pointed at BSP HitGroup (Group 2)
	 * in-stream via staging copy (zero synchronous xgpu_vulkan_wait stall on BSP switch). */
	bsp_mesh = (frame->common && xgpu_vulkan_lt2_bake_lattice())
		? (frame->common->lane[LT2_LANE_STILL][2] & (SER_HIT_MESHES - 1u)) : UINT32_MAX;
	if (bsp_mesh < SER_HIT_MESHES && bsp_mesh != lt2.ser_bsp_mesh && lt2.ser_sbt_buf)
	{
		struct xgpu_vulkan_range sbt_stage;
		uint32_t copies_n = (lt2.ser_bsp_mesh < SER_HIT_MESHES) ? 2u : 1u;
		uint8_t *dst_stage = xgpu_vulkan_upload(copies_n * lt2.ser_handle_size, 16u, &sbt_stage);

		if (dst_stage)
		{
			VkBufferCopy sbt_copies[2];
			uint32_t ci = 0;

			if (lt2.ser_bsp_mesh < SER_HIT_MESHES)
			{
				memcpy(dst_stage, lt2.ser_model_handle, lt2.ser_handle_size);
				sbt_copies[ci].srcOffset = sbt_stage.offset;
				sbt_copies[ci].dstOffset = lt2.ser_hit_offset + lt2.ser_bsp_mesh * lt2.ser_hit_stride;
				sbt_copies[ci].size = lt2.ser_handle_size;
				ci++;
			}
			memcpy(dst_stage + ci * lt2.ser_handle_size, lt2.ser_bsp_handle, lt2.ser_handle_size);
			sbt_copies[ci].srcOffset = sbt_stage.offset + ci * lt2.ser_handle_size;
			sbt_copies[ci].dstOffset = lt2.ser_hit_offset + bsp_mesh * lt2.ser_hit_stride;
			sbt_copies[ci].size = lt2.ser_handle_size;
			ci++;
			lt2.vkCmdCopyBuffer(commands, sbt_stage.buffer, lt2.ser_sbt_buf, ci, sbt_copies);
			lt2.ser_bsp_mesh = bsp_mesh;
		}
	}
	xgpu_vulkan_lt2_effects_used(frame->effects);
	copy.srcOffset = 12;
	copy.dstOffset = 0;
	copy.size = 4;
	lt2.vkCmdCopyBuffer(commands, counts_handle, lt2.ser_indirect_buf, 1, &copy);
	memset(&mb, 0, sizeof(mb));
	mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
	lt2.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		0, 1, &mb, 0, NULL, 0, NULL);
	dynamic = (uint32_t)internal->uniforms.offset;
	memset(&empty_sbt, 0, sizeof(empty_sbt));
	xgpu_vulkan_work_timed(commands, "lt2_pt_ser_bounce.rgen", 0);
	lt2.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2.ser_pipeline);
	lt2.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2.pipeline_layout,
		0, 2, sets, 1, &dynamic);
	if (own && own_bytes)
		lt2.vkCmdPushConstants(commands, lt2.pipeline_layout, lt2.push_stages, 0, (uint32_t)own_bytes, own);
	lt2.vkCmdTraceRaysIndirectKHR(commands, &lt2.ser_rgen_sbt, &lt2.ser_miss_sbt, &lt2.ser_hit_sbt, &empty_sbt,
		lt2.ser_indirect_addr);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	lt2.bound_valid = 0;
	lt2.pending_src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
	lt2.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
	return 1;
#else
	(void)frame;
	(void)counts_slot;
	(void)own;
	(void)own_bytes;
	return 0;
#endif
}

static int lt2_dispatch_any(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count,
	uint32_t flags)
{
	struct lt2_internal *internal = frame->internal;
	int k = lt2_kernel_index(kernel, 1), w, dispatched = 0;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkPipelineStageFlags dst_stages;
	VkAccessFlags dst_access;
	uint32_t dynamic;

	if (k < 0 || !internal || own_bytes > LT2_OWN_BYTES)
		return 0;
	/* Re-upload frame->common into the current submission's transient ring whenever
	 * a submission boundary (e.g. DLSS-RR or an upload flush) happened since the last
	 * upload so post-RR dispatches never read a stale ring offset. */
	if (internal->uniforms_ok && !lt2_ensure_uniforms(frame))
		return 0;
	/* (a slot it writes whose image is no storage image: its writes go to
	the stand-in, lost; said once a slot, as an AMD GPU's black world was
	not: its images made without storage, xgpu_vulkan.h's
	XGPU_VULKAN_USAGE_COMPUTE) */
	for (w = 0; written && w < written_count; w++)
	{
		int slot = written[w];

		if (slot >= 0 && slot < LT2_IMAGES && internal->images[slot] &&
			!xgpu_vulkan_image_storage(internal->images[slot]) &&
			!(lt2.said_unwritable[slot / 32] & (1u << (slot % 32))))
		{
			lt2.said_unwritable[slot / 32] |= 1u << (slot % 32);
			host_logf(HOST_LOG_WARN, "vulkan: lt2: %s writes slot %d, whose image is no storage image: its writes lost",
				kernel, slot);
		}
	}
	sets[0] = lt2_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
		return 0;
	dst_stages = groups ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT :
		(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
	dst_access = groups ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) :
		(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
	commands = lt2_section(frame, dst_stages, dst_access, flags);
	lt2.section_kernel = kernel;
	/* (the effects' structure in the set: its slot read by this submission) */
	xgpu_vulkan_lt2_effects_used(frame->effects);
	dynamic = (uint32_t)internal->uniforms.offset;
	xgpu_vulkan_work_timed(commands, kernel, 0);
	lt2.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k].pipeline);
	if (!lt2.bound_valid || lt2.bound_set0 != sets[0] || lt2.bound_set1 != sets[1] || lt2.bound_dynamic != dynamic)
	{
		lt2.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
		lt2.bound_set0 = sets[0];
		lt2.bound_set1 = sets[1];
		lt2.bound_dynamic = dynamic;
		lt2.bound_valid = 1;
	}
	if (own && own_bytes)
		lt2.vkCmdPushConstants(commands, lt2.pipeline_layout, lt2.push_stages, 0, (uint32_t)own_bytes, own);
	if (groups)
	{
		lt2.vkCmdDispatch(commands, groups[0] ? groups[0] : 1, groups[1] ? groups[1] : 1, groups[2] ? groups[2] : 1);
		dispatched = 1;
	}
	else
	{
		struct xgpu_vulkan_buffer *buffer = buffer_slot >= 0 && buffer_slot < LT2_BUFFERS ?
			internal->buffers[buffer_slot] : NULL;

		if (buffer)
		{
			lt2.vkCmdDispatchIndirect(commands, xgpu_vulkan_buffer_handle(buffer), offset);
			dispatched = 1;
		}
	}
	if (dispatched)
	{
		lt2.pending_src_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		lt2.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
	}
	xgpu_vulkan_work_timed(commands, NULL, 1);
	return 1;
}

int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	const void *own, size_t own_bytes, const int *written, int written_count)
{
	return groups && lt2_dispatch_any(frame, kernel, groups, -1, 0, own, own_bytes, written, written_count, 0u);
}

int xgpu_vulkan_lt2_dispatch_indirect(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, int buffer_slot,
	uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	return lt2_dispatch_any(frame, kernel, NULL, buffer_slot, offset, own, own_bytes, written, written_count, 0u);
}

int xgpu_vulkan_lt2_dispatch_nobarrier(struct xgpu_vulkan_lt2_frame *frame, const char *kernel,
	const uint32_t groups[3], const void *own, size_t own_bytes, const int *written, int written_count)
{
	return groups && lt2_dispatch_any(frame, kernel, groups, -1, 0, own, own_bytes, written, written_count,
		LT2_DISPATCH_NO_BARRIER);
}

int xgpu_vulkan_lt2_dispatch_indirect_nobarrier(struct xgpu_vulkan_lt2_frame *frame, const char *kernel,
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	return lt2_dispatch_any(frame, kernel, NULL, buffer_slot, offset, own, own_bytes, written, written_count,
		LT2_DISPATCH_NO_BARRIER);
}

static int lt2_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value, const char *timer)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_buffer *buffer = internal && buffer_slot >= 0 && buffer_slot < LT2_BUFFERS ?
		internal->buffers[buffer_slot] : NULL;
	VkBuffer handle;
	VkCommandBuffer commands;

	if (!buffer || !lt2_make() || !(handle = xgpu_vulkan_buffer_handle(buffer)))
		return 0;
	/* (in the frame's piece, its barrier before the work after it) */
	commands = lt2_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	if (!commands)
		return 0;
	lt2.section_kernel = timer ? timer : "a buffer's fill";
	if (timer)
		xgpu_vulkan_work_timed(commands, timer, 0);
	lt2.vkCmdFillBuffer(commands, handle, offset, size ? size : VK_WHOLE_SIZE, value);
	lt2.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	if (timer)
		xgpu_vulkan_work_timed(commands, NULL, 1);
	return 1;
}

void xgpu_vulkan_lt2_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value)
{
	(void)lt2_fill(frame, buffer_slot, offset, size, value, NULL);
}

int xgpu_vulkan_lt2_copy(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	struct xgpu_vulkan_buffer *to, uint32_t size)
{
	VkCommandBuffer commands;
	VkBufferCopy copy;

	if (!from || !to || !size || !lt2_make())
		return 0;
	/* (in the frame's piece, its barrier before the work after it) */
	commands = lt2_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	lt2.section_kernel = "a buffer's copy";
	memset(&copy, 0, sizeof(copy));
	copy.size = size;
	lt2.vkCmdCopyBuffer(commands, xgpu_vulkan_buffer_handle(from), xgpu_vulkan_buffer_handle(to), 1, &copy);
	lt2.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	return 1;
}

int xgpu_vulkan_lt2_buffer_write(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *buffer,
	uint32_t offset, const void *bytes, uint32_t size)
{
	struct xgpu_vulkan_range range;
	VkCommandBuffer commands;
	VkBufferCopy copy;
	VkBuffer dst;
	void *staging;

	if (!size)
		return 1;
	if (!frame || !buffer || !bytes || !lt2_make() || !(dst = xgpu_vulkan_buffer_handle(buffer)))
		return 0;
	staging = xgpu_vulkan_upload(size, 16u, &range);
	if (!staging)
		return 0;
	memcpy(staging, bytes, size);
	commands = lt2_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	if (!commands)
		return 0;
	lt2.section_kernel = "a buffer's upload";
	copy.srcOffset = range.offset;
	copy.dstOffset = offset;
	copy.size = size;
	lt2.vkCmdCopyBuffer(commands, range.buffer, dst, 1, &copy);
	lt2.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	return 1;
}

/* the eye's exposure buffer (lt/lt2_final.comp's LT2_EXPOSURE_BINS: 2
parities x 64 bins x 2 words, then the exposure) */
#define LT2_EXPOSURE_BYTES ((2u * 64u * 2u + 4u) * 4u)

/* ---------- the frame */

void xgpu_vulkan_lt2_prepare(void)
{
	int pt_on, sources_only, rr_capable;

	if (!xgpu_vulkan_lt2_on())
		return;
	/* (the kernels asked for below made together on threads: lt2_prepare_batch;
	the batch before's done first) */
	(void)lt2_prepare_batch_finish(1);
	lt2_prepare_batch.batching = 1;
	lt2_prepare_batch.count = 0;
	pt_on = xgpu_vulkan_pt_on();
	sources_only = xgpu_vulkan_pt_sources_only();
	rr_capable = pt.rr && xgpu_vulkan_dlss_rr_available();
	/* Initialize hardware SER before pt_registry_prepare() so SER-bypassed compute
	   bounce shaders (shade_model x4, shade_bsp x4, trace_posfetch) are not compiled. */
	if (pt_on && pt.wavefront && lt2_make())
		(void)lt2_ser_ensure();
	pt_registry_prepare(pt_on, pt.wavefront, rr_capable, xgpu_vulkan_prefer_wave32(),
		pt.ray_sort_on, pt.fused_di_on, pt.restir_gi_on || pt.restir_spec_on, pt.sharc_on,
		sources_only, lt2.ser_ready);
	if (pt_on && !pt.wavefront)
	{
		if (pt.feedback_mode)
		{
			xgpu_vulkan_lt2_kernel_prepare("lt2_pt_feedback_tiles.comp");
			xgpu_vulkan_lt2_kernel_prepare("lt2_pt_feedback.comp");
			if (rr_capable)
				xgpu_vulkan_lt2_kernel_prepare("lt2_pt_rr_feedback.comp");
		}
		if (pt.secondary_mode)
		{
			xgpu_vulkan_lt2_kernel_prepare("lt2_pt_secondary.comp");
			if (rr_capable)
				xgpu_vulkan_lt2_kernel_prepare("lt2_pt_rr_secondary.comp");
		}
		if (pt.native_width)
		{
			xgpu_vulkan_lt2_kernel_prepare("lt2_pt_native_select.comp");
			xgpu_vulkan_lt2_kernel_prepare("lt2_pt_native_trace.comp");
			xgpu_vulkan_lt2_kernel_prepare("lt2_pt_native_scatter.comp");
			if (rr_capable)
				xgpu_vulkan_lt2_kernel_prepare("lt2_pt_rr_native_trace.comp");
		}
	}
	xgpu_vulkan_lt2_lights_prepare();
	xgpu_vulkan_lt2_volume_prepare();
	xgpu_vulkan_lt2_effects_prepare();
	xgpu_vulkan_lt_sky_atmo_prepare();
	xgpu_vulkan_lt2_vis_prepare();
	xgpu_vulkan_lt2_bake_prepare();
	if (!sources_only)
	{
		xgpu_vulkan_lt2_direct_prepare();
		xgpu_vulkan_lt2_movers_prepare();
		xgpu_vulkan_lt2_reflect_prepare();
	}
	else
		xgpu_vulkan_lt2_reflect_prepare_glass();
	lt2_prepare_batch.batching = 0;
	lt2_prepare_batch_start();
	/* Prepare non-LT2-batch pipelines upfront so gameplay never stalls on first use. */
	if (rr_capable)
		(void)xgpu_vulkan_dlss_rr_prepare();
	xgpu_vulkan_exposure_prepare();
}

/* Source-lit PT traces at the raster resolution. The hybrid lanes use
their own pixel budget. An explicit divisor takes priority for either. */
static int lt2_scale_for(uint32_t width, uint32_t height, int path_traced)
{
	static unsigned seen;
	static int given;
	int scale = 1;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *value = getenv("HALO_LT2_SCALE");

		given = value && *value ? atoi(value) : 0;
		given = given < 0 ? 0 : given > 4 ? 4 : given;
	}
	if (given)
		return given;
	if (path_traced)
		return 1;
	while (scale < 4 && (uint64_t)(width / (uint32_t)scale) * (height / (uint32_t)scale) > LT2_SCALE_PIXELS)
		scale++;
	return scale;
}

/* The model shaders give reflecting guns and scenery a mirror lookup into a
painted cube. Measure each cube's angular blur once when its image arrives,
independently of the lightmap bake. The path evaluates the actual scene with
this roughness at both primary and indirect hits. */
static int pt_model_cubes(struct xgpu_vulkan_lt2_frame *frame)
{
	const int buffer = LT2_BUFFER_OWN_REFLECT + 1;
	int written = LT2_WRITES_BUFFER(buffer);
	const uint32_t groups[3] = { 1, 1, 1 };
	uint32_t slot;

	if (!pt.cube_roughness)
	{
		pt.cube_roughness = xgpu_vulkan_lt2_buffer(2u * XGPU_WORLD_RT_TEXTURES * sizeof(uint32_t));
		if (!pt.cube_roughness)
			return 0;
		xgpu_vulkan_lt2_set_buffer(frame, buffer, pt.cube_roughness);
		xgpu_vulkan_lt2_fill(frame, buffer, 0, 2u * XGPU_WORLD_RT_TEXTURES * sizeof(uint32_t), 0);
		xgpu_vulkan_pt_cubes_set(pt.cube_roughness);
	}
	xgpu_vulkan_lt2_set_buffer(frame, buffer, pt.cube_roughness);
	for (slot = 1; slot < XGPU_WORLD_RT_TEXTURES; slot++)
	{
		uint64_t version = xgpu_vulkan_rt_cube_version(slot);
		uint32_t cube[4] = { slot, 1, 0, 0 };

		if (version == pt.cube_version[slot])
			continue;
		if (!version)
		{
			xgpu_vulkan_lt2_fill(frame, buffer, slot * sizeof(uint32_t), sizeof(uint32_t), 0);
			xgpu_vulkan_lt2_fill(frame, buffer, (XGPU_WORLD_RT_TEXTURES + slot) * sizeof(uint32_t), sizeof(uint32_t), 0);
		}
		else if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_cube_mean.comp", groups, cube, sizeof(cube), &written, 1))
			return 0;
		pt.cube_version[slot] = version;
	}
	return 1;
}

/* a window's corners at the lighting's resolution: the low ones down, the
high ones up, within its size */
static void lt2_scale_corners(const int32_t from[4], int scale, uint32_t width, uint32_t height, int32_t to[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? height : width);
		int32_t low = from[axis] < 0 ? 0 : from[axis] / scale;
		int32_t high = from[axis + 2] < 0 ? 0 : (from[axis + 2] + scale - 1) / scale;

		to[axis] = low > extent ? extent : low;
		to[axis + 2] = high > extent ? extent : high;
	}
}

/* (debug, HALO_LT2_FRAME_SECONDS=<seconds>: lt2's clock steps that many
seconds a frame, not the wall clock's: its frames' seconds and delta and the
auto exposure's adaptation, so that a run at debug.frame_time and a replay of
it draw the same frames whatever their speed: tools/lt2_classic_drift.py's
replay mode. Unset, the wall clock, as players have it) */
static double lt2_step = -1.0, lt2_stepped;

double xgpu_vulkan_lt2_clock(void)
{
	struct timespec now;

	if (lt2_step < 0.0)
	{
		const char *given = getenv("HALO_LT2_FRAME_SECONDS");

		lt2_step = given && atof(given) > 0.0 ? atof(given) : 0.0;
	}
	if (lt2_step > 0.0)
		return lt2_stepped;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

int xgpu_vulkan_lt2_clock_stepped(void)
{
	(void)xgpu_vulkan_lt2_clock();
	return lt2_step > 0.0;
}

/* lt2's frame clock, and whether it is the game's: with
HALO_LT2_FRAME_SECONDS its steps; else the frames' own clock (the stream's
FRAME_END: the sum of the frames' times as the game ran them, debug.frame
_time's where it is fixed, the computer's in play), which a recording
carries, so that the eye's adaptation and the bake's waits go by the time
the frames show, not by when this thread got to them (a picture saved, a
hitch of the renderer's), and a replay draws the frames the game drew,
whatever its own speed; a stream before it, the game's input times
(FRAME_END's too); the wall clock only before the game has ended a frame.
(A frame's own FRAME_END comes after its draws: its time is the last
frame's, a frame behind, as every frame's is) */
static double lt2_seconds(int *game)
{
	uint64_t clock, input;

	*game = 2;
	/* (a step a frame drawn, from one step past nothing) */
	if (xgpu_vulkan_lt2_clock_stepped())
	{
		lt2_stepped += lt2_step;
		return xgpu_vulkan_lt2_clock();
	}
	clock = host_render_stream_frame_clock();
	if (clock)
		return (double)(clock - 1u) * 1.0e-6;
	*game = 1;
	input = host_render_stream_frame_input();
	if (input)
		return (double)input * 1.0e-9;
	*game = 0;
	return xgpu_vulkan_lt2_clock();
}

static int pt_feedback_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	return pt.feedback_valid && generation && generation == pt.feedback_generation && !frame->cut &&
		number == pt.feedback_frame + 1 && pt.feedback_width == frame->full_width &&
		pt.feedback_height == frame->full_height && pt.feedback_scale == frame->scale &&
		!memcmp(pt.feedback_corners, frame->pass->corners, sizeof(pt.feedback_corners)) &&
		!memcmp(pt.feedback_corners, frame->pass->previous_corners, sizeof(pt.feedback_corners)) &&
		!memcmp(pt.feedback_camera, frame->pass->previous, sizeof(pt.feedback_camera));
}

static void pt_feedback_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	pt.feedback_frame = number;
	pt.feedback_generation = generation;
	pt.feedback_width = frame->full_width;
	pt.feedback_height = frame->full_height;
	pt.feedback_scale = frame->scale;
	memcpy(pt.feedback_corners, frame->pass->corners, sizeof(pt.feedback_corners));
	memcpy(pt.feedback_camera, frame->pass->camera, sizeof(pt.feedback_camera));
}

/* One sparse visible-light record per 4x4, four proposals per 16x16.
   The ordered prepass consumes the last frame's records before the current
   trace overwrites them. Rectangle-local coordinates handle partial tiles. */
static int pt_build_feedback(struct xgpu_vulkan_lt2_frame *frame, uint32_t seed, int history)
{
	uint32_t width = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	uint32_t height = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	uint32_t groups[] = { (width + 15) / 16, (height + 15) / 16, 1 };
	uint32_t params[] = { seed, history };
	int write = LT2_IMAGE_PT_FEEDBACK_TILES;

	pt.feedback_samples = xgpu_vulkan_lt2_image(pt.feedback_samples, XGPU_VULKAN_FORMAT_RGBA32_UINT,
		(width + 3) / 4, (height + 3) / 4);
	pt.feedback_tiles = xgpu_vulkan_lt2_image(pt.feedback_tiles, XGPU_VULKAN_FORMAT_RGBA32_UINT, groups[0], groups[1]);
	if (!pt.feedback_samples || !pt.feedback_tiles || !xgpu_vulkan_image_storage(pt.feedback_samples) ||
		!xgpu_vulkan_image_storage(pt.feedback_tiles))
		return 0;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_FEEDBACK_SAMPLES, pt.feedback_samples);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_FEEDBACK_TILES, pt.feedback_tiles);
	return xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_feedback_tiles.comp", groups, params, sizeof(params), &write, 1);
}

/* Each native receiver records a current-frame source pixel. Fresh sources occupy a dense
   work list after the mapping. A 256-wide indirect dispatch fits Vulkan's per-axis limits. */
static int pt_native_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr,
	struct pt_trace_args *args, const int writes[], int write_count)
{
	uint64_t area = (uint64_t)frame->width * frame->height;
	const int slot = LT2_BUFFER_OWN_MOVERS;
	int list = LT2_WRITES_BUFFER(slot);
	int final_writes[2] = { LT2_IMAGE_FINAL, LT2_IMAGE_META };
	const char *trace = rr ? "lt2_pt_rr_native_trace.comp" : "lt2_pt_native_trace.comp";

	if (frame->scale != 1 || !area || area > (UINT32_MAX - 16u) / 8u)
		return 0;
	if (pt.native_pixels < area)
	{
		struct xgpu_vulkan_buffer *queue = xgpu_vulkan_lt2_buffer(16u + (uint32_t)area * 8u);
		if (!queue)
			return 0;
		xgpu_vulkan_lt2_buffer_free(pt.native_queue);
		pt.native_queue = queue;
		pt.native_pixels = (uint32_t)area;
	}
	xgpu_vulkan_lt2_set_buffer(frame, slot, pt.native_queue);
	args->seed[3] |= (uint32_t)pt.native_width << 2;
	return lt2_fill(frame, slot, 0, 16, 0, "PT ray queue clear") &&
		xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_native_select.comp", groups, args, sizeof(*args), &list, 1) &&
		xgpu_vulkan_lt2_dispatch_indirect(frame, trace, slot, 0, args, sizeof(*args), writes, write_count) &&
		xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_native_scatter.comp", groups, args, sizeof(*args), final_writes, 2);
}

/* Each table is 65,536 buckets of four words (lt2_pt_secondary.glsl). The
   previous dispatch reads the same buffer the fill will clear. lt2_section
   orders compute and transfer commands on the graphics queue across frames. */
#define PT_SECONDARY_BYTES (65536u * 4u * sizeof(uint32_t))
static int pt_secondary_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr, int history,
	struct pt_trace_args *args)
{
	const char *kernel = rr ? "lt2_pt_rr_secondary.comp" : "lt2_pt_secondary.comp";
	int writes[] = { LT2_IMAGE_FINAL, LT2_IMAGE_META, LT2_WRITES_BUFFER(LT2_BUFFER_PT_SECONDARY_WRITE) };
	int budget = pt.secondary_mode == PT_SECONDARY_BUDGET;

	if (frame->pass->corners[0] || frame->pass->corners[1] ||
		frame->pass->corners[2] != (int32_t)frame->full_width || frame->pass->corners[3] != (int32_t)frame->full_height)
		return 0;
	if (!budget)
	{
		if (!pt.secondary_read)
			pt.secondary_read = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
		if (!pt.secondary_write)
			pt.secondary_write = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
		if (!pt.secondary_read || !pt.secondary_write)
			return 0;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_READ, pt.secondary_read);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_WRITE, pt.secondary_write);
		if (!lt2_fill(frame, LT2_BUFFER_PT_SECONDARY_WRITE, 0, PT_SECONDARY_BYTES, 0, "PT secondary table clear"))
			return 0;
	}
	args->read[2] = pt.secondary_candidates;
	args->read[3] = budget ? 4 : ((history ? 2 : 0) | (pt.secondary_mode == PT_SECONDARY_GUIDED));
	if (!pt.native_width || pt.samples || !pt_native_trace(frame, groups, rr, args, writes, budget ? 2 : 3))
	{
		if (pt.native_width && !budget && !lt2_fill(frame, LT2_BUFFER_PT_SECONDARY_WRITE, 0, PT_SECONDARY_BYTES, 0, NULL))
			return 0;
		if (!xgpu_vulkan_lt2_dispatch(frame, kernel, groups, args, sizeof(*args), writes, budget ? 2 : 3))
			return 0;
	}
	if (!budget)
	{
		struct xgpu_vulkan_buffer *previous = pt.secondary_read;

		pt.secondary_read = pt.secondary_write;
		pt.secondary_write = previous;
	}
	if (!pt.feedback_logged)
	{
		host_logf(HOST_LOG_INFO, "vulkan: PT secondary BSP emitter proposals %s dispatched, %d candidate(s)",
			budget ? "budget" : pt.secondary_mode == PT_SECONDARY_GUIDED ? "guided" : "control", pt.secondary_candidates);
		pt.feedback_logged = 1;
	}
	return 1;
}

static int pt_frame_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number)
{
	return pt.di_valid && !frame->cut && number == pt.di_frame + 1 && pt.di_width == frame->full_width &&
		pt.di_height == frame->full_height && pt.di_scale == frame->scale &&
		!memcmp(pt.di_corners, frame->pass->corners, sizeof(pt.di_corners)) &&
		!memcmp(pt.di_corners, frame->pass->previous_corners, sizeof(pt.di_corners)) &&
		!memcmp(pt.di_camera, frame->pass->previous, sizeof(pt.di_camera));
}

static int pt_di_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	return pt_frame_continues(frame, number) && generation == pt.di_generation;
}

static void pt_di_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	pt.di_frame = number;
	pt.di_generation = generation;
	pt.di_width = frame->full_width;
	pt.di_height = frame->full_height;
	pt.di_scale = frame->scale;
	memcpy(pt.di_corners, frame->pass->corners, sizeof(pt.di_corners));
	memcpy(pt.di_camera, frame->pass->camera, sizeof(pt.di_camera));
}

/* Each ray produces at most one hit. BSP and model hits grow from opposite
ends of a single six-plane buffer, with one extra model metadata word.
Keep in sync with wf_hit_write in lt2_pt_wf_common.glsl. */
enum
{
	PT_WF_RAY_BYTES = 32,
	PT_WF_HIT_BYTES = 24,
	PT_WF_MODEL_BYTES = 4,
	PT_WF_RESULT_BYTES = 8,
	PT_WF_MAX_RAYS = 0x00ffffff
};

static uint64_t pt_wf_queue_bytes(uint64_t pixels, uint64_t rays, int sorted)
{
	return pixels * 4u + rays * (PT_WF_RAY_BYTES + PT_WF_HIT_BYTES + PT_WF_MODEL_BYTES +
		PT_WF_RESULT_BYTES + (sorted ? 4u : 0u));
}

/* Size for every permitted draw, even a view filled by three-ray surfaces.
A pixel's first ray fits in 24 bits. The largest individual descriptor is
the ray queue. Tile to both limits even when an explicit height was given. */
static uint32_t pt_wf_stripe_height(uint32_t width, uint32_t height, uint32_t spp, int sorted,
	uint32_t requested, uint32_t max_range, uint64_t local_vram)
{
	uint64_t row_rays = (uint64_t)width * spp;
	uint64_t row_bytes = pt_wf_queue_bytes(width, row_rays, sorted);
	uint64_t capacity = max_range / PT_WF_RAY_BYTES;
	uint64_t rows = ((uint64_t)height + 7u) & ~7ull;
	uint64_t budget = local_vram / 12u;

	if (!row_rays || !height)
		return 0;
	if (capacity > PT_WF_MAX_RAYS)
		capacity = PT_WF_MAX_RAYS;
	if (rows > capacity / row_rays)
		rows = capacity / row_rays;
	if (requested)
	{
		if (rows > requested)
			rows = requested;
	}
	else
	{
		/* Bound transient memory to at most 1/12 of local VRAM (capped at 1280 MiB,
		   or 512 MiB if local VRAM is unknown), allowing a single full-frame 4K stripe
		   (~1107 MiB at playable 2-spp cap) on >=16 GiB GPUs so fused resolve stays
		   active at native 4K while safely tiling smaller GPUs and 3-spp reference runs. */
		if (!budget)
			budget = 512ull << 20;
		else if (budget > (1280ull << 20))
			budget = 1280ull << 20;
		if (rows > budget / row_bytes)
			rows = budget / row_bytes;
	}
	return (uint32_t)(rows & ~7ull);
}

static int pt_wf_use_half_res_buf(const struct xgpu_vulkan_lt2_frame *frame, int rr)
{
	uint32_t rect_w, rect_h, spp, stripe_h;

	if (rr || !pt.fused_resolve_on || !pt.unified_di_on || photo_mode.active || pt.reference ||
		frame->scale != 1 || pt.probe_xy || (!pt.restir_gi_on && !pt.restir_spec_on))
		return 0;
	rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	if (!rect_w || !rect_h)
		return 0;
	spp = pt.samples ? (uint32_t)pt.samples : (pt.restir_spec_on ? 2u : 3u);
	stripe_h = pt_wf_stripe_height(rect_w, rect_h, spp, pt.ray_sort_on,
		pt.wf_stripe_explicit ? pt.wf_stripe_rows : 0u, lt2.max_storage_buffer_range, lt2.local_vram);
	return stripe_h >= rect_h;
}

/* Ensure and bind all persistent wavefront PT images. Idempotent when called early in lt2_draw()
 * before the first compute dispatch opens lt2_section(), eliminating mid-frame section reopens. */
static int pt_wavefront_ensure_images(struct xgpu_vulkan_lt2_frame *frame, int rr,
	int *out_fuse_rr, int *out_use_gi, int *out_use_spec, int *out_half_res)
{
	const int img_res_prev = LT2_IMAGE_OWN_DIRECT + 0;
	const int img_res_curr = LT2_IMAGE_OWN_DIRECT + 1;
	const int img_surf_prev = LT2_IMAGE_OWN_DIRECT + 2;
	const int img_surf_curr = LT2_IMAGE_OWN_DIRECT + 3;
	const int img_pt_mat = LT2_IMAGE_OWN_DIRECT + 4;
	const int img_prim_rad = LT2_IMAGE_OWN_DIRECT + 5;
	const int img_pre_transp = LT2_IMAGE_OWN_DIRECT + 6;
	const int img_res_temp = LT2_IMAGE_OWN_DIRECT + 7;
	const int img_half_surf_prev = LT2_IMAGE_OWN_MOVERS + 0;
	const int img_half_surf_curr = LT2_IMAGE_OWN_MOVERS + 1;
	const int img_gi_res_pos_prev = LT2_IMAGE_OWN_MOVERS + 2;
	const int img_indirect_half = LT2_IMAGE_OWN_MOVERS + 3;
	const int img_gi_res_pos_curr = LT2_IMAGE_OWN_MOVERS + 4;
	const int img_spec_res_pos_prev = LT2_IMAGE_OWN_STILL + 4;
	const int img_spec_res_rad_prev = LT2_IMAGE_OWN_STILL + 5;
	const int img_spec_res_pos_curr = LT2_IMAGE_OWN_STILL + 6;
	const int img_spec_res_rad_curr = LT2_IMAGE_OWN_STILL + 7;
	int prev_idx = pt.di_parity, curr_idx = pt.di_parity ^ 1;
	int half_res = pt_wf_use_half_res_buf(frame, rr);
	struct xgpu_vulkan_capabilities caps;
	int rr_checker_di, checker_di, quad_di;
	uint32_t res_w, res_h, di_w, di_h;
	int fuse_rr = 0, use_gi = 0, use_spec = 0, k;

	xgpu_vulkan_capabilities(&caps);
	/* Step 1 quality-first DLSS-RR contract: disable 2x1 checkerboard DI by default on
	 * discrete RT GPUs (caps.pt_recommended) so DLSS 4.5 Transformer receives spatially
	 * independent full-res DI, sun shadows, and bounce rays matching full-res RR guides. */
	rr_checker_di = rr && pt.fused_resolve_on && pt.unified_di_on && pt.checker_di_on && !pt.fused_di_on &&
		!photo_mode.active && !pt.reference && frame->scale == 1 && !pt.probe_xy &&
		xgpu_vulkan_lt2_pt_native_gbuffer() &&
		(pt.rr_checker_di_on > 0 || (pt.rr_checker_di_on < 0 && !caps.pt_recommended));
	checker_di = (half_res || rr_checker_di) && pt.checker_di_on && !pt.fused_di_on;
	quad_di = half_res && checker_di && xgpu_vulkan_lt2_pt_native_gbuffer() &&
		(pt.quad_di_on > 0 || (pt.quad_di_on < 0 && !caps.pt_recommended));
	res_w = half_res ? (frame->width + 1u) / 2u : frame->width;
	res_h = half_res ? (frame->height + 1u) / 2u : frame->height;
	di_w = (checker_di || quad_di) ? (frame->width + 1u) / 2u : frame->width;
	di_h = quad_di ? (frame->height + 1u) / 2u : frame->height;

	if (pt.di_half_res != half_res)
	{
		pt.gi_valid = 0;
		pt.spec_valid = 0;
		pt.di_half_res = half_res;
	}
	if (pt.di_checker != checker_di || pt.di_quad != quad_di)
	{
		pt.di_valid = 0;
		pt.di_checker = checker_di;
		pt.di_quad = quad_di;
	}

	uint8_t di_res_fmt = pt.unified_di_on ?
		XGPU_VULKAN_FORMAT_RG32_UINT : XGPU_VULKAN_FORMAT_RGBA32_UINT;

	uint32_t half_w = (frame->width + 1u) / 2u;
	uint32_t half_h = (frame->height + 1u) / 2u;
	int pt_native_now = (frame->inputs == pt.di_surf[curr_idx] &&
		xgpu_vulkan_lt_guides_image() == pt.wf_mat && pt.di_surf[curr_idx] != NULL);
	int need_gbuf_storage = !pt_native_now || xgpu_vulkan_lt2_rain_active() || xgpu_vulkan_lt2_primary_mode() > 0;
	for (k = 0; k < 2; k++)
	{
		pt.di_res[k] = xgpu_vulkan_lt2_image(pt.di_res[k], di_res_fmt, di_w, di_h);
		pt.di_surf[k] = lt2_pt_gbuf_image(pt.di_surf[k], frame->width, frame->height, 1, need_gbuf_storage);
		if (half_res)
			pt.half_surf[k] = xgpu_vulkan_lt2_image(pt.half_surf[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, half_w, half_h);
		if (!pt.di_res[k] || !pt.di_surf[k] || !xgpu_vulkan_image_storage(pt.di_res[k]) ||
			(need_gbuf_storage && !xgpu_vulkan_image_storage(pt.di_surf[k])) ||
			(half_res && (!pt.half_surf[k] || !xgpu_vulkan_image_storage(pt.half_surf[k]))))
			return 0;
	}
	pt.di_res_temp = xgpu_vulkan_lt2_image(pt.di_res_temp, di_res_fmt, di_w, di_h);
	pt.wf_mat = lt2_pt_gbuf_image(pt.wf_mat, frame->width, frame->height, 0, need_gbuf_storage);
	pt.wf_prim_rad = xgpu_vulkan_lt2_image(pt.wf_prim_rad, XGPU_VULKAN_FORMAT_RG32_UINT, di_w, di_h);
	if (!pt.di_res_temp || !pt.wf_mat || !pt.wf_prim_rad || !xgpu_vulkan_image_storage(pt.di_res_temp) ||
		(need_gbuf_storage && !xgpu_vulkan_image_storage(pt.wf_mat)) || !xgpu_vulkan_image_storage(pt.wf_prim_rad))
		return 0;
	xgpu_vulkan_lt2_set_image(frame, img_res_prev, pt.di_res[prev_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_res_curr, pt.di_res[curr_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_res_temp, pt.di_res_temp);
	xgpu_vulkan_lt2_set_image(frame, img_surf_prev, pt.di_surf[prev_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_surf_curr, pt.di_surf[curr_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_half_surf_prev, half_res ? pt.half_surf[prev_idx] : NULL);
	xgpu_vulkan_lt2_set_image(frame, img_half_surf_curr, half_res ? pt.half_surf[curr_idx] : NULL);
	xgpu_vulkan_lt2_set_image(frame, img_pt_mat, pt.wf_mat);
	xgpu_vulkan_lt2_set_image(frame, img_prim_rad, pt.wf_prim_rad);

	if (rr && frame->scale == 1)
	{
		static const int rr_slots[3] = {
			LT2_IMAGE_PT_RR_NORMAL, LT2_IMAGE_PT_RR_DIFFUSE,
			LT2_IMAGE_PT_RR_SPECULAR
		};
		int ok = 1;

		for (k = 0; k < 3; ++k)
		{
			/* Wave 70: RR_DIFFUSE and RR_SPECULAR store [0,1] albedos -> RGBA8 halves VRAM
			 * (-63 MiB @ 4K) and saves 16-20 B/px bandwidth across di_unified, rr_transfer, and NGX. */
			uint8_t rr_fmt = (k == 0) ? XGPU_VULKAN_FORMAT_RGBA16F : XGPU_VULKAN_FORMAT_RGBA8;

			pt.rr_guides[k] = xgpu_vulkan_lt2_image(pt.rr_guides[k], rr_fmt,
				frame->full_width, frame->full_height);
			if (!pt.rr_guides[k] || !xgpu_vulkan_image_storage(pt.rr_guides[k]))
			{
				ok = 0;
				break;
			}
			xgpu_vulkan_lt2_set_image(frame, rr_slots[k], pt.rr_guides[k]);
		}
		for (k = 0; ok && k < 2; ++k)
		{
			pt.rr_distance[k] = xgpu_vulkan_lt2_image(pt.rr_distance[k], XGPU_VULKAN_FORMAT_R16F,
				frame->full_width, frame->full_height);
			if (!pt.rr_distance[k] || !xgpu_vulkan_image_storage(pt.rr_distance[k]))
				ok = 0;
		}
		if (ok)
		{
			pt.rr_depth = xgpu_vulkan_lt2_image(pt.rr_depth, XGPU_VULKAN_FORMAT_R32F,
				frame->full_width, frame->full_height);
			if (!pt.rr_depth || !xgpu_vulkan_image_storage(pt.rr_depth))
				ok = 0;
		}
		if (ok)
		{
			pt.rr_guides[3] = pt.rr_distance[curr_idx];
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_RR_DISTANCE, pt.rr_distance[curr_idx]);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_RR_DEPTH, pt.rr_depth);
		}
		fuse_rr = ok;
		if (fuse_rr)
		{
			pt.rr_pre_transp = xgpu_vulkan_lt2_image(pt.rr_pre_transp, XGPU_VULKAN_FORMAT_RGBA8,
				frame->full_width, frame->full_height);
			if (pt.rr_pre_transp && xgpu_vulkan_image_storage(pt.rr_pre_transp))
				xgpu_vulkan_lt2_set_image(frame, img_pre_transp, pt.rr_pre_transp);
			else
			{
				pt.rr_pre_transp = NULL;
				xgpu_vulkan_lt2_set_image(frame, img_pre_transp, NULL);
			}
		}
	}
	/* Trace and shade seed CURR in place. Combine reads only its own pixel
	before replacing that seed. PREV stays read-only until the frame ends. */
	if (half_res)
	{
		pt.wf_indirect_half = xgpu_vulkan_lt2_image(pt.wf_indirect_half, XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h);
		if (pt.wf_indirect_half && xgpu_vulkan_image_storage(pt.wf_indirect_half))
			xgpu_vulkan_lt2_set_image(frame, img_indirect_half, pt.wf_indirect_half);
		else
		{
			half_res = 0;
			res_w = frame->width;
			res_h = frame->height;
			pt.gi_valid = 0;
			pt.spec_valid = 0;
			pt.di_half_res = 0;
		}
	}
	if (pt.restir_gi_on && (!rr || pt.restir_gi_explicit))
	{
		int gi_ok = 1;

		for (k = 0; gi_ok && k < 2; k++)
		{
			pt.gi_res_pos[k] = xgpu_vulkan_lt2_image(pt.gi_res_pos[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, res_w, res_h);
			if (!pt.gi_res_pos[k] || !xgpu_vulkan_image_storage(pt.gi_res_pos[k]))
				gi_ok = 0;
		}
		if (gi_ok)
		{
			xgpu_vulkan_lt2_set_image(frame, img_gi_res_pos_prev, pt.gi_res_pos[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_gi_res_pos_curr, pt.gi_res_pos[curr_idx]);
			use_gi = 1;
		}
		else
			pt.gi_valid = 0;
	}
	if (pt.restir_spec_on && (!rr || pt.restir_spec_explicit))
	{
		int spec_ok = 1;

		for (k = 0; spec_ok && k < 2; k++)
		{
			pt.spec_res_pos[k] = xgpu_vulkan_lt2_image(pt.spec_res_pos[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, res_w, res_h);
			pt.spec_res_rad[k] = xgpu_vulkan_lt2_image(pt.spec_res_rad[k], XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h);
			if (!pt.spec_res_pos[k] || !pt.spec_res_rad[k] || !xgpu_vulkan_image_storage(pt.spec_res_pos[k]) ||
				!xgpu_vulkan_image_storage(pt.spec_res_rad[k]))
				spec_ok = 0;
		}
		if (spec_ok)
		{
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_prev, pt.spec_res_pos[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_rad_prev, pt.spec_res_rad[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_curr, pt.spec_res_pos[curr_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_rad_curr, pt.spec_res_rad[curr_idx]);
			use_spec = 1;
		}
		else
			pt.spec_valid = 0;
	}
	if (fuse_rr && !use_spec)
		xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_prev, pt.rr_distance[prev_idx]);
	if (out_fuse_rr)
		*out_fuse_rr = fuse_rr;
	if (out_use_gi)
		*out_use_gi = use_gi;
	if (out_use_spec)
		*out_use_spec = use_spec;
	if (out_half_res)
		*out_half_res = half_res;
	return 1;
}

/* Debug shader overrides write one path record after the counters.
Read only completed submissions. A busy ring drops the probe, never
a render frame. The normal kernels have no instrumentation. */
#define PT_WF_COUNT_BYTES 1152u
#define PT_WF_PROBE_BYTES (17u * 16u)

static void pt_probe_read(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	uint32_t bytes = PT_WF_COUNT_BYTES + PT_WF_PROBE_BYTES;
	int k, available = -1;

	for (k = 0; k < 4; ++k)
	{
		if (pt.probe_serial[k] > done)
			continue;
		if (pt.probe_serial[k])
		{
			const uint32_t *data = xgpu_vulkan_buffer_contents(pt.probe[k]);

			if (data && data[PT_WF_COUNT_BYTES / 4] == 0x50545746u)
			{
				char line[PT_WF_PROBE_BYTES / 4 * 9 + 1];
				int at = 0;
				uint32_t i;

				for (i = PT_WF_COUNT_BYTES / 4; i < bytes / 4; ++i)
					at += snprintf(line + at, sizeof(line) - (size_t)at, " %08x", data[i]);
				host_logf(HOST_LOG_INFO, "vulkan: PT probe%s", line);
			}
			pt.probe_serial[k] = 0;
		}
		available = k;
	}
	if (available < 0)
		return;
	if (!pt.probe[available])
		pt.probe[available] = xgpu_vulkan_buffer_create(bytes);
	if (xgpu_vulkan_lt2_copy(frame, pt.wf_counts, pt.probe[available], bytes))
		pt.probe_serial[available] = xgpu_vulkan_serial();
}

/* Wave 50: Non-blocking 64-byte ring readback of wf_counts[13] (saw_sun) so indoor views
 * whose BSP PVS leaks a sky cluster (e.g. c40 hallway) specialize di_shade_unified to
 * SPEC_HAS_SUN=0 (@12 instead of @13) and skip lt2_volume_sun, probing every 8 moving /
 * 32 still frames for instant outdoor transition response with zero GPU stalls. */
static void pt_sun_vis_poll(const struct xgpu_vulkan_lt2_frame *frame, int frame_history, uint32_t stripe_h,
	uint32_t rect_h, int *out_sun_probe)
{
	uint64_t done = xgpu_vulkan_completed();
	int k, has_sun = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled();
	int cam_moved = 0;

	for (k = 0; k < 4; ++k)
	{
		if (!pt.vis_rb_serial[k] || pt.vis_rb_serial[k] > done)
			continue;
		if (pt.vis_rb_probed[k] && pt.vis_rb[k])
		{
			const uint32_t *data = xgpu_vulkan_buffer_contents(pt.vis_rb[k]);

			if (data)
			{
				if (data[12] != 0u || data[13] != 0u)
					pt.sun_absent_frames = 0;
				else if (pt.sun_absent_frames < 100)
					pt.sun_absent_frames++;
			}
		}
		pt.vis_rb_serial[k] = 0;
		pt.vis_rb_probed[k] = 0;
	}
	if (!has_sun || !frame_history || stripe_h < rect_h)
	{
		pt.sun_absent_frames = 0;
		pt.sun_absent_this_frame = 0;
		if (out_sun_probe)
			*out_sun_probe = has_sun && stripe_h >= rect_h;
		return;
	}
	if (frame->pass)
	{
		float dx = frame->pass->camera[0][0] - pt.sun_cam_prev[0];
		float dy = frame->pass->camera[0][1] - pt.sun_cam_prev[1];
		float dz = frame->pass->camera[0][2] - pt.sun_cam_prev[2];
		float fwd[3] = {
			frame->pass->camera[1][0] + 0.5f * frame->pass->camera[2][0] + 0.5f * frame->pass->camera[3][0],
			frame->pass->camera[1][1] + 0.5f * frame->pass->camera[2][1] + 0.5f * frame->pass->camera[3][1],
			frame->pass->camera[1][2] + 0.5f * frame->pass->camera[2][2] + 0.5f * frame->pass->camera[3][2]
		};
		float flen = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);

		if (flen > 1.0e-6f)
		{
			float inv = 1.0f / flen;
			float dot_f = (fwd[0] * pt.sun_fwd_prev[0] + fwd[1] * pt.sun_fwd_prev[1] + fwd[2] * pt.sun_fwd_prev[2]) * inv;

			if (dx * dx + dy * dy + dz * dz > 1.0e-4f || dot_f < 0.9995f)
				cam_moved = 1;
			pt.sun_fwd_prev[0] = fwd[0] * inv;
			pt.sun_fwd_prev[1] = fwd[1] * inv;
			pt.sun_fwd_prev[2] = fwd[2] * inv;
		}
		pt.sun_cam_prev[0] = frame->pass->camera[0][0];
		pt.sun_cam_prev[1] = frame->pass->camera[0][1];
		pt.sun_cam_prev[2] = frame->pass->camera[0][2];
	}
	{
		uint32_t mask = cam_moved ? 3u : 31u;
		int want_probe = (pt.sun_absent_frames < 3) || ((pt.sun_probe_frame & mask) == 0u);

		pt.sun_probe_frame++;
		pt.sun_absent_this_frame = !want_probe;
		if (out_sun_probe)
			*out_sun_probe = want_probe;
	}
}

static void pt_sun_vis_capture(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	int k, avail = -1;

	for (k = 0; k < 4; ++k)
	{
		if (pt.vis_rb_serial[k] == 0 || pt.vis_rb_serial[k] <= done)
		{
			avail = k;
			break;
		}
	}
	if (avail < 0)
		return;
	if (!pt.vis_rb[avail])
		pt.vis_rb[avail] = xgpu_vulkan_buffer_create(64u);
	if (pt.vis_rb[avail] && xgpu_vulkan_lt2_copy(frame, pt.wf_counts, pt.vis_rb[avail], 64u))
	{
		pt.vis_rb_serial[avail] = xgpu_vulkan_serial();
		pt.vis_rb_probed[avail] = 1;
	}
}

/* Evaluate direct candidates across the frame, then process horizontal
stripes through direct shading and bounce generation, trace, concurrent
BSP/model shading and temporal combine. Spatial reuse runs once after
all stripes have produced current-frame reservoirs. */
static int pt_wavefront_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr,
	const struct pt_trace_args *base, int *rr_guides_done, int *air_kicked)
{
	const int slot_counts = LT2_BUFFER_OWN_DIRECT + 0;
	const int slot_pixel_map = LT2_BUFFER_OWN_DIRECT + 1;
	const int slot_rays = LT2_BUFFER_OWN_DIRECT + 2;
	const int slot_lamp_grid = LT2_BUFFER_OWN_MOVERS + 0;
	const int slot_hits = LT2_BUFFER_OWN_MOVERS + 1;
	const int slot_model_meta = LT2_BUFFER_OWN_REFLECT + 0;
	const int slot_results = LT2_BUFFER_OWN_EFFECTS + 3;
	const int slot_sharc = LT2_BUFFER_OWN_STILL + 0;
	const int slot_ray_order = LT2_BUFFER_OWN_STILL + 2;
	const int img_res_curr = LT2_IMAGE_OWN_DIRECT + 1;
	const int img_surf_curr = LT2_IMAGE_OWN_DIRECT + 3;
	const int img_pt_mat = LT2_IMAGE_OWN_DIRECT + 4;
	const int img_prim_rad = LT2_IMAGE_OWN_DIRECT + 5;
	const int img_pre_transp = LT2_IMAGE_OWN_DIRECT + 6;
	const int img_res_temp = LT2_IMAGE_OWN_DIRECT + 7;
	const int img_half_surf_curr = LT2_IMAGE_OWN_MOVERS + 1;
	const int img_gi_res_pos_curr = LT2_IMAGE_OWN_MOVERS + 4;
	const int img_spec_res_pos_curr = LT2_IMAGE_OWN_STILL + 6;
	const int img_spec_res_rad_curr = LT2_IMAGE_OWN_STILL + 7;
	uint32_t rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	uint32_t rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	uint32_t stripe_h, stripe_pixels, di_pixels, max_rays, hits_cap, y0;
	uint32_t spp;
	uint64_t number = xgpu_vulkan_frame_number(), generation = xgpu_vulkan_lt2_bake_lamps_generation();
	int frame_history = pt_di_continues(frame, number, generation);
	int di_history = generation && frame_history;
	int curr_idx = pt.di_parity ^ 1;
	int use_secondary = 0, sec_budget = 0, sec_history = 0, use_sharc = 0, use_lamp_grid = 0, use_lamp_bvh = 0,
		fuse_rr_guides = 0, use_restir_gi = 0, gi_history = 0, use_restir_spec = 0, spec_history = 0, use_ray_sort = 0;
	struct pt_wf_args wf;
	uint32_t sharc_groups[3] = { 262144u / 64u, 1u, 1u };
	uint32_t sharc_params[4] = { 0u, 64u, 180u, 0u };
	int writes_di[8];
	int writes_di_raygen[24];
	int writes_di_vis[4];
	int writes_bounce[8];
	int di_vis_wc = 3, bounce_wc = 0;
	int writes_trace[8];
	int writes_shade_bsp[7];
	int writes_shade_model[6];
	int writes_combine[7];
	int writes_reuse[14];
	int writes_sharc[1];
	int di_raygen_wc = 4, trace_wc = 4;
	int fuse_compose_ready = 0, use_fused_resolve = 0, use_fused_di = 0, use_fused_decoupled_di = 0,
		split_bounce = 0, half_res_buf = 0, use_half_resolve = 0;
	int use_checker_di = 0, use_quad_di = 0, pt_native_gbuf = 0, sun_probe_this_frame = 0;

	if (rr_guides_done)
		*rr_guides_done = 0;
	pt.wf_half_resolve_this_frame = 0;
	pt.wf_checker_this_frame = 0;
	pt.wf_quad_this_frame = 0;
	pt.wf_interleaved_this_frame = 0;
	pt.wf_half_max_rays = 0;

	if (!pt.wavefront || pt.reference || pt.bounces != 1 || pt.feedback_mode || pt.native_width || pt.samples > 3)
		return 0;
	if (!rect_w || !rect_h)
		return 0;
	if (!pt_wavefront_ensure_images(frame, rr, &fuse_rr_guides, &use_restir_gi, &use_restir_spec, &half_res_buf))
		return 0;
	if (use_restir_gi)
		gi_history = pt.gi_valid && frame_history;
	if (use_restir_spec)
		spec_history = pt.spec_valid && frame_history;

	/* Playable auto-SPP with DLSS-RR or ReSTIR Spec emits at most 1 ray/px on world
	   surfaces (2 on mirror-smooth or first-person weapon pixels), so a 2-spp queue
	   fits 3840x2160 (16.59M rays) inside the 24-bit pixel-map offset as a single
	   unstriped pass with fused resolve. Explicit pt.samples keeps its exact count. */
	spp = pt.samples ? (uint32_t)pt.samples : ((rr || use_restir_spec) ? 2u : 3u);
	stripe_h = pt_wf_stripe_height(rect_w, rect_h, spp, pt.ray_sort_on,
		pt.wf_stripe_explicit ? pt.wf_stripe_rows : 0u, lt2.max_storage_buffer_range, lt2.local_vram);
	if (!stripe_h)
		return 0;
	{
		static int env_fused = -1;
		static unsigned env_seen;
		const char *hl = getenv("HALO_LT2_HIGHLIGHT_VIEW");
		int hl_view = hl ? atoi(hl) : 0;

		if (xgpu_vulkan_lt2_settings_fresh(&env_seen))
		{
			const char *v = getenv("HALO_PT_FUSED_COMPOSE");

			env_fused = (!v || !*v || strcmp(v, "0") != 0) ? 1 : 0;
		}
		if (env_fused && pt.compose_into && xgpu_vulkan_image_storage(pt.compose_into) &&
			frame->scale == 1 && !hl_view && !xgpu_vulkan_lt_has_fog_screen())
		{
			const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(pt.compose_into);

			if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
				fuse_compose_ready = 1;
		}
	}
	use_fused_resolve = pt.fused_resolve_on && pt.unified_di_on && stripe_h >= rect_h &&
		(!rr || (fuse_rr_guides && fuse_compose_ready));
	use_half_resolve = half_res_buf && use_fused_resolve && (use_restir_gi || use_restir_spec);
	use_fused_di = pt.fused_di_on && pt.unified_di_on && stripe_h >= rect_h && !pt.probe_xy;
	pt_native_gbuf = (frame->inputs == pt.di_surf[curr_idx] &&
		xgpu_vulkan_lt_guides_image() == pt.wf_mat && pt.di_surf[curr_idx] != NULL);
	use_checker_di = (use_half_resolve || (rr && use_fused_resolve && !use_restir_gi && !use_restir_spec)) &&
		pt.checker_di_on && !use_fused_di && pt.di_checker && (!rr || pt_native_gbuf);
	use_quad_di = use_half_resolve && use_checker_di && pt_native_gbuf && pt.di_quad;
	/* Wave 67 / Beta 2: Size transient wavefront SSBOs tightly to the active DI/raygen grid.
	 * - 2x2 rotating-quad mode (quad_di): wf_pmap_index() compacts PIXEL_MAP to (half_w * half_h)
	 *   and bounce/di_vis/half_vis job queues need at most (half_w * half_h * max(2, spp)) entries.
	 * - 2x1 checkerboard mode (checker_di, non-quad): wf_pmap_index() stays full-res (rect_w * stripe_h),
	 *   while active threads are di_pixels = ((rect_w + 1) / 2) * stripe_h.
	 * - WF_BUF_HITS (24 B/ray) carries compacted DI visibility rays (sun + static lamp + up to 4
	 *   changing lights = up to 7 rays/px in 25-player outdoor firefights), so size hits_cap
	 *   independently to 4-5x di_pixels (25-bit ray_base up to 33.5M rays) while keeping WF_BUF_RAYS,
	 *   WF_BUF_RESULTS, WF_BUF_MODEL_META, and SoA plane strides at compact max_rays. */
	if (use_quad_di)
	{
		uint32_t qw = (rect_w + 1u) / 2u;
		uint32_t qh = (rect_h + 1u) / 2u;
		uint32_t qspp = spp < 2u ? 2u : spp;

		di_pixels = qw * qh;
		stripe_pixels = di_pixels;
		max_rays = di_pixels * qspp;
	}
	else if (use_checker_di)
	{
		uint32_t cw = (rect_w + 1u) / 2u;
		uint32_t cspp = spp < 2u ? 2u : spp;

		di_pixels = cw * stripe_h;
		stripe_pixels = rect_w * stripe_h;
		max_rays = di_pixels * cspp;
	}
	else
	{
		uint32_t fspp = (pt.unified_di_on && !use_fused_di && spp < 2u) ? 2u : spp;

		di_pixels = rect_w * stripe_h;
		stripe_pixels = di_pixels;
		max_rays = di_pixels * fspp;
	}
	{
		uint32_t di_vis_mult = (lt2.local_vram >= (12ull << 30)) ? 5u : 4u;
		uint64_t hits_cap64 = (uint64_t)di_pixels * di_vis_mult;
		uint64_t max_hit_cap = lt2.max_storage_buffer_range / PT_WF_HIT_BYTES;

		if (hits_cap64 < max_rays)
			hits_cap64 = max_rays;
		if (hits_cap64 > 0x01FFFFFFull)
			hits_cap64 = 0x01FFFFFFull;
		if (max_hit_cap > 0u && hits_cap64 > max_hit_cap)
			hits_cap64 = max_hit_cap;
		hits_cap = (uint32_t)hits_cap64;
	}
	if (!pt.wf_counts)
	{
		/* 16 header words (64 B) + 128 histogram words + 128 scatter offset words = 1088 B (rounded to 1152 B). */
		xgpu_vulkan_buffer_async_hint(1);
		pt.wf_counts = xgpu_vulkan_lt2_buffer(PT_WF_COUNT_BYTES + PT_WF_PROBE_BYTES);
		xgpu_vulkan_buffer_async_hint(0);
		if (!pt.wf_counts)
			return 0;
	}
	if (pt.wf_stripe_pixels < stripe_pixels || pt.wf_stripe_rays < max_rays ||
		pt.wf_stripe_rays >= max_rays * 2u || pt.wf_stripe_hits < hits_cap ||
		pt.wf_stripe_hits >= hits_cap * 2u)
	{
		struct xgpu_vulkan_buffer *pm = xgpu_vulkan_lt2_buffer((uint64_t)stripe_pixels * 4u);
		struct xgpu_vulkan_buffer *ry = xgpu_vulkan_lt2_buffer((uint64_t)max_rays * PT_WF_RAY_BYTES);
		struct xgpu_vulkan_buffer *hb = xgpu_vulkan_lt2_buffer((uint64_t)hits_cap * PT_WF_HIT_BYTES);
		struct xgpu_vulkan_buffer *hm = xgpu_vulkan_lt2_buffer((uint64_t)max_rays * PT_WF_MODEL_BYTES);
		struct xgpu_vulkan_buffer *rs = xgpu_vulkan_lt2_buffer((uint64_t)max_rays * PT_WF_RESULT_BYTES);

		if (!pm || !ry || !hb || !hm || !rs)
		{
			xgpu_vulkan_lt2_buffer_free(pm);
			xgpu_vulkan_lt2_buffer_free(ry);
			xgpu_vulkan_lt2_buffer_free(hb);
			xgpu_vulkan_lt2_buffer_free(hm);
			xgpu_vulkan_lt2_buffer_free(rs);
			return 0;
		}
		xgpu_vulkan_lt2_buffer_free(pt.wf_pixel_map);
		xgpu_vulkan_lt2_buffer_free(pt.wf_rays);
		xgpu_vulkan_lt2_buffer_free(pt.wf_hits);
		xgpu_vulkan_lt2_buffer_free(pt.wf_model_meta);
		xgpu_vulkan_lt2_buffer_free(pt.wf_results);
		pt.wf_pixel_map = pm;
		pt.wf_rays = ry;
		pt.wf_hits = hb;
		pt.wf_model_meta = hm;
		pt.wf_results = rs;
		pt.wf_stripe_pixels = stripe_pixels;
		pt.wf_stripe_rays = max_rays;
		pt.wf_stripe_hits = hits_cap;
	}
	int use_ser = lt2_ser_ensure();
	if (!use_ser && pt.ray_sort_on)
	{
		if (!pt.wf_ray_order || pt.wf_ray_order_rays < max_rays ||
			pt.wf_ray_order_rays >= max_rays * 2u)
		{
			struct xgpu_vulkan_buffer *ro = xgpu_vulkan_lt2_buffer(max_rays * 4u);

			if (ro)
			{
				xgpu_vulkan_lt2_buffer_free(pt.wf_ray_order);
				pt.wf_ray_order = ro;
				pt.wf_ray_order_rays = max_rays;
			}
		}
		if (pt.wf_ray_order && pt.wf_ray_order_rays >= max_rays)
		{
			xgpu_vulkan_lt2_set_buffer(frame, slot_ray_order, pt.wf_ray_order);
			use_ray_sort = 1;
		}
	}
	if (pt.sharc_on)
	{
		if (!pt.sharc)
		{
			xgpu_vulkan_buffer_async_hint(1);
			pt.sharc = xgpu_vulkan_lt2_buffer(262144u * 32u);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (pt.sharc)
		{
			xgpu_vulkan_lt2_set_buffer(frame, slot_sharc, pt.sharc);
			use_sharc = 1;
		}
	}
	{
		struct xgpu_vulkan_buffer *lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();

		if (lamp_bvh)
		{
			xgpu_vulkan_lt2_set_buffer(frame, slot_lamp_grid, lamp_bvh);
			use_lamp_grid = 1;
			use_lamp_bvh = 1;
		}
		else
		{
			if (!pt.lamp_grid)
			{
				xgpu_vulkan_buffer_async_hint(1);
				pt.lamp_grid = xgpu_vulkan_lt2_buffer((16u + (64u * 64u * 32u + 2u * 32u * 32u * 16u) * 64u) * 4u);
				xgpu_vulkan_buffer_async_hint(0);
			}
			if (pt.lamp_grid)
			{
				xgpu_vulkan_lt2_set_buffer(frame, slot_lamp_grid, pt.lamp_grid);
				use_lamp_grid = 1;
			}
		}
	}
	{
		int bypass_secondary = use_lamp_grid && use_sharc && pt.secondary_mode == PT_SECONDARY_GUIDED &&
			!pt.secondary_force;

		if (bypass_secondary)
		{
			xgpu_vulkan_lt2_buffer_free(pt.secondary_read);
			xgpu_vulkan_lt2_buffer_free(pt.secondary_write);
			pt.secondary_read = pt.secondary_write = NULL;
		}
		else if (pt.secondary_mode && !frame->pass->corners[0] && !frame->pass->corners[1] &&
			frame->pass->corners[2] == (int32_t)frame->full_width && frame->pass->corners[3] == (int32_t)frame->full_height)
		{
			sec_budget = pt.secondary_mode == PT_SECONDARY_BUDGET;
			sec_history = pt_feedback_continues(frame, number, generation);
			if (!sec_budget)
			{
				if (!pt.secondary_read)
					pt.secondary_read = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
				if (!pt.secondary_write)
					pt.secondary_write = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
				if (pt.secondary_read && pt.secondary_write)
				{
					xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_READ, pt.secondary_read);
					xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_WRITE, pt.secondary_write);
					if (lt2_fill(frame, LT2_BUFFER_PT_SECONDARY_WRITE, 0, PT_SECONDARY_BYTES, 0, "PT secondary table clear"))
						use_secondary = 1;
				}
			}
			else
				use_secondary = 1;
		}
	}
	xgpu_vulkan_lt2_set_buffer(frame, slot_counts, pt.wf_counts);
	xgpu_vulkan_lt2_set_buffer(frame, slot_pixel_map, pt.wf_pixel_map);
	xgpu_vulkan_lt2_set_buffer(frame, slot_rays, pt.wf_rays);
	xgpu_vulkan_lt2_set_buffer(frame, slot_hits, pt.wf_hits);
	xgpu_vulkan_lt2_set_buffer(frame, slot_model_meta, pt.wf_model_meta);
	xgpu_vulkan_lt2_set_buffer(frame, slot_results, pt.wf_results);

	pt_sun_vis_poll(frame, frame_history, stripe_h, rect_h, &sun_probe_this_frame);
	int has_sun_early = 0;
	{
		static int env_fused_dec = -1;
		static unsigned env_fused_dec_seen;

		has_sun_early = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
			!pt.sun_absent_this_frame;
		if (xgpu_vulkan_lt2_settings_fresh(&env_fused_dec_seen))
		{
			const char *v = getenv("HALO_PT_FUSED_DECOUPLED");

			/* Wave 59: Fused zero-RT DI + LDS spatial reuse wins -0.55 ms on AMD RDNA
			 * (256 VGPRs/lane, 0 spill); NVIDIA Ada prefers split di_unified + di_shade
			 * to fit its 128 KB L1 I-cache with 0 local-memory spill. */
			env_fused_dec = (!v || !*v) ? (xgpu_vulkan_prefer_wave32() ? 1 : 0) : (strcmp(v, "0") != 0 ? 1 : 0);
		}
		use_fused_decoupled_di = env_fused_dec && pt.unified_di_on && stripe_h >= rect_h && !pt.probe_xy &&
			!use_fused_di && use_lamp_bvh && (base->read[1] & 32) == 0;
		/* Wave Next-A: Split bounce raygen + di_vis overlap wins -0.12 ms on RDNA fused
		 * decoupled DI (half-res quad_di fits in 32 MB MALL), while Ada keeps bounce raygen
		 * fused in di_shade_unified_decoupled to avoid a second 4K G-buffer read. */
		split_bounce = pt.unified_di_on && !use_fused_di && use_fused_decoupled_di;
	}

	memset(&wf, 0, sizeof(wf));
	memcpy(wf.seed, base->seed, sizeof(wf.seed));
	memcpy(wf.full_corners, base->full_corners, sizeof(wf.full_corners));
	memcpy(wf.read, base->read, sizeof(wf.read));
	wf.seed[3] |= (rr ? 4u : 0u) | (di_history ? 8u : 0u) | (use_secondary ? 16u : 0u) |
		(use_sharc ? 32u : 0u) | (fuse_rr_guides ? 64u : 0u) | (use_lamp_grid ? 128u : 0u) |
		(use_restir_gi ? 256u : 0u) | (gi_history ? 512u : 0u) |
		(use_restir_spec ? 1024u : 0u) | (spec_history ? 2048u : 0u) |
		(pt.light_cdf_on ? 4096u : 0u) | (use_ray_sort ? 8192u : 0u) |
		(pt.rough_spec_fold_on ? 16384u : 0u) | (use_fused_resolve ? 262144u : 0u) |
		(pt.clean_guides_on ? 1048576u : 0u) | (use_half_resolve ? 2097152u : 0u) |
		(use_checker_di ? 4194304u : 0u) | (pt_native_gbuf ? 8388608u : 0u) |
		(use_quad_di ? 16777216u : 0u) | (pt_decal_light ? PT_FLAG_DECAL_LIGHT : 0u);
	{
		struct xgpu_vulkan_capabilities tier_caps;
		const char *tier_env = getenv("HALO_PT_INTEGRATED_TIER");
		int integrated_tier;

		xgpu_vulkan_capabilities(&tier_caps);
		integrated_tier = tier_env ? (atoi(tier_env) != 0) : !tier_caps.pt_recommended;
		if (integrated_tier)
			wf.seed[3] |= PT_FLAG_INTEGRATED_TIER;
	}
	if (fuse_rr_guides)
		wf.read[1] |= 16; /* LT2_READ_PT_RR */
	if (use_quad_di && !rr && pt.compose_into && xgpu_vulkan_image_storage(pt.compose_into) &&
		frame->scale == 1 && !xgpu_vulkan_lt_has_fog_screen())
	{
		const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(pt.compose_into);

		if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
		{
			wf.read[1] |= (int32_t)PT_READ_FLAG_INTERLEAVED;
			pt.wf_interleaved_this_frame = 1;
		}
	}
	wf.read[2] = use_secondary ? pt.secondary_candidates : 4;
	wf.read[3] = !use_secondary ? 0 : sec_budget ? 4 :
		((sec_history ? 2 : 0) | (pt.secondary_mode == PT_SECONDARY_GUIDED));

	int di_wc = 0;
	writes_di[di_wc++] = pt.unified_di_on ? img_res_temp : img_res_curr;
	if (!pt_native_gbuf)
	{
		writes_di[di_wc++] = img_surf_curr;
		writes_di[di_wc++] = img_pt_mat;
	}
	if (half_res_buf)
		writes_di[di_wc++] = img_half_surf_curr;
	if (fuse_rr_guides)
	{
		writes_di[di_wc++] = LT2_IMAGE_PT_RR_NORMAL;
		writes_di[di_wc++] = LT2_IMAGE_PT_RR_DIFFUSE;
		writes_di[di_wc++] = LT2_IMAGE_PT_RR_SPECULAR;
		writes_di[di_wc++] = LT2_IMAGE_PT_RR_DEPTH;
	}
	writes_di_raygen[0] = use_fused_resolve ? img_prim_rad : LT2_IMAGE_FINAL;
	writes_di_raygen[1] = LT2_IMAGE_META;
	writes_di_raygen[2] = LT2_WRITES_BUFFER(slot_counts);
	writes_di_raygen[3] = LT2_WRITES_BUFFER(slot_pixel_map);
	if (!split_bounce)
	{
		writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_rays);
		if (use_restir_gi)
			writes_di_raygen[di_raygen_wc++] = img_gi_res_pos_curr;
		if (use_restir_spec)
			writes_di_raygen[di_raygen_wc++] = img_spec_res_pos_curr;
	}
	writes_bounce[0] = LT2_WRITES_BUFFER(slot_counts);
	writes_bounce[1] = LT2_WRITES_BUFFER(slot_pixel_map);
	writes_bounce[2] = LT2_WRITES_BUFFER(slot_rays);
	bounce_wc = 3;
	if (use_restir_gi)
		writes_bounce[bounce_wc++] = img_gi_res_pos_curr;
	if (use_restir_spec)
		writes_bounce[bounce_wc++] = img_spec_res_pos_curr;
	if (pt.unified_di_on && !use_fused_di)
	{
		writes_di_raygen[di_raygen_wc++] = img_res_curr;
		writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_hits);
		writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_results);
		writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_model_meta);
	}
	writes_di_vis[0] = use_fused_resolve ? img_prim_rad : LT2_IMAGE_FINAL;
	writes_di_vis[1] = img_res_curr;
	writes_di_vis[2] = LT2_WRITES_BUFFER(slot_counts);
	if (use_fused_di || use_fused_decoupled_di)
	{
		if (use_fused_di)
			writes_di_raygen[di_raygen_wc++] = img_res_curr;
		if (!pt_native_gbuf)
		{
			writes_di_raygen[di_raygen_wc++] = img_surf_curr;
			writes_di_raygen[di_raygen_wc++] = img_pt_mat;
		}
		if (half_res_buf)
			writes_di_raygen[di_raygen_wc++] = img_half_surf_curr;
		if (fuse_rr_guides)
		{
			writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_NORMAL;
			writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_DIFFUSE;
			writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_SPECULAR;
			writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_DEPTH;
		}
	}
	writes_trace[0] = LT2_WRITES_BUFFER(slot_counts);
	writes_trace[1] = LT2_WRITES_BUFFER(slot_hits);
	writes_trace[2] = LT2_WRITES_BUFFER(slot_model_meta);
	writes_trace[3] = LT2_WRITES_BUFFER(slot_results);
	if (use_restir_gi)
		writes_trace[trace_wc++] = img_gi_res_pos_curr;
	if (use_restir_spec)
	{
		writes_trace[trace_wc++] = img_spec_res_pos_curr;
		writes_trace[trace_wc++] = img_spec_res_rad_curr;
	}
	writes_shade_bsp[0] = LT2_WRITES_BUFFER(slot_results);
	writes_shade_model[0] = LT2_WRITES_BUFFER(slot_results);
	writes_sharc[0] = LT2_WRITES_BUFFER(slot_sharc);

	if (use_lamp_grid && !use_lamp_bvh)
	{
		uint64_t grid_generation = xgpu_vulkan_lt2_bake_grid_generation();
		int bsp_switch_grid = !frame->cut && pt.lamp_grid_generation != 0 && grid_generation != pt.lamp_grid_generation;
		uint32_t c0_slices, c0_slice_cells, c1_slices, c1_slice_cells;
		const float c0_cell = 2.5f;
		const float *eye = frame->pass->camera[0];
		uint32_t g0[3] = { 1u, 1u, 1u };
		uint32_t g_c0[3], g_c1[3];
		int writes_grid[1] = { LT2_WRITES_BUFFER(slot_lamp_grid) };
		struct pt_wf_args wf_grid = wf;
		float dx = eye[0] - pt.lamp_grid_c0_center[0];
		float dy = eye[1] - pt.lamp_grid_c0_center[1];
		float dz = eye[2] - pt.lamp_grid_c0_center[2];
		float d2 = dx * dx + dy * dy + dz * dz;
		int need_c0_start;

		/* On a BSP switch or cold start / camera cut where neither C0 nor C1 is valid yet,
		build Cascade 0 in 1 frame (instead of starving the path tracer for 4 consecutive 17ms
		frames with no lamp grid). Incremental walking C0 rebuilds stay at 4 slices behind the
		ping-pong double-buffer. */
		if (bsp_switch_grid)
			pt.lamp_grid_fast = 1;
		else if (frame->cut && pt.lamp_grid_fast)
		{
			pt.lamp_grid_fast = 0;
			if (!pt.lamp_grid_valid)
				pt.lamp_grid_slice = 0;
			if (pt.lamp_grid_c0_building)
			{
				pt.lamp_grid_c0_building = 0;
				pt.lamp_grid_c0_slice = 0;
			}
		}
		/* Keep C0 sliced across 4 frames during live gameplay (including mid-level lamp_grid
		generation updates when a prop glow changes state) so rebuilding C0 never stalls a live
		frame or changes slice count mid-build. Use 1-frame fast fill only on BSP switches or cuts. */
		c0_slices = (pt.lamp_grid_fast || frame->cut) ? 1u : 4u;
		c0_slice_cells = (32u * 32u * 16u) / c0_slices;
		c1_slices = pt.lamp_grid_fast ? 2u : 8u;
		c1_slice_cells = (64u * 64u * 32u) / c1_slices;
		g_c0[0] = c0_slice_cells / 64u;
		g_c0[1] = g_c0[2] = 1u;
		g_c1[0] = c1_slice_cells / 64u;
		g_c1[1] = g_c1[2] = 1u;

		if (grid_generation != pt.lamp_grid_generation ||
			(!pt.lamp_grid_valid && pt.lamp_grid_slice == 0 && !pt.lamp_grid_c0_valid && !pt.lamp_grid_c0_building))
		{
			wf_grid.wf[0] = 0u;
			wf_grid.wf[1] = 0u;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
				return 0;
			pt.lamp_grid_valid = 0;
			pt.lamp_grid_slice = 0;
			pt.lamp_grid_c0_valid = 0;
			pt.lamp_grid_c0_building = 0;
			pt.lamp_grid_c0_slice = 0;
			pt.lamp_grid_c0_slot = 0;
			pt.lamp_grid_generation = grid_generation;
		}
		need_c0_start = pt.lamp_grid_c0_building ?
			(frame->cut || d2 >= 256.0f) :
			(!pt.lamp_grid_c0_valid || frame->cut || d2 >= 25.0f);
		if (need_c0_start)
		{
			float c0_center[3], c0_min[3];

			c0_center[0] = floorf(eye[0] / c0_cell + 0.5f) * c0_cell;
			c0_center[1] = floorf(eye[1] / c0_cell + 0.5f) * c0_cell;
			c0_center[2] = floorf(eye[2] / c0_cell + 0.5f) * c0_cell;
			c0_min[0] = c0_center[0] - 16.0f * c0_cell;
			c0_min[1] = c0_center[1] - 16.0f * c0_cell;
			c0_min[2] = c0_center[2] - 8.0f * c0_cell;
			memcpy(pt.lamp_grid_c0_build_min, c0_min, sizeof(c0_min));
			memcpy(pt.lamp_grid_c0_center, c0_center, sizeof(c0_center));
			/* On camera cuts or first build, invalidate the old C0 header immediately.
			 * During continuous movement, keep the previous C0 slot live while slicing
			 * the inactive ping-pong slot so there are zero C0 blackout frames. */
			if (!pt.lamp_grid_c0_valid || frame->cut)
			{
				memcpy(wf_grid.seed, c0_min, 12);
				wf_grid.wf[0] = 3u;
				wf_grid.wf[1] = 0u;
				wf_grid.wf[2] = 0u;
				if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
					return 0;
				pt.lamp_grid_c0_valid = 0;
				pt.lamp_grid_c0_slot = 0;
			}
			pt.lamp_grid_c0_building = 1;
			pt.lamp_grid_c0_slice = 0;
		}
		if (pt.lamp_grid_c0_building)
		{
			uint32_t build_slot = pt.lamp_grid_c0_valid ? (uint32_t)(1 - pt.lamp_grid_c0_slot) : 0u;

			memcpy(wf_grid.seed, pt.lamp_grid_c0_build_min, 12);
			wf_grid.wf[0] = 4u;
			wf_grid.wf[1] = (uint32_t)pt.lamp_grid_c0_slice * c0_slice_cells;
			wf_grid.wf[2] = build_slot;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g_c0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
				return 0;
			pt.lamp_grid_c0_slice++;
			if (pt.lamp_grid_c0_slice >= (int)c0_slices)
			{
				wf_grid.wf[0] = 5u;
				wf_grid.wf[1] = 0u;
				wf_grid.wf[2] = build_slot;
				if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
					return 0;
				pt.lamp_grid_c0_slot = (int)build_slot;
				pt.lamp_grid_c0_building = 0;
				pt.lamp_grid_c0_valid = 1;
			}
		}
		else if (!pt.lamp_grid_valid)
		{
			wf_grid.wf[0] = 1u;
			wf_grid.wf[1] = (uint32_t)pt.lamp_grid_slice * c1_slice_cells;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g_c1, &wf_grid, sizeof(wf_grid), writes_grid, 1))
				return 0;
			pt.lamp_grid_slice++;
			if (pt.lamp_grid_slice >= (int)c1_slices)
			{
				wf_grid.wf[0] = 2u;
				wf_grid.wf[1] = 0u;
				if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
					return 0;
				pt.lamp_grid_valid = 1;
				pt.lamp_grid_fast = 0;
			}
		}
	}
	if (use_sharc)
	{
		uint32_t bsp_mesh = frame->common->lane[LT2_LANE_STILL][2];
		int bsp_changed = bsp_mesh != pt.sharc_mesh;
		int hard_clear = !pt.sharc_valid || frame->cut;

		/* Rebuilt fixture rows change the incident light even within a BSP.
		 * Keep overlapping cells but give new samples the same short history
		 * as a continuous BSP transition. */
		if (!hard_clear && generation && generation != pt.sharc_generation)
		{
			pt.sharc_generation = generation;
			pt.sharc_adapt_frames = 8;
		}
		if (!hard_clear && bsp_changed)
		{
			/* SHaRC is keyed purely by world-space (x, y, z, normal, lod): on a
			continuous walk-through BSP switch, preserve the overlap corridor's
			bounce radiance and fast-adapt over 8 frames instead of hard-blacking
			the entire cache; only hard-clear if the camera actually jumped. */
			float jx = frame->pass->camera[0][0] - frame->pass->previous[0][0];
			float jy = frame->pass->camera[0][1] - frame->pass->previous[0][1];
			float jz = frame->pass->camera[0][2] - frame->pass->previous[0][2];

			if (jx * jx + jy * jy + jz * jz > 25.0f)
				hard_clear = 1;
			else
			{
				pt.sharc_generation = generation;
				pt.sharc_mesh = bsp_mesh;
				pt.sharc_adapt_frames = 8;
			}
		}
		if (hard_clear)
		{
			sharc_params[0] = 1u;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups, sharc_params,
				sizeof(sharc_params), writes_sharc, 1))
				return 0;
			pt.sharc_valid = 1;
			pt.sharc_generation = generation;
			pt.sharc_mesh = bsp_mesh;
			pt.sharc_adapt_frames = 0;
		}
	}
	/* World-Space ReGIR 2-cascade clipmap (4,096 cells x 32 slots x 8 B + 64 B header = 1.00 MiB):
	 * runs once per frame before Stage 1A (or overlapped on async compute behind the prior frame's
	 * FSR 4 / DLSS-RR when camera stayed within Cascade 0's 12 wu inner margin).
	 * Fed by exact BSP Cluster PVS masks (PT_BUF_REGIR_CELL_PVS, 64 KB) + 1-frame online
	 * visibility feedback recorded by lt2_pt_wf_di_vis.comp (PT_BUF_REGIR_VIS_PREV/CURR, 64 KB). */
	int use_regir = 0;
	int regir_vis_recording = 0;
	int regir_vis_curr_idx = pt.regir_vis_parity ^ 1;
	int32_t regir_c0_grid[3] = { 0, 0, 0 };
	int32_t regir_c1_grid[3] = { 0, 0, 0 };
	uint32_t regir_bsp_mesh = frame->common->lane[LT2_LANE_STILL][2];
	uint32_t regir_lamp_count = xgpu_vulkan_lt2_bake_lamp_count();
	pt.regir_async_pending = 0;
	if (pt.regir_on && pt.unified_di_on && use_lamp_bvh && !use_secondary &&
		regir_lamp_count > 64u)
	{
		const uint32_t regir_bytes = (16u + 4096u * 64u) * 4u;
		const uint32_t regir_aux_bytes = PT_PVS_REGIR_TOTAL_CELLS * PT_PVS_MASK_WORDS * 4u;
		const float c0_cell = 2.0f, c1_cell = 8.0f;
		const float *eye = frame->pass->camera[0];
		float c0_origin[3], c1_origin[3];
		uint32_t pvs_gen = pt_cluster_pvs_generation();
		int have_cell_pvs = 0, have_vis_prev = 0;
		int vis_prev_idx = pt.regir_vis_parity;
		uint32_t shift0 = 0u, shift1 = 0u;
		int use_di_vis_early = pt.unified_di_on && !use_fused_di;

		regir_c0_grid[0] = (int32_t)floorf(eye[0] / c0_cell);
		regir_c0_grid[1] = (int32_t)floorf(eye[1] / c0_cell);
		regir_c0_grid[2] = (int32_t)floorf(eye[2] / c0_cell);
		regir_c1_grid[0] = (int32_t)floorf(eye[0] / c1_cell);
		regir_c1_grid[1] = (int32_t)floorf(eye[1] / c1_cell);
		regir_c1_grid[2] = (int32_t)floorf(eye[2] / c1_cell);
		c0_origin[0] = (float)regir_c0_grid[0] * c0_cell - 8.0f * c0_cell;
		c0_origin[1] = (float)regir_c0_grid[1] * c0_cell - 8.0f * c0_cell;
		c0_origin[2] = (float)regir_c0_grid[2] * c0_cell - 4.0f * c0_cell;
		c1_origin[0] = (float)regir_c1_grid[0] * c1_cell - 8.0f * c1_cell;
		c1_origin[1] = (float)regir_c1_grid[1] * c1_cell - 8.0f * c1_cell;
		c1_origin[2] = (float)regir_c1_grid[2] * c1_cell - 4.0f * c1_cell;

		if (!pt.regir || !pt.regir_cell_pvs || !pt.regir_vis[0] || !pt.regir_vis[1])
		{
			xgpu_vulkan_buffer_async_hint(1);
			if (!pt.regir)
				pt.regir = xgpu_vulkan_lt2_buffer(regir_bytes);
			if (!pt.regir_cell_pvs)
				pt.regir_cell_pvs = xgpu_vulkan_lt2_buffer(regir_aux_bytes);
			if (!pt.regir_vis[0])
				pt.regir_vis[0] = xgpu_vulkan_lt2_buffer(regir_aux_bytes);
			if (!pt.regir_vis[1])
				pt.regir_vis[1] = xgpu_vulkan_lt2_buffer(regir_aux_bytes);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (pt.regir)
		{
			int reuse_async = 0;

			/* 1. Per-cell BSP Cluster PVS table (64 KB, rebuilt only on cell shift or BSP change). */
			if (pt_cluster_pvs_ready() && pt.regir_cell_pvs)
			{
				if (!pt.regir_pvs_valid || pt.regir_pvs_gen != pvs_gen ||
					memcmp(pt.regir_pvs_c0, regir_c0_grid, sizeof(regir_c0_grid)) != 0 ||
					memcmp(pt.regir_pvs_c1, regir_c1_grid, sizeof(regir_c1_grid)) != 0)
				{
					static uint32_t regir_pvs_scratch[PT_PVS_REGIR_TOTAL_CELLS * PT_PVS_MASK_WORDS];

					pt_cluster_pvs_build_regir_cells(c0_origin, c0_cell, c1_origin, c1_cell, regir_pvs_scratch);
					if (xgpu_vulkan_lt2_buffer_write(frame, pt.regir_cell_pvs, 0u,
						regir_pvs_scratch, regir_aux_bytes))
					{
						memcpy(pt.regir_pvs_c0, regir_c0_grid, sizeof(regir_c0_grid));
						memcpy(pt.regir_pvs_c1, regir_c1_grid, sizeof(regir_c1_grid));
						pt.regir_pvs_gen = pvs_gen;
						pt.regir_pvs_valid = 1;
					}
				}
				if (pt.regir_pvs_valid)
				{
					xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_CELL_PVS, pt.regir_cell_pvs);
					have_cell_pvs = 1;
				}
			}

			/* 2. Online visibility feedback (4-frame rolling window):
			 * Accumulate vis_mask + occ_mask over 4 frames (a full ver_cadence cycle) before
			 * swapping PREV/CURR so converged visible pixels never oscillate out of vis_mask. */
			if (use_di_vis_early && pt.regir_vis[regir_vis_curr_idx])
			{
				int same_scene = !frame->cut && pt.regir_vis_curr_mesh == regir_bsp_mesh &&
					pt.regir_vis_curr_lamps == regir_lamp_count && pt.regir_vis_curr_gen == generation;
				int grid_shifted = memcmp(pt.regir_vis_curr_c0, regir_c0_grid, sizeof(regir_c0_grid)) != 0 ||
					memcmp(pt.regir_vis_curr_c1, regir_c1_grid, sizeof(regir_c1_grid)) != 0;
				int need_clear = (pt.regir_vis_window_frames <= 0) || !same_scene || grid_shifted;

				/* On a smooth cell-grid shift, promote the accumulated CURR window to PREV
				 * before clearing the other buffer so moving across a 3 wu cell never drops vis. */
				if (need_clear && same_scene && grid_shifted && pt.regir_vis_window_frames > 0)
				{
					pt.regir_vis_parity = regir_vis_curr_idx;
					vis_prev_idx = pt.regir_vis_parity;
					regir_vis_curr_idx = vis_prev_idx ^ 1;
					pt.regir_vis_valid = 1;
					memcpy(pt.regir_vis_c0, pt.regir_vis_curr_c0, sizeof(pt.regir_vis_c0));
					memcpy(pt.regir_vis_c1, pt.regir_vis_curr_c1, sizeof(pt.regir_vis_c1));
					pt.regir_vis_mesh = pt.regir_vis_curr_mesh;
					pt.regir_vis_lamps = pt.regir_vis_curr_lamps;
					pt.regir_vis_gen = pt.regir_vis_curr_gen;
					pt.regir_vis_window_frames = 0;
				}
				else if (need_clear)
				{
					pt.regir_vis_window_frames = 0;
				}

				xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_VIS_CURR, pt.regir_vis[regir_vis_curr_idx]);
				if (!need_clear || lt2_fill(frame, PT_BUF_REGIR_VIS_CURR, 0u, regir_aux_bytes, 0u, NULL))
				{
					wf.seed[3] |= PT_FLAG_REGIR_VIS;
					writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(PT_BUF_REGIR_VIS_CURR);
					writes_di_vis[di_vis_wc++] = LT2_WRITES_BUFFER(PT_BUF_REGIR_VIS_CURR);
					regir_vis_recording = 1;
				}
			}
			if (pt.regir_vis_valid && !frame->cut && pt.regir_vis[vis_prev_idx] &&
				pt.regir_vis_mesh == regir_bsp_mesh && pt.regir_vis_lamps == regir_lamp_count &&
				pt.regir_vis_gen == generation)
			{
				int32_t dx0 = regir_c0_grid[0] - pt.regir_vis_c0[0];
				int32_t dy0 = regir_c0_grid[1] - pt.regir_vis_c0[1];
				int32_t dz0 = regir_c0_grid[2] - pt.regir_vis_c0[2];
				int32_t dx1 = regir_c1_grid[0] - pt.regir_vis_c1[0];
				int32_t dy1 = regir_c1_grid[1] - pt.regir_vis_c1[1];
				int32_t dz1 = regir_c1_grid[2] - pt.regir_vis_c1[2];

				if (dx0 > -16 && dx0 < 16 && dy0 > -16 && dy0 < 16 && dz0 > -8 && dz0 < 8 &&
					dx1 > -16 && dx1 < 16 && dy1 > -16 && dy1 < 16 && dz1 > -8 && dz1 < 8)
				{
					shift0 = ((uint32_t)(dx0 & 0xFF)) | (((uint32_t)(dy0 & 0xFF)) << 8u) |
						(((uint32_t)(dz0 & 0xFF)) << 16u);
					shift1 = ((uint32_t)(dx1 & 0xFF)) | (((uint32_t)(dy1 & 0xFF)) << 8u) |
						(((uint32_t)(dz1 & 0xFF)) << 16u);
					xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_VIS_PREV, pt.regir_vis[vis_prev_idx]);
					have_vis_prev = 1;
				}
			}

			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_READ, pt.regir);
			if (pt.regir_async_ready && !frame->cut && pt.regir_async_mesh == regir_bsp_mesh &&
				pt.regir_async_lamps == regir_lamp_count && pt.regir_async_gen == generation &&
				pt.regir_async_pvs_gen == pvs_gen)
			{
				float dx = eye[0] - pt.regir_async_eye[0];
				float dy = eye[1] - pt.regir_async_eye[1];
				float dz = eye[2] - pt.regir_async_eye[2];

				if (dx * dx + dy * dy + dz * dz <= 144.0f)
					reuse_async = 1;
			}
			pt.regir_async_ready = 0;
			/* Rebuild ReGIR fresh every frame when async isn't reused (never freeze the
			 * 64-slot draw table across 4 frames, which created a 15 Hz beat on near lights). */
			if (reuse_async)
				use_regir = 1;
			else
			{
				uint32_t regir_groups[3] = { (4096u * 64u) / 64u, 1u, 1u };
				int writes_regir[1] = { LT2_WRITES_BUFFER(LT2_BUFFER_PT_SECONDARY_READ) };
				struct pt_wf_args wf_regir = wf;

				wf_regir.wf[0] = (have_cell_pvs ? 1u : 0u) | (have_vis_prev ? 2u : 0u);
				wf_regir.wf[1] = have_vis_prev ? shift0 : 0u;
				wf_regir.wf[2] = have_vis_prev ? shift1 : 0u;
				if (xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_regir_build.comp", regir_groups, &wf_regir,
					sizeof(wf_regir), writes_regir, 1))
				{
					use_regir = 1;
					pt.regir_inline_valid = 1;
					pt.regir_inline_age = 0;
					memcpy(pt.regir_inline_c0, regir_c0_grid, sizeof(regir_c0_grid));
					pt.regir_inline_mesh = regir_bsp_mesh;
					pt.regir_inline_lamps = regir_lamp_count;
					pt.regir_inline_gen = generation;
					pt.regir_inline_pvs_gen = pvs_gen;
				}
			}
			if (use_regir && xgpu_vulkan_async_images_available() &&
				xgpu_vulkan_lt2_bake_lamps() && xgpu_vulkan_lt2_bake_lamp_bvh())
			{
				struct pt_wf_args next_wf = wf;
				int next_use_curr = regir_vis_recording &&
					(!pt.regir_vis_valid || (pt.regir_vis_window_frames + 1) >= 4);
				int next_has_vis = next_use_curr || have_vis_prev;

				next_wf.seed[0] = wf.seed[0] + 1u;
				next_wf.wf[0] = (have_cell_pvs ? 1u : 0u) | (next_has_vis ? 2u : 0u);
				next_wf.wf[1] = (!next_use_curr && have_vis_prev) ? shift0 : 0u;
				next_wf.wf[2] = (!next_use_curr && have_vis_prev) ? shift1 : 0u;
				memcpy(pt.regir_async_own, &next_wf, sizeof(pt.regir_async_own));
				pt.regir_async_eye[0] = eye[0];
				pt.regir_async_eye[1] = eye[1];
				pt.regir_async_eye[2] = eye[2];
				pt.regir_async_mesh = regir_bsp_mesh;
				pt.regir_async_lamps = regir_lamp_count;
				pt.regir_async_gen = generation;
				pt.regir_async_pvs_gen = pvs_gen;
				pt.regir_async_has_pvs = have_cell_pvs;
				pt.regir_async_vis_buf = next_use_curr ? pt.regir_vis[regir_vis_curr_idx] :
					(have_vis_prev ? pt.regir_vis[vis_prev_idx] : NULL);
				pt.regir_async_pending = 1;
			}
		}
	}
	else
		pt.regir_async_ready = 0;
	/* Do NOT overlap volumetric air with Wavefront PT (both hammer RT Cores + TLAS L2):
	 * air runs either via 1-frame reprojected DLSS-RR async compute (overlapped with Tensor
	 * Cores) or inline right before lt2_pt_wf_reuse.comp. */
	{
		/* Pass WF_BUF_HITS DI-visibility ray capacity in w (bit 31 clear) when not probing. */
		wf.wf[3] = pt.probe_xy ? pt.probe_xy : hits_cap;
		if (pt.probe_xy && !lt2_fill(frame, slot_counts, PT_WF_COUNT_BYTES, PT_WF_PROBE_BYTES, 0, NULL))
			return 0;

		/* Select one producer/consumer pair. Specialize lt2_pt_wf_di_unified.comp on
		 * (rr_guides | (use_vis_mask << 1) | (use_regir << 2) | (has_sun << 3)) so AMD/non-RR drops
		 * dead DLSS-RR VGPRs, ReGIR compiles out the 8x8 tile visibility barrier, and indoor scenes
		 * compile out outdoor_sun_dom completely. */
		{
			char di_key[64];
			uint32_t di_spec = (fuse_rr_guides ? 1u : 0u) |
				((!use_regir && use_lamp_bvh && regir_lamp_count > 512u) ? 2u : 0u) |
				(use_regir ? 4u : 0u) |
				(has_sun_early ? 8u : 0u);
			uint32_t di_groups[3] = {
				use_checker_di ? (((rect_w + 1u) / 2u + 7u) / 8u) : groups[0],
				use_quad_di ? (((rect_h + 1u) / 2u + 7u) / 8u) : groups[1], 1u
			};
			const char *di_kernel = pt.unified_di_on
				? pt_kernel_key(PT_K_WF_DI_UNIFIED, di_spec, di_key, sizeof(di_key))
				: "lt2_pt_wf_di.comp";

			if (!use_fused_di && !use_fused_decoupled_di && !xgpu_vulkan_lt2_dispatch(frame, di_kernel,
				di_groups, &wf, sizeof(wf), writes_di, di_wc))
				return 0;
		}
		{
			uint32_t curr_vis_off = (272u + (wf.seed[0] & 1u) * 2u) * 4u;
			uint32_t prev_vis_off = (272u + ((wf.seed[0] ^ 1u) & 1u) * 2u) * 4u;

			if (!lt2_fill(frame, slot_counts, curr_vis_off, 8u, 0, NULL))
				return 0;
			if (!frame_history && !lt2_fill(frame, slot_counts, prev_vis_off, 8u, 1u, NULL))
				return 0;
		}
		{
		for (y0 = (uint32_t)frame->rectangle[1]; y0 < (uint32_t)frame->rectangle[3]; y0 += stripe_h)
		{
			uint32_t y1 = y0 + stripe_h;
			uint32_t raygen_groups[3], combine_groups[3];
			int bsp_wc = 1, model_wc = 1, combine_wc = 2;

			if (y1 > (uint32_t)frame->rectangle[3])
				y1 = (uint32_t)frame->rectangle[3];
			raygen_groups[0] = use_checker_di ? (((rect_w + 1u) / 2u + 7u) / 8u) : groups[0];
			raygen_groups[1] = use_quad_di ? (((y1 - y0 + 1u) / 2u + 7u) / 8u) : ((y1 - y0 + 7u) / 8u);
			raygen_groups[2] = 1u;
			combine_groups[0] = (rect_w + 15u) / 16u;
			combine_groups[1] = (y1 - y0 + 7u) / 8u;
			combine_groups[2] = 1u;
			wf.wf[0] = y0;
			wf.wf[1] = y1;
			wf.wf[2] = max_rays;
			if (use_sharc)
			{
				writes_shade_bsp[bsp_wc++] = LT2_WRITES_BUFFER(slot_sharc);
				writes_shade_model[model_wc++] = LT2_WRITES_BUFFER(slot_sharc);
			}
			if (use_secondary && !sec_budget)
				writes_shade_bsp[bsp_wc++] = LT2_WRITES_BUFFER(LT2_BUFFER_PT_SECONDARY_WRITE);
			if (use_restir_gi)
			{
				writes_shade_bsp[bsp_wc++] = img_gi_res_pos_curr;
				writes_shade_model[model_wc++] = img_gi_res_pos_curr;
			}
			if (use_restir_spec)
			{
				writes_shade_bsp[bsp_wc++] = img_spec_res_pos_curr;
				writes_shade_bsp[bsp_wc++] = img_spec_res_rad_curr;
				writes_shade_model[model_wc++] = img_spec_res_pos_curr;
				writes_shade_model[model_wc++] = img_spec_res_rad_curr;
			}
			writes_combine[0] = LT2_IMAGE_FINAL;
			writes_combine[1] = LT2_IMAGE_META;
			if (fuse_rr_guides)
				writes_combine[combine_wc++] = LT2_IMAGE_PT_RR_DISTANCE;
			if (use_restir_gi)
				writes_combine[combine_wc++] = img_gi_res_pos_curr;
			if (use_restir_spec)
			{
				writes_combine[combine_wc++] = img_spec_res_pos_curr;
				writes_combine[combine_wc++] = img_spec_res_rad_curr;
			}
			if (!lt2_fill(frame, slot_counts, 0, use_ray_sort ? 576u : 64u, 0, NULL))
				return 0;
			{
				char di_shade_key[64];
				const char *di_shade_kernel;
				int has_sun = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
					!pt.sun_absent_this_frame;
				/* Wave 75: Always use zero-rayQueryEXT decoupled DI shading + compacted indirect
				 * lt2_pt_wf_di_vis.comp (which already handles both lamp and sun shadow rays),
				 * eliminating monolithic BVH/IR3 register spills on sunlit outdoor/transition frames. */
				int use_di_vis = pt.unified_di_on && !use_fused_di;

				if (use_di_vis && !lt2_fill(frame, slot_counts, 276u * 4u, 20u, 0, NULL))
					return 0;
				if (use_fused_di)
				{
					uint32_t fused_spec = ((xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled()) ? 1u : 0u) |
						(use_fused_resolve ? 2u : 0u) |
						(use_ray_sort ? 4u : 0u) |
						(rr ? 8u : 0u) |
						(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 16u : 0u) |
						(use_regir ? 32u : 0u);

					di_shade_kernel = pt_kernel_key(PT_K_WF_DI_FUSED, fused_spec, di_shade_key, sizeof(di_shade_key));
				}
				else if (use_fused_decoupled_di)
				{
					uint32_t fused_dec_spec = (fuse_rr_guides ? 1u : 0u) |
						(use_fused_resolve ? 2u : 0u) |
						(rr ? 8u : 0u) |
						(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 16u : 0u) |
						(use_regir ? 32u : 0u) |
						(has_sun ? 64u : 0u);

					di_shade_kernel = pt_kernel_key(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_spec,
						di_shade_key, sizeof(di_shade_key));
				}
				else if (pt.unified_di_on)
				{
					if (use_di_vis)
					{
						uint32_t shade_spec = (has_sun ? 1u : 0u) |
							(use_fused_resolve ? 2u : 0u) |
							(use_ray_sort ? 4u : 0u) |
							(rr ? 8u : 0u) |
							(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 16u : 0u);

						di_shade_kernel = pt_kernel_key(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, shade_spec,
							di_shade_key, sizeof(di_shade_key));
					}
					else
						di_shade_kernel = "lt2_pt_wf_di_shade_unified.comp";
				}
				else
					di_shade_kernel = "lt2_pt_wf_di_shade.comp";
				if (!xgpu_vulkan_lt2_dispatch(frame, di_shade_kernel,
					raygen_groups, &wf, sizeof(wf), writes_di_raygen, di_raygen_wc))
					return 0;
				if (use_di_vis &&
					!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_pt_wf_di_vis.comp",
						slot_counts, 276u * 4u, &wf, sizeof(wf), writes_di_vis, di_vis_wc))
					return 0;
				if (split_bounce)
				{
					char bounce_key[64];
					uint32_t bounce_groups[3];
					uint32_t bounce_spec = (use_fused_resolve ? 1u : 0u) |
						(use_ray_sort ? 2u : 0u) |
						(rr ? 4u : 0u);
					const char *bounce_kernel = pt_kernel_key(PT_K_WF_BOUNCE_RAYGEN, bounce_spec,
						bounce_key, sizeof(bounce_key));

					if (!rr && half_res_buf && use_checker_di && !use_quad_di)
					{
						uint32_t stripe_rows = y1 - y0;
						uint32_t even_wg_y = (((stripe_rows + 1u) / 2u) + 7u) / 8u;
						uint32_t odd_wg_y = ((stripe_rows / 2u) + 7u) / 8u;

						bounce_groups[0] = raygen_groups[0];
						bounce_groups[1] = even_wg_y + odd_wg_y;
						bounce_groups[2] = 1u;
					}
					else
					{
						bounce_groups[0] = raygen_groups[0];
						bounce_groups[1] = raygen_groups[1];
						bounce_groups[2] = 1u;
					}
					/* Stage 1C (di_vis) and Stage 2A (bounce_raygen) touch strictly disjoint
					 * buffers, images, and WF_BUF_COUNTS words; overlap RT-core shadow traversal
					 * concurrently with ALU bounce raygen with zero barrier between them. */
					if (!xgpu_vulkan_lt2_dispatch_nobarrier(frame, bounce_kernel,
						bounce_groups, &wf, sizeof(wf), writes_bounce, bounce_wc))
						return 0;
				}
			}
			if (use_ser)
			{
				if (!lt2_dispatch_ser_bounce(frame, slot_counts, &wf, sizeof(wf)))
					return 0;
			}
			else
			{
				if (use_ray_sort)
				{
					uint32_t sort_prefix_groups[3] = { 1u, 1u, 1u };
					int writes_sort_prefix[1] = { LT2_WRITES_BUFFER(slot_counts) };
					int writes_sort_scatter[2] = { LT2_WRITES_BUFFER(slot_counts), LT2_WRITES_BUFFER(slot_ray_order) };

					if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_wf_sort_prefix.comp", sort_prefix_groups, &wf, sizeof(wf),
						writes_sort_prefix, 1))
						return 0;
					if (!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_pt_wf_sort_scatter.comp", slot_counts, 0, &wf, sizeof(wf),
						writes_sort_scatter, 2))
						return 0;
				}
				{
					struct xgpu_vulkan_capabilities caps;
					const char *trace_kernel;

					xgpu_vulkan_capabilities(&caps);
					trace_kernel = caps.ray_tracing_position_fetch
						? "lt2_pt_wf_trace_posfetch.comp" : "lt2_pt_wf_trace.comp";
					if (!xgpu_vulkan_lt2_dispatch_indirect(frame, trace_kernel, slot_counts, 0, &wf, sizeof(wf),
						writes_trace, trace_wc))
						return 0;
				}
				{
					char bsp_key[64], model_key[64];
					uint32_t sec_spec = ((xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled()) ? 1u : 0u) |
						(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 2u : 0u);

					if (!xgpu_vulkan_lt2_dispatch_indirect(frame,
						pt_kernel_key(PT_K_WF_SHADE_BSP, sec_spec, bsp_key, sizeof(bsp_key)),
						slot_counts, 16, &wf, sizeof(wf), writes_shade_bsp, bsp_wc))
						return 0;
					/* BSP and model hits have strictly disjoint ray_idx / pixel writes (and atomic SHaRC):
					 * overlap shade_model concurrently with shade_bsp with zero barrier between them. */
					if (!xgpu_vulkan_lt2_dispatch_indirect_nobarrier(frame,
						pt_kernel_key(PT_K_WF_SHADE_MODEL, sec_spec, model_key, sizeof(model_key)),
						slot_counts, 32, &wf, sizeof(wf), writes_shade_model, model_wc))
						return 0;
				}
			}
			if (!use_fused_resolve && !xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_wf_combine.comp", combine_groups, &wf,
				sizeof(wf), writes_combine, combine_wc))
				return 0;
		}
		if (sun_probe_this_frame && !pt.sun_absent_this_frame)
			pt_sun_vis_capture(frame);
		}
	}
	if (use_restir_gi || use_restir_spec || use_fused_resolve)
	{
		char resolve_rr_key[64];
		int reuse_wc = 1, fuse_compose = rr && fuse_compose_ready;
		uint32_t res_spec = (fuse_rr_guides ? 1u : 0u) | (fuse_compose ? 2u : 0u);
		const char *resolve_kernel = use_fused_resolve ?
			((use_restir_gi || use_restir_spec)
				? pt_kernel_key(PT_K_WF_RESOLVE_RR, res_spec, resolve_rr_key, sizeof(resolve_rr_key))
				: "lt2_pt_wf_compose_rr.comp") :
			"lt2_pt_wf_reuse.comp";

		/* Run deferred volumetric air + volume grid/sun BEFORE reuse/resolve so fused PT compose
		 * reads this frame's live fog grid & sun-in-fog directly and eliminates AO compose.
		 * Skip lt2_lights_air completely when no fog, weather, or lit transparents consume it;
		 * otherwise overlap it on async compute with DLSS-RR or FSR 4 when active. */
		if (air_kicked && *air_kicked < 2)
		{
			if (!xgpu_vulkan_lt2_lights_air_needed(frame))
				*air_kicked = 2;
			else if (xgpu_vulkan_lt2_lights_air_use_async(frame))
				*air_kicked = 3;
			else
			{
				xgpu_vulkan_lt2_lights_air(frame);
				*air_kicked = 2;
			}
			lt2.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(frame) : 0;
			if (!lt2.volume)
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_VOLUME + 0, NULL);
			lt2.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
			lt2.prev_volume_sun = lt2.light_read.reads[7] != NULL;
		}

		/* Pre-DLSS-RR stochastic volumetric floor fog path tracer (lt2_pt_volume.comp):
		 * 0.00 ms no-op on non-planar maps; writes (S, T) to LT2_IMAGE_PT_VOLUME before compose. */
		(void)xgpu_vulkan_lt2_pt_volume_draw(frame, use_sharc && pt.sharc != NULL);

		/* Keep the independent temporal reservoirs for the next frame. Feeding
		 * spatial winners back counts copies of the same path as new samples. */
		if (use_half_resolve)
		{
			uint32_t half_groups[3] = {
				((rect_w + 1u) / 2u + 7u) / 8u,
				((rect_h + 1u) / 2u + 7u) / 8u,
				1u
			};
			int writes_half_vis[1] = { LT2_IMAGE_OWN_MOVERS + 3 };

			if (!lt2_fill(frame, slot_counts, 0, 16u, 0, NULL))
				return 0;
			reuse_wc = 0;
			writes_reuse[reuse_wc++] = LT2_IMAGE_OWN_MOVERS + 3; /* WF_IMG_INDIRECT_HALF */
			writes_reuse[reuse_wc++] = LT2_IMAGE_META;
			writes_reuse[reuse_wc++] = LT2_WRITES_BUFFER(slot_counts);
			writes_reuse[reuse_wc++] = LT2_WRITES_BUFFER(slot_rays);
			writes_reuse[reuse_wc++] = LT2_WRITES_BUFFER(slot_hits);
			if (use_restir_gi)
				writes_reuse[reuse_wc++] = img_gi_res_pos_curr;
			if (use_restir_spec)
			{
				writes_reuse[reuse_wc++] = img_spec_res_pos_curr;
				writes_reuse[reuse_wc++] = img_spec_res_rad_curr;
			}
			wf.wf[3] = pt.spec_max_m;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_wf_half_resolve.comp",
				half_groups, &wf, sizeof(wf), writes_reuse, reuse_wc) ||
				!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_pt_wf_half_vis.comp",
					slot_counts, 0, &wf, sizeof(wf), writes_half_vis, 1))
			{
				pt.gi_valid = 0;
				pt.spec_valid = 0;
				return 0;
			}
			pt.wf_half_resolve_this_frame = 1;
			pt.wf_checker_this_frame = use_checker_di;
			pt.wf_quad_this_frame = use_quad_di;
			pt.wf_checker_seed = wf.seed[0];
			pt.wf_half_max_rays = max_rays;
		}
		else
		{
			writes_reuse[0] = LT2_IMAGE_FINAL;
			if (use_fused_resolve)
			{
				writes_reuse[reuse_wc++] = LT2_IMAGE_META;
				if (use_restir_gi)
					writes_reuse[reuse_wc++] = img_gi_res_pos_curr;
				if (use_restir_spec)
				{
					writes_reuse[reuse_wc++] = img_spec_res_pos_curr;
					writes_reuse[reuse_wc++] = img_spec_res_rad_curr;
				}
			}
			if (fuse_rr_guides)
				writes_reuse[reuse_wc++] = LT2_IMAGE_PT_RR_DISTANCE;
			if (fuse_compose)
			{
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, pt.compose_into);
				writes_reuse[reuse_wc++] = LT2_IMAGE_COMPOSE_OUT;
				wf.seed[3] |= 32768u; /* WF_FLAG_COMPOSE_OUT */
				if (pt.compose_clear)
					wf.seed[3] |= 65536u; /* WF_FLAG_COMPOSE_CLEAR */
				if (lt2.light_read.reads[7])
					wf.seed[3] |= 131072u; /* WF_FLAG_COMPOSE_AIR */
				if (fuse_rr_guides && pt.rr_pre_transp)
				{
					writes_reuse[reuse_wc++] = img_pre_transp;
					wf.seed[3] |= 524288u; /* WF_FLAG_PRE_TRANSP */
				}
				if (pt_decal_light)
				{
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, pt_decal_light);
					wf.seed[3] |= PT_FLAG_DECAL_LIGHT;
				}
			}
			if (use_fused_resolve)
				wf.wf[3] = pt.spec_max_m;
			if (!xgpu_vulkan_lt2_dispatch(frame, resolve_kernel,
				groups, &wf, sizeof(wf), writes_reuse, reuse_wc))
			{
				if (fuse_compose)
					xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
				pt.gi_valid = 0;
				pt.spec_valid = 0;
				return 0;
			}
			if (fuse_compose)
			{
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
				pt.composed_in_lt2 = 1;
			}
		}
		pt.gi_valid = use_restir_gi;
		pt.spec_valid = use_restir_spec;
	}
	else
	{
		pt.gi_valid = 0;
		pt.spec_valid = 0;
	}
	if (pt.probe_xy)
		pt_probe_read(frame);
	pt.sharc_async_pending = 0;
	if (use_sharc)
	{
		sharc_params[0] = 0u;
		if (pt.sharc_adapt_frames > 0)
		{
			sharc_params[1] = 8u;
			sharc_params[2] = 16u;
			pt.sharc_adapt_frames--;
		}
		else
		{
			sharc_params[1] = 64u;
			sharc_params[2] = 180u;
		}
		/* Wave 74: Only piggyback sharc_resolve onto the async compute batch when volumetric air
		 * is also going async (air_kicked == 3); never split the graphics queue mid-frame for 0.04 ms. */
		if (air_kicked && *air_kicked == 3 && xgpu_vulkan_async_images_available())
		{
			memcpy(pt.sharc_async_params, sharc_params, sizeof(sharc_params));
			pt.sharc_async_pending = 1;
		}
		else if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups, sharc_params,
			sizeof(sharc_params), writes_sharc, 1))
			return 0;
	}
	pt.di_parity = curr_idx;
	pt.di_valid = 1;
	pt.wf_ran_this_frame = 1;
	if (regir_vis_recording)
	{
		memcpy(pt.regir_vis_curr_c0, regir_c0_grid, sizeof(regir_c0_grid));
		memcpy(pt.regir_vis_curr_c1, regir_c1_grid, sizeof(regir_c1_grid));
		pt.regir_vis_curr_mesh = regir_bsp_mesh;
		pt.regir_vis_curr_lamps = regir_lamp_count;
		pt.regir_vis_curr_gen = generation;
		pt.regir_vis_window_frames++;
		if (!pt.regir_vis_valid || pt.regir_vis_window_frames >= 4)
		{
			pt.regir_vis_parity = regir_vis_curr_idx;
			pt.regir_vis_valid = 1;
			memcpy(pt.regir_vis_c0, regir_c0_grid, sizeof(regir_c0_grid));
			memcpy(pt.regir_vis_c1, regir_c1_grid, sizeof(regir_c1_grid));
			pt.regir_vis_mesh = regir_bsp_mesh;
			pt.regir_vis_lamps = regir_lamp_count;
			pt.regir_vis_gen = generation;
			pt.regir_vis_window_frames = 0;
		}
	}
	pt_di_remember(frame, number, generation);
	if (use_secondary)
	{
		if (!sec_budget)
		{
			struct xgpu_vulkan_buffer *previous = pt.secondary_read;

			pt.secondary_read = pt.secondary_write;
			pt.secondary_write = previous;
		}
		pt.feedback_valid = 1;
		pt_feedback_remember(frame, number, generation);
	}
	if (fuse_rr_guides)
	{
		struct xgpu_vulkan_dlss_pt_frame guides = { 0 };

		guides.normal_roughness = pt.rr_guides[0];
		guides.diffuse_albedo = pt.rr_guides[1];
		guides.specular_albedo = pt.rr_guides[2];
		guides.hit_distance = pt.rr_guides[3];
		guides.linear_depth = pt.rr_depth;
		guides.pre_transp = pt.composed_in_lt2 ? pt.rr_pre_transp : NULL;
		if (frame->common && (frame->common->sky[1] & 1u) != 0u && pt.composed_in_lt2)
			guides.linear_output = 2;
		else
		{
			const char *lin_env = getenv("HALO_PT_LINEAR_RR_OUT");
			guides.linear_output = (!pt.reference && !(lin_env && !strcmp(lin_env, "0"))) ? 1 : 0;
		}
		memcpy(guides.camera, frame->pass->camera, sizeof(guides.camera));
		memcpy(guides.rectangle, frame->full_rectangle, sizeof(guides.rectangle));
		guides.reset = frame->cut;
		xgpu_vulkan_dlss_pt_frame(&guides);
		if (rr_guides_done)
			*rr_guides_done = 1;
	}
	if (!pt.wavefront_logged)
	{
		uint64_t wf_bytes = pt_wf_queue_bytes(pt.wf_stripe_pixels, pt.wf_stripe_rays, use_ray_sort) +
			(pt.wf_stripe_hits > pt.wf_stripe_rays ?
				(uint64_t)(pt.wf_stripe_hits - pt.wf_stripe_rays) * PT_WF_HIT_BYTES : 0u);
		host_logf(HOST_LOG_INFO, "vulkan: PT wavefront pipeline active (%s%s%s + %s%u-row%s, %.1f MiB queues, %s, %s%s%s)",
			pt.unified_di_on ? "Unified ReSTIR DI" : "ReSTIR DI",
			use_restir_gi ? " + ReSTIR GI" : "", use_restir_spec ? " + ReSTIR Glossy" : "",
			stripe_h >= rect_h ? "single full-frame " : "", stripe_h,
			stripe_h >= rect_h ? " stripe" : " stripes",
			(double)wf_bytes / (1024.0 * 1024.0), use_ray_sort ? "128-bin ray sort" : "8 ray buckets",
			rr ? "RR" : "local resolve", use_secondary ? ", secondary guided" : "", use_sharc ? ", SHaRC" : "");
		pt.wavefront_logged = 1;
	}
	return 1;
}

static int pt_feedback_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr,
	struct pt_trace_args *args)
{
	uint64_t number = xgpu_vulkan_frame_number(), generation = xgpu_vulkan_lt2_bake_lamps_generation();
	int history = pt_feedback_continues(frame, number, generation);

	pt.feedback_valid = 0;
	if (pt.secondary_mode)
		pt.feedback_valid = pt_secondary_trace(frame, groups, rr, history, args);
	else if (pt_build_feedback(frame, args->seed[0], history))
	{
		const char *trace = rr ? "lt2_pt_rr_feedback.comp" : "lt2_pt_feedback.comp";
		int writes[] = { LT2_IMAGE_FINAL, LT2_IMAGE_META, LT2_IMAGE_PT_FEEDBACK_SAMPLES };

		args->read[2] = pt.feedback_candidates;
		args->read[3] = pt.feedback_mode == 2;
		pt.feedback_valid = xgpu_vulkan_lt2_dispatch(frame, trace, groups, args, sizeof(*args), writes, 3);
		if (pt.feedback_valid && !pt.feedback_logged)
		{
			host_logf(HOST_LOG_INFO, "vulkan: PT visible emitter feedback %s dispatched, %d candidate(s) "
				"on primaries with history", args->read[3] ? "on" : "control", pt.feedback_candidates);
			pt.feedback_logged = 1;
		}
	}
	if (pt.feedback_valid)
		pt_feedback_remember(frame, number, generation);
	return pt.feedback_valid;
}

/* At the raster size used by NGX, including where lt2 shaded fewer texels.
   A failed allocation or dispatch leaves the normal playable resolve selected. */
static int pt_pack_rr_guides(struct xgpu_vulkan_lt2_frame *frame, int read_flags)
{
	struct xgpu_vulkan_dlss_pt_frame guides = { 0 };
	struct { int32_t full[4], corners[4], read[4]; } params = { 0 };
	int writes[] = { LT2_IMAGE_PT_RR_NORMAL, LT2_IMAGE_PT_RR_DIFFUSE, LT2_IMAGE_PT_RR_SPECULAR,
		LT2_IMAGE_PT_RR_DISTANCE, LT2_IMAGE_FINAL, LT2_IMAGE_META };
	uint32_t groups[3];
	int i;

	for (i = 0; i < 4; ++i)
	{
		uint8_t format = writes[i] == LT2_IMAGE_PT_RR_DISTANCE ? XGPU_VULKAN_FORMAT_R16F :
			XGPU_VULKAN_FORMAT_RGBA16F;
		pt.rr_guides[i] = xgpu_vulkan_lt2_image(pt.rr_guides[i], format, frame->full_width, frame->full_height);
		if (!pt.rr_guides[i] || !xgpu_vulkan_image_storage(pt.rr_guides[i]))
			return 0;
		xgpu_vulkan_lt2_set_image(frame, writes[i], pt.rr_guides[i]);
	}
	memcpy(params.full, frame->full_rectangle, sizeof(params.full));
	memcpy(params.corners, frame->pass->corners, sizeof(params.corners));
	params.read[0] = frame->scale;
	params.read[1] = read_flags | 16; /* LT2_READ_PT_RR */
	groups[0] = (uint32_t)(params.full[2] - params.full[0] + 7) / 8;
	groups[1] = (uint32_t)(params.full[3] - params.full[1] + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_guides.comp", groups, &params, sizeof(params), writes, 6))
		return 0;
	guides.normal_roughness = pt.rr_guides[0];
	guides.diffuse_albedo = pt.rr_guides[1];
	guides.specular_albedo = pt.rr_guides[2];
	guides.hit_distance = pt.rr_guides[3];
	memcpy(guides.camera, frame->pass->camera, sizeof(guides.camera));
	memcpy(guides.rectangle, params.full, sizeof(guides.rectangle));
	guides.reset = frame->cut;
	xgpu_vulkan_dlss_pt_frame(&guides);
	return 1;
}

static int pt_linear_hdr_env_on(void)
{
	const char *lin = getenv("HALO_PT_LINEAR_HDR");
	const char *post_rr = getenv("HALO_PT_POST_RR_TRANSPARENTS");
	const char *fused = getenv("HALO_PT_FUSED_COMPOSE");
	const char *skip_tm = getenv("HALO_TONE_MAP_SKIP");
	const char *hl = getenv("HALO_LT2_HIGHLIGHT_VIEW");

	if (lin && !strcmp(lin, "0"))
		return 0;
	if (post_rr && !strcmp(post_rr, "0"))
		return 0;
	if (fused && !strcmp(fused, "0"))
		return 0;
	if (skip_tm && !strcmp(skip_tm, "1"))
		return 0;
	if (hl && atoi(hl) != 0)
		return 0;
	return 1;
}

static int lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	static struct lt2_internal internal;
	static struct xgpu_vulkan_lt2_common common;
	static double start, before;
	static int before_game = -1;
	int game;
	struct xgpu_vulkan_lt2_frame frame;
	struct xgpu_vulkan_image *materials[3];
	const struct xgpu_vulkan_image_description *size;
	unsigned char *bytes;
	double now;
	uint32_t groups[3];
	int photo_active = photo_mode.active != 0u;
	int photo_accum = photo_active && photo_mode.sample_index > 0u &&
		(xgpu_vulkan_pt_on() || xgpu_vulkan_lt2_bake_lattice() != 0);
	int axis, written, cut, sky_whole, have_materials, path_traced = xgpu_vulkan_pt_on() || photo_accum;

	if (!inputs || !pass || !lt2_make())
		return 0;
	xgpu_vulkan_rt_set_eye(pass->camera[0]);
	if (!xgpu_vulkan_rt_build())
	{
		if (!lt2.said_none)
			host_logf(HOST_LOG_WARN, "vulkan: lt2: no scene built: no light");
		lt2.said_none = 1;
		return 0;
	}
	cut = pass->history[0] == 0.0f;
	sky_whole = xgpu_vulkan_lt_sky_frame(1, cut);
	size = xgpu_vulkan_image_description(inputs);
	memset(&frame, 0, sizeof(frame));
	memset(&internal, 0, sizeof(internal));
	internal.key_dirty = 1;
	frame.internal = &internal;
	frame.common = &common;
	frame.inputs = inputs;
	frame.pass = pass;
	frame.cells = cells;
	frame.block = block;
	frame.full_width = size->width;
	frame.full_height = size->height;
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);
		int32_t low = pass->corners[axis] < 0 ? 0 : pass->corners[axis] > extent ? extent : pass->corners[axis];
		int32_t high = pass->corners[axis + 2] < low ? low : pass->corners[axis + 2] > extent ? extent :
			pass->corners[axis + 2];

		frame.full_rectangle[axis] = low;
		frame.full_rectangle[axis + 2] = high;
	}
	if (frame.full_rectangle[2] <= frame.full_rectangle[0] || frame.full_rectangle[3] <= frame.full_rectangle[1])
		return 0;
	/* (the lighting's resolution: the output's over the scale, its corners
	the output's over it, the low ones down and the high ones up) */
	frame.scale = photo_accum ? 1 : lt2_scale_for(frame.full_width, frame.full_height, path_traced);
	frame.width = (frame.full_width + (uint32_t)frame.scale - 1) / (uint32_t)frame.scale;
	frame.height = (frame.full_height + (uint32_t)frame.scale - 1) / (uint32_t)frame.scale;
	lt2_scale_corners(frame.full_rectangle, frame.scale, frame.width, frame.height, frame.rectangle);
	now = lt2_seconds(&game);
	/* (the clock never goes back: from lt2's first frame, not each cut's.
	Where it changes clocks (the wall's to the game's once the game has
	ended a frame, or a replay's recording begun again) no time passes:
	its seconds go on from where they were) */
	if (!start)
		start = before = now;
	else if (game != before_game || now < before)
	{
		start += now - before;
		before = now;
	}
	before_game = game;
	frame.seconds = (float)(now - start);
	frame.delta = (float)(now - before);
	before = now;
	frame.cut = cut;
	/* (the exposure snaps on a cut, not adapting across it) */
	if (cut)
		xgpu_vulkan_exposure_cut();
	have_materials = xgpu_vulkan_stream_material_targets(materials);
	if (have_materials)
		memcpy(frame.materials, materials, sizeof(materials));

	/* the common uniforms; each lane's row in its _begin */
	memset(&common, 0, sizeof(common));
	common.pass = *pass;
	lt2_scale_corners(pass->corners, frame.scale, frame.width, frame.height, common.pass.corners);
	lt2_scale_corners(pass->previous_corners, frame.scale, frame.width, frame.height, common.pass.previous_corners);
	common.size[0] = (int32_t)frame.width;
	common.size[1] = (int32_t)frame.height;
	common.size[2] = xgpu_vulkan_lt2_view();
	common.size[3] = cut;
	memcpy(common.rectangle, frame.rectangle, sizeof(common.rectangle));
	common.owners[1] = xgpu_vulkan_rt_eval_frame_at();
	common.owners[2] = xgpu_vulkan_rt_instances_at();
	/* (owners[3], the old pass's emitters' slots, 0: no lt2 kernel reads the
	light tree's emitters' list, and asking for its slots made the list each
	frame, every object's glowing triangles ever seen in the level kept in it,
	each larger list new room in the hit table, which never gives words back:
	b30's co-op opening grew the table to 512 MB in a minute, each growth a
	copy of the whole table, before the 4090's device was lost) */
	common.owners[3] = 0u;
	common.scene[0] = xgpu_vulkan_rt_scene_records_at();
	common.scene[1] = xgpu_vulkan_rt_scene_copy();
	xgpu_vulkan_rt_glow_draws(&common.scene[2], &common.scene[3]);
	common.time[0] = frame.seconds;
	common.time[1] = frame.delta;
	common.sky[0] = (uint32_t)sky_whole;
	/* (the output's images: the lanes' own where the scale is 1, else the
	scale-down's sources) */
	internal.images[LT2_IMAGE_FULL_INPUTS] = inputs;
	internal.images[LT2_IMAGE_FULL_GUIDES] = xgpu_vulkan_lt_guides_image();
	internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] = frame.materials[0];
	internal.images[LT2_IMAGE_FULL_SPECULAR_ALBEDO] = frame.materials[1];
	internal.images[LT2_IMAGE_FULL_EMISSION] = frame.materials[2];
	internal.images[LT2_IMAGE_BLUE_NOISE] = lt2.blue_noise;
	if (frame.scale == 1)
	{
		internal.images[LT2_IMAGE_INPUTS] = internal.images[LT2_IMAGE_FULL_INPUTS];
		internal.images[LT2_IMAGE_GUIDES] = internal.images[LT2_IMAGE_FULL_GUIDES];
		internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO];
		internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = internal.images[LT2_IMAGE_FULL_SPECULAR_ALBEDO];
		internal.images[LT2_IMAGE_EMISSION] = internal.images[LT2_IMAGE_FULL_EMISSION];
		if (inputs && inputs == pt.di_surf[pt.di_parity ^ 1] && pt.di_surf[pt.di_parity] && !cut)
			internal.images[LT2_IMAGE_PREVIOUS_INPUTS] = pt.di_surf[pt.di_parity];
	}
	else
	{
		xgpu_vulkan_image_async_hint(1);
		lt2.low[0] = xgpu_vulkan_lt2_image(lt2.low[0], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame.width, frame.height);
		xgpu_vulkan_image_async_hint(0);
		lt2.low[1] = xgpu_vulkan_lt2_image(lt2.low[1], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame.width, frame.height);
		/* (of the material pass's targets the specular albedo alone: no
		lane reads the diffuse albedo or the emission at the lighting's
		resolution (the compose reads them at the output's), so they are
		not copied there, their slots empty: a reader reads the stand-in's
		zeros. A lane that comes to need them asks for them here) */
		lt2.low[3] = xgpu_vulkan_lt2_image(lt2.low[3], XGPU_VULKAN_FORMAT_RGBA16F, frame.width, frame.height);
		if (!lt2.low[0] || !lt2.low[1] || !lt2.low[3])
			return 0;
		internal.images[LT2_IMAGE_INPUTS] = lt2.low[0];
		internal.images[LT2_IMAGE_GUIDES] = lt2.low[1];
		internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = NULL;
		internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = lt2.low[3];
		internal.images[LT2_IMAGE_EMISSION] = NULL;
		frame.inputs = lt2.low[0];
		frame.materials[0] = frame.materials[2] = NULL;
		frame.materials[1] = lt2.low[3];
	}
	xgpu_vulkan_lt2_effects_begin_for(&frame, 1);
	if (xgpu_vulkan_lt2_vol_effects_bind(&frame) > 0u)
		common.lane[LT2_LANE_EFFECTS][0] |= 0x80000000u;
	xgpu_vulkan_lt2_vis_begin(&frame);
	/* Static lamp proposals index the current frame's fixture rows. */
	xgpu_vulkan_lt2_lights_begin(&frame);
	xgpu_vulkan_lt2_bake_begin(&frame);
	/* On a continuous walk-through BSP switch (not a camera cut), hold exposure
	adaptation for 8 frames so exposure never chases a transient lighting/SHaRC
	dip and then flashes bright as the new BSP settles. */
	{
		uint32_t bsp_mesh = common.lane[LT2_LANE_STILL][2];
		uint64_t lamp_gen = xgpu_vulkan_lt2_bake_lamps_generation();

		if (cut)
			lt2.bsp_exposure_hold = 0;
		else if ((lt2.last_bsp_mesh && bsp_mesh && bsp_mesh != lt2.last_bsp_mesh) ||
			(lt2.last_lamp_gen && lamp_gen && lamp_gen != lt2.last_lamp_gen))
			lt2.bsp_exposure_hold = 8;
		if (bsp_mesh)
			lt2.last_bsp_mesh = bsp_mesh;
		if (lamp_gen)
			lt2.last_lamp_gen = lamp_gen;
		if (lt2.bsp_exposure_hold > 0)
		{
			common.time[1] = 0.0f;
			lt2.bsp_exposure_hold--;
		}
	}
	xgpu_vulkan_lt2_direct_begin(&frame);
	/* The PT air grid uses sky and live lights. Only hybrid fills the
	probes, so PT must not read a previous hybrid view's atlas. */
	if (!path_traced)
		xgpu_vulkan_lt2_movers_begin(&frame);
	xgpu_vulkan_lt2_reflect_begin(&frame);
	/* Unified RT weather uniforms & 256x256 wind-aligned roof height map (active only on lattice maps
	 * when sky is not PVS-culled; skips lt2_weather_roof + wet_albedo completely indoors on c40/b40). */
	if (lt2.weather_active && !lt2.sky_pvs_culled && xgpu_vulkan_lt2_bake_lattice())
	{
		const float extent = 80.0f;
		const float texel_step = extent / 256.0f;
		float ox = floorf((pass->camera[0][0] - 0.5f * extent) / texel_step) * texel_step;
		float oy = floorf((pass->camera[0][1] - 0.5f * extent) / texel_step) * texel_step;

		if (!lt2.weather_visor_env)
		{
			const char *env = getenv("HALO_RT_VISOR_DROPS");
			lt2.weather_visor_env = (env && env[0] == '0') ? -1 : 1;
		}
		xgpu_vulkan_image_async_hint(1);
		lt2.weather_roof = xgpu_vulkan_lt2_image(lt2.weather_roof, XGPU_VULKAN_FORMAT_RGBA32F, 256u, 256u);
		xgpu_vulkan_image_async_hint(0);
		if (lt2.weather_roof)
		{
			xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_WEATHER_ROOF, lt2.weather_roof);
			common.weather_params[0] = (float)lt2.weather.kind;
			common.weather_params[1] = lt2.weather.precip_intensity;
			common.weather_params[2] = lt2.weather.surface_intensity;
			common.weather_params[3] = lt2.weather.fall_speed > 0.5f ? lt2.weather.fall_speed :
				(lt2.weather.kind == XGPU_WORLD_RT_WEATHER_RAIN ? 16.0f : 2.5f);
			common.weather_wind[0] = lt2.weather.wind[0];
			common.weather_wind[1] = lt2.weather.wind[1];
			common.weather_wind[2] = lt2.weather.wind[2];
			common.weather_wind[3] = lt2.weather.flake_size;
			common.weather_roof[0] = ox;
			common.weather_roof[1] = oy;
			common.weather_roof[2] = 1.0f / extent;
			common.weather_roof[3] = lt2.weather.ripple_rate;
			common.weather_tint[0] = lt2.weather.tint[0];
			common.weather_tint[1] = lt2.weather.tint[1];
			common.weather_tint[2] = lt2.weather.tint[2];
			common.weather_tint[3] = (lt2.weather_visor_env > 0 &&
				(lt2.weather.flags & XGPU_WORLD_RT_WEATHER_FLAG_VISOR) != 0u) ? 1.0f : 0.0f;
		}
	}
	if (path_traced && !photo_accum && pt.wavefront && pt.sharc_on && !pt.reference && pt.bounces == 1 && frame.scale == 1 &&
		!pt.feedback_mode && !pt.native_width && pt.samples <= 3)
	{
		if (!pt.sharc)
		{
			xgpu_vulkan_buffer_async_hint(1);
			pt.sharc = xgpu_vulkan_lt2_buffer(262144u * 32u);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (pt.sharc)
			common.lane[LT2_LANE_REFLECT][2] |= LT2_REFLECT_PT_SHARC;
	}
	/* (the uniforms uploaded once, after every lane's row) */
	bytes = xgpu_vulkan_upload(sizeof(common), 256, &internal.uniforms);
	if (!bytes)
		return 0;
	memcpy(bytes, &common, sizeof(common));
	internal.uniforms_serial = xgpu_vulkan_serial();
	internal.uniforms_ok = 1;
	/* (the loading screen holding for the bake, its frames unseen: only what
	the bake reads, lane D's lights (their rows, no air) and the bake's own
	slice, no other lane and no light drawn; the game's own lighting then,
	unseen, xgpu_vulkan_lt2_bake.c's hold) */
	if (xgpu_vulkan_lt2_bake_holding())
	{
		lt2.held = 1;
		lt2.whole_frames = 0;
		xgpu_vulkan_lt2_lights_draw(&frame);
		xgpu_vulkan_lt2_still_draw(&frame, 0);
		if (path_traced)
		{
			int need_near = !(pt.wavefront && !pt.reference && !photo_accum && pt.bounces == 1 && frame.scale == 1 &&
				!pt.feedback_mode && !pt.native_width && pt.samples <= 3);
			(void)xgpu_vulkan_lt2_pt_sources_draw(&frame, need_near);
		}
		return 0;
	}
	if (path_traced && !have_materials)
	{
		if (!pt.no_materials)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing skipped: no opaque material targets for this window");
		pt.no_materials = 1;
		return 0;
	}
	pt.no_materials = 0;
	pt.wf_ran_this_frame = 0;
	pt.wf_interleaved_this_frame = 0;
	pt.composed_in_lt2 = 0;
	lt2.drawn_frames++;
	if (lt2.upscaler_recent > 0)
		lt2.upscaler_recent--;
	{
		int async_on = xgpu_vulkan_async_compute_available();
		int weather_roof_async = 0, weather_wet_pending = 0;
		/* Defer air grid after wavefront PT (or onto async compute when enabled) so it always
		 * reads this frame's updated lamp_grid and wavefront sky/sun visibility flags. */
		int air_deferred = path_traced && xgpu_vulkan_lt2_bake_lattice();
		int pt_rr = path_traced && pt.rr && !photo_active &&
			xgpu_vulkan_dlss_pt_enabled(pass->corners, frame.full_width, frame.full_height);
		int pt_linear_hdr = 0;
		int wf_rr_guides = 0;

		if (async_on)
			lt2_async_log_once();
		/* Wave 70: Wait for prior frame's buffer-only async compute (sharc_resolve + regir_build)
		 * right before PT compute dispatches (with COMPUTE_SHADER_BIT), letting it overlap
		 * post-FX, HUD, Present, and this frame's entire raster G-buffer prepass + AS build! */
		xgpu_vulkan_lt2_air_async_wait();
		/* Pre-allocate and pre-bind known frame images before the first compute dispatch
		 * opens lt2_section(), eliminating mid-frame ALL_COMMANDS section close/reopen stalls. */
		{
			struct xgpu_vulkan_capabilities caps;
			int rr_r11_final = 0;

			xgpu_vulkan_capabilities(&caps);
			rr_r11_final = pt_rr && pt.compose_into && !xgpu_vulkan_lt_has_fog_screen() &&
				caps.r11g11b10f_material;
			uint8_t final_format = (path_traced && !photo_accum && !pt.reference) ?
				(rr_r11_final ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F) :
				XGPU_VULKAN_FORMAT_RGBA32F;
			/* Wave 67: When wavefront PT uses fused_resolve + half_res_buf (QUAD_DI=1),
			 * nothing reads or writes LT2_IMAGE_FINAL; allocate a 1x1 placeholder instead of
			 * 126.6 MiB (4K) / 56.3 MiB (1440p) of dead RGBA16F VRAM. */
			int skip_final = path_traced && !photo_accum && !pt.reference && !pt_rr && pt.wavefront &&
				pt.fused_resolve_on && pt.bounces == 1 && !pt.feedback_mode && !pt.native_width &&
				pt.samples <= 3 && xgpu_vulkan_lt2_bake_lattice() && pt_wf_use_half_res_buf(&frame, 0);

			lt2.final = xgpu_vulkan_lt2_image(lt2.final, final_format,
				skip_final ? 1u : frame.width * 2u, skip_final ? 1u : frame.height + 1u);
			lt2.meta = xgpu_vulkan_lt2_image(lt2.meta, XGPU_VULKAN_FORMAT_RGBA32F, 16u, 1u);
		}
		if (!lt2.final || !lt2.meta)
			return 0;
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_FINAL, lt2.final);
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_META, lt2.meta);
		if (path_traced && !photo_accum && pt.wavefront && !pt.reference && pt.bounces == 1 && !pt.feedback_mode &&
			!pt.native_width && pt.samples <= 3 && xgpu_vulkan_lt2_bake_lattice())
			(void)pt_wavefront_ensure_images(&frame, pt_rr, &wf_rr_guides, NULL, NULL, NULL);
		/* Layer 3 Phase 1: Pure linear HDR end-to-end (Wavefront PT compose -> native
		 * linear DLSS-RR -> pure linear RT glass/water -> linear D3D8 3D transparents ->
		 * single clean tonemap). Encoded in common.sky[1] (bit 0 = pt_linear, bit 1 =
		 * sky_already_linear) before lt2_sky_compose and wavefront compose execute. */
		if (pt_rr && wf_rr_guides && pt.wavefront && !pt.reference && !photo_accum && pt.bounces == 1 &&
			frame.scale == 1 && !pt.feedback_mode && !pt.native_width && pt.samples <= 3 &&
			xgpu_vulkan_lt2_bake_lattice() && !xgpu_vulkan_lt_has_fog_screen() &&
			pt.compose_into && xgpu_vulkan_image_storage(pt.compose_into) &&
			xgpu_vulkan_image_format(pt.compose_into) == VK_FORMAT_R16G16B16A16_SFLOAT &&
			pt_linear_hdr_env_on())
		{
			const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(pt.compose_into);

			if (cd && cd->width == frame.full_width && cd->height == frame.full_height)
			{
				pt_linear_hdr = 1;
				common.sky[1] = 1u | (xgpu_vulkan_lt_sky_atmo_active() ? 2u : 0u);
				memcpy(bytes, &common, sizeof(common));
			}
		}
		if (pt.compose_into && xgpu_vulkan_image_storage(pt.compose_into))
			xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_COMPOSE_OUT, pt.compose_into);
		if (pt_decal_light)
			xgpu_vulkan_lt2_set_image(&frame, PT_IMG_DECAL_LIGHT, pt_decal_light);
		xgpu_vulkan_lt2_lights_air_prebind(&frame);
		xgpu_vulkan_lt2_volume_prebind(&frame);
		groups[0] = (uint32_t)(frame.rectangle[2] - frame.rectangle[0] + 7) / 8;
		groups[1] = (uint32_t)(frame.rectangle[3] - frame.rectangle[1] + 7) / 8;
		groups[2] = 1;
		/* Run lt2_weather_roof.comp (~0.025 ms) inline rather than splitting lt2_draw with
		 * two extra mid-frame vkQueueSubmit flushes; async compute is reserved for the
		 * DLSS-RR volumetric air overlap (Tensor Cores vs RT Cores). */
		(void)async_on;
		/* (the scale's: the lanes' inputs at the lighting's resolution) */
		if (frame.scale > 1)
		{
			int32_t full_corners[4];
			int down[3] = { LT2_IMAGE_INPUTS, LT2_IMAGE_GUIDES, LT2_IMAGE_SPECULAR_ALBEDO };

			memcpy(full_corners, pass->corners, sizeof(full_corners));
			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_scale_down.comp", groups, full_corners, sizeof(full_corners), down,
				3))
				return 0;
		}

		/* the lanes in order: each puts its image in its slot (the effects'
		structure first, which the reflections read). Pure wavefront PT at scale == 1
		replaces LT2_IMAGE_VIS with a 1-time 3D static-lamp grid, skipping the 8.3M
		eye ray queries of lt2_vis.comp completely. */
		xgpu_vulkan_lt2_effects_draw(&frame);
		if (common.weather_params[0] > 0.5f && lt2.weather_roof && !weather_roof_async)
		{
			uint32_t roof_groups[3] = { 32u, 32u, 1u };
			int roof_written = LT2_IMAGE_WEATHER_ROOF;
			int wet_now = common.weather_params[0] < 1.5f && have_materials &&
				internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] != NULL;

			(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_weather_roof.comp", roof_groups, NULL, 0, &roof_written, 1);
			lt2_weather_wet_albedo(&frame, pass, &wet_now,
				inputs && inputs == pt.di_surf[pt.di_parity ^ 1] && internal.images[LT2_IMAGE_FULL_GUIDES] == pt.wf_mat);
		}
		if (!(path_traced && !photo_accum && pt.wavefront && !pt.reference && pt.bounces == 1 && frame.scale == 1 &&
			!pt.feedback_mode && !pt.native_width && pt.samples <= 3))
			xgpu_vulkan_lt2_vis_draw(&frame);
		/* (the scale's: each lighting texel's distance made its own ray's to
		the vis's triangle's plane, so every lane's point from it lies on its
		triangle: lt/lt2_scale_snap.comp; the scale-down's could not, before the
		vis) */
		if (frame.scale > 1 && frame.vis)
		{
			int snapped = LT2_IMAGE_INPUTS;

			(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_scale_snap.comp", groups, NULL, 0, &snapped, 1);
		}
		/* SOTA Interactive 3D Volumetric Floor Fog: 0.00 ms on non-planar maps,
		runs before air/volume/compose so froxel lighting and compose share live 3D density. */
		(void)xgpu_vulkan_lt2_fog_sim_step(&frame);
		/* Unified GPU Surface Interaction Clipmaps (Grass/Snow trails + 2D Wave-Equation Water):
		0.00 ms & 0 VRAM when unused; runs before PT shading & water reflection/underwater passes. */
		(void)xgpu_vulkan_lt2_surface_sim_step(&frame);
		if (air_deferred)
			xgpu_vulkan_lt2_lights_draw_deferred(&frame);
		else
			xgpu_vulkan_lt2_lights_draw(&frame);
		/* Refresh visibility.kept now that LT2_IMAGE_LIGHTS is bound, so post-DLSS
		 * procedural PT sun flare visibility queries read the live sun records. */
		xgpu_vulkan_lt2_visibility_keep(&frame);
		/* Track 2 Phase 1: upload LT2_BUFFER_SKY_ATMO, update Hillaire LUTs when dirty,
		 * and refresh unified LT2_IMAGE_SKY_MIP + LT2_IMAGE_SKY before PT / reflections / volume. */
		xgpu_vulkan_lt_sky_atmo_prepare_luts(&frame);
		/* Track 2 Phase 2: raymarch volumetric clouds (indoor-skipped) and composite
		 * layered physical sky into LT2_IMAGE_COMPOSE_OUT before PT/LT2 compose & sky beams. */
		if (xgpu_vulkan_lt2_bake_lattice())
			xgpu_vulkan_lt_sky_atmo_compose(&frame, pt.compose_into, pt.compose_clear, pass->corners, pt_rr);
		xgpu_vulkan_lt2_still_draw(&frame, !path_traced || pt.replay_views);
		if (path_traced)
		{
			int need_near = !(pt.wavefront && !pt.reference && !photo_accum && pt.bounces == 1 && frame.scale == 1 &&
				!pt.feedback_mode && !pt.native_width && pt.samples <= 3);
			if (!xgpu_vulkan_lt2_pt_sources_draw(&frame, need_near))
				return 0;
			/* When air is not deferred onto async compute, draw volume here in the
			 * original order; when air_deferred is active, volume runs right after
			 * PT trace finishes and waits on air_async_serial. */
			if (!air_deferred)
				lt2.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(&frame) : 0;
		}
		else
		{
			xgpu_vulkan_lt2_direct_draw(&frame);
			xgpu_vulkan_lt2_movers_draw(&frame);
			/* (the lit air: after the direct light and the probes it reads) */
			lt2.volume = xgpu_vulkan_lt2_volume_draw(&frame);
			/* Wait for async weather roof before wet albedo and reflect_draw read it. */
			lt2_weather_roof_wait(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
			lt2_weather_wet_albedo(&frame, pass, &weather_wet_pending,
				inputs && inputs == pt.di_surf[pt.di_parity ^ 1] && internal.images[LT2_IMAGE_FULL_GUIDES] == pt.wf_mat);
			lt2_pbr_blood_apply(&frame, pass,
				inputs && inputs == pt.di_surf[pt.di_parity ^ 1] && internal.images[LT2_IMAGE_FULL_GUIDES] == pt.wf_mat);
			xgpu_vulkan_lt2_reflect_draw(&frame);
			xgpu_vulkan_lt2_effects_debug(&frame);
		}

		/* the light its readers read (lt/lt2_light_read.glsl), at the
		lighting's resolution at every scale: no light image at the output's.
		Its last row the readers' parameters, lt2_final's; the images they read
		with it in the occlusion set (xgpu_vulkan_lt2_read_set): the lighting's
		and the output's inputs and guides, lane H's reflect image and mirrors
		(at the output's resolution, where it traced them), lane F's suns at the
		output's (where on), lane V's sun in the fog at the lighting's (where
		drawn: upsampled with the light) */
		lt2.light_read_valid = 0;
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_FINAL, lt2.final);
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_META, lt2.meta);
		written = LT2_IMAGE_FINAL;
		lt2.light_read.light = lt2.final;
		lt2.light_read.reads[4] = NULL;
		lt2.light_read.reads[5] = NULL;
		lt2.light_read.reads[6] = NULL;
		lt2.light_read.reads[7] = NULL;
		if (path_traced && !xgpu_vulkan_lt2_bake_lattice())
		{
			/* No-lattice skybox map (e.g. ui.map): write only the 9-texel parameter row with
			 * LT2_READ_PT | LT2_READ_PT_DEFAULT_LIGHT so compose.frag uses classic model_still_light()
			 * without running Wavefront PT reflections or DLSS Ray Reconstruction over the menu. */
			struct pt_wf_args wf_default = { 0 };
			uint32_t one[3] = { 1u, 1u, 1u };
			int default_writes[2] = { LT2_IMAGE_FINAL, LT2_IMAGE_META };

			memcpy(wf_default.full_corners, pass->corners, sizeof(wf_default.full_corners));
			wf_default.read[0] = frame.scale;
			wf_default.read[1] = 8 | 32; /* LT2_READ_PT | LT2_READ_PT_DEFAULT_LIGHT */
			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_pt_wf_di_shade_unified_decoupled.comp@0", one, &wf_default,
				sizeof(wf_default), default_writes, 2))
				return 0;
		}
		else if (path_traced)
		{
			struct pt_trace_args args = { 0 };
			struct xgpu_vulkan_image *resolved = NULL;
			int rr = pt_rr;
			int rr_guides_done = 0, air_kicked = 0;

			args.seed[0] = pt.number++;
			if (photo_accum)
			{
				args.seed[1] = photo_mode.bounces;
				args.seed[2] = 1u;
				/* Unbiased full light enumeration, fixed 1 spp, reference roughness=1.0 */
				args.seed[3] = 0u;
			}
			else
			{
				args.seed[1] = (uint32_t)pt.bounces;
				args.seed[2] = pt.samples ? (uint32_t)pt.samples : 1u;
				/* lt2_pt.comp: bit 0 keeps the resolve's roughness, bit 1
				classifies the primary surface for the automatic path budget. */
				args.seed[3] = (pt.reference ? 0u : 1u) | (pt.samples ? 0u : 2u);
			}
			if (!pt_model_cubes(&frame))
				return 0;
			/* Wait for async weather roof before wet albedo and PT shaders sample it. */
			lt2_weather_roof_wait(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
			lt2_weather_wet_albedo(&frame, pass, &weather_wet_pending,
				inputs && inputs == pt.di_surf[pt.di_parity ^ 1] && internal.images[LT2_IMAGE_FULL_GUIDES] == pt.wf_mat);
			lt2_pbr_blood_apply(&frame, pass,
				inputs && inputs == pt.di_surf[pt.di_parity ^ 1] && internal.images[LT2_IMAGE_FULL_GUIDES] == pt.wf_mat);
			memcpy(args.full_corners, pass->corners, sizeof(args.full_corners));
			args.read[0] = frame.scale;
			if (!air_deferred)
			{
				lt2.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
				args.read[1] = 8 | (lt2.light_read.reads[7] ? 4 : 0); /* LT2_READ_PT, LT2_READ_AIR */
				lt2.prev_volume_sun = lt2.light_read.reads[7] != NULL;
			}
			else
				args.read[1] = 8 | (lt2.prev_volume_sun ? 4 : 0);
			if (photo_accum || !pt_wavefront_trace(&frame, groups, rr, &args, &rr_guides_done, air_deferred ? &air_kicked : NULL))
			{
				if (photo_accum || !(pt.feedback_mode || pt.secondary_mode) || !pt_feedback_trace(&frame, groups, rr, &args))
				{
					int pt_writes[2] = { LT2_IMAGE_FINAL, LT2_IMAGE_META };

					if (!photo_accum && rr && !xgpu_vulkan_lt2_dispatch(&frame, "lt2_pt_rr.comp", groups, &args, sizeof(args), pt_writes, 2))
						rr = 0;
					if ((photo_accum || !rr) && !xgpu_vulkan_lt2_dispatch(&frame, "lt2_pt.comp", groups, &args, sizeof(args), pt_writes, 2))
					{
						host_logf(HOST_LOG_WARN, "vulkan: source-lit path tracing dispatch failed");
						return 0;
					}
				}
			}
			if (pt.wf_interleaved_this_frame)
				args.read[1] |= (int32_t)PT_READ_FLAG_INTERLEAVED;
			if (air_deferred)
			{
				int actual_read1;

				if (air_kicked < 2)
				{
					if (xgpu_vulkan_lt2_lights_air_needed(&frame))
						xgpu_vulkan_lt2_lights_air(&frame);
					lt2.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(&frame) : 0;
					lt2.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
					lt2.prev_volume_sun = lt2.light_read.reads[7] != NULL;
				}
				actual_read1 = 8 | (lt2.light_read.reads[7] ? 4 : 0) |
					(pt.wf_interleaved_this_frame ? (int)PT_READ_FLAG_INTERLEAVED : 0);
				if ((actual_read1 & 4) != (args.read[1] & 4))
				{
					float param2[4];

					param2[0] = (float)frame.width;
					param2[1] = (float)args.read[0];
					param2[2] = (float)(actual_read1 | (rr_guides_done ? 16 : 0));
					param2[3] = 0.0f;
					args.read[1] = actual_read1;
					lt2_section_close();
					xgpu_vulkan_image_upload(lt2.meta, 0, 0, 2, 0, 0, 1, 1, 1, param2,
						sizeof(param2), sizeof(param2));
					if (xgpu_vulkan_image_description(lt2.final)->format == XGPU_VULKAN_FORMAT_RGBA32F)
						xgpu_vulkan_image_upload(lt2.final, 0, 0, 2, frame.height, 0, 1, 1, 1, param2,
							sizeof(param2), sizeof(param2));
				}
			}
			if (!xgpu_vulkan_lt2_pt_volume_drawn())
				(void)xgpu_vulkan_lt2_pt_volume_draw(&frame, pt.sharc_valid && pt.sharc != NULL);
			lt2.light_read.reads[6] = xgpu_vulkan_lt2_pt_volume_image();
			if (pt.logged_width != frame.width || pt.logged_height != frame.height ||
				pt.logged_full_width != frame.full_width || pt.logged_full_height != frame.full_height)
			{
				host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing dispatched at %ux%u (%u%s spp, %u bounces), render %ux%u",
					frame.width, frame.height, args.seed[2], pt.samples ? "" : "/2/3", args.seed[1],
					frame.full_width, frame.full_height);
				pt.logged_width = frame.width;
				pt.logged_height = frame.height;
				pt.logged_full_width = frame.full_width;
				pt.logged_full_height = frame.full_height;
			}
			if (photo_accum)
				resolved = xgpu_vulkan_pt_mean_photo(&frame, lt2.final, photo_mode.sample_index);
			else if (pt.reference)
				resolved = xgpu_vulkan_pt_mean(&frame, lt2.final);
			else if (!rr || (!rr_guides_done && !pt_pack_rr_guides(&frame, args.read[1])))
			{
				struct xgpu_vulkan_image *resolve_compose = (!xgpu_vulkan_lt_has_fog_screen() &&
					!pt.composed_in_lt2) ? pt.compose_into : NULL;
				int resolve_composed = 0;

				resolved = xgpu_vulkan_pt_resolve(&frame, lt2.final, resolve_compose, pt.compose_clear,
					lt2.light_read.reads[7] != NULL, pass->corners,
					pt.wf_quad_this_frame ? (15 | ((int)(pt.wf_checker_seed & 3u) << 8)) :
					(pt.wf_checker_this_frame ? (7 | ((int)(pt.wf_checker_seed & 1u) << 8)) :
					(pt.wf_half_resolve_this_frame ? 3 : (pt.wf_ran_this_frame && pt.fused_resolve_on ? 1 : 0))),
					pt.wf_half_max_rays, &resolve_composed);
				if (resolve_composed)
					pt.composed_in_lt2 = 1;
			}
			if (resolved)
				lt2.light_read.light = resolved;
			/* Keep the PT frame active for forward RT water and RT glass reflections
			(lt2_reflect_water.comp, lt2_reflect_glass.comp, lt2_glass.comp).
			pt_mode 3 = pure linear HDR end-to-end. */
			xgpu_vulkan_lt2_reflect_keep(&frame,
				(pt_linear_hdr && pt.composed_in_lt2 && !resolved) ? 3 : (rr && !resolved ? 2 : 1));
			/* If this frame reused the prior frame's async air grid, snapshot CONCURRENT slots to
			 * kick air_mark + air + sharc_resolve + next-frame regir_build together onto
			 * vk.async_queue right before DLSS Ray Reconstruction / FSR 4 / post-FX. */
			if (air_kicked == 3 && xgpu_vulkan_async_images_available())
			{
				memset(&lt2_air_kept_internal, 0, sizeof(lt2_air_kept_internal));
				lt2_air_kept_internal.images[LT2_IMAGE_INPUTS] = internal.images[LT2_IMAGE_INPUTS];
				lt2_air_kept_internal.images[LT2_IMAGE_PREVIOUS_INPUTS] = internal.images[LT2_IMAGE_PREVIOUS_INPUTS];
				lt2_air_kept_internal.images[LT2_IMAGE_LIGHTS] = internal.images[LT2_IMAGE_LIGHTS];
				lt2_air_kept_internal.images[LT2_IMAGE_OWN_LIGHTS] = internal.images[LT2_IMAGE_OWN_LIGHTS];
				lt2_air_kept_internal.buffers[LT2_BUFFER_OWN_LIGHTS + 2] = internal.buffers[LT2_BUFFER_OWN_LIGHTS + 2];
				lt2_air_kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 0] = internal.buffers[LT2_BUFFER_OWN_EFFECTS + 0];
				lt2_air_kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 1] = internal.buffers[LT2_BUFFER_OWN_EFFECTS + 1];
				if (pt.sharc_async_pending && pt.sharc)
					lt2_air_kept_internal.buffers[LT2_BUFFER_OWN_STILL + 0] = pt.sharc;
				if (pt.regir_on && pt.regir)
					lt2_air_kept_internal.buffers[LT2_BUFFER_PT_SECONDARY_READ] = pt.regir;
				if (pt.regir_async_pending && pt.regir)
				{
					lt2_air_kept_internal.buffers[LT2_BUFFER_OWN_STILL + 1] = xgpu_vulkan_lt2_bake_lamps();
					lt2_air_kept_internal.buffers[LT2_BUFFER_OWN_MOVERS + 0] = xgpu_vulkan_lt2_bake_lamp_bvh();
					if (pt.regir_async_has_pvs && pt.regir_cell_pvs)
						lt2_air_kept_internal.buffers[PT_BUF_REGIR_CELL_PVS] = pt.regir_cell_pvs;
					if (pt.regir_async_vis_buf)
						lt2_air_kept_internal.buffers[PT_BUF_REGIR_VIS_PREV] = pt.regir_async_vis_buf;
				}
				lt2_air_kept_internal.uniforms = internal.uniforms;
				lt2_air_kept_internal.uniforms_serial = internal.uniforms_serial;
				lt2_air_kept_internal.uniforms_ok = internal.uniforms_ok;
				lt2_air_kept_internal.key_dirty = 1;
				lt2_air_kept = frame;
				lt2_air_kept_common = common;
				lt2_air_kept.common = &lt2_air_kept_common;
				lt2_air_kept.internal = &lt2_air_kept_internal;
				lt2_air_kept.pass = pass;
				lt2_air_kept_valid = xgpu_vulkan_lt2_lights_air_queue_dlss(&lt2_air_kept);
				lt2_air_kept.pass = NULL;
				if (!lt2_air_kept_valid)
				{
					pt.sharc_async_pending = 0;
					pt.regir_async_pending = 0;
				}
			}
			else
				pt.regir_async_pending = 0;
		}
		else
		{
			/* (the eye's exposure: 64 bins of two words for each parity, then the
			exposure, zero at first: lt/lt2_final.comp) */
			if (!lt2.exposure)
			{
				lt2.exposure = xgpu_vulkan_lt2_buffer(LT2_EXPOSURE_BYTES);
				if (!lt2.exposure)
					return 0;
				xgpu_vulkan_lt2_set_buffer(&frame, LT2_BUFFER_EXPOSURE, lt2.exposure);
				xgpu_vulkan_lt2_fill(&frame, LT2_BUFFER_EXPOSURE, 0, LT2_EXPOSURE_BYTES, 0u);
			}
			xgpu_vulkan_lt2_set_buffer(&frame, LT2_BUFFER_EXPOSURE, lt2.exposure);
			{
				struct xgpu_vulkan_image *suns = frame.scale > 1 ? xgpu_vulkan_lt2_direct_suns_full(&frame) : NULL;
				struct xgpu_vulkan_image *mirrors = frame.scale > 1 ? internal.images[LT2_IMAGE_OWN_REFLECT + 3] : NULL;
				struct xgpu_vulkan_image *air = xgpu_vulkan_lt2_volume_sun();
				struct
				{
					/* x: HALO_LT2_REFLECT_PREVIEW; y: HALO_LT2_STILL_SHINE */
					float preview[4];
					/* the output's window corners; x the scale, y the readers'
					flags (lt2_light_read.glsl's LT2_READ_*) */
					int32_t full_corners[4];
					int32_t read[4];
				} own;
				/* (HALO_LT2_REFLECT_PREVIEW=k: the reflections' light times k, a
				look's preview, the maintainer's choice of their brightness) */
				static float preview = -1.0f;
				static unsigned preview_seen;

				memset(&own, 0, sizeof(own));
				if (xgpu_vulkan_lt2_settings_fresh(&preview_seen))
					preview = getenv("HALO_LT2_REFLECT_PREVIEW") ? (float)atof(getenv("HALO_LT2_REFLECT_PREVIEW")) : 1.0f;
				own.preview[0] = preview > 0.0f ? preview : 1.0f;
				/* (HALO_LT2_STILL_SHINE=white: the still lamps' highlight by their brightness alone, classic's,
				for the maintainer's choice; else in the light's own colour) */
				own.preview[1] = getenv("HALO_LT2_STILL_SHINE") && !strcmp(getenv("HALO_LT2_STILL_SHINE"), "white") ? 1.0f :
					getenv("HALO_LT2_STILL_SHINE") && !strcmp(getenv("HALO_LT2_STILL_SHINE"), "all") ? 2.0f : 0.0f;
				memcpy(own.full_corners, pass->corners, sizeof(own.full_corners));
				own.read[0] = frame.scale;
				own.read[1] = (mirrors ? 1 : 0) | (suns ? 2 : 0) | (air ? 4 : 0);
				own.read[2] = (int32_t)(lt2.exposure_frames++ & 1u);
				{
					int writes[3] = { LT2_IMAGE_FINAL, LT2_IMAGE_META, LT2_WRITES_BUFFER(LT2_BUFFER_EXPOSURE) };

					if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_final.comp", groups, &own, sizeof(own), writes, 3))
						return 0;
				}
				lt2.light_read.reads[4] = internal.images[LT2_IMAGE_REFLECT];
				lt2.light_read.reads[5] = mirrors;
				lt2.light_read.reads[6] = suns;
				lt2.light_read.reads[7] = air;
			}
		}
	}
	lt2.light_read.reads[0] = internal.images[LT2_IMAGE_INPUTS];
	lt2.light_read.reads[1] = internal.images[LT2_IMAGE_GUIDES];
	lt2.light_read.reads[2] = internal.images[LT2_IMAGE_FULL_INPUTS];
	lt2.light_read.reads[3] = internal.images[LT2_IMAGE_FULL_GUIDES];
	lt2.light_read.reads[8] = lt2.meta;
	lt2.light_read_valid = 1;
	xgpu_vulkan_lt2_read_set(lt2.light_read.reads);
	pt.compose_into = NULL;
	pt.compose_clear = 0;

	/* (HALO_LT2_REFERENCE=<bounces>, the replay's reference,
	tools/lt2_reference.py: lt/lt2_reference.comp's path-traced sample of
	the light, every light by its own ray and every bounce to the number
	given, no bake, written over lt2_final's, a new sample each frame: the
	views' sum over a held frame's plays is the converged light) */
	{
		static int bounces, flashlight_bounce;
		static unsigned bounces_seen;
		static uint32_t number;
		struct
		{
			/* x the frame's number, y the bounces, z the flashlight's first diffuse bounce alone */
			uint32_t seed[4];
		} reference;

		if (xgpu_vulkan_lt2_settings_fresh(&bounces_seen))
		{
			const char *term = getenv("HALO_LT2_REFERENCE_FLASHLIGHT_BOUNCE");
			flashlight_bounce = term && !strcmp(term, "1");
			bounces = getenv("HALO_LT2_REFERENCE") ? atoi(getenv("HALO_LT2_REFERENCE")) : 0;
			if (bounces > 0)
				host_logf(HOST_LOG_INFO, "vulkan: lt2: the reference, %d bounces%s, in the light's place "
					"(HALO_LT2_REFERENCE)", flashlight_bounce ? 1 : bounces,
					flashlight_bounce ? " (flashlight diffuse alone)" : "");
		}
		if (!path_traced && bounces > 0)
		{
			memset(&reference, 0, sizeof(reference));
			reference.seed[0] = number++;
			reference.seed[1] = (uint32_t)bounces;
			reference.seed[2] = (uint32_t)flashlight_bounce;
			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_reference.comp", groups, &reference, sizeof(reference),
				&written, 1))
			{
				host_logf(HOST_LOG_WARN, "vulkan: lt2: reference dispatch failed");
				return 0;
			}
		}
	}
	/* (the replay's views: the light at the lighting's resolution) */
	xgpu_vulkan_lt2_view_keep(&frame, lt2.final);
	xgpu_vulkan_rt_bounce_set(lt2.light_read.light);
	if (lt2.whole_frames < LT2_WHOLE_NONE_HELD)
		lt2.whole_frames++;
	if (!lt2.said_drawn)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light drawn (%ux%u, lit at %ux%u: scale %d)", frame.full_width,
			frame.full_height, frame.width, frame.height, frame.scale);
	lt2.said_drawn = 1;
	return 1;
}

int xgpu_vulkan_lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	int drawn;

	/* (its kernels' times under one owner: "LT2 lt2_x.comp") */
	xgpu_vulkan_pass_owner("LT2");
	xgpu_vulkan_dlss_pt_frame(NULL);
	lt2.held = 0;
	/* (the auto exposure meters only the pixels the pre-pass drew a surface at: the sky left out) */
	if (inputs)
		xgpu_vulkan_exposure_surfaces(inputs);
	/* Interactive draws can use the game's lighting during preparation.
	A replay or fixed-step capture cannot skip the first material pass
	because a compute compiler finished later on this run. */
	if (!lt2_prepare_batch_finish(xgpu_vulkan_pipelines_must_wait() || xgpu_vulkan_pt_on()))
	{
		if (!lt2_prepare_batch.said_classic)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: drawn with the game's own lighting until its %d kernels are made",
				lt2_prepare_batch.count);
		lt2_prepare_batch.said_classic = 1;
		lt2.light_read_valid = 0;
		xgpu_vulkan_lt2_read_set(NULL);
		lt2_section_close();
		xgpu_vulkan_pass_owner("AO");
		return 0;
	}
	/* (a reload's kernels: made again from its files from this frame) */
	lt2_kernels_reload();
	/* (the readers' light named only where this frame drew it: its images
	let go of in the occlusion set where it did not) */
	lt2.light_read_valid = 0;
	drawn = lt2_draw(inputs, pass, cells, block);
	if (!drawn || !lt2.light_read_valid)
	{
		lt2.light_read_valid = 0;
		xgpu_vulkan_lt2_read_set(NULL);
	}
	if (lt2.cycle_hold)
	{
		if (lt2.cycle_frames % lt2.cycle_hold == 0)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: view %d from lt2's frame %lu", xgpu_vulkan_lt2_view(),
				lt2.cycle_frames);
		lt2.cycle_frames++;
	}

	/* Ensure any pending weather-roof async work is synchronized before returning.
	 * DLSS-RR async air is intentionally NOT waited here: it kicks right before
	 * xgpu_vulkan_dlss_upscale() and waits at the next frame's PREPASS_BEGIN. */
	lt2_weather_roof_wait(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
	/* (the frame's piece of outside work ended: the draws after it wait for
	it, its full barrier) */
	lt2_section_close();
	/* (the pre-pass's end's own owner again: its caller's, xgpu_vulkan_stream.c's PASS_OWNER_AO) */
	xgpu_vulkan_pass_owner("AO");
	return drawn;
}

int xgpu_vulkan_lt2_held(void)
{
	return lt2.on && lt2.held;
}

uint32_t xgpu_vulkan_lt2_whole_frames(void)
{
	return lt2.whole_frames;
}

uint64_t xgpu_vulkan_lt2_drawn_frames(void)
{
	return lt2.drawn_frames;
}

/* whether this frame made lane V's fog grid (the light grid with its fog
layers, bound for the compose and the transparents); 0 none (no fog, or lt2
off) */
int xgpu_vulkan_lt2_volume_drawn(void)
{
	return lt2.on && lt2.volume;
}

int xgpu_vulkan_lt2_light_read(struct xgpu_vulkan_lt2_light_read *read)
{
	memset(read, 0, sizeof(*read));
	if (!lt2.on || !lt2.light_read_valid)
		return 0;
	*read = lt2.light_read;
	return read->light != NULL;
}
