/*
XGPU_VULKAN_LT2_LIGHTS.C

lt2, lane D: the frame's suns, changing lights and still lights, and the world
grid of the changing lights that can reach each place (xgpu_vulkan_lt2.h's
lane D; the layouts and the rules in xgpu_vulkan_lt2_lights_grid.h, whose .c
does the work without Vulkan). Read from what the game already sends: the
window's light list (xgpu_vulkan_lt_lights.h: its records, the classes and
changes of #1706) and the dynamic lights' block and cells (the flashlight's
cookie, the panels' mask). lt2 skips the old pass's frame, so its light table
is never made: the rows here are made as lt_table makes them, from the same
sources, with the same power, ranges, cones and gels.

The GPU reads them through lt/lt2_lights.glsl alone:
  LT2_IMAGE_LIGHTS      RGBA32F, LT2_LIGHT_TEXELS x LT2_LIGHT_ROWS: a light a row
  LT2_IMAGE_OWN_LIGHTS  RGBA32_UINT, LT2_GRID_WIDTH x LT2_GRID_HEIGHT: the grid's
                        entries, then the flashlight's cookie
  the lane's row of the uniforms: x the suns, y the changing lights' slots in
  use (the highest plus 1), z the still lights, w 1 where the cookie is there
Both images are kept between frames; each frame uploads the lights' rows in
use and the grid's entries that changed.

The cube gels the lights name are put in the hit set's gel entries
(xgpu_vulkan_rt_gels: set 1 binding 4), which the old pass's lt_table did.

THE LIGHT IN THE AIR (lt/lt2_lights_air.comp): the light grid the
transparents read (xgpu.h's XGPU_LT_GRID_*, the old pass's layout and
binding: xgpu_vulkan_lt_grid_set), so that a lit effect (smoke, dust, steam)
and a transparent the game lights by its model lighting take the scene's
light where they are (the suns through their shadows, lane G's probes'
still light, the changing lights near them) in place of the game's vertex
light; the draws' code is xgpu_spirv.c's as the old pass had it. Made each
frame after the lights; where it is not (no pipeline yet), none is bound and
the draws keep the classic light. HALO_LT2_AIR=0 (checking): none made.

HALO_LT2_LIGHTS_LOG=1 (checking): each second, the lights, the cells made, the
cells past the cap and the longest list.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_lights_grid.h"
#include "xgpu_vulkan_lt_lights.h"
#include "host.h"
#include "xgpu.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(struct xgpu_vulkan_lt2_light) == 4 * 4 * sizeof(float), "a light's record: 4 texels");
_Static_assert(LT2_SHAPE_POINT == LT2_LIGHT_POINT && LT2_SHAPE_SPOT == LT2_LIGHT_SPOT &&
	LT2_SHAPE_PANEL == LT2_LIGHT_PANEL && LT2_SHAPE_SUN == LT2_LIGHT_SUN, "the shapes");
_Static_assert(LT2_COOKIE_SIZE == XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE_SIZE, "the cookie's size");
_Static_assert(LT2_LIGHTS_MOST >= XGPU_DYNAMIC_LIGHTS_MAXIMUM, "a slot for every block row");
_Static_assert(XGPU_LT_GRID_WIDTH == 160 && XGPU_LT_GRID_HEIGHT == 90 && XGPU_LT_GRID_DEPTH == 64,
	"lt/lt2_lights_air.comp's AIR_*");

/* the light in the air's image (its slot) and its kernel's own (lane F's
two rows, which lt2_direct.glsl declares, then the output's corners) */
#define LT2_AIR_IMAGE (LT2_IMAGE_OWN_LIGHTS + 1)
#define LT2_AIR_KERNEL "lt2_lights_air.comp"
struct lt2_air_own
{
	uint32_t tiles[4], lists[4];
	int32_t corners[4];
};

static struct lt2_lights lt2_lights;

static struct
{
	int made, log_read, log;
	struct xgpu_vulkan_image *lights, *grid, *air;
	int air_read, air_on, air_said;
	struct xgpu_vulkan_lt2_light still[LT2_LIGHTS_SUNS + LT2_LIGHTS_STILL_MOST];
	int still_count, cookie;
	float said_at;
	int said_gels, said_range;
} lt2d;

