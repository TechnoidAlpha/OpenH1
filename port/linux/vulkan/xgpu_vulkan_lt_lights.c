/*
XGPU_VULKAN_LT_LIGHTS.C

The light-transport pass's light list, received and kept
(xgpu_vulkan_lt_lights.h). HALO_LT_LIGHTS_RECEIVED=<file> also writes each
list as it comes, for checking that a recording's replay gives the same
lists: per list the game's count of lists sent, the window and the count
(uint32 each, little-endian), then the count records as the stream has them.

The level's static light sources' triangles ride in the lists as records of
kind XGPU_LT_LIGHT_EMITTER, a share of them a frame (port/linux/game/
lt_emitters.c): taken out of the list here and gathered by their set's
generation into one set, whole once every triangle has come
(xgpu_vulkan_lt_emitters). So do the BSP's still lights, every one whatever is
in view (port/linux/game/lt_lights.c's still survey): a record of kind
XGPU_LT_LIGHT_STILL_SET, then its share of the set, flagged
XGPU_LT_LIGHT_SURVEYED, gathered so too (xgpu_vulkan_lt_still_set), which lt2's
bake takes its still lights from.

Each window's list is also compared with its last, light by light by id
(#1699: xgpu_vulkan_lt_light_changes): new, its power or colour changed, its
place changed; and a light the game classed still (XGPU_LT_LIGHT_STILL, from
its tags) seen to change is demoted for the map (sticky), so the class is a
hint that costs speed when wrong, never a wrong picture.
*/

