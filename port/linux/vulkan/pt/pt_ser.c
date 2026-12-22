/*
PT_SER.C

Hardware Shader Execution Reordering (SER) Ray-Tracing Pipelines & SBTs:
  - Dedicated Lean Bounce SER RT pipeline & 3-role 4096-entry Hit SBT
    (pt_wf_ser_ensure, lt2_ser_sync_bsp_sbt, pt_ser_dispatch_bounce,
    pt_ser_di_unified_ready)
  - Dedicated Reflection (Water + Glass) SER RT pipeline & SBT
    (lt2_ser_reflect_ensure, lt2_ser_reflect_sync_bsp_sbt,
    xgpu_vulkan_lt2_ser_water_ready, xgpu_vulkan_lt2_ser_glass_ready,
    xgpu_vulkan_lt2_ser_water_dispatch, xgpu_vulkan_lt2_ser_glass_dispatch)
*/

#include "pt_wf_internal.h"
#include "pt_config.h"
#include "xgpu_vulkan_rt.h"
#include "host.h"

#include <string.h>

#define SER_HIT_MESHES 4096u
#define SER_SBT_SLOTS 4u
#ifndef WF_READ_FLAG_SER_INLINE_RAYGEN
#define WF_READ_FLAG_SER_INLINE_RAYGEN 2048
#endif

#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
static PFN_vkCmdTraceRaysKHR ser_vkCmdTraceRaysKHR;
static VkStridedDeviceAddressRegionKHR ser_inline_rgen_sbt;
static uint8_t ser_bsp_diff_handle[64], ser_model_diff_handle[64];
static uint8_t ser_bsp_b2_handle[64], ser_model_b2_handle[64];
static int ser_split_sbt_ready, ser_b2_sbt_ready, ser_no_inline_mb_on, ser_pipeline_di_unified, ser_inline_rgen_ready;
/* Dedicated Reflection (Water + Glass) RT pipeline & SBT, kept completely separate from
 * lt2.ser_pipeline so Water/Glass RayGen never inflate Bounce SER stack/register allocation. */
static VkPipeline ser_reflect_pipeline;
static VkBuffer ser_reflect_sbt_buf;
static VkDeviceMemory ser_reflect_sbt_mem;
static VkDeviceAddress ser_reflect_sbt_addr;
static VkStridedDeviceAddressRegionKHR ser_water_rgen_sbt, ser_glass_rgen_sbt,
	ser_reflect_miss_sbt, ser_reflect_hit_sbt;
static uint8_t ser_reflect_bsp_handle[64], ser_reflect_model_handle[64];
static uint32_t ser_reflect_hit_offset, ser_reflect_bsp_mesh = UINT32_MAX;
static int ser_reflect_tried, ser_water_ready, ser_glass_ready, ser_reflect_omm_active;

struct pt_ser_reflect_saved
{
	struct xgpu_vulkan_buffer *counts, *sharc, *lamps, *lamp_grid, *regir, *hot_lamps;
};

static void pt_ser_reflect_save_and_bind(struct xgpu_vulkan_lt2_frame *frame,
	struct pt_ser_reflect_saved *saved, int *out_use_sharc, int *out_use_lamp_grid,
	struct xgpu_vulkan_buffer **out_regir)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_buffer *lamps, *lamp_bvh, *lamp_grid, *regir_buf;
	int use_sharc, use_lamp_grid;

	saved->counts = internal->buffers[LT2_BUFFER_OWN_DIRECT + 0];
	saved->sharc = internal->buffers[LT2_BUFFER_OWN_STILL + 0];
	saved->lamps = internal->buffers[LT2_BUFFER_OWN_STILL + 1];
	saved->lamp_grid = internal->buffers[LT2_BUFFER_OWN_MOVERS + 0];
	saved->regir = internal->buffers[LT2_BUFFER_OWN_VIS];
	saved->hot_lamps = internal->buffers[LT2_BUFFER_HOT_LAMPS];

	lamps = xgpu_vulkan_lt2_bake_lamps();
	lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();
	lamp_grid = lamp_bvh ? lamp_bvh : lt2_pt.lamp_grid;
	use_sharc = (lt2_pt.sharc_on && lt2_pt.sharc != NULL);
	use_lamp_grid = (lamp_grid != NULL);
	/* Avoid concurrent read of pt.regir while async regir_build is running on vk.async_queue;
	 * binding NULL cleanly falls back to the immutable Light BVH in .rchit. */
	regir_buf = (!lt2_pt.regir_async_pending && !lt2_pt.regir_async_in_flight && lt2_pt.regir_on && lt2_pt.regir) ? lt2_pt.regir : NULL;

	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, lt2_pt.wf_counts);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, use_sharc ? lt2_pt.sharc : NULL);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, lamps);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, lamp_grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, regir_buf);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS,
		(lt2_pt.hot_lamps_valid && lt2_pt.hot_lamps_src == lamps) ? lt2_pt.hot_lamps : NULL);

	*out_use_sharc = use_sharc;
	*out_use_lamp_grid = use_lamp_grid;
	*out_regir = regir_buf;
}

static void pt_ser_reflect_restore_buffers(struct xgpu_vulkan_lt2_frame *frame,
	const struct pt_ser_reflect_saved *saved)
{
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved->counts);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved->sharc);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved->lamps);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved->lamp_grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved->regir);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved->hot_lamps);
}

