/*
XGPU_VULKAN_RT.C

display.ambient_occlusion "ray_traced" in the Vulkan backend (docs/world-ao.md,
"Hardware ray queries"; xgpu_stream.h's WORLD_AO_MESH and _INSTANCES): the
ray-traced scene's acceleration structures, which the occlusion's pass reads
with ray queries (VK_KHR_ray_query, VK_KHR_acceleration_structure) where the
device has them (the core asks for them as it makes the device and starts
this file: xgpu_vulkan_rt_create).

- Each mesh is a bottom-level structure, built once (fast to trace): its
  triangles kept as they come and built at the next frame's scene with any
  others that came, in one call, then let go of. The small ones live in
  large buffers of their own (a map's few hundred, never one allocation
  each), let go of together with the meshes (id 0, a map's end). One of
  RT_OWN_TRIANGLES or more (a level's) has a buffer of its own and is
  compacted once built (its compacted size read a few frames later, never
  waited for, then copied into a buffer of that size, the first let go
  of), so that it can be let go of alone (xgpu_vulkan_rt_mesh_release: the
  level's collision mesh once its render mesh is in the scene).
- The frame's instances are a top-level structure, built again (fast to
  build) before the pass that first reads them: three in turn, each written
  only once the GPU is done with the work that read it. An instance whose
  mesh never came, or whose owner, kind or transform is out of bounds, is
  left out. Its flags: the structure's triangles opaque and either way
  facing; an object's not opaque (so that the pass leaves a pixel's own
  out) and facing front where wound counterclockwise seen from outside
  (HALO_VULKAN_RT_FLIP=1 turns that, to check it).
- The builds go in the early commands (xgpu_vulkan_early_commands), before
  the submission's draws, which the main commands' first barrier orders
  after them; they never end a pass.
- Until a scene is built, the draws' occlusion set names an empty one.
- A skinned mesh (a biped's: its joints blend two nodes) has no structure
  of its own: its rest vertices go into the rest buffer, its nodes' default
  inverses are kept, and each object of it (its key's) has its own. The
  game sends an object's node frames only as they change; its skinning
  transforms are made from them here (the first node's inverse, the node,
  its default inverse), and it is skinned in the early commands by a
  compute pass (xgpu_spirv_rt_skin: the game's linear blend of two nodes)
  into the output buffer (each vertex's position, normal and tangent:
  what its structure is built from and what a hit on it reads, the hit
  sets' binding 2, its first word in the instance's scene record:
  lt/hit_skinned.glsl), then built once (allowing updates) and refit from
  then on, never built again while its mesh is the same. An object whose
  skinning is what it was last skinned in is neither skinned nor refit. One
  the instances no longer name is let go of. The skinning's and refits' GPU
  time is logged every RT_SKIN_LOGGED frames.
- The scene (the top level) is built again only when the instances change:
  the game sends the whole list as its set changes and the moved instances'
  transforms otherwise (WORLD_AO_MESH _INSTANCE_MOVES), and nothing on a
  frame where nothing moved; a skinned object refit, a mesh built or
  compacted builds it again too. It is always built whole (NVIDIA's advice
  at a few hundred instances: a rebuild is cheap and keeps it tight).
- What a ray's hit reads (docs/rt-plan/1-geometry.md, "Per-hit data"):
  the hit table, one storage buffer (host-visible, its words kept beside
  it to grow it), and the textures' slots, a bindless array of
  XGPU_WORLD_RT_TEXTURES (their images found again each frame, which keeps
  them in the texture cache; the empty ones a white stand-in), both in the
  hit set (XGPU_VULKAN_SET_RT_HITS), written again only as they change.
  The table: each mesh's record (RT_HIT_MESH: its corners', attributes' and
  triangles' materials' words and its opaque triangles' count; its data
  its corners, its attributes, its triangles' materials and its vertices'
  positions (three floats each, its own space) in turn; a mesh of
  triangles' all 0), each material's (RT_HIT_MATERIAL: xgpu_stream.h's
  struct xgpu_world_rt_material, sixteen words), each material's
  evaluation (RT_HIT_EVAL: struct xgpu_world_rt_material_eval, 32 words)
  and its animated values (RT_HIT_EVAL_FRAME: _frame, 8 words), then the
  meshes' data. An
  instance names its mesh by its shader binding table offset, which ray
  queries have no other use for. Everything there is checked as it comes
  (every corner, material and slot in range), so the shaders read it
  unchecked. Nothing is taken out of it until the map's end, which makes
  another (the GPU may still read the last frames' meshes).
- A build with a mesh of RT_LOGGED_TRIANGLES or more (the level's) is
  logged: its meshes, triangles, structures' and scratch's bytes, the
  meshes' storage so far, and its GPU time where the queue has timestamps
  (read a few frames later, never waited for).

Render thread alone, as the core.
*/


/* Host bindless texture pool start (contract checked by tools/test_asset_manifest.py) */
#define RT_HOST_TEX_FIRST 640u
#include "xgpu_vulkan_rt_internal.h"

struct rt_state rt;

/* ---------- memory */


