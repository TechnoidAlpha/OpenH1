/*
XGPU_VULKAN.C

The Vulkan backend's core (xgpu_vulkan.h): the device and its memory, the
resources the command stream's draws need, and the commands that draw them.

Recording: the work of a submission is two command buffers, submitted
together. The second (main) has the draws, the clears and what is ordered
between them; the first (early) has the uploads into images and buffers that
no work recorded so far in this submission has used, which can then be done
before all of it, without ending a pass for them. A barrier begins the early
work (after everything submitted before it) and ends it (before everything
after it).

Every image is made in the GENERAL layout and stays in it, sampled, drawn
into and copied; the barrier at the end of each pass and after each copy
makes what it wrote visible to everything after it.

Submissions are numbered by a timeline semaphore. What a submission uses
(its command buffers and descriptor pool, its bytes of the upload ring, the
images and buffers let go of while it was recorded) is reused or freed once
the GPU has passed its number. A frame's visibility tests are read from its
query pool once its last submission is done.

display.hdr (docs/hdr.md). A draw that blends in its shader (its pipeline's
color_read) reads the colour attachment where it draws, as input
attachment 0 of a third descriptor set (VK_KHR_dynamic_rendering_local_read:
the attachment stays in the GENERAL layout, which local reads allow, and is
the input of the same index by default). Its reads see the draws before it
through a framebuffer-local barrier before it, or, where the device orders
attachment reads in rasterization order
(VK_EXT_rasterization_order_attachment_access), with no barrier, its own
overlapping triangles in order too. Where the device has the fragment
shader interlock instead (VK_EXT_fragment_shader_interlock), a draw that
writes no depth (its pipeline's color_store) reads and writes the
attachment as a storage image of the same set, its own triangles ordered by
the interlock, a run of them after a barrier and with one after it, its
pipeline writing no colour; the targets it writes are uncompressed where
the device can say so (VK_EXT_image_compression_control). Where the
frames are HDR and the window's display shows HDR, the swapchain is HDR
(VK_EXT_swapchain_colorspace: scRGB's half floats in extended linear
sRGB, or HDR10's PQ in BT.2020's primaries) and the frame is encoded for it
(the options' encode) before it is letterboxed into it as an SDR frame is;
the swapchain is made again as that changes. An SDR swapchain's frame is curved by display.gamma (the
options' gamma) first, where the setting is not 1.
*/

#define XGPU_VULKAN_RAW_VKCMD
#include "xgpu_vulkan_internal.h"

/* ---------- the functions (loaded at run time) */

#define DEFINE_PFN(name) XGPU_VK_HIDDEN PFN_##name name;
GLOBAL_FUNCTIONS(DEFINE_PFN)
INSTANCE_FUNCTIONS(DEFINE_PFN)
SURFACE_FUNCTIONS(DEFINE_PFN)
DEBUG_FUNCTIONS(DEFINE_PFN)
DEVICE_FUNCTIONS(DEFINE_PFN)
SWAPCHAIN_FUNCTIONS(DEFINE_PFN)
#undef DEFINE_PFN
XGPU_VK_HIDDEN PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
XGPU_VK_HIDDEN PFN_vkSetHdrMetadataEXT vkSetHdrMetadataEXT;
#ifdef VK_NV_low_latency2
XGPU_VK_HIDDEN PFN_vkSetLatencySleepModeNV vkSetLatencySleepModeNV;
XGPU_VK_HIDDEN PFN_vkLatencySleepNV vkLatencySleepNV;
XGPU_VK_HIDDEN PFN_vkSetLatencyMarkerNV vkSetLatencyMarkerNV;
#endif
#ifdef VK_EXT_external_memory_host
XGPU_VK_HIDDEN PFN_vkGetMemoryHostPointerPropertiesEXT vkGetMemoryHostPointerPropertiesEXT;
#endif
#ifdef VK_EXT_conditional_rendering
XGPU_VK_HIDDEN PFN_vkCmdBeginConditionalRenderingEXT vkCmdBeginConditionalRenderingEXT;
XGPU_VK_HIDDEN PFN_vkCmdEndConditionalRenderingEXT vkCmdEndConditionalRenderingEXT;
#endif
XGPU_VK_HIDDEN PFN_vkGetImageMemoryRequirements2 vkGetImageMemoryRequirements2_fn;

XGPU_VK_HIDDEN struct vk_state vk;

/* ---------- the driver's calls watched (xgpu_vulkan_calls_watch: the
replay's cost, port/tools/replay): while a thread watches, each call it
makes of these (by the pointers above) is counted and timed, by its kind,
into the watcher's counters; the pointers are the watched functions' only
while some thread watches, and each passes a call of another thread on
untimed */

static uint64_t *calls_ticks, *calls_counts;
static uint64_t (*calls_clock)(void);
static _Thread_local int calls_watching;
static int calls_installed;

const char *const xgpu_vulkan_call_kind_names[XGPU_VULKAN_CALL_KINDS] =
{
	"bind_pipeline", "bind_descriptors", "update_descriptors", "allocate_descriptors", "push_constants",
	"bind_buffers", "dynamic_state", "draw", "clear", "begin_commands", "end_commands", "execute_commands",
	"rendering", "barrier", "copy", "query", "submit", "wait", "create",
};

/* (the watched call's time and count added, the total's in the last) */
#define CALL_COUNTED(kind, start) \
	do \
	{ \
		uint64_t elapsed = calls_clock() - (start); \
		calls_ticks[kind] += elapsed; \
		calls_ticks[XGPU_VULKAN_CALL_KINDS] += elapsed; \
		calls_counts[kind]++; \
		calls_counts[XGPU_VULKAN_CALL_KINDS]++; \
	} while (0)

#define WATCHED_VOID(kind, name, parameters, arguments) \
	static PFN_##name name##_unwatched; \
	static VKAPI_ATTR void VKAPI_CALL name##_watched parameters \
	{ \
		uint64_t start; \
		if (!calls_watching) \
		{ \
			name##_unwatched arguments; \
			return; \
		} \
		start = calls_clock(); \
		name##_unwatched arguments; \
		CALL_COUNTED(XGPU_VULKAN_CALL_##kind, start); \
	}
#define WATCHED_RESULT(kind, name, parameters, arguments) \
	static PFN_##name name##_unwatched; \
	static VKAPI_ATTR VkResult VKAPI_CALL name##_watched parameters \
	{ \
		uint64_t start; \
		VkResult result; \
		if (!calls_watching) \
			return name##_unwatched arguments; \
		start = calls_clock(); \
		result = name##_unwatched arguments; \
		CALL_COUNTED(XGPU_VULKAN_CALL_##kind, start); \
		return result; \
	}

WATCHED_VOID(BIND_PIPELINE, vkCmdBindPipeline, (VkCommandBuffer a, VkPipelineBindPoint b, VkPipeline c),
	(a, b, c))
WATCHED_VOID(BIND_DESCRIPTORS, vkCmdBindDescriptorSets, (VkCommandBuffer a, VkPipelineBindPoint b, VkPipelineLayout c, uint32_t d, uint32_t e, const VkDescriptorSet *f, uint32_t g, const uint32_t *h),
	(a, b, c, d, e, f, g, h))
WATCHED_VOID(BIND_DESCRIPTORS, vkCmdPushDescriptorSetKHR, (VkCommandBuffer a, VkPipelineBindPoint b, VkPipelineLayout c, uint32_t d, uint32_t e, const VkWriteDescriptorSet *f),
	(a, b, c, d, e, f))
WATCHED_VOID(UPDATE_DESCRIPTORS, vkUpdateDescriptorSets, (VkDevice a, uint32_t b, const VkWriteDescriptorSet *c, uint32_t d, const VkCopyDescriptorSet *e),
	(a, b, c, d, e))
WATCHED_RESULT(ALLOCATE_DESCRIPTORS, vkAllocateDescriptorSets, (VkDevice a, const VkDescriptorSetAllocateInfo *b, VkDescriptorSet *c),
	(a, b, c))
WATCHED_RESULT(ALLOCATE_DESCRIPTORS, vkResetDescriptorPool, (VkDevice a, VkDescriptorPool b, VkDescriptorPoolResetFlags c),
	(a, b, c))
WATCHED_VOID(PUSH_CONSTANTS, vkCmdPushConstants, (VkCommandBuffer a, VkPipelineLayout b, VkShaderStageFlags c, uint32_t d, uint32_t e, const void *f),
	(a, b, c, d, e, f))
WATCHED_VOID(BIND_BUFFERS, vkCmdBindVertexBuffers, (VkCommandBuffer a, uint32_t b, uint32_t c, const VkBuffer *d, const VkDeviceSize *e),
	(a, b, c, d, e))
WATCHED_VOID(BIND_BUFFERS, vkCmdBindIndexBuffer, (VkCommandBuffer a, VkBuffer b, VkDeviceSize c, VkIndexType d),
	(a, b, c, d))
WATCHED_VOID(DYNAMIC_STATE, vkCmdSetViewport, (VkCommandBuffer a, uint32_t b, uint32_t c, const VkViewport *d),
	(a, b, c, d))
WATCHED_VOID(DYNAMIC_STATE, vkCmdSetScissor, (VkCommandBuffer a, uint32_t b, uint32_t c, const VkRect2D *d),
	(a, b, c, d))
WATCHED_VOID(DYNAMIC_STATE, vkCmdSetDepthBias, (VkCommandBuffer a, float b, float c, float d),
	(a, b, c, d))
WATCHED_VOID(DYNAMIC_STATE, vkCmdSetBlendConstants, (VkCommandBuffer a, const float b[4]),
	(a, b))
WATCHED_VOID(DYNAMIC_STATE, vkCmdSetStencilReference, (VkCommandBuffer a, VkStencilFaceFlags b, uint32_t c),
	(a, b, c))
WATCHED_VOID(DYNAMIC_STATE, vkCmdSetPrimitiveTopology, (VkCommandBuffer a, VkPrimitiveTopology b),
	(a, b))
WATCHED_VOID(DRAW, vkCmdDraw, (VkCommandBuffer a, uint32_t b, uint32_t c, uint32_t d, uint32_t e),
	(a, b, c, d, e))
WATCHED_VOID(DRAW, vkCmdDrawIndexed, (VkCommandBuffer a, uint32_t b, uint32_t c, uint32_t d, int32_t e, uint32_t f),
	(a, b, c, d, e, f))
WATCHED_VOID(DRAW, vkCmdDispatch, (VkCommandBuffer a, uint32_t b, uint32_t c, uint32_t d),
	(a, b, c, d))
WATCHED_VOID(CLEAR, vkCmdClearAttachments, (VkCommandBuffer a, uint32_t b, const VkClearAttachment *c, uint32_t d, const VkClearRect *e),
	(a, b, c, d, e))
WATCHED_VOID(CLEAR, vkCmdClearColorImage, (VkCommandBuffer a, VkImage b, VkImageLayout c, const VkClearColorValue *d, uint32_t e, const VkImageSubresourceRange *f),
	(a, b, c, d, e, f))
WATCHED_VOID(CLEAR, vkCmdClearDepthStencilImage, (VkCommandBuffer a, VkImage b, VkImageLayout c, const VkClearDepthStencilValue *d, uint32_t e, const VkImageSubresourceRange *f),
	(a, b, c, d, e, f))
WATCHED_RESULT(BEGIN_COMMANDS, vkBeginCommandBuffer, (VkCommandBuffer a, const VkCommandBufferBeginInfo *b),
	(a, b))
WATCHED_RESULT(END_COMMANDS, vkEndCommandBuffer, (VkCommandBuffer a),
	(a))
WATCHED_VOID(EXECUTE_COMMANDS, vkCmdExecuteCommands, (VkCommandBuffer a, uint32_t b, const VkCommandBuffer *c),
	(a, b, c))
WATCHED_VOID(RENDERING, vkCmdBeginRendering, (VkCommandBuffer a, const VkRenderingInfo *b),
	(a, b))
WATCHED_VOID(RENDERING, vkCmdEndRendering, (VkCommandBuffer a),
	(a))
WATCHED_VOID(BARRIER, vkCmdPipelineBarrier, (VkCommandBuffer a, VkPipelineStageFlags b, VkPipelineStageFlags c, VkDependencyFlags d, uint32_t e, const VkMemoryBarrier *f, uint32_t g, const VkBufferMemoryBarrier *h, uint32_t i, const VkImageMemoryBarrier *j),
	(a, b, c, d, e, f, g, h, i, j))
WATCHED_VOID(COPY, vkCmdCopyBuffer, (VkCommandBuffer a, VkBuffer b, VkBuffer c, uint32_t d, const VkBufferCopy *e),
	(a, b, c, d, e))
WATCHED_VOID(COPY, vkCmdCopyBufferToImage, (VkCommandBuffer a, VkBuffer b, VkImage c, VkImageLayout d, uint32_t e, const VkBufferImageCopy *f),
	(a, b, c, d, e, f))
WATCHED_VOID(COPY, vkCmdCopyImageToBuffer, (VkCommandBuffer a, VkImage b, VkImageLayout c, VkBuffer d, uint32_t e, const VkBufferImageCopy *f),
	(a, b, c, d, e, f))
WATCHED_VOID(COPY, vkCmdCopyImage, (VkCommandBuffer a, VkImage b, VkImageLayout c, VkImage d, VkImageLayout e, uint32_t f, const VkImageCopy *g),
	(a, b, c, d, e, f, g))
WATCHED_VOID(COPY, vkCmdBlitImage, (VkCommandBuffer a, VkImage b, VkImageLayout c, VkImage d, VkImageLayout e, uint32_t f, const VkImageBlit *g, VkFilter h),
	(a, b, c, d, e, f, g, h))
WATCHED_VOID(COPY, vkCmdResolveImage, (VkCommandBuffer a, VkImage b, VkImageLayout c, VkImage d, VkImageLayout e, uint32_t f, const VkImageResolve *g),
	(a, b, c, d, e, f, g))
WATCHED_VOID(QUERY, vkCmdBeginQuery, (VkCommandBuffer a, VkQueryPool b, uint32_t c, VkQueryControlFlags d),
	(a, b, c, d))
WATCHED_VOID(QUERY, vkCmdEndQuery, (VkCommandBuffer a, VkQueryPool b, uint32_t c),
	(a, b, c))
WATCHED_VOID(QUERY, vkCmdCopyQueryPoolResults, (VkCommandBuffer a, VkQueryPool b, uint32_t c, uint32_t d, VkBuffer e, VkDeviceSize f, VkDeviceSize g, VkQueryResultFlags h),
	(a, b, c, d, e, f, g, h))
WATCHED_VOID(QUERY, vkCmdWriteTimestamp, (VkCommandBuffer a, VkPipelineStageFlagBits b, VkQueryPool c, uint32_t d),
	(a, b, c, d))
WATCHED_VOID(QUERY, vkResetQueryPool, (VkDevice a, VkQueryPool b, uint32_t c, uint32_t d),
	(a, b, c, d))
WATCHED_RESULT(QUERY, vkGetQueryPoolResults, (VkDevice a, VkQueryPool b, uint32_t c, uint32_t d, size_t e, void *f, VkDeviceSize g, VkQueryResultFlags h),
	(a, b, c, d, e, f, g, h))
WATCHED_RESULT(SUBMIT, vkQueueSubmit, (VkQueue a, uint32_t b, const VkSubmitInfo *c, VkFence d),
	(a, b, c, d))
WATCHED_RESULT(WAIT, vkWaitSemaphores, (VkDevice a, const VkSemaphoreWaitInfo *b, uint64_t c),
	(a, b, c))
WATCHED_RESULT(WAIT, vkGetSemaphoreCounterValue, (VkDevice a, VkSemaphore b, uint64_t *c),
	(a, b, c))
WATCHED_RESULT(WAIT, vkDeviceWaitIdle, (VkDevice a),
	(a))
WATCHED_RESULT(CREATE, vkCreateSampler, (VkDevice a, const VkSamplerCreateInfo *b, const VkAllocationCallbacks *c, VkSampler *d),
	(a, b, c, d))
WATCHED_RESULT(CREATE, vkCreateImageView, (VkDevice a, const VkImageViewCreateInfo *b, const VkAllocationCallbacks *c, VkImageView *d),
	(a, b, c, d))
WATCHED_RESULT(CREATE, vkCreateImage, (VkDevice a, const VkImageCreateInfo *b, const VkAllocationCallbacks *c, VkImage *d),
	(a, b, c, d))
WATCHED_RESULT(CREATE, vkCreateBuffer, (VkDevice a, const VkBufferCreateInfo *b, const VkAllocationCallbacks *c, VkBuffer *d),
	(a, b, c, d))
WATCHED_RESULT(CREATE, vkAllocateMemory, (VkDevice a, const VkMemoryAllocateInfo *b, const VkAllocationCallbacks *c, VkDeviceMemory *d),
	(a, b, c, d))
WATCHED_RESULT(CREATE, vkAllocateCommandBuffers, (VkDevice a, const VkCommandBufferAllocateInfo *b, VkCommandBuffer *c),
	(a, b, c))
WATCHED_RESULT(CREATE, vkResetCommandPool, (VkDevice a, VkCommandPool b, VkCommandPoolResetFlags c),
	(a, b, c))
WATCHED_RESULT(CREATE, vkCreateGraphicsPipelines, (VkDevice a, VkPipelineCache b, uint32_t c, const VkGraphicsPipelineCreateInfo *d, const VkAllocationCallbacks *e, VkPipeline *f),
	(a, b, c, d, e, f))
#undef WATCHED_VOID
#undef WATCHED_RESULT

#define WATCHED_FUNCTIONS(F) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushDescriptorSetKHR) F(vkUpdateDescriptorSets) F(vkAllocateDescriptorSets) \
	F(vkResetDescriptorPool) F(vkCmdPushConstants) F(vkCmdBindVertexBuffers) F(vkCmdBindIndexBuffer) \
	F(vkCmdSetViewport) F(vkCmdSetScissor) F(vkCmdSetDepthBias) F(vkCmdSetBlendConstants) \
	F(vkCmdSetStencilReference) F(vkCmdSetPrimitiveTopology) F(vkCmdDraw) F(vkCmdDrawIndexed) \
	F(vkCmdDispatch) F(vkCmdClearAttachments) F(vkCmdClearColorImage) F(vkCmdClearDepthStencilImage) \
	F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkCmdExecuteCommands) F(vkCmdBeginRendering) \
	F(vkCmdEndRendering) F(vkCmdPipelineBarrier) F(vkCmdCopyBuffer) F(vkCmdCopyBufferToImage) \
	F(vkCmdCopyImageToBuffer) F(vkCmdCopyImage) F(vkCmdBlitImage) F(vkCmdResolveImage) \
	F(vkCmdBeginQuery) F(vkCmdEndQuery) F(vkCmdCopyQueryPoolResults) F(vkCmdWriteTimestamp) F(vkResetQueryPool) \
	F(vkGetQueryPoolResults) F(vkQueueSubmit) F(vkWaitSemaphores) F(vkGetSemaphoreCounterValue) \
	F(vkDeviceWaitIdle) F(vkCreateSampler) F(vkCreateImageView) F(vkCreateImage) \
	F(vkCreateBuffer) F(vkAllocateMemory) F(vkAllocateCommandBuffers) F(vkResetCommandPool) \
	F(vkCreateGraphicsPipelines)

void xgpu_vulkan_calls_watch(uint64_t *ticks, uint64_t *counts, uint64_t (*clock)(void))
{
	if (ticks && counts && clock)
	{
		calls_ticks = ticks;
		calls_counts = counts;
		calls_clock = clock;
		if (!calls_installed)
		{
#define INSTALL(name) name##_unwatched = name; name = name##_watched;
			WATCHED_FUNCTIONS(INSTALL)
#undef INSTALL
			calls_installed = 1;
		}
		calls_watching = 1;
		return;
	}
	calls_watching = 0;
	if (calls_installed)
	{
#define UNINSTALL(name) name = name##_unwatched;
		WATCHED_FUNCTIONS(UNINSTALL)
#undef UNINSTALL
		calls_installed = 0;
	}
}

XGPU_VK_HIDDEN PFN_vkWaitSemaphores vk_wait_semaphores_raw(void)
{
	return calls_installed ? vkWaitSemaphores_unwatched : vkWaitSemaphores;
}

XGPU_VK_HIDDEN PFN_vkGetSemaphoreCounterValue vk_get_semaphore_counter_raw(void)
{
	return calls_installed ? vkGetSemaphoreCounterValue_unwatched : vkGetSemaphoreCounterValue;
}

/* ---------- HALO_VULKAN_SOFT_PASSES: a pass's draws kept as a list

With discards a pass's draws are recorded into a secondary command buffer,
which is all its rendering says of them when it is begun, at the
submission. A driver that decides a pass's early depth test as the draws
are recorded cannot there: Broadcom's v3dv (Mesa 26.2 and after) tests no
draw of a secondary command buffer early, where it does not know the
framebuffer's size, and every hidden pixel of the pass is shaded. So on
such a device the pass's commands are kept in a list of the backend's own,
which stands in for the command buffer (its address as the VkCommandBuffer:
soft_of), and are recorded into the main command buffer at the submission,
between the rendering's begin and end (pass_play): the same commands in the
same order, in a primary command buffer. The commands a pass records are
the ones below; each is the driver's when the command buffer is one of its
own. */

enum
{
	SOFT_BIND_PIPELINE = 1,
	SOFT_VIEWPORT,
	SOFT_SCISSOR,
	SOFT_DEPTH_BIAS,
	SOFT_BLEND_CONSTANTS,
	SOFT_STENCIL_REFERENCE,
	SOFT_TOPOLOGY,
	SOFT_VERTEX_BUFFERS,
	SOFT_INDEX_BUFFER,
	SOFT_DESCRIPTOR_SETS,
	SOFT_PUSH_DESCRIPTOR_SET,
	SOFT_PUSH_CONSTANTS,
	SOFT_DRAW,
	SOFT_DRAW_INDEXED,
	SOFT_CLEAR_ATTACHMENTS,
	SOFT_BEGIN_QUERY,
	SOFT_END_QUERY,
	SOFT_WRITE_TIMESTAMP,
	SOFT_BARRIER
};


/* the lists of a submission's passes (all played, and free again, at the
submission: segments_play) */
#define SOFT_MOST 4096
static struct soft_commands soft_pool[SOFT_MOST];
static uint32_t soft_used;

XGPU_VK_HIDDEN struct soft_commands *soft_of(VkCommandBuffer commands)
{
	uintptr_t at = (uintptr_t)commands - (uintptr_t)soft_pool;

	return at < sizeof(soft_pool) ? (struct soft_commands *)commands : NULL;
}

XGPU_VK_HIDDEN VkCommandBuffer soft_begin(void)
{
	struct soft_commands *soft;

	if (soft_used == SOFT_MOST)
		host_fatal("vulkan: too many passes in a submission");
	soft = &soft_pool[soft_used++];
	soft->used = 0;
	return (VkCommandBuffer)soft;
}


XGPU_VK_HIDDEN void soft_reset(void)
{
	soft_used = 0;
}
static void *soft_put(struct soft_commands *soft, uint32_t which, size_t bytes)
{
	size_t total = (2 * sizeof(uint32_t) + bytes + 7) & ~(size_t)7;
	uint32_t *header;

	if (soft->used + total > soft->size)
	{
		size_t size = soft->size ? soft->size * 2 : 16384;
		unsigned char *grown;

		while (soft->used + total > size)
			size *= 2;
		grown = realloc(soft->bytes, size);
		if (!grown)
			host_fatal("vulkan: no memory for a pass's commands");
		soft->bytes = grown;
		soft->size = size;
	}
	header = (uint32_t *)(soft->bytes + soft->used);
	header[0] = which;
	header[1] = (uint32_t)total;
	soft->used += total;
	return header + 2;
}

struct soft_bind_pipeline { VkPipeline pipeline; VkPipelineBindPoint point; };
struct soft_array { uint32_t first, count; };
struct soft_depth_bias { float constant, clamp, slope; };
struct soft_blend_constants { float constants[4]; };
struct soft_stencil_reference { VkStencilFaceFlags faces; uint32_t reference; };
struct soft_topology { VkPrimitiveTopology topology; };
struct soft_index_buffer { VkBuffer buffer; VkDeviceSize offset; VkIndexType type; };
struct soft_descriptor_sets { VkPipelineLayout layout; VkPipelineBindPoint point; uint32_t first, count, offsets; };
struct soft_push_descriptor_set { VkPipelineLayout layout; VkPipelineBindPoint point; VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES]; };
struct soft_push_constants { VkPipelineLayout layout; VkShaderStageFlags stages; uint32_t offset, size; };
struct soft_draw { uint32_t vertices, instances, first_vertex, first_instance; };
struct soft_draw_indexed { uint32_t indices, instances, first_index; int32_t vertex_offset; uint32_t first_instance; };
struct soft_clear_attachments { uint32_t attachments, rects; };
struct soft_query { VkQueryPool pool; uint32_t query; VkQueryControlFlags flags; };
struct soft_timestamp { VkQueryPool pool; VkPipelineStageFlagBits stage; uint32_t query; };
struct soft_barrier { VkPipelineStageFlags from, to; VkDependencyFlags dependency; uint32_t count; };

