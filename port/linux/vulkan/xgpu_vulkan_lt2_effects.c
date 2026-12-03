/*
XGPU_VULKAN_LT2_EFFECTS.C

lt2, lane I: the frame's effects as a medium a ray passes through, so that
they show in reflections (xgpu_vulkan_lt2.h's lane I, lt/lt2_effects.glsl).

Where they come from. Every effect the game draws (a particle's or a
particle system's sprites, a weapon's, a glow's, a contrail, lightning) is
one transparent group of a shader_effect's dynamic geometry; the game sends
its quads in the world just before the group's draw (an LT_EFFECTS record:
port/linux/src/lt2_effects_capture.c), and the draw that follows samples the
group's bitmap at its stage 0 (xgpu_vulkan_stream.c hands both here). A
sprite's vertices are in the view's space, which the record has already
left. They are kept by the window's eye (split screen draws each window's
own), and read by the next frame: lt2 lights a window before its
transparents are drawn, and in the world the frame's camera move does not
matter (a quad's turn toward a ray is from the eye it was drawn for).

What lt2 holds of them each frame (the window's set nearest its eye):
- the quads (LT2_BUFFER_OWN_EFFECTS: xgpu_stream.h's struct xgpu_lt_effect,
  each with its texture's tile in its flags' high bits);
- an atlas of their bitmaps (LT2_IMAGE_OWN_EFFECTS, RGBA8, 2048 square: a
  tile of 128 texels a side each, kept by the texture's texels' stamp, the
  least recently used made again: lt/lt2_effects_atlas.comp, its source in
  the slot after);
- their acceleration structure (set 0 binding 8): one bottom level of
  procedural boxes, a quad's each (all it can cover as it turns: a facing
  quad's sphere, an axial one's capsule, a fixed one's corners), built
  each frame for fast building; one top level of it alone, mask 0x80
  (lt2_effects.glsl's LT2_EFFECTS_MASK). Its inputs in a host buffer of a
  few, each taken again once the GPU is done with it.
The lane's row: x the quads (0 none), yzw the eye they were drawn for.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_effects.h"
#include "xgpu_vulkan_textures.h"
#include "host.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* the quads a frame holds (each set's most), the groups, the windows */
#define EFFECTS_MOST 16384u
#define EFFECTS_GROUPS 2048u
#define EFFECTS_SETS 4
/* the atlas: 16 x 16 tiles of 128 texels; at most so many made a frame */
#define EFFECTS_TILE 128u
#define EFFECTS_ACROSS 16u
#define EFFECTS_TILES (EFFECTS_ACROSS * EFFECTS_ACROSS)
#define EFFECTS_TILE_NONE 0xFFFFu
#define EFFECTS_TILES_A_FRAME 16
/* the structures, each with its inputs (boxes, then the instance) and
scratch: one a frame in flight and one more, so a build never waits for the
rays of the frame before */
#define EFFECTS_SLOTS 3
#define EFFECTS_MASK 0x80u
/* a scratch buffer's start (above every device's least alignment) */
#define EFFECTS_SCRATCH_ALIGNMENT 256u
/* the eye of a window's set within this of the frame's (world units: a
frame's move); none nearer: no effects */
#define EFFECTS_EYE_NEAREST 4.0f

struct effects_group
{
	uint32_t first, count;
	int textured;
	struct xgpu_stream_texture_stage stage;
};

struct effects_set
{
	float eye[3];
	uint32_t count, group_count;
	struct xgpu_lt_effect *quads;
	struct effects_group *groups;
};

struct effects_buffer
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	VkDeviceAddress address;
	VkDeviceSize size;
	void *mapped;
};

struct effects_slot
{
	struct effects_buffer inputs, bottom_storage, top_storage, scratch;
	VkAccelerationStructureKHR bottom, top;
	VkDeviceAddress bottom_address;
	/* the quads as its frame's rays read them (their tiles filled; the
	host's memory, written as the slot is taken) */
	struct xgpu_vulkan_buffer *quads;
	/* the submission that last built it */
	uint64_t serial;
};