static int rt_memory_type(uint32_t bits, VkMemoryPropertyFlags wanted)
{
	/* Prefer cached memory types (avoid VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD = 0x80).
	When pure device-local memory is requested (not host-visible), prefer non-host-visible
	VRAM first so discrete GPUs do not place device-only buffers in BAR/WC memory; UMA
	devices fall through to the host-visible device-local type. */
	uint32_t index;

	if ((wanted & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && !(wanted & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
	{
		for (index = 0; index < rt.memory.memoryTypeCount; index++)
		{
			VkMemoryPropertyFlags flags = rt.memory.memoryTypes[index].propertyFlags;

			if ((bits & (1u << index)) && (flags & wanted) == wanted &&
				!(flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | 0x00000080u)))
				return (int)index;
		}
	}
	for (index = 0; index < rt.memory.memoryTypeCount; index++)
	{
		VkMemoryPropertyFlags flags = rt.memory.memoryTypes[index].propertyFlags;

		if ((bits & (1u << index)) && (flags & wanted) == wanted && !(flags & 0x00000080u))
			return (int)index;
	}
	for (index = 0; index < rt.memory.memoryTypeCount; index++)
	{
		if ((bits & (1u << index)) && (rt.memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			return (int)index;
	}
	return -1;
}

/* the blocks: a buffer no larger than a quarter of RT_BLOCK_BYTES is bound
into a range of one (each vkAllocateMemory a system call and the driver's
bookkeeping, a few milliseconds over the first frames of a map whose every
mesh, skinned object, micromap and build's temporaries had their own); a
larger one has its memory to itself, as the backend's images do
(xgpu_vulkan.c's memory_for). A block is the meshes' storage chunks' size
(RT_CHUNK_BYTES), allocated with device addresses and mapped whole where its
type is host-visible; a block emptied is let go of unless it is its type's
last, so the temporaries made and let go of every build come and go in a
kept one. Ranges start at multiples of their buffer's alignment and of 256
bytes, the offset Vulkan asks of an acceleration structure or micromap in
its buffer (VkAccelerationStructureCreateInfoKHR's offset), so a range's
start is as good as a buffer's own memory's */
#define RT_BLOCK_BYTES RT_CHUNK_BYTES
#define RT_BLOCK_ALIGNMENT ((VkDeviceSize)256)

/* (a free range into the block's list, merged with its neighbours where
they touch; 0 if the list could not grow: the range is lost to the block
until it is let go of) */
static int rt_block_give(struct rt_block *block, VkDeviceSize offset, VkDeviceSize size)
{
	uint32_t at = 0;

	while (at < block->free_count && block->free[at].offset < offset)
		at++;
	if (at > 0 && block->free[at - 1].offset + block->free[at - 1].size == offset)
	{
		block->free[at - 1].size += size;
		if (at < block->free_count && block->free[at - 1].offset + block->free[at - 1].size == block->free[at].offset)
		{
			block->free[at - 1].size += block->free[at].size;
			memmove(&block->free[at], &block->free[at + 1], (block->free_count - at - 1) * sizeof(block->free[0]));
			block->free_count--;
		}
		return 1;
	}
	if (at < block->free_count && offset + size == block->free[at].offset)
	{
		block->free[at].offset = offset;
		block->free[at].size += size;
		return 1;
	}
	if (block->free_count == block->free_capacity)
	{
		uint32_t capacity = block->free_capacity ? block->free_capacity * 2 : 16;
		struct rt_range *grown = realloc(block->free, capacity * sizeof(*grown));

		if (!grown)
			return 0;
		block->free = grown;
		block->free_capacity = capacity;
	}
	memmove(&block->free[at + 1], &block->free[at], (block->free_count - at) * sizeof(block->free[0]));
	block->free[at].offset = offset;
	block->free[at].size = size;
	block->free_count++;
	return 1;
}

/* a range of size bytes at alignment in the block (first fit): its offset,
or VK_WHOLE_SIZE if it has none */
static VkDeviceSize rt_block_take(struct rt_block *block, VkDeviceSize size, VkDeviceSize alignment)
{
	uint32_t index;

	for (index = 0; index < block->free_count; index++)
	{
		struct rt_range range = block->free[index];
		VkDeviceSize start = (range.offset + alignment - 1) & ~(alignment - 1);

		if (start + size > range.offset + range.size)
			continue;
		/* (the range becomes what is left before and after it) */
		memmove(&block->free[index], &block->free[index + 1], (block->free_count - index - 1) * sizeof(block->free[0]));
		block->free_count--;
		if (start > range.offset)
			(void)rt_block_give(block, range.offset, start - range.offset);
		if (start + size < range.offset + range.size)
			(void)rt_block_give(block, start + size, range.offset + range.size - (start + size));
		return start;
	}
	return VK_WHOLE_SIZE;
}

/* a new block of the memory type (NULL if it cannot be had) */
static struct rt_block *rt_block_make(uint32_t type)
{
	VkMemoryAllocateFlagsInfo flags;
	VkMemoryAllocateInfo allocate;
	struct rt_block *block = calloc(1, sizeof(*block));

	if (!block)
		return NULL;
	memset(&flags, 0, sizeof(flags));
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &flags;
	allocate.allocationSize = RT_BLOCK_BYTES;
	allocate.memoryTypeIndex = type;
	if (rt.allocate(rt.device, &allocate, NULL, &block->memory) != VK_SUCCESS)
	{
		free(block);
		return NULL;
	}
	if ((rt.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
		rt.map(rt.device, block->memory, 0, VK_WHOLE_SIZE, 0, &block->mapped) != VK_SUCCESS)
	{
		rt.free_memory(rt.device, block->memory, NULL);
		free(block);
		return NULL;
	}
	block->size = RT_BLOCK_BYTES;
	block->type = type;
	if (!rt_block_give(block, 0, RT_BLOCK_BYTES))
	{
		rt.free_memory(rt.device, block->memory, NULL);
		free(block);
		return NULL;
	}
	block->next = rt.blocks;
	rt.blocks = block;
	return block;
}

static void rt_block_free(struct rt_block *block)
{
	struct rt_block **link;

	for (link = &rt.blocks; *link; link = &(*link)->next)
	{
		if (*link == block)
		{
			*link = block->next;
			break;
		}
	}
	rt.free_memory(rt.device, block->memory, NULL);
	free(block->free);
	free(block);
}

/* the buffer bound into a range of a block of the memory type (one made
where none has room, if make), mapped where host asks it; 0 if none */
static int rt_block_bind(uint32_t type, int make, const VkMemoryRequirements *requirements, int host,
	struct rt_buffer *buffer)
{
	VkDeviceSize alignment = requirements->alignment > RT_BLOCK_ALIGNMENT ? requirements->alignment :
		RT_BLOCK_ALIGNMENT, offset = VK_WHOLE_SIZE;
	struct rt_block *block;

	for (block = rt.blocks; block; block = block->next)
	{
		if (block->type == type && (!host || block->mapped) &&
			(offset = rt_block_take(block, requirements->size, alignment)) != VK_WHOLE_SIZE)
			break;
	}
	if (!block && make)
	{
		block = rt_block_make(type);
		if (block && host && !block->mapped)
			block = NULL;
		else if (block && (offset = rt_block_take(block, requirements->size, alignment)) == VK_WHOLE_SIZE)
			block = NULL;
	}
	if (!block)
		return 0;
	if (rt.bind(rt.device, buffer->buffer, block->memory, offset) != VK_SUCCESS)
	{
		(void)rt_block_give(block, offset, requirements->size);
		return 0;
	}
	buffer->block = block;
	buffer->memory = block->memory;
	buffer->offset = offset;
	buffer->taken = requirements->size;
	buffer->mapped = block->mapped ? (unsigned char *)block->mapped + offset : NULL;
	return 1;
}

/* a buffer of size bytes for usage (and its device address), in memory of
its own: host (RT_HOST_NEAR, RT_HOST or 0) host-visible or the device's; 0
if it cannot be. RT_HOST_NEAR: one the CPU writes and the GPU reads every
frame (the hit table, the rest vertices, the skinning's frames, a skinned
mesh's corners, the scenes' instances), in the device's own memory the CPU
writes through the BAR where there is some with room (xgpu_vulkan_bar_type:
a resizable BAR's, within its heap's budget), read by the GPU from its own
memory rather than across the bus; elsewhere, or where it cannot be had,
the host's as RT_HOST. That memory is write-combined and uncached: the CPU
writes it in order and never reads it (a copy of its own kept where it
reads the words again: the hit table's, the rest vertices') */
int rt_buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, struct rt_buffer *buffer)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateFlagsInfo flags;
	VkMemoryAllocateInfo allocate;
	VkBufferDeviceAddressInfo address;
	VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	int type, bar, chosen_type = -1, near = host == RT_HOST_NEAR || host == RT_HOST_NEAR_CACHED;
	const VkMemoryPropertyFlags cached_coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

	memset(buffer, 0, sizeof(*buffer));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (rt.create_buffer(rt.device, &info, NULL, &buffer->buffer) != VK_SUCCESS)
		return 0;
	rt.requirements(rt.device, buffer->buffer, &requirements);
	if (host == RT_HOST_NEAR_CACHED)
	{
		/* On UMA / non-BAR devices where BAR is not used, prefer cached coherent
		memory (device-local first, then GTT/system WB) so CPU reads hit L3/DRAM
		directly without needing a 64 MB heap shadow mirror. */
		type = rt_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | cached_coherent);
		if (type < 0)
			type = rt_memory_type(requirements.memoryTypeBits, cached_coherent);
		if (type < 0)
			type = rt_memory_type(requirements.memoryTypeBits,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}
	else
	{
		type = rt_memory_type(requirements.memoryTypeBits, host ?
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	}
	if (type < 0 && !host)
		type = rt_memory_type(requirements.memoryTypeBits, 0);
	memset(&flags, 0, sizeof(flags));
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &flags;
	allocate.allocationSize = requirements.size;
	/* (a smaller one in a block: RT_HOST_NEAR's in a bar block with room,
	or a new one the heap's budget has room for, else in one of the type's;
	never with HALO_RT_STRICT_MEMORY) */
	if (requirements.size <= RT_BLOCK_BYTES / 4 && !rt.strict_memory)
	{
		bar = near ? xgpu_vulkan_bar_type(0) : -1;
		if (bar >= 0 && (requirements.memoryTypeBits & (1u << bar)) &&
			rt_block_bind((uint32_t)bar, xgpu_vulkan_bar_type(RT_BLOCK_BYTES) == bar, &requirements, host, buffer))
		{
			result = VK_SUCCESS;
			chosen_type = bar;
		}
		else if (type >= 0 && rt_block_bind((uint32_t)type, 1, &requirements, host, buffer))
		{
			result = VK_SUCCESS;
			chosen_type = type;
		}
		if (result == VK_SUCCESS)
		{
			memset(&address, 0, sizeof(address));
			address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
			address.buffer = buffer->buffer;
			buffer->address = rt.buffer_address(rt.device, &address);
			buffer->size = size;
			buffer->host_cached = host && chosen_type >= 0 &&
				(rt.memory.memoryTypes[chosen_type].propertyFlags & cached_coherent) == cached_coherent;
			return 1;
		}
	}
	bar = near ? xgpu_vulkan_bar_type(requirements.size) : -1;
	if (bar >= 0 && (requirements.memoryTypeBits & (1u << bar)))
	{
		allocate.memoryTypeIndex = (uint32_t)bar;
		result = rt.allocate(rt.device, &allocate, NULL, &buffer->memory);
		if (result == VK_SUCCESS)
			chosen_type = bar;
	}
	if (result != VK_SUCCESS && type >= 0)
	{
		allocate.memoryTypeIndex = (uint32_t)type;
		result = rt.allocate(rt.device, &allocate, NULL, &buffer->memory);
		if (result == VK_SUCCESS)
			chosen_type = type;
	}
	if (result != VK_SUCCESS)
	{
		rt.destroy_buffer(rt.device, buffer->buffer, NULL);
		memset(buffer, 0, sizeof(*buffer));
		return 0;
	}
	if (rt.bind(rt.device, buffer->buffer, buffer->memory, 0) != VK_SUCCESS ||
		(host && rt.map(rt.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped) != VK_SUCCESS))
	{
		rt.destroy_buffer(rt.device, buffer->buffer, NULL);
		rt.free_memory(rt.device, buffer->memory, NULL);
		memset(buffer, 0, sizeof(*buffer));
		return 0;
	}
	memset(&address, 0, sizeof(address));
	address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	address.buffer = buffer->buffer;
	buffer->address = rt.buffer_address(rt.device, &address);
	buffer->size = size;
	buffer->host_cached = host && chosen_type >= 0 &&
		(rt.memory.memoryTypes[chosen_type].propertyFlags & cached_coherent) == cached_coherent;
	return 1;
}

void rt_buffer_free(struct rt_buffer *buffer)
{
	struct rt_block *block = buffer->block, *other;

	if (buffer->buffer)
		rt.destroy_buffer(rt.device, buffer->buffer, NULL);
	if (block)
	{
		/* (its range given back; a block emptied let go of, unless it is
		its type's last) */
		(void)rt_block_give(block, buffer->offset, buffer->taken);
		if (block->free_count == 1 && block->free[0].size == block->size)
		{
			for (other = rt.blocks; other && (other == block || other->type != block->type); other = other->next)
				;
			if (other)
				rt_block_free(block);
		}
	}
	else if (buffer->memory)
		rt.free_memory(rt.device, buffer->memory, NULL);
	memset(buffer, 0, sizeof(*buffer));
}

/* ---------- garbage: let go of once the GPU is past the work recorded now */

void rt_garbage_collect(void)
{
	uint64_t done = xgpu_vulkan_completed();
	uint32_t index = 0;

	while (index < rt.garbage_count)
	{
		struct rt_garbage *item = &rt.garbage[index];

		/* (a structure the scene current as it was let go of may name: kept
		while that scene is still the current one, which the passes read
		until the next build, and then until the GPU is past its last
		reader (#1765). A scene not built again for RT_NAMED_HELD
		submissions (no pass that traces drawn) is no longer handed out, the
		empty one in its place until the next build, so nothing is held for
		long) */
		if (item->scene && item->generation == rt.scene_generation && done >= item->serial + RT_NAMED_HELD)
		{
			rt.current = -1;
	rt.root_latch_frame = UINT64_MAX;
			rt.scene_generation++;
			rt.given_new = 1;
		}
		if (item->serial > done || (item->scene && (item->generation == rt.scene_generation ||
			rt.scenes[item->scene - 1].used > done)))
		{
			index++;
			continue;
		}
		if (item->structure)
			rt.destroy(rt.device, item->structure, NULL);
		if (item->micromap)
			rt.destroy_micromap(rt.device, item->micromap, NULL);
		rt_buffer_free(&item->buffer);
		rt.garbage[index] = rt.garbage[--rt.garbage_count];
	}
}

void rt_garbage_add(const struct rt_buffer *buffer, VkAccelerationStructureKHR structure)
{
	struct rt_garbage *item;

	if (rt.garbage_count == rt.garbage_capacity)
	{
		uint32_t capacity = rt.garbage_capacity ? rt.garbage_capacity * 2 : 64;
		struct rt_garbage *grown = realloc(rt.garbage, capacity * sizeof(*grown));

		/* (none: waited for, then let go of now) */
		if (!grown)
		{
			xgpu_vulkan_wait(xgpu_vulkan_fence());
			if (structure)
				rt.destroy(rt.device, structure, NULL);
			if (buffer)
			{
				struct rt_buffer copy = *buffer;

				rt_buffer_free(&copy);
			}
			return;
		}
		rt.garbage = grown;
		rt.garbage_capacity = capacity;
	}
	item = &rt.garbage[rt.garbage_count++];
	memset(item, 0, sizeof(*item));
	item->serial = xgpu_vulkan_serial();
	if (buffer)
		item->buffer = *buffer;
	item->structure = structure;
}

/* a mesh's or skinned object's structure let go of: as rt_garbage_add, and
kept past its submission while the current scene, which may name it, is
current (the scene is built again only at the next xgpu_vulkan_rt_build,
and is handed out until then, in later submissions too), then until the
GPU is past that scene's last reader. Let go of by the serial alone, a
structure the current scene names was read freed: a page fault (#1765) */
void rt_garbage_add_named(const struct rt_buffer *buffer, VkAccelerationStructureKHR structure)
{
	uint32_t at = rt.garbage_count;

	rt_garbage_add(buffer, structure);
	if (rt.garbage_count == at + 1 && rt.current >= 0)
	{
		rt.garbage[at].scene = (uint32_t)rt.current + 1u;
		rt.garbage[at].generation = rt.scene_generation;
	}
}


/* ---------- the store's lattice (lt2's bake: xgpu_vulkan_lt2_bake.c,
lt/lt2_bake.glsl; ~/dev/rt2-live-bake-design.md)

The still world's light on the level's structure, a lattice of texels on
each of its triangles whose material has a lightmap page (the surfaces
the level's makers lit; never a texel of it read). Shared out as the
level's makers shared their lightmap's texels: each triangle's spacing
the same scale lambda of its own lightmap texel's side (its area over
its texels on its page: its UV area times the page's width and height,
the sizes the engine sends, xgpu_vulkan_rt_lightmap_size), lambda the
least whose texels fit the bake's (xgpu_vulkan_rt_store_lattice). So b30's ocean
backdrop (125 m a lightmap texel) stays coarse and its island (2-4 m)
and a10's rooms (under 1.5 m) take the texels. Where a page's size is not
known (a recording made before the engine sent them), one world spacing
for every lit triangle, a triangle's subdivisions at most
RT_STORE_BACKDROP_R (the backdrop's few vast triangles: b30's 53 ocean
ones, ~1.3 km a side, a coarse lattice), made again by the sizes once
they come */

/* the lattice's header in the hit table: mesh 0's record (no mesh has id 0,
xgpu_vulkan_rt_mesh_indexed): the triangles' table's word, the mesh, its
triangles, its texels (lt/lt2_bake.glsl's); the table a word a triangle,
then the edges' table, three words a triangle (rt_store_edges) */
#define RT_STORE_HEADER (RT_HIT_MESH + 0u)
/* the most subdivisions a triangle's side takes (its table word's low 10
bits; its first texel the 22 above, so 4M texels at most) */
#define RT_STORE_MOST_R 1023u
#define RT_STORE_MOST_TEXELS (1u << 22)
/* (one world spacing, the lightmap's sizes not known) the most
subdivisions a triangle takes: its texels at most 2,145, a 1.3 km
backdrop triangle ~20 m a texel; never reached by the playable world's
triangles at the spacings the budget gives (b30: under ~0.6 m a texel
where a triangle is under ~40 m) */
#define RT_STORE_BACKDROP_R 64u

/* (lt2's bake's own timing, xgpu_vulkan_lt2_bake.c: a timestamp's
nanoseconds on the queue, 0 none) */
float xgpu_vulkan_rt_timestamp_period(void);
float xgpu_vulkan_rt_timestamp_period(void)
{
	return rt.ready ? rt.timestamp_period : 0.0f;
}

/* the lattice's header written (words at RT_STORE_HEADER + at): in the
mapped hit table, in place, which the submitted frames' kernels read as
they run (lt/lt2_bake.glsl's lt2_bake_point: the triangles' table, their
texels in the bake's buffer bound with them), so once the GPU is past them:
a frame before the change read with the new lattice indexes its bake's
buffer by another BSP's triangles, past its end where that lattice has
more texels. A lattice changes at a BSP's switch and a map's end alone */
static void rt_store_header_write(uint32_t at, const uint32_t *words, uint32_t count)
{
	uint64_t submitted = xgpu_vulkan_serial() - 1u;

	if (!memcmp(rt.hit_words + RT_STORE_HEADER + at, words, (size_t)count * 4u))
		return;
	if (submitted)
		xgpu_vulkan_wait(submitted);
	rt_hit_write(RT_STORE_HEADER + at, words, count);
}

static void rt_terrain_release_clutter_meshes(void);

/* the lattice let go of (its structure's mesh gone, the map's end): its
header says none */
/* Serial of the first frame that latched RT_STORE_HEADER via metadata-only bind
 * on a fresh map load (0 until latched, cleared on full map unload, preserved across
 * mid-level BSP switches). Deferring structure glow preload on this single latch frame
 * guarantees lt2_bake_hold never drops the loading screen on Frame 1 (where pt_wait_lattice
 * skipped VisBuf/BSP while sky & ocean drew), so Frame 2 finishes VisBuf + DLSS-RR +
 * terrain subdivision behind the loading screen with zero sky+ocean island pop-in. */
static uint64_t rt_store_map_first_serial;

void rt_store_forget(void)
{
	static const uint32_t none[4] = { 0u, 0u, 0u, 0u };

	if (rt.hit_words && rt.hit_buffer.mapped && rt.hit_used >= RT_HIT_DATA)
		rt_store_header_write(0u, none, 4u);
	rt.store_mesh = rt.store_texels = rt.store_most = 0;
	rt_store_map_first_serial = 0;
	rt.hit_version++;
	xgpu_vulkan_scenery_reset();
	xgpu_vulkan_terrain_reset();
	rt_terrain_release_clutter_meshes();
	rt.clutter_mat_uploaded = 0;
	rt.terrain_scenery_seen_bsp = 0u;
}

/* Lightweight BSP-switch transition within the same map: clears stale store_mesh
 * before terrain/scene/bake run on the new BSP's first frame while preserving
 * map-wide static clutter prototypes, decoded base textures, and subdivided BSP cache. */
static void rt_store_forget_bsp_switch(void)
{
	static const uint32_t none[4] = { 0u, 0u, 0u, 0u };

	if (rt.hit_words && rt.hit_buffer.mapped && rt.hit_used >= RT_HIT_DATA)
		rt_store_header_write(0u, none, 4u);
	rt.store_mesh = rt.store_texels = rt.store_most = 0;
	rt.hit_version++;
	xgpu_vulkan_scenery_reset();
	xgpu_vulkan_terrain_bsp_switch();
	rt.clutter_inst_count = 0u;
	rt.clutter_built_count = 0u;
	rt.clutter_trail_active_word = 0u;
	rt.clutter_inst_gen++;
	rt.terrain_scenery_seen_bsp = 0u;
}

/* a lattice of r subdivisions' texels */
static uint64_t rt_store_points(uint32_t r)
{
	return (uint64_t)(r + 1u) * (r + 2u) / 2u;
}

/* a triangle's subdivisions at spacing lambda: its longest side over
lambda, at least 1 (its corners), at most RT_STORE_BACKDROP_R; 0 where
it is not lit by its makers (lit 0: no lightmap page) */
static uint32_t rt_store_r(float longest, float texel, double lambda, int by_lightmap)
{
	double r;

	if (!(texel > 0.0f))
		return 0u;
	r = ceil((double)longest / (lambda * (double)texel));
	return r < 1.0 ? 1u : r > (double)(by_lightmap ? RT_STORE_MOST_R : RT_STORE_BACKDROP_R) ?
		(by_lightmap ? RT_STORE_MOST_R : RT_STORE_BACKDROP_R) : (uint32_t)r;
}

/* the structure's mesh the store is of: a structure instance at the
world's own place (its BSP: world_rt.c's first instance, its transform
the identity; the scenery's placements are structure instances too,
placed) whose mesh has attributes in the hit table, the largest such; 0
none */
uint32_t rt_store_structure(void)
{
	static const float identity[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f, 0.0f } };
	uint32_t index, best = 0, most = 0;

	if (!rt.hit_words)
		return 0;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;

		if (given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || !mesh || !mesh->indexed || mesh->skinned ||
			memcmp(given->transform, identity, sizeof(identity)) ||
			!rt.hit_words[RT_HIT_MESH + given->mesh * 4u + 1u] || mesh->count <= most)
			continue;
		best = given->mesh;
		most = mesh->count;
	}
	return best;
}

/* the store's layout's inputs for mesh id: each triangle's longest side
(world units) into longest, and into lit 1 where its makers lit it (a
lightmap page, its layout's area on it not 0), else 0. FALSE: none */
static int rt_store_sides(uint32_t id, float *longest, float *texel, int *by_lightmap)
{
	const struct rt_mesh *mesh = rt.meshes[id];
	const uint32_t *record = rt.hit_words + RT_HIT_MESH + id * 4u;
	uint32_t corners = record[0], attributes = record[1], materials = record[2];
	uint32_t positions = materials + (mesh->count + 1u) / 2u, t;

	*by_lightmap = 1;
	for (t = 0; t < mesh->count; t++)
	{
		float p[3][3], uv[3][2], e[3][3], cross[3], area, uv_area;
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, slot, c, k;

		for (c = 0; c < 3; c++)
		{
			uint32_t v = rt.hit_words[corners + t * 3u + c], packed = rt.hit_words[attributes + v * 6u + 4u];

			memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
			uv[c][0] = (float)(int16_t)(packed & 0xFFFFu) / 32767.0f;
			uv[c][1] = (float)(int16_t)(packed >> 16) / 32767.0f;
		}
		for (c = 0; c < 3; c++)
		{
			for (k = 0; k < 3; k++)
				e[c][k] = p[(c + 1u) % 3u][k] - p[c][k];
		}
		longest[t] = 0.0f;
		for (c = 0; c < 3; c++)
		{
			float length = sqrtf(e[c][0] * e[c][0] + e[c][1] * e[c][1] + e[c][2] * e[c][2]);

			if (length > longest[t])
				longest[t] = length;
		}
		cross[0] = e[0][1] * e[1][2] - e[0][2] * e[1][1];
		cross[1] = e[0][2] * e[1][0] - e[0][0] * e[1][2];
		cross[2] = e[0][0] * e[1][1] - e[0][1] * e[1][0];
		area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
		uv_area = 0.5f * fabsf((uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[2][0] - uv[0][0]) *
			(uv[1][1] - uv[0][1]));
		slot = material < XGPU_WORLD_RT_MATERIALS && rt.hit_materials[material] ? rt.materials_kept[material].lightmap : 0u;
		/* (lit by its makers: a lightmap page and a layout of its own on it;
		its lightmap texel's side where its page's size is known: the
		square root of its area over its texels there, its UV area times
		the page's width and height, Bungie's own share) */
		texel[t] = 0.0f;
		if (slot && slot < XGPU_WORLD_RT_TEXTURES && uv_area > 0.0f && area > 0.0f && isfinite(area))
		{
			uint32_t width, height;

			if (xgpu_vulkan_rt_lightmap_size(slot, &width, &height) && width && height)
				texel[t] = sqrtf(area / (uv_area * (float)width * (float)height));
			else
			{
				texel[t] = 1.0f;
				*by_lightmap = 0;
			}
		}
	}
	/* (one unknown page: every lit triangle by one spacing) */
	if (!*by_lightmap)
	{
		for (t = 0; t < mesh->count; t++)
			texel[t] = texel[t] > 0.0f ? 1.0f : 0.0f;
	}
	return 1;
}

/* whether every lit triangle's lightmap page size is known for mesh id
(the first unknown one ends the search: none known, as with a recording
made before the sizes were sent, costs a triangle or two) */
static int rt_store_sizes_known(uint32_t id)
{
	const struct rt_mesh *mesh = rt.meshes[id];
	uint32_t materials = rt.hit_words[RT_HIT_MESH + id * 4u + 2u], t, last = 0xFFFFFFFFu;

	for (t = 0; t < mesh->count; t++)
	{
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, slot;

		if (material == last)
			continue;
		last = material;
		slot = material < XGPU_WORLD_RT_MATERIALS && rt.hit_materials[material] ? rt.materials_kept[material].lightmap : 0u;
		if (slot && slot < XGPU_WORLD_RT_TEXTURES && !xgpu_vulkan_rt_lightmap_size(slot, NULL, NULL))
			return 0;
	}
	return 1;
}

/* ---------- the lattice's edges (lt/lt2_bake_stitch.comp)

Each triangle's lattice is sampled on its own, its texels' samples
drawn within it (a point on an edge from the half of its hat inside its
triangle), so two triangles sharing an edge each held their own estimate
of the light along it and the bake stepped there by a few percent. The
stitch makes them one: each edge texel the mean of its own and the
neighbour's light at the same point, each corner the mean of the fan's.
Its table: three words a triangle, after the triangles' table in the same
room (the edge from corner k to corner k + 1, k = 0, 1, 2), each the
triangle across that edge (<< 3), whether its edge runs the same way
(bit 2) and which of its edges it is (bits 0-1); RT_STORE_EDGE_NONE where
the edge is the surface's border, is shared by more than two triangles,
or is a crease: the faces turned more than RT_STORE_STITCH_FACE_COS's
angle apart, or their vertex normals at either end apart (a hard edge
the shading keeps), where the light rightly differs. The corners are
welded by position (RT_STORE_WELD), not by vertex: a vertex split for its
texture or lightmap coordinates is still one point of the surface. */
#define RT_STORE_EDGE_NONE 0xFFFFFFFFu
/* (world units: well under any edge of the structure, well over its
positions' float error) */
#define RT_STORE_WELD (1.0 / 1024.0)
/* (30 degrees between the faces; 10 between the vertex normals at an end) */
#define RT_STORE_STITCH_FACE_COS 0.866f
#define RT_STORE_STITCH_NORMAL_COS 0.985f

struct rt_store_weld
{
	int32_t at[3];
	uint32_t vertex;
};

struct rt_store_edge
{
	uint32_t low, high, which;
};

static int rt_store_weld_order(const void *a, const void *b)
{
	const struct rt_store_weld *x = a, *y = b;
	int k;

	for (k = 0; k < 3; k++)
		if (x->at[k] != y->at[k])
			return x->at[k] < y->at[k] ? -1 : 1;
	return x->vertex < y->vertex ? -1 : x->vertex > y->vertex;
}

static int rt_store_edge_order(const void *a, const void *b)
{
	const struct rt_store_edge *x = a, *y = b;

	if (x->low != y->low)
		return x->low < y->low ? -1 : 1;
	if (x->high != y->high)
		return x->high < y->high ? -1 : 1;
	return x->which < y->which ? -1 : x->which > y->which;
}

/* a triangle's face normal (unit; 0 where it has no area) */
static void rt_store_face(const uint32_t *corners, const uint32_t *positions, uint32_t t, float n[3])
{
	float p0[3], p1[3], p2[3], e1[3], e2[3], length;
	int k;

	memcpy(p0, positions + corners[t * 3u] * 3u, sizeof(p0));
	memcpy(p1, positions + corners[t * 3u + 1u] * 3u, sizeof(p1));
	memcpy(p2, positions + corners[t * 3u + 2u] * 3u, sizeof(p2));
	for (k = 0; k < 3; k++)
	{
		e1[k] = p1[k] - p0[k];
		e2[k] = p2[k] - p0[k];
	}
	n[0] = e1[1] * e2[2] - e1[2] * e2[1];
	n[1] = e1[2] * e2[0] - e1[0] * e2[2];
	n[2] = e1[0] * e2[1] - e1[1] * e2[0];
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	for (k = 0; k < 3; k++)
		n[k] = length > 0.0f && isfinite(length) ? n[k] / length : 0.0f;
}


/* the edges' table (3 words a triangle) of count triangles: corners (3 a
triangle, vertex indices), positions (3 floats' bits a vertex), attributes (6
words a vertex, its normal packed in word 2). The edges stitched; -1 out
of memory */
static int64_t rt_store_edges(const uint32_t *corners, const uint32_t *positions, const uint32_t *attributes,
	uint32_t count, uint32_t *edges)
{
	struct rt_store_weld *welds;
	struct rt_store_edge *list;
	uint32_t *weld_of, vertices = 0, t, k, distinct = 0, listed = 0;
	int64_t stitched = 0;

	for (k = 0; k < count * 3u; k++)
	{
		edges[k] = RT_STORE_EDGE_NONE;
		vertices = corners[k] + 1u > vertices ? corners[k] + 1u : vertices;
	}
	welds = malloc(sizeof(*welds) * (vertices ? vertices : 1u));
	weld_of = malloc(sizeof(*weld_of) * (vertices ? vertices : 1u));
	list = malloc(sizeof(*list) * (count ? count * 3u : 1u));
	if (!welds || !weld_of || !list)
	{
		free(welds);
		free(weld_of);
		free(list);
		return -1;
	}
	/* (the vertices welded: sorted by their place on the grid, each run one
	point) */
	for (k = 0; k < vertices; k++)
	{
		float p[3];
		int c;

		memcpy(p, positions + k * 3u, sizeof(p));
		for (c = 0; c < 3; c++)
		{
			double q = isfinite(p[c]) ? floor((double)p[c] / RT_STORE_WELD + 0.5) : 0.0;

			welds[k].at[c] = q > 2.0e9 ? 2000000000 : q < -2.0e9 ? -2000000000 : (int32_t)q;
		}
		welds[k].vertex = k;
	}
	qsort(welds, vertices, sizeof(*welds), rt_store_weld_order);
	for (k = 0; k < vertices; k++)
	{
		if (k && memcmp(welds[k].at, welds[k - 1u].at, sizeof(welds[k].at)))
			distinct++;
		weld_of[welds[k].vertex] = distinct;
	}
	/* (each edge by its two welded ends, the lower first) */
	for (t = 0; t < count; t++)
	{
		for (k = 0; k < 3u; k++)
		{
			uint32_t a = weld_of[corners[t * 3u + k]], b = weld_of[corners[t * 3u + (k + 1u) % 3u]];

			if (a == b)
				continue;
			list[listed].low = a < b ? a : b;
			list[listed].high = a < b ? b : a;
			list[listed].which = t * 3u + k;
			listed++;
		}
	}
	qsort(list, listed, sizeof(*list), rt_store_edge_order);
	for (k = 0; k < listed;)
	{
		uint32_t run = 1;

		while (k + run < listed && list[k + run].low == list[k].low && list[k + run].high == list[k].high)
			run++;
		/* (an edge of two triangles alone, not a crease) */
		if (run == 2)
		{
			uint32_t x = list[k].which, y = list[k + 1u].which, tx = x / 3u, ty = y / 3u, ex = x % 3u, ey = y % 3u;
			uint32_t x0 = corners[tx * 3u + ex], x1 = corners[tx * 3u + (ex + 1u) % 3u];
			uint32_t y0 = corners[ty * 3u + ey], y1 = corners[ty * 3u + (ey + 1u) % 3u];
			int same = weld_of[x0] == weld_of[y0];
			float fx[3], fy[3], nx[2][3], ny[2][3], turn[2];
			int smooth = tx != ty, c;

			rt_store_unfold(attributes[x0 * 6u + 2u], nx[0]);
			rt_store_unfold(attributes[x1 * 6u + 2u], nx[1]);
			rt_store_unfold(attributes[(same ? y0 : y1) * 6u + 2u], ny[0]);
			rt_store_unfold(attributes[(same ? y1 : y0) * 6u + 2u], ny[1]);
			/* (each face's normal on its vertex normals' side, as the bake
			takes it: a triangle wound the other way is the same surface) */
			rt_store_face(corners, positions, tx, fx);
			rt_store_face(corners, positions, ty, fy);
			turn[0] = fx[0] * nx[0][0] + fx[1] * nx[0][1] + fx[2] * nx[0][2] < 0.0f ? -1.0f : 1.0f;
			turn[1] = fy[0] * ny[0][0] + fy[1] * ny[0][1] + fy[2] * ny[0][2] < 0.0f ? -1.0f : 1.0f;
			for (c = 0; c < 3; c++)
			{
				fx[c] *= turn[0];
				fy[c] *= turn[1];
			}
			smooth = smooth && fx[0] * fy[0] + fx[1] * fy[1] + fx[2] * fy[2] >= RT_STORE_STITCH_FACE_COS;
			smooth = smooth && nx[0][0] * ny[0][0] + nx[0][1] * ny[0][1] + nx[0][2] * ny[0][2] >=
				RT_STORE_STITCH_NORMAL_COS;
			smooth = smooth && nx[1][0] * ny[1][0] + nx[1][1] * ny[1][1] + nx[1][2] * ny[1][2] >=
				RT_STORE_STITCH_NORMAL_COS;
			if (smooth && ty < (1u << 29) && tx < (1u << 29))
			{
				edges[x] = ty << 3 | (uint32_t)same << 2 | ey;
				edges[y] = tx << 3 | (uint32_t)same << 2 | ex;
				stitched++;
			}
		}
		k += run;
	}
	free(welds);
	free(weld_of);
	free(list);
	return stitched;
}

static uint64_t rt_store_making;

/* the lattice made for at most most texels (xgpu_vulkan_rt_store_lattice:
lt2's bake, whose texels are its own buffer's) */
static uint32_t rt_store_make(uint32_t most, uint64_t *made)
{
	uint32_t id, count, t, *words, *edges, header[4];
	float *longest, *texel;
	double low = 1.0e-4, high = 1.0e5;
	uint64_t total = 0, first = 0;
	int64_t stitched = -1;
	int step, by_lightmap = 0;

	*made = rt_store_making;
	if (!rt.ready)
		return 0;
	/* (none wanted: one made let go of, its header none) */
	if (!most)
	{
		if (rt.store_mesh)
			rt_store_forget();
		return 0;
	}
	if (most > RT_STORE_MOST_TEXELS)
		most = RT_STORE_MOST_TEXELS;
	id = rt_store_structure();
	if (!id)
	{
		if (rt.store_mesh)
			rt_store_forget();
		return 0;
	}
	/* (made by one spacing while the lightmap's sizes were not known: made
	again by them once they are, the page of the first lit material's the
	sign) */
	if (id == rt.store_mesh && most == rt.store_most && !rt.store_by_lightmap && rt_store_sizes_known(id))
		rt_store_forget();
	if (id == rt.store_mesh && most == rt.store_most)
	{
		rt_store_header_write(1u, &id, 1u);
		return rt.store_texels;
	}
	if (rt.store_mesh)
		rt_store_forget();
	count = rt.meshes[id]->count;
	longest = malloc(sizeof(float) * count);
	texel = malloc(sizeof(float) * count);
	words = malloc(sizeof(uint32_t) * count);
	if (!longest || !texel || !words || !rt_store_sides(id, longest, texel, &by_lightmap))
	{
		free(longest);
		free(texel);
		free(words);
		return 0;
	}
	/* (lambda: the least whose texels fit, by bisection on its log; the
	texels fall as it grows) */
	for (step = 0; step < 64; step++)
	{
		double lambda = sqrt(low * high);

		total = 0;
		for (t = 0; t < count; t++)
		{
			uint32_t r = rt_store_r(longest[t], texel[t], lambda, by_lightmap);

			total += r ? rt_store_points(r) : 0u;
		}
		if (total > most)
			low = lambda;
		else
			high = lambda;
	}
	for (t = 0; t < count; t++)
	{
		uint32_t r = rt_store_r(longest[t], texel[t], high, by_lightmap);

		words[t] = (uint32_t)first << 10 | r;
		first += r ? rt_store_points(r) : 0u;
	}
	free(longest);
	free(texel);
	/* (the edges' table after the triangles' own, in one room) */
	edges = malloc(sizeof(uint32_t) * 3u * count);
	if (edges)
	{
		const uint32_t *record = rt.hit_words + RT_HIT_MESH + id * 4u;

		stitched = rt_store_edges(rt.hit_words + record[0],
			rt.hit_words + record[2] + (count + 1u) / 2u, rt.hit_words + record[1], count, edges);
	}
	header[0] = first && first <= most && edges && stitched >= 0 ? rt_hit_room(count * 4u) : 0u;
	if (!header[0])
	{
		free(words);
		free(edges);
		return 0;
	}
	rt_hit_write(header[0], words, count);
	rt_hit_write(header[0] + count, edges, count * 3u);
	free(words);
	free(edges);
	header[1] = id;
	header[2] = count;
	header[3] = (uint32_t)first;
	rt_store_header_write(0u, header, 4u);
	rt.store_mesh = id;
	rt.store_texels = (uint32_t)first;
	rt.store_most = most;
	rt.store_by_lightmap = by_lightmap;
	rt.hit_version++;
	*made = ++rt_store_making;
	host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: lattice of mesh %u, %u triangles, %u texels, %.4f %s, %lld edges "
		"stitched", id, count, rt.store_texels, high, by_lightmap ? "of each triangle's lightmap texel's side" :
		"world units a texel (the lightmap's sizes not known)", (long long)stitched);
	return rt.store_texels;
}


/* ---------- lt2's bake (xgpu_vulkan_lt2_bake.c): the store's lattice
alone, what it is of, and the structure's self-illuminated emitters. The
lattice is the store's (the table of each triangle's first texel and
subdivisions in the hit table, its header at RT_STORE_HEADER), its texels
lt2's own buffer (lt/lt2_bake.glsl). Declared in xgpu_vulkan_lt2_bake.c,
whose alone they are */
uint32_t xgpu_vulkan_rt_store_lattice(uint32_t most, uint64_t *made);
uint32_t xgpu_vulkan_rt_store_metadata_only(uint64_t *made);
int xgpu_vulkan_rt_store_info(uint32_t *mesh, uint32_t *triangles, uint64_t hash[2]);
int xgpu_vulkan_rt_store_emitters(float (*out)[16], int most);
uint32_t xgpu_vulkan_rt_store_texels_in(const float (*boxes)[2][3], int count, uint32_t *list, uint32_t most);
void xgpu_vulkan_rt_store_lightmaps(uint32_t *pages, uint32_t *loaded);

uint32_t xgpu_vulkan_rt_store_lattice(uint32_t most, uint64_t *made)
{
	return rt_store_make(most, made);
}

/* Lightweight metadata-only structure bind for pure wavefront PT (which never reads
 * the 2M-texel bake lattice or per-triangle edge stitch table): publishes the active
 * BSP mesh id in RT_STORE_HEADER and bumps *made in O(1) without a ~500 ms BSP-switch stall. */
uint32_t xgpu_vulkan_rt_store_metadata_only(uint64_t *made)
{
	uint32_t id, count, header[4];

	*made = rt_store_making;
	if (!rt.ready)
		return 0;
	id = rt_store_structure();
	if (!id)
	{
		if (rt.store_mesh)
			rt_store_forget();
		return 0;
	}
	if (id == rt.store_mesh && rt.store_texels)
	{
		rt_store_header_write(1u, &id, 1u);
		return rt.store_texels;
	}
	if (rt.store_mesh)
	{
		uint64_t prev_first = rt_store_map_first_serial;
		rt_store_forget();
		rt_store_map_first_serial = prev_first;
	}
	count = rt.meshes[id]->count;
	header[0] = 0u;
	header[1] = id;
	header[2] = count;
	header[3] = 1u;
	rt_store_header_write(0u, header, 4u);
	rt.store_mesh = id;
	rt.store_texels = 1u;
	rt.store_most = 1u;
	rt.store_by_lightmap = 1;
	if (!rt_store_map_first_serial)
		rt_store_map_first_serial = xgpu_vulkan_serial();
	rt.hit_version++;
	*made = ++rt_store_making;
	return rt.store_texels;
}

int xgpu_vulkan_rt_has_structure(void)
{
	return rt.ready && rt_store_structure() != 0;
}

int xgpu_vulkan_rt_micromaps_active(void)
{
	return rt.ready && rt.micromaps && !rt.omm_failed;
}

uint32_t xgpu_vulkan_rt_structure_mesh(void)
{
	if (!rt.ready)
		return 0u;
	return rt.store_mesh ? rt.store_mesh : rt_store_structure();
}

uint32_t xgpu_vulkan_rt_built_instance_count(void)
{
	return rt.ready && rt.current >= 0 && rt.current < RT_SCENES ? rt.scenes[rt.current].count : 0u;
}

uint32_t xgpu_vulkan_rt_rock_planes_word(void)
{
	if (!rt.ready || rt.current < 0 || rt.current >= RT_SCENES)
		return 0u;
	return RT_HIT_ROCK_PLANES + (uint32_t)rt.current * RT_ROCK_PLANE_COPY;
}

/* the bake audit's (xgpu_vulkan_lt2_bake.c's lt2_bake_audit_dump,
HALO_LT2_AUDIT): the store's mesh as lt2's bake sees it, and the bake's
lamps, written to path-<triangles>.bin: "LT2DUMP1", the triangles' count, then each
triangle's corners (9 floats), packed vertex normals (3 words), lattice
word, lightmap texel side and longest side; then the lamps' word count and
words */
int xgpu_vulkan_rt_store_dump(const char *path, const uint32_t *lamps, uint32_t lamp_count_words);
int xgpu_vulkan_rt_store_dump(const char *path, const uint32_t *lamps, uint32_t lamp_count_words)
{
	const uint32_t *record, *header;
	uint32_t id = rt.store_mesh, count, t, corners, attributes, positions, table;
	float *longest, *texel;
	int by_lightmap = 0;
	FILE *file;
	char named[512];

	if (!rt.ready || !id || !rt.hit_words)
		return 0;
	record = rt.hit_words + RT_HIT_MESH + id * 4u;
	header = rt.hit_words + RT_STORE_HEADER;
	count = rt.meshes[id]->count;
	corners = record[0];
	attributes = record[1];
	positions = record[2] + (count + 1u) / 2u;
	table = header[0];
	longest = malloc(sizeof(float) * count);
	texel = malloc(sizeof(float) * count);
	snprintf(named, sizeof(named), "%s-%u.bin", path, rt.meshes[id]->count);
	file = fopen(named, "wb");
	if (!longest || !texel || !file || !rt_store_sides(id, longest, texel, &by_lightmap))
	{
		free(longest);
		free(texel);
		if (file)
			fclose(file);
		return 0;
	}
	fwrite("LT2DUMP1", 1, 8, file);
	fwrite(&count, 4, 1, file);
	for (t = 0; t < count; t++)
	{
		uint32_t c;

		for (c = 0; c < 3; c++)
			fwrite(rt.hit_words + positions + 3u * rt.hit_words[corners + t * 3u + c], 4, 3, file);
		for (c = 0; c < 3; c++)
			fwrite(rt.hit_words + attributes + 6u * rt.hit_words[corners + t * 3u + c] + 2u, 4, 1, file);
		fwrite(rt.hit_words + table + t, 4, 1, file);
		fwrite(&texel[t], 4, 1, file);
		fwrite(&longest[t], 4, 1, file);
	}
	fwrite(&lamp_count_words, 4, 1, file);
	fwrite(lamps, 4, lamp_count_words, file);
	fclose(file);
	free(longest);
	free(texel);
	host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: audit: the store's %u triangles and %u lamp words written to %s", count,
		lamp_count_words, named);
	return 1;
}

