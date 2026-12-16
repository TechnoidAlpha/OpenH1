/*
XGPU_VULKAN_ACOUSTIC.C

GPU-accelerated Vulkan RT acoustic probe baker (lt/lt2_acoustic_bake.comp):
builds a temporary PREFER_FAST_TRACE collision BLAS (skipping ACOUSTIC_OPEN
triangles) + 1-instance TLAS and dispatches small batches of probes through
host_render_stream_call() so vk.queue stays exclusively on the render thread
and *stop_flag aborts promptly between batches.

The compute shader module, descriptor set layout, pipeline layout, and compute
pipeline are compiled once on the calling acoustic worker thread (never on the
render thread) and cached persistently by VkDevice until Vulkan shutdown.

Returns 1 when all spots are traced on the GPU, or 0 whenever
HALO_ACOUSTIC_GPU_BAKE=0, ray queries are unavailable, any Vulkan call fails,
or *stop_flag is raised, so the caller falls back cleanly to CPU baking.
*/

#include "xgpu_vulkan.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"
#include "host_render_stream.h"
#include "../include/acoustic_gpu.h"

#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Keep batches small (~1-2 ms on GPU) so acoustic_batch_cb yields the render
thread between frames and never stalls presentation. */
#define ACOUSTIC_GPU_BATCH 64u
#define ACOUSTIC_GPU_OPEN_MATERIAL 5u
/* Above every Vulkan device's minAccelerationStructureScratchOffsetAlignment (<= 256). */
#define ACOUSTIC_SCRATCH_ALIGN 512u

struct acoustic_tri_meta
{
	float nx, ny, nz;
	uint32_t material;
};

struct acoustic_push
{
	float far_distance;
	float metres;
	float speed;
	uint32_t bounces;
	float air0;
	float air1;
	float air2;
	uint32_t quick_rays;
	uint32_t full_rays;
	uint32_t batch_offset;
	uint32_t batch_count;
	uint32_t pad0;
};

_Static_assert(sizeof(struct acoustic_gpu_triangle) == 52, "acoustic_gpu_triangle must be 52 bytes");
_Static_assert(sizeof(struct acoustic_gpu_spot) == 16, "acoustic_gpu_spot must be 16 bytes");
_Static_assert(sizeof(struct acoustic_gpu_params) == 48, "acoustic_gpu_params must be 48 bytes");
_Static_assert(sizeof(struct acoustic_gpu_room) == 84, "acoustic_gpu_room must be 84 bytes");
_Static_assert(sizeof(struct acoustic_gpu_request) == 32, "acoustic_gpu_request must be 32 bytes");
_Static_assert(sizeof(struct acoustic_tri_meta) == 16, "acoustic_tri_meta must be 16 bytes");
_Static_assert(sizeof(struct acoustic_push) == 48, "acoustic_push must be 48 bytes");

struct acoustic_buf
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	VkDeviceAddress address;
	VkDeviceSize size;
	void *mapped;
};

struct acoustic_vk_ctx
{
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	VkPipelineCache cache;

	PFN_vkCreateBuffer create_buffer;
	PFN_vkDestroyBuffer destroy_buffer;
	PFN_vkGetBufferMemoryRequirements buffer_requirements;
	PFN_vkAllocateMemory allocate_memory;
	PFN_vkFreeMemory free_memory;
	PFN_vkBindBufferMemory bind_buffer;
	PFN_vkMapMemory map_memory;
	PFN_vkUnmapMemory unmap_memory;
	PFN_vkGetBufferDeviceAddress buffer_address;
	PFN_vkCreateAccelerationStructureKHR create_as;
	PFN_vkDestroyAccelerationStructureKHR destroy_as;
	PFN_vkGetAccelerationStructureBuildSizesKHR as_build_sizes;
	PFN_vkCmdBuildAccelerationStructuresKHR cmd_build_as;
	PFN_vkGetAccelerationStructureDeviceAddressKHR as_address;
	PFN_vkCreateDescriptorSetLayout create_desc_layout;
	PFN_vkDestroyDescriptorSetLayout destroy_desc_layout;
	PFN_vkCreatePipelineLayout create_pipe_layout;
	PFN_vkDestroyPipelineLayout destroy_pipe_layout;
	PFN_vkCreateComputePipelines create_compute_pipelines;
	PFN_vkDestroyPipeline destroy_pipeline;
	PFN_vkCreateDescriptorPool create_desc_pool;
	PFN_vkDestroyDescriptorPool destroy_desc_pool;
	PFN_vkAllocateDescriptorSets alloc_desc_sets;
	PFN_vkUpdateDescriptorSets update_desc_sets;
	PFN_vkCmdBindPipeline cmd_bind_pipeline;
	PFN_vkCmdBindDescriptorSets cmd_bind_desc_sets;
	PFN_vkCmdPushConstants cmd_push_constants;
	PFN_vkCmdDispatch cmd_dispatch;
	PFN_vkCmdCopyBuffer cmd_copy_buffer;
	PFN_vkCmdPipelineBarrier cmd_pipeline_barrier;

	/* CPU staging inputs (owned by caller, freed after setup) */
	const float *verts;
	const struct acoustic_tri_meta *meta;
	uint32_t solid_count;
	uint32_t batch_cap;
	const struct acoustic_gpu_params *params;

	/* Temporary Vulkan build & runtime objects */
	struct acoustic_buf vert_buf;
	struct acoustic_buf meta_staging;
	struct acoustic_buf inst_buf;
	struct acoustic_buf scratch_buf;
	struct acoustic_buf blas_storage;
	struct acoustic_buf tlas_storage;
	struct acoustic_buf tri_meta_buf;
	struct acoustic_buf spots_buf;
	struct acoustic_buf rooms_buf;
	struct acoustic_buf status_buf;
	VkAccelerationStructureKHR blas;
	VkAccelerationStructureKHR tlas;
	/* Persistently cached pipeline objects (borrowed from acoustic_pipe; never destroyed per bake) */
	VkDescriptorSetLayout desc_layout;
	VkPipelineLayout pipe_layout;
	VkPipeline pipeline;
	int pipeline_built;
	VkDescriptorPool desc_pool;
	VkDescriptorSet desc_set;

