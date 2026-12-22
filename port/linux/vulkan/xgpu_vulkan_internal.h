/*
XGPU_VULKAN_INTERNAL.H

Shared internal state, types, Vulkan function pointers, and cross-module
helpers for the Vulkan backend core (split across xgpu_vulkan.c,
xgpu_vulkan_submit.c, xgpu_vulkan_resources.c, xgpu_vulkan_pipeline.c,
xgpu_vulkan_passes.c, xgpu_vulkan_swapchain.c, and xgpu_vulkan_device.c).
*/

#ifndef XGPU_VULKAN_INTERNAL_H
#define XGPU_VULKAN_INTERNAL_H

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

#ifndef _WIN32
#define XGPU_VK_HIDDEN __attribute__((visibility("hidden")))
#else
#define XGPU_VK_HIDDEN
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
	F(vkGetPipelineCacheData) F(vkCreateGraphicsPipelines) F(vkDestroyPipeline) F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) \
	F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) \
	F(vkCreateDescriptorPool) F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) \
	F(vkUpdateDescriptorSets) F(vkCreateSemaphore) F(vkDestroySemaphore) F(vkWaitSemaphores) \
	F(vkGetSemaphoreCounterValue) F(vkCreateQueryPool) F(vkDestroyQueryPool) F(vkResetQueryPool) \
	F(vkGetQueryPoolResults) \
	F(vkCmdPipelineBarrier) F(vkCmdBeginRendering) F(vkCmdEndRendering) F(vkCmdBindPipeline) F(vkCmdSetViewport) \
	F(vkCmdSetScissor) F(vkCmdSetDepthBias) F(vkCmdSetBlendConstants) F(vkCmdSetStencilReference) \
	F(vkCmdSetPrimitiveTopology) F(vkCmdBindVertexBuffers) F(vkCmdBindIndexBuffer) F(vkCmdBindDescriptorSets) \
	F(vkCmdPushDescriptorSetKHR) \
	F(vkCmdDraw) F(vkCmdDrawIndexed) F(vkCmdClearAttachments) F(vkCmdCopyBuffer) F(vkCmdCopyBufferToImage) \
	F(vkCmdCopyImageToBuffer) F(vkCmdCopyImage) F(vkCmdBlitImage) F(vkCmdResolveImage) F(vkCmdClearColorImage) \
	F(vkCmdClearDepthStencilImage) F(vkCmdBeginQuery) F(vkCmdEndQuery) F(vkCmdCopyQueryPoolResults) \
	F(vkCmdWriteTimestamp) \
	F(vkCmdExecuteCommands) F(vkCreateComputePipelines) F(vkCmdDispatch) F(vkCmdPushConstants)

#define SWAPCHAIN_FUNCTIONS(F) \
	F(vkCreateSwapchainKHR) F(vkDestroySwapchainKHR) F(vkGetSwapchainImagesKHR) F(vkAcquireNextImageKHR) \
	F(vkQueuePresentKHR)


#define XGPU_VK_DECLARE_EXTERN(name) extern XGPU_VK_HIDDEN PFN_##name name;
GLOBAL_FUNCTIONS(XGPU_VK_DECLARE_EXTERN)
INSTANCE_FUNCTIONS(XGPU_VK_DECLARE_EXTERN)
SURFACE_FUNCTIONS(XGPU_VK_DECLARE_EXTERN)
DEBUG_FUNCTIONS(XGPU_VK_DECLARE_EXTERN)
DEVICE_FUNCTIONS(XGPU_VK_DECLARE_EXTERN)
SWAPCHAIN_FUNCTIONS(XGPU_VK_DECLARE_EXTERN)
#undef XGPU_VK_DECLARE_EXTERN
extern XGPU_VK_HIDDEN PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;

/* (VK_EXT_hdr_metadata's, where the device has it) */
extern XGPU_VK_HIDDEN PFN_vkSetHdrMetadataEXT vkSetHdrMetadataEXT;
#ifdef VK_NV_low_latency2
/* (NVIDIA Reflex / VK_NV_low_latency2, where the device has it) */
extern XGPU_VK_HIDDEN PFN_vkSetLatencySleepModeNV vkSetLatencySleepModeNV;
extern XGPU_VK_HIDDEN PFN_vkLatencySleepNV vkLatencySleepNV;
extern XGPU_VK_HIDDEN PFN_vkSetLatencyMarkerNV vkSetLatencyMarkerNV;
#endif
#ifdef VK_EXT_external_memory_host
/* (VK_EXT_external_memory_host: the command stream's ring wrapped without copying) */
extern XGPU_VK_HIDDEN PFN_vkGetMemoryHostPointerPropertiesEXT vkGetMemoryHostPointerPropertiesEXT;
#endif
#ifdef VK_EXT_conditional_rendering
/* (VK_EXT_conditional_rendering: hardware occlusion predication for forward reflection passes) */
extern XGPU_VK_HIDDEN PFN_vkCmdBeginConditionalRenderingEXT vkCmdBeginConditionalRenderingEXT;
extern XGPU_VK_HIDDEN PFN_vkCmdEndConditionalRenderingEXT vkCmdEndConditionalRenderingEXT;
#endif
extern XGPU_VK_HIDDEN PFN_vkGetImageMemoryRequirements2 vkGetImageMemoryRequirements2_fn;

