/*
PT_REGISTRY.H

Single-source declarative compute pipeline registry for Path Tracing, Wavefront
PT, glass/water reflections, volumetric air, and support kernels. Centralizes
base shader names, Wave32 subgroup preferences, specialization variants, and
map-load pipeline preparation so runtime dispatch keys never drift from what
xgpu_vulkan_lt2_prepare() compiles upfront.
*/

#ifndef PT_REGISTRY_H
#define PT_REGISTRY_H

#include <stddef.h>
#include <stdint.h>

#define PT_KF_NONE         0u
#define PT_KF_WAVE32       (1u << 0u)
#define PT_KF_SPECIALIZED  (1u << 1u)

#define PT_KERNEL_PREP_SPECS_MAX 32

enum pt_kernel_id
{
	/* Wavefront PT DI, shade, trace, resolve, and support */
	PT_K_WF_DI_UNIFIED = 0,
	PT_K_WF_REGIR_BUILD,
	PT_K_WF_DI_LEGACY,
	PT_K_WF_DI_SHADE_LEGACY,
	PT_K_WF_DI_SHADE_UNIFIED,
	PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED,
	PT_K_WF_DI_VIS,
	PT_K_WF_BOUNCE_RAYGEN,
	PT_K_WF_DI_FUSED_DECOUPLED,
	PT_K_WF_DI_FUSED,
	PT_K_LAMP_GRID,
	PT_K_WF_SORT_PREFIX,
	PT_K_WF_SORT_SCATTER,
	PT_K_WF_TRACE,
	PT_K_WF_TRACE_POSFETCH,
	PT_K_WF_SHADE_BSP,
	PT_K_WF_SHADE_MODEL,
	PT_K_WF_COMBINE,
	PT_K_WF_COMPOSE_RR,
	PT_K_WF_REUSE,
	PT_K_WF_RESOLVE_RR,
	PT_K_WF_HALF_RESOLVE,
	PT_K_WF_HALF_VIS,
	PT_K_SHARC_RESOLVE,

	/* Non-wavefront PT megakernels */
	PT_K_PT,
	PT_K_PT_RR,
	PT_K_PT_FEEDBACK_TILES,
	PT_K_PT_FEEDBACK,
	PT_K_PT_RR_FEEDBACK,
	PT_K_PT_SECONDARY,
	PT_K_PT_RR_SECONDARY,
	PT_K_PT_NATIVE_SELECT,
	PT_K_PT_NATIVE_TRACE,
	PT_K_PT_RR_NATIVE_TRACE,
	PT_K_PT_NATIVE_SCATTER,

	/* PT resolve, ReBLUR denoiser & guides */
	PT_K_RESOLVE_QUAD,
	PT_K_RESOLVE,
	PT_K_REBLUR_TEMPORAL,
	PT_K_REBLUR_ATROUS,
	PT_K_MEAN,
	PT_K_GUIDES,
	PT_K_REFLECT_CUBE_MEAN,

	/* Glass & water reflections */
	PT_K_REFLECT_GLASS,
	PT_K_REFLECT_GLASS_TRACE,
	PT_K_REFLECT_GLASS_SHADE_BSP,
	PT_K_REFLECT_GLASS_SHADE_MODEL,
	PT_K_REFLECT_GLASS_RESOLVE,
	PT_K_REFLECT_GLASS_ANCHOR,
	PT_K_GLASS,
	PT_K_GLASS_TRACE,
	PT_K_REFLECT_WATER,
	PT_K_REFLECT_WATER_TRACE,
	PT_K_REFLECT_WATER_SHADE,
	PT_K_REFLECT_WATER_SHADE_BSP,
	PT_K_REFLECT_WATER_SHADE_MODEL,
	PT_K_WATER_UNDER,

	/* Volumetric air & volume sun */
	PT_K_LIGHTS_AIR_MARK,
	PT_K_LIGHTS_AIR_CARRY,
	PT_K_LIGHTS_AIR,
	PT_K_VOLUME_SUN,

	/* Frame & scale */
	PT_K_FINAL,
	PT_K_SCALE_DOWN,
	PT_K_SCALE_SNAP,

	PT_KERNEL_COUNT
};

struct pt_kernel_desc
{
	enum pt_kernel_id id;
	const char *base_name;
	uint32_t flags;
	uint32_t prep_specs[PT_KERNEL_PREP_SPECS_MAX];
	int prep_spec_count;
};

/* Descriptor lookup (NULL if out of range). */
const struct pt_kernel_desc *pt_kernel_desc_get(enum pt_kernel_id id);

/* Format dispatch key ("base_name@<hex>" if specialized, else "base_name").
   In debug/dev builds (!HALO_RELEASE), logs a warning if spec is not in
   prep_specs[] so un-prepared runtime variants are caught immediately. */
const char *pt_kernel_key(enum pt_kernel_id id, uint32_t spec, char *buf, size_t buf_size);

/* Whether base_name requests Wave32 subgroup size on RDNA (replaces the
   ad-hoc strcmp chain in lt2_stage_wave32_setup). */
int pt_kernel_wants_wave32(const char *base_name);

/* Prepare all glass and water reflection kernels & specialized variants. */
void pt_registry_prepare_glass(void);

/* Prepare every reachable PT, wavefront, glass/water reflect, air, and support
   compute pipeline variant for the current GPU and settings. */
void pt_registry_prepare(int pt_on, int wavefront, int rr_capable, int prefer_wave32,
	int ray_sort, int fused_di, int restir_gi_or_spec, int sharc, int sources_only, int ser_ready);

#endif /* PT_REGISTRY_H */
