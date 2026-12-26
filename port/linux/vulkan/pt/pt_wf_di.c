/*
PT_WF_DI.C

Direct Illumination, 3D Lamp Grid & World-Space ReGIR Orchestration:
  - AMD RDNA inline DI visibility toggle (pt_wf_amd_inline_di_vis_enabled)
  - DI write-tracking array setup (pt_wf_di_init_writes)
  - 2-cascade 3D Lamp Grid incremental builder (pt_wf_di_update_lamp_grid)
  - World-Space ReGIR 2-cascade clipmap, BSP Cluster PVS table, 4-frame online
    visibility feedback & Window-2 async next-frame staging
    (pt_wf_di_prepare_regir, pt_wf_di_finish_regir_vis)
  - Stage 1A unified DI candidate generation & specialization
    (pt_wf_di_dispatch_stage1a)
  - Per-stripe Stage 1B/1C decoupled & fused DI shading + indirect shadow
    visibility dispatch & specialization bitmasks (pt_wf_di_dispatch_stripe)
*/

#include "pt_wf_internal.h"
#include "pt_config.h"
#include "pt_registry.h"
#include "pt_cluster_pvs.h"
#include "pt_transient_pool.h"
#include "xgpu_vulkan_lt2_primary.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef WF_READ_FLAG_SER_INLINE_RAYGEN
#define WF_READ_FLAG_SER_INLINE_RAYGEN 2048
#endif

/* Wave 24B: Inline DI shadow visibility inside lt2_pt_wf_di_fused_decoupled.comp on
 * AMD RDNA Wave32 when Hardware SER DI-unified is inactive (HALO_PT_AMD_INLINE_DI_VIS=1/0). */
int pt_wf_amd_inline_di_vis_enabled(void)
{
	int override = pt_config_get()->amd_inline_di_vis;

	return override >= 0 ? override : xgpu_vulkan_prefer_wave32();
}

void pt_wf_di_init_writes(struct pt_wf_di_ctx *di)
{
	int di_wc = 0;
	int di_raygen_wc = 4;

	di->writes_di[di_wc++] = PT_WF_IMG_RES_TEMP;
	if (di->half_res_buf)
	{
		di->writes_di[di_wc++] = PT_WF_IMG_HALF_SURF_CURR;
		di->writes_di[di_wc++] = PT_WF_IMG_HALF_REPROJ;
	}
	if (di->fuse_rr_guides)
	{
		di->writes_di[di_wc++] = LT2_IMAGE_PT_RR_NORMAL;
		di->writes_di[di_wc++] = LT2_IMAGE_PT_RR_DIFFUSE;
		di->writes_di[di_wc++] = LT2_IMAGE_PT_RR_SPECULAR;
		di->writes_di[di_wc++] = LT2_IMAGE_PT_RR_DEPTH;
	}
	di->di_wc = di_wc;

	di->writes_di_raygen[0] = di->use_fused_resolve ? PT_WF_IMG_PRIM_RAD : LT2_IMAGE_FINAL;
	di->writes_di_raygen[1] = LT2_IMAGE_META;
	di->writes_di_raygen[2] = LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS);
	di->writes_di_raygen[3] = LT2_WRITES_BUFFER(PT_WF_SLOT_PIXEL_MAP);
	if (!di->split_bounce)
	{
		di->writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_RAYS);
		if (di->use_restir_gi)
			di->writes_di_raygen[di_raygen_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
		if (di->use_restir_spec)
			di->writes_di_raygen[di_raygen_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
	}
	if (lt2_pt.unified_di_on)
	{
		di->writes_di_raygen[di_raygen_wc++] = PT_WF_IMG_RES_CURR;
		if (!di->use_inline_di_vis)
		{
			di->writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_HITS);
			di->writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_RESULTS);
			di->writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_MODEL_META);
		}
	}
	if (di->use_fused_decoupled_di)
	{
		if (di->half_res_buf)
		{
			di->writes_di_raygen[di_raygen_wc++] = PT_WF_IMG_HALF_SURF_CURR;
			di->writes_di_raygen[di_raygen_wc++] = PT_WF_IMG_HALF_REPROJ;
		}
		if (di->use_half_mat)
			di->writes_di_raygen[di_raygen_wc++] = WF_IMG_HALF_MAT;
		if (di->fuse_rr_guides)
		{
			di->writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_NORMAL;
			di->writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_DIFFUSE;
			di->writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_SPECULAR;
			di->writes_di_raygen[di_raygen_wc++] = LT2_IMAGE_PT_RR_DEPTH;
		}
	}
	di->di_raygen_wc = di_raygen_wc;

	di->writes_di_vis[0] = di->use_fused_resolve ? PT_WF_IMG_PRIM_RAD : LT2_IMAGE_FINAL;
	di->writes_di_vis[1] = PT_WF_IMG_RES_CURR;
	di->writes_di_vis[2] = LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS);
	di->di_vis_wc = 3;
}

