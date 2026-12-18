/*
XGPU_VULKAN_RT_EMITTERS.C

Level and model emitters list construction (CPU and lt/emitters.comp GPU
compute path), still and dynamic object glow extraction/hashing, and camera
frustum helpers.

Render thread alone, as the core.
*/

#include "xgpu_vulkan_rt_internal.h"

static int rt_emitter_sources_put(const void *words, uint32_t count)
{
	if (rt.emitter_sources_count + count > rt.emitter_sources_room)
	{
		uint32_t room = rt.emitter_sources_room ? rt.emitter_sources_room : 4096u;
		uint32_t *now, *made;

		while (rt.emitter_sources_count + count > room)
			room *= 2u;
		now = realloc(rt.emitter_sources_now, room * sizeof(uint32_t));
		if (now)
			rt.emitter_sources_now = now;
		made = realloc(rt.emitter_sources_made, room * sizeof(uint32_t));
		if (made)
			rt.emitter_sources_made = made;
		if (!now || !made)
			return 0;
		rt.emitter_sources_room = room;
	}
	memcpy(rt.emitter_sources_now + rt.emitter_sources_count, words, count * sizeof(uint32_t));
	rt.emitter_sources_count += count;
	return 1;
}

/* an instance's mesh, where the list can read it (NULL: not): the
structure's, an object's additive parts' (a GLOW instance's), a rigid
object's (its node's mesh) whose glow's light is not a light of its own (XGPU_WORLD_AO_INSTANCE_OWN_LIGHT: a light fixture lit
live), and a skinned object's (its pad its key, no such bit: its corners
the skinning's output this frame, its slot's, the old light tree's
tree_entry_corner) */
static const struct rt_mesh *rt_emitters_mesh(const struct xgpu_world_ao_instance *given)
{
	const struct rt_mesh *mesh;

	if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
		return NULL;
	if (given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE && given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT &&
		given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
		return NULL;
	mesh = rt.meshes[given->mesh];
	if (!mesh || !mesh->indexed)
		return NULL;
	/* (an object's additive parts: a rigid mesh, its glows' alone) */
	if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		return mesh->skinned ? NULL : mesh;
	if (mesh->skinned)
		return given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && given->pad ? mesh : NULL;
	return given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && (given->pad & XGPU_WORLD_AO_INSTANCE_OWN_LIGHT) ? NULL : mesh;
}

/* an emitter's words in the list (the old light tree's TREE_EMITTER_WORDS):
its corners (the structure's in the world, a model's in its mesh's space),
mesh, triangle, material, owner (the instance's custom index: 0 the
structure), slot (a model's instance's among the frame's slots,
RT_NOT_BUILT the structure's), whether it is a glow's (a GLOW instance's:
its emission its glow's, the old light tree's tree_glow, and no ray meets
it), and 1 where its material has an object's entries in the list (its
range's evaluation then made every frame: the old light tree's tree_still) */
#define RT_EMITTER_WORDS 16u

/* the list's instances by mesh, then owner (the structure's 0), then
their index (rt.emitter_order: mesh, owner, index) */
static int rt_emitter_order_by(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;
	int field;

	for (field = 0; field < 3; field++)
	{
		if (x[field] != y[field])
			return x[field] < y[field] ? -1 : 1;
	}
	return 0;
}

static int rt_emitter_slots_order(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;

	if (x[0] != y[0])
		return x[0] < y[0] ? -1 : 1;
	return x[1] < y[1] ? -1 : x[1] > y[1];
}

/* a given instance's slot among the list's (-1 none) */
static int rt_emitter_slot(const struct xgpu_world_ao_instance *given)
{
	uint32_t low = 0, high = rt.emitter_slot_count, key[2];

	key[0] = given->owner;
	key[1] = given->mesh;
	while (low < high)
	{
		uint32_t middle = (low + high) / 2u;

		if (rt_emitter_slots_order(rt.emitter_slots[middle], key) < 0)
			low = middle + 1u;
		else
			high = middle;
	}
	return low < rt.emitter_slot_count && !rt_emitter_slots_order(rt.emitter_slots[low], key) ? (int)low : -1;
}

/* whether a material glows on a given object instance this frame: a model
material whose object's self-illumination colour is not black (the
instance's colours, xgpu_stream.h's _INSTANCE_COLOURS: its draw's stage 1
c0); its emission is its evaluation's, lt/material.glsl's material_model */
static int rt_emitter_glows(uint32_t given, uint32_t material)
{
	uint32_t pairs = rt.given_count * 2u, first, count, k;

	if (!rt.colours || rt.colour_count < pairs || given >= rt.given_count || material >= XGPU_WORLD_RT_MATERIALS ||
		(rt.hit_words[RT_HIT_EVAL + material * 32u + 1u] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_MODEL)
		return 0;
	first = rt.colours[2u * given];
	count = rt.colours[2u * given + 1u];
	for (k = 0; k < count && pairs + 3u * (first + k) + 2u < rt.colour_count; k++)
	{
		const uint32_t *entry = rt.colours + pairs + 3u * (first + k);

		if (entry[0] == material)
			return (entry[1] & 0xFFFFFFu) != 0u;
	}
	return 0;
}

/* whether a triangle's material of a given instance emits: an environment
shader's with its self-illumination map (the structure), every one of an
object's additive parts (a GLOW instance's: its glow says how much), or a
model material that glows on that object (rt_emitter_glows) */
static int rt_emitter_is(uint32_t given, uint32_t material)
{
	uint32_t bits = rt.hit_words[RT_HIT_EVAL + material * 32u + 1u];

	if (rt.given[given].kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		return 1;
	if (rt.given[given].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE)
		return (bits & XGPU_WORLD_RT_EVAL_CLASS_MASK) == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT &&
			(bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION);
	return rt_emitter_glows(given, material);
}

int xgpu_vulkan_rt_material_alpha_tested(uint32_t material)
{
	if (!rt.ready || material >= XGPU_WORLD_RT_MATERIALS)
		return 1;
	return (rt.hit_words[RT_HIT_EVAL + material * 32u + 1u] & (1u << 10)) != 0u;
}

uint64_t xgpu_vulkan_rt_material_evals_serial(void)
{
	if (!rt.ready || !rt.hit_words)
		return 0;
	return rt.evals_serial;
}

int xgpu_vulkan_rt_material_eval_pbr(uint32_t material, uint32_t *out_bits, uint32_t *out_cube,
	float *out_perp_a, float *out_para_a)
{
	const uint32_t *eval;
	float perp_a = 0.0f, para_a = 0.0f;

	if (!rt.ready || !rt.hit_words || material >= XGPU_WORLD_RT_MATERIALS)
	{
		if (out_bits)
			*out_bits = 0u;
		if (out_cube)
			*out_cube = 0u;
		if (out_perp_a)
			*out_perp_a = 0.0f;
		if (out_para_a)
			*out_para_a = 0.0f;
		return 0;
	}
	eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
	memcpy(&perp_a, &eval[24u], sizeof(perp_a));
	memcpy(&para_a, &eval[25u], sizeof(para_a));
	if (out_bits)
		*out_bits = eval[1u];
	if (out_cube)
		*out_cube = eval[8u];
	if (out_perp_a)
		*out_perp_a = perp_a;
	if (out_para_a)
		*out_para_a = para_a;
	return 1;
}

/* room for a list of count words that no frame the GPU has still to
finish reads (0 none). A list that outgrows its room takes new room in the
hit table, which never gives words back: room twice its last, or a quarter
more than asked, so that a list growing a little each frame (a cutscene's
objects coming in, a co-op game's: about 170 skinned a frame) takes new room
a few times, not each frame. Taken at the count alone, b30's co-op opening
grew the table by 290 MB in a minute, to 512 MB, each growth a copy of the
whole table (the 4090's swapchain stalled for 2 s, then the device was lost) */
static uint32_t rt_emitter_list_room(uint32_t count)
{
	uint64_t done = xgpu_vulkan_completed();
	int which, k;

	for (k = 1; k <= RT_EMITTER_LISTS; k++)
	{
		which = (rt.emitter_list + k) % RT_EMITTER_LISTS;
		if (rt.emitter_lists[which].used > done)
			continue;
		if (rt.emitter_lists[which].capacity < count)
		{
			uint64_t wanted = (uint64_t)count + count / 4u, twice = 2ull * rt.emitter_lists[which].capacity;
			uint32_t capacity = (uint32_t)(wanted > twice ? wanted : twice), at;

			if (capacity < 4096u)
				capacity = 4096u;
			at = rt_hit_room(capacity);
			if (!at)
				return 0;
			rt.emitter_lists[which].at = at;
			rt.emitter_lists[which].capacity = capacity;
		}
		rt.emitter_list = which;
		return rt.emitter_lists[which].at;
	}
	return 0;
}

/* the objects' emitting keys (mesh, owner, material, glow: rt.emitter_keys'
order; a GLOW instance's material RT_EMITTER_ALL, its every triangle) */
#define RT_EMITTER_ALL 0xFFFFFFFFu
/* (a source of the list that is an object's keys, not a given instance) */
#define RT_EMITTER_KEYED 0x80000000u
#define RT_EMITTER_KEYS (RT_EMITTER_SLOTS * 8u)

static int rt_emitter_keys_order(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;
	int field;

	for (field = 0; field < 3; field++)
	{
		if (x[field] != y[field])
			return x[field] < y[field] ? -1 : 1;
	}
	return 0;
}

/* whether a key is the list's (rt.emitter_keys, sorted) */
static int rt_emitter_key_listed(const uint32_t key[4])
{
	uint32_t low = 0, high = rt.emitter_key_count;

	while (low < high)
	{
		uint32_t middle = (low + high) / 2u;

		if (rt_emitter_keys_order(rt.emitter_keys[middle], key) < 0)
			low = middle + 1u;
		else
			high = middle;
	}
	return low < rt.emitter_key_count && !rt_emitter_keys_order(rt.emitter_keys[low], key);
}

/* the given instances' emitting keys this frame into keys (at most room;
their count, room + 1 past it) */
static uint32_t rt_emitter_keys_now(uint32_t (*keys)[4], uint32_t room)
{
	uint32_t index, made = 0;

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		uint32_t first, number, k;

		if (given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || !rt_emitters_mesh(given))
			continue;
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		{
			if (made == room)
				return room + 1u;
			keys[made][0] = given->mesh;
			keys[made][1] = given->owner;
			keys[made][2] = RT_EMITTER_ALL;
			keys[made++][3] = 1u;
			continue;
		}
		if (!rt.colours || rt.colour_count < rt.given_count * 2u)
			continue;
		first = rt.colours[2u * index];
		number = rt.colours[2u * index + 1u];
		for (k = 0; k < number; k++)
		{
			uint32_t entry = rt.given_count * 2u + 3u * (first + k);

			if (entry + 2u >= rt.colour_count || !rt_emitter_glows(index, rt.colours[entry]))
				continue;
			if (made == room)
				return room + 1u;
			keys[made][0] = given->mesh;
			keys[made][1] = given->owner;
			keys[made][2] = rt.colours[entry];
			keys[made++][3] = 0u;
		}
	}
	return made;
}

/* ---------- the list's entries made on the GPU (lt/emitters.comp)

The list's 16 words an emitter are a function of what the GPU already has:
the meshes' corners, positions and triangles' materials in the hit table,
and each source's transform, owner, slot and emitting materials. The CPU
made them by walking every triangle of every source twice (a count, then
each entry written at its material's next place: ~125k entries, 8 MB, each
time an emitting object first appears). Now it works out each source's
place for each of its materials from the meshes' material counts alone
(rt_emitter_statics, once a mesh), and the kernel writes every entry at
its source's place for its material plus its rank in its mesh (how many of
the mesh's triangles before it have its material). The CPU's counting sort
put the entry there: within a material by source (the list's order), then
by triangle; a source's triangles of one material all emit or none do (the
answer is the source's and the material's). So the list is the same, word
for word, in the same order (the corners' arithmetic is the CPU's,
lt/emitters.comp says how). The header and the materials' ranges are the
CPU's as before; the box's
words are the kernel's. Where the kernel cannot be had, the CPU makes the
list as before. */

static int rt_word_order(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

/* a mesh's materials and its triangles' ranks (FALSE where they cannot be
had: the CPU's making then). Once a mesh: the hit table keeps the ranks
for the map's length, as it does the mesh's own words */
static int rt_emitter_statics(uint32_t id)
{
	static uint32_t counts[XGPU_WORLD_RT_MATERIALS], touched[XGPU_WORLD_RT_MATERIALS];
	struct rt_mesh *mesh = id < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[id] : NULL;
	uint32_t *ranks, triangle, material, materials_at, distinct = 0, at, index;

	if (!mesh || !mesh->indexed || !rt.hit_words)
		return 0;
	if (mesh->emitter_ranks)
		return mesh->emitter_ranks != RT_NO_RANKS;
	mesh->emitter_ranks = RT_NO_RANKS;
	if (!(ranks = malloc((size_t)mesh->count * 4u)))
		return 0;
	/* (as the CPU's making reads them: two to a word, the first low) */
	materials_at = rt.hit_words[RT_HIT_MESH + id * 4u + 2u];
	for (triangle = 0; triangle < mesh->count; triangle++)
	{
		material = (rt.hit_words[materials_at + (triangle >> 1)] >> ((triangle & 1u) << 4)) & 0xFFFFu;
		if (material >= XGPU_WORLD_RT_MATERIALS)
		{
			ranks[triangle] = 0u;
			continue;
		}
		if (!counts[material])
			touched[distinct++] = material;
		ranks[triangle] = counts[material]++;
	}
	/* (by material: the CPU's making's order of ranges) */
	qsort(touched, distinct, sizeof(touched[0]), rt_word_order);
	mesh->emitter_materials = malloc((distinct ? distinct : 1u) * sizeof(*mesh->emitter_materials));
	for (index = 0; index < distinct; index++)
	{
		if (mesh->emitter_materials)
		{
			mesh->emitter_materials[index][0] = touched[index];
			mesh->emitter_materials[index][1] = counts[touched[index]];
		}
		counts[touched[index]] = 0;
	}
	at = mesh->emitter_materials ? rt_hit_room(mesh->count) : 0u;
	if (at)
		rt_hit_write(at, ranks, mesh->count);
	free(ranks);
	if (!at)
	{
		free(mesh->emitter_materials);
		mesh->emitter_materials = NULL;
		return 0;
	}
	mesh->emitter_material_count = distinct;
	mesh->emitter_ranks = at;
	return 1;
}

/* the kernel's pipeline, made the first time (FALSE: none, the CPU's
making) */
int rt_emitters_pipeline_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[2];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_EMITTERS_SETS];
	VkDescriptorSetAllocateInfo allocate;
	const char *cpu;
	uint32_t which;

	if (rt.emitters_pipeline)
		return 1;
	if (rt.emitters_gpu_failed)
		return 0;
	rt.emitters_gpu_failed = 1;
	if ((cpu = getenv("HALO_RT_EMITTERS_CPU")) && atoi(cpu))
	{
		host_logf(HOST_LOG_INFO, "vulkan: the light tree's emitters' list made on the CPU (HALO_RT_EMITTERS_CPU)");
		return 0;
	}
	if (!rt.create_pipeline_layout || !rt.create_compute || !rt.bind_pipeline || !rt.bind_sets || !rt.dispatch ||
		!rt.push_constants || !(module = xgpu_vulkan_lt_kernel("emitters.comp")))
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 2; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 2;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.emitters_layout) != VK_SUCCESS)
	{
		rt.emitters_layout = VK_NULL_HANDLE;
		goto failed;
	}
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.size = 4;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.emitters_layout;
	pipeline_layout.pushConstantRangeCount = 1;
	pipeline_layout.pPushConstantRanges = &push;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.emitters_pipeline_layout) != VK_SUCCESS)
	{
		rt.emitters_pipeline_layout = VK_NULL_HANDLE;
		goto failed;
	}
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_EMITTERS_SETS * 2u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_EMITTERS_SETS;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.emitters_pool) != VK_SUCCESS)
	{
		rt.emitters_pool = VK_NULL_HANDLE;
		goto failed;
	}
	for (which = 0; which < RT_EMITTERS_SETS; which++)
		layouts[which] = rt.emitters_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.emitters_pool;
	allocate.descriptorSetCount = RT_EMITTERS_SETS;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.emitters_sets) != VK_SUCCESS)
		goto failed;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.emitters_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.emitters_pipeline) != VK_SUCCESS)
	{
		rt.emitters_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	memset(rt.emitters_set_used, 0, sizeof(rt.emitters_set_used));
	rt.emitters_gpu_failed = 0;
	return 1;
failed:
	host_logf(HOST_LOG_WARN, "vulkan: the light tree's emitters' list cannot be made on the GPU: made on the CPU");
	return 0;
}

