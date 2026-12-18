// LT2_PT_WF_COMMON.GLSL
//
// Umbrella header for the striped wavefront path tracer (lt2_pt_wf_*.comp,
// lt2_pt_ser_*.r*, lt2_pt_regir_build.comp, lt2_pt_lamp_grid.comp,
// lt2_bake_lamp_covers.comp). Included after lt2_common.glsl.
//
// Modular layout (dependency order; each module has its own #ifndef guard so
// specialized shaders may include only the subset they need):
//   1. lt2_pt_wf_layout.glsl  -- flags, slot contracts, PtVertex, packing, G-buffer & queues
//   2. lt2_pt_wf_brdf.glsl    -- RNG/STBN blue noise, lobe sampling, GGX/Smith/Fresnel BRDF
//   3. lt2_pt_wf_lights.glsl  -- sky, visibility rays, Light BVH, ReGIR, lamps, suns & dynamic
//   4. lt2_pt_wf_history.glsl -- ReSTIR GI/Spec/DI reservoirs, surface match, SHaRC & secondary

#ifndef LT2_PT_WF_COMMON_GLSL
#define LT2_PT_WF_COMMON_GLSL

#include "lt2_pt_wf_layout.glsl"
#include "lt2_pt_wf_brdf.glsl"
#include "lt2_pt_wf_lights.glsl"
#include "lt2_pt_wf_history.glsl"

#endif // LT2_PT_WF_COMMON_GLSL
