/*
XGPU_VULKAN_LT2.C

The new ray-traced lighting pipeline's frame and its kernels' dispatch
(xgpu_vulkan_lt2.h, docs/lt2.md): the frame lane's. Its kernels are compute
kernels with a pipeline layout of their own (lt/lt2_common.glsl), not draws of
the game's draw path: every image and buffer by its slot, written as storage,
the counts of a sparse pass's launch the GPU's own (an indirect dispatch).

MODULE LAYOUT (3 files, single translation unit to preserve file-scope static state):
  - xgpu_vulkan_lt2.c              Core lane/frame/image/buffer infrastructure, shared state,
                                   settings & public getters, pipeline layout, kernel compiler
                                   & reload/prepare batch, descriptor set cache/persistent sets,
                                   command section & dispatch/fill/copy/write primitives,
                                   frame timing & wavefront queue bounds, public prepare/draw APIs.
  - xgpu_vulkan_lt2_wavefront.inc  Live Wavefront PT orchestration: PT-native diagnostic view
                                   readback, model cube roughness, Hardware SER 2-bounce GI
                                   pipeline/SBT/dispatch, temporal continuity, wavefront image
                                   allocation, probe & sun-visibility readback, ReSTIR DI/GI/
                                   Glossy, SHaRC, ReGIR, and wavefront stripe/resolve scheduler.
  - xgpu_vulkan_lt2_dlss_rr.inc    DLSS-RR & upscaler guide wiring, async compute overlap
                                   (weather roof, volumetric air, SHaRC/ReGIR post-batch),
                                   weather wet-albedo & PBR blood modifiers, exposure & fog_screen,
                                   and full frame temporal denoise / compose orchestration (lt2_draw).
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
	struct xgpu_vulkan_buffer *pinned_buffers[LT2_BUFFERS + 1];
	uint32_t pinned_slots[LT2_BUFFERS + 1];
	uint32_t pinned_count;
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
		VkDeviceSize buffer_offsets[LT2_BUFFERS];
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
	/* multi-buffered zero-copy direct-mapped uniform buffer for frame->common
	   (falls back seamlessly to xgpu_vulkan_upload when non-direct) */
	struct xgpu_vulkan_buffer *uniforms_buf;
	VkBuffer uniforms_handle;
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
	/* multi-stage async compute overlap state (Window 1 prepass & Window 2 post) */
	int air_async_has_air;
	uint64_t prepass_weather_frame;
	float prepass_weather_ox, prepass_weather_oy, prepass_weather_cam_z;
	float prev_time_delta;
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
	.prepass_weather_frame = UINT64_MAX,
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
		restir_pt_on, restir_pt_explicit, secondary_regir_on,
		light_cdf_on, ray_sort_on, rough_spec_fold_on, unified_di_on, fused_resolve_on,
		checker_di_on, rr_checker_di_on, quad_di_on, clean_guides_on, ser_bounce2_on,
		spec_multibounce_on, di_fused_on, ser_di_unified_on,
		lamp_grid_valid, lamp_grid_slice;
	uint32_t spec_max_m;
	int lamp_grid_c0_valid, lamp_grid_c0_building, lamp_grid_c0_slice, lamp_grid_c0_slot, lamp_grid_fast;
	int sharc_adapt_frames;
	float lamp_grid_c0_center[3], lamp_grid_c0_build_min[3];
	uint64_t sharc_generation, lamp_grid_generation;
	uint32_t sharc_mesh;
	uint32_t probe_xy;
	struct xgpu_vulkan_buffer *probe[4];
	uint64_t probe_serial[4];
	int stats_on;
	struct xgpu_vulkan_buffer *stats_rb[4];
	uint64_t stats_rb_serial[4];
	uint32_t stats_frame_count;
	uint64_t stats_accum[16];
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
	int wf_ran_this_frame, wf_half_resolve_this_frame, wf_checker_this_frame, wf_quad_this_frame,
		wf_interleaved_this_frame;
	uint32_t wf_half_max_rays, wf_checker_seed;
	struct xgpu_vulkan_image *compose_into;
	int compose_clear, composed_in_lt2, linear_hdr_this_frame, spec_half_unwritten, rr_guides_ready_this_frame;
	int feedback_valid;
	uint64_t feedback_frame, feedback_generation;
	int32_t feedback_corners[4];
	float feedback_camera[4][4];
	uint32_t feedback_width, feedback_height;
	int feedback_scale;
	enum pt_secondary_mode secondary_mode;
	int secondary_candidates, secondary_force;
	struct xgpu_vulkan_buffer *secondary_read, *secondary_write;
} pt;