#include "host.h"
#include "xgpu_stream.h"
#include "xgpu_vulkan_lt_lights.h"
#include "lt/scene_records.glsl"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the most lights demoted a map (a power of two, kept below 3/4 full: past
it every light is), and the comparison's table of the last list's ids (a
power of two, at least twice the last list's lights: it grows, from this) */
#define LT_DEMOTED 2048u
#define LT_SLOTS 2048u

static struct
{
	/* each window's lights (capacities[window] of room, as many as its
	longest list: they grow) */
	struct xgpu_stream_lt_light *lights[4];
	int counts[4], capacities[4];
	uint32_t frames[4];
	int received, last_window;
	/* the pass on: a list received, none saying it is off since */
	int on;
	int log_read;
	FILE *log;
	/* the light sources' live set: its generation (0 none), triangles and
	groups, whether solved, and its number (counted up each time a set is
	whole); incoming new-generation chunks stage into emitter_stage and swap
	atomically once complete so live lighting never drops to 0 mid-transfer */
	uint32_t emitter_generation;
	int emitter_count, emitter_groups, emitter_solved, emitter_version, emitter_whole;
	struct xgpu_vulkan_lt_emitter *emitters;
	int emitter_capacity;
	uint32_t emitter_stage_generation;
	int emitter_stage_count, emitter_stage_groups, emitter_stage_solved, emitter_stage_had_count;
	struct xgpu_vulkan_lt_emitter *emitter_stage;
	unsigned char *emitter_stage_had;
	int emitter_stage_capacity, emitter_stage_had_capacity;
	/* each window's last list's BSP default lighting (XGPU_LT_LIGHT_DEFAULT
	_LIGHTING: its record as sent), whether it had one */
	struct xgpu_stream_lt_light default_lighting[4];
	int has_default[4];
	/* each window's last list's changes (SCENE_LIGHT_* bits, by the kept
	lights' order), whether its list made the light sources' set whole
	again, and the set's number it last saw; the lights demoted from still
	(their ids, open addressing by id: id[1] 0 empty, which no light's is) */
	uint32_t *changes[4];
	uint32_t emitters_new[4];
	int emitter_version_seen[4];
	uint32_t demoted[LT_DEMOTED][2];
	uint32_t demoted_count;
	uint32_t demoted_place[LT_DEMOTED][2];
	uint32_t demoted_place_count;
	/* (each window's next list the first of a map: compared with none, its
	lights all new, none demoted: a list of the map before holds the same
	ids, a sun's its sky's index, with that map's values) */
	int fresh[4];
	/* (a window's list before this one, for the comparison) */
	struct xgpu_stream_lt_light *last;
	int last_capacity;
	uint32_t *slots, slot_count;
	/* each window's last list's object lamps (its own frame's whole: lt2's
	objects' glows, xgpu_vulkan_lt_object_lamps) */
	struct xgpu_vulkan_lt_object_lamp *lamps[4];
	int lamp_counts[4], lamp_capacities[4];
	/* the BSP's live still set: its generation and size (still_sent: any
	received), whether whole, its number (counted up each time a set is
	whole); incoming new-generation shares stage into still_stage and swap
	atomically once complete so a multi-frame transfer never clears live */
	uint32_t still_generation;
	int still_sent, still_count, still_whole, still_version;
	struct xgpu_stream_lt_light *still_set;
	int still_capacity;
	uint32_t still_stage_generation;
	int still_stage_count, still_stage_had_count, still_next, still_left, still_staging_live;
	struct xgpu_stream_lt_light *still_stage;
	unsigned char *still_stage_had;
	int still_stage_capacity, still_stage_had_capacity;
} lt_lights;

/* room for a staged still set of count lights (grown to it, never less): FALSE
where it cannot be */
static int lt_still_stage_room(int count)
{
	if (count > lt_lights.still_stage_capacity)
	{
		struct xgpu_stream_lt_light *set;
		int capacity = lt_lights.still_stage_capacity ? lt_lights.still_stage_capacity : 512;

		while (capacity < count)
			capacity *= 2;
		set = realloc(lt_lights.still_stage, sizeof(*set) * (size_t)capacity);
		if (!set)
			return 0;
		lt_lights.still_stage = set;
		lt_lights.still_stage_capacity = capacity;
	}
	if (count > lt_lights.still_stage_had_capacity)
	{
		unsigned char *had;
		int capacity = lt_lights.still_stage_had_capacity ? lt_lights.still_stage_had_capacity : 512;

		while (capacity < count)
			capacity *= 2;
		had = realloc(lt_lights.still_stage_had, (size_t)capacity);
		if (!had)
			return 0;
		lt_lights.still_stage_had = had;
		lt_lights.still_stage_had_capacity = capacity;
	}
	return 1;
}

/* a share of the BSP's still set begun (a new generation or size stages into
still_stage without clearing the live still_set until complete; a set of none
commits immediately) */
static void lt_still_head(const struct xgpu_stream_lt_light *head)
{
	uint32_t generation = head->id[1] & 0xffffffu;
	int count = (int)head->object;

	lt_lights.still_left = 0;
	lt_lights.still_staging_live = 0;
	if (count < 0 || count > XGPU_STREAM_LT_STILL_MAXIMUM || head->id[0] > (uint32_t)count ||
		head->owner > (uint32_t)count)
		return;
	lt_lights.still_sent = 1;
	if (!count)
	{
		if (!lt_lights.still_whole || generation != lt_lights.still_generation || lt_lights.still_count != 0)
		{
			lt_lights.still_generation = generation;
			lt_lights.still_count = 0;
			lt_lights.still_whole = 1;
			lt_lights.still_version++;
			lt_lights.still_stage_generation = 0;
			lt_lights.still_stage_count = 0;
			lt_lights.still_stage_had_count = 0;
			host_logf(HOST_LOG_INFO, "vulkan: light transport: the BSP's still lights received (none)");
		}
		return;
	}
	if (lt_lights.still_whole && generation == lt_lights.still_generation && count == lt_lights.still_count)
	{
		lt_lights.still_staging_live = 1;
		lt_lights.still_next = (int)head->id[0];
		lt_lights.still_left = (int)head->owner;
		return;
	}
	if (!lt_still_stage_room(count))
		return;
	if (generation != lt_lights.still_stage_generation || count != lt_lights.still_stage_count)
	{
		lt_lights.still_stage_generation = generation;
		lt_lights.still_stage_count = count;
		lt_lights.still_stage_had_count = 0;
		memset(lt_lights.still_stage_had, 0, (size_t)count);
	}
	lt_lights.still_next = (int)head->id[0];
	lt_lights.still_left = (int)head->owner;
}

/* one of the share's lights into the live or staged set */
static void lt_still_take(const struct xgpu_stream_lt_light *light)
{
	int index = lt_lights.still_next;

	if (lt_lights.still_left <= 0)
		return;
	if (lt_lights.still_staging_live)
	{
		if (index < 0 || index >= lt_lights.still_count)
			return;
		lt_lights.still_left--;
		lt_lights.still_next = index + 1 < lt_lights.still_count ? index + 1 : 0;
		lt_lights.still_set[index] = *light;
		lt_lights.still_set[index].flags &= ~(uint32_t)XGPU_LT_LIGHT_SURVEYED;
		return;
	}
	if (index < 0 || index >= lt_lights.still_stage_count)
		return;
	lt_lights.still_left--;
	lt_lights.still_next = index + 1 < lt_lights.still_stage_count ? index + 1 : 0;
	lt_lights.still_stage[index] = *light;
	lt_lights.still_stage[index].flags &= ~(uint32_t)XGPU_LT_LIGHT_SURVEYED;
	if (lt_lights.still_stage_had[index])
		return;
	lt_lights.still_stage_had[index] = 1;
	if (++lt_lights.still_stage_had_count == lt_lights.still_stage_count)
	{
		struct xgpu_stream_lt_light *swap = lt_lights.still_set;
		int swap_cap = lt_lights.still_capacity;

		lt_lights.still_set = lt_lights.still_stage;
		lt_lights.still_capacity = lt_lights.still_stage_capacity;
		lt_lights.still_stage = swap;
		lt_lights.still_stage_capacity = swap_cap;
		lt_lights.still_generation = lt_lights.still_stage_generation;
		lt_lights.still_count = lt_lights.still_stage_count;
		lt_lights.still_whole = 1;
		lt_lights.still_version++;
		lt_lights.still_stage_generation = 0;
		lt_lights.still_stage_count = 0;
		lt_lights.still_stage_had_count = 0;
		if (lt_lights.still_left > 0)
			lt_lights.still_staging_live = 1;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: the BSP's still lights received (%d, generation %06x)",
			lt_lights.still_count, lt_lights.still_generation);
	}
}