XGPU_VK_HIDDEN void soft_vkCmdBindPipeline(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipeline pipeline)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_bind_pipeline *record;

	if (!soft)
	{
		vkCmdBindPipeline(commands, point, pipeline);
		return;
	}
	record = soft_put(soft, SOFT_BIND_PIPELINE, sizeof(*record));
	record->pipeline = pipeline;
	record->point = point;
}

XGPU_VK_HIDDEN void soft_vkCmdSetViewport(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkViewport *viewports)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_array *record;

	if (!soft)
	{
		vkCmdSetViewport(commands, first, count, viewports);
		return;
	}
	record = soft_put(soft, SOFT_VIEWPORT, sizeof(*record) + count * sizeof(*viewports));
	record->first = first;
	record->count = count;
	memcpy(record + 1, viewports, count * sizeof(*viewports));
}

XGPU_VK_HIDDEN void soft_vkCmdSetScissor(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkRect2D *scissors)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_array *record;

	if (!soft)
	{
		vkCmdSetScissor(commands, first, count, scissors);
		return;
	}
	record = soft_put(soft, SOFT_SCISSOR, sizeof(*record) + count * sizeof(*scissors));
	record->first = first;
	record->count = count;
	memcpy(record + 1, scissors, count * sizeof(*scissors));
}

XGPU_VK_HIDDEN void soft_vkCmdSetDepthBias(VkCommandBuffer commands, float constant, float clamp, float slope)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_depth_bias *record;

	if (!soft)
	{
		vkCmdSetDepthBias(commands, constant, clamp, slope);
		return;
	}
	record = soft_put(soft, SOFT_DEPTH_BIAS, sizeof(*record));
	record->constant = constant;
	record->clamp = clamp;
	record->slope = slope;
}

XGPU_VK_HIDDEN void soft_vkCmdSetBlendConstants(VkCommandBuffer commands, const float constants[4])
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_blend_constants *record;

	if (!soft)
	{
		vkCmdSetBlendConstants(commands, constants);
		return;
	}
	record = soft_put(soft, SOFT_BLEND_CONSTANTS, sizeof(*record));
	memcpy(record->constants, constants, sizeof(record->constants));
}

XGPU_VK_HIDDEN void soft_vkCmdSetStencilReference(VkCommandBuffer commands, VkStencilFaceFlags faces, uint32_t reference)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_stencil_reference *record;

	if (!soft)
	{
		vkCmdSetStencilReference(commands, faces, reference);
		return;
	}
	record = soft_put(soft, SOFT_STENCIL_REFERENCE, sizeof(*record));
	record->faces = faces;
	record->reference = reference;
}

XGPU_VK_HIDDEN void soft_vkCmdSetPrimitiveTopology(VkCommandBuffer commands, VkPrimitiveTopology topology)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_topology *record;

	if (!soft)
	{
		vkCmdSetPrimitiveTopology(commands, topology);
		return;
	}
	record = soft_put(soft, SOFT_TOPOLOGY, sizeof(*record));
	record->topology = topology;
}

XGPU_VK_HIDDEN void soft_vkCmdBindVertexBuffers(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkBuffer *buffers,
	const VkDeviceSize *offsets)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_array *record;

	if (!soft)
	{
		vkCmdBindVertexBuffers(commands, first, count, buffers, offsets);
		return;
	}
	record = soft_put(soft, SOFT_VERTEX_BUFFERS, sizeof(*record) + count * (sizeof(*buffers) + sizeof(*offsets)));
	record->first = first;
	record->count = count;
	memcpy(record + 1, buffers, count * sizeof(*buffers));
	memcpy((unsigned char *)(record + 1) + count * sizeof(*buffers), offsets, count * sizeof(*offsets));
}

XGPU_VK_HIDDEN void soft_vkCmdBindIndexBuffer(VkCommandBuffer commands, VkBuffer buffer, VkDeviceSize offset, VkIndexType type)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_index_buffer *record;

	if (!soft)
	{
		vkCmdBindIndexBuffer(commands, buffer, offset, type);
		return;
	}
	record = soft_put(soft, SOFT_INDEX_BUFFER, sizeof(*record));
	record->buffer = buffer;
	record->offset = offset;
	record->type = type;
}

XGPU_VK_HIDDEN void soft_vkCmdBindDescriptorSets(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout,
	uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count, const uint32_t *offsets)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_descriptor_sets *record;

	if (!soft)
	{
		vkCmdBindDescriptorSets(commands, point, layout, first, count, sets, offset_count, offsets);
		return;
	}
	record = soft_put(soft, SOFT_DESCRIPTOR_SETS, sizeof(*record) + count * sizeof(*sets) + offset_count * sizeof(*offsets));
	record->layout = layout;
	record->point = point;
	record->first = first;
	record->count = count;
	record->offsets = offset_count;
	memcpy(record + 1, sets, count * sizeof(*sets));
	if (offset_count)
		memcpy((unsigned char *)(record + 1) + count * sizeof(*sets), offsets, offset_count * sizeof(*offsets));
}

/* (the four images of the textures' push set) */
XGPU_VK_HIDDEN void soft_vkCmdPushDescriptorSetKHR(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout,
	uint32_t set, uint32_t write_count, const VkWriteDescriptorSet *writes)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_push_descriptor_set *record;
	uint32_t index;

	if (!soft)
	{
		vkCmdPushDescriptorSetKHR(commands, point, layout, set, write_count, writes);
		return;
	}
	if (set != 1 || write_count != XGPU_VULKAN_TEXTURES)
		host_fatal("vulkan: a push descriptor set other than the textures");
	record = soft_put(soft, SOFT_PUSH_DESCRIPTOR_SET, sizeof(*record));
	record->layout = layout;
	record->point = point;
	for (index = 0; index < XGPU_VULKAN_TEXTURES; index++)
		record->images[index] = *writes[index].pImageInfo;
}

XGPU_VK_HIDDEN void soft_vkCmdPushConstants(VkCommandBuffer commands, VkPipelineLayout layout, VkShaderStageFlags stages,
	uint32_t offset, uint32_t size, const void *values)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_push_constants *record;

	if (!soft)
	{
		vkCmdPushConstants(commands, layout, stages, offset, size, values);
		return;
	}
	record = soft_put(soft, SOFT_PUSH_CONSTANTS, sizeof(*record) + size);
	record->layout = layout;
	record->stages = stages;
	record->offset = offset;
	record->size = size;
	memcpy(record + 1, values, size);
}

XGPU_VK_HIDDEN void soft_vkCmdDraw(VkCommandBuffer commands, uint32_t vertices, uint32_t instances, uint32_t first_vertex,
	uint32_t first_instance)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_draw *record;

	if (!soft)
	{
		vkCmdDraw(commands, vertices, instances, first_vertex, first_instance);
		return;
	}
	record = soft_put(soft, SOFT_DRAW, sizeof(*record));
	record->vertices = vertices;
	record->instances = instances;
	record->first_vertex = first_vertex;
	record->first_instance = first_instance;
}

XGPU_VK_HIDDEN void soft_vkCmdDrawIndexed(VkCommandBuffer commands, uint32_t indices, uint32_t instances, uint32_t first_index,
	int32_t vertex_offset, uint32_t first_instance)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_draw_indexed *record;

	if (!soft)
	{
		vkCmdDrawIndexed(commands, indices, instances, first_index, vertex_offset, first_instance);
		return;
	}
	record = soft_put(soft, SOFT_DRAW_INDEXED, sizeof(*record));
	record->indices = indices;
	record->instances = instances;
	record->first_index = first_index;
	record->vertex_offset = vertex_offset;
	record->first_instance = first_instance;
}

XGPU_VK_HIDDEN void soft_vkCmdClearAttachments(VkCommandBuffer commands, uint32_t attachment_count,
	const VkClearAttachment *attachments, uint32_t rect_count, const VkClearRect *rects)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_clear_attachments *record;

	if (!soft)
	{
		vkCmdClearAttachments(commands, attachment_count, attachments, rect_count, rects);
		return;
	}
	record = soft_put(soft, SOFT_CLEAR_ATTACHMENTS, sizeof(*record) + attachment_count * sizeof(*attachments) +
		rect_count * sizeof(*rects));
	record->attachments = attachment_count;
	record->rects = rect_count;
	memcpy(record + 1, attachments, attachment_count * sizeof(*attachments));
	memcpy((unsigned char *)(record + 1) + attachment_count * sizeof(*attachments), rects, rect_count * sizeof(*rects));
}

XGPU_VK_HIDDEN void soft_vkCmdBeginQuery(VkCommandBuffer commands, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_query *record;

	if (!soft)
	{
		vkCmdBeginQuery(commands, pool, query, flags);
		return;
	}
	record = soft_put(soft, SOFT_BEGIN_QUERY, sizeof(*record));
	record->pool = pool;
	record->query = query;
	record->flags = flags;
}

XGPU_VK_HIDDEN void soft_vkCmdEndQuery(VkCommandBuffer commands, VkQueryPool pool, uint32_t query)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_query *record;

	if (!soft)
	{
		vkCmdEndQuery(commands, pool, query);
		return;
	}
	record = soft_put(soft, SOFT_END_QUERY, sizeof(*record));
	record->pool = pool;
	record->query = query;
	record->flags = 0;
}

