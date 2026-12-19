/*
PT_ASYNC_GRAPH.H

Declarative Window-2 (XGPU_VULKAN_ASYNC_STAGE_POST) async compute graph planner
and resource-concurrency validator for Wavefront PT / DLSS-RR / FSR overlap:
  - Batches optional lights_air* + post-RR precursors (sun_vis, half-res
    weather_precip, half-res volumetric_blasts) + sharc_resolve + next-frame
    regir_build onto vk.async_queue behind DLSS-RR / FSR.
  - Tracks armed & in-flight job bitmasks and maps consumer stages
    (PRECURSORS, PREPASS, PT) to exact Vulkan wait stages and overlap flushes.
  - Enforces that every image/buffer slot bound to a Window-2 job belongs to
    the audited VK_SHARING_MODE_CONCURRENT resource contract.
*/

#ifndef XGPU_VULKAN_PT_ASYNC_GRAPH_H
#define XGPU_VULKAN_PT_ASYNC_GRAPH_H

#include "pt_internal.h"

#include <stddef.h>
#include <stdint.h>

/* Declarative Window-2 async compute job bitmask. */
#define PT_ASYNC_JOB_AIR            (1u << 0)
#define PT_ASYNC_JOB_SHARC_RESOLVE  (1u << 1)
#define PT_ASYNC_JOB_REGIR_BUILD    (1u << 2)
#define PT_ASYNC_JOB_SUN_VIS        (1u << 3)
#define PT_ASYNC_JOB_WEATHER_PRECIP (1u << 4)
#define PT_ASYNC_JOB_VOL_BLASTS     (1u << 5)

/* Composite job classes for stage-based dependency resolution. */
#define PT_ASYNC_JOBS_PRECURSORS \
	(PT_ASYNC_JOB_SUN_VIS | PT_ASYNC_JOB_WEATHER_PRECIP | PT_ASYNC_JOB_VOL_BLASTS)
#define PT_ASYNC_JOBS_PREPASS_HAZARD \
	(PT_ASYNC_JOB_AIR | PT_ASYNC_JOB_WEATHER_PRECIP | PT_ASYNC_JOB_VOL_BLASTS)
#define PT_ASYNC_JOBS_ALL \
	(PT_ASYNC_JOB_AIR | PT_ASYNC_JOB_SHARC_RESOLVE | PT_ASYNC_JOB_REGIR_BUILD | \
	 PT_ASYNC_JOB_SUN_VIS | PT_ASYNC_JOB_WEATHER_PRECIP | PT_ASYNC_JOB_VOL_BLASTS)

/* Declarative consumer-stage bitmask for pt_async_graph_wait_stage(). */
#define PT_ASYNC_CONSUMER_PRECURSORS (1u << 0) /* Post-RR sun_flare_hdr (weather/blasts/sun_vis) */
#define PT_ASYNC_CONSUMER_PREPASS    (1u << 1) /* Next-frame prepass/lights (PREPASS_BEGIN / Window 1) */
#define PT_ASYNC_CONSUMER_PT         (1u << 2) /* Next-frame pt_wf_trace (SHaRC / ReGIR / air) */

/* Air-pass dispatch payload passed when PT_ASYNC_JOB_AIR is kicked via lights_air_kick_dlss(). */
struct pt_async_air_dispatch
{
	const char *mark_kernel;
	const char *carry_kernel;
	const char *air_kernel;
	int buffer_slot;
	uint32_t mark_groups[3];
	const void *mark_own;
	size_t mark_own_bytes;
	const void *air_own;
	size_t air_own_bytes;
};

/* Central Window-2 async compute graph coordinator state. */
struct pt_async_graph
{
	/* Declarative job masks:
	 *   armed_jobs     = snapshotted at end of pt_rr_draw, awaiting kick before upscaler
	 *   recorded_jobs  = recorded into the current async command buffer
	 *   in_flight_jobs = submitted to vk.async_queue and not yet acquired by graphics */
	uint32_t armed_jobs;
	uint32_t recorded_jobs;
	uint32_t in_flight_jobs;
	uint64_t in_flight_serial;

