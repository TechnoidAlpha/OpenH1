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
          a pixel, the mirror's where the lobe is smooth, else the pixel's
          fixed sample of it; its hit lit from the bake (the structure), the
          probes (an object), the suns with one shadow ray each, the sky map
          on a miss; no second bounce, no cache, no history.

Forward glass's own reflection (xgpu_vulkan_lt2_reflect_glass, below): the
same ray and hit, from the glass's layer, traced just before each glass draw
with this frame's slots.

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
#define LT2_REFLECT_LIST 4u
#define LT2_REFLECT_GROUP 64u
#define LT2_REFLECT_SUN_AT_HIT 1u
#define LT2_REFLECT_SHINE 2u
#define LT2_REFLECT_LIGHTS 4u
#define LT2_REFLECT_LIGHT_SHADOWS 8u
#define LT2_REFLECT_GLASS_LAYER (LT2_IMAGE_OWN_REFLECT + 1)
#define LT2_REFLECT_GLASS_LIGHT (LT2_IMAGE_OWN_REFLECT + 2)
/* the most items one indirect dispatch takes (Vulkan's least
maxComputeWorkGroupCount[0], 65535 groups) */
#define LT2_REFLECT_MOST (65535u * LT2_REFLECT_GROUP)

/* (xgpu_vulkan_lt2_reflect_scale.c's) */
void xgpu_vulkan_lt2_reflect_scale_frame(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_reflect_scale_prepare(void);

static struct
{
	int read, debug, light_shadows;
	float least;
	struct xgpu_vulkan_image *image;
	struct xgpu_vulkan_buffer *list;
	uint32_t capacity;
	/* forward glass's: this frame's lt2 frame kept (its slots and
	uniforms, valid until its submission ends: kept_serial), its light */
	struct xgpu_vulkan_lt2_frame kept;
	uint64_t kept_serial;
	int kept_valid;
	struct xgpu_vulkan_image *glass_light;
	int said_glass;
} reflect;

static float lt2_reflect_least(void)
{
	if (!reflect.read)
	{
		const char *given = getenv("HALO_LT2_REFLECT_LEAST");
		const char *debug = getenv("HALO_LT2_REFLECT_DEBUG");
		const char *shadows = getenv("HALO_LT2_REFLECT_LIGHT_SHADOWS");

		reflect.read = 1;
		reflect.debug = debug ? atoi(debug) : 0;
		reflect.light_shadows = !shadows || atoi(shadows) != 0;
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
	row[2] = LT2_REFLECT_SUN_AT_HIT | LT2_REFLECT_SHINE | LT2_REFLECT_LIGHTS |
		(reflect.light_shadows ? LT2_REFLECT_LIGHT_SHADOWS : 0u);
	/* (HALO_LT2_REFLECT_DEBUG, checking: lt/lt2_reflect.glsl's LT2_REFLECT_DEBUG_*) */
	row[3] = (uint32_t)reflect.debug;
}

void xgpu_vulkan_lt2_reflect_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3], capacity = frame->common->lane[LT2_LANE_REFLECT][1];
	int written[2];

	reflect.image = xgpu_vulkan_lt2_image(reflect.image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!reflect.image)
		return;
	/* (the list made larger as the frame grows; never smaller. The old one
	is not freed: work in flight may still read it, and the backend has no
	deferred release of a buffer) */
	if (!reflect.list || reflect.capacity < capacity)
	{
		struct xgpu_vulkan_buffer *list = xgpu_vulkan_lt2_buffer(LT2_REFLECT_LIST * 4u + capacity * 4u);

		if (!list)
			return;
		reflect.list = list;
		reflect.capacity = capacity;
	}
	/* (the materials' reflection scales: their buffer in its slot, made
	again a bake at a time: xgpu_vulkan_lt2_reflect_scale.c) */
	xgpu_vulkan_lt2_reflect_scale_frame(frame);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_REFLECT, reflect.image);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_REFLECT, reflect.list);
	xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_REFLECT, 0, LT2_REFLECT_LIST * 4u, 0);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	written[0] = LT2_IMAGE_REFLECT;
	written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_REFLECT);
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_select.comp", groups, NULL, 0, written, 2))
	{
		/* (no image of ours in the slot: the final reads its stand-in, 0) */
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_REFLECT, NULL);
		return;
	}
	frame->reflect = reflect.image;
	/* (where the trace is not made yet, the image as the selection left
	it: cleared) */
	(void)xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_reflect_trace.comp", LT2_BUFFER_OWN_REFLECT, 0, NULL, 0,
		written, 1);
	reflect.kept = *frame;
	reflect.kept_serial = xgpu_vulkan_serial();
	reflect.kept_valid = 1;
}

void xgpu_vulkan_lt2_reflect_prepare(void)
{
	xgpu_vulkan_lt2_reflect_scale_prepare();
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_select.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_trace.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_glass.comp");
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

struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass(struct xgpu_vulkan_image *layer, const int32_t rectangle[4])
{
	const struct xgpu_vulkan_image_description *size;
	uint32_t groups[3];
	int32_t own[4];
	int written = LT2_REFLECT_GLASS_LIGHT, ok;

	if (!layer || !rectangle || !xgpu_vulkan_lt2_reflect_glass_ready())
		return NULL;
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return NULL;
	size = xgpu_vulkan_image_description(layer);
	/* (made again at another size: never one the occlusion sets still name) */
	if (reflect.glass_light && (xgpu_vulkan_image_description(reflect.glass_light)->width != size->width ||
		xgpu_vulkan_image_description(reflect.glass_light)->height != size->height))
		xgpu_vulkan_lt_glass_set(NULL);
	reflect.glass_light = xgpu_vulkan_lt2_image(reflect.glass_light, XGPU_VULKAN_FORMAT_RGBA16F, size->width,
		size->height);
	if (!reflect.glass_light)
		return NULL;
	memcpy(own, rectangle, sizeof(own));
	groups[0] = (uint32_t)(rectangle[2] - rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(rectangle[3] - rectangle[1] + 7) / 8;
	groups[2] = 1;
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, layer);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, reflect.glass_light);
	ok = xgpu_vulkan_lt2_dispatch(&reflect.kept, "lt2_reflect_glass.comp", groups, own, sizeof(own), &written, 1);
	/* (the slots as the frame left them: the next glass's layer is its own) */
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LAYER, NULL);
	xgpu_vulkan_lt2_set_image(&reflect.kept, LT2_REFLECT_GLASS_LIGHT, NULL);
	if (!ok)
		return NULL;
	if (!reflect.said_glass)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: forward glass's reflection its own mirror ray, lit from the bake");
	reflect.said_glass = 1;
	return reflect.glass_light;
}