/* a texel past the cells' grid (xgpu_vulkan_lt.c's lt_texel) */
static const unsigned char *lt2d_texel(const unsigned char *cells, int index)
{
	return cells + ((size_t)(XGPU_DYNAMIC_LIGHTS_GRID_X * XGPU_DYNAMIC_LIGHTS_GRID_Y * XGPU_DYNAMIC_LIGHTS_GRID_Z) +
		(size_t)index) * 16;
}

static int lt2d_gel_found(void *context, uint32_t texture)
{
	(void)context;
	return xgpu_vulkan_rt_gel_found(texture);
}

void xgpu_vulkan_lt2_lights_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_lights_input input;
	const struct xgpu_dynamic_lights_block *block = frame->block;
	uint32_t *lane = frame->common->lane[LT2_LANE_LIGHTS];
	int window = xgpu_vulkan_lt_lights_window(), count = 0, index;
	uint32_t emitters_new = 0;

	memset(lane, 0, sizeof(frame->common->lane[0]));
	if (!lt2d.made)
	{
		lt2_lights_reset(&lt2_lights);
		lt2d.made = 1;
	}
	if (!lt2d.log_read)
	{
		const char *given = getenv("HALO_LT2_LIGHTS_LOG");

		lt2d.log_read = 1;
		lt2d.log = given && atoi(given) > 0;
	}
	memset(&input, 0, sizeof(input));
	input.list = window >= 0 ? xgpu_vulkan_lt_lights(window, &input.listed, &input.list_frame) : NULL;
	if (input.list)
	{
		input.bits = xgpu_vulkan_lt_light_changes(window, &count, NULL, &emitters_new);
		if (count != input.listed)
			input.bits = NULL;
	}
	input.emitters_new = emitters_new != 0;
	if (block)
	{
		input.rows = (int)block->grid[0][3];
		input.rows = input.rows < 0 ? 0 : input.rows > XGPU_DYNAMIC_LIGHTS_MAXIMUM ? XGPU_DYNAMIC_LIGHTS_MAXIMUM :
			input.rows;
		input.position = (const float (*)[4])block->position;
		input.color = (const float (*)[4])block->color;
		input.cone = (const float (*)[4])block->cone;
	}
	if (frame->cells)
	{
		input.panels = (const uint32_t *)(const void *)lt2d_texel(frame->cells, XGPU_DYNAMIC_LIGHTS_PANELS);
		input.cookie = lt2d_texel(frame->cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE);
	}
	lt2d.cookie = input.cookie != NULL;
	memcpy(input.camera, frame->pass->camera[0], sizeof(input.camera));
	input.cut = frame->cut;
	input.gel_found = lt2d_gel_found;
	lt2_lights_frame(&lt2_lights, &input);
	/* (the gels named, in the hit set before any of the frame's kernels) */
	xgpu_vulkan_rt_gels(lt2_lights.gels);

	/* (the still lights for the bake: the suns, then the lights) */
	lt2d.still_count = 0;
	for (index = 0; index < lt2_lights.suns; index++)
		memcpy(&lt2d.still[lt2d.still_count++], lt2_lights.rows[index], sizeof(lt2d.still[0]));
	for (index = 0; index < lt2_lights.still_count; index++)
		memcpy(&lt2d.still[lt2d.still_count++], lt2_lights.rows[LT2_LIGHT_ROW_STILL + index], sizeof(lt2d.still[0]));

	lane[0] = (uint32_t)lt2_lights.suns;
	lane[1] = (uint32_t)lt2_lights.top;
	lane[2] = (uint32_t)lt2_lights.still_count;
	lane[3] = (uint32_t)lt2d.cookie;

	if (lt2_lights.gels_full_said && !lt2d.said_gels)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: more than 8 gels in a frame: a light waits for room");
		lt2d.said_gels = 1;
	}
	if (lt2_lights.range_said && !lt2d.said_range)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: a light of no range or longer than %.0f world units: listed to %.0f",
			(double)LT2_RANGE_MOST, (double)LT2_RANGE_MOST);
		lt2d.said_range = 1;
	}
	if (lt2d.log && (frame->seconds - lt2d.said_at >= 1.0f || frame->seconds < lt2d.said_at))
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: lights: %d suns, %d changing (slots to %d), %d still; %d cells made, "
			"%d past %d lights, the longest %d; %d changes for the bake", lt2_lights.suns, lt2_lights.changing,
			lt2_lights.top, lt2_lights.still_count, lt2_lights.cells_made, lt2_lights.cells_over, LT2_CELL_CAP,
			lt2_lights.longest, lt2_lights.changed_count);
		lt2d.said_at = frame->seconds;
	}
}

