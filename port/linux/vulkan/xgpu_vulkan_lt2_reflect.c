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
#include "pt/pt_internal.h"
#include "pt/pt_config.h"
#include "xgpu_vulkan_lt_lights.h"
#include "pt/pt_registry.h"
#include "host.h"
#include "xgpu.h"

#include <math.h>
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
#define LT2_REFLECT_GLASS_CURR (LT2_IMAGE_OWN_REFLECT + 2)
#define LT2_REFLECT_GLASS_HIST_PREV (LT2_IMAGE_OWN_REFLECT + 4)
#define LT2_REFLECT_GLASS_HIST_CURR (LT2_IMAGE_OWN_REFLECT + 5)
#define LT2_REFLECT_GLASS_RATIO (LT2_IMAGE_OWN_REFLECT + 6)
#define LT2_REFLECT_TRACED (LT2_IMAGE_OWN_REFLECT + 4)
#define LT2_REFLECT_AROUND (LT2_IMAGE_OWN_REFLECT + 5)
/* the most items one indirect dispatch takes (Vulkan's least
maxComputeWorkGroupCount[0], 65535 groups) */
#define LT2_REFLECT_MOST (65535u * LT2_REFLECT_GROUP)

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
	/* interactive water wakes: 16-byte header (uvec4(count,0,0,0)) + 32 x 32-byte wakes */
	struct xgpu_vulkan_buffer *water_wakes;
	uint32_t water_wake_count;
	/* forward glass's: this frame's lt2 frame kept (its slots and
	uniforms, valid across submissions in the same frame: kept_frame), its light */
	struct xgpu_vulkan_lt2_frame kept;
	struct xgpu_vulkan_lt2_common kept_common;
	uint64_t kept_serial, kept_frame, last_used_frame;
	int kept_valid, kept_pt_mode, kept_post_rr, kept_camera_valid, kept_glass_direct_lights;
	float kept_jitter_ndc[2];
	float kept_camera[4][4];
	struct xgpu_vulkan_image *glass_light, *glass_ratio, *glass_zero;
	/* half-res persistent temporal glass reflection history (Wave Next-A Track 2 / Wave 43A RG32UI stamped) */
	struct xgpu_vulkan_image *glass_curr, *glass_hist[2];
	uint32_t glass_hist_w, glass_hist_h, glass_hist_idx, glass_frame_parity;
	uint32_t glass_hist_gen, glass_hist_prev_gen;
	uint64_t glass_hist_frame, glass_hist_map_gen;
	int glass_hist_has_data, glass_hist_valid_this_frame, glass_last_half_2x2;
	int glass_hist_need_init[2];
	int32_t glass_hist_vp[4];
	int32_t glass_dirty_rect[2][4];
	int said_glass, said_glass_own, said_glass_ser, said_glass_temporal, said_water, said_water_ser, said_water_under;
	int said_traced_glass_ser, said_pt_camo;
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
	row[2] = (!xgpu_vulkan_lt2_sky_pvs_culled() ? LT2_REFLECT_SUN_AT_HIT : 0u) | LT2_REFLECT_SHINE | LT2_REFLECT_LIGHTS |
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

static int lt2_reflect_has_glass_direct_lights(const struct xgpu_vulkan_lt2_frame *frame);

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
	if (frame->common)
	{
		reflect.kept_common = *frame->common;
		reflect.kept.common = &reflect.kept_common;
	}
	reflect.kept_serial = xgpu_vulkan_serial();
	reflect.kept_frame = xgpu_vulkan_frame_number();
	reflect.kept_valid = 1;
	reflect.kept_pt_mode = 0;
	reflect.kept_glass_direct_lights = lt2_reflect_has_glass_direct_lights(frame);
	reflect.kept_jitter_ndc[0] = reflect.kept_jitter_ndc[1] = 0.0f;
}

static int lt2_reflect_has_glass_direct_lights(const struct xgpu_vulkan_lt2_frame *frame)
{
	int window, listed = 0, i;
	const struct xgpu_stream_lt_light *list;

	if (!frame || !frame->common || frame->common->lane[LT2_LANE_LIGHTS][1] == 0u)
		return 0;
	window = xgpu_vulkan_lt_lights_window();
	if (window < 0)
		return 1;
	/* Only genuine non-mesh directional lamps (player flashlight & vehicle headlights) need
	 * analytic direct glints on smooth/etched glass. Static fixtures, glowing object emitters
	 * (LT2_LIGHT_FLAG_INSTANCES), projectiles, and combat beams are already ray-traced in 3D
	 * by the glass reflection ray + glass_path_glow + lt2_effects_along; evaluating point-light
	 * proxies analytically double-counts them as unshadowed circular GGX blobs ("discoballs"). */
	list = xgpu_vulkan_lt_lights(window, &listed, NULL);
	if (list)
	{
		for (i = 0; i < listed; i++)
		{
			const struct xgpu_stream_lt_light *r = &list[i];

			if ((r->flags & (XGPU_LT_LIGHT_FLASHLIGHT | XGPU_LT_LIGHT_HEADLIGHT)) == 0u)
				continue;
			if ((r->flags & XGPU_LT_LIGHT_NO_SPECULAR) != 0u)
				continue;
			if (!(r->power[0] > 0.0f || r->power[1] > 0.0f || r->power[2] > 0.0f))
				continue;
			return 1;
		}
	}
	return 0;
}

void xgpu_vulkan_lt2_reflect_keep(struct xgpu_vulkan_lt2_frame *frame, int pt_mode)
{
	if (!frame)
		return;
	reflect.kept = *frame;
	if (frame->common)
	{
		reflect.kept_common = *frame->common;
		reflect.kept.common = &reflect.kept_common;
	}
	reflect.kept_serial = xgpu_vulkan_serial();
	reflect.kept_frame = xgpu_vulkan_frame_number();
	reflect.kept_valid = 1;
	reflect.kept_pt_mode = pt_mode;
	reflect.kept_post_rr = 0;
	reflect.kept_glass_direct_lights = lt2_reflect_has_glass_direct_lights(frame);
	reflect.kept_jitter_ndc[0] = reflect.kept_jitter_ndc[1] = 0.0f;
	if (frame->pass)
	{
		memcpy(reflect.kept_camera, frame->pass->camera, sizeof(reflect.kept_camera));
		reflect.kept_camera_valid = 1;
	}
	else
		reflect.kept_camera_valid = 0;
}

void xgpu_vulkan_lt2_reflect_post_rr(const float jitter[2], uint32_t render_w, uint32_t render_h)
{
	if (!reflect.kept_valid || reflect.kept_frame != xgpu_vulkan_frame_number())
		return;
	/* pt_mode 3 (pure linear HDR end-to-end) remains 3 post-RR; legacy pre-RR mode 2 steps to 1. */
	if (reflect.kept_pt_mode == 2)
		reflect.kept_pt_mode = 1;
	reflect.kept_post_rr = 1;
	reflect.kept_jitter_ndc[0] = jitter && render_w ? 2.0f * jitter[0] / (float)render_w : 0.0f;
	reflect.kept_jitter_ndc[1] = jitter && render_h ? 2.0f * jitter[1] / (float)render_h : 0.0f;
}

void xgpu_vulkan_lt2_reflect_prepare_glass(void)
{
	pt_registry_prepare_glass();
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_glass_resolve.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_pt_transparents.comp");
}

void xgpu_vulkan_lt2_reflect_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_select.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_trace.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_anchor.comp");
	xgpu_vulkan_lt2_reflect_prepare_glass();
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

int xgpu_vulkan_lt2_reflect_used_recently(void)
{
	uint64_t now = xgpu_vulkan_frame_number();

	return reflect.last_used_frame != 0 && now >= reflect.last_used_frame && now - reflect.last_used_frame <= 16u;
}

int xgpu_vulkan_lt2_reflect_glass_ready(void)
{
	if (!reflect.kept_valid || reflect.kept_frame != xgpu_vulkan_frame_number())
		return 0;
	if (reflect.kept_serial != xgpu_vulkan_serial())
		reflect.kept_serial = xgpu_vulkan_serial();
	return 1;
}

static struct xgpu_vulkan_image *lt2_reflect_glass_zero(void)
{
	static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	if (!reflect.glass_zero)
	{
		struct xgpu_vulkan_image_description description;

		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		reflect.glass_zero = xgpu_vulkan_image_create(&description);
		if (reflect.glass_zero)
			xgpu_vulkan_image_upload(reflect.glass_zero, 0, 0, 0, 0, 0, 1, 1, 1, zero,
				sizeof(zero), sizeof(zero));
	}
	return reflect.glass_zero;
}

static int lt2_reflect_ensure_glass_images(struct xgpu_vulkan_image *layer, int anchored)
{
	const struct xgpu_vulkan_image_description *size;

	if (!layer)
		return 0;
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
		return 0;
	if (anchored)
	{
		reflect.glass_ratio = xgpu_vulkan_lt2_image(reflect.glass_ratio, XGPU_VULKAN_FORMAT_RGBA16F, size->width,
			size->height);
		if (!reflect.glass_ratio)
			return 0;
	}
	return 1;
}

static uint32_t lt2_reflect_glass_block_override(void)
{
	static int given;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *value = getenv("HALO_LT2_GLASS_BLOCK");

		given = value ? atoi(value) : 0;
		if (given < 0 || given > 4)
			given = 0;
	}
	return (uint32_t)given;
}