/* display.hdr's half (docs/hdr.md) is the desktop's: Android's displays
and the VR mode's headsets draw SDR, and their devices are asked for
nothing more */
#if !defined(__ANDROID__) && !defined(HALO_VR)
#define HDR_POSSIBLE 1
#else
#define HDR_POSSIBLE 0
#endif


struct soft_commands
{
	/* the commands: each two words (which, and its bytes with these), then
	its record, whose arrays follow it */
	unsigned char *bytes;
	size_t used, size;
};


/* ---------- sizes */

/* submissions whose resources are kept until the GPU is done with them */
#define SLOTS 16
/* per-submission occlusion predicate slots (VK_EXT_conditional_rendering) */
#define OCC_PREDICATE_SLOTS 64u
/* multi-buffered ring slices for XGPU_VULKAN_BUFFER_DYNAMIC_DIRECT */
#define XGPU_VULKAN_DYNAMIC_SLOTS_DEFAULT 4u
#define XGPU_VULKAN_DYNAMIC_SLOTS_MAX 8u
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

struct xgpu_vulkan_alias_heap
{
	VkDeviceMemory memory;
	uint64_t size;
	uint32_t memory_type_index;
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
	/* bound to a shared xgpu_vulkan_alias_heap with VK_IMAGE_CREATE_ALIAS_BIT:
	xgpu_vulkan_image_destroy destroys VkImage + views without freeing heap memory */
	uint8_t aliased;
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
	BUFFER_MIRROR for the mirror's segments, BUFFER_DEVICE for lt2's,
	BUFFER_DYNAMIC_DIRECT for multi-buffered direct-mapped dynamic buffers */
	uint8_t host;
	uint8_t host_coherent, host_cached;
	/* XGPU_VULKAN_BUFFER_DYNAMIC_DIRECT multi-buffered ring state */
	uint8_t direct_dynamic, dynamic_slots, dynamic_active, dynamic_open;
	uint32_t dynamic_stride;
	uint64_t dynamic_slot_used[XGPU_VULKAN_DYNAMIC_SLOTS_MAX];
	uint64_t dynamic_slot_async[XGPU_VULKAN_DYNAMIC_SLOTS_MAX];
	uint8_t dynamic_slot_pinned[XGPU_VULKAN_DYNAMIC_SLOTS_MAX];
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
	/* VK_EXT_conditional_rendering: per-submission occlusion query pool and
	device-local predicate buffer (OCC_PREDICATE_SLOTS * 4 bytes) */
	VkQueryPool occ_pool;
	VkBuffer occ_buffer;
	struct allocation occ_memory;
	uint32_t occ_used;
	uint64_t occ_reset_serial;
	uint64_t occ_read_serial;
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

struct vk_state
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
	/* multi-stage async compute batch scheduler (Wave 24A) */
	int async_sched_env;
	int async_sched_logged;
	struct
	{
		int armed;
		uint32_t job_count;
		uint32_t in_flight_count;
		uint64_t in_flight_serial;
		struct
		{
			const char *name;
			void (*record_fn)(VkCommandBuffer acmd, void *ctx);
			void (*release_fn)(VkCommandBuffer acmd, void *ctx);
			void (*finish_fn)(uint64_t async_serial, void *ctx);
			void (*acquire_fn)(uint64_t async_serial, void *ctx);
			void *ctx;
		} jobs[8], in_flight[8];
	} async_stages[2];
	uint64_t async_sched_batches[2];
	uint64_t async_sched_jobs[2];
	uint64_t async_sched_stats_frame;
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
	/* zero-copy direct-mapped dynamic buffers (XGPU_VULKAN_BUFFER_DYNAMIC_DIRECT):
	DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT memory type with a large enough
	backing heap (>= 256 MiB integrated UMA, >= 1 GiB discrete ReBAR), or -1 if
	unavailable or disabled via HALO_VULKAN_DIRECT_UPLOAD=0 */
	int direct_upload_type;
	int direct_upload_disabled;
	VkDeviceSize direct_upload_heap;
	int direct_stats_env;
	uint64_t direct_stats_frame;
	uint64_t direct_uploads, direct_upload_bytes;
	uint64_t direct_staging_avoided, direct_staging_avoided_bytes;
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
	/* VK_EXT_graphics_pipeline_library (HALO_VULKAN_GPL, default on when
	graphicsPipelineLibrary && graphicsPipelineLibraryFastLinking) */
	int has_gpl;
	int gpl_independent_interp;
	/* 4-part GPL fast-link & sub-library telemetry */
	uint64_t gpl_fast_links;
	uint64_t gpl_lto_links;
	uint64_t gpl_parts_built;
	uint64_t gpl_part_counts[4];
	double gpl_fast_link_seconds;
	int gpl_last_fast_linked;
	double gpl_last_fast_link_ms;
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

