/*
PT_ASYNC_GRAPH.C

Declarative Window-2 (XGPU_VULKAN_ASYNC_STAGE_POST) async compute graph planner
and resource-concurrency validator for Wavefront PT / DLSS-RR / FSR overlap.
*/

#include "pt_async_graph.h"
#include "host.h"

#include <stdlib.h>
#include <string.h>

struct pt_async_graph pt_async_graph = {
	.k_mark = -1,
	.k_carry = -1,
	.k_air = -1,
	.k_sun_vis = -1,
	.k_weather = -1,
	.k_blasts = -1,
	.set_ref = { .persistent_index = -1, .kept_index = -1, .pool_index = -1 },
	.blasts_set_ref = { .persistent_index = -1, .kept_index = -1, .pool_index = -1 },
};

int pt_async_graph_post_allowed(void)
{
	static int env_checked;
	static int env_ok;

	if (!xgpu_vulkan_async_images_available())
		return 0;
	if (!env_checked)
	{
		const char *pt_env = getenv("HALO_PT_ASYNC");

		env_ok = !pt_env || atoi(pt_env) != 0;
		env_checked = 1;
	}
	return env_ok;
}

int pt_async_graph_air_allowed(void)
{
	static int env_checked;
	static int env_ok;

	if (!pt_async_graph_post_allowed())
		return 0;
	if (!env_checked)
	{
		const char *air_env = getenv("HALO_LT2_AIR_ASYNC");

		env_ok = !air_env || atoi(air_env) != 0;
		env_checked = 1;
	}
	return env_ok;
}

int pt_async_post_allowed(void)
{
	return pt_async_graph_post_allowed();
}

int pt_async_graph_image_slot_concurrent(int slot)
{
	switch (slot)
	{
	case LT2_IMAGE_INPUTS:
	case LT2_IMAGE_PREVIOUS_INPUTS:
	case LT2_IMAGE_SKY:
	case LT2_IMAGE_LIGHTS:
	case LT2_IMAGE_OWN_LIGHTS + 0: /* lt2d.grid */
	case LT2_IMAGE_OWN_LIGHTS + 1: /* LT2_AIR_IMAGE */
	case LT2_IMAGE_OWN_LIGHTS + 3: /* LT2_AIR_SUN_NOW */
	case LT2_IMAGE_OWN_LIGHTS + 4: /* LT2_AIR_SUN_BEFORE */
	case LT2_IMAGE_OWN_LIGHTS + 5: /* LT2_AIR_HIST_NOW */
	case LT2_IMAGE_OWN_LIGHTS + 6: /* LT2_AIR_HIST_BEFORE */
	case LT2_IMAGE_FULL_INPUTS:
	case LT2_IMAGE_WEATHER_ROOF:
	case LT2_IMAGE_OWN_VOLUME + 4: /* weather_half / blasts_half */
	case LT2_IMAGE_BLUE_NOISE:
	case LT2_IMAGE_SKY_MIP:
	case LT2_IMAGE_SKY_CLOUD_NOISE:
		return 1;
	default:
		return 0;
	}
}

int pt_async_graph_buffer_slot_concurrent(int slot)
{
	switch (slot)
	{
	case LT2_BUFFER_FRAME:            /* blasts_buffer */
	case LT2_BUFFER_PT_SECONDARY_READ: /* regir */
	case LT2_BUFFER_OWN_STILL + 0:    /* sharc */
	case LT2_BUFFER_OWN_STILL + 1:    /* bake_lamps */
	case LT2_BUFFER_OWN_LIGHTS + 0:   /* air_buffer */
	case LT2_BUFFER_OWN_LIGHTS + 2:   /* lists */
	case LT2_BUFFER_OWN_DIRECT + 0:   /* wf_counts */
	case LT2_BUFFER_OWN_MOVERS + 0:   /* bake_lamp_bvh / lamp_grid */
	case LT2_BUFFER_OWN_EFFECTS + 0:  /* effects spheres */
	case LT2_BUFFER_OWN_EFFECTS + 1:  /* effects data */
	case LT2_BUFFER_OWN_EFFECTS + 3:  /* sun_buffer */
	case PT_BUF_REGIR_CELL_PVS:
	case PT_BUF_REGIR_VIS_PREV:
	case LT2_BUFFER_PBR_MATERIALS:
	case LT2_BUFFER_HOT_LAMPS:
		return 1;
	default:
		return 0;
	}
}