XGPU_VK_HIDDEN void soft_vkCmdWriteTimestamp(VkCommandBuffer commands, VkPipelineStageFlagBits stage, VkQueryPool pool,
	uint32_t query)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_timestamp *record;

	if (!soft)
	{
		vkCmdWriteTimestamp(commands, stage, pool, query);
		return;
	}
	record = soft_put(soft, SOFT_WRITE_TIMESTAMP, sizeof(*record));
	record->pool = pool;
	record->stage = stage;
	record->query = query;
}

/* (a pass's own barriers are of memory alone: color_stores_seen) */
XGPU_VK_HIDDEN void soft_vkCmdPipelineBarrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkPipelineStageFlags to,
	VkDependencyFlags dependency, uint32_t count, const VkMemoryBarrier *barriers, uint32_t buffer_count,
	const VkBufferMemoryBarrier *buffers, uint32_t image_count, const VkImageMemoryBarrier *images)
{
	struct soft_commands *soft = soft_of(commands);
	struct soft_barrier *record;

	if (!soft)
	{
		vkCmdPipelineBarrier(commands, from, to, dependency, count, barriers, buffer_count, buffers, image_count, images);
		return;
	}
	if (buffer_count || image_count)
		host_fatal("vulkan: a buffer's or an image's barrier in a pass's commands");
	record = soft_put(soft, SOFT_BARRIER, sizeof(*record) + count * sizeof(*barriers));
	record->from = from;
	record->to = to;
	record->dependency = dependency;
	record->count = count;
	memcpy(record + 1, barriers, count * sizeof(*barriers));
}

/* the list's commands recorded into a command buffer, in a rendering */
XGPU_VK_HIDDEN void soft_play(VkCommandBuffer commands, const struct soft_commands *soft)
{
	size_t at = 0;

	while (at < soft->used)
	{
		const uint32_t *header = (const uint32_t *)(soft->bytes + at);
		const void *body = header + 2;

		switch (header[0])
		{
		case SOFT_BIND_PIPELINE:
		{
			const struct soft_bind_pipeline *record = body;

			vkCmdBindPipeline(commands, record->point, record->pipeline);
			break;
		}
		case SOFT_VIEWPORT:
		{
			const struct soft_array *record = body;

			vkCmdSetViewport(commands, record->first, record->count, (const VkViewport *)(record + 1));
			break;
		}
		case SOFT_SCISSOR:
		{
			const struct soft_array *record = body;

			vkCmdSetScissor(commands, record->first, record->count, (const VkRect2D *)(record + 1));
			break;
		}
		case SOFT_DEPTH_BIAS:
		{
			const struct soft_depth_bias *record = body;

			vkCmdSetDepthBias(commands, record->constant, record->clamp, record->slope);
			break;
		}
		case SOFT_BLEND_CONSTANTS:
		{
			const struct soft_blend_constants *record = body;

			vkCmdSetBlendConstants(commands, record->constants);
			break;
		}
		case SOFT_STENCIL_REFERENCE:
		{
			const struct soft_stencil_reference *record = body;

			vkCmdSetStencilReference(commands, record->faces, record->reference);
			break;
		}
		case SOFT_TOPOLOGY:
		{
			const struct soft_topology *record = body;

			vkCmdSetPrimitiveTopology(commands, record->topology);
			break;
		}
		case SOFT_VERTEX_BUFFERS:
		{
			const struct soft_array *record = body;
			const VkBuffer *buffers = (const VkBuffer *)(record + 1);

			vkCmdBindVertexBuffers(commands, record->first, record->count, buffers,
				(const VkDeviceSize *)(buffers + record->count));
			break;
		}
		case SOFT_INDEX_BUFFER:
		{
			const struct soft_index_buffer *record = body;

			vkCmdBindIndexBuffer(commands, record->buffer, record->offset, record->type);
			break;
		}
		case SOFT_DESCRIPTOR_SETS:
		{
			const struct soft_descriptor_sets *record = body;
			const VkDescriptorSet *sets = (const VkDescriptorSet *)(record + 1);

			vkCmdBindDescriptorSets(commands, record->point, record->layout, record->first, record->count, sets,
				record->offsets, record->offsets ? (const uint32_t *)(sets + record->count) : NULL);
			break;
		}
		case SOFT_PUSH_DESCRIPTOR_SET:
		{
			const struct soft_push_descriptor_set *record = body;
			VkWriteDescriptorSet writes[XGPU_VULKAN_TEXTURES];
			uint32_t index;

			memset(writes, 0, sizeof(writes));
			for (index = 0; index < XGPU_VULKAN_TEXTURES; index++)
			{
				writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[index].dstBinding = index;
				writes[index].descriptorCount = 1;
				writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				writes[index].pImageInfo = &record->images[index];
			}
			vkCmdPushDescriptorSetKHR(commands, record->point, record->layout, 1, XGPU_VULKAN_TEXTURES, writes);
			break;
		}
		case SOFT_PUSH_CONSTANTS:
		{
			const struct soft_push_constants *record = body;

			vkCmdPushConstants(commands, record->layout, record->stages, record->offset, record->size, record + 1);
			break;
		}
		case SOFT_DRAW:
		{
			const struct soft_draw *record = body;

			vkCmdDraw(commands, record->vertices, record->instances, record->first_vertex, record->first_instance);
			break;
		}
		case SOFT_DRAW_INDEXED:
		{
			const struct soft_draw_indexed *record = body;

			vkCmdDrawIndexed(commands, record->indices, record->instances, record->first_index, record->vertex_offset,
				record->first_instance);
			break;
		}
		case SOFT_CLEAR_ATTACHMENTS:
		{
			const struct soft_clear_attachments *record = body;
			const VkClearAttachment *attachments = (const VkClearAttachment *)(record + 1);

			vkCmdClearAttachments(commands, record->attachments, attachments, record->rects,
				(const VkClearRect *)(attachments + record->attachments));
			break;
		}
		case SOFT_BEGIN_QUERY:
		{
			const struct soft_query *record = body;

			vkCmdBeginQuery(commands, record->pool, record->query, record->flags);
			break;
		}
		case SOFT_END_QUERY:
		{
			const struct soft_query *record = body;

			vkCmdEndQuery(commands, record->pool, record->query);
			break;
		}
		case SOFT_WRITE_TIMESTAMP:
		{
			const struct soft_timestamp *record = body;

			vkCmdWriteTimestamp(commands, record->stage, record->pool, record->query);
			break;
		}
		case SOFT_BARRIER:
		{
			const struct soft_barrier *record = body;

			vkCmdPipelineBarrier(commands, record->from, record->to, record->dependency, record->count,
				(const VkMemoryBarrier *)(record + 1), 0, NULL, 0, NULL);
			break;
		}
		}
		at += header[1];
	}
}


#undef XGPU_VULKAN_RAW_VKCMD
#include "xgpu_vulkan_internal.h"

/* ---------- logging */

XGPU_VK_HIDDEN const char *result_name(VkResult result)
{
	switch (result)
	{
	case VK_SUCCESS: return "VK_SUCCESS";
	case VK_NOT_READY: return "VK_NOT_READY";
	case VK_TIMEOUT: return "VK_TIMEOUT";
	case VK_INCOMPLETE: return "VK_INCOMPLETE";
	case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
	case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
	case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
	case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
	case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
	case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
	case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
	case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
	case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
	case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
	case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
	default: return "VkResult";
	}
}

/* a result checked: 1 if it succeeded, else logged (what failed) */
XGPU_VK_HIDDEN int check(VkResult result, const char *what)
{
	if (result >= 0)
		return 1;
	host_logf(HOST_LOG_ERROR, "vulkan: %s: %s (%d)", what, result_name(result), (int)result);
	if (result == VK_ERROR_DEVICE_LOST)
		host_fatal("vulkan: the device was lost");
	return 0;
}


XGPU_VK_HIDDEN double seconds_now(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}


/* A timestamp interval begins in the early buffer, before the frame's
uploads, once the work before it is done, and ends after the work of the
frame's first present (its last pass, encoding, frame generation and blit;
xgpu_vulkan_frame_end). The pair belongs to its final submission until that
submission completes. */
void xgpu_vulkan_gpu_time_begin(void)
{
	if (vk.capabilities.gpu_timestamps && !vk.gpu_time_failed && !vk.gpu_time_active)
		vk.gpu_time_armed = 1;
}

XGPU_VK_HIDDEN void gpu_time_start(void)
{
	uint32_t index;
	VkCommandBuffer commands;

	if (!vk.gpu_time_armed)
		return;
	/* Consume before early_commands reenters recording_begin. No query is
	issued during the runtime's frame wait, before actual render work. */
	vk.gpu_time_armed = 0;
	if (!vk.gpu_time_pool)
	{
		VkQueryPoolCreateInfo create;

		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		create.queryType = VK_QUERY_TYPE_TIMESTAMP;
		create.queryCount = GPU_TIME_FRAMES * 2;
		if (!check(vkCreateQueryPool(vk.device, &create, NULL, &vk.gpu_time_pool), "vkCreateQueryPool (GPU time)"))
		{
			vk.gpu_time_failed = 1;
			return;
		}
	}
	for (index = 0; index < GPU_TIME_FRAMES && vk.gpu_times[index].used; index++)
		;
	if (index == GPU_TIME_FRAMES)
		return;
	/* (a timestamp is no work the main commands wait for. At the bottom of
	the pipeline: written once the work submitted before it is done, not as
	the GPU's front end reaches it, which with frames queued one after
	another is before the frame before has finished, its tail then counted
	in this frame's time too) */
	commands = early_commands_begun();
	vkResetQueryPool(vk.device, vk.gpu_time_pool, index * 2, 2);
	vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, vk.gpu_time_pool, index * 2);
	vk.gpu_times[index].used = 1;
	vk.gpu_times[index].serial = 0;
	vk.gpu_time_current = index;
	vk.gpu_time_active = 1;
}

/* the interval ended in commands, after the work recorded into them */
XGPU_VK_HIDDEN void gpu_time_end_into(VkCommandBuffer commands)
{
	uint32_t index;

	if (!vk.gpu_time_active)
		return;
	index = vk.gpu_time_current;
	/* Outside the multiview rendering scope: one query, not one per view. */
	vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, vk.gpu_time_pool, index * 2 + 1);
	vk.gpu_times[index].serial = vk.serial;
	vk.gpu_times[index].tag = vk.gpu_time_tag;
	vk.gpu_time_active = 0;
}

void xgpu_vulkan_gpu_time_end(void)
{
	vk.gpu_time_armed = 0;
	if (vk.gpu_time_active)
		gpu_time_end_into(main_commands());
}

void xgpu_vulkan_gpu_time_tag(uint32_t tag, void (*listener)(uint32_t tag, uint64_t nanoseconds))
{
	vk.gpu_time_tag = tag;
	vk.gpu_frame_listener = listener;
}

int xgpu_vulkan_gpu_time_read(double *milliseconds)
{
	uint32_t tag;

	return xgpu_vulkan_gpu_time_read_tagged(milliseconds, &tag);
}

int xgpu_vulkan_gpu_time_read_tagged(double *milliseconds, uint32_t *tag)
{
	uint64_t done, oldest = UINT64_MAX, results[2][2], mask, elapsed;
	uint32_t index, found = GPU_TIME_FRAMES;
	VkResult result;

	if (!milliseconds || !vk.gpu_time_pool)
		return 0;
	done = completed_serial();
	for (index = 0; index < GPU_TIME_FRAMES; index++)
	{
		uint64_t serial = vk.gpu_times[index].serial;

		if (vk.gpu_times[index].used && serial && serial <= done && serial < oldest)
		{
			oldest = serial;
			found = index;
		}
	}
	if (found == GPU_TIME_FRAMES)
		return 0;
	result = vkGetQueryPoolResults(vk.device, vk.gpu_time_pool, found * 2, 2, sizeof(results), results,
		sizeof(results[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	if (result == VK_NOT_READY)
		return 0;
	if (!check(result, "vkGetQueryPoolResults (GPU time)"))
	{
		vk.gpu_times[found].used = 0;
		return 0;
	}
	if (!results[0][1] || !results[1][1])
		return 0;
	mask = vk.timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << vk.timestamp_bits) - 1;
	elapsed = (results[1][0] - results[0][0]) & mask;
	*milliseconds = (double)elapsed * (double)vk.properties.limits.timestampPeriod * 1e-6;
	*tag = vk.gpu_times[found].tag;
	kt_measured(vk.gpu_times[found].serial, *milliseconds);
	vk.gpu_times[found].used = 0;
	return 1;
}

void xgpu_vulkan_gpu_time_drain(void)
{
	double milliseconds;
	uint32_t tag;

	if (!vk.device || !vk.gpu_time_pool)
		return;
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	while (xgpu_vulkan_gpu_time_read_tagged(&milliseconds, &tag))
	{
		vk.statistics.gpu_milliseconds += milliseconds;
		vk.statistics.gpu_frames++;
		vk.gpu_nanoseconds += (uint64_t)(milliseconds * 1e6);
		if (tag && vk.gpu_frame_listener)
			vk.gpu_frame_listener(tag, (uint64_t)(milliseconds * 1e6));
	}
}

/* ---------- HALO_VULKAN_DRAW_TIMES (measuring)

Every Nth frame (the setting's number), a timestamp at the bottom of the
pipe after each draw: sorted by time, each gap is the draw's that ended it
(its kind, xgpu_vulkan_draw's kind), and from the last draw to the frame's
end the frame's other work's. Summed by the draws' display.ambient_occlusion
"world" kind and logged every 20 timed frames; with HALO_VULKAN_DRAW_TIMES_FILE,
each timed frame's draws written there one a line, to compare two runs'
draws one for one. A timestamp after every draw serializes them, so the
times are each draw's own, not its share of a frame's overlapped work. */

#define DRAW_TIMES_MAXIMUM 16384

static struct
{
	int every, pending;
	VkQueryPool pool;
	FILE *file;
	uint32_t used;
	uint64_t serial, frame;
	struct
	{
		uint8_t kind[4];
		uint32_t count;
	} draws[DRAW_TIMES_MAXIMUM];
	double kind_milliseconds[256], kind_draws[256], other_milliseconds, frames;
} draw_times;

XGPU_VK_HIDDEN void draw_times_create(void)
{
	const char *every = getenv("HALO_VULKAN_DRAW_TIMES"), *file = getenv("HALO_VULKAN_DRAW_TIMES_FILE");
	VkQueryPoolCreateInfo create;

	draw_times.every = every ? atoi(every) : 0;
	if (draw_times.every <= 0 || !vk.capabilities.gpu_timestamps)
	{
		draw_times.every = 0;
		return;
	}
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	create.queryType = VK_QUERY_TYPE_TIMESTAMP;
	create.queryCount = DRAW_TIMES_MAXIMUM;
	if (!check(vkCreateQueryPool(vk.device, &create, NULL, &draw_times.pool), "vkCreateQueryPool (draw times)"))
	{
		draw_times.every = 0;
		return;
	}
	if (file && *file)
		draw_times.file = fopen(file, "w");
}

/* after a draw recorded into commands: its timestamp (the frame's first
draw: a timestamp before it, too) */
XGPU_VK_HIDDEN void draw_times_draw(VkCommandBuffer commands, const struct xgpu_vulkan_draw *draw, int after)
{
	if (!draw_times.every || draw_times.pending)
		return;
	if (!after)
	{
		if (draw_times.used || vk.frame % (uint64_t)draw_times.every)
			return;
		vkResetQueryPool(vk.device, draw_times.pool, 0, DRAW_TIMES_MAXIMUM);
		vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, draw_times.pool, 0);
		memset(&draw_times.draws[0], 0, sizeof(draw_times.draws[0]));
		draw_times.used = 1;
		draw_times.frame = vk.frame;
		return;
	}
	if (!draw_times.used || draw_times.frame != vk.frame || draw_times.used >= DRAW_TIMES_MAXIMUM - 1)
		return;
	vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, draw_times.pool, draw_times.used);
	memcpy(draw_times.draws[draw_times.used].kind, draw->kind, 4);
	draw_times.draws[draw_times.used].count = draw->count;
	draw_times.used++;
}