static uint32_t lt2_reflect_glass_block(struct xgpu_vulkan_image *layer, int allow_block, int lean_2x2)
{
	uint32_t given = lt2_reflect_glass_block_override();

	if (!allow_block)
		return 1u;
	if (given)
		return given;
	/* Non-wavefront anchored glass on lean PT tier GPUs (!pt_recommended) uses 2x2 blocks to cut
	 * glass ray count by 4x. Own-glass keeps block=1 so use_wf_glass activates its built-in 2x2
	 * wavefront quad mode (glass_full_1x1=0) + temporal resolve. */
	if (lean_2x2)
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		if (!caps.pt_recommended)
			return 2u;
	}
	(void)layer;
	return 1u;
}

/* a layer's reflection (the glass's or the water's kernel): over one or more
disjoint rectangles, in blocks of block x block pixels (own's). For glass's own
reflection (own_glass != 0), lt2_reflect_glass.comp composites directly onto
extra_ratio (screen) in place and returns a 1x1 zero image so the draw's own
reflection stage adds nothing (eliminating lt2_reflect_glass_add.comp and all
empty-pixel writes to glass_light). For anchored glass/model reflections, runs
lt2_reflect_glass_anchor.comp into glass_ratio in the same LT2 section. */
static int lt2_ser_water_on(void)
{
	static int on;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *v = getenv("HALO_PT_SER_WATER");

		on = !v || atoi(v) != 0;
	}
	return on;
}

static int lt2_ser_glass_mode(void)
{
	return pt_config_get()->ser_glass;
}

static int lt2_ser_glass_on(void)
{
	return lt2_ser_glass_mode() != 0;
}

static int lt2_wf_reflect_on(void)
{
	static int on;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *v = getenv("HALO_LT2_WF_REFLECT");

		on = !v || atoi(v) != 0;
	}
	return on;
}

/* Temporal glass reflection mode:
 *   0 = off (direct undenoised composite)
 *   1 = 2x1 half-rate temporal checkerboard (default on integrated GPUs)
 *   2 = full-rate 2x2 temporal stabilization (default on discrete RT GPUs when
 *       !glass_full_1x1, e.g. large 4K etched/hallway glass panes; small panes
 *       stay native 1x1) */
static int lt2_glass_temporal_mode(void)
{
	static int mode;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *v = getenv("HALO_GLASS_TEMPORAL");

		if (v && *v)
		{
			int parsed = atoi(v);

			mode = parsed <= 0 ? 0 : (parsed >= 2 ? 2 : 1);
		}
		else
		{
			struct xgpu_vulkan_capabilities caps;

			xgpu_vulkan_capabilities(&caps);
			mode = caps.pt_recommended ? 2 : 1;
		}
	}
	return mode;
}

static int lt2_glass_frost_ggx_on(void)
{
	static int on;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *v = getenv("HALO_GLASS_FROST_GGX");

		on = v && *v && atoi(v) != 0;
	}
	return on;
}

static void lt2_reflect_glass_temporal_free(void)
{
	int i;

	if (reflect.glass_curr)
	{
		xgpu_vulkan_lt2_image_free(reflect.glass_curr);
		reflect.glass_curr = NULL;
	}
	for (i = 0; i < 2; i++)
	{
		if (reflect.glass_hist[i])
		{
			xgpu_vulkan_lt2_image_free(reflect.glass_hist[i]);
			reflect.glass_hist[i] = NULL;
		}
	}
	reflect.glass_hist_w = 0;
	reflect.glass_hist_h = 0;
	reflect.glass_hist_idx = 0;
	reflect.glass_frame_parity = 0;
	reflect.glass_hist_gen = 0;
	reflect.glass_hist_prev_gen = 0;
	reflect.glass_hist_frame = 0;
	reflect.glass_hist_map_gen = 0;
	reflect.glass_hist_has_data = 0;
	reflect.glass_hist_valid_this_frame = 0;
	reflect.glass_last_half_2x2 = 0;
	reflect.glass_hist_need_init[0] = 0;
	reflect.glass_hist_need_init[1] = 0;
	memset(reflect.glass_hist_vp, 0, sizeof(reflect.glass_hist_vp));
	memset(reflect.glass_dirty_rect, 0, sizeof(reflect.glass_dirty_rect));
}

void xgpu_vulkan_lt2_reflect_destroy(void);

void xgpu_vulkan_lt2_reflect_destroy(void)
{
	lt2_reflect_glass_temporal_free();
}

static int lt2_reflect_ensure_glass_temporal_images(uint32_t half_w, uint32_t half_h, int *resized)
{
	int reallocated = 0;
	int i;

	if (resized)
		*resized = 0;
	if (!half_w || !half_h)
		return 0;
	if (!reflect.glass_curr || !reflect.glass_hist[0] || !reflect.glass_hist[1] ||
		reflect.glass_hist_w != half_w || reflect.glass_hist_h != half_h)
		reallocated = 1;
	reflect.glass_curr = xgpu_vulkan_lt2_image(reflect.glass_curr, XGPU_VULKAN_FORMAT_RGBA16F, half_w, half_h);
	if (!reflect.glass_curr || !xgpu_vulkan_image_storage(reflect.glass_curr))
		return 0;
	for (i = 0; i < 2; i++)
	{
		/* Wave 43A: RG32_UINT (8 B/quad: RGB9E5 HDR rad + FP16 hit_t + 16-bit monotonic frame stamp)
		 * eliminates per-frame dirty-rect fast-clear dispatches and inactive-quad zeroing writes. */
		reflect.glass_hist[i] = xgpu_vulkan_lt2_image(reflect.glass_hist[i], XGPU_VULKAN_FORMAT_RG32_UINT,
			half_w, half_h);
		if (!reflect.glass_hist[i] || !xgpu_vulkan_image_storage(reflect.glass_hist[i]))
			return 0;
	}
	if (reallocated)
	{
		reflect.glass_hist_w = half_w;
		reflect.glass_hist_h = half_h;
		reflect.glass_hist_gen = 0;
		reflect.glass_hist_prev_gen = 0;
		reflect.glass_hist_has_data = 0;
		reflect.glass_hist_valid_this_frame = 0;
		reflect.glass_hist_need_init[0] = 1;
		reflect.glass_hist_need_init[1] = 1;
		for (i = 0; i < 2; i++)
		{
			reflect.glass_dirty_rect[i][0] = 0;
			reflect.glass_dirty_rect[i][1] = 0;
			reflect.glass_dirty_rect[i][2] = (int32_t)half_w;
			reflect.glass_dirty_rect[i][3] = (int32_t)half_h;
		}
		if (resized)
			*resized = 1;
	}
	return 1;
}

/* Acquire the shared transient wavefront scratch arena (wf_counts/wf_rays/wf_hits)
 * after primary PT has completed. Compaction slot capacity comes from
 * xgpu_vulkan_lt2_reflect_wf_slots() so glass and water reflection passes are
 * decoupled from primary DI's quad/checkerboard shrink factor. */
static int lt2_reflect_wf_scratch(struct xgpu_vulkan_buffer **counts,
	struct xgpu_vulkan_buffer **rays, struct xgpu_vulkan_buffer **hits, uint32_t *out_slots)
{
	uint32_t slots = xgpu_vulkan_lt2_reflect_wf_slots();

	if (!slots || !xgpu_vulkan_lt2_pt_wf_scratch(counts, rays, hits, NULL))
		return 0;
	if (out_slots)
		*out_slots = slots;
	return 1;
}

struct lt2_glass_temporal_state
{
	int active;
	int full_rate;
	int hist_valid;
	int need_clear_hist;
	uint32_t curr_idx;
	uint32_t prev_idx;
	uint32_t parity;
	int32_t clear_rect[4];
};

static int lt2_reflect_prepare_glass_temporal(uint32_t width, uint32_t height,
	const int32_t vp[4], int full_rate, struct lt2_glass_temporal_state *out)
{
	uint32_t half_w = (width + 1u) / 2u;
	uint32_t half_h = (height + 1u) / 2u;
	int hist_resized = 0;
	uint64_t now, map_gen;

	memset(out, 0, sizeof(*out));
	if (!lt2_reflect_ensure_glass_temporal_images(half_w, half_h, &hist_resized))
		return 0;
	now = xgpu_vulkan_frame_number();
	map_gen = xgpu_vulkan_lt2_bake_lamps_generation();
	out->active = 1;
	out->full_rate = full_rate ? 1 : 0;
	if (now != reflect.glass_hist_frame || hist_resized)
	{
		const struct pt_camera_continuity *cam_cont = pt_camera_continuity_current();
		int cam_continuous = cam_cont && cam_cont->initialized ? !cam_cont->is_cut : 1;
		int valid = 0;
		uint32_t next_idx, prev_gen, next_gen;

		if (!hist_resized && reflect.glass_hist_has_data &&
			now == reflect.glass_hist_frame + 1u &&
			cam_continuous &&
			!reflect.kept.cut && !reflect.kept_common.size[3] &&
			reflect.kept_camera_valid &&
			map_gen == reflect.glass_hist_map_gen &&
			!memcmp(vp, reflect.glass_hist_vp, sizeof(reflect.glass_hist_vp)))
		{
			valid = 1;
		}
		next_idx = reflect.glass_hist_idx ^ 1u;
		reflect.glass_hist_idx = next_idx;
		reflect.glass_frame_parity = (uint32_t)(now & 1u);
		reflect.glass_hist_frame = now;
		reflect.glass_hist_map_gen = map_gen;
		prev_gen = valid ? reflect.glass_hist_gen : 0u;
		next_gen = reflect.glass_hist_gen + 1u;
		if (next_gen > 65535u)
		{
			next_gen = 1u;
			reflect.glass_hist_need_init[0] = 1;
			reflect.glass_hist_need_init[1] = 1;
			valid = 0;
			prev_gen = 0u;
		}
		reflect.glass_hist_prev_gen = prev_gen;
		reflect.glass_hist_gen = next_gen;
		reflect.glass_hist_valid_this_frame = valid;
		reflect.glass_hist_has_data = 1;
		memcpy(reflect.glass_hist_vp, vp, sizeof(reflect.glass_hist_vp));
		out->curr_idx = next_idx;
		out->prev_idx = next_idx ^ 1u;
		out->hist_valid = valid;
		out->parity = reflect.glass_frame_parity;
		/* One-time full clear on initial allocation/resize or 65,535-frame stamp wrap;
		 * all steady-state frames rely on the 16-bit per-quad frame stamp (0 clear bytes). */
		if (reflect.glass_hist_need_init[out->curr_idx])
		{
			out->clear_rect[0] = 0;
			out->clear_rect[1] = 0;
			out->clear_rect[2] = (int32_t)half_w;
			out->clear_rect[3] = (int32_t)half_h;
			out->need_clear_hist = 1;
			reflect.glass_hist_need_init[out->curr_idx] = 0;
		}
		reflect.glass_dirty_rect[out->curr_idx][0] = (int32_t)half_w;
		reflect.glass_dirty_rect[out->curr_idx][1] = (int32_t)half_h;
		reflect.glass_dirty_rect[out->curr_idx][2] = 0;
		reflect.glass_dirty_rect[out->curr_idx][3] = 0;
	}
	else
	{
		out->curr_idx = reflect.glass_hist_idx;
		out->prev_idx = reflect.glass_hist_idx ^ 1u;
		out->parity = reflect.glass_frame_parity;
		out->hist_valid = reflect.glass_hist_valid_this_frame &&
			!memcmp(vp, reflect.glass_hist_vp, sizeof(reflect.glass_hist_vp));
	}
	return 1;
}