int pt_async_graph_assert_resources(const struct xgpu_vulkan_lt2_frame *frame)
{
	const struct lt2_internal *internal = frame ? frame->internal : NULL;
	int k, ok = 1;

	if (!internal)
		return 0;
	for (k = 0; k < LT2_IMAGES; k++)
	{
		if (internal->images[k] && !pt_async_graph_image_slot_concurrent(k))
		{
			if (!(pt_async_graph.warned_image_slots[k / 32] & (1u << (k % 32))))
			{
				pt_async_graph.warned_image_slots[k / 32] |= 1u << (k % 32);
				host_logf(HOST_LOG_ERROR,
					"vulkan: pt_async_graph: non-CONCURRENT image slot %d bound to Window-2 async batch", k);
			}
			ok = 0;
		}
	}
	for (k = 0; k < LT2_BUFFERS; k++)
	{
		if (internal->buffers[k] && !pt_async_graph_buffer_slot_concurrent(k))
		{
			if (!(pt_async_graph.warned_buffer_slots[k / 32] & (1u << (k % 32))))
			{
				pt_async_graph.warned_buffer_slots[k / 32] |= 1u << (k % 32);
				host_logf(HOST_LOG_ERROR,
					"vulkan: pt_async_graph: non-CONCURRENT buffer slot %d bound to Window-2 async batch", k);
			}
			ok = 0;
		}
	}
	return ok;
}

static void pt_async_graph_reset_active(struct pt_async_graph *g, struct xgpu_vulkan_lt2_frame *frame)
{
	g->active_frame = frame;
	g->active_want_jobs = 0u;
	g->recorded_jobs = 0u;
	g->air_buf_handle = VK_NULL_HANDLE;
	g->k_mark = -1;
	g->k_carry = -1;
	g->k_air = -1;
	g->k_sun_vis = -1;
	g->k_weather = -1;
	g->k_blasts = -1;
	memset(g->mark_groups, 0, sizeof(g->mark_groups));
	g->mark_own_bytes = 0;
	g->air_own_bytes = 0;
	memset(&g->active_prec, 0, sizeof(g->active_prec));
	g->set_ref.persistent_index = -1;
	g->set_ref.kept_index = -1;
	g->set_ref.pool_index = -1;
	g->set_ref.pinned_count = 0;
	g->blasts_set_ref.persistent_index = -1;
	g->blasts_set_ref.kept_index = -1;
	g->blasts_set_ref.pool_index = -1;
	g->blasts_set_ref.pinned_count = 0;
}

static uint32_t pt_async_graph_record_pt_post(VkCommandBuffer acmd, VkDescriptorSet sets[2], uint32_t dynamic)
{
	uint32_t jobs = 0u;

	if (lt2_pt.sharc_async_pending)
	{
		int k_sharc = lt2_core_kernel_index("lt2_pt_sharc_resolve.comp", 1);

		if (k_sharc >= 0)
		{
			lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[k_sharc].pipeline);
			lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
			lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
				(uint32_t)sizeof(lt2_pt.sharc_async_params), lt2_pt.sharc_async_params);
			lt2_state.vkCmdDispatch(acmd, 262144u / 64u, 1u, 1u);
			jobs |= PT_ASYNC_JOB_SHARC_RESOLVE;
		}
		lt2_pt.sharc_async_pending = 0;
	}
	if (lt2_pt.regir_async_pending)
	{
		int k_regir = lt2_core_kernel_index("lt2_pt_regir_build.comp", 1);

		if (k_regir >= 0)
		{
			lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[k_regir].pipeline);
			lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
			lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
				(uint32_t)sizeof(lt2_pt.regir_async_own), lt2_pt.regir_async_own);
			lt2_state.vkCmdDispatch(acmd, (4096u * 64u) / 64u, 1u, 1u);
			lt2_pt.regir_async_in_flight = 1;
			jobs |= PT_ASYNC_JOB_REGIR_BUILD;
		}
		lt2_pt.regir_async_pending = 0;
	}
	return jobs;
}

