/*
XGPU_VULKAN_LT2.C

The new ray-traced lighting pipeline's frame and its kernels' dispatch
(xgpu_vulkan_lt2.h, docs/lt2.md): the frame lane's. Its kernels are compute
kernels with a pipeline layout of their own (lt/lt2_common.glsl), not draws of
the game's draw path: every image and buffer by its slot, written as storage,
the counts of a sparse pass's launch the GPU's own (an indirect dispatch).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt.h"
#include "host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Static_assert(sizeof(struct xgpu_world_ao_pass) == 15 * 16, "the world AO pass as lt2_common.glsl's rows");
_Static_assert(sizeof(struct xgpu_vulkan_lt2_common) == (15 + 6 + LT2_LANES) * 16, "the uniforms as lt2_common.glsl's");

#define LT2_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
	F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateSampler) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdDispatchIndirect) \
	F(vkCmdFillBuffer)

/* the descriptor pools in turn: one a frame in flight and more, each reset
once the GPU is done with the submission that last used it */
#define LT2_POOLS 8
#define LT2_POOL_SETS 64
#define LT2_KERNELS_MOST 64

static struct
{
	int read, on, view;
	int made, failed;
	VkDevice device;
	VkPipelineCache cache;
#define X(name) PFN_##name name;
	LT2_FUNCTIONS(X)
#undef X
	VkDescriptorSetLayout layout;
	VkPipelineLayout pipeline_layout;
	VkSampler sampler;
	VkDescriptorPool pools[LT2_POOLS];
	uint64_t pool_used[LT2_POOLS];
	int pool;
	struct
	{
		const char *source;
		VkShaderModule module;
		VkPipeline pipeline;
	} kernels[LT2_KERNELS_MOST];
	/* the stand-ins of an empty slot, and the buffer's */
	struct xgpu_vulkan_image *blank_float, *blank_uint;
	struct xgpu_vulkan_buffer *blank_buffer;
	struct xgpu_vulkan_image *final;
	int said_none, said_drawn;
} lt2;

/* the frame lane's per-frame state (frame->internal) */
struct lt2_internal
{
	struct xgpu_vulkan_image *images[LT2_IMAGES];
	struct xgpu_vulkan_buffer *buffers[LT2_BUFFERS];
	struct xgpu_vulkan_range uniforms;
	int uniforms_ok;
};

int xgpu_vulkan_lt2_on(void)
{
	if (!lt2.read)
	{
		const char *given = getenv("HALO_LT2"), *view = getenv("HALO_LT2_VIEW");
		static const char *const views[] = { "none", "vis", "still", "direct", "movers", "reflect", "lights" };
		int k;

		lt2.read = 1;
		lt2.on = given && atoi(given) > 0;
		for (k = 0; view && k < (int)(sizeof(views) / sizeof(views[0])); k++)
			if (!strcmp(view, views[k]))
				lt2.view = k;
		if (lt2.on)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the new lighting pipeline (HALO_LT2=1)%s%s", lt2.view ? ", view " : "",
				lt2.view ? views[lt2.view] : "");
	}
	return lt2.on;
}

int xgpu_vulkan_lt2_view(void)
{
	(void)xgpu_vulkan_lt2_on();
	return lt2.view;
}

/* ---------- the layout, made once */

static int lt2_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkDescriptorSetLayoutBinding bindings[8];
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
#define X(name) lt2.name = (PFN_##name)device.get_device_proc_addr(device.device, #name); if (!lt2.name) return 0;
	LT2_FUNCTIONS(X)
#undef X
	if (!xgpu_vulkan_rt_hit_layout())
		return 0;
	memset(bindings, 0, sizeof(bindings));
	for (k = 0; k < 8; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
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
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout_info.bindingCount = 8;
	layout_info.pBindings = bindings;
	if (lt2.vkCreateDescriptorSetLayout(lt2.device, &layout_info, NULL, &lt2.layout) != VK_SUCCESS)
		return 0;
	layouts[0] = lt2.layout;
	layouts[1] = xgpu_vulkan_rt_hit_layout();
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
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

		sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		sizes[0].descriptorCount = LT2_POOL_SETS;
		sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		sizes[1].descriptorCount = LT2_POOL_SETS;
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
	/* (the stand-ins: 1x1, zeros, sampled and storage) */
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_STORAGE;
	description.width = description.height = 1;
	description.depth_or_layers = description.levels = 1;
	description.format = XGPU_VULKAN_FORMAT_RGBA16F;
	lt2.blank_float = xgpu_vulkan_image_create(&description);
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	lt2.blank_uint = xgpu_vulkan_image_create(&description);
	lt2.blank_buffer = xgpu_vulkan_buffer_create_device(256);
	if (!lt2.blank_float || !lt2.blank_uint || !lt2.blank_buffer)
		return 0;
	lt2.failed = 0;
	lt2.made = 1;
	return 1;
}