const struct xgpu_stream_lt_light *xgpu_vulkan_lt_still_set(int *count, int *version, int *sent)
{
	*sent = lt_lights.on && lt_lights.still_sent;
	*version = lt_lights.still_version;
	if (!lt_lights.on || !lt_lights.still_whole)
	{
		*count = 0;
		return NULL;
	}
	*count = lt_lights.still_count;
	return lt_lights.still_set;
}

static int lt_emitter_stage_room(int count)
{
	int resized = 0;

	if (count > lt_lights.emitter_stage_capacity)
	{
		int room = lt_lights.emitter_stage_capacity ? lt_lights.emitter_stage_capacity : 1024;
		struct xgpu_vulkan_lt_emitter *grown;

		while (room < count)
			room *= 2;
		grown = realloc(lt_lights.emitter_stage, sizeof(*grown) * (size_t)room);
		if (!grown)
			return 0;
		lt_lights.emitter_stage = grown;
		lt_lights.emitter_stage_capacity = room;
		resized = 1;
	}
	if (count > lt_lights.emitter_stage_had_capacity)
	{
		int room = lt_lights.emitter_stage_had_capacity ? lt_lights.emitter_stage_had_capacity : 1024;
		unsigned char *had;

		while (room < count)
			room *= 2;
		had = realloc(lt_lights.emitter_stage_had, (size_t)room);
		if (!had)
			return 0;
		lt_lights.emitter_stage_had = had;
		lt_lights.emitter_stage_had_capacity = room;
		resized = 1;
	}
	if (resized)
	{
		/* (force fresh staging if resized mid-generation) */
		lt_lights.emitter_stage_count = -1;
	}
	return 1;
}