static void lt2_reflect_reset_glass_temporal_on_fail(const struct lt2_glass_temporal_state *tstate)
{
	reflect.glass_hist_has_data = 0;
	reflect.glass_hist_valid_this_frame = 0;
	reflect.glass_hist_gen = 0;
	reflect.glass_hist_prev_gen = 0;
	reflect.glass_hist_need_init[0] = 1;
	reflect.glass_hist_need_init[1] = 1;
	if (tstate)
	{
		reflect.glass_dirty_rect[tstate->curr_idx][0] = 0;
		reflect.glass_dirty_rect[tstate->curr_idx][1] = 0;
		reflect.glass_dirty_rect[tstate->curr_idx][2] = (int32_t)reflect.glass_hist_w;
		reflect.glass_dirty_rect[tstate->curr_idx][3] = (int32_t)reflect.glass_hist_h;
	}
}

static int lt2_reflect_dispatch_glass_resolve(const int32_t (*rectangles)[4], uint32_t rectangle_count,
	const int32_t vp[4], int clear_layer, int anchored, int frost_ggx,
	struct lt2_glass_temporal_state *tstate)
{
	int32_t resolve_own[12];
	uint32_t groups[3], r, resolve_dispatched = 0;
	int resolve_written[3], resolve_wc = 0, resolve_zero_inactive = 0, ok = 1;

	if (!rectangles || !rectangle_count)
		return 0;
	if (tstate->need_clear_hist && rectangle_count == 1u &&
		rectangles[0][2] > rectangles[0][0] && rectangles[0][3] > rectangles[0][1])
	{
		int32_t rq0 = rectangles[0][0] >> 1;
		int32_t rq1 = rectangles[0][1] >> 1;
		int32_t rq2 = (rectangles[0][2] + 1) >> 1;
		int32_t rq3 = (rectangles[0][3] + 1) >> 1;

		if (rq0 <= tstate->clear_rect[0] && rq1 <= tstate->clear_rect[1] &&
			rq2 >= tstate->clear_rect[2] && rq3 >= tstate->clear_rect[3])
		{
			/* Current resolve rect covers full history extent: zero inactive quads inline. */
			tstate->need_clear_hist = 0;
			resolve_zero_inactive = 1;
		}
	}
	if (tstate->need_clear_hist)
	{
		int32_t clear_own[12];
		int clear_written = LT2_REFLECT_GLASS_HIST_CURR;

		memset(clear_own, 0, sizeof(clear_own));
		memcpy(clear_own, tstate->clear_rect, 4 * sizeof(clear_own[0]));
		clear_own[5] = 64;
		groups[0] = ((uint32_t)(tstate->clear_rect[2] - tstate->clear_rect[0]) + 7u) / 8u;
		groups[1] = ((uint32_t)(tstate->clear_rect[3] - tstate->clear_rect[1]) + 7u) / 8u;
		groups[2] = 1;
		if (!xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_reflect_glass_resolve.comp", groups,
			clear_own, sizeof(clear_own), &clear_written, 1))
			return 0;
	}
	memset(resolve_own, 0, sizeof(resolve_own));
	resolve_own[4] = (int32_t)((reflect.glass_hist_gen << 16u) | (reflect.glass_hist_prev_gen & 0xFFFFu));
	resolve_own[5] = clear_layer | 8 | ((int32_t)tstate->parity << 4) |
		(tstate->hist_valid ? 32 : 0) |
		(resolve_zero_inactive ? 128 : 0) |
		(!reflect.kept_glass_direct_lights ? 256 : 0) |
		(frost_ggx ? 512 : 0) |
		(tstate->full_rate ? 2048 : 0);
	resolve_own[6] = ((int32_t)(xgpu_vulkan_frame_number() & 0xFFFFu) << 16) | (anchored ? 1 : 0);
	resolve_own[7] = 1 + reflect.kept_pt_mode;
	memcpy(resolve_own + 8, vp, 4 * sizeof(resolve_own[0]));
	resolve_written[resolve_wc++] = LT2_REFLECT_GLASS_RATIO;
	resolve_written[resolve_wc++] = LT2_REFLECT_GLASS_HIST_CURR;
	if (clear_layer)
		resolve_written[resolve_wc++] = LT2_REFLECT_GLASS_LAYER;
	for (r = 0; r < rectangle_count && ok; r++)
	{
		const int32_t *rect = rectangles[r];
		int32_t qmin_x, qmin_y, qmax_x, qmax_y;

		if (rect[2] <= rect[0] || rect[3] <= rect[1])
			continue;
		qmin_x = rect[0] >> 1;
		qmin_y = rect[1] >> 1;
		qmax_x = (rect[2] + 1) >> 1;
		qmax_y = (rect[3] + 1) >> 1;
		if (qmin_x < 0)
			qmin_x = 0;
		if (qmin_y < 0)
			qmin_y = 0;
		if (qmax_x > (int32_t)reflect.glass_hist_w)
			qmax_x = (int32_t)reflect.glass_hist_w;
		if (qmax_y > (int32_t)reflect.glass_hist_h)
			qmax_y = (int32_t)reflect.glass_hist_h;
		if (qmax_x <= qmin_x || qmax_y <= qmin_y)
			continue;
		memcpy(resolve_own, rect, 4 * sizeof(resolve_own[0]));
		groups[0] = ((uint32_t)(qmax_x - qmin_x) + 7u) / 8u;
		groups[1] = ((uint32_t)(qmax_y - qmin_y) + 7u) / 8u;
		groups[2] = 1;
		ok = resolve_dispatched ?
			xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, "lt2_reflect_glass_resolve.comp",
				groups, resolve_own, sizeof(resolve_own), resolve_written, resolve_wc) :
			xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_reflect_glass_resolve.comp",
				groups, resolve_own, sizeof(resolve_own), resolve_written, resolve_wc);
		if (ok)
		{
			if (qmin_x < reflect.glass_dirty_rect[tstate->curr_idx][0])
				reflect.glass_dirty_rect[tstate->curr_idx][0] = qmin_x;
			if (qmin_y < reflect.glass_dirty_rect[tstate->curr_idx][1])
				reflect.glass_dirty_rect[tstate->curr_idx][1] = qmin_y;
			if (qmax_x > reflect.glass_dirty_rect[tstate->curr_idx][2])
				reflect.glass_dirty_rect[tstate->curr_idx][2] = qmax_x;
			if (qmax_y > reflect.glass_dirty_rect[tstate->curr_idx][3])
				reflect.glass_dirty_rect[tstate->curr_idx][3] = qmax_y;
		}
		resolve_dispatched++;
	}
	if (ok && resolve_dispatched && !reflect.said_glass_temporal)
	{
		reflect.said_glass_temporal = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2: %s glass reflections active (%ux%u half-res history)",
			tstate->full_rate ? "full-rate 2x2 temporal-stabilized" : "temporal-stabilized 2x1 checkerboard",
			reflect.glass_hist_w, reflect.glass_hist_h);
	}
	return ok && resolve_dispatched > 0u;
}

#define LT2_REFLECT_MAX_CLAMPED_RECTS 64u

