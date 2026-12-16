// SURFACE_BAKE.FRAG
//
// Track 4 — Unified GPU PBR Surface Derivation Layer:
// Synthesizes mipmapped tangent-space normal (+ micro-height in A) and physical PBR
// ORM (+ player-tint-safe albedo modulation in A) textures once on the GPU from verified
// original Xbox source bitmaps, cached in VRAM for the session.
//
// MRT Outputs (RGBA8):
//   location 0 (out_normal): tangent-space normal encoded as (n * 127 + 128) / 255,
//                            matching material_draw.frag's model_mapped_normal():
//                              n_world = normalize(T * t.x - B * t.y + N * t.z)
//                            so for a height field h(u,v): t.x = -dh/du, t.y = +dh/dv.
//                            Alpha stores normalized micro-height [0, 1].
//   location 1 (out_orm):    R = cavity/crevice AO [0, 1]
//                            G = true linear GGX roughness [0, 1]
//                            B = metallic / conductor weight [0, 1]
//                            A = player-tint-safe albedo modulation centered at 0.5
//                                (decoded in material_draw.frag as mix(0.25, 1.75, a))
//
// Compiled offline by tools/vulkan_lt_shaders.py; driven by xgpu_vulkan_surface_synth.c.
#version 460

layout(set = 0, binding = 1, std140) uniform Draw
{
    layout(offset = 496) vec4 texture_scale[4];
    layout(offset = 1520) vec4 material;
    vec4 material_view;
} draw;

layout(set = 1, binding = 0) uniform sampler2D stage0;
layout(set = 1, binding = 1) uniform sampler2D stage1;
layout(set = 1, binding = 2) uniform sampler2D stage2;

layout(location = 0) out vec4 out_normal;
layout(location = 1) out vec4 out_orm;

// Recipe IDs (matching enum xgpu_surface_synth_recipe in xgpu_vulkan_surface_synth.h)
#define RECIPE_CYBORG_ARMOR_HANDS  1u
#define RECIPE_CYBORG_RUBBER_HANDS 2u

// ---------- Precision-safe integer hash & analytical-gradient micro-surface primitives

float hash21(ivec2 c)
{
    uvec2 q = uvec2(c) * uvec2(1597334677u, 3812015801u);
    uint h = (q.x ^ q.y) * 1597334677u;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Smooth 2D value noise with analytical spatial gradient: returns vec3(val in [-0.5, 0.5], dval/dx, dval/dy)
vec3 value_noise_grad(vec2 p)
{
    vec2 pi = floor(p);
    ivec2 i = ivec2(pi);
    vec2 f = p - pi;
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = hash21(i + ivec2(0, 0));
    float b = hash21(i + ivec2(1, 0));
    float c = hash21(i + ivec2(0, 1));
    float d = hash21(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y) - 0.5;
    float gx = du.x * mix(b - a, d - c, u.y);
    float gy = du.y * mix(c - a, d - b, u.x);
    return vec3(val, gx, gy);
}

// 2-octave Nyquist-safe micro-grain: returns vec3(val in [-0.5, 0.5], normalized gradient in cell units)
vec3 micro_grain_grad(vec2 uv, float freq)
{
    vec3 g1 = value_noise_grad(uv * freq);
    vec3 g2 = value_noise_grad(uv * (freq * 2.0) + vec2(37.1, 19.7));
    return vec3(0.68 * g1.x + 0.32 * g2.x, 0.68 * g1.yz + 0.32 * g2.yz);
}

// Rotated 45-degree ballistic nylon / tactical rubber twill weave with exact analytical gradient.
// Returns vec3(val in [-1, 1], dh/du_norm, dh/dv_norm).
// Frequency ~360 cycles across [0,1] UV = ~5.7 texels/thread at 2048x2048 -> crisp at 4K & 1080p,
// smoothly mip-filtered via hardware box downsample with zero central-difference cancellation.
vec3 diagonal_weave_grad(vec2 uv, vec2 freq)
{
    // Rotate 45 degrees: rx = (u + v) * 0.7071, ry = (u - v) * 0.7071
    const float k = 0.70710678;
    vec2 r = vec2(uv.x + uv.y, uv.x - uv.y) * k;
    vec2 phase = 6.2831853 * r * freq;
    vec2 s = sin(phase);
    vec2 c = cos(phase);
    // Subtle twill cross-over height (woven warp + weft)
    float val = 0.5 * (s.x + s.y) + 0.14 * (s.x * s.y);
    // Analytical partial derivatives in normalized phase units (unit-amplitude slope per cycle)
    float drx = 0.5 * c.x + 0.14 * c.x * s.y;
    float dry = 0.5 * c.y + 0.14 * s.x * c.y;
    float du = (drx + dry) * k;
    float dv = (drx - dry) * k;
    return vec3(val, du, dv);
}

// Unsigned distance to 2D line segment [a, b]
float sd_segment(vec2 p, vec2 a, vec2 b)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-8), 0.0, 1.0);
    return length(pa - ba * h);
}