/* a light source's triangle into the set (a new generation stages into
emitter_stage and swaps atomically into emitters once every triangle arrives) */
static void lt_emitter_take(const struct xgpu_stream_lt_light *light)
{
	uint32_t generation = light->id[1] & 0xffffffu, index = light->id[0];
	int count = (int)light->object, groups = (int)light->owner;
	struct xgpu_vulkan_lt_emitter *out;

	/* (a set of none, a BSP of no glowing surfaces (lt_emitters.c): the
	last BSP's set let go of, an empty set whole) */
	if (count == 0 && groups == 0)
	{
		if (generation != lt_lights.emitter_generation || lt_lights.emitter_count || !lt_lights.emitter_whole)
		{
			lt_lights.emitter_generation = generation;
			lt_lights.emitter_count = lt_lights.emitter_groups = 0;
			lt_lights.emitter_whole = 1;
			lt_lights.emitter_version++;
			lt_lights.emitter_stage_generation = 0;
			lt_lights.emitter_stage_count = lt_lights.emitter_stage_groups = lt_lights.emitter_stage_had_count = 0;
			host_logf(HOST_LOG_INFO, "vulkan: light transport: the level's light sources received (none: this BSP "
				"has no glowing surfaces)");
		}
		return;
	}
	if (count <= 0 || count > XGPU_VULKAN_LT_EMITTERS_MAXIMUM || groups <= 0 || index >= (uint32_t)count ||
		light->gel_slot < 0 || light->gel_slot >= groups)
		return;
	/* (steady-state cyclic re-send for the already-live generation: refresh in place) */
	if (lt_lights.emitter_whole && generation == lt_lights.emitter_generation && count == lt_lights.emitter_count &&
		groups == lt_lights.emitter_groups)
	{
		lt_lights.emitter_solved = (light->flags & XGPU_LT_LIGHT_EMITTER_SOLVED) != 0;
		out = &lt_lights.emitters[index];
		memcpy(out->corners, light->position, sizeof(float) * 3);
		memcpy(out->corners + 3, light->forward, sizeof(float) * 3);
		memcpy(out->corners + 6, light->up, sizeof(float) * 3);
		memcpy(out->radiance, light->power, sizeof(out->radiance));
		out->group = light->gel_slot;
		return;
	}
	if (!lt_emitter_stage_room(count))
		return;
	if (generation != lt_lights.emitter_stage_generation || count != lt_lights.emitter_stage_count ||
		groups != lt_lights.emitter_stage_groups)
	{
		lt_lights.emitter_stage_generation = generation;
		lt_lights.emitter_stage_count = count;
		lt_lights.emitter_stage_groups = groups;
		lt_lights.emitter_stage_had_count = 0;
		memset(lt_lights.emitter_stage_had, 0, (size_t)count);
	}
	lt_lights.emitter_stage_solved = (light->flags & XGPU_LT_LIGHT_EMITTER_SOLVED) != 0;
	out = &lt_lights.emitter_stage[index];
	memcpy(out->corners, light->position, sizeof(float) * 3);
	memcpy(out->corners + 3, light->forward, sizeof(float) * 3);
	memcpy(out->corners + 6, light->up, sizeof(float) * 3);
	memcpy(out->radiance, light->power, sizeof(out->radiance));
	out->group = light->gel_slot;
	if (!lt_lights.emitter_stage_had[index])
	{
		lt_lights.emitter_stage_had[index] = 1;
		if (++lt_lights.emitter_stage_had_count == count)
		{
			struct xgpu_vulkan_lt_emitter *swap = lt_lights.emitters;
			int swap_cap = lt_lights.emitter_capacity;

			lt_lights.emitters = lt_lights.emitter_stage;
			lt_lights.emitter_capacity = lt_lights.emitter_stage_capacity;
			lt_lights.emitter_stage = swap;
			lt_lights.emitter_stage_capacity = swap_cap;
			lt_lights.emitter_generation = lt_lights.emitter_stage_generation;
			lt_lights.emitter_count = count;
			lt_lights.emitter_groups = groups;
			lt_lights.emitter_solved = lt_lights.emitter_stage_solved;
			lt_lights.emitter_whole = 1;
			lt_lights.emitter_version++;
			lt_lights.emitter_stage_generation = 0;
			lt_lights.emitter_stage_count = lt_lights.emitter_stage_groups = lt_lights.emitter_stage_had_count = 0;
			host_logf(HOST_LOG_INFO, "vulkan: light transport: the level's light sources received (%d triangles, "
				"%d groups, %s)", count, groups, lt_lights.emitter_solved ? "solved" : "the tags'");
		}
	}
}

/* ---------- the lights' changes (#1699) */

_Static_assert(SCENE_LIGHT_STILL_FLAG == XGPU_LT_LIGHT_STILL, "lt/scene_records.glsl's light class is the stream's");

static uint32_t lt_id_hash(const uint32_t id[2], uint32_t size)
{
	return ((id[0] * 2654435761u) ^ (id[1] * 2246822519u)) & (size - 1u);
}

static int lt_demoted(const uint32_t id[2])
{
	uint32_t at;

	if (lt_lights.demoted_count >= LT_DEMOTED / 4u * 3u)
		return 1;
	for (at = lt_id_hash(id, LT_DEMOTED); lt_lights.demoted[at][1]; at = (at + 1u) & (LT_DEMOTED - 1u))
	{
		if (lt_lights.demoted[at][0] == id[0] && lt_lights.demoted[at][1] == id[1])
			return 1;
	}
	return 0;
}

static void lt_demote(const uint32_t id[2])
{
	uint32_t at;

	if (!id[1] || lt_demoted(id))
		return;
	for (at = lt_id_hash(id, LT_DEMOTED); lt_lights.demoted[at][1]; at = (at + 1u) & (LT_DEMOTED - 1u))
		;
	lt_lights.demoted[at][0] = id[0];
	lt_lights.demoted[at][1] = id[1];
	lt_lights.demoted_count++;
}