static struct xgpu_vulkan_image *lt2_reflect_layer_rects(struct xgpu_vulkan_image *layer,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4],
	const char *kernel, uint32_t block, int anchored, int own_glass, struct xgpu_vulkan_image *extra_ratio,
	int keep_open)
{
	const struct xgpu_vulkan_image_description *size;
	uint32_t groups[3], r, dispatched = 0, wf_slots = 0, ser_block, active_count = 0u;
	int32_t own[12], vp[4], clamped_rects[LT2_REFLECT_MAX_CLAMPED_RECTS][4];
	const int32_t (*active_rects)[4];
	int written[6], ok = 1, is_glass_kernel, is_water_kernel, clear_layer;
	int use_wf_glass = 0, use_wf_water = 0, use_ser_water = 0, use_ser_glass = 0, wf_scratch_bound = 0;
	int use_temporal_glass = 0, full_rate_temporal = 0, glass_full_1x1 = 0;
	struct lt2_glass_temporal_state gtemp;
	struct xgpu_vulkan_buffer *wf_counts = NULL, *wf_rays = NULL, *wf_hits = NULL;
	const char *dispatch_kernel;
	size_t own_bytes;
	uint64_t total_rect_pixels = 0, total_quads = 0;
	char glass_key[48], water_trace_key[64];

	if (!layer || !rectangles || !rectangle_count || !xgpu_vulkan_lt2_reflect_glass_ready())
		return NULL;
	size = xgpu_vulkan_image_description(layer);
	if (!size || !size->width || !size->height)
		return NULL;
	is_glass_kernel = !strcmp(kernel, "lt2_reflect_glass.comp");
	is_water_kernel = !strncmp(kernel, "lt2_reflect_water.comp", 22);
	if (viewport && viewport[2] > viewport[0] && viewport[3] > viewport[1])
		memcpy(vp, viewport, sizeof(vp));
	else
	{
		vp[0] = 0;
		vp[1] = 0;
		vp[2] = (int32_t)size->width;
		vp[3] = (int32_t)size->height;
	}
	if (vp[0] < 0)
		vp[0] = 0;
	if (vp[1] < 0)
		vp[1] = 0;
	if (vp[2] > (int32_t)size->width)
		vp[2] = (int32_t)size->width;
	if (vp[3] > (int32_t)size->height)
		vp[3] = (int32_t)size->height;
	if (vp[2] <= vp[0] || vp[3] <= vp[1])
	{
		if (is_glass_kernel && own_glass)
			reflect.glass_hist_has_data = 0;
		return NULL;
	}
	if (rectangle_count <= LT2_REFLECT_MAX_CLAMPED_RECTS)
	{
		for (r = 0; r < rectangle_count; r++)
		{
			int32_t x0 = rectangles[r][0] > vp[0] ? rectangles[r][0] : vp[0];
			int32_t y0 = rectangles[r][1] > vp[1] ? rectangles[r][1] : vp[1];
			int32_t x1 = rectangles[r][2] < vp[2] ? rectangles[r][2] : vp[2];
			int32_t y1 = rectangles[r][3] < vp[3] ? rectangles[r][3] : vp[3];

			if (x1 > x0 && y1 > y0)
			{
				uint64_t rw = (uint64_t)(x1 - x0);
				uint64_t rh = (uint64_t)(y1 - y0);

				clamped_rects[active_count][0] = x0;
				clamped_rects[active_count][1] = y0;
				clamped_rects[active_count][2] = x1;
				clamped_rects[active_count][3] = y1;
				active_count++;
				total_rect_pixels += rw * rh;
				total_quads += ((rw + 1u) / 2u) * ((rh + 1u) / 2u);
			}
		}
		active_rects = (const int32_t (*)[4])clamped_rects;
	}
	else
	{
		for (r = 0; r < rectangle_count; r++)
		{
			int32_t x0 = rectangles[r][0] > vp[0] ? rectangles[r][0] : vp[0];
			int32_t y0 = rectangles[r][1] > vp[1] ? rectangles[r][1] : vp[1];
			int32_t x1 = rectangles[r][2] < vp[2] ? rectangles[r][2] : vp[2];
			int32_t y1 = rectangles[r][3] < vp[3] ? rectangles[r][3] : vp[3];

			if (x1 > x0 && y1 > y0)
			{
				uint64_t rw = (uint64_t)(x1 - x0);
				uint64_t rh = (uint64_t)(y1 - y0);

				total_rect_pixels += rw * rh;
				total_quads += ((rw + 1u) / 2u) * ((rh + 1u) / 2u);
			}
		}
		active_rects = rectangles;
		active_count = rectangle_count;
	}
	if (!total_rect_pixels || !active_count)
	{
		if (is_glass_kernel && own_glass)
			reflect.glass_hist_has_data = 0;
		return NULL;
	}
	reflect.last_used_frame = xgpu_vulkan_frame_number();
	if (own_glass)
	{
		if (!extra_ratio || !xgpu_vulkan_image_storage(extra_ratio) || !lt2_reflect_glass_zero())
			return NULL;
	}
	else if (!lt2_reflect_ensure_glass_images(layer, anchored))
		return NULL;
	if (!block)
		block = 1;
	ser_block = block;
	if (is_water_kernel && !own_glass && !anchored && reflect.kept_pt_mode > 0 && lt2_ser_water_on() &&
		xgpu_vulkan_lt2_ser_water_ready() && total_rect_pixels > 0u)
	{
		use_ser_water = 1;
	}
	/* Wave 47A: Unify forward 1x1 glass and breakable RT glass onto Hardware SER
	 * (lt2_pt_ser_glass.rgen) on Ada/Blackwell via default HALO_PT_SER_GLASS=2, eliminating
	 * the duplicate compute wavefront glass path. HALO_PT_SER_GLASS=1 or 0 still overrides
	 * to compute wavefront for debugging; non-SER GPUs always take compute wavefront. */
	else if (is_glass_kernel && !anchored && reflect.kept_pt_mode > 0 && lt2_ser_glass_on() &&
		xgpu_vulkan_lt2_ser_glass_ready() && total_rect_pixels > 0u &&
		(!own_glass || block > 1u || lt2_ser_glass_mode() >= 2))
	{
		use_ser_glass = 1;
	}
	else if (reflect.kept_pt_mode > 0 && lt2_wf_reflect_on() &&
		lt2_reflect_wf_scratch(&wf_counts, &wf_rays, &wf_hits, &wf_slots) &&
		total_rect_pixels > 0u)
	{
		if (is_glass_kernel && own_glass && block == 1u && !anchored &&
			total_quads <= (uint64_t)wf_slots)
			use_wf_glass = 1;
		else if (is_water_kernel && !own_glass && !anchored && block == 2u &&
			wf_slots >= 65536u)
			use_wf_water = 1;
	}
	memset(&gtemp, 0, sizeof(gtemp));
	if (use_ser_glass)
	{
		/* Adaptive SER glass resolution: keep small panes, visors, and canopies at native 1x1,
		 * while large glass floors (e.g. c40 BSP 2 > 524K rect pixels at 1440p & 4K, exit <= 393K)
		 * run 2x2 Hardware SER + shared full-rate temporal/spatial resolve
		 * (lt2_reflect_glass_resolve.comp) with exact 1x1 quad_mask silhouettes.
		 * HALO_LT2_GLASS_BLOCK overrides. */
		if (own_glass && ser_block == 1u && lt2_reflect_glass_block_override() == 0u)
		{
			if (total_rect_pixels > 524288u)
				reflect.glass_last_half_2x2 = 1;
			else if (total_rect_pixels <= 393216u)
				reflect.glass_last_half_2x2 = 0;
			ser_block = reflect.glass_last_half_2x2 ? 2u : 1u;
		}
		if (own_glass && ser_block == 2u && lt2_glass_temporal_mode() != 0)
		{
			if (lt2_reflect_prepare_glass_temporal(size->width, size->height, vp, 1, &gtemp))
			{
				use_temporal_glass = 1;
				full_rate_temporal = 1;
			}
		}
		else if (own_glass)
			reflect.glass_hist_has_data = 0;
	}
	else if (use_wf_glass)
	{
		struct xgpu_vulkan_capabilities r_caps;
		int tmode = lt2_glass_temporal_mode();

		xgpu_vulkan_capabilities(&r_caps);
		if (r_caps.pt_recommended && tmode != 1)
		{
			uint64_t enter_thresh = ((uint64_t)wf_slots * 85u) / 100u;

			if (!reflect.glass_last_half_2x2)
				glass_full_1x1 = total_rect_pixels <= (uint64_t)wf_slots ? 1 : 0;
			else
				glass_full_1x1 = total_rect_pixels <= enter_thresh ? 1 : 0;
			reflect.glass_last_half_2x2 = !glass_full_1x1;
		}
		if ((tmode == 1) || (tmode == 2 && !glass_full_1x1))
		{
			if (lt2_reflect_prepare_glass_temporal(size->width, size->height, vp, tmode == 2 ? 1 : 0, &gtemp))
			{
				use_temporal_glass = 1;
				full_rate_temporal = gtemp.full_rate;
			}
		}
		else
			reflect.glass_hist_has_data = 0;
	}
	else if (is_glass_kernel && own_glass)
		reflect.glass_hist_has_data = 0;
	if (use_wf_glass)
		dispatch_kernel = "lt2_reflect_glass_trace.comp";
	else if (use_wf_water)
	{
		const char *spec = strchr(kernel, '@');
		uint32_t wspec = spec ? (uint32_t)strtoul(spec + 1, NULL, 16) : 1u;

		dispatch_kernel = pt_kernel_key(PT_K_REFLECT_WATER_TRACE, wspec, water_trace_key, sizeof(water_trace_key));
	}
	else if (is_glass_kernel)
	{
		uint32_t gspec = (block == 1u ? 1u : 0u) | (own_glass ? 2u : 0u) | (anchored ? 4u : 0u);

		dispatch_kernel = pt_kernel_key(PT_K_REFLECT_GLASS, gspec, glass_key, sizeof(glass_key));
	}
	else
		dispatch_kernel = kernel;
	own_bytes = is_glass_kernel ? sizeof(own) : 8u * sizeof(own[0]);
	clear_layer = xgpu_vulkan_image_storage(layer) ? 1 : 0;
	memset(own, 0, sizeof(own));
	own[4] = use_wf_glass ? (int32_t)wf_slots : (int32_t)block;
	/* (a layer the kernel can write: each texel it takes cleared, so the
	stream clears the layer whole once a submission, not at each draw;
	bit 1 signals LT2_BUFFER_OWN_DIRECT holds wavefront sky/sun visibility counts;
	bit 3 temporal glass checkerboard, bit 4 parity, bit 5 history valid,
	bit 8 skips analytic direct-light grid lookups when zero non-geometry lights exist) */
	if (use_ser_water || use_ser_glass)
	{
		/* Hardware SER water / glass dispatches after image bindings below. */
	}
	else if (use_wf_glass || use_wf_water)
	{
		struct xgpu_vulkan_capabilities r_caps;

		xgpu_vulkan_capabilities(&r_caps);
		own[5] = clear_layer | 2 | (!r_caps.pt_recommended ? 4 : 0) |
			(use_temporal_glass ? (8 | ((int32_t)gtemp.parity << 4) | (gtemp.hist_valid ? 32 : 0)) : 0) |
			(use_wf_glass && !reflect.kept_glass_direct_lights ? 256 : 0) |
			(use_wf_glass && use_temporal_glass && lt2_glass_frost_ggx_on() ? 512 : 0) |
			(glass_full_1x1 ? 1024 : 0) |
			(full_rate_temporal ? 2048 : 0);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 0, wf_counts);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 1, wf_rays);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 2, wf_hits);
		wf_scratch_bound = 1;
	}
	else
	{
		struct xgpu_vulkan_buffer *counts_only = is_glass_kernel ? xgpu_vulkan_lt2_pt_wf_counts() : NULL;

		own[5] = clear_layer | (counts_only ? 2 : 0) |
			(is_glass_kernel && !reflect.kept_glass_direct_lights ? 256 : 0);
		if (counts_only)
			xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT, counts_only);
	}
	own[6] = use_wf_water ? (int32_t)wf_slots :
		(use_wf_glass && use_temporal_glass ? (((int32_t)(xgpu_vulkan_frame_number() & 0xFFFFu) << 16) | (anchored ? 1 : 0)) :
		(anchored ? 1 : 0));
	/* (glass's own reflection: 1 + pt_mode so lt2_reflect_glass.comp composites
	directly onto LT2_REFLECT_GLASS_RATIO without a second glass_add pass) */
	own[7] = own_glass ? (1 + reflect.kept_pt_mode) : 0;
	memcpy(own + 8, vp, sizeof(vp));
	if (reflect.kept_pt_mode > 0)
	{
		struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();
		struct xgpu_vulkan_buffer *lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();

		if (lamps)
			xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_STILL + 1, lamps);
		if (lamp_bvh)
			xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_MOVERS + 0, lamp_bvh);
		/* Ensure Window-2 async sharc_resolve on vk.async_queue has completed and L2 caches
		 * are coherent before any compute wavefront glass/water shader reads SHARC_BUF. */
		if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
			xgpu_vulkan_lt2_air_async_wait();
	}
	xgpu_vulkan_pass_owner("LT2");
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, layer);
	if (use_temporal_glass)
	{
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_CURR, reflect.glass_curr);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_HIST_PREV, reflect.glass_hist[gtemp.prev_idx]);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_HIST_CURR, reflect.glass_hist[gtemp.curr_idx]);
	}
	else if (!own_glass)
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, reflect.glass_light);
	if (anchored)
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, reflect.glass_ratio);
	else if (extra_ratio)
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, extra_ratio);
	if (use_ser_water)
	{
		if (xgpu_vulkan_lt2_ser_water_dispatch(&reflect.kept, active_rects, active_count, block,
			clear_layer, reflect.water_wake_count > 0u, xgpu_vulkan_lt2_weather_kind() == 1))
		{
			dispatched = 1;
			ok = 1;
			if (!reflect.said_water_ser)
			{
				reflect.said_water_ser = 1;
				host_logf(HOST_LOG_INFO, "vulkan: lt2: unified Hardware SER water reflections active (%ux%u block, Canonical PBR + SHaRC)",
					block, block);
			}
		}
		else
		{
			use_ser_water = 0;
			/* Fall back cleanly to compute water (wavefront water when scratch fits, else lt2_reflect_water.comp). */
			if (lt2_wf_reflect_on() &&
				lt2_reflect_wf_scratch(&wf_counts, &wf_rays, &wf_hits, &wf_slots) &&
				block == 2u && wf_slots >= 65536u)
			{
				const char *spec = strchr(kernel, '@');
				uint32_t wspec = spec ? (uint32_t)strtoul(spec + 1, NULL, 16) : 1u;
				struct xgpu_vulkan_capabilities r_caps;

				xgpu_vulkan_capabilities(&r_caps);
				use_wf_water = 1;
				dispatch_kernel = pt_kernel_key(PT_K_REFLECT_WATER_TRACE, wspec, water_trace_key,
					sizeof(water_trace_key));
				own[5] = clear_layer | 2 | (!r_caps.pt_recommended ? 4 : 0);
				own[6] = (int32_t)wf_slots;
				xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 0, wf_counts);
				xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 1, wf_rays);
				xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 2, wf_hits);
				wf_scratch_bound = 1;
			}
		}
	}
	if (use_ser_glass)
	{
		if (xgpu_vulkan_lt2_ser_glass_dispatch(&reflect.kept, active_rects, active_count, vp, ser_block,
			use_temporal_glass ? 0 : clear_layer, own_glass, anchored, reflect.kept_glass_direct_lights,
			0, use_temporal_glass, reflect.kept_pt_mode, NULL))
		{
			dispatched = 1;
			ok = 1;
			if (use_temporal_glass)
				ok = lt2_reflect_dispatch_glass_resolve(active_rects, active_count, vp,
					clear_layer, anchored, 0, &gtemp);
			if (ok && !reflect.said_glass_ser)
			{
				reflect.said_glass_ser = 1;
				host_logf(HOST_LOG_INFO, "vulkan: lt2: unified Hardware SER RT glass reflections active (%ux%u block%s, Canonical PBR + SHaRC)",
					ser_block, ser_block, use_temporal_glass ? " + full-rate temporal resolve" : "");
			}
		}
		else
		{
			use_ser_glass = 0;
			if (use_temporal_glass)
			{
				lt2_reflect_reset_glass_temporal_on_fail(&gtemp);
				xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_CURR, NULL);
				xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_HIST_PREV, NULL);
				xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_HIST_CURR, NULL);
				use_temporal_glass = 0;
				full_rate_temporal = 0;
			}
			/* Fall back cleanly to compute glass if SER dispatch unexpectedly fails. */
			if (own_glass && block == 1u && !anchored && lt2_wf_reflect_on() &&
				lt2_reflect_wf_scratch(&wf_counts, &wf_rays, &wf_hits, &wf_slots) &&
				total_quads <= (uint64_t)wf_slots)
			{
				struct xgpu_vulkan_capabilities r_caps;
				int fb_full_1x1 = 0;

				xgpu_vulkan_capabilities(&r_caps);
				if (r_caps.pt_recommended && total_rect_pixels <= (uint64_t)wf_slots)
					fb_full_1x1 = 1;
				use_wf_glass = 1;
				dispatch_kernel = "lt2_reflect_glass_trace.comp";
				own[4] = (int32_t)wf_slots;
				own[5] = clear_layer | 2 | (!r_caps.pt_recommended ? 4 : 0) |
					(!reflect.kept_glass_direct_lights ? 256 : 0) |
					(fb_full_1x1 ? 1024 : 0);
				xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 0, wf_counts);
				xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 1, wf_rays);
				xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 2, wf_hits);
				wf_scratch_bound = 1;
			}
		}
	}
	if (use_ser_water || use_ser_glass)
	{
		/* Dispatched via Hardware SER ray-tracing pipeline above. */
	}
	else if (use_wf_glass || use_wf_water)
	{
		int trace_wc = 0;

		/* Words 276..283 (bytes 1104..1135) of wf_counts: strictly clear of words 272..275 (prev_vis/curr_vis). */
		xgpu_vulkan_lt2_fill(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 0, 1104u, 32u, 0u);
		written[trace_wc++] = use_temporal_glass ? LT2_REFLECT_GLASS_CURR :
			(own_glass ? LT2_REFLECT_GLASS_RATIO : LT2_REFLECT_GLASS_LIGHT);
		if (clear_layer && !use_temporal_glass)
			written[trace_wc++] = LT2_REFLECT_GLASS_LAYER;
		written[trace_wc++] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT + 0);
		written[trace_wc++] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT + 1);
		written[trace_wc++] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT + 2);
		for (r = 0; r < active_count && ok; r++)
		{
			const int32_t *rect = active_rects[r];
			uint32_t tblock = use_wf_glass ? ((own[5] & 1024) ? 1u : 2u) : block;

			if (rect[2] <= rect[0] || rect[3] <= rect[1])
				continue;
			memcpy(own, rect, 4 * sizeof(own[0]));
			if (use_temporal_glass && !full_rate_temporal)
			{
				int32_t qmin_x = rect[0] >> 1;
				int32_t qmin_y = rect[1] >> 1;
				int32_t qmax_x = (rect[2] + 1) >> 1;
				int32_t qmax_y = (rect[3] + 1) >> 1;
				uint32_t half_qx = ((uint32_t)(qmax_x - qmin_x) + 1u) >> 1;

				groups[0] = (half_qx + 7u) / 8u;
				groups[1] = ((uint32_t)(qmax_y - qmin_y) + 7u) / 8u;
				groups[2] = 1;
			}
			else if (use_wf_glass && tblock == 2u)
			{
				int32_t ax0 = rect[0] & ~1;
				int32_t ay0 = rect[1] & ~1;

				groups[0] = ((uint32_t)(rect[2] - ax0) + 15u) / 16u;
				groups[1] = ((uint32_t)(rect[3] - ay0) + 15u) / 16u;
				groups[2] = 1;
			}
			else
			{
				groups[0] = ((uint32_t)(rect[2] - rect[0]) + tblock * 8u - 1u) / (tblock * 8u);
				groups[1] = ((uint32_t)(rect[3] - rect[1]) + tblock * 8u - 1u) / (tblock * 8u);
				groups[2] = 1;
			}
			ok = dispatched ?
				xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, dispatch_kernel, groups, own, own_bytes,
					written, trace_wc) :
				xgpu_vulkan_lt2_dispatch(&reflect.kept, dispatch_kernel, groups, own, own_bytes,
					written, trace_wc);
			dispatched++;
		}
		if (ok && dispatched)
		{
			int shade_out = use_temporal_glass ? LT2_REFLECT_GLASS_CURR :
				(own_glass ? LT2_REFLECT_GLASS_RATIO : LT2_REFLECT_GLASS_LIGHT);

			if (use_wf_glass)
			{
				ok = xgpu_vulkan_lt2_dispatch_indirect(&reflect.kept, "lt2_reflect_glass_shade_bsp.comp",
					LT2_BUFFER_OWN_DIRECT + 0, 1104u, own, own_bytes, &shade_out, 1) &&
					xgpu_vulkan_lt2_dispatch_indirect_nobarrier(&reflect.kept, "lt2_reflect_glass_shade_model.comp",
						LT2_BUFFER_OWN_DIRECT + 0, 1120u, own, own_bytes, &shade_out, 1);
				if (ok && use_temporal_glass)
					ok = lt2_reflect_dispatch_glass_resolve(active_rects, active_count, vp,
						clear_layer, anchored, lt2_glass_frost_ggx_on(), &gtemp);
			}
			else
			{
				ok = xgpu_vulkan_lt2_dispatch_indirect(&reflect.kept, "lt2_reflect_water_shade_bsp.comp",
					LT2_BUFFER_OWN_DIRECT + 0, 1104u, own, own_bytes, &shade_out, 1) &&
					xgpu_vulkan_lt2_dispatch_indirect_nobarrier(&reflect.kept, "lt2_reflect_water_shade_model.comp",
						LT2_BUFFER_OWN_DIRECT + 0, 1120u, own, own_bytes, &shade_out, 1);
			}
		}
	}
	else
	{
		written[0] = own_glass ? LT2_REFLECT_GLASS_RATIO : LT2_REFLECT_GLASS_LIGHT;
		written[1] = LT2_REFLECT_GLASS_LAYER;
		for (r = 0; r < active_count && ok; r++)
		{
			const int32_t *rect = active_rects[r];
			uint32_t tblock = use_wf_glass ? ((own[5] & 1024) ? 1u : 2u) : block;

			if (rect[2] <= rect[0] || rect[3] <= rect[1])
				continue;
			memcpy(own, rect, 4 * sizeof(own[0]));
			groups[0] = ((uint32_t)(rect[2] - rect[0]) + tblock * 8u - 1u) / (tblock * 8u);
			groups[1] = ((uint32_t)(rect[3] - rect[1]) + tblock * 8u - 1u) / (tblock * 8u);
			groups[2] = 1;
			ok = dispatched ?
				xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, dispatch_kernel, groups, own, own_bytes,
					written, clear_layer ? 2 : 1) :
				xgpu_vulkan_lt2_dispatch(&reflect.kept, dispatch_kernel, groups, own, own_bytes,
					written, clear_layer ? 2 : 1);
			dispatched++;
		}
	}
	if (!dispatched)
		ok = 0;
	/* (anchored: the ratio to classic's cube texel, from the traced light
	about each pixel, a window pixel each; stays in the same LT2 section) */
	if (ok && anchored)
	{
		int ratio_written = LT2_REFLECT_GLASS_RATIO;
		uint32_t anchor_dispatched = 0;

		for (r = 0; r < active_count && ok; r++)
		{
			const int32_t *rect = active_rects[r];

			if (rect[2] <= rect[0] || rect[3] <= rect[1])
				continue;
			memcpy(own, rect, 4 * sizeof(own[0]));
			groups[0] = ((uint32_t)(rect[2] - rect[0]) + 7u) / 8u;
			groups[1] = ((uint32_t)(rect[3] - rect[1]) + 7u) / 8u;
			groups[2] = 1;
			ok = anchor_dispatched ?
				xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, "lt2_reflect_glass_anchor.comp", groups, own,
					4 * sizeof(own[0]), &ratio_written, 1) :
				xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_reflect_glass_anchor.comp", groups, own,
					4 * sizeof(own[0]), &ratio_written, 1);
			anchor_dispatched++;
		}
	}
	if (use_temporal_glass && !ok)
		lt2_reflect_reset_glass_temporal_on_fail(&gtemp);
	if (!keep_open || !ok)
	{
		/* (made between the stream's draws: the piece of outside work ended here,
		its barrier before the draws resume (the glass's, the water's, which
		read what this wrote), not at lt2's next
		dispatch, inside the pass begun meanwhile) */
		xgpu_vulkan_lt2_section_end();
		xgpu_vulkan_pass_owner(NULL);
		/* (the slots as the frame left them: the next glass's layer is its own) */
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, NULL);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, NULL);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, NULL);
		if (use_temporal_glass)
		{
			xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_HIST_PREV, NULL);
			xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_HIST_CURR, NULL);
		}
	}
	if (wf_scratch_bound)
	{
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 1, NULL);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 2, NULL);
	}
	return !ok ? NULL : own_glass ? reflect.glass_zero : anchored ? reflect.glass_ratio : reflect.glass_light;
}

