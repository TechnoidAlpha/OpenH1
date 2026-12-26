/*
XGPU_VULKAN_FSR.H

display.temporal_aa "fsr" in the Vulkan backend (docs/temporal-aa.md): AMD
FidelityFX Super Resolution 4 (xgpu_vulkan_fsr4.c), wrapped here for the
command stream and device lifecycle. Render thread alone, as the core.
*/

#ifndef XGPU_VULKAN_FSR_H
#define XGPU_VULKAN_FSR_H

#include "xgpu_vulkan.h"

/* the windows whose history is kept apart (split screen's four) */
#define XGPU_VULKAN_FSR_WINDOWS 4

struct xgpu_vulkan_fsr_frame
{
	/* the window's 3D view as drawn: its target's colour (before the tone
	map), depth and motion (xgpu_stream.h's MOTION: RGBA16F, the target's
	size), and its rectangle in them (left, top, right, bottom) */
	struct xgpu_vulkan_image *color, *depth, *motion;
	int32_t source[4];
	/* the target the view is upscaled into (the window's at the display's
	scale), and its rectangle there */
	struct xgpu_vulkan_image *destination;
	int32_t destination_rectangle[4];
	/* the frame's jitter in the source's pixels (x right, y down) */
	float jitter[2];
	/* the camera: its near and far planes (world units), its vertical
	field of view (radians), and the meters in a world unit */
	float near_plane, far_plane, field_of_view, meters;
	/* the history begun again (a cut, a new map, a resize); the colour is
	display.hdr's linear light (else an SDR picture) */
	int reset, hdr;
	/* display.temporal_aa_sharpness, 0 to 1 (0 none): FSR's RCAS; DLSS
	ignores it */
	float sharpness;
};

/* map preparation hook (FSR 4 contexts are created on demand per size) */
void xgpu_vulkan_fsr_prepare(void);
/* opaque colour hook before transparent draws (no-op for FSR 4, whose neural
network detects reactive surfaces natively) */
void xgpu_vulkan_fsr_opaque(int window, struct xgpu_vulkan_image *color, const int32_t rectangle[4]);
/* optional per-frame dynamic-lighting reactivity mask hook from ReBLUR
(wired into FSR 4's dispatch.reactive on the matching frame & window rect) */
void xgpu_vulkan_fsr_lighting_reactive(struct xgpu_vulkan_image *mask, const int32_t rectangle[4]);
/* consume this frame's pending ReBLUR lighting reactive mask if it matches
source rectangle and target dimensions; NULL if none or stale */
struct xgpu_vulkan_image *xgpu_vulkan_fsr_take_reactive(const int32_t source[4], uint32_t width, uint32_t height);
/* the window's view upscaled into its destination by AMD FSR 4; 0 if it could
not be (linearly blitted into destination as a graceful fallback) */
int xgpu_vulkan_fsr_upscale(int window, const struct xgpu_vulkan_fsr_frame *frame);

#endif
