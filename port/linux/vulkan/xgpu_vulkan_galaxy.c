/*
XGPU_VULKAN_GALAXY.C

The replacement image for ui.map's particle galaxy.  This is deliberately a
small Vulkan renderer of its own: image_get can be reached while the core is
recording the sky's pass, so it records only raw commands in the submission's
early buffer and has no access to the core's current targets or pass state.
*/

#include "xgpu.h"
#include "xgpu_stream.h"
#include "host.h"
#include "xgpu_galaxy.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_galaxy.h"
#include "xgpu_vulkan_galaxy_shaders.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GALAXY_MAXIMUM_ROWS 2000000u
#define GALAXY_MAXIMUM_WIDTH 8192u
#define GALAXY_MAXIMUM_HEIGHT 2048u
/* A stored image is drawn again over this many frames, each a 32nd of both
passes' rows, so no frame takes more than a small, even share. */
#define GALAXY_STORED_CHUNKS 32u
#define GALAXY_STORED_PERIOD 1.0
/* The wide particles (a sigma past GALAXY_SPLIT pixels: 6% of them, but 94%
of the pixels drawn) go to an image GALAXY_COARSE times smaller each way,
which the resolve adds back filtered: smooth at a sigma of 3 of its pixels. */
#define GALAXY_COARSE 4u
#define GALAXY_SPLIT 12.0f
/* The rows are held widest first, so each pass draws only its own range:
the ranges overlap by this fraction of the split, and the vertex shader's
own test keeps each particle to one pass. */
#define GALAXY_SPLIT_MARGIN 0.01f
/* debug.pass_times: draws timed in flight, and draws a logged average spans */
#define GALAXY_TIMES_SLOTS 8u
#define GALAXY_TIMES_LOGGED 120u

struct galaxy_buffer { VkBuffer buffer; VkDeviceMemory memory; void *mapped; };
struct galaxy_entry
{
	struct galaxy_entry *next;
	uint32_t number, rows_address, row_count, rows_serial, width, height, levels;
	struct galaxy_buffer rows;
	struct xgpu_vulkan_image *accumulation, *coarse, *output;
	VkImageView output_level_zero;
	VkDescriptorPool pool;
	VkDescriptorSet resolve_set;
	uint32_t words[20], pending_words[20], pending_rows_serial, chunk;
	/* each row's width (its first vector's w), ascending as the buffer holds them */
	float *widths;
	uint64_t last_used;
	double next_stored;
	int output_valid;
};
struct galaxy_garbage
{
	struct galaxy_garbage *next;
	uint64_t serial;
	struct galaxy_buffer buffer;
	VkImageView view;
	VkDescriptorPool pool;
};

#define GALAXY_FUNCTIONS(F) \
	F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements) F(vkAllocateMemory) F(vkFreeMemory) \
	F(vkBindBufferMemory) F(vkMapMemory) F(vkCreateImageView) F(vkDestroyImageView) F(vkCreateSampler) \
	F(vkDestroySampler) F(vkCreateShaderModule) F(vkDestroyShaderModule) F(vkCreateDescriptorSetLayout) \
	F(vkDestroyDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) F(vkCreateGraphicsPipelines) \
	F(vkDestroyPipeline) F(vkCreateDescriptorPool) F(vkDestroyDescriptorPool) F(vkAllocateDescriptorSets) \
	F(vkUpdateDescriptorSets) F(vkCmdPipelineBarrier) F(vkCmdBeginRendering) F(vkCmdEndRendering) F(vkCmdBindPipeline) \
	F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdBindVertexBuffers) F(vkCmdSetViewport) F(vkCmdSetScissor) \
	F(vkCmdDraw) F(vkCmdBlitImage) F(vkCreateQueryPool) F(vkDestroyQueryPool) F(vkCmdResetQueryPool) \
	F(vkCmdWriteTimestamp) F(vkGetQueryPoolResults)

static struct
{
	int ready;
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	VkPipelineCache cache;
	VkPhysicalDeviceType type;
	VkCommandBuffer (*early_commands)(void);
#define DECLARE(name) PFN_##name name;
	GALAXY_FUNCTIONS(DECLARE)
#undef DECLARE
	VkSampler sampler;
	VkDescriptorSetLayout resolve_set_layout;
	VkPipelineLayout particle_layout, resolve_layout;
	VkShaderModule particle_vertex, particle_fragment, resolve_vertex, resolve_fragment;
	VkPipeline particle_pipeline, resolve_pipeline;
	struct galaxy_entry *entries;
	struct galaxy_garbage *garbage;
	uint64_t frame;
	int bad_said, failed_said;
	/* debug.pass_times: each draw's GPU time, by kind (0 the whole image, 1 a
	stored slice), read back a few draws later without waiting */
	VkQueryPool times;
	float timestamp_period;
	uint32_t times_next, times_kind[GALAXY_TIMES_SLOTS], times_rows[GALAXY_TIMES_SLOTS];
	int times_written[GALAXY_TIMES_SLOTS], times_failed;
	double times_sum[2];
	uint32_t times_count[2], times_rows_last[2];
	int times_said[2];
	uint64_t times_frame[GALAXY_TIMES_SLOTS];
} galaxy;

static double galaxy_seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

static uint32_t galaxy_levels(uint32_t width, uint32_t height)
{
	uint32_t largest = width > height ? width : height, levels = 1;

	while (largest > 1)
	{
		largest >>= 1;
		levels++;
	}
	return levels;
}