/* the timed frame's end, in its last submission's commands */
XGPU_VK_HIDDEN void draw_times_frame_end(void)
{
	if (!draw_times.used || draw_times.pending || draw_times.frame != vk.frame)
		return;
	vkCmdWriteTimestamp(main_commands(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, draw_times.pool, draw_times.used);
	memset(&draw_times.draws[draw_times.used], 0, sizeof(draw_times.draws[0]));
	draw_times.used++;
	draw_times.pending = 1;
}

XGPU_VK_HIDDEN void draw_times_serial(uint64_t serial)
{
	if (draw_times.pending && !draw_times.serial)
		draw_times.serial = serial;
}

static int draw_times_order(const void *a, const void *b)
{
	const uint64_t *x = a, *y = b;

	return x[0] < y[0] ? -1 : x[0] > y[0];
}

/* the timed frame's times, once its submission is done */
XGPU_VK_HIDDEN void draw_times_collect(void)
{
	static uint64_t times[DRAW_TIMES_MAXIMUM][2], sorted[DRAW_TIMES_MAXIMUM][2];
	uint32_t index, last;
	VkResult result;

	if (!draw_times.pending || !draw_times.serial || draw_times.serial > completed_serial())
		return;
	result = vkGetQueryPoolResults(vk.device, draw_times.pool, 0, draw_times.used, sizeof(times[0]) * draw_times.used,
		times, sizeof(times[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	if (result == VK_NOT_READY)
		return;
	last = draw_times.used - 1;
	for (index = 0; index < draw_times.used; index++)
	{
		sorted[index][0] = times[index][0];
		sorted[index][1] = index;
	}
	qsort(sorted, draw_times.used, sizeof(sorted[0]), draw_times_order);
	if (draw_times.file)
		fprintf(draw_times.file, "frame %llu draws %u\n", (unsigned long long)draw_times.frame, draw_times.used - 2);
	for (index = 1; result == VK_SUCCESS && index < draw_times.used; index++)
	{
		uint32_t which = (uint32_t)sorted[index][1];
		double milliseconds = (double)(sorted[index][0] - sorted[index - 1][0]) *
			(double)vk.properties.limits.timestampPeriod * 1e-6;

		if (which == last)
		{
			draw_times.other_milliseconds += milliseconds;
			continue;
		}
		draw_times.kind_milliseconds[draw_times.draws[which].kind[0]] += milliseconds;
		draw_times.kind_draws[draw_times.draws[which].kind[0]]++;
		if (draw_times.file)
			fprintf(draw_times.file, "%u %.4f %02x %02x %02x %02x %u\n", which, milliseconds * 1000.0,
				draw_times.draws[which].kind[0], draw_times.draws[which].kind[1], draw_times.draws[which].kind[2],
				draw_times.draws[which].kind[3], draw_times.draws[which].count);
	}
	draw_times.frames++;
	draw_times.used = 0;
	draw_times.pending = 0;
	draw_times.serial = 0;
	if (draw_times.frames >= 20)
	{
		char line[2048];
		int length = 0;

		for (index = 0; index < 256; index++)
		{
			if (draw_times.kind_draws[index] && length < (int)sizeof(line) - 64)
				length += snprintf(line + length, sizeof(line) - (size_t)length, " ao%02x %.3f ms (%.0f)", index,
					draw_times.kind_milliseconds[index] / draw_times.frames,
					draw_times.kind_draws[index] / draw_times.frames);
		}
		host_logf(HOST_LOG_INFO, "vulkan: draw times a frame:%s; other %.3f ms", line,
			draw_times.other_milliseconds / draw_times.frames);
		if (draw_times.file)
			fflush(draw_times.file);
		memset(draw_times.kind_milliseconds, 0, sizeof(draw_times.kind_milliseconds));
		memset(draw_times.kind_draws, 0, sizeof(draw_times.kind_draws));
		draw_times.other_milliseconds = draw_times.frames = 0.0;
	}
}

/* ---------- each pass's GPU time (debug.pass_times)

Every host_pass_times frames, a timestamp at the start of each of the
frame's submissions and after each pass and each piece of work outside
passes, played into the main command buffer (segments_play); once the
frame is done, the time between each and the one before is its pass's,
summed by what the pass draws into (its size, samples and attachments).
On a tiler a pass's time is the time it took from its first draw to its
stores, the cost to find. Every 30 timed frames the sums are logged as
milliseconds a frame and shares of the timed frames' GPU time: the shares
hold whatever clock the GPU ran at, which a phone's governor changes.

A pass begun (and work outside passes recorded) while a setting's work is
being recorded is labeled by that setting instead (xgpu_vulkan_pass_owner:
"SMAA", "PANINI", ...), its passes summed as one. Each summary is also
logged by owner, the rest as OTHER, the most first, with the draws a frame,
on a line of its own ("vulkan: pass groups: ..."), which the performance
overlay reads from the host's recent lines (port/linux/game/perf_overlay.c,
debug.timings). Labels only: what is drawn is the same. */

#define PASS_TIMES_MAXIMUM 1024
#define PASS_TIMES_LABELS 64
#define PASS_TIMES_LABEL 96

static struct
{
	VkQueryPool pool;
	int pending;
	uint32_t used;
	uint64_t serial, frame;
	/* each timestamp's: 0 a submission's start, else the work before it */
	char labels[PASS_TIMES_MAXIMUM][PASS_TIMES_LABEL];
	struct
	{
		char label[PASS_TIMES_LABEL];
		double milliseconds, count;
	} sums[PASS_TIMES_LABELS];
	uint32_t sum_count;
	double frames;
	/* the statistics' counts at the summary before (the draws a frame) */
	uint32_t draws_before, frames_before;
} pass_times;

/* an owner's label (xgpu_vulkan_pass_owner's names are capitals and
spaces alone), not one that says what a pass draws into ("1920x1080
colour...", "aside ...", "outside passes") nor a category's, which carries
its size ("MODELS 1280x800": pass_times_label) */
static int pass_times_owned(const char *label)
{
	const char *at = label;

	while ((*at >= 'A' && *at <= 'Z') || *at == ' ')
		at++;
	return at != label && !*at;
}

void xgpu_vulkan_pass_owner(const char *owner)
{
	/* (without discards, on a timed frame: the pass, or the work outside
	passes, recorded so far timed as the owner's it was recorded under, and
	what comes after as the new one's, not all of it as the one's that owned
	it as it began) */
	if (host_pass_times && !vk.deferred && vk.recording && owner != vk.pass_owner && pass_times_due())
	{
		if (vk.pass_active)
		{
			pass_times_mark_segment(vk.slot->main, &vk.direct_pass, 0);
			vk.direct_pass.owner = owner;
		}
		else if (vk.direct_outside)
			direct_outside_mark();
	}
	/* (kept only while the passes are timed, by debug.pass_times,
	debug.kernel_times or for a caller: xgpu_vulkan_timing_*) */
	if (host_pass_times || timing_on() || kt_on() || !owner)
		vk.pass_owner = owner;
}

void xgpu_vulkan_pass_category(uint32_t category)
{
	uint32_t value = category < 255u ? category + 1 : 0;

	if (value == vk.pass_category)
		return;
	/* (without discards: the pass's draws so far timed as theirs, the
	pass going on under the new one) */
	if (host_pass_times && !vk.deferred && vk.pass_active && !vk.direct_pass.owner)
	{
		pass_times_mark_segment(vk.slot->main, &vk.direct_pass, 0);
		vk.direct_pass.category = value;
	}
	vk.pass_category = value;
}

/* the summary's sums by owner, the rest as OTHER, the most first, and the
draws a frame since the summary before: logged on a line of their own */
static void pass_times_groups_log(void)
{
	struct
	{
		char label[PASS_TIMES_LABEL];
		double milliseconds;
	} groups[PASS_TIMES_LABELS + 1], swap;
	uint32_t count = 0, sum, group, other;
	uint32_t draws = vk.statistics.draws, frames = vk.statistics.frames;
	char line[1024];
	int length;

	for (sum = 0; sum < pass_times.sum_count; sum++)
	{
		const char *label = pass_times_owned(pass_times.sums[sum].label) ? pass_times.sums[sum].label : "OTHER";

		for (group = 0; group < count && strcmp(groups[group].label, label); group++)
			;
		if (group == count)
		{
			snprintf(groups[count].label, sizeof(groups[count].label), "%s", label);
			groups[count++].milliseconds = 0.0;
		}
		groups[group].milliseconds += pass_times.sums[sum].milliseconds / pass_times.frames;
	}
	/* (the statistics' counts begin again when stream.statistics logs them) */
	if (draws < pass_times.draws_before || frames < pass_times.frames_before)
		pass_times.draws_before = pass_times.frames_before = 0;
	length = snprintf(line, sizeof(line), "vulkan: pass groups: draws %.0f",
		frames > pass_times.frames_before ?
		(double)(draws - pass_times.draws_before) / (double)(frames - pass_times.frames_before) : 0.0);
	pass_times.draws_before = draws;
	pass_times.frames_before = frames;
	for (group = 0; group < count && length < (int)sizeof(line) - PASS_TIMES_LABEL - 16; group++)
	{
		uint32_t most = group;

		for (other = group + 1; other < count; other++)
		{
			if (groups[other].milliseconds > groups[most].milliseconds)
				most = other;
		}
		swap = groups[group];
		groups[group] = groups[most];
		groups[most] = swap;
		length += snprintf(line + length, sizeof(line) - (size_t)length, "; %s %.3f", groups[group].label,
			groups[group].milliseconds);
	}
	host_logf(HOST_LOG_INFO, "%s", line);
}

XGPU_VK_HIDDEN void pass_times_create(void)
{
	VkQueryPoolCreateInfo create;

	if (host_pass_times <= 0 || !vk.capabilities.gpu_timestamps)
	{
		host_pass_times = 0;
		return;
	}
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	create.queryType = VK_QUERY_TYPE_TIMESTAMP;
	create.queryCount = PASS_TIMES_MAXIMUM;
	if (!check(vkCreateQueryPool(vk.device, &create, NULL, &pass_times.pool), "vkCreateQueryPool (pass times)"))
		host_pass_times = 0;
	else
		host_logf(HOST_LOG_INFO, "vulkan: each pass timed every %d frames (debug.pass_times)", host_pass_times);
}

/* debug.timings as it turns on and off (the front end's PASS_TIMES record,
from its first frame): the passes timed every frames frames from the next
frame on, or no more; never where debug.pass_times times them already (it
says how often, and stays). A frame being timed as it turns off is still
read back (pass_times_collect), its marks ended. */
void xgpu_vulkan_pass_times_follow(int frames)
{
	/* (host_pass_times is debug.timings', not debug.pass_times') */
	static int following;

#ifdef HALO_VR
	/* (as pass_times_create: the VR mode times no passes) */
	(void)frames;
	(void)following;
	return;
#else
	if (frames > 0 && !host_pass_times && vk.capabilities.gpu_timestamps)
	{
		if (!pass_times.pool)
		{
			VkQueryPoolCreateInfo create;

			memset(&create, 0, sizeof(create));
			create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
			create.queryType = VK_QUERY_TYPE_TIMESTAMP;
			create.queryCount = PASS_TIMES_MAXIMUM;
			if (!check(vkCreateQueryPool(vk.device, &create, NULL, &pass_times.pool), "vkCreateQueryPool (pass times)"))
			{
				pass_times.pool = VK_NULL_HANDLE;
				return;
			}
		}
		/* (a summary of these frames alone) */
		pass_times.sum_count = 0;
		pass_times.frames = 0.0;
		host_pass_times = frames;
		following = 1;
		host_logf(HOST_LOG_INFO, "vulkan: each pass timed every %d frames (debug.timings)", frames);
	}
	else if (frames <= 0 && following)
	{
		host_pass_times = 0;
		following = 0;
		/* (xgpu_vulkan_pass_owner keeps none while nothing is timed) */
		vk.pass_owner = NULL;
		host_logf(HOST_LOG_INFO, "vulkan: passes no longer timed (debug.timings)");
	}
#endif
}

/* whether a labelled pass_times_mark now would write a timestamp: only on a
timed frame whose start was marked, with room left (so a pass's label is
built only then: pass_times_mark_segment) */
XGPU_VK_HIDDEN int pass_times_due(void)
{
	return host_pass_times && !pass_times.pending && pass_times.used && pass_times.frame == vk.frame &&
		pass_times.used < PASS_TIMES_MAXIMUM;
}

/* a timestamp in the main command buffer, after the work label names (NULL:
a submission's start, which begins the frame's timing on a timed frame) */
XGPU_VK_HIDDEN void pass_times_mark(VkCommandBuffer main, const char *label)
{
	if (!host_pass_times || pass_times.pending)
		return;
	if (!label && !pass_times.used)
	{
		if (vk.frame % (uint64_t)host_pass_times)
			return;
		vkResetQueryPool(vk.device, pass_times.pool, 0, PASS_TIMES_MAXIMUM);
		pass_times.frame = vk.frame;
	}
	if (label && !pass_times_due())
		return;
	if (pass_times.frame != vk.frame || pass_times.used >= PASS_TIMES_MAXIMUM)
		return;
	vkCmdWriteTimestamp(main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pass_times.pool, pass_times.used);
	snprintf(pass_times.labels[pass_times.used], PASS_TIMES_LABEL, "%s", label ? label : "");
	pass_times.used++;
}

/* the game's renderer's categories (rasterizer.h's _rasterizer_profile_*,
then the port's own: halo_linux_source_fixups.h's HALO_TIMING_*), as
debug.pass_times labels the passes' draws by them */
static const char *const pass_times_categories[] =
{
	"CLEAR", "SKY", "MODELS", "LIGHTMAPS", "SHADOWS", "DIFFUSE LIGHTS", "LIGHT DECALS", "ALPHA-TESTED DECALS",
	"TEXTURES", "PRIMARY DECALS", "SECONDARY DECALS", "SPECULAR LIGHTS", "SPECULAR LIGHTMAPS", "REFLECTION MASKS",
	"MIRRORS", "REFLECTIONS", "TRANSPARENTS", "FOG", "SCREEN FOG", "WATER", "WATER DECALS", "DETAIL OBJECTS",
	"QUEUED TRANSPARENTS", "FLARE OCCLUSION", "FLARE QUERIES", "LENS FLARES", "SCREEN EFFECT", "HUD",
	"SCREEN FLASH",
	/* (the port's) */
	"SHADOW BLUR", "SKY LIGHT",
};

/* a pass's label: the setting that owns it, else the category of its draws
and what it draws into ("MODELS 1280x800"), else what it draws into */
XGPU_VK_HIDDEN const char *pass_times_label(const struct segment *segment, int aside)
{
	static char label[PASS_TIMES_LABEL];
	const struct xgpu_vulkan_image *image = segment->color.image ? segment->color.image : segment->depth.image;

	if (segment->owner)
		return segment->owner;
	if (segment->category)
	{
		uint32_t category = segment->category - 1;

		if (category < sizeof(pass_times_categories) / sizeof(pass_times_categories[0]))
			snprintf(label, sizeof(label), "%s %ux%u", pass_times_categories[category],
				segment->area.extent.width, segment->area.extent.height);
		else
			snprintf(label, sizeof(label), "CATEGORY %u %ux%u", category, segment->area.extent.width,
				segment->area.extent.height);
		return label;
	}
	snprintf(label, sizeof(label), "%s%ux%u%s%s%s, ended by %s", aside ? "aside " : "", segment->area.extent.width,
		segment->area.extent.height, segment->color.image ? " colour" : "", segment->depth.image ? " depth" : "",
		image && image->description.samples > 1 ? " msaa" : "", segment->ended_by ? segment->ended_by : "?");
	return label;
}

/* a timestamp after a pass, labelled by pass_times_label only when it will be
written (the label's formatting was every pass's cost with debug.pass_times off) */
XGPU_VK_HIDDEN void pass_times_mark_segment(VkCommandBuffer main, const struct segment *segment, int aside)
{
	if (pass_times_due())
		pass_times_mark(main, pass_times_label(segment, aside));
}

XGPU_VK_HIDDEN void pass_times_frame_end(void)
{
	if (pass_times.used && !pass_times.pending && pass_times.frame == vk.frame)
		pass_times.pending = 1;
}

XGPU_VK_HIDDEN void pass_times_serial(uint64_t serial)
{
	if (pass_times.pending && !pass_times.serial)
		pass_times.serial = serial;
}

XGPU_VK_HIDDEN void pass_times_collect(void)
{
	static uint64_t times[PASS_TIMES_MAXIMUM][2];
	uint64_t mask = vk.timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << vk.timestamp_bits) - 1;
	uint32_t index, sum;
	VkResult result;

	if (!pass_times.pending || !pass_times.serial || pass_times.serial > completed_serial())
		return;
	result = vkGetQueryPoolResults(vk.device, pass_times.pool, 0, pass_times.used, sizeof(times[0]) * pass_times.used,
		times, sizeof(times[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	if (result == VK_NOT_READY)
		return;
	for (index = 1; result == VK_SUCCESS && index < pass_times.used; index++)
	{
		double milliseconds;

		if (!pass_times.labels[index][0] || !times[index][1] || !times[index - 1][1])
			continue;
		milliseconds = (double)((times[index][0] - times[index - 1][0]) & mask) *
			(double)vk.properties.limits.timestampPeriod * 1e-6;
		for (sum = 0; sum < pass_times.sum_count; sum++)
		{
			if (!strcmp(pass_times.sums[sum].label, pass_times.labels[index]))
				break;
		}
		if (sum == pass_times.sum_count)
		{
			if (sum == PASS_TIMES_LABELS)
				continue;
			snprintf(pass_times.sums[sum].label, PASS_TIMES_LABEL, "%s", pass_times.labels[index]);
			pass_times.sums[sum].milliseconds = pass_times.sums[sum].count = 0.0;
			pass_times.sum_count++;
		}
		pass_times.sums[sum].milliseconds += milliseconds;
		pass_times.sums[sum].count++;
	}
	pass_times.frames++;
	pass_times.used = 0;
	pass_times.pending = 0;
	pass_times.serial = 0;
	if (pass_times.frames >= 30)
	{
		/* (a log line holds 1023 bytes: the sums go on in lines of their
		own, "vulkan: pass times, more") */
		char line[1024] = "";
		int length = 0, first = 1;
		double total = 0.0;

		for (sum = 0; sum < pass_times.sum_count; sum++)
			total += pass_times.sums[sum].milliseconds;
		/* (the largest first) */
		for (index = 0; index < pass_times.sum_count; index++)
		{
			if (length > (int)sizeof(line) - 2 * PASS_TIMES_LABEL - 96)
			{
				if (first)
					host_logf(HOST_LOG_INFO, "vulkan: pass times, %.3f ms a frame of %.0f frames%s",
						total / pass_times.frames, pass_times.frames, line);
				else
					host_logf(HOST_LOG_INFO, "vulkan: pass times, more%s", line);
				first = 0;
				length = 0;
				line[0] = 0;
			}

			uint32_t largest = index;

			for (sum = index + 1; sum < pass_times.sum_count; sum++)
			{
				if (pass_times.sums[sum].milliseconds > pass_times.sums[largest].milliseconds)
					largest = sum;
			}
			if (largest != index)
			{
				char swap[sizeof(pass_times.sums[0])];

				memcpy(swap, &pass_times.sums[index], sizeof(swap));
				memcpy(&pass_times.sums[index], &pass_times.sums[largest], sizeof(swap));
				memcpy(&pass_times.sums[largest], swap, sizeof(swap));
			}
			length += snprintf(line + length, sizeof(line) - (size_t)length, "; %s %.3f ms (%.0f%%, %.1f a frame)",
				pass_times.sums[index].label, pass_times.sums[index].milliseconds / pass_times.frames,
				total > 0.0 ? 100.0 * pass_times.sums[index].milliseconds / total : 0.0,
				pass_times.sums[index].count / pass_times.frames);
		}
		if (first)
			host_logf(HOST_LOG_INFO, "vulkan: pass times, %.3f ms a frame of %.0f frames%s", total / pass_times.frames,
				pass_times.frames, line);
		else if (length)
			host_logf(HOST_LOG_INFO, "vulkan: pass times, more%s", line);
		pass_times_groups_log();
		pass_times.sum_count = 0;
		pass_times.frames = 0.0;
	}
}

/* ---------- each kernel's GPU time (debug.kernel_times)

Every debug.kernel_times frames (HALO_KERNEL_TIMES; 0 never), a timestamp
wherever the work recorded into a command buffer changes what it is
(struct kt_key): a kernel launched (lt2's named by its source), a pass's draws of another kind or
category, a setting's work begun or ended, the ray-traced scene's builds;
and at each submission's start and end. A timestamp is written as the work
after it is recorded, not as what is recorded changes, so that nothing is
timed that has no work; it is labelled by the work recorded before it in its
command buffer, so that a piece of work is counted under what recorded it:
not, as debug.pass_times labels passes, under the setting that owned its
pass as the pass began. The timestamps are written in the order the work
is recorded, which is not the order it runs (with discards, a pass's draws
are played at the submission, after the passes put aside before it, and
the early commands run before the main ones begun before them): read back,
they are sorted by their times (xgpu_vulkan_kernel_times.c), and each one's
time since the one before it on the GPU is its label's. The time before a
submission's first is the GPU's between submissions.

The cost on a timed frame: a timestamp at the bottom of the pipeline at each
change (some hundreds a frame), which waits for all the work before it, so
that the work on either side of one no longer overlaps (each piece's time
is its own; the timed frame is slower by the overlap it had); and, as the
frame is recorded, a few comparisons a draw. On other frames, or off, a
test of a flag. A multiview pass's draws are one piece (a timestamp in it
would take a query a view; the VR mode times no frames at all). */

#define KT_QUERIES 8192

static struct
{
	int every, active, pending, full;
	VkQueryPool pool;
	/* the frame timed, its first submission and its last */
	uint64_t frame, first_serial, serial;
	uint32_t used;
	uint16_t labels[KT_QUERIES];
	uint8_t counted[KT_QUERIES];
	/* the work recorded last into the main command buffer (without
	discards; with them, each segment's) and into the early one */
	struct kt_key main_key, early_key;
	/* named work begun and not ended (xgpu_vulkan_work_timed), and the
	command buffer it is recorded into; work outside passes about to be
	named (outside_begin: not a piece of its own before its name) */
	const char *named;
	VkCommandBuffer named_commands;
	int naming;
	/* the timed frames' submissions (first, last), for their whole GPU
	time (xgpu_vulkan_gpu_time_read_tagged's, read after them) */
	uint64_t measured_first[4], measured_last[4];
	uint32_t measured_next;
} kt;

XGPU_VK_HIDDEN int kt_on(void)
{
	return kt.every > 0;
}

XGPU_VK_HIDDEN void kt_create(void)
{
	VkQueryPoolCreateInfo create;

	/* (config.toml's, or HALO_KERNEL_TIMES: read by the host,
	port/android/host/host_common.c) */
	kt.every = host_kernel_times;
	if (kt.every <= 0 || !vk.capabilities.gpu_timestamps)
	{
		kt.every = 0;
		return;
	}
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	create.queryType = VK_QUERY_TYPE_TIMESTAMP;
	create.queryCount = KT_QUERIES;
	if (!check(vkCreateQueryPool(vk.device, &create, NULL, &kt.pool), "vkCreateQueryPool (kernel times)"))
	{
		kt.every = 0;
		return;
	}
	host_logf(HOST_LOG_INFO, "vulkan: each kernel timed every %d frames (debug.kernel_times)", kt.every);
}

static void pq_frame_begin(void);
static void pq_pass_begin(VkCommandBuffer commands);
static void pq_named(VkCommandBuffer commands, const char *name, int after);
static void pq_submit_main(void);
static void pq_submit_early(void);
static void pq_frame_end(uint64_t serial);
static void pq_collect(void);

/* (a submission's recording begun: the frame timed from here, every
kt.every frames, once the last timed frame was read back) */
XGPU_VK_HIDDEN void kt_frame_begin(void)
{
	pq_frame_begin();
	if (!kt.every || kt.active || kt.pending || vk.frame % (uint64_t)kt.every)
		return;
	vkResetQueryPool(vk.device, kt.pool, 0, KT_QUERIES);
	kt.used = 0;
	kt.full = 0;
	kt.active = 1;
	kt.frame = vk.frame;
	kt.first_serial = vk.serial;
	kt.main_key.place = kt.early_key.place = KT_NONE;
	kt.named = NULL;
}

static void kt_mark(VkCommandBuffer commands, uint16_t label, int counted)
{
	if (kt.used >= KT_QUERIES)
	{
		kt.full = 1;
		return;
	}
	vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, kt.pool, kt.used);
	kt.labels[kt.used] = label;
	kt.counted[kt.used] = (uint8_t)counted;
	kt.used++;
}

static int kt_same_text(const char *a, const char *b)
{
	return a == b || (a && b && !strcmp(a, b));
}

static int kt_same(const struct kt_key *a, const struct kt_key *b)
{
	return a->place == b->place && a->category == b->category && a->integer == b->integer &&
		!memcmp(a->kind, b->kind, sizeof(a->kind)) && kt_same_text(a->owner, b->owner) &&
		kt_same_text(a->named, b->named);
}

/* the work's label: the setting that owns it first (xgpu_vulkan_pass_owner's
names, capitals), the game's own work as "game", named work by its name */
static uint16_t kt_label(const struct kt_key *key)
{
	char text[XGPU_VULKAN_KERNEL_LABEL], kind[16];
	const char *owner = key->owner;
	const char *category = key->category && key->category - 1 <
		sizeof(pass_times_categories) / sizeof(pass_times_categories[0]) ?
		pass_times_categories[key->category - 1] : NULL;

	switch (key->place)
	{
	case KT_EARLY:
		snprintf(text, sizeof(text), "early commands");
		break;
	case KT_OUTSIDE:
		snprintf(text, sizeof(text), "%s outside passes", owner ? owner : "game");
		break;
	case KT_PASS:
	case KT_DRAWS:
		/* (the light-transport pre-pass's owner, xgpu_vulkan_stream.c's
		PASS_OWNER_AO, owns the pre-pass's draws, into its inputs, an
		RGBA32_UINT image, and the material pass's, which the pre-pass draws
		into the material's RGBA16F targets) */
		if (key->place == KT_DRAWS && owner && !strcmp(owner, "AO"))
			snprintf(text, sizeof(text), "AO %s", key->integer ? "pre-pass" : "material pass");
		else if (owner)
			snprintf(text, sizeof(text), "%s passes", owner);
		else if (category)
			snprintf(text, sizeof(text), "game %s", category);
		else
			snprintf(text, sizeof(text), "game passes");
		break;
	case KT_DRAW_KIND:
		/* (xgpu_vulkan_lt.c's compose: LT_KIND, 'C') */
		if (key->kind[0] == 0xfa && key->kind[1] == 'C')
		{
			snprintf(text, sizeof(text), "%s%scompose", owner ? owner : "", owner ? " " : "");
			break;
		}
		if (key->kind[1] > ' ' && key->kind[1] < 0x7f)
			snprintf(kind, sizeof(kind), "%02x %c", key->kind[0], key->kind[1]);
		else
			snprintf(kind, sizeof(kind), "%02x %02x", key->kind[0], key->kind[1]);
		if (key->kind[2])
			snprintf(kind + strlen(kind), sizeof(kind) - strlen(kind), " %u", key->kind[2]);
		snprintf(text, sizeof(text), "%s%sdraw %s", owner ? owner : "", owner ? " " : "", kind);
		break;
	case KT_NAMED:
		if (owner && strcmp(owner, key->named))
			snprintf(text, sizeof(text), "%s %s", owner, key->named);
		else
			snprintf(text, sizeof(text), "%s", key->named);
		break;
	default:
		return XGPU_VULKAN_KERNEL_GAP;
	}
	return xgpu_vulkan_kernel_label(text);
}

/* the work last recorded into these commands, where they are the timed
frame's main or early command buffer, or the segment being recorded */
static struct kt_key *kt_open(VkCommandBuffer commands)
{
	if (!kt.active || !vk.slot)
		return NULL;
	if (commands == vk.slot->early)
		return &kt.early_key;
	if (!vk.deferred)
		return commands == vk.slot->main ? &kt.main_key : NULL;
	if (vk.segment_count && vk.segments[vk.segment_count - 1].commands == commands)
		return &vk.segments[vk.segment_count - 1].kt_key;
	return NULL;
}

/* work about to be recorded into commands: a timestamp after the work
before it, where that was something else (named work: each begun is a
piece of its own, a kernel launched twice two) */
static void kt_record(VkCommandBuffer commands, const struct kt_key *now)
{
	struct kt_key *open = kt_open(commands);

	if (!open || (now->place != KT_NAMED && kt_same(open, now)))
		return;
	/* (named work goes on as its barriers and copies are recorded: it ends
	at xgpu_vulkan_work_timed's end) */
	if (kt.named && commands == kt.named_commands && now->place != KT_NAMED)
		return;
	if (vk.pass_active && commands == vk.pass_commands && vk.views > 1)
		return;
	/* (a pass's beginning, its loads and clears, is its first draws') */
	if (open->place != KT_NONE && !(open->place == KT_PASS && (now->place == KT_DRAWS || now->place == KT_DRAW_KIND)))
		kt_mark(commands, open->label, 1);
	*open = *now;
	open->label = kt_label(now);
}

/* (a submission's main or early commands begun: with discards, the main
commands' as their segments are played) */
XGPU_VK_HIDDEN void kt_start(VkCommandBuffer commands)
{
	if (!kt.active || !vk.slot)
		return;
	kt_mark(commands, XGPU_VULKAN_KERNEL_GAP, 0);
	if (commands == vk.slot->early)
		kt.early_key.place = KT_NONE;
	else if (commands == vk.slot->main)
		kt.main_key.place = KT_NONE;
}

static void kt_key_clear(struct kt_key *key, uint8_t place)
{
	memset(key, 0, sizeof(*key));
	key->place = place;
}

XGPU_VK_HIDDEN void kt_early(VkCommandBuffer early)
{
	struct kt_key key;

	if (!kt.active)
		return;
	kt_key_clear(&key, KT_EARLY);
	kt_record(early, &key);
}

XGPU_VK_HIDDEN void kt_naming(int naming)
{
	kt.naming = naming;
}

XGPU_VK_HIDDEN void kt_outside(VkCommandBuffer commands)
{
	struct kt_key key;

	if (!kt.active || kt.naming)
		return;
	kt_key_clear(&key, KT_OUTSIDE);
	key.owner = vk.pass_owner;
	kt_record(commands, &key);
}

/* (as a pass begins: without discards, before its vkCmdBeginRendering) */
XGPU_VK_HIDDEN void kt_pass_begin(VkCommandBuffer commands)
{
	struct kt_key key;

	pq_pass_begin(commands);
	if (!kt.active)
		return;
	kt_key_clear(&key, KT_PASS);
	key.owner = vk.pass_owner;
	key.category = vk.pass_owner ? 0 : vk.pass_category;
	kt_record(commands, &key);
}

XGPU_VK_HIDDEN void kt_draw(VkCommandBuffer commands, const struct xgpu_vulkan_draw *draw)
{
	struct kt_key key;

	if (!kt.active)
		return;
	/* (the backend's own draws by their kind: the game's have
	XGPU_VULKAN_DRAW_GAME, a few of the backend's none) */
	if (!(draw->kind[3] & XGPU_VULKAN_DRAW_GAME) && draw->kind[0])
	{
		kt_key_clear(&key, KT_DRAW_KIND);
		memcpy(key.kind, draw->kind, sizeof(key.kind));
	}
	else
	{
		kt_key_clear(&key, KT_DRAWS);
		key.category = vk.pass_owner ? 0 : vk.pass_category;
		key.integer = vk.pass_owner && vk.color && vk.color->description.format == XGPU_VULKAN_FORMAT_RGBA32_UINT;
	}
	key.owner = vk.pass_owner;
	kt_record(commands, &key);
}

/* (xgpu_vulkan_work_timed) named work begun (named), or ended (after) */
static void kt_named(VkCommandBuffer commands, const char *named, int after)
{
	struct kt_key key;

	if (!kt.active)
		return;
	if (after)
	{
		if (commands == kt.named_commands)
			kt.named = NULL;
		return;
	}
	kt.named = NULL;
	if (!named)
		return;
	kt_key_clear(&key, KT_NAMED);
	/* (the early commands' work, the scene's builds, is no setting's) */
	key.owner = vk.slot && commands == vk.slot->early ? NULL : vk.pass_owner;
	key.named = named;
	kt_record(commands, &key);
	kt.named = named;
	kt.named_commands = commands;
}

/* (with discards, a pass's commands ended) its last piece's timestamp, in
them: it is played after the passes put aside before it */
XGPU_VK_HIDDEN void kt_pass_end(void)
{
	struct segment *segment;

	if (!kt.active || !vk.segment_count || vk.views > 1)
		return;
	segment = &vk.segments[vk.segment_count - 1];
	if (!segment->pass || segment->commands != vk.pass_commands || segment->kt_key.place == KT_NONE)
		return;
	kt_mark(vk.pass_commands, segment->kt_key.label, 1);
	segment->kt_ended = 1;
}

/* (segments_play) a segment played: the timestamp after it, labelled by the
work it ends with (a pass's: its stores, its last piece counted already) */
XGPU_VK_HIDDEN void kt_play(VkCommandBuffer main, const struct segment *segment)
{
	if (!kt.active)
		return;
	if (segment->kt_key.place == KT_NONE)
		kt_mark(main, XGPU_VULKAN_KERNEL_GAP, 0);
	else
		kt_mark(main, segment->kt_key.label, !segment->kt_ended);
}

/* (a submission made) the main command buffer's last work, without
discards (with them its last segment's, kt_play), and the early one's */
XGPU_VK_HIDDEN void kt_submit_main(void)
{
	/* Close any active hardware conditional rendering block before ending the
	main command buffer (VUID-vkEndCommandBuffer-None-01978). */
	if (vk.conditional_open)
		xgpu_vulkan_conditional_end();
	pq_submit_main();
	if (!kt.active)
		return;
	kt.named = NULL;
	if (vk.deferred)
		return;
	if (kt.main_key.place == KT_NONE)
		kt_mark(vk.slot->main, XGPU_VULKAN_KERNEL_GAP, 0);
	else
		kt_mark(vk.slot->main, kt.main_key.label, 1);
	kt.main_key.place = KT_NONE;
}

XGPU_VK_HIDDEN void kt_submit_early(void)
{
	pq_submit_early();
	if (!kt.active || kt.early_key.place == KT_NONE)
		return;
	kt_mark(vk.slot->early, kt.early_key.label, 1);
	kt.early_key.place = KT_NONE;
}

/* (the frame's last submission made) */
XGPU_VK_HIDDEN void kt_frame_end(uint64_t serial)
{
	pq_frame_end(serial);
	if (!kt.active)
		return;
	kt.active = 0;
	kt.pending = 1;
	kt.serial = serial;
	kt.measured_first[kt.measured_next] = kt.first_serial;
	kt.measured_last[kt.measured_next] = serial;
	kt.measured_next = (kt.measured_next + 1) % 4;
}

/* (xgpu_vulkan_gpu_time_read_tagged) a frame's GPU time read: a timed
frame's for the summary */
XGPU_VK_HIDDEN void kt_measured(uint64_t serial, double milliseconds)
{
	uint32_t index;

	for (index = 0; index < 4; index++)
	{
		if (kt.measured_last[index] && serial >= kt.measured_first[index] && serial <= kt.measured_last[index])
		{
			kt.measured_last[index] = 0;
			xgpu_vulkan_kernel_measured(milliseconds);
			return;
		}
	}
}

/* (serial_stalled) where the frame debug.kernel_times times holds serial:
the first timestamp, in the order recorded, the GPU has not written, and
the one before it; the work between them, or before the first unwritten,
is what has not ended (the order recorded is not quite the order run: with
discards, the passes are played at the submission) */
XGPU_VK_HIDDEN void kt_stalled(uint64_t serial)
{
	static uint64_t times[KT_QUERIES][2];
	uint32_t index, written = 0;
	VkResult result;

	if (!kt.every)
		return;
	if (!(kt.active || kt.pending) || serial < kt.first_serial || (kt.pending && serial > kt.serial) || !kt.used)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: not in a frame debug.kernel_times times",
			(unsigned long long)serial);
		return;
	}
	result = vkGetQueryPoolResults(vk.device, kt.pool, 0, kt.used, sizeof(times[0]) * kt.used, times,
		sizeof(times[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	if (result != VK_SUCCESS && result != VK_NOT_READY)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: its frame's timestamps not read (%s)",
			(unsigned long long)serial, result_name(result));
		return;
	}
	for (index = 0; index < kt.used; index++)
		written += times[index][1] != 0;
	for (index = 0; index < kt.used && times[index][1]; index++)
		;
	host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: frame %llu's timestamps: %u of %u written; the first not, "
		"#%u, ends %s; the one before it ends %s", (unsigned long long)serial, (unsigned long long)kt.frame,
		written, kt.used, index, index < kt.used ? xgpu_vulkan_kernel_label_text(kt.labels[index]) : "(none)",
		index ? xgpu_vulkan_kernel_label_text(kt.labels[index - 1]) : "(none)");
}

XGPU_VK_HIDDEN void kt_collect(void)
{
	static uint64_t times[KT_QUERIES][2];
	static struct xgpu_vulkan_kernel_mark marks[KT_QUERIES];
	uint64_t mask = vk.timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << vk.timestamp_bits) - 1;
	uint32_t index;
	VkResult result;

	pq_collect();
	if (!kt.pending || kt.serial > completed_serial())
		return;
	kt.pending = 0;
	if (kt.full)
	{
		xgpu_vulkan_kernel_dropped("more timestamps than the pool holds");
		return;
	}
	if (!kt.used)
		return;
	/* (VK_NOT_READY: one never written, which the sums leave the frame out
	for) */
	result = vkGetQueryPoolResults(vk.device, kt.pool, 0, kt.used, sizeof(times[0]) * kt.used, times,
		sizeof(times[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	if (result != VK_SUCCESS && result != VK_NOT_READY)
	{
		xgpu_vulkan_kernel_dropped("its timestamps not read back");
		return;
	}
	for (index = 0; index < kt.used; index++)
	{
		marks[index].ticks = times[index][0];
		marks[index].available = times[index][1] != 0;
		marks[index].label = kt.labels[index];
		marks[index].counted = kt.counted[index];
	}
	xgpu_vulkan_kernel_frame(kt.frame, marks, kt.used, (double)vk.properties.limits.timestampPeriod * 1e-6, mask);
}

/* ---------- per-kernel hardware performance counters (HALO_VK_PERF_QUERY)

Zero-overhead when HALO_VK_PERF_QUERY is unset or "0": no device extension is
requested, no profiling lock is acquired, and no query pool is created.
Modes:
  read | 1 : GPU active cycles, Waves, VALU Busy, VRAM read size (1 pass)
  cache    : GPU active cycles, Waves, VALU Busy, VRAM write size, L0/L1/L2 hit ratio (1 pass)
  list     : log all available queue-family counters at startup and disable profiling */

#ifdef VK_KHR_performance_query

#define PQ_QUERIES 512
#define PQ_MAX_COUNTERS 8
#define PQ_MAX_LABELS 256
#define PQ_LABEL_LEN 96

enum { PQ_MODE_OFF = 0, PQ_MODE_READ, PQ_MODE_CACHE, PQ_MODE_LIST };

struct pq_target
{
	const char *name;
	const char *tag;
};

struct pq_buffers
{
	uint16_t slot_labels[PQ_QUERIES];
	uint8_t slot_closed[PQ_QUERIES];
	char labels[PQ_MAX_LABELS][PQ_LABEL_LEN];
	VkPerformanceCounterResultKHR results[PQ_QUERIES * PQ_MAX_COUNTERS];
};

static struct
{
	int mode, ready, active, pending, full, lock_held;
	int in_query, cycles_counter, bytes_counter, wait_retries;
	uint32_t counter_count, used, open_slot, label_count;
	uint32_t counter_indices[PQ_MAX_COUNTERS];
	VkPerformanceCounterUnitKHR counter_units[PQ_MAX_COUNTERS];
	VkPerformanceCounterStorageKHR counter_storages[PQ_MAX_COUNTERS];
	const char *counter_tags[PQ_MAX_COUNTERS];
	char counter_names[PQ_MAX_COUNTERS][64];
	uint64_t frame, serial;
	VkQueryPool pool;
	VkCommandBuffer open_cmd;
	PFN_vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR enumerate_counters;
	PFN_vkGetPhysicalDeviceQueueFamilyPerformanceQueryPassesKHR get_passes;
	PFN_vkAcquireProfilingLockKHR acquire_lock;
	PFN_vkReleaseProfilingLockKHR release_lock;
	PFN_vkDestroyQueryPool destroy_pool;
	struct pq_buffers *buf;
} pq;

static int pq_strieq(const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b)
	{
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return *a == 0 && *b == 0;
}

static int pq_parse_mode(const char *env, int warn)
{
	if (!env || !*env || !strcmp(env, "0"))
		return PQ_MODE_OFF;
	if (pq_strieq(env, "read") || !strcmp(env, "1"))
		return PQ_MODE_READ;
	if (pq_strieq(env, "cache"))
		return PQ_MODE_CACHE;
	if (pq_strieq(env, "list"))
		return PQ_MODE_LIST;
	if (warn)
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: unknown HALO_VK_PERF_QUERY=\"%s\" (use read, 1, cache, or list)", env);
	return PQ_MODE_OFF;
}

static const char *pq_unit_name(VkPerformanceCounterUnitKHR unit)
{
	switch (unit)
	{
	case VK_PERFORMANCE_COUNTER_UNIT_GENERIC_KHR: return "GENERIC";
	case VK_PERFORMANCE_COUNTER_UNIT_PERCENTAGE_KHR: return "PERCENTAGE";
	case VK_PERFORMANCE_COUNTER_UNIT_NANOSECONDS_KHR: return "NANOSECONDS";
	case VK_PERFORMANCE_COUNTER_UNIT_BYTES_KHR: return "BYTES";
	case VK_PERFORMANCE_COUNTER_UNIT_BYTES_PER_SECOND_KHR: return "BYTES_PER_SECOND";
	case VK_PERFORMANCE_COUNTER_UNIT_KELVIN_KHR: return "KELVIN";
	case VK_PERFORMANCE_COUNTER_UNIT_WATTS_KHR: return "WATTS";
	case VK_PERFORMANCE_COUNTER_UNIT_VOLTS_KHR: return "VOLTS";
	case VK_PERFORMANCE_COUNTER_UNIT_AMPS_KHR: return "AMPS";
	case VK_PERFORMANCE_COUNTER_UNIT_HERTZ_KHR: return "HERTZ";
	case VK_PERFORMANCE_COUNTER_UNIT_CYCLES_KHR: return "CYCLES";
	default: return "UNKNOWN";
	}
}

static const char *pq_storage_name(VkPerformanceCounterStorageKHR storage)
{
	switch (storage)
	{
	case VK_PERFORMANCE_COUNTER_STORAGE_INT32_KHR: return "INT32";
	case VK_PERFORMANCE_COUNTER_STORAGE_INT64_KHR: return "INT64";
	case VK_PERFORMANCE_COUNTER_STORAGE_UINT32_KHR: return "UINT32";
	case VK_PERFORMANCE_COUNTER_STORAGE_UINT64_KHR: return "UINT64";
	case VK_PERFORMANCE_COUNTER_STORAGE_FLOAT32_KHR: return "FLOAT32";
	case VK_PERFORMANCE_COUNTER_STORAGE_FLOAT64_KHR: return "FLOAT64";
	default: return "UNKNOWN";
	}
}

static const char *pq_scope_name(VkPerformanceCounterScopeKHR scope)
{
	switch (scope)
	{
	case VK_PERFORMANCE_COUNTER_SCOPE_COMMAND_BUFFER_KHR: return "COMMAND_BUFFER";
	case VK_PERFORMANCE_COUNTER_SCOPE_RENDER_PASS_KHR: return "RENDER_PASS";
	case VK_PERFORMANCE_COUNTER_SCOPE_COMMAND_KHR: return "COMMAND";
	default: return "UNKNOWN";
	}
}

static int pq_unit_is_additive(VkPerformanceCounterUnitKHR unit)
{
	return unit == VK_PERFORMANCE_COUNTER_UNIT_GENERIC_KHR ||
		unit == VK_PERFORMANCE_COUNTER_UNIT_NANOSECONDS_KHR ||
		unit == VK_PERFORMANCE_COUNTER_UNIT_BYTES_KHR ||
		unit == VK_PERFORMANCE_COUNTER_UNIT_CYCLES_KHR;
}

static double pq_result_as_double(const VkPerformanceCounterResultKHR *r, VkPerformanceCounterStorageKHR storage)
{
	switch (storage)
	{
	case VK_PERFORMANCE_COUNTER_STORAGE_INT32_KHR: return (double)r->int32;
	case VK_PERFORMANCE_COUNTER_STORAGE_INT64_KHR: return (double)r->int64;
	case VK_PERFORMANCE_COUNTER_STORAGE_UINT32_KHR: return (double)r->uint32;
	case VK_PERFORMANCE_COUNTER_STORAGE_UINT64_KHR: return (double)r->uint64;
	case VK_PERFORMANCE_COUNTER_STORAGE_FLOAT32_KHR: return (double)r->float32;
	case VK_PERFORMANCE_COUNTER_STORAGE_FLOAT64_KHR: return r->float64;
	default: return 0.0;
	}
}

static int pq_format_counter(char *out, size_t size, const char *tag, double val,
	VkPerformanceCounterUnitKHR unit, VkPerformanceCounterStorageKHR storage)
{
	if (unit == VK_PERFORMANCE_COUNTER_UNIT_BYTES_KHR)
		return snprintf(out, size, " | %s=%.2f MB", tag, (val > 0.0 ? val : 0.0) / (1024.0 * 1024.0));
	if (unit == VK_PERFORMANCE_COUNTER_UNIT_PERCENTAGE_KHR)
		return snprintf(out, size, " | %s=%.1f%%", tag, val);
	if (unit == VK_PERFORMANCE_COUNTER_UNIT_NANOSECONDS_KHR)
		return snprintf(out, size, " | %s=%.3f ms", tag, val * 1e-6);
	if (unit == VK_PERFORMANCE_COUNTER_UNIT_CYCLES_KHR || !strcmp(tag, "cycles") || !strcmp(tag, "waves") ||
		(storage != VK_PERFORMANCE_COUNTER_STORAGE_FLOAT32_KHR &&
		storage != VK_PERFORMANCE_COUNTER_STORAGE_FLOAT64_KHR))
		return snprintf(out, size, " | %s=%llu", tag, (unsigned long long)(val > 0.0 ? val + 0.5 : 0.0));
	return snprintf(out, size, " | %s=%.1f", tag, val);
}

static int pq_enumerate_all(uint32_t *out_count, VkPerformanceCounterKHR **out_counters,
	VkPerformanceCounterDescriptionKHR **out_descs)
{
	uint32_t count = 0, i;
	VkPerformanceCounterKHR *counters;
	VkPerformanceCounterDescriptionKHR *descs;
	VkResult res;

	*out_count = 0;
	*out_counters = NULL;
	*out_descs = NULL;
	res = pq.enumerate_counters(vk.physical, vk.queue_family, &count, NULL, NULL);
	if (res != VK_SUCCESS || !count)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: queue family %u exposes 0 counters (%s)",
			vk.queue_family, result_name(res));
		return 0;
	}
	counters = (VkPerformanceCounterKHR *)calloc(count, sizeof(*counters));
	descs = (VkPerformanceCounterDescriptionKHR *)calloc(count, sizeof(*descs));
	if (!counters || !descs)
	{
		free(counters);
		free(descs);
		return 0;
	}
	for (i = 0; i < count; i++)
	{
		counters[i].sType = VK_STRUCTURE_TYPE_PERFORMANCE_COUNTER_KHR;
		descs[i].sType = VK_STRUCTURE_TYPE_PERFORMANCE_COUNTER_DESCRIPTION_KHR;
	}
	res = pq.enumerate_counters(vk.physical, vk.queue_family, &count, counters, descs);
	if (res != VK_SUCCESS && res != VK_INCOMPLETE)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: counter enumeration failed (%s)", result_name(res));
		free(counters);
		free(descs);
		return 0;
	}
	*out_count = count;
	*out_counters = counters;
	*out_descs = descs;
	return 1;
}

XGPU_VK_HIDDEN int pq_mode_wanted(const char *env)
{
	return pq_parse_mode(env, 1) != PQ_MODE_OFF;
}

XGPU_VK_HIDDEN void pq_enable(const char *env)
{
	memset(&pq, 0, sizeof(pq));
	pq.mode = pq_parse_mode(env, 0);
	pq.cycles_counter = -1;
	pq.bytes_counter = -1;
}

XGPU_VK_HIDDEN void pq_load(void)
{
	VkAcquireProfilingLockInfoKHR lock_info;
	VkResult res;

	if (pq.mode == PQ_MODE_OFF)
		return;
	pq.enumerate_counters = (PFN_vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR)
		vkGetInstanceProcAddr(vk.instance, "vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR");
	pq.get_passes = (PFN_vkGetPhysicalDeviceQueueFamilyPerformanceQueryPassesKHR)
		vkGetInstanceProcAddr(vk.instance, "vkGetPhysicalDeviceQueueFamilyPerformanceQueryPassesKHR");
	pq.acquire_lock = (PFN_vkAcquireProfilingLockKHR)
		vkGetDeviceProcAddr(vk.device, "vkAcquireProfilingLockKHR");
	pq.release_lock = (PFN_vkReleaseProfilingLockKHR)
		vkGetDeviceProcAddr(vk.device, "vkReleaseProfilingLockKHR");
	pq.destroy_pool = (PFN_vkDestroyQueryPool)
		vkGetDeviceProcAddr(vk.device, "vkDestroyQueryPool");
	if (!pq.enumerate_counters || !pq.get_passes || !pq.acquire_lock || !pq.release_lock)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: missing VK_KHR_performance_query entry points; disabling");
		pq.mode = PQ_MODE_OFF;
		return;
	}
	if (pq.mode == PQ_MODE_LIST)
	{
		uint32_t count = 0, i;
		VkPerformanceCounterKHR *counters = NULL;
		VkPerformanceCounterDescriptionKHR *descs = NULL;

		if (pq_enumerate_all(&count, &counters, &descs))
		{
			host_logf(HOST_LOG_INFO, "vulkan: perf_query: queue_family=%u exposes %u performance counters:",
				vk.queue_family, count);
			for (i = 0; i < count; i++)
			{
				host_logf(HOST_LOG_INFO, "vulkan: perf_query:   [%u] category=\"%s\" | name=\"%s\" | unit=%s | storage=%s | scope=%s",
					i, descs[i].category, descs[i].name, pq_unit_name(counters[i].unit),
					pq_storage_name(counters[i].storage), pq_scope_name(counters[i].scope));
			}
			free(counters);
			free(descs);
		}
		pq.mode = PQ_MODE_OFF;
		return;
	}
	memset(&lock_info, 0, sizeof(lock_info));
	lock_info.sType = VK_STRUCTURE_TYPE_ACQUIRE_PROFILING_LOCK_INFO_KHR;
	lock_info.timeout = 1000000000ULL;
	res = pq.acquire_lock(vk.device, &lock_info);
	if (res != VK_SUCCESS)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: vkAcquireProfilingLockKHR failed (%s); disabling",
			result_name(res));
		pq.mode = PQ_MODE_OFF;
		return;
	}
	pq.lock_held = 1;
}

