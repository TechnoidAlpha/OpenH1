/*
XGPU_VULKAN_FSR.C

display.temporal_aa "fsr" in the Vulkan backend (docs/temporal-aa.md,
xgpu_vulkan_fsr.h): lean host wrapper around AMD FidelityFX Super Resolution 4
(xgpu_vulkan_fsr4.c). If FSR 4 fails mid-run (for example, its black-picture
check trips), frames fall back cleanly to a linear blit into the destination
so the screen never goes black.

Render thread alone, as the core.
*/

#include "xgpu_vulkan_fsr.h"
#include "xgpu_vulkan_fsr4.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"
#include "host_load_trace.h"

#include <string.h>

static struct
{
	PFN_vkCmdBlitImage vkCmdBlitImage;
	/* per-frame dynamic-lighting reactive mask published by ReBLUR temporal
	for the matching window rectangle and frame number */
	struct xgpu_vulkan_image *reactive;
	int32_t reactive_rectangle[4];
	uint64_t reactive_frame;
	/* (debug.pass_times: the render thread's time recording the frames'
	work, and the frames) */
	double recording;
	uint32_t recorded;
} fsr;

/* (a frame FSR 4 cannot do: the view scaled into the destination as it is,
linearly, rather than nothing) */
static void fallback_blit(const struct xgpu_vulkan_fsr_frame *frame)
{
	struct xgpu_vulkan_image *read[1], *written[1];
	VkCommandBuffer commands;
	VkImageBlit blit;

	if (!fsr.vkCmdBlitImage)
		return;
	read[0] = frame->color;
	written[0] = frame->destination;
	commands = xgpu_vulkan_outside_begin(read, 1, written, 1);
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[0].x = frame->source[0];
	blit.srcOffsets[0].y = frame->source[1];
	blit.srcOffsets[1].x = frame->source[2];
	blit.srcOffsets[1].y = frame->source[3];
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = frame->destination_rectangle[0];
	blit.dstOffsets[0].y = frame->destination_rectangle[1];
	blit.dstOffsets[1].x = frame->destination_rectangle[2];
	blit.dstOffsets[1].y = frame->destination_rectangle[3];
	blit.dstOffsets[1].z = 1;
	/* (the same image at the native scale: nothing to do) */
	if (frame->color != frame->destination)
		fsr.vkCmdBlitImage(commands, xgpu_vulkan_image_handle(frame->color), VK_IMAGE_LAYOUT_GENERAL,
			xgpu_vulkan_image_handle(frame->destination), VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
	xgpu_vulkan_outside_end(commands);
}

void xgpu_vulkan_fsr_prepare(void)
{
	fsr.reactive = NULL;
	fsr.reactive_frame = 0;
}

void xgpu_vulkan_fsr_opaque(int window, struct xgpu_vulkan_image *color, const int32_t rectangle[4])
{
	(void)window;
	(void)color;
	(void)rectangle;
}

void xgpu_vulkan_fsr_lighting_reactive(struct xgpu_vulkan_image *mask, const int32_t rectangle[4])
{
	fsr.reactive = mask;
	fsr.reactive_frame = mask ? xgpu_vulkan_frame_number() : 0;
	if (mask && rectangle)
		memcpy(fsr.reactive_rectangle, rectangle, sizeof(fsr.reactive_rectangle));
	else
		memset(fsr.reactive_rectangle, 0, sizeof(fsr.reactive_rectangle));
}

struct xgpu_vulkan_image *xgpu_vulkan_fsr_take_reactive(const int32_t source[4], uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image *mask = fsr.reactive;
	const struct xgpu_vulkan_image_description *desc;

	if (!mask || !source)
		return NULL;
	if (fsr.reactive_frame != xgpu_vulkan_frame_number())
	{
		fsr.reactive = NULL;
		fsr.reactive_frame = 0;
		return NULL;
	}
	desc = xgpu_vulkan_image_description(mask);
	if (!desc || desc->width != width || desc->height != height ||
		memcmp(fsr.reactive_rectangle, source, sizeof(fsr.reactive_rectangle)) != 0)
		return NULL;
	fsr.reactive = NULL;
	fsr.reactive_frame = 0;
	return mask;
}

int xgpu_vulkan_fsr_upscale(int window, const struct xgpu_vulkan_fsr_frame *frame)
{
	double started = host_pass_times > 0 ? host_load_trace_clock(CLOCK_MONOTONIC) : 0.0;
	int done = !xgpu_vulkan_lt2_pt_unbiased() && xgpu_vulkan_fsr4_upscale(window, frame);

	if (!done && frame->color && frame->destination)
		fallback_blit(frame);
	/* (debug.pass_times: its CPU's share too, every 300 frames) */
	if (host_pass_times > 0)
	{
		fsr.recording += host_load_trace_clock(CLOCK_MONOTONIC) - started;
		if (++fsr.recorded == 300)
		{
			host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"fsr\": %.3f ms of the render thread a window's "
				"frame, recording its passes", fsr.recording * 1000.0 / fsr.recorded);
			fsr.recording = 0.0;
			fsr.recorded = 0;
		}
	}
	return done;
}

int xgpu_vulkan_fsr_create(const struct xgpu_vulkan_fsr_device *device)
{
	memset(&fsr, 0, sizeof(fsr));
	if (!device || !device->device || !device->get_device_proc_addr)
		return 0;
	fsr.vkCmdBlitImage = (PFN_vkCmdBlitImage)device->get_device_proc_addr(device->device, "vkCmdBlitImage");
	return fsr.vkCmdBlitImage != NULL;
}

/* (the device idle) */
void xgpu_vulkan_fsr_destroy(void)
{
	xgpu_vulkan_fsr4_destroy();
	memset(&fsr, 0, sizeof(fsr));
}
