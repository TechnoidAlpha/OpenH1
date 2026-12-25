// UNSC_BSP_BAKE.GLSL
//
// Hero UNSC Pillar of Autumn BSP Tile 2K Procedural PBR + Height Baker (Wave 12 Hook):
//   Generates seamlessly tileable (strictly periodic on [0,1]^2) high-resolution
//   normal+height (RGBA16F -> Toksvig mipmapped -> RGBA8) and ORM+albedo_mod (RGBA8)
//   maps for the 10 UNSC Pillar of Autumn interior BSP tiles that cover 98.6% of
//   a10's playable interior and ~76% of d40's playable interior:
//     0: steel light        (1024x1024) - brushed military steel bulkhead & framing (32.5% a10)
//     1: steel              (1024x1024) - dark rolled structural beams & ribs (28.5% a10)
//     2: panel scuff        (1024x1024) - riveted scuffed ceiling & corridor panels (26.2% a10)
//     3: panel strip        (2048x512)  - 4-band riveted pillar & ceiling trim sheet (6.8% a10)
//     4: tech rack plate    (1024x1024) - recessed equipment rack louvers & bolts (1.8% a10)
//     5: panel generic      (1024x1024) - beige/cream painted modular corridor walls (1.2% a10)
//     6: alpha test         (2048x512)  - catwalk deck grates & diamond-tread bars (0.6% a10)
//     7: panels airlock     (2048x512)  - heavy cryo/airlock bulkhead doors & seals (0.5% a10)
//     8: detail strips      (1024x512)  - yellow/red hazard stripes & bolted trim (0.4% a10)
//     9: large lt steel     (1024x1024) - d40 Maw Warthog-run hull armor plates (27.5% d40)
//
// Channel contract (consumed by lt2_surface_mip_toksvig.comp and arch_pbr.glsl::arch_hero_bsp_eval):
//   out_normal (RGBA16F):
//     .rgb = DX tangent-space normal encoded as (n * 127.0 + 128.0) / 255.0
//            with t.x = -dh/du, t.y = +dh/dv, t.z = +1 (normalized).
//     .a   = normalized POM height field h in [0, 1] (0 = deepest recess, 1 = raised lip/bolt).
//   out_orm (RGBA8):
//     .r = cavity micro-AO [0.40..1.0]
//     .g = physical linear roughness [0.22..0.90] (broadened across mips by Toksvig)
//     .b = physical metalness [0.0..0.94]
//     .a = micro-albedo multiplier encoded as (mul - 0.25) / 1.50 (0.5 => 1.0x neutral).
//
// Astra Wave 12 drop-in contract:
//   Refine any individual tile (profiles 0..9) strictly inside this file while preserving
//   exact [0,1]^2 periodicity, DX normal encoding, and retail feature alignment!

#ifndef UNSC_BSP_BAKE_GLSL
#define UNSC_BSP_BAKE_GLSL

// ---------- Strictly Periodic Integer-Grid Hash & Smooth Value Noise ----------

float ubsp_hash21(vec2 p, vec2 period)
{
    vec2 q = mod(p, period);
    q = fract(q * vec2(123.34, 456.21));
    q += dot(q, q + 45.32);
    return fract(q.x * q.y);
}

