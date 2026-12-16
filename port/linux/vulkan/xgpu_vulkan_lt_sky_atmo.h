/*
XGPU_VULKAN_LT_SKY_ATMO.H

Track 2: Hillaire (EGSR 2020) physical atmosphere LUTs, deterministic
volumetric clouds, layered sky compositing, and unified octahedral sky
radiance (LT2_IMAGE_SKY_MIP / LT2_IMAGE_SKY).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT_SKY_ATMO_H
#define __HALO_LINUX_XGPU_VULKAN_LT_SKY_ATMO_H

#include <stdint.h>
#include "xgpu_stream.h"

struct xgpu_vulkan_image;
struct xgpu_vulkan_lt2_frame;

/* Update active physical sky parameters from XGPU_WORLD_AO_MESH_SKY_ATMO (NULL disables). */
void xgpu_vulkan_lt_sky_atmo_set(const struct xgpu_world_rt_sky_atmo *atmo);

/* Nonzero when Hillaire physical sky atmosphere is active for the current map/sky. */
int xgpu_vulkan_lt_sky_atmo_active(void);
float xgpu_vulkan_lt_sky_atmo_night_factor(void);

/* Register this frame's preserved celestial & foreground scenery layers from xgpu_vulkan_stream.c. */
void xgpu_vulkan_lt_sky_atmo_set_layers(struct xgpu_vulkan_image *celestial,
	struct xgpu_vulkan_image *scenery, int has_celestial, int has_scenery);

/* Pre-warm all 6 lt2_sky_* compute pipelines during xgpu_vulkan_lt2_prepare(). */
void xgpu_vulkan_lt_sky_atmo_prepare(void);

/* Phase 1 (before PT trace, reflections & volume grid): upload LT2_BUFFER_SKY_ATMO,
update transmittance/multiscatter/sky-view LUTs when dirty, and refresh the unified
octahedral sky radiance map (LT2_IMAGE_SKY_MIP + LT2_IMAGE_SKY + hardware mip chain). */
void xgpu_vulkan_lt_sky_atmo_prepare_luts(struct xgpu_vulkan_lt2_frame *frame);

/* Phase 2 (before PT/LT2 compose): raymarch half-res volumetric clouds (zero-cost
indoor tile skip) and composite physical atmosphere + preserved celestials + clouds +
preserved scenery directly into LT2_IMAGE_COMPOSE_OUT over sky pixels alone. */
void xgpu_vulkan_lt_sky_atmo_compose(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *compose_into, int clear_sky,
	const int32_t full_corners[4], int rr_target);

/* Release GPU images & buffers (shutdown or device reset). */
void xgpu_vulkan_lt_sky_atmo_shutdown(void);

#endif
