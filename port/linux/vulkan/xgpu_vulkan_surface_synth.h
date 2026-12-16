/*
XGPU_VULKAN_SURFACE_SYNTH.H

Track 4 — Unified GPU PBR Surface Derivation Layer:
Data-driven registry and GPU bake cache that synthesizes mipmapped tangent-space
normal (+ micro-height) and physical PBR ORM (+ tint-safe albedo modulation) maps
from verified retail Xbox bitmaps, bound directly into material_draw.frag's
existing NORMAL_MAP (binding 4) and ORM_MAP (binding 5) slots in PT mode.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_SURFACE_SYNTH_H
#define __HALO_LINUX_XGPU_VULKAN_SURFACE_SYNTH_H

#include <stdint.h>
#include "xgpu_vulkan.h"

struct xgpu_vulkan_image;
struct xgpu_vulkan_texture;

enum xgpu_surface_synth_recipe
{
	XGPU_SURFACE_SYNTH_NONE = 0,
	XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS = 1,
	XGPU_SURFACE_SYNTH_CYBORG_RUBBER_HANDS = 2,
};

struct xgpu_surface_synth_result
{
	struct xgpu_vulkan_image *normal_map;
	struct xgpu_vulkan_image *orm_map;
	VkSampler sampler;
	int baked_now; /* nonzero if GPU targets were switched to bake this entry */
};

/* Look up and lazily GPU-bake (once per unique recipe + source textures) the derived
 * PBR normal & ORM maps for a normalized Halo shader tag path (e.g.
 * "characters/cyborg/fp/shaders/armor hands"). Returns nonzero if synthesized maps
 * were produced and written to *out; returns 0 if disabled, unmatched, or source
 * bitmap dimensions do not match the verified retail layout. */
int xgpu_vulkan_surface_synth_resolve(const char *material_name,
	const struct xgpu_vulkan_texture *stage0,
	const struct xgpu_vulkan_texture *stage1,
	const struct xgpu_vulkan_texture *stage2,
	void (*before_bake)(void),
	struct xgpu_surface_synth_result *out);

/* Advance the LRU frame counter (called once per frame). */
void xgpu_vulkan_surface_synth_frame(uint64_t frame);

/* Free all cached synthesized textures (called on device reset / shader reload / shutdown). */
void xgpu_vulkan_surface_synth_reset(void);

#endif
