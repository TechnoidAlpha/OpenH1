/*
XGPU_VULKAN_LT2_REFLECT.C

lt2, lane H: one reflection ray at the pixels that shine (xgpu_vulkan_lt2.h's
lane H, docs/lt2.md). Each frame:

  select  (lt/lt2_reflect_select.comp, every pixel) the reflect image
          cleared, and the pixels whose surface has a specular lobe and
          whose specular albedo (the material pass's) is at least
          LT2_REFLECT_LEAST in luminance put in a list in the lane's buffer,
          the GPU counting it and the trace's groups;
  trace   (lt/lt2_reflect_trace.comp, one thread an item of the list, its
          groups the GPU's count: xgpu_vulkan_lt2_dispatch_indirect) one ray
          a pixel along the mirror direction, the lobe (the surface's own
          roughness) in its cone and a miss's sky; its hit lit from the bake
          (the structure), the probes (an object), the suns, the changing
          lights; no second bounce, no cache, no history;
  anchor  (lt/lt2_reflect_anchor.comp, after the trace, over its list)
          each anchored pixel's reflection (classic's cube term there,
          lt/lt2_reflect_pixel.glsl) by its traced radiance's ratio to the
          mean of its surface's about it.

Forward glass's own reflection (xgpu_vulkan_lt2_reflect_glass, below): the
same ray and hit, from the glass's layer, traced just before each glass draw
with this frame's slots, and anchored to classic's cube texel as the opaque
reflections are (lt/lt2_reflect_glass_anchor.comp).

The list's buffer (LT2_BUFFER_OWN_REFLECT, lt/lt2_reflect.glsl's layout):
words 0 to 2 the trace's VkDispatchIndirectCommand, word 3 the count, then a
word a pixel.
*/

#include "xgpu_vulkan_lt2.h"
#include "host.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* the selection's threshold: the least luminance of a pixel's specular
albedo (linear: the share of the reflected light the compose shows) whose
reflection is traced; below it a reflection of a white surface in full
light (1) adds about 1/255 or less, and is left out
(HALO_LT2_REFLECT_LEAST, read once, for the checkpoints) */
#define LT2_REFLECT_LEAST 0.004f
/* (lt/lt2_reflect.glsl's) */
#define LT2_REFLECT_LIST 16u
#define LT2_REFLECT_TILE_HEADERS 8u
#define LT2_REFLECT_TILE 8u
#define LT2_REFLECT_MIRROR_HEADER 4u
#define LT2_REFLECT_FULL_MIRRORS (LT2_IMAGE_OWN_REFLECT + 3)
#define LT2_REFLECT_GROUP 64u
#define LT2_REFLECT_SUN_AT_HIT 1u
#define LT2_REFLECT_SHINE 2u
#define LT2_REFLECT_LIGHTS 4u
#define LT2_REFLECT_LIGHT_SHADOWS 8u
#define LT2_REFLECT_ANCHOR 16u
#define LT2_REFLECT_GLASS_LAYER (LT2_IMAGE_OWN_REFLECT + 1)
#define LT2_REFLECT_GLASS_LIGHT (LT2_IMAGE_OWN_REFLECT + 2)
#define LT2_REFLECT_GLASS_RATIO (LT2_IMAGE_OWN_REFLECT + 6)
#define LT2_REFLECT_TRACED (LT2_IMAGE_OWN_REFLECT + 4)
#define LT2_REFLECT_AROUND (LT2_IMAGE_OWN_REFLECT + 5)
/* the most items one indirect dispatch takes (Vulkan's least
maxComputeWorkGroupCount[0], 65535 groups) */
#define LT2_REFLECT_MOST (65535u * LT2_REFLECT_GROUP)