static void pt_async_graph_record(VkCommandBuffer acmd, void *ctx)
{
	struct pt_async_graph *g = (struct pt_async_graph *)ctx;
	struct xgpu_vulkan_lt2_frame *frame = g->active_frame;
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	VkDescriptorSet sets[2];
	VkMemoryBarrier barrier;
	uint32_t dynamic;
	int any_follow;

	g->recorded_jobs = 0u;
	if (!frame || !internal || !lt2_core_ensure_uniforms(frame))
		return;
	sets[0] = lt2_core_set_ex(frame, &g->set_ref);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		lt2_core_async_set_release(&g->set_ref, xgpu_vulkan_serial());
		return;
	}
	dynamic = (uint32_t)internal->uniforms.offset;
	any_follow = lt2_pt.regir_async_pending || lt2_pt.sharc_async_pending ||
		(g->active_prec.has_sun_vis && g->k_sun_vis >= 0) ||
		(g->active_prec.has_weather && g->k_weather >= 0) ||
		(g->active_prec.has_blasts && g->k_blasts >= 0);

	if ((g->active_want_jobs & PT_ASYNC_JOB_AIR) != 0u)
	{
		/* Disjoint fills for 12-word header {0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0} (zero WAW overlap). */
		lt2_state.vkCmdFillBuffer(acmd, g->air_buf_handle, 0, 4, 0);
		lt2_state.vkCmdFillBuffer(acmd, g->air_buf_handle, 4, 8, 1);
		lt2_state.vkCmdFillBuffer(acmd, g->air_buf_handle, 12, 16, 0);
		lt2_state.vkCmdFillBuffer(acmd, g->air_buf_handle, 28, 8, 1);
		lt2_state.vkCmdFillBuffer(acmd, g->air_buf_handle, 36, 12, 0);
		/* TRANSFER_WRITE -> COMPUTE_SHADER read/write */
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		lt2_state.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
		/* Dispatch 1: lt2_lights_air_mark.comp */
		lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[g->k_mark].pipeline);
		lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		if (g->mark_own_bytes)
			lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
				(uint32_t)g->mark_own_bytes, g->mark_own);
		lt2_state.vkCmdDispatch(acmd,
			g->mark_groups[0] ? g->mark_groups[0] : 1u,
			g->mark_groups[1] ? g->mark_groups[1] : 1u,
			g->mark_groups[2] ? g->mark_groups[2] : 1u);
		/* COMPUTE_SHADER write -> COMPUTE_SHADER + DRAW_INDIRECT read/write */
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
			VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
		lt2_state.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
		/* Optional Dispatch 2a: zero-rayQueryEXT lt2_lights_air_carry.comp (indirect offset 0) */
		if (g->k_carry >= 0)
		{
			lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[g->k_carry].pipeline);
			lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
			if (g->air_own_bytes)
				lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
					(uint32_t)g->air_own_bytes, g->air_own);
			lt2_state.vkCmdDispatchIndirect(acmd, g->air_buf_handle, 0);
			lt2_state.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
				0, 1, &barrier, 0, NULL, 0, NULL);
		}
		/* Dispatch 2b: specialized lt2_lights_air.comp (indirect offset 24 when split, else 0) */
		lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[g->k_air].pipeline);
		lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		if (g->air_own_bytes)
			lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
				(uint32_t)g->air_own_bytes, g->air_own);
		lt2_state.vkCmdDispatchIndirect(acmd, g->air_buf_handle, g->k_carry >= 0 ? 24u : 0u);
		g->recorded_jobs |= PT_ASYNC_JOB_AIR;
		/* Memory barrier after lt2_lights_air.comp:
		 * - RAW: lt2_weather_precip.comp reads LT2_AIR_IMAGE written by lt2_lights_air.comp
		 * - WAR: sharc_resolve & regir_build write pt.sharc & pt.regir read by lt2_lights_air.comp */
		if (any_follow)
		{
			barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			lt2_state.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				0, 1, &barrier, 0, NULL, 0, NULL);
		}
	}

	/* Independent post-RR precursors + sharc_resolve + next-frame regir_build:
	 * all write strictly disjoint CONCURRENT outputs and overlap freely on vk.async_queue. */
	if (g->active_prec.has_sun_vis && g->k_sun_vis >= 0)
	{
		lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[g->k_sun_vis].pipeline);
		lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
			(uint32_t)sizeof(g->active_prec.sun_vis_own), g->active_prec.sun_vis_own);
		lt2_state.vkCmdDispatch(acmd, 1u, 1u, 1u);
		g->recorded_jobs |= PT_ASYNC_JOB_SUN_VIS;
	}
	if (g->active_prec.has_weather && g->k_weather >= 0)
	{
		lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[g->k_weather].pipeline);
		lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
			(uint32_t)sizeof(g->active_prec.weather_own), &g->active_prec.weather_own);
		lt2_state.vkCmdDispatch(acmd,
			g->active_prec.weather_groups[0] ? g->active_prec.weather_groups[0] : 1u,
			g->active_prec.weather_groups[1] ? g->active_prec.weather_groups[1] : 1u,
			1u);
		g->recorded_jobs |= PT_ASYNC_JOB_WEATHER_PRECIP;
	}
	if (g->active_prec.has_blasts && g->k_blasts >= 0)
	{
		VkDescriptorSet blasts_sets[2] = { sets[0], sets[1] };

		if (g->active_prec.has_weather && g->active_prec.blasts_half)
		{
			struct xgpu_vulkan_image *saved_half = internal->images[LT2_IMAGE_OWN_VOLUME + 4];

			internal->images[LT2_IMAGE_OWN_VOLUME + 4] = g->active_prec.blasts_half;
			internal->key_dirty = 1;
			blasts_sets[0] = lt2_core_set_ex(frame, &g->blasts_set_ref);
			internal->images[LT2_IMAGE_OWN_VOLUME + 4] = saved_half;
			internal->key_dirty = 1;
		}
		if (blasts_sets[0])
		{
			lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[g->k_blasts].pipeline);
			lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, blasts_sets, 1, &dynamic);
			lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
				(uint32_t)sizeof(g->active_prec.blasts_own), &g->active_prec.blasts_own);
			lt2_state.vkCmdDispatch(acmd,
				g->active_prec.blasts_groups[0] ? g->active_prec.blasts_groups[0] : 1u,
				g->active_prec.blasts_groups[1] ? g->active_prec.blasts_groups[1] : 1u,
				1u);
			g->recorded_jobs |= PT_ASYNC_JOB_VOL_BLASTS;
		}
	}

	/* Batch steady-state sharc_resolve + next-frame regir_build into the same async command buffer. */
	g->recorded_jobs |= pt_async_graph_record_pt_post(acmd, sets, dynamic);
	if (frame->effects)
		xgpu_vulkan_lt2_effects_used(frame->effects);
}

