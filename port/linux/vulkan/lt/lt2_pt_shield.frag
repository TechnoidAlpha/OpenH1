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

void main()
{
    vec3 uvw0 = t0.w != 0.0 ? (t0.xyz / t0.w) : t0.xyz;
    vec3 uvw1 = t1.w != 0.0 ? (t1.xyz / t1.w) : t1.xyz;
    vec4 s0 = texture(stage0, uvw0);
    vec4 s1 = texture(stage1, uvw1);

    // Exact floating-point equivalent of Bungie's 4-stage NV2A plasma contour shader:
    //   ridge = (1 - 2*|s0 - s1|)^2  (electric filaments where the two 3D noise fields cross)
    //   core  = (2*ridge - 1)^2      (white-hot ionized center when ridge >= 0.5)
    float diff_a = s1.a + (0.5 - s0.a);
    float diff_b = s0.b + (0.5 - s1.b);
    float edge_v = (diff_b >= 0.5) ? clamp(diff_a, 0.0, 1.0) : clamp(diff_b, 0.0, 1.0);
    float ridge = clamp(4.0 * edge_v * edge_v, 0.0, 1.0);
    float core = (ridge >= 0.5) ? clamp((2.0 * ridge - 1.0) * (2.0 * ridge - 1.0), 0.0, 1.0) : 0.0;
    float energy = ridge * ridge;

    // Decode Halo's vertex-interpolated Fresnel shield color (d1.rgb: parallel -> perpendicular * tint)
    // into true physical linear HDR light, preserving custom shield & overshield colors.
    vec3 shield_srgb = clamp(d1.rgb, 0.0, 1.0);
    vec3 shield_lin = pow(shield_srgb, vec3(2.2));
    float alpha = clamp(d0.a * d1.a, 0.0, 1.0);

    // Physical linear HDR plasma radiance:
    //   - Translucent plasma energy veil (linearized shield color * ridge^3)
    //   - Hot ionized plasma filament core (pushed cleanly above 1.0 to drive HDR optical bloom)
    //   - Grazing Fresnel rim boost (d1.a carries Halo's perpendicular/parallel Fresnel envelope)
    float fresnel_rim = clamp(d1.a, 0.0, 1.0);
    float rim_boost = 1.0 + 0.65 * pow(fresnel_rim, 1.6);
    vec3 veil_lin = shield_lin * (ridge * energy * 1.45);
    vec3 core_tint = mix(shield_lin, vec3(1.0), 0.62);
    vec3 core_lin = core_tint * (core * energy * 2.65);

    // Subtle high-frequency plasma shimmer from secondary noise field contrast (adds 4K micro-detail)
    float micro = 0.90 + 0.20 * clamp(s0.a * s1.a * 4.0, 0.0, 1.0);
    vec3 hdr_rgb = (veil_lin + core_lin) * (rim_boost * micro);

    // Sanitize strictly finite linear HDR output for hardware additive blend (SRC_ALPHA, ONE).
    if (any(isnan(hdr_rgb)) || any(isinf(hdr_rgb)))
        hdr_rgb = vec3(0.0);
    if (isnan(alpha) || isinf(alpha))
        alpha = 0.0;
    hdr_rgb = clamp(hdr_rgb, vec3(0.0), vec3(24.0));

    out_color = vec4(hdr_rgb, alpha);
}