/* (xgpu_vulkan_lt2_reflect_scale.c's) */
void xgpu_vulkan_lt2_reflect_scale_frame(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_reflect_scale_prepare(void);

static struct
{
	int read, debug, light_shadows, anchor;
	float least;
	struct xgpu_vulkan_image *image, *mirrors;
	/* (the anchor's: each anchored pixel's traced radiance and material, and
	its surface's mean, lt/lt2_reflect_pixel.glsl) */
	struct xgpu_vulkan_image *traced, *around;
	/* (the mirrors' tiles: the list's region this frame (0 or 1, in turn
	on the frames that draw mirrors), the tiles' stamp, the tiles across
	and down; fresh: the full mirrors' image to clear whole, its tiles of a
	frame before not known) */
	uint32_t region, stamp, tiles_x, tiles_y, laid_capacity, laid_mirrors;
	int fresh;
	struct xgpu_vulkan_image *mirrors_cleared;
	struct xgpu_vulkan_buffer *list;
	uint32_t capacity;
	/* forward glass's: this frame's lt2 frame kept (its slots and
	uniforms, valid until its submission ends: kept_serial), its light */
	struct xgpu_vulkan_lt2_frame kept;
	uint64_t kept_serial;
	int kept_valid;
	struct xgpu_vulkan_image *glass_light, *glass_ratio;
	int said_glass, said_glass_own, said_water;
	uint32_t said_traced_glass;
} reflect;

static float lt2_reflect_least(void)
{
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *given = getenv("HALO_LT2_REFLECT_LEAST");
		const char *debug = getenv("HALO_LT2_REFLECT_DEBUG");
		const char *shadows = getenv("HALO_LT2_REFLECT_LIGHT_SHADOWS");
		const char *anchor = getenv("HALO_LT2_REFLECT_ANCHOR");

		reflect.read = 1;
		reflect.debug = debug ? atoi(debug) : 0;
		reflect.light_shadows = !shadows || atoi(shadows) != 0;
		reflect.anchor = !anchor || atoi(anchor) != 0;
		reflect.least = LT2_REFLECT_LEAST;
		if (given && *given)
		{
			float value = (float)atof(given);

			if (value >= 0.0f && value <= 1.0f)
				reflect.least = value;
		}
	}
	return reflect.least;
}

void xgpu_vulkan_lt2_reflect_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *row = frame->common->lane[LT2_LANE_REFLECT];
	uint32_t pixels = frame->width * frame->height;
	float least = lt2_reflect_least();

	/* (the list holds every pixel of the frame, up to one dispatch's most) */
	reflect.kept_valid = 0;
	if (pixels > LT2_REFLECT_MOST)
		pixels = LT2_REFLECT_MOST;
	memcpy(&row[0], &least, sizeof(least));
	row[1] = pixels;
	/* (the changing lights at a hit with a shadow ray each: HALO_LT2_REFLECT_LIGHT_SHADOWS=0 leaves the rays out, for
	comparing their cost) */
	/* (each pixel's reflection anchored to classic's cube term there,
	lt/lt2_reflect_pixel.glsl: HALO_LT2_REFLECT_ANCHOR=0 the materials'
	scales alone, as before, for comparing) */
	row[2] = LT2_REFLECT_SUN_AT_HIT | LT2_REFLECT_SHINE | LT2_REFLECT_LIGHTS |
		(reflect.light_shadows ? LT2_REFLECT_LIGHT_SHADOWS : 0u) | (reflect.anchor ? LT2_REFLECT_ANCHOR : 0u);
	/* (HALO_LT2_REFLECT_DEBUG, checking: lt/lt2_reflect.glsl's LT2_REFLECT_DEBUG_*) */
	row[3] = (uint32_t)reflect.debug;
}

/* The mirrors at the output's resolution (finding 14): where lt2 lights at
a lower resolution than the output (frame->scale above 1), the upsample
(lt2_scale_up.comp) takes each output pixel's reflection from the lighting's
texels about it, which blurs a mirror's sharp reflected image over scale x
scale output pixels. The pixels whose lobe is narrower than that
(lt/lt2_reflect_mirror_select.comp) are few now that each surface has its
own roughness (the dynamic mirrors, a reflecting model, a smooth reflection
without a highlight): they are listed at the output's resolution and traced
there (lt/lt2_reflect_mirror_trace.comp) into the full mirrors' image
(LT2_REFLECT_FULL_MIRRORS), which the upsample's reflections' half takes in
place of the lighting's reflection there. Rough pixels stay on the lighting's
path. Nothing at scale 1 (the slot empty: the upsample is not drawn). */
/* the words of the mirrors' tiles in the lane's buffer (lt/lt2_reflect.glsl's
layout), after the list (capacity) and the mirrors' list (mirrors): the tile
list of region k, and the tiles' stamps */
static uint32_t lt2_reflect_tile_list(uint32_t capacity, uint32_t mirrors, uint32_t tiles, uint32_t region)
{
	return LT2_REFLECT_LIST + capacity + mirrors + region * tiles;
}