/* the lightmap pages the engine named (their sizes sent: a slot a page)
into pages, and of them those whose texels the hit set holds (its slot's
view a texture's, not the stand-in) into loaded: the pages lt2's anchor
reads (lt/lt2_still.glsl's lt2_still_lightmap_page) */
void xgpu_vulkan_rt_store_lightmaps(uint32_t *pages, uint32_t *loaded)
{
	uint32_t slot;

	*pages = *loaded = 0;
	if (!rt.ready)
		return;
	for (slot = 1; slot < SCENE_TEXTURE_SLOTS; slot++)
	{
		if (!rt.lightmap_sizes[slot])
			continue;
		(*pages)++;
		if (rt.texture_views[slot] && !rt_view_is_stand_in(rt.texture_views[slot]))
			(*loaded)++;
	}
}

/* (FNV-1a, 64 bits, over words: two of them from two bases, the key's) */
void rt_store_hash_words(uint64_t hash[2], const uint32_t *words, uint32_t count)
{
	uint32_t k;
	int b;

	for (k = 0; k < count; k++)
	{
		for (b = 0; b < 4; b++)
		{
			uint32_t byte = (words[k] >> (b * 8)) & 0xFFu;

			hash[0] = (hash[0] ^ byte) * 0x100000001b3ull;
			hash[1] = (hash[1] ^ byte) * 0x100000001b3ull;
		}
	}
}

