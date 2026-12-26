#ifndef XGPU_VULKAN_PT_RESOLVE_H
#define XGPU_VULKAN_PT_RESOLVE_H

#include <stdint.h>

struct xgpu_vulkan_lt2_frame;
struct xgpu_vulkan_image;

/* The playable path's filtered light, in the same two-lobe layout as raw.
When compose_into is non-NULL, fuses pure-PT opaque/sky compose directly into
compose_into (setting *composed_out = 1) so AMD FSR 4 / non-RR skips AO compose.
Returns NULL when the frame must use its raw sample. */
struct xgpu_vulkan_image *xgpu_vulkan_pt_resolve(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *raw,
	struct xgpu_vulkan_image *compose_into, int compose_clear, int compose_air, const int32_t full_corners[4],
	int wf_surf, uint32_t wf_max_rays, int *composed_out);

#endif