	/* Per-batch state */
	uint32_t batch_offset;
	uint32_t batch_count;
	int step_ok;
};

/* Persistent compute pipeline cache keyed by VkDevice: built once on the calling
acoustic worker thread so the render thread never spends ~150 ms in shader/pipeline
compilation on BSP switches. */
static struct
{
	pthread_mutex_t lock;
	VkDevice device;
	PFN_vkDestroyDescriptorSetLayout destroy_desc_layout;
	PFN_vkDestroyPipelineLayout destroy_pipe_layout;
	PFN_vkDestroyPipeline destroy_pipeline;
	VkDescriptorSetLayout desc_layout;
	VkPipelineLayout pipe_layout;
	VkPipeline pipeline;
	int stopping;
} acoustic_pipe = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void acoustic_pipe_destroy_locked(void)
{
	if (acoustic_pipe.device)
	{
		if (acoustic_pipe.pipeline && acoustic_pipe.destroy_pipeline)
			acoustic_pipe.destroy_pipeline(acoustic_pipe.device, acoustic_pipe.pipeline, NULL);
		if (acoustic_pipe.pipe_layout && acoustic_pipe.destroy_pipe_layout)
			acoustic_pipe.destroy_pipe_layout(acoustic_pipe.device, acoustic_pipe.pipe_layout, NULL);
		if (acoustic_pipe.desc_layout && acoustic_pipe.destroy_desc_layout)
			acoustic_pipe.destroy_desc_layout(acoustic_pipe.device, acoustic_pipe.desc_layout, NULL);
	}
	acoustic_pipe.device = VK_NULL_HANDLE;
	acoustic_pipe.destroy_desc_layout = NULL;
	acoustic_pipe.destroy_pipe_layout = NULL;
	acoustic_pipe.destroy_pipeline = NULL;
	acoustic_pipe.desc_layout = VK_NULL_HANDLE;
	acoustic_pipe.pipe_layout = VK_NULL_HANDLE;
	acoustic_pipe.pipeline = VK_NULL_HANDLE;
}

void xgpu_vulkan_acoustic_shutdown(void)
{
	pthread_mutex_lock(&acoustic_pipe.lock);
	acoustic_pipe.stopping = 1;
	acoustic_pipe_destroy_locked();
	pthread_mutex_unlock(&acoustic_pipe.lock);
}