/* whether an image's texels are unsigned integers (the uint arrays') */
static int lt2_uint(const struct xgpu_vulkan_image *image)
{
	VkFormat format = xgpu_vulkan_image_format(image);

	return format == VK_FORMAT_R32G32B32A32_UINT || format == VK_FORMAT_R32G32_UINT || format == VK_FORMAT_R32_UINT ||
		format == VK_FORMAT_R16G16B16A16_UINT || format == VK_FORMAT_R8G8B8A8_UINT;
}

/* ---------- kernels */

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
		lt2.kernels[k].source = kernel;
	}
	if (!lt2.kernels[k].pipeline && make && lt2_make())
	{
		VkComputePipelineCreateInfo info;

		lt2.kernels[k].module = xgpu_vulkan_lt2_kernel(kernel);
		if (!lt2.kernels[k].module)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: no kernel %s", kernel);
			return -1;
		}
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2.kernels[k].module;
		info.stage.pName = "main";
		info.layout = lt2.pipeline_layout;
		if (lt2.vkCreateComputePipelines(lt2.device, lt2.cache, 1, &info, NULL, &lt2.kernels[k].pipeline) != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: its pipeline not made", kernel);
			lt2.kernels[k].pipeline = VK_NULL_HANDLE;
			return -1;
		}
	}
	return lt2.kernels[k].pipeline ? k : -1;
}

void xgpu_vulkan_lt2_kernel_prepare(const char *kernel)
{
	(void)lt2_kernel_index(kernel, 1);
}

void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_IMAGES)
		internal->images[slot] = image;
}

void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_buffer *buffer)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_BUFFERS)
		internal->buffers[slot] = buffer;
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
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_STORAGE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t size)
{
	return xgpu_vulkan_buffer_create_device(size);
}

/* the dispatch's set 0, made from the frame's slots (a new one each
dispatch: the slots may change between them) */
static VkDescriptorSet lt2_set(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *internal = frame->internal;
	static VkDescriptorImageInfo images[4][LT2_IMAGES];
	static VkDescriptorBufferInfo buffers[LT2_BUFFERS];
	VkDescriptorBufferInfo uniforms;
	VkDescriptorImageInfo sampler;
	VkWriteDescriptorSetAccelerationStructureKHR structure_write;
	VkAccelerationStructureKHR structure = xgpu_vulkan_rt_scene();
	VkWriteDescriptorSet writes[8];
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorSet set;
	int k;

	if (!structure || !internal->uniforms_ok)
		return VK_NULL_HANDLE;
	/* (a pool the GPU is done with, reset as it is taken) */
	if (lt2.pool_used[lt2.pool] != xgpu_vulkan_serial())
	{
		int next = (lt2.pool + 1) % LT2_POOLS;

		if (lt2.pool_used[next] && xgpu_vulkan_completed() < lt2.pool_used[next])
			return VK_NULL_HANDLE;
		lt2.pool = next;
		lt2.vkResetDescriptorPool(lt2.device, lt2.pools[lt2.pool], 0);
		lt2.pool_used[lt2.pool] = xgpu_vulkan_serial();
	}
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = lt2.pools[lt2.pool];
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &lt2.layout;
	if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &set) != VK_SUCCESS)
		return VK_NULL_HANDLE;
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
	{
		buffers[k].buffer = xgpu_vulkan_buffer_handle(internal->buffers[k] ? internal->buffers[k] : lt2.blank_buffer);
		buffers[k].offset = 0;
		buffers[k].range = VK_WHOLE_SIZE;
	}
	uniforms.buffer = internal->uniforms.buffer;
	uniforms.offset = internal->uniforms.offset;
	uniforms.range = sizeof(struct xgpu_vulkan_lt2_common);
	sampler.sampler = lt2.sampler;
	sampler.imageView = VK_NULL_HANDLE;
	sampler.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	memset(&structure_write, 0, sizeof(structure_write));
	structure_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	structure_write.accelerationStructureCount = 1;
	structure_write.pAccelerationStructures = &structure;
	memset(writes, 0, sizeof(writes));
	for (k = 0; k < 8; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = (uint32_t)k;
		writes[k].descriptorCount = 1;
	}
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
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
	lt2.vkUpdateDescriptorSets(lt2.device, 8, writes, 0, NULL);
	return set;
}

