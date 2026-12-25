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

// Smooth 4K organic liquid contours & meniscus curvature anchored strictly to Halo's
// sprite footprint (sprite-sheet safe: works on 2x2 splat atlases, 2x1 smears, and
// wall-clipped polygons without assuming a centered [0,1]^2 quad or bleeding into
// transparent background texels).
void eval_blood_fluid(vec2 uv, float orig_mask, float seed, out float coverage, out float thickness, out float rim_glint)
{
    // Deterministic per-sprite domain warp in sprite-sheet-invariant UV space
    float rot_a = seed * 2.3999632;
    mat2 R = mat2(cos(rot_a), -sin(rot_a), sin(rot_a), cos(rot_a));
    vec2 pr = R * (uv * 14.0);
    vec2 off = vec2(sin(seed * 13.7), cos(seed * 9.3)) * 5.3;

    vec2 warp = vec2(
        fbm(pr * 1.15 + off + vec2(1.3, 4.7)),
        fbm(pr * 1.15 + off + vec2(8.2, 2.9))
    ) - 0.5;
    float fine_edge = fbm(pr * 2.8 + warp * 1.4 + off);
    float micro_edge = fbm(pr * 6.0 - warp * 0.9 + off * 1.7);

    // Refine the smooth low-res bitmap contour into crisp 4K liquid edges & organic
    // droplets ONLY where the original bitmap actually has blood (orig_mask > 0.04).
    // Modulating the perturbation by mask_gate guarantees zero bleed into blank quad corners.
    float mask_gate = smoothstep(0.04, 0.26, orig_mask);
    float organic_perturb = ((fine_edge - 0.5) * 0.28 + (micro_edge - 0.5) * 0.12) * mask_gate;
    float field = (orig_mask - 0.22) + organic_perturb;

    // Subtle surface-tension satellite micro-droplets strictly inside the sprite's spray halo
    float drop_field = -1.0;
    if (orig_mask > 0.05 && orig_mask < 0.42)
    {
        vec2 cell_uv = pr * 1.85 + off * 0.35;
        vec2 ci = floor(cell_uv);
        vec2 cf = fract(cell_uv) - 0.5;
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dx = -1; dx <= 1; ++dx)
            {
                vec2 g = ci + vec2(float(dx), float(dy));
                vec2 rnd = hash22(g + vec2(seed * 3.1, seed * 5.7));
                vec2 d_pos = vec2(float(dx), float(dy)) + (rnd - 0.5) * 0.65 - cf;
                float dist_d = length(d_pos);
                float rad_d = mix(0.06, 0.19, rnd.x * rnd.y);
                float zone = smoothstep(0.05, 0.20, orig_mask);
                if (rnd.x > 0.52 && zone > 0.05)
                    drop_field = max(drop_field, (rad_d * zone - dist_d) * 1.4);
            }
        }
    }

    float combined = max(field, drop_field);
    float aa = clamp(fwidth(combined) * 1.25, 0.008, 0.065);
    coverage = smoothstep(-aa, aa, combined) * smoothstep(0.02, 0.10, orig_mask);

    // Liquid dome thickness profile: curved surface-tension meniscus at the boundary,
    // pooling thicker toward the core with subtle organic depth ripples.
    float depth_raw = clamp(combined * 2.2, 0.0, 1.0);
    float ripple = 0.90 + 0.20 * fbm(pr * 3.4 + warp * 1.1 + off);
    thickness = pow(depth_raw, 0.52) * ripple * coverage;

    // Analytical screen-space meniscus slope normal -> subtle glossy rim catchlight
    float gx = dFdx(thickness);
    float gy = dFdy(thickness);
    float slope = length(vec2(gx, gy));
    float uv_scale = max(length(vec4(dFdx(uv), dFdy(uv))) * 0.70710678, 1.0e-4);
    float meniscus = clamp((slope / (uv_scale * 22.0)) * smoothstep(0.08, 0.35, coverage) *
        (1.0 - smoothstep(0.60, 0.94, depth_raw)), 0.0, 1.0);
    float dir_glint = clamp(dot(normalize(vec2(gx, gy) + vec2(1.0e-5)), normalize(vec2(-0.55, 0.83))) * 0.5 + 0.5, 0.0, 1.0);
    rim_glint = meniscus * (0.40 + 0.60 * dir_glint);
}