static struct
{
	struct xgpu_vulkan_image *surf, *mat, *albedo, *emission;
} pt_native_view;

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
		const char *secondary = getenv("HALO_PT_SECONDARY");
		const char *sharc = getenv("HALO_PT_SHARC");
		const char *restir_gi = getenv("HALO_PT_RESTIR_GI");
		const char *restir_spec = getenv("HALO_PT_RESTIR_SPEC");
		const char *light_cdf = getenv("HALO_LT2_LIGHT_CDF");
		const char *ray_sort = getenv("HALO_PT_RAY_SORT");
		const char *rough_spec_fold = getenv("HALO_PT_ROUGH_SPEC_FOLD");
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
				pt.secondary_mode = PT_SECONDARY_GUIDED;
			else if (!strcmp(secondary, "1")) pt.secondary_mode = PT_SECONDARY_GUIDED;
			else if (!strcmp(secondary, "force")) { pt.secondary_mode = PT_SECONDARY_GUIDED; pt.secondary_force = 1; }
			else if (!strcmp(secondary, "control")) pt.secondary_mode = PT_SECONDARY_CONTROL;
			else if (!strcmp(secondary, "budget")) pt.secondary_mode = PT_SECONDARY_BUDGET;
		}
		pt.secondary_candidates = pt_count("HALO_PT_SECONDARY_CANDIDATES", 4, 1, 8);
		if (pt.secondary_mode != PT_SECONDARY_GUIDED && pt.secondary_mode != PT_SECONDARY_CONTROL)
		{
			xgpu_vulkan_lt2_buffer_free(pt.secondary_read);
			xgpu_vulkan_lt2_buffer_free(pt.secondary_write);
			pt.secondary_read = pt.secondary_write = NULL;
		}
		pt.feedback_valid = 0;
		pt.replay_views = pt_count("HALO_LT2_VIEWS", 0, 0, 1);
		pt.bounces = pt_count("HALO_PT_BOUNCES", 1, 1, 8);
		/* Zero selects the playable per-material path budget. A reference
		always uses a fixed count, one unless the caller supplies it. */
		pt.samples = !pt.reference && (!samples || !strcmp(samples, "auto")) ? 0 :
			pt_count("HALO_PT_SPP", 1, 1, 16);
		pt.wavefront = pt.enabled && !pt.reference && pt.bounces == 1 && pt.samples <= 3;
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
		pt.unified_di_on = pt.wavefront;
		{
			const char *fused_resolve = getenv("HALO_PT_FUSED_RESOLVE");
			const char *checker_di = getenv("HALO_PT_CHECKER_DI");
			const char *rr_checker_di = getenv("HALO_PT_RR_CHECKER_DI");
			const char *quad_di = getenv("HALO_PT_QUAD_DI");
			const char *clean_guides = getenv("HALO_PT_RR_CLEAN_GUIDES");
			const char *ser_bounce2 = getenv("HALO_PT_SER_BOUNCE2");
			const char *spec_mb = getenv("HALO_PT_SPEC_MULTIBOUNCE");
			const char *restir_pt = getenv("HALO_PT_RESTIR_PT");
			const char *sec_regir = getenv("HALO_PT_SECONDARY_REGIR");
			const char *di_fused = getenv("HALO_PT_DI_FUSED");
			const char *ser_di_unified = getenv("HALO_PT_SER_DI_UNIFIED");
			const char *pt_stats = getenv("HALO_PT_STATS");
			if (!di_fused || !*di_fused)
				di_fused = getenv("HALO_PT_FUSED_DECOUPLED");
			pt.fused_resolve_on = pt.wavefront && !(fused_resolve && !strcmp(fused_resolve, "0"));
			pt.checker_di_on = pt.wavefront && pt.unified_di_on &&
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
			/* Wave 17A: Roughness-gated (<0.25) specular/glossy 2nd bounce (default ON = 1;
			 * 0 reverts to 1-bounce + SHaRC). Legacy full diffuse+glossy SER bounce 2 is
			 * opt-in via HALO_PT_SER_BOUNCE2=1 so rough diffuse hits terminate into SHaRC. */
			pt.spec_multibounce_on = pt.wavefront && !(spec_mb && !strcmp(spec_mb, "0"));
			pt.ser_bounce2_on = pt.wavefront && ser_bounce2 && !strcmp(ser_bounce2, "1");
			/* Wave 18B: Path-Space ReSTIR PT shift-mapped spatiotemporal reuse (default ON = 1;
			 * 0 reverts to legacy ReSTIR GI/Glossy). Explicit HALO_PT_RESTIR_PT=1 also opts in on DLSS-RR. */
			pt.restir_pt_explicit = (restir_pt && *restir_pt && strcmp(restir_pt, "0") != 0) ? 1 : 0;
			pt.restir_pt_on = pt.wavefront && !(restir_pt && !strcmp(restir_pt, "0"));
			/* Wave 18B: Secondary-Vertex ReGIR light-grid sampling (default ON = 1;
			 * 0 reverts secondary bounce static-lamp draws to Light BVH / near-grid / CDF). */
			pt.secondary_regir_on = pt.wavefront && !(sec_regir && !strcmp(sec_regir, "0"));
			/* Wave 17A: Fused zero-RT DI + 1.5 KB LDS spatial reuse + overlapped di_vis ||
			 * bounce_raygen defaults ON for AMD wave32 GPUs (where it wins clearly) and OFF
			 * on NVIDIA Ada/Blackwell (where split di_unified + di_shade_unified_decoupled has
			 * higher occupancy and saves ~0.21 ms on 4K DLSS-RR). HALO_PT_DI_FUSED=1/0 overrides. */
			pt.di_fused_on = pt.wavefront && pt.unified_di_on &&
				((di_fused && *di_fused) ? (strcmp(di_fused, "0") != 0) : xgpu_vulkan_prefer_wave32());
			/* Standalone lt2_pt_wf_di_vis.comp beats unified SER DI-vis on c40 and keeps
			 * bounce.rgen's launch width tightly bound to total_rays (and Phase 0 specialized
			 * out at pipeline creation). Opt-in via HALO_PT_SER_DI_UNIFIED=1. */
			pt.ser_di_unified_on = pt.wavefront && pt.unified_di_on &&
				(ser_di_unified && !strcmp(ser_di_unified, "1"));
			pt.stats_on = (pt_stats && !strcmp(pt_stats, "1")) ? 1 : 0;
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
			memset(&pt_native_view, 0, sizeof(pt_native_view));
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
				xgpu_vulkan_lt2_buffer_free(pt.stats_rb[k]);
				pt.stats_rb[k] = NULL;
				pt.stats_rb_serial[k] = 0;
			}
			pt.stats_frame_count = 0;
			memset(pt.stats_accum, 0, sizeof(pt.stats_accum));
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
	return xgpu_vulkan_pt_wavefront() && !photo_mode.active && !pt.reference &&
		pt.bounces == 1 && pt.samples <= 3 && pt.unified_di_on;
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

