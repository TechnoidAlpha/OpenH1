/*
XGPU_VULKAN_RESOURCES.C

Device memory allocator and suballocation blocks, upload ring and zero-copy
guest stream ring, images and own-memory allocations, async readbacks,
buffers and spare renaming, and sampler cache.
*/

#include "xgpu_vulkan_internal.h"

/* ---------- memory */

XGPU_VK_HIDDEN int memory_type(uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags avoided)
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
XGPU_VK_HIDDEN int memory_for(const VkMemoryRequirements *requirements, struct allocation *allocation)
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

XGPU_VK_HIDDEN void memory_release(struct allocation *allocation)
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

XGPU_VK_HIDDEN int async_compute_active(void)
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

/* memory type index for zero-copy direct-mapped dynamic buffers
(DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT, integrated UMA >= 256 MiB or
discrete ReBAR >= 1 GiB) compatible with bits and within VK_EXT_memory_budget;
-1 if unavailable, disabled, or past budget */
static int direct_upload_type_for(uint32_t bits, VkDeviceSize bytes)
{
	int type = vk.direct_upload_type;

	if (type < 0 || !(bits & (1u << (uint32_t)type)))
		return -1;
	if (vk.memory_budget && bytes > 0 && vkGetPhysicalDeviceMemoryProperties2)
	{
		VkPhysicalDeviceMemoryBudgetPropertiesEXT budget;
		VkPhysicalDeviceMemoryProperties2 properties;
		uint32_t heap = vk.memory_properties.memoryTypes[type].heapIndex;

		memset(&budget, 0, sizeof(budget));
		budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
		memset(&properties, 0, sizeof(properties));
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
		properties.pNext = &budget;
		vkGetPhysicalDeviceMemoryProperties2(vk.physical, &properties);
		if (budget.heapUsage[heap] >= budget.heapBudget[heap] ||
			bytes > budget.heapBudget[heap] - budget.heapUsage[heap])
			return -1;
	}
	return type;
}

int xgpu_vulkan_direct_upload_type(VkDeviceSize bytes)
{
	return direct_upload_type_for(~0u, bytes);
}

XGPU_VK_HIDDEN int buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, VkBuffer *buffer,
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
	memset(memory, 0, sizeof(*memory));
	/* Zero-copy direct-mapped dynamic buffer: must land in vk.direct_upload_type
	   (DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT) within heap budget; on any
	   failure clean up WITHOUT calling xgpu_vulkan_fail() so the caller falls back
	   transparently to DEVICE_LOCAL + staging. */
	if (host == BUFFER_DYNAMIC_DIRECT)
	{
		VkMemoryAllocateInfo allocate;

		type = direct_upload_type_for(requirements.memoryTypeBits, requirements.size);
		if (type < 0 || !mapped)
		{
			vkDestroyBuffer(vk.device, *buffer, NULL);
			*buffer = VK_NULL_HANDLE;
			return 0;
		}
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocate.allocationSize = requirements.size;
		allocate.memoryTypeIndex = (uint32_t)type;
		if (vkAllocateMemory(vk.device, &allocate, NULL, &memory->memory) != VK_SUCCESS)
		{
			memory->memory = VK_NULL_HANDLE;
			vkDestroyBuffer(vk.device, *buffer, NULL);
			*buffer = VK_NULL_HANDLE;
			return 0;
		}
		memory->size = requirements.size;
		if (vkBindBufferMemory(vk.device, *buffer, memory->memory, 0) != VK_SUCCESS ||
			vkMapMemory(vk.device, memory->memory, 0, VK_WHOLE_SIZE, 0, mapped) != VK_SUCCESS)
		{
			vkDestroyBuffer(vk.device, *buffer, NULL);
			memory_release(memory);
			*buffer = VK_NULL_HANDLE;
			*mapped = NULL;
			return 0;
		}
		if (out_flags && (uint32_t)type < vk.memory_properties.memoryTypeCount)
			*out_flags = vk.memory_properties.memoryTypes[type].propertyFlags;
		return 1;
	}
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

XGPU_VK_HIDDEN void stream_ring_destroy(void)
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


/* ---------- images */

XGPU_VK_HIDDEN VkFormat vulkan_format(uint8_t format)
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
	case XGPU_VULKAN_FORMAT_RG16F: return VK_FORMAT_R16G16_SFLOAT;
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
	case XGPU_VULKAN_FORMAT_BC7: return VK_FORMAT_BC7_UNORM_BLOCK;
	default: return VK_FORMAT_UNDEFINED;
	}
}

static int format_blocks(uint8_t format)
{
	return format == XGPU_VULKAN_FORMAT_DXT1 || format == XGPU_VULKAN_FORMAT_DXT3 || format == XGPU_VULKAN_FORMAT_DXT5 ||
		format == XGPU_VULKAN_FORMAT_ASTC || format == XGPU_VULKAN_FORMAT_BC7;
}