/* what the lattice is of: its mesh, its triangles, and a hash of
everything of the structure the bake's light depends on and the hit table
holds: its corners, positions, vertex attributes, triangles' materials,
the lattice's table, and each of its materials' records and evaluations
(but their texture slots, which are the load's order, not the map's).
FALSE: no lattice */
int xgpu_vulkan_rt_store_info(uint32_t *mesh, uint32_t *triangles, uint64_t hash[2])
{
	const uint32_t *record;
	uint32_t count, corners, attributes, materials, positions, vertices = 0, t, last = 0xFFFFFFFFu;

	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	corners = record[0];
	attributes = record[1];
	materials = record[2];
	positions = materials + (count + 1u) / 2u;
	for (t = 0; t < count * 3u; t++)
		if (rt.hit_words[corners + t] + 1u > vertices)
			vertices = rt.hit_words[corners + t] + 1u;
	*mesh = rt.store_mesh;
	*triangles = count;
	rt_store_hash_words(hash, &count, 1u);
	rt_store_hash_words(hash, record + 3, 1u);
	rt_store_hash_words(hash, rt.hit_words + corners, count * 3u);
	rt_store_hash_words(hash, rt.hit_words + materials, (count + 1u) / 2u);
	rt_store_hash_words(hash, rt.hit_words + positions, vertices * 3u);
	/* (each vertex's attributes, its flags' bitangent bit alone: the
	incident radiosity in the rest is the lightmap's shading, not the bake's
	light, xgpu_stream.h's XGPU_WORLD_RT_VERTEX_INCIDENT_*) */
	for (t = 0; t < vertices; t++)
	{
		uint32_t words[6];

		memcpy(words, rt.hit_words + attributes + t * 6u, sizeof(words));
		words[5] &= XGPU_WORLD_RT_VERTEX_BITANGENT_NEGATIVE;
		rt_store_hash_words(hash, words, 6u);
	}
	{
		uint32_t table_at = rt.hit_words[RT_STORE_HEADER];

		if (table_at)
			rt_store_hash_words(hash, rt.hit_words + table_at, count);
		else
			rt_store_hash_words(hash, &table_at, 1u);
	}
	rt_store_hash_words(hash, rt.hit_words + RT_STORE_HEADER + 2u, 2u);
	for (t = 0; t < count; t++)
	{
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu;
		const uint32_t *words;

		if (material == last || material >= XGPU_WORLD_RT_MATERIALS)
			continue;
		last = material;
		rt_store_hash_words(hash, &material, 1u);
		/* (the material's record: its flags, cutoff, scales and
		transmission; its slots left out) */
		words = rt.hit_words + RT_HIT_MATERIAL + material * 16u;
		rt_store_hash_words(hash, words + 2, 2u);
		rt_store_hash_words(hash, words + 5, 2u);
		rt_store_hash_words(hash, words + 15, 1u);
		/* (its evaluation: all but its maps' slots, words 2 to 9) */
		words = rt.hit_words + RT_HIT_EVAL + material * 32u;
		rt_store_hash_words(hash, words, 2u);
		rt_store_hash_words(hash, words + 10, 22u);
	}
	return 1;
}