static struct xgpu_vulkan_image *lt2_reflect_layer(struct xgpu_vulkan_image *layer, const int32_t rectangle[4],
	const char *kernel, uint32_t block, int anchored, int own_glass, struct xgpu_vulkan_image *extra_ratio,
	int keep_open)
{
	int32_t one[1][4];

	if (!rectangle)
		return NULL;
	memcpy(one[0], rectangle, sizeof(one[0]));
	return lt2_reflect_layer_rects(layer, (const int32_t (*)[4])one, 1u, NULL, kernel, block, anchored, own_glass,
		extra_ratio, keep_open);
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_rects(struct xgpu_vulkan_image *layer,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4], int anchored)
{
	/* (anchored == 0 is XGPU_RT_REFLECTION_MIRROR: always 1x1; non-mirror uses 2x2 block on !pt_recommended) */
	uint32_t block = lt2_reflect_glass_block(layer, anchored != 0, 1);
	struct xgpu_vulkan_image *light = lt2_reflect_layer_rects(layer, rectangles, rectangle_count, viewport,
		"lt2_reflect_glass.comp", block, anchored, 0, NULL, 0);

	if (light && !reflect.said_glass)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: forward glass's reflection its own mirror ray, lit from the bake (%ux%u block)",
			block, block);
	if (light)
		reflect.said_glass = 1;
	return light;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass(struct xgpu_vulkan_image *layer, const int32_t rectangle[4],
	int anchored)
{
	int32_t one[1][4];

	if (!rectangle)
		return NULL;
	memcpy(one[0], rectangle, sizeof(one[0]));
	return xgpu_vulkan_lt2_reflect_glass_rects(layer, (const int32_t (*)[4])one, 1u, NULL, anchored);
}

