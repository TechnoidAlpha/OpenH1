#ifndef XGPU_VULKAN_PT_MEAN_H
#define XGPU_VULKAN_PT_MEAN_H

#include <stdint.h>

struct xgpu_vulkan_image;
struct xgpu_vulkan_lt2_frame;

/* The replay calls begin/end around exactly one held play. End returns its
one-based sample number, or zero if a reference view was missing or ambiguous. */
void xgpu_vulkan_pt_mean_begin(uint32_t play);
uint32_t xgpu_vulkan_pt_mean_end(void);
void xgpu_vulkan_pt_mean_composed(const struct xgpu_vulkan_image *light);
struct xgpu_vulkan_image *xgpu_vulkan_pt_mean(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *raw);
/* Photo Mode progressive Welford running-mean accumulation (lt2_pt_mean.comp),
using dedicated ping-pong RGBA32F buffers freed immediately on exit. */
struct xgpu_vulkan_image *xgpu_vulkan_pt_mean_photo(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *raw, uint32_t sample_index);
void xgpu_vulkan_pt_mean_photo_free(void);

#endif
