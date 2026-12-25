/*
XGPU_VULKAN_RT_SCENE.C

Scene instances, static/dynamic facts and change tracking, AO change
spheres, glass screen bounds/rects, TLAS build and refit, GPU instance
writer (lt/instances.comp), instance colours, and loading settle.

Render thread alone, as the core.
*/

#include "xgpu_vulkan_rt_internal.h"

/* ---------- the scenes */

/* the moved instances noted let go of */
void rt_moved_clear(void)
{
	uint32_t index;

	for (index = 0; index < rt.moved_count; index++)
		rt.moved_flags[rt.moved[index]] = 0;
	rt.moved_count = 0;
}

/* ---------- the scene's facts and changes (#1699: lt/scene_records.glsl,
~/dev/rt2-scene-records.md)

The game says which instances can never move (xgpu_stream.h's WORLD_AO_MESH
_INSTANCE_FACTS, from the tags: a hint), and the backend sees which moved:
the moves (an instance's index, the list otherwise as it was), and a whole
list against the last, instance by instance where both hold the same mesh,
owner, kind and object (a list's insertion shifts the rest: each of those
counted changed, none demoted). An instance classed still and seen to move
demotes its object for the map (sticky): a wrong class costs speed, never a
wrong answer. Render-only: nothing here reaches the game. */

static uint32_t rt_demoted_at(uint32_t object)
{
	return (object * 2654435761u) & (RT_DEMOTED - 1u);
}

static int rt_demoted(uint32_t object)
{
	uint32_t at;

	if (rt.demoted_count >= RT_DEMOTED / 4u * 3u)
		return 1;
	for (at = rt_demoted_at(object); rt.demoted[at]; at = (at + 1u) & (RT_DEMOTED - 1u))
	{
		if (rt.demoted[at] == object)
			return 1;
	}
	return 0;
}

/* (an object of the structure, 0xFFFFFFFF, never: the structure has no
transform but the identity) */
static void rt_demote(uint32_t object)
{
	uint32_t at;

	if (!object || object == 0xFFFFFFFFu || rt_demoted(object))
		return;
	for (at = rt_demoted_at(object); rt.demoted[at]; at = (at + 1u) & (RT_DEMOTED - 1u))
		;
	rt.demoted[at] = object;
	rt.demoted_count++;
	/* (the first few said: a scene whose still objects are demoted as it
	starts has a class or a pose that moves them, lt2's bake's to know) */
	if (rt.demoted_count <= 8u)
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced scene: object 0x%08x classed still seen to move: demoted (%u)",
			object, rt.demoted_count);
	/* (full: every object demoted from then on, rt_demoted) */
	if (rt.demoted_count == RT_DEMOTED / 4u * 3u)
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced scene: %u objects demoted from still: none still from now",
			rt.demoted_count);
}

/* the placed objects (XGPU_WORLD_RT_FACT_PLACED: scenery and devices standing
at their scenario placements, which the level's lightmaps were made with:
a door, a tree that sways): each of their instances held as it stood when
first given, its object's handle and its place among its object's
instances in the list the key, for the map (rt_facts_forget). The still
world's set counts the instance where it was held, whatever the object
does later (rt_store_still), so a door that opens or a tree that sways
changes nothing of the set and asks for no bake again; the instance keeps
the still world's mask bit as it moves (rt_instance_flags), never demoted.
The bake is made as a level starts, with its doors as placed (shut, as
the lightmaps hold them); lane F's rays see a door open */
static uint32_t rt_held_at(uint32_t object, uint32_t ordinal)
{
	return ((object * 2654435761u) ^ (ordinal * 40503u)) & (RT_HELD - 1u);
}

/* (the entry of an object's instance, made with this mesh and transform
where it has none: RT_HELD_NONE where the table is full) */
static uint32_t rt_held(uint32_t object, uint32_t ordinal, const struct xgpu_world_ao_instance *now)
{
	uint32_t at;

	for (at = rt_held_at(object, ordinal); rt.held[at].object; at = (at + 1u) & (RT_HELD - 1u))
	{
		if (rt.held[at].object == object && rt.held[at].ordinal == ordinal)
			return at;
	}
	if (rt.held_count >= RT_HELD / 4u * 3u)
		return RT_HELD_NONE;
	rt.held[at].object = object;
	rt.held[at].ordinal = ordinal;
	rt.held[at].mesh = now->mesh;
	memcpy(rt.held[at].transform, now->transform, sizeof(rt.held[at].transform));
	rt.held_count++;
	return at;
}

/* (a given instance's held entry: none where it is not a placed object's,
or holds another mesh than it was given now, a permutation of another
shape) */
const struct rt_held *rt_held_of(uint32_t given)
{
	uint32_t at;

	if (!rt.facts_known || given >= rt.given_count || given >= XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM ||
		!(rt.facts[given][1] & XGPU_WORLD_RT_FACT_PLACED))
		return NULL;
	at = rt.held_of[given];
	return at < RT_HELD && rt.held[at].mesh == rt.given[given].mesh ? &rt.held[at] : NULL;
}

/* a given instance's SCENE_INSTANCE_* flags now, but MOVED (none where its
facts are not known) */
uint32_t rt_instance_flags(uint32_t given)
{
	if (!rt.facts_known || given >= rt.given_count)
		return 0;
	/* (a placed object's: still where it is held, rt_held) */
	if (rt.facts[given][1] & XGPU_WORLD_RT_FACT_PLACED)
		return rt_held_of(given) ? SCENE_INSTANCE_STILL_BIT : 0;
	if (!(rt.facts[given][1] & XGPU_WORLD_RT_FACT_STILL))
		return 0;
	return rt.facts[given][0] != 0xFFFFFFFFu && rt_demoted(rt.facts[given][0]) ? SCENE_INSTANCE_DEMOTED_BIT :
		SCENE_INSTANCE_STILL_BIT;
}

/* a given instance changed (moved, or new to the list) since the change
record was last made; one classed still that moved demoted */
static void rt_instance_changed(uint32_t given, int moved)
{
	if (given >= XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM)
		return;
	if (moved && rt.facts_known && given < rt.given_count &&
		(rt.facts[given][1] & (XGPU_WORLD_RT_FACT_STILL | XGPU_WORLD_RT_FACT_PLACED)) == XGPU_WORLD_RT_FACT_STILL)
		rt_demote(rt.facts[given][0]);
	if (rt.changed_flags[given])
		return;
	rt.changed_flags[given] = 1;
	rt.changed[rt.changed_count++] = given;
}

static int rt_facts_room(uint32_t count)
{
	if (count <= rt.facts_capacity)
		return 1;
	{
		uint32_t (*next)[2] = realloc(rt.facts_next, (size_t)count * sizeof(*next));

		if (!next)
			return 0;
		rt.facts_next = next;
	}
	{
		uint32_t (*facts)[2] = realloc(rt.facts, (size_t)count * sizeof(*facts));

		if (!facts)
			return 0;
		rt.facts = facts;
	}
	rt.facts_capacity = count;
	return 1;
}

void xgpu_vulkan_rt_instance_facts(const uint32_t *pairs, uint32_t count)
{
	rt.facts_next_count = -1;
	if (!rt.ready || (count && !pairs) || count > XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM || !rt_facts_room(count))
		return;
	if (count)
		memcpy(rt.facts_next, pairs, (size_t)count * sizeof(*rt.facts_next));
	rt.facts_next_count = (int)count;
}

/* (xgpu_vulkan_rt_instances, before the list is taken: the given list's
facts, and each instance changed against the list before) */
static int rt_facts_said;

static void rt_instances_facts(const struct xgpu_world_ao_instance *instances, uint32_t count)
{
	int known = rt.facts_next_count >= 0 && (uint32_t)rt.facts_next_count == count && rt_facts_room(count);
	uint32_t index, ordinal;

	for (index = 0; index < count; index++)
	{
		const struct xgpu_world_ao_instance *now = &instances[index], *was = &rt.given[index];
		/* (the same instance: the same mesh, owner, kind and pad, and where
		both lists' facts are known the same object) */
		int same = index < rt.given_count && now->mesh == was->mesh && now->owner == was->owner &&
			now->kind == was->kind && now->pad == was->pad &&
			(!known || !rt.facts_known || rt.facts_next[index][0] == rt.facts[index][0]);

		if (!same)
			rt_instance_changed(index, 0);
		else if (memcmp(now->transform, was->transform, sizeof(now->transform)))
		{
			/* (the same object in both lists, known: its facts the new
			list's, so the demotion is its object's) */
			if (known && rt.facts_known && (rt.facts_next[index][1] &
				(XGPU_WORLD_RT_FACT_STILL | XGPU_WORLD_RT_FACT_PLACED)) == XGPU_WORLD_RT_FACT_STILL)
				rt_demote(rt.facts_next[index][0]);
			rt_instance_changed(index, 0);
		}
	}
	rt.changed_whole = 1;
	if (known && count)
		memcpy(rt.facts, rt.facts_next, (size_t)count * sizeof(*rt.facts));
	/* (the placed objects' instances' held entries, as this list gives
	them: an object's instances follow each other, in its nodes' order) */
	for (index = 0, ordinal = 0; index < count && index < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; index++)
	{
		ordinal = index > 0 && known && rt.facts_next[index][0] == rt.facts_next[index - 1u][0] ? ordinal + 1u : 0u;
		rt.held_of[index] = known && (rt.facts_next[index][1] & XGPU_WORLD_RT_FACT_PLACED) &&
			rt.facts_next[index][0] != 0xFFFFFFFFu && rt.facts_next[index][0] ?
			rt_held(rt.facts_next[index][0], ordinal, &instances[index]) : RT_HELD_NONE;
	}
	/* (a map's first lists said: whether their facts came, and how many of
	the objects they class still, which lt2's bake's still world is made of) */
	if (rt_facts_said < 3)
	{
		uint32_t objects = 0, still = 0, placed = 0;

		for (index = 0; index < count; index++)
		{
			if (instances[index].kind != XGPU_WORLD_AO_INSTANCE_OBJECT)
				continue;
			objects++;
			still += known && (rt.facts_next[index][1] & XGPU_WORLD_RT_FACT_STILL) ? 1u : 0u;
			placed += known && (rt.facts_next[index][1] & XGPU_WORLD_RT_FACT_PLACED) ? 1u : 0u;
		}
		rt_facts_said++;
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced scene: a list of %u instances, %u objects; its facts %s "
			"(%d given), %u objects classed still, %u placed", count, objects, known ? "known" : "not known",
			rt.facts_next_count, still, placed);
	}
	rt.facts_known = known;
	rt.facts_next_count = -1;
}

/* (xgpu_vulkan_rt_build) the change record made from the changes noted
since it was last made: once a submission (a frame), the first build of
it; a later build of the same submission adds what came since */
void rt_changes_publish(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	struct scene_changes *changes = &rt.changes;
	uint32_t index, window;
	int count;

	if (changes->frame != serial)
	{
		/* (the last record's flags let go of) */
		for (index = 0; index < changes->moved_count; index++)
			rt.built_flags[changes->moved[index]] = 0;
		memset(changes, 0, offsetof(struct scene_changes, moved));
		changes->moved_count = changes->moved_all = 0;
		changes->frame = serial;
	}
	changes->instances_whole |= (uint32_t)rt.changed_whole;
	for (index = 0; index < rt.changed_count; index++)
	{
		uint32_t given = rt.changed[index];

		rt.changed_flags[given] = 0;
		if (rt.built_flags[given])
			continue;
		rt.built_flags[given] = 1;
		changes->moved[changes->moved_count++] = given;
	}
	rt.changed_count = 0;
	rt.changed_whole = 0;
	/* (the lights: the last list's, xgpu_vulkan_lt_lights.c's) */
	window = (uint32_t)xgpu_vulkan_lt_lights_window();
	changes->lights_count = changes->lights_all = 0;
	changes->lights_still = changes->lights_total = 0;
	changes->emitters_new = 0;
	if (window < 4u)
	{
		const uint32_t *bits = xgpu_vulkan_lt_light_changes((int)window, &count, &changes->light_frame,
			&changes->emitters_new);

		changes->lights_total = (uint32_t)count;
		for (index = 0; bits && index < (uint32_t)count; index++)
		{
			if (bits[index] & SCENE_LIGHT_STILL)
				changes->lights_still++;
			if (!(bits[index] & (SCENE_LIGHT_NEW | SCENE_LIGHT_POWER | SCENE_LIGHT_PLACE)))
				continue;
			if (changes->lights_count >= SCENE_CHANGES_LIGHTS_MOST)
			{
				changes->lights_all = 1;
				continue;
			}
			changes->lights[changes->lights_count] = index;
			changes->light_bits[changes->lights_count++] = bits[index];
		}
	}
}

const struct scene_changes *xgpu_vulkan_rt_changes(void)
{
	return rt.ready ? &rt.changes : NULL;
}

/* ---------- what "ray_traced" ambient occlusion's history starts again
about (#1429): the objects its rays can meet that moved, posed otherwise,
came or went since the frame before, each as a sphere about where it was
and one about where it is (its mesh's bounding sphere, a skinned one's at
rest given room for its pose), found by the instances' object, mesh and
kind from one frame's list to the next; xgpu_spirv.c's
world_ao_history_changed reads them */
#define RT_AO_KEYS 8192u
struct rt_ao_key
{
	uint32_t owner, mesh, kind, pad;
	float sphere[4];
	uint64_t frame;
};
static struct
{
	struct rt_ao_key keys[2][RT_AO_KEYS];
	int current, made;
	uint64_t serial;
	float spheres[XGPU_WORLD_AO_CHANGES][4];
	int count;
} rt_ao;

static uint32_t rt_ao_hash(uint32_t owner, uint32_t mesh, uint32_t kind)
{
	uint32_t h = owner * 0x9E3779B1u ^ (mesh + 0x7F4A7C15u) * 0x85EBCA77u ^ kind * 0xC2B2AE3Du;

	return (h ^ (h >> 15)) & (RT_AO_KEYS - 1u);
}

static void rt_ao_sphere(const float sphere[4], int *count)
{
	if (*count < 0)
		return;
	if (*count >= XGPU_WORLD_AO_CHANGES)
	{
		*count = -1;
		return;
	}
	memcpy(rt_ao.spheres[*count], sphere, sizeof(rt_ao.spheres[0]));
	rt_ao.spheres[*count][3] += XGPU_WORLD_AO_RAY_REACH + XGPU_WORLD_AO_RAY_BIAS;
	(*count)++;
}