/* a set of the kernel's that no work still to run reads (-1 none: every
one this frame's), the oldest waited for where none is free */
static int rt_emitters_set(void)
{
	uint64_t serial = xgpu_vulkan_serial(), done = xgpu_vulkan_completed(), oldest = UINT64_MAX;
	int which, set = -1;

	for (which = 0; which < RT_EMITTERS_SETS; which++)
	{
		if (rt.emitters_set_used[which] < serial && rt.emitters_set_used[which] <= done)
			return which;
		if (rt.emitters_set_used[which] < oldest)
		{
			oldest = rt.emitters_set_used[which];
			set = which;
		}
	}
	if (set < 0 || oldest >= serial)
		return -1;
	xgpu_vulkan_wait(oldest);
	return set;
}

/* the kernel's making of a list (jobs, its sources' triangles) into the
hit table, recorded in the early commands (before every pass of the frame
that reads the list): the entries and the box's least and most, then the
box's extent, then the list read by everything after */
static void rt_emitters_record(int set, const struct rt_buffer *jobs, uint32_t triangles)
{
	VkDescriptorBufferInfo buffers[2];
	VkWriteDescriptorSet writes[2];
	VkMemoryBarrier barrier;
	VkCommandBuffer commands;
	uint32_t mode, groups, index;

	memset(buffers, 0, sizeof(buffers));
	buffers[0].buffer = rt.hit_buffer.buffer;
	buffers[0].range = VK_WHOLE_SIZE;
	buffers[1].buffer = jobs->buffer;
	buffers[1].range = VK_WHOLE_SIZE;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 2; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = rt.emitters_sets[set];
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[index].pBufferInfo = &buffers[index];
	}
	rt.update_sets(rt.device, 2, writes, 0, NULL);
	rt.emitters_set_used[set] = xgpu_vulkan_serial();
	commands = xgpu_vulkan_early_commands();
	xgpu_vulkan_work_timed(commands, "light tree emitters", 0);
	rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.emitters_pipeline);
	rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.emitters_pipeline_layout, 0, 1, &rt.emitters_sets[set], 0,
		NULL);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	groups = (triangles + 63u) / 64u;
	mode = 0;
	rt.push_constants(commands, rt.emitters_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &mode);
	rt.dispatch(commands, groups < RT_EMITTERS_GROUPS ? groups : RT_EMITTERS_GROUPS, 1, 1);
	/* (the box's least and most, all the groups', before its extent) */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
		NULL, 0, NULL);
	mode = 1;
	rt.push_constants(commands, rt.emitters_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &mode);
	rt.dispatch(commands, 1, 1, 1);
	/* (the list written before every reader, and before a later making's
	writes to the same words) */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
		NULL, 0, NULL);
	xgpu_vulkan_work_timed(commands, NULL, 1);
}

/* (whether a list is being made (xgpu_vulkan_rt_emitters): the last one's
entries are not made again while it is, a larger hit table noted instead,
and made again only where no list comes of it) */
static int rt_emitters_making, rt_emitters_again_due;

/* the current list's entries made again (a new, larger hit table: its
CPU's copy has none of the GPU's words), into the new buffer, by the same
jobs; its room marked as read this frame, so no later list takes it until
the GPU is past this making */
void rt_emitters_gpu_again(void)
{
	int set;

	if (!rt.emitters_gpu || !rt.emitters_jobs.buffer)
		return;
	if (rt_emitters_making)
	{
		rt_emitters_again_due = 1;
		return;
	}
	set = rt_emitters_set();
	if (set < 0)
	{
		/* (none: the list made again at its next asking) */
		host_logf(HOST_LOG_WARN, "vulkan: the emitters' list could not be made again in the larger hit table");
		rt.emitters_gpu = 0;
		rt.emitter_sources_made_count = 0;
		return;
	}
	rt_emitters_record(set, &rt.emitters_jobs, rt.emitters_jobs_triangles);
	rt.emitter_lists[rt.emitter_list].used = xgpu_vulkan_serial();
}

/* (the kernel's state for one source of the list's order: its emitting
materials' answers (by stamp), as the CPU's making finds them) */
static uint32_t rt_emitters_stamp, rt_emitters_asked[XGPU_WORLD_RT_MATERIALS],
	rt_emitters_answer[XGPU_WORLD_RT_MATERIALS];