static void lt2_reflect_mirrors(struct xgpu_vulkan_lt2_frame *frame, uint32_t capacity, uint32_t mirrors)
{
	struct
	{
		int32_t full_corners[4];
		uint32_t sizes[4];
		uint32_t at[4];
		int32_t rectangle[4];
		uint32_t tiles[4];
	} own;
	uint32_t groups[3], tiles = reflect.tiles_x * reflect.tiles_y, last = reflect.region ^ 1u;
	int written[2];

	xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_FULL_MIRRORS, NULL);
	if (frame->scale <= 1 || !mirrors || !tiles)
		return;
	/* (any frame from here that does not clear the last frame's tiles: the
	whole image cleared next, as its tiles' list is lost) */
	reflect.mirrors = xgpu_vulkan_lt2_image(reflect.mirrors, XGPU_VULKAN_FORMAT_RGBA16F, frame->full_width,
		frame->full_height);
	if (!reflect.mirrors)
	{
		reflect.fresh = 1;
		return;
	}
	if (reflect.mirrors != reflect.mirrors_cleared)
		reflect.fresh = 1;
	xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_FULL_MIRRORS, reflect.mirrors);
	memset(&own, 0, sizeof(own));
	memcpy(own.full_corners, frame->pass->corners, sizeof(own.full_corners));
	own.sizes[0] = frame->full_width;
	own.sizes[1] = frame->full_height;
	own.sizes[2] = (uint32_t)frame->scale;
	own.sizes[3] = mirrors;
	own.at[0] = LT2_REFLECT_LIST + capacity;
	memcpy(own.rectangle, frame->full_rectangle, sizeof(own.rectangle));
	own.tiles[0] = reflect.tiles_x;
	if (own.rectangle[2] <= own.rectangle[0] || own.rectangle[3] <= own.rectangle[1])
	{
		reflect.fresh = 1;
		return;
	}
	written[0] = LT2_REFLECT_FULL_MIRRORS;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_REFLECT);
	/* (the mirrors of the last frame cleared: its tiles', or the whole
	image where they are not known) */
	if (reflect.fresh)
	{
		own.at[3] = 1;
		groups[0] = (uint32_t)(own.rectangle[2] - own.rectangle[0] + 7) / 8;
		groups[1] = (uint32_t)(own.rectangle[3] - own.rectangle[1] + 7) / 8;
		groups[2] = 1;
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_mirror_clear.comp", groups, &own, sizeof(own), written, 1))
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_FULL_MIRRORS, NULL);
			reflect.fresh = 1;
			return;
		}
		reflect.fresh = 0;
		reflect.mirrors_cleared = reflect.mirrors;
	}
	else
	{
		own.at[1] = lt2_reflect_tile_list(capacity, mirrors, tiles, last);
		own.at[2] = LT2_REFLECT_TILE_HEADERS + 4u * last;
		own.at[3] = 0;
		if (!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_reflect_mirror_clear.comp", LT2_BUFFER_OWN_REFLECT,
			own.at[2] * 4u, &own, sizeof(own), written, 1))
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_FULL_MIRRORS, NULL);
			reflect.fresh = 1;
			return;
		}
	}
	/* (this frame's mirrors, in this frame's tiles alone) */
	own.at[1] = lt2_reflect_tile_list(capacity, mirrors, tiles, reflect.region);
	own.at[2] = LT2_REFLECT_TILE_HEADERS + 4u * reflect.region;
	own.at[3] = 0;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_REFLECT);
	if (!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_reflect_mirror_select.comp", LT2_BUFFER_OWN_REFLECT,
		own.at[2] * 4u, &own, sizeof(own), written, 2))
	{
		/* (nothing of ours read as mirrors: the upsample's stand-in, a 0;
		this frame's tiles not cleared after, so the whole image next) */
		xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_FULL_MIRRORS, NULL);
		reflect.fresh = 1;
		return;
	}
	(void)xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_reflect_mirror_trace.comp", LT2_BUFFER_OWN_REFLECT,
		LT2_REFLECT_MIRROR_HEADER * 4u, &own, sizeof(own), written, 1);
}