/* the images a dispatch reads (every slot's) and writes, for the backend's
order of work */
static VkCommandBuffer lt2_begin(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const int *written,
	int written_count)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_image *read[LT2_IMAGES], *wrote[LT2_IMAGES];
	uint32_t reads = 0, writes = 0;
	int k;

	for (k = 0; k < LT2_IMAGES; k++)
		if (internal->images[k])
			read[reads++] = internal->images[k];
	for (k = 0; k < written_count; k++)
		if (written[k] >= 0 && written[k] < LT2_IMAGES && internal->images[written[k]])
			wrote[writes++] = internal->images[written[k]];
	xgpu_vulkan_outside_kernel(kernel);
	return xgpu_vulkan_outside_begin(read, reads, wrote, writes);
}

static int lt2_dispatch_any(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	struct lt2_internal *internal = frame->internal;
	int k = lt2_kernel_index(kernel, 1);
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;

	if (k < 0 || !internal || own_bytes > LT2_OWN_BYTES)
		return 0;
	sets[0] = lt2_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
		return 0;
	commands = lt2_begin(frame, kernel, written, written_count);
	lt2.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k].pipeline);
	lt2.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 0, NULL);
	if (own && own_bytes)
		lt2.vkCmdPushConstants(commands, lt2.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, (uint32_t)own_bytes, own);
	if (groups)
		lt2.vkCmdDispatch(commands, groups[0] ? groups[0] : 1, groups[1] ? groups[1] : 1, groups[2] ? groups[2] : 1);
	else
	{
		struct xgpu_vulkan_buffer *buffer = buffer_slot >= 0 && buffer_slot < LT2_BUFFERS ?
			internal->buffers[buffer_slot] : NULL;

		if (buffer)
			lt2.vkCmdDispatchIndirect(commands, xgpu_vulkan_buffer_handle(buffer), offset);
	}
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_outside_kernel(NULL);
	return 1;
}

int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	const void *own, size_t own_bytes, const int *written, int written_count)
{
	return groups && lt2_dispatch_any(frame, kernel, groups, -1, 0, own, own_bytes, written, written_count);
}

int xgpu_vulkan_lt2_dispatch_indirect(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, int buffer_slot,
	uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	return lt2_dispatch_any(frame, kernel, NULL, buffer_slot, offset, own, own_bytes, written, written_count);
}

void xgpu_vulkan_lt2_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_buffer *buffer = internal && buffer_slot >= 0 && buffer_slot < LT2_BUFFERS ?
		internal->buffers[buffer_slot] : NULL;
	VkCommandBuffer commands;

	if (!buffer || !lt2_make())
		return;
	xgpu_vulkan_outside_kernel("lt2 fill");
	commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	lt2.vkCmdFillBuffer(commands, xgpu_vulkan_buffer_handle(buffer), offset, size ? size : VK_WHOLE_SIZE, value);
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_outside_kernel(NULL);
}

/* ---------- the frame */

void xgpu_vulkan_lt2_prepare(void)
{
	if (!xgpu_vulkan_lt2_on())
		return;
	xgpu_vulkan_lt2_kernel_prepare("lt2_final.comp");
	xgpu_vulkan_lt2_vis_prepare();
	xgpu_vulkan_lt2_bake_prepare();
	xgpu_vulkan_lt2_direct_prepare();
	xgpu_vulkan_lt2_movers_prepare();
	xgpu_vulkan_lt2_reflect_prepare();
}

static double lt2_seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

