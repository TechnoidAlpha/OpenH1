/* The light-transport pass's lights' changes and still class (port/linux/vulkan/xgpu_vulkan_lt_lights.c, #1699):
each list compared with the window's list before it by id, a light the game classed still demoted only when seen
to change within a map, and a map's first list compared with none (a sun of the map before holds the same id with
that map's values). */

#include "harness.h"

#include <stdint.h>

/* (the backend's host, as far as the file uses it) */
enum { HOST_LOG_INFO, HOST_LOG_WARN };
static void host_logf(int level, const char *format, ...)
{
	(void)level;
	(void)format;
}
#define host_pointer(address) ((void *)(uintptr_t)(address))

#include "decls.inc"
#include "under_test.inc"

static struct xgpu_stream_lt_light sun(float power)
{
	struct xgpu_stream_lt_light light;

	memset(&light, 0, sizeof(light));
	/* (a sun's id: its sky's index and its own, XGPU_LT_LIGHT_SOURCE_SUN) */
	light.id[0] = 0;
	light.id[1] = (uint32_t)XGPU_LT_LIGHT_SOURCE_SUN << 24;
	light.kind = XGPU_LT_LIGHT_DIRECTIONAL;
	light.flags = XGPU_LT_LIGHT_LIGHTMAP_DIRECT | XGPU_LT_LIGHT_STILL;
	light.forward[2] = 1.0f;
	light.power[0] = light.power[1] = light.power[2] = power;
	light.gel_slot = light.gel_tag = -1;
	return light;
}

static uint32_t bits_of_first(void)
{
	int count;
	const uint32_t *bits = xgpu_vulkan_lt_light_changes(0, &count, NULL, NULL);

	CHECK(bits && count == 1, "no list kept (%d lights)", count);
	return bits[0];
}

/* the same sun frame after frame: still, never changed */
static void case_steady(void)
{
	struct xgpu_stream_lt_light light = sun(3.0f);
	uint32_t frame, bits;

	for (frame = 1; frame <= 5; frame++)
	{
		xgpu_vulkan_lt_lights_take(&light, 1, 0, frame);
		bits = bits_of_first();
		CHECK(bits & SCENE_LIGHT_STILL, "frame %u: a sun that never changed not still (bits %x)", frame, bits);
		CHECK(!(bits & (SCENE_LIGHT_DEMOTED | SCENE_LIGHT_POWER | SCENE_LIGHT_PLACE)),
			"frame %u: a sun that never changed seen changing (bits %x)", frame, bits);
		CHECK(frame == 1 ? (bits & SCENE_LIGHT_NEW) != 0 : !(bits & SCENE_LIGHT_NEW), "frame %u: new %x", frame, bits);
	}
}

/* a map's sun, then another map's (the same id, another power) after the map is let go of: new, still */
static void case_map_change(void)
{
	struct xgpu_stream_lt_light first = sun(3.0f), next = sun(7.0f);
	uint32_t bits;

	xgpu_vulkan_lt_lights_take(&first, 1, 0, 1);
	xgpu_vulkan_lt_lights_take(&first, 1, 0, 2);
	xgpu_vulkan_lt_lights_forget();
	xgpu_vulkan_lt_lights_take(&next, 1, 0, 3);
	bits = bits_of_first();
	CHECK((bits & SCENE_LIGHT_NEW) && (bits & SCENE_LIGHT_STILL) && !(bits & SCENE_LIGHT_DEMOTED),
		"the next map's sun compared with the last map's (bits %x): demoted for a change it never made", bits);
	xgpu_vulkan_lt_lights_take(&next, 1, 0, 4);
	bits = bits_of_first();
	CHECK((bits & SCENE_LIGHT_STILL) && !(bits & (SCENE_LIGHT_NEW | SCENE_LIGHT_DEMOTED)), "next frame: bits %x", bits);
}

/* a light classed still whose power changes within a map: demoted, and stays so */
static void case_demoted(void)
{
	struct xgpu_stream_lt_light light = sun(3.0f);
	uint32_t bits;

	xgpu_vulkan_lt_lights_take(&light, 1, 0, 1);
	light.power[1] = 2.0f;
	xgpu_vulkan_lt_lights_take(&light, 1, 0, 2);
	bits = bits_of_first();
	CHECK((bits & SCENE_LIGHT_POWER) && (bits & SCENE_LIGHT_DEMOTED) && !(bits & SCENE_LIGHT_STILL),
		"a still light's power changed: bits %x", bits);
	xgpu_vulkan_lt_lights_take(&light, 1, 0, 3);
	bits = bits_of_first();
	CHECK((bits & SCENE_LIGHT_DEMOTED) && !(bits & (SCENE_LIGHT_STILL | SCENE_LIGHT_POWER)),
		"demoted, then unchanged: bits %x (the demotion is for the map)", bits);
}

int main(int argc, char **argv)
{
	CHECK(argc == 2, "usage: %s <case>", argv[0]);
	if (!strcmp(argv[1], "steady"))
		case_steady();
	else if (!strcmp(argv[1], "map_change"))
		case_map_change();
	else if (!strcmp(argv[1], "demoted"))
		case_demoted();
	else
		CHECK(0, "no case %s", argv[1]);
	return 0;
}
