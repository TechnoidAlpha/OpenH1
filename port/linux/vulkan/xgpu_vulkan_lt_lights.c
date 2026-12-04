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
(xgpu_vulkan_lt_emitters).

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
power of two, at least twice the most lights) */
#define LT_DEMOTED 2048u
#define LT_SLOTS 2048u

static struct
{
	struct xgpu_stream_lt_light lights[4][XGPU_STREAM_LT_LIGHTS_MAXIMUM];
	int counts[4];
	uint32_t frames[4];
	int received, last_window;
	/* the pass on: a list received, none saying it is off since */
	int on;
	int log_read;
	FILE *log;
	/* the light sources' set: its generation (0 none), triangles and
	groups, whether solved, each triangle (had: come), how many have come,
	and its number (counted up each time a set is whole) */
	uint32_t emitter_generation;
	int emitter_count, emitter_groups, emitter_solved, emitter_had_count, emitter_version, emitter_whole;
	struct xgpu_vulkan_lt_emitter emitters[XGPU_VULKAN_LT_EMITTERS_MAXIMUM];
	/* each window's last list's BSP default lighting (XGPU_LT_LIGHT_DEFAULT
	_LIGHTING: its record as sent), whether it had one */
	struct xgpu_stream_lt_light default_lighting[4];
	int has_default[4];
	unsigned char emitter_had[XGPU_VULKAN_LT_EMITTERS_MAXIMUM];
	/* each window's last list's changes (SCENE_LIGHT_* bits, by the kept
	lights' order), whether its list made the light sources' set whole
	again, and the set's number it last saw; the lights demoted from still
	(their ids, open addressing by id: id[1] 0 empty, which no light's is) */
	uint32_t changes[4][XGPU_STREAM_LT_LIGHTS_MAXIMUM];
	uint32_t emitters_new[4];
	int emitter_version_seen[4];
	uint32_t demoted[LT_DEMOTED][2];
	uint32_t demoted_count;
	/* (each window's next list the first of a map: compared with none, its
	lights all new, none demoted: a list of the map before holds the same
	ids, a sun's its sky's index, with that map's values) */
	int fresh[4];
	/* (a window's list before this one, for the comparison) */
	struct xgpu_stream_lt_light last[XGPU_STREAM_LT_LIGHTS_MAXIMUM];
	uint16_t slots[LT_SLOTS];
	/* each window's last list's object lamps (its own frame's whole: lt2's
	objects' glows, xgpu_vulkan_lt_object_lamps) */
	struct xgpu_vulkan_lt_object_lamp lamps[4][XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM];
	int lamp_counts[4];
} lt_lights;

/* a light source's triangle into the set (a new generation starts it again) */
static void lt_emitter_take(const struct xgpu_stream_lt_light *light)
{
	uint32_t generation = light->id[1] & 0xffffffu, index = light->id[0];
	int count = (int)light->object, groups = (int)light->owner;
	struct xgpu_vulkan_lt_emitter *out;

	if (count <= 0 || count > XGPU_VULKAN_LT_EMITTERS_MAXIMUM || groups <= 0 || index >= (uint32_t)count ||
		light->gel_slot < 0 || light->gel_slot >= groups)
		return;
	if (generation != lt_lights.emitter_generation || count != lt_lights.emitter_count ||
		groups != lt_lights.emitter_groups)
	{
		lt_lights.emitter_generation = generation;
		lt_lights.emitter_count = count;
		lt_lights.emitter_groups = groups;
		lt_lights.emitter_had_count = 0;
		lt_lights.emitter_whole = 0;
		memset(lt_lights.emitter_had, 0, sizeof(lt_lights.emitter_had));
	}
	lt_lights.emitter_solved = (light->flags & XGPU_LT_LIGHT_EMITTER_SOLVED) != 0;
	out = &lt_lights.emitters[index];
	memcpy(out->corners, light->position, sizeof(float) * 3);
	memcpy(out->corners + 3, light->forward, sizeof(float) * 3);
	memcpy(out->corners + 6, light->up, sizeof(float) * 3);
	memcpy(out->radiance, light->power, sizeof(out->radiance));
	out->group = light->gel_slot;
	if (!lt_lights.emitter_had[index])
	{
		lt_lights.emitter_had[index] = 1;
		if (++lt_lights.emitter_had_count == count)
		{
			lt_lights.emitter_whole = 1;
			lt_lights.emitter_version++;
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

/* (a power's or colour's words, a place's: the record's members that say
how much it emits, and where and how it is aimed) */
static int lt_power_differs(const struct xgpu_stream_lt_light *a, const struct xgpu_stream_lt_light *b)
{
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
		a->gel_width != b->gel_width;
}

/* a window's new list (its kept lights, count) against the last (last_count
of them, in lt_lights.last): each light's SCENE_LIGHT_* bits */
static void lt_changes_make(int window, int last_count)
{
	const struct xgpu_stream_lt_light *now = lt_lights.lights[window];
	int count = lt_lights.counts[window], index;
	uint32_t at;

	/* (the last list's ids, each its index plus one) */
	memset(lt_lights.slots, 0, sizeof(lt_lights.slots));
	for (index = 0; index < last_count; index++)
	{
		for (at = lt_id_hash(lt_lights.last[index].id, LT_SLOTS); lt_lights.slots[at]; at = (at + 1u) & (LT_SLOTS - 1u))
			;
		lt_lights.slots[at] = (uint16_t)(index + 1);
	}
	for (index = 0; index < count; index++)
	{
		const struct xgpu_stream_lt_light *light = &now[index], *was = NULL;
		uint32_t bits = 0;

		/* (an id the game made for this frame alone matches none) */
		if (!(light->flags & XGPU_LT_LIGHT_UNSTABLE_ID))
		{
			for (at = lt_id_hash(light->id, LT_SLOTS); lt_lights.slots[at]; at = (at + 1u) & (LT_SLOTS - 1u))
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
			bits |= lt_demoted(light->id) ? SCENE_LIGHT_DEMOTED : SCENE_LIGHT_STILL;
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
	for (window = 0; window < 4; window++)
		lt_lights.fresh[window] = 1;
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

		/* (the list before, for its changes: lt_changes_make) */
		if (last_count)
			memcpy(lt_lights.last, lt_lights.lights[window], (size_t)last_count * sizeof(lt_lights.last[0]));

		lt_lights.has_default[window] = 0;
		int lamps = 0;

		for (index = 0; in && index < record->count; index++)
		{
			if (in[index].kind == XGPU_LT_LIGHT_EMITTER)
				lt_emitter_take(&in[index]);
			else if (in[index].kind == XGPU_LT_LIGHT_DEFAULT_LIGHTING)
			{
				lt_lights.default_lighting[window] = in[index];
				lt_lights.has_default[window] = 1;
			}
			/* (an object's lamp: kept apart, never among the lights; lt2's
			objects' glows read them, xgpu_vulkan_lt2_lights.c) */
			else if (in[index].kind == XGPU_LT_LIGHT_OBJECT_EMITTER)
			{
				struct xgpu_vulkan_lt_object_lamp *out;

				if (lamps >= XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM)
					continue;
				out = &lt_lights.lamps[window][lamps++];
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

	/* (as at the stream's start: no list received, the pass off until one
	comes, no light sources' set, no lamps; the log kept open) */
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