static struct
{
	int made, failed;
	/* the capture: this frame's sets ([current]) and the frame before's;
	the group the next draw's stage 0 belongs to (-1 none) */
	struct effects_set sets[2][EFFECTS_SETS];
	int set_counts[2], current;
	int waiting_set, waiting_group;
	/* the frame's: its set (NULL none), its structure's slot */
	const struct effects_set *chosen;
	int slot;
	/* the quads as the frame's structure has them (their tiles filled) */
	struct xgpu_lt_effect *frame_quads;
	struct xgpu_vulkan_image *atlas;
	/* the tiles to make this frame (their textures, as found as it began) */
	struct
	{
		uint32_t tile;
		struct xgpu_vulkan_image *image;
	} copies[EFFECTS_TILES_A_FRAME];
	int copy_count;
	struct
	{
		uint64_t stamp;
		uint64_t used;
	} tiles[EFFECTS_TILES];
	uint64_t frame_number;
	/* the structures and their buffers */
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	struct effects_slot slots[EFFECTS_SLOTS];
	/* (HALO_LT2_EFFECTS_INSTANCED=1) each quad an instance of one unit box
	(its own structure, built once), the frame's build a top level alone */
	int instanced, unit_built;
	struct effects_buffer unit_storage, unit_scratch, unit_inputs;
	VkAccelerationStructureKHR unit;
	VkDeviceAddress unit_address;
	PFN_vkCreateBuffer create_buffer;
	PFN_vkDestroyBuffer destroy_buffer;
	PFN_vkGetBufferMemoryRequirements requirements;
	PFN_vkAllocateMemory allocate_memory;
	PFN_vkFreeMemory free_memory;
	PFN_vkBindBufferMemory bind_buffer;
	PFN_vkMapMemory map_memory;
	PFN_vkGetBufferDeviceAddress buffer_address;
	PFN_vkCreateAccelerationStructureKHR create_structure;
	PFN_vkGetAccelerationStructureBuildSizesKHR build_sizes;
	PFN_vkCmdBuildAccelerationStructuresKHR build;
	PFN_vkGetAccelerationStructureDeviceAddressKHR structure_address;
	PFN_vkCmdPipelineBarrier pipeline_barrier;
	int said;
} effects = { .waiting_set = -1, .waiting_group = -1, .slot = -1 };

/* ---------- the capture */

static int effects_on(void)
{
	return xgpu_vulkan_lt2_on();
}

static int effects_set_room(struct effects_set *set)
{
	if (!set->quads)
	{
		set->quads = malloc(EFFECTS_MOST * sizeof(*set->quads));
		set->groups = malloc(EFFECTS_GROUPS * sizeof(*set->groups));
		if (!set->quads || !set->groups)
		{
			free(set->quads);
			free(set->groups);
			set->quads = NULL;
			set->groups = NULL;
			return 0;
		}
	}
	return 1;
}

void xgpu_vulkan_lt2_effects_capture(const struct xgpu_stream_lt_effects *record, const void *data)
{
	struct effects_set *sets = effects.sets[effects.current], *set = NULL;
	struct effects_group *group;
	uint32_t count;
	int k;

	if (!effects_on() || !record || !data || !record->count)
		return;
	/* (the window's set: its eye's) */
	for (k = 0; k < effects.set_counts[effects.current] && !set; k++)
		if (fabsf(sets[k].eye[0] - record->eye[0]) < 1.0e-3f && fabsf(sets[k].eye[1] - record->eye[1]) < 1.0e-3f &&
			fabsf(sets[k].eye[2] - record->eye[2]) < 1.0e-3f)
			set = &sets[k];
	if (!set)
	{
		if (effects.set_counts[effects.current] >= EFFECTS_SETS)
			return;
		set = &sets[effects.set_counts[effects.current]];
		if (!effects_set_room(set))
			return;
		memcpy(set->eye, record->eye, sizeof(set->eye));
		set->count = set->group_count = 0;
		effects.set_counts[effects.current]++;
	}
	count = record->count;
	if (count > EFFECTS_MOST - set->count)
		count = EFFECTS_MOST - set->count;
	if (!count)
		return;
	/* (a group sent in several records before its draw is one group) */
	if (effects.waiting_set == (int)(set - sets) && effects.waiting_group >= 0)
		group = &set->groups[effects.waiting_group];
	else
	{
		if (set->group_count >= EFFECTS_GROUPS)
			return;
		group = &set->groups[set->group_count];
		group->first = set->count;
		group->count = 0;
		group->textured = 0;
		effects.waiting_set = (int)(set - sets);
		effects.waiting_group = (int)set->group_count++;
	}
	memcpy(set->quads + set->count, data, count * sizeof(struct xgpu_lt_effect));
	set->count += count;
	group->count += count;
}