	/* hardware occlusion predication (VK_EXT_conditional_rendering) */
	int conditional_rendering;
	int occ_query_open;
	int occ_query_valid;
	int occ_query_copied;
	uint32_t occ_query_index;
	uint64_t occ_query_serial;
	VkQueryPool occ_query_pool;
	VkBuffer occ_query_buffer;
	int conditional_open;
	uint64_t conditional_serial;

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
};
extern XGPU_VK_HIDDEN struct vk_state vk;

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
	/* (multi-buffered zero-copy direct-mapped dynamic buffers in
	DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT memory: vk.direct_upload_type) */
	BUFFER_DYNAMIC_DIRECT,
};

#define DIRECT_UPLOAD_UMA_HEAP_LEAST ((VkDeviceSize)256u << 20)
#define DIRECT_UPLOAD_REBAR_HEAP_LEAST ((VkDeviceSize)1u << 30)

#define BAR_RING 1
#define BAR_MIRROR 2
/* (a heap no larger than 384 MB is not used: excludes the legacy 256 MB BAR
window while unlocking ReBAR on 8 GB+ discrete GPUs) */
#define BAR_HEAP_LEAST ((VkDeviceSize)384 * 1024 * 1024)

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

/* the stages and accesses of a pass's fragments */
#define PASS_STAGES (AFTER_IMAGE_STAGES & ~(VkPipelineStageFlags)VK_PIPELINE_STAGE_TRANSFER_BIT)
#define PASS_ACCESS (AFTER_IMAGE_ACCESS & ~(VkAccessFlags)(VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT))

/* (view_make's sampled: a depth/stencil image's stencil) */
#define VIEW_STENCIL 2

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

/* the occlusion set's bindings (XGPU_VULKAN_SET_OCCLUSION): its images and
block (OCCLUSION_IMAGES: the twelve, then lt2's light's readers' images), and
where the device has ray queries the scene and its twin, every object
triangle a candidate (the last two) */
#define OCCLUSION_IMAGES (13 + XGPU_VULKAN_LT2_READS)
#define OCCLUSION_BINDINGS (OCCLUSION_IMAGES + 2)

