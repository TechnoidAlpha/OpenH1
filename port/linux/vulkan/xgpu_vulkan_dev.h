/*
XGPU_VULKAN_DEV.H

debug.agent_link's commands to the renderer (xgpu_vulkan_dev.c): the render
stream's DEV_COMMAND, played on the render thread between frames.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_DEV_H
#define __HALO_LINUX_XGPU_VULKAN_DEV_H

#include <stdint.h>

/* a command's text, bytes long, not terminated: "set NAME=value -NAME ..." or
"reload [folder]" */
void xgpu_vulkan_dev_command(const char *text, uint32_t bytes);

#endif
