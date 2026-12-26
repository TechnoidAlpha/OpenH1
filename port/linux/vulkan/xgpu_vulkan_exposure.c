/*
XGPU_VULKAN_EXPOSURE.C

The auto exposure (xgpu_vulkan_exposure.h; the choices and their numbers
are xgpu_hdr.h's, XGPU_HDR_CAMERA_KEY), a test's alone:
HALO_RT_AUTO_EXPOSURE=1 (xgpu_vulkan.c's xgpu_vulkan_hdr_state). Without it
the camera's exposure is 1, as Classic's, and nothing here runs. Each
window's view (split screen's each, told apart by their rectangles) has a
histogram of its
pixels' log2 luminance and a state (its shown exposure's log2, its frame's
light, the exposure, the stops asked for). As the tone map is about to be
drawn over a view, one piece of work outside the passes, after everything
drawn into the view: the meter (lt/lt2_exposure_meter.comp) over every
XGPU_HDR_CAMERA_STEP-th pixel each way (the surfaces': the sky's, where
the material pass drew none, counted apart), then one group
(lt/lt2_exposure_adapt.comp) that finds the frame's light, the exposure it
asks for and the exposure shown, adapted by the seconds since the view's
frame before, and empties the histogram; then the exposure copied into the
tone map's uniforms, which it multiplies the light by (xgpu_hdr.c's
hdr_camera). Nothing is read back: the CPU gives the time and the snaps,
the GPU the rest. The upscalers have run by then (the tone map is after
them), at exposure 1.

Its cost: the pass that drew the view ends before the tone map, which
begins another over the same target (about 0.1 ms at 4K: the view stored
and loaded again; the tone map as a compute kernel after the meter would
save it); the meter reads one pixel in 16, and the material pass's
albedo there. Its
kernels are built with lt2's (tools/vulkan_lt_shaders.py builds every
lt/lt2_*.comp), with a layout of their own. HALO_RT_EXPOSURE_DEBUG=1 logs
each view's light and exposure once a second (the state as the GPU last
wrote it, a host-visible buffer).
*/

#include "xgpu_vulkan_exposure.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"
#include "host_load_trace.h"
#include "../src/xgpu_hdr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* the views told apart (split screen's four); a view's counts: its bins,
then its sky's; per-view descriptor set slots (power of two, >= 4 so target
and resolution transitions never stall in xgpu_vulkan_wait()) */
#define EXPOSURE_VIEWS 4
#define EXPOSURE_SETS 4
#define EXPOSURE_STRIDE (XGPU_HDR_CAMERA_BINS + 1)

#define EXPOSURE_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
	F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateSampler) F(vkCmdBindPipeline) \
	F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdPipelineBarrier) F(vkCmdCopyBuffer) \
	F(vkCmdFillBuffer)

struct exposure_view
{
	/* its rectangle (its key), the seconds of its last frame (0: none yet) */
	int32_t rectangle[4];
	double last;
	/* its sets (cycled across EXPOSURE_SETS slots so target/resolution
	transitions never stall waiting on in-flight frames), the one in use,
	the images they name (the view's, the material pass's albedo's) and the
	last submission each was used in */
	VkDescriptorSet sets[EXPOSURE_SETS];
	int set;
	VkImageView named[EXPOSURE_SETS][2];
	uint64_t used[EXPOSURE_SETS];
	/* the next frame shown at once; the last was metered with the material
	pass's surfaces (debug's log) */
	int snap, surfaces;
};

static struct
{
#define F(name) PFN_##name name;
	EXPOSURE_FUNCTIONS(F)
#undef F
	VkDevice device;
	VkPipelineCache cache;
	int made, failed, debug;
	VkDescriptorSetLayout layout;
	VkPipelineLayout pipeline_layout;
	VkPipeline meter, meter_inputs, adapt;
	/* (lt2's frame, xgpu_vulkan_exposure_surfaces) the pre-pass's inputs
	this frame, till the next tone map takes them */
	struct xgpu_vulkan_image *inputs;
	uint64_t inputs_frame;
	VkSampler sampler;
	VkDescriptorPool pool;
	/* the views' histograms (the device's memory, emptied by the GPU after
	each use; filled with zeros once, as they are first used) and states
	(the host's, mapped: the debug's log reads them) */
	struct xgpu_vulkan_buffer *bins, *state;
	int bins_cleared;
	struct exposure_view views[EXPOSURE_VIEWS];
	double logged;
} exposure;

