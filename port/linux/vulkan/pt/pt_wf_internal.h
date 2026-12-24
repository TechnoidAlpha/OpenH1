/*
PT_WF_INTERNAL.H

Private cross-module interface shared ONLY among the Wavefront PT phase modules:
  - port/linux/vulkan/pt/pt_wavefront.c     Top-level Wavefront PT frame orchestrator & resolve
  - port/linux/vulkan/pt/pt_ser.c           Hardware SER bounce & reflection RT pipelines / SBTs
  - port/linux/vulkan/pt/pt_wf_resources.c  Persistent/transient buffers & images, continuity & readbacks
  - port/linux/vulkan/pt/pt_wf_di.c         Lamp grid, ReGIR clipmap/PVS/vis & Direct Illumination stages
*/

#ifndef XGPU_VULKAN_PT_WF_INTERNAL_H
#define XGPU_VULKAN_PT_WF_INTERNAL_H

#include "pt_internal.h"

#include <stddef.h>
#include <stdint.h>

/* Wavefront & Hardware SER push-constant flags shared across phase modules. */
#define SER_OWN_FLAG_BOUNCE2          (1u << 28u)
#define SER_OWN_FLAG_SPEC_MULTIBOUNCE (1u << 30u)
#define WF_FLAG_SECONDARY_REGIR       (1u << 31u)
#define WF_READ_FLAG_RESTIR_PT        16
#define WF_READ_FLAG_SER_DI_UNIFIED   32
#define WF_READ_FLAG_SER_SPLIT_SBT    64
#define WF_READ_FLAG_SER_NO_INLINE_MB 128
#define WF_READ_FLAG_SER_B2_SBT       256
#define WF_READ_FLAG_PT_STATS         512

/* Wavefront counters, probe, stats, and secondary feedback buffer sizes. */
#define PT_WF_COUNT_BYTES             1152u
#define PT_WF_PROBE_BYTES             (17u * 16u)
#define PT_WF_STATS_OFFSET            (288u * 4u)
#define PT_WF_STATS_BYTES             (16u * 4u)
/* Each table is 65,536 buckets of four words (lt2_pt_secondary.glsl). */
#define PT_SECONDARY_BYTES            (65536u * 4u * sizeof(uint32_t))

/* Canonical LT2 buffer & image slot indices for wavefront passes. */
enum
{
	PT_WF_SLOT_COUNTS     = LT2_BUFFER_OWN_DIRECT + 0,
	PT_WF_SLOT_PIXEL_MAP  = LT2_BUFFER_OWN_DIRECT + 1,
	PT_WF_SLOT_RAYS       = LT2_BUFFER_OWN_DIRECT + 2,
	PT_WF_SLOT_LAMP_GRID  = LT2_BUFFER_OWN_MOVERS + 0,
	PT_WF_SLOT_HITS       = LT2_BUFFER_OWN_MOVERS + 1,
	PT_WF_SLOT_MODEL_META = LT2_BUFFER_OWN_REFLECT + 0,
	PT_WF_SLOT_RESULTS    = LT2_BUFFER_OWN_EFFECTS + 3,
	PT_WF_SLOT_SHARC      = LT2_BUFFER_OWN_STILL + 0,
	PT_WF_SLOT_RAY_ORDER  = LT2_BUFFER_OWN_STILL + 2,

	PT_WF_IMG_RES_CURR          = LT2_IMAGE_OWN_DIRECT + 1,
	PT_WF_IMG_PRIM_RAD          = LT2_IMAGE_OWN_DIRECT + 5,
	PT_WF_IMG_PRE_TRANSP        = LT2_IMAGE_OWN_DIRECT + 6,
	PT_WF_IMG_RES_TEMP          = LT2_IMAGE_OWN_DIRECT + 7,
	PT_WF_IMG_HALF_REPROJ       = LT2_IMAGE_OWN_MOVERS + 0,
	PT_WF_IMG_HALF_SURF_CURR    = LT2_IMAGE_OWN_MOVERS + 1,
	PT_WF_IMG_GI_RES_POS_CURR   = LT2_IMAGE_OWN_MOVERS + 4,
	PT_WF_IMG_SPEC_RES_POS_CURR = LT2_IMAGE_OWN_STILL + 6,
	PT_WF_IMG_SPEC_RES_RAD_CURR = LT2_IMAGE_OWN_STILL + 7
};