/* Runs on the calling acoustic worker thread (never the render thread):
vkCreateShaderModule / vkCreateDescriptorSetLayout / vkCreatePipelineLayout /
vkCreateComputePipelines are thread-safe Vulkan device calls and touch no queue
or command buffer. */
static int acoustic_pipe_ensure(const struct xgpu_vulkan_fsr_device *dev,
	VkDescriptorSetLayout *out_dsl, VkPipelineLayout *out_pl, VkPipeline *out_pipe, int *out_built)
{
	PFN_vkCreateShaderModule create_shader;
	PFN_vkDestroyShaderModule destroy_shader;
	PFN_vkCreateDescriptorSetLayout create_dsl;
	PFN_vkDestroyDescriptorSetLayout destroy_dsl;
	PFN_vkCreatePipelineLayout create_pl;
	PFN_vkDestroyPipelineLayout destroy_pl;
	PFN_vkCreateComputePipelines create_pipes;
	PFN_vkDestroyPipeline destroy_pipe;
	const uint32_t *words = NULL;
	size_t word_count = 0;
	uint32_t *file_words = NULL;
	const char *shader_dir;
	VkShaderModuleCreateInfo sm_info;
	VkShaderModule module = VK_NULL_HANDLE;
	VkDescriptorSetLayoutBinding bindings[5];
	VkDescriptorSetLayoutCreateInfo dsl_info;
	VkPushConstantRange push_range;
	VkPipelineLayoutCreateInfo pl_info;
	VkComputePipelineCreateInfo cp_info;
	VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
	VkPipelineLayout pl = VK_NULL_HANDLE;
	VkPipeline pipe = VK_NULL_HANDLE;
	uint32_t i;

	*out_dsl = VK_NULL_HANDLE;
	*out_pl = VK_NULL_HANDLE;
	*out_pipe = VK_NULL_HANDLE;
	*out_built = 0;
	if (!dev->device || !dev->get_device_proc_addr)
		return 0;

	pthread_mutex_lock(&acoustic_pipe.lock);
	if (acoustic_pipe.stopping)
	{
		pthread_mutex_unlock(&acoustic_pipe.lock);
		return 0;
	}
	if (acoustic_pipe.device == dev->device && acoustic_pipe.pipeline != VK_NULL_HANDLE)
	{
		*out_dsl = acoustic_pipe.desc_layout;
		*out_pl = acoustic_pipe.pipe_layout;
		*out_pipe = acoustic_pipe.pipeline;
		pthread_mutex_unlock(&acoustic_pipe.lock);
		return 1;
	}
	if (acoustic_pipe.device && acoustic_pipe.device != dev->device)
	{
		/* Previous device was replaced without shutdown; drop stale handles. */
		acoustic_pipe.device = VK_NULL_HANDLE;
		acoustic_pipe.desc_layout = VK_NULL_HANDLE;
		acoustic_pipe.pipe_layout = VK_NULL_HANDLE;
		acoustic_pipe.pipeline = VK_NULL_HANDLE;
	}

	create_shader = (PFN_vkCreateShaderModule)dev->get_device_proc_addr(dev->device, "vkCreateShaderModule");
	destroy_shader = (PFN_vkDestroyShaderModule)dev->get_device_proc_addr(dev->device, "vkDestroyShaderModule");
	create_dsl = (PFN_vkCreateDescriptorSetLayout)dev->get_device_proc_addr(dev->device, "vkCreateDescriptorSetLayout");
	destroy_dsl = (PFN_vkDestroyDescriptorSetLayout)dev->get_device_proc_addr(dev->device, "vkDestroyDescriptorSetLayout");
	create_pl = (PFN_vkCreatePipelineLayout)dev->get_device_proc_addr(dev->device, "vkCreatePipelineLayout");
	destroy_pl = (PFN_vkDestroyPipelineLayout)dev->get_device_proc_addr(dev->device, "vkDestroyPipelineLayout");
	create_pipes = (PFN_vkCreateComputePipelines)dev->get_device_proc_addr(dev->device, "vkCreateComputePipelines");
	destroy_pipe = (PFN_vkDestroyPipeline)dev->get_device_proc_addr(dev->device, "vkDestroyPipeline");
	if (!create_shader || !destroy_shader || !create_dsl || !destroy_dsl ||
		!create_pl || !destroy_pl || !create_pipes || !destroy_pipe)
	{
		pthread_mutex_unlock(&acoustic_pipe.lock);
		return 0;
	}

	shader_dir = getenv("HALO_LT_SHADER_DIR");
	if (shader_dir && *shader_dir)
	{
		char path[1100];
		FILE *file;
		long size;

		snprintf(path, sizeof(path), "%s/lt2_acoustic_bake.comp.spv", shader_dir);
		file = fopen(path, "rb");
		if (file && !fseek(file, 0, SEEK_END) && (size = ftell(file)) >= 20 && !(size & 3) &&
			!fseek(file, 0, SEEK_SET) && (file_words = (uint32_t *)malloc((size_t)size)) != NULL &&
			fread(file_words, 1, (size_t)size, file) == (size_t)size && file_words[0] == 0x07230203u)
		{
			words = file_words;
			word_count = (size_t)size / 4u;
		}
		else
		{
			free(file_words);
			file_words = NULL;
		}
		if (file)
			fclose(file);
	}
	if (!words && !xgpu_vulkan_lt2_kernel_spirv("lt2_acoustic_bake.comp", &words, &word_count))
	{
		host_logf(HOST_LOG_WARN, "vulkan: acoustic: lt2_acoustic_bake.comp SPIR-V unavailable");
		pthread_mutex_unlock(&acoustic_pipe.lock);
		return 0;
	}

	memset(&sm_info, 0, sizeof(sm_info));
	sm_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	sm_info.codeSize = word_count * sizeof(uint32_t);
	sm_info.pCode = words;
	if (create_shader(dev->device, &sm_info, NULL, &module) != VK_SUCCESS)
	{
		free(file_words);
		pthread_mutex_unlock(&acoustic_pipe.lock);
		return 0;
	}
	free(file_words);

	/* Descriptor set layout: binding 0 = TLAS, 1 = tri_meta, 2 = spots, 3 = rooms_out, 4 = status_out */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	for (i = 1; i < 5; i++)
	{
		bindings[i].binding = i;
		bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&dsl_info, 0, sizeof(dsl_info));
	dsl_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	dsl_info.bindingCount = 5;
	dsl_info.pBindings = bindings;
	if (create_dsl(dev->device, &dsl_info, NULL, &dsl) != VK_SUCCESS)
		goto fail;

	memset(&push_range, 0, sizeof(push_range));
	push_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push_range.offset = 0;
	push_range.size = sizeof(struct acoustic_push);
	memset(&pl_info, 0, sizeof(pl_info));
	pl_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pl_info.setLayoutCount = 1;
	pl_info.pSetLayouts = &dsl;
	pl_info.pushConstantRangeCount = 1;
	pl_info.pPushConstantRanges = &push_range;
	if (create_pl(dev->device, &pl_info, NULL, &pl) != VK_SUCCESS)
		goto fail;

	memset(&cp_info, 0, sizeof(cp_info));
	cp_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	cp_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	cp_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	cp_info.stage.module = module;
	cp_info.stage.pName = "main";
	cp_info.layout = pl;
	if (create_pipes(dev->device, dev->cache, 1, &cp_info, NULL, &pipe) != VK_SUCCESS)
		goto fail;

	destroy_shader(dev->device, module, NULL);
	acoustic_pipe.device = dev->device;
	acoustic_pipe.destroy_desc_layout = destroy_dsl;
	acoustic_pipe.destroy_pipe_layout = destroy_pl;
	acoustic_pipe.destroy_pipeline = destroy_pipe;
	acoustic_pipe.desc_layout = dsl;
	acoustic_pipe.pipe_layout = pl;
	acoustic_pipe.pipeline = pipe;
	*out_dsl = dsl;
	*out_pl = pl;
	*out_pipe = pipe;
	*out_built = 1;
	pthread_mutex_unlock(&acoustic_pipe.lock);
	return 1;

fail:
	if (pipe)
		destroy_pipe(dev->device, pipe, NULL);
	if (pl)
		destroy_pl(dev->device, pl, NULL);
	if (dsl)
		destroy_dsl(dev->device, dsl, NULL);
	if (module)
		destroy_shader(dev->device, module, NULL);
	pthread_mutex_unlock(&acoustic_pipe.lock);
	return 0;
}

static double acoustic_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec * 1.0e-6;
}

static int acoustic_mem_type(const VkPhysicalDeviceMemoryProperties *mem, uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	uint32_t k;

	for (k = 0; k < mem->memoryTypeCount; k++)
	{
		if ((bits & (1u << k)) && (mem->memoryTypes[k].propertyFlags & wanted) == wanted)
			return (int)k;
	}
	return -1;
}

