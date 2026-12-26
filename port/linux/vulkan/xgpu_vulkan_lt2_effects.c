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

What lt2 holds of them each frame (the window's set nearest its eye), all
made in the lane's begin entry, before any of lt2's work (so none of it
breaks lt2's run of dispatches):
- the quads (LT2_BUFFER_OWN_EFFECTS: xgpu_stream.h's struct xgpu_lt_effect,
  each with its texture's tile in its flags' high bits), in the order of
  their middles' Morton codes, in the bar's memory where there is room;
- an atlas of their bitmaps (LT2_IMAGE_OWN_EFFECTS, RGBA8, 2048 square: a
  tile of 128 texels a side each, kept by the texture's texels' stamp, the
  least recently used made again: lt/lt2_effects_atlas.comp, its source in
  the slot after, in the draw entry);
- their acceleration structure (set 0 binding 8): one bottom level of
  procedural boxes, each holding a run of EFFECTS_CLUSTER quads (all each
  can cover as it turns: a facing quad's sphere, an axial one's capsule, a
  fixed one's corners; a build's cost grows with its boxes, and quads near
  one another share one), and one top level of it alone, mask 0x80
  (lt2_effects.glsl's LT2_EFFECTS_MASK). Built for fast building in the
  early commands, into one of three slots, so a build never waits for the
  rays of the frame before.
The lane's row: x the quads (0 none), yzw the eye they were drawn for.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_effects.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_lt2_visibility.h"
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
/* the quads a box holds (lt2_effects.glsl's LT2_EFFECTS_CLUSTER), and the
most boxes */
#define EFFECTS_CLUSTER 8u
#define EFFECTS_BOXES (EFFECTS_MOST / EFFECTS_CLUSTER)
/* the atlas: 16 x 16 tiles of 128 texels; at most so many made a frame */
#define EFFECTS_TILE 128u
#define EFFECTS_ACROSS 16u
#define EFFECTS_TILES (EFFECTS_ACROSS * EFFECTS_ACROSS)
#define EFFECTS_TILE_HASH 512u
#define EFFECTS_TILE_NONE 0xFFFFu
#define EFFECTS_TILES_A_FRAME 16
/* the structures, each with its inputs (boxes, then the instance), scratch
and quads: one a frame in flight and one more */
#define EFFECTS_SLOTS 3
#define EFFECTS_MASK 0x80u
/* GPU effects prepare compute shader (lt/lt2_effects_prepare.comp) */
#define EFFECTS_PREP_BINDINGS 5u
#define EFFECTS_PREP_LOCAL_SIZE 64u
/* a scratch buffer's start (above every device's least alignment) */
#define EFFECTS_SCRATCH_ALIGNMENT 256u
/* the eye of a window's set within this of the frame's (world units: a
frame's move); none nearer: no effects */
#define EFFECTS_EYE_NEAREST 4.0f

struct effects_group
{
	uint32_t first, count;
	int textured;
	uint32_t direct_header;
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
	/* GPU prepare staging/storage inputs (raw tile-patched quads, sorted
	indices) and its descriptor set */
	struct effects_buffer raw_quads, order_buf;
	VkDescriptorSet prep_set;
	VkAccelerationStructureKHR bottom, top;
	VkDeviceAddress bottom_address;
	/* its top level built once (later frames update it: its one instance
	the same bottom level, built again) */
	int top_built;
	/* the quads as its frame's rays read them (in the bar where there is
	room, written as the slot is taken) */
	struct xgpu_vulkan_buffer *quads;
	/* and each quad's sphere (its middle, the square of the radius that
	holds it however it turns: a candidate's first test, 16 bytes a quad) */
	struct xgpu_vulkan_buffer *spheres;
	/* the last submission that built it or read it (a dispatch with its
	structure in its set, xgpu_vulkan_lt2_effects_used: a frame's lt2
	work may be submitted in a later submission than the one it was built
	in, where something waits for the GPU in between, as the reflections'
	scale's read back does) */
	uint64_t serial;
};

static struct
{
	int made, failed;
	/* the capture: this frame's sets ([current]) and the frame before's;
	the group the next draw's stage 0 belongs to (-1 none); plus direct
	current-frame 360-degree pre-pass sets (record->pad != 0) */
	struct effects_set sets[2][EFFECTS_SETS];
	int set_counts[2], current;
	struct effects_set direct[EFFECTS_SETS];
	int direct_count;
	int waiting_set, waiting_group;
	/* the frame's: its set (NULL none), its structure's slot */
	const struct effects_set *chosen;
	int slot;
	/* the quads with their tiles; their order (Morton code, index); the
	quads in that order */
	struct xgpu_lt_effect *frame_quads, *ordered;
	float (*spheres)[4];
	uint64_t *order, *order_scratch;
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
	uint16_t tile_hash[EFFECTS_TILE_HASH];
	/* (the atlas kernel's stamp its tiles were copied with: xgpu_vulkan_lt2_kernels_stamp) */
	unsigned atlas_stamp;
	uint64_t frame_number;
	/* the structures and their buffers */
	VkDevice device;
	VkPipelineCache cache;
	VkPhysicalDeviceMemoryProperties memory;
	struct effects_slot slots[EFFECTS_SLOTS];
	/* GPU effects prepare compute pipeline (lt/lt2_effects_prepare.comp) */
	int prep_made, prep_failed;
	VkDescriptorSetLayout prep_set_layout;
	VkPipelineLayout prep_pipeline_layout;
	VkPipeline prep_pipeline;
	VkDescriptorPool prep_pool;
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
	PFN_vkCreateDescriptorSetLayout create_set_layout;
	PFN_vkDestroyDescriptorSetLayout destroy_set_layout;
	PFN_vkCreatePipelineLayout create_pipeline_layout;
	PFN_vkDestroyPipelineLayout destroy_pipeline_layout;
	PFN_vkCreateComputePipelines create_compute_pipelines;
	PFN_vkDestroyPipeline destroy_pipeline;
	PFN_vkCreateDescriptorPool create_descriptor_pool;
	PFN_vkDestroyDescriptorPool destroy_descriptor_pool;
	PFN_vkAllocateDescriptorSets allocate_descriptor_sets;
	PFN_vkUpdateDescriptorSets update_descriptor_sets;
	PFN_vkCmdBindPipeline bind_pipeline;
	PFN_vkCmdBindDescriptorSets bind_descriptor_sets;
	PFN_vkCmdPushConstants push_constants;
	PFN_vkCmdDispatch dispatch;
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
	int is_direct;
	struct effects_set *sets, *set = NULL;
	int *set_count_ptr;
	struct effects_group *group;
	uint32_t count;
	int k;

	if (!effects_on() || !record || !data || !record->count)
		return;
	is_direct = record->pad != 0u;
	sets = is_direct ? effects.direct : effects.sets[effects.current];
	set_count_ptr = is_direct ? &effects.direct_count : &effects.set_counts[effects.current];
	/* (the window's set: its eye's) */
	for (k = 0; k < *set_count_ptr && !set; k++)
		if (fabsf(sets[k].eye[0] - record->eye[0]) < 1.0e-3f && fabsf(sets[k].eye[1] - record->eye[1]) < 1.0e-3f &&
			fabsf(sets[k].eye[2] - record->eye[2]) < 1.0e-3f)
			set = &sets[k];
	if (!set)
	{
		if (*set_count_ptr >= EFFECTS_SETS)
			return;
		set = &sets[*set_count_ptr];
		if (!effects_set_room(set))
			return;
		memcpy(set->eye, record->eye, sizeof(set->eye));
		set->count = set->group_count = 0;
		(*set_count_ptr)++;
	}
	count = record->count;
	if (count > EFFECTS_MOST - set->count)
		count = EFFECTS_MOST - set->count;
	if (!count)
		return;
	if (is_direct)
	{
		if (set->group_count > 0 && set->groups[set->group_count - 1].direct_header == record->pad &&
			set->groups[set->group_count - 1].first + set->groups[set->group_count - 1].count == set->count)
			group = &set->groups[set->group_count - 1];
		else
		{
			if (set->group_count >= EFFECTS_GROUPS)
				return;
			group = &set->groups[set->group_count++];
			memset(group, 0, sizeof(*group));
			group->first = set->count;
			group->textured = 1;
			group->direct_header = record->pad;
		}
	}
	else if (effects.waiting_set == (int)(set - sets) && effects.waiting_group >= 0)
		group = &set->groups[effects.waiting_group];
	else
	{
		if (set->group_count >= EFFECTS_GROUPS)
			return;
		group = &set->groups[set->group_count];
		memset(group, 0, sizeof(*group));
		group->first = set->count;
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
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
		debug = getenv("HALO_LT2_EFFECTS_DEBUG") ? atoi(getenv("HALO_LT2_EFFECTS_DEBUG")) : 0;
	return debug;
}

/* HALO_LT2_GPU_EFFECTS_PREP: 1 (default) GPU compute offload for quad reorder,
bounding spheres, and cluster AABBs; 0 CPU fallback */
static int effects_gpu_prep(void)
{
	static int enabled = 1;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *env = getenv("HALO_LT2_GPU_EFFECTS_PREP");

		enabled = env ? atoi(env) != 0 : 1;
	}
	return enabled;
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
	effects.direct_count = 0;
	for (k = 0; k < EFFECTS_SETS; k++)
	{
		effects.sets[effects.current][k].count = effects.sets[effects.current][k].group_count = 0;
		effects.direct[k].count = effects.direct[k].group_count = 0;
	}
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

static void effects_buffer_free(struct effects_buffer *buffer)
{
	if (!buffer)
		return;
	if (buffer->buffer && effects.destroy_buffer)
		effects.destroy_buffer(effects.device, buffer->buffer, NULL);
	if (buffer->memory && effects.free_memory)
		effects.free_memory(effects.device, buffer->memory, NULL);
	memset(buffer, 0, sizeof(*buffer));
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

#define EFFECTS_LOAD_OPT(name, field) \
	effects.field = (void *)device.get_device_proc_addr(device.device, #name);

/* the structures and their buffers, made once (0: they cannot be: no
effects from then on) */
static int effects_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkAccelerationStructureGeometryKHR geometry;
	VkAccelerationStructureBuildGeometryInfoKHR info;
	VkAccelerationStructureBuildSizesInfoKHR bottom_sizes, top_sizes;
	VkAccelerationStructureDeviceAddressInfoKHR address;
	uint32_t most = EFFECTS_BOXES, one = 1;
	int k;

	if (effects.made || effects.failed)
		return effects.made;
	effects.failed = 1;
	memset(&device, 0, sizeof(device));
	xgpu_vulkan_lt2_device(&device);
	if (!device.device || !device.get_device_proc_addr)
		return 0;
	effects.device = device.device;
	effects.cache = device.cache;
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
	EFFECTS_LOAD_OPT(vkCreateDescriptorSetLayout, create_set_layout)
	EFFECTS_LOAD_OPT(vkDestroyDescriptorSetLayout, destroy_set_layout)
	EFFECTS_LOAD_OPT(vkCreatePipelineLayout, create_pipeline_layout)
	EFFECTS_LOAD_OPT(vkDestroyPipelineLayout, destroy_pipeline_layout)
	EFFECTS_LOAD_OPT(vkCreateComputePipelines, create_compute_pipelines)
	EFFECTS_LOAD_OPT(vkDestroyPipeline, destroy_pipeline)
	EFFECTS_LOAD_OPT(vkCreateDescriptorPool, create_descriptor_pool)
	EFFECTS_LOAD_OPT(vkDestroyDescriptorPool, destroy_descriptor_pool)
	EFFECTS_LOAD_OPT(vkAllocateDescriptorSets, allocate_descriptor_sets)
	EFFECTS_LOAD_OPT(vkUpdateDescriptorSets, update_descriptor_sets)
	EFFECTS_LOAD_OPT(vkCmdBindPipeline, bind_pipeline)
	EFFECTS_LOAD_OPT(vkCmdBindDescriptorSets, bind_descriptor_sets)
	EFFECTS_LOAD_OPT(vkCmdPushConstants, push_constants)
	EFFECTS_LOAD_OPT(vkCmdDispatch, dispatch)

	effects_bottom_geometry(&geometry, 0);
	effects_build_info(&info, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &geometry);
	memset(&bottom_sizes, 0, sizeof(bottom_sizes));
	bottom_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	effects.build_sizes(effects.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &most, &bottom_sizes);
	effects_top_geometry(&geometry, 0);
	effects_build_info(&info, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &geometry);
	info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
	memset(&top_sizes, 0, sizeof(top_sizes));
	top_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	effects.build_sizes(effects.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &one, &top_sizes);

	for (k = 0; k < EFFECTS_SLOTS; k++)
	{
		struct effects_slot *slot = &effects.slots[k];

		slot->bottom = effects_structure_make(&slot->bottom_storage, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
			bottom_sizes.accelerationStructureSize);
		slot->top = effects_structure_make(&slot->top_storage, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
			top_sizes.accelerationStructureSize);
		if (!slot->bottom || !slot->top ||
			!effects_buffer_make((bottom_sizes.buildScratchSize > top_sizes.buildScratchSize ?
				bottom_sizes.buildScratchSize : top_sizes.buildScratchSize) + top_sizes.updateScratchSize +
				EFFECTS_SCRATCH_ALIGNMENT,
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &slot->scratch) ||
			!effects_buffer_make(EFFECTS_BOXES * sizeof(VkAabbPositionsKHR) +
				sizeof(VkAccelerationStructureInstanceKHR),
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
				VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1, &slot->inputs))
			return 0;
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = slot->bottom;
		slot->bottom_address = effects.structure_address(effects.device, &address);
		/* (in the bar where there is room, as the mirror's segments: each
		candidate a ray meets reads its quads) */
		xgpu_vulkan_buffer_async_hint(1);
		slot->quads = xgpu_vulkan_buffer_create_mirror(EFFECTS_MOST * sizeof(struct xgpu_lt_effect));
		slot->spheres = xgpu_vulkan_buffer_create_mirror(EFFECTS_MOST * 4u * sizeof(float));
		xgpu_vulkan_buffer_async_hint(0);
		if (!slot->bottom_address || !slot->quads || !slot->spheres)
			return 0;
	}
	effects.frame_quads = malloc(EFFECTS_MOST * sizeof(struct xgpu_lt_effect));
	effects.ordered = malloc(EFFECTS_MOST * sizeof(struct xgpu_lt_effect));
	effects.order = malloc(EFFECTS_MOST * sizeof(uint64_t));
	effects.order_scratch = malloc(EFFECTS_MOST * sizeof(uint64_t));
	effects.spheres = malloc(EFFECTS_MOST * sizeof(effects.spheres[0]));
	if (!effects.frame_quads || !effects.ordered || !effects.order || !effects.order_scratch || !effects.spheres)
		return 0;
	effects.failed = 0;
	effects.made = 1;
	return 1;
}

static void effects_prep_destroy(void)
{
	int k;

	if (effects.prep_pipeline && effects.destroy_pipeline)
		effects.destroy_pipeline(effects.device, effects.prep_pipeline, NULL);
	effects.prep_pipeline = VK_NULL_HANDLE;
	if (effects.prep_pipeline_layout && effects.destroy_pipeline_layout)
		effects.destroy_pipeline_layout(effects.device, effects.prep_pipeline_layout, NULL);
	effects.prep_pipeline_layout = VK_NULL_HANDLE;
	if (effects.prep_pool && effects.destroy_descriptor_pool)
		effects.destroy_descriptor_pool(effects.device, effects.prep_pool, NULL);
	effects.prep_pool = VK_NULL_HANDLE;
	if (effects.prep_set_layout && effects.destroy_set_layout)
		effects.destroy_set_layout(effects.device, effects.prep_set_layout, NULL);
	effects.prep_set_layout = VK_NULL_HANDLE;
	for (k = 0; k < EFFECTS_SLOTS; k++)
	{
		effects.slots[k].prep_set = VK_NULL_HANDLE;
		effects_buffer_free(&effects.slots[k].raw_quads);
		effects_buffer_free(&effects.slots[k].order_buf);
	}
	effects.prep_made = 0;
}

/* the GPU effects prepare compute pipeline and per-slot buffers/descriptors
(lt/lt2_effects_prepare.comp); 0 on failure (falls back to CPU) */
static int effects_prep_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[EFFECTS_PREP_BINDINGS];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout_info;
	VkComputePipelineCreateInfo pipe_info;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool_info;
	VkDescriptorSetLayout set_layouts[EFFECTS_SLOTS];
	VkDescriptorSet sets[EFFECTS_SLOTS];
	VkDescriptorSetAllocateInfo alloc_info;
	uint32_t b;
	int k;

	if (effects.prep_made)
		return 1;
	if (effects.prep_failed || !effects.made)
		return 0;
	if (!effects.create_set_layout || !effects.destroy_set_layout ||
		!effects.create_pipeline_layout || !effects.destroy_pipeline_layout ||
		!effects.create_compute_pipelines || !effects.destroy_pipeline ||
		!effects.create_descriptor_pool || !effects.destroy_descriptor_pool ||
		!effects.allocate_descriptor_sets || !effects.update_descriptor_sets ||
		!effects.bind_pipeline || !effects.bind_descriptor_sets ||
		!effects.push_constants || !effects.dispatch)
		goto failed;
	module = xgpu_vulkan_lt2_kernel_built_in("lt2_effects_prepare.comp");
	if (!module)
		goto failed;
	for (k = 0; k < EFFECTS_SLOTS; k++)
	{
		struct effects_slot *slot = &effects.slots[k];

		if (!effects_buffer_make(EFFECTS_MOST * sizeof(struct xgpu_lt_effect),
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1, &slot->raw_quads) ||
			!effects_buffer_make(EFFECTS_MOST * sizeof(uint32_t),
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1, &slot->order_buf))
			goto failed;
	}
	memset(bindings, 0, sizeof(bindings));
	for (b = 0; b < EFFECTS_PREP_BINDINGS; b++)
	{
		bindings[b].binding = b;
		bindings[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[b].descriptorCount = 1;
		bindings[b].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = EFFECTS_PREP_BINDINGS;
	set_info.pBindings = bindings;
	if (effects.create_set_layout(effects.device, &set_info, NULL, &effects.prep_set_layout) != VK_SUCCESS)
	{
		effects.prep_set_layout = VK_NULL_HANDLE;
		goto failed;
	}
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.offset = 0;
	push.size = sizeof(uint32_t);
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &effects.prep_set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push;
	if (effects.create_pipeline_layout(effects.device, &layout_info, NULL, &effects.prep_pipeline_layout) != VK_SUCCESS)
	{
		effects.prep_pipeline_layout = VK_NULL_HANDLE;
		goto failed;
	}
	memset(&pipe_info, 0, sizeof(pipe_info));
	pipe_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipe_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipe_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipe_info.stage.module = module;
	pipe_info.stage.pName = "main";
	pipe_info.layout = effects.prep_pipeline_layout;
	if (effects.create_compute_pipelines(effects.device, effects.cache, 1, &pipe_info, NULL,
		&effects.prep_pipeline) != VK_SUCCESS)
	{
		effects.prep_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	memset(&pool_size, 0, sizeof(pool_size));
	pool_size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	pool_size.descriptorCount = EFFECTS_SLOTS * EFFECTS_PREP_BINDINGS;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = EFFECTS_SLOTS;
	pool_info.poolSizeCount = 1;
	pool_info.pPoolSizes = &pool_size;
	if (effects.create_descriptor_pool(effects.device, &pool_info, NULL, &effects.prep_pool) != VK_SUCCESS)
	{
		effects.prep_pool = VK_NULL_HANDLE;
		goto failed;
	}
	for (k = 0; k < EFFECTS_SLOTS; k++)
		set_layouts[k] = effects.prep_set_layout;
	memset(&alloc_info, 0, sizeof(alloc_info));
	alloc_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc_info.descriptorPool = effects.prep_pool;
	alloc_info.descriptorSetCount = EFFECTS_SLOTS;
	alloc_info.pSetLayouts = set_layouts;
	if (effects.allocate_descriptor_sets(effects.device, &alloc_info, sets) != VK_SUCCESS)
		goto failed;
	for (k = 0; k < EFFECTS_SLOTS; k++)
	{
		struct effects_slot *slot = &effects.slots[k];
		VkDescriptorBufferInfo buf_info[EFFECTS_PREP_BINDINGS];
		VkWriteDescriptorSet writes[EFFECTS_PREP_BINDINGS];

		slot->prep_set = sets[k];
		memset(buf_info, 0, sizeof(buf_info));
		buf_info[0].buffer = slot->raw_quads.buffer;
		buf_info[0].offset = 0;
		buf_info[0].range = EFFECTS_MOST * sizeof(struct xgpu_lt_effect);
		buf_info[1].buffer = slot->order_buf.buffer;
		buf_info[1].offset = 0;
		buf_info[1].range = EFFECTS_MOST * sizeof(uint32_t);
		buf_info[2].buffer = xgpu_vulkan_buffer_handle(slot->quads);
		buf_info[2].offset = 0;
		buf_info[2].range = EFFECTS_MOST * sizeof(struct xgpu_lt_effect);
		buf_info[3].buffer = xgpu_vulkan_buffer_handle(slot->spheres);
		buf_info[3].offset = 0;
		buf_info[3].range = EFFECTS_MOST * 4u * sizeof(float);
		buf_info[4].buffer = slot->inputs.buffer;
		buf_info[4].offset = 0;
		buf_info[4].range = EFFECTS_BOXES * sizeof(VkAabbPositionsKHR);
		memset(writes, 0, sizeof(writes));
		for (b = 0; b < EFFECTS_PREP_BINDINGS; b++)
		{
			writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[b].dstSet = slot->prep_set;
			writes[b].dstBinding = b;
			writes[b].descriptorCount = 1;
			writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[b].pBufferInfo = &buf_info[b];
		}
		effects.update_descriptor_sets(effects.device, EFFECTS_PREP_BINDINGS, writes, 0, NULL);
	}
	effects.prep_made = 1;
	return 1;
failed:
	effects_prep_destroy();
	effects.prep_failed = 1;
	host_logf(HOST_LOG_WARN, "vulkan: lt2 effects: GPU prepare compute unavailable; using CPU fallback");
	return 0;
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

static uint32_t effects_tile_hash_slot(uint64_t stamp)
{
	uint64_t h = stamp * 0x9e3779b97f4a7c15ull;

	h ^= h >> 32;
	return (uint32_t)h & (EFFECTS_TILE_HASH - 1u);
}

static void effects_tile_hash_insert(uint64_t stamp, uint32_t tile)
{
	uint32_t mask = EFFECTS_TILE_HASH - 1u;
	uint32_t slot;

	if (!stamp)
		return;
	slot = effects_tile_hash_slot(stamp);
	while (effects.tile_hash[slot])
		slot = (slot + 1u) & mask;
	effects.tile_hash[slot] = (uint16_t)(tile + 1u);
}

static void effects_tile_hash_remove(uint64_t stamp, uint32_t tile)
{
	uint32_t mask = EFFECTS_TILE_HASH - 1u;
	uint32_t slot, cur, home;

	if (!stamp)
		return;
	slot = effects_tile_hash_slot(stamp);
	while (effects.tile_hash[slot])
	{
		if (effects.tile_hash[slot] == (uint16_t)(tile + 1u))
			break;
		slot = (slot + 1u) & mask;
	}
	if (!effects.tile_hash[slot])
		return;
	cur = slot;
	for (;;)
	{
		cur = (cur + 1u) & mask;
		if (!effects.tile_hash[cur])
			break;
		home = effects_tile_hash_slot(effects.tiles[effects.tile_hash[cur] - 1u].stamp);
		if (((cur - home) & mask) >= ((cur - slot) & mask))
		{
			effects.tile_hash[slot] = effects.tile_hash[cur];
			slot = cur;
		}
	}
	effects.tile_hash[slot] = 0u;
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
	image = group->direct_header ? xgpu_vulkan_textures_header(group->direct_header)
		: xgpu_vulkan_textures_get(&group->stage);
	description = image ? xgpu_vulkan_image_description(image) : NULL;
	if (!description || description->type != XGPU_VULKAN_IMAGE_2D || description->depth_or_layers != 1)
		return EFFECTS_TILE_NONE;
	stamp = xgpu_vulkan_image_content(image);
	if (stamp)
	{
		uint32_t mask = EFFECTS_TILE_HASH - 1u;
		uint32_t slot = effects_tile_hash_slot(stamp);

		while (effects.tile_hash[slot])
		{
			k = (uint32_t)effects.tile_hash[slot] - 1u;
			if (effects.tiles[k].stamp == stamp)
			{
				effects.tiles[k].used = effects.frame_number;
				return k;
			}
			slot = (slot + 1u) & mask;
		}
	}
	else
	{
		for (k = 0; k < EFFECTS_TILES; k++)
			if (effects.tiles[k].stamp == stamp)
			{
				effects.tiles[k].used = effects.frame_number;
				return k;
			}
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
	if (effects.tiles[victim].stamp)
		effects_tile_hash_remove(effects.tiles[victim].stamp, victim);
	effects.tiles[victim].stamp = stamp;
	effects.tiles[victim].used = effects.frame_number;
	effects_tile_hash_insert(stamp, victim);
	effects.copies[effects.copy_count].tile = victim;
	effects.copies[effects.copy_count].image = image;
	effects.copy_count++;
	return victim;
}

/* a coordinate's 10 bits spread three apart (a Morton code's) */
static uint32_t effects_spread(uint32_t v)
{
	v &= 0x3FFu;
	v = (v | (v << 16)) & 0x030000FFu;
	v = (v | (v << 8)) & 0x0300F00Fu;
	v = (v | (v << 4)) & 0x030C30C3u;
	v = (v | (v << 2)) & 0x09249249u;
	return v;
}

/* computes Morton codes over effects.frame_quads[0..count-1] and runs a 4-pass
8-bit stable LSD radix sort; returns the sorted (code << 32 | index) array */
static const uint64_t *effects_sort(uint32_t count)
{
	float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f }, scale[3];
	uint32_t index, k;
	uint32_t hist[4][256];
	uint64_t *src = effects.order, *dst = effects.order_scratch;

	for (index = 0; index < count; index++)
		for (k = 0; k < 3; k++)
		{
			low[k] = fminf(low[k], effects.frame_quads[index].middle[k]);
			high[k] = fmaxf(high[k], effects.frame_quads[index].middle[k]);
		}
	for (k = 0; k < 3; k++)
		scale[k] = high[k] > low[k] ? 1023.0f / (high[k] - low[k]) : 0.0f;
	memset(hist, 0, sizeof(hist));
	for (index = 0; index < count; index++)
	{
		const float *middle = effects.frame_quads[index].middle;
		uint32_t code = effects_spread((uint32_t)((middle[0] - low[0]) * scale[0])) |
			effects_spread((uint32_t)((middle[1] - low[1]) * scale[1])) << 1 |
			effects_spread((uint32_t)((middle[2] - low[2]) * scale[2])) << 2;

		effects.order[index] = (uint64_t)code << 32 | index;
		hist[0][code & 0xFFu]++;
		hist[1][(code >> 8) & 0xFFu]++;
		hist[2][(code >> 16) & 0xFFu]++;
		hist[3][(code >> 24) & 0xFFu]++;
	}
	/* 4-pass 8-bit stable LSD radix sort over the 30-bit Morton code: preserves
	initial ascending index order for equal codes, matching uint64_t sort order. */
	if (count > 1u)
	{
		uint32_t pass;

		for (pass = 0; pass < 4u; pass++)
		{
			uint32_t shift = 32u + pass * 8u;
			uint32_t first_byte = (uint32_t)(src[0] >> shift) & 0xFFu;
			uint32_t sum = 0, b;
			uint64_t *tmp;

			if (hist[pass][first_byte] == count)
				continue;
			for (b = 0; b < 256u; b++)
			{
				uint32_t c = hist[pass][b];

				hist[pass][b] = sum;
				sum += c;
			}
			for (index = 0; index < count; index++)
			{
				uint64_t v = src[index];
				uint32_t byte = (uint32_t)(v >> shift) & 0xFFu;

				dst[hist[pass][byte]++] = v;
			}
			tmp = src;
			src = dst;
			dst = tmp;
		}
	}
	return src;
}

/* CPU fallback: the frame's quads (with their tiles) in the order of their
middles' Morton codes over their bounds, into effects.ordered, their bounding
spheres into effects.spheres, and each run of EFFECTS_CLUSTER's box (the union
of theirs) into boxes; the boxes' count */
static uint32_t effects_cluster(uint32_t count, VkAabbPositionsKHR *boxes)
{
	const uint64_t *src = effects_sort(count);
	uint32_t index, box_count = (count + EFFECTS_CLUSTER - 1) / EFFECTS_CLUSTER;

	for (index = 0; index < count; index++)
	{
		const struct xgpu_lt_effect *quad = &effects.frame_quads[(uint32_t)src[index]];
		float wide = 1.0f + fabsf(quad->taper), twist = fabsf(quad->along[0] * quad->across[0] +
			quad->along[1] * quad->across[1] + quad->along[2] * quad->across[2]) * wide;

		effects.ordered[index] = *quad;
		memcpy(effects.spheres[index], quad->middle, sizeof(quad->middle));
		effects.spheres[index][3] = quad->along[0] * quad->along[0] + quad->along[1] * quad->along[1] +
			quad->along[2] * quad->along[2] + (quad->across[0] * quad->across[0] + quad->across[1] * quad->across[1] +
			quad->across[2] * quad->across[2]) * wide * wide + 2.0f * twist;
	}
	for (index = 0; index < box_count; index++)
	{
		VkAabbPositionsKHR *box = &boxes[index], one;
		uint32_t member;

		effects_box(&effects.ordered[index * EFFECTS_CLUSTER], box);
		for (member = index * EFFECTS_CLUSTER + 1; member < count && member < (index + 1) * EFFECTS_CLUSTER;
			member++)
		{
			effects_box(&effects.ordered[member], &one);
			box->minX = fminf(box->minX, one.minX);
			box->minY = fminf(box->minY, one.minY);
			box->minZ = fminf(box->minZ, one.minZ);
			box->maxX = fmaxf(box->maxX, one.maxX);
			box->maxY = fmaxf(box->maxY, one.maxY);
			box->maxZ = fmaxf(box->maxZ, one.maxZ);
		}
	}
	return box_count;
}

/* the slot's structure of its box_count boxes (in its inputs) built in the
early commands (before the frame's draws, beside the scene's builds: no
barrier in lt2's work); when gpu_prep is nonzero, dispatches
lt2_effects_prepare.comp first to gather/reorder quads, compute spheres, and
reduce cluster AABBs directly on the GPU */
static void effects_build(struct effects_slot *slot, uint32_t quad_count, uint32_t box_count, int gpu_prep)
{
	VkAccelerationStructureInstanceKHR *instance;
	VkAccelerationStructureGeometryKHR bottom_geometry, top_geometry;
	VkAccelerationStructureBuildGeometryInfoKHR infos[2];
	VkAccelerationStructureBuildRangeInfoKHR bottom_range, top_range;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges;
	VkMemoryBarrier barrier;
	VkCommandBuffer commands;

	instance = (VkAccelerationStructureInstanceKHR *)((unsigned char *)slot->inputs.mapped +
		EFFECTS_BOXES * sizeof(VkAabbPositionsKHR));
	memset(instance, 0, sizeof(*instance));
	instance->transform.matrix[0][0] = instance->transform.matrix[1][1] = instance->transform.matrix[2][2] = 1.0f;
	instance->mask = EFFECTS_MASK;
	instance->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
	instance->accelerationStructureReference = slot->bottom_address;

	effects_bottom_geometry(&bottom_geometry, slot->inputs.address);
	effects_top_geometry(&top_geometry, slot->inputs.address + EFFECTS_BOXES * sizeof(VkAabbPositionsKHR));
	effects_build_info(&infos[0], VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &bottom_geometry);
	effects_build_info(&infos[1], VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &top_geometry);
	infos[0].dstAccelerationStructure = slot->bottom;
	infos[1].dstAccelerationStructure = slot->top;
	infos[1].flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
	if (slot->top_built)
	{
		infos[1].mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
		infos[1].srcAccelerationStructure = slot->top;
	}
	slot->top_built = 1;
	infos[0].scratchData.deviceAddress = infos[1].scratchData.deviceAddress =
		(slot->scratch.address + EFFECTS_SCRATCH_ALIGNMENT - 1) & ~(VkDeviceAddress)(EFFECTS_SCRATCH_ALIGNMENT - 1);
	memset(&bottom_range, 0, sizeof(bottom_range));
	bottom_range.primitiveCount = box_count;
	memset(&top_range, 0, sizeof(top_range));
	top_range.primitiveCount = 1;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;

	commands = xgpu_vulkan_early_commands();
	if (gpu_prep)
	{
		VkMemoryBarrier prep_barrier;
		uint32_t groups = (quad_count + EFFECTS_PREP_LOCAL_SIZE - 1u) / EFFECTS_PREP_LOCAL_SIZE;

		xgpu_vulkan_work_timed(commands, "lt2_effects_prepare.comp", 0);
		effects.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, effects.prep_pipeline);
		effects.bind_descriptor_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, effects.prep_pipeline_layout,
			0, 1, &slot->prep_set, 0, NULL);
		effects.push_constants(commands, effects.prep_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
			0, sizeof(quad_count), &quad_count);
		effects.dispatch(commands, groups, 1, 1);
		memset(&prep_barrier, 0, sizeof(prep_barrier));
		prep_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		prep_barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		prep_barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
		effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &prep_barrier, 0, NULL, 0, NULL);
		xgpu_vulkan_work_timed(commands, NULL, 1);
	}
	xgpu_vulkan_work_timed(commands, "lt2_effects_build", 0);
	ranges = &bottom_range;
	effects.build(commands, 1, &infos[0], &ranges);
	/* (the top level reads the bottom; their scratch is the same) */
	effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL, 0, NULL);
	ranges = &top_range;
	effects.build(commands, 1, &infos[1], &ranges);
	/* (built before lt2's kernels' rays read it: the compute stage alone,
	so the frame's draws, which read none of it, do not wait for it) */
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	effects.pipeline_barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	slot->serial = xgpu_vulkan_serial();
}

void xgpu_vulkan_lt2_effects_used(VkAccelerationStructureKHR structure)
{
	uint64_t serial;
	int k;

	if (!structure)
		return;
	serial = xgpu_vulkan_serial();
	for (k = 0; k < EFFECTS_SLOTS; k++)
		if (effects.slots[k].top == structure && effects.slots[k].serial < serial)
			effects.slots[k].serial = serial;
}

#define EFFECTS_DEDUP_BUCKETS 1024u
#define EFFECTS_DEDUP_CELL 2.0f

static int32_t effects_dedup_head[EFFECTS_DEDUP_BUCKETS];
static int32_t effects_dedup_next[EFFECTS_MOST];

static uint32_t effects_dedup_bucket(uint32_t tile, int32_t cx, int32_t cy, int32_t cz)
{
	uint32_t h = tile * 2654435761u ^ ((uint32_t)cx * 73856093u) ^
		((uint32_t)cy * 19349663u) ^ ((uint32_t)cz * 83492791u);

	return (h ^ (h >> 10)) & (EFFECTS_DEDUP_BUCKETS - 1u);
}

static void effects_dedup_insert(uint32_t index, uint32_t tile, const float middle[3])
{
	const float inv = 1.0f / EFFECTS_DEDUP_CELL;
	int32_t cx = (int32_t)floorf(middle[0] * inv);
	int32_t cy = (int32_t)floorf(middle[1] * inv);
	int32_t cz = (int32_t)floorf(middle[2] * inv);
	uint32_t b = effects_dedup_bucket(tile, cx, cy, cz);

	effects_dedup_next[index] = effects_dedup_head[b];
	effects_dedup_head[b] = (int32_t)index;
}

static int effects_dedup_matches(const struct xgpu_lt_effect *quad, uint32_t tile)
{
	const float inv = 1.0f / EFFECTS_DEDUP_CELL;
	int32_t bx = (int32_t)floorf(quad->middle[0] * inv - 0.5f);
	int32_t by = (int32_t)floorf(quad->middle[1] * inv - 0.5f);
	int32_t bz = (int32_t)floorf(quad->middle[2] * inv - 0.5f);
	uint32_t blend = (quad->flags >> XGPU_LT_EFFECT_BLEND_SHIFT) & 7u;
	uint32_t kind = quad->flags & 3u;
	int ox, oy, oz;

	for (oz = 0; oz <= 1; oz++)
		for (oy = 0; oy <= 1; oy++)
			for (ox = 0; ox <= 1; ox++)
			{
				int32_t idx = effects_dedup_head[effects_dedup_bucket(tile, bx + ox, by + oy, bz + oz)];

				while (idx >= 0)
				{
					const struct xgpu_lt_effect *d = &effects.frame_quads[idx];

					if ((d->flags >> XGPU_LT_EFFECT_TILE_SHIFT) == tile &&
						((d->flags >> XGPU_LT_EFFECT_BLEND_SHIFT) & 7u) == blend)
					{
						float dx = d->middle[0] - quad->middle[0];
						float dy = d->middle[1] - quad->middle[1];
						float dz = d->middle[2] - quad->middle[2];
						float d2 = dx * dx + dy * dy + dz * dz;

						if (d2 <= 0.25f * 0.25f || ((d->flags & 3u) == kind && d2 <= 1.0f * 1.0f))
							return 1;
					}
					idx = effects_dedup_next[idx];
				}
			}
	return 0;
}

void xgpu_vulkan_lt2_effects_begin_for(struct xgpu_vulkan_lt2_frame *frame, int need_structure)
{
	uint32_t *row = frame->common->lane[LT2_LANE_EFFECTS];
	const struct effects_set *sets = effects.sets[effects.current ^ 1];
	const float *eye = frame->pass->camera[0];
	float nearest = EFFECTS_EYE_NEAREST * EFFECTS_EYE_NEAREST;
	uint64_t completed = xgpu_vulkan_completed();
	const struct effects_set *direct_set = NULL, *draw_set = NULL, *chosen_set = NULL;
	struct effects_slot *slot = NULL;
	uint32_t g, tiled = 0, box_count, total_count = 0, direct_quads = 0, drawn_quads = 0, total_groups = 0;
	uint64_t direct_tile_mask[4] = { 0, 0, 0, 0 };
	int k;

	memset(row, 0, sizeof(frame->common->lane[0]));
	/* (the canonical PBR material table, in LT2_BUFFER_PBR_MATERIALS) */
	xgpu_vulkan_lt2_materials_frame(frame);
	effects.copy_count = 0;
	effects.chosen = NULL;
	effects.slot = -1;
	effects.frame_number++;
	if ((!need_structure && !effects_debug()) || frame->cut || !effects_make())
		return;
	/* Find current-frame 360-degree pre-pass effects (particles, particle systems, contrails,
	 * light volumes) AND prior-frame draw-captured shader_effect groups (lightning/elec beams,
	 * glow/glw!, antennas, weather, legacy .hrpl streams). Merge non-duplicate draw-captured
	 * quads alongside direct quads so Sentinel beams & glows are never dropped when direct_count > 0. */
	if (effects.direct_count > 0)
	{
		static int direct_on = -1;
		static unsigned direct_seen;
		if (xgpu_vulkan_lt2_settings_fresh(&direct_seen))
		{
			const char *env = getenv("HALO_LT2_EFFECTS_DIRECT");
			direct_on = !(env && *env && atoi(env) == 0);
		}
		if (direct_on)
		{
			float direct_nearest = EFFECTS_EYE_NEAREST * EFFECTS_EYE_NEAREST;
			for (k = 0; k < effects.direct_count; k++)
			{
				float dx = effects.direct[k].eye[0] - eye[0];
				float dy = effects.direct[k].eye[1] - eye[1];
				float dz = effects.direct[k].eye[2] - eye[2];
				float d2 = dx * dx + dy * dy + dz * dz;
				if (effects.direct[k].count && d2 < direct_nearest)
				{
					direct_nearest = d2;
					direct_set = &effects.direct[k];
				}
			}
		}
	}
	/* (the frame before's draw-captured set of this window: its eye's the nearest) */
	for (k = 0; k < effects.set_counts[effects.current ^ 1]; k++)
	{
		float dx = sets[k].eye[0] - eye[0], dy = sets[k].eye[1] - eye[1], dz = sets[k].eye[2] - eye[2];

		if (sets[k].count && dx * dx + dy * dy + dz * dz < nearest)
		{
			nearest = dx * dx + dy * dy + dz * dz;
			draw_set = &sets[k];
		}
	}
	chosen_set = direct_set ? direct_set : draw_set;
	/* (a slot the GPU is done with) */
	for (k = 0; chosen_set && k < EFFECTS_SLOTS && !slot; k++)
		if (effects.slots[k].serial <= completed)
		{
			effects.slot = k;
			slot = &effects.slots[k];
		}
	if (!slot)
		return;

	/* the atlas (in its slot before any dispatch: lt2's work names it once),
	each group's tile, the quads with their tiles */
	effects.atlas = xgpu_vulkan_lt2_image(effects.atlas, XGPU_VULKAN_FORMAT_RGBA8, EFFECTS_ACROSS * EFFECTS_TILE,
		EFFECTS_ACROSS * EFFECTS_TILE);
	if (!effects.atlas)
		return;
	if (direct_set)
	{
		if (draw_set)
			memset(effects_dedup_head, -1, sizeof(effects_dedup_head));
		direct_quads = direct_set->count;
		if (direct_quads > EFFECTS_MOST)
			direct_quads = EFFECTS_MOST;
		memcpy(effects.frame_quads, direct_set->quads, direct_quads * sizeof(struct xgpu_lt_effect));
		for (g = 0; g < direct_set->group_count; g++)
		{
			const struct effects_group *group = &direct_set->groups[g];
			uint32_t tile = effects_tile(group), index;

			if (tile < EFFECTS_TILES)
				direct_tile_mask[tile >> 6] |= 1ull << (tile & 63u);
			for (index = group->first; index < group->first + group->count && index < direct_quads; index++)
			{
				effects.frame_quads[index].flags = (effects.frame_quads[index].flags & 0xFFFFu) |
					tile << XGPU_LT_EFFECT_TILE_SHIFT;
				if (draw_set && tile < EFFECTS_TILES)
					effects_dedup_insert(index, tile, effects.frame_quads[index].middle);
			}
			if (tile != EFFECTS_TILE_NONE)
				tiled += group->count;
		}
		total_count = direct_quads;
		total_groups += direct_set->group_count;
	}
	if (draw_set && !direct_set)
	{
		drawn_quads = draw_set->count;
		if (drawn_quads > EFFECTS_MOST)
			drawn_quads = EFFECTS_MOST;
		memcpy(effects.frame_quads, draw_set->quads, drawn_quads * sizeof(struct xgpu_lt_effect));
		for (g = 0; g < draw_set->group_count; g++)
		{
			const struct effects_group *group = &draw_set->groups[g];
			uint32_t tile = effects_tile(group), index;

			for (index = group->first; index < group->first + group->count && index < drawn_quads; index++)
				effects.frame_quads[index].flags = (effects.frame_quads[index].flags & 0xFFFFu) |
					tile << XGPU_LT_EFFECT_TILE_SHIFT;
			if (tile != EFFECTS_TILE_NONE)
				tiled += group->count;
		}
		total_count = drawn_quads;
		total_groups += draw_set->group_count;
	}
	else if (draw_set && direct_set)
	{
		for (g = 0; g < draw_set->group_count && total_count < EFFECTS_MOST; g++)
		{
			const struct effects_group *group = &draw_set->groups[g];
			uint32_t tile = effects_tile(group), index;
			int tile_in_direct;

			if (tile >= EFFECTS_TILES)
				continue;
			tile_in_direct = (direct_tile_mask[tile >> 6] & (1ull << (tile & 63u))) != 0;
			for (index = group->first;
				index < group->first + group->count && index < draw_set->count && total_count < EFFECTS_MOST;
				index++)
			{
				const struct xgpu_lt_effect *q = &draw_set->quads[index];

				if (tile_in_direct && effects_dedup_matches(q, tile))
					continue;
				effects.frame_quads[total_count] = *q;
				effects.frame_quads[total_count].flags = (q->flags & 0xFFFFu) |
					tile << XGPU_LT_EFFECT_TILE_SHIFT;
				total_count++;
				drawn_quads++;
				tiled++;
			}
			total_groups++;
		}
	}
	if (!total_count)
		return;
	/* their order and boxes; the quads into the slot's buffer (no work reads
	it now: written at once); the structure */
	if (effects_gpu_prep() && effects_prep_make())
	{
		const uint64_t *sorted = effects_sort(total_count);
		uint32_t *order_out = slot->order_buf.mapped;
		uint32_t index;

		memcpy(slot->raw_quads.mapped, effects.frame_quads, total_count * sizeof(struct xgpu_lt_effect));
		for (index = 0; index < total_count; index++)
			order_out[index] = (uint32_t)sorted[index];
		box_count = (total_count + EFFECTS_CLUSTER - 1u) / EFFECTS_CLUSTER;
		effects_build(slot, total_count, box_count, 1);
	}
	else
	{
		box_count = effects_cluster(total_count, slot->inputs.mapped);
		xgpu_vulkan_buffer_write(slot->quads, 0, effects.ordered,
			total_count * (uint32_t)sizeof(struct xgpu_lt_effect), 1);
		xgpu_vulkan_buffer_write(slot->spheres, 0, effects.spheres,
			total_count * (uint32_t)sizeof(effects.spheres[0]), 1);
		effects_build(slot, total_count, box_count, 0);
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_EFFECTS, effects.atlas);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_EFFECTS, slot->quads);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_EFFECTS + 1, slot->spheres);
	xgpu_vulkan_lt2_set_effects_structure(frame, slot->top);
	effects.chosen = chosen_set;
	row[0] = total_count;
	memcpy(&row[1], chosen_set->eye, sizeof(float) * 3);
	if (!effects.said || (effects_debug() && effects.frame_number % 600 == 0))
		host_logf(HOST_LOG_INFO, "vulkan: lt2 effects: %u quads (%u direct, %u drawn) in %u groups (%u with their bitmap's tile), %u boxes, "
			"%d tiles to make", total_count, direct_quads, drawn_quads, total_groups, tiled, box_count, effects.copy_count);
	effects.said = 1;
}

void xgpu_vulkan_lt2_effects_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	xgpu_vulkan_lt2_effects_begin_for(frame, 1);
}

void xgpu_vulkan_lt2_effects_slots(struct xgpu_vulkan_lt2_frame *frame)
{
	struct effects_slot *slot = effects.chosen && effects.slot >= 0 ? &effects.slots[effects.slot] : NULL;

	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_EFFECTS, slot ? slot->quads : NULL);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_EFFECTS + 1, slot ? slot->spheres : NULL);
	xgpu_vulkan_lt2_materials_frame(frame);
}

