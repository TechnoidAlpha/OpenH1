/*
XGPU_VULKAN_DLSS.C

display.temporal_aa "dlss" in the Vulkan backend (docs/temporal-aa.md,
xgpu_vulkan_dlss.h): NVIDIA DLSS Super Resolution through the module beside
the executable, which alone holds NVIDIA's NGX library.

- Loaded before the instance is made: the instance's and the device's
  extensions NGX asks for are added (those they have), and only then; NGX
  begun once the device is made, on an NVIDIA GPU alone. The module is the
  DLSS add-on's, in the player's add-ons folder (dlss_addon_folder.h: the
  game downloads it, port/linux/src/dlss_addon.c), else a build's beside
  the executable (configure.py --dlss). Installed while the game runs, it
  is loaded at the next start: NGX's extensions are the instance's and
  the device's from their making, which the backend does not make again.
- Each window (split screen's four) has its own feature, made for its
  render size and output size, and made again when they change. The
  inputs are FSR's (xgpu_vulkan_fsr.h's frame): the colour, the depth
  (reversed), the motion (a fraction of the view: scaled by the render's
  size into its pixels), the jitter and the reset, read in place (their
  corner given). The output is the module's own RGBA16F image, blitted into
  the destination's rectangle.
- On the core's command buffer between wide barriers, as FSR's work.
- HALO_PT_RR opts the source-lit path into Ray Reconstruction (ABI 2).
  On a full floating-point DLSS view, PT hands its noisy frame and guides
  to NGX before the HUD. Other views use their usual temporal method.
- Frame Generation (the module's ABI 3; display.frame_generation "dlss",
  xgpu_vulkan_framegen.c's generator): one feature, made for the back
  buffer's size and format and the 3D view's render size, and made again
  as they change. The inputs are read in place (xgpu_vulkan_framegen.c's
  copies, and the frame drawn); the output is the module's own image of
  the back buffer's format (a storage image: NGX's write), copied into the
  generated frame's image. "FRAME GENERATION" in debug.pass_times.

Render thread alone, as the core.
*/

#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_framegen.h"
#include "host.h"
#include "host_load_trace.h"

/* (xgpu_vulkan.c's shared pipeline cache) */
VkPipelineCache xgpu_vulkan_pipeline_cache(void);

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#elif !defined(__ANDROID__) && !defined(__APPLE__)
#include <dlfcn.h>
#endif

#define GARBAGE 16
#define RR_POOLS 12

struct dlss_output
{
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	uint32_t width, height;
	VkFormat format;
};

struct dlss_context
{
	void *feature;
	uint32_t render[2], output[2];
	int hdr, reset;
	struct dlss_output output_image;
};

static struct
{
	const struct openh1_dlss *calls;
	int ready, failed_said;
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	struct dlss_context contexts[XGPU_VULKAN_FSR_WINDOWS];
	struct
	{
		int ready, pending, fresh;
		VkDescriptorSet sets[2];
		unsigned reserved_pool;
		uint32_t preset;
		char version[64];
		uint32_t seen_width, seen_height;
		uint64_t seen_frame, guide_frame, last_frame, linear_frame, pure_linear_frame;
		int linear_pending, linear_depth, pure_linear_active;
		int linear_flushed_early, linear_probe_countdown;
		struct xgpu_vulkan_image *linear_target, *linear_source, *linear_albedo, *pure_linear_target;
		struct xgpu_vulkan_dlss_pt_frame pt;
		void *feature;
		struct dlss_output decoded, denoised, encoded, bias_mask;
		struct xgpu_vulkan_image *denoised_image;
		VkDescriptorSetLayout set_layout;
		VkPipelineLayout layout;
		VkPipeline transfer;
		VkDescriptorPool pools[RR_POOLS];
		uint64_t serials[RR_POOLS];
	} rr;
	/* features and images let go of, released once the submission that
	last used them is done */
	struct
	{
		void *feature;
		struct dlss_output images[4];
		uint64_t serial;
	} garbage[GARBAGE];
	uint32_t garbage_count;
	double recording;
	uint32_t recorded;
	/* Frame Generation: available (and said once that it failed), its
	feature, the size, format and render size it was made for, its output */
	int fg_ready, fg_failed_said;
	void *fg_feature;
	uint32_t fg_size[2], fg_render[2];
	VkFormat fg_format;
	struct dlss_output fg_output;
#define DLSS_FUNCTIONS(F) \
	F(vkCreateImage) F(vkDestroyImage) F(vkGetImageMemoryRequirements) F(vkAllocateMemory) F(vkFreeMemory) \
	F(vkBindImageMemory) F(vkCreateImageView) F(vkDestroyImageView) F(vkCmdPipelineBarrier) F(vkCmdBlitImage) \
	F(vkCreateSampler) F(vkDestroySampler) F(vkCreateShaderModule) F(vkDestroyShaderModule) \
	F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) F(vkCreatePipelineLayout) \
	F(vkDestroyPipelineLayout) F(vkCreateComputePipelines) F(vkDestroyPipeline) F(vkCreateDescriptorPool) \
	F(vkDestroyDescriptorPool) F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) \
	F(vkCmdClearColorImage) F(vkCmdClearDepthStencilImage) F(vkCmdCopyBufferToImage) F(vkCmdCopyImageToBuffer) \
	F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements) F(vkBindBufferMemory) F(vkMapMemory) \
	F(vkUnmapMemory) F(vkCmdCopyImage)
#define DECLARE(name) PFN_##name name;
	DLSS_FUNCTIONS(DECLARE)
#undef DECLARE
} dlss;




/* ---------- the module */

#if !defined(__ANDROID__) && !defined(__APPLE__)
/* the bundled module beside the executable (or in ../lib/openh1 via rpath on
Linux) loaded: its entry, NULL if absent or unusable */
static openh1_dlss_entry module_open(void)
{
#ifdef _WIN32
	HMODULE library = LoadLibraryExW(L"openh1_dlss.dll", NULL,
		LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);

	return library ? (openh1_dlss_entry)(void *)GetProcAddress(library, "openh1_dlss") : NULL;
#else
	/* (beside the executable: its rpath's $ORIGIN:$ORIGIN/../lib/openh1) */
	void *library = dlopen("libopenh1_dlss.so", RTLD_NOW | RTLD_LOCAL);

	return library ? (openh1_dlss_entry)dlsym(library, "openh1_dlss") : NULL;
#endif
}
#endif

int xgpu_vulkan_dlss_load(void)
{
#if defined(__ANDROID__) || defined(__APPLE__)
	return 0;
#else
	openh1_dlss_entry entry = NULL;

	if (dlss.calls)
		return 1;
	if (getenv("HALO_VULKAN_NO_DLSS"))
		return 0;
	entry = module_open();
	if (!entry)
		return 0;
	dlss.calls = entry();
	/* (an older module, ABI 1, still gives Super Resolution: its calls are
	the first ones) */
	if (!dlss.calls || dlss.calls->abi < 1 || dlss.calls->abi > OPENH1_DLSS_ABI)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.temporal_aa \"dlss\": the DLSS module is of another build");
		dlss.calls = NULL;
		return 0;
	}
	return 1;
#endif
}

/* (names not already there that the instance or device has) */
static uint32_t names_add(const char **wanted, uint32_t wanted_count, const char **names, uint32_t count,
	uint32_t capacity, int (*available)(const char *name), const char *what)
{
	uint32_t index, have;

	for (index = 0; index < wanted_count && count < capacity; index++)
	{
		for (have = 0; have < count && strcmp(names[have], wanted[index]); have++)
		{
		}
		if (have < count)
			continue;
		if (!available(wanted[index]))
		{
			host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"dlss\": the %s has no %s", what, wanted[index]);
			continue;
		}
		names[count++] = wanted[index];
	}
	return count;
}

uint32_t xgpu_vulkan_dlss_instance_extensions(const char **names, uint32_t count, uint32_t capacity,
	int (*available)(const char *name))
{
	const char *wanted[16];
	uint32_t wanted_count;

	if (!dlss.calls)
		return count;
	wanted_count = dlss.calls->instance_extensions(wanted, 16);
	return names_add(wanted, wanted_count, names, count, capacity, available, "instance");
}