void xgpu_vulkan_lt2_reflect_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3], capacity = frame->common->lane[LT2_LANE_REFLECT][1];
	/* (the mirrors' list at the output's resolution, after the list: every
	output pixel, up to one dispatch's most) */
	uint32_t mirrors = frame->scale > 1 ? frame->full_width * frame->full_height : 0u, tiles = 0;
	int written[4];
	struct
	{
		uint32_t tiles[4];
		uint32_t at[4];
		int32_t rectangle[4];
	} own;

	if (mirrors > LT2_REFLECT_MOST)
		mirrors = LT2_REFLECT_MOST;
	/* (the mirrors' tiles of the output, 8 x 8 pixels: lt/lt2_reflect_select.comp
	lists those about its shining texels, the mirrors' selection's groups) */
	memset(&own, 0, sizeof(own));
	if (mirrors && frame->full_rectangle[2] > frame->full_rectangle[0] &&
		frame->full_rectangle[3] > frame->full_rectangle[1])
	{
		uint32_t across = ((uint32_t)(frame->full_rectangle[2] - frame->full_rectangle[0]) + LT2_REFLECT_TILE - 1u) /
			LT2_REFLECT_TILE;
		uint32_t down = ((uint32_t)(frame->full_rectangle[3] - frame->full_rectangle[1]) + LT2_REFLECT_TILE - 1u) /
			LT2_REFLECT_TILE;

		/* (another grid, or the lists before the tiles' another size: the
		last frame's tile list not where it was, the mirrors cleared whole) */
		if (across != reflect.tiles_x || down != reflect.tiles_y || capacity != reflect.laid_capacity ||
			mirrors != reflect.laid_mirrors)
			reflect.fresh = 1;
		reflect.laid_capacity = capacity;
		reflect.laid_mirrors = mirrors;
		reflect.tiles_x = across;
		reflect.tiles_y = down;
		tiles = across * down;
	}

	reflect.image = xgpu_vulkan_lt2_image(reflect.image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!reflect.image)
		return;
	/* (the traced image each anchored pixel's traced radiance, its ray's
	direction and lobe, and its material, packed: lt/lt2_reflect_pixel.glsl's
	lt2_reflect_traced_pack. Where either is not there, the stand-ins: no
	pixel's ratio known, an anchored pixel's reflection classic's term
	alone) */
	reflect.traced = xgpu_vulkan_lt2_image(reflect.traced, XGPU_VULKAN_FORMAT_RGBA32_UINT, frame->width,
		frame->height);
	reflect.around = xgpu_vulkan_lt2_image(reflect.around, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	/* (the list made larger as the frame grows; never smaller. The old one
	is not freed: work in flight may still read it, and the backend has no
	deferred release of a buffer) */
	if (!reflect.list || reflect.capacity < capacity + mirrors + 3u * tiles)
	{
		struct xgpu_vulkan_buffer *list = xgpu_vulkan_lt2_buffer(LT2_REFLECT_LIST * 4u +
			(capacity + mirrors + 3u * tiles) * 4u);

		if (!list)
			return;
		reflect.list = list;
		reflect.capacity = capacity + mirrors + 3u * tiles;
		/* (a new buffer's stamps 0, its tile lists none: the mirrors cleared
		whole next) */
		reflect.fresh = 1;
		reflect.stamp = 0;
	}
	/* (the materials' reflection scales: their buffer in its slot, made
	again a bake at a time: xgpu_vulkan_lt2_reflect_scale.c) */
	xgpu_vulkan_lt2_reflect_scale_frame(frame);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_REFLECT, reflect.image);
	xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_TRACED, reflect.traced);
	xgpu_vulkan_lt2_set_image(frame, LT2_REFLECT_AROUND, reflect.around);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_REFLECT, reflect.list);
	/* (the lists' headers; of the tile lists', this frame's alone: the
	last frame's tiles are cleared of their mirrors by its) */
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_REFLECT, 0, LT2_REFLECT_TILE_HEADERS * 4u, 0);
	if (tiles)
	{
		reflect.region ^= 1u;
		reflect.stamp = reflect.stamp + 1u ? reflect.stamp + 1u : 1u;
		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_REFLECT, (LT2_REFLECT_TILE_HEADERS + 4u * reflect.region) * 4u, 16u, 0);
		own.tiles[0] = reflect.stamp;
		own.tiles[1] = reflect.tiles_x;
		own.tiles[2] = reflect.tiles_y;
		own.tiles[3] = (uint32_t)frame->scale;
		own.at[0] = lt2_reflect_tile_list(capacity, mirrors, tiles, reflect.region);
		own.at[1] = LT2_REFLECT_TILE_HEADERS + 4u * reflect.region;
		own.at[2] = lt2_reflect_tile_list(capacity, mirrors, tiles, 2u);
		memcpy(own.rectangle, frame->full_rectangle, sizeof(own.rectangle));
	}
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	written[0] = LT2_IMAGE_REFLECT;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_REFLECT);
	written[2] = LT2_REFLECT_TRACED;
	written[3] = LT2_REFLECT_AROUND;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_select.comp", groups, &own, sizeof(own), written, 4))
	{
		reflect.fresh = 1;
		/* (no image of ours in the slot: the final reads its stand-in, 0) */
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_REFLECT, NULL);
		return;
	}
	frame->reflect = reflect.image;
	/* (where the trace is not made yet, the image as the selection left
	it: cleared) */
	written[1] = LT2_REFLECT_TRACED;
	(void)xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_reflect_trace.comp", LT2_BUFFER_OWN_REFLECT, 0, NULL, 0,
		written, 2);
	/* (the anchor: each anchored pixel's reflection, classic's term there,
	by its traced radiance's ratio to its surface's mean,
	lt/lt2_reflect_anchor.comp) */
	written[1] = LT2_REFLECT_AROUND;
	(void)xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_reflect_anchor.comp", LT2_BUFFER_OWN_REFLECT, 0, NULL, 0,
		written, 2);
	lt2_reflect_mirrors(frame, capacity, mirrors);
	reflect.kept = *frame;
	reflect.kept_serial = xgpu_vulkan_serial();
	reflect.kept_valid = 1;
}