static int galaxy_memory_type(uint32_t bits, VkMemoryPropertyFlags wanted)
{
	uint32_t index;

	for (index = 0; index < galaxy.memory.memoryTypeCount; index++)
	{
		if ((bits & (1u << index)) && (galaxy.memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			return (int)index;
	}
	return -1;
}

/* The rows are host-visible and coherent.  This avoids a staging lifetime
while still giving the galaxy its own buffer and command bindings. */
static int galaxy_buffer_make(uint32_t bytes, struct galaxy_buffer *buffer)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	int type;

	memset(buffer, 0, sizeof(*buffer));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = bytes ? bytes : 16;
	info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (galaxy.vkCreateBuffer(galaxy.device, &info, NULL, &buffer->buffer) != VK_SUCCESS)
		return 0;
	galaxy.vkGetBufferMemoryRequirements(galaxy.device, buffer->buffer, &requirements);
	type = galaxy_memory_type(requirements.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (type < 0)
		goto failed;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = (uint32_t)type;
	if (galaxy.vkAllocateMemory(galaxy.device, &allocate, NULL, &buffer->memory) != VK_SUCCESS ||
		galaxy.vkBindBufferMemory(galaxy.device, buffer->buffer, buffer->memory, 0) != VK_SUCCESS ||
		galaxy.vkMapMemory(galaxy.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped) != VK_SUCCESS)
		goto failed;
	return 1;
failed:
	if (buffer->memory)
		galaxy.vkFreeMemory(galaxy.device, buffer->memory, NULL);
	if (buffer->buffer)
		galaxy.vkDestroyBuffer(galaxy.device, buffer->buffer, NULL);
	memset(buffer, 0, sizeof(*buffer));
	return 0;
}

static void galaxy_buffer_free(struct galaxy_buffer *buffer)
{
	if (buffer->buffer)
		galaxy.vkDestroyBuffer(galaxy.device, buffer->buffer, NULL);
	if (buffer->memory)
		galaxy.vkFreeMemory(galaxy.device, buffer->memory, NULL);
	memset(buffer, 0, sizeof(*buffer));
}

static void galaxy_garbage_add(struct galaxy_buffer *buffer, VkImageView view, VkDescriptorPool pool)
{
	struct galaxy_garbage *item;

	if (!buffer->buffer && !view && !pool)
		return;
	item = calloc(1, sizeof(*item));
	if (!item)
	{
		xgpu_vulkan_wait(xgpu_vulkan_serial());
		galaxy_buffer_free(buffer);
		if (view)
			galaxy.vkDestroyImageView(galaxy.device, view, NULL);
		if (pool)
			galaxy.vkDestroyDescriptorPool(galaxy.device, pool, NULL);
		return;
	}
	item->serial = xgpu_vulkan_serial();
	item->buffer = *buffer;
	item->view = view;
	item->pool = pool;
	item->next = galaxy.garbage;
	galaxy.garbage = item;
	memset(buffer, 0, sizeof(*buffer));
}

static void galaxy_garbage_collect(void)
{
	struct galaxy_garbage **link = &galaxy.garbage;
	uint64_t done = xgpu_vulkan_completed();

	while (*link)
	{
		struct galaxy_garbage *item = *link;

		if (item->serial > done)
		{
			link = &item->next;
			continue;
		}
		*link = item->next;
		galaxy_buffer_free(&item->buffer);
		if (item->view)
			galaxy.vkDestroyImageView(galaxy.device, item->view, NULL);
		if (item->pool)
			galaxy.vkDestroyDescriptorPool(galaxy.device, item->pool, NULL);
		free(item);
	}
}

static struct galaxy_entry *galaxy_find(uint32_t number)
{
	struct galaxy_entry *entry;

	for (entry = galaxy.entries; entry; entry = entry->next)
		if (entry->number == number)
			return entry;
	entry = calloc(1, sizeof(*entry));
	if (entry)
	{
		entry->number = number;
		entry->next = galaxy.entries;
		galaxy.entries = entry;
	}
	return entry;
}

static void galaxy_entry_targets_forget(struct galaxy_entry *entry)
{
	struct galaxy_buffer none;

	if (entry->accumulation)
		xgpu_vulkan_image_destroy(entry->accumulation);
	if (entry->coarse)
		xgpu_vulkan_image_destroy(entry->coarse);
	if (entry->output)
		xgpu_vulkan_image_destroy(entry->output);
	entry->accumulation = entry->coarse = entry->output = NULL;
	memset(&none, 0, sizeof(none));
	galaxy_garbage_add(&none, entry->output_level_zero, entry->pool);
	entry->output_level_zero = VK_NULL_HANDLE;
	entry->pool = VK_NULL_HANDLE;
	entry->resolve_set = VK_NULL_HANDLE;
	entry->output_valid = 0;
}

static void galaxy_entry_forget(struct galaxy_entry *entry)
{
	galaxy_entry_targets_forget(entry);
	galaxy_garbage_add(&entry->rows, VK_NULL_HANDLE, VK_NULL_HANDLE);
	free(entry->widths);
	entry->widths = NULL;
}

static int galaxy_targets_make(struct galaxy_entry *entry, uint32_t width, uint32_t height, uint32_t levels)
{
	struct xgpu_vulkan_image_description made;
	VkImageViewCreateInfo view;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetAllocateInfo set;
	VkDescriptorImageInfo image[2];
	VkWriteDescriptorSet write[2];

	if (entry->accumulation && entry->width == width && entry->height == height && entry->levels == levels)
		return 1;
	galaxy_entry_targets_forget(entry);
	memset(&made, 0, sizeof(made));
	made.type = XGPU_VULKAN_IMAGE_2D;
	made.width = width;
	made.height = height;
	made.depth_or_layers = 1;
	made.levels = 1;
	made.format = XGPU_VULKAN_FORMAT_RGBA16F;
	made.usage = XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_SAMPLED;
	entry->accumulation = xgpu_vulkan_image_create(&made);
	made.width = (width + GALAXY_COARSE - 1) / GALAXY_COARSE;
	made.height = (height + GALAXY_COARSE - 1) / GALAXY_COARSE;
	entry->coarse = xgpu_vulkan_image_create(&made);
	made.width = width;
	made.height = height;
	made.format = XGPU_VULKAN_FORMAT_RGBA8;
	made.levels = levels;
	made.usage = XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	entry->output = xgpu_vulkan_image_create(&made);
	if (!entry->accumulation || !entry->coarse || !entry->output)
		goto failed;
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = xgpu_vulkan_image_handle(entry->output);
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = xgpu_vulkan_image_format(entry->output);
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = 1;
	if (galaxy.vkCreateImageView(galaxy.device, &view, NULL, &entry->output_level_zero) != VK_SUCCESS)
		goto failed;
	memset(&size, 0, sizeof(size));
	size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = 2;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 1;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (galaxy.vkCreateDescriptorPool(galaxy.device, &pool, NULL, &entry->pool) != VK_SUCCESS)
		goto failed;
	memset(&set, 0, sizeof(set));
	set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	set.descriptorPool = entry->pool;
	set.descriptorSetCount = 1;
	set.pSetLayouts = &galaxy.resolve_set_layout;
	if (galaxy.vkAllocateDescriptorSets(galaxy.device, &set, &entry->resolve_set) != VK_SUCCESS)
		goto failed;
	memset(image, 0, sizeof(image));
	memset(write, 0, sizeof(write));
	image[0].imageView = xgpu_vulkan_image_view(entry->accumulation);
	image[1].imageView = xgpu_vulkan_image_view(entry->coarse);
	for (unsigned int binding = 0; binding < 2; binding++)
	{
		image[binding].sampler = galaxy.sampler;
		image[binding].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		write[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write[binding].dstSet = entry->resolve_set;
		write[binding].dstBinding = binding;
		write[binding].descriptorCount = 1;
		write[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		write[binding].pImageInfo = &image[binding];
	}
	galaxy.vkUpdateDescriptorSets(galaxy.device, 2, write, 0, NULL);
	entry->width = width;
	entry->height = height;
	entry->levels = levels;
	return 1;
failed:
	galaxy_entry_targets_forget(entry);
	return 0;
}

static VkShaderModule galaxy_shader(const struct xgpu_vulkan_galaxy_module *program)
{
	VkShaderModuleCreateInfo info;
	VkShaderModule module = VK_NULL_HANDLE;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = program->count * sizeof(program->words[0]);
	info.pCode = program->words;
	if (galaxy.vkCreateShaderModule(galaxy.device, &info, NULL, &module) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return module;
}

static int galaxy_pipelines_make(struct galaxy_entry *entry)
{
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription attributes[2];
	VkPipelineVertexInputStateCreateInfo vertex;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo samples;
	VkPipelineDepthStencilStateCreateInfo depth;
	VkPipelineColorBlendAttachmentState blend;
	VkPipelineColorBlendStateCreateInfo colour;
	VkDynamicState states[2];
	VkPipelineDynamicStateCreateInfo dynamic;
	VkPipelineRenderingCreateInfo rendering;
	VkGraphicsPipelineCreateInfo info;
	VkFormat format;

	if (galaxy.particle_pipeline && galaxy.resolve_pipeline)
		return 1;
	if (!galaxy.particle_vertex)
		galaxy.particle_vertex = galaxy_shader(&xgpu_vulkan_galaxy_particle_vertex);
	if (!galaxy.particle_fragment)
		galaxy.particle_fragment = galaxy_shader(&xgpu_vulkan_galaxy_particle_fragment);
	if (!galaxy.resolve_vertex)
		galaxy.resolve_vertex = galaxy_shader(&xgpu_vulkan_galaxy_resolve_vertex);
	if (!galaxy.resolve_fragment)
		galaxy.resolve_fragment = galaxy_shader(&xgpu_vulkan_galaxy_resolve_fragment);
	if (!galaxy.particle_vertex || !galaxy.particle_fragment || !galaxy.resolve_vertex || !galaxy.resolve_fragment)
		return 0;
	memset(stages, 0, sizeof(stages));
	stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[0].pName = stages[1].pName = "main";
	memset(&binding, 0, sizeof(binding));
	binding.binding = 0;
	binding.stride = 16;
	binding.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
	memset(attributes, 0, sizeof(attributes));
	attributes[0].location = 0;
	attributes[0].binding = 0;
	attributes[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
	attributes[1].location = 1;
	attributes[1].binding = 0;
	attributes[1].format = VK_FORMAT_R16G16B16A16_SFLOAT;
	attributes[1].offset = 8;
	memset(&vertex, 0, sizeof(vertex));
	vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertex.vertexBindingDescriptionCount = 1;
	vertex.pVertexBindingDescriptions = &binding;
	vertex.vertexAttributeDescriptionCount = 2;
	vertex.pVertexAttributeDescriptions = attributes;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = viewport.scissorCount = 1;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&samples, 0, sizeof(samples));
	samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&depth, 0, sizeof(depth));
	depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	memset(&blend, 0, sizeof(blend));
	blend.blendEnable = VK_TRUE;
	blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.colorBlendOp = VK_BLEND_OP_ADD;
	blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
	memset(&colour, 0, sizeof(colour));
	colour.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	colour.attachmentCount = 1;
	colour.pAttachments = &blend;
	states[0] = VK_DYNAMIC_STATE_VIEWPORT;
	states[1] = VK_DYNAMIC_STATE_SCISSOR;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = states;
	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rendering.colorAttachmentCount = 1;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &samples;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &colour;
	info.pDynamicState = &dynamic;
	stages[0].module = galaxy.particle_vertex;
	stages[1].module = galaxy.particle_fragment;
	info.layout = galaxy.particle_layout;
	format = xgpu_vulkan_image_format(entry->accumulation);
	rendering.pColorAttachmentFormats = &format;
	if (galaxy.vkCreateGraphicsPipelines(galaxy.device, galaxy.cache, 1, &info, NULL, &galaxy.particle_pipeline) != VK_SUCCESS)
		return 0;
	vertex.vertexBindingDescriptionCount = vertex.vertexAttributeDescriptionCount = 0;
	vertex.pVertexBindingDescriptions = NULL;
	vertex.pVertexAttributeDescriptions = NULL;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	blend.blendEnable = VK_FALSE;
	blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	stages[0].module = galaxy.resolve_vertex;
	stages[1].module = galaxy.resolve_fragment;
	info.layout = galaxy.resolve_layout;
	format = xgpu_vulkan_image_format(entry->output);
	rendering.pColorAttachmentFormats = &format;
	if (galaxy.vkCreateGraphicsPipelines(galaxy.device, galaxy.cache, 1, &info, NULL, &galaxy.resolve_pipeline) != VK_SUCCESS)
	{
		galaxy.vkDestroyPipeline(galaxy.device, galaxy.particle_pipeline, NULL);
		galaxy.particle_pipeline = VK_NULL_HANDLE;
		return 0;
	}
	return 1;
}

static void galaxy_barrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkAccessFlags writes,
	VkPipelineStageFlags to, VkAccessFlags reads)
{
	VkMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = writes;
	barrier.dstAccessMask = reads;
	galaxy.vkCmdPipelineBarrier(commands, from, to, 0, 1, &barrier, 0, NULL, 0, NULL);
}

static void galaxy_render_begin(VkCommandBuffer commands, VkImageView view, uint32_t width, uint32_t height, int clear)
{
	VkRenderingAttachmentInfo attachment;
	VkRenderingInfo rendering;

	memset(&attachment, 0, sizeof(attachment));
	attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	attachment.imageView = view;
	attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	attachment.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rendering.renderArea.extent.width = width;
	rendering.renderArea.extent.height = height;
	rendering.layerCount = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments = &attachment;
	galaxy.vkCmdBeginRendering(commands, &rendering);
}

static void galaxy_viewport(VkCommandBuffer commands, uint32_t width, uint32_t height)
{
	VkViewport viewport;
	VkRect2D scissor;

	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)width;
	viewport.height = (float)height;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = width;
	scissor.extent.height = height;
	galaxy.vkCmdSetViewport(commands, 0, 1, &viewport);
	galaxy.vkCmdSetScissor(commands, 0, 1, &scissor);
}

/* Draw rows [first, first + count).  The words are copied at the start of a
stored cycle, so every slice uses the same camera and tone state. */
/* A pass's particle width, as the vertex shader works it out (the detail's
widening and the floor and ceiling): it rises with the row's width. */
static float galaxy_drawn_width(const float block[20], float width)
{
	float sp = width * block[2], detail = block[7], floor_ = block[12], ceiling = block[13];

	if (detail > 0.0f)
	{
		float t = (sp - 2.5f * floor_) / (2.5f * floor_), smooth;

		t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
		smooth = t * t * (3.0f - 2.0f * t);
		sp *= detail + (1.0f - detail) * smooth;
	}
	return sp < floor_ ? floor_ : sp > ceiling ? ceiling : sp;
}

/* the first row drawn no wider than this (the rows run widest first) */
static uint32_t galaxy_rows_past(const struct galaxy_entry *entry, const float block[20], float limit)
{
	uint32_t low = 0, high = entry->row_count;

	while (low < high)
	{
		uint32_t middle = low + (high - low) / 2;

		if (galaxy_drawn_width(block, entry->widths[middle]) <= limit)
			high = middle;
		else
			low = middle + 1;
	}
	return low;
}

/* Each pass's rows in a draw: the narrow ones' range at the end, the wide
ones' at the start, each cut into the cycle's chunks (one for a whole image). */
static void galaxy_ranges(const struct galaxy_entry *entry, const uint32_t words[20], uint32_t chunk, uint32_t chunks,
	uint32_t first[2], uint32_t count[2])
{
	float block[20];
	uint32_t start[2], end[2], pass;

	memcpy(block, words, sizeof(block));
	start[0] = entry->widths ? galaxy_rows_past(entry, block, GALAXY_SPLIT * (1.0f + GALAXY_SPLIT_MARGIN)) : 0;
	end[0] = entry->row_count;
	start[1] = 0;
	end[1] = entry->widths ? galaxy_rows_past(entry, block, GALAXY_SPLIT * (1.0f - GALAXY_SPLIT_MARGIN)) : entry->row_count;
	for (pass = 0; pass < 2; pass++)
	{
		uint32_t length = end[pass] - start[pass], each = (length + chunks - 1) / chunks;
		uint32_t offset = chunk * each;

		first[pass] = start[pass] + (offset < length ? offset : length);
		count[pass] = offset < length ? length - offset : 0;
		if (count[pass] > each)
			count[pass] = each;
	}
}

static void galaxy_draw_commands(struct galaxy_entry *entry, const uint32_t words[20], uint32_t chunk, uint32_t chunks)
{
	VkCommandBuffer commands = galaxy.early_commands();
	uint32_t first[2], count[2];
	int clear = chunk == 0, resolve = chunk + 1 >= chunks;
	unsigned int pass;

	galaxy_ranges(entry, words, chunk, chunks, first, count);

	/* (the previous frame's sky may still be sampling these images, and its
	blits reading them: queue order alone orders nothing) */
	galaxy_barrier(commands, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
		VK_ACCESS_TRANSFER_WRITE_BIT);
	/* the narrow particles at full size, then the wide ones coarse (the
	block's tone words two and three say which: the shaders' uTone.zw) */
	for (pass = 0; pass < 2; pass++)
	{
		struct xgpu_vulkan_image *target = pass ? entry->coarse : entry->accumulation;
		uint32_t width = pass ? (entry->width + GALAXY_COARSE - 1) / GALAXY_COARSE : entry->width;
		uint32_t height = pass ? (entry->height + GALAXY_COARSE - 1) / GALAXY_COARSE : entry->height;
		uint32_t pushed[20];
		float split = GALAXY_SPLIT, which = pass ? -1.0f : 1.0f;
		VkDeviceSize offset = (VkDeviceSize)first[pass] * 16;

		memcpy(pushed, words, sizeof(pushed));
		memcpy(&pushed[18], &split, sizeof(split));
		memcpy(&pushed[19], &which, sizeof(which));
		galaxy_render_begin(commands, xgpu_vulkan_image_view(target), width, height, clear);
		if (count[pass])
		{
			galaxy.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, galaxy.particle_pipeline);
			galaxy_viewport(commands, width, height);
			galaxy.vkCmdPushConstants(commands, galaxy.particle_layout,
				VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 80, pushed);
			galaxy.vkCmdBindVertexBuffers(commands, 0, 1, &entry->rows.buffer, &offset);
			galaxy.vkCmdDraw(commands, 4, count[pass], 0, 0);
		}
		galaxy.vkCmdEndRendering(commands);
	}
	/* A later slice loads this attachment; a resolve samples it. */
	galaxy_barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		resolve ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		resolve ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
	if (!resolve)
		return;
	galaxy_render_begin(commands, entry->output_level_zero, entry->width, entry->height, 1);
	galaxy.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, galaxy.resolve_pipeline);
	galaxy_viewport(commands, entry->width, entry->height);
	galaxy.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, galaxy.resolve_layout, 0, 1,
		&entry->resolve_set, 0, NULL);
	galaxy.vkCmdPushConstants(commands, galaxy.resolve_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, words + 16);
	galaxy.vkCmdDraw(commands, 3, 1, 0, 0);
	galaxy.vkCmdEndRendering(commands);
	galaxy_barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
	if (entry->levels > 1)
	{
		uint32_t level;

		for (level = 1; level < entry->levels; level++)
		{
			VkImageBlit blit;
			uint32_t source_width = entry->width >> (level - 1), source_height = entry->height >> (level - 1);
			uint32_t destination_width = entry->width >> level, destination_height = entry->height >> level;

			if (!source_width) source_width = 1;
			if (!source_height) source_height = 1;
			if (!destination_width) destination_width = 1;
			if (!destination_height) destination_height = 1;
			memset(&blit, 0, sizeof(blit));
			blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			blit.srcSubresource.mipLevel = level - 1;
			blit.dstSubresource.mipLevel = level;
			blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
			blit.srcOffsets[1].x = (int32_t)source_width;
			blit.srcOffsets[1].y = (int32_t)source_height;
			blit.srcOffsets[1].z = 1;
			blit.dstOffsets[1].x = (int32_t)destination_width;
			blit.dstOffsets[1].y = (int32_t)destination_height;
			blit.dstOffsets[1].z = 1;
			galaxy.vkCmdBlitImage(commands, xgpu_vulkan_image_handle(entry->output), VK_IMAGE_LAYOUT_GENERAL,
				xgpu_vulkan_image_handle(entry->output), VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
			galaxy_barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
		}
	}
	/* The main command buffer samples the replacement after the early work. */
	galaxy_barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_ACCESS_SHADER_READ_BIT);
}