/* source k (rt.emitter_order's) begun: its glow and slot (RT_NOT_BUILT the
structure's), and whether every material of it emits (a GLOW instance's) */
static void rt_emitters_source(uint32_t k, uint32_t *glow, uint32_t *slot, uint32_t *all)
{
	uint32_t source = rt.emitter_order[k][2], mesh_id = rt.emitter_order[k][0], owner = rt.emitter_order[k][1], key;
	uint32_t pair[2] = { owner, mesh_id }, low_s = 0, high_s = rt.emitter_slot_count;

	if (!++rt_emitters_stamp)
	{
		memset(rt_emitters_asked, 0, sizeof(rt_emitters_asked));
		rt_emitters_stamp = 1;
	}
	*glow = *all = 0;
	*slot = RT_NOT_BUILT;
	if (!(source & RT_EMITTER_KEYED))
		return;
	for (key = source & ~RT_EMITTER_KEYED; key < rt.emitter_key_count && rt.emitter_keys[key][0] == mesh_id &&
		rt.emitter_keys[key][1] == owner; key++)
	{
		if (rt.emitter_keys[key][2] == RT_EMITTER_ALL)
			*all = 1;
		else if (rt.emitter_keys[key][2] < XGPU_WORLD_RT_MATERIALS)
		{
			rt_emitters_asked[rt.emitter_keys[key][2]] = rt_emitters_stamp;
			rt_emitters_answer[rt.emitter_keys[key][2]] = 1u;
		}
		*glow |= rt.emitter_keys[key][3];
	}
	while (low_s < high_s)
	{
		uint32_t middle = (low_s + high_s) / 2u;

		if (rt_emitter_slots_order(rt.emitter_slots[middle], pair) < 0)
			low_s = middle + 1u;
		else
			high_s = middle;
	}
	*slot = low_s;
}

/* whether material emits on source k (begun by rt_emitters_source) */
static uint32_t rt_emitters_emits(uint32_t k, uint32_t material, uint32_t all)
{
	uint32_t source = rt.emitter_order[k][2];

	if (rt_emitters_asked[material] != rt_emitters_stamp)
	{
		rt_emitters_asked[material] = rt_emitters_stamp;
		rt_emitters_answer[material] = source & RT_EMITTER_KEYED ? all : (uint32_t)rt_emitter_is(source, material);
	}
	return rt_emitters_answer[material];
}

/* a float's bits in an order that keeps the floats' (lt/emitters.comp's
ordered) */
static uint32_t rt_emitters_ordered(float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits & 0x80000000u ? ~bits : bits | 0x80000000u;
}

/* the list of the ordered sources (rt.emitter_order's) made on the GPU:
1 made (its word, entries and objects' entries out), 0 not (no room
taken: the CPU's making then), -1 no room for it */
static int rt_emitters_gpu_make(uint32_t ordered, uint32_t *made_at, uint32_t *made_count, uint32_t *made_objects)
{
	static uint32_t counts[XGPU_WORLD_RT_MATERIALS], objects[XGPU_WORLD_RT_MATERIALS], places[XGPU_WORLD_RT_MATERIALS];
	struct rt_buffer jobs;
	uint32_t k, index, material, total = 0, triangles = 0, pairs = 0, ranges = 0, first = 0, list, keyed_total = 0;
	uint32_t glow, slot, all, header[8], *words, *range_words, job_words;
	int set = 0;

	if (!rt.hit_buffer.buffer || !rt_emitters_pipeline_make())
		return 0;
	/* (each source's mesh's materials and ranks: these may take room) */
	for (k = 0; k < ordered; k++)
		if (!rt_emitter_statics(rt.emitter_order[k][0]))
			return 0;
	/* (counted, as the CPU's first pass counts them: each material's
	entries, and its objects') */
	memset(counts, 0, sizeof(counts));
	memset(objects, 0, sizeof(objects));
	for (k = 0; k < ordered; k++)
	{
		const struct rt_mesh *mesh = rt.meshes[rt.emitter_order[k][0]];
		uint32_t keyed = (rt.emitter_order[k][2] & RT_EMITTER_KEYED) != 0u;

		rt_emitters_source(k, &glow, &slot, &all);
		for (index = 0; index < mesh->emitter_material_count; index++)
		{
			material = mesh->emitter_materials[index][0];
			if (!rt_emitters_emits(k, material, all))
				continue;
			counts[material] += mesh->emitter_materials[index][1];
			objects[material] += keyed ? mesh->emitter_materials[index][1] : 0u;
			total += mesh->emitter_materials[index][1];
			keyed_total += keyed ? mesh->emitter_materials[index][1] : 0u;
			pairs++;
		}
		triangles += mesh->count;
	}
	/* (the kernel's jobs (made here, then copied into their buffer, which
	is written only) and a set for it, before the list's room is taken:
	nothing fails past it) */
	memset(&jobs, 0, sizeof(jobs));
	job_words = 8u + 32u * ordered + 4u * pairs;
	words = total ? calloc(job_words, 4u) : NULL;
	if (total && (!words || !rt_buffer_make((VkDeviceSize)job_words * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST,
		&jobs)))
	{
		free(words);
		return 0;
	}
	if (total && (set = rt_emitters_set()) < 0)
	{
		free(words);
		rt_buffer_free(&jobs);
		return 0;
	}
	list = rt_emitter_list_room(8u + total * RT_EMITTER_WORDS + 3u * total);
	if (!list)
	{
		free(words);
		rt_buffer_free(&jobs);
		return -1;
	}
	/* (each material's first place, and its range after the entries, as
	the CPU's: the old light tree's TREE_MATERIALS) */
	range_words = malloc((size_t)(total ? total : 1u) * 3u * 4u);
	for (material = 0; material < XGPU_WORLD_RT_MATERIALS; material++)
	{
		places[material] = first;
		if (!counts[material])
			continue;
		if (range_words)
		{
			range_words[ranges * 3u] = material;
			range_words[ranges * 3u + 1u] = first;
			range_words[ranges * 3u + 2u] = counts[material];
		}
		else
		{
			uint32_t range[3] = { material, first, counts[material] };

			rt_hit_write(list + 8u + total * RT_EMITTER_WORDS + ranges * 3u, range, 3);
		}
		ranges++;
		first += counts[material];
	}
	if (range_words && ranges)
		rt_hit_write(list + 8u + total * RT_EMITTER_WORDS, range_words, 3u * ranges);
	free(range_words);
	/* (the header: the count, the box's least and most corners where the
	kernel's atomics start from (the CPU's 1e30 and -1e30: its least and
	its extent the kernel's), the ranges' count; no entries, the CPU's
	zeros) */
	header[0] = total;
	for (index = 0; index < 3; index++)
	{
		header[1 + index] = total ? rt_emitters_ordered(1.0e30f) : 0u;
		header[4 + index] = total ? rt_emitters_ordered(-1.0e30f) : 0u;
	}
	header[7] = ranges;
	rt_hit_write(list, header, 8);
	*made_at = list;
	*made_count = total;
	*made_objects = keyed_total;
	if (rt.emitters_jobs.buffer)
		rt_garbage_add(&rt.emitters_jobs, VK_NULL_HANDLE);
	memset(&rt.emitters_jobs, 0, sizeof(rt.emitters_jobs));
	rt.emitters_gpu = 0;
	/* (nothing for the GPU to write) */
	if (!total)
		return 1;
	/* (the jobs: the sources in the list's order, each material's place at
	each source as the CPU's second pass takes them) */
	words[0] = list;
	words[1] = ordered;
	words[2] = triangles;
	words[3] = total;
	pairs = 0;
	triangles = 0;
	for (k = 0; k < ordered; k++)
	{
		uint32_t mesh_id = rt.emitter_order[k][0], given = rt.emitter_order[k][2], *source = words + 8u + 32u * k;
		const struct rt_mesh *mesh = rt.meshes[mesh_id];
		const uint32_t *record = rt.hit_words + RT_HIT_MESH + mesh_id * 4u;

		rt_emitters_source(k, &glow, &slot, &all);
		source[0] = triangles;
		source[1] = mesh->count;
		source[2] = mesh_id;
		source[3] = rt.emitter_order[k][1];
		source[4] = slot;
		source[5] = glow;
		source[6] = given & RT_EMITTER_KEYED ? 0u : 1u;
		source[7] = record[0];
		source[8] = record[2];
		source[9] = record[2] + (mesh->count + 1u) / 2u;
		source[10] = mesh->emitter_ranks;
		source[11] = pairs;
		if (!(given & RT_EMITTER_KEYED))
			memcpy(source + 16, rt.given[given].transform, sizeof(rt.given[given].transform));
		for (index = 0; index < mesh->emitter_material_count; index++)
		{
			uint32_t *pair = words + 8u + 32u * ordered + 4u * pairs;

			material = mesh->emitter_materials[index][0];
			if (!rt_emitters_emits(k, material, all))
				continue;
			pair[0] = material;
			pair[1] = places[material];
			pair[2] = objects[material] != 0u;
			pair[3] = 0u;
			places[material] += mesh->emitter_materials[index][1];
			pairs++;
		}
		source[12] = pairs - source[11];
		triangles += mesh->count;
	}
	memcpy(jobs.mapped, words, (size_t)job_words * 4u);
	free(words);
	rt_emitters_record(set, &jobs, triangles);
	rt.emitters_jobs = jobs;
	rt.emitters_jobs_triangles = triangles;
	rt.emitters_gpu = 1;
	return 1;
}

