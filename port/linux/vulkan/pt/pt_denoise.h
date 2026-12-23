/*
PT_DENOISE.H

Native FP16 ReBLUR temporal + multi-pass A-Trous denoiser for Wavefront Path Tracing.
Drop-in replacement for xgpu_vulkan_pt_resolve() on non-RR paths (AMD RDNA 3.5 iGPU,
FSR 4, native Linux/Vulkan, or DLSS-SR).
*/

#ifndef PT_DENOISE_H
#define PT_DENOISE_H

#include <stdint.h>

struct xgpu_vulkan_lt2_frame;
struct xgpu_vulkan_image;

/* ReBLUR push-constant flag bits (own.seed.w; mirrored in lt2_pt_reblur_*.comp).
 * Bits 15..21 & 25 match lt2_pt_resolve_quad.comp / lt2_pt_wf_compose.glsl. */
#define REBLUR_FLAG_QUAD_DI        (1u << 0u)   /* 2x2 rotating quad DI (PRIM_RAD W/2 x H/2) */
#define REBLUR_FLAG_CHECKER_DI     (1u << 1u)   /* 2x1 alternating checker DI (PRIM_RAD W/2 x H) */
#define REBLUR_FLAG_HALF_UP        (1u << 2u)   /* half-res INDIRECT_HALF + PRIM_RAD + WF_BUF_RESULTS */
#define REBLUR_FLAG_WF_SURF        (1u << 3u)   /* WF_IMG_DI_SURF_CURR / WF_IMG_PT_MAT active */
#define REBLUR_FLAG_REACTIVE_OUT   (1u << 4u)   /* Pass 1 writes dynamic-lighting reactive mask to PT_IMG_ATROUS_DIFF_OUT */
#define REBLUR_FLAG_CAM_POSE_STILL (1u << 6u)   /* Unjittered camera pose unchanged (only TAA/FSR subpixel jitter moved) */
#define REBLUR_FLAG_POST_STAB      (1u << 7u)   /* Pass 3 fuses post-A-Trous temporal stabilization on diffuse & specular */
#define REBLUR_FLAG_COMPOSE_OUT    (1u << 15u)  /* 32768u: fuse opaque+sky compose into LT2_IMAGE_COMPOSE_OUT */
#define REBLUR_FLAG_COMPOSE_CLEAR  (1u << 16u)  /* 65536u: clear sky with atmospheric fog */
#define REBLUR_FLAG_COMPOSE_AIR    (1u << 17u)  /* 131072u: apply volumetric sun-in-air */
#define REBLUR_FLAG_INTERLEAVED    (1u << 18u)  /* 262144u: 2*W x H interleaved diffuse/specular PT_IMG_LIGHT_NOW */
#define REBLUR_PHASE_SHIFT         20u          /* bits 20..21: quad/checker phase */
#define REBLUR_FLAG_NO_FAST        (1u << 26u)  /* HALO_REBLUR_ADAPTIVE=0: disable adaptive tap-skipping */

/* Specialization constant (constant_id = 0) for lt2_pt_reblur_temporal.comp */
#define REBLUR_TEMPORAL_MODE_FULL    0u
#define REBLUR_TEMPORAL_MODE_HALF    1u
#define REBLUR_TEMPORAL_MODE_CHECKER 2u
#define REBLUR_TEMPORAL_MODE_QUAD    3u

/* Specialization constant (constant_id = 0) for lt2_pt_reblur_atrous.comp */
#define REBLUR_SPEC_INTERMEDIATE   0u
#define REBLUR_SPEC_FINAL_COMPOSE  1u
#define REBLUR_SPEC_STEP1_LDS      2u
#define REBLUR_SPEC_WIDE_DIAG      4u

/* Whether the native ReBLUR denoiser is active (default 1; HALO_PT_REBLUR=0 disables). */
int pt_denoise_enabled(void);

/* Pre-declare (or unreserve when rr != 0) ReBLUR's 6 A-Trous scratch images in
 * pt_transient_pool before pt_wf_ensure_images() realises the shared alias heap,
 * ensuring a single unified heap build at frame start with zero mid-frame rebuilds. */
void pt_denoise_reserve_transients(const struct xgpu_vulkan_lt2_frame *frame, int rr);

/* Run ReBLUR temporal accumulation + multi-pass A-Trous denoising (+ optional fused compose).
 * Exact drop-in signature matching xgpu_vulkan_pt_resolve().
 * Requires Wavefront PT surface buffers (wf_surf != 0); returns NULL on failure or legacy
 * non-wavefront paths so the caller can fall back cleanly. */
struct xgpu_vulkan_image *pt_denoise_run(
	struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *raw,
	struct xgpu_vulkan_image *compose_into,
	int compose_clear,
	int compose_air,
	const int32_t full_corners[4],
	int wf_surf,
	uint32_t wf_max_rays,
	int *composed_out);

#endif /* PT_DENOISE_H */