static int lt_demoted_place(const uint32_t id[2])
{
	uint32_t at;

	if (lt_lights.demoted_place_count >= LT_DEMOTED / 4u * 3u)
		return 1;
	for (at = lt_id_hash(id, LT_DEMOTED); lt_lights.demoted_place[at][1]; at = (at + 1u) & (LT_DEMOTED - 1u))
	{
		if (lt_lights.demoted_place[at][0] == id[0] && lt_lights.demoted_place[at][1] == id[1])
			return 1;
	}
	return 0;
}

static void lt_demote_place(const uint32_t id[2])
{
	uint32_t at;

	if (!id[1] || lt_demoted_place(id))
		return;
	for (at = lt_id_hash(id, LT_DEMOTED); lt_lights.demoted_place[at][1]; at = (at + 1u) & (LT_DEMOTED - 1u))
		;
	lt_lights.demoted_place[at][0] = id[0];
	lt_lights.demoted_place[at][1] = id[1];
	lt_lights.demoted_place_count++;
}

static int lt_kind_or_gel_differs(const struct xgpu_stream_lt_light *a, const struct xgpu_stream_lt_light *b)
{
	return ((a->flags ^ b->flags) & XGPU_LT_LIGHT_FIXTURE_PLACEMENT) != 0u ||
		a->kind != b->kind || a->gel_slot != b->gel_slot || a->gel_tag != b->gel_tag;
}

/* (a power's or colour's words, a place's: the record's members that say
how much it emits, and where and how it is aimed) */
static int lt_power_differs(const struct xgpu_stream_lt_light *a, const struct xgpu_stream_lt_light *b)
{
	if ((a->flags ^ b->flags) & XGPU_LT_LIGHT_FIXTURE_PLACEMENT)
		return 1;
	if ((a->flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT) && (a->fixture_power_g != b->fixture_power_g ||
		a->fixture_power_b != b->fixture_power_b))
		return 1;
	/* angular_diameter holds fixture_power_r on a placement record. */
	return memcmp(a->power, b->power, sizeof(a->power)) || memcmp(a->color, b->color, sizeof(a->color)) ||
		a->power_scale != b->power_scale || a->angular_diameter != b->angular_diameter || a->kind != b->kind ||
		a->gel_slot != b->gel_slot || a->gel_tag != b->gel_tag;
}

static int lt_place_differs(const struct xgpu_stream_lt_light *a, const struct xgpu_stream_lt_light *b)
{
	return memcmp(a->position, b->position, sizeof(a->position)) || memcmp(a->forward, b->forward, sizeof(a->forward)) ||
		memcmp(a->up, b->up, sizeof(a->up)) || memcmp(a->left, b->left, sizeof(a->left)) ||
		memcmp(a->emitter, b->emitter, sizeof(a->emitter)) || a->emitter_radius != b->emitter_radius ||
		a->range != b->range || a->cone_inner != b->cone_inner || a->cone_outer != b->cone_outer ||
		((a->flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT) ? 0.0f : a->gel_width) !=
		((b->flags & XGPU_LT_LIGHT_FIXTURE_PLACEMENT) ? 0.0f : b->gel_width);
}