XGPU_VK_HIDDEN void pq_create(void)
{
	static const struct pq_target read_targets[] =
	{
		{ "GPU active cycles", "cycles" },
		{ "Waves",             "waves" },
		{ "VALU Busy",         "valu_busy" },
		{ "VRAM read size",    "vram_read" },
	};
	static const struct pq_target cache_targets[] =
	{
		{ "GPU active cycles",  "cycles" },
		{ "Waves",              "waves" },
		{ "VALU Busy",          "valu_busy" },
		{ "VRAM write size",    "vram_write" },
		{ "L0 cache hit ratio", "L0" },
		{ "L1 cache hit ratio", "L1" },
		{ "L2 cache hit ratio", "L2" },
	};
	const struct pq_target *targets;
	uint32_t target_count, total = 0, t, i, passes;
	VkPerformanceCounterKHR *counters = NULL;
	VkPerformanceCounterDescriptionKHR *descs = NULL;
	VkQueryPoolPerformanceCreateInfoKHR perf_ci;
	VkQueryPoolCreateInfo pool_ci;
	char summary[256];
	size_t summary_used = 0;

	if (pq.mode == PQ_MODE_OFF || !pq.lock_held)
		return;
	if (!pq_enumerate_all(&total, &counters, &descs))
	{
		pq_destroy();
		return;
	}
	if (pq.mode == PQ_MODE_CACHE)
	{
		targets = cache_targets;
		target_count = (uint32_t)(sizeof(cache_targets) / sizeof(cache_targets[0]));
	}
	else
	{
		targets = read_targets;
		target_count = (uint32_t)(sizeof(read_targets) / sizeof(read_targets[0]));
	}
	pq.counter_count = 0;
	for (t = 0; t < target_count && pq.counter_count < PQ_MAX_COUNTERS; t++)
	{
		int found = 0;

		for (i = 0; i < total; i++)
		{
			if (pq_strieq(descs[i].name, targets[t].name))
			{
				uint32_t dst = pq.counter_count++;

				pq.counter_indices[dst] = i;
				/* RADV Mesa 26.3 reports L0/L1/L2 cache hit ratios with unit=BYTES;
				 * override to PERCENTAGE so they are averaged (not summed) and printed cleanly. */
				pq.counter_units[dst] = (!strcmp(targets[t].tag, "L0") || !strcmp(targets[t].tag, "L1") ||
					!strcmp(targets[t].tag, "L2")) ?
					VK_PERFORMANCE_COUNTER_UNIT_PERCENTAGE_KHR : counters[i].unit;
				pq.counter_storages[dst] = counters[i].storage;
				pq.counter_tags[dst] = targets[t].tag;
				snprintf(pq.counter_names[dst], sizeof(pq.counter_names[dst]), "%s", descs[i].name);
				found = 1;
				break;
			}
		}
		if (!found)
			host_logf(HOST_LOG_INFO, "vulkan: perf_query: counter \"%s\" not exposed; skipping", targets[t].name);
	}
	free(counters);
	free(descs);
	if (!pq.counter_count)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: no matching counters available; disabling");
		pq_destroy();
		return;
	}
	memset(&perf_ci, 0, sizeof(perf_ci));
	while (pq.counter_count > 0)
	{
		perf_ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_PERFORMANCE_CREATE_INFO_KHR;
		perf_ci.pNext = NULL;
		perf_ci.queueFamilyIndex = vk.queue_family;
		perf_ci.counterIndexCount = pq.counter_count;
		perf_ci.pCounterIndices = pq.counter_indices;
		passes = 0;
		pq.get_passes(vk.physical, &perf_ci, &passes);
		if (passes == 1)
			break;
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: dropping trailing counter \"%s\" (%u passes > 1)",
			pq.counter_names[pq.counter_count - 1], passes);
		pq.counter_count--;
	}
	if (!pq.counter_count)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: no 1-pass counter subset available; disabling");
		pq_destroy();
		return;
	}
	pq.cycles_counter = -1;
	pq.bytes_counter = -1;
	summary[0] = 0;
	for (i = 0; i < pq.counter_count; i++)
	{
		int wrote;

		if (!strcmp(pq.counter_tags[i], "cycles"))
			pq.cycles_counter = (int)i;
		if (pq.bytes_counter < 0 && pq.counter_units[i] == VK_PERFORMANCE_COUNTER_UNIT_BYTES_KHR)
			pq.bytes_counter = (int)i;
		wrote = snprintf(summary + summary_used, sizeof(summary) - summary_used, "%s%s(%u)",
			i ? ", " : "", pq.counter_tags[i], pq.counter_indices[i]);
		if (wrote > 0 && (size_t)wrote < sizeof(summary) - summary_used)
			summary_used += (size_t)wrote;
	}
	memset(&pool_ci, 0, sizeof(pool_ci));
	pool_ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	pool_ci.pNext = &perf_ci;
	pool_ci.queryType = VK_QUERY_TYPE_PERFORMANCE_QUERY_KHR;
	pool_ci.queryCount = PQ_QUERIES;
	if (!check(vkCreateQueryPool(vk.device, &pool_ci, NULL, &pq.pool), "vkCreateQueryPool (perf_query)"))
	{
		pq_destroy();
		return;
	}
	pq.buf = (struct pq_buffers *)calloc(1, sizeof(*pq.buf));
	if (!pq.buf)
	{
		pq_destroy();
		return;
	}
	pq.ready = 1;
	host_logf(HOST_LOG_INFO, "vulkan: perf_query: mode=%s active (1-pass, %u counters: %s; cadence=%u frames from frame 30)",
		pq.mode == PQ_MODE_CACHE ? "cache" : "read", pq.counter_count, summary,
		kt.every > 0 ? (unsigned)kt.every : 30u);
}