/* debug.pass_times: a slot's two timestamps, read once they are ready */
static void galaxy_times_read(uint32_t slot)
{
	uint64_t stamps[2];
	uint32_t kind = galaxy.times_kind[slot];
	static char const *const names[2] = { "the whole image", "a stored slice" };

	/* (a slot recorded within the last frames may hold its previous use's
	stamps until its reset has run) */
	if (!galaxy.times_written[slot] || galaxy.frame - galaxy.times_frame[slot] < 3)
		return;
	if (galaxy.vkGetQueryPoolResults(galaxy.device, galaxy.times, slot * 2, 2, sizeof(stamps), stamps,
		sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
		return;
	galaxy.times_written[slot] = 0;
	galaxy.times_sum[kind] += (double)(stamps[1] - stamps[0]) * (double)galaxy.timestamp_period * 1.0e-6;
	galaxy.times_rows_last[kind] = galaxy.times_rows[slot];
	if (!galaxy.times_said[kind])
		host_logf(HOST_LOG_INFO, "vulkan: menu galaxy, %s: %.3f ms on the GPU, the first timed draw (%u rows; "
			"debug.pass_times)", names[kind], (double)(stamps[1] - stamps[0]) * (double)galaxy.timestamp_period * 1.0e-6,
			galaxy.times_rows[slot]);
	galaxy.times_said[kind] = 1;
	if (++galaxy.times_count[kind] < GALAXY_TIMES_LOGGED)
		return;
	host_logf(HOST_LOG_INFO, "vulkan: menu galaxy, %s: %.3f ms on the GPU a draw (%u rows; the last %u draws, "
		"debug.pass_times)", names[kind], galaxy.times_sum[kind] / galaxy.times_count[kind],
		galaxy.times_rows_last[kind], galaxy.times_count[kind]);
	galaxy.times_sum[kind] = 0.0;
	galaxy.times_count[kind] = 0;
}

static void galaxy_draw(struct galaxy_entry *entry, const uint32_t words[20], uint32_t chunk, uint32_t chunks)
{
	VkCommandBuffer commands;
	uint32_t slot, first[2], count[2];

	if (host_pass_times > 0 && !galaxy.times && !galaxy.times_failed && galaxy.timestamp_period > 0.0f)
	{
		/* (made when first wanted: the setting is read after the device is made) */
		VkQueryPoolCreateInfo times;

		memset(&times, 0, sizeof(times));
		times.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		times.queryType = VK_QUERY_TYPE_TIMESTAMP;
		times.queryCount = GALAXY_TIMES_SLOTS * 2;
		if (galaxy.vkCreateQueryPool(galaxy.device, &times, NULL, &galaxy.times) != VK_SUCCESS)
		{
			galaxy.times = VK_NULL_HANDLE;
			galaxy.times_failed = 1;
		}
	}
	if (host_pass_times <= 0 || !galaxy.times)
	{
		galaxy_draw_commands(entry, words, chunk, chunks);
		return;
	}
	commands = galaxy.early_commands();
	slot = galaxy.times_next++ % GALAXY_TIMES_SLOTS;
	galaxy_times_read(slot);
	if (galaxy.times_written[slot])
	{
		/* (still in flight: this draw goes untimed) */
		galaxy_draw_commands(entry, words, chunk, chunks);
		return;
	}
	galaxy.vkCmdResetQueryPool(commands, galaxy.times, slot * 2, 2);
	galaxy.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, galaxy.times, slot * 2);
	galaxy_draw_commands(entry, words, chunk, chunks);
	galaxy.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, galaxy.times, slot * 2 + 1);
	galaxy_ranges(entry, words, chunk, chunks, first, count);
	galaxy.times_kind[slot] = chunks == 1 ? 0 : 1;
	galaxy.times_rows[slot] = count[0] + count[1];
	galaxy.times_written[slot] = 1;
	galaxy.times_frame[slot] = galaxy.frame;
}