	/* Private snapshot of frame/common/internal for Window-2 kick (zero EXCLUSIVE slots). */
	struct xgpu_vulkan_lt2_frame kept_frame;
	struct xgpu_vulkan_lt2_common kept_common;
	struct lt2_internal kept_internal;
	struct lt2_post_precursors kept_prec;

	/* Active Window-2 job execution payload (consumed by async stage callbacks). */
	struct xgpu_vulkan_lt2_frame *active_frame;
	uint32_t active_want_jobs;
	VkBuffer air_buf_handle;
	int k_mark, k_carry, k_air;
	uint32_t mark_groups[3];
	unsigned char mark_own[LT2_OWN_BYTES];
	size_t mark_own_bytes;
	unsigned char air_own[LT2_OWN_BYTES];
	size_t air_own_bytes;
	struct lt2_post_precursors active_prec;
	int k_sun_vis, k_weather, k_blasts;
	struct lt2_async_set_ref set_ref;
	struct lt2_async_set_ref blasts_set_ref;

	/* Non-concurrent slot violation diagnostics (reported once per slot). */
	uint32_t warned_image_slots[(LT2_IMAGES + 31) / 32];
	uint32_t warned_buffer_slots[(LT2_BUFFERS + 31) / 32];
};

extern struct pt_async_graph pt_async_graph;

/* Runtime gates:
 *   pt_async_graph_post_allowed() = async images available + HALO_PT_ASYNC (independent of air)
 *   pt_async_graph_air_allowed()  = post_allowed + HALO_LT2_AIR_ASYNC (gates PT_ASYNC_JOB_AIR only) */
int pt_async_graph_post_allowed(void);
int pt_async_graph_air_allowed(void);

/* Declarative resource-concurrency assertion helpers: verify every non-NULL image and
 * buffer slot bound to a Window-2 frame belongs to the audited CONCURRENT resource set. */
int pt_async_graph_image_slot_concurrent(int slot);
int pt_async_graph_buffer_slot_concurrent(int slot);
int pt_async_graph_assert_resources(const struct xgpu_vulkan_lt2_frame *frame);

/* Snapshot strictly CONCURRENT resources and arm Window-2 jobs at end of pt_rr_draw().
 * sharc_resolve and regir_build stay scheduled on Window-2 async compute whenever
 * pt_async_graph_post_allowed() is true, completely independent of whether lights_air
 * is resetting history or running inline. Falls back to inline sharc_resolve only when
 * Window-2 async is disabled or resource validation fails.
 * Returns the armed PT_ASYNC_JOB_* bitmask (0 if nothing armed). */
uint32_t pt_async_graph_arm(struct xgpu_vulkan_lt2_frame *frame,
	const struct xgpu_world_ao_pass *pass, int want_air_async, int upscaler_active);

/* Kick armed Window-2 jobs onto vk.async_queue right before DLSS-RR / FSR. */
void pt_async_graph_kick(void);

/* Wait for in-flight Window-2 jobs needed by consumer_mask (PT_ASYNC_CONSUMER_*).
 * flush_overlapped_gfx=1 flushes any open overlapped graphics command buffer (e.g. DLSS-RR/FSR)
 * before attaching the timeline wait to the consumer submission. */
void pt_async_graph_wait_stage(uint32_t consumer_mask, int flush_overlapped_gfx);

/* Cancel un-kicked armed Window-2 work (never wipes already in-flight prior-frame work). */
void pt_async_graph_cancel(void);

/* Record & submit an air+post Window-2 batch (called by xgpu_vulkan_lt2_dispatch_air_async). */
uint64_t pt_async_graph_dispatch_air(struct xgpu_vulkan_lt2_frame *frame,
	const struct pt_async_air_dispatch *air);

#endif /* XGPU_VULKAN_PT_ASYNC_GRAPH_H */