int xgpu_vulkan_rt_ao_changes(const float (**spheres)[4])
{
	struct rt_ao_key *was, *now;
	uint32_t index, slot;
	int count = 0;

	*spheres = (const float (*)[4])rt_ao.spheres;
	if (!rt.ready)
		return 0;
	if (rt_ao.made && rt_ao.serial == xgpu_vulkan_serial())
		return rt_ao.count;
	was = rt_ao.keys[rt_ao.current];
	now = rt_ao.keys[rt_ao.current ^ 1];
	memset(now, 0, sizeof(rt_ao.keys[0]));
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
		const float (*t)[4] = given->transform;
		float sphere[4], scale = 0.0f;
		struct rt_ao_key *key;
		uint32_t axis, probe;

		/* (the objects the occlusion's rays meet, not the structure) */
		if (!mesh || !(given->kind & XGPU_SPIRV_RT_MASK_AO) || (given->kind & XGPU_WORLD_AO_INSTANCE_STRUCTURE))
			continue;
		for (axis = 0; axis < 3; axis++)
		{
			sphere[axis] = t[axis][0] * mesh->centre[0] + t[axis][1] * mesh->centre[1] + t[axis][2] * mesh->centre[2] +
				t[axis][3];
			scale = fmaxf(scale, t[0][axis] * t[0][axis] + t[1][axis] * t[1][axis] + t[2][axis] * t[2][axis]);
		}
		sphere[3] = mesh->radius * sqrtf(scale);
		if (mesh->skinned)
			sphere[3] = sphere[3] * 1.5f + 0.5f;
		/* (its key this frame; one already there, its object's other
		instance of the same mesh, a sphere about both) */
		slot = rt_ao_hash(given->owner, given->mesh, given->kind);
		for (probe = 0; probe < RT_AO_KEYS; probe++)
		{
			key = &now[(slot + probe) & (RT_AO_KEYS - 1u)];
			if (!key->frame || (key->owner == given->owner && key->mesh == given->mesh && key->kind == given->kind))
				break;
		}
		if (probe == RT_AO_KEYS)
		{
			count = -1;
			break;
		}
		if (key->frame)
		{
			float far = 0.0f;

			for (axis = 0; axis < 3; axis++)
				far += (key->sphere[axis] - sphere[axis]) * (key->sphere[axis] - sphere[axis]);
			key->sphere[3] = fmaxf(key->sphere[3], sqrtf(far) + sphere[3]);
			key->pad ^= given->pad;
			continue;
		}
		key->owner = given->owner;
		key->mesh = given->mesh;
		key->kind = given->kind;
		key->pad = given->pad;
		memcpy(key->sphere, sphere, sizeof(sphere));
		key->frame = 1;
	}
	/* (each key against the frame before's: moved more than the cascades'
	stamp (0.005 wu), posed otherwise, new; and those gone) */
	for (index = 0; rt_ao.made && count >= 0 && index < RT_AO_KEYS; index++)
	{
		const struct rt_ao_key *key = &now[index];
		const struct rt_ao_key *old = NULL;
		uint32_t probe, axis;
		float far = 0.0f;

		if (!key->frame)
			continue;
		slot = rt_ao_hash(key->owner, key->mesh, key->kind);
		for (probe = 0; probe < RT_AO_KEYS; probe++)
		{
			const struct rt_ao_key *each = &was[(slot + probe) & (RT_AO_KEYS - 1u)];

			if (!each->frame)
				break;
			if (each->owner == key->owner && each->mesh == key->mesh && each->kind == key->kind)
			{
				old = each;
				break;
			}
		}
		if (old)
		{
			for (axis = 0; axis < 3; axis++)
				far += (old->sphere[axis] - key->sphere[axis]) * (old->sphere[axis] - key->sphere[axis]);
			((struct rt_ao_key *)old)->frame = 2;
			if (far <= 0.005f * 0.005f && fabsf(old->sphere[3] - key->sphere[3]) <= 0.005f && old->pad == key->pad)
				continue;
			rt_ao_sphere(old->sphere, &count);
		}
		rt_ao_sphere(key->sphere, &count);
	}
	for (index = 0; rt_ao.made && count >= 0 && index < RT_AO_KEYS; index++)
	{
		if (was[index].frame == 1)
			rt_ao_sphere(was[index].sphere, &count);
	}
	for (index = 0; index < RT_AO_KEYS; index++)
	{
		if (now[index].frame)
			now[index].frame = 1;
	}
	rt_ao.current ^= 1;
	rt_ao.made = 1;
	rt_ao.serial = xgpu_vulkan_serial();
	rt_ao.count = count;
	return count;
}

uint32_t xgpu_vulkan_rt_instance_flags(uint32_t given, uint32_t *object)
{
	uint32_t flags;

	if (object)
		*object = rt.ready && rt.facts_known && given < rt.given_count ? rt.facts[given][0] : 0xFFFFFFFFu;
	if (!rt.ready || given >= rt.given_count)
		return 0;
	flags = rt_instance_flags(given);
	if (given < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM && rt.built_flags[given])
		flags |= SCENE_INSTANCE_MOVED_BIT;
	return flags;
}

static uint16_t rt_prev_used_slots[2][RT_PREV_INST_HASH];
static uint32_t rt_prev_used_count[2];

static void rt_prev_inst_clear(uint32_t cur)
{
	struct rt_prev_inst *table = rt.prev_inst[cur];
	uint32_t i, n = rt_prev_used_count[cur];

	if (table)
	{
		for (i = 0u; i < n; i++)
			table[rt_prev_used_slots[cur][i]].used = 0;
	}
	rt_prev_used_count[cur] = 0u;
}

static uint32_t rt_prev_inst_hash(uint32_t object, uint32_t mesh, uint32_t ordinal)
{
	uint32_t h = (object * 2654435761u) ^ (mesh * 40503u) ^ (ordinal * 2246822519u);

	h ^= h >> 16;
	return h & (RT_PREV_INST_HASH - 1u);
}

static const struct rt_prev_inst *rt_prev_inst_find(const struct rt_prev_inst *table,
	uint32_t object, uint32_t mesh, uint32_t ordinal)
{
	uint32_t slot, steps;

	if (!table)
		return NULL;
	slot = rt_prev_inst_hash(object, mesh, ordinal);
	for (steps = 0; steps < RT_PREV_INST_HASH && table[slot].used; steps++)
	{
		if (table[slot].object == object && table[slot].mesh == mesh && table[slot].ordinal == ordinal)
			return &table[slot];
		slot = (slot + 1u) & (RT_PREV_INST_HASH - 1u);
	}
	return NULL;
}

/* Single-pass unique ordinal reservation in curr_table: avoids double-hashing
 * curr_table (find + put) and avoids O(K^2) probes when start_ordinal tracks
 * contiguous multi-node instances of the same (object, mesh). */
static uint32_t rt_prev_inst_reserve_unique(const struct rt_prev_inst *table,
	uint32_t object, uint32_t mesh, uint32_t start_ordinal, uint32_t *out_ordinal)
{
	uint32_t ordinal = start_ordinal;

	if (!table)
	{
		*out_ordinal = ordinal;
		return RT_PREV_INST_HASH;
	}
	for (;;)
	{
		uint32_t slot = rt_prev_inst_hash(object, mesh, ordinal);
		uint32_t steps;
		int dup = 0;

		for (steps = 0; steps < RT_PREV_INST_HASH; steps++)
		{
			if (!table[slot].used)
			{
				*out_ordinal = ordinal;
				return slot;
			}
			if (table[slot].object == object && table[slot].mesh == mesh && table[slot].ordinal == ordinal)
			{
				dup = 1;
				break;
			}
			slot = (slot + 1u) & (RT_PREV_INST_HASH - 1u);
		}
		if (!dup)
		{
			*out_ordinal = ordinal;
			return RT_PREV_INST_HASH;
		}
		ordinal++;
	}
}

