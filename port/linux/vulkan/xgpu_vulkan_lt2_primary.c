/*
XGPU_VULKAN_LT2_PRIMARY.C

Stage 3 primary visibility & shared bindless surface evaluation:
  Mode 1 (HALO_PT_PRIMARY_RAYS=1): #6 Primary-Ray PT
    1. lt2_pt_primary_trace.comp     -> RG32_UINT visbuf (skips FP weapon)
    2. lt2_pt_primary_shade_*.comp   -> 2-tier/6-bucket indirect compute shade into 5 G-buffer targets
    3. lt2_primary_depth.frag        -> hardware depth buffer (stencil bit 0 == 0 preserves FP weapon)
  Mode 2 (HALO_PT_VISBUF=1): #4 GPU-Driven Compact VisBuf
    1. lt2_visbuf_cull.comp          -> frustum-culled VkDrawIndirectCommand[] + draw_count
    2. lt2_visbuf.{vert,frag}        -> vkCmdDrawIndirectCount into RG32_UINT visbuf + native depth
    3. lt2_pt_primary_shade_*.comp   -> 2-tier/6-bucket indirect compute shade into 5 G-buffer targets
  Mode 0 (default): raster pre-pass.
*/

#include "xgpu_vulkan_lt2_primary.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_terrain.h"
#include "pt_denoise.h"
#include "xgpu_stream.h"
#include "host.h"
#include "lt/scene_records.glsl"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PRIM_POOLS 8
#define PRIM_POOL_SETS 16
#define PRIM_DS_VIEWS 8
#define PRIM_DROPPED_MOST 32
#define PRIM_SHADE_BUCKETS 16u       /* 0=terrain, 1=warthog, 2=ghost, 3=wraith, 4=props_cov, 5=relief, 6=fast, 7=arch, 8=rock_flora, 9=fp_weapons, 10=human, 11=jackal, 12=chief, 13=unsc_heavy, 14=banshee, 15=shade */
#define PRIM_HEAVY_TILES_MAX 262144u /* 8x8 tiles per bucket max (covers up to 5K+; 4K = 129,600 tiles) */
#define PRIM_SHADE_TILE_WORDS 3u     /* packed_wg, mask_lo (lanes 0..31), mask_hi (lanes 32..63) */
#define PRIM_BUCKET_INDIRECT_STRIDE 64u /* 64B cache-line stride prevents L2 atomic false sharing across buckets */
#define PRIM_RING_SLOTS 8u           /* Per-dispatch ring slots (> frames-in-flight * splitscreen views) */
#define PRIM_INDIRECT_SLOT_BYTES (4u * SCENE_INSTANCES_MOST * 16u)
#define PRIM_COUNT_SLOT_BYTES 256u
#define PRIM_HEAVY_INDIRECT_SLOT_BYTES 1024u

/* Sky-only clear bits for lt2_visbuf_classify.comp (ShadePush.sky_clear_mask). */
#define PRIM_SKY_CLEAR_INPUTS   1u
#define PRIM_SKY_CLEAR_EMISSION 2u
#define PRIM_SKY_CLEAR_REBLUR   4u
#define PRIM_SKY_CLEAR_RR       8u
#define PRIM_SKY_CLEAR_MOTION   16u

_Static_assert((PRIM_INDIRECT_SLOT_BYTES % 256u) == 0u, "indirect slot 256B aligned");
_Static_assert((PRIM_HEAVY_INDIRECT_SLOT_BYTES % 256u) == 0u, "shade indirect slot 256B aligned");
_Static_assert(PRIM_SHADE_BUCKETS * PRIM_BUCKET_INDIRECT_STRIDE <= PRIM_HEAVY_INDIRECT_SLOT_BYTES,
	"shade indirect slot fits all buckets");

#define PRIM_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) \
	F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) \
	F(vkCreateDescriptorPool) F(vkDestroyDescriptorPool) F(vkResetDescriptorPool) \
	F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) \
	F(vkCreateComputePipelines) F(vkCreateGraphicsPipelines) F(vkDestroyPipeline) \
	F(vkCreateImageView) F(vkDestroyImageView) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) \
	F(vkCmdDispatch) F(vkCmdDispatchIndirect) F(vkCmdFillBuffer) F(vkCmdUpdateBuffer) F(vkCmdClearColorImage) F(vkCmdPipelineBarrier) \
	F(vkCmdBeginRendering) F(vkCmdEndRendering) F(vkCmdSetViewport) F(vkCmdSetScissor) F(vkCmdDraw)

/* Matches PrimaryUniforms (std140) in lt2_pt_primary_trace.comp, lt2_pt_primary_shade_*.comp,
 * lt2_primary_depth.frag, lt2_visbuf_cull.comp, and lt2_visbuf.frag (locked 576B = 36x16 layout shared with Wave 3B). */
struct primary_uniforms
{
	float camera[4][4];
	int32_t corners[4];
	int32_t rectangle[4];
	uint32_t scene_at[4];
	float world_to_clip[4][4];
	float prev_world_to_clip[4][4];
	float frustum[6][4];
	float depth_motion[4];
	uint32_t counts[4];
	float fp_camera[4][4];
	float fp_world_to_clip[4][4];
	float fp_prev_world_to_clip[4][4];
	float fp_depth_range[4]; /* x=fp_near_z, y=fp_far_z, z=fp_valid (1.0f/0.0f), w=fp_prev_valid (1.0f/0.0f) */
};
_Static_assert(sizeof(struct primary_uniforms) == 36 * 16, "primary_uniforms 576 bytes");

/* Matches VisBufPush in lt2_visbuf.vert */
struct primary_visbuf_push
{
	float world_to_clip[16];
	uint32_t scene_instance_base;
	uint32_t scene_prev_base;
	uint32_t flags;          /* bit 0 = is_fp, bit 1 = opaque_only */
	uint32_t structure_mesh; /* BSP structure mesh id (0 = fallback to table.words[1]) */
};
_Static_assert(sizeof(struct primary_visbuf_push) == 80, "primary_visbuf_push 80 bytes");

enum
{
	PRIM_VISBUF_OPAQUE_BSP = 0,
	PRIM_VISBUF_OPAQUE_MODEL = 1,
	PRIM_VISBUF_CUTOUT = 2,
	PRIM_VISBUF_FP = 3
};

static struct
{
	int made, failed;
	VkDevice device;
	VkPipelineCache cache;
#define X(name) PFN_##name name;
	PRIM_FUNCTIONS(X)
#undef X
	PFN_vkCmdDrawIndirectCount vkCmdDrawIndirectCount;

	VkDescriptorSetLayout set_layout;
	VkPipelineLayout pipeline_layout;
	VkPipelineLayout camo_pipeline_layout;
	VkDescriptorPool pools[PRIM_POOLS];
	uint64_t pool_used[PRIM_POOLS];
	uint32_t pool_alloc[PRIM_POOLS];
	int pool_cur;

	unsigned reloads_seen;
	VkPipeline pipe_trace;
	VkPipeline pipe_classify;
	VkPipeline pipe_shade_fast;
	VkPipeline pipe_shade_arch;
	VkPipeline pipe_shade_terrain;
	uint32_t terrain_spec_mask;
	uint32_t terrain_gen_seen;
	uint32_t terrain_active_mask;
	VkPipeline pipe_shade_vehicles_unsc;
	VkPipeline pipe_shade_vehicles_cov_light;
	VkPipeline pipe_shade_vehicles_cov_heavy;
	VkPipeline pipe_shade_props_cov;
	VkPipeline pipe_shade_actors;
	VkPipeline pipe_shade_rock_flora;
	VkPipeline pipe_shade_fp_weapons;
	VkPipeline pipe_shade_actor_human;
	VkPipeline pipe_shade_actor_jackal;
	VkPipeline pipe_shade_actor_chief;
	VkPipeline pipe_shade_vehicles_unsc_heavy;
	VkPipeline pipe_shade_vehicle_banshee;
	VkPipeline pipe_shade_vehicle_shade;
	VkPipeline pipe_cull;
	VkPipeline pipe_depth;
	VkFormat pipe_depth_fmt;
	VkPipeline pipe_visbuf_opaque_bsp;
	VkPipeline pipe_visbuf_opaque_model;
	VkPipeline pipe_visbuf_cutout;
	VkPipeline pipe_visbuf_fp;
	VkFormat pipe_visbuf_fmt;
	VkPipeline pipe_camo_refined;
	VkFormat pipe_camo_fmt;
	float last_vk_rows[4][4];
	float last_camera[4][4];
	float last_vp_min_z, last_vp_max_z;
	int last_cam_valid;
	int said_camo_refined;

	struct
	{
		VkPipeline pipeline;
		uint64_t serial;
	} dropped[PRIM_DROPPED_MOST];
	int dropped_count;

	struct
	{
		uint64_t stamp;
		VkImage image;
		VkFormat format;
		VkImageView view;
		uint64_t used;
	} ds_views[PRIM_DS_VIEWS];

	struct xgpu_vulkan_image *visbuf;
	uint32_t visbuf_w, visbuf_h;
	int visbuf_storage;
	VkImageLayout visbuf_layout;
	struct xgpu_vulkan_image *dummy_visbuf;
	struct xgpu_vulkan_image *dummy_spec;
	struct xgpu_vulkan_image *dummy_motion;
	struct xgpu_vulkan_image *reblur_guide[2];
	struct xgpu_vulkan_image *reblur_guide_curr;
	struct xgpu_vulkan_image *reblur_guide_prev;
	uint32_t reblur_guide_slot;
	uint64_t reblur_guide_frame;
	uint32_t reblur_guide_w, reblur_guide_h;
	int32_t reblur_guide_rect[4];
	uint64_t reblur_guide_prev_frame;
	uint32_t reblur_guide_prev_w, reblur_guide_prev_h;
	int32_t reblur_guide_prev_rect[4];
	uint64_t rr_guides_frame;
	uint32_t rr_guides_w, rr_guides_h;
	int32_t rr_guides_rect[4];
	int rr_guides_valid;
	uint64_t motion_frame;
	uint32_t motion_w, motion_h;
	int32_t motion_rect[4];
	int motion_valid;
	uint64_t last_draw_frame;
	struct xgpu_vulkan_buffer *indirect_buf;
	struct xgpu_vulkan_buffer *count_buf;
	struct xgpu_vulkan_buffer *heavy_tile_buf;
	uint32_t heavy_tile_cap;
	uint32_t heavy_tile_slot_bytes;
	struct xgpu_vulkan_buffer *heavy_indirect_buf;
	struct xgpu_vulkan_buffer *blank_pbr_mat_buf;
	uint32_t ring_slot;
	uint32_t max_wg_x;
	int logged_mode;
} prim;

int xgpu_vulkan_lt2_primary_mode(void)
{
	static unsigned seen;
	static int mode;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *visbuf = getenv("HALO_PT_VISBUF");
		const char *primary = getenv("HALO_PT_PRIMARY_RAYS");

		if (visbuf && !strcmp(visbuf, "0"))
			mode = (primary && !strcmp(primary, "1")) ? 1 : 0;
		else if (primary && !strcmp(primary, "1") && !(visbuf && !strcmp(visbuf, "1")))
			mode = 1;
		else
			mode = 2;
		prim.logged_mode = 0;
	}
	return xgpu_vulkan_lt_mode() ? mode : 0;
}

static void prim_drop_pipeline(VkPipeline *pipe)
{
	if (!*pipe)
		return;
	if (prim.dropped_count < PRIM_DROPPED_MOST)
	{
		prim.dropped[prim.dropped_count].pipeline = *pipe;
		prim.dropped[prim.dropped_count].serial = xgpu_vulkan_serial();
		prim.dropped_count++;
	}
	else if (prim.vkDestroyPipeline)
	{
		prim.vkDestroyPipeline(prim.device, *pipe, NULL);
	}
	*pipe = VK_NULL_HANDLE;
}

static void prim_reap_dropped(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	int k, kept = 0;

	for (k = 0; k < prim.dropped_count; k++)
	{
		if (prim.dropped[k].serial <= completed && prim.vkDestroyPipeline)
			prim.vkDestroyPipeline(prim.device, prim.dropped[k].pipeline, NULL);
		else
			prim.dropped[kept++] = prim.dropped[k];
	}
	prim.dropped_count = kept;
}