int pt_wf_di_update_lamp_grid(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_args *wf)
{
	uint64_t grid_generation = xgpu_vulkan_lt2_bake_grid_generation();
	int bsp_switch_grid = !frame->cut && lt2_pt.lamp_grid_generation != 0 && grid_generation != lt2_pt.lamp_grid_generation;
	uint32_t c0_slices, c0_slice_cells, c1_slices, c1_slice_cells;
	const float c0_cell = 2.5f;
	const float *eye = frame->pass->camera[0];
	uint32_t g0[3] = { 1u, 1u, 1u };
	uint32_t g_c0[3], g_c1[3];
	int writes_grid[1] = { LT2_WRITES_BUFFER(PT_WF_SLOT_LAMP_GRID) };
	struct pt_wf_args wf_grid = *wf;
	float dx = eye[0] - lt2_pt.lamp_grid_c0_center[0];
	float dy = eye[1] - lt2_pt.lamp_grid_c0_center[1];
	float dz = eye[2] - lt2_pt.lamp_grid_c0_center[2];
	float d2 = dx * dx + dy * dy + dz * dz;
	int need_c0_start;

	/* On a BSP switch or cold start / camera cut where neither C0 nor C1 is valid yet,
	build Cascade 0 in 1 frame (instead of starving the path tracer for 4 consecutive 17ms
	frames with no lamp grid). Incremental walking C0 rebuilds stay at 4 slices behind the
	ping-pong double-buffer. */
	if (bsp_switch_grid)
		lt2_pt.lamp_grid_fast = 1;
	else if (frame->cut && lt2_pt.lamp_grid_fast)
	{
		lt2_pt.lamp_grid_fast = 0;
		if (!lt2_pt.lamp_grid_valid)
			lt2_pt.lamp_grid_slice = 0;
		if (lt2_pt.lamp_grid_c0_building)
		{
			lt2_pt.lamp_grid_c0_building = 0;
			lt2_pt.lamp_grid_c0_slice = 0;
		}
	}
	/* Keep C0 sliced across 4 frames during live gameplay (including mid-level lamp_grid
	generation updates when a prop glow changes state) so rebuilding C0 never stalls a live
	frame or changes slice count mid-build. Use 1-frame fast fill only on BSP switches or cuts. */
	c0_slices = (lt2_pt.lamp_grid_fast || frame->cut) ? 1u : 4u;
	c0_slice_cells = (32u * 32u * 16u) / c0_slices;
	c1_slices = lt2_pt.lamp_grid_fast ? 2u : 8u;
	c1_slice_cells = (64u * 64u * 32u) / c1_slices;
	g_c0[0] = c0_slice_cells / 64u;
	g_c0[1] = g_c0[2] = 1u;
	g_c1[0] = c1_slice_cells / 64u;
	g_c1[1] = g_c1[2] = 1u;

	if (grid_generation != lt2_pt.lamp_grid_generation ||
		(!lt2_pt.lamp_grid_valid && lt2_pt.lamp_grid_slice == 0 && !lt2_pt.lamp_grid_c0_valid && !lt2_pt.lamp_grid_c0_building))
	{
		wf_grid.wf[0] = 0u;
		wf_grid.wf[1] = 0u;
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
			return 0;
		lt2_pt.lamp_grid_valid = 0;
		lt2_pt.lamp_grid_slice = 0;
		lt2_pt.lamp_grid_c0_valid = 0;
		lt2_pt.lamp_grid_c0_building = 0;
		lt2_pt.lamp_grid_c0_slice = 0;
		lt2_pt.lamp_grid_c0_slot = 0;
		lt2_pt.lamp_grid_generation = grid_generation;
	}
	need_c0_start = lt2_pt.lamp_grid_c0_building ?
		(frame->cut || d2 >= 256.0f) :
		(!lt2_pt.lamp_grid_c0_valid || frame->cut || d2 >= 25.0f);
	if (need_c0_start)
	{
		float c0_center[3], c0_min[3];

		c0_center[0] = floorf(eye[0] / c0_cell + 0.5f) * c0_cell;
		c0_center[1] = floorf(eye[1] / c0_cell + 0.5f) * c0_cell;
		c0_center[2] = floorf(eye[2] / c0_cell + 0.5f) * c0_cell;
		c0_min[0] = c0_center[0] - 16.0f * c0_cell;
		c0_min[1] = c0_center[1] - 16.0f * c0_cell;
		c0_min[2] = c0_center[2] - 8.0f * c0_cell;
		memcpy(lt2_pt.lamp_grid_c0_build_min, c0_min, sizeof(c0_min));
		memcpy(lt2_pt.lamp_grid_c0_center, c0_center, sizeof(c0_center));
		/* On camera cuts or first build, invalidate the old C0 header immediately.
		 * During continuous movement, keep the previous C0 slot live while slicing
		 * the inactive ping-pong slot so there are zero C0 blackout frames. */
		if (!lt2_pt.lamp_grid_c0_valid || frame->cut)
		{
			memcpy(wf_grid.seed, c0_min, 12);
			wf_grid.wf[0] = 3u;
			wf_grid.wf[1] = 0u;
			wf_grid.wf[2] = 0u;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
				return 0;
			lt2_pt.lamp_grid_c0_valid = 0;
			lt2_pt.lamp_grid_c0_slot = 0;
		}
		lt2_pt.lamp_grid_c0_building = 1;
		lt2_pt.lamp_grid_c0_slice = 0;
	}
	if (lt2_pt.lamp_grid_c0_building)
	{
		uint32_t build_slot = lt2_pt.lamp_grid_c0_valid ? (uint32_t)(1 - lt2_pt.lamp_grid_c0_slot) : 0u;

		memcpy(wf_grid.seed, lt2_pt.lamp_grid_c0_build_min, 12);
		wf_grid.wf[0] = 4u;
		wf_grid.wf[1] = (uint32_t)lt2_pt.lamp_grid_c0_slice * c0_slice_cells;
		wf_grid.wf[2] = build_slot;
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g_c0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
			return 0;
		lt2_pt.lamp_grid_c0_slice++;
		if (lt2_pt.lamp_grid_c0_slice >= (int)c0_slices)
		{
			wf_grid.wf[0] = 5u;
			wf_grid.wf[1] = 0u;
			wf_grid.wf[2] = build_slot;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
				return 0;
			lt2_pt.lamp_grid_c0_slot = (int)build_slot;
			lt2_pt.lamp_grid_c0_building = 0;
			lt2_pt.lamp_grid_c0_valid = 1;
		}
	}
	else if (!lt2_pt.lamp_grid_valid)
	{
		wf_grid.wf[0] = 1u;
		wf_grid.wf[1] = (uint32_t)lt2_pt.lamp_grid_slice * c1_slice_cells;
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g_c1, &wf_grid, sizeof(wf_grid), writes_grid, 1))
			return 0;
		lt2_pt.lamp_grid_slice++;
		if (lt2_pt.lamp_grid_slice >= (int)c1_slices)
		{
			wf_grid.wf[0] = 2u;
			wf_grid.wf[1] = 0u;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_lamp_grid.comp", g0, &wf_grid, sizeof(wf_grid), writes_grid, 1))
				return 0;
			lt2_pt.lamp_grid_valid = 1;
			lt2_pt.lamp_grid_fast = 0;
		}
	}
	return 1;
}