/* a window's new list (its kept lights, count) against the last (last_count
of them, in lt_lights.last): each light's SCENE_LIGHT_* bits */
static void lt_changes_make(int window, int last_count)
{
	const struct xgpu_stream_lt_light *now = lt_lights.lights[window];
	int count = lt_lights.counts[window], index;
	uint32_t at;

	/* (the last list's ids, each its index plus one, in a table at least
	twice as long) */
	if (lt_lights.slot_count < LT_SLOTS || lt_lights.slot_count < 2u * (uint32_t)last_count)
	{
		uint32_t size = LT_SLOTS, *slots;

		while (size < 2u * (uint32_t)last_count)
			size *= 2u;
		slots = realloc(lt_lights.slots, (size_t)size * sizeof(*slots));
		if (!slots)
			last_count = 0;
		else
		{
			lt_lights.slots = slots;
			lt_lights.slot_count = size;
		}
	}
	if (!lt_lights.slots)
		return;
	memset(lt_lights.slots, 0, (size_t)lt_lights.slot_count * sizeof(lt_lights.slots[0]));
	for (index = 0; index < last_count; index++)
	{
		for (at = lt_id_hash(lt_lights.last[index].id, lt_lights.slot_count); lt_lights.slots[at];
			at = (at + 1u) & (lt_lights.slot_count - 1u))
			;
		lt_lights.slots[at] = (uint32_t)(index + 1);
	}
	for (index = 0; index < count; index++)
	{
		const struct xgpu_stream_lt_light *light = &now[index], *was = NULL;
		uint32_t bits = 0;

		/* (an id the game made for this frame alone matches none) */
		if (!(light->flags & XGPU_LT_LIGHT_UNSTABLE_ID))
		{
			for (at = lt_id_hash(light->id, lt_lights.slot_count); lt_lights.slots[at];
				at = (at + 1u) & (lt_lights.slot_count - 1u))
			{
				const struct xgpu_stream_lt_light *other = &lt_lights.last[lt_lights.slots[at] - 1u];

				if (other->id[0] == light->id[0] && other->id[1] == light->id[1])
				{
					was = other;
					break;
				}
			}
		}
		if (!was)
			bits |= SCENE_LIGHT_NEW;
		else
		{
			if (lt_power_differs(light, was))
				bits |= SCENE_LIGHT_POWER;
			if (lt_place_differs(light, was))
				bits |= SCENE_LIGHT_PLACE;
		}
		if (light->flags & SCENE_LIGHT_STILL_FLAG)
		{
			if (bits & (SCENE_LIGHT_POWER | SCENE_LIGHT_PLACE))
				lt_demote(light->id);
			if ((bits & SCENE_LIGHT_PLACE) || (was && lt_kind_or_gel_differs(light, was)))
				lt_demote_place(light->id);
			bits |= lt_demoted(light->id) ? SCENE_LIGHT_DEMOTED : SCENE_LIGHT_STILL;
			if (lt_demoted_place(light->id))
				bits |= SCENE_LIGHT_DEMOTED_PLACE;
		}
		lt_lights.changes[window][index] = bits;
	}
	lt_lights.emitters_new[window] = lt_lights.emitter_version != lt_lights.emitter_version_seen[window];
	lt_lights.emitter_version_seen[window] = lt_lights.emitter_version;
}

const uint32_t *xgpu_vulkan_lt_light_changes(int window, int *count, uint32_t *frame, uint32_t *emitters_new)
{
	*count = 0;
	if (frame)
		*frame = 0;
	if (emitters_new)
		*emitters_new = 0;
	if (!lt_lights.on || window < 0 || window > 3)
		return NULL;
	*count = lt_lights.counts[window];
	if (frame)
		*frame = lt_lights.frames[window];
	if (emitters_new)
		*emitters_new = lt_lights.emitters_new[window];
	return lt_lights.changes[window];
}

int xgpu_vulkan_lt_light_still(int window, int index)
{
	return window >= 0 && window <= 3 && index >= 0 && index < lt_lights.counts[window] &&
		(lt_lights.changes[window][index] & SCENE_LIGHT_STILL) != 0;
}

void xgpu_vulkan_lt_lights_forget(void)
{
	int window;

	memset(lt_lights.demoted, 0, sizeof(lt_lights.demoted));
	lt_lights.demoted_count = 0;
	memset(lt_lights.demoted_place, 0, sizeof(lt_lights.demoted_place));
	lt_lights.demoted_place_count = 0;
	for (window = 0; window < 4; window++)
		lt_lights.fresh[window] = 1;
}

static struct
{
	int told, started;
} lt_level;

void xgpu_vulkan_lt_level_started_receive(void *context, int started)
{
	(void)context;
	lt_level.told = 1;
	lt_level.started = started;
}

int xgpu_vulkan_lt_level_started(void)
{
	return !lt_level.told || lt_level.started;
}

void xgpu_vulkan_lt_lights_receive(void *context, const struct xgpu_stream_lt_lights *record)
{
	(void)context;
	xgpu_vulkan_lt_lights_take(record->count ? host_pointer(record->lights) : NULL, record->count, record->window,
		record->frame);
}

