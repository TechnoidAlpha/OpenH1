/*
XGPU_VULKAN_LT2_EFFECTS.C

lt2, lane I: the frame's effects as a medium a ray passes through, so that
they show in reflections (xgpu_vulkan_lt2.h's lane I). A stub until the lane
writes it: no effects (the scene's structure stands in at set 0 binding 8,
the lane's row's count 0).
*/

#include "xgpu_vulkan_lt2.h"

#include <string.h>

void xgpu_vulkan_lt2_effects_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	memset(frame->common->lane[LT2_LANE_EFFECTS], 0, sizeof(frame->common->lane[0]));
}

void xgpu_vulkan_lt2_effects_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	xgpu_vulkan_lt2_set_effects_structure(frame, VK_NULL_HANDLE);
}

void xgpu_vulkan_lt2_effects_prepare(void)
{
}

void xgpu_vulkan_lt2_effects_debug(struct xgpu_vulkan_lt2_frame *frame)
{
	(void)frame;
}
