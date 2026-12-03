// LT2_EFFECTS.GLSL
//
// lt2, lane I's interface (xgpu_vulkan_lt2.h, docs/lt2.md): what a ray meets of the frame's effects (particles,
// contrails, beams, sprites, muzzle flashes) over its first distance units from origin along the unit direction: rgb
// the light they add toward the origin, a the share of what lies behind them they let through (1: none in the way).
// A reader composes: seen = effects.rgb + effects.a * behind. Lane I owns it; the others include it read-only.

#ifndef LT2_EFFECTS_GLSL
#define LT2_EFFECTS_GLSL

// (pass.lane[LT2_LANE_EFFECTS].x: the effects in the structure this frame, 0 none)
vec4 lt2_effects_along(vec3 origin, vec3 direction, float distance)
{
    return vec4(0.0, 0.0, 0.0, 1.0);
}

#endif