/* (rt_scene_make, with the light-transport pass on) the scene's copy of the
instances' records (SCENE_INSTANCE: transform, object, flags; and
SCENE_INSTANCE_PREV: previous-frame transform + skinned offset for motion
vectors), by the built instance's id. Made again with each build: its
transforms are the build's */
static void rt_scene_records(const struct rt_scene *scene)
{
	uint32_t which = (uint32_t)(scene - rt.scenes), at = SCENE_INSTANCE_AT + which * SCENE_INSTANCE_COPY, index;
	uint32_t prev_base = at + SCENE_INSTANCE_PREV_LOCAL_OFFSET;
	uint32_t rock_planes_base = RT_HIT_ROCK_PLANES + which * RT_ROCK_PLANE_COPY;
	uint32_t rock_keys[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t rock_plane_count = 0u;
	uint32_t record[SCENE_INSTANCE_WORDS], prev_record[SCENE_INSTANCE_PREV_WORDS];
	uint64_t serial = xgpu_vulkan_serial();
	struct rt_prev_inst *prev_table, *curr_table;
	uint32_t last_obj_key = 0u, last_mesh = 0xFFFFFFFFu, last_ordinal = 0u;

	if (!rt.hit_words || which >= RT_SCENES)
		return;
	if (!rt.prev_inst[0])
	{
		rt.prev_inst[0] = calloc(RT_PREV_INST_HASH, sizeof(*rt.prev_inst[0]));
		rt_prev_used_count[0] = 0u;
	}
	if (!rt.prev_inst[1])
	{
		rt.prev_inst[1] = calloc(RT_PREV_INST_HASH, sizeof(*rt.prev_inst[1]));
		rt_prev_used_count[1] = 0u;
	}
	if (rt.prev_inst[0] && rt.prev_inst[1] && rt.prev_inst_serial != serial)
	{
		rt.prev_inst_cur ^= 1u;
		rt_prev_inst_clear(rt.prev_inst_cur);
		rt.prev_inst_serial = serial;
	}
	curr_table = rt.prev_inst[rt.prev_inst_cur];
	prev_table = rt.prev_inst[rt.prev_inst_cur ^ 1u];
	{
		uint32_t bsp_mesh = rt.store_mesh ? rt.store_mesh : rt_store_structure();
		uint32_t bsp_tris = (bsp_mesh && bsp_mesh < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[bsp_mesh]) ?
			rt.meshes[bsp_mesh]->count : 0u;

		xgpu_vulkan_scenery_scene_begin(rt.hit_words, rt.hit_used, RT_HIT_MESH,
			bsp_mesh, bsp_tris, xgpu_vulkan_lt2_materials_terrain_gen());
	}
	for (index = 0; index < rt.given_count && index < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; index++)
	{
		uint32_t built = rt.built_of[index], obj_key, ordinal = 0u;
		const struct rt_mesh *mesh;
		const struct rt_prev_inst *prev_entry;

		if (built >= SCENE_INSTANCES_MOST)
			continue;
		mesh = rt.given[index].mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[rt.given[index].mesh] : NULL;
		memcpy(record + SCENE_INSTANCE_TRANSFORM, rt.given[index].transform, 12u * 4u);
		record[SCENE_INSTANCE_FLAGS] = xgpu_vulkan_rt_instance_flags(index, &record[SCENE_INSTANCE_OBJECT]);
		if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_GLOW)
			record[SCENE_INSTANCE_FLAGS] |= index << SCENE_INSTANCE_GLOW_INDEX_SHIFT;
		/* (gpu-feed's: every triangle of its mesh opaque, so one geometry
		and never a candidate: an indexed mesh's opaque ones first
		(rt_mesh.opaque_count), a collision mesh's all one opaque geometry,
		as rt_meshes_build lays them out) */
		if (mesh && mesh->count && (!mesh->indexed ||
			mesh->opaque_count == (mesh->glass_mesh_id && !mesh->skinned ? mesh->cutout_end : mesh->count)))
			record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_OPAQUE_BIT;
		if (mesh && mesh->has_two_sided)
			record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_TWO_SIDED_BIT;
		{
			const float (*xf)[4] = rt.given[index].transform;
			float cx = xf[0][1] * xf[1][2] - xf[0][2] * xf[1][1];
			float cy = xf[0][2] * xf[1][0] - xf[0][0] * xf[1][2];
			float cz = xf[0][0] * xf[1][1] - xf[0][1] * xf[1][0];
			float det = cx * xf[2][0] + cy * xf[2][1] + cz * xf[2][2];

			if (det < 0.0f)
				record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_NEG_DET_BIT;
		}
		record[SCENE_INSTANCE_CLUSTER] = 0xFFFFFFFFu;
		/* (a skinned object's, built: its posed vertices in the skinning's
		output, which its structure was refit from; its mesh's own in the hit
		table are at rest) */
		record[SCENE_INSTANCE_SKINNED] = 0u;
		if (mesh && mesh->skinned)
		{
			const struct rt_skinned *object = rt.given[index].pad ? rt_skinned_find(rt.given[index].pad) : NULL;

			if (object && object->mesh == rt.given[index].mesh && object->built && object->out_at != RT_NO_OUT)
				record[SCENE_INSTANCE_SKINNED] = object->out_at + 1u;
		}
		/* SCENE_INSTANCE_PREV: match by (object_key, mesh, ordinal) against previous frame.
		For first-person / non-datum instances, synthesize a stable owner key; for structure,
		prev == curr (identity). New objects initialize prev == curr so motion = 0 on frame 0. */
		memset(prev_record, 0, sizeof(prev_record));
		if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE)
		{
			memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, rt.given[index].transform, 12u * 4u);
			prev_record[SCENE_INSTANCE_PREV_SKINNED] = 0u;
			prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
		}
		else
		{
			uint32_t start_ordinal, ins_slot;

			obj_key = record[SCENE_INSTANCE_OBJECT] != 0xFFFFFFFFu ? record[SCENE_INSTANCE_OBJECT] :
				(0x80000000u | (rt.given[index].owner & 0x7FFFFFFFu));
			start_ordinal = (obj_key == last_obj_key && rt.given[index].mesh == last_mesh) ?
				(last_ordinal + 1u) : 0u;
			/* Disambiguate multiple instances of the same (obj_key, mesh) within the frame
			 * and reserve the insertion slot in curr_table in a single probe pass. */
			ins_slot = rt_prev_inst_reserve_unique(curr_table, obj_key, rt.given[index].mesh,
				start_ordinal, &ordinal);
			last_obj_key = obj_key;
			last_mesh = rt.given[index].mesh;
			last_ordinal = ordinal;
			prev_entry = rt_prev_inst_find(prev_table, obj_key, rt.given[index].mesh, ordinal);
			if (prev_entry)
			{
				memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, prev_entry->transform, 12u * 4u);
				prev_record[SCENE_INSTANCE_PREV_SKINNED] = prev_entry->skinned;
				prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
			}
			else
			{
				memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, rt.given[index].transform, 12u * 4u);
				prev_record[SCENE_INSTANCE_PREV_SKINNED] = record[SCENE_INSTANCE_SKINNED];
				prev_record[SCENE_INSTANCE_PREV_FLAGS] = 0u;
			}
			if (ins_slot < RT_PREV_INST_HASH)
			{
				struct rt_prev_inst *dst = &curr_table[ins_slot];

				dst->object = obj_key;
				dst->mesh = rt.given[index].mesh;
				dst->ordinal = ordinal;
				dst->skinned = record[SCENE_INSTANCE_SKINNED];
				memcpy(dst->transform, rt.given[index].transform, sizeof(dst->transform));
				dst->used = 1;
				if (rt_prev_used_count[rt.prev_inst_cur] < RT_PREV_INST_HASH)
					rt_prev_used_slots[rt.prev_inst_cur][rt_prev_used_count[rt.prev_inst_cur]++] =
						(uint16_t)ins_slot;
			}
			/* Rigid non-skinned world objects (doors, elevators, bridges, crates, parked vehicles)
			can participate in world-space SHaRC when stationary, or when a large non-rotating
			architectural machine translates smoothly (prevents 1M+ live shade_model hits on
			Forerunner elevators and doors without ghosting fast/skinned actors). */
			if (record[SCENE_INSTANCE_SKINNED] == 0u &&
				rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_OBJECT &&
				!(rt.given[index].pad & XGPU_WORLD_AO_INSTANCE_GLASS) &&
				prev_entry && prev_entry->skinned == 0u)
			{
				if (!memcmp(prev_entry->transform, rt.given[index].transform, 12u * sizeof(float)))
				{
					record[SCENE_INSTANCE_FLAGS] |= (1u << 16);
				}
				else if (mesh && mesh->radius >= 2.0f)
				{
					float rot_diff = 0.0f, dx, dy, dz;
					int r, c;

					for (r = 0; r < 3; r++)
						for (c = 0; c < 3; c++)
						{
							float d = fabsf(rt.given[index].transform[r][c] - prev_entry->transform[r][c]);
							if (d > rot_diff)
								rot_diff = d;
						}
					dx = rt.given[index].transform[0][3] - prev_entry->transform[0][3];
					dy = rt.given[index].transform[1][3] - prev_entry->transform[1][3];
					dz = rt.given[index].transform[2][3] - prev_entry->transform[2][3];
					if (rot_diff < 1.0e-4f && dx * dx + dy * dy + dz * dz <= 0.12f * 0.12f)
						record[SCENE_INSTANCE_FLAGS] |= (1u << 16);
				}
			}
		}
		/* Solve/lookup rock ground-contact plane before writing SCENE_INSTANCE / SCENE_INSTANCE_PREV
		so rock instances carry SCENE_INSTANCE_ROCK_BIT and ((rock_idx + 1u) << 16) on frame 0. */
		if (record[SCENE_INSTANCE_SKINNED] == 0u && mesh && mesh->indexed && !mesh->skinned &&
			record[SCENE_INSTANCE_OBJECT] != 0xFFFFFFFFu && record[SCENE_INSTANCE_OBJECT] != 0u)
		{
			float rock_plane[4];

			xgpu_vulkan_scenery_instance(rt.hit_words, rt.hit_used, RT_HIT_MESH,
				record[SCENE_INSTANCE_OBJECT], rt.given[index].mesh, mesh->count,
				rt.given[index].transform);
			if (xgpu_vulkan_scenery_ground_plane(record[SCENE_INSTANCE_OBJECT], rock_plane))
			{
				uint32_t r = rock_plane_count, k;

				for (k = 0u; k < rock_plane_count; k++)
				{
					if (rock_keys[k] == record[SCENE_INSTANCE_OBJECT])
					{
						r = k;
						break;
					}
				}
				if (r == rock_plane_count && rock_plane_count < XGPU_TERRAIN_MAX_ROCKS)
				{
					uint32_t rp_at = rock_planes_base + r * 4u;

					rock_keys[r] = record[SCENE_INSTANCE_OBJECT];
					rock_plane_count++;
					if (memcmp(rt.hit_words + rp_at, rock_plane, sizeof(rock_plane)))
						rt_hit_write(rp_at, rock_plane, 4u);
				}
				if (r < XGPU_TERRAIN_MAX_ROCKS)
				{
					record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_ROCK_BIT;
					prev_record[SCENE_INSTANCE_PREV_FLAGS] |= ((r + 1u) << SCENE_INSTANCE_PREV_ROCK_SHIFT);
				}
			}
		}
		/* Encode VisBuf transparent-tail trim metadata in unused bits 1..13 of
		 * SCENE_INSTANCE_PREV_FLAGS (bit 0 = VALID, bits 16..31 = rock_index + 1):
		 *   bit 1: mesh is pure_transparent (0 opaque/cutout tris -> skip VisBuf)
		 *   bits 2..13: glass_mesh_id (RT_HIT_MESH[glass_mesh_id].w = cutout_end) */
		if (mesh && mesh->indexed && !mesh->skinned)
		{
			if (mesh->pure_transparent)
				prev_record[SCENE_INSTANCE_PREV_FLAGS] |= (1u << 1u);
			else if (mesh->glass_mesh_id >= RT_GLASS_MESH_FIRST &&
				mesh->glass_mesh_id < RT_GLASS_MESH_FIRST + RT_GLASS_MESH_SLOTS)
				prev_record[SCENE_INSTANCE_PREV_FLAGS] |= ((mesh->glass_mesh_id & 0xFFFu) << 2u);
		}
		/* (written only where it changed: the scene's copy holds what its
		last build wrote, the CPU's mirror of it the same words; a still
		object's record stays, never sent over the bus again) */
		if (memcmp(rt.hit_words + at + built * SCENE_INSTANCE_WORDS, record, sizeof(record)))
			rt_hit_write(at + built * SCENE_INSTANCE_WORDS, record, SCENE_INSTANCE_WORDS);
		{
			uint32_t given_kind = rt.given[index].kind;
			int is_glass = (rt.given[index].pad & XGPU_WORLD_AO_INSTANCE_GLASS) && !(mesh && mesh->skinned) &&
				(given_kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given_kind == XGPU_WORLD_AO_INSTANCE_OBJECT);
			uint32_t kind_code;

			if (given_kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
				kind_code = 4u;
			else if (is_glass || given_kind == XGPU_WORLD_AO_INSTANCE_GLOW ||
				given_kind == XGPU_WORLD_AO_INSTANCE_INACTIVE)
				kind_code = 3u;
			else if (given_kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE)
				kind_code = 0u;
			else if (given_kind == XGPU_WORLD_AO_INSTANCE_FIRST_PERSON)
				kind_code = 2u;
			else
				kind_code = 1u;
			prev_record[SCENE_INSTANCE_PREV_MESH_KIND] = (rt.given[index].mesh & 0xFFFFu) | (kind_code << 16);
			prev_record[SCENE_INSTANCE_PREV_OWNER] = given_kind == XGPU_WORLD_AO_INSTANCE_INACTIVE ? 0u :
				(rt.given[index].owner | ((mesh && mesh->skinned && given_kind == XGPU_WORLD_AO_INSTANCE_SHADOWLESS) ? (1u << 16u) : 0u));
		}
		if (memcmp(rt.hit_words + prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, sizeof(prev_record)))
			rt_hit_write(prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, SCENE_INSTANCE_PREV_WORDS);
	}
	/* Populate SCENE_INSTANCE / SCENE_INSTANCE_PREV for companion separated transparent-glass instances */
	for (index = 0; index < rt.glass_built_count; index++)
	{
		uint32_t built = rt.glass_built[index];
		uint32_t given_idx = rt.glass_built_given[index];
		const struct rt_mesh *mesh;

		if (built >= SCENE_INSTANCES_MOST || given_idx >= rt.given_count)
			continue;
		mesh = rt.given[given_idx].mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[rt.given[given_idx].mesh] : NULL;
		if (!mesh || !mesh->glass_mesh_id)
			continue;
		memcpy(record + SCENE_INSTANCE_TRANSFORM, rt.given[given_idx].transform, 12u * 4u);
		record[SCENE_INSTANCE_OBJECT] = 0xFFFFFFFFu;
		record[SCENE_INSTANCE_FLAGS] = mesh->has_two_sided ? SCENE_INSTANCE_TWO_SIDED_BIT : 0u;
		record[SCENE_INSTANCE_CLUSTER] = 0xFFFFFFFFu;
		record[SCENE_INSTANCE_SKINNED] = 0u;
		if (memcmp(rt.hit_words + at + built * SCENE_INSTANCE_WORDS, record, sizeof(record)))
			rt_hit_write(at + built * SCENE_INSTANCE_WORDS, record, SCENE_INSTANCE_WORDS);
		memset(prev_record, 0, sizeof(prev_record));
		memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, rt.given[given_idx].transform, 12u * 4u);
		prev_record[SCENE_INSTANCE_PREV_SKINNED] = 0u;
		prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
		prev_record[SCENE_INSTANCE_PREV_MESH_KIND] = (mesh->glass_mesh_id & 0xFFFFu) | (3u << 16);
		prev_record[SCENE_INSTANCE_PREV_OWNER] = rt.given[given_idx].owner;
		if (memcmp(rt.hit_words + prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, sizeof(prev_record)))
			rt_hit_write(prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, SCENE_INSTANCE_PREV_WORDS);
	}
	xgpu_vulkan_scenery_scene_end();
	{
		uint32_t bsp_seen = rt.store_mesh ? rt.store_mesh : rt_store_structure();
		if (bsp_seen)
			rt.terrain_scenery_seen_bsp = bsp_seen;
	}
	/* Layer 3: populate SCENE_INSTANCE and SCENE_INSTANCE_PREV for TLAS-instanced clutter prototypes.
	 * Guarded by per-scene clutter_records_key so steady-state refit frames skip the loop in 0.00 ms! */
	{
		uint64_t ckey[3] = { rt.clutter_version, rt.records_version, rt.hit_table_version };

		if (memcmp(rt.scenes[which].clutter_records_key, ckey, sizeof(ckey)) != 0)
		{
			for (index = 0; index < rt.clutter_built_count; index++)
			{
				uint32_t src = rt.clutter_built_src[index];
				const struct xgpu_terrain_clutter_instance *ci = &rt.clutter_insts[src];
				uint32_t built = rt.clutter_built[index];
				uint32_t mid = XGPU_TERRAIN_CLUTTER_MESH_BASE + (ci->proto_flags & 0xFFu);

				if (built >= SCENE_INSTANCES_MOST)
					continue;
				memcpy(record + SCENE_INSTANCE_TRANSFORM, ci->xform, 12u * 4u);
				record[SCENE_INSTANCE_OBJECT] = 0xFFFFFFFFu;
				record[SCENE_INSTANCE_FLAGS] = SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_OPAQUE_BIT;
				if (mid < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mid] && rt.meshes[mid]->has_two_sided)
					record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_TWO_SIDED_BIT;
				{
					float cx = ci->xform[0][1] * ci->xform[1][2] - ci->xform[0][2] * ci->xform[1][1];
					float cy = ci->xform[0][2] * ci->xform[1][0] - ci->xform[0][0] * ci->xform[1][2];
					float cz = ci->xform[0][0] * ci->xform[1][1] - ci->xform[0][1] * ci->xform[1][0];

					if (cx * ci->xform[2][0] + cy * ci->xform[2][1] + cz * ci->xform[2][2] < 0.0f)
						record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_NEG_DET_BIT;
				}
				record[SCENE_INSTANCE_CLUSTER] = ci->packed_tint;
				record[SCENE_INSTANCE_SKINNED] = 0u;
				rt_hit_write(at + built * SCENE_INSTANCE_WORDS, record, SCENE_INSTANCE_WORDS);

				memset(prev_record, 0, sizeof(prev_record));
				memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, ci->xform, 12u * 4u);
				prev_record[SCENE_INSTANCE_PREV_SKINNED] = 0u;
				prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
				/* kind = 1 (model), owner = 0 so primary_bsp_is_backface and lt2_visbuf.frag
				 * treat CCW outward-wound rotated stones accurately without BSP backface mis-culling! */
				prev_record[SCENE_INSTANCE_PREV_MESH_KIND] = (mid & 0xFFFFu) | (1u << 16);
				prev_record[SCENE_INSTANCE_PREV_OWNER] = 0u;
				rt_hit_write(prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, SCENE_INSTANCE_PREV_WORDS);
			}
			memcpy(rt.scenes[which].clutter_records_key, ckey, sizeof(ckey));
		}
	}
	/* Trigger one-shot terrain rebuild next frame if grounded rock count settled after scenery pass */
	{
		static struct xgpu_scenery_rock_footprint terrain_rocks_chk[XGPU_TERRAIN_MAX_ROCKS];
		uint32_t bsp_mesh = rt.store_mesh ? rt.store_mesh : rt_store_structure();
		uint32_t rock_count = xgpu_vulkan_scenery_get_rocks(terrain_rocks_chk, XGPU_TERRAIN_MAX_ROCKS);

		if (bsp_mesh && xgpu_vulkan_terrain_needs_build(bsp_mesh, rock_count, xgpu_vulkan_lt2_materials_terrain_gen()))
			rt.given_new = 1;
	}
}

/* (a map let go of: its objects' demotions, its facts and its lightmap
pages' sizes with it) */
static uint64_t rt_scene_async_serial[RT_SCENES];
static uint64_t rt_prepass_built_frame = UINT64_MAX;
static uint64_t rt_prepass_built_instances_serial;
static uint64_t rt_prepass_built_meshes_serial;

void rt_facts_forget(void)
{
	static const uint32_t none[SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS];

	memset(rt.demoted, 0, sizeof(rt.demoted));
	rt.demoted_count = 0;
	memset(rt.held, 0, sizeof(rt.held));
	rt.held_count = 0;
	memset(rt.lightmap_sizes, 0, sizeof(rt.lightmap_sizes));
	xgpu_vulkan_lt_lights_forget();
	/* (lt2's lights too: their still set and grid, the map's) */
	xgpu_vulkan_lt2_lights_forget();
	rt.facts_known = 0;
	rt.facts_next_count = -1;
	rt_facts_said = 0;
	memset(rt_scene_async_serial, 0, sizeof(rt_scene_async_serial));
	rt_prepass_built_frame = UINT64_MAX;
	if (rt.prev_inst[0])
		memset(rt.prev_inst[0], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[0]));
	if (rt.prev_inst[1])
		memset(rt.prev_inst[1], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[1]));
	rt_prev_used_count[0] = 0u;
	rt_prev_used_count[1] = 0u;
	rt.prev_inst_serial = 0;
	if (rt.hit_words)
		rt_hit_write(SCENE_TEXTURE_AT, none, SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS);
}

void xgpu_vulkan_rt_instances(const struct xgpu_world_ao_instance *instances, uint32_t count)
{
	uint32_t index;

	if (!rt.ready)
		return;
	rt_mesh_refine_apply_pending();
	if (count > rt.given_capacity)
	{
		struct xgpu_world_ao_instance *grown = realloc(rt.given, count * sizeof(*grown));

		if (!grown)
			return;
		rt.given = grown;
		rt.given_capacity = count;
	}
	rt_instances_facts(instances, count);
	if (count)
		memcpy(rt.given, instances, count * sizeof(*instances));
	rt.given_count = count;
	rt.given_new = 1;
	/* (a new list: its state made again, every transform sent) */
	rt.instances_serial++;
	rt.instances_kept = 0;
	rt.transforms_whole = 1;
	rt.gpu_instances_valid = 0;
	rt_moved_clear();
	/* (the skinned objects the list no longer names let go of: the game
	sends an object's pose again as it is named again) */
	for (index = 0; index < rt.skinned_count; index++)
	{
		rt.skinned[index]->named = 0;
		rt.skinned[index]->first_person = 0;
		rt.skinned[index]->camo_only = 0;
	}
	for (index = 0; index < count; index++)
	{
		const struct rt_mesh *mesh = instances[index].mesh < XGPU_STREAM_WORLD_AO_MESHES ?
			rt.meshes[instances[index].mesh] : NULL;
		struct rt_skinned *object = mesh && mesh->skinned && instances[index].pad ?
			rt_skinned_find(instances[index].pad) : NULL;

		if (object && object->mesh == instances[index].mesh)
		{
			object->named = 1;
			if (instances[index].kind == XGPU_WORLD_AO_INSTANCE_FIRST_PERSON)
				object->first_person = 1;
			if (instances[index].kind == XGPU_WORLD_AO_INSTANCE_CAMO)
				object->camo_only = 1;
		}
	}
	for (index = 0; index < rt.skinned_count;)
	{
		if (!rt.skinned[index]->named)
			rt_skinned_release(index);
		else
		{
			/* Ensure a stationary object uncloaking (camo_only 1 -> 0) builds its opaque BLAS immediately. */
			if (!rt.skinned[index]->camo_only && !rt.skinned[index]->built && rt.skinned[index]->frame_count > 0u)
			{
				rt.skinned[index]->due = 1;
				rt.skin_due = 1;
				rt.skin_built_serial = 0;
			}
			index++;
		}
	}
}