XGPU_VK_HIDDEN void pq_destroy(void)
{
	if (pq.pending && vk.device && vk.timeline && vkGetSemaphoreCounterValue)
	{
		completed_serial();
		pq_collect();
	}
	if (pq.pool && vk.device && pq.destroy_pool)
		pq.destroy_pool(vk.device, pq.pool, NULL);
	if (pq.lock_held && vk.device && pq.release_lock)
		pq.release_lock(vk.device);
	free(pq.buf);
	memset(&pq, 0, sizeof(pq));
}

static void pq_close_open(void)
{
	if (!pq.in_query || !pq.open_cmd)
		return;
	vkCmdEndQuery(pq.open_cmd, pq.pool, pq.open_slot);
	pq.buf->slot_closed[pq.open_slot] = 1;
	pq.in_query = 0;
	pq.open_cmd = VK_NULL_HANDLE;
}

static uint16_t pq_intern_label(const char *text)
{
	uint32_t i;

	for (i = 0; i < pq.label_count; i++)
		if (!strcmp(pq.buf->labels[i], text))
			return (uint16_t)i;
	if (pq.label_count >= PQ_MAX_LABELS)
		return (uint16_t)(PQ_MAX_LABELS - 1);
	snprintf(pq.buf->labels[pq.label_count], PQ_LABEL_LEN, "%s", text);
	return (uint16_t)(pq.label_count++);
}

