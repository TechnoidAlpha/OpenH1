// DECAL_BLOOD.FRAG
//
// 4K procedural path-traced wet blood puddles & micro-droplets:
// Replaces Halo CE's flat low-resolution 2001 blood decal bitmaps with
// high-resolution domain-warped organic liquid splatters + satellite droplets,
// preserving Halo's exact species colors (human crimson, Grunt cyan-blue,
// Elite violet, Hunter orange, Flood olive-green) via stage0 + vertex tint,
// Beer-Lambert liquid thickness absorption (deep glossy pooled center,
// translucent stained rim), analytical meniscus curvature normals, and
// real path-traced clearcoat reflection / rim catchlights in compose.frag.
// Compiled offline by tools/vulkan_lt_shaders.py; bound by xgpu_vulkan_stream.c.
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

layout(set = 1, binding = 0) uniform sampler2D stage0;

layout(location = 0) in vec4 d0;
layout(location = 1) in vec4 d1;
layout(location = 2) in vec4 t0;
layout(location = 3) in vec4 t1;
layout(location = 4) in vec4 t2;
layout(location = 5) in vec4 t3;
layout(location = 6) in float fog_in;

layout(location = 0) out vec4 out_albedo;
layout(location = 1) out vec4 out_emission;
layout(location = 2) out vec4 out_specular;
layout(location = 3) out vec4 out_decal_light;

vec2 projected(vec4 t)
{
    return t.w != 0.0 ? t.xy / t.w : t.xy;
}