uint32_t xgpu_vulkan_rt_emitters(uint32_t *at, uint32_t *count)
{
	static uint32_t now[RT_EMITTER_KEYS][4];
	/* (the last frame's keys found all listed, and the version of the list's
	they were found in: the same keys in the same list need no search) */
	static uint32_t listed[RT_EMITTER_KEYS][4], listed_count, listed_version;
	static int listed_valid;
	uint32_t index, total = 0, list = 0, written = 0, header[8], keys_now, k, objects_written = 0;
	float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f }, size[3];
	int pass, axis, fresh, same, gpu;

	*at = *count = 0;
	if (!rt.ready || !rt.hit_words)
		return 0;
	if (!rt.emitter_keys && !(rt.emitter_keys = malloc(sizeof(*rt.emitter_keys) * RT_EMITTER_KEYS)))
		return 0;
	/* (what the list is made from, and made again when it changes: the
	structure's instances, their meshes had or not, the materials'
	evaluations and the meshes; and each object's emitting materials (its
	keys: not where it is, a model's corners its mesh's, placed each frame by
	its slot, xgpu_vulkan_rt_emitter_slots_at). Those of the structure and
	the serials as words, compared with the ones the list was made from:
	same, where they are all the same) */
	rt.emitter_sources_count = 0;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		uint32_t words[14];

		if (given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE)
			continue;
		memcpy(words, given->transform, sizeof(given->transform));
		words[12] = given->mesh;
		words[13] = rt_emitters_mesh(given) != NULL;
		if (!rt_emitter_sources_put(words, 14u))
			return 0;
	}
	if (!rt_emitter_sources_put(&rt.evals_serial, 2u) || !rt_emitter_sources_put(&rt.meshes_serial, 2u))
		return 0;
	same = rt.emitters_generation && rt.emitter_sources_made_count == rt.emitter_sources_count &&
		!memcmp(rt.emitter_sources_now, rt.emitter_sources_made, rt.emitter_sources_count * sizeof(uint32_t));
	keys_now = rt_emitter_keys_now(now, RT_EMITTER_KEYS);
	/* (made again only where the structure, the materials or the meshes
	changed, or an object has an emitting material the list has not: an
	object that leaves, or whose material stops glowing, keeps its entries,
	which light nothing while it is not in the scene (its slot not built,
	tree_entry_here) or its colour is black (its emission 0: its leaf's power
	0, tree_leaf), so the list is not made again as objects come and go) */
	fresh = !same || keys_now > RT_EMITTER_KEYS;
	if (!fresh && !(listed_valid && listed_version == rt.emitter_keys_version && listed_count == keys_now &&
		!memcmp(listed, now, (size_t)keys_now * sizeof(now[0]))))
	{
		for (k = 0; !fresh && k < keys_now; k++)
			fresh = !rt_emitter_key_listed(now[k]);
		if (!fresh)
		{
			memcpy(listed, now, (size_t)keys_now * sizeof(now[0]));
			listed_count = keys_now;
			listed_version = rt.emitter_keys_version;
			listed_valid = 1;
		}
	}
	if (!fresh)
	{
		rt.emitter_lists[rt.emitter_list].used = xgpu_vulkan_serial();
		*at = rt.emitters_at;
		*count = rt.emitters_count;
		return rt.emitters_generation;
	}
	/* (the list's keys: this frame's, and the list's own kept where the
	meshes are the same (same) and they are not more than this
	frame's (so the kept keys of objects gone stay fewer than the list's
	live ones)) */
	{
		uint32_t kept = 0, merged = 0;

		if (keys_now > RT_EMITTER_KEYS)
			keys_now = 0;
		qsort(now, keys_now, sizeof(now[0]), rt_emitter_keys_order);
		if (same)
		{
			for (k = 0; k < rt.emitter_key_count; k++)
			{
				uint32_t low_k = 0, high_k = keys_now;

				while (low_k < high_k)
				{
					uint32_t middle = (low_k + high_k) / 2u;

					if (rt_emitter_keys_order(now[middle], rt.emitter_keys[k]) < 0)
						low_k = middle + 1u;
					else
						high_k = middle;
				}
				if (!(low_k < keys_now && !rt_emitter_keys_order(now[low_k], rt.emitter_keys[k])))
					kept++;
			}
		}
		if (kept > keys_now || !same)
			rt.emitter_key_count = 0;
		/* (the union, by merging the two sorted lists) */
		{
			static uint32_t merged_keys[RT_EMITTER_KEYS][4];
			uint32_t a = 0, b = 0;

			while ((a < keys_now || b < rt.emitter_key_count) && merged < RT_EMITTER_KEYS)
			{
				int order = a == keys_now ? 1 : b == rt.emitter_key_count ? -1 :
					rt_emitter_keys_order(now[a], rt.emitter_keys[b]);

				if (order <= 0)
				{
					memcpy(merged_keys[merged++], now[a++], sizeof(merged_keys[0]));
					b += order == 0;
				}
				else
					memcpy(merged_keys[merged++], rt.emitter_keys[b++], sizeof(merged_keys[0]));
			}
			memcpy(rt.emitter_keys, merged_keys, (size_t)merged * sizeof(merged_keys[0]));
			rt.emitter_key_count = merged;
			rt.emitter_keys_version++;
		}
	}
	/* (counted, then written straight into place, a material's together: 8 words, then RT_EMITTER_WORDS an
	emitter, then each material's range (material, first, count; header word 7 their number), the old light tree's
	form: every triangle of the structure whose material's evaluation can emit, an environment shader's with its
	self-illumination, and every triangle of an object's emitting material (its keys); the objects' slots, an
	(owner, mesh) pair each, by owner and mesh. Within a material by mesh, owner and triangle (tree_emitter_of's
	order): the sources (the structure's instances and the objects' keys' (mesh, owner) pairs) taken by mesh and
	owner, each one's triangles in order, each entry written at its material's next place (a counting sort: no
	sort of the list, whose entries are 64 bytes each)) */
	if (!rt.emitter_slots && !(rt.emitter_slots = malloc(sizeof(*rt.emitter_slots) * RT_EMITTER_SLOTS)))
		return 0;
	if (!rt.emitter_order && !(rt.emitter_order = malloc(sizeof(*rt.emitter_order) * RT_EMITTER_SLOTS * 2u)))
		return 0;
	rt.emitter_slot_count = 0;
	{
		static uint32_t counts[XGPU_WORLD_RT_MATERIALS], places[XGPU_WORLD_RT_MATERIALS],
			objects[XGPU_WORLD_RT_MATERIALS];
		static uint32_t asked[XGPU_WORLD_RT_MATERIALS], answer[XGPU_WORLD_RT_MATERIALS], stamp;
		uint32_t ordered = 0, material, ranges = 0;

		/* (the sources: a structure instance (mesh, 0, its index, none);
		an object's keys' pair (mesh, owner, its first key, RT_EMITTER_ALL
		past the given ones)) */
		for (index = 0; index < rt.given_count && ordered < RT_EMITTER_SLOTS * 2u; index++)
		{
			if (rt.given[index].kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || !rt_emitters_mesh(&rt.given[index]))
				continue;
			rt.emitter_order[ordered][0] = rt.given[index].mesh;
			rt.emitter_order[ordered][1] = 0u;
			rt.emitter_order[ordered++][2] = index;
		}
		for (k = 0; k < rt.emitter_key_count && ordered < RT_EMITTER_SLOTS * 2u; k++)
		{
			const struct rt_mesh *mesh = rt.emitter_keys[k][0] < XGPU_STREAM_WORLD_AO_MESHES ?
				rt.meshes[rt.emitter_keys[k][0]] : NULL;

			if (k && rt.emitter_keys[k][0] == rt.emitter_keys[k - 1u][0] &&
				rt.emitter_keys[k][1] == rt.emitter_keys[k - 1u][1])
				continue;
			if (!mesh || !mesh->indexed)
				continue;
			/* (an object's slot, once; none past the slots' room) */
			if (rt.emitter_slot_count == RT_EMITTER_SLOTS)
				break;
			rt.emitter_slots[rt.emitter_slot_count][0] = rt.emitter_keys[k][1];
			rt.emitter_slots[rt.emitter_slot_count++][1] = rt.emitter_keys[k][0];
			rt.emitter_order[ordered][0] = rt.emitter_keys[k][0];
			rt.emitter_order[ordered][1] = rt.emitter_keys[k][1];
			rt.emitter_order[ordered++][2] = RT_EMITTER_KEYED | k;
		}
		qsort(rt.emitter_order, ordered, sizeof(*rt.emitter_order), rt_emitter_order_by);
		qsort(rt.emitter_slots, rt.emitter_slot_count, sizeof(*rt.emitter_slots), rt_emitter_slots_order);
		/* (its entries made on the GPU where they can be, the same list:
		rt_emitters_gpu_make; else by the CPU, below) */
		rt_emitters_making = 1;
		gpu = rt_emitters_gpu_make(ordered, &list, &written, &objects_written);
		memset(counts, 0, sizeof(counts));
		memset(objects, 0, sizeof(objects));
		for (pass = 0; pass < 2 && !gpu; pass++)
		{
			for (k = 0; k < ordered; k++)
			{
				uint32_t source = rt.emitter_order[k][2], keyed = (source & RT_EMITTER_KEYED) != 0u;
				uint32_t mesh_id = rt.emitter_order[k][0], owner = rt.emitter_order[k][1], glow = 0;
				const struct xgpu_world_ao_instance *given = keyed ? NULL : &rt.given[source];
				const struct rt_mesh *mesh = rt.meshes[mesh_id];
				const uint32_t *record = rt.hit_words + RT_HIT_MESH + mesh_id * 4u;
				uint32_t triangle, positions = record[2] + (mesh->count + 1u) / 2u, all = 0, key, slot = RT_NOT_BUILT;

				/* (this source's emitting materials: the structure's
				evaluations', an object's keys') */
				if (!++stamp)
				{
					memset(asked, 0, sizeof(asked));
					stamp = 1;
				}
				if (keyed)
				{
					uint32_t pair[2] = { owner, mesh_id }, low_s = 0, high_s = rt.emitter_slot_count;

					for (key = source & ~RT_EMITTER_KEYED; key < rt.emitter_key_count &&
						rt.emitter_keys[key][0] == mesh_id && rt.emitter_keys[key][1] == owner; key++)
					{
						if (rt.emitter_keys[key][2] == RT_EMITTER_ALL)
							all = 1;
						else if (rt.emitter_keys[key][2] < XGPU_WORLD_RT_MATERIALS)
						{
							asked[rt.emitter_keys[key][2]] = stamp;
							answer[rt.emitter_keys[key][2]] = 1u;
						}
						glow |= rt.emitter_keys[key][3];
					}
					while (low_s < high_s)
					{
						uint32_t middle = (low_s + high_s) / 2u;

						if (rt_emitter_slots_order(rt.emitter_slots[middle], pair) < 0)
							low_s = middle + 1u;
						else
							high_s = middle;
					}
					slot = low_s;
				}
				for (triangle = 0; triangle < mesh->count; triangle++)
				{
					uint32_t words[RT_EMITTER_WORDS], corner;

					material = (rt.hit_words[record[2] + (triangle >> 1)] >> ((triangle & 1u) << 4)) & 0xFFFFu;
					if (material >= XGPU_WORLD_RT_MATERIALS)
						continue;
					if (asked[material] != stamp)
					{
						asked[material] = stamp;
						answer[material] = keyed ? all : (uint32_t)rt_emitter_is(source, material);
					}
					if (!answer[material])
						continue;
					if (!pass)
					{
						counts[material]++;
						objects[material] += keyed;
						total++;
						continue;
					}
					for (corner = 0; corner < 3; corner++)
					{
						float local[3];
						uint32_t vertex = rt.hit_words[record[0] + triangle * 3u + corner];

						memcpy(local, rt.hit_words + positions + vertex * 3u, sizeof(local));
						if (given)
						{
							float world[3];

							/* (the list's box: where the structure is) */
							for (axis = 0; axis < 3; axis++)
							{
								world[axis] = given->transform[axis][0] * local[0] +
									given->transform[axis][1] * local[1] + given->transform[axis][2] * local[2] +
									given->transform[axis][3];
								low[axis] = world[axis] < low[axis] ? world[axis] : low[axis];
								high[axis] = world[axis] > high[axis] ? world[axis] : high[axis];
							}
							memcpy(words + corner * 3u, world, sizeof(world));
						}
						else
							memcpy(words + corner * 3u, local, sizeof(local));
					}
					words[9] = mesh_id;
					words[10] = triangle;
					words[11] = material;
					words[12] = owner;
					words[13] = slot;
					words[14] = glow;
					words[15] = objects[material] != 0u;
					if (places[material] < total)
					{
						rt_hit_write(list + 8u + places[material]++ * RT_EMITTER_WORDS, words, RT_EMITTER_WORDS);
						objects_written += keyed;
					}
					written++;
				}
			}
			if (!pass)
			{
				uint32_t first = 0;

				list = rt_emitter_list_room(8u + total * RT_EMITTER_WORDS + 3u * total);
				if (!list)
				{
					gpu = -1;
					break;
				}
				/* (each material's first place, and its range after the
				entries: the shader's normalization, the old light tree's
				TREE_MATERIALS) */
				for (material = 0; material < XGPU_WORLD_RT_MATERIALS; material++)
				{
					uint32_t range[3];

					places[material] = first;
					if (!counts[material])
						continue;
					range[0] = material;
					range[1] = first;
					range[2] = counts[material];
					rt_hit_write(list + 8u + total * RT_EMITTER_WORDS + ranges * 3u, range, 3);
					ranges++;
					first += counts[material];
				}
			}
		}
		header[7] = ranges;
	}
	/* (no list made (no room): the last one kept, its entries made again
	where the hit table grew meanwhile) */
	rt_emitters_making = 0;
	if (gpu < 0)
	{
		if (rt_emitters_again_due)
		{
			rt_emitters_again_due = 0;
			rt_emitters_gpu_again();
		}
		return 0;
	}
	rt_emitters_again_due = 0;
	if (!gpu)
	{
		/* (the CPU's: its entries in the hit table's copy too, no jobs to
		make them again from) */
		if (rt.emitters_jobs.buffer)
			rt_garbage_add(&rt.emitters_jobs, VK_NULL_HANDLE);
		memset(&rt.emitters_jobs, 0, sizeof(rt.emitters_jobs));
		rt.emitters_gpu = 0;
		written = written < total ? written : total;
		for (axis = 0; axis < 3; axis++)
		{
			size[axis] = written ? high[axis] - low[axis] : 0.0f;
			if (!written)
				low[axis] = 0.0f;
		}
		header[0] = written;
		memcpy(header + 1, low, sizeof(low));
		memcpy(header + 4, size, sizeof(size));
		rt_hit_write(list, header, 8);
	}
	rt.emitters_at = list;
	rt.emitters_count = written;
	memcpy(rt.emitter_sources_made, rt.emitter_sources_now, rt.emitter_sources_count * sizeof(uint32_t));
	rt.emitter_sources_made_count = rt.emitter_sources_count;
	(void)objects_written;
	rt.emitter_lists[rt.emitter_list].used = xgpu_vulkan_serial();
	if (!++rt.emitters_generation)
		rt.emitters_generation = 1;
	*at = list;
	*count = written;
	return rt.emitters_generation;
}
/* ---------- the still objects' glows (lt2's bake's lamps, lane C)

An object classed still (XGPU_WORLD_RT_FACT_STILL, not demoted: it never
moves) whose glow does not change gives its glow's light once, in the bake
(xgpu_vulkan_lt2_bake.c's lt2_bake_object_glows), with every bounce and the
still world's shadows, at no cost a frame; lane D's glows (8 a frame,
xgpu_vulkan_rt_glowing) are for the rest. Its glowing triangles: a rigid
instance's model materials that glow on it (rt_emitter_glows) and its GLOW
instances' additive parts (their glows' materials); a GLOW instance is its
object's, still where that object's own instance is. A glow that changes
(its self-illumination colour, or its glow's draw but its maps' place and
frame: a blinker, a fading screen) is seen to change and is lane D's from
then on, for the map. One that leaves the still set (moved, destroyed, a
glow that changes) leaves the list, and the bake bakes again where its
light reached (the bake's boxes) */
#define RT_GLOW_OBJECTS 8192u
static struct
{
	uint32_t object, hash;
	uint8_t changing;
} rt_glow_seen[RT_GLOW_OBJECTS];
static uint32_t rt_glows_baked[RT_GLOW_OBJECTS], rt_glows_baked_count;
static uint32_t rt_glow_still_objects[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];

