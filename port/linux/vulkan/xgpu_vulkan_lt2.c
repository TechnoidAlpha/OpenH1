/*
XGPU_VULKAN_LT2.C

The new ray-traced lighting pipeline's frame and its kernels' dispatch
(xgpu_vulkan_lt2.h, docs/lt2.md): the frame lane's. Its kernels are compute
kernels with a pipeline layout of their own (lt/lt2_common.glsl), not draws of
the game's draw path: every image and buffer by its slot, written as storage,
the counts of a sparse pass's launch the GPU's own (an indirect dispatch).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_exposure.h"
#include "xgpu_vulkan_lt.h"
#include "host.h"
#include "host_render_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

_Static_assert(sizeof(struct xgpu_world_ao_pass) == 15 * 16, "the world AO pass as lt2_common.glsl's rows");
_Static_assert(sizeof(struct xgpu_vulkan_lt2_common) == (15 + 6 + LT2_LANES) * 16, "the uniforms as lt2_common.glsl's");

#define LT2_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
	F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateSampler) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdDispatchIndirect) \
	F(vkCmdFillBuffer) F(vkCmdCopyBuffer) F(vkCmdPipelineBarrier) F(vkFreeDescriptorSets) F(vkDestroyPipeline)

/* the descriptor pools in turn: one a frame in flight and more, each reset
once the GPU is done with the submission that last used it */
#define LT2_POOLS 8
#define LT2_POOL_SETS 256
#define LT2_KERNELS_MOST 64
/* the sets kept by their slots (a frame's dispatches find the frame
before's): each made once, freed once the GPU is done with it */
#define LT2_CACHE 128

static struct
{
	int on, view;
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
		/* (the module its pipeline was last made from, and the stamp its
		change to another was given: xgpu_vulkan_lt2_kernels_stamp) */
		VkShaderModule drawn;
		unsigned stamp;
	} kernels[LT2_KERNELS_MOST];
	/* the stamps given so far (xgpu_vulkan_lt2_kernels_stamp) */
	unsigned stamps;
	/* a reload's (xgpu_vulkan_lt_shaders_reloads): the reloads seen, and
	the pipelines it let go of, each destroyed once the GPU is done with
	the submission it was last recorded in */
	unsigned reloads_seen;
	struct
	{
		VkPipeline pipeline;
		uint64_t serial;
	} dropped[LT2_KERNELS_MOST * 2];
	int dropped_count;
	/* the kernels whose words a reload changed, their pipelines made apart
	(lt2_kernels_making) while the ones before draw; taken at a frame's
	start once all are made, never a frame waiting for a compiler */
	struct
	{
		int index;
		VkShaderModule module;
		VkPipeline pipeline;
	} making[LT2_KERNELS_MOST];
	int making_count, making_running, making_done;
	pthread_t making_thread;
	struct timespec making_start;
	/* the stand-ins of an empty slot, and the buffer's */
	struct xgpu_vulkan_image *blank_float, *blank_uint;
	struct xgpu_vulkan_buffer *blank_buffer;
	struct xgpu_vulkan_image *final;
	/* the eye's exposure and its meter, kept from frame to frame
	(lt/lt2_final.comp's LT2_BUFFER_EXPOSURE); the frames drawn, its parity */
	struct xgpu_vulkan_buffer *exposure;
	unsigned exposure_frames;
	int said_none, said_drawn, said_full;
	/* the kept sets (lt2_set): each its key, its last submission, and the
	scene's and the effects' structures' addresses it was written with */
	VkDescriptorPool cache_pool;
	struct
	{
		uint64_t key, used;
		VkDescriptorSet set;
		VkDeviceAddress addresses[2];
	} kept[LT2_CACHE];
	/* (kept sets found naming a structure let go of: #1765) */
	unsigned stale_sets;
	/* the frame's dispatches in one piece of outside work (lt2_section): its
	commands, the images it named, its submission */
	VkCommandBuffer section;
	int open;
	struct xgpu_vulkan_image *named[LT2_IMAGES];
	int named_count;
	uint64_t section_serial;
	/* the lighting scale's: the lanes' inputs, guides and materials at the
	lighting's resolution */
	struct xgpu_vulkan_image *low[5];
	/* lane V made and bound the fog grid this frame */
	int volume;
	/* lt2's light as its readers read it this frame (lt/lt2_light_read.glsl:
	xgpu_vulkan_lt2_light_read), valid where light_read_valid */
	struct xgpu_vulkan_lt2_light_read light_read;
	int light_read_valid;
	/* the slots a dispatch wrote whose image is no storage image, said
	once each */
	uint32_t said_unwritable[(LT2_IMAGES + 31) / 32];
	/* a piece of dispatches found left open into a pass, said once
	(lt2_section_close) */
	int said_unended;
	/* the kernel the piece's last dispatch ran (said with it) */
	const char *section_kernel;
	/* HALO_LT2_VIEW=cycle: every view in one run, each held cycle_hold frames
	(so DLSS's history settles), in views[]' order from none; 0 off */
	unsigned cycle_hold;
	unsigned long cycle_frames;
	/* the loading screen's hold for the bake (xgpu_vulkan_lt2_bake.c): this
	window's frame was one of it, its lanes left out and no light drawn
	(xgpu_vulkan_lt2_held); lt2's frames drawn whole (every lane, the light)
	in a row since its last such frame, which the hold waits for before it
	lets go (xgpu_vulkan_lt2_whole_frames: LT2_WHOLE_NONE_HELD while none
	has been held); and its frames drawn whole in all */
	int held;
	uint32_t whole_frames;
	uint64_t drawn_frames;
} lt2 = { .whole_frames = LT2_WHOLE_NONE_HELD };

static void lt2_cache_forget(void);
static void lt2_section_close(void);

/* the frame lane's per-frame state (frame->internal) */
struct lt2_internal
{
	struct xgpu_vulkan_image *images[LT2_IMAGES];
	struct xgpu_vulkan_buffer *buffers[LT2_BUFFERS];
	struct xgpu_vulkan_range uniforms;
	int uniforms_ok;
};

int xgpu_vulkan_lt2_settings_fresh(unsigned *seen)
{
	unsigned now = xgpu_vulkan_lt_settings_generation();

	if (*seen == now)
		return 0;
	*seen = now;
	return 1;
}

int xgpu_vulkan_lt2_on(void)
{
	static unsigned seen;

	int on = xgpu_vulkan_lt_mode() != 0;

	/* (the ray-traced lighting is lt2: on while the game sends its light
	lists, xgpu_vulkan_lt_mode; the view read again each time the settings
	change, and said with the lighting's turning on) */
	if (xgpu_vulkan_lt2_settings_fresh(&seen) || on != lt2.on)
	{
		const char *view = getenv("HALO_LT2_VIEW");
		static const char *const views[] = { "none", "vis", "still", "direct", "movers", "reflect", "lights", "volume",
			"upsample", "pose" };
		int k;

		lt2.on = on;
		lt2.view = 0;
		lt2.cycle_hold = 0;
		for (k = 0; view && k < (int)(sizeof(views) / sizeof(views[0])); k++)
			if (!strcmp(view, views[k]))
				lt2.view = k;
		/* (cycle[:<frames held>]: the checkpoints' pictures of every view from one run) */
		if (view && !strncmp(view, "cycle", 5))
			lt2.cycle_hold = view[5] == ':' && atoi(view + 6) > 0 ? (unsigned)atoi(view + 6) : 32u;
		if (lt2.on)
			host_logf(HOST_LOG_INFO, "vulkan: the ray-traced lighting (lt2)%s%s%s", lt2.view ? ", view " : "",
				lt2.view ? views[lt2.view] : "", lt2.cycle_hold ? ", every view in turn" : "");
	}
	return lt2.on;
}

int xgpu_vulkan_lt2_view(void)
{
	(void)xgpu_vulkan_lt2_on();
	if (lt2.cycle_hold)
		return (int)((lt2.cycle_frames / lt2.cycle_hold) % (LT2_VIEW_VOLUME + 1));
	return lt2.view;
}