static void pt_async_graph_finish(uint64_t async_serial, void *ctx)
{
	struct pt_async_graph *g = (struct pt_async_graph *)ctx;

	if (async_serial && g->recorded_jobs != 0u)
	{
		lt2_core_async_set_mark_buffers(&g->set_ref, async_serial);
		lt2_core_async_set_mark_buffers(&g->blasts_set_ref, async_serial);
		g->in_flight_jobs = g->recorded_jobs;
		g->in_flight_serial = async_serial;
		xgpu_vulkan_lt2_visibility_post_async_finish(async_serial,
			(g->recorded_jobs & PT_ASYNC_JOB_SUN_VIS) != 0u,
			(g->recorded_jobs & PT_ASYNC_JOB_WEATHER_PRECIP) != 0u,
			(g->recorded_jobs & PT_ASYNC_JOB_VOL_BLASTS) != 0u);
		return;
	}
	lt2_core_async_set_release(&g->set_ref, xgpu_vulkan_serial());
	lt2_core_async_set_release(&g->blasts_set_ref, xgpu_vulkan_serial());
	g->in_flight_jobs = 0u;
	g->in_flight_serial = 0u;
	lt2_pt.regir_async_in_flight = 0;
	if ((g->recorded_jobs & PT_ASYNC_JOB_SHARC_RESOLVE) != 0u || lt2_pt.sharc_async_pending)
	{
		lt2_pt.sharc_async_pending = 0;
		lt2_pt.sharc_valid = 0;
	}
	xgpu_vulkan_lt2_visibility_post_async_finish(0, 0, 0, 0);
}

static void pt_async_graph_acquire(uint64_t async_serial, void *ctx)
{
	struct pt_async_graph *g = (struct pt_async_graph *)ctx;

	(void)async_serial;
	lt2_core_async_set_release(&g->set_ref, xgpu_vulkan_serial());
	lt2_core_async_set_release(&g->blasts_set_ref, xgpu_vulkan_serial());
	g->in_flight_jobs = 0u;
	g->in_flight_serial = 0u;
	if (lt2_pt.regir_async_in_flight)
	{
		lt2_pt.regir_async_ready = 1;
		lt2_pt.regir_async_in_flight = 0;
	}
}

static int pt_async_graph_prep_precursors(struct pt_async_graph *g,
	struct xgpu_vulkan_lt2_frame *frame, const struct lt2_post_precursors *prec)
{
	struct lt2_internal *internal = frame ? frame->internal : NULL;

	if (!pt_async_graph_assert_resources(frame))
		return 0;

	g->active_prec = *prec;
	g->k_sun_vis = prec->has_sun_vis ? lt2_core_kernel_index("lt2_pt_sun_vis.comp", 1) : -1;
	g->k_weather = prec->has_weather ? lt2_core_kernel_index("lt2_weather_precip.comp", 1) : -1;
	g->k_blasts = prec->has_blasts ? lt2_core_kernel_index("lt2_volumetric_blasts.comp", 1) : -1;
	if (g->k_sun_vis < 0)
		g->active_prec.has_sun_vis = 0;
	if (g->k_weather < 0)
		g->active_prec.has_weather = 0;
	if (g->k_blasts < 0)
		g->active_prec.has_blasts = 0;