float ubsp_vnoise(vec2 uv, vec2 period)
{
    vec2 g = uv * period;
    vec2 i = floor(g);
    vec2 f = g - i;
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = ubsp_hash21(i + vec2(0.0, 0.0), period);
    float b = ubsp_hash21(i + vec2(1.0, 0.0), period);
    float c = ubsp_hash21(i + vec2(0.0, 1.0), period);
    float d = ubsp_hash21(i + vec2(1.0, 1.0), period);
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float ubsp_fbm3(vec2 uv, vec2 p0)
{
    float s = 0.0;
    s += 0.56 * ubsp_vnoise(uv, p0);
    s += 0.29 * ubsp_vnoise(uv + vec2(0.17, 0.31), p0 * 2.0);
    s += 0.15 * ubsp_vnoise(uv + vec2(0.43, 0.73), p0 * 4.0);
    return s;
}

// Fine anisotropic cold-rolled steel brushing (strictly periodic on [0,1]^2).
float ubsp_brushed_steel(vec2 uv, vec2 scale_uv)
{
    float n0 = ubsp_vnoise(uv, scale_uv);
    float n1 = ubsp_vnoise(uv + vec2(0.11, 0.37), scale_uv * vec2(2.0, 2.0));
    float n2 = ubsp_vnoise(uv + vec2(0.61, 0.19), scale_uv * vec2(4.0, 3.0));
    return (0.50 * n0 + 0.32 * n1 + 0.18 * n2) * 2.0 - 1.0;
}

// Fine stove-enamel / industrial military paint micro-stipple (orange-peel, periodic).
float ubsp_paint_grain(vec2 uv, vec2 scale_uv)
{
    float n0 = ubsp_vnoise(uv, scale_uv);
    float n1 = ubsp_vnoise(uv + vec2(0.29, 0.53), scale_uv * 2.0);
    return (0.60 * n0 + 0.40 * n1) * 2.0 - 1.0;
}

// Periodic fine directional micro-scratches for worn ship decks & panels.
float ubsp_scratches(vec2 uv, vec2 aspect)
{
    vec2 s1 = vec2(24.0, 192.0) * aspect;
    vec2 s2 = vec2(192.0, 24.0) * aspect;
    float a = pow(max(0.0, 1.0 - abs(ubsp_vnoise(uv, s1) * 2.0 - 1.0) * 6.5), 2.5);
    float b = pow(max(0.0, 1.0 - abs(ubsp_vnoise(uv + vec2(0.37, 0.19), s2) * 2.0 - 1.0) * 6.5), 2.5);
    float mask = smoothstep(0.55, 0.85, ubsp_vnoise(uv, vec2(8.0) * aspect));
    return clamp((a + 0.75 * b) * mask, 0.0, 1.0);
}

// ---------- Periodic C2 Quintic-Hermite Retail Texture Sampling ----------
// Eliminates bilinear grid creases on magnified 128px / 256px Xbox bitmaps while
// staying exact at texel centers with zero ringing or overshoot.

vec4 ubsp_sample_retail(sampler2D tex, vec2 uv, vec2 tex_sz)
{
    vec2 tc = fract(uv) * tex_sz - 0.5;
    vec2 fl = floor(tc);
    vec2 f  = tc - fl;
    vec2 sm = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return textureLod(tex, fract((fl + sm + 0.5) / tex_sz), 0.0);
}

float ubsp_luma(vec3 rgb)
{
    return dot(rgb, vec3(0.2126, 0.7152, 0.0722));
}

// ---------- Normal & ORM Channel Encoders (matching surface_bake.frag & Toksvig) ----------

vec4 ubsp_pack_normal_height(vec3 n, float height01)
{
    vec3 nn = normalize(n);
    vec3 enc = clamp((nn * 127.0 + vec3(128.0)) / 255.0, vec3(0.0), vec3(1.0));
    return vec4(enc, clamp(height01, 0.0, 1.0));
}

vec3 ubsp_normal_from_slope(vec2 dh_duv, float max_slope)
{
    // Matches pt_eval_pbr.glsl / arch_pbr.glsl DX tangent decode:
    //   n_world = normalize(T * t.x - B * t.y + N * t.z) => t.x = -dh/du, t.y = +dh/dv.
    vec2 slope = vec2(-dh_duv.x, dh_duv.y);
    float sl = length(slope);
    if (sl > max_slope)
        slope *= max_slope / sl;
    return normalize(vec3(slope.x, slope.y, 1.0));
}

float ubsp_pack_albedo_mod(float mul)
{
    return clamp((mul - 0.25) / 1.50, 0.0, 1.0);
}

// ---------- Retail-Anchored Multi-Scale Feature Extractor ----------

struct UbspRetailFeat
{
    vec4 base;
    float luma;
    float sat;
    float groove;      // dark recessed panel seams, vents, channels [0,1]
    float ridge;       // bright chamfered lips, rivet heads, worn edges [0,1]
    float macro_h;     // smooth macro relief height from retail bitmap + bump [0,1]
    float alpha_edge;  // distance-to-cutout edge mask for alpha-tested grates [0,1]
};

UbspRetailFeat ubsp_extract_features(
    uint profile, vec2 uv, sampler2D src_base, sampler2D src_bump, bool has_bump,
    vec2 base_sz, vec2 bump_sz)
{
    UbspRetailFeat f;
    vec2 inv_b = 1.0 / max(base_sz, vec2(1.0));
    f.base = ubsp_sample_retail(src_base, uv, base_sz);
    f.luma = ubsp_luma(f.base.rgb);
    float cmax = max(f.base.r, max(f.base.g, f.base.b));
    float cmin = min(f.base.r, min(f.base.g, f.base.b));
    f.sat = (cmax > 1.0e-4) ? ((cmax - cmin) / cmax) : 0.0;

    // 2-ring periodic neighborhood average (radius 1.5 & 3.5 retail texels) for scale-separated
    // Difference-of-Gaussians: cleanly isolates panel seams & rivets from low-frequency lighting.
    float l_r1 = 0.25 * (
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2( inv_b.x * 1.4, 0.0), base_sz).rgb) +
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2(-inv_b.x * 1.4, 0.0), base_sz).rgb) +
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2(0.0,  inv_b.y * 1.4), base_sz).rgb) +
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2(0.0, -inv_b.y * 1.4), base_sz).rgb));

    float l_r2 = 0.25 * (
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2( inv_b.x * 3.2,  inv_b.y * 3.2), base_sz).rgb) +
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2(-inv_b.x * 3.2,  inv_b.y * 3.2), base_sz).rgb) +
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2( inv_b.x * 3.2, -inv_b.y * 3.2), base_sz).rgb) +
        ubsp_luma(ubsp_sample_retail(src_base, uv + vec2(-inv_b.x * 3.2, -inv_b.y * 3.2), base_sz).rgb));

    float local_avg = 0.55 * l_r1 + 0.45 * l_r2;
    float dog = f.luma - local_avg; // negative = recessed groove/bolt-ring, positive = raised lip/scuff

    // Deep dark crevices in retail bitmap also reinforce groove depth (e.g. panel gaps, vent slots)
    float dark_recess = 1.0 - smoothstep(0.08, 0.30, f.luma);
    f.groove = clamp(smoothstep(0.015, 0.14, -dog) * 0.85 + dark_recess * 0.45, 0.0, 1.0);
    f.ridge  = clamp(smoothstep(0.012, 0.12,  dog), 0.0, 1.0);

    // Retail luminance + DoG forms the macro height base (centered around 0.55, grooves dip to 0.12,
    // raised lips & bolts lift to 0.88). Optional Bungie retail bump alpha blends in cleanly.
    float h_luma = clamp(0.56 + dog * 2.15 - dark_recess * 0.26 + (f.luma - 0.45) * 0.18, 0.06, 0.94);
    if (has_bump)
    {
        float bh = ubsp_sample_retail(src_bump, uv, bump_sz).a;
        h_luma = mix(h_luma, clamp(bh, 0.06, 0.94), 0.35);
    }
    f.macro_h = h_luma;

    // For alpha-tested grates (profile 6), measure proximity to transparent cutout holes
    f.alpha_edge = 0.0;
    if (profile == 6u)
    {
        float a_min = min(
            min(ubsp_sample_retail(src_base, uv + vec2( inv_b.x * 1.5, 0.0), base_sz).a,
                ubsp_sample_retail(src_base, uv + vec2(-inv_b.x * 1.5, 0.0), base_sz).a),
            min(ubsp_sample_retail(src_base, uv + vec2(0.0,  inv_b.y * 1.5), base_sz).a,
                ubsp_sample_retail(src_base, uv + vec2(0.0, -inv_b.y * 1.5), base_sz).a));
        f.alpha_edge = clamp(f.base.a - a_min, 0.0, 1.0);
    }
    return f;
}

