/*
PT_WAVEFRONT.C

Live Wavefront Path Tracing & Hardware SER Orchestration:
  - PT-native G-buffer diagnostic view readback (pt_view_half_to_float,
    xgpu_vulkan_lt2_pt_native_view_read) and model reflection cube roughness (pt_wf_model_cubes)
  - Hardware SER 2-bounce GI pipeline, 4096-entry Hit SBT, and indirect dispatch
    (pt_wf_ser_ensure, lt2_dispatch_ser_bounce, xgpu_vulkan_lt2_ser_water_*,
    xgpu_vulkan_lt2_ser_glass_*)
  - Temporal continuity helpers for secondary feedback and ReSTIR DI/GI/Glossy
    (pt_feedback_*, pt_frame_continues, pt_di_*)
  - Wavefront persistent image allocation & half-res/checker/quad/RR target wiring
    (pt_wf_use_half_res_buf, pt_wf_ensure_images)
  - Non-blocking debug probe & sun-visibility ring readbacks (pt_probe_read,
    pt_sun_vis_poll, pt_sun_vis_capture)
  - Main Wavefront PT scheduler: Lamp Grid/BVH, SHaRC, ReGIR + Cluster PVS/vis feedback,
    ReSTIR DI/GI/Glossy, SER/compute bounce, fused resolve & RR compose (pt_wf_trace)
*/

#include "pt_internal.h"
#include "pt_config.h"
#include "pt_registry.h"
#include "pt_cluster_pvs.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_loading.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_rt.h"
#include "host.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float pt_view_half_to_float(uint16_t h)
{
	int sign = (h >> 15) & 1;
	int exp = (h >> 10) & 31;
	int frac = h & 1023;
	float v;

	if (exp == 0)
		v = ldexpf((float)frac, -24);
	else if (exp == 31)
		return 0.0f;
	else
		v = ldexpf((float)(1024 + frac), exp - 25);
	return sign ? -v : v;
}

/* Decode halo_replay material diagnostic views (3..8) directly from PT-native G-buffer
(DI_SURF + PT_MAT + albedo + emission), eliminating any need for HALO_PT_NATIVE_GBUF=0. */
int xgpu_vulkan_lt2_pt_native_view_read(int which, float **values, uint32_t *width, uint32_t *height)
{
	struct xgpu_vulkan_image *image;
	uint32_t *surf = NULL, *mat = NULL, *words = NULL;
	uint16_t *halves = NULL;
	size_t i, count;

	*values = NULL;
	if (which < 3 || which > 8 || !xgpu_vulkan_lt2_pt_native_gbuffer())
		return 0;
	if (which == 6 || which == 8)
	{
		int format;

		image = which == 6 ? lt2_pt_native_view.albedo : lt2_pt_native_view.emission;
		if (!image)
			return 0;
		*width = xgpu_vulkan_image_description(image)->width;
		*height = xgpu_vulkan_image_description(image)->height;
		count = (size_t)*width * *height;
		format = xgpu_vulkan_image_description(image)->format;
		if (format == XGPU_VULKAN_FORMAT_RGBA16F)
		{
			if (xgpu_vulkan_read_halves(image, 0, &halves) != 1)
				return 0;
		}
		else if (format == XGPU_VULKAN_FORMAT_RGB10A2 || format == XGPU_VULKAN_FORMAT_RGBA8 ||
			format == XGPU_VULKAN_FORMAT_R11G11B10F)
		{
			words = malloc(count * sizeof(*words));
			if (!words || !xgpu_vulkan_read_pixels(image, 0, words, *width * 4, 0))
			{
				free(words);
				return 0;
			}
		}
		else
			return 0;
		*values = calloc(count, 4 * sizeof(float));
		if (*values)
			for (i = 0; i < count; i++)
			{
				float *out = *values + i * 4;

				if (halves)
				{
					int j;
					for (j = 0; j < 4; j++)
						out[j] = pt_view_half_to_float(halves[i * 4 + j]);
				}
				else if (format == XGPU_VULKAN_FORMAT_R11G11B10F)
				{
					uint32_t v = words[i];
					out[0] = pt_view_half_to_float((uint16_t)((v & 2047u) << 4));
					out[1] = pt_view_half_to_float((uint16_t)(((v >> 11) & 2047u) << 4));
					out[2] = pt_view_half_to_float((uint16_t)((v >> 22) << 5));
				}
				else
				{
					uint32_t v = words[i];
					int bits = format == XGPU_VULKAN_FORMAT_RGBA8 ? 8 : 10;
					uint32_t mask = (1u << bits) - 1u;
					int j;

					for (j = 0; j < 3; j++)
						out[j] = (float)((v >> (bits * j)) & mask) / mask;
					out[3] = (float)(v >> (bits * 3)) / (0xffffffffu >> (bits * 3));
				}
			}
		free(words);
		free(halves);
		return *values != NULL;
	}
	if (!lt2_pt_native_view.surf)
		return 0;
	*width = xgpu_vulkan_image_description(lt2_pt_native_view.surf)->width;
	*height = xgpu_vulkan_image_description(lt2_pt_native_view.surf)->height;
	count = (size_t)*width * *height;
	if (xgpu_vulkan_read_words(lt2_pt_native_view.surf, 0, &surf) != 1)
		return 0;
	if (which != 5 && lt2_pt_native_view.mat &&
		xgpu_vulkan_image_description(lt2_pt_native_view.mat)->width == *width &&
		xgpu_vulkan_image_description(lt2_pt_native_view.mat)->height == *height)
		(void)xgpu_vulkan_read_words(lt2_pt_native_view.mat, 0, &mat);
	*values = calloc(count, 4 * sizeof(float));
	if (*values)
		for (i = 0; i < count; i++)
		{
			float *out = *values + i * 4;
			uint32_t sx = surf[i * 4 + 0], sy = surf[i * 4 + 1], sz = surf[i * 4 + 2];

			if (which == 5)
			{
				out[0] = (float)(int16_t)sx / 32767.0f;
				out[1] = (float)(int16_t)(sx >> 16) / 32767.0f;
				memcpy(out + 2, &sz, sizeof(float));
			}
			else if (sz == 0u)
				continue;
			else if (which == 3)
			{
				int has_mat = (sy & 0x20u) != 0u && mat != NULL;

				out[0] = (float)(sy & 0x1Fu);
				out[1] = (float)((sy >> 7u) & 0xFFu) / 255.0f;
				if (has_mat)
				{
					float m = (float)(mat[i * 4 + 2] & 1023u) / 1023.0f;
					out[2] = m * m;
				}
				else
					out[2] = -1.0f;
				out[3] = (sy & 0x40u) ? 1.0f : 0.0f;
			}
			else if (which == 4)
			{
				if ((sy & 0x20u) != 0u && mat != NULL)
				{
					out[0] = (float)(int16_t)mat[i * 4] / 32767.0f;
					out[1] = (float)(int16_t)(mat[i * 4] >> 16) / 32767.0f;
				}
				else
				{
					int8_t bx = (int8_t)((sy >> 16u) & 0xFFu);
					int8_t by = (int8_t)((sy >> 24u) & 0xFFu);

					out[0] = bx < -127 ? -1.0f : (float)bx / 127.0f;
					out[1] = by < -127 ? -1.0f : (float)by / 127.0f;
				}
			}
			else if (which == 7 && (sy & 0x20u) != 0u && mat != NULL)
			{
				uint32_t f0w = mat[i * 4 + 1];
				float r = (float)(f0w & 1023u) / 1023.0f;
				float g = (float)((f0w >> 10u) & 1023u) / 1023.0f;
				float b = (float)((f0w >> 20u) & 1023u) / 1023.0f;

				out[0] = r * r;
				out[1] = g * g;
				out[2] = b * b;
				out[3] = (out[0] > 0.0f || out[1] > 0.0f || out[2] > 0.0f) ? 1.0f : 0.0f;
			}
		}
	free(surf);
	free(mat);
	return *values != NULL;
}

/* The model shaders give reflecting guns and scenery a mirror lookup into a
painted cube. Measure each cube's angular blur once when its image arrives,
independently of the lightmap bake. The path evaluates the actual scene with
this roughness at both primary and indirect hits. */
int pt_wf_model_cubes(struct xgpu_vulkan_lt2_frame *frame)
{
	const int buffer = LT2_BUFFER_OWN_REFLECT + 1;
	int written = LT2_WRITES_BUFFER(buffer);
	const uint32_t groups[3] = { 1, 1, 1 };
	uint32_t slot;

	if (!lt2_pt.cube_roughness)
	{
		lt2_pt.cube_roughness = xgpu_vulkan_lt2_buffer(2u * XGPU_WORLD_RT_TEXTURES * sizeof(uint32_t));
		if (!lt2_pt.cube_roughness)
			return 0;
		xgpu_vulkan_lt2_set_buffer(frame, buffer, lt2_pt.cube_roughness);
		xgpu_vulkan_lt2_fill(frame, buffer, 0, 2u * XGPU_WORLD_RT_TEXTURES * sizeof(uint32_t), 0);
		xgpu_vulkan_pt_cubes_set(lt2_pt.cube_roughness);
	}
	xgpu_vulkan_lt2_set_buffer(frame, buffer, lt2_pt.cube_roughness);
	for (slot = 1; slot < XGPU_WORLD_RT_TEXTURES; slot++)
	{
		uint64_t version = xgpu_vulkan_rt_cube_version(slot);
		uint32_t cube[4] = { slot, 1, 0, 0 };

		if (version == lt2_pt.cube_version[slot])
			continue;
		if (!version)
		{
			xgpu_vulkan_lt2_fill(frame, buffer, slot * sizeof(uint32_t), sizeof(uint32_t), 0);
			xgpu_vulkan_lt2_fill(frame, buffer, (XGPU_WORLD_RT_TEXTURES + slot) * sizeof(uint32_t), sizeof(uint32_t), 0);
		}
		else if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_cube_mean.comp", groups, cube, sizeof(cube), &written, 1))
			return 0;
		lt2_pt.cube_version[slot] = version;
	}
	return 1;
}

#define SER_HIT_MESHES 4096u
#define SER_SBT_SLOTS 4u
#define SER_OWN_FLAG_BOUNCE2          (1u << 28u)
#define SER_OWN_FLAG_SPEC_MULTIBOUNCE (1u << 30u)
#define WF_FLAG_SECONDARY_REGIR       (1u << 31u)
#define WF_READ_FLAG_RESTIR_PT        16
#define WF_READ_FLAG_SER_DI_UNIFIED   32
#define WF_READ_FLAG_SER_SPLIT_SBT    64
#define WF_READ_FLAG_SER_NO_INLINE_MB 128
#define WF_READ_FLAG_SER_B2_SBT       256
#define WF_READ_FLAG_PT_STATS         512
#define PT_WF_STATS_OFFSET            (288u * 4u)
#define PT_WF_STATS_BYTES             (16u * 4u)

#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
static PFN_vkCmdTraceRaysKHR ser_vkCmdTraceRaysKHR;
static uint8_t ser_bsp_diff_handle[64], ser_model_diff_handle[64];
static uint8_t ser_bsp_b2_handle[64], ser_model_b2_handle[64];
static int ser_split_sbt_ready, ser_b2_sbt_ready, ser_no_inline_mb_on, ser_pipeline_di_unified;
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