/* World-Space ReGIR 2-cascade clipmap (4,096 cells x 32 slots x 8 B + 64 B header = 1.00 MiB):
 * runs once per frame before Stage 1A (or overlapped on async compute behind the prior frame's
 * FSR 4 / DLSS-RR when camera stayed within Cascade 0's 12 wu inner margin).
 * Fed by exact BSP Cluster PVS masks (PT_BUF_REGIR_CELL_PVS, 64 KB) + 1-frame online
 * visibility feedback recorded by lt2_pt_wf_di_vis.comp (PT_BUF_REGIR_VIS_PREV/CURR, 64 KB). */
void pt_wf_di_prepare_regir(struct xgpu_vulkan_lt2_frame *frame, struct pt_wf_di_ctx *di, struct pt_wf_args *wf)
{
	di->use_regir = 0;
	di->regir_vis_recording = 0;
	di->regir_vis_curr_idx = lt2_pt.regir_vis_parity ^ 1;
	memset(di->regir_c0_grid, 0, sizeof(di->regir_c0_grid));
	memset(di->regir_c1_grid, 0, sizeof(di->regir_c1_grid));
	di->regir_bsp_mesh = frame->common->lane[LT2_LANE_STILL][2];
	di->regir_lamp_count = xgpu_vulkan_lt2_bake_lamp_count();
	lt2_pt.regir_async_pending = 0;
	if (lt2_pt.regir_on && lt2_pt.unified_di_on && di->use_lamp_bvh && !di->use_secondary &&
		di->regir_lamp_count > 64u)
	{
		const uint32_t regir_bytes = (16u + 4096u * 64u) * 4u;
		const uint32_t regir_aux_bytes = PT_PVS_REGIR_TOTAL_CELLS * PT_PVS_MASK_WORDS * 4u;
		const float c0_cell = 2.0f, c1_cell = 8.0f;
		const float *eye = frame->pass->camera[0];
		float c0_origin[3], c1_origin[3];
		uint32_t pvs_gen = pt_cluster_pvs_generation();
		int have_cell_pvs = 0, have_vis_prev = 0;
		int vis_prev_idx = lt2_pt.regir_vis_parity;
		uint32_t shift0 = 0u, shift1 = 0u;
		int use_di_vis_early = lt2_pt.unified_di_on;

		di->regir_c0_grid[0] = (int32_t)floorf(eye[0] / c0_cell);
		di->regir_c0_grid[1] = (int32_t)floorf(eye[1] / c0_cell);
		di->regir_c0_grid[2] = (int32_t)floorf(eye[2] / c0_cell);
		di->regir_c1_grid[0] = (int32_t)floorf(eye[0] / c1_cell);
		di->regir_c1_grid[1] = (int32_t)floorf(eye[1] / c1_cell);
		di->regir_c1_grid[2] = (int32_t)floorf(eye[2] / c1_cell);
		c0_origin[0] = (float)di->regir_c0_grid[0] * c0_cell - 8.0f * c0_cell;
		c0_origin[1] = (float)di->regir_c0_grid[1] * c0_cell - 8.0f * c0_cell;
		c0_origin[2] = (float)di->regir_c0_grid[2] * c0_cell - 4.0f * c0_cell;
		c1_origin[0] = (float)di->regir_c1_grid[0] * c1_cell - 8.0f * c1_cell;
		c1_origin[1] = (float)di->regir_c1_grid[1] * c1_cell - 8.0f * c1_cell;
		c1_origin[2] = (float)di->regir_c1_grid[2] * c1_cell - 4.0f * c1_cell;

		if (!lt2_pt.regir || !lt2_pt.regir_cell_pvs || !lt2_pt.regir_vis[0] || !lt2_pt.regir_vis[1])
		{
			xgpu_vulkan_buffer_async_hint(1);
			if (!lt2_pt.regir)
				lt2_pt.regir = xgpu_vulkan_lt2_buffer(regir_bytes);
			if (!lt2_pt.regir_cell_pvs)
				lt2_pt.regir_cell_pvs = xgpu_vulkan_lt2_buffer(regir_aux_bytes);
			if (!lt2_pt.regir_vis[0])
				lt2_pt.regir_vis[0] = xgpu_vulkan_lt2_buffer(regir_aux_bytes);
			if (!lt2_pt.regir_vis[1])
				lt2_pt.regir_vis[1] = xgpu_vulkan_lt2_buffer(regir_aux_bytes);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (lt2_pt.regir)
		{
			int reuse_async = 0;

			/* 1. Per-cell BSP Cluster PVS table (64 KB, rebuilt only on cell shift or BSP change). */
			if (pt_cluster_pvs_ready() && lt2_pt.regir_cell_pvs)
			{
				if (!lt2_pt.regir_pvs_valid || lt2_pt.regir_pvs_gen != pvs_gen ||
					memcmp(lt2_pt.regir_pvs_c0, di->regir_c0_grid, sizeof(di->regir_c0_grid)) != 0 ||
					memcmp(lt2_pt.regir_pvs_c1, di->regir_c1_grid, sizeof(di->regir_c1_grid)) != 0)
				{
					static uint32_t regir_pvs_scratch[PT_PVS_REGIR_TOTAL_CELLS * PT_PVS_MASK_WORDS];

					pt_cluster_pvs_build_regir_cells(c0_origin, c0_cell, c1_origin, c1_cell, regir_pvs_scratch);
					if (xgpu_vulkan_lt2_buffer_write(frame, lt2_pt.regir_cell_pvs, 0u,
						regir_pvs_scratch, regir_aux_bytes))
					{
						memcpy(lt2_pt.regir_pvs_c0, di->regir_c0_grid, sizeof(di->regir_c0_grid));
						memcpy(lt2_pt.regir_pvs_c1, di->regir_c1_grid, sizeof(di->regir_c1_grid));
						lt2_pt.regir_pvs_gen = pvs_gen;
						lt2_pt.regir_pvs_valid = 1;
					}
				}
				if (lt2_pt.regir_pvs_valid)
				{
					xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_CELL_PVS, lt2_pt.regir_cell_pvs);
					have_cell_pvs = 1;
				}
			}

			/* 2. Online visibility feedback (4-frame rolling window):
			 * Accumulate vis_mask + occ_mask over 4 frames (a full ver_cadence cycle) before
			 * swapping PREV/CURR so converged visible pixels never oscillate out of vis_mask. */
			if (use_di_vis_early && lt2_pt.regir_vis[di->regir_vis_curr_idx])
			{
				int same_scene = !frame->cut && lt2_pt.regir_vis_curr_mesh == di->regir_bsp_mesh &&
					lt2_pt.regir_vis_curr_lamps == di->regir_lamp_count && lt2_pt.regir_vis_curr_gen == di->generation;
				int grid_shifted = memcmp(lt2_pt.regir_vis_curr_c0, di->regir_c0_grid, sizeof(di->regir_c0_grid)) != 0 ||
					memcmp(lt2_pt.regir_vis_curr_c1, di->regir_c1_grid, sizeof(di->regir_c1_grid)) != 0;
				int need_clear = (lt2_pt.regir_vis_window_frames <= 0) || !same_scene || grid_shifted;

				/* On a smooth cell-grid shift, promote the accumulated CURR window to PREV
				 * before clearing the other buffer so moving across a 3 wu cell never drops vis. */
				if (need_clear && same_scene && grid_shifted && lt2_pt.regir_vis_window_frames > 0)
				{
					lt2_pt.regir_vis_parity = di->regir_vis_curr_idx;
					vis_prev_idx = lt2_pt.regir_vis_parity;
					di->regir_vis_curr_idx = vis_prev_idx ^ 1;
					lt2_pt.regir_vis_valid = 1;
					memcpy(lt2_pt.regir_vis_c0, lt2_pt.regir_vis_curr_c0, sizeof(lt2_pt.regir_vis_c0));
					memcpy(lt2_pt.regir_vis_c1, lt2_pt.regir_vis_curr_c1, sizeof(lt2_pt.regir_vis_c1));
					lt2_pt.regir_vis_mesh = lt2_pt.regir_vis_curr_mesh;
					lt2_pt.regir_vis_lamps = lt2_pt.regir_vis_curr_lamps;
					lt2_pt.regir_vis_gen = lt2_pt.regir_vis_curr_gen;
					lt2_pt.regir_vis_window_frames = 0;
				}
				else if (need_clear)
				{
					lt2_pt.regir_vis_window_frames = 0;
				}

				xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_VIS_CURR, lt2_pt.regir_vis[di->regir_vis_curr_idx]);
				if (!need_clear || lt2_core_fill(frame, PT_BUF_REGIR_VIS_CURR, 0u, regir_aux_bytes, 0u, NULL))
				{
					wf->seed[3] |= PT_FLAG_REGIR_VIS;
					di->writes_di_raygen[di->di_raygen_wc++] = LT2_WRITES_BUFFER(PT_BUF_REGIR_VIS_CURR);
					di->writes_di_vis[di->di_vis_wc++] = LT2_WRITES_BUFFER(PT_BUF_REGIR_VIS_CURR);
					di->regir_vis_recording = 1;
				}
			}
			if (lt2_pt.regir_vis_valid && !frame->cut && lt2_pt.regir_vis[vis_prev_idx] &&
				lt2_pt.regir_vis_mesh == di->regir_bsp_mesh && lt2_pt.regir_vis_lamps == di->regir_lamp_count &&
				lt2_pt.regir_vis_gen == di->generation)
			{
				int32_t dx0 = di->regir_c0_grid[0] - lt2_pt.regir_vis_c0[0];
				int32_t dy0 = di->regir_c0_grid[1] - lt2_pt.regir_vis_c0[1];
				int32_t dz0 = di->regir_c0_grid[2] - lt2_pt.regir_vis_c0[2];
				int32_t dx1 = di->regir_c1_grid[0] - lt2_pt.regir_vis_c1[0];
				int32_t dy1 = di->regir_c1_grid[1] - lt2_pt.regir_vis_c1[1];
				int32_t dz1 = di->regir_c1_grid[2] - lt2_pt.regir_vis_c1[2];

				if (dx0 > -16 && dx0 < 16 && dy0 > -16 && dy0 < 16 && dz0 > -8 && dz0 < 8 &&
					dx1 > -16 && dx1 < 16 && dy1 > -16 && dy1 < 16 && dz1 > -8 && dz1 < 8)
				{
					shift0 = ((uint32_t)(dx0 & 0xFF)) | (((uint32_t)(dy0 & 0xFF)) << 8u) |
						(((uint32_t)(dz0 & 0xFF)) << 16u);
					shift1 = ((uint32_t)(dx1 & 0xFF)) | (((uint32_t)(dy1 & 0xFF)) << 8u) |
						(((uint32_t)(dz1 & 0xFF)) << 16u);
					xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_VIS_PREV, lt2_pt.regir_vis[vis_prev_idx]);
					have_vis_prev = 1;
				}
			}

			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_READ, lt2_pt.regir);
			if (lt2_pt.regir_async_ready && !frame->cut && lt2_pt.regir_async_mesh == di->regir_bsp_mesh &&
				lt2_pt.regir_async_lamps == di->regir_lamp_count && lt2_pt.regir_async_gen == di->generation &&
				lt2_pt.regir_async_pvs_gen == pvs_gen)
			{
				float dx = eye[0] - lt2_pt.regir_async_eye[0];
				float dy = eye[1] - lt2_pt.regir_async_eye[1];
				float dz = eye[2] - lt2_pt.regir_async_eye[2];

				if (dx * dx + dy * dy + dz * dz <= 144.0f)
					reuse_async = 1;
			}
			lt2_pt.regir_async_ready = 0;
			/* Rebuild ReGIR fresh every frame when async isn't reused (never freeze the
			 * 64-slot draw table across 4 frames, which created a 15 Hz beat on near lights). */
			if (reuse_async)
				di->use_regir = 1;
			else
			{
				uint32_t regir_groups[3] = { (4096u * 64u) / 64u, 1u, 1u };
				int writes_regir[1] = { LT2_WRITES_BUFFER(LT2_BUFFER_PT_SECONDARY_READ) };
				struct pt_wf_args wf_regir = *wf;

				wf_regir.wf[0] = (have_cell_pvs ? 1u : 0u) | (have_vis_prev ? 2u : 0u);
				wf_regir.wf[1] = have_vis_prev ? shift0 : 0u;
				wf_regir.wf[2] = have_vis_prev ? shift1 : 0u;
				if (xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_regir_build.comp", regir_groups, &wf_regir,
					sizeof(wf_regir), writes_regir, 1))
				{
					di->use_regir = 1;
					lt2_pt.regir_inline_valid = 1;
					lt2_pt.regir_inline_age = 0;
					memcpy(lt2_pt.regir_inline_c0, di->regir_c0_grid, sizeof(di->regir_c0_grid));
					lt2_pt.regir_inline_mesh = di->regir_bsp_mesh;
					lt2_pt.regir_inline_lamps = di->regir_lamp_count;
					lt2_pt.regir_inline_gen = di->generation;
					lt2_pt.regir_inline_pvs_gen = pvs_gen;
				}
			}
			if (di->use_regir && pt_async_post_allowed() &&
				xgpu_vulkan_lt2_bake_lamps() && xgpu_vulkan_lt2_bake_lamp_bvh())
			{
				struct pt_wf_args next_wf = *wf;
				int next_use_curr = di->regir_vis_recording &&
					(!lt2_pt.regir_vis_valid || (lt2_pt.regir_vis_window_frames + 1) >= 4);
				int next_has_vis = next_use_curr || have_vis_prev;

				next_wf.seed[0] = wf->seed[0] + 1u;
				next_wf.wf[0] = (have_cell_pvs ? 1u : 0u) | (next_has_vis ? 2u : 0u);
				next_wf.wf[1] = (!next_use_curr && have_vis_prev) ? shift0 : 0u;
				next_wf.wf[2] = (!next_use_curr && have_vis_prev) ? shift1 : 0u;
				memcpy(lt2_pt.regir_async_own, &next_wf, sizeof(lt2_pt.regir_async_own));
				lt2_pt.regir_async_eye[0] = eye[0];
				lt2_pt.regir_async_eye[1] = eye[1];
				lt2_pt.regir_async_eye[2] = eye[2];
				lt2_pt.regir_async_mesh = di->regir_bsp_mesh;
				lt2_pt.regir_async_lamps = di->regir_lamp_count;
				lt2_pt.regir_async_gen = di->generation;
				lt2_pt.regir_async_pvs_gen = pvs_gen;
				lt2_pt.regir_async_has_pvs = have_cell_pvs;
				lt2_pt.regir_async_vis_buf = next_use_curr ? lt2_pt.regir_vis[di->regir_vis_curr_idx] :
					(have_vis_prev ? lt2_pt.regir_vis[vis_prev_idx] : NULL);
				lt2_pt.regir_async_pending = 1;
			}
		}
	}
	else
		lt2_pt.regir_async_ready = 0;
	if (di->use_regir && lt2_pt.secondary_regir_on)
		wf->seed[3] |= WF_FLAG_SECONDARY_REGIR;
}

