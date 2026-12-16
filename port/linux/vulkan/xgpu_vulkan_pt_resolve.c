#include "xgpu_vulkan_pt_resolve.h"
#include "xgpu_vulkan_lt2.h"

#include <string.h>

/* Lane B uses its public visibility image. Four of its unused private slots
carry PT history after the visibility pass. See lt2_pt_resolve.comp. */
enum
{
	PT_LIGHT_BEFORE = LT2_IMAGE_OWN_VIS,
	PT_SURFACE_BEFORE,
	PT_LIGHT_NOW,
	PT_SURFACE_NOW
};

struct xgpu_vulkan_image *xgpu_vulkan_pt_resolve(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *raw)
{
	static struct xgpu_vulkan_image *light[2], *surface[2];
	static uint32_t width, height, parity;
	static int32_t rectangle[4];
	static unsigned generation;
	static uint64_t last;
	static int valid;
	uint64_t number = xgpu_vulkan_frame_number();
	uint32_t next = parity ^ 1u;
	uint32_t reuse = valid && !frame->cut && number == last + 1 && width == frame->width && height == frame->height &&
		!memcmp(rectangle, frame->rectangle, sizeof(rectangle));
	int written[] = { PT_LIGHT_NOW, PT_SURFACE_NOW };
	uint32_t groups[] = {
		(uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8,
		(uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8, 1
	};

	if (xgpu_vulkan_lt2_settings_fresh(&generation))
		reuse = 0;
	valid = 0;
	light[next] = xgpu_vulkan_lt2_image(light[next], XGPU_VULKAN_FORMAT_RGBA32F, 2 * frame->width, frame->height + 1);
	surface[next] = xgpu_vulkan_lt2_image(surface[next], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame->width, frame->height);
	if (!light[next] || !surface[next])
		return NULL;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FINAL, raw);
	xgpu_vulkan_lt2_set_image(frame, PT_LIGHT_BEFORE, reuse ? light[parity] : NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_SURFACE_BEFORE, reuse ? surface[parity] : NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_LIGHT_NOW, light[next]);
	xgpu_vulkan_lt2_set_image(frame, PT_SURFACE_NOW, surface[next]);
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_resolve.comp", groups, &reuse, sizeof(reuse), written, 2))
		return NULL;
	parity = next;
	width = frame->width;
	height = frame->height;
	memcpy(rectangle, frame->rectangle, sizeof(rectangle));
	last = number;
	valid = 1;
	return light[parity];
}