uint32_t xgpu_vulkan_dlss_device_extensions(VkInstance instance, VkPhysicalDevice physical,
	PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **names, uint32_t count, uint32_t capacity,
	int (*available)(const char *name))
{
	const char *wanted[16];
	uint32_t wanted_count;

	if (!dlss.calls)
		return count;
	wanted_count = dlss.calls->device_extensions(instance, physical, get_instance_proc_addr, wanted, 16);
	return names_add(wanted, wanted_count, names, count, capacity, available, "device");
}

static void module_log(int warning, const char *line)
{
	host_logf(warning ? HOST_LOG_WARN : HOST_LOG_INFO, "vulkan: display.temporal_aa \"dlss\": %s", line);
}

int xgpu_vulkan_dlss_create(const struct xgpu_vulkan_dlss_device *device)
{
	const struct openh1_dlss *calls = dlss.calls;

	memset(&dlss, 0, sizeof(dlss));
	dlss.calls = calls;
	if (!calls)
		return 0;
	dlss.device = device->device;
	dlss.memory = device->memory;
#define LOAD(name) dlss.name = (PFN_##name)device->get_device_proc_addr(device->device, #name); \
	if (!dlss.name) return 0;
	DLSS_FUNCTIONS(LOAD)
#undef LOAD
	if (!calls->initialize(device->instance, device->physical, device->device, device->get_instance_proc_addr,
		device->get_device_proc_addr, device->data_folder, module_log))
		return 0;
	dlss.ready = 1;
	if (!(getenv("HALO_PT_RR") && !strcmp(getenv("HALO_PT_RR"), "0")))
	{
		dlss.rr.ready = calls->abi >= 2 && calls->rr_available(dlss.rr.version, sizeof(dlss.rr.version));
		host_logf(HOST_LOG_INFO, "vulkan: PT Ray Reconstruction %s", dlss.rr.ready ?
			"available for full-window floating-point DLSS views" : "unavailable, using the PT resolve");
	}
	/* (Frame Generation: the module's ABI 3, the GPU's and the runtime's) */
	{
		uint32_t most = 0;

		dlss.fg_ready = calls->abi >= 3 && calls->fg_available(&most);
		host_logf(HOST_LOG_INFO, "vulkan: DLSS Frame Generation: %s", dlss.fg_ready ? "available" :
			calls->abi < 3 ? "not available (the add-on's module is older)" :
			"not available (the GPU, its driver or the runtime)");
	}
	return 1;
}

/* ---------- the output images */

static void output_free(struct dlss_output *image)
{
	if (image->view)
		dlss.vkDestroyImageView(dlss.device, image->view, NULL);
	if (image->image)
		dlss.vkDestroyImage(dlss.device, image->image, NULL);
	if (image->memory)
		dlss.vkFreeMemory(dlss.device, image->memory, NULL);
	memset(image, 0, sizeof(*image));
}

static void garbage_collect(int all)
{
	uint64_t completed = all ? (uint64_t)-1 : xgpu_vulkan_completed();
	uint32_t index = 0;

	while (index < dlss.garbage_count)
	{
		if (dlss.garbage[index].serial <= completed)
		{
			if (dlss.garbage[index].feature && dlss.calls)
				dlss.calls->feature_release(dlss.garbage[index].feature);
			output_free(&dlss.garbage[index].images[0]);
			output_free(&dlss.garbage[index].images[1]);
			output_free(&dlss.garbage[index].images[2]);
			output_free(&dlss.garbage[index].images[3]);
			dlss.garbage[index] = dlss.garbage[--dlss.garbage_count];
		}
		else
		{
			index++;
		}
	}
}

/* (a feature and its images let go of, once the work that used them is
done) */
static void garbage_add(void *feature, const struct dlss_output *first, const struct dlss_output *second,
	const struct dlss_output *third, const struct dlss_output *fourth)
{
	if (!feature && !first->image && (!second || !second->image) && (!third || !third->image) &&
		(!fourth || !fourth->image))
		return;
	if (dlss.garbage_count == GARBAGE)
	{
		xgpu_vulkan_wait(dlss.garbage[0].serial);
		garbage_collect(0);
	}
	if (dlss.garbage_count < GARBAGE)
	{
		memset(&dlss.garbage[dlss.garbage_count], 0, sizeof(dlss.garbage[0]));
		dlss.garbage[dlss.garbage_count].feature = feature;
		dlss.garbage[dlss.garbage_count].images[0] = *first;
		if (second)
			dlss.garbage[dlss.garbage_count].images[1] = *second;
		if (third)
			dlss.garbage[dlss.garbage_count].images[2] = *third;
		if (fourth)
			dlss.garbage[dlss.garbage_count].images[3] = *fourth;
		dlss.garbage[dlss.garbage_count].serial = xgpu_vulkan_serial();
		dlss.garbage_count++;
	}
}

/* (a window's feature and image let go of) */
static void context_release(struct dlss_context *context)
{
	garbage_add(context->feature, &context->output_image, NULL, NULL, NULL);
	memset(context, 0, sizeof(*context));
}

/* NGX Vulkan requires VK_PIPELINE_STAGE_ALL_COMMANDS_BIT around feature creation,
image transitions, and EvaluateFeature (DLSS 3.10 RR internally overlaps stages
beyond bare COMPUTE|TRANSFER, causing Xid 13 MMU faults with 2+ frames in flight). */
static VkPipelineStageFlags dlss_ngx_stage(void)
{
	return VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
}

/* an image of format the feature or the composition writes (storage) and
a blit or the feature reads, into the GENERAL layout with the work
recorded */
static int image_make(VkCommandBuffer commands, struct dlss_output *image, uint32_t width, uint32_t height,
	VkFormat format)
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkImageMemoryBarrier transition;
	uint32_t type;

	memset(image, 0, sizeof(*image));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
		VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (dlss.vkCreateImage(dlss.device, &info, NULL, &image->image) != VK_SUCCESS)
	{
		image->image = VK_NULL_HANDLE;
		return 0;
	}
	dlss.vkGetImageMemoryRequirements(dlss.device, image->image, &requirements);
	for (type = 0; type < dlss.memory.memoryTypeCount; type++)
	{
		if ((requirements.memoryTypeBits & (1u << type)) &&
			(dlss.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
			break;
	}
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	if (type == dlss.memory.memoryTypeCount ||
		dlss.vkAllocateMemory(dlss.device, &allocate, NULL, &image->memory) != VK_SUCCESS ||
		dlss.vkBindImageMemory(dlss.device, image->image, image->memory, 0) != VK_SUCCESS)
	{
		output_free(image);
		return 0;
	}
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = info.format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = 1;
	if (dlss.vkCreateImageView(dlss.device, &view, NULL, &image->view) != VK_SUCCESS)
	{
		image->view = VK_NULL_HANDLE;
		output_free(image);
		return 0;
	}
	image->width = width;
	image->height = height;
	image->format = format;
	memset(&transition, 0, sizeof(transition));
	transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	transition.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	transition.image = image->image;
	transition.subresourceRange = view.subresourceRange;
	dlss.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, dlss_ngx_stage(), 0, 0,
		NULL, 0, NULL, 1, &transition);
	return 1;
}

/* ---------- a frame */

static void blit(VkCommandBuffer commands, VkImage from, const int32_t source[4], VkImage to,
	const int32_t destination[4], VkFilter filter)
{
	VkImageBlit region;

	memset(&region, 0, sizeof(region));
	region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
	region.srcOffsets[0].x = source[0];
	region.srcOffsets[0].y = source[1];
	region.srcOffsets[1].x = source[2];
	region.srcOffsets[1].y = source[3];
	region.srcOffsets[1].z = 1;
	region.dstOffsets[0].x = destination[0];
	region.dstOffsets[0].y = destination[1];
	region.dstOffsets[1].x = destination[2];
	region.dstOffsets[1].y = destination[3];
	region.dstOffsets[1].z = 1;
	dlss.vkCmdBlitImage(commands, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &region, filter);
}

