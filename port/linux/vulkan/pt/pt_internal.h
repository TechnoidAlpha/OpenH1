/*
PT_INTERNAL.H

Shared internal state and cross-translation-unit interface for the LT2 /
Wavefront Path Tracing / DLSS-RR & async orchestration modules:
  - port/linux/vulkan/xgpu_vulkan_lt2.c  Core infrastructure, state, descriptors, dispatch
  - port/linux/vulkan/pt/pt_wavefront.c  Wavefront PT top-level orchestrator, bounce & resolve
  - port/linux/vulkan/pt/pt_ser.c        Hardware SER bounce & reflection RT pipelines / SBTs
  - port/linux/vulkan/pt/pt_wf_resources.c Wavefront buffers/images, continuity & readbacks
  - port/linux/vulkan/pt/pt_wf_di.c      Lamp grid, ReGIR clipmap/PVS/vis & Direct Illumination
  - port/linux/vulkan/pt/pt_dlss_rr.c    DLSS-RR guide wiring, Window-1 prepass & frame compose
  - port/linux/vulkan/pt/pt_async_graph.c Declarative Window-2 async graph planner & validator
  - port/linux/vulkan/pt/pt_camera.c     Canonical per-frame camera continuity classifier
*/

#ifndef XGPU_VULKAN_PT_INTERNAL_H
#define XGPU_VULKAN_PT_INTERNAL_H

#include "xgpu_vulkan_lt2.h"
#include "pt_camera.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

struct lt2_graph_hazard;

/* Lane D & Primary helpers shared across LT2 / Wavefront PT / DLSS-RR modules. */
extern int xgpu_vulkan_lt2_primary_mode(void);
extern void xgpu_vulkan_lt2_lights_draw_deferred(struct xgpu_vulkan_lt2_frame *frame);
extern void xgpu_vulkan_lt2_lights_air(struct xgpu_vulkan_lt2_frame *frame);
extern int xgpu_vulkan_lt2_lights_air_needed(const struct xgpu_vulkan_lt2_frame *frame);
extern int xgpu_vulkan_lt2_lights_air_use_async(struct xgpu_vulkan_lt2_frame *frame);
extern int xgpu_vulkan_lt2_lights_air_queue_dlss(struct xgpu_vulkan_lt2_frame *frame);
extern void xgpu_vulkan_lt2_lights_air_kick_dlss(struct xgpu_vulkan_lt2_frame *kept_frame);
extern void xgpu_vulkan_lt2_lights_air_cancel_dlss(void);
extern int xgpu_vulkan_lt2_lights_sun_count(void);
extern int xgpu_vulkan_lt2_lights_changing_count(void);
extern int xgpu_vulkan_lt2_lights_changing_visible_count(const float camera[4][4]);

#define LT2_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
	F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateSampler) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdDispatchIndirect) \
	F(vkCmdFillBuffer) F(vkCmdCopyBuffer) F(vkCmdPipelineBarrier) F(vkFreeDescriptorSets) F(vkDestroyPipeline)

/* the descriptor pools in turn: one a frame in flight and more, each reset
once the GPU is done with the submission that last used it */
#define LT2_POOLS 8
#define LT2_POOL_SETS 256
#ifndef LT2_KERNELS_MOST
#define LT2_KERNELS_MOST 320
#endif
/* the sets kept by their slots (a frame's dispatches find the frame
before's): each made once, reused in place once the GPU is done with it */
#define LT2_CACHE 2048
#define LT2_CACHE_HASH 4096
/* persistent descriptor sets allocated once and updated in place via targeted slot diffs
when idle (not bound in the current submission, not pinned, and GPU completed) */
#define LT2_PERSISTENT_SETS 32
/* lt2_core_section / lt2_dispatch_any flag: omit preceding barrier to overlap disjoint dispatches */
#define LT2_DISPATCH_NO_BARRIER 1u

#ifndef LT2_CORE_TU
/* Wavefront queue stride limits (defined identically in xgpu_vulkan_lt2.c for test_pt_stripes.py). */
enum
{
	PT_WF_RAY_BYTES = 32,
	PT_WF_HIT_BYTES = 24,
	PT_WF_MODEL_BYTES = 4,
	PT_WF_RESULT_BYTES = 8,
	PT_WF_MAX_RAYS = 0x00ffffff
};
#endif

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