/* ---------- soft-pass command wrappers (xgpu_vulkan.c) */
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdBindPipeline(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipeline pipeline);
#define soft_vkCmdBindPipeline(...) xgpu_vk_soft_vkCmdBindPipeline(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdSetViewport(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkViewport *viewports);
#define soft_vkCmdSetViewport(...) xgpu_vk_soft_vkCmdSetViewport(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdSetScissor(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkRect2D *scissors);
#define soft_vkCmdSetScissor(...) xgpu_vk_soft_vkCmdSetScissor(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdSetDepthBias(VkCommandBuffer commands, float constant, float clamp, float slope);
#define soft_vkCmdSetDepthBias(...) xgpu_vk_soft_vkCmdSetDepthBias(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdSetBlendConstants(VkCommandBuffer commands, const float constants[4]);
#define soft_vkCmdSetBlendConstants(...) xgpu_vk_soft_vkCmdSetBlendConstants(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdSetStencilReference(VkCommandBuffer commands, VkStencilFaceFlags faces, uint32_t reference);
#define soft_vkCmdSetStencilReference(...) xgpu_vk_soft_vkCmdSetStencilReference(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdSetPrimitiveTopology(VkCommandBuffer commands, VkPrimitiveTopology topology);
#define soft_vkCmdSetPrimitiveTopology(...) xgpu_vk_soft_vkCmdSetPrimitiveTopology(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdBindVertexBuffers(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets);
#define soft_vkCmdBindVertexBuffers(...) xgpu_vk_soft_vkCmdBindVertexBuffers(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdBindIndexBuffer(VkCommandBuffer commands, VkBuffer buffer, VkDeviceSize offset, VkIndexType type);
#define soft_vkCmdBindIndexBuffer(...) xgpu_vk_soft_vkCmdBindIndexBuffer(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdBindDescriptorSets(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count, const uint32_t *offsets);
#define soft_vkCmdBindDescriptorSets(...) xgpu_vk_soft_vkCmdBindDescriptorSets(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdPushDescriptorSetKHR(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t set, uint32_t count, const VkWriteDescriptorSet *writes);
#define soft_vkCmdPushDescriptorSetKHR(...) xgpu_vk_soft_vkCmdPushDescriptorSetKHR(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdPushConstants(VkCommandBuffer commands, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *values);
#define soft_vkCmdPushConstants(...) xgpu_vk_soft_vkCmdPushConstants(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdDraw(VkCommandBuffer commands, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance);
#define soft_vkCmdDraw(...) xgpu_vk_soft_vkCmdDraw(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdDrawIndexed(VkCommandBuffer commands, uint32_t indices, uint32_t instances, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance);
#define soft_vkCmdDrawIndexed(...) xgpu_vk_soft_vkCmdDrawIndexed(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdClearAttachments(VkCommandBuffer commands, uint32_t attachment_count, const VkClearAttachment *attachments, uint32_t rect_count, const VkClearRect *rects);
#define soft_vkCmdClearAttachments(...) xgpu_vk_soft_vkCmdClearAttachments(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdBeginQuery(VkCommandBuffer commands, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags);
#define soft_vkCmdBeginQuery(...) xgpu_vk_soft_vkCmdBeginQuery(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdEndQuery(VkCommandBuffer commands, VkQueryPool pool, uint32_t query);
#define soft_vkCmdEndQuery(...) xgpu_vk_soft_vkCmdEndQuery(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdWriteTimestamp(VkCommandBuffer commands, VkPipelineStageFlagBits stage, VkQueryPool pool, uint32_t query);
#define soft_vkCmdWriteTimestamp(...) xgpu_vk_soft_vkCmdWriteTimestamp(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_vkCmdPipelineBarrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkPipelineStageFlags to, VkDependencyFlags dependency, uint32_t memory_count, const VkMemoryBarrier *memories, uint32_t buffer_count, const VkBufferMemoryBarrier *buffers, uint32_t image_count, const VkImageMemoryBarrier *images);
#define soft_vkCmdPipelineBarrier(...) xgpu_vk_soft_vkCmdPipelineBarrier(__VA_ARGS__)

