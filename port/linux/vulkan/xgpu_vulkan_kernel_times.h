/*
XGPU_VULKAN_KERNEL_TIMES.H

debug.kernel_times (HALO_KERNEL_TIMES): each unit of a timed frame's GPU work
(a kernel launched, a pass's draws of one kind, the ray-traced scene's
builds, a setting's work) timed under its own label. xgpu_vulkan.c writes the
timestamps where the work changes and reads them back; this file sums them by
label and logs them (xgpu_vulkan_kernel_times.c). Render thread alone.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_KERNEL_TIMES_H
#define __HALO_LINUX_XGPU_VULKAN_KERNEL_TIMES_H

#include <stdint.h>

#define XGPU_VULKAN_KERNEL_LABEL 96
/* the label of a submission's first timestamp: the time before it is no
work's (the GPU between submissions) */
#define XGPU_VULKAN_KERNEL_GAP 0

/* a timestamp read back: the GPU's clock, the label of the work between the
timestamp before it on the GPU and it, and whether it ends one more piece of
that work (a piece ended by two timestamps, a pass's draws and its stores,
counts once) */
struct xgpu_vulkan_kernel_mark
{
	uint64_t ticks;
	uint16_t label;
	uint8_t counted, available;
};

/* the label's number (the same text, the same number) */
uint16_t xgpu_vulkan_kernel_label(const char *text);

/* the label's text ("" for a number never given) */
const char *xgpu_vulkan_kernel_label_text(uint16_t label);

/* a timed frame's timestamps, in the order they were recorded (not the
order the GPU ran them: they are sorted by their times), each tick
tick_milliseconds long, mask the clock's valid bits; summed, and logged
every 30 frames */
void xgpu_vulkan_kernel_frame(uint64_t frame, struct xgpu_vulkan_kernel_mark *marks, uint32_t count,
	double tick_milliseconds, uint64_t mask);

/* a timed frame's whole GPU time, as debug.gpu_stats measures it (two
timestamps about the frame's work), for the summary's comparison */
void xgpu_vulkan_kernel_measured(double milliseconds);

/* a timed frame left out: too many timestamps, or some never written */
void xgpu_vulkan_kernel_dropped(const char *why);

#endif