/* ---------- the layout, made once */

static int lt2_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkDescriptorSetLayoutBinding bindings[9];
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
	for (k = 0; k < 9; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	/* (the uniforms at a dynamic offset: a set kept for its slots serves
	every frame's uniforms) */
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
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
	bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout_info.bindingCount = 9;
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

		sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		sizes[0].descriptorCount = LT2_POOL_SETS;
		sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		sizes[1].descriptorCount = LT2_POOL_SETS * 2;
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
	/* (the kept sets' pool: each set freed alone) */
	{
		VkDescriptorPoolSize sizes[6];
		VkDescriptorPoolCreateInfo pool_info;

		sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		sizes[0].descriptorCount = LT2_CACHE;
		sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		sizes[1].descriptorCount = LT2_CACHE * 2;
		sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		sizes[2].descriptorCount = LT2_CACHE * LT2_IMAGES * 2;
		sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		sizes[3].descriptorCount = LT2_CACHE * LT2_IMAGES * 2;
		sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		sizes[4].descriptorCount = LT2_CACHE * LT2_BUFFERS;
		sizes[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
		sizes[5].descriptorCount = LT2_CACHE;
		memset(&pool_info, 0, sizeof(pool_info));
		pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
		pool_info.maxSets = LT2_CACHE;
		pool_info.poolSizeCount = 6;
		pool_info.pPoolSizes = sizes;
		if (lt2.vkCreateDescriptorPool(lt2.device, &pool_info, NULL, &lt2.cache_pool) != VK_SUCCESS)
			return 0;
	}
	/* (the stand-ins: 1x1, zeros, sampled and storage) */
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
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

/* kernel k's pipeline made from module: a stamp given where it was made
from another before (a reload's words drawn from now) */
static void lt2_kernel_drawn(int k, VkShaderModule module)
{
	if (lt2.kernels[k].drawn && lt2.kernels[k].drawn != module)
		lt2.kernels[k].stamp = ++lt2.stamps;
	lt2.kernels[k].drawn = module;
}

unsigned xgpu_vulkan_lt2_kernels_stamp(const char *const *sources, int count)
{
	unsigned most = 0;
	int k, s;

	for (s = 0; s < count; s++)
		for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
			if (!strcmp(lt2.kernels[k].source, sources[s]) && lt2.kernels[k].stamp > most)
				most = lt2.kernels[k].stamp;
	return most;
}

/* a map's preparation's kernels being made on threads of their own
(xgpu_vulkan_lt2_kernel_prepare, below) */
#define LT2_PREPARE_THREADS_MOST 8
static struct
{
	int batching;
	int kernels[LT2_KERNELS_MOST];
	int count;
	int next, done, stop;
	/* (threads started and not yet joined; 1 while they make the batch) */
	int running;
	pthread_t threads[LT2_PREPARE_THREADS_MOST];
	int started;
	struct timespec began;
	int said_classic;
} lt2_prepare_batch;
/* (by kernel: in the batch the threads are making) */
static unsigned char lt2_prepare_queued[LT2_KERNELS_MOST];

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
	/* (one the preparation's threads are making: none until they are done,
	never made again here meanwhile: lt2_prepare_batch) */
	if (lt2_prepare_queued[k] && __atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return -1;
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
			/* (a reload's file whose pipeline cannot be made: the build's
			own kernel kept) */
			VkShaderModule built_in = xgpu_vulkan_lt2_kernel_built_in(kernel);

			lt2.kernels[k].pipeline = VK_NULL_HANDLE;
			info.stage.module = built_in;
			if (built_in && built_in != lt2.kernels[k].module &&
				lt2.vkCreateComputePipelines(lt2.device, lt2.cache, 1, &info, NULL, &lt2.kernels[k].pipeline) == VK_SUCCESS)
			{
				host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: the reload's pipeline not made: built in", kernel);
				lt2.kernels[k].module = built_in;
				lt2_kernel_drawn(k, built_in);
				return k;
			}
			host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: its pipeline not made", kernel);
			lt2.kernels[k].pipeline = VK_NULL_HANDLE;
			return -1;
		}
		lt2_kernel_drawn(k, lt2.kernels[k].module);
	}
	return lt2.kernels[k].pipeline ? k : -1;
}

/* the thread of a reload's pipelines (lt2.making): each made from its new
module; a pipeline cache is safe to share across threads (the render thread's
are made in it meanwhile) */
static void *lt2_kernels_making(void *unused)
{
	int k;

	(void)unused;
	for (k = 0; k < lt2.making_count; k++)
	{
		VkComputePipelineCreateInfo info;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2.making[k].module;
		info.stage.pName = "main";
		info.layout = lt2.pipeline_layout;
		if (lt2.vkCreateComputePipelines(lt2.device, lt2.cache, 1, &info, NULL, &lt2.making[k].pipeline) != VK_SUCCESS)
			lt2.making[k].pipeline = VK_NULL_HANDLE;
	}
	__atomic_store_n(&lt2.making_done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* a reload's pipelines made (lt2.making) taken in the ones before's place,
those let go of; one line says how many and how long they took apart */
static void lt2_kernels_taken(void)
{
	struct timespec now;
	int k, made = 0;

	lt2.making_running = 0;
	for (k = 0; k < lt2.making_count; k++)
	{
		int index = lt2.making[k].index;

		if (!lt2.making[k].pipeline)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: the reload's pipeline not made: the one before kept",
				lt2.kernels[index].source);
			continue;
		}
		if (lt2.kernels[index].pipeline && lt2.dropped_count < (int)(sizeof(lt2.dropped) / sizeof(lt2.dropped[0])))
		{
			lt2.dropped[lt2.dropped_count].pipeline = lt2.kernels[index].pipeline;
			lt2.dropped[lt2.dropped_count].serial = xgpu_vulkan_serial();
			lt2.dropped_count++;
		}
		lt2.kernels[index].pipeline = lt2.making[k].pipeline;
		lt2.kernels[index].module = lt2.making[k].module;
		lt2_kernel_drawn(index, lt2.making[k].module);
		made++;
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: the reload's kernels drawn from this frame: %d of %d changed made "
		"(%.0f ms apart, the ones before drawn meanwhile)", made, lt2.making_count,
		(double)(now.tv_sec - lt2.making_start.tv_sec) * 1000.0 +
		(double)(now.tv_nsec - lt2.making_start.tv_nsec) / 1.0e6);
	lt2.making_count = 0;
}