static void pq_frame_begin(void)
{
	uint64_t every;

	if (!pq.ready || pq.active || pq.pending || vk.frame < 30u)
		return;
	every = kt.every > 0 ? (uint64_t)kt.every : 30u;
	if ((vk.frame % every) != 0u)
		return;
	vkResetQueryPool(vk.device, pq.pool, 0, PQ_QUERIES);
	pq.used = 0;
	pq.full = 0;
	pq.in_query = 0;
	pq.open_cmd = VK_NULL_HANDLE;
	pq.open_slot = 0;
	pq.label_count = 0;
	pq.active = 1;
	pq.frame = vk.frame;
}

static void pq_pass_begin(VkCommandBuffer commands)
{
	if (!pq.active || !pq.in_query || pq.open_cmd != commands)
		return;
	pq_close_open();
}

static void pq_named(VkCommandBuffer commands, const char *name, int after)
{
	char label[PQ_LABEL_LEN];
	const char *owner;
	uint32_t slot;

	if (!pq.active || !vk.slot)
		return;
	/* Only bracket primary command buffers on vk.queue_family, outside any render pass. */
	if (commands != vk.slot->main && commands != vk.slot->early)
		return;
	if (vk.pass_active && commands == vk.pass_commands)
		return;
	if (after)
	{
		if (pq.in_query && pq.open_cmd == commands)
			pq_close_open();
		return;
	}
	if (pq.in_query)
		pq_close_open();
	if (!name)
		return;
	if (pq.used >= PQ_QUERIES)
	{
		pq.full = 1;
		return;
	}
	owner = commands == vk.slot->early ? NULL : vk.pass_owner;
	if (owner && strcmp(owner, name))
		snprintf(label, sizeof(label), "%s %s", owner, name);
	else
		snprintf(label, sizeof(label), "%s", name);
	slot = pq.used++;
	pq.buf->slot_labels[slot] = pq_intern_label(label);
	pq.buf->slot_closed[slot] = 0;
	vkCmdBeginQuery(commands, pq.pool, slot, 0);
	pq.in_query = 1;
	pq.open_cmd = commands;
	pq.open_slot = slot;
}

static void pq_submit_main(void)
{
	if (!pq.active || !pq.in_query || !vk.slot || pq.open_cmd != vk.slot->main)
		return;
	pq_close_open();
}

static void pq_submit_early(void)
{
	if (!pq.active || !pq.in_query || !vk.slot || pq.open_cmd != vk.slot->early)
		return;
	pq_close_open();
}

static void pq_frame_end(uint64_t serial)
{
	if (!pq.active)
		return;
	pq.in_query = 0;
	pq.open_cmd = VK_NULL_HANDLE;
	pq.active = 0;
	pq.pending = 1;
	pq.serial = serial;
	pq.wait_retries = 0;
}

static void pq_collect(void)
{
	struct pq_agg
	{
		uint32_t calls;
		int nonzero;
		double weight_sum;
		double values[PQ_MAX_COUNTERS];
		double weighted[PQ_MAX_COUNTERS];
		double unweighted[PQ_MAX_COUNTERS];
	};
	static struct pq_agg agg[PQ_MAX_LABELS];
	uint32_t order[PQ_MAX_LABELS];
	uint32_t order_count = 0;
	struct pq_agg total;
	size_t stride;
	VkResult res;
	uint32_t s, c, i, j;
	int sort_c;
	char fields[512];
	size_t used;

	if (!pq.pending || pq.serial > completed_serial())
		return;
	if (!pq.used)
	{
		pq.pending = 0;
		return;
	}
	stride = (size_t)pq.counter_count * sizeof(VkPerformanceCounterResultKHR);
	res = vkGetQueryPoolResults(vk.device, pq.pool, 0, pq.used, (size_t)pq.used * stride,
		pq.buf->results, stride, 0);
	if (res == VK_NOT_READY && pq.wait_retries < 8)
	{
		pq.wait_retries++;
		return;
	}
	pq.pending = 0;
	if (res != VK_SUCCESS)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: [frame %llu] readback failed (%s)",
			(unsigned long long)pq.frame, result_name(res));
		return;
	}
	memset(agg, 0, sizeof(agg[0]) * pq.label_count);
	memset(&total, 0, sizeof(total));
	for (s = 0; s < pq.used; s++)
	{
		const VkPerformanceCounterResultKHR *row;
		uint16_t lid;
		struct pq_agg *a;
		double weight = 0.0;

		if (!pq.buf->slot_closed[s])
			continue;
		lid = pq.buf->slot_labels[s];
		if (lid >= pq.label_count)
			continue;
		row = &pq.buf->results[(size_t)s * pq.counter_count];
		a = &agg[lid];
		if (pq.cycles_counter >= 0)
			weight = pq_result_as_double(&row[pq.cycles_counter], pq.counter_storages[pq.cycles_counter]);
		if (weight < 0.0)
			weight = 0.0;
		a->calls++;
		a->weight_sum += weight;
		for (c = 0; c < pq.counter_count; c++)
		{
			double v = pq_result_as_double(&row[c], pq.counter_storages[c]);

			if (v != 0.0)
				a->nonzero = 1;
			if (pq_unit_is_additive(pq.counter_units[c]))
				a->values[c] += v;
			else
			{
				a->weighted[c] += v * weight;
				a->unweighted[c] += v;
			}
		}
	}
	for (i = 0; i < pq.label_count; i++)
	{
		struct pq_agg *a = &agg[i];

		if (!a->calls || !a->nonzero)
			continue;
		total.calls += a->calls;
		total.weight_sum += a->weight_sum;
		for (c = 0; c < pq.counter_count; c++)
		{
			if (pq_unit_is_additive(pq.counter_units[c]))
				total.values[c] += a->values[c];
			else
			{
				a->values[c] = a->weight_sum > 0.0 ? a->weighted[c] / a->weight_sum :
					a->unweighted[c] / (double)a->calls;
				total.weighted[c] += a->weighted[c];
				total.unweighted[c] += a->unweighted[c];
			}
		}
		order[order_count++] = i;
	}
	for (c = 0; c < pq.counter_count; c++)
	{
		if (!pq_unit_is_additive(pq.counter_units[c]))
		{
			total.values[c] = total.weight_sum > 0.0 ? total.weighted[c] / total.weight_sum :
				(total.calls ? total.unweighted[c] / (double)total.calls : 0.0);
		}
	}
	sort_c = pq.cycles_counter >= 0 ? pq.cycles_counter : (pq.bytes_counter >= 0 ? pq.bytes_counter : 0);
	for (i = 0; i < order_count; i++)
	{
		for (j = i + 1; j < order_count; j++)
		{
			double va = agg[order[i]].values[sort_c];
			double vb = agg[order[j]].values[sort_c];

			if (vb > va)
			{
				uint32_t tmp = order[i];
				order[i] = order[j];
				order[j] = tmp;
			}
		}
	}
	for (i = 0; i < order_count; i++)
	{
		uint32_t lid = order[i];
		const struct pq_agg *a = &agg[lid];

		used = 0;
		fields[0] = 0;
		for (c = 0; c < pq.counter_count; c++)
		{
			int wrote = pq_format_counter(fields + used, sizeof(fields) - used,
				pq.counter_tags[c], a->values[c], pq.counter_units[c], pq.counter_storages[c]);

			if (wrote > 0 && (size_t)wrote < sizeof(fields) - used)
				used += (size_t)wrote;
		}
		host_logf(HOST_LOG_INFO, "vulkan: perf_query: [frame %llu] %s | calls=%u%s",
			(unsigned long long)pq.frame, pq.buf->labels[lid], a->calls, fields);
	}
	if (order_count > 0)
	{
		used = 0;
		fields[0] = 0;
		for (c = 0; c < pq.counter_count; c++)
		{
			int wrote = pq_format_counter(fields + used, sizeof(fields) - used,
				pq.counter_tags[c], total.values[c], pq.counter_units[c], pq.counter_storages[c]);

			if (wrote > 0 && (size_t)wrote < sizeof(fields) - used)
				used += (size_t)wrote;
		}
		host_logf(HOST_LOG_INFO, "vulkan: perf_query: [frame %llu] TOTAL | calls=%u%s",
			(unsigned long long)pq.frame, total.calls, fields);
	}
	if (pq.full)
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: [frame %llu] query pool full (%u slots); later kernels omitted",
			(unsigned long long)pq.frame, (unsigned)PQ_QUERIES);
}

#else

XGPU_VK_HIDDEN int pq_mode_wanted(const char *env) { (void)env; return 0; }
XGPU_VK_HIDDEN void pq_enable(const char *env) { (void)env; }
XGPU_VK_HIDDEN void pq_load(void) {}
XGPU_VK_HIDDEN void pq_create(void) {}
XGPU_VK_HIDDEN void pq_destroy(void) {}
static void pq_frame_begin(void) {}
static void pq_pass_begin(VkCommandBuffer commands) { (void)commands; }
static void pq_named(VkCommandBuffer commands, const char *name, int after) { (void)commands; (void)name; (void)after; }
static void pq_submit_main(void) {}
static void pq_submit_early(void) {}
static void pq_frame_end(uint64_t serial) { (void)serial; }
static void pq_collect(void) {}

#endif

/* ---------- a frame's GPU time for a caller (xgpu_vulkan_timing_*)

The replay's cost (port/tools/replay/host_render_replay.h): the frame
begun after a request is timed with timestamps at the bottom of the
pipeline before and after each of its draws (in the segments' commands)
and, as segments_play plays them, at each submission's start and after
each pass and each piece of work outside passes (in the main command
buffer). A pass's time is from the timestamp before it to its own, so that
the passes' times sum to the frame's (the waits between its submissions
left out); a draw's from its timestamp before to its timestamp after, and
it belongs to the pass whose span holds its end. A timestamp at the bottom
of the pipeline waits for the work before it: around each draw, the draws
that would overlap on an immediate GPU are drawn one after the other, so
a draw's time is its own, without the overlap, and the frame drawn so is
slower than it is untimed (its passes' times are those of the frame drawn
so); a tiler's draws are binned and shaded at the pass's end, so their
timestamps say little. HALO_VULKAN_TIMING_DRAWS=0 times the passes alone
(the frame drawn as untimed; the replay's subtraction needs no more).

The early commands (the ray-traced scene's builds, its skinning, the
uploads before the draws) are a span of their own, from their start to
their end: a pass "early commands". Named work outside passes (a kernel
dispatched; a setting's work between
xgpu_vulkan_outside_begin and _end: "DLSS RR", "FSR"; the scene's builds,
xgpu_vulkan_work_timed) has timestamps of its own about it, between its
barriers, and is a pass of its own where its span lies in a piece of work
outside passes or in the early commands: that piece split into its named
work, in order, and the rest (barriers, copies, uploads) last under the
piece's own name. The passes' times still sum to the frame's. The owners
of passes (xgpu_vulkan_pass_owner) are kept while a frame is timed, and
name its passes first ("LT2 lt2_direct.comp"). */