/* a half float's value (the rows' format) */
static float galaxy_half(uint16_t half)
{
	int exponent = (half >> 10) & 31;
	float value = exponent ? ldexpf((float)((half & 1023) | 1024), exponent - 25) : ldexpf((float)(half & 1023), -24);

	if (exponent == 31)
		value = (half & 1023) ? NAN : INFINITY;
	return half & 0x8000 ? -value : value;
}

struct galaxy_sort_row
{
	float width;
	uint32_t index;
};

static int galaxy_sort_compare(const void *a, const void *b)
{
	const struct galaxy_sort_row *x = a, *y = b;

	if (x->width != y->width)
		return x->width > y->width ? -1 : 1;
	return x->index < y->index ? -1 : x->index > y->index;
}

/* The rows into the buffer widest first (ties in their own order), and their
widths kept for finding each pass's range.  The blend target is half floats,
so the order of the additions shows: the faint wide rows go in before the
bright narrow ones pile up, which keeps closer to the exact sum than the
asset's own order does. */
static int galaxy_rows_sorted(struct galaxy_entry *entry, const unsigned char *rows, uint32_t count, void *buffer)
{
	struct galaxy_sort_row *order;
	float *widths;
	uint32_t row;

	free(entry->widths);
	entry->widths = NULL;
	if (!count)
		return 1;
	order = malloc((size_t)count * sizeof(*order));
	widths = malloc((size_t)count * sizeof(*widths));
	if (!order || !widths)
	{
		free(order);
		free(widths);
		return 0;
	}
	for (row = 0; row < count; row++)
	{
		uint16_t half;

		memcpy(&half, rows + (size_t)row * 16 + 6, sizeof(half));
		order[row].width = galaxy_half(half);
		if (order[row].width != order[row].width)
			order[row].width = 0.0f;
		order[row].index = row;
	}
	qsort(order, count, sizeof(*order), galaxy_sort_compare);
	for (row = 0; row < count; row++)
	{
		memcpy((unsigned char *)buffer + (size_t)row * 16, rows + (size_t)order[row].index * 16, 16);
		widths[row] = order[row].width;
	}
	free(order);
	entry->widths = widths;
	return 1;
}