/* a reload's (xgpu_vulkan_lt_shaders_reloads, debug.agent_link's "reload"):
the kernels whose words changed made again from the reload's files apart, on
a thread (lt2_kernels_making), the ones before drawn until all are made; one
not yet made at all is made from the files at its first dispatch; and the
pipelines let go of destroyed once the GPU is done with them */
static void lt2_kernels_reload(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	int k, kept = 0;

	for (k = 0; k < lt2.dropped_count; k++)
	{
		if (lt2.dropped[k].serial <= completed && lt2.vkDestroyPipeline)
			lt2.vkDestroyPipeline(lt2.device, lt2.dropped[k].pipeline, NULL);
		else
			lt2.dropped[kept++] = lt2.dropped[k];
	}
	lt2.dropped_count = kept;
	if (lt2.making_running)
	{
		if (!__atomic_load_n(&lt2.making_done, __ATOMIC_ACQUIRE))
			return;
		pthread_join(lt2.making_thread, NULL);
		lt2_kernels_taken();
	}
	/* (a reload while one is being made: taken once that one is) */
	if (lt2.reloads_seen == reloads)
		return;
	/* (and while a map's preparation's kernels are made on their threads
	(lt2_prepare_batch): taken once they are, so a thread never makes a
	pipeline from a module this reload let go of, nor one left with no module
	named (its stamp then given from none, the reload's kernel never made) */
	if (__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return;
	lt2.reloads_seen = reloads;
	lt2.making_count = 0;
	for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
	{
		VkShaderModule module;

		if (!lt2.kernels[k].pipeline)
		{
			/* (none made yet: made from the reload's at its first dispatch) */
			lt2.kernels[k].module = VK_NULL_HANDLE;
			continue;
		}
		/* (one whose words are the same kept: a module is the same for the
		same words, xgpu_vulkan_shader) */
		module = xgpu_vulkan_lt2_kernel(lt2.kernels[k].source);
		if (!module || module == lt2.kernels[k].module)
			continue;
		lt2.making[lt2.making_count].index = k;
		lt2.making[lt2.making_count].module = module;
		lt2.making[lt2.making_count].pipeline = VK_NULL_HANDLE;
		lt2.making_count++;
	}
	if (!lt2.making_count)
		return;
	clock_gettime(CLOCK_MONOTONIC, &lt2.making_start);
	lt2.making_done = 0;
	if (pthread_create(&lt2.making_thread, NULL, lt2_kernels_making, NULL) == 0)
	{
		lt2.making_running = 1;
		return;
	}
	/* (no thread: made here, this frame) */
	(void)lt2_kernels_making(NULL);
	lt2_kernels_taken();
}

/* A map's preparation's kernels (xgpu_vulkan_lt2_prepare), made on threads
of their own, which no load waits for. Each kernel's pipeline was made where
it was asked for, one after another on the stream's thread, with nothing
drawn meanwhile: lt2's kernels are large (ray queries, the bake's and the
reflections' walks), and where the driver compiles them slowly and the caches
hold none of them (a first start, or the first after an update changed them:
RADV on a Steam Deck), the menu waited on them in turn, the loading screen
stopped. Now the kernels' modules are made on the stream's thread (lt_named
is not shared) and their pipelines on one fewer threads than the processors
(LT2_PREPARE_THREADS_MOST at most), and the map plays meanwhile: lt2 draws
nothing until all are made (xgpu_vulkan_lt2_draw returns 0: the game's own
lighting, as with lt2 off), then draws as before. A pipeline cache is shared
across threads (Vulkan synchronizes one not made externally synchronized); a
kernel whose pipeline a thread could not make is made again in turn as before
(its built-in one, or its warning). A preparation while the threads still
make the one before's waits for them first, drawing the loading screen
(xgpu_vulkan_preparation_serve); the backend's shutdown stops them between
kernels (xgpu_vulkan_lt2_kernels_stop) before the cache is saved. */
static void *lt2_prepare_worker(void *unused)
{
	(void)unused;
	for (;;)
	{
		int index;
		VkComputePipelineCreateInfo info;
		VkPipeline pipeline = VK_NULL_HANDLE;
		int k;

		if (__atomic_load_n(&lt2_prepare_batch.stop, __ATOMIC_ACQUIRE))
			break;
		index = __atomic_fetch_add(&lt2_prepare_batch.next, 1, __ATOMIC_ACQ_REL);
		if (index >= lt2_prepare_batch.count)
			break;
		k = lt2_prepare_batch.kernels[index];
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2.kernels[k].module;
		info.stage.pName = "main";
		info.layout = lt2.pipeline_layout;
		if (lt2.vkCreateComputePipelines(lt2.device, lt2.cache, 1, &info, NULL, &pipeline) != VK_SUCCESS)
			pipeline = VK_NULL_HANDLE;
		/* (each kernel a thread's alone; read once all are done) */
		lt2.kernels[k].pipeline = pipeline;
		__atomic_add_fetch(&lt2_prepare_batch.done, 1, __ATOMIC_ACQ_REL);
	}
	return NULL;
}

/* the batch's threads started, its kernels left to them */
static void lt2_prepare_batch_start(void)
{
	long processors = sysconf(_SC_NPROCESSORS_ONLN);
	int wanted = processors > 1 ? (int)processors - 1 : 1;

	if (!lt2_prepare_batch.count)
		return;
	if (wanted > LT2_PREPARE_THREADS_MOST)
		wanted = LT2_PREPARE_THREADS_MOST;
	if (wanted > lt2_prepare_batch.count)
		wanted = lt2_prepare_batch.count;
	clock_gettime(CLOCK_MONOTONIC, &lt2_prepare_batch.began);
	lt2_prepare_batch.next = lt2_prepare_batch.done = lt2_prepare_batch.stop = 0;
	lt2_prepare_batch.started = 0;
	lt2_prepare_batch.said_classic = 0;
	__atomic_store_n(&lt2_prepare_batch.running, 1, __ATOMIC_RELEASE);
	while (lt2_prepare_batch.started < wanted &&
		pthread_create(&lt2_prepare_batch.threads[lt2_prepare_batch.started], NULL, lt2_prepare_worker, NULL) == 0)
	{
		lt2_prepare_batch.started++;
	}
	/* (no thread: made here, as before) */
	if (!lt2_prepare_batch.started)
		(void)lt2_prepare_worker(NULL);
}

/* whether the batch's threads are done (joined, and their kernels taken, if
so); wait: until they are, drawing the loading screen meanwhile */
static int lt2_prepare_batch_finish(int wait)
{
	struct timespec now;
	int k, made, threads;

	if (!__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE) && !lt2_prepare_batch.count)
		return 1;
	while (__atomic_load_n(&lt2_prepare_batch.done, __ATOMIC_ACQUIRE) < lt2_prepare_batch.count &&
		!__atomic_load_n(&lt2_prepare_batch.stop, __ATOMIC_ACQUIRE))
	{
		struct timespec pause = { 0, 2000000 };

		if (!wait)
			return 0;
		xgpu_vulkan_preparation_serve();
		nanosleep(&pause, NULL);
	}
	for (k = 0; k < lt2_prepare_batch.started; k++)
		pthread_join(lt2_prepare_batch.threads[k], NULL);
	threads = lt2_prepare_batch.started;
	lt2_prepare_batch.started = 0;
	__atomic_store_n(&lt2_prepare_batch.running, 0, __ATOMIC_RELEASE);
	made = 0;
	for (k = 0; k < lt2_prepare_batch.count; k++)
	{
		int index = lt2_prepare_batch.kernels[k];

		lt2_prepare_queued[index] = 0;
		/* (its stamp given here, on the stream's thread, as where a pipeline
		is made in turn: lt2_kernel_drawn) */
		if (lt2.kernels[index].pipeline != VK_NULL_HANDLE)
		{
			lt2_kernel_drawn(index, lt2.kernels[index].module);
			made++;
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: %d of %d kernels made in %.2f s on %d threads%s", made,
		lt2_prepare_batch.count, (double)(now.tv_sec - lt2_prepare_batch.began.tv_sec) +
		(double)(now.tv_nsec - lt2_prepare_batch.began.tv_nsec) / 1.0e9,
		threads ? threads : 1,
		lt2_prepare_batch.stop ? " (stopped)" : wait ? "" : ", lt2 drawn from now");
	/* (the pipeline cache's next save writes them: a map's preparation's, which
	saves only where pipelines are new, and the exit's) */
	xgpu_vulkan_pipeline_cache_grew((unsigned)made);
	/* (one not made: in turn, as before, its built-in one tried and its warning
	said; none while stopping) */
	if (!lt2_prepare_batch.stop)
		for (k = 0; k < lt2_prepare_batch.count; k++)
			if (!lt2.kernels[lt2_prepare_batch.kernels[k]].pipeline)
				(void)lt2_kernel_index(lt2.kernels[lt2_prepare_batch.kernels[k]].source, 1);
	lt2_prepare_batch.count = 0;
	/* (and saved now, once: a game the system ends before its next save, or
	without a clean exit, keeps them) */
	if (!lt2_prepare_batch.stop && made)
		xgpu_vulkan_pipeline_cache_save();
	return 1;
}

void xgpu_vulkan_lt2_kernels_stop(void)
{
	if (!__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return;
	__atomic_store_n(&lt2_prepare_batch.stop, 1, __ATOMIC_RELEASE);
	(void)lt2_prepare_batch_finish(1);
}

void xgpu_vulkan_lt2_kernel_prepare(const char *kernel)
{
	int k;

	if (!lt2_prepare_batch.batching || !lt2_make())
	{
		(void)lt2_kernel_index(kernel, 1);
		return;
	}
	/* (a map's preparation's: its module now, its pipeline with the batch's) */
	for (k = 0; k < LT2_KERNELS_MOST && lt2.kernels[k].source; k++)
		if (!strcmp(lt2.kernels[k].source, kernel))
			break;
	if (k == LT2_KERNELS_MOST)
		return;
	if (!lt2.kernels[k].source)
		lt2.kernels[k].source = kernel;
	if (lt2.kernels[k].pipeline)
		return;
	{
		int queued;

		for (queued = 0; queued < lt2_prepare_batch.count; queued++)
			if (lt2_prepare_batch.kernels[queued] == k)
				return;
	}
	lt2.kernels[k].module = xgpu_vulkan_lt2_kernel(kernel);
	if (!lt2.kernels[k].module)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: no kernel %s", kernel);
		return;
	}
	lt2_prepare_batch.kernels[lt2_prepare_batch.count++] = k;
	lt2_prepare_queued[k] = 1;
}

void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_IMAGES)
		internal->images[slot] = image;
}