int xgpu_vulkan_lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	static struct lt2_internal internal;
	static struct xgpu_vulkan_lt2_common common;
	static double start, before;
	struct xgpu_vulkan_lt2_frame frame;
	struct xgpu_vulkan_image *materials[3];
	const struct xgpu_vulkan_image_description *size;
	unsigned char *bytes;
	double now;
	uint32_t groups[3];
	int axis, written, cut, sky_whole;

	if (!inputs || !pass || !lt2_make())
		return 0;
	if (!xgpu_vulkan_rt_build())
	{
		if (!lt2.said_none)
			host_logf(HOST_LOG_WARN, "vulkan: lt2: no scene built: no light");
		lt2.said_none = 1;
		return 0;
	}
	cut = pass->history[0] == 0.0f;
	sky_whole = xgpu_vulkan_lt_sky_frame(1, cut);
	size = xgpu_vulkan_image_description(inputs);
	memset(&frame, 0, sizeof(frame));
	memset(&internal, 0, sizeof(internal));
	frame.internal = &internal;
	frame.common = &common;
	frame.inputs = inputs;
	frame.pass = pass;
	frame.cells = cells;
	frame.block = block;
	frame.width = size->width;
	frame.height = size->height;
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);
		int32_t low = pass->corners[axis] < 0 ? 0 : pass->corners[axis] > extent ? extent : pass->corners[axis];
		int32_t high = pass->corners[axis + 2] < low ? low : pass->corners[axis + 2] > extent ? extent :
			pass->corners[axis + 2];

		frame.rectangle[axis] = low;
		frame.rectangle[axis + 2] = high;
	}
	if (frame.rectangle[2] <= frame.rectangle[0] || frame.rectangle[3] <= frame.rectangle[1])
		return 0;
	now = lt2_seconds();
	if (!start || cut)
		start = before = now;
	frame.seconds = (float)(now - start);
	frame.delta = (float)(now - before);
	before = now;
	frame.cut = cut;
	if (xgpu_vulkan_stream_material_targets(materials))
		memcpy(frame.materials, materials, sizeof(materials));

	/* the common uniforms; each lane's row in its _begin */
	memset(&common, 0, sizeof(common));
	common.pass = *pass;
	common.size[0] = (int32_t)frame.width;
	common.size[1] = (int32_t)frame.height;
	common.size[2] = xgpu_vulkan_lt2_view();
	common.size[3] = cut;
	memcpy(common.rectangle, frame.rectangle, sizeof(common.rectangle));
	common.owners[1] = xgpu_vulkan_rt_eval_frame_at();
	common.owners[2] = xgpu_vulkan_rt_instances_at();
	common.owners[3] = xgpu_vulkan_rt_emitter_slots_at();
	common.scene[0] = xgpu_vulkan_rt_scene_records_at();
	common.time[0] = frame.seconds;
	common.time[1] = frame.delta;
	common.sky[0] = (uint32_t)sky_whole;
	internal.images[LT2_IMAGE_INPUTS] = inputs;
	internal.images[LT2_IMAGE_GUIDES] = xgpu_vulkan_lt_guides_image();
	internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = frame.materials[0];
	internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = frame.materials[1];
	internal.images[LT2_IMAGE_EMISSION] = frame.materials[2];
	xgpu_vulkan_lt2_vis_begin(&frame);
	xgpu_vulkan_lt2_bake_begin(&frame);
	xgpu_vulkan_lt2_lights_begin(&frame);
	xgpu_vulkan_lt2_direct_begin(&frame);
	xgpu_vulkan_lt2_movers_begin(&frame);
	xgpu_vulkan_lt2_reflect_begin(&frame);
	/* (the uniforms uploaded once, after every lane's row) */
	bytes = xgpu_vulkan_upload(sizeof(common), 256, &internal.uniforms);
	if (!bytes)
		return 0;
	memcpy(bytes, &common, sizeof(common));
	internal.uniforms_ok = 1;

	/* the lanes in order: each puts its image in its slot */
	xgpu_vulkan_lt2_vis_draw(&frame);
	xgpu_vulkan_lt2_lights_draw(&frame);
	xgpu_vulkan_lt2_still_draw(&frame);
	xgpu_vulkan_lt2_direct_draw(&frame);
	xgpu_vulkan_lt2_movers_draw(&frame);
	xgpu_vulkan_lt2_reflect_draw(&frame);

	/* the light image the compose reads, as the old pass's FINAL */
	lt2.final = xgpu_vulkan_lt2_image(lt2.final, XGPU_VULKAN_FORMAT_RGBA32F, frame.width * 2, frame.height);
	if (!lt2.final)
		return 0;
	internal.images[LT2_IMAGE_FINAL] = lt2.final;
	groups[0] = (uint32_t)(frame.rectangle[2] - frame.rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame.rectangle[3] - frame.rectangle[1] + 7) / 8;
	groups[2] = 1;
	written = LT2_IMAGE_FINAL;
	if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_final.comp", groups, NULL, 0, &written, 1))
		return 0;
	xgpu_vulkan_rt_bounce_set(lt2.final);
	if (!lt2.said_drawn)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light drawn (%ux%u)", frame.width, frame.height);
	lt2.said_drawn = 1;
	return 1;
}