static int galaxy_rows_set(struct galaxy_entry *entry, const struct xgpu_galaxy_block *block)
{
	uint64_t bytes = (uint64_t)block->instance_count * 16;
	struct galaxy_buffer replacement;

	if (entry->rows_serial == block->instance_serial && entry->rows_address == block->instance_data &&
		entry->row_count == block->instance_count)
		return 1;
	if (!galaxy_buffer_make((uint32_t)bytes, &replacement))
		return 0;
	if (!galaxy_rows_sorted(entry, host_pointer(block->instance_data), block->instance_count, replacement.mapped))
	{
		galaxy_buffer_free(&replacement);
		return 0;
	}
	galaxy_garbage_add(&entry->rows, VK_NULL_HANDLE, VK_NULL_HANDLE);
	entry->rows = replacement;
	entry->rows_address = block->instance_data;
	entry->row_count = block->instance_count;
	entry->rows_serial = block->instance_serial;
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_galaxy_image(const struct xgpu_stream_texture_stage *stage)
{
	const struct xgpu_galaxy_block *block;
	struct galaxy_entry *entry;
	uint32_t words[20], mode;
	int stored, changed;

	if (!galaxy.ready || !stage || stage->resource_format != XGPU_GALAXY_IMAGE_FORMAT || !stage->data || !stage->width ||
		!stage->height || stage->width > GALAXY_MAXIMUM_WIDTH || stage->height > GALAXY_MAXIMUM_HEIGHT)
	{
		if (!galaxy.bad_said)
			host_logf(HOST_LOG_WARN, "vulkan: menu galaxy's replacement block is invalid");
		galaxy.bad_said = 1;
		return NULL;
	}
	block = host_pointer(stage->data);
	if (!block || block->magic != XGPU_GALAXY_MAGIC || block->version != XGPU_GALAXY_VERSION ||
		block->instance_count > GALAXY_MAXIMUM_ROWS)
	{
		if (!galaxy.bad_said)
			host_logf(HOST_LOG_WARN, "vulkan: menu galaxy's replacement block is invalid");
		galaxy.bad_said = 1;
		return NULL;
	}
	entry = galaxy_find(stage->resource);
	if (!entry || !galaxy_targets_make(entry, stage->width, stage->height, galaxy_levels(stage->width, stage->height)) ||
		!galaxy_pipelines_make(entry) || !galaxy_rows_set(entry, block))
	{
		if (!galaxy.failed_said)
			host_logf(HOST_LOG_WARN, "vulkan: menu galaxy's resources cannot be made");
		galaxy.failed_said = 1;
		return NULL;
	}
	memcpy(words, block->cam0, sizeof(words));
	mode = block->mode;
	/* (auto uses live on discrete desktop GPUs so the menu starfield pans smoothly
	without 1-second chunked snaps, and stored on integrated/mobile GPUs) */
	stored = mode == XGPU_GALAXY_STORED ||
		(mode == XGPU_GALAXY_AUTO && galaxy.type != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
	changed = memcmp(entry->words, words, sizeof(words)) != 0 || entry->rows_serial != entry->pending_rows_serial;
	if (!stored)
	{
		if (changed || !entry->output_valid)
		{
			galaxy_draw(entry, words, 0, 1);
			memcpy(entry->words, words, sizeof(words));
			entry->pending_rows_serial = entry->rows_serial;
			entry->output_valid = 1;
		}
	}
	else if (!entry->output_valid)
	{
		/* The first image must be complete before the sky can sample it. */
		galaxy_draw(entry, words, 0, 1);
		memcpy(entry->words, words, sizeof(words));
		memcpy(entry->pending_words, words, sizeof(words));
		entry->pending_rows_serial = entry->rows_serial;
		entry->next_stored = galaxy_seconds() + GALAXY_STORED_PERIOD;
		entry->output_valid = 1;
		entry->chunk = 0;
	}
	else
	{
		/* (a cycle finishes with the words it began with, though the camera
		has drifted since: only new rows start it over, or it would never end) */
		if (entry->chunk && entry->pending_rows_serial != entry->rows_serial)
			entry->chunk = 0;
		if (entry->chunk || (changed && galaxy_seconds() >= entry->next_stored))
		{
			if (!entry->chunk)
			{
				memcpy(entry->pending_words, words, sizeof(words));
				entry->pending_rows_serial = entry->rows_serial;
				/* (timed from a cycle's start, so its slices fit in the period) */
				entry->next_stored = galaxy_seconds() + GALAXY_STORED_PERIOD;
			}
			galaxy_draw(entry, entry->pending_words, entry->chunk, GALAXY_STORED_CHUNKS);
			if (++entry->chunk == GALAXY_STORED_CHUNKS)
			{
				entry->chunk = 0;
				memcpy(entry->words, entry->pending_words, sizeof(entry->words));
			}
		}
	}
	entry->last_used = galaxy.frame;
	return entry->output;
}

void xgpu_vulkan_galaxy_frame_end(void)
{
	struct galaxy_entry **link = &galaxy.entries;

	if (!galaxy.ready)
		return;
	galaxy.frame++;
	galaxy_garbage_collect();
	if (galaxy.times)
	{
		uint32_t slot;

		for (slot = 0; slot < GALAXY_TIMES_SLOTS; slot++)
			galaxy_times_read(slot);
	}
	while (*link)
	{
		struct galaxy_entry *entry = *link;

		if (galaxy.frame - entry->last_used <= 1800)
		{
			link = &entry->next;
			continue;
		}
		*link = entry->next;
		galaxy_entry_forget(entry);
		free(entry);
	}
}

int xgpu_vulkan_galaxy_create(const struct xgpu_vulkan_galaxy_device *device)
{
	VkDescriptorSetLayoutBinding binding[2];
	VkDescriptorSetLayoutCreateInfo set;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkSamplerCreateInfo sampler;

	memset(&galaxy, 0, sizeof(galaxy));
	galaxy.device = device->device;
	galaxy.memory = device->memory;
	galaxy.cache = device->cache;
	galaxy.type = device->type;
	galaxy.early_commands = device->early_commands;
	galaxy.timestamp_period = device->timestamp_period;
	if (!galaxy.early_commands)
		goto failed;
#define LOAD(name) galaxy.name = (PFN_##name)device->get_device_proc_addr(device->device, #name); if (!galaxy.name) goto failed;
	GALAXY_FUNCTIONS(LOAD)
#undef LOAD
	memset(binding, 0, sizeof(binding));
	binding[0].binding = 0;
	binding[1].binding = 1;
	binding[0].descriptorType = binding[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding[0].descriptorCount = binding[1].descriptorCount = 1;
	binding[0].stageFlags = binding[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set, 0, sizeof(set));
	set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set.bindingCount = 2;
	set.pBindings = binding;
	if (galaxy.vkCreateDescriptorSetLayout(galaxy.device, &set, NULL, &galaxy.resolve_set_layout) != VK_SUCCESS)
		goto failed;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.size = 80;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &push;
	if (galaxy.vkCreatePipelineLayout(galaxy.device, &layout, NULL, &galaxy.particle_layout) != VK_SUCCESS)
		goto failed;
	push.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	push.size = 16;
	layout.setLayoutCount = 1;
	layout.pSetLayouts = &galaxy.resolve_set_layout;
	if (galaxy.vkCreatePipelineLayout(galaxy.device, &layout, NULL, &galaxy.resolve_layout) != VK_SUCCESS)
		goto failed;
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.maxLod = 1000.0f;
	if (galaxy.vkCreateSampler(galaxy.device, &sampler, NULL, &galaxy.sampler) != VK_SUCCESS)
		goto failed;
	galaxy.ready = 1;
	return 1;
failed:
	host_logf(HOST_LOG_WARN, "vulkan: menu galaxy cannot be set up: the original bitmap is drawn");
	xgpu_vulkan_galaxy_destroy();
	return 0;
}

void xgpu_vulkan_galaxy_destroy(void)
{
	struct galaxy_entry *entry;
	struct galaxy_garbage *garbage;

	if (!galaxy.device || !galaxy.vkDestroyBuffer)
	{
		memset(&galaxy, 0, sizeof(galaxy));
		return;
	}
	while ((entry = galaxy.entries) != NULL)
	{
		galaxy.entries = entry->next;
		if (entry->accumulation) xgpu_vulkan_image_destroy(entry->accumulation);
		if (entry->coarse) xgpu_vulkan_image_destroy(entry->coarse);
		if (entry->output) xgpu_vulkan_image_destroy(entry->output);
		galaxy_buffer_free(&entry->rows);
		free(entry->widths);
		if (entry->output_level_zero) galaxy.vkDestroyImageView(galaxy.device, entry->output_level_zero, NULL);
		if (entry->pool) galaxy.vkDestroyDescriptorPool(galaxy.device, entry->pool, NULL);
		free(entry);
	}
	while ((garbage = galaxy.garbage) != NULL)
	{
		galaxy.garbage = garbage->next;
		galaxy_buffer_free(&garbage->buffer);
		if (garbage->view) galaxy.vkDestroyImageView(galaxy.device, garbage->view, NULL);
		if (garbage->pool) galaxy.vkDestroyDescriptorPool(galaxy.device, garbage->pool, NULL);
		free(garbage);
	}
	if (galaxy.times) galaxy.vkDestroyQueryPool(galaxy.device, galaxy.times, NULL);
	if (galaxy.particle_pipeline) galaxy.vkDestroyPipeline(galaxy.device, galaxy.particle_pipeline, NULL);
	if (galaxy.resolve_pipeline) galaxy.vkDestroyPipeline(galaxy.device, galaxy.resolve_pipeline, NULL);
	if (galaxy.particle_vertex) galaxy.vkDestroyShaderModule(galaxy.device, galaxy.particle_vertex, NULL);
	if (galaxy.particle_fragment) galaxy.vkDestroyShaderModule(galaxy.device, galaxy.particle_fragment, NULL);
	if (galaxy.resolve_vertex) galaxy.vkDestroyShaderModule(galaxy.device, galaxy.resolve_vertex, NULL);
	if (galaxy.resolve_fragment) galaxy.vkDestroyShaderModule(galaxy.device, galaxy.resolve_fragment, NULL);
	if (galaxy.sampler) galaxy.vkDestroySampler(galaxy.device, galaxy.sampler, NULL);
	if (galaxy.particle_layout) galaxy.vkDestroyPipelineLayout(galaxy.device, galaxy.particle_layout, NULL);
	if (galaxy.resolve_layout) galaxy.vkDestroyPipelineLayout(galaxy.device, galaxy.resolve_layout, NULL);
	if (galaxy.resolve_set_layout) galaxy.vkDestroyDescriptorSetLayout(galaxy.device, galaxy.resolve_set_layout, NULL);
	memset(&galaxy, 0, sizeof(galaxy));
}
