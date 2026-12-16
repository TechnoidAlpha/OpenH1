#ifndef XGPU_VULKAN_PT_RESOLVE_H
#define XGPU_VULKAN_PT_RESOLVE_H

struct xgpu_vulkan_lt2_frame;
struct xgpu_vulkan_image;

/* The playable path's filtered light, in the same two-lobe layout as raw.
Returns NULL when the frame must use its raw sample. */
struct xgpu_vulkan_image *xgpu_vulkan_pt_resolve(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *raw);

#endif