void xgpu_vulkan_lt2_set_effects_structure(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure)
{
	frame->effects = structure;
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
		/* (its view may be another image's later: no kept set names it) */
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t size)
{
	return xgpu_vulkan_buffer_create_device(size);
}

void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *image)
{
	if (!image)
		return;
	/* (its view may be another image's later: no kept set names it) */
	lt2_cache_forget();
	lt2_section_close();
	xgpu_vulkan_image_destroy(image);
}

void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer)
		return;
	/* (its handle may be another buffer's later: no kept set names it) */
	lt2_cache_forget();
	xgpu_vulkan_buffer_destroy(buffer);
}

/* the slots' key: every image's view, size and kinds, every buffer, the
uniforms' buffer and the scene (FNV-1a) */
static uint64_t lt2_key_add(uint64_t key, uint64_t value)
{
	int k;

	for (k = 0; k < 8; k++)
	{
		key ^= (value >> (8 * k)) & 0xffu;
		key *= 0x100000001b3ull;
	}
	return key;
}

static uint64_t lt2_key(const struct lt2_internal *internal, VkAccelerationStructureKHR structure,
	VkAccelerationStructureKHR effects)
{
	uint64_t key = 0xcbf29ce484222325ull;
	int k;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		const struct xgpu_vulkan_image *image = internal->images[k];
		const struct xgpu_vulkan_image_description *d = image ? xgpu_vulkan_image_description(image) : NULL;

		key = lt2_key_add(key, image ? (uint64_t)(uintptr_t)xgpu_vulkan_image_view(image) : 0);
		key = lt2_key_add(key, d ? (uint64_t)d->width | (uint64_t)d->height << 20 | (uint64_t)d->format << 40 |
			(uint64_t)xgpu_vulkan_image_storage(image) << 48 : 0);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
		key = lt2_key_add(key, internal->buffers[k] ?
			(uint64_t)(uintptr_t)xgpu_vulkan_buffer_handle(internal->buffers[k]) : 0);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)internal->uniforms.buffer);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)structure);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)effects);
	return key ? key : 1;
}

/* every kept set forgotten (an image of lt2's let go: its view may be
another's later); each freed once the GPU is done with it, in lt2_set */
static void lt2_cache_forget(void)
{
	int k;

	for (k = 0; k < LT2_CACHE; k++)
		lt2.kept[k].key = 0;
}

static void lt2_set_write(struct xgpu_vulkan_lt2_frame *frame, VkDescriptorSet set, VkAccelerationStructureKHR structure);
static VkDescriptorSet lt2_set_once(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure);

/* the dispatch's set 0 for the frame's slots: the one kept for them, else
made (kept where there is room) */
static VkDescriptorSet lt2_set(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *internal = frame->internal;
	VkAccelerationStructureKHR structure = xgpu_vulkan_rt_scene();
	uint64_t key, completed = xgpu_vulkan_completed();
	VkDeviceAddress addresses[2];
	int k, victim = -1;

	if (!structure || !internal->uniforms_ok)
		return VK_NULL_HANDLE;
	key = lt2_key(internal, structure, frame->effects);
	addresses[0] = xgpu_vulkan_rt_structure_address(structure);
	addresses[1] = frame->effects ? xgpu_vulkan_rt_structure_address(frame->effects) : addresses[0];
	for (k = 0; k < LT2_CACHE; k++)
		if (lt2.kept[k].key == key && lt2.kept[k].set)
		{
			/* (a set written for a structure let go of since, whose handle
			another has now: the key holds handles, and a scene's top level
			made again (rt_scene_room) may come back with one let go of. Its
			descriptor holds the old structure's address, which its walk read
			freed: #1765's page fault. Forgotten, freed once the GPU is done
			with it, and one written for the structure now) */
			if (memcmp(lt2.kept[k].addresses, addresses, sizeof(addresses)))
			{
				if (lt2.stale_sets++ < 8)
					host_logf(HOST_LOG_INFO, "vulkan: lt2: a kept set named a structure let go of, its handle "
						"another's now: written again (%u so far)", lt2.stale_sets);
				lt2.kept[k].key = 0;
				break;
			}
			lt2.kept[k].used = xgpu_vulkan_serial();
			return lt2.kept[k].set;
		}
	/* (room: an empty entry, else the least recently used the GPU is done
	with, its set freed) */
	for (k = 0; k < LT2_CACHE && victim < 0; k++)
		if (!lt2.kept[k].set)
			victim = k;
	for (k = 0; k < LT2_CACHE && victim < 0; k++)
		if (lt2.kept[k].used <= completed && (victim < 0 || lt2.kept[k].used < lt2.kept[victim].used ||
			!lt2.kept[k].key))
			victim = k;
	if (victim >= 0)
	{
		VkDescriptorSetAllocateInfo allocate;

		if (lt2.kept[victim].set)
			lt2.vkFreeDescriptorSets(lt2.device, lt2.cache_pool, 1, &lt2.kept[victim].set);
		lt2.kept[victim].set = VK_NULL_HANDLE;
		lt2.kept[victim].key = 0;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocate.descriptorPool = lt2.cache_pool;
		allocate.descriptorSetCount = 1;
		allocate.pSetLayouts = &lt2.layout;
		if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &lt2.kept[victim].set) == VK_SUCCESS)
		{
			lt2_set_write(frame, lt2.kept[victim].set, structure);
			lt2.kept[victim].key = key;
			lt2.kept[victim].used = xgpu_vulkan_serial();
			memcpy(lt2.kept[victim].addresses, addresses, sizeof(addresses));
			return lt2.kept[victim].set;
		}
		lt2.kept[victim].set = VK_NULL_HANDLE;
	}
	return lt2_set_once(frame, structure);
}

/* a set for this submission alone, from the pools in turn (the kept sets
all in use) */
static VkDescriptorSet lt2_set_once(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorSet set;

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
	/* (a full pool: the next one the GPU is done with, its sets this
	submission's from now; none free, the dispatch not drawn, said once) */
	if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &set) != VK_SUCCESS)
	{
		int next = (lt2.pool + 1) % LT2_POOLS;

		if (lt2.pool_used[next] && xgpu_vulkan_completed() < lt2.pool_used[next])
		{
			if (!lt2.said_full)
				host_logf(HOST_LOG_WARN, "vulkan: lt2: every descriptor pool in use: a dispatch not drawn");
			lt2.said_full = 1;
			return VK_NULL_HANDLE;
		}
		lt2.pool = next;
		lt2.vkResetDescriptorPool(lt2.device, lt2.pools[lt2.pool], 0);
		lt2.pool_used[lt2.pool] = xgpu_vulkan_serial();
		allocate.descriptorPool = lt2.pools[lt2.pool];
		if (lt2.vkAllocateDescriptorSets(lt2.device, &allocate, &set) != VK_SUCCESS)
			return VK_NULL_HANDLE;
	}
	lt2_set_write(frame, set, structure);
	return set;
}

