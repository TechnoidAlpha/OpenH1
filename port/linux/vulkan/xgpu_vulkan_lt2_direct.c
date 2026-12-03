/*
XGPU_VULKAN_LT2_DIRECT.C

lt2, lane F: the suns' and the changing lights' direct light and their
highlights (xgpu_vulkan_lt2.h's lane F, docs/lt2.md, lt/lt2_direct.glsl).
The kernels a frame:

  lt2_tiles.comp       a work group a 16 x 16 tile: it sorts the tile into
                       the lights' list (a pixel's own cell lists a changing
                       light) or the suns' (a sun reaches it); a tile with
                       nothing to trace written at once (the
                       HALO_LT2_VIEW=lights heat map its alone)
  lt2_direct_sun.comp  the tiles a sun reaches and no changing light: the
                       base, each pixel's suns' rays, the wide suns'
                       highlight and the still lamps' (lt/lt2_direct_suns.glsl)
  lt2_direct.comp      the tiles changing lights reach: the base and each
                       pixel's own cell's changing lights at once, a ray a
                       light by a smooth share, their highlight
                       (LT2_IMAGE_SHINE)

That is the single path. Where the RADV forms are taken (AMD's), the split:
the suns' base at every tile a sun or a light reaches
(lt2_direct_sun_plain.comp, lt2_direct_sun.comp at the weapon's tiles), then
the changing lights added onto it by a kernel for each kind of tile
(lt2_direct_plain.comp: no weapon's pixel, no highlight; _shine: no
weapon's pixel; _full), each with only the code it needs, so fewer
registers (RDNA 3.5's 8 waves at 128 VGPRs; lt/lt2_direct_lights.glsl). The
same light either way; NVIDIA is faster with one dispatch.

The still lamps' highlight goes apart from LT2_IMAGE_SHINE, in the lane's
slot LT2_IMAGE_OWN_DIRECT + 1 (the final scales it by the movers' a), where
the bake holds lamps' light (lane C's still image and still direction: a
lobe toward their dominant direction, no ray); lane H's reflections bring
back the rest of the still light.

The lists' counts are the GPU's own (the tiles kernel counts them into the
dispatches' words), so each list's kernel is launched by an indirect
dispatch over its tiles only: a kernel a case, not one kernel that branches
on the tile's kind.

The suns at the output's resolution (the lighting scale above 1: native 4K
lit at 1080p, whose upsampled sun shadows' edges are the lighting's): with
xgpu_vulkan_lt2_direct_suns_full_set(1) (or HALO_LT2_SUNS_FULL=1) the
lighting's kernels leave the suns out (the lane's row, x 1) and
xgpu_vulkan_lt2_direct_suns_full, called by the frame lane once the full
slots are set and before its upsample, traces them a ray an output pixel
(lt2_direct_sun_full.comp) into LT2_IMAGE_OWN_DIRECT at the output's size,
whose rgb the upsample adds to the diffuse light.
*/

#include "xgpu_vulkan_lt2.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* (lt/lt2_direct.glsl's LT2_TILE, LT2_TILE_WORDS) */
#define LT2_DIRECT_TILE 16u
#define LT2_DIRECT_TILE_WORDS 64u
/* the buffer's words: the five dispatches' (0-2 the suns', 4-6 the plain
lights', 8-10 the shine lights', 12-14 the full lights', 16-18 the weapon
suns'), then the suns' list, the plain lights' list, the tiles' records
(the heat map's), the shine list, the full list and the weapon suns' list
(a word a tile each but the records) */
#define LT2_DIRECT_HEADER_WORDS 20u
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
	/* the suns at the output's resolution: asked for (-1 not yet read
	from HALO_LT2_SUNS_FULL), and this frame */
	int suns_full, suns_full_now;
	struct xgpu_vulkan_image *full;
	/* the changing lights' highlight (LT2_IMAGE_SHINE, written by the
	same kernels as the direct image); HALO_LT2_DIRECT_DEBUG's view (-1 not
	read yet; LT2_DIRECT_DEBUG_*) */
	struct xgpu_vulkan_image *shine;
	int debug;
	/* the still lamps' highlight apart (LT2_DIRECT_IMAGE_STILL_SHINE) */
	struct xgpu_vulkan_image *still_shine;
} lt2_direct = { NULL, NULL, 0, -1, 0, NULL, NULL, -1, NULL };

/* the lane's own slot of the still lamps' highlight (lt/lt2_direct.glsl's
LT2_IMAGE_DIRECT_STILL_SHINE): RGBA16F at the lighting's size, in
LT2_IMAGE_SHINE's units, kept apart from it so that the final takes the
objects' shadows on the still light (the movers' a) off it */
#define LT2_DIRECT_IMAGE_STILL_SHINE (LT2_IMAGE_OWN_DIRECT + 1)

