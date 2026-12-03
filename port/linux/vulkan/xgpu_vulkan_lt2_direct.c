/*
XGPU_VULKAN_LT2_DIRECT.C

lt2, lane F: the suns' and the changing lights' direct light
(xgpu_vulkan_lt2.h's lane F, docs/lt2.md, lt/lt2_direct.glsl). Three
kernels a frame:

  lt2_tiles.comp       a work group a 16 x 16 tile: the tile's lights (its
                       pixels' cluster lists merged, culled against the box
                       of its surface points, ordered by their light there);
                       the tiles with nothing to trace written at once, the
                       others put in the suns' list or the lights' list
  lt2_direct_sun.comp  the suns' list's tiles: the suns' rays alone
  lt2_direct.comp      the lights' list's tiles: the suns' rays and a ray a
                       light up to the cap, one more past it

The two lists' counts are the GPU's own (the tiles kernel counts them into
the dispatches' words), so each list's kernel is launched by an indirect
dispatch over its tiles only: a kernel a case, not one kernel that branches
on the tile's kind.
*/

#include "xgpu_vulkan_lt2.h"

#include <stddef.h>
#include <string.h>

/* (lt/lt2_direct.glsl's LT2_TILE, LT2_TILE_WORDS) */
#define LT2_DIRECT_TILE 16u
#define LT2_DIRECT_TILE_WORDS 64u
/* the buffer's words: the two dispatches' (0-2, 4-6), then the suns'
list, the lights' list (a word a tile each), then the tiles' records */
#define LT2_DIRECT_HEADER_WORDS 8u
/* the tiles the buffer has room for at the least: a 4K frame's (the
backend has no way to let a device buffer go, so a larger frame's
replaces it and the old one is kept) */
#define LT2_DIRECT_TILES_LEAST ((3840u / LT2_DIRECT_TILE) * (2160u / LT2_DIRECT_TILE))

/* the kernels' own (lt/lt2_direct.glsl's LT2_OWN) */
struct lt2_direct_own
{
	uint32_t tiles[4];
	uint32_t lists[4];
};

static struct
{
	struct xgpu_vulkan_image *image;
	struct xgpu_vulkan_buffer *buffer;
	uint32_t room;
} lt2_direct;

void xgpu_vulkan_lt2_direct_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	/* (no row of the uniforms: the kernels' own carry the layout) */
	memset(frame->common->lane[LT2_LANE_DIRECT], 0, sizeof(frame->common->lane[0]));
}

/* the buffer with room for tiles tiles */
static int lt2_direct_room(uint32_t tiles)
{
	struct xgpu_vulkan_buffer *buffer;

	if (lt2_direct.buffer && lt2_direct.room >= tiles)
		return 1;
	if (tiles < LT2_DIRECT_TILES_LEAST)
		tiles = LT2_DIRECT_TILES_LEAST;
	buffer = xgpu_vulkan_lt2_buffer((LT2_DIRECT_HEADER_WORDS + (2u + LT2_DIRECT_TILE_WORDS) * tiles) * 4u);
	if (!buffer)
		return 0;
	lt2_direct.buffer = buffer;
	lt2_direct.room = tiles;
	return 1;
}

void xgpu_vulkan_lt2_direct_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_direct_own own;
	uint32_t groups[3], across, down, tiles;
	int written[2];

	frame->direct = NULL;
	across = ((uint32_t)(frame->rectangle[2] - frame->rectangle[0]) + LT2_DIRECT_TILE - 1u) / LT2_DIRECT_TILE;
	down = ((uint32_t)(frame->rectangle[3] - frame->rectangle[1]) + LT2_DIRECT_TILE - 1u) / LT2_DIRECT_TILE;
	tiles = across * down;
	lt2_direct.image = xgpu_vulkan_lt2_image(lt2_direct.image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width,
		frame->height);
	if (!lt2_direct.image || !tiles || !lt2_direct_room(tiles))
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_DIRECT, lt2_direct.image);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT, lt2_direct.buffer);

	memset(&own, 0, sizeof(own));
	own.tiles[0] = across;
	own.tiles[1] = down;
	own.lists[0] = LT2_DIRECT_HEADER_WORDS;
	own.lists[1] = LT2_DIRECT_HEADER_WORDS + tiles;
	own.lists[2] = LT2_DIRECT_HEADER_WORDS + 2u * tiles;

	/* the dispatches' words: no tiles yet, 1 x 1 groups each */
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_DIRECT, 0, LT2_DIRECT_HEADER_WORDS * 4u, 1u);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_DIRECT, 0, 4u, 0u);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_DIRECT, 16u, 4u, 0u);

	groups[0] = across;
	groups[1] = down;
	groups[2] = 1;
	written[0] = LT2_IMAGE_DIRECT;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT);
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_tiles.comp", groups, &own, sizeof(own), written, 2))
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_DIRECT, NULL);
		return;
	}
	/* (the heat map's view is the tiles kernel's alone: it fills no list) */
	if (xgpu_vulkan_lt2_view() != LT2_VIEW_LIGHTS)
	{
		int ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_sun.comp", LT2_BUFFER_OWN_DIRECT, 0, &own,
			sizeof(own), written, 1);

		ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct.comp", LT2_BUFFER_OWN_DIRECT, 16u, &own,
			sizeof(own), written, 1) && ok;
		/* (a kernel not made yet leaves its tiles unwritten: the image not
		read this frame) */
		if (!ok)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_DIRECT, NULL);
			return;
		}
	}
	frame->direct = lt2_direct.image;
}

void xgpu_vulkan_lt2_direct_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_tiles.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_direct_sun.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_direct.comp");
}