void xgpu_vulkan_lt2_effects_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3] = { EFFECTS_TILE / 8u, EFFECTS_TILE / 8u, 1u }, own[4];
	int written = LT2_IMAGE_OWN_EFFECTS, k;

	/* (the frame kept for the visibility tests' rays drawn after it) */
	xgpu_vulkan_lt2_visibility_keep(frame);
	/* (a reload's atlas kernel drawn from now: every tile copied again with
	it, found again as its texture is next used) */
	{
		static const char *const atlas[] = { "lt2_effects_atlas.comp" };
		unsigned stamp = xgpu_vulkan_lt2_kernels_stamp(atlas, 1);

		if (stamp != effects.atlas_stamp)
		{
			effects.atlas_stamp = stamp;
			for (k = 0; k < (int)EFFECTS_TILES; k++)
				effects.tiles[k].stamp = 0;
			memset(effects.tile_hash, 0, sizeof(effects.tile_hash));
		}
	}
	/* (the structure, the quads and the atlas in their slots since the
	frame's begin; here the new tiles' copies alone, each its source in the
	slot after the atlas, then out of it) */
	if (!effects.chosen || !effects.copy_count)
		return;
	memset(own, 0, sizeof(own));
	for (k = 0; k < effects.copy_count; k++)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_EFFECTS + 1, effects.copies[k].image);
		own[0] = effects.copies[k].tile;
		/* (not made: found again, and made, by a later frame) */
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_effects_atlas.comp", groups, own, sizeof(own), &written, 1))
		{
			uint32_t tile = effects.copies[k].tile;

			if (effects.tiles[tile].stamp)
				effects_tile_hash_remove(effects.tiles[tile].stamp, tile);
			effects.tiles[tile].stamp = 0;
		}
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_EFFECTS + 1, NULL);
	effects.copy_count = 0;
}

void xgpu_vulkan_lt2_effects_debug(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3];
	int written = LT2_IMAGE_REFLECT;

	if (xgpu_vulkan_pt_sources_only() || effects_debug() <= 0 || !frame->reflect)
		return;
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_effects_debug.comp", groups, NULL, 0, &written, 1);
}

void xgpu_vulkan_lt2_effects_prep_prepare(void)
{
	if (effects_gpu_prep() && effects_make())
		(void)effects_prep_make();
}

void xgpu_vulkan_lt2_effects_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_visibility_rays.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_sun_vis.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_bloom_down.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_bloom_down.comp@1");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_bloom_down.comp@2");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_bloom_down.comp@3");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_bloom_down.comp@4");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_bloom_up.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_sun_flare.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_weather_roof.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_weather_wet_albedo.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pbr_blood.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_weather_precip.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volumetric_blasts.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volumetric_blasts_upsample.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volumetric_effects.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_effects_atlas.comp");
	xgpu_vulkan_lt2_effects_prep_prepare();
	if (effects_debug() > 0)
		xgpu_vulkan_lt2_kernel_prepare("lt2_effects_debug.comp");
}