/* an octahedral normal's unit vector (the old light pass's unfold) */
void rt_store_unfold(uint32_t packed, float n[3])
{
	float e[2], a[2], z, t, length;
	int k;

	e[0] = (float)(int16_t)(packed & 0xFFFFu) / 32767.0f;
	e[1] = (float)(int16_t)(packed >> 16) / 32767.0f;
	for (k = 0; k < 2; k++)
	{
		e[k] = e[k] < -1.0f ? -1.0f : e[k];
		a[k] = fabsf(e[k]);
	}
	z = 1.0f - a[0] - a[1];
	t = z < 0.0f ? -z : 0.0f;
	n[0] = e[0] + (e[0] >= 0.0f ? -t : t);
	n[1] = e[1] + (e[1] >= 0.0f ? -t : t);
	n[2] = z;
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	for (k = 0; k < 3; k++)
		n[k] = length > 0.0f ? n[k] / length : 0.0f;
}

/* the lattice's structure's triangles whose shader glows by its own
evaluation (an environment shader with a self-illumination map and
radiosity power: lt_emitters.c leaves those to the evaluation, the light
tree's), each as lt/lt2_bake.glsl's lamp record: its first corner and
kind, its two edges (wound so that their cross is its lit side, its
vertex normals' side) and area, its radiance (the evaluation's intensity,
the shader's emitted radiance in the one unit: its pattern's mean),
16 floats. The count of them all: past most, only the first most are
written (the caller says so) */
static int rt_store_self_lit(float (*out)[16], int most, int glows);

int xgpu_vulkan_rt_store_emitters(float (*out)[16], int most)
{
	return rt_store_self_lit(out, most, 0);
}

/* the same triangles and those of the self-illuminated shaders with no
radiosity power (the glows: lt2's Remaster light, lt/lt2_glow_measure.comp),
each its record as above but its word 3 its triangle and word 11 its
material (their bits), its radiance the intensity (0 a glow's) and word 15
its radiosity power (0 a glow's). The count of them all, as above */
int xgpu_vulkan_rt_store_glows(float (*out)[16], int most)
{
	if (rt_store_map_first_serial && rt_store_map_first_serial == xgpu_vulkan_serial())
		return 0;
	return rt_store_self_lit(out, most, 1);
}

/* whether a model material's evaluated maps are found (lt/lt2_bake_object_glow.comp's jobs, as
xgpu_vulkan_rt_store_glow_maps_found for the glows' draws): each slot its evaluation names given and its image
looked for, else the measure reads none of it */
int xgpu_vulkan_rt_store_material_maps_found(uint32_t material)
{
	uint32_t map, limit = XGPU_WORLD_RT_EVAL_MAPS, slot;

	if (!rt.ready || material >= XGPU_WORLD_RT_MATERIALS)
		return 0;
	if (rt.hit_words)
	{
		uint32_t cls = rt.hit_words[RT_HIT_EVAL + material * 32u + 1u] & XGPU_WORLD_RT_EVAL_CLASS_MASK;

		if (cls == XGPU_WORLD_RT_EVAL_CLASS_MODEL)
			limit = 3u;
		else if (cls == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
			limit = 6u;
	}
	for (map = 0; map < limit; map++)
	{
		slot = rt.eval_slots[material][map];
		if (slot && slot < RT_TEXTURE_SLOTS &&
			(rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE || !rt.texture_views[slot]))
			return 0;
	}
	return 1;
}

/* whether the glows' maps are found (lane C's measures: lt/lt2_bake_glow_draw.comp's jobs): count records from
the hit table's word at, each of its map_count slots given and its image looked for (rt_textures_find's view, the
stand-in where it has none). A slot not yet looked for (RT_TEXTURES_FOUND a frame) holds no view, and a measure
then reads no texel of it: a50's field generators' shields measured clamped white for their mask and offset maps
not yet found, where the draw is purple. A measure waits for them, as for the lightmap's pages */
int xgpu_vulkan_rt_store_glow_maps_found(uint32_t at, uint32_t count)
{
	uint32_t index, k;

	if (!rt.ready || !rt.hit_words)
		return 0;
	for (index = 0; index < count; index++)
	{
		struct xgpu_world_rt_glow glow;

		memcpy(&glow, rt.hit_words + at + index * XGPU_WORLD_RT_GLOW_WORDS, sizeof(glow));
		for (k = 0; k < glow.map_count && k < 4u; k++)
			if (glow.slots[k] && glow.slots[k] < RT_TEXTURE_SLOTS &&
				(rt.textures[glow.slots[k]].source == XGPU_STREAM_SOURCE_NONE || !rt.texture_views[glow.slots[k]]))
				return 0;
	}
	return 1;
}

/* the structure's glows (GLOW instances whose pad has XGPU_WORLD_AO_
INSTANCE_STILL_GLOW: world_rt.c's structure glows, the additive surfaces the
traced mesh leaves out, at the identity), each triangle as the glows'
records above (its first corner, edges wound so that their cross is its
vertex normals' side, area; word 3 its triangle, word 11 its material, its
radiance 0 and word 15 -1: no material evaluation, its glow's draw) and its
job (lt/lt2_bake_glow_draw.comp's four words): its mesh, its triangle, its
glows' first word in the hit table this frame and their count. The count of
them all: past most, only the first most are written */
int xgpu_vulkan_rt_store_still_glows(float (*out)[16], uint32_t (*jobs)[4], int most)
{
	uint32_t index;
	int found = 0;

	if (!rt.ready || !rt.hit_words)
		return 0;
	if (rt_store_map_first_serial && rt_store_map_first_serial == xgpu_vulkan_serial())
		return 0;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const uint32_t *record;
		uint32_t count, corners, attributes, materials, positions, t;

		if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW || !(given->pad & XGPU_WORLD_AO_INSTANCE_STILL_GLOW) ||
			given->mesh >= XGPU_STREAM_WORLD_AO_MESHES || !rt.meshes[given->mesh] || !rt.meshes[given->mesh]->indexed ||
			!rt.glow_count[index])
			continue;
		record = rt.hit_words + RT_HIT_MESH + given->mesh * 4u;
		count = rt.meshes[given->mesh]->count;
		corners = record[0];
		attributes = record[1];
		materials = record[2];
		if (!attributes)
			continue;
		positions = materials + (count + 1u) / 2u;
		for (t = 0; t < count; t++)
		{
			uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, c;
			float p[3][3], e1[3], e2[3], cross[3], normal[3] = { 0.0f, 0.0f, 0.0f }, area;
			int k;

			for (c = 0; c < 3; c++)
			{
				uint32_t v = rt.hit_words[corners + t * 3u + c];
				float n[3];

				memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
				rt_store_unfold(rt.hit_words[attributes + v * 6u + 2u], n);
				for (k = 0; k < 3; k++)
					normal[k] += n[k];
			}
			for (k = 0; k < 3; k++)
			{
				e1[k] = p[1][k] - p[0][k];
				e2[k] = p[2][k] - p[0][k];
			}
			cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
			cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
			cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
			area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
			if (!(area > 0.0f) || !isfinite(area))
				continue;
			if (cross[0] * normal[0] + cross[1] * normal[1] + cross[2] * normal[2] < 0.0f)
			{
				float swap[3];

				memcpy(swap, e1, sizeof(swap));
				memcpy(e1, e2, sizeof(e1));
				memcpy(e2, swap, sizeof(e2));
			}
			if (found < most)
			{
				memset(out[found], 0, sizeof(out[found]));
				memcpy(out[found], p[0], sizeof(p[0]));
				memcpy(out[found] + 3, &t, sizeof(t));
				memcpy(out[found] + 4, e1, sizeof(e1));
				out[found][7] = area;
				memcpy(out[found] + 8, e2, sizeof(e2));
				memcpy(out[found] + 11, &material, sizeof(material));
				out[found][15] = -1.0f;
				jobs[found][0] = given->mesh;
				jobs[found][1] = t;
				jobs[found][2] = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY +
					(uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
				jobs[found][3] = rt.glow_count[index];
			}
			found++;
		}
	}
	return found;
}

static int rt_store_self_lit(float (*out)[16], int most, int glows)
{
	const uint32_t *record;
	uint32_t count, corners, attributes, materials, positions, t;
	int found = 0;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	corners = record[0];
	attributes = record[1];
	materials = record[2];
	positions = materials + (count + 1u) / 2u;
	for (t = 0; t < count; t++)
	{
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu;
		const uint32_t *eval;
		float p[3][3], radiance[3], power, e1[3], e2[3], cross[3], normal[3] = { 0.0f, 0.0f, 0.0f }, area;
		uint32_t c;
		int k;

		if (material >= XGPU_WORLD_RT_MATERIALS)
			continue;
		eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
		memcpy(&power, eval + 31, sizeof(power));
		memcpy(radiance, eval + 28, sizeof(radiance));
		if ((eval[1] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT ||
			!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) || !isfinite(radiance[0] + radiance[1] + radiance[2]))
			continue;
		if (!(power > 0.0f) || !(radiance[0] + radiance[1] + radiance[2] > 0.0f))
		{
			if (!glows)
				continue;
			power = 0.0f;
			radiance[0] = radiance[1] = radiance[2] = 0.0f;
		}
		for (c = 0; c < 3; c++)
		{
			uint32_t v = rt.hit_words[corners + t * 3u + c];
			float n[3];

			memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
			rt_store_unfold(rt.hit_words[attributes + v * 6u + 2u], n);
			for (k = 0; k < 3; k++)
				normal[k] += n[k];
		}
		for (k = 0; k < 3; k++)
		{
			e1[k] = p[1][k] - p[0][k];
			e2[k] = p[2][k] - p[0][k];
		}
		cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
		cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
		cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
		area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
		if (!(area > 0.0f) || !isfinite(area))
			continue;
		/* (lit toward its vertex normals: the edges swapped where their
		cross faces away) */
		if (cross[0] * normal[0] + cross[1] * normal[1] + cross[2] * normal[2] < 0.0f)
		{
			float swap[3];

			memcpy(swap, e1, sizeof(swap));
			memcpy(e1, e2, sizeof(e1));
			memcpy(e2, swap, sizeof(e2));
		}
		/* (past the list's room: counted, not written) */
		if (found < most)
		{
			memset(out[found], 0, sizeof(out[found]));
			memcpy(out[found], p[0], sizeof(p[0]));
			memcpy(out[found] + 4, e1, sizeof(e1));
			out[found][7] = area;
			memcpy(out[found] + 8, e2, sizeof(e2));
			memcpy(out[found] + 12, radiance, sizeof(radiance));
			memcpy(out[found] + 3, &t, sizeof(t));
			if (glows)
			{
				memcpy(out[found] + 11, &material, sizeof(material));
				out[found][15] = power;
			}
		}
		found++;
	}
	return found;
}

