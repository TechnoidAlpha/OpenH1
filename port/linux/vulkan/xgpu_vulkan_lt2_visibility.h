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
struct xgpu_vulkan_image;
struct xgpu_vulkan_lt2_frame;

/* the lt2 frame just drawn kept (its slots, uniforms and scene), for the
tests that come after it in its submission */
void xgpu_vulkan_lt2_visibility_keep(const struct xgpu_vulkan_lt2_frame *frame);
/* a test taken, to be traced through that frame's scene with the frame's
others (xgpu_vulkan_lt2_visibility_flush), each ray nothing stops adding 1
to the visibility counts at word counter (xgpu_vulkan_visibility_counter_take);
not where no lt2 frame was drawn in this submission: the test counts 0, its
glow hidden. Nonzero where work outside the passes was recorded now (the
tests waiting traced: the caller binds its targets again) */
int xgpu_vulkan_lt2_visibility_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter);
/* the tests waiting traced (the frame's end: the stream's); nonzero where
that work was recorded */
int xgpu_vulkan_lt2_visibility_flush(void);
/* Pure-PT procedural HDR optical sun corona & lens flare composited at native
resolution onto target (must be storage-capable) inside corners [x0,y0,x1,y1]. */
int xgpu_vulkan_lt2_sun_flare(struct xgpu_vulkan_image *target, const int32_t corners[4]);
int xgpu_vulkan_lt2_sun_flare_hdr(struct xgpu_vulkan_image *target, const int32_t corners[4],
	const float hdr[4], float paper_nits, int *tone_mapped);

#endif
