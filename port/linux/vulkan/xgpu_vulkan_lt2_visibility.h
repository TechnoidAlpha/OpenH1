/*
XGPU_VULKAN_LT2_VISIBILITY.H

lt2's visibility tests counted by rays (xgpu_vulkan_lt2_visibility.c): the
glows' and lens flares' occlusion tests with the ray-traced lighting
(xgpu_stream.h's VISIBILITY_RAYS), traced by lt2's own kernel in the place
of the old pass's (xgpu_vulkan_lt_indirect_rays). On the render thread.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_VISIBILITY_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_VISIBILITY_H

#include <stdint.h>

struct xgpu_stream_visibility_rays;
struct xgpu_vulkan_lt2_frame;

/* the lt2 frame just drawn kept (its slots, uniforms and scene), for the
tests that come after it in its submission */
void xgpu_vulkan_lt2_visibility_keep(const struct xgpu_vulkan_lt2_frame *frame);
/* the test traced now through that frame's scene, each ray nothing stops
adding 1 to the visibility counts at word counter
(xgpu_vulkan_visibility_counter_take); 0 where it cannot be (no lt2 frame
drawn in this submission, its kernel not made yet) and nothing counted:
the test counts 0, its glow hidden */
int xgpu_vulkan_lt2_visibility_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter);

#endif
