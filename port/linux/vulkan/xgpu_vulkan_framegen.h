/*
XGPU_VULKAN_FRAMEGEN.H

display.frame_generation in the Vulkan backend (docs/temporal-aa.md, "Frame
generation"): a frame generated between each two the game draws, shown
between them, paced, for twice the frames on screen. An option on top of
the frames the game really draws (their input, their latency), off by
default. The generator is a technique's: NVIDIA DLSS Frame Generation
(xgpu_vulkan_dlss.c, through the DLSS add-on's module) now, AMD FSR's
frame generation later, each the same struct xgpu_vulkan_framegen_generator
over the same inputs; the inputs and the presenting are this file's.

- The inputs: the frame drawn whole (its HUD too, before the frame's last
  pass: the gamma curve and the dither, which then go over each of the
  two), the same frame before its HUD (the back buffer copied once the 3D
  view is upscaled, again after the Panini pass), and the 3D view's depth,
  motion and camera at the upscale (the temporal technique's,
  display.temporal_aa: frame generation needs its motion). One window
  alone (split screen's several: none generated). A display.hdr frame
  (linear light) is generated from its encoding instead: the frame and the
  frame before its HUD (taken again after the tone map) each through the
  frame's last pass (HDR10's PQ: NVIDIA's DLSS-FG Programming Guide's
  "HDR" wants the display-ready signal), the generated frame and the
  encoded drawn one then presented as they are. Not scRGB's linear
  output.
- The presenting: the generated frame presented as soon as it is drawn,
  the drawn frame after it, half a drawn frame's interval later (a thread
  of its own waits for it: the render thread goes on with the next frame),
  as NVIDIA's DLSS-FG Programming Guide's "Presenting Generated Frames"
  paces them. With vsync (FIFO) each is shown at a refresh of its own.
*/

#ifndef XGPU_VULKAN_FRAMEGEN_H
#define XGPU_VULKAN_FRAMEGEN_H

#include "xgpu_vulkan.h"

/* display.frame_generation's techniques */
enum
{
	XGPU_VULKAN_FRAMEGEN_OFF,
	XGPU_VULKAN_FRAMEGEN_DLSS,
	XGPU_VULKAN_FRAMEGEN_COUNT
};

/* a generated frame's inputs, at the generator's call (the images in the
GENERAL layout): the frame drawn (whole), the same before its HUD (NULL:
none), the 3D view's depth (reversed) and motion (xgpu_stream.h's MOTION:
a fraction of the view) and their rectangle (left, top, right, bottom); the
camera, each matrix 16 floats of row vectors (view to clip, clip to view,
clip to the frame before's clip, and back; the depth reversed), its near
and far planes, vertical field of view (radians) and aspect; the history
begun again */
struct xgpu_vulkan_framegen_inputs
{
	struct xgpu_vulkan_image *color, *hudless, *depth, *motion;
	int32_t rectangle[4];
	float view_to_clip[16], clip_to_view[16], clip_to_previous[16], previous_to_clip[16];
	float near_plane, far_plane, field_of_view, aspect;
	int reset;
	/* the colour (and the frame before its HUD) HDR10's PQ, else SDR */
	int hdr;
	/* active frame's Halton sub-pixel jitter in render pixels ([-0.5, 0.5], 0 when unjittered) */
	float jitter[2];
};

/* a technique's generator: its name (the log's); whether it can run here;
the generated frame recorded into output (made here: the colour's size
and format), 1 done */
struct xgpu_vulkan_framegen_generator
{
	const char *name;
	int (*available)(void);
	int (*generate)(const struct xgpu_vulkan_framegen_inputs *inputs, struct xgpu_vulkan_image *output);
};

/* the device made (render thread): the presenting's thread's calls, and the
backend's timeline semaphore (a submission's work done at its number) */
struct xgpu_vulkan_framegen_device
{
	VkDevice device;
	PFN_vkGetDeviceProcAddr get_device_proc_addr;
	VkSemaphore timeline;
	int low_latency2;
};
void xgpu_vulkan_framegen_start(const struct xgpu_vulkan_framegen_device *device);
/* (the device idle) */
void xgpu_vulkan_framegen_stop(void);

/* display.frame_generation (any thread): XGPU_VULKAN_FRAMEGEN_* */
void xgpu_vulkan_framegen_mode(int mode);
/* (render thread) 1 while a technique is asked for and its generator can
run: the swapchain then has an image more, held for the drawn frame */
int xgpu_vulkan_framegen_active(void);
/* (render thread) 1 where a technique's generator can run (the stream's
capabilities: the setting offered) */
int xgpu_vulkan_framegen_available(int mode);

