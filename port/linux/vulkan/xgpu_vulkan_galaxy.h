/* XGPU_VULKAN_GALAXY.H - Vulkan image made for ui.map's particle galaxy. */

#ifndef __HALO_LINUX_XGPU_VULKAN_GALAXY_H
#define __HALO_LINUX_XGPU_VULKAN_GALAXY_H

#include "xgpu_vulkan.h"

struct xgpu_stream_texture_stage;

struct xgpu_vulkan_galaxy_device
{
	VkDevice device;
	PFN_vkGetDeviceProcAddr get_device_proc_addr;
	VkPhysicalDeviceMemoryProperties memory;
	VkPipelineCache cache;
	VkPhysicalDeviceType type;
	/* xgpu_vulkan_early_commands, given rather than called by name: ThinLTO
	importing it here (with its core-static vkBeginCommandBuffer wrapper) stalls
	lld-link's PDB writer under -g */
	VkCommandBuffer (*early_commands)(void);
	/* nanoseconds a timestamp tick (debug.pass_times times the galaxy's draws) */
	float timestamp_period;
};

/* The core has made the device and its cache.  The module owns every
pipeline, descriptor, sampler and buffer below. */
int xgpu_vulkan_galaxy_create(const struct xgpu_vulkan_galaxy_device *device);
/* (the caller has waited for the device) */
void xgpu_vulkan_galaxy_destroy(void);
struct xgpu_vulkan_image *xgpu_vulkan_galaxy_image(const struct xgpu_stream_texture_stage *stage);
/* lets go of entries whose replacement image no longer appears in frames */
void xgpu_vulkan_galaxy_frame_end(void);

#endif