// Encode signed tangent-space normal into RGBA8 matching material_draw.frag's
// (rgb * 255.0 - 128.0) / 127.0 decoding.
vec4 pack_normal_height(vec3 n, float height01)
{
    vec3 nn = normalize(n);
    vec3 enc = clamp((nn * 127.0 + 128.0) / 255.0, 0.0, 1.0);
    return vec4(enc, clamp(height01, 0.0, 1.0));
}

// Encode player-tint-safe albedo multiplier into orm.a (0.5 => 1.0x neutral, range [0.25, 1.75]).
float pack_albedo_mod(float mul)
{
    return clamp((mul - 0.25) / 1.50, 0.0, 1.0);
}

// ---------- Deterministic 9-tap local contrast extractor on the 512x512 Xbox base map

float luma_xbox(vec3 rgb)
{
    return dot(rgb, vec3(0.25, 0.60, 0.15));
}

// Deterministic Gaussian blur at ~2.5 Xbox texels (independent of source mip chain quality)
vec3 sample_xbox_soft(vec2 uv, vec2 src_texel)
{
    vec2 o = src_texel * 2.25;
    vec3 s = textureLod(stage0, uv, 0.0).rgb * 0.25;
    s += (textureLod(stage0, uv + vec2( o.x, 0.0), 0.0).rgb +
          textureLod(stage0, uv + vec2(-o.x, 0.0), 0.0).rgb +
          textureLod(stage0, uv + vec2(0.0,  o.y), 0.0).rgb +
          textureLod(stage0, uv + vec2(0.0, -o.y), 0.0).rgb) * 0.125;
    s += (textureLod(stage0, uv + vec2( o.x,  o.y), 0.0).rgb +
          textureLod(stage0, uv + vec2(-o.x,  o.y), 0.0).rgb +
          textureLod(stage0, uv + vec2( o.x, -o.y), 0.0).rgb +
          textureLod(stage0, uv + vec2(-o.x, -o.y), 0.0).rgb) * 0.0625;
    return s;
}

// ---------- Cyborg FP Hands SDF plate-joint helper (512x512 retail UV layout)

float cyborg_hands_joint_sdf(vec2 uv)
{
    vec2 p = fract(uv) * 512.0;
    float d = 100.0;
    const vec2 plate[10] = vec2[10](
        vec2(190.0, 316.0), vec2(222.0, 288.0), vec2(247.0, 281.0),
        vec2(286.0, 296.0), vec2(281.0, 343.0), vec2(281.0, 442.0),
        vec2(250.0, 455.0), vec2(222.0, 451.0), vec2(189.0, 430.0),
        vec2(189.0, 393.0)
    );
    for (int i = 1; i < 10; i++)
        d = min(d, sd_segment(p, plate[i - 1], plate[i]));
    // Wrist cuff seam
    d = min(d, sd_segment(p, vec2(316.0, 126.0), vec2(403.0, 82.0)));
    d = min(d, sd_segment(p, vec2(403.0, 82.0),  vec2(429.0, 75.0)));
    d = min(d, sd_segment(p, vec2(429.0, 75.0),  vec2(429.0, 49.0)));
    d = min(d, sd_segment(p, vec2(429.0, 49.0),  vec2(389.0, 38.0)));
    // Recessed circular forearm fastener
    d = min(d, abs(length(p - vec2(313.0, 64.0)) - 6.1));
    return d;
}