/* HALO_LT2_EFFECTS_DEBUG: 1 the debug view, 2 it with the game's effect
draws left out */
static int effects_debug(void)
{
	static int debug = -1;

	if (debug < 0)
		debug = getenv("HALO_LT2_EFFECTS_DEBUG") ? atoi(getenv("HALO_LT2_EFFECTS_DEBUG")) : 0;
	return debug;
}

int xgpu_vulkan_lt2_effects_drawn(const struct xgpu_stream_texture_stage *stage)
{
	struct effects_group *group;

	if (effects.waiting_group < 0)
		return 0;
	group = &effects.sets[effects.current][effects.waiting_set].groups[effects.waiting_group];
	group->stage = *stage;
	group->textured = stage->source != 0;
	effects.waiting_set = effects.waiting_group = -1;
	return effects_debug() == 2;
}

void xgpu_vulkan_lt2_effects_frame_end(void)
{
	int k;

	effects.current ^= 1;
	effects.set_counts[effects.current] = 0;
	for (k = 0; k < EFFECTS_SETS; k++)
		effects.sets[effects.current][k].count = effects.sets[effects.current][k].group_count = 0;
	effects.waiting_set = effects.waiting_group = -1;
}

/* ---------- the structure's buffers */

static int effects_memory_type(uint32_t bits, VkMemoryPropertyFlags wanted)
{
	uint32_t k;

	for (k = 0; k < effects.memory.memoryTypeCount; k++)
		if ((bits & (1u << k)) && (effects.memory.memoryTypes[k].propertyFlags & wanted) == wanted)
			return (int)k;
	return -1;
}

static int effects_buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, struct effects_buffer *buffer)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateFlagsInfo flags;
	VkMemoryAllocateInfo allocate;
	VkBufferDeviceAddressInfo address;
	int type;

	memset(buffer, 0, sizeof(*buffer));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (effects.create_buffer(effects.device, &info, NULL, &buffer->buffer) != VK_SUCCESS)
	{
		buffer->buffer = VK_NULL_HANDLE;
		return 0;
	}
	effects.requirements(effects.device, buffer->buffer, &requirements);
	/* (the host's inputs in the device's memory the CPU writes through the
	bar where there is room: the builds read them several times) */
	type = host ? xgpu_vulkan_bar_type(requirements.size) : -1;
	if (type >= 0 && !(requirements.memoryTypeBits & (1u << type)))
		type = -1;
	if (type < 0)
		type = effects_memory_type(requirements.memoryTypeBits, host ?
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT :
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (type < 0 && !host)
		type = effects_memory_type(requirements.memoryTypeBits, 0);
	memset(&flags, 0, sizeof(flags));
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &flags;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = (uint32_t)type;
	if (type < 0 || effects.allocate_memory(effects.device, &allocate, NULL, &buffer->memory) != VK_SUCCESS ||
		effects.bind_buffer(effects.device, buffer->buffer, buffer->memory, 0) != VK_SUCCESS ||
		(host && effects.map_memory(effects.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped) !=
			VK_SUCCESS))
	{
		effects.destroy_buffer(effects.device, buffer->buffer, NULL);
		if (buffer->memory)
			effects.free_memory(effects.device, buffer->memory, NULL);
		memset(buffer, 0, sizeof(*buffer));
		return 0;
	}
	memset(&address, 0, sizeof(address));
	address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	address.buffer = buffer->buffer;
	buffer->address = effects.buffer_address(effects.device, &address);
	buffer->size = size;
	return 1;
}