static int lt2_ser_di_unified_ready(void)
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
	VkShaderModule m_rgen, m_miss, m_rahit, m_bsp, m_model,
		m_bsp_diff = VK_NULL_HANDLE, m_model_diff = VK_NULL_HANDLE,
		m_bsp_b2 = VK_NULL_HANDLE, m_model_b2 = VK_NULL_HANDLE;
	VkPipelineShaderStageCreateInfo stages[9];
	VkRayTracingShaderGroupCreateInfoKHR groups[8];
	VkRayTracingPipelineCreateInfoKHR info;
	VkSpecializationMapEntry spec_entry;
	VkSpecializationInfo spec_info;
	uint32_t spec_di_unified;
	uint32_t handle_size = 0, base_align = 0, handle_align = 0;
	uint32_t rgen_size, miss_size, hit_stride, hit_entries, hit_size, sbt_total, m;
	uint32_t stage_count, group_count, bsp_diff_group = 0u, model_diff_group = 0u,
		bsp_b2_group = 0u, model_b2_group = 0u;
	uint8_t handles[8 * 64];
	void *sbt_mapped = NULL, *ind_mapped = NULL;
	uint32_t init_cmd[4] = { 0u, 1u, 1u, 0u };
	const struct pt_config *cfg;
	int want_split_sbt, have_split_sbt = 0, have_b2_sbt = 0, bounce_omm = 0;

	if (lt2_state.ser_ready)
		return 1;
	if (lt2_state.ser_tried || !(lt2_state.push_stages & VK_SHADER_STAGE_RAYGEN_BIT_KHR) || !lt2_state.vkCreateRayTracingPipelinesKHR)
		return 0;
	lt2_state.ser_tried = 1;
	ser_split_sbt_ready = 0;
	ser_b2_sbt_ready = 0;
	ser_pipeline_di_unified = 0;
	cfg = pt_config_get();
	want_split_sbt = cfg->ser_split_sbt;
	ser_no_inline_mb_on = cfg->ser_no_inline_mb;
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
	if (want_split_sbt)
	{
		m_bsp_diff = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp_diff.rchit");
		m_model_diff = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model_diff.rchit");
		have_split_sbt = (m_bsp_diff != VK_NULL_HANDLE && m_model_diff != VK_NULL_HANDLE);
	}
	m_bsp_b2 = xgpu_vulkan_lt2_kernel("lt2_pt_ser_bsp_b2.rchit");
	m_model_b2 = xgpu_vulkan_lt2_kernel("lt2_pt_ser_model_b2.rchit");
	have_b2_sbt = (m_bsp_b2 != VK_NULL_HANDLE && m_model_b2 != VK_NULL_HANDLE);

	/* Specialize bounce.rgen on SER_SPEC_DI_UNIFIED so Phase 0 DI-vis is compiled out completely
	 * when standalone lt2_pt_wf_di_vis.comp is active (default). */
	spec_di_unified = lt2_pt.ser_di_unified_on ? 1u : 0u;
	spec_entry.constantID = 0u;
	spec_entry.offset = 0u;
	spec_entry.size = sizeof(spec_di_unified);
	spec_info.mapEntryCount = 1u;
	spec_info.pMapEntries = &spec_entry;
	spec_info.dataSize = sizeof(spec_di_unified);
	spec_info.pData = &spec_di_unified;

	/* Dedicated Lean Bounce RT Pipeline: ONLY bounce stages (no water/glass RayGen!). */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
	stages[0].module = m_rgen;
	stages[0].pName = "main";
	stages[0].pSpecializationInfo = &spec_info;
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
	stage_count = 5u;
	group_count = 4u;

	memset(groups, 0, sizeof(groups));
	for (m = 0; m < 8u; m++)
	{
		groups[m].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
		groups[m].generalShader = VK_SHADER_UNUSED_KHR;
		groups[m].closestHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].anyHitShader = VK_SHADER_UNUSED_KHR;
		groups[m].intersectionShader = VK_SHADER_UNUSED_KHR;
	}
	/* Group 0: Bounce RayGen; Group 1: Miss;
	 * Groups 2..3: Role 1 Bounce-1 Specular/Glossy BSP & Model HitGroups;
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
	if (have_split_sbt)
	{
		stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[stage_count].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
		stages[stage_count].module = m_bsp_diff;
		stages[stage_count].pName = "main";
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
	miss_size = (handle_size + base_align - 1u) & ~(base_align - 1u);
	hit_stride = ((handle_size + 4u) + handle_align - 1u) & ~(handle_align - 1u);
	hit_entries = SER_HIT_MESHES * SER_SBT_SLOTS;
	hit_size = hit_entries * hit_stride;
	sbt_total = rgen_size + miss_size + hit_size;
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
	/* Region 0: Bounce RayGen; Region 1: Miss */
	memcpy((uint8_t *)sbt_mapped, handles + 0u * handle_size, handle_size);
	memcpy((uint8_t *)sbt_mapped + rgen_size, handles + 1u * handle_size, handle_size);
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
	lt2_state.ser_hit_mapped = (uint8_t *)sbt_mapped + rgen_size + miss_size;
	lt2_state.ser_handle_size = handle_size;
	lt2_state.ser_hit_stride = hit_stride;
	lt2_state.ser_hit_offset = rgen_size + miss_size;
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
	lt2_state.ser_miss_sbt.deviceAddress = lt2_state.ser_sbt_addr + rgen_size;
	lt2_state.ser_miss_sbt.stride = miss_size;
	lt2_state.ser_miss_sbt.size = miss_size;
	lt2_state.ser_hit_sbt.deviceAddress = lt2_state.ser_sbt_addr + rgen_size + miss_size;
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
	/* Build separate Water & Glass Reflection RT pipeline so Water/Glass never bloat Bounce SER. */
	lt2_ser_reflect_ensure(handle_size, base_align, handle_align);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: Dedicated Lean Bounce SER pipeline active (3-role SBT: diff %s, b2 %s, hit stride %u, spec multi-bounce %s, full 2-bounce %s, SER DI unified %s, omm=%s; separate reflect pipeline: water %s, glass %s, omm=%s)",
		ser_split_sbt_ready ? "on" : "off", ser_b2_sbt_ready ? "on" : "off",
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

static int lt2_dispatch_ser_bounce(struct xgpu_vulkan_lt2_frame *frame, int counts_slot,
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
		push_own = &ser_own;
	}
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "lt2_pt_ser_bounce.rgen";
	(void)lt2_ser_sync_bsp_sbt(commands, frame);
	xgpu_vulkan_lt2_effects_used(frame->effects);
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
	struct xgpu_vulkan_buffer *saved_counts, *saved_sharc, *saved_lamps, *saved_lamp_grid, *saved_regir, *saved_hot_lamps;
	struct xgpu_vulkan_buffer *lamps, *lamp_bvh, *lamp_grid, *regir_buf;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkStridedDeviceAddressRegionKHR empty_sbt;
	uint32_t own[16];
	uint32_t dynamic, r, dispatched = 0, wf_flags = 0u;
	int use_sharc, use_lamp_grid;

	if (!internal || !rectangles || !rectangle_count || !lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts ||
		!pt_wf_ser_ensure() || !ser_reflect_pipeline || !ser_water_ready || !ser_vkCmdTraceRaysKHR)
		return 0;
	if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
		xgpu_vulkan_lt2_air_async_wait();
	if (!block)
		block = 1u;
	if (block > 16u)
		block = 16u;

	saved_counts = internal->buffers[LT2_BUFFER_OWN_DIRECT + 0];
	saved_sharc = internal->buffers[LT2_BUFFER_OWN_STILL + 0];
	saved_lamps = internal->buffers[LT2_BUFFER_OWN_STILL + 1];
	saved_lamp_grid = internal->buffers[LT2_BUFFER_OWN_MOVERS + 0];
	saved_regir = internal->buffers[LT2_BUFFER_OWN_VIS];
	saved_hot_lamps = internal->buffers[LT2_BUFFER_HOT_LAMPS];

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

	if (internal->uniforms_ok && !lt2_core_ensure_uniforms(frame))
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved_counts);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved_sharc);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved_lamps);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved_lamp_grid);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved_regir);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved_hot_lamps);
		return 0;
	}
	sets[0] = lt2_core_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved_counts);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved_sharc);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved_lamps);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved_lamp_grid);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved_regir);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved_hot_lamps);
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
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved_counts);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved_sharc);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved_lamps);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved_lamp_grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved_regir);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved_hot_lamps);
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
	int is_traced, int pt_mode, const float jitter_ndc[2])
{
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	struct lt2_internal *internal = frame ? frame->internal : NULL;
	struct xgpu_vulkan_buffer *saved_counts, *saved_sharc, *saved_lamps, *saved_lamp_grid, *saved_regir, *saved_hot_lamps;
	struct xgpu_vulkan_buffer *lamps, *lamp_bvh, *lamp_grid, *regir_buf;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkStridedDeviceAddressRegionKHR empty_sbt;
	uint32_t own[16];
	uint32_t dynamic, r, dispatched = 0, wf_flags = 0u, gflags = 0u;
	int use_sharc, use_lamp_grid;

	if (!internal || !rectangles || !rectangle_count || !lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts ||
		!pt_wf_ser_ensure() || !ser_reflect_pipeline || !ser_glass_ready || !ser_vkCmdTraceRaysKHR)
		return 0;
	if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
		xgpu_vulkan_lt2_air_async_wait();
	if (is_traced)
		block = 2u;
	else if (!block)
		block = 1u;
	else if (block > 4u)
		block = 4u;

	saved_counts = internal->buffers[LT2_BUFFER_OWN_DIRECT + 0];
	saved_sharc = internal->buffers[LT2_BUFFER_OWN_STILL + 0];
	saved_lamps = internal->buffers[LT2_BUFFER_OWN_STILL + 1];
	saved_lamp_grid = internal->buffers[LT2_BUFFER_OWN_MOVERS + 0];
	saved_regir = internal->buffers[LT2_BUFFER_OWN_VIS];
	saved_hot_lamps = internal->buffers[LT2_BUFFER_HOT_LAMPS];

	lamps = xgpu_vulkan_lt2_bake_lamps();
	lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();
	lamp_grid = lamp_bvh ? lamp_bvh : lt2_pt.lamp_grid;
	use_sharc = (lt2_pt.sharc_on && lt2_pt.sharc != NULL);
	use_lamp_grid = (lamp_grid != NULL);
	/* Avoid concurrent read of pt.regir while async regir_build is running on vk.async_queue. */
	regir_buf = (!lt2_pt.regir_async_pending && !lt2_pt.regir_async_in_flight && lt2_pt.regir_on && lt2_pt.regir) ? lt2_pt.regir : NULL;

	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, lt2_pt.wf_counts);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, use_sharc ? lt2_pt.sharc : NULL);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, lamps);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, lamp_grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, regir_buf);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS,
		(lt2_pt.hot_lamps_valid && lt2_pt.hot_lamps_src == lamps) ? lt2_pt.hot_lamps : NULL);

	if (internal->uniforms_ok && !lt2_core_ensure_uniforms(frame))
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved_counts);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved_sharc);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved_lamps);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved_lamp_grid);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved_regir);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved_hot_lamps);
		return 0;
	}
	sets[0] = lt2_core_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved_counts);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved_sharc);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved_lamps);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved_lamp_grid);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved_regir);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved_hot_lamps);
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
		w_blocks = ((uint32_t)(rect[2] - rect[0]) + block - 1u) / block;
		h_blocks = ((uint32_t)(rect[3] - rect[1]) + block - 1u) / block;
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
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT + 0, saved_counts);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 0, saved_sharc);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, saved_lamps);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, saved_lamp_grid);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, saved_regir);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, saved_hot_lamps);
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
	(void)pt_mode;
	(void)jitter_ndc;
	return 0;
#endif
}

static int pt_feedback_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	return lt2_pt.feedback_valid && generation && generation == lt2_pt.feedback_generation && !frame->cut &&
		number == lt2_pt.feedback_frame + 1 && lt2_pt.feedback_width == frame->full_width &&
		lt2_pt.feedback_height == frame->full_height && lt2_pt.feedback_scale == frame->scale &&
		!memcmp(lt2_pt.feedback_corners, frame->pass->corners, sizeof(lt2_pt.feedback_corners)) &&
		!memcmp(lt2_pt.feedback_corners, frame->pass->previous_corners, sizeof(lt2_pt.feedback_corners)) &&
		!memcmp(lt2_pt.feedback_camera, frame->pass->previous, sizeof(lt2_pt.feedback_camera));
}

static void pt_feedback_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	lt2_pt.feedback_frame = number;
	lt2_pt.feedback_generation = generation;
	lt2_pt.feedback_width = frame->full_width;
	lt2_pt.feedback_height = frame->full_height;
	lt2_pt.feedback_scale = frame->scale;
	memcpy(lt2_pt.feedback_corners, frame->pass->corners, sizeof(lt2_pt.feedback_corners));
	memcpy(lt2_pt.feedback_camera, frame->pass->camera, sizeof(lt2_pt.feedback_camera));
}