/* glass's own reflection (shader_transparent_glass, the stream's
XGPU_RT_REFLECTION_GLASS): its mirror ray's light times glass's Fresnel
(lt/lt2_reflect_glass.comp, block w) composited directly onto screen in place,
returning a 1x1 zero image so the draw's own reflection pass adds nothing. */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_own_rects(struct xgpu_vulkan_image *layer,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4],
	struct xgpu_vulkan_image *screen)
{
	struct xgpu_vulkan_image *light;
	uint32_t block;

	if (!screen || !xgpu_vulkan_image_storage(screen))
		return NULL;
	block = lt2_reflect_glass_block(layer, 1, 0);
	light = lt2_reflect_layer_rects(layer, rectangles, rectangle_count, viewport, "lt2_reflect_glass.comp",
		block, 0, 1, screen, 0);
	if (light && !reflect.said_glass_own)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: glass's own reflection its mirror ray by glass's Fresnel (%ux%u block)",
			block, block);
	if (light)
		reflect.said_glass_own = 1;
	return light;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_own(struct xgpu_vulkan_image *layer,
	const int32_t rectangle[4], struct xgpu_vulkan_image *screen)
{
	int32_t one[1][4];

	if (!rectangle)
		return NULL;
	memcpy(one[0], rectangle, sizeof(one[0]));
	return xgpu_vulkan_lt2_reflect_glass_own_rects(layer, (const int32_t (*)[4])one, 1u, NULL, screen);
}

/* ---------- the traced glass (xgpu_vulkan_lt2.h; lt/lt2_glass.comp)

Its screen in the glass light's slot (unused between the forward glass's
dispatches, which set and clear it each): read and written in place. */