/* (a frame DLSS cannot do: the view scaled into the destination as it is,
linearly, rather than nothing) */
static void fallback_blit(const struct xgpu_vulkan_fsr_frame *frame, const struct dlss_output *corrected)
{
	struct xgpu_vulkan_image *read[1], *written[1];
	VkCommandBuffer commands;

	if (!dlss.vkCmdBlitImage || (!corrected && frame->color == frame->destination))
		return;
	read[0] = frame->color;
	written[0] = frame->destination;
	commands = xgpu_vulkan_outside_begin(read, 1, written, 1);
	blit(commands, corrected ? corrected->image : xgpu_vulkan_image_handle(frame->color), frame->source,
		xgpu_vulkan_image_handle(frame->destination),
		frame->destination_rectangle, VK_FILTER_LINEAR);
	xgpu_vulkan_outside_end(commands);
}

static struct openh1_dlss_image image_of(struct xgpu_vulkan_image *image, VkImageAspectFlags aspect)
{
	struct openh1_dlss_image made;

	made.image = xgpu_vulkan_image_handle(image);
	made.view = xgpu_vulkan_image_view(image);
	made.format = xgpu_vulkan_image_format(image);
	made.width = xgpu_vulkan_image_description(image)->width;
	made.height = xgpu_vulkan_image_description(image)->height;
	made.aspect = aspect;
	return made;
}

static struct openh1_dlss_image rr_image(const struct dlss_output *image);

static int upscale(int window, const struct xgpu_vulkan_fsr_frame *frame, const struct dlss_output *corrected)
{
	struct dlss_context *context = window >= 0 && window < XGPU_VULKAN_FSR_WINDOWS ? &dlss.contexts[window] : NULL;
	const struct xgpu_vulkan_image_description *source, *destination;
	struct xgpu_vulkan_image *read[3], *written[1];
	struct openh1_dlss_frame evaluate;
	VkCommandBuffer commands;
	VkMemoryBarrier memory;
	uint32_t render[2], output[2];
	int32_t whole[4];
	int hdr = frame->hdr != 0, ok;

	if (!dlss.ready || !context || !frame->color || !frame->depth || !frame->motion || !frame->destination)
		return 0;
	source = xgpu_vulkan_image_description(frame->color);
	destination = xgpu_vulkan_image_description(frame->destination);
	if (frame->source[2] - frame->source[0] < 8 || frame->source[3] - frame->source[1] < 8 ||
		frame->destination_rectangle[2] - frame->destination_rectangle[0] < 8 ||
		frame->destination_rectangle[3] - frame->destination_rectangle[1] < 8 || frame->source[0] < 0 ||
		frame->source[1] < 0 || frame->source[2] > (int32_t)source->width || frame->source[3] > (int32_t)source->height ||
		frame->destination_rectangle[0] < 0 || frame->destination_rectangle[1] < 0 ||
		frame->destination_rectangle[2] > (int32_t)destination->width ||
		frame->destination_rectangle[3] > (int32_t)destination->height ||
		xgpu_vulkan_image_description(frame->motion)->width != source->width ||
		xgpu_vulkan_image_description(frame->motion)->height != source->height ||
		xgpu_vulkan_image_description(frame->depth)->width != source->width ||
		xgpu_vulkan_image_description(frame->depth)->height != source->height)
		return 0;
	render[0] = (uint32_t)(frame->source[2] - frame->source[0]);
	render[1] = (uint32_t)(frame->source[3] - frame->source[1]);
	output[0] = (uint32_t)(frame->destination_rectangle[2] - frame->destination_rectangle[0]);
	output[1] = (uint32_t)(frame->destination_rectangle[3] - frame->destination_rectangle[1]);
	garbage_collect(0);
	xgpu_vulkan_pass_owner("DLSS");
	read[0] = frame->color;
	read[1] = frame->depth;
	read[2] = frame->motion;
	written[0] = frame->destination;
	commands = xgpu_vulkan_outside_begin(read, 3, written, 1);
	if (!context->feature || context->render[0] != render[0] || context->render[1] != render[1] ||
		context->output[0] != output[0] || context->output[1] != output[1] || context->hdr != hdr)
	{
		struct openh1_dlss_create create;

		context_release(context);
		memset(&create, 0, sizeof(create));
		create.render[0] = render[0];
		create.render[1] = render[1];
		create.output[0] = output[0];
		create.output[1] = output[1];
		create.hdr = hdr;
		if (!image_make(commands, &context->output_image, output[0], output[1], VK_FORMAT_R16G16B16A16_SFLOAT) ||
			!(context->feature = dlss.calls->feature_create(commands, &create)))
		{
			if (!dlss.failed_said)
				host_logf(HOST_LOG_WARN, "vulkan: display.temporal_aa \"dlss\": a window's feature cannot be made");
			dlss.failed_said = 1;
			context_release(context);
			xgpu_vulkan_outside_end(commands);
			xgpu_vulkan_pass_owner(NULL);
			return 0;
		}
		memcpy(context->render, render, sizeof(render));
		memcpy(context->output, output, sizeof(output));
		context->hdr = hdr;
	}
	memset(&evaluate, 0, sizeof(evaluate));
	evaluate.color = corrected ? rr_image(corrected) : image_of(frame->color, VK_IMAGE_ASPECT_COLOR_BIT);
	evaluate.depth = image_of(frame->depth, VK_IMAGE_ASPECT_DEPTH_BIT);
	evaluate.motion = image_of(frame->motion, VK_IMAGE_ASPECT_COLOR_BIT);
	evaluate.output.image = context->output_image.image;
	evaluate.output.view = context->output_image.view;
	evaluate.output.format = VK_FORMAT_R16G16B16A16_SFLOAT;
	evaluate.output.width = output[0];
	evaluate.output.height = output[1];
	evaluate.output.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	evaluate.corner[0] = (uint32_t)frame->source[0];
	evaluate.corner[1] = (uint32_t)frame->source[1];
	memcpy(evaluate.render, render, sizeof(render));
	evaluate.jitter[0] = frame->jitter[0];
	evaluate.jitter[1] = frame->jitter[1];
	/* (the motion a fraction of the view: the render's pixels) */
	evaluate.motion_scale[0] = (float)render[0];
	evaluate.motion_scale[1] = (float)render[1];
	evaluate.reset = frame->reset || context->reset;
	ok = dlss.calls->feature_evaluate(commands, context->feature, &evaluate);
	if (ok)
	{
		context->reset = 0;
		memset(&memory, 0, sizeof(memory));
		memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		memory.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		memory.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		dlss.vkCmdPipelineBarrier(commands, dlss_ngx_stage(), VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
			&memory, 0, NULL, 0, NULL);
		whole[0] = whole[1] = 0;
		whole[2] = (int32_t)output[0];
		whole[3] = (int32_t)output[1];
		blit(commands, context->output_image.image, whole, xgpu_vulkan_image_handle(frame->destination),
			frame->destination_rectangle, VK_FILTER_NEAREST);
	}
	else if (!dlss.failed_said)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.temporal_aa \"dlss\": a frame cannot be recorded");
		dlss.failed_said = 1;
	}
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_pass_owner(NULL);
	return ok;
}

/* The last full-window DLSS call supplies the actual render size. This keeps
   an SDR, split-screen, FSR or reference view on its regular PT path. */