/* Each table is 65,536 buckets of four words (lt2_pt_secondary.glsl). */
#define PT_SECONDARY_BYTES (65536u * 4u * sizeof(uint32_t))

static int pt_frame_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number)
{
	return lt2_pt.di_valid && !frame->cut && number == lt2_pt.di_frame + 1 && lt2_pt.di_width == frame->full_width &&
		lt2_pt.di_height == frame->full_height && lt2_pt.di_scale == frame->scale &&
		!memcmp(lt2_pt.di_corners, frame->pass->corners, sizeof(lt2_pt.di_corners)) &&
		!memcmp(lt2_pt.di_corners, frame->pass->previous_corners, sizeof(lt2_pt.di_corners)) &&
		!memcmp(lt2_pt.di_camera, frame->pass->previous, sizeof(lt2_pt.di_camera));
}

static int pt_di_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	return pt_frame_continues(frame, number) && generation == lt2_pt.di_generation;
}

static void pt_di_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	lt2_pt.di_frame = number;
	lt2_pt.di_generation = generation;
	lt2_pt.di_width = frame->full_width;
	lt2_pt.di_height = frame->full_height;
	lt2_pt.di_scale = frame->scale;
	memcpy(lt2_pt.di_corners, frame->pass->corners, sizeof(lt2_pt.di_corners));
	memcpy(lt2_pt.di_camera, frame->pass->camera, sizeof(lt2_pt.di_camera));
}

int pt_wf_use_half_res_buf(const struct xgpu_vulkan_lt2_frame *frame, int rr)
{
	uint32_t rect_w, rect_h, spp, stripe_h;

	if (rr || !lt2_pt.fused_resolve_on || !lt2_pt.unified_di_on || lt2_photo_mode.active || lt2_pt.reference ||
		frame->scale != 1 || lt2_pt.probe_xy || (!lt2_pt.restir_gi_on && !lt2_pt.restir_spec_on))
		return 0;
	rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	if (!rect_w || !rect_h)
		return 0;
	spp = lt2_pt.samples ? (uint32_t)lt2_pt.samples : (lt2_pt.restir_spec_on ? 2u : 3u);
	stripe_h = lt2_core_wf_stripe_height(rect_w, rect_h, spp, lt2_pt.ray_sort_on,
		lt2_pt.wf_stripe_explicit ? lt2_pt.wf_stripe_rows : 0u, lt2_state.max_storage_buffer_range, lt2_state.local_vram);
	return stripe_h >= rect_h;
}

/* Wave 40A: Compact half-res material image (RG32_UINT, 8 B/px = 4.15 MB @ 1080p vs
 * 33.18 MB full-res WF_IMG_PT_MAT: 8x footprint shrink for L2/MALL-resident half_resolve). */
static struct xgpu_vulkan_image *wf_half_mat;

/* Ensure and bind all persistent wavefront PT images. Idempotent when called early in lt2_draw()
 * before the first compute dispatch opens lt2_section(), eliminating mid-frame section reopens. */