int xgpu_vulkan_lt2_reflect_traced_glass(struct xgpu_vulkan_image *screen, const int32_t rectangle[4],
	const int32_t corners[4])
{
	uint32_t groups[3], glass, rect_count = 0, r, dispatched = 0;
	int32_t rects[16][4];
	uint64_t total_rect_pixels = 0, total_quads = 0;
	struct xgpu_vulkan_buffer *wf_counts = NULL, *wf_rays = NULL, *wf_hits = NULL;
	uint32_t wf_slots = 0;
	int use_ser_traced = 0, use_wf_traced = 0;
	int ok = 1;

	if (!screen || !rectangle || !corners || !xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1] || !xgpu_vulkan_image_storage(screen))
		return 0;
	if (reflect.kept_camera_valid)
		glass = xgpu_vulkan_rt_glass_screen_rects(reflect.kept_camera, corners, rectangle, rects, 16u, &rect_count);
	else
	{
		glass = xgpu_vulkan_rt_glass_count();
		if (glass)
		{
			memcpy(rects[0], rectangle, sizeof(rects[0]));
			rect_count = 1u;
		}
	}
	if (!glass || !rect_count)
		return 0;
	for (r = 0; r < rect_count; r++)
	{
		if (rects[r][2] > rects[r][0] && rects[r][3] > rects[r][1])
		{
			uint64_t rw = (uint64_t)(rects[r][2] - rects[r][0]);
			uint64_t rh = (uint64_t)(rects[r][3] - rects[r][1]);

			total_rect_pixels += rw * rh;
			total_quads += ((rw + 1u) / 2u) * ((rh + 1u) / 2u);
		}
	}
	if (!total_rect_pixels)
		return 0;
	/* Wave 47A: Default HALO_PT_SER_GLASS=2 routes breakable RT glass panes & shards through
	 * Hardware SER (lt2_pt_ser_glass.rgen) with deterministic SHaRC + fixed-seed Light BVH
	 * (zero per-frame ReGIR variance); HALO_PT_SER_GLASS=1/0 or non-SER GPUs use compute wavefront. */
	if (reflect.kept_pt_mode > 0 && lt2_ser_glass_mode() >= 2 && xgpu_vulkan_lt2_ser_glass_ready())
		use_ser_traced = 1;
	else if (reflect.kept_pt_mode > 0 && lt2_wf_reflect_on() &&
		lt2_reflect_wf_scratch(&wf_counts, &wf_rays, &wf_hits, &wf_slots) &&
		total_quads <= (uint64_t)wf_slots)
		use_wf_traced = 1;
	else if (reflect.kept_pt_mode > 0 && lt2_ser_glass_on() && xgpu_vulkan_lt2_ser_glass_ready())
		use_ser_traced = 1;

	if (reflect.kept_pt_mode > 0)
	{
		struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();
		struct xgpu_vulkan_buffer *lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();

		if (lamps)
			xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_STILL + 1, lamps);
		if (lamp_bvh)
			xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_MOVERS + 0, lamp_bvh);
		if (xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
			xgpu_vulkan_lt2_air_async_wait();
	}
	xgpu_vulkan_pass_owner("LT2");
	if (use_ser_traced)
	{
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, screen);
		if (xgpu_vulkan_lt2_ser_glass_dispatch(&reflect.kept, (const int32_t (*)[4])rects, rect_count, corners,
			2u, 0, 1, 0, 0, 1, 0, reflect.kept_pt_mode, reflect.kept_jitter_ndc))
		{
			dispatched = 1;
			ok = 1;
			if (!reflect.said_traced_glass_ser)
			{
				reflect.said_traced_glass_ser = 1;
				host_logf(HOST_LOG_INFO, "vulkan: lt2: unified Hardware SER breakable glass panes & shards active (2x2 quad, Canonical PBR + SHaRC)");
			}
		}
		else
		{
			use_ser_traced = 0;
			if (lt2_wf_reflect_on() &&
				lt2_reflect_wf_scratch(&wf_counts, &wf_rays, &wf_hits, &wf_slots) &&
				total_quads <= (uint64_t)wf_slots)
				use_wf_traced = 1;
		}
		if (use_ser_traced)
		{
			xgpu_vulkan_lt2_section_end();
			xgpu_vulkan_pass_owner(NULL);
			xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, NULL);
		}
	}
	if (use_ser_traced)
	{
		/* Dispatched via Hardware SER ray-tracing pipeline above. */
	}
	else if (use_wf_traced)
	{
		int32_t own[16];
		int trace_written[4] = {
			LT2_REFLECT_GLASS_RATIO,
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT + 0),
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT + 1),
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_DIRECT + 2)
		};
		int shade_out = LT2_REFLECT_GLASS_RATIO;
		struct xgpu_vulkan_capabilities r_caps;

		xgpu_vulkan_capabilities(&r_caps);
		memset(own, 0, sizeof(own));
		own[4] = (int32_t)wf_slots;
		own[5] = 2 | (!r_caps.pt_recommended ? 4 : 0);
		own[6] = 0;
		own[7] = -(1 + reflect.kept_pt_mode);
		memcpy(own + 8, corners, 4 * sizeof(own[0]));
		memcpy(&own[12], &reflect.kept_jitter_ndc[0], sizeof(float));
		memcpy(&own[13], &reflect.kept_jitter_ndc[1], sizeof(float));

		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, screen);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 0, wf_counts);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 1, wf_rays);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 2, wf_hits);
		xgpu_vulkan_lt2_fill(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 0, 1104u, 32u, 0u);
		for (r = 0; r < rect_count && ok; r++)
		{
			int32_t ax0, ay0;

			if (rects[r][2] <= rects[r][0] || rects[r][3] <= rects[r][1])
				continue;
			ax0 = rects[r][0] & ~1;
			ay0 = rects[r][1] & ~1;
			memcpy(own, rects[r], 4 * sizeof(own[0]));
			groups[0] = ((uint32_t)(rects[r][2] - ax0) + 15u) / 16u;
			groups[1] = ((uint32_t)(rects[r][3] - ay0) + 15u) / 16u;
			groups[2] = 1;
			ok = dispatched ?
				xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, "lt2_glass_trace.comp", groups,
					own, sizeof(own), trace_written, 4) :
				xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_glass_trace.comp", groups,
					own, sizeof(own), trace_written, 4);
			dispatched++;
		}
		if (ok && dispatched)
		{
			ok = xgpu_vulkan_lt2_dispatch_indirect(&reflect.kept, "lt2_reflect_glass_shade_bsp.comp",
				LT2_BUFFER_OWN_DIRECT + 0, 1104u, own, 12u * sizeof(own[0]), &shade_out, 1) &&
				xgpu_vulkan_lt2_dispatch_indirect_nobarrier(&reflect.kept, "lt2_reflect_glass_shade_model.comp",
					LT2_BUFFER_OWN_DIRECT + 0, 1120u, own, 12u * sizeof(own[0]), &shade_out, 1);
		}
		xgpu_vulkan_lt2_section_end();
		xgpu_vulkan_pass_owner(NULL);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, NULL);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 1, NULL);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_DIRECT + 2, NULL);
	}
	else
	{
		int32_t own[12];
		int written = LT2_REFLECT_GLASS_LIGHT;

		memset(own, 0, sizeof(own));
		memcpy(own + 4, corners, 4 * sizeof(own[0]));
		own[8] = reflect.kept_pt_mode;
		memcpy(&own[9], &reflect.kept_jitter_ndc[0], sizeof(float));
		memcpy(&own[10], &reflect.kept_jitter_ndc[1], sizeof(float));
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, screen);
		for (r = 0; r < rect_count && ok; r++)
		{
			if (rects[r][2] <= rects[r][0] || rects[r][3] <= rects[r][1])
				continue;
			memcpy(own, rects[r], 4 * sizeof(own[0]));
			groups[0] = ((uint32_t)(rects[r][2] - rects[r][0]) + 7u) / 8u;
			groups[1] = ((uint32_t)(rects[r][3] - rects[r][1]) + 7u) / 8u;
			groups[2] = 1;
			ok = dispatched ?
				xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, "lt2_glass.comp", groups,
					own, sizeof(own), &written, 1) :
				xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_glass.comp", groups,
					own, sizeof(own), &written, 1);
			dispatched++;
		}
		xgpu_vulkan_lt2_section_end();
		xgpu_vulkan_pass_owner(NULL);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, NULL);
	}
	if (!dispatched)
		ok = 0;
	if (ok && reflect.said_traced_glass != glass)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: traced glass, %u instances (%u disjoint rects, %s)",
			(unsigned)glass, (unsigned)rect_count,
			use_ser_traced ? "Hardware SER" : use_wf_traced ? "2x2 wavefront" : "1x1");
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
#define LT2_WATER_WAKES_BYTES (16u + XGPU_WORLD_RT_WATER_WAKES * (uint32_t)sizeof(struct xgpu_world_rt_water_wake))

_Static_assert(sizeof(struct xgpu_world_rt_water_wake) == 32, "water wake std430");
_Static_assert(LT2_WATER_WAKES_BYTES == 1040u, "water wakes buffer size");

static int lt2_water_wakes_ensure(void)
{
	uint8_t zeros[LT2_WATER_WAKES_BYTES];

	if (reflect.water_wakes)
		return 1;
	reflect.water_wakes = xgpu_vulkan_lt2_buffer(LT2_WATER_WAKES_BYTES);
	if (!reflect.water_wakes)
		return 0;
	memset(zeros, 0, sizeof(zeros));
	xgpu_vulkan_buffer_write(reflect.water_wakes, 0, zeros, sizeof(zeros), 0);
	reflect.water_wake_count = 0;
	return 1;
}

void xgpu_vulkan_lt2_reflect_water_wakes(const void *data, uint32_t count)
{
	uint8_t packed[LT2_WATER_WAKES_BYTES];
	uint32_t header[4];

	if (count > XGPU_WORLD_RT_WATER_WAKES)
		count = XGPU_WORLD_RT_WATER_WAKES;
	if (!data)
		count = 0;
	if (!count && !reflect.water_wakes)
		return;
	if (!lt2_water_wakes_ensure())
		return;
	header[0] = count;
	header[1] = 0;
	header[2] = 0;
	header[3] = 0;
	memcpy(packed, header, sizeof(header));
	if (count)
		memcpy(packed + 16u, data, count * (uint32_t)sizeof(struct xgpu_world_rt_water_wake));
	xgpu_vulkan_buffer_write(reflect.water_wakes, 0, packed,
		16u + count * (uint32_t)sizeof(struct xgpu_world_rt_water_wake), 0);
	reflect.water_wake_count = count;
}