static int rt_emitter_glows(uint32_t given, uint32_t material);

static int rt_glow_u32_order(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

static int rt_glow_u32_in(const uint32_t *sorted, uint32_t count, uint32_t value)
{
	uint32_t low = 0, high = count;

	while (low < high)
	{
		uint32_t middle = (low + high) / 2u;

		if (sorted[middle] < value)
			low = middle + 1u;
		else
			high = middle;
	}
	return low < count && sorted[low] == value;
}

/* (an object's part's glow's hash now (key: its object and mesh), against
the one first seen: changing once it differs, for the map; 1 changing) */
static int rt_glow_changing(uint32_t object, uint32_t hash)
{
	uint32_t slot = (object * 2654435761u) & (RT_GLOW_OBJECTS - 1u), k;

	for (k = 0; k < RT_GLOW_OBJECTS; k++, slot = (slot + 1u) & (RT_GLOW_OBJECTS - 1u))
	{
		if (!rt_glow_seen[slot].object)
		{
			rt_glow_seen[slot].object = object;
			rt_glow_seen[slot].hash = hash;
			return 0;
		}
		if (rt_glow_seen[slot].object == object)
		{
			if (!rt_glow_seen[slot].changing && rt_glow_seen[slot].hash != hash)
				host_logf(HOST_LOG_INFO, "vulkan: rt glows: an object's glow (key %08x) seen to change: lane D's "
					"from now, not the still world's (its hash %08x, first %08x)", object, hash, rt_glow_seen[slot].hash);
			rt_glow_seen[slot].changing |= rt_glow_seen[slot].hash != hash;
			return rt_glow_seen[slot].changing;
		}
	}
	return 1;
}

static uint32_t rt_glow_hash(uint32_t hash, const uint32_t *words, uint32_t count)
{
	uint32_t k;

	for (k = 0; k < count; k++)
		hash = (hash ^ words[k]) * 16777619u;
	return hash;
}

/* a given instance's glow's hash (its glowing materials' colours, or its
glows' draw but their maps' slots and place); 0 where it glows not */
static uint32_t rt_glow_instance_hash(uint32_t index)
{
	const struct xgpu_world_ao_instance *given = &rt.given[index];
	uint32_t hash = 2166136261u, k, glowing = 0;

	if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
	{
		for (k = 0; k < rt.glow_count[index]; k++)
		{
			const uint32_t *glow = rt.hit_words + RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY +
				((uint32_t)rt.glow_first[index] + k) * XGPU_WORLD_RT_GLOW_WORDS;

			hash = rt_glow_hash(hash, glow + 1, 55u);
			glowing = 1;
		}
		return glowing ? hash | 1u : 0u;
	}
	if (!rt.colours || rt.colour_count < rt.given_count * 2u)
		return 0;
	for (k = 0; k < rt.colours[2u * index + 1u]; k++)
	{
		uint32_t word = rt.given_count * 2u + 3u * (rt.colours[2u * index] + k);

		if (word + 2u >= rt.colour_count || !rt_emitter_glows(index, rt.colours[word]))
			continue;
		hash = rt_glow_hash(hash, rt.colours + word, 3u);
		glowing = 1;
	}
	return glowing ? hash | 1u : 0u;
}

/* whether a given instance is one whose glow the bake may take: a rigid
object's (not one lit as a light fixture, OWN_LIGHT; a placement the scene
takes for the structure, world_rt.c's lightmapped placements, too: its
facts name its object) or a GLOW instance, built, of an object classed
still (stills: the sorted still objects) */
static int rt_glow_still_instance(uint32_t index, const uint32_t *stills, uint32_t still_count)
{
	const struct xgpu_world_ao_instance *given = &rt.given[index];
	const struct rt_mesh *mesh;

	if (!rt.facts_known || (given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT && given->kind != XGPU_WORLD_AO_INSTANCE_GLOW &&
		(given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->mesh == rt.store_mesh)))
		return 0;
	if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES || !(mesh = rt.meshes[given->mesh]) || !mesh->indexed ||
		mesh->skinned || rt.built_of[index] == RT_NOT_BUILT)
		return 0;
	if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && (given->pad & XGPU_WORLD_AO_INSTANCE_OWN_LIGHT))
		return 0;
	return rt.facts[index][0] != 0xFFFFFFFFu && rt_glow_u32_in(stills, still_count, rt.facts[index][0]);
}

/* the still objects now (classed still, not placed, not demoted; an
object's instance or a lightmapped placement's), sorted */
static uint32_t rt_glow_stills(void)
{
	uint32_t index, count = 0;

	for (index = 0; rt.facts_known && index < rt.given_count; index++)
	{
		if ((rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_OBJECT ||
				rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE) &&
			(rt.facts[index][1] & (XGPU_WORLD_RT_FACT_STILL | XGPU_WORLD_RT_FACT_PLACED)) == XGPU_WORLD_RT_FACT_STILL &&
			rt_instance_flags(index) == SCENE_INSTANCE_STILL_BIT && rt.facts[index][0] != 0xFFFFFFFFu)
			rt_glow_still_objects[count++] = rt.facts[index][0];
	}
	qsort(rt_glow_still_objects, count, sizeof(uint32_t), rt_glow_u32_order);
	return count;
}

/* the still objects' glowing triangles now, as lt2's bake takes them: each
16 words, its first corner in the world (0-2), its mesh (3), its edges
(4-6, 8-10: wound toward its vertex normals) and area (7), its triangle
(11), its instance's built id this frame (12), its GLOW instance's glows'
first word in the hit table (13; 0xFFFFFFFF a model material's), its
material | its glows' count << 16 | two-sided << 31 (14) and its object's
handle (15). At most most written; the count of them all (out NULL:
counted alone). hash: the list's (its objects, meshes and places: what it
would be now) */
int xgpu_vulkan_rt_store_object_glows(float (*out)[16], int most, uint64_t hash[2]);