int pt_wf_di_dispatch_stage1a(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_di_ctx *di,
	const uint32_t groups[3], uint32_t rect_w, uint32_t rect_h, uint32_t hits_cap, struct pt_wf_args *wf)
{
	/* Pass WF_BUF_HITS DI-visibility ray capacity in w (bit 31 clear) when not probing. */
	wf->wf[3] = lt2_pt.probe_xy ? lt2_pt.probe_xy : hits_cap;
	if (lt2_pt.probe_xy && !lt2_core_fill(frame, PT_WF_SLOT_COUNTS, PT_WF_COUNT_BYTES, PT_WF_PROBE_BYTES, 0, NULL))
		return 0;
	if (lt2_pt.stats_on && !lt2_pt.probe_xy && !lt2_core_fill(frame, PT_WF_SLOT_COUNTS, PT_WF_STATS_OFFSET, PT_WF_STATS_BYTES, 0, NULL))
		return 0;

	/* Select one producer/consumer pair. Specialize lt2_pt_wf_di_unified.comp on
	 * (rr_guides | (use_vis_mask << 1) | (use_regir << 2) | (has_sun << 3) | (is_rr_prebuilt << 4))
	 * so AMD/non-RR drops dead DLSS-RR VGPRs, VisBuf-prebuilt DLSS-RR drops 20 B/px guide writes +
	 * 8 B/px albedo/emission reads while keeping IS_RR compile-time true, ReGIR compiles out the
	 * 8x8 tile visibility barrier, and indoor scenes compile out outdoor_sun_dom completely. */
	{
		char di_key[64];
		int primary_rr_guides = 0;
		uint32_t di_spec;
		uint32_t di_groups[3] = {
			di->use_checker_di ? (((rect_w + 1u) / 2u + 7u) / 8u) : groups[0],
			di->use_quad_di ? (((rect_h + 1u) / 2u + 7u) / 8u) : groups[1], 1u
		};
		const char *di_kernel;
		int writes_di_prebuilt[3];
		const int *di_writes;
		int di_wc;

		if (!di->use_fused_decoupled_di && di->fuse_rr_guides && frame->scale == 1 &&
			!xgpu_vulkan_lt2_rain_active())
		{
			/* Wave 63A: lt2_pbr_blood.comp patches DLSS-RR guides on blood-covered pixels,
			 * so direct primary RR guides stay active during combat (no screen-wide fallback). */
			primary_rr_guides = xgpu_vulkan_lt2_primary_rr_guides_ready(
				frame->full_width, frame->full_height, frame->rectangle, xgpu_vulkan_frame_number());
		}

		di_spec = ((di->fuse_rr_guides && !primary_rr_guides) ? 1u : 0u) |
			((!di->use_regir && di->use_lamp_bvh && di->regir_lamp_count > 512u) ? 2u : 0u) |
			(di->use_regir ? 4u : 0u) |
			(di->has_sun_early ? 8u : 0u) |
			(primary_rr_guides ? 16u : 0u) |
			(di->use_guide_prev ? 32u : 0u);
		if (primary_rr_guides)
		{
			snprintf(di_key, sizeof(di_key), "lt2_pt_wf_di_unified.comp@%x", di_spec);
			di_kernel = di_key;
			di_wc = 0;
			writes_di_prebuilt[di_wc++] = PT_WF_IMG_RES_TEMP;
			if (di->half_res_buf)
			{
				writes_di_prebuilt[di_wc++] = PT_WF_IMG_HALF_SURF_CURR;
				writes_di_prebuilt[di_wc++] = PT_WF_IMG_HALF_REPROJ;
			}
			di_writes = writes_di_prebuilt;
		}
		else if (di->use_guide_prev)
		{
			snprintf(di_key, sizeof(di_key), "lt2_pt_wf_di_unified.comp@%x", di_spec);
			di_kernel = di_key;
			di_writes = di->writes_di;
			di_wc = di->di_wc;
		}
		else
		{
			di_kernel = pt_kernel_key(PT_K_WF_DI_UNIFIED, di_spec, di_key, sizeof(di_key));
			di_writes = di->writes_di;
			di_wc = di->di_wc;
		}

		if (!di->use_fused_decoupled_di)
		{
			pt_transient_pool_acquire(frame, PT_TRANSIENT_DI_RES_TEMP);
			if (!xgpu_vulkan_lt2_dispatch(frame, di_kernel,
				di_groups, wf, sizeof(*wf), di_writes, di_wc))
				return 0;
		}
	}
	{
		uint32_t curr_vis_off = (272u + (wf->seed[0] & 1u) * 2u) * 4u;
		uint32_t prev_vis_off = (272u + ((wf->seed[0] ^ 1u) & 1u) * 2u) * 4u;

		if (!lt2_core_fill(frame, PT_WF_SLOT_COUNTS, curr_vis_off, 8u, 0, NULL))
			return 0;
		if (!di->frame_history && !lt2_core_fill(frame, PT_WF_SLOT_COUNTS, prev_vis_off, 8u, 1u, NULL))
			return 0;
	}
	return 1;
}