void xgpu_vulkan_lt2_reflect_prepare(void)
{
	xgpu_vulkan_lt2_reflect_scale_prepare();
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_select.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_trace.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_anchor.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_glass.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_glass_anchor.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_glass.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_water.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_mirror_clear.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_mirror_select.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_mirror_trace.comp");
}

/* ---------- forward glass's own reflection

With lt2 on, a forward glass draw's reflection (xgpu_vulkan_stream.c's
glass_trace) is traced here in place of the old pass's
(xgpu_vulkan_lt_indirect_glass): its layer drawn as before, then
lt/lt2_reflect_glass.comp over its rectangle with this frame's lt2 slots and
uniforms (the bake, the probes, the suns, the sky map), into the lane's own
glass light (RGBA16F, sampled and storage, the layer's size), which the
stream then names to the occlusion sets (xgpu_vulkan_lt_glass_set) in place
of its own (which is no storage image). NULL where it cannot be: no lt2
frame drawn in this submission, the kernel not made, no image. */

/* (declared here until the frame lane puts them in xgpu_vulkan_lt2.h) */

int xgpu_vulkan_lt2_reflect_glass_ready(void)
{
	return reflect.kept_valid && reflect.kept_serial == xgpu_vulkan_serial();
}

/* a layer's reflection (the glass's or the water's kernel): over rectangle,
in blocks of block x block pixels (own's), into the lane's glass light; and
anchored, its ratio to classic's cube texel at each pixel
(lt/lt2_reflect_glass_anchor.comp), into the glass ratio, which is then the
image the draw reads */
static struct xgpu_vulkan_image *lt2_reflect_layer(struct xgpu_vulkan_image *layer, const int32_t rectangle[4],
	const char *kernel, uint32_t block, int anchored, int own_glass)
{
	const struct xgpu_vulkan_image_description *size;
	uint32_t groups[3];
	int32_t own[8];
	int written[2] = { LT2_REFLECT_GLASS_LIGHT, LT2_REFLECT_GLASS_LAYER }, ok;

	if (!layer || !rectangle || !xgpu_vulkan_lt2_reflect_glass_ready())
		return NULL;
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return NULL;
	size = xgpu_vulkan_image_description(layer);
	/* (made again at another size: never one the occlusion sets still name) */
	if ((reflect.glass_light && (xgpu_vulkan_image_description(reflect.glass_light)->width != size->width ||
		xgpu_vulkan_image_description(reflect.glass_light)->height != size->height)) ||
		(reflect.glass_ratio && (xgpu_vulkan_image_description(reflect.glass_ratio)->width != size->width ||
		xgpu_vulkan_image_description(reflect.glass_ratio)->height != size->height)))
		xgpu_vulkan_lt_glass_set(NULL);
	reflect.glass_light = xgpu_vulkan_lt2_image(reflect.glass_light, XGPU_VULKAN_FORMAT_RGBA16F, size->width,
		size->height);
	if (!reflect.glass_light)
		return NULL;
	if (anchored)
	{
		reflect.glass_ratio = xgpu_vulkan_lt2_image(reflect.glass_ratio, XGPU_VULKAN_FORMAT_RGBA16F, size->width,
			size->height);
		if (!reflect.glass_ratio)
			return NULL;
	}
	if (!block)
		block = 1;
	memset(own, 0, sizeof(own));
	memcpy(own, rectangle, 4 * sizeof(own[0]));
	own[4] = (int32_t)block;
	/* (a layer the kernel can write: each texel it takes cleared, so the
	stream clears the layer whole once a submission, not at each draw:
	xgpu_vulkan_lt2_reflect_layer_clears) */
	own[5] = xgpu_vulkan_image_storage(layer) ? 1 : 0;
	own[6] = anchored ? 1 : 0;
	/* (glass's own reflection: its Fresnel's light, lt/lt2_reflect_glass.comp's
	block w) */
	own[7] = own_glass ? 1 : 0;
	groups[0] = ((uint32_t)(rectangle[2] - rectangle[0]) + block * 8u - 1u) / (block * 8u);
	groups[1] = ((uint32_t)(rectangle[3] - rectangle[1]) + block * 8u - 1u) / (block * 8u);
	groups[2] = 1;
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, layer);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, reflect.glass_light);
	ok = xgpu_vulkan_lt2_dispatch(&reflect.kept, kernel, groups, own, sizeof(own), written, own[5] ? 2 : 1);
	/* (anchored: the ratio to classic's cube texel, from the traced light
	about each pixel, a window pixel each) */
	if (ok && anchored)
	{
		int ratio_written = LT2_REFLECT_GLASS_RATIO;

		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, reflect.glass_ratio);
		groups[0] = ((uint32_t)(rectangle[2] - rectangle[0]) + 7u) / 8u;
		groups[1] = ((uint32_t)(rectangle[3] - rectangle[1]) + 7u) / 8u;
		ok = xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_reflect_glass_anchor.comp", groups, own, 4 * sizeof(own[0]),
			&ratio_written, 1);
	}
	/* (made between the stream's draws: the piece of outside work ended here,
	its barrier before the draws resume (the glass's, the water's, which
	read what this wrote), not at lt2's next
	dispatch, inside the pass begun meanwhile) */
	xgpu_vulkan_lt2_section_end();
	/* (the slots as the frame left them: the next glass's layer is its own) */
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, NULL);
	return !ok ? NULL : anchored ? reflect.glass_ratio : reflect.glass_light;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass(struct xgpu_vulkan_image *layer, const int32_t rectangle[4],
	int anchored)
{
	struct xgpu_vulkan_image *light = lt2_reflect_layer(layer, rectangle, "lt2_reflect_glass.comp", 1, anchored, 0);

	if (light && !reflect.said_glass)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: forward glass's reflection its own mirror ray, lit from the bake");
	if (light)
		reflect.said_glass = 1;
	return light;
}

