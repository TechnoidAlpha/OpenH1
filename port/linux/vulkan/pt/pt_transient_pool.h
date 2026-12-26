/*
PT_TRANSIENT_POOL.H

Wave 46A (Carmack #4): Static Transient Physical Memory-Aliasing Pool for
non-overlapping Path Tracer scratch images (VK_IMAGE_CREATE_ALIAS_BIT).

Two cleanly separated layers:
  1. Pure-C11 static lifetime-interval aliasing planner (pt_alias_plan_compute,
     pt_alias_plan_verify) with zero Vulkan dependencies so it can be unit-tested
     standalone under ASan/UBSan.
  2. Vulkan transient pool manager (pt_transient_pool_*) backed by a single
     DEVICE_LOCAL xgpu_vulkan_alias_heap, with HALO_PT_TRANSIENT_ALIAS=1/0
     runtime A/B toggle and automatic unaliased fallback.

Header is strict C89-compatible so both gnu89 (pt_denoise.c, xgpu_vulkan_lt2.c)
and gnu11 (pt_transient_pool.c) translation units can include it cleanly.
*/

#ifndef HALO_VULKAN_PT_TRANSIENT_POOL_H
#define HALO_VULKAN_PT_TRANSIENT_POOL_H

#include <stddef.h>
#include <stdint.h>

struct xgpu_vulkan_image;
struct xgpu_vulkan_lt2_frame;

/* Canonical Path Tracer frame execution phases for static lifetime-interval
   aliasing. Two transient images whose [first_phase, last_phase] intervals are
   strictly disjoint (a.last < b.first || b.last < a.first) safely alias the
   same physical VkDeviceMemory byte range via VK_IMAGE_CREATE_ALIAS_BIT and
   explicit UNDEFINED -> GENERAL aliasing barriers at phase handoff. */
enum pt_transient_phase
{
	/* Phase 0: DI candidate generation & temporal/spatial reuse (di_res_temp). */
	PT_PHASE_DI_REUSE = 0,
	/* Phase 1: DI shading -> bounce/resolve (wf_prim_rad, wf_half_mat). */
	PT_PHASE_DI_SHADE_TO_RESOLVE = 1,
	/* Phase 2: Bounce trace/resolve -> ReBLUR temporal (wf_indirect_half, atrous_var[0] write). */
	PT_PHASE_BOUNCE_TO_TEMPORAL = 2,
	/* Phase 3: ReBLUR multi-pass A-Trous spatial denoising (atrous_diff/spec/var[0..1]). */
	PT_PHASE_DENOISE_ATROUS = 3,
	/* Phase 4: Post-resolve / DLSS-RR transparents handoff (rr_pre_transp). */
	PT_PHASE_POST_RESOLVE_RR = 4,
	PT_PHASE_COUNT = 5
};

/* Logical transient resource IDs shared across pt_denoise.c and wavefront PT
   (pt_wf_resources.c). Stable IDs allow independent modules to declare into
   and acquire from the same unified physical alias heap. */
enum pt_transient_id
{
	PT_TRANSIENT_DI_RES_TEMP = 0,
	PT_TRANSIENT_WF_PRIM_RAD = 1,
	PT_TRANSIENT_WF_HALF_MAT = 2,
	PT_TRANSIENT_WF_INDIRECT_HALF = 3,
	PT_TRANSIENT_ATROUS_DIFF_0 = 4,
	PT_TRANSIENT_ATROUS_DIFF_1 = 5,
	PT_TRANSIENT_ATROUS_SPEC_0 = 6,
	PT_TRANSIENT_ATROUS_SPEC_1 = 7,
	PT_TRANSIENT_ATROUS_VAR_0 = 8,
	PT_TRANSIENT_ATROUS_VAR_1 = 9,
	PT_TRANSIENT_RR_PRE_TRANSP = 10,
	PT_TRANSIENT_MAX = 16
};

struct pt_alias_req
{
	uint32_t id;
	uint64_t size;
	uint64_t alignment;
	uint32_t first_phase;
	uint32_t last_phase;
};

struct pt_alias_plan
{
	uint64_t total_unaliased_bytes;
	uint64_t total_aliased_bytes;
	uint64_t saved_bytes;
	uint32_t count;
};

/* Pure-C greedy descending-size first-fit lifetime-interval packer.
   Assigns offsets_out[i] for each reqs[i] (0 <= i < count).
   Returns 1 on success, 0 on invalid input or overflow. */
int pt_alias_plan_compute(const struct pt_alias_req *reqs, uint32_t count,
	uint64_t *offsets_out, struct pt_alias_plan *plan_out);

/* Independent O(N^2) invariant checker proving alignment, bounds, and zero
   byte overlap for every pair of temporally overlapping requests.
   Returns 1 if valid, 0 on any violation. */
int pt_alias_plan_verify(const struct pt_alias_req *reqs, uint32_t count,
	const uint64_t *offsets, const struct pt_alias_plan *plan);

#ifndef PT_TRANSIENT_POOL_PLANNER_ONLY

/* Returns 1 when physical memory aliasing is enabled (HALO_PT_TRANSIENT_ALIAS,
   default 1; set "0" to force individual unaliased xgpu_vulkan_lt2_image()
   allocations for A/B verification). */
int pt_transient_pool_enabled(void);

/* Mark the beginning of a Path Tracer frame (refreshes settings toggle and
   resets per-frame acquire tracking; preserves sticky reservations so steady-
   state frames do zero allocations or heap rebuilds). */
void pt_transient_pool_begin_frame(void);

/* Declare or update a transient 2D compute/sampled image slot in the pool.
   Passing width == 0 or height == 0 unreserves the slot. */
void pt_transient_pool_reserve(uint32_t id, uint8_t format, uint32_t width, uint32_t height,
	uint32_t first_phase, uint32_t last_phase);

/* Remove a transient slot from the pool (triggers rebuild on next realise). */
void pt_transient_pool_unreserve(uint32_t id);

/* Build or rebuild the backing alias heap and image views if reservations or
   settings changed since the previous realise. Zero-cost no-op in steady state.
   Returns 1 if all active reservations have valid images, 0 on allocation failure. */
int pt_transient_pool_realise(void);

/* Retrieve the realised image for id (NULL if unreserved or not realised). */
struct xgpu_vulkan_image *pt_transient_pool_get_image(uint32_t id);

/* Emit a Vulkan-spec-compliant aliasing acquire barrier (UNDEFINED -> GENERAL)
   inside the active LT2 compute section before the phase's first write to id
   (or a batch of IDs in a single vkCmdPipelineBarrier). No-op when unaliased. */
void pt_transient_pool_acquire(struct xgpu_vulkan_lt2_frame *frame, uint32_t id);
void pt_transient_pool_acquire_many(struct xgpu_vulkan_lt2_frame *frame,
	const uint32_t *ids, uint32_t count);

/* Safely destroy all pooled images and the shared alias heap via the deferred
   timeline garbage queue (called from xgpu_vulkan_lt2_kernels_stop). */
void pt_transient_pool_shutdown(void);

#endif /* !PT_TRANSIENT_POOL_PLANNER_ONLY */

#endif /* HALO_VULKAN_PT_TRANSIENT_POOL_H */