struct lt2_state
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
		/* Wave 62A: cached pointer into generated lt2_graph_hazards[] table. */
		const struct lt2_graph_hazard *hazard;
		int hazard_resolved;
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
	/* the kept sets (lt2_core_set): each its key, its last submission, and the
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
	/* Canonical per-frame camera continuity (updated once per LT2 frame in xgpu_vulkan_lt2.c) */
	struct pt_camera_continuity camera;
	uint32_t camera_last_width, camera_last_height, camera_last_photo_active;
	/* the frame's dispatches in one piece of outside work (lt2_core_section): its
	commands, the images it named, its submission, narrow hazard tracking, and
	currently bound descriptor sets */
	VkCommandBuffer section;
	int open;
	struct xgpu_vulkan_image *named[LT2_IMAGES];
	int named_count;
	uint64_t section_serial;
	VkPipelineStageFlags pending_src_stages;
	VkAccessFlags pending_src_access;
	/* Wave 62A: SPIR-V-derived exact barrier hazard tracking for the open lt2_section. */
	uint64_t dirty_img_w[2];
	uint64_t dirty_img_r[2];
	uint32_t dirty_buf_w;
	uint32_t dirty_buf_r;
	uint32_t dirty_indirect_buf_w;
	VkPipelineStageFlags pending_indirect_stages;
	VkAccessFlags pending_indirect_access;
	int dirty_unknown;
	struct xgpu_vulkan_image *dirty_img_ptr[LT2_IMAGES];
	struct xgpu_vulkan_buffer *dirty_buf_ptr[LT2_BUFFERS];
	int derived_barriers_on;
	int log_barriers_on;
	int logged_barriers_once;
	uint32_t frame_barriers_checked;
	uint32_t frame_barriers_emitted;
	uint32_t frame_barriers_elided_derived;
	uint32_t frame_barriers_elided_explicit;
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
	/* Window 1 prepass async compute weather tracking (Window 2 state lives in pt_async_graph) */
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
};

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

struct lt2_pt_state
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
	struct xgpu_vulkan_image *rr_guides[4], *rr_diffuse_owned, *rr_distance[2], *rr_depth, *rr_pre_transp;
	int rr_diffuse_aliased;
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
		*wf_results, *sharc, *lamp_grid, *regir, *regir_cell_pvs, *regir_vis[2], *hot_lamps;
	const struct xgpu_vulkan_buffer *hot_lamps_src;
	int hot_lamps_valid;
	uint32_t hot_lamps_cap, hot_lamps_count;
	uint64_t hot_lamps_generation;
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
	int compose_clear, composed_in_lt2, linear_hdr_this_frame, keep_spec_half, spec_half_unwritten, rr_guides_ready_this_frame;
	int feedback_valid;
	uint64_t feedback_frame, feedback_generation;
	int32_t feedback_corners[4];
	float feedback_camera[4][4];
	uint32_t feedback_width, feedback_height;
	int feedback_scale;
	enum pt_secondary_mode secondary_mode;
	int secondary_candidates, secondary_force;
	struct xgpu_vulkan_buffer *secondary_read, *secondary_write;
};

struct lt2_pt_native_view
{
	struct xgpu_vulkan_image *surf, *mat, *albedo, *emission;
};

struct lt2_photo_mode_state
{
	uint32_t active;
	uint32_t sample_index;
	uint32_t bounces;
	uint32_t flags;
};

/* Shared global state (defined in xgpu_vulkan_lt2.c). */
extern struct lt2_state lt2_state;
extern struct lt2_pt_state lt2_pt;
extern struct lt2_pt_native_view lt2_pt_native_view;
extern struct lt2_photo_mode_state lt2_photo_mode;

/* Canonical per-frame camera continuity accessor (defined in xgpu_vulkan_lt2.c). */
extern const struct pt_camera_continuity *pt_camera_continuity_current(void);

/* Core LT2 infrastructure primitives (defined in xgpu_vulkan_lt2.c). */
int lt2_core_make(void);
int lt2_core_kernel_index(const char *kernel, int make);
struct xgpu_vulkan_image *lt2_core_rr_target_image(struct xgpu_vulkan_image *image, uint8_t format,
	uint32_t width, uint32_t height);