static VkAccelerationStructureKHR effects_structure_make(struct effects_buffer *storage,
	VkAccelerationStructureTypeKHR type, VkDeviceSize size)
{
	VkAccelerationStructureCreateInfoKHR info;
	VkAccelerationStructureKHR structure = VK_NULL_HANDLE;

	if (!effects_buffer_make(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, storage))
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	info.buffer = storage->buffer;
	info.size = size;
	info.type = type;
	if (effects.create_structure(effects.device, &info, NULL, &structure) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return structure;
}

/* the bottom level's geometry of count boxes at address (for the sizes:
EFFECTS_MOST, no address) */
static void effects_bottom_geometry(VkAccelerationStructureGeometryKHR *geometry, VkDeviceAddress address)
{
	memset(geometry, 0, sizeof(*geometry));
	geometry->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry->geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
	geometry->geometry.aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
	geometry->geometry.aabbs.data.deviceAddress = address;
	geometry->geometry.aabbs.stride = sizeof(VkAabbPositionsKHR);
	/* (each quad met once by a ray: a layer counted twice would be wrong) */
	geometry->flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
}

static void effects_top_geometry(VkAccelerationStructureGeometryKHR *geometry, VkDeviceAddress address)
{
	memset(geometry, 0, sizeof(*geometry));
	geometry->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry->geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry->geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	geometry->geometry.instances.data.deviceAddress = address;
}

static void effects_build_info(VkAccelerationStructureBuildGeometryInfoKHR *info, VkAccelerationStructureTypeKHR type,
	const VkAccelerationStructureGeometryKHR *geometry)
{
	memset(info, 0, sizeof(*info));
	info->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info->type = type;
	info->flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
	info->mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info->geometryCount = 1;
	info->pGeometries = geometry;
}

#define EFFECTS_LOAD(name, field) \
	effects.field = (void *)device.get_device_proc_addr(device.device, #name); \
	if (!effects.field) \
		return 0;

/* the structures and their buffers, made once (0: they cannot be: said
once, and no effects from then on) */
static int effects_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkAccelerationStructureGeometryKHR geometry;
	VkAccelerationStructureBuildGeometryInfoKHR info;
	VkAccelerationStructureBuildSizesInfoKHR bottom_sizes, top_sizes, unit_sizes;
	VkDeviceSize scratch_bytes;
	VkAccelerationStructureDeviceAddressInfoKHR address;
	uint32_t most = EFFECTS_MOST, one = 1;
	int k;

	if (effects.made || effects.failed)
		return effects.made;
	effects.failed = 1;
	memset(&device, 0, sizeof(device));
	xgpu_vulkan_lt2_device(&device);
	if (!device.device || !device.get_device_proc_addr)
		return 0;
	effects.device = device.device;
	effects.memory = device.memory;
	EFFECTS_LOAD(vkCreateBuffer, create_buffer)
	EFFECTS_LOAD(vkDestroyBuffer, destroy_buffer)
	EFFECTS_LOAD(vkGetBufferMemoryRequirements, requirements)
	EFFECTS_LOAD(vkAllocateMemory, allocate_memory)
	EFFECTS_LOAD(vkFreeMemory, free_memory)
	EFFECTS_LOAD(vkBindBufferMemory, bind_buffer)
	EFFECTS_LOAD(vkMapMemory, map_memory)
	effects.buffer_address = (PFN_vkGetBufferDeviceAddress)device.get_device_proc_addr(device.device,
		"vkGetBufferDeviceAddress");
	if (!effects.buffer_address)
		effects.buffer_address = (PFN_vkGetBufferDeviceAddress)device.get_device_proc_addr(device.device,
			"vkGetBufferDeviceAddressKHR");
	if (!effects.buffer_address)
		return 0;
	EFFECTS_LOAD(vkCreateAccelerationStructureKHR, create_structure)
	EFFECTS_LOAD(vkGetAccelerationStructureBuildSizesKHR, build_sizes)
	EFFECTS_LOAD(vkCmdBuildAccelerationStructuresKHR, build)
	EFFECTS_LOAD(vkGetAccelerationStructureDeviceAddressKHR, structure_address)
	EFFECTS_LOAD(vkCmdPipelineBarrier, pipeline_barrier)

	effects_bottom_geometry(&geometry, 0);
	effects_build_info(&info, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &geometry);
	memset(&bottom_sizes, 0, sizeof(bottom_sizes));
	bottom_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	effects.build_sizes(effects.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &most, &bottom_sizes);
	effects_top_geometry(&geometry, 0);
	effects_build_info(&info, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &geometry);
	memset(&top_sizes, 0, sizeof(top_sizes));
	top_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	effects.instanced = getenv("HALO_LT2_EFFECTS_INSTANCED") && atoi(getenv("HALO_LT2_EFFECTS_INSTANCED")) > 0;
	effects.build_sizes(effects.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
		effects.instanced ? &most : &one, &top_sizes);
	effects_bottom_geometry(&geometry, 0);
	effects_build_info(&info, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &geometry);
	memset(&unit_sizes, 0, sizeof(unit_sizes));
	unit_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	effects.build_sizes(effects.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &one, &unit_sizes);
	scratch_bytes = bottom_sizes.buildScratchSize > top_sizes.buildScratchSize ? bottom_sizes.buildScratchSize :
		top_sizes.buildScratchSize;
	if (effects.instanced)
	{
		VkAabbPositionsKHR *box;

		effects.unit = effects_structure_make(&effects.unit_storage, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
			unit_sizes.accelerationStructureSize);
		if (!effects.unit || !effects_buffer_make(unit_sizes.buildScratchSize + EFFECTS_SCRATCH_ALIGNMENT,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &effects.unit_scratch) ||
			!effects_buffer_make(sizeof(VkAabbPositionsKHR),
				VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1, &effects.unit_inputs))
			return 0;
		box = effects.unit_inputs.mapped;
		box->minX = box->minY = box->minZ = -1.0f;
		box->maxX = box->maxY = box->maxZ = 1.0f;
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = effects.unit;
		effects.unit_address = effects.structure_address(effects.device, &address);
		if (!effects.unit_address)
			return 0;
	}

	for (k = 0; k < EFFECTS_SLOTS; k++)
	{
		struct effects_slot *slot = &effects.slots[k];

		slot->bottom = effects_structure_make(&slot->bottom_storage, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
			bottom_sizes.accelerationStructureSize);
		slot->top = effects_structure_make(&slot->top_storage, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
			top_sizes.accelerationStructureSize);
		if (!slot->bottom || !slot->top ||
			!effects_buffer_make(scratch_bytes + EFFECTS_SCRATCH_ALIGNMENT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
				&slot->scratch) ||
			!effects_buffer_make(EFFECTS_MOST * (sizeof(VkAabbPositionsKHR) + sizeof(VkAccelerationStructureInstanceKHR)),
				VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1, &slot->inputs))
			return 0;
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = slot->bottom;
		slot->bottom_address = effects.structure_address(effects.device, &address);
		/* (in the bar where there is room, as the mirror's segments: each
		candidate a ray meets reads its quad) */
		slot->quads = xgpu_vulkan_buffer_create_mirror(EFFECTS_MOST * sizeof(struct xgpu_lt_effect));
		if (!slot->bottom_address || !slot->quads)
			return 0;
	}
	effects.frame_quads = malloc(EFFECTS_MOST * sizeof(struct xgpu_lt_effect));
	if (!effects.frame_quads)
		return 0;
	effects.failed = 0;
	effects.made = 1;
	return 1;
}

/* ---------- the frame */

/* a quad's box: all it can cover as it turns toward a ray (lt2_effects.glsl) */
static void effects_box(const struct xgpu_lt_effect *quad, VkAabbPositionsKHR *box)
{
	float along = sqrtf(quad->along[0] * quad->along[0] + quad->along[1] * quad->along[1] +
		quad->along[2] * quad->along[2]);
	float across = sqrtf(quad->across[0] * quad->across[0] + quad->across[1] * quad->across[1] +
		quad->across[2] * quad->across[2]) * (1.0f + fabsf(quad->taper));
	float low[3], high[3];
	uint32_t kind = quad->flags & 3u;
	int k;

	for (k = 0; k < 3; k++)
	{
		float extent;

		if (kind == XGPU_LT_EFFECT_FACING)
		{
			/* (a sphere about the middle holding every corner however it
			turns) */
			float twist = fabsf(quad->along[0] * quad->across[0] + quad->along[1] * quad->across[1] +
				quad->along[2] * quad->across[2]) * (1.0f + fabsf(quad->taper));

			extent = sqrtf(along * along + across * across + 2.0f * twist);
		}
		else if (kind == XGPU_LT_EFFECT_AXIAL)
		{
			/* (a capsule about the axis: its radius across it) */
			float share = along > 0.0f ? quad->along[k] / along : 0.0f;

			extent = fabsf(quad->along[k]) + across * sqrtf(fmaxf(1.0f - share * share, 0.0f));
		}
		else
			extent = fabsf(quad->along[k]) + fabsf(quad->across[k]) * (1.0f + fabsf(quad->taper));
		low[k] = quad->middle[k] - extent - 1.0e-3f;
		high[k] = quad->middle[k] + extent + 1.0e-3f;
	}
	box->minX = low[0];
	box->minY = low[1];
	box->minZ = low[2];
	box->maxX = high[0];
	box->maxY = high[1];
	box->maxZ = high[2];
}

/* the group's texture's tile (EFFECTS_TILE_NONE: none yet): kept by its
texels' stamp, else the least recently used one taken and its copy into the
atlas queued (for the frame's draw entry, at most EFFECTS_TILES_A_FRAME) */
static uint32_t effects_tile(const struct effects_group *group)
{
	struct xgpu_vulkan_image *image;
	const struct xgpu_vulkan_image_description *description;
	uint64_t stamp;
	uint32_t k, victim = EFFECTS_TILES;

	if (!group->textured)
		return EFFECTS_TILE_NONE;
	image = xgpu_vulkan_textures_get(&group->stage);
	description = image ? xgpu_vulkan_image_description(image) : NULL;
	if (!description || description->type != XGPU_VULKAN_IMAGE_2D || description->depth_or_layers != 1)
		return EFFECTS_TILE_NONE;
	stamp = xgpu_vulkan_image_content(image);
	for (k = 0; k < EFFECTS_TILES; k++)
		if (effects.tiles[k].stamp == stamp)
		{
			effects.tiles[k].used = effects.frame_number;
			return k;
		}
	if (effects.copy_count >= EFFECTS_TILES_A_FRAME)
		return EFFECTS_TILE_NONE;
	/* (the least recently used tile, not one of this frame's) */
	for (k = 0; k < EFFECTS_TILES; k++)
		if (effects.tiles[k].used != effects.frame_number &&
			(victim == EFFECTS_TILES || effects.tiles[k].used < effects.tiles[victim].used))
			victim = k;
	if (victim == EFFECTS_TILES)
		return EFFECTS_TILE_NONE;
	effects.tiles[victim].stamp = stamp;
	effects.tiles[victim].used = effects.frame_number;
	effects.copies[effects.copy_count].tile = victim;
	effects.copies[effects.copy_count].image = image;
	effects.copy_count++;
	return victim;
}

/* the set's structure built into the slot, in the early commands (before
the frame's draws, beside the scene's builds: no barrier in lt2's work) */
static void effects_build(const struct effects_set *set, struct effects_slot *slot)
{
	VkAabbPositionsKHR *boxes = slot->inputs.mapped;
	VkAccelerationStructureInstanceKHR *instance;
	VkAccelerationStructureGeometryKHR bottom_geometry, top_geometry;
	VkAccelerationStructureBuildGeometryInfoKHR infos[2];
	VkAccelerationStructureBuildRangeInfoKHR bottom_range, top_range;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges;
	VkMemoryBarrier barrier;
	VkCommandBuffer commands;
	uint32_t index;

	if (!effects.instanced)
	{
		for (index = 0; index < set->count; index++)
			effects_box(&set->quads[index], &boxes[index]);
		instance = (VkAccelerationStructureInstanceKHR *)((unsigned char *)slot->inputs.mapped +
			EFFECTS_MOST * sizeof(VkAabbPositionsKHR));
		memset(instance, 0, sizeof(*instance));
		instance->transform.matrix[0][0] = instance->transform.matrix[1][1] = instance->transform.matrix[2][2] = 1.0f;
		instance->mask = EFFECTS_MASK;
		instance->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
		instance->accelerationStructureReference = slot->bottom_address;
	}

	effects_bottom_geometry(&bottom_geometry, slot->inputs.address);
	effects_top_geometry(&top_geometry, slot->inputs.address + EFFECTS_MOST * sizeof(VkAabbPositionsKHR));
	effects_build_info(&infos[0], VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &bottom_geometry);
	effects_build_info(&infos[1], VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &top_geometry);
	infos[0].dstAccelerationStructure = slot->bottom;
	infos[1].dstAccelerationStructure = slot->top;
	infos[0].scratchData.deviceAddress = infos[1].scratchData.deviceAddress =
		(slot->scratch.address + EFFECTS_SCRATCH_ALIGNMENT - 1) & ~(VkDeviceAddress)(EFFECTS_SCRATCH_ALIGNMENT - 1);
	memset(&bottom_range, 0, sizeof(bottom_range));
	bottom_range.primitiveCount = set->count;
	memset(&top_range, 0, sizeof(top_range));
	top_range.primitiveCount = 1;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;

	commands = xgpu_vulkan_early_commands();
	xgpu_vulkan_work_timed(commands, "lt2_effects_build", 0);
	if (effects.instanced)
	{
		/* (the unit box once; then each quad an instance of it, its box's
		middle and half extents its transform, its index its own) */
		VkAccelerationStructureInstanceKHR *instances = slot->inputs.mapped;

		if (!effects.unit_built)
		{
			VkAccelerationStructureGeometryKHR unit_geometry;
			VkAccelerationStructureBuildGeometryInfoKHR unit_info;
			VkAccelerationStructureBuildRangeInfoKHR unit_range;

			effects_bottom_geometry(&unit_geometry, effects.unit_inputs.address);
			effects_build_info(&unit_info, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &unit_geometry);
			unit_info.dstAccelerationStructure = effects.unit;
			unit_info.scratchData.deviceAddress = (effects.unit_scratch.address + EFFECTS_SCRATCH_ALIGNMENT - 1) &
				~(VkDeviceAddress)(EFFECTS_SCRATCH_ALIGNMENT - 1);
			memset(&unit_range, 0, sizeof(unit_range));
			unit_range.primitiveCount = 1;
			ranges = &unit_range;
			effects.build(commands, 1, &unit_info, &ranges);
			effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
				VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL, 0, NULL);
			effects.unit_built = 1;
		}
		for (index = 0; index < set->count; index++)
		{
			VkAabbPositionsKHR box;
			VkAccelerationStructureInstanceKHR *each = &instances[index];

			effects_box(&set->quads[index], &box);
			memset(each, 0, sizeof(*each));
			each->transform.matrix[0][0] = 0.5f * (box.maxX - box.minX);
			each->transform.matrix[1][1] = 0.5f * (box.maxY - box.minY);
			each->transform.matrix[2][2] = 0.5f * (box.maxZ - box.minZ);
			each->transform.matrix[0][3] = 0.5f * (box.maxX + box.minX);
			each->transform.matrix[1][3] = 0.5f * (box.maxY + box.minY);
			each->transform.matrix[2][3] = 0.5f * (box.maxZ + box.minZ);
			each->instanceCustomIndex = index;
			each->mask = EFFECTS_MASK;
			each->accelerationStructureReference = effects.unit_address;
		}
		effects_top_geometry(&top_geometry, slot->inputs.address);
		effects_build_info(&infos[1], VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &top_geometry);
		infos[1].dstAccelerationStructure = slot->top;
		infos[1].scratchData.deviceAddress = infos[0].scratchData.deviceAddress;
		top_range.primitiveCount = set->count;
		ranges = &top_range;
		effects.build(commands, 1, &infos[1], &ranges);
		barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
		xgpu_vulkan_work_timed(commands, NULL, 1);
		slot->serial = xgpu_vulkan_serial();
		return;
	}
	ranges = &bottom_range;
	effects.build(commands, 1, &infos[0], &ranges);
	/* (the top level reads the bottom; their scratch is the same) */
	effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL, 0, NULL);
	ranges = &top_range;
	effects.build(commands, 1, &infos[1], &ranges);
	/* (built before lt2's kernels' rays read it: the compute stage alone,
	so the frame's draws before them, which read none of it, do not wait for
	the builds, the scene's before it included) */
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	slot->serial = xgpu_vulkan_serial();
}