void xgpu_vulkan_rt_instance_moves(const struct xgpu_world_ao_instance_move *moves, uint32_t count)
{
	uint32_t index;

	if (!rt.ready || !moves)
		return;
	for (index = 0; index < count; index++)
	{
		uint32_t given = moves[index].index;

		if (given < rt.given_count)
		{
			if (memcmp(rt.given[given].transform, moves[index].transform, sizeof(moves[index].transform)))
				rt_instance_changed(given, 1);
			memcpy(rt.given[given].transform, moves[index].transform, sizeof(moves[index].transform));
			rt.given_new = 1;
			/* (noted once, for the next build: rt_instances_moved_only,
			rt_instances_write) */
			if (given < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM && !rt.moved_flags[given])
			{
				rt.moved_flags[given] = 1;
				rt.moved[rt.moved_count++] = given;
			}
		}
	}
}

static VkBuildAccelerationStructureFlagsKHR rt_scene_flags(void)
{
	static int fast_trace = -1;

	if (fast_trace < 0)
	{
		const char *env = getenv("HALO_RT_TLAS_FAST_TRACE");

		/* Default dynamic TLAS to PREFER_FAST_BUILD (HALO_RT_TLAS_FAST_TRACE=1 opts into PREFER_FAST_TRACE). */
		fast_trace = (env && !strcmp(env, "1")) ? 1 : 0;
	}
	return (fast_trace ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR :
		VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR) |
		VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
}

static uint32_t rt_scene_refit_max(void)
{
	static int limit = -1;

	if (limit < 0)
	{
		const char *env = getenv("HALO_RT_TLAS_REFIT_MAX");

		limit = (env && env[0]) ? atoi(env) : 32;
		if (limit < 0)
			limit = 0;
	}
	return (uint32_t)limit;
}

static float rt_scene_refit_reach(void)
{
	static float min_reach = -1.0f;

	if (min_reach < 0.0f)
	{
		const char *env = getenv("HALO_RT_TLAS_REFIT_REACH");

		min_reach = (env && env[0]) ? (float)atof(env) : 4.0f;
		if (min_reach < 0.5f)
			min_reach = 0.5f;
	}
	return min_reach;
}

/* a scene's structure, with room for count instances (made again where it
has not, or where again: the old let go of once its work is done); 0 if it
cannot be */
static int rt_scene_room(struct rt_scene *scene, uint32_t count, int again)
{
	VkAccelerationStructureGeometryKHR geometry;
	VkAccelerationStructureBuildGeometryInfoKHR info;
	VkAccelerationStructureBuildSizesInfoKHR sizes;
	VkAccelerationStructureCreateInfoKHR create;
	VkDeviceSize scratch_bytes;
	uint32_t capacity;

	if (scene->structure && count <= scene->capacity && !again)
		return 1;
	/* (a scene made again in play is rare: said, as #1765's fault followed one) */
	if (scene->structure && !again)
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's top level %d made again for %u instances (it had room "
			"for %u)", (int)(scene - rt.scenes), count, scene->capacity);
	if (scene->structure)
		rt_garbage_add(&scene->storage, scene->structure);
	if (scene->instances.buffer)
		rt_garbage_add(&scene->instances, VK_NULL_HANDLE);
	memset(&scene->storage, 0, sizeof(scene->storage));
	memset(&scene->instances, 0, sizeof(scene->instances));
	scene->structure = VK_NULL_HANDLE;
	scene->built = 0;
	for (capacity = 64; capacity < count; capacity *= 2)
		;
	memset(&geometry, 0, sizeof(geometry));
	geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	info.flags = rt_scene_flags();
	info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info.geometryCount = 1;
	info.pGeometries = &geometry;
	memset(&sizes, 0, sizeof(sizes));
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &capacity, &sizes);
	/* (its scratch after its structure, in the same buffer: a build's or a
	refit's, the larger) */
	scratch_bytes = sizes.buildScratchSize > sizes.updateScratchSize ? sizes.buildScratchSize : sizes.updateScratchSize;
	scene->scratch_offset = (sizes.accelerationStructureSize + rt.scratch_alignment - 1) &
		~(VkDeviceSize)(rt.scratch_alignment - 1);
	if (!rt_buffer_make(scene->scratch_offset + scratch_bytes + rt.scratch_alignment,
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &scene->storage))
		return 0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	create.buffer = scene->storage.buffer;
	create.size = sizes.accelerationStructureSize;
	create.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	if (rt.create(rt.device, &create, NULL, &scene->structure) != VK_SUCCESS)
	{
		rt_buffer_free(&scene->storage);
		scene->structure = VK_NULL_HANDLE;
		return 0;
	}
	scene->capacity = capacity;
	return 1;
}

/* a scene's own instance buffer, allocated lazily only for CPU fallback
(!gpu: RT_HOST_NEAR) or the empty scene (host == 0: pure DEVICE_LOCAL); the
normal GPU path writes the single persistent device-local rt.gpu_instances */
static int rt_scene_instances_room(struct rt_scene *scene, uint32_t capacity, int host)
{
	VkDeviceSize bytes = (VkDeviceSize)capacity * sizeof(VkAccelerationStructureInstanceKHR);

	if (scene->instances.buffer && scene->instances.size >= bytes && (!host || scene->instances.mapped))
		return 1;
	if (scene->instances.buffer)
		rt_garbage_add(&scene->instances, VK_NULL_HANDLE);
	memset(&scene->instances, 0, sizeof(scene->instances));
	return rt_buffer_make(bytes,
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		host ? RT_HOST_NEAR : 0, &scene->instances);
}

/* how many of the instances given are traced glass (XGPU_WORLD_AO_INSTANCE_
GLASS: lt2's traced glass draws nothing where none) */
uint32_t xgpu_vulkan_rt_glass_count(void)
{
	uint32_t index, count = 0;

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];

		if ((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && given->mesh < XGPU_STREAM_WORLD_AO_MESHES &&
			rt.meshes[given->mesh] && !rt.meshes[given->mesh]->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT))
			count++;
	}
	return count;
}

/* Project every active traced-glass instance's world bounding sphere through the
 * LT2 camera basis into a conservative screen-space pixel bounding box clamped to
 * clamp_rect. Returns the number of glass instances potentially visible in the
 * frustum (0 lets lt2_glass.comp skip completely instead of tracing 8M full-res rays). */
uint32_t xgpu_vulkan_rt_glass_screen_bounds(const float camera[4][4], const int32_t corners[4],
	const int32_t clamp_rect[4], int32_t out_rect[4])
{
	const float *eye = camera[0], *mid = camera[1], *right = camera[2], *down = camera[3];
	float r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	float d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	float off_x, off_y, axis[3], a2, a_len;
	float min_x = 1.0e9f, min_y = 1.0e9f, max_x = -1.0e9f, max_y = -1.0e9f;
	float cw, ch;
	uint32_t index, visible = 0;

	if (!camera || !corners || !clamp_rect || !out_rect ||
		clamp_rect[2] <= clamp_rect[0] || clamp_rect[3] <= clamp_rect[1] ||
		corners[2] <= corners[0] || corners[3] <= corners[1] ||
		!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f))
	{
		if (clamp_rect && out_rect)
			memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
		return xgpu_vulkan_rt_glass_count();
	}
	off_x = (mid[0] * right[0] + mid[1] * right[1] + mid[2] * right[2]) / r2;
	off_y = (mid[0] * down[0] + mid[1] * down[1] + mid[2] * down[2]) / d2;
	axis[0] = mid[0] - right[0] * off_x - down[0] * off_y;
	axis[1] = mid[1] - right[1] * off_x - down[1] * off_y;
	axis[2] = mid[2] - right[2] * off_x - down[2] * off_y;
	a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(a2 > 1.0e-12f))
	{
		memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
		return xgpu_vulkan_rt_glass_count();
	}
	a_len = sqrtf(a2);
	cw = (float)(corners[2] - corners[0]);
	ch = (float)(corners[3] - corners[1]);

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh;
		float cx, cy, cz, scale = 0.0f, rad;
		float wx, wy, wz, dist_axis;
		int c, ci;

		if (!((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && given->mesh < XGPU_STREAM_WORLD_AO_MESHES &&
			(mesh = rt.meshes[given->mesh]) != NULL && !mesh->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT)))
			continue;
		for (c = 0; c < 3; c++)
		{
			float col2 = given->transform[0][c] * given->transform[0][c] +
				given->transform[1][c] * given->transform[1][c] +
				given->transform[2][c] * given->transform[2][c];
			if (col2 > scale)
				scale = col2;
		}
		rad = mesh->radius * sqrtf(scale > 0.0f ? scale : 1.0f) + 0.1f;
		cx = given->transform[0][0] * mesh->centre[0] + given->transform[0][1] * mesh->centre[1] +
			given->transform[0][2] * mesh->centre[2] + given->transform[0][3];
		cy = given->transform[1][0] * mesh->centre[0] + given->transform[1][1] * mesh->centre[1] +
			given->transform[1][2] * mesh->centre[2] + given->transform[1][3];
		cz = given->transform[2][0] * mesh->centre[0] + given->transform[2][1] * mesh->centre[1] +
			given->transform[2][2] * mesh->centre[2] + given->transform[2][3];
		wx = cx - eye[0];
		wy = cy - eye[1];
		wz = cz - eye[2];
		dist_axis = (wx * axis[0] + wy * axis[1] + wz * axis[2]) / a_len;
		/* Completely behind camera plane: cannot be hit by any forward eye ray. */
		if (dist_axis + rad <= 0.0f)
			continue;
		/* Sphere straddles camera near plane: conservatively keep full viewport. */
		if (dist_axis - rad <= 0.05f)
		{
			memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
			return visible + 1u;
		}
		/* Project all 8 corners of the conservative world AABB around the sphere. */
		{
			float bx0 = 1.0e9f, by0 = 1.0e9f, bx1 = -1.0e9f, by1 = -1.0e9f;

			for (ci = 0; ci < 8; ci++)
			{
				float px = wx + ((ci & 1) ? rad : -rad);
				float py = wy + ((ci & 2) ? rad : -rad);
				float pz = wz + ((ci & 4) ? rad : -rad);
				float along = (px * axis[0] + py * axis[1] + pz * axis[2]) / a2;
				float sx, sy;

				if (along <= 0.005f)
				{
					memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
					return visible + 1u;
				}
				sx = (px * right[0] + py * right[1] + pz * right[2]) / (r2 * along) - off_x;
				sy = (px * down[0] + py * down[1] + pz * down[2]) / (d2 * along) - off_y;
				if (sx < bx0) bx0 = sx;
				if (sx > bx1) bx1 = sx;
				if (sy < by0) by0 = sy;
				if (sy > by1) by1 = sy;
			}
			if (bx1 < -1.05f || bx0 > 1.05f || by1 < -1.05f || by0 > 1.05f)
				continue;
			visible++;
			if (bx0 < min_x) min_x = bx0;
			if (bx1 > max_x) max_x = bx1;
			if (by0 < min_y) min_y = by0;
			if (by1 > max_y) max_y = by1;
		}
	}
	if (!visible)
	{
		out_rect[0] = out_rect[1] = out_rect[2] = out_rect[3] = 0;
		return 0;
	}
	out_rect[0] = (int32_t)floorf((float)corners[0] + (min_x + 1.0f) * 0.5f * cw) - 8;
	out_rect[1] = (int32_t)floorf((float)corners[1] + (min_y + 1.0f) * 0.5f * ch) - 8;
	out_rect[2] = (int32_t)ceilf((float)corners[0] + (max_x + 1.0f) * 0.5f * cw) + 8;
	out_rect[3] = (int32_t)ceilf((float)corners[1] + (max_y + 1.0f) * 0.5f * ch) + 8;
	if (out_rect[0] < clamp_rect[0]) out_rect[0] = clamp_rect[0];
	if (out_rect[1] < clamp_rect[1]) out_rect[1] = clamp_rect[1];
	if (out_rect[2] > clamp_rect[2]) out_rect[2] = clamp_rect[2];
	if (out_rect[3] > clamp_rect[3]) out_rect[3] = clamp_rect[3];
	if (out_rect[2] <= out_rect[0] || out_rect[3] <= out_rect[1])
		return 0;
	return visible;
}

/* Wave 66A: Project each visible breakable-glass instance into a tight 2x2-aligned
 * screen rect and merge overlapping or close (<= 32 px gap) rects to a fixed point,
 * yielding up to max_rects strictly disjoint rects (zero pixel overlap so nobarrier
 * parallel dispatches never race on screen RMW). Falls back to 1 full clamp_rect if
 * any glass sphere straddles the camera near plane. */
static void glass_rects_merge_pass(int32_t (*rects)[4], uint32_t *count, int32_t pad)
{
	int merged = 1;

	while (merged)
	{
		uint32_t i, j;

		merged = 0;
		for (i = 0; i < *count && !merged; i++)
		{
			for (j = i + 1u; j < *count; j++)
			{
				if (rects[i][0] <= rects[j][2] + pad && rects[i][2] + pad >= rects[j][0] &&
					rects[i][1] <= rects[j][3] + pad && rects[i][3] + pad >= rects[j][1])
				{
					if (rects[j][0] < rects[i][0]) rects[i][0] = rects[j][0];
					if (rects[j][1] < rects[i][1]) rects[i][1] = rects[j][1];
					if (rects[j][2] > rects[i][2]) rects[i][2] = rects[j][2];
					if (rects[j][3] > rects[i][3]) rects[i][3] = rects[j][3];
					(*count)--;
					if (j < *count)
						memcpy(rects[j], rects[*count], sizeof(rects[0]));
					merged = 1;
					break;
				}
			}
		}
	}
}