/* kind: 0 = device-local, 1 = host-write (BAR preferred), 2 = host-readback (cached preferred) */
static int acoustic_buf_make(struct acoustic_vk_ctx *ctx, VkDeviceSize size, VkBufferUsageFlags usage,
	int kind, struct acoustic_buf *out)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements req;
	VkMemoryAllocateFlagsInfo flags;
	VkMemoryAllocateInfo alloc;
	int type = -1;
	int need_address = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0;

	memset(out, 0, sizeof(*out));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (ctx->create_buffer(ctx->device, &info, NULL, &out->buffer) != VK_SUCCESS)
	{
		out->buffer = VK_NULL_HANDLE;
		return 0;
	}
	ctx->buffer_requirements(ctx->device, out->buffer, &req);
	if (kind == 0)
	{
		type = acoustic_mem_type(&ctx->memory, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (type < 0)
			type = acoustic_mem_type(&ctx->memory, req.memoryTypeBits, 0);
	}
	else if (kind == 1)
	{
		type = xgpu_vulkan_bar_type(req.size);
		if (type >= 0 && !(req.memoryTypeBits & (1u << type)))
			type = -1;
		if (type < 0)
			type = acoustic_mem_type(&ctx->memory, req.memoryTypeBits,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}
	else
	{
		type = acoustic_mem_type(&ctx->memory, req.memoryTypeBits,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
			VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
		if (type < 0)
			type = acoustic_mem_type(&ctx->memory, req.memoryTypeBits,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}
	memset(&flags, 0, sizeof(flags));
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.pNext = need_address ? &flags : NULL;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = (uint32_t)type;
	if (type < 0 ||
		ctx->allocate_memory(ctx->device, &alloc, NULL, &out->memory) != VK_SUCCESS ||
		ctx->bind_buffer(ctx->device, out->buffer, out->memory, 0) != VK_SUCCESS ||
		(kind != 0 && ctx->map_memory(ctx->device, out->memory, 0, VK_WHOLE_SIZE, 0, &out->mapped) != VK_SUCCESS))
	{
		ctx->destroy_buffer(ctx->device, out->buffer, NULL);
		if (out->memory)
			ctx->free_memory(ctx->device, out->memory, NULL);
		memset(out, 0, sizeof(*out));
		return 0;
	}
	if (need_address)
	{
		VkBufferDeviceAddressInfo addr;

		memset(&addr, 0, sizeof(addr));
		addr.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
		addr.buffer = out->buffer;
		out->address = ctx->buffer_address(ctx->device, &addr);
	}
	out->size = size;
	return 1;
}

static void acoustic_buf_destroy(struct acoustic_vk_ctx *ctx, struct acoustic_buf *buf)
{
	if (!ctx->device)
		return;
	if (buf->mapped && buf->memory && ctx->unmap_memory)
		ctx->unmap_memory(ctx->device, buf->memory);
	if (buf->buffer && ctx->destroy_buffer)
		ctx->destroy_buffer(ctx->device, buf->buffer, NULL);
	if (buf->memory && ctx->free_memory)
		ctx->free_memory(ctx->device, buf->memory, NULL);
	memset(buf, 0, sizeof(*buf));
}

static void acoustic_destroy_build_temps(struct acoustic_vk_ctx *ctx)
{
	acoustic_buf_destroy(ctx, &ctx->vert_buf);
	acoustic_buf_destroy(ctx, &ctx->meta_staging);
	acoustic_buf_destroy(ctx, &ctx->inst_buf);
	acoustic_buf_destroy(ctx, &ctx->scratch_buf);
}

static void acoustic_destroy_all(struct acoustic_vk_ctx *ctx)
{
	if (!ctx->device)
		return;
	/* Pipeline and layouts are cached persistently in acoustic_pipe. */
	ctx->pipeline = VK_NULL_HANDLE;
	ctx->pipe_layout = VK_NULL_HANDLE;
	ctx->desc_layout = VK_NULL_HANDLE;
	if (ctx->desc_pool && ctx->destroy_desc_pool)
		ctx->destroy_desc_pool(ctx->device, ctx->desc_pool, NULL);
	ctx->desc_pool = VK_NULL_HANDLE;
	ctx->desc_set = VK_NULL_HANDLE;
	if (ctx->tlas && ctx->destroy_as)
		ctx->destroy_as(ctx->device, ctx->tlas, NULL);
	ctx->tlas = VK_NULL_HANDLE;
	acoustic_buf_destroy(ctx, &ctx->tlas_storage);
	if (ctx->blas && ctx->destroy_as)
		ctx->destroy_as(ctx->device, ctx->blas, NULL);
	ctx->blas = VK_NULL_HANDLE;
	acoustic_buf_destroy(ctx, &ctx->blas_storage);
	acoustic_destroy_build_temps(ctx);
	acoustic_buf_destroy(ctx, &ctx->tri_meta_buf);
	acoustic_buf_destroy(ctx, &ctx->spots_buf);
	acoustic_buf_destroy(ctx, &ctx->rooms_buf);
	acoustic_buf_destroy(ctx, &ctx->status_buf);
}

#define ACOUSTIC_LOAD(name, field) \
	do { \
		ctx->field = (PFN_##name)dev.get_device_proc_addr(dev.device, #name); \
		if (!ctx->field) \
			return 0; \
	} while (0)

static int acoustic_load_procs(struct acoustic_vk_ctx *ctx, const struct xgpu_vulkan_fsr_device *dev_in)
{
	struct xgpu_vulkan_fsr_device dev = *dev_in;

	ACOUSTIC_LOAD(vkCreateBuffer, create_buffer);
	ACOUSTIC_LOAD(vkDestroyBuffer, destroy_buffer);
	ACOUSTIC_LOAD(vkGetBufferMemoryRequirements, buffer_requirements);
	ACOUSTIC_LOAD(vkAllocateMemory, allocate_memory);
	ACOUSTIC_LOAD(vkFreeMemory, free_memory);
	ACOUSTIC_LOAD(vkBindBufferMemory, bind_buffer);
	ACOUSTIC_LOAD(vkMapMemory, map_memory);
	ACOUSTIC_LOAD(vkUnmapMemory, unmap_memory);
	ctx->buffer_address = (PFN_vkGetBufferDeviceAddress)dev.get_device_proc_addr(dev.device,
		"vkGetBufferDeviceAddress");
	if (!ctx->buffer_address)
		ctx->buffer_address = (PFN_vkGetBufferDeviceAddress)dev.get_device_proc_addr(dev.device,
			"vkGetBufferDeviceAddressKHR");
	if (!ctx->buffer_address)
		return 0;
	ACOUSTIC_LOAD(vkCreateAccelerationStructureKHR, create_as);
	ACOUSTIC_LOAD(vkDestroyAccelerationStructureKHR, destroy_as);
	ACOUSTIC_LOAD(vkGetAccelerationStructureBuildSizesKHR, as_build_sizes);
	ACOUSTIC_LOAD(vkCmdBuildAccelerationStructuresKHR, cmd_build_as);
	ACOUSTIC_LOAD(vkGetAccelerationStructureDeviceAddressKHR, as_address);
	ACOUSTIC_LOAD(vkCreateDescriptorSetLayout, create_desc_layout);
	ACOUSTIC_LOAD(vkDestroyDescriptorSetLayout, destroy_desc_layout);
	ACOUSTIC_LOAD(vkCreatePipelineLayout, create_pipe_layout);
	ACOUSTIC_LOAD(vkDestroyPipelineLayout, destroy_pipe_layout);
	ACOUSTIC_LOAD(vkCreateComputePipelines, create_compute_pipelines);
	ACOUSTIC_LOAD(vkDestroyPipeline, destroy_pipeline);
	ACOUSTIC_LOAD(vkCreateDescriptorPool, create_desc_pool);
	ACOUSTIC_LOAD(vkDestroyDescriptorPool, destroy_desc_pool);
	ACOUSTIC_LOAD(vkAllocateDescriptorSets, alloc_desc_sets);
	ACOUSTIC_LOAD(vkUpdateDescriptorSets, update_desc_sets);
	ACOUSTIC_LOAD(vkCmdBindPipeline, cmd_bind_pipeline);
	ACOUSTIC_LOAD(vkCmdBindDescriptorSets, cmd_bind_desc_sets);
	ACOUSTIC_LOAD(vkCmdPushConstants, cmd_push_constants);
	ACOUSTIC_LOAD(vkCmdDispatch, cmd_dispatch);
	ACOUSTIC_LOAD(vkCmdCopyBuffer, cmd_copy_buffer);
	ACOUSTIC_LOAD(vkCmdPipelineBarrier, cmd_pipeline_barrier);
	return 1;
}

#undef ACOUSTIC_LOAD

/* Runs on the host render thread via host_render_stream_call(). */
static void acoustic_setup_cb(void *argument)
{
	struct acoustic_vk_ctx *ctx = (struct acoustic_vk_ctx *)argument;
	struct xgpu_vulkan_capabilities caps;
	struct xgpu_vulkan_fsr_device dev;
	VkAccelerationStructureGeometryKHR blas_geom, tlas_geom;
	VkAccelerationStructureBuildGeometryInfoKHR blas_info, tlas_info;
	VkAccelerationStructureBuildSizesInfoKHR blas_sizes, tlas_sizes;
	VkAccelerationStructureCreateInfoKHR as_create;
	VkAccelerationStructureDeviceAddressInfoKHR as_addr_info;
	VkAccelerationStructureInstanceKHR *inst;
	VkDescriptorPoolSize pool_sizes[2];
	VkDescriptorPoolCreateInfo pool_info;
	VkDescriptorSetAllocateInfo ds_alloc;
	VkWriteDescriptorSetAccelerationStructureKHR as_write;
	VkDescriptorBufferInfo buf_infos[4];
	VkWriteDescriptorSet writes[5];
	VkAccelerationStructureBuildRangeInfoKHR blas_range, tlas_range;
	const VkAccelerationStructureBuildRangeInfoKHR *p_range;
	VkBufferCopy meta_copy;
	VkMemoryBarrier barrier;
	VkCommandBuffer cmd;
	VkDeviceSize vert_bytes, meta_bytes, scratch_bytes;
	VkDeviceAddress blas_addr, scratch_addr;
	uint32_t one = 1u;

	ctx->step_ok = 0;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_failed(NULL, 0))
		return;
	memset(&caps, 0, sizeof(caps));
	xgpu_vulkan_capabilities(&caps);
	if (!caps.ray_queries)
		return;
	memset(&dev, 0, sizeof(dev));
	xgpu_vulkan_lt2_device(&dev);
	if (!dev.device || !dev.get_device_proc_addr || dev.device != ctx->device ||
		!ctx->desc_layout || !ctx->pipe_layout || !ctx->pipeline)
		return;
	ctx->memory = dev.memory;
	ctx->cache = dev.cache;
	if (!acoustic_load_procs(ctx, &dev))
		return;
	if (ctx->pipeline_built)
		xgpu_vulkan_pipeline_cache_grew(1);

	/* Vertex & triangle metadata buffers */
	vert_bytes = (VkDeviceSize)ctx->solid_count * 9u * sizeof(float);
	meta_bytes = (VkDeviceSize)ctx->solid_count * sizeof(struct acoustic_tri_meta);
	if (!acoustic_buf_make(ctx, vert_bytes,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
			VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 1, &ctx->vert_buf) ||
		!acoustic_buf_make(ctx, meta_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1, &ctx->meta_staging) ||
		!acoustic_buf_make(ctx, meta_bytes,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, &ctx->tri_meta_buf))
		goto fail;
	memcpy(ctx->vert_buf.mapped, ctx->verts, (size_t)vert_bytes);
	memcpy(ctx->meta_staging.mapped, ctx->meta, (size_t)meta_bytes);

	/* BLAS sizes & allocation */
	memset(&blas_geom, 0, sizeof(blas_geom));
	blas_geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	blas_geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
	blas_geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
	blas_geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
	blas_geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
	blas_geom.geometry.triangles.vertexData.deviceAddress = ctx->vert_buf.address;
	blas_geom.geometry.triangles.vertexStride = 3u * sizeof(float);
	blas_geom.geometry.triangles.maxVertex = ctx->solid_count * 3u - 1u;
	blas_geom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;

	memset(&blas_info, 0, sizeof(blas_info));
	blas_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	blas_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	blas_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	blas_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	blas_info.geometryCount = 1;
	blas_info.pGeometries = &blas_geom;

	memset(&blas_sizes, 0, sizeof(blas_sizes));
	blas_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	ctx->as_build_sizes(ctx->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
		&blas_info, &ctx->solid_count, &blas_sizes);

	if (!acoustic_buf_make(ctx, blas_sizes.accelerationStructureSize,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
			VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 0, &ctx->blas_storage))
		goto fail;
	memset(&as_create, 0, sizeof(as_create));
	as_create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	as_create.buffer = ctx->blas_storage.buffer;
	as_create.size = blas_sizes.accelerationStructureSize;
	as_create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	if (ctx->create_as(ctx->device, &as_create, NULL, &ctx->blas) != VK_SUCCESS)
		goto fail;

	memset(&as_addr_info, 0, sizeof(as_addr_info));
	as_addr_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
	as_addr_info.accelerationStructure = ctx->blas;
	blas_addr = ctx->as_address(ctx->device, &as_addr_info);
	if (!blas_addr)
		goto fail;

	/* 1-instance TLAS */
	if (!acoustic_buf_make(ctx, sizeof(VkAccelerationStructureInstanceKHR),
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
			VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 1, &ctx->inst_buf))
		goto fail;
	inst = (VkAccelerationStructureInstanceKHR *)ctx->inst_buf.mapped;
	memset(inst, 0, sizeof(*inst));
	inst->transform.matrix[0][0] = 1.0f;
	inst->transform.matrix[1][1] = 1.0f;
	inst->transform.matrix[2][2] = 1.0f;
	inst->mask = 0xFFu;
	/* acoustic.c's front faces are CCW (dot(dir, cross(b-a, c-a)) < 0). */
	inst->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR;
	inst->accelerationStructureReference = blas_addr;

	memset(&tlas_geom, 0, sizeof(tlas_geom));
	tlas_geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	tlas_geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	tlas_geom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	tlas_geom.geometry.instances.data.deviceAddress = ctx->inst_buf.address;

	memset(&tlas_info, 0, sizeof(tlas_info));
	tlas_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	tlas_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	tlas_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	tlas_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	tlas_info.geometryCount = 1;
	tlas_info.pGeometries = &tlas_geom;

	memset(&tlas_sizes, 0, sizeof(tlas_sizes));
	tlas_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	ctx->as_build_sizes(ctx->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
		&tlas_info, &one, &tlas_sizes);

	if (!acoustic_buf_make(ctx, tlas_sizes.accelerationStructureSize,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
			VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 0, &ctx->tlas_storage))
		goto fail;
	memset(&as_create, 0, sizeof(as_create));
	as_create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	as_create.buffer = ctx->tlas_storage.buffer;
	as_create.size = tlas_sizes.accelerationStructureSize;
	as_create.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	if (ctx->create_as(ctx->device, &as_create, NULL, &ctx->tlas) != VK_SUCCESS)
		goto fail;

	scratch_bytes = (blas_sizes.buildScratchSize > tlas_sizes.buildScratchSize ?
		blas_sizes.buildScratchSize : tlas_sizes.buildScratchSize) + ACOUSTIC_SCRATCH_ALIGN;
	if (!acoustic_buf_make(ctx, scratch_bytes,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 0, &ctx->scratch_buf))
		goto fail;
	scratch_addr = (ctx->scratch_buf.address + ACOUSTIC_SCRATCH_ALIGN - 1u) &
		~(VkDeviceAddress)(ACOUSTIC_SCRATCH_ALIGN - 1u);

	/* Per-batch I/O SSBOs */
	if (!acoustic_buf_make(ctx, (VkDeviceSize)ctx->batch_cap * sizeof(struct acoustic_gpu_spot),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1, &ctx->spots_buf) ||
		!acoustic_buf_make(ctx, (VkDeviceSize)ctx->batch_cap * sizeof(struct acoustic_gpu_room),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 2, &ctx->rooms_buf) ||
		!acoustic_buf_make(ctx, (VkDeviceSize)ctx->batch_cap * sizeof(uint32_t),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 2, &ctx->status_buf))
		goto fail;

	/* Descriptor pool & set */
	pool_sizes[0].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	pool_sizes[0].descriptorCount = 1;
	pool_sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	pool_sizes[1].descriptorCount = 4;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = 1;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = pool_sizes;
	if (ctx->create_desc_pool(ctx->device, &pool_info, NULL, &ctx->desc_pool) != VK_SUCCESS)
		goto fail;

	memset(&ds_alloc, 0, sizeof(ds_alloc));
	ds_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ds_alloc.descriptorPool = ctx->desc_pool;
	ds_alloc.descriptorSetCount = 1;
	ds_alloc.pSetLayouts = &ctx->desc_layout;
	if (ctx->alloc_desc_sets(ctx->device, &ds_alloc, &ctx->desc_set) != VK_SUCCESS)
		goto fail;

	memset(&as_write, 0, sizeof(as_write));
	as_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	as_write.accelerationStructureCount = 1;
	as_write.pAccelerationStructures = &ctx->tlas;

	memset(buf_infos, 0, sizeof(buf_infos));
	buf_infos[0].buffer = ctx->tri_meta_buf.buffer;
	buf_infos[0].range = ctx->tri_meta_buf.size;
	buf_infos[1].buffer = ctx->spots_buf.buffer;
	buf_infos[1].range = ctx->spots_buf.size;
	buf_infos[2].buffer = ctx->rooms_buf.buffer;
	buf_infos[2].range = ctx->rooms_buf.size;
	buf_infos[3].buffer = ctx->status_buf.buffer;
	buf_infos[3].range = ctx->status_buf.size;

	memset(writes, 0, sizeof(writes));
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].pNext = &as_write;
	writes[0].dstSet = ctx->desc_set;
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	for (uint32_t i = 0; i < 4; i++)
	{
		writes[i + 1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i + 1].dstSet = ctx->desc_set;
		writes[i + 1].dstBinding = i + 1;
		writes[i + 1].descriptorCount = 1;
		writes[i + 1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[i + 1].pBufferInfo = &buf_infos[i];
	}
	ctx->update_desc_sets(ctx->device, 5, writes, 0, NULL);

	/* Record staging copy + BLAS build + TLAS build and wait for completion */
	cmd = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	if (!cmd)
		goto fail;

	memset(&meta_copy, 0, sizeof(meta_copy));
	meta_copy.size = meta_bytes;
	ctx->cmd_copy_buffer(cmd, ctx->meta_staging.buffer, ctx->tri_meta_buf.buffer, 1, &meta_copy);

	blas_info.dstAccelerationStructure = ctx->blas;
	blas_info.scratchData.deviceAddress = scratch_addr;
	memset(&blas_range, 0, sizeof(blas_range));
	blas_range.primitiveCount = ctx->solid_count;
	p_range = &blas_range;
	ctx->cmd_build_as(cmd, 1, &blas_info, &p_range);

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
		VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	ctx->cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL, 0, NULL);

	tlas_info.dstAccelerationStructure = ctx->tlas;
	tlas_info.scratchData.deviceAddress = scratch_addr;
	memset(&tlas_range, 0, sizeof(tlas_range));
	tlas_range.primitiveCount = 1;
	p_range = &tlas_range;
	ctx->cmd_build_as(cmd, 1, &tlas_info, &p_range);

	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	ctx->cmd_pipeline_barrier(cmd,
		VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);

	xgpu_vulkan_outside_end(cmd);
	xgpu_vulkan_wait(xgpu_vulkan_fence());

	/* Build-only buffers are no longer needed once BLAS/TLAS & tri_meta copy complete. */
	acoustic_destroy_build_temps(ctx);
	ctx->step_ok = 1;
	return;

fail:
	acoustic_destroy_all(ctx);
}

/* Runs one batch of up to ACOUSTIC_GPU_BATCH probes on the render thread. */
static void acoustic_batch_cb(void *argument)
{
	struct acoustic_vk_ctx *ctx = (struct acoustic_vk_ctx *)argument;
	struct acoustic_push pc;
	VkMemoryBarrier barrier;
	VkCommandBuffer cmd;

	ctx->step_ok = 0;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_failed(NULL, 0) || !ctx->pipeline)
		return;

	memset(&pc, 0, sizeof(pc));
	pc.far_distance = ctx->params->far_distance;
	pc.metres = ctx->params->metres;
	pc.speed = ctx->params->speed;
	pc.bounces = ctx->params->bounces;
	pc.air0 = ctx->params->air[0];
	pc.air1 = ctx->params->air[1];
	pc.air2 = ctx->params->air[2];
	pc.quick_rays = ctx->params->quick_rays;
	pc.full_rays = ctx->params->full_rays;
	pc.batch_offset = ctx->batch_offset;
	pc.batch_count = ctx->batch_count;

	cmd = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	if (!cmd)
		return;
	ctx->cmd_bind_pipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipeline);
	ctx->cmd_bind_desc_sets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipe_layout, 0, 1, &ctx->desc_set, 0, NULL);
	ctx->cmd_push_constants(cmd, ctx->pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
	ctx->cmd_dispatch(cmd, ctx->batch_count, 1, 1);

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	ctx->cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);

	xgpu_vulkan_outside_end(cmd);
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	ctx->step_ok = 1;
}