int pt_wf_di_dispatch_stripe(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_di_ctx *di,
	const uint32_t raygen_groups[3], const struct pt_wf_args *wf)
{
	char di_shade_key[64];
	const char *di_shade_kernel;
	int has_sun = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
		!lt2_pt.sun_absent_this_frame;
	int has_changing_vis = xgpu_vulkan_lt2_lights_changing_visible_count(
		frame->pass ? (const float (*)[4])frame->pass->camera : NULL) > 0;
	/* Wave 75: Always use zero-rayQueryEXT decoupled DI shading + compacted indirect
	 * lt2_pt_wf_di_vis.comp (which already handles both lamp and sun shadow rays),
	 * eliminating monolithic BVH/IR3 register spills on sunlit outdoor/transition frames. */
	int use_di_vis = lt2_pt.unified_di_on;

	/* Clear words[276..281] (24 bytes): di_vis indirect command + job/ray counts +
	 * word[281] unified SER launch width = max(total_rays, total_vis_jobs). */
	if (use_di_vis && !di->use_inline_di_vis && !lt2_core_fill(frame, PT_WF_SLOT_COUNTS, 276u * 4u, 24u, 0, NULL))
		return 0;
	if (di->use_fused_decoupled_di)
	{
		uint32_t half_res_spec = (di->use_quad_di || di->half_res_buf || di->use_half_mat) ? 256u : 0u;
		uint32_t fused_dec_spec = (di->fuse_rr_guides ? 1u : 0u) |
			(di->use_fused_resolve ? 2u : 0u) |
			(di->use_inline_di_vis ? 4u : 0u) |
			(di->rr ? 8u : 0u) |
			(has_changing_vis ? 16u : 0u) |
			(di->use_regir ? 32u : 0u) |
			(has_sun ? 64u : 0u);

		if (!di->use_guide_prev || half_res_spec)
		{
			snprintf(di_shade_key, sizeof(di_shade_key), "lt2_pt_wf_di_fused_decoupled.comp@%x",
				fused_dec_spec | (!di->use_guide_prev ? 128u : 0u) | half_res_spec);
			di_shade_kernel = di_shade_key;
		}
		else
		{
			di_shade_kernel = pt_kernel_key(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_spec,
				di_shade_key, sizeof(di_shade_key));
		}
	}
	else
	{
		if (use_di_vis)
		{
			uint32_t shade_spec = (has_sun ? 1u : 0u) |
				(di->use_fused_resolve ? 2u : 0u) |
				(di->use_ray_sort ? 4u : 0u) |
				(di->rr ? 8u : 0u) |
				(has_changing_vis ? 16u : 0u) |
				(((wf->read[3] & WF_READ_FLAG_SER_INLINE_RAYGEN) != 0) ? 32u : 0u);

			di_shade_kernel = pt_kernel_key(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, shade_spec,
				di_shade_key, sizeof(di_shade_key));
		}
		else
			di_shade_kernel = "lt2_pt_wf_di_shade_unified.comp";
	}
	if (!xgpu_vulkan_lt2_dispatch(frame, di_shade_kernel,
		raygen_groups, wf, sizeof(*wf), di->writes_di_raygen, di->di_raygen_wc))
		return 0;
	if (use_di_vis && !di->use_ser_di_unified && !di->use_inline_di_vis)
	{
		char di_vis_key[64];
		uint32_t di_vis_spec = (has_sun ? 1u : 0u) |
			(has_changing_vis ? 2u : 0u) |
			(di->use_fused_resolve ? 4u : 0u);
		const char *di_vis_kernel = pt_kernel_key(PT_K_WF_DI_VIS, di_vis_spec,
			di_vis_key, sizeof(di_vis_key));

		if (!xgpu_vulkan_lt2_dispatch_indirect(frame, di_vis_kernel,
			PT_WF_SLOT_COUNTS, 276u * 4u, wf, sizeof(*wf), di->writes_di_vis, di->di_vis_wc))
			return 0;
	}
	return 1;
}