float hash21(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec2 hash22(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

float vnoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash21(i + vec2(0.0, 0.0));
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float fbm(vec2 p)
{
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 4; ++i)
    {
        v += a * vnoise(p);
        p = rot * p * 2.04 + vec2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

// Smooth organic puddle + tendrils + satellite droplets in UV space [0, 1]^2.
// Anchored to Halo's sprite macro envelope so smear/splat shapes stay faithful to the
// original decal while gaining crisp 4K liquid contours, meniscus rims, and micro-droplets.
void eval_blood_fluid(vec2 uv, float orig_mask, float seed, out float coverage, out float thickness, out float rim_glint)
{
    vec2 p = uv * 2.0 - 1.0;
    float r = length(p);
    float ang = atan(p.y, p.x);

    // Deterministic per-sprite orientation & organic warp offset
    float rot_a = seed * 2.3999632;
    mat2 R = mat2(cos(rot_a), -sin(rot_a), sin(rot_a), cos(rot_a));
    vec2 pr = R * p;
    vec2 off = vec2(sin(seed * 13.7), cos(seed * 9.3)) * 4.5;

    // Domain-warped organic liquid lobes
    vec2 warp = vec2(
        fbm(pr * 2.6 + off + vec2(1.3, 4.7)),
        fbm(pr * 2.6 + off + vec2(8.2, 2.9))
    ) - 0.5;

    // Radial splash streaks (high-velocity impact tendrils)
    float streak = fbm(vec2(cos(ang) * 2.2 + seed * 1.7, sin(ang) * 2.2 - seed * 1.1) + warp * 0.9);
    float fine_edge = fbm(pr * 7.5 + warp * 1.6 + off);

    // Combine original sprite macro presence with procedural fluid field so smears stay elongated
    // and splats stay organic, always cleanly zeroing before UV quad boundaries.
    float quad_fade = smoothstep(0.98, 0.72, max(abs(p.x), abs(p.y))) * smoothstep(1.02, 0.76, r);
    float proc_r = r - (streak - 0.48) * 0.34 - (fine_edge - 0.5) * 0.14;
    float proc_field = 0.62 - proc_r;

    // Anchor procedural field gently to Halo's original bitmap footprint (smooth low-frequency guide)
    float anchored = mix(proc_field, (orig_mask - 0.36) * 0.85 + (fine_edge - 0.5) * 0.24 + (streak - 0.5) * 0.16, 0.62);
    float field = anchored * quad_fade;

    // Crisp surface-tension satellite micro-droplets scattered around the impact splash
    float drop_field = -1.0;
    vec2 cell_uv = pr * 4.6 + off * 0.25;
    vec2 ci = floor(cell_uv);
    vec2 cf = fract(cell_uv) - 0.5;
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            vec2 g = ci + vec2(float(dx), float(dy));
            vec2 rnd = hash22(g + vec2(seed * 3.1, seed * 5.7));
            vec2 d_pos = vec2(float(dx), float(dy)) + (rnd - 0.5) * 0.68 - cf;
            float dist_d = length(d_pos);
            float rad_d = mix(0.05, 0.18, rnd.x * rnd.y);
            // Only spawn droplets in the splash zone around the main puddle
            float zone = smoothstep(0.95, 0.50, r) * smoothstep(0.05, 0.22, orig_mask + max(proc_field, 0.0));
            if (rnd.x > 0.42 && zone > 0.05)
                drop_field = max(drop_field, (rad_d * zone - dist_d) * 1.8);
        }
    }

    float combined = max(field, drop_field);
    float aa = clamp(fwidth(combined) * 1.15, 0.004, 0.055);
    coverage = smoothstep(-aa, aa, combined);

    // Liquid dome thickness profile: steep curved surface-tension meniscus at the boundary,
    // smoothly pooling thicker toward the interior with subtle organic depth ripples.
    float depth_raw = clamp(combined * 3.2, 0.0, 1.0);
    float ripple = 0.90 + 0.20 * fbm(pr * 9.0 + warp * 1.1 + off);
    thickness = pow(depth_raw, 0.48) * ripple * coverage;

    // Analytical screen-space meniscus slope normal -> crisp glossy rim catchlight
    float gx = dFdx(thickness);
    float gy = dFdy(thickness);
    float slope = length(vec2(gx, gy));
    // Normalize against screen-space UV scale so rim width looks physical at any distance
    float uv_scale = max(length(vec2(dFdx(uv.x), dFdy(uv.y))), 1.0e-4);
    float meniscus = clamp((slope / (uv_scale * 16.0)) * smoothstep(0.02, 0.25, coverage) *
        (1.0 - smoothstep(0.65, 0.96, depth_raw)), 0.0, 1.0);
    // Subtle directional top-left specular bias on the meniscus bead
    float dir_glint = clamp(dot(normalize(vec2(gx, gy) + vec2(1.0e-5)), normalize(vec2(-0.55, 0.83))) * 0.5 + 0.5, 0.0, 1.0);
    rim_glint = meniscus * (0.45 + 0.55 * dir_glint);
}

void main()
{
    uint code = uint(draw.material.x + 0.5);
    uint mode = (code >> 8u) & 15u;
    float seed = float(code & 63u) + 1.0;

    vec2 uv = projected(t0) * draw.texture_scale[0].xy;
    if (uv.x <= 0.002 || uv.x >= 0.998 || uv.y <= 0.002 || uv.y >= 0.998)
        discard;

    // Smoothly sample stage0 (4-tap tiny offset blur) to extract Halo's exact species hue and macro
    // footprint without inheriting blocky 2001 DXT texel edges.
    vec2 tex_step = 1.5 / max(vec2(textureSize(stage0, 0)), vec2(1.0));
    vec4 s0 = texture(stage0, uv);
    vec4 s1 = texture(stage0, uv + vec2( tex_step.x,  tex_step.y));
    vec4 s2 = texture(stage0, uv + vec2(-tex_step.x,  tex_step.y));
    vec4 s3 = texture(stage0, uv + vec2( tex_step.x, -tex_step.y));
    vec4 s4 = texture(stage0, uv + vec2(-tex_step.x, -tex_step.y));
    vec4 orig = s0 * 0.40 + (s1 + s2 + s3 + s4) * 0.15;

    float fade = clamp(1.0 - d0.a, 0.0, 1.0);
    bool is_mult = (mode == 1u || mode == 2u);
    bool is_emit = (mode == 5u || mode == 6u);

    // Derive macro mask from alpha (OVER/EMISSION) or darkness/saturation (MULTIPLY/DOUBLE_MULTIPLY)
    float orig_mask;
    vec3 species_gamma;
    if (is_mult)
    {
        vec3 base_c = clamp(orig.rgb * d0.rgb, 0.0, 1.0);
        float c_min = min(base_c.r, min(base_c.g, base_c.b));
        float c_max = max(base_c.r, max(base_c.g, base_c.b));
        orig_mask = clamp(max(1.0 - c_min, (c_max - c_min) * 1.2) * (orig.a > 0.01 ? orig.a : 1.0), 0.0, 1.0);
        species_gamma = base_c;
    }
    else
    {
        orig_mask = clamp(orig.a, 0.0, 1.0);
        species_gamma = clamp(orig.rgb * d0.rgb, 0.0, 1.0);
    }

    // Reconstruct saturated species pigment hue even near faded/dark texels
    float s_max = max(species_gamma.r, max(species_gamma.g, species_gamma.b));
    vec3 pigment_gamma = s_max > 0.02 ? clamp(species_gamma / max(s_max, 0.25), 0.0, 1.0) : vec3(0.45, 0.04, 0.04);

    float coverage, thickness, rim_glint;
    eval_blood_fluid(uv, orig_mask, seed, coverage, thickness, rim_glint);
    float alpha = clamp(coverage * fade, 0.0, 1.0);
    if (alpha < 0.015)
        discard;

    // Beer-Lambert liquid depth absorption: deep rich wet pigment in pooled center,
    // slightly lighter translucent stain along thin edges (never chalky pastel).
    vec3 pigment_lin = pow(max(pigment_gamma, vec3(0.0)), vec3(2.2));
    vec3 deep_lin = pow(max(pigment_gamma, vec3(0.0)), vec3(3.1)) * 0.52;
    vec3 fluid_lin = mix(pigment_lin * 0.82, deep_lin, smoothstep(0.18, 0.85, thickness));

    // Encode wet clearcoat + analytical meniscus sheen into out_decal_light.a (>= 64.0)
    // so compose.frag modulates real path-traced specular & diffuse light across the liquid.
    float wet_strength = clamp(alpha * (0.42 * smoothstep(0.10, 0.65, thickness) + 0.78 * rim_glint), 0.0, 1.0);
    vec4 wet_mark = vec4(0.0, 0.0, 0.0, 64.0 + wet_strength * 64.0);

    if (mode == 1u || mode == 2u || mode == 3u)
    {
        // MULTIPLY / DOUBLE_MULTIPLY / UNDER (DST_COLOR, ZERO):
        // Tint and darken underlying metallic floor via Beer-Lambert transmission.
        vec3 transmit = mix(vec3(1.0), clamp(fluid_lin * 1.15 + vec3(0.02), vec3(0.02), vec3(0.95)), alpha * 0.92);
        out_albedo = vec4(transmit, 1.0);
        out_emission = vec4(transmit, 1.0);
        out_specular = vec4(1.0);
        out_decal_light = wet_mark;
        return;
    }
    if (is_emit)
    {
        // Bioluminescent blood (e.g. Hunter glow): rich fluid core with subtle soft rim emission.
        vec3 glow_lin = fluid_lin * (0.55 + 0.65 * thickness) * alpha;
        out_albedo = vec4(0.0, 0.0, 0.0, mode == 6u ? alpha : 0.0);
        out_emission = vec4(glow_lin, mode == 6u ? alpha : 0.0);
        out_specular = vec4(0.0);
        out_decal_light = wet_mark;
        return;
    }

    // Default OVER (SRC_ALPHA, ONE_MINUS_SRC_ALPHA): standard human/Grunt/Elite/Flood blood splatters.
    // Smooth alpha lets dark wet metal floor subtly read through thin stained edges while pooling opaque in center.
    float pool_alpha = clamp(alpha * mix(0.68, 0.96, smoothstep(0.15, 0.75, thickness)), 0.0, 0.98);
    out_albedo = vec4(fluid_lin, pool_alpha);
    out_emission = vec4(0.0, 0.0, 0.0, pool_alpha);
    out_specular = vec4(0.0);
    out_decal_light = wet_mark;
}