int pt_wf_ensure_images(struct xgpu_vulkan_lt2_frame *frame, int rr,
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
	int prev_idx = lt2_pt.di_parity, curr_idx = lt2_pt.di_parity ^ 1;
	int half_res = pt_wf_use_half_res_buf(frame, rr);
	struct xgpu_vulkan_capabilities caps;
	int rr_checker_di, checker_di, quad_di;
	uint32_t res_w, res_h, di_w, di_h;
	int fuse_rr = 0, use_gi = 0, use_spec = 0, k;

	xgpu_vulkan_capabilities(&caps);
	/* Step 1 quality-first DLSS-RR contract: disable 2x1 checkerboard DI by default on
	 * discrete RT GPUs (caps.pt_recommended) so DLSS 4.5 Transformer receives spatially
	 * independent full-res DI, sun shadows, and bounce rays matching full-res RR guides. */
	rr_checker_di = rr && lt2_pt.fused_resolve_on && lt2_pt.unified_di_on && lt2_pt.checker_di_on &&
		!lt2_photo_mode.active && !lt2_pt.reference && frame->scale == 1 && !lt2_pt.probe_xy &&
		xgpu_vulkan_lt2_pt_native_gbuffer() &&
		(lt2_pt.rr_checker_di_on > 0 || (lt2_pt.rr_checker_di_on < 0 && !caps.pt_recommended));
	checker_di = (half_res || rr_checker_di) && lt2_pt.checker_di_on;
	quad_di = half_res && checker_di && xgpu_vulkan_lt2_pt_native_gbuffer() &&
		(lt2_pt.quad_di_on > 0 || (lt2_pt.quad_di_on < 0 && !caps.pt_recommended));
	res_w = half_res ? (frame->width + 1u) / 2u : frame->width;
	res_h = half_res ? (frame->height + 1u) / 2u : frame->height;
	di_w = (checker_di || quad_di) ? (frame->width + 1u) / 2u : frame->width;
	di_h = quad_di ? (frame->height + 1u) / 2u : frame->height;

	if (lt2_pt.di_half_res != half_res)
	{
		lt2_pt.gi_valid = 0;
		lt2_pt.spec_valid = 0;
		lt2_pt.di_half_res = half_res;
	}
	if (lt2_pt.di_checker != checker_di || lt2_pt.di_quad != quad_di)
	{
		lt2_pt.di_valid = 0;
		lt2_pt.di_checker = checker_di;
		lt2_pt.di_quad = quad_di;
	}

	uint8_t di_res_fmt = XGPU_VULKAN_FORMAT_RG32_UINT;

	uint32_t half_w = (frame->width + 1u) / 2u;
	uint32_t half_h = (frame->height + 1u) / 2u;
	int need_gbuf_storage = xgpu_vulkan_lt2_rain_active() || xgpu_vulkan_lt2_primary_mode() > 0;
	for (k = 0; k < 2; k++)
	{
		lt2_pt.di_res[k] = xgpu_vulkan_lt2_image(lt2_pt.di_res[k], di_res_fmt, di_w, di_h);
		lt2_pt.di_surf[k] = lt2_core_pt_gbuf_image(lt2_pt.di_surf[k], frame->width, frame->height, 1, need_gbuf_storage);
		if (half_res)
			lt2_pt.half_surf[k] = xgpu_vulkan_lt2_image(lt2_pt.half_surf[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, half_w, half_h);
		if (!lt2_pt.di_res[k] || !lt2_pt.di_surf[k] || !xgpu_vulkan_image_storage(lt2_pt.di_res[k]) ||
			(need_gbuf_storage && !xgpu_vulkan_image_storage(lt2_pt.di_surf[k])) ||
			(half_res && (!lt2_pt.half_surf[k] || !xgpu_vulkan_image_storage(lt2_pt.half_surf[k]))))
			return 0;
	}
	lt2_pt.di_res_temp = xgpu_vulkan_lt2_image(lt2_pt.di_res_temp, di_res_fmt, di_w, di_h);
	lt2_pt.wf_mat = lt2_core_pt_gbuf_image(lt2_pt.wf_mat, frame->width, frame->height, 0, need_gbuf_storage);
	lt2_pt.wf_prim_rad = xgpu_vulkan_lt2_image(lt2_pt.wf_prim_rad, XGPU_VULKAN_FORMAT_RG32_UINT, di_w, di_h);
	if (!lt2_pt.di_res_temp || !lt2_pt.wf_mat || !lt2_pt.wf_prim_rad || !xgpu_vulkan_image_storage(lt2_pt.di_res_temp) ||
		(need_gbuf_storage && !xgpu_vulkan_image_storage(lt2_pt.wf_mat)) || !xgpu_vulkan_image_storage(lt2_pt.wf_prim_rad))
		return 0;
	xgpu_vulkan_lt2_set_image(frame, img_res_prev, lt2_pt.di_res[prev_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_res_curr, lt2_pt.di_res[curr_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_res_temp, lt2_pt.di_res_temp);
	xgpu_vulkan_lt2_set_image(frame, img_surf_prev, lt2_pt.di_surf[prev_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_surf_curr, lt2_pt.di_surf[curr_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_half_surf_prev, half_res ? lt2_pt.half_surf[prev_idx] : NULL);
	xgpu_vulkan_lt2_set_image(frame, img_half_surf_curr, half_res ? lt2_pt.half_surf[curr_idx] : NULL);
	xgpu_vulkan_lt2_set_image(frame, img_pt_mat, lt2_pt.wf_mat);
	xgpu_vulkan_lt2_set_image(frame, img_prim_rad, lt2_pt.wf_prim_rad);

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

			lt2_pt.rr_guides[k] = (k == 1 || k == 2) ?
				lt2_core_rr_target_image(lt2_pt.rr_guides[k], rr_fmt, frame->full_width, frame->full_height) :
				xgpu_vulkan_lt2_image(lt2_pt.rr_guides[k], rr_fmt, frame->full_width, frame->full_height);
			if (!lt2_pt.rr_guides[k] || !xgpu_vulkan_image_storage(lt2_pt.rr_guides[k]))
			{
				ok = 0;
				break;
			}
			xgpu_vulkan_lt2_set_image(frame, rr_slots[k], lt2_pt.rr_guides[k]);
		}
		for (k = 0; ok && k < 2; ++k)
		{
			lt2_pt.rr_distance[k] = xgpu_vulkan_lt2_image(lt2_pt.rr_distance[k], XGPU_VULKAN_FORMAT_R16F,
				frame->full_width, frame->full_height);
			if (!lt2_pt.rr_distance[k] || !xgpu_vulkan_image_storage(lt2_pt.rr_distance[k]))
				ok = 0;
		}
		if (ok)
		{
			lt2_pt.rr_depth = xgpu_vulkan_lt2_image(lt2_pt.rr_depth, XGPU_VULKAN_FORMAT_R32F,
				frame->full_width, frame->full_height);
			if (!lt2_pt.rr_depth || !xgpu_vulkan_image_storage(lt2_pt.rr_depth))
				ok = 0;
		}
		if (ok)
		{
			lt2_pt.rr_guides[3] = lt2_pt.rr_distance[curr_idx];
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_RR_DISTANCE, lt2_pt.rr_distance[curr_idx]);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_RR_DEPTH, lt2_pt.rr_depth);
		}
		fuse_rr = ok;
		if (fuse_rr)
		{
			lt2_pt.rr_pre_transp = xgpu_vulkan_lt2_image(lt2_pt.rr_pre_transp, XGPU_VULKAN_FORMAT_RGBA8,
				frame->full_width, frame->full_height);
			if (lt2_pt.rr_pre_transp && xgpu_vulkan_image_storage(lt2_pt.rr_pre_transp))
				xgpu_vulkan_lt2_set_image(frame, img_pre_transp, lt2_pt.rr_pre_transp);
			else
			{
				lt2_pt.rr_pre_transp = NULL;
				xgpu_vulkan_lt2_set_image(frame, img_pre_transp, NULL);
			}
		}
	}
	/* Trace and shade seed CURR in place. Combine reads only its own pixel
	before replacing that seed. PREV stays read-only until the frame ends. */
	if (half_res)
	{
		lt2_pt.wf_indirect_half = xgpu_vulkan_lt2_image(lt2_pt.wf_indirect_half, XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h);
		if (lt2_pt.wf_indirect_half && xgpu_vulkan_image_storage(lt2_pt.wf_indirect_half))
			xgpu_vulkan_lt2_set_image(frame, img_indirect_half, lt2_pt.wf_indirect_half);
		else
		{
			half_res = 0;
			res_w = frame->width;
			res_h = frame->height;
			lt2_pt.gi_valid = 0;
			lt2_pt.spec_valid = 0;
			lt2_pt.di_half_res = 0;
		}
	}
	if (half_res && lt2_pt.di_fused_on)
	{
		wf_half_mat = xgpu_vulkan_lt2_image(wf_half_mat, XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h);
		xgpu_vulkan_lt2_set_image(frame, WF_IMG_HALF_MAT,
			(wf_half_mat && xgpu_vulkan_image_storage(wf_half_mat)) ? wf_half_mat : NULL);
	}
	else
	{
		if (wf_half_mat)
		{
			xgpu_vulkan_lt2_image_free(wf_half_mat);
			wf_half_mat = NULL;
		}
		xgpu_vulkan_lt2_set_image(frame, WF_IMG_HALF_MAT, NULL);
	}
	if (lt2_pt.restir_gi_on && (!rr || lt2_pt.restir_gi_explicit || lt2_pt.restir_pt_explicit))
	{
		int gi_ok = 1;

		for (k = 0; gi_ok && k < 2; k++)
		{
			lt2_pt.gi_res_pos[k] = xgpu_vulkan_lt2_image(lt2_pt.gi_res_pos[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, res_w, res_h);
			if (!lt2_pt.gi_res_pos[k] || !xgpu_vulkan_image_storage(lt2_pt.gi_res_pos[k]))
				gi_ok = 0;
		}
		if (gi_ok)
		{
			xgpu_vulkan_lt2_set_image(frame, img_gi_res_pos_prev, lt2_pt.gi_res_pos[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_gi_res_pos_curr, lt2_pt.gi_res_pos[curr_idx]);
			use_gi = 1;
		}
		else
			lt2_pt.gi_valid = 0;
	}
	if (lt2_pt.restir_spec_on && (!rr || lt2_pt.restir_spec_explicit || lt2_pt.restir_pt_explicit))
	{
		int spec_ok = 1;

		for (k = 0; spec_ok && k < 2; k++)
		{
			lt2_pt.spec_res_pos[k] = xgpu_vulkan_lt2_image(lt2_pt.spec_res_pos[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, res_w, res_h);
			lt2_pt.spec_res_rad[k] = xgpu_vulkan_lt2_image(lt2_pt.spec_res_rad[k], XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h);
			if (!lt2_pt.spec_res_pos[k] || !lt2_pt.spec_res_rad[k] || !xgpu_vulkan_image_storage(lt2_pt.spec_res_pos[k]) ||
				!xgpu_vulkan_image_storage(lt2_pt.spec_res_rad[k]))
				spec_ok = 0;
		}
		if (spec_ok)
		{
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_prev, lt2_pt.spec_res_pos[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_rad_prev, lt2_pt.spec_res_rad[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_curr, lt2_pt.spec_res_pos[curr_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_rad_curr, lt2_pt.spec_res_rad[curr_idx]);
			use_spec = 1;
		}
		else
			lt2_pt.spec_valid = 0;
	}
	if (fuse_rr && !use_spec)
		xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_prev, lt2_pt.rr_distance[prev_idx]);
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

static int lt2_copy_range(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	uint32_t src_offset, struct xgpu_vulkan_buffer *to, uint32_t size)
{
	VkCommandBuffer commands;
	VkBufferCopy copy;

	if (!from || !to || !size || !lt2_core_make())
		return 0;
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "a stats copy";
	memset(&copy, 0, sizeof(copy));
	copy.srcOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(from) + src_offset;
	copy.dstOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(to);
	copy.size = size;
	lt2_state.vkCmdCopyBuffer(commands, xgpu_vulkan_buffer_handle(from), xgpu_vulkan_buffer_handle(to), 1, &copy);
	lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2_state.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	return 1;
}

/* HALO_PT_STATS=1 non-blocking 64-byte ring readback of WF_BUF_COUNTS[288..303]:
 * prints a crisp one-line per-frame average every 30 frames with zero GPU stalls. */
static void pt_stats_poll_and_capture(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	int k, avail = -1;

	for (k = 0; k < 4; ++k)
	{
		if (lt2_pt.stats_rb_serial[k] > done)
			continue;
		if (lt2_pt.stats_rb_serial[k] && lt2_pt.stats_rb[k])
		{
			const uint32_t *d = xgpu_vulkan_buffer_contents(lt2_pt.stats_rb[k]);

			if (d)
			{
				uint32_t i;

				for (i = 0; i < 16u; ++i)
					lt2_pt.stats_accum[i] += d[i];
				lt2_pt.stats_frame_count++;
				if (lt2_pt.stats_frame_count >= 30u)
				{
					double inv = 1.0 / (double)lt2_pt.stats_frame_count;
					double b1 = (double)lt2_pt.stats_accum[0] * inv;
					double inv_b1 = b1 > 0.0 ? (100.0 / b1) : 0.0;

					host_logf(HOST_LOG_INFO,
						"vulkan: pt_stats: b1=%.0f (sky=%.0f %.1f%% sharc=%.0f %.1f%% gsharc=%.0f %.1f%% back=%.0f) "
						"rchit(diff=%.0f spec=%.0f b2=%.0f) b2(sharc_only=%.0f glossy=%.0f) anyhit=%.0f (glass=%.0f)",
						b1,
						(double)lt2_pt.stats_accum[1] * inv, (double)lt2_pt.stats_accum[1] * inv * inv_b1,
						(double)lt2_pt.stats_accum[2] * inv, (double)lt2_pt.stats_accum[2] * inv * inv_b1,
						(double)lt2_pt.stats_accum[3] * inv, (double)lt2_pt.stats_accum[3] * inv * inv_b1,
						(double)lt2_pt.stats_accum[11] * inv,
						(double)lt2_pt.stats_accum[4] * inv, (double)lt2_pt.stats_accum[5] * inv,
						(double)lt2_pt.stats_accum[8] * inv,
						(double)lt2_pt.stats_accum[6] * inv, (double)lt2_pt.stats_accum[7] * inv,
						(double)lt2_pt.stats_accum[9] * inv, (double)lt2_pt.stats_accum[10] * inv);
					lt2_pt.stats_frame_count = 0u;
					memset(lt2_pt.stats_accum, 0, sizeof(lt2_pt.stats_accum));
				}
			}
			lt2_pt.stats_rb_serial[k] = 0;
		}
		if (avail < 0)
			avail = k;
	}
	if (avail < 0)
		return;
	if (!lt2_pt.stats_rb[avail])
		lt2_pt.stats_rb[avail] = xgpu_vulkan_buffer_create(PT_WF_STATS_BYTES);
	if (lt2_pt.stats_rb[avail] && lt2_copy_range(frame, lt2_pt.wf_counts, PT_WF_STATS_OFFSET, lt2_pt.stats_rb[avail], PT_WF_STATS_BYTES))
		lt2_pt.stats_rb_serial[avail] = xgpu_vulkan_serial();
}

static void pt_probe_read(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	uint32_t bytes = PT_WF_COUNT_BYTES + PT_WF_PROBE_BYTES;
	int k, available = -1;

	for (k = 0; k < 4; ++k)
	{
		if (lt2_pt.probe_serial[k] > done)
			continue;
		if (lt2_pt.probe_serial[k])
		{
			const uint32_t *data = xgpu_vulkan_buffer_contents(lt2_pt.probe[k]);

			if (data && data[PT_WF_COUNT_BYTES / 4] == 0x50545746u)
			{
				char line[PT_WF_PROBE_BYTES / 4 * 9 + 1];
				int at = 0;
				uint32_t i;

				for (i = PT_WF_COUNT_BYTES / 4; i < bytes / 4; ++i)
					at += snprintf(line + at, sizeof(line) - (size_t)at, " %08x", data[i]);
				host_logf(HOST_LOG_INFO, "vulkan: PT probe%s", line);
			}
			lt2_pt.probe_serial[k] = 0;
		}
		available = k;
	}
	if (available < 0)
		return;
	if (!lt2_pt.probe[available])
		lt2_pt.probe[available] = xgpu_vulkan_buffer_create(bytes);
	if (xgpu_vulkan_lt2_copy(frame, lt2_pt.wf_counts, lt2_pt.probe[available], bytes))
		lt2_pt.probe_serial[available] = xgpu_vulkan_serial();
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
		if (!lt2_pt.vis_rb_serial[k] || lt2_pt.vis_rb_serial[k] > done)
			continue;
		if (lt2_pt.vis_rb_probed[k] && lt2_pt.vis_rb[k])
		{
			const uint32_t *data = xgpu_vulkan_buffer_contents(lt2_pt.vis_rb[k]);

			if (data)
			{
				if (data[12] != 0u || data[13] != 0u)
					lt2_pt.sun_absent_frames = 0;
				else if (lt2_pt.sun_absent_frames < 100)
					lt2_pt.sun_absent_frames++;
			}
		}
		lt2_pt.vis_rb_serial[k] = 0;
		lt2_pt.vis_rb_probed[k] = 0;
	}
	if (!has_sun || !frame_history || stripe_h < rect_h)
	{
		lt2_pt.sun_absent_frames = 0;
		lt2_pt.sun_absent_this_frame = 0;
		if (out_sun_probe)
			*out_sun_probe = has_sun && stripe_h >= rect_h;
		return;
	}
	if (frame->pass)
	{
		float dx = frame->pass->camera[0][0] - lt2_pt.sun_cam_prev[0];
		float dy = frame->pass->camera[0][1] - lt2_pt.sun_cam_prev[1];
		float dz = frame->pass->camera[0][2] - lt2_pt.sun_cam_prev[2];
		float fwd[3] = {
			frame->pass->camera[1][0] + 0.5f * frame->pass->camera[2][0] + 0.5f * frame->pass->camera[3][0],
			frame->pass->camera[1][1] + 0.5f * frame->pass->camera[2][1] + 0.5f * frame->pass->camera[3][1],
			frame->pass->camera[1][2] + 0.5f * frame->pass->camera[2][2] + 0.5f * frame->pass->camera[3][2]
		};
		float flen = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);

		if (flen > 1.0e-6f)
		{
			float inv = 1.0f / flen;
			float dot_f = (fwd[0] * lt2_pt.sun_fwd_prev[0] + fwd[1] * lt2_pt.sun_fwd_prev[1] + fwd[2] * lt2_pt.sun_fwd_prev[2]) * inv;

			if (dx * dx + dy * dy + dz * dz > 1.0e-4f || dot_f < 0.9995f)
				cam_moved = 1;
			lt2_pt.sun_fwd_prev[0] = fwd[0] * inv;
			lt2_pt.sun_fwd_prev[1] = fwd[1] * inv;
			lt2_pt.sun_fwd_prev[2] = fwd[2] * inv;
		}
		lt2_pt.sun_cam_prev[0] = frame->pass->camera[0][0];
		lt2_pt.sun_cam_prev[1] = frame->pass->camera[0][1];
		lt2_pt.sun_cam_prev[2] = frame->pass->camera[0][2];
	}
	{
		uint32_t mask = cam_moved ? 3u : 31u;
		int want_probe = (lt2_pt.sun_absent_frames < 3) || ((lt2_pt.sun_probe_frame & mask) == 0u);

		lt2_pt.sun_probe_frame++;
		lt2_pt.sun_absent_this_frame = !want_probe;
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
		if (lt2_pt.vis_rb_serial[k] == 0 || lt2_pt.vis_rb_serial[k] <= done)
		{
			avail = k;
			break;
		}
	}
	if (avail < 0)
		return;
	if (!lt2_pt.vis_rb[avail])
		lt2_pt.vis_rb[avail] = xgpu_vulkan_buffer_create(64u);
	if (lt2_pt.vis_rb[avail] && xgpu_vulkan_lt2_copy(frame, lt2_pt.wf_counts, lt2_pt.vis_rb[avail], 64u))
	{
		lt2_pt.vis_rb_serial[avail] = xgpu_vulkan_serial();
		lt2_pt.vis_rb_probed[avail] = 1;
	}
}

/* Wave 24B: Inline DI shadow visibility inside lt2_pt_wf_di_fused_decoupled.comp on
 * AMD RDNA Wave32 when Hardware SER DI-unified is inactive (HALO_PT_AMD_INLINE_DI_VIS=1/0). */
static int pt_amd_inline_di_vis_enabled(void)
{
	int override = pt_config_get()->amd_inline_di_vis;

	return override >= 0 ? override : xgpu_vulkan_prefer_wave32();
}

/* Available 56 B compaction slots (32 B in wf_rays + 24 B in wf_hits) in the
 * shared transient wavefront scratch arena reused by post-PT glass/water
 * reflection passes once primary PT finishes; decoupled from primary DI's
 * quad/checkerboard shrink factor. */
uint32_t xgpu_vulkan_lt2_reflect_wf_slots(void)
{
	uint32_t slots;

	if (!lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts || !lt2_pt.wf_rays || !lt2_pt.wf_hits)
		return 0u;
	slots = lt2_pt.wf_stripe_rays;
	if (lt2_pt.wf_stripe_hits < slots)
		slots = lt2_pt.wf_stripe_hits;
	return slots;
}

/* Pack cold 64-byte misaligned static lamps (LT2_BUFFER_OWN_STILL + 1) into the
 * 32-byte sector-aligned hot DI lamp table (LT2_BUFFER_HOT_LAMPS) once per BSP
 * generation (0.00 ms steady-state per frame). */
static void pt_wf_ensure_hot_lamps(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();
	uint32_t count = xgpu_vulkan_lt2_bake_lamp_count();
	uint64_t gen = xgpu_vulkan_lt2_bake_lamps_generation();

	if (!frame || !lamps || !count)
	{
		lt2_pt.hot_lamps_valid = 0;
		lt2_pt.hot_lamps_src = NULL;
		if (frame)
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, NULL);
		return;
	}
	if (count > 0xFFFEu)
		count = 0xFFFEu;
	if (!lt2_pt.hot_lamps || lt2_pt.hot_lamps_cap < count)
	{
		uint32_t cap = (count + 255u) & ~255u;
		uint32_t bytes;
		struct xgpu_vulkan_buffer *buf;

		if (cap < 1024u)
			cap = 1024u;
		if (cap > 0xFFFEu)
			cap = 0xFFFEu;
		bytes = (LT2_HOT_LAMP_HEADER_WORDS + cap * LT2_HOT_LAMP_STRIDE_WORDS) * (uint32_t)sizeof(uint32_t);
		xgpu_vulkan_buffer_async_hint(1);
		buf = xgpu_vulkan_lt2_buffer(bytes);
		xgpu_vulkan_buffer_async_hint(0);
		if (buf)
		{
			xgpu_vulkan_lt2_buffer_free(lt2_pt.hot_lamps);
			lt2_pt.hot_lamps = buf;
			lt2_pt.hot_lamps_cap = cap;
			lt2_pt.hot_lamps_valid = 0;
		}
	}
	if (!lt2_pt.hot_lamps || lt2_pt.hot_lamps_cap < count)
	{
		lt2_pt.hot_lamps_valid = 0;
		lt2_pt.hot_lamps_src = NULL;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, NULL);
		return;
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, lt2_pt.hot_lamps);
	if (!lt2_pt.hot_lamps_valid || lt2_pt.hot_lamps_generation != gen ||
		lt2_pt.hot_lamps_count != count || lt2_pt.hot_lamps_src != lamps)
	{
		struct lt2_internal *internal = frame->internal;
		uint32_t groups[3] = { (count + 63u) / 64u, 1u, 1u };
		uint32_t params[4] = { lt2_pt.hot_lamps_cap, 0u, 0u, 0u };
		int writes[1] = { LT2_WRITES_BUFFER(LT2_BUFFER_HOT_LAMPS) };

		if (internal && internal->buffers[LT2_BUFFER_OWN_STILL + 1] != lamps)
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, lamps);
		if (xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_hot_lamps_pack.comp", groups, params, sizeof(params),
			writes, 1))
		{
			lt2_pt.hot_lamps_valid = 1;
			lt2_pt.hot_lamps_generation = gen;
			lt2_pt.hot_lamps_count = count;
			lt2_pt.hot_lamps_src = lamps;
		}
		else
		{
			lt2_pt.hot_lamps_valid = 0;
			lt2_pt.hot_lamps_src = NULL;
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, NULL);
		}
	}
}