/* glass's own reflection (shader_transparent_glass, the stream's
XGPU_RT_REFLECTION_GLASS): its mirror ray's light times glass's Fresnel
(lt/lt2_reflect_glass.comp, block w), added to screen (a copy of the
window's colour, the stream's, copied back after) in place and the light
cleared there (lt/lt2_reflect_glass_add.comp), so the draw's own reflection
pass adds nothing: the glass shader's reflection art scaled a cube map that
stood for the world about the pane, and over a bright view through the glass
it laid a milky sheet of the room. The light image (which the draw reads,
all 0 at its glass) or NULL, screen untouched */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_own(struct xgpu_vulkan_image *layer,
	const int32_t rectangle[4], struct xgpu_vulkan_image *screen)
{
	struct xgpu_vulkan_image *light;
	uint32_t groups[3];
	int32_t own[4];
	int written[2] = { LT2_REFLECT_GLASS_RATIO, LT2_REFLECT_GLASS_LIGHT }, ok;

	if (!screen || !xgpu_vulkan_image_storage(screen))
		return NULL;
	light = lt2_reflect_layer(layer, rectangle, "lt2_reflect_glass.comp", 1, 0, 1);
	if (!light)
		return NULL;
	memcpy(own, rectangle, sizeof(own));
	groups[0] = ((uint32_t)(rectangle[2] - rectangle[0]) + 7u) / 8u;
	groups[1] = ((uint32_t)(rectangle[3] - rectangle[1]) + 7u) / 8u;
	groups[2] = 1;
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, light);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, screen);
	ok = xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_reflect_glass_add.comp", groups, own, sizeof(own), written, 2);
	xgpu_vulkan_lt2_section_end();
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, NULL);
	if (ok && !reflect.said_glass_own)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: glass's own reflection its mirror ray by glass's Fresnel");
	if (ok)
		reflect.said_glass_own = 1;
	return ok ? light : NULL;
}