void xgpu_vulkan_lt2_reflect_water_wakes_shutdown(void)
{
	if (reflect.water_wakes)
	{
		xgpu_vulkan_lt2_buffer_free(reflect.water_wakes);
		reflect.water_wakes = NULL;
	}
	reflect.water_wake_count = 0;
	lt2_reflect_glass_temporal_free();
}

static uint32_t lt2_reflect_water_block(struct xgpu_vulkan_image *layer)
{
	static int given;
	static unsigned seen;
	uint32_t block = 1u;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *value = getenv("HALO_LT2_WATER_BLOCK");

		given = value ? atoi(value) : 0;
		if (given < 0 || given > 16)
			given = 0;
	}
	/* (the lighting's resolution: the window's width over the frame's) */
	if (layer && reflect.kept.width)
	{
		uint32_t window = xgpu_vulkan_image_description(layer)->width;

		block = (window + reflect.kept.width / 2u) / reflect.kept.width;
		/* Pure PT lights at scale 1 (full render res), where tracing 1x1 water
		 * reflections across a half-screen ocean adds 4x rays AND bypasses wavefront
		 * water (block == 2u), falling back to the monolithic lt2_reflect_water.comp
		 * megakernel on handheld/mobile render scales (< 1280w). Use 2x2 wavefront
		 * water (with 1x1 LDS silhouette refinement) whenever window >= 640w. */
		if (reflect.kept_pt_mode && window >= 640u && block < 2u)
			block = 2u;
		if (block > 2u)
			block = 2u;
	}
	if (given)
		block = (uint32_t)given;
	return block;
}

static const char *lt2_reflect_water_kernel(uint32_t block, char buf[48])
{
	uint32_t spec = (block == 2u ? 1u : 0u) |
		(reflect.water_wake_count > 0u ? 2u : 0u) |
		(xgpu_vulkan_lt2_weather_kind() == 1 ? 4u : 0u);

	return pt_kernel_key(PT_K_REFLECT_WATER, spec, buf, 48u);
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water(struct xgpu_vulkan_image *layer, const int32_t rectangle[4]);

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water(struct xgpu_vulkan_image *layer, const int32_t rectangle[4])
{
	uint32_t block = lt2_reflect_water_block(layer);
	struct xgpu_vulkan_image *light;
	char water_key[48];
	int wakes_bound = 0;

	if (xgpu_vulkan_lt2_reflect_glass_ready())
	{
		(void)lt2_water_wakes_ensure();
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_REFLECT, reflect.water_wakes);
		wakes_bound = 1;
	}
	light = lt2_reflect_layer(layer, rectangle, lt2_reflect_water_kernel(block, water_key), block, 0, 0, NULL, 0);
	if (wakes_bound)
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_REFLECT, reflect.list);
	if (light && !reflect.said_water)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the water's reflection traced, a ray a %ux%u block", block, block);
	if (light)
		reflect.said_water = 1;
	return light;
}

int xgpu_vulkan_lt2_water_under_on(void)
{
	static int enabled;
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *caustics = getenv("HALO_PT_WATER_CAUSTICS");
		const char *ref = getenv("HALO_PT_REFERENCE");

		enabled = (!caustics || caustics[0] != '0') && (!ref || atoi(ref) == 0);
	}
	return enabled;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water_pt(struct xgpu_vulkan_image *layer,
	const int32_t rectangle[4], struct xgpu_vulkan_image *screen, struct xgpu_vulkan_image *refract_src)
{
	if (layer && rectangle && screen && xgpu_vulkan_image_storage(screen) &&
		xgpu_vulkan_lt2_reflect_glass_ready() && xgpu_vulkan_lt2_water_under_on() &&
		rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1])
	{
		uint32_t block = lt2_reflect_water_block(layer);
		uint32_t groups[3];
		int32_t own[8];
		int written = LT2_REFLECT_GLASS_RATIO, ok;
		struct xgpu_vulkan_image *light = NULL;
		char water_key[48];

		/* Ensure glass_light BEFORE opening the LT2 section so both lt2_pt_water_under.comp
		 * and lt2_reflect_water.comp share ONE section with only a narrow compute barrier. */
		if (!lt2_reflect_ensure_glass_images(layer, 0))
			return NULL;
		memset(own, 0, sizeof(own));
		memcpy(own, rectangle, 4 * sizeof(own[0]));
		own[4] = reflect.kept_pt_mode | (xgpu_vulkan_lt2_pt_native_gbuffer() ? 0x100 : 0);
		memcpy(&own[5], &reflect.kept_jitter_ndc[0], sizeof(float));
		memcpy(&own[6], &reflect.kept_jitter_ndc[1], sizeof(float));
		own[7] = (int32_t)block;
		groups[0] = ((uint32_t)(rectangle[2] - rectangle[0]) + block * 8u - 1u) / (block * 8u);
		groups[1] = ((uint32_t)(rectangle[3] - rectangle[1]) + block * 8u - 1u) / (block * 8u);
		groups[2] = 1;
		if (reflect.kept_pt_mode > 0 && xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
			xgpu_vulkan_lt2_air_async_wait();
		(void)lt2_water_wakes_ensure();
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_REFLECT, reflect.water_wakes);
		xgpu_vulkan_pass_owner("LT2");
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, layer);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, reflect.glass_light);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_TRACED, refract_src);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, screen);
		ok = xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_pt_water_under.comp", groups, own, sizeof(own),
			&written, 1);
		xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_TRACED, NULL);
		if (ok && !reflect.said_water_under)
		{
			reflect.said_water_under = 1;
			host_logf(HOST_LOG_INFO, "vulkan: lt2: physical underwater Beer-Lambert absorption, Snell refraction & RT-shadowed caustics active");
		}
		/* Keep section open across the narrow compute-to-compute barrier into lt2_reflect_water.comp;
		 * lt2_reflect_layer closes the section and clears the three image slots on exit. */
		light = lt2_reflect_layer(layer, rectangle, lt2_reflect_water_kernel(block, water_key), block, 0, 0, screen, 0);
		xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_REFLECT, reflect.list);
		if (light && !reflect.said_water)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the water's reflection traced, a ray a %ux%u block", block, block);
		if (light)
			reflect.said_water = 1;
		return light;
	}
	return xgpu_vulkan_lt2_reflect_water(layer, rectangle);
}

/* ---------- Wave 20B: PT-Native Active Camouflage Linear-HDR Optical Refraction */

int xgpu_vulkan_lt2_pt_camo_rects(struct xgpu_vulkan_image *layer, const int32_t (*rectangles)[4],
	uint32_t rectangle_count, const int32_t viewport[4], struct xgpu_vulkan_image *screen,
	struct xgpu_vulkan_image *bg_snapshot);

int xgpu_vulkan_lt2_pt_camo_rects(struct xgpu_vulkan_image *layer, const int32_t (*rectangles)[4],
	uint32_t rectangle_count, const int32_t viewport[4], struct xgpu_vulkan_image *screen,
	struct xgpu_vulkan_image *bg_snapshot)
{
	uint32_t r, dispatched = 0;
	int ok = 1;
	int clear_layer, has_bg, write_reactive;
	int written[3];
	int written_count = 0;
	struct
	{
		int32_t rectangle[4];
		int32_t viewport[4];
		uint32_t flags[4];
	} own;

	if (!layer || !rectangles || !rectangle_count || !viewport || !screen ||
		!xgpu_vulkan_image_storage(screen) || !xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	if (reflect.kept_pt_mode > 0)
	{
		struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();

		if (lamps)
			xgpu_vulkan_lt2_set_buffer(&reflect.kept, LT2_BUFFER_OWN_STILL + 1, lamps);
	}
	clear_layer = xgpu_vulkan_image_storage(layer) ? 1 : 0;
	has_bg = bg_snapshot != NULL ? 1 : 0;
	write_reactive = !reflect.kept_post_rr ? 1 : 0;

	written[written_count++] = LT2_REFLECT_GLASS_RATIO;
	if (clear_layer)
		written[written_count++] = LT2_REFLECT_GLASS_LAYER;
	if (write_reactive)
		written[written_count++] = LT2_IMAGE_OWN_DIRECT + 6;

	memset(&own, 0, sizeof(own));
	memcpy(own.viewport, viewport, sizeof(own.viewport));
	own.flags[0] = (reflect.kept_pt_mode > 0 ? 1u : 0u) |
		(clear_layer ? 2u : 0u) |
		(has_bg ? 4u : 0u);
	own.flags[1] = write_reactive ? 1u : 0u;

	xgpu_vulkan_pass_owner("LT2");
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, layer);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_TRACED, bg_snapshot);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, screen);

	for (r = 0; r < rectangle_count && ok; r++)
	{
		uint32_t groups[3];

		if (rectangles[r][2] <= rectangles[r][0] || rectangles[r][3] <= rectangles[r][1])
			continue;
		memcpy(own.rectangle, rectangles[r], sizeof(own.rectangle));
		groups[0] = ((uint32_t)(rectangles[r][2] - rectangles[r][0]) + 7u) / 8u;
		groups[1] = ((uint32_t)(rectangles[r][3] - rectangles[r][1]) + 7u) / 8u;
		groups[2] = 1u;
		ok = dispatched ?
			xgpu_vulkan_lt2_dispatch_nobarrier(&reflect.kept, "lt2_pt_transparents.comp", groups,
				&own, sizeof(own), written, written_count) :
			xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_pt_transparents.comp", groups,
				&own, sizeof(own), written, written_count);
		dispatched++;
	}

	xgpu_vulkan_lt2_section_end();
	xgpu_vulkan_pass_owner(NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_TRACED, NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_RATIO, NULL);

	if (ok && dispatched && !reflect.said_pt_camo)
	{
		reflect.said_pt_camo = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2: PT-native linear-HDR active-camo refraction & Schlick Fresnel active");
	}
	return ok && dispatched;
}