/* HALO_LT2_DIRECT_DEBUG (lt/lt2_direct.glsl's LT2_DIRECT_DEBUG_*): "shine"
the changing lights' highlight shown in the direct image's rgb (seen with
HALO_LT2_VIEW=direct) */
enum { LT2_DIRECT_DEBUG_NONE, LT2_DIRECT_DEBUG_SHINE };

void xgpu_vulkan_lt2_direct_suns_full_set(int on)
{
	lt2_direct.suns_full = on != 0;
}

/* the split kernels (a kernel for each kind of tile, the suns' base apart:
fewer registers, AMD's occupancy) where the RADV forms are taken, as
xgpu_vulkan_lt2_kernel takes them (the capabilities' ray_query_proceed_first);
elsewhere the single path (NVIDIA's: one dispatch faster, its registers
plenty), lt2_direct.comp the suns and the changing lights at once. The same
light either way (lt/lt2_direct_lights.glsl) */
static int lt2_direct_split(void)
{
	struct xgpu_vulkan_capabilities capabilities;

	xgpu_vulkan_capabilities(&capabilities);
	return capabilities.ray_query_proceed_first != 0;
}

void xgpu_vulkan_lt2_direct_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	if (lt2_direct.suns_full < 0)
	{
		const char *given = getenv("HALO_LT2_SUNS_FULL");

		lt2_direct.suns_full = given && atoi(given) > 0;
	}
	if (lt2_direct.debug < 0)
	{
		const char *given = getenv("HALO_LT2_DIRECT_DEBUG");

		lt2_direct.debug = given && !strcmp(given, "shine") ? LT2_DIRECT_DEBUG_SHINE : LT2_DIRECT_DEBUG_NONE;
	}
	/* (the lane's row, lt/lt2_direct.glsl's: x 1 the suns traced at the
	output's resolution, not by the lighting's kernels; the rest the
	kernels' own; y the debug view, HALO_LT2_DIRECT_DEBUG; z 1 the split
	kernels, lt2_direct_split) */
	lt2_direct.suns_full_now = lt2_direct.suns_full && frame->scale > 1 &&
		xgpu_vulkan_lt2_view() != LT2_VIEW_LIGHTS;
	memset(frame->common->lane[LT2_LANE_DIRECT], 0, sizeof(frame->common->lane[0]));
	frame->common->lane[LT2_LANE_DIRECT][0] = (uint32_t)lt2_direct.suns_full_now;
	frame->common->lane[LT2_LANE_DIRECT][1] = (uint32_t)lt2_direct.debug;
	frame->common->lane[LT2_LANE_DIRECT][2] = (uint32_t)lt2_direct_split();
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_direct_suns_full(struct xgpu_vulkan_lt2_frame *frame)
{
	struct
	{
		int32_t full_corners[4];
		int32_t full_rectangle[4];
	} own;
	uint32_t groups[3];
	int written = LT2_IMAGE_OWN_DIRECT;

	if (!lt2_direct.suns_full_now)
		return NULL;
	lt2_direct.full = xgpu_vulkan_lt2_image(lt2_direct.full, XGPU_VULKAN_FORMAT_RGBA16F, frame->full_width,
		frame->full_height);
	if (!lt2_direct.full)
		return NULL;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_DIRECT, lt2_direct.full);
	memcpy(own.full_corners, frame->pass->corners, sizeof(own.full_corners));
	memcpy(own.full_rectangle, frame->full_rectangle, sizeof(own.full_rectangle));
	groups[0] = (uint32_t)(frame->full_rectangle[2] - frame->full_rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->full_rectangle[3] - frame->full_rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_direct_sun_full.comp", groups, &own, sizeof(own), &written, 1))
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_DIRECT, NULL);
		return NULL;
	}
	return lt2_direct.full;
}