static void lt2_ser_reflect_ensure(uint32_t handle_size, uint32_t base_align, uint32_t handle_align)
{
	VkShaderModule m_miss, m_rahit, m_bsp, m_model, m_water, m_glass;
	VkPipelineShaderStageCreateInfo stages[6];
	VkRayTracingShaderGroupCreateInfoKHR groups[5];
	VkRayTracingPipelineCreateInfoKHR info;
	struct xgpu_vulkan_fsr_device rt_dev;
	uint32_t rgen_size, rgen_region_size, miss_size, hit_stride, hit_size, sbt_total;
	uint32_t stage_count, group_count, water_group = 0u, glass_group = 0u, rgen_slot = 0u, m;
	uint8_t handles[5 * 64];
	void *sbt_mapped = NULL;
	int have_water, have_glass, reflect_omm = 0;

	if (ser_reflect_tried)
		return;
	ser_reflect_tried = 1;
	ser_water_ready = 0;
	ser_glass_ready = 0;
	ser_reflect_omm_active = 0;

	m_miss = xgpu_vulkan_lt2_kernel("lt2_pt_ser_miss.rmiss");
	m_rahit = xgpu_vulkan_lt2_kernel("lt2_pt_ser_anyhit.rahit");
	/* Water & Glass reflections use the ultra-lean Role 2 Terminal Bounce-2 closest-hit stages. */
	m_bsp = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp_b2.rchit");
	m_model = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model_b2.rchit");
	if (!m_bsp)
		m_bsp = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp.rchit");
	if (!m_model)
		m_model = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model.rchit");
	m_water = xgpu_vulkan_lt2_kernel("lt2_pt_ser_water.rgen");
	m_glass = xgpu_vulkan_lt2_kernel("lt2_pt_ser_glass.rgen");
	xgpu_vulkan_lt2_device(&rt_dev);
	ser_vkCmdTraceRaysKHR = (PFN_vkCmdTraceRaysKHR)
		rt_dev.get_device_proc_addr(rt_dev.device, "vkCmdTraceRaysKHR");
	have_water = (m_water != VK_NULL_HANDLE && ser_vkCmdTraceRaysKHR != NULL);
	have_glass = (m_glass != VK_NULL_HANDLE && ser_vkCmdTraceRaysKHR != NULL);
	if (!m_miss || !m_rahit || !m_bsp || !m_model || (!have_water && !have_glass))
		return;

	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_MISS_BIT_KHR;
	stages[0].module = m_miss;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
	stages[1].module = m_rahit;
	stages[1].pName = "main";
	stages[2].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[2].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
	stages[2].module = m_bsp;
	stages[2].pName = "main";
	stages[3].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[3].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
	stages[3].module = m_model;
	stages[3].pName = "main";
	stage_count = 4u;

	memset(groups, 0, sizeof(groups));
	for (m = 0; m < 5u; m++)
	{
		groups[m].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
		groups[m].generalShader = VK_SHADER_UNUSED_KHR;
		groups[m].closestHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].anyHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].intersectionShader = VK_SHADER_UNUSED_KHR;
	}
	/* Group 0: Miss; Group 1: Terminal BSP HitGroup; Group 2: Terminal Model HitGroup;
	 * Groups 3..4: Water & Glass RayGen. */
	groups[0].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
	groups[0].generalShader = 0;
	groups[1].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
	groups[1].closestHitShader = 2;
	groups[1].anyHitShader = 1;
	groups[2].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
	groups[2].closestHitShader = 3;
	groups[2].anyHitShader = 1;
	group_count = 3u;
	if (have_water)
	{
		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
		stages[stage_count].module = m_water;
		stages[stage_count].pName = "main";
		water_group = group_count;
		groups[group_count].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
		groups[group_count].generalShader = stage_count;
		stage_count++;
		group_count++;
	}
	if (have_glass)
	{
		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
		stages[stage_count].module = m_glass;
		stages[stage_count].pName = "main";
		glass_group = group_count;
		groups[group_count].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
		groups[group_count].generalShader = stage_count;
		stage_count++;
		group_count++;
	}

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
#ifdef VK_EXT_opacity_micromap
	if (xgpu_vulkan_rt_micromaps_active())
	{
		info.flags |= VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT;
		reflect_omm = 1;
	}
#endif
	info.stageCount = stage_count;
	info.pStages = stages;
	info.groupCount = group_count;
	info.pGroups = groups;
	info.maxPipelineRayRecursionDepth = 1;
	info.layout = lt2_state.pipeline_layout;
	if (lt2_state.vkCreateRayTracingPipelinesKHR(lt2_state.device, VK_NULL_HANDLE, lt2_state.cache, 1, &info, NULL,
		&ser_reflect_pipeline) != VK_SUCCESS || !ser_reflect_pipeline)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: SER reflection RT pipeline creation failed; using compute reflections");
		ser_reflect_pipeline = VK_NULL_HANDLE;
		return;
	}
	if (lt2_state.vkGetRayTracingShaderGroupHandlesKHR(lt2_state.device, ser_reflect_pipeline, 0, group_count,
		group_count * handle_size, handles) != VK_SUCCESS)
	{
		if (lt2_state.vkDestroyPipeline)
			lt2_state.vkDestroyPipeline(lt2_state.device, ser_reflect_pipeline, NULL);
		ser_reflect_pipeline = VK_NULL_HANDLE;
		return;
	}
	rgen_size = (handle_size + base_align - 1u) & ~(base_align - 1u);
	rgen_region_size = ((have_water ? 1u : 0u) + (have_glass ? 1u : 0u)) * rgen_size;
	miss_size = (handle_size + base_align - 1u) & ~(base_align - 1u);
	hit_stride = ((handle_size + 4u) + handle_align - 1u) & ~(handle_align - 1u);
	hit_size = (SER_HIT_MESHES * SER_SBT_SLOTS) * hit_stride;
	sbt_total = rgen_region_size + miss_size + hit_size;
	if (!xgpu_vulkan_device_addr_buffer_create(sbt_total,
		VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1,
		&ser_reflect_sbt_buf, &ser_reflect_sbt_mem, &ser_reflect_sbt_addr, &sbt_mapped) || !sbt_mapped)
	{
		if (lt2_state.vkDestroyPipeline)
			lt2_state.vkDestroyPipeline(lt2_state.device, ser_reflect_pipeline, NULL);
		ser_reflect_pipeline = VK_NULL_HANDLE;
		return;
	}
	memset(sbt_mapped, 0, sbt_total);
	memset(&ser_water_rgen_sbt, 0, sizeof(ser_water_rgen_sbt));
	memset(&ser_glass_rgen_sbt, 0, sizeof(ser_glass_rgen_sbt));
	if (have_water)
	{
		memcpy((uint8_t *)sbt_mapped + rgen_slot * rgen_size, handles + water_group * handle_size, handle_size);
		ser_water_rgen_sbt.deviceAddress = ser_reflect_sbt_addr + (VkDeviceAddress)rgen_slot * rgen_size;
		ser_water_rgen_sbt.stride = rgen_size;
		ser_water_rgen_sbt.size = rgen_size;
		rgen_slot++;
	}
	if (have_glass)
	{
		memcpy((uint8_t *)sbt_mapped + rgen_slot * rgen_size, handles + glass_group * handle_size, handle_size);
		ser_glass_rgen_sbt.deviceAddress = ser_reflect_sbt_addr + (VkDeviceAddress)rgen_slot * rgen_size;
		ser_glass_rgen_sbt.stride = rgen_size;
		ser_glass_rgen_sbt.size = rgen_size;
		rgen_slot++;
	}
	memcpy((uint8_t *)sbt_mapped + rgen_region_size, handles + 0u * handle_size, handle_size);
	memcpy(ser_reflect_bsp_handle, handles + 1u * handle_size, handle_size);
	memcpy(ser_reflect_model_handle, handles + 2u * handle_size, handle_size);
	ser_reflect_hit_offset = rgen_region_size + miss_size;
	ser_reflect_bsp_mesh = UINT32_MAX;
	for (m = 0; m < SER_HIT_MESHES; m++)
	{
		uint32_t s;
		uint8_t *base = (uint8_t *)sbt_mapped + ser_reflect_hit_offset + (m * SER_SBT_SLOTS) * hit_stride;
		for (s = 0; s < SER_SBT_SLOTS; s++)
		{
			uint8_t *slot = base + s * hit_stride;
			memcpy(slot, ser_reflect_model_handle, handle_size);
			memcpy(slot + handle_size, &m, sizeof(uint32_t));
		}
	}
	ser_reflect_miss_sbt.deviceAddress = ser_reflect_sbt_addr + rgen_region_size;
	ser_reflect_miss_sbt.stride = miss_size;
	ser_reflect_miss_sbt.size = miss_size;
	ser_reflect_hit_sbt.deviceAddress = ser_reflect_sbt_addr + ser_reflect_hit_offset;
	ser_reflect_hit_sbt.stride = hit_stride;
	ser_reflect_hit_sbt.size = hit_size;
	ser_water_ready = have_water;
	ser_glass_ready = have_glass;
	ser_reflect_omm_active = reflect_omm;
}
#endif

int pt_ser_di_unified_ready(void)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	return ser_pipeline_di_unified;
#else
	return 0;
#endif
}