/* Return extra kind_word bits (LT2_BAKE_LAMP_ANIMATED | optional SWAPPED | ((t + 1) << 8))
for a BSP emitter triangle whose shader_environment self-illumination genuinely animates
over time; returns 0 for static emitters so they quad-merge and pay zero per-sample cost. */
uint32_t xgpu_vulkan_rt_animated_emitter_kind(uint32_t t, const float e1[3], const float e2[3])
{
	const uint32_t *record, *eval;
	uint32_t count, corners, materials, positions, material;
	float p[3][3], orig_e1[3], orig_e2[3], d_same, d_swap;
	int c, k, swapped;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0u;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	if (t >= count || (t + 1u) >= 0x00FFFFFFu || !record[1])
		return 0u;
	corners = record[0];
	materials = record[2];
	positions = materials + (count + 1u) / 2u;
	material = (rt.hit_words[materials + (t >> 1)] >> ((t & 1u) << 4)) & 0xFFFFu;
	if (material >= XGPU_WORLD_RT_MATERIALS)
		return 0u;
	eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
	if ((eval[1] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT ||
		!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) ||
		!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_ANIMATED))
		return 0u;
	for (c = 0; c < 3; c++)
	{
		uint32_t v = rt.hit_words[corners + t * 3u + (uint32_t)c];

		memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
	}
	for (k = 0; k < 3; k++)
	{
		orig_e1[k] = p[1][k] - p[0][k];
		orig_e2[k] = p[2][k] - p[0][k];
	}
	d_same = e1[0] * orig_e1[0] + e1[1] * orig_e1[1] + e1[2] * orig_e1[2] +
		e2[0] * orig_e2[0] + e2[1] * orig_e2[1] + e2[2] * orig_e2[2];
	d_swap = e1[0] * orig_e2[0] + e1[1] * orig_e2[1] + e1[2] * orig_e2[2] +
		e2[0] * orig_e1[0] + e2[1] * orig_e1[1] + e2[2] * orig_e1[2];
	swapped = d_swap > d_same;
	return 8u /* LT2_BAKE_LAMP_ANIMATED */ | (swapped ? 16u /* LT2_BAKE_LAMP_SWAPPED */ : 0u) | ((t + 1u) << 8);
}

/* Match a radiosity lt_emitter triangle (corners[9]) against the active BSP's animated
shader_environment triangles. When matched, writes the BSP triangle's canonical (p0, e1, e2)
oriented to match the emitter's emission normal and returns its animated kind_word bits. */
struct rt_anim_tri_cache
{
	uint32_t t;
	float mid[3];
	float p0[3], e1[3], e2[3];
};

uint32_t xgpu_vulkan_rt_match_animated_emitter(const float corners_in[9], float out_c0[3], float out_e1[3],
	float out_e2[3])
{
	static struct rt_anim_tri_cache *cache;
	static uint32_t cache_cap, cache_count, cache_mesh, cache_tris;
	const uint32_t *record;
	uint32_t count, i;
	float mid[3], in_e1[3], in_e2[3], in_n[3];
	int k;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0u;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	if (!record[1])
		return 0u;
	if (cache_mesh != rt.store_mesh || cache_tris != count)
	{
		uint32_t corners = record[0], materials = record[2], positions = materials + (count + 1u) / 2u, t;

		cache_count = 0;
		cache_mesh = rt.store_mesh;
		cache_tris = count;
		for (t = 0; t < count; t++)
		{
			uint32_t material = (rt.hit_words[materials + (t >> 1)] >> ((t & 1u) << 4)) & 0xFFFFu;
			const uint32_t *eval;
			float p[3][3];
			int c;

			if (material >= XGPU_WORLD_RT_MATERIALS || (t + 1u) >= 0x00FFFFFFu)
				continue;
			eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
			if ((eval[1] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT ||
				!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) ||
				!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_ANIMATED))
				continue;
			if (cache_count >= cache_cap)
			{
				uint32_t next_cap = cache_cap ? cache_cap * 2u : 256u;
				struct rt_anim_tri_cache *grown = realloc(cache, sizeof(*cache) * next_cap);

				if (!grown)
					break;
				cache = grown;
				cache_cap = next_cap;
			}
			for (c = 0; c < 3; c++)
			{
				uint32_t v = rt.hit_words[corners + t * 3u + (uint32_t)c];

				memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
			}
			cache[cache_count].t = t;
			for (k = 0; k < 3; k++)
			{
				cache[cache_count].p0[k] = p[0][k];
				cache[cache_count].e1[k] = p[1][k] - p[0][k];
				cache[cache_count].e2[k] = p[2][k] - p[0][k];
				cache[cache_count].mid[k] = (p[0][k] + p[1][k] + p[2][k]) * (1.0f / 3.0f);
			}
			cache_count++;
		}
	}
	if (!cache_count)
		return 0u;
	for (k = 0; k < 3; k++)
	{
		mid[k] = (corners_in[k] + corners_in[3 + k] + corners_in[6 + k]) * (1.0f / 3.0f);
		in_e1[k] = corners_in[3 + k] - corners_in[k];
		in_e2[k] = corners_in[6 + k] - corners_in[k];
	}
	in_n[0] = in_e1[1] * in_e2[2] - in_e1[2] * in_e2[1];
	in_n[1] = in_e1[2] * in_e2[0] - in_e1[0] * in_e2[2];
	in_n[2] = in_e1[0] * in_e2[1] - in_e1[1] * in_e2[0];
	for (i = 0; i < cache_count; i++)
	{
		float dx = cache[i].mid[0] - mid[0];
		float dy = cache[i].mid[1] - mid[1];
		float dz = cache[i].mid[2] - mid[2];

		if (dx * dx + dy * dy + dz * dz < 1.0e-3f)
		{
			float cn[3];
			int swapped;

			cn[0] = cache[i].e1[1] * cache[i].e2[2] - cache[i].e1[2] * cache[i].e2[1];
			cn[1] = cache[i].e1[2] * cache[i].e2[0] - cache[i].e1[0] * cache[i].e2[2];
			cn[2] = cache[i].e1[0] * cache[i].e2[1] - cache[i].e1[1] * cache[i].e2[0];
			swapped = (cn[0] * in_n[0] + cn[1] * in_n[1] + cn[2] * in_n[2]) < 0.0f;
			memcpy(out_c0, cache[i].p0, sizeof(cache[i].p0));
			if (swapped)
			{
				memcpy(out_e1, cache[i].e2, sizeof(cache[i].e2));
				memcpy(out_e2, cache[i].e1, sizeof(cache[i].e1));
			}
			else
			{
				memcpy(out_e1, cache[i].e1, sizeof(cache[i].e1));
				memcpy(out_e2, cache[i].e2, sizeof(cache[i].e2));
			}
			return 8u /* LT2_BAKE_LAMP_ANIMATED */ | (swapped ? 16u /* LT2_BAKE_LAMP_SWAPPED */ : 0u) |
				((cache[i].t + 1u) << 8);
		}
	}
	return 0u;
}

/* the lattice's texels on the triangles that meet any of the boxes (low,
high pairs, world units; each triangle's own box against them), into list
(at most most of them, in order); their count, or most + 1 where there
were more (the caller then takes them all) */
uint32_t xgpu_vulkan_rt_store_texels_in(const float (*boxes)[2][3], int count, uint32_t *list, uint32_t most)
{
	const uint32_t *record;
	uint32_t triangles, corners, materials, positions, table, t, found = 0;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh] || count <= 0)
		return 0;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	triangles = rt.meshes[rt.store_mesh]->count;
	corners = record[0];
	materials = record[2];
	positions = materials + (triangles + 1u) / 2u;
	table = rt.hit_words[RT_STORE_HEADER];
	for (t = 0; t < triangles; t++)
	{
		uint32_t word = rt.hit_words[table + t], r = word & RT_STORE_MOST_R, c, k, points;
		float low[3], high[3];
		int box, axis, meets = 0;

		if (!r)
			continue;
		for (c = 0; c < 3; c++)
		{
			float p[3];

			memcpy(p, rt.hit_words + positions + rt.hit_words[corners + t * 3u + c] * 3u, sizeof(p));
			for (axis = 0; axis < 3; axis++)
			{
				low[axis] = c ? fminf(low[axis], p[axis]) : p[axis];
				high[axis] = c ? fmaxf(high[axis], p[axis]) : p[axis];
			}
		}
		for (box = 0; box < count && !meets; box++)
		{
			meets = 1;
			for (axis = 0; axis < 3; axis++)
				if (high[axis] < boxes[box][0][axis] || low[axis] > boxes[box][1][axis])
					meets = 0;
		}
		if (!meets)
			continue;
		points = (uint32_t)rt_store_points(r);
		for (k = 0; k < points; k++)
		{
			if (found >= most)
				return most + 1u;
			list[found++] = (word >> 10) + k;
		}
	}
	return found;
}

/* the still objects (XGPU_VULKAN_INSTANCE_STILL: rt_instance_of) and the
structure's placements (its instances but the lattice's own) as lt2's bake
sees them: each one's signature (its mesh's triangles and vertices
and its transform: not its mesh's id, the load's order) and its box (its
mesh's bounding sphere placed, grown by twice its radius and 2 world units:
the shadow, sky and bounce about it), sorted by signature, this call's and
the last's. hash: the set's (the disk cache's key); the boxes of the still
objects that came or went since the last call (a demoted one's at its
place before) into boxes, their count (most + 1: more than most). reset:
the set taken as it is, no change said. Declared in xgpu_vulkan_lt2_bake.c */
#define RT_STILL_MOST XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM
struct rt_still
{
	uint64_t signature;
	float box[2][3];
};
static struct rt_still rt_still_sets[2][RT_STILL_MOST];
static uint32_t rt_still_counts[2];
static int rt_still_now, rt_still_said;

int xgpu_vulkan_rt_store_still(uint64_t hash[2], float (*boxes)[2][3], int most, int reset);

static int rt_still_order(const void *a, const void *b)
{
	uint64_t x = ((const struct rt_still *)a)->signature, y = ((const struct rt_still *)b)->signature;

	return x < y ? -1 : x > y;
}

static int rt_still_box(const struct rt_still *still, float (*boxes)[2][3], int found, int most)
{
	if (found < most)
		memcpy(boxes[found], still->box, sizeof(still->box));
	return found + 1;
}

int xgpu_vulkan_rt_store_still(uint64_t hash[2], float (*boxes)[2][3], int most, int reset)
{
	struct rt_still *now = rt_still_sets[rt_still_now ^ 1], *before = rt_still_sets[rt_still_now];
	uint32_t index, count = 0, a = 0, b = 0;
	int found = 0;

	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
	for (index = 0; index < rt.given_count && count < RT_STILL_MOST; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
		/* (a placed object's instance where it was held, whether it stands
		there now or not: rt_held) */
		const struct rt_held *held = given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT ? rt_held_of(index) : NULL;
		const float (*transform)[4] = held ? (const float (*)[4])held->transform : (const float (*)[4])given->transform;
		uint64_t signature[2] = { 0xcbf29ce484222325ull, 0x84222325cbf29ce4ull };
		uint32_t shape[2];
		float scale = 0.0f, centre[3], reach;
		int row, axis;

		/* (an object classed still, a placed object's instance held, or a
		placement of the structure: every structure instance but the
		lattice's own, the scenery the scene takes for the structure,
		world_rt.c's lightmapped placements) */
		if (!mesh || (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT ?
			!held && rt_instance_flags(index) != SCENE_INSTANCE_STILL_BIT :
			given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->mesh == rt.store_mesh))
			continue;
		shape[0] = mesh->count;
		shape[1] = mesh->vertex_count | (given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE ? 0x80000000u : 0u);
		rt_store_hash_words(signature, shape, 2u);
		rt_store_hash_words(signature, (const uint32_t *)transform, 12u);
		for (row = 0; row < 3; row++)
		{
			float length = sqrtf(transform[0][row] * transform[0][row] +
				transform[1][row] * transform[1][row] + transform[2][row] * transform[2][row]);

			scale = length > scale ? length : scale;
			centre[row] = transform[row][0] * mesh->centre[0] + transform[row][1] * mesh->centre[1] +
				transform[row][2] * mesh->centre[2] + transform[row][3];
		}
		reach = 3.0f * mesh->radius * scale + 2.0f;
		if (!isfinite(reach))
			continue;
		/* (its lowest bit 1 for a placed object's held instance: lt2's bake
		keeps one it has baked whether it stands now or not, lt2_bake_against) */
		now[count].signature = ((signature[0] ^ (signature[1] << 1)) & ~1ull) | (held ? 1ull : 0ull);
		for (axis = 0; axis < 3; axis++)
		{
			now[count].box[0][axis] = centre[axis] - reach;
			now[count].box[1][axis] = centre[axis] + reach;
		}
		count++;
	}
	qsort(now, count, sizeof(*now), rt_still_order);
	for (index = 0; index < count; index++)
		rt_store_hash_words(hash, (const uint32_t *)&now[index].signature, 2u);
	/* (the sorted sets' difference: what came, what went) */
	while (!reset && (a < rt_still_counts[rt_still_now] || b < count))
	{
		if (b == count || (a < rt_still_counts[rt_still_now] && before[a].signature < now[b].signature))
			found = rt_still_box(&before[a++], boxes, found, most);
		else if (a == rt_still_counts[rt_still_now] || now[b].signature < before[a].signature)
			found = rt_still_box(&now[b++], boxes, found, most);
		else
		{
			a++;
			b++;
		}
	}
	if (count != rt_still_counts[rt_still_now] && rt_still_said < 8)
	{
		rt_still_said++;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u still objects and placements in the still world", count);
	}
	rt_still_now ^= 1;
	rt_still_counts[rt_still_now] = count;
	return found > most ? most + 1 : found;
}