/* the meter's and the adaptation's push constants (their kernels' Meter
and Adapt) */
struct exposure_meter_push
{
	int32_t rect[4], info[4];
	float range[4];
};

struct exposure_adapt_push
{
	float aim[4], time[4], range[4];
	int32_t info[4];
	float shape[4];
};

static VkPipeline exposure_pipeline(const char *source)
{
	VkComputePipelineCreateInfo info;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkShaderModule module = xgpu_vulkan_lt2_kernel(source);

	if (!module)
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = module;
	info.stage.pName = "main";
	info.layout = exposure.pipeline_layout;
	{
		VkResult res;

		if (exposure.cache)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = exposure.vkCreateComputePipelines(exposure.device, exposure.cache, 1, &info, NULL, &pipeline);
		if (exposure.cache)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
			return VK_NULL_HANDLE;
	}
	return pipeline;
}

static int exposure_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkDescriptorSetLayoutBinding bindings[4];
	VkDescriptorSetLayoutCreateInfo layout_info;
	VkPipelineLayoutCreateInfo pipeline_info;
	VkPushConstantRange push;
	VkSamplerCreateInfo sampler_info;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool_info;
	VkDescriptorSetLayout layouts[EXPOSURE_SETS * EXPOSURE_VIEWS];
	VkDescriptorSet sets[EXPOSURE_SETS * EXPOSURE_VIEWS];
	VkDescriptorSetAllocateInfo allocate;
	int k;

	if (exposure.made || exposure.failed)
		return exposure.made;
	exposure.failed = 1;
	exposure.debug = getenv("HALO_RT_EXPOSURE_DEBUG") && atoi(getenv("HALO_RT_EXPOSURE_DEBUG"));
	xgpu_vulkan_lt2_device(&device);
	if (!device.device || !device.get_device_proc_addr)
		return 0;
	exposure.device = device.device;
	exposure.cache = device.cache;
#define F(name) exposure.name = (PFN_##name)device.get_device_proc_addr(device.device, #name); \
	if (!exposure.name) \
		return 0;
	EXPOSURE_FUNCTIONS(F)