static int rr_prepare(void)
{
	struct xgpu_vulkan_sampler_description nearest = { 0 }, linear = { 0 };
	VkDescriptorSetLayoutBinding binding[5] = { 0 };
	VkDescriptorSetLayoutCreateInfo descriptors = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
	VkPipelineLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	VkComputePipelineCreateInfo pipeline = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	VkSampler sampler, albedo_sampler;
	unsigned i;

	nearest.anisotropy = 1;
	sampler = xgpu_vulkan_sampler(&nearest);
	linear.minify = linear.magnify = XGPU_VULKAN_FILTER_LINEAR;
	linear.address[0] = linear.address[1] = linear.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	linear.anisotropy = 1;
	albedo_sampler = xgpu_vulkan_sampler(&linear);
	if (!sampler || !albedo_sampler)
		return 0;
	for (i = 0; i < 5; i++)
	{
		int is_sampler = i == 0 || i == 1 || i == 3;
		binding[i].binding = i;
		binding[i].descriptorType = is_sampler ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		binding[i].descriptorCount = 1;
		binding[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		binding[i].pImmutableSamplers = i == 1 ? &albedo_sampler : is_sampler ? &sampler : NULL;
	}
	descriptors.bindingCount = 5;
	descriptors.pBindings = binding;
	if (dlss.vkCreateDescriptorSetLayout(dlss.device, &descriptors, NULL, &dlss.rr.set_layout) != VK_SUCCESS)
		return 0;
	layout.setLayoutCount = 1;
	layout.pSetLayouts = &dlss.rr.set_layout;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &push;
	if (dlss.vkCreatePipelineLayout(dlss.device, &layout, NULL, &dlss.rr.layout) != VK_SUCCESS)
		return 0;
	pipeline.layout = dlss.rr.layout;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = xgpu_vulkan_lt2_kernel_built_in("lt2_pt_rr_transfer.comp");
	pipeline.stage.pName = "main";
	if (!pipeline.stage.module || dlss.vkCreateComputePipelines(dlss.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline,
		NULL, &dlss.rr.transfer) != VK_SUCCESS)
		return 0;
	xgpu_vulkan_pipeline_cache_grew(1);
	return 1;
}

int xgpu_vulkan_dlss_rr_available(void)
{
	return dlss.ready && dlss.rr.ready;
}

int xgpu_vulkan_dlss_rr_prepare(void)
{
	if (!dlss.ready || !dlss.rr.ready)
		return 0;
	if (dlss.rr.transfer)
		return 1;
	return rr_prepare();
}

static void rr_disable(const char *why)
{
	host_logf(HOST_LOG_WARN, "vulkan: PT Ray Reconstruction disabled: %s; returning to PT resolve and DLSS SR", why);
	dlss.rr.ready = dlss.rr.pending = 0;
}

static int rr_sets(VkDescriptorSet sets[2]);

int xgpu_vulkan_dlss_pt_enabled(const int32_t rectangle[4], uint32_t width, uint32_t height)
{
	if (!dlss.rr.ready || !dlss.rr.feature || !width || !height ||
		width != dlss.rr.seen_width || height != dlss.rr.seen_height ||
		rectangle[0] || rectangle[1] || rectangle[2] != (int32_t)width || rectangle[3] != (int32_t)height ||
		xgpu_vulkan_frame_number() - dlss.rr.seen_frame > 1)
		return 0;
	if (!rr_sets(dlss.rr.sets))
	{
		rr_disable("could not allocate the color-transfer descriptors");
		return 0;
	}
	return 1;
}

void xgpu_vulkan_dlss_pt_frame(const struct xgpu_vulkan_dlss_pt_frame *frame)
{
	dlss.rr.pending = frame != NULL;
	if (frame)
	{
		dlss.rr.pt = *frame;
		dlss.rr.guide_frame = xgpu_vulkan_frame_number();
	}
}

static void rr_release(void)
{
	garbage_add(dlss.rr.feature, &dlss.rr.decoded, &dlss.rr.denoised, &dlss.rr.encoded, &dlss.rr.bias_mask);
	if (dlss.rr.denoised_image)
	{
		xgpu_vulkan_image_destroy(dlss.rr.denoised_image);
		dlss.rr.denoised_image = NULL;
	}
	dlss.rr.feature = NULL;
	dlss.rr.linear_flushed_early = 0;
	dlss.rr.linear_probe_countdown = 0;
	dlss.rr.pure_linear_active = 0;
	dlss.rr.pure_linear_target = NULL;
	dlss.rr.pure_linear_frame = 0;
	memset(&dlss.rr.decoded, 0, sizeof(dlss.rr.decoded));
	memset(&dlss.rr.denoised, 0, sizeof(dlss.rr.denoised));
	memset(&dlss.rr.encoded, 0, sizeof(dlss.rr.encoded));
	memset(&dlss.rr.bias_mask, 0, sizeof(dlss.rr.bias_mask));
}

static void rr_barrier(VkCommandBuffer commands, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
	VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
	VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	barrier.srcAccessMask = src_access;
	barrier.dstAccessMask = dst_access;
	dlss.vkCmdPipelineBarrier(commands, src_stage, dst_stage, 0, 1, &barrier, 0, NULL, 0, NULL);
}

/* One pair of sets per submission. Descriptors must remain unchanged until
   all work using that submission's pool has completed. */
static int rr_sets(VkDescriptorSet sets[2])
{
	uint64_t serial = xgpu_vulkan_serial();
	unsigned slot = (unsigned)(serial % RR_POOLS);
	VkDescriptorPool pool = dlss.rr.pools[slot];
	VkDescriptorSetLayout layouts[2] = { dlss.rr.set_layout, dlss.rr.set_layout };
	VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	if (!pool)
	{
		VkDescriptorPoolSize sizes[2] = {
			{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 24 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16 }
		};
		VkDescriptorPoolCreateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
		info.maxSets = 8;
		info.poolSizeCount = 2;
		info.pPoolSizes = sizes;
		if (dlss.vkCreateDescriptorPool(dlss.device, &info, NULL, &pool) != VK_SUCCESS)
			return 0;
		dlss.rr.pools[slot] = pool;
	}
	else if (dlss.rr.serials[slot] != serial)
	{
		if (dlss.rr.serials[slot] > xgpu_vulkan_completed())
			xgpu_vulkan_wait(dlss.rr.serials[slot]);
		if (dlss.vkResetDescriptorPool(dlss.device, pool, 0) != VK_SUCCESS)
			return 0;
	}
	dlss.rr.reserved_pool = slot;
	dlss.rr.serials[slot] = serial;
	alloc.descriptorPool = pool;
	alloc.descriptorSetCount = 2;
	alloc.pSetLayouts = layouts;
	return dlss.vkAllocateDescriptorSets(dlss.device, &alloc, sets) == VK_SUCCESS;
}

static void rr_transfer(VkCommandBuffer commands, VkDescriptorSet set, VkImageView source, VkImageView coverage,
	VkImageView into, VkImageView pre_transp, VkImageView bias_out, uint32_t width, uint32_t height, uint32_t encode)
{
	VkDescriptorImageInfo images[5] = { { 0 } };
	VkWriteDescriptorSet writes[5] = { { 0 } };
	unsigned i;

	images[0].imageView = source;
	images[1].imageView = coverage;
	images[2].imageView = into;
	images[3].imageView = pre_transp ? pre_transp : coverage;
	images[4].imageView = bias_out ? bias_out : into;
	for (i = 0; i < 5; i++)
	{
		int is_sampler = i == 0 || i == 1 || i == 3;
		images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = set;
		writes[i].dstBinding = i;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = is_sampler ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[i].pImageInfo = &images[i];
	}
	dlss.vkUpdateDescriptorSets(dlss.device, 5, writes, 0, NULL);
	dlss.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, dlss.rr.transfer);
	dlss.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, dlss.rr.layout, 0, 1, &set, 0, NULL);
	dlss.vkCmdPushConstants(commands, dlss.rr.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(encode), &encode);
	dlss.vkCmdDispatch(commands, (width + 7) / 8, (height + 7) / 8, 1);
}

static struct openh1_dlss_image rr_image(const struct dlss_output *image)
{
	struct openh1_dlss_image resource;
	resource.image = image->image;
	resource.view = image->view;
	resource.format = image->format;
	resource.width = image->width;
	resource.height = image->height;
	resource.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	return resource;
}

