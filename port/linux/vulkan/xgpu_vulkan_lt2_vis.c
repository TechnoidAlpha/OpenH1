/*
XGPU_VULKAN_LT2_VIS.C

lt2, lane B: the visibility image: each pixel's triangle, found once (xgpu_vulkan_lt2.h's lane B).
A stub until the lane writes it (docs/lt2.md): it shows the contract's use,
its image made, put in its slot and its kernel dispatched.
*/

#include "xgpu_vulkan_lt2.h"

#include <stddef.h>
#include <string.h>

static struct xgpu_vulkan_image *lt2_vis_image;

void xgpu_vulkan_lt2_vis_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	/* (the lane's row of the common uniforms: lt/lt2_vis.glsl's reading of it) */
	memset(frame->common->lane[LT2_LANE_VIS], 0, sizeof(frame->common->lane[0]));
}

void xgpu_vulkan_lt2_vis_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3];
	int written = LT2_IMAGE_VIS;

	lt2_vis_image = xgpu_vulkan_lt2_image(lt2_vis_image, XGPU_VULKAN_FORMAT_RGBA32_UINT, frame->width, frame->height);
	if (!lt2_vis_image)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VIS, lt2_vis_image);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (xgpu_vulkan_lt2_dispatch(frame, "lt2_vis.comp", groups, NULL, 0, &written, 1))
		frame->vis = lt2_vis_image;
}

void xgpu_vulkan_lt2_vis_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_vis.comp");
}
