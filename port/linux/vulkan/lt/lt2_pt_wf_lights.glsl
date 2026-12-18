// LT2_PT_WF_LIGHTS.GLSL
//
// Wavefront path tracer lights & visibility module (3/4): thin ordered umbrella include
// hub over the focused lights sub-modules. Depends on lt2_pt_wf_brdf.glsl (and
// transitively lt2_pt_wf_layout.glsl).
//
// Sub-module layout (dependency order; each sub-module has its own #ifndef guard so
// specialized shaders may include only the subset they need):
//   3a. lt2_pt_wf_lights_visibility.glsl -- captured/physical sky, ray-cone & visibility rays
//   3b. lt2_pt_wf_lights_grid.glsl       -- static lamp accessors, near-lists & 3D lamp grid
//   3c. lt2_pt_wf_lights_bvh.glsl        -- Conty & Kulla hierarchical Light BVH & PVS draw
//   3d. lt2_pt_wf_lights_regir.glsl      -- cascaded world-space ReGIR cell ID & lookup
//   3e. lt2_pt_wf_lights_emitters.glsl   -- Arvo solid-angle draws, animated lamps & targets
//   3f. lt2_pt_wf_lights_direct.glsl     -- Karis MRP specular, suns & dynamic lights / RIS

#ifndef LT2_PT_WF_LIGHTS_GLSL
#define LT2_PT_WF_LIGHTS_GLSL

#include "lt2_pt_wf_brdf.glsl"
#include "lt2_pt_wf_lights_visibility.glsl"
#include "lt2_pt_wf_lights_grid.glsl"
#include "lt2_pt_wf_lights_bvh.glsl"
#include "lt2_pt_wf_lights_regir.glsl"
#include "lt2_pt_wf_lights_emitters.glsl"
#include "lt2_pt_wf_lights_direct.glsl"

#endif // LT2_PT_WF_LIGHTS_GLSL