/* (render thread, the stream) a window's 3D view upscaled (MOTION's
_UPSCALE): its target's depth and motion and the view's rectangle in them;
the target it was upscaled into (the back buffer: copied as the frame
before its HUD) and its rectangle there; the camera's near and far planes
and vertical field of view; the motion resolve's reprojection (rows, from
the game's clip position to the frame before's: xgpu_stream.h's
struct xgpu_motion_pass); the history begun again */
struct xgpu_vulkan_framegen_view
{
	struct xgpu_vulkan_image *depth, *motion, *destination;
	int32_t source[4], destination_rectangle[4];
	float near_plane, far_plane, field_of_view;
	float reproject[4][4];
	/* active frame's Halton sub-pixel jitter in render pixels ([-0.5, 0.5], 0 when unjittered) */
	float jitter[2];
	int reset;
};
void xgpu_vulkan_framegen_view(const struct xgpu_vulkan_framegen_view *view);
/* (render thread, the stream) the view drawn again into its target before
the HUD (the Panini pass): the target's image now, copied again */
void xgpu_vulkan_framegen_view_redrawn(struct xgpu_vulkan_image *target);

/* (display.hdr) an image through the frame's last pass, into the pass's
own image (or the image itself where it changes nothing); NULL if it cannot
be (xgpu_vulkan.c's frame_encoded) */
typedef struct xgpu_vulkan_image *(*xgpu_vulkan_framegen_encode)(struct xgpu_vulkan_image *image);
/* (render thread, the frame's end) the frame generated before image, the
frame just drawn (recorded now, before its presenting), or NULL: none
asked for, no view this frame (a menu, split screen), the generator
failed. hdr: the frame is display.hdr's, generated from its encoding by
encode; *drawn is then the encoded frame drawn, presented as it is (else
image itself) */
struct xgpu_vulkan_image *xgpu_vulkan_framegen_generate(struct xgpu_vulkan_image *image, int hdr,
	xgpu_vulkan_framegen_encode encode, struct xgpu_vulkan_image **drawn);
/* (render thread) the generated frame presented, by the submission serial */
void xgpu_vulkan_framegen_generated(uint64_t serial);

/* flags for xgpu_vulkan_framegen_present_later: a generated frame (presented
immediately once queued, out-of-band Reflex marker, counted via
host_render_stream_frame_generated); a FIFO/vsync swapchain (no manual
half-interval sleep: FIFO shows each present at its own refresh) */
#define XGPU_VULKAN_FRAMEGEN_PRESENT_GENERATED 1
#define XGPU_VULKAN_FRAMEGEN_PRESENT_FIFO 2

/* (render thread) a present queued on the presenting thread (info: one
swapchain, its image's index and the semaphore its submission signals; serial
that submission): generated frames present immediately in FIFO order after
the prior drawn frame, and drawn frames wait for their paired generated frame
to complete plus half the drawn frames' median interval (skipped under FIFO) */
void xgpu_vulkan_framegen_present_later(PFN_vkQueuePresentKHR queue_present, VkQueue queue,
	const VkPresentInfoKHR *info, uint64_t serial, uint64_t reflex_id, int flags);
/* (render thread) non-blocking count of presents currently pending or active
on the presenting thread */
uint32_t xgpu_vulkan_framegen_pending(void);
/* (render thread) waits until fewer than limit presents remain pending on the
presenting thread */
void xgpu_vulkan_framegen_wait_below(uint32_t limit);
/* (render thread) waits up to timeout_ns for at least one pending present on
the presenting thread to finish */
void xgpu_vulkan_framegen_wait_progress(uint64_t timeout_ns);
/* (render thread) non-blocking read-and-clear of the presenting thread's last
present result (VK_SUCCESS where none failed since) */
VkResult xgpu_vulkan_framegen_poll_result(void);
/* (render thread) waits until the thread has no present held (before a
non-FG present, a swapchain made again, the device idle); its last present's
result, VK_SUCCESS where there was none since */
VkResult xgpu_vulkan_framegen_presented(void);
/* the queue's and the swapchain's calls one at a time between the render
thread and the presenting's thread (vkQueueSubmit, vkAcquireNextImageKHR,
vkQueuePresentKHR) */
void xgpu_vulkan_framegen_queue_lock(void);
void xgpu_vulkan_framegen_queue_unlock(void);

#endif