// Beveled armor plate joint height profile: deep carved channel + crisp raised bevel lip
float plate_joint_height(float d)
{
    float inset = 1.0 - smoothstep(0.25, 1.35, d);
    float glint = 1.0 - smoothstep(0.18, 0.92, abs(d - 1.55));
    return -0.78 * inset + 0.24 * glint;
}

// Convert tangent-space height slope (dh/du, dh/dv) to normal matching material_draw.frag:
//   n_world = normalize(T * t.x - B * t.y + N * t.z) -> t.x = -dh/du, t.y = +dh/dv.
vec3 normal_from_slope(vec2 dh_duv, float max_slope)
{
    vec2 slope = vec2(-dh_duv.x, dh_duv.y);
    float sl = length(slope);
    if (sl > max_slope)
        slope *= max_slope / sl;
    return normalize(vec3(slope.x, slope.y, 1.0));
}

void main()
{
    vec2 inv_size = draw.texture_scale[0].xy;
    vec2 uv = gl_FragCoord.xy * inv_size;
    uint recipe = uint(draw.material.x + 0.5);
    vec2 src_texel = vec2(1.0 / max(draw.material.y, 1.0), 1.0 / max(draw.material.z, 1.0));

    if (recipe == RECIPE_CYBORG_ARMOR_HANDS)
    {
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        vec3 clean_rgb = clamp(base_rgb + 0.65 * (base_rgb - soft_rgb), 0.0, 1.0);
        float luma = luma_xbox(clean_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);

        // Macro Xbox texture sculptural relief gradient at 1 source-texel step (512px scale)
        float y_l = luma_xbox(textureLod(stage0, uv - vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_r = luma_xbox(textureLod(stage0, uv + vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_d = luma_xbox(textureLod(stage0, uv - vec2(0.0, src_texel.y), 0.0).rgb);
        float y_u = luma_xbox(textureLod(stage0, uv + vec2(0.0, src_texel.y), 0.0).rgb);
        vec2 macro_slope = vec2(y_r - y_l, y_u - y_d) * 2.6;

        // Analytical 2048px SDF plate-joint bevel gradient (razor-sharp ~40 deg machined bevels)
        float jd = cyborg_hands_joint_sdf(uv);
        float inset = 1.0 - smoothstep(0.25, 1.35, jd);
        float glint = 1.0 - smoothstep(0.18, 0.92, abs(jd - 1.55));
        float jh_l = plate_joint_height(cyborg_hands_joint_sdf(uv - vec2(inv_size.x, 0.0)));
        float jh_r = plate_joint_height(cyborg_hands_joint_sdf(uv + vec2(inv_size.x, 0.0)));
        float jh_d = plate_joint_height(cyborg_hands_joint_sdf(uv - vec2(0.0, inv_size.y)));
        float jh_u = plate_joint_height(cyborg_hands_joint_sdf(uv + vec2(0.0, inv_size.y)));
        vec2 joint_slope = vec2(jh_r - jh_l, jh_u - jh_d) * 2.8;

        // Bead-blasted / powder-coated MJOLNIR armor micro-grain (Nyquist-safe 260/520 freq)
        vec3 grain_g = micro_grain_grad(uv, 260.0);
        float grain = grain_g.x;
        vec2 grain_slope = grain_g.yz * 0.14;

        float damage = smoothstep(0.012, 0.135, seam + 0.03 * grain);
        float metal = clamp(0.16 + 0.62 * damage + 0.24 * luma + 0.38 * glint - 0.58 * inset, 0.04, 0.94);
        float ao = clamp(1.0 - 0.68 * inset - 0.16 * (1.0 - smoothstep(-0.08, 0.04, seam)), 0.18, 1.0);
        float roughness = clamp(0.45 - 0.21 * metal + 0.05 * grain + 0.18 * inset - 0.07 * glint, 0.18, 0.74);
        // Player-tint-safe albedo modulation: preserves Campaign olive & MP team colors 100%
        float albedo_mod = clamp(1.0 + 0.15 * grain - 0.60 * inset + 0.28 * glint + 0.22 * seam, 0.28, 1.50);

        vec3 n = normal_from_slope(macro_slope + joint_slope + grain_slope, 0.95);
        float h01 = clamp(0.5 + 0.65 * seam + 0.22 * plate_joint_height(jd) + 0.08 * grain, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_CYBORG_RUBBER_HANDS)
    {
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        vec3 clean_rgb = clamp(base_rgb + 0.70 * (base_rgb - soft_rgb), 0.0, 1.0);
        float luma = luma_xbox(clean_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float ridge = smoothstep(0.015, 0.14, seam);
        float valley = smoothstep(-0.01, -0.11, seam);

        // Sculptural glove fold/knuckle/grip normal from the 512px Xbox base map (strong tactile relief!)
        float y_l = luma_xbox(textureLod(stage0, uv - vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_r = luma_xbox(textureLod(stage0, uv + vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_d = luma_xbox(textureLod(stage0, uv - vec2(0.0, src_texel.y), 0.0).rgb);
        float y_u = luma_xbox(textureLod(stage0, uv + vec2(0.0, src_texel.y), 0.0).rgb);
        vec2 macro_slope = vec2(y_r - y_l, y_u - y_d) * 4.6;

        // Fine military Kevlar / ballistic nylon diagonal micro-weave (~3.6 texels/thread at 2048px)
        vec3 weave_g = diagonal_weave_grad(uv, vec2(580.0, 540.0));
        float weave = weave_g.x;
        vec2 weave_slope = weave_g.yz * 0.24;

        // Fine tactile elastomer pebble grain (340/680 freq, Nyquist-safe at 2048px)
        vec3 grain_g = micro_grain_grad(uv, 340.0);
        float grain = grain_g.x;
        vec2 grain_slope = grain_g.yz * 0.18;

        // Subtle molded ergonomic wrist/palm flexion ribs
        vec2 p = fract(uv) * 512.0;
        float band_mask = smoothstep(0.03, 0.10, luma);
        float band_arg = p.x * 2.2 + p.y * 0.34;
        float bands = sin(band_arg) * band_mask;
        vec2 band_slope = vec2(2.2, 0.34) * (cos(band_arg) * band_mask * 0.035);

        // Deep charcoal creases + refined tactile weave & knuckle ridges
        float ao = clamp(0.84 - 0.38 * valley + 0.15 * ridge + 0.07 * weave, 0.34, 1.0);
        float roughness = clamp(0.58 - 0.17 * ridge + 0.12 * valley + 0.045 * grain - 0.035 * weave, 0.34, 0.78);
        // Pure dielectric tactical rubber/ballistic fabric: metallic = 0.0
        float metal = 0.0;
        float albedo_mod = clamp(0.76 * (1.0 + 0.14 * weave + 0.13 * grain + 0.05 * bands + 0.44 * ridge - 0.36 * valley),
            0.26, 1.48);

        vec3 n = normal_from_slope(macro_slope + weave_slope + grain_slope + band_slope, 0.95);
        float h01 = clamp(0.5 + 0.85 * seam + 0.14 * weave + 0.08 * grain + 0.06 * bands, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else
    {
        out_normal = pack_normal_height(vec3(0.0, 0.0, 1.0), 0.5);
        out_orm = vec4(1.0, 0.55, 0.0, pack_albedo_mod(1.0));
    }
}
