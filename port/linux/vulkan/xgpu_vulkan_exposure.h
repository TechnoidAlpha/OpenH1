/*
XGPU_VULKAN_EXPOSURE.H

The ray-traced lighting's camera's auto exposure, a test's alone
(HALO_RT_AUTO_EXPOSURE=1: the camera's exposure is 1 otherwise, as
Classic's; once display.rt_auto_exposure), metered from the view's light
and adapted in time on the GPU, with nothing read back (xgpu_hdr.h's
XGPU_HDR_CAMERA_KEY; xgpu_vulkan_exposure.c, lt/lt2_exposure_meter.comp
and lt2_exposure_adapt.comp). Render thread alone.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_EXPOSURE_H
#define __HALO_LINUX_XGPU_VULKAN_EXPOSURE_H

#include "xgpu_vulkan.h"

/* (xgpu_vulkan_post_tone_map, before its draw) the view's light in the
rectangle of view metered (its surfaces': not the sky, where the pre-pass
drew none (xgpu_vulkan_exposure_surfaces), else where the material pass
drew none, else where depth, the view's, is the far plane's; every pixel
without any), its exposure adapted, and the
exposure copied
by the GPU into the float at offset of the buffer uniforms (the tone map's
uniforms' window.y), all as work outside the passes before the tone map's
draw. 0 where there is no exposure for it (none could be made or metered
yet): the float left as the CPU wrote it, 1 */
int xgpu_vulkan_exposure_meter(struct xgpu_vulkan_image *view, struct xgpu_vulkan_image *depth,
	const int32_t rectangle[4], VkBuffer uniforms, VkDeviceSize offset);

/* (lt2's frame) this frame's pre-pass inputs (RGBA32_UINT, the view's
size: XGPU_WORLD_AO_INPUT_PRESENT where a surface was drawn), which tell the
meter the surfaces from the sky before the material pass's albedo or the
depth do; NULL none. Taken by the next tone map of the same frame: given
again for each view's frame */
void xgpu_vulkan_exposure_surfaces(struct xgpu_vulkan_image *inputs);

/* a cut (a map's start, a camera's jump): each view's next exposure the one
its frame asks for, at once, not adapted toward it */
void xgpu_vulkan_exposure_cut(void);

/* prepare the auto-exposure compute pipelines and buffers upfront */
void xgpu_vulkan_exposure_prepare(void);

#endif