int pt_wf_ser_ensure(void)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	VkShaderModule m_rgen, m_miss, m_aux_miss, m_rahit, m_bsp, m_model,
		m_bsp_diff = VK_NULL_HANDLE, m_model_diff = VK_NULL_HANDLE,
		m_bsp_b2 = VK_NULL_HANDLE, m_model_b2 = VK_NULL_HANDLE;
	VkPipelineShaderStageCreateInfo stages[11];
	VkRayTracingShaderGroupCreateInfoKHR groups[10];
	VkRayTracingPipelineCreateInfoKHR info;
	VkSpecializationMapEntry rgen_spec_entries[4], stats_spec_entry;
	VkSpecializationInfo rgen_spec_info, inline_rgen_spec_info, stats_spec_info;
	struct xgpu_vulkan_fsr_device rt_dev;
	uint32_t rgen_spec_data[4], inline_spec_data[4];
	uint32_t spec_di_unified, spec_pt_stats, spec_bounce_cfg;
	uint32_t handle_size = 0, base_align = 0, handle_align = 0;
	uint32_t rgen_size, rgen_region_size, miss_stride, miss_size, hit_stride, hit_entries, hit_size, sbt_total, m;
	uint32_t stage_count, group_count, aux_miss_group = 0u, inline_rgen_group = 0u,
		bsp_diff_group = 0u, model_diff_group = 0u, bsp_b2_group = 0u, model_b2_group = 0u;
	uint8_t handles[10 * 64];
	void *sbt_mapped = NULL, *ind_mapped = NULL;
	uint32_t init_cmd[4] = { 0u, 1u, 1u, 0u };
	const struct pt_config *cfg;
	int want_split_sbt, have_split_sbt = 0, have_b2_sbt = 0, bounce_omm = 0;

	if (lt2_state.ser_ready)
	{
		if (!ser_reflect_tried)
		{
			xgpu_vulkan_rt_pipeline_properties(&handle_size, &base_align, &handle_align);
			if (handle_size && base_align && handle_align && handle_size <= 64u)
				lt2_ser_reflect_ensure(handle_size, base_align, handle_align);
		}
		return 1;
	}
	if (lt2_state.ser_tried || !(lt2_state.push_stages & VK_SHADER_STAGE_RAYGEN_BIT_KHR) || !lt2_state.vkCreateRayTracingPipelinesKHR)
		return 0;
	xgpu_vulkan_rt_pipeline_properties(&handle_size, &base_align, &handle_align);
	if (!handle_size || !base_align || !handle_align || handle_size > 64u)
		return 0;
	lt2_state.ser_tried = 1;
	ser_split_sbt_ready = 0;
	ser_b2_sbt_ready = 0;
	ser_pipeline_di_unified = 0;
	ser_inline_rgen_ready = 0;
	cfg = pt_config_get();
	want_split_sbt = cfg->ser_split_sbt;
	ser_no_inline_mb_on = cfg->ser_no_inline_mb;
	xgpu_vulkan_lt2_device(&rt_dev);
	ser_vkCmdTraceRaysKHR = (PFN_vkCmdTraceRaysKHR)
		rt_dev.get_device_proc_addr(rt_dev.device, "vkCmdTraceRaysKHR");
	if (!ser_vkCmdTraceRaysKHR)
		return 0;
	m_rgen = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bounce.rgen");
	m_miss = xgpu_vulkan_lt2_kernel("lt2_pt_ser_miss.rmiss");
	m_aux_miss = xgpu_vulkan_lt2_kernel("lt2_pt_ser_aux.rmiss");
	m_rahit = xgpu_vulkan_lt2_kernel("lt2_pt_ser_anyhit.rahit");
	m_bsp = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp.rchit");
	m_model = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model.rchit");
	if (!m_rgen || !m_miss || !m_aux_miss || !m_rahit || !m_bsp || !m_model)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: missing multi-stage SER shader modules");
		return 0;
	}
	if (want_split_sbt)
	{
		m_bsp_diff = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp_diff.rchit");
		m_model_diff = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model_diff.rchit");
		have_split_sbt = (m_bsp_diff != VK_NULL_HANDLE && m_model_diff != VK_NULL_HANDLE);
	}
	m_bsp_b2 = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp_b2.rchit");
	m_model_b2 = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model_b2.rchit");
	have_b2_sbt = (m_bsp_b2 != VK_NULL_HANDLE && m_model_b2 != VK_NULL_HANDLE);

	/* Specialize bounce.rgen on boot-time flags (SER_SPEC_DI_UNIFIED, SER_SPEC_PT_STATS,
	 * SER_SPEC_BOUNCE_CFG, SER_SPEC_INLINE_RAYGEN) and .rahit/.rchit on SER_SPEC_PT_STATS:
	 *   - Group 0 (ser_rgen_sbt):        legacy 1D queue RayGen (SER_SPEC_INLINE_RAYGEN = 0)
	 *   - inline_rgen_group (slot +1):   zero-queue 2D RR RayGen (SER_SPEC_INLINE_RAYGEN = 1,
	 *                                    0 WF_BUF_RAYS / WF_BUF_PIXEL_MAP traffic, dead-strips ReSTIR). */
	spec_di_unified = lt2_pt.ser_di_unified_on ? 1u : 0u;
	spec_pt_stats = (lt2_pt.stats_on && !lt2_pt.probe_xy) ? 1u : 0u;
	spec_bounce_cfg =
		(have_split_sbt ? 1u : 0u) |
		(have_b2_sbt ? 2u : 0u) |
		(lt2_pt.ser_bounce2_on ? 4u : 0u) |
		(lt2_pt.spec_multibounce_on ? 8u : 0u) |
		(ser_no_inline_mb_on ? 16u : 0u);
	rgen_spec_data[0] = spec_di_unified;
	rgen_spec_data[1] = spec_pt_stats;
	rgen_spec_data[2] = spec_bounce_cfg;
	rgen_spec_data[3] = 0u;
	inline_spec_data[0] = 0u;
	inline_spec_data[1] = spec_pt_stats;
	inline_spec_data[2] = spec_bounce_cfg;
	inline_spec_data[3] = 1u;
	for (m = 0; m < 4u; m++)
	{
		rgen_spec_entries[m].constantID = m;
		rgen_spec_entries[m].offset = m * sizeof(uint32_t);
		rgen_spec_entries[m].size = sizeof(uint32_t);
	}
	rgen_spec_info.mapEntryCount = 4u;
	rgen_spec_info.pMapEntries = rgen_spec_entries;
	rgen_spec_info.dataSize = sizeof(rgen_spec_data);
	rgen_spec_info.pData = rgen_spec_data;
	inline_rgen_spec_info.mapEntryCount = 4u;
	inline_rgen_spec_info.pMapEntries = rgen_spec_entries;
	inline_rgen_spec_info.dataSize = sizeof(inline_spec_data);
	inline_rgen_spec_info.pData = inline_spec_data;

	stats_spec_entry.constantID = 1u;
	stats_spec_entry.offset = 0u;
	stats_spec_entry.size = sizeof(spec_pt_stats);
	stats_spec_info.mapEntryCount = 1u;
	stats_spec_info.pMapEntries = &stats_spec_entry;
	stats_spec_info.dataSize = sizeof(spec_pt_stats);
	stats_spec_info.pData = &spec_pt_stats;

	/* Dedicated Lean Bounce RT Pipeline: ONLY bounce stages (no water/glass RayGen!). */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
	stages[0].module = m_rgen;
	stages[0].pName = "main";
	stages[0].pSpecializationInfo = &rgen_spec_info;
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_MISS_BIT_KHR;
	stages[1].module = m_miss;
	stages[1].pName = "main";
	stages[2].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[2].stage = VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
	stages[2].module = m_rahit;
	stages[2].pName = "main";
	stages[2].pSpecializationInfo = &stats_spec_info;
	stages[3].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[3].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
	stages[3].module = m_bsp;
	stages[3].pName = "main";
	stages[3].pSpecializationInfo = &stats_spec_info;
	stages[4].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[4].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
	stages[4].module = m_model;
	stages[4].pName = "main";
	stages[4].pSpecializationInfo = &stats_spec_info;
	stages[5].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[5].stage = VK_SHADER_STAGE_MISS_BIT_KHR;
	stages[5].module = m_aux_miss;
	stages[5].pName = "main";
	stages[6].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[6].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
	stages[6].module = m_rgen;
	stages[6].pName = "main";
	stages[6].pSpecializationInfo = &inline_rgen_spec_info;
	stage_count = 7u;
	group_count = 6u;

	memset(groups, 0, sizeof(groups));
	for (m = 0; m < 10u; m++)
	{
		groups[m].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
		groups[m].generalShader = VK_SHADER_UNUSED_KHR;
		groups[m].closestHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].anyHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].intersectionShader = VK_SHADER_UNUSED_KHR;
	}
	/* Group 0: Legacy 1D Queue Bounce RayGen; Group 1: Miss (slot 0);
	 * Groups 2..3: Role 1 Bounce-1 Specular/Glossy BSP & Model HitGroups;
	 * Group 4: Isolated Auxiliary Miss (slot 1: glass/glow/effects);
	 * Group 5: Zero-Queue 2D Inline Bounce RayGen (RR mode);
	 * Next optional groups: Role 0 Lean Diffuse-GI BSP & Model HitGroups;
	 * Next optional groups: Role 2 Terminal Bounce-2 BSP & Model HitGroups. */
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
	aux_miss_group = 4u;
	groups[aux_miss_group].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
	groups[aux_miss_group].generalShader = 5;
	inline_rgen_group = 5u;
	groups[inline_rgen_group].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
	groups[inline_rgen_group].generalShader = 6;
	if (have_split_sbt)
	{
		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
		stages[stage_count].module = m_bsp_diff;
		stages[stage_count].pName = "main";
		stages[stage_count].pSpecializationInfo = &stats_spec_info;
		bsp_diff_group = group_count;
		groups[group_count].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
		groups[group_count].closestHitShader = stage_count;
		groups[group_count].anyHitShader = 2;
		stage_count++;
		group_count++;

		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
		stages[stage_count].module = m_model_diff;
		stages[stage_count].pName = "main";
		stages[stage_count].pSpecializationInfo = &stats_spec_info;
		model_diff_group = group_count;
		groups[group_count].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
		groups[group_count].closestHitShader = stage_count;
		groups[group_count].anyHitShader = 2;
		stage_count++;
		group_count++;
	}
	if (have_b2_sbt)
	{
		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
		stages[stage_count].module = m_bsp_b2;
		stages[stage_count].pName = "main";
		stages[stage_count].pSpecializationInfo = &stats_spec_info;
		bsp_b2_group = group_count;
		groups[group_count].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
		groups[group_count].closestHitShader = stage_count;
		groups[group_count].anyHitShader = 2;
		stage_count++;
		group_count++;

		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
		stages[stage_count].module = m_model_b2;
		stages[stage_count].pName = "main";
		stages[stage_count].pSpecializationInfo = &stats_spec_info;
		model_b2_group = group_count;
		groups[group_count].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
		groups[group_count].closestHitShader = stage_count;
		groups[group_count].anyHitShader = 2;
		stage_count++;
		group_count++;
	}

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
#ifdef VK_EXT_opacity_micromap
	if (xgpu_vulkan_rt_micromaps_active())
	{
		info.flags |= VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT;
		bounce_omm = 1;
	}