/* the set's descriptors: every slot (a stand-in where empty or of the other
kind), the uniforms (offset 0: the dispatch's own offset is dynamic), the
scene, the sampler */
static void lt2_set_write(struct xgpu_vulkan_lt2_frame *frame, VkDescriptorSet set, VkAccelerationStructureKHR structure)
{
	struct lt2_internal *internal = frame->internal;
	static VkDescriptorImageInfo images[4][LT2_IMAGES];
	static VkDescriptorBufferInfo buffers[LT2_BUFFERS];
	VkDescriptorBufferInfo uniforms;
	VkDescriptorImageInfo sampler;
	VkWriteDescriptorSetAccelerationStructureKHR structure_write, effects_write;
	VkAccelerationStructureKHR effects = frame->effects ? frame->effects : structure;
	VkWriteDescriptorSet writes[9];
	int k;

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
	uniforms.offset = 0;
	uniforms.range = sizeof(struct xgpu_vulkan_lt2_common);
	sampler.sampler = lt2.sampler;
	sampler.imageView = VK_NULL_HANDLE;
	sampler.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	memset(&structure_write, 0, sizeof(structure_write));
	structure_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	structure_write.accelerationStructureCount = 1;
	structure_write.pAccelerationStructures = &structure;
	effects_write = structure_write;
	effects_write.pAccelerationStructures = &effects;
	memset(writes, 0, sizeof(writes));
	for (k = 0; k < 9; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = (uint32_t)k;
		writes[k].descriptorCount = 1;
	}
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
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
	/* (the effects' structure, lane I's: the scene's where there is none) */
	writes[8].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	writes[8].pNext = &effects_write;
	lt2.vkUpdateDescriptorSets(lt2.device, 9, writes, 0, NULL);
}


/* ---------- the frame's dispatches in one piece of outside work

The backend's outside work (xgpu_vulkan_outside_begin and _end) puts a full
barrier before and after each piece. lt2's dispatches mostly follow one
another (vis, then still, direct, final), so they run as one piece: its
images named to the backend once, a narrow barrier (compute and transfer
writes before compute, indirect and transfer reads after) between them, each
timed under its kernel's name. The piece is begun again (its full barriers)
only where a slot holds an image it did not name, about once a lane a frame,
and ended at the frame's end (lt2_section_close). */

static void lt2_section_close(void)
{
	if (!lt2.open)
		return;
	/* (not where the piece's commands were submitted since it began: an
	upload a lane made while it was open (an image's, a buffer's) can submit
	where the upload ring is short, and its command buffer is then another
	submission's, no longer recording (VUID-vkCmdPipelineBarrier-
	commandBuffer-recording: the end's barrier recorded into it). The
	submission ended the piece: the next begins with its full barrier) */
	if (lt2.section_serial == xgpu_vulkan_serial())
	{
		/* (but not into a pass begun since in the same command buffer (a
		draw after a dispatch made between draws, the piece not ended there:
		xgpu_vulkan_lt2_section_end): a dynamic rendering instance, where a
		barrier of every stage is undefined (VUID-vkCmdPipelineBarrier-
		srcStageMask-09556, an NVIDIA GPU's device lost). Said once: a caller
		that should end its piece) */
		if (!xgpu_vulkan_inside_pass(lt2.section))
			xgpu_vulkan_outside_end(lt2.section);
		else if (!lt2.said_unended)
		{
			lt2.said_unended = 1;
			host_logf(HOST_LOG_WARN, "vulkan: lt2: a piece of dispatches left open into a pass begun since, its last "
				"%s: its end's barrier not recorded there", lt2.section_kernel ? lt2.section_kernel : "(none)");
		}
	}
	lt2.open = 0;
	lt2.named_count = 0;
	xgpu_vulkan_outside_close_before_pass(NULL);
}

void xgpu_vulkan_lt2_section_end(void)
{
	lt2_section_close();
}

static int lt2_named(const struct xgpu_vulkan_image *image)
{
	int k;

	for (k = 0; k < lt2.named_count; k++)
		if (lt2.named[k] == image)
			return 1;
	return 0;
}

/* the piece's commands for the next work, the narrow barrier recorded */
static VkCommandBuffer lt2_section(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_image *read[LT2_IMAGES], *wrote[LT2_IMAGES];
	uint32_t reads = 0, writes = 0;
	/* (the piece still the backend's outside work: nothing recorded through
	it since, no pass begun; else begun again) */
	int k, all = lt2.open && lt2.section_serial == xgpu_vulkan_serial() && xgpu_vulkan_outside_current(lt2.section);

	for (k = 0; all && k < LT2_IMAGES; k++)
		if (internal->images[k] && !lt2_named(internal->images[k]))
			all = 0;
	if (all)
	{
		VkMemoryBarrier barrier;

		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
			VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		lt2.vkCmdPipelineBarrier(lt2.section, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
		return lt2.section;
	}
	lt2_section_close();
	/* (every slot's image named: read, and written where lt2 may write it,
	a storage image) */
	for (k = 0; k < LT2_IMAGES; k++)
		if (internal->images[k] && !lt2_named(internal->images[k]))
		{
			lt2.named[lt2.named_count++] = internal->images[k];
			read[reads++] = internal->images[k];
			if (xgpu_vulkan_image_storage(internal->images[k]))
				wrote[writes++] = internal->images[k];
		}
	xgpu_vulkan_outside_kernel(NULL);
	lt2.section = xgpu_vulkan_outside_begin(read, reads, wrote, writes);
	lt2.section_serial = xgpu_vulkan_serial();
	lt2.open = 1;
	/* (ended before the next pass begins, wherever the dispatches' caller
	leaves it open: no pass inside it, none after it without its barrier) */
	xgpu_vulkan_outside_close_before_pass(lt2_section_close);
	return lt2.section;
}

static int lt2_dispatch_any(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	struct lt2_internal *internal = frame->internal;
	int k = lt2_kernel_index(kernel, 1), w;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	uint32_t dynamic;

	if (k < 0 || !internal || own_bytes > LT2_OWN_BYTES)
		return 0;
	/* (a slot it writes whose image is no storage image: its writes go to
	the stand-in, lost; said once a slot, as an AMD GPU's black world was
	not: its images made without storage, xgpu_vulkan.h's
	XGPU_VULKAN_USAGE_COMPUTE) */
	for (w = 0; written && w < written_count; w++)
	{
		int slot = written[w];

		if (slot >= 0 && slot < LT2_IMAGES && internal->images[slot] &&
			!xgpu_vulkan_image_storage(internal->images[slot]) &&
			!(lt2.said_unwritable[slot / 32] & (1u << (slot % 32))))
		{
			lt2.said_unwritable[slot / 32] |= 1u << (slot % 32);
			host_logf(HOST_LOG_WARN, "vulkan: lt2: %s writes slot %d, whose image is no storage image: its writes lost",
				kernel, slot);
		}
	}
	sets[0] = lt2_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
		return 0;
	commands = lt2_section(frame);
	lt2.section_kernel = kernel;
	/* (the effects' structure in the set: its slot read by this submission) */
	xgpu_vulkan_lt2_effects_used(frame->effects);
	dynamic = (uint32_t)internal->uniforms.offset;
	xgpu_vulkan_work_timed(commands, kernel, 0);
	lt2.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.kernels[k].pipeline);
	lt2.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2.pipeline_layout, 0, 2, sets, 1, &dynamic);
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
	xgpu_vulkan_work_timed(commands, NULL, 1);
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
	/* (in the frame's piece, its barrier before the work after it) */
	commands = lt2_section(frame);
	lt2.section_kernel = "a buffer's fill";
	lt2.vkCmdFillBuffer(commands, xgpu_vulkan_buffer_handle(buffer), offset, size ? size : VK_WHOLE_SIZE, value);
}

