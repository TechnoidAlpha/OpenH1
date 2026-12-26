/*
XGPU_VULKAN_FSR4.H

display.temporal_aa "fsr" by AMD FSR 4 where it can be (xgpu_vulkan_fsr4.c):
AMD's own upscaler, from the FidelityFX SDK's signed Vulkan DLLs
(amd_fidelityfx_loader_vk.dll, amd_fidelityfx_upscaler_vk.dll), which the
game does not carry: the player puts them in a folder beside the game (or
names one in HALO_FSR4_DIR). On Windows they are loaded as they are; on
Linux through ffx-vk-linux (port/third_party/ffx-vk-linux), a loader of
Windows DLLs with no Wine, built beside the game as libffx_vk_linux.so.
Anywhere they are missing, the GPU has no FSR 4 (AMD's own check: the
Radeon RX 6000, 7000 and 9000 series, and some of AMD's integrated GPUs),
FSR 4's picture is found black where the view is not, or anything fails,
FSR 4 is disabled (no upscaler; native fallback). Render thread alone,
as the core.
*/

#ifndef XGPU_VULKAN_FSR4_H
#define XGPU_VULKAN_FSR4_H

#include "xgpu_vulkan_fsr.h"

/* (the device's making) whether FSR 4 may be used on this GPU: an AMD one
(vendor) with AMD's DLLs found, and on Linux the bridge; its features are
then asked for (device_make): else none of it changes the device */
int xgpu_vulkan_fsr4_wanted(uint32_t vendor);
/* (the device made) what of FSR 4's wants it was made with: the
cooperative matrices' conversions (VK_EXT_cooperative_matrix_maintenance_1,
which the bridge's shaders are told of), whether the device has integer dot
products + FP16 (DP4A: RDNA 2/3/3.5/4, including Steam Deck / Van Gogh —
FSR4L-i8 uses DP4A and zero cooperative matrix ops), and whether it is an
integrated GPU (auto-selects FSR 4 Lite on AMD iGPUs such as Radeon 8060S and
Steam Deck / Van Gogh unless overridden by HALO_FSR4_MODEL / FFXVK_FSR4_MODEL) */
void xgpu_vulkan_fsr4_device(const struct xgpu_vulkan_fsr_device *device, VkPhysicalDevice physical,
	int matrix_conversions, int has_dot, int integrated);
/* whether AMD's DLLs and this GPU actually offer FSR 4 (checked once, instant
0 when not wanted or no DLLs were found) */
int xgpu_vulkan_fsr4_available(void);
/* the window's view upscaled by FSR 4 into its destination; 0 where it is
not (FSR 4 not here, or failed: linear blit fallback in xgpu_vulkan_fsr.c) */
int xgpu_vulkan_fsr4_upscale(int window, const struct xgpu_vulkan_fsr_frame *frame);
/* (the device idle) its contexts let go of; _stop: its check of its
picture's readback alone (before the core's readbacks stop) */
void xgpu_vulkan_fsr4_destroy(void);
void xgpu_vulkan_fsr4_stop(void);

#endif