#endif
	info.stageCount = stage_count;
	info.pStages = stages;
	info.groupCount = group_count;
	info.pGroups = groups;
	info.maxPipelineRayRecursionDepth = 1;
	info.layout = lt2_state.pipeline_layout;
	if (lt2_state.vkCreateRayTracingPipelinesKHR(lt2_state.device, VK_NULL_HANDLE, lt2_state.cache, 1, &info, NULL,
		&lt2_state.ser_pipeline) != VK_SUCCESS || !lt2_state.ser_pipeline)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: multi-stage SER RT pipeline creation failed; using compute wavefront");
		lt2_state.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	if (lt2_state.vkGetRayTracingShaderGroupHandlesKHR(lt2_state.device, lt2_state.ser_pipeline, 0, group_count,
		group_count * handle_size, handles) != VK_SUCCESS)
	{
		if (lt2_state.vkDestroyPipeline)
			lt2_state.vkDestroyPipeline(lt2_state.device, lt2_state.ser_pipeline, NULL);
		lt2_state.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	rgen_size = (handle_size + base_align - 1u) & ~(base_align - 1u);
	rgen_region_size = 2u * rgen_size;
	miss_stride = (handle_size + handle_align - 1u) & ~(handle_align - 1u);
	miss_size = (2u * miss_stride + base_align - 1u) & ~(base_align - 1u);
	hit_stride = ((handle_size + 4u) + handle_align - 1u) & ~(handle_align - 1u);
	hit_entries = SER_HIT_MESHES * SER_SBT_SLOTS;
	hit_size = hit_entries * hit_stride;
	sbt_total = rgen_region_size + miss_size + hit_size;
	if (!xgpu_vulkan_device_addr_buffer_create(sbt_total,
		VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1,
		&lt2_state.ser_sbt_buf, &lt2_state.ser_sbt_mem, &lt2_state.ser_sbt_addr, &sbt_mapped) || !sbt_mapped)
	{
		if (lt2_state.vkDestroyPipeline)
			lt2_state.vkDestroyPipeline(lt2_state.device, lt2_state.ser_pipeline, NULL);
		lt2_state.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	memset(sbt_mapped, 0, sbt_total);
	/* Region 0: 2 base-aligned Bounce RayGen slots (slot 0 = legacy 1D queue, slot 1 = inline 2D RR);
	 * Region 1: 2-Entry Miss SBT (slot 0 = sky miss, slot 1 = aux glass/glow/fx). */
	memcpy((uint8_t *)sbt_mapped, handles + 0u * handle_size, handle_size);
	memcpy((uint8_t *)sbt_mapped + rgen_size, handles + inline_rgen_group * handle_size, handle_size);
	memcpy((uint8_t *)sbt_mapped + rgen_region_size, handles + 1u * handle_size, handle_size);
	memcpy((uint8_t *)sbt_mapped + rgen_region_size + miss_stride, handles + aux_miss_group * handle_size, handle_size);
	/* Region 2: Interleaved 4-Slot-Per-Mesh Hit SBT (instanceShaderBindingTableRecordOffset = mesh << 2):
	 *   slot m*4 + 0 = Role 1 Bounce-1 Specular/Glossy (sbtRecordOffset = 0u)
	 *   slot m*4 + 1 = Role 0 Bounce-1 Lean Diffuse-GI (sbtRecordOffset = 1u)
	 *   slot m*4 + 2 = Role 2 Terminal Bounce-2        (sbtRecordOffset = 2u)
	 *   slot m*4 + 3 = Role 2 fallback safety padding  (sbtRecordOffset = 3u) */
	memcpy(lt2_state.ser_bsp_handle, handles + 2u * handle_size, handle_size);
	memcpy(lt2_state.ser_model_handle, handles + 3u * handle_size, handle_size);
	if (have_split_sbt)
	{
		memcpy(ser_bsp_diff_handle, handles + bsp_diff_group * handle_size, handle_size);
		memcpy(ser_model_diff_handle, handles + model_diff_group * handle_size, handle_size);
	}
	if (have_b2_sbt)
	{
		memcpy(ser_bsp_b2_handle, handles + bsp_b2_group * handle_size, handle_size);
		memcpy(ser_model_b2_handle, handles + model_b2_group * handle_size, handle_size);
	}
	lt2_state.ser_hit_mapped = (uint8_t *)sbt_mapped + rgen_region_size + miss_size;
	lt2_state.ser_handle_size = handle_size;
	lt2_state.ser_hit_stride = hit_stride;
	lt2_state.ser_hit_offset = rgen_region_size + miss_size;
	lt2_state.ser_bsp_mesh = UINT32_MAX;
	{
		const uint8_t *slot0_model = lt2_state.ser_model_handle;
		const uint8_t *slot1_model = have_split_sbt ? ser_model_diff_handle : lt2_state.ser_model_handle;
		const uint8_t *slot2_model = have_b2_sbt ? ser_model_b2_handle : lt2_state.ser_model_handle;
		for (m = 0; m < SER_HIT_MESHES; m++)
		{
			uint8_t *base = lt2_state.ser_hit_mapped + (m * SER_SBT_SLOTS) * hit_stride;
			uint8_t *s0 = base + 0u * hit_stride;
			uint8_t *s1 = base + 1u * hit_stride;
			uint8_t *s2 = base + 2u * hit_stride;
			uint8_t *s3 = base + 3u * hit_stride;
			memcpy(s0, slot0_model, handle_size);
			memcpy(s0 + handle_size, &m, sizeof(uint32_t));
			memcpy(s1, slot1_model, handle_size);
			memcpy(s1 + handle_size, &m, sizeof(uint32_t));
			memcpy(s2, slot2_model, handle_size);
			memcpy(s2 + handle_size, &m, sizeof(uint32_t));
			memcpy(s3, slot2_model, handle_size);
			memcpy(s3 + handle_size, &m, sizeof(uint32_t));
		}
	}
	lt2_state.ser_rgen_sbt.deviceAddress = lt2_state.ser_sbt_addr;
	lt2_state.ser_rgen_sbt.stride = rgen_size;
	lt2_state.ser_rgen_sbt.size = rgen_size;
	ser_inline_rgen_sbt.deviceAddress = lt2_state.ser_sbt_addr + rgen_size;
	ser_inline_rgen_sbt.stride = rgen_size;
	ser_inline_rgen_sbt.size = rgen_size;
	lt2_state.ser_miss_sbt.deviceAddress = lt2_state.ser_sbt_addr + rgen_region_size;
	lt2_state.ser_miss_sbt.stride = miss_stride;
	lt2_state.ser_miss_sbt.size = 2u * miss_stride;
	lt2_state.ser_hit_sbt.deviceAddress = lt2_state.ser_sbt_addr + rgen_region_size + miss_size;
	lt2_state.ser_hit_sbt.stride = hit_stride;
	lt2_state.ser_hit_sbt.size = hit_size;
	if (!xgpu_vulkan_device_addr_buffer_create(16u,
		VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1,
		&lt2_state.ser_indirect_buf, &lt2_state.ser_indirect_mem, &lt2_state.ser_indirect_addr, &ind_mapped) || !ind_mapped)
	{
		xgpu_vulkan_device_addr_buffer_destroy(lt2_state.ser_sbt_buf, lt2_state.ser_sbt_mem);
		lt2_state.ser_sbt_buf = VK_NULL_HANDLE;
		lt2_state.ser_sbt_mem = VK_NULL_HANDLE;
		lt2_state.ser_hit_mapped = NULL;
		if (lt2_state.vkDestroyPipeline)
			lt2_state.vkDestroyPipeline(lt2_state.device, lt2_state.ser_pipeline, NULL);
		lt2_state.ser_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	memcpy(ind_mapped, init_cmd, sizeof(init_cmd));
	lt2_state.ser_ready = 1;
	ser_split_sbt_ready = have_split_sbt;
	ser_b2_sbt_ready = have_b2_sbt;
	ser_pipeline_di_unified = (int)spec_di_unified;
	ser_inline_rgen_ready = 1;
	/* Build separate Water & Glass Reflection RT pipeline so Water/Glass never bloat Bounce SER. */
	lt2_ser_reflect_ensure(handle_size, base_align, handle_align);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: Dedicated Lean Bounce SER pipeline active (3-role SBT: diff %s, b2 %s, inline-rgen %s, hit stride %u, spec multi-bounce %s, full 2-bounce %s, SER DI unified %s, omm=%s; separate reflect pipeline: water %s, glass %s, omm=%s)",
		ser_split_sbt_ready ? "on" : "off", ser_b2_sbt_ready ? "on" : "off",
		(ser_inline_rgen_ready && ser_vkCmdTraceRaysKHR != NULL) ? "ready" : "off",
		hit_stride, lt2_pt.spec_multibounce_on ? "on" : "off", lt2_pt.ser_bounce2_on ? "on" : "off",
		ser_pipeline_di_unified ? "on" : "off", bounce_omm ? "on" : "off",
		ser_water_ready ? "on" : "off", ser_glass_ready ? "on" : "off",
		ser_reflect_omm_active ? "on" : "off");
	return 1;
#else
	return 0;
#endif
}

#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
static int lt2_ser_sync_bsp_sbt(VkCommandBuffer commands, const struct xgpu_vulkan_lt2_frame *frame)
{
	/* Keep all 4 interleaved slots of the Bounce Hit SBT's BSP mesh pointed at their
	 * respective BSP HitGroups ([+0] Role 1 Spec, [+1] Role 0 Diff, [+2/+3] Role 2 Terminal B2). */
	uint32_t bsp_mesh = (frame->common && xgpu_vulkan_lt2_bake_lattice())
		? (frame->common->lane[LT2_LANE_STILL][2] & (SER_HIT_MESHES - 1u)) : UINT32_MAX;

	if (bsp_mesh < SER_HIT_MESHES && bsp_mesh != lt2_state.ser_bsp_mesh && lt2_state.ser_sbt_buf)
	{
		struct xgpu_vulkan_range sbt_stage;
		uint32_t block_bytes = SER_SBT_SLOTS * lt2_state.ser_hit_stride;
		uint32_t blocks_n = (lt2_state.ser_bsp_mesh < SER_HIT_MESHES) ? 2u : 1u;
		uint8_t *dst_stage = xgpu_vulkan_upload(blocks_n * block_bytes, 16u, &sbt_stage);

		if (dst_stage)
		{
			VkBufferCopy sbt_copies[2];
			uint32_t ci = 0;
			const uint8_t *slot1_model = ser_split_sbt_ready ? ser_model_diff_handle : lt2_state.ser_model_handle;
			const uint8_t *slot1_bsp = ser_split_sbt_ready ? ser_bsp_diff_handle : lt2_state.ser_bsp_handle;
			const uint8_t *slot2_model = ser_b2_sbt_ready ? ser_model_b2_handle : lt2_state.ser_model_handle;
			const uint8_t *slot2_bsp = ser_b2_sbt_ready ? ser_bsp_b2_handle : lt2_state.ser_bsp_handle;

			memset(dst_stage, 0, blocks_n * block_bytes);
			if (lt2_state.ser_bsp_mesh < SER_HIT_MESHES)
			{
				uint8_t *blk = dst_stage + ci * block_bytes;
				uint32_t old_mesh = lt2_state.ser_bsp_mesh;
				memcpy(blk + 0u * lt2_state.ser_hit_stride, lt2_state.ser_model_handle, lt2_state.ser_handle_size);
				memcpy(blk + 0u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &old_mesh, sizeof(uint32_t));
				memcpy(blk + 1u * lt2_state.ser_hit_stride, slot1_model, lt2_state.ser_handle_size);
				memcpy(blk + 1u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &old_mesh, sizeof(uint32_t));
				memcpy(blk + 2u * lt2_state.ser_hit_stride, slot2_model, lt2_state.ser_handle_size);
				memcpy(blk + 2u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &old_mesh, sizeof(uint32_t));
				memcpy(blk + 3u * lt2_state.ser_hit_stride, slot2_model, lt2_state.ser_handle_size);
				memcpy(blk + 3u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &old_mesh, sizeof(uint32_t));
				sbt_copies[ci].srcOffset = sbt_stage.offset + ci * block_bytes;
				sbt_copies[ci].dstOffset = lt2_state.ser_hit_offset + (old_mesh * SER_SBT_SLOTS) * lt2_state.ser_hit_stride;
				sbt_copies[ci].size = block_bytes;
				ci++;
			}
			{
				uint8_t *blk = dst_stage + ci * block_bytes;
				memcpy(blk + 0u * lt2_state.ser_hit_stride, lt2_state.ser_bsp_handle, lt2_state.ser_handle_size);
				memcpy(blk + 0u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &bsp_mesh, sizeof(uint32_t));
				memcpy(blk + 1u * lt2_state.ser_hit_stride, slot1_bsp, lt2_state.ser_handle_size);
				memcpy(blk + 1u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &bsp_mesh, sizeof(uint32_t));
				memcpy(blk + 2u * lt2_state.ser_hit_stride, slot2_bsp, lt2_state.ser_handle_size);
				memcpy(blk + 2u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &bsp_mesh, sizeof(uint32_t));
				memcpy(blk + 3u * lt2_state.ser_hit_stride, slot2_bsp, lt2_state.ser_handle_size);
				memcpy(blk + 3u * lt2_state.ser_hit_stride + lt2_state.ser_handle_size, &bsp_mesh, sizeof(uint32_t));
				sbt_copies[ci].srcOffset = sbt_stage.offset + ci * block_bytes;
				sbt_copies[ci].dstOffset = lt2_state.ser_hit_offset + (bsp_mesh * SER_SBT_SLOTS) * lt2_state.ser_hit_stride;
				sbt_copies[ci].size = block_bytes;
				ci++;
			}
			lt2_state.vkCmdCopyBuffer(commands, sbt_stage.buffer, lt2_state.ser_sbt_buf, ci, sbt_copies);
			lt2_state.ser_bsp_mesh = bsp_mesh;
			return 1;
		}
	}
	return 0;
}

static int lt2_ser_reflect_sync_bsp_sbt(VkCommandBuffer commands, const struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t bsp_mesh = (frame->common && xgpu_vulkan_lt2_bake_lattice())
		? (frame->common->lane[LT2_LANE_STILL][2] & (SER_HIT_MESHES - 1u)) : UINT32_MAX;

	if (bsp_mesh < SER_HIT_MESHES && bsp_mesh != ser_reflect_bsp_mesh && ser_reflect_sbt_buf)
	{
		struct xgpu_vulkan_range sbt_stage;
		uint32_t copies_n = (ser_reflect_bsp_mesh < SER_HIT_MESHES) ? 2u : 1u;
		uint8_t *dst_stage = xgpu_vulkan_upload(copies_n * lt2_state.ser_handle_size, 16u, &sbt_stage);

		if (dst_stage)
		{
			VkBufferCopy sbt_copies[2];
			uint32_t ci = 0;

			if (ser_reflect_bsp_mesh < SER_HIT_MESHES)
			{
				memcpy(dst_stage + ci * lt2_state.ser_handle_size, ser_reflect_model_handle, lt2_state.ser_handle_size);
				sbt_copies[ci].srcOffset = sbt_stage.offset + ci * lt2_state.ser_handle_size;
				sbt_copies[ci].dstOffset = ser_reflect_hit_offset +
					(ser_reflect_bsp_mesh * SER_SBT_SLOTS) * lt2_state.ser_hit_stride;
				sbt_copies[ci].size = lt2_state.ser_handle_size;
				ci++;
			}
			memcpy(dst_stage + ci * lt2_state.ser_handle_size, ser_reflect_bsp_handle, lt2_state.ser_handle_size);
			sbt_copies[ci].srcOffset = sbt_stage.offset + ci * lt2_state.ser_handle_size;
			sbt_copies[ci].dstOffset = ser_reflect_hit_offset + (bsp_mesh * SER_SBT_SLOTS) * lt2_state.ser_hit_stride;
			sbt_copies[ci].size = lt2_state.ser_handle_size;
			ci++;
			lt2_state.vkCmdCopyBuffer(commands, sbt_stage.buffer, ser_reflect_sbt_buf, ci, sbt_copies);
			ser_reflect_bsp_mesh = bsp_mesh;
			return 1;
		}
	}
	return 0;
}
#endif

int pt_ser_dispatch_bounce(struct xgpu_vulkan_lt2_frame *frame, int counts_slot,
	uint32_t count_word, const void *own, size_t own_bytes)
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
	struct pt_wf_args ser_own;
	const void *push_own = own;
	uint32_t dynamic;
	int use_inline = 0, sbt_synced = 0;

	if (!internal || !pt_wf_ser_ensure() || counts_slot < 0 || counts_slot >= LT2_BUFFERS ||
		own_bytes > LT2_OWN_BYTES)
		return 0;
	counts_buf = internal->buffers[counts_slot];
	if (!counts_buf || !(counts_handle = xgpu_vulkan_buffer_handle(counts_buf)))
		return 0;
	if (internal->uniforms_ok && !lt2_core_ensure_uniforms(frame))
		return 0;
	sets[0] = lt2_core_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
		return 0;
	if (own && own_bytes == sizeof(ser_own))
	{
		memcpy(&ser_own, own, sizeof(ser_own));
		if (ser_split_sbt_ready)
			ser_own.read[3] |= WF_READ_FLAG_SER_SPLIT_SBT;
		if (ser_no_inline_mb_on)
			ser_own.read[3] |= WF_READ_FLAG_SER_NO_INLINE_MB;
		if (ser_b2_sbt_ready)
			ser_own.read[3] |= WF_READ_FLAG_SER_B2_SBT;
		use_inline = ((ser_own.read[3] & WF_READ_FLAG_SER_INLINE_RAYGEN) != 0) &&
			ser_inline_rgen_ready && ser_vkCmdTraceRaysKHR != NULL;
		push_own = &ser_own;
	}
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "lt2_pt_ser_bounce.rgen";
	sbt_synced = lt2_ser_sync_bsp_sbt(commands, frame);
	xgpu_vulkan_lt2_effects_used(frame->effects);
	if (use_inline)
	{
		uint32_t rect_w = frame->rectangle[2] > frame->rectangle[0]
			? (uint32_t)(frame->rectangle[2] - frame->rectangle[0]) : 0u;
		uint32_t rect_h = frame->rectangle[3] > frame->rectangle[1]
			? (uint32_t)(frame->rectangle[3] - frame->rectangle[1]) : 0u;

		if (!rect_w || !rect_h)
			return 1;
		if (sbt_synced)
		{
			memset(&mb, 0, sizeof(mb));
			mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			lt2_state.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR, 0, 1, &mb, 0, NULL, 0, NULL);
		}
		dynamic = (uint32_t)internal->uniforms.offset;
		memset(&empty_sbt, 0, sizeof(empty_sbt));
		xgpu_vulkan_work_timed(commands, "lt2_pt_ser_bounce.rgen", 0);
		lt2_state.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2_state.ser_pipeline);
		lt2_state.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2_state.pipeline_layout,
			0, 2, sets, 1, &dynamic);
		if (push_own && own_bytes)
			lt2_state.vkCmdPushConstants(commands, lt2_state.pipeline_layout, lt2_state.push_stages, 0, (uint32_t)own_bytes, push_own);
		ser_vkCmdTraceRaysKHR(commands, &ser_inline_rgen_sbt, &lt2_state.ser_miss_sbt, &lt2_state.ser_hit_sbt, &empty_sbt,
			rect_w, rect_h, 1u);
		xgpu_vulkan_work_timed(commands, NULL, 1);
		lt2_state.bound_valid = 0;
		lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
		lt2_state.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
		lt2_core_hazard_mark_all_dirty();
		return 1;
	}
	copy.srcOffset = (VkDeviceSize)count_word * 4u;
	copy.dstOffset = 0;
	copy.size = 4;
	lt2_state.vkCmdCopyBuffer(commands, counts_handle, lt2_state.ser_indirect_buf, 1, &copy);
	memset(&mb, 0, sizeof(mb));
	mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
	lt2_state.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		0, 1, &mb, 0, NULL, 0, NULL);
	dynamic = (uint32_t)internal->uniforms.offset;
	memset(&empty_sbt, 0, sizeof(empty_sbt));
	xgpu_vulkan_work_timed(commands, "lt2_pt_ser_bounce.rgen", 0);
	lt2_state.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2_state.ser_pipeline);
	lt2_state.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2_state.pipeline_layout,
		0, 2, sets, 1, &dynamic);
	if (push_own && own_bytes)
		lt2_state.vkCmdPushConstants(commands, lt2_state.pipeline_layout, lt2_state.push_stages, 0, (uint32_t)own_bytes, push_own);
	lt2_state.vkCmdTraceRaysIndirectKHR(commands, &lt2_state.ser_rgen_sbt, &lt2_state.ser_miss_sbt, &lt2_state.ser_hit_sbt, &empty_sbt,
		lt2_state.ser_indirect_addr);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	lt2_state.bound_valid = 0;
	lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
	lt2_state.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
	lt2_core_hazard_mark_all_dirty();
	return 1;
