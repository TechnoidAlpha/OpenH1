/*
XGPU_VULKAN_POST.H

display.anti_aliasing's passes for the Vulkan backend (xgpu_vulkan_post.c):
FXAA or SMAA antialias a window's 3D view before the HUD and menus
are drawn over it (their GLSL: tools/vulkan_post_shaders.py).
Supersampling and multisampling are the front end's and the core's. And
display.hdr's tone map and encoding (port/linux/src/xgpu_hdr.c's shaders).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_POST_H
#define __HALO_LINUX_XGPU_VULKAN_POST_H

#include <stdint.h>

struct xgpu_vulkan_image;

struct xgpu_hdr_frame;
struct xgpu_vulkan_output;

/* the pipelines of FXAA, or of SMAA's passes, for a target of a format
(XGPU_VULKAN_FORMAT_BGRA8, or display.hdr's RGBA16F), and SMAA's lookup
textures, made now; queued for the pipelines' compiler instead where
preparing (a map's preparation, which waits for them); 0 if they cannot be
made (logged; once 0, it stays so) */
int xgpu_vulkan_post_prepare(int smaa, uint8_t format, int preparing);
/* Prepare the tile-culled compute SMAA pipelines upfront (0 if unavailable). */
int xgpu_vulkan_post_smaa_cs_prepare(void);

/* FXAA, or SMAA, over the corners x0, y0 to x1, y1 (pixels from row 0) of a
layer of a BGRA8 or RGBA16F target, in the stream's order; the targets
bound before are not bound after. moved (NULL: none) is where the caller
keeps the target: over all of a target of one layer, the view is drawn
into an image of the target's description, put there in its place (the
target's image then the passes' own, which the caller no longer
destroys). 0 if its pipelines cannot be made */
int xgpu_vulkan_post_anti_alias(int smaa, struct xgpu_vulkan_image *target, uint32_t layer, const int32_t corners[4],
	struct xgpu_vulkan_image **moved);

/* display.panini (port/linux/game/panini.c): its pipeline for a target of
a format (BGRA8, or display.hdr's RGBA16F) and a number of samples, made
now or queued where preparing, 0 if it cannot be (logged once); and the
corners of a layer of such a target drawn again through the Panini
projection (port/linux/include/panini_projection.h): read from source (not
multisampled: the target's pixels, resolved), drawn into into (the same
image, or the target's multisampled attachment, every sample of a pixel
given the pixel's value, so that what is drawn over it after is
multisampled and resolved with it); projection its d, s, magnification at
the middle, 0, and the rectilinear view's tangents at the corners' left,
right, top and bottom. In the stream's order; the targets bound before are
not bound after. moved as anti-aliasing's, where into is source. 0 if it
was not drawn */
int xgpu_vulkan_post_panini_prepare(uint8_t format, uint32_t samples, int preparing);
int xgpu_vulkan_post_panini(struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *into, uint32_t layer,
	const int32_t corners[4], const float projection[8], struct xgpu_vulkan_image **moved);

/* display.hdr (docs/hdr.md). The tone map's pipeline for an RGBA16F target
of a number of samples drawn with a depth attachment (XGPU_VULKAN_FORMAT_
D24S8) or none, made now or queued where preparing; 0 if it cannot be.
The tone map over the corners of a target (its first layer), in the pass
drawing into it and its depth (bound after as they are, so that the pass
goes on): a draw reading each pixel where it is drawn (the core's local
reads), its colour alone written; hdr the mode and the peak; paper_nits
paper white's nits (the camera's operator's: xgpu_hdr.h's
XGPU_HDR_MODE_CAMERA). */
int xgpu_vulkan_post_prepare_hdr(uint8_t depth_format, uint32_t samples, int preparing);
void xgpu_vulkan_post_tone_map(struct xgpu_vulkan_image *target, struct xgpu_vulkan_image *depth,
	const int32_t corners[4], const float hdr[4], float paper_nits);
/* The frame's last pass before the swapchain (the core's options'
encode, #1108): encode_prepare makes its pipelines at the start, for the
swapchains' formats (XGPU_VULKAN_FORMAT_RGBA16F, scRGB's;
XGPU_VULKAN_FORMAT_RGB10A2, HDR10's and a 10-bit SDR swapchain's;
XGPU_VULKAN_FORMAT_BGRA8, SDR's), as the loading screen's presentation may
draw it while a map is prepared: 0 if they cannot be made (logged). encode
draws the frame (BGRA8 or RGBA16F, the frame's values) scaled to the
output's size (sharply by its factors), encoded (xgpu_hdr.c's hdr_encode:
the frame's paper white, peak, output and SDR curve; an SDR output curved
by the output's power) and dithered to its levels, into an image of its own
of the format, in the stream's order, and returns it; the targets bound
before are not bound after. NULL if it cannot. */
int xgpu_vulkan_post_encode_prepare(void);
struct xgpu_vulkan_image *xgpu_vulkan_post_encode(struct xgpu_vulkan_image *image, const struct xgpu_hdr_frame *frame,
	uint8_t format, const struct xgpu_vulkan_output *output);
struct xgpu_vulkan_image *xgpu_vulkan_post_encode_into(struct xgpu_vulkan_image *image, const struct xgpu_hdr_frame *frame,
	uint8_t format, const struct xgpu_vulkan_output *output, struct xgpu_vulkan_image *target);

/* The present step's turn, for a swapchain made for the display's own
orientation while the phone is held another way (Android's pre-rotation:
the compositor then has nothing to turn). prepare makes its pipeline, at the
start (not while a map is prepared, since rotate may be called by the
loading screen's presentation then): 0 if it cannot be made (logged).
rotate draws an image turned by quarter turns clockwise (1 to 3) into an
image of its own (its width and height swapped for an odd count), in the
stream's order, and returns it; the targets bound before are not bound
after. NULL if it cannot. */
int xgpu_vulkan_post_rotate_prepare(void);

/* The loading screen's sharp frame drawn by the GPU (port/linux/src/
loading_art.h): its programs' pipelines made at the start (0 if they cannot
be: the processor draws it), and one of them (XGPU_VULKAN_POST_LOADING,
_LOADING_CAPTION, _LOADING_PICTURE) drawn into an image over a rectangle
(x0, y0, x1, y1) with its four textures and its uniforms (the block's
first five vec4s), in the stream's order; the targets bound before are not
bound after. */
int xgpu_vulkan_post_loading_prepare(void);
void xgpu_vulkan_post_loading(int program, struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	struct xgpu_vulkan_image *const images[4], const float uniforms[5][4]);
struct xgpu_vulkan_image *xgpu_vulkan_post_rotate(struct xgpu_vulkan_image *image, int quarter_turns);

#endif