#undef F
	memset(bindings, 0, sizeof(bindings));
	/* (the view, the histograms, the states, the material pass's albedo) */
	for (k = 0; k < 4; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings[k].descriptorType = k == 1 || k == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER :
			VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	}
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout_info.bindingCount = 4;
	layout_info.pBindings = bindings;
	if (exposure.vkCreateDescriptorSetLayout(exposure.device, &layout_info, NULL, &exposure.layout) != VK_SUCCESS)
		return 0;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.size = sizeof(struct exposure_adapt_push) > sizeof(struct exposure_meter_push) ?
		(uint32_t)sizeof(struct exposure_adapt_push) : (uint32_t)sizeof(struct exposure_meter_push);
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_info.setLayoutCount = 1;
	pipeline_info.pSetLayouts = &exposure.layout;
	pipeline_info.pushConstantRangeCount = 1;
	pipeline_info.pPushConstantRanges = &push;
	if (exposure.vkCreatePipelineLayout(exposure.device, &pipeline_info, NULL, &exposure.pipeline_layout) != VK_SUCCESS)
		return 0;
	exposure.meter = exposure_pipeline("lt2_exposure_meter.comp");
	exposure.meter_inputs = exposure_pipeline("lt2_exposure_meter_inputs.comp");
	exposure.adapt = exposure_pipeline("lt2_exposure_adapt.comp");
	if (!exposure.meter || !exposure.meter_inputs || !exposure.adapt)
		return 0;
	/* (texelFetch's: the sampler's filtering unused) */
	memset(&sampler_info, 0, sizeof(sampler_info));
	sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_NEAREST;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
		VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (exposure.vkCreateSampler(exposure.device, &sampler_info, NULL, &exposure.sampler) != VK_SUCCESS)
		return 0;
	sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[0].descriptorCount = 2 * EXPOSURE_SETS * EXPOSURE_VIEWS;
	sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	sizes[1].descriptorCount = 2 * EXPOSURE_SETS * EXPOSURE_VIEWS;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = EXPOSURE_SETS * EXPOSURE_VIEWS;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = sizes;
	if (exposure.vkCreateDescriptorPool(exposure.device, &pool_info, NULL, &exposure.pool) != VK_SUCCESS)
		return 0;
	for (k = 0; k < EXPOSURE_SETS * EXPOSURE_VIEWS; k++)
		layouts[k] = exposure.layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = exposure.pool;
	allocate.descriptorSetCount = EXPOSURE_SETS * EXPOSURE_VIEWS;
	allocate.pSetLayouts = layouts;
	if (exposure.vkAllocateDescriptorSets(exposure.device, &allocate, sets) != VK_SUCCESS)
		return 0;
	for (k = 0; k < EXPOSURE_VIEWS; k++)
	{
		int s;

		for (s = 0; s < EXPOSURE_SETS; s++)
			exposure.views[k].sets[s] = sets[EXPOSURE_SETS * k + s];
	}
	exposure.bins = xgpu_vulkan_buffer_create_device(EXPOSURE_VIEWS * EXPOSURE_STRIDE * sizeof(uint32_t));
	exposure.state = xgpu_vulkan_buffer_create(EXPOSURE_VIEWS * 12 * sizeof(float));
	if (!exposure.bins || !exposure.state)
		return 0;
	/* (each view's exposure 1 until its first frame's is found: a copy of
	the state's before then is 1, never 0) */
	{
		float first[EXPOSURE_VIEWS * 12];

		memset(first, 0, sizeof(first));
		for (k = 0; k < EXPOSURE_VIEWS; k++)
			first[12 * k + 2] = XGPU_HDR_CAMERA_EXPOSURE;
		xgpu_vulkan_buffer_write(exposure.state, 0, first, sizeof(first), 1);
	}
	exposure.failed = 0;
	exposure.made = 1;
	return 1;
}

/* an image that can tell the view's surfaces from its sky: of the view's
size, one sample, that can be sampled */
static int exposure_surfaces_usable(struct xgpu_vulkan_image *image,
	const struct xgpu_vulkan_image_description *view)
{
	const struct xgpu_vulkan_image_description *of = xgpu_vulkan_image_description(image);

	return of->samples <= 1 && (of->usage & XGPU_VULKAN_USAGE_SAMPLED) && of->width == view->width &&
		of->height == view->height && xgpu_vulkan_image_view(image);
}

static double exposure_seconds(void)
{
	/* (lt2's own clock where it steps a frame at a time: HALO_LT2_FRAME_SECONDS) */
	if (xgpu_vulkan_lt2_clock_stepped())
		return xgpu_vulkan_lt2_clock();
	return host_load_trace_clock(CLOCK_MONOTONIC);
}

/* the view of this rectangle: its own, or the one least recently metered
taken for it (its next frame a snap) */
static int exposure_view_of(const int32_t rectangle[4])
{
	int k, oldest = 0;

	for (k = 0; k < EXPOSURE_VIEWS; k++)
	{
		if (exposure.views[k].last > 0.0 && !memcmp(exposure.views[k].rectangle, rectangle,
			sizeof(exposure.views[k].rectangle)))
			return k;
		if (exposure.views[k].last < exposure.views[oldest].last)
			oldest = k;
	}
	memcpy(exposure.views[oldest].rectangle, rectangle, sizeof(exposure.views[oldest].rectangle));
	exposure.views[oldest].last = 0.0;
	return oldest;
}