/* ---------- cross-module internal helpers */
XGPU_VK_HIDDEN struct soft_commands *xgpu_vk_soft_of(VkCommandBuffer commands);
#define soft_of(...) xgpu_vk_soft_of(__VA_ARGS__)
XGPU_VK_HIDDEN VkCommandBuffer xgpu_vk_soft_begin(void);
#define soft_begin(...) xgpu_vk_soft_begin(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_play(VkCommandBuffer commands, const struct soft_commands *soft);
#define soft_play(...) xgpu_vk_soft_play(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_soft_reset(void);
#define soft_reset(...) xgpu_vk_soft_reset(__VA_ARGS__)
XGPU_VK_HIDDEN PFN_vkWaitSemaphores xgpu_vk_vk_wait_semaphores_raw(void);
#define vk_wait_semaphores_raw(...) xgpu_vk_vk_wait_semaphores_raw(__VA_ARGS__)
XGPU_VK_HIDDEN PFN_vkGetSemaphoreCounterValue xgpu_vk_vk_get_semaphore_counter_raw(void);
#define vk_get_semaphore_counter_raw(...) xgpu_vk_vk_get_semaphore_counter_raw(__VA_ARGS__)
XGPU_VK_HIDDEN const char *xgpu_vk_result_name(VkResult result);
#define result_name(...) xgpu_vk_result_name(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_check(VkResult result, const char *what);
#define check(...) xgpu_vk_check(__VA_ARGS__)
XGPU_VK_HIDDEN double xgpu_vk_seconds_now(void);
#define seconds_now(...) xgpu_vk_seconds_now(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_gpu_time_start(void);
#define gpu_time_start(...) xgpu_vk_gpu_time_start(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_gpu_time_end_into(VkCommandBuffer commands);
#define gpu_time_end_into(...) xgpu_vk_gpu_time_end_into(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_draw_times_create(void);
#define draw_times_create(...) xgpu_vk_draw_times_create(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_draw_times_draw(VkCommandBuffer commands, const struct xgpu_vulkan_draw *draw, int after);
#define draw_times_draw(...) xgpu_vk_draw_times_draw(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_draw_times_frame_end(void);
#define draw_times_frame_end(...) xgpu_vk_draw_times_frame_end(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_draw_times_serial(uint64_t serial);
#define draw_times_serial(...) xgpu_vk_draw_times_serial(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_draw_times_collect(void);
#define draw_times_collect(...) xgpu_vk_draw_times_collect(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_times_create(void);
#define pass_times_create(...) xgpu_vk_pass_times_create(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_pass_times_due(void);
#define pass_times_due(...) xgpu_vk_pass_times_due(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_times_mark(VkCommandBuffer main, const char *label);
#define pass_times_mark(...) xgpu_vk_pass_times_mark(__VA_ARGS__)
XGPU_VK_HIDDEN const char *xgpu_vk_pass_times_label(const struct segment *segment, int aside);
#define pass_times_label(...) xgpu_vk_pass_times_label(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_times_mark_segment(VkCommandBuffer main, const struct segment *segment, int aside);
#define pass_times_mark_segment(...) xgpu_vk_pass_times_mark_segment(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_times_frame_end(void);
#define pass_times_frame_end(...) xgpu_vk_pass_times_frame_end(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_times_serial(uint64_t serial);
#define pass_times_serial(...) xgpu_vk_pass_times_serial(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_times_collect(void);
#define pass_times_collect(...) xgpu_vk_pass_times_collect(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_kt_on(void);
#define kt_on(...) xgpu_vk_kt_on(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_create(void);
#define kt_create(...) xgpu_vk_kt_create(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_frame_begin(void);
#define kt_frame_begin(...) xgpu_vk_kt_frame_begin(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_start(VkCommandBuffer commands);
#define kt_start(...) xgpu_vk_kt_start(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_early(VkCommandBuffer early);
#define kt_early(...) xgpu_vk_kt_early(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_naming(int naming);
#define kt_naming(...) xgpu_vk_kt_naming(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_outside(VkCommandBuffer commands);
#define kt_outside(...) xgpu_vk_kt_outside(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_pass_begin(VkCommandBuffer commands);
#define kt_pass_begin(...) xgpu_vk_kt_pass_begin(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_draw(VkCommandBuffer commands, const struct xgpu_vulkan_draw *draw);
#define kt_draw(...) xgpu_vk_kt_draw(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_pass_end(void);
#define kt_pass_end(...) xgpu_vk_kt_pass_end(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_play(VkCommandBuffer main, const struct segment *segment);
#define kt_play(...) xgpu_vk_kt_play(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_submit_main(void);
#define kt_submit_main(...) xgpu_vk_kt_submit_main(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_submit_early(void);
#define kt_submit_early(...) xgpu_vk_kt_submit_early(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_frame_end(uint64_t serial);
#define kt_frame_end(...) xgpu_vk_kt_frame_end(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_measured(uint64_t serial, double milliseconds);
#define kt_measured(...) xgpu_vk_kt_measured(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_stalled(uint64_t serial);
#define kt_stalled(...) xgpu_vk_kt_stalled(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_kt_collect(void);
#define kt_collect(...) xgpu_vk_kt_collect(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_pq_mode_wanted(const char *env);
#define pq_mode_wanted(...) xgpu_vk_pq_mode_wanted(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pq_enable(const char *env);
#define pq_enable(...) xgpu_vk_pq_enable(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pq_load(void);
#define pq_load(...) xgpu_vk_pq_load(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pq_create(void);
#define pq_create(...) xgpu_vk_pq_create(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pq_destroy(void);
#define pq_destroy(...) xgpu_vk_pq_destroy(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_timing_on(void);
#define timing_on(...) xgpu_vk_timing_on(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_timing_draw_mark(VkCommandBuffer commands, int after);
#define timing_draw_mark(...) xgpu_vk_timing_draw_mark(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_timing_early(VkCommandBuffer early, int end);
#define timing_early(...) xgpu_vk_timing_early(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_timing_outside_owner(const char *owner);
#define timing_outside_owner(...) xgpu_vk_timing_outside_owner(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_timing_mark(VkCommandBuffer main, const struct segment *segment, int aside, int outside);
#define timing_mark(...) xgpu_vk_timing_mark(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_timing_frame_end(void);
#define timing_frame_end(...) xgpu_vk_timing_frame_end(__VA_ARGS__)
XGPU_VK_HIDDEN uint64_t xgpu_vk_completed_serial(void);
#define completed_serial(...) xgpu_vk_completed_serial(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_serial_passed(uint64_t serial);
#define serial_passed(...) xgpu_vk_serial_passed(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_slot_work(const char *name);
#define slot_work(...) xgpu_vk_slot_work(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_serial_wait(uint64_t serial);
#define serial_wait(...) xgpu_vk_serial_wait(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_watcher_stop(void);
#define watcher_stop(...) xgpu_vk_watcher_stop(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_garbage_add(const struct garbage *item);
#define garbage_add(...) xgpu_vk_garbage_add(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_garbage_collect(void);
#define garbage_collect(...) xgpu_vk_garbage_collect(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_barrier(VkCommandBuffer commands, VkPipelineStageFlags source_stages, VkAccessFlags source_access, VkPipelineStageFlags destination_stages, VkAccessFlags destination_access);
#define barrier(...) xgpu_vk_barrier(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_written_barrier(VkCommandBuffer commands, VkPipelineStageFlags stages, VkAccessFlags access, int vertex_read);
#define written_barrier(...) xgpu_vk_written_barrier(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_transfer_numbered(VkCommandBuffer commands, struct xgpu_vulkan_image *written, struct xgpu_vulkan_image *read);
#define transfer_numbered(...) xgpu_vk_transfer_numbered(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_uses_image(uint32_t segment, const struct xgpu_vulkan_image *image);
#define pass_uses_image(...) xgpu_vk_pass_uses_image(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_after_transfers(VkCommandBuffer commands, const struct xgpu_vulkan_image *image, const struct xgpu_vulkan_image *other);
#define pass_after_transfers(...) xgpu_vk_pass_after_transfers(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_recording_begin(void);
#define recording_begin(...) xgpu_vk_recording_begin(__VA_ARGS__)
XGPU_VK_HIDDEN VkCommandBuffer xgpu_vk_early_commands_begun(void);
#define early_commands_begun(...) xgpu_vk_early_commands_begun(__VA_ARGS__)
XGPU_VK_HIDDEN VkCommandBuffer xgpu_vk_early_commands(void);
#define early_commands(...) xgpu_vk_early_commands(__VA_ARGS__)
XGPU_VK_HIDDEN VkCommandBuffer xgpu_vk_secondary_begin(const VkCommandBufferInheritanceRenderingInfo *rendering);
#define secondary_begin(...) xgpu_vk_secondary_begin(__VA_ARGS__)
XGPU_VK_HIDDEN struct segment *xgpu_vk_segment_add(void);
#define segment_add(...) xgpu_vk_segment_add(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_image_first_use(struct xgpu_vulkan_image *image, int cleared, const char *use);
#define image_first_use(...) xgpu_vk_image_first_use(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_image_use(struct xgpu_vulkan_image *image);
#define image_use(...) xgpu_vk_image_use(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_image_written(struct xgpu_vulkan_image *image);
#define image_written(...) xgpu_vk_image_written(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_attachment_use(uint32_t segment, int slot, struct xgpu_vulkan_image *image, int aspects, int cleared);
#define attachment_use(...) xgpu_vk_attachment_use(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_aside_break(void);
#define aside_break(...) xgpu_vk_aside_break(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_aside_image_written(struct xgpu_vulkan_image *image);
#define aside_image_written(...) xgpu_vk_aside_image_written(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_aside_pass(uint32_t index, struct segment *segment);
#define aside_pass(...) xgpu_vk_aside_pass(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_barrier(VkCommandBuffer commands);
#define pass_barrier(...) xgpu_vk_pass_barrier(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_direct_outside_mark(void);
#define direct_outside_mark(...) xgpu_vk_direct_outside_mark(__VA_ARGS__)
XGPU_VK_HIDDEN VkCommandBuffer xgpu_vk_main_commands_from(const char *caller);
#define main_commands_from(...) xgpu_vk_main_commands_from(__VA_ARGS__)
#ifdef VK_NV_low_latency2
XGPU_VK_HIDDEN void xgpu_vk_reflex_marker(VkSwapchainKHR swapchain, uint64_t id, VkLatencyMarkerNV which);
#define reflex_marker(...) xgpu_vk_reflex_marker(__VA_ARGS__)
#endif
#ifdef VK_NV_low_latency2
XGPU_VK_HIDDEN void xgpu_vk_reflex_guest_sim_end(uint64_t frame_id);
#define reflex_guest_sim_end xgpu_vk_reflex_guest_sim_end
#endif
#ifdef VK_NV_low_latency2
XGPU_VK_HIDDEN void xgpu_vk_reflex_guest_sleep(uint64_t next_frame_id, int do_sleep);
#define reflex_guest_sleep xgpu_vk_reflex_guest_sleep
#endif
XGPU_VK_HIDDEN void xgpu_vk_reflex_swapchain_set(VkSwapchainKHR swapchain);
#define reflex_swapchain_set(...) xgpu_vk_reflex_swapchain_set(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_reflex_mode_update(int force);
#define reflex_mode_update(...) xgpu_vk_reflex_mode_update(__VA_ARGS__)
XGPU_VK_HIDDEN uint64_t xgpu_vk_submit(VkSemaphore wait_semaphore, VkSemaphore signal_semaphore);
#define submit(...) xgpu_vk_submit(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_ring_reclaim(void);
#define ring_reclaim(...) xgpu_vk_ring_reclaim(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_async_compute_destroy(void);
#define async_compute_destroy(...) xgpu_vk_async_compute_destroy(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_memory_type(uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags avoided);
#define memory_type(...) xgpu_vk_memory_type(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_memory_for(const VkMemoryRequirements *requirements, struct allocation *allocation);
#define memory_for(...) xgpu_vk_memory_for(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_memory_release(struct allocation *allocation);
#define memory_release(...) xgpu_vk_memory_release(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_async_compute_active(void);
#define async_compute_active(...) xgpu_vk_async_compute_active(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, VkBuffer *buffer, struct allocation *memory, void **mapped, VkMemoryPropertyFlags *out_flags);
#define buffer_make(...) xgpu_vk_buffer_make(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_stream_ring_destroy(void);
#define stream_ring_destroy(...) xgpu_vk_stream_ring_destroy(__VA_ARGS__)
XGPU_VK_HIDDEN VkFormat xgpu_vk_vulkan_format(uint8_t format);
#define vulkan_format(...) xgpu_vk_vulkan_format(__VA_ARGS__)
XGPU_VK_HIDDEN VkImageView xgpu_vk_view_make(const struct xgpu_vulkan_image *image, VkImageViewType type, uint32_t first_layer, uint32_t layers, int sampled);
#define view_make(...) xgpu_vk_view_make(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_image_transfer_done(VkCommandBuffer commands, struct xgpu_vulkan_image *written, struct xgpu_vulkan_image *read);
#define image_transfer_done(...) xgpu_vk_image_transfer_done(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_image_read_done(VkCommandBuffer commands, struct xgpu_vulkan_image *read);
#define image_read_done(...) xgpu_vk_image_read_done(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_readback(struct xgpu_vulkan_image *image, uint32_t layer, VkDeviceSize size);
#define readback(...) xgpu_vk_readback(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_readbacks_stop(void);
#define readbacks_stop(...) xgpu_vk_readbacks_stop(__VA_ARGS__)
XGPU_VK_HIDDEN uint64_t xgpu_vk_bytes_hash64(const void *data, size_t size);
#define bytes_hash64(...) xgpu_vk_bytes_hash64(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_cache_rdlock(void);
#define pipeline_cache_rdlock(...) xgpu_vk_pipeline_cache_rdlock(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_cache_rdunlock(void);
#define pipeline_cache_rdunlock(...) xgpu_vk_pipeline_cache_rdunlock(__VA_ARGS__)
XGPU_VK_HIDDEN uint8_t xgpu_vk_pipeline_layout_kind_of(VkPipeline pipeline);
#define pipeline_layout_kind_of(...) xgpu_vk_pipeline_layout_kind_of(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_compiler_stop(void);
#define pipeline_compiler_stop(...) xgpu_vk_pipeline_compiler_stop(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_stats_enable(void);
#define pipeline_stats_enable(...) xgpu_vk_pipeline_stats_enable(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_stats_load(void);
#define pipeline_stats_load(...) xgpu_vk_pipeline_stats_load(__VA_ARGS__)
XGPU_VK_HIDDEN uint32_t xgpu_vk_pipeline_cache_schema_hash(void);
#define pipeline_cache_schema_hash(...) xgpu_vk_pipeline_cache_schema_hash(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_cache_make(const char *path);
#define pipeline_cache_make(...) xgpu_vk_pipeline_cache_make(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pipeline_cache_save_stop(void);
#define pipeline_cache_save_stop(...) xgpu_vk_pipeline_cache_save_stop(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_gpl_destroy(void);
#define gpl_destroy(...) xgpu_vk_gpl_destroy(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_queries_publish(uint64_t last, int wait);
#define queries_publish(...) xgpu_vk_queries_publish(__VA_ARGS__)
XGPU_VK_HIDDEN VkImageView xgpu_vk_attachment_view(struct xgpu_vulkan_image *image, uint32_t layer, uint32_t views);
#define attachment_view(...) xgpu_vk_attachment_view(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_pass_end_from(const char *caller);
#define pass_end_from(...) xgpu_vk_pass_end_from(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_resolve_light_prepare(const struct xgpu_vulkan_image *multisampled);
#define resolve_light_prepare(...) xgpu_vk_resolve_light_prepare(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_resolve_in_light(struct xgpu_vulkan_image *multisampled);
#define resolve_in_light(...) xgpu_vk_resolve_in_light(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_pt_cubes_stand_in_make(void);
#define pt_cubes_stand_in_make(...) xgpu_vk_pt_cubes_stand_in_make(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_rt_bounce_stand_in_make(void);
#define rt_bounce_stand_in_make(...) xgpu_vk_rt_bounce_stand_in_make(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_lt_table_stand_in_make(void);
#define lt_table_stand_in_make(...) xgpu_vk_lt_table_stand_in_make(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_light_shadows_stand_in_make(void);
#define light_shadows_stand_in_make(...) xgpu_vk_light_shadows_stand_in_make(__VA_ARGS__)
XGPU_VK_HIDDEN float xgpu_vk_window_headroom(void);
#define window_headroom(...) xgpu_vk_window_headroom(__VA_ARGS__)
XGPU_VK_HIDDEN uint64_t xgpu_vk_present(struct xgpu_vulkan_image *image, int frame, int how);
#define present(...) xgpu_vk_present(__VA_ARGS__)
XGPU_VK_HIDDEN void xgpu_vk_loading_gpu_images_free(void);
#define loading_gpu_images_free(...) xgpu_vk_loading_gpu_images_free(__VA_ARGS__)
XGPU_VK_HIDDEN int xgpu_vk_format_has(VkFormat format, int buffer, VkFormatFeatureFlags features);
#define format_has(...) xgpu_vk_format_has(__VA_ARGS__)
XGPU_VK_HIDDEN uint32_t xgpu_vk_schema_hash_u32(uint32_t h, uint32_t v);
#define schema_hash_u32(...) xgpu_vk_schema_hash_u32(__VA_ARGS__)