/* the set the last xgpu_vulkan_rt_store_still call found, sorted by
signature: its signatures and boxes (at most most of them), its count (the
disk cache keeps it beside a bake, to bake again only what differs when it
is read). Declared in xgpu_vulkan_lt2_bake.c */
int xgpu_vulkan_rt_store_still_entries(uint64_t *signatures, float (*boxes)[2][3], int most);

int xgpu_vulkan_rt_store_still_entries(uint64_t *signatures, float (*boxes)[2][3], int most)
{
	const struct rt_still *now = rt_still_sets[rt_still_now];
	int count = (int)rt_still_counts[rt_still_now], index;

	for (index = 0; index < count && index < most; index++)
	{
		signatures[index] = now[index].signature;
		memcpy(boxes[index], now[index].box, sizeof(now[index].box));
	}
	return count < most ? count : most;
}

/* count words of what the emitters' list is made from, after this
frame's others (0: no room) */

#include "xgpu_vulkan_rt_clutter.inc"

int xgpu_vulkan_rt_build(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	VkCommandBuffer commands;
	const struct rt_scene *from;
	uint32_t index, count = 0;
	int gpu, moved_only;

	if (!rt.ready)
		return 0;
	rt_changes_publish();
	rt_build_time_read();
	rt_textures_find_run();
	if (rt.compacted_count && xgpu_vulkan_completed() >= rt.compacted_serial)
		rt_meshes_compact(xgpu_vulkan_early_commands());
	/* Detect BSP switch BEFORE terrain subdivision and RT scene build so the new BSP
	 * subdivides on Frame 1 (eliminating the 1-frame stale store_mesh lag that caused
	 * double scenery scans, double BLAS builds, double glow/lamp/volume rebuilds, and
	 * a 1-frame unsubdivided terrain pop). */
	{
		uint32_t live_bsp = rt_store_structure();

		if (live_bsp && rt.store_mesh && live_bsp != rt.store_mesh)
			rt_store_forget_bsp_switch();
	}
	/* Layer 1 & Layer 3: subdivide/displace walkable BSP & refresh instanced clutter (>1.60 wu anchor shift) */
	rt_terrain_apply_if_needed();
	rt_terrain_update_clutter();
	/* (the objects' opacity as the light-transport pass is on or off: the
	scene built again where it changed) */
	if (rt.objects_opaque != (xgpu_vulkan_lt_mode() != 0))
	{
		rt.objects_opaque = xgpu_vulkan_lt_mode() != 0;
		rt.given_new = 1;
		rt.instances_serial++;
	}
	{
		int glass_sep = xgpu_vulkan_lt2_pt_native_gbuffer_wanted() != 0;

		if (rt.glass_separated != glass_sep)
		{
			rt.glass_separated = glass_sep;
			rt.given_new = 1;
			rt.instances_serial++;
		}
	}
	/* (once per frame serial: detect skinned objects that stopped updating
	after many refits—e.g. settled ragdolls—and queue a one-shot full BLAS
	rebuild to restore tight SAH bounds) */
	if (rt.skinned_count && rt.skin_sleep_serial != serial)
	{
		rt.skin_sleep_serial = serial;
		for (index = 0; index < rt.skinned_count; index++)
		{
			struct rt_skinned *object = rt.skinned[index];

			if (!object->built || object->due || object->refit_count < RT_SKIN_SLEEP_REFITS)
				continue;
			if (object->needs_rebuild)
			{
				rt.skin_due = 1;
				continue;
			}
			if (++object->static_frames >= RT_SKIN_SLEEP_FRAMES)
			{
				object->needs_rebuild = 1;
				rt.skin_due = 1;
			}
		}
	}
	/* (nothing moved, no mesh to build, no pose to skin, no double-buffered
	skinning output sync needed, no micromap to make: the scene as it is) */
	{
		int skin_needed = rt.skin_due && rt.skin_built_serial != serial;
		int sync_needed = rt.outs_sync_serial != 0 && rt.outs_sync_serial < serial;

		if (!rt.given_new && !rt.pending && !skin_needed && !sync_needed && !rt_omm_due())
			return rt.current >= 0;
		/* Advance double-buffered skinning output parity at most once per frame serial
		when skinning or stationary buffer catch-up will run this frame. */
		if (rt.outs[0].buffer && rt.outs[1].buffer && rt.outs_parity_serial != serial &&
			(skin_needed || sync_needed))
		{
			rt.outs_parity ^= 1u;
			rt.outs_parity_serial = serial;
			/* Wave 67: Keep hit_ssbo_generation & hit_table_version untouched on parity flip
			 * so bindless reuses hit_parity_set[p] (0 vkUpdateDescriptorSets) and rt_scene_colours
			 * stays cached. Legacy path still tracks hit_version. */
			rt.hit_version++;
		}
	}
	/* (its memory, every RT_MEMORY_LOGGED frames' instances, with meshes) */
	if (rt.live_bytes && ++rt.memory_frames >= RT_MEMORY_LOGGED)
	{
		rt.memory_frames = 0;
		rt_memory_log("now");
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's tree: %u built, %u refit", rt.scene_builds,
			rt.scene_refits);
		rt.scene_builds = rt.scene_refits = 0;
	}
	rt_garbage_collect();
	commands = xgpu_vulkan_early_commands();
	/* (each timed as its own where the frame is timed for a caller:
	xgpu_vulkan_work_timed) */
	xgpu_vulkan_work_timed(commands, "AS opacity micromaps", 0);
	rt_omm_make(commands);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	xgpu_vulkan_work_timed(commands, "AS meshes", 0);
	rt_meshes_build(commands);
	rt_compaction_ask(commands);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	if ((rt.skin_due && rt.skin_built_serial != serial) ||
		(rt.outs_sync_serial != 0 && rt.outs_sync_serial < serial))
	{
		/* Ensure parity advanced if rt_omm_make() just queued a skinned OMM rebuild. */
		if (rt.outs[0].buffer && rt.outs[1].buffer && rt.outs_parity_serial != serial)
		{
			rt.outs_parity ^= 1u;
			rt.outs_parity_serial = serial;
			rt.hit_version++;
		}
		xgpu_vulkan_work_timed(commands, "AS skinning", 0);
		rt_skin(commands);
		rt.skin_built_serial = serial;
		xgpu_vulkan_work_timed(commands, NULL, 1);
	}
	rt.given_new = 0;
	rt.current = -1;
	rt.root_latch_frame = UINT64_MAX;
	rt.scene_generation++;
	xgpu_vulkan_world_ao_touch();
	if (!rt.given_count)
	{
		rt.refit_scene = 0;
		rt_instances_lost();
		return 0;
	}
	/* the instances written on the GPU where they can be (the kept
	transforms hold the list); then, where only transforms moved since the
	last build, nothing but the moved ones looked at */
	gpu = rt.given_count <= SCENE_INSTANCES_MOST && rt_instances_pipeline_make();
	moved_only = gpu && rt_instances_moved_only();
	if (moved_only)
	{
		count = rt.instances_last_count;
		from = rt_scene_refits_moved(count) ? &rt.scenes[rt.refit_scene - 1] : NULL;
	}
	else
	{
		uint32_t extra_glass = 0u, room_need;

		for (index = 0; index < rt.given_count; index++)
		{
			uint32_t mid = rt.given[index].mesh;
			const struct rt_mesh *mesh = mid < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[mid] : NULL;

			if (mesh && !mesh->skinned && mesh->glass_structure && mesh->glass_address && mesh->glass_mesh_id &&
				(rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE ||
					rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_OBJECT))
				extra_glass++;
		}
		room_need = rt.given_count + extra_glass;
		if (room_need > SCENE_INSTANCES_MOST)
			room_need = SCENE_INSTANCES_MOST;

		/* (the instances, host copies, made larger as the list is) */
		if (room_need > rt.instances_room)
		{
			VkAccelerationStructureInstanceKHR *now = malloc(room_need * sizeof(*now)),
				*last = malloc(room_need * sizeof(*last));
			float (*spheres)[4] = malloc(room_need * sizeof(*spheres));
			uint32_t *records = malloc((size_t)room_need * RT_RECORD_WORDS * 4u);

			if (!now || !last || !spheres || !records)
			{
				free(now);
				free(last);
				free(spheres);
				free(records);
				rt.refit_scene = 0;
				rt_instances_lost();
				return 0;
			}
			free(rt.instances_now);
			free(rt.instances_last);
			free(rt.built_spheres);
			free(rt.records);
			rt.instances_now = now;
			rt.instances_last = last;
			rt.built_spheres = spheres;
			rt.records = records;
			rt.instances_room = room_need;
			/* (the last's gone: a new tree) */
			rt.refit_scene = 0;
		}
		/* the instances as the device takes them, and whether they refit
		the scene last built */
		rt.glass_built_count = 0u;
		rt.glass_trans_instances = 0u;
		for (index = 0; index < rt.given_count; index++)
		{
			rt.built_of[index] = RT_NOT_BUILT;
			rt.glass_built_of[index] = RT_NOT_BUILT;
			if (count >= room_need)
				continue;
			if (!rt_instance_of(&rt.given[index], &rt.instances_now[count]))
				continue;
			if (rt.glass_separated && (rt.instances_now[count].mask & XGPU_VULKAN_INSTANCE_GLASS_TRANS))
				rt.glass_trans_instances++;
			rt.built_of[index] = count;
			count++;
		}
		/* Companion transparent-glass BLAS instances for rigid meshes with split transparents */
		for (index = 0; index < rt.given_count && count < room_need; index++)
		{
			if (rt.built_of[index] == RT_NOT_BUILT)
				continue;
			if (!rt_glass_instance_of(&rt.given[index], &rt.instances_now[count]))
				continue;
			if (rt.glass_separated && (rt.instances_now[count].mask & XGPU_VULKAN_INSTANCE_GLASS_TRANS))
				rt.glass_trans_instances++;
			rt.glass_built_of[index] = count;
			rt.glass_built[rt.glass_built_count] = count;
			rt.glass_built_given[rt.glass_built_count] = index;
			rt.glass_built_count++;
			count++;
		}
		/* Layer 3 micro-clutter (grass/pebbles/shells) is 100% rasterized in the PT-native
		 * G-buffer and intentionally excluded from the RT TLAS (eliminates per-anchor TLAS
		 * rebuilds, static-height headlight shadow pop-in, and grass BLAS ray traversal). */
		rt.clutter_built_count = 0u;
		from = rt_scene_refits(count) ? &rt.scenes[rt.refit_scene - 1] : NULL;
		/* (the records as of this state: the built ids are new) */
		rt.records_version++;
		rt.instances_seen = rt.instances_serial;
		rt.meshes_seen = rt.meshes_serial;
		if (gpu)
			rt_instances_records(count);
	}
	rt.refit_scene = 0;
	xgpu_vulkan_work_timed(commands, "AS scene", 0);
	if (!rt_scene_make(commands, serial, count, from, gpu, moved_only))
	{
		xgpu_vulkan_work_timed(commands, NULL, 1);
		rt_instances_lost();
		return 0;
	}
	xgpu_vulkan_work_timed(commands, NULL, 1);
	/* (the next build may send the moves since alone) */
	rt_moved_clear();
	rt.instances_kept = gpu;
	rt.transforms_whole = !gpu;
	rt.gpu_instances_valid = gpu;
	return 1;
}

VkAccelerationStructureKHR xgpu_vulkan_rt_scene(void)
{
	struct rt_scene *scene;

	if (!rt.ready)
		return VK_NULL_HANDLE;
	scene = rt.current >= 0 ? &rt.scenes[rt.current] : &rt.empty;
	if (scene == &rt.empty && !rt_empty_scene())
		return VK_NULL_HANDLE;
	scene->used = xgpu_vulkan_serial();
	return scene->structure;
}

VkDeviceAddress xgpu_vulkan_rt_structure_address(VkAccelerationStructureKHR structure)
{
	VkAccelerationStructureDeviceAddressInfoKHR address;

	if (!rt.ready || !structure)
		return 0;
	memset(&address, 0, sizeof(address));
	address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
	address.accelerationStructure = structure;
	return rt.structure_address(rt.device, &address);
}

VkAccelerationStructureKHR xgpu_vulkan_rt_scene_candidates(void)
{
	/* (one scene: the walks leave an object out with gl_RayFlagsNoOpaqueEXT
	in it, no twin of it; its binding the scene's) */
	return xgpu_vulkan_rt_scene();
}

