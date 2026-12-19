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

/* Host-resolved outdoor atmospheric biome IDs packed into bits 12..15 of
   struct xgpu_world_rt_sky_atmo::enabled_flags (matching lt2_sky_atmo_common.glsl). */
#define XGPU_SKY_ATMO_BIOME_SHIFT     12u
#define XGPU_SKY_ATMO_BIOME_MASK      15u
#define XGPU_SKY_ATMO_BIOME_TEMPERATE 0u
#define XGPU_SKY_ATMO_BIOME_COASTAL   1u
#define XGPU_SKY_ATMO_BIOME_WOODLAND  2u
#define XGPU_SKY_ATMO_BIOME_ARID      3u
#define XGPU_SKY_ATMO_BIOME_ARCTIC    4u
#define XGPU_SKY_ATMO_BIOME_SWAMP     5u
#define XGPU_SKY_ATMO_BIOME_VOLCANIC  6u

/* Update active physical sky parameters from XGPU_WORLD_AO_MESH_SKY_ATMO (NULL disables). */
void xgpu_vulkan_lt_sky_atmo_set(const struct xgpu_world_rt_sky_atmo *atmo);

/* Nonzero when Hillaire physical sky atmosphere is active for the current map/sky. */
int xgpu_vulkan_lt_sky_atmo_active(void);
float xgpu_vulkan_lt_sky_atmo_night_factor(void);
uint32_t xgpu_vulkan_lt_sky_atmo_biome(void);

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