static int prim_init(void)
{
	struct xgpu_vulkan_fsr_device dev;
	struct xgpu_vulkan_image_description dummy_desc;
	VkDescriptorSetLayoutBinding bindings[20];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkDescriptorSetLayout layouts[2];
	VkPushConstantRange push_range;
	VkPipelineLayoutCreateInfo pipe_layout_info;
	VkDescriptorPoolSize pool_sizes[5];
	VkDescriptorPoolCreateInfo pool_info;
	int k;

	if (prim.made || prim.failed)
		return prim.made;
	prim.failed = 1;
	xgpu_vulkan_lt2_device(&dev);
	if (!dev.device || !dev.get_device_proc_addr || !xgpu_vulkan_rt_hit_layout())
		return 0;
	prim.device = dev.device;
	prim.cache = dev.cache;
	prim.max_wg_x = dev.max_compute_wg_x ? dev.max_compute_wg_x : 65535u;
#define X(name) prim.name = (PFN_##name)dev.get_device_proc_addr(dev.device, #name); if (!prim.name) return 0;
	PRIM_FUNCTIONS(X)
#undef X
	prim.vkCmdDrawIndirectCount = (PFN_vkCmdDrawIndirectCount)dev.get_device_proc_addr(dev.device,
		"vkCmdDrawIndirectCount");
	if (!prim.vkCmdDrawIndirectCount)
		prim.vkCmdDrawIndirectCount = (PFN_vkCmdDrawIndirectCount)dev.get_device_proc_addr(dev.device,
			"vkCmdDrawIndirectCountKHR");

	memset(bindings, 0, sizeof(bindings));
	/* 0: PrimaryUniforms UBO */
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
	/* 1: TLAS scene */
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 2..7: storage images (out_inputs, out_guides, out_diffuse, out_specular, out_emission, out_visbuf) */
	for (k = 2; k <= 7; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	/* 8: in_inputs (sampled by trace.comp and primary_depth.frag) */
	bindings[8].binding = 8;
	bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[8].descriptorCount = 1;
	bindings[8].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	/* 9: in_visbuf (sampled by shade_*.comp) */
	bindings[9].binding = 9;
	bindings[9].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[9].descriptorCount = 1;
	bindings[9].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 10..14: storage buffers (heavy_tile_buf, indirect_buf, count_buf, heavy_indirect_buf, pbr_mat_buf) */
	for (k = 10; k <= 14; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	/* 15..18: direct DLSS-RR guide storage images (out_rr_normal, out_rr_diffuse, out_rr_specular, out_rr_depth) */
	for (k = 15; k <= 18; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	/* 19: direct RG16F motion vectors storage image (out_motion) */
	bindings[19].binding = 19u;
	bindings[19].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[19].descriptorCount = 1;
	bindings[19].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 20;
	set_info.pBindings = bindings;
	if (prim.vkCreateDescriptorSetLayout(prim.device, &set_info, NULL, &prim.set_layout) != VK_SUCCESS)
		return 0;

	layouts[0] = prim.set_layout;
	layouts[1] = xgpu_vulkan_rt_hit_layout();
	memset(&push_range, 0, sizeof(push_range));
	push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
	push_range.offset = 0;
	push_range.size = sizeof(struct primary_visbuf_push);

	memset(&pipe_layout_info, 0, sizeof(pipe_layout_info));
	pipe_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipe_layout_info.setLayoutCount = 2;
	pipe_layout_info.pSetLayouts = layouts;
	pipe_layout_info.pushConstantRangeCount = 1;
	pipe_layout_info.pPushConstantRanges = &push_range;
	if (prim.vkCreatePipelineLayout(prim.device, &pipe_layout_info, NULL, &prim.pipeline_layout) != VK_SUCCESS)
		return 0;

	{
		VkDescriptorSetLayout hit_layout = xgpu_vulkan_rt_hit_layout();
		VkPushConstantRange camo_push;
		VkPipelineLayoutCreateInfo camo_layout_info;

		memset(&camo_push, 0, sizeof(camo_push));
		camo_push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
		camo_push.offset = 0;
		camo_push.size = 128u;
		memset(&camo_layout_info, 0, sizeof(camo_layout_info));
		camo_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		camo_layout_info.setLayoutCount = 1;
		camo_layout_info.pSetLayouts = &hit_layout;
		camo_layout_info.pushConstantRangeCount = 1;
		camo_layout_info.pPushConstantRanges = &camo_push;
		if (prim.vkCreatePipelineLayout(prim.device, &camo_layout_info, NULL, &prim.camo_pipeline_layout) != VK_SUCCESS)
			return 0;
	}

	pool_sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	pool_sizes[0].descriptorCount = PRIM_POOL_SETS;
	pool_sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	pool_sizes[1].descriptorCount = PRIM_POOL_SETS;
	pool_sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	pool_sizes[2].descriptorCount = PRIM_POOL_SETS * 11u;
	pool_sizes[3].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	pool_sizes[3].descriptorCount = PRIM_POOL_SETS * 2u;
	pool_sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	pool_sizes[4].descriptorCount = PRIM_POOL_SETS * 5u;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = PRIM_POOL_SETS;
	pool_info.poolSizeCount = 5;
	pool_info.pPoolSizes = pool_sizes;
	for (k = 0; k < PRIM_POOLS; k++)
	{
		if (prim.vkCreateDescriptorPool(prim.device, &pool_info, NULL, &prim.pools[k]) != VK_SUCCESS)
			return 0;
	}

	prim.indirect_buf = xgpu_vulkan_buffer_create_device(PRIM_RING_SLOTS * PRIM_INDIRECT_SLOT_BYTES);
	prim.count_buf = xgpu_vulkan_buffer_create_device(PRIM_RING_SLOTS * PRIM_COUNT_SLOT_BYTES);
	prim.heavy_indirect_buf = xgpu_vulkan_buffer_create_device(PRIM_RING_SLOTS * PRIM_HEAVY_INDIRECT_SLOT_BYTES);
	prim.blank_pbr_mat_buf = xgpu_vulkan_buffer_create_device(PBR_MATERIALS_MAX * PBR_MATERIAL_BYTES);
	memset(&dummy_desc, 0, sizeof(dummy_desc));
	dummy_desc.type = XGPU_VULKAN_IMAGE_2D;
	dummy_desc.format = XGPU_VULKAN_FORMAT_RGBA8;
	dummy_desc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	dummy_desc.width = 1;
	dummy_desc.height = 1;
	dummy_desc.depth_or_layers = 1;
	dummy_desc.levels = 1;
	prim.dummy_spec = xgpu_vulkan_image_create(&dummy_desc);
	dummy_desc.format = XGPU_VULKAN_FORMAT_RG32_UINT;
	prim.dummy_visbuf = xgpu_vulkan_image_create(&dummy_desc);
	dummy_desc.format = XGPU_VULKAN_FORMAT_RG16F;
	prim.dummy_motion = xgpu_vulkan_image_create(&dummy_desc);
	if (!prim.indirect_buf || !prim.count_buf || !prim.heavy_indirect_buf ||
		!prim.blank_pbr_mat_buf || !prim.dummy_spec || !prim.dummy_visbuf || !prim.dummy_motion)
		return 0;

	prim.reloads_seen = xgpu_vulkan_lt_shaders_reloads();
	prim.failed = 0;
	prim.made = 1;
	return 1;
}

static int prim_kernel_wants_wave32(const char *source)
{
	if (!source)
		return 0;
	/* All 8 primary shade buckets and Mode 1 primary trace use zero subgroup ops,
	 * zero barriers, and zero LDS: Wave32 unlocks RDNA3 VOPD dual-issue, doubles
	 * VGPR occupancy, halves material/ray divergence across 8x4 half-tiles, and
	 * lets empty top/bottom tile halves exit uniformly on mask_lo/mask_hi == 0.
	 * Keep lt2_visbuf_classify.comp on default Wave64 (gl_NumSubgroups == 1u
	 * zero-LDS / zero-barrier fast path) and lt2_visbuf_cull.comp on default. */
	return !strncmp(source, "lt2_pt_primary_shade_", 21u) ||
		!strcmp(source, "lt2_pt_primary_trace.comp");
}

static VkPipeline prim_make_compute_spec(const char *source, const VkSpecializationInfo *spec)
{
	VkShaderModule mod = xgpu_vulkan_lt2_kernel(source);
	VkComputePipelineCreateInfo info;
	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
	VkPipeline pipe = VK_NULL_HANDLE;
	int capture_stats = xgpu_vulkan_pipeline_stats_on();

	if (!mod)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2 primary: missing shader %s", source);
		return VK_NULL_HANDLE;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	if (capture_stats)
		info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = mod;
	info.stage.pName = "main";
	info.stage.pSpecializationInfo = spec;
	if (prim_kernel_wants_wave32(source) && xgpu_vulkan_prefer_wave32())
	{
		memset(&sg_info, 0, sizeof(sg_info));
		sg_info.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
		sg_info.requiredSubgroupSize = 32u;
		info.stage.pNext = &sg_info;
	}
	info.layout = prim.pipeline_layout;
	{
		VkPipelineCache c = capture_stats ? VK_NULL_HANDLE : prim.cache;
		VkResult res;

		if (c)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = prim.vkCreateComputePipelines(prim.device, c, 1, &info, NULL, &pipe);
		if (c)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 primary: failed to build compute pipeline %s", source);
			return VK_NULL_HANDLE;
		}
	}
	if (capture_stats)
		xgpu_vulkan_pipeline_stats_log(pipe, source);
	else
		xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static VkPipeline prim_make_compute(const char *source)
{
	return prim_make_compute_spec(source, NULL);
}

static uint32_t prim_terrain_spec_mask(void)
{
	uint32_t gen = xgpu_vulkan_lt2_materials_terrain_gen();
	uint32_t mask = 0u;
	uint32_t m;

	if (prim.terrain_active_mask != 0u && gen == prim.terrain_gen_seen)
		return prim.terrain_active_mask;
	for (m = 0u; m < PBR_MATERIALS_MAX; m++)
	{
		uint32_t prof = 0u;
		uint32_t fam = xgpu_vulkan_lt2_material_scenery(m, &prof);

		if (fam == XGPU_SCENERY_FAMILY_TERRAIN)
		{
			uint32_t bit = prof < 6u ? prof : 6u;

			mask |= (1u << bit);
		}
		else if (fam == XGPU_SCENERY_FAMILY_CLIFF)
		{
			uint32_t bit = (prof == 6u) ? 6u : (prof < 5u ? prof : 5u);

			mask |= (1u << (8u + bit));
		}
	}
	if (mask == 0u)
		mask = 0x7F7Fu;
	prim.terrain_gen_seen = gen;
	prim.terrain_active_mask = mask;
	return mask;
}

static int prim_ensure_terrain_pipeline(void)
{
	uint32_t mask = prim_terrain_spec_mask();
	VkSpecializationMapEntry entry;
	VkSpecializationInfo spec;

	if (prim.pipe_shade_terrain && prim.terrain_spec_mask == mask)
		return 1;
	prim_drop_pipeline(&prim.pipe_shade_terrain);
	memset(&entry, 0, sizeof(entry));
	entry.constantID = 0u;
	entry.offset = 0u;
	entry.size = sizeof(uint32_t);
	memset(&spec, 0, sizeof(spec));
	spec.mapEntryCount = 1u;
	spec.pMapEntries = &entry;
	spec.dataSize = sizeof(uint32_t);
	spec.pData = &mask;
	prim.pipe_shade_terrain = prim_make_compute_spec("lt2_pt_primary_shade_terrain.comp", &spec);
	prim.terrain_spec_mask = prim.pipe_shade_terrain ? mask : 0u;
	return prim.pipe_shade_terrain != VK_NULL_HANDLE;
}

static VkPipeline prim_make_depth_pipeline(VkFormat depth_fmt)
{
	VkShaderModule vs = xgpu_vulkan_lt_kernel("e1.vert");
	VkShaderModule fs = xgpu_vulkan_lt2_kernel("lt2_primary_depth.frag");
	VkPipelineShaderStageCreateInfo stages[2];
	VkPipelineVertexInputStateCreateInfo vi;
	VkPipelineInputAssemblyStateCreateInfo ia;
	VkPipelineViewportStateCreateInfo vp;
	VkPipelineRasterizationStateCreateInfo rs;
	VkPipelineMultisampleStateCreateInfo ms;
	VkPipelineDepthStencilStateCreateInfo ds;
	VkPipelineColorBlendStateCreateInfo cb;
	VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dyn;
	VkPipelineRenderingCreateInfo rend;
	VkGraphicsPipelineCreateInfo info;
	VkPipeline pipe = VK_NULL_HANDLE;
	int capture_stats = xgpu_vulkan_pipeline_stats_on();

	if (!vs || !fs || depth_fmt == VK_FORMAT_UNDEFINED)
		return VK_NULL_HANDLE;

	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vs;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fs;
	stages[1].pName = "main";

	memset(&vi, 0, sizeof(vi));
	vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

	memset(&ia, 0, sizeof(ia));
	ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset(&vp, 0, sizeof(vp));
	vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	vp.viewportCount = 1;
	vp.scissorCount = 1;

	memset(&rs, 0, sizeof(rs));
	rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
	rs.lineWidth = 1.0f;

	memset(&ms, 0, sizeof(ms));
	ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	memset(&ds, 0, sizeof(ds));
	ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
	ds.stencilTestEnable = VK_TRUE;
	ds.front.failOp = VK_STENCIL_OP_KEEP;
	ds.front.passOp = VK_STENCIL_OP_KEEP;
	ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
	ds.front.compareOp = VK_COMPARE_OP_EQUAL;
	ds.front.compareMask = 1u;
	ds.front.writeMask = 0u;
	ds.front.reference = 0u;
	ds.back = ds.front;

	memset(&cb, 0, sizeof(cb));
	cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	cb.attachmentCount = 0;

	memset(&dyn, 0, sizeof(dyn));
	dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dyn.dynamicStateCount = 2;
	dyn.pDynamicStates = dyn_states;

	memset(&rend, 0, sizeof(rend));
	rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rend.colorAttachmentCount = 0;
	rend.depthAttachmentFormat = depth_fmt;
	rend.stencilAttachmentFormat = depth_fmt;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	if (capture_stats)
		info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
	info.pNext = &rend;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vi;
	info.pInputAssemblyState = &ia;
	info.pViewportState = &vp;
	info.pRasterizationState = &rs;
	info.pMultisampleState = &ms;
	info.pDepthStencilState = &ds;
	info.pColorBlendState = &cb;
	info.pDynamicState = &dyn;
	info.layout = prim.pipeline_layout;

	{
		VkPipelineCache c = capture_stats ? VK_NULL_HANDLE : prim.cache;
		VkResult res;

		if (c)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = prim.vkCreateGraphicsPipelines(prim.device, c, 1, &info, NULL, &pipe);
		if (c)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 primary: failed to build depth pipeline");
			return VK_NULL_HANDLE;
		}
	}
	if (capture_stats)
		xgpu_vulkan_pipeline_stats_log(pipe, "lt2_primary_depth.frag");
	else
		xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static VkPipeline prim_make_visbuf_pipeline(VkFormat depth_fmt, int variant)
{
	int is_opaque = (variant == PRIM_VISBUF_OPAQUE_BSP || variant == PRIM_VISBUF_OPAQUE_MODEL);
	VkShaderModule vs = xgpu_vulkan_lt2_kernel(is_opaque ? "lt2_visbuf_opaque.vert" : "lt2_visbuf.vert");
	const char *fs_name = is_opaque ? "lt2_visbuf_opaque.frag" : "lt2_visbuf.frag";
	VkShaderModule fs = xgpu_vulkan_lt2_kernel(fs_name);
	VkPipelineShaderStageCreateInfo stages[2];
	VkPipelineVertexInputStateCreateInfo vi;
	VkPipelineInputAssemblyStateCreateInfo ia;
	VkPipelineViewportStateCreateInfo vp;
	VkPipelineRasterizationStateCreateInfo rs;
	VkPipelineMultisampleStateCreateInfo ms;
	VkPipelineDepthStencilStateCreateInfo ds;
	VkPipelineColorBlendAttachmentState cb_att;
	VkPipelineColorBlendStateCreateInfo cb;
	VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dyn;
	VkFormat color_fmt = VK_FORMAT_R32G32_UINT;
	VkPipelineRenderingCreateInfo rend;
	VkGraphicsPipelineCreateInfo info;
	VkPipeline pipe = VK_NULL_HANDLE;
	int capture_stats = xgpu_vulkan_pipeline_stats_on();

	if (!vs || !fs || depth_fmt == VK_FORMAT_UNDEFINED)
		return VK_NULL_HANDLE;

	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vs;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fs;
	stages[1].pName = "main";

	memset(&vi, 0, sizeof(vi));
	vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

	memset(&ia, 0, sizeof(ia));
	ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset(&vp, 0, sizeof(vp));
	vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	vp.viewportCount = 1;
	vp.scissorCount = 1;

	memset(&rs, 0, sizeof(rs));
	rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	/* vk_rows[1] negates Y (D3D8 Y-up -> Vulkan Y-down) with positive viewport height:
	 * World BSP front faces are CW in Vulkan screen space, Model front faces are CCW. */
	if (variant == PRIM_VISBUF_OPAQUE_BSP)
	{
		rs.cullMode = VK_CULL_MODE_BACK_BIT;
		rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
	}
	else if (variant == PRIM_VISBUF_OPAQUE_MODEL)
	{
		rs.cullMode = VK_CULL_MODE_BACK_BIT;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	}
	else
	{
		rs.cullMode = VK_CULL_MODE_NONE;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	}
	rs.lineWidth = 1.0f;

	memset(&ms, 0, sizeof(ms));
	ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	memset(&ds, 0, sizeof(ds));
	ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = XGPU_VULKAN_REVERSED_DEPTH ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
	ds.stencilTestEnable = VK_TRUE;
	ds.front.failOp = VK_STENCIL_OP_KEEP;
	ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
	if (variant == PRIM_VISBUF_FP)
	{
		/* FP weapon writes stencil bit 0 = 1 so subsequent world streams & sky Early-Stencil reject it. */
		ds.front.passOp = VK_STENCIL_OP_REPLACE;
		ds.front.compareOp = VK_COMPARE_OP_ALWAYS;
		ds.front.compareMask = 0xFFu;
		ds.front.writeMask = 1u;
		ds.front.reference = 1u;
	}
	else
	{
		ds.front.passOp = VK_STENCIL_OP_KEEP;
		ds.front.compareOp = VK_COMPARE_OP_EQUAL;
		ds.front.compareMask = 1u;
		ds.front.writeMask = 0u;
		ds.front.reference = 0u;
	}
	ds.back = ds.front;

	memset(&cb_att, 0, sizeof(cb_att));
	cb_att.blendEnable = VK_FALSE;
	cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;

	memset(&cb, 0, sizeof(cb));
	cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	cb.attachmentCount = 1;
	cb.pAttachments = &cb_att;

	memset(&dyn, 0, sizeof(dyn));
	dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dyn.dynamicStateCount = 2;
	dyn.pDynamicStates = dyn_states;

	memset(&rend, 0, sizeof(rend));
	rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rend.colorAttachmentCount = 1;
	rend.pColorAttachmentFormats = &color_fmt;
	rend.depthAttachmentFormat = depth_fmt;
	rend.stencilAttachmentFormat = depth_fmt;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	if (capture_stats)
		info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
	info.pNext = &rend;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vi;
	info.pInputAssemblyState = &ia;
	info.pViewportState = &vp;
	info.pRasterizationState = &rs;
	info.pMultisampleState = &ms;
	info.pDepthStencilState = &ds;
	info.pColorBlendState = &cb;
	info.pDynamicState = &dyn;
	info.layout = prim.pipeline_layout;

	{
		VkPipelineCache c = capture_stats ? VK_NULL_HANDLE : prim.cache;
		VkResult res;

		if (c)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = prim.vkCreateGraphicsPipelines(prim.device, c, 1, &info, NULL, &pipe);
		if (c)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 primary: failed to build visbuf graphics pipeline (variant %d)", variant);
			return VK_NULL_HANDLE;
		}
	}
	if (capture_stats)
		xgpu_vulkan_pipeline_stats_log(pipe, fs_name);
	else
		xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static void prim_drop_visbuf_pipelines(void)
{
	prim_drop_pipeline(&prim.pipe_visbuf_opaque_bsp);
	prim_drop_pipeline(&prim.pipe_visbuf_opaque_model);
	prim_drop_pipeline(&prim.pipe_visbuf_cutout);
	prim_drop_pipeline(&prim.pipe_visbuf_fp);
	prim.pipe_visbuf_fmt = VK_FORMAT_UNDEFINED;
}

static int prim_ensure_visbuf_pipelines(VkFormat depth_fmt)
{
	if (depth_fmt == VK_FORMAT_UNDEFINED)
		return 0;
	if (prim.pipe_visbuf_fmt == depth_fmt &&
		prim.pipe_visbuf_opaque_bsp && prim.pipe_visbuf_opaque_model &&
		prim.pipe_visbuf_cutout && prim.pipe_visbuf_fp)
		return 1;
	prim_drop_visbuf_pipelines();
	prim.pipe_visbuf_opaque_bsp = prim_make_visbuf_pipeline(depth_fmt, PRIM_VISBUF_OPAQUE_BSP);
	prim.pipe_visbuf_opaque_model = prim_make_visbuf_pipeline(depth_fmt, PRIM_VISBUF_OPAQUE_MODEL);
	prim.pipe_visbuf_cutout = prim_make_visbuf_pipeline(depth_fmt, PRIM_VISBUF_CUTOUT);
	prim.pipe_visbuf_fp = prim_make_visbuf_pipeline(depth_fmt, PRIM_VISBUF_FP);
	if (prim.pipe_visbuf_opaque_bsp && prim.pipe_visbuf_opaque_model &&
		prim.pipe_visbuf_cutout && prim.pipe_visbuf_fp)
	{
		prim.pipe_visbuf_fmt = depth_fmt;
		return 1;
	}
	prim_drop_visbuf_pipelines();
	return 0;
}

static void prim_check_reloads(void)
{
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	prim_reap_dropped();
	if (reloads == prim.reloads_seen)
		return;
	prim.reloads_seen = reloads;
	prim_drop_pipeline(&prim.pipe_trace);
	prim_drop_pipeline(&prim.pipe_classify);
	prim_drop_pipeline(&prim.pipe_shade_fast);
	prim_drop_pipeline(&prim.pipe_shade_arch);
	prim_drop_pipeline(&prim.pipe_shade_terrain);
	prim.terrain_spec_mask = 0u;
	prim_drop_pipeline(&prim.pipe_shade_vehicles_unsc);
	prim_drop_pipeline(&prim.pipe_shade_vehicles_cov_light);
	prim_drop_pipeline(&prim.pipe_shade_vehicles_cov_heavy);
	prim_drop_pipeline(&prim.pipe_shade_props_cov);
	prim_drop_pipeline(&prim.pipe_shade_actors);
	prim_drop_pipeline(&prim.pipe_shade_rock_flora);
	prim_drop_pipeline(&prim.pipe_shade_fp_weapons);
	prim_drop_pipeline(&prim.pipe_shade_actor_human);
	prim_drop_pipeline(&prim.pipe_shade_actor_jackal);
	prim_drop_pipeline(&prim.pipe_shade_actor_chief);
	prim_drop_pipeline(&prim.pipe_shade_vehicles_unsc_heavy);
	prim_drop_pipeline(&prim.pipe_shade_vehicle_banshee);
	prim_drop_pipeline(&prim.pipe_shade_vehicle_shade);
	prim_drop_pipeline(&prim.pipe_cull);
	prim_drop_pipeline(&prim.pipe_depth);
	prim_drop_visbuf_pipelines();
	prim_drop_pipeline(&prim.pipe_camo_refined);
	prim.pipe_depth_fmt = VK_FORMAT_UNDEFINED;
	prim.pipe_camo_fmt = VK_FORMAT_UNDEFINED;
}

/* Combined DEPTH | STENCIL image view for dynamic rendering (xgpu_vulkan_image_view returns
the sampled DEPTH-only view, which cannot be bound as pStencilAttachment). */
static VkImageView prim_depth_stencil_view(struct xgpu_vulkan_image *depth)
{
	uint64_t stamp = xgpu_vulkan_image_content(depth);
	VkImage image = xgpu_vulkan_image_handle(depth);
	VkFormat format = xgpu_vulkan_image_format(depth);
	uint64_t serial = xgpu_vulkan_serial();
	uint64_t completed = xgpu_vulkan_completed();
	VkImageViewCreateInfo info;
	int k, free_slot = -1;

	if (!stamp || !image || format == VK_FORMAT_UNDEFINED)
		return VK_NULL_HANDLE;
	for (k = 0; k < PRIM_DS_VIEWS; k++)
	{
		if (prim.ds_views[k].view && prim.ds_views[k].stamp == stamp &&
			prim.ds_views[k].image == image && prim.ds_views[k].format == format)
		{
			prim.ds_views[k].used = serial;
			return prim.ds_views[k].view;
		}
		if (free_slot < 0 && (!prim.ds_views[k].view || prim.ds_views[k].used <= completed))
			free_slot = k;
	}
	if (free_slot < 0)
		return VK_NULL_HANDLE;
	if (prim.ds_views[free_slot].view)
	{
		prim.vkDestroyImageView(prim.device, prim.ds_views[free_slot].view, NULL);
		prim.ds_views[free_slot].view = VK_NULL_HANDLE;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = image;
	info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	info.format = format;
	info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	info.subresourceRange.baseMipLevel = 0;
	info.subresourceRange.levelCount = 1;
	info.subresourceRange.baseArrayLayer = 0;
	info.subresourceRange.layerCount = 1;
	if (prim.vkCreateImageView(prim.device, &info, NULL, &prim.ds_views[free_slot].view) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	prim.ds_views[free_slot].stamp = stamp;
	prim.ds_views[free_slot].image = image;
	prim.ds_views[free_slot].format = format;
	prim.ds_views[free_slot].used = serial;
	return prim.ds_views[free_slot].view;
}

static struct xgpu_vulkan_image *prim_ensure_visbuf(uint32_t width, uint32_t height, int need_storage)
{
	struct xgpu_vulkan_image_description desc;

	if (prim.visbuf && prim.visbuf_w == width && prim.visbuf_h == height && prim.visbuf_storage == need_storage)
		return prim.visbuf;
	if (prim.visbuf)
	{
		xgpu_vulkan_image_destroy(prim.visbuf);
		prim.visbuf = NULL;
	}
	memset(&desc, 0, sizeof(desc));
	desc.type = XGPU_VULKAN_IMAGE_2D;
	desc.format = XGPU_VULKAN_FORMAT_RG32_UINT;
	/* Mode 2 omits XGPU_VULKAN_USAGE_COMPUTE (VK_IMAGE_USAGE_STORAGE_BIT) so RADV enables
	 * hardware DCC fast-clear & compressed reads/writes on RG32_UINT visbuf. */
	desc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET |
		(need_storage ? XGPU_VULKAN_USAGE_COMPUTE : 0u);
	desc.width = width;
	desc.height = height;
	desc.depth_or_layers = 1;
	desc.levels = 1;
	prim.visbuf = xgpu_vulkan_image_create(&desc);
	if (prim.visbuf)
	{
		prim.visbuf_w = width;
		prim.visbuf_h = height;
		prim.visbuf_storage = need_storage;
		prim.visbuf_layout = VK_IMAGE_LAYOUT_GENERAL;
	}
	return prim.visbuf;
}

static int prim_ensure_tile_buf(uint32_t tile_count)
{
	uint32_t cap = tile_count < 32768u ? 32768u : ((tile_count + 255u) & ~255u);
	uint32_t slot_bytes;
	struct xgpu_vulkan_buffer *buf;

	if (cap > PRIM_HEAVY_TILES_MAX)
		cap = PRIM_HEAVY_TILES_MAX;
	if (prim.heavy_tile_buf && prim.heavy_tile_cap >= cap)
		return 1;
	slot_bytes = (PRIM_SHADE_BUCKETS * cap * PRIM_SHADE_TILE_WORDS * (uint32_t)sizeof(uint32_t) + 255u) & ~255u;
	/* Wave 74C: heavy_tile_buf is purely GPU-private intra-pass scratch written by
	 * lt2_visbuf_classify and consumed immediately by lt2_pt_primary_shade_* on the
	 * same serial graphics queue (never CPU-touched, never async-compute, never
	 * cross-frame). A single slot keeps its pages hot in MALL/L2/TLB every frame. */
	buf = xgpu_vulkan_buffer_create_device(slot_bytes);
	if (!buf)
		return 0;
	if (prim.heavy_tile_buf)
		xgpu_vulkan_lt2_buffer_free(prim.heavy_tile_buf);
	prim.heavy_tile_buf = buf;
	prim.heavy_tile_cap = cap;
	prim.heavy_tile_slot_bytes = slot_bytes;
	return 1;
}

static VkDescriptorSet prim_alloc_set(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	uint64_t completed = xgpu_vulkan_completed();
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorSet set = VK_NULL_HANDLE;
	int k;

	/* Reuse active pool if it still has slots for this submission */
	if (prim.pool_used[prim.pool_cur] == serial && prim.pool_alloc[prim.pool_cur] < PRIM_POOL_SETS)
	{
		memset(&alloc, 0, sizeof(alloc));
		alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		alloc.descriptorPool = prim.pools[prim.pool_cur];
		alloc.descriptorSetCount = 1;
		alloc.pSetLayouts = &prim.set_layout;
		if (prim.vkAllocateDescriptorSets(prim.device, &alloc, &set) == VK_SUCCESS)
		{
			prim.pool_alloc[prim.pool_cur]++;
			return set;
		}
	}

	/* Pick an idle pool and reset it */
	for (k = 0; k < PRIM_POOLS; k++)
	{
		int idx = (prim.pool_cur + 1 + k) % PRIM_POOLS;

		if (prim.pool_used[idx] <= completed)
		{
			prim.vkResetDescriptorPool(prim.device, prim.pools[idx], 0);
			prim.pool_alloc[idx] = 0;
			prim.pool_cur = idx;
			break;
		}
	}
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool = prim.pools[prim.pool_cur];
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts = &prim.set_layout;
	if (prim.vkAllocateDescriptorSets(prim.device, &alloc, &set) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	prim.pool_used[prim.pool_cur] = serial;
	prim.pool_alloc[prim.pool_cur]++;
	return set;
}

static void prim_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
	VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
	VkMemoryBarrier mb;

	memset(&mb, 0, sizeof(mb));
	mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	mb.srcAccessMask = src_access;
	mb.dstAccessMask = dst_access;
	prim.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 1, &mb, 0, NULL, 0, NULL);
}

static void prim_buffer_barriers(VkCommandBuffer cmd, VkPipelineStageFlags src_stage,
	VkPipelineStageFlags dst_stage, const VkBufferMemoryBarrier *barriers, uint32_t count)
{
	prim.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, count, barriers, 0, NULL);
}

static void prim_image_barriers(VkCommandBuffer cmd, VkPipelineStageFlags src_stage,
	VkPipelineStageFlags dst_stage, const VkImageMemoryBarrier *barriers, uint32_t count)
{
	prim.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, count, barriers);
}

static void prim_init_shade_indirect(VkCommandBuffer cmd, VkDeviceSize heavy_indirect_offset)
{
	static const uint32_t init_indirect[PRIM_SHADE_BUCKETS][16] = {
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u },
		{ 0u, 1u, 1u, 0u }
	};

	prim.vkCmdUpdateBuffer(cmd, xgpu_vulkan_buffer_handle(prim.heavy_indirect_buf),
		heavy_indirect_offset, sizeof(init_indirect), init_indirect);
}

static void prim_dispatch_classify_and_shade(VkCommandBuffer cmd, const VkDescriptorSet sets[2],
	uint32_t tiles_x, uint32_t tiles_y, VkDeviceSize heavy_tile_offset, VkDeviceSize heavy_indirect_offset,
	uint32_t sky_clear_mask)
{
	VkBuffer heavy_tile_vk = xgpu_vulkan_buffer_handle(prim.heavy_tile_buf);
	VkBuffer heavy_indirect_vk = xgpu_vulkan_buffer_handle(prim.heavy_indirect_buf);
	VkBufferMemoryBarrier bb[2];
	uint32_t shade_push[4];
	/* Dispatch largest buckets first (arch + fast + terrain) so heavy waves saturate CUs immediately;
	 * all 16 buckets write strictly disjoint pixels and overlap with ZERO barriers between them. */
	const uint32_t order[PRIM_SHADE_BUCKETS] = {
		7u, 6u, 0u, 8u, 5u, 9u, 10u, 11u, 12u, 4u, 1u, 13u, 2u, 14u, 3u, 15u
	};
	VkPipeline bucket_pipes[PRIM_SHADE_BUCKETS];
	uint32_t i;

	bucket_pipes[0] = prim.pipe_shade_terrain;
	bucket_pipes[1] = prim.pipe_shade_vehicles_unsc;
	bucket_pipes[2] = prim.pipe_shade_vehicles_cov_light;
	bucket_pipes[3] = prim.pipe_shade_vehicles_cov_heavy;
	bucket_pipes[4] = prim.pipe_shade_props_cov;
	bucket_pipes[5] = prim.pipe_shade_actors;
	bucket_pipes[6] = prim.pipe_shade_fast;
	bucket_pipes[7] = prim.pipe_shade_arch;
	bucket_pipes[8] = prim.pipe_shade_rock_flora;
	bucket_pipes[9] = prim.pipe_shade_fp_weapons;
	bucket_pipes[10] = prim.pipe_shade_actor_human;
	bucket_pipes[11] = prim.pipe_shade_actor_jackal;
	bucket_pipes[12] = prim.pipe_shade_actor_chief;
	bucket_pipes[13] = prim.pipe_shade_vehicles_unsc_heavy;
	bucket_pipes[14] = prim.pipe_shade_vehicle_banshee;
	bucket_pipes[15] = prim.pipe_shade_vehicle_shade;

	shade_push[0] = prim.heavy_tile_cap;
	shade_push[1] = sky_clear_mask;
	shade_push[2] = ((uint64_t)tiles_x * (uint64_t)tiles_y <= (uint64_t)prim.max_wg_x) ? 1u : 0u;
	shade_push[3] = 0u;

	xgpu_vulkan_work_timed(cmd, "lt2_visbuf_classify", 0);
	prim.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prim.pipeline_layout, 0, 2, sets, 0, NULL);
	prim.vkCmdPushConstants(cmd, prim.pipeline_layout,
		VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
		0, (uint32_t)sizeof(shade_push), shade_push);
	prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prim.pipe_classify);
	prim.vkCmdDispatch(cmd, tiles_x, tiles_y, 1u);

	memset(bb, 0, sizeof(bb));
	bb[0].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	bb[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	bb[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	bb[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	bb[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	bb[0].buffer = heavy_tile_vk;
	bb[0].offset = heavy_tile_offset;
	bb[0].size = prim.heavy_tile_slot_bytes;

	bb[1].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	bb[1].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	bb[1].dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
	bb[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	bb[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	bb[1].buffer = heavy_indirect_vk;
	bb[1].offset = heavy_indirect_offset;
	bb[1].size = PRIM_SHADE_BUCKETS * PRIM_BUCKET_INDIRECT_STRIDE;

	prim_buffer_barriers(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, bb, 2u);
	xgpu_vulkan_work_timed(cmd, NULL, 1);

	xgpu_vulkan_work_timed(cmd, "lt2_visbuf_shade", 0);
	for (i = 0u; i < PRIM_SHADE_BUCKETS; i++)
	{
		uint32_t k = order[i];

		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bucket_pipes[k]);
		prim.vkCmdDispatchIndirect(cmd, heavy_indirect_vk,
			heavy_indirect_offset + (VkDeviceSize)k * PRIM_BUCKET_INDIRECT_STRIDE);
	}
	xgpu_vulkan_work_timed(cmd, NULL, 1);
}

static float prim_dot3(const float a[4], const float b[4])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void prim_normalize_plane(float out[4], float a, float b, float c, float d)
{
	float len = sqrtf(a * a + b * b + c * c);

	if (len > 1.0e-12f)
	{
		float inv = 1.0f / len;

		out[0] = a * inv;
		out[1] = b * inv;
		out[2] = c * inv;
		out[3] = d * inv;
	}
	else
	{
		out[0] = out[1] = out[2] = 0.0f;
		out[3] = 1.0f;
	}
}

static void prim_build_vk_rows(float vk_rows[4][4], const float camera[4][4], const float d3d_clip[4][4])
{
	float r2 = prim_dot3(camera[2], camera[2]);
	float d2 = prim_dot3(camera[3], camera[3]);
	float off_x = r2 > 1.0e-12f ? prim_dot3(camera[1], camera[2]) / r2 : 0.0f;
	float off_y = d2 > 1.0e-12f ? prim_dot3(camera[1], camera[3]) / d2 : 0.0f;
	int c;

	for (c = 0; c < 4; c++)
	{
		float row0 = d3d_clip[0][c];
		float row1 = d3d_clip[1][c];
		float row2 = d3d_clip[2][c];
		float row3 = d3d_clip[3][c];

		vk_rows[0][c] = row0 - off_x * row3;
		vk_rows[1][c] = -row1 - off_y * row3;
		vk_rows[2][c] = XGPU_VULKAN_REVERSED_DEPTH ? (row3 - row2) : row2;
		vk_rows[3][c] = row3;
	}
}

void xgpu_vulkan_lt2_primary_prepare(void)
{
	int mode = xgpu_vulkan_lt2_primary_mode();
	VkFormat depth_fmt;

	if (!mode || !prim_init())
		return;
	prim_check_reloads();
	if (!prim.pipe_classify)
	{
		prim.pipe_classify = prim_make_compute("lt2_visbuf_classify.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_fast)
	{
		prim.pipe_shade_fast = prim_make_compute("lt2_pt_primary_shade_fast.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_arch)
	{
		prim.pipe_shade_arch = prim_make_compute("lt2_pt_primary_shade_arch.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_terrain || prim.terrain_spec_mask != prim_terrain_spec_mask())
	{
		(void)prim_ensure_terrain_pipeline();
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_vehicles_unsc)
	{
		prim.pipe_shade_vehicles_unsc = prim_make_compute("lt2_pt_primary_shade_vehicles_unsc.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_vehicles_cov_light)
	{
		prim.pipe_shade_vehicles_cov_light = prim_make_compute("lt2_pt_primary_shade_vehicles_cov_light.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_vehicles_cov_heavy)
	{
		prim.pipe_shade_vehicles_cov_heavy = prim_make_compute("lt2_pt_primary_shade_vehicles_cov_heavy.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_props_cov)
	{
		prim.pipe_shade_props_cov = prim_make_compute("lt2_pt_primary_shade_props_cov.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_actors)
	{
		prim.pipe_shade_actors = prim_make_compute("lt2_pt_primary_shade_actors.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_rock_flora)
	{
		prim.pipe_shade_rock_flora = prim_make_compute("lt2_pt_primary_shade_rock_flora.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_fp_weapons)
	{
		prim.pipe_shade_fp_weapons = prim_make_compute("lt2_pt_primary_shade_fp_weapons.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_actor_human)
	{
		prim.pipe_shade_actor_human = prim_make_compute("lt2_pt_primary_shade_actor_human.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_actor_jackal)
	{
		prim.pipe_shade_actor_jackal = prim_make_compute("lt2_pt_primary_shade_actor_jackal.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_actor_chief)
	{
		prim.pipe_shade_actor_chief = prim_make_compute("lt2_pt_primary_shade_actor_chief.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_vehicles_unsc_heavy)
	{
		prim.pipe_shade_vehicles_unsc_heavy = prim_make_compute("lt2_pt_primary_shade_vehicles_unsc_heavy.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_vehicle_banshee)
	{
		prim.pipe_shade_vehicle_banshee = prim_make_compute("lt2_pt_primary_shade_vehicle_banshee.comp");
		xgpu_vulkan_preparation_serve();
	}
	if (!prim.pipe_shade_vehicle_shade)
	{
		prim.pipe_shade_vehicle_shade = prim_make_compute("lt2_pt_primary_shade_vehicle_shade.comp");
		xgpu_vulkan_preparation_serve();
	}
	depth_fmt = xgpu_vulkan_depth_format();
	if (mode == 1)
	{
		if (!prim.pipe_trace)
		{
			prim.pipe_trace = prim_make_compute("lt2_pt_primary_trace.comp");
			xgpu_vulkan_preparation_serve();
		}
		if (depth_fmt != VK_FORMAT_UNDEFINED && (!prim.pipe_depth || prim.pipe_depth_fmt != depth_fmt))
		{
			prim_drop_pipeline(&prim.pipe_depth);
			prim.pipe_depth = prim_make_depth_pipeline(depth_fmt);
			prim.pipe_depth_fmt = prim.pipe_depth ? depth_fmt : VK_FORMAT_UNDEFINED;
			xgpu_vulkan_preparation_serve();
		}
	}
	else if (mode == 2)
	{
		if (!prim.pipe_cull)
		{
			prim.pipe_cull = prim_make_compute("lt2_visbuf_cull.comp");
			xgpu_vulkan_preparation_serve();
		}
		if (depth_fmt != VK_FORMAT_UNDEFINED && prim_ensure_visbuf_pipelines(depth_fmt))
			xgpu_vulkan_preparation_serve();
	}
	/* Pre-warm GPU clutter scatter/cull/draw pipelines during map load so the first outdoor
	 * BSP transition never stalls the render thread inside the driver shader compiler. */
	xgpu_vulkan_terrain_clutter_prepare(mode);
}

void xgpu_vulkan_lt2_primary_shutdown(void)
{
	int k;

	xgpu_vulkan_terrain_clutter_mode2_shutdown();

	if (prim.visbuf)
	{
		xgpu_vulkan_image_destroy(prim.visbuf);
		prim.visbuf = NULL;
	}
	if (prim.dummy_visbuf)
	{
		xgpu_vulkan_image_destroy(prim.dummy_visbuf);
		prim.dummy_visbuf = NULL;
	}
	if (prim.dummy_spec)
	{
		xgpu_vulkan_image_destroy(prim.dummy_spec);
		prim.dummy_spec = NULL;
	}
	if (prim.dummy_motion)
	{
		xgpu_vulkan_image_destroy(prim.dummy_motion);
		prim.dummy_motion = NULL;
	}
	for (k = 0; k < 2; k++)
	{
		if (prim.reblur_guide[k])
		{
			xgpu_vulkan_image_destroy(prim.reblur_guide[k]);
			prim.reblur_guide[k] = NULL;
		}
	}
	prim.reblur_guide_curr = NULL;
	prim.reblur_guide_prev = NULL;
	prim.rr_guides_valid = 0;
	prim.motion_valid = 0;
	prim.visbuf_w = prim.visbuf_h = 0;
	prim.visbuf_storage = 0;
	prim.visbuf_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (prim.indirect_buf)
	{
		xgpu_vulkan_lt2_buffer_free(prim.indirect_buf);
		prim.indirect_buf = NULL;
	}
	if (prim.count_buf)
	{
		xgpu_vulkan_lt2_buffer_free(prim.count_buf);
		prim.count_buf = NULL;
	}
	if (prim.heavy_tile_buf)
	{
		xgpu_vulkan_lt2_buffer_free(prim.heavy_tile_buf);
		prim.heavy_tile_buf = NULL;
	}
	if (prim.heavy_indirect_buf)
	{
		xgpu_vulkan_lt2_buffer_free(prim.heavy_indirect_buf);
		prim.heavy_indirect_buf = NULL;
	}
	if (prim.blank_pbr_mat_buf)
	{
		xgpu_vulkan_lt2_buffer_free(prim.blank_pbr_mat_buf);
		prim.blank_pbr_mat_buf = NULL;
	}
	if (prim.device)
	{
		if (prim.vkDestroyPipeline)
		{
			if (prim.pipe_trace) prim.vkDestroyPipeline(prim.device, prim.pipe_trace, NULL);
			if (prim.pipe_classify) prim.vkDestroyPipeline(prim.device, prim.pipe_classify, NULL);
			if (prim.pipe_shade_fast) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_fast, NULL);
			if (prim.pipe_shade_arch) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_arch, NULL);
			if (prim.pipe_shade_terrain) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_terrain, NULL);
			if (prim.pipe_shade_vehicles_unsc) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_vehicles_unsc, NULL);
			if (prim.pipe_shade_vehicles_cov_light) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_vehicles_cov_light, NULL);
			if (prim.pipe_shade_vehicles_cov_heavy) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_vehicles_cov_heavy, NULL);
			if (prim.pipe_shade_props_cov) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_props_cov, NULL);
			if (prim.pipe_shade_actors) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_actors, NULL);
			if (prim.pipe_shade_rock_flora) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_rock_flora, NULL);
			if (prim.pipe_shade_fp_weapons) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_fp_weapons, NULL);
			if (prim.pipe_shade_actor_human) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_actor_human, NULL);
			if (prim.pipe_shade_actor_jackal) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_actor_jackal, NULL);
			if (prim.pipe_shade_actor_chief) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_actor_chief, NULL);
			if (prim.pipe_shade_vehicles_unsc_heavy) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_vehicles_unsc_heavy, NULL);
			if (prim.pipe_shade_vehicle_banshee) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_vehicle_banshee, NULL);
			if (prim.pipe_shade_vehicle_shade) prim.vkDestroyPipeline(prim.device, prim.pipe_shade_vehicle_shade, NULL);
			if (prim.pipe_cull) prim.vkDestroyPipeline(prim.device, prim.pipe_cull, NULL);
			if (prim.pipe_depth) prim.vkDestroyPipeline(prim.device, prim.pipe_depth, NULL);
			if (prim.pipe_visbuf_opaque_bsp) prim.vkDestroyPipeline(prim.device, prim.pipe_visbuf_opaque_bsp, NULL);
			if (prim.pipe_visbuf_opaque_model) prim.vkDestroyPipeline(prim.device, prim.pipe_visbuf_opaque_model, NULL);
			if (prim.pipe_visbuf_cutout) prim.vkDestroyPipeline(prim.device, prim.pipe_visbuf_cutout, NULL);
			if (prim.pipe_visbuf_fp) prim.vkDestroyPipeline(prim.device, prim.pipe_visbuf_fp, NULL);
			if (prim.pipe_camo_refined) prim.vkDestroyPipeline(prim.device, prim.pipe_camo_refined, NULL);
			for (k = 0; k < prim.dropped_count; k++)
				if (prim.dropped[k].pipeline)
					prim.vkDestroyPipeline(prim.device, prim.dropped[k].pipeline, NULL);
		}
		if (prim.vkDestroyImageView)
		{
			for (k = 0; k < PRIM_DS_VIEWS; k++)
				if (prim.ds_views[k].view)
					prim.vkDestroyImageView(prim.device, prim.ds_views[k].view, NULL);
		}
		if (prim.vkDestroyDescriptorPool)
		{
			for (k = 0; k < PRIM_POOLS; k++)
				if (prim.pools[k])
					prim.vkDestroyDescriptorPool(prim.device, prim.pools[k], NULL);
		}
		if (prim.pipeline_layout && prim.vkDestroyPipelineLayout)
			prim.vkDestroyPipelineLayout(prim.device, prim.pipeline_layout, NULL);
		if (prim.camo_pipeline_layout && prim.vkDestroyPipelineLayout)
			prim.vkDestroyPipelineLayout(prim.device, prim.camo_pipeline_layout, NULL);
		if (prim.set_layout && prim.vkDestroyDescriptorSetLayout)
			prim.vkDestroyDescriptorSetLayout(prim.device, prim.set_layout, NULL);
	}
	memset(&prim, 0, sizeof(prim));
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_primary_reblur_guide(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number)
{
	if (!prim.reblur_guide_curr || !rectangle)
		return NULL;
	if (prim.reblur_guide_frame != frame_number ||
		prim.reblur_guide_w != width || prim.reblur_guide_h != height)
		return NULL;
	if (rectangle[0] < prim.reblur_guide_rect[0] || rectangle[1] < prim.reblur_guide_rect[1] ||
		rectangle[2] > prim.reblur_guide_rect[2] || rectangle[3] > prim.reblur_guide_rect[3])
		return NULL;
	return prim.reblur_guide_curr;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_primary_reblur_guide_prev(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number)
{
	if (!prim.reblur_guide_prev || !rectangle || frame_number == 0)
		return NULL;
	if (prim.reblur_guide_prev_frame + 1 != frame_number ||
		prim.reblur_guide_prev_w != width || prim.reblur_guide_prev_h != height)
		return NULL;
	if (rectangle[0] < prim.reblur_guide_prev_rect[0] || rectangle[1] < prim.reblur_guide_prev_rect[1] ||
		rectangle[2] > prim.reblur_guide_prev_rect[2] || rectangle[3] > prim.reblur_guide_prev_rect[3])
		return NULL;
	if (prim.reblur_guide_curr && prim.reblur_guide_frame == frame_number &&
		prim.reblur_guide_prev == prim.reblur_guide_curr)
		return NULL;
	return prim.reblur_guide_prev;
}

int xgpu_vulkan_lt2_primary_rr_guides_ready(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number)
{
	if (!prim.rr_guides_valid || !rectangle)
		return 0;
	if (prim.rr_guides_frame != frame_number ||
		prim.rr_guides_w != width || prim.rr_guides_h != height)
		return 0;
	if (rectangle[0] < prim.rr_guides_rect[0] || rectangle[1] < prim.rr_guides_rect[1] ||
		rectangle[2] > prim.rr_guides_rect[2] || rectangle[3] > prim.rr_guides_rect[3])
		return 0;
	return 1;
}

int xgpu_vulkan_lt2_primary_motion_ready(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number)
{
	if (!prim.motion_valid || !rectangle)
		return 0;
	if (prim.motion_frame != frame_number ||
		prim.motion_w != width || prim.motion_h != height)
		return 0;
	if (rectangle[0] < prim.motion_rect[0] || rectangle[1] < prim.motion_rect[1] ||
		rectangle[2] > prim.motion_rect[2] || rectangle[3] > prim.motion_rect[3])
		return 0;
	return 1;
}

int xgpu_vulkan_lt2_primary_draw(const struct xgpu_vulkan_lt2_primary_params *params)
{
	int mode = xgpu_vulkan_lt2_primary_mode();
	const struct xgpu_vulkan_image_description *in_desc;
	VkAccelerationStructureKHR tlas;
	VkDescriptorSet hit_set, set0;
	VkFormat depth_fmt;
	VkImageView ds_view;
	struct xgpu_vulkan_image *visbuf;
	struct xgpu_vulkan_image *reblur_guide_img = NULL;
	struct xgpu_vulkan_image *rr_imgs[4] = { NULL, NULL, NULL, NULL };
	struct xgpu_vulkan_image *motion_img = NULL;
	struct xgpu_vulkan_buffer *pbr_mat_buf;
	struct xgpu_vulkan_range u_range;
	struct primary_uniforms *u;
	struct primary_visbuf_push push;
	float vk_rows[4][4], fp_vk_rows[4][4];
	float near_z, far_z, vp_min_z, vp_max_z;
	float fp_near_z = 0.0f, fp_far_z = 1.0f, fp_vp_min_z = 0.0f, fp_vp_max_z = 1.0f;
	uint32_t built_count, width, height, rect_w, rect_h, tiles_x, tiles_y;
	uint32_t scene_at, scene_copy, scene_inst_base, scene_prev_base, struct_mesh;
	uint32_t pt_flags;
	uint32_t rr_flags = 0u;
	uint64_t frame_number;
	int fp_active, full_rect, do_clutter, motion_consecutive;
	int emit_reblur_guide = 0, emit_rr_guides = 0, emit_motion = 0, em_precleared = 0;
	int32_t x0, y0, x1, y1;
	struct xgpu_vulkan_image *read_imgs[5];
	struct xgpu_vulkan_image *written_imgs[12];
	uint32_t read_count, written_count;
	VkCommandBuffer cmd;
	VkDescriptorBufferInfo buf_info[6];
	VkDescriptorImageInfo img_info[13];
	VkWriteDescriptorSetAccelerationStructureKHR as_write;
	VkWriteDescriptorSet writes[20];
	VkDescriptorSet sets[2];
	uint32_t ring_slot;
	VkDeviceSize heavy_tile_offset, indirect_offset, count_offset, heavy_indirect_offset;
	int c, log_tag;

	frame_number = xgpu_vulkan_frame_number();
	if (prim.reblur_guide_curr && prim.reblur_guide_frame + 1 == frame_number)
	{
		prim.reblur_guide_prev = prim.reblur_guide_curr;
		prim.reblur_guide_prev_frame = prim.reblur_guide_frame;
		prim.reblur_guide_prev_w = prim.reblur_guide_w;
		prim.reblur_guide_prev_h = prim.reblur_guide_h;
		memcpy(prim.reblur_guide_prev_rect, prim.reblur_guide_rect, sizeof(prim.reblur_guide_prev_rect));
	}
	else if (prim.reblur_guide_prev && prim.reblur_guide_prev_frame + 1 != frame_number)
	{
		prim.reblur_guide_prev = NULL;
	}
	prim.reblur_guide_curr = NULL;
	prim.rr_guides_valid = 0;
	prim.motion_valid = 0;

	if (!mode || !params || !params->pass || !params->depth || !params->diffuse ||
		!params->emission || !params->inputs || !params->guides)
		return 0;
	if (!xgpu_vulkan_image_storage(params->inputs) || !xgpu_vulkan_image_storage(params->guides) ||
		!xgpu_vulkan_image_storage(params->diffuse) || !xgpu_vulkan_image_storage(params->emission))
		return 0;
	if (!xgpu_vulkan_rt_has_structure())
		return 0;
	tlas = xgpu_vulkan_rt_scene();
	hit_set = xgpu_vulkan_rt_hit_set();
	if (!tlas || !hit_set || !prim_init())
		return 0;
	built_count = xgpu_vulkan_rt_built_instance_count();
	if (mode == 2 && (!prim.vkCmdDrawIndirectCount || built_count == 0))
		return 0;
	if (built_count > SCENE_INSTANCES_MOST)
		built_count = SCENE_INSTANCES_MOST;

	in_desc = xgpu_vulkan_image_description(params->inputs);
	if (!in_desc || in_desc->width == 0 || in_desc->height == 0)
		return 0;
	width = in_desc->width;
	height = in_desc->height;

	x0 = params->rectangle[0] < 0 ? 0 : params->rectangle[0];
	y0 = params->rectangle[1] < 0 ? 0 : params->rectangle[1];
	x1 = params->rectangle[2] > (int32_t)width ? (int32_t)width : params->rectangle[2];
	y1 = params->rectangle[3] > (int32_t)height ? (int32_t)height : params->rectangle[3];
	if (x1 <= x0 || y1 <= y0)
		return 0;
	rect_w = (uint32_t)(x1 - x0);
	rect_h = (uint32_t)(y1 - y0);
	tiles_x = (rect_w + 7u) / 8u;
	tiles_y = (rect_h + 7u) / 8u;

	prim_check_reloads();
	depth_fmt = xgpu_vulkan_image_format(params->depth);
	ds_view = prim_depth_stencil_view(params->depth);
	if (!ds_view)
		return 0;

	visbuf = prim_ensure_visbuf(width, height, mode == 1);
	if (!visbuf)
		return 0;

	if ((uint64_t)tiles_x * (uint64_t)tiles_y > (uint64_t)PRIM_HEAVY_TILES_MAX)
		return 0;
	if (!prim_ensure_tile_buf(tiles_x * tiles_y))
		return 0;

	if (!prim.pipe_classify)
		prim.pipe_classify = prim_make_compute("lt2_visbuf_classify.comp");
	if (!prim.pipe_shade_fast)
		prim.pipe_shade_fast = prim_make_compute("lt2_pt_primary_shade_fast.comp");
	if (!prim.pipe_shade_arch)
		prim.pipe_shade_arch = prim_make_compute("lt2_pt_primary_shade_arch.comp");
	if (!prim_ensure_terrain_pipeline())
		return 0;
	if (!prim.pipe_shade_vehicles_unsc)
		prim.pipe_shade_vehicles_unsc = prim_make_compute("lt2_pt_primary_shade_vehicles_unsc.comp");
	if (!prim.pipe_shade_vehicles_cov_light)
		prim.pipe_shade_vehicles_cov_light = prim_make_compute("lt2_pt_primary_shade_vehicles_cov_light.comp");
	if (!prim.pipe_shade_vehicles_cov_heavy)
		prim.pipe_shade_vehicles_cov_heavy = prim_make_compute("lt2_pt_primary_shade_vehicles_cov_heavy.comp");
	if (!prim.pipe_shade_props_cov)
		prim.pipe_shade_props_cov = prim_make_compute("lt2_pt_primary_shade_props_cov.comp");
	if (!prim.pipe_shade_actors)
		prim.pipe_shade_actors = prim_make_compute("lt2_pt_primary_shade_actors.comp");
	if (!prim.pipe_shade_rock_flora)
		prim.pipe_shade_rock_flora = prim_make_compute("lt2_pt_primary_shade_rock_flora.comp");
	if (!prim.pipe_shade_fp_weapons)
		prim.pipe_shade_fp_weapons = prim_make_compute("lt2_pt_primary_shade_fp_weapons.comp");
	if (!prim.pipe_shade_actor_human)
		prim.pipe_shade_actor_human = prim_make_compute("lt2_pt_primary_shade_actor_human.comp");
	if (!prim.pipe_shade_actor_jackal)
		prim.pipe_shade_actor_jackal = prim_make_compute("lt2_pt_primary_shade_actor_jackal.comp");
	if (!prim.pipe_shade_actor_chief)
		prim.pipe_shade_actor_chief = prim_make_compute("lt2_pt_primary_shade_actor_chief.comp");
	if (!prim.pipe_shade_vehicles_unsc_heavy)
		prim.pipe_shade_vehicles_unsc_heavy = prim_make_compute("lt2_pt_primary_shade_vehicles_unsc_heavy.comp");
	if (!prim.pipe_shade_vehicle_banshee)
		prim.pipe_shade_vehicle_banshee = prim_make_compute("lt2_pt_primary_shade_vehicle_banshee.comp");
	if (!prim.pipe_shade_vehicle_shade)
		prim.pipe_shade_vehicle_shade = prim_make_compute("lt2_pt_primary_shade_vehicle_shade.comp");
	if (!prim.pipe_classify || !prim.pipe_shade_fast || !prim.pipe_shade_arch || !prim.pipe_shade_terrain ||
		!prim.pipe_shade_vehicles_unsc || !prim.pipe_shade_vehicles_cov_light ||
		!prim.pipe_shade_vehicles_cov_heavy || !prim.pipe_shade_props_cov ||
		!prim.pipe_shade_actors || !prim.pipe_shade_rock_flora || !prim.pipe_shade_fp_weapons ||
		!prim.pipe_shade_actor_human || !prim.pipe_shade_actor_jackal || !prim.pipe_shade_actor_chief ||
		!prim.pipe_shade_vehicles_unsc_heavy || !prim.pipe_shade_vehicle_banshee ||
		!prim.pipe_shade_vehicle_shade)
		return 0;

	if (mode == 1)
	{
		if (!prim.pipe_trace)
			prim.pipe_trace = prim_make_compute("lt2_pt_primary_trace.comp");
		if (!prim.pipe_depth || prim.pipe_depth_fmt != depth_fmt)
		{
			prim_drop_pipeline(&prim.pipe_depth);
			prim.pipe_depth = prim_make_depth_pipeline(depth_fmt);
			prim.pipe_depth_fmt = prim.pipe_depth ? depth_fmt : VK_FORMAT_UNDEFINED;
		}
		if (!prim.pipe_trace || !prim.pipe_depth)
			return 0;
	}
	else
	{
		if (!prim.pipe_cull)
			prim.pipe_cull = prim_make_compute("lt2_visbuf_cull.comp");
		if (!prim.pipe_cull || !prim_ensure_visbuf_pipelines(depth_fmt))
			return 0;
	}

	fp_active = (mode == 2 && params->fp_valid);
	full_rect = (x0 == 0 && y0 == 0 && rect_w == width && rect_h == height);
	em_precleared = (mode == 2) ? (!params->fp_d3d8_drawn && full_rect) : (x0 == 0 && y0 == 0);
	do_clutter = (mode == 2) && xgpu_vulkan_terrain_clutter_ready(NULL) &&
		xgpu_vulkan_terrain_clutter_protos(NULL, NULL, NULL) != 0u &&
		(!xgpu_vulkan_terrain_clutter_gpu_cull_enabled() ||
		 xgpu_vulkan_terrain_clutter_pvs_visible(params->pass->camera[0]));
	frame_number = xgpu_vulkan_frame_number();
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		if (mode == 2 && !params->fp_d3d8_drawn && full_rect &&
			(!do_clutter || caps.fragment_stores))
		{
			/* Wave 75C: Direct Mode 2 VisBuf RG16F motion vectors (classify sky + shade opaque/dynamic/FP
			 * + clutter grass/stones) eliminate XGPU_MOTION_RESOLVE's full-screen G-buffer read pass. */
			motion_img = vkstream_motion_for_primary(width, height);
			if (motion_img && xgpu_vulkan_image_storage(motion_img))
				emit_motion = 1;
		}
		if (mode == 2 && !params->fp_d3d8_drawn && full_rect &&
			(!do_clutter || caps.fragment_stores) &&
			xgpu_vulkan_pt_on() && !xgpu_vulkan_lt2_rain_active())
		{
			/* Wave 63A: Always emit direct canonical REBLUR_GUIDE & DLSS-RR guides even when
			 * blood decals are on screen; lt2_pbr_blood.comp patches guides strictly on blood-covered pixels. */
			if (pt_wf_rr_guides_for_primary(width, height, params->pass->corners, params->diffuse, rr_imgs, &rr_flags))
				emit_rr_guides = 1;
			/* Wave 61A: Emit canonical 8 B/px REBLUR_GUIDE on BOTH AMD ReBLUR and NVIDIA DLSS-RR
			 * so wf_di_unified and wf_compose_rr share the single 8 B/px previous-frame geometric
			 * surface (-16 B/px read vs +8 B/px write = -8 B/px net DRAM on RTX 4090). */
			if (emit_rr_guides || pt_denoise_enabled())
			{
				uint32_t slot;

				if (frame_number != prim.reblur_guide_frame)
					prim.reblur_guide_slot ^= 1u;
				slot = prim.reblur_guide_slot & 1u;
				/* Wave 74C: Mark CONCURRENT so Window-2 async lt2_lights_air_mark.comp can
				 * read canonical 8 B/px reblur_guide_prev via LT2_IMAGE_PREVIOUS_INPUTS. */
				xgpu_vulkan_image_async_hint(1);
				prim.reblur_guide[slot] = xgpu_vulkan_lt2_image(
					prim.reblur_guide[slot], XGPU_VULKAN_FORMAT_RG32_UINT, width, height);
				xgpu_vulkan_image_async_hint(0);
				if (prim.reblur_guide[slot] && xgpu_vulkan_image_storage(prim.reblur_guide[slot]))
				{
					reblur_guide_img = prim.reblur_guide[slot];
					emit_reblur_guide = 1;
				}
			}
		}
	}
	/* Deduplicate by primary mode only (exclude transient fp_active so sniper scope
	 * toggles, vehicle entry, or death cams do not spam logs every transition). */
	log_tag = mode | 4;
	if (prim.logged_mode != log_tag)
	{
		prim.logged_mode = log_tag;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 primary: %s [PT-native]%s [Classify/16-Bucket] active (%ux%u, %u instances)",
			mode == 2 ? "GPU-driven VisBuf (HALO_PT_VISBUF=1)" : "Primary-Ray PT (HALO_PT_PRIMARY_RAYS=1)",
			fp_active ? " [FP-VisBuf]" : "",
			rect_w, rect_h, built_count);
	}

	/* Build Vulkan clip-space rows from Halo's raw D3D8 projection (Y-up -> Y-down, TAA jitter from
	pass->camera, reversed-Z when XGPU_VULKAN_REVERSED_DEPTH is active). */
	prim_build_vk_rows(vk_rows, params->pass->camera, params->world_to_clip);
	if (fp_active)
	{
		prim_build_vk_rows(fp_vk_rows, params->fp_camera, params->fp_world_to_clip);
		fp_near_z = params->fp_depth_range[0] >= 0.0f && params->fp_depth_range[0] <= 1.0f ?
			params->fp_depth_range[0] : 0.0f;
		fp_far_z = params->fp_depth_range[1] >= 0.0f && params->fp_depth_range[1] <= 1.0f ?
			params->fp_depth_range[1] : 1.0f;
		if (!(fp_far_z > fp_near_z))
		{
			fp_near_z = 0.0f;
			fp_far_z = 1.0f;
		}
		fp_vp_min_z = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - fp_far_z : fp_near_z;
		fp_vp_max_z = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - fp_near_z : fp_far_z;
	}

	near_z = params->world_depth_range[0] >= 0.0f && params->world_depth_range[0] <= 1.0f ?
		params->world_depth_range[0] : 0.0f;
	far_z = params->world_depth_range[1] >= 0.0f && params->world_depth_range[1] <= 1.0f ?
		params->world_depth_range[1] : 1.0f;
	if (!(far_z > near_z))
	{
		near_z = 0.0f;
		far_z = 1.0f;
	}
	vp_min_z = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - far_z : near_z;
	vp_max_z = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - near_z : far_z;
	memcpy(prim.last_vk_rows, vk_rows, sizeof(prim.last_vk_rows));
	memcpy(prim.last_camera, params->pass->camera, sizeof(prim.last_camera));
	prim.last_vp_min_z = vp_min_z;
	prim.last_vp_max_z = vp_max_z;
	prim.last_cam_valid = 1;

	scene_at = xgpu_vulkan_rt_scene_records_at();
	scene_copy = xgpu_vulkan_rt_scene_copy();
	scene_inst_base = scene_at + SCENE_INSTANCE_OFFSET + scene_copy * SCENE_INSTANCE_COPY;
	scene_prev_base = scene_inst_base + SCENE_INSTANCE_PREV_LOCAL_OFFSET;

	u = xgpu_vulkan_upload((uint32_t)sizeof(*u), 256u, &u_range);
	if (!u)
		return 0;
	memset(u, 0, sizeof(*u));
	memcpy(u->camera, params->pass->camera, sizeof(u->camera));
	memcpy(u->corners, params->pass->corners, sizeof(u->corners));
	u->rectangle[0] = x0;
	u->rectangle[1] = y0;
	u->rectangle[2] = x1;
	u->rectangle[3] = y1;
	u->scene_at[0] = scene_at;
	u->scene_at[1] = scene_copy;
	u->scene_at[2] = xgpu_vulkan_rt_eval_frame_at();
	u->scene_at[3] = xgpu_vulkan_rt_instances_at();
	memcpy(u->world_to_clip, params->world_to_clip, sizeof(u->world_to_clip));
	memcpy(u->prev_world_to_clip, params->prev_world_to_clip, sizeof(u->prev_world_to_clip));
	/* 6 inward-pointing frustum planes for Vulkan clip volume -w<=x<=w, -w<=y<=w, 0<=z<=w */
	prim_normalize_plane(u->frustum[0],
		vk_rows[3][0] + vk_rows[0][0], vk_rows[3][1] + vk_rows[0][1],
		vk_rows[3][2] + vk_rows[0][2], vk_rows[3][3] + vk_rows[0][3]);
	prim_normalize_plane(u->frustum[1],
		vk_rows[3][0] - vk_rows[0][0], vk_rows[3][1] - vk_rows[0][1],
		vk_rows[3][2] - vk_rows[0][2], vk_rows[3][3] - vk_rows[0][3]);
	prim_normalize_plane(u->frustum[2],
		vk_rows[3][0] + vk_rows[1][0], vk_rows[3][1] + vk_rows[1][1],
		vk_rows[3][2] + vk_rows[1][2], vk_rows[3][3] + vk_rows[1][3]);
	prim_normalize_plane(u->frustum[3],
		vk_rows[3][0] - vk_rows[1][0], vk_rows[3][1] - vk_rows[1][1],
		vk_rows[3][2] - vk_rows[1][2], vk_rows[3][3] - vk_rows[1][3]);
	prim_normalize_plane(u->frustum[4],
		vk_rows[2][0], vk_rows[2][1], vk_rows[2][2], vk_rows[2][3]);
	prim_normalize_plane(u->frustum[5],
		vk_rows[3][0] - vk_rows[2][0], vk_rows[3][1] - vk_rows[2][1],
		vk_rows[3][2] - vk_rows[2][2], vk_rows[3][3] - vk_rows[2][3]);
	/* depth_motion.xy carries viewport depth range (negative span = reversed-Z) for lt2_primary_depth.frag */
	u->depth_motion[0] = vp_min_z;
	u->depth_motion[1] = XGPU_VULKAN_REVERSED_DEPTH ? -(vp_max_z - vp_min_z) : (vp_max_z - vp_min_z);
	/* 0.5 / GUIDES_MOTION_RANGE (0.25) with D3D8 Y-up flip, matching material_draw.frag:260 */
	u->depth_motion[2] = 2.0f;
	u->depth_motion[3] = -2.0f;
	pt_flags = xgpu_vulkan_lt2_pt_native_flags();
	struct_mesh = xgpu_vulkan_rt_structure_mesh();
	if (!struct_mesh)
		struct_mesh = params->structure_mesh;
	u->counts[0] = built_count;
	u->counts[1] = params->prev_valid ? 1u : 0u;
	u->counts[2] = (xgpu_vulkan_pt_on() ? 1u : 0u) | 2u |
		((pt_flags & 1u) ? 4u : 0u) |
		((pt_flags & 2u) ? 8u : 0u) |
		(fp_active ? 16u : 0u) |
		(emit_reblur_guide ? 32u : 0u) |
		(emit_rr_guides ? 64u : 0u) |
		((emit_rr_guides && (rr_flags & 1u)) ? 128u : 0u) |
		((emit_rr_guides && (rr_flags & 2u)) ? 256u : 0u) |
		(emit_motion ? 512u : 0u) |
		(em_precleared ? 1024u : 0u) |
		((emit_rr_guides && (rr_flags & 4u)) ? 2048u : 0u) |
		((emit_rr_guides && em_precleared) ? 4096u : 0u);
	u->counts[3] = struct_mesh;
	if (fp_active)
	{
		memcpy(u->fp_camera, params->fp_camera, sizeof(u->fp_camera));
		memcpy(u->fp_world_to_clip, params->fp_world_to_clip, sizeof(u->fp_world_to_clip));
		memcpy(u->fp_prev_world_to_clip,
			params->fp_prev_valid ? params->fp_prev_world_to_clip : params->fp_world_to_clip,
			sizeof(u->fp_prev_world_to_clip));
		u->fp_depth_range[0] = fp_near_z;
		u->fp_depth_range[1] = fp_far_z;
		u->fp_depth_range[2] = 1.0f;
		u->fp_depth_range[3] = params->fp_prev_valid ? 1.0f : 0.0f;
	}
	else
	{
		u->fp_depth_range[0] = 0.0f;
		u->fp_depth_range[1] = 1.0f;
		u->fp_depth_range[2] = 0.0f;
		u->fp_depth_range[3] = 0.0f;
	}

	set0 = prim_alloc_set();
	if (!set0)
		return 0;

	pbr_mat_buf = xgpu_vulkan_lt2_materials_pbr_buffer();
	if (!pbr_mat_buf)
		pbr_mat_buf = prim.blank_pbr_mat_buf;

	ring_slot = prim.ring_slot++ & (PRIM_RING_SLOTS - 1u);
	heavy_tile_offset = 0u;
	indirect_offset = (VkDeviceSize)ring_slot * PRIM_INDIRECT_SLOT_BYTES;
	count_offset = (VkDeviceSize)ring_slot * PRIM_COUNT_SLOT_BYTES;
	heavy_indirect_offset = (VkDeviceSize)ring_slot * PRIM_HEAVY_INDIRECT_SLOT_BYTES;

	buf_info[0].buffer = u_range.buffer;
	buf_info[0].offset = u_range.offset;
	buf_info[0].range = sizeof(struct primary_uniforms);
	buf_info[1].buffer = xgpu_vulkan_buffer_handle(prim.heavy_tile_buf);
	buf_info[1].offset = heavy_tile_offset;
	buf_info[1].range = prim.heavy_tile_slot_bytes;
	buf_info[2].buffer = xgpu_vulkan_buffer_handle(prim.indirect_buf);
	buf_info[2].offset = indirect_offset;
	buf_info[2].range = PRIM_INDIRECT_SLOT_BYTES;
	buf_info[3].buffer = xgpu_vulkan_buffer_handle(prim.count_buf);
	buf_info[3].offset = count_offset;
	buf_info[3].range = 16u;
	buf_info[4].buffer = xgpu_vulkan_buffer_handle(prim.heavy_indirect_buf);
	buf_info[4].offset = heavy_indirect_offset;
	buf_info[4].range = PRIM_SHADE_BUCKETS * PRIM_BUCKET_INDIRECT_STRIDE;
	buf_info[5].buffer = xgpu_vulkan_buffer_handle(pbr_mat_buf);
	buf_info[5].offset = 0;
	buf_info[5].range = VK_WHOLE_SIZE;

	memset(img_info, 0, sizeof(img_info));
	for (c = 0; c < 13; c++)
		img_info[c].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	img_info[0].imageView = xgpu_vulkan_image_view(params->inputs);
	img_info[1].imageView = xgpu_vulkan_image_view(params->guides);
	img_info[2].imageView = xgpu_vulkan_image_view(params->diffuse);
	/* Binding 5 (out_reblur_guide, rg32ui): canonical 8 B/px ReBLUR guide (dummy_visbuf when inactive). */
	img_info[3].imageView = xgpu_vulkan_image_view(emit_reblur_guide ? reblur_guide_img : prim.dummy_visbuf);
	img_info[4].imageView = xgpu_vulkan_image_view(params->emission);
	/* Mode 2 visbuf has no STORAGE_BIT (enabling DCC); bind dummy_visbuf to unused binding 7. */
	img_info[5].imageView = xgpu_vulkan_image_view(mode == 2 ? prim.dummy_visbuf : visbuf);
	img_info[6].imageView = xgpu_vulkan_image_view(params->inputs);
	img_info[7].imageView = xgpu_vulkan_image_view(visbuf);
	if (mode == 2)
		img_info[7].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	/* Bindings 15..18 (out_rr_normal/diffuse/specular/depth): direct DLSS-RR guides (dummy_spec when inactive). */
	for (c = 0; c < 4; c++)
		img_info[8 + c].imageView = xgpu_vulkan_image_view(emit_rr_guides ? rr_imgs[c] : prim.dummy_spec);
	/* Binding 19 (out_motion, rg16f): direct RG16F motion vectors (dummy_motion when inactive). */
	img_info[12].imageView = xgpu_vulkan_image_view(emit_motion ? motion_img : prim.dummy_motion);

	memset(&as_write, 0, sizeof(as_write));
	as_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	as_write.accelerationStructureCount = 1;
	as_write.pAccelerationStructures = &tlas;

	memset(writes, 0, sizeof(writes));
	for (c = 0; c < 20; c++)
	{
		writes[c].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[c].dstSet = set0;
		writes[c].dstBinding = (uint32_t)c;
		writes[c].descriptorCount = 1;
	}
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	writes[0].pBufferInfo = &buf_info[0];
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	writes[1].pNext = &as_write;
	for (c = 0; c < 6; c++)
	{
		writes[2 + c].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[2 + c].pImageInfo = &img_info[c];
	}
	writes[8].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	writes[8].pImageInfo = &img_info[6];
	writes[9].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	writes[9].pImageInfo = &img_info[7];
	writes[10].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[10].pBufferInfo = &buf_info[1];
	writes[11].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[11].pBufferInfo = &buf_info[2];
	writes[12].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[12].pBufferInfo = &buf_info[3];
	writes[13].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[13].pBufferInfo = &buf_info[4];
	writes[14].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[14].pBufferInfo = &buf_info[5];
	for (c = 0; c < 4; c++)
	{
		writes[15 + c].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[15 + c].pImageInfo = &img_info[8 + c];
	}
	writes[19].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	writes[19].pImageInfo = &img_info[12];
	prim.vkUpdateDescriptorSets(prim.device, 20, writes, 0, NULL);

	read_count = 0u;
	if (mode == 1)
		read_imgs[read_count++] = params->inputs;
	read_imgs[read_count++] = params->depth;
	read_imgs[read_count++] = prim.dummy_spec;
	read_imgs[read_count++] = prim.dummy_visbuf;
	read_imgs[read_count++] = prim.dummy_motion;

	written_imgs[0] = params->inputs;
	written_imgs[1] = params->guides;
	written_imgs[2] = params->diffuse;
	written_imgs[3] = params->emission;
	written_imgs[4] = params->depth;
	written_imgs[5] = visbuf;
	written_count = 6u;
	if (emit_reblur_guide)
		written_imgs[written_count++] = reblur_guide_img;
	if (emit_rr_guides)
	{
		for (c = 0; c < 4; c++)
			if (rr_imgs[c] != params->diffuse)
				written_imgs[written_count++] = rr_imgs[c];
	}
	if (emit_motion)
		written_imgs[written_count++] = motion_img;

	xgpu_vulkan_outside_kernel(mode == 2 ? "lt2_visbuf_cull" : "lt2_pt_primary_trace");
	cmd = xgpu_vulkan_outside_begin(read_imgs, read_count, written_imgs, written_count);
	if (!cmd)
	{
		xgpu_vulkan_outside_kernel(NULL);
		return 0;
	}

	sets[0] = set0;
	sets[1] = hit_set;

	if (mode == 1)
	{
		VkRenderingAttachmentInfo depth_att, stencil_att;
		VkRenderingInfo rend;
		VkViewport vp;
		VkRect2D scissor;
		VkBufferMemoryBarrier bb;
		VkImageMemoryBarrier em_ib;
		VkClearColorValue em_zero;
		VkImageSubresourceRange em_range;
		int clear_em = (x0 == 0 && y0 == 0);

		/* 1. Reset 8-bucket indirect counts, fast-clear emission target (prevents stale emission
		 * feedback in decals, PBR blood, and DLSS-RR guides while VisBuf skips matte writes),
		 * and trace primary camera rays -> RG32_UINT visbuf. */
		prim_init_shade_indirect(cmd, heavy_indirect_offset);
		if (clear_em)
		{
			memset(&em_zero, 0, sizeof(em_zero));
			memset(&em_range, 0, sizeof(em_range));
			em_range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			em_range.levelCount = 1u;
			em_range.layerCount = 1u;
			prim.vkCmdClearColorImage(cmd, xgpu_vulkan_image_handle(params->emission),
				VK_IMAGE_LAYOUT_GENERAL, &em_zero, 1u, &em_range);
		}
		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prim.pipe_trace);
		prim.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prim.pipeline_layout, 0, 2, sets, 0, NULL);
		prim.vkCmdDispatch(cmd, tiles_x, tiles_y, 1u);

		memset(&bb, 0, sizeof(bb));
		bb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		bb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.buffer = xgpu_vulkan_buffer_handle(prim.heavy_indirect_buf);
		bb.offset = heavy_indirect_offset;
		bb.size = PRIM_SHADE_BUCKETS * PRIM_BUCKET_INDIRECT_STRIDE;
		memset(&em_ib, 0, sizeof(em_ib));
		em_ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		em_ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		em_ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		em_ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		em_ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		em_ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		em_ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		em_ib.image = xgpu_vulkan_image_handle(params->emission);
		em_ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		em_ib.subresourceRange.levelCount = 1u;
		em_ib.subresourceRange.layerCount = 1u;
		{
			VkMemoryBarrier mb;

			memset(&mb, 0, sizeof(mb));
			mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			prim.vkCmdPipelineBarrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				0, 1, &mb, 1, &bb, clear_em ? 1u : 0u, clear_em ? &em_ib : NULL);
		}
		xgpu_vulkan_work_timed(cmd, NULL, 1);

		/* 2. Classify & 8-bucket concurrent indirect compute shade -> G-buffer targets */
		prim_dispatch_classify_and_shade(cmd, sets, tiles_x, tiles_y, heavy_tile_offset, heavy_indirect_offset, 0u);

		xgpu_vulkan_work_timed(cmd, "lt2_pt_primary_depth", 0);
		prim_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

		/* 3. Fullscreen triangle depth-only pass (stencil == 0 preserves FP weapon depth) */
		memset(&depth_att, 0, sizeof(depth_att));
		depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		depth_att.imageView = ds_view;
		depth_att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		stencil_att = depth_att;

		memset(&rend, 0, sizeof(rend));
		rend.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		rend.renderArea.offset.x = x0;
		rend.renderArea.offset.y = y0;
		rend.renderArea.extent.width = rect_w;
		rend.renderArea.extent.height = rect_h;
		rend.layerCount = 1;
		rend.colorAttachmentCount = 0;
		rend.pDepthAttachment = &depth_att;
		rend.pStencilAttachment = &stencil_att;

		vp.x = (float)x0;
		vp.y = (float)y0;
		vp.width = (float)rect_w;
		vp.height = (float)rect_h;
		vp.minDepth = vp_min_z;
		vp.maxDepth = vp_max_z;
		scissor = rend.renderArea;

		prim.vkCmdBeginRendering(cmd, &rend);
		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipe_depth);
		prim.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipeline_layout, 0, 2, sets, 0, NULL);
		prim.vkCmdSetViewport(cmd, 0, 1, &vp);
		prim.vkCmdSetScissor(cmd, 0, 1, &scissor);
		prim.vkCmdDraw(cmd, 3u, 1u, 0u, 0u);
		prim.vkCmdEndRendering(cmd);
		xgpu_vulkan_work_timed(cmd, NULL, 1);
	}
	else
	{
		VkBuffer count_vk = xgpu_vulkan_buffer_handle(prim.count_buf);
		VkBuffer indirect_vk = xgpu_vulkan_buffer_handle(prim.indirect_buf);
		VkBuffer heavy_indirect_vk = xgpu_vulkan_buffer_handle(prim.heavy_indirect_buf);
		VkDeviceSize stream_stride_bytes = (VkDeviceSize)SCENE_INSTANCES_MOST * 16u;
		VkBufferMemoryBarrier bb[2];
		VkImageMemoryBarrier ib[3];
		VkClearColorValue em_zero;
		VkImageSubresourceRange em_range;
		VkRenderingAttachmentInfo color_att, depth_att, stencil_att;
		VkRenderingInfo rend;
		VkViewport vp, vp_fp;
		VkRect2D scissor;
		uint32_t sky_clear_mask;
		int row, col;

		/* 1. [lt2_visbuf_cull] Reset 4-stream draw counts and 16-bucket shade indirects.
		 * Wave 73A: Zero full-screen GENERAL vkCmdClearColorImage passes here — lt2_visbuf_classify.comp
		 * writes exact sky constants ONLY on sky pixels while lt2_pt_primary_shade_* unconditionally
		 * overwrites 100% of non-sky pixels (strictly disjoint pixels, zero WAW hazard). */
		prim.vkCmdFillBuffer(cmd, count_vk, count_offset, 16, 0u);
		prim_init_shade_indirect(cmd, heavy_indirect_offset);
		if (em_precleared)
		{
			memset(&em_zero, 0, sizeof(em_zero));
			memset(&em_range, 0, sizeof(em_range));
			em_range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			em_range.levelCount = 1u;
			em_range.layerCount = 1u;
			prim.vkCmdClearColorImage(cmd, xgpu_vulkan_image_handle(params->emission),
				VK_IMAGE_LAYOUT_GENERAL, &em_zero, 1u, &em_range);
			if (emit_rr_guides && rr_imgs[2])
			{
				VkClearColorValue rr_spec_zero;

				memset(&rr_spec_zero, 0, sizeof(rr_spec_zero));
				rr_spec_zero.float32[3] = 1.0f;
				prim.vkCmdClearColorImage(cmd, xgpu_vulkan_image_handle(rr_imgs[2]),
					VK_IMAGE_LAYOUT_GENERAL, &rr_spec_zero, 1u, &em_range);
			}
		}

		memset(bb, 0, sizeof(bb));
		bb[0].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		bb[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		bb[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		bb[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[0].buffer = count_vk;
		bb[0].offset = count_offset;
		bb[0].size = 16u;

		bb[1].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		bb[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		bb[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		bb[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[1].buffer = heavy_indirect_vk;
		bb[1].offset = heavy_indirect_offset;
		bb[1].size = PRIM_SHADE_BUCKETS * PRIM_BUCKET_INDIRECT_STRIDE;
		prim_buffer_barriers(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, bb, 2u);

		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prim.pipe_cull);
		prim.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prim.pipeline_layout, 0, 2, sets, 0, NULL);
		prim.vkCmdDispatch(cmd, (built_count + 63u) / 64u, 1u, 1u);

		memset(bb, 0, sizeof(bb));
		bb[0].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		bb[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		bb[0].dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
		bb[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[0].buffer = indirect_vk;
		bb[0].offset = indirect_offset;
		bb[0].size = PRIM_INDIRECT_SLOT_BYTES;

		bb[1].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		bb[1].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		bb[1].dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
		bb[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb[1].buffer = count_vk;
		bb[1].offset = count_offset;
		bb[1].size = 16u;
		prim_buffer_barriers(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, bb, 2u);
		xgpu_vulkan_work_timed(cmd, NULL, 1);

		/* 2. [lt2_visbuf_raster] Transition visbuf -> COLOR_ATTACHMENT_OPTIMAL (DCC fast clear +
		 * compressed writes) and depth -> DEPTH_STENCIL_ATTACHMENT_OPTIMAL (HTILE fast clear + HiZ),
		 * then rasterize 4 streams into RG32_UINT visbuf + native depth/stencil. */
		xgpu_vulkan_work_timed(cmd, "lt2_visbuf_raster", 0);
		memset(ib, 0, sizeof(ib));
		ib[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		ib[0].srcAccessMask = 0u;
		ib[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		ib[0].oldLayout = full_rect ? VK_IMAGE_LAYOUT_UNDEFINED : prim.visbuf_layout;
		ib[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		ib[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[0].image = xgpu_vulkan_image_handle(visbuf);
		ib[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ib[0].subresourceRange.levelCount = 1u;
		ib[0].subresourceRange.layerCount = 1u;

		ib[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		ib[1].srcAccessMask = (fp_active && full_rect) ? 0u :
			(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
		ib[1].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		ib[1].oldLayout = (fp_active && full_rect) ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
		ib[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		ib[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[1].image = xgpu_vulkan_image_handle(params->depth);
		ib[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		ib[1].subresourceRange.levelCount = 1u;
		ib[1].subresourceRange.layerCount = 1u;

		prim_image_barriers(cmd,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			ib, 2u);
		prim.visbuf_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

		memset(&color_att, 0, sizeof(color_att));
		color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		color_att.imageView = xgpu_vulkan_image_view(visbuf);
		color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

		memset(&depth_att, 0, sizeof(depth_att));
		depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		depth_att.imageView = ds_view;
		depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		/* When VisBuf owns FP weapon (fp_active), clear depth/stencil cleanly (reversed-Z far = 0.0).
		 * When !fp_active, preserve any D3D8-rasterized FP depth + stencil bit 0! */
		depth_att.loadOp = fp_active ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		depth_att.clearValue.depthStencil.depth = XGPU_VULKAN_REVERSED_DEPTH ? 0.0f : 1.0f;
		depth_att.clearValue.depthStencil.stencil = 0u;
		stencil_att = depth_att;

		memset(&rend, 0, sizeof(rend));
		rend.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		rend.renderArea.offset.x = x0;
		rend.renderArea.offset.y = y0;
		rend.renderArea.extent.width = rect_w;
		rend.renderArea.extent.height = rect_h;
		rend.layerCount = 1;
		rend.colorAttachmentCount = 1;
		rend.pColorAttachments = &color_att;
		rend.pDepthAttachment = &depth_att;
		rend.pStencilAttachment = &stencil_att;

		if (params->viewport[2] > 0.0f && params->viewport[3] > 0.0f)
		{
			vp.x = params->viewport[0];
			vp.y = params->viewport[1];
			vp.width = params->viewport[2];
			vp.height = params->viewport[3];
		}
		else
		{
			vp.x = (float)x0;
			vp.y = (float)y0;
			vp.width = (float)rect_w;
			vp.height = (float)rect_h;
		}
		vp.minDepth = vp_min_z;
		vp.maxDepth = vp_max_z;
		scissor = rend.renderArea;

		prim.vkCmdBeginRendering(cmd, &rend);
		prim.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipeline_layout, 0, 2, sets, 0, NULL);
		prim.vkCmdSetScissor(cmd, 0, 1, &scissor);

		/* Stream 3 (FP Weapon) drawn FIRST into clean depth so FP never clips into nearby walls
		 * and marks stencil bit 0 = 1 for Hardware Early-Stencil rejection of all world streams! */
		if (fp_active)
		{
			vp_fp = vp;
			vp_fp.minDepth = fp_vp_min_z;
			vp_fp.maxDepth = fp_vp_max_z;
			memset(&push, 0, sizeof(push));
			for (row = 0; row < 4; row++)
				for (col = 0; col < 4; col++)
					push.world_to_clip[col * 4 + row] = fp_vk_rows[row][col];
			push.scene_instance_base = scene_inst_base;
			push.scene_prev_base = scene_prev_base;
			push.flags = 1u; /* is_fp */
			push.structure_mesh = struct_mesh;

			prim.vkCmdSetViewport(cmd, 0, 1, &vp_fp);
			prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipe_visbuf_fp);
			prim.vkCmdPushConstants(cmd, prim.pipeline_layout,
				VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(push), &push);
			prim.vkCmdDrawIndirectCount(cmd, indirect_vk, indirect_offset + 3u * stream_stride_bytes,
				count_vk, count_offset + 3u * 4u, SCENE_INSTANCES_MOST, 16u);
		}

		/* World Streams 0, 1, 2 (stencil bit 0 == 0 preserves FP weapon pixels) */
		memset(&push, 0, sizeof(push));
		for (row = 0; row < 4; row++)
			for (col = 0; col < 4; col++)
				push.world_to_clip[col * 4 + row] = vk_rows[row][col];
		push.scene_instance_base = scene_inst_base;
		push.scene_prev_base = scene_prev_base;
		push.flags = 2u; /* opaque_only */
		push.structure_mesh = struct_mesh;

		prim.vkCmdSetViewport(cmd, 0, 1, &vp);
		prim.vkCmdPushConstants(cmd, prim.pipeline_layout,
			VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
			0, (uint32_t)sizeof(push), &push);

		/* Stream 0: World Opaque BSP (lean opaque VS + CW backface cull + Hardware Early-Z) */
		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipe_visbuf_opaque_bsp);
		prim.vkCmdDrawIndirectCount(cmd, indirect_vk, indirect_offset, count_vk, count_offset,
			SCENE_INSTANCES_MOST, 16u);

		/* Stream 1: World Opaque Models (lean opaque VS + CCW backface cull + Hardware Early-Z) */
		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipe_visbuf_opaque_model);
		prim.vkCmdDrawIndirectCount(cmd, indirect_vk, indirect_offset + 1u * stream_stride_bytes,
			count_vk, count_offset + 1u * 4u, SCENE_INSTANCES_MOST, 16u);

		/* Stream 2: World Cutout / Two-Sided / Neg-Det (per-material cull + animated alpha test) */
		push.flags = 0u;
		prim.vkCmdPushConstants(cmd, prim.pipeline_layout,
			VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
			0, (uint32_t)sizeof(push), &push);
		prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipe_visbuf_cutout);
		prim.vkCmdDrawIndirectCount(cmd, indirect_vk, indirect_offset + 2u * stream_stride_bytes,
			count_vk, count_offset + 2u * 4u, SCENE_INSTANCES_MOST, 16u);

		prim.vkCmdEndRendering(cmd);

		/* Transition visbuf -> SHADER_READ_ONLY_OPTIMAL (keeps DCC compressed during compute reads;
		 * depth stays in DEPTH_STENCIL_ATTACHMENT_OPTIMAL until after compute shade so shade never stalls
		 * on depth layout transition). */
		memset(&ib[0], 0, sizeof(ib[0]));
		ib[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		ib[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		ib[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		ib[0].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		ib[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		ib[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[0].image = xgpu_vulkan_image_handle(visbuf);
		ib[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ib[0].subresourceRange.levelCount = 1u;
		ib[0].subresourceRange.layerCount = 1u;
		if (em_precleared)
		{
			uint32_t ib_n = 2u;

			memset(&ib[1], 0, sizeof(ib[1]));
			ib[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			ib[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			ib[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			ib[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			ib[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
			ib[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			ib[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			ib[1].image = xgpu_vulkan_image_handle(params->emission);
			ib[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			ib[1].subresourceRange.levelCount = 1u;
			ib[1].subresourceRange.layerCount = 1u;
			if (emit_rr_guides && rr_imgs[2])
			{
				ib[2] = ib[1];
				ib[2].image = xgpu_vulkan_image_handle(rr_imgs[2]);
				ib_n = 3u;
			}
			prim_image_barriers(cmd,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, ib, ib_n);
		}
		else
		{
			prim_image_barriers(cmd,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, ib, 1u);
		}
		prim.visbuf_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		xgpu_vulkan_work_timed(cmd, NULL, 1);

		/* 3. [lt2_visbuf_classify + lt2_visbuf_shade] Lean tile classification (writing exact sky
		 * constants on sky pixels when Mode 2 owns the frame) -> 16 concurrent buckets */
		sky_clear_mask = 0u;
		if (!params->fp_d3d8_drawn)
		{
			sky_clear_mask = PRIM_SKY_CLEAR_INPUTS | (em_precleared ? 0u : PRIM_SKY_CLEAR_EMISSION);
			if (emit_reblur_guide)
				sky_clear_mask |= PRIM_SKY_CLEAR_REBLUR;
			if (emit_rr_guides)
				sky_clear_mask |= PRIM_SKY_CLEAR_RR | (em_precleared ? 32u : 0u);
			if (emit_motion)
				sky_clear_mask |= PRIM_SKY_CLEAR_MOTION;
		}
		prim_dispatch_classify_and_shade(cmd, sets, tiles_x, tiles_y, heavy_tile_offset, heavy_indirect_offset,
			sky_clear_mask);

		/* 4. Restore params->depth -> VK_IMAGE_LAYOUT_GENERAL for clutter & downstream passes, and
		 * run Mode 2 GPU-indirect 3D terrain micro-clutter under its own kernel timer when PVS visible. */

		memset(&ib[0], 0, sizeof(ib[0]));
		ib[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		ib[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		ib[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
			VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
			VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		ib[0].oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		ib[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
		ib[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		ib[0].image = xgpu_vulkan_image_handle(params->depth);
		ib[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		ib[0].subresourceRange.levelCount = 1u;
		ib[0].subresourceRange.layerCount = 1u;

		if (do_clutter)
		{
			struct xgpu_terrain_clutter_mode2_params clutter;
			VkMemoryBarrier mb;

			xgpu_vulkan_work_timed(cmd, "lt2_clutter_mode2", 0);
			memset(&mb, 0, sizeof(mb));
			mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
				VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			prim.vkCmdPipelineBarrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
				VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
				VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
				0, 1, &mb, 0, NULL, 1, &ib[0]);

			memset(&clutter, 0, sizeof(clutter));
			clutter.cmd = (void *)cmd;
			clutter.depth = params->depth;
			clutter.diffuse = params->diffuse;
			clutter.emission = params->emission;
			clutter.inputs = params->inputs;
			clutter.guides = params->guides;
			clutter.reblur_guide = emit_reblur_guide ? reblur_guide_img : NULL;
			if (emit_rr_guides)
			{
				for (c = 0; c < 4; c++)
					clutter.rr_guides[c] = (c == 1 && rr_imgs[1] == params->diffuse)
						? prim.dummy_spec : rr_imgs[c];
			}
			clutter.motion = emit_motion ? motion_img : NULL;
			clutter.guide_flags = (emit_reblur_guide ? 1u : 0u) |
				(emit_rr_guides ? 2u : 0u) |
				((emit_rr_guides && (rr_flags & 1u)) ? 4u : 0u) |
				((emit_rr_guides && (rr_flags & 2u)) ? 8u : 0u) |
				(emit_motion ? 16u : 0u) |
				((emit_rr_guides && (rr_flags & 4u)) ? 32u : 0u);
			memcpy(clutter.world_to_clip, vk_rows, sizeof(clutter.world_to_clip));
			memcpy(clutter.prev_world_to_clip, params->prev_world_to_clip, sizeof(clutter.prev_world_to_clip));
			memcpy(clutter.frustum, u->frustum, sizeof(clutter.frustum));
			clutter.cam_eye[0] = params->pass->camera[0][0];
			clutter.cam_eye[1] = params->pass->camera[0][1];
			clutter.cam_eye[2] = params->pass->camera[0][2];
			clutter.viewport[0] = vp.x;
			clutter.viewport[1] = vp.y;
			clutter.viewport[2] = vp.width;
			clutter.viewport[3] = vp.height;
			clutter.rectangle[0] = x0;
			clutter.rectangle[1] = y0;
			clutter.rectangle[2] = x1;
			clutter.rectangle[3] = y1;
			clutter.prev_valid = params->prev_valid;
			clutter.inputs_depth_valid = 1;
			(void)xgpu_vulkan_terrain_clutter_draw_mode2(&clutter);
			xgpu_vulkan_work_timed(cmd, NULL, 1);
		}
		else
		{
			prim_image_barriers(cmd,
				VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
				VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
				VK_PIPELINE_STAGE_TRANSFER_BIT,
				&ib[0], 1u);
		}
	}

	xgpu_vulkan_outside_end(cmd);
	xgpu_vulkan_outside_kernel(NULL);
	if (emit_reblur_guide)
	{
		prim.reblur_guide_frame = frame_number;
		prim.reblur_guide_w = width;
		prim.reblur_guide_h = height;
		prim.reblur_guide_rect[0] = x0;
		prim.reblur_guide_rect[1] = y0;
		prim.reblur_guide_rect[2] = x1;
		prim.reblur_guide_rect[3] = y1;
		prim.reblur_guide_curr = reblur_guide_img;
	}
	if (emit_rr_guides)
	{
		prim.rr_guides_frame = frame_number;
		prim.rr_guides_w = width;
		prim.rr_guides_h = height;
		prim.rr_guides_rect[0] = x0;
		prim.rr_guides_rect[1] = y0;
		prim.rr_guides_rect[2] = x1;
		prim.rr_guides_rect[3] = y1;
		prim.rr_guides_valid = 1;
	}
	motion_consecutive = (prim.last_draw_frame + 1u == frame_number);
	prim.last_draw_frame = frame_number;
	if (emit_motion && params->prev_valid && motion_consecutive)
	{
		prim.motion_frame = frame_number;
		prim.motion_w = width;
		prim.motion_h = height;
		prim.motion_rect[0] = x0;
		prim.motion_rect[1] = y0;
		prim.motion_rect[2] = x1;
		prim.motion_rect[3] = y1;
		prim.motion_valid = 1;
	}
	return 1;
}

/* ---------- Canonical Refined-Mesh Active Camouflage Layer Raster */

struct primary_camo_push
{
	float model_to_clip[16];
	float view_right_refract[4];
	float view_up_intensity[4];
	float cam_obj_falloff[4];
	uint32_t meta_tint[4];
};
_Static_assert(sizeof(struct primary_camo_push) == 128u, "CamoRefinedPush fits 128B Vulkan min push constants");

static VkPipeline prim_make_camo_refined_pipeline(VkFormat depth_fmt)
{
	VkShaderModule vs = xgpu_vulkan_lt2_kernel("lt2_pt_camo_refined.vert");
	VkShaderModule fs = xgpu_vulkan_lt2_kernel("lt2_pt_camo_refined.frag");
	VkPipelineShaderStageCreateInfo stages[2];
	VkPipelineVertexInputStateCreateInfo vi;
	VkPipelineInputAssemblyStateCreateInfo ia;
	VkPipelineViewportStateCreateInfo vp;
	VkPipelineRasterizationStateCreateInfo rs;
	VkPipelineMultisampleStateCreateInfo ms;
	VkPipelineDepthStencilStateCreateInfo ds;
	VkPipelineColorBlendAttachmentState cb_att;
	VkPipelineColorBlendStateCreateInfo cb;
	VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dyn;
	VkFormat color_fmt = VK_FORMAT_R32G32B32A32_UINT;
	VkPipelineRenderingCreateInfo rend;
	VkGraphicsPipelineCreateInfo info;
	VkPipeline pipe = VK_NULL_HANDLE;

	if (!vs || !fs || !prim.camo_pipeline_layout || depth_fmt == VK_FORMAT_UNDEFINED)
		return VK_NULL_HANDLE;

	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vs;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fs;
	stages[1].pName = "main";

	memset(&vi, 0, sizeof(vi));
	vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

	memset(&ia, 0, sizeof(ia));
	ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset(&vp, 0, sizeof(vp));
	vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	vp.viewportCount = 1;
	vp.scissorCount = 1;

	memset(&rs, 0, sizeof(rs));
	rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_BACK_BIT;
	rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	/* Small self-depth nudge ensures zero ULP Z-fighting when partially cloaked
	(0 < intensity < 0.99) over the exact same VisBuf refined mesh depth. */
	rs.depthBiasEnable = VK_TRUE;
	rs.depthBiasConstantFactor = XGPU_VULKAN_REVERSED_DEPTH ? 2.0f : -2.0f;
	rs.depthBiasSlopeFactor = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f : -1.0f;
	rs.lineWidth = 1.0f;

	memset(&ms, 0, sizeof(ms));
	ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	memset(&ds, 0, sizeof(ds));
	ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = XGPU_VULKAN_REVERSED_DEPTH ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
	/* Respect FP weapon stencil bit 0 so 3P cloaked units never draw over the player's hands/weapon. */
	ds.stencilTestEnable = VK_TRUE;
	ds.front.failOp = VK_STENCIL_OP_KEEP;
	ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
	ds.front.passOp = VK_STENCIL_OP_KEEP;
	ds.front.compareOp = VK_COMPARE_OP_EQUAL;
	ds.front.compareMask = 1u;
	ds.front.writeMask = 0u;
	ds.front.reference = 0u;
	ds.back = ds.front;

	memset(&cb_att, 0, sizeof(cb_att));
	cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
		VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

	memset(&cb, 0, sizeof(cb));
	cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	cb.attachmentCount = 1;
	cb.pAttachments = &cb_att;

	memset(&dyn, 0, sizeof(dyn));
	dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dyn.dynamicStateCount = 2;
	dyn.pDynamicStates = dyn_states;

	memset(&rend, 0, sizeof(rend));
	rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rend.colorAttachmentCount = 1;
	rend.pColorAttachmentFormats = &color_fmt;
	rend.depthAttachmentFormat = depth_fmt;
	rend.stencilAttachmentFormat = depth_fmt;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.pNext = &rend;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vi;
	info.pInputAssemblyState = &ia;
	info.pViewportState = &vp;
	info.pRasterizationState = &rs;
	info.pMultisampleState = &ms;
	info.pDepthStencilState = &ds;
	info.pColorBlendState = &cb;
	info.pDynamicState = &dyn;
	info.layout = prim.camo_pipeline_layout;

	{
		VkResult res;

		if (prim.cache)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = prim.vkCreateGraphicsPipelines(prim.device, prim.cache, 1, &info, NULL, &pipe);
		if (prim.cache)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 camo: failed to build refined camo pipeline");
			return VK_NULL_HANDLE;
		}
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static int prim_inv_3x4(const float in[3][4], float out[3][4])
{
	float det = in[0][0] * (in[1][1] * in[2][2] - in[1][2] * in[2][1]) -
		in[0][1] * (in[1][0] * in[2][2] - in[1][2] * in[2][0]) +
		in[0][2] * (in[1][0] * in[2][1] - in[1][1] * in[2][0]);
	float inv;
	int r, c;

	if (!(fabsf(det) > 1.0e-12f))
		return 0;
	inv = 1.0f / det;
	out[0][0] = (in[1][1] * in[2][2] - in[1][2] * in[2][1]) * inv;
	out[0][1] = (in[0][2] * in[2][1] - in[0][1] * in[2][2]) * inv;
	out[0][2] = (in[0][1] * in[1][2] - in[0][2] * in[1][1]) * inv;
	out[1][0] = (in[1][2] * in[2][0] - in[1][0] * in[2][2]) * inv;
	out[1][1] = (in[0][0] * in[2][2] - in[0][2] * in[2][0]) * inv;
	out[1][2] = (in[0][2] * in[1][0] - in[0][0] * in[1][2]) * inv;
	out[2][0] = (in[1][0] * in[2][1] - in[1][1] * in[2][0]) * inv;
	out[2][1] = (in[0][1] * in[2][0] - in[0][0] * in[2][1]) * inv;
	out[2][2] = (in[0][0] * in[1][1] - in[0][1] * in[1][0]) * inv;
	for (r = 0; r < 3; r++)
	{
		out[r][3] = 0.0f;
		for (c = 0; c < 3; c++)
			out[r][3] -= out[r][c] * in[c][3];
	}
	return 1;
}

static uint32_t prim_pack_unorm4x8(float r, float g, float b, float a)
{
	float vals[4] = { r, g, b, a };
	uint32_t out = 0u;
	int k;

	for (k = 0; k < 4; k++)
	{
		float v = vals[k] < 0.0f ? 0.0f : vals[k] > 1.0f ? 1.0f : vals[k];
		uint32_t u = (uint32_t)lrintf(v * 255.0f);

		if (u > 255u)
			u = 255u;
		out |= u << (k * 8);
	}
	return out;
}

int xgpu_vulkan_lt2_pt_camo_draw_refined(struct xgpu_vulkan_image *layer,
	struct xgpu_vulkan_image *depth, const int32_t viewport[4], const int32_t scissor[4],
	int clear_layer, const struct xgpu_vulkan_lt2_camo_refined_draw *draws, uint32_t draw_count)
{
	VkDescriptorSet hit_set;
	VkFormat depth_fmt;
	VkImageView ds_view;
	VkCommandBuffer cmd;
	struct xgpu_vulkan_image *imgs[2];
	VkImageMemoryBarrier ib[2];
	VkRenderingAttachmentInfo color_att, depth_att, stencil_att;
	VkRenderingInfo rend;
	VkViewport vp;
	VkRect2D sc;
	const struct xgpu_vulkan_image_description *desc;
	float cam_right[3], cam_up[3], rlen, ulen;
	uint32_t i;

	if (!layer || !depth || !viewport || !scissor || !draws || !draw_count || !prim.last_cam_valid)
		return 0;
	if (!prim_init())
		return 0;
	prim_check_reloads();
	hit_set = xgpu_vulkan_rt_hit_set();
	if (!hit_set)
		return 0;
	depth_fmt = xgpu_vulkan_image_format(depth);
	ds_view = prim_depth_stencil_view(depth);
	if (!ds_view || depth_fmt == VK_FORMAT_UNDEFINED)
		return 0;
	if (!prim.pipe_camo_refined || prim.pipe_camo_fmt != depth_fmt)
	{
		prim_drop_pipeline(&prim.pipe_camo_refined);
		prim.pipe_camo_refined = prim_make_camo_refined_pipeline(depth_fmt);
		prim.pipe_camo_fmt = prim.pipe_camo_refined ? depth_fmt : VK_FORMAT_UNDEFINED;
	}
	if (!prim.pipe_camo_refined)
		return 0;

	desc = xgpu_vulkan_image_description(layer);
	if (!desc || !desc->width || !desc->height)
		return 0;

	/* Normalize camera right (+X) and up (-camera[3], since camera[3] points down in Vulkan). */
	cam_right[0] = prim.last_camera[2][0];
	cam_right[1] = prim.last_camera[2][1];
	cam_right[2] = prim.last_camera[2][2];
	rlen = sqrtf(cam_right[0] * cam_right[0] + cam_right[1] * cam_right[1] + cam_right[2] * cam_right[2]);
	if (rlen > 1.0e-6f)
	{
		cam_right[0] /= rlen;
		cam_right[1] /= rlen;
		cam_right[2] /= rlen;
	}
	cam_up[0] = -prim.last_camera[3][0];
	cam_up[1] = -prim.last_camera[3][1];
	cam_up[2] = -prim.last_camera[3][2];
	ulen = sqrtf(cam_up[0] * cam_up[0] + cam_up[1] * cam_up[1] + cam_up[2] * cam_up[2]);
	if (ulen > 1.0e-6f)
	{
		cam_up[0] /= ulen;
		cam_up[1] /= ulen;
		cam_up[2] /= ulen;
	}

	imgs[0] = layer;
	imgs[1] = depth;
	xgpu_vulkan_outside_kernel("lt2_pt_camo_refined");
	cmd = xgpu_vulkan_outside_begin(imgs, 2u, imgs, 2u);
	if (!cmd)
	{
		xgpu_vulkan_outside_kernel(NULL);
		return 0;
	}

	memset(ib, 0, sizeof(ib));
	ib[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	ib[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	ib[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	ib[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	ib[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	ib[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	ib[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	ib[0].image = xgpu_vulkan_image_handle(layer);
	ib[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	ib[0].subresourceRange.levelCount = 1u;
	ib[0].subresourceRange.layerCount = 1u;

	ib[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	ib[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	ib[1].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	ib[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	ib[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	ib[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	ib[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	ib[1].image = xgpu_vulkan_image_handle(depth);
	ib[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	ib[1].subresourceRange.levelCount = 1u;
	ib[1].subresourceRange.layerCount = 1u;

	prim_image_barriers(cmd,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
		ib, 2u);

	memset(&color_att, 0, sizeof(color_att));
	color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	color_att.imageView = xgpu_vulkan_image_view(layer);
	color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	color_att.loadOp = clear_layer ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
	color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

	memset(&depth_att, 0, sizeof(depth_att));
	depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	depth_att.imageView = ds_view;
	depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	stencil_att = depth_att;

	memset(&rend, 0, sizeof(rend));
	rend.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rend.renderArea.offset.x = 0;
	rend.renderArea.offset.y = 0;
	rend.renderArea.extent.width = desc->width;
	rend.renderArea.extent.height = desc->height;
	rend.layerCount = 1u;
	rend.colorAttachmentCount = 1u;
	rend.pColorAttachments = &color_att;
	rend.pDepthAttachment = &depth_att;
	rend.pStencilAttachment = &stencil_att;

	vp.x = (float)viewport[0];
	vp.y = (float)viewport[1];
	vp.width = (float)(viewport[2] - viewport[0]);
	vp.height = (float)(viewport[3] - viewport[1]);
	vp.minDepth = prim.last_vp_min_z;
	vp.maxDepth = prim.last_vp_max_z;

	sc.offset.x = scissor[0];
	sc.offset.y = scissor[1];
	sc.extent.width = (uint32_t)(scissor[2] - scissor[0]);
	sc.extent.height = (uint32_t)(scissor[3] - scissor[1]);

	prim.vkCmdBeginRendering(cmd, &rend);
	prim.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.pipe_camo_refined);
	prim.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prim.camo_pipeline_layout, 0, 1, &hit_set, 0, NULL);
	prim.vkCmdSetViewport(cmd, 0, 1, &vp);
	prim.vkCmdSetScissor(cmd, 0, 1, &sc);

	for (i = 0; i < draw_count; i++)
	{
		const struct xgpu_vulkan_lt2_camo_refined_draw *d = &draws[i];
		struct primary_camo_push push;
		float m[4][4], inv[3][4];
		float obj_r[3], obj_u[3], l;
		int r, c;

		if (!d->triangle_count)
			continue;
		/* Compose row-major model_to_clip = last_vk_rows * root_transform, then pack column-major for GLSL mat4. */
		for (r = 0; r < 4; r++)
		{
			for (c = 0; c < 3; c++)
			{
				m[r][c] = prim.last_vk_rows[r][0] * d->root_transform[0][c] +
					prim.last_vk_rows[r][1] * d->root_transform[1][c] +
					prim.last_vk_rows[r][2] * d->root_transform[2][c];
			}
			m[r][3] = prim.last_vk_rows[r][0] * d->root_transform[0][3] +
				prim.last_vk_rows[r][1] * d->root_transform[1][3] +
				prim.last_vk_rows[r][2] * d->root_transform[2][3] +
				prim.last_vk_rows[r][3];
		}
		for (c = 0; c < 4; c++)
			for (r = 0; r < 4; r++)
				push.model_to_clip[c * 4 + r] = m[r][c];

		if (!prim_inv_3x4(d->root_transform, inv))
			continue;
		/* Normal matrix inverse transpose: since N_world = M_rot * N_obj, dot(N_world, cam_axis) = dot(N_obj, M_rot^T * cam_axis). */
		for (c = 0; c < 3; c++)
		{
			obj_r[c] = d->root_transform[0][c] * cam_right[0] +
				d->root_transform[1][c] * cam_right[1] +
				d->root_transform[2][c] * cam_right[2];
			obj_u[c] = d->root_transform[0][c] * cam_up[0] +
				d->root_transform[1][c] * cam_up[1] +
				d->root_transform[2][c] * cam_up[2];
		}
		l = sqrtf(obj_r[0] * obj_r[0] + obj_r[1] * obj_r[1] + obj_r[2] * obj_r[2]);
		if (l > 1.0e-6f) { obj_r[0] /= l; obj_r[1] /= l; obj_r[2] /= l; }
		l = sqrtf(obj_u[0] * obj_u[0] + obj_u[1] * obj_u[1] + obj_u[2] * obj_u[2]);
		if (l > 1.0e-6f) { obj_u[0] /= l; obj_u[1] /= l; obj_u[2] /= l; }

		push.view_right_refract[0] = obj_r[0];
		push.view_right_refract[1] = obj_r[1];
		push.view_right_refract[2] = obj_r[2];
		push.view_right_refract[3] = d->refract_scale;

		push.view_up_intensity[0] = obj_u[0];
		push.view_up_intensity[1] = obj_u[1];
		push.view_up_intensity[2] = obj_u[2];
		push.view_up_intensity[3] = d->intensity;

		for (r = 0; r < 3; r++)
		{
			push.cam_obj_falloff[r] = inv[r][0] * prim.last_camera[0][0] +
				inv[r][1] * prim.last_camera[0][1] +
				inv[r][2] * prim.last_camera[0][2] +
				inv[r][3];
		}
		push.cam_obj_falloff[3] = d->distance_falloff;

		push.meta_tint[0] = d->corners_at;
		push.meta_tint[1] = d->skinned_at;
		push.meta_tint[2] = prim_pack_unorm4x8(d->tint[0], d->tint[1], d->tint[2], 1.0f);
		push.meta_tint[3] = d->edge_density_tint ? 1u : 0u;

		prim.vkCmdPushConstants(cmd, prim.camo_pipeline_layout,
			VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
		prim.vkCmdDraw(cmd, d->triangle_count * 3u, 1u, 0u, 0u);
	}

	prim.vkCmdEndRendering(cmd);

	ib[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	ib[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
		VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	ib[0].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	ib[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;

	ib[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	ib[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	ib[1].oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	ib[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;

	prim_image_barriers(cmd,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
		ib, 2u);

	xgpu_vulkan_outside_end(cmd);
	xgpu_vulkan_outside_kernel(NULL);
	if (!prim.said_camo_refined)
	{
		prim.said_camo_refined = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 camo: canonical refined skinned mesh active-camo refraction active");
	}
	return 1;
}