int xgpu_vulkan_lt2_pt_linear_hdr(void)
{
	return pt.linear_hdr_this_frame;
}

int xgpu_vulkan_lt2_pt_spec_half_unwritten(void)
{
	return pt.spec_half_unwritten;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_rr_diffuse(void)
{
	return pt.rr_guides_ready_this_frame ? pt.rr_guides[1] : NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_rr_specular(void)
{
	return pt.rr_guides_ready_this_frame ? pt.rr_guides[2] : NULL;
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
	lt2.uniforms_buf = xgpu_vulkan_buffer_create_dynamic((uint32_t)sizeof(struct xgpu_vulkan_lt2_common),
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	lt2.uniforms_handle = lt2.uniforms_buf && xgpu_vulkan_buffer_is_direct(lt2.uniforms_buf) ?
		xgpu_vulkan_buffer_handle(lt2.uniforms_buf) : VK_NULL_HANDLE;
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
#define LT2_PREPARE_THREADS_MOST 24
static struct
{
	int batching;
	int kernels[LT2_KERNELS_MOST];
	int count;
	int skipped;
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
	const char *env = getenv("HALO_VULKAN_COMPILE_THREADS");
	int wanted = processors > 0 ? (int)processors : 1;
	int slot, attr_ok;
	pthread_attr_t attr;

	if (!lt2_prepare_batch.count)
		return;
	if (env && *env)
	{
		int override = atoi(env);

		if (override > 0)
			wanted = override;
	}
	if (wanted < 1)
		wanted = 1;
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
	attr_ok = pthread_attr_init(&attr) == 0;
	if (attr_ok)
	{
#ifdef HALO_ANDROID
		(void)pthread_attr_setstacksize(&attr, 2u << 20);
#else
		(void)pthread_attr_setstacksize(&attr, 4u << 20);
#endif
	}
	__atomic_store_n(&lt2_prepare_batch.running, 1, __ATOMIC_RELEASE);
	while (lt2_prepare_batch.started < wanted &&
		pthread_create(&lt2_prepare_batch.threads[lt2_prepare_batch.started], attr_ok ? &attr : NULL,
			lt2_prepare_worker, (void *)(intptr_t)lt2_prepare_batch.started) == 0)
	{
		lt2_prepare_batch.started++;
	}
	if (attr_ok)
		pthread_attr_destroy(&attr);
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
	if (lt2_prepare_batch.skipped > 0)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: %d of %d kernels made in %.2f s on %d threads (skipped %d inactive)%s",
			made, lt2_prepare_batch.count, (double)(now.tv_sec - lt2_prepare_batch.began.tv_sec) +
			(double)(now.tv_nsec - lt2_prepare_batch.began.tv_nsec) / 1.0e9,
			threads ? threads : 1, lt2_prepare_batch.skipped,
			lt2_prepare_batch.stop ? " (stopped)" : wait ? "" : ", lt2 drawn from now");
	}
	else
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: %d of %d kernels made in %.2f s on %d threads%s", made,
			lt2_prepare_batch.count, (double)(now.tv_sec - lt2_prepare_batch.began.tv_sec) +
			(double)(now.tv_nsec - lt2_prepare_batch.began.tv_nsec) / 1.0e9,
			threads ? threads : 1,
			lt2_prepare_batch.stop ? " (stopped)" : wait ? "" : ", lt2 drawn from now");
	}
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
	lt2_prepare_batch.skipped = 0;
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

	if (internal && slot >= 0 && slot < LT2_BUFFERS &&
		(internal->buffers[slot] != buffer || (buffer && xgpu_vulkan_buffer_is_direct(buffer))))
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

/* DLSS-RR albedo guide images (diffuse & specular) that compute writes in lt2_draw()
 * and deferred-decal compose (xgpu_vulkan_lt_compose decals_alone=1) updates as MRT
 * color attachments so DLSS-RR never demodulates post-decal radiance against stale
 * pre-decal floor albedos. */
static struct xgpu_vulkan_image *lt2_rr_target_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image)
	{
		const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(image);

		if (had->width == width && had->height == height && had->format == format &&
			(had->usage & XGPU_VULKAN_USAGE_TARGET) != 0)
			return image;
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE | XGPU_VULKAN_USAGE_TARGET;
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
	{
		struct xgpu_vulkan_buffer *b = internal->buffers[k];

		key = lt2_key_add(key, b ? (uint64_t)(uintptr_t)xgpu_vulkan_buffer_handle(b) : 0);
		if (b && xgpu_vulkan_buffer_is_direct(b))
			key = lt2_key_add(key, (uint64_t)xgpu_vulkan_buffer_offset(b) + 1ull);
	}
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

static void lt2_buffers_touch_and_pin(const struct lt2_internal *internal, struct lt2_async_set_ref *async_ref)
{
	int k;

	if (!internal)
		return;
	for (k = 0; k < LT2_BUFFERS; k++)
	{
		struct xgpu_vulkan_buffer *b = internal->buffers[k];

		if (!b || !xgpu_vulkan_buffer_is_direct(b))
			continue;
		(void)xgpu_vulkan_buffer_handle(b);
		if (async_ref && async_ref->pinned_count < LT2_BUFFERS + 1u)
		{
			uint32_t slot = 0;

			if (xgpu_vulkan_buffer_pin_offset(b, (VkDeviceSize)xgpu_vulkan_buffer_offset(b), &slot))
			{
				async_ref->pinned_buffers[async_ref->pinned_count] = b;
				async_ref->pinned_slots[async_ref->pinned_count] = slot;
				async_ref->pinned_count++;
			}
		}
	}
	if (lt2.uniforms_buf && lt2.uniforms_handle &&
		internal->uniforms.buffer == lt2.uniforms_handle)
	{
		(void)xgpu_vulkan_buffer_handle(lt2.uniforms_buf);
		if (async_ref && async_ref->pinned_count < LT2_BUFFERS + 1u)
		{
			uint32_t slot = 0;

			if (xgpu_vulkan_buffer_pin_offset(lt2.uniforms_buf, internal->uniforms.offset, &slot))
			{
				async_ref->pinned_buffers[async_ref->pinned_count] = lt2.uniforms_buf;
				async_ref->pinned_slots[async_ref->pinned_count] = slot;
				async_ref->pinned_count++;
			}
		}
	}
}

static void lt2_async_set_mark_buffers(const struct lt2_async_set_ref *ref, uint64_t async_serial)
{
	uint32_t i;

	if (!ref || !async_serial)
		return;
	for (i = 0; i < ref->pinned_count; i++)
		xgpu_vulkan_buffer_mark_async(ref->pinned_buffers[i], async_serial);
}

static void lt2_async_set_release(struct lt2_async_set_ref *ref, uint64_t serial)
{
	uint32_t i;

	if (!ref)
		return;
	for (i = 0; i < ref->pinned_count; i++)
		xgpu_vulkan_buffer_unpin_slot(ref->pinned_buffers[i], ref->pinned_slots[i], serial);
	ref->pinned_count = 0;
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
		(void)xgpu_vulkan_buffer_descriptor(internal->buffers[k] ? internal->buffers[k] : lt2.blank_buffer, &buffers[k]);
	if (!lt2.persistent[index].initialized)
	{
		lt2_set_write(frame, lt2.persistent[index].set, structure);
		for (b = 0; b < 4; b++)
			for (k = 0; k < LT2_IMAGES; k++)
				lt2.persistent[index].views[b][k] = images[b][k].imageView;
		for (k = 0; k < LT2_BUFFERS; k++)
		{
			lt2.persistent[index].buffers[k] = buffers[k].buffer;
			lt2.persistent[index].buffer_offsets[k] = buffers[k].offset;
		}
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
			int changed = k < LT2_BUFFERS &&
				(buffers[k].buffer != lt2.persistent[index].buffers[k] ||
				buffers[k].offset != lt2.persistent[index].buffer_offsets[k]);

			if (changed)
			{
				lt2.persistent[index].buffers[k] = buffers[k].buffer;
				lt2.persistent[index].buffer_offsets[k] = buffers[k].offset;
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
		async_ref->pinned_count = 0;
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
				lt2_buffers_touch_and_pin(internal, async_ref);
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
			lt2_buffers_touch_and_pin(internal, async_ref);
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
			lt2_buffers_touch_and_pin(internal, async_ref);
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
			lt2_buffers_touch_and_pin(internal, async_ref);
			return lt2.kept[victim].set;
		}
	}
	{
		VkDescriptorSet once = lt2_set_once_ex(frame, structure, async_ref);

		if (once)
			lt2_buffers_touch_and_pin(internal, async_ref);
		return once;
	}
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
		(void)xgpu_vulkan_buffer_descriptor(internal->buffers[k] ? internal->buffers[k] : lt2.blank_buffer, &buffers[k]);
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
		uint32_t slot_offset = 0;
		unsigned char *bytes = lt2.uniforms_buf ?
			xgpu_vulkan_buffer_map_direct(lt2.uniforms_buf, (uint32_t)sizeof(*frame->common), &slot_offset) : NULL;

		if (bytes)
		{
			memcpy(bytes, frame->common, sizeof(*frame->common));
			internal->uniforms.buffer = xgpu_vulkan_buffer_handle(lt2.uniforms_buf);
			internal->uniforms.offset = slot_offset;
		}
		else
		{
			bytes = xgpu_vulkan_upload(sizeof(*frame->common), 256, &internal->uniforms);
			if (!bytes)
				return 0;
			memcpy(bytes, frame->common, sizeof(*frame->common));
		}
		internal->uniforms_serial = xgpu_vulkan_serial();
		if (internal->uniforms.buffer != prev_buf)
			internal->key_dirty = 1;
	}
	return 1;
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
			lt2.vkCmdDispatchIndirect(commands, xgpu_vulkan_buffer_handle(buffer),
				(VkDeviceSize)xgpu_vulkan_buffer_offset(buffer) + offset);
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
	lt2.vkCmdFillBuffer(commands, handle, (VkDeviceSize)xgpu_vulkan_buffer_offset(buffer) + offset,
		size ? size : VK_WHOLE_SIZE, value);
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
	copy.srcOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(from);
	copy.dstOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(to);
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
	if (!frame || !buffer || !bytes || !lt2_make())
		return 0;
	if (xgpu_vulkan_buffer_is_direct(buffer))
	{
		uint32_t prev_off = xgpu_vulkan_buffer_offset(buffer);

		if (!xgpu_vulkan_buffer_dynamic_upload(buffer, offset, bytes, size))
			return 0;
		if (xgpu_vulkan_buffer_offset(buffer) != prev_off && frame->internal)
		{
			struct lt2_internal *internal = frame->internal;

			internal->key_dirty = 1;
		}
		return 1;
	}
	if (xgpu_vulkan_buffer_write_direct_idle(buffer, offset, bytes, size))
		return 1;
	if (!(dst = xgpu_vulkan_buffer_handle(buffer)))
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

/* Ensure and bind all persistent wavefront PT images and run wavefront tracing
 * (xgpu_vulkan_lt2_wavefront.inc), then DLSS-RR / async overlap / frame compose
 * orchestration (xgpu_vulkan_lt2_dlss_rr.inc). */
#include "xgpu_vulkan_lt2_wavefront.inc"
#include "xgpu_vulkan_lt2_dlss_rr.inc"

/* ---------- the frame */

extern int pt_registry_last_skipped(void);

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
	lt2_prepare_batch.skipped = 0;
	pt_on = xgpu_vulkan_pt_on();
	sources_only = xgpu_vulkan_pt_sources_only();
	rr_capable = pt.rr && xgpu_vulkan_dlss_rr_available();
	/* Initialize hardware SER before pt_registry_prepare() so SER-bypassed compute
	   bounce shaders (shade_model x4, shade_bsp x4, trace_posfetch) are not compiled. */
	if (pt_on && pt.wavefront && lt2_make())
		(void)lt2_ser_ensure();
	pt_registry_prepare(pt_on, pt.wavefront, rr_capable, pt.di_fused_on,
		pt.ray_sort_on, pt.di_fused_on, pt.restir_gi_on || pt.restir_spec_on, pt.sharc_on,
		sources_only, lt2.ser_ready);
	lt2_prepare_batch.skipped = pt_registry_last_skipped();
	xgpu_vulkan_lt2_lights_prepare();
	xgpu_vulkan_lt2_volume_prepare();
	xgpu_vulkan_lt2_kernel_prepare("lt2_fog_screen.comp");
	xgpu_vulkan_lt2_effects_prepare();
	xgpu_vulkan_lt_sky_atmo_prepare();
	/* Live wavefront PT at scale == 1 skips lt2_vis.comp completely (uses VisBuf /
	   Light BVH instead); defer lt2_vis.comp to lazy on-demand compile if the user
	   ever enters Photo / Reference / scale > 1 / Hybrid mode. */
	{
		const char *scale_env = getenv("HALO_LT2_SCALE");
		int scale_one = !scale_env || !*scale_env || atoi(scale_env) <= 1;

		if (!(sources_only && pt.wavefront && !pt.reference && pt.bounces == 1 && pt.samples <= 3 && scale_one))
			xgpu_vulkan_lt2_vis_prepare();
		else
			lt2_prepare_batch.skipped++;
	}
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

	/* Ensure any pending Window 1 prepass async work is synchronized before returning
	 * (in case lt2_draw returned early). Window 2 POST async work (lights_air + sharc + regir)
	 * is intentionally NOT waited here: it kicks right before DLSS-RR / FSR 4 and waits at the
	 * next frame's PREPASS_BEGIN (or before PT compute if buffer-only). */
	xgpu_vulkan_lt2_prepass_async_wait();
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
