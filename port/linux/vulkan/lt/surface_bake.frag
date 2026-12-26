// SURFACE_BAKE.FRAG
//
// Track 4 — Unified GPU PBR Surface Derivation Layer:
// Synthesizes mipmapped tangent-space normal (+ micro-height in A) and physical PBR
// ORM (+ player-tint-safe albedo modulation in A) textures once on the GPU from verified
// original Xbox source bitmaps + optional generic mesh dihedral convex/cavity edge mask,
// cached in VRAM for the session.
//
// MRT Outputs (out_normal: RGBA16F, out_orm: RGBA8; mip chain filtered via lt2_surface_mip_toksvig.comp):
//   location 0 (out_normal): tangent-space normal encoded as (n * 127 + 128) / 255,
//                            matching material_draw.frag's model_mapped_normal():
//                              n_world = normalize(T * t.x - B * t.y + N * t.z)
//                            so for a height field h(u,v): t.x = -dh/du, t.y = +dh/dv.
//                            Alpha stores normalized micro-height [0, 1].
//   location 1 (out_orm):    R = cavity/crevice AO [0, 1] (or LCD matrix aperture on emissive displays)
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

layout(set = 1, binding = 0) uniform sampler2D stage0; // Xbox base map
layout(set = 1, binding = 1) uniform sampler2D stage1; // Xbox detail map
layout(set = 1, binding = 2) uniform sampler2D stage2; // Xbox multipurpose map (R = spec/refl mask)
layout(set = 1, binding = 3) uniform sampler2D stage3; // Generic mesh dihedral edge mask (R = convex, G = cavity)

layout(location = 0) out vec4 out_normal;
layout(location = 1) out vec4 out_orm;

// Recipe IDs (matching enum xgpu_surface_synth_recipe in xgpu_vulkan_surface_synth.h)
#define RECIPE_CYBORG_ARMOR_HANDS  1u
#define RECIPE_CYBORG_RUBBER_HANDS 2u
#define RECIPE_AR_GUN              3u
#define RECIPE_AR_GRIP             4u
#define RECIPE_AR_DISPLAY          5u
#define RECIPE_PISTOL_SILVER       6u
#define RECIPE_PISTOL_BLACK        7u
#define RECIPE_SHOTGUN_GUN         8u
#define RECIPE_SHOTGUN_SHELL       9u
#define RECIPE_SNIPER_METAL        10u
#define RECIPE_SNIPER_GRIP         11u
#define RECIPE_ROCKET_TUBES        12u
#define RECIPE_ROCKET_BODY         13u
#define RECIPE_ROCKET_GRIP         14u
#define RECIPE_COVENANT_CARAPACE   15u
#define RECIPE_COVENANT_ALLOY      16u
#define RECIPE_COVENANT_LUMINOUS   17u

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

// 2-octave Nyquist-safe isotropic micro-grain: returns vec3(val in [-0.5, 0.5], gradient in cell units)
vec3 micro_grain_grad(vec2 uv, float freq)
{
    vec3 g1 = value_noise_grad(uv * freq);
    vec3 g2 = value_noise_grad(uv * (freq * 2.0) + vec2(37.1, 19.7));
    return vec3(0.68 * g1.x + 0.32 * g2.x, 0.68 * g1.yz + 0.32 * g2.yz);
}

// Anisotropic brushed-steel grain (stretched horizontally along X, sharp across Y)
vec3 brushed_metal_grad(vec2 uv)
{
    vec3 g1 = value_noise_grad(vec2(uv.x * 46.0, uv.y * 460.0));
    vec3 g2 = value_noise_grad(vec2(uv.x * 110.0 + 13.7, uv.y * 740.0 + 5.3));
    float val = 0.65 * g1.x + 0.35 * g2.x;
    vec2 gr = vec2(0.08 * g1.y + 0.05 * g2.y, 0.65 * g1.z + 0.35 * g2.z);
    return vec3(val, gr);
}

// Fine military powder-coat / bead-blasted alloy orange-peel micro-texture
vec3 powder_coat_grad(vec2 uv)
{
    vec3 g1 = value_noise_grad(uv * 280.0);
    vec3 g2 = value_noise_grad(uv * 540.0 + vec2(17.3, 41.9));
    return vec3(0.62 * g1.x + 0.38 * g2.x, 0.62 * g1.yz + 0.38 * g2.yz);
}

// Fine iridescent pearlescent metallic micro-flake for Covenant weapon carapaces
vec3 metallic_flake_grad(vec2 uv)
{
    vec3 f1 = value_noise_grad(uv * 520.0 + vec2(7.1, 29.3));
    vec3 flow = value_noise_grad(vec2(uv.x * 96.0, uv.y * 240.0));
    float val = 0.70 * f1.x + 0.30 * flow.x;
    vec2 gr = 0.70 * f1.yz + vec2(0.12 * flow.y, 0.30 * flow.z);
    return vec3(val, gr);
}

// Rotated 45-degree ballistic nylon / tactical rubber twill weave with exact analytical gradient.
vec3 diagonal_weave_grad(vec2 uv, vec2 freq)
{
    const float k = 0.70710678;
    vec2 r = vec2(uv.x + uv.y, uv.x - uv.y) * k;
    vec2 phase = 6.2831853 * r * freq;
    vec2 s = sin(phase);
    vec2 c = cos(phase);
    float val = 0.5 * (s.x + s.y) + 0.14 * (s.x * s.y);
    float drx = 0.5 * c.x + 0.14 * c.x * s.y;
    float dry = 0.5 * c.y + 0.14 * s.x * c.y;
    return vec3(val, (drx + dry) * k, (drx - dry) * k);
}

// Unsigned distance to 2D line segment [a, b]
float sd_segment(vec2 p, vec2 a, vec2 b)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-8), 0.0, 1.0);
    return length(pa - ba * h);
}