#else
	(void)frame;
	(void)counts_slot;
	(void)count_word;
	(void)own;
	(void)own_bytes;
	return 0;
#endif
}

/* Wave 15B: Unified Hardware SER Water Reflections (lt2_pt_ser_water.rgen) sharing
 * lt2.ser_pipeline's compiled Hit/Miss groups, 4096-entry Hit SBT, Canonical PBR .rchit,
 * direct sun + changing lights + Light BVH/ReGIR, and read-only SHaRC multi-bounce GI. */
int xgpu_vulkan_lt2_ser_water_ready(void)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	return lt2_pt.wf_ran_this_frame && lt2_pt.wf_counts && pt_wf_ser_ensure() && ser_water_ready &&
		ser_vkCmdTraceRaysKHR != NULL;
#else
	return 0;
#endif
}

int xgpu_vulkan_lt2_ser_glass_ready(void)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	return lt2_pt.wf_ran_this_frame && lt2_pt.wf_counts && pt_wf_ser_ensure() && ser_glass_ready &&
		ser_vkCmdTraceRaysKHR != NULL;
#else
	return 0;
#endif
}

int xgpu_vulkan_lt2_ser_water_dispatch(struct xgpu_vulkan_lt2_frame *frame,
	const int32_t (*rectangles)[4], uint32_t rectangle_count,
	uint32_t block, int clear_layer, int has_wakes, int has_rain)
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	struct pt_ser_reflect_saved saved;
	struct xgpu_vulkan_buffer *regir_buf = NULL;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkStridedDeviceAddressRegionKHR empty_sbt;
	uint32_t own[16];
	uint32_t dynamic, r, dispatched = 0, wf_flags = 0u;
	int use_sharc = 0, use_lamp_grid = 0;

	if (!internal || !rectangles || !rectangle_count || !lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts ||
		!pt_wf_ser_ensure() || !ser_reflect_pipeline || !ser_water_ready || !ser_vkCmdTraceRaysKHR)
		return 0;
	if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
		xgpu_vulkan_lt2_air_async_wait();
	if (!block)
		block = 1u;
	if (block > 16u)
		block = 16u;

	pt_ser_reflect_save_and_bind(frame, &saved, &use_sharc, &use_lamp_grid, &regir_buf);

	if (internal->uniforms_ok && !lt2_core_ensure_uniforms(frame))
	{
		pt_ser_reflect_restore_buffers(frame, &saved);
		return 0;
	}
	sets[0] = lt2_core_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		pt_ser_reflect_restore_buffers(frame, &saved);
		return 0;
	}
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "lt2_pt_ser_water.rgen";
	if (lt2_ser_reflect_sync_bsp_sbt(commands, frame))
	{
		VkMemoryBarrier mb;

		memset(&mb, 0, sizeof(mb));
		mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		lt2_state.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR, 0, 1, &mb, 0, NULL, 0, NULL);
	}
	xgpu_vulkan_lt2_effects_used(frame->effects);

	/* WF_FLAG_PLAYABLE (1) | WF_FLAG_SHARC (32) | WF_FLAG_LAMP_GRID (128) |
	 * WF_FLAG_LIGHT_CDF (4096) | WF_FLAG_AREA_MRP (1<<29) | WF_FLAG_SECONDARY_REGIR (1<<31). */
	wf_flags = 1u | (use_sharc ? 32u : 0u) | (use_lamp_grid ? 128u : 0u) |
		(lt2_pt.light_cdf_on ? 4096u : 0u) | (1u << 29u) |
		((lt2_pt.secondary_regir_on && regir_buf) ? WF_FLAG_SECONDARY_REGIR : 0u);
	memset(own, 0, sizeof(own));
	own[0] = (uint32_t)xgpu_vulkan_frame_number();
	own[1] = (clear_layer ? 1u : 0u) | (has_wakes ? 2u : 0u) | (has_rain ? 4u : 0u);
	own[2] = block;
	own[3] = wf_flags;

	dynamic = (uint32_t)internal->uniforms.offset;
	memset(&empty_sbt, 0, sizeof(empty_sbt));
	lt2_state.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, ser_reflect_pipeline);
	lt2_state.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2_state.pipeline_layout,
		0, 2, sets, 1, &dynamic);
	for (r = 0; r < rectangle_count; r++)
	{
		const int32_t *rect = rectangles[r];
		uint32_t w_blocks, h_blocks;

		if (rect[2] <= rect[0] || rect[3] <= rect[1])
			continue;
		memcpy(&own[4], rect, 4u * sizeof(int32_t));
		w_blocks = ((uint32_t)(rect[2] - rect[0]) + block - 1u) / block;
		h_blocks = ((uint32_t)(rect[3] - rect[1]) + block - 1u) / block;
		xgpu_vulkan_work_timed(commands, "lt2_pt_ser_water.rgen", 0);
		lt2_state.vkCmdPushConstants(commands, lt2_state.pipeline_layout, lt2_state.push_stages, 0, (uint32_t)sizeof(own), own);
		ser_vkCmdTraceRaysKHR(commands, &ser_water_rgen_sbt, &ser_reflect_miss_sbt, &ser_reflect_hit_sbt, &empty_sbt,
			w_blocks, h_blocks, 1u);
		xgpu_vulkan_work_timed(commands, NULL, 1);
		dispatched++;
	}
	if (dispatched)
	{
		lt2_state.bound_valid = 0;
		lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
		lt2_state.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
		lt2_core_hazard_mark_all_dirty();
	}
	pt_ser_reflect_restore_buffers(frame, &saved);
	return dispatched > 0u;