static int rr_camera(const struct xgpu_vulkan_fsr_frame *view, struct openh1_dlss_rr_frame *frame)
{
	const float (*camera)[4] = dlss.rr.pt.camera;
	float axes[3][3], offset[2], length[3];
	float near = view->near_plane, far = view->far_plane;
	int axis, k;

	const char *yup_env = getenv("HALO_PT_RR_CAMERA_YUP");
	int y_up = !(yup_env && strcmp(yup_env, "0") == 0);

	if (!(far > near && near > 0.0f))
		return 0;
	/* The raster's middle ray includes the viewport offset and the current
	   jitter. Remove its components along right and down to find forward. */
	for (k = 0; k < 3; k++)
		axes[2][k] = camera[1][k];
	for (axis = 0; axis < 2; axis++)
	{
		const float *v = camera[axis + 2];
		float squared = v[0]*v[0] + v[1]*v[1] + v[2]*v[2];
		if (!(squared > 0.0f))
			return 0;
		offset[axis] = (camera[1][0]*v[0] + camera[1][1]*v[1] + camera[1][2]*v[2]) / squared;
		for (k = 0; k < 3; k++)
		{
			axes[axis][k] = (axis == 1 && y_up) ? -v[k] : v[k];
			axes[2][k] -= offset[axis] * v[k];
		}
	}
	for (axis = 0; axis < 3; axis++)
	{
		float *v = axes[axis];
		length[axis] = sqrtf(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
		if (!(length[axis] > 0.0f))
			return 0;
		for (k = 0; k < 3; k++)
			frame->world_to_view[k*4 + axis] = v[k] / length[axis];
		for (k = 0; k < 3; k++)
			frame->world_to_view[12 + axis] -= camera[0][k] * frame->world_to_view[k*4 + axis];
	}
	/* NGX row-vector matrices (D3D left-handed: +X right, +Y up, +Z forward,
	   matching framegen_camera), unjittered, reversed finite depth. */
	frame->world_to_view[15] = 1.0f;
	frame->view_to_clip[0] = length[2] / length[0];
	frame->view_to_clip[5] = length[2] / length[1];
	frame->view_to_clip[8] = -offset[0] - 2.0f * view->jitter[0] / frame->render[0];
	frame->view_to_clip[9] = y_up ? (offset[1] + 2.0f * view->jitter[1] / frame->render[1])
		: (-offset[1] - 2.0f * view->jitter[1] / frame->render[1]);
	frame->view_to_clip[10] = -near / (far - near);
	frame->view_to_clip[11] = 1.0f;
	frame->view_to_clip[14] = near * far / (far - near);
	return 1;
}

/* The transfer kernel writes rgba16f image2D. Other final targets use the
   feature's intermediate and the Vulkan blit that converts their format. */
static int rr_output_storage(const struct xgpu_vulkan_image *image)
{
	const struct xgpu_vulkan_image_description *description = xgpu_vulkan_image_description(image);
	return description->type == XGPU_VULKAN_IMAGE_2D && description->samples <= 1 && description->levels == 1 &&
		!description->channels && xgpu_vulkan_image_format(image) == VK_FORMAT_R16G16B16A16_SFLOAT &&
		xgpu_vulkan_image_storage(image) && xgpu_vulkan_image_view(image);
}

/* Optional HALO_PT_RR_PRESET override (a..f or 1..6; default 0 = NGX default). */
static uint32_t rr_preset_from_env(void)
{
	const char *env = getenv("HALO_PT_RR_PRESET");
	if (!env || !env[0])
		return 0;
	if (env[0] >= 'a' && env[0] <= 'f' && !env[1])
		return (uint32_t)(env[0] - 'a' + 1);
	if (env[0] >= 'A' && env[0] <= 'F' && !env[1])
		return (uint32_t)(env[0] - 'A' + 1);
	return (uint32_t)strtoul(env, NULL, 10);
}

static int rr_linear_depth_want(void)
{
	const char *env;

	if (!dlss.calls || dlss.calls->abi < 5)
		return 0;
	env = getenv("HALO_PT_RR_LINEAR_DEPTH");
	return !(env && strcmp(env, "0") == 0);
}

/* Allocate the feature before PT is allowed to bypass its resolve. Resizes
   and cold starts get an ordinary playable frame while this occurs. */
static int rr_arm(uint32_t w, uint32_t h, uint32_t ow, uint32_t oh, int direct)
{
	struct openh1_dlss_rr_create create = { { w, h }, { ow, oh }, (int)rr_preset_from_env(), rr_linear_depth_want() };
	struct xgpu_vulkan_image_description denoised_desc = { 0 };
	VkCommandBuffer commands;
	int ok;
	if (dlss.rr.feature && dlss.rr.decoded.width == w && dlss.rr.decoded.height == h &&
		dlss.rr.bias_mask.width == w && dlss.rr.bias_mask.height == h &&
		dlss.rr.denoised_image && dlss.rr.denoised.width == ow && dlss.rr.denoised.height == oh &&
		(direct || dlss.rr.encoded.image) && dlss.rr.linear_depth == create.linear_depth)
		return 1;
	if (!dlss.rr.transfer && !rr_prepare())
		return 0;
	garbage_collect(0);
	rr_release();
	denoised_desc.type = XGPU_VULKAN_IMAGE_2D;
	denoised_desc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	denoised_desc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE | XGPU_VULKAN_USAGE_COPIED;
	denoised_desc.width = ow;
	denoised_desc.height = oh;
	denoised_desc.depth_or_layers = 1;
	denoised_desc.levels = 1;
	dlss.rr.denoised_image = xgpu_vulkan_image_create(&denoised_desc);
	if (!dlss.rr.denoised_image || !xgpu_vulkan_image_storage(dlss.rr.denoised_image))
	{
		rr_release();
		return 0;
	}
	dlss.rr.denoised.width = ow;
	dlss.rr.denoised.height = oh;
	dlss.rr.denoised.format = VK_FORMAT_R16G16B16A16_SFLOAT;
	commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	ok = image_make(commands, &dlss.rr.decoded, w, h, VK_FORMAT_R16G16B16A16_SFLOAT) &&
		image_make(commands, &dlss.rr.bias_mask, w, h, VK_FORMAT_R8_UNORM) &&
		(direct || image_make(commands, &dlss.rr.encoded, ow, oh, VK_FORMAT_R16G16B16A16_SFLOAT)) &&
		(dlss.rr.feature = dlss.calls->rr_create(commands, &create)) != NULL;
	xgpu_vulkan_outside_end(commands);
	if (!ok)
		rr_release();
	dlss.rr.preset = create.preset;
	dlss.rr.linear_depth = ok ? create.linear_depth : 0;
	dlss.rr.fresh = 1;
	return ok;
}

static int rr_size(struct xgpu_vulkan_image *image, uint32_t width, uint32_t height)
{
	return image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height;
}

static int rr_upscale(const struct xgpu_vulkan_fsr_frame *view, const struct dlss_output **corrected)
{
	const struct xgpu_vulkan_dlss_pt_frame *pt = &dlss.rr.pt;
	int use_linear_depth = dlss.rr.linear_depth && pt->linear_depth != NULL;
	struct xgpu_vulkan_image *depth_src = use_linear_depth ? pt->linear_depth : view->depth;
	struct xgpu_vulkan_image *read[8] = { view->color, depth_src, view->motion, pt->normal_roughness,
		pt->diffuse_albedo, pt->specular_albedo, pt->hit_distance, pt->pre_transp };
	uint32_t read_count = 7u + (pt->pre_transp ? 1u : 0u);
	struct xgpu_vulkan_image *denoised_img = dlss.rr.denoised_image ? dlss.rr.denoised_image : pt->denoised;
	struct xgpu_vulkan_image *write[2] = { view->destination, NULL };
	uint32_t write_count = 1u;
	const struct xgpu_vulkan_image_description *render = xgpu_vulkan_image_description(view->color);
	const struct xgpu_vulkan_image_description *output = xgpu_vulkan_image_description(view->destination);
	struct openh1_dlss_rr_frame frame = { 0 };
	VkDescriptorSet *sets = dlss.rr.sets;
	VkCommandBuffer commands;
	unsigned i;
	int direct = rr_output_storage(view->destination), resized, ok, use_bias = 0, linear_out = 0;
	int pure_linear_hdr = (pt->linear_output == 2) &&
		xgpu_vulkan_image_format(view->color) == VK_FORMAT_R16G16B16A16_SFLOAT &&
		xgpu_vulkan_image_format(view->destination) == VK_FORMAT_R16G16B16A16_SFLOAT;

	if (!dlss.rr.pending || dlss.rr.guide_frame != xgpu_vulkan_frame_number())
		return 0;
	dlss.rr.pending = 0;
	dlss.rr.linear_pending = 0;
	dlss.rr.linear_target = dlss.rr.linear_source = dlss.rr.linear_albedo = NULL;
	dlss.rr.pure_linear_active = 0;
	dlss.rr.pure_linear_target = NULL;
	dlss.rr.pure_linear_frame = 0;
	frame.render[0] = render->width;
	frame.render[1] = render->height;
	resized = memcmp(view->source, pt->rectangle, sizeof(pt->rectangle)) ||
		dlss.rr.denoised.width != output->width || dlss.rr.denoised.height != output->height ||
		(!direct && !pure_linear_hdr && !dlss.rr.encoded.image) ||
		view->destination_rectangle[0] || view->destination_rectangle[1] ||
		view->destination_rectangle[2] != (int32_t)output->width ||
		view->destination_rectangle[3] != (int32_t)output->height;
	ok = !resized && (!dlss.rr.linear_depth || use_linear_depth) && rr_camera(view, &frame);
	for (i = 0; i < read_count; i++)
		ok = ok && rr_size(read[i], render->width, render->height);
	if (ok && dlss.calls && dlss.calls->abi >= 4 && pt->pre_transp &&
		(pure_linear_hdr || (dlss.rr.bias_mask.view &&
			dlss.rr.bias_mask.width == render->width && dlss.rr.bias_mask.height == render->height)))
	{
		const char *bm = getenv("HALO_PT_RR_BIAS_MASK");
		use_bias = !(bm && !strcmp(bm, "0"));
	}
	if (!pure_linear_hdr)
	{
		int try_linear = !dlss.rr.linear_flushed_early;
		if (dlss.rr.linear_flushed_early)
		{
			if (dlss.rr.linear_probe_countdown > 0)
				dlss.rr.linear_probe_countdown--;
			else
				try_linear = 1;
		}
		linear_out = ok && direct && try_linear && pt->linear_output && denoised_img &&
			rr_size(denoised_img, output->width, output->height) && rr_output_storage(denoised_img);
	}
	if (pure_linear_hdr)
	{
		/* Direct pure linear HDR: NGX writes directly to view->destination when storage-capable,
		 * otherwise to denoised_img followed by an exact linear copy/blit to view->destination. */
		if (!direct && denoised_img)
			write[write_count++] = denoised_img;
	}
	else if (linear_out)
		write[0] = denoised_img;
	else if (denoised_img)
		write[write_count++] = denoised_img;
	xgpu_vulkan_pass_owner("DLSS RR");
	commands = xgpu_vulkan_outside_begin(read, read_count, write, write_count);
	/* The light pass reserved the sets before any intervening submissions. */
	dlss.rr.serials[dlss.rr.reserved_pool] = xgpu_vulkan_serial();
	if (ok)
	{
		if (pure_linear_hdr)
		{
			/* Zero rr_transfer Mode 0 round-trip: view->color is already pure linear HDR RGBA16F
			 * and pt->pre_transp channel R already holds the dynamic emissive bias mask. */
			rr_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
				dlss_ngx_stage(), VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
			frame.color = image_of(view->color, VK_IMAGE_ASPECT_COLOR_BIT);
			frame.output = direct ? image_of(view->destination, VK_IMAGE_ASPECT_COLOR_BIT) :
				(denoised_img ? image_of(denoised_img, VK_IMAGE_ASPECT_COLOR_BIT) : rr_image(&dlss.rr.denoised));
		}
		else
		{
			/* outside_begin ordered all prior work before the decoder. */
			rr_transfer(commands, sets[0], xgpu_vulkan_image_view(view->color), xgpu_vulkan_image_view(pt->diffuse_albedo),
				dlss.rr.decoded.view, use_bias ? xgpu_vulkan_image_view(pt->pre_transp) : VK_NULL_HANDLE,
				use_bias ? dlss.rr.bias_mask.view : VK_NULL_HANDLE, render->width, render->height, use_bias ? 4u : 0u);
			rr_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				dlss_ngx_stage(), VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
			frame.color = rr_image(&dlss.rr.decoded);
			frame.output = denoised_img ? image_of(denoised_img, VK_IMAGE_ASPECT_COLOR_BIT) : rr_image(&dlss.rr.denoised);
		}
		frame.depth = image_of(depth_src, use_linear_depth ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT);
		frame.motion = image_of(view->motion, VK_IMAGE_ASPECT_COLOR_BIT);
		frame.normal_roughness = image_of(pt->normal_roughness, VK_IMAGE_ASPECT_COLOR_BIT);
		frame.specular_hit_distance = image_of(pt->hit_distance, VK_IMAGE_ASPECT_COLOR_BIT);
		frame.diffuse_albedo = image_of(pt->diffuse_albedo, VK_IMAGE_ASPECT_COLOR_BIT);
		frame.specular_albedo = image_of(pt->specular_albedo, VK_IMAGE_ASPECT_COLOR_BIT);
		if (use_bias)
			frame.bias_current_color_mask = pure_linear_hdr ?
				image_of(pt->pre_transp, VK_IMAGE_ASPECT_COLOR_BIT) : rr_image(&dlss.rr.bias_mask);
		memcpy(frame.jitter, view->jitter, sizeof(frame.jitter));
		frame.motion_scale[0] = (float)render->width;
		frame.motion_scale[1] = (float)render->height;
		frame.reset = view->reset || pt->reset || dlss.rr.fresh || dlss.rr.last_frame + 1 != xgpu_vulkan_frame_number();
		ok = dlss.calls->rr_evaluate(commands, dlss.rr.feature, &frame);
	}
	if (ok)
	{
		if (pure_linear_hdr)
		{
			if (!direct)
			{
				VkImage denoised_handle = denoised_img ? xgpu_vulkan_image_handle(denoised_img) : dlss.rr.denoised.image;
				int32_t whole[4] = { 0, 0, (int32_t)output->width, (int32_t)output->height };
				rr_barrier(commands, dlss_ngx_stage(), VK_ACCESS_MEMORY_WRITE_BIT,
					VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
				blit(commands, denoised_handle, whole, xgpu_vulkan_image_handle(view->destination),
					view->destination_rectangle, VK_FILTER_NEAREST);
			}
			else
			{
				rr_barrier(commands, dlss_ngx_stage(), VK_ACCESS_MEMORY_WRITE_BIT,
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
					VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
					VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
			}
			dlss.rr.pure_linear_active = 1;
			dlss.rr.pure_linear_target = view->destination;
			dlss.rr.pure_linear_frame = xgpu_vulkan_frame_number();
		}
		else if (linear_out)
		{
			rr_barrier(commands, dlss_ngx_stage(), VK_ACCESS_MEMORY_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
			dlss.rr.linear_pending = 1;
			dlss.rr.linear_target = view->destination;
			dlss.rr.linear_source = denoised_img;
			dlss.rr.linear_albedo = pt->diffuse_albedo;
			dlss.rr.linear_frame = xgpu_vulkan_frame_number();
		}
		else
		{
			VkImageView destination = direct ? xgpu_vulkan_image_view(view->destination) : dlss.rr.encoded.view;
			VkImageView denoised_view = denoised_img ? xgpu_vulkan_image_view(denoised_img) : dlss.rr.denoised.view;
			rr_barrier(commands, dlss_ngx_stage(), VK_ACCESS_MEMORY_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
			rr_transfer(commands, sets[1], denoised_view, xgpu_vulkan_image_view(pt->diffuse_albedo),
				destination, VK_NULL_HANDLE, VK_NULL_HANDLE, output->width, output->height, 1);
			if (!direct)
			{
				int32_t whole[4] = { 0, 0, (int32_t)output->width, (int32_t)output->height };
				rr_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
					VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
				blit(commands, dlss.rr.encoded.image, whole, xgpu_vulkan_image_handle(view->destination),
					view->destination_rectangle, VK_FILTER_NEAREST);
			}
		}
		dlss.rr.last_frame = xgpu_vulkan_frame_number();
		if (dlss.rr.fresh)
		{
			char preset_note[32] = "";
			if (dlss.rr.preset)
			{
				if (dlss.rr.preset >= 1 && dlss.rr.preset <= 6)
					snprintf(preset_note, sizeof(preset_note), ", preset %c (%u)",
						(char)('A' + dlss.rr.preset - 1), dlss.rr.preset);
				else
					snprintf(preset_note, sizeof(preset_note), ", preset %u", dlss.rr.preset);
			}
			host_logf(HOST_LOG_INFO, "vulkan: source-lit PT denoised and upscaled by NVIDIA DLSS Ray Reconstruction "
				"(%ux%u to %ux%u, runtime %s%s)%s%s", render->width, render->height, output->width, output->height,
				dlss.rr.version, preset_note,
				pure_linear_hdr ? ", pure linear HDR end-to-end" :
				linear_out ? ", linear HDR directly into the destination" :
				direct ? ", encoded directly into the destination" : "",
				use_bias ? ", reactive bias mask on" : "");
		}
	}
	else if (pure_linear_hdr)
	{
		/* view->color is already pure linear HDR RGBA16F: keep pure_linear_active so fallback
		 * DLSS-SR (create.hdr=1) or fallback_blit preserves the linear HDR pipeline cleanly. */
		dlss.rr.pure_linear_active = 1;
		dlss.rr.pure_linear_target = view->destination;
		dlss.rr.pure_linear_frame = xgpu_vulkan_frame_number();
	}
	else if (rr_size(view->color, dlss.rr.decoded.width, dlss.rr.decoded.height) && pt->diffuse_albedo)
	{
		/* The opaque pass already used the reversible HDR shoulder. Restore
		   Halo's ordinary display transfer before SR sees this frame. */
		rr_barrier(commands, dlss_ngx_stage(), VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		rr_transfer(commands, sets[1], xgpu_vulkan_image_view(view->color), xgpu_vulkan_image_view(pt->diffuse_albedo),
			dlss.rr.decoded.view, VK_NULL_HANDLE, VK_NULL_HANDLE, render->width, render->height, 2);
		rr_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			dlss_ngx_stage(), VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
		*corrected = &dlss.rr.decoded;
	}
	dlss.rr.fresh = resized;
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_pass_owner(NULL);
	if (!ok && !resized)
		rr_disable("NGX or its Vulkan resources could not record the frame");
	return ok;
}

void xgpu_vulkan_dlss_rr_output_size(uint32_t *width, uint32_t *height)
{
	if (width)
		*width = dlss.rr.feature ? dlss.rr.denoised.width : 0u;
	if (height)
		*height = dlss.rr.feature ? dlss.rr.denoised.height : 0u;
}

static int rr_take_linear_internal(struct xgpu_vulkan_image *target, struct xgpu_vulkan_image **out_source,
	struct xgpu_vulkan_image **out_albedo, int from_flush)
{
	if (!dlss.rr.linear_pending || !target || dlss.rr.linear_target != target ||
		!dlss.rr.linear_source || dlss.rr.linear_frame != xgpu_vulkan_frame_number())
		return 0;
	dlss.rr.linear_pending = 0;
	if (from_flush)
	{
		dlss.rr.linear_flushed_early = 1;
		dlss.rr.linear_probe_countdown = 60;
	}
	else
	{
		dlss.rr.linear_flushed_early = 0;
		dlss.rr.linear_probe_countdown = 0;
	}
	if (out_source)
		*out_source = dlss.rr.linear_source;
	if (out_albedo)
		*out_albedo = dlss.rr.linear_albedo;
	dlss.rr.linear_target = dlss.rr.linear_source = dlss.rr.linear_albedo = NULL;
	return 1;
}

int xgpu_vulkan_dlss_rr_take_linear(struct xgpu_vulkan_image *target, struct xgpu_vulkan_image **out_source,
	struct xgpu_vulkan_image **out_albedo)
{
	if (dlss.rr.pure_linear_active && target && dlss.rr.pure_linear_frame == xgpu_vulkan_frame_number() &&
		(dlss.rr.pure_linear_target == target || !dlss.rr.pure_linear_target))
	{
		dlss.rr.pure_linear_active = 0;
		dlss.rr.pure_linear_target = NULL;
		if (out_source)
			*out_source = NULL;
		if (out_albedo)
			*out_albedo = NULL;
		return 2;
	}
	return rr_take_linear_internal(target, out_source, out_albedo, 0);
}

int xgpu_vulkan_dlss_rr_linear_pending(void)
{
	return dlss.rr.linear_pending != 0;
}

void xgpu_vulkan_dlss_rr_flush_linear(struct xgpu_vulkan_image *target)
{
	struct xgpu_vulkan_image *source = NULL, *albedo = NULL;
	const struct xgpu_vulkan_image_description *desc;
	struct xgpu_vulkan_image *read[2], *write[1];
	VkCommandBuffer commands;

	if (!rr_take_linear_internal(target, &source, &albedo, 1) || !source || !albedo || !dlss.rr.transfer)
		return;
	desc = xgpu_vulkan_image_description(target);
	if (!desc || !rr_size(source, desc->width, desc->height))
		return;
	xgpu_vulkan_pass_owner("DLSS RR");
	read[0] = source;
	read[1] = albedo;
	write[0] = target;
	commands = xgpu_vulkan_outside_begin(read, 2, write, 1);
	rr_transfer(commands, dlss.rr.sets[1], xgpu_vulkan_image_view(source), xgpu_vulkan_image_view(albedo),
		xgpu_vulkan_image_view(target), VK_NULL_HANDLE, VK_NULL_HANDLE, desc->width, desc->height, 1);
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_pass_owner(NULL);
}

int xgpu_vulkan_dlss_upscale(int window, const struct xgpu_vulkan_fsr_frame *frame)
{
	double started = host_pass_times > 0 ? host_load_trace_clock(CLOCK_MONOTONIC) : 0.0;
	const struct dlss_output *corrected = NULL;
	int done = 0;

	if (dlss.rr.ready && frame->color && frame->destination)
	{
		const struct xgpu_vulkan_image_description *in = xgpu_vulkan_image_description(frame->color);
		const struct xgpu_vulkan_image_description *out = xgpu_vulkan_image_description(frame->destination);
		dlss.rr.seen_width = dlss.rr.seen_height = 0;
		if (dlss.rr.pending && dlss.rr.guide_frame == xgpu_vulkan_frame_number())
		{
			done = rr_upscale(frame, &corrected);
			if (window >= 0 && window < XGPU_VULKAN_FSR_WINDOWS)
				dlss.contexts[window].reset = 1;
		}
		if (!corrected && dlss.rr.ready && window == 0 &&
			xgpu_vulkan_image_format(frame->color) == VK_FORMAT_R16G16B16A16_SFLOAT &&
			!frame->source[0] && !frame->source[1] && frame->source[2] == (int32_t)in->width &&
			frame->source[3] == (int32_t)in->height && !frame->destination_rectangle[0] &&
			!frame->destination_rectangle[1] && frame->destination_rectangle[2] == (int32_t)out->width &&
			frame->destination_rectangle[3] == (int32_t)out->height &&
			frame->near_plane > 0.0f && frame->far_plane > frame->near_plane &&
			rr_size(frame->depth, in->width, in->height) && rr_size(frame->motion, in->width, in->height))
		{
			if (rr_arm(in->width, in->height, out->width, out->height, rr_output_storage(frame->destination)))
			{
				dlss.rr.seen_width = in->width;
				dlss.rr.seen_height = in->height;
				dlss.rr.seen_frame = xgpu_vulkan_frame_number();
			}
			else
				rr_disable("could not prepare the NGX feature or its Vulkan resources");
		}
	}
	if (!done)
		done = upscale(window, frame, corrected);
	if (!done && frame->color && frame->destination)
		fallback_blit(frame, corrected);
	if (!dlss.rr.ready && dlss.rr.decoded.image)
		rr_release();
	/* (debug.pass_times: its CPU's share too, every 300 frames) */
	if (host_pass_times > 0)
	{
		dlss.recording += host_load_trace_clock(CLOCK_MONOTONIC) - started;
		if (++dlss.recorded == 300)
		{
			host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"dlss\": %.3f ms of the render thread a window's "
				"frame, recording its work", dlss.recording * 1000.0 / dlss.recorded);
			dlss.recording = 0.0;
			dlss.recorded = 0;
		}
	}
	if (dlss.rr.pure_linear_active && frame->destination &&
		dlss.rr.pure_linear_target == frame->destination &&
		dlss.rr.pure_linear_frame == xgpu_vulkan_frame_number())
		return 2;
	return done;
}

/* (the device idle) */
/* ---------- Frame Generation */

int xgpu_vulkan_dlss_fg_available(void)
{
	return dlss.ready && dlss.fg_ready;
}

int xgpu_vulkan_dlss_fg_generate(const struct xgpu_vulkan_framegen_inputs *inputs, struct xgpu_vulkan_image *output)
{
	const struct xgpu_vulkan_image_description *description;
	struct xgpu_vulkan_image *read[4], *written[1];
	struct openh1_dlss_fg_frame frame;
	VkCommandBuffer commands;
	VkMemoryBarrier memory;
	VkImageCopy region;
	uint32_t size[2], render[2], count = 0;
	VkFormat format;
	int ok, direct_output;

	if (!dlss.ready || !dlss.fg_ready || !inputs->color || !inputs->depth || !inputs->motion || !output)
		return 0;
	description = xgpu_vulkan_image_description(inputs->color);
	size[0] = description->width;
	size[1] = description->height;
	format = xgpu_vulkan_image_format(inputs->color);
	if (inputs->rectangle[2] - inputs->rectangle[0] < 8 || inputs->rectangle[3] - inputs->rectangle[1] < 8 ||
		inputs->rectangle[0] < 0 || inputs->rectangle[1] < 0 ||
		inputs->rectangle[2] > (int32_t)xgpu_vulkan_image_description(inputs->motion)->width ||
		inputs->rectangle[3] > (int32_t)xgpu_vulkan_image_description(inputs->motion)->height ||
		xgpu_vulkan_image_description(inputs->depth)->width != xgpu_vulkan_image_description(inputs->motion)->width ||
		xgpu_vulkan_image_description(inputs->depth)->height != xgpu_vulkan_image_description(inputs->motion)->height ||
		xgpu_vulkan_image_description(output)->width != size[0] ||
		xgpu_vulkan_image_description(output)->height != size[1] || xgpu_vulkan_image_format(output) != format)
		return 0;
	render[0] = (uint32_t)(inputs->rectangle[2] - inputs->rectangle[0]);
	render[1] = (uint32_t)(inputs->rectangle[3] - inputs->rectangle[1]);
	garbage_collect(0);
	read[count++] = inputs->color;
	read[count++] = inputs->depth;
	read[count++] = inputs->motion;
	if (inputs->hudless)
		read[count++] = inputs->hudless;
	written[0] = output;
	commands = xgpu_vulkan_outside_begin(read, count, written, 1);
	direct_output = xgpu_vulkan_image_storage(output) != 0;

	if (!dlss.fg_feature || dlss.fg_size[0] != size[0] || dlss.fg_size[1] != size[1] || dlss.fg_format != format ||
		dlss.fg_render[0] != render[0] || dlss.fg_render[1] != render[1] || (!direct_output && !dlss.fg_output.image))
	{
		struct openh1_dlss_fg_create create;

		garbage_add(dlss.fg_feature, &dlss.fg_output, NULL, NULL, NULL);
		dlss.fg_feature = NULL;
		memset(&dlss.fg_output, 0, sizeof(dlss.fg_output));
		memset(&create, 0, sizeof(create));
		memcpy(create.size, size, sizeof(size));
		memcpy(create.render, render, sizeof(render));
		create.format = format;
		if ((!direct_output && !image_make(commands, &dlss.fg_output, size[0], size[1], format)) ||
			!(dlss.fg_feature = dlss.calls->fg_create(commands, &create)))
		{
			if (!dlss.fg_failed_said)
				host_logf(HOST_LOG_WARN, "vulkan: DLSS Frame Generation: its feature cannot be made (%ux%u, format %d)",
					size[0], size[1], (int)format);
			dlss.fg_failed_said = 1;
			garbage_add(NULL, &dlss.fg_output, NULL, NULL, NULL);
			memset(&dlss.fg_output, 0, sizeof(dlss.fg_output));
			xgpu_vulkan_outside_end(commands);
			return 0;
		}
		memcpy(dlss.fg_size, size, sizeof(size));
		memcpy(dlss.fg_render, render, sizeof(render));
		dlss.fg_format = format;
	}
	memset(&frame, 0, sizeof(frame));
	frame.color = image_of(inputs->color, VK_IMAGE_ASPECT_COLOR_BIT);
	if (inputs->hudless)
		frame.hudless = image_of(inputs->hudless, VK_IMAGE_ASPECT_COLOR_BIT);
	frame.depth = image_of(inputs->depth, VK_IMAGE_ASPECT_DEPTH_BIT);
	frame.motion = image_of(inputs->motion, VK_IMAGE_ASPECT_COLOR_BIT);
	if (direct_output)
		frame.output = image_of(output, VK_IMAGE_ASPECT_COLOR_BIT);
	else
	{
		frame.output.image = dlss.fg_output.image;
		frame.output.view = dlss.fg_output.view;
		frame.output.format = format;
		frame.output.width = size[0];
		frame.output.height = size[1];
		frame.output.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	}
	frame.corner[0] = (uint32_t)inputs->rectangle[0];
	frame.corner[1] = (uint32_t)inputs->rectangle[1];
	memcpy(frame.render, render, sizeof(render));
	/* (the motion a fraction of the view: the render's pixels) */
	frame.motion_scale[0] = (float)render[0];
	frame.motion_scale[1] = (float)render[1];
	memcpy(frame.view_to_clip, inputs->view_to_clip, sizeof(frame.view_to_clip));
	memcpy(frame.clip_to_view, inputs->clip_to_view, sizeof(frame.clip_to_view));
	memcpy(frame.clip_to_previous, inputs->clip_to_previous, sizeof(frame.clip_to_previous));
	memcpy(frame.previous_to_clip, inputs->previous_to_clip, sizeof(frame.previous_to_clip));
	frame.near_plane = inputs->near_plane;
	frame.far_plane = inputs->far_plane;
	frame.field_of_view = inputs->field_of_view;
	frame.aspect = inputs->aspect;
	frame.reset = inputs->reset != 0;
	frame.hdr = inputs->hdr != 0;
	frame.jitter_x = inputs->jitter[0];
	frame.jitter_y = inputs->jitter[1];
	/* NGX Optical Flow / DLSS-G internally uses non-compute stages: synchronize all prior
	 * writes to color/hudless/depth/motion and newly created fg_feature/fg_output. */
	rr_barrier(commands,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | dlss_ngx_stage(),
		VK_ACCESS_MEMORY_WRITE_BIT,
		dlss_ngx_stage(),
		VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	ok = dlss.calls->fg_evaluate(commands, dlss.fg_feature, &frame);
	if (ok && direct_output)
	{
		rr_barrier(commands, dlss_ngx_stage(), VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
	}
	else if (ok && !direct_output)
	{
		memset(&memory, 0, sizeof(memory));
		memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		memory.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		memory.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		dlss.vkCmdPipelineBarrier(commands, dlss_ngx_stage(), VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
			&memory, 0, NULL, 0, NULL);
		memset(&region, 0, sizeof(region));
		region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
		region.extent.width = size[0];
		region.extent.height = size[1];
		region.extent.depth = 1;
		dlss.vkCmdCopyImage(commands, dlss.fg_output.image, VK_IMAGE_LAYOUT_GENERAL, xgpu_vulkan_image_handle(output),
			VK_IMAGE_LAYOUT_GENERAL, 1, &region);
	}
	else if (!ok && !dlss.fg_failed_said)
	{
		host_logf(HOST_LOG_WARN, "vulkan: DLSS Frame Generation: a frame cannot be recorded");
		dlss.fg_failed_said = 1;
	}
	xgpu_vulkan_outside_end(commands);
	return ok;
}

void xgpu_vulkan_dlss_destroy(void)
{
	const struct openh1_dlss *calls = dlss.calls;
	int index;

	if (dlss.ready)
	{
		rr_release();
		if (dlss.rr.transfer)
			dlss.vkDestroyPipeline(dlss.device, dlss.rr.transfer, NULL);
		if (dlss.rr.layout)
			dlss.vkDestroyPipelineLayout(dlss.device, dlss.rr.layout, NULL);
		if (dlss.rr.set_layout)
			dlss.vkDestroyDescriptorSetLayout(dlss.device, dlss.rr.set_layout, NULL);
		for (index = 0; index < RR_POOLS; index++)
			if (dlss.rr.pools[index])
				dlss.vkDestroyDescriptorPool(dlss.device, dlss.rr.pools[index], NULL);
		for (index = 0; index < XGPU_VULKAN_FSR_WINDOWS; index++)
			context_release(&dlss.contexts[index]);
		garbage_add(dlss.fg_feature, &dlss.fg_output, NULL, NULL, NULL);
		dlss.fg_feature = NULL;
		garbage_collect(1);
		calls->shutdown(dlss.device);
	}
	memset(&dlss, 0, sizeof(dlss));
	/* (the module stays loaded: a device made again asks it again) */
	dlss.calls = calls;
}