int xgpu_vulkan_rt_store_object_glows(float (*out)[16], int most, uint64_t hash[2])
{
	uint32_t still_count, index;
	int found = 0;

	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
	if (!rt.ready || !rt.hit_words)
		return 0;
	still_count = rt_glow_stills();
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const uint32_t *record;
		uint32_t glow_hash, triangles, corners, attributes, materials, positions, t, glows_at = 0xFFFFFFFFu, words[16];

		if (!rt_glow_still_instance(index, rt_glow_still_objects, still_count) ||
			!(glow_hash = rt_glow_instance_hash(index)) || rt_glow_changing(rt.facts[index][0] * 31u + given->mesh + 1u, glow_hash))
			continue;
		words[0] = rt.facts[index][0];
		words[1] = given->mesh;
		words[2] = given->kind;
		memcpy(words + 3, given->transform, sizeof(given->transform));
		rt_store_hash_words(hash, words, 15u);
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
			glows_at = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY + (uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
		record = rt.hit_words + RT_HIT_MESH + given->mesh * 4u;
		triangles = rt.meshes[given->mesh]->count;
		corners = record[0];
		attributes = record[1];
		materials = record[2];
		positions = materials + (triangles + 1u) / 2u;
		for (t = 0; t < triangles; t++)
		{
			uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, c, two_sided, g;
			float p[3][3], normal[3] = { 0.0f, 0.0f, 0.0f }, e1[3], e2[3], cross[3], area;
			int k, glowing = 0;

			if (material >= XGPU_WORLD_RT_MATERIALS)
				continue;
			if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
			{
				for (g = 0; g < rt.glow_count[index] && !glowing; g++)
					glowing = rt.hit_words[glows_at + g * XGPU_WORLD_RT_GLOW_WORDS + 1u] == material;
				two_sided = 1u;
			}
			else
			{
				glowing = rt_emitter_glows(index, material);
				two_sided = (rt.hit_words[RT_HIT_MATERIAL + material * 16u + 2u] & 2u) != 0u;
			}
			if (!glowing)
				continue;
			/* (counted alone: no list) */
			if (!out)
			{
				found++;
				continue;
			}
			for (c = 0; c < 3; c++)
			{
				uint32_t v = rt.hit_words[corners + t * 3u + c];
				float local[3], n[3], m[3];

				memcpy(local, rt.hit_words + positions + v * 3u, sizeof(local));
				rt_store_unfold(rt.hit_words[attributes + v * 6u + 2u], n);
				for (k = 0; k < 3; k++)
				{
					p[c][k] = given->transform[k][0] * local[0] + given->transform[k][1] * local[1] +
						given->transform[k][2] * local[2] + given->transform[k][3];
					m[k] = given->transform[k][0] * n[0] + given->transform[k][1] * n[1] + given->transform[k][2] * n[2];
					normal[k] += m[k];
				}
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
				uint32_t w;

				memcpy(out[found], p[0], sizeof(p[0]));
				memcpy(out[found] + 3, &given->mesh, sizeof(uint32_t));
				memcpy(out[found] + 4, e1, sizeof(e1));
				out[found][7] = area;
				memcpy(out[found] + 8, e2, sizeof(e2));
				memcpy(out[found] + 11, &t, sizeof(t));
				memcpy(out[found] + 12, &rt.built_of[index], sizeof(uint32_t));
				memcpy(out[found] + 13, &glows_at, sizeof(uint32_t));
				w = material | ((uint32_t)rt.glow_count[index] << 16) | (two_sided << 31);
				if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
					w = material | (two_sided << 31);
				memcpy(out[found] + 14, &w, sizeof(w));
				memcpy(out[found] + 15, &rt.facts[index][0], sizeof(uint32_t));
			}
			found++;
		}
	}
	return found;
}

/* the objects whose glows the bake holds now (handles, count of them):
lane D's glows leave them out while they stay still (xgpu_vulkan_rt_
glowing); none forgets them, and the glows seen to change (a map's) */
void xgpu_vulkan_rt_store_object_glows_baked(const uint32_t *objects, int count);

void xgpu_vulkan_rt_store_object_glows_baked(const uint32_t *objects, int count)
{
	if (!objects)
		memset(rt_glow_seen, 0, sizeof(rt_glow_seen));
	rt_glows_baked_count = 0;
	for (; objects && count > 0 && rt_glows_baked_count < RT_GLOW_OBJECTS; count--)
		rt_glows_baked[rt_glows_baked_count++] = *objects++;
	qsort(rt_glows_baked, rt_glows_baked_count, sizeof(uint32_t), rt_glow_u32_order);
}

static void rt_store_hash_u64(uint64_t hash[2], uint64_t value)
{
	uint32_t words[2] = { (uint32_t)value, (uint32_t)(value >> 32) };

	rt_store_hash_words(hash, words, 2u);
}

/* Hash all canonical fields of an additive xgpu_world_rt_glow record, excluding
runtime instance, material, and raw slot IDs, and mixing each map's texture
content hash. */
static void rt_store_hash_glow_canonical(uint64_t hash[2], const struct xgpu_world_rt_glow *glow,
	uint64_t (*slot_hash)(uint32_t))
{
	uint32_t head[54], xform[32], k;

	head[0] = glow->combiner_count;
	head[1] = glow->final_abcd;
	head[2] = glow->final_efg;
	head[3] = glow->map_count;
	head[4] = glow->map_flags;
	memcpy(&head[5], &glow->fade, sizeof(uint32_t));
	memcpy(&head[6], glow->rgb_inputs, sizeof(glow->rgb_inputs));
	memcpy(&head[14], glow->rgb_outputs, sizeof(glow->rgb_outputs));
	memcpy(&head[22], glow->alpha_inputs, sizeof(glow->alpha_inputs));
	memcpy(&head[30], glow->alpha_outputs, sizeof(glow->alpha_outputs));
	memcpy(&head[38], glow->c0, sizeof(glow->c0));
	memcpy(&head[46], glow->c1, sizeof(glow->c1));
	rt_store_hash_words(hash, head, 54u);
	memcpy(xform, glow->transforms, sizeof(xform));
	rt_store_hash_words(hash, xform, 32u);
	for (k = 0; k < glow->map_count && k < 4u; k++)
		rt_store_hash_u64(hash, slot_hash ? slot_hash(glow->slots[k]) : 0ull);
}

void xgpu_vulkan_rt_store_material_glow_hash(uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t));
void xgpu_vulkan_rt_store_material_glow_hash(uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t))
{
	uint32_t map, frame_at;

	if (!rt.ready || !rt.hit_words || material >= XGPU_WORLD_RT_MATERIALS)
		return;
	for (map = 0; map < 6u; map++)
		rt_store_hash_u64(hash, slot_hash ? slot_hash(rt.eval_slots[material][map]) : 0ull);
	frame_at = RT_HIT_EVAL_FRAME + rt.eval_frame * XGPU_WORLD_RT_MATERIALS * 8u + material * 8u;
	if (frame_at + 7u < rt.hit_capacity)
	{
		if ((rt.hit_words[frame_at + 6u] >> 24) == 0xFFu)
			rt_store_hash_words(hash, rt.hit_words + frame_at + 6u, 2u);
		else
			rt_store_hash_words(hash, rt.hit_words + frame_at + 3u, 3u);
	}
}

/* Canonical 128-bit content hash computed lazily from hit_words on first
glow-cache lookup (zero synchronous cost on BSP/non-glowing mesh uploads). */
static void rt_mesh_content_hash(uint32_t id, struct rt_mesh *mesh)
{
	static uint16_t ordinal[XGPU_WORLD_RT_MATERIALS];
	static uint16_t touched[XGPU_WORLD_RT_MATERIALS];
	const uint32_t *record, *indices, *attributes, *mat_words, *positions;
	uint32_t triangle_count, vertex_count, touched_count = 0, index;

	if (!mesh || mesh->content_hash_valid || !mesh->indexed || !rt.hit_words)
		return;
	record = rt.hit_words + RT_HIT_MESH + id * 4u;
	triangle_count = mesh->count;
	vertex_count = mesh->vertex_count;
	indices = rt.hit_words + record[0];
	attributes = rt.hit_words + record[1];
	mat_words = rt.hit_words + record[2];
	positions = mat_words + (triangle_count + 1u) / 2u;
	mesh->content_hash[0] = 0xcbf29ce484222325ull;
	mesh->content_hash[1] = 0x84222325cbf29ce4ull;
	rt_store_hash_words(mesh->content_hash, &triangle_count, 1u);
	rt_store_hash_words(mesh->content_hash, &vertex_count, 1u);
	rt_store_hash_words(mesh->content_hash, indices, triangle_count * 3u);
	for (index = 0; index < triangle_count; index++)
	{
		uint16_t m = (uint16_t)((mat_words[index >> 1] >> ((index & 1u) * 16u)) & 0xFFFFu);
		uint32_t ord;

		if (m >= XGPU_WORLD_RT_MATERIALS)
			m = 0;
		if (!ordinal[m])
		{
			ordinal[m] = (uint16_t)(touched_count + 1u);
			touched[touched_count++] = m;
		}
		ord = (uint32_t)(ordinal[m] - 1u);
		rt_store_hash_words(mesh->content_hash, &ord, 1u);
	}
	for (index = 0; index < touched_count; index++)
		ordinal[touched[index]] = 0;
	rt_store_hash_words(mesh->content_hash, positions, vertex_count * 3u);
	for (index = 0; index < vertex_count; index++)
		rt_store_hash_words(mesh->content_hash, attributes + index * 6u, 2u);
	mesh->content_hash_valid = 1;
}

void xgpu_vulkan_rt_store_glow_draw_hash(uint32_t mesh_id, uint32_t triangle, uint32_t glows_at, uint32_t glow_count,
	uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t));
void xgpu_vulkan_rt_store_glow_draw_hash(uint32_t mesh_id, uint32_t triangle, uint32_t glows_at, uint32_t glow_count,
	uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t))
{
	uint32_t g, found = 0;

	if (!rt.ready || !rt.hit_words)
		return;
	if (mesh_id < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mesh_id])
	{
		rt_mesh_content_hash(mesh_id, rt.meshes[mesh_id]);
		rt_store_hash_u64(hash, rt.meshes[mesh_id]->content_hash[0]);
		rt_store_hash_u64(hash, rt.meshes[mesh_id]->content_hash[1]);
	}
	rt_store_hash_words(hash, &triangle, 1u);
	if (glow_count > 64u)
		glow_count = 64u;
	for (g = 0; g < glow_count; g++)
	{
		uint32_t at = glows_at + g * XGPU_WORLD_RT_GLOW_WORDS;

		if (at + XGPU_WORLD_RT_GLOW_WORDS > rt.hit_capacity)
			break;
		if (rt.hit_words[at + 1u] == material)
		{
			struct xgpu_world_rt_glow glow;

			memcpy(&glow, rt.hit_words + at, sizeof(glow));
			rt_store_hash_glow_canonical(hash, &glow, slot_hash);
			found = 1;
			break;
		}
	}
	rt_store_hash_words(hash, &found, 1u);
}

int xgpu_vulkan_rt_store_object_glow_key(uint32_t mesh_id, uint32_t material, uint32_t built_id, uint32_t glows_at,
	uint32_t glow_count, const uint64_t shader_hash[2], uint64_t (*slot_hash)(uint32_t), uint64_t app_key[2]);