/* the view's set naming the image: written where it names another, in the
set the GPU no longer reads (waited for where a submission made may still
read it); VK_NULL_HANDLE where the submission being recorded reads it (the
view's image changed twice in it), which is never submitted early here:
the tone map's uniforms are in this submission's part of the ring */
static VkDescriptorSet exposure_set(struct exposure_view *view, VkImageView image, VkImageView surfaces)
{
	VkDescriptorImageInfo pictures[2];
	VkDescriptorBufferInfo buffers[2];
	VkWriteDescriptorSet writes[4];
	int other = (view->set + 1) & (EXPOSURE_SETS - 1), k;

	if (view->named[view->set][0] == image && view->named[view->set][1] == surfaces)
		return view->sets[view->set];
	if (view->used[other] >= xgpu_vulkan_serial())
		return VK_NULL_HANDLE;
	if (view->used[other] && view->used[other] > xgpu_vulkan_completed())
		xgpu_vulkan_wait(view->used[other]);
	/* (no albedo: the view's image in its place, never read) */
	memset(pictures, 0, sizeof(pictures));
	for (k = 0; k < 2; k++)
	{
		pictures[k].sampler = exposure.sampler;
		pictures[k].imageView = k && surfaces ? surfaces : image;
		pictures[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	memset(buffers, 0, sizeof(buffers));
	buffers[0].buffer = xgpu_vulkan_buffer_handle(exposure.bins);
	buffers[0].range = VK_WHOLE_SIZE;
	buffers[1].buffer = xgpu_vulkan_buffer_handle(exposure.state);
	buffers[1].range = VK_WHOLE_SIZE;
	memset(writes, 0, sizeof(writes));
	for (k = 0; k < 4; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = view->sets[other];
		writes[k].dstBinding = (uint32_t)k;
		writes[k].descriptorCount = 1;
		if (k == 1 || k == 2)
		{
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[k].pBufferInfo = &buffers[k - 1];
		}
		else
		{
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[k].pImageInfo = &pictures[k ? 1 : 0];
		}
	}
	exposure.vkUpdateDescriptorSets(exposure.device, 4, writes, 0, NULL);
	view->named[other][0] = image;
	view->named[other][1] = surfaces;
	view->set = other;
	return view->sets[other];
}

static void exposure_barrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkAccessFlags written,
	VkPipelineStageFlags to, VkAccessFlags read)
{
	VkMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = written;
	barrier.dstAccessMask = read;
	exposure.vkCmdPipelineBarrier(commands, from, to, 0, 1, &barrier, 0, NULL, 0, NULL);
}

/* (HALO_RT_EXPOSURE_DEBUG) each view's state, once a second */
static void exposure_log(double now)
{
	const float *state;
	int k;

	/* (the first a second after the first frame: the state as the GPU has
	written it, not as it was made) */
	if (exposure.logged <= 0.0)
		exposure.logged = now;
	if (now - exposure.logged < 1.0)
		return;
	exposure.logged = now;
	state = xgpu_vulkan_buffer_contents(exposure.state);
	if (!state)
		return;
	for (k = 0; k < EXPOSURE_VIEWS; k++)
	{
		const float *view = state + 12 * k;

		if (exposure.views[k].last <= 0.0 || now - exposure.views[k].last > 1.0)
			continue;
		host_logf(HOST_LOG_INFO, "vulkan: auto exposure: view %d (%dx%d): metered log2 %.2f (the key %.3f), "
			"exposure %.3f (%+.2f stops, asked for %+.2f); surfaces %.0f%% of the pixels%s, black %.0f%% of them; "
			"the centre's value %.4f %.4f %.4f (a surface's: %s)",
			k, exposure.views[k].rectangle[2] - exposure.views[k].rectangle[0],
			exposure.views[k].rectangle[3] - exposure.views[k].rectangle[1], view[1], (double)XGPU_HDR_CAMERA_KEY,
			view[2], view[0], view[3], 100.0 * view[4],
			exposure.views[k].surfaces == 3 ? " (told by the pre-pass)" : exposure.views[k].surfaces == 1 ?
			" (told by the material pass)" : exposure.views[k].surfaces == 2 ? " (told by the depth)" :
			" (every pixel)", 100.0 * view[5], view[8], view[9],
			view[10], view[11] >= 0.5f ? "yes" : "no");
	}
}

int xgpu_vulkan_exposure_meter(struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *depth,
	const int32_t rectangle[4], VkBuffer uniforms, VkDeviceSize offset)
{
	/* (the pre-pass's inputs taken by this tone map, whatever it does: the
	next view's are its own frame's, never an image let go of since) */
	struct xgpu_vulkan_image *materials[3], *surfaces = NULL,
		*inputs = exposure.inputs_frame == xgpu_vulkan_frame_number() ? exposure.inputs : NULL;
	int told = 0;
	const struct xgpu_vulkan_image_description *description;
	struct exposure_meter_push meter;
	struct exposure_adapt_push adapt;
	struct exposure_view *view;
	struct xgpu_vulkan_image *read[2];
	VkCommandBuffer commands;
	VkDescriptorSet set;
	VkBufferCopy copy;
	VkBuffer state;
	double now, delta;
	int index, metered, step = XGPU_HDR_CAMERA_STEP;
	uint32_t width, height;

	exposure.inputs = NULL;
	if (!image || !uniforms || !exposure_make())
		return 0;
	description = xgpu_vulkan_image_description(image);
	index = exposure_view_of(rectangle);
	view = &exposure.views[index];
	now = exposure_seconds();
	delta = view->last > 0.0 ? now - view->last : 0.0;
	/* (a multisampled view, which the ray-traced lighting never has, or
	one that cannot be sampled: not metered, its exposure as it was) */
	metered = description->samples <= 1 && (description->usage & XGPU_VULKAN_USAGE_SAMPLED) &&
		rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1];
	if (!metered && view->last <= 0.0)
		return 0;
	/* (what tells the surfaces from the sky: the material pass's diffuse
	albedo, this frame's, else the view's depth (lt2's frames have no
	material pass of the stream's), each of the view's size, one sample,
	that can be sampled; else every pixel metered) */
	if (inputs && exposure_surfaces_usable(inputs, description))
	{
		surfaces = inputs;
		told = 3;
	}
	else if (xgpu_vulkan_stream_material_targets(materials) && exposure_surfaces_usable(materials[0], description))
	{
		surfaces = materials[0];
		told = 1;
	}
	else if (depth && exposure_surfaces_usable(depth, description))
	{
		surfaces = depth;
		told = 2;
	}
	set = metered ? exposure_set(view, xgpu_vulkan_image_view(image), surfaces ? xgpu_vulkan_image_view(surfaces) :
		VK_NULL_HANDLE) : VK_NULL_HANDLE;
	metered = metered && set;
	if (!metered && view->last <= 0.0)
		return 0;
	read[0] = image;
	read[1] = surfaces;
	xgpu_vulkan_outside_kernel("auto exposure");
	commands = xgpu_vulkan_outside_begin(read, surfaces ? 2 : 1, NULL, 0);
	xgpu_vulkan_outside_kernel(NULL);
	if (metered)
	{
		if (!exposure.bins_cleared)
		{
			exposure.vkCmdFillBuffer(commands, xgpu_vulkan_buffer_handle(exposure.bins), 0, VK_WHOLE_SIZE, 0);
			exposure_barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
			exposure.bins_cleared = 1;
		}
		exposure.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, exposure.pipeline_layout, 0, 1, &set,
			0, NULL);
		memset(&meter, 0, sizeof(meter));
		memcpy(meter.rect, rectangle, sizeof(meter.rect));
		meter.info[0] = step;
		meter.info[1] = index * EXPOSURE_STRIDE;
		meter.info[2] = XGPU_HDR_CAMERA_BINS;
		meter.info[3] = told;
		view->surfaces = told;
		meter.range[0] = XGPU_HDR_CAMERA_LOG_LEAST;
		meter.range[1] = XGPU_HDR_CAMERA_LOG_MOST;
		meter.range[2] = (float)index;
		width = ((uint32_t)(rectangle[2] - rectangle[0]) + (uint32_t)step - 1) / (uint32_t)step;
		height = ((uint32_t)(rectangle[3] - rectangle[1]) + (uint32_t)step - 1) / (uint32_t)step;
		exposure.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, told == 3 ? exposure.meter_inputs :
			exposure.meter);
		exposure.vkCmdPushConstants(commands, exposure.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(meter),
			&meter);
		exposure.vkCmdDispatch(commands, (width + 15) / 16, (height + 15) / 16, 1);
		exposure_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		memset(&adapt, 0, sizeof(adapt));
		adapt.aim[0] = XGPU_HDR_CAMERA_KEY;
		/* (HALO_RT_EXPOSURE_STRENGTH: a tuning override of the strength, for A/Bs) */
		adapt.aim[1] = getenv("HALO_RT_EXPOSURE_STRENGTH") && atof(getenv("HALO_RT_EXPOSURE_STRENGTH")) > 0.0 ?
			(float)atof(getenv("HALO_RT_EXPOSURE_STRENGTH")) : XGPU_HDR_CAMERA_STRENGTH;
		adapt.aim[2] = -XGPU_HDR_CAMERA_DARKER;
		adapt.aim[3] = XGPU_HDR_CAMERA_BRIGHTER;
		/* (the view's first frame, one after a pause or a cut: at once) */
		adapt.time[0] = (float)delta;
		adapt.time[1] = view->last <= 0.0 || delta > XGPU_HDR_CAMERA_SNAP_SECONDS || view->snap ? 1.0f : 0.0f;
		adapt.time[2] = XGPU_HDR_CAMERA_ADAPT_DARKER_SECONDS;
		adapt.time[3] = XGPU_HDR_CAMERA_ADAPT_BRIGHTER_SECONDS;
		adapt.range[0] = XGPU_HDR_CAMERA_LOG_LEAST;
		adapt.range[1] = XGPU_HDR_CAMERA_LOG_MOST;
		adapt.range[2] = XGPU_HDR_CAMERA_PERCENTILE_LOW;
		adapt.range[3] = XGPU_HDR_CAMERA_PERCENTILE_HIGH;
		adapt.info[0] = index;
		adapt.info[1] = index * EXPOSURE_STRIDE;
		adapt.info[2] = XGPU_HDR_CAMERA_BINS;
		adapt.shape[0] = XGPU_HDR_CAMERA_DEAD_ZONE;
		adapt.shape[1] = XGPU_HDR_CAMERA_SURFACES_LEAST;
		exposure.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, exposure.adapt);
		exposure.vkCmdPushConstants(commands, exposure.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(adapt),
			&adapt);
		exposure.vkCmdDispatch(commands, 1, 1, 1);
		exposure_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		view->used[view->set] = xgpu_vulkan_serial();
		view->last = now;
		view->snap = 0;
	}
	/* (the exposure into the tone map's uniforms; outside_end's barrier puts
	it before the draw's read) */
	state = xgpu_vulkan_buffer_handle(exposure.state);
	memset(&copy, 0, sizeof(copy));
	copy.srcOffset = (VkDeviceSize)index * 12 * sizeof(float) + 2 * sizeof(float);
	copy.dstOffset = offset;
	copy.size = sizeof(float);
	exposure.vkCmdCopyBuffer(commands, state, uniforms, 1, &copy);
	xgpu_vulkan_outside_end(commands);
	if (exposure.debug)
		exposure_log(now);
	return 1;
}

void xgpu_vulkan_exposure_surfaces(struct xgpu_vulkan_image *inputs)
{
	exposure.inputs = inputs;
	exposure.inputs_frame = xgpu_vulkan_frame_number();
}

void xgpu_vulkan_exposure_cut(void)
{
	int k;

	for (k = 0; k < EXPOSURE_VIEWS; k++)
		exposure.views[k].snap = 1;
}

void xgpu_vulkan_exposure_prepare(void)
{
	(void)exposure_make();
}