// ---------- Per-Profile 2K Height & Physical Surface Evaluation ----------

float ubsp_eval_height(
    uint profile, vec2 uv, sampler2D src_base, sampler2D src_bump, bool has_bump,
    vec2 base_sz, vec2 bump_sz, out UbspRetailFeat feat)
{
    feat = ubsp_extract_features(profile, uv, src_base, src_bump, has_bump, base_sz, bump_sz);
    float h = feat.macro_h;

    // Aspect scale so rectangular 4:1 / 2:1 trim sheets keep isotropic physical grain density
    vec2 asp = (profile == 3u || profile == 6u || profile == 7u) ? vec2(4.0, 1.0)
             : (profile == 8u)                                   ? vec2(2.0, 1.0)
             :                                                     vec2(1.0, 1.0);

    if (profile == 0u)
    {
        // 0: steel light (1024^2) — rolled military battleship-grey steel plate
        float brush = ubsp_brushed_steel(uv, vec2(24.0, 160.0));
        float mill  = ubsp_fbm3(uv, vec2(12.0, 12.0)) * 2.0 - 1.0;
        float scr   = ubsp_scratches(uv, vec2(1.0));
        h = clamp(h - 0.14 * feat.groove + 0.07 * feat.ridge
                  + 0.022 * brush + 0.018 * mill - 0.025 * scr, 0.02, 0.98);
    }
    else if (profile == 1u)
    {
        // 1: steel (1024^2) — heavy dark rolled structural I-beam & deck framing
        float brush = ubsp_brushed_steel(uv, vec2(20.0, 128.0));
        float forge = ubsp_fbm3(uv, vec2(20.0, 20.0)) * 2.0 - 1.0;
        float scr   = ubsp_scratches(uv, vec2(1.0));
        h = clamp(h - 0.18 * feat.groove + 0.09 * feat.ridge
                  + 0.026 * brush + 0.028 * forge - 0.030 * scr, 0.02, 0.98);
    }
    else if (profile == 2u)
    {
        // 2: panel scuff (1024^2) — hero Pillar of Autumn riveted ceiling & corridor panels
        float paint = ubsp_paint_grain(uv, vec2(96.0, 96.0));
        float brush = ubsp_brushed_steel(uv, vec2(144.0, 28.0));
        float scr   = ubsp_scratches(uv, vec2(1.0));
        // Bare metal scuffs sit slightly lower than surrounding enamel film, while rivets & seam lips lift
        float scuff_bare = clamp(feat.ridge * 0.7 + smoothstep(0.55, 0.80, feat.luma) * 0.35, 0.0, 1.0);
        float micro = mix(0.018 * paint, 0.024 * brush, scuff_bare);
        h = clamp(h - 0.22 * feat.groove + 0.11 * feat.ridge + micro - 0.032 * scr, 0.02, 0.98);
    }
    else if (profile == 3u)
    {
        // 3: panel strip / pipes (2048x512) — 4-band riveted column & ceiling trim sheet
        float brush = ubsp_brushed_steel(uv, vec2(48.0, 128.0) * vec2(1.0, 1.0));
        float paint = ubsp_paint_grain(uv, vec2(192.0, 48.0));
        // Crisp horizontal band fluting aligned to Bungie's 4-band horizontal trim layout
        float band_seam = smoothstep(0.94, 1.0, abs(cos(uv.y * 3.14159265 * 4.0)));
        h = clamp(h - 0.22 * feat.groove + 0.12 * feat.ridge - 0.08 * band_seam
                  + 0.022 * brush + 0.012 * paint, 0.02, 0.98);
    }
    else if (profile == 4u)
    {
        // 4: tech rack plate (1024^2) — recessed equipment rack louvers & bolts
        float powder = ubsp_paint_grain(uv, vec2(112.0, 112.0));
        float brush  = ubsp_brushed_steel(uv, vec2(160.0, 32.0));
        h = clamp(h - 0.26 * feat.groove + 0.13 * feat.ridge
                  + mix(0.016 * powder, 0.020 * brush, feat.ridge), 0.02, 0.98);
    }
    else if (profile == 5u)
    {
        // 5: panel generic (1024^2) — Pillar of Autumn warm beige/cream modular corridor walls
        float enamel = ubsp_paint_grain(uv, vec2(88.0, 88.0));
        float subtle_wave = ubsp_fbm3(uv, vec2(8.0, 8.0)) * 2.0 - 1.0;
        float scr = ubsp_scratches(uv, vec2(1.0));
        // Clean deep panel grooves + crisp subtle enamel orange-peel without noisy distortion
        h = clamp(h - 0.24 * feat.groove + 0.09 * feat.ridge
                  + 0.015 * enamel + 0.012 * subtle_wave - 0.020 * scr, 0.02, 0.98);
    }
    else if (profile == 6u)
    {
        // 6: alpha test / metal grate (2048x512) — industrial catwalk grates & diamond tread
        vec2 dp = fract(uv * vec2(128.0, 32.0)) - 0.5;
        float diamond = smoothstep(0.32, 0.14, abs(dp.x) + abs(dp.y));
        float solid_mask = smoothstep(0.55, 0.95, feat.base.a);
        float brush = ubsp_brushed_steel(uv, vec2(128.0, 32.0));
        // Extruded bar bevel dropping smoothly toward alpha cutout holes
        float bar_bevel = -0.22 * feat.alpha_edge;
        h = clamp(h - 0.18 * feat.groove + 0.10 * feat.ridge + bar_bevel
                  + solid_mask * (0.045 * diamond + 0.018 * brush), 0.02, 0.98);
    }
    else if (profile == 7u)
    {
        // 7: panels airlock (2048x512) — heavy cryo/airlock bulkhead doors & seal frames
        float brush = ubsp_brushed_steel(uv, vec2(64.0, 144.0));
        float paint = ubsp_paint_grain(uv, vec2(160.0, 40.0));
        float scr   = ubsp_scratches(uv, asp);
        h = clamp(h - 0.24 * feat.groove + 0.12 * feat.ridge
                  + 0.020 * brush + 0.014 * paint - 0.026 * scr, 0.02, 0.98);
    }
    else if (profile == 8u)
    {
        // 8: detail strips (1024x512) — hazard yellow/red stripes & bolted structural rails
        float paint = ubsp_paint_grain(uv, vec2(128.0, 64.0));
        float brush = ubsp_brushed_steel(uv, vec2(128.0, 32.0));
        float is_hazard = smoothstep(0.24, 0.45, feat.sat);
        float scr = ubsp_scratches(uv, asp);
        // Painted hazard enamel sits proudly on top of steel substrate; scratches cut through paint
        h = clamp(h - 0.20 * feat.groove + 0.10 * feat.ridge + 0.025 * is_hazard
                  + mix(0.022 * brush, 0.012 * paint, is_hazard) - 0.032 * scr, 0.02, 0.98);
    }
    else
    {
        // 9: large lt steel (1024^2) — d40 Maw Warthog-run trench structural armor plates
        float brush = ubsp_brushed_steel(uv, vec2(28.0, 144.0));
        float mill  = ubsp_fbm3(uv, vec2(14.0, 14.0)) * 2.0 - 1.0;
        float scr   = ubsp_scratches(uv, vec2(1.0));
        h = clamp(h - 0.20 * feat.groove + 0.10 * feat.ridge
                  + 0.024 * brush + 0.022 * mill - 0.035 * scr, 0.02, 0.98);
    }

    return h;
}