uint32_t xgpu_vulkan_rt_glass_screen_rects(const float camera[4][4], const int32_t corners[4],
	const int32_t clamp_rect[4], int32_t (*out_rects)[4], uint32_t max_rects, uint32_t *out_rect_count)
{
	const float *eye, *mid, *right, *down;
	float r2, d2, off_x, off_y, axis[3], a2, a_len, cw, ch;
	uint32_t index, visible = 0, count = 0;
	const int32_t merge_pad = 32;

	if (out_rect_count)
		*out_rect_count = 0;
	if (!out_rects || !max_rects || !out_rect_count)
		return 0;
	if (!camera || !corners || !clamp_rect ||
		clamp_rect[2] <= clamp_rect[0] || clamp_rect[3] <= clamp_rect[1] ||
		corners[2] <= corners[0] || corners[3] <= corners[1])
	{
		uint32_t n = xgpu_vulkan_rt_glass_count();

		if (n && clamp_rect)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
		}
		return n;
	}
	eye = camera[0];
	mid = camera[1];
	right = camera[2];
	down = camera[3];
	r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	if (!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f))
	{
		uint32_t n = xgpu_vulkan_rt_glass_count();

		if (n)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
		}
		return n;
	}
	off_x = (mid[0] * right[0] + mid[1] * right[1] + mid[2] * right[2]) / r2;
	off_y = (mid[0] * down[0] + mid[1] * down[1] + mid[2] * down[2]) / d2;
	axis[0] = mid[0] - right[0] * off_x - down[0] * off_y;
	axis[1] = mid[1] - right[1] * off_x - down[1] * off_y;
	axis[2] = mid[2] - right[2] * off_x - down[2] * off_y;
	a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(a2 > 1.0e-12f))
	{
		uint32_t n = xgpu_vulkan_rt_glass_count();

		if (n)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
		}
		return n;
	}
	a_len = sqrtf(a2);
	cw = (float)(corners[2] - corners[0]);
	ch = (float)(corners[3] - corners[1]);

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh;
		float cx, cy, cz, scale = 0.0f, rad;
		float wx, wy, wz, dist_axis;
		float bx0 = 1.0e9f, by0 = 1.0e9f, bx1 = -1.0e9f, by1 = -1.0e9f;
		int32_t r[4];
		int c, ci;

		if (!((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && given->mesh < XGPU_STREAM_WORLD_AO_MESHES &&
			(mesh = rt.meshes[given->mesh]) != NULL && !mesh->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT)))
			continue;
		for (c = 0; c < 3; c++)
		{
			float col2 = given->transform[0][c] * given->transform[0][c] +
				given->transform[1][c] * given->transform[1][c] +
				given->transform[2][c] * given->transform[2][c];
			if (col2 > scale)
				scale = col2;
		}
		rad = mesh->radius * sqrtf(scale > 0.0f ? scale : 1.0f) + 0.1f;
		cx = given->transform[0][0] * mesh->centre[0] + given->transform[0][1] * mesh->centre[1] +
			given->transform[0][2] * mesh->centre[2] + given->transform[0][3];
		cy = given->transform[1][0] * mesh->centre[0] + given->transform[1][1] * mesh->centre[1] +
			given->transform[1][2] * mesh->centre[2] + given->transform[1][3];
		cz = given->transform[2][0] * mesh->centre[0] + given->transform[2][1] * mesh->centre[1] +
			given->transform[2][2] * mesh->centre[2] + given->transform[2][3];
		wx = cx - eye[0];
		wy = cy - eye[1];
		wz = cz - eye[2];
		dist_axis = (wx * axis[0] + wy * axis[1] + wz * axis[2]) / a_len;
		if (dist_axis + rad <= 0.0f)
			continue;
		if (dist_axis - rad <= 0.05f)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
			return visible + 1u;
		}
		for (ci = 0; ci < 8; ci++)
		{
			float px = wx + ((ci & 1) ? rad : -rad);
			float py = wy + ((ci & 2) ? rad : -rad);
			float pz = wz + ((ci & 4) ? rad : -rad);
			float along = (px * axis[0] + py * axis[1] + pz * axis[2]) / a2;
			float sx, sy;

			if (along <= 0.005f)
			{
				memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
				*out_rect_count = 1u;
				return visible + 1u;
			}
			sx = (px * right[0] + py * right[1] + pz * right[2]) / (r2 * along) - off_x;
			sy = (px * down[0] + py * down[1] + pz * down[2]) / (d2 * along) - off_y;
			if (sx < bx0) bx0 = sx;
			if (sx > bx1) bx1 = sx;
			if (sy < by0) by0 = sy;
			if (sy > by1) by1 = sy;
		}
		if (bx1 < -1.05f || bx0 > 1.05f || by1 < -1.05f || by0 > 1.05f)
			continue;
		r[0] = (int32_t)floorf((float)corners[0] + (bx0 + 1.0f) * 0.5f * cw) - 8;
		r[1] = (int32_t)floorf((float)corners[1] + (by0 + 1.0f) * 0.5f * ch) - 8;
		r[2] = (int32_t)ceilf((float)corners[0] + (bx1 + 1.0f) * 0.5f * cw) + 8;
		r[3] = (int32_t)ceilf((float)corners[1] + (by1 + 1.0f) * 0.5f * ch) + 8;
		if (r[0] < clamp_rect[0]) r[0] = clamp_rect[0];
		if (r[1] < clamp_rect[1]) r[1] = clamp_rect[1];
		if (r[2] > clamp_rect[2]) r[2] = clamp_rect[2];
		if (r[3] > clamp_rect[3]) r[3] = clamp_rect[3];
		/* Align to 2x2 pixel blocks relative to clamp_rect origin so 2x2 quads align cleanly. */
		r[0] = clamp_rect[0] + ((r[0] - clamp_rect[0]) & ~1);
		r[1] = clamp_rect[1] + ((r[1] - clamp_rect[1]) & ~1);
		r[2] = clamp_rect[0] + (((r[2] - clamp_rect[0]) + 1) & ~1);
		r[3] = clamp_rect[1] + (((r[3] - clamp_rect[1]) + 1) & ~1);
		if (r[2] > clamp_rect[2]) r[2] = clamp_rect[2];
		if (r[3] > clamp_rect[3]) r[3] = clamp_rect[3];
		if (r[2] <= r[0] || r[3] <= r[1])
			continue;
		visible++;
		/* Merge into an overlapping/close existing rect, or append (merging cheapest pair if full). */
		if (count < max_rects)
		{
			memcpy(out_rects[count++], r, sizeof(r));
			glass_rects_merge_pass(out_rects, &count, merge_pad);
		}
		else
		{
			uint32_t best_i = 0, i;
			int64_t best_waste = INT64_MAX;

			for (i = 0; i < count; i++)
			{
				int32_t u0 = r[0] < out_rects[i][0] ? r[0] : out_rects[i][0];
				int32_t u1 = r[1] < out_rects[i][1] ? r[1] : out_rects[i][1];
				int32_t u2 = r[2] > out_rects[i][2] ? r[2] : out_rects[i][2];
				int32_t u3 = r[3] > out_rects[i][3] ? r[3] : out_rects[i][3];
				int64_t ua = (int64_t)(u2 - u0) * (int64_t)(u3 - u1);
				int64_t ea = (int64_t)(out_rects[i][2] - out_rects[i][0]) *
					(int64_t)(out_rects[i][3] - out_rects[i][1]);
				int64_t waste = ua - ea;

				if (waste < best_waste)
				{
					best_waste = waste;
					best_i = i;
				}
			}
			if (r[0] < out_rects[best_i][0]) out_rects[best_i][0] = r[0];
			if (r[1] < out_rects[best_i][1]) out_rects[best_i][1] = r[1];
			if (r[2] > out_rects[best_i][2]) out_rects[best_i][2] = r[2];
			if (r[3] > out_rects[best_i][3]) out_rects[best_i][3] = r[3];
			glass_rects_merge_pass(out_rects, &count, merge_pad);
		}
	}
	*out_rect_count = count;
	return visible;
}

/* an instance as the device takes it (0: left out) */
int rt_instance_of(const struct xgpu_world_ao_instance *given, VkAccelerationStructureInstanceKHR *instance)
{
	const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
	VkDeviceAddress address;
	int row, column;

	/* (inactive tombstone slot: mask 0 with a permanent rigid non-zero BLAS so
	TLAS MODE_UPDATE_KHR never sees 0 <-> non-0 BLAS transitions or freed skinned BLASes) */
	if (given->kind == XGPU_WORLD_AO_INSTANCE_INACTIVE)
	{
		if (!mesh || mesh->skinned || !mesh->structure || !mesh->address)
			return 0;
		memset(instance, 0, sizeof(*instance));
		for (row = 0; row < 3; row++)
		{
			for (column = 0; column < 4; column++)
			{
				float value = given->transform[row][column];

				if (!isfinite(value) || fabsf(value) > 1.0e6f)
					return 0;
				instance->transform.matrix[row][column] = value;
			}
		}
		instance->instanceCustomIndex = 0;
		instance->mask = 0;
		/* (mesh << 2: 4 interleaved SBT hit slots per mesh so 4-bit sbtRecordOffset selects role 0..3) */
		instance->instanceShaderBindingTableRecordOffset = given->mesh << 2u;
		instance->flags = 0;
		instance->accelerationStructureReference = mesh->address;
		return 1;
	}
	if (!mesh || given->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS ||
		(given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE && given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT &&
			given->kind != XGPU_WORLD_AO_INSTANCE_FIRST_PERSON && given->kind != XGPU_WORLD_AO_INSTANCE_PLAYER &&
			given->kind != XGPU_WORLD_AO_INSTANCE_SHADOWLESS && given->kind != XGPU_WORLD_AO_INSTANCE_GLOW))
		return 0;
	/* (a skinned mesh's: its object's, skinned and refit this frame; a
	posed one's alone) */
	address = mesh->skinned ? (given->pad ? rt_skinned_address(given) : 0) : mesh->structure ? mesh->address : 0;
	if (!address)
		return 0;
	memset(instance, 0, sizeof(*instance));
	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 4; column++)
		{
			float value = given->transform[row][column];

			if (!isfinite(value) || fabsf(value) > 1.0e6f)
				return 0;
			instance->transform.matrix[row][column] = value;
		}
	}
	instance->instanceCustomIndex = given->owner;
	if (rt.glass_separated && mesh->pure_transparent && !mesh->skinned &&
		(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT))
	{
		/* Pure-transparent rigid mesh (breakable glass pane, glass shard, or standalone
		 * transparent geometry): isolate on XGPU_VULKAN_INSTANCE_GLASS_TRANS (0x80) so main
		 * Wavefront PT opaque+cutout rays never invoke any-hit on it, while retaining
		 * XGPU_WORLD_AO_INSTANCE_SHADOWLESS (0x10 = LT2_GLASS_MASK) for traced breakable glass. */
		instance->mask = XGPU_VULKAN_INSTANCE_GLASS_TRANS;
		if (given->pad & XGPU_WORLD_AO_INSTANCE_GLASS)
			instance->mask |= XGPU_WORLD_AO_INSTANCE_SHADOWLESS;
	}
	else if (mesh->skinned && given->kind == XGPU_WORLD_AO_INSTANCE_SHADOWLESS)
	{
		/* VisBuf-only skinned first-person legs: visible in Mode 2 VisBuf (kind_code 1),
		 * invisible to all TLAS rays (WORLD_RT_PLAYER casts the full-body shadow). */
		instance->mask = 0u;
	}
	else
	{
		instance->mask = given->kind;
		/* (an object classed still and never seen to move: the still world's
		bit too, lt2's bake's, XGPU_VULKAN_INSTANCE_STILL) */
		if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && given >= rt.given && given < rt.given + rt.given_count &&
			rt_instance_flags((uint32_t)(given - rt.given)) == SCENE_INSTANCE_STILL_BIT)
			instance->mask |= XGPU_VULKAN_INSTANCE_STILL;
		/* (any other object's: one that can move, XGPU_VULKAN_INSTANCE_MOVING; omitted in
		Wavefront PT where lt2_movers never runs and bit 7 is XGPU_VULKAN_INSTANCE_GLASS_TRANS) */
		else if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && !rt.glass_separated)
			instance->mask |= XGPU_VULKAN_INSTANCE_MOVING;
		/* (traced glass: the shadowless objects' bit, which nothing sends any
		more, its own, lt/lt2_glass.comp's mask; a rigid mesh's alone, a skinned
		one's pad being its pose's key) */
		if ((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && !mesh->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT))
		{
			instance->mask |= XGPU_WORLD_AO_INSTANCE_SHADOWLESS;
			if (rt.glass_separated)
				instance->mask |= XGPU_VULKAN_INSTANCE_GLASS_TRANS;
		}
	}
	/* (mesh << 2: 4 interleaved SBT hit slots per mesh so 4-bit sbtRecordOffset selects role 0..3;
	ray queries decode mesh with LT2_SBT_MESH(offset) = (offset >> 2) & 0xFFF) */
	instance->instanceShaderBindingTableRecordOffset = given->mesh << 2u;
	/* (the structure's opaque geometry stops a ray at once, its
	alpha-tested one is a candidate: the meshes' geometries say which. An
	object's the same with the light-transport pass on, whose queries
	leave a pixel's own object out exactly without its candidates: where
	the hit a ray commits is one of the objects it leaves out, it is walked
	again in this scene with every triangle a candidate
	(gl_RayFlagsNoOpaqueEXT: the old light pass's visible_through, the old light pass's
	trace, lt2_common.glsl's LT2_SKIP_WALK; xgpu_spirv.c's
	lt_forward_visible): one scene, no twin of it. The other passes'
	queries (the ray-traced shadows, occlusion, bounce: none of them drawn
	with it on) leave theirs out by candidates alone, so with it off every
	object triangle is one) */
	instance->flags = given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE ?
		VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR :
		(rt.objects_opaque ? 0 : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR) |
		(rt.flip ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR : 0);
	instance->accelerationStructureReference = address;
	return 1;
}

/* Companion transparent-glass BLAS instance for a rigid indexed mesh whose
 * transparent triangles [cutout_end..count) were split into mesh->glass_structure. */
int rt_glass_instance_of(const struct xgpu_world_ao_instance *given, VkAccelerationStructureInstanceKHR *instance)
{
	const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
	int row, column;

	if (!mesh || mesh->skinned || !mesh->glass_structure || !mesh->glass_address || !mesh->glass_mesh_id ||
		given->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS ||
		(given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE && given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT))
		return 0;
	memset(instance, 0, sizeof(*instance));
	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 4; column++)
		{
			float value = given->transform[row][column];

			if (!isfinite(value) || fabsf(value) > 1.0e6f)
				return 0;
			instance->transform.matrix[row][column] = value;
		}
	}
	instance->instanceCustomIndex = given->owner;
	if (rt.glass_separated)
	{
		instance->mask = XGPU_VULKAN_INSTANCE_GLASS_TRANS;
		if (given->pad & XGPU_WORLD_AO_INSTANCE_GLASS)
			instance->mask |= XGPU_WORLD_AO_INSTANCE_SHADOWLESS;
	}
	else
	{
		instance->mask = given->kind;
		if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && given >= rt.given && given < rt.given + rt.given_count &&
			rt_instance_flags((uint32_t)(given - rt.given)) == SCENE_INSTANCE_STILL_BIT)
			instance->mask |= XGPU_VULKAN_INSTANCE_STILL;
		else if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT)
			instance->mask |= XGPU_VULKAN_INSTANCE_MOVING;
		if (given->pad & XGPU_WORLD_AO_INSTANCE_GLASS)
			instance->mask |= XGPU_WORLD_AO_INSTANCE_SHADOWLESS;
	}
	instance->instanceShaderBindingTableRecordOffset = mesh->glass_mesh_id << 2u;
	instance->flags = given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE ?
		VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR :
		(rt.objects_opaque ? 0 : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR) |
		(rt.flip ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR : 0);
	instance->accelerationStructureReference = mesh->glass_address;
	return 1;
}

uint32_t xgpu_vulkan_rt_glass_trans_count(void)
{
	return (rt.ready && rt.glass_separated) ? rt.glass_trans_instances : 0u;
}