int xgpu_vulkan_rt_ready(void)
{
	return rt.ready;
}

/* ---------- the start and end */

int xgpu_vulkan_rt_create(const struct xgpu_vulkan_rt_device *device)
{
	memset(&rt, 0, sizeof(rt));
	rt.device = device->device;
	rt.memory = device->memory;
	rt.stages = device->stages;
	rt.scratch_alignment = device->scratch_alignment ? device->scratch_alignment : 256u;
	rt.current = -1;
	rt.root_latch_frame = UINT64_MAX;
	rt.flip = getenv("HALO_VULKAN_RT_FLIP") && atoi(getenv("HALO_VULKAN_RT_FLIP")) != 0;
	rt.strict_memory = getenv("HALO_RT_STRICT_MEMORY") && atoi(getenv("HALO_RT_STRICT_MEMORY")) != 0;
	rt.remake_every = getenv("HALO_RT_SCENE_REMAKE") && atoi(getenv("HALO_RT_SCENE_REMAKE")) > 0 ?
		(uint32_t)atoi(getenv("HALO_RT_SCENE_REMAKE")) : 0u;
	if (rt.strict_memory || rt.remake_every)
		host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's stress (#1765): %s, %s",
			rt.strict_memory ? "every buffer's memory its own (HALO_RT_STRICT_MEMORY)" : "buffers in blocks",
			rt.remake_every ? "scenes made again (HALO_RT_SCENE_REMAKE)" : "scenes made again as they grow");
#define LOAD(name, field) rt.field = (PFN_##name)device->get_device_proc_addr(device->device, #name);
	LOAD(vkCreateAccelerationStructureKHR, create)
	LOAD(vkDestroyAccelerationStructureKHR, destroy)
	LOAD(vkGetAccelerationStructureBuildSizesKHR, sizes)
	LOAD(vkCmdBuildAccelerationStructuresKHR, build)
	LOAD(vkGetAccelerationStructureDeviceAddressKHR, structure_address)
	LOAD(vkGetBufferDeviceAddress, buffer_address)
	LOAD(vkCreateBuffer, create_buffer)
	LOAD(vkDestroyBuffer, destroy_buffer)
	LOAD(vkGetBufferMemoryRequirements, requirements)
	LOAD(vkAllocateMemory, allocate)
	LOAD(vkFreeMemory, free_memory)
	LOAD(vkBindBufferMemory, bind)
	LOAD(vkMapMemory, map)
	LOAD(vkCmdPipelineBarrier, barrier)
	LOAD(vkCmdPipelineBarrier2, barrier2)
	LOAD(vkCmdFillBuffer, fill)
	LOAD(vkCmdCopyBuffer, copy_buffer)
	LOAD(vkCreateQueryPool, create_queries)
	LOAD(vkDestroyQueryPool, destroy_queries)
	LOAD(vkCmdResetQueryPool, reset_queries)
	LOAD(vkCmdWriteTimestamp, timestamp)
	LOAD(vkGetQueryPoolResults, query_results)
	LOAD(vkCmdWriteAccelerationStructuresPropertiesKHR, properties)
	LOAD(vkCmdCopyAccelerationStructureKHR, copy)
	LOAD(vkCreateDescriptorSetLayout, create_layout)
	LOAD(vkDestroyDescriptorSetLayout, destroy_layout)
	LOAD(vkCreateDescriptorPool, create_pool)
	LOAD(vkDestroyDescriptorPool, destroy_pool)
	LOAD(vkAllocateDescriptorSets, allocate_sets)
	LOAD(vkUpdateDescriptorSets, update_sets)
	LOAD(vkCreateShaderModule, create_module)
	LOAD(vkDestroyShaderModule, destroy_module)
	LOAD(vkCreatePipelineLayout, create_pipeline_layout)
	LOAD(vkDestroyPipelineLayout, destroy_pipeline_layout)
	LOAD(vkCreateComputePipelines, create_compute)
	LOAD(vkDestroyPipeline, destroy_pipeline)
	LOAD(vkCmdBindPipeline, bind_pipeline)
	LOAD(vkCmdBindDescriptorSets, bind_sets)
	LOAD(vkCmdDispatch, dispatch)
	LOAD(vkCmdPushConstants, push_constants)
	if (device->micromaps)
	{
		LOAD(vkCreateMicromapEXT, create_micromap)
		LOAD(vkDestroyMicromapEXT, destroy_micromap)
		LOAD(vkCmdBuildMicromapsEXT, build_micromaps)
		LOAD(vkGetMicromapBuildSizesEXT, micromap_sizes)
	}
#undef LOAD
	rt.micromaps = device->micromaps && rt.create_micromap && rt.destroy_micromap && rt.build_micromaps &&
		rt.micromap_sizes;
	rt.micromap_levels = device->micromap_levels < RT_OMM_LEVELS - 1 ? device->micromap_levels : RT_OMM_LEVELS - 1;
	/* Cap default subdivision at level 7 (16,384 micro-triangles / 4 KB max per triangle)
	 * to keep Ada/Blackwell OMM builds fast and L2-cache-resident on large MCC foliage cards;
	 * HALO_VULKAN_OMM_MAX_LEVEL overrides up to the device maximum. */
	{
		const char *env = getenv("HALO_VULKAN_OMM_MAX_LEVEL");
		uint32_t cap = env && *env ? (uint32_t)atoi(env) : 7u;

		if (cap < rt.micromap_levels)
			rt.micromap_levels = cap;
	}
	rt.ready = rt.create && rt.destroy && rt.sizes && rt.build && rt.structure_address && rt.buffer_address &&
		rt.create_buffer && rt.destroy_buffer && rt.requirements && rt.allocate && rt.free_memory && rt.bind && rt.map &&
		rt.barrier && rt.copy_buffer;
	/* (the builds' GPU time, where the queue has timestamps) */
	rt.timestamp_period = device->timestamp_period;
	if (rt.ready && rt.timestamp_period > 0.0f && rt.create_queries && rt.destroy_queries && rt.reset_queries &&
		rt.timestamp && rt.query_results)
	{
		VkQueryPoolCreateInfo create;
		const char *skin_stats = getenv("HALO_RT_SKIN_STATS");
		int want_skin_times = (skin_stats && atoi(skin_stats) != 0);

		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		create.queryType = VK_QUERY_TYPE_TIMESTAMP;
		create.queryCount = 2;
		if (rt.create_queries(rt.device, &create, NULL, &rt.times) != VK_SUCCESS)
			rt.times = VK_NULL_HANDLE;
		if (want_skin_times && rt.create_queries(rt.device, &create, NULL, &rt.skin_times) != VK_SUCCESS)
			rt.skin_times = VK_NULL_HANDLE;
	}
	/* (what a hit reads: without its sets, no ray queries, as the shaders
	that trace bind them) */
	rt.update_after_bind = xgpu_vulkan_update_after_bind();
	rt.hit_current = -1;
	rt.hit_parity_set[0] = rt.hit_parity_set[1] = -1;
	if (rt.ready && !rt_hit_sets_make_init())
		rt.ready = 0;
	/* (the large meshes' compaction) */
	if (rt.ready && rt.properties && rt.copy && rt.create_queries && rt.reset_queries && rt.query_results)
	{
		VkQueryPoolCreateInfo create;

		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		create.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
		create.queryCount = RT_COMPACTED;
		if (rt.create_queries(rt.device, &create, NULL, &rt.compacted_sizes) != VK_SUCCESS)
			rt.compacted_sizes = VK_NULL_HANDLE;
	}
	return rt.ready;
}

void xgpu_vulkan_rt_destroy(void)
{
	int which;

	if (!rt.ready)
		return;
	rt_meshes_release();
	for (which = 0; which < RT_SCENES; which++)
	{
		if (rt.scenes[which].structure)
			rt.destroy(rt.device, rt.scenes[which].structure, NULL);
		rt_buffer_free(&rt.scenes[which].storage);
		rt_buffer_free(&rt.scenes[which].instances);
		rt_buffer_free(&rt.scenes[which].upload);
	}
	if (rt.empty.structure)
		rt.destroy(rt.device, rt.empty.structure, NULL);
	rt_buffer_free(&rt.empty.storage);
	rt_buffer_free(&rt.empty.instances);
	/* (the caller has waited for the device) */
	while (rt.garbage_count)
	{
		struct rt_garbage *item = &rt.garbage[--rt.garbage_count];

		if (item->structure)
			rt.destroy(rt.device, item->structure, NULL);
		rt_buffer_free(&item->buffer);
	}
	if (rt.times)
		rt.destroy_queries(rt.device, rt.times, NULL);
	if (rt.compacted_sizes)
		rt.destroy_queries(rt.device, rt.compacted_sizes, NULL);
	rt_buffer_free(&rt.hit_buffer);
	if (!rt.hit_uma_direct)
		free(rt.hit_words);
	rt.hit_words = NULL;
	rt.hit_uma_direct = 0;
	while (rt.skinned_count)
	{
		struct rt_skinned *object = rt.skinned[--rt.skinned_count];

		if (object->structure)
			rt.destroy(rt.device, object->structure, NULL);
		rt_buffer_free(&object->own);
		free(object);
	}
	{
		extern void rt_skin_cache_clear(void);

		rt_skin_cache_clear();
	}
	memset(rt.skinned_hash, 0, sizeof(rt.skinned_hash));
	for (which = 0; which < (int)RT_SKIN_FRAMES; which++)
	{
		rt_buffer_free(&rt.skin_frames[which]);
		rt_buffer_free(&rt.interp_jobs[which]);
		rt_buffer_free(&rt.interp_roots[which]);
	}
	rt_buffer_free(&rt.rests);
	rt_buffer_free(&rt.outs[0]);
	rt_buffer_free(&rt.outs[1]);
	rt_buffer_free(&rt.inv_binds);
	rt_buffer_free(&rt.keyframes);
	rt_buffer_free(&rt.skin_stand_in);
	rt_buffer_free(&rt.skin_scratch);
	if (rt.interp_pipeline)
		rt.destroy_pipeline(rt.device, rt.interp_pipeline, NULL);
	if (rt.interp_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.interp_pipeline_layout, NULL);
	if (rt.interp_pool)
		rt.destroy_pool(rt.device, rt.interp_pool, NULL);
	if (rt.interp_layout)
		rt.destroy_layout(rt.device, rt.interp_layout, NULL);
	free(rt.prev_inst[0]);
	free(rt.prev_inst[1]);
	if (rt.skin_times)
		rt.destroy_queries(rt.device, rt.skin_times, NULL);
	if (rt.omm_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_pipeline, NULL);
	if (rt.omm_windows_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_windows_pipeline, NULL);
	if (rt.omm_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.omm_pipeline_layout, NULL);
	if (rt.omm_pool)
		rt.destroy_pool(rt.device, rt.omm_pool, NULL);
	if (rt.omm_layout)
		rt.destroy_layout(rt.device, rt.omm_layout, NULL);
	rt_buffer_free(&rt.emitters_jobs);
	if (rt.emitters_pipeline)
		rt.destroy_pipeline(rt.device, rt.emitters_pipeline, NULL);
	if (rt.emitters_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.emitters_pipeline_layout, NULL);
	if (rt.emitters_pool)
		rt.destroy_pool(rt.device, rt.emitters_pool, NULL);
	if (rt.emitters_layout)
		rt.destroy_layout(rt.device, rt.emitters_layout, NULL);
	if (rt.skin_pipeline)
		rt.destroy_pipeline(rt.device, rt.skin_pipeline, NULL);
	if (rt.skin_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.skin_pipeline_layout, NULL);
	if (rt.skin_pool)
		rt.destroy_pool(rt.device, rt.skin_pool, NULL);
	if (rt.skin_layout)
		rt.destroy_layout(rt.device, rt.skin_layout, NULL);
	for (which = 0; which < 2; which++)
	{
		if (rt.instances_pipelines[which])
			rt.destroy_pipeline(rt.device, rt.instances_pipelines[which], NULL);
	}
	if (rt.instances_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.instances_pipeline_layout, NULL);
	if (rt.instances_pool)
		rt.destroy_pool(rt.device, rt.instances_pool, NULL);
	if (rt.instances_layout)
		rt.destroy_layout(rt.device, rt.instances_layout, NULL);
	rt_buffer_free(&rt.transforms);
	rt_buffer_free(&rt.gpu_instances);
	if (rt.stand_in)
		xgpu_vulkan_image_destroy(rt.stand_in);
	if (rt.stand_in_black)
		xgpu_vulkan_image_destroy(rt.stand_in_black);
	if (rt.stand_in_flat_normal)
		xgpu_vulkan_image_destroy(rt.stand_in_flat_normal);
	if (rt.cube_stand_in)
		xgpu_vulkan_image_destroy(rt.cube_stand_in);
	if (rt.hit_pool)
		rt.destroy_pool(rt.device, rt.hit_pool, NULL);
	if (rt.hit_layout)
		rt.destroy_layout(rt.device, rt.hit_layout, NULL);
	free(rt.garbage);
	/* (the blocks, every buffer in them let go of above) */
	while (rt.blocks)
		rt_block_free(rt.blocks);
	free(rt.given);
	free(rt.instances_now);
	free(rt.instances_last);
	free(rt.built_spheres);
	free(rt.records);
	memset(&rt, 0, sizeof(rt));
}