	/* Synchronize every CONCURRENT image bound for Window 2 (ping-pong air[0/1], air history,
	 * FULL_INPUTS after motion_resolve, WEATHER_ROOF, live SKY_MIP / SKY, SKY_CLOUD_NOISE,
	 * live BLUE_NOISE, weather_half, and blasts_half) in VK_IMAGE_LAYOUT_GENERAL on the
	 * graphics queue before the stage kick flushes g_serial for vk.async_queue. */
	(void)lt2_core_section(frame, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	if (internal && g->active_prec.has_weather && g->active_prec.has_blasts &&
		g->active_prec.blasts_half)
	{
		struct xgpu_vulkan_image *saved_half = internal->images[LT2_IMAGE_OWN_VOLUME + 4];

		internal->images[LT2_IMAGE_OWN_VOLUME + 4] = g->active_prec.blasts_half;
		(void)lt2_core_section(frame, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
		internal->images[LT2_IMAGE_OWN_VOLUME + 4] = saved_half;
	}
	xgpu_vulkan_lt2_section_end();
	return 1;
}

uint64_t pt_async_graph_dispatch_air(struct xgpu_vulkan_lt2_frame *frame,
	const struct pt_async_air_dispatch *air)
{
	struct pt_async_graph *g = &pt_async_graph;
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	struct xgpu_vulkan_buffer *air_buf;
	VkBuffer air_buf_handle;
	int k_mark, k_carry = -1, k_air;
	uint64_t async_serial;

	if (!air || !xgpu_vulkan_async_images_available() || !internal || !lt2_core_make() ||
		air->mark_own_bytes > LT2_OWN_BYTES || air->air_own_bytes > LT2_OWN_BYTES ||
		air->buffer_slot < 0 || air->buffer_slot >= LT2_BUFFERS)
		return 0;
	air_buf = internal->buffers[air->buffer_slot];
	if (!air_buf || !(air_buf_handle = xgpu_vulkan_buffer_handle(air_buf)))
		return 0;
	k_mark = lt2_core_kernel_index(air->mark_kernel, 1);
	if (air->carry_kernel && air->carry_kernel[0])
		k_carry = lt2_core_kernel_index(air->carry_kernel, 1);
	k_air = lt2_core_kernel_index(air->air_kernel, 1);
	if (k_mark < 0 || k_air < 0 || (air->carry_kernel && air->carry_kernel[0] && k_carry < 0))
		return 0;

	pt_async_graph_reset_active(g, frame);
	g->active_want_jobs = PT_ASYNC_JOB_AIR;
	g->air_buf_handle = air_buf_handle;
	g->k_mark = k_mark;
	g->k_carry = k_carry;
	g->k_air = k_air;
	memcpy(g->mark_groups, air->mark_groups, sizeof(g->mark_groups));
	if (air->mark_own && air->mark_own_bytes)
	{
		memcpy(g->mark_own, air->mark_own, air->mark_own_bytes);
		g->mark_own_bytes = air->mark_own_bytes;
	}
	if (air->air_own && air->air_own_bytes)
	{
		memcpy(g->air_own, air->air_own, air->air_own_bytes);
		g->air_own_bytes = air->air_own_bytes;
	}
	if (!pt_async_graph_prep_precursors(g, frame, &g->kept_prec))
		return 0;

	if (!xgpu_vulkan_async_stage_arm(XGPU_VULKAN_ASYNC_STAGE_POST) ||
		!xgpu_vulkan_async_stage_add_job(XGPU_VULKAN_ASYNC_STAGE_POST,
			"lights_air+post_precursors+sharc+regir",
			pt_async_graph_record, NULL, pt_async_graph_finish,
			pt_async_graph_acquire, g))
	{
		xgpu_vulkan_async_stage_cancel(XGPU_VULKAN_ASYNC_STAGE_POST);
		return 0;
	}
	async_serial = xgpu_vulkan_async_stage_kick(XGPU_VULKAN_ASYNC_STAGE_POST,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
	return g->recorded_jobs != 0u ? async_serial : 0;
}

static uint64_t pt_async_graph_dispatch_post_no_air(struct xgpu_vulkan_lt2_frame *frame)
{
	struct pt_async_graph *g = &pt_async_graph;
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	uint64_t async_serial;

	if (!pt_async_graph_post_allowed() || !internal || !lt2_core_make())
		return 0;

	pt_async_graph_reset_active(g, frame);
	if (!pt_async_graph_prep_precursors(g, frame, &g->kept_prec))
		return 0;

	if (!lt2_pt.sharc_async_pending && !lt2_pt.regir_async_pending &&
		!g->active_prec.has_sun_vis && !g->active_prec.has_weather &&
		!g->active_prec.has_blasts)
		return 0;

	if (!xgpu_vulkan_async_stage_arm(XGPU_VULKAN_ASYNC_STAGE_POST) ||
		!xgpu_vulkan_async_stage_add_job(XGPU_VULKAN_ASYNC_STAGE_POST,
			"post_precursors+sharc+regir",
			pt_async_graph_record, NULL, pt_async_graph_finish,
			pt_async_graph_acquire, g))
	{
		xgpu_vulkan_async_stage_cancel(XGPU_VULKAN_ASYNC_STAGE_POST);
		return 0;
	}
	async_serial = xgpu_vulkan_async_stage_kick(XGPU_VULKAN_ASYNC_STAGE_POST,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
	return g->recorded_jobs != 0u ? async_serial : 0;
}

static void pt_async_graph_sharc_inline_fallback(struct xgpu_vulkan_lt2_frame *frame)
{
	lt2_pt.regir_async_pending = 0;
	if (frame && lt2_pt.sharc_async_pending && lt2_pt.sharc)
	{
		uint32_t sharc_groups[3] = { 262144u / 64u, 1u, 1u };
		int writes_sharc[1] = { LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL + 0) };

		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, lt2_pt.sharc);
		(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups,
			lt2_pt.sharc_async_params, sizeof(lt2_pt.sharc_async_params), writes_sharc, 1);
		lt2_pt.sharc_async_pending = 0;
	}
}

uint32_t pt_async_graph_arm(struct xgpu_vulkan_lt2_frame *frame,
	const struct xgpu_world_ao_pass *pass, int want_air_async, int upscaler_active)
{
	struct pt_async_graph *g = &pt_async_graph;
	struct lt2_internal *src_internal = frame ? frame->internal : NULL;
	int post_allowed = pt_async_graph_post_allowed();
	int air_allowed = want_air_async && pt_async_graph_air_allowed();
	int want_precursors = upscaler_active && post_allowed;
	int want_pt_post = post_allowed && (lt2_pt.sharc_async_pending || lt2_pt.regir_async_pending);
	int want_post_async = air_allowed || want_precursors || want_pt_post;
	struct lt2_post_precursors prec;
	int air_queued = 0;
	uint32_t armed = 0u;

	g->armed_jobs = 0u;
	memset(&g->kept_prec, 0, sizeof(g->kept_prec));
	if (!frame || !src_internal || !frame->common || !want_post_async)
	{
		pt_async_graph_sharc_inline_fallback(frame);
		return 0u;
	}

	memset(&prec, 0, sizeof(prec));
	memset(&g->kept_internal, 0, sizeof(g->kept_internal));
	if (air_allowed)
	{
		g->kept_internal.images[LT2_IMAGE_INPUTS] = src_internal->images[LT2_IMAGE_INPUTS];
		g->kept_internal.images[LT2_IMAGE_PREVIOUS_INPUTS] = src_internal->images[LT2_IMAGE_PREVIOUS_INPUTS];
		g->kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 0] = src_internal->buffers[LT2_BUFFER_OWN_EFFECTS + 0];
		g->kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 1] = src_internal->buffers[LT2_BUFFER_OWN_EFFECTS + 1];
		g->kept_internal.buffers[LT2_BUFFER_PBR_MATERIALS] = src_internal->buffers[LT2_BUFFER_PBR_MATERIALS];
	}
	if (air_allowed || want_precursors)
	{
		g->kept_internal.images[LT2_IMAGE_LIGHTS] = src_internal->images[LT2_IMAGE_LIGHTS];
		g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS] = src_internal->images[LT2_IMAGE_OWN_LIGHTS];
		g->kept_internal.buffers[LT2_BUFFER_OWN_LIGHTS + 2] = src_internal->buffers[LT2_BUFFER_OWN_LIGHTS + 2];
	}
	if ((lt2_pt.sharc_async_pending || (air_allowed && lt2_pt.sharc_on && lt2_pt.sharc_valid)) && lt2_pt.sharc)
		g->kept_internal.buffers[LT2_BUFFER_OWN_STILL + 0] = lt2_pt.sharc;
	if ((lt2_pt.regir_async_pending || (air_allowed && lt2_pt.regir_on)) && lt2_pt.regir)
		g->kept_internal.buffers[LT2_BUFFER_PT_SECONDARY_READ] = lt2_pt.regir;
	if (lt2_pt.regir_async_pending && lt2_pt.regir)
	{
		g->kept_internal.buffers[LT2_BUFFER_OWN_STILL + 1] = xgpu_vulkan_lt2_bake_lamps();
		g->kept_internal.buffers[LT2_BUFFER_OWN_MOVERS + 0] = xgpu_vulkan_lt2_bake_lamp_bvh();
		if (lt2_pt.regir_async_has_pvs && lt2_pt.regir_cell_pvs)
			g->kept_internal.buffers[PT_BUF_REGIR_CELL_PVS] = lt2_pt.regir_cell_pvs;
		if (lt2_pt.regir_async_vis_buf)
			g->kept_internal.buffers[PT_BUF_REGIR_VIS_PREV] = lt2_pt.regir_async_vis_buf;
	}
	g->kept_internal.uniforms = src_internal->uniforms;
	g->kept_internal.uniforms_serial = src_internal->uniforms_serial;
	g->kept_internal.uniforms_ok = src_internal->uniforms_ok;
	g->kept_internal.key_dirty = 1;

	g->kept_frame = *frame;
	g->kept_common = *frame->common;
	g->kept_frame.common = &g->kept_common;
	g->kept_frame.internal = &g->kept_internal;
	g->kept_frame.pass = pass;

	if (air_allowed)
	{
		air_queued = xgpu_vulkan_lt2_lights_air_queue_dlss(&g->kept_frame);
		if (!air_queued)
		{
			/* Air queue declined/failed: strip air-only slots so sharc_resolve,
			 * regir_build, and post-RR precursors still run cleanly on Window 2. */
			g->kept_internal.images[LT2_IMAGE_INPUTS] = NULL;
			g->kept_internal.images[LT2_IMAGE_PREVIOUS_INPUTS] = NULL;
			g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS + 1] = NULL;
			g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS + 3] = NULL;
			g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS + 4] = NULL;
			g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS + 5] = NULL;
			g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS + 6] = NULL;
			g->kept_internal.buffers[LT2_BUFFER_OWN_LIGHTS + 0] = NULL;
			g->kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 0] = NULL;
			g->kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 1] = NULL;
			g->kept_internal.buffers[LT2_BUFFER_PBR_MATERIALS] = NULL;
			if (!want_precursors)
			{
				g->kept_internal.images[LT2_IMAGE_LIGHTS] = NULL;
				g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS] = NULL;
				g->kept_internal.buffers[LT2_BUFFER_OWN_LIGHTS + 2] = NULL;
			}
			g->kept_internal.key_dirty = 1;
		}
	}
	if (want_precursors)
	{
		(void)xgpu_vulkan_lt2_visibility_post_async_prepare(&g->kept_frame, 1,
			lt2_pt.linear_hdr_this_frame, &prec);
		if (prec.has_sun_vis && prec.sun_buffer)
			g->kept_internal.buffers[LT2_BUFFER_OWN_EFFECTS + 3] = prec.sun_buffer;
		if (prec.has_weather || prec.has_blasts)
			g->kept_internal.images[LT2_IMAGE_FULL_INPUTS] = src_internal->images[LT2_IMAGE_FULL_INPUTS];
		if (prec.has_weather)
		{
			g->kept_internal.images[LT2_IMAGE_WEATHER_ROOF] = src_internal->images[LT2_IMAGE_WEATHER_ROOF];
			/* Bind live CONCURRENT sky images directly (matches inline weather_precip bit-for-bit on snow & rain). */
			g->kept_internal.images[LT2_IMAGE_SKY_MIP] = src_internal->images[LT2_IMAGE_SKY_MIP];
			g->kept_internal.images[LT2_IMAGE_SKY] = src_internal->images[LT2_IMAGE_SKY];
			if (!air_queued)
				g->kept_internal.images[LT2_IMAGE_OWN_LIGHTS + 1] = src_internal->images[LT2_IMAGE_OWN_LIGHTS + 1];
			g->kept_internal.images[LT2_IMAGE_OWN_VOLUME + 4] = prec.weather_half;
		}
		else if (prec.has_blasts)
			g->kept_internal.images[LT2_IMAGE_OWN_VOLUME + 4] = prec.blasts_half;
		if (prec.has_blasts)
		{
			g->kept_internal.buffers[LT2_BUFFER_FRAME] = prec.blasts_buffer;
			g->kept_internal.images[LT2_IMAGE_SKY_CLOUD_NOISE] = src_internal->images[LT2_IMAGE_SKY_CLOUD_NOISE];
			/* Bind live CONCURRENT lt2_state.blue_noise directly (no duplicate async copy). */
			g->kept_internal.images[LT2_IMAGE_BLUE_NOISE] = lt2_state.blue_noise;
		}
	}
	g->kept_frame.pass = NULL;

	if (air_queued)
		armed |= PT_ASYNC_JOB_AIR;
	if (prec.has_sun_vis)
		armed |= PT_ASYNC_JOB_SUN_VIS;
	if (prec.has_weather)
		armed |= PT_ASYNC_JOB_WEATHER_PRECIP;
	if (prec.has_blasts)
		armed |= PT_ASYNC_JOB_VOL_BLASTS;
	if (lt2_pt.sharc_async_pending)
		armed |= PT_ASYNC_JOB_SHARC_RESOLVE;
	if (lt2_pt.regir_async_pending)
		armed |= PT_ASYNC_JOB_REGIR_BUILD;

	if (armed != 0u && !pt_async_graph_assert_resources(&g->kept_frame))
	{
		if (air_queued)
			xgpu_vulkan_lt2_lights_air_cancel_dlss();
		xgpu_vulkan_lt2_visibility_post_async_cancel();
		pt_async_graph_sharc_inline_fallback(frame);
		return 0u;
	}

	g->armed_jobs = armed;
	if (armed != 0u)
		g->kept_prec = prec;
	return armed;
}