void xgpu_vulkan_lt2_effects_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *row = frame->common->lane[LT2_LANE_EFFECTS];
	const struct effects_set *sets = effects.sets[effects.current ^ 1];
	const float *eye = frame->pass->camera[0];
	float nearest = EFFECTS_EYE_NEAREST * EFFECTS_EYE_NEAREST;
	uint64_t completed = xgpu_vulkan_completed();
	const struct effects_set *set;
	struct effects_slot *slot;
	uint32_t g, tiled = 0;
	int k;

	memset(row, 0, sizeof(frame->common->lane[0]));
	effects.copy_count = 0;
	effects.chosen = NULL;
	effects.slot = -1;
	effects.frame_number++;
	if (frame->cut || !effects_make())
		return;
	/* (the frame before's set of this window: its eye's the nearest) */
	for (k = 0; k < effects.set_counts[effects.current ^ 1]; k++)
	{
		float dx = sets[k].eye[0] - eye[0], dy = sets[k].eye[1] - eye[1], dz = sets[k].eye[2] - eye[2];

		if (sets[k].count && dx * dx + dy * dy + dz * dz < nearest)
		{
			nearest = dx * dx + dy * dy + dz * dz;
			effects.chosen = &sets[k];
		}
	}
	if (!effects.chosen)
		return;
	/* (a structure the GPU is done with) */
	for (k = 0; k < EFFECTS_SLOTS && effects.slot < 0; k++)
		if (effects.slots[k].serial <= completed)
			effects.slot = k;
	if (effects.slot < 0)
	{
		effects.chosen = NULL;
		return;
	}
	slot = &effects.slots[effects.slot];
	set = effects.chosen;

	/* the atlas (in its slot before any dispatch: lt2's work names it once),
	each group's tile, the quads with their tiles into the slot's buffer */
	effects.atlas = xgpu_vulkan_lt2_image(effects.atlas, XGPU_VULKAN_FORMAT_RGBA8, EFFECTS_ACROSS * EFFECTS_TILE,
		EFFECTS_ACROSS * EFFECTS_TILE);
	if (!effects.atlas)
	{
		effects.chosen = NULL;
		return;
	}
	effects.copy_count = 0;
	memcpy(effects.frame_quads, set->quads, set->count * sizeof(struct xgpu_lt_effect));
	for (g = 0; g < set->group_count; g++)
	{
		const struct effects_group *group = &set->groups[g];
		uint32_t tile = effects_tile(group), index;

		for (index = group->first; index < group->first + group->count && index < set->count; index++)
			effects.frame_quads[index].flags = (effects.frame_quads[index].flags & 0xFFFFu) |
				tile << XGPU_LT_EFFECT_TILE_SHIFT;
		if (tile != EFFECTS_TILE_NONE)
			tiled += group->count;
	}
	/* (the slot's buffer no work reads now: written at once) */
	xgpu_vulkan_buffer_write(slot->quads, 0, effects.frame_quads, set->count * (uint32_t)sizeof(struct xgpu_lt_effect),
		1);
	if (!getenv("HALO_LT2_EFFECTS_NO_BUILD"))
	{
		struct effects_set capped = *set;

		if (getenv("HALO_LT2_EFFECTS_CAP") && capped.count > (uint32_t)atoi(getenv("HALO_LT2_EFFECTS_CAP")))
			capped.count = (uint32_t)atoi(getenv("HALO_LT2_EFFECTS_CAP"));
		effects_build(&capped, slot);
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_EFFECTS, effects.atlas);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_EFFECTS, slot->quads);
	xgpu_vulkan_lt2_set_effects_structure(frame, slot->top);
	if (!effects.said || (effects_debug() && effects.frame_number % 600 == 0))
		host_logf(HOST_LOG_INFO, "vulkan: lt2 effects: %u quads in %u groups (%u with their bitmap's tile), %d tiles "
			"to make", set->count, set->group_count, tiled, effects.copy_count);
	effects.said = 1;
	/* (HALO_LT2_EFFECTS_RAYS=0, measuring: built, but met by no ray) */
	{
		static int rays = -1;

		if (rays < 0)
			rays = !getenv("HALO_LT2_EFFECTS_RAYS") || atoi(getenv("HALO_LT2_EFFECTS_RAYS")) != 0;
		if (!rays)
			return;
	}
	row[0] = effects.chosen->count | (effects.instanced ? 0x80000000u : 0u) |
		(getenv("HALO_LT2_EFFECTS_WALK_ONLY") ? 0x40000000u : 0u);
	memcpy(&row[1], effects.chosen->eye, sizeof(float) * 3);
}