/* ---------- the traced glass (xgpu_vulkan_lt2.h; lt/lt2_glass.comp)

Its screen in the glass light's slot (unused between the forward glass's
dispatches, which set and clear it each): read and written in place. */

int xgpu_vulkan_lt2_reflect_traced_glass(struct xgpu_vulkan_image *screen, const int32_t rectangle[4],
	const int32_t corners[4])
{
	uint32_t groups[3], glass;
	int32_t own[8];
	int written = LT2_REFLECT_GLASS_LIGHT, ok;

	if (!screen || !rectangle || !corners || !xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1] || !xgpu_vulkan_image_storage(screen))
		return 0;
	glass = xgpu_vulkan_rt_glass_count();
	if (!glass)
		return 0;
	memcpy(own, rectangle, 4 * sizeof(own[0]));
	memcpy(own + 4, corners, 4 * sizeof(own[0]));
	groups[0] = ((uint32_t)(rectangle[2] - rectangle[0]) + 7u) / 8u;
	groups[1] = ((uint32_t)(rectangle[3] - rectangle[1]) + 7u) / 8u;
	groups[2] = 1;
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, screen);
	ok = xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_glass.comp", groups, own, sizeof(own), &written, 1);
	xgpu_vulkan_lt2_section_end();
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, NULL);
	if (ok && reflect.said_traced_glass != glass)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: traced glass, %u instances (the breakable panes and their fragments)",
			(unsigned)glass);
	if (ok)
		reflect.said_traced_glass = glass;
	return ok;
}

/* ---------- the level's water's reflection (shader_transparent_water: the
stream's glass path, its draw's kind XGPU_RT_REFLECTION_WATER)

Its layer is the glass's (xgpu_spirv.c's glass_layer_words: the water's
point, and the very vector its reflection stage looks its cube map up by,
the bump map's ripples in it), its light read where its cube map's texel
was (lt_reflection_texel), and its own combiners then tint, fresnel and
colour it as Halo's water does. What differs from glass:

- one ray a block of the window's pixels, the lighting's own resolution
  (the window's width over lt2's frame's: 2 at a 4K window lit at 1080p;
  HALO_LT2_WATER_BLOCK, for the checkpoints), not a ray a window pixel:
  water may cover the screen, and its rays would be the window's 8.3
  million at 4K. The block's ray is its pixels' mean point along their
  mean vector; their vectors' spread (the ripples within the block) its
  lobe, for the sky's (lt2_sky_lobe) and its cone's: the block's light is
  the ripples' mean, which its pixels' own combiners then tint by their
  own Fresnel and colour;
- no reflection scale: the water's cube map is a picture of the sky the
  game draws, and a miss is that sky (the sky map) itself; a hit is the
  world as traced. */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water(struct xgpu_vulkan_image *layer, const int32_t rectangle[4]);

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water(struct xgpu_vulkan_image *layer, const int32_t rectangle[4])
{
	static int given;
	static unsigned seen;
	uint32_t block;
	struct xgpu_vulkan_image *light;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *value = getenv("HALO_LT2_WATER_BLOCK");

		given = value ? atoi(value) : 0;
		if (given < 0 || given > 16)
			given = 0;
	}
	/* (the lighting's resolution: the window's width over the frame's) */
	block = 1;
	if (layer && reflect.kept.width)
	{
		uint32_t window = xgpu_vulkan_image_description(layer)->width;

		block = (window + reflect.kept.width / 2u) / reflect.kept.width;
	}
	if (given)
		block = (uint32_t)given;
	light = lt2_reflect_layer(layer, rectangle, "lt2_reflect_water.comp", block, 0, 0);
	if (light && !reflect.said_water)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the water's reflection traced, a ray a %ux%u block", block, block);
	if (light)
		reflect.said_water = 1;
	return light;
}
