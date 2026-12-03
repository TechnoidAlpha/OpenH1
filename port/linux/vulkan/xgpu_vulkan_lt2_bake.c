/*
XGPU_VULKAN_LT2_BAKE.C

lt2, lane C: the bake of the still world's light and the still image (xgpu_vulkan_lt2.h's lane C).
A stub until the lane writes it (docs/lt2.md): it shows the contract's use,
its image made, put in its slot and its kernel dispatched.
*/

#include "xgpu_vulkan_lt2.h"

#include <stddef.h>
#include <string.h>

static struct xgpu_vulkan_image *lt2_bake_image;

void xgpu_vulkan_lt2_bake_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	/* (the lane's row of the common uniforms: lt/lt2_still.glsl's reading of it) */
	memset(frame->common->lane[LT2_LANE_STILL], 0, sizeof(frame->common->lane[0]));
}

void xgpu_vulkan_lt2_still_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3];
	int written = LT2_IMAGE_STILL;

	lt2_bake_image = xgpu_vulkan_lt2_image(lt2_bake_image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!lt2_bake_image)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL, lt2_bake_image);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (xgpu_vulkan_lt2_dispatch(frame, "lt2_still.comp", groups, NULL, 0, &written, 1))
		frame->still = lt2_bake_image;
}

void xgpu_vulkan_lt2_bake_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_still.comp");
}

int xgpu_vulkan_lt2_bake_ready(void)
{
	return 0;
}

void xgpu_vulkan_lt2_bake_changed(const float (*boxes)[2][3], int count)
{
	(void)boxes;
	(void)count;
}