void main()
{
    uint code = uint(draw.material.x + 0.5);
    uint mode = (code >> 8u) & 15u;
    float seed = float(code & 63u) + 1.0;

    vec2 uv = projected(t0) * draw.texture_scale[0].xy;
    bool uv_oob = (uv.x <= 0.001 || uv.x >= 0.999 || uv.y <= 0.001 || uv.y >= 0.999);

    // Smoothly sample stage0 (5-tap micro-blur) to remove blocky 2001 DXT 4x4 edges,
    // plus a slightly wider tap so thin rims inherit clean interior blood pigment instead
    // of fading toward the white/black background texels.
    vec2 tex_step = 1.15 / max(vec2(textureSize(stage0, 0)), vec2(1.0));
    vec4 s0 = texture(stage0, uv);
    vec4 s1 = texture(stage0, uv + vec2( tex_step.x,  tex_step.y));
    vec4 s2 = texture(stage0, uv + vec2(-tex_step.x,  tex_step.y));
    vec4 s3 = texture(stage0, uv + vec2( tex_step.x, -tex_step.y));
    vec4 s4 = texture(stage0, uv + vec2(-tex_step.x, -tex_step.y));
    vec4 orig = s0 * 0.40 + (s1 + s2 + s3 + s4) * 0.15;

    vec2 wide_step = tex_step * 2.2;
    vec4 w1 = texture(stage0, uv + vec2( wide_step.x,  0.0));
    vec4 w2 = texture(stage0, uv + vec2(-wide_step.x,  0.0));
    vec4 w3 = texture(stage0, uv + vec2( 0.0,  wide_step.y));
    vec4 w4 = texture(stage0, uv + vec2( 0.0, -wide_step.y));
    vec4 wide = orig * 0.40 + (w1 + w2 + w3 + w4) * 0.15;

    float fade = clamp(1.0 - d0.a, 0.0, 1.0);
    bool is_mult = (mode == 1u || mode == 2u);
    bool is_emit = (mode == 5u || mode == 6u);

    // Derive macro footprint mask & species absorption from the bitmap's true blend space:
    //  - MULTIPLY (mode 1): white (1,1,1) background; blood absorbs (1 - RGB).
    //  - DOUBLE_MULTIPLY (mode 2): neutral 50% grey (0.5) background; blood absorbs (1 - 2*RGB).
    //  - OVER / UNDER (mode 3,4): alpha channel.
    //  - EMISSION / PREMULTIPLIED (mode 5,6): black (0,0,0) background; luminance/alpha.
    float orig_mask;
    vec3 abs_local = vec3(0.0);
    vec3 abs_color = vec3(0.0);
    vec3 species_gamma = clamp(orig.rgb * d0.rgb, 0.0, 1.0);

    if (mode == 1u)
    {
        vec3 base_c = clamp(orig.rgb * d0.rgb, 0.0, 1.0);
        vec3 wide_c = clamp(wide.rgb * d0.rgb, 0.0, 1.0);
        abs_local = max(vec3(1.0) - base_c, vec3(0.0));
        // Pick the stronger absorption between local and neighborhood so thin edges keep true hue
        vec3 abs_wide = max(vec3(1.0) - wide_c, vec3(0.0));
        abs_color = max(abs_local, abs_wide);
        float abs_peak = max(abs_local.r, max(abs_local.g, abs_local.b));
        float chroma = max(base_c.r, max(base_c.g, base_c.b)) - min(base_c.r, min(base_c.g, base_c.b));
        orig_mask = smoothstep(0.035, 0.34, max(abs_peak, chroma * 1.15));
    }
    else if (mode == 2u)
    {
        vec3 base_2c = clamp(orig.rgb * d0.rgb * 2.0, 0.0, 2.0);
        vec3 wide_2c = clamp(wide.rgb * d0.rgb * 2.0, 0.0, 2.0);
        abs_local = max(vec3(1.0) - base_2c, vec3(0.0));
        vec3 abs_wide = max(vec3(1.0) - wide_2c, vec3(0.0));
        abs_color = max(abs_local, abs_wide);
        float abs_peak = max(abs_local.r, max(abs_local.g, abs_local.b));
        orig_mask = smoothstep(0.04, 0.36, abs_peak);
    }
    else if (is_emit)
    {
        vec3 base_c = clamp(orig.rgb * d0.rgb, 0.0, 1.0);
        orig_mask = smoothstep(0.03, 0.30, max(base_c.r, max(base_c.g, base_c.b)));
        species_gamma = max(base_c, clamp(wide.rgb * d0.rgb, 0.0, 1.0));
    }
    else
    {
        orig_mask = clamp(orig.a, 0.0, 1.0);
        species_gamma = clamp(wide.rgb * d0.rgb, 0.0, 1.0);
    }

    // Evaluate fluid field & screen-space derivatives BEFORE any non-uniform discard so
    // 2x2 helper lanes never feed undefined thickness/UV values into fwidth/dFdx/dFdy.
    float coverage, thickness, rim_glint;
    eval_blood_fluid(uv, uv_oob ? 0.0 : orig_mask, seed, coverage, thickness, rim_glint);
    float alpha = clamp(coverage * fade, 0.0, 1.0);
    if (uv_oob || orig_mask < 0.02 || fade < 0.01 || alpha < 0.015)
        discard;

    // Encode wet clearcoat strength additively without any constant pedestal cliff:
    // normal decals add 1.0 each; compose decodes wet = clamp((dl.a - 16.0) / 240.0, 0, 1)
    // so thin edges fade smoothly to 0 and overlapping blood decals saturate smoothly.
    float wet_strength = clamp(alpha * (0.35 * smoothstep(0.15, 0.72, thickness) + 0.65 * rim_glint), 0.0, 1.0);
    vec4 wet_mark = vec4(0.0, 0.0, 0.0, 1.0 + 240.0 * wet_strength);

    if (is_mult || mode == 3u)
    {
        // True Beer-Lambert liquid transmission T = exp(-optical_depth * sigma_a):
        // preserves rich deep species hues (human crimson, Elite violet, Hunter olive)
        // and smoothly approaches 1.0 (identity) at transparent edges — never washes white.
        float abs_max = max(abs_color.r, max(abs_color.g, abs_color.b));
        vec3 sigma = abs_max > 0.01 ? (abs_color / abs_max) : vec3(0.15, 0.95, 0.95);
        float density = clamp(abs_max * 2.4, 0.45, 1.0);
        float optical_depth = mix(0.55, 2.35, smoothstep(0.08, 0.88, thickness)) * density;
        vec3 T = clamp(exp(-optical_depth * sigma), vec3(0.03), vec3(0.98));
        vec3 transmit = mix(vec3(1.0), T, alpha * 0.96);
        float blend_scale = (mode == 2u) ? 0.5 : 1.0;
        out_albedo = vec4(transmit * blend_scale, 1.0);
        out_emission = vec4(transmit * blend_scale, 1.0);
        out_specular = vec4(blend_scale);
        out_decal_light = wet_mark;
        return;
    }

    // Reconstruct saturated pigment hue for OVER / EMISSION blood modes
    float s_max = max(species_gamma.r, max(species_gamma.g, species_gamma.b));
    vec3 pigment_gamma = s_max > 0.02 ? clamp(species_gamma / max(s_max, 0.25), 0.0, 1.0) : vec3(0.45, 0.04, 0.04);
    vec3 pigment_lin = pow(max(pigment_gamma, vec3(0.0)), vec3(2.2));
    vec3 deep_lin = pow(max(pigment_gamma, vec3(0.0)), vec3(3.1)) * 0.52;
    vec3 fluid_lin = mix(pigment_lin * 0.82, deep_lin, smoothstep(0.18, 0.85, thickness));

    if (is_emit)
    {
        // Bioluminescent blood (e.g. glowingdrip): rich fluid core with soft rim emission.
        vec3 glow_lin = fluid_lin * (0.55 + 0.65 * thickness) * alpha;
        float emit_mark = (mode == 6u) ? alpha : (any(greaterThan(glow_lin, vec3(1.0e-4))) ? 1.0 : 0.0);
        out_albedo = vec4(0.0, 0.0, 0.0, emit_mark);
        out_emission = vec4(glow_lin, mode == 6u ? alpha : 0.0);
        out_specular = vec4(0.0);
        out_decal_light = wet_mark;
        return;
    }

    // Default OVER (SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
    float pool_alpha = clamp(alpha * mix(0.68, 0.96, smoothstep(0.15, 0.75, thickness)), 0.0, 0.98);
    out_albedo = vec4(fluid_lin, pool_alpha);
    out_emission = vec4(0.0, 0.0, 0.0, pool_alpha);
    out_specular = vec4(0.0);
    out_decal_light = wet_mark;
}