int xgpu_vulkan_lt2_copy(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	struct xgpu_vulkan_buffer *to, uint32_t size)
{
	VkCommandBuffer commands;
	VkBufferCopy copy;

	if (!from || !to || !size || !lt2_make())
		return 0;
	/* (in the frame's piece, its barrier before the work after it) */
	commands = lt2_section(frame);
	lt2.section_kernel = "a buffer's copy";
	memset(&copy, 0, sizeof(copy));
	copy.size = size;
	lt2.vkCmdCopyBuffer(commands, xgpu_vulkan_buffer_handle(from), xgpu_vulkan_buffer_handle(to), 1, &copy);
	return 1;
}

/* the eye's exposure buffer (lt/lt2_final.comp's LT2_EXPOSURE_BINS: 2
parities x 64 bins x 2 words, then the exposure) */
#define LT2_EXPOSURE_BYTES ((2u * 64u * 2u + 4u) * 4u)

/* ---------- the frame */

void xgpu_vulkan_lt2_prepare(void)
{
	if (!xgpu_vulkan_lt2_on())
		return;
	/* (the kernels asked for below made together on threads: lt2_prepare_batch;
	the batch before's done first) */
	(void)lt2_prepare_batch_finish(1);
	lt2_prepare_batch.batching = 1;
	lt2_prepare_batch.count = 0;
	xgpu_vulkan_lt2_kernel_prepare("lt2_final.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_lights_air.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_lights_air_mark.comp");
	xgpu_vulkan_lt2_lights_prepare();
	xgpu_vulkan_lt2_volume_prepare();
	xgpu_vulkan_lt2_effects_prepare();
	xgpu_vulkan_lt2_kernel_prepare("lt2_scale_down.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_scale_snap.comp");
	xgpu_vulkan_lt2_vis_prepare();
	xgpu_vulkan_lt2_bake_prepare();
	xgpu_vulkan_lt2_direct_prepare();
	xgpu_vulkan_lt2_movers_prepare();
	xgpu_vulkan_lt2_reflect_prepare();
	lt2_prepare_batch.batching = 0;
	lt2_prepare_batch_start();
}

/* the lighting scale (xgpu_vulkan_lt2.h): HALO_LT2_SCALE=N where given (1
to 4), else the least whole number that brings the lighting within
LT2_SCALE_PIXELS */
static int lt2_scale_for(uint32_t width, uint32_t height)
{
	static unsigned seen;
	static int given;
	int scale = 1;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *value = getenv("HALO_LT2_SCALE");

		given = value && *value ? atoi(value) : 0;
		given = given < 0 ? 0 : given > 4 ? 4 : given;
	}
	if (given)
		return given;
	while (scale < 4 && (uint64_t)(width / (uint32_t)scale) * (height / (uint32_t)scale) > LT2_SCALE_PIXELS)
		scale++;
	return scale;
}

/* a window's corners at the lighting's resolution: the low ones down, the
high ones up, within its size */
static void lt2_scale_corners(const int32_t from[4], int scale, uint32_t width, uint32_t height, int32_t to[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? height : width);
		int32_t low = from[axis] < 0 ? 0 : from[axis] / scale;
		int32_t high = from[axis + 2] < 0 ? 0 : (from[axis + 2] + scale - 1) / scale;

		to[axis] = low > extent ? extent : low;
		to[axis + 2] = high > extent ? extent : high;
	}
}

/* (debug, HALO_LT2_FRAME_SECONDS=<seconds>: lt2's clock steps that many
seconds a frame, not the wall clock's: its frames' seconds and delta and the
auto exposure's adaptation, so that a run at debug.frame_time and a replay of
it draw the same frames whatever their speed: tools/lt2_classic_drift.py's
replay mode. Unset, the wall clock, as players have it) */
static double lt2_step = -1.0, lt2_stepped;