/* a scene's instances built into its structure, in the commands; or,
from (not NULL), its structure refit from from's, whose instances were
the same but for their transforms (and their structures' contents: a
skinned object's refit), as rt_scene_refits found. When is_async is nonzero,
only compute-queue-valid pipeline stages are used in the post-build barrier. */
static void rt_scene_build_ex(VkCommandBuffer commands, struct rt_scene *scene, uint32_t count,
	const struct rt_scene *from, VkDeviceAddress instances_address, int is_async)
{
	VkAccelerationStructureGeometryKHR geometry;
	VkAccelerationStructureBuildGeometryInfoKHR info;
	VkAccelerationStructureBuildRangeInfoKHR range;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges = &range;
	VkMemoryBarrier barrier;
	VkPipelineStageFlags dst_stages;

	memset(&geometry, 0, sizeof(geometry));
	geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	geometry.geometry.instances.data.deviceAddress = instances_address;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	info.flags = rt_scene_flags();
	info.mode = from ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info.srcAccelerationStructure = from ? from->structure : VK_NULL_HANDLE;
	info.geometryCount = 1;
	info.pGeometries = &geometry;
	info.dstAccelerationStructure = scene->structure;
	info.scratchData.deviceAddress = ((scene->storage.address + rt.scratch_alignment - 1) &
		~(VkDeviceAddress)(rt.scratch_alignment - 1)) + scene->scratch_offset;
	memset(&range, 0, sizeof(range));
	range.primitiveCount = count;
	rt.build(commands, 1, &info, &ranges);
	/* (built before the pass's ray queries read it) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	dst_stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
	if (!is_async)
		dst_stages |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | rt_ser_stage_bit();
	rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, dst_stages,
		0, 1, &barrier, 0, NULL, 0, NULL);
	scene->built = 1;
	scene->count = count;
}

static void rt_scene_build(VkCommandBuffer commands, struct rt_scene *scene, uint32_t count, const struct rt_scene *from,
	VkDeviceAddress instances_address)
{
	rt_scene_build_ex(commands, scene, count, from, instances_address, 0);
}

static const struct rt_mesh *rt_mesh_for_sbt(uint32_t sbt_offset)
{
	uint32_t mid = sbt_offset >> 2u;

	if (mid < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mid])
		return rt.meshes[mid];
	if (mid >= RT_GLASS_MESH_FIRST && mid < RT_GLASS_MESH_FIRST + RT_GLASS_MESH_SLOTS)
	{
		uint32_t owner = rt.glass_mesh_owner[mid - RT_GLASS_MESH_FIRST];

		if (owner < XGPU_STREAM_WORLD_AO_MESHES)
			return rt.meshes[owner];
	}
	return NULL;
}

/* a built instance's world bounding sphere: its mesh's, by its transform
(the radius by its longest axis: a rigid transform's scale) */
static void rt_instance_sphere(const VkAccelerationStructureInstanceKHR *instance, float sphere[4])
{
	const struct rt_mesh *mesh = rt_mesh_for_sbt(instance->instanceShaderBindingTableRecordOffset);
	const float (*matrix)[4] = instance->transform.matrix;
	float scale = 0.0f;
	int row, column;

	if (!mesh)
	{
		sphere[0] = sphere[1] = sphere[2] = sphere[3] = 0.0f;
		return;
	}

	for (row = 0; row < 3; row++)
	{
		sphere[row] = matrix[row][0] * mesh->centre[0] + matrix[row][1] * mesh->centre[1] +
			matrix[row][2] * mesh->centre[2] + matrix[row][3];
	}
	for (column = 0; column < 3; column++)
	{
		scale = fmaxf(scale, matrix[0][column] * matrix[0][column] + matrix[1][column] * matrix[1][column] +
			matrix[2][column] * matrix[2][column]);
	}
	sphere[3] = mesh->radius * sqrtf(scale);
}

/* whether this build's instances (rt.instances_now, count) may refit the
scene last built (its index plus one: rt.refit_scene) rather than build a
new tree: the same instances in the same order, each the same in all but
its transform (its structure the same one: a skinned object's refit
changes only its contents), and none moved out of the space it held at the
last full build (its bounding sphere then and now no longer overlapping:
the tree's grouping of it no longer holds, and a refit's boxes would span
both places). A refit's hits are the same geometry's: the same triangles,
the same transforms, the same flags and masks */
int rt_scene_refits(uint32_t count)
{
	/* (an instance's transform first, then the rest) */
	const size_t past = sizeof(VkTransformMatrixKHR);
	const struct rt_scene *from;
	const float min_reach = rt_scene_refit_reach();
	uint32_t index, activated = 0;

	if (!rt.refit_scene || !count || count != rt.instances_last_count || rt.refit_streak >= rt_scene_refit_max())
		return 0;
	from = &rt.scenes[rt.refit_scene - 1];
	if (!from->built || !from->structure || from->count != count)
		return 0;
	for (index = 0; index < count; index++)
	{
		const VkAccelerationStructureInstanceKHR *now = &rt.instances_now[index], *last = &rt.instances_last[index];
		float sphere[4], x, y, z, reach;

		/* Vulkan MODE_UPDATE_KHR requires identical BLAS reference and flags per slot */
		if (!now->accelerationStructureReference ||
			now->accelerationStructureReference != last->accelerationStructureReference ||
			now->flags != last->flags)
			return 0;
		/* valid tombstone: zero-scale collapsed point cannot bloat BVH */
		if (now->mask == 0u)
			continue;
		/* newly activated tombstone slot: allow up to 24 per frame (refit_streak >= 64u rebuilds cleanly);
		seed built_spheres[index] to its spawn sphere so subsequent small moves refit too */
		if (last->mask == 0u)
		{
			if (++activated > 24u)
				return 0;
			rt_instance_sphere(now, rt.built_spheres[index]);
			continue;
		}
		if (memcmp((const char *)now + past, (const char *)last + past, sizeof(*now) - past))
			return 0;
		if (!memcmp(&now->transform, &last->transform, sizeof(now->transform)))
			continue;
		rt_instance_sphere(now, sphere);
		x = sphere[0] - rt.built_spheres[index][0];
		y = sphere[1] - rt.built_spheres[index][1];
		z = sphere[2] - rt.built_spheres[index][2];
		reach = sphere[3] + rt.built_spheres[index][3];
		if (reach < min_reach)
			reach = min_reach;
		if (x * x + y * y + z * z > reach * reach)
			return 0;
	}
	return 1;
}

/* whether this build's instances may refit the scene last built, where
only transforms moved since it (rt_instances_moved_only): rt_scene_refits'
answer, from the moved instances alone. The others are as instances_last
holds them (the same state: instances_serial; the same transform: none
moved), so they pass its test as they did; each moved one's transform is
compared with its last, and where it differs, tested against its sphere at
the last full build as rt_scene_refits tests it. instances_last takes the
moved transforms (it is this build's instances then, as the swap makes it
after a build of its own) */
int rt_scene_refits_moved(uint32_t count)
{
	const struct rt_scene *from = rt.refit_scene ? &rt.scenes[rt.refit_scene - 1] : NULL;
	const float min_reach = rt_scene_refit_reach();
	int refits = from && count && count == rt.instances_last_count && from->built && from->structure &&
		from->count == count && rt.refit_streak < rt_scene_refit_max();
	uint32_t index;

	for (index = 0; index < rt.moved_count; index++)
	{
		uint32_t built = rt.built_of[rt.moved[index]];
		VkAccelerationStructureInstanceKHR *last;
		float sphere[4], x, y, z, reach;

		if (built == RT_NOT_BUILT)
			continue;
		last = &rt.instances_last[built];
		/* (rt_instance_of's transform: each value as given, checked finite
		by rt_instances_moved_only) */
		if (!memcmp(&last->transform, rt.given[rt.moved[index]].transform, sizeof(last->transform)))
			continue;
		memcpy(&last->transform, rt.given[rt.moved[index]].transform, sizeof(last->transform));
		if (!refits || last->mask == 0u)
			continue;
		rt_instance_sphere(last, sphere);
		x = sphere[0] - rt.built_spheres[built][0];
		y = sphere[1] - rt.built_spheres[built][1];
		z = sphere[2] - rt.built_spheres[built][2];
		reach = sphere[3] + rt.built_spheres[built][3];
		if (reach < min_reach)
			reach = min_reach;
		if (x * x + y * y + z * z > reach * reach)
			refits = 0;
	}
	return refits;
}

/* ---------- the instances written on the GPU (lt/instances.comp)

The scenes' instance buffers are written by a compute pass in the build's
commands rather than by the CPU, which sends only what changed: the given
instances' transforms that moved (scattered into the transforms kept on
the GPU) and, only where an instance's state other than its transform
changed (rt.instances_serial, the meshes' serial, a list given, a moved
instance's own state), the records: rt_instance_of's words for each built
instance but its transform, made on the CPU as before (the same function,
the same order, so the same instances, built ids and custom indices). The
pass copies words (never floats), so each instance is bit for bit what the
CPU wrote. Where the pipelines cannot be made (or the list is longer than
the kept transforms hold) the CPU writes them, as before */

/* the pipelines, their sets and the kept transforms, made at the first
use (0: none, the CPU writes the instances) */
int rt_instances_pipeline_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[RT_INSTANCES_BUFFERS];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkSpecializationMapEntry entry;
	VkSpecializationInfo specialization;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_SCENES];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which, mode;

	if (rt.instances_made)
		return 1;
	if (rt.instances_failed || !rt.create_layout || !rt.create_pool || !rt.allocate_sets || !rt.update_sets ||
		!rt.create_pipeline_layout || !rt.create_compute || !rt.bind_pipeline || !rt.bind_sets || !rt.dispatch ||
		!(module = xgpu_vulkan_lt_kernel("instances.comp")))
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < RT_INSTANCES_BUFFERS; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = RT_INSTANCES_BUFFERS;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.instances_layout) != VK_SUCCESS)
	{
		rt.instances_layout = VK_NULL_HANDLE;
		goto failed;
	}
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.instances_layout;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.instances_pipeline_layout) != VK_SUCCESS)
	{
		rt.instances_pipeline_layout = VK_NULL_HANDLE;
		goto failed;
	}
	/* (the kernel's MODE: 0 the build's instances, 1 the moves) */
	entry.constantID = 0;
	entry.offset = 0;
	entry.size = sizeof(mode);
	memset(&specialization, 0, sizeof(specialization));
	specialization.mapEntryCount = 1;
	specialization.pMapEntries = &entry;
	specialization.dataSize = sizeof(mode);
	specialization.pData = &mode;
	for (mode = 0; mode < 2; mode++)
	{
		memset(&pipeline, 0, sizeof(pipeline));
		pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		pipeline.stage.module = module;
		pipeline.stage.pName = "main";
		pipeline.stage.pSpecializationInfo = &specialization;
		pipeline.layout = rt.instances_pipeline_layout;
		if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.instances_pipelines[mode]) != VK_SUCCESS)
		{
			rt.instances_pipelines[mode] = VK_NULL_HANDLE;
			goto failed;
		}
		xgpu_vulkan_pipeline_cache_grew(1);
	}
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_SCENES * RT_INSTANCES_BUFFERS;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_SCENES;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.instances_pool) != VK_SUCCESS)
	{
		rt.instances_pool = VK_NULL_HANDLE;
		goto failed;
	}
	for (which = 0; which < RT_SCENES; which++)
		layouts[which] = rt.instances_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.instances_pool;
	allocate.descriptorSetCount = RT_SCENES;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.instances_sets) != VK_SUCCESS)
		goto failed;
	if (!rt_buffer_make((VkDeviceSize)SCENE_INSTANCES_MOST * 48u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
		&rt.transforms))
		goto failed;
	if (!rt_buffer_make((VkDeviceSize)SCENE_INSTANCES_MOST * sizeof(VkAccelerationStructureInstanceKHR),
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
		&rt.gpu_instances))
		goto failed;
	rt.instances_made = 1;
	rt.transforms_whole = 1;
	rt.gpu_instances_valid = 0;
	return 1;
failed:
	rt.instances_failed = 1;
	host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's instances cannot be written on the GPU: written on the CPU");
	rt_buffer_free(&rt.transforms);
	rt_buffer_free(&rt.gpu_instances);
	for (mode = 0; mode < 2; mode++)
	{
		if (rt.instances_pipelines[mode])
			rt.destroy_pipeline(rt.device, rt.instances_pipelines[mode], NULL);
		rt.instances_pipelines[mode] = VK_NULL_HANDLE;
	}
	return 0;
}

/* whether this build's instances differ from the last build's only in
the transforms of the instances moved since (rt.moved): the last build's
made so, kept (rt.instances_kept), no state of theirs changed since its
records were made (rt.instances_serial, the meshes'), and each moved one
rt_instance_of's as it was in all but its transform (left out or not as
it was, its words past the transform the same: its transform is checked
there). Then the records, built ids and colours stand, and only the moved
transforms are sent */
int rt_instances_moved_only(void)
{
	/* (an instance's transform first, then the rest) */
	const size_t past = sizeof(VkTransformMatrixKHR);
	uint32_t index;

	if (!rt.instances_kept || rt.instances_seen != rt.instances_serial || rt.meshes_seen != rt.meshes_serial ||
		rt.given_count > rt.instances_room)
		return 0;
	for (index = 0; index < rt.moved_count; index++)
	{
		uint32_t given = rt.moved[index], built = rt.built_of[given];
		VkAccelerationStructureInstanceKHR each;
		int kept;

		if (rt.glass_built_of[given] != RT_NOT_BUILT)
			return 0;
		kept = rt_instance_of(&rt.given[given], &each);

		if (kept != (built != RT_NOT_BUILT))
			return 0;
		if (kept && (built >= rt.instances_last_count ||
			memcmp((const char *)&each + past, (const char *)&rt.instances_last[built] + past, sizeof(each) - past)))
			return 0;
	}
	return 1;
}

/* the records from this build's instances (rt.instances_now, count; each
given one's built id in rt.built_of): RT_RECORD_WORDS a built instance,
its given index, then its words past the transform (custom index | mask <<
24, offset | flags << 24, the structure's address, low then high) */
void rt_instances_records(uint32_t count)
{
	uint32_t index;

	for (index = 0; index < rt.given_count; index++)
	{
		uint32_t built = rt.built_of[index], *record;

		if (built == RT_NOT_BUILT || built >= count)
			continue;
		record = &rt.records[(size_t)built * RT_RECORD_WORDS];
		record[0] = index;
		memcpy(&record[1], (const uint32_t *)&rt.instances_now[built] + 12, 16);
	}
	for (index = 0; index < rt.glass_built_count; index++)
	{
		uint32_t built = rt.glass_built[index], given = rt.glass_built_given[index], *record;

		if (built >= count)
			continue;
		record = &rt.records[(size_t)built * RT_RECORD_WORDS];
		record[0] = given;
		memcpy(&record[1], (const uint32_t *)&rt.instances_now[built] + 12, 16);
	}
	for (index = 0; index < rt.clutter_built_count; index++)
	{
		uint32_t built = rt.clutter_built[index], *record;

		if (built >= count)
			continue;
		record = &rt.records[(size_t)built * RT_RECORD_WORDS];
		record[0] = SCENE_INSTANCES_MOST - 1u - index;
		memcpy(&record[1], (const uint32_t *)&rt.instances_now[built] + 12, 16);
	}
}

/* Prepared state for GPU instance-writer dispatch (either synchronous on graphics
or batched onto vk.async_queue during Window 1 Prepass/VisBuf overlap). */
struct rt_instances_dispatch
{
	uint32_t which;
	uint32_t moves;
	uint32_t count;
	int patch_only;
	int needed;
};

static int rt_instances_prepare(struct rt_scene *scene, uint32_t count, int moved_only,
	struct rt_instances_dispatch *disp)
{
	uint32_t which = (uint32_t)(scene - rt.scenes);
	int patch_only = moved_only && !rt.transforms_whole && rt.gpu_instances_valid;
	uint32_t moves = rt.transforms_whole ? (rt.given_count + rt.clutter_built_count) : rt.moved_count;
	uint32_t moves_at = 4u + scene->capacity * RT_RECORD_WORDS, index, *words;
	uint32_t moves_cap = moves > scene->capacity ? moves : scene->capacity;
	VkDeviceSize bytes = ((VkDeviceSize)moves_at + (VkDeviceSize)moves_cap * RT_MOVE_WORDS) * 4u;
	VkDescriptorBufferInfo buffers[RT_INSTANCES_BUFFERS];
	VkWriteDescriptorSet write;

