/*
XGPU_VULKAN_DEV.H

debug.agent_link's commands to the renderer (xgpu_vulkan_dev.c): the render
stream's DEV_COMMAND, played on the render thread at a frame's end.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_DEV_H
#define __HALO_LINUX_XGPU_VULKAN_DEV_H

#include <stdint.h>

/* a command's text, bytes long, not terminated: "set NAME=value -NAME ..." or
"reload [folder]"; kept for the frame's end */
void xgpu_vulkan_dev_command(const char *text, uint32_t bytes);
/* the commands kept played, at the frame's end (the stream's frame_end),
so that the next frame is drawn with them whole */
void xgpu_vulkan_dev_frame_end(void);

#endif