/* Evaluate direct candidates across the frame, then process horizontal
stripes through direct shading and bounce generation, trace, concurrent
BSP/model shading and temporal combine. Spatial reuse runs once after
all stripes have produced current-frame reservoirs. */
int pt_wf_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr,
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
	const int img_prim_rad = LT2_IMAGE_OWN_DIRECT + 5;
	const int img_pre_transp = LT2_IMAGE_OWN_DIRECT + 6;
	const int img_res_temp = LT2_IMAGE_OWN_DIRECT + 7;
	const int img_half_surf_curr = LT2_IMAGE_OWN_MOVERS + 1;
	const int img_gi_res_pos_curr = LT2_IMAGE_OWN_MOVERS + 4;
	const int img_spec_res_pos_curr = LT2_IMAGE_OWN_STILL + 6;
	const int img_spec_res_rad_curr = LT2_IMAGE_OWN_STILL + 7;
	uint32_t rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	uint32_t rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	uint32_t stripe_h, stripe_pixels, di_pixels, max_rays, reflect_wf_min_slots, scratch_rays, hits_cap, y0;
	uint32_t spp;
	uint64_t number = xgpu_vulkan_frame_number(), generation = xgpu_vulkan_lt2_bake_lamps_generation();
	int frame_history = pt_di_continues(frame, number, generation);
	int di_history = generation && frame_history;
	int curr_idx = lt2_pt.di_parity ^ 1;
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
	int fuse_compose_ready = 0, use_fused_resolve = 0, use_fused_decoupled_di = 0,
		use_inline_di_vis = 0, split_bounce = 0, half_res_buf = 0, use_half_resolve = 0;
	int use_checker_di = 0, use_quad_di = 0, sun_probe_this_frame = 0;

	if (rr_guides_done)
		*rr_guides_done = 0;
	lt2_pt.wf_half_resolve_this_frame = 0;
	lt2_pt.wf_checker_this_frame = 0;
	lt2_pt.wf_quad_this_frame = 0;
	lt2_pt.wf_interleaved_this_frame = 0;
	lt2_pt.wf_half_max_rays = 0;

	if (!lt2_pt.wavefront || lt2_pt.reference || lt2_pt.bounces != 1 || lt2_pt.samples > 3)
		return 0;
	if (!rect_w || !rect_h)
		return 0;
	if (!pt_wf_ensure_images(frame, rr, &fuse_rr_guides, &use_restir_gi, &use_restir_spec, &half_res_buf))
		return 0;
	if (frame->inputs != lt2_pt.di_surf[curr_idx] ||
		xgpu_vulkan_lt_guides_image() != lt2_pt.wf_mat || !lt2_pt.di_surf[curr_idx])
		return 0;
	if (use_restir_gi)
		gi_history = lt2_pt.gi_valid && frame_history;
	if (use_restir_spec)
		spec_history = lt2_pt.spec_valid && frame_history;

	/* Playable auto-SPP with DLSS-RR or ReSTIR Spec emits at most 1 ray/px on world
	   surfaces (2 on mirror-smooth or first-person weapon pixels), so a 2-spp queue
	   fits 3840x2160 (16.59M rays) inside the 24-bit pixel-map offset as a single
	   unstriped pass with fused resolve. Explicit pt.samples keeps its exact count. */
	spp = lt2_pt.samples ? (uint32_t)lt2_pt.samples : ((rr || use_restir_spec) ? 2u : 3u);
	stripe_h = lt2_core_wf_stripe_height(rect_w, rect_h, spp, lt2_pt.ray_sort_on,
		lt2_pt.wf_stripe_explicit ? lt2_pt.wf_stripe_rows : 0u, lt2_state.max_storage_buffer_range, lt2_state.local_vram);
	if (!stripe_h)
		return 0;
	{
		const struct pt_config *cfg = pt_config_get();

		if (cfg->fused_compose && lt2_pt.compose_into && xgpu_vulkan_image_storage(lt2_pt.compose_into) &&
			frame->scale == 1 && !cfg->highlight_view)
		{
			const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(lt2_pt.compose_into);

			if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
				fuse_compose_ready = 1;
		}
	}
	use_fused_resolve = lt2_pt.fused_resolve_on && lt2_pt.unified_di_on && stripe_h >= rect_h &&
		(!rr || (fuse_rr_guides && fuse_compose_ready));
	use_half_resolve = half_res_buf && use_fused_resolve && (use_restir_gi || use_restir_spec);
	use_checker_di = (use_half_resolve || (rr && use_fused_resolve && !use_restir_gi && !use_restir_spec)) &&
		lt2_pt.checker_di_on && lt2_pt.di_checker;
	use_quad_di = use_half_resolve && use_checker_di && lt2_pt.di_quad;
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
		uint32_t fspp = (lt2_pt.unified_di_on && spp < 2u) ? 2u : spp;

		di_pixels = rect_w * stripe_h;
		stripe_pixels = di_pixels;
		max_rays = di_pixels * fspp;
	}
	/* Decouple reflection wavefront scratch capacity from primary DI's quad/checkerboard
	 * shrink factor: post-PT glass and water passes reuse wf_rays (32 B/slot) and
	 * wf_hits (24 B/slot) for 2x2-block hit compaction at the current output window
	 * resolution once primary PT completes. Primary PT keeps its compact SoA stride
	 * (max_rays) while the backing transient arena is sized to max(max_rays,
	 * reflect_wf_min_slots). */
	{
		uint32_t out_w = frame->full_width, out_h = frame->full_height;
		uint32_t rr_w = 0u, rr_h = 0u, sw_w = 0u, sw_h = 0u;
		uint64_t out_quads, reflect_slots64;
		uint64_t max_ray_cap = lt2_state.max_storage_buffer_range / PT_WF_RAY_BYTES;

		xgpu_vulkan_dlss_rr_output_size(&rr_w, &rr_h);
		if (rr_w > out_w)
			out_w = rr_w;
		if (rr_h > out_h)
			out_h = rr_h;
		(void)xgpu_vulkan_loading_caption_size(&sw_w, &sw_h);
		if (sw_w > out_w && sw_w <= 16384u)
			out_w = sw_w;
		if (sw_h > out_h && sw_h <= 16384u)
			out_h = sw_h;
		if (!rr_w && !sw_w && lt2_state.upscaler_recent > 0)
		{
			out_w = frame->full_width * 2u;
			out_h = frame->full_height * 2u;
		}
		out_quads = (uint64_t)((out_w + 1u) / 2u) * (uint64_t)((out_h + 1u) / 2u);
		reflect_slots64 = out_quads;
		if (reflect_slots64 < 131072ull)
			reflect_slots64 = 131072ull;
		if (reflect_slots64 > 1048576ull)
			reflect_slots64 = 1048576ull;
		if (reflect_slots64 > PT_WF_MAX_RAYS)
			reflect_slots64 = PT_WF_MAX_RAYS;
		if (max_ray_cap > 0u && reflect_slots64 > max_ray_cap)
			reflect_slots64 = max_ray_cap;
		reflect_wf_min_slots = (uint32_t)reflect_slots64;
		scratch_rays = max_rays < reflect_wf_min_slots ? reflect_wf_min_slots : max_rays;
	}
	{
		uint32_t di_vis_mult = (lt2_state.local_vram >= (12ull << 30)) ? 5u : 4u;
		uint64_t hits_cap64 = (uint64_t)di_pixels * di_vis_mult;
		uint64_t max_hit_cap = lt2_state.max_storage_buffer_range / PT_WF_HIT_BYTES;

		if (hits_cap64 < scratch_rays)
			hits_cap64 = scratch_rays;
		if (hits_cap64 > 0x01FFFFFFull)
			hits_cap64 = 0x01FFFFFFull;
		if (max_hit_cap > 0u && hits_cap64 > max_hit_cap)
			hits_cap64 = max_hit_cap;
		hits_cap = (uint32_t)hits_cap64;
	}
	if (!lt2_pt.wf_counts)
	{
		/* 16 header words (64 B) + 128 histogram words + 128 scatter offset words = 1088 B (rounded to 1152 B). */
		xgpu_vulkan_buffer_async_hint(1);
		lt2_pt.wf_counts = xgpu_vulkan_lt2_buffer(PT_WF_COUNT_BYTES + PT_WF_PROBE_BYTES);
		xgpu_vulkan_buffer_async_hint(0);
		if (!lt2_pt.wf_counts)
			return 0;
	}
	if (lt2_pt.wf_stripe_pixels < stripe_pixels || lt2_pt.wf_stripe_rays < scratch_rays ||
		lt2_pt.wf_stripe_rays >= scratch_rays * 2u || lt2_pt.wf_stripe_hits < hits_cap ||
		lt2_pt.wf_stripe_hits >= hits_cap * 2u)
	{
		struct xgpu_vulkan_buffer *pm = xgpu_vulkan_lt2_buffer((uint64_t)stripe_pixels * 4u);
		struct xgpu_vulkan_buffer *ry = xgpu_vulkan_lt2_buffer((uint64_t)scratch_rays * PT_WF_RAY_BYTES);
		struct xgpu_vulkan_buffer *hb = xgpu_vulkan_lt2_buffer((uint64_t)hits_cap * PT_WF_HIT_BYTES);
		struct xgpu_vulkan_buffer *hm = xgpu_vulkan_lt2_buffer((uint64_t)scratch_rays * PT_WF_MODEL_BYTES);
		struct xgpu_vulkan_buffer *rs = xgpu_vulkan_lt2_buffer((uint64_t)scratch_rays * PT_WF_RESULT_BYTES);

		if (!pm || !ry || !hb || !hm || !rs)
		{
			xgpu_vulkan_lt2_buffer_free(pm);
			xgpu_vulkan_lt2_buffer_free(ry);
			xgpu_vulkan_lt2_buffer_free(hb);
			xgpu_vulkan_lt2_buffer_free(hm);
			xgpu_vulkan_lt2_buffer_free(rs);
			return 0;
		}
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_pixel_map);
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_rays);
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_hits);
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_model_meta);
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_results);
		lt2_pt.wf_pixel_map = pm;
		lt2_pt.wf_rays = ry;
		lt2_pt.wf_hits = hb;
		lt2_pt.wf_model_meta = hm;
		lt2_pt.wf_results = rs;
		lt2_pt.wf_stripe_pixels = stripe_pixels;
		lt2_pt.wf_stripe_rays = scratch_rays;
		lt2_pt.wf_stripe_hits = hits_cap;
	}
	int use_ser = pt_wf_ser_ensure();
	int use_ser_di_unified = use_ser && lt2_pt.ser_di_unified_on && lt2_ser_di_unified_ready() &&
		lt2_pt.unified_di_on && !lt2_pt.probe_xy;
	if (!use_ser && lt2_pt.ray_sort_on)
	{
		if (!lt2_pt.wf_ray_order || lt2_pt.wf_ray_order_rays < max_rays ||
			lt2_pt.wf_ray_order_rays >= max_rays * 2u)
		{
			struct xgpu_vulkan_buffer *ro = xgpu_vulkan_lt2_buffer(max_rays * 4u);

			if (ro)
			{
				xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_ray_order);
				lt2_pt.wf_ray_order = ro;
				lt2_pt.wf_ray_order_rays = max_rays;
			}
		}
		if (lt2_pt.wf_ray_order && lt2_pt.wf_ray_order_rays >= max_rays)
		{
			xgpu_vulkan_lt2_set_buffer(frame, slot_ray_order, lt2_pt.wf_ray_order);
			use_ray_sort = 1;
		}
	}
	if (lt2_pt.sharc_on)
	{
		if (!lt2_pt.sharc)
		{
			xgpu_vulkan_buffer_async_hint(1);
			lt2_pt.sharc = xgpu_vulkan_lt2_buffer(262144u * 32u);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (lt2_pt.sharc)
		{
			xgpu_vulkan_lt2_set_buffer(frame, slot_sharc, lt2_pt.sharc);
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
			if (!lt2_pt.lamp_grid)
			{
				xgpu_vulkan_buffer_async_hint(1);
				lt2_pt.lamp_grid = xgpu_vulkan_lt2_buffer((16u + (64u * 64u * 32u + 2u * 32u * 32u * 16u) * 64u) * 4u);
				xgpu_vulkan_buffer_async_hint(0);
			}
			if (lt2_pt.lamp_grid)
			{
				xgpu_vulkan_lt2_set_buffer(frame, slot_lamp_grid, lt2_pt.lamp_grid);
				use_lamp_grid = 1;
			}
		}
	}
	{
		int bypass_secondary = use_lamp_grid && use_sharc && lt2_pt.secondary_mode == PT_SECONDARY_GUIDED &&
			!lt2_pt.secondary_force;

		if (bypass_secondary)
		{
			xgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_read);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_write);
			lt2_pt.secondary_read = lt2_pt.secondary_write = NULL;
		}
		else if (lt2_pt.secondary_mode && !frame->pass->corners[0] && !frame->pass->corners[1] &&
			frame->pass->corners[2] == (int32_t)frame->full_width && frame->pass->corners[3] == (int32_t)frame->full_height)
		{
			sec_budget = lt2_pt.secondary_mode == PT_SECONDARY_BUDGET;
			sec_history = pt_feedback_continues(frame, number, generation);
			if (!sec_budget)
			{
				if (!lt2_pt.secondary_read)
					lt2_pt.secondary_read = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
				if (!lt2_pt.secondary_write)
					lt2_pt.secondary_write = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
				if (lt2_pt.secondary_read && lt2_pt.secondary_write)
				{
					xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_READ, lt2_pt.secondary_read);
					xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_WRITE, lt2_pt.secondary_write);
					if (lt2_core_fill(frame, LT2_BUFFER_PT_SECONDARY_WRITE, 0, PT_SECONDARY_BYTES, 0, "PT secondary table clear"))
						use_secondary = 1;
				}
			}
			else
				use_secondary = 1;
		}
	}
	xgpu_vulkan_lt2_set_buffer(frame, slot_counts, lt2_pt.wf_counts);
	xgpu_vulkan_lt2_set_buffer(frame, slot_pixel_map, lt2_pt.wf_pixel_map);
	xgpu_vulkan_lt2_set_buffer(frame, slot_rays, lt2_pt.wf_rays);
	xgpu_vulkan_lt2_set_buffer(frame, slot_hits, lt2_pt.wf_hits);
	xgpu_vulkan_lt2_set_buffer(frame, slot_model_meta, lt2_pt.wf_model_meta);
	xgpu_vulkan_lt2_set_buffer(frame, slot_results, lt2_pt.wf_results);
	pt_wf_ensure_hot_lamps(frame);

	pt_sun_vis_poll(frame, frame_history, stripe_h, rect_h, &sun_probe_this_frame);
	int has_sun_early = 0;
	{
		has_sun_early = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
			!lt2_pt.sun_absent_this_frame;
		/* Wave 17A: Run single-pass fused zero-RT DI + 1.5 KB LDS spatial reuse + overlapped
		 * di_vis || bounce_raygen on ALL GPUs (NVIDIA DLSS-RR + AMD RDNA) to eliminate the
		 * intermediate WF_IMG_DI_RES_TEMP VRAM round-trip and 3-pass split overhead.
		 * Gated by HALO_PT_DI_FUSED (default ON = 1; 0 reverts to 3-pass split DI). */
		use_fused_decoupled_di = lt2_pt.di_fused_on && lt2_pt.unified_di_on && stripe_h >= rect_h && !lt2_pt.probe_xy &&
			(base->read[1] & 32) == 0;
		use_inline_di_vis = use_fused_decoupled_di && !use_ser_di_unified && use_fused_resolve &&
			!rr && pt_amd_inline_di_vis_enabled();
		split_bounce = lt2_pt.unified_di_on && use_fused_decoupled_di;
	}

	memset(&wf, 0, sizeof(wf));
	memcpy(wf.seed, base->seed, sizeof(wf.seed));
	memcpy(wf.full_corners, base->full_corners, sizeof(wf.full_corners));
	memcpy(wf.read, base->read, sizeof(wf.read));
	wf.seed[3] |= (rr ? 4u : 0u) | (di_history ? 8u : 0u) | (use_secondary ? 16u : 0u) |
		(use_sharc ? 32u : 0u) | (fuse_rr_guides ? 64u : 0u) | (use_lamp_grid ? 128u : 0u) |
		(use_restir_gi ? 256u : 0u) | (gi_history ? 512u : 0u) |
		(use_restir_spec ? 1024u : 0u) | (spec_history ? 2048u : 0u) |
		(lt2_pt.light_cdf_on ? 4096u : 0u) | (use_ray_sort ? 8192u : 0u) |
		(lt2_pt.rough_spec_fold_on ? 16384u : 0u) | (use_fused_resolve ? 262144u : 0u) |
		(lt2_pt.clean_guides_on ? 1048576u : 0u) | (use_half_resolve ? 2097152u : 0u) |
		(use_checker_di ? 4194304u : 0u) | 8388608u |
		(use_quad_di ? 16777216u : 0u) | (xgpu_vulkan_lt2_decal_light() ? PT_FLAG_DECAL_LIGHT : 0u);
	{
		struct xgpu_vulkan_capabilities tier_caps;
		int tier_override = pt_config_get()->integrated_tier;
		int integrated_tier;

		xgpu_vulkan_capabilities(&tier_caps);
		integrated_tier = tier_override >= 0 ? tier_override : !tier_caps.pt_recommended;
		if (integrated_tier)
			wf.seed[3] |= PT_FLAG_INTEGRATED_TIER;
	}
	if (fuse_rr_guides)
		wf.read[1] |= 16; /* LT2_READ_PT_RR */
	if (use_quad_di && !rr && lt2_pt.compose_into && xgpu_vulkan_image_storage(lt2_pt.compose_into) &&
		frame->scale == 1)
	{
		const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(lt2_pt.compose_into);

		if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
		{
			wf.read[1] |= (int32_t)PT_READ_FLAG_INTERLEAVED;
			lt2_pt.wf_interleaved_this_frame = 1;
		}
	}
	int use_half_mat = use_half_resolve && use_fused_decoupled_di && wf_half_mat &&
		xgpu_vulkan_image_storage(wf_half_mat);
	wf.read[2] = use_secondary ? lt2_pt.secondary_candidates : 4;
	wf.read[3] = (!use_secondary ? 0 : sec_budget ? 4 :
		((sec_history ? 2 : 0) | (lt2_pt.secondary_mode == PT_SECONDARY_GUIDED))) |
		(lt2_pt.restir_pt_on ? WF_READ_FLAG_RESTIR_PT : 0) |
		(use_ser_di_unified ? WF_READ_FLAG_SER_DI_UNIFIED : 0) |
		((lt2_pt.stats_on && !lt2_pt.probe_xy) ? WF_READ_FLAG_PT_STATS : 0) |
		(use_half_mat ? WF_READ_FLAG_HALF_MAT : 0);

	int di_wc = 0;
	writes_di[di_wc++] = img_res_temp;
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
	if (lt2_pt.unified_di_on)
	{
		writes_di_raygen[di_raygen_wc++] = img_res_curr;
		if (!use_inline_di_vis)
		{
			writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_hits);
			writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_results);
			writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(slot_model_meta);
		}
	}
	writes_di_vis[0] = use_fused_resolve ? img_prim_rad : LT2_IMAGE_FINAL;
	writes_di_vis[1] = img_res_curr;
	writes_di_vis[2] = LT2_WRITES_BUFFER(slot_counts);
	if (use_fused_decoupled_di)
	{
		if (half_res_buf)
			writes_di_raygen[di_raygen_wc++] = img_half_surf_curr;
		if (use_half_mat)
			writes_di_raygen[di_raygen_wc++] = WF_IMG_HALF_MAT;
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
		int bsp_switch_grid = !frame->cut && lt2_pt.lamp_grid_generation != 0 && grid_generation != lt2_pt.lamp_grid_generation;
		uint32_t c0_slices, c0_slice_cells, c1_slices, c1_slice_cells;
		const float c0_cell = 2.5f;
		const float *eye = frame->pass->camera[0];
		uint32_t g0[3] = { 1u, 1u, 1u };
		uint32_t g_c0[3], g_c1[3];
		int writes_grid[1] = { LT2_WRITES_BUFFER(slot_lamp_grid) };
		struct pt_wf_args wf_grid = wf;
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
	}
	if (use_sharc)
	{
		uint32_t bsp_mesh = frame->common->lane[LT2_LANE_STILL][2];
		int bsp_changed = bsp_mesh != lt2_pt.sharc_mesh;
		int hard_clear = !lt2_pt.sharc_valid || frame->cut;

		/* Rebuilt fixture rows change the incident light even within a BSP.
		 * Keep overlapping cells but give new samples the same short history
		 * as a continuous BSP transition. */
		if (!hard_clear && generation && generation != lt2_pt.sharc_generation)
		{
			lt2_pt.sharc_generation = generation;
			lt2_pt.sharc_adapt_frames = 8;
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
				lt2_pt.sharc_generation = generation;
				lt2_pt.sharc_mesh = bsp_mesh;
				lt2_pt.sharc_adapt_frames = 8;
			}
		}
		if (hard_clear)
		{
			sharc_params[0] = 1u;
			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups, sharc_params,
				sizeof(sharc_params), writes_sharc, 1))
				return 0;
			lt2_pt.sharc_valid = 1;
			lt2_pt.sharc_generation = generation;
			lt2_pt.sharc_mesh = bsp_mesh;
			lt2_pt.sharc_adapt_frames = 0;
		}
	}
	/* World-Space ReGIR 2-cascade clipmap (4,096 cells x 32 slots x 8 B + 64 B header = 1.00 MiB):
	 * runs once per frame before Stage 1A (or overlapped on async compute behind the prior frame's
	 * FSR 4 / DLSS-RR when camera stayed within Cascade 0's 12 wu inner margin).
	 * Fed by exact BSP Cluster PVS masks (PT_BUF_REGIR_CELL_PVS, 64 KB) + 1-frame online
	 * visibility feedback recorded by lt2_pt_wf_di_vis.comp (PT_BUF_REGIR_VIS_PREV/CURR, 64 KB). */
	int use_regir = 0;
	int regir_vis_recording = 0;
	int regir_vis_curr_idx = lt2_pt.regir_vis_parity ^ 1;
	int32_t regir_c0_grid[3] = { 0, 0, 0 };
	int32_t regir_c1_grid[3] = { 0, 0, 0 };
	uint32_t regir_bsp_mesh = frame->common->lane[LT2_LANE_STILL][2];
	uint32_t regir_lamp_count = xgpu_vulkan_lt2_bake_lamp_count();
	lt2_pt.regir_async_pending = 0;
	if (lt2_pt.regir_on && lt2_pt.unified_di_on && use_lamp_bvh && !use_secondary &&
		regir_lamp_count > 64u)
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
					memcmp(lt2_pt.regir_pvs_c0, regir_c0_grid, sizeof(regir_c0_grid)) != 0 ||
					memcmp(lt2_pt.regir_pvs_c1, regir_c1_grid, sizeof(regir_c1_grid)) != 0)
				{
					static uint32_t regir_pvs_scratch[PT_PVS_REGIR_TOTAL_CELLS * PT_PVS_MASK_WORDS];

					pt_cluster_pvs_build_regir_cells(c0_origin, c0_cell, c1_origin, c1_cell, regir_pvs_scratch);
					if (xgpu_vulkan_lt2_buffer_write(frame, lt2_pt.regir_cell_pvs, 0u,
						regir_pvs_scratch, regir_aux_bytes))
					{
						memcpy(lt2_pt.regir_pvs_c0, regir_c0_grid, sizeof(regir_c0_grid));
						memcpy(lt2_pt.regir_pvs_c1, regir_c1_grid, sizeof(regir_c1_grid));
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
			if (use_di_vis_early && lt2_pt.regir_vis[regir_vis_curr_idx])
			{
				int same_scene = !frame->cut && lt2_pt.regir_vis_curr_mesh == regir_bsp_mesh &&
					lt2_pt.regir_vis_curr_lamps == regir_lamp_count && lt2_pt.regir_vis_curr_gen == generation;
				int grid_shifted = memcmp(lt2_pt.regir_vis_curr_c0, regir_c0_grid, sizeof(regir_c0_grid)) != 0 ||
					memcmp(lt2_pt.regir_vis_curr_c1, regir_c1_grid, sizeof(regir_c1_grid)) != 0;
				int need_clear = (lt2_pt.regir_vis_window_frames <= 0) || !same_scene || grid_shifted;

				/* On a smooth cell-grid shift, promote the accumulated CURR window to PREV
				 * before clearing the other buffer so moving across a 3 wu cell never drops vis. */
				if (need_clear && same_scene && grid_shifted && lt2_pt.regir_vis_window_frames > 0)
				{
					lt2_pt.regir_vis_parity = regir_vis_curr_idx;
					vis_prev_idx = lt2_pt.regir_vis_parity;
					regir_vis_curr_idx = vis_prev_idx ^ 1;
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

				xgpu_vulkan_lt2_set_buffer(frame, PT_BUF_REGIR_VIS_CURR, lt2_pt.regir_vis[regir_vis_curr_idx]);
				if (!need_clear || lt2_core_fill(frame, PT_BUF_REGIR_VIS_CURR, 0u, regir_aux_bytes, 0u, NULL))
				{
					wf.seed[3] |= PT_FLAG_REGIR_VIS;
					writes_di_raygen[di_raygen_wc++] = LT2_WRITES_BUFFER(PT_BUF_REGIR_VIS_CURR);
					writes_di_vis[di_vis_wc++] = LT2_WRITES_BUFFER(PT_BUF_REGIR_VIS_CURR);
					regir_vis_recording = 1;
				}
			}
			if (lt2_pt.regir_vis_valid && !frame->cut && lt2_pt.regir_vis[vis_prev_idx] &&
				lt2_pt.regir_vis_mesh == regir_bsp_mesh && lt2_pt.regir_vis_lamps == regir_lamp_count &&
				lt2_pt.regir_vis_gen == generation)
			{
				int32_t dx0 = regir_c0_grid[0] - lt2_pt.regir_vis_c0[0];
				int32_t dy0 = regir_c0_grid[1] - lt2_pt.regir_vis_c0[1];
				int32_t dz0 = regir_c0_grid[2] - lt2_pt.regir_vis_c0[2];
				int32_t dx1 = regir_c1_grid[0] - lt2_pt.regir_vis_c1[0];
				int32_t dy1 = regir_c1_grid[1] - lt2_pt.regir_vis_c1[1];
				int32_t dz1 = regir_c1_grid[2] - lt2_pt.regir_vis_c1[2];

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
			if (lt2_pt.regir_async_ready && !frame->cut && lt2_pt.regir_async_mesh == regir_bsp_mesh &&
				lt2_pt.regir_async_lamps == regir_lamp_count && lt2_pt.regir_async_gen == generation &&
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
					lt2_pt.regir_inline_valid = 1;
					lt2_pt.regir_inline_age = 0;
					memcpy(lt2_pt.regir_inline_c0, regir_c0_grid, sizeof(regir_c0_grid));
					lt2_pt.regir_inline_mesh = regir_bsp_mesh;
					lt2_pt.regir_inline_lamps = regir_lamp_count;
					lt2_pt.regir_inline_gen = generation;
					lt2_pt.regir_inline_pvs_gen = pvs_gen;
				}
			}
			if (use_regir && pt_async_post_allowed() &&
				xgpu_vulkan_lt2_bake_lamps() && xgpu_vulkan_lt2_bake_lamp_bvh())
			{
				struct pt_wf_args next_wf = wf;
				int next_use_curr = regir_vis_recording &&
					(!lt2_pt.regir_vis_valid || (lt2_pt.regir_vis_window_frames + 1) >= 4);
				int next_has_vis = next_use_curr || have_vis_prev;

				next_wf.seed[0] = wf.seed[0] + 1u;
				next_wf.wf[0] = (have_cell_pvs ? 1u : 0u) | (next_has_vis ? 2u : 0u);
				next_wf.wf[1] = (!next_use_curr && have_vis_prev) ? shift0 : 0u;
				next_wf.wf[2] = (!next_use_curr && have_vis_prev) ? shift1 : 0u;
				memcpy(lt2_pt.regir_async_own, &next_wf, sizeof(lt2_pt.regir_async_own));
				lt2_pt.regir_async_eye[0] = eye[0];
				lt2_pt.regir_async_eye[1] = eye[1];
				lt2_pt.regir_async_eye[2] = eye[2];
				lt2_pt.regir_async_mesh = regir_bsp_mesh;
				lt2_pt.regir_async_lamps = regir_lamp_count;
				lt2_pt.regir_async_gen = generation;
				lt2_pt.regir_async_pvs_gen = pvs_gen;
				lt2_pt.regir_async_has_pvs = have_cell_pvs;
				lt2_pt.regir_async_vis_buf = next_use_curr ? lt2_pt.regir_vis[regir_vis_curr_idx] :
					(have_vis_prev ? lt2_pt.regir_vis[vis_prev_idx] : NULL);
				lt2_pt.regir_async_pending = 1;
			}
		}
	}
	else
		lt2_pt.regir_async_ready = 0;
	if (use_regir && lt2_pt.secondary_regir_on)
		wf.seed[3] |= WF_FLAG_SECONDARY_REGIR;
	/* Do NOT overlap volumetric air with Wavefront PT (both hammer RT Cores + TLAS L2):
	 * air runs either via 1-frame reprojected DLSS-RR async compute (overlapped with Tensor
	 * Cores) or inline right before lt2_pt_wf_reuse.comp. */
	{
		/* Pass WF_BUF_HITS DI-visibility ray capacity in w (bit 31 clear) when not probing. */
		wf.wf[3] = lt2_pt.probe_xy ? lt2_pt.probe_xy : hits_cap;
		if (lt2_pt.probe_xy && !lt2_core_fill(frame, slot_counts, PT_WF_COUNT_BYTES, PT_WF_PROBE_BYTES, 0, NULL))
			return 0;
		if (lt2_pt.stats_on && !lt2_pt.probe_xy && !lt2_core_fill(frame, slot_counts, PT_WF_STATS_OFFSET, PT_WF_STATS_BYTES, 0, NULL))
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
			const char *di_kernel = pt_kernel_key(PT_K_WF_DI_UNIFIED, di_spec, di_key, sizeof(di_key));

			if (!use_fused_decoupled_di && !xgpu_vulkan_lt2_dispatch(frame, di_kernel,
				di_groups, &wf, sizeof(wf), writes_di, di_wc))
				return 0;
		}
		{
			uint32_t curr_vis_off = (272u + (wf.seed[0] & 1u) * 2u) * 4u;
			uint32_t prev_vis_off = (272u + ((wf.seed[0] ^ 1u) & 1u) * 2u) * 4u;

			if (!lt2_core_fill(frame, slot_counts, curr_vis_off, 8u, 0, NULL))
				return 0;
			if (!frame_history && !lt2_core_fill(frame, slot_counts, prev_vis_off, 8u, 1u, NULL))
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
			if (!lt2_core_fill(frame, slot_counts, 0, use_ray_sort ? 576u : 64u, 0, NULL))
				return 0;
			{
				char di_shade_key[64];
				const char *di_shade_kernel;
				int has_sun = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
					!lt2_pt.sun_absent_this_frame;
				/* Wave 75: Always use zero-rayQueryEXT decoupled DI shading + compacted indirect
				 * lt2_pt_wf_di_vis.comp (which already handles both lamp and sun shadow rays),
				 * eliminating monolithic BVH/IR3 register spills on sunlit outdoor/transition frames. */
				int use_di_vis = lt2_pt.unified_di_on;

				/* Clear words[276..281] (24 bytes): di_vis indirect command + job/ray counts +
				 * word[281] unified SER launch width = max(total_rays, total_vis_jobs). */
				if (use_di_vis && !use_inline_di_vis && !lt2_core_fill(frame, slot_counts, 276u * 4u, 24u, 0, NULL))
					return 0;
				if (use_fused_decoupled_di)
				{
					uint32_t fused_dec_spec = (fuse_rr_guides ? 1u : 0u) |
						(use_fused_resolve ? 2u : 0u) |
						(use_inline_di_vis ? 4u : 0u) |
						(rr ? 8u : 0u) |
						(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 16u : 0u) |
						(use_regir ? 32u : 0u) |
						(has_sun ? 64u : 0u);

					di_shade_kernel = pt_kernel_key(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_spec,
						di_shade_key, sizeof(di_shade_key));
				}
				else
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
				if (!xgpu_vulkan_lt2_dispatch(frame, di_shade_kernel,
					raygen_groups, &wf, sizeof(wf), writes_di_raygen, di_raygen_wc))
					return 0;
				if (use_di_vis && !use_ser_di_unified && !use_inline_di_vis)
				{
					char di_vis_key[64];
					uint32_t di_vis_spec = (has_sun ? 1u : 0u) |
						(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 2u : 0u) |
						(use_fused_resolve ? 4u : 0u);
					const char *di_vis_kernel = pt_kernel_key(PT_K_WF_DI_VIS, di_vis_spec,
						di_vis_key, sizeof(di_vis_key));

					if (!xgpu_vulkan_lt2_dispatch_indirect(frame, di_vis_kernel,
						slot_counts, 276u * 4u, &wf, sizeof(wf), writes_di_vis, di_vis_wc))
						return 0;
				}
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
					/* When standalone di_vis ran, overlap bounce_raygen concurrently with zero
					 * barrier; when di_vis is fused into SER or inline in di_fused_decoupled,
					 * wait on di_fused_decoupled's hints & half_surf writes. */
					if (use_ser_di_unified || use_inline_di_vis)
					{
						if (!xgpu_vulkan_lt2_dispatch(frame, bounce_kernel,
							bounce_groups, &wf, sizeof(wf), writes_bounce, bounce_wc))
							return 0;
					}
					else if (!xgpu_vulkan_lt2_dispatch_nobarrier(frame, bounce_kernel,
						bounce_groups, &wf, sizeof(wf), writes_bounce, bounce_wc))
						return 0;
				}
			}
			if (use_ser)
			{
				struct pt_wf_args wf_ser = wf;
				if (lt2_pt.ser_bounce2_on)
					wf_ser.seed[3] |= SER_OWN_FLAG_BOUNCE2;
				if (lt2_pt.spec_multibounce_on)
					wf_ser.seed[3] |= SER_OWN_FLAG_SPEC_MULTIBOUNCE;
				if (!lt2_dispatch_ser_bounce(frame, slot_counts, use_ser_di_unified ? 281u : 3u,
					&wf_ser, sizeof(wf_ser)))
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
		if (sun_probe_this_frame && !lt2_pt.sun_absent_this_frame)
			pt_sun_vis_capture(frame);
		if (lt2_pt.stats_on && !lt2_pt.probe_xy)
			pt_stats_poll_and_capture(frame);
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
			lt2_state.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(frame) : 0;
			if (!lt2_state.volume)
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_VOLUME + 0, NULL);
			lt2_state.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
			lt2_state.prev_volume_sun = lt2_state.light_read.reads[7] != NULL;
		}

		/* Pre-DLSS-RR stochastic volumetric floor fog path tracer (lt2_pt_volume.comp):
		 * 0.00 ms no-op on non-planar maps; writes (S, T) to LT2_IMAGE_PT_VOLUME before compose. */
		(void)xgpu_vulkan_lt2_pt_volume_draw(frame, use_sharc && lt2_pt.sharc != NULL);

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
			char half_key[64];
			int half_cam_still = !memcmp(frame->pass->camera, frame->pass->previous, sizeof(frame->pass->camera)) &&
				!memcmp(frame->pass->corners, frame->pass->previous_corners, sizeof(frame->pass->corners));
			uint32_t half_spec = (wf.seed[3] & 1u)
				? ((use_quad_di ? 1u : 0u) | 2u | (half_cam_still ? 4u : 0u))
				: 0u;
			const char *half_kernel = pt_kernel_key(PT_K_WF_HALF_RESOLVE, half_spec, half_key, sizeof(half_key));

			if (!lt2_core_fill(frame, slot_counts, 0, 16u, 0, NULL))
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
			wf.wf[3] = lt2_pt.spec_max_m;
			if (!xgpu_vulkan_lt2_dispatch(frame, half_kernel,
				half_groups, &wf, sizeof(wf), writes_reuse, reuse_wc) ||
				!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_pt_wf_half_vis.comp",
					slot_counts, 0, &wf, sizeof(wf), writes_half_vis, 1))
			{
				lt2_pt.gi_valid = 0;
				lt2_pt.spec_valid = 0;
				return 0;
			}
			lt2_pt.wf_half_resolve_this_frame = 1;
			lt2_pt.wf_checker_this_frame = use_checker_di;
			lt2_pt.wf_quad_this_frame = use_quad_di;
			lt2_pt.wf_checker_seed = wf.seed[0];
			lt2_pt.wf_half_max_rays = max_rays;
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
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, lt2_pt.compose_into);
				writes_reuse[reuse_wc++] = LT2_IMAGE_COMPOSE_OUT;
				wf.seed[3] |= 32768u; /* WF_FLAG_COMPOSE_OUT */
				if (lt2_pt.compose_clear)
					wf.seed[3] |= 65536u; /* WF_FLAG_COMPOSE_CLEAR */
				if (lt2_state.light_read.reads[7])
					wf.seed[3] |= 131072u; /* WF_FLAG_COMPOSE_AIR */
				if (fuse_rr_guides && lt2_pt.rr_pre_transp)
				{
					writes_reuse[reuse_wc++] = img_pre_transp;
					wf.seed[3] |= 524288u; /* WF_FLAG_PRE_TRANSP */
				}
				if (xgpu_vulkan_lt2_decal_light())
				{
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, xgpu_vulkan_lt2_decal_light());
					wf.seed[3] |= PT_FLAG_DECAL_LIGHT;
				}
			}
			if (use_fused_resolve)
				wf.wf[3] = lt2_pt.spec_max_m;
			if (!xgpu_vulkan_lt2_dispatch(frame, resolve_kernel,
				groups, &wf, sizeof(wf), writes_reuse, reuse_wc))
			{
				if (fuse_compose)
					xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
				lt2_pt.gi_valid = 0;
				lt2_pt.spec_valid = 0;
				return 0;
			}
			if (fuse_compose)
			{
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
				lt2_pt.composed_in_lt2 = 1;
				lt2_pt.spec_half_unwritten = 1;
			}
		}
		lt2_pt.gi_valid = use_restir_gi;
		lt2_pt.spec_valid = use_restir_spec;
	}
	else
	{
		lt2_pt.gi_valid = 0;
		lt2_pt.spec_valid = 0;
	}
	if (lt2_pt.probe_xy)
		pt_probe_read(frame);
	lt2_pt.sharc_async_pending = 0;
	if (use_sharc)
	{
		sharc_params[0] = 0u;
		if (lt2_pt.sharc_adapt_frames > 0)
		{
			sharc_params[1] = 8u;
			sharc_params[2] = 16u;
			lt2_pt.sharc_adapt_frames--;
		}
		else
		{
			sharc_params[1] = 64u;
			sharc_params[2] = 180u;
		}
		/* Hide sharc_resolve (+ next-frame regir_build) in Window 2 behind DLSS-RR / FSR
		 * even when volumetric air is skipped (dry indoor c40) or ran inline (fast turns).
		 * On native non-upscaled frames without async air, keep sharc_resolve inline so we
		 * never split the graphics queue mid-frame for 0.04 ms. */
		if (pt_async_post_allowed() &&
			((air_kicked && *air_kicked == 3) || rr || lt2_state.upscaler_recent > 0))
		{
			memcpy(lt2_pt.sharc_async_params, sharc_params, sizeof(sharc_params));
			lt2_pt.sharc_async_pending = 1;
		}
		else if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups, sharc_params,
			sizeof(sharc_params), writes_sharc, 1))
			return 0;
	}
	lt2_pt.di_parity = curr_idx;
	lt2_pt.di_valid = 1;
	lt2_pt.wf_ran_this_frame = 1;
	if (regir_vis_recording)
	{
		memcpy(lt2_pt.regir_vis_curr_c0, regir_c0_grid, sizeof(regir_c0_grid));
		memcpy(lt2_pt.regir_vis_curr_c1, regir_c1_grid, sizeof(regir_c1_grid));
		lt2_pt.regir_vis_curr_mesh = regir_bsp_mesh;
		lt2_pt.regir_vis_curr_lamps = regir_lamp_count;
		lt2_pt.regir_vis_curr_gen = generation;
		lt2_pt.regir_vis_window_frames++;
		if (!lt2_pt.regir_vis_valid || lt2_pt.regir_vis_window_frames >= 4)
		{
			lt2_pt.regir_vis_parity = regir_vis_curr_idx;
			lt2_pt.regir_vis_valid = 1;
			memcpy(lt2_pt.regir_vis_c0, regir_c0_grid, sizeof(regir_c0_grid));
			memcpy(lt2_pt.regir_vis_c1, regir_c1_grid, sizeof(regir_c1_grid));
			lt2_pt.regir_vis_mesh = regir_bsp_mesh;
			lt2_pt.regir_vis_lamps = regir_lamp_count;
			lt2_pt.regir_vis_gen = generation;
			lt2_pt.regir_vis_window_frames = 0;
		}
	}
	pt_di_remember(frame, number, generation);
	if (use_secondary)
	{
		if (!sec_budget)
		{
			struct xgpu_vulkan_buffer *previous = lt2_pt.secondary_read;

			lt2_pt.secondary_read = lt2_pt.secondary_write;
			lt2_pt.secondary_write = previous;
		}
		lt2_pt.feedback_valid = 1;
		pt_feedback_remember(frame, number, generation);
	}
	if (fuse_rr_guides)
	{
		struct xgpu_vulkan_dlss_pt_frame guides = { 0 };

		guides.normal_roughness = lt2_pt.rr_guides[0];
		guides.diffuse_albedo = lt2_pt.rr_guides[1];
		guides.specular_albedo = lt2_pt.rr_guides[2];
		guides.hit_distance = lt2_pt.rr_guides[3];
		guides.linear_depth = lt2_pt.rr_depth;
		guides.pre_transp = lt2_pt.composed_in_lt2 ? lt2_pt.rr_pre_transp : NULL;
		guides.linear_output = 2;
		memcpy(guides.camera, frame->pass->camera, sizeof(guides.camera));
		memcpy(guides.rectangle, frame->full_rectangle, sizeof(guides.rectangle));
		guides.reset = frame->cut;
		xgpu_vulkan_dlss_pt_frame(&guides);
		lt2_pt.rr_guides_ready_this_frame = 1;
		if (rr_guides_done)
			*rr_guides_done = 1;
	}
	if (!lt2_pt.wavefront_logged)
	{
		uint64_t wf_bytes = lt2_core_wf_queue_bytes(lt2_pt.wf_stripe_pixels, lt2_pt.wf_stripe_rays, use_ray_sort) +
			(lt2_pt.wf_stripe_hits > lt2_pt.wf_stripe_rays ?
				(uint64_t)(lt2_pt.wf_stripe_hits - lt2_pt.wf_stripe_rays) * PT_WF_HIT_BYTES : 0u);
		host_logf(HOST_LOG_INFO, "vulkan: PT wavefront pipeline active (%s%s%s%s + %s%u-row%s, %.1f MiB queues, %s, %s%s%s%s)",
			use_inline_di_vis ? "Fused ReSTIR DI (inline vis)" :
			(use_fused_decoupled_di ? "Fused ReSTIR DI" : "Unified ReSTIR DI"),
			use_restir_gi ? " + ReSTIR GI" : "", use_restir_spec ? " + ReSTIR Glossy" : "",
			(lt2_pt.restir_pt_on && (use_restir_gi || use_restir_spec)) ? " [ReSTIR PT]" : "",
			stripe_h >= rect_h ? "single full-frame " : "", stripe_h,
			stripe_h >= rect_h ? " stripe" : " stripes",
			(double)wf_bytes / (1024.0 * 1024.0), use_ray_sort ? "128-bin ray sort" : "8 ray buckets",
			rr ? "RR" : "local resolve", use_secondary ? ", secondary guided" : "",
			(use_regir && lt2_pt.secondary_regir_on) ? ", Sec-ReGIR" : "", use_sharc ? ", SHaRC" : "");
		lt2_pt.wavefront_logged = 1;
	}
	return 1;
}