struct xgpu_vulkan_image *lt2_core_pt_gbuf_image(struct xgpu_vulkan_image *image, uint32_t width,
	uint32_t height, int async_hint, int need_storage);
void lt2_core_async_set_mark_buffers(const struct lt2_async_set_ref *ref, uint64_t async_serial);
void lt2_core_async_set_release(struct lt2_async_set_ref *ref, uint64_t serial);
VkDescriptorSet lt2_core_set_ex(struct xgpu_vulkan_lt2_frame *frame, struct lt2_async_set_ref *async_ref);
VkDescriptorSet lt2_core_set(struct xgpu_vulkan_lt2_frame *frame);
VkCommandBuffer lt2_core_section(struct xgpu_vulkan_lt2_frame *frame,
	VkPipelineStageFlags dst_stages, VkAccessFlags dst_access, uint32_t flags);
void lt2_core_hazard_mark_all_dirty(void);
int lt2_core_ensure_uniforms(struct xgpu_vulkan_lt2_frame *frame);
int lt2_core_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value, const char *timer);
int lt2_core_scale_for(uint32_t width, uint32_t height, int path_traced);
void lt2_core_scale_corners(const int32_t from[4], int scale, uint32_t width, uint32_t height, int32_t to[4]);
double lt2_core_seconds(int *game);
uint64_t lt2_core_wf_queue_bytes(uint64_t pixels, uint64_t rays, int sorted);
uint32_t lt2_core_wf_stripe_height(uint32_t width, uint32_t height, uint32_t spp, int sorted,
	uint32_t requested, uint32_t max_range, uint64_t local_vram);

/* Wavefront PT & Hardware SER entry points (pt_ser.c, pt_wf_resources.c, pt_wavefront.c). */
int pt_wf_ser_ensure(void);
int pt_wf_model_cubes(struct xgpu_vulkan_lt2_frame *frame);
int pt_wf_use_half_res_buf(const struct xgpu_vulkan_lt2_frame *frame, int rr);
int pt_wf_ensure_images(struct xgpu_vulkan_lt2_frame *frame, int rr,
	int *out_fuse_rr, int *out_use_gi, int *out_use_spec, int *out_half_res);
int pt_wf_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr,
	const struct pt_trace_args *base, int *rr_guides_done, int *air_kicked);

/* Independent post-RR precursors batched into Window 2 (XGPU_VULKAN_ASYNC_STAGE_POST)
 * behind DLSS-RR / FSR: lt2_pt_sun_vis.comp, half-res lt2_weather_precip.comp (mode=1),
 * and half-res lt2_volumetric_blasts.comp (half_res=1). Every bound image/buffer is
 * strictly VK_SHARING_MODE_CONCURRENT (zero EXCLUSIVE resources). */
struct lt2_post_precursors
{
	int has_sun_vis;
	uint32_t sun_vis_own[4];
	struct xgpu_vulkan_buffer *sun_buffer;

	int has_weather;
	uint32_t weather_groups[3];
	struct
	{
		int32_t corners[4];
		int32_t inputs_rect[4];
		uint32_t params[4];
	} weather_own;
	struct xgpu_vulkan_image *weather_half;

	int has_blasts;
	uint32_t blasts_groups[3];
	struct
	{
		int32_t corners[4];
		int32_t inputs_rect[4];
		int32_t dispatch_rect[4];
	} blasts_own;
	struct xgpu_vulkan_buffer *blasts_buffer;
	struct xgpu_vulkan_image *blasts_half;
};

/* Window-2 post-async gate & post-RR precursor coordination (pt_async_graph.c <-> visibility.c / pt_wavefront.c). */
int pt_async_post_allowed(void);
void pt_post_async_wait_precursors(void);
int xgpu_vulkan_lt2_visibility_post_async_prepare(struct xgpu_vulkan_lt2_frame *frame,
	int pt_mode, int linear_hdr, struct lt2_post_precursors *out);
void xgpu_vulkan_lt2_visibility_post_async_finish(uint64_t async_serial,
	int sun_vis_done, int weather_done, int blasts_done);
void xgpu_vulkan_lt2_visibility_post_async_cancel(void);

/* DLSS-RR, async compute & frame compose entry point (defined in pt/pt_dlss_rr.c). */
int pt_rr_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block);

#endif
