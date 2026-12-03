/*
XGPU_VULKAN_LT2_LIGHTS.C

lt2, lane D: the frame's suns and changing lights, and their clusters' reach (xgpu_vulkan_lt2.h's lane D).
A stub until the lane writes it (docs/lt2.md): it shows the contract's use,
its image made, put in its slot and its kernel dispatched.
*/

#include "xgpu_vulkan_lt2.h"

#include <stddef.h>
#include <string.h>

void xgpu_vulkan_lt2_lights_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	/* (the lane's row of the common uniforms: lt/lt2_lights.glsl's reading of it) */
	memset(frame->common->lane[LT2_LANE_LIGHTS], 0, sizeof(frame->common->lane[0]));
}

void xgpu_vulkan_lt2_lights_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	(void)frame;
}

int xgpu_vulkan_lt2_lights_still(const struct xgpu_vulkan_lt2_light **lights)
{
	*lights = NULL;
	return 0;
}

int xgpu_vulkan_lt2_lights_changed(const float (**boxes)[2][3])
{
	*boxes = NULL;
	return 0;
}