int xgpu_vulkan_rt_store_object_glow_key(uint32_t mesh_id, uint32_t material, uint32_t built_id, uint32_t glows_at,
	uint32_t glow_count, const uint64_t shader_hash[2], uint64_t (*slot_hash)(uint32_t), uint64_t app_key[2])
{
	uint32_t kind = glows_at != 0xFFFFFFFFu ? 1u : 0u;
	struct rt_mesh *mesh;

	app_key[0] = 0xcbf29ce484222325ull;
	app_key[1] = 0x84222325cbf29ce4ull;
	if (!rt.ready || !rt.hit_words || mesh_id >= XGPU_STREAM_WORLD_AO_MESHES || !(mesh = rt.meshes[mesh_id]) ||
		!mesh->indexed || material >= XGPU_WORLD_RT_MATERIALS)
		return 0;
	rt_mesh_content_hash(mesh_id, mesh);
	rt_store_hash_u64(app_key, shader_hash[0]);
	rt_store_hash_u64(app_key, shader_hash[1]);
	rt_store_hash_words(app_key, &kind, 1u);
	rt_store_hash_u64(app_key, mesh->content_hash[0]);
	rt_store_hash_u64(app_key, mesh->content_hash[1]);
	if (!kind)
	{
		const uint32_t *words = rt.hit_words + RT_HIT_MATERIAL + material * 16u;
		uint32_t colours[2] = { 0u, 0xFFFFFFFFu };
		uint32_t map, instances_at = rt.current >= 0 ? rt.instances_at : 0u;

		rt_store_hash_words(app_key, words + 2u, 2u);
		rt_store_hash_words(app_key, words + 5u, 2u);
		rt_store_hash_words(app_key, words + 15u, 1u);
		words = rt.hit_words + RT_HIT_EVAL + material * 32u;
		/* (skip word 0: load-order index, and words 2..9: raw texture slot IDs) */
		rt_store_hash_words(app_key, words + 1u, 1u);
		rt_store_hash_words(app_key, words + 10u, 22u);
		for (map = 0; map < 3u; map++)
			rt_store_hash_u64(app_key, slot_hash ? slot_hash(rt.eval_slots[material][map]) : 0ull);
		if (instances_at && built_id < SCENE_INSTANCES_MOST &&
			instances_at + 2u * built_id + 1u < rt.hit_capacity)
		{
			uint32_t first = rt.hit_words[instances_at + 2u * built_id];
			uint32_t cnt = rt.hit_words[instances_at + 2u * built_id + 1u];
			uint32_t k;

			for (k = 0; k < cnt; k++)
			{
				uint32_t entry = instances_at + 2u * SCENE_INSTANCES_MOST + 3u * (first + k);

				if (entry + 2u >= rt.hit_capacity)
					break;
				if (rt.hit_words[entry] == material)
				{
					colours[0] = rt.hit_words[entry + 1u];
					colours[1] = rt.hit_words[entry + 2u];
					break;
				}
			}
		}
		rt_store_hash_words(app_key, colours, 2u);
	}
	else
	{
		uint32_t g, found = 0;

		if (glow_count > 64u)
			glow_count = 64u;
		for (g = 0; g < glow_count; g++)
		{
			uint32_t at = glows_at + g * XGPU_WORLD_RT_GLOW_WORDS;

			if (at + XGPU_WORLD_RT_GLOW_WORDS > rt.hit_capacity)
				break;
			if (rt.hit_words[at + 1u] == material)
			{
				struct xgpu_world_rt_glow glow;

				memcpy(&glow, rt.hit_words + at, sizeof(glow));
				rt_store_hash_glow_canonical(app_key, &glow, slot_hash);
				found = 1;
				break;
			}
		}
		rt_store_hash_words(app_key, &found, 1u);
	}
	return 1;
}


/* the emitters' list's slots' words this frame (xgpu_vulkan_rt_emitter_slots_at's,
rt.emitter_slot_count of them, RT_EMITTER_SLOT_WORDS each) */
static void rt_emitter_slot_words(uint32_t *words)
{
	uint32_t index;

	/* (each slot's instance this frame: its transform and its built id;
	RT_NOT_BUILT where it is not built, which lights nothing) */
	for (index = 0; index < rt.emitter_slot_count; index++)
	{
		memset(words + index * RT_EMITTER_SLOT_WORDS, 0, RT_EMITTER_SLOT_WORDS * 4u);
		words[index * RT_EMITTER_SLOT_WORDS + 12u] = RT_NOT_BUILT;
		words[index * RT_EMITTER_SLOT_WORDS + 13u] = RT_NOT_BUILT;
	}
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		int slot;

		if (given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || !rt_emitters_mesh(given) ||
			(slot = rt_emitter_slot(given)) < 0)
			continue;
		memcpy(words + (uint32_t)slot * RT_EMITTER_SLOT_WORDS, given->transform, sizeof(given->transform));
		words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 12u] = rt.built_of[index];
		/* (a GLOW instance's: its glows' first word and count, none: no light) */
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		{
			words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 14u] = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY +
				(uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
			words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 15u] = rt.glow_count[index];
		}
		/* (a skinned one's: its positions' word in the skinning's output,
		its instance's space; not yet skinned, not built: no light) */
		if (rt.meshes[given->mesh]->skinned)
		{
			const struct rt_skinned *object = rt_skinned_find(given->pad);

			if (object && object->mesh == given->mesh && object->built && object->out_at != RT_NO_OUT &&
				rt.outs[rt.outs_parity].buffer)
				words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 13u] = object->out_at;
			else
				words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 12u] = RT_NOT_BUILT;
		}
	}
}