#else
	(void)frame;
	(void)rectangles;
	(void)rectangle_count;
	(void)block;
	(void)clear_layer;
	(void)has_wakes;
	(void)has_rain;
	return 0;
#endif
}

/* Wave 17A: Unified Hardware SER RT Glass (lt2_pt_ser_glass.rgen, Stage 6 / Group 5) sharing
 * lt2.ser_pipeline's compiled Hit/Miss groups, 4096-entry Hit SBT, Canonical PBR .rchit,
 * direct sun + changing lights + Light BVH/ReGIR, and read-only SHaRC multi-bounce GI.
 * Supports both forward shader_transparent_glass (Mode A) and breakable RT glass panes (Mode B). */
int xgpu_vulkan_lt2_ser_glass_dispatch(struct xgpu_vulkan_lt2_frame *frame,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4],
	uint32_t block, int clear_layer, int own_glass, int anchored, int allow_direct_lights,
	int is_traced, int temporal_out, int pt_mode, const float jitter_ndc[2])
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	struct pt_ser_reflect_saved saved;
	struct xgpu_vulkan_buffer *regir_buf = NULL;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkStridedDeviceAddressRegionKHR empty_sbt;
	uint32_t own[16];
	uint32_t dynamic, r, dispatched = 0, wf_flags = 0u, gflags = 0u;
	int use_sharc = 0, use_lamp_grid = 0;

	if (!internal || !rectangles || !rectangle_count || !lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts ||
		!pt_wf_ser_ensure() || !ser_reflect_pipeline || !ser_glass_ready || !ser_vkCmdTraceRaysKHR)
		return 0;
	if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
		xgpu_vulkan_lt2_air_async_wait();
	if (is_traced || temporal_out)
		block = 2u;
	else if (!block)
		block = 1u;
	else if (block > 4u)
		block = 4u;

	pt_ser_reflect_save_and_bind(frame, &saved, &use_sharc, &use_lamp_grid, &regir_buf);

	if (internal->uniforms_ok && !lt2_core_ensure_uniforms(frame))
	{
		pt_ser_reflect_restore_buffers(frame, &saved);
		return 0;
	}
	sets[0] = lt2_core_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		pt_ser_reflect_restore_buffers(frame, &saved);
		return 0;
	}
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "lt2_pt_ser_glass.rgen";
	if (lt2_ser_reflect_sync_bsp_sbt(commands, frame))
	{
		VkMemoryBarrier mb;

		memset(&mb, 0, sizeof(mb));
		mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		lt2_state.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR, 0, 1, &mb, 0, NULL, 0, NULL);
	}
	xgpu_vulkan_lt2_effects_used(frame->effects);

	wf_flags = 1u | (use_sharc ? 32u : 0u) | (use_lamp_grid ? 128u : 0u) |
		(lt2_pt.light_cdf_on ? 4096u : 0u) | (1u << 29u) |
		((lt2_pt.secondary_regir_on && regir_buf) ? WF_FLAG_SECONDARY_REGIR : 0u);
	gflags = (clear_layer ? 1u : 0u) | (own_glass ? 2u : 0u) | (anchored ? 4u : 0u) |
		(allow_direct_lights ? 8u : 0u) | (is_traced ? 16u : 0u) |
		(temporal_out ? 32u : 0u) |
		(((uint32_t)(pt_mode & 0xF)) << 8u);
	memset(own, 0, sizeof(own));
	own[0] = (uint32_t)xgpu_vulkan_frame_number();
	own[1] = gflags;
	own[2] = block;
	own[3] = wf_flags;
	if (viewport)
		memcpy(&own[8], viewport, 4u * sizeof(int32_t));
	if (jitter_ndc)
	{
		memcpy(&own[12], &jitter_ndc[0], sizeof(float));
		memcpy(&own[13], &jitter_ndc[1], sizeof(float));
	}

	dynamic = (uint32_t)internal->uniforms.offset;
	memset(&empty_sbt, 0, sizeof(empty_sbt));
	lt2_state.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, ser_reflect_pipeline);
	lt2_state.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, lt2_state.pipeline_layout,
		0, 2, sets, 1, &dynamic);
	for (r = 0; r < rectangle_count; r++)
	{
		const int32_t *rect = rectangles[r];
		uint32_t w_blocks, h_blocks;

		if (rect[2] <= rect[0] || rect[3] <= rect[1])
			continue;
		memcpy(&own[4], rect, 4u * sizeof(int32_t));
		if (temporal_out)
		{
			int32_t qmin_x = rect[0] >> 1;
			int32_t qmin_y = rect[1] >> 1;
			int32_t qmax_x = (rect[2] + 1) >> 1;
			int32_t qmax_y = (rect[3] + 1) >> 1;

			w_blocks = (uint32_t)(qmax_x - qmin_x);
			h_blocks = (uint32_t)(qmax_y - qmin_y);
		}
		else
		{
			w_blocks = ((uint32_t)(rect[2] - rect[0]) + block - 1u) / block;
			h_blocks = ((uint32_t)(rect[3] - rect[1]) + block - 1u) / block;
		}
		xgpu_vulkan_work_timed(commands, "lt2_pt_ser_glass.rgen", 0);
		lt2_state.vkCmdPushConstants(commands, lt2_state.pipeline_layout, lt2_state.push_stages, 0, (uint32_t)sizeof(own), own);
		ser_vkCmdTraceRaysKHR(commands, &ser_glass_rgen_sbt, &ser_reflect_miss_sbt, &ser_reflect_hit_sbt, &empty_sbt,
			w_blocks, h_blocks, 1u);
		xgpu_vulkan_work_timed(commands, NULL, 1);
		dispatched++;
	}
	if (dispatched)
	{
		lt2_state.bound_valid = 0;
		lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
		lt2_state.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
		lt2_core_hazard_mark_all_dirty();
	}
	pt_ser_reflect_restore_buffers(frame, &saved);
	return dispatched > 0u;
#else
	(void)frame;
	(void)rectangles;
	(void)rectangle_count;
	(void)viewport;
	(void)block;
	(void)clear_layer;
	(void)own_glass;
	(void)anchored;
	(void)allow_direct_lights;
	(void)is_traced;
	(void)temporal_out;
	(void)pt_mode;
	(void)jitter_ndc;
	return 0;
#endif
}