double xgpu_vulkan_lt2_clock(void)
{
	struct timespec now;

	if (lt2_step < 0.0)
	{
		const char *given = getenv("HALO_LT2_FRAME_SECONDS");

		lt2_step = given && atof(given) > 0.0 ? atof(given) : 0.0;
	}
	if (lt2_step > 0.0)
		return lt2_stepped;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

int xgpu_vulkan_lt2_clock_stepped(void)
{
	(void)xgpu_vulkan_lt2_clock();
	return lt2_step > 0.0;
}

/* lt2's frame clock, and whether it is the game's: with
HALO_LT2_FRAME_SECONDS its steps; else the frames' own clock (the stream's
FRAME_END: the sum of the frames' times as the game ran them, debug.frame
_time's where it is fixed, the computer's in play), which a recording
carries, so that the eye's adaptation and the bake's waits go by the time
the frames show, not by when this thread got to them (a picture saved, a
hitch of the renderer's), and a replay draws the frames the game drew,
whatever its own speed; a stream before it, the game's input times
(FRAME_END's too); the wall clock only before the game has ended a frame.
(A frame's own FRAME_END comes after its draws: its time is the last
frame's, a frame behind, as every frame's is) */
static double lt2_seconds(int *game)
{
	uint64_t clock, input;

	*game = 2;
	/* (a step a frame drawn, from one step past nothing) */
	if (xgpu_vulkan_lt2_clock_stepped())
	{
		lt2_stepped += lt2_step;
		return xgpu_vulkan_lt2_clock();
	}
	clock = host_render_stream_frame_clock();
	if (clock)
		return (double)(clock - 1u) * 1.0e-6;
	*game = 1;
	input = host_render_stream_frame_input();
	if (input)
		return (double)input * 1.0e-9;
	*game = 0;
	return xgpu_vulkan_lt2_clock();
}

static int lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	static struct lt2_internal internal;
	static struct xgpu_vulkan_lt2_common common;
	static double start, before;
	static int before_game = -1;
	int game;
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
	frame.full_width = size->width;
	frame.full_height = size->height;
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);
		int32_t low = pass->corners[axis] < 0 ? 0 : pass->corners[axis] > extent ? extent : pass->corners[axis];
		int32_t high = pass->corners[axis + 2] < low ? low : pass->corners[axis + 2] > extent ? extent :
			pass->corners[axis + 2];

		frame.full_rectangle[axis] = low;
		frame.full_rectangle[axis + 2] = high;
	}
	if (frame.full_rectangle[2] <= frame.full_rectangle[0] || frame.full_rectangle[3] <= frame.full_rectangle[1])
		return 0;
	/* (the lighting's resolution: the output's over the scale, its corners
	the output's over it, the low ones down and the high ones up) */
	frame.scale = lt2_scale_for(frame.full_width, frame.full_height);
	frame.width = (frame.full_width + (uint32_t)frame.scale - 1) / (uint32_t)frame.scale;
	frame.height = (frame.full_height + (uint32_t)frame.scale - 1) / (uint32_t)frame.scale;
	lt2_scale_corners(frame.full_rectangle, frame.scale, frame.width, frame.height, frame.rectangle);
	now = lt2_seconds(&game);
	/* (the clock never goes back: from lt2's first frame, not each cut's.
	Where it changes clocks (the wall's to the game's once the game has
	ended a frame, or a replay's recording begun again) no time passes:
	its seconds go on from where they were) */
	if (!start)
		start = before = now;
	else if (game != before_game || now < before)
	{
		start += now - before;
		before = now;
	}
	before_game = game;
	frame.seconds = (float)(now - start);
	frame.delta = (float)(now - before);
	before = now;
	frame.cut = cut;
	/* (the exposure snaps on a cut, not adapting across it) */
	if (cut)
		xgpu_vulkan_exposure_cut();
	if (xgpu_vulkan_stream_material_targets(materials))
		memcpy(frame.materials, materials, sizeof(materials));

	/* the common uniforms; each lane's row in its _begin */
	memset(&common, 0, sizeof(common));
	common.pass = *pass;
	lt2_scale_corners(pass->corners, frame.scale, frame.width, frame.height, common.pass.corners);
	lt2_scale_corners(pass->previous_corners, frame.scale, frame.width, frame.height, common.pass.previous_corners);
	common.size[0] = (int32_t)frame.width;
	common.size[1] = (int32_t)frame.height;
	common.size[2] = xgpu_vulkan_lt2_view();
	common.size[3] = cut;
	memcpy(common.rectangle, frame.rectangle, sizeof(common.rectangle));
	common.owners[1] = xgpu_vulkan_rt_eval_frame_at();
	common.owners[2] = xgpu_vulkan_rt_instances_at();
	/* (owners[3], the old pass's emitters' slots, 0: no lt2 kernel reads the
	light tree's emitters' list, and asking for its slots made the list each
	frame, every object's glowing triangles ever seen in the level kept in it,
	each larger list new room in the hit table, which never gives words back:
	b30's co-op opening grew the table to 512 MB in a minute, each growth a
	copy of the whole table, before the 4090's device was lost) */
	common.owners[3] = 0u;
	common.scene[0] = xgpu_vulkan_rt_scene_records_at();
	common.scene[1] = xgpu_vulkan_rt_scene_copy();
	common.time[0] = frame.seconds;
	common.time[1] = frame.delta;
	common.sky[0] = (uint32_t)sky_whole;
	/* (the output's images: the lanes' own where the scale is 1, else the
	scale-down's sources) */
	internal.images[LT2_IMAGE_FULL_INPUTS] = inputs;
	internal.images[LT2_IMAGE_FULL_GUIDES] = xgpu_vulkan_lt_guides_image();
	internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] = frame.materials[0];
	internal.images[LT2_IMAGE_FULL_SPECULAR_ALBEDO] = frame.materials[1];
	internal.images[LT2_IMAGE_FULL_EMISSION] = frame.materials[2];
	if (frame.scale == 1)
	{
		internal.images[LT2_IMAGE_INPUTS] = internal.images[LT2_IMAGE_FULL_INPUTS];
		internal.images[LT2_IMAGE_GUIDES] = internal.images[LT2_IMAGE_FULL_GUIDES];
		internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO];
		internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = internal.images[LT2_IMAGE_FULL_SPECULAR_ALBEDO];
		internal.images[LT2_IMAGE_EMISSION] = internal.images[LT2_IMAGE_FULL_EMISSION];
	}
	else
	{
		lt2.low[0] = xgpu_vulkan_lt2_image(lt2.low[0], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame.width, frame.height);
		lt2.low[1] = xgpu_vulkan_lt2_image(lt2.low[1], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame.width, frame.height);
		/* (of the material pass's targets the specular albedo alone: no
		lane reads the diffuse albedo or the emission at the lighting's
		resolution (the compose reads them at the output's), so they are
		not copied there, their slots empty: a reader reads the stand-in's
		zeros. A lane that comes to need them asks for them here) */
		lt2.low[3] = xgpu_vulkan_lt2_image(lt2.low[3], XGPU_VULKAN_FORMAT_RGBA16F, frame.width, frame.height);
		if (!lt2.low[0] || !lt2.low[1] || !lt2.low[3])
			return 0;
		internal.images[LT2_IMAGE_INPUTS] = lt2.low[0];
		internal.images[LT2_IMAGE_GUIDES] = lt2.low[1];
		internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = NULL;
		internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = lt2.low[3];
		internal.images[LT2_IMAGE_EMISSION] = NULL;
		frame.inputs = lt2.low[0];
		frame.materials[0] = frame.materials[2] = NULL;
		frame.materials[1] = lt2.low[3];
	}
	xgpu_vulkan_lt2_effects_begin(&frame);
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
	/* (the loading screen holding for the bake, its frames unseen: only what
	the bake reads, lane D's lights (their rows, no air) and the bake's own
	slice, no other lane and no light drawn; the game's own lighting then,
	unseen, xgpu_vulkan_lt2_bake.c's hold) */
	if (xgpu_vulkan_lt2_bake_holding())
	{
		lt2.held = 1;
		lt2.whole_frames = 0;
		xgpu_vulkan_lt2_lights_draw(&frame);
		xgpu_vulkan_lt2_still_draw(&frame);
		return 0;
	}
	lt2.drawn_frames++;
	groups[0] = (uint32_t)(frame.rectangle[2] - frame.rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame.rectangle[3] - frame.rectangle[1] + 7) / 8;
	groups[2] = 1;
	/* (the scale's: the lanes' inputs at the lighting's resolution) */
	if (frame.scale > 1)
	{
		int32_t full_corners[4];
		int down[3] = { LT2_IMAGE_INPUTS, LT2_IMAGE_GUIDES, LT2_IMAGE_SPECULAR_ALBEDO };

		memcpy(full_corners, pass->corners, sizeof(full_corners));
		if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_scale_down.comp", groups, full_corners, sizeof(full_corners), down,
			3))
			return 0;
	}

	/* the lanes in order: each puts its image in its slot (the effects'
	structure first, which the reflections read) */
	xgpu_vulkan_lt2_effects_draw(&frame);
	xgpu_vulkan_lt2_vis_draw(&frame);
	/* (the scale's: each lighting texel's distance made its own ray's to
	the vis's triangle's plane, so every lane's point from it lies on its
	triangle: lt/lt2_scale_snap.comp; the scale-down's could not, before the
	vis) */
	if (frame.scale > 1 && frame.vis)
	{
		int snapped = LT2_IMAGE_INPUTS;

		(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_scale_snap.comp", groups, NULL, 0, &snapped, 1);
	}
	xgpu_vulkan_lt2_lights_draw(&frame);
	xgpu_vulkan_lt2_still_draw(&frame);
	xgpu_vulkan_lt2_direct_draw(&frame);
	xgpu_vulkan_lt2_movers_draw(&frame);
	/* (the lit air: after the direct light and the probes it reads) */
	lt2.volume = xgpu_vulkan_lt2_volume_draw(&frame);
	xgpu_vulkan_lt2_reflect_draw(&frame);
	xgpu_vulkan_lt2_effects_debug(&frame);

	/* the light its readers read (lt/lt2_light_read.glsl), at the
	lighting's resolution at every scale: no light image at the output's.
	Its last row the readers' parameters, lt2_final's; the images they read
	with it in the occlusion set (xgpu_vulkan_lt2_read_set): the lighting's
	and the output's inputs and guides, lane H's reflect image and mirrors
	(at the output's resolution, where it traced them), lane F's suns at the
	output's (where on), lane V's sun in the fog at the lighting's (where
	drawn: upsampled with the light) */
	lt2.light_read_valid = 0;
	lt2.final = xgpu_vulkan_lt2_image(lt2.final, XGPU_VULKAN_FORMAT_RGBA32F, frame.width * 2, frame.height + 1);
	if (!lt2.final)
		return 0;
	internal.images[LT2_IMAGE_FINAL] = lt2.final;
	written = LT2_IMAGE_FINAL;
	/* (the eye's exposure: 64 bins of two words for each parity, then the
	exposure, zero at first: lt/lt2_final.comp) */
	if (!lt2.exposure)
	{
		lt2.exposure = xgpu_vulkan_lt2_buffer(LT2_EXPOSURE_BYTES);
		if (!lt2.exposure)
			return 0;
		internal.buffers[LT2_BUFFER_EXPOSURE] = lt2.exposure;
		xgpu_vulkan_lt2_fill(&frame, LT2_BUFFER_EXPOSURE, 0, LT2_EXPOSURE_BYTES, 0u);
	}
	internal.buffers[LT2_BUFFER_EXPOSURE] = lt2.exposure;
	{
		struct xgpu_vulkan_image *suns = frame.scale > 1 ? xgpu_vulkan_lt2_direct_suns_full(&frame) : NULL;
		struct xgpu_vulkan_image *mirrors = frame.scale > 1 ? internal.images[LT2_IMAGE_OWN_REFLECT + 3] : NULL;
		struct xgpu_vulkan_image *air = xgpu_vulkan_lt2_volume_sun();
		struct
		{
			/* x: HALO_LT2_REFLECT_PREVIEW; y: HALO_LT2_STILL_SHINE */
			float preview[4];
			/* the output's window corners; x the scale, y the readers'
			flags (lt2_light_read.glsl's LT2_READ_*) */
			int32_t full_corners[4];
			int32_t read[4];
		} own;
		/* (HALO_LT2_REFLECT_PREVIEW=k: the reflections' light times k, a
		look's preview, the maintainer's choice of their brightness) */
		static float preview = -1.0f;
		static unsigned preview_seen;

		memset(&own, 0, sizeof(own));
		if (xgpu_vulkan_lt2_settings_fresh(&preview_seen))
			preview = getenv("HALO_LT2_REFLECT_PREVIEW") ? (float)atof(getenv("HALO_LT2_REFLECT_PREVIEW")) : 1.0f;
		own.preview[0] = preview > 0.0f ? preview : 1.0f;
		/* (HALO_LT2_STILL_SHINE=white: the still lamps' highlight by their brightness alone, classic's,
		for the maintainer's choice; else in the light's own colour) */
		own.preview[1] = getenv("HALO_LT2_STILL_SHINE") && !strcmp(getenv("HALO_LT2_STILL_SHINE"), "white") ? 1.0f :
			getenv("HALO_LT2_STILL_SHINE") && !strcmp(getenv("HALO_LT2_STILL_SHINE"), "all") ? 2.0f : 0.0f;
		memcpy(own.full_corners, pass->corners, sizeof(own.full_corners));
		own.read[0] = frame.scale;
		own.read[1] = (mirrors ? 1 : 0) | (suns ? 2 : 0) | (air ? 4 : 0);
		own.read[2] = (int32_t)(lt2.exposure_frames++ & 1u);
		{
			int writes[2] = { LT2_IMAGE_FINAL, LT2_WRITES_BUFFER(LT2_BUFFER_EXPOSURE) };

			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_final.comp", groups, &own, sizeof(own), writes, 2))
				return 0;
		}
		lt2.light_read.light = lt2.final;
		lt2.light_read.reads[0] = internal.images[LT2_IMAGE_INPUTS];
		lt2.light_read.reads[1] = internal.images[LT2_IMAGE_GUIDES];
		lt2.light_read.reads[2] = internal.images[LT2_IMAGE_FULL_INPUTS];
		lt2.light_read.reads[3] = internal.images[LT2_IMAGE_FULL_GUIDES];
		lt2.light_read.reads[4] = internal.images[LT2_IMAGE_REFLECT];
		lt2.light_read.reads[5] = mirrors;
		lt2.light_read.reads[6] = suns;
		lt2.light_read.reads[7] = air;
		lt2.light_read_valid = 1;
		xgpu_vulkan_lt2_read_set(lt2.light_read.reads);
	}
	/* (HALO_LT2_REFERENCE=<bounces>, the replay's reference,
	tools/lt2_reference.py: lt/lt2_reference.comp's path-traced sample of
	the light, every light by its own ray and every bounce to the number
	given, no bake, written over lt2_final's, a new sample each frame: the
	views' sum over a held frame's plays is the converged light) */
	{
		static int bounces;
		static unsigned bounces_seen;
		static uint32_t number;
		struct
		{
			/* x the frame's number, y the bounces */
			uint32_t seed[4];
		} reference;

		if (xgpu_vulkan_lt2_settings_fresh(&bounces_seen))
		{
			bounces = getenv("HALO_LT2_REFERENCE") ? atoi(getenv("HALO_LT2_REFERENCE")) : 0;
			if (bounces > 0)
				host_logf(HOST_LOG_INFO, "vulkan: lt2: the reference, %d bounces, in the light's place "
					"(HALO_LT2_REFERENCE)", bounces);
		}
		if (bounces > 0)
		{
			memset(&reference, 0, sizeof(reference));
			reference.seed[0] = number++;
			reference.seed[1] = (uint32_t)bounces;
			(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_reference.comp", groups, &reference, sizeof(reference),
				&written, 1);
		}
	}
	/* (the replay's views: the light at the lighting's resolution) */
	xgpu_vulkan_lt2_view_keep(&frame, lt2.final);
	xgpu_vulkan_rt_bounce_set(lt2.final);
	if (lt2.whole_frames < LT2_WHOLE_NONE_HELD)
		lt2.whole_frames++;
	if (!lt2.said_drawn)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light drawn (%ux%u, lit at %ux%u: scale %d)", frame.full_width,
			frame.full_height, frame.width, frame.height, frame.scale);
	lt2.said_drawn = 1;
	return 1;
}