void ubsp_bake(
    uint profile, vec2 uv, vec2 dim,
    sampler2D src_base, sampler2D src_bump, bool has_bump,
    out vec4 out_n, out vec4 out_o)
{
    vec2 base_sz = vec2(max(textureSize(src_base, 0), ivec2(1)));
    vec2 bump_sz = has_bump ? vec2(max(textureSize(src_bump, 0), ivec2(1))) : base_sz;

    // Evaluate center + 4-tap periodic central differences at exact output texel step
    vec2 step_uv = 1.0 / max(dim, vec2(1.0));
    UbspRetailFeat feat, dummy;
    float hc = ubsp_eval_height(profile, uv, src_base, src_bump, has_bump, base_sz, bump_sz, feat);
    float hx_p = ubsp_eval_height(profile, uv + vec2( step_uv.x, 0.0), src_base, src_bump, has_bump, base_sz, bump_sz, dummy);
    float hx_m = ubsp_eval_height(profile, uv + vec2(-step_uv.x, 0.0), src_base, src_bump, has_bump, base_sz, bump_sz, dummy);
    float hy_p = ubsp_eval_height(profile, uv + vec2(0.0,  step_uv.y), src_base, src_bump, has_bump, base_sz, bump_sz, dummy);
    float hy_m = ubsp_eval_height(profile, uv + vec2(0.0, -step_uv.y), src_base, src_bump, has_bump, base_sz, bump_sz, dummy);

    // Physical height-to-slope amplitude scaled cleanly by resolution aspect so 4:1 trim sheets
    // keep equal horizontal/vertical bevel steepness in world space.
    vec2 amp = (profile == 3u || profile == 6u || profile == 7u) ? vec2(14.0, 3.5)
             : (profile == 8u)                                   ? vec2(8.0, 4.0)
             :                                                     vec2(6.5, 6.5);
    if (profile == 5u)
        amp *= 0.82; // Cleaner satin enamel walls on panel generic

    vec2 dh = vec2(hx_p - hx_m, hy_p - hy_m) * (0.5 * amp * (dim / 512.0));
    vec3 n_ts = ubsp_normal_from_slope(dh, 1.35);

    // Per-profile physical PBR parameters (AO, Linear Roughness, Metalness, Micro-Albedo Mod)
    vec2 asp = (profile == 3u || profile == 6u || profile == 7u) ? vec2(4.0, 1.0)
             : (profile == 8u)                                   ? vec2(2.0, 1.0)
             :                                                     vec2(1.0, 1.0);
    float grime  = ubsp_fbm3(uv, vec2(10.0) * asp);
    float grain  = ubsp_vnoise(uv, vec2(96.0) * asp) * 2.0 - 1.0;
    float scr    = ubsp_scratches(uv, asp);
    float groove = feat.groove;
    float ridge  = feat.ridge;

    float ao = clamp(1.0 - 0.34 * groove - 0.08 * (1.0 - grime) + 0.04 * ridge, 0.48, 1.0);
    float rough = 0.46;
    float metal = 0.45;
    float alb_mod = 1.0;

    if (profile == 0u)
    {
        // steel light: cold-rolled light battleship steel
        rough = mix(0.36, 0.54, grime) + 0.18 * groove - 0.09 * ridge - 0.06 * scr;
        metal = mix(0.46, 0.72, smoothstep(0.28, 0.68, feat.luma)) * (1.0 - 0.48 * groove) + 0.16 * max(ridge, scr);
        alb_mod = 1.0 + 0.06 * grain - 0.14 * groove + 0.08 * ridge;
    }
    else if (profile == 1u)
    {
        // steel: dark forged structural ribs & I-beams
        rough = mix(0.40, 0.64, grime) + 0.18 * groove - 0.12 * ridge - 0.08 * scr;
        metal = mix(0.52, 0.78, smoothstep(0.18, 0.56, feat.luma)) * (1.0 - 0.55 * groove) + 0.18 * max(ridge, scr);
        alb_mod = 1.0 + 0.07 * grain - 0.16 * groove + 0.10 * ridge;
    }
    else if (profile == 2u)
    {
        // panel scuff: painted ship bulkhead panels with scuffed bare-steel wear & recessed rivets
        float bare = clamp(ridge * 0.75 + scr * 0.85 + smoothstep(0.58, 0.82, feat.luma) * 0.35, 0.0, 1.0);
        rough = mix(mix(0.46, 0.62, grime), 0.28, bare) + 0.20 * groove;
        metal = mix(0.14, 0.82, bare) * (1.0 - 0.55 * groove);
        alb_mod = 1.0 + 0.065 * grain - 0.18 * groove + 0.11 * ridge + 0.05 * scr;
    }
    else if (profile == 3u)
    {
        // panel strip / pipes: 4-band industrial metallic trim & riveted pillars
        float bare = clamp(ridge * 0.80 + smoothstep(0.48, 0.78, feat.luma) * 0.45, 0.0, 1.0);
        rough = mix(mix(0.38, 0.56, grime), 0.26, bare) + 0.22 * groove;
        metal = mix(0.32, 0.86, bare) * (1.0 - 0.52 * groove);
        alb_mod = 1.0 + 0.06 * grain - 0.18 * groove + 0.12 * ridge;
    }
    else if (profile == 4u)
    {
        // tech rack plate: powder-coated electronics housing + anodized rails & recessed louvers
        float rail = clamp(ridge * 0.80 + smoothstep(0.50, 0.80, feat.luma) * 0.35, 0.0, 1.0);
        rough = mix(mix(0.38, 0.54, grime), 0.27, rail) + 0.24 * groove;
        metal = mix(0.24, 0.82, rail) * (1.0 - 0.60 * groove);
        ao = clamp(ao - 0.10 * groove, 0.42, 1.0);
        alb_mod = 1.0 + 0.055 * grain - 0.20 * groove + 0.11 * ridge;
    }
    else if (profile == 5u)
    {
        // panel generic: Pillar of Autumn warm cream/beige enamel corridor walls
        // Keep painted cream walls genuinely satin-matte dielectric enamel with crisp metal-chipped edges!
        float chip = clamp(ridge * 0.55 + scr * 0.70, 0.0, 1.0);
        float lower_trim = 1.0 - smoothstep(0.22, 0.45, feat.luma);
        rough = mix(mix(0.48, 0.64, grime), 0.30, chip * 0.75) + 0.20 * groove;
        metal = mix(mix(0.06, 0.38, lower_trim), 0.76, chip) * (1.0 - 0.60 * groove);
        alb_mod = 1.0 + 0.045 * grain - 0.18 * groove + 0.07 * ridge;
    }
    else if (profile == 6u)
    {
        // alpha test / metal grate: worn boot-polished tread peaks vs gritty oil-stained channels
        float peak = clamp(ridge * 0.75 + smoothstep(0.35, 0.70, feat.luma) * 0.55, 0.0, 1.0);
        rough = mix(mix(0.56, 0.74, grime), 0.28, peak) + 0.14 * groove;
        metal = mix(0.36, 0.86, peak) * (1.0 - 0.45 * groove);
        ao = clamp(ao - 0.14 * feat.alpha_edge, 0.44, 1.0);
        alb_mod = 1.0 + 0.06 * grain - 0.16 * groove + 0.10 * peak;
    }
    else if (profile == 7u)
    {
        // panels airlock: heavy pressure-sealed steel bulkhead doors
        float bare = clamp(ridge * 0.75 + scr * 0.75, 0.0, 1.0);
        rough = mix(mix(0.42, 0.58, grime), 0.28, bare) + 0.22 * groove;
        metal = mix(0.28, 0.84, bare) * (1.0 - 0.55 * groove);
        alb_mod = 1.0 + 0.06 * grain - 0.18 * groove + 0.10 * ridge;
    }
    else if (profile == 8u)
    {
        // detail strips: glossy-satin painted yellow/red hazard bands + bolted gunmetal rails
        float is_hazard = smoothstep(0.22, 0.44, feat.sat);
        float chip = clamp(scr * 0.85 + ridge * 0.55, 0.0, 1.0);
        float hazard_r = mix(0.34, 0.48, grime);
        float steel_r  = mix(0.32, 0.54, grime);
        rough = mix(steel_r, hazard_r, is_hazard * (1.0 - 0.7 * chip)) + 0.20 * groove;
        metal = mix(mix(0.55, 0.84, ridge), 0.06, is_hazard * (1.0 - 0.85 * chip)) * (1.0 - 0.55 * groove);
        alb_mod = 1.0 + 0.05 * grain - 0.16 * groove + 0.09 * ridge;
    }
    else
    {
        // 9: large lt steel (d40 Maw Warthog-run trench)
        float bare = clamp(ridge * 0.70 + scr * 0.80, 0.0, 1.0);
        rough = mix(mix(0.40, 0.60, grime), 0.28, bare) + 0.18 * groove;
        metal = mix(0.44, 0.82, bare) * (1.0 - 0.50 * groove);
        alb_mod = 1.0 + 0.065 * grain - 0.16 * groove + 0.10 * ridge;
    }

    out_n = ubsp_pack_normal_height(n_ts, hc);
    out_o = vec4(
        clamp(ao, 0.40, 1.0),
        clamp(rough, 0.22, 0.90),
        clamp(metal, 0.0, 0.94),
        ubsp_pack_albedo_mod(clamp(alb_mod, 0.72, 1.28)));
}

#endif // UNSC_BSP_BAKE_GLSL