// Signed distance to rounded box [x0,y0]..[x1,y1] with corner radius r
float sd_rbox(vec2 p, float x0, float y0, float x1, float y1, float r)
{
    vec2 center = vec2((x0 + x1) * 0.5, (y0 + y1) * 0.5);
    vec2 half_sz = vec2((x1 - x0) * 0.5 - r, (y1 - y0) * 0.5 - r);
    vec2 q = abs(p - center) - half_sz;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Encode signed tangent-space normal into RGBA16F matching material_draw.frag's
// (rgb * 255.0 - 128.0) / 127.0 decoding (16x finer angular precision than RGBA8!).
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

// ---------- Deterministic 9-tap local contrast extractors on Xbox base/multi bitmaps

float luma_xbox(vec3 rgb)
{
    return dot(rgb, vec3(0.25, 0.60, 0.15));
}

// 3x3 Sobel luminance slope on Xbox base map (clean diagonal-free macro relief)
vec2 sobel_luma_slope(vec2 uv, vec2 st)
{
    float tl = luma_xbox(textureLod(stage0, uv + vec2(-st.x,  st.y), 0.0).rgb);
    float tc = luma_xbox(textureLod(stage0, uv + vec2(  0.0,  st.y), 0.0).rgb);
    float tr = luma_xbox(textureLod(stage0, uv + vec2( st.x,  st.y), 0.0).rgb);
    float ml = luma_xbox(textureLod(stage0, uv + vec2(-st.x,   0.0), 0.0).rgb);
    float mr = luma_xbox(textureLod(stage0, uv + vec2( st.x,   0.0), 0.0).rgb);
    float bl = luma_xbox(textureLod(stage0, uv + vec2(-st.x, -st.y), 0.0).rgb);
    float bc = luma_xbox(textureLod(stage0, uv + vec2(  0.0, -st.y), 0.0).rgb);
    float br = luma_xbox(textureLod(stage0, uv + vec2( st.x, -st.y), 0.0).rgb);
    float dx = (tr + 2.0 * mr + br) - (tl + 2.0 * ml + bl);
    float dy = (tl + 2.0 * tc + tr) - (bl + 2.0 * bc + br);
    return vec2(dx, dy) * 0.25;
}

// 3x3 Sobel slope on Xbox multipurpose map R (recovers sharp metal/paint & slot boundaries)
vec2 sobel_spec_slope(vec2 uv, vec2 st)
{
    float tl = textureLod(stage2, uv + vec2(-st.x,  st.y), 0.0).r;
    float tc = textureLod(stage2, uv + vec2(  0.0,  st.y), 0.0).r;
    float tr = textureLod(stage2, uv + vec2( st.x,  st.y), 0.0).r;
    float ml = textureLod(stage2, uv + vec2(-st.x,   0.0), 0.0).r;
    float mr = textureLod(stage2, uv + vec2( st.x,   0.0), 0.0).r;
    float bl = textureLod(stage2, uv + vec2(-st.x, -st.y), 0.0).r;
    float bc = textureLod(stage2, uv + vec2(  0.0, -st.y), 0.0).r;
    float br = textureLod(stage2, uv + vec2( st.x, -st.y), 0.0).r;
    float dx = (tr + 2.0 * mr + br) - (tl + 2.0 * ml + bl);
    float dy = (tl + 2.0 * tc + tr) - (bl + 2.0 * bc + br);
    return vec2(dx, dy) * 0.25;
}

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

float sample_spec_soft(vec2 uv, vec2 src_texel)
{
    vec2 o = src_texel * 4.5;
    float s = textureLod(stage2, uv, 0.0).r * 0.25;
    s += (textureLod(stage2, uv + vec2( o.x, 0.0), 0.0).r +
          textureLod(stage2, uv + vec2(-o.x, 0.0), 0.0).r +
          textureLod(stage2, uv + vec2(0.0,  o.y), 0.0).r +
          textureLod(stage2, uv + vec2(0.0, -o.y), 0.0).r) * 0.125;
    s += (textureLod(stage2, uv + vec2( o.x,  o.y), 0.0).r +
          textureLod(stage2, uv + vec2(-o.x,  o.y), 0.0).r +
          textureLod(stage2, uv + vec2( o.x, -o.y), 0.0).r +
          textureLod(stage2, uv + vec2(-o.x, -o.y), 0.0).r) * 0.0625;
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
    d = min(d, sd_segment(p, vec2(316.0, 126.0), vec2(403.0, 82.0)));
    d = min(d, sd_segment(p, vec2(403.0, 82.0),  vec2(429.0, 75.0)));
    d = min(d, sd_segment(p, vec2(429.0, 75.0),  vec2(429.0, 49.0)));
    d = min(d, sd_segment(p, vec2(429.0, 49.0),  vec2(389.0, 38.0)));
    d = min(d, abs(length(p - vec2(313.0, 64.0)) - 6.1));
    return d;
}

float plate_joint_height(float d)
{
    float inset = 1.0 - smoothstep(0.25, 1.35, d);
    float glint = 1.0 - smoothstep(0.18, 0.92, abs(d - 1.55));
    return -0.78 * inset + 0.24 * glint;
}

// ---------- MA5B Assault Rifle 512x512 retail atlas machined-geometry evaluator

struct ArAtlasFeat
{
    float height;
    float panel;
    float lip;
    float scuffs;
    float green_dot;
};

void ar_groove(float d, float width, float depth, inout float height, inout float panel, inout float lip)
{
    float profile = 1.0 - smoothstep(width * 0.24, width + 0.22, d);
    height -= depth * profile;
    panel = max(panel, profile);
    lip = max(lip, 1.0 - smoothstep(0.06, 0.55, abs(d - width)));
}

void ar_hairline(vec2 p, vec2 a, vec2 b, float r, float raise_lip,
    inout float height, inout float panel, inout float lip)
{
    float d = sd_segment(p, a, b);
    ar_groove(d, r, r * 0.66, height, panel, lip);
    height += raise_lip * (1.0 - smoothstep(0.0, 0.60, abs(d - r)));
}

float ar_scuff_line(vec2 p, vec2 a, vec2 b, float strength, float w)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float t = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-6), 0.0, 1.0);
    float span = length(pa - ba * t);
    if (span > w + 0.25)
        return 0.0;
    float taper = pow(clamp(sin(3.14159265 * t), 0.0, 1.0), 0.68);
    return strength * taper * (1.0 - smoothstep(0.0, w + 0.18, span));
}

// Procedural hash-based localized micro-scuffs (replaces 530 random CPU segments in O(1) on GPU)
float ar_micro_scuffs(vec2 p)
{
    // 28x28 cell grid (~18px per cell in 512 atlas); each cell holds one deterministic micro-scratch
    vec2 cell_sz = vec2(18.0);
    vec2 cp = p / cell_sz;
    ivec2 ci = ivec2(floor(cp));
    float best = 0.0;
    for (int oy = -1; oy <= 1; oy++)
    {
        for (int ox = -1; ox <= 1; ox++)
        {
            ivec2 c = ci + ivec2(ox, oy);
            float h0 = hash21(c * 3 + ivec2(11, 29));
            if (h0 < 0.34)
                continue;
            float h1 = hash21(c * 5 + ivec2(71, 13));
            float h2 = hash21(c * 7 + ivec2(19, 83));
            float h3 = hash21(c * 11 + ivec2(43, 59));
            float h4 = hash21(c * 13 + ivec2(97, 37));
            vec2 a = (vec2(c) + vec2(h1, h2)) * cell_sz;
            float len = mix(2.5, 16.0, h3);
            // Bias half of scratches roughly horizontal (handling/holster wear), half varied
            float ang = (h4 < 0.5) ? (h4 * 2.0 - 0.5) * 0.78 : (h4 * 3.14159265);
            vec2 b = a + vec2(cos(ang), sin(ang)) * len;
            float str = mix(0.22, 0.72, fract(h0 * 7.31));
            float w = mix(0.10, 0.24, fract(h3 * 5.17));
            best = max(best, ar_scuff_line(p, a, b, str, w));
        }
    }
    return best;
}