void xgpu_vulkan_lt_lights_take(const struct xgpu_stream_lt_light *lights, uint32_t count, int window, uint32_t frame)
{
	struct
	{
		uint32_t count, frame;
	} list, *record = &list;

	list.count = count;
	list.frame = frame;
	/* (window -1: the pass turned off, port/linux/game/lt_lights.c) */
	if (window == -1)
	{
		if (lt_lights.on)
			host_logf(HOST_LOG_INFO, "vulkan: the light-transport pass turned off");
		lt_lights.on = 0;
		return;
	}
	if (!lt_lights.on)
		host_logf(HOST_LOG_INFO, "vulkan: the light-transport pass turned on (the game's light lists)");
	lt_lights.on = 1;
	/* (window -2: on, its lists to come, said as a map is prepared so that
	its shaders are the pass's variant: lt_lights.c's lt_lights_announce) */
	if (window < 0 || window > 3 || record->count > XGPU_STREAM_LT_LIGHTS_MAXIMUM || (record->count && !lights))
		return;
	{
		/* (the lights kept; the light sources' triangles, after them, taken
		into their set) */
		const struct xgpu_stream_lt_light *in = lights;
		uint32_t index;
		int kept = 0, last_count = lt_lights.fresh[window] ? 0 : lt_lights.counts[window];

		/* (room for every light the list has, in the window's lights and
		changes; the list before, for its changes: lt_changes_make) */
		if ((int)record->count > lt_lights.capacities[window])
		{
			int room = lt_lights.capacities[window] ? lt_lights.capacities[window] : 1024;
			struct xgpu_stream_lt_light *grown;
			uint32_t *changes;

			while (room < (int)record->count)
				room *= 2;
			grown = realloc(lt_lights.lights[window], (size_t)room * sizeof(*grown));
			if (grown)
				lt_lights.lights[window] = grown;
			changes = realloc(lt_lights.changes[window], (size_t)room * sizeof(*changes));
			if (changes)
				lt_lights.changes[window] = changes;
			if (!grown || !changes)
				return;
			lt_lights.capacities[window] = room;
		}
		if (last_count > lt_lights.last_capacity)
		{
			struct xgpu_stream_lt_light *grown = realloc(lt_lights.last, (size_t)lt_lights.capacities[window] *
				sizeof(*grown));

			if (!grown)
				last_count = 0;
			else
			{
				lt_lights.last = grown;
				lt_lights.last_capacity = lt_lights.capacities[window];
			}
		}
		if (last_count)
			memcpy(lt_lights.last, lt_lights.lights[window], (size_t)last_count * sizeof(lt_lights.last[0]));

		/* (room for every record as a lamp: the list's lamps all kept) */
		if ((int)record->count > lt_lights.lamp_capacities[window])
		{
			int room = lt_lights.lamp_capacities[window] ? lt_lights.lamp_capacities[window] : 512;
			struct xgpu_vulkan_lt_object_lamp *grown;

			while (room < (int)record->count)
				room *= 2;
			grown = realloc(lt_lights.lamps[window], (size_t)room * sizeof(*grown));
			if (!grown)
				return;
			lt_lights.lamps[window] = grown;
			lt_lights.lamp_capacities[window] = room;
		}
		lt_lights.has_default[window] = 0;
		int lamps = 0;

		for (index = 0; in && index < record->count; index++)
		{
			if (in[index].kind == XGPU_LT_LIGHT_EMITTER)
				lt_emitter_take(&in[index]);
			/* (the BSP's still lights: their set, not the list's) */
			else if (in[index].kind == XGPU_LT_LIGHT_STILL_SET)
				lt_still_head(&in[index]);
			else if (in[index].flags & XGPU_LT_LIGHT_SURVEYED)
				lt_still_take(&in[index]);
			else if (in[index].kind == XGPU_LT_LIGHT_DEFAULT_LIGHTING)
			{
				lt_lights.default_lighting[window] = in[index];
				lt_lights.has_default[window] = 1;
			}
			/* (an object's lamp: kept apart, never among the lights; lt2's
			objects' glows read them, xgpu_vulkan_lt2_lights.c) */
			else if (in[index].kind == XGPU_LT_LIGHT_OBJECT_EMITTER)
			{
				struct xgpu_vulkan_lt_object_lamp *out = &lt_lights.lamps[window][lamps++];

				memcpy(out->corners, in[index].position, sizeof(float) * 3);
				memcpy(out->corners + 3, in[index].forward, sizeof(float) * 3);
				memcpy(out->corners + 6, in[index].up, sizeof(float) * 3);
				memcpy(out->radiance, in[index].power, sizeof(out->radiance));
				out->owner = in[index].owner;
				out->two_sided = (in[index].flags & XGPU_LT_LAMP_TWO_SIDED) != 0;
				out->additive = (in[index].flags & XGPU_LT_LAMP_ADDITIVE) != 0;
				out->id = in[index].id[0];
			}
			else
				lt_lights.lights[window][kept++] = in[index];
		}
		lt_lights.counts[window] = kept;
		lt_lights.lamp_counts[window] = lamps;
		lt_changes_make(window, last_count);
		lt_lights.fresh[window] = 0;
	}
	lt_lights.frames[window] = record->frame;
	lt_lights.last_window = window;
	if (!lt_lights.received++)
		host_logf(HOST_LOG_INFO, "vulkan: light list received (%u lights, window %d)", record->count, window);
	if (!lt_lights.log_read)
	{
		const char *path = getenv("HALO_LT_LIGHTS_RECEIVED");

		lt_lights.log_read = 1;
		if (path && *path)
		{
			lt_lights.log = fopen(path, "wb");
			if (!lt_lights.log)
				host_logf(HOST_LOG_WARN, "vulkan: %s could not be written", path);
		}
	}
	if (lt_lights.log)
	{
		uint32_t head[3];

		head[0] = record->frame;
		head[1] = (uint32_t)window;
		head[2] = (uint32_t)lt_lights.counts[window];
		fwrite(head, sizeof(head), 1, lt_lights.log);
		if (lt_lights.counts[window])
			fwrite(lt_lights.lights[window], sizeof(struct xgpu_stream_lt_light), (size_t)lt_lights.counts[window],
				lt_lights.log);
		fflush(lt_lights.log);
	}
}

