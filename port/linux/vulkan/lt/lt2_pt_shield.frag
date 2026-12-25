// LT2_PT_SHIELD.FRAG
//
// Wave 20B: PT-Native Linear HDR Energy Shields & Plasma Barriers.
// Replaces Halo CE's 8-bit NV2A combiner shader_transparent_plasma (Spartan/Elite
// personal shield impact & recharge flashes, overshield, Jackal plasma shields,
// 1P viewmodel shield flares) directly inside the single linear HDR (color, depth)
// pass with zero extra render-pass breaks.
// Evaluates dual 3D plasma noise contour interference in full floating-point linear
// HDR with view-angle Fresnel rim boost and hot ionized filament peaks coupled
// cleanly into HDR bloom (lt2_pt_bloom_down.comp / lt2_pt_sun_flare.comp).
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

// Stage 0 & 1: Halo's primary & secondary animated 3D plasma noise volume maps
layout(set = 1, binding = 0) uniform sampler3D stage0;
layout(set = 1, binding = 1) uniform sampler3D stage1;

layout(location = 0) in vec4 d0;
layout(location = 1) in vec4 d1;
layout(location = 2) in vec4 t0;
layout(location = 3) in vec4 t1;
layout(location = 4) in vec4 t2;
layout(location = 5) in vec4 t3;
layout(location = 6) in float fog_in;

layout(location = 0) out vec4 out_color;

// High-frequency 2D hexagonal distance field (0 at cell center, 1 at hex boundary)
float shield_hex_edge(vec2 p)
{
    const vec2 s = vec2(1.0, 1.7320508);
    vec2 a = mod(p, s) - 0.5 * s;
    vec2 b = mod(p - 0.5 * s, s) - 0.5 * s;
    vec2 gv = dot(a, a) < dot(b, b) ? a : b;
    vec2 q = abs(gv);
    float d = max(dot(q, normalize(s)), q.x);
    return clamp(d * 2.0, 0.0, 1.0);
}

void main()
{
    vec3 uvw0 = t0.w != 0.0 ? (t0.xyz / t0.w) : t0.xyz;
    vec3 uvw1 = t1.w != 0.0 ? (t1.xyz / t1.w) : t1.xyz;
    vec4 s0 = texture(stage0, uvw0);
    vec4 s1 = texture(stage1, uvw1);

    // Floating-point plasma contour interference sharpened into fine electric arcs
    // rather than chunky 64px low-res 2001 noise blobs.
    float diff_a = s1.a + (0.5 - s0.a);
    float diff_b = s0.b + (0.5 - s1.b);
    float edge_v = (diff_b >= 0.5) ? clamp(diff_a, 0.0, 1.0) : clamp(diff_b, 0.0, 1.0);
    float ridge = clamp(4.0 * edge_v * edge_v, 0.0, 1.0);
    float arc_wide = pow(ridge, 3.0);
    float arc_fine = pow(ridge, 7.5);

    // High-resolution procedural hexagonal energy lattice in 3D plasma UV space:
    // blends two orthogonal UV projections so curved Elite/Spartan armor never smears
    // and stays razor-sharp at 4K even on 64px retail volume maps.
    float hex_a = shield_hex_edge(uvw0.xy * 18.0 + uvw0.z * 2.5);
    float hex_b = shield_hex_edge(uvw0.yz * 18.0 - uvw0.x * 2.5);
    float hex_cell = max(hex_a, hex_b);
    float hex_line = smoothstep(0.76, 0.96, hex_cell);
    float hex_ripple = hex_line * (0.25 + 0.75 * arc_wide);

    // Decode Halo's vertex-interpolated Fresnel shield color into linear HDR,
    // preserving saturated alien cyan/gold/overshield hues instead of washing to white.
    vec3 shield_srgb = clamp(d1.rgb, 0.0, 1.0);
    vec3 shield_lin = pow(shield_srgb, vec3(2.2));
    float alpha = clamp(d0.a * d1.a, 0.0, 1.0);

    // Fresnel-first translucency: keep front-facing PBR armor clearly visible beneath
    // a delicate shimmering hex lattice while concentrating HDR plasma energy at the rim.
    float fresnel_rim = clamp(d1.a, 0.0, 1.0);
    float rim_curve = pow(fresnel_rim, 2.0);
    float body_veil = mix(0.22, 1.35, rim_curve);

    vec3 lattice_lin = shield_lin * (0.30 * arc_wide + 0.95 * hex_ripple);
    vec3 filament_tint = mix(shield_lin, vec3(1.0), 0.34);
    vec3 filament_lin = filament_tint * (arc_fine * (1.85 + 1.45 * rim_curve));
    vec3 rim_glow = shield_lin * (0.55 * rim_curve * (0.35 + 0.65 * ridge));

    vec3 hdr_rgb = (lattice_lin * body_veil) + filament_lin + rim_glow;

    // Sanitize strictly finite linear HDR output for hardware additive blend (SRC_ALPHA, ONE).
    if (any(isnan(hdr_rgb)) || any(isinf(hdr_rgb)))
        hdr_rgb = vec3(0.0);
    if (isnan(alpha) || isinf(alpha))
        alpha = 0.0;
    hdr_rgb = clamp(hdr_rgb, vec3(0.0), vec3(18.0));

    out_color = vec4(hdr_rgb, alpha);
}