void pt_async_graph_kick(void)
{
	struct pt_async_graph *g = &pt_async_graph;
	uint32_t armed = g->armed_jobs;

	if (armed == 0u)
		return;
	g->armed_jobs = 0u;
	if ((armed & PT_ASYNC_JOB_AIR) != 0u)
		xgpu_vulkan_lt2_lights_air_kick_dlss(&g->kept_frame);
	if (!xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
	{
		if (lt2_pt.sharc_async_pending || lt2_pt.regir_async_pending ||
			g->kept_prec.has_sun_vis || g->kept_prec.has_weather ||
			g->kept_prec.has_blasts)
		{
			if (!pt_async_graph_dispatch_post_no_air(&g->kept_frame))
			{
				if (lt2_pt.sharc_async_pending)
				{
					lt2_pt.sharc_async_pending = 0;
					lt2_pt.sharc_valid = 0;
				}
				lt2_pt.regir_async_pending = 0;
			}
		}
	}
	memset(&g->kept_prec, 0, sizeof(g->kept_prec));
}

void pt_async_graph_wait_stage(uint32_t consumer_mask, int flush_overlapped_gfx)
{
	struct pt_async_graph *g = &pt_async_graph;
	uint32_t required_jobs = 0u;
	VkPipelineStageFlags dst_stages = 0;

	if (!xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
	{
		g->in_flight_jobs = 0u;
		g->in_flight_serial = 0u;
		lt2_pt.regir_async_in_flight = 0;
		return;
	}

	if ((consumer_mask & PT_ASYNC_CONSUMER_PRECURSORS) != 0u)
	{
		required_jobs |= PT_ASYNC_JOBS_PRECURSORS;
		dst_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	}
	if ((consumer_mask & PT_ASYNC_CONSUMER_PREPASS) != 0u)
	{
		required_jobs |= PT_ASYNC_JOBS_PREPASS_HAZARD;
		dst_stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	}
	if ((consumer_mask & PT_ASYNC_CONSUMER_PT) != 0u)
	{
		required_jobs |= PT_ASYNC_JOBS_ALL;
		dst_stages |= (g->in_flight_jobs & PT_ASYNC_JOBS_PREPASS_HAZARD) ?
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT :
			(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR);
	}

	if ((consumer_mask & PT_ASYNC_CONSUMER_PT) == 0u &&
		(g->in_flight_jobs & required_jobs) == 0u)
		return;

	if (flush_overlapped_gfx)
		xgpu_vulkan_lt2_section_end();
	xgpu_vulkan_async_stage_wait(XGPU_VULKAN_ASYNC_STAGE_POST, dst_stages, flush_overlapped_gfx);
}

void pt_async_graph_cancel(void)
{
	struct pt_async_graph *g = &pt_async_graph;
	uint32_t armed;

	/* Cancel ONLY un-kicked armed snapshots (e.g. menu/native transitions);
	 * never wipe pt.regir_async_in_flight, pt.regir_async_ready, or g->in_flight_jobs,
	 * because PREPASS_BEGIN calls cancel() right before wait_prepass() on every frame
	 * to drop un-kicked work while still awaiting and harvesting prior-frame async compute! */
	if (lt2_pt.sharc_async_pending)
	{
		/* Frame ended or aborted without kicking deferred sharc_resolve:
		 * invalidate SHaRC so next frame's hard_clear zeroes stale accumulators. */
		lt2_pt.sharc_async_pending = 0;
		lt2_pt.sharc_valid = 0;
	}
	lt2_pt.regir_async_pending = 0;
	memset(&g->kept_prec, 0, sizeof(g->kept_prec));
	xgpu_vulkan_lt2_visibility_post_async_cancel();
	xgpu_vulkan_async_stage_cancel(XGPU_VULKAN_ASYNC_STAGE_POST);
	armed = g->armed_jobs;
	g->armed_jobs = 0u;
	if ((armed & PT_ASYNC_JOB_AIR) != 0u)
		xgpu_vulkan_lt2_lights_air_cancel_dlss();
}

/* ---------- Public compatibility wrappers (xgpu_vulkan_lt2.h / pt_internal.h / pt_wavefront.c) */

uint64_t xgpu_vulkan_lt2_dispatch_air_async(struct xgpu_vulkan_lt2_frame *frame,
	const char *mark_kernel, const char *carry_kernel, const char *air_kernel, int buffer_slot,
	const uint32_t mark_groups[3], const void *mark_own, size_t mark_own_bytes,
	const void *air_own, size_t air_own_bytes)
{
	struct pt_async_air_dispatch air;

	memset(&air, 0, sizeof(air));
	air.mark_kernel = mark_kernel;
	air.carry_kernel = carry_kernel;
	air.air_kernel = air_kernel;
	air.buffer_slot = buffer_slot;
	if (mark_groups)
		memcpy(air.mark_groups, mark_groups, sizeof(air.mark_groups));
	air.mark_own = mark_own;
	air.mark_own_bytes = mark_own_bytes;
	air.air_own = air_own;
	air.air_own_bytes = air_own_bytes;
	return pt_async_graph_dispatch_air(frame, &air);
}

void xgpu_vulkan_lt2_air_async_kick(void)
{
	pt_async_graph_kick();
}

void pt_post_async_wait_precursors(void)
{
	pt_async_graph_wait_stage(PT_ASYNC_CONSUMER_PRECURSORS, 1);
}

void xgpu_vulkan_lt2_air_async_wait_prepass(void)
{
	/* Wave 70: Only wait at PREPASS_BEGIN when the async batch touched prepass images
	 * (lt2_lights_air, weather_precip, volumetric_blasts). Buffer-only batches
	 * (sharc_resolve + next-frame regir_build + sun_vis) touch zero prepass targets
	 * and overlap the entire raster G-buffer prepass + AS build! */
	pt_async_graph_wait_stage(PT_ASYNC_CONSUMER_PREPASS, 0);
}

void xgpu_vulkan_lt2_air_async_wait(void)
{
	if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_PREPASS))
		xgpu_vulkan_lt2_prepass_async_wait();
	pt_async_graph_wait_stage(PT_ASYNC_CONSUMER_PT, 1);
}

void xgpu_vulkan_lt2_air_async_cancel(void)
{
	pt_async_graph_cancel();
}