#ifndef XGPU_VULKAN_ASYNC_STAGE_PREPASS
#define XGPU_VULKAN_ASYNC_STAGE_PREPASS 0
#define XGPU_VULKAN_ASYNC_STAGE_POST 1
#define XGPU_VULKAN_ASYNC_STAGES 2
#define XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX 8

typedef void (*xgpu_vulkan_async_record_fn)(VkCommandBuffer acmd, void *ctx);
typedef void (*xgpu_vulkan_async_finish_fn)(uint64_t async_serial, void *ctx);
#endif

int xgpu_vulkan_async_sched_enabled(void);
uint64_t xgpu_vulkan_async_completed(void);
int xgpu_vulkan_async_queue_families(uint32_t *out_gfx, uint32_t *out_async);
int xgpu_vulkan_async_stage_arm(int stage);
int xgpu_vulkan_async_stage_armed(int stage);
uint64_t xgpu_vulkan_async_stage_in_flight(int stage);
int xgpu_vulkan_async_stage_add_job(int stage, const char *name,
	xgpu_vulkan_async_record_fn record_fn, xgpu_vulkan_async_record_fn release_fn,
	xgpu_vulkan_async_finish_fn finish_fn, xgpu_vulkan_async_finish_fn acquire_fn, void *ctx);
uint64_t xgpu_vulkan_async_stage_kick(int stage, VkPipelineStageFlags async_wait_stages);
void xgpu_vulkan_async_stage_wait(int stage, VkPipelineStageFlags dst_stage, int flush_overlapped_gfx);
void xgpu_vulkan_async_stage_cancel(int stage);

/* Minimum mip-0 alpha [0..255] of a stream texture stage (255 for alpha-less
 * Xbox formats or fully-opaque mip-0; -1 if unknown/3D/cubemap/unreadable).
 * Cached inside the texture subsystem so RT BLAS/OMM never probe Xbox headers. */
int xgpu_vulkan_texture_stage_min_alpha(const struct xgpu_stream_texture_stage *stage);

#define pass_end() xgpu_vk_pass_end_from(__func__)
#define main_commands() xgpu_vk_main_commands_from(__func__)

#endif /* XGPU_VULKAN_INTERNAL_H */

#if !defined(XGPU_VULKAN_RAW_VKCMD) && !defined(XGPU_VULKAN_SOFT_MACROS)
#define XGPU_VULKAN_SOFT_MACROS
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
#endif