static uint32_t rt_glow_rigid_hash(uint32_t owner, const float transform[3][4])
{
	uint32_t words[12], h = owner * 0x9e3779b1u ^ 0x85ebca6bu;
	int i;

	memcpy(words, transform, sizeof(words));
	for (i = 0; i < 12; i++)
		h = (h ^ words[i]) * 0x9e3779b1u;
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

static uint32_t rt_glow_skinned_hash(uint32_t owner, uint32_t fact0)
{
	uint32_t h = owner * 0x9e3779b1u ^ fact0 * 0x85ebca6bu;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

void xgpu_vulkan_rt_set_eye(const float eye[3])
{
	if (!eye || !isfinite(eye[0]) || !isfinite(eye[1]) || !isfinite(eye[2]))
		return;
	rt.eye[0] = eye[0];
	rt.eye[1] = eye[1];
	rt.eye[2] = eye[2];
	rt.eye_valid = 1;
}

void xgpu_vulkan_rt_set_camera(const float camera[4][4])
{
	float rr, dd, aa, off_x, off_y, ax[3], rx_len, ry_len, ax_len;
	int k;

	if (!camera)
		return;
	xgpu_vulkan_rt_set_eye(camera[0]);
	for (k = 0; k < 4; k++)
	{
		if (!isfinite(camera[k][0]) || !isfinite(camera[k][1]) || !isfinite(camera[k][2]))
			return;
	}
	rr = camera[2][0] * camera[2][0] + camera[2][1] * camera[2][1] + camera[2][2] * camera[2][2];
	dd = camera[3][0] * camera[3][0] + camera[3][1] * camera[3][1] + camera[3][2] * camera[3][2];
	if (!(rr > 1.0e-12f) || !(dd > 1.0e-12f))
		return;
	off_x = (camera[1][0] * camera[2][0] + camera[1][1] * camera[2][1] + camera[1][2] * camera[2][2]) / rr;
	off_y = (camera[1][0] * camera[3][0] + camera[1][1] * camera[3][1] + camera[1][2] * camera[3][2]) / dd;
	for (k = 0; k < 3; k++)
		ax[k] = camera[1][k] - off_x * camera[2][k] - off_y * camera[3][k];
	aa = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
	if (!(aa > 1.0e-12f))
		return;
	ax_len = sqrtf(aa);
	rx_len = sqrtf(rr);
	ry_len = sqrtf(dd);
	for (k = 0; k < 3; k++)
	{
		rt.cam_eye[k] = camera[0][k];
		rt.cam_fwd[k] = ax[k] / ax_len;
		rt.cam_rx[k] = camera[2][k] / rx_len;
		rt.cam_ry[k] = camera[3][k] / ry_len;
	}
	rt.cam_tan_x = (rx_len / ax_len) * 1.15f;
	rt.cam_tan_y = (ry_len / ax_len) * 1.15f;
	rt.cam_off_x = off_x * (rx_len / ax_len);
	rt.cam_off_y = off_y * (ry_len / ax_len);
	rt.cam_sec_x = sqrtf(1.0f + rt.cam_tan_x * rt.cam_tan_x);
	rt.cam_sec_y = sqrtf(1.0f + rt.cam_tan_y * rt.cam_tan_y);
	rt.camera_valid = 1;
}

int rt_object_in_frustum(const struct rt_mesh *mesh, const float transform[3][4])
{
	float world_c[3], w[3], z, x, y, r, s0, s1, s2, smax, z_pos;
	int k;

	if (!rt.camera_valid)
		return 1;
	for (k = 0; k < 3; k++)
	{
		world_c[k] = transform[k][0] * mesh->centre[0] + transform[k][1] * mesh->centre[1] +
			transform[k][2] * mesh->centre[2] + transform[k][3];
		w[k] = world_c[k] - rt.cam_eye[k];
	}
	s0 = transform[0][0] * transform[0][0] + transform[1][0] * transform[1][0] + transform[2][0] * transform[2][0];
	s1 = transform[0][1] * transform[0][1] + transform[1][1] * transform[1][1] + transform[2][1] * transform[2][1];
	s2 = transform[0][2] * transform[0][2] + transform[1][2] * transform[1][2] + transform[2][2] * transform[2][2];
	smax = s0 > s1 ? (s0 > s2 ? s0 : s2) : (s1 > s2 ? s1 : s2);
	/* (generous 1.5x radius margin + 0.5 WU slack for animated limbs) */
	r = mesh->radius * sqrtf(smax > 1.0f ? smax : 1.0f) * 1.5f + 0.5f;
	z = w[0] * rt.cam_fwd[0] + w[1] * rt.cam_fwd[1] + w[2] * rt.cam_fwd[2];
	if (z < -r)
		return 0;
	z_pos = z > 0.0f ? z : 0.0f;
	x = (w[0] * rt.cam_rx[0] + w[1] * rt.cam_rx[1] + w[2] * rt.cam_rx[2]) - rt.cam_off_x * z_pos;
	if (fabsf(x) > z_pos * rt.cam_tan_x + r * rt.cam_sec_x)
		return 0;
	y = (w[0] * rt.cam_ry[0] + w[1] * rt.cam_ry[1] + w[2] * rt.cam_ry[2]) - rt.cam_off_y * z_pos;
	if (fabsf(y) > z_pos * rt.cam_tan_y + r * rt.cam_sec_y)
		return 0;
	return 1;
}

int xgpu_vulkan_rt_glowing(const float eye[3], uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS], int most)
{
	static float distances[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	static uint32_t *rigid_ht, *skinned_ht;
	static uint32_t ht_alloc;
	uint32_t ht_cap = 0, ht_mask = 0;
	int ht_built = 0, ht_ok = 0;
	uint32_t index;
	int count = 0, k;

	uint32_t still_count;

	xgpu_vulkan_rt_set_eye(eye);
	if (!rt.ready || !rt.hit_words || most <= 0)
		return 0;
	still_count = rt_glows_baked_count ? rt_glow_stills() : 0u;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh;
		uint32_t job[XGPU_VULKAN_RT_GLOW_JOB_WORDS], first, number, entry;
		float d2 = 0.0f;

		/* (a rigid object's, a held weapon's or the body seen from in first
		person, one casting no shadow, or a GLOW instance, built this frame;
		not a light fixture lit live, whose light is its own (rt_emitters_mesh's
		rule); not a skinned one, whose corners are the skinning's output, nor
		the first-person weapon, which is its view's alone: its object, held,
		is in the world too) */
		if (given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT && given->kind != XGPU_WORLD_AO_INSTANCE_PLAYER &&
			given->kind != XGPU_WORLD_AO_INSTANCE_SHADOWLESS && given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
			continue;
		if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES || !(mesh = rt.meshes[given->mesh]) || !mesh->indexed ||
			mesh->skinned || rt.built_of[index] == RT_NOT_BUILT)
			continue;
		if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW && (given->pad & XGPU_WORLD_AO_INSTANCE_OWN_LIGHT))
			continue;
		/* (not the structure's own glows: lt2's bake lights them, still) */
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW && (given->pad & XGPU_WORLD_AO_INSTANCE_STILL_GLOW))
			continue;
		/* (a still object's whose glow the bake holds: the bake's light,
		xgpu_vulkan_rt_store_object_glows; one demoted is lane D's at once) */
		if (rt_glows_baked_count && rt.facts_known && rt.facts[index][0] != 0xFFFFFFFFu &&
			rt_glow_u32_in(rt_glows_baked, rt_glows_baked_count, rt.facts[index][0]) &&
			rt_glow_still_instance(index, rt_glow_still_objects, still_count))
			continue;
		memset(job, 0, sizeof(job));
		memcpy(job, given->transform, sizeof(given->transform));
		job[12] = given->mesh;
		job[13] = given->owner;
		job[14] = rt.built_of[index];
		for (k = 0; k < 3; k++)
			d2 += (given->transform[k][3] - eye[k]) * (given->transform[k][3] - eye[k]);
		job[18] = 0xFFFFFFFFu;
		job[19] = (given->kind == XGPU_WORLD_AO_INSTANCE_PLAYER || given->owner >= 0xFFFFF0u) ? 0x80000000u : 0u;
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		{
			uint32_t other;

			if (!rt.glow_count[index])
				continue;
			job[15] = XGPU_VULKAN_RT_GLOW_ALL;
			/* Lazily build O(1) carrier lookup hash tables on the first GLOW
			instance of the frame so carrier resolution is O(N) total instead of O(N^2). */
			if (!ht_built)
			{
				ht_built = 1;
				ht_cap = 256u;
				while (ht_cap < rt.given_count * 2u)
					ht_cap *= 2u;
				if (ht_cap > ht_alloc)
				{
					uint32_t *new_rigid = malloc(ht_cap * sizeof(uint32_t));
					uint32_t *new_skinned = malloc(ht_cap * sizeof(uint32_t));

					if (new_rigid && new_skinned)
					{
						free(rigid_ht);
						free(skinned_ht);
						rigid_ht = new_rigid;
						skinned_ht = new_skinned;
						ht_alloc = ht_cap;
					}
					else
					{
						free(new_rigid);
						free(new_skinned);
					}
				}
				if (rigid_ht && skinned_ht && ht_cap <= ht_alloc)
				{
					ht_mask = ht_cap - 1u;
					memset(rigid_ht, 0, ht_cap * sizeof(uint32_t));
					memset(skinned_ht, 0, ht_cap * sizeof(uint32_t));
					for (other = 0; other < rt.given_count; other++)
					{
						const struct xgpu_world_ao_instance *part = &rt.given[other];
						const struct rt_mesh *pmesh;

						if (rt.built_of[other] == RT_NOT_BUILT || part->mesh >= XGPU_STREAM_WORLD_AO_MESHES ||
							!(pmesh = rt.meshes[part->mesh]) ||
							(part->kind != XGPU_WORLD_AO_INSTANCE_OBJECT &&
								part->kind != XGPU_WORLD_AO_INSTANCE_PLAYER &&
								part->kind != XGPU_WORLD_AO_INSTANCE_SHADOWLESS))
							continue;
						if (!pmesh->skinned)
						{
							uint32_t slot = rt_glow_rigid_hash(part->owner, part->transform) & ht_mask;

							while (rigid_ht[slot])
							{
								const struct xgpu_world_ao_instance *cur = &rt.given[rigid_ht[slot] - 1u];

								if (cur->owner == part->owner &&
									!memcmp(cur->transform, part->transform, sizeof(part->transform)))
									break;
								slot = (slot + 1u) & ht_mask;
							}
							if (!rigid_ht[slot])
								rigid_ht[slot] = other + 1u;
						}
						else if (rt.facts_known && rt.facts[other][0] != 0xFFFFFFFFu)
						{
							uint32_t fact0 = rt.facts[other][0];
							uint32_t slot = rt_glow_skinned_hash(part->owner, fact0) & ht_mask;

							while (skinned_ht[slot])
							{
								uint32_t cur_idx = skinned_ht[slot] - 1u;

								if (rt.given[cur_idx].owner == part->owner && rt.facts[cur_idx][0] == fact0)
									break;
								slot = (slot + 1u) & ht_mask;
							}
							if (!skinned_ht[slot])
								skinned_ht[slot] = other + 1u;
						}
					}
					ht_ok = 1;
				}
			}
			/* (its carrier: its object's rigid instance a ray meets on the
			node it rides, the same owner's at the same transform, the part
			its glow is drawn on; a needler's crystals' its gun's. Never a
			skinned model's one instance, which is all of the object at its
			first node: the Shade's ring rides that node, and its light's
			rays passed the whole Shade, its lowered pod and its legs, so a
			ring hidden in an empty Shade lit the legs and the pod's top
			cyan from inside) */
			if (ht_ok)
			{
				uint32_t slot = rt_glow_rigid_hash(given->owner, given->transform) & ht_mask;

				while (rigid_ht[slot])
				{
					uint32_t cur_idx = rigid_ht[slot] - 1u;
					const struct xgpu_world_ao_instance *part = &rt.given[cur_idx];

					if (part->owner == given->owner &&
						!memcmp(part->transform, given->transform, sizeof(given->transform)))
					{
						job[18] = rt.built_of[cur_idx];
						if (part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
							job[19] |= 0x80000000u;
						break;
					}
					slot = (slot + 1u) & ht_mask;
				}
			}
			else
			{
				for (other = 0; other < rt.given_count; other++)
				{
					const struct xgpu_world_ao_instance *part = &rt.given[other];

					if (part->owner == given->owner && part != given && rt.built_of[other] != RT_NOT_BUILT &&
						part->mesh < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[part->mesh] &&
						!rt.meshes[part->mesh]->skinned &&
						(part->kind == XGPU_WORLD_AO_INSTANCE_OBJECT || part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER ||
							part->kind == XGPU_WORLD_AO_INSTANCE_SHADOWLESS) &&
						!memcmp(part->transform, given->transform, sizeof(given->transform)))
					{
						job[18] = rt.built_of[other];
						if (part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
							job[19] |= 0x80000000u;
						break;
					}
				}
			}
			/* (a held weapon whose own mesh is skinned: its SCENE_INSTANCE_OBJECT
			differs from its owner (its holder), so resolving its own skinned
			instance by object ID lets its glow rays pass the weapon itself
			without ever skipping a skinned body or vehicle like the Shade) */
			if (job[18] == 0xFFFFFFFFu && rt.facts_known && rt.facts[index][0] != 0xFFFFFFFFu &&
				((rt.facts[index][0] & 0xFFFFu) + 1u) != given->owner)
			{
				if (ht_ok)
				{
					uint32_t fact0 = rt.facts[index][0];
					uint32_t slot = rt_glow_skinned_hash(given->owner, fact0) & ht_mask;

					while (skinned_ht[slot])
					{
						uint32_t cur_idx = skinned_ht[slot] - 1u;

						if (rt.given[cur_idx].owner == given->owner && rt.facts[cur_idx][0] == fact0)
						{
							job[18] = rt.built_of[cur_idx];
							if (rt.given[cur_idx].kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
								job[19] |= 0x80000000u;
							break;
						}
						slot = (slot + 1u) & ht_mask;
					}
				}
				else
				{
					for (other = 0; other < rt.given_count; other++)
					{
						const struct xgpu_world_ao_instance *part = &rt.given[other];

						if (part->owner == given->owner && part != given && rt.built_of[other] != RT_NOT_BUILT &&
							part->mesh < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[part->mesh] &&
							rt.meshes[part->mesh]->skinned &&
							(part->kind == XGPU_WORLD_AO_INSTANCE_OBJECT || part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER ||
								part->kind == XGPU_WORLD_AO_INSTANCE_SHADOWLESS) &&
							rt.facts[other][0] == rt.facts[index][0])
						{
							job[18] = rt.built_of[other];
							if (part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
								job[19] |= 0x80000000u;
							break;
						}
					}
				}
			}
			job[16] = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY + (uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
			job[17] = rt.glow_count[index];
			job[19] = (job[19] & 0x80000000u) | (rt.glow_material[index] & 0x7FFFFFFFu);
			first = number = 0;
		}
		else
		{
			if (!rt.colours || rt.colour_count < rt.given_count * 2u)
				continue;
			first = rt.colours[2u * index];
			number = rt.colours[2u * index + 1u];
		}
		for (entry = 0; entry <= number; entry++)
		{
			int at = count, worst = -1;

			if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
			{
				uint32_t word = rt.given_count * 2u + 3u * (first + entry);

				if (entry == number || word + 2u >= rt.colour_count || !rt_emitter_glows(index, rt.colours[word]))
					continue;
				job[15] = rt.colours[word];
			}
			else if (entry > 0)
				break;
			/* (past the most: in the place of the farthest, where this is nearer) */
			if (count == most)
			{
				for (k = 0; k < count; k++)
					if (worst < 0 || distances[k] > distances[worst])
						worst = k;
				if (worst < 0 || distances[worst] <= d2)
					continue;
				at = worst;
			}
			else
				count++;
			memcpy(jobs[at], job, sizeof(job));
			distances[at] = d2;
		}
	}
	return count;
}

uint32_t xgpu_vulkan_rt_emitter_slots_at(void)
{
	static uint32_t words[RT_EMITTER_SLOTS * RT_EMITTER_SLOT_WORDS];
	uint32_t list, listed, block;

	if (!xgpu_vulkan_rt_emitters(&list, &listed) || rt.current < 0 || !rt.emitter_slot_count)
		return 0;
	block = RT_HIT_EMITTER_SLOTS + (uint32_t)rt.current * RT_EMITTER_SLOTS * RT_EMITTER_SLOT_WORDS;
	rt_emitter_slot_words(words);
	rt_hit_write(block, words, rt.emitter_slot_count * RT_EMITTER_SLOT_WORDS);
	return block;
}