ArAtlasFeat eval_ar_atlas(vec2 uv)
{
    vec2 p = fract(uv) * 512.0;
    ArAtlasFeat f;
    f.height = 0.0;
    f.panel = 0.0;
    f.lip = 0.0;
    f.scuffs = 0.0;
    f.green_dot = 0.0;

    // 5 machined recessed hatches, latches & cooling slots on the Xbox AR atlas
    {
        float d0 = sd_rbox(p, 106.5, 196.3, 164.2, 211.6, 6.7);
        ar_groove(abs(d0), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d0));
        f.height += (1.0 - smoothstep(-2.0, -0.5, d0)) * cos(6.2831853 * p.x / 3.35) * 0.16;

        float d1 = sd_rbox(p, 435.0, 136.0, 457.0, 166.0, 9.0);
        ar_groove(abs(d1), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d1));

        float d2 = sd_rbox(p, 46.0, 311.0, 141.0, 329.0, 3.0);
        ar_groove(abs(d2), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d2));

        float d3 = sd_rbox(p, 190.0, 242.0, 276.0, 247.0, 2.0);
        ar_groove(abs(d3), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d3));

        float d4 = sd_rbox(p, 300.0, 242.0, 386.0, 247.0, 2.0);
        ar_groove(abs(d4), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d4));
    }

    // 6 recessed slotted fasteners
    const vec3 screws[6] = vec3[6](
        vec3(278.9, 202.6, 4.05),
        vec3(305.6, 220.2, 3.32),
        vec3(363.1, 220.0, 3.18),
        vec3(409.0, 293.0, 3.40),
        vec3(446.4, 151.5, 5.20),
        vec3(496.0, 126.0, 3.80)
    );
    for (int i = 0; i < 6; i++)
    {
        vec2 sc = screws[i].xy;
        float r = screws[i].z;
        float d = length(p - sc);
        ar_groove(abs(d - r), 0.79, 0.50, f.height, f.panel, f.lip);
        ar_groove(max(abs(p.y - sc.y), abs(p.x - sc.x) - r * 0.63), 0.48, 0.24, f.height, f.panel, f.lip);
        f.height += 0.37 * (1.0 - smoothstep(r - 1.6, r, d));
    }

    // 4 vertical structural casting panel seams
    const vec3 vjoints[4] = vec3[4](
        vec3(210.9, 110.0, 218.0),
        vec3(356.6, 186.0, 224.0),
        vec3(25.4,  253.0, 375.0),
        vec3(455.0, 422.0, 471.0)
    );
    for (int i = 0; i < 4; i++)
    {
        float d = max(abs(p.x - vjoints[i].x), max(vjoints[i].y - p.y, p.y - vjoints[i].z));
        ar_groove(d, 1.16, 0.69, f.height, f.panel, f.lip);
    }

    // 6-segment rolled arch around rear display housing
    ar_hairline(p, vec2(295.2, 139.8), vec2(305.0, 115.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(305.0, 115.0), vec2(351.0, 124.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(351.0, 124.0), vec2(370.0, 139.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(370.0, 139.0), vec2(363.0, 150.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(363.0, 150.0), vec2(313.0, 163.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(313.0, 163.0), vec2(296.0, 151.0), 0.51, 0.042, f.height, f.panel, f.lip);

    // Longitudinal upper-casting seams
    ar_hairline(p, vec2(292.0,   5.4), vec2(503.0,   5.4), 0.57, 0.040, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(292.0,  43.8), vec2(503.0,  43.8), 0.57, 0.040, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(120.0, 208.7), vec2(289.0, 208.7), 0.57, 0.050, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(163.0, 202.9), vec2(188.0, 202.9), 0.36, 0.008, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(189.0, 256.4), vec2(396.0, 256.4), 0.42, 0.040, f.height, f.panel, f.lip);

    // Ribbed hatch ridges inside the oval inset
    float hatch = 1.0 - smoothstep(-0.65, 0.30, sd_rbox(p, 107.3, 197.1, 163.7, 211.4, 6.4));
    f.panel = max(f.panel, hatch * 0.42);
    float teeth = (0.5 + 0.5 * cos((p.x - 131.0) * 1.86)) * hatch * smoothstep(124.0, 130.0, p.x);
    f.height += 0.21 * teeth;
    f.lip = clamp(f.lip + teeth * 0.44, 0.0, 1.0);

    // Iconic green enamel indicator dot & its machined circular surround
    float gdist = length(p - vec2(452.39, 411.5));
    f.green_dot = 1.0 - smoothstep(8.2, 10.35, gdist);
    ar_groove(abs(gdist - 10.55), 0.92, 0.50, f.height, f.panel, f.lip);
    f.height += 0.70 * f.green_dot;

    // 9 authored hero diagonal receiver scrapes + deterministic procedural micro-scuffs
    float sc = 0.0;
    sc = max(sc, ar_scuff_line(p, vec2(299.0,  94.0), vec2(352.0,  72.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(316.0,  82.0), vec2(433.0,  64.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(405.0,  65.0), vec2(421.0,  78.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(129.0,  12.0), vec2(152.0,  24.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(127.0, 145.0), vec2(168.0, 178.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(152.0, 174.0), vec2(194.0, 168.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(198.0, 182.0), vec2(218.0, 163.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(318.0, 209.0), vec2(334.0, 207.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(404.0,  19.0), vec2(437.0,  16.0), 1.0, 0.23));
    sc = max(sc, ar_micro_scuffs(p));
    f.scuffs = sc;
    f.height -= sc * 0.14;
    return f;
}

// Fast height-only wrapper for central-difference machined bevel gradients at 2048px
float ar_machined_height(vec2 uv)
{
    return eval_ar_atlas(uv).height;
}

// ---------- MA5B Assault Rifle Display Aperture SDF (normalized [0,1] UV space)

float ar_display_edge_sdf(vec2 uv)
{
    vec2 fuv = fract(uv);
    vec2 q = vec2(abs(fuv.x - 0.154), fuv.y);
    return min(
        min(0.974 - q.y, 0.124 - q.x - 0.205 * max(q.y - 0.814, 0.0)),
        min(0.124 - q.x - 0.248 * max(0.814 - q.y, 0.0),
            min(0.086 - q.x - 0.234 * (0.663 - q.y),
                0.05185 - length(vec2(q.x, max(0.537 - q.y, 0.0))) + max(q.y - 0.537, 0.0))));
}

void main()
{
    vec2 inv_size = draw.texture_scale[0].xy;
    vec2 uv = gl_FragCoord.xy * inv_size;
    uint recipe = uint(draw.material.x + 0.5);
    vec2 src_texel = vec2(1.0 / max(draw.material.y, 1.0), 1.0 / max(draw.material.z, 1.0));
    bool has_edge_mask = draw.material_view.y > 0.5;
    bool has_multi = draw.material_view.z > 0.5;

    if (recipe == RECIPE_CYBORG_ARMOR_HANDS)
    {
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        vec3 clean_rgb = clamp(base_rgb + 0.65 * (base_rgb - soft_rgb), 0.0, 1.0);
        float luma = luma_xbox(clean_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);

        float y_l = luma_xbox(textureLod(stage0, uv - vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_r = luma_xbox(textureLod(stage0, uv + vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_d = luma_xbox(textureLod(stage0, uv - vec2(0.0, src_texel.y), 0.0).rgb);
        float y_u = luma_xbox(textureLod(stage0, uv + vec2(0.0, src_texel.y), 0.0).rgb);
        vec2 macro_slope = vec2(y_r - y_l, y_u - y_d) * 2.6;

        float jd = cyborg_hands_joint_sdf(uv);
        float inset = 1.0 - smoothstep(0.25, 1.35, jd);
        float glint = 1.0 - smoothstep(0.18, 0.92, abs(jd - 1.55));
        float jh_l = plate_joint_height(cyborg_hands_joint_sdf(uv - vec2(inv_size.x, 0.0)));
        float jh_r = plate_joint_height(cyborg_hands_joint_sdf(uv + vec2(inv_size.x, 0.0)));
        float jh_d = plate_joint_height(cyborg_hands_joint_sdf(uv - vec2(0.0, inv_size.y)));
        float jh_u = plate_joint_height(cyborg_hands_joint_sdf(uv + vec2(0.0, inv_size.y)));
        vec2 joint_slope = vec2(jh_r - jh_l, jh_u - jh_d) * 2.8;

        vec3 grain_g = micro_grain_grad(uv, 260.0);
        float grain = grain_g.x;
        vec2 grain_slope = grain_g.yz * 0.14;

        float damage = smoothstep(0.012, 0.135, seam + 0.03 * grain);
        float metal = clamp(0.16 + 0.62 * damage + 0.24 * luma + 0.38 * glint - 0.58 * inset, 0.04, 0.94);
        float ao = clamp(1.0 - 0.68 * inset - 0.16 * (1.0 - smoothstep(-0.08, 0.04, seam)), 0.18, 1.0);
        float roughness = clamp(0.45 - 0.21 * metal + 0.05 * grain + 0.18 * inset - 0.07 * glint, 0.18, 0.74);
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

        float y_l = luma_xbox(textureLod(stage0, uv - vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_r = luma_xbox(textureLod(stage0, uv + vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_d = luma_xbox(textureLod(stage0, uv - vec2(0.0, src_texel.y), 0.0).rgb);
        float y_u = luma_xbox(textureLod(stage0, uv + vec2(0.0, src_texel.y), 0.0).rgb);
        vec2 macro_slope = vec2(y_r - y_l, y_u - y_d) * 4.6;

        vec3 weave_g = diagonal_weave_grad(uv, vec2(580.0, 540.0));
        float weave = weave_g.x;
        vec2 weave_slope = weave_g.yz * 0.24;

        vec3 grain_g = micro_grain_grad(uv, 340.0);
        float grain = grain_g.x;
        vec2 grain_slope = grain_g.yz * 0.18;

        vec2 p = fract(uv) * 512.0;
        float band_mask = smoothstep(0.03, 0.10, luma);
        float band_arg = p.x * 2.2 + p.y * 0.34;
        float bands = sin(band_arg) * band_mask;
        vec2 band_slope = vec2(2.2, 0.34) * (cos(band_arg) * band_mask * 0.035);

        float ao = clamp(0.84 - 0.38 * valley + 0.15 * ridge + 0.07 * weave, 0.34, 1.0);
        float roughness = clamp(0.58 - 0.17 * ridge + 0.12 * valley + 0.045 * grain - 0.035 * weave, 0.34, 0.78);
        float metal = 0.0;
        float albedo_mod = clamp(0.76 * (1.0 + 0.14 * weave + 0.13 * grain + 0.05 * bands + 0.44 * ridge - 0.36 * valley),
            0.26, 1.48);

        vec3 n = normal_from_slope(macro_slope + weave_slope + grain_slope + band_slope, 0.95);
        float h01 = clamp(0.5 + 0.85 * seam + 0.14 * weave + 0.08 * grain + 0.06 * bands, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_AR_GUN)
    {
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float spec = textureLod(stage2, uv, 0.0).r;
        float soft_spec = sample_spec_soft(uv, src_texel);
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        // Brushed tactical gunmetal streaks + subtle bead-blast variation
        vec3 brush_g = brushed_metal_grad(uv);
        vec3 grain_g = micro_grain_grad(uv, 320.0);
        float var_low = value_noise_grad(uv * 64.0).x;

        // High-pass recovery of Bungie's original specular scratches + mesh convex edge wear
        float scratch = smoothstep(0.03, 0.22, spec - soft_spec);
        float polish = smoothstep(0.045, 0.60, spec);

        ArAtlasFeat feat = eval_ar_atlas(uv);
        float wear = clamp((convex * 0.86 + scratch * 0.75) * clamp(0.82 + 0.35 * var_low + 0.22 * brush_g.x, 0.2, 1.4), 0.0, 1.0);
        wear = clamp(wear * 0.77 + feat.scuffs * 0.92, 0.0, 1.0);

        // Multi-scale tangent slopes:
        // 1) Macro Xbox base-map texture relief (512px scale)
        float y_l = luma_xbox(textureLod(stage0, uv - vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_r = luma_xbox(textureLod(stage0, uv + vec2(src_texel.x, 0.0), 0.0).rgb);
        float y_d = luma_xbox(textureLod(stage0, uv - vec2(0.0, src_texel.y), 0.0).rgb);
        float y_u = luma_xbox(textureLod(stage0, uv + vec2(0.0, src_texel.y), 0.0).rgb);
        vec2 macro_slope = vec2(y_r - y_l, y_u - y_d) * 1.45;

        // 2) Crisp 2048px machined panel seams, screws, ribs, scuffs & green enamel bezel
        float mh_l = ar_machined_height(uv - vec2(inv_size.x, 0.0));
        float mh_r = ar_machined_height(uv + vec2(inv_size.x, 0.0));
        float mh_d = ar_machined_height(uv - vec2(0.0, inv_size.y));
        float mh_u = ar_machined_height(uv + vec2(0.0, inv_size.y));
        vec2 machined_slope = vec2(mh_r - mh_l, mh_u - mh_d) * 2.35;

        // 3) Subtle brushed steel & bead-blasted alloy micro-normal (suppressed over glossy green enamel dot)
        vec2 micro_slope = (brush_g.yz * 0.085 + grain_g.yz * 0.065) * (1.0 - feat.green_dot);

        // Preserve glossy dielectric green enamel dot cleanly
        float dot_mask = max(feat.green_dot, smoothstep(0.03, 0.09, base_rgb.g - max(base_rgb.r, base_rgb.b)));
        float ao = clamp(1.0 - 0.48 * cavity - 0.64 * feat.panel, 0.18, 1.0);
        float metal = clamp(0.16 + 0.44 * polish + 0.84 * wear + 0.62 * feat.lip, 0.10, 0.96);
        float roughness = clamp(0.45 - 0.13 * polish - 0.15 * wear + 0.12 * cavity + 0.11 * feat.panel +
            0.035 * brush_g.x + 0.025 * var_low, 0.18, 0.72);
        float albedo_mod = clamp(0.92 * (1.0 + 0.04 * grain_g.x + 0.05 * brush_g.x + 0.22 * feat.lip - 0.26 * feat.panel) +
            0.22 * wear + 0.28 * feat.scuffs, 0.30, 1.65);

        // Blend over the iconic green enamel indicator dot (glossy dielectric, smooth dome)
        metal = mix(metal, 0.0, dot_mask);
        roughness = mix(roughness, 0.24, dot_mask);
        albedo_mod = mix(albedo_mod, 1.24, dot_mask);

        vec3 n = normal_from_slope(macro_slope + machined_slope + micro_slope, 0.92);
        float h01 = clamp(0.5 + 0.40 * feat.height + 0.20 * luma_xbox(base_rgb - soft_rgb), 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_AR_GRIP)
    {
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;
        ArAtlasFeat feat = eval_ar_atlas(uv);
        vec2 p = fract(uv) * 512.0;

        // Shared machined panel seams & fasteners (softened slightly on matte polymer)
        float mh_l = ar_machined_height(uv - vec2(inv_size.x, 0.0));
        float mh_r = ar_machined_height(uv + vec2(inv_size.x, 0.0));
        float mh_d = ar_machined_height(uv - vec2(0.0, inv_size.y));
        float mh_u = ar_machined_height(uv + vec2(0.0, inv_size.y));
        vec2 machined_slope = vec2(mh_r - mh_l, mh_u - mh_d) * 1.55;

        // Fine pebbled tactical polymer micro-stippling (Nyquist-safe 440/880 freq)
        vec3 pebble_g = micro_grain_grad(uv, 440.0);
        float pebble = pebble_g.x;
        vec2 pebble_slope = pebble_g.yz * 0.24;

        float ao = clamp(1.0 - 0.50 * cavity - 0.60 * feat.panel, 0.20, 1.0);
        float metal = 0.0;
        float roughness = clamp(0.75 + 0.09 * pebble + 0.10 * cavity + 0.08 * feat.panel - 0.06 * convex, 0.54, 0.90);
        float albedo_mod = clamp(0.62 * (1.0 + 0.36 * pebble - 0.26 * feat.panel), 0.26, 1.25);
        vec2 total_slope = machined_slope + pebble_slope;

        // Charging handle island on the grip atlas (x < 97, 137 < y < 201): machined dark steel + knurled serrations
        if (p.x < 97.0 && p.y > 137.0 && p.y < 201.0)
        {
            vec3 ch_grain = micro_grain_grad(uv, 240.0);
            float v = p.y + 0.10 * p.x;
            float tooth_arg = v * 1.48;
            float tooth = smoothstep(0.15, 0.68, sin(tooth_arg));
            float band = smoothstep(146.0, 149.0, v) * (1.0 - smoothstep(180.0, 183.0, v));
            float rail = smoothstep(0.21, 0.34, abs(p.x - 24.0) / 40.0);
            float groove_mask = band * (1.0 - rail);
            float groove = tooth * groove_mask;
            // Analytical slope for charging handle knurling teeth
            vec2 tooth_slope = vec2(0.10, 1.0) * (-cos(tooth_arg) * groove_mask * 0.42);
            float ch_wear = clamp(convex * 0.85 + feat.lip * 0.60, 0.0, 1.0);

            metal = clamp(0.24 + 0.52 * ch_wear - 0.16 * groove, 0.12, 0.82);
            roughness = clamp(0.44 - 0.13 * ch_wear + 0.06 * ch_grain.x + 0.10 * groove, 0.24, 0.68);
            albedo_mod = clamp(0.84 * (1.0 + 0.24 * ch_grain.x - 0.44 * groove + 0.18 * ch_wear), 0.28, 1.40);
            total_slope = machined_slope * 0.8 + tooth_slope + ch_grain.yz * 0.12;
        }

        // Preserve glossy green enamel dot if present on grip UVs
        float dot_mask = max(feat.green_dot, smoothstep(0.03, 0.09, base_rgb.g - max(base_rgb.r, base_rgb.b)));
        metal = mix(metal, 0.0, dot_mask);
        roughness = mix(roughness, 0.24, dot_mask);
        albedo_mod = mix(albedo_mod, 1.24, dot_mask);
        total_slope *= (1.0 - 0.85 * dot_mask);

        vec3 n = normal_from_slope(total_slope, 0.90);
        float h01 = clamp(0.5 + 0.35 * feat.height + 0.10 * pebble, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_AR_DISPLAY)
    {
        float edge = ar_display_edge_sdf(uv);
        float d = max(0.0, edge);
        float inner = smoothstep(0.007, 0.012, d);
        float rim = exp(-pow((d - 0.005) / 0.0017, 2.0));

        // Subtle LCD sub-pixel phosphor lattice (240 cycles across [0,1] = ~4.2 texels/cell at 1024px)
        vec2 lattice = fract(uv) * 240.0;
        vec2 phosphor = 0.5 + 0.5 * cos(6.2831853 * lattice);
        vec2 grid = smoothstep(0.06, 0.46, phosphor);
        float row = 0.62 + 0.38 * grid.x * grid.y;
        float light_leak = exp(-d / 0.020);

        // Chamfered recessed glass bezel normal around the trapezoidal display aperture
        float e_l = ar_display_edge_sdf(uv - vec2(inv_size.x, 0.0));
        float e_r = ar_display_edge_sdf(uv + vec2(inv_size.x, 0.0));
        float e_d = ar_display_edge_sdf(uv - vec2(0.0, inv_size.y));
        float e_u = ar_display_edge_sdf(uv + vec2(0.0, inv_size.y));
        vec2 e_grad = vec2(e_r - e_l, e_u - e_d);
        float eg_len = length(e_grad);
        vec2 bezel_slope = (eg_len > 1.0e-7) ?
            (e_grad / eg_len) * (0.58 * (1.0 - smoothstep(0.001, 0.008, d)) * step(-0.004, edge)) :
            vec2(0.0);

        // R carries clean backlit LCD phosphor matrix + inner bezel catchlight (modulates display emission)
        float lcd_matrix = clamp(inner * (0.64 * row + 0.34 * light_leak) + rim * 0.52, 0.15, 1.0);
        // Glossy sapphire/polycarbonate cover glass inside screen (0.09), dark satin bezel around edge (0.20)
        float roughness = mix(0.20, 0.09, inner);
        float metal = 0.0;
        // Deep obsidian tinted glass albedo so cyan ammo/compass digits pop cleanly even in direct sun
        float albedo_mod = mix(0.45, 0.25, inner);

        vec3 n = normal_from_slope(bezel_slope, 0.75);
        out_normal = pack_normal_height(n, clamp(0.5 - 0.35 * inner, 0.0, 1.0));
        out_orm = vec4(lcd_matrix, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_PISTOL_SILVER)
    {
        // M6D Magnum brushed stainless / nickel-chrome slide & machined sight channel
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : smoothstep(0.18, 0.65, luma);
        float soft_spec = has_multi ? sample_spec_soft(uv, src_texel) : spec;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 brush_g = brushed_metal_grad(uv);
        vec3 grain_g = micro_grain_grad(uv, 360.0);
        float var_low = value_noise_grad(uv * 56.0).x;

        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.15;
        vec2 spec_slope = has_multi ? sobel_spec_slope(uv, src_texel) * 1.15 : vec2(0.0);
        float valley = smoothstep(-0.015, -0.14, seam);
        float ridge = smoothstep(0.015, 0.13, seam);
        float scratch = smoothstep(0.03, 0.22, spec - soft_spec);
        float chrome_w = smoothstep(0.14, 0.58, max(spec, luma * 0.85));
        float wear = clamp((convex * 0.82 + scratch * 0.70 + ridge * 0.35) * (0.85 + 0.25 * var_low), 0.0, 1.0);

        // Preserve any green tritium sight paint cleanly
        float tritium = smoothstep(0.05, 0.14, base_rgb.g - max(base_rgb.r, base_rgb.b));

        float ao = clamp(1.0 - 0.46 * cavity - 0.56 * valley, 0.20, 1.0);
        float metal = clamp(mix(0.32, 0.94, chrome_w) + 0.16 * wear - 0.50 * valley, 0.12, 0.97);
        float roughness = clamp(mix(0.42, 0.17, chrome_w) - 0.05 * wear + 0.20 * valley + 0.12 * cavity +
            0.032 * brush_g.x + 0.020 * var_low, 0.12, 0.72);
        float albedo_mod = clamp(0.98 * (1.0 + 0.045 * brush_g.x + 0.03 * grain_g.x + 0.14 * wear - 0.34 * valley),
            0.30, 1.45);

        metal = mix(metal, 0.0, tritium);
        roughness = mix(roughness, 0.20, tritium);
        albedo_mod = mix(albedo_mod, 1.25, tritium);

        vec2 micro_slope = (brush_g.yz * 0.068 + grain_g.yz * 0.035) * (1.0 - tritium);
        vec3 n = normal_from_slope(luma_slope + spec_slope + micro_slope, 0.88);
        float h01 = clamp(0.5 + 0.55 * seam + 0.06 * brush_g.x, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_PISTOL_BLACK)
    {
        // M6D matte pebbled polymer grip, trigger guard & dark anodized frame (no multi map)
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 pebble_g = micro_grain_grad(uv, 430.0);
        vec3 brush_g = brushed_metal_grad(uv);
        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.40;
        float valley = smoothstep(-0.012, -0.11, seam);
        float ridge = smoothstep(0.015, 0.12, seam);
        // Lighter grey areas (trigger, hammer, safety, machined frame flats) read as satin dark steel
        float steel_w = smoothstep(0.24, 0.50, luma);

        float ao = clamp(1.0 - 0.48 * cavity - 0.52 * valley, 0.20, 1.0);
        float metal = clamp(mix(0.0, 0.58, steel_w) + 0.24 * convex * (0.35 + 0.65 * steel_w) - 0.30 * valley, 0.0, 0.78);
        float roughness = clamp(mix(0.76, 0.38, steel_w) + 0.07 * pebble_g.x * (1.0 - steel_w) +
            0.12 * cavity + 0.12 * valley - 0.08 * convex - 0.06 * ridge, 0.26, 0.90);
        float albedo_mod = clamp(mix(0.74, 0.96, steel_w) * (1.0 + 0.22 * pebble_g.x * (1.0 - steel_w) +
            0.18 * ridge + 0.12 * convex - 0.34 * valley), 0.28, 1.38);

        vec2 micro_slope = mix(pebble_g.yz * 0.22, brush_g.yz * 0.085, steel_w);
        vec3 n = normal_from_slope(luma_slope + micro_slope, 0.90);
        float h01 = clamp(0.5 + 0.60 * seam + 0.10 * pebble_g.x * (1.0 - steel_w), 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_SHOTGUN_GUN)
    {
        // M90 Shotgun: parkerized blued steel receiver/heat-shield + matte ribbed polymer pump & stock
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : smoothstep(0.14, 0.48, luma);
        float soft_spec = has_multi ? sample_spec_soft(uv, src_texel) : spec;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 brush_g = brushed_metal_grad(uv);
        vec3 pebble_g = micro_grain_grad(uv, 420.0);
        float var_low = value_noise_grad(uv * 52.0).x;

        // Both Xbox maps contain painted highlights across the curved panels.
        // Only the ribbed islands of the 512 atlas encode relief in luminance.
        // Keep reflectivity out of height, even inside those islands.
        vec2 p = fract(uv) * 512.0;
        float ribs = min(sd_rbox(p, 394.0, 40.0, 509.0, 68.0, 3.0),
                         sd_rbox(p, 65.0, 169.0, 113.0, 233.0, 7.0));
        ribs = min(ribs, sd_rbox(p, 138.0, 331.0, 508.0, 386.0, 3.0));
        ribs = min(ribs, sd_rbox(p, 328.0, 408.0, 502.0, 506.0, 9.0));
        float relief = 1.0 - smoothstep(-1.0, 1.0, ribs);
        vec2 relief_slope = vec2(0.0);
        if (relief > 0.0)
            relief_slope = sobel_luma_slope(uv, src_texel) * (2.35 * relief);
        float valley = smoothstep(0.015, 0.14, -seam);
        float ridge = smoothstep(0.015, 0.13, seam);
        float scratch = smoothstep(0.03, 0.22, spec - soft_spec);
        float steel_w = smoothstep(0.08, 0.48, spec);
        float wear = clamp((convex * 0.85 + scratch * 0.78) * (0.82 + 0.30 * var_low), 0.0, 1.0);

        float ao = clamp(1.0 - 0.50 * cavity - 0.62 * valley, 0.18, 1.0);
        float metal = clamp(mix(0.0, 0.62, steel_w) + 0.42 * wear * (0.30 + 0.70 * steel_w) - 0.40 * valley, 0.0, 0.94);
        float roughness = clamp(mix(0.75, 0.34, steel_w) - 0.12 * wear * steel_w + 0.14 * valley + 0.12 * cavity +
            mix(0.08 * pebble_g.x, 0.035 * brush_g.x, steel_w) + 0.02 * var_low, 0.18, 0.90);
        float albedo_mod = clamp(mix(0.76, 0.95, steel_w) * (1.0 + mix(0.24 * pebble_g.x, 0.05 * brush_g.x, steel_w) +
            0.16 * ridge - 0.34 * valley) + 0.22 * wear * steel_w, 0.28, 1.50);

        vec2 micro_slope = mix(pebble_g.yz * 0.22, brush_g.yz * 0.095 + pebble_g.yz * 0.045, steel_w);
        vec3 n = normal_from_slope(relief_slope + micro_slope, 0.92);
        float h01 = clamp(0.5 + 0.62 * relief * seam + 0.08 * pebble_g.x * (1.0 - steel_w), 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_SHOTGUN_SHELL)
    {
        // 8-gauge shotshell: polished machined brass head + semi-matte crimson ribbed polymer hull
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : 0.0;
        float brass_w = clamp(smoothstep(0.10, 0.45, spec) +
            smoothstep(0.04, 0.16, base_rgb.g - base_rgb.b) * smoothstep(0.25, 0.55, base_rgb.r), 0.0, 1.0);

        vec3 brush_g = brushed_metal_grad(uv);
        vec3 grain_g = micro_grain_grad(uv, 260.0);
        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 1.80;
        float valley = smoothstep(-0.015, -0.12, seam);

        float ao = clamp(1.0 - 0.42 * valley, 0.30, 1.0);
        float metal = mix(0.0, 0.92, brass_w);
        float roughness = clamp(mix(0.46, 0.21, brass_w) + 0.04 * grain_g.x + 0.12 * valley, 0.14, 0.72);
        float albedo_mod = clamp(1.0 + 0.06 * brush_g.x * brass_w + 0.14 * seam, 0.45, 1.35);

        vec2 micro_slope = mix(grain_g.yz * 0.08, brush_g.yz * 0.06, brass_w);
        vec3 n = normal_from_slope(luma_slope + micro_slope, 0.80);
        out_normal = pack_normal_height(n, clamp(0.5 + 0.45 * seam, 0.0, 1.0));
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_SNIPER_METAL)
    {
        // S2 AM Sniper Rifle: bead-blasted titanium/gunmetal receiver, fluted barrel & optic mount
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : smoothstep(0.15, 0.55, luma);
        float soft_spec = has_multi ? sample_spec_soft(uv, src_texel) : spec;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 brush_g = brushed_metal_grad(uv);
        vec3 bead_g = powder_coat_grad(uv);
        float var_low = value_noise_grad(uv * 58.0).x;

        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.20;
        vec2 spec_slope = has_multi ? sobel_spec_slope(uv, src_texel) * 1.25 : vec2(0.0);
        float valley = smoothstep(-0.015, -0.14, seam);
        float ridge = smoothstep(0.015, 0.13, seam);
        float scratch = smoothstep(0.03, 0.20, spec - soft_spec);
        float polish = smoothstep(0.06, 0.62, spec);
        float wear = clamp((convex * 0.85 + scratch * 0.72 + ridge * 0.30) * (0.85 + 0.25 * var_low), 0.0, 1.0);

        float ao = clamp(1.0 - 0.50 * cavity - 0.58 * valley, 0.18, 1.0);
        float metal = clamp(0.28 + 0.48 * polish + 0.36 * wear - 0.42 * valley, 0.12, 0.95);
        float roughness = clamp(0.42 - 0.16 * polish - 0.12 * wear + 0.14 * cavity + 0.16 * valley +
            0.032 * bead_g.x + 0.025 * var_low, 0.16, 0.74);
        float albedo_mod = clamp(0.95 * (1.0 + 0.04 * brush_g.x + 0.04 * bead_g.x + 0.16 * ridge - 0.32 * valley) +
            0.20 * wear, 0.30, 1.52);

        vec2 micro_slope = brush_g.yz * 0.075 + bead_g.yz * 0.065;
        vec3 n = normal_from_slope(luma_slope + spec_slope + micro_slope, 0.90);
        float h01 = clamp(0.5 + 0.55 * seam + 0.06 * bead_g.x, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_SNIPER_GRIP || recipe == RECIPE_ROCKET_GRIP)
    {
        // Tactical rubberized grip, cheek rest & shoulder pad (matte elastomer + subtle worn steel hardware)
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : 0.0;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        float freq = (recipe == RECIPE_ROCKET_GRIP) ? 360.0 : 410.0;
        vec3 pebble_g = micro_grain_grad(uv, freq);
        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.25;
        float valley = smoothstep(-0.015, -0.12, seam);
        float ridge = smoothstep(0.015, 0.12, seam);
        float hw_w = smoothstep(0.28, 0.65, spec);

        float ao = clamp(1.0 - 0.50 * cavity - 0.54 * valley, 0.20, 1.0);
        float metal = clamp(mix(0.0, 0.45, hw_w) + 0.15 * convex * hw_w, 0.0, 0.68);
        float roughness = clamp(mix(0.76, 0.42, hw_w) + 0.08 * pebble_g.x * (1.0 - hw_w) +
            0.12 * cavity + 0.10 * valley - 0.07 * convex, 0.30, 0.90);
        float albedo_mod = clamp(mix(0.74, 0.92, hw_w) * (1.0 + 0.26 * pebble_g.x * (1.0 - hw_w) +
            0.16 * ridge - 0.32 * valley), 0.28, 1.35);

        vec2 micro_slope = pebble_g.yz * mix(0.23, 0.09, hw_w);
        vec3 n = normal_from_slope(luma_slope + micro_slope, 0.90);
        float h01 = clamp(0.5 + 0.52 * seam + 0.10 * pebble_g.x, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_ROCKET_TUBES)
    {
        // M19 SPNKr heavy machined/anodized twin launch tubes
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : smoothstep(0.15, 0.55, luma);
        float soft_spec = has_multi ? sample_spec_soft(uv, src_texel) : spec;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 brush_g = brushed_metal_grad(uv);
        vec3 grain_g = micro_grain_grad(uv, 300.0);
        float var_low = value_noise_grad(uv * 48.0).x;

        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.15;
        vec2 spec_slope = has_multi ? sobel_spec_slope(uv, src_texel) * 1.15 : vec2(0.0);
        float valley = smoothstep(-0.015, -0.14, seam);
        float scratch = smoothstep(0.03, 0.20, spec - soft_spec);
        float polish = smoothstep(0.08, 0.58, spec);
        float wear = clamp((convex * 0.85 + scratch * 0.72) * (0.85 + 0.28 * var_low), 0.0, 1.0);

        float ao = clamp(1.0 - 0.48 * cavity - 0.56 * valley, 0.20, 1.0);
        float metal = clamp(0.46 + 0.38 * polish + 0.24 * wear - 0.44 * valley, 0.16, 0.95);
        float roughness = clamp(0.36 - 0.14 * polish - 0.10 * wear + 0.14 * cavity + 0.18 * valley +
            0.038 * brush_g.x + 0.030 * var_low, 0.16, 0.72);
        float albedo_mod = clamp(0.96 * (1.0 + 0.05 * brush_g.x + 0.04 * grain_g.x - 0.30 * valley) +
            0.20 * wear, 0.30, 1.50);

        vec2 micro_slope = brush_g.yz * 0.090 + grain_g.yz * 0.050;
        vec3 n = normal_from_slope(luma_slope + spec_slope + micro_slope, 0.90);
        float h01 = clamp(0.5 + 0.55 * seam + 0.06 * brush_g.x, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_ROCKET_BODY)
    {
        // M19 SPNKr olive-drab military powder-coated housing with chipped bare-steel edge wear
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : 0.15;
        float soft_spec = has_multi ? sample_spec_soft(uv, src_texel) : spec;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 coat_g = powder_coat_grad(uv);
        vec3 brush_g = brushed_metal_grad(uv);
        float var_low = value_noise_grad(uv * 52.0).x;

        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.25;
        vec2 spec_slope = has_multi ? sobel_spec_slope(uv, src_texel) * 1.10 : vec2(0.0);
        float valley = smoothstep(-0.015, -0.14, seam);
        float scratch = smoothstep(0.03, 0.20, spec - soft_spec);
        float bare_mask = smoothstep(0.32, 0.72, spec);
        float chip = clamp((convex * 0.88 + scratch * 0.80) * (0.78 + 0.38 * var_low), 0.0, 1.0);
        float metal_exp = clamp(max(bare_mask, chip * 0.92), 0.0, 1.0);

        float ao = clamp(1.0 - 0.50 * cavity - 0.58 * valley, 0.18, 1.0);
        float metal = clamp(mix(0.12, 0.90, metal_exp) - 0.35 * valley, 0.04, 0.94);
        float roughness = clamp(mix(0.54, 0.24, metal_exp) + 0.14 * cavity + 0.16 * valley +
            0.045 * coat_g.x * (1.0 - metal_exp) + 0.025 * var_low, 0.18, 0.80);
        float albedo_mod = clamp(0.95 * (1.0 + 0.07 * coat_g.x - 0.32 * valley) + 0.24 * chip, 0.30, 1.52);

        vec2 micro_slope = mix(coat_g.yz * 0.11, brush_g.yz * 0.075, metal_exp);
        vec3 n = normal_from_slope(luma_slope + spec_slope + micro_slope, 0.90);
        float h01 = clamp(0.5 + 0.55 * seam + 0.07 * coat_g.x - 0.06 * chip, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_COVENANT_CARAPACE)
    {
        // Glossy iridescent Covenant metallic-pearl carapace (Plasma Rifle, Plasma Pistol, Needler)
        // Smooth clearcoated alien alloy + ultra-fine pearlescent flake (16-bit HDR normal precision!)
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : smoothstep(0.10, 0.55, luma);
        float soft_spec = has_multi ? sample_spec_soft(uv, src_texel) : spec;
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 flake_g = metallic_flake_grad(uv);
        float var_low = value_noise_grad(uv * 42.0).x;

        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 1.65;
        vec2 spec_slope = has_multi ? sobel_spec_slope(uv, src_texel) * 1.10 : vec2(0.0);
        float valley = smoothstep(-0.015, -0.14, seam);
        float ridge = smoothstep(0.018, 0.14, seam);
        float scuff = smoothstep(0.04, 0.24, spec - soft_spec);
        float shell_w = smoothstep(0.08, 0.50, max(spec, luma * 0.70));

        float ao = clamp(1.0 - 0.44 * cavity - 0.58 * valley, 0.22, 1.0);
        float metal = clamp(mix(0.36, 0.90, shell_w) + 0.10 * convex + 0.10 * ridge - 0.52 * valley, 0.12, 0.95);
        // Silky clearcoated alien carapace (0.12..0.24) roughening cleanly inside dark seams/scuffs
        float roughness = clamp(mix(0.38, 0.14, shell_w) + 0.24 * valley + 0.14 * cavity +
            0.06 * scuff + 0.022 * flake_g.x + 0.018 * var_low - 0.03 * convex, 0.11, 0.68);
        float albedo_mod = clamp(1.00 * (1.0 + 0.04 * flake_g.x + 0.14 * ridge + 0.10 * convex - 0.36 * valley),
            0.30, 1.42);

        // Whisper-subtle pearlescent flake micro-normal so curved HDR reflections stay liquid-smooth
        vec2 micro_slope = flake_g.yz * 0.032;
        vec3 n = normal_from_slope(luma_slope + spec_slope + micro_slope, 0.85);
        float h01 = clamp(0.5 + 0.50 * seam + 0.04 * flake_g.x, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_COVENANT_ALLOY)
    {
        // Satin dark Covenant sub-frame alloy & warm bronze/amber heat-sink cowling
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float luma = luma_xbox(base_rgb);
        float seam = luma_xbox(base_rgb - soft_rgb);
        float spec = has_multi ? textureLod(stage2, uv, 0.0).r : smoothstep(0.12, 0.52, luma);
        vec2 edge_rg = has_edge_mask ? textureLod(stage3, uv, 0.0).rg : vec2(0.0);
        float convex = edge_rg.r;
        float cavity = edge_rg.g;

        vec3 brush_g = brushed_metal_grad(uv);
        vec3 grain_g = micro_grain_grad(uv, 340.0);
        float var_low = value_noise_grad(uv * 54.0).x;

        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 2.15;
        vec2 spec_slope = has_multi ? sobel_spec_slope(uv, src_texel) * 1.15 : vec2(0.0);
        float valley = smoothstep(-0.015, -0.14, seam);
        float ridge = smoothstep(0.015, 0.13, seam);
        float alloy_w = smoothstep(0.08, 0.55, spec);

        float ao = clamp(1.0 - 0.50 * cavity - 0.60 * valley, 0.18, 1.0);
        float metal = clamp(mix(0.26, 0.80, alloy_w) + 0.18 * convex + 0.12 * ridge - 0.44 * valley, 0.10, 0.92);
        float roughness = clamp(mix(0.48, 0.25, alloy_w) + 0.18 * valley + 0.14 * cavity +
            0.035 * grain_g.x + 0.025 * var_low - 0.06 * convex, 0.18, 0.78);
        float albedo_mod = clamp(0.95 * (1.0 + 0.05 * brush_g.x + 0.04 * grain_g.x + 0.16 * ridge +
            0.12 * convex - 0.34 * valley), 0.30, 1.45);

        vec2 micro_slope = brush_g.yz * 0.070 + grain_g.yz * 0.055;
        vec3 n = normal_from_slope(luma_slope + spec_slope + micro_slope, 0.90);
        float h01 = clamp(0.5 + 0.56 * seam + 0.05 * grain_g.x, 0.0, 1.0);

        out_normal = pack_normal_height(n, h01);
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else if (recipe == RECIPE_COVENANT_LUMINOUS)
    {
        // Backlit Covenant plasma emitter vents & crystal channels (preserves full HDR plasma emission!)
        vec3 base_rgb = textureLod(stage0, uv, 0.0).rgb;
        vec3 soft_rgb = sample_xbox_soft(uv, src_texel);
        float seam = luma_xbox(base_rgb - soft_rgb);
        vec4 multi = has_multi ? textureLod(stage2, uv, 0.0) : vec4(0.3, 0.5, 0.0, 0.0);
        float glow_w = clamp(max(multi.g, smoothstep(0.30, 0.72, max(base_rgb.g, base_rgb.b))), 0.0, 1.0);

        vec3 flake_g = metallic_flake_grad(uv);
        vec2 luma_slope = sobel_luma_slope(uv, src_texel) * 1.40;
        float valley = smoothstep(-0.015, -0.14, seam);

        // Keep AO high (0.94..1.0) on glowing plasma cores so material_draw.frag boosts/preserves HDR emission
        float ao = mix(clamp(1.0 - 0.45 * valley, 0.28, 1.0), 0.98, glow_w);
        float metal = mix(0.56, 0.0, glow_w);
        float roughness = mix(0.28 + 0.14 * valley, 0.14, glow_w);
        float albedo_mod = mix(0.92 * (1.0 - 0.25 * valley), 1.08, glow_w);

        vec3 n = normal_from_slope(luma_slope * (1.0 - 0.65 * glow_w) + flake_g.yz * 0.025, 0.78);
        out_normal = pack_normal_height(n, clamp(0.5 + 0.40 * seam, 0.0, 1.0));
        out_orm = vec4(ao, roughness, metal, pack_albedo_mod(albedo_mod));
    }
    else
    {
        out_normal = pack_normal_height(vec3(0.0, 0.0, 1.0), 0.5);
        out_orm = vec4(1.0, 0.55, 0.0, pack_albedo_mod(1.0));
    }
}