static VkComponentSwizzle swizzle_of(uint32_t source)
{
	static const VkComponentSwizzle components[4] =
	{
		VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A,
	};

	return components[source & 3];
}


XGPU_VK_HIDDEN VkImageView view_make(const struct xgpu_vulkan_image *image, VkImageViewType type, uint32_t first_layer,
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


static int image_fill_create_info(const struct xgpu_vulkan_image_description *description, int aliased,
	VkFormat *format_out, VkImageAspectFlags *aspect_out, uint32_t *layers_out, int *transient_out,
	int *interlocked_out, uint32_t queue_families[2], VkImageCreateInfo *info)
{
	VkFormat format = vulkan_format(description->format);
	VkImageAspectFlags aspect = description->format == XGPU_VULKAN_FORMAT_D24S8 ?
		VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	uint32_t layers = 1;
	uint32_t levels = description->levels ? description->levels : 1;
	int interlocked, transient;

	/* (a stencil alone, or the depth's format's where the device has none) */
	if (description->format == XGPU_VULKAN_FORMAT_S8)
		aspect = format == VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT :
			VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	memset(info, 0, sizeof(*info));
	info->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info->imageType = description->type == XGPU_VULKAN_IMAGE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
	info->format = format;
	info->extent.width = description->width ? description->width : 1;
	info->extent.height = description->height ? description->height : 1;
	info->extent.depth = description->type == XGPU_VULKAN_IMAGE_3D ? description->depth_or_layers : 1;
	if (description->type == XGPU_VULKAN_IMAGE_CUBE)
	{
		layers = 6;
		info->flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	}
	else if (description->type == XGPU_VULKAN_IMAGE_2D_ARRAY)
	{
		layers = description->depth_or_layers ? description->depth_or_layers : 1;
	}
	if (aliased)
		info->flags |= VK_IMAGE_CREATE_ALIAS_BIT;
	info->mipLevels = levels;
	info->arrayLayers = layers;
	info->samples = description->samples > 1 ? (VkSampleCountFlagBits)description->samples : VK_SAMPLE_COUNT_1_BIT;
	info->tiling = VK_IMAGE_TILING_OPTIMAL;
	info->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if (description->samples <= 1)
		info->usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
	if (description->usage & XGPU_VULKAN_USAGE_TARGET)
		info->usage |= aspect & DEPTH_STENCIL_ASPECTS ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if ((description->usage & XGPU_VULKAN_USAGE_INPUT) && vk.capabilities.color_read)
		info->usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
	/* (and written by the interlocked draws as a storage image: only render targets
	   with USAGE_INPUT can bind XGPU_VULKAN_BINDING_STORE in input_set()) */
	interlocked = (description->usage & XGPU_VULKAN_USAGE_INPUT) &&
		(description->usage & XGPU_VULKAN_USAGE_TARGET) &&
		vk.capabilities.pixel_interlock &&
		info->format == VK_FORMAT_R16G16B16A16_SFLOAT;
	if (interlocked)
		info->usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	/* (or by compute kernels, on every device: lt2's) */
	if ((description->usage & XGPU_VULKAN_USAGE_COMPUTE) && format_has(info->format, 0,
		VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
		info->usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	/* (with discards, where the device has lazily allocated memory: a
	multisampled target is an attachment alone, transient; never aliased) */
	transient = !aliased && vk.transient && description->samples > 1 &&
		(description->usage & XGPU_VULKAN_USAGE_TARGET) &&
		!(info->usage & VK_IMAGE_USAGE_STORAGE_BIT);
	if (transient)
		info->usage = (info->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)) | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
	info->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (async_compute_active() && vk.async_images_concurrent && vk.async_image_hint && !transient &&
		(info->usage & (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)))
	{
		queue_families[0] = vk.queue_family;
		queue_families[1] = vk.async_family;
		info->sharingMode = VK_SHARING_MODE_CONCURRENT;
		info->queueFamilyIndexCount = 2;
		info->pQueueFamilyIndices = queue_families;
	}
	info->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (format_out)
		*format_out = format;
	if (aspect_out)
		*aspect_out = aspect;
	if (layers_out)
		*layers_out = layers;
	if (transient_out)
		*transient_out = transient;
	if (interlocked_out)
		*interlocked_out = interlocked;
	return format != VK_FORMAT_UNDEFINED;
}

static void image_query_requirements(VkImage vk_image, VkMemoryRequirements *requirements,
	int *requires_dedicated, int *prefers_dedicated)
{
	if (requires_dedicated)
		*requires_dedicated = 0;
	if (prefers_dedicated)
		*prefers_dedicated = 0;
	if (vkGetImageMemoryRequirements2_fn)
	{
		VkImageMemoryRequirementsInfo2 req_info;
		VkMemoryRequirements2 req2;
		VkMemoryDedicatedRequirements ded_req;

		memset(&req_info, 0, sizeof(req_info));
		req_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
		req_info.image = vk_image;
		memset(&ded_req, 0, sizeof(ded_req));
		ded_req.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
		memset(&req2, 0, sizeof(req2));
		req2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
		req2.pNext = &ded_req;
		vkGetImageMemoryRequirements2_fn(vk.device, &req_info, &req2);
		*requirements = req2.memoryRequirements;
		if (requires_dedicated)
			*requires_dedicated = ded_req.requiresDedicatedAllocation != VK_FALSE;
		if (prefers_dedicated)
			*prefers_dedicated = ded_req.prefersDedicatedAllocation != VK_FALSE;
	}
	else
		vkGetImageMemoryRequirements(vk.device, vk_image, requirements);
}

struct xgpu_vulkan_image *xgpu_vulkan_image_create(const struct xgpu_vulkan_image_description *description)
{
	struct xgpu_vulkan_image *image = calloc(1, sizeof(*image));
	VkImageCreateInfo info;
	VkImageCompressionControlEXT uncompressed;
	VkMemoryRequirements requirements;
	uint32_t queue_families[2];
	uint32_t layers = 1;
	int interlocked = 0, transient = 0;

	if (!image)
		return NULL;
	image->number = ++vk.image_number;
	image->content = ++vk.image_contents;
	image->description = *description;
	if (!image->description.levels)
		image->description.levels = 1;
	(void)image_fill_create_info(description, 0, &image->format, &image->aspect, &layers, &transient,
		&interlocked, queue_families, &info);
	image->transient = (uint8_t)transient;
	/* (a target the interlocked draws write as a storage image while the
	pass draws into it, uncompressed where the device can say so: RADV's
	DCC left specks of other colours where it was compressed, on an RDNA
	3.5 GPU, Mesa 26.2; multiview layers > 1 never interlock per
	xgpu_vulkan_stream_state.c:interlocked(), so keep hardware DCC enabled) */
	memset(&uncompressed, 0, sizeof(uncompressed));
	uncompressed.sType = VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT;
	uncompressed.flags = VK_IMAGE_COMPRESSION_DISABLED_EXT;
	if (interlocked && layers <= 1 && vk.compression_control)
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
		int req_dedicated = 0, pref_dedicated = 0;

		image_query_requirements(image->image, &requirements, &req_dedicated, &pref_dedicated);
		if (req_dedicated || (pref_dedicated && (description->usage & XGPU_VULKAN_USAGE_TARGET)))
			want_dedicated = 1;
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

int xgpu_vulkan_image_query_alias_reqs(const struct xgpu_vulkan_image_description *description,
	uint64_t *size_out, uint64_t *align_out, uint32_t *type_bits_out, int *requires_dedicated_out)
{
	VkImageCreateInfo info;
	VkImage probe = VK_NULL_HANDLE;
	VkMemoryRequirements requirements;
	uint32_t queue_families[2];
	int req_dedicated = 0;

	if (!description || !vk.device || !vkCreateImage || !vkDestroyImage)
		return 0;
	if (!image_fill_create_info(description, 1, NULL, NULL, NULL, NULL, NULL, queue_families, &info))
		return 0;
	if (vkCreateImage(vk.device, &info, NULL, &probe) != VK_SUCCESS)
		return 0;
	image_query_requirements(probe, &requirements, &req_dedicated, NULL);
	vkDestroyImage(vk.device, probe, NULL);
	if (size_out)
		*size_out = (uint64_t)requirements.size;
	if (align_out)
		*align_out = (uint64_t)(requirements.alignment ? requirements.alignment : 1u);
	if (type_bits_out)
		*type_bits_out = requirements.memoryTypeBits;
	if (requires_dedicated_out)
		*requires_dedicated_out = req_dedicated;
	return 1;
}

struct xgpu_vulkan_alias_heap *xgpu_vulkan_alias_heap_create(uint64_t bytes, uint32_t memory_type_bits)
{
	struct xgpu_vulkan_alias_heap *heap;
	VkMemoryAllocateInfo info;
	int type;

	if (!vk.device || !bytes || !memory_type_bits || !vkAllocateMemory)
		return NULL;
	type = memory_type(memory_type_bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
	if (type < 0)
		return NULL;
	heap = calloc(1, sizeof(*heap));
	if (!heap)
		return NULL;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	info.allocationSize = (VkDeviceSize)bytes;
	info.memoryTypeIndex = (uint32_t)type;
	if (vkAllocateMemory(vk.device, &info, NULL, &heap->memory) != VK_SUCCESS)
	{
		free(heap);
		return NULL;
	}
	heap->size = bytes;
	heap->memory_type_index = (uint32_t)type;
	return heap;
}

void xgpu_vulkan_alias_heap_destroy(struct xgpu_vulkan_alias_heap *heap)
{
	if (!heap)
		return;
	if (heap->memory != VK_NULL_HANDLE && vk.device)
	{
		struct garbage item;

		/* Defer vkFreeMemory until both graphics and async compute timelines
		pass the current submission serial; _garbage_image with VK_NULL_HANDLE
		calls vkDestroyImage(dev, NULL, NULL) (spec no-op) then memory_release(). */
		memset(&item, 0, sizeof(item));
		item.kind = _garbage_image;
		item.serial = vk.serial;
		item.image = VK_NULL_HANDLE;
		item.memory.memory = heap->memory;
		item.memory.size = (VkDeviceSize)heap->size;
		garbage_add(&item);
	}
	free(heap);
}

struct xgpu_vulkan_image *xgpu_vulkan_image_create_aliased(const struct xgpu_vulkan_image_description *description,
	struct xgpu_vulkan_alias_heap *heap, uint64_t offset)
{
	struct xgpu_vulkan_image *image;
	VkImageCreateInfo info;
	VkMemoryRequirements requirements;
	uint32_t queue_families[2];
	uint32_t layers = 1;
	int req_dedicated = 0;

	if (!description || !heap || heap->memory == VK_NULL_HANDLE || !vk.device || !vkCreateImage || !vkBindImageMemory)
		return NULL;
	image = calloc(1, sizeof(*image));
	if (!image)
		return NULL;
	image->number = ++vk.image_number;
	image->content = ++vk.image_contents;
	image->description = *description;
	if (!image->description.levels)
		image->description.levels = 1;
	if (!image_fill_create_info(description, 1, &image->format, &image->aspect, &layers, NULL, NULL,
		queue_families, &info))
	{
		free(image);
		return NULL;
	}
	if (vkCreateImage(vk.device, &info, NULL, &image->image) != VK_SUCCESS)
	{
		free(image);
		return NULL;
	}
	image->storage = (info.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
	image_query_requirements(image->image, &requirements, &req_dedicated, NULL);
	if (req_dedicated ||
		!(requirements.memoryTypeBits & (1u << heap->memory_type_index)) ||
		(requirements.alignment && (offset % (uint64_t)requirements.alignment) != 0) ||
		offset > heap->size ||
		(uint64_t)requirements.size > heap->size - offset)
	{
		host_logf(HOST_LOG_WARN, "vulkan: aliased %ux%u image (fmt %u) failed placement check "
			"(req_ded=%d, type_bits=0x%x, heap_type=%u, off=%llu, align=%llu, size=%llu, heap=%llu)",
			description->width, description->height, (unsigned)description->format, req_dedicated,
			requirements.memoryTypeBits, heap->memory_type_index, (unsigned long long)offset,
			(unsigned long long)requirements.alignment, (unsigned long long)requirements.size,
			(unsigned long long)heap->size);
		vkDestroyImage(vk.device, image->image, NULL);
		free(image);
		return NULL;
	}
	if (vkBindImageMemory(vk.device, image->image, heap->memory, (VkDeviceSize)offset) != VK_SUCCESS)
	{
		vkDestroyImage(vk.device, image->image, NULL);
		free(image);
		return NULL;
	}
	image->memory.block = NULL;
	image->memory.memory = heap->memory;
	image->memory.offset = (VkDeviceSize)offset;
	image->memory.size = requirements.size;
	image->aliased = 1;
	if (description->samples <= 1)
	{
		VkImageViewType type = description->type == XGPU_VULKAN_IMAGE_3D ? VK_IMAGE_VIEW_TYPE_3D :
			description->type == XGPU_VULKAN_IMAGE_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE :
			description->type == XGPU_VULKAN_IMAGE_2D_ARRAY ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;

		image->sampled = view_make(image, type, 0, layers, 1);
		if (!image->sampled)
		{
			vkDestroyImage(vk.device, image->image, NULL);
			free(image);
			return NULL;
		}
	}
	/* CRITICAL: Do NOT issue an early_commands() clear here! Multiple aliased images
	share the same physical heap and are transitioned UNDEFINED -> GENERAL via
	xgpu_vulkan_image_alias_acquire() right before their producer phase writes them. */
	return image;
}

int xgpu_vulkan_image_is_aliased(const struct xgpu_vulkan_image *image)
{
	return image && image->aliased;
}

void xgpu_vulkan_image_alias_acquire_batch(VkCommandBuffer cmd,
	struct xgpu_vulkan_image *const *images, uint32_t count)
{
	VkImageMemoryBarrier barriers[16];
	VkPipelineStageFlags src_stage, dst_stage;
	uint32_t i, batch = 0;

	if (!cmd || !images || !count || !vkCmdPipelineBarrier)
		return;
	src_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dst_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
#ifdef VK_KHR_ray_tracing_pipeline
	if (vk.capabilities.ray_tracing_ser)
	{
		src_stage |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
		dst_stage |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
	}
#endif
	for (i = 0; i < count; i++)
	{
		struct xgpu_vulkan_image *img = images[i];

		if (!img || !img->aliased || img->image == VK_NULL_HANDLE)
			continue;
		memset(&barriers[batch], 0, sizeof(barriers[batch]));
		barriers[batch].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barriers[batch].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		barriers[batch].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
			VK_ACCESS_TRANSFER_WRITE_BIT;
		barriers[batch].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barriers[batch].newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barriers[batch].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[batch].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[batch].image = img->image;
		barriers[batch].subresourceRange.aspectMask = img->aspect;
		barriers[batch].subresourceRange.baseMipLevel = 0;
		barriers[batch].subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
		barriers[batch].subresourceRange.baseArrayLayer = 0;
		barriers[batch].subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
		batch++;
		if (batch == 16)
		{
			vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, batch, barriers);
			batch = 0;
		}
	}
	if (batch)
		vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, batch, barriers);
}

void xgpu_vulkan_image_alias_acquire(VkCommandBuffer cmd, struct xgpu_vulkan_image *image)
{
	if (!image)
		return;
	xgpu_vulkan_image_alias_acquire_batch(cmd, &image, 1);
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
	if (!image->aliased)
		item.memory = image->memory;
	else
		memset(&item.memory, 0, sizeof(item.memory));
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
XGPU_VK_HIDDEN void image_transfer_done(VkCommandBuffer commands, struct xgpu_vulkan_image *written, struct xgpu_vulkan_image *read)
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
XGPU_VK_HIDDEN void image_read_done(VkCommandBuffer commands, struct xgpu_vulkan_image *read)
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
	device->max_compute_wg_x = vk.properties.limits.maxComputeWorkGroupCount[0];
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
XGPU_VK_HIDDEN int readback(struct xgpu_vulkan_image *image, uint32_t layer, VkDeviceSize size)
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
	case XGPU_VULKAN_FORMAT_RG16F:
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
		VkResult result = vk_wait_semaphores_raw()(vk.device, &info,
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
XGPU_VK_HIDDEN void readbacks_stop(void)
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
	uint64_t max_async = 0;
	uint32_t s;

	if (!buffer)
		return;
	if (vk.pt_cubes == buffer)
	{
		vk.pt_cubes = NULL;
		xgpu_vulkan_world_ao_touch();
	}
	xgpu_vulkan_lt2_cache_forget();
	if (buffer->direct_dynamic)
	{
		for (s = 0; s < buffer->dynamic_slots; s++)
		{
			if (buffer->dynamic_slot_async[s] > max_async)
				max_async = buffer->dynamic_slot_async[s];
		}
	}
	/* (freed once the GPU has passed the submission being recorded: every
	one that named it is that one or before; a renamed buffer's earlier
	ones are its spares', let go of as spares are) */
	memset(&item, 0, sizeof(item));
	item.kind = _garbage_buffer;
	item.serial = vk.serial;
	item.async_serial = max_async;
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

/* (small dynamic buffers in direct UMA / ReBAR memory where available,
falling back cleanly to BUFFER_MIRROR or BUFFER_HOST otherwise) */
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_bar_dynamic(uint32_t size)
{
	if (vk.direct_upload_type >= 0)
	{
		struct xgpu_vulkan_buffer *buffer = buffer_create(size, BUFFER_DYNAMIC_DIRECT);

		if (buffer)
			return buffer;
	}
	return buffer_create(size, vk.bar_type >= 0 && (vk.bar_uploads & BAR_MIRROR) ? BUFFER_MIRROR : BUFFER_HOST);
}

/* ---------- XGPU_VULKAN_BUFFER_DYNAMIC_DIRECT */

static void direct_stats_record(uint32_t bytes, int avoided_staging)
{
	vk.direct_uploads++;
	vk.direct_upload_bytes += bytes;
	if (avoided_staging)
	{
		vk.direct_staging_avoided++;
		vk.direct_staging_avoided_bytes += bytes;
	}
	if (vk.direct_stats_env && vk.frame >= vk.direct_stats_frame + 600u)
	{
		vk.direct_stats_frame = vk.frame;
		host_logf(HOST_LOG_INFO, "vulkan: direct dynamic buffers: direct uploads: %llu (%.2f MB), "
			"staging copies avoided: %llu (%.2f MB)",
			(unsigned long long)vk.direct_uploads, (double)vk.direct_upload_bytes / (1024.0 * 1024.0),
			(unsigned long long)vk.direct_staging_avoided,
			(double)vk.direct_staging_avoided_bytes / (1024.0 * 1024.0));
	}
}

static uint32_t dynamic_stride_for(uint32_t size)
{
	VkDeviceSize align = 256u;
	VkDeviceSize ubo_align = vk.properties.limits.minUniformBufferOffsetAlignment;
	VkDeviceSize ssbo_align = vk.properties.limits.minStorageBufferOffsetAlignment;
	VkDeviceSize stride;

	if (ubo_align > align)
		align = ubo_align;
	if (ssbo_align > align)
		align = ssbo_align;
	stride = ((VkDeviceSize)size + align - 1u) & ~(align - 1u);
	if (!stride || stride > (VkDeviceSize)UINT32_MAX)
		return 0;
	return (uint32_t)stride;
}

static uint64_t async_completed_poll(void)
{
	uint64_t value = vk.async_completed;

	if (vk.async_queue && vk.async_timeline && vk.async_serial > vk.async_completed &&
		vkGetSemaphoreCounterValue &&
		vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS &&
		value > vk.async_completed)
		vk.async_completed = value;
	return vk.async_completed;
}

static void async_wait_serial(uint64_t target)
{
	VkSemaphoreWaitInfo info;

	if (!target || target <= async_completed_poll() || !vk.async_timeline || !vkWaitSemaphores)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &vk.async_timeline;
	info.pValues = &target;
	(void)check(vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS), "vkWaitSemaphores(async-direct)");
	(void)async_completed_poll();
}

static int dynamic_slot_free(const struct xgpu_vulkan_buffer *buffer, uint32_t slot,
	uint64_t serial, uint64_t done, uint64_t async_done)
{
	uint64_t used = buffer->dynamic_slot_used[slot];
	uint64_t async_used = buffer->dynamic_slot_async[slot];

	if (buffer->dynamic_slot_pinned[slot])
		return 0;
	if (used && (used >= serial || used > done))
		return 0;
	if (async_used && async_used > async_done)
		return 0;
	return 1;
}

static uint32_t dynamic_slot_acquire(struct xgpu_vulkan_buffer *buffer, int reuse_open)
{
	uint32_t slots = buffer->dynamic_slots;
	uint64_t serial = vk.serial;
	uint64_t done = vk.completed;
	uint64_t async_done = vk.async_completed;
	uint32_t s;
	int best = -1;

	/* Multi-region writes in the same frame before GPU binds the slot share the open slot. */
	if (reuse_open && buffer->dynamic_open &&
		dynamic_slot_free(buffer, buffer->dynamic_active, serial, done, async_done))
		return buffer->dynamic_active;

	/* Pass 1: fast check against cached timeline counters (zero driver calls). */
	for (s = 0; s < slots; s++)
	{
		if (dynamic_slot_free(buffer, s, serial, done, async_done))
		{
			buffer->dynamic_active = (uint8_t)s;
			buffer->dynamic_open = 1;
			return s;
		}
	}

	/* Pass 2: refresh graphics + async timeline counters once and re-check. */
	done = completed_serial();
	async_done = async_completed_poll();
	for (s = 0; s < slots; s++)
	{
		if (dynamic_slot_free(buffer, s, serial, done, async_done))
		{
			buffer->dynamic_active = (uint8_t)s;
			buffer->dynamic_open = 1;
			return s;
		}
	}

	/* Pass 3: wait for the oldest unpinned slot from an earlier submission. */
	for (s = 0; s < slots; s++)
	{
		if (buffer->dynamic_slot_pinned[s])
			continue;
		if (buffer->dynamic_slot_used[s] < serial)
		{
			if (best < 0 || buffer->dynamic_slot_used[s] < buffer->dynamic_slot_used[best] ||
				(buffer->dynamic_slot_used[s] == buffer->dynamic_slot_used[best] &&
				buffer->dynamic_slot_async[s] < buffer->dynamic_slot_async[best]))
				best = (int)s;
		}
	}
	if (best >= 0)
	{
		if (buffer->dynamic_slot_used[best] > done)
			xgpu_vulkan_wait(buffer->dynamic_slot_used[best]);
		if (buffer->dynamic_slot_async[best] > async_completed_poll())
			async_wait_serial(buffer->dynamic_slot_async[best]);
		buffer->dynamic_active = (uint8_t)best;
		buffer->dynamic_open = 1;
		return (uint32_t)best;
	}

	/* Pass 4: every unpinned slot was already bound in the current unsubmitted
	   recording — submit and wait so slots can be safely recycled. */
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	done = completed_serial();
	async_done = async_completed_poll();
	for (s = 0; s < slots; s++)
	{
		if (dynamic_slot_free(buffer, s, vk.serial, done, async_done))
		{
			buffer->dynamic_active = (uint8_t)s;
			buffer->dynamic_open = 1;
			return s;
		}
	}
	if (vk.async_serial > async_done)
		async_wait_serial(vk.async_serial);
	buffer->dynamic_active = 0;
	buffer->dynamic_open = 1;
	return 0;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_dynamic(uint32_t size, VkBufferUsageFlags usage)
{
	struct xgpu_vulkan_buffer *buffer;
	VkMemoryPropertyFlags flags = 0;
	VkBufferUsageFlags effective_usage;
	uint32_t stride, slots;

	if (!size)
		return NULL;
	effective_usage = usage ? usage : (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	effective_usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if ((effective_usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) &&
		vk.properties.limits.maxStorageBufferRange &&
		size > vk.properties.limits.maxStorageBufferRange)
		return NULL;
	buffer = calloc(1, sizeof(*buffer));
	if (!buffer)
		return NULL;

	slots = size <= 4096u ? XGPU_VULKAN_DYNAMIC_SLOTS_MAX : XGPU_VULKAN_DYNAMIC_SLOTS_DEFAULT;
	stride = dynamic_stride_for(size);
	if (vk.direct_upload_type >= 0 && stride &&
		(VkDeviceSize)stride * (VkDeviceSize)slots <= (VkDeviceSize)UINT32_MAX &&
		buffer_make((VkDeviceSize)stride * (VkDeviceSize)slots, effective_usage, BUFFER_DYNAMIC_DIRECT,
			&buffer->buffer, &buffer->memory, &buffer->mapped, &flags))
	{
		buffer->host = BUFFER_DYNAMIC_DIRECT;
		buffer->host_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
		buffer->host_cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
		buffer->usage = effective_usage;
		buffer->size = size;
		buffer->direct_dynamic = 1;
		buffer->dynamic_slots = (uint8_t)slots;
		buffer->dynamic_stride = stride;
		buffer->dynamic_active = 0;
		buffer->dynamic_open = 0;
		/* Sequential write-only zero init (safe on WC ReBAR: zero CPU reads) */
		memset(buffer->mapped, 0, (size_t)stride * (size_t)slots);
		return buffer;
	}

	/* Transparent fallback on non-ReBAR GPUs, HALO_VULKAN_DIRECT_UPLOAD=0, or
	   tight BAR budget: single-slot DEVICE_LOCAL buffer uploaded via staging. */
	if (!buffer_make(size, effective_usage, BUFFER_DEVICE, &buffer->buffer, &buffer->memory,
		&buffer->mapped, &flags))
	{
		free(buffer);
		return NULL;
	}
	buffer->host = BUFFER_DEVICE;
	buffer->host_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	buffer->host_cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
	buffer->usage = effective_usage;
	buffer->size = size;
	buffer->direct_dynamic = 0;
	buffer->dynamic_slots = 1;
	buffer->dynamic_stride = size;
	buffer->dynamic_active = 0;
	buffer->dynamic_open = 0;
	return buffer;
}

int xgpu_vulkan_buffer_is_direct(const struct xgpu_vulkan_buffer *buffer)
{
	return buffer && buffer->direct_dynamic && buffer->mapped != NULL;
}

uint32_t xgpu_vulkan_buffer_offset(const struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer || !buffer->direct_dynamic)
		return 0u;
	return (uint32_t)buffer->dynamic_active * buffer->dynamic_stride;
}

void *xgpu_vulkan_buffer_map_direct(struct xgpu_vulkan_buffer *buffer, uint32_t size, uint32_t *out_offset)
{
	uint32_t slot, offset;

	if (!buffer || !buffer->direct_dynamic || !buffer->mapped || !size || size > buffer->size)
		return NULL;
	slot = dynamic_slot_acquire(buffer, 0);
	offset = slot * buffer->dynamic_stride;
	if (out_offset)
		*out_offset = offset;
	direct_stats_record(size, 1);
	return (unsigned char *)buffer->mapped + offset;
}

int xgpu_vulkan_buffer_dynamic_upload(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data,
	uint32_t size)
{
	if (!size)
		return 1;
	if (!buffer || !data || (uint64_t)offset + size > buffer->size)
		return 0;
	if (buffer->direct_dynamic && buffer->mapped)
	{
		uint32_t slot = dynamic_slot_acquire(buffer, offset > 0 || buffer->dynamic_open);
		size_t dst_off = (size_t)slot * (size_t)buffer->dynamic_stride + (size_t)offset;

		/* Write-only sequential memcpy into persistent-mapped DEVICE_LOCAL | HOST_VISIBLE memory */
		memcpy((unsigned char *)buffer->mapped + dst_off, data, size);
		direct_stats_record(size, 1);
		return 1;
	}
	xgpu_vulkan_buffer_write(buffer, offset, data, size, 0);
	return 1;
}

int xgpu_vulkan_buffer_descriptor(struct xgpu_vulkan_buffer *buffer, VkDescriptorBufferInfo *info)
{
	if (!buffer || !info)
		return 0;
	buffer->used = vk.serial;
	info->buffer = buffer->buffer;
	if (buffer->direct_dynamic)
	{
		uint32_t slot = buffer->dynamic_active;

		buffer->dynamic_slot_used[slot] = vk.serial;
		buffer->dynamic_open = 0;
		info->offset = (VkDeviceSize)slot * (VkDeviceSize)buffer->dynamic_stride;
		info->range = buffer->size;
	}
	else
	{
		info->offset = 0;
		info->range = VK_WHOLE_SIZE;
	}
	return 1;
}

void xgpu_vulkan_buffer_mark_async(struct xgpu_vulkan_buffer *buffer, uint64_t async_serial)
{
	uint32_t slot;

	if (!buffer || !buffer->direct_dynamic || !async_serial)
		return;
	slot = buffer->dynamic_active;
	if (async_serial > buffer->dynamic_slot_async[slot])
		buffer->dynamic_slot_async[slot] = async_serial;
	buffer->dynamic_open = 0;
}

int xgpu_vulkan_buffer_pin_offset(struct xgpu_vulkan_buffer *buffer, VkDeviceSize offset, uint32_t *out_slot)
{
	uint32_t slot;

	if (!buffer || !buffer->direct_dynamic || !buffer->dynamic_stride)
		return 0;
	slot = (uint32_t)(offset / (VkDeviceSize)buffer->dynamic_stride);
	if (slot >= buffer->dynamic_slots)
		return 0;
	if (buffer->dynamic_slot_pinned[slot] < 255u)
		buffer->dynamic_slot_pinned[slot]++;
	buffer->dynamic_open = 0;
	if (out_slot)
		*out_slot = slot;
	return 1;
}

void xgpu_vulkan_buffer_unpin_slot(struct xgpu_vulkan_buffer *buffer, uint32_t slot, uint64_t serial)
{
	if (!buffer || !buffer->direct_dynamic || slot >= buffer->dynamic_slots)
		return;
	if (buffer->dynamic_slot_pinned[slot] > 0)
		buffer->dynamic_slot_pinned[slot]--;
	if (serial > buffer->dynamic_slot_used[slot])
		buffer->dynamic_slot_used[slot] = serial;
	if (vk.async_queue && vk.async_serial > buffer->dynamic_slot_async[slot])
		buffer->dynamic_slot_async[slot] = vk.async_serial;
}

VkBuffer xgpu_vulkan_buffer_handle(struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer)
		return VK_NULL_HANDLE;
	/* (read by the work being recorded: writes into it are ordered after) */
	buffer->used = vk.serial;
	if (buffer->direct_dynamic)
	{
		buffer->dynamic_slot_used[buffer->dynamic_active] = vk.serial;
		buffer->dynamic_open = 0;
	}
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
	if (buffer->direct_dynamic && buffer->mapped)
		return (const unsigned char *)buffer->mapped + (size_t)buffer->dynamic_active * (size_t)buffer->dynamic_stride;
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
		if (vk.async_serial > async_completed_poll())
			return 0;
	}
	return 1;
}

int xgpu_vulkan_buffer_write_direct_idle(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data,
	uint32_t size)
{
	if (!size)
		return 1;
	if (!buffer || !data || (uint64_t)offset + size > buffer->size)
		return 0;
	if (vk.direct_upload_type < 0)
		return 0;
	if (buffer->direct_dynamic)
		return xgpu_vulkan_buffer_dynamic_upload(buffer, offset, data, size);
	if (!buffer_cpu_direct_safe(buffer))
		return 0;
	memcpy((unsigned char *)buffer->mapped + offset, data, size);
	direct_stats_record(size, 1);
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
	if (buffer->direct_dynamic && buffer->mapped)
	{
		uint32_t slot = dynamic_slot_acquire(buffer, buffer->dynamic_open);
		unsigned char *dst = (unsigned char *)buffer->mapped + (size_t)slot * (size_t)buffer->dynamic_stride;
		uint32_t total = 0;

		for (i = 0; i < count; i++)
		{
			if (!regions[i].size)
				continue;
			memcpy(dst + regions[i].offset, regions[i].bytes, regions[i].size);
			total += regions[i].size;
		}
		if (total)
			direct_stats_record(total, 1);
		return 1;
	}
	if (buffer_cpu_direct_safe(buffer))
	{
		uint32_t total = 0;

		for (i = 0; i < count; i++)
		{
			if (!regions[i].size)
				continue;
			memcpy((unsigned char *)buffer->mapped + regions[i].offset, regions[i].bytes, regions[i].size);
			total += regions[i].size;
		}
		if (total && buffer->host == BUFFER_DYNAMIC_DIRECT)
			direct_stats_record(total, 1);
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
	if (buffer->direct_dynamic)
	{
		(void)xgpu_vulkan_buffer_dynamic_upload(buffer, offset, data, size);
		return;
	}
	if (buffer_cpu_direct_safe(buffer))
	{
		memcpy((unsigned char *)buffer->mapped + offset, data, size);
		if (buffer->host == BUFFER_DYNAMIC_DIRECT)
			direct_stats_record(size, 1);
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
		{
			if (buffer->host == BUFFER_DYNAMIC_DIRECT)
				direct_stats_record(size, 1);
			return;
		}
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
XGPU_VK_HIDDEN uint64_t bytes_hash64(const void *data, size_t size)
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