static struct xgpu_vulkan_image *lt2d_image(uint8_t format, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

/* the light in the air (lt/lt2_lights_air.comp), bound for the draws as
the light grid; none bound where it is not made */
static void lt2d_air(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_air_own own;
	uint32_t groups[3];
	int written = LT2_AIR_IMAGE;

	if (!lt2d.air_read)
	{
		const char *given = getenv("HALO_LT2_AIR");

		lt2d.air_read = 1;
		lt2d.air_on = !given || atoi(given) != 0;
	}
	if (!lt2d.air_on)
		return;
	lt2d.air = xgpu_vulkan_lt2_image(lt2d.air, XGPU_VULKAN_FORMAT_RGBA32F, 2 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_ROWS);
	if (!lt2d.air)
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_AIR_IMAGE, lt2d.air);
	memset(&own, 0, sizeof(own));
	memcpy(own.corners, frame->pass->corners, sizeof(own.corners));
	groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
	groups[1] = (XGPU_LT_GRID_ROWS + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, LT2_AIR_KERNEL, groups, &own, sizeof(own), &written, 1))
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	xgpu_vulkan_lt_grid_set(lt2d.air);
	if (!lt2d.air_said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light in the air (%dx%dx%d cells) lights the transparents",
			XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT, XGPU_LT_GRID_DEPTH);
	lt2d.air_said = 1;
}

void xgpu_vulkan_lt2_lights_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_lights_region regions[LT2_REGIONS_MOST];
	int count, index;

	if (!lt2d.made)
		return;
	if (!lt2d.lights)
		lt2d.lights = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32F, LT2_LIGHT_TEXELS, LT2_LIGHT_ROWS);
	if (!lt2d.grid)
	{
		lt2d.grid = lt2d_image(XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_GRID_WIDTH, LT2_GRID_HEIGHT);
		/* (a new image: all of it, its texels' first) */
		lt2_lights.all_dirty = 1;
	}
	if (!lt2d.lights || !lt2d.grid)
	{
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	if (lt2_lights.light_rows[1] > 0)
		xgpu_vulkan_image_upload(lt2d.lights, 0, 0, 0, 0, 0, LT2_LIGHT_TEXELS, (uint32_t)lt2_lights.light_rows[1], 1,
			lt2_lights.rows, LT2_LIGHT_TEXELS * 16, LT2_LIGHT_TEXELS * 16 * (uint32_t)lt2_lights.light_rows[1]);
	count = lt2_lights_regions(&lt2_lights, regions, LT2_REGIONS_MOST);
	for (index = 0; index < count; index++)
	{
		const struct lt2_lights_region *region = &regions[index];

		xgpu_vulkan_image_upload(lt2d.grid, 0, 0, region->x, region->y, 0, region->width, region->height, 1,
			lt2_lights.grid[region->y][region->x], LT2_GRID_WIDTH * 16, LT2_GRID_WIDTH * 16 * region->height);
	}
	frame->lights = lt2d.lights;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_LIGHTS, lt2d.lights);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_LIGHTS, lt2d.grid);
	lt2d_air(frame);
}

int xgpu_vulkan_lt2_lights_still(const struct xgpu_vulkan_lt2_light **lights)
{
	*lights = lt2d.still_count ? lt2d.still : NULL;
	return lt2d.still_count;
}

int xgpu_vulkan_lt2_lights_changed(const float (**boxes)[2][3])
{
	*boxes = lt2_lights.changed_count ? (const float (*)[2][3])lt2_lights.changed : NULL;
	return lt2_lights.changed_count;
}

/* (a map let go of: the still lights forgotten, their boxes the next frame's
changes. Not in the contract's header: for the frame lane to call where
xgpu_vulkan_rt.c calls xgpu_vulkan_lt_lights_forget; without it, a map's
change is seen from the light list, lt2_still_take) */
void xgpu_vulkan_lt2_lights_forget(void)
{
	if (lt2d.made)
		lt2_lights_forget(&lt2_lights);
}