/* Transient wavefront buffer capacities & feature availability populated by pt_wf_ensure_transient_buffers. */
struct pt_wf_transient_layout
{
	uint32_t di_pixels;
	uint32_t stripe_pixels;
	uint32_t max_rays;
	uint32_t hits_cap;
	int use_ser;
	int use_ser_di_unified;
	int use_ray_sort;
	int use_sharc;
	int use_lamp_grid;
	int use_lamp_bvh;
	int use_secondary;
	int sec_budget;
	int sec_history;
};

/* Per-frame Direct Illumination, ReGIR & write-list state orchestrated by pt_wf_di.c. */
struct pt_wf_di_ctx
{
	int rr;
	int half_res_buf;
	int fuse_rr_guides;
	int use_restir_gi;
	int use_restir_spec;
	int use_fused_resolve;
	int use_checker_di;
	int use_quad_di;
	int use_ray_sort;
	int use_lamp_bvh;
	int use_secondary;
	int use_ser_di_unified;
	int use_fused_decoupled_di;
	int use_inline_di_vis;
	int split_bounce;
	int use_half_mat;
	int use_guide_prev;
	int use_half_reproj;
	int has_sun_early;
	int frame_history;

	/* ReGIR per-frame state */
	int use_regir;
	int regir_vis_recording;
	int regir_vis_curr_idx;
	int32_t regir_c0_grid[3];
	int32_t regir_c1_grid[3];
	uint32_t regir_bsp_mesh;
	uint32_t regir_lamp_count;
	uint64_t generation;

	/* Write-tracking arrays for DI stages */
	int writes_di[8];
	int di_wc;
	int writes_di_raygen[24];
	int di_raygen_wc;
	int writes_di_vis[4];
	int di_vis_wc;
};

/* ---------- pt_ser.c: Hardware SER bounce & reflection RT pipelines ---------- */
int pt_ser_di_unified_ready(void);
int pt_ser_split_p2_ready(void);
int pt_ser_dispatch_bounce(struct xgpu_vulkan_lt2_frame *frame, int counts_slot,
	uint32_t count_word, const void *own, size_t own_bytes);
int pt_ser_dispatch_bounce2_only(struct xgpu_vulkan_lt2_frame *frame, int counts_slot,
	const void *own, size_t own_bytes);

/* ---------- pt_wf_resources.c: Continuity, buffers/images, hot lamps & readbacks ---------- */
int pt_wf_feedback_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation);
void pt_wf_feedback_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation);
int pt_wf_frame_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number);
int pt_wf_di_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation);
void pt_wf_di_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation);
int pt_wf_half_mat_ready(void);
int pt_wf_ensure_transient_buffers(struct xgpu_vulkan_lt2_frame *frame,
	uint32_t rect_w, uint32_t rect_h, uint32_t stripe_h, uint32_t spp,
	int use_checker_di, int use_quad_di, uint64_t number, uint64_t generation,
	struct pt_wf_transient_layout *out);
void pt_wf_ensure_hot_lamps(struct xgpu_vulkan_lt2_frame *frame);
int pt_wf_copy_range(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	uint32_t src_offset, struct xgpu_vulkan_buffer *to, uint32_t size);
void pt_wf_stats_poll_and_capture(struct xgpu_vulkan_lt2_frame *frame);
void pt_wf_probe_read(struct xgpu_vulkan_lt2_frame *frame);
void pt_wf_sun_vis_poll(const struct xgpu_vulkan_lt2_frame *frame, int frame_history,
	uint32_t stripe_h, uint32_t rect_h, int *out_sun_probe);
void pt_wf_sun_vis_capture(struct xgpu_vulkan_lt2_frame *frame);

/* ---------- pt_denoise.c: Fallback prev-frame canonical guide when VisBuf guide wasn't emitted ---------- */
struct xgpu_vulkan_image *pt_denoise_prev_guide(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number);

/* ---------- pt_wf_di.c: Lamp grid, ReGIR & Direct Illumination orchestration ---------- */
int pt_wf_amd_inline_di_vis_enabled(void);
void pt_wf_di_init_writes(struct pt_wf_di_ctx *di);
int pt_wf_di_update_lamp_grid(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_args *wf);
void pt_wf_di_prepare_regir(struct xgpu_vulkan_lt2_frame *frame, struct pt_wf_di_ctx *di, struct pt_wf_args *wf);
int pt_wf_di_dispatch_stage1a(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_di_ctx *di,
	const uint32_t groups[3], uint32_t rect_w, uint32_t rect_h, uint32_t hits_cap, struct pt_wf_args *wf);
int pt_wf_di_dispatch_stripe(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_di_ctx *di,
	const uint32_t raygen_groups[3], const struct pt_wf_args *wf);
void pt_wf_di_finish_regir_vis(const struct pt_wf_di_ctx *di);

#endif
