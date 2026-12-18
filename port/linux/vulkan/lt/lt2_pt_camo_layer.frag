// LT2_PT_CAMO_LAYER.FRAG
//
// Wave 20B: PT-Native Active Camouflage refraction G-buffer capture.
// Paired with Halo's compiled skinned/rigid/viewmodel active-camo vertex shader
// (_rasterizer_vertex_shader_active_camouflage) and depth-tested EQUAL against
// the window depth buffer (never corrupting opaque VisBuf IDs, zero 1px striping).
// Packs exact refracted primary-screen UV, Fresnel edge density, camo intensity,
// authored tint, and view-space surface perturbation into RGBA32_UINT (shared
// with vkstream_glass.layer, 0 extra 4K VRAM) for lt2_pt_transparents.comp.
#version 460

layout(set = 0, binding = 1, std140) uniform Draw
{
    layout(offset = 40) float alpha_reference;
    layout(offset = 48) vec4 ps_c0[8];
    vec4 ps_c1[8];
    vec4 ps_final_c0;
    vec4 ps_final_c1;
    vec4 fog_color;
    vec4 fog_parameters;
    layout(offset = 496) vec4 texture_scale[4];
    layout(offset = 1520) vec4 material;
    vec4 material_view;
} draw;

// Stage 0: Halo's active_camouflage_distortion cubemap (looked up by eye/normal t0.xyz)
layout(set = 1, binding = 0) uniform samplerCube stage0;

layout(location = 0) in vec4 d0;
layout(location = 1) in vec4 d1;
layout(location = 2) in vec4 t0;
layout(location = 3) in vec4 t1;
layout(location = 4) in vec4 t2;
layout(location = 5) in vec4 t3;
layout(location = 6) in float fog_in;

layout(location = 0) out uvec4 out_camo;

void main()
{
    vec3 lookup = t0.xyz;
    float l2 = dot(lookup, lookup);
    vec4 dist = texture(stage0, l2 > 1.0e-12 ? lookup : vec3(0.0, 0.0, 1.0));
    vec3 n_dist = dist.rgb * 2.0 - 1.0;

    // Exact Halo DOT_ST screen-space refracted UV in secondary target coordinates [0..1].
    // Halo's legacy cache_primary_render_target blitted primary with inverted Y (top -> bottom),
    // so the true primary-viewport normalized UV is (sec_uv.x, 1.0 - sec_uv.y).
    vec2 scale2 = draw.texture_scale[2].xy;
    if (!(scale2.x > 0.0))
        scale2.x = 1.0 / 320.0;
    if (!(scale2.y > 0.0))
        scale2.y = 1.0 / 240.0;
    vec2 sec_uv = vec2(dot(t1.xyz, n_dist), dot(t2.xyz, n_dist)) * scale2;
    vec2 ref_uv = vec2(sec_uv.x, 1.0 - sec_uv.y);
    if (any(isnan(ref_uv)) || any(isinf(ref_uv)))
        ref_uv = vec2(0.5);

    // Fresnel / edge density from Halo's distortion cubemap alpha and grazing perturbation magnitude.
    float edge_density = clamp(dist.a, 0.0, 1.0);
    float n_mag = clamp(length(n_dist.xy), 0.0, 1.0);
    float fresnel_edge = clamp(max(edge_density, n_mag * 0.85), 0.0, 1.0);

    // Intensity from final_combiner_constant_0 alpha (0 < intensity <= 1.0), clamped strictly > 0
    // so out_camo.y != 0u is an exact valid-texel sentinel.
    float intensity = clamp(draw.material_view.w > 0.0 ? draw.material_view.w : draw.ps_final_c0.a, 0.002, 1.0);

    // Authored camo tint color (standard vs hyper-stealth) and distance-attenuated edge weight.
    // draw.material.x > 0.5 indicates _active_camouflage_tint_edge_density_bit is set.
    vec3 tint_rgb = clamp(d0.rgb, 0.0, 1.0);
    float dist_falloff = clamp(d0.a, 0.0, 1.0);
    float edge_tint_w = (draw.material.x > 0.5) ? (dist_falloff * edge_density) : dist_falloff;

    // Perturbed view-space XY normal for PT sky/environment grazing reflection & chromatic dispersion.
    vec2 n_view = clamp(n_dist.xy, vec2(-1.0), vec2(1.0));
    if (any(isnan(n_view)) || any(isinf(n_view)))
        n_view = vec2(0.0);

    out_camo = uvec4(
        packHalf2x16(clamp(ref_uv, vec2(-0.5), vec2(1.5))),
        packHalf2x16(vec2(fresnel_edge, intensity)),
        packUnorm4x8(vec4(tint_rgb, clamp(edge_tint_w, 0.0, 1.0))),
        packHalf2x16(n_view));
}