	memset(disp, 0, sizeof(*disp));
	disp->which = which;
	disp->moves = moves;
	disp->count = count;
	disp->patch_only = patch_only;
	/* (steady-state frame with no moved transforms and persistent device-local
	rt.gpu_instances already populated—or empty build with nothing to write:
	zero upload, zero compute dispatch, zero compute barriers needed) */
	if (!moves && (patch_only || !count))
		return 1;
	if (scene->upload.size < bytes)
	{
		if (scene->upload.buffer)
			rt_garbage_add(&scene->upload, VK_NULL_HANDLE);
		memset(&scene->upload, 0, sizeof(scene->upload));
		scene->instances_bound[0] = VK_NULL_HANDLE;
		scene->records_version = 0;
		if (!rt_buffer_make(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &scene->upload))
			return 0;
	}
	/* (written sequentially in cached batches, never read on CPU: WC-safe RT_HOST_NEAR) */
	words = scene->upload.mapped;
	{
		uint32_t hdr[4];

		hdr[0] = moves;
		hdr[1] = count;
		/* (word 2 reserved: once the twin's) */
		hdr[2] = 0u;
		hdr[3] = moves_at;
		memcpy(words, hdr, sizeof(hdr));
	}
	if (!patch_only && scene->records_version != rt.records_version)
	{
		memcpy(&words[4], rt.records, (size_t)count * RT_RECORD_WORDS * 4u);
		scene->records_version = rt.records_version;
	}
	for (index = 0; index < moves; )
	{
		uint32_t move_batch[64u * RT_MOVE_WORDS];
		uint32_t chunk = moves - index, b;

		if (chunk > 64u)
			chunk = 64u;
		for (b = 0; b < chunk; b++)
		{
			uint32_t cur = index + b;
			uint32_t *dst = &move_batch[b * RT_MOVE_WORDS];

			if (rt.transforms_whole && cur >= rt.given_count)
			{
				uint32_t ci = cur - rt.given_count;
				uint32_t src = rt.clutter_built_src[ci];
				uint32_t given = SCENE_INSTANCES_MOST - 1u - ci;

				dst[0] = given;
				dst[1] = RT_NOT_BUILT;
				memcpy(&dst[2], rt.clutter_insts[src].xform, 48);
			}
			else
			{
				uint32_t given = rt.transforms_whole ? cur : rt.moved[cur];
				uint32_t built = RT_NOT_BUILT;

				if (patch_only && rt.built_of[given] < count)
					built = rt.built_of[given];
				dst[0] = given;
				dst[1] = built;
				memcpy(&dst[2], rt.given[given].transform, 48);
			}
		}
		memcpy(&words[moves_at + index * RT_MOVE_WORDS], move_batch, (size_t)chunk * RT_MOVE_WORDS * 4u);
		index += chunk;
	}
	if (scene->instances_bound[0] != scene->upload.buffer ||
		scene->instances_bound[1] != rt.transforms.buffer ||
		scene->instances_bound[2] != rt.gpu_instances.buffer)
	{
		memset(buffers, 0, sizeof(buffers));
		buffers[0].buffer = scene->upload.buffer;
		buffers[1].buffer = rt.transforms.buffer;
		buffers[2].buffer = rt.gpu_instances.buffer;
		for (index = 0; index < RT_INSTANCES_BUFFERS; index++)
			buffers[index].range = VK_WHOLE_SIZE;
		memset(&write, 0, sizeof(write));
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstSet = rt.instances_sets[which];
		write.dstBinding = 0;
		write.descriptorCount = RT_INSTANCES_BUFFERS;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		write.pBufferInfo = buffers;
		rt.update_sets(rt.device, 1, &write, 0, NULL);
		scene->instances_bound[0] = scene->upload.buffer;
		scene->instances_bound[1] = rt.transforms.buffer;
		scene->instances_bound[2] = rt.gpu_instances.buffer;
	}
	disp->needed = 1;
	return 1;
}

static void rt_instances_record(VkCommandBuffer commands, const struct rt_instances_dispatch *disp)
{
	VkMemoryBarrier barrier;

	if (!disp || !disp->needed)
		return;
	/* (the kept transforms and persistent device-local instance buffer: no
	earlier compute pass writes or TLAS build reads still in flight) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.instances_pipeline_layout, 0, 1,
		&rt.instances_sets[disp->which], 0, NULL);
	if (disp->moves)
	{
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.instances_pipelines[1]);
		rt.dispatch(commands, (disp->moves + 63u) / 64u, 1, 1);
		/* (in full mode, moved transforms must be visible before MODE 0 reads them) */
		if (!disp->patch_only && disp->count)
		{
			barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
				NULL, 0, NULL);
		}
	}
	if (!disp->patch_only && disp->count)
	{
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.instances_pipelines[0]);
		rt.dispatch(commands, (disp->count + 63u) / 64u, 1, 1);
	}
	/* (written before the builds read them: an instance buffer is a
	build's input, read as a shader's) */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1,
		&barrier, 0, NULL, 0, NULL);
}

/* a build that made no scene: the next one's state made again, its
transforms all sent */
void rt_instances_lost(void)
{
	rt.instances_kept = 0;
	rt.transforms_whole = 1;
	rt.gpu_instances_valid = 0;
	rt_moved_clear();
}

/* the empty scene, made and built once (0 if it cannot be) */
int rt_empty_scene(void)
{
	if (rt.empty.built)
		return 1;
	if (!rt.empty.structure && !rt_scene_room(&rt.empty, 0, 0))
		return 0;
	if (!rt_scene_instances_room(&rt.empty, rt.empty.capacity, 0))
		return 0;
	rt_scene_build(xgpu_vulkan_early_commands(), &rt.empty, 0, NULL, rt.empty.instances.address);
	return 1;
}

/* the frame's instances' colours (xgpu_stream.h's WORLD_AO_MESH
_INSTANCE_COLOURS), kept until the scene is built (their pairs counted by
the instances given after them: rt_scene_colours_begin checks them) */
void xgpu_vulkan_rt_instance_colours(const uint32_t *words, uint32_t count)
{
	rt.colours_version++;
	rt.colour_count = 0;
	if (!words || count > RT_INSTANCE_WORDS)
		return;
	if (!rt.colours && !(rt.colours = malloc((size_t)RT_INSTANCE_WORDS * 4u)))
		return;
	memcpy(rt.colours, words, (size_t)count * 4u);
	rt.colour_count = count;
}

/* where the current scene's instances' colours start in the hit table
(words: XGPU_SPIRV_RT_HIT_INSTANCES's copy; 0 none) */
uint32_t xgpu_vulkan_rt_instances_at(void)
{
	return rt.current >= 0 ? rt.instances_at : 0u;
}

/* (the scene's copy: its entries the given's, checked whole (a pair for
each instance given, the rest whole entries, each material in range: else
none of them), then its pairs written as its instances are kept, by the
built instance's id: rt_scene_colour) */
static uint32_t rt_scene_colours_begin(uint32_t which)
{
	uint32_t at = RT_HIT_INSTANCES + which * RT_INSTANCE_WORDS, pairs = rt.given_count * 2u, entries, index;
	int good = rt.hit_words && rt.colour_count >= pairs && (rt.colour_count - pairs) % 3u == 0u;

	entries = good ? (rt.colour_count - pairs) / 3u : 0u;
	for (index = 0; good && index < rt.given_count; index++)
		good = rt.colours[2u * index] <= entries && rt.colours[2u * index + 1u] <= entries - rt.colours[2u * index];
	for (index = 0; good && index < entries; index++)
		good = rt.colours[pairs + 3u * index] < XGPU_WORLD_RT_MATERIALS;
	if (!good)
		rt.colour_count = 0;
	else if (entries)
		rt_hit_write(at + 2u * SCENE_INSTANCES_MOST, rt.colours + pairs, 3u * entries);
	return at;
}

/* the scene's copy of the instances' colours in the hit table, written
where it holds others (the colours given, the built ids (the records'
version: each build that made them again) or the hit table changed since
it was last written: the same words otherwise). Stages all built-instance
pairs in cached RAM and flushes in one sequential WC burst instead of
hundreds of 8-byte ReBAR writes. */
static void rt_scene_colours(const struct rt_scene *scene)
{
	static uint32_t stage[2u * SCENE_INSTANCES_MOST];
	uint32_t which = (uint32_t)(scene - rt.scenes), at, index, max_built = 0u;
	uint64_t key[3];

	key[0] = rt.colours_version;
	key[1] = rt.records_version;
	key[2] = rt.hit_table_version;
	if (!memcmp(rt.scenes[which].colours_key, key, sizeof(key)))
		return;
	at = rt_scene_colours_begin(which);
	if (rt.hit_words)
	{
		for (index = 0; index < rt.given_count; index++)
		{
			uint32_t built = rt.built_of[index];

			if (built < SCENE_INSTANCES_MOST && built + 1u > max_built)
				max_built = built + 1u;
		}
		for (index = 0; index < rt.glass_built_count; index++)
		{
			uint32_t built = rt.glass_built[index];

			if (built < SCENE_INSTANCES_MOST && built + 1u > max_built)
				max_built = built + 1u;
		}
		for (index = 0; index < rt.clutter_built_count; index++)
		{
			uint32_t built = rt.clutter_built[index];

			if (built < SCENE_INSTANCES_MOST && built + 1u > max_built)
				max_built = built + 1u;
		}
		if (max_built > 0u)
		{
			memset(stage, 0, (size_t)max_built * 2u * sizeof(uint32_t));
			if (rt.colour_count)
			{
				uint32_t pairs = rt.given_count * 2u;
				uint32_t entries = (rt.colour_count - pairs) / 3u;
				uint32_t extra_cursor = entries;
				uint32_t extra_buf[3u * 32u];
				uint32_t extra_count = 0u;

				for (index = 0; index < rt.given_count; index++)
				{
					uint32_t built = rt.built_of[index];

					if (built < max_built)
					{
						uint32_t first = rt.colours[2u * index];
						uint32_t cnt = rt.colours[2u * index + 1u];

						stage[2u * built] = first;
						stage[2u * built + 1u] = cnt;
						if (rt.fp_colour_alias_count > 0u && cnt > 0u && cnt <= 12u)
						{
							uint32_t matches = 0u, k, a;
							for (k = 0u; k < cnt; k++)
							{
								uint32_t m = rt.colours[pairs + 3u * (first + k)];
								for (a = 0u; a < rt.fp_colour_alias_count; a++)
									if (m == rt.fp_colour_alias_src[a])
										matches++;
							}
							if (matches > 0u &&
								extra_count + cnt + matches <= 32u &&
								extra_cursor + cnt + matches <= XGPU_WORLD_RT_INSTANCE_COLOUR_ENTRIES)
							{
								uint32_t dst_off = extra_count;
								for (k = 0u; k < cnt; k++)
								{
									const uint32_t *e = rt.colours + pairs + 3u * (first + k);
									extra_buf[3u * extra_count + 0u] = e[0];
									extra_buf[3u * extra_count + 1u] = e[1];
									extra_buf[3u * extra_count + 2u] = e[2];
									extra_count++;
									for (a = 0u; a < rt.fp_colour_alias_count; a++)
									{
										if (e[0] == rt.fp_colour_alias_src[a])
										{
											extra_buf[3u * extra_count + 0u] = rt.fp_colour_alias_dst[a];
											extra_buf[3u * extra_count + 1u] = e[1];
											extra_buf[3u * extra_count + 2u] = e[2];
											extra_count++;
										}
									}
								}
								stage[2u * built] = entries + dst_off;
								stage[2u * built + 1u] = cnt + matches;
								extra_cursor = entries + extra_count;
							}
						}
					}
				}
				if (extra_count > 0u)
					rt_hit_write(at + 2u * SCENE_INSTANCES_MOST + 3u * entries, extra_buf, 3u * extra_count);
			}
			rt_hit_write(at, stage, max_built * 2u);
		}
	}
	memcpy(rt.scenes[which].colours_key, key, sizeof(key));
}

/* Wave 24A: Window 1 (Prepass/VisBuf overlap) async TLAS + instances.comp job state. */
struct rt_scene_async_job
{
	struct rt_scene *scene;
	const struct rt_scene *from;
	uint32_t which;
	int from_which;
	uint32_t count;
	VkDeviceAddress instances_address;
	int gpu;
	struct rt_instances_dispatch disp;
	VkBuffer qfot_bufs[6];
	uint32_t qfot_count;
	uint32_t gfx_family, async_family;
};

static struct rt_scene_async_job rt_scene_job;

static void rt_async_qfot_add(struct rt_scene_async_job *job, VkBuffer buf)
{
	uint32_t i;

	if (!buf || job->qfot_count >= 6u)
		return;
	for (i = 0; i < job->qfot_count; i++)
	{
		if (job->qfot_bufs[i] == buf)
			return;
	}
	job->qfot_bufs[job->qfot_count++] = buf;
}

static void rt_async_qfot_emit(VkCommandBuffer cmd, const VkBuffer *bufs, uint32_t count,
	uint32_t src_family, uint32_t dst_family,
	VkPipelineStageFlags src_stage, VkAccessFlags src_access,
	VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
	VkBufferMemoryBarrier barriers[6];
	uint32_t i, n = 0;

	if (!cmd || !count || src_family == dst_family)
		return;
	for (i = 0; i < count && n < 6u; i++)
	{
		if (!bufs[i])
			continue;
		memset(&barriers[n], 0, sizeof(barriers[n]));
		barriers[n].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		barriers[n].srcAccessMask = src_access;
		barriers[n].dstAccessMask = dst_access;
		barriers[n].srcQueueFamilyIndex = src_family;
		barriers[n].dstQueueFamilyIndex = dst_family;
		barriers[n].buffer = bufs[i];
		barriers[n].offset = 0;
		barriers[n].size = VK_WHOLE_SIZE;
		n++;
	}
	if (n)
		rt.barrier(cmd, src_stage, dst_stage, 0, 0, NULL, n, barriers, 0, NULL);
}