static void acoustic_teardown_cb(void *argument)
{
	struct acoustic_vk_ctx *ctx = (struct acoustic_vk_ctx *)argument;

	acoustic_destroy_all(ctx);
}

int xgpu_vulkan_acoustic_bake(
	const struct acoustic_gpu_triangle *triangles, uint32_t tri_count,
	const struct acoustic_gpu_spot *spots, uint32_t spot_count,
	const struct acoustic_gpu_params *params,
	struct acoustic_gpu_room *rooms_out,
	unsigned char *status_out,
	const volatile int *stop_flag)
{
	const char *env = getenv("HALO_ACOUSTIC_GPU_BAKE");
	struct xgpu_vulkan_capabilities caps;
	struct xgpu_vulkan_fsr_device dev;
	struct acoustic_vk_ctx ctx;
	float *verts = NULL;
	struct acoustic_tri_meta *meta = NULL;
	uint32_t i, solid_count = 0, s = 0, offset;
	double started_ms;
	int aborted = 0;

	if (env && atoi(env) == 0)
		return 0;
	if (!triangles || !tri_count || !spots || !spot_count || !params || !rooms_out || !status_out)
		return 0;
	if (!params->bounces || !params->full_rays ||
		params->far_distance <= 0.0f || params->metres <= 0.0f || params->speed <= 0.0f)
		return 0;
	if (stop_flag && __atomic_load_n(stop_flag, __ATOMIC_ACQUIRE))
		return 0;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_failed(NULL, 0))
		return 0;
	memset(&caps, 0, sizeof(caps));
	xgpu_vulkan_capabilities(&caps);
	if (!caps.ray_queries)
		return 0;
	memset(&dev, 0, sizeof(dev));
	xgpu_vulkan_lt2_device(&dev);
	if (!dev.device || !dev.get_device_proc_addr)
		return 0;

	started_ms = acoustic_now_ms();

	/* Ensure the compute pipeline is compiled & cached on this worker thread
	before touching the render thread. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.device = dev.device;
	if (!acoustic_pipe_ensure(&dev, &ctx.desc_layout, &ctx.pipe_layout, &ctx.pipeline, &ctx.pipeline_built))
		return 0;
	if (stop_flag && __atomic_load_n(stop_flag, __ATOMIC_ACQUIRE))
		return 0;

	/* Count solid triangles (skip ACOUSTIC_OPEN). */
	for (i = 0; i < tri_count; i++)
	{
		if (triangles[i].material < ACOUSTIC_GPU_OPEN_MATERIAL)
			solid_count++;
	}
	if (!solid_count)
		return 0;

	verts = (float *)malloc((size_t)solid_count * 9u * sizeof(float));
	meta = (struct acoustic_tri_meta *)malloc((size_t)solid_count * sizeof(*meta));
	if (!verts || !meta)
	{
		free(verts);
		free(meta);
		return 0;
	}

	for (i = 0; i < tri_count; i++)
	{
		const struct acoustic_gpu_triangle *t = &triangles[i];
		float abx, aby, abz, acx, acy, acz, gx, gy, gz, nx, ny, nz, nlen;
		float *dst;

		if (t->material >= ACOUSTIC_GPU_OPEN_MATERIAL)
			continue;
		abx = t->b[0] - t->a[0];
		aby = t->b[1] - t->a[1];
		abz = t->b[2] - t->a[2];
		acx = t->c[0] - t->a[0];
		acy = t->c[1] - t->a[1];
		acz = t->c[2] - t->a[2];
		gx = aby * acz - abz * acy;
		gy = abz * acx - abx * acz;
		gz = abx * acy - aby * acx;
		nx = t->normal[0];
		ny = t->normal[1];
		nz = t->normal[2];
		nlen = sqrtf(nx * nx + ny * ny + nz * nz);
		if (nlen > 1.0e-6f)
		{
			nx /= nlen;
			ny /= nlen;
			nz /= nlen;
		}
		dst = verts + (size_t)s * 9u;
		dst[0] = t->a[0]; dst[1] = t->a[1]; dst[2] = t->a[2];
		/* Keep geometric cross(v1-v0, v2-v0) aligned with +normal so CCW culling matches acoustic.c. */
		if (gx * nx + gy * ny + gz * nz < 0.0f)
		{
			dst[3] = t->c[0]; dst[4] = t->c[1]; dst[5] = t->c[2];
			dst[6] = t->b[0]; dst[7] = t->b[1]; dst[8] = t->b[2];
		}
		else
		{
			dst[3] = t->b[0]; dst[4] = t->b[1]; dst[5] = t->b[2];
			dst[6] = t->c[0]; dst[7] = t->c[1]; dst[8] = t->c[2];
		}
		meta[s].nx = nx;
		meta[s].ny = ny;
		meta[s].nz = nz;
		meta[s].material = t->material;
		s++;
	}

	ctx.verts = verts;
	ctx.meta = meta;
	ctx.solid_count = solid_count;
	ctx.batch_cap = spot_count < ACOUSTIC_GPU_BATCH ? spot_count : ACOUSTIC_GPU_BATCH;
	ctx.params = params;

	host_render_stream_call(acoustic_setup_cb, &ctx);
	free(verts);
	free(meta);
	ctx.verts = NULL;
	ctx.meta = NULL;
	if (!ctx.step_ok)
		return 0;

	for (offset = 0; offset < spot_count; offset += ACOUSTIC_GPU_BATCH)
	{
		uint32_t count = spot_count - offset;
		const uint32_t *gpu_status;
		uint32_t k;

		if (stop_flag && __atomic_load_n(stop_flag, __ATOMIC_ACQUIRE))
		{
			aborted = 1;
			break;
		}
		if (count > ACOUSTIC_GPU_BATCH)
			count = ACOUSTIC_GPU_BATCH;
		memcpy(ctx.spots_buf.mapped, spots + offset, (size_t)count * sizeof(struct acoustic_gpu_spot));
		ctx.batch_offset = offset;
		ctx.batch_count = count;
		ctx.step_ok = 0;
		host_render_stream_call(acoustic_batch_cb, &ctx);
		if (!ctx.step_ok)
		{
			aborted = 1;
			break;
		}
		memcpy(rooms_out + offset, ctx.rooms_buf.mapped, (size_t)count * sizeof(struct acoustic_gpu_room));
		gpu_status = (const uint32_t *)ctx.status_buf.mapped;
		for (k = 0; k < count; k++)
			status_out[offset + k] = (unsigned char)gpu_status[k];
	}

	host_render_stream_call(acoustic_teardown_cb, &ctx);

	if (!aborted)
	{
		host_logf(HOST_LOG_INFO, "vulkan: acoustic GPU bake: %u probes (%u tris, quick=%u full=%u bounces=%u) in %.1f ms",
			spot_count, solid_count, params->quick_rays, params->full_rays, params->bounces,
			acoustic_now_ms() - started_ms);
	}
	return aborted ? 0 : 1;
}