void xgpu_vulkan_lt2_effects_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3] = { EFFECTS_TILE / 8u, EFFECTS_TILE / 8u, 1u }, own[4];
	int written = LT2_IMAGE_OWN_EFFECTS, k;

	/* (the structure, the quads and the atlas in their slots since the
	frame's begin; here the new tiles' copies alone, their source in the
	slot after the atlas, then out of it) */
	if (!effects.chosen || !effects.copy_count)
		return;
	memset(own, 0, sizeof(own));
	for (k = 0; k < effects.copy_count; k++)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_EFFECTS + 1, effects.copies[k].image);
		own[0] = effects.copies[k].tile;
		/* (not made: met by nothing until a later frame makes it) */
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_effects_atlas.comp", groups, own, sizeof(own), &written, 1))
			effects.tiles[effects.copies[k].tile].stamp = 0;
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_EFFECTS + 1, NULL);
	effects.copy_count = 0;
}

void xgpu_vulkan_lt2_effects_debug(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3];
	int written = LT2_IMAGE_REFLECT;

	if (effects_debug() <= 0 || !frame->reflect)
		return;
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_effects_debug.comp", groups, NULL, 0, &written, 1);
}

void xgpu_vulkan_lt2_effects_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_effects_atlas.comp");
	if (effects_debug() > 0)
		xgpu_vulkan_lt2_kernel_prepare("lt2_effects_debug.comp");
}