int xgpu_vulkan_lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	int drawn;

	/* (its kernels' times under one owner: "LT2 lt2_x.comp") */
	xgpu_vulkan_pass_owner("LT2");
	lt2.held = 0;
	/* (the auto exposure meters only the pixels the pre-pass drew a surface at: the sky left out) */
	if (inputs)
		xgpu_vulkan_exposure_surfaces(inputs);
	/* (the preparation's kernels still being made: the game's own lighting
	until they are, lt2_prepare_batch) */
	if (!lt2_prepare_batch_finish(0))
	{
		if (!lt2_prepare_batch.said_classic)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: drawn with the game's own lighting until its %d kernels are made",
				lt2_prepare_batch.count);
		lt2_prepare_batch.said_classic = 1;
		lt2.light_read_valid = 0;
		xgpu_vulkan_lt2_read_set(NULL);
		lt2_section_close();
		xgpu_vulkan_pass_owner("AO");
		return 0;
	}
	/* (a reload's kernels: made again from its files from this frame) */
	lt2_kernels_reload();
	/* (the readers' light named only where this frame drew it: its images
	let go of in the occlusion set where it did not) */
	lt2.light_read_valid = 0;
	drawn = lt2_draw(inputs, pass, cells, block);
	if (!drawn || !lt2.light_read_valid)
	{
		lt2.light_read_valid = 0;
		xgpu_vulkan_lt2_read_set(NULL);
	}
	if (lt2.cycle_hold)
	{
		if (lt2.cycle_frames % lt2.cycle_hold == 0)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: view %d from lt2's frame %lu", xgpu_vulkan_lt2_view(),
				lt2.cycle_frames);
		lt2.cycle_frames++;
	}

	/* (the frame's piece of outside work ended: the draws after it wait for
	it, its full barrier) */
	lt2_section_close();
	/* (the pre-pass's end's own owner again: its caller's, xgpu_vulkan_stream.c's PASS_OWNER_AO) */
	xgpu_vulkan_pass_owner("AO");
	return drawn;
}

int xgpu_vulkan_lt2_held(void)
{
	return lt2.on && lt2.held;
}

uint32_t xgpu_vulkan_lt2_whole_frames(void)
{
	return lt2.whole_frames;
}

uint64_t xgpu_vulkan_lt2_drawn_frames(void)
{
	return lt2.drawn_frames;
}

/* whether this frame made lane V's fog grid (the light grid with its fog
layers, bound for the compose and the transparents); 0 none (no fog, or lt2
off) */
int xgpu_vulkan_lt2_volume_drawn(void)
{
	return lt2.on && lt2.volume;
}

int xgpu_vulkan_lt2_light_read(struct xgpu_vulkan_lt2_light_read *read)
{
	memset(read, 0, sizeof(*read));
	if (!lt2.on || !lt2.light_read_valid)
		return 0;
	*read = lt2.light_read;
	return read->light != NULL;
}
