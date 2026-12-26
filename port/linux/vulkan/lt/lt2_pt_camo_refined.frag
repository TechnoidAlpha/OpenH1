// LT2_PT_CAMO_REFINED.FRAG
//
// Canonical refined-mesh Active Camouflage G-buffer capture: emits the exact same
// RGBA32_UINT camo layer contract as lt2_pt_camo_layer.frag for lt2_pt_transparents.comp
// (refracted viewport UV, Fresnel edge density, camo intensity, authored tint, and
// view-space normal perturbation) directly from the posed refined skinned mesh.
#version 460

layout(push_constant) uniform CamoRefinedPush
{
    mat4 model_to_clip;
    vec4 view_right_refract;  // xyz = camera right in object space, w = refract UV scale
    vec4 view_up_intensity;   // xyz = camera up in object space, w = camo intensity (0..1]
    vec4 cam_obj_falloff;     // xyz = camera eye in object space, w = distance falloff rate
    uvec4 meta_tint;          // x = corners_at, y = skinned_at, z = packUnorm4x8(tint,1), w = flags
} pc;

layout(location = 0) in vec3 v_pos_obj;
layout(location = 1) in vec3 v_nrm_obj;
layout(location = 2) in vec2 v_vp_uv;

layout(location = 0) out uvec4 out_camo;

void main()
{
    vec3 N = v_nrm_obj;
    float n2 = dot(N, N);
    N = (n2 > 1.0e-12) ? (N * inversesqrt(n2)) : vec3(0.0, 0.0, 1.0);
    if (!gl_FrontFacing)
        N = -N;

    vec3 to_eye = pc.cam_obj_falloff.xyz - v_pos_obj;
    float dist = length(to_eye);
    vec3 V = (dist > 1.0e-6) ? (to_eye / dist) : vec3(0.0, 0.0, 1.0);

    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    // Project surface normal into screen-space view basis (+x right, +y up)
    vec2 n_view = vec2(dot(N, pc.view_right_refract.xyz), dot(N, pc.view_up_intensity.xyz));
    n_view = clamp(n_view, vec2(-1.0), vec2(1.0));
    if (any(isnan(n_view)) || any(isinf(n_view)))
        n_view = vec2(0.0);

    // Physical optical refraction offset in normalized viewport UV (top-down Vulkan Y: -n_view.y)
    float refract_scale = clamp(pc.view_right_refract.w, 0.0, 0.16);
    vec2 delta_uv = vec2(n_view.x, -n_view.y) * refract_scale;
    vec2 ref_uv = v_vp_uv + delta_uv;
    if (any(isnan(ref_uv)) || any(isinf(ref_uv)))
        ref_uv = v_vp_uv;

    // Grazing edge density matching Halo's active-camo distortion cubemap alpha & grazing slope
    float grazing = pow(1.0 - ndotv, 1.65);
    float n_mag = clamp(length(n_view), 0.0, 1.0);
    float fresnel_edge = clamp(max(grazing, n_mag * 0.85), 0.0, 1.0);

    float intensity = clamp(pc.view_up_intensity.w, 0.002, 1.0);

    // Authored camo tint & distance-attenuated edge weight
    vec4 tint_u = unpackUnorm4x8(pc.meta_tint.z);
    float falloff_rate = max(pc.cam_obj_falloff.w, 0.0);
    float dist_falloff = (falloff_rate > 1.0e-5) ? clamp(1.0 - dist * falloff_rate, 0.0, 1.0) : 1.0;
    float edge_tint_w = ((pc.meta_tint.w & 1u) != 0u) ? (dist_falloff * grazing) : dist_falloff;

    out_camo = uvec4(
        packHalf2x16(clamp(ref_uv, vec2(-0.5), vec2(1.5))),
        packHalf2x16(vec2(fresnel_edge, intensity)),
        packUnorm4x8(vec4(clamp(tint_u.rgb, 0.0, 1.0), clamp(edge_tint_w, 0.0, 1.0))),
        packHalf2x16(n_view));
}