static void rt_scene_async_record(VkCommandBuffer acmd, void *ctx)
{
	struct rt_scene_async_job *job = ctx;

	rt_async_qfot_emit(acmd, job->qfot_bufs, job->qfot_count,
		job->gfx_family, job->async_family,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
		VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
	if (job->gpu)
		rt_instances_record(acmd, &job->disp);
	rt_scene_build_ex(acmd, job->scene, job->count, job->from, job->instances_address, 1);
}

static void rt_scene_async_release(VkCommandBuffer acmd, void *ctx)
{
	struct rt_scene_async_job *job = ctx;

	/* Runs at the end of A1 AFTER all Window 1 jobs (including lt2_weather_roof.comp)
	 * have finished reading the TLAS, releasing ownership back to the graphics family. */
	rt_async_qfot_emit(acmd, job->qfot_bufs, job->qfot_count,
		job->async_family, job->gfx_family,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
		VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
}

static void rt_scene_async_finish(uint64_t async_serial, void *ctx)
{
	struct rt_scene_async_job *job = ctx;

	if (async_serial)
	{
		if (job->which < RT_SCENES)
			rt_scene_async_serial[job->which] = async_serial;
		if (job->from_which >= 0 && job->from_which < RT_SCENES)
			rt_scene_async_serial[job->from_which] = async_serial;
		return;
	}
	/* Async submit failed or was cancelled: fall back to synchronous build on graphics. */
	rt_prepass_built_frame = UINT64_MAX;
	{
		VkCommandBuffer cmd = xgpu_vulkan_early_commands();

		if (job->gpu)
			rt_instances_record(cmd, &job->disp);
		rt_scene_build_ex(cmd, job->scene, job->count, job->from, job->instances_address, 0);
	}
}

static void rt_scene_async_acquire(uint64_t async_serial, void *ctx)
{
	struct rt_scene_async_job *job = ctx;
	VkCommandBuffer cmd;

	(void)async_serial;
	cmd = xgpu_vulkan_early_commands();
	rt_async_qfot_emit(cmd, job->qfot_bufs, job->qfot_count,
		job->async_family, job->gfx_family,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | rt_ser_stage_bit(),
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
		VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
}

int xgpu_vulkan_rt_prepass_scene_current(void)
{
	return rt.ready && rt.current >= 0 &&
		rt_prepass_built_frame == xgpu_vulkan_frame_number() &&
		rt_prepass_built_instances_serial == rt.instances_serial &&
		rt_prepass_built_meshes_serial == rt.meshes_serial &&
		!rt.pending;
}

/* this build's scene (count instances: rt.instances_now's where the CPU
writes them, or the GPU's from the records and the kept transforms),
refit from from where it may be; 0 if none could be made */
int rt_scene_make(VkCommandBuffer commands, uint64_t serial, uint32_t count, const struct rt_scene *from, int gpu,
	int moved_only)
{
	struct rt_scene *scene = NULL;
	struct rt_instances_dispatch inst_disp;
	VkAccelerationStructureInstanceKHR *swap;
	VkDeviceAddress instances_address;
	uint64_t done, async_done;
	uint32_t index, gfx_family = 0, async_family = 0;
	int which, defer_async = 0;

	/* Never touch rt.scenes / rt.transforms / rt.gpu_instances while a previous
	 * PREPASS async TLAS build is still in flight. */
	if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_PREPASS))
		xgpu_vulkan_async_stage_wait(XGPU_VULKAN_ASYNC_STAGE_PREPASS,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0);

	/* (a scene no work recorded so far reads, the GPU done with it; the
	oldest waited for where none is) */
	done = xgpu_vulkan_completed();
	async_done = xgpu_vulkan_async_completed();
	for (which = 0; which < RT_SCENES && !scene; which++)
	{
		if (rt.scenes[which].used < serial && rt.scenes[which].used <= done &&
			rt_scene_async_serial[which] <= async_done)
			scene = &rt.scenes[which];
	}
	if (!scene)
	{
		struct rt_scene *oldest = &rt.scenes[0];

		for (which = 1; which < RT_SCENES; which++)
		{
			if (rt.scenes[which].used < oldest->used)
				oldest = &rt.scenes[which];
		}
		if (oldest->used >= serial)
			return 0;
		xgpu_vulkan_wait(oldest->used);
		scene = oldest;
	}
	{
		uint32_t room_need = rt.given_count + rt.glass_built_count + rt.clutter_built_count;
		if (room_need < count)
			room_need = count;
		if (room_need > SCENE_INSTANCES_MOST)
			room_need = SCENE_INSTANCES_MOST;
		if (!rt_scene_room(scene, room_need, rt.remake_every && ++rt.remakes % rt.remake_every == 0))
		{
			if (!rt.failed_said)
				host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"ray_traced\"'s scene cannot be made: drawn as \"world\"");
			rt.failed_said = 1;
			return 0;
		}
	}
	/* (refit into a scene with room for the tree refit: the same one,
	unless it was made again, or another as large) */
	if (from && (scene == from ? !scene->built : scene->capacity < from->capacity))
		from = NULL;
	memset(&inst_disp, 0, sizeof(inst_disp));
	/* the instances: the persistent device-local buffer written on the GPU, or
	a host-visible fallback buffer written here */
	if (gpu)
	{
		if (!rt_instances_prepare(scene, count, moved_only, &inst_disp))
			return 0;
		instances_address = rt.gpu_instances.address;
	}
	else
	{
		if (!rt_scene_instances_room(scene, scene->capacity, 1))
			return 0;
		memcpy(scene->instances.mapped, rt.instances_now, (size_t)count * sizeof(*rt.instances_now));
		instances_address = scene->instances.address;
	}
	rt_scene_colours(scene);
	if (rt.objects_opaque)
		rt_scene_records(scene);
	if (rt.hit_words)
	{
		uint32_t scene_which = (uint32_t)(scene - rt.scenes);
		uint32_t glass_flag_at = SCENE_TEXTURE_AT + scene_which * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_RESERVED;
		uint32_t glass_n = rt.glass_separated ? rt.glass_trans_instances : 0u;

		if (rt.hit_words[glass_flag_at] != glass_n)
			rt_hit_write(glass_flag_at, &glass_n, 1u);
	}
	if (xgpu_vulkan_async_stage_armed(XGPU_VULKAN_ASYNC_STAGE_PREPASS) &&
		xgpu_vulkan_async_queue_families(&gfx_family, &async_family))
	{
		memset(&rt_scene_job, 0, sizeof(rt_scene_job));
		rt_scene_job.scene = scene;
		rt_scene_job.from = from;
		rt_scene_job.which = (uint32_t)(scene - rt.scenes);
		rt_scene_job.from_which = from ? (int)(from - rt.scenes) : -1;
		rt_scene_job.count = count;
		rt_scene_job.instances_address = instances_address;
		rt_scene_job.gpu = gpu;
		rt_scene_job.disp = inst_disp;
		rt_scene_job.gfx_family = gfx_family;
		rt_scene_job.async_family = async_family;
		rt_async_qfot_add(&rt_scene_job, scene->storage.buffer);
		if (from && from != scene)
			rt_async_qfot_add(&rt_scene_job, from->storage.buffer);
		if (gpu)
		{
			rt_async_qfot_add(&rt_scene_job, rt.transforms.buffer);
			rt_async_qfot_add(&rt_scene_job, rt.gpu_instances.buffer);
			if (inst_disp.needed)
				rt_async_qfot_add(&rt_scene_job, scene->upload.buffer);
		}
		else
		{
			rt_async_qfot_add(&rt_scene_job, scene->instances.buffer);
		}
		if (xgpu_vulkan_async_stage_add_job(XGPU_VULKAN_ASYNC_STAGE_PREPASS, "as_scene",
			rt_scene_async_record, rt_scene_async_release, rt_scene_async_finish,
			rt_scene_async_acquire, &rt_scene_job))
		{
			rt_async_qfot_emit(commands, rt_scene_job.qfot_bufs, rt_scene_job.qfot_count,
				gfx_family, async_family,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
				VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | rt_ser_stage_bit(),
				VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
				VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
			scene->built = 1;
			scene->count = count;
			rt_prepass_built_frame = xgpu_vulkan_frame_number();
			rt_prepass_built_instances_serial = rt.instances_serial;
			rt_prepass_built_meshes_serial = rt.meshes_serial;
			defer_async = 1;
		}
	}
	if (!defer_async)
	{
		if (gpu)
			rt_instances_record(commands, &inst_disp);
		rt_scene_build(commands, scene, count, from, instances_address);
		rt_prepass_built_frame = UINT64_MAX;
	}
	scene->used = serial;
	/* (a refit's source is read by this submission's build too: not made
	again before it is done, as a scene the passes read is not. Its last
	pass's read may be an earlier submission's) */
	if (from)
		rt.scenes[from - rt.scenes].used = serial;
	rt.scene_builds += !from;
	rt.scene_refits += from != NULL;
	rt.refit_streak = from ? rt.refit_streak + 1u : 0u;
	rt.current = (int)(scene - rt.scenes);
	/* (the next build may refit it, with these instances: instances_last,
	which a build of moves alone has made so already) */
	if (!moved_only)
	{
		swap = rt.instances_last;
		rt.instances_last = rt.instances_now;
		rt.instances_now = swap;
		rt.instances_last_count = count;
	}
	/* (a new tree: its instances' spheres, which the refits after it keep
	to) */
	if (!from)
	{
		for (index = 0; index < count; index++)
		{
			if (rt.instances_last[index].mask == 0u)
				memset(rt.built_spheres[index], 0, sizeof(rt.built_spheres[index]));
			else
				rt_instance_sphere(&rt.instances_last[index], rt.built_spheres[index]);
		}
	}
	rt.refit_scene = rt.current + 1;
	rt.instances_at = RT_HIT_INSTANCES + (uint32_t)rt.current * RT_INSTANCE_WORDS;
	rt.scene_generation++;
	return 1;
}

/* the scene's own kernels' pipelines (the instances' writer, the light
tree's emitters' list, the skinning, the micromaps' states), made at a map's
preparation, beside its draws' (xgpu_vulkan_lt_prepare): asked for at first
use they were compiled on the render thread in the first frames of play,
10 to 26 ms each with no cache. Each made once; one that cannot be made is
left as it was, its work done as it is without it */
void xgpu_vulkan_rt_prepare(void)
{
	if (!rt.ready)
		return;
	(void)rt_instances_pipeline_make();
	xgpu_vulkan_preparation_serve();
	(void)rt_emitters_pipeline_make();
	xgpu_vulkan_preparation_serve();
	(void)rt_skin_pipeline_make();
	xgpu_vulkan_preparation_serve();
	(void)rt_bone_interp_pipeline_make();
	xgpu_vulkan_preparation_serve();
	if (rt.micromaps)
	{
		(void)rt_omm_pipeline_make();
		xgpu_vulkan_preparation_serve();
	}
}

/* what is left to make before the scene stops changing by itself: meshes
to build, micromaps whose maps are found, large meshes not yet compacted
(rt_settle's measure of its progress) */
static uint64_t rt_settle_left(void)
{
	uint64_t left = (uint64_t)rt.pending + rt.compacted_count;
	uint32_t id;

	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		const struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh)
			continue;
		if (rt.micromaps && !rt.omm_failed && rt_omm_ready(mesh))
			left++;
		if (mesh->built && mesh->structure && mesh->own.buffer && !mesh->compaction_asked && rt.compacted_sizes)
			left++;
	}
	return left;
}

/* the scene made whole while the loading screen is still up (the game's
first picture of a map, its meshes and maps given: xgpu_vulkan_rt_loading):
every material's alpha map found (the other slots as in play), every micromap whose maps are found made, every
mesh built and compacted, each round submitted and waited for, until a
round leaves nothing or changes nothing. In play the same work came over
the first frames (16 slots found a frame, a mesh's micromap once its maps
were, then its structure built again and compacted), hundreds of ms of
GPU time in the frames after the load */
static void rt_settle(void)
{
	uint64_t left = rt_settle_left(), now;
	double started = host_load_trace_clock(CLOCK_MONOTONIC);
	uint32_t rounds = 0;

	if (!rt.ready)
		return;
	rt_settling_set(1);
	for (;;)
	{
		VkCommandBuffer commands;

		rt.textures_serial = 0;
		rt_textures_find_run();
		left = rt_settle_left();
		if (!left)
			break;
		commands = xgpu_vulkan_early_commands();
		if (rt.compacted_count && xgpu_vulkan_completed() >= rt.compacted_serial)
			rt_meshes_compact(commands);
		rt_omm_make(commands);
		rt_meshes_build(commands);
		rt_compaction_ask(commands);
		xgpu_vulkan_wait(xgpu_vulkan_fence());
		rt_garbage_collect();
		rounds++;
		now = rt_settle_left();
		if (now >= left && !rt.compacted_count)
			break;
	}
	rt_settling_set(0);
	if (rounds)
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene settled under the loading screen in %u rounds, %.0f ms "
			"(%llu left)", rounds, (host_load_trace_clock(CLOCK_MONOTONIC) - started) * 1000.0,
			(unsigned long long)rt_settle_left());
}

void xgpu_vulkan_rt_loading(int active, int ready)
{
	static int settled;

	if (!active)
		settled = 0;
	else if (ready && !settled)
	{
		settled = 1;
		rt_settle();
	}
}

uint32_t xgpu_vulkan_rt_fp_active_materials(uint16_t *out_mats, uint32_t max_mats)
{
	static uint64_t cached_sig;
	static const uint32_t *cached_hit_words;
	static uint16_t cached_mats[64];
	static uint32_t cached_count;
	uint32_t fp_meshes[64];
	uint32_t fp_mesh_count = 0u;
	uint32_t i, j, t, copy_count;
	uint64_t sig;

	if (!rt.ready || !rt.hit_words || !rt.given || rt.given_count == 0u || !out_mats || max_mats == 0u)
		return 0u;

	for (i = 0u; i < rt.given_count; i++)
	{
		uint32_t mesh_id;
		int dup = 0;

		if (rt.given[i].kind != XGPU_WORLD_AO_INSTANCE_FIRST_PERSON)
			continue;
		mesh_id = rt.given[i].mesh;
		if (mesh_id >= XGPU_STREAM_WORLD_AO_MESHES)
			continue;
		for (j = 0u; j < fp_mesh_count; j++)
		{
			if (fp_meshes[j] == mesh_id)
			{
				dup = 1;
				break;
			}
		}
		if (!dup && fp_mesh_count < 64u)
			fp_meshes[fp_mesh_count++] = mesh_id;
	}
	if (fp_mesh_count == 0u)
		return 0u;

	sig = 14695981039346656037ull ^ (uint64_t)fp_mesh_count;
	sig = (sig ^ rt.meshes_serial) * 1099511628211ull;
	for (i = 0u; i < fp_mesh_count; i++)
	{
		uint32_t mesh_id = fp_meshes[i];
		const struct rt_mesh *mesh = rt.meshes[mesh_id];
		uint32_t materials_at = 0u;
		uint32_t tri_count = 0u;

		if (mesh && mesh->indexed && mesh->count > 0u &&
			RT_HIT_MESH + mesh_id * 4u + 2u < rt.hit_used)
		{
			materials_at = rt.hit_words[RT_HIT_MESH + mesh_id * 4u + 2u];
			tri_count = mesh->count;
		}
		sig = (sig ^ (uint64_t)mesh_id) * 1099511628211ull;
		sig = (sig ^ (uint64_t)materials_at) * 1099511628211ull;
		sig = (sig ^ (uint64_t)tri_count) * 1099511628211ull;
	}

	if (cached_hit_words != rt.hit_words || cached_sig != sig)
	{
		cached_count = 0u;
		for (i = 0u; i < fp_mesh_count; i++)
		{
			uint32_t mesh_id = fp_meshes[i];
			const struct rt_mesh *mesh = rt.meshes[mesh_id];
			uint32_t materials_at, tri_words;
			uint32_t prev_mat = 0xFFFFFFFFu;

			if (!mesh || !mesh->indexed || mesh->count == 0u)
				continue;
			if (RT_HIT_MESH + mesh_id * 4u + 2u >= rt.hit_used)
				continue;
			materials_at = rt.hit_words[RT_HIT_MESH + mesh_id * 4u + 2u];
			tri_words = (mesh->count + 1u) / 2u;
			if (materials_at + tri_words > rt.hit_used)
				continue;
			for (t = 0u; t < mesh->count; t++)
			{
				uint32_t mw = rt.hit_words[materials_at + (t >> 1u)];
				uint16_t mat_id = (uint16_t)((mw >> ((t & 1u) << 4u)) & 0xFFFFu);
				int seen = 0;

				if ((uint32_t)mat_id == prev_mat)
					continue;
				prev_mat = (uint32_t)mat_id;
				if (mat_id >= XGPU_WORLD_RT_MATERIALS)
					continue;
				for (j = 0u; j < cached_count; j++)
				{
					if (cached_mats[j] == mat_id)
					{
						seen = 1;
						break;
					}
				}
				if (!seen && cached_count < 64u)
					cached_mats[cached_count++] = mat_id;
			}
		}
		cached_hit_words = rt.hit_words;
		cached_sig = sig;
	}

	copy_count = cached_count < max_mats ? cached_count : max_mats;
	if (copy_count > 0u)
		memcpy(out_mats, cached_mats, copy_count * sizeof(uint16_t));
	return copy_count;
}