/* the buffer with room for tiles tiles */
static int lt2_direct_room(uint32_t tiles)
{
	struct xgpu_vulkan_buffer *buffer;

	if (lt2_direct.buffer && lt2_direct.room >= tiles)
		return 1;
	if (tiles < LT2_DIRECT_TILES_LEAST)
		tiles = LT2_DIRECT_TILES_LEAST;
	buffer = xgpu_vulkan_lt2_buffer((LT2_DIRECT_HEADER_WORDS + (5u + LT2_DIRECT_TILE_WORDS) * tiles) * 4u);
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
	int written[4], list;

	frame->direct = NULL;
	across = ((uint32_t)(frame->rectangle[2] - frame->rectangle[0]) + LT2_DIRECT_TILE - 1u) / LT2_DIRECT_TILE;
	down = ((uint32_t)(frame->rectangle[3] - frame->rectangle[1]) + LT2_DIRECT_TILE - 1u) / LT2_DIRECT_TILE;
	tiles = across * down;
	lt2_direct.image = xgpu_vulkan_lt2_image(lt2_direct.image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width,
		frame->height);
	lt2_direct.shine = xgpu_vulkan_lt2_image(lt2_direct.shine, XGPU_VULKAN_FORMAT_RGBA16F, frame->width,
		frame->height);
	lt2_direct.still_shine = xgpu_vulkan_lt2_image(lt2_direct.still_shine, XGPU_VULKAN_FORMAT_RGBA16F, frame->width,
		frame->height);
	if (!lt2_direct.image || !lt2_direct.shine || !lt2_direct.still_shine || !tiles || !lt2_direct_room(tiles))
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_DIRECT, lt2_direct.image);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SHINE, lt2_direct.shine);
	xgpu_vulkan_lt2_set_image(frame, LT2_DIRECT_IMAGE_STILL_SHINE, lt2_direct.still_shine);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_DIRECT, lt2_direct.buffer);

	memset(&own, 0, sizeof(own));
	own.tiles[0] = across;
	own.tiles[1] = down;
	own.lists[0] = LT2_DIRECT_HEADER_WORDS;
	own.lists[1] = LT2_DIRECT_HEADER_WORDS + tiles;
	own.lists[2] = LT2_DIRECT_HEADER_WORDS + 2u * tiles;
	own.lists[3] = LT2_DIRECT_HEADER_WORDS + (2u + LT2_DIRECT_TILE_WORDS) * tiles;
	own.tiles[2] = LT2_DIRECT_HEADER_WORDS + (3u + LT2_DIRECT_TILE_WORDS) * tiles;
	own.tiles[3] = LT2_DIRECT_HEADER_WORDS + (4u + LT2_DIRECT_TILE_WORDS) * tiles;

	/* the dispatches' words: no tiles yet, 1 x 1 groups each */
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_DIRECT, 0, LT2_DIRECT_HEADER_WORDS * 4u, 1u);
	for (list = 0; list < 5; list++)
		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_DIRECT, (uint32_t)list * 16u, 4u, 0u);

	groups[0] = across;
	groups[1] = down;
	groups[2] = 1;
	written[0] = LT2_IMAGE_DIRECT;
	written[1] = LT2_IMAGE_SHINE;
	written[2] = LT2_DIRECT_IMAGE_STILL_SHINE;
	written[3] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT);
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_tiles.comp", groups, &own, sizeof(own), written, 4))
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_DIRECT, NULL);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SHINE, NULL);
		xgpu_vulkan_lt2_set_image(frame, LT2_DIRECT_IMAGE_STILL_SHINE, NULL);
		return;
	}
	/* (the heat map's view is the tiles kernel's alone: it fills no list) */
	if (xgpu_vulkan_lt2_view() != LT2_VIEW_LIGHTS)
	{
		int ok;

		if (lt2_direct_split())
		{
			/* (the base, then the changing lights onto it, a kernel for each
			kind of tile: lt/lt2_direct_lights.glsl) */
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_sun_plain.comp", LT2_BUFFER_OWN_DIRECT, 0, &own,
				sizeof(own), written, 3);
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_sun.comp", LT2_BUFFER_OWN_DIRECT, 64u, &own,
				sizeof(own), written, 3) && ok;
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_plain.comp", LT2_BUFFER_OWN_DIRECT, 16u, &own,
				sizeof(own), written, 3) && ok;
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_shine.comp", LT2_BUFFER_OWN_DIRECT, 32u, &own,
				sizeof(own), written, 3) && ok;
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_full.comp", LT2_BUFFER_OWN_DIRECT, 48u, &own,
				sizeof(own), written, 3) && ok;
		}
		else
		{
			/* (the tiles a sun reaches and no changing light, through the
			weapon suns' list's words; the lights' tiles, suns and all) */
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct_sun.comp", LT2_BUFFER_OWN_DIRECT, 64u, &own,
				sizeof(own), written, 3);
			ok = xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_direct.comp", LT2_BUFFER_OWN_DIRECT, 16u, &own,
				sizeof(own), written, 3) && ok;
		}
		/* (a kernel not made yet leaves its tiles unwritten: the image not
		read this frame) */
		if (!ok)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_DIRECT, NULL);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SHINE, NULL);
			xgpu_vulkan_lt2_set_image(frame, LT2_DIRECT_IMAGE_STILL_SHINE, NULL);
			return;
		}
	}
	frame->direct = lt2_direct.image;
}

void xgpu_vulkan_lt2_direct_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_tiles.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_direct_sun.comp");
	if (lt2_direct_split())
	{
		xgpu_vulkan_lt2_kernel_prepare("lt2_direct_sun_plain.comp");
		xgpu_vulkan_lt2_kernel_prepare("lt2_direct_plain.comp");
		xgpu_vulkan_lt2_kernel_prepare("lt2_direct_shine.comp");
		xgpu_vulkan_lt2_kernel_prepare("lt2_direct_full.comp");
	}
	else
		xgpu_vulkan_lt2_kernel_prepare("lt2_direct.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_direct_sun_full.comp");
}
