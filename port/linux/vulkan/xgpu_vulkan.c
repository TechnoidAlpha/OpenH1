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

#include "xgpu_vulkan.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_fsr4.h"
#include "xgpu_vulkan_gpu.h"
#include "xgpu_vulkan_galaxy.h"
#include "xgpu_vulkan_kernel_times.h"
#include "xgpu_vulkan_loading.h"
#include "xgpu_vulkan_pacing.h"
#include "xgpu_vulkan_framegen.h"
#include "xgpu_vulkan_post.h"
#include "xgpu_vulkan_post_shaders.h"
#include "host.h"
#include "host_load_trace.h"
#include "host_render_stream.h"
#include "../src/loading_presentation.h"
#include "../src/loading_art.h"
/* (the reference's xgpu_hdr_sdr_pixel: the screenshot key's pictures) */
#define XGPU_HDR_REFERENCE
#include "../src/xgpu_hdr.h"
#include "../src/xgpu_stream.h"

#ifdef _WIN32
/* (the 64-bit Windows host: Windows's loader, vulkan-1.dll). Not with the
guest's headers (xgpu.h, xgpu_backend.h, xgpu_shader.h, xgpu_spirv.h): their
platform.h (xgpu_vulkan_platform.h) types DWORD as the guest's 4 bytes,
Windows's as unsigned long, so this file reaches them through
xgpu_vulkan.h's functions (xgpu_vulkan_stream.c's) */
#include <windows.h>
#else
#include <dirent.h>
#include <dlfcn.h>
#endif
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <pthread/qos.h>
#elif !defined(_WIN32)
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#ifdef __ANDROID__
/* port/android/host/host_main.c: display.render_scale */
float host_app_render_scale(void);
#endif

/* ---------- the functions (loaded at run time) */

#define GLOBAL_FUNCTIONS(F) \
	F(vkCreateInstance) F(vkEnumerateInstanceExtensionProperties) F(vkEnumerateInstanceLayerProperties) \
	F(vkEnumerateInstanceVersion)

#define INSTANCE_FUNCTIONS(F) \
	F(vkEnumeratePhysicalDevices) F(vkGetPhysicalDeviceProperties) \
	F(vkGetPhysicalDeviceFeatures2) F(vkGetPhysicalDeviceQueueFamilyProperties) \
	F(vkGetPhysicalDeviceProperties2) F(vkGetPhysicalDeviceMemoryProperties) F(vkGetPhysicalDeviceMemoryProperties2) \
	F(vkGetPhysicalDeviceFormatProperties) F(vkCreateDevice) \
	F(vkGetDeviceProcAddr) F(vkEnumerateDeviceExtensionProperties) F(vkDestroyInstance)

#define SURFACE_FUNCTIONS(F) \
	F(vkGetPhysicalDeviceSurfaceSupportKHR) F(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
	F(vkGetPhysicalDeviceSurfaceFormatsKHR) F(vkGetPhysicalDeviceSurfacePresentModesKHR) F(vkDestroySurfaceKHR)

#define DEBUG_FUNCTIONS(F) \
	F(vkCreateDebugUtilsMessengerEXT) F(vkDestroyDebugUtilsMessengerEXT)

#define DEVICE_FUNCTIONS(F) \
	F(vkGetDeviceQueue) F(vkDeviceWaitIdle) F(vkQueueWaitIdle) F(vkQueueSubmit) F(vkDestroyDevice) \
	F(vkCreateCommandPool) F(vkDestroyCommandPool) F(vkResetCommandPool) F(vkAllocateCommandBuffers) \
	F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkAllocateMemory) F(vkFreeMemory) F(vkMapMemory) \
	F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements) F(vkBindBufferMemory) \
	F(vkCreateImage) F(vkDestroyImage) F(vkGetImageMemoryRequirements) F(vkBindImageMemory) \
	F(vkCreateImageView) F(vkDestroyImageView) F(vkCreateSampler) \
	F(vkCreateShaderModule) F(vkCreatePipelineCache) F(vkDestroyPipelineCache) F(vkMergePipelineCaches) \
	F(vkGetPipelineCacheData) F(vkCreateGraphicsPipelines) F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) \
	F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) \
	F(vkCreateDescriptorPool) F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) \
	F(vkUpdateDescriptorSets) F(vkCreateSemaphore) F(vkDestroySemaphore) F(vkWaitSemaphores) \
	F(vkGetSemaphoreCounterValue) F(vkCreateQueryPool) F(vkResetQueryPool) \
	F(vkGetQueryPoolResults) \
	F(vkCmdPipelineBarrier) F(vkCmdBeginRendering) F(vkCmdEndRendering) F(vkCmdBindPipeline) F(vkCmdSetViewport) \
	F(vkCmdSetScissor) F(vkCmdSetDepthBias) F(vkCmdSetBlendConstants) F(vkCmdSetStencilReference) \
	F(vkCmdSetPrimitiveTopology) F(vkCmdBindVertexBuffers) F(vkCmdBindIndexBuffer) F(vkCmdBindDescriptorSets) \
	F(vkCmdPushDescriptorSetKHR) \
	F(vkCmdDraw) F(vkCmdDrawIndexed) F(vkCmdClearAttachments) F(vkCmdCopyBuffer) F(vkCmdCopyBufferToImage) \
	F(vkCmdCopyImageToBuffer) F(vkCmdCopyImage) F(vkCmdBlitImage) F(vkCmdResolveImage) F(vkCmdClearColorImage) \
	F(vkCmdClearDepthStencilImage) F(vkCmdBeginQuery) F(vkCmdEndQuery) F(vkCmdWriteTimestamp) \
	F(vkCmdExecuteCommands) F(vkCreateComputePipelines) F(vkCmdDispatch) F(vkCmdPushConstants)

#define SWAPCHAIN_FUNCTIONS(F) \
	F(vkCreateSwapchainKHR) F(vkDestroySwapchainKHR) F(vkGetSwapchainImagesKHR) F(vkAcquireNextImageKHR) \
	F(vkQueuePresentKHR)

#define DECLARE(name) static PFN_##name name;
GLOBAL_FUNCTIONS(DECLARE)
INSTANCE_FUNCTIONS(DECLARE)
SURFACE_FUNCTIONS(DECLARE)
DEBUG_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
SWAPCHAIN_FUNCTIONS(DECLARE)
#undef DECLARE
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;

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
	F(vkCmdBeginQuery) F(vkCmdEndQuery) F(vkCmdWriteTimestamp) F(vkResetQueryPool) \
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

struct soft_commands
{
	/* the commands: each two words (which, and its bytes with these), then
	its record, whose arrays follow it */
	unsigned char *bytes;
	size_t used, size;
};

/* the lists of a submission's passes (all played, and free again, at the
submission: segments_play) */
#define SOFT_MOST 4096
static struct soft_commands soft_pool[SOFT_MOST];
static uint32_t soft_used;

static struct soft_commands *soft_of(VkCommandBuffer commands)
{
	uintptr_t at = (uintptr_t)commands - (uintptr_t)soft_pool;

	return at < sizeof(soft_pool) ? (struct soft_commands *)commands : NULL;
}

static VkCommandBuffer soft_begin(void)
{
	struct soft_commands *soft;

	if (soft_used == SOFT_MOST)
		host_fatal("vulkan: too many passes in a submission");
	soft = &soft_pool[soft_used++];
	soft->used = 0;
	return (VkCommandBuffer)soft;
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

static void soft_vkCmdBindPipeline(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipeline pipeline)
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

static void soft_vkCmdSetViewport(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkViewport *viewports)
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

static void soft_vkCmdSetScissor(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkRect2D *scissors)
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

static void soft_vkCmdSetDepthBias(VkCommandBuffer commands, float constant, float clamp, float slope)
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

static void soft_vkCmdSetBlendConstants(VkCommandBuffer commands, const float constants[4])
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

static void soft_vkCmdSetStencilReference(VkCommandBuffer commands, VkStencilFaceFlags faces, uint32_t reference)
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

static void soft_vkCmdSetPrimitiveTopology(VkCommandBuffer commands, VkPrimitiveTopology topology)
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

static void soft_vkCmdBindVertexBuffers(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkBuffer *buffers,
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

static void soft_vkCmdBindIndexBuffer(VkCommandBuffer commands, VkBuffer buffer, VkDeviceSize offset, VkIndexType type)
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

static void soft_vkCmdBindDescriptorSets(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout,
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
static void soft_vkCmdPushDescriptorSetKHR(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout,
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

static void soft_vkCmdPushConstants(VkCommandBuffer commands, VkPipelineLayout layout, VkShaderStageFlags stages,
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

static void soft_vkCmdDraw(VkCommandBuffer commands, uint32_t vertices, uint32_t instances, uint32_t first_vertex,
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

static void soft_vkCmdDrawIndexed(VkCommandBuffer commands, uint32_t indices, uint32_t instances, uint32_t first_index,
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

static void soft_vkCmdClearAttachments(VkCommandBuffer commands, uint32_t attachment_count,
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

static void soft_vkCmdBeginQuery(VkCommandBuffer commands, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags)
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

static void soft_vkCmdEndQuery(VkCommandBuffer commands, VkQueryPool pool, uint32_t query)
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

static void soft_vkCmdWriteTimestamp(VkCommandBuffer commands, VkPipelineStageFlagBits stage, VkQueryPool pool,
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
static void soft_vkCmdPipelineBarrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkPipelineStageFlags to,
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
static void soft_play(VkCommandBuffer commands, const struct soft_commands *soft)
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

/* (from here a pass's commands may be for a list: the driver's functions
by these) */
#define vkCmdBindPipeline(...) soft_vkCmdBindPipeline(__VA_ARGS__)
#define vkCmdSetViewport(...) soft_vkCmdSetViewport(__VA_ARGS__)
#define vkCmdSetScissor(...) soft_vkCmdSetScissor(__VA_ARGS__)
#define vkCmdSetDepthBias(...) soft_vkCmdSetDepthBias(__VA_ARGS__)
#define vkCmdSetBlendConstants(...) soft_vkCmdSetBlendConstants(__VA_ARGS__)
#define vkCmdSetStencilReference(...) soft_vkCmdSetStencilReference(__VA_ARGS__)
#define vkCmdSetPrimitiveTopology(...) soft_vkCmdSetPrimitiveTopology(__VA_ARGS__)
#define vkCmdBindVertexBuffers(...) soft_vkCmdBindVertexBuffers(__VA_ARGS__)
#define vkCmdBindIndexBuffer(...) soft_vkCmdBindIndexBuffer(__VA_ARGS__)
#define vkCmdBindDescriptorSets(...) soft_vkCmdBindDescriptorSets(__VA_ARGS__)
#define vkCmdPushDescriptorSetKHR(...) soft_vkCmdPushDescriptorSetKHR(__VA_ARGS__)
#define vkCmdPushConstants(...) soft_vkCmdPushConstants(__VA_ARGS__)
#define vkCmdDraw(...) soft_vkCmdDraw(__VA_ARGS__)
#define vkCmdDrawIndexed(...) soft_vkCmdDrawIndexed(__VA_ARGS__)
#define vkCmdClearAttachments(...) soft_vkCmdClearAttachments(__VA_ARGS__)
#define vkCmdBeginQuery(...) soft_vkCmdBeginQuery(__VA_ARGS__)
#define vkCmdEndQuery(...) soft_vkCmdEndQuery(__VA_ARGS__)
#define vkCmdWriteTimestamp(...) soft_vkCmdWriteTimestamp(__VA_ARGS__)
#define vkCmdPipelineBarrier(...) soft_vkCmdPipelineBarrier(__VA_ARGS__)

/* (VK_EXT_hdr_metadata's, where the device has it) */
static PFN_vkSetHdrMetadataEXT vkSetHdrMetadataEXT;
#ifdef VK_NV_low_latency2
/* (NVIDIA Reflex / VK_NV_low_latency2, where the device has it) */
static PFN_vkSetLatencySleepModeNV vkSetLatencySleepModeNV;
static PFN_vkLatencySleepNV vkLatencySleepNV;
static PFN_vkSetLatencyMarkerNV vkSetLatencyMarkerNV;
#endif
#ifdef VK_EXT_external_memory_host
/* (VK_EXT_external_memory_host: the command stream's ring wrapped without copying) */
static PFN_vkGetMemoryHostPointerPropertiesEXT vkGetMemoryHostPointerPropertiesEXT;
#endif
static PFN_vkGetImageMemoryRequirements2 vkGetImageMemoryRequirements2_fn;

/* display.hdr's half (docs/hdr.md) is the desktop's: Android's displays
and the VR mode's headsets draw SDR, and their devices are asked for
nothing more */
#if !defined(__ANDROID__) && !defined(HALO_VR)
#define HDR_POSSIBLE 1
#else
#define HDR_POSSIBLE 0
#endif

/* ---------- sizes */

/* submissions whose resources are kept until the GPU is done with them */
#define SLOTS 16
/* vkAcquireNextImageKHR's wait, in parts; the wait after which the stall is
noted */
#define ACQUIRE_PART_NS 100000000ull
#define ACQUIRE_STALL_NS 2000000000ull
/* a wait for the GPU that has not ended by this is reported (serial_wait):
what the submission it waits for held, still waited for */
#define SERIAL_STALL_NS 10000000000ull
/* the named work a submission's report lists (serial_stalled) */
#define SLOT_WORKS 48
#define SLOT_WORK_NAME 40
/* the upload ring (runtime vk.ring_size: 128 MB default, 256 MB on >= 4 GB ReBAR) */
#define RING_SIZE_DEFAULT (128u << 20)
#define RING_SIZE_REBAR (256u << 20)
#define RING_REBAR_HEAP_LEAST ((VkDeviceSize)4u << 30)
/* (bytes past the ring's end, read by none, so that every range of the
ring is inside the buffer through the constants' descriptor: draw_set_make) */
#define RING_TAIL (384u * 16)
/* images' memory, in blocks of this (larger images have their own) */
#define BLOCK_SIZE (64u * 1024 * 1024)
#define SAMPLER_CACHE 1024
#define PIPELINE_BUCKETS 4096
#define SHADER_BUCKETS 1024
/* the fixed programs' modules, found by their words' address
(xgpu_vulkan_shader_constant) */
#define CONSTANT_SHADERS 128
/* frames whose visibility tests may be in flight, and the queries a frame
has (a test can be several, one for each pass it spans) */
#define QUERY_FRAMES 4
/* Timestamp intervals may span several submissions; never reuse an
in-flight pair, and skip samples rather than wait if all pairs are busy. */
#define GPU_TIME_FRAMES 32
#define QUERIES_A_FRAME 8192
/* texture descriptor sets a submission's pool has, before another pool */
#define SETS_A_POOL 1024
/* the texture sets kept from one submission to the next, and their buckets,
by what they have */
#define TEXTURE_SETS_KEPT 4096
#define TEXTURE_SET_BUCKETS 4096

/* ---------- memory */

struct free_range
{
	VkDeviceSize offset, size;
};

struct block
{
	VkDeviceMemory memory;
	VkDeviceSize size;
	uint32_t type;
	struct free_range *free;
	uint32_t free_count, free_capacity;
	struct block *next;
};

struct allocation
{
	struct block *block;
	VkDeviceMemory memory;
	VkDeviceSize offset, size;
	/* a dedicated allocation (block NULL): its memory is its own */
};

/* ---------- resources */

struct xgpu_vulkan_image
{
	struct xgpu_vulkan_image_description description;
	VkImage image;
	VkFormat format;
	VkImageAspectFlags aspect;
	struct allocation memory;
	/* sampled (depth alone for a depth/stencil image), an array's first
	layer sampled as 2D, a depth/stencil image's stencil sampled
	(XGPU_VULKAN_IMAGE_2D_STENCIL), and attachment views (made on their
	first use) */
	VkImageView sampled, sampled_2d, sampled_stencil;
	VkImageView *attachments;
	uint32_t attachment_count;
	/* a vertex stage samples it (xgpu_vulkan_image_vertex_read) */
	int vertex_read;
	/* the number of the main command buffer's last transfer that read or
	wrote it (0: none; "the transfers a pass waits for") */
	uint64_t transfer;
	/* the submission whose recording last used it (draws, copies) */
	uint64_t used;
	/* its number, never given to another image: a texture set is cached
	by its images' addresses and numbers, so an image made where a
	destroyed one was is never given the destroyed one's sets */
	uint64_t number;
	/* its texels' stamp (xgpu_vulkan_image_content): a number never given
	before, new as it is made and at each write outside the passes (an
	upload, its levels made, a copy into it) */
	uint64_t content;
	/* HALO_VULKAN_DISCARDS (the passes' stores chosen at the submission):
	the last pass of the submission being recorded (pass_serial) that has
	it as an attachment (its segment, plus one: 0 none), and which of the
	pass's attachments it is (0 colour, 1 depth and stencil); the number
	of segments when the submission last used it otherwise (its
	use_serial); the frame of its first use, plus one; the frames in a
	row whose first use cleared it whole, by aspect (colour or depth,
	stencil), and whether what it held at the last frame's end was
	discarded; and whether it is a transient attachment (its samples in
	lazily allocated memory, where the device has it) */
	uint64_t pass_serial, use_serial, first_use_frame;
	uint32_t pass_segment, use_mark;
	/* with discards: a count of what wrote it (passes with it as an
	attachment, copies, uploads, resolves into it); a multisampled
	image's last resolve, the number of the image it went into and both
	images' counts after it (xgpu_vulkan_image_resolve), and whether that
	resolve was in light (its samples each made the mean, #1227) or kept
	them as drawn (xgpu_vulkan_image_resolve_kept) */
	uint32_t writes, resolved_writes, resolved_into_writes;
	uint64_t resolved_into;
	uint8_t resolved_in_light;
	/* with aside passes: the chain of the passes put aside from whose
	pieces sampled it (its chain_number) */
	uint64_t aside_read;
	uint8_t pass_slot, clears[2], discarded[2], transient;
	/* made with VK_IMAGE_USAGE_STORAGE_BIT (xgpu_vulkan_image_storage) */
	uint8_t storage;
};

struct xgpu_vulkan_buffer
{
	VkBuffer buffer;
	struct allocation memory;
	void *mapped;
	uint32_t size;
	uint64_t used;
	/* with aside passes: the submission whose early commands copy its
	bytes from the buffer it took the place of (buffer_rename), and the
	last whose main commands wrote into it (which an early copy would
	come before: not renamed in it) */
	uint64_t renamed, ordered;
	/* serial of the last vkCmdCopyBuffer targeting this buffer */
	uint64_t written;
	/* a descriptor set made once names it (the draws' set: the enhanced
	dynamic lights' block, the visibility counts): never renamed, which
	would leave the set naming the buffer it took the place of, a spare
	that is reused or let go of while draws still read it */
	uint8_t named_by_set;
	/* the memory it is made in, buffer_make's host: BUFFER_HOST, or
	BUFFER_MIRROR for the mirror's segments, BUFFER_DEVICE for lt2's */
	uint8_t host;
	uint8_t host_coherent, host_cached;
	/* what it was made for (a buffer that takes its place, buffer_rename,
	is made for the same: lt2's indirect dispatches read its device
	buffers) */
	VkBufferUsageFlags usage;
};

/* things let go of, freed once the GPU has passed their submission */
enum
{
	_garbage_image, _garbage_buffer, _garbage_view,
};

struct garbage
{
	int kind;
	uint64_t serial;
	uint64_t async_serial;
	VkImage image;
	VkImageView view;
	VkBuffer buffer;
	struct allocation memory;
};

/* what a texture set has: each stage's view and sampler as they are
written, and the number of the image the view is of (a destroyed image's
sets are never found, even by a view made with its handle; samplers are
never destroyed) */
struct texture_set_key
{
	VkImageView views[XGPU_VULKAN_TEXTURES];
	VkSampler samplers[XGPU_VULKAN_TEXTURES];
	uint64_t numbers[XGPU_VULKAN_TEXTURES];
};

struct texture_set_entry
{
	struct texture_set_key key;
	VkDescriptorSet set;
	/* the last submission that drew with it */
	uint64_t used;
	/* the next in its bucket (an index plus one; 0 ends it), and its
	bucket */
	uint32_t next, bucket;
};

/* a submission's own */
struct slot
{
	uint64_t serial;
	VkCommandPool pool;
	VkCommandBuffer main, early;
	VkDescriptorPool *descriptor_pools;
	uint32_t descriptor_pool_count, descriptor_pool_used;
	/* the pools allocated from since they were reset */
	uint32_t descriptor_pool_dirty;
	/* the upload ring's position its uploads end at */
	uint64_t ring_end;
	/* HALO_VULKAN_DISCARDS: the secondary command buffers allocated from
	its pool, and those used since it was reset */
	VkCommandBuffer *secondaries;
	uint32_t secondary_count, secondary_used;
	/* for a wait's report, should the GPU not finish it (serial_stalled):
	the frame it was recorded in, the semaphores its submission waited for
	and signalled besides the timeline, and the named work recorded into it
	in order (xgpu_vulkan_work_timed: each kernel launched, the scene's
	builds), each with how many times in a row, and the names past
	SLOT_WORKS */
	uint64_t frame;
	VkSemaphore waited, signalled;
	uint32_t buffers, work_count, works_dropped;
	char works[SLOT_WORKS][SLOT_WORK_NAME];
	uint32_t work_times[SLOT_WORKS];
};

/* HALO_VULKAN_DISCARDS: a piece of the main command buffer's work, in its
order, recorded into a secondary command buffer and put into the main one
at the submission: work outside a pass, or a pass's draws, whose
vkCmdBeginRendering is made only then, when what the later pieces do
with its attachments is known (segments_play) */
/* an image's aspects that make it a depth/stencil image (D24S8's both, a
stencil alone's one) */
#define DEPTH_STENCIL_ASPECTS (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)

struct pass_attachment
{
	/* NULL: none (or the image destroyed since) */
	struct xgpu_vulkan_image *image;
	/* (the depth's info is the stencil's but for its load) */
	VkRenderingAttachmentInfo info;
	VkAttachmentLoadOp stencil_load;
	/* by aspect (colour or depth, stencil): a later use needs what the
	pass stores; a later pass clears all of it first */
	uint8_t keep[2], killed[2];
	/* the view of the image resolved into as the pass ends
	(xgpu_vulkan_image_resolve) */
	VkImageView resolve_view;
};

/* (debug.kernel_times) what the work being recorded into a command buffer
is, for its timestamps' labels: nothing yet (a submission's start), the
early commands, work outside passes, a pass begun (no draws yet), a pass's
game draws (by the game renderer's category; a setting's whole), the
backend's own draws of a kind (xgpu_vulkan_draw's), named work (a kernel
launched, the scene's builds, a setting's: xgpu_vulkan_work_timed); its
label's number (xgpu_vulkan_kernel_label), made as it is first recorded */
enum { KT_NONE, KT_EARLY, KT_OUTSIDE, KT_PASS, KT_DRAWS, KT_DRAW_KIND, KT_NAMED };

struct kt_key
{
	const char *owner, *named;
	uint32_t category;
	uint8_t place, kind[3];
	/* (KT_DRAWS of a setting's) the pass draws into RGBA32_UINT */
	uint8_t integer;
	uint16_t label;
};

struct segment
{
	VkCommandBuffer commands;
	int pass;
	/* (debug.kernel_times) the work its commands end with; a pass's: its
	last piece's timestamp written in it, as it ended (the one after its
	stores then counts no more piece) */
	struct kt_key kt_key;
	int kt_ended;
	/* (debug.pass_times) the function that ended the pass, and the setting
	that owns it (xgpu_vulkan_pass_owner, as it began; NULL none) */
	const char *ended_by;
	const char *owner;
	/* (debug.pass_times) the game's renderer's category of its draws
	(xgpu_vulkan_pass_category's, plus one: 0 none): an unowned pass's
	label; without discards, of its draws since its last timestamp */
	uint32_t category;
	/* with aside passes: a pass that continues the chain's pass before it
	(piece), and a chain's first pass, the last of its pieces (its index
	plus one; segments_play) */
	int piece;
	uint32_t chain_last;
	/* the greatest number of the transfers recorded in it or, a pass's, of
	the images the pass uses ("the transfers a pass waits for") */
	uint64_t transfer;
	/* a pass's */
	VkRect2D area;
	uint32_t view_mask;
	/* the targets' first layer and views */
	uint32_t layer, views;
	struct pass_attachment color, depth;
	/* the colour attachments past the first (xgpu_vulkan_set_extra_targets:
	display.temporal_aa's motion the first of them, while the objects of a
	window draw), extra_count of them */
	struct pass_attachment extras[XGPU_VULKAN_EXTRA_TARGETS];
	uint32_t extra_count;
};

/* a frame's visibility tests: its queries, and the slot and area of each */
struct query_frame
{
	VkQueryPool pool;
	uint32_t count;
	uint16_t slots[QUERIES_A_FRAME];
	float areas[QUERIES_A_FRAME];
	/* the test each query is of (a test of several passes: several), and
	the game's number for it */
	uint32_t tests[QUERIES_A_FRAME];
	uint32_t numbers[QUERIES_A_FRAME];
	/* the slots of tests that drew in no pass (a count of 0), and their
	numbers */
	uint16_t empty[QUERIES_A_FRAME];
	uint32_t empty_numbers[QUERIES_A_FRAME];
	uint32_t empty_count;
	uint16_t counter_slots[XGPU_VULKAN_VISIBILITY_SLOTS];
	float counter_areas[XGPU_VULKAN_VISIBILITY_SLOTS];
	uint32_t counter_numbers[XGPU_VULKAN_VISIBILITY_SLOTS];
	uint32_t counter_count;
	/* the submission that ends the frame (0: the frame is being recorded),
	and the frame's number */
	uint64_t serial;
	uint64_t frame;
	int in_use;
};

#define PIPELINES_RECENT 8
struct pipeline_entry
{
	struct pipeline_entry *next;
	uint32_t hash;
	struct xgpu_vulkan_pipeline_description description;
	VkPipeline pipeline;
	int pending;
	/* (made apart from the draws, xgpu_vulkan_pipeline_ready's: not yet
	handed to the compilers, their queue full) */
	int waiting;
};

struct shader_entry
{
	struct shader_entry *next;
	uint64_t hash;
	size_t count;
	uint32_t *words;
	VkShaderModule module;
};

/* the rectangles a pass kept to the part of its target it covers remembers
as drawn, each apart (pass_clear_drawn): the shadow atlas's cells, 49 at
most */
#define PASS_CLEAR_DRAWN 64

static struct
{
	void *library;
	VkInstance instance;
	VkDebugUtilsMessengerEXT messenger;
	VkPhysicalDevice physical;
	VkPhysicalDeviceProperties properties;
	VkPhysicalDeviceMemoryProperties memory_properties;
	VkDevice device;
	VkQueue queue;
	uint32_t queue_family, timestamp_bits;
	/* dedicated async compute queue (async_family == UINT32_MAX if unavailable) */
	VkQueue async_queue;
	uint32_t async_family;
	VkSemaphore async_timeline;
	uint64_t async_serial, async_completed;
	VkCommandPool async_pools[SLOTS];
	VkCommandBuffer async_cmds[SLOTS];
	uint64_t async_serials[SLOTS];
	/* graphics serial at which each async slot was submitted (for per-fence async waits) */
	uint64_t async_graphics_serials[SLOTS];
	uint32_t async_slot;
	/* pending async timeline wait attached to the next graphics queue submit */
	uint64_t async_wait_serial;
	VkPipelineStageFlags async_wait_stage;
	/* scoped CONCURRENT sharing hints for resources accessed by the async compute queue */
	int async_image_hint;
	int async_images_concurrent;
	int async_buffer_hint;
	/* VK_KHR_ray_tracing_pipeline SBT properties when capabilities.ray_tracing_ser */
	uint32_t ser_handle_size, ser_base_align, ser_handle_align;
	/* Vulkan 1.2 descriptor indexing bindless UPDATE_AFTER_BIND enabled */
	int update_after_bind;
	/* AMD RDNA Vulkan 1.3 subgroupSizeControl Wave32 for divergent RT compute */
	int prefer_wave32;
	/* the chosen device's place among those the loader lists (physical_choose) */
	uint32_t gpu_index, gpu_count;
	/* an NVIDIA or AMD adapter Windows lists that Vulkan does not (#1283;
	physical_choose's; "" none) */
	char adapter_missing[64];
	/* why, in a few words (adapter_missing_explain's) */
	char adapter_missing_why[32];
	/* the usable devices physical_choose found (none in VR, whose runtime
	gives its own), for Settings' GRAPHICS CARD: xgpu_vulkan_gpus */
	struct xgpu_stream_gpus gpus;
	int validation;
	uint32_t validation_messages;

	struct xgpu_vulkan_capabilities capabilities;
	VkFormat depth_format;
	/* XGPU_VULKAN_FORMAT_S8's: S8_UINT where the device draws into it,
	else the depth's (depth_format_choose) */
	VkFormat stencil_format;
	/* NVIDIA's own driver (its anisotropic filtering: anisotropic_bias) */
	int nvidia;
	/* cube maps sampled face by face (VK_EXT_non_seamless_cube_map) */
	int non_seamless;
	/* display.hdr's interlocked draws: the targets they write as storage
	images made uncompressed (VK_EXT_image_compression_control); and one
	drawn whose writes the pass's other commands have not yet been made to
	see (color_stores_seen) */
	int compression_control, color_stored;

	/* memory blocks for images, by memory type */
	struct block *blocks;
	/* the last number given to an image, and the last texels' stamp
	(xgpu_vulkan_image_content) */
	uint64_t image_number, image_contents;

	/* the timeline: the next submission's number, the last done */
	VkSemaphore timeline;
	uint64_t serial;
	uint64_t completed;
	struct slot slots[SLOTS];
	struct slot *slot;
	int recording, early_recording;
	/* the early command buffer holds work of this submission's (not only
	the frame's GPU time's first timestamp) */
	int early_work;
	/* a barrier names the vertex stages only after a write they can read
	(AFTER_IMAGE_STAGES; HALO_VULKAN_NARROW_BARRIERS=0: after every write) */
	int narrow_barriers;
	/* MSAA's resolve in light not drawn (resolve_in_light;
	HALO_VULKAN_RESOLVE_LIGHT=0: the codes averaged, to measure its cost) */
	int no_resolve_light;
	/* the transfers a pass waits for (HALO_VULKAN_PASS_TRANSFERS=0: each
	transfer's own barrier, for every pass after it): the main command
	buffer's transfers numbered as they are recorded, the greatest number
	played into it, and the greatest a barrier has put before the passes */
	int pass_transfers;
	uint64_t transfers, transfers_played, transfers_ordered;
	/* the targets' and the copied textures' memory their own ("memory of its
	own"; HALO_VULKAN_OWN_MEMORY=0: in the blocks, as any image's) */
	int own_memory;
	/* the ring's and the mirror's memory in the device's memory the CPU
	writes through a large window (resizable BAR, "bar memory"): its type,
	-1 if none or if the host's memory is the device's already; which of
	the two it takes (BAR_RING, BAR_MIRROR; HALO_VULKAN_BAR_UPLOADS) */
	int bar_type;
	int bar_uploads;
	/* integrated GPU (unified memory architecture): device-local memory
	that is also host-visible and coherent is mapped best-effort so idle
	buffer writes can bypass the staging ring */
	int uma;
	/* HALO_VK_DIRECT_BUFFER_WRITE=0: disable direct CPU writes to idle mapped buffers */
	int no_direct_buffer_write;
	/* (VK_EXT_memory_budget on the device: the heaps' budgets told, so a
	buffer that would take bar memory past its heap's budget is in the
	host's memory instead: xgpu_vulkan_bar_type) */
	int memory_budget;
	/* (the push descriptor extension: the four per-draw textures are pushed rather
	than kept as descriptor sets (HALO_VULKAN_PUSH_TEXTURES=0: kept sets) */
	int push_textures;
	/* (VK_EXT_opacity_micromap enabled with the ray queries: xgpu_vulkan_rt.c) */
	int micromaps;
	/* what the next submission's first barrier must still be for, as it was
	without the numbers: a barrier for the vertex stages that no pass of its
	submission came after (a buffer's upload; the early commands' end, in a
	submission of no pass), a transfer with no number */
	int vertex_barrier_unused, transfer_unnumbered, barrier_carried;
	uint32_t passes_recorded;

	/* the upload ring: its buffer, mapped, its runtime size, and the running
	count of bytes given out (its position: modulo its size) */
	VkBuffer ring;
	struct allocation ring_memory;
	unsigned char *ring_mapped;
	uint32_t ring_size;
	uint64_t ring_head, ring_free_from;

	/* zero-copy guest command stream ring (VK_EXT_external_memory_host):
	inline dynamic vertices, immediate draws, and indices are bound directly
	from the guest ring without copying into vk.ring; safe because the host
	advances ring->released only after the frame's GPU fence completes */
	int external_memory_host;
	VkDeviceSize host_pointer_alignment;
	VkBuffer stream_ring;
	VkDeviceMemory stream_ring_memory;
	const unsigned char *stream_ring_ptr;
	uint32_t stream_ring_size;

	struct garbage *garbage;
	uint32_t garbage_count, garbage_capacity;

	/* the readback buffer (read_pixels) */
	VkBuffer readback;
	struct allocation readback_memory;
	unsigned char *readback_mapped;
	VkDeviceSize readback_size;

	VkDescriptorSetLayout draw_layout, texture_layout, host_pass_ext_layout;
	VkPipelineLayout pipeline_layout, host_pass_layout;
	VkDescriptorPool draw_pool;
	VkDescriptorSet draw_set;
	/* the draw set's other resources: the enhanced dynamic lights' block
	and cells, and the visibility counters (unused by the flat game) */
	struct xgpu_vulkan_buffer *lights_block, *samples;
	struct xgpu_vulkan_image *lights_cells;
	/* the cells uploaded since lights_cells was made (else they are all
	uploaded, whatever changed) */
	int lights_cells_uploaded;
	VkSampler stand_in_sampler;
	struct xgpu_vulkan_image *stand_ins[4];
	/* Presentation owns this image across loading frames, independently
	of the guest's render targets and map allocations. */
	struct xgpu_vulkan_image *loading_image;
	struct xgpu_vulkan_image *loading_art_image;
	/* the caption over it, at the loading image's pixels
	(loading_art_caption_shown) */
	struct xgpu_vulkan_image *loading_caption_image;
	struct loading_art loading_art;
	/* the sharp frame drawn by the GPU (loading_art.h's "drawn by the GPU",
	xgpu_vulkan_post_loading): the trail and glint, the table, the still
	layers, the words, the picture at its own size, the caption's texels,
	and the frame under a caption; which load's layers, which step's trail
	and which caption the images hold; and the trail's staging memory */
	struct xgpu_vulkan_image *loading_dynamic, *loading_table, *loading_still, *loading_words, *loading_source,
		*loading_caption_texels, *loading_frame;
	unsigned int loading_still_serial, loading_steps, loading_caption_serial;
	int loading_table_valid;
	uint8_t *loading_staging;
	/* the last loading image held VR's stereo pair (loading_presentation.h) */
	int loading_stereo_drawn;

	VkPipelineCache pipeline_cache;
	/* (Vulkan 1.3 pipelineCreationCacheControl enabled: externally synchronized
	per-worker caches and FAIL_ON_PIPELINE_COMPILE_REQUIRED probes) */
	int pipeline_cache_control;
	/* (nonzero once vk.pipeline_cache holds valid data from disk or compiled
	pipelines; read atomically by worker threads before probing) */
	int pipeline_cache_has_data;
	/* (display.temporal_aa "fsr": the device has what AMD FSR's passes need) */
	int fsr_features;
	uint64_t pipeline_count;
	/* the pipelines made (their compilation finished), and their count
	when the cache was last written */
	uint64_t pipelines_made, pipelines_saved;
	/* pipelines made in the pipeline cache besides the compilers' (lt2's
	kernels: xgpu_vulkan_pipeline_cache_grew), monotonically counted */
	uint64_t pipelines_other, pipelines_other_saved;
	char cache_path[1024];
	/* Deterministic FNV-1a layout schema digest recorded by layouts_make() and
	combined with capabilities/version in pipeline_cache_schema_hash() */
	uint32_t layout_schema_hash, schema_hash;
	/* Published pipelines compiled against vk.host_pass_layout (a small set:
	terrain_clutter and future host-owned G-buffer passes), so xgpu_vulkan_draw
	selects the right VkPipelineLayout without extra caller state */
	VkPipeline *host_pass_pipelines;
	uint32_t host_pass_pipeline_count, host_pass_pipeline_capacity;
	struct pipeline_entry *pipelines[PIPELINE_BUCKETS];
	/* the pipelines last found, as the render owner looks them up
	(pipeline_find_apart): a frame's draws go back and forth between a few
	(the world's, its decals', the transparents'), each found again by a
	compare (its first bytes, the shaders, mostly differ), not the
	description's hash and its bucket's walk. Here, not static, so that
	they go with the table when vk is cleared (xgpu_vulkan_initialize_undo):
	never a pipeline of a device let go of */
	struct pipeline_entry *pipelines_recent[PIPELINES_RECENT];
	uint32_t pipelines_recent_next;
	/* (told of each pipeline asked for the first time:
	xgpu_vulkan_pipeline_watch) */
	void (*pipeline_watch)(const struct xgpu_vulkan_pipeline_description *description);
	struct shader_entry *shaders[SHADER_BUCKETS];
	struct
	{
		const uint32_t *words;
		size_t count;
		VkShaderModule module;
	} constant_shaders[CONSTANT_SHADERS];
	uint32_t constant_shader_count;
	/* the shaders of the clears of some of the colour's channels, and of
	the MSAA resolve in light (resolve_in_light) */
	VkShaderModule clear_vertex, clear_pixel, resolve_pixel;
	struct
	{
		struct xgpu_vulkan_sampler_description description;
		VkSampler sampler;
	} samplers[SAMPLER_CACHE];
	uint32_t sampler_count;

	/* the targets bound, and the pass drawing into them */
	struct xgpu_vulkan_image *color, *depth;
	uint32_t layer, views;
	/* the colour attachments past the first of a pass into extras_of
	(xgpu_vulkan_set_extra_targets; display.temporal_aa's motion the first),
	extra_count of them (0 none) */
	struct xgpu_vulkan_image *extras[XGPU_VULKAN_EXTRA_TARGETS], *extras_of;
	uint32_t extra_count;
	int pass_active;
	/* (the pass has the extra attachments: draws' pipelines with them) */
	int pass_motion;
	uint32_t pass_width, pass_height;
	/* the pass began by a clear of XGPU_VULKAN_CLEAR_ALONE, its colour all
	cleared to this: the rectangles drawn or cleared again in it since (left,
	top, right, bottom), each apart, as the shadow atlas's cells are, and past
	PASS_CLEAR_DRAWN of them the box about the rest (none: right 0); the box
	about all those and the rectangles a later clear found as the pass's own
	clear left them, to which the pass (its segment) is kept */
	struct
	{
		int active;
		uint32_t segment;
		float color[4];
		int32_t drawn[PASS_CLEAR_DRAWN][4], drawn_rest[4], covered[4];
		uint32_t drawn_count;
	} pass_clear;
	/* the pass's draws sample its depth attachment (xgpu_vulkan_draw's
	reads_depth): it writes neither depth nor stencil, nor stores them */
	int pass_reads_depth;
	/* what the main command buffer has bound in this pass */
	VkPipeline bound_pipeline;
	/* and the rest of the state a draw sets, as the main command buffer
	has it (every pipeline has the same dynamic state; layouts switch between
	vk.pipeline_layout and vk.host_pass_layout with set 0 compatible and sets
	>= 1 invalidated on switch): set again only where it changes, as the
	driver's CPU time is much of a frame's on a phone's or a headset's GPU
	(xgpu_vulkan_draw); all of it unknown as a recording begins (dynamic set) */
	struct
	{
		int dynamic;
		struct xgpu_vulkan_dynamic_state last_dynamic;
		uint32_t last_pass_width, last_pass_height;
		VkViewport viewport;
		VkRect2D scissor;
		float depth_bias[2];
		float blend[4];
		uint32_t stencil_reference;
		VkPrimitiveTopology topology;
		VkPipelineLayout layout;
		uint8_t layout_kind;
		VkDescriptorSet sets[2];
		uint32_t offsets[2];
		/* (display.hdr's input set; display.ambient_occlusion "world"'s set;
		the ray-traced scene's hit set) */
		VkDescriptorSet input, occlusion, hits;
		VkBuffer vertices[XGPU_VULKAN_BINDINGS];
		VkDeviceSize vertex_offsets[XGPU_VULKAN_BINDINGS];
		VkBuffer indices;
		VkDeviceSize index_offset;
	} bound;
	VkDescriptorSet bound_textures;
	/* (the texture descriptors pushed in this command buffer) */
	struct xgpu_vulkan_texture pushed_textures[XGPU_VULKAN_TEXTURES];
	int pushed_textures_valid;
	struct xgpu_vulkan_texture last_textures[XGPU_VULKAN_TEXTURES];
	VkDescriptorSet last_texture_set;
	int last_texture_valid;
	/* the texture sets kept (texture_set), from a pool of their own, never
	reset: each bucket's first (an index plus one), and where the next one
	written again is looked for */
	VkDescriptorPool texture_set_pool;
	struct texture_set_entry *texture_sets;
	uint32_t texture_set_count, texture_set_hand;
	uint32_t texture_set_buckets[TEXTURE_SET_BUCKETS];

	/* visibility tests; the frames ended */
	volatile uint32_t *visibility_output;
	uint64_t frame;
	struct query_frame query_frames[QUERY_FRAMES];
	struct query_frame *queries;
	int test_active, sample_counting;
	/* the current test's queries (indices in queries), and the one begun */
	uint32_t test_queries[64];
	uint32_t test_query_count;
	uint8_t test_query_widths[64];
	int test_query_open;
	uint32_t test_number;

	VkQueryPool gpu_time_pool;
	struct
	{
		uint64_t serial;
		int used;
		/* the tag of the frame it ended in (xgpu_vulkan_gpu_time_tag) */
		uint32_t tag;
	} gpu_times[GPU_TIME_FRAMES];
	uint32_t gpu_time_current;
	int gpu_time_active, gpu_time_armed, gpu_time_failed;
	/* (xgpu_vulkan_frame_end) the frame's interval ends in its first
	present's submission, after the work it presents (present) */
	int gpu_time_present;
	/* (xgpu_vulkan_outside_current) the backend's work recorded so far (a
	recording, a pass or work outside passes begun), and the count and the
	commands of the last xgpu_vulkan_outside_begin */
	uint64_t outside_work, outside_begun;
	/* the open piece's close, before the next pass
	(xgpu_vulkan_outside_close_before_pass) */
	void (*outside_close)(void);
	VkCommandBuffer outside_begun_commands;
	/* the tag the interval ending next takes, and who is told each frame's
	own time (xgpu_vulkan_gpu_time_tag) */
	uint32_t gpu_time_tag;
	void (*gpu_frame_listener)(uint32_t tag, uint64_t nanoseconds);

	/* the window: its surface, and what makes it again (NULL: no window) */
	VkSurfaceKHR surface;
	VkSurfaceKHR (*surface_create)(VkInstance instance, void *context);
	void *surface_context;
	/* the app in the background (no surface), and a surface that could
	not be made again (logged once until it is) */
	int window_suspended, surface_failing;
	VkSwapchainKHR swapchain;
	VkFormat swapchain_format;
	VkExtent2D swapchain_extent;
	/* the surface's extent and transform as the swapchain was made for
	them (a SUBOPTIMAL present makes it again only if they changed), and
	the presents found SUBOPTIMAL since (the surface is asked again only
	every SUBOPTIMAL_CHECKS of them) */
	VkExtent2D surface_extent;
	VkSurfaceTransformFlagBitsKHR surface_transform;
	uint32_t suboptimal_presents;
	/* the presents left, after the window's size changed, at which the
	surface is asked again (RESIZE_CHECKS) */
	uint32_t resize_checks;
	/* quarter turns clockwise the frames are drawn turned by, for a
	swapchain made for the display's own way up (preTransform: Android's
	pre-rotation); and what turns them (NULL: none, the compositor turns
	them) */
	int swapchain_turns;
	struct xgpu_vulkan_image *(*rotate)(struct xgpu_vulkan_image *image, int quarter_turns);
	/* display.picture_position: the picture's top in a taller window, in
	its pixels, plus 1; 0 centered (xgpu_vulkan_picture_top; any thread) */
	int picture_top;
	VkImage swapchain_images[8];
	VkImageView swapchain_views[8][4];
	struct xgpu_vulkan_image swapchain_targets[8];
	int swapchain_direct;
	uint8_t swapchain_target_format;
	uint32_t swapchain_image_count;
	VkSemaphore acquired[SLOTS], presentable[8];
	/* the swapchain made with display.frame_generation's image more */
	int framegen_images;
	int swapchain_stale;
	VkPresentModeKHR present_mode;
	/* debug.vulkan_present_mode's, plus one (0: none asked, the interval's
	choice) */
	int present_mode_asked;
	/* (any thread, atomic) the window's size in pixels, width in the upper
	half, and whether it changed since the render thread last looked; the
	swap interval asked for, plus one (0: none asked) */
	uint64_t window_size;
	uint32_t window_resized, interval_asked, window_hidden;
	/* the swap interval: 0 not waiting for the display, else the refreshes
	each frame is shown for (FIFO; the swapchain's present mode is made for
	0 or more) */
	int interval;
	/* display.low_latency (any thread, atomic: 0 auto, 1 on, 2 off, 3 VRR, 4 VRR
	with display.low_latency off), and
	whether the game is paced by the display now (xgpu_vulkan_pacing.c);
	the device has VK_KHR_present_id and VK_KHR_present_wait, and
	VK_GOOGLE_display_timing */
	uint32_t low_latency;
	int paced, present_wait, display_timing;
	/* NVIDIA Reflex (VK_NV_low_latency2): device support, active sleep mode
	(-1 unset, 0 off, 1 on), sleep timeline semaphore, monotonic sleep value,
	active frame's Reflex presentID (render thread), and lock guarding
	reflex_swapchain across guest sleep/marker calls and swapchain teardown */
	int low_latency2, reflex_mode, reflex_fg, reflex_submit_oob;
	VkSemaphore reflex_semaphore;
	uint64_t reflex_sleep_value, reflex_frame_id;
	pthread_mutex_t reflex_lock;
	pthread_cond_t reflex_idle;
	int reflex_lock_init, reflex_in_flight;
	VkSwapchainKHR reflex_swapchain;
	/* the frames ahead of the GPU the stream is told, and one
	(frames_ahead_update; 0: none told) */
	int frames_ahead;

	/* display.hdr: the input attachments' set layout (the pipeline
	layout's third set, where draws can read their colour attachment);
	the input set of the attachment view bound, written for the
	submission of that number (the slot's pools have it) */
	VkDescriptorSetLayout input_layout;
	VkDescriptorSet input_set;
	VkImageView input_view;
	uint64_t input_serial;
	/* display.ambient_occlusion "world": its set's layout (the pipeline
	layout's fourth set, XGPU_VULKAN_SET_OCCLUSION; the third an empty one
	where draws cannot read their colour attachment), and its set, written
	for the submission of that number with the field and block of
	xgpu_vulkan_world_ao.c's number */
	VkDescriptorSetLayout occlusion_layout, empty_layout;
	VkDescriptorSet occlusion_set;
	/* display.shadows "ray_traced": the dynamic lights' shadows' mask the
	occlusion's sets name (NULL: the stand-in, a 1x1 of every light seen:
	xgpu_vulkan_light_shadows_set) */
	struct xgpu_vulkan_image *light_shadows, *light_shadows_stand_in;
	/* the enhanced flashlight's shadow map (flashlight_shadow_make) */
	struct xgpu_vulkan_image *flashlight_shadow;
	/* display.rt_bounce: the bounced light the occlusion's sets name (NULL:
	the stand-in, a 1x1 of none: xgpu_vulkan_rt_bounce_set) */
	struct xgpu_vulkan_image *rt_bounce, *rt_bounce_stand_in;
	/* the forward receivers' light table (xgpu_spirv.c's lt_table_*): an
	empty one, a table of no light, since lt2 has none */
	struct xgpu_vulkan_image *lt_table_stand_in;
	/* the ray-traced lighting's light grid the occlusion's sets name (NULL:
	the bounced light's stand-in, a 1x1 of zeros: no light, nothing lit
	live) */
	struct xgpu_vulkan_image *lt_grid;
	/* forward glass's own reflections (xgpu_vulkan_lt_glass_set) */
	struct xgpu_vulkan_image *lt_glass;
	/* the sky map (xgpu_vulkan_lt_sky_set) */
	struct xgpu_vulkan_image *lt_sky;
	/* lt2's light's readers' images (xgpu_vulkan_lt2_read_set) */
	struct xgpu_vulkan_image *lt2_read[XGPU_VULKAN_LT2_READS];
	/* PT model cubemap roughness/tint table (xgpu_vulkan_pt_cubes_set) */
	struct xgpu_vulkan_buffer *pt_cubes, *pt_cubes_stand_in;
	uint64_t occlusion_serial, occlusion_world_number;
	/* the window's display (any thread, atomic: HDR on, its SDR white's
	and its headroom's bits, and whether they changed since the render
	thread looked); the front end's state; the HDR outputs the surface
	has (bits 1 << XGPU_HDR_OUTPUT_*), the swapchain's output, and what
	was last told of the display (-1: nothing yet). The swapchain is HDR
	where the instance has VK_EXT_swapchain_colorspace and the options an
	encode. */
	uint32_t window_hdr, window_sdr_white, window_headroom, window_hdr_changed;
	int hdr_active, hdr_mode, hdr_paper_white_nits, hdr_paper_white, hdr_ui_nits;
	/* (the camera's) its auto exposure, a test's alone (HALO_RT_AUTO_EXPOSURE=1:
	xgpu_vulkan_hdr_state); else its exposure is 1 */
	int hdr_auto_exposure;
	/* (display.temporal_aa "fsr" by AMD's FSR 4) the device made with
	hardware cooperative matrices (WMMA) and their conversions (device_make) */
	int fsr4_dot, fsr4_conversions;
	unsigned int surface_hdr;
	int hdr_output;
	int display_hdr_told, display_window_told;
	unsigned int display_surface_told;
	float display_headroom_told, display_white_told;
	int colorspaces, hdr_metadata;
	/* (the HDR metadata's peak and average last set: hdr_metadata_set) */
	float hdr_metadata_peak, hdr_metadata_average;
	/* a smaller frame scaled up sharply: the options allow it, and the
	front end asks for it (xgpu_vulkan_sharp_upscale, any thread:
	display.render_scale below 1); and the image nearest scales it into
	(present_sharp) */
	int sharp_upscale, sharp_wanted;
	/* display.hdr_sdr_curve's setting (XGPU_HDR_SDR_CURVE_*; any thread) */
	int hdr_sdr_curve;
	/* display.output_depth (#1152): the last frame presented was RGBA16,
	so an SDR swapchain is 10-bit where the surface lists one (render
	thread: present) */
	int deep_wanted;
	/* display.hdr_peak_nits (#1122; 0 the system's; any thread), and the
	display's black and full-frame peak in nits where the system reports
	them (Windows' DXGI: xgpu_vulkan_window_luminance; float bits, 0 none) */
	int hdr_peak_nits;
	uint32_t window_black, window_full_frame;
	/* display.hdr_gamut (#1124; any thread), and the gamut the display's
	primaries make (xgpu_hdr_gamut_target's, float bits; 0, P3's, where
	the system says none) */
	int hdr_gamut;
	uint32_t window_gamut;
	struct xgpu_vulkan_image *sharp_image;
	/* display.render_scale's 3D view scaled up by nearest before its
	linear stretch into the display's back buffer (xgpu_vulkan_image_stretch) */
	struct xgpu_vulkan_image *view_sharp_image;
	void (*display_hdr)(int hdr, float headroom, float white_nits, int white_reported);
	/* the frame's last pass (the options' encode: HDR's encoding,
	display.gamma's curve, the dither; NULL: none, or it could not be
	made) */
	struct xgpu_vulkan_image *(*encode)(struct xgpu_vulkan_image *image, const struct xgpu_hdr_frame *frame,
		uint8_t format, const struct xgpu_vulkan_output *output);
	struct xgpu_vulkan_image *(*encode_into)(struct xgpu_vulkan_image *image, const struct xgpu_hdr_frame *frame,
		uint8_t format, const struct xgpu_vulkan_output *output, struct xgpu_vulkan_image *target);
	/* display.gamma's setting (a float's bits; 0 or 1: none) */
	uint32_t gamma_setting;
	/* display.color_filter's (xgpu_hdr_color_filter_value's; 0 none) */
	uint32_t color_filter_setting;

	/* HALO_VULKAN_DISCARDS: the passes recorded into secondary command
	buffers, their stores chosen at the submission (deferred); the
	depth's and stencil's SAMPLE_ZERO resolve in a pass; multisampled
	images transient (1: in lazily allocated memory; 2: forced, in
	ordinary memory, to try the path on a desktop's GPU); the submission
	being made is the frame's last (frame_ending); the submission's
	segments, the last one's commands still being recorded outside a pass
	(segment_open); where the pass's commands go (the main command buffer
	without discards); a discarded attachment read, logged once */
	int deferred, depth_resolve, transient, frame_ending;
	/* HALO_VULKAN_SOFT_PASSES: with discards, the passes' draws kept as lists
	(soft_commands), not recorded into secondary command buffers */
	int soft_passes;
	/* (not the VR mode's, which times its own frames) each frame's GPU
	time and the time between frames' ends counted into the statistics
	(debug.gpu_stats logs them), and the GPU's time so far (nanoseconds:
	xgpu_vulkan_gpu_nanoseconds, a report's); the last frame's end */
	int frame_timing;
	double frame_ended;
	uint64_t gpu_nanoseconds;
	struct segment *segments;
	uint32_t segment_count, segment_capacity;
	int segment_open, discard_logged;
	VkCommandBuffer pass_commands;
	/* without discards: the pass being recorded (into the main command
	buffer) as a segment, for its timestamps' labels, and whether work
	outside passes was recorded since the last timestamp */
	struct segment direct_pass;
	int direct_outside;
	/* (debug.pass_times) the setting owning the passes begun from now on
	(xgpu_vulkan_pass_owner), and the one the direct work outside passes
	since the last timestamp began under */
	const char *pass_owner, *direct_outside_owner;
	/* (debug.pass_times) the category of the draws from now on
	(xgpu_vulkan_pass_category's, plus one: 0 none) */
	uint32_t pass_category;
	/* HALO_VULKAN_ASIDE (on with discards): passes put aside, before the
	pass they interrupt, which goes on in one rendering ("aside passes",
	below): the chain's first and last pieces (segment indices plus one;
	0: no chain), its number (aside_read), its targets; the outside work
	being recorded is a copy or an upload whose images are checked
	(main_commands); renamed buffers' spares */
	int aside, aside_allowed;
	uint32_t chain_head, chain_last;
	uint64_t chain_number;
	struct xgpu_vulkan_image *chain_color, *chain_depth;
	struct buffer_spare *spares;
	uint32_t spare_count, spare_capacity;

	struct xgpu_vulkan_statistics statistics;
} vk;

/* ---------- logging */

static const char *result_name(VkResult result)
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
static int check(VkResult result, const char *what)
{
	if (result >= 0)
		return 1;
	host_logf(HOST_LOG_ERROR, "vulkan: %s: %s (%d)", what, result_name(result), (int)result);
	if (result == VK_ERROR_DEVICE_LOST)
		host_fatal("vulkan: the device was lost");
	return 0;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL validation_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *context)
{
	(void)types;
	(void)context;
	/* (any thread: counted roughly) */
	if (vk.validation_messages++ < 1000)
		host_logf(severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? HOST_LOG_ERROR : HOST_LOG_WARN,
			"vulkan validation: %s", data->pMessage ? data->pMessage : "(no message)");
	return VK_FALSE;
}

static double seconds_now(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/* ---------- memory */

static int memory_type(uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags avoided)
{
	/* Never land in RADV's AMD device-uncached types (0x80) unless explicitly requested
	or no cached alternative exists. */
	const VkMemoryPropertyFlags avoid_uncached = avoided |
		((wanted & 0x00000080u) ? 0u : 0x00000080u);
	uint32_t index;

	for (index = 0; index < vk.memory_properties.memoryTypeCount; index++)
	{
		VkMemoryPropertyFlags flags = vk.memory_properties.memoryTypes[index].propertyFlags;

		if ((bits & (1u << index)) && (flags & wanted) == wanted && !(flags & avoid_uncached))
			return (int)index;
	}
	for (index = 0; index < vk.memory_properties.memoryTypeCount; index++)
	{
		VkMemoryPropertyFlags flags = vk.memory_properties.memoryTypes[index].propertyFlags;

		if ((bits & (1u << index)) && (flags & wanted) == wanted && !(flags & avoided))
			return (int)index;
	}
	for (index = 0; index < vk.memory_properties.memoryTypeCount; index++)
	{
		VkMemoryPropertyFlags flags = vk.memory_properties.memoryTypes[index].propertyFlags;

		if ((bits & (1u << index)) && (flags & wanted) == wanted)
			return (int)index;
	}
	return -1;
}

static int memory_dedicated_for(VkDeviceSize size, uint32_t type, VkImage dedicated_image, struct allocation *allocation)
{
	VkMemoryAllocateInfo info;
	VkMemoryDedicatedAllocateInfo dedicated;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	info.allocationSize = size;
	info.memoryTypeIndex = type;
	if (dedicated_image != VK_NULL_HANDLE)
	{
		memset(&dedicated, 0, sizeof(dedicated));
		dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
		dedicated.image = dedicated_image;
		info.pNext = &dedicated;
	}
	memset(allocation, 0, sizeof(*allocation));
	if (!check(vkAllocateMemory(vk.device, &info, NULL, &allocation->memory), "vkAllocateMemory"))
		return 0;
	allocation->size = size;
	return 1;
}

static int memory_dedicated(VkDeviceSize size, uint32_t type, struct allocation *allocation)
{
	return memory_dedicated_for(size, type, VK_NULL_HANDLE, allocation);
}

static void block_free_insert(struct block *block, VkDeviceSize offset, VkDeviceSize size)
{
	uint32_t at = 0, index;

	while (at < block->free_count && block->free[at].offset < offset)
		at++;
	/* (merged with its neighbours where they touch) */
	if (at > 0 && block->free[at - 1].offset + block->free[at - 1].size == offset)
	{
		block->free[at - 1].size += size;
		if (at < block->free_count && block->free[at - 1].offset + block->free[at - 1].size == block->free[at].offset)
		{
			block->free[at - 1].size += block->free[at].size;
			memmove(&block->free[at], &block->free[at + 1], (block->free_count - at - 1) * sizeof(block->free[0]));
			block->free_count--;
		}
		return;
	}
	if (at < block->free_count && offset + size == block->free[at].offset)
	{
		block->free[at].offset = offset;
		block->free[at].size += size;
		return;
	}
	if (block->free_count == block->free_capacity)
	{
		uint32_t capacity = block->free_capacity ? block->free_capacity * 2 : 64;
		struct free_range *grown = realloc(block->free, capacity * sizeof(*grown));

		if (!grown)
			return;
		block->free = grown;
		block->free_capacity = capacity;
	}
	for (index = block->free_count; index > at; index--)
		block->free[index] = block->free[index - 1];
	block->free[at].offset = offset;
	block->free[at].size = size;
	block->free_count++;
}

/* memory for an image's requirements, of device-local memory */
static int memory_for(const VkMemoryRequirements *requirements, struct allocation *allocation)
{
	int type = memory_type(requirements->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
	struct block *block;

	if (type < 0)
		return 0;
	if (requirements->size > BLOCK_SIZE / 4)
		return memory_dedicated(requirements->size, (uint32_t)type, allocation);
	for (;;)
	{
		for (block = vk.blocks; block; block = block->next)
		{
			uint32_t index;

			if (block->type != (uint32_t)type)
				continue;
			for (index = 0; index < block->free_count; index++)
			{
				struct free_range *range = &block->free[index];
				VkDeviceSize start = (range->offset + requirements->alignment - 1) & ~(requirements->alignment - 1);

				if (start + requirements->size > range->offset + range->size)
					continue;
				allocation->block = block;
				allocation->memory = block->memory;
				allocation->offset = start;
				allocation->size = requirements->size;
				{
					VkDeviceSize before = start - range->offset;
					VkDeviceSize after = range->offset + range->size - (start + requirements->size);
					VkDeviceSize after_offset = start + requirements->size;

					/* (the range becomes what is left before and after it) */
					memmove(&block->free[index], &block->free[index + 1],
						(block->free_count - index - 1) * sizeof(block->free[0]));
					block->free_count--;
					if (before)
						block_free_insert(block, start - before, before);
					if (after)
						block_free_insert(block, after_offset, after);
				}
				return 1;
			}
		}
		block = calloc(1, sizeof(*block));
		if (!block)
			return 0;
		{
			struct allocation whole;

			if (!memory_dedicated(BLOCK_SIZE, (uint32_t)type, &whole))
			{
				free(block);
				return 0;
			}
			block->memory = whole.memory;
		}
		block->size = BLOCK_SIZE;
		block->type = (uint32_t)type;
		block_free_insert(block, 0, BLOCK_SIZE);
		block->next = vk.blocks;
		vk.blocks = block;
	}
}

static void memory_release(struct allocation *allocation)
{
	if (allocation->block)
		block_free_insert(allocation->block, allocation->offset, allocation->size);
	else if (allocation->memory)
		vkFreeMemory(vk.device, allocation->memory, NULL);
	memset(allocation, 0, sizeof(*allocation));
}

/* a buffer of its own memory, host-visible (mapped) or device-local */
/* (buffer_make's host: 0 the device's memory, BUFFER_HOST written by the
CPU and read by the GPU, BUFFER_READBACK written by the GPU and read by the
CPU) */
enum
{
	BUFFER_DEVICE,
	BUFFER_HOST,
	BUFFER_READBACK,
	/* (written by the CPU and read by the GPU as BUFFER_HOST, in bar
	memory where there is some and it's asked for: the ring, the mirror's
	segments and their spares) */
	BUFFER_RING,
	BUFFER_MIRROR,
};

#define BAR_RING 1
#define BAR_MIRROR 2
/* (a heap no larger than 384 MB is not used: excludes the legacy 256 MB BAR
window while unlocking ReBAR on 8 GB+ discrete GPUs) */
#define BAR_HEAP_LEAST ((VkDeviceSize)384 * 1024 * 1024)

static int async_compute_active(void)
{
	return vk.async_queue != VK_NULL_HANDLE &&
		vk.async_family != UINT32_MAX &&
		vk.async_family != vk.queue_family;
}

/* the bar memory's type for a buffer of these memory type bits made for
host, or -1 */
static int bar_type_for(uint32_t bits, int host)
{
	int wanted = host == BUFFER_RING ? BAR_RING : host == BUFFER_MIRROR ? BAR_MIRROR : 0;

	if (!wanted || !(vk.bar_uploads & wanted) || vk.bar_type < 0 || !(bits & (1u << vk.bar_type)))
		return -1;
	return vk.bar_type;
}

/* the bar memory's type for a buffer of bytes (its memory's requirements)
the CPU writes and the GPU reads, where there is bar memory (the rule of
the ring's and the mirror's, device_make) and its heap's budget has room
for it (VK_EXT_memory_budget, where the device tells it: past the budget
the driver moves memory out to the host's, slower than the host's memory
taken at the start); -1: none (the host's memory) */
int xgpu_vulkan_bar_type(VkDeviceSize bytes)
{
	VkPhysicalDeviceMemoryBudgetPropertiesEXT budget;
	VkPhysicalDeviceMemoryProperties2 properties;
	uint32_t heap;

	if (vk.bar_type < 0 || !vk.memory_budget)
		return vk.bar_type;
	memset(&budget, 0, sizeof(budget));
	budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
	properties.pNext = &budget;
	vkGetPhysicalDeviceMemoryProperties2(vk.physical, &properties);
	heap = vk.memory_properties.memoryTypes[vk.bar_type].heapIndex;
	return budget.heapUsage[heap] < budget.heapBudget[heap] && bytes <= budget.heapBudget[heap] - budget.heapUsage[heap] ?
		vk.bar_type : -1;
}

static int buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, VkBuffer *buffer,
	struct allocation *memory, void **mapped, VkMemoryPropertyFlags *out_flags)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryPropertyFlags flags = 0;
	uint32_t queue_families[2];
	int type, chosen_type = -1, bar_mapped = 0;

	if (mapped)
		*mapped = NULL;
	if (out_flags)
		*out_flags = 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (async_compute_active() && (host == BUFFER_RING || vk.async_buffer_hint) &&
		(usage & (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
			VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)))
	{
		queue_families[0] = vk.queue_family;
		queue_families[1] = vk.async_family;
		info.sharingMode = VK_SHARING_MODE_CONCURRENT;
		info.queueFamilyIndexCount = 2;
		info.pQueueFamilyIndices = queue_families;
	}
	if (!check(vkCreateBuffer(vk.device, &info, NULL, buffer), "vkCreateBuffer"))
		return 0;
	vkGetBufferMemoryRequirements(vk.device, *buffer, &requirements);
	/* (memory the CPU reads from is the host's cached memory where the
	device has it: uncached, write-combined memory, which the CPU writes
	quickly, it reads a few hundred MB a second at most, and a 4K frame of
	the menus' pictures took 140 ms to read on an RTX 4090, the game waiting) */
	type = host == BUFFER_READBACK ? memory_type(requirements.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
		0) : -1;
	/* (the ring and the mirror in bar memory, read by the GPU from its own
	memory rather than across the bus; where it cannot be mapped, in the
	host's memory as before) */
	memset(memory, 0, sizeof(*memory));
	if (type < 0 && (type = bar_type_for(requirements.memoryTypeBits, host)) >= 0)
	{
		VkMemoryAllocateInfo allocate;

		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocate.allocationSize = requirements.size;
		allocate.memoryTypeIndex = (uint32_t)type;
		if (vkAllocateMemory(vk.device, &allocate, NULL, &memory->memory) == VK_SUCCESS)
		{
			memory->size = requirements.size;
			if (vkMapMemory(vk.device, memory->memory, 0, VK_WHOLE_SIZE, 0, mapped) == VK_SUCCESS)
			{
				bar_mapped = 1;
				chosen_type = type;
			}
			else
				memory_release(memory);
		}
		else
			memory->memory = VK_NULL_HANDLE;
		type = -1;
	}
	if (!memory->memory && type < 0)
		type = host ? memory_type(requirements.memoryTypeBits,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0) :
			memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
	if (!memory->memory)
	{
		if (type < 0 || !memory_dedicated(requirements.size, (uint32_t)type, memory))
		{
			xgpu_vulkan_fail("no memory for a buffer of %llu bytes", (unsigned long long)requirements.size);
			vkDestroyBuffer(vk.device, *buffer, NULL);
			*buffer = VK_NULL_HANDLE;
			return 0;
		}
		chosen_type = type;
	}
	if (chosen_type >= 0 && (uint32_t)chosen_type < vk.memory_properties.memoryTypeCount)
		flags = vk.memory_properties.memoryTypes[chosen_type].propertyFlags;
	if (!check(vkBindBufferMemory(vk.device, *buffer, memory->memory, 0), "vkBindBufferMemory") ||
		(host && !bar_mapped && !check(vkMapMemory(vk.device, memory->memory, 0, VK_WHOLE_SIZE, 0, mapped), "vkMapMemory")))
	{
		vkDestroyBuffer(vk.device, *buffer, NULL);
		memory_release(memory);
		*buffer = VK_NULL_HANDLE;
		if (mapped)
			*mapped = NULL;
		return 0;
	}
	/* (UMA: device-local memory that is also host-visible and coherent is
	mapped best-effort so idle CPU writes skip the staging ring) */
	if (host == BUFFER_DEVICE && vk.uma && mapped &&
		(flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
		(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
	{
		if (vkMapMemory(vk.device, memory->memory, 0, VK_WHOLE_SIZE, 0, mapped) != VK_SUCCESS)
			*mapped = NULL;
	}
	if (out_flags)
		*out_flags = flags;
	return 1;
}

/* ---------- the timeline */

static uint64_t completed_serial(void)
{
	uint64_t value = vk.completed;

	if (vkGetSemaphoreCounterValue(vk.device, vk.timeline, &value) == VK_SUCCESS && value > vk.completed)
		vk.completed = value;
	return vk.completed;
}

/* whether the GPU has passed serial: completed_serial()'s answer, the
driver asked only where what it said last does not settle it. The timeline
only goes up, so a serial at or before the last value read has passed; it
is signalled only by submit, with the serial being recorded (vk.serial) and
then the next, so that one and later ones have not. (The render thread asks
for each record it plays, a thousand times a frame: a call into the driver
each time.) */
static int serial_passed(uint64_t serial)
{
	if (serial <= vk.completed)
		return 1;
	if (serial >= vk.serial)
		return 0;
	return serial <= completed_serial();
}

static void garbage_collect(void);
static void ring_reclaim(void);

static void kt_stalled(uint64_t serial);

/* (serial_wait) the GPU has not passed serial in SERIAL_STALL_NS: what is
known of it logged, for a GPU that hangs (an endless shader, a dispatch
beyond the device's limits: the driver may stop the work and never signal
the timeline, nor say the device is lost) to be found: the timeline's
value as the driver gives it now, the stuck submission's frame, semaphores
and named work, and where debug.kernel_times times its frame, the first of
its timestamps the GPU never wrote */
static void serial_stalled(uint64_t serial)
{
	const struct slot *slot = &vk.slots[serial % SLOTS];
	uint64_t value = 0;
	VkResult result = vkGetSemaphoreCounterValue(vk.device, vk.timeline, &value);
	char line[512];
	size_t used;
	uint32_t index;

	host_logf(HOST_LOG_ERROR, "vulkan: the GPU has not passed serial %llu in %llu s: the timeline at %llu (%s), "
		"%llu passed, %llu taken, frame %llu", (unsigned long long)serial,
		(unsigned long long)(SERIAL_STALL_NS / 1000000000ull), (unsigned long long)value, result_name(result),
		(unsigned long long)vk.completed, (unsigned long long)vk.serial, (unsigned long long)vk.frame);
	if (slot->serial != serial)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: its slot holds %llu now, nothing more known",
			(unsigned long long)serial, (unsigned long long)slot->serial);
		return;
	}
	/* (submit's: the one queue, a present's acquire semaphore waited for at
	the transfer stage, its presentable semaphore signalled; none of the
	frames without a present) */
	host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: frame %llu's, on the one queue, %u command buffers, "
		"waited for %s semaphore %p, signalled %s semaphore %p besides the timeline", (unsigned long long)serial,
		(unsigned long long)slot->frame, slot->buffers, slot->waited ? "the acquire" : "no",
		(void *)(uintptr_t)slot->waited, slot->signalled ? "the presentable" : "no",
		(void *)(uintptr_t)slot->signalled);
	used = 0;
	line[0] = 0;
	for (index = 0; index < slot->work_count; index++)
	{
		int wrote = slot->work_times[index] > 1 ?
			snprintf(line + used, sizeof(line) - used, "%s%s x%u", used ? ", " : "", slot->works[index],
				slot->work_times[index]) :
			snprintf(line + used, sizeof(line) - used, "%s%s", used ? ", " : "", slot->works[index]);

		if (wrote < 0 || (size_t)wrote >= sizeof(line) - used)
		{
			host_logf(HOST_LOG_ERROR, "vulkan: serial %llu's work: %s", (unsigned long long)serial, line);
			used = 0;
			line[0] = 0;
			index--;
			continue;
		}
		used += (size_t)wrote;
	}
	host_logf(HOST_LOG_ERROR, "vulkan: serial %llu's work: %s%s (%u more not named)", (unsigned long long)serial,
		line, slot->work_count ? "" : "none named", slot->works_dropped);
	kt_stalled(serial);
}

/* (xgpu_vulkan_work_timed) named work recorded into the submission being
recorded, for serial_stalled */
static void slot_work(const char *name)
{
	struct slot *slot = vk.recording ? vk.slot : NULL;
	char text[SLOT_WORK_NAME];

	if (!slot || !name)
		return;
	if (vk.pass_owner && strcmp(vk.pass_owner, name))
		snprintf(text, sizeof(text), "%s %s", vk.pass_owner, name);
	else
		snprintf(text, sizeof(text), "%s", name);
	if (slot->work_count && !strcmp(slot->works[slot->work_count - 1], text))
		slot->work_times[slot->work_count - 1]++;
	else if (slot->work_count < SLOT_WORKS)
	{
		memcpy(slot->works[slot->work_count], text, sizeof(text));
		slot->work_times[slot->work_count++] = 1;
	}
	else
		slot->works_dropped++;
}

/* waits until the GPU has passed serial */
static void serial_wait(uint64_t serial)
{
	VkSemaphoreWaitInfo info;
	VkResult result;
	uint64_t stalled;
	double started;

	if (serial_passed(serial))
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &vk.timeline;
	info.pValues = &serial;
	started = host_load_trace_enabled() ? host_load_trace_clock(CLOCK_MONOTONIC) : -1.0;
	/* (a wait the GPU has not ended in SERIAL_STALL_NS: reported, then
	waited for still) */
	result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS);
	if (result == VK_TIMEOUT)
	{
		serial_stalled(serial);
		for (stalled = 1; (result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS)) == VK_TIMEOUT; stalled++)
			;
		host_logf(HOST_LOG_WARN, "vulkan: serial %llu passed after %llu s more", (unsigned long long)serial,
			(unsigned long long)(stalled * (SERIAL_STALL_NS / 1000000000ull)));
	}
	check(result, "vkWaitSemaphores");
	if (started >= 0.0)
	{
		double finished = host_load_trace_clock(CLOCK_MONOTONIC);

		if (finished >= started)
		{
			vk.statistics.waits++;
			vk.statistics.wait_seconds += finished - started;
		}
	}
	completed_serial();
	garbage_collect();
	ring_reclaim();
}

/* ---------- the timeline's watcher

The render thread does not wait for the GPU at a frame's end where it can
ask whether a fence has passed (xgpu_vulkan_fence_ready) and be told when
the GPU has done more (xgpu_vulkan_completion_notify): it plays the next
frame's records while the GPU draws this one. Vulkan has no completion
callback, so a thread waits on the timeline for whatever is submitted and
calls the function given after each submission the GPU has passed, with
the serial passed (0 for a lost device: only woken, the render thread's
own wait reports it). */

static struct
{
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	/* the newest serial submitted, and the newest the thread has seen done
	(written under the lock, atomically: xgpu_vulkan_fence_ready reads it
	without) */
	uint64_t wanted, seen;
	int started, stopping;
	void (*completed)(uint64_t serial);
} watcher = { .lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER };

static void *watcher_main(void *unused)
{
	(void)unused;
	pthread_mutex_lock(&watcher.lock);
	while (!watcher.stopping)
	{
		VkSemaphoreWaitInfo info;
		uint64_t next, value = 0;
		VkResult result;

		if (watcher.wanted <= watcher.seen)
		{
			pthread_cond_wait(&watcher.wake, &watcher.lock);
			continue;
		}
		next = watcher.seen + 1;
		pthread_mutex_unlock(&watcher.lock);
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
		info.semaphoreCount = 1;
		info.pSemaphores = &vk.timeline;
		info.pValues = &next;
		/* (a wait that ends by itself: the thread is stopped between two.
		Not through the calls' watch, which counts the render thread's:
		xgpu_vulkan_calls_watch) */
		result = (calls_installed ? vkWaitSemaphores_unwatched : vkWaitSemaphores)(vk.device, &info, 50000000ULL);
		if (result == VK_SUCCESS && (calls_installed ? vkGetSemaphoreCounterValue_unwatched : vkGetSemaphoreCounterValue)(
			vk.device, vk.timeline, &value) != VK_SUCCESS)
		{
			value = next;
		}
		pthread_mutex_lock(&watcher.lock);
		if (result == VK_SUCCESS)
		{
			if (value > watcher.seen)
				__atomic_store_n(&watcher.seen, value, __ATOMIC_RELEASE);
			value = watcher.seen;
			pthread_mutex_unlock(&watcher.lock);
			watcher.completed(value);
			pthread_mutex_lock(&watcher.lock);
		}
		else if (result != VK_TIMEOUT)
		{
			/* (a lost device: nothing more is waited for; the render thread's
			own wait reports it) */
			__atomic_store_n(&watcher.seen, watcher.wanted, __ATOMIC_RELEASE);
			pthread_mutex_unlock(&watcher.lock);
			watcher.completed(0);
			pthread_mutex_lock(&watcher.lock);
		}
	}
	pthread_mutex_unlock(&watcher.lock);
	return NULL;
}

static void watcher_submitted(uint64_t serial)
{
	if (!watcher.started)
		return;
	pthread_mutex_lock(&watcher.lock);
	if (serial > watcher.wanted)
	{
		watcher.wanted = serial;
		pthread_cond_signal(&watcher.wake);
	}
	pthread_mutex_unlock(&watcher.lock);
}

static void watcher_stop(void)
{
	if (!watcher.started)
		return;
	pthread_mutex_lock(&watcher.lock);
	watcher.stopping = 1;
	pthread_cond_signal(&watcher.wake);
	pthread_mutex_unlock(&watcher.lock);
	pthread_join(watcher.thread, NULL);
	watcher.started = 0;
}

int xgpu_vulkan_completion_notify(void (*completed)(uint64_t serial))
{
	if (watcher.started || !completed || !vk.device)
		return watcher.started;
	watcher.completed = completed;
	watcher.stopping = 0;
	watcher.seen = watcher.wanted = completed_serial();
	watcher.started = pthread_create(&watcher.thread, NULL, watcher_main, NULL) == 0;
	return watcher.started;
}

/* (with the watcher: a fence it has not seen done is not asked of the
driver. The stream asks for its oldest fence between every two batches of
records it plays, which was most of a thousand calls a frame, nearly all
"not yet". The watcher waits for each fence submitted (watcher_submitted)
and, once it has seen it, calls the stream back, which asks again: so a
"not yet" here is followed by that call, as one from the driver was by the
stream's next look. A fence it has seen is asked of the driver as before,
whose count is at least the watcher's (the timeline only goes up), and a
lost device's (the watcher's seen set to all) gets the driver's answer) */
int xgpu_vulkan_fence_ready(uint64_t fence)
{
	if (fence <= vk.completed)
		return 1;
	if (watcher.started && fence > __atomic_load_n(&watcher.seen, __ATOMIC_ACQUIRE))
		return 0;
	return serial_passed(fence);
}

/* ---------- garbage */

/* latest async compute timeline value observed completed (non-blocking poll) */
static uint64_t async_completed_serial(void)
{
	uint64_t value = vk.async_completed;

	if (!vk.async_queue || vk.async_completed >= vk.async_serial ||
		!vk.async_timeline || !vkGetSemaphoreCounterValue)
		return vk.async_completed;
	if (vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS &&
		value > vk.async_completed)
		vk.async_completed = value;
	return vk.async_completed;
}

/* highest async compute serial submitted at or before graphics_serial (0 if none in flight) */
static uint64_t async_serial_up_to(uint64_t graphics_serial)
{
	uint64_t needed = 0;
	uint32_t index;

	if (!vk.async_queue || vk.async_serial <= vk.async_completed)
		return 0;
	for (index = 0; index < SLOTS; index++)
	{
		if (vk.async_serials[index] > needed && vk.async_graphics_serials[index] <= graphics_serial)
			needed = vk.async_serials[index];
	}
	return needed;
}

static void garbage_add(const struct garbage *item)
{
	if (vk.garbage_count == vk.garbage_capacity)
	{
		uint32_t capacity = vk.garbage_capacity ? vk.garbage_capacity * 2 : 256;
		struct garbage *grown = realloc(vk.garbage, capacity * sizeof(*grown));

		if (!grown)
			return;
		vk.garbage = grown;
		vk.garbage_capacity = capacity;
	}
	vk.garbage[vk.garbage_count] = *item;
	vk.garbage[vk.garbage_count].async_serial = vk.async_serial;
	vk.garbage_count++;
}

static void garbage_free(struct garbage *item)
{
	switch (item->kind)
	{
	case _garbage_image:
		vkDestroyImage(vk.device, item->image, NULL);
		memory_release(&item->memory);
		break;
	case _garbage_buffer:
		vkDestroyBuffer(vk.device, item->buffer, NULL);
		memory_release(&item->memory);
		break;
	default:
		vkDestroyImageView(vk.device, item->view, NULL);
		break;
	}
}

static void garbage_collect(void)
{
	uint64_t done = vk.completed;
	uint64_t async_done = async_completed_serial();
	uint32_t index = 0;

	while (index < vk.garbage_count)
	{
		if (vk.garbage[index].serial <= done && vk.garbage[index].async_serial <= async_done)
		{
			garbage_free(&vk.garbage[index]);
			vk.garbage[index] = vk.garbage[--vk.garbage_count];
		}
		else
		{
			index++;
		}
	}
}

/* ---------- recording */

static void barrier(VkCommandBuffer commands, VkPipelineStageFlags source_stages, VkAccessFlags source_access,
	VkPipelineStageFlags destination_stages, VkAccessFlags destination_access)
{
	VkMemoryBarrier memory;

	memset(&memory, 0, sizeof(memory));
	memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	memory.srcAccessMask = source_access;
	memory.dstAccessMask = destination_access;
	vkCmdPipelineBarrier(commands, source_stages, destination_stages, 0, 1, &memory, 0, NULL, 0, NULL);
}

/* everything a draw or a copy after it can do with what was written before */
#define AFTER_STAGES (VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | \
	VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | \
	VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT)
#define AFTER_ACCESS (VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT | \
	VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | \
	VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | \
	VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT)

/* ... with what was written to an image (a pass's attachments, a copy, a
blit or an upload into a texture): all of the above but the vertex stages,
which read the buffers and, of the images, the world ambient occlusion's
fields alone (XGPU_VULKAN_BINDING_WORLD_SDF and its table: marked,
xgpu_vulkan_image_vertex_read); a write of either still names them
(transfer_done).

Naming them where nothing they read was written costs a tile-based GPU its
pipeline. Its driver starts a pass's geometry (the binning) while the pass
before is still being rendered, unless a barrier says that the geometry
reads what that pass writes (Mesa's V3DV: a destination with a vertex stage
has the next binning job wait for the source's last job). With every barrier
naming them, each pass's binning waited for the pass before, and each
frame's for the frame before to be rendered and copied to the swapchain:
on a Raspberry Pi 5, a firefight's frame of 8 ms had the renderer idle for
1.8 of them. The pixels are the same: only what waits for what changes. */
#define AFTER_IMAGE_STAGES (VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | \
	VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT)
#define AFTER_IMAGE_ACCESS (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | \
	VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | \
	VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT)

/* the current submission's slot, its command buffers begun: its earlier use
done first */
static void gpu_time_start(void);

static void pass_times_mark(VkCommandBuffer main, const char *label);
static const char *pass_times_label(const struct segment *segment, int aside);
static void pass_times_mark_segment(VkCommandBuffer main, const struct segment *segment, int aside);
static void timing_mark(VkCommandBuffer main, const struct segment *segment, int aside, int outside);
static void timing_outside_owner(const char *owner);
static void timing_early(VkCommandBuffer early, int end);
static int timing_on(void);
static int kt_on(void);
static void kt_frame_begin(void);
static void kt_start(VkCommandBuffer commands);
static void kt_outside(VkCommandBuffer commands);
static void kt_early(VkCommandBuffer early);
static void kt_pass_begin(VkCommandBuffer commands);
static void kt_pass_end(void);
static void kt_play(VkCommandBuffer main, const struct segment *segment);
static void kt_submit_main(void);
static void kt_submit_early(void);
static void kt_measured(uint64_t serial, double milliseconds);
static int pass_times_due(void);

/* the barrier after a write to an image, or (vertex_read) to what a vertex
stage reads */
static void written_barrier(VkCommandBuffer commands, VkPipelineStageFlags stages, VkAccessFlags access, int vertex_read)
{
	if (vertex_read || !vk.narrow_barriers)
		barrier(commands, stages, access, AFTER_STAGES, AFTER_ACCESS);
	else
		barrier(commands, stages, access, AFTER_IMAGE_STAGES, AFTER_IMAGE_ACCESS);
}

/* ---------- the transfers a pass waits for

A transfer of the main command buffer (a copy between images, an image's
levels made, the presentation's blit) is to be done before the pass that
samples or draws into its images. The barrier that says so was the
transfer's own, after it, and for the presentation's blit the next frame's
first. But a barrier names no image to a tile-based GPU's driver (Mesa's
V3DV): the next pass to begin waits for the last transfer queued, whichever
pass it is and whatever the transfer. So each frame's first pass waited for
the frame before to be presented (its blit, and the window system's copy
after it), and the passes after a copy for that copy behind them, though
only the frame's main pass uses any of them: on a Raspberry Pi 5 the
renderer sat idle for most of a millisecond of every frame, with the
shadows' and the other small passes ready to be drawn.

Where the frame's passes are recorded in segments (vk.deferred), the barrier
is put before the pass that needs it instead. The transfers are numbered in
the order they are recorded. An image holds the number of its last one, a
pass's segment the greatest of the images it uses (image_use,
attachment_use), a segment of work outside passes the greatest it holds.
As the segments are played, a pass that uses a transfer no barrier has put
before the passes yet is given that barrier, which puts every transfer
played so far before every pass after it. The frame's first barrier then
names no transfer as its source. The pixels are the same: only what waits
for what changes.

The early commands' transfers and the buffers' have no numbers: a vertex
stage may read what they write, and their own barriers put them before
everything, as before. Such a barrier is used by the first pass after it,
and where its submission had none the next one's first barrier is the one
of before (barrier_carried), as it is after a transfer that took no number
(the inspector's). */

/* the stages and accesses of a pass's fragments */
#define PASS_STAGES (AFTER_IMAGE_STAGES & ~(VkPipelineStageFlags)VK_PIPELINE_STAGE_TRANSFER_BIT)
#define PASS_ACCESS (AFTER_IMAGE_ACCESS & ~(VkAccessFlags)(VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT))

static int transfers_tracked(void)
{
	return vk.narrow_barriers && vk.pass_transfers && vk.deferred;
}

/* a transfer recorded into these commands, which wrote and read the images
(either may be none): given its number, theirs and its segment's now; 0
where it has none (the early commands', or without segments) and its own
barrier must put it before the passes */
static int transfer_numbered(VkCommandBuffer commands, struct xgpu_vulkan_image *written, struct xgpu_vulkan_image *read)
{
	struct segment *segment = vk.segment_open && vk.segment_count ? &vk.segments[vk.segment_count - 1] : NULL;

	if (!transfers_tracked() || !segment || segment->pass || segment->commands != commands)
		return 0;
	segment->transfer = ++vk.transfers;
	if (written)
		written->transfer = vk.transfers;
	if (read)
		read->transfer = vk.transfers;
	return 1;
}

/* the pass of this segment uses the image: after the image's last transfer */
static void pass_uses_image(uint32_t segment, const struct xgpu_vulkan_image *image)
{
	if (image->transfer > vk.segments[segment].transfer)
		vk.segments[segment].transfer = image->transfer;
}

/* before a pass recorded with the work outside passes (a transient image's
clear, a resolve): after the transfers of what it draws into */
static void pass_after_transfers(VkCommandBuffer commands, const struct xgpu_vulkan_image *image,
	const struct xgpu_vulkan_image *other)
{
	if (image->transfer || (other && other->transfer))
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
			PASS_STAGES, PASS_ACCESS);
}

static void recording_begin(void)
{
	struct slot *slot;
	VkCommandBufferBeginInfo begin;

	if (vk.recording)
	{
		gpu_time_start();
		return;
	}
	slot = &vk.slots[vk.serial % SLOTS];
	if (slot->serial)
		serial_wait(slot->serial);
	vk.slot = slot;
	slot->serial = vk.serial;
	slot->ring_end = 0;
	slot->frame = vk.frame;
	slot->waited = slot->signalled = VK_NULL_HANDLE;
	slot->buffers = slot->work_count = slot->works_dropped = 0;
	vkResetCommandPool(vk.device, slot->pool, 0);
	/* (only the pools sets were allocated from: the others are empty) */
	if (slot->descriptor_pool_dirty)
	{
		uint32_t index;

		for (index = 0; index < slot->descriptor_pool_dirty; index++)
			vkResetDescriptorPool(vk.device, slot->descriptor_pools[index], 0);
	}
	slot->descriptor_pool_used = 0;
	slot->descriptor_pool_dirty = 0;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	check(vkBeginCommandBuffer(slot->main, &begin), "vkBeginCommandBuffer");
	/* A submission can have no early uploads. Its draws still need to
	wait for prior reads, notably the previous frame's presentation blit
	from the same color target. The timeline tracks completion for the
	CPU; signaling it alone does not order the next submission's work.
	Not its vertex stages (AFTER_IMAGE_STAGES): what they read was
	ordered before them by its own write's barrier, in whichever
	submission it was (transfer_done, the early commands' end). And with
	the transfers numbered, each pass waits for those it uses itself
	("the transfers a pass waits for"): this barrier is then for the
	passes before alone. */
	if (vk.barrier_carried || !vk.narrow_barriers)
	{
		barrier(slot->main, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
		vk.transfers_ordered = vk.transfers;
	}
	else
		barrier(slot->main, transfers_tracked() ? VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, AFTER_IMAGE_STAGES,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	vk.barrier_carried = 0;
	vk.vertex_barrier_unused = 0;
	vk.passes_recorded = 0;
	vk.recording = 1;
	vk.early_recording = 0;
	vk.early_work = 0;
	slot->secondary_used = 0;
	soft_used = 0;
	vk.segment_count = 0;
	vk.segment_open = 0;
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
	vk.pushed_textures_valid = 0;
	vk.last_texture_valid = 0;
	/* (without discards the main command buffer is recorded as drawn: its
	timestamps written as it is, segments_play's otherwise) */
	vk.direct_outside = 0;
	vk.outside_work++;
	kt_frame_begin();
	if (!vk.deferred)
	{
		pass_times_mark(slot->main, NULL);
		timing_mark(slot->main, NULL, 0, 0);
		kt_start(slot->main);
	}
	gpu_time_start();
}

/* the early command buffer, begun, after everything submitted before */
static VkCommandBuffer early_commands_begun(void)
{
	recording_begin();
	if (!vk.early_recording)
	{
		VkCommandBufferBeginInfo begin;

		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		check(vkBeginCommandBuffer(vk.slot->early, &begin), "vkBeginCommandBuffer");
		barrier(vk.slot->early, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
		vk.early_recording = 1;
		timing_early(vk.slot->early, 0);
		kt_start(vk.slot->early);
	}
	return vk.slot->early;
}

/* ... for work the main command buffer's comes after */
static VkCommandBuffer early_commands(void)
{
	VkCommandBuffer commands = early_commands_begun();

	vk.early_work = 1;
	kt_early(commands);
	return commands;
}

static void pass_end_from(const char *caller);
/* (each pass's ender named, for debug.pass_times) */
#define pass_end() pass_end_from(__func__)
static VkCommandBuffer main_commands_from(const char *caller);
#define main_commands() main_commands_from(__func__)

VkCommandBuffer xgpu_vulkan_early_commands(void)
{
	return early_commands();
}

uint64_t xgpu_vulkan_completed(void)
{
	return completed_serial();
}

/* (the first reason the backend could no longer draw what it is asked) */
static char failed_why[256];
static int failed_said;

void xgpu_vulkan_fail(const char *what, ...)
{
	va_list arguments;

	if (__atomic_load_n(&failed_said, __ATOMIC_ACQUIRE))
		return;
	va_start(arguments, what);
	vsnprintf(failed_why, sizeof(failed_why), what, arguments);
	va_end(arguments);
	__atomic_store_n(&failed_said, 1, __ATOMIC_RELEASE);
	host_logf(HOST_LOG_ERROR, "vulkan: %s: the pictures from here on are wrong (what it is missing left out)",
		failed_why);
}

int xgpu_vulkan_failed(char *why, uint32_t why_size)
{
	if (!__atomic_load_n(&failed_said, __ATOMIC_ACQUIRE))
		return 0;
	if (why && why_size)
		snprintf(why, why_size, "%s", failed_why);
	return 1;
}

/* ---------- HALO_VULKAN_DISCARDS: the main command buffer in segments

A pass's stores are chosen as its vkCmdBeginRendering is made, before its
draws, but what the later work of the frame does with its attachments is
known only after them. With discards on, the main command buffer's work is
recorded in segments, each into a secondary command buffer: the work
outside passes (copies, uploads, barriers, the present's blit), and each
pass's draws (begun with VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT
and the pass's formats inherited). At the submission (segments_play) each
pass's vkCmdBeginRendering, vkCmdExecuteCommands and vkCmdEndRendering are
made in the main command buffer, in order with the rest, with stores chosen
from what came after it:

- an attachment that a later pass of the submission clears whole (each
  layer, all of the area) before anything else uses it is not stored
  (DONT_CARE): the clear writes over all of it;
- an attachment that anything else uses after the pass (a later pass that
  loads it or draws over part of it, a draw that samples it, a copy, a
  resolve outside the pass, a readback, the present) is stored, as before;
- the frame's last pass with a depth/stencil image or a multisampled one
  (whose samples are the frame's to draw) does not store what the next
  frame clears first: an image whose first use in each of the last
  DISCARD_FRAMES frames cleared that aspect whole. Any other first use
  starts the count again, and, if the frame before discarded it, is logged
  once (its pixels were undefined for that frame).

A multisampled image's resolve right after the pass that drew it is made
in that pass (resolveMode AVERAGE for colour, SAMPLE_ZERO for depth and
stencil: VK_KHR_depth_stencil_resolve, Vulkan 1.2's), so a tiler writes
the resolved pixels from its tile memory, not the samples, which are then
stored only where something later loads them; a resolve of samples not
drawn since they were last resolved into the same image, unchanged since,
is not made again (the stream resolves a target it bound and did not draw
into, which would read samples a frame's end discarded). Where the device has lazily
allocated memory, multisampled images are transient attachments in it
(attachments alone: their clear as they are made and their resolves outside
a pass are passes too), whose memory a tiler need never commit. A transient
image that is loaded is still correct: its lazily allocated memory is then
committed (Vulkan's lazily allocated memory keeps what is stored in it,
unlike Metal's memoryless textures).

Without discards (HALO_VULKAN_DISCARDS=0), passes are recorded into the main command
buffer as they are drawn, with every attachment stored. */

/* frames whose first use of an image cleared it whole before its end is
discarded (#131's) */
#define DISCARD_FRAMES 30

/* a secondary command buffer of the slot's pool begun: for a pass's draws
(the pass's formats inherited) or for work outside passes (NULL) */
static VkCommandBuffer secondary_begin(const VkCommandBufferInheritanceRenderingInfo *rendering)
{
	struct slot *slot = vk.slot;
	VkCommandBufferInheritanceInfo inheritance;
	VkCommandBufferBeginInfo begin;
	VkCommandBuffer commands;

	if (slot->secondary_used == slot->secondary_count)
	{
		VkCommandBufferAllocateInfo allocate;
		uint32_t count = slot->secondary_count ? slot->secondary_count : 16;
		VkCommandBuffer *grown = realloc(slot->secondaries, (slot->secondary_count + count) * sizeof(*grown));

		if (!grown)
			host_fatal("vulkan: no memory for secondary command buffers");
		slot->secondaries = grown;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = slot->pool;
		allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
		allocate.commandBufferCount = count;
		if (!check(vkAllocateCommandBuffers(vk.device, &allocate, slot->secondaries + slot->secondary_count),
			"vkAllocateCommandBuffers (secondary)"))
			host_fatal("vulkan: no secondary command buffers");
		slot->secondary_count += count;
	}
	commands = slot->secondaries[slot->secondary_used++];
	memset(&inheritance, 0, sizeof(inheritance));
	inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
	inheritance.pNext = rendering;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT |
		(rendering ? VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT : 0);
	begin.pInheritanceInfo = &inheritance;
	check(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer (secondary)");
	return commands;
}

/* the segment of work outside passes being recorded, ended */
static void segment_close(void)
{
	if (!vk.segment_open)
		return;
	check(vkEndCommandBuffer(vk.segments[vk.segment_count - 1].commands), "vkEndCommandBuffer (secondary)");
	vk.segment_open = 0;
}

/* a new segment of the submission (its index: segment_count - 1) */
static struct segment *segment_add(void)
{
	struct segment *segment;

	segment_close();
	if (vk.segment_count == vk.segment_capacity)
	{
		uint32_t capacity = vk.segment_capacity ? vk.segment_capacity * 2 : 64;
		struct segment *grown = realloc(vk.segments, capacity * sizeof(*grown));

		if (!grown)
			host_fatal("vulkan: no memory for the passes' segments");
		vk.segments = grown;
		vk.segment_capacity = capacity;
	}
	segment = &vk.segments[vk.segment_count++];
	memset(segment, 0, sizeof(*segment));
	return segment;
}

/* the depth/stencil images and the multisampled ones: what the frame's
last pass may discard */
static int image_discardable(const struct xgpu_vulkan_image *image)
{
	return (image->aspect & DEPTH_STENCIL_ASPECTS) || image->description.samples > 1;
}

/* the first use in a frame of an image whose end-of-frame contents may be
discarded: whether it cleared each aspect (bits 1 colour or depth, 2
stencil) whole */
static void image_first_use(struct xgpu_vulkan_image *image, int cleared, const char *use)
{
	int aspect;

	if (image->first_use_frame == vk.frame + 1 || !image_discardable(image))
		return;
	image->first_use_frame = vk.frame + 1;
	for (aspect = 0; aspect < 2; aspect++)
	{
		if (cleared & (1 << aspect))
		{
			if (image->clears[aspect] < 255)
				image->clears[aspect]++;
		}
		else
		{
			if (image->discarded[aspect] && !vk.discard_logged)
			{
				host_logf(HOST_LOG_WARN, "vulkan: a %ux%u %s's contents were discarded at a frame's end and then "
					"read (frame %llu, by %s): undefined for a frame (logged once)", image->description.width,
					image->description.height, image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? (aspect ? "stencil" : "depth") :
					"multisampled target", (unsigned long long)vk.frame, use);
				vk.discard_logged = 1;
			}
			image->clears[aspect] = 0;
		}
		image->discarded[aspect] = 0;
	}
}

static struct pass_attachment *segment_attachment(uint32_t segment, int slot)
{
	return slot >= 2 ? &vk.segments[segment].extras[slot - 2] : slot ? &vk.segments[segment].depth :
		&vk.segments[segment].color;
}

static void aside_image_read(struct xgpu_vulkan_image *image);
static void aside_image_written(struct xgpu_vulkan_image *image);

/* An image used other than as a pass's attachment (sampled, copied,
resolved outside a pass, read back, presented, uploaded into): the last
pass that drew into it in this submission stores it. */
static void image_use(struct xgpu_vulkan_image *image)
{
	if (!vk.deferred || !image)
		return;
	/* (sampled by the pass being recorded: after its last transfer) */
	if (vk.pass_active && vk.segment_count && vk.segments[vk.segment_count - 1].pass)
		pass_uses_image(vk.segment_count - 1, image);
	aside_image_read(image);
	image_first_use(image, 0, "a use outside a pass");
	if (image->pass_serial == vk.serial && image->pass_segment)
	{
		struct pass_attachment *before = segment_attachment(image->pass_segment - 1, image->pass_slot);

		before->keep[0] = before->keep[1] = 1;
	}
	image->use_serial = vk.serial;
	image->use_mark = vk.segment_count;
}

/* with discards: an image written outside a pass (a copy's, an upload's
destination) */
static void image_written(struct xgpu_vulkan_image *image)
{
	image->content = ++vk.image_contents;
	if (vk.deferred)
		image->writes++;
	aside_image_written(image);
}

/* An image an attachment of the pass of this segment (slot 0 colour, 1
depth and stencil), with the aspects (bits 1 colour or depth, 2 stencil)
it has and those it clears whole as the pass begins: the pass before with
the image stores what this one loads, and need not store what this one
clears. */
static void attachment_use(uint32_t segment, int slot, struct xgpu_vulkan_image *image, int aspects, int cleared)
{
	int aspect;

	pass_uses_image(segment, image);
	image_first_use(image, cleared, "a pass that loads it");
	image->writes++;
	if (image->pass_serial == vk.serial && image->pass_segment)
	{
		struct pass_attachment *before = segment_attachment(image->pass_segment - 1, image->pass_slot);

		for (aspect = 0; aspect < 2; aspect++)
		{
			if (!(aspects & (1 << aspect)))
				continue;
			if (cleared & (1 << aspect))
				before->killed[aspect] = 1;
			else
				before->keep[aspect] = 1;
		}
	}
	image->pass_serial = vk.serial;
	image->pass_segment = segment + 1;
	image->pass_slot = (uint8_t)slot;
}

/* the store of an aspect of a pass's attachment (segments_play) */
static VkAttachmentStoreOp store_choose(uint32_t segment, struct pass_attachment *attachment, int aspect)
{
	struct xgpu_vulkan_image *image = attachment->image;

	if (attachment->keep[aspect] || attachment->info.storeOp != VK_ATTACHMENT_STORE_OP_STORE)
		return attachment->info.storeOp;
	if (attachment->killed[aspect])
	{
		vk.statistics.stores_discarded++;
		return VK_ATTACHMENT_STORE_OP_DONT_CARE;
	}
	/* (the frame's last pass with it) */
	if (image && vk.frame_ending && image->pass_serial == vk.serial && image->pass_segment == segment + 1 &&
		image_discardable(image) && image->clears[aspect] >= DISCARD_FRAMES)
	{
		image->discarded[aspect] = 1;
		/* (its next use checked as a first use, even in this frame) */
		image->first_use_frame = 0;
		vk.statistics.stores_discarded++;
		vk.statistics.frame_end_discards++;
		return VK_ATTACHMENT_STORE_OP_DONT_CARE;
	}
	return attachment->info.storeOp;
}

/* ---------- aside passes

The game draws into other targets in the middle of its 3D view (the
shadows, the motion sensor, the effects' targets), each in a pass of its
own, which ends the view's pass; the view's next pass then loads what the
one before stored: on a tiler, the whole view written out of tile memory
and read back each time (#335). With aside passes (on with discards;
HALO_VULKAN_ASIDE=0: none), as the Metal backend puts passes aside
(port/macos/xgpu_metal.m):

- a pass that draws colour alone, not multisampled, into other targets
  than the pass recorded before it, and the copies and image uploads
  about it, are put aside: played before that pass, the chain's first;
- the chain's next pass of the same targets, area, layer and views, which
  loads every attachment and stores as the one before it, continues it:
  its pieces are played as one rendering, each piece's secondary command
  buffer executed in it, begun with the first's loads and ended with the
  last's stores and resolves.

What is put aside then comes before pieces drawn before it, which keeps
the frame's pixels where neither reads what the other writes: what is put
aside may not read the chain's targets (sample, copy, resolve them) or
write an image a piece sampled (aside_read). That, a pass with depth or
multisampled, or any other work outside passes (a buffer written in order,
a readback, the lights' upload, the present) ends the chain: from there
everything is played in the order drawn, and the next pass may begin
another chain. A piece resolved in its pass is the chain's last. A buffer the
submission reads that is written again is renamed (buffer_rename), not
written in order, so that it ends no chain. */

/* the chain ended: no more of its pieces, nothing more put aside */
static void aside_break(void)
{
	vk.chain_head = vk.chain_last = 0;
	vk.chain_color = vk.chain_depth = NULL;
}

/* the pass being recorded is the chain's last piece */
static int aside_in_piece(void)
{
	return vk.chain_head && vk.pass_active && vk.chain_last == vk.segment_count;
}

/* an image read (sampled, copied from or into, resolved, read back): by a
piece, marked; by anything else, not one of the chain's targets */
static void aside_image_read(struct xgpu_vulkan_image *image)
{
	if (!vk.chain_head || !image)
		return;
	if (aside_in_piece())
		image->aside_read = vk.chain_number;
	else if (image == vk.chain_color || image == vk.chain_depth)
		aside_break();
}

/* an image written outside a pass (a copy's, an upload's, a resolve's): not
one of the chain's targets, nor one a piece sampled */
static void aside_image_written(struct xgpu_vulkan_image *image)
{
	if (vk.chain_head && image && (image == vk.chain_color || image == vk.chain_depth ||
		image->aside_read == vk.chain_number))
		aside_break();
}

/* whether the pass of this segment continues the chain's last piece: its
targets, area, layer and views, each attachment loaded and stored as the
piece's, and the piece resolves nothing */
static int aside_continues(const struct segment *segment)
{
	const struct segment *last = &vk.segments[vk.chain_last - 1];

	if (segment->extra_count || last->extra_count ||
		segment->color.image != vk.chain_color || segment->depth.image != vk.chain_depth ||
		segment->color.info.imageView != last->color.info.imageView ||
		segment->depth.info.imageView != last->depth.info.imageView ||
		memcmp(&segment->area, &last->area, sizeof(segment->area)) || segment->view_mask != last->view_mask ||
		segment->layer != last->layer || segment->views != last->views ||
		last->color.resolve_view || last->depth.resolve_view)
		return 0;
	if (segment->color.info.imageView && (segment->color.info.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD ||
		segment->color.info.storeOp != last->color.info.storeOp))
		return 0;
	if (segment->depth.info.imageView && (segment->depth.info.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD ||
		segment->depth.stencil_load != VK_ATTACHMENT_LOAD_OP_LOAD ||
		segment->depth.info.storeOp != last->depth.info.storeOp))
		return 0;
	return 1;
}

/* the pass of this segment (its attachments known) begun: a piece of the
chain, put aside, or another chain's first */
static void aside_pass(uint32_t index, struct segment *segment)
{
	if (!vk.aside)
		return;
	if (vk.chain_head)
	{
		if (aside_continues(segment))
		{
			segment->piece = 1;
			vk.chain_last = index + 1;
			vk.segments[vk.chain_head - 1].chain_last = vk.chain_last;
			vk.statistics.passes_continued++;
			return;
		}
		if (segment->color.image && !segment->depth.image && segment->color.image->description.samples <= 1 &&
			segment->color.image != vk.chain_color && segment->color.image->aside_read != vk.chain_number)
			return;
	}
	vk.chain_number++;
	vk.chain_head = vk.chain_last = index + 1;
	vk.chain_color = segment->color.image;
	vk.chain_depth = segment->depth.image;
	segment->chain_last = index + 1;
}

/* the barrier after a pass: what it wrote (and resolved) before what comes
after it */
static void pass_barrier(VkCommandBuffer commands)
{
	/* (with fragment stores, its shaders' writes too: a storage buffer a
	pass's fragments write, the light transport's radiance cache
	(the old light pass), read and written by the passes after it.
	The stages are as before: the fragment stage is earlier than the
	attachments' output, so only what is made visible grows) */
	if (vk.capabilities.fragment_stores)
	{
		barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
			vk.narrow_barriers ? AFTER_IMAGE_STAGES : AFTER_STAGES,
			(vk.narrow_barriers ? AFTER_IMAGE_ACCESS : AFTER_ACCESS) | VK_ACCESS_SHADER_WRITE_BIT);
		return;
	}
	written_barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, 0);
}

/* a pass played: the first piece's to the last's (the same segment where
it has no other), begun with the first's loads, ended with the last's stores
and resolves, the pieces between executed in it */
static void pass_play(VkCommandBuffer main, uint32_t first, uint32_t last)
{
	struct segment *segment = &vk.segments[first], *end = &vk.segments[last];
	VkRenderingAttachmentInfo colors[1 + XGPU_VULKAN_EXTRA_TARGETS], depth, stencil;
	VkRenderingInfo rendering;
	uint32_t index;

	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	/* (a chain's pieces are all lists or all secondary command buffers) */
	rendering.flags = soft_of(segment->commands) ? 0 : VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
	rendering.renderArea = segment->area;
	rendering.layerCount = 1;
	rendering.viewMask = segment->view_mask;
	if (segment->color.info.imageView)
	{
		colors[0] = segment->color.info;
		colors[0].storeOp = store_choose(last, &end->color, 0);
		if (end->color.resolve_view)
		{
			colors[0].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
			colors[0].resolveImageView = end->color.resolve_view;
			colors[0].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
		}
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments = colors;
		/* (the extra attachments, display.temporal_aa's motion first, stored:
		the resolve reads it) */
		for (index = 0; index < segment->extra_count && segment->extras[index].info.imageView; index++)
		{
			colors[1 + index] = segment->extras[index].info;
			rendering.colorAttachmentCount = 2 + index;
		}
	}
	if (segment->depth.info.imageView)
	{
		depth = segment->depth.info;
		stencil = segment->depth.info;
		depth.storeOp = store_choose(last, &end->depth, 0);
		stencil.storeOp = store_choose(last, &end->depth, 1);
		stencil.loadOp = segment->depth.stencil_load;
		if (end->depth.resolve_view)
		{
			depth.resolveMode = stencil.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
			depth.resolveImageView = stencil.resolveImageView = end->depth.resolve_view;
			depth.resolveImageLayout = stencil.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
		}
		/* (a stencil alone: XGPU_VULKAN_FORMAT_S8) */
		rendering.pDepthAttachment = !end->depth.image || (end->depth.image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ?
			&depth : NULL;
		rendering.pStencilAttachment = &stencil;
	}
	/* (after the transfers its pieces use, where no barrier has put them
	before the passes yet: "the transfers a pass waits for") */
	if (transfers_tracked())
	{
		uint64_t transfer = 0;

		for (index = first; index <= last; index++)
		{
			if ((index == first || vk.segments[index].piece) && vk.segments[index].transfer > transfer)
				transfer = vk.segments[index].transfer;
		}
		if (transfer > vk.transfers_ordered)
		{
			barrier(main, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
				PASS_STAGES, PASS_ACCESS);
			vk.transfers_ordered = vk.transfers_played;
		}
	}
	vkCmdBeginRendering(main, &rendering);
	for (index = first; index <= last; index++)
	{
		if (index == first || vk.segments[index].piece)
		{
			const struct soft_commands *soft = soft_of(vk.segments[index].commands);

			if (soft)
				soft_play(main, soft);
			else
				vkCmdExecuteCommands(main, 1, &vk.segments[index].commands);
		}
	}
	vkCmdEndRendering(main);
	pass_barrier(main);
}

/* the submission's segments into the main command buffer, in order but for
what was put aside (before the chain it was put aside from, whose pieces
are then one pass): each pass begun with the stores chosen now */
static void segments_play(void)
{
	VkCommandBuffer main = vk.slot->main;
	uint32_t index, between;

	segment_close();
	pass_times_mark(main, NULL);
	timing_mark(main, NULL, 0, 0);
	kt_start(main);
	for (index = 0; index < vk.segment_count; index++)
	{
		struct segment *segment = &vk.segments[index];

		if (!segment->pass)
		{
			vkCmdExecuteCommands(main, 1, &segment->commands);
			if (segment->transfer > vk.transfers_played)
				vk.transfers_played = segment->transfer;
			pass_times_mark(main, segment->owner ? segment->owner : "outside passes");
			timing_outside_owner(segment->owner);
			timing_mark(main, NULL, 0, 1);
			kt_play(main, segment);
			continue;
		}
		if (segment->chain_last > index + 1)
		{
			uint32_t last = segment->chain_last - 1;

			for (between = index + 1; between < last; between++)
			{
				struct segment *aside = &vk.segments[between];

				if (aside->piece)
					continue;
				if (aside->pass)
				{
					pass_play(main, between, between);
					vk.statistics.passes_aside++;
					pass_times_mark_segment(main, aside, 1);
					timing_mark(main, aside, 1, 0);
					kt_play(main, aside);
				}
				else
				{
					vkCmdExecuteCommands(main, 1, &aside->commands);
					if (aside->transfer > vk.transfers_played)
						vk.transfers_played = aside->transfer;
					pass_times_mark(main, aside->owner ? aside->owner : "outside passes");
					timing_outside_owner(aside->owner);
					timing_mark(main, NULL, 0, 1);
					kt_play(main, aside);
				}
			}
			pass_play(main, index, last);
			pass_times_mark_segment(main, segment, 0);
			timing_mark(main, segment, 0, 0);
			kt_play(main, &vk.segments[last]);
			index = last;
			continue;
		}
		pass_play(main, index, index);
		pass_times_mark_segment(main, segment, 0);
		timing_mark(main, segment, 0, 0);
		kt_play(main, segment);
	}
	vk.segment_count = 0;
	soft_used = 0;
	aside_break();
}

/* the commands of work outside passes: the main command buffer's, or with
discards the segment of them being recorded */
static VkCommandBuffer outside_commands(void)
{
	struct segment *segment;

	if (!vk.deferred)
	{
		if (!vk.direct_outside)
			vk.direct_outside_owner = vk.pass_owner;
		vk.direct_outside = 1;
		kt_outside(vk.slot->main);
		return vk.slot->main;
	}
	if (vk.segment_open)
	{
		kt_outside(vk.segments[vk.segment_count - 1].commands);
		return vk.segments[vk.segment_count - 1].commands;
	}
	segment = segment_add();
	segment->owner = vk.pass_owner;
	segment->commands = secondary_begin(NULL);
	vk.segment_open = 1;
	kt_outside(segment->commands);
	return segment->commands;
}

/* without discards: the work outside passes recorded since the last
timestamp, timed (before a pass, and as the submission is made) */
static void direct_outside_mark(void)
{
	if (vk.deferred || !vk.direct_outside)
		return;
	vk.direct_outside = 0;
	pass_times_mark(vk.slot->main, vk.direct_outside_owner ? vk.direct_outside_owner : "outside passes");
	timing_outside_owner(vk.direct_outside_owner);
	timing_mark(vk.slot->main, NULL, 0, 1);
}

/* the main command buffer, outside a pass */
static VkCommandBuffer main_commands_from(const char *caller)
{
	vk.outside_work++;
	recording_begin();
	pass_end_from(caller);
	/* (put aside only where it is a copy or an image's upload, whose images
	are checked: other work ends the chain) */
	if (!vk.aside_allowed)
		aside_break();
	vk.aside_allowed = 0;
	return outside_commands();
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

static void gpu_time_start(void)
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
static void gpu_time_end_into(VkCommandBuffer commands)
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

static void draw_times_create(void)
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
static void draw_times_draw(VkCommandBuffer commands, const struct xgpu_vulkan_draw *draw, int after)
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
static void draw_times_frame_end(void)
{
	if (!draw_times.used || draw_times.pending || draw_times.frame != vk.frame)
		return;
	vkCmdWriteTimestamp(main_commands(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, draw_times.pool, draw_times.used);
	memset(&draw_times.draws[draw_times.used], 0, sizeof(draw_times.draws[0]));
	draw_times.used++;
	draw_times.pending = 1;
}

static int draw_times_order(const void *a, const void *b)
{
	const uint64_t *x = a, *y = b;

	return x[0] < y[0] ? -1 : x[0] > y[0];
}

/* the timed frame's times, once its submission is done */
static void draw_times_collect(void)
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

static void pass_times_create(void)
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
static int pass_times_due(void)
{
	return host_pass_times && !pass_times.pending && pass_times.used && pass_times.frame == vk.frame &&
		pass_times.used < PASS_TIMES_MAXIMUM;
}

/* a timestamp in the main command buffer, after the work label names (NULL:
a submission's start, which begins the frame's timing on a timed frame) */
static void pass_times_mark(VkCommandBuffer main, const char *label)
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
static const char *pass_times_label(const struct segment *segment, int aside)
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
static void pass_times_mark_segment(VkCommandBuffer main, const struct segment *segment, int aside)
{
	if (pass_times_due())
		pass_times_mark(main, pass_times_label(segment, aside));
}

static void pass_times_frame_end(void)
{
	if (pass_times.used && !pass_times.pending && pass_times.frame == vk.frame)
		pass_times.pending = 1;
}

static void pass_times_collect(void)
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

static int kt_on(void)
{
	return kt.every > 0;
}

static void kt_create(void)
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

/* (a submission's recording begun: the frame timed from here, every
kt.every frames, once the last timed frame was read back) */
static void kt_frame_begin(void)
{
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
static void kt_start(VkCommandBuffer commands)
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

static void kt_early(VkCommandBuffer early)
{
	struct kt_key key;

	if (!kt.active)
		return;
	kt_key_clear(&key, KT_EARLY);
	kt_record(early, &key);
}

static void kt_naming(int naming)
{
	kt.naming = naming;
}

static void kt_outside(VkCommandBuffer commands)
{
	struct kt_key key;

	if (!kt.active || kt.naming)
		return;
	kt_key_clear(&key, KT_OUTSIDE);
	key.owner = vk.pass_owner;
	kt_record(commands, &key);
}

/* (as a pass begins: without discards, before its vkCmdBeginRendering) */
static void kt_pass_begin(VkCommandBuffer commands)
{
	struct kt_key key;

	if (!kt.active)
		return;
	kt_key_clear(&key, KT_PASS);
	key.owner = vk.pass_owner;
	key.category = vk.pass_owner ? 0 : vk.pass_category;
	kt_record(commands, &key);
}

static void kt_draw(VkCommandBuffer commands, const struct xgpu_vulkan_draw *draw)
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
static void kt_pass_end(void)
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
static void kt_play(VkCommandBuffer main, const struct segment *segment)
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
static void kt_submit_main(void)
{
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

static void kt_submit_early(void)
{
	if (!kt.active || kt.early_key.place == KT_NONE)
		return;
	kt_mark(vk.slot->early, kt.early_key.label, 1);
	kt.early_key.place = KT_NONE;
}

/* (the frame's last submission made) */
static void kt_frame_end(uint64_t serial)
{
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
static void kt_measured(uint64_t serial, double milliseconds)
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
static void kt_stalled(uint64_t serial)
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

static void kt_collect(void)
{
	static uint64_t times[KT_QUERIES][2];
	static struct xgpu_vulkan_kernel_mark marks[KT_QUERIES];
	uint64_t mask = vk.timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << vk.timestamp_bits) - 1;
	uint32_t index;
	VkResult result;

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

static int timing_on(void)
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
static void timing_draw_mark(VkCommandBuffer commands, int after)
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
static void timing_early(VkCommandBuffer early, int end)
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
static void timing_outside_owner(const char *owner)
{
	timing.outside_owner = owner;
}

/* (segments_play) a submission's start (segment NULL, outside 0), or the
end of a pass (segment) or of work outside passes (outside) */
static void timing_mark(VkCommandBuffer main, const struct segment *segment, int aside, int outside)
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
static void timing_frame_end(void)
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

/* ---------- the upload ring */

static uint32_t ring_size_get(void)
{
	return vk.ring_size ? vk.ring_size : RING_SIZE_DEFAULT;
}

/* the start of size bytes at the ring's head, aligned, wrapped to the
ring's beginning rather than across its end */
static uint64_t ring_start(uint32_t size, uint32_t alignment)
{
	uint64_t ring_size = ring_size_get();
	uint64_t start = (vk.ring_head + alignment - 1) & ~(uint64_t)(alignment - 1);

	if (start / ring_size != (start + size - 1) / ring_size)
		start = (start + size - 1) / ring_size * ring_size;
	return start;
}

void *xgpu_vulkan_upload(uint32_t size, uint32_t alignment, struct xgpu_vulkan_range *range)
{
	uint64_t ring_size = ring_size_get();
	uint64_t start;

	if (!size || size > ring_size / 4)
		return NULL;
	recording_begin();
	start = ring_start(size, alignment);
	/* the bytes the GPU may still read: reclaim completed slots first so a
	stale ring_free_from never stalls the GPU, then wait for the oldest
	in-flight submission one step at a time, or (all of them are this
	recording's) submit it first */
	if (start + size - vk.ring_free_from > ring_size)
	{
		(void)completed_serial();
		ring_reclaim();
	}
	while (start + size - vk.ring_free_from > ring_size)
	{
		uint32_t index;
		uint64_t oldest = 0;

		for (index = 0; index < SLOTS; index++)
		{
			struct slot *slot = &vk.slots[index];

			if (slot->serial && slot->serial < vk.serial && slot->serial > vk.completed &&
				(!oldest || slot->serial < oldest))
				oldest = slot->serial;
		}
		if (oldest)
		{
			serial_wait(oldest);
			ring_reclaim();
			continue;
		}
		xgpu_vulkan_wait(xgpu_vulkan_fence());
		recording_begin();
		start = ring_start(size, alignment);
		if (start + size - vk.ring_free_from > ring_size)
			return NULL;
	}
	vk.ring_head = start + size;
	vk.statistics.ring_bytes += size;
	range->buffer = vk.ring;
	range->offset = start % ring_size;
	return vk.ring_mapped + range->offset;
}

static void stream_ring_destroy(void)
{
	if (vk.stream_ring && vk.device && vkDestroyBuffer)
		vkDestroyBuffer(vk.device, vk.stream_ring, NULL);
	if (vk.stream_ring_memory && vk.device && vkFreeMemory)
		vkFreeMemory(vk.device, vk.stream_ring_memory, NULL);
	vk.stream_ring = VK_NULL_HANDLE;
	vk.stream_ring_memory = VK_NULL_HANDLE;
	vk.stream_ring_ptr = NULL;
	vk.stream_ring_size = 0;
}

int xgpu_vulkan_set_stream_ring(void *ring, uint32_t size)
{
#ifndef VK_EXT_external_memory_host
	(void)ring;
	(void)size;
	return 0;
#else
	VkExternalMemoryBufferCreateInfo external_info;
	VkBufferCreateInfo buffer_info;
	VkMemoryRequirements requirements;
	VkMemoryHostPointerPropertiesEXT host_properties;
	VkImportMemoryHostPointerInfoEXT import_info;
	VkMemoryAllocateInfo allocate_info;
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	uint32_t type_bits;
	int type;

	if (!vk.device)
		return 0;
	if (vk.stream_ring)
	{
		if (vk.recording)
			xgpu_vulkan_fence();
		if (vkDeviceWaitIdle)
			vkDeviceWaitIdle(vk.device);
		stream_ring_destroy();
	}
	if (!ring || !size || !vk.external_memory_host || !vkGetMemoryHostPointerPropertiesEXT)
		return 0;
	if (((uintptr_t)ring & (uintptr_t)(vk.host_pointer_alignment - 1)) != 0 ||
		((VkDeviceSize)size & (vk.host_pointer_alignment - 1)) != 0)
		return 0;
	memset(&external_info, 0, sizeof(external_info));
	external_info.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
	external_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
	memset(&buffer_info, 0, sizeof(buffer_info));
	buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer_info.pNext = &external_info;
	buffer_info.size = size;
	buffer_info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
	buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk.device, &buffer_info, NULL, &buffer) != VK_SUCCESS)
		return 0;
	vkGetBufferMemoryRequirements(vk.device, buffer, &requirements);
	if (requirements.size > size ||
		(requirements.alignment && ((uintptr_t)ring % (uintptr_t)requirements.alignment) != 0))
	{
		vkDestroyBuffer(vk.device, buffer, NULL);
		return 0;
	}
	memset(&host_properties, 0, sizeof(host_properties));
	host_properties.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
	if (vkGetMemoryHostPointerPropertiesEXT(vk.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
		ring, &host_properties) != VK_SUCCESS)
	{
		vkDestroyBuffer(vk.device, buffer, NULL);
		return 0;
	}
	type_bits = requirements.memoryTypeBits & host_properties.memoryTypeBits;
	type = memory_type(type_bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
		VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
	if (type < 0)
		type = memory_type(type_bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
	if (type < 0)
	{
		vkDestroyBuffer(vk.device, buffer, NULL);
		return 0;
	}
	memset(&import_info, 0, sizeof(import_info));
	import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
	import_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
	import_info.pHostPointer = ring;
	memset(&allocate_info, 0, sizeof(allocate_info));
	allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate_info.pNext = &import_info;
	allocate_info.allocationSize = size;
	allocate_info.memoryTypeIndex = (uint32_t)type;
	if (vkAllocateMemory(vk.device, &allocate_info, NULL, &memory) != VK_SUCCESS)
	{
		vkDestroyBuffer(vk.device, buffer, NULL);
		return 0;
	}
	if (vkBindBufferMemory(vk.device, buffer, memory, 0) != VK_SUCCESS)
	{
		vkFreeMemory(vk.device, memory, NULL);
		vkDestroyBuffer(vk.device, buffer, NULL);
		return 0;
	}
	vk.stream_ring = buffer;
	vk.stream_ring_memory = memory;
	vk.stream_ring_ptr = (const unsigned char *)ring;
	vk.stream_ring_size = size;
	host_logf(HOST_LOG_INFO, "vulkan: zero-copy stream ring (%u MB, memory type %d, alignment %llu)",
		size >> 20, type, (unsigned long long)vk.host_pointer_alignment);
	return 1;
#endif
}

int xgpu_vulkan_stream_ring_range(const void *data, uint32_t bytes, uint32_t alignment,
	struct xgpu_vulkan_range *range)
{
	uintptr_t ptr, base, offset;

	if (!vk.stream_ring || !data || !bytes || !range)
		return 0;
	ptr = (uintptr_t)data;
	base = (uintptr_t)vk.stream_ring_ptr;
	if (ptr < base)
		return 0;
	offset = ptr - base;
	if (offset > (uintptr_t)vk.stream_ring_size || bytes > vk.stream_ring_size - (uint32_t)offset)
		return 0;
	if (alignment > 1 && (offset & (uintptr_t)(alignment - 1)) != 0)
		return 0;
	range->buffer = vk.stream_ring;
	range->offset = (VkDeviceSize)offset;
	return 1;
}

/* ---------- queries */

/* The visibility tests' counts reach the game as OpenCE's OpenGL backend's
did: the counts of a frame's tests copied at the next frame's end (by the
GPU, after that frame's work) and read at the end of the frame after it, so
that the game, drawing frame k + 1, has frame k - 2's. Here they are written into the
game's slots at the end of frame k (the frame's queries waited for, which
they have long been): with the guest waiting for each frame's GPU work (as
a test of the same frames does), the game has the same counts in the same
frames as it had with OpenGL. */
static void queries_publish(uint64_t last, int wait)
{
	/* the latest test of each slot, and its count so far */
	static uint64_t sums[XGPU_VULKAN_VISIBILITY_SLOTS];
	static float areas[XGPU_VULKAN_VISIBILITY_SLOTS];
	static uint32_t tests[XGPU_VULKAN_VISIBILITY_SLOTS];
	static uint8_t seen[XGPU_VULKAN_VISIBILITY_SLOTS];
	/* the game's number for the test each slot's count is of */
	static uint32_t numbers[XGPU_VULKAN_VISIBILITY_SLOTS];

	for (;;)
	{
		struct query_frame *frame = NULL;
		uint64_t *results = NULL;
		uint32_t query;
		int index;

		/* (the oldest frame's first: a slot's latest count wins) */
		for (index = 0; index < QUERY_FRAMES; index++)
		{
			struct query_frame *candidate = &vk.query_frames[index];

			if (candidate->in_use && candidate->serial && candidate->frame <= last &&
				(!frame || candidate->frame < frame->frame))
				frame = candidate;
		}
		if (!frame)
			return;
		if (!wait && !serial_passed(frame->serial))
			return;
		if (wait)
			serial_wait(frame->serial);
		memset(seen, 0, sizeof(seen));
		/* (in the order the tests were made: a slot tested twice in a frame
		has the later's count, a test of several queries their sum) */
		for (query = 0; query < frame->empty_count; query++)
		{
			uint16_t slot = frame->empty[query];

			if (slot < XGPU_VULKAN_VISIBILITY_SLOTS)
			{
				seen[slot] = 1;
				sums[slot] = 0;
				areas[slot] = 1.0f;
				tests[slot] = 0;
				numbers[slot] = frame->empty_numbers[query];
			}
		}
		if (frame->count)
		{
			results = malloc(frame->count * sizeof(*results));
			if (results && vkGetQueryPoolResults(vk.device, frame->pool, 0, frame->count, frame->count * sizeof(*results),
				results, sizeof(*results), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
			{
				for (query = 0; query < frame->count; query++)
				{
					uint16_t slot = frame->slots[query];

					if (slot >= XGPU_VULKAN_VISIBILITY_SLOTS)
						continue;
					if (!seen[slot] || tests[slot] != frame->tests[query])
					{
						sums[slot] = 0;
						tests[slot] = frame->tests[query];
						seen[slot] = 1;
					}
					sums[slot] += results[query];
					areas[slot] = frame->areas[query];
					numbers[slot] = frame->numbers[query];
				}
			}
			free(results);
			vkResetQueryPool(vk.device, frame->pool, 0, frame->count);
		}
		/* The shader counters are in test order: the last test of a slot
		wins, including a test whose count is zero. */
		for (query = 0; query < frame->counter_count; query++)
		{
			uint32_t slot = frame->counter_slots[query];
			uint32_t base = (uint32_t)(frame - vk.query_frames) * (XGPU_VULKAN_VISIBILITY_SLOTS + 1);

			if (slot >= XGPU_VULKAN_VISIBILITY_SLOTS)
				continue;
			seen[slot] = 1;
			sums[slot] = ((volatile uint32_t *)vk.samples->mapped)[base + query];
			areas[slot] = frame->counter_areas[query];
			numbers[slot] = frame->counter_numbers[query];
		}
		if (vk.visibility_output)
		{
			for (query = 0; query < XGPU_VULKAN_VISIBILITY_SLOTS; query++)
			{
				uint64_t count;

				if (!seen[query])
					continue;
				/* the count in the game's pixels (as OpenCE's OpenGL backend
				counted it) */
				count = areas[query] > 1.0f ? (uint64_t)((float)sums[query] / areas[query] + 0.5f) : sums[query];
				vk.visibility_output[query] = count < XGPU_VULKAN_VISIBILITY_MOST ? (uint32_t)count :
					XGPU_VULKAN_VISIBILITY_MOST;
				/* (the test's number after its count: xgpu_stream.h) */
				__atomic_store_n(&vk.visibility_output[XGPU_VULKAN_VISIBILITY_SLOTS + query], numbers[query],
					__ATOMIC_RELEASE);
			}
		}
		frame->count = 0;
		frame->empty_count = 0;
		frame->serial = 0;
		frame->in_use = 0;
	}
}

/* the frame being recorded's queries */
static struct query_frame *queries_current(void)
{
	int index;

	if (vk.queries)
		return vk.queries;
	for (;;)
	{
		for (index = 0; index < QUERY_FRAMES; index++)
		{
			if (!vk.query_frames[index].in_use)
			{
				vk.queries = &vk.query_frames[index];
				vk.queries->in_use = 1;
				vk.queries->serial = 0;
				vk.queries->frame = vk.frame;
				vk.queries->count = 0;
				vk.queries->empty_count = 0;
				vk.queries->counter_count = 0;
				memset((uint32_t *)vk.samples->mapped + index * (XGPU_VULKAN_VISIBILITY_SLOTS + 1), 0,
					(XGPU_VULKAN_VISIBILITY_SLOTS + 1) * sizeof(uint32_t));
				return vk.queries;
			}
		}
		/* (every pool in use: the oldest frame's counts written now) */
		{
			uint64_t oldest = 0;
			int found = 0;

			for (index = 0; index < QUERY_FRAMES; index++)
			{
				if (vk.query_frames[index].serial && (!found || vk.query_frames[index].frame < oldest))
				{
					oldest = vk.query_frames[index].frame;
					found = 1;
				}
			}
			if (!found)
				return NULL;
			queries_publish(oldest, 1);
		}
	}
}

/* a query of the current test begun (in a pass) */
static void test_query_begin(void)
{
	struct query_frame *frame;
	uint32_t views = vk.views ? vk.views : 1;
	uint32_t index;

	if (vk.sample_counting)
		return;
	frame = queries_current();
	if (!frame || frame->count + views > QUERIES_A_FRAME || vk.test_query_count >= 64)
		return;
	for (index = 0; index < views; index++)
	{
		frame->slots[frame->count + index] = 0xffff;
		frame->areas[frame->count + index] = 1.0f;
		frame->tests[frame->count + index] = vk.test_number;
	}
	vk.test_query_widths[vk.test_query_count] = (uint8_t)views;
	vk.test_queries[vk.test_query_count++] = frame->count;
	vkCmdBeginQuery(vk.pass_commands, frame->pool, frame->count, VK_QUERY_CONTROL_PRECISE_BIT);
	frame->count += views;
	vk.test_query_open = 1;
}

static void test_query_end(void)
{
	if (!vk.test_query_open)
		return;
	vkCmdEndQuery(vk.pass_commands, vk.queries->pool, vk.test_queries[vk.test_query_count - 1]);
	vk.test_query_open = 0;
}

void xgpu_vulkan_visibility_count_samples(int enabled)
{
	vk.sample_counting = enabled && vk.capabilities.fragment_stores;
}

uint32_t xgpu_vulkan_visibility_counter(void)
{
	struct query_frame *frame = vk.queries;

	if (!frame)
		return 0;
	return (uint32_t)(frame - vk.query_frames) * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) + frame->counter_count;
}

int64_t xgpu_vulkan_visibility_counter_take(uint32_t slot, uint32_t number)
{
	struct query_frame *frame = slot < XGPU_VULKAN_VISIBILITY_SLOTS ? queries_current() : NULL;
	uint32_t word;

	if (!frame || !vk.samples || frame->counter_count >= XGPU_VULKAN_VISIBILITY_SLOTS)
		return -1;
	word = (uint32_t)(frame - vk.query_frames) * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) + frame->counter_count;
	frame->counter_slots[frame->counter_count] = (uint16_t)slot;
	frame->counter_numbers[frame->counter_count] = number;
	frame->counter_areas[frame->counter_count++] = 1.0f;
	return (int64_t)word;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_visibility_counts(void)
{
	return vk.samples;
}

void xgpu_vulkan_visibility_begin(void)
{
	vk.test_active = 1;
	vk.test_number++;
	vk.test_query_count = 0;
	vk.test_query_open = 0;
	if (vk.sample_counting)
		queries_current();
	else if (vk.pass_active)
		test_query_begin();
}

void xgpu_vulkan_visibility_end(uint32_t slot, float area, uint32_t number)
{
	uint32_t index;

	if (!vk.test_active)
		return;
	if (vk.sample_counting)
	{
		struct query_frame *frame = vk.queries;

		if (frame && frame->counter_count < XGPU_VULKAN_VISIBILITY_SLOTS)
		{
			frame->counter_slots[frame->counter_count] = (uint16_t)slot;
			frame->counter_numbers[frame->counter_count] = number;
			frame->counter_areas[frame->counter_count++] = area;
		}
		vk.test_active = 0;
		return;
	}
	test_query_end();
	/* (a test that drew in no pass: its slot's count is 0, as a query
	that counted nothing) */
	if (!vk.test_query_count)
	{
		struct query_frame *frame = queries_current();

		if (frame && frame->empty_count < QUERIES_A_FRAME)
		{
			frame->empty_numbers[frame->empty_count] = number;
			frame->empty[frame->empty_count++] = (uint16_t)slot;
		}
		vk.test_active = 0;
		return;
	}
	for (index = 0; index < vk.test_query_count; index++)
	{
		uint32_t view;

		for (view = 0; view < vk.test_query_widths[index]; view++)
		{
			vk.queries->slots[vk.test_queries[index] + view] = (uint16_t)slot;
			vk.queries->areas[vk.test_queries[index] + view] = area;
			vk.queries->numbers[vk.test_queries[index] + view] = number;
		}
	}
	vk.test_active = 0;
	vk.test_query_count = 0;
}

void xgpu_vulkan_set_visibility_output(volatile uint32_t *counts)
{
	vk.visibility_output = counts;
}

/* ---------- images */

static VkFormat vulkan_format(uint8_t format)
{
	switch (format)
	{
	case XGPU_VULKAN_FORMAT_BGRA8: return VK_FORMAT_B8G8R8A8_UNORM;
	case XGPU_VULKAN_FORMAT_D24S8: return vk.depth_format;
	case XGPU_VULKAN_FORMAT_S8: return vk.stencil_format;
	case XGPU_VULKAN_FORMAT_DXT1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case XGPU_VULKAN_FORMAT_DXT3: return VK_FORMAT_BC2_UNORM_BLOCK;
	case XGPU_VULKAN_FORMAT_DXT5: return VK_FORMAT_BC3_UNORM_BLOCK;
	case XGPU_VULKAN_FORMAT_RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
	case XGPU_VULKAN_FORMAT_COVERAGE: return VK_FORMAT_R8_UNORM;
	case XGPU_VULKAN_FORMAT_RGBA32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
	case XGPU_VULKAN_FORMAT_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
	case XGPU_VULKAN_FORMAT_R16F: return VK_FORMAT_R16_SFLOAT;
	case XGPU_VULKAN_FORMAT_R32F: return VK_FORMAT_R32_SFLOAT;
	case XGPU_VULKAN_FORMAT_RGB10A2: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
	case XGPU_VULKAN_FORMAT_R11G11B10F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
	case XGPU_VULKAN_FORMAT_ASTC: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
	case XGPU_VULKAN_FORMAT_R8_SNORM: return VK_FORMAT_R8_SNORM;
	case XGPU_VULKAN_FORMAT_R8_UINT: return VK_FORMAT_R8_UINT;
	case XGPU_VULKAN_FORMAT_RG32_UINT: return VK_FORMAT_R32G32_UINT;
	case XGPU_VULKAN_FORMAT_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case XGPU_VULKAN_FORMAT_RG8_SNORM: return VK_FORMAT_R8G8_SNORM;
	case XGPU_VULKAN_FORMAT_RG8: return VK_FORMAT_R8G8_UNORM;
	case XGPU_VULKAN_FORMAT_RGBA16: return VK_FORMAT_R16G16B16A16_UNORM;
	default: return VK_FORMAT_UNDEFINED;
	}
}

static int format_blocks(uint8_t format)
{
	return format == XGPU_VULKAN_FORMAT_DXT1 || format == XGPU_VULKAN_FORMAT_DXT3 || format == XGPU_VULKAN_FORMAT_DXT5 ||
		format == XGPU_VULKAN_FORMAT_ASTC;
}

static VkComponentSwizzle swizzle_of(uint32_t source)
{
	static const VkComponentSwizzle components[4] =
	{
		VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A,
	};

	return components[source & 3];
}

/* (view_make's sampled: a depth/stencil image's stencil) */
#define VIEW_STENCIL 2

static VkImageView view_make(const struct xgpu_vulkan_image *image, VkImageViewType type, uint32_t first_layer,
	uint32_t layers, int sampled)
{
	VkImageViewCreateInfo info;
	VkImageView view = VK_NULL_HANDLE;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = image->image;
	info.viewType = type;
	info.format = image->format;
	/* (sampled: a depth/stencil image's depth, or with VIEW_STENCIL its
	stencil) */
	info.subresourceRange.aspectMask = sampled == VIEW_STENCIL ? VK_IMAGE_ASPECT_STENCIL_BIT :
		sampled && (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : image->aspect;
	info.subresourceRange.baseMipLevel = 0;
	info.subresourceRange.levelCount = sampled ? image->description.levels : 1;
	info.subresourceRange.baseArrayLayer = first_layer;
	info.subresourceRange.layerCount = layers;
	if (sampled && image->description.format == XGPU_VULKAN_FORMAT_COVERAGE)
	{
		info.components.r = info.components.g = info.components.b = VK_COMPONENT_SWIZZLE_ONE;
		info.components.a = VK_COMPONENT_SWIZZLE_R;
	}
	else if (sampled && (image->description.channels & 0x100))
	{
		uint32_t channels = image->description.channels;

		info.components.r = swizzle_of(channels);
		info.components.g = swizzle_of(channels >> 2);
		info.components.b = swizzle_of(channels >> 4);
		info.components.a = swizzle_of(channels >> 6);
	}
	check(vkCreateImageView(vk.device, &info, NULL, &view), "vkCreateImageView");
	return view;
}

/* ---------- memory of its own

The images share blocks of memory (memory_for). To the kernel's driver of a
tile-based GPU (V3D's) a block is one object, and a job waits for every
earlier job that uses an object it uses, whatever the Vulkan barriers say:
its passes are one queue, its copies between images another, and a copy and
a pass that touch the same block run one after the other though their images
differ. So a pass that sampled any texture of a block waited for the copy
that presented the frame before, where that frame's target was in the block.

The images that copies read and write while the frames are drawn (the
targets: presented, resolved, copied from; the textures copied into,
XGPU_VULKAN_USAGE_COPIED) therefore have memory of their own: a few dozen
allocations, and the textures still share theirs. With "the transfers a pass
waits for", a frame's first passes are then drawn while the frame before is
presented. Nothing drawn changes. */
static int memory_own(const struct xgpu_vulkan_image_description *description)
{
	return vk.own_memory && (description->usage & (XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COPIED)) != 0;
}

static int memory_of_its_own(const VkMemoryRequirements *requirements, VkImage image, struct allocation *allocation)
{
	int type = memory_type(requirements->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);

	if (type >= 0 && memory_dedicated_for(requirements->size, (uint32_t)type, image, allocation))
		return 1;
	return memory_for(requirements, allocation);
}

/* With discards: memory for a transient image, lazily allocated and its
own where the device has such memory (vk.transient 1), else as any image's */
static int memory_transient(const VkMemoryRequirements *requirements, VkImage image, struct allocation *allocation)
{
	int type = vk.transient == 1 ?
		memory_type(requirements->memoryTypeBits, VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, 0) : -1;

	if (type >= 0 && memory_dedicated_for(requirements->size, (uint32_t)type, image, allocation))
		return 1;
	return memory_for(requirements, allocation);
}

/* A transient image into the GENERAL layout, which it keeps, cleared as
any image is (zero; depth 1, stencil 0), by a pass: it may be used only as
an attachment. With the early work, before the work recorded so far. */
static void transient_clear(struct xgpu_vulkan_image *image, uint32_t layers)
{
	VkCommandBuffer commands = early_commands();
	VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	VkAccessFlags writes = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	int depth = (image->aspect & DEPTH_STENCIL_ASPECTS) != 0;
	VkImageMemoryBarrier transition;
	VkRenderingAttachmentInfo attachment;
	VkRenderingInfo rendering;
	VkImageView view = view_make(image, layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, 0, layers, 0);
	struct garbage item;

	memset(&transition, 0, sizeof(transition));
	transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	transition.dstAccessMask = writes;
	transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	transition.image = image->image;
	transition.subresourceRange.aspectMask = image->aspect;
	transition.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
	transition.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, stages, 0, 0, NULL, 0, NULL, 1, &transition);
	if (!view)
		return;
	memset(&attachment, 0, sizeof(attachment));
	attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	attachment.imageView = view;
	attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	if (depth)
		attachment.clearValue.depthStencil.depth = 1.0f;
	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rendering.renderArea.extent.width = image->description.width;
	rendering.renderArea.extent.height = image->description.height;
	rendering.layerCount = layers;
	if (depth)
	{
		rendering.pDepthAttachment = image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &attachment : NULL;
		rendering.pStencilAttachment = &attachment;
	}
	else
	{
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments = &attachment;
	}
	pass_after_transfers(commands, image, NULL);
	vkCmdBeginRendering(commands, &rendering);
	vkCmdEndRendering(commands);
	/* (before everything after it: the early work's end orders only its
	transfers) */
	barrier(commands, stages, writes, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	memset(&item, 0, sizeof(item));
	item.kind = _garbage_view;
	item.serial = vk.serial;
	item.view = view;
	garbage_add(&item);
}

static void resolve_light_prepare(const struct xgpu_vulkan_image *multisampled);
static int resolve_in_light(struct xgpu_vulkan_image *multisampled);
static int format_has(VkFormat format, int buffer, VkFormatFeatureFlags features);

struct xgpu_vulkan_image *xgpu_vulkan_image_create(const struct xgpu_vulkan_image_description *description)
{
	struct xgpu_vulkan_image *image = calloc(1, sizeof(*image));
	VkImageCreateInfo info;
	VkImageCompressionControlEXT uncompressed;
	VkMemoryRequirements requirements;
	uint32_t queue_families[2];
	uint32_t layers = 1;
	int interlocked;

	if (!image)
		return NULL;
	image->number = ++vk.image_number;
	image->content = ++vk.image_contents;
	image->description = *description;
	if (!image->description.levels)
		image->description.levels = 1;
	image->format = vulkan_format(description->format);
	image->aspect = description->format == XGPU_VULKAN_FORMAT_D24S8 ?
		VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	/* (a stencil alone, or the depth's format's where the device has none) */
	if (description->format == XGPU_VULKAN_FORMAT_S8)
		image->aspect = image->format == VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT :
			VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = description->type == XGPU_VULKAN_IMAGE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
	info.format = image->format;
	info.extent.width = description->width ? description->width : 1;
	info.extent.height = description->height ? description->height : 1;
	info.extent.depth = description->type == XGPU_VULKAN_IMAGE_3D ? description->depth_or_layers : 1;
	if (description->type == XGPU_VULKAN_IMAGE_CUBE)
	{
		layers = 6;
		info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	}
	else if (description->type == XGPU_VULKAN_IMAGE_2D_ARRAY)
	{
		layers = description->depth_or_layers ? description->depth_or_layers : 1;
	}
	info.mipLevels = image->description.levels;
	info.arrayLayers = layers;
	info.samples = description->samples > 1 ? (VkSampleCountFlagBits)description->samples : VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if (description->samples <= 1)
		info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
	if (description->usage & XGPU_VULKAN_USAGE_TARGET)
		info.usage |= image->aspect & DEPTH_STENCIL_ASPECTS ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if ((description->usage & XGPU_VULKAN_USAGE_INPUT) && vk.capabilities.color_read)
		info.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
	/* (and written by the interlocked draws as a storage image) */
	interlocked = (description->usage & XGPU_VULKAN_USAGE_INPUT) && vk.capabilities.pixel_interlock &&
		info.format == VK_FORMAT_R16G16B16A16_SFLOAT;
	if (interlocked)
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	/* (or by compute kernels, on every device: lt2's) */
	if ((description->usage & XGPU_VULKAN_USAGE_COMPUTE) && format_has(info.format, 0,
		VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	/* (with discards, where the device has lazily allocated memory: a
	multisampled target is an attachment alone, transient) */
	image->transient = vk.transient && description->samples > 1 && (description->usage & XGPU_VULKAN_USAGE_TARGET) &&
		!(info.usage & VK_IMAGE_USAGE_STORAGE_BIT);
	if (image->transient)
		info.usage = (info.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)) | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (async_compute_active() && vk.async_images_concurrent && vk.async_image_hint && !image->transient &&
		(info.usage & (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)))
	{
		queue_families[0] = vk.queue_family;
		queue_families[1] = vk.async_family;
		info.sharingMode = VK_SHARING_MODE_CONCURRENT;
		info.queueFamilyIndexCount = 2;
		info.pQueueFamilyIndices = queue_families;
	}
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	/* (a target the interlocked draws write as a storage image while the
	pass draws into it, uncompressed where the device can say so: RADV's
	DCC left specks of other colours where it was compressed, on an RDNA
	3.5 GPU, Mesa 26.2) */
	memset(&uncompressed, 0, sizeof(uncompressed));
	uncompressed.sType = VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT;
	uncompressed.flags = VK_IMAGE_COMPRESSION_DISABLED_EXT;
	if (interlocked && vk.compression_control)
		info.pNext = &uncompressed;
	if (image->format == VK_FORMAT_UNDEFINED || !check(vkCreateImage(vk.device, &info, NULL, &image->image), "vkCreateImage"))
	{
		host_logf(HOST_LOG_ERROR, "vulkan: cannot make a %ux%u image of format %u", description->width, description->height,
			(unsigned)description->format);
		if (image->format != VK_FORMAT_UNDEFINED)
			xgpu_vulkan_fail("a %ux%u image of format %u not made", description->width, description->height,
				(unsigned)description->format);
		free(image);
		return NULL;
	}
	image->storage = (info.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
	{
		int want_dedicated = memory_own(description);

		if (vkGetImageMemoryRequirements2_fn)
		{
			VkImageMemoryRequirementsInfo2 req_info;
			VkMemoryRequirements2 req2;
			VkMemoryDedicatedRequirements ded_req;

			memset(&req_info, 0, sizeof(req_info));
			req_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
			req_info.image = image->image;
			memset(&ded_req, 0, sizeof(ded_req));
			ded_req.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
			memset(&req2, 0, sizeof(req2));
			req2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
			req2.pNext = &ded_req;
			vkGetImageMemoryRequirements2_fn(vk.device, &req_info, &req2);
			requirements = req2.memoryRequirements;
			if (ded_req.requiresDedicatedAllocation ||
				(ded_req.prefersDedicatedAllocation && (description->usage & XGPU_VULKAN_USAGE_TARGET)))
				want_dedicated = 1;
		}
		else
			vkGetImageMemoryRequirements(vk.device, image->image, &requirements);
		if (!(image->transient ? memory_transient(&requirements, image->image, &image->memory) :
			want_dedicated ? memory_of_its_own(&requirements, image->image, &image->memory) :
			memory_for(&requirements, &image->memory)) ||
			!check(vkBindImageMemory(vk.device, image->image, image->memory.memory, image->memory.offset), "vkBindImageMemory"))
		{
			xgpu_vulkan_fail("no memory for a %ux%u image of format %u (%llu bytes)", description->width,
				description->height, (unsigned)description->format, (unsigned long long)requirements.size);
			vkDestroyImage(vk.device, image->image, NULL);
			memory_release(&image->memory);
			free(image);
			return NULL;
		}
	}
	if (description->samples <= 1)
	{
		VkImageViewType type = description->type == XGPU_VULKAN_IMAGE_3D ? VK_IMAGE_VIEW_TYPE_3D :
			description->type == XGPU_VULKAN_IMAGE_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE :
			description->type == XGPU_VULKAN_IMAGE_2D_ARRAY ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;

		image->sampled = view_make(image, type, 0, layers, 1);
	}
	else
	{
		/* (a multisampled colour's resolve in light, #1227) */
		resolve_light_prepare(image);
	}
	if (image->transient)
	{
		transient_clear(image, layers);
		return image;
	}
	/* (into the GENERAL layout, which it keeps, its texels zero: before the
	work recorded so far, or with the early work) */
	{
		VkCommandBuffer commands = early_commands();
		VkImageMemoryBarrier transition;

		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.srcAccessMask = 0;
		transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = image->image;
		transition.subresourceRange.aspectMask = image->aspect;
		transition.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
		transition.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
			1, &transition);
		if (image->aspect & DEPTH_STENCIL_ASPECTS)
		{
			VkClearDepthStencilValue clear = { 1.0f, 0 };

			vkCmdClearDepthStencilImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1,
				&transition.subresourceRange);
		}
		else if (!format_blocks(description->format))
		{
			VkClearColorValue clear;

			memset(&clear, 0, sizeof(clear));
			vkCmdClearColorImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &transition.subresourceRange);
		}
		/* (before the uploads after it) */
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
	}
	return image;
}

void xgpu_vulkan_lt2_cache_forget(void);
void xgpu_vulkan_lt2_image_destroyed(const struct xgpu_vulkan_image *image);

void xgpu_vulkan_image_destroy(struct xgpu_vulkan_image *image)
{
	struct garbage item;
	uint32_t index;

	if (!image)
		return;
	xgpu_vulkan_lt2_image_destroyed(image);
	for (index = 0; index < vk.extra_count && vk.extras[index] != image; index++)
		;
	if (vk.color == image || vk.depth == image || index < vk.extra_count || vk.extras_of == image)
	{
		pass_end();
		if (vk.color == image)
			vk.color = NULL;
		if (vk.depth == image)
			vk.depth = NULL;
		if (index < vk.extra_count || vk.extras_of == image)
		{
			memset(vk.extras, 0, sizeof(vk.extras));
			vk.extra_count = 0;
			vk.extras_of = NULL;
		}
	}
	if (image == vk.chain_color || image == vk.chain_depth)
		aside_break();
	/* (the occlusion's sets never name it again: an image let go of while
	one of them still named it was read through, and had its views made in,
	after it was freed, and a new image made at its address was taken for
	it; a reload's or a checkpoint's images, xgpu_vulkan_lt.c) */
	if (vk.rt_bounce == image || vk.lt_grid == image || vk.lt_glass == image ||
		vk.lt_sky == image || vk.light_shadows == image)
	{
		if (vk.rt_bounce == image)
			vk.rt_bounce = NULL;
		if (vk.lt_grid == image)
			vk.lt_grid = NULL;
		if (vk.lt_glass == image)
			vk.lt_glass = NULL;
		if (vk.lt_sky == image)
			vk.lt_sky = NULL;
		if (vk.light_shadows == image)
			vk.light_shadows = NULL;
		xgpu_vulkan_world_ao_touch();
	}
	/* (and lt2's readers' images: the pre-pass's guides, let go of on a
	new level's lights before lt2 drew again, were named by the next frame's
	first draws' set, a freed image's view in vkUpdateDescriptorSets) */
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		if (vk.lt2_read[index] == image)
		{
			vk.lt2_read[index] = NULL;
			xgpu_vulkan_world_ao_touch();
		}
	}
	/* (with discards: the submission's passes keep their views, which are
	freed after it, and store what they drew as before) */
	for (index = 0; index < vk.segment_count; index++)
	{
		struct segment *segment = &vk.segments[index];

		if (segment->color.image == image)
			segment->color.image = NULL;
		if (segment->depth.image == image)
			segment->depth.image = NULL;
	}
	if (vk.last_texture_valid)
	{
		for (index = 0; index < XGPU_VULKAN_TEXTURES; index++)
		{
			if (vk.last_textures[index].image == image)
				vk.last_texture_valid = 0;
		}
	}
	/* (a command buffer that had pushed this view cannot keep it after the
	image has been let go of) */
	vk.pushed_textures_valid = 0;
	memset(&item, 0, sizeof(item));
	/* (after the submission being recorded, which may use it) */
	item.serial = vk.serial;
	item.kind = _garbage_view;
	if (image->sampled)
	{
		item.view = image->sampled;
		garbage_add(&item);
	}
	if (image->sampled_2d)
	{
		item.view = image->sampled_2d;
		garbage_add(&item);
	}
	if (image->sampled_stencil)
	{
		item.view = image->sampled_stencil;
		garbage_add(&item);
	}
	for (index = 0; index < image->attachment_count; index++)
	{
		if (image->attachments[index])
		{
			item.view = image->attachments[index];
			garbage_add(&item);
		}
	}
	item.kind = _garbage_image;
	item.image = image->image;
	item.memory = image->memory;
	garbage_add(&item);
	free(image->attachments);
	free(image);
}

const struct xgpu_vulkan_image_description *xgpu_vulkan_image_description(const struct xgpu_vulkan_image *image)
{
	return &image->description;
}

uint64_t xgpu_vulkan_image_content(const struct xgpu_vulkan_image *image)
{
	return image ? image->content : 0;
}

struct xgpu_vulkan_image *xgpu_vulkan_image_vertex_read(struct xgpu_vulkan_image *image)
{
	if (image)
		image->vertex_read = 1;
	return image;
}

/* the commands an upload into an image goes in: the early ones where no
work recorded so far in this submission uses it */
static VkCommandBuffer upload_commands(uint64_t used, int image)
{
	if (vk.recording && used == vk.serial)
	{
		vk.statistics.uploads_ordered++;
		/* (an image's: put aside where the chain has not sampled it) */
		vk.aside_allowed = image;
		return main_commands();
	}
	vk.statistics.uploads_early++;
	return early_commands();
}

/* Main transfers must be visible to draws: to their vertex stages too
where those read what was written (vertex_read: a buffer, an image
marked so, AFTER_IMAGE_STAGES). Early transfers also need an order among
themselves: a watched buffer page can be uploaded more than once before
any draw uses it. */
static void transfer_done(VkCommandBuffer commands, int vertex_read)
{
	if (commands != vk.slot->early)
	{
		written_barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
			vertex_read);
		/* (for the first pass after it: pass_begin) */
		vk.vertex_barrier_unused = 1;
	}
	else
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
}

/* ... of images, one written and one (or none) read: with its number, the
passes that use them wait for it themselves ("the transfers a pass waits
for"), and the barrier is for the transfers after it alone */
static void image_transfer_done(VkCommandBuffer commands, struct xgpu_vulkan_image *written, struct xgpu_vulkan_image *read)
{
	if (!written->vertex_read && transfer_numbered(commands, written, read))
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
	else
		transfer_done(commands, written->vertex_read);
}

/* ... that read an image and wrote none of the renderer's (into the
swapchain's, a buffer): a pass that draws into the image again waits by its
number, a transfer into it (the next frame's resolve) by this barrier.
Without a number, the next frame's first barrier is the wide one */
static void image_read_done(VkCommandBuffer commands, struct xgpu_vulkan_image *read)
{
	if (transfer_numbered(commands, NULL, read))
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	else
		vk.transfer_unnumbered = 1;
}

void xgpu_vulkan_image_upload(struct xgpu_vulkan_image *image, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
	uint32_t z, uint32_t width, uint32_t height, uint32_t depth, const void *data, uint32_t bytes_per_row,
	uint32_t bytes_per_image)
{
	const struct xgpu_vulkan_image_description *description = &image->description;
	int blocks = format_blocks(description->format);
	uint32_t texel = description->format == XGPU_VULKAN_FORMAT_COVERAGE ||
		description->format == XGPU_VULKAN_FORMAT_R8_SNORM ||
		description->format == XGPU_VULKAN_FORMAT_R8_UINT ? 1 :
		description->format == XGPU_VULKAN_FORMAT_RG8_SNORM || description->format == XGPU_VULKAN_FORMAT_RG8 ||
		description->format == XGPU_VULKAN_FORMAT_R16F ? 2 :
		description->format == XGPU_VULKAN_FORMAT_RGBA32_UINT || description->format == XGPU_VULKAN_FORMAT_RGBA32F ? 16 :
		description->format == XGPU_VULKAN_FORMAT_RGBA16F || description->format == XGPU_VULKAN_FORMAT_RG32_UINT ||
		description->format == XGPU_VULKAN_FORMAT_RGBA16 ? 8 : 4;
	uint32_t rows = blocks ? (height + 3) / 4 : height;
	uint32_t row_bytes = blocks ? (description->format == XGPU_VULKAN_FORMAT_DXT1 ? 8 : 16) * ((width + 3) / 4) :
		width * texel;
	uint32_t size, slice, row;
	struct xgpu_vulkan_range range;
	unsigned char *staging;
	VkBufferImageCopy copy;
	VkCommandBuffer commands;

	if (!depth)
		depth = 1;
	if (!bytes_per_row)
		bytes_per_row = row_bytes;
	if (!bytes_per_image)
		bytes_per_image = bytes_per_row * rows;
	size = row_bytes * rows * depth;
	staging = xgpu_vulkan_upload(size, 16, &range);
	if (!staging)
		return;
	/* (the commands chosen first: the upload may have submitted the
	recording) */
	commands = upload_commands(image->used, 1);
	/* (an early upload is played before every pass of the submission: not
	a use by the pass being recorded, which would mark it read by the
	chain's piece and then the write after that read, ending the chain;
	a draw of the submission samples it after) */
	if (vk.deferred && commands == vk.slot->early)
	{
		image_first_use(image, 0, "an early upload");
		image->writes++;
		image->content = ++vk.image_contents;
	}
	else
	{
		image_use(image);
		image_written(image);
	}
	for (slice = 0; slice < depth; slice++)
	{
		for (row = 0; row < rows; row++)
		{
			memcpy(staging + (slice * rows + row) * row_bytes,
				(const unsigned char *)data + slice * bytes_per_image + row * bytes_per_row, row_bytes);
		}
	}
	memset(&copy, 0, sizeof(copy));
	copy.bufferOffset = range.offset;
	copy.imageSubresource.aspectMask = image->aspect;
	copy.imageSubresource.mipLevel = level;
	copy.imageSubresource.baseArrayLayer = description->type == XGPU_VULKAN_IMAGE_3D ? 0 : layer;
	copy.imageSubresource.layerCount = 1;
	copy.imageOffset.x = (int32_t)x;
	copy.imageOffset.y = (int32_t)y;
	copy.imageOffset.z = (int32_t)z;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = depth;
	vkCmdCopyBufferToImage(commands, range.buffer, image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
	image_transfer_done(commands, image, NULL);
}

void xgpu_vulkan_image_make_levels(struct xgpu_vulkan_image *image, uint32_t from)
{
	const struct xgpu_vulkan_image_description *description = &image->description;
	int is_target = (description->usage & XGPU_VULKAN_USAGE_TARGET) != 0;
	VkCommandBuffer commands = is_target ? main_commands() : upload_commands(image->used, 1);
	uint32_t level, layers = description->type == XGPU_VULKAN_IMAGE_CUBE ? 6 :
		description->type == XGPU_VULKAN_IMAGE_2D_ARRAY ? description->depth_or_layers : 1;

	image_use(image);
	image_written(image);
	if (!from)
		from = 1;
	for (level = from; level < description->levels; level++)
	{
		VkImageBlit blit;
		int32_t width = (int32_t)(description->width >> (level - 1)), height = (int32_t)(description->height >> (level - 1));
		int32_t depth = description->type == XGPU_VULKAN_IMAGE_3D ? (int32_t)(description->depth_or_layers >> (level - 1)) : 1;

		if (level == from && is_target)
			barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		else
			barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = image->aspect;
		blit.srcSubresource.mipLevel = level - 1;
		blit.dstSubresource.mipLevel = level;
		blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = layers;
		blit.srcOffsets[1].x = width > 0 ? width : 1;
		blit.srcOffsets[1].y = height > 0 ? height : 1;
		blit.srcOffsets[1].z = depth > 0 ? depth : 1;
		blit.dstOffsets[1].x = width > 1 ? width / 2 : 1;
		blit.dstOffsets[1].y = height > 1 ? height / 2 : 1;
		blit.dstOffsets[1].z = depth > 1 ? depth / 2 : 1;
		vkCmdBlitImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
			VK_FILTER_LINEAR);
	}
	image_transfer_done(commands, image, NULL);
}

static int image_copy(struct xgpu_vulkan_image *source, uint32_t source_level, uint32_t source_layer,
	struct xgpu_vulkan_image *destination, uint32_t destination_level, uint32_t destination_layer,
	VkImageAspectFlags alone);

void xgpu_vulkan_image_copy(struct xgpu_vulkan_image *source, uint32_t source_level, uint32_t source_layer,
	struct xgpu_vulkan_image *destination, uint32_t destination_level, uint32_t destination_layer)
{
	if (xgpu_vulkan_dlss_rr_linear_pending())
	{
		xgpu_vulkan_dlss_rr_flush_linear(source);
		xgpu_vulkan_dlss_rr_flush_linear(destination);
	}
	(void)image_copy(source, source_level, source_layer, destination, destination_level, destination_layer, 0);
}

int xgpu_vulkan_image_copy_depth(struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *destination)
{
	uint32_t layer;

	if (!source || !destination || !(source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ||
		source->aspect != destination->aspect || source->description.format != destination->description.format ||
		source->description.samples > 1 || destination->description.samples > 1 ||
		source->description.width != destination->description.width ||
		source->description.height != destination->description.height ||
		source->description.depth_or_layers != destination->description.depth_or_layers)
	{
		return 0;
	}
	/* (each layer: the VR mode's eyes) */
	for (layer = 0; layer < (source->description.depth_or_layers ? source->description.depth_or_layers : 1); layer++)
	{
		if (!image_copy(source, 0, layer, destination, 0, layer, VK_IMAGE_ASPECT_DEPTH_BIT))
			return 0;
	}
	return 1;
}

int xgpu_vulkan_image_copy_stencil(struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *destination)
{
	if (!source || !destination || !(source->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ||
		source->aspect != destination->aspect || source->description.format != destination->description.format ||
		source->description.samples > 1 || destination->description.samples > 1 ||
		source->description.width != destination->description.width ||
		source->description.height != destination->description.height ||
		source->description.depth_or_layers > 1 || destination->description.depth_or_layers > 1)
	{
		return 0;
	}
	return image_copy(source, 0, 0, destination, 0, 0, VK_IMAGE_ASPECT_STENCIL_BIT);
}

static int image_copy(struct xgpu_vulkan_image *source, uint32_t source_level, uint32_t source_layer,
	struct xgpu_vulkan_image *destination, uint32_t destination_level, uint32_t destination_layer,
	VkImageAspectFlags alone)
{
	VkCommandBuffer commands;
	VkImageCopy copy;
	uint32_t width = source->description.width >> source_level, height = source->description.height >> source_level;
	uint32_t destination_width = destination->description.width >> destination_level;
	uint32_t destination_height = destination->description.height >> destination_level;

	/* (put aside where the chain neither drew nor sampled its images) */
	vk.aside_allowed = 1;
	commands = main_commands();
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = source->aspect;
	copy.srcSubresource.mipLevel = source_level;
	copy.srcSubresource.baseArrayLayer = source_layer;
	copy.srcSubresource.layerCount = 1;
	copy.dstSubresource.aspectMask = destination->aspect;
	copy.dstSubresource.mipLevel = destination_level;
	copy.dstSubresource.baseArrayLayer = destination_layer;
	copy.dstSubresource.layerCount = 1;
	copy.extent.width = (width < destination_width ? width : destination_width);
	copy.extent.height = (height < destination_height ? height : destination_height);
	copy.extent.depth = 1;
	/* (a transient image is an attachment alone: the stream copies no
	multisampled image) */
	if (!copy.extent.width || !copy.extent.height || source->transient || destination->transient)
		return 0;
	source->used = destination->used = vk.serial;
	image_use(source);
	image_use(destination);
	image_written(destination);
	/* (a depth/stencil image's aspects one at a time; one alone: the
	destination's other kept) */
	if (source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
	{
		copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		if (alone != VK_IMAGE_ASPECT_STENCIL_BIT)
			vkCmdCopyImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination->image, VK_IMAGE_LAYOUT_GENERAL, 1,
				&copy);
		copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
	}
	if (alone != VK_IMAGE_ASPECT_DEPTH_BIT || !(source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))
		vkCmdCopyImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
	image_transfer_done(commands, destination, source);
	return 1;
}

void xgpu_vulkan_image_copy_rectangle(struct xgpu_vulkan_image *source, uint32_t source_layer,
	struct xgpu_vulkan_image *destination, const int32_t rectangle[4])
{
	VkCommandBuffer commands;
	VkImageCopy copy;
	int32_t right = rectangle[2], bottom = rectangle[3];

	if (xgpu_vulkan_dlss_rr_linear_pending())
	{
		xgpu_vulkan_dlss_rr_flush_linear(source);
		xgpu_vulkan_dlss_rr_flush_linear(destination);
	}

	/* (inside both) */
	if (right > (int32_t)source->description.width)
		right = (int32_t)source->description.width;
	if (right > (int32_t)destination->description.width)
		right = (int32_t)destination->description.width;
	if (bottom > (int32_t)source->description.height)
		bottom = (int32_t)source->description.height;
	if (bottom > (int32_t)destination->description.height)
		bottom = (int32_t)destination->description.height;
	if (rectangle[0] < 0 || rectangle[1] < 0 || right <= rectangle[0] || bottom <= rectangle[1] ||
		(source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || source->transient || destination->transient)
		return;
	vk.aside_allowed = 1;
	commands = main_commands();
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.srcSubresource.baseArrayLayer = source_layer;
	copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
	copy.srcOffset.x = copy.dstOffset.x = rectangle[0];
	copy.srcOffset.y = copy.dstOffset.y = rectangle[1];
	copy.extent.width = (uint32_t)(right - rectangle[0]);
	copy.extent.height = (uint32_t)(bottom - rectangle[1]);
	copy.extent.depth = 1;
	source->used = destination->used = vk.serial;
	image_use(source);
	image_use(destination);
	image_written(destination);
	vkCmdCopyImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
	image_transfer_done(commands, destination, source);
}

/* the kernel whose work xgpu_vulkan_outside_begin begins, its timed work's
name (NULL: the owner's) */
static const char *outside_kernel;

/* display.temporal_aa "fsr"'s work (xgpu_vulkan_fsr.c): compute passes,
copies and a blit outside the passes, between barriers as wide as the
replay's (inspect_after): what came before done, what comes after waiting.
Its transfers take no numbers (the next frame's first barrier is the wide
one) */
/* (lt2's) the next outside work's name for the timings: its kernel's
source (NULL: the pass owner's) */
void xgpu_vulkan_outside_kernel(const char *name)
{
	outside_kernel = name;
}

/* (lt2's) the device its own pipelines and sets are made on, as the FSR's */
void xgpu_vulkan_lt2_device(struct xgpu_vulkan_fsr_device *device)
{
	device->device = vk.device;
	device->get_device_proc_addr = vkGetDeviceProcAddr;
	device->memory = vk.memory_properties;
	device->cache = vk.pipeline_cache;
	device->max_storage_buffer_range = vk.properties.limits.maxStorageBufferRange;
}

VkCommandBuffer xgpu_vulkan_outside_begin(struct xgpu_vulkan_image *const *read, uint32_t read_count,
	struct xgpu_vulkan_image *const *written, uint32_t written_count)
{
	VkCommandBuffer commands;
	uint32_t index;

	VkPipelineStageFlags src_stages, dst_stages;

	/* (debug.kernel_times: the work before it timed as what it was where
	this is named, below, not as work outside passes of its own) */
	kt_naming(outside_kernel || vk.pass_owner);
	commands = main_commands();
	kt_naming(0);
	vk.outside_begun = vk.outside_work;
	vk.outside_begun_commands = commands;

	for (index = 0; index < read_count + written_count; index++)
	{
		struct xgpu_vulkan_image *image = index < read_count ? read[index] : written[index - read_count];

		if (!image)
			continue;
		image->used = vk.serial;
		image_use(image);
		if (index >= read_count)
			image_written(image);
	}
	vk.transfer_unnumbered = 1;
	src_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dst_stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
		VK_PIPELINE_STAGE_TRANSFER_BIT;
	if (vk.capabilities.ray_queries)
	{
		src_stages |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
		dst_stages |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
	}
#ifdef VK_KHR_ray_tracing_pipeline
	if (vk.capabilities.ray_tracing_ser)
	{
		src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
		dst_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
	}
#endif
	barrier(commands, src_stages, VK_ACCESS_MEMORY_WRITE_BIT, dst_stages,
		VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	/* (timed for a caller as its own, between the barriers: named by the
	kernel launched, else by the setting that owns it) */
	xgpu_vulkan_work_timed(commands, outside_kernel ? outside_kernel : vk.pass_owner, 0);
	return commands;
}

int xgpu_vulkan_outside_current(VkCommandBuffer commands)
{
	if (!commands || !vk.recording || vk.pass_active || commands != vk.outside_begun_commands ||
		vk.outside_work != vk.outside_begun)
		return 0;
	if (!vk.deferred)
		return commands == vk.slot->main;
	return vk.segment_open && vk.segment_count && !vk.segments[vk.segment_count - 1].pass &&
		vk.segments[vk.segment_count - 1].commands == commands;
}

void xgpu_vulkan_outside_close_before_pass(void (*close)(void))
{
	vk.outside_close = close;
}

int xgpu_vulkan_inside_pass(VkCommandBuffer commands)
{
	return commands && vk.recording && vk.pass_active && commands == vk.pass_commands;
}

void xgpu_vulkan_outside_end(VkCommandBuffer commands)
{
	VkPipelineStageFlags src_stages, dst_stages;

	xgpu_vulkan_work_timed(commands, NULL, 1);
	src_stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dst_stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
		VK_PIPELINE_STAGE_TRANSFER_BIT;
	if (vk.capabilities.ray_queries)
	{
		src_stages |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
		dst_stages |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
	}
#ifdef VK_KHR_ray_tracing_pipeline
	if (vk.capabilities.ray_tracing_ser)
	{
		src_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
		dst_stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
	}
#endif
	barrier(commands, src_stages, VK_ACCESS_MEMORY_WRITE_BIT, dst_stages,
		VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	/* (the draws after it bind their state again: the compute pipelines
	took the bind point's descriptor sets' place in the command buffer) */
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
	vk.pushed_textures_valid = 0;
}

VkImage xgpu_vulkan_image_handle(const struct xgpu_vulkan_image *image)
{
	return image ? image->image : VK_NULL_HANDLE;
}

VkImageView xgpu_vulkan_image_view(const struct xgpu_vulkan_image *image)
{
	return image ? image->sampled : VK_NULL_HANDLE;
}

int xgpu_vulkan_image_storage(const struct xgpu_vulkan_image *image)
{
	return image && image->storage;
}

VkFormat xgpu_vulkan_image_format(const struct xgpu_vulkan_image *image)
{
	return image ? image->format : VK_FORMAT_UNDEFINED;
}

/* OpenXR guarantees this layout after xrWaitSwapchainImage and requires
it again at release. The copy preserves encoded colour bytes, as GL does
with FRAMEBUFFER_SRGB disabled, including for the runtime's sRGB images. */
void xgpu_vulkan_image_to_runtime(struct xgpu_vulkan_image *source, VkImage destination, uint32_t layers)
{
	VkCommandBuffer commands;
	VkImageMemoryBarrier transition;
	VkImageCopy copy;
	int depth;
	VkImageLayout acquired_layout;
	VkPipelineStageFlags attachment_stages;
	VkAccessFlags attachment_access;

	if (!source || !destination || !layers || source->transient)
		return;
	depth = (source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
	acquired_layout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	attachment_stages = depth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT :
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	attachment_access = depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT :
		VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	commands = main_commands();
	image_use(source);
	memset(&transition, 0, sizeof(transition));
	transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	transition.srcAccessMask = attachment_access;
	transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	transition.oldLayout = acquired_layout;
	transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	transition.image = destination;
	transition.subresourceRange.aspectMask = source->aspect;
	transition.subresourceRange.levelCount = 1;
	transition.subresourceRange.layerCount = layers;
	vkCmdPipelineBarrier(commands, attachment_stages, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, NULL, 0, NULL, 1, &transition);
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = layers;
	copy.extent.width = source->description.width;
	copy.extent.height = source->description.height;
	copy.extent.depth = 1;
	vkCmdCopyImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &copy);
	if (depth)
	{
		copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
		vkCmdCopyImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			1, &copy);
	}
	/* (what draws or copies into the source again comes after this) */
	image_read_done(commands, source);
	transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	transition.dstAccessMask = attachment_access;
	transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	transition.newLayout = acquired_layout;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, attachment_stages,
		0, 0, NULL, 0, NULL, 1, &transition);
	source->used = vk.serial;
}

VkFormat xgpu_vulkan_depth_format(void)
{
	return vk.depth_format;
}

static VkImageView attachment_view(struct xgpu_vulkan_image *image, uint32_t layer, uint32_t views);

/* With discards: a multisampled image's resolve made in the pass that has
just drawn it (the submission's last segment), as that pass ends, where
that is the resolve outside it: the pass is of the whole image's first
layer, the image resolved into has its size and format, and nothing used
that image since the pass began. 1 if it is. */
static int resolve_in_pass(struct xgpu_vulkan_image *multisampled, struct xgpu_vulkan_image *image)
{
	int depth = (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
	struct segment *segment;
	struct pass_attachment *attachment;
	VkImageView view;

	if (!vk.deferred || !vk.recording || (depth && !vk.depth_resolve))
		return 0;
	pass_end();
	if (vk.segment_open || !vk.segment_count)
		return 0;
	segment = &vk.segments[vk.segment_count - 1];
	attachment = depth ? &segment->depth : &segment->color;
	if (!segment->pass || attachment->image != multisampled || attachment->resolve_view || segment->layer ||
		segment->views != 1 || segment->area.offset.x || segment->area.offset.y ||
		segment->area.extent.width != image->description.width ||
		segment->area.extent.height != image->description.height ||
		multisampled->description.width != image->description.width ||
		multisampled->description.height != image->description.height || multisampled->format != image->format ||
		image->description.samples > 1 || !(image->description.usage & XGPU_VULKAN_USAGE_TARGET) ||
		(image->use_serial == vk.serial && image->use_mark >= vk.segment_count) ||
		(image->pass_serial == vk.serial && image->pass_segment == vk.segment_count))
		return 0;
	view = attachment_view(image, 0, 1);
	if (!view)
		return 0;
	attachment->resolve_view = view;
	pass_uses_image(vk.segment_count - 1, image);
	multisampled->used = image->used = vk.serial;
	image_use(image);
	/* (a pass put aside resolving: what it writes checked; the chain's
	last piece resolving is its last, aside_continues) */
	aside_image_written(image);
	vk.statistics.resolves_in_pass++;
	return 1;
}

/* (in_light: a colour's samples made the mean of each pixel's light first,
#1227; 0 keeps them as drawn) */
static void image_resolve(struct xgpu_vulkan_image *multisampled, struct xgpu_vulkan_image *image, int in_light)
{
	VkCommandBuffer commands;
	int light;

	/* (samples not drawn since they were last resolved into this image,
	which nothing has written since: the same pixels again, not resolved,
	as the samples may since have been discarded at a frame's end; the
	stream resolves a target bound but not drawn into. Not after a resolve
	that kept the samples, where one in light is asked for: its pixels are
	the codes' mean, where the device has the resolve in light) */
	if (vk.deferred && multisampled->resolved_into == image->number &&
		multisampled->resolved_writes == multisampled->writes && multisampled->resolved_into_writes == image->writes &&
		(multisampled->resolved_in_light || !in_light || (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)))
	{
		vk.statistics.resolves_skipped++;
		return;
	}
	/* (a colour's samples first each made the mean of the pixel's light,
	in the pass, so that the resolves below, which average codes, average
	equal samples, #1227) */
	light = in_light && !(image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && resolve_in_light(multisampled);
	if (light)
		vk.statistics.resolves_in_light++;
	if (vk.deferred)
	{
		image->writes++;
		multisampled->resolved_into = image->number;
		multisampled->resolved_writes = multisampled->writes;
		multisampled->resolved_into_writes = image->writes;
		multisampled->resolved_in_light = (uint8_t)(in_light != 0);
	}
	if (resolve_in_pass(multisampled, image))
		return;
	commands = main_commands();
	multisampled->used = image->used = vk.serial;
	image_use(multisampled);
	image_use(image);
	if (multisampled->transient && !(image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))
	{
		/* (a transient image's samples, which only a pass may read:
		resolved by a pass that loads them and stores nothing) */
		VkRenderingAttachmentInfo color;
		VkRenderingInfo rendering;
		VkImageView source = attachment_view(multisampled, 0, 1), destination = attachment_view(image, 0, 1);

		if (!source || !destination)
			return;
		memset(&color, 0, sizeof(color));
		color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		color.imageView = source;
		color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
		color.resolveImageView = destination;
		color.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
		color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		color.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
		memset(&rendering, 0, sizeof(rendering));
		rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		rendering.renderArea.extent.width = image->description.width;
		rendering.renderArea.extent.height = image->description.height;
		rendering.layerCount = 1;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments = &color;
		pass_after_transfers(commands, image, multisampled);
		vkCmdBeginRendering(commands, &rendering);
		vkCmdEndRendering(commands);
		pass_barrier(commands);
		return;
	}
	if (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
	{
		/* (depth: the first sample, drawn by a pass that resolves it) */
		VkRenderingAttachmentInfo depth;
		VkRenderingInfo rendering;
		VkImageView source = VK_NULL_HANDLE, destination = VK_NULL_HANDLE;

		source = view_make(multisampled, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0);
		destination = view_make(image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0);
		if (source && destination)
		{
			memset(&depth, 0, sizeof(depth));
			depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
			depth.imageView = source;
			depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
			depth.resolveImageView = destination;
			depth.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
			depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
			depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			memset(&rendering, 0, sizeof(rendering));
			rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
			rendering.renderArea.extent.width = image->description.width;
			rendering.renderArea.extent.height = image->description.height;
			rendering.layerCount = 1;
			rendering.pDepthAttachment = &depth;
			rendering.pStencilAttachment = &depth;
			pass_after_transfers(commands, image, multisampled);
			vkCmdBeginRendering(commands, &rendering);
			vkCmdEndRendering(commands);
			written_barrier(commands, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
				VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, 0);
		}
		{
			struct garbage item;

			memset(&item, 0, sizeof(item));
			item.kind = _garbage_view;
			item.serial = vk.serial;
			if (source)
			{
				item.view = source;
				garbage_add(&item);
			}
			if (destination)
			{
				item.view = destination;
				garbage_add(&item);
			}
		}
		return;
	}
	{
		VkImageResolve resolve;

		memset(&resolve, 0, sizeof(resolve));
		resolve.srcSubresource.aspectMask = resolve.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		resolve.srcSubresource.layerCount = resolve.dstSubresource.layerCount = 1;
		resolve.extent.width = image->description.width;
		resolve.extent.height = image->description.height;
		resolve.extent.depth = 1;
		vkCmdResolveImage(commands, multisampled->image, VK_IMAGE_LAYOUT_GENERAL, image->image, VK_IMAGE_LAYOUT_GENERAL, 1,
			&resolve);
		image_transfer_done(commands, image, multisampled);
	}
}

void xgpu_vulkan_image_resolve(struct xgpu_vulkan_image *multisampled, struct xgpu_vulkan_image *image)
{
	image_resolve(multisampled, image, 1);
}

void xgpu_vulkan_image_resolve_kept(struct xgpu_vulkan_image *multisampled, struct xgpu_vulkan_image *image)
{
	image_resolve(multisampled, image, 0);
}

/* a half float's value (IEEE 754's binary16) */
static float half_value(uint16_t half)
{
	int exponent = (half >> 10) & 31;
	float magnitude = exponent == 0 ? ldexpf((float)(half & 1023), -24) : exponent == 31 ? INFINITY :
		ldexpf((float)((half & 1023) | 1024), exponent - 25);

	return half & 0x8000 ? -magnitude : magnitude;
}

/* every half float's value, made once: a 4K HDR frame read back (the
screenshot key's, Save Report's) is 33 million of them, whose ldexpf each
took the render thread about 150 ms */
static const float *half_values(void)
{
	static float *values;
	uint32_t half;

	if (!values && (values = malloc(65536 * sizeof(*values))) != NULL)
	{
		for (half = 0; half < 65536; half++)
			values[half] = half_value((uint16_t)half);
	}
	return values;
}

/* a channel of the frame's values as 8 bits, as an SDR display shows it
(clamped to [0, 1]) */
static unsigned char half_byte(const float *values, uint16_t half)
{
	float value = values ? values[half] : half_value(half);

	return (unsigned char)(value <= 0.0f ? 0 : value >= 1.0f ? 255 : (int)(value * 255.0f + 0.5f));
}

/* a layer's first level copied into the readback buffer (its pixels as
they are, rows from the first, size bytes), after the work recorded so far:
waits for the GPU; 1 on success */
static int readback(struct xgpu_vulkan_image *image, uint32_t layer, VkDeviceSize size)
{
	uint32_t width = image->description.width, height = image->description.height;
	VkCommandBuffer commands;
	VkBufferImageCopy copy;

	if (image->description.samples > 1 || (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))
		return 0;
	if (size > vk.readback_size)
	{
		if (vk.readback)
		{
			vkDestroyBuffer(vk.device, vk.readback, NULL);
			memory_release(&vk.readback_memory);
			vk.readback = VK_NULL_HANDLE;
		}
		if (!buffer_make(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BUFFER_READBACK, &vk.readback, &vk.readback_memory,
			(void **)&vk.readback_mapped, NULL))
		{
			vk.readback_size = 0;
			return 0;
		}
		vk.readback_size = size;
	}
	commands = main_commands();
	image_use(image);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.baseArrayLayer = layer;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, vk.readback, 1, &copy);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		VK_ACCESS_HOST_READ_BIT);
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	return 1;
}

/* a 2D colour image's first level's bytes' digest (64-bit FNV-1a), after
the work recorded so far (waits for the GPU): the replay's checks that two
plays leave the same state (rt_state); 0 where it cannot be read */
uint64_t xgpu_vulkan_image_digest(struct xgpu_vulkan_image *image)
{
	uint64_t digest = 0xcbf29ce484222325ull;
	size_t size, index;
	uint32_t texel;

	if (!image)
		return 0;
	switch (image->description.format)
	{
	case XGPU_VULKAN_FORMAT_RGBA32F:
	case XGPU_VULKAN_FORMAT_RGBA32_UINT:
		texel = 16;
		break;
	case XGPU_VULKAN_FORMAT_RGBA16F:
	case XGPU_VULKAN_FORMAT_RG32_UINT:
	case XGPU_VULKAN_FORMAT_RGBA16:
		texel = 8;
		break;
	case XGPU_VULKAN_FORMAT_RGBA8:
	case XGPU_VULKAN_FORMAT_RGB10A2:
	case XGPU_VULKAN_FORMAT_R11G11B10F:
	case XGPU_VULKAN_FORMAT_R32F:
		texel = 4;
		break;
	case XGPU_VULKAN_FORMAT_R16F:
		texel = 2;
		break;
	case XGPU_VULKAN_FORMAT_R8_UINT:
		texel = 1;
		break;
	default:
		return 0;
	}
	size = (size_t)image->description.width * image->description.height * texel;
	if (image->description.type != XGPU_VULKAN_IMAGE_2D || !readback(image, 0, (VkDeviceSize)size))
		return 0;
	for (index = 0; index < size; index++)
	{
		digest ^= vk.readback_mapped[index];
		digest *= 0x100000001b3ull;
	}
	return digest ? digest : 1;
}

int xgpu_vulkan_read_halves(struct xgpu_vulkan_image *image, uint32_t layer, uint16_t **halves)
{
	size_t size = (size_t)image->description.width * image->description.height * 8;

	*halves = NULL;
	if (image->description.format != XGPU_VULKAN_FORMAT_RGBA16F)
		return -1;
	if (!readback(image, layer, (VkDeviceSize)size) || !(*halves = malloc(size)))
		return 0;
	memcpy(*halves, vk.readback_mapped, size);
	return 1;
}

int xgpu_vulkan_read_words(struct xgpu_vulkan_image *image, uint32_t layer, uint32_t **words)
{
	size_t size = (size_t)image->description.width * image->description.height * 16;

	*words = NULL;
	if (image->description.format != XGPU_VULKAN_FORMAT_RGBA32_UINT)
		return -1;
	if (!readback(image, layer, (VkDeviceSize)size) || !(*words = malloc(size)))
		return 0;
	memcpy(*words, vk.readback_mapped, size);
	return 1;
}

int xgpu_vulkan_read_floats(struct xgpu_vulkan_image *image, uint32_t layer, float **floats)
{
	size_t size = (size_t)image->description.width * image->description.height * 16;

	*floats = NULL;
	if (image->description.format != XGPU_VULKAN_FORMAT_RGBA32F)
		return -1;
	if (!readback(image, layer, (VkDeviceSize)size) || !(*floats = malloc(size)))
		return 0;
	memcpy(*floats, vk.readback_mapped, size);
	return 1;
}

int xgpu_vulkan_read_pixels(struct xgpu_vulkan_image *image, uint32_t layer, void *pixels, uint32_t bytes_per_row,
	int tone_map)
{
	uint32_t width = image->description.width, height = image->description.height, row;
	/* (display.hdr's half floats, and display.output_depth's 16-bit
	channels: 8 bytes a pixel, made BGRA8's) */
	int halves = image->description.format == XGPU_VULKAN_FORMAT_RGBA16F;
	int deep = image->description.format == XGPU_VULKAN_FORMAT_RGBA16;
	const float *values;

	if (!readback(image, layer, (VkDeviceSize)width * height * (halves || deep ? 8 : 4)))
		return 0;
	values = halves ? half_values() : NULL;
	for (row = 0; row < height; row++)
	{
		unsigned char *to = (unsigned char *)pixels + (size_t)row * bytes_per_row;

		if (halves)
		{
			const uint16_t *from = (const uint16_t *)(vk.readback_mapped + (size_t)row * width * 8);
			uint32_t pixel;

			/* (RGBA as BGRA) */
			for (pixel = 0; pixel < width; pixel++)
			{
				if (tone_map)
				{
					float rgba[4];
					int channel;

					for (channel = 0; channel < 4; channel++)
					{
						uint16_t half = from[pixel * 4 + channel];

						rgba[channel] = values ? values[half] : half_value(half);
					}
					xgpu_hdr_sdr_pixel(rgba, to + pixel * 4);
					continue;
				}
				to[pixel * 4] = half_byte(values, from[pixel * 4 + 2]);
				to[pixel * 4 + 1] = half_byte(values, from[pixel * 4 + 1]);
				to[pixel * 4 + 2] = half_byte(values, from[pixel * 4]);
				to[pixel * 4 + 3] = half_byte(values, from[pixel * 4 + 3]);
			}
		}
		else if (deep)
		{
			const uint16_t *from = (const uint16_t *)(vk.readback_mapped + (size_t)row * width * 8);
			uint32_t pixel;

			/* (RGBA as BGRA, each 16 bits rounded to 8) */
			for (pixel = 0; pixel < width; pixel++)
			{
				to[pixel * 4] = (unsigned char)((from[pixel * 4 + 2] * 255u + 32767u) / 65535u);
				to[pixel * 4 + 1] = (unsigned char)((from[pixel * 4 + 1] * 255u + 32767u) / 65535u);
				to[pixel * 4 + 2] = (unsigned char)((from[pixel * 4] * 255u + 32767u) / 65535u);
				to[pixel * 4 + 3] = (unsigned char)((from[pixel * 4 + 3] * 255u + 32767u) / 65535u);
			}
		}
		else
			memcpy(to, vk.readback_mapped + (size_t)row * width * 4, (size_t)width * 4);
	}
	return 1;
}

/* ---------- readbacks without a wait (xgpu_vulkan_readback_begin)

The copy is recorded after the frame's work so far and submitted with it,
not waited for; the thread that writes the picture waits for it on the
timeline, as the timeline's watcher does, and reads the buffer where the
GPU left it. A
buffer let go of is used again once the GPU is past its copy, kept at the
largest size asked for. */

#define LATER_READBACKS 2

struct xgpu_vulkan_readback
{
	VkBuffer buffer;
	struct allocation memory;
	unsigned char *mapped;
	VkDeviceSize size;
	/* the submission that copies into it (the render thread's) */
	uint64_t serial;
	/* handed out and not yet let go of (with the lock) */
	int held;
};

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t released;
	struct xgpu_vulkan_readback buffers[LATER_READBACKS];
	/* (the renderer shutting down: none handed out) */
	int stopping;
} readbacks = { .lock = PTHREAD_MUTEX_INITIALIZER, .released = PTHREAD_COND_INITIALIZER };

struct xgpu_vulkan_readback *xgpu_vulkan_readback_begin(struct xgpu_vulkan_image *image, uint32_t layer, int *format)
{
	struct xgpu_vulkan_readback *readback = NULL;
	VkCommandBuffer commands;
	VkBufferImageCopy copy;
	VkDeviceSize size;
	uint64_t done;
	uint32_t index;

	if (!image || image->description.samples > 1 || (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ||
		(image->description.format != XGPU_VULKAN_FORMAT_RGBA16F && image->description.format != XGPU_VULKAN_FORMAT_RGBA16 &&
		image->description.format != XGPU_VULKAN_FORMAT_BGRA8 && image->description.format != XGPU_VULKAN_FORMAT_RGBA32_UINT))
	{
		return NULL;
	}
	*format = image->description.format;
	size = (VkDeviceSize)image->description.width * image->description.height *
		(image->description.format == XGPU_VULKAN_FORMAT_BGRA8 ? 4 :
		image->description.format == XGPU_VULKAN_FORMAT_RGBA32_UINT ? 16 : 8);
	done = completed_serial();
	pthread_mutex_lock(&readbacks.lock);
	for (index = 0; index < LATER_READBACKS && !readbacks.stopping && !readback; index++)
	{
		if (!readbacks.buffers[index].held && readbacks.buffers[index].serial <= done)
			readback = &readbacks.buffers[index];
	}
	if (readback)
		readback->held = 1;
	pthread_mutex_unlock(&readbacks.lock);
	if (!readback)
		return NULL;
	if (size > readback->size)
	{
		if (readback->buffer)
		{
			vkDestroyBuffer(vk.device, readback->buffer, NULL);
			memory_release(&readback->memory);
			readback->buffer = VK_NULL_HANDLE;
			readback->size = 0;
		}
		if (!buffer_make(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BUFFER_READBACK, &readback->buffer, &readback->memory,
			(void **)&readback->mapped, NULL))
		{
			readback->buffer = VK_NULL_HANDLE;
			xgpu_vulkan_readback_release(readback);
			return NULL;
		}
		readback->size = size;
	}
	commands = main_commands();
	image_use(image);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.baseArrayLayer = layer;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent.width = image->description.width;
	copy.imageExtent.height = image->description.height;
	copy.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, readback->buffer, 1, &copy);
	/* (what draws or copies into the image again in this submission comes
	after the copy, which no wait for the GPU now ends) */
	image_read_done(commands, image);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		VK_ACCESS_HOST_READ_BIT);
	/* (submitted now, not waited for, as read_pixels submits it: the copy
	is on its way whatever the render thread does next, quitting too, so
	that its waiter, which the game's exit waits for, never waits on work
	not submitted) */
	readback->serial = xgpu_vulkan_fence();
	return readback;
}

const void *xgpu_vulkan_readback_wait(struct xgpu_vulkan_readback *readback)
{
	VkSemaphoreWaitInfo info;
	uint64_t serial = readback->serial;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &vk.timeline;
	info.pValues = &serial;
	for (;;)
	{
		/* (waits that end by themselves, not through the calls' watch, which
		counts the render thread's: the timeline's watcher's) */
		VkResult result = (calls_installed ? vkWaitSemaphores_unwatched : vkWaitSemaphores)(vk.device, &info,
			50000000ULL);
		int stopping;

		if (result == VK_SUCCESS)
			return readback->mapped;
		if (result != VK_TIMEOUT)
			return NULL;
		/* (shutting down, the GPU idle: a copy not done by now never is) */
		pthread_mutex_lock(&readbacks.lock);
		stopping = readbacks.stopping;
		pthread_mutex_unlock(&readbacks.lock);
		if (stopping)
			return NULL;
	}
}

const void *xgpu_vulkan_readback_done(struct xgpu_vulkan_readback *readback)
{
	return readback && serial_passed(readback->serial) ? readback->mapped : NULL;
}

void xgpu_vulkan_readback_release(struct xgpu_vulkan_readback *readback)
{
	if (!readback)
		return;
	pthread_mutex_lock(&readbacks.lock);
	readback->held = 0;
	pthread_cond_broadcast(&readbacks.released);
	pthread_mutex_unlock(&readbacks.lock);
}

/* (the device idle) every buffer handed out let go of, and freed */
static void readbacks_stop(void)
{
	uint32_t index;

	pthread_mutex_lock(&readbacks.lock);
	readbacks.stopping = 1;
	for (index = 0; index < LATER_READBACKS; index++)
	{
		while (readbacks.buffers[index].held)
			pthread_cond_wait(&readbacks.released, &readbacks.lock);
	}
	pthread_mutex_unlock(&readbacks.lock);
	for (index = 0; index < LATER_READBACKS; index++)
	{
		struct xgpu_vulkan_readback *readback = &readbacks.buffers[index];

		if (readback->buffer)
		{
			vkDestroyBuffer(vk.device, readback->buffer, NULL);
			memory_release(&readback->memory);
		}
		memset(readback, 0, sizeof(*readback));
	}
}

/* ---------- buffers */

#define BUFFER_USAGE (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | \
	VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | \
	VK_BUFFER_USAGE_TRANSFER_SRC_BIT)

static struct xgpu_vulkan_buffer *buffer_create(uint32_t size, int host)
{
	struct xgpu_vulkan_buffer *buffer = calloc(1, sizeof(*buffer));
	VkMemoryPropertyFlags flags = 0;

	if (!buffer)
		return NULL;
	if (!buffer_make(size, BUFFER_USAGE, host, &buffer->buffer, &buffer->memory, &buffer->mapped, &flags))
	{
		free(buffer);
		return NULL;
	}
	buffer->host = (uint8_t)host;
	buffer->host_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	buffer->host_cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
	buffer->usage = BUFFER_USAGE;
	buffer->size = size;
	memset(buffer->mapped, 0, size);
	return buffer;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create(uint32_t size)
{
	return buffer_create(size, BUFFER_HOST);
}

/* (lt2's, xgpu_vulkan_lt2.c) a buffer in the device's memory alone, which
kernels write and indirect dispatches read; not mapped except best-effort on
UMA, its words as the GPU left them (lt2 clears it before its first read) */
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_device(uint32_t size)
{
	struct xgpu_vulkan_buffer *buffer;
	VkMemoryPropertyFlags flags = 0;

	/* LT2 binds the entire allocation as one storage-buffer descriptor. */
	if (size > vk.properties.limits.maxStorageBufferRange)
		return NULL;
	buffer = calloc(1, sizeof(*buffer));
	if (!buffer)
		return NULL;
	if (!buffer_make(size, BUFFER_USAGE | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, BUFFER_DEVICE, &buffer->buffer,
		&buffer->memory, &buffer->mapped, &flags))
	{
		free(buffer);
		return NULL;
	}
	buffer->host = BUFFER_DEVICE;
	buffer->host_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	buffer->host_cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
	buffer->usage = BUFFER_USAGE | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
	buffer->size = size;
	return buffer;
}

void xgpu_vulkan_buffer_destroy(struct xgpu_vulkan_buffer *buffer)
{
	struct garbage item;

	if (!buffer)
		return;
	if (vk.pt_cubes == buffer)
	{
		vk.pt_cubes = NULL;
		xgpu_vulkan_world_ao_touch();
	}
	xgpu_vulkan_lt2_cache_forget();
	/* (freed once the GPU has passed the submission being recorded: every
	one that named it is that one or before; a renamed buffer's earlier
	ones are its spares', let go of as spares are) */
	memset(&item, 0, sizeof(item));
	item.kind = _garbage_buffer;
	item.serial = vk.serial;
	item.buffer = buffer->buffer;
	item.memory = buffer->memory;
	garbage_add(&item);
	free(buffer);
}

/* (the mirror's segments, in bar memory where there is some: what the CPU
reads back of them, xgpu_vulkan_buffer_contents, it reads slowly there) */
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_mirror(uint32_t size)
{
	return buffer_create(size, BUFFER_MIRROR);
}

/* (small dynamic buffers in ReBAR where available, falling back cleanly to
BUFFER_HOST on non-ReBAR GPUs) */
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_bar_dynamic(uint32_t size)
{
	return buffer_create(size, vk.bar_type >= 0 && (vk.bar_uploads & BAR_MIRROR) ? BUFFER_MIRROR : BUFFER_HOST);
}

VkBuffer xgpu_vulkan_buffer_handle(struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer)
		return VK_NULL_HANDLE;
	/* (read by the work being recorded: writes into it are ordered after) */
	buffer->used = vk.serial;
	return buffer->buffer;
}

const void *xgpu_vulkan_buffer_contents(const struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer)
		return NULL;
	/* (a renamed buffer's bytes are the GPU's copy, made as the submission
	that renamed it begins: waited for) */
	if (!serial_passed(buffer->renamed))
		xgpu_vulkan_wait(vk.recording && buffer->renamed == vk.serial ? xgpu_vulkan_fence() : buffer->renamed);
	return buffer->mapped;
}

/* With aside passes: a buffer the submission being recorded reads, written
again, is renamed rather than written in the main command buffer's order
(which ends the pass, and the chain: "aside passes", above), as the Metal
backend renames its mirror's segments: a spare buffer of its size, which no
submission still reads (or a new one), takes its place, its bytes copied
from the old one by the early commands, before this submission's work and
after the earlier early writes into the old one; the write that follows
goes in the early commands too, after the copy. What was recorded
before keeps reading the old buffer, which is a spare from this
submission on. 1 if it was renamed. */
#define BUFFER_SPARES 32

struct buffer_spare
{
	VkBuffer buffer;
	struct allocation memory;
	void *mapped;
	uint32_t size;
	uint8_t host;
	uint8_t host_coherent, host_cached;
	VkBufferUsageFlags usage;
	/* the last submission that may read it */
	uint64_t serial;
};

static int buffer_rename(struct xgpu_vulkan_buffer *buffer)
{
	struct buffer_spare old, fresh;
	uint64_t done = completed_serial();
	uint32_t index;
	VkBufferCopy copy;
	VkCommandBuffer commands;

	memset(&fresh, 0, sizeof(fresh));
	for (index = 0; index < vk.spare_count; index++)
	{
		if (vk.spares[index].size == buffer->size && vk.spares[index].host == buffer->host &&
			vk.spares[index].usage == buffer->usage && vk.spares[index].serial <= done)
		{
			fresh = vk.spares[index];
			vk.spares[index] = vk.spares[--vk.spare_count];
			break;
		}
	}
	if (!fresh.buffer)
	{
		VkMemoryPropertyFlags flags = 0;

		if (!buffer_make(buffer->size, buffer->usage, buffer->host, &fresh.buffer, &fresh.memory,
			&fresh.mapped, &flags))
			return 0;
		fresh.host_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
		fresh.host_cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
	}
	if (vk.spare_count == vk.spare_capacity)
	{
		uint32_t capacity = vk.spare_capacity ? vk.spare_capacity * 2 : 8;
		struct buffer_spare *grown = realloc(vk.spares, capacity * sizeof(*grown));

		if (!grown)
		{
			struct garbage item;

			memset(&item, 0, sizeof(item));
			item.kind = _garbage_buffer;
			item.serial = vk.serial;
			item.buffer = fresh.buffer;
			item.memory = fresh.memory;
			garbage_add(&item);
			return 0;
		}
		vk.spares = grown;
		vk.spare_capacity = capacity;
	}
	old.buffer = buffer->buffer;
	old.memory = buffer->memory;
	old.mapped = buffer->mapped;
	old.size = buffer->size;
	old.host = buffer->host;
	old.host_coherent = buffer->host_coherent;
	old.host_cached = buffer->host_cached;
	old.usage = buffer->usage;
	old.serial = vk.serial;
	commands = early_commands();
	memset(&copy, 0, sizeof(copy));
	copy.size = buffer->size;
	vkCmdCopyBuffer(commands, old.buffer, fresh.buffer, 1, &copy);
	transfer_done(commands, 1);
	buffer->buffer = fresh.buffer;
	buffer->memory = fresh.memory;
	buffer->mapped = fresh.mapped;
	buffer->host_coherent = fresh.host_coherent;
	buffer->host_cached = fresh.host_cached;
	buffer->used = 0;
	buffer->written = 0;
	buffer->renamed = vk.serial;
	/* (the spares beyond BUFFER_SPARES let go of, the oldest first, once
	the GPU has passed them) */
	if (vk.spare_count >= BUFFER_SPARES)
	{
		struct garbage item;

		memset(&item, 0, sizeof(item));
		item.kind = _garbage_buffer;
		item.serial = vk.spares[0].serial;
		item.buffer = vk.spares[0].buffer;
		item.memory = vk.spares[0].memory;
		garbage_add(&item);
		memmove(vk.spares, vk.spares + 1, (vk.spare_count - 1) * sizeof(*vk.spares));
		vk.spare_count--;
	}
	vk.spares[vk.spare_count++] = old;
	vk.statistics.buffers_renamed++;
	return 1;
}

/* (a buffer in the device's memory alone, lt2's) the write in the stream's
order, never a rename: its bytes are the GPU's, which a rename would copy
whole (lane C's texels are 192 MB), and what lt2 recorded before it reads
the buffer as it was, what comes after as written. In pieces the upload
ring holds, each after a barrier that has the work before it (a kernel's
reads and writes, an indirect dispatch's, a fill) done, and before one that
has the work after it wait for its copy (lt2's own barriers between its
dispatches name transfer writes too). Not mapped: nothing to write on the
CPU's side, "unused" or not */
#define BUFFER_WRITE_PIECE (16u * 1024 * 1024)
#define BUFFER_WRITE_BATCH_COPIES 256u

/* whether the CPU may write directly into buffer->mapped without a staging
copy: the buffer must be mapped, host-coherent, and completely idle with no
in-flight reads, renames, staging writes, or async compute work */
static int buffer_cpu_direct_safe(const struct xgpu_vulkan_buffer *buffer)
{
	if (vk.no_direct_buffer_write || !buffer->mapped || !buffer->host_coherent)
		return 0;
	if (buffer->host == BUFFER_DEVICE && buffer->host_cached && buffer->used)
		return 0;
	if (!serial_passed(buffer->used) || !serial_passed(buffer->renamed) || !serial_passed(buffer->written))
		return 0;
	if (vk.async_queue && vk.async_serial > vk.async_completed)
	{
		uint64_t value = vk.async_completed;

		if (vk.async_timeline && vkGetSemaphoreCounterValue &&
			vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS &&
			value > vk.async_completed)
			vk.async_completed = value;
		if (vk.async_serial > vk.async_completed)
			return 0;
	}
	return 1;
}

int xgpu_vulkan_buffer_write_ordered_batch(struct xgpu_vulkan_buffer *buffer,
	const struct xgpu_vulkan_buffer_region *regions, uint32_t count)
{
	uint32_t i, region_done = 0;

	if (!buffer)
		return 0;
	if (!count)
		return 1;
	if (!regions)
		return 0;
	for (i = 0; i < count; i++)
	{
		if (!regions[i].size)
			continue;
		if (!regions[i].bytes || (uint64_t)regions[i].offset + regions[i].size > buffer->size)
			return 0;
	}
	if (buffer_cpu_direct_safe(buffer))
	{
		for (i = 0; i < count; i++)
		{
			if (!regions[i].size)
				continue;
			memcpy((unsigned char *)buffer->mapped + regions[i].offset, regions[i].bytes, regions[i].size);
		}
		return 1;
	}
	i = 0;
	while (i < count)
	{
		VkBufferCopy copies[BUFFER_WRITE_BATCH_COPIES];
		const unsigned char *srcs[BUFFER_WRITE_BATCH_COPIES];
		struct xgpu_vulkan_range range;
		VkCommandBuffer commands;
		void *staging;
		uint32_t copy_count = 0, chunk_bytes = 0, j = i, done = region_done, k;

		while (j < count && copy_count < BUFFER_WRITE_BATCH_COPIES && chunk_bytes < BUFFER_WRITE_PIECE)
		{
			uint32_t remain, room, take;

			if (!regions[j].size)
			{
				j++;
				done = 0;
				continue;
			}
			remain = regions[j].size - done;
			room = BUFFER_WRITE_PIECE - chunk_bytes;
			take = remain < room ? remain : room;
			copies[copy_count].srcOffset = chunk_bytes;
			copies[copy_count].dstOffset = regions[j].offset + done;
			copies[copy_count].size = take;
			srcs[copy_count] = (const unsigned char *)regions[j].bytes + done;
			chunk_bytes += take;
			copy_count++;
			done += take;
			if (done == regions[j].size)
			{
				j++;
				done = 0;
			}
		}
		if (!copy_count)
			break;
		staging = xgpu_vulkan_upload(chunk_bytes, 16, &range);
		/* (the commands after the upload's room: making room may submit) */
		if (!staging)
			return 0;
		for (k = 0; k < copy_count; k++)
		{
			memcpy((unsigned char *)staging + copies[k].srcOffset, srcs[k], (size_t)copies[k].size);
			copies[k].srcOffset += range.offset;
		}
		commands = main_commands();
		barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		vkCmdCopyBuffer(commands, range.buffer, buffer->buffer, copy_count, copies);
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
		buffer->used = vk.serial;
		buffer->ordered = vk.serial;
		buffer->written = vk.serial;
		i = j;
		region_done = done;
	}
	return 1;
}

static void buffer_write_ordered(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data, uint32_t size)
{
	struct xgpu_vulkan_buffer_region region;

	region.offset = offset;
	region.bytes = data;
	region.size = size;
	(void)xgpu_vulkan_buffer_write_ordered_batch(buffer, &region, 1);
}

void xgpu_vulkan_buffer_write(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data, uint32_t size,
	int unused)
{
	struct xgpu_vulkan_range range;
	VkBufferCopy copy;
	VkCommandBuffer commands;
	void *staging;

	if (!buffer || !size || (uint64_t)offset + size > buffer->size)
		return;
	if (buffer_cpu_direct_safe(buffer))
	{
		memcpy((unsigned char *)buffer->mapped + offset, data, size);
		return;
	}
	if (buffer->host == BUFFER_DEVICE)
	{
		if (size <= (256u << 10) && vk.bar_type >= 0 && vk.bar_uploads && !vk.pass_active && vk.ring_mapped)
		{
			staging = xgpu_vulkan_upload(size, 16, &range);
			if (staging)
			{
				memcpy(staging, data, size);
				commands = main_commands();
				barrier(commands,
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
					VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
					VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
					VK_PIPELINE_STAGE_TRANSFER_BIT,
					VK_ACCESS_TRANSFER_WRITE_BIT);
				memset(&copy, 0, sizeof(copy));
				copy.srcOffset = range.offset;
				copy.dstOffset = offset;
				copy.size = size;
				vkCmdCopyBuffer(commands, range.buffer, buffer->buffer, 1, &copy);
				barrier(commands,
					VK_PIPELINE_STAGE_TRANSFER_BIT,
					VK_ACCESS_TRANSFER_WRITE_BIT,
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
					VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
					VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
				buffer->used = vk.serial;
				buffer->ordered = vk.serial;
				buffer->written = vk.serial;
				return;
			}
		}
		buffer_write_ordered(buffer, offset, data, size);
		return;
	}
	/* (bytes no work reads, written as they are, but into a renamed buffer
	whose copy is still to be made, after which they go: also after it) */
	if (unused)
	{
		memcpy((unsigned char *)buffer->mapped + offset, data, size);
		if (serial_passed(buffer->renamed))
			return;
	}
	staging = xgpu_vulkan_upload(size, 16, &range);
	if (!staging)
		return;
	memcpy(staging, data, size);
	if (unused)
		commands = early_commands();
	else if (vk.aside && vk.recording && buffer->used == vk.serial && buffer->ordered != vk.serial &&
		!buffer->named_by_set && buffer_rename(buffer))
		commands = early_commands();
	else
	{
		commands = upload_commands(buffer->used, 0);
		if (commands != vk.slot->early)
			buffer->ordered = vk.serial;
	}
	memset(&copy, 0, sizeof(copy));
	copy.srcOffset = range.offset;
	copy.dstOffset = offset;
	copy.size = size;
	vkCmdCopyBuffer(commands, range.buffer, buffer->buffer, 1, &copy);
	buffer->written = vk.serial;
	transfer_done(commands, 1);
}

/* ---------- samplers */

/* NVIDIA's drivers blend between mip levels with anisotropic filtering as
OpenGL and Vulkan alike (a narrowed blend, "brilinear"), but OpenGL's blend
is centred between the levels and Vulkan's begins at the lower: OpenGL's
LOD is Vulkan's less a constant that depends on the most anisotropy, which
this bias takes off, so that this backend's textures are OpenCE's OpenGL
backend's pixel for pixel. Measured with random textured triangles drawn by
both on an RTX 4090: exact for 2x to 16x, both mip filters, every
anisotropy of the footprint; none without mip levels (OpenGL's GL_LINEAR
minification), and none on other drivers (not measured there). */
static float anisotropic_bias(float anisotropy)
{
	if (!vk.nvidia)
		return 0.0f;
	if (anisotropy >= 8.0f)
		return -64.0f / 256.0f;
	if (anisotropy >= 4.0f)
		return -54.0f / 256.0f;
	return -42.0f / 256.0f;
}

/* ---------- the caches' keys */

/* a hash of bytes for the caches' buckets, eight at a time (a byte at a
time was a frame's noticeable part on a phone's or a headset's CPU, for
each draw's pipeline and texture set); only where the entries are looked
for depends on it */
static uint64_t bytes_hash64(const void *data, size_t size)
{
	const unsigned char *bytes = (const unsigned char *)data;
	uint64_t hash = 0x9e3779b97f4a7c15ull ^ size, word;
	size_t index;

	for (index = 0; index + 8 <= size; index += 8)
	{
		memcpy(&word, bytes + index, 8);
		hash = (hash ^ word) * 0xff51afd7ed558ccdull;
		hash ^= hash >> 31;
	}
	for (; index < size; index++)
		hash = (hash ^ bytes[index]) * 0x100000001b3ull;
	hash ^= hash >> 33;
	hash *= 0xc4ceb9fe1a85ec53ull;
	hash ^= hash >> 29;
	return hash;
}

static VkSamplerAddressMode address_mode(uint8_t mode)
{
	switch (mode)
	{
	case XGPU_VULKAN_ADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
	case XGPU_VULKAN_ADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	case XGPU_VULKAN_ADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
	default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}
}

VkSampler xgpu_vulkan_sampler(const struct xgpu_vulkan_sampler_description *description)
{
	VkSamplerCreateInfo info;
	VkSamplerCustomBorderColorCreateInfoEXT custom;
	uint32_t hash = (uint32_t)bytes_hash64(description, sizeof(*description)), index, probe;
	VkSampler sampler = VK_NULL_HANDLE;

	for (probe = 0; probe < SAMPLER_CACHE; probe++)
	{
		index = (hash + probe) % SAMPLER_CACHE;
		if (!vk.samplers[index].sampler)
			break;
		if (!memcmp(&vk.samplers[index].description, description, sizeof(*description)))
			return vk.samplers[index].sampler;
	}
	if (probe == SAMPLER_CACHE || vk.sampler_count >= SAMPLER_CACHE * 3 / 4)
	{
		/* (never seen: the game uses a few dozen) */
		return vk.stand_in_sampler;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	/* (a cube map's faces filtered each alone, as OpenGL's are without
	GL_TEXTURE_CUBE_MAP_SEAMLESS, which OpenCE's OpenGL backend left off) */
	if (vk.non_seamless)
		info.flags = VK_SAMPLER_CREATE_NON_SEAMLESS_CUBE_MAP_BIT_EXT;
	info.magFilter = description->magnify == XGPU_VULKAN_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	info.minFilter = description->minify == XGPU_VULKAN_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	info.mipmapMode = description->mip == XGPU_VULKAN_MIP_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR :
		VK_SAMPLER_MIPMAP_MODE_NEAREST;
	info.addressModeU = address_mode(description->address[0]);
	info.addressModeV = address_mode(description->address[1]);
	info.addressModeW = address_mode(description->address[2]);
	info.mipLodBias = description->lod_bias;
	if (description->anisotropy > 1 && vk.capabilities.anisotropy > 1)
	{
		info.anisotropyEnable = VK_TRUE;
		info.maxAnisotropy = (float)(description->anisotropy < vk.capabilities.anisotropy ? description->anisotropy :
			vk.capabilities.anisotropy);
		if (description->mip != XGPU_VULKAN_MIP_NONE)
			info.mipLodBias += anisotropic_bias(info.maxAnisotropy);
	}
	/* (no mip filter: the first level alone, as OpenGL's minification
	without mipmaps samples its base level whatever its least LOD) */
	if (description->mip == XGPU_VULKAN_MIP_NONE)
	{
		info.minLod = 0.0f;
		info.maxLod = 0.25f;
	}
	else
	{
		info.minLod = description->min_lod;
		info.maxLod = VK_LOD_CLAMP_NONE;
	}
	info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
	if (description->border_color == 0xff000000u)
		info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
	else if (description->border_color == 0xffffffffu)
		info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
	else if (description->border_color && vk.capabilities.custom_border_colors &&
		(description->address[0] == XGPU_VULKAN_ADDRESS_BORDER || description->address[1] == XGPU_VULKAN_ADDRESS_BORDER ||
		description->address[2] == XGPU_VULKAN_ADDRESS_BORDER))
	{
		memset(&custom, 0, sizeof(custom));
		custom.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
		custom.customBorderColor.float32[0] = (float)((description->border_color >> 16) & 0xff) / 255.0f;
		custom.customBorderColor.float32[1] = (float)((description->border_color >> 8) & 0xff) / 255.0f;
		custom.customBorderColor.float32[2] = (float)(description->border_color & 0xff) / 255.0f;
		custom.customBorderColor.float32[3] = (float)(description->border_color >> 24) / 255.0f;
		custom.format = VK_FORMAT_UNDEFINED;
		info.pNext = &custom;
		info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
	}
	if (!check(vkCreateSampler(vk.device, &info, NULL, &sampler), "vkCreateSampler"))
		return vk.stand_in_sampler;
	vk.samplers[index].description = *description;
	vk.samplers[index].sampler = sampler;
	vk.sampler_count++;
	vk.statistics.samplers_made++;
	return sampler;
}

/* ---------- shaders */

VkShaderModule xgpu_vulkan_shader(const uint32_t *words, size_t count)
{
	uint64_t hash = bytes_hash64(words, count * 4);
	struct shader_entry *entry, **bucket;
	VkShaderModuleCreateInfo info;

	bucket = &vk.shaders[hash % SHADER_BUCKETS];
	for (entry = *bucket; entry; entry = entry->next)
	{
		if (entry->hash == hash && entry->count == count && !memcmp(entry->words, words, count * 4))
			return entry->module;
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
		return VK_NULL_HANDLE;
	entry->words = malloc(count * 4);
	if (!entry->words)
	{
		free(entry);
		return VK_NULL_HANDLE;
	}
	memcpy(entry->words, words, count * 4);
	entry->count = count;
	entry->hash = hash;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = count * 4;
	info.pCode = words;
	check(vkCreateShaderModule(vk.device, &info, NULL, &entry->module), "vkCreateShaderModule");
	entry->next = *bucket;
	*bucket = entry;
	return entry->module;
}

VkShaderModule xgpu_vulkan_shader_constant(const uint32_t *words, size_t count)
{
	VkShaderModule module;
	uint32_t index;

	for (index = 0; index < vk.constant_shader_count; index++)
	{
		if (vk.constant_shaders[index].words == words && vk.constant_shaders[index].count == count)
			return vk.constant_shaders[index].module;
	}
	module = xgpu_vulkan_shader(words, count);
	/* (more than the table holds are hashed each time, as before) */
	if (module && vk.constant_shader_count < CONSTANT_SHADERS)
	{
		vk.constant_shaders[vk.constant_shader_count].words = words;
		vk.constant_shaders[vk.constant_shader_count].count = count;
		vk.constant_shaders[vk.constant_shader_count].module = module;
		vk.constant_shader_count++;
	}
	return module;
}

/* ---------- pipelines */

static VkCompareOp compare_op(uint8_t function)
{
	static const VkCompareOp operations[8] =
	{
		VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
		VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS,
	};

	return operations[function & 7];
}

static VkBlendFactor blend_factor(uint8_t factor)
{
	static const VkBlendFactor factors[] =
	{
		VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
		VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
		VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
		VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
		VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
	};

	return factor < sizeof(factors) / sizeof(factors[0]) ? factors[factor] : VK_BLEND_FACTOR_ONE;
}

static VkBlendOp blend_op(uint8_t operation)
{
	switch (operation)
	{
	case 1: return VK_BLEND_OP_SUBTRACT;
	case 2: return VK_BLEND_OP_REVERSE_SUBTRACT;
	case 3: return VK_BLEND_OP_MIN;
	case 4: return VK_BLEND_OP_MAX;
	default: return VK_BLEND_OP_ADD;
	}
}

static VkStencilOp stencil_op(uint8_t operation)
{
	static const VkStencilOp operations[8] =
	{
		VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP,
		VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP,
		VK_STENCIL_OP_DECREMENT_AND_WRAP,
	};

	return operations[operation & 7];
}

static uint32_t description_hash(const struct xgpu_vulkan_pipeline_description *description)
{
	return (uint32_t)bytes_hash64(description, sizeof(*description));
}

/* the calling thread (a pipeline compiler) behind the game's and the render
thread: a pipeline asked for in play draws its stand-in, or nothing, until
made, so on a few cores the frame comes first; a load or a draw that waits
for one leaves them the cores. xgpu_astc_cache.c's workers the same */
static void pipeline_compiler_thread_lower(void)
{
#if defined(_WIN32)
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
}

/* Preparation queues owned native descriptions. Shader modules, the device
and pipeline layout live until shutdown; no job borrows guest/map memory.
Only the render owner publishes handles and statistics. A full queue, a
requested handle and PREPARED wait with loading presentation still serviced. */
/* Enough lookahead for a map's usual variants without blocking the producer
behind each short burst. Jobs contain descriptions, never vertex/texture data. */
#define PIPELINE_JOBS 512
/* Compilers, each the driver's on one processor: one left the Steam Frame's
eight cores idle while it made a map's 442 pipelines in 2 s, the game
waiting 0.9 s of them. The game's and the render thread, and the VR
runtime's, keep theirs; the rest compile. They work only while pipelines
are asked for, and the game waits for those at a preparation's end (a
load, or a setting that makes other pipelines in play: four of a Ryzen
5900X's 24 made HDR's 575 in play in 0.4 s, no frame made). The most
bounds the driver's memory of the compiles at once. (A pipeline cache
needs no lock of ours: Vulkan synchronizes one not made externally
synchronized.) */
#define PIPELINE_WORKERS_MOST 16
/* HALO_VK_PIPELINE_STATS=1 (a diagnostic): the driver's own statistics of
each light-transport kernel's pipeline as it is made (registers, spills,
instruction counts: VK_KHR_pipeline_executable_properties), one log line an
executable. How a kernel's code shape changes what the compiler builds
(~/dev/rt2-nsight-findings.md, "the compiler cliff") */
const char *xgpu_vulkan_lt_kernel_name(VkShaderModule module);
static struct
{
	int on;
	PFN_vkGetPipelineExecutablePropertiesKHR properties;
	PFN_vkGetPipelineExecutableStatisticsKHR statistics;
} pipeline_stats;

static void pipeline_stats_log(VkPipeline pipeline, const char *name)
{
	VkPipelineExecutablePropertiesKHR executables[8];
	VkPipelineInfoKHR info;
	uint32_t count = 8, index;

	if (!pipeline_stats.on || !pipeline || !name)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR;
	info.pipeline = pipeline;
	for (index = 0; index < count; index++)
	{
		memset(&executables[index], 0, sizeof(executables[index]));
		executables[index].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
	}
	if (pipeline_stats.properties(vk.device, &info, &count, executables) < 0 || !count)
	{
		host_logf(HOST_LOG_WARN, "pipeline stats: %s: the driver gives none", name);
		return;
	}
	for (index = 0; index < count; index++)
	{
		VkPipelineExecutableStatisticKHR statistics[32];
		VkPipelineExecutableInfoKHR executable;
		uint32_t many = 32, at;
		char line[2048];
		size_t used;

		memset(&executable, 0, sizeof(executable));
		executable.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR;
		executable.pipeline = pipeline;
		executable.executableIndex = index;
		for (at = 0; at < many; at++)
		{
			memset(&statistics[at], 0, sizeof(statistics[at]));
			statistics[at].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
		}
		if (pipeline_stats.statistics(vk.device, &executable, &many, statistics) < 0)
			continue;
		used = (size_t)snprintf(line, sizeof(line), "pipeline stats: %s [%s, subgroup %u]", name,
			executables[index].name, executables[index].subgroupSize);
		for (at = 0; at < many && used < sizeof(line); at++)
		{
			const VkPipelineExecutableStatisticKHR *statistic = &statistics[at];

			if (statistic->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR)
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%u", statistic->name,
					statistic->value.b32);
			else if (statistic->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR)
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%lld", statistic->name,
					(long long)statistic->value.i64);
			else if (statistic->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%llu", statistic->name,
					(unsigned long long)statistic->value.u64);
			else
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%g", statistic->name,
					statistic->value.f64);
		}
		host_logf(HOST_LOG_WARN, "%s", line);
	}
}

static VkPipeline pipeline_build(const struct xgpu_vulkan_pipeline_description *description,
	VkResult *result, double *elapsed);
static VkPipeline pipeline_build_cached(const struct xgpu_vulkan_pipeline_description *description,
	VkPipelineCache cache, int probe_shared, VkResult *result, double *elapsed, int *used_cache);
static struct
{
	pthread_t threads[PIPELINE_WORKERS_MOST];
	VkPipelineCache worker_caches[PIPELINE_WORKERS_MOST];
	int worker_dirty[PIPELINE_WORKERS_MOST];
	pthread_mutex_t mutex;
	pthread_cond_t changed;
	int started, stop, active;
	uint64_t submitted, claimed, published;
	/* the jobs the compilers have finished (written under the mutex, read
	without it), and their count at the render owner's last publish from
	xgpu_vulkan_pipeline_ready */
	uint64_t finished, finished_seen;
	struct
	{
		struct xgpu_vulkan_pipeline_description description;
		struct pipeline_entry *entry;
		VkPipeline pipeline;
		VkResult result;
		double elapsed;
		/* (made: the workers finish out of order, published in order) */
		int done;
	} jobs[PIPELINE_JOBS];
	void (*service)(void);
} pipeline_compiler = { .mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };

static VkPipelineCache pipeline_worker_cache_make(void)
{
	VkPipelineCacheCreateInfo info;
	VkPipelineCache cache = VK_NULL_HANDLE;

	if (!vk.device || !vkCreatePipelineCache)
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	info.flags = vk.pipeline_cache_control ? VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT : 0;
	if (vkCreatePipelineCache(vk.device, &info, NULL, &cache) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return cache;
}

VkPipelineCache xgpu_vulkan_worker_cache_make(void)
{
	if (!vk.pipeline_cache_control && __atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE))
		return VK_NULL_HANDLE;
	return pipeline_worker_cache_make();
}

void xgpu_vulkan_worker_cache_destroy(VkPipelineCache cache)
{
	if (cache && vk.device && vkDestroyPipelineCache)
		vkDestroyPipelineCache(vk.device, cache, NULL);
}

/* External synchronization for vk.pipeline_cache: concurrent vkCreate*Pipelines
calls hold a shared read lock (zero contention across worker threads);
vkMergePipelineCaches and vkGetPipelineCacheData hold an exclusive write lock
(satisfies VUID-vkMergePipelineCaches-dstCache-parameter). */
#ifdef _WIN32
static SRWLOCK pipeline_cache_lock = SRWLOCK_INIT;
static void pipeline_cache_rdlock(void) { AcquireSRWLockShared(&pipeline_cache_lock); }
static void pipeline_cache_rdunlock(void) { ReleaseSRWLockShared(&pipeline_cache_lock); }
static void pipeline_cache_wrlock(void) { AcquireSRWLockExclusive(&pipeline_cache_lock); }
static void pipeline_cache_wrunlock(void) { ReleaseSRWLockExclusive(&pipeline_cache_lock); }
#else
static pthread_rwlock_t pipeline_cache_rwlock = PTHREAD_RWLOCK_INITIALIZER;
static void pipeline_cache_rdlock(void) { pthread_rwlock_rdlock(&pipeline_cache_rwlock); }
static void pipeline_cache_rdunlock(void) { pthread_rwlock_unlock(&pipeline_cache_rwlock); }
static void pipeline_cache_wrlock(void) { pthread_rwlock_wrlock(&pipeline_cache_rwlock); }
static void pipeline_cache_wrunlock(void) { pthread_rwlock_unlock(&pipeline_cache_rwlock); }
#endif

void xgpu_vulkan_lt2_prepare_progress(uint32_t *done, uint32_t *total);

void xgpu_vulkan_worker_caches_merge(const VkPipelineCache *caches, uint32_t count)
{
	VkResult result;

	if (!caches || !count || !vk.device || !vk.pipeline_cache || !vkMergePipelineCaches)
		return;
	pipeline_cache_wrlock();
	result = vkMergePipelineCaches(vk.device, vk.pipeline_cache, count, caches);
	pipeline_cache_wrunlock();
	if (result == VK_SUCCESS)
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
}

int xgpu_vulkan_pipeline_cache_probe_ok(void)
{
	return vk.pipeline_cache && vk.pipeline_cache_control &&
		__atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE);
}

/* Merge dirty per-worker pipeline caches into vk.pipeline_cache when every
worker is idle (active == 0 && claimed == submitted). Render thread alone. */
static void pipeline_worker_caches_merge(int reset_caches)
{
	VkPipelineCache sources[PIPELINE_WORKERS_MOST];
	int indices[PIPELINE_WORKERS_MOST];
	uint32_t count = 0;
	int index, merged;

	/* Defer merge while LT2 prepare workers are actively probing vk.pipeline_cache;
	lt2_prepare_batch_finish() triggers a cache save (and merge) once its workers join. */
	if (reset_caches)
	{
		uint32_t lt2_done = 0, lt2_total = 0;

		xgpu_vulkan_lt2_prepare_progress(&lt2_done, &lt2_total);
		if (lt2_total > 0)
			return;
	}
	pthread_mutex_lock(&pipeline_compiler.mutex);
	if (pipeline_compiler.active != 0 || pipeline_compiler.claimed != pipeline_compiler.submitted)
	{
		pthread_mutex_unlock(&pipeline_compiler.mutex);
		return;
	}
	for (index = 0; index < PIPELINE_WORKERS_MOST; index++)
	{
		if (pipeline_compiler.worker_dirty[index] && pipeline_compiler.worker_caches[index])
		{
			sources[count] = pipeline_compiler.worker_caches[index];
			indices[count] = index;
			count++;
			pipeline_compiler.worker_dirty[index] = 0;
		}
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	if (!count || !vk.device || !vk.pipeline_cache || !vkMergePipelineCaches)
		return;
	pipeline_cache_wrlock();
	merged = vkMergePipelineCaches(vk.device, vk.pipeline_cache, count, sources) == VK_SUCCESS;
	pipeline_cache_wrunlock();
	if (merged)
	{
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
		if (reset_caches && vkDestroyPipelineCache && vkCreatePipelineCache)
		{
			uint32_t i;

			for (i = 0; i < count; i++)
			{
				VkPipelineCache fresh;

				vkDestroyPipelineCache(vk.device, sources[i], NULL);
				fresh = pipeline_worker_cache_make();
				pthread_mutex_lock(&pipeline_compiler.mutex);
				pipeline_compiler.worker_caches[indices[i]] = fresh;
				pthread_mutex_unlock(&pipeline_compiler.mutex);
			}
		}
	}
}

static void *pipeline_compile_worker(void *argument)
{
	int worker = (int)(intptr_t)argument;

	pipeline_compiler_thread_lower();
	pthread_mutex_lock(&pipeline_compiler.mutex);
	for (;;)
	{
		uint32_t index;
		VkPipelineCache cache;
		int used_cache = 0;

		while (pipeline_compiler.claimed == pipeline_compiler.submitted && !pipeline_compiler.stop)
			pthread_cond_wait(&pipeline_compiler.changed, &pipeline_compiler.mutex);
		if (pipeline_compiler.stop)
			break;
		index = (uint32_t)(pipeline_compiler.claimed++ % PIPELINE_JOBS);
		cache = pipeline_compiler.worker_caches[worker];
		pipeline_compiler.active++;
		pthread_mutex_unlock(&pipeline_compiler.mutex);
		pipeline_compiler.jobs[index].pipeline = pipeline_build_cached(
			&pipeline_compiler.jobs[index].description, cache, 1,
			&pipeline_compiler.jobs[index].result, &pipeline_compiler.jobs[index].elapsed,
			&used_cache);
		pthread_mutex_lock(&pipeline_compiler.mutex);
		if (used_cache)
			pipeline_compiler.worker_dirty[worker] = 1;
		pipeline_compiler.active--;
		pipeline_compiler.jobs[index].done = 1;
		__atomic_store_n(&pipeline_compiler.finished, pipeline_compiler.finished + 1, __ATOMIC_RELEASE);
		pthread_cond_broadcast(&pipeline_compiler.changed);
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	return NULL;
}

static void host_pass_pipeline_register(VkPipeline pipeline)
{
	uint32_t i;

	if (pipeline == VK_NULL_HANDLE)
		return;
	for (i = 0; i < vk.host_pass_pipeline_count; i++)
		if (vk.host_pass_pipelines[i] == pipeline)
			return;
	if (vk.host_pass_pipeline_count == vk.host_pass_pipeline_capacity)
	{
		uint32_t next_cap = vk.host_pass_pipeline_capacity ? vk.host_pass_pipeline_capacity * 2u : 8u;
		VkPipeline *grown = realloc(vk.host_pass_pipelines, (size_t)next_cap * sizeof(*grown));

		if (!grown)
			return;
		vk.host_pass_pipelines = grown;
		vk.host_pass_pipeline_capacity = next_cap;
	}
	vk.host_pass_pipelines[vk.host_pass_pipeline_count++] = pipeline;
}

static uint8_t pipeline_layout_kind_of(VkPipeline pipeline)
{
	uint32_t i;

	for (i = 0; i < vk.host_pass_pipeline_count; i++)
		if (vk.host_pass_pipelines[i] == pipeline)
			return XGPU_VULKAN_LAYOUT_HOST_PASS;
	return XGPU_VULKAN_LAYOUT_GAME;
}

static void pipeline_publish(struct pipeline_entry *entry, VkPipeline pipeline, VkResult result, double elapsed)
{
	entry->pipeline = check(result, "vkCreateGraphicsPipelines") ? pipeline : VK_NULL_HANDLE;
	if (entry->pipeline != VK_NULL_HANDLE && entry->description.layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS)
		host_pass_pipeline_register(entry->pipeline);
	entry->pending = 0;
	vk.pipelines_made++;
	vk.statistics.pipelines_made++;
	/* Aggregate driver call wall time, not preparation latency: compilation
	overlaps enumeration, so adding it to enumeration time double counts. */
	vk.statistics.pipeline_seconds += elapsed;
	host_load_trace("vulkan.pipeline.published", "hash=%08x driver_seconds=%.6f", entry->hash, elapsed);
}

/* Called with the mutex held, only by the render owner. */
static void pipeline_publish_completed(void)
{
	while (pipeline_compiler.published < pipeline_compiler.submitted &&
		pipeline_compiler.jobs[pipeline_compiler.published % PIPELINE_JOBS].done)
	{
		uint32_t index = (uint32_t)(pipeline_compiler.published++ % PIPELINE_JOBS);

		pipeline_compiler.jobs[index].done = 0;
		pipeline_publish(pipeline_compiler.jobs[index].entry, pipeline_compiler.jobs[index].pipeline,
			pipeline_compiler.jobs[index].result, pipeline_compiler.jobs[index].elapsed);
	}
}

static void pipeline_wait(struct pipeline_entry *entry, int room)
{
	pthread_mutex_lock(&pipeline_compiler.mutex);
	for (;;)
	{
		struct timespec deadline;

		pipeline_publish_completed();
		if (entry ? !entry->pending : room ?
			pipeline_compiler.submitted - pipeline_compiler.published < PIPELINE_JOBS :
			pipeline_compiler.submitted == pipeline_compiler.published)
			break;
		if (clock_gettime(CLOCK_REALTIME, &deadline) != 0)
		{
			pthread_cond_wait(&pipeline_compiler.changed, &pipeline_compiler.mutex);
			continue;
		}
		deadline.tv_nsec += 1000000;
		if (deadline.tv_nsec >= 1000000000)
		{
			deadline.tv_sec++;
			deadline.tv_nsec -= 1000000000;
		}
		pthread_cond_timedwait(&pipeline_compiler.changed, &pipeline_compiler.mutex, &deadline);
		pipeline_publish_completed();
		if (pipeline_compiler.service && (entry ? entry->pending : room ?
			pipeline_compiler.submitted - pipeline_compiler.published >= PIPELINE_JOBS :
			pipeline_compiler.submitted != pipeline_compiler.published))
		{
			pthread_mutex_unlock(&pipeline_compiler.mutex);
			pipeline_compiler.service();
			pthread_mutex_lock(&pipeline_compiler.mutex);
		}
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	if (!entry && !room)
		pipeline_worker_caches_merge(1);
}

/* the preparation's service (the loading screen's frames) called now, where
one is set: for a wait of the preparation's own that is no pipeline
compiler's (lt2's kernels made on threads: xgpu_vulkan_lt2.c) */
void xgpu_vulkan_preparation_serve(void)
{
	if (pipeline_compiler.service)
		pipeline_compiler.service();
}

/* the stream in play: a map prepared, none being prepared
(xgpu_vulkan_pipelines_in_play) */
static int pipelines_in_play;

/* a map's preparation's pipelines (xgpu_vulkan_preparation_service sets
it going and ends it): the compilers' jobs at its start and when it began */
static struct
{
	int active;
	uint64_t submitted, finished;
	struct timespec began;
} preparation_counts;

void xgpu_vulkan_preparation_service(void (*service)(void))
{
	if (!service)
		pipeline_wait(NULL, 0);
	/* (a map's preparation begun: out of play until the stream says it is
	prepared, xgpu_vulkan_pipelines_in_play; the map before's play left it
	set, and a preparation's pipelines are made as before, waited for) */
	else
		pipelines_in_play = 0;
	pipeline_compiler.service = service;
	pthread_mutex_lock(&pipeline_compiler.mutex);
	preparation_counts.active = service != NULL;
	preparation_counts.submitted = pipeline_compiler.submitted;
	preparation_counts.finished = pipeline_compiler.finished;
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	clock_gettime(CLOCK_MONOTONIC, &preparation_counts.began);
}

/* The preparation's pipelines made of those asked for so far, while it has
made them for PREPARATION_PROGRESS_AFTER seconds or more (so slowly, the
caches holding none of them: a first start, or the first after an update
changed them; a preparation the caches serve ends sooner, and shows no
line); 0 otherwise. The loading screen's line (host_render_stream.c's
preparation caption) */
#define PREPARATION_PROGRESS_AFTER 0.5

int xgpu_vulkan_preparation_progress(void *context, uint32_t *done, uint32_t *total)
{
	struct timespec now;
	uint64_t submitted, finished;
	uint32_t lt2_done = 0, lt2_total = 0;

	(void)context;
	*done = *total = 0;
	if (!preparation_counts.active)
		return 0;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if ((double)(now.tv_sec - preparation_counts.began.tv_sec) +
		(double)(now.tv_nsec - preparation_counts.began.tv_nsec) / 1.0e9 < PREPARATION_PROGRESS_AFTER)
	{
		return 0;
	}
	pthread_mutex_lock(&pipeline_compiler.mutex);
	submitted = pipeline_compiler.submitted - preparation_counts.submitted;
	finished = pipeline_compiler.finished - preparation_counts.finished;
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	xgpu_vulkan_lt2_prepare_progress(&lt2_done, &lt2_total);
	submitted += lt2_total;
	finished += lt2_done;
	if (!submitted)
		return 0;
	*done = (uint32_t)(finished < submitted ? finished : submitted);
	*total = (uint32_t)submitted;
	return 1;
}

/* the compilers started (where they are not yet) */
static void pipeline_compilers_start(void)
{
	if (!pipeline_compiler.started)
	{
		long processors = sysconf(_SC_NPROCESSORS_ONLN);
		int workers = processors > 2 ? (int)processors - 2 : 1;

		if (workers > PIPELINE_WORKERS_MOST)
			workers = PIPELINE_WORKERS_MOST;
		pipeline_compiler.stop = 0;
		while (pipeline_compiler.started < workers)
		{
			int slot = pipeline_compiler.started;

			pipeline_compiler.worker_caches[slot] = pipeline_worker_cache_make();
			pipeline_compiler.worker_dirty[slot] = 0;
			if (pthread_create(&pipeline_compiler.threads[slot], NULL, pipeline_compile_worker,
				(void *)(intptr_t)slot) != 0)
			{
				if (pipeline_compiler.worker_caches[slot] && vk.device && vkDestroyPipelineCache)
					vkDestroyPipelineCache(vk.device, pipeline_compiler.worker_caches[slot], NULL);
				pipeline_compiler.worker_caches[slot] = VK_NULL_HANDLE;
				break;
			}
			pipeline_compiler.started++;
		}
		host_logf(HOST_LOG_INFO, "vulkan: %d pipeline compilers", pipeline_compiler.started);
	}
}

static void pipeline_request(struct pipeline_entry *entry)
{
	VkResult result;
	VkPipeline pipeline;
	double elapsed;
	uint32_t index;

	vk.pipeline_count++;
	host_load_trace("vulkan.pipeline.request", "count=%llu hash=%08x",
		(unsigned long long)vk.pipeline_count, entry->hash);
	if (pipeline_compiler.service)
		pipeline_compilers_start();
	if (!pipeline_compiler.service || !pipeline_compiler.started)
	{
		pipeline = pipeline_build(&entry->description, &result, &elapsed);
		pipeline_publish(entry, pipeline, result, elapsed);
		return;
	}
	pipeline_wait(NULL, 1);
	pthread_mutex_lock(&pipeline_compiler.mutex);
	index = (uint32_t)(pipeline_compiler.submitted % PIPELINE_JOBS);
	pipeline_compiler.jobs[index].description = entry->description;
	pipeline_compiler.jobs[index].entry = entry;
	entry->pending = 1;
	pipeline_compiler.submitted++;
	pthread_cond_broadcast(&pipeline_compiler.changed);
	pthread_mutex_unlock(&pipeline_compiler.mutex);
}

/* a pipeline handed to the compilers without waiting, where there is room
(else it waits for the next look); FALSE if there are none */
static int pipeline_request_apart(struct pipeline_entry *entry)
{
	uint32_t index;

	pipeline_compilers_start();
	if (!pipeline_compiler.started)
		return 0;
	pthread_mutex_lock(&pipeline_compiler.mutex);
	pipeline_publish_completed();
	entry->waiting = pipeline_compiler.submitted - pipeline_compiler.published >= PIPELINE_JOBS;
	if (!entry->waiting)
	{
		index = (uint32_t)(pipeline_compiler.submitted % PIPELINE_JOBS);
		pipeline_compiler.jobs[index].description = entry->description;
		pipeline_compiler.jobs[index].entry = entry;
		entry->pending = 1;
		pipeline_compiler.submitted++;
		pthread_cond_broadcast(&pipeline_compiler.changed);
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	return 1;
}

static void pipeline_compiler_stop(void)
{
	int index;

	if (!pipeline_compiler.started)
		return;
	pipeline_wait(NULL, 0);
	pthread_mutex_lock(&pipeline_compiler.mutex);
	pipeline_compiler.stop = 1;
	pthread_cond_broadcast(&pipeline_compiler.changed);
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	while (pipeline_compiler.started)
		pthread_join(pipeline_compiler.threads[--pipeline_compiler.started], NULL);
	pipeline_worker_caches_merge(0);
	for (index = 0; index < PIPELINE_WORKERS_MOST; index++)
	{
		if (pipeline_compiler.worker_caches[index] && vk.device && vkDestroyPipelineCache)
			vkDestroyPipelineCache(vk.device, pipeline_compiler.worker_caches[index], NULL);
		pipeline_compiler.worker_caches[index] = VK_NULL_HANDLE;
		pipeline_compiler.worker_dirty[index] = 0;
	}
}

int xgpu_vulkan_pipeline_stats_on(void)
{
	return pipeline_stats.on;
}

void xgpu_vulkan_pipeline_stats_log(VkPipeline pipeline, const char *name)
{
	pipeline_stats_log(pipeline, name);
}

/* The stream has 16 vertex sources plus constant attributes, but at most
16 attributes use them. Pack active sources into Vulkan's 16 guaranteed
bindings; the logical constant source (16) is not a valid device binding
on GPUs exposing that minimum. Pipelines and draws use the same mapping. */
static uint32_t vertex_binding(uint32_t used, uint32_t source)
{
	uint32_t binding = 0;

	used &= (1u << source) - 1;
	while (used)
	{
		used &= used - 1;
		binding++;
	}
	return binding;
}

static VkPipeline pipeline_build_cached(const struct xgpu_vulkan_pipeline_description *description,
	VkPipelineCache cache, int probe_shared, VkResult *result, double *elapsed, int *used_cache)
{
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[XGPU_VULKAN_BINDINGS];
	VkVertexInputAttributeDescription attributes[16];
	VkPipelineVertexInputStateCreateInfo vertex_input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineDepthStencilStateCreateInfo depth_stencil;
	VkPipelineColorBlendAttachmentState blend_attachments[1 + XGPU_VULKAN_EXTRA_TARGETS];
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkPipelineRenderingCreateInfo rendering;
	VkGraphicsPipelineCreateInfo info;
	VkFormat color_formats[1 + XGPU_VULKAN_EXTRA_TARGETS] = { vulkan_format(description->color_format),
		vulkan_format(description->motion_format) };
	VkFormat depth_format = description->depth_format ? vulkan_format(description->depth_format) : VK_FORMAT_UNDEFINED;
	static const VkDynamicState dynamic_states[] =
	{
		VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
		VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
	};
	uint32_t binding_count = 0, attribute_count = 0, index, used = 0;
	VkPipeline pipeline = VK_NULL_HANDLE;
	double started;

	memset(stages, 0, sizeof(stages));
	stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = description->vertex_shader;
	stages[0].pName = "main";
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = description->pixel_shader;
	stages[1].pName = "main";

	for (index = 0; index < 16; index++)
	{
		const struct xgpu_vulkan_attribute *attribute = &description->attributes[index];

		if (attribute->format == VK_FORMAT_UNDEFINED)
			continue;
		attributes[attribute_count].location = index;
		attributes[attribute_count].binding = attribute->binding;
		attributes[attribute_count].format = (VkFormat)attribute->format;
		attributes[attribute_count].offset = attribute->offset;
		attribute_count++;
		used |= 1u << attribute->binding;
	}
	for (index = 0; index < XGPU_VULKAN_BINDINGS; index++)
	{
		if (!(used & (1u << index)))
			continue;
		bindings[binding_count].binding = vertex_binding(used, index);
		bindings[binding_count].stride = description->strides[index];
		bindings[binding_count].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binding_count++;
	}
	for (index = 0; index < attribute_count; index++)
		attributes[index].binding = vertex_binding(used, attributes[index].binding);
	memset(&vertex_input, 0, sizeof(vertex_input));
	vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertex_input.vertexBindingDescriptionCount = binding_count;
	vertex_input.pVertexBindingDescriptions = bindings;
	vertex_input.vertexAttributeDescriptionCount = attribute_count;
	vertex_input.pVertexAttributeDescriptions = attributes;

	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = description->primitive_class == XGPU_VULKAN_CLASS_POINTS ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST :
		description->primitive_class == XGPU_VULKAN_CLASS_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST :
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;

	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.depthClampEnable = description->depth_clamp && vk.capabilities.depth_clamp;
	raster.polygonMode = description->fill == 1 ? VK_POLYGON_MODE_LINE : description->fill == 2 ? VK_POLYGON_MODE_POINT :
		VK_POLYGON_MODE_FILL;
	raster.cullMode = !description->cull ? VK_CULL_MODE_NONE : description->cull_front ? VK_CULL_MODE_FRONT_BIT :
		VK_CULL_MODE_BACK_BIT;
	raster.frontFace = description->front_counter_clockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
	raster.depthBiasEnable = description->depth_bias ? VK_TRUE : VK_FALSE;
	raster.lineWidth = 1.0f;

	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = description->samples > 1 ? (VkSampleCountFlagBits)description->samples :
		VK_SAMPLE_COUNT_1_BIT;

	memset(&depth_stencil, 0, sizeof(depth_stencil));
	depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	if (depth_format != VK_FORMAT_UNDEFINED)
	{
		/* (depth is written only where it is tested, as OpenGL has it) */
		depth_stencil.depthTestEnable = description->depth_test ? VK_TRUE : VK_FALSE;
		depth_stencil.depthWriteEnable = description->depth_test && description->depth_write ? VK_TRUE : VK_FALSE;
		depth_stencil.depthCompareOp = compare_op(XGPU_VULKAN_REVERSED_DEPTH ?
			xgpu_reversed_depth_function(description->depth_function) : description->depth_function);
		depth_stencil.stencilTestEnable = description->stencil_test ? VK_TRUE : VK_FALSE;
		depth_stencil.front.failOp = stencil_op(description->stencil_fail);
		depth_stencil.front.passOp = stencil_op(description->stencil_pass);
		depth_stencil.front.depthFailOp = stencil_op(description->stencil_depth_fail);
		depth_stencil.front.compareOp = compare_op(description->stencil_function);
		depth_stencil.front.compareMask = description->stencil_read_mask;
		depth_stencil.front.writeMask = description->stencil_write_mask;
		depth_stencil.back = depth_stencil.front;
	}
	depth_stencil.minDepthBounds = 0.0f;
	depth_stencil.maxDepthBounds = 1.0f;

	memset(&blend_attachments[0], 0, sizeof(blend_attachments[0]));
	/* (display.hdr: a pixel shader that reads the pixel it draws over
	blends with it itself) */
	if (description->sky_layer_alpha && !description->color_read)
	{
		/* Track exact background transmittance T_bg (initial dst.a = 1.0) in alpha:
		   opaque -> dst.a = 0; alpha-blend -> dst.a *= (1 - src.a); additive -> dst.a *= 1. */
		blend_attachments[0].blendEnable = VK_TRUE;
		if (description->blend)
		{
			blend_attachments[0].srcColorBlendFactor = blend_factor(description->blend_source);
			blend_attachments[0].dstColorBlendFactor = blend_factor(description->blend_destination);
			blend_attachments[0].colorBlendOp = blend_op(description->blend_operation);
			blend_attachments[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].dstAlphaBlendFactor = blend_factor(description->blend_destination);
			blend_attachments[0].alphaBlendOp = VK_BLEND_OP_ADD;
		}
		else
		{
			blend_attachments[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			blend_attachments[0].dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].colorBlendOp = VK_BLEND_OP_ADD;
			blend_attachments[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].alphaBlendOp = VK_BLEND_OP_ADD;
		}
		blend_attachments[0].colorWriteMask = description->color_store ? 0 : 15;
	}
	else
	{
		blend_attachments[0].blendEnable = description->blend && !description->color_read ? VK_TRUE : VK_FALSE;
		blend_attachments[0].srcColorBlendFactor = blend_attachments[0].srcAlphaBlendFactor =
			blend_factor(description->blend_source);
		blend_attachments[0].dstColorBlendFactor = blend_attachments[0].dstAlphaBlendFactor =
			blend_factor(description->blend_destination);
		blend_attachments[0].colorBlendOp = blend_attachments[0].alphaBlendOp = blend_op(description->blend_operation);
		blend_attachments[0].colorWriteMask = description->color_store ? 0 : description->color_mask & 15;
	}
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = color_formats[0] != VK_FORMAT_UNDEFINED ? 1 : 0;
	blend.pAttachments = blend_attachments;
	/* (display.temporal_aa: the motion, written through its own mask, never
	blended) */
	if (color_formats[0] != VK_FORMAT_UNDEFINED && description->motion_format)
	{
		uint32_t extra;

		memset(&blend_attachments[1], 0, sizeof(blend_attachments[1]));
		/* (a decal into the material pass's targets: blended as the first) */
		if (description->motion_blended)
			blend_attachments[1] = blend_attachments[0];
		blend_attachments[1].colorWriteMask = description->motion_mask & 15;
		blend.attachmentCount = 2;
		/* (the extra attachments past it: written whole, never blended; or,
		a decal's, blended as the first or added to) */
		for (extra = 0; extra + 1 < XGPU_VULKAN_EXTRA_TARGETS && description->extra_formats[extra]; extra++)
		{
			color_formats[2 + extra] = vulkan_format(description->extra_formats[extra]);
			memset(&blend_attachments[2 + extra], 0, sizeof(blend_attachments[2 + extra]));
			if (description->extra_blended & (1u << extra))
				blend_attachments[2 + extra] = blend_attachments[0];
			else if (description->extra_added & (1u << extra))
			{
				blend_attachments[2 + extra].blendEnable = VK_TRUE;
				blend_attachments[2 + extra].srcColorBlendFactor = blend_attachments[2 + extra].srcAlphaBlendFactor =
					VK_BLEND_FACTOR_ONE;
				blend_attachments[2 + extra].dstColorBlendFactor = blend_attachments[2 + extra].dstAlphaBlendFactor =
					VK_BLEND_FACTOR_ONE;
				blend_attachments[2 + extra].colorBlendOp = blend_attachments[2 + extra].alphaBlendOp =
					VK_BLEND_OP_ADD;
			}
			blend_attachments[2 + extra].colorWriteMask = (description->extra_unwritten & (1u << extra)) ? 0 : 15;
			blend.attachmentCount = 3 + extra;
		}
	}
	if (description->color_read && vk.capabilities.raster_order)
		blend.flags = VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;

	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = sizeof(dynamic_states) / sizeof(dynamic_states[0]);
	dynamic.pDynamicStates = dynamic_states;

	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rendering.viewMask = description->view_mask;
	rendering.colorAttachmentCount = blend.attachmentCount;
	rendering.pColorAttachmentFormats = color_formats;
	/* (a stencil alone: XGPU_VULKAN_FORMAT_S8) */
	rendering.depthAttachmentFormat = depth_format == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : depth_format;
	rendering.stencilAttachmentFormat = depth_format;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth_stencil;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = description->layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
		vk.host_pass_layout : vk.pipeline_layout;
	if (used_cache)
		*used_cache = 0;
	if (description->vertex_shader && description->pixel_shader)
	{
		VkPipelineCache compile_cache;
		int capture_stats = pipeline_stats.on && xgpu_vulkan_lt_kernel_name(description->pixel_shader) != NULL;
		int shared_has_data = __atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE);

		host_load_trace("vulkan.pipeline.driver.begin", "hash=%08x", description_hash(description));
		started = seconds_now();
		if (capture_stats)
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		if (probe_shared && cache && vk.pipeline_cache && vk.pipeline_cache_control &&
			shared_has_data && !capture_stats)
		{
			VkGraphicsPipelineCreateInfo probe = info;
			VkResult probe_result;

			probe.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
			pipeline_cache_rdlock();
			probe_result = vkCreateGraphicsPipelines(vk.device, vk.pipeline_cache, 1, &probe, NULL, &pipeline);
			pipeline_cache_rdunlock();
			if (probe_result == VK_SUCCESS && pipeline != VK_NULL_HANDLE)
			{
				*result = VK_SUCCESS;
				*elapsed = seconds_now() - started;
				host_load_trace("vulkan.pipeline.driver.end", "hash=%08x result=%d",
					description_hash(description), *result);
				return pipeline;
			}
			pipeline = VK_NULL_HANDLE;
		}
		/* Without pipelineCreationCacheControl, a warm shared cache must be
		used directly so disk-cached pipelines are not recompiled. */
		compile_cache = cache && (vk.pipeline_cache_control || !shared_has_data) ? cache : vk.pipeline_cache;
		if (compile_cache == vk.pipeline_cache && vk.pipeline_cache)
		{
			pipeline_cache_rdlock();
			*result = vkCreateGraphicsPipelines(vk.device, compile_cache, 1, &info, NULL, &pipeline);
			pipeline_cache_rdunlock();
		}
		else
			*result = vkCreateGraphicsPipelines(vk.device, compile_cache, 1, &info, NULL, &pipeline);
		*elapsed = seconds_now() - started;
		if (*result == VK_SUCCESS)
		{
			if (compile_cache == cache && cache && used_cache)
				*used_cache = 1;
			else if (compile_cache == vk.pipeline_cache && vk.pipeline_cache)
				__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
			pipeline_stats_log(pipeline, xgpu_vulkan_lt_kernel_name(description->pixel_shader));
		}
		host_load_trace("vulkan.pipeline.driver.end", "hash=%08x result=%d", description_hash(description), *result);
	}
	else
	{
		*result = VK_ERROR_INITIALIZATION_FAILED;
		*elapsed = 0.0;
	}
	return pipeline;
}

static VkPipeline pipeline_build(const struct xgpu_vulkan_pipeline_description *description,
	VkResult *result, double *elapsed)
{
	VkPipeline pipeline = pipeline_build_cached(description, VK_NULL_HANDLE, 0, result, elapsed, NULL);

	if (pipeline != VK_NULL_HANDLE && description->layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS)
		host_pass_pipeline_register(pipeline);
	return pipeline;
}

static struct pipeline_entry *pipeline_find_apart(const struct xgpu_vulkan_pipeline_description *description,
	int apart)
{
	uint32_t hash, index;
	struct pipeline_entry **bucket, *entry;

	for (index = 0; index < PIPELINES_RECENT; index++)
	{
		entry = vk.pipelines_recent[index];
		if (entry && !memcmp(&entry->description, description, sizeof(*description)))
			return entry;
	}
	hash = description_hash(description);
	bucket = &vk.pipelines[hash % PIPELINE_BUCKETS];
	for (entry = *bucket; entry; entry = entry->next)
	{
		if (entry->hash == hash && !memcmp(&entry->description, description, sizeof(*description)))
		{
			vk.pipelines_recent[vk.pipelines_recent_next++ % PIPELINES_RECENT] = entry;
			return entry;
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
		return NULL;
	entry->hash = hash;
	entry->description = *description;
	entry->next = *bucket;
	*bucket = entry;
	vk.pipelines_recent[vk.pipelines_recent_next++ % PIPELINES_RECENT] = entry;
	if (!apart || !pipeline_request_apart(entry))
		pipeline_request(entry);
	else
		/* (counted as pipeline_request counts it: a miss in play, the
		stream's pipeline_missed) */
		vk.pipeline_count++;
	if (vk.pipeline_watch)
		vk.pipeline_watch(description);
	return entry;
}

void xgpu_vulkan_pipeline_watch(void (*watch)(const struct xgpu_vulkan_pipeline_description *description))
{
	vk.pipeline_watch = watch;
}

static struct pipeline_entry *pipeline_find(const struct xgpu_vulkan_pipeline_description *description)
{
	return pipeline_find_apart(description, 0);
}

/* (in play, out of a map's preparation, a pipeline asked for ahead of its
draws, the flashlight's shadow's as one is first lit: made on the
compilers, not on the render thread, which made it there and then, a frame
stopped while the driver compiled it) */
int xgpu_vulkan_pipeline_prepare(const struct xgpu_vulkan_pipeline_description *description)
{
	struct pipeline_entry *entry = pipeline_find_apart(description, pipelines_in_play && !pipeline_compiler.service);

	if (entry && entry->waiting && !pipeline_request_apart(entry))
		pipeline_request(entry);
	return entry && (entry->pending || entry->waiting || entry->pipeline != VK_NULL_HANDLE);
}

/* (the time a pipeline made or waited for on the render thread in play is
said from, in seconds: a small one's few milliseconds are not) */
#define PIPELINE_IN_PLAY_SAID 0.010

void xgpu_vulkan_pipelines_in_play(int in_play)
{
	pipelines_in_play = in_play;
}

/* A pipeline made on the render thread in play (asked for by
xgpu_vulkan_pipeline: one the map's preparation did not make) stops the
frame for as long as the driver takes: a large shader's took 4 s once on
an NVIDIA GPU, the game frozen. Each such pipeline is said, with its time
and where it was asked for from, so that the next one is found from the
log, not guessed at. */
static void pipeline_made_in_play(const struct xgpu_vulkan_pipeline_description *description, double seconds,
	const void *caller)
{
	/* (the caller as its distance from xgpu_vulkan_pipeline, which the
	build's symbols place: nm's address of that function plus it) */
	host_logf(HOST_LOG_WARN, "vulkan: a pipeline made (or waited for) on the render thread in play, not in the map's "
		"preparation: %.1f ms, the frame stopped meanwhile (hash %08x, asked for from xgpu_vulkan_pipeline%+lld)",
		seconds * 1000.0, description_hash(description),
		(long long)((uintptr_t)caller - (uintptr_t)&xgpu_vulkan_pipeline));
}

VkPipeline xgpu_vulkan_pipeline(const struct xgpu_vulkan_pipeline_description *description)
{
	double started = pipelines_in_play ? seconds_now() : 0.0;
	struct pipeline_entry *entry = pipeline_find(description);

	if (!entry)
		return VK_NULL_HANDLE;
	if (entry->pending)
		pipeline_wait(entry, 0);
	if (pipelines_in_play && !pipeline_compiler.service && seconds_now() - started > PIPELINE_IN_PLAY_SAID)
		pipeline_made_in_play(description, seconds_now() - started, __builtin_return_address(0));
	return entry->pipeline;
}

/* debug.frame_time (HALO_FRAME_TIME: each frame a fixed game time, for runs
that must draw the same pictures every time: the determinism check,
tools/rt2_clips.py): a pipeline asked for is made and waited for, never
skipped for as many frames as its compiler takes */
static int pipeline_frames_fixed(void)
{
	static int fixed = -1;

	if (fixed < 0)
	{
		const char *seconds = getenv("HALO_FRAME_TIME");

		fixed = seconds && atof(seconds) > 0.0;
	}
	return fixed;
}

static int pipelines_waited;

void xgpu_vulkan_pipelines_waited(int waited)
{
	pipelines_waited = waited;
}

int xgpu_vulkan_pipelines_must_wait(void)
{
	return pipelines_waited || pipeline_frames_fixed();
}

VkPipeline xgpu_vulkan_pipeline_ready(const struct xgpu_vulkan_pipeline_description *description)
{
	struct pipeline_entry *entry;

	if (xgpu_vulkan_pipelines_must_wait())
		return xgpu_vulkan_pipeline(description);
	entry = pipeline_find_apart(description, 1);

	if (!entry)
		return VK_NULL_HANDLE;
	if (entry->waiting && !pipeline_request_apart(entry))
		pipeline_request(entry);
	/* (the lock taken only once a compiler has finished one since the last
	look: a pipeline still compiling is asked for by each of its draws) */
	if (entry->pending &&
		__atomic_load_n(&pipeline_compiler.finished, __ATOMIC_ACQUIRE) != pipeline_compiler.finished_seen)
	{
		pthread_mutex_lock(&pipeline_compiler.mutex);
		pipeline_compiler.finished_seen = pipeline_compiler.finished;
		pipeline_publish_completed();
		pthread_mutex_unlock(&pipeline_compiler.mutex);
	}
	return entry->pending || entry->waiting ? VK_NULL_HANDLE : entry->pipeline;
}

uint64_t xgpu_vulkan_pipeline_count(void)
{
	return vk.pipeline_count;
}

/* ---------- passes */

static VkImageView attachment_view(struct xgpu_vulkan_image *image, uint32_t layer, uint32_t views)
{
	uint32_t layers = image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY ? image->description.depth_or_layers : 1;
	uint32_t index, count = layers * 4;

	if (!views || views > 4 || layer >= layers || views > layers - layer)
		return VK_NULL_HANDLE;
	index = layer * 4 + views - 1;
	if (count > image->attachment_count)
	{
		VkImageView *grown = realloc(image->attachments, count * sizeof(*grown));

		if (!grown)
			return VK_NULL_HANDLE;
		memset(grown + image->attachment_count, 0, (count - image->attachment_count) * sizeof(*grown));
		image->attachments = grown;
		image->attachment_count = count;
	}
	if (!image->attachments[index])
		image->attachments[index] = view_make(image, views > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
			layer, views, 0);
	return image->attachments[index];
}

/* an attachment of a pass over this area is the whole of its image: all of
it, each of its layers */
static int attachment_whole(const struct xgpu_vulkan_image *image, const VkRect2D *area)
{
	uint32_t layers = image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY && image->description.depth_or_layers ?
		image->description.depth_or_layers : 1;

	return !area->offset.x && !area->offset.y && area->extent.width == image->description.width &&
		area->extent.height == image->description.height && !vk.layer && vk.views >= layers;
}

/* With discards: the pass begun as a segment of its own, its draws
recorded into a secondary command buffer that inherits its formats, its
rendering made with its stores at the submission (segments_play) */
static void pass_segment_begin(const VkRenderingInfo *rendering)
{
	struct segment *segment = segment_add();
	uint32_t index = vk.segment_count - 1;
	VkCommandBufferInheritanceRenderingInfo inheritance;
	VkFormat color_formats[1 + XGPU_VULKAN_EXTRA_TARGETS];
	struct xgpu_vulkan_image *sized = vk.color ? vk.color : vk.depth;
	uint32_t extra;

	segment->pass = 1;
	segment->owner = vk.pass_owner;
	segment->category = vk.pass_category;
	segment->area = rendering->renderArea;
	segment->view_mask = rendering->viewMask;
	segment->layer = vk.layer;
	segment->views = vk.views;
	memset(&inheritance, 0, sizeof(inheritance));
	inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO;
	inheritance.viewMask = rendering->viewMask;
	inheritance.rasterizationSamples = sized->description.samples > 1 ?
		(VkSampleCountFlagBits)sized->description.samples : VK_SAMPLE_COUNT_1_BIT;
	if (rendering->colorAttachmentCount)
	{
		const VkRenderingAttachmentInfo *color = &rendering->pColorAttachments[0];

		segment->color.image = vk.color;
		segment->color.info = *color;
		color_formats[0] = vk.color->format;
		inheritance.colorAttachmentCount = 1;
		inheritance.pColorAttachmentFormats = color_formats;
		attachment_use(index, 0, vk.color, 1,
			color->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && attachment_whole(vk.color, &rendering->renderArea));
		/* (the extra attachments, display.temporal_aa's motion first, loaded
		and stored) */
		for (extra = 0; extra + 1 < rendering->colorAttachmentCount; extra++)
		{
			segment->extras[extra].image = vk.extras[extra];
			segment->extras[extra].info = rendering->pColorAttachments[1 + extra];
			color_formats[1 + extra] = vk.extras[extra]->format;
			attachment_use(index, 2 + (int)extra, vk.extras[extra], 1, 0);
		}
		segment->extra_count = extra;
		inheritance.colorAttachmentCount = 1 + extra;
	}
	if (rendering->pDepthAttachment)
	{
		int whole = attachment_whole(vk.depth, &rendering->renderArea);

		segment->depth.image = vk.depth;
		segment->depth.info = *rendering->pDepthAttachment;
		segment->depth.stencil_load = rendering->pStencilAttachment->loadOp;
		inheritance.depthAttachmentFormat = inheritance.stencilAttachmentFormat = vk.depth->format;
		attachment_use(index, 1, vk.depth, 3, !whole ? 0 :
			(rendering->pDepthAttachment->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) |
			(rendering->pStencilAttachment->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) << 1);
	}
	aside_pass(index, segment);
	segment->commands = vk.soft_passes ? soft_begin() : secondary_begin(&inheritance);
	vk.pass_commands = segment->commands;
	/* (a secondary command buffer begins with no state bound, and a list is
	played after other passes' commands) */
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
	vk.pushed_textures_valid = 0;
}

/* ---------- a pass kept to the part of its target it covers

A tile-based GPU clears, draws and stores a pass tile by tile over the
pass's area, the whole target's if no one says less: the shadow atlas, 1024
by 256 for one caster's 128 by 128, cost a Raspberry Pi 5 more than the
caster. A pass that begins with a clear of XGPU_VULKAN_CLEAR_ALONE needs
nothing of its target outside what it clears and draws: with discards (the
pass's rendering made at the submission) its area is the box about those,
out to the tiles' edges. And a rectangle cleared in such a pass to the
colour its own clear left there, undrawn since, is cleared already: no
clear in the pass, for which Broadcom's driver makes a pipeline each time
and destroys it with the frame's commands (the atlas's cells: the
rectangles drawn are kept each apart, as a box about them all meets the
cells between them, PASS_CLEAR_DRAWN). */

/* the largest tiles of the GPUs with tiles: an area whose edges are theirs
is cleared and stored whole tiles at a time (Broadcom's V3D loads the tiles
an area cuts) */
#define PASS_AREA_TILE 64

/* a rectangle added to a box (none yet: its right not past its left); an
empty rectangle adds nothing */
static void box_add(int32_t box[4], int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	if (right <= left || bottom <= top)
		return;
	if (box[2] <= box[0])
	{
		box[0] = left;
		box[1] = top;
		box[2] = right;
		box[3] = bottom;
		return;
	}
	if (left < box[0])
		box[0] = left;
	if (top < box[1])
		box[1] = top;
	if (right > box[2])
		box[2] = right;
	if (bottom > box[3])
		box[3] = bottom;
}

/* the pass draws, or clears again, a rectangle of its targets */
static void pass_clear_drawn(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	uint32_t index;

	if (!vk.pass_clear.active || right <= left || bottom <= top)
		return;
	box_add(vk.pass_clear.covered, left, top, right, bottom);
	/* (the last first: a model's draws have one scissor) */
	for (index = vk.pass_clear.drawn_count; index-- > 0;)
	{
		const int32_t *drawn = vk.pass_clear.drawn[index];

		if (left >= drawn[0] && top >= drawn[1] && right <= drawn[2] && bottom <= drawn[3])
			return;
	}
	if (vk.pass_clear.drawn_count < PASS_CLEAR_DRAWN)
	{
		int32_t *drawn = vk.pass_clear.drawn[vk.pass_clear.drawn_count++];

		drawn[0] = left;
		drawn[1] = top;
		drawn[2] = right;
		drawn[3] = bottom;
	}
	else
	{
		box_add(vk.pass_clear.drawn_rest, left, top, right, bottom);
	}
}

static int box_meets(const int32_t box[4], int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	return box[2] > box[0] && left < box[2] && right > box[0] && top < box[3] && bottom > box[1];
}

/* whether the pass's own clear left the rectangle as a clear of all the
colour's channels to color would: it is noted as covered */
static int pass_clear_left(const float color[4], int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	uint32_t index;

	if (!vk.pass_clear.active || memcmp(color, vk.pass_clear.color, sizeof(vk.pass_clear.color)))
		return 0;
	if (box_meets(vk.pass_clear.drawn_rest, left, top, right, bottom))
		return 0;
	for (index = 0; index < vk.pass_clear.drawn_count; index++)
	{
		if (box_meets(vk.pass_clear.drawn[index], left, top, right, bottom))
			return 0;
	}
	box_add(vk.pass_clear.covered, left, top, right, bottom);
	return 1;
}

/* the pass ends: kept to what it covered (with discards: its segment's
area, which every rectangle it drew or cleared is inside) */
static void pass_clear_end(void)
{
	const int32_t *covered = vk.pass_clear.covered;

	if (vk.pass_clear.active && vk.deferred && covered[2] > covered[0] &&
		vk.pass_clear.segment < vk.segment_count)
	{
		VkRect2D *area = &vk.segments[vk.pass_clear.segment].area;
		int32_t left = covered[0] / PASS_AREA_TILE * PASS_AREA_TILE, top = covered[1] / PASS_AREA_TILE * PASS_AREA_TILE;
		int32_t right = (covered[2] + PASS_AREA_TILE - 1) / PASS_AREA_TILE * PASS_AREA_TILE;
		int32_t bottom = (covered[3] + PASS_AREA_TILE - 1) / PASS_AREA_TILE * PASS_AREA_TILE;

		if (right > (int32_t)vk.pass_width)
			right = (int32_t)vk.pass_width;
		if (bottom > (int32_t)vk.pass_height)
			bottom = (int32_t)vk.pass_height;
		area->offset.x = left;
		area->offset.y = top;
		area->extent.width = (uint32_t)(right - left);
		area->extent.height = (uint32_t)(bottom - top);
	}
	vk.pass_clear.active = 0;
}

/* the pass drawing into the bound targets, begun */
static int pass_begin(uint32_t clear_parts, const float clear_color[4], float clear_depth, uint32_t clear_stencil)
{
	VkRenderingAttachmentInfo colors[1 + XGPU_VULKAN_EXTRA_TARGETS], depth, stencil;
	VkRenderingInfo rendering;
	struct xgpu_vulkan_image *size_of = vk.color ? vk.color : vk.depth;

	if (vk.pass_active)
		return 1;
	if (!size_of)
		return 0;
	recording_begin();
	/* (a piece of outside work kept open by its maker ended first: its
	barrier before the pass, as the pass's draws may read what it wrote) */
	if (vk.outside_close)
	{
		void (*close)(void) = vk.outside_close;

		vk.outside_close = NULL;
		close();
	}
	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rendering.renderArea.extent.width = size_of->description.width;
	rendering.renderArea.extent.height = size_of->description.height;
	rendering.layerCount = 1;
	rendering.viewMask = vk.views > 1 ? (1u << vk.views) - 1 : 0;
	if (vk.color)
	{
		memset(&colors[0], 0, sizeof(colors[0]));
		colors[0].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		colors[0].imageView = attachment_view(vk.color, vk.layer, vk.views);
		colors[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (!colors[0].imageView)
			return 0;
		colors[0].loadOp = (clear_parts & XGPU_VULKAN_CLEAR_COLOR) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		if (clear_parts & XGPU_VULKAN_CLEAR_COLOR)
			memcpy(colors[0].clearValue.color.float32, clear_color, sizeof(colors[0].clearValue.color.float32));
		colors[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments = colors;
		vk.color->used = vk.serial;
		/* (the extra attachments, display.temporal_aa's motion first, where
		the colour is the image they were set with:
		xgpu_vulkan_set_extra_targets) */
		if (xgpu_vulkan_motion_bound())
		{
			uint32_t extra;

			for (extra = 0; extra < vk.extra_count; extra++)
			{
				VkRenderingAttachmentInfo *info = &colors[1 + extra];

				memset(info, 0, sizeof(*info));
				info->sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
				info->imageView = attachment_view(vk.extras[extra], 0, 1);
				info->imageLayout = VK_IMAGE_LAYOUT_GENERAL;
				int skip_this = (clear_parts & XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA) && extra + 1 == vk.extra_count;
				info->loadOp = ((clear_parts & XGPU_VULKAN_CLEAR_EXTRAS) && !skip_this) ? VK_ATTACHMENT_LOAD_OP_CLEAR :
					(skip_this ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD);
				if ((clear_parts & XGPU_VULKAN_CLEAR_EXTRAS) && !skip_this)
					memcpy(info->clearValue.color.float32, clear_color, sizeof(info->clearValue.color.float32));
				info->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				if (!info->imageView)
					break;
				vk.extras[extra]->used = vk.serial;
			}
			/* (all of them or none: the draws' pipelines name them all) */
			rendering.colorAttachmentCount = extra == vk.extra_count ? 1 + extra : 1;
		}
		if (vk.depth && (vk.depth->description.width < rendering.renderArea.extent.width ||
			vk.depth->description.height < rendering.renderArea.extent.height))
		{
			rendering.renderArea.extent.width = vk.depth->description.width < rendering.renderArea.extent.width ?
				vk.depth->description.width : rendering.renderArea.extent.width;
			rendering.renderArea.extent.height = vk.depth->description.height < rendering.renderArea.extent.height ?
				vk.depth->description.height : rendering.renderArea.extent.height;
		}
	}
	if (vk.depth)
	{
		memset(&depth, 0, sizeof(depth));
		depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		depth.imageView = attachment_view(vk.depth, vk.layer, vk.views);
		depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (!depth.imageView)
			return 0;
		depth.loadOp = (clear_parts & XGPU_VULKAN_CLEAR_DEPTH) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		depth.clearValue.depthStencil.depth = clear_depth;
		depth.clearValue.depthStencil.stencil = clear_stencil & 0xff;
		depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		/* (a pass that samples its depth writes none of it: nothing to
		store, which a tiler would write back to memory again) */
		if (vk.pass_reads_depth)
			depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
		stencil = depth;
		stencil.loadOp = (clear_parts & XGPU_VULKAN_CLEAR_STENCIL) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		/* (a stencil alone: XGPU_VULKAN_FORMAT_S8) */
		rendering.pDepthAttachment = vk.depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &depth : NULL;
		rendering.pStencilAttachment = &stencil;
		vk.depth->used = vk.serial;
	}
	if (vk.color)
	{
		vk.statistics.attachment_clears += colors[0].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
		vk.statistics.attachment_loads += colors[0].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
	}
	if (vk.depth)
	{
		vk.statistics.attachment_clears += (depth.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) +
			(stencil.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR);
		vk.statistics.attachment_loads += (depth.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) +
			(stencil.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
	}
	if (vk.deferred)
	{
		pass_segment_begin(&rendering);
		kt_pass_begin(vk.pass_commands);
	}
	else
	{
		/* (the pass's state as a segment's, for its timestamp's label; the
		state bound before it stays bound in the main command buffer) */
		direct_outside_mark();
		kt_pass_begin(vk.slot->main);
		memset(&vk.direct_pass, 0, sizeof(vk.direct_pass));
		vk.direct_pass.pass = 1;
		vk.direct_pass.owner = vk.pass_owner;
		vk.direct_pass.category = vk.pass_category;
		vk.direct_pass.area = rendering.renderArea;
		vk.direct_pass.color.image = rendering.colorAttachmentCount ? vk.color : NULL;
		vk.direct_pass.depth.image = rendering.pDepthAttachment ? vk.depth : NULL;
		vkCmdBeginRendering(vk.slot->main, &rendering);
		vk.pass_commands = vk.slot->main;
	}
	vk.pass_active = 1;
	vk.outside_work++;
	vk.pass_width = rendering.renderArea.extent.width;
	vk.pass_height = rendering.renderArea.extent.height;
	vk.statistics.passes++;
	vk.passes_recorded++;
	vk.vertex_barrier_unused = 0;
	if (vk.test_active)
		test_query_begin();
	vk.pass_motion = rendering.colorAttachmentCount > 1;
	return 1;
}

/* display.hdr: the writes of the interlocked draws drawn since the last
barrier (their storage image's) seen by what comes after them in the pass,
as the colour attachment's writes, and by what follows the pass as its
writes are: one barrier after a run of interlocked draws, and none between
them (draw_body) */
static void color_stores_seen(VkCommandBuffer commands)
{
	VkMemoryBarrier stored;

	if (!vk.color_stored)
		return;
	memset(&stored, 0, sizeof(stored));
	stored.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	stored.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	stored.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &stored, 0, NULL, 0, NULL);
	vk.color_stored = 0;
}

static void pass_end_body(void)
{
	if (!vk.pass_active)
		return;
	pass_clear_end();
	color_stores_seen(vk.pass_commands);
	test_query_end();
	/* (with discards, the pass's draws ended: its rendering, and the
	barrier after it, are made at the submission, segments_play) */
	if (vk.deferred)
	{
		kt_pass_end();
		if (!soft_of(vk.pass_commands))
			check(vkEndCommandBuffer(vk.pass_commands), "vkEndCommandBuffer (pass)");
	}
	else
	{
		vkCmdEndRendering(vk.slot->main);
		pass_barrier(vk.slot->main);
		pass_times_mark_segment(vk.slot->main, &vk.direct_pass, 0);
		timing_mark(vk.slot->main, &vk.direct_pass, 0, 0);
	}
	vk.pass_active = 0;
	vk.pass_motion = 0;
	vk.pass_reads_depth = 0;
}

static void pass_end_from(const char *caller)
{
	if (vk.pass_active && !vk.deferred)
		vk.direct_pass.ended_by = caller;
	else if (vk.pass_active && vk.segment_count && vk.segments[vk.segment_count - 1].pass)
		vk.segments[vk.segment_count - 1].ended_by = caller;
	pass_end_body();
}

void xgpu_vulkan_set_target_views(struct xgpu_vulkan_image *color, struct xgpu_vulkan_image *depth,
	uint32_t layer, uint32_t views)
{
	if (views != 2 && views != 4)
		views = 1;
	if (color == vk.color && depth == vk.depth && layer == vk.layer && views == vk.views)
		return;
	pass_end();
	vk.color = color;
	vk.depth = depth;
	vk.layer = layer;
	vk.views = views;
}

void xgpu_vulkan_set_extra_targets(struct xgpu_vulkan_image *const *extras, uint32_t count,
	struct xgpu_vulkan_image *color)
{
	uint32_t index;

	if (!extras || !color)
		count = 0;
	if (count > XGPU_VULKAN_EXTRA_TARGETS)
		count = XGPU_VULKAN_EXTRA_TARGETS;
	for (index = 0; index < count && extras[index]; index++)
		;
	count = index;
	if (count == vk.extra_count && (count ? color : NULL) == vk.extras_of &&
		(!count || !memcmp(vk.extras, extras, count * sizeof(*extras))))
		return;
	if (vk.pass_active && (vk.pass_motion || (count && vk.color == color)))
		pass_end();
	memset(vk.extras, 0, sizeof(vk.extras));
	if (count)
		memcpy(vk.extras, extras, count * sizeof(*extras));
	vk.extra_count = count;
	vk.extras_of = count ? color : NULL;
}

void xgpu_vulkan_set_motion_target(struct xgpu_vulkan_image *motion, struct xgpu_vulkan_image *color)
{
	xgpu_vulkan_set_extra_targets(&motion, motion ? 1 : 0, color);
}

/* the targets bound now draw the extra attachments too, the motion first
(pass_begin's test): each of the colour's size, within the device's
attachments */
int xgpu_vulkan_motion_bound(void)
{
	uint32_t index;

	if (!vk.extra_count || !vk.color || vk.color != vk.extras_of || vk.views != 1 || vk.layer ||
		1 + vk.extra_count > vk.properties.limits.maxColorAttachments)
		return 0;
	for (index = 0; index < vk.extra_count; index++)
		if (vk.extras[index]->description.width != vk.color->description.width ||
			vk.extras[index]->description.height != vk.color->description.height)
			return 0;
	return 1;
}

/* a pipeline's formats of the extra attachments bound now (none where they
are not: xgpu_vulkan_motion_bound) */
static void extra_formats_bound(struct xgpu_vulkan_pipeline_description *description)
{
	uint32_t index;

	description->motion_format = 0;
	memset(description->extra_formats, 0, sizeof(description->extra_formats));
	if (!xgpu_vulkan_motion_bound())
		return;
	description->motion_format = vk.extras[0]->description.format;
	for (index = 1; index < vk.extra_count; index++)
		description->extra_formats[index - 1] = vk.extras[index]->description.format;
}

void xgpu_vulkan_set_targets(struct xgpu_vulkan_image *color, struct xgpu_vulkan_image *depth, uint32_t layer)
{
	xgpu_vulkan_set_target_views(color, depth, layer, 1);
}

/* the draw set's constants' range (draw_set_make), which the uniforms' fits
in: one range of the ring for both, as the anti-aliasing passes have it */
#define CLEAR_UNIFORMS_RANGE (192 * 16)

/* the pipeline of a clear of some of the bound colour target's channels
(XGPU_VULKAN_CLEAR_RED to _ALPHA), which vkCmdClearAttachments cannot do (it
writes every channel): a triangle over the viewport (the anti-aliasing
passes' vertex shader) writing the uniforms' colour through the channels'
write mask, as OpenGL's glClear through glColorMask, with no depth or stencil
test or write, for the bound targets' formats, samples and views; 0 if
there is none */
static int clear_description(uint32_t channels, struct xgpu_vulkan_pipeline_description *description)
{
	if (!vk.color || !(channels & XGPU_VULKAN_CLEAR_CHANNELS))
		return 0;
	if (!vk.clear_vertex)
		vk.clear_vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!vk.clear_pixel)
		vk.clear_pixel = xgpu_vulkan_shader(xgpu_vulkan_post_clear.words, xgpu_vulkan_post_clear.count);
	if (!vk.clear_vertex || !vk.clear_pixel)
		return 0;
	memset(description, 0, sizeof(*description));
	description->vertex_shader = vk.clear_vertex;
	description->pixel_shader = vk.clear_pixel;
	description->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	description->color_mask = (uint8_t)(channels & XGPU_VULKAN_CLEAR_CHANNELS);
	description->color_format = vk.color->description.format;
	description->depth_format = vk.depth ? vk.depth->description.format : XGPU_VULKAN_FORMAT_NONE;
	description->samples = vk.color->description.samples > 1 ? vk.color->description.samples : 1;
	description->view_mask = vk.views > 1 ? (uint8_t)((1u << vk.views) - 1) : 0;
	/* (display.temporal_aa: in a pass with the motion, or the extra
	attachments, which it leaves) */
	extra_formats_bound(description);
	return 1;
}

int xgpu_vulkan_clear_prepare(uint32_t parts)
{
	struct xgpu_vulkan_pipeline_description description;

	if (!(parts & XGPU_VULKAN_CLEAR_COLOR) || (parts & XGPU_VULKAN_CLEAR_CHANNELS) == XGPU_VULKAN_CLEAR_CHANNELS ||
		!clear_description(parts, &description))
		return 1;
	return xgpu_vulkan_pipeline_prepare(&description);
}

void xgpu_vulkan_clear(const int32_t (*rectangles)[4], uint32_t count, uint32_t parts, const float color[4], float depth,
	uint32_t stencil)
{
	VkClearAttachment attachments[2];
	VkClearRect *rects;
	uint32_t attachment_count = 0, rect_count = 0, index, clear_parts = 0;
	struct xgpu_vulkan_pipeline_description description;
	struct xgpu_vulkan_draw draw;
	/* (the colour's rectangle alone needed: of a colour target with no depth,
	all its channels, one rectangle) */
	int alone = (parts & XGPU_VULKAN_CLEAR_ALONE) && count == 1 && vk.color && !vk.depth &&
		(parts & (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS)) == (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS);
	int began = !vk.pass_active;

	parts &= ~(uint32_t)XGPU_VULKAN_CLEAR_ALONE;
	if (!count || !rectangles || (!vk.color && !vk.depth))
		return;
	if (vk.color && xgpu_vulkan_dlss_rr_linear_pending())
		xgpu_vulkan_dlss_rr_flush_linear(vk.color);
	if (XGPU_VULKAN_REVERSED_DEPTH)
		depth = 1.0f - depth;
	/* (depth or stencil cleared: not in a pass that samples the depth) */
	if (vk.pass_reads_depth && (parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL)))
		pass_end();
	/* Some of the colour's channels alone are drawn: the pipeline and its
	uniforms first, before the pass, as uploading may submit the recording
	(and end a pass). */
	memset(&draw, 0, sizeof(draw));
	if ((parts & XGPU_VULKAN_CLEAR_COLOR) && (parts & XGPU_VULKAN_CLEAR_CHANNELS) != XGPU_VULKAN_CLEAR_CHANNELS &&
		clear_description(parts, &description))
	{
		float *uniforms;

		draw.pipeline = xgpu_vulkan_pipeline(&description);
		uniforms = draw.pipeline ? xgpu_vulkan_upload(CLEAR_UNIFORMS_RANGE, 256, &draw.uniforms) : NULL;
		if (!uniforms)
			draw.pipeline = VK_NULL_HANDLE;
		else
			memcpy(uniforms, color, 4 * sizeof(float));
		draw.constants = draw.uniforms;
	}
	/* A full-target clear before a pass needs none of the overwritten
	attachment's pixels. Keep other aspects, and all stores: later passes
	may sample the depth or continue drawing over the colour. */
	if (!vk.pass_active)
	{
		struct xgpu_vulkan_image *target = vk.color ? vk.color : vk.depth;
		uint32_t width = target->description.width, height = target->description.height;

		if (vk.depth && vk.depth->description.width < width)
			width = vk.depth->description.width;
		if (vk.depth && vk.depth->description.height < height)
			height = vk.depth->description.height;
		for (index = 0; index < count; index++)
		{
			int64_t right = (int64_t)rectangles[index][0] + rectangles[index][2];
			int64_t bottom = (int64_t)rectangles[index][1] + rectangles[index][3];

			if (rectangles[index][0] <= 0 && rectangles[index][1] <= 0 && right >= width && bottom >= height)
			{
				if (vk.color && (parts & XGPU_VULKAN_CLEAR_COLOR) &&
					(parts & XGPU_VULKAN_CLEAR_CHANNELS) == XGPU_VULKAN_CLEAR_CHANNELS)
				{
					clear_parts |= XGPU_VULKAN_CLEAR_COLOR;
					if (parts & XGPU_VULKAN_CLEAR_EXTRAS)
						clear_parts |= XGPU_VULKAN_CLEAR_EXTRAS;
					if (parts & XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA)
						clear_parts |= XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA;
				}
				if (vk.depth)
					clear_parts |= parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL);
				break;
			}
		}
		/* (the rest of the colour of no use: all of it cleared, as the pass's
		load; the pass kept to what it covers, pass_clear_end) */
		if (alone)
			clear_parts |= XGPU_VULKAN_CLEAR_COLOR;
	}
	if (!pass_begin(clear_parts, color, depth, stencil))
		return;
	if (began)
	{
		memset(&vk.pass_clear, 0, sizeof(vk.pass_clear));
		if (alone)
		{
			int64_t right = (int64_t)rectangles[0][0] + rectangles[0][2], bottom = (int64_t)rectangles[0][1] + rectangles[0][3];
			int32_t left = rectangles[0][0] > 0 ? rectangles[0][0] : 0, top = rectangles[0][1] > 0 ? rectangles[0][1] : 0;

			vk.pass_clear.active = 1;
			vk.pass_clear.segment = vk.segment_count - 1;
			memcpy(vk.pass_clear.color, color, sizeof(vk.pass_clear.color));
			if (right > (int64_t)vk.pass_width)
				right = (int64_t)vk.pass_width;
			if (bottom > (int64_t)vk.pass_height)
				bottom = (int64_t)vk.pass_height;
			/* (a rectangle outside the targets covers nothing: box_add) */
			if (right > left && bottom > top)
				box_add(vk.pass_clear.covered, left, top, (int32_t)right, (int32_t)bottom);
		}
	}
	vk.statistics.clears++;
	parts &= ~clear_parts;
	if ((parts & XGPU_VULKAN_CLEAR_COLOR) && vk.color)
	{
		/* (all of them: cleared, below; some: drawn, after) */
		if ((parts & XGPU_VULKAN_CLEAR_CHANNELS) == XGPU_VULKAN_CLEAR_CHANNELS)
		{
			attachments[attachment_count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			attachments[attachment_count].colorAttachment = 0;
			memcpy(attachments[attachment_count].clearValue.color.float32, color, 4 * sizeof(float));
			attachment_count++;
		}
	}
	if ((parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL)) && vk.depth)
	{
		attachments[attachment_count].aspectMask = (((parts & XGPU_VULKAN_CLEAR_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
			((parts & XGPU_VULKAN_CLEAR_STENCIL) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) & vk.depth->aspect;
		attachments[attachment_count].colorAttachment = 0;
		attachments[attachment_count].clearValue.depthStencil.depth = depth;
		attachments[attachment_count].clearValue.depthStencil.stencil = stencil & 0xff;
		attachment_count++;
	}
	if (!attachment_count && !draw.pipeline)
		return;
	rects = malloc(count * sizeof(*rects));
	if (!rects)
		return;
	for (index = 0; index < count; index++)
	{
		int32_t left = rectangles[index][0], top = rectangles[index][1];
		int64_t right = (int64_t)left + rectangles[index][2], bottom = (int64_t)top + rectangles[index][3];

		/* (inside the targets) */
		if (left < 0)
			left = 0;
		if (top < 0)
			top = 0;
		if (right > (int32_t)vk.pass_width)
			right = (int32_t)vk.pass_width;
		if (bottom > (int32_t)vk.pass_height)
			bottom = (int32_t)vk.pass_height;
		if (right <= left || bottom <= top)
			continue;
		/* (all the colour's channels alone, where the pass's own clear left
		them so: cleared already; else the pass draws there) */
		if (attachment_count == 1 && !draw.pipeline && attachments[0].aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
			pass_clear_left(color, left, top, (int32_t)right, (int32_t)bottom))
		{
			continue;
		}
		pass_clear_drawn(left, top, (int32_t)right, (int32_t)bottom);
		rects[rect_count].rect.offset.x = left;
		rects[rect_count].rect.offset.y = top;
		rects[rect_count].rect.extent.width = (uint32_t)(right - left);
		rects[rect_count].rect.extent.height = (uint32_t)(bottom - top);
		rects[rect_count].baseArrayLayer = 0;
		rects[rect_count].layerCount = 1;
		rect_count++;
	}
	if (rect_count && attachment_count)
	{
		color_stores_seen(vk.pass_commands);
		vkCmdClearAttachments(vk.pass_commands, attachment_count, attachments, rect_count, rects);
	}
	if (rect_count && draw.pipeline)
	{
		struct xgpu_vulkan_dynamic_state dynamic;
		int counting = vk.test_query_open;

		/* the channels' triangle over each rectangle (into each view, as
		the clear's), counted by no visibility test, as a clear is not */
		test_query_end();
		memset(&dynamic, 0, sizeof(dynamic));
		dynamic.depth_range[1] = 1.0f;
		draw.dynamic = &dynamic;
		draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
		draw.count = 3;
		for (index = 0; index < rect_count; index++)
		{
			dynamic.viewport[0] = dynamic.scissor[0] = rects[index].rect.offset.x;
			dynamic.viewport[1] = dynamic.scissor[1] = rects[index].rect.offset.y;
			dynamic.viewport[2] = dynamic.scissor[2] = (int32_t)rects[index].rect.extent.width;
			dynamic.viewport[3] = dynamic.scissor[3] = (int32_t)rects[index].rect.extent.height;
			xgpu_vulkan_draw(&draw);
		}
		vk.statistics.clears_as_draws++;
		if (counting && vk.pass_active)
			test_query_begin();
	}
	free(rects);
}

/* ---------- MSAA's resolve in light (#1227)

The hardware's resolves (a pass's, vkCmdResolveImage) average a pixel's
samples as they are stored: the frame's codes (sRGB's curve), which makes
an edge half covered by a bright detail darker than half its light (a
sample of white and one of black, 50% of the code, about 22% of the
light). Before a multisampled colour is resolved, a draw in a pass over it
reads each pixel's samples where it draws (the core's local reads, as
display.hdr's tone map reads them), makes each linear, and writes their
mean, encoded again, to all of them (the RESOLVE_LIGHT program,
tools/vulkan_post_shaders.py): the resolve after it, in its pass or not,
of equal samples, is that mean. The draw is in the pass that drew the
samples where it is still open, so that they are read where they are and
may still be discarded after the resolve, and a transient image's too.
Where the device has no local reads (Android's, and any without
VK_KHR_dynamic_rendering_local_read), the resolve averages the codes as
before. Depth and stencil keep their first sample. Its samples made the
mean, a pixel no longer knows which surface each was: a resolve of a view
still being drawn into (xgpu_vulkan_image_resolve_kept: the contact
shadows' light, between the level's lightmap pass and its textures) is made
without it, its samples as they were drawn (#1882). */

/* its pipeline, into a multisampled colour of its format and samples, with
a depth attachment beside it or none and the motion's format (none 0),
every channel written, reading the samples it draws over; 0 if there is
none (no local reads, or no input, depth, a layered image, one sample) */
static int resolve_light_description(const struct xgpu_vulkan_image *multisampled, int depth, uint8_t motion_format,
	struct xgpu_vulkan_pipeline_description *description)
{
	const struct xgpu_vulkan_image_description *about = &multisampled->description;

	if (vk.no_resolve_light || !vk.capabilities.color_read || about->samples <= 1 || (multisampled->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ||
		!(about->usage & XGPU_VULKAN_USAGE_INPUT) || (about->type == XGPU_VULKAN_IMAGE_2D_ARRAY && about->depth_or_layers > 1))
		return 0;
	if (!vk.clear_vertex)
		vk.clear_vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!vk.resolve_pixel)
		vk.resolve_pixel = xgpu_vulkan_shader(xgpu_vulkan_post_programs[XGPU_VULKAN_POST_RESOLVE_LIGHT].words,
			xgpu_vulkan_post_programs[XGPU_VULKAN_POST_RESOLVE_LIGHT].count);
	if (!vk.clear_vertex || !vk.resolve_pixel)
		return 0;
	memset(description, 0, sizeof(*description));
	description->vertex_shader = vk.clear_vertex;
	description->pixel_shader = vk.resolve_pixel;
	description->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	description->color_mask = XGPU_VULKAN_CLEAR_CHANNELS;
	description->color_format = about->format;
	description->depth_format = depth ? XGPU_VULKAN_FORMAT_D24S8 : XGPU_VULKAN_FORMAT_NONE;
	description->samples = about->samples;
	description->color_read = 1;
	description->motion_format = motion_format;
	return 1;
}

/* the pipelines of a multisampled colour's resolve in light, queued as it
is made (with the depth beside it and alone), so that no frame waits for
them */
static void resolve_light_prepare(const struct xgpu_vulkan_image *multisampled)
{
	struct xgpu_vulkan_pipeline_description description;
	int depth;

	for (depth = 0; depth < 2; depth++)
	{
		if (resolve_light_description(multisampled, depth, 0, &description))
			(void)xgpu_vulkan_pipeline_prepare(&description);
	}
}

/* a multisampled colour's samples made the mean of each pixel's light,
in the pass drawing into it where it is bound (its depth and motion
beside it), else in one of its own; the targets bound before are bound
after. 0 if it was not drawn (none of its pipeline) */
static int resolve_in_light(struct xgpu_vulkan_image *multisampled)
{
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth;
	uint32_t layer = vk.layer, views = vk.views;
	int bound = vk.color == multisampled && !vk.layer && vk.views == 1;
	struct xgpu_vulkan_pipeline_description description;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	float *uniforms;
	int counting, index;

	if (!resolve_light_description(multisampled, bound && vk.depth, 0, &description))
		return 0;
	/* (in the pass drawing into it: its extra attachments, the motion
	first) */
	if (bound)
		extra_formats_bound(&description);
	/* (the pipeline and its uniforms first, as uploading may submit the
	recording, and end a pass) */
	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(&description);
	uniforms = draw.pipeline ? xgpu_vulkan_upload(CLEAR_UNIFORMS_RANGE, 256, &draw.uniforms) : NULL;
	if (!uniforms)
		return 0;
	/* (its metrics' x the samples) */
	memset(uniforms, 0, 8 * sizeof(float));
	uniforms[0] = (float)multisampled->description.samples;
	draw.constants = draw.uniforms;
	for (index = 0; index < 4; index++)
		draw.textures[index].kind = XGPU_VULKAN_IMAGE_2D;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[2] = dynamic.scissor[2] = (int32_t)multisampled->description.width;
	dynamic.viewport[3] = dynamic.scissor[3] = (int32_t)multisampled->description.height;
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.reads_color = 1;
	if (!bound)
		xgpu_vulkan_set_target_views(multisampled, NULL, 0, 1);
	/* (counted by no visibility test) */
	counting = vk.test_query_open;
	test_query_end();
	xgpu_vulkan_draw(&draw);
	if (counting && vk.pass_active)
		test_query_begin();
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	return 1;
}

/* ---------- draws */

static VkDescriptorPool descriptor_pool_get(void)
{
	struct slot *slot = vk.slot;

	if (slot->descriptor_pool_used >= slot->descriptor_pool_count)
	{
		VkDescriptorPoolSize sizes[5];
		VkDescriptorPoolCreateInfo info;
		VkDescriptorPool *grown = realloc(slot->descriptor_pools, (slot->descriptor_pool_count + 1) * sizeof(*grown));

		if (!grown)
			return VK_NULL_HANDLE;
		slot->descriptor_pools = grown;
		/* (the most a set has: the occlusion's, the field's atlas and
		table, the static scenery's pages, the vehicles' fields' atlas,
		the occlusion found once a pixel and the dynamic lights' shadows) */
		sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		sizes[0].descriptorCount = SETS_A_POOL * XGPU_VULKAN_TEXTURES;
		/* (display.hdr's input sets, where draws can read their colour
		attachment) */
		sizes[2].type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
		sizes[2].descriptorCount = SETS_A_POOL;
		/* (and, interlocked, as a storage image) */
		sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		sizes[3].descriptorCount = SETS_A_POOL;
		/* (display.ambient_occlusion "world"'s block, in the occlusion's
		sets) */
		sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		sizes[1].descriptorCount = SETS_A_POOL;
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		info.maxSets = SETS_A_POOL;
		info.poolSizeCount = vk.capabilities.color_read ? (vk.capabilities.pixel_interlock ? 4 : 3) : 2;
		/* (display.ambient_occlusion "ray_traced"'s scene and its twin, in
		the occlusion's sets, where the device has ray queries) */
		if (vk.capabilities.ray_queries)
		{
			sizes[info.poolSizeCount].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			sizes[info.poolSizeCount].descriptorCount = SETS_A_POOL * 2u;
			info.poolSizeCount++;
		}
		info.pPoolSizes = sizes;
		if (!check(vkCreateDescriptorPool(vk.device, &info, NULL, &slot->descriptor_pools[slot->descriptor_pool_count]),
			"vkCreateDescriptorPool"))
			return VK_NULL_HANDLE;
		slot->descriptor_pool_count++;
	}
	return slot->descriptor_pools[slot->descriptor_pool_used];
}

/* a set of a layout from the slot's pools (good until they are reset, as
the slot is used again), or VK_NULL_HANDLE */
static VkDescriptorSet set_allocate(VkDescriptorSetLayout layout)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorSet set = VK_NULL_HANDLE;

	for (;;)
	{
		VkDescriptorPool pool = descriptor_pool_get();
		VkResult result;

		if (!pool)
			return VK_NULL_HANDLE;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocate.descriptorPool = pool;
		allocate.descriptorSetCount = 1;
		allocate.pSetLayouts = &layout;
		result = vkAllocateDescriptorSets(vk.device, &allocate, &set);
		if (result == VK_SUCCESS)
		{
			if (vk.slot->descriptor_pool_dirty <= vk.slot->descriptor_pool_used)
				vk.slot->descriptor_pool_dirty = vk.slot->descriptor_pool_used + 1;
			return set;
		}
		if (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)
		{
			check(result, "vkAllocateDescriptorSets");
			return VK_NULL_HANDLE;
		}
		vk.slot->descriptor_pool_used++;
	}
}

/* display.hdr: the input set of the colour attachment bound (the pass
begun), as a draw that reads it binds it: the last one, where it is of the
same view and submission, else one written now */
static VkDescriptorSet input_set(void)
{
	VkDescriptorImageInfo image;
	VkWriteDescriptorSet write;
	VkImageView view = vk.color ? attachment_view(vk.color, vk.layer, vk.views) : VK_NULL_HANDLE;

	if (!view || !vk.input_layout)
		return VK_NULL_HANDLE;
	if (vk.input_set && vk.input_view == view && vk.input_serial == vk.serial)
		return vk.input_set;
	vk.input_set = set_allocate(vk.input_layout);
	if (!vk.input_set)
		return VK_NULL_HANDLE;
	vk.input_view = view;
	vk.input_serial = vk.serial;
	memset(&image, 0, sizeof(image));
	image.imageView = view;
	image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = vk.input_set;
	write.dstBinding = 0;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
	write.pImageInfo = &image;
	vkUpdateDescriptorSets(vk.device, 1, &write, 0, NULL);
	/* (the interlocked draws': the same view as a storage image,
	XGPU_SPIRV_BINDING_STORE, of the half floats' targets, which alone are
	storage images: xgpu_vulkan_image_create; another's, a multisampled
	colour's resolve in light, reads its input alone) */
	if (vk.capabilities.pixel_interlock && vk.color->format == VK_FORMAT_R16G16B16A16_SFLOAT)
	{
		write.dstBinding = XGPU_VULKAN_BINDING_STORE;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		vkUpdateDescriptorSets(vk.device, 1, &write, 0, NULL);
	}
	return vk.input_set;
}

/* the occlusion set's bindings (XGPU_VULKAN_SET_OCCLUSION): its images and
block (OCCLUSION_IMAGES: the twelve, then lt2's light's readers' images), and
where the device has ray queries the scene and its twin, every object
triangle a candidate (the last two) */
#define OCCLUSION_IMAGES (13 + XGPU_VULKAN_LT2_READS)
#define OCCLUSION_BINDINGS (OCCLUSION_IMAGES + 2)

/* display.ambient_occlusion "world"'s set, as a draw that lights by the
occlusion binds it: the last one, where it is of the same field and
submission, else one written now */
static VkDescriptorSet occlusion_set(void)
{
	VkDescriptorImageInfo field_image, table_image, scenery_image, objects_image, pixels_image, shadows_image, bounce_image;
	VkDescriptorImageInfo lt_table_image, lt_grid_image, lt_glass_image, lt_sky_image, lt2_read_images[XGPU_VULKAN_LT2_READS];
	VkDescriptorBufferInfo block, pt_cubes_info;
	VkWriteDescriptorSet writes[OCCLUSION_BINDINGS];
	VkWriteDescriptorSetAccelerationStructureKHR scene_write, candidates_write;
	VkAccelerationStructureKHR scene = VK_NULL_HANDLE, candidates = VK_NULL_HANDLE;
	struct xgpu_vulkan_image *field = xgpu_vulkan_world_ao_field_image();
	struct xgpu_vulkan_image *table = xgpu_vulkan_world_ao_table_image();
	struct xgpu_vulkan_image *scenery = xgpu_vulkan_world_ao_scenery_image();
	struct xgpu_vulkan_image *objects = xgpu_vulkan_world_ao_objects_image();
	struct xgpu_vulkan_image *pixels = xgpu_vulkan_world_ao_pixels_image();
	struct xgpu_vulkan_image *shadows = vk.light_shadows ? vk.light_shadows : vk.light_shadows_stand_in;
	struct xgpu_vulkan_image *bounce = vk.rt_bounce ? vk.rt_bounce : vk.rt_bounce_stand_in;
	/* (the forward receivers' light table: the empty table, never another
	image read as one: lt2's light, the bounced light's image here before, was
	decoded as light rows by them) */
	struct xgpu_vulkan_image *lt_table = vk.lt_table_stand_in;
	struct xgpu_vulkan_image *lt_grid = vk.lt_grid && vk.lt_grid->sampled ? vk.lt_grid : vk.rt_bounce_stand_in;
	struct xgpu_vulkan_image *lt_glass = vk.lt_glass && vk.lt_glass->sampled ? vk.lt_glass : vk.rt_bounce_stand_in;
	struct xgpu_vulkan_image *lt_sky = vk.lt_sky && vk.lt_sky->sampled ? vk.lt_sky : vk.rt_bounce_stand_in;
	uint64_t serial = vk.serial;
	int index;

	if (!field || !field->sampled || !table || !table->sampled || !scenery || !scenery->sampled ||
		!objects || !objects->sampled || !pixels || !pixels->sampled || !shadows || !shadows->sampled ||
		!bounce || !bounce->sampled || !lt_table || !lt_table->sampled || !lt_grid || !lt_grid->sampled || !lt_glass || !lt_glass->sampled ||
		!lt_sky || !lt_sky->sampled || !vk.occlusion_layout)
		return VK_NULL_HANDLE;
	/* (display.ambient_occlusion "world"'s block in this submission's ring) */
	if (!xgpu_vulkan_world_ao_block(serial, &block))
		return VK_NULL_HANDLE;
	/* (display.ambient_occlusion "ray_traced"'s scene, where the device has
	ray queries: the latest built, or an empty one) */
	if (vk.capabilities.ray_queries)
	{
		scene = xgpu_vulkan_rt_scene();
		candidates = xgpu_vulkan_rt_scene_candidates();
		if (!scene || !candidates)
			return VK_NULL_HANDLE;
	}
	field->used = vk.serial;
	table->used = vk.serial;
	scenery->used = vk.serial;
	objects->used = vk.serial;
	pixels->used = vk.serial;
	shadows->used = vk.serial;
	bounce->used = vk.serial;
	lt_table->used = vk.serial;
	lt_grid->used = vk.serial;
	lt_glass->used = vk.serial;
	lt_sky->used = vk.serial;
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		struct xgpu_vulkan_image *read = vk.lt2_read[index] && vk.lt2_read[index]->sampled ? vk.lt2_read[index] :
			vk.rt_bounce_stand_in;

		read->used = vk.serial;
	}
	if (vk.occlusion_set && vk.occlusion_serial == vk.serial && vk.occlusion_world_number == xgpu_vulkan_world_ao_number())
		return vk.occlusion_set;
	vk.occlusion_set = set_allocate(vk.occlusion_layout);
	if (!vk.occlusion_set)
		return VK_NULL_HANDLE;
	vk.occlusion_serial = vk.serial;
	vk.occlusion_world_number = xgpu_vulkan_world_ao_number();
	memset(&field_image, 0, sizeof(field_image));
	field_image.sampler = xgpu_vulkan_world_ao_sampler();
	field_image.imageView = field->sampled;
	field_image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	table_image = field_image;
	table_image.imageView = table->sampled;
	scenery_image = field_image;
	scenery_image.imageView = scenery->sampled;
	objects_image = field_image;
	objects_image.imageView = objects->sampled;
	pixels_image = field_image;
	pixels_image.imageView = pixels->sampled;
	shadows_image = field_image;
	shadows_image.imageView = shadows->sampled;
	bounce_image = field_image;
	bounce_image.imageView = bounce->sampled;
	lt_table_image = field_image;
	lt_table_image.imageView = lt_table->sampled;
	lt_grid_image = field_image;
	lt_grid_image.imageView = lt_grid->sampled;
	lt_glass_image = field_image;
	lt_glass_image.imageView = lt_glass->sampled;
	lt_sky_image = field_image;
	lt_sky_image.imageView = lt_sky->sampled;
	{
		/* (lt2's readers' images with a nearest sampler: lt/lt2_light_read.glsl
		only fetches them, and some are integer images (the pre-pass's inputs
		and guides, RGBA32_UINT), which a linear sampler may not name:
		VUID-vkCmdDraw-magFilter-04553) */
		struct xgpu_vulkan_sampler_description point;
		VkSampler nearest;

		memset(&point, 0, sizeof(point));
		point.minify = point.magnify = XGPU_VULKAN_FILTER_POINT;
		point.mip = XGPU_VULKAN_MIP_NONE;
		point.address[0] = point.address[1] = point.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		point.anisotropy = 1;
		nearest = xgpu_vulkan_sampler(&point);
		for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
		{
			struct xgpu_vulkan_image *read = vk.lt2_read[index] && vk.lt2_read[index]->sampled ? vk.lt2_read[index] :
				vk.rt_bounce_stand_in;

			lt2_read_images[index] = field_image;
			lt2_read_images[index].imageView = read->sampled;
			if (nearest)
				lt2_read_images[index].sampler = nearest;
		}
	}
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < OCCLUSION_IMAGES; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = vk.occlusion_set;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	}
	writes[0].dstBinding = XGPU_VULKAN_BINDING_WORLD_SDF;
	writes[0].pImageInfo = &field_image;
	writes[1].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	writes[1].pBufferInfo = &block;
	writes[2].dstBinding = XGPU_VULKAN_BINDING_WORLD_SDF_TABLE;
	writes[2].pImageInfo = &table_image;
	writes[3].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_SCENERY;
	writes[3].pImageInfo = &scenery_image;
	writes[4].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS;
	writes[4].pImageInfo = &objects_image;
	writes[5].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_PIXELS;
	writes[5].pImageInfo = &pixels_image;
	writes[6].dstBinding = XGPU_VULKAN_BINDING_LIGHT_SHADOWS;
	writes[6].pImageInfo = &shadows_image;
	writes[7].dstBinding = XGPU_VULKAN_BINDING_RT_BOUNCE;
	writes[7].pImageInfo = &bounce_image;
	writes[8].dstBinding = XGPU_VULKAN_BINDING_LT_TABLE;
	writes[8].pImageInfo = &lt_table_image;
	writes[9].dstBinding = XGPU_VULKAN_BINDING_LT_GRID;
	writes[9].pImageInfo = &lt_grid_image;
	writes[10].dstBinding = XGPU_VULKAN_BINDING_LT_GLASS;
	writes[10].pImageInfo = &lt_glass_image;
	writes[11].dstBinding = XGPU_VULKAN_BINDING_LT_SKY;
	writes[11].pImageInfo = &lt_sky_image;
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		writes[12 + index].dstBinding = XGPU_VULKAN_BINDING_LT2_READ + (uint32_t)index;
		writes[12 + index].pImageInfo = &lt2_read_images[index];
	}
	{
		struct xgpu_vulkan_buffer *cubes = vk.pt_cubes ? vk.pt_cubes : vk.pt_cubes_stand_in;

		memset(&pt_cubes_info, 0, sizeof(pt_cubes_info));
		pt_cubes_info.buffer = cubes ? cubes->buffer : VK_NULL_HANDLE;
		pt_cubes_info.offset = 0;
		pt_cubes_info.range = VK_WHOLE_SIZE;
		writes[12 + XGPU_VULKAN_LT2_READS].dstBinding = XGPU_VULKAN_BINDING_PT_CUBES;
		writes[12 + XGPU_VULKAN_LT2_READS].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[12 + XGPU_VULKAN_LT2_READS].pBufferInfo = &pt_cubes_info;
	}
	if (scene)
	{
		memset(&scene_write, 0, sizeof(scene_write));
		scene_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		scene_write.accelerationStructureCount = 1;
		scene_write.pAccelerationStructures = &scene;
		writes[OCCLUSION_IMAGES].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[OCCLUSION_IMAGES].pNext = &scene_write;
		writes[OCCLUSION_IMAGES].dstSet = vk.occlusion_set;
		writes[OCCLUSION_IMAGES].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE;
		writes[OCCLUSION_IMAGES].descriptorCount = 1;
		writes[OCCLUSION_IMAGES].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		candidates_write = scene_write;
		candidates_write.pAccelerationStructures = &candidates;
		writes[OCCLUSION_IMAGES + 1] = writes[OCCLUSION_IMAGES];
		writes[OCCLUSION_IMAGES + 1].pNext = &candidates_write;
		writes[OCCLUSION_IMAGES + 1].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE_CANDIDATES;
	}
	vkUpdateDescriptorSets(vk.device, scene ? OCCLUSION_BINDINGS : OCCLUSION_BINDINGS - 2, writes, 0, NULL);
	return vk.occlusion_set;
}

/* display.shadows "ray_traced": the dynamic lights' shadows' mask the
occlusion's sets name from now on (xgpu_vulkan_light_shadows.c; NULL: the
stand-in, every light seen whole) */
void xgpu_vulkan_light_shadows_set(struct xgpu_vulkan_image *image)
{
	if (vk.light_shadows == image)
		return;
	vk.light_shadows = image;
	xgpu_vulkan_world_ao_touch();
}

int xgpu_vulkan_light_shadows_bound(const struct xgpu_vulkan_image *image)
{
	return image && vk.light_shadows == image;
}

/* display.rt_bounce: the bounced light the occlusion's sets name from now
on (xgpu_vulkan_gi.c; NULL: the stand-in, none) */
void xgpu_vulkan_rt_bounce_set(struct xgpu_vulkan_image *image)
{
	if (vk.rt_bounce == image)
		return;
	vk.rt_bounce = image;
	xgpu_vulkan_world_ao_touch();
}

int xgpu_vulkan_rt_bounce_bound(const struct xgpu_vulkan_image *image)
{
	return image && vk.rt_bounce == image;
}

/* the light the surfaces read now (NULL none: xgpu_vulkan_rt_bounce_set's) */
struct xgpu_vulkan_image *xgpu_vulkan_rt_bounce_image(void)
{
	return vk.rt_bounce;
}

void xgpu_vulkan_lt_grid_set(struct xgpu_vulkan_image *image)
{
	if (vk.lt_grid == image)
		return;
	vk.lt_grid = image;
	xgpu_vulkan_world_ao_touch();
}

void xgpu_vulkan_lt_glass_set(struct xgpu_vulkan_image *image)
{
	if (vk.lt_glass == image)
		return;
	vk.lt_glass = image;
	xgpu_vulkan_world_ao_touch();
}

void xgpu_vulkan_lt2_read_set(struct xgpu_vulkan_image *const images[XGPU_VULKAN_LT2_READS])
{
	int index, changed = 0;

	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		struct xgpu_vulkan_image *image = images ? images[index] : NULL;

		changed |= vk.lt2_read[index] != image;
		vk.lt2_read[index] = image;
	}
	if (changed)
		xgpu_vulkan_world_ao_touch();
}

void xgpu_vulkan_lt_sky_set(struct xgpu_vulkan_image *image)
{
	if (vk.lt_sky == image)
		return;
	vk.lt_sky = image;
	xgpu_vulkan_world_ao_touch();
}

int xgpu_vulkan_lt_grid_bound(const struct xgpu_vulkan_image *image)
{
	return image && vk.lt_grid == image;
}


void xgpu_vulkan_pt_cubes_set(struct xgpu_vulkan_buffer *buffer)
{
	if (vk.pt_cubes == buffer)
		return;
	vk.pt_cubes = buffer;
	xgpu_vulkan_world_ao_touch();
}

static int pt_cubes_stand_in_make(void)
{
	static const uint32_t zeros[2 * XGPU_VULKAN_RT_GELS];

	vk.pt_cubes_stand_in = xgpu_vulkan_buffer_create(sizeof(zeros));
	if (!vk.pt_cubes_stand_in)
		return 0;
	xgpu_vulkan_buffer_write(vk.pt_cubes_stand_in, 0, zeros, (uint32_t)sizeof(zeros), 1);
	return 1;
}

static int rt_bounce_stand_in_make(void)
{
	static const unsigned char none[4] = { 0, 0, 0, 0 };
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = description.height = description.depth_or_layers = description.levels = 1;
	vk.rt_bounce_stand_in = xgpu_vulkan_image_create(&description);
	if (!vk.rt_bounce_stand_in)
		return 0;
	xgpu_vulkan_image_upload(vk.rt_bounce_stand_in, 0, 0, 0, 0, 0, 1, 1, 1, none, 4, 4);
	return 1;
}

/* the light table where the pass gives none (xgpu_vulkan.h's
XGPU_VULKAN_BINDING_LT_TABLE): one row (the table's height, its rows to the
forward receivers) of XGPU_VULKAN_LT_KIND_CLASSIC, a light the pass does not
light. So a forward receiver reads no light of the pass's: no row past it
(the suns', the flashlight's, the lamps' rows are past the height), and the
block's first light, the one row, is the classic sum's as every other
light is; its lights are the game's dynamic lights' classic sum (diffuse
where the light grid has no light, and the highlights) and the light
grid's (lt2's light in the air with lt2, xgpu_vulkan_lt2_lights.c) */
static int lt_table_stand_in_make(void)
{
	float row[XGPU_VULKAN_LT_TABLE_TEXELS][4];
	struct xgpu_vulkan_image_description description;
	int texel;

	memset(row, 0, sizeof(row));
	for (texel = 0; texel < XGPU_VULKAN_LT_TABLE_TEXELS; texel++)
		row[texel][3] = (float)XGPU_VULKAN_LT_KIND_CLASSIC;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32F;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = XGPU_VULKAN_LT_TABLE_TEXELS;
	description.height = description.depth_or_layers = description.levels = 1;
	vk.lt_table_stand_in = xgpu_vulkan_image_create(&description);
	if (!vk.lt_table_stand_in)
		return 0;
	xgpu_vulkan_image_upload(vk.lt_table_stand_in, 0, 0, 0, 0, 0, XGPU_VULKAN_LT_TABLE_TEXELS, 1, 1, row,
		sizeof(row), sizeof(row));
	return 1;
}

static int light_shadows_stand_in_make(void)
{
	static const unsigned char seen[4] = { 255, 255, 255, 255 };
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = description.height = description.depth_or_layers = description.levels = 1;
	vk.light_shadows_stand_in = xgpu_vulkan_image_create(&description);
	if (!vk.light_shadows_stand_in)
		return 0;
	xgpu_vulkan_image_upload(vk.light_shadows_stand_in, 0, 0, 0, 0, 0, 1, 1, 1, seen, 4, 4);
	return 1;
}

/* a kept set with these textures, or NULL */
static struct texture_set_entry *texture_set_find(const struct texture_set_key *key, uint32_t bucket)
{
	uint32_t index;

	for (index = vk.texture_set_buckets[bucket]; index; index = vk.texture_sets[index - 1].next)
	{
		if (!memcmp(&vk.texture_sets[index - 1].key, key, sizeof(*key)))
			return &vk.texture_sets[index - 1];
	}
	return NULL;
}

/* the kept set pool, made the first time */
static int texture_set_pool(void)
{
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo info;

	if (vk.texture_set_pool)
		return 1;
	vk.texture_sets = calloc(TEXTURE_SETS_KEPT, sizeof(*vk.texture_sets));
	if (!vk.texture_sets)
		return 0;
	size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = TEXTURE_SETS_KEPT * XGPU_VULKAN_TEXTURES;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	info.maxSets = TEXTURE_SETS_KEPT;
	info.poolSizeCount = 1;
	info.pPoolSizes = &size;
	if (!check(vkCreateDescriptorPool(vk.device, &info, NULL, &vk.texture_set_pool), "vkCreateDescriptorPool"))
	{
		free(vk.texture_sets);
		vk.texture_sets = NULL;
		vk.texture_set_pool = VK_NULL_HANDLE;
		return 0;
	}
	return 1;
}

/* a kept set to write these textures to, in their bucket: a new one while
there are fewer than TEXTURE_SETS_KEPT, else the one the GPU finished with
longest ago that is found first after the last taken; NULL if none can be
(every one is read by work the GPU has not done) */
static struct texture_set_entry *texture_set_take(const struct texture_set_key *key, uint32_t bucket)
{
	struct texture_set_entry *entry = NULL;
	uint32_t looked, *link;

	if (!texture_set_pool())
		return NULL;
	if (vk.texture_set_count < TEXTURE_SETS_KEPT)
	{
		VkDescriptorSetAllocateInfo allocate;
		VkDescriptorSet set = VK_NULL_HANDLE;

		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocate.descriptorPool = vk.texture_set_pool;
		allocate.descriptorSetCount = 1;
		allocate.pSetLayouts = &vk.texture_layout;
		if (!check(vkAllocateDescriptorSets(vk.device, &allocate, &set), "vkAllocateDescriptorSets"))
			return NULL;
		entry = &vk.texture_sets[vk.texture_set_count++];
		entry->set = set;
	}
	else
	{
		/* (the work done is asked again once, if the first look finds
		none) */
		uint64_t completed = vk.completed;

		for (looked = 0; looked < 2 * TEXTURE_SETS_KEPT && !entry; looked++)
		{
			struct texture_set_entry *candidate = &vk.texture_sets[vk.texture_set_hand];

			vk.texture_set_hand = (vk.texture_set_hand + 1) % TEXTURE_SETS_KEPT;
			if (looked == TEXTURE_SETS_KEPT)
				completed = completed_serial();
			if (candidate->used <= completed && candidate->used < vk.serial)
				entry = candidate;
		}
		if (!entry)
			return NULL;
		/* (out of its bucket) */
		for (link = &vk.texture_set_buckets[entry->bucket]; *link; link = &vk.texture_sets[*link - 1].next)
		{
			if (&vk.texture_sets[*link - 1] == entry)
			{
				*link = entry->next;
				break;
			}
		}
	}
	/* (copied as bytes, its padding too: texture_set_find compares them
	all; a structure's assignment need not copy padding) */
	memcpy(&entry->key, key, sizeof(entry->key));
	entry->bucket = bucket;
	entry->next = vk.texture_set_buckets[bucket];
	vk.texture_set_buckets[bucket] = (uint32_t)(entry - vk.texture_sets) + 1;
	return entry;
}

/* (the stages' images: their views and samplers, and what this submission
uses for a descriptor set or a pushed set) */
static int texture_images(const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES],
	VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES])
{
	struct xgpu_vulkan_image *sampled[XGPU_VULKAN_TEXTURES];
	int stage;

	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		const struct xgpu_vulkan_texture *texture = &textures[stage];
		struct xgpu_vulkan_image *image = texture->image && texture->image->sampled ? texture->image :
			vk.stand_ins[texture->kind & 3];

		images[stage].sampler = texture->sampler ? texture->sampler : vk.stand_in_sampler;
		images[stage].imageView = image->sampled;
		if (texture->kind == XGPU_VULKAN_IMAGE_2D && image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY)
		{
			if (!image->sampled_2d)
				image->sampled_2d = view_make(image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 1);
			if (!image->sampled_2d)
				return 0;
			images[stage].imageView = image->sampled_2d;
		}
		/* (a depth/stencil image's stencil, read as unsigned integers: its
		own image or none, never a stand-in, whose texels are not) */
		if (texture->kind == XGPU_VULKAN_IMAGE_2D_STENCIL)
		{
			if (image != texture->image || !(image->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ||
				image->description.type != XGPU_VULKAN_IMAGE_2D)
				return 0;
			if (!image->sampled_stencil)
				image->sampled_stencil = view_make(image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, VIEW_STENCIL);
			if (!image->sampled_stencil)
				return 0;
			images[stage].imageView = image->sampled_stencil;
		}
		images[stage].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		sampled[stage] = image;
	}
	/* (its images used by this submission: destroyed after it) */
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
		sampled[stage]->used = vk.serial;
	return 1;
}

/* the descriptor set of the stages' textures: the last draw's, one kept
with the same views and samplers (the game's draws come back to the same
few, frame after frame), or one written now */
static VkDescriptorSet texture_set(const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES])
{
	VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES];
	VkWriteDescriptorSet writes[XGPU_VULKAN_TEXTURES];
	VkDescriptorSet set = VK_NULL_HANDLE;
	struct texture_set_key key;
	struct texture_set_entry *entry;
	uint32_t bucket;
	int stage;

	if (vk.last_texture_valid && !memcmp(vk.last_textures, textures, sizeof(vk.last_textures)))
		return vk.last_texture_set;
	if (!texture_images(textures, images))
		return VK_NULL_HANDLE;
	memset(&key, 0, sizeof(key));
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		key.views[stage] = images[stage].imageView;
		key.samplers[stage] = images[stage].sampler;
		key.numbers[stage] = (textures[stage].image && textures[stage].image->sampled ? textures[stage].image :
			vk.stand_ins[textures[stage].kind & 3])->number;
	}
	bucket = (uint32_t)(bytes_hash64(&key, sizeof(key)) % TEXTURE_SET_BUCKETS);
	entry = texture_set_find(&key, bucket);
	if (entry)
	{
		entry->used = vk.serial;
		memcpy(vk.last_textures, textures, sizeof(vk.last_textures));
		vk.last_texture_set = entry->set;
		vk.last_texture_valid = 1;
		vk.statistics.texture_sets_reused++;
		return entry->set;
	}
	/* (a kept one, else one of the slot's pools, good for this submission
	alone) */
	entry = texture_set_take(&key, bucket);
	if (entry)
	{
		entry->used = vk.serial;
		set = entry->set;
	}
	else
	{
		set = set_allocate(vk.texture_layout);
	}
	if (!set)
		return VK_NULL_HANDLE;
	memset(writes, 0, sizeof(writes));
	/* One write per binding: PowerVR's Android driver does not reliably
	advance across bindings when one write contains all four descriptors. */
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		writes[stage].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[stage].dstSet = set;
		writes[stage].dstBinding = stage;
		writes[stage].descriptorCount = 1;
		writes[stage].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[stage].pImageInfo = &images[stage];
	}
	vkUpdateDescriptorSets(vk.device, XGPU_VULKAN_TEXTURES, writes, 0, NULL);
	memcpy(vk.last_textures, textures, sizeof(vk.last_textures));
	vk.last_texture_set = set;
	vk.last_texture_valid = 1;
	vk.statistics.texture_sets_written++;
	return set;
}

/* (the stages' textures pushed into this command buffer, unless its previous
draw pushed the same ones) */
static int texture_push(VkCommandBuffer commands, const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES])
{
	VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES];
	VkWriteDescriptorSet writes[XGPU_VULKAN_TEXTURES];
	int stage;

	if (vk.pushed_textures_valid && !memcmp(vk.pushed_textures, textures, sizeof(vk.pushed_textures)))
		return 1;
	if (!texture_images(textures, images))
		return 0;
	memset(writes, 0, sizeof(writes));
	/* (one write per binding: PowerVR does not reliably advance over a
	multi-binding write, as texture_set) */
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		writes[stage].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[stage].dstBinding = (uint32_t)stage;
		writes[stage].descriptorCount = 1;
		writes[stage].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[stage].pImageInfo = &images[stage];
	}
	vkCmdPushDescriptorSetKHR(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout, 1, XGPU_VULKAN_TEXTURES, writes);
	memcpy(vk.pushed_textures, textures, sizeof(vk.pushed_textures));
	vk.pushed_textures_valid = 1;
	return 1;
}

static VkPrimitiveTopology topology_of(uint8_t topology)
{
	switch (topology)
	{
	case XGPU_VULKAN_TOPOLOGY_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
	case XGPU_VULKAN_TOPOLOGY_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
	case XGPU_VULKAN_TOPOLOGY_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
	case XGPU_VULKAN_TOPOLOGY_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	case XGPU_VULKAN_TOPOLOGY_TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
	default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	}
}

/* ---------- the replay's ID buffer (xgpu_vulkan_inspect_*)

Each draw of a frame's into the target it presents (its image, or its
multisampled image) between the stream's handing it on and its end
(xgpu_vulkan_inspect_next) is drawn in a pass of its own: before it the
target is copied (a multisampled one resolved), after it the copy is
compared with the target (resolved again) by xgpu_vulkan_inspect_shader.c's
pass, which puts the draw's number on top of the stacks of the pixels it
changed. The ID image is a 2D array of R32_UINT, a layer for each place
of the stacks. The work is the main command buffer's, in order with the
draws (outside their passes: the pass breaks here are the replay's alone,
and the stores between them are kept). */

extern const uint32_t xgpu_vulkan_inspect_shader[];
extern const size_t xgpu_vulkan_inspect_shader_size;

#define INSPECT_SETS 64

static struct
{
	/* a frame's (begin to end); the next draw's number (armed: the
	stream's draw being handed on), and its target's images */
	int active, armed, failed, cleared;
	uint32_t depth, number;
	struct xgpu_vulkan_image *image, *multisampled;
	/* the pass: made once */
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkDescriptorPool pool;
	VkSampler sampler;
	/* the target's copies (before, and after: a multisampled one's
	resolve) and the ID image, of its size and format */
	struct xgpu_vulkan_image *before, *after;
	VkImage ids;
	struct allocation ids_memory;
	VkImageView ids_view;
	uint32_t width, height, layers;
	uint8_t format;
	/* the sets written, by the image compared after (its number) */
	struct
	{
		uint64_t number;
		VkDescriptorSet set;
	} sets[INSPECT_SETS];
	uint32_t set_count;
} inspect;

static int inspect_pass_make(void)
{
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout_info;
	VkShaderModuleCreateInfo module_info;
	VkShaderModule module;
	VkComputePipelineCreateInfo pipeline_info;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool_info;
	struct xgpu_vulkan_sampler_description sampler;
	int index;

	if (inspect.pipeline)
		return 1;
	memset(bindings, 0, sizeof(bindings));
	for (index = 0; index < 3; index++)
	{
		bindings[index].binding = (uint32_t)index;
		bindings[index].descriptorType = index < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
			VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		bindings[index].descriptorCount = 1;
		bindings[index].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 3;
	set_info.pBindings = bindings;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &set_info, NULL, &inspect.set_layout),
		"vkCreateDescriptorSetLayout (inspect)"))
		return 0;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.size = 24;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &inspect.set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push;
	if (!check(vkCreatePipelineLayout(vk.device, &layout_info, NULL, &inspect.layout), "vkCreatePipelineLayout (inspect)"))
		return 0;
	memset(&module_info, 0, sizeof(module_info));
	module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module_info.codeSize = xgpu_vulkan_inspect_shader_size;
	module_info.pCode = xgpu_vulkan_inspect_shader;
	if (!check(vkCreateShaderModule(vk.device, &module_info, NULL, &module), "vkCreateShaderModule (inspect)"))
		return 0;
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline_info.stage.module = module;
	pipeline_info.stage.pName = "main";
	pipeline_info.layout = inspect.layout;
	/* (the module is kept: a pass made once) */
	{
		VkResult inspect_result;

		pipeline_cache_rdlock();
		inspect_result = vkCreateComputePipelines(vk.device, vk.pipeline_cache, 1, &pipeline_info, NULL, &inspect.pipeline);
		pipeline_cache_rdunlock();
		if (!check(inspect_result, "vkCreateComputePipelines (inspect)"))
			return 0;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[0].descriptorCount = INSPECT_SETS * 2;
	sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	sizes[1].descriptorCount = INSPECT_SETS;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = INSPECT_SETS;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = sizes;
	if (!check(vkCreateDescriptorPool(vk.device, &pool_info, NULL, &inspect.pool), "vkCreateDescriptorPool (inspect)"))
		return 0;
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.anisotropy = 1;
	inspect.sampler = xgpu_vulkan_sampler(&sampler);
	return inspect.sampler != VK_NULL_HANDLE;
}

/* the copies and the ID image, of the image's size and format (made again
for another: the GPU waited for first) */
static int inspect_images_make(const struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image_description description;
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;

	if (inspect.before && inspect.width == image->description.width && inspect.height == image->description.height &&
		inspect.format == image->description.format && inspect.layers == inspect.depth)
		return 1;
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	if (inspect.before)
		xgpu_vulkan_image_destroy(inspect.before);
	if (inspect.after)
		xgpu_vulkan_image_destroy(inspect.after);
	inspect.before = inspect.after = NULL;
	if (inspect.ids_view)
		vkDestroyImageView(vk.device, inspect.ids_view, NULL);
	if (inspect.ids)
	{
		vkDestroyImage(vk.device, inspect.ids, NULL);
		memory_release(&inspect.ids_memory);
	}
	inspect.ids = VK_NULL_HANDLE;
	inspect.ids_view = VK_NULL_HANDLE;
	vkResetDescriptorPool(vk.device, inspect.pool, 0);
	inspect.set_count = 0;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = image->description.format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = image->description.width;
	description.height = image->description.height;
	description.depth_or_layers = 1;
	description.levels = 1;
	inspect.before = xgpu_vulkan_image_create(&description);
	inspect.after = xgpu_vulkan_image_create(&description);
	if (!inspect.before || !inspect.after)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = VK_FORMAT_R32_UINT;
	info.extent.width = description.width;
	info.extent.height = description.height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = inspect.depth;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (!check(vkCreateImage(vk.device, &info, NULL, &inspect.ids), "vkCreateImage (inspect)"))
	{
		inspect.ids = VK_NULL_HANDLE;
		return 0;
	}
	vkGetImageMemoryRequirements(vk.device, inspect.ids, &requirements);
	if (!memory_for(&requirements, &inspect.ids_memory) ||
		!check(vkBindImageMemory(vk.device, inspect.ids, inspect.ids_memory.memory, inspect.ids_memory.offset),
			"vkBindImageMemory (inspect)"))
		return 0;
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = inspect.ids;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	view.format = VK_FORMAT_R32_UINT;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = inspect.depth;
	if (!check(vkCreateImageView(vk.device, &view, NULL, &inspect.ids_view), "vkCreateImageView (inspect)"))
		return 0;
	{
		VkCommandBuffer commands = early_commands();
		VkImageMemoryBarrier transition;

		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = inspect.ids;
		transition.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		transition.subresourceRange.levelCount = 1;
		transition.subresourceRange.layerCount = inspect.depth;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
			NULL, 1, &transition);
	}
	inspect.width = description.width;
	inspect.height = description.height;
	inspect.format = description.format;
	inspect.layers = inspect.depth;
	return 1;
}

/* the set comparing the copy before with compared (the target, or the
copy after) */
static VkDescriptorSet inspect_set(struct xgpu_vulkan_image *compared)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo images[3];
	VkWriteDescriptorSet writes[3];
	VkDescriptorSet set;
	uint32_t index;

	for (index = 0; index < inspect.set_count; index++)
	{
		if (inspect.sets[index].number == compared->number)
			return inspect.sets[index].set;
	}
	if (inspect.set_count == INSPECT_SETS)
		return VK_NULL_HANDLE;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = inspect.pool;
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &inspect.set_layout;
	if (!check(vkAllocateDescriptorSets(vk.device, &allocate, &set), "vkAllocateDescriptorSets (inspect)"))
		return VK_NULL_HANDLE;
	memset(images, 0, sizeof(images));
	images[0].sampler = images[1].sampler = inspect.sampler;
	images[0].imageView = inspect.before->sampled;
	images[1].imageView = compared->sampled;
	images[2].imageView = inspect.ids_view;
	images[0].imageLayout = images[1].imageLayout = images[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 3; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = set;
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = index < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
			VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[index].pImageInfo = &images[index];
	}
	vkUpdateDescriptorSets(vk.device, 3, writes, 0, NULL);
	inspect.sets[inspect.set_count].number = compared->number;
	inspect.sets[inspect.set_count].set = set;
	inspect.set_count++;
	return set;
}

/* the draw's target, where it is the one looked at (a 2D image's first
layer): the target bound, else NULL */
static struct xgpu_vulkan_image *inspect_looked(void)
{
	struct xgpu_vulkan_image *color = vk.color;

	if (!inspect.active || !inspect.armed || inspect.failed || !color || vk.layer || vk.views > 1 ||
		(color != inspect.image && color != inspect.multisampled) || color->transient)
		return NULL;
	return color;
}

/* everything before it done with, before the transfer and the pass after */
#define INSPECT_STAGES (VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
#define INSPECT_ACCESS (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)

/* the image resolved into, or copied into, to */
static void inspect_copy(VkCommandBuffer commands, struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *to)
{
	vk.transfer_unnumbered = 1;
	if (image->description.samples > 1)
	{
		VkImageResolve resolve;

		memset(&resolve, 0, sizeof(resolve));
		resolve.srcSubresource.aspectMask = resolve.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		resolve.srcSubresource.layerCount = resolve.dstSubresource.layerCount = 1;
		resolve.extent.width = inspect.width;
		resolve.extent.height = inspect.height;
		resolve.extent.depth = 1;
		vkCmdResolveImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1,
			&resolve);
	}
	else
	{
		VkImageCopy copy;

		memset(&copy, 0, sizeof(copy));
		copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
		copy.extent.width = inspect.width;
		copy.extent.height = inspect.height;
		copy.extent.depth = 1;
		vkCmdCopyImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
	}
}

static void inspect_before(struct xgpu_vulkan_image *image)
{
	VkCommandBuffer commands;

	/* (the pass ended first: an image made again waits for the GPU, the
	work so far submitted) */
	main_commands();
	if (!inspect_pass_make() || !inspect_images_make(image))
	{
		inspect.failed = 1;
		host_logf(HOST_LOG_WARN, "vulkan: the replay's ID buffer cannot be made");
		return;
	}
	commands = main_commands();
	image_use(image);
	image_use(inspect.before);
	barrier(commands, INSPECT_STAGES, INSPECT_ACCESS, VK_PIPELINE_STAGE_TRANSFER_BIT, INSPECT_ACCESS);
	if (!inspect.cleared)
	{
		VkClearColorValue zero;
		VkImageSubresourceRange range;

		memset(&zero, 0, sizeof(zero));
		memset(&range, 0, sizeof(range));
		range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		range.levelCount = 1;
		range.layerCount = inspect.depth;
		vkCmdClearColorImage(commands, inspect.ids, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
		inspect.cleared = 1;
	}
	inspect_copy(commands, image, inspect.before);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, INSPECT_ACCESS, INSPECT_STAGES, INSPECT_ACCESS);
}

static void inspect_after(struct xgpu_vulkan_image *image)
{
	VkCommandBuffer commands;
	struct xgpu_vulkan_image *compared = image->description.samples > 1 ? inspect.after : image;
	VkDescriptorSet set;
	uint32_t push[6];

	/* (its compute pass and copies take no numbers: inspect_copy) */
	vk.transfer_unnumbered = 1;
	if (inspect.failed)
		return;
	commands = main_commands();
	image_use(image);
	barrier(commands, INSPECT_STAGES, INSPECT_ACCESS, VK_PIPELINE_STAGE_TRANSFER_BIT |
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, INSPECT_ACCESS);
	if (compared != image)
	{
		inspect_copy(commands, image, compared);
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, INSPECT_ACCESS, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			INSPECT_ACCESS);
	}
	set = inspect_set(compared);
	if (!set)
	{
		inspect.failed = 1;
		return;
	}
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, inspect.pipeline);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, inspect.layout, 0, 1, &set, 0, NULL);
	push[0] = push[1] = 0;
	push[2] = inspect.width;
	push[3] = inspect.height;
	push[4] = inspect.number + 1;
	push[5] = inspect.depth;
	vkCmdPushConstants(commands, inspect.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
	vkCmdDispatch(commands, (inspect.width + 7) / 8, (inspect.height + 7) / 8, 1);
	barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, INSPECT_ACCESS, INSPECT_STAGES, INSPECT_ACCESS);
	/* (the draws after it bind their state again: the compute pipeline
	took the bind point's descriptor sets' place in the command buffer) */
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
}

int xgpu_vulkan_inspect_begin(uint32_t depth)
{
	inspect.image = inspect.multisampled = NULL;
	inspect.depth = depth ? depth : 1;
	inspect.active = 1;
	inspect.armed = inspect.failed = inspect.cleared = 0;
	return 1;
}

void xgpu_vulkan_inspect_next(uint32_t number, struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *multisampled)
{
	inspect.armed = number != UINT32_MAX;
	inspect.number = number;
	inspect.image = image;
	inspect.multisampled = multisampled;
}

uint32_t *xgpu_vulkan_inspect_read(struct xgpu_vulkan_image *image, uint32_t *width, uint32_t *height)
{
	VkDeviceSize layer_size, size;
	VkCommandBuffer commands;
	VkBufferImageCopy copy;
	uint32_t *ids, layer;
	size_t pixel, pixels;

	if (!inspect.active || inspect.failed || !image)
		return NULL;
	*width = image->description.width;
	*height = image->description.height;
	pixels = (size_t)*width * *height;
	ids = calloc(pixels * inspect.depth, sizeof(*ids));
	if (!ids)
		return NULL;
	/* (no draw was looked at: none drew into the target) */
	if (!inspect.before || !inspect.cleared || inspect.width != *width || inspect.height != *height)
		return ids;
	layer_size = (VkDeviceSize)pixels * 4;
	size = layer_size * inspect.depth;
	if (size > vk.readback_size)
	{
		if (vk.readback)
		{
			vkDestroyBuffer(vk.device, vk.readback, NULL);
			memory_release(&vk.readback_memory);
			vk.readback = VK_NULL_HANDLE;
		}
		if (!buffer_make(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BUFFER_READBACK, &vk.readback, &vk.readback_memory,
			(void **)&vk.readback_mapped, NULL))
		{
			vk.readback_size = 0;
			free(ids);
			return NULL;
		}
		vk.readback_size = size;
	}
	commands = main_commands();
	barrier(commands, INSPECT_STAGES, INSPECT_ACCESS, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = inspect.depth;
	copy.imageExtent.width = *width;
	copy.imageExtent.height = *height;
	copy.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(commands, inspect.ids, VK_IMAGE_LAYOUT_GENERAL, vk.readback, 1, &copy);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		VK_ACCESS_HOST_READ_BIT);
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	/* (layer by layer, into each pixel's stack) */
	for (layer = 0; layer < inspect.depth; layer++)
	{
		const uint32_t *from = (const uint32_t *)(vk.readback_mapped + layer * layer_size);

		for (pixel = 0; pixel < pixels; pixel++)
			ids[pixel * inspect.depth + layer] = from[pixel];
	}
	return ids;
}

void xgpu_vulkan_inspect_end(void)
{
	inspect.active = inspect.armed = 0;
	inspect.image = inspect.multisampled = NULL;
}

static void draw_body(const struct xgpu_vulkan_draw *draw);

void xgpu_vulkan_draw(const struct xgpu_vulkan_draw *draw)
{
	struct xgpu_vulkan_image *looked = inspect_looked();

	if (xgpu_vulkan_dlss_rr_linear_pending())
	{
		int stage;
		if (vk.color)
			xgpu_vulkan_dlss_rr_flush_linear(vk.color);
		for (stage = 0; stage < 4 && xgpu_vulkan_dlss_rr_linear_pending(); stage++)
			if (draw->textures[stage].image)
				xgpu_vulkan_dlss_rr_flush_linear(draw->textures[stage].image);
	}
	if (!looked)
	{
		draw_body(draw);
		return;
	}
	inspect_before(looked);
	draw_body(draw);
	/* (its pass ended: the comparison is outside it) */
	inspect_after(looked);
}

/* HALO_VULKAN_HDR_SERIAL (checking display.hdr's reads: each triangle
ordered after the one before), -1 until read */
static int hdr_serial = -1;

static void draw_body(const struct xgpu_vulkan_draw *draw)
{
	const struct xgpu_vulkan_dynamic_state *dynamic = draw->dynamic;
	VkCommandBuffer commands;
	VkViewport viewport;
	VkRect2D scissor;
	VkDescriptorSet sets[2];
	VkPipelineLayout active_layout;
	uint8_t layout_kind;
	uint32_t offsets[2], index;
	int32_t left, top, right, bottom;

	if (!draw->pipeline || !draw->count || dynamic->viewport[2] <= 0 || dynamic->viewport[3] <= 0)
		return;
	layout_kind = (vk.bound_pipeline == draw->pipeline && vk.bound.layout) ?
		vk.bound.layout_kind : pipeline_layout_kind_of(draw->pipeline);
	active_layout = layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
		vk.host_pass_layout : vk.pipeline_layout;
	/* (the texture set first: it may begin the recording) */
	recording_begin();
	if (layout_kind == XGPU_VULKAN_LAYOUT_GAME && !vk.push_textures)
	{
		sets[1] = texture_set(draw->textures);
		if (!sets[1])
			return;
	}
	/* A draw that samples the depth attachment it is tested against (the
	VR mode's effects) is drawn in a pass of its own that writes no depth
	or stencil, which draws that read none of them may share; one that
	writes them, in a pass that samples none. Vulkan allows an attachment to
	be read through a descriptor in a pass only where the pass does not
	write it (the images stay in the GENERAL layout), and the pass before
	has stored the depth sampled (the barrier at its end). */
	if (vk.pass_active && ((draw->reads_depth && !vk.pass_reads_depth) || (draw->writes_depth && vk.pass_reads_depth)))
		pass_end();
	if (!vk.pass_active)
		vk.pass_reads_depth = draw->reads_depth && vk.depth;
	if (!pass_begin(0, NULL, 0.0f, 0))
	{
		vk.pass_reads_depth = 0;
		return;
	}
	/* (with discards: what the draw samples, used in this pass) */
	if (vk.deferred)
	{
		if (layout_kind == XGPU_VULKAN_LAYOUT_GAME)
		{
			for (index = 0; index < 4; index++)
				image_use(draw->textures[index].image);
		}
		/* (and the enhanced dynamic lights' cells, which the draws' set
		names: no upload of them put aside before this pass) */
		if (draw->dynamic_lights)
		{
			image_use(vk.lights_cells);
			image_use(vk.flashlight_shadow);
		}
		/* (and display.ambient_occlusion "world"'s) */
		if (draw->ambient_occlusion)
		{
			image_use(xgpu_vulkan_world_ao_field_image());
			image_use(xgpu_vulkan_world_ao_table_image());
			image_use(xgpu_vulkan_world_ao_scenery_image());
			image_use(xgpu_vulkan_world_ao_objects_image());
		}
	}
	commands = vk.pass_commands;
	if (vk.bound_pipeline != draw->pipeline)
	{
		vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, draw->pipeline);
		vk.bound_pipeline = draw->pipeline;
	}
	/* Vulkan Descriptor Set Compatibility: vk.pipeline_layout (GAME) and
	vk.host_pass_layout (HOST_PASS) share set 0 (vk.draw_layout), so set 0
	remains compatible across switches, while sets >= 1 differ and must be
	invalidated so they re-bind under the new VkPipelineLayout. */
	if (vk.bound.layout != active_layout)
	{
		if (vk.bound.layout != VK_NULL_HANDLE)
		{
			vk.bound.sets[1] = VK_NULL_HANDLE;
			vk.bound.input = VK_NULL_HANDLE;
			vk.bound.occlusion = VK_NULL_HANDLE;
			vk.bound.hits = VK_NULL_HANDLE;
			vk.pushed_textures_valid = 0;
		}
		vk.bound.layout = active_layout;
		vk.bound.layout_kind = layout_kind;
	}
	if (layout_kind == XGPU_VULKAN_LAYOUT_GAME && vk.push_textures && !texture_push(commands, draw->textures))
		return;
	{
		VkPrimitiveTopology topology = topology_of(draw->topology);

		/* fast path: skip viewport/scissor recomputation and individual dynamic-state
		memcmp calls when the incoming dynamic state and pass dimensions match the last
		bound draw */
		if (vk.bound.dynamic && vk.bound.last_pass_width == vk.pass_width &&
			vk.bound.last_pass_height == vk.pass_height &&
			!memcmp(&vk.bound.last_dynamic, dynamic, sizeof(*dynamic)))
		{
			if (vk.pass_clear.active)
				pass_clear_drawn(vk.bound.scissor.offset.x, vk.bound.scissor.offset.y,
					vk.bound.scissor.offset.x + (int32_t)vk.bound.scissor.extent.width,
					vk.bound.scissor.offset.y + (int32_t)vk.bound.scissor.extent.height);
			if (vk.bound.topology != topology)
			{
				vkCmdSetPrimitiveTopology(commands, topology);
				vk.bound.topology = topology;
			}
		}
		else
		{
			viewport.x = (float)dynamic->viewport[0];
			viewport.y = (float)dynamic->viewport[1];
			viewport.width = (float)dynamic->viewport[2];
			viewport.height = (float)dynamic->viewport[3];
			viewport.minDepth = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - dynamic->depth_range[1] : dynamic->depth_range[0];
			viewport.maxDepth = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - dynamic->depth_range[0] : dynamic->depth_range[1];
			/* (the scissor rectangle where it is one, else the whole target, as
			OpenGL's scissor test is enabled; inside the targets) */
			if (dynamic->scissor[2] > 0 && dynamic->scissor[3] > 0)
			{
				left = dynamic->scissor[0];
				top = dynamic->scissor[1];
				right = left + dynamic->scissor[2];
				bottom = top + dynamic->scissor[3];
			}
			else
			{
				left = top = 0;
				right = (int32_t)vk.pass_width;
				bottom = (int32_t)vk.pass_height;
			}
			if (left < 0)
				left = 0;
			if (top < 0)
				top = 0;
			if (right > (int32_t)vk.pass_width)
				right = (int32_t)vk.pass_width;
			if (bottom > (int32_t)vk.pass_height)
				bottom = (int32_t)vk.pass_height;
			if (right <= left || bottom <= top)
				return;
			pass_clear_drawn(left, top, right, bottom);
			scissor.offset.x = left;
			scissor.offset.y = top;
			scissor.extent.width = (uint32_t)(right - left);
			scissor.extent.height = (uint32_t)(bottom - top);
			/* (each only where it differs from what the command buffer has: the
			game's draws mostly repeat their neighbours' state) */
			if (!vk.bound.dynamic || memcmp(&vk.bound.viewport, &viewport, sizeof(viewport)))
			{
				vkCmdSetViewport(commands, 0, 1, &viewport);
				vk.bound.viewport = viewport;
			}
			if (!vk.bound.dynamic || memcmp(&vk.bound.scissor, &scissor, sizeof(scissor)))
			{
				vkCmdSetScissor(commands, 0, 1, &scissor);
				vk.bound.scissor = scissor;
			}
			if (!vk.bound.dynamic || memcmp(vk.bound.depth_bias, dynamic->depth_bias, sizeof(vk.bound.depth_bias)))
			{
				/* (reversed: the constant bias the shaders', the slope's turned) */
				if (XGPU_VULKAN_REVERSED_DEPTH)
					vkCmdSetDepthBias(commands, 0.0f, 0.0f, -dynamic->depth_bias[0]);
				else
					vkCmdSetDepthBias(commands, dynamic->depth_bias[1], 0.0f, dynamic->depth_bias[0]);
				memcpy(vk.bound.depth_bias, dynamic->depth_bias, sizeof(vk.bound.depth_bias));
			}
			if (!vk.bound.dynamic || memcmp(vk.bound.blend, dynamic->blend_color, sizeof(vk.bound.blend)))
			{
				vkCmdSetBlendConstants(commands, dynamic->blend_color);
				memcpy(vk.bound.blend, dynamic->blend_color, sizeof(vk.bound.blend));
			}
			if (!vk.bound.dynamic || vk.bound.stencil_reference != (dynamic->stencil_reference & 0xff))
			{
				vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, dynamic->stencil_reference & 0xff);
				vk.bound.stencil_reference = dynamic->stencil_reference & 0xff;
			}
			if (!vk.bound.dynamic || vk.bound.topology != topology)
			{
				vkCmdSetPrimitiveTopology(commands, topology);
				vk.bound.topology = topology;
			}
			vk.bound.last_dynamic = *dynamic;
			vk.bound.last_pass_width = vk.pass_width;
			vk.bound.last_pass_height = vk.pass_height;
			vk.bound.dynamic = 1;
		}
	}
	/* display.hdr: a draw that reads its colour attachment binds it as its
	input, and, unless the device orders the reads in rasterization order,
	sees the pass's draws before it through a framebuffer-local barrier
	(local reads' dependency: a memory barrier between framebuffer-space
	stages, by region); an interlocked one, which reads and writes it as a
	storage image, the same, its shader's reads and writes (and the draws
	after it see its writes: below) */
	if (!draw->stores_color)
		color_stores_seen(commands);
	if (layout_kind == XGPU_VULKAN_LAYOUT_GAME && draw->reads_color)
	{
		VkDescriptorSet input = input_set();

		if (!input)
			return;
		/* (an interlocked draw right after another, none: the interlock
		orders the two draws' triangles over the same pixel as it orders one
		draw's, in primitive order, which runs on from one draw to the next
		in a pass, and their coherent reads and writes of the storage image
		inside it see each other's) */
		if (!vk.capabilities.raster_order && !(draw->stores_color && vk.color_stored))
		{
			VkMemoryBarrier local;

			memset(&local, 0, sizeof(local));
			local.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			local.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			local.dstAccessMask = draw->stores_color ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT :
				VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
			vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &local, 0, NULL, 0, NULL);
			vk.statistics.local_reads++;
		}
		if (vk.bound.input != input)
		{
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 2, 1, &input, 0, NULL);
			vk.bound.input = input;
		}
	}
	/* (display.ambient_occlusion "world": the field and block the draw
	lights by) */
	if (draw->ambient_occlusion)
	{
		VkDescriptorSet occlusion = occlusion_set();
		uint32_t occ_set = layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
			XGPU_VULKAN_HOST_SET_OCCLUSION : XGPU_VULKAN_SET_OCCLUSION;

		if (!occlusion)
			return;
		if (vk.bound.occlusion != occlusion)
		{
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout,
				occ_set, 1, &occlusion, 0, NULL);
			vk.bound.occlusion = occlusion;
		}
		/* (and, with ray queries, what their hits read: xgpu_vulkan_rt.c) */
		if (vk.capabilities.ray_queries && xgpu_vulkan_rt_hit_layout())
		{
			VkDescriptorSet hits = xgpu_vulkan_rt_hit_set();
			uint32_t hit_set = layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
				XGPU_VULKAN_HOST_SET_RT_HITS : XGPU_VULKAN_SET_RT_HITS;

			if (!hits)
				return;
			if (vk.bound.hits != hits)
			{
				vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout,
					hit_set, 1, &hits, 0, NULL);
				vk.bound.hits = hits;
			}
		}
	}
	/* (the lights written after this are written after it: in order) */
	if (draw->dynamic_lights)
	{
		vk.lights_block->used = vk.lights_cells->used = vk.serial;
		if (vk.flashlight_shadow)
			vk.flashlight_shadow->used = vk.serial;
	}
	sets[0] = vk.draw_set;
	offsets[0] = (uint32_t)draw->constants.offset;
	offsets[1] = (uint32_t)draw->uniforms.offset;
	if (layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS || vk.push_textures)
	{
		if (vk.bound.sets[0] != sets[0] || vk.bound.offsets[0] != offsets[0] || vk.bound.offsets[1] != offsets[1])
		{
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 0, 1, sets, 2, offsets);
			vk.bound.sets[0] = sets[0];
			vk.bound.offsets[0] = offsets[0];
			vk.bound.offsets[1] = offsets[1];
		}
	}
	else if (vk.bound.sets[0] != sets[0] || vk.bound.sets[1] != sets[1] ||
		vk.bound.offsets[0] != offsets[0] || vk.bound.offsets[1] != offsets[1])
	{
		vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 0, 2, sets, 2, offsets);
		vk.bound.sets[0] = sets[0];
		vk.bound.sets[1] = sets[1];
		vk.bound.offsets[0] = offsets[0];
		vk.bound.offsets[1] = offsets[1];
	}
	{
		uint32_t mask, binding = 0;

		for (mask = draw->bindings & ((1u << XGPU_VULKAN_BINDINGS) - 1u); mask; mask &= mask - 1u, binding++)
		{
			index = (uint32_t)__builtin_ctz(mask);
			if (!draw->vertices[index].buffer)
				continue;
			if (vk.bound.vertices[binding] == draw->vertices[index].buffer &&
				vk.bound.vertex_offsets[binding] == draw->vertices[index].offset)
				continue;
			vkCmdBindVertexBuffers(commands, binding, 1, &draw->vertices[index].buffer, &draw->vertices[index].offset);
			vk.bound.vertices[binding] = draw->vertices[index].buffer;
			vk.bound.vertex_offsets[binding] = draw->vertices[index].offset;
		}
	}
	kt_draw(commands, draw);
	if (draw->indices.buffer)
	{
		if (vk.bound.indices != draw->indices.buffer || vk.bound.index_offset != draw->indices.offset)
		{
			vkCmdBindIndexBuffer(commands, draw->indices.buffer, draw->indices.offset, VK_INDEX_TYPE_UINT16);
			vk.bound.indices = draw->indices.buffer;
			vk.bound.index_offset = draw->indices.offset;
		}
		draw_times_draw(commands, draw, 0);
		timing_draw_mark(commands, 0);
		/* (HALO_VULKAN_HDR_SERIAL read once: not a scan of the environment a
		draw) */
		if (draw->reads_color && hdr_serial < 0)
			hdr_serial = getenv("HALO_VULKAN_HDR_SERIAL") != NULL;
		if (draw->reads_color && hdr_serial > 0 && draw->topology == XGPU_VULKAN_TOPOLOGY_TRIANGLES)
		{
			uint32_t triangle;

			for (triangle = 0; triangle + 3 <= draw->count; triangle += 3)
			{
				VkMemoryBarrier local;

				memset(&local, 0, sizeof(local));
				local.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				local.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
				local.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
				vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
					VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &local, 0, NULL, 0, NULL);
				vkCmdDrawIndexed(commands, 3, 1, draw->first_index + triangle, draw->vertex_offset, 0);
			}
		}
		else
			vkCmdDrawIndexed(commands, draw->count, draw->instance_count ? draw->instance_count : 1u,
				draw->first_index, draw->vertex_offset, draw->first_instance);
	}
	else
	{
		draw_times_draw(commands, draw, 0);
		timing_draw_mark(commands, 0);
		vkCmdDraw(commands, draw->count, draw->instance_count ? draw->instance_count : 1u, 0, draw->first_instance);
	}
	draw_times_draw(commands, draw, 1);
	timing_draw_mark(commands, 1);
	/* (an interlocked draw's writes: seen by what comes after its run,
	color_stores_seen) */
	if (draw->stores_color)
	{
		vk.color_stored = 1;
		vk.statistics.color_stores++;
	}
	vk.statistics.draws++;
}

/* ---------- submissions */

/* ---------- NVIDIA Reflex (VK_NV_low_latency2) */

#ifdef VK_NV_low_latency2
static void reflex_marker(VkSwapchainKHR swapchain, uint64_t id, VkLatencyMarkerNV which)
{
	VkSetLatencyMarkerInfoNV info;

	if (!vk.low_latency2 || !vkSetLatencyMarkerNV || !swapchain || !id)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV;
	info.presentID = id;
	info.marker = which;
	vkSetLatencyMarkerNV(vk.device, swapchain, &info);
}

static void reflex_swapchain_set(VkSwapchainKHR swapchain)
{
	if (!vk.reflex_lock_init)
		return;
	pthread_mutex_lock(&vk.reflex_lock);
	vk.reflex_swapchain = swapchain;
	if (!swapchain)
	{
		while (vk.reflex_in_flight > 0)
			pthread_cond_wait(&vk.reflex_idle, &vk.reflex_lock);
		vk.reflex_mode = -1;
	}
	pthread_mutex_unlock(&vk.reflex_lock);
}

static void reflex_mode_update(int force)
{
	uint32_t mode;
	int fg, enable;
	VkLatencySleepModeInfoNV info;

	if (!vk.low_latency2 || !vkSetLatencySleepModeNV || !vk.swapchain)
		return;
	mode = __atomic_load_n(&vk.low_latency, __ATOMIC_ACQUIRE);
	fg = xgpu_vulkan_framegen_active();
	/* Enable Reflex only when DLSS Frame Generation is active, or when
	display.low_latency is on/auto/VRR and software display pacing
	(display_wait) is NOT already pacing the game. */
	enable = fg || ((mode != 2u && mode != 4u) && !vk.paced);
	if (!force && vk.reflex_mode == enable && vk.reflex_fg == fg)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV;
	info.lowLatencyMode = enable ? VK_TRUE : VK_FALSE;
	info.lowLatencyBoost = enable ? VK_TRUE : VK_FALSE;
	info.minimumIntervalUs = 0;
	if (vkSetLatencySleepModeNV(vk.device, vk.swapchain, &info) != VK_SUCCESS)
		return;
	if (vk.reflex_lock_init)
	{
		pthread_mutex_lock(&vk.reflex_lock);
		vk.reflex_mode = enable;
		vk.reflex_fg = fg;
		pthread_mutex_unlock(&vk.reflex_lock);
	}
	else
	{
		vk.reflex_mode = enable;
		vk.reflex_fg = fg;
	}
	host_logf(HOST_LOG_INFO, "vulkan: NVIDIA Reflex (VK_NV_low_latency2) %s%s",
		enable ? "on (boost)" : "off", fg ? " [Frame Generation]" : "");
}

static void reflex_guest_sim_end(uint64_t frame_id)
{
	VkSwapchainKHR swapchain;

	if (!vk.low_latency2 || !vk.reflex_lock_init || !frame_id)
		return;
	pthread_mutex_lock(&vk.reflex_lock);
	swapchain = vk.reflex_swapchain;
	if (!swapchain)
	{
		pthread_mutex_unlock(&vk.reflex_lock);
		return;
	}
	vk.reflex_in_flight++;
	pthread_mutex_unlock(&vk.reflex_lock);
	reflex_marker(swapchain, frame_id, VK_LATENCY_MARKER_SIMULATION_END_NV);
	pthread_mutex_lock(&vk.reflex_lock);
	if (--vk.reflex_in_flight == 0)
		pthread_cond_broadcast(&vk.reflex_idle);
	pthread_mutex_unlock(&vk.reflex_lock);
}

static void reflex_guest_sleep(uint64_t next_frame_id, int do_sleep)
{
	VkSwapchainKHR swapchain;
	int enabled;
	uint64_t sleep_val = 0;

	if (!vk.low_latency2 || !vk.reflex_lock_init || !next_frame_id)
		return;
	pthread_mutex_lock(&vk.reflex_lock);
	swapchain = vk.reflex_swapchain;
	enabled = vk.reflex_mode > 0;
	if (!swapchain)
	{
		pthread_mutex_unlock(&vk.reflex_lock);
		return;
	}
	if (do_sleep && enabled && vk.reflex_semaphore)
		sleep_val = ++vk.reflex_sleep_value;
	vk.reflex_in_flight++;
	pthread_mutex_unlock(&vk.reflex_lock);
	if (sleep_val && vkLatencySleepNV && vkWaitSemaphores)
	{
		VkLatencySleepInfoNV sleep_info;

		memset(&sleep_info, 0, sizeof(sleep_info));
		sleep_info.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV;
		sleep_info.signalSemaphore = vk.reflex_semaphore;
		sleep_info.value = sleep_val;
		if (vkLatencySleepNV(vk.device, swapchain, &sleep_info) == VK_SUCCESS)
		{
			VkSemaphoreWaitInfo wait_info;

			memset(&wait_info, 0, sizeof(wait_info));
			wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
			wait_info.semaphoreCount = 1;
			wait_info.pSemaphores = &vk.reflex_semaphore;
			wait_info.pValues = &sleep_val;
			/* Bounded wait (100 ms) so a stalled driver can never hang the game thread. */
			(void)vkWaitSemaphores(vk.device, &wait_info, 100000000ull);
		}
	}
	reflex_marker(swapchain, next_frame_id, VK_LATENCY_MARKER_SIMULATION_START_NV);
	reflex_marker(swapchain, next_frame_id, VK_LATENCY_MARKER_INPUT_SAMPLE_NV);
	pthread_mutex_lock(&vk.reflex_lock);
	if (--vk.reflex_in_flight == 0)
		pthread_cond_broadcast(&vk.reflex_idle);
	pthread_mutex_unlock(&vk.reflex_lock);
}
#else
static void reflex_swapchain_set(VkSwapchainKHR swapchain) { (void)swapchain; }
static void reflex_mode_update(int force) { (void)force; }
#endif

/* the recording submitted, with the semaphores of a present (VK_NULL_HANDLE:
none); returns its number */
static uint64_t submit(VkSemaphore wait_semaphore, VkSemaphore signal_semaphore)
{
	VkSubmitInfo info;
	VkTimelineSemaphoreSubmitInfo timeline;
#ifdef VK_NV_low_latency2
	VkLatencySubmissionPresentIdNV latency_present_id;
#endif
	VkCommandBuffer buffers[2];
	VkSemaphore waits[2], signals[2];
	uint64_t values[2] = { 0, 0 }, wait_values[2] = { 0, 0 };
	VkPipelineStageFlags wait_stages[2];
	uint32_t count = 0, wait_count = 0;
	uint64_t serial;

	if (!vk.recording)
		return vk.serial - 1;
	pass_end();
	if (vk.deferred)
		segments_play();
	else
		direct_outside_mark();
	kt_submit_main();
	if (vk.early_recording)
	{
		/* (its transfers before the main commands' work: none, where it
		holds a timestamp alone, and nothing for that work to wait for) */
		if (vk.early_work || !vk.narrow_barriers)
			barrier(vk.slot->early, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
		if (vk.early_work && !vk.passes_recorded)
			vk.vertex_barrier_unused = 1;
		timing_early(vk.slot->early, 1);
		kt_submit_early();
		check(vkEndCommandBuffer(vk.slot->early), "vkEndCommandBuffer");
		buffers[count++] = vk.slot->early;
	}
	check(vkEndCommandBuffer(vk.slot->main), "vkEndCommandBuffer");
	buffers[count++] = vk.slot->main;
	/* (a barrier no pass came after, a transfer with no number: the next
	submission's first barrier is for them, "the transfers a pass waits
	for") */
	vk.barrier_carried = vk.vertex_barrier_unused || vk.transfer_unnumbered;
	vk.transfer_unnumbered = 0;
	serial = vk.serial;
	if (wait_semaphore)
	{
		waits[wait_count] = wait_semaphore;
		wait_values[wait_count] = 0;
		wait_stages[wait_count] = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		wait_count++;
	}
	if (vk.async_wait_serial && vk.async_timeline)
	{
		waits[wait_count] = vk.async_timeline;
		wait_values[wait_count] = vk.async_wait_serial;
		wait_stages[wait_count] = vk.async_wait_stage ? vk.async_wait_stage : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		wait_count++;
		vk.async_wait_serial = 0;
		vk.async_wait_stage = 0;
	}
	signals[0] = vk.timeline;
	values[0] = serial;
	signals[1] = signal_semaphore;
	memset(&timeline, 0, sizeof(timeline));
	timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
	timeline.signalSemaphoreValueCount = signal_semaphore ? 2 : 1;
	timeline.pSignalSemaphoreValues = values;
	timeline.waitSemaphoreValueCount = wait_count;
	timeline.pWaitSemaphoreValues = wait_count ? wait_values : NULL;
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
	{
		memset(&latency_present_id, 0, sizeof(latency_present_id));
		latency_present_id.sType = VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV;
		latency_present_id.presentID = vk.reflex_frame_id;
		timeline.pNext = &latency_present_id;
	}
#endif
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	info.pNext = &timeline;
	info.waitSemaphoreCount = wait_count;
	info.pWaitSemaphores = wait_count ? waits : NULL;
	info.pWaitDstStageMask = wait_count ? wait_stages : NULL;
	info.commandBufferCount = count;
	info.pCommandBuffers = buffers;
	info.signalSemaphoreCount = signal_semaphore ? 2 : 1;
	info.pSignalSemaphores = signals;
	/* (one at a time with display.frame_generation's presenting thread) */
	vk.slot->waited = wait_semaphore;
	vk.slot->signalled = signal_semaphore;
	vk.slot->buffers = count;
	xgpu_vulkan_framegen_queue_lock();
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
		reflex_marker(vk.swapchain, vk.reflex_frame_id, vk.reflex_submit_oob ?
			VK_LATENCY_MARKER_OUT_OF_BAND_RENDERSUBMIT_START_NV : VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);
#endif
	check(vkQueueSubmit(vk.queue, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit");
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
		reflex_marker(vk.swapchain, vk.reflex_frame_id, vk.reflex_submit_oob ?
			VK_LATENCY_MARKER_OUT_OF_BAND_RENDERSUBMIT_END_NV : VK_LATENCY_MARKER_RENDERSUBMIT_END_NV);
#endif
	xgpu_vulkan_framegen_queue_unlock();
	vk.slot->ring_end = vk.ring_head;
	vk.recording = 0;
	vk.early_recording = 0;
	vk.serial++;
	vk.statistics.submissions++;
	return serial;
}

uint64_t xgpu_vulkan_frame_number(void)
{
	return vk.frame;
}

uint64_t xgpu_vulkan_serial(void)
{
	return vk.serial;
}

uint64_t xgpu_vulkan_fence(void)
{
	uint64_t fence = submit(VK_NULL_HANDLE, VK_NULL_HANDLE);

	watcher_submitted(fence);
	return fence;
}

/* the upload ring's bytes the done submissions read, free again */
static void ring_reclaim(void)
{
	uint64_t async_done = async_completed_serial();
	uint32_t index;

	for (index = 0; index < SLOTS; index++)
	{
		struct slot *slot = &vk.slots[index];

		if (slot->serial && slot->serial <= vk.completed && slot->ring_end > vk.ring_free_from)
		{
			uint64_t async_needed = async_serial_up_to(slot->serial);

			if (!async_needed || async_needed <= async_done)
				vk.ring_free_from = slot->ring_end;
		}
	}
}

static void async_compute_destroy(void)
{
	uint32_t index;

	if (vk.device)
	{
		for (index = 0; index < SLOTS; index++)
		{
			if (vk.async_pools[index] && vkDestroyCommandPool)
				vkDestroyCommandPool(vk.device, vk.async_pools[index], NULL);
			vk.async_pools[index] = VK_NULL_HANDLE;
			vk.async_cmds[index] = VK_NULL_HANDLE;
			vk.async_serials[index] = 0;
			vk.async_graphics_serials[index] = 0;
		}
		if (vk.async_timeline && vkDestroySemaphore)
			vkDestroySemaphore(vk.device, vk.async_timeline, NULL);
	}
	vk.async_timeline = VK_NULL_HANDLE;
	vk.async_queue = VK_NULL_HANDLE;
	vk.async_family = UINT32_MAX;
	vk.async_serial = 0;
	vk.async_completed = 0;
	vk.async_slot = 0;
	vk.async_wait_serial = 0;
	vk.async_wait_stage = 0;
}

static void async_serial_wait(uint64_t serial)
{
	VkSemaphoreWaitInfo info;
	uint64_t value = vk.async_completed;
	VkResult result;

	if (!serial || serial <= vk.async_completed || !vk.async_timeline)
		return;
	if (vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS && value > vk.async_completed)
		vk.async_completed = value;
	if (serial <= vk.async_completed)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &vk.async_timeline;
	info.pValues = &serial;
	result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS);
	if (result == VK_TIMEOUT)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: async compute has not passed serial %llu in %llu s",
			(unsigned long long)serial, (unsigned long long)(SERIAL_STALL_NS / 1000000000ull));
		while ((result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS)) == VK_TIMEOUT)
			;
	}
	check(result, "vkWaitSemaphores(async)");
	if (vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS && value > vk.async_completed)
		vk.async_completed = value;
}

int xgpu_vulkan_update_after_bind(void)
{
	return vk.update_after_bind;
}

int xgpu_vulkan_async_compute_available(void)
{
	return async_compute_active() && vk.async_timeline != VK_NULL_HANDLE;
}

int xgpu_vulkan_async_images_available(void)
{
	return async_compute_active() && vk.async_timeline != VK_NULL_HANDLE && vk.async_images_concurrent;
}

int xgpu_vulkan_prefer_wave32(void)
{
	return vk.prefer_wave32;
}

void xgpu_vulkan_image_async_hint(int async_shared)
{
	vk.async_image_hint = async_shared != 0;
}

void xgpu_vulkan_buffer_async_hint(int async_shared)
{
	vk.async_buffer_hint = async_shared != 0;
}

void xgpu_vulkan_rt_pipeline_properties(uint32_t *handle_size, uint32_t *base_align, uint32_t *handle_align)
{
	if (handle_size)
		*handle_size = vk.ser_handle_size;
	if (base_align)
		*base_align = vk.ser_base_align;
	if (handle_align)
		*handle_align = vk.ser_handle_align;
}

int xgpu_vulkan_device_addr_buffer_create(uint32_t size, VkBufferUsageFlags usage, int host_visible,
	VkBuffer *out_buf, VkDeviceMemory *out_mem, VkDeviceAddress *out_addr, void **out_mapped)
{
	PFN_vkGetBufferDeviceAddress get_addr;
	VkBufferCreateInfo info;
	VkMemoryRequirements req;
	VkMemoryAllocateFlagsInfo flags_info;
	VkMemoryAllocateInfo alloc;
	VkBufferDeviceAddressInfo addr_info;
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	int type;

	if (!vk.device || !size || !out_buf || !out_mem || !out_addr)
		return 0;
	*out_buf = VK_NULL_HANDLE;
	*out_mem = VK_NULL_HANDLE;
	*out_addr = 0;
	if (out_mapped)
		*out_mapped = NULL;
	get_addr = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(vk.device, "vkGetBufferDeviceAddress");
	if (!get_addr)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk.device, &info, NULL, &buf) != VK_SUCCESS)
		return 0;
	vkGetBufferMemoryRequirements(vk.device, buf, &req);
	type = host_visible
		? memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)
		: memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
	if (type < 0)
	{
		vkDestroyBuffer(vk.device, buf, NULL);
		return 0;
	}
	memset(&flags_info, 0, sizeof(flags_info));
	flags_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.pNext = &flags_info;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = (uint32_t)type;
	if (vkAllocateMemory(vk.device, &alloc, NULL, &mem) != VK_SUCCESS ||
		vkBindBufferMemory(vk.device, buf, mem, 0) != VK_SUCCESS)
	{
		if (mem)
			vkFreeMemory(vk.device, mem, NULL);
		vkDestroyBuffer(vk.device, buf, NULL);
		return 0;
	}
	if (out_mapped && host_visible && vkMapMemory(vk.device, mem, 0, VK_WHOLE_SIZE, 0, out_mapped) != VK_SUCCESS)
	{
		vkFreeMemory(vk.device, mem, NULL);
		vkDestroyBuffer(vk.device, buf, NULL);
		return 0;
	}
	memset(&addr_info, 0, sizeof(addr_info));
	addr_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	addr_info.buffer = buf;
	*out_buf = buf;
	*out_mem = mem;
	*out_addr = get_addr(vk.device, &addr_info);
	return *out_addr != 0;
}

void xgpu_vulkan_device_addr_buffer_destroy(VkBuffer buf, VkDeviceMemory mem)
{
	if (!vk.device)
		return;
	if (buf)
		vkDestroyBuffer(vk.device, buf, NULL);
	if (mem)
		vkFreeMemory(vk.device, mem, NULL);
}

VkCommandBuffer xgpu_vulkan_async_compute_begin(void)
{
	uint32_t slot;
	VkCommandBufferBeginInfo begin;

	if (!xgpu_vulkan_async_compute_available())
		return VK_NULL_HANDLE;
	slot = vk.async_slot % SLOTS;
	if (vk.async_serials[slot])
		async_serial_wait(vk.async_serials[slot]);
	vk.async_serials[slot] = 0;
	vk.async_graphics_serials[slot] = 0;
	if (!check(vkResetCommandPool(vk.device, vk.async_pools[slot], 0), "vkResetCommandPool(async)"))
		return VK_NULL_HANDLE;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (!check(vkBeginCommandBuffer(vk.async_cmds[slot], &begin), "vkBeginCommandBuffer(async)"))
		return VK_NULL_HANDLE;
	vk.async_slot = (slot + 1) % SLOTS;
	return vk.async_cmds[slot];
}

uint64_t xgpu_vulkan_async_compute_submit(VkCommandBuffer cmd, uint64_t wait_graphics_serial)
{
	VkSubmitInfo info;
	VkTimelineSemaphoreSubmitInfo timeline;
	VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	uint64_t serial;
	uint32_t index;

	if (!cmd || !xgpu_vulkan_async_compute_available())
		return 0;
	if (!check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(async)"))
		return 0;
	serial = ++vk.async_serial;
	memset(&timeline, 0, sizeof(timeline));
	timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
	if (wait_graphics_serial > 0)
	{
		timeline.waitSemaphoreValueCount = 1;
		timeline.pWaitSemaphoreValues = &wait_graphics_serial;
	}
	timeline.signalSemaphoreValueCount = 1;
	timeline.pSignalSemaphoreValues = &serial;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	info.pNext = &timeline;
	if (wait_graphics_serial > 0)
	{
		info.waitSemaphoreCount = 1;
		info.pWaitSemaphores = &vk.timeline;
		info.pWaitDstStageMask = &wait_stage;
	}
	info.commandBufferCount = 1;
	info.pCommandBuffers = &cmd;
	info.signalSemaphoreCount = 1;
	info.pSignalSemaphores = &vk.async_timeline;
	check(vkQueueSubmit(vk.async_queue, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit(async)");
	{
		uint64_t g_serial = vk.recording ? vk.serial : (vk.serial > 1 ? vk.serial - 1 : 0);

		if (wait_graphics_serial > g_serial)
			g_serial = wait_graphics_serial;
		for (index = 0; index < SLOTS; index++)
		{
			if (vk.async_cmds[index] == cmd)
			{
				vk.async_serials[index] = serial;
				vk.async_graphics_serials[index] = g_serial;
				break;
			}
		}
	}
	return serial;
}

void xgpu_vulkan_async_compute_wait_main(uint64_t async_serial, VkPipelineStageFlags dst_stage)
{
	if (!async_serial || !xgpu_vulkan_async_compute_available())
		return;
	if (!dst_stage)
		dst_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	if (async_serial > vk.async_wait_serial)
		vk.async_wait_serial = async_serial;
	vk.async_wait_stage |= dst_stage;
}

/* Wait until graphics serial `fence` AND any async compute work submitted at or before
 * `fence` have completed. Never drain newer in-flight async work from a later frame
 * (calling vkQueueWaitIdle(vk.async_queue) here previously stalled frame N-1 retirement
 * behind frame N's in-flight graphics + async work, causing a ~5.5 ms inter-frame bubble
 * on AMD RADV). */
void xgpu_vulkan_wait(uint64_t fence)
{
	uint64_t async_needed;

	serial_wait(fence);
	async_needed = async_serial_up_to(fence);
	if (async_needed)
		async_serial_wait(async_needed);
	ring_reclaim();
	garbage_collect();
}

/* ---------- the window */

/* presents found SUBOPTIMAL between the surface's questions (about a second
of frames): a SUBOPTIMAL that making the swapchain again cannot mend is
not asked about every frame */
#define SUBOPTIMAL_CHECKS 60

/* presents after the window's size changes in which the surface is asked
again (about two seconds of frames), at every RESIZE_CHECK_EVERY of them,
until it has the window's new size: Android can tell the new size a little
after the event (split screen on a folding phone), and a swapchain made for
the old one is scaled into the window, squashed or stretched, with no
SUBOPTIMAL or OUT_OF_DATE to say so */
#define RESIZE_CHECKS 120
#define RESIZE_CHECK_EVERY 4

static void swapchain_forget(void)
{
	uint32_t index;

	if (!vk.swapchain)
		return;
	(void)xgpu_vulkan_framegen_presented();
	vkDeviceWaitIdle(vk.device);
	for (index = 0; index < vk.swapchain_image_count; index++)
	{
		if (vk.presentable[index])
			vkDestroySemaphore(vk.device, vk.presentable[index], NULL);
		vk.presentable[index] = VK_NULL_HANDLE;
		if (vk.swapchain_views[index][0])
			vkDestroyImageView(vk.device, vk.swapchain_views[index][0], NULL);
		memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
	}
	vk.swapchain_direct = 0;
	vk.swapchain_target_format = XGPU_VULKAN_FORMAT_NONE;
	reflex_swapchain_set(VK_NULL_HANDLE);
	xgpu_vulkan_pacing_swapchain(VK_NULL_HANDLE);
	vkDestroySwapchainKHR(vk.device, vk.swapchain, NULL);
	vk.swapchain = VK_NULL_HANDLE;
	vk.swapchain_image_count = 0;
}

/* the surface let go of, its swapchain first (lost, or the app in the
background); made again by surface_remake */
static void surface_forget(void)
{
	swapchain_forget();
	if (vk.surface && vkDestroySurfaceKHR)
		vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
	vk.surface = VK_NULL_HANDLE;
}

/* VK_ERROR_SURFACE_LOST_KHR from what: the surface let go of, and made
again at the next frame's present */
static void surface_lost(const char *what)
{
	host_logf(HOST_LOG_WARN, "vulkan: %s: the window's surface was lost: it is made again", what);
	surface_forget();
}

/* the window's surface made again (none, or the app back from the
background): 1 if there is one. Tried at each frame while the window has
none (Android gives the app its window back after it resumes). */
static int surface_remake(void)
{
	VkBool32 supported = VK_FALSE;

	if (vk.surface)
		return 1;
	if (!vk.surface_create || vk.window_suspended || !vkCreateSwapchainKHR)
		return 0;
	vk.surface = vk.surface_create(vk.instance, vk.surface_context);
	if (!vk.surface)
	{
		vk.surface_failing = 1;
		return 0;
	}
	vkGetPhysicalDeviceSurfaceSupportKHR(vk.physical, vk.queue_family, vk.surface, &supported);
	if (!supported)
	{
		if (!vk.surface_failing)
			host_logf(HOST_LOG_WARN, "vulkan: the device's queue cannot present to the window's new surface");
		vk.surface_failing = 1;
		vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
		vk.surface = VK_NULL_HANDLE;
		return 0;
	}
	if (vk.surface_failing)
		host_logf(HOST_LOG_INFO, "vulkan: the window's surface is made again");
	vk.surface_failing = 0;
	vk.swapchain_stale = 1;
	return 1;
}

static const char *present_mode_name(VkPresentModeKHR mode)
{
	return mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" :
		mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "fifo_relaxed" :
		"other";
}

/* the present mode of a swap interval: FIFO (which every surface has)
waits for the display; without waiting, MAILBOX (no tearing) where the
surface has it, else IMMEDIATE, else FIFO. debug.vulkan_present_mode's,
where the surface has it, before all (to measure each: PresentMon); the
surface's modes, and what was asked of them, are logged once */
static VkPresentModeKHR present_mode_choose(const VkPresentModeKHR *modes, uint32_t count, int interval)
{
	static int logged;
	VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
	uint32_t index;

	if (!logged)
	{
		char names[160];
		size_t used = 0;

		names[0] = 0;
		for (index = 0; index < count && used < sizeof(names); index++)
			used += (size_t)snprintf(names + used, sizeof(names) - used, "%s%s", index ? ", " : "",
				present_mode_name(modes[index]));
		host_logf(HOST_LOG_INFO, "vulkan: the surface's present modes: %s", count ? names : "(none)");
	}
	if (vk.present_mode_asked)
	{
		VkPresentModeKHR asked = (VkPresentModeKHR)(vk.present_mode_asked - 1);

		for (index = 0; index < count; index++)
		{
			if (modes[index] == asked)
				break;
		}
		if (!logged)
		{
			host_logf(HOST_LOG_INFO, index < count ? "vulkan: debug.vulkan_present_mode %s" :
				"vulkan: debug.vulkan_present_mode %s: not the surface's, the game's choice instead",
				present_mode_name(asked));
		}
		logged = 1;
		if (index < count)
			return asked;
	}
	logged = 1;
	if (interval > 0)
		return mode;
	for (index = 0; index < count; index++)
	{
		if (modes[index] == VK_PRESENT_MODE_MAILBOX_KHR)
			return modes[index];
		if (modes[index] == VK_PRESENT_MODE_IMMEDIATE_KHR)
			mode = modes[index];
	}
	return mode;
}

/* the quarter turns clockwise of a surface's transform (0: none, or a
mirroring one, which the frames are not drawn for) */
static int transform_turns(VkSurfaceTransformFlagBitsKHR transform)
{
	return transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? 1 :
		transform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2 :
		transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? 3 : 0;
}

/* (a float's bits: display.hdr's display, below) */
static float float_of(uint32_t bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* the window's SDR white as the system reports it, in 80-nit units (0:
none reported). Any reported value counts, 1.0 too: Windows' least SDR
brightness is 80 nits, exactly 1.0. */
static float sdr_white_reported(void)
{
	return float_of(__atomic_load_n(&vk.window_sdr_white, __ATOMIC_ACQUIRE));
}

/* the window's SDR white in nits: the system's, else BT.2408's reference
white (where the system says nothing) */
static float sdr_white_nits(void)
{
	float sdr_white = sdr_white_reported();

	return sdr_white > 0.0f ? sdr_white * 80.0f : XGPU_HDR_REFERENCE_WHITE_NITS;
}

/* the window's display shows HDR, and the swapchain can (the surface has
an HDR colour space) */
static int display_shows_hdr(void)
{
	return __atomic_load_n(&vk.window_hdr, __ATOMIC_ACQUIRE) && vk.surface_hdr;
}

/* the swapchain's output for the frames as they are: an HDR one where they
are HDR and the display shows it (scRGB on Windows, whose compositor is
scRGB's, else HDR10's PQ, the Linux compositors' own; HALO_VULKAN_HDR_OUTPUT
"scrgb" or "pq" chooses), else SDR */
static int hdr_output_choose(void)
{
	const char *chosen = getenv("HALO_VULKAN_HDR_OUTPUT");
	int first, second;

	if (!vk.hdr_active || !display_shows_hdr())
		return XGPU_HDR_OUTPUT_SDR;
#ifdef _WIN32
	first = xgpu_vulkan_framegen_active() ? XGPU_HDR_OUTPUT_PQ : XGPU_HDR_OUTPUT_SCRGB;
#else
	first = XGPU_HDR_OUTPUT_PQ;
#endif
	if (chosen && !strcmp(chosen, "scrgb"))
		first = XGPU_HDR_OUTPUT_SCRGB;
	else if (chosen && !strcmp(chosen, "pq"))
		first = XGPU_HDR_OUTPUT_PQ;
	second = first == XGPU_HDR_OUTPUT_PQ ? XGPU_HDR_OUTPUT_SCRGB : XGPU_HDR_OUTPUT_PQ;
	if (vk.surface_hdr & (1u << first))
		return first;
	return (vk.surface_hdr & (1u << second)) ? second : XGPU_HDR_OUTPUT_SDR;
}

/* what the host is told of the display, where it changed (the front end's
display.hdr "auto" follows it), and logged: the window system's word (SDL's:
HDR on, its headroom) and the surface's HDR outputs (the driver's), which
must both say HDR. The window system says nothing of HDR under X11 or
XWayland, nor on a Wayland compositor without its colour management; the
surface's outputs need the driver to have it as well. */
static void display_hdr_tell(void)
{
	int hdr = display_shows_hdr();
	int window = __atomic_load_n(&vk.window_hdr, __ATOMIC_ACQUIRE) != 0;
	float headroom = float_of(__atomic_load_n(&vk.window_headroom, __ATOMIC_ACQUIRE));
	int told;
	char outputs[32];

	if (!(headroom >= 1.0f))
		headroom = 1.0f;
	/* (the host is told where HDR or the headroom changed; the log is also
	written where only the reason for it did) */
	told = hdr != vk.display_hdr_told || headroom != vk.display_headroom_told ||
		sdr_white_nits() != vk.display_white_told;
	if (!told && window == vk.display_window_told && vk.surface_hdr == vk.display_surface_told)
		return;
	vk.display_hdr_told = hdr;
	vk.display_headroom_told = headroom;
	vk.display_white_told = sdr_white_nits();
	vk.display_window_told = window;
	vk.display_surface_told = vk.surface_hdr;
	snprintf(outputs, sizeof(outputs), "%s%s%s",
		(vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_SCRGB)) ? "scRGB" : "",
		(vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_SCRGB)) && (vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_PQ)) ? ", " : "",
		(vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_PQ)) ? "HDR10" : "");
	if (hdr)
		host_logf(HOST_LOG_INFO, "vulkan: the display shows HDR (headroom %.2f over an SDR white of %.0f nits%s, "
			"a peak of %.0f nits; swapchain outputs: %s)", (double)headroom, (double)sdr_white_nits(),
			sdr_white_reported() > 0.0f ? "" : " (none given: BT.2408's)", (double)(headroom * sdr_white_nits()), outputs);
	else if (window)
		host_logf(HOST_LOG_INFO, "vulkan: the display shows HDR (headroom %.2f), but the surface has no HDR "
			"output (the driver's colour management): SDR", (double)headroom);
	else if (vk.surface_hdr)
		host_logf(HOST_LOG_INFO, "vulkan: the surface has HDR outputs (%s), but the window system says the "
			"display is SDR (or has no HDR to say: X11 and XWayland have none, nor a Wayland compositor without "
			"its colour management; HALO_VULKAN_HDR_HEADROOM gives a headroom): SDR", outputs);
	else
		host_logf(HOST_LOG_INFO, "vulkan: the display does not show HDR (no HDR state from the window system, "
			"no HDR output on the surface)");
	if (told && vk.display_hdr)
		vk.display_hdr(hdr, headroom, sdr_white_nits(), sdr_white_reported() > 0.0f);
}

void xgpu_vulkan_window_hdr(int enabled, float sdr_white, float headroom)
{
	uint32_t white_bits, headroom_bits;

	/* (0 or less: none reported) */
	if (!(sdr_white > 0.0f))
		sdr_white = 0.0f;
	if (!(headroom >= 1.0f))
		headroom = 1.0f;
	memcpy(&white_bits, &sdr_white, sizeof(white_bits));
	memcpy(&headroom_bits, &headroom, sizeof(headroom_bits));
	__atomic_store_n(&vk.window_sdr_white, white_bits, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_headroom, headroom_bits, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_hdr, enabled ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_hdr_changed, 1u, __ATOMIC_RELEASE);
}

void xgpu_vulkan_sharp_upscale(int sharp)
{
	__atomic_store_n(&vk.sharp_wanted, sharp != 0, __ATOMIC_RELEASE);
}

void xgpu_vulkan_hdr_sdr_curve(int curve)
{
	__atomic_store_n(&vk.hdr_sdr_curve, curve, __ATOMIC_RELEASE);
}

void xgpu_vulkan_hdr_peak_nits(int nits)
{
	__atomic_store_n(&vk.hdr_peak_nits, nits > 0 ? nits : 0, __ATOMIC_RELEASE);
	/* (the swapchain's metadata again: its peak moved) */
	__atomic_store_n(&vk.window_hdr_changed, 1u, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_luminance(float black_nits, float full_frame_nits)
{
	uint32_t black_bits, full_bits;

	if (!(black_nits > 0.0f))
		black_nits = 0.0f;
	if (!(full_frame_nits > 0.0f))
		full_frame_nits = 0.0f;
	memcpy(&black_bits, &black_nits, sizeof(black_bits));
	memcpy(&full_bits, &full_frame_nits, sizeof(full_bits));
	__atomic_store_n(&vk.window_black, black_bits, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_full_frame, full_bits, __ATOMIC_RELEASE);
}

void xgpu_vulkan_hdr_gamut(int expanded)
{
	__atomic_store_n(&vk.hdr_gamut, expanded != 0, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_gamut(float target)
{
	uint32_t bits;

	memcpy(&bits, &target, sizeof(bits));
	__atomic_store_n(&vk.window_gamut, bits, __ATOMIC_RELEASE);
}

int xgpu_vulkan_device_luid(unsigned char luid[8])
{
	VkPhysicalDeviceIDProperties id;
	VkPhysicalDeviceProperties2 properties;

	if (!vk.physical)
		return 0;
	memset(&id, 0, sizeof(id));
	memset(&properties, 0, sizeof(properties));
	id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &id;
	vkGetPhysicalDeviceProperties2(vk.physical, &properties);
	if (!id.deviceLUIDValid)
		return 0;
	memcpy(luid, id.deviceLUID, 8);
	return 1;
}

void xgpu_vulkan_picture_top(int top)
{
	__atomic_store_n(&vk.picture_top, top < 0 ? 0 : top + 1, __ATOMIC_RELEASE);
}

void xgpu_vulkan_gamma(float gamma)
{
	uint32_t bits;

	memcpy(&bits, &gamma, sizeof(bits));
	__atomic_store_n(&vk.gamma_setting, bits, __ATOMIC_RELEASE);
}

void xgpu_vulkan_color_filter(uint32_t value)
{
	__atomic_store_n(&vk.color_filter_setting, value, __ATOMIC_RELEASE);
}

/* a rectangle in the window, its way up, as it lies in a swapchain turned
quarter_turns clockwise from it (the frame's turn: present_turned) */
static void rectangle_turned(int quarter_turns, uint32_t window_width, uint32_t window_height, uint32_t *x,
	uint32_t *y, uint32_t *width, uint32_t *height)
{
	uint32_t left = *x, top = *y, across = *width, down = *height;

	switch (quarter_turns & 3)
	{
	case 1:
		*x = window_height - (top + down);
		*y = left;
		*width = down;
		*height = across;
		break;
	case 2:
		*x = window_width - (left + across);
		*y = window_height - (top + down);
		break;
	case 3:
		*x = top;
		*y = window_width - (left + across);
		*width = down;
		*height = across;
		break;
	}
}

static void hdr_metadata_set(int made);

void xgpu_vulkan_hdr_state(int active, int mode, int paper_white_nits, int paper_white, int ui_nits)
{
	static int forced = -2;

	/* (the camera's exposure is 1, as Classic's: its light is anchored to
	the lightmaps' (docs/lt2.md), which are the final brightness, with no
	exposure. The auto exposure, xgpu_vulkan_exposure.c, only where
	HALO_RT_AUTO_EXPOSURE=1 asks for it, a test's or an A/B's; the mode's
	XGPU_HDR_MODE_AUTO_EXPOSURE, which the front end sent while
	display.rt_auto_exposure was a setting (a recording's), ignored) */
	if (forced == -2)
	{
		const char *given = getenv("HALO_RT_AUTO_EXPOSURE");

		forced = given && *given && atoi(given) != 0;
	}
	vk.hdr_auto_exposure = forced;
	mode &= ~XGPU_HDR_MODE_AUTO_EXPOSURE;
	vk.hdr_active = active != 0;
	vk.hdr_mode = mode == XGPU_HDR_MODE_PUNCHY || mode == XGPU_HDR_MODE_CAMERA ? mode : XGPU_HDR_MODE_FAITHFUL;
	vk.hdr_paper_white_nits = paper_white_nits > 0 ? paper_white_nits : 0;
	vk.hdr_paper_white = paper_white > 0 ? paper_white : 100;
	vk.hdr_ui_nits = ui_nits > 0 ? ui_nits : 0;
	/* (the swapchain made again where its output changes; else its
	metadata set again where paper white moved it) */
	if (vk.swapchain && hdr_output_choose() != vk.hdr_output)
		vk.swapchain_stale = 1;
	else
		hdr_metadata_set(0);
}

/* paper white in nits, as the front end's state says */
static float paper_white_nits(void)
{
	return xgpu_hdr_paper_white_nits(vk.hdr_paper_white_nits, vk.hdr_paper_white, sdr_white_nits());
}

/* the nits the swapchain's encoding gives the system's SDR white. Windows'
compositor shows both encodings as they are, absolute: the SDR white's own
nits. A Wayland compositor maps the surface's reference white onto its own
(KWin's SDR brightness, which SDL gives as the SDR white: the patched
SDL's reference luminance), and the Linux drivers say none, so it is the
protocol's for the encoding: 203 nits for PQ (BT.2408's), scRGB's 1.0 (80
nits) for linear sRGB (wp_color_manager_v1's ext_linear, as Mesa makes
it). The highlights are the same ratio over it in either case. */
static float encoding_white_nits(void)
{
#ifdef _WIN32
	return sdr_white_nits();
#else
	return vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? 80.0f : XGPU_HDR_REFERENCE_WHITE_NITS;
#endif
}

/* paper white over the system's SDR white (the setting's nits over the
SDR white's), no brighter than the display can show */
static float paper_white_setting(float headroom)
{
	float setting = paper_white_nits() / sdr_white_nits();

	if (!(setting > 0.0f))
		setting = 1.0f;
	return setting > headroom ? headroom : setting;
}

/* the window's headroom, at least 1 */
static float window_headroom(void)
{
	float headroom = float_of(__atomic_load_n(&vk.window_headroom, __ATOMIC_ACQUIRE));

	return headroom >= 1.0f ? headroom : 1.0f;
}

/* the headroom the encoding takes: the window's, or the player's peak
(display.hdr_peak_nits) over the system's SDR white */
static float peak_headroom(void)
{
	return xgpu_hdr_peak_headroom(__atomic_load_n(&vk.hdr_peak_nits, __ATOMIC_ACQUIRE), window_headroom(),
		sdr_white_nits());
}

void xgpu_vulkan_hdr_frame(struct xgpu_hdr_frame *frame)
{
	float headroom = peak_headroom(), setting, nits;

	memset(frame, 0, sizeof(*frame));
	frame->mode = vk.hdr_mode;
	frame->auto_exposure = vk.hdr_mode == XGPU_HDR_MODE_CAMERA && vk.hdr_auto_exposure;
	frame->output = XGPU_HDR_OUTPUT_SDR;
	frame->paper_white = 1.0f;
	frame->peak = 1.0f;
	frame->ui = 1.0f;
	if (vk.hdr_output == XGPU_HDR_OUTPUT_SDR)
		return;
#ifdef __APPLE__
	frame->sdr_curve = xgpu_hdr_sdr_curve_of(__atomic_load_n(&vk.hdr_sdr_curve, __ATOMIC_ACQUIRE), 1);
#else
	frame->sdr_curve = xgpu_hdr_sdr_curve_of(__atomic_load_n(&vk.hdr_sdr_curve, __ATOMIC_ACQUIRE), 0);
#endif
	setting = paper_white_setting(headroom);
	/* (in the encoding's nits) */
	nits = encoding_white_nits() * setting;
	frame->output = vk.hdr_output;
	frame->paper_white = vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? nits / 80.0f : nits / 10000.0f;
	frame->peak = headroom / setting;
	/* (the UI's white over the system's SDR white as paper white's is: on
	Linux relative to the compositor's, no brighter than the display) */
	frame->ui = xgpu_hdr_ui_white((float)vk.hdr_ui_nits / sdr_white_nits(), setting, headroom);
	/* (display.hdr_gamut "expanded", toward the display's primaries, #1124) */
	frame->gamut = __atomic_load_n(&vk.hdr_gamut, __ATOMIC_ACQUIRE);
	frame->gamut_target = float_of(__atomic_load_n(&vk.window_gamut, __ATOMIC_ACQUIRE));
	/* (#1122: with a peak of the player's, the display's full-frame peak
	in paper whites and its black in the output's units, where the system
	reports them; the System peak's picture as it was) */
	if (__atomic_load_n(&vk.hdr_peak_nits, __ATOMIC_ACQUIRE) > 0)
	{
		float full = float_of(__atomic_load_n(&vk.window_full_frame, __ATOMIC_ACQUIRE));
		float black = float_of(__atomic_load_n(&vk.window_black, __ATOMIC_ACQUIRE));
		float scale = encoding_white_nits() / sdr_white_nits();

		frame->full_frame = full > 0.0f ? full / (sdr_white_nits() * setting) : 0.0f;
		frame->black = black > 0.0f ? black * scale / (vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? 80.0f : 10000.0f) :
			0.0f;
	}
}

/* the swapchain's HDR metadata (VK_EXT_hdr_metadata, where the device has
it), in the encoding's nits: the content's gamut sRGB's (the frame's
primaries), its light at most the display's peak, on average about paper
white. Set with each swapchain (made: 1), and again whenever paper white,
the display's SDR white or its headroom moves those values: a display that
takes static metadata keeps the last it was given. */
static void hdr_metadata_set(int made)
{
	VkHdrMetadataEXT metadata;
	float headroom = peak_headroom();
	float peak = encoding_white_nits() * headroom;
	float average = encoding_white_nits() * paper_white_setting(headroom);

	if (!vkSetHdrMetadataEXT || !vk.swapchain || vk.hdr_output == XGPU_HDR_OUTPUT_SDR)
		return;
	if (!made && peak == vk.hdr_metadata_peak && average == vk.hdr_metadata_average)
		return;
	vk.hdr_metadata_peak = peak;
	vk.hdr_metadata_average = average;
	memset(&metadata, 0, sizeof(metadata));
	metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
	metadata.displayPrimaryRed.x = 0.640f;
	metadata.displayPrimaryRed.y = 0.330f;
	metadata.displayPrimaryGreen.x = 0.300f;
	metadata.displayPrimaryGreen.y = 0.600f;
	metadata.displayPrimaryBlue.x = 0.150f;
	metadata.displayPrimaryBlue.y = 0.060f;
	metadata.whitePoint.x = 0.3127f;
	metadata.whitePoint.y = 0.3290f;
	metadata.maxLuminance = peak;
	metadata.minLuminance = 0.0f;
	metadata.maxContentLightLevel = peak;
	metadata.maxFrameAverageLightLevel = average;
	vkSetHdrMetadataEXT(vk.device, 1, &vk.swapchain, &metadata);
}

/* what changed from any thread (the window's size, the swap interval, the
display's HDR) taken up by the render thread: the swapchain made again for
it */
static void window_changes(void)
{
	uint32_t asked = __atomic_load_n(&vk.interval_asked, __ATOMIC_ACQUIRE);

	if (__atomic_exchange_n(&vk.window_resized, 0, __ATOMIC_ACQ_REL))
	{
		vk.swapchain_stale = 1;
		vk.resize_checks = RESIZE_CHECKS;
	}
	if (asked && (int)(asked - 1) != vk.interval)
	{
		/* (made again for its present mode: not for the refreshes a
		frame is shown for, xgpu_vulkan_frame_end's) */
		if (((int)(asked - 1) > 0) != (vk.interval > 0))
			vk.swapchain_stale = 1;
		vk.interval = (int)(asked - 1);
	}
	/* (display.hdr: the display told of again, and the swapchain made
	again where its output changes) */
	if (__atomic_exchange_n(&vk.window_hdr_changed, 0, __ATOMIC_ACQ_REL) && vk.swapchain)
	{
		display_hdr_tell();
		if (hdr_output_choose() != vk.hdr_output)
			vk.swapchain_stale = 1;
		else
			hdr_metadata_set(0);
	}
}

/* the surface's extent the size the window was last told (either way
round: Android's is the display's way up), or none, the swapchain's then */
static int resize_told(VkExtent2D extent)
{
	uint64_t size = __atomic_load_n(&vk.window_size, __ATOMIC_ACQUIRE);
	uint32_t width = (uint32_t)(size >> 32), height = (uint32_t)size;

	return extent.width == 0xffffffffu || (extent.width == width && extent.height == height) ||
		(extent.width == height && extent.height == width);
}

static float swapchain_levels(void);

static int swapchain_make(void)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkSurfaceFormatKHR formats[64];
	VkPresentModeKHR modes[16];
	VkSwapchainCreateInfoKHR info;
#ifdef VK_NV_low_latency2
	VkSwapchainLatencyCreateInfoNV latency_create;
#endif
	VkSemaphoreCreateInfo semaphore;
	uint32_t format_count = 64, mode_count = 16, index;
	VkSwapchainKHR old = vk.swapchain;
	VkColorSpaceKHR color_space;
	VkResult result;
	uint64_t size;
	int turns;

	window_changes();
	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &capabilities);
	if (result == VK_ERROR_SURFACE_LOST_KHR)
	{
		surface_lost("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
		return 0;
	}
	if (!check(result, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
		return 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(vk.physical, vk.surface, &format_count, formats);
	vkGetPhysicalDeviceSurfacePresentModesKHR(vk.physical, vk.surface, &mode_count, modes);
	if (!format_count)
		return 0;
	/* display.hdr: the HDR outputs the surface has (with the instance's
	colour spaces), told the host; the output the frames want */
	vk.surface_hdr = 0;
	for (index = 0; index < format_count && vk.colorspaces && vk.encode && vk.display_hdr; index++)
	{
		if (formats[index].format == VK_FORMAT_R16G16B16A16_SFLOAT &&
			formats[index].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
			vk.surface_hdr |= 1u << XGPU_HDR_OUTPUT_SCRGB;
		if (formats[index].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
			formats[index].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
			vk.surface_hdr |= 1u << XGPU_HDR_OUTPUT_PQ;
	}
	__atomic_store_n(&vk.window_hdr_changed, 0u, __ATOMIC_RELEASE);
	display_hdr_tell();
	vk.hdr_output = hdr_output_choose();
	color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	if (vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB)
	{
		vk.swapchain_format = VK_FORMAT_R16G16B16A16_SFLOAT;
		color_space = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
	}
	else if (vk.hdr_output == XGPU_HDR_OUTPUT_PQ)
	{
		vk.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
		color_space = VK_COLOR_SPACE_HDR10_ST2084_EXT;
	}
	else
	{
		/* (8 bits, sRGB's colour space: the first the surface lists, or
		of any format) */
		vk.swapchain_format = formats[0].format;
		color_space = formats[0].colorSpace;
		for (index = 0; index < format_count; index++)
		{
			if (formats[index].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				vk.swapchain_format = formats[index].format;
				color_space = formats[index].colorSpace;
				break;
			}
		}
		for (index = 0; index < format_count; index++)
		{
			if ((formats[index].format == VK_FORMAT_B8G8R8A8_UNORM || formats[index].format == VK_FORMAT_R8G8B8A8_UNORM) &&
				formats[index].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				vk.swapchain_format = formats[index].format;
				color_space = formats[index].colorSpace;
				break;
			}
		}
		/* (display.output_depth's 16-bit frame: 10 bits where the surface
		lists them in sRGB's colour space, the last pass dithering to 1023
		levels; else the 8 bits above, dithered to 255) */
		for (index = 0; index < format_count && vk.deep_wanted; index++)
		{
			if ((formats[index].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
				formats[index].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) &&
				formats[index].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				vk.swapchain_format = formats[index].format;
				color_space = formats[index].colorSpace;
				break;
			}
		}
	}
	vk.present_mode = present_mode_choose(modes, mode_count, vk.interval);
	/* Turned (Android's landscape on a phone whose own way up is portrait):
	the swapchain is the display's way up, its width and height the
	surface's swapped for a quarter turn, and the frames are drawn turned
	into it (present_turned), so that the compositor has nothing to turn
	and no SUBOPTIMAL to report. Without a way to turn them, the swapchain
	is the window's way up and the compositor turns it. */
	turns = vk.rotate && (capabilities.supportedTransforms & capabilities.currentTransform) ?
		transform_turns(capabilities.currentTransform) : 0;
	vk.swapchain_extent = capabilities.currentExtent;
	if (vk.swapchain_extent.width == 0xffffffffu)
	{
		size = __atomic_load_n(&vk.window_size, __ATOMIC_ACQUIRE);
		vk.swapchain_extent.width = (uint32_t)(size >> 32) ? (uint32_t)(size >> 32) : 640;
		vk.swapchain_extent.height = (uint32_t)size ? (uint32_t)size : 480;
	}
	else if (turns & 1)
	{
		vk.swapchain_extent.width = capabilities.currentExtent.height;
		vk.swapchain_extent.height = capabilities.currentExtent.width;
	}
#ifdef __ANDROID__
	/* display.render_scale: the swapchain smaller than the surface, which
	Android's compositor scales up to it, as the game's frames are its size
	(host_sdl.c's window size) */
	if (capabilities.currentExtent.width != 0xffffffffu && host_app_render_scale() < 1.0f)
	{
		vk.swapchain_extent.width = (uint32_t)(vk.swapchain_extent.width * host_app_render_scale() + 0.5f) & ~1u;
		vk.swapchain_extent.height = (uint32_t)(vk.swapchain_extent.height * host_app_render_scale() + 0.5f) & ~1u;
		if (vk.swapchain_extent.width < capabilities.minImageExtent.width)
			vk.swapchain_extent.width = capabilities.minImageExtent.width;
		if (vk.swapchain_extent.height < capabilities.minImageExtent.height)
			vk.swapchain_extent.height = capabilities.minImageExtent.height;
	}
#endif
	if (!vk.swapchain_extent.width || !vk.swapchain_extent.height)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	info.surface = vk.surface;
	/* (paced or bounded by the display, at most one frame waits for it
	while the next is drawn: three images, one on screen, one waiting, one
	drawn into. FIFO not paced by it (a display that says nothing of its
	presents): the least, two at least, so that the swapchain itself bounds
	the frames queued ahead of the display, beside the GPU's bound
	(xgpu_vulkan_pacing_frames_ahead). Else one more than the least, for
	the frames queued ahead. VRR: two may wait for it, so four, the render
	thread never held for an image while the display is slow to let one go) */
	info.minImageCount = capabilities.minImageCount + 1;
	if (vk.paced && vk.interval <= 1)
	{
		uint32_t least = vk.paced == XGPU_VULKAN_PACING_VARIABLE ? 4 : 3;

		info.minImageCount = capabilities.minImageCount > least ? capabilities.minImageCount : least;
	}
	else if (!vk.paced && vk.present_mode == VK_PRESENT_MODE_FIFO_KHR)
		info.minImageCount = capabilities.minImageCount > 2 ? capabilities.minImageCount : 2;
	/* (MAILBOX / IMMEDIATE: request at least 4 swapchain images so
	vkAcquireNextImageKHR never blocks waiting on an in-flight GPU frame) */
	if ((vk.present_mode == VK_PRESENT_MODE_MAILBOX_KHR || vk.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR) &&
		info.minImageCount < 4)
		info.minImageCount = 4;
	/* (display.frame_generation: one more, the drawn frame's, held for the
	presenting thread while the next frame's generated one is acquired) */
	vk.framegen_images = xgpu_vulkan_framegen_active();
	if (vk.framegen_images)
	{
		if (info.minImageCount < 4)
			info.minImageCount = 4;
		info.minImageCount++;
	}
	if (capabilities.maxImageCount && info.minImageCount > capabilities.maxImageCount)
		info.minImageCount = capabilities.maxImageCount;
	if (info.minImageCount > 8)
		info.minImageCount = 8;
	info.imageFormat = vk.swapchain_format;
	info.imageColorSpace = color_space;
	info.imageExtent = vk.swapchain_extent;
	info.imageArrayLayers = 1;
	info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
		info.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.preTransform = turns ? capabilities.currentTransform :
		(capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ?
		VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : capabilities.currentTransform;
	info.compositeAlpha = (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ?
		VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : (VkCompositeAlphaFlagBitsKHR)(capabilities.supportedCompositeAlpha &
		-capabilities.supportedCompositeAlpha);
	info.presentMode = vk.present_mode;
	info.clipped = VK_TRUE;
	info.oldSwapchain = old;
#ifdef VK_NV_low_latency2
	if (vk.low_latency2)
	{
		memset(&latency_create, 0, sizeof(latency_create));
		latency_create.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV;
		latency_create.pNext = info.pNext;
		latency_create.latencyModeEnable = VK_TRUE;
		info.pNext = &latency_create;
	}
#endif
	if (old)
	{
		/* (display.low_latency's thread let go of the one before first: a
		swapchain made from it must have it to itself, and the thread's
		calls on it, display timing's, crashed gamescope's layer on the Steam
		Deck as the new one was made) */
		(void)xgpu_vulkan_framegen_presented();
		reflex_swapchain_set(VK_NULL_HANDLE);
		xgpu_vulkan_pacing_swapchain(VK_NULL_HANDLE);
		vkDeviceWaitIdle(vk.device);
		for (index = 0; index < vk.swapchain_image_count; index++)
		{
			if (vk.presentable[index])
				vkDestroySemaphore(vk.device, vk.presentable[index], NULL);
			vk.presentable[index] = VK_NULL_HANDLE;
			if (vk.swapchain_views[index][0])
				vkDestroyImageView(vk.device, vk.swapchain_views[index][0], NULL);
			memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
		}
		vk.swapchain_direct = 0;
		vk.swapchain_target_format = XGPU_VULKAN_FORMAT_NONE;
	}
	result = vkCreateSwapchainKHR(vk.device, &info, NULL, &vk.swapchain);
	if (result < 0)
	{
		vk.swapchain = VK_NULL_HANDLE;
		vk.swapchain_image_count = 0;
		reflex_swapchain_set(VK_NULL_HANDLE);
		xgpu_vulkan_pacing_swapchain(VK_NULL_HANDLE);
		if (old)
			vkDestroySwapchainKHR(vk.device, old, NULL);
		if (result == VK_ERROR_SURFACE_LOST_KHR)
			surface_lost("vkCreateSwapchainKHR");
		else
			check(result, "vkCreateSwapchainKHR");
		return 0;
	}
	/* (the presents to the one before no longer waited for) */
	xgpu_vulkan_pacing_swapchain(vk.swapchain);
	reflex_swapchain_set(vk.swapchain);
	reflex_mode_update(1);
	if (old)
		vkDestroySwapchainKHR(vk.device, old, NULL);
	vk.swapchain_image_count = 8;
	vkGetSwapchainImagesKHR(vk.device, vk.swapchain, &vk.swapchain_image_count, vk.swapchain_images);
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	for (index = 0; index < vk.swapchain_image_count; index++)
		vkCreateSemaphore(vk.device, &semaphore, NULL, &vk.presentable[index]);
	vk.swapchain_direct = 0;
	vk.swapchain_target_format = XGPU_VULKAN_FORMAT_NONE;
	if (info.imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
	{
		uint8_t sc_fmt = vk.swapchain_format == VK_FORMAT_B8G8R8A8_UNORM ? XGPU_VULKAN_FORMAT_BGRA8 :
			vk.swapchain_format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? XGPU_VULKAN_FORMAT_RGB10A2 :
			vk.swapchain_format == VK_FORMAT_R16G16B16A16_SFLOAT ? XGPU_VULKAN_FORMAT_RGBA16F :
			XGPU_VULKAN_FORMAT_NONE;

		if (sc_fmt != XGPU_VULKAN_FORMAT_NONE)
		{
			int views_ok = 1;

			for (index = 0; index < vk.swapchain_image_count; index++)
			{
				VkImageViewCreateInfo view_info;

				memset(&view_info, 0, sizeof(view_info));
				view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
				view_info.image = vk.swapchain_images[index];
				view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
				view_info.format = vk.swapchain_format;
				view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				view_info.subresourceRange.levelCount = 1;
				view_info.subresourceRange.layerCount = 1;
				memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
				if (vkCreateImageView(vk.device, &view_info, NULL, &vk.swapchain_views[index][0]) != VK_SUCCESS)
				{
					views_ok = 0;
					break;
				}
				memset(&vk.swapchain_targets[index], 0, sizeof(vk.swapchain_targets[index]));
				vk.swapchain_targets[index].description.type = XGPU_VULKAN_IMAGE_2D;
				vk.swapchain_targets[index].description.format = sc_fmt;
				vk.swapchain_targets[index].description.usage = XGPU_VULKAN_USAGE_TARGET;
				vk.swapchain_targets[index].description.width = vk.swapchain_extent.width;
				vk.swapchain_targets[index].description.height = vk.swapchain_extent.height;
				vk.swapchain_targets[index].description.depth_or_layers = 1;
				vk.swapchain_targets[index].description.levels = 1;
				vk.swapchain_targets[index].description.samples = 1;
				vk.swapchain_targets[index].image = vk.swapchain_images[index];
				vk.swapchain_targets[index].format = vk.swapchain_format;
				vk.swapchain_targets[index].aspect = VK_IMAGE_ASPECT_COLOR_BIT;
				vk.swapchain_targets[index].attachments = vk.swapchain_views[index];
				vk.swapchain_targets[index].attachment_count = 4;
				vk.swapchain_targets[index].number = ++vk.image_number;
			}
			if (views_ok)
			{
				vk.swapchain_direct = 1;
				vk.swapchain_target_format = sc_fmt;
			}
			else
			{
				for (index = 0; index < vk.swapchain_image_count; index++)
				{
					if (vk.swapchain_views[index][0])
						vkDestroyImageView(vk.device, vk.swapchain_views[index][0], NULL);
					memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
				}
			}
		}
	}
	vk.swapchain_stale = 0;
	vk.swapchain_turns = turns;
	vk.surface_extent = capabilities.currentExtent;
	/* (the window's new size come: RESIZE_CHECKS done) */
	if (resize_told(capabilities.currentExtent))
		vk.resize_checks = 0;
	vk.surface_transform = capabilities.currentTransform;
	vk.suboptimal_presents = 0;
	hdr_metadata_set(1);
	host_logf(HOST_LOG_INFO, "vulkan: swapchain %ux%u, %u images, present mode %s, turned %d%s", vk.swapchain_extent.width,
		vk.swapchain_extent.height, vk.swapchain_image_count, present_mode_name(vk.present_mode), turns * 90,
		vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? ", HDR (scRGB)" : vk.hdr_output == XGPU_HDR_OUTPUT_PQ ? ", HDR (HDR10)" :
		swapchain_levels() == 1023.0f ? ", SDR 10-bit" : vk.deep_wanted ? ", SDR 8-bit (no 10-bit format), dithered" : "");
	return 1;
}

void xgpu_vulkan_window_resized(uint32_t width, uint32_t height)
{
	__atomic_store_n(&vk.window_size, (uint64_t)width << 32 | height, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_resized, 1, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_hidden(int hidden)
{
	__atomic_store_n(&vk.window_hidden, hidden ? 1 : 0, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_low_latency(int mode)
{
	__atomic_store_n(&vk.low_latency, (uint32_t)(mode >= 0 && mode <= 4 ? mode : 0), __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_interval(int interval)
{
	__atomic_store_n(&vk.interval_asked, (uint32_t)(interval > 0 ? (interval < 8 ? interval : 8) : 0) + 1,
		__ATOMIC_RELEASE);
}

/* 1 if the surface's extent or transform changed from the swapchain's
(which making it again mends) or the surface is lost */
static int surface_changed(void)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkResult result;

	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &capabilities);
	if (result == VK_ERROR_SURFACE_LOST_KHR)
	{
		surface_lost("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
		return 1;
	}
	if (!check(result, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
		return 1;
	return capabilities.currentTransform != vk.surface_transform ||
		(capabilities.currentExtent.width != 0xffffffffu &&
		(capabilities.currentExtent.width != vk.surface_extent.width ||
		capabilities.currentExtent.height != vk.surface_extent.height));
}

/* a SUBOPTIMAL present: surface_changed, else the present is fine as it is
(a compositor that turns or scales it), and the surface is asked again
only after SUBOPTIMAL_CHECKS more */
static int swapchain_changed(void)
{
	if (vk.suboptimal_presents++ % SUBOPTIMAL_CHECKS)
		return 0;
	return surface_changed();
}

void xgpu_vulkan_window_suspend(int suspended)
{
	if (!vk.device)
		return;
	if (suspended)
	{
		if (!vk.window_suspended && vk.surface_create)
			host_logf(HOST_LOG_INFO, "vulkan: the app is in the background: the window's surface is let go of");
		vk.window_suspended = 1;
		(void)xgpu_vulkan_framegen_presented();
		vkDeviceWaitIdle(vk.device);
		surface_forget();
		xgpu_vulkan_pipeline_cache_save();
		return;
	}
	if (vk.window_suspended)
		host_logf(HOST_LOG_INFO, "vulkan: the app is back: the window's surface is made again");
	vk.window_suspended = 0;
	vk.surface_failing = 1;
	surface_remake();
}

/* the frame turned for a swapchain made for the display's way up: the
turned image (the frame's own if it cannot be turned, and no later
swapchain is turned); the targets and visibility test as they were */
static struct xgpu_vulkan_image *present_turned(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth, *turned;
	uint32_t layer = vk.layer, views = vk.views;
	int test_active = vk.test_active;

	pass_end();
	vk.test_active = 0;
	turned = vk.rotate(image, vk.swapchain_turns);
	pass_end();
	vk.test_active = test_active;
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	if (turned)
		return turned;
	host_logf(HOST_LOG_WARN, "vulkan: the frame cannot be turned for the display: the compositor turns it");
	vk.rotate = NULL;
	vk.swapchain_stale = 1;
	return image;
}

/* the sharp upscale (display.render_scale's, "sharp bilinear"), on one
axis: the whole factor nearest scales the frame's pixels up by first, the
least that reaches the pixels it is shown at; 1 where it is shown at no
more than its own (linear alone, as a larger frame is scaled down) */
static uint32_t sharp_factor(uint32_t frame, uint32_t shown)
{
	return frame && shown > frame ? (shown + frame - 1) / frame : 1;
}

enum
{
	/* one linear blit (the frame shown at no more than its pixels) */
	SHARP_LINEAR,
	/* one nearest blit: each way a whole multiple of the frame (or its
	size) */
	SHARP_NEAREST,
	/* nearest by the factors into an image of their size, then linear
	from it: 480 rows shown at 2160 are 5 times 480, 2400, then 2160 */
	SHARP_PRESCALED,
};

/* how a frame of a size is shown at another (its factors each way) */
static int sharp_plan(uint32_t frame_width, uint32_t frame_height, uint32_t shown_width, uint32_t shown_height,
	uint32_t factors[2])
{
	factors[0] = sharp_factor(frame_width, shown_width);
	factors[1] = sharp_factor(frame_height, shown_height);
	if (frame_width * factors[0] == shown_width && frame_height * factors[1] == shown_height)
		return SHARP_NEAREST;
	return factors[0] == 1 && factors[1] == 1 ? SHARP_LINEAR : SHARP_PRESCALED;
}

/* the blit's source made ready for a sharp upscale to the blit's
destination: the filter it is blitted with, and for SHARP_PRESCALED the
frame scaled up by nearest into vk.sharp_image (kept, made larger only as
it must be), which is then the source; linear as before where that image
cannot be made */
static VkFilter present_sharp(VkCommandBuffer commands, struct xgpu_vulkan_image **image, VkImageBlit *blit)
{
	struct xgpu_vulkan_image_description description;
	const struct xgpu_vulkan_image *frame = *image;
	uint32_t factors[2], width, height;
	VkImageBlit nearest;
	int plan;

	/* (only for the render scale: "original" resolution scaling's 640x480
	stays as soft as it always was) */
	if (!vk.sharp_upscale || !__atomic_load_n(&vk.sharp_wanted, __ATOMIC_ACQUIRE))
		return VK_FILTER_LINEAR;
	plan = sharp_plan(frame->description.width, frame->description.height,
		(uint32_t)(blit->dstOffsets[1].x - blit->dstOffsets[0].x), (uint32_t)(blit->dstOffsets[1].y - blit->dstOffsets[0].y),
		factors);
	if (plan != SHARP_PRESCALED)
		return plan == SHARP_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	width = frame->description.width * factors[0];
	height = frame->description.height * factors[1];
	if (vk.sharp_image && (vk.sharp_image->description.format != frame->description.format ||
		vk.sharp_image->description.width < width || vk.sharp_image->description.height < height))
	{
		xgpu_vulkan_image_destroy(vk.sharp_image);
		vk.sharp_image = NULL;
	}
	if (!vk.sharp_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = frame->description.format;
		description.width = width;
		description.height = height;
		description.depth_or_layers = 1;
		description.levels = 1;
		vk.sharp_image = xgpu_vulkan_image_create(&description);
		if (!vk.sharp_image)
		{
			vk.sharp_upscale = 0;
			host_logf(HOST_LOG_WARN, "vulkan: no %ux%u image to scale the frame up sharply in: scaled up smoothly",
				width, height);
			return VK_FILTER_LINEAR;
		}
	}
	nearest = *blit;
	nearest.dstOffsets[0].x = nearest.dstOffsets[0].y = 0;
	nearest.dstOffsets[1].x = (int32_t)width;
	nearest.dstOffsets[1].y = (int32_t)height;
	vk.sharp_image->used = vk.serial;
	image_use(vk.sharp_image);
	image_written(vk.sharp_image);
	vkCmdBlitImage(commands, frame->image, VK_IMAGE_LAYOUT_GENERAL, vk.sharp_image->image, VK_IMAGE_LAYOUT_GENERAL, 1,
		&nearest, VK_FILTER_NEAREST);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_READ_BIT);
	blit->srcOffsets[1].x = (int32_t)width;
	blit->srcOffsets[1].y = (int32_t)height;
	*image = vk.sharp_image;
	return VK_FILTER_LINEAR;
}

void xgpu_vulkan_image_stretch(struct xgpu_vulkan_image *source, const int32_t from[4],
	struct xgpu_vulkan_image *destination, const int32_t to[4])
{
	struct xgpu_vulkan_image_description description;
	VkCommandBuffer commands;
	VkImageBlit blit, nearest;
	VkFilter filter = VK_FILTER_LINEAR;
	uint32_t factors[2], width, height;
	int plan = SHARP_LINEAR;

	if (!source || !destination || source == destination || source->transient || destination->transient ||
		(source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || source->description.samples > 1 ||
		destination->description.samples > 1 || from[0] < 0 || from[1] < 0 || to[0] < 0 || to[1] < 0 ||
		from[2] <= from[0] || from[3] <= from[1] || to[2] <= to[0] || to[3] <= to[1] ||
		from[2] > (int32_t)source->description.width || from[3] > (int32_t)source->description.height ||
		to[2] > (int32_t)destination->description.width || to[3] > (int32_t)destination->description.height)
		return;
	vk.aside_allowed = 1;
	commands = main_commands();
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[0].x = from[0];
	blit.srcOffsets[0].y = from[1];
	blit.srcOffsets[1].x = from[2];
	blit.srcOffsets[1].y = from[3];
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = to[0];
	blit.dstOffsets[0].y = to[1];
	blit.dstOffsets[1].x = to[2];
	blit.dstOffsets[1].y = to[3];
	blit.dstOffsets[1].z = 1;
	source->used = destination->used = vk.serial;
	image_use(source);
	image_use(destination);
	image_written(destination);
	/* (sharply where the options allow it, as present_sharp scales a
	frame: nearest by whole multiples, then linear) */
	if (vk.sharp_upscale)
		plan = sharp_plan((uint32_t)(from[2] - from[0]), (uint32_t)(from[3] - from[1]), (uint32_t)(to[2] - to[0]),
			(uint32_t)(to[3] - to[1]), factors);
	if (plan == SHARP_NEAREST)
		filter = VK_FILTER_NEAREST;
	else if (plan == SHARP_PRESCALED)
	{
		width = (uint32_t)(from[2] - from[0]) * factors[0];
		height = (uint32_t)(from[3] - from[1]) * factors[1];
		if (vk.view_sharp_image && (vk.view_sharp_image->description.format != source->description.format ||
			vk.view_sharp_image->description.width < width || vk.view_sharp_image->description.height < height))
		{
			xgpu_vulkan_image_destroy(vk.view_sharp_image);
			vk.view_sharp_image = NULL;
		}
		if (!vk.view_sharp_image)
		{
			memset(&description, 0, sizeof(description));
			description.type = XGPU_VULKAN_IMAGE_2D;
			description.format = source->description.format;
			description.width = width;
			description.height = height;
			description.depth_or_layers = 1;
			description.levels = 1;
			vk.view_sharp_image = xgpu_vulkan_image_create(&description);
		}
		if (vk.view_sharp_image)
		{
			nearest = blit;
			nearest.dstOffsets[0].x = nearest.dstOffsets[0].y = 0;
			nearest.dstOffsets[1].x = (int32_t)width;
			nearest.dstOffsets[1].y = (int32_t)height;
			vk.view_sharp_image->used = vk.serial;
			image_use(vk.view_sharp_image);
			image_written(vk.view_sharp_image);
			vkCmdBlitImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, vk.view_sharp_image->image,
				VK_IMAGE_LAYOUT_GENERAL, 1, &nearest, VK_FILTER_NEAREST);
			barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
			blit.srcOffsets[0].x = blit.srcOffsets[0].y = 0;
			blit.srcOffsets[1].x = (int32_t)width;
			blit.srcOffsets[1].y = (int32_t)height;
			vkCmdBlitImage(commands, vk.view_sharp_image->image, VK_IMAGE_LAYOUT_GENERAL, destination->image,
				VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
			image_transfer_done(commands, destination, source);
			return;
		}
	}
	vkCmdBlitImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination->image, VK_IMAGE_LAYOUT_GENERAL, 1,
		&blit, filter);
	image_transfer_done(commands, destination, source);
}

/* the levels a channel of the SDR swapchain's format is dithered to: 255
for 8 bits, 1023 for 10; 0 for any other (an sRGB format, which the blit
encodes, or fewer bits: not dithered) */
static float swapchain_levels(void)
{
	switch (vk.swapchain_format)
	{
	case VK_FORMAT_B8G8R8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
		return 255.0f;
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
	case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
		return 1023.0f;
	default:
		return 0.0f;
	}
}

/* the frame is shown smaller than it is (supersampling) either way: the
last pass scales it down by its area (#1117), where a linear blit would
skip texels, and in light (#1224), where a blit, 2's too, would average the
codes */
static int present_area_scaled(const struct xgpu_vulkan_image *image, uint32_t width, uint32_t height)
{
	return image->description.width > width || image->description.height > height;
}

/* The frame's last pass for the swapchain (#1108), at the picture's size
in it (width, height): what it is drawn with (output) and into (format), 0
where it is not wanted. An HDR swapchain's frame is always encoded (10-bit
PQ dithered, scRGB's half floats not). An SDR frame is drawn where
display.gamma curves it or display.color_filter shifts it, or where it has more bits than the swapchain (the
half floats of display.hdr "on" over an SDR display, display.output_depth's
RGBA16), and dithered then;
an 8-bit frame at gamma 1 is the swapchain's codes already, which a dither
could only add noise to: blitted as before, byte for byte, unless it is
scaled down (present_area_scaled). The pass scales
the frame as present_sharp's blits would (its factors), so the dither's
pattern is drawn at the swapchain's own pixels. */
static int present_output(const struct xgpu_vulkan_image *image, uint32_t width, uint32_t height,
	struct xgpu_vulkan_output *output, uint8_t *format)
{
	uint32_t bits = __atomic_load_n(&vk.gamma_setting, __ATOMIC_ACQUIRE);
	float gamma;
	int filtered;

	memcpy(&gamma, &bits, sizeof(gamma));
	memset(output, 0, sizeof(*output));
	output->width = width;
	output->height = height;
	output->factors[0] = output->factors[1] = 1;
	output->power = 1.0f;
	/* (display.color_filter: the pass drawn for it, SDR or HDR) */
	filtered = xgpu_hdr_color_filter_rows(__atomic_load_n(&vk.color_filter_setting, __ATOMIC_ACQUIRE), output->filter);
	if (vk.sharp_upscale && __atomic_load_n(&vk.sharp_wanted, __ATOMIC_ACQUIRE))
		(void)sharp_plan(image->description.width, image->description.height, width, height, output->factors);
	switch (vk.hdr_output)
	{
	case XGPU_HDR_OUTPUT_PQ:
		*format = XGPU_VULKAN_FORMAT_RGB10A2;
		output->levels = 1023.0f;
		return 1;
	case XGPU_HDR_OUTPUT_SCRGB:
		*format = XGPU_VULKAN_FORMAT_RGBA16F;
		return 1;
	default:
		break;
	}
	output->levels = swapchain_levels();
	*format = output->levels == 1023.0f ? XGPU_VULKAN_FORMAT_RGB10A2 : XGPU_VULKAN_FORMAT_BGRA8;
	if (gamma > 0.0f && gamma != 1.0f)
		output->power = 1.0f / gamma;
	return output->power != 1.0f || filtered ||
		(output->levels > 0.0f && image->description.format != XGPU_VULKAN_FORMAT_BGRA8) ||
		present_area_scaled(image, width, height);
}

/* the frame's last pass drawn (the options' encode, into an image of its
own of the output's size and format); the targets and visibility test as
they were. Where it cannot be: an HDR swapchain's frame NULL (logged; the
swapchain is SDR from then on, and the display told it shows no HDR), an
SDR one's the frame itself, as drawn. */
static struct xgpu_vulkan_image *present_last_into(struct xgpu_vulkan_image *image, const struct xgpu_vulkan_output *output,
	uint8_t format, struct xgpu_vulkan_image *target)
{
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth, *drawn;
	uint32_t layer = vk.layer, views = vk.views;
	int test_active = vk.test_active;
	struct xgpu_hdr_frame frame;

	xgpu_vulkan_hdr_frame(&frame);
	pass_end();
	vk.test_active = 0;
	drawn = target && vk.encode_into ? vk.encode_into(image, &frame, format, output, target) :
		vk.encode(image, &frame, format, output);
	pass_end();
	vk.test_active = test_active;
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	if (drawn)
		return drawn;
	if (vk.hdr_output == XGPU_HDR_OUTPUT_SDR)
		return image;
	host_logf(HOST_LOG_WARN, "vulkan: the frame cannot be encoded for the HDR swapchain: the window is SDR");
	vk.encode = NULL;
	vk.encode_into = NULL;
	vk.swapchain_stale = 1;
	return NULL;
}

static struct xgpu_vulkan_image *present_last(struct xgpu_vulkan_image *image, const struct xgpu_vulkan_output *output,
	uint8_t format)
{
	return present_last_into(image, output, format, NULL);
}

/* the picture's rectangle in the swapchain: letterboxed to the image's
shape, in the window as it is seen (the swapchain and the image turned
back): centered, or at the top of a taller window, as the game says
(d3d8_device.c's picture_top_in: display.picture_position, a portrait
window); then turned with the frame */
static void present_rectangle(const struct xgpu_vulkan_image *image, int turns, uint32_t *x, uint32_t *y,
	uint32_t *width, uint32_t *height)
{
	uint32_t window_width = turns & 1 ? vk.swapchain_extent.height : vk.swapchain_extent.width;
	uint32_t window_height = turns & 1 ? vk.swapchain_extent.width : vk.swapchain_extent.height;
	uint32_t image_width = turns & 1 ? image->description.height : image->description.width;
	uint32_t image_height = turns & 1 ? image->description.width : image->description.height;
	int top;

	*width = window_width;
	*height = (uint32_t)((uint64_t)*width * image_height / image_width);
	if (*height > window_height)
	{
		*height = window_height;
		*width = (uint32_t)((uint64_t)*height * image_width / image_height);
	}
	*x = (window_width - *width) / 2;
	top = __atomic_load_n(&vk.picture_top, __ATOMIC_ACQUIRE);
	*y = !top ? (window_height - *height) / 2 : (uint32_t)(top - 1) < window_height - *height ?
		(uint32_t)(top - 1) : window_height - *height;
	rectangle_turned(turns, window_width, window_height, x, y, width, height);
}

/* (render thread) display.frame_generation's presenting thread's last
present done, its result taken as one of this thread's would be */
static void framegen_presented(void)
{
	VkResult result = xgpu_vulkan_framegen_presented();

	if (result == VK_ERROR_SURFACE_LOST_KHR)
		surface_lost("vkQueuePresentKHR");
	else if (result == VK_ERROR_OUT_OF_DATE_KHR)
		vk.swapchain_stale = 1;
	else if (result != VK_SUBOPTIMAL_KHR)
		check(result, "vkQueuePresentKHR");
}

/* the image shown in the window: letterboxed into a swapchain image
(cleared black), then presented. 0 if nothing is presented: no surface (the
app in the background, the window not back yet), a swapchain that cannot
be made; the caller then submits the frame's work itself. how:
PRESENT_LATER, the drawn frame after a generated one
(display.frame_generation), its present left to the presenting thread,
which makes it half a frame's interval after the generated one's
(xgpu_vulkan_framegen.c); PRESENT_ENCODED, an image of the frame's last
pass already (frame_encoded's), copied as it is; PRESENT_GENERATED, a
generated frame, counted once presented (host_render_stream_frame_generated:
the frames shown that the game did not draw, for its frame rates) */
#define PRESENT_LATER 1
#define PRESENT_ENCODED 2
#define PRESENT_GENERATED 4
static uint64_t present(struct xgpu_vulkan_image *image, int frame, int how)
{
	int later = (how & PRESENT_LATER) != 0, encoded = (how & PRESENT_ENCODED) != 0;
	int trace = host_load_trace_detail_enabled();
	VkSemaphore acquired;
	VkCommandBuffer commands;
	VkImageMemoryBarrier transition;
	VkClearColorValue black;
	VkImageSubresourceRange whole;
	VkImageBlit blit;
	VkFilter filter;
	struct xgpu_vulkan_image *drawn;
	VkPresentInfoKHR info;
	VkResult result;
	struct xgpu_vulkan_output output;
	uint32_t index, width = 0, height = 0, x = 0, y = 0;
	uint8_t format;
	int turns = 0, copied = 0, fifo, direct_encode = 0;

	uint64_t serial;

	if (__atomic_load_n(&vk.window_hidden, __ATOMIC_ACQUIRE) || (!vk.surface && !surface_remake()))
		return 0;
	window_changes();
	/* (display.output_depth: a 16-bit frame wants a 10-bit swapchain, an
	8-bit one the 8 bits it had; made again as that changes) */
	if (image && !encoded && (image->description.format == XGPU_VULKAN_FORMAT_RGBA16) != vk.deep_wanted)
	{
		vk.deep_wanted = image->description.format == XGPU_VULKAN_FORMAT_RGBA16;
		if (vk.swapchain)
			vk.swapchain_stale = 1;
	}
	/* (a resize's new size, told late: RESIZE_CHECKS) */
	if (vk.resize_checks && vk.swapchain && !vk.swapchain_stale && !(--vk.resize_checks % RESIZE_CHECK_EVERY))
	{
		if (surface_changed())
			vk.swapchain_stale = 1;
		if (!vk.surface)
			return 0;
	}
	if (vk.swapchain_stale || !vk.swapchain)
	{
		if (!swapchain_make())
			return 0;
	}
	if (image && !encoded && vk.swapchain_turns && vk.rotate)
	{
		image = present_turned(image);
		/* (none if it could not be turned: vk.rotate is let go of) */
		turns = vk.rotate ? vk.swapchain_turns : 0;
	}
	/* (the picture's rectangle; the frame's last pass drawn at its size,
	which the blit below then copies 1:1) */
	if (image)
		present_rectangle(image, turns, &x, &y, &width, &height);
	if (encoded)
		copied = 1;
	else if (image && vk.encode && width && height && present_output(image, width, height, &output, &format))
	{
		if (!vk.deferred && vk.encode_into && vk.swapchain_direct && !x && !y &&
			width == vk.swapchain_extent.width && height == vk.swapchain_extent.height &&
			format == vk.swapchain_target_format)
			direct_encode = 1;
		else
		{
			struct xgpu_vulkan_image *frame_image = image;

			image = present_last(image, &output, format);
			if (!image)
				return 0;
			copied = image != frame_image;
		}
	}
	/* (with FIFO a wait for the image, or in the present, is the display's
	pacing, not the thread's work (xgpu_vulkan_pacing_display_blocking);
	mailbox's and immediate's are not the display's) */
	fifo = vk.present_mode == VK_PRESENT_MODE_FIFO_KHR || vk.present_mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
	/* Wave 57 / Wave 18A: Under FIFO (vsync) or <4 swapchain images, vkAcquireNextImageKHR
	 * can block waiting on display scanout, so submit recorded offscreen work before acquire.
	 * Under MAILBOX / IMMEDIATE with >=4 swapchain images, acquire is non-blocking and
	 * coalescing the frame into a single submission avoids an extra vkQueueSubmit, command
	 * pool reset, and full-pipeline ALL_COMMANDS barrier every frame (HALO_VULKAN_SPLIT_ACQUIRE
	 * overrides: 1 always split, 0 never split). */
	{
		static int split_env = -2;
		int split_acquire;

		if (split_env < -1)
		{
			const char *asked = getenv("HALO_VULKAN_SPLIT_ACQUIRE");

			split_env = !asked || !*asked ? -1 : atoi(asked) > 0 ? 1 : 0;
		}
		split_acquire = split_env >= 0 ? split_env : (fifo || vk.swapchain_image_count < 4);
		if (split_acquire && vk.recording)
		{
			uint64_t reflex_id = (uint64_t)host_render_stream_frame_playing();

			if (!reflex_id)
				reflex_id = vk.frame + 1ull;
			vk.reflex_frame_id = reflex_id;
			vk.reflex_submit_oob = (how & PRESENT_GENERATED) != 0;
			submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
			vk.reflex_submit_oob = 0;
			/* (the slot's semaphore free: the recording begun, which waits for the
			slot's last submission) */
			if (trace)
				host_load_trace("vulkan.present.slot.begin", "");
			commands = main_commands();
			if (trace)
				host_load_trace("vulkan.present.slot.end", "");
			barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
		}
		else
		{
			/* (the slot's semaphore free: the recording begun, which waits for the
			slot's last submission) */
			if (trace)
				host_load_trace("vulkan.present.slot.begin", "");
			commands = main_commands();
			if (trace)
				host_load_trace("vulkan.present.slot.end", "");
		}
	}
	acquired = vk.acquired[vk.serial % SLOTS];
	if (trace)
		host_load_trace("vulkan.acquire.begin", "");
	/* (in parts, never for good: a swapchain that gives no image for
	seconds is noted, and display.low_latency's thread stops waiting for its
	presents, which might be what holds it, xgpu_vulkan_pacing_silence) */
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(1);
	{
		uint64_t waited = 0;

		for (;;)
		{
			/* (each part one at a time with the presenting thread's present,
			which may be what frees an image) */
			xgpu_vulkan_framegen_queue_lock();
			result = xgpu_vulkan_pacing_acquire(vkAcquireNextImageKHR, vk.device, vk.swapchain, ACQUIRE_PART_NS,
				acquired, &index);
			xgpu_vulkan_framegen_queue_unlock();
			if (result != VK_TIMEOUT && result != VK_NOT_READY)
				break;
			waited += ACQUIRE_PART_NS;
			if (waited == ACQUIRE_STALL_NS)
			{
				host_logf(HOST_LOG_WARN, "vulkan: the swapchain has given no image for %llu ms",
					(unsigned long long)(waited / 1000000ull));
				xgpu_vulkan_pacing_silence();
			}
		}
	}
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(0);
	if (trace)
		host_load_trace("vulkan.acquire.end", "result=%d", result);
	if (result == VK_ERROR_OUT_OF_DATE_KHR)
	{
		vk.swapchain_stale = 1;
		return 0;
	}
	if (result == VK_ERROR_SURFACE_LOST_KHR)
	{
		surface_lost("vkAcquireNextImageKHR");
		return 0;
	}
	if (!check(result, "vkAcquireNextImageKHR"))
		return 0;
	memset(&whole, 0, sizeof(whole));
	whole.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	whole.levelCount = 1;
	whole.layerCount = 1;
	if (direct_encode)
	{
		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.srcAccessMask = 0;
		transition.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = vk.swapchain_images[index];
		transition.subresourceRange = whole;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &transition);
		drawn = present_last_into(image, &output, format, &vk.swapchain_targets[index]);
		if (drawn == &vk.swapchain_targets[index])
		{
			commands = main_commands();
			transition.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			transition.dstAccessMask = 0;
			transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			transition.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &transition);
		}
		else
		{
			direct_encode = 0;
			if (!drawn)
				return 0;
			image = drawn;
			commands = main_commands();
		}
	}
	if (!direct_encode)
	{
		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.srcAccessMask = 0;
		transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = vk.swapchain_images[index];
		transition.subresourceRange = whole;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
			&transition);
		/* black about the picture: not where the picture covers the window (a
		clear is a job of its own on a tile-based GPU, of every tile, each
		frame) */
		if (!image || x || y || width != vk.swapchain_extent.width || height != vk.swapchain_extent.height)
		{
			memset(&black, 0, sizeof(black));
			black.float32[3] = 1.0f;
			vkCmdClearColorImage(commands, vk.swapchain_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
			barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_TRANSFER_WRITE_BIT);
		}
		if (image)
		{
			/* (into the picture's rectangle: the last pass's image copied 1:1) */
			memset(&blit, 0, sizeof(blit));
			blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
			blit.srcOffsets[1].x = (int32_t)image->description.width;
			blit.srcOffsets[1].y = (int32_t)image->description.height;
			blit.srcOffsets[1].z = 1;
			blit.dstOffsets[0].x = (int32_t)x;
			blit.dstOffsets[0].y = (int32_t)y;
			blit.dstOffsets[1].x = (int32_t)(x + width);
			blit.dstOffsets[1].y = (int32_t)(y + height);
			blit.dstOffsets[1].z = 1;
			image->used = vk.serial;
			image_use(image);
			/* (the last pass's image: copied pixel for pixel; else, smaller
			than it is shown: scaled up sharply, from an image of its own where
			it is not by whole multiples) */
			drawn = image;
			filter = copied ? VK_FILTER_NEAREST : present_sharp(commands, &image, &blit);
			vkCmdBlitImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, vk.swapchain_images[index],
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
			/* (what draws or copies into the frame's image again, the next
			frame's, comes after this, and after its scaling up into another:
			"the transfers a pass waits for") */
			image_read_done(commands, drawn);
		}
		transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.dstAccessMask = 0;
		transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		transition.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL,
			1, &transition);
	}
	if (vk.gpu_time_present)
	{
		vk.gpu_time_present = 0;
		gpu_time_end_into(main_commands());
	}
	{
		uint64_t reflex_id = (uint64_t)host_render_stream_frame_playing();

		if (!reflex_id)
			reflex_id = vk.frame + 1ull;
		vk.reflex_frame_id = reflex_id;
		vk.reflex_submit_oob = (how & PRESENT_GENERATED) != 0;
	}
	if (trace)
		host_load_trace("vulkan.present.submit.begin", "");
	serial = submit(acquired, vk.presentable[index]);
	if (frame)
		host_render_stream_frame_ready();
	vk.reflex_submit_oob = 0;
	if (trace)
		host_load_trace("vulkan.present.submit.end", "");
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	info.waitSemaphoreCount = 1;
	info.pWaitSemaphores = &vk.presentable[index];
	info.swapchainCount = 1;
	info.pSwapchains = &vk.swapchain;
	info.pImageIndices = &index;
	/* (display.frame_generation: the drawn frame's present held for the
	presenting thread, after the generated one's; every other present after
	the thread's last) */
	if (later)
	{
		xgpu_vulkan_framegen_present_later(vkQueuePresentKHR, vk.queue, &info, serial, vk.reflex_frame_id);
		host_load_trace("vulkan.present.return", "result=held image=%d", image != NULL);
		return serial;
	}
	xgpu_vulkan_pacing_display_blocking(1);
	framegen_presented();
	xgpu_vulkan_pacing_display_blocking(0);
	if (trace)
		host_load_trace("vulkan.queue_present.begin", "");
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(1);
	xgpu_vulkan_framegen_queue_lock();
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
		reflex_marker(vk.swapchain, vk.reflex_frame_id, (how & PRESENT_GENERATED) ?
			VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_START_NV : VK_LATENCY_MARKER_PRESENT_START_NV);
#endif
	result = xgpu_vulkan_pacing_present(vkQueuePresentKHR, vk.queue, &info, frame, serial);
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
		reflex_marker(vk.swapchain, vk.reflex_frame_id, (how & PRESENT_GENERATED) ?
			VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_END_NV : VK_LATENCY_MARKER_PRESENT_END_NV);
#endif
	xgpu_vulkan_framegen_queue_unlock();
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(0);
	if (trace)
		host_load_trace("vulkan.queue_present.end", "result=%d", result);
	host_load_trace("vulkan.present.return", "result=%d image=%d", result, image != NULL);
	if ((how & PRESENT_GENERATED) && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
		host_render_stream_frame_generated();
	if (result == VK_ERROR_SURFACE_LOST_KHR)
		surface_lost("vkQueuePresentKHR");
	else if (result == VK_ERROR_OUT_OF_DATE_KHR || (result == VK_SUBOPTIMAL_KHR && swapchain_changed()))
		vk.swapchain_stale = 1;
	else
		check(result, "vkQueuePresentKHR");
	return serial;
}

int xgpu_vulkan_loading_resources(int window)
{
	return vk.loading_image && (!window || (vk.surface && vk.swapchain));
}

void xgpu_vulkan_loading_art(void *context, const uint8_t *rgba)
{
	(void)context;
	loading_art_set(&vk.loading_art, rgba);
}

void xgpu_vulkan_loading_art_source(void *context, const uint8_t *rgba)
{
	(void)context;
	loading_art_source(&vk.loading_art, rgba);
}

void xgpu_vulkan_loading_scene(void *context, const void *data, uint32_t bytes)
{
	(void)context;
	loading_art_scene(&vk.loading_art, bytes ? data : NULL, bytes);
}

void xgpu_vulkan_loading_progress(void *context, float progress)
{
	(void)context;
	loading_art_progress(&vk.loading_art, progress);
}

void xgpu_vulkan_loading_mode(void *context, int follow_progress)
{
	(void)context;
	loading_art_follow(&vk.loading_art, follow_progress ? 1u : 0u);
}

void xgpu_vulkan_loading_caption(void *context, const unsigned char *coverage, uint32_t width, uint32_t height)
{
	(void)context;
	loading_art_caption(&vk.loading_art, coverage, width, height);
}

void xgpu_vulkan_loading_stereo(int stereo)
{
	loading_art_stereo(&vk.loading_art, stereo ? 1u : 0u);
}

int xgpu_vulkan_loading_stereo_drawn(void)
{
	return vk.loading_stereo_drawn;
}

void xgpu_vulkan_loading_eyes(const float left[3], const float right[3])
{
	loading_art_stereo_eyes(&vk.loading_art, left, right);
}

float xgpu_vulkan_loading_stereo_tangent(void)
{
	return loading_art_stereo_tangent(&vk.loading_art);
}

/* the loading frame's width for the window (its swapchain as it is shown:
turned for a turned screen), loading_art_width's */
uint32_t xgpu_vulkan_loading_frame_width(void)
{
	uint32_t width = vk.swapchain_extent.width, height = vk.swapchain_extent.height;

	if (vk.swapchain_turns && vk.rotate)
	{
		width = vk.swapchain_extent.height;
		height = vk.swapchain_extent.width;
	}
	loading_art_width(&vk.loading_art, width, height);
	return loading_art_frame_width(&vk.loading_art);
}

/* and its height: the screen's rows, where the loading screen draws its
sharp frame (loading_art_hd), else 480 */
uint32_t xgpu_vulkan_loading_frame_height(void)
{
	return loading_art_frame_height(&vk.loading_art);
}

/* the window's size as it is shown (turned for a turned screen), where the
loading screen has a caption, which is drawn at its pixels (the frame
scaled up to them under it); else 0 */
int xgpu_vulkan_loading_caption_size(uint32_t *width, uint32_t *height)
{
	*width = vk.swapchain_extent.width;
	*height = vk.swapchain_extent.height;
	if (vk.swapchain_turns && vk.rotate)
	{
		*width = vk.swapchain_extent.height;
		*height = vk.swapchain_extent.width;
	}
	return vk.loading_art.caption && *width && *height && *width <= 16384 && *height <= 16384;
}

/* The loading screen's caption drawn over the frame `pixels` (the last
render's) where it was scaled into the loading image, `width` by `height`
at x, y: at the image's pixels (loading_art_caption_shown). */
static void loading_caption_draw(const uint8_t *pixels, uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;
	unsigned int left, top, tile_width, tile_height;
	const uint8_t *tile = loading_art_caption_shown(&vk.loading_art, pixels, width, height, &left, &top,
		&tile_width, &tile_height);
	VkCommandBuffer commands;
	VkImageBlit blit;

	if (!tile)
		return;
	if (vk.loading_caption_image && (vk.loading_caption_image->description.width < tile_width ||
		vk.loading_caption_image->description.height < tile_height))
	{
		xgpu_vulkan_image_destroy(vk.loading_caption_image);
		vk.loading_caption_image = NULL;
	}
	if (!vk.loading_caption_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = tile_width;
		description.height = tile_height;
		description.depth_or_layers = description.levels = 1;
		vk.loading_caption_image = xgpu_vulkan_image_create(&description);
		if (!vk.loading_caption_image)
			return;
	}
	pass_end();
	xgpu_vulkan_image_upload(vk.loading_caption_image, 0, 0, 0, 0, 0, tile_width, tile_height, 1, tile,
		tile_width * 4, 0);
	commands = main_commands();
	/* (a blit of the same size: pixel for pixel, the image's channels'
	order made the loading image's) */
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[1].x = (int32_t)tile_width;
	blit.srcOffsets[1].y = (int32_t)tile_height;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = (int32_t)(x + left);
	blit.dstOffsets[0].y = (int32_t)(y + top);
	blit.dstOffsets[1].x = (int32_t)(x + left + tile_width);
	blit.dstOffsets[1].y = (int32_t)(y + top + tile_height);
	blit.dstOffsets[1].z = 1;
	vk.loading_caption_image->used = vk.loading_image->used = vk.serial;
	image_use(vk.loading_caption_image);
	image_use(vk.loading_image);
	image_written(vk.loading_image);
	vkCmdBlitImage(commands, vk.loading_caption_image->image, VK_IMAGE_LAYOUT_GENERAL, vk.loading_image->image,
		VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
	image_transfer_done(commands, vk.loading_image, vk.loading_caption_image);
}

/* ---------- the loading screen's sharp frame drawn by the GPU */

/* an image of the loading screen's of a size and format: kept, or made
again (*made then 1); 0 without it */
static int loading_image_fit(struct xgpu_vulkan_image **image, uint32_t width, uint32_t height, uint8_t format,
	uint8_t usage, int *made)
{
	struct xgpu_vulkan_image_description description;

	if (*image && (*image)->description.width == width && (*image)->description.height == height &&
		(*image)->description.format == format)
		return 1;
	xgpu_vulkan_image_destroy(*image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = usage;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	*image = xgpu_vulkan_image_create(&description);
	if (made)
		*made = 1;
	return *image != NULL;
}

static void loading_gpu_images_free(void)
{
	xgpu_vulkan_image_destroy(vk.loading_dynamic);
	xgpu_vulkan_image_destroy(vk.loading_table);
	xgpu_vulkan_image_destroy(vk.loading_still);
	xgpu_vulkan_image_destroy(vk.loading_words);
	xgpu_vulkan_image_destroy(vk.loading_source);
	xgpu_vulkan_image_destroy(vk.loading_caption_texels);
	xgpu_vulkan_image_destroy(vk.loading_frame);
	vk.loading_dynamic = vk.loading_table = vk.loading_still = vk.loading_words = vk.loading_source = NULL;
	vk.loading_caption_texels = vk.loading_frame = NULL;
	vk.loading_still_serial = vk.loading_steps = vk.loading_caption_serial = 0;
	vk.loading_table_valid = 0;
	free(vk.loading_staging);
	vk.loading_staging = NULL;
}

int xgpu_vulkan_loading_check(const uint8_t **pixels, uint32_t *width, uint32_t *height)
{
	const struct loading_art_hd *hd = &vk.loading_art.hd;

	if (!hd->check || !loading_art_hd_gpu_drawn(&vk.loading_art) || !hd->output)
		return 0;
	*pixels = hd->output;
	*width = hd->width;
	*height = hd->height;
	return 1;
}

/* a blit of an image's whole into a rectangle of another, filtered */
static void loading_blit(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into, uint32_t x, uint32_t y,
	uint32_t width, uint32_t height)
{
	VkCommandBuffer commands;
	VkImageBlit blit;

	pass_end();
	commands = main_commands();
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[1].x = (int32_t)from->description.width;
	blit.srcOffsets[1].y = (int32_t)from->description.height;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = (int32_t)x;
	blit.dstOffsets[0].y = (int32_t)y;
	blit.dstOffsets[1].x = (int32_t)(x + width);
	blit.dstOffsets[1].y = (int32_t)(y + height);
	blit.dstOffsets[1].z = 1;
	from->used = into->used = vk.serial;
	image_use(from);
	image_use(into);
	image_written(into);
	vkCmdBlitImage(commands, from->image, VK_IMAGE_LAYOUT_GENERAL, into->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
		VK_FILTER_LINEAR);
	image_transfer_done(commands, into, from);
}

/* The sharp frame (the last render left it to the GPU) drawn into the
loading image, width by height: its textures brought up to date (the
table once, the still layers once a load, the trail at each step), the
frame drawn (into the image where it is the frame's size and has no
caption, else into a frame of its own, scaled into the image as the
processor's frame is), the caption over it at the image's pixels. 0 if it
cannot be. */
static int loading_gpu_draw(uint32_t width, uint32_t height)
{
	struct loading_art *art = &vk.loading_art;
	struct loading_art_hd *hd = &art->hd;
	struct xgpu_vulkan_image *images[4], *target;
	float uniforms[5][4];
	int32_t rectangle[4];
	uint32_t frame_width = hd->width, frame_height = hd->height, fit_width, fit_height, x, y;
	int made = 0, framed;

	if (!loading_image_fit(&vk.loading_table, LOADING_ART_GPU_TABLE_WIDTH, LOADING_ART_GPU_TABLE_HEIGHT,
		XGPU_VULKAN_FORMAT_RGBA8, XGPU_VULKAN_USAGE_SAMPLED, &made))
		return 0;
	if (made || !vk.loading_table_valid)
	{
		static uint8_t table[LOADING_ART_GPU_TABLE_WIDTH * LOADING_ART_GPU_TABLE_HEIGHT * 4];

		loading_art_hd_table(art, table);
		pass_end();
		xgpu_vulkan_image_upload(vk.loading_table, 0, 0, 0, 0, 0, LOADING_ART_GPU_TABLE_WIDTH,
			LOADING_ART_GPU_TABLE_HEIGHT, 1, table, LOADING_ART_GPU_TABLE_WIDTH * 4, 0);
		vk.loading_table_valid = 1;
	}
	/* (the still layers: the scene's packed, or the picture resampled) */
	made = 0;
	if (!loading_image_fit(&vk.loading_still, frame_width, frame_height, XGPU_VULKAN_FORMAT_RGBA8,
		XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET, &made))
		return 0;
	if (made)
		vk.loading_still_serial = 0;
	if (vk.loading_still_serial != hd->serial)
	{
		unsigned int left, top, right, bottom;
		const uint8_t *words = loading_art_hd_words(art, &left, &top, &right, &bottom);

		if (hd->packed_ready)
		{
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_still, 0, 0, 0, 0, 0, frame_width, frame_height, 1, hd->packed,
				frame_width * 4, 0);
			loading_art_hd_packed_done(art);
		}
		else if (hd->picture)
		{
			const uint8_t *picture = art->source ? art->source : art->picture;
			uint32_t picture_width = art->source ? LOADING_ART_SOURCE_WIDTH : LOADING_ART_WIDTH;
			uint32_t picture_height = art->source ? LOADING_ART_SOURCE_HEIGHT : LOADING_ART_HEIGHT;
			float picture_uniforms[5][4];

			if (!loading_image_fit(&vk.loading_source, picture_width, picture_height, XGPU_VULKAN_FORMAT_RGBA8,
				XGPU_VULKAN_USAGE_SAMPLED, NULL))
				return 0;
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_source, 0, 0, 0, 0, 0, picture_width, picture_height, 1, picture,
				picture_width * 4, 0);
			memset(picture_uniforms, 0, sizeof(picture_uniforms));
			loading_art_hd_picture_uniforms(art, picture_width, picture_height, picture_uniforms);
			images[0] = vk.loading_source;
			images[1] = images[2] = images[3] = NULL;
			rectangle[0] = rectangle[1] = 0;
			rectangle[2] = (int32_t)frame_width;
			rectangle[3] = (int32_t)frame_height;
			xgpu_vulkan_post_loading(XGPU_VULKAN_POST_LOADING_PICTURE, vk.loading_still, rectangle, images,
				picture_uniforms);
			pass_end();
		}
		else
			return 0;
		if (words)
		{
			if (!loading_image_fit(&vk.loading_words, right - left, bottom - top, XGPU_VULKAN_FORMAT_RGBA8,
				XGPU_VULKAN_USAGE_SAMPLED, NULL))
				return 0;
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_words, 0, 0, 0, 0, 0, right - left, bottom - top, 1, words,
				(right - left) * 4, 0);
		}
		vk.loading_still_serial = hd->serial;
	}
	/* (the trail and glint, at each step) */
	made = 0;
	if (!loading_image_fit(&vk.loading_dynamic, art->width, LOADING_ART_GPU_DYNAMIC_ROWS, XGPU_VULKAN_FORMAT_RGBA8,
		XGPU_VULKAN_USAGE_SAMPLED, &made))
		return 0;
	if (made || vk.loading_steps != hd->steps)
	{
		if (!vk.loading_staging)
			vk.loading_staging = malloc((size_t)LOADING_ART_FRAME_MAXIMUM_WIDTH * LOADING_ART_GPU_DYNAMIC_ROWS * 4);
		if (!vk.loading_staging)
			return 0;
		loading_art_hd_dynamic(art, vk.loading_staging);
		pass_end();
		xgpu_vulkan_image_upload(vk.loading_dynamic, 0, 0, 0, 0, 0, art->width, LOADING_ART_GPU_DYNAMIC_ROWS, 1,
			vk.loading_staging, art->width * 4, 0);
		vk.loading_steps = hd->steps;
	}
	/* (the frame: into the image, or a frame of its own) */
	framed = art->caption || width != frame_width || height != frame_height;
	target = vk.loading_image;
	if (framed)
	{
		if (!loading_image_fit(&vk.loading_frame, frame_width, frame_height, XGPU_VULKAN_FORMAT_BGRA8,
			XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET, NULL))
			return 0;
		target = vk.loading_frame;
	}
	loading_art_hd_uniforms(art, uniforms);
	images[0] = vk.loading_dynamic;
	images[1] = vk.loading_still;
	images[2] = vk.loading_table;
	images[3] = vk.loading_words ? vk.loading_words : vk.loading_table;
	rectangle[0] = rectangle[1] = 0;
	rectangle[2] = (int32_t)frame_width;
	rectangle[3] = (int32_t)frame_height;
	pass_end();
	xgpu_vulkan_post_loading(XGPU_VULKAN_POST_LOADING, target, rectangle, images, uniforms);
	pass_end();
	if (!framed)
		return 1;
	/* (scaled into the image, filling it as the processor's frame does) */
	fit_width = width;
	fit_height = (uint32_t)((uint64_t)width * frame_height / frame_width);
	if (fit_height > height)
	{
		fit_height = height;
		fit_width = (uint32_t)((uint64_t)height * frame_width / frame_height);
	}
	fit_width = fit_width ? fit_width : 1;
	fit_height = fit_height ? fit_height : 1;
	x = (width - fit_width) / 2;
	y = (height - fit_height) / 2;
	loading_blit(vk.loading_frame, vk.loading_image, x, y, fit_width, fit_height);
	/* (the caption over it, at the image's pixels) */
	{
		unsigned int left, top, tile_width, tile_height, serial = 0;
		const uint8_t *tile = loading_art_caption_gpu(art, fit_width, fit_height, &left, &top, &tile_width,
			&tile_height, &serial, uniforms);

		if (!tile)
			return 1;
		made = 0;
		if (!loading_image_fit(&vk.loading_caption_texels, tile_width, tile_height, XGPU_VULKAN_FORMAT_RGBA8,
			XGPU_VULKAN_USAGE_SAMPLED, &made))
			return 1;
		if (made || serial != vk.loading_caption_serial)
		{
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_caption_texels, 0, 0, 0, 0, 0, tile_width, tile_height, 1, tile,
				tile_width * 4, 0);
			vk.loading_caption_serial = serial;
		}
		uniforms[4][0] = (float)x;
		uniforms[4][1] = (float)y;
		images[0] = vk.loading_dynamic;
		images[1] = vk.loading_frame;
		images[2] = vk.loading_table;
		images[3] = vk.loading_caption_texels;
		rectangle[0] = (int32_t)(x + left);
		rectangle[1] = (int32_t)(y + top);
		rectangle[2] = (int32_t)(x + left + tile_width);
		rectangle[3] = (int32_t)(y + top + tile_height);
		xgpu_vulkan_post_loading(XGPU_VULKAN_POST_LOADING_CAPTION, vk.loading_image, rectangle, images, uniforms);
		pass_end();
	}
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_loading_draw(const struct loading_presentation_frame *frame,
	uint32_t width, uint32_t height, uint32_t format)
{
	static const float background[4] = { LOADING_PRESENTATION_RED, LOADING_PRESENTATION_GREEN,
		LOADING_PRESENTATION_BLUE, 1.0f };
	static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	struct xgpu_vulkan_image_description description;
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth;
	uint32_t layer = vk.layer, views = vk.views, index;
	int test_active = vk.test_active;
	int32_t rectangle[1][4];
	const uint8_t *pixels;
	uint32_t art_width, art_height;
	int stereo, gpu;

	vk.loading_stereo_drawn = 0;
	if (!frame || !frame->active)
	{
		xgpu_vulkan_image_destroy(vk.loading_image);
		vk.loading_image = NULL;
		return NULL;
	}
	if (!width || !height || (format != XGPU_VULKAN_FORMAT_BGRA8 && format != XGPU_VULKAN_FORMAT_RGBA8))
		return NULL;
	if (vk.loading_image && (vk.loading_image->description.width != width ||
		vk.loading_image->description.height != height || vk.loading_image->description.format != format))
	{
		xgpu_vulkan_image_destroy(vk.loading_image);
		vk.loading_image = NULL;
	}
	if (!vk.loading_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = (uint8_t)format;
		description.usage = XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_SAMPLED;
		description.width = width;
		description.height = height;
		description.depth_or_layers = description.levels = 1;
		vk.loading_image = xgpu_vulkan_image_create(&description);
		if (!vk.loading_image)
			return NULL;
	}
	pixels = loading_art_render(&vk.loading_art, frame);
	/* (the sharp frame the GPU's: drawn below, with no picture uploaded) */
	gpu = pixels && loading_art_hd_gpu_drawn(&vk.loading_art);
	if (gpu)
	{
		xgpu_vulkan_image_destroy(vk.loading_art_image);
		vk.loading_art_image = NULL;
	}
	/* (the picture's size: the sharp frame's, or the 480 rows') */
	art_width = loading_art_output_width(&vk.loading_art);
	art_height = loading_art_output_height(&vk.loading_art);
	/* (VR's stereo pair side by side, where the image holds them) */
	stereo = pixels && loading_art_stereo_drawn(&vk.loading_art) &&
		width >= 2 * LOADING_PRESENTATION_VR_EYE_WIDTH && height >= LOADING_PRESENTATION_VR_EYE_HEIGHT;
	if (!gpu && pixels && vk.loading_art_image && (vk.loading_art_image->description.width < art_width ||
		vk.loading_art_image->description.height < art_height))
	{
		xgpu_vulkan_image_destroy(vk.loading_art_image);
		vk.loading_art_image = NULL;
	}
	if (pixels && !gpu && !vk.loading_art_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = 2 * LOADING_ART_FRAME_WIDTH > LOADING_ART_FRAME_MAXIMUM_WIDTH ? 2 * LOADING_ART_FRAME_WIDTH :
			LOADING_ART_FRAME_MAXIMUM_WIDTH;
		description.height = LOADING_ART_FRAME_HEIGHT;
		if (description.width < art_width)
			description.width = art_width;
		if (description.height < art_height)
			description.height = art_height;
		description.depth_or_layers = description.levels = 1;
		vk.loading_art_image = xgpu_vulkan_image_create(&description);
	}
	if (!vk.loading_art_image && !gpu)
		pixels = NULL;
	/* A loading pass must not contribute samples or advance the game's
	visibility frame. Ending and restoring the target also restores the
	next draw's render-pass state; no pipeline or guest buffer is needed. */
	pass_end();
	vk.test_active = 0;
	xgpu_vulkan_set_targets(vk.loading_image, NULL, 0);
	rectangle[0][0] = rectangle[0][1] = 0;
	rectangle[0][2] = (int32_t)width;
	rectangle[0][3] = (int32_t)height;
	xgpu_vulkan_clear(rectangle, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
		pixels ? black : background, 0.0f, 0);
	if (gpu && !loading_gpu_draw(width, height))
	{
		/* (it cannot be: the processor draws it from the next frame on) */
		host_logf(HOST_LOG_WARN, "vulkan: the loading screen's sharp frame cannot be drawn on the GPU: "
			"the processor draws it");
		loading_gpu_images_free();
		loading_art_gpu(&vk.loading_art, 0);
	}
	else if (gpu)
		;
	else if (pixels)
	{
		VkCommandBuffer commands;
		VkImageBlit blit;
		uint32_t fit_width = width;
		uint32_t fit_height = (uint32_t)((uint64_t)width * art_height / art_width);
		uint32_t x, y;

		if (fit_height > height)
		{
			fit_height = height;
			fit_width = (uint32_t)((uint64_t)height * art_width / art_height);
		}
		if (!fit_width)
			fit_width = 1;
		if (!fit_height)
			fit_height = 1;
		x = (width - fit_width) / 2;
		y = (height - fit_height) / 2;
		if (stereo)
		{
			/* each eye's picture as it is, at the image's top left */
			x = y = 0;
			fit_width = 2 * LOADING_ART_FRAME_WIDTH;
			fit_height = LOADING_ART_FRAME_HEIGHT;
		}
		pass_end();
		xgpu_vulkan_image_upload(vk.loading_art_image, 0, 0, 0, 0, 0,
			art_width, art_height, 1, pixels, art_width * 4, 0);
		if (stereo)
			xgpu_vulkan_image_upload(vk.loading_art_image, 0, 0, LOADING_ART_FRAME_WIDTH, 0, 0,
				LOADING_ART_FRAME_WIDTH, LOADING_ART_FRAME_HEIGHT, 1, vk.loading_art.output_right,
				LOADING_ART_FRAME_WIDTH * 4, 0);
		commands = main_commands();
		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
		blit.srcOffsets[1].x = stereo ? 2 * LOADING_ART_FRAME_WIDTH : (int32_t)art_width;
		blit.srcOffsets[1].y = stereo ? LOADING_ART_FRAME_HEIGHT : (int32_t)art_height;
		blit.srcOffsets[1].z = 1;
		blit.dstOffsets[0].x = (int32_t)x;
		blit.dstOffsets[0].y = (int32_t)y;
		blit.dstOffsets[1].x = (int32_t)(x + fit_width);
		blit.dstOffsets[1].y = (int32_t)(y + fit_height);
		blit.dstOffsets[1].z = 1;
		vk.loading_art_image->used = vk.loading_image->used = vk.serial;
		image_use(vk.loading_art_image);
		image_use(vk.loading_image);
		image_written(vk.loading_image);
		vkCmdBlitImage(commands, vk.loading_art_image->image, VK_IMAGE_LAYOUT_GENERAL,
			vk.loading_image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
		image_transfer_done(commands, vk.loading_image, vk.loading_art_image);
		vk.loading_stereo_drawn = stereo;
		/* (the caption over it, at the image's pixels: the frame under it
		as the blit scaled it) */
		if (!stereo)
			loading_caption_draw(pixels, x, y, fit_width, fit_height);
	}
	else
	{
		for (index = 0; index < frame->count && index < LOADING_PRESENTATION_RECTS; index++)
		{
			const struct loading_presentation_rect *source = &frame->rectangles[index];

			rectangle[0][0] = (int32_t)((int64_t)source->x * width / LOADING_PRESENTATION_WIDTH);
			rectangle[0][1] = (int32_t)((int64_t)source->y * height / LOADING_PRESENTATION_HEIGHT);
			rectangle[0][2] = (int32_t)((int64_t)source->width * width / LOADING_PRESENTATION_WIDTH);
			rectangle[0][3] = (int32_t)((int64_t)source->height * height / LOADING_PRESENTATION_HEIGHT);
			xgpu_vulkan_clear(rectangle, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, source->color, 0.0f, 0);
		}
	}
	pass_end();
	vk.test_active = test_active;
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	return vk.loading_image;
}

void xgpu_vulkan_loading_present(struct xgpu_vulkan_image *image)
{
	pass_end();
	if (!present(image, 0, 0))
		xgpu_vulkan_fence();
	completed_serial();
	garbage_collect();
}

/* display.low_latency: the game paced by the display, or not, from this
frame on (xgpu_vulkan_pacing.c); the swapchain made again for its images */
static void frame_pacing_update(void)
{
	int fifo, paced, reflex_fg = 0;

	window_changes();
#ifdef VK_NV_low_latency2
	reflex_fg = xgpu_vulkan_framegen_active() && vk.low_latency2 && vkSetLatencySleepModeNV && vk.swapchain;
#endif
	/* (FIFO: vsync's, or the only mode a surface has; when DLSS Frame
	Generation + Reflex are active, Reflex's vkLatencySleepNV paces the game
	alone so software display_wait() never double-sleeps beside it) */
	fifo = !reflex_fg && (vk.swapchain ? vk.present_mode == VK_PRESENT_MODE_FIFO_KHR : vk.interval > 0);
	paced = xgpu_vulkan_pacing_mode((int)__atomic_load_n(&vk.low_latency, __ATOMIC_ACQUIRE), vk.interval, fifo,
		vk.frame % 120 ? 0 : host_vulkan_display_period());
	if ((!paced != !vk.paced || (paced == XGPU_VULKAN_PACING_VARIABLE) != (vk.paced == XGPU_VULKAN_PACING_VARIABLE)) &&
		vk.swapchain && vk.interval <= 1)
		vk.swapchain_stale = 1;
	vk.paced = paced;
	reflex_mode_update(0);
}

/* the frames ahead of the GPU bounded (xgpu_vulkan_pacing_frames_ahead):
where the window's presents queue for the display (FIFO) and the display
says nothing of them (or not yet), the game starts a frame only once the
frame before is done on the GPU (issue #274: NVIDIA's Windows driver queued
five refreshes of them); the guest's own bound else (mailbox and immediate
replace or tear, and the headset paces the VR mode). With a display that
says nothing of its presents, on gamescope's headless 60 Hz, the press
reached the screen in 57 ms, against 96 ms unbounded (68 ms with one frame
more allowed).

Paced or bounded by the display (vk.paced: its present wait answers), at
most one frame waits for it already (host_render_stream.c's display_wait),
and the game starts a frame while the frame before is still on the GPU, no
more than that one. Held for the GPU there too, the game, the render thread
and the GPU took turns: each frame's time was the sum of theirs, not the
longest of them, and a frame limit the work fits in by far was not held
(VRR at 138 Hz, 4K: about 3.5 ms of the game's, 2 of the render thread's
and 3 of the GPU's held the 135 frames a second VRR allows to about 105) */
static void frames_ahead_update(int present_window)
{
	/* (HALO_VULKAN_FRAMES_AHEAD: 1, with FIFO one frame before still on the
	GPU, paced by the display or not; 0, none, paced or not; unset, as
	above) */
	static int fifo_ahead = -2;
	int ahead;

	if (fifo_ahead < -1)
	{
		const char *asked = getenv("HALO_VULKAN_FRAMES_AHEAD");

		fifo_ahead = !asked || !*asked ? -1 : atoi(asked) > 0 ? 1 : 0;
	}
	ahead = present_window && vk.swapchain && vk.present_mode == VK_PRESENT_MODE_FIFO_KHR ?
		(fifo_ahead >= 0 ? fifo_ahead : (vk.paced || vk.reflex_mode > 0) ? 1 : 0) : -1;
	if (ahead + 2 == vk.frames_ahead)
		return;
	vk.frames_ahead = ahead + 2;
	xgpu_vulkan_pacing_frames_ahead(ahead);
	host_logf(HOST_LOG_INFO, "vulkan: the game's frames %s", !ahead ?
		"start once the frame before is done on the GPU (FIFO)" : ahead > 0 ?
		"start with at most one frame before still on the GPU (FIFO)" :
		"ahead of the GPU as the stream allows");
}

/* the frame drawn shown (frame_end's): with display.frame_generation, the
frame generated before it first (recorded now), then it, held for the
presenting thread (xgpu_vulkan_framegen.h); its submission's number, 0 if
nothing was presented */
/* (display.frame_generation of a display.hdr frame) image through the
frame's last pass as present draws it (its encoding: HDR10's PQ, or an SDR
display's curve; at the picture's size in the window), into the pass's
own image, or image itself where the pass changes nothing; NULL where it
cannot be: no swapchain yet, or scRGB's (linear light, not the
display-ready signal NVIDIA's DLSS-FG Programming Guide's "HDR" asks for) */
static struct xgpu_vulkan_image *frame_encoded(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_output output;
	uint32_t x, y, width, height;
	uint8_t format;

	if (!image || !vk.swapchain || vk.swapchain_stale || vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB)
		return NULL;
	present_rectangle(image, 0, &x, &y, &width, &height);
	if (!width || !height)
		return NULL;
	if (!vk.encode || !present_output(image, width, height, &output, &format))
		return image->description.width == width && image->description.height == height ? image : NULL;
	return present_last(image, &output, format);
}

static uint64_t frame_present(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image *generated = NULL, *drawn = image;
	uint64_t serial, again;
	int active = xgpu_vulkan_framegen_active();

	/* (the swapchain's images, one more with it: made again as it comes
	and goes; also switch scRGB -> HDR10 PQ when Frame Generation turns on) */
	if ((active != vk.framegen_images ||
		(active && vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB && (vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_PQ)))) &&
		vk.swapchain)
		vk.swapchain_stale = 1;
	/* (not with battery saver's frames shown for several refreshes, nor a
	turned window's) */
	if (active && vk.interval <= 1 && !(vk.swapchain_turns && vk.rotate))
	{
		struct xgpu_hdr_frame frame;

		xgpu_vulkan_hdr_frame(&frame);
		generated = xgpu_vulkan_framegen_generate(image, frame.output != XGPU_HDR_OUTPUT_SDR ||
			(image && xgpu_vulkan_image_description(image)->format == XGPU_VULKAN_FORMAT_RGBA16F), frame_encoded,
			&drawn);
	}
	else
		(void)xgpu_vulkan_framegen_generate(NULL, 0, NULL, NULL);
	if (!generated)
		return present(image, 1, 0);
	/* (an HDR frame's: both encoded already, the generated one from the
	encoded frames) */
	serial = present(generated, 1, PRESENT_GENERATED | (drawn != image ? PRESENT_ENCODED : 0));
	if (!serial)
		return 0;
	xgpu_vulkan_framegen_generated(serial);
	again = present(drawn, 0, PRESENT_LATER | (drawn != image ? PRESENT_ENCODED : 0));
	return again ? again : serial;
}

void xgpu_vulkan_frame_end(struct xgpu_vulkan_image *image, int present_window)
{
	uint64_t serial;
	int gpu_time_armed = vk.gpu_time_armed, repeat;

	/* VR arms its next interval before this frame's visibility maintenance.
	Keep that arm for real rendering after the next runtime frame wait. */
	vk.gpu_time_armed = 0;
	/* (the frame's GPU time to the end of its first present's submission:
	its last pass, encoding, frame generation and blit inside it; a held or
	repeated present's blit of the same frame not) */
	vk.gpu_time_present = vk.frame_timing && vk.gpu_time_active;
	draw_times_frame_end();
	if (vk.queries && vk.queries->counter_count)
		barrier(main_commands(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
	frame_pacing_update();
	frames_ahead_update(present_window);
	/* (the frame's last work, its tests' queries with it: the present's
	submission, or one of its own; with discards, its last passes' stores
	chosen as the frame's) */
	vk.frame_ending = vk.deferred;
	serial = present_window ? frame_present(image) : 0;
	if (!present_window)
		(void)xgpu_vulkan_framegen_generate(NULL, 0, NULL, NULL);
	if (!serial)
		xgpu_vulkan_pacing_unshown();
	/* (a swap interval of more than one, battery saver's: the frame
	presented again for each refresh after its first, FIFO showing one a
	refresh, so that it stays on screen as long as every other; the render
	thread, and so the game, waits for the display meanwhile) */
	for (repeat = 1; serial && repeat < vk.interval && vk.present_mode == VK_PRESENT_MODE_FIFO_KHR; repeat++)
	{
		uint64_t again = present(image, 0, 0);

		if (!again)
			break;
		serial = again;
	}
	if (!serial)
	{
		recording_begin();
		/* (nothing presented: the interval ended in this submission) */
		if (vk.gpu_time_present)
			gpu_time_end_into(main_commands());
		serial = submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
	}
	/* (a present that never submitted, its interval left open: given up,
	never ended in a later frame's work) */
	if (vk.gpu_time_present && vk.gpu_time_active)
	{
		vk.gpu_times[vk.gpu_time_current].used = 0;
		vk.gpu_time_active = 0;
	}
	vk.gpu_time_present = 0;
	vk.frame_ending = 0;
	if (draw_times.pending && !draw_times.serial)
		draw_times.serial = serial;
	/* (after the present: its submission plays the frame's last passes) */
	pass_times_frame_end();
	timing_frame_end();
	kt_frame_end(serial);
	if (pass_times.pending && !pass_times.serial)
		pass_times.serial = serial;
	if (vk.queries)
	{
		vk.queries->serial = serial;
		vk.queries = NULL;
	}
	/* (frame k - 2's counts, at frame k's end: non-blocking so slow frames
	never stall RENDER; queries_current waits only if all QUERY_FRAMES slots
	are occupied) */
	if (vk.frame >= 2)
		queries_publish(vk.frame - 2, 0);
	vk.frame++;
	vk.statistics.frames++;
	completed_serial();
	draw_times_collect();
	pass_times_collect();
	kt_collect();
	garbage_collect();
	vk.gpu_time_armed = gpu_time_armed;
	if (vk.frame_timing)
	{
		double milliseconds, now = seconds_now();
		uint32_t tag;

		/* (each frame's own, under its tag: two at once where one was read
		late, none where none was done) */
		while (xgpu_vulkan_gpu_time_read_tagged(&milliseconds, &tag))
		{
			vk.statistics.gpu_milliseconds += milliseconds;
			vk.statistics.gpu_frames++;
			vk.gpu_nanoseconds += (uint64_t)(milliseconds * 1e6);
			if (tag && vk.gpu_frame_listener)
				vk.gpu_frame_listener(tag, (uint64_t)(milliseconds * 1e6));
		}
		if (vk.frame_ended > 0.0)
		{
			vk.statistics.frame_seconds += now - vk.frame_ended;
			vk.statistics.frames_timed++;
		}
		vk.frame_ended = now;
		/* (from the next frame's first work) */
		xgpu_vulkan_gpu_time_begin();
	}
}

uint64_t xgpu_vulkan_gpu_nanoseconds(int *measured)
{
	*measured = vk.frame_timing && vk.capabilities.gpu_timestamps && !vk.gpu_time_failed;
	return vk.gpu_nanoseconds;
}

void xgpu_vulkan_statistics_peek(struct xgpu_vulkan_statistics *statistics)
{
	*statistics = vk.statistics;
}

void xgpu_vulkan_statistics(struct xgpu_vulkan_statistics *statistics)
{
	*statistics = vk.statistics;
	memset(&vk.statistics, 0, sizeof(vk.statistics));
}

void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *capabilities)
{
	*capabilities = vk.capabilities;
}

/* ---------- initialization */

/* an environment variable as the loader reads it (Windows: the process's
own block, which SetEnvironmentVariableA changes and the C library's getenv
does not see); NULL if not set */
static const char *environment_read(const char *name, char *text, size_t size)
{
#ifdef _WIN32
	DWORD length = GetEnvironmentVariableA(name, text, (DWORD)size);

	return length && length < size ? text : NULL;
#else
	const char *value = getenv(name);

	if (!value)
		return NULL;
	snprintf(text, size, "%s", value);
	return text;
#endif
}

static void environment_write(const char *name, const char *value)
{
#ifdef _WIN32
	SetEnvironmentVariableA(name, value);
#else
	setenv(name, value, 1);
#endif
}

static void environment_clear(const char *name)
{
#ifdef _WIN32
	SetEnvironmentVariableA(name, NULL);
#else
	unsetenv(name);
#endif
}

/* (the loader's layer filters' globs are not case-sensitive) */
static int text_has_folded(const char *text, const char *part)
{
	size_t length = strlen(part), index;

	for (; *text; text++)
	{
		for (index = 0; index < length && text[index] &&
			tolower((unsigned char)text[index]) == tolower((unsigned char)part[index]); index++)
			;
		if (index == length)
			return 1;
	}
	return 0;
}

/* The implicit layers that can take GPUs out of the loader's device list,
which the game turns off, as the loader looks for layers, so that every GPU
is listed and the game chooses its device itself (physical_choose):

AMD's, VK_LAYER_AMD_switchable_graphics_64 (and _32; amdvlk's on Linux
too), which a Ryzen's integrated GPU's driver brings: #1269's RTX 5070, its
monitor's, was not listed, and the game drew with the integrated Radeon.

NVIDIA's, VK_LAYER_NV_optimus (nv-vk64.json on Windows), which sorts and
can filter the devices by the GPU Windows and NVIDIA's profile give the
program (#1283, where the 5070 was still not listed with AMD's off).
Windows only: Linux's is on only for PRIME's render offload, which the
player asks for (prime-run), and is left as it is. A laptop's dGPU is then
listed with its iGPU, and the game's rule takes the discrete one, which
NVIDIA's driver presents through the iGPU's display (a device that cannot
present to the window is not usable: the iGPU then). A player who sets
__VK_LAYER_NV_optimus keeps the layer as that says.

Each by its manifest's disable_environment and by the loader's own filter,
VK_LOADER_LAYERS_DISABLE (loaders of 1.3.234 on), its glob added to any the
player's value has. A player who has set the layer's variable already keeps
the layer as that says. */
enum { LAYER_FILTER_AMD = 1, LAYER_FILTER_NV = 2 };

static const struct layer_filter
{
	int bit;
	const char *variable, *glob, *part, *name;
} layer_filters[] =
{
	{ LAYER_FILTER_AMD, "DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1", "VK_LAYER_AMD_switchable_graphics*",
		"switchable_graphics", "AMD's VK_LAYER_AMD_switchable_graphics" },
	{ LAYER_FILTER_NV, "DISABLE_LAYER_NV_OPTIMUS_1", "VK_LAYER_NV_optimus", "nv_optimus",
		"NVIDIA's VK_LAYER_NV_optimus" },
};

/* the loader's environment as the player had it (read once: the game's own
values are not the player's after), and the filters the game adds */
static struct
{
	int known;
	int filters;
	int disable_set;
	char disable[1024];
} loader_environment;

/* the loader's environment: the player's, with the game's filters of
filters (LAYER_FILTER_*, of loader_environment.filters) */
static void loader_environment_set(int filters)
{
	char value[1300];
	size_t index;

	snprintf(value, sizeof(value), "%s", loader_environment.disable_set ? loader_environment.disable : "");
	for (index = 0; index < sizeof(layer_filters) / sizeof(layer_filters[0]); index++)
	{
		const struct layer_filter *filter = &layer_filters[index];

		if (!(loader_environment.filters & filter->bit))
			continue;
		if (!(filters & filter->bit))
		{
			environment_clear(filter->variable);
			continue;
		}
		environment_write(filter->variable, "1");
		if (!value[0])
			snprintf(value, sizeof(value), "%s", filter->glob);
		else if (!text_has_folded(value, filter->part) && !text_has_folded(value, "~implicit~") &&
			!text_has_folded(value, "~all~"))
		{
			size_t length = strlen(value);

			snprintf(value + length, sizeof(value) - length, ",%s", filter->glob);
		}
	}
	if (value[0] || loader_environment.disable_set)
		environment_write("VK_LOADER_LAYERS_DISABLE", value);
	else
		environment_clear("VK_LOADER_LAYERS_DISABLE");
}

static int load_functions(void)
{
	char value[1024];

	if (!loader_environment.known)
	{
		loader_environment.known = 1;
		loader_environment.disable_set = environment_read("VK_LOADER_LAYERS_DISABLE", loader_environment.disable,
			sizeof(loader_environment.disable)) != NULL;
		if (!environment_read("DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1", value, sizeof(value)))
			loader_environment.filters |= LAYER_FILTER_AMD;
#ifdef _WIN32
		if (!environment_read("DISABLE_LAYER_NV_OPTIMUS_1", value, sizeof(value)) &&
			!environment_read("__VK_LAYER_NV_optimus", value, sizeof(value)))
			loader_environment.filters |= LAYER_FILTER_NV;
#endif
	}
	loader_environment_set(loader_environment.filters);
#ifdef _WIN32
	if (!vk.library)
		vk.library = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!vk.library)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: no Vulkan loader (vulkan-1.dll, error %lu)", (unsigned long)GetLastError());
		return 0;
	}
	vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk.library, "vkGetInstanceProcAddr");
#else
	const char *names[] = { "libvulkan.so.1", "libvulkan.so" };
	size_t index;

	for (index = 0; index < sizeof(names) / sizeof(names[0]) && !vk.library; index++)
		vk.library = dlopen(names[index], RTLD_NOW | RTLD_LOCAL);
	if (!vk.library)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: no Vulkan loader (libvulkan.so.1): %s", dlerror());
		return 0;
	}
	vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(vk.library, "vkGetInstanceProcAddr");
#endif
	if (!vkGetInstanceProcAddr)
		return 0;
#define LOAD(name) name = (PFN_##name)vkGetInstanceProcAddr(NULL, #name);
	GLOBAL_FUNCTIONS(LOAD)
#undef LOAD
	return vkCreateInstance != NULL;
}

static int has_layer(const char *name)
{
	VkLayerProperties layers[64];
	uint32_t count = 64, index;

	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		return 0;
	for (index = 0; index < count; index++)
	{
		if (!strcmp(layers[index].layerName, name))
			return 1;
	}
	return 0;
}

static int has_instance_extension(const char *name)
{
	VkExtensionProperties extensions[256];
	uint32_t count = 256, index;

	if (vkEnumerateInstanceExtensionProperties(NULL, &count, extensions) < 0)
		return 0;
	for (index = 0; index < count; index++)
	{
		if (!strcmp(extensions[index].extensionName, name))
			return 1;
	}
	return 0;
}

static int instance_make(const struct xgpu_vulkan_options *options)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	const char *extensions[32];
	const char *layers[1];
	uint32_t extension_count = 0, index, version = VK_API_VERSION_1_0;
	int debug = 0;

	if (vkEnumerateInstanceVersion)
		vkEnumerateInstanceVersion(&version);
	if (version < VK_API_VERSION_1_3)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: the loader has Vulkan %u.%u; the backend needs 1.3", VK_API_VERSION_MAJOR(version),
			VK_API_VERSION_MINOR(version));
		return 0;
	}
	for (index = 0; index < options->instance_extension_count && extension_count < 30; index++)
		extensions[extension_count++] = options->instance_extensions[index];
	vk.validation = options->validation && has_layer("VK_LAYER_KHRONOS_validation");
	if (options->validation && !vk.validation)
		host_logf(HOST_LOG_WARN, "vulkan: no validation layers (VK_LAYER_KHRONOS_validation)");
	if (vk.validation && has_instance_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
	{
		extensions[extension_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
		debug = 1;
	}
	/* (display.hdr: a window's swapchain can be HDR) */
	if (HDR_POSSIBLE && options->surface_create && options->encode && !options->create_instance &&
		has_instance_extension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
	{
		extensions[extension_count++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
		vk.colorspaces = 1;
	}
	/* (display.temporal_aa "dlss": the instance's extensions NVIDIA's NGX
	asks for, where its module is beside the game: xgpu_vulkan_dlss.c) */
	if (!options->create_instance && xgpu_vulkan_dlss_load())
		extension_count = xgpu_vulkan_dlss_instance_extensions(extensions, extension_count, 32, has_instance_extension);
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "OpenH1";
	application.pEngineName = "OpenH1";
	application.apiVersion = VK_API_VERSION_1_3;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	info.enabledExtensionCount = extension_count;
	info.ppEnabledExtensionNames = extensions;
	layers[0] = "VK_LAYER_KHRONOS_validation";
	info.enabledLayerCount = vk.validation ? 1 : 0;
	info.ppEnabledLayerNames = layers;
	if (!check(options->create_instance ?
		options->create_instance(vkGetInstanceProcAddr, &info, NULL, &vk.instance) :
		vkCreateInstance(&info, NULL, &vk.instance), "vkCreateInstance"))
		return 0;
#define LOAD(name) name = (PFN_##name)vkGetInstanceProcAddr(vk.instance, #name);
	INSTANCE_FUNCTIONS(LOAD)
	SURFACE_FUNCTIONS(LOAD)
	DEBUG_FUNCTIONS(LOAD)
#undef LOAD
	if (debug && vkCreateDebugUtilsMessengerEXT)
	{
		VkDebugUtilsMessengerCreateInfoEXT messenger;

		memset(&messenger, 0, sizeof(messenger));
		messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		messenger.pfnUserCallback = validation_message;
		vkCreateDebugUtilsMessengerEXT(vk.instance, &messenger, NULL, &vk.messenger);
	}
	return 1;
}

static int device_has_extension(const char *name)
{
	VkExtensionProperties *extensions;
	uint32_t count = 0, index;
	int found = 0;

	vkEnumerateDeviceExtensionProperties(vk.physical, NULL, &count, NULL);
	extensions = malloc(count * sizeof(*extensions));
	if (!extensions)
		return 0;
	vkEnumerateDeviceExtensionProperties(vk.physical, NULL, &count, extensions);
	for (index = 0; index < count && !found; index++)
		found = !strcmp(extensions[index].extensionName, name);
	free(extensions);
	return found;
}

/* the driver's (VK_DRIVER_ID_*) */
static VkDriverId driver_id(void)
{
	VkPhysicalDeviceVulkan12Properties properties12;
	VkPhysicalDeviceProperties2 properties;

	memset(&properties12, 0, sizeof(properties12));
	memset(&properties, 0, sizeof(properties));
	properties12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &properties12;
	vkGetPhysicalDeviceProperties2(vk.physical, &properties);
	return properties12.driverID;
}

static int format_has(VkFormat format, int buffer, VkFormatFeatureFlags features)
{
	VkFormatProperties properties;

	vkGetPhysicalDeviceFormatProperties(vk.physical, format, &properties);
	return ((buffer ? properties.bufferFeatures : properties.optimalTilingFeatures) & features) == features;
}

/* Depth is also read by the scope, cockpit and feedback paths. Attachment
support alone does not guarantee sampling of a combined depth/stencil format.
Reversed depth is kept in a float where the device has one: an integer
depth steps as finely near 0 as near 1, which reversed depth does not gain
from (xgpu_vulkan.h). */
static int depth_format_choose(void)
{
	VkFormatFeatureFlags features = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

	if (XGPU_VULKAN_REVERSED_DEPTH && format_has(VK_FORMAT_D32_SFLOAT_S8_UINT, 0, features))
		vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
	else if (format_has(VK_FORMAT_D24_UNORM_S8_UINT, 0, features))
		vk.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
	else if (format_has(VK_FORMAT_D32_SFLOAT_S8_UINT, 0, features))
		vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
	else
	{
		vk.depth_format = VK_FORMAT_UNDEFINED;
		host_logf(HOST_LOG_ERROR, "vulkan: %s has no combined depth/stencil format supporting attachments and sampling",
			vk.properties.deviceName);
		return 0;
	}
	/* (SMAA's marks: a stencil alone, a quarter of D24S8's memory or less) */
	vk.stencil_format = format_has(VK_FORMAT_S8_UINT, 0, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) ?
		VK_FORMAT_S8_UINT : vk.depth_format;
	return 1;
}

static int required_features(const VkPhysicalDeviceFeatures2 *features,
	const VkPhysicalDeviceVulkan12Features *features12, const VkPhysicalDeviceVulkan13Features *features13)
{
	if (!features13->dynamicRendering || !features12->timelineSemaphore || !features12->hostQueryReset)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: %s has no dynamic rendering, timeline semaphores or host query reset",
			vk.properties.deviceName);
		return 0;
	}
	/* Flat rendering and VR's fallback use the actual number of visible
	samples. Boolean occlusion queries cannot provide those counts. */
	if (!features->features.occlusionQueryPrecise)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: %s has no precise occlusion queries", vk.properties.deviceName);
		return 0;
	}
	return 1;
}

/* (text appended to a list, ", " between its items; cut where it is full) */
static void list_add(char *text, size_t size, size_t *length, const char *format, ...)
{
	va_list arguments;
	int written;

	if (*length + 3 >= size)
		return;
	if (*length)
	{
		memcpy(text + *length, ", ", 3);
		*length += 2;
	}
	va_start(arguments, format);
	written = vsnprintf(text + *length, size - *length, format, arguments);
	va_end(arguments);
	if (written > 0)
		*length += (size_t)written < size - *length ? (size_t)written : size - *length - 1;
}

/* #1283: the loader's version and the layers it knows of (the implicit ones
and the explicit ones it finds), with which the instance has on (asked of a
physical device: the loader answers vkEnumerateDeviceLayerProperties with the
instance's layers), and the player's layer filter, in one line */
static void layers_log(VkPhysicalDevice device)
{
	VkLayerProperties layers[48], on[48];
	uint32_t count = 48, on_count = 0, index, other, version = VK_API_VERSION_1_0;
	PFN_vkEnumerateDeviceLayerProperties enumerate_on = (PFN_vkEnumerateDeviceLayerProperties)
		vkGetInstanceProcAddr(vk.instance, "vkEnumerateDeviceLayerProperties");
	char text[900], filter[256];
	const char *disable = environment_read("VK_LOADER_LAYERS_DISABLE", filter, sizeof(filter));
	size_t length = 0;
	int on_known = 0;

	if (vkEnumerateInstanceVersion)
		vkEnumerateInstanceVersion(&version);
	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		count = 0;
	if (device && enumerate_on)
	{
		on_count = 48;
		on_known = enumerate_on(device, &on_count, on) >= 0;
		if (!on_known)
			on_count = 0;
	}
	text[0] = 0;
	for (index = 0; index < count; index++)
	{
		int is_on = 0;

		for (other = 0; other < on_count; other++)
			is_on |= !strcmp(on[other].layerName, layers[index].layerName);
		list_add(text, sizeof(text), &length, "%s%s", layers[index].layerName, is_on ? " (on)" : "");
	}
	host_logf(HOST_LOG_INFO, "vulkan: the loader has Vulkan %u.%u.%u; its layers: %s%s%s%s",
		VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version),
		count ? text : "none", count && !on_known ? " (which are on not known)" : "", disable ? "; VK_LOADER_LAYERS_DISABLE=" : "",
		disable ? disable : "");
}

/* whether the loader has any layer of a vendor's (its name's prefix:
VK_LAYER_NV_, VK_LAYER_AMD_), as the player's environment leaves it: one
fact in a missing card's log (#1293), not its cause */
static int vendor_layer_present(const char *prefix)
{
	VkLayerProperties layers[64];
	uint32_t count = 64, index;
	size_t length = strlen(prefix);
	int present = 0;

	loader_environment_set(0);
	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		count = 0;
	loader_environment_set(loader_environment.filters);
	for (index = 0; index < count && !present; index++)
		present = !strncmp(layers[index].layerName, prefix, length);
	return present;
}

/* #1293: what the loader itself says of the drivers (ICDs) it searches for,
finds, tries and skips, asked only where a card is missing: a small instance
of its own with a VK_EXT_debug_utils messenger chained into its create info
(the loader implements the extension and hands such a messenger all of its
messages while it makes the instance, whatever VK_LOADER_DEBUG says, which
filters only its standard error: Vulkan-Loader's log.c), and a messenger
while it lists the devices (Windows' loader asks each driver then for the
devices of each of DXGI's adapters). The lines about drivers, each once, the
first LOADER_LINES (a warning or error in an informational line's place
where they are full) */
enum { LOADER_LINES = 16, LOADER_LINE = 320 };

struct loader_lines
{
	char line[LOADER_LINES][LOADER_LINE];
	int serious[LOADER_LINES];
	int count, dropped, asked;
};

static int loader_line_relevant(const char *message)
{
	static const char *const parts[] = { "icd", "driver", "manifest", "registry", "dxgi", "library", ".dll", ".so",
		"shared object" };
	size_t index;

	/* (the layer call stack's indented lines, and the layers' own) */
	if (!message[0] || isspace((unsigned char)message[0]) ||
		(text_has_folded(message, "layer") && !text_has_folded(message, "icd")))
		return 0;
	for (index = 0; index < sizeof(parts) / sizeof(parts[0]); index++)
	{
		if (text_has_folded(message, parts[index]))
			return 1;
	}
	return 0;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL loader_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *context)
{
	struct loader_lines *lines = context;
	int serious = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, index, place = -1;

	(void)types;
	if (!data || !data->pMessage || !loader_line_relevant(data->pMessage))
		return VK_FALSE;
	for (index = 0; index < lines->count; index++)
	{
		if (!strncmp(lines->line[index], data->pMessage, LOADER_LINE - 1))
			return VK_FALSE;
	}
	if (lines->count < LOADER_LINES)
		place = lines->count++;
	else
	{
		for (index = 0; index < LOADER_LINES && serious && place < 0; index++)
		{
			if (!lines->serious[index])
				place = index;
		}
		lines->dropped++;
	}
	if (place >= 0)
	{
		snprintf(lines->line[place], LOADER_LINE, "%s", data->pMessage);
		lines->serious[place] = serious;
	}
	return VK_FALSE;
}

static void loader_ask(struct loader_lines *lines)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkDebugUtilsMessengerCreateInfoEXT messenger;
	VkInstance instance = VK_NULL_HANDLE;
	VkDebugUtilsMessengerEXT listening = VK_NULL_HANDLE;
	const char *extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	PFN_vkCreateDebugUtilsMessengerEXT create_messenger;
	PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger;
	PFN_vkEnumeratePhysicalDevices enumerate;
	PFN_vkDestroyInstance destroy;
	uint32_t count = 0;
	VkResult result;

	if (lines->asked)
		return;
	memset(lines, 0, sizeof(*lines));
	lines->asked = 1;
	memset(&messenger, 0, sizeof(messenger));
	messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
	messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
		VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
		VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
	messenger.pfnUserCallback = loader_message;
	messenger.pUserData = lines;
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pNext = &messenger;
	info.pApplicationInfo = &application;
	if (has_instance_extension(extension))
	{
		info.enabledExtensionCount = 1;
		info.ppEnabledExtensionNames = &extension;
	}
	result = vkCreateInstance(&info, NULL, &instance);
	if (result != VK_SUCCESS)
	{
		host_logf(HOST_LOG_INFO, "vulkan: the loader's probe instance: %s (%d)", result_name(result), (int)result);
		return;
	}
	create_messenger = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
	destroy_messenger = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance,
		"vkDestroyDebugUtilsMessengerEXT");
	enumerate = (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
	destroy = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
	if (info.enabledExtensionCount && create_messenger && destroy_messenger &&
		create_messenger(instance, &messenger, NULL, &listening) != VK_SUCCESS)
		listening = VK_NULL_HANDLE;
	if (enumerate)
		enumerate(instance, &count, NULL);
	if (listening)
		destroy_messenger(instance, listening, NULL);
	if (destroy)
		destroy(instance, NULL);
}

/* (a path's file name: after its last slash) */
static const char *path_file(const char *path)
{
	const char *name = path;

	for (; *path; path++)
	{
		if (*path == '/' || *path == '\\')
			name = path + 1;
	}
	return name;
}

/* the loader's line that says it failed with a driver of the card's: one
naming the manifest's or the library's file (NULL: none, or neither known,
since another vendor's driver's failures are not this card's) */
static const char *loader_failure(const struct loader_lines *lines, const char *manifest, const char *library)
{
	static const char *const failures[] = { "fail", "error", "skip", "ignor", "wrong", "doesn't support", "could not",
		"unable", "invalid", "not found" };
	const char *names[2];
	int index, name;
	size_t failure;

	names[0] = manifest && manifest[0] ? path_file(manifest) : "";
	names[1] = library && library[0] ? path_file(library) : "";
	for (index = 0; index < lines->count; index++)
	{
		int named = 0, failed = 0;

		for (name = 0; name < 2; name++)
			named |= names[name][0] && text_has_folded(lines->line[index], names[name]);
		for (failure = 0; failure < sizeof(failures) / sizeof(failures[0]) && named; failure++)
			failed |= text_has_folded(lines->line[index], failures[failure]);
		if (failed)
			return lines->line[index];
	}
	return NULL;
}

/* (the loader's lines that name the manifest's or library's file, " | "
between them; "none" where none do) */
static void loader_naming(const struct loader_lines *lines, const char *manifest, const char *library, char *text,
	size_t size)
{
	const char *names[2];
	size_t length = 0;
	int index, name;

	names[0] = manifest && manifest[0] ? path_file(manifest) : "";
	names[1] = library && library[0] ? path_file(library) : "";
	text[0] = 0;
	for (index = 0; index < lines->count; index++)
	{
		int named = 0;

		for (name = 0; name < 2; name++)
			named |= names[name][0] && text_has_folded(lines->line[index], names[name]);
		if (named && length + 4 < size)
			length += (size_t)snprintf(text + length, size - length, "%s%s", length ? " | " : "", lines->line[index]);
		if (length >= size)
			length = size - 1;
	}
	if (!text[0])
		snprintf(text, size, "none of its lines names the driver's manifest or library");
}

#ifdef _WIN32
/* #1293: the card's Vulkan registration, read where the loader reads it:
the display adapter's key, by D3DKMTQueryAdapterInfo (KMTQAITYPE_QUERYREGISTRY,
the adapter key's VulkanDriverName, the paths translated) of the adapter
DXGI gives the LUID of (Vulkan-Loader's loader_windows.c,
windows_read_manifest_from_d3d_adapters); where that cannot be asked, the
display class's driver key of the card (by MatchingDeviceId, else
DriverDesc). The structures are D3DKMT's (d3dkmthk.h), given here as the
loader gives them, since not every SDK's header has them */
struct kmt_open_luid
{
	LUID luid;
	UINT adapter;
};

struct kmt_close
{
	UINT adapter;
};

struct kmt_query
{
	UINT adapter;
	int type;
	void *data;
	UINT size;
};

struct kmt_registry
{
	int query_type;
	UINT flags;
	WCHAR value_name[MAX_PATH];
	ULONG value_type, physical_adapter_index, output_value_size;
	int status;
	union
	{
		DWORD dword;
		UINT64 qword;
		WCHAR string[1];
		BYTE binary[1];
	} output;
};

typedef LONG (APIENTRY *kmt_function)(void *);

enum
{
	KMT_QUERY_REGISTRY = 48, KMT_REGISTRY_ADAPTER_KEY = 1, KMT_REGISTRY_TRANSLATE_PATH = 1,
	KMT_REGISTRY_SUCCESS = 0, KMT_REGISTRY_BUFFER_OVERFLOW = 1,
	REGISTRY_TEXT = 2048, REGISTRY_PATH = 520
};

static void wide_to_utf8(const WCHAR *wide, char *text, size_t size)
{
	if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, (int)size, NULL, NULL))
		text[0] = 0;
	text[size - 1] = 0;
}

static int file_present(const WCHAR *path)
{
	DWORD attributes = GetFileAttributesW(path);

	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

/* the adapter's VulkanDriverName as the loader reads it: 1 read into text
(REG_MULTI_SZ: the paths one after another; "" where it is longer than
the room), 0 the adapter has none, -1 not asked (no D3DKMT, or no adapter
of that LUID) */
static int registration_by_luid(const unsigned char luid[8], WCHAR *text, size_t count)
{
	static const ULONG types[] = { REG_MULTI_SZ, REG_SZ };
	static const WCHAR name[] = L"VulkanDriverName";
	HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
	kmt_function open, query, close;
	struct kmt_open_luid adapter;
	struct kmt_close closing;
	struct kmt_query asking;
	struct kmt_registry *info;
	size_t size = sizeof(*info) + count * sizeof(WCHAR), type;
	int found = 0;

	if (!gdi)
		gdi = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!gdi)
		return -1;
	open = (kmt_function)(void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
	query = (kmt_function)(void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
	close = (kmt_function)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter");
	if (!open || !query || !close)
		return -1;
	memset(&adapter, 0, sizeof(adapter));
	memcpy(&adapter.luid, luid, 8);
	if (open(&adapter) != 0)
		return -1;
	info = calloc(1, size);
	for (type = 0; info && type < sizeof(types) / sizeof(types[0]) && !found; type++)
	{
		memset(info, 0, sizeof(*info));
		info->query_type = KMT_REGISTRY_ADAPTER_KEY;
		info->flags = KMT_REGISTRY_TRANSLATE_PATH;
		memcpy(info->value_name, name, sizeof(name));
		info->value_type = types[type];
		asking.adapter = adapter.adapter;
		asking.type = KMT_QUERY_REGISTRY;
		asking.data = info;
		asking.size = (UINT)size;
		if (query(&asking) != 0)
			continue;
		if (info->status == KMT_REGISTRY_SUCCESS)
		{
			size_t chars = info->output_value_size / sizeof(WCHAR);

			if (chars > count - 2)
				chars = count - 2;
			memcpy(text, info->output.string, chars * sizeof(WCHAR));
			text[chars] = text[chars + 1] = 0;
			found = 1;
		}
		else if (info->status == KMT_REGISTRY_BUFFER_OVERFLOW)
		{
			text[0] = text[1] = 0;
			found = 1;
		}
	}
	free(info);
	closing.adapter = adapter.adapter;
	close(&closing);
	return found;
}

/* the same value of the display class's driver key of the card: 1, 0 or
-1 as registration_by_luid's; where names the key */
static int registration_by_class(const struct xgpu_vulkan_adapter *adapter, WCHAR *text, size_t count, char *where,
	size_t where_size)
{
	HKEY class_key;
	WCHAR name[64], value[512];
	char wanted[32], narrow[512];
	DWORD index, length, type, bytes;
	int result = -1;

	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
		L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}", 0, KEY_READ,
		&class_key) != ERROR_SUCCESS)
		return -1;
	snprintf(wanted, sizeof(wanted), "ven_%04x&dev_%04x", adapter->vendor, adapter->device);
	for (index = 0; result < 0; index++)
	{
		HKEY key;
		LSTATUS status;
		int match = 0;

		length = sizeof(name) / sizeof(name[0]);
		if (RegEnumKeyExW(class_key, index, name, &length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
			break;
		if (RegOpenKeyExW(class_key, name, 0, KEY_READ, &key) != ERROR_SUCCESS)
			continue;
		bytes = sizeof(value) - sizeof(WCHAR);
		if (RegQueryValueExW(key, L"MatchingDeviceId", NULL, &type, (BYTE *)value, &bytes) == ERROR_SUCCESS &&
			type == REG_SZ)
		{
			value[bytes / sizeof(WCHAR)] = 0;
			wide_to_utf8(value, narrow, sizeof(narrow));
			match = text_has_folded(narrow, wanted);
		}
		bytes = sizeof(value) - sizeof(WCHAR);
		if (!match && RegQueryValueExW(key, L"DriverDesc", NULL, &type, (BYTE *)value, &bytes) == ERROR_SUCCESS &&
			type == REG_SZ)
		{
			value[bytes / sizeof(WCHAR)] = 0;
			wide_to_utf8(value, narrow, sizeof(narrow));
			match = !strcmp(narrow, adapter->name);
		}
		if (match)
		{
			bytes = (DWORD)((count - 2) * sizeof(WCHAR));
			status = RegQueryValueExW(key, L"VulkanDriverName", NULL, &type, (BYTE *)text, &bytes);
			if (status == ERROR_SUCCESS && (type == REG_SZ || type == REG_MULTI_SZ))
			{
				text[bytes / sizeof(WCHAR)] = text[bytes / sizeof(WCHAR) + 1] = 0;
				result = 1;
			}
			else if (status == ERROR_MORE_DATA)
			{
				text[0] = text[1] = 0;
				result = 1;
			}
			else
				result = 0;
			wide_to_utf8(name, narrow, sizeof(narrow));
			snprintf(where, where_size, "the display class's driver key %s", narrow);
		}
		RegCloseKey(key);
	}
	RegCloseKey(class_key);
	return result;
}

/* the "library_path" of a driver's JSON manifest, its escapes undone; 0 if
it has none */
static int manifest_library(const char *json, char *text, size_t size)
{
	const char *at = strstr(json, "\"library_path\"");
	size_t length = 0;

	if (!at)
		return 0;
	at += strlen("\"library_path\"");
	while (isspace((unsigned char)*at))
		at++;
	if (*at++ != ':')
		return 0;
	while (isspace((unsigned char)*at))
		at++;
	if (*at++ != '"')
		return 0;
	for (; *at && *at != '"' && length + 1 < size; at++)
	{
		if (*at == '\\' && at[1])
			at++;
		text[length++] = *at;
	}
	text[length] = 0;
	return length > 0;
}

struct registration
{
	/* -1 not read, 0 no VulkanDriverName, 1 one */
	int state;
	char where[96];
	/* the first manifest the value names ("" none known), whether it is there */
	char manifest[REGISTRY_PATH];
	int manifest_present;
	/* its library_path as written ("" none), the path the loader opens,
	whether that is there (-1 not known: a bare name, which Windows'
	search finds) */
	char library[REGISTRY_PATH], library_path[REGISTRY_PATH];
	int library_present;
};

static void registration_read(const struct xgpu_vulkan_options *options, const struct xgpu_vulkan_adapter *adapter,
	struct registration *found)
{
	WCHAR text[REGISTRY_TEXT], path[REGISTRY_TEXT], full[REGISTRY_TEXT];
	int index;

	memset(found, 0, sizeof(*found));
	found->state = -1;
	found->library_present = -1;
	/* (each of DXGI's adapters of the card, by its LUID: #1293's was
	listed twice) */
	for (index = 0; index < options->adapter_count && found->state < 1; index++)
	{
		const struct xgpu_vulkan_adapter *same = &options->adapters[index];
		int state;

		if (same->vendor != adapter->vendor || same->device != adapter->device)
			continue;
		state = registration_by_luid(same->luid, text, REGISTRY_TEXT);
		if (state > found->state)
		{
			found->state = state;
			snprintf(found->where, sizeof(found->where), "the display adapter's key, by D3DKMT");
		}
	}
	if (found->state < 0)
		found->state = registration_by_class(adapter, text, REGISTRY_TEXT, found->where, sizeof(found->where));
	if (found->state < 1 || !text[0])
		return;
	wide_to_utf8(text, found->manifest, sizeof(found->manifest));
	found->manifest_present = file_present(text);
	if (found->manifest_present)
	{
		HANDLE file = CreateFileW(text, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		char json[16384];
		DWORD read = 0;

		if (file != INVALID_HANDLE_VALUE)
		{
			if (!ReadFile(file, json, sizeof(json) - 1, &read, NULL))
				read = 0;
			CloseHandle(file);
		}
		json[read] = 0;
		manifest_library(json, found->library, sizeof(found->library));
	}
	if (!found->library[0] ||
		!MultiByteToWideChar(CP_UTF8, 0, found->library, -1, path, REGISTRY_TEXT))
		return;
	/* (a full path; one relative to the manifest's folder; a bare name,
	which LoadLibrary searches for: told where System32 has it) */
	if ((path[0] && path[1] == L':') || path[0] == L'\\' || path[0] == L'/')
		wcscpy(full, path);
	else if (wcschr(path, L'\\') || wcschr(path, L'/'))
	{
		WCHAR *slash = NULL, *at;

		wcscpy(full, text);
		for (at = full; *at; at++)
		{
			if (*at == L'\\' || *at == L'/')
				slash = at;
		}
		if (slash && (size_t)(slash + 1 - full) + wcslen(path) + 1 < REGISTRY_TEXT)
			wcscpy(slash + 1, path);
		else
			wcscpy(full, path);
	}
	else
	{
		UINT length = GetSystemDirectoryW(full, REGISTRY_TEXT);

		if (!length || length + wcslen(path) + 2 >= REGISTRY_TEXT)
			return;
		full[length] = L'\\';
		wcscpy(full + length + 1, path);
		wide_to_utf8(full, found->library_path, sizeof(found->library_path));
		found->library_present = file_present(full) ? 1 : -1;
		return;
	}
	if (GetFullPathNameW(full, REGISTRY_TEXT, path, NULL))
		wcscpy(full, path);
	wide_to_utf8(full, found->library_path, sizeof(found->library_path));
	found->library_present = file_present(full);
}
#endif

/* #1293: why a card DXGI lists is not in the loader's list, from evidence:
the card's registration (Windows: its manifest and library, there or not)
and the loader's own lines; the warning says what was found, then what
follows from it. vk.adapter_missing_why: that in a few words, for the
problem report's GPU line */
static void adapter_missing_explain(const struct xgpu_vulkan_options *options, const struct xgpu_vulkan_adapter *adapter)
{
	static struct loader_lines lines;
	const char *vendor = adapter->vendor == 0x10de ? "NVIDIA" : "AMD", *why = "not in Vulkan";
	int index;

	loader_ask(&lines);
	for (index = 0; index < lines.count && !lines.dropped; index++)
		host_logf(HOST_LOG_INFO, "vulkan: the loader: %s", lines.line[index]);
	for (index = 0; index < lines.count && lines.dropped; index++)
		host_logf(HOST_LOG_INFO, "vulkan: the loader: %s%s", lines.line[index],
			index == lines.count - 1 ? " (and more lines of it, not kept)" : "");
	/* (one fact among the rest: a vendor's driver registers its layers with
	its Vulkan part) */
	if (!vendor_layer_present(adapter->vendor == 0x10de ? "VK_LAYER_NV_" : "VK_LAYER_AMD_"))
		host_logf(HOST_LOG_INFO, "vulkan: the loader has no %s layer either", vendor);
#ifdef _WIN32
	{
		struct registration found;
		const char *failure;
		char naming[600];

		registration_read(options, adapter, &found);
		if (found.state < 0)
			host_logf(HOST_LOG_INFO, "vulkan: %s's Vulkan registration: not readable (neither by D3DKMT nor in the "
				"display class's keys)", adapter->name);
		else if (!found.state)
			host_logf(HOST_LOG_INFO, "vulkan: %s's Vulkan registration (%s): no VulkanDriverName", adapter->name,
				found.where);
		else
			host_logf(HOST_LOG_INFO, "vulkan: %s's Vulkan registration (%s): VulkanDriverName %s%s; library_path "
				"%s%s%s%s", adapter->name, found.where, found.manifest[0] ? found.manifest : "(too long to read)",
				!found.manifest[0] ? "" : found.manifest_present ? " (there)" : " (missing)",
				found.library[0] ? found.library : found.manifest_present ? "none" : "not known",
				found.library_path[0] && strcmp(found.library_path, found.library) ? ", opened as " : "",
				found.library_path[0] && strcmp(found.library_path, found.library) ? found.library_path : "",
				!found.library[0] ? "" : found.library_present > 0 ? " (there)" : found.library_present < 0 ?
				" (not in System32: Windows' search finds it, or not)" : " (missing)");
		failure = loader_failure(&lines, found.manifest, found.library);
		if (found.state == 0)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver isn't "
				"registered for this card (%s has no VulkanDriverName). A clean reinstall of the %s driver is the fix",
				adapter->name, vendor, found.where, vendor);
			why = "Vulkan driver not registered";
		}
		else if (found.state > 0 && found.manifest[0] && !found.manifest_present)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered at %s, but that file is missing. A clean reinstall of the %s driver is the fix",
				adapter->name, vendor, found.manifest, vendor);
			why = "Vulkan manifest missing";
		}
		else if (found.state > 0 && found.manifest_present && !found.library[0])
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered at %s, but that manifest names no library_path. A clean reinstall of the %s driver is "
				"the fix", adapter->name, vendor, found.manifest, vendor);
			why = "Vulkan manifest broken";
		}
		else if (found.state > 0 && found.library[0] && found.library_present == 0)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered at %s, which names %s, but that file is missing. A clean reinstall of the %s driver is "
				"the fix", adapter->name, vendor, found.manifest, found.library_path, vendor);
			why = "Vulkan driver DLL missing";
		}
		else if (failure)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: the loader tried %s and it "
				"failed: %s. A clean reinstall of the %s driver is the fix", adapter->name,
				found.library_path[0] ? found.library_path : found.manifest, failure, vendor);
			why = "Vulkan driver failed to load";
		}
		else if (found.state > 0)
		{
			loader_naming(&lines, found.manifest, found.library, naming, sizeof(naming));
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered and present (%s), but the loader didn't report the card: %s", adapter->name, vendor,
				found.library_path[0] ? found.library_path : found.manifest, naming);
			why = "Vulkan driver not reporting it";
		}
		else
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan, and its Vulkan registration "
				"could not be read; the loader's own lines are above", adapter->name);
	}
#else
	(void)options;
	host_logf(HOST_LOG_WARN, "vulkan: %s is visible to the system but not to Vulkan; the loader's own lines about its "
		"drivers are above", adapter->name);
#endif
	if (!vk.adapter_missing[0])
	{
		snprintf(vk.adapter_missing, sizeof(vk.adapter_missing), "%s", adapter->name);
		snprintf(vk.adapter_missing_why, sizeof(vk.adapter_missing_why), "%s", why);
	}
}

/* #1283: the adapters Windows' DXGI lists, in one line, and for an NVIDIA
or AMD one the loader does not list (the same card by the LUID, or by its
PCI vendor and device IDs), why: adapter_missing_explain */
static void adapters_log(const struct xgpu_vulkan_options *options, const VkPhysicalDeviceProperties *properties,
	unsigned char (*luids)[8], const int *luid_valid, uint32_t count)
{
	char text[900];
	size_t length = 0;
	uint32_t device;
	int index;

	vk.adapter_missing[0] = 0;
	vk.adapter_missing_why[0] = 0;
	if (!options->adapter_count)
		return;
	text[0] = 0;
	for (index = 0; index < options->adapter_count; index++)
	{
		const struct xgpu_vulkan_adapter *adapter = &options->adapters[index];

		list_add(text, sizeof(text), &length, "%s (vendor %04x, %llu MB dedicated%s)", adapter->name, adapter->vendor,
			adapter->dedicated_memory >> 20, adapter->software ? ", software" : "");
	}
	host_logf(HOST_LOG_INFO, "vulkan: Windows' adapters (DXGI): %s", text);
	/* (the headset's runtime's one device is not the loader's list) */
	if (options->choose_physical)
		return;
	for (index = 0; index < options->adapter_count; index++)
	{
		const struct xgpu_vulkan_adapter *adapter = &options->adapters[index];
		int listed = 0, other;

		if (adapter->software || (adapter->vendor != 0x10de && adapter->vendor != 0x1002))
			continue;
		/* the same card: by the LUID, else by its PCI vendor and device IDs,
		which DXGI and Vulkan both give. #1290's RX 6600 was listed twice by
		DXGI, once by a LUID the loader's device does not have (a second
		adapter object for the same card), and was told missing */
		for (device = 0; device < count && !listed; device++)
			listed = (luid_valid[device] && !memcmp(luids[device], adapter->luid, 8)) ||
				(properties[device].vendorID == adapter->vendor && properties[device].deviceID == adapter->device);
		/* (the same card twice in DXGI's list, #1293's: told once) */
		for (other = 0; other < index && !listed; other++)
			listed = options->adapters[other].vendor == adapter->vendor &&
				options->adapters[other].device == adapter->device;
		if (!listed)
			adapter_missing_explain(options, adapter);
	}
}

#ifdef _WIN32
/* the PCI vendor and device IDs of the devices a bare instance lists with
the game's layer filters of filters alone (LAYER_FILTER_*); their count, -1
if there is no instance */
static int probe_devices(int filters, uint32_t (*ids)[2], uint32_t most)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice devices[16];
	uint32_t count = most < 16 ? most : 16, index;
	PFN_vkEnumeratePhysicalDevices enumerate;
	PFN_vkGetPhysicalDeviceProperties describe;
	PFN_vkDestroyInstance destroy;
	VkResult result;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	loader_environment_set(filters);
	result = vkCreateInstance(&info, NULL, &instance);
	if (result != VK_SUCCESS)
	{
		loader_environment_set(loader_environment.filters);
		return -1;
	}
	enumerate = (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
	describe = (PFN_vkGetPhysicalDeviceProperties)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties");
	destroy = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
	if (!enumerate || !describe || enumerate(instance, &count, devices) < 0)
		count = 0;
	for (index = 0; index < count; index++)
	{
		VkPhysicalDeviceProperties properties;

		describe(devices[index], &properties);
		ids[index][0] = properties.vendorID;
		ids[index][1] = properties.deviceID;
	}
	if (destroy)
		destroy(instance, NULL);
	loader_environment_set(loader_environment.filters);
	return (int)count;
}

static int probe_lists(const uint32_t (*ids)[2], int count, const struct xgpu_vulkan_adapter *adapter)
{
	int index;

	for (index = 0; index < count; index++)
	{
		if (ids[index][0] == adapter->vendor && ids[index][1] == adapter->device)
			return 1;
	}
	return 0;
}

/* whether a layer the game turns off is one the loader has, as the player's
environment leaves it (its layers' manifests read, no instance made) */
static int filtered_layer_present(void)
{
	VkLayerProperties layers[64];
	uint32_t count = 64, index;
	size_t filter;
	int present = 0;

	loader_environment_set(0);
	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		count = 0;
	loader_environment_set(loader_environment.filters);
	for (index = 0; index < count && !present; index++)
	{
		for (filter = 0; filter < sizeof(layer_filters) / sizeof(layer_filters[0]); filter++)
			present |= (loader_environment.filters & layer_filters[filter].bit) &&
				text_has_folded(layers[index].layerName, layer_filters[filter].part);
	}
	return present;
}

/* #1283: on a computer with more than one GPU, for each NVIDIA or AMD card
DXGI lists that Vulkan lists too, which of the game's layer filters made it
visible: the loader asked again (a bare instance, at the start alone) with
none of them, and then with each alone. A report's log then says which layer
hid it rather than that it is listed */
static void layer_filters_explain(const struct xgpu_vulkan_options *options,
	const VkPhysicalDeviceProperties *properties, uint32_t count)
{
	enum { MOST = 16 };
	uint32_t none[MOST][2], alone[2][MOST][2];
	int none_count = -2, alone_count[2] = { -2, -2 }, hardware = 0, index;
	uint32_t device;
	size_t filter;

	for (index = 0; index < options->adapter_count; index++)
		hardware += !options->adapters[index].software;
	if (!loader_environment.filters || hardware < 2)
		return;
	/* (the extra instances cost the start's time: only where a card is
	missing, or one of the layers the game turns off is there to turn off) */
	if (!vk.adapter_missing[0] && !filtered_layer_present())
		return;
	for (index = 0; index < options->adapter_count; index++)
	{
		const struct xgpu_vulkan_adapter *adapter = &options->adapters[index];
		char which[160];
		int listed = 0, other;

		if (adapter->software || (adapter->vendor != 0x10de && adapter->vendor != 0x1002))
			continue;
		for (device = 0; device < count && !listed; device++)
			listed = properties[device].vendorID == adapter->vendor && properties[device].deviceID == adapter->device;
		/* (the same card twice in DXGI's list: told once) */
		for (other = 0; other < index && listed; other++)
			listed = !(options->adapters[other].vendor == adapter->vendor &&
				options->adapters[other].device == adapter->device);
		if (none_count == -2)
			none_count = probe_devices(0, none, MOST);
		if (none_count < 0)
			return;
		if (!listed)
		{
			if (!probe_lists((const uint32_t (*)[2])none, none_count, adapter))
				host_logf(HOST_LOG_INFO, "vulkan: %s is not in Vulkan's list with or without the game's layer "
					"filters", adapter->name);
			continue;
		}
		if (probe_lists((const uint32_t (*)[2])none, none_count, adapter))
		{
			host_logf(HOST_LOG_INFO, "vulkan: %s is in Vulkan's list without the game's layer filters too",
				adapter->name);
			continue;
		}
		/* (each filter alone: the one that lists the card is the layer that
		hid it; neither alone, both together) */
		which[0] = 0;
		for (filter = 0; filter < sizeof(layer_filters) / sizeof(layer_filters[0]); filter++)
		{
			if (!(loader_environment.filters & layer_filters[filter].bit))
				continue;
			if (alone_count[filter] == -2)
				alone_count[filter] = probe_devices(layer_filters[filter].bit, alone[filter], MOST);
			if (alone_count[filter] >= 0 &&
				probe_lists((const uint32_t (*)[2])alone[filter], alone_count[filter], adapter))
			{
				size_t length = strlen(which);

				snprintf(which + length, sizeof(which) - length, "%s%s", length ? " and " : "",
					layer_filters[filter].name);
			}
		}
		host_logf(HOST_LOG_INFO, "vulkan: %s is in Vulkan's list because the game turned off %s; without that "
			"it is hidden (#1283)", adapter->name, which[0] ? which : "the layers it filters, both together");
	}
}
#endif

/* a physical device of Vulkan 1.3 with a graphics queue (that can present to
the surface, with one; VR's runtime's device may have none that can, and
then draws only the headset's frames), chosen by display.gpu and the rule
of xgpu_vulkan_gpu.h (#1269); every device listed in the log, with which
was chosen and why */
static int physical_choose(const struct xgpu_vulkan_options *options)
{
	enum { MOST = 32 };
	VkPhysicalDevice devices[MOST];
	VkPhysicalDeviceProperties properties[MOST];
	struct xgpu_gpu gpus[MOST];
	uint32_t families_chosen[MOST], async_families[MOST], timestamp_bits[MOST];
	const char *skipped[MOST];
	unsigned char luids[MOST][8];
	int luid_valid[MOST];
	char drivers[MOST][96];
	uint32_t count = 0, index;
	char why[256];
	int chosen;

	vk.async_family = UINT32_MAX;

	if (options->choose_physical)
	{
		devices[0] = options->choose_physical(vk.instance);
		if (!devices[0])
			return 0;
		count = 1;
	}
	else
	{
		/* Query the count before fetching handles. Some Android drivers
		leave the supplied count unchanged when the array is larger than
		the device list, so the loader then dereferences unwritten handles.
		(VK_INCOMPLETE past MOST: the first MOST.) */
		if (!check(vkEnumeratePhysicalDevices(vk.instance, &count, NULL), "vkEnumeratePhysicalDevices"))
			return 0;
		if (count > MOST)
			count = MOST;
		if (count && !check(vkEnumeratePhysicalDevices(vk.instance, &count, devices), "vkEnumeratePhysicalDevices"))
			return 0;
	}
	for (index = 0; index < count; index++)
	{
		VkPhysicalDeviceIDProperties id;
		VkPhysicalDeviceDriverProperties driver;
		VkPhysicalDeviceProperties2 properties2;
		VkPhysicalDeviceMemoryProperties memory;
		VkQueueFamilyProperties families[16];
		uint32_t family_count = 16, family, heap;
		int graphics = -1;

		memset(&id, 0, sizeof(id));
		memset(&driver, 0, sizeof(driver));
		memset(&properties2, 0, sizeof(properties2));
		id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
		driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
		properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties2.pNext = &id;
		vkGetPhysicalDeviceProperties(devices[index], &properties[index]);
		/* (the driver's name and version, a 1.2 device's) */
		if (properties[index].apiVersion >= VK_API_VERSION_1_2)
			id.pNext = &driver;
		memset(&gpus[index], 0, sizeof(gpus[index]));
		gpus[index].name = properties[index].deviceName;
		gpus[index].type = (int)properties[index].deviceType;
		skipped[index] = NULL;
		families_chosen[index] = timestamp_bits[index] = 0;
		async_families[index] = UINT32_MAX;
		/* (vkGetPhysicalDeviceProperties2 is the device's own 1.1's: not
		asked of an older one) */
		if (properties[index].apiVersion >= VK_API_VERSION_1_1)
		{
			vkGetPhysicalDeviceProperties2(devices[index], &properties2);
			gpus[index].drives_display = options->display_luid_known && id.deviceLUIDValid &&
				!memcmp(id.deviceLUID, options->display_luid, 8);
		}
		luid_valid[index] = id.deviceLUIDValid != 0;
		memcpy(luids[index], id.deviceLUID, 8);
		if (driver.driverName[0])
			snprintf(drivers[index], sizeof(drivers[index]), "%s%s%s", driver.driverName, driver.driverInfo[0] ? " " : "",
				driver.driverInfo);
		else
			snprintf(drivers[index], sizeof(drivers[index]), "driver %08x", properties[index].driverVersion);
		vkGetPhysicalDeviceMemoryProperties(devices[index], &memory);
		for (heap = 0; heap < memory.memoryHeapCount; heap++)
		{
			if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
				gpus[index].local_memory += memory.memoryHeaps[heap].size;
		}
		if (properties[index].apiVersion < VK_API_VERSION_1_3)
		{
			skipped[index] = "below Vulkan 1.3";
			continue;
		}
		vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &family_count, families);
		for (family = 0; family < family_count; family++)
		{
			VkBool32 present = VK_TRUE;

			if (!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
				continue;
			if (vk.surface)
				vkGetPhysicalDeviceSurfaceSupportKHR(devices[index], family, vk.surface, &present);
			if (graphics < 0 && options->choose_physical)
				graphics = (int)family;
			if (!present)
				continue;
			graphics = (int)family;
			break;
		}
		if (graphics < 0)
		{
			skipped[index] = vk.surface ? "no graphics queue that presents to the window" : "no graphics queue";
			continue;
		}
		gpus[index].usable = 1;
		families_chosen[index] = (uint32_t)graphics;
		timestamp_bits[index] = families[graphics].timestampValidBits;
		for (family = 0; family < family_count; family++)
		{
			if ((families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
				!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
				families[family].queueCount > 0)
			{
				async_families[index] = family;
				break;
			}
		}
	}
	if (options->choose_physical)
	{
		/* (the headset's runtime's device, which OpenXR requires: VR is
		being started, host_vulkan.c) */
		chosen = gpus[0].usable ? 0 : -1;
		snprintf(why, sizeof(why), "the headset's runtime's device");
	}
	else
		chosen = xgpu_gpu_choose(gpus, (int)count, options->gpu, why, sizeof(why));
	for (index = 0; index < count; index++)
	{
		host_logf(HOST_LOG_INFO, "vulkan: GPU %u of %u: %s (%s, vendor %04x, Vulkan %u.%u.%u, %s, %llu MB device-local%s): %s%s",
			index, count, properties[index].deviceName, xgpu_gpu_type_name(gpus[index].type), properties[index].vendorID,
			VK_API_VERSION_MAJOR(properties[index].apiVersion), VK_API_VERSION_MINOR(properties[index].apiVersion),
			VK_API_VERSION_PATCH(properties[index].apiVersion), drivers[index],
			(unsigned long long)(gpus[index].local_memory >> 20),
			gpus[index].drives_display ? ", drives the window's display" : "",
			(int)index == chosen ? "chosen, " : skipped[index] ? "not usable, " : "not chosen",
			(int)index == chosen ? why : skipped[index] ? skipped[index] : "");
	}
	if (!count)
		host_logf(HOST_LOG_INFO, "vulkan: the loader lists no GPU");
	layers_log(count ? devices[0] : VK_NULL_HANDLE);
	adapters_log(options, properties, luids, luid_valid, count);
#ifdef _WIN32
	if (!options->choose_physical)
		layer_filters_explain(options, properties, count);
#endif
	if (chosen < 0)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: no device of Vulkan 1.3 with a graphics queue%s (%u listed)",
			vk.surface ? " that presents to the window" : "", count);
		return 0;
	}
	/* (the usable devices, in the loader's order, each with display.gpu's
	value that chooses it: its name, or its index beside a twin) */
	memset(&vk.gpus, 0, sizeof(vk.gpus));
	vk.gpus.chosen = -1;
	for (index = 0; index < count && !options->choose_physical; index++)
	{
		int32_t at = vk.gpus.count;

		if (!gpus[index].usable || at >= XGPU_STREAM_GPUS_MOST)
			continue;
		xgpu_gpu_setting(gpus, (int)count, (int)index, vk.gpus.values[at], sizeof(vk.gpus.values[at]));
		snprintf(vk.gpus.names[at], sizeof(vk.gpus.names[at]), "%s", properties[index].deviceName);
		if ((int)index == chosen)
			vk.gpus.chosen = at;
		vk.gpus.count++;
	}
	vk.gpu_index = (uint32_t)chosen;
	vk.gpu_count = count;
	vk.queue_family = families_chosen[chosen];
	{
		/* Wave 74 / Wave 18A: Enable async compute with strictly scoped CONCURRENT sharing by
		   default on AMD RDNA (dedicated ACE queues). On NVIDIA Ada, A/B benchmarks proved
		   a second queue + CONCURRENT buffers slow DLSS-RR (+0.31 ms) and Wavefront PT (+0.45 ms)
		   even when strictly scoped to air overlap, so keep NVIDIA opt-in (HALO_VK_ASYNC_COMPUTE=1).
		   HALO_VK_ASYNC_COMPUTE accepts "auto" (or unset = AMD default), "1" (force on), "0" (off). */
		const char *async_env = getenv("HALO_VK_ASYNC_COMPUTE");
		int is_amd = properties[chosen].vendorID == 0x1002u;
		int async_wanted = (!async_env || !*async_env || strcmp(async_env, "auto") == 0) ? is_amd :
			(strcmp(async_env, "1") == 0);
		int async_enabled = options->create_device == NULL && async_wanted;

		vk.async_images_concurrent = async_enabled;
		if (async_enabled && async_families[chosen] != UINT32_MAX &&
			async_families[chosen] != families_chosen[chosen])
			vk.async_family = async_families[chosen];
		else
			vk.async_family = UINT32_MAX;
	}
	vk.timestamp_bits = timestamp_bits[chosen];
	vk.physical = devices[chosen];
	vkGetPhysicalDeviceProperties(vk.physical, &vk.properties);
	vkGetPhysicalDeviceMemoryProperties(vk.physical, &vk.memory_properties);
	vk.capabilities.gpu_timestamps = vk.timestamp_bits > 0 && vk.properties.limits.timestampPeriod > 0.0f;
	return 1;
}

void xgpu_vulkan_gpus(struct xgpu_stream_gpus *gpus)
{
	*gpus = vk.gpus;
}

static int device_make(const struct xgpu_vulkan_options *options)
{
	VkPhysicalDeviceFeatures2 available;
	VkPhysicalDeviceVulkan11Features available11;
	VkPhysicalDeviceVulkan12Features available12;
	VkPhysicalDeviceVulkan13Features available13;
	VkPhysicalDeviceCustomBorderColorFeaturesEXT available_border;
	VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT available_cube, cube;
	VkPhysicalDeviceFeatures2 features;
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable_info;
	VkPhysicalDeviceMultiviewFeatures multiview;
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline;
	VkPhysicalDeviceHostQueryResetFeatures query_reset;
	VkPhysicalDeviceDynamicRenderingFeatures rendering;
	VkPhysicalDeviceSynchronization2Features sync2;
	VkPhysicalDevicePipelineCreationCacheControlFeatures cache_control;
	VkPhysicalDeviceCustomBorderColorFeaturesEXT border;
	VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR available_local_read, local_read;
	VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT available_order, order;
	VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT available_interlock, interlock;
	VkPhysicalDeviceImageCompressionControlFeaturesEXT available_compression, compression;
	VkDriverId driver = driver_id();
	VkDeviceQueueCreateInfo queues[2];
	uint32_t queue_count = 1;
	VkDeviceCreateInfo info;
	const char *extensions[48];
	uint32_t extension_count = 0;
	float priority = 1.0f;
	/* (display.temporal_aa "dlss": NVIDIA's NGX on an NVIDIA GPU, its
	module loaded: xgpu_vulkan_dlss.c) */
	int dlss = vk.properties.vendorID == 0x10de && xgpu_vulkan_dlss_load();
	/* (HALO_VULKAN_NO_CUSTOM_BORDER_COLORS: as a device without them, whose
	shaders draw the border colours, Metal's way: to test that path) */
	int custom_border = device_has_extension(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_CUSTOM_BORDER_COLORS");
	int non_seamless = device_has_extension(VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME);
	/* (display.hdr's: the colour attachment read where it is drawn, in
	rasterization order where the device can; the swapchain's metadata) */
	int local_reads = HDR_POSSIBLE && device_has_extension(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
	int ordered = local_reads && device_has_extension(VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME);
	/* (else the fragment shader interlock, where the targets the interlocked
	draws write as storage images can be made uncompressed, or the driver is
	NVIDIA's, whose compression they were right with (an RTX 4090, 615.78);
	HALO_VULKAN_NO_INTERLOCK: as a device without it, whose draws' own
	triangles are unordered) */
	int interlocks = local_reads && device_has_extension(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_INTERLOCK");
	int compression_control = interlocks && device_has_extension(VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME);
	int metadata = HDR_POSSIBLE && vk.colorspaces && device_has_extension(VK_EXT_HDR_METADATA_EXTENSION_NAME);
	/* (display.low_latency: when each present reaches the screen, and NVIDIA Reflex) */
	int present_ids = device_has_extension(VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
		device_has_extension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
	int display_timing = device_has_extension(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
#ifdef VK_NV_low_latency2
	int low_latency2 = (vk.surface || vk.surface_create) &&
		device_has_extension(VK_NV_LOW_LATENCY_2_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_REFLEX");
#endif
	/* (debug.vulkan_push_textures: the per-draw texture set pushed into the
	command buffer, where the device offers it: its images need no descriptor
	set or descriptor-pool space) */
	int push_descriptors = options->push_textures && device_has_extension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
#ifdef VK_EXT_external_memory_host
	const char *no_zero_copy_ring = getenv("HALO_VULKAN_NO_ZERO_COPY_RING");
	int external_memory_host = !(no_zero_copy_ring && *no_zero_copy_ring && strcmp(no_zero_copy_ring, "0")) &&
		device_has_extension(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
#endif
	VkPhysicalDevicePresentIdFeaturesKHR available_id, present_id;
	VkPhysicalDevicePresentWaitFeaturesKHR available_wait, present_wait;
	/* (display.ambient_occlusion "ray_traced": ray queries through
	acceleration structures, where the device has them, xgpu_vulkan_rt.c;
	HALO_VULKAN_NO_RAY_QUERIES as a device without them. Not a processor's
	(llvmpipe's): its ray tracing is no faster than the distance field's
	rays, and Mesa 25's crashed in its own code as the scene was built
	again each frame, on the Spark) */
	int ray_queries = device_has_extension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
		device_has_extension(VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
		device_has_extension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) &&
		vk.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && !getenv("HALO_VULKAN_NO_RAY_QUERIES");
	VkPhysicalDeviceAccelerationStructureFeaturesKHR available_structures, structures;
	VkPhysicalDeviceRayQueryFeaturesKHR available_queries, queries;
	/* (and the alpha-tested triangles' opacity micromaps where the device
	has them, xgpu_vulkan_rt.c's rt_omm_*; HALO_VULKAN_NO_MICROMAPS as a
	device without them) */
	int micromaps = ray_queries && device_has_extension(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_MICROMAPS");
	VkPhysicalDeviceOpacityMicromapFeaturesEXT available_micromaps, micromap_features;
#ifdef VK_KHR_ray_tracing_position_fetch
	/* Wave 67: Wave 63D's 1-load precomputed oct16 face normal replaces position_fetch +
	 * 2 extra SSBO loads + cross/inversesqrt AND drops ALLOW_DATA_ACCESS_BIT_KHR on all
	 * BLASes for tighter BVH leaves on both NVIDIA Ada and AMD RDNA; keep opt-in. */
	const char *pf_env = getenv("HALO_VULKAN_POSITION_FETCH");
	int position_fetch = ray_queries && driver != VK_DRIVER_ID_MESA_RADV &&
		device_has_extension(VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME) &&
		pf_env && strcmp(pf_env, "1") == 0;
	VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR available_pos_fetch, pos_fetch_features;
#endif
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	const char *ser_env = getenv("HALO_PT_SER");
	/* Multi-stage Hardware SER (rgen+rahit+lean 358 KiB bsp/model.rchit + 2-bounce GI)
	 * matches or beats 1-bounce compute wavefront on RTX 4090 (3.25 ms vs 3.26 ms); enable
	 * by default when VK_NV_ray_tracing_invocation_reorder is present (HALO_PT_SER=0 off). */
	int ray_tracing_ser = ray_queries &&
		device_has_extension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) &&
		device_has_extension(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME) &&
		(!ser_env || strcmp(ser_env, "0") != 0);
	VkPhysicalDeviceRayTracingPipelineFeaturesKHR available_rt_pipeline, rt_pipeline_features;
	VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV available_ser, ser_features;
#endif
	/* (floats added atomically in a storage buffer: the radiance cache's
	update; HALO_VULKAN_NO_FLOAT_ATOMICS as a device without them) */
	int float_atomics = device_has_extension(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_FLOAT_ATOMICS");
	VkPhysicalDeviceShaderAtomicFloatFeaturesEXT available_floats, float_features;
	/* (display.temporal_aa "fsr" by AMD's FSR 4, xgpu_vulkan_fsr4.c: on an
	AMD GPU with AMD's DLLs found alone, the features its shaders use, as
	ffx-vk-linux's probe asks for them, those the device has: 16-bit floats
	and 8-bit integers, their storage, integer dot products, the subgroups'
	size, the memory model, compute shaders' derivatives, AMD's coherent
	memory, cooperative matrices and 8-bit floats. Elsewhere none of it: the
	device as it was) */
	int fsr4 = xgpu_vulkan_fsr4_wanted(vk.properties.vendorID);
	int fsr4_derivatives_have = fsr4 && device_has_extension(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
	int fsr4_coherent_have = fsr4 && device_has_extension(VK_AMD_DEVICE_COHERENT_MEMORY_EXTENSION_NAME);
	int fsr4_matrix_have = fsr4 && device_has_extension(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
	int fsr4_float8_have = fsr4 && device_has_extension(VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
	int fsr4_maintenance_have = fsr4_matrix_have &&
		device_has_extension(VK_EXT_COOPERATIVE_MATRIX_MAINTENANCE_1_EXTENSION_NAME);
	int fsr4_conversions = 0;
	VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR available_derivatives, fsr4_derivatives;
	VkPhysicalDeviceCoherentMemoryFeaturesAMD available_coherent, fsr4_coherent;
	VkPhysicalDeviceCooperativeMatrixFeaturesKHR available_matrix, fsr4_matrix;
	VkPhysicalDeviceShaderFloat8FeaturesEXT available_float8, fsr4_float8;
	VkPhysicalDeviceCooperativeMatrixMaintenance1FeaturesEXT available_maintenance, fsr4_maintenance;
	VkPhysicalDeviceShaderFloat16Int8Features fsr4_float16;
	VkPhysicalDevice16BitStorageFeatures fsr4_storage16;
	VkPhysicalDevice8BitStorageFeatures fsr4_storage8;
	VkPhysicalDeviceShaderIntegerDotProductFeatures fsr4_dot;
	VkPhysicalDeviceSubgroupSizeControlFeatures fsr4_subgroups;
	VkPhysicalDeviceVulkanMemoryModelFeatures fsr4_memory_model;
	VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures fsr4_subgroup_types;
	VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures fsr4_layouts;
	VkPhysicalDeviceBufferDeviceAddressFeatures addresses;
	VkPhysicalDeviceDescriptorIndexingFeatures indexing;
	int indexing_chained = 0;
	void **chain;

	memset(&available, 0, sizeof(available));
	memset(&available11, 0, sizeof(available11));
	memset(&available12, 0, sizeof(available12));
	memset(&available13, 0, sizeof(available13));
	memset(&available_border, 0, sizeof(available_border));
	available.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	available11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
	available12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	available13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	available_border.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
	memset(&available_cube, 0, sizeof(available_cube));
	available_cube.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT;
	available.pNext = &available11;
	available11.pNext = &available12;
	available12.pNext = &available13;
	chain = &available13.pNext;
	if (custom_border)
	{
		*chain = &available_border;
		chain = &available_border.pNext;
	}
	if (non_seamless)
	{
		*chain = &available_cube;
		chain = &available_cube.pNext;
	}
	memset(&available_local_read, 0, sizeof(available_local_read));
	available_local_read.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR;
	memset(&available_order, 0, sizeof(available_order));
	available_order.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT;
	if (local_reads)
	{
		*chain = &available_local_read;
		chain = &available_local_read.pNext;
	}
	if (ordered)
	{
		*chain = &available_order;
		chain = &available_order.pNext;
	}
	memset(&available_interlock, 0, sizeof(available_interlock));
	available_interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
	if (interlocks)
	{
		*chain = &available_interlock;
		chain = &available_interlock.pNext;
	}
	memset(&available_compression, 0, sizeof(available_compression));
	available_compression.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT;
	if (compression_control)
	{
		*chain = &available_compression;
		chain = &available_compression.pNext;
	}
	memset(&available_structures, 0, sizeof(available_structures));
	available_structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
	memset(&available_queries, 0, sizeof(available_queries));
	available_queries.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
	if (ray_queries)
	{
		*chain = &available_structures;
		available_structures.pNext = &available_queries;
		chain = &available_queries.pNext;
	}
	memset(&available_micromaps, 0, sizeof(available_micromaps));
	available_micromaps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT;
	if (micromaps)
	{
		*chain = &available_micromaps;
		chain = &available_micromaps.pNext;
	}
#ifdef VK_KHR_ray_tracing_position_fetch
	memset(&available_pos_fetch, 0, sizeof(available_pos_fetch));
	available_pos_fetch.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR;
	if (position_fetch)
	{
		*chain = &available_pos_fetch;
		chain = &available_pos_fetch.pNext;
	}
#endif
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	memset(&available_rt_pipeline, 0, sizeof(available_rt_pipeline));
	available_rt_pipeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
	memset(&available_ser, 0, sizeof(available_ser));
	available_ser.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV;
	if (ray_tracing_ser)
	{
		*chain = &available_rt_pipeline;
		available_rt_pipeline.pNext = &available_ser;
		chain = &available_ser.pNext;
	}
#endif
	memset(&available_floats, 0, sizeof(available_floats));
	available_floats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
	if (float_atomics)
	{
		*chain = &available_floats;
		chain = &available_floats.pNext;
	}
	memset(&available_id, 0, sizeof(available_id));
	available_id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
	memset(&available_wait, 0, sizeof(available_wait));
	available_wait.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
	if (present_ids)
	{
		*chain = &available_id;
		available_id.pNext = &available_wait;
		chain = &available_wait.pNext;
	}
	memset(&available_derivatives, 0, sizeof(available_derivatives));
	available_derivatives.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR;
	memset(&available_coherent, 0, sizeof(available_coherent));
	available_coherent.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COHERENT_MEMORY_FEATURES_AMD;
	memset(&available_matrix, 0, sizeof(available_matrix));
	available_matrix.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
	memset(&available_float8, 0, sizeof(available_float8));
	available_float8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT;
	memset(&available_maintenance, 0, sizeof(available_maintenance));
	available_maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_MAINTENANCE_1_FEATURES_EXT;
	if (fsr4_derivatives_have)
	{
		*chain = &available_derivatives;
		chain = &available_derivatives.pNext;
	}
	if (fsr4_coherent_have)
	{
		*chain = &available_coherent;
		chain = &available_coherent.pNext;
	}
	if (fsr4_matrix_have)
	{
		*chain = &available_matrix;
		chain = &available_matrix.pNext;
	}
	if (fsr4_float8_have)
	{
		*chain = &available_float8;
		chain = &available_float8.pNext;
	}
	if (fsr4_maintenance_have)
	{
		*chain = &available_maintenance;
		chain = &available_maintenance.pNext;
	}
	vkGetPhysicalDeviceFeatures2(vk.physical, &available);
	if (!required_features(&available, &available12, &available13) || !depth_format_choose())
		return 0;

	memset(&features, 0, sizeof(features));
	memset(&multiview, 0, sizeof(multiview));
	memset(&timeline, 0, sizeof(timeline));
	memset(&query_reset, 0, sizeof(query_reset));
	memset(&rendering, 0, sizeof(rendering));
	memset(&border, 0, sizeof(border));
	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	multiview.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
	timeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
	query_reset.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES;
	rendering.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
	border.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
	/* OpenXR runtimes may add their own required features. The individual
	structures let them find ours without mixing a promoted feature with
	its aggregate Vulkan 1.2 structure (as Monado does for timelines). */
	features.pNext = &multiview;
	multiview.pNext = &timeline;
	timeline.pNext = &query_reset;
	query_reset.pNext = &rendering;
	multiview.multiview = available11.multiview;
	features.features.depthClamp = available.features.depthClamp;
	vk.capabilities.depth_clamp = available.features.depthClamp;
	features.features.fillModeNonSolid = available.features.fillModeNonSolid;
	features.features.samplerAnisotropy = available.features.samplerAnisotropy;
	/* (attachments blended or written each their own way: the material
	pass's targets, a decal's into them) */
	features.features.independentBlend = available.features.independentBlend;
	features.features.largePoints = available.features.largePoints;
	features.features.occlusionQueryPrecise = available.features.occlusionQueryPrecise;
	features.features.textureCompressionBC = available.features.textureCompressionBC;
	features.features.textureCompressionASTC_LDR = available.features.textureCompressionASTC_LDR;
	features.features.fragmentStoresAndAtomics = available.features.fragmentStoresAndAtomics;
	features.features.shaderImageGatherExtended = VK_FALSE;
	/* (display.temporal_aa "fsr": AMD FSR's compute passes' storage images,
	of the extended formats, written and read without a format) */
	features.features.shaderStorageImageExtendedFormats = available.features.shaderStorageImageExtendedFormats;
	features.features.shaderStorageImageReadWithoutFormat = available.features.shaderStorageImageReadWithoutFormat;
	features.features.shaderStorageImageWriteWithoutFormat = available.features.shaderStorageImageWriteWithoutFormat;
	features.features.multiDrawIndirect = available.features.multiDrawIndirect;
	features.features.drawIndirectFirstInstance = available.features.drawIndirectFirstInstance;
	timeline.timelineSemaphore = VK_TRUE;
	query_reset.hostQueryReset = VK_TRUE;
	rendering.dynamicRendering = VK_TRUE;
	/* (a window that has no surface now may have one later: the swapchain
	where the device has it) */
	if (vk.surface || (vk.surface_create && device_has_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME)))
		extensions[extension_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	if (push_descriptors)
		extensions[extension_count++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
	if (available12.drawIndirectCount && device_has_extension(VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME))
		extensions[extension_count++] = VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME;
	chain = &rendering.pNext;
	if (available13.synchronization2)
	{
		memset(&sync2, 0, sizeof(sync2));
		sync2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
		sync2.synchronization2 = VK_TRUE;
		*chain = &sync2;
		chain = &sync2.pNext;
	}
	if (vk.properties.apiVersion >= VK_API_VERSION_1_3 && available13.pipelineCreationCacheControl)
	{
		memset(&cache_control, 0, sizeof(cache_control));
		cache_control.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES;
		cache_control.pipelineCreationCacheControl = VK_TRUE;
		*chain = &cache_control;
		chain = &cache_control.pNext;
		vk.pipeline_cache_control = 1;
	}
	if (custom_border && available_border.customBorderColors && available_border.customBorderColorWithoutFormat)
	{
		extensions[extension_count++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
		border.customBorderColors = VK_TRUE;
		border.customBorderColorWithoutFormat = VK_TRUE;
		*chain = &border;
		chain = &border.pNext;
		vk.capabilities.custom_border_colors = 1;
	}
	if (non_seamless && available_cube.nonSeamlessCubeMap)
	{
		memset(&cube, 0, sizeof(cube));
		cube.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT;
		cube.nonSeamlessCubeMap = VK_TRUE;
		extensions[extension_count++] = VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME;
		*chain = &cube;
		chain = &cube.pNext;
		vk.non_seamless = 1;
	}
	/* display.hdr: draws that read the pixel they draw over (and each
	sample's own, of a multisampled target: sample shading), into half
	floats they blend */
	if (local_reads && available_local_read.dynamicRenderingLocalRead && available.features.sampleRateShading &&
		format_has(VK_FORMAT_R16G16B16A16_SFLOAT, 0, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT))
	{
		memset(&local_read, 0, sizeof(local_read));
		local_read.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR;
		local_read.dynamicRenderingLocalRead = VK_TRUE;
		extensions[extension_count++] = VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME;
		*chain = &local_read;
		chain = &local_read.pNext;
		features.features.sampleRateShading = VK_TRUE;
		vk.capabilities.color_read = 1;
		if (ordered && available_order.rasterizationOrderColorAttachmentAccess)
		{
			memset(&order, 0, sizeof(order));
			order.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT;
			order.rasterizationOrderColorAttachmentAccess = VK_TRUE;
			extensions[extension_count++] = VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME;
			*chain = &order;
			chain = &order.pNext;
			vk.capabilities.raster_order = 1;
		}
		else if (interlocks && available_interlock.fragmentShaderPixelInterlock &&
			available.features.shaderStorageImageMultisample &&
			format_has(VK_FORMAT_R16G16B16A16_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
			(available_compression.imageCompressionControl || driver == VK_DRIVER_ID_NVIDIA_PROPRIETARY))
		{
			memset(&interlock, 0, sizeof(interlock));
			interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
			interlock.fragmentShaderPixelInterlock = VK_TRUE;
			interlock.fragmentShaderSampleInterlock = available_interlock.fragmentShaderSampleInterlock;
			extensions[extension_count++] = VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME;
			*chain = &interlock;
			chain = &interlock.pNext;
			features.features.shaderStorageImageMultisample = VK_TRUE;
			vk.capabilities.pixel_interlock = 1;
			/* Only disable DCC compression on RADV (Mesa RDNA 3.5 interlock bug);
			   keep full hardware lossless Delta Color Compression active on NVIDIA. */
			if (available_compression.imageCompressionControl && driver != VK_DRIVER_ID_NVIDIA_PROPRIETARY)
			{
				memset(&compression, 0, sizeof(compression));
				compression.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT;
				compression.imageCompressionControl = VK_TRUE;
				extensions[extension_count++] = VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME;
				*chain = &compression;
				chain = &compression.pNext;
				vk.compression_control = 1;
			}
			vk.capabilities.sample_interlock = available_interlock.fragmentShaderSampleInterlock != 0;
		}
	}
	if (metadata && (vk.surface || vk.surface_create))
	{
		extensions[extension_count++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
		vk.hdr_metadata = 1;
	}
	vk.present_wait = vk.display_timing = 0;
	if ((vk.surface || vk.surface_create) && present_ids && available_id.presentId && available_wait.presentWait)
	{
		memset(&present_id, 0, sizeof(present_id));
		present_id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
		present_id.presentId = VK_TRUE;
		memset(&present_wait, 0, sizeof(present_wait));
		present_wait.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
		present_wait.presentWait = VK_TRUE;
		present_id.pNext = &present_wait;
		*chain = &present_id;
		chain = &present_wait.pNext;
		extensions[extension_count++] = VK_KHR_PRESENT_ID_EXTENSION_NAME;
		extensions[extension_count++] = VK_KHR_PRESENT_WAIT_EXTENSION_NAME;
		vk.present_wait = 1;
	}
	/* (display timing only where present wait is not, Android's, unless
	asked for: gamescope's layer on the Steam Deck answered its past times
	VK_INCOMPLETE without end, and crashed as a swapchain was made from one
	whose times had been asked for; present wait alone paces the frames
	there, its return gamescope's latch, HALO_VULKAN_DISPLAY_TIMING=1 asks
	for both) */
	if ((vk.surface || vk.surface_create) && display_timing && !getenv("HALO_VULKAN_NO_DISPLAY_TIMING") &&
		(!vk.present_wait || getenv("HALO_VULKAN_NO_PRESENT_WAIT") || getenv("HALO_VULKAN_DISPLAY_TIMING")))
	{
		extensions[extension_count++] = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
		vk.display_timing = 1;
	}
	vk.low_latency2 = 0;
#ifdef VK_NV_low_latency2
	if (low_latency2)
	{
		extensions[extension_count++] = VK_NV_LOW_LATENCY_2_EXTENSION_NAME;
		vk.low_latency2 = 1;
	}
#endif
	vk.capabilities.float_atomics = 0;
	if (float_atomics && available_floats.shaderBufferFloat32AtomicAdd)
	{
		memset(&float_features, 0, sizeof(float_features));
		float_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
		float_features.shaderBufferFloat32AtomicAdd = VK_TRUE;
		*chain = &float_features;
		chain = &float_features.pNext;
		extensions[extension_count++] = VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME;
		vk.capabilities.float_atomics = 1;
	}
	memset(&indexing, 0, sizeof(indexing));
	indexing.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
	vk.capabilities.ray_queries = 0;
	/* (and the hit set's textures indexed per pixel: xgpu_vulkan_rt.c) */
	if (ray_queries && available_structures.accelerationStructure && available_queries.rayQuery &&
		available12.bufferDeviceAddress && available12.shaderSampledImageArrayNonUniformIndexing)
	{
		memset(&structures, 0, sizeof(structures));
		structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
		structures.accelerationStructure = VK_TRUE;
		memset(&queries, 0, sizeof(queries));
		queries.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
		queries.rayQuery = VK_TRUE;
		memset(&addresses, 0, sizeof(addresses));
		addresses.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
		addresses.bufferDeviceAddress = VK_TRUE;
		indexing.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
		structures.pNext = &queries;
		queries.pNext = &addresses;
		addresses.pNext = &indexing;
		*chain = &structures;
		chain = &indexing.pNext;
		indexing_chained = 1;
		extensions[extension_count++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
		extensions[extension_count++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
		extensions[extension_count++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
		vk.capabilities.ray_queries = 1;
		vk.capabilities.ray_tracing_position_fetch = 0;
#ifdef VK_KHR_ray_tracing_position_fetch
		if (position_fetch && available_pos_fetch.rayTracingPositionFetch)
		{
			memset(&pos_fetch_features, 0, sizeof(pos_fetch_features));
			pos_fetch_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR;
			pos_fetch_features.rayTracingPositionFetch = VK_TRUE;
			*chain = &pos_fetch_features;
			chain = &pos_fetch_features.pNext;
			extensions[extension_count++] = VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME;
			vk.capabilities.ray_tracing_position_fetch = 1;
		}
#endif
		vk.capabilities.ray_tracing_ser = 0;
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
		if (ray_tracing_ser && available_rt_pipeline.rayTracingPipeline &&
			available_rt_pipeline.rayTracingPipelineTraceRaysIndirect &&
			available_ser.rayTracingInvocationReorder)
		{
			memset(&rt_pipeline_features, 0, sizeof(rt_pipeline_features));
			rt_pipeline_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
			rt_pipeline_features.rayTracingPipeline = VK_TRUE;
			rt_pipeline_features.rayTracingPipelineTraceRaysIndirect = VK_TRUE;
			memset(&ser_features, 0, sizeof(ser_features));
			ser_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV;
			ser_features.rayTracingInvocationReorder = VK_TRUE;
			*chain = &rt_pipeline_features;
			rt_pipeline_features.pNext = &ser_features;
			chain = &ser_features.pNext;
			extensions[extension_count++] = VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;
			extensions[extension_count++] = VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME;
			vk.capabilities.ray_tracing_ser = 1;
		}
#endif
		vk.micromaps = 0;
		if (micromaps && available_micromaps.micromap)
		{
			memset(&micromap_features, 0, sizeof(micromap_features));
			micromap_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT;
			micromap_features.micromap = VK_TRUE;
			*chain = &micromap_features;
			chain = &micromap_features.pNext;
			extensions[extension_count++] = VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME;
			vk.micromaps = 1;
		}
	}
	/* (bindless UPDATE_AFTER_BIND descriptor indexing for RT hit textures: DX8-3) */
	vk.update_after_bind = 0;
	{
		const char *bindless_env = getenv("HALO_VK_BINDLESS");

		if (available12.descriptorBindingSampledImageUpdateAfterBind &&
			available12.descriptorBindingPartiallyBound &&
			available12.runtimeDescriptorArray &&
			(!bindless_env || strcmp(bindless_env, "0") != 0))
		{
			indexing.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
			indexing.descriptorBindingPartiallyBound = VK_TRUE;
			indexing.runtimeDescriptorArray = VK_TRUE;
			if (!indexing_chained)
			{
				*chain = &indexing;
				chain = &indexing.pNext;
				indexing_chained = 1;
			}
			vk.update_after_bind = 1;
			host_logf(HOST_LOG_INFO, "vulkan: bindless update-after-bind descriptors enabled");
		}
	}
	/* Enable Vulkan 1.2 shaderFloat16 on all devices that support it (used by wavefront PT
	kernels for reduced VGPR pressure; FSR 4 also requests shaderInt8 in the same struct). */
	memset(&fsr4_float16, 0, sizeof(fsr4_float16));
	fsr4_float16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
	fsr4_float16.shaderFloat16 = available12.shaderFloat16;
	fsr4_float16.shaderInt8 = fsr4 ? available12.shaderInt8 : VK_FALSE;
	if (fsr4_float16.shaderFloat16 || fsr4_float16.shaderInt8)
	{
		*chain = &fsr4_float16;
		chain = &fsr4_float16.pNext;
	}
	/* (display.temporal_aa "fsr" by AMD's FSR 4: above, "fsr4") */
	if (fsr4)
	{
		features.features.shaderInt16 = available.features.shaderInt16;
		features.features.shaderInt64 = available.features.shaderInt64;
		memset(&fsr4_storage16, 0, sizeof(fsr4_storage16));
		fsr4_storage16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;
		fsr4_storage16.storageBuffer16BitAccess = available11.storageBuffer16BitAccess;
		fsr4_storage16.uniformAndStorageBuffer16BitAccess = available11.uniformAndStorageBuffer16BitAccess;
		fsr4_storage16.storagePushConstant16 = available11.storagePushConstant16;
		memset(&fsr4_storage8, 0, sizeof(fsr4_storage8));
		fsr4_storage8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES;
		fsr4_storage8.storageBuffer8BitAccess = available12.storageBuffer8BitAccess;
		fsr4_storage8.uniformAndStorageBuffer8BitAccess = available12.uniformAndStorageBuffer8BitAccess;
		fsr4_storage8.storagePushConstant8 = available12.storagePushConstant8;
		memset(&fsr4_dot, 0, sizeof(fsr4_dot));
		fsr4_dot.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES;
		fsr4_dot.shaderIntegerDotProduct = available13.shaderIntegerDotProduct;
		memset(&fsr4_subgroups, 0, sizeof(fsr4_subgroups));
		fsr4_subgroups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
		fsr4_subgroups.subgroupSizeControl = available13.subgroupSizeControl;
		fsr4_subgroups.computeFullSubgroups = available13.computeFullSubgroups;
		memset(&fsr4_memory_model, 0, sizeof(fsr4_memory_model));
		fsr4_memory_model.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES;
		fsr4_memory_model.vulkanMemoryModel = available12.vulkanMemoryModel;
		fsr4_memory_model.vulkanMemoryModelDeviceScope = available12.vulkanMemoryModelDeviceScope;
		memset(&fsr4_subgroup_types, 0, sizeof(fsr4_subgroup_types));
		fsr4_subgroup_types.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES;
		fsr4_subgroup_types.shaderSubgroupExtendedTypes = available12.shaderSubgroupExtendedTypes;
		/* (AMD's backend's barriers of a depth with a stencil name its depth
		alone; its descriptor set layouts' bindings are partially bound) */
		memset(&fsr4_layouts, 0, sizeof(fsr4_layouts));
		fsr4_layouts.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
		fsr4_layouts.separateDepthStencilLayouts = available12.separateDepthStencilLayouts;
		fsr4_subgroup_types.pNext = &fsr4_layouts;
		fsr4_storage16.pNext = &fsr4_storage8;
		fsr4_storage8.pNext = &fsr4_dot;
		fsr4_dot.pNext = &fsr4_subgroups;
		fsr4_subgroups.pNext = &fsr4_memory_model;
		fsr4_memory_model.pNext = &fsr4_subgroup_types;
		*chain = &fsr4_storage16;
		chain = &fsr4_layouts.pNext;
		/* (the descriptor indexing the ray queries' hit set asks for, where
		they are on, and partial binding with it; else that alone) */
		if (indexing_chained)
		{
			if (available12.descriptorBindingPartiallyBound)
				indexing.descriptorBindingPartiallyBound = VK_TRUE;
		}
		else
		{
			indexing.descriptorBindingPartiallyBound = available12.descriptorBindingPartiallyBound;
			*chain = &indexing;
			chain = &indexing.pNext;
			indexing_chained = 1;
		}
		if (fsr4_derivatives_have)
		{
			fsr4_derivatives = available_derivatives;
			fsr4_derivatives.pNext = NULL;
			*chain = &fsr4_derivatives;
			chain = &fsr4_derivatives.pNext;
			extensions[extension_count++] = VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
		}
		if (fsr4_coherent_have && available_coherent.deviceCoherentMemory)
		{
			fsr4_coherent = available_coherent;
			fsr4_coherent.pNext = NULL;
			*chain = &fsr4_coherent;
			chain = &fsr4_coherent.pNext;
			extensions[extension_count++] = VK_AMD_DEVICE_COHERENT_MEMORY_EXTENSION_NAME;
		}
		if (fsr4_matrix_have && available_matrix.cooperativeMatrix)
		{
			fsr4_matrix = available_matrix;
			fsr4_matrix.pNext = NULL;
			*chain = &fsr4_matrix;
			chain = &fsr4_matrix.pNext;
			extensions[extension_count++] = VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME;
			/* (its conversions: the bridge is told of them, as its probe does) */
			if (fsr4_maintenance_have && available_maintenance.cooperativeMatrixConversions)
			{
				fsr4_maintenance = available_maintenance;
				fsr4_maintenance.pNext = NULL;
				*chain = &fsr4_maintenance;
				chain = &fsr4_maintenance.pNext;
				extensions[extension_count++] = VK_EXT_COOPERATIVE_MATRIX_MAINTENANCE_1_EXTENSION_NAME;
				fsr4_conversions = 1;
			}
		}
		if (fsr4_float8_have && available_float8.shaderFloat8)
		{
			fsr4_float8 = available_float8;
			fsr4_float8.pNext = NULL;
			*chain = &fsr4_float8;
			chain = &fsr4_float8.pNext;
			extensions[extension_count++] = VK_EXT_SHADER_FLOAT8_EXTENSION_NAME;
		}
		host_logf(HOST_LOG_INFO, "vulkan: AMD's FSR 4 DLLs found: the device made with the features it uses");
	}
	else if (vk.properties.vendorID == 0x1002u && vk.properties.apiVersion >= VK_API_VERSION_1_3 &&
		available13.subgroupSizeControl)
	{
		memset(&fsr4_subgroups, 0, sizeof(fsr4_subgroups));
		fsr4_subgroups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
		fsr4_subgroups.subgroupSizeControl = VK_TRUE;
		*chain = &fsr4_subgroups;
		chain = &fsr4_subgroups.pNext;
	}
	vk.fsr4_dot = fsr4 && available13.shaderIntegerDotProduct && available12.shaderFloat16;
	vk.fsr4_conversions = fsr4_conversions;
	/* (HALO_VK_PIPELINE_STATS: pipeline_stats_log) */
	memset(&executable_info, 0, sizeof(executable_info));
	executable_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
	if (getenv("HALO_VK_PIPELINE_STATS") && device_has_extension(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME))
	{
		executable_info.pipelineExecutableInfo = VK_TRUE;
		*chain = &executable_info;
		chain = &executable_info.pNext;
		extensions[extension_count++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
		pipeline_stats.on = 1;
	}
#ifdef VK_EXT_external_memory_host
	if (external_memory_host && extension_count < 48)
		extensions[extension_count++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
	else
		external_memory_host = 0;
#endif
	/* (display.temporal_aa "dlss": the device's extensions NGX asks for, and
	buffer addresses, which it uses; nothing of it without its module) */
	if (dlss)
	{
		extension_count = xgpu_vulkan_dlss_device_extensions(vk.instance, vk.physical, vkGetInstanceProcAddr, extensions,
			extension_count, 48, device_has_extension);
		if (!vk.capabilities.ray_queries && available12.bufferDeviceAddress)
		{
			memset(&addresses, 0, sizeof(addresses));
			addresses.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
			addresses.bufferDeviceAddress = VK_TRUE;
			*chain = &addresses;
			chain = &addresses.pNext;
		}
	}

	memset(queues, 0, sizeof(queues));
	queues[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queues[0].queueFamilyIndex = vk.queue_family;
	queues[0].queueCount = 1;
	queues[0].pQueuePriorities = &priority;
	if (vk.async_family != UINT32_MAX && vk.async_family != vk.queue_family)
	{
		queues[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		queues[1].queueFamilyIndex = vk.async_family;
		queues[1].queueCount = 1;
		queues[1].pQueuePriorities = &priority;
		queue_count = 2;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.pNext = &features;
	info.queueCreateInfoCount = queue_count;
	info.pQueueCreateInfos = queues;
	info.enabledExtensionCount = extension_count;
	info.ppEnabledExtensionNames = extensions;
	if (!check(options->create_device ?
		options->create_device(vkGetInstanceProcAddr, vk.physical, &info, NULL, &vk.device) :
		vkCreateDevice(vk.physical, &info, NULL, &vk.device), "vkCreateDevice"))
		return 0;
#define LOAD(name) name = (PFN_##name)vkGetDeviceProcAddr(vk.device, #name);
	DEVICE_FUNCTIONS(LOAD)
	if (vk.surface || vk.surface_create)
	{
		SWAPCHAIN_FUNCTIONS(LOAD)
	}
	if (vk.hdr_metadata)
		LOAD(vkSetHdrMetadataEXT)
#ifdef VK_NV_low_latency2
	if (vk.low_latency2)
	{
		LOAD(vkSetLatencySleepModeNV)
		LOAD(vkLatencySleepNV)
		LOAD(vkSetLatencyMarkerNV)
		if (!vkSetLatencySleepModeNV || !vkLatencySleepNV || !vkSetLatencyMarkerNV)
			vk.low_latency2 = 0;
	}
#endif
	vkGetImageMemoryRequirements2_fn = (PFN_vkGetImageMemoryRequirements2)vkGetDeviceProcAddr(vk.device,
		"vkGetImageMemoryRequirements2");
#ifdef VK_EXT_external_memory_host
	vkGetMemoryHostPointerPropertiesEXT = NULL;
	if (external_memory_host)
	{
		LOAD(vkGetMemoryHostPointerPropertiesEXT)
		if (vkGetMemoryHostPointerPropertiesEXT)
		{
			VkPhysicalDeviceExternalMemoryHostPropertiesEXT host_props;
			VkPhysicalDeviceProperties2 props2;

			memset(&host_props, 0, sizeof(host_props));
			memset(&props2, 0, sizeof(props2));
			host_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
			props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			props2.pNext = &host_props;
			vkGetPhysicalDeviceProperties2(vk.physical, &props2);
			if (host_props.minImportedHostPointerAlignment &&
				(host_props.minImportedHostPointerAlignment & (host_props.minImportedHostPointerAlignment - 1)) == 0)
			{
				vk.external_memory_host = 1;
				vk.host_pointer_alignment = host_props.minImportedHostPointerAlignment;
			}
		}
	}
#endif
#undef LOAD
	if (pipeline_stats.on)
	{
		pipeline_stats.properties = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(vk.device,
			"vkGetPipelineExecutablePropertiesKHR");
		pipeline_stats.statistics = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(vk.device,
			"vkGetPipelineExecutableStatisticsKHR");
		pipeline_stats.on = pipeline_stats.properties && pipeline_stats.statistics;
	}
	vk.push_textures = push_descriptors && vkCmdPushDescriptorSetKHR != NULL;
	vk.prefer_wave32 = 0;
	if (vk.properties.vendorID == 0x1002u && vk.properties.apiVersion >= VK_API_VERSION_1_3 &&
		available13.subgroupSizeControl)
	{
		const char *w32 = getenv("HALO_VK_WAVE32");

		if (!w32 || !*w32 || strcmp(w32, "0") != 0)
		{
			VkPhysicalDeviceSubgroupSizeControlProperties sg_props;
			VkPhysicalDeviceProperties2 props2;

			memset(&sg_props, 0, sizeof(sg_props));
			memset(&props2, 0, sizeof(props2));
			sg_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES;
			props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			props2.pNext = &sg_props;
			vkGetPhysicalDeviceProperties2(vk.physical, &props2);
			if (sg_props.minSubgroupSize <= 32u && sg_props.maxSubgroupSize >= 32u &&
				(sg_props.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0u)
			{
				vk.prefer_wave32 = 1;
				host_logf(HOST_LOG_INFO, "vulkan: AMD RDNA Wave32 subgroup size control enabled for divergent RT kernels");
			}
		}
	}
	vkGetDeviceQueue(vk.device, vk.queue_family, 0, &vk.queue);
	vk.async_queue = VK_NULL_HANDLE;
	if (queue_count == 2)
	{
		VkSemaphoreTypeCreateInfo async_sem_type;
		VkSemaphoreCreateInfo async_sem;
		VkCommandPoolCreateInfo async_pool;
		VkCommandBufferAllocateInfo async_alloc;
		uint32_t async_idx;
		int async_ok = 1;

		vkGetDeviceQueue(vk.device, vk.async_family, 0, &vk.async_queue);
		memset(&async_sem_type, 0, sizeof(async_sem_type));
		async_sem_type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		async_sem_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		async_sem_type.initialValue = 0;
		memset(&async_sem, 0, sizeof(async_sem));
		async_sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		async_sem.pNext = &async_sem_type;
		if (!check(vkCreateSemaphore(vk.device, &async_sem, NULL, &vk.async_timeline), "vkCreateSemaphore(async)"))
			async_ok = 0;
		memset(&async_pool, 0, sizeof(async_pool));
		async_pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		async_pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
		async_pool.queueFamilyIndex = vk.async_family;
		for (async_idx = 0; async_ok && async_idx < SLOTS; async_idx++)
		{
			if (!check(vkCreateCommandPool(vk.device, &async_pool, NULL, &vk.async_pools[async_idx]),
				"vkCreateCommandPool(async)"))
			{
				async_ok = 0;
				break;
			}
			memset(&async_alloc, 0, sizeof(async_alloc));
			async_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			async_alloc.commandPool = vk.async_pools[async_idx];
			async_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			async_alloc.commandBufferCount = 1;
			if (!check(vkAllocateCommandBuffers(vk.device, &async_alloc, &vk.async_cmds[async_idx]),
				"vkAllocateCommandBuffers(async)"))
			{
				async_ok = 0;
				break;
			}
			vk.async_serials[async_idx] = 0;
			vk.async_graphics_serials[async_idx] = 0;
		}
		if (async_ok)
		{
			vk.async_serial = 0;
			vk.async_completed = 0;
			vk.async_slot = 0;
			vk.async_wait_serial = 0;
			vk.async_wait_stage = 0;
			host_logf(HOST_LOG_INFO, "vulkan: async compute queue ready (family %u, %u slots)",
				vk.async_family, (unsigned)SLOTS);
		}
		else
		{
			host_logf(HOST_LOG_WARN, "vulkan: async compute setup failed; falling back to graphics queue");
			async_compute_destroy();
		}
	}
	if (vk.capabilities.ray_queries)
	{
		VkPhysicalDeviceAccelerationStructurePropertiesKHR structure_properties;
		VkPhysicalDeviceProperties2 properties;
		VkPhysicalDeviceOpacityMicromapPropertiesEXT micromap_properties;
#ifdef VK_KHR_ray_tracing_pipeline
		VkPhysicalDeviceRayTracingPipelinePropertiesKHR rt_pipeline_properties;
#endif
		struct xgpu_vulkan_rt_device device;
		void **prop_tail;

		memset(&structure_properties, 0, sizeof(structure_properties));
		structure_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
		memset(&micromap_properties, 0, sizeof(micromap_properties));
		micromap_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT;
		prop_tail = &structure_properties.pNext;
		if (vk.micromaps)
		{
			*prop_tail = &micromap_properties;
			prop_tail = &micromap_properties.pNext;
		}
#ifdef VK_KHR_ray_tracing_pipeline
		memset(&rt_pipeline_properties, 0, sizeof(rt_pipeline_properties));
		rt_pipeline_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
		if (vk.capabilities.ray_tracing_ser)
		{
			*prop_tail = &rt_pipeline_properties;
			prop_tail = &rt_pipeline_properties.pNext;
		}
#endif
		memset(&properties, 0, sizeof(properties));
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties.pNext = &structure_properties;
		vkGetPhysicalDeviceProperties2(vk.physical, &properties);
#ifdef VK_KHR_ray_tracing_pipeline
		if (vk.capabilities.ray_tracing_ser)
		{
			vk.ser_handle_size = rt_pipeline_properties.shaderGroupHandleSize;
			vk.ser_base_align = rt_pipeline_properties.shaderGroupBaseAlignment;
			vk.ser_handle_align = rt_pipeline_properties.shaderGroupHandleAlignment;
			if (!vk.ser_handle_size || !vk.ser_base_align || !vk.ser_handle_align)
				vk.capabilities.ray_tracing_ser = 0;
			else
				host_logf(HOST_LOG_INFO, "vulkan: NVIDIA Hardware SER enabled (handle %u, align %u/%u)",
					vk.ser_handle_size, vk.ser_handle_align, vk.ser_base_align);
		}
#endif
		memset(&device, 0, sizeof(device));
		device.device = vk.device;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.scratch_alignment = structure_properties.minAccelerationStructureScratchOffsetAlignment;
		device.micromaps = vk.micromaps;
		device.micromap_levels = micromap_properties.maxOpacity4StateSubdivisionLevel;
		device.timestamp_period = vk.capabilities.gpu_timestamps ? vk.properties.limits.timestampPeriod : 0.0f;
#ifdef VK_KHR_ray_tracing_pipeline
		device.stages = vk.capabilities.ray_tracing_ser
			? (VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
				VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR)
			: 0;
#endif
		vk.capabilities.ray_queries = xgpu_vulkan_rt_create(&device);
		/* (the render geometry's budget by the GPU's class: a discrete
		card's by its memory, an integrated one's, which shares the
		system's, smaller; the Steam Deck's class the least) */
		if (vk.capabilities.ray_queries)
		{
			VkDeviceSize local = 0;
			uint32_t heap;
			int discrete = vk.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;

			for (heap = 0; heap < vk.memory_properties.memoryHeapCount; heap++)
			{
				if (vk.memory_properties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
					local += vk.memory_properties.memoryHeaps[heap].size;
			}
			if (discrete)
				vk.capabilities.rt_budget = local >= ((VkDeviceSize)12 << 30) ? 512 : local >= ((VkDeviceSize)6 << 30) ?
					256 : 128;
			else
				vk.capabilities.rt_budget = local >= ((VkDeviceSize)8 << 30) ? 256 : local >= ((VkDeviceSize)2 << 30) ?
					128 : 64;
			/* Recommend Path Tracing by default only on discrete NVIDIA RTX
			(>= 8 GB VRAM, 7 GiB threshold for driver carveout) and select newer
			discrete AMD RDNA 3/4 cards (RX 7700/7800/7900, RX 9000, W7700+, >= 12 GB).
			Integrated GPUs (Steam Deck, Snapdragon/Adreno, laptop iGPUs) and older
			cards default to Enhanced while keeping Path Tracing selectable. */
			vk.capabilities.pt_recommended = 0;
			if (discrete)
			{
				char upper[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
				size_t i;

				for (i = 0; i + 1 < sizeof(upper) && vk.properties.deviceName[i]; i++)
				{
					unsigned char c = (unsigned char)vk.properties.deviceName[i];

					upper[i] = (char)(c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
				}
				upper[i] = 0;
				if (vk.properties.vendorID == 0x10DE && local >= ((VkDeviceSize)7 << 30) && strstr(upper, "RTX"))
					vk.capabilities.pt_recommended = 1;
				else if (vk.properties.vendorID == 0x1002 && local >= ((VkDeviceSize)10 << 30) &&
					(strstr(upper, "RX 90") || strstr(upper, "RX 79") || strstr(upper, "RX 78") ||
					 strstr(upper, "RX 77") || strstr(upper, "W79") || strstr(upper, "W78") ||
					 strstr(upper, "W77") || strstr(upper, "NAVI31") || strstr(upper, "NAVI32") ||
					 strstr(upper, "NAVI4") || strstr(upper, "GFX1100") || strstr(upper, "GFX1101") ||
					 strstr(upper, "GFX12")))
				{
					vk.capabilities.pt_recommended = 1;
				}
			}
			host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's budget %d MB (%s, %.1f GB device-local, pt_recommended=%d)",
				vk.capabilities.rt_budget, discrete ? "discrete" : "integrated", (double)local / 1073741824.0,
				vk.capabilities.pt_recommended);
		}
	}

	vk.capabilities.largest_target = vk.properties.limits.maxImageDimension2D;
	{
		VkSampleCountFlags counts = vk.properties.limits.framebufferColorSampleCounts &
			vk.properties.limits.framebufferDepthSampleCounts;

		vk.capabilities.samples = 1;
		while (vk.capabilities.samples < 16 && (counts & (vk.capabilities.samples * 2)))
			vk.capabilities.samples *= 2;
	}
	vk.capabilities.anisotropy = available.features.samplerAnisotropy ?
		(uint32_t)vk.properties.limits.maxSamplerAnisotropy : 1;
	vk.capabilities.block_compression = available.features.textureCompressionBC;
	vk.capabilities.astc = available.features.textureCompressionASTC_LDR && format_has(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 0,
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
		VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
	vk.capabilities.fragment_stores = available.features.fragmentStoresAndAtomics;
	/* (display.temporal_aa "fsr": its images' formats written as storage
	images, the depth's sampled, the colour's blitted; xgpu_vulkan_fsr.c) */
	vk.fsr_features = available.features.shaderStorageImageExtendedFormats &&
		available.features.shaderStorageImageReadWithoutFormat &&
		available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_R8_UNORM, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
		format_has(VK_FORMAT_R16_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
		format_has(VK_FORMAT_R16G16_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
		format_has(VK_FORMAT_R16G16B16A16_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
			VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT) &&
		format_has(VK_FORMAT_R8G8B8A8_UNORM, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
		format_has(VK_FORMAT_R32_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
		format_has(VK_FORMAT_R32G32B32A32_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
		format_has(VK_FORMAT_R32_UINT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
			VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) &&
		format_has(VK_FORMAT_B8G8R8A8_UNORM, 0, VK_FORMAT_FEATURE_BLIT_DST_BIT);
	vk.capabilities.deep_sdr = format_has(VK_FORMAT_R16G16B16A16_UNORM, 0, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
		VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
		VK_FORMAT_FEATURE_BLIT_DST_BIT);
	vk.capabilities.rgb10a2_material = available.features.shaderStorageImageExtendedFormats &&
		available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 0,
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	vk.capabilities.rgba8_material = available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_R8G8B8A8_UNORM, 0,
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	vk.capabilities.r11g11b10f_material = available.features.shaderStorageImageExtendedFormats &&
		available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 0,
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	/* (Broadcom's v3dv marks each occlusion query available with a compute
	job, and the kernel cleans the GPU's caches after each: a view of lens
	flares had seventeen of each a frame. Mesa 26.2 crashes ending a pass of
	secondary command buffers with such a query in it, HALO_VULKAN_DISCARDS's
	passes. HALO_VULKAN_VISIBILITY=queries or shader: whatever the GPU) */
	{
		const char *visibility = getenv("HALO_VULKAN_VISIBILITY");

		vk.capabilities.shader_visibility = vk.capabilities.fragment_stores &&
			(visibility && *visibility ? !strcmp(visibility, "shader") : vk.properties.vendorID == 0x14e4);
	}
	/* (the front end makes no alpha test that no texel fails, the same
	pixels by a shader that cannot discard: a GPU whose early depth test is
	not made for a shader that may, Broadcom's V3D, shaded a campaign view a
	third longer with the tests. An alpha-tested model's depth drawn first
	is for who asks: a few of its pixels can differ, d3d8_device.c's "a
	cut-out's depth first". HALO_VULKAN_ALPHA_TEST_DROP=0: the game's tests;
	HALO_VULKAN_CUTOUT_PREPASS=1) */
	{
		const char *drop = getenv("HALO_VULKAN_ALPHA_TEST_DROP"), *prepass = getenv("HALO_VULKAN_CUTOUT_PREPASS");

		vk.capabilities.alpha_test_drop = !(drop && *drop) || atoi(drop) != 0;
		vk.capabilities.cutout_prepass = prepass && *prepass && atoi(prepass) != 0;
	}
	/* (what draws the same pixels with less work on any GPU, on unless
	switched off: a dynamic light's and a shadow's draws over the level
	scissored to where they can change pixels, d3d8_device.c's "the draws'
	bounds"; a barrier that names the vertex stages only after a write they
	can read, AFTER_IMAGE_STAGES; "the transfers a pass waits for".
	HALO_VULKAN_DRAW_BOUNDS, HALO_VULKAN_NARROW_BARRIERS,
	HALO_VULKAN_PASS_TRANSFERS =0.
	And what answers Broadcom's V3D and its drivers, on there alone: a pass
	kept to the part of its target it covers, pass_clear_end (a tile-based
	GPU's cost; rectangles cleared in place of the pass's one clear
	elsewhere); "memory of its own" (the kernel's driver's jobs waiting by
	the block of memory); the render thread told of a frame's completion,
	xgpu_vulkan_completion_notify. HALO_VULKAN_CLEAR_ALONE,
	HALO_VULKAN_OWN_MEMORY =0 or =1: whatever the GPU.
	The render thread told of the frames' completion on every GPU (unless
	HALO_VULKAN_FENCE_WAIT=1): where it waited for the oldest frame's fence
	whenever it had played what was committed, the frames the game committed
	meanwhile waited with it, and the game, its frames in flight unretired,
	waited for the render thread to play them after the GPU was done (an
	RTX 4090 at 4K uncapped, the a30 stress fight: 2.3% of its frames over
	4.17 ms, the game waiting about 2 ms with the render thread playing the
	two frames it had been held from) */
	{
		const char *alone = getenv("HALO_VULKAN_CLEAR_ALONE"), *bounds = getenv("HALO_VULKAN_DRAW_BOUNDS");
		const char *narrow = getenv("HALO_VULKAN_NARROW_BARRIERS"), *pass_transfers = getenv("HALO_VULKAN_PASS_TRANSFERS");
		const char *own_memory = getenv("HALO_VULKAN_OWN_MEMORY"), *fence_wait = getenv("HALO_VULKAN_FENCE_WAIT");
		const char *direct_write = getenv("HALO_VK_DIRECT_BUFFER_WRITE");
		int v3d = vk.properties.vendorID == 0x14e4;

		vk.capabilities.clear_alone = alone && *alone ? atoi(alone) != 0 : v3d;
		vk.capabilities.draw_bounds = !(bounds && *bounds) || atoi(bounds) != 0;
		vk.narrow_barriers = !(narrow && *narrow) || atoi(narrow) != 0;
		vk.no_resolve_light = getenv("HALO_VULKAN_RESOLVE_LIGHT") && !atoi(getenv("HALO_VULKAN_RESOLVE_LIGHT"));
		vk.pass_transfers = !(pass_transfers && *pass_transfers) || atoi(pass_transfers) != 0;
		vk.own_memory = own_memory && *own_memory ? atoi(own_memory) != 0 : v3d;
		vk.capabilities.completion_told = !(fence_wait && *fence_wait) || atoi(fence_wait) == 0;
		vk.no_direct_buffer_write = direct_write && *direct_write && !atoi(direct_write);
	}
	/* (bar memory: the ring and the mirror's segments, which the CPU writes
and the GPU reads every frame (and the ray-traced scene's such buffers,
xgpu_vulkan_bar_type), in the device's own memory where the CPU can
write all of it, a heap larger than the old 256 MB window, and where the
host's memory isn't the device's already (not an integrated GPU).
debug.vulkan_bar_uploads, on by default; off, neither) */
	vk.bar_type = -1;
	vk.ring_size = RING_SIZE_DEFAULT;
	vk.uma = vk.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
	if (options->bar_uploads)
	{
		int host = memory_type(~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
		uint32_t index;

		/* (not on an integrated GPU, whose "device" memory is the host's own:
		omarchy's Radeon 8060S measured no faster with it, a little slower
		(1% low 122 against 131 fps), and the Steam Deck's is a small carve-out
		the textures need; RADV lists the host's GTT type first, so the test
		below on the first host type does not catch it) */
		int integrated = vk.uma;

		vk.bar_uploads = integrated ? 0 : BAR_RING | BAR_MIRROR;
		for (index = 0; vk.bar_uploads && host >= 0 && index < vk.memory_properties.memoryTypeCount; index++)
		{
			const VkMemoryType *type = &vk.memory_properties.memoryTypes[index];
			VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
				VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

			if (vk.memory_properties.memoryTypes[host].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
				break;
			if ((type->propertyFlags & wanted) == wanted &&
				vk.memory_properties.memoryHeaps[type->heapIndex].size > BAR_HEAP_LEAST)
			{
				vk.bar_type = (int)index;
				break;
			}
		}
		vk.memory_budget = vk.bar_type >= 0 && vkGetPhysicalDeviceMemoryProperties2 &&
			device_has_extension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
		if (vk.bar_type >= 0)
		{
			VkDeviceSize bar_heap_size = vk.memory_properties.memoryHeaps[
				vk.memory_properties.memoryTypes[vk.bar_type].heapIndex].size;

			if ((vk.bar_uploads & BAR_RING) && bar_heap_size >= RING_REBAR_HEAP_LEAST)
				vk.ring_size = RING_SIZE_REBAR;
			host_logf(HOST_LOG_INFO, "vulkan: bar memory (type %d, heap of %llu MB, ring %u MB) for the%s%s%s",
				vk.bar_type, (unsigned long long)(bar_heap_size >> 20), vk.ring_size >> 20,
				vk.bar_uploads & BAR_RING ? " ring" : "", vk.bar_uploads == (BAR_RING | BAR_MIRROR) ? " and the" : "",
				vk.bar_uploads & BAR_MIRROR ? " mirror" : "");
		}
		else
			host_logf(HOST_LOG_INFO, "vulkan: no bar memory used (%s)", integrated ? "an integrated GPU" :
				host >= 0 && (vk.memory_properties.memoryTypes[host].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ?
				"the host's memory is the device's" : "none larger than 384 MB");
	}
	vk.capabilities.scaled_shorts = format_has(VK_FORMAT_R16G16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
		format_has(VK_FORMAT_R16G16B16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
		format_has(VK_FORMAT_R16G16B16A16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
		format_has(VK_FORMAT_R16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
	{
		VkPhysicalDeviceVulkan11Properties properties11;
		VkPhysicalDeviceVulkan12Properties properties12;
		VkPhysicalDeviceProperties2 properties;

		memset(&properties11, 0, sizeof(properties11));
		memset(&properties12, 0, sizeof(properties12));
		memset(&properties, 0, sizeof(properties));
		properties11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
		properties12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties.pNext = &properties11;
		properties11.pNext = &properties12;
		vkGetPhysicalDeviceProperties2(vk.physical, &properties);
		vk.capabilities.multiview_views = available11.multiview ? properties11.maxMultiviewViewCount : 0;
		vk.capabilities.subgroups = (properties11.subgroupSupportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
			(properties11.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) &&
			!getenv("HALO_VULKAN_NO_SUBGROUPS");
		vk.nvidia = properties12.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
		/* (Mesa's ray-query lowering: RADV 26.3.1 radv_nir_lower_ray_queries.c
		reads a freed initialize in lower_rq_proceed; Turnip 26.3.1's IR3 CSE
		pass dereferences a NULL dsts on the plain initialize-before-while walk
		in lt2_pt.comp, lt2_glass.comp, lt2_reflect_water.comp and
		lt2_reference.comp. Both compile cleanly with the proceed-first walk;
		other drivers keep the plain walk (NVIDIA faults on proceed-first).) */
		vk.capabilities.ray_query_proceed_first =
			properties12.driverID == VK_DRIVER_ID_MESA_RADV ||
			properties12.driverID == VK_DRIVER_ID_MESA_TURNIP;
		xgpu_vulkan_spirv_ray_query_proceed_first(vk.capabilities.ray_query_proceed_first);
		/* (the problem report's GPU line: which of the GPUs listed was
		chosen first, where the driver's long text cannot cut it off) */
		if (vk.adapter_missing[0])
			/* (#1283, #1293: the GPU Windows has that Vulkan does not list,
			and why, in place of the driver's text and Vulkan's version,
			which the line's room would cut them off by; the why before
			the name, which the room may cut instead) */
			snprintf(vk.capabilities.device, sizeof(vk.capabilities.device), "%s (GPU %u of %u); %s: %s",
				vk.properties.deviceName, vk.gpu_index, vk.gpu_count, vk.adapter_missing_why, vk.adapter_missing);
		else
			snprintf(vk.capabilities.device, sizeof(vk.capabilities.device), "%s (GPU %u of %u, Vulkan %u.%u.%u, %s%s%s)",
				vk.properties.deviceName, vk.gpu_index, vk.gpu_count, VK_API_VERSION_MAJOR(vk.properties.apiVersion),
				VK_API_VERSION_MINOR(vk.properties.apiVersion), VK_API_VERSION_PATCH(vk.properties.apiVersion),
				properties12.driverName[0] ? properties12.driverName : "driver", properties12.driverInfo[0] ? " " : "",
				properties12.driverInfo);
	}
	host_logf(HOST_LOG_INFO, "vulkan: %s (Vulkan %u.%u.%u, driver %08x)%s%s%s%s%s%s%s", vk.properties.deviceName,
		VK_API_VERSION_MAJOR(vk.properties.apiVersion), VK_API_VERSION_MINOR(vk.properties.apiVersion),
		VK_API_VERSION_PATCH(vk.properties.apiVersion), vk.properties.driverVersion,
		vk.capabilities.custom_border_colors ? ", custom border colours" : "",
		vk.capabilities.block_compression ? ", BC" : "", vk.capabilities.astc ? ", ASTC" : "",
		vk.capabilities.color_read ? (vk.capabilities.raster_order ? ", local reads (ordered)" :
		vk.capabilities.pixel_interlock ? ", local reads (interlocked)" : ", local reads") : "",
		vk.colorspaces ? ", swapchain colour spaces" : "", vk.capabilities.ray_queries ? ", ray queries" : "",
		vk.validation ? ", validated" : "");
	return 1;
}

/* Deterministic 32-bit FNV-1a helpers for pipeline cache layout schema hashing */
static uint32_t schema_hash_u32(uint32_t h, uint32_t v)
{
	unsigned i;

	for (i = 0; i < 4; i++)
	{
		h ^= (v >> (i * 8u)) & 0xFFu;
		h *= 16777619u;
	}
	return h;
}

static uint32_t schema_hash_layout_info(uint32_t h, uint32_t tag, const VkDescriptorSetLayoutCreateInfo *info)
{
	uint32_t i;

	h = schema_hash_u32(h, tag);
	h = schema_hash_u32(h, (uint32_t)info->flags);
	h = schema_hash_u32(h, info->bindingCount);
	for (i = 0; i < info->bindingCount; i++)
	{
		const VkDescriptorSetLayoutBinding *b = &info->pBindings[i];

		h = schema_hash_u32(h, b->binding);
		h = schema_hash_u32(h, (uint32_t)b->descriptorType);
		h = schema_hash_u32(h, b->descriptorCount);
		h = schema_hash_u32(h, (uint32_t)b->stageFlags);
	}
	return h;
}

static void layouts_destroy(void)
{
	if (!vk.device)
		return;
	if (vkDestroyPipelineLayout)
	{
		if (vk.host_pass_layout)
		{
			vkDestroyPipelineLayout(vk.device, vk.host_pass_layout, NULL);
			vk.host_pass_layout = VK_NULL_HANDLE;
		}
		if (vk.pipeline_layout)
		{
			vkDestroyPipelineLayout(vk.device, vk.pipeline_layout, NULL);
			vk.pipeline_layout = VK_NULL_HANDLE;
		}
	}
	if (vkDestroyDescriptorSetLayout)
	{
		if (vk.host_pass_ext_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.host_pass_ext_layout, NULL);
			vk.host_pass_ext_layout = VK_NULL_HANDLE;
		}
		if (vk.occlusion_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.occlusion_layout, NULL);
			vk.occlusion_layout = VK_NULL_HANDLE;
		}
		if (vk.empty_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.empty_layout, NULL);
			vk.empty_layout = VK_NULL_HANDLE;
		}
		if (vk.input_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.input_layout, NULL);
			vk.input_layout = VK_NULL_HANDLE;
		}
		if (vk.texture_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.texture_layout, NULL);
			vk.texture_layout = VK_NULL_HANDLE;
		}
		if (vk.draw_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.draw_layout, NULL);
			vk.draw_layout = VK_NULL_HANDLE;
		}
	}
}

static int layouts_make(void)
{
	VkDescriptorSetLayoutBinding draw[6], textures[OCCLUSION_BINDINGS], host_ext[2];
	VkDescriptorSetLayoutCreateInfo info;
	VkPipelineLayoutCreateInfo layout, host_layout;
	VkDescriptorSetLayout sets[5], host_sets[4];
	uint32_t schema = 2166136261u;
	int index;

	memset(draw, 0, sizeof(draw));
	draw[0].binding = 0;
	draw[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	draw[0].descriptorCount = 1;
	/* (the vertex constants; display.shadows "ray_traced"'s pixel shader
	reads its casters there too: a binding its stage cannot see is
	undefined, and hung the GPU on NVIDIA's drivers, Xid 109) */
	draw[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[1].binding = 1;
	draw[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	draw[1].descriptorCount = 1;
	draw[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[2].binding = 2;
	draw[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	draw[2].descriptorCount = 1;
	draw[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[3].binding = 3;
	draw[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	draw[3].descriptorCount = 1;
	draw[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[4].binding = 4;
	draw[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	draw[4].descriptorCount = 1;
	draw[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	/* (the enhanced flashlight's shadow map: xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT) */
	draw[5].binding = XGPU_VULKAN_BINDING_FLASHLIGHT_SHADOW;
	draw[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	draw[5].descriptorCount = 1;
	draw[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	info.bindingCount = 6;
	info.pBindings = draw;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.draw_layout), "vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 1u, &info);
	memset(textures, 0, sizeof(textures));
	for (index = 0; index < XGPU_VULKAN_TEXTURES; index++)
	{
		textures[index].binding = (uint32_t)index;
		textures[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		textures[index].descriptorCount = 1;
		textures[index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	info.bindingCount = XGPU_VULKAN_TEXTURES;
	info.pBindings = textures;
	info.flags = vk.push_textures ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.texture_layout), "vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 2u, &info);
	sets[0] = vk.draw_layout;
	sets[1] = vk.texture_layout;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 2;
	layout.pSetLayouts = sets;
	/* (display.hdr: the colour attachment read where it is drawn, where
	the device can: XGPU_SPIRV_SET_INPUT) */
	if (vk.capabilities.color_read)
	{
		info.flags = 0;
		textures[0].binding = 0;
		textures[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
		textures[0].descriptorCount = 1;
		textures[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		textures[1] = textures[0];
		textures[1].binding = XGPU_VULKAN_BINDING_STORE;
		textures[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		info.bindingCount = vk.capabilities.pixel_interlock ? 2 : 1;
		info.pBindings = textures;
		if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.input_layout), "vkCreateDescriptorSetLayout"))
			return 0;
		schema = schema_hash_layout_info(schema, 3u, &info);
		sets[2] = vk.input_layout;
	}
	else
	{
		info.flags = 0;
		info.bindingCount = 0;
		info.pBindings = NULL;
		if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.empty_layout), "vkCreateDescriptorSetLayout"))
			return 0;
		schema = schema_hash_layout_info(schema, 3u, &info);
		sets[2] = vk.empty_layout;
	}
	/* (display.ambient_occlusion "world"'s: XGPU_VULKAN_SET_OCCLUSION, the
	field and block, xgpu_vulkan_world_ao.c) */
	textures[0].binding = XGPU_VULKAN_BINDING_WORLD_SDF;
	textures[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[0].descriptorCount = 1;
	textures[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[1].binding = XGPU_VULKAN_BINDING_WORLD_AO;
	textures[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	textures[1].descriptorCount = 1;
	textures[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[2].binding = XGPU_VULKAN_BINDING_WORLD_SDF_TABLE;
	textures[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[2].descriptorCount = 1;
	textures[2].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[3].binding = XGPU_VULKAN_BINDING_WORLD_AO_SCENERY;
	textures[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[3].descriptorCount = 1;
	textures[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[4].binding = XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS;
	textures[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[4].descriptorCount = 1;
	textures[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[5].binding = XGPU_VULKAN_BINDING_WORLD_AO_PIXELS;
	textures[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[5].descriptorCount = 1;
	textures[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	/* (and display.shadows "ray_traced"'s dynamic lights' shadows' mask) */
	textures[6] = textures[5];
	textures[6].binding = XGPU_VULKAN_BINDING_LIGHT_SHADOWS;
	/* (and display.rt_bounce's bounced light) */
	textures[7] = textures[5];
	textures[7].binding = XGPU_VULKAN_BINDING_RT_BOUNCE;
	/* (and the light-transport pass's light table, for the one light
	model's forward receivers) */
	textures[8] = textures[5];
	textures[8].binding = XGPU_VULKAN_BINDING_LT_TABLE;
	/* (and the ray-traced lighting's light grid, for its transparents) */
	textures[9] = textures[5];
	textures[9].binding = XGPU_VULKAN_BINDING_LT_GRID;
	/* (and forward glass's own reflections) */
	textures[10] = textures[5];
	textures[10].binding = XGPU_VULKAN_BINDING_LT_GLASS;
	/* (and the sky map, the visible sky's light) */
	textures[11] = textures[5];
	textures[11].binding = XGPU_VULKAN_BINDING_LT_SKY;
	/* (and lt2's light's readers' images, lt/lt2_light_read.glsl) */
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		textures[12 + index] = textures[5];
		textures[12 + index].binding = XGPU_VULKAN_BINDING_LT2_READ + (uint32_t)index;
	}
	textures[12 + XGPU_VULKAN_LT2_READS].binding = XGPU_VULKAN_BINDING_PT_CUBES;
	textures[12 + XGPU_VULKAN_LT2_READS].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	textures[12 + XGPU_VULKAN_LT2_READS].descriptorCount = 1;
	textures[12 + XGPU_VULKAN_LT2_READS].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[12 + XGPU_VULKAN_LT2_READS].pImmutableSamplers = NULL;
	info.flags = 0;
	info.bindingCount = OCCLUSION_IMAGES;
	/* (and display.ambient_occlusion "ray_traced"'s scene, where the device
	has ray queries) */
	if (vk.capabilities.ray_queries)
	{
		textures[OCCLUSION_IMAGES].binding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE;
		textures[OCCLUSION_IMAGES].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		textures[OCCLUSION_IMAGES].descriptorCount = 1;
		textures[OCCLUSION_IMAGES].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		textures[OCCLUSION_IMAGES].pImmutableSamplers = NULL;
		/* (and its twin, every object triangle a candidate) */
		textures[OCCLUSION_IMAGES + 1] = textures[OCCLUSION_IMAGES];
		textures[OCCLUSION_IMAGES + 1].binding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE_CANDIDATES;
		info.bindingCount = OCCLUSION_BINDINGS;
	}
	info.pBindings = textures;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.occlusion_layout), "vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 4u, &info);
	sets[XGPU_VULKAN_SET_OCCLUSION] = vk.occlusion_layout;
	layout.setLayoutCount = 4;
	/* (and what a ray's hit reads, where the device has ray queries:
	XGPU_VULKAN_SET_RT_HITS, xgpu_vulkan_rt.c) */
	if (vk.capabilities.ray_queries && xgpu_vulkan_rt_hit_layout())
	{
		sets[XGPU_VULKAN_SET_RT_HITS] = xgpu_vulkan_rt_hit_layout();
		layout.setLayoutCount = 5;
	}
	if (!check(vkCreatePipelineLayout(vk.device, &layout, NULL, &vk.pipeline_layout), "vkCreatePipelineLayout"))
		return 0;
	/* Dedicated lightweight pipeline layout for host-owned G-buffer passes
	(terrain_clutter, future surface_sim / GPU-indirect passes), decoupled from
	Xbox D3D8 textures_layout and input_layout:
	  set 0: draw_layout (compatible with game set 0)
	  set 1: occlusion_layout (WorldBlock etc.)
	  set 2: host_pass_ext_layout (extensible host-pass resources)
	  set 3: rt_hit_layout (optional, when ray_queries && rt_hit_layout) */
	memset(host_ext, 0, sizeof(host_ext));
	host_ext[0].binding = 0;
	host_ext[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	host_ext[0].descriptorCount = 1;
	host_ext[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	host_ext[1].binding = 1;
	host_ext[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	host_ext[1].descriptorCount = 1;
	host_ext[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	info.bindingCount = 2;
	info.pBindings = host_ext;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.host_pass_ext_layout),
		"vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 5u, &info);
	host_sets[XGPU_VULKAN_HOST_SET_DRAW] = vk.draw_layout;
	host_sets[XGPU_VULKAN_HOST_SET_OCCLUSION] = vk.occlusion_layout;
	host_sets[XGPU_VULKAN_HOST_SET_EXT] = vk.host_pass_ext_layout;
	memset(&host_layout, 0, sizeof(host_layout));
	host_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	host_layout.setLayoutCount = 3;
	host_layout.pSetLayouts = host_sets;
	if (vk.capabilities.ray_queries && xgpu_vulkan_rt_hit_layout())
	{
		host_sets[XGPU_VULKAN_HOST_SET_RT_HITS] = xgpu_vulkan_rt_hit_layout();
		host_layout.setLayoutCount = 4;
	}
	if (!check(vkCreatePipelineLayout(vk.device, &host_layout, NULL, &vk.host_pass_layout), "vkCreatePipelineLayout"))
		return 0;
	schema = schema_hash_u32(schema, 6u);
	schema = schema_hash_u32(schema, layout.setLayoutCount);
	schema = schema_hash_u32(schema, 7u);
	schema = schema_hash_u32(schema, host_layout.setLayoutCount);
	vk.layout_schema_hash = schema;
	return 1;
}

/* the enhanced flashlight's shadow map (xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT,
xgpu_vulkan_light_shadows.c draws it), which the draw set names: made once,
every texel as far as a half float goes (nothing shadowed until drawn); 1 by
1 without ray queries, where it is never drawn nor read */
static int flashlight_shadow_make(void)
{
	struct xgpu_vulkan_image_description description;
	uint32_t size = vk.capabilities.ray_queries ? XGPU_VULKAN_FLASHLIGHT_SHADOW_SIZE : 1, index;
	/* (not "far": Windows' headers define it away) */
	uint16_t *texels;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA16F;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | (vk.capabilities.ray_queries ? XGPU_VULKAN_USAGE_TARGET : 0);
	description.width = description.height = size;
	description.depth_or_layers = description.levels = 1;
	vk.flashlight_shadow = xgpu_vulkan_image_create(&description);
	texels = malloc((size_t)size * size * 8);
	if (!vk.flashlight_shadow || !texels)
	{
		free(texels);
		return 0;
	}
	for (index = 0; index < size * size * 4; index++)
		texels[index] = 0x7bffu;
	xgpu_vulkan_image_upload(vk.flashlight_shadow, 0, 0, 0, 0, 0, size, size, 1, texels, size * 8, size * size * 8);
	free(texels);
	return 1;
}

/* the draw set: the ring's ranges (dynamic offsets) of the constants and
uniforms, the lights' block and cells, the visibility counters */
static int draw_set_make(void)
{
	VkDescriptorPoolSize sizes[4];
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo buffers[4];
	VkDescriptorImageInfo cells, flashlight;
	VkWriteDescriptorSet writes[6];
	struct xgpu_vulkan_image_description description;
	int index;

	sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	sizes[0].descriptorCount = 2;
	sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	sizes[1].descriptorCount = 1;
	sizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[2].descriptorCount = 2;
	sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	sizes[3].descriptorCount = 1;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 1;
	pool.poolSizeCount = 4;
	pool.pPoolSizes = sizes;
	if (!check(vkCreateDescriptorPool(vk.device, &pool, NULL, &vk.draw_pool), "vkCreateDescriptorPool"))
		return 0;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = vk.draw_pool;
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &vk.draw_layout;
	if (!check(vkAllocateDescriptorSets(vk.device, &allocate, &vk.draw_set), "vkAllocateDescriptorSets"))
		return 0;
	vk.lights_block = xgpu_vulkan_buffer_create(6192);
	vk.samples = xgpu_vulkan_buffer_create(4 * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) * QUERY_FRAMES);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_3D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = 32;
	description.height = 32;
	/* (the cells, the clusters' masks and the world: xgpu.h) */
	description.depth_or_layers = XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES + XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_SLICES;
	description.levels = 1;
	vk.lights_cells = xgpu_vulkan_image_create(&description);
	vk.lights_cells_uploaded = 0;
	if (!vk.lights_block || !vk.samples || !vk.lights_cells || !flashlight_shadow_make())
		return 0;
	/* (no world yet: its header's node count 0) */
	{
		static const uint32_t none[4];

		xgpu_vulkan_image_upload(vk.lights_cells, 0, 0, 0, 0, XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES, 1, 1, 1, none, 16,
			16);
	}
	/* (named by the set below, made once: xgpu_vulkan_buffer_write) */
	vk.lights_block->named_by_set = vk.samples->named_by_set = 1;
	memset(buffers, 0, sizeof(buffers));
	buffers[0].buffer = vk.ring;
	/* (the 192 registers, and with display.temporal_aa's motion the previous
	frame's after them, which only its draws' shaders read: 384) */
	buffers[0].range = 384 * 16;
	buffers[1].buffer = vk.ring;
	/* (the uniforms' size: xgpu_spirv.h's struct xgpu_spirv_uniforms, at
	most) */
	buffers[1].range = 2048;
	buffers[2].buffer = vk.lights_block->buffer;
	buffers[2].range = 6192;
	buffers[3].buffer = vk.samples->buffer;
	buffers[3].range = 4 * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) * QUERY_FRAMES;
	cells.sampler = vk.stand_in_sampler;
	cells.imageView = vk.lights_cells->sampled;
	cells.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	flashlight.sampler = vk.stand_in_sampler;
	flashlight.imageView = vk.flashlight_shadow->sampled;
	flashlight.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 6; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = vk.draw_set;
		writes[index].dstBinding = (uint32_t)index;
		writes[index].descriptorCount = 1;
	}
	writes[0].descriptorType = writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	writes[0].pBufferInfo = &buffers[0];
	writes[1].pBufferInfo = &buffers[1];
	writes[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	writes[2].pBufferInfo = &buffers[2];
	writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[3].pImageInfo = &cells;
	writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[4].pBufferInfo = &buffers[3];
	writes[5].dstBinding = XGPU_VULKAN_BINDING_FLASHLIGHT_SHADOW;
	writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[5].pImageInfo = &flashlight;
	vkUpdateDescriptorSets(vk.device, 6, writes, 0, NULL);
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_flashlight_shadow_image(void)
{
	return vk.flashlight_shadow;
}

void xgpu_vulkan_dynamic_lights_upload(const void *block, uint32_t size, const void *cells, uint32_t first,
	uint32_t end)
{
	const uint32_t row = 32 * 16, slice = 32 * row;
	uint32_t z, z_end, y, y_end;

	if (!vk.lights_block || !vk.lights_cells)
		return;
	/* (early, before the submission's draws, unless a draw recorded in it
	read the lights: xgpu_vulkan_draw) */
	xgpu_vulkan_buffer_write(vk.lights_block, 0, block, size < vk.lights_block->size ? size : vk.lights_block->size, 0);
	if (!vk.lights_cells_uploaded)
	{
		first = 0;
		end = XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES * slice;
		vk.lights_cells_uploaded = 1;
	}
	if (first >= end || end > XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES * slice)
		return;
	/* (the rows changed, in a slice; the slices, in more than one) */
	z = first / slice;
	z_end = (end - 1) / slice + 1;
	y = z_end - z == 1 ? first % slice / row : 0;
	y_end = z_end - z == 1 ? ((end - 1) % slice) / row + 1 : 32;
	xgpu_vulkan_image_upload(vk.lights_cells, 0, 0, 0, y, z, 32, y_end - y, z_end - z,
		(const unsigned char *)cells + z * slice + y * row, row, slice);
}

void xgpu_vulkan_dynamic_lights_world(const void *texels, uint32_t count)
{
	uint32_t slices = (count + 1023) / 1024;
	unsigned char *whole;

	if (!vk.lights_cells || !count || count > XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS)
		return;
	/* (whole slices: the last's rest zeros) */
	whole = calloc(slices, 1024 * 16);
	if (!whole)
		return;
	memcpy(whole, texels, (size_t)count * 16);
	xgpu_vulkan_image_upload(vk.lights_cells, 0, 0, 0, 0, XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES, 32, 32, slices, whole,
		0, 0);
	free(whole);
}

/* the stand-ins sampled by a stage with no image: 1 by 1, (0, 0, 0, 1), as
OpenGL's incomplete textures read */
static int stand_ins_make(void)
{
	static const unsigned char texel[4] = { 0, 0, 0, 255 };
	struct xgpu_vulkan_sampler_description sampler;
	int kind, layer;

	memset(&sampler, 0, sizeof(sampler));
	sampler.anisotropy = 1;
	{
		VkSamplerCreateInfo info;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		info.magFilter = info.minFilter = VK_FILTER_NEAREST;
		info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.maxLod = 0.25f;
		if (!check(vkCreateSampler(vk.device, &info, NULL, &vk.stand_in_sampler), "vkCreateSampler"))
			return 0;
	}
	for (kind = 0; kind < 4; kind++)
	{
		struct xgpu_vulkan_image_description description;

		memset(&description, 0, sizeof(description));
		description.type = (uint8_t)kind;
		description.format = XGPU_VULKAN_FORMAT_BGRA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = 1;
		description.depth_or_layers = 1;
		description.levels = 1;
		vk.stand_ins[kind] = xgpu_vulkan_image_create(&description);
		if (!vk.stand_ins[kind])
			return 0;
		for (layer = 0; layer < (kind == XGPU_VULKAN_IMAGE_CUBE ? 6 : 1); layer++)
			xgpu_vulkan_image_upload(vk.stand_ins[kind], 0, (uint32_t)layer, 0, 0, 0, 1, 1, 1, texel, 4, 4);
	}
	/* (display.ambient_occlusion "world"'s far-outside field) */
	if (!xgpu_vulkan_world_ao_create())
		return 0;
	/* (display.shadows "ray_traced"'s mask of every light seen) */
	if (!light_shadows_stand_in_make())
		return 0;
	/* (display.rt_bounce's none) */
	if (!rt_bounce_stand_in_make())
		return 0;
	/* (the light-transport pass's table's none) */
	if (!lt_table_stand_in_make())
		return 0;
	/* (PT model cubemap blur/tint stand-in: 4 KB zeros) */
	if (!pt_cubes_stand_in_make())
		return 0;
	(void)sampler;
	return 1;
}

/* Deterministic 32-bit FNV-1a schema hash covering explicit schema version,
ray-tracing layout capabilities, and the exact descriptor/pipeline layout
metadata recorded during layouts_make(). Any layout change produces a distinct
cache filename so stale driver blobs never collide with new layouts. */
static uint32_t pipeline_cache_schema_hash(void)
{
	uint32_t h = 2166136261u;

	h = schema_hash_u32(h, (uint32_t)XGPU_VULKAN_PIPELINE_CACHE_SCHEMA_VERSION);
	h = schema_hash_u32(h, vk.capabilities.ray_queries ? 1u : 0u);
	h = schema_hash_u32(h, vk.capabilities.ray_tracing_ser ? 1u : 0u);
	h = schema_hash_u32(h, vk.capabilities.ray_tracing_position_fetch ? 1u : 0u);
	h = schema_hash_u32(h, xgpu_vulkan_rt_hit_layout() != VK_NULL_HANDLE ? 1u : 0u);
	h = schema_hash_u32(h, vk.layout_schema_hash);
	return h;
}

static int pipeline_cache_name_matches(const char *name)
{
	size_t len = strlen(name);
	const size_t prefix = sizeof("vulkan_pipelines") - 1;
	const size_t suffix = sizeof(".bin") - 1;

	return len >= prefix + suffix &&
		!strncmp(name, "vulkan_pipelines", prefix) &&
		!strcmp(name + len - suffix, ".bin");
}

/* Remove superseded default vulkan_pipelines*.bin cache blobs in the same
directory as active_path (old unversioned caches and previous schema hashes).
Only invoked when pipeline_cache_keyed_path() rewrote the default filename. */
static void pipeline_cache_prune_old(const char *active_path)
{
	const char *slash, *bslash, *sep, *active_name;
	char dir[1024], candidate[1400];
	unsigned pruned = 0;
	uint64_t pruned_bytes = 0;

	if (!active_path || !*active_path)
		return;
	slash = strrchr(active_path, '/');
	bslash = strrchr(active_path, '\\');
	sep = (!slash || (bslash && bslash > slash)) ? bslash : slash;
	if (sep)
	{
		size_t dir_len = (size_t)(sep - active_path);

		if (dir_len == 0)
			snprintf(dir, sizeof(dir), "%c", *sep);
		else if (dir_len < sizeof(dir))
			snprintf(dir, sizeof(dir), "%.*s", (int)dir_len, active_path);
		else
			return;
		active_name = sep + 1;
	}
	else
	{
		snprintf(dir, sizeof(dir), ".");
		active_name = active_path;
	}
	if (!*active_name)
		return;
#ifdef _WIN32
	{
		WIN32_FIND_DATAA found;
		HANDLE search;
		char pattern[1100];

		if (snprintf(pattern, sizeof(pattern), "%s\\vulkan_pipelines*.bin", dir) >= (int)sizeof(pattern))
			return;
		search = FindFirstFileA(pattern, &found);
		if (search != INVALID_HANDLE_VALUE)
		{
			do
			{
				int n;

				if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
					!pipeline_cache_name_matches(found.cFileName) ||
					!_stricmp(found.cFileName, active_name))
					continue;
				n = snprintf(candidate, sizeof(candidate), "%s\\%s", dir, found.cFileName);
				if (n > 0 && (size_t)n < sizeof(candidate) && remove(candidate) == 0)
				{
					pruned++;
					pruned_bytes += ((uint64_t)found.nFileSizeHigh << 32) | (uint64_t)found.nFileSizeLow;
				}
			} while (FindNextFileA(search, &found));
			FindClose(search);
		}
	}
#else
	{
		DIR *directory = opendir(dir);

		if (directory)
		{
			struct dirent *entry;

			while ((entry = readdir(directory)))
			{
				struct stat status;
				int n;

				if (!pipeline_cache_name_matches(entry->d_name) ||
					!strcmp(entry->d_name, active_name))
					continue;
				if (!sep)
					n = snprintf(candidate, sizeof(candidate), "%s", entry->d_name);
				else if (dir[0] == '/' && dir[1] == '\0')
					n = snprintf(candidate, sizeof(candidate), "/%s", entry->d_name);
				else
					n = snprintf(candidate, sizeof(candidate), "%s/%s", dir, entry->d_name);
				if (n > 0 && (size_t)n < sizeof(candidate) &&
					!stat(candidate, &status) && S_ISREG(status.st_mode) &&
					remove(candidate) == 0)
				{
					pruned++;
					pruned_bytes += (uint64_t)status.st_size;
				}
			}
			closedir(directory);
		}
	}
#endif
	if (pruned)
		host_logf(HOST_LOG_INFO, "vulkan: pruned %u stale pipeline cache file%s (%.1f MB)",
			pruned, pruned == 1u ? "" : "s", (double)pruned_bytes / (1024.0 * 1024.0));
}

/* Key the default vulkan_pipelines.bin path by vendorID, deviceID,
driverVersion, pipelineCacheUUID, and layout schema hash so multi-GPU systems,
driver updates, and descriptor/pipeline layout changes never clobber or load
incompatible cache blobs. Explicit overrides are kept untouched. Returns 1 when
the default filename was rewritten, 0 when an explicit path was kept. */
static int pipeline_cache_keyed_path(const char *path, char *out, size_t out_size)
{
	const char *default_name = "vulkan_pipelines.bin";
	size_t path_len = strlen(path), name_len = strlen(default_name);

	if (path_len >= name_len && !strcmp(path + path_len - name_len, default_name) &&
		(path_len == name_len || path[path_len - name_len - 1] == '/' || path[path_len - name_len - 1] == '\\'))
	{
		char uuid_hex[VK_UUID_SIZE * 2 + 1];
		size_t prefix_len = path_len - name_len;
		unsigned i;

		for (i = 0; i < VK_UUID_SIZE; i++)
			snprintf(uuid_hex + i * 2, 3, "%02x", (unsigned)vk.properties.pipelineCacheUUID[i]);
		uuid_hex[VK_UUID_SIZE * 2] = 0;
		snprintf(out, out_size, "%.*svulkan_pipelines_%04x_%04x_%08x_%s_s%08x.bin",
			(int)prefix_len, path,
			(unsigned)vk.properties.vendorID,
			(unsigned)vk.properties.deviceID,
			(unsigned)vk.properties.driverVersion,
			uuid_hex,
			(unsigned)vk.schema_hash);
		return 1;
	}
	snprintf(out, out_size, "%s", path);
	return 0;
}

static int pipeline_cache_header_valid(const void *data, size_t size)
{
	VkPipelineCacheHeaderVersionOne header;

	if (!data || size < sizeof(header))
		return 0;
	memcpy(&header, data, sizeof(header));
	if (header.headerSize < sizeof(header) || header.headerSize > size)
		return 0;
	if (header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
		return 0;
	if (header.vendorID != vk.properties.vendorID || header.deviceID != vk.properties.deviceID)
		return 0;
	if (memcmp(header.pipelineCacheUUID, vk.properties.pipelineCacheUUID, VK_UUID_SIZE) != 0)
		return 0;
	return 1;
}

static void pipeline_cache_make(const char *path)
{
	VkPipelineCacheCreateInfo info;
	void *data = NULL;
	size_t size = 0;
	FILE *file;

	vk.schema_hash = pipeline_cache_schema_hash();
	if (path && *path)
	{
		if (pipeline_cache_keyed_path(path, vk.cache_path, sizeof(vk.cache_path)))
			pipeline_cache_prune_old(vk.cache_path);
		file = fopen(vk.cache_path, "rb");
		if (file)
		{
			if (!fseek(file, 0, SEEK_END))
			{
				long length = ftell(file);

				if (length > 0 && length < 256L * 1024 * 1024 && !fseek(file, 0, SEEK_SET) && (data = malloc((size_t)length)))
				{
					if (fread(data, 1, (size_t)length, file) == (size_t)length)
						size = (size_t)length;
				}
			}
			fclose(file);
		}
		if (size && !pipeline_cache_header_valid(data, size))
		{
			host_logf(HOST_LOG_INFO, "vulkan: discarding stale or corrupt pipeline cache %s (%lu bytes)",
				vk.cache_path, (unsigned long)size);
			free(data);
			data = NULL;
			size = 0;
		}
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	info.initialDataSize = size;
	info.pInitialData = size ? data : NULL;
	/* (one the driver does not take, another device's: an empty one) */
	if (vkCreatePipelineCache(vk.device, &info, NULL, &vk.pipeline_cache) != VK_SUCCESS)
	{
		info.initialDataSize = 0;
		info.pInitialData = NULL;
		vkCreatePipelineCache(vk.device, &info, NULL, &vk.pipeline_cache);
	}
	else if (size)
	{
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
		host_logf(HOST_LOG_INFO, "vulkan: the pipeline cache's %lu bytes read from %s",
			(unsigned long)size, vk.cache_path);
	}
	free(data);
}

VkPipelineCache xgpu_vulkan_pipeline_cache(void)
{
	return vk.pipeline_cache;
}

void xgpu_vulkan_pipeline_cache_grew(unsigned made)
{
	vk.pipelines_other += made;
	if (made && vk.pipeline_cache)
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
}

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t changed;
	pthread_t thread;
	int started, stop, writing;
	void *data;
	size_t size;
	char path[1024];
	uint64_t pending_made, pending_other;
	uint64_t saved_made, saved_other;
} cache_saver = { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };

static int pipeline_cache_write_file(const char *path, const void *data, size_t size)
{
	char temporary[1100];
	FILE *file;
	int saved = 0;

	/* (written whole under another name, then renamed over the old
	one: a process killed while it writes leaves the old file) */
	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	file = fopen(temporary, "wb");
	if (file)
	{
		int written = fwrite(data, 1, size, file) == size;

		if (!fclose(file) && written)
		{
#ifdef _WIN32
			remove(path);
#endif
			if (!rename(temporary, path))
				saved = 1;
		}
		if (!saved)
			remove(temporary);
	}
	if (saved)
		host_logf(HOST_LOG_INFO, "vulkan: the pipeline cache's %lu bytes written to %s", (unsigned long)size, path);
	return saved;
}

static void *pipeline_cache_writer_main(void *unused)
{
	(void)unused;
	for (;;)
	{
		void *data;
		size_t size;
		char path[1024];
		uint64_t made, other;
		int ok;

		pthread_mutex_lock(&cache_saver.lock);
		while (!cache_saver.data && !cache_saver.stop)
			pthread_cond_wait(&cache_saver.changed, &cache_saver.lock);
		if (!cache_saver.data && cache_saver.stop)
		{
			pthread_mutex_unlock(&cache_saver.lock);
			return NULL;
		}
		data = cache_saver.data;
		size = cache_saver.size;
		memcpy(path, cache_saver.path, sizeof(path));
		made = cache_saver.pending_made;
		other = cache_saver.pending_other;
		cache_saver.data = NULL;
		cache_saver.size = 0;
		cache_saver.writing = 1;
		pthread_mutex_unlock(&cache_saver.lock);

		ok = pipeline_cache_write_file(path, data, size);
		free(data);

		pthread_mutex_lock(&cache_saver.lock);
		cache_saver.writing = 0;
		if (ok)
		{
			if (made > cache_saver.saved_made)
				cache_saver.saved_made = made;
			if (other > cache_saver.saved_other)
				cache_saver.saved_other = other;
		}
		pthread_cond_broadcast(&cache_saver.changed);
		pthread_mutex_unlock(&cache_saver.lock);
	}
}

static void pipeline_cache_save_flush(void)
{
	pthread_mutex_lock(&cache_saver.lock);
	while (cache_saver.data || cache_saver.writing)
		pthread_cond_wait(&cache_saver.changed, &cache_saver.lock);
	if (cache_saver.saved_made > vk.pipelines_saved)
		vk.pipelines_saved = cache_saver.saved_made;
	if (cache_saver.saved_other > vk.pipelines_other_saved)
		vk.pipelines_other_saved = cache_saver.saved_other;
	pthread_mutex_unlock(&cache_saver.lock);
}

static void pipeline_cache_save_stop(void)
{
	int started;

	pthread_mutex_lock(&cache_saver.lock);
	started = cache_saver.started;
	if (started)
	{
		cache_saver.stop = 1;
		pthread_cond_broadcast(&cache_saver.changed);
	}
	pthread_mutex_unlock(&cache_saver.lock);
	if (started)
	{
		pthread_join(cache_saver.thread, NULL);
		pthread_mutex_lock(&cache_saver.lock);
		cache_saver.started = 0;
		cache_saver.stop = 0;
		cache_saver.saved_made = 0;
		cache_saver.saved_other = 0;
		cache_saver.pending_made = 0;
		cache_saver.pending_other = 0;
		pthread_mutex_unlock(&cache_saver.lock);
	}
}

void xgpu_vulkan_pipeline_cache_save_async(void)
{
	size_t size = 0;
	void *data;
	uint64_t known_made, known_other;
	int queued = 0;

	if (!vk.pipeline_cache || !vk.cache_path[0])
		return;
	pipeline_worker_caches_merge(1);
	pthread_mutex_lock(&cache_saver.lock);
	if (cache_saver.saved_made > vk.pipelines_saved)
		vk.pipelines_saved = cache_saver.saved_made;
	if (cache_saver.saved_other > vk.pipelines_other_saved)
		vk.pipelines_other_saved = cache_saver.saved_other;
	known_made = cache_saver.pending_made > vk.pipelines_saved ? cache_saver.pending_made : vk.pipelines_saved;
	known_other = cache_saver.pending_other > vk.pipelines_other_saved ? cache_saver.pending_other : vk.pipelines_other_saved;
	pthread_mutex_unlock(&cache_saver.lock);
	if (vk.pipelines_made <= known_made && vk.pipelines_other <= known_other)
		return;
	pipeline_cache_wrlock();
	if (vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, NULL) != VK_SUCCESS || !size)
	{
		pipeline_cache_wrunlock();
		return;
	}
	data = malloc(size);
	if (!data)
	{
		pipeline_cache_wrunlock();
		return;
	}
	if (vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, data) != VK_SUCCESS)
	{
		pipeline_cache_wrunlock();
		free(data);
		return;
	}
	pipeline_cache_wrunlock();
	pthread_mutex_lock(&cache_saver.lock);
	if (!cache_saver.started)
	{
		cache_saver.stop = 0;
		if (pthread_create(&cache_saver.thread, NULL, pipeline_cache_writer_main, NULL) == 0)
			cache_saver.started = 1;
	}
	if (cache_saver.started)
	{
		free(cache_saver.data);
		cache_saver.data = data;
		cache_saver.size = size;
		snprintf(cache_saver.path, sizeof(cache_saver.path), "%s", vk.cache_path);
		cache_saver.pending_made = vk.pipelines_made;
		cache_saver.pending_other = vk.pipelines_other;
		pthread_cond_signal(&cache_saver.changed);
		queued = 1;
	}
	pthread_mutex_unlock(&cache_saver.lock);
	if (!queued)
	{
		if (pipeline_cache_write_file(vk.cache_path, data, size))
		{
			vk.pipelines_saved = vk.pipelines_made;
			vk.pipelines_other_saved = vk.pipelines_other;
		}
		free(data);
	}
}

void xgpu_vulkan_pipeline_cache_save(void)
{
	size_t size = 0;
	void *data;
	int got_data, saved = 0;

	if (!vk.pipeline_cache || !vk.cache_path[0])
		return;
	pipeline_cache_save_flush();
	/* (with the compilers' pipelines in it: those a draw in play asked for) */
	pipeline_wait(NULL, 0);
	if (vk.pipelines_saved == vk.pipelines_made && vk.pipelines_other_saved == vk.pipelines_other)
		return;
	pipeline_cache_wrlock();
	if (vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, NULL) != VK_SUCCESS || !size)
	{
		pipeline_cache_wrunlock();
		return;
	}
	data = malloc(size);
	if (!data)
	{
		pipeline_cache_wrunlock();
		return;
	}
	got_data = vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, data) == VK_SUCCESS;
	pipeline_cache_wrunlock();
	if (got_data)
		saved = pipeline_cache_write_file(vk.cache_path, data, size);
	free(data);
	if (saved)
	{
		vk.pipelines_saved = vk.pipelines_made;
		vk.pipelines_other_saved = vk.pipelines_other;
	}
}

/* HALO_VULKAN_DISCARDS=1: the passes in segments, their stores chosen at
the submission ("the main command buffer in segments", above), where the
device has what each part needs: dynamic rendering's secondary command
buffers (Vulkan 1.3's, which every device the backend runs on has), the
depth's and stencil's SAMPLE_ZERO resolve in a pass (Vulkan 1.2's
VK_KHR_depth_stencil_resolve: else the depth is resolved by a pass of its
own, as without discards), and lazily allocated memory for the transient
multisampled images (else they are ordinary images: a desktop's GPU has
none). HALO_VULKAN_TRANSIENT=0: no transient images; =force: transient
images in ordinary memory, to try their path on a desktop's GPU. On by
default on a tiler (measured on the Steam Frame's Adreno, #335), off on an
immediate GPU (a desktop's, a laptop's or the Steam Deck's), which has no
tile memory for them to save and on which the segments cost the render
thread a secondary command buffer begun, ended and executed each pass and
each piece of work between passes, and the state bound again in each:
there the passes are recorded into the main command buffer as they are
drawn, the state bound in it kept from pass to pass.
HALO_VULKAN_DISCARDS=1: on, =0: off, whatever the GPU. */

/* a tiler: a GPU whose passes draw in tile memory, which their loads and
stores fill and write out (ARM's Mali, Qualcomm's Adreno, Imagination's
PowerVR, Apple's, Broadcom's VideoCore), or any with lazily allocated
memory, which only a tiler's attachments can leave uncommitted */
static int device_tiles(int lazily)
{
	switch (vk.properties.vendorID)
	{
	case 0x13b5: /* ARM */
	case 0x5143: /* Qualcomm */
	case 0x1010: /* Imagination */
	case 0x106b: /* Apple */
	case 0x14e4: /* Broadcom */
		return 1;
	default:
		return lazily;
	}
}

static void discards_choose(void)
{
	const char *chosen = getenv("HALO_VULKAN_DISCARDS"), *transient = getenv("HALO_VULKAN_TRANSIENT");
	const char *aside = getenv("HALO_VULKAN_ASIDE");
	VkPhysicalDeviceDepthStencilResolveProperties resolve;
	VkPhysicalDeviceProperties2 properties;
	uint32_t index;
	int lazily = 0;

	for (index = 0; index < vk.memory_properties.memoryTypeCount; index++)
		lazily |= (vk.memory_properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0;
	vk.deferred = chosen && *chosen ? atoi(chosen) != 0 : device_tiles(lazily);
	vk.depth_resolve = vk.transient = vk.aside = vk.soft_passes = 0;
	if (!vk.deferred)
	{
		host_logf(HOST_LOG_INFO, "vulkan: discards off: passes recorded into the main command buffer as drawn (%s)",
			chosen && *chosen ? "HALO_VULKAN_DISCARDS=0" : "an immediate GPU; HALO_VULKAN_DISCARDS=1: on");
		return;
	}
	vk.aside = !aside || !*aside || atoi(aside) != 0;
	/* (Broadcom's v3dv tests no draw of a secondary command buffer early:
	"a pass's draws kept as a list", above. HALO_VULKAN_SOFT_PASSES=1 or 0:
	whatever the GPU) */
	{
		const char *soft = getenv("HALO_VULKAN_SOFT_PASSES");

		vk.soft_passes = soft && *soft ? atoi(soft) != 0 : vk.properties.vendorID == 0x14e4;
	}
	memset(&resolve, 0, sizeof(resolve));
	resolve.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &resolve;
	vkGetPhysicalDeviceProperties2(vk.physical, &properties);
	vk.depth_resolve = (resolve.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) &&
		(resolve.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
	if (transient && !strcmp(transient, "force"))
		vk.transient = 2;
	else if (lazily && !(transient && *transient && !atoi(transient)))
		vk.transient = 1;
	host_logf(HOST_LOG_INFO, "vulkan: discards on: stores chosen at the submission; passes' draws: %s; "
		"passes put aside: %s; depth resolved in passes: %s; transient multisampled targets: %s",
		vk.soft_passes ? "lists (HALO_VULKAN_SOFT_PASSES)" : "secondary command buffers",
		vk.aside ? "yes" : "no (HALO_VULKAN_ASIDE=0)", vk.depth_resolve ? "yes" : "no (no SAMPLE_ZERO resolve)",
		vk.transient == 1 ? "lazily allocated" : vk.transient == 2 ? "forced, in ordinary memory" :
		lazily ? "no (HALO_VULKAN_TRANSIENT=0)" : "no (no lazily allocated memory)");
}

int xgpu_vulkan_initialize(const struct xgpu_vulkan_options *options)
{
	VkSemaphoreTypeCreateInfo type;
	VkSemaphoreCreateInfo semaphore;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkQueryPoolCreateInfo queries;
	int index;

	if (vk.device)
		return 1;
	if (!load_functions() || !instance_make(options))
		return 0;
	vk.surface_create = options->surface_create;
	vk.surface_context = options->surface_context;
	vk.display_hdr = options->display_hdr;
	vk.sharp_upscale = options->sharp_upscale;
	vk.hdr_sdr_curve = XGPU_HDR_SDR_CURVE_AUTO;
	vk.encode = options->encode;
	vk.encode_into = options->encode_into;
	vk.display_hdr_told = -1;
	vk.hdr_paper_white = 100;
	if (!vk.window_headroom)
	{
		float one = 1.0f;

		memcpy(&vk.window_sdr_white, &one, sizeof(one));
		memcpy(&vk.window_headroom, &one, sizeof(one));
	}
	vk.interval = getenv("HALO_NO_VSYNC") || options->interval < 0 ? 0 : options->interval;
	vk.present_mode_asked = options->present_mode;
	if (vk.surface_create)
	{
		vk.surface = vk.surface_create(vk.instance, vk.surface_context);
		if (!vk.surface)
		{
			host_logf(HOST_LOG_WARN, "vulkan: no surface for the window: its frames are not shown until there is one");
			vk.surface_failing = 1;
		}
	}
	if (!physical_choose(options))
		return 0;
	if (vk.surface)
	{
		VkBool32 supported = VK_FALSE;

		/* (VR's runtime's device, which may not reach the window: the
		headset's frames alone) */
		vkGetPhysicalDeviceSurfaceSupportKHR(vk.physical, vk.queue_family, vk.surface, &supported);
		if (!supported)
		{
			host_logf(HOST_LOG_WARN, "vulkan: the device's queue cannot present to the window: its frames are not shown");
			vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
			vk.surface = VK_NULL_HANDLE;
			vk.surface_create = NULL;
		}
	}
	if (!device_make(options))
		return 0;
	discards_choose();
	memset(&type, 0, sizeof(type));
	type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	type.initialValue = 0;
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	semaphore.pNext = &type;
	if (!check(vkCreateSemaphore(vk.device, &semaphore, NULL, &vk.timeline), "vkCreateSemaphore"))
		return 0;
	semaphore.pNext = NULL;
	vk.low_latency = (uint32_t)(options->low_latency >= 0 && options->low_latency <= 4 ? options->low_latency : 0);
#ifdef VK_NV_low_latency2
	vk.reflex_mode = -1;
	if (vk.low_latency2)
	{
		VkSemaphoreTypeCreateInfo reflex_type;
		VkSemaphoreCreateInfo reflex_sem;

		memset(&reflex_type, 0, sizeof(reflex_type));
		reflex_type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		reflex_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		reflex_type.initialValue = 0;
		memset(&reflex_sem, 0, sizeof(reflex_sem));
		reflex_sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		reflex_sem.pNext = &reflex_type;
		if (vkCreateSemaphore(vk.device, &reflex_sem, NULL, &vk.reflex_semaphore) == VK_SUCCESS)
		{
			pthread_mutex_init(&vk.reflex_lock, NULL);
			pthread_cond_init(&vk.reflex_idle, NULL);
			vk.reflex_lock_init = 1;
			host_render_stream_latency_hooks(reflex_guest_sleep, reflex_guest_sim_end);
		}
		else
			vk.low_latency2 = 0;
	}
#endif
	if (vk.present_wait || vk.display_timing)
	{
		struct xgpu_vulkan_pacing_device pacing;

		memset(&pacing, 0, sizeof(pacing));
		pacing.device = vk.device;
		pacing.get_device_proc_addr = vkGetDeviceProcAddr;
		pacing.timeline = vk.timeline;
		pacing.present_wait = vk.present_wait && !getenv("HALO_VULKAN_NO_PRESENT_WAIT");
		pacing.display_timing = vk.display_timing;
		pacing.statistics = options->statistics;
		xgpu_vulkan_pacing_start(&pacing);
	}
	/* (display.frame_generation: its presenting thread, not in VR, whose
	headset paces its frames) */
#ifndef HALO_VR
	{
		struct xgpu_vulkan_framegen_device framegen;

		memset(&framegen, 0, sizeof(framegen));
		framegen.device = vk.device;
		framegen.get_device_proc_addr = vkGetDeviceProcAddr;
		framegen.timeline = vk.timeline;
		framegen.low_latency2 = vk.low_latency2;
		xgpu_vulkan_framegen_mode(options->frame_generation);
		xgpu_vulkan_framegen_start(&framegen);
	}
#endif
#ifndef HALO_VR
	/* (always: two timestamps a frame, for a report's GPU time) */
	vk.frame_timing = 1;
	draw_times_create();
	pass_times_create();
	kt_create();
#endif
	vk.serial = 1;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pool.queueFamilyIndex = vk.queue_family;
	for (index = 0; index < SLOTS; index++)
	{
		VkCommandBuffer buffers[2];

		if (!check(vkCreateCommandPool(vk.device, &pool, NULL, &vk.slots[index].pool), "vkCreateCommandPool"))
			return 0;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = vk.slots[index].pool;
		allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocate.commandBufferCount = 2;
		if (!check(vkAllocateCommandBuffers(vk.device, &allocate, buffers), "vkAllocateCommandBuffers"))
			return 0;
		vk.slots[index].main = buffers[0];
		vk.slots[index].early = buffers[1];
		if (vk.surface_create)
			vkCreateSemaphore(vk.device, &semaphore, NULL, &vk.acquired[index]);
	}
	/* (past its end, the constants' range's tail: a range of 192 registers
	at the ring's end is read through the descriptor's 384: draw_set_make) */
	if (!vk.ring_size)
		vk.ring_size = RING_SIZE_DEFAULT;
	if (!buffer_make((VkDeviceSize)vk.ring_size + RING_TAIL, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
		/* (the auto exposure's exposure, HALO_RT_AUTO_EXPOSURE=1's, copied by
		the GPU into the tone map's uniforms: xgpu_vulkan_exposure.c) */
		VK_BUFFER_USAGE_TRANSFER_DST_BIT, BUFFER_RING, &vk.ring, &vk.ring_memory,
		(void **)&vk.ring_mapped, NULL))
		return 0;
	memset(&queries, 0, sizeof(queries));
	queries.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	queries.queryType = VK_QUERY_TYPE_OCCLUSION;
	queries.queryCount = QUERIES_A_FRAME;
	for (index = 0; index < QUERY_FRAMES; index++)
	{
		if (!check(vkCreateQueryPool(vk.device, &queries, NULL, &vk.query_frames[index].pool), "vkCreateQueryPool"))
			return 0;
		vkResetQueryPool(vk.device, vk.query_frames[index].pool, 0, QUERIES_A_FRAME);
	}
	if (!layouts_make() || !stand_ins_make() || !draw_set_make())
		return 0;
	vk.schema_hash = pipeline_cache_schema_hash();
	pipeline_cache_make(options->cache_path);
	/* (display.temporal_aa "fsr": AMD FSR 3.1's upscaler, where the device
	writes and reads its storage images: xgpu_vulkan_fsr.c) */
	vk.capabilities.temporal_fsr = 0;
	if (vk.fsr_features && !getenv("HALO_VULKAN_NO_FSR"))
	{
		struct xgpu_vulkan_fsr_device device;

		memset(&device, 0, sizeof(device));
		device.device = vk.device;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.cache = vk.pipeline_cache;
		vk.capabilities.temporal_fsr = xgpu_vulkan_fsr_create(&device);
		/* (and AMD's FSR 4, where its DLLs are: xgpu_vulkan_fsr4.c; bit 1 =
		FSR 4 available, bit 0 = FSR 3.1) */
		if (vk.capabilities.temporal_fsr)
		{
			xgpu_vulkan_fsr4_device(&device, vk.physical, vk.fsr4_conversions, vk.fsr4_dot, vk.uma);
			if (xgpu_vulkan_fsr4_available())
				vk.capabilities.temporal_fsr |= 2;
		}
	}
	{
		struct xgpu_vulkan_galaxy_device device;

		memset(&device, 0, sizeof(device));
		device.device = vk.device;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.cache = vk.pipeline_cache;
		device.type = vk.properties.deviceType;
		device.early_commands = xgpu_vulkan_early_commands;
		device.timestamp_period = vk.properties.limits.timestampPeriod;
		xgpu_vulkan_galaxy_create(&device);
	}
	/* (display.temporal_aa "dlss": NVIDIA DLSS through NGX, where its module
	is and the GPU is NVIDIA's: xgpu_vulkan_dlss.c) */
	vk.capabilities.temporal_dlss = vk.capabilities.ray_reconstruction = 0;
#if !defined(__ANDROID__) && !defined(__APPLE__)
	/* (where the DLSS add-on could run, the game offers it: none with
	HALO_VULKAN_NO_DLSS) */
	vk.capabilities.dlss_gpu = vk.properties.vendorID == 0x10de && !getenv("HALO_VULKAN_NO_DLSS");
#endif
	if (vk.properties.vendorID == 0x10de && xgpu_vulkan_dlss_load())
	{
		struct xgpu_vulkan_dlss_device device;
		char folder[1024];
		char *slash;

		snprintf(folder, sizeof(folder), "%s", options->cache_path ? options->cache_path : ".");
		slash = strrchr(folder, '/');
		if (slash)
			*slash = 0;
		memset(&device, 0, sizeof(device));
		device.instance = vk.instance;
		device.physical = vk.physical;
		device.device = vk.device;
		device.get_instance_proc_addr = vkGetInstanceProcAddr;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.data_folder = folder;
		vk.capabilities.temporal_dlss = xgpu_vulkan_dlss_create(&device);
		host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"dlss\": NVIDIA DLSS %s",
			vk.capabilities.temporal_dlss ? "available" : "not available");
	}
	/* (the frame's last pass's pipelines made now, as the loading screen's
	presentation may draw it while a map is prepared) */
	if (vk.encode && (!options->encode_prepare || !options->encode_prepare()))
	{
		vk.encode = NULL;
		vk.encode_into = NULL;
	}
	/* (and the loading screen's sharp frame's, which it then draws on the
	GPU) */
	if (vk.surface && options->loading_prepare && options->loading_prepare())
	{
		const char *check = getenv("HALO_LOADING_GPU_CHECK");

		loading_art_gpu(&vk.loading_art, 1);
		vk.loading_art.hd.check = check && *check && *check != '0';
	}
	if (vk.surface && options->rotation_prepare && options->rotate)
	{
		VkSurfaceCapabilitiesKHR capabilities;

		/* (made now, not when the phone is first turned: while a map is
		prepared, the loading screen presents, and may not ask for a
		pipeline) */
		if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &capabilities) == VK_SUCCESS &&
			(capabilities.supportedTransforms & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
			VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) &&
			options->rotation_prepare())
			vk.rotate = options->rotate;
	}
	if (options->device_ready)
		options->device_ready(vk.instance, vk.physical, vk.device, vk.queue_family, 0);
	return 1;
}

/* (xgpu_vulkan_lt2.c) */
void xgpu_vulkan_lt2_kernels_stop(void);

void xgpu_vulkan_shutdown(void)
{
	pipeline_compiler_stop();
	/* (lt2's kernels' threads too: none compiling as the device goes, those
	made saved with the cache below) */
	xgpu_vulkan_lt2_kernels_stop();
	watcher_stop();
	if (!vk.device)
		return;
	xgpu_vulkan_image_destroy(vk.loading_image);
	vk.loading_image = NULL;
	xgpu_vulkan_image_destroy(vk.sharp_image);
	vk.sharp_image = NULL;
	xgpu_vulkan_image_destroy(vk.loading_art_image);
	vk.loading_art_image = NULL;
	xgpu_vulkan_image_destroy(vk.loading_caption_image);
	vk.loading_caption_image = NULL;
	loading_gpu_images_free();
	/* (the loading screen's sharp frame and its threads) */
	loading_art_hd_free(&vk.loading_art);
	if (vk.recording)
		xgpu_vulkan_fence();
	host_render_stream_latency_hooks(NULL, NULL);
	reflex_swapchain_set(VK_NULL_HANDLE);
	xgpu_vulkan_framegen_stop();
	if (vk.async_queue && vkQueueWaitIdle)
		vkQueueWaitIdle(vk.async_queue);
	vkDeviceWaitIdle(vk.device);
	stream_ring_destroy();
	async_compute_destroy();
	/* (the pictures' threads done with what they read back; FSR 4's check
	of its picture lets go of its own: xgpu_vulkan_fsr4.c) */
	xgpu_vulkan_fsr4_stop();
	readbacks_stop();
	xgpu_vulkan_pacing_stop();
	xgpu_vulkan_pipeline_cache_save();
	pipeline_cache_save_stop();
	if (vk.pipeline_cache && vkDestroyPipelineCache)
	{
		vkDestroyPipelineCache(vk.device, vk.pipeline_cache, NULL);
		vk.pipeline_cache = VK_NULL_HANDLE;
	}
	layouts_destroy();
	free(vk.host_pass_pipelines);
	vk.host_pass_pipelines = NULL;
	vk.host_pass_pipeline_count = vk.host_pass_pipeline_capacity = 0;
	if (vk.validation)
		host_logf(HOST_LOG_INFO, "vulkan: %u validation messages", vk.validation_messages);
}

void xgpu_vulkan_initialize_undo(void)
{
	void *library = vk.library;

	/* (what a failed start makes before it fails: the instance, the
	surface, at most the device; anything made with the device goes with
	it) */
	if (vk.device)
	{
		host_render_stream_latency_hooks(NULL, NULL);
		reflex_swapchain_set(VK_NULL_HANDLE);
		xgpu_vulkan_framegen_stop();
		if (vk.async_queue && vkQueueWaitIdle)
			vkQueueWaitIdle(vk.async_queue);
		vkDeviceWaitIdle(vk.device);
		stream_ring_destroy();
		async_compute_destroy();
		if (vk.reflex_semaphore && vkDestroySemaphore)
			vkDestroySemaphore(vk.device, vk.reflex_semaphore, NULL);
		vk.reflex_semaphore = VK_NULL_HANDLE;
		if (vk.reflex_lock_init)
		{
			pthread_mutex_destroy(&vk.reflex_lock);
			pthread_cond_destroy(&vk.reflex_idle);
			vk.reflex_lock_init = 0;
		}
		xgpu_vulkan_pacing_stop();
		xgpu_vulkan_rt_destroy();
		xgpu_vulkan_fsr_destroy();
		xgpu_vulkan_galaxy_destroy();
		xgpu_vulkan_dlss_destroy();
		pipeline_compiler_stop();
		if (vk.pipeline_cache && vkDestroyPipelineCache)
		{
			vkDestroyPipelineCache(vk.device, vk.pipeline_cache, NULL);
			vk.pipeline_cache = VK_NULL_HANDLE;
		}
		layouts_destroy();
		if (vkDestroyDevice)
			vkDestroyDevice(vk.device, NULL);
	}
	free(vk.host_pass_pipelines);
	vk.host_pass_pipelines = NULL;
	vk.host_pass_pipeline_count = vk.host_pass_pipeline_capacity = 0;
	if (vk.instance)
	{
		if (vk.surface && vkDestroySurfaceKHR)
			vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
		if (vk.messenger && vkDestroyDebugUtilsMessengerEXT)
			vkDestroyDebugUtilsMessengerEXT(vk.instance, vk.messenger, NULL);
		if (vkDestroyInstance)
			vkDestroyInstance(vk.instance, NULL);
	}
	memset(&vk, 0, sizeof(vk));
	vk.library = library;
}