void xgpu_vulkan_lt_lights_reset(void)
{
	FILE *log = lt_lights.log;
	int log_read = lt_lights.log_read;

	int window;

	/* (as at the stream's start: no list received, the pass off until one
	comes, no light sources' set, no lamps; the log kept open, the lists'
	room let go) */
	for (window = 0; window < 4; window++)
	{
		free(lt_lights.lights[window]);
		free(lt_lights.changes[window]);
		free(lt_lights.lamps[window]);
	}
	free(lt_lights.last);
	free(lt_lights.slots);
	free(lt_lights.still_set);
	free(lt_lights.still_stage);
	free(lt_lights.still_stage_had);
	free(lt_lights.emitters);
	free(lt_lights.emitter_stage);
	free(lt_lights.emitter_stage_had);
	memset(&lt_lights, 0, sizeof(lt_lights));
	lt_lights.log = log;
	lt_lights.log_read = log_read;
}

const struct xgpu_stream_lt_light *xgpu_vulkan_lt_lights(int window, int *count, uint32_t *frame)
{
	if (window < 0 || window > 3 || !lt_lights.counts[window])
	{
		*count = 0;
		if (frame)
			*frame = window >= 0 && window <= 3 ? lt_lights.frames[window] : 0;
		return NULL;
	}
	*count = lt_lights.counts[window];
	if (frame)
		*frame = lt_lights.frames[window];
	return lt_lights.lights[window];
}

int xgpu_vulkan_lt_lights_window(void)
{
	return lt_lights.received ? lt_lights.last_window : -1;
}

int xgpu_vulkan_lt_lights_on(void)
{
	return lt_lights.on;
}

const struct xgpu_vulkan_lt_emitter *xgpu_vulkan_lt_emitters(int *count, int *groups, int *solved, int *version)
{
	if (!lt_lights.on || !lt_lights.emitter_whole)
	{
		*count = *groups = *solved = 0;
		*version = 0;
		return NULL;
	}
	*count = lt_lights.emitter_count;
	*groups = lt_lights.emitter_groups;
	*solved = lt_lights.emitter_solved;
	*version = lt_lights.emitter_version;
	return lt_lights.emitters;
}

int xgpu_vulkan_lt_default_lighting(int window, float ambient[3], float color[2][3], float direction[2][3])
{
	const struct xgpu_stream_lt_light *record;

	if (!lt_lights.on || window < 0 || window > 3 || !lt_lights.has_default[window])
		return 0;
	record = &lt_lights.default_lighting[window];
	memcpy(ambient, record->position, sizeof(float) * 3);
	memcpy(color[0], record->color, sizeof(float) * 3);
	memcpy(direction[0], record->forward, sizeof(float) * 3);
	memcpy(color[1], record->power, sizeof(float) * 3);
	memcpy(direction[1], record->up, sizeof(float) * 3);
	return 1;
}

const struct xgpu_vulkan_lt_object_lamp *xgpu_vulkan_lt_object_lamps(int window, int *count)
{
	if (!lt_lights.on || window < 0 || window > 3)
	{
		*count = 0;
		return NULL;
	}
	*count = lt_lights.lamp_counts[window];
	return lt_lights.lamps[window];
}