#define TIMING_QUERIES 16384
/* (room kept for the passes' timestamps, and the named work's) */
#define TIMING_PASS_ROOM 1024
#define TIMING_WORK_ROOM 512
#define TIMING_LABEL 64

enum { TIMING_START, TIMING_PASS, TIMING_DRAW_BEFORE, TIMING_DRAW_AFTER, TIMING_EARLY_START, TIMING_EARLY_END,
	TIMING_WORK_BEFORE, TIMING_WORK_AFTER };

static struct
{
	VkQueryPool pool;
	/* the frame being timed (render thread), its timestamps written to
	used; the draw being handed (the caller's number), done: the frame
	ended, its timestamps all written to (used) */
	int active, done, draws_off;
	uint32_t used, draw;
	struct
	{
		uint8_t what;
		/* a draw's number; a pass's place in passes; a named work's in
		works */
		uint32_t index;
	} marks[TIMING_QUERIES];
	struct
	{
		char label[TIMING_LABEL];
		uint32_t width, height;
		/* (work outside passes, or the early commands: split by the named
		work in it) */
		int outside;
	} passes[TIMING_PASS_ROOM];
	uint32_t pass_count;
	/* the named work's names; the one begun (UINT32_MAX: none); the early
	commands' pass being recorded (UINT32_MAX: none) */
	char works[TIMING_WORK_ROOM][TIMING_LABEL];
	uint32_t work_count, work_open, early_pass;
	/* the owner of the work outside passes timing_mark marks next */
	const char *outside_owner;
	/* the passes' spans; the results (the spans split), and each pass's
	place in them */
	struct xgpu_vulkan_pass_time spans[TIMING_PASS_ROOM], results[TIMING_PASS_ROOM + TIMING_WORK_ROOM];
	uint32_t result_of[TIMING_PASS_ROOM];
	uint32_t *draw_pass;
	double *draw_ms;
	uint32_t draw_count, draw_capacity;
	char note[512];
} timing;

static int timing_write(VkCommandBuffer commands, uint8_t what, uint32_t index);

XGPU_VK_HIDDEN int timing_on(void)
{
	return timing.active;
}

int xgpu_vulkan_timing_begin(void)
{
	VkQueryPoolCreateInfo create;

	if (!vk.capabilities.gpu_timestamps)
		return 0;
	if (!timing.pool)
	{
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		create.queryType = VK_QUERY_TYPE_TIMESTAMP;
		create.queryCount = TIMING_QUERIES;
		if (!check(vkCreateQueryPool(vk.device, &create, NULL, &timing.pool), "vkCreateQueryPool (timing)"))
		{
			timing.pool = VK_NULL_HANDLE;
			return 0;
		}
	}
	vkResetQueryPool(vk.device, timing.pool, 0, TIMING_QUERIES);
	timing.used = 0;
	timing.pass_count = 0;
	timing.work_count = 0;
	timing.work_open = timing.early_pass = UINT32_MAX;
	timing.outside_owner = NULL;
	timing.draw = UINT32_MAX;
	timing.done = 0;
	timing.draws_off = getenv("HALO_VULKAN_TIMING_DRAWS") && !atoi(getenv("HALO_VULKAN_TIMING_DRAWS"));
	timing.active = 1;
	/* (without discards a submission's timestamps are written as it is
	recorded: one being recorded starts its timing now) */
	if (vk.recording && !vk.deferred)
		timing_write(vk.slot->main, TIMING_START, 0);
	return 1;
}

void xgpu_vulkan_timing_draw(uint32_t index)
{
	timing.draw = index;
}

/* a timestamp of the timed frame's into commands (0 if there is no room) */
static int timing_write(VkCommandBuffer commands, uint8_t what, uint32_t index)
{
	if (!timing.active || timing.used >= TIMING_QUERIES ||
		((what == TIMING_DRAW_BEFORE || what == TIMING_DRAW_AFTER) && timing.used >= TIMING_QUERIES - TIMING_PASS_ROOM))
		return 0;
	vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timing.pool, timing.used);
	timing.marks[timing.used].what = what;
	timing.marks[timing.used].index = index;
	timing.used++;
	return 1;
}

/* (about a draw recorded into commands) */
XGPU_VK_HIDDEN void timing_draw_mark(VkCommandBuffer commands, int after)
{
	if (!timing.active || timing.draw == UINT32_MAX || timing.draws_off)
		return;
	/* (a pair, or none: the one after is written where the one before was) */
	if (!after)
		timing_write(commands, TIMING_DRAW_BEFORE, timing.draw);
	else if (timing.used && timing.marks[timing.used - 1].what == TIMING_DRAW_BEFORE)
		timing_write(commands, TIMING_DRAW_AFTER, timing.draw);
}

void xgpu_vulkan_work_timed(VkCommandBuffer commands, const char *name, int after)
{
	if (!after)
		slot_work(name);
	kt_named(commands, name, after);
	pq_named(commands, name, after);
	if (!timing.active)
		return;
	if (after)
	{
		if (timing.work_open != UINT32_MAX)
			timing_write(commands, TIMING_WORK_AFTER, timing.work_open);
		timing.work_open = UINT32_MAX;
		return;
	}
	/* (one at a time: one begun and not ended has no span) */
	timing.work_open = UINT32_MAX;
	if (!name || timing.work_count >= TIMING_WORK_ROOM || !timing_write(commands, TIMING_WORK_BEFORE, timing.work_count))
		return;
	if (vk.pass_owner && strcmp(vk.pass_owner, name))
		snprintf(timing.works[timing.work_count], TIMING_LABEL, "%s %s", vk.pass_owner, name);
	else
		snprintf(timing.works[timing.work_count], TIMING_LABEL, "%s", name);
	timing.work_open = timing.work_count++;
}

/* (the early commands begun, after their first barrier, or ended, after
their last: their span a pass of its own) */
XGPU_VK_HIDDEN void timing_early(VkCommandBuffer early, int end)
{
	if (!timing.active)
		return;
	if (end)
	{
		if (timing.early_pass != UINT32_MAX)
			timing_write(early, TIMING_EARLY_END, timing.early_pass);
		timing.early_pass = UINT32_MAX;
		return;
	}
	timing.early_pass = UINT32_MAX;
	if (timing.pass_count >= TIMING_PASS_ROOM || !timing_write(early, TIMING_EARLY_START, timing.pass_count))
		return;
	snprintf(timing.passes[timing.pass_count].label, TIMING_LABEL, "early commands");
	timing.passes[timing.pass_count].width = timing.passes[timing.pass_count].height = 0;
	timing.passes[timing.pass_count].outside = 1;
	timing.early_pass = timing.pass_count++;
}

/* (the work outside passes timing_mark marks next: the setting that owns
it, NULL none) */
XGPU_VK_HIDDEN void timing_outside_owner(const char *owner)
{
	timing.outside_owner = owner;
}

/* (segments_play) a submission's start (segment NULL, outside 0), or the
end of a pass (segment) or of work outside passes (outside) */
XGPU_VK_HIDDEN void timing_mark(VkCommandBuffer main, const struct segment *segment, int aside, int outside)
{
	const struct xgpu_vulkan_image *image;
	const char *owner = timing.outside_owner;

	timing.outside_owner = NULL;
	if (!timing.active)
		return;
	if (!segment && !outside)
	{
		timing_write(main, TIMING_START, 0);
		return;
	}
	if (timing.pass_count >= TIMING_PASS_ROOM || !timing_write(main, TIMING_PASS, timing.pass_count))
		return;
	timing.passes[timing.pass_count].outside = outside;
	if (outside)
	{
		snprintf(timing.passes[timing.pass_count].label, TIMING_LABEL, "%s%soutside passes", owner ? owner : "",
			owner ? " " : "");
		timing.passes[timing.pass_count].width = timing.passes[timing.pass_count].height = 0;
	}
	else
	{
		image = segment->color.image ? segment->color.image : segment->depth.image;
		/* (a setting's pass named by its owner first) */
		snprintf(timing.passes[timing.pass_count].label, TIMING_LABEL, "%s%s%s%ux%u%s%s%s",
			segment->owner ? segment->owner : "", segment->owner ? " " : "", aside ? "aside " : "pass ",
			segment->area.extent.width, segment->area.extent.height, segment->color.image ? " colour" : "",
			segment->depth.image ? " depth" : "", image && image->description.samples > 1 ? " msaa" : "");
		timing.passes[timing.pass_count].width = segment->area.extent.width;
		timing.passes[timing.pass_count].height = segment->area.extent.height;
	}
	timing.pass_count++;
}

/* (the frame's end, its last submission made) */
XGPU_VK_HIDDEN void timing_frame_end(void)
{
	if (!timing.active)
		return;
	timing.active = 0;
	timing.done = 1;
}

int xgpu_vulkan_timing_wait(double seconds, struct xgpu_vulkan_timing *result)
{
	static uint64_t times[TIMING_QUERIES][2];
	static uint32_t work_before[TIMING_WORK_ROOM], work_after[TIMING_WORK_ROOM], early_start[TIMING_PASS_ROOM];
	uint64_t mask = vk.timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << vk.timestamp_bits) - 1, first = 0, previous = 0;
	double period = (double)vk.properties.limits.timestampPeriod * 1e-6, frame = 0.0, waited = 0.0;
	uint32_t index, pass, work, count, draws = 0;
	int have_first = 0, have_previous = 0;
	VkResult status;

	memset(result, 0, sizeof(*result));
	if (!timing.done || !timing.used)
		return 0;
	/* (the timestamps of the main command buffer all written: the frame is
	done; a draw's segment that was not played has none) */
	for (;;)
	{
		int ready = 1;

		status = vkGetQueryPoolResults(vk.device, timing.pool, 0, timing.used, sizeof(times[0]) * timing.used, times,
			sizeof(times[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
		if (status != VK_SUCCESS && status != VK_NOT_READY)
			return 0;
		for (index = 0; index < timing.used && ready; index++)
		{
			uint8_t what = timing.marks[index].what;

			if ((what == TIMING_START || what == TIMING_PASS || what == TIMING_EARLY_START || what == TIMING_EARLY_END) &&
				!times[index][1])
				ready = 0;
		}
		if (ready)
			break;
		if (waited >= seconds)
			return 0;
		{
			struct timespec pause = { 0, 200000 };

			nanosleep(&pause, NULL);
			waited += 0.0002;
		}
	}
	/* (the frame's first timestamp: its first submission's start, or the
	early commands' that submission runs before it) */
	for (index = 0; index < timing.used; index++)
	{
		uint8_t what = timing.marks[index].what;

		if ((what == TIMING_START || what == TIMING_EARLY_START) &&
			(!have_first || ((times[index][0] - first) & mask) > (mask >> 1)))
		{
			first = times[index][0];
			have_first = 1;
		}
	}
	for (pass = 0; pass < timing.pass_count; pass++)
	{
		memset(&timing.spans[pass], 0, sizeof(timing.spans[pass]));
		timing.spans[pass].kind = timing.passes[pass].label;
		timing.spans[pass].width = timing.passes[pass].width;
		timing.spans[pass].height = timing.passes[pass].height;
		early_start[pass] = UINT32_MAX;
	}
	/* the passes: each from the timestamp before it, in its submission; the
	early commands', from their start to their end */
	for (index = 0; index < timing.used; index++)
	{
		uint8_t what = timing.marks[index].what;

		pass = timing.marks[index].index;
		if (what == TIMING_EARLY_START)
		{
			early_start[pass] = index;
			continue;
		}
		if (what == TIMING_EARLY_END)
		{
			if (early_start[pass] == UINT32_MAX)
				continue;
			timing.spans[pass].start_ms = (double)((times[early_start[pass]][0] - first) & mask) * period;
			timing.spans[pass].end_ms = (double)((times[index][0] - first) & mask) * period;
			timing.spans[pass].ms = (double)((times[index][0] - times[early_start[pass]][0]) & mask) * period;
			frame += timing.spans[pass].ms;
			continue;
		}
		if (what == TIMING_START)
		{
			previous = times[index][0];
			have_previous = 1;
			continue;
		}
		if (what != TIMING_PASS || !have_previous)
			continue;
		timing.spans[pass].start_ms = (double)((previous - first) & mask) * period;
		timing.spans[pass].end_ms = (double)((times[index][0] - first) & mask) * period;
		timing.spans[pass].ms = (double)((times[index][0] - previous) & mask) * period;
		frame += timing.spans[pass].ms;
		previous = times[index][0];
	}
	/* the named work's timestamps (UINT32_MAX: none) */
	for (work = 0; work < timing.work_count; work++)
		work_before[work] = work_after[work] = UINT32_MAX;
	for (index = 0; index < timing.used; index++)
	{
		work = timing.marks[index].index;
		if (work >= timing.work_count || !times[index][1])
			continue;
		if (timing.marks[index].what == TIMING_WORK_BEFORE)
			work_before[work] = index;
		else if (timing.marks[index].what == TIMING_WORK_AFTER)
			work_after[work] = index;
	}
	/* the results: each pass as it is, but work outside passes (and the
	early commands) split into the named work its span holds, in order (a
	piece's work is in one command buffer, recorded in the order it runs),
	and the rest under its own name, last */
	count = 0;
	for (pass = 0; pass < timing.pass_count; pass++)
	{
		const struct xgpu_vulkan_pass_time *span = &timing.spans[pass];
		double rest = span->ms;

		for (work = 0; timing.passes[pass].outside && work < timing.work_count; work++)
		{
			struct xgpu_vulkan_pass_time *named = &timing.results[count];
			double start, end;

			if (work_before[work] == UINT32_MAX || work_after[work] == UINT32_MAX)
				continue;
			start = (double)((times[work_before[work]][0] - first) & mask) * period;
			end = (double)((times[work_after[work]][0] - first) & mask) * period;
			if (start < span->start_ms || end > span->end_ms || end < start)
				continue;
			memset(named, 0, sizeof(*named));
			named->kind = timing.works[work];
			named->start_ms = start;
			named->end_ms = end;
			named->ms = (double)((times[work_after[work]][0] - times[work_before[work]][0]) & mask) * period;
			rest -= named->ms;
			count++;
		}
		timing.results[count] = *span;
		timing.results[count].ms = rest;
		timing.result_of[pass] = count++;
	}
	/* the draws: each its own time, in the pass whose span holds its end */
	for (index = 0; index + 1 < timing.used; index++)
	{
		if (timing.marks[index].what == TIMING_DRAW_BEFORE && timing.marks[index + 1].what == TIMING_DRAW_AFTER &&
			timing.marks[index + 1].index + 1 > draws)
			draws = timing.marks[index + 1].index + 1;
	}
	if (draws > timing.draw_capacity)
	{
		uint32_t *grown_pass = realloc(timing.draw_pass, draws * sizeof(*grown_pass));
		double *grown_ms;

		if (grown_pass)
			timing.draw_pass = grown_pass;
		grown_ms = realloc(timing.draw_ms, draws * sizeof(*grown_ms));
		if (grown_ms)
			timing.draw_ms = grown_ms;
		if (!grown_pass || !grown_ms)
			return 0;
		timing.draw_capacity = draws;
	}
	for (index = 0; index < draws; index++)
	{
		timing.draw_pass[index] = UINT32_MAX;
		timing.draw_ms[index] = 0.0;
	}
	for (index = 0; index + 1 < timing.used; index++)
	{
		uint32_t draw = timing.marks[index].index;
		double end;

		if (timing.marks[index].what != TIMING_DRAW_BEFORE || timing.marks[index + 1].what != TIMING_DRAW_AFTER ||
			!times[index][1] || !times[index + 1][1] || !have_first)
			continue;
		/* (a draw handed on in pieces: their times summed) */
		timing.draw_ms[draw] += (double)((times[index + 1][0] - times[index][0]) & mask) * period;
		end = (double)((times[index + 1][0] - first) & mask) * period;
		for (pass = 0; pass < timing.pass_count; pass++)
		{
			if (!timing.passes[pass].outside && end > timing.spans[pass].start_ms && end <= timing.spans[pass].end_ms)
			{
				if (timing.draw_pass[draw] == UINT32_MAX)
					timing.results[timing.result_of[pass]].draws++;
				timing.draw_pass[draw] = timing.result_of[pass];
				break;
			}
		}
	}
	snprintf(timing.note, sizeof(timing.note), "Vulkan timestamps at the bottom of the pipeline about each draw "
		"(period %.3f ns, %u valid bits): overlapping draws are drawn one after another, so a draw's ms is its own "
		"and the timed frame is slower than untimed; a tiler's draws are shaded at the pass's end. Named work outside "
		"passes (kernels launched, DLSS RR, the scene's builds) timed about each; the early commands a pass",
		(double)vk.properties.limits.timestampPeriod, vk.timestamp_bits);
	result->frame_ms = frame;
	result->passes = timing.results;
	result->pass_count = count;
	result->draw_pass = timing.draw_pass;
	result->draw_ms = timing.draw_ms;
	result->draw_count = draws;
	result->note = timing.note;
	return frame > 0.0;
}