void pt_wf_di_finish_regir_vis(const struct pt_wf_di_ctx *di)
{
	if (!di->regir_vis_recording)
		return;
	memcpy(lt2_pt.regir_vis_curr_c0, di->regir_c0_grid, sizeof(di->regir_c0_grid));
	memcpy(lt2_pt.regir_vis_curr_c1, di->regir_c1_grid, sizeof(di->regir_c1_grid));
	lt2_pt.regir_vis_curr_mesh = di->regir_bsp_mesh;
	lt2_pt.regir_vis_curr_lamps = di->regir_lamp_count;
	lt2_pt.regir_vis_curr_gen = di->generation;
	lt2_pt.regir_vis_window_frames++;
	if (!lt2_pt.regir_vis_valid || lt2_pt.regir_vis_window_frames >= 4)
	{
		lt2_pt.regir_vis_parity = di->regir_vis_curr_idx;
		lt2_pt.regir_vis_valid = 1;
		memcpy(lt2_pt.regir_vis_c0, di->regir_c0_grid, sizeof(di->regir_c0_grid));
		memcpy(lt2_pt.regir_vis_c1, di->regir_c1_grid, sizeof(di->regir_c1_grid));
		lt2_pt.regir_vis_mesh = di->regir_bsp_mesh;
		lt2_pt.regir_vis_lamps = di->regir_lamp_count;
		lt2_pt.regir_vis_gen = di->generation;
		lt2_pt.regir_vis_window_frames = 0;
	}
}
