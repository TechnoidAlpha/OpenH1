// TERRAIN_PBR.GLSL
//
// Real-time GPU Heightfield Near-POM + Analytical Curvature/Depression Cavity +
// Nyquist-bandlimited world-space biome terrain PBR evaluator for walkable ground
// surfaces (XGPU_SCENERY_FAMILY_TERRAIN = 5u).
//
// Quality tiers:
//   quality >= 2 : primary G-buffer (near-only 3-step macro POM + linear secant,
//                  2-tap directional slope, analytical depression cavity, Nyquist bands)
//   quality == 1 : secondary RT bounce (lightweight single-step height/cavity fallback)
//   quality <= 0 : passthrough
//
// Biomes (matching xgpu_vulkan_scenery.h XGPU_SCENERY_ROCK_*):
//   0 = BEACH    (b30: silky warm ivory-gold wind-rippled dunes + coastal turf)
//   1 = DESERT   (bloodgulch, a50, ratrace: land.py eroded terracotta swells, dendritic
//                 runoff veins, drifted sand ripples, isolated patchy hairline clay fissures
//                 + lush olive-emerald / golden-straw meadow hills)
//   2 = FOREST   (a30, c10, beavercreek: damp peat/mud/roots + mossy turf)
//   3 = SNOW     (b40, c40, sidewinder: wind-sculpted sastrugi drifts + ice crystal glints)
//   4 = VOLCANIC (d20: pitted basalt crust + ash hollows)

#ifndef TERRAIN_PBR_GLSL
#define TERRAIN_PBR_GLSL

#ifdef LT2_COMMON_GLSL
#include "lt2_surface_sim.glsl"
#endif

#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN 5u
#endif

const float TERR_WU_TO_M = 3.048;
const float TERR_M_TO_WU = 1.0 / 3.048;

const mat2 TERR_SPIN = mat2(0.8, 0.6, -0.6, 0.8);
// Matches dust/land.py noise() domain rotation: q = (x*.79 + y*.613), v = (x*-.613 + y*.79)
const mat2 TERR_LAND_ROT = mat2(0.79, -0.613, 0.613, 0.79);
// Non-axis-aligned orthogonal basis for 2-tap directional slope evaluation
const vec2 TERR_DIR0 = vec2(0.79, 0.613);
const vec2 TERR_DIR1 = vec2(-0.613, 0.79);
const vec3 TERR_LUM = vec3(0.25, 0.62, 0.13);

// Precision-safe integer 2D hash returning [-1, 1] (matches dust/earth.comp, no sin() drift).
float terr_hash2(ivec2 c)
{
    uvec2 r = uvec2(c) * uvec2(1597334677u, 3812015801u);
    uint n = (r.x ^ r.y) * 2246822519u;
    n ^= n >> 15u;
    n *= 3266489917u;
    n ^= n >> 16u;
    return float(n) * 4.65661287e-10 - 1.0;
}

// Fast value-only cubic Hermite 2D noise in [-1, 1] for POM marches and macro/medium fields.
float terr_val2(vec2 q)
{
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Nyquist-bandlimited cubic Hermite 2D value noise + analytical gradient in lattice units.
vec3 terr_field2_cubic(vec2 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.24, 0.78, px * rate);
    if (w <= 0.0)
        return vec3(0.0);
    vec2 q = p * rate;
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
    return vec3(val, grad) * w;
}

// Nyquist-bandlimited C2 quintic 2D value noise + analytical gradient in lattice units.
// Returns vec3(value, dval/dqx, dval/dqy) attenuated smoothly to 0 before sub-pixel aliasing.
vec3 terr_field2(vec2 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.20, 0.68, px * rate);
    if (w <= 0.0)
        return vec3(0.0);
    vec2 q = p * rate;
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
    return vec3(val, grad) * w;
}

// Anisotropic Nyquist-bandlimited C2 2D value noise + analytical gradient in lattice units.
vec3 terr_field2_vec(vec2 p, vec2 rate, float px)
{
    float w = 1.0 - smoothstep(0.20, 0.68, px * max(rate.x, rate.y));
    if (w <= 0.0)
        return vec3(0.0);
    vec2 q = p * rate;
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
    return vec3(val, grad) * w;
}

// Analytical Nyquist-filtered mineral grit granules (matches dust/earth.comp:63-72).
// Returns vec4(slope.xy, albedo_tone_delta, top_coverage).
vec4 terr_grains2(vec2 p, float rate, float px)
{
    float fp = px * rate;
    if (fp > 0.24)
        return vec4(0.0);
    vec2 q_in = p * rate;
    ivec2 id = ivec2(floor(q_in));
    vec2 q = fract(q_in) - 0.5 - 0.22 * vec2(terr_hash2(id), terr_hash2(id + ivec2(71, 71)));
    float r = 0.12 + 0.16 * (0.5 + 0.5 * terr_hash2(id - ivec2(39, 39)));
    vec2 v = q / r;
    float f = length(v);
    float amount = (1.0 - smoothstep(0.16, 0.85, fp / r)) *
                   smoothstep(-0.53, 0.17, terr_hash2(id + ivec2(4, 4)));
    if (amount <= 0.0)
        return vec4(0.0);
    float top = amount * (1.0 - smoothstep(0.55, 1.08, f));
    float tone = top * (terr_hash2(id + ivec2(115, 115)) * 0.67 - 0.22)
               - amount * 0.28 * exp(-24.0 * (f - 1.0) * (f - 1.0));
    return vec4(v * top, tone, top);
}

// Fast single-cell domed embedded gravel/pebble bump (zero neighbor loops).
float terr_pebble_cell(vec2 q)
{
    ivec2 id = ivec2(floor(q));
    vec2 j = vec2(terr_hash2(id), terr_hash2(id + ivec2(71, 37))) * 0.21;
    vec2 d = fract(q) - 0.5 - j;
    float r = 0.14 + 0.11 * (0.5 + 0.5 * terr_hash2(id - ivec2(39, 19)));
    float exist = smoothstep(-0.30, 0.28, terr_hash2(id + ivec2(13, 53)));
    float u = dot(d, d) / (r * r);
    float dome = max(0.0, 1.0 - u);
    float collar = -0.15 * exp(-6.0 * (u - 1.15) * (u - 1.15));
    return exist * (dome * sqrt(dome) + collar);
}

// Patchy hairline hardpan fissures (matches land.py:51-61) — ONLY in small isolated
// compacted dry-clay pockets (~10-15% of bare dirt where packed0 > 0.68), broken up by
// drifted loose sand. Returns hairline split mask in [0, 1]; skips 3x3 Voronoi on ~85-90% of dirt!
float terr_clay_crack(vec2 p_m, vec2 pl_m, float packed0, float crack_w)
{
    if (crack_w <= 0.001 || packed0 <= 0.66)
        return 0.0;
    float pocket = clamp(1.85 * packed0 - 1.28 + 0.30 * terr_val2(pl_m * 13.78), 0.0, 1.0) * crack_w;
    if (pocket <= 0.001)
        return 0.0;
    // Warped clay cell coordinates (land.py:51-52 -> 17 & 21 wu^-1 = 5.58 & 6.89 m^-1)
    float w1 = 0.20 * terr_val2(pl_m * 6.23) + 0.066 * terr_val2(pl_m * 21.98);
    float w2 = 0.17 * terr_val2(pl_m * 7.55 + vec2(7.1, -3.9)) + 0.054 * terr_val2(pl_m * 26.90);
    vec2 uv_c = vec2(p_m.x * 5.58 + w1, p_m.y * 6.89 + w2);
    ivec2 cell = ivec2(floor(uv_c));
    vec2 frac_c = fract(uv_c);
    float d1 = 9.0;
    float d2 = 9.0;
    for (int cy = -1; cy <= 1; cy++)
    {
        for (int cx = -1; cx <= 1; cx++)
        {
            ivec2 nb = cell + ivec2(cx, cy);
            vec2 jitter = vec2(terr_hash2(nb), terr_hash2(nb.yx + ivec2(154, 0))) * 0.39;
            vec2 diff = vec2(float(cx), float(cy)) + 0.5 - jitter - frac_c;
            float r2 = dot(diff, diff);
            if (r2 < d1)
            {
                d2 = d1;
                d1 = r2;
            }
            else if (r2 < d2)
            {
                d2 = r2;
            }
        }
    }
    float seam = sqrt(max(d2, 1.0e-8)) - sqrt(max(d1, 1.0e-8));
    return exp(-(seam / 0.036) * (seam / 0.036)) * pocket;
}

// ---- Biome 1 (DESERT) sculpted heightfield in meters (exact land.py:42-69 frequencies) ----
// Cheap macro + medium eroded swells, dendritic runoff veins & medium clods (for near 3-step POM).
float terr_desert_macro_h(vec2 p_m, float loose, float packed, out float out_vein, out float out_base)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    // Soft multi-scale eroded swells (land.py: 5.7 wu^-1 -> 1.87 m^-1, 16 wu^-1 f=0.55 -> 5.25, 2.89 m^-1)
    float swell = 0.19 * terr_val2(pl * 1.87) + 0.11 * terr_val2(pl * vec2(5.25, 2.89));
    // Dendritic runoff veins (land.py:44-45 -> exp(-vein^2 * 35))
    float v_sig = terr_val2(pl * vec2(1.74, 0.90)) + 0.25 * terr_val2(pl * vec2(6.23, 3.93));
    float vein = exp(-v_sig * v_sig * 35.0);
    // Medium granular soil mounds (land.py:46 -> 28 wu^-1 = 9.19 m^-1)
    float clod = 0.15 * terr_val2(pl * 9.19) * (0.49 + 0.77 * loose);
    float damp_p = 1.0 - 0.29 * packed;
    out_vein = vein;
    out_base = clamp(0.54 + 0.85 * swell * damp_p - 0.020 * packed, 0.0, 1.0);
    float h = 0.54 + (swell + clod - 0.085 * vein) * damp_p - 0.020 * packed;
    return clamp(h, 0.0, 1.0);
}

// Full desert heightfield: land.py eroded swells + runoff veins + 64/139 granular mounds +
// soft drifted sand ripples + close-up gravel + patchy hairline clay fissures (~1mm).
float terr_desert_height(vec2 p_m, float loose, float packed0, float packed, float px_m, float crack_w,
                         out float out_vein, out float out_crack, out float out_gravel, out float out_base)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    float vein, base_h;
    float h = terr_desert_macro_h(p_m, loose, packed, vein, base_h);

    float rough_w = (0.49 + 0.77 * loose) * (1.0 - 0.29 * packed);
    // land.py:46 granular relief: 64 wu^-1 (21.0 m^-1) and 139 wu^-1 (45.6 m^-1)
    float w64 = 1.0 - smoothstep(0.008, 0.032, px_m);
    if (w64 > 0.001)
        h += 0.085 * terr_val2(pl * 21.0) * rough_w * w64;

    float w139 = 1.0 - smoothstep(0.003, 0.014, px_m);
    if (w139 > 0.001)
        h += 0.042 * terr_val2(pl * 45.6) * rough_w * w139;

    // Soft drifted sand ripples + loose sand micro-mounds (land.py:66-68)
    float sand = 1.0 - packed;
    float wave_w = (1.0 - smoothstep(0.006, 0.022, px_m)) * sand;
    if (wave_w > 0.001)
    {
        float wave = sin(66.6 * p_m.x + 36.4 * p_m.y + 2.8 * terr_val2(pl * 1.97));
        h += (0.040 * wave + 0.038 * terr_val2(pl * 27.6)) * wave_w;
    }

    // Subtle close-range embedded gravel domes (blends cleanly under 3D scree chips)
    float grav_w = 1.0 - smoothstep(0.0035, 0.015, px_m);
    float gravel = 0.0;
    if (grav_w > 0.001)
    {
        gravel = terr_pebble_cell(pl * 34.0) * grav_w;
        h += 0.042 * gravel * (0.45 + 0.65 * loose);
    }

    // Patchy hairline hardpan fissures (land.py:61,67 -> ~1mm amplitude, isolated dry pockets only)
    float crack = terr_clay_crack(p_m, pl, packed0, crack_w);
    h -= 0.034 * crack;

    out_vein = vein;
    out_crack = crack;
    out_gravel = gravel;
    out_base = base_h;
    return clamp(h, 0.0, 1.0);
}

// ---- Biome 0 (BEACH) silky wind-rippled dune heightfield in meters ----
// Multi-octave mid-scale wind-sculpted sand swells (~1.9m) & macro beach berms (~7.4m)
// with exact analytical XY slopes so mid/far beaches catch raking sunlight all the way
// to 100-120m+ while staying strictly Nyquist-bandlimited under DLSS-RR / SMAA.
void terr_beach_dunes(vec2 p_m, float loose, float px_m, float dist_m,
                      out vec2 out_slope, out float out_crest, out float out_cavity,
                      out float out_tint)
{
    // 1. Mid-scale wind-sculpted sand swells / troughs (~1.9m wavelength, 3.30 rad/m)
    //    Rotated off primary 30cm ripples so swells interlock organically with near ripples.
    const vec2 SW_R0 = vec2(0.601815, -0.798636);
    const vec2 SW_R1 = vec2(0.798636,  0.601815);
    vec2 s_m = vec2(dot(p_m, SW_R0), dot(p_m, SW_R1));

    float px_mid_m = mix(px_m, dist_m * 0.0022, 0.45);
    float sw_w    = 1.0 - smoothstep(0.14, 0.42, px_mid_m);
    float sw_h2_w = 1.0 - smoothstep(0.08, 0.24, px_mid_m);

    vec2 sw_slope = vec2(0.0);
    float sw_val = 0.0;
    if (sw_w > 0.001)
    {
        vec3 sw_warp  = terr_field2_cubic(s_m, 0.42, px_mid_m);
        vec3 sw_mound = terr_field2_cubic(s_m + vec2(4.7, -2.3), 0.56, px_mid_m);
        float sw_env  = 0.48 + 0.52 * smoothstep(-0.52, 0.48, sw_mound.x + 0.35 * sw_warp.x);

        float sw_m_arg   = s_m.x * 0.52 + 0.55 * sin(s_m.y * 0.36);
        float sw_m_cos   = cos(sw_m_arg);
        float sw_meander = 1.45 * sin(sw_m_arg);
        float dmeander_dx = 1.45 * 0.52 * sw_m_cos;
        float dmeander_dy = 1.45 * 0.55 * 0.36 * cos(s_m.y * 0.36) * sw_m_cos;

        float sw_phase = 3.30 * s_m.y + sw_meander + 1.95 * sw_warp.x;
        vec2 dphi_ds   = vec2(dmeander_dx, 3.30 + dmeander_dy) + 1.95 * sw_warp.yz * 0.42;

        float sw_wave  = sin(sw_phase) + (0.22 * sw_h2_w) * sin(sw_phase * 2.0 - 0.55);
        float dsw_dphi = cos(sw_phase) + (0.44 * sw_h2_w) * cos(sw_phase * 2.0 - 0.55);

        float sw_amp_m = (0.011 + 0.006 * loose) * sw_env * sw_w;
        vec2 grad_s = (sw_amp_m * dsw_dphi) * dphi_ds + sw_mound.yz * (0.014 * sw_w);
        sw_slope = grad_s.x * SW_R0 + grad_s.y * SW_R1;
        sw_val = (0.72 * sw_wave * sw_env + 0.28 * sw_mound.x) * sw_w;
    }

    // 2. Macro beach berms / wind-drift undulations (~7.4m wavelength, 0.85 rad/m)
    //    Sculptural coastal undulations legible out to 100-120m+ under raking sunlight.
    const vec2 BM_R0 = vec2(0.342020, -0.939693);
    const vec2 BM_R1 = vec2(0.939693,  0.342020);
    vec2 b_m = vec2(dot(p_m, BM_R0), dot(p_m, BM_R1));

    float px_macro_m = mix(px_m, dist_m * 0.0025, 0.45);
    float bm_w    = 1.0 - smoothstep(0.85, 2.60, px_macro_m);
    float bm_h2_w = 1.0 - smoothstep(0.45, 1.35, px_macro_m);

    vec2 bm_slope = vec2(0.0);
    float bm_val = 0.0;
    if (bm_w > 0.001)
    {
        vec3 bm_warp = terr_field2_cubic(b_m + vec2(-3.1, 5.4), 0.13, px_macro_m);
        vec3 bm_bank = terr_field2_cubic(b_m + vec2(7.3, -4.8), 0.16, px_macro_m);
        float bm_env = 0.55 + 0.45 * smoothstep(-0.55, 0.52, bm_bank.x);

        float bm_m_arg   = b_m.x * 0.18 + 0.50 * sin(b_m.y * 0.13);
        float bm_m_cos   = cos(bm_m_arg);
        float bm_meander = 1.35 * sin(bm_m_arg);
        float dbm_dx     = 1.35 * 0.18 * bm_m_cos;
        float dbm_dy     = 1.35 * 0.50 * 0.13 * cos(b_m.y * 0.13) * bm_m_cos;

        float bm_phase = 0.85 * b_m.y + bm_meander + 1.80 * bm_warp.x;
        vec2 dbm_ds    = vec2(dbm_dx, 0.85 + dbm_dy) + 1.80 * bm_warp.yz * 0.13;

        float bm_wave  = sin(bm_phase) + (0.18 * bm_h2_w) * sin(bm_phase * 2.0 - 0.45);
        float dbm_dphi = cos(bm_phase) + (0.36 * bm_h2_w) * cos(bm_phase * 2.0 - 0.45);

        float bm_amp_m = (0.042 + 0.014 * loose) * bm_env * bm_w;
        vec2 grad_b = (bm_amp_m * dbm_dphi) * dbm_ds + bm_bank.yz * (0.020 * bm_w);
        bm_slope = grad_b.x * BM_R0 + grad_b.y * BM_R1;
        bm_val = (0.68 * bm_wave * bm_env + 0.32 * bm_bank.x) * bm_w;
    }

    out_slope  = sw_slope + bm_slope;
    out_crest  = clamp(0.58 * sw_val + 0.42 * bm_val, -1.0, 1.0);
    out_cavity = clamp(1.0 + 0.055 * sw_val + 0.045 * bm_val, 0.89, 1.10);
    out_tint   = clamp(0.50 * sw_val + 0.50 * bm_val, -1.0, 1.0);
}

// Macro primary wind ripples (~28-32cm wavelength) riding over gentle ~1.9m mid-swells:
// Normalized to [0, 1] across POM_DEPTH_BEACH_M = 0.024m with a low-frequency wind-drift patch
// mask so large expanses of beach read as smooth wind-scoured coastal sand with organic, soft
// ripple patches fading naturally in and out (never harsh uniform corduroy stripes).
float terr_beach_macro_h(vec2 p_m, float loose, float px_rip_m, out float out_crest, out float out_base)
{
    vec2 t_m = vec2(dot(p_m, vec2(0.82, -0.572)), dot(p_m, vec2(0.572, 0.82)));
    float bank = terr_val2(t_m * 1.15);
    float skew = terr_val2(t_m * vec2(1.45, 2.75));
    float wake = terr_val2(t_m * vec2(2.40, 1.45));

    // Low-frequency warped wind-drift patch mask (~0.10-0.14 cycles/wu = 0.033-0.046 m^-1)
    // breaks up uniformity so smooth wind-scoured flats alternate organically with rippled drifts.
    vec2 drift_w = vec2(terr_val2(p_m * 0.032 + vec2(3.7, -1.9)),
                        terr_val2(p_m * 0.032 + vec2(-2.4, 5.1)));
    float drift_fbm = 0.65 * terr_val2(p_m * 0.040 + 0.85 * drift_w)
                    + 0.35 * terr_val2(t_m * 0.092 + 0.45 * drift_w);
    float drift_patch = smoothstep(-0.20, 0.48, drift_fbm);
    float rip_env = (0.08 + 0.92 * drift_patch)
                  * (0.28 + 0.72 * smoothstep(-0.52, 0.48, wake + 0.45 * skew));

    // Gentle aeolian wind undulations (~30cm wavelength -> 21.0 rad/m):
    // soft 2nd + tiny 3rd harmonic preserve natural wind-formed curvature without sharp ribs.
    float phase1 = 21.0 * t_m.y + 2.1 * sin(t_m.x * 2.4 + 0.9 * sin(t_m.y * 1.5))
                 + 0.70 * sin(t_m.x * 6.5 + t_m.y * 2.6)
                 + 2.3 * bank + 1.15 * wake + 0.42 * skew;
    float rip1_w    = 1.0 - smoothstep(0.036, 0.132, px_rip_m);
    float rip1_h2_w = 1.0 - smoothstep(0.022, 0.072, px_rip_m);
    float rip1_h3_w = 1.0 - smoothstep(0.014, 0.046, px_rip_m);
    float rip1 = (sin(phase1)
                + (0.18 * rip1_h2_w) * sin(phase1 * 2.0 - 0.55)
                + (0.035 * rip1_h3_w) * sin(phase1 * 3.0 - 1.10)) * (0.86 * rip1_w);

    // Gentle ~1.9m mid-swell envelope folded into the POM heightfield so foreground ripples
    // physically ride over rolling micro-banks at eye level.
    float mid_swell = 0.08 * sin(3.30 * dot(p_m, vec2(0.798636, 0.601815)) + 1.45 * bank);

    float amp = (0.30 + 0.70 * loose) * rip_env;
    out_crest = clamp(0.50 + 0.30 * rip1 * rip_env, 0.0, 1.0);
    out_base  = clamp(0.50 + 0.11 * bank + 0.05 * skew + mid_swell, 0.16, 0.84);
    return clamp(out_base + 0.25 * amp * rip1, 0.0, 1.0);
}

// Full beach dune heightfield: primary wind dunes + soft secondary wind ripples (~7cm, anti-aliased).
float terr_beach_height(vec2 p_m, float loose, float px_m, float px_rip_m, out float out_crest, out float out_base)
{
    float crest1, base_h;
    float h = terr_beach_macro_h(p_m, loose, px_rip_m, crest1, base_h);

    // Soft secondary wind ripples (~7cm wavelength -> 88.0 rad/m), strictly Nyquist-bandlimited
    float rip2_w = 1.0 - smoothstep(0.0035, 0.012, px_m);
    float rip2 = 0.0;
    if (rip2_w > 0.001)
    {
        vec2 t_m = vec2(dot(p_m, vec2(0.82, -0.572)), dot(p_m, vec2(0.572, 0.82)));
        float wake = terr_val2(t_m * vec2(2.40, 1.45));
        float phase2 = 88.0 * t_m.y + 1.25 * sin(t_m.x * 8.5 + 0.8 * t_m.y) + 1.6 * wake;
        rip2 = (sin(phase2) + 0.10 * sin(phase2 * 2.0 - 0.50)) * rip2_w;
        float amp2 = (0.20 + 0.80 * loose) * rip2_w;
        h += 0.026 * amp2 * rip2;
    }

    out_crest = clamp(crest1 + 0.08 * rip2, 0.0, 1.0);
    out_base = base_h;
    return clamp(h, 0.0, 1.0);
}

// ---- Anisotropic directional Turf heightfield in meters (shared by Desert, Beach, Forest grass) ----
float terr_turf_height(vec2 p_m, float vigor, float px_m, out float out_base)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    float clump = 0.55 * terr_val2(pl * 2.4) + 0.45 * terr_val2(pl * vec2(5.2, 9.6));
    out_base = clamp(0.48 + 0.18 * clump, 0.0, 1.0);
    float b1_w = 1.0 - smoothstep(0.008, 0.050, px_m);
    float blades = 0.0;
    if (b1_w > 0.001)
    {
        vec2 pr = TERR_SPIN * p_m;
        float s1 = terr_val2(pl * vec2(12.5, 36.0));
        float s2 = terr_val2(pr * vec2(32.0, 11.0));
        blades = (0.56 * s1 + 0.44 * s2) * b1_w;
        float b2_w = 1.0 - smoothstep(0.004, 0.022, px_m);
        if (b2_w > 0.001)
            blades += 0.30 * terr_val2(pl * vec2(28.0, 82.0)) * b2_w;
    }
    float h = 0.48 + 0.22 * clump + 0.25 * blades * (0.65 + 0.35 * vigor);
    return clamp(h, 0.0, 1.0);
}

// ---- Biome 2 (FOREST) damp peat / mud / root-mound heightfield in meters ----
float terr_forest_height(vec2 p_m, float damp, float px_m, out float out_base)
{
    vec2 pr = TERR_SPIN * p_m;
    float mound = 0.60 * terr_val2(p_m * 1.4) + 0.40 * terr_val2(pr * 3.8);
    float f_w = 1.0 - smoothstep(0.008, 0.040, px_m);
    float detail = f_w > 0.001 ? (0.55 * terr_val2(p_m * 11.5) + 0.45 * terr_val2(pr * 26.0)) * f_w : 0.0;
    float damp_s = mix(1.0, 0.68, damp);
    out_base = clamp(0.54 + 0.17 * mound * damp_s - 0.10 * damp, 0.0, 1.0);
    return clamp(0.54 + (0.20 * mound + 0.14 * detail) * damp_s - 0.10 * damp, 0.0, 1.0);
}

// ---- Biome 3 (SNOW) wind-sculpted sastrugi drift heightfield in meters ----
float terr_snow_height(vec2 p_m, float px_m, out float out_base)
{
    vec2 t_m = vec2(dot(p_m, vec2(0.866, -0.5)), dot(p_m, vec2(0.5, 0.866)));
    float drift = terr_val2(t_m * vec2(0.46, 0.92));
    float sast = terr_val2(t_m * vec2(1.38, 3.60));
    float p1 = 5.77 * t_m.y + 1.8 * sin(t_m.x * 1.02) + 2.1 * drift;
    float w1 = 1.0 - smoothstep(0.032, 0.14, px_m);
    float wave1 = (sin(p1) + 0.24 * sin(p1 * 2.0 - 0.5)) * w1;
    float w2 = 1.0 - smoothstep(0.008, 0.042, px_m);
    float wave2 = 0.0;
    if (w2 > 0.001)
    {
        float p2 = 22.6 * t_m.y + 1.35 * sin(t_m.x * 3.12 + 0.26 * t_m.y) + 1.45 * sast;
        wave2 = (sin(p2) + 0.20 * sin(p2 * 2.0 - 0.6)) * w2;
    }
    out_base = clamp(0.52 + 0.18 * drift + 0.08 * sast, 0.0, 1.0);
    return clamp(0.52 + 0.18 * drift + 0.10 * sast + 0.15 * wave1 + 0.060 * wave2, 0.0, 1.0);
}

// ---- Biome 4 (VOLCANIC) pitted basalt crust & ash hollows heightfield in meters ----
float terr_volcanic_height(vec2 p_m, float px_m, out float out_pit, out float out_base)
{
    vec2 pr = TERR_SPIN * p_m;
    float f1 = terr_val2(p_m * 2.6);
    float f2 = terr_val2(pr * 8.2);
    float f_w = 1.0 - smoothstep(0.006, 0.032, px_m);
    float f3 = f_w > 0.001 ? terr_val2(p_m * 24.0) * f_w : 0.0;
    float pit = smoothstep(0.22, 0.78, -f2 - 0.52 * f3);
    out_pit = pit;
    out_base = clamp(0.58 + 0.16 * f1, 0.0, 1.0);
    return clamp(0.58 + 0.16 * f1 + 0.10 * f2 + 0.06 * f3 - 0.28 * pit, 0.0, 1.0);
}

// Evaluate seamless foreground root-thatch soil (0-18m under 3D grass carpet) blended smoothly
// into lush, fast mid-to-far meadow hills (zero POM loops beyond 18m!).
// Astra strata/surface.glsl:41-69 procedural embedded beach pebbles & white scalloped shell chips.
// Returns vec4(height_offset, mineral_id [>0.73=shell], rim_edge, hit_mask) with analytical XY slope.
vec4 terr_beach_chips(vec2 xy_wu, float freq, float cover, float px, int seed, out vec2 out_slope)
{
    out_slope = vec2(0.0);
    // Strict Nyquist gate so embedded pebbles/shells fade smoothly into mineral grain with zero aliasing
    float nyq = 1.0 - smoothstep(0.032, 0.145, px * freq);
    if (nyq <= 0.001 || cover <= 0.005)
        return vec4(0.0);
    vec2 q = xy_wu * freq;
    ivec2 cell = ivec2(floor(q));
    uint h0 = uint(cell.x * 1664525 + cell.y * 1013904223 + seed * 374761393);
    h0 = (h0 ^ (h0 >> 16u)) * 2246822519u;
    h0 = (h0 ^ (h0 >> 13u)) * 3266489917u;
    uint h1 = h0 * 747796405u + 2891336453u;
    float r = float(h0 & 0xFFFFu) * (1.0 / 65535.0);
    float f = float((h0 >> 16u) & 0xFFFFu) * (1.0 / 65535.0);
    float rad = 0.072 + 0.165 * f * f;
    float exists = smoothstep(r, r + 0.12, cover) * nyq * (1.0 - smoothstep(0.20, 0.90, (px * freq) / rad));
    if (exists <= 0.001)
        return vec4(0.0);
    vec2 shift = vec2(float(h1 & 0xFFu), float((h1 >> 8u) & 0xFFu)) * (1.0 / 255.0) - 0.5;
    float ang = float((h1 >> 16u) & 0xFFu) * (6.2831853 / 255.0);
    float ca = cos(ang), sa = sin(ang);
    mat2 R = mat2(ca, sa, -sa, ca);
    vec2 dv = fract(q) - 0.5 - 0.40 * shift;
    vec2 v = (R * dv) / rad;
    float asp = 1.05 + 0.72 * float((h1 >> 24u) & 0xFFu) * (1.0 / 255.0);
    v.y *= asp;
    uint h2 = h1 * 1597334677u + 1442695041u;
    float mineral = float(h2 & 0xFFFFu) * (1.0 / 65535.0);
    float facet = float((h2 >> 16u) & 0xFFFFu) * (1.0 / 65535.0);
    float d = max(max(abs(v.x - 0.13 * v.y), abs(v.y + 0.20 * v.x)), 0.81 * abs(v.x + v.y));
    d = mix(d, length(v), 0.37 + 0.48 * mineral);
    float top = min(0.58 + 0.32 * facet + 0.26 * v.x - 0.14 * v.y, 1.02 - 0.70 * abs(v.y - 0.28 * v.x));
    float shape = max(0.0, min(top - 0.27 * d * d, (1.0 - d * d) * (0.68 + 0.42 * mineral)));
    if (mineral > 0.73)
    {
        float ribs = cos((10.0 + facet * 8.0) * atan(v.y, v.x + 1.2) + 0.58 * v.x);
        d = max(d + 0.032 * ribs + 0.13 * v.y, 0.38 + abs(v.y + 0.17 * v.x) * 0.95 - 0.23 * v.x);
        shape = max(0.0, 1.0 - d * d) * (0.34 + 0.18 * v.x + 0.06 * ribs);
    }
    float hit = (1.0 - smoothstep(0.86, 1.04, d)) * exists;
    float edge = exists * exp(-18.0 * (d - 1.0) * (d - 1.0));
    float h_out = shape * rad * exists * (0.34 + 0.22 * facet);
    if (hit > 0.01)
    {
        // Outward domed slope of the embedded pebble/shell in world XY
        vec2 g_loc = -v * (0.68 * hit * (0.55 + 0.45 * facet));
        out_slope = transpose(R) * vec2(g_loc.x, g_loc.y * asp);
    }
    return vec4(h_out, mineral, edge, hit);
}

// Smooth handoff between foreground 3D grass carpet (0-20m) and mid-far meadow hills (22-44m+).
// grass_biome: 0 = BEACH (b30 coastal turf), 1 = DESERT (Blood Gulch straw-strawland hills), 2 = FOREST (a30 lush emerald).
void terr_eval_grass_carpet(vec2 p_m, vec2 pl_m, vec2 rq_wu, vec2 pom_ray_m,
                            float dist_m, float px, float px_m, float slope_fade, float view_fade,
                            vec3 albedo, float grass_w, float soil_cavity, int grass_biome,
                            out vec3 out_col, out vec2 out_slope, out float out_rough,
                            out vec3 out_f0, out vec3 out_f90)
{
    bool is_desert = (grass_biome == 1);
    bool is_forest = (grass_biome == 2);

    float vigor = clamp(0.49 + 0.58 * terr_val2(pl_m * vec2(2.20, 1.38))
                      + 0.34 * terr_val2(pl_m * 4.92)
                      + 0.18 * terr_val2(pl_m * 13.4), 0.0, 1.0);
    // Exact rotated-lattice dry patch field aligned 1:1 with xgpu_vulkan_terrain.c (0.68 & 2.45 wu^-1)
    float patch_dry = 0.62 * (0.5 + 0.5 * terr_val2(rq_wu * 0.68))
                    + 0.38 * (0.5 + 0.5 * terr_val2(rq_wu * 2.45));
    float border_dry = 1.0 - smoothstep(0.08, 0.50, grass_w);
    float soil_arid = smoothstep(0.62, 1.42, albedo.r / max(0.015, albedo.g));

    // Align handoff with unified hierarchical 3D grass (Tier 1 fades across 19..47m, Tier 0 across
    // 29..78m with stochastic thinning) so dark humus grounds near blades directly underfoot and
    // transitions smoothly into matte micro-shadowed aggregate turf across 14..38m with zero gap ring.
    float far_turf = smoothstep(14.0, 38.0, dist_m);

    // 1. Foreground sculpted root-thatch, mossy humus crowns, fallen straw & soil pebbles (0..22m)
    //    underneath 3D grass blades — real 3-step Steep POM + heightfield normal relief + crevice AO!
    vec3 fg_col = albedo;
    vec2 fg_slope = vec2(0.0);
    float fg_rough = 0.89;
    float h_fg_c = 0.50;
    if (far_turf < 0.999)
    {
        const float POM_DEPTH_FG_M = 0.038;
        float fg_pom_fade = (1.0 - smoothstep(14.0, 22.0, dist_m))
                          * (1.0 - smoothstep(0.010, 0.022, px_m))
                          * slope_fade * view_fade;
        vec2 pf_m = p_m;
        float h_fbase;
        float h_fc = terr_turf_height(pf_m, vigor, px_m, h_fbase);
        if (fg_pom_fade > 0.001)
        {
            const float INV_FSTEPS = 1.0 / 3.0;
            vec2 step_m = pom_ray_m * (POM_DEPTH_FG_M * fg_pom_fade * INV_FSTEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_fc, cur_h = h_fc;
            vec2 prev_p = pf_m, cur_p = pf_m;
            for (int s = 0; s < 3; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l;
                prev_h = cur_h;
                prev_p = cur_p;
                cur_l -= INV_FSTEPS;
                cur_p += step_m;
                float dummy_b;
                cur_h = terr_turf_height(cur_p, vigor, px_m, dummy_b);
            }
            float before = prev_l - prev_h;
            float after = cur_h - cur_l;
            float denom = before + after;
            float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
            pf_m = mix(prev_p, cur_p, wt);
            h_fc = terr_turf_height(pf_m, vigor, px_m, h_fbase);
        }
        h_fg_c = h_fc;

        // 2-tap directional heightfield slope across sculpted root crowns & soil hollows
        float eps_fg = clamp(px_m * 0.65, 0.007, 0.045);
        float fdb0, fdb1;
        float h_fpx = terr_turf_height(pf_m + TERR_DIR0 * eps_fg, vigor, px_m, fdb0);
        float h_fpy = terr_turf_height(pf_m + TERR_DIR1 * eps_fg, vigor, px_m, fdb1);
        vec2 fg_dir = vec2(h_fpx - h_fc, h_fpy - h_fc) * (POM_DEPTH_FG_M / eps_fg);
        vec2 bed_slope = (TERR_DIR0 * fg_dir.x + TERR_DIR1 * fg_dir.y) * 1.45;

        // Multi-scale soil clods, matted thatch fibers & tiny embedded soil gravel (Nyquist-safe)
        vec2 pf_wu = pf_m * TERR_M_TO_WU;
        vec2 plf_m = TERR_LAND_ROT * pf_m;
        vec2 plf_wu = TERR_LAND_ROT * pf_wu;
        vec2 prf_wu = TERR_SPIN * pf_wu;
        vec3 r_clump = terr_field2_cubic(plf_wu, 11.0, px);
        vec3 r_clod  = terr_field2_cubic(prf_wu, 29.0, px);
        vec3 r_thatch = terr_field2_vec(plf_wu, vec2(44.0, 118.0), px);
        vec3 r_cross  = terr_field2_vec(prf_wu, vec2(126.0, 46.0), px);
        vec4 soil_grit = terr_grains2(prf_wu, 156.0, px);
        fg_slope = bed_slope
                 + transpose(TERR_LAND_ROT) * (r_clump.yz * 0.14 + r_thatch.yz * vec2(0.10, 0.16))
                 + transpose(TERR_SPIN) * (r_clod.yz * 0.14 + r_cross.yz * vec2(0.14, 0.08) + soil_grit.yz * 0.12);

        // Deep root-crown & soil-crevice depression AO so shaded pockets contrast crisply against raised tufts
        float root_mottle = terr_val2(plf_m * 11.5) * 0.55 + terr_val2((TERR_SPIN * pf_m) * 29.0) * 0.45;
        float crown_mask = smoothstep(0.24, 0.80, h_fc + 0.14 * r_clump.x + 0.10 * r_clod.x);
        float crevice_ao = clamp(mix(0.46, 1.12, crown_mask)
                               * clamp(0.90 + 0.72 * (h_fc - h_fbase), 0.64, 1.12), 0.42, 1.16);
        float root_ao = crevice_ao * clamp(0.86 + 0.18 * root_mottle, 0.64, 1.06) * mix(0.76, 1.0, soil_cavity);

        // Distinct soil-crevice dark humus vs raised mossy root crowns + fallen golden straw litter + dirt pebbles
        vec3 humus_scale = is_desert ? vec3(0.44, 0.58, 0.32) : (is_forest ? vec3(0.36, 0.56, 0.28) : vec3(0.42, 0.55, 0.32));
        vec3 dark_soil = is_desert ? vec3(0.052, 0.042, 0.022) : (is_forest ? vec3(0.024, 0.036, 0.014) : vec3(0.038, 0.042, 0.022));
        vec3 moss_crown = is_desert ? vec3(0.056, 0.098, 0.024) : (is_forest ? vec3(0.034, 0.092, 0.020) : vec3(0.046, 0.088, 0.026));
        vec3 bed_base = mix(dark_soil, mix(albedo * humus_scale, moss_crown, clamp(0.28 + 0.26 * vigor, 0.0, 0.58)),
                            smoothstep(0.18, 0.78, crown_mask));
        // Subtle warm mineral gravel / soil clod flecks in dark soil pockets
        float clod_fleck = smoothstep(0.22, 0.78, soil_grit.x) * (1.0 - 0.55 * crown_mask);
        bed_base *= (1.0 + 0.22 * clod_fleck - 0.14 * (1.0 - soil_grit.w));

        float fg_dry = is_desert
            ? clamp(border_dry * (0.62 + 0.38 * patch_dry) + (1.0 - vigor) * 0.32 * patch_dry, 0.0, 0.90)
            : (is_forest ? 0.05 * (1.0 - vigor) : border_dry * 0.35);
        float straw_dir = max(r_thatch.x, r_cross.x);
        float straw_fleck = smoothstep(0.18, 0.68, straw_dir + 0.22 * terr_val2(plf_m * vec2(20.0, 56.0))) *
                            clamp(0.12 + (1.0 - vigor) * 0.30 + fg_dry * 0.48, 0.0, 0.72) *
                            smoothstep(0.28, 0.72, h_fc);
        fg_col = mix(bed_base * root_ao, vec3(0.30, 0.20, 0.058) * root_ao, straw_fleck);
        fg_col = mix(fg_col, vec3(0.24, 0.16, 0.048) * root_ao, fg_dry * 0.40);
        // Porous root-thatch, mossy humus & fallen straw under 3D grass must stay ultra-matte (0.86..0.96)
        // so exposed inter-blade gaps at 12..25m never catch a wet/plastic dielectric highlight.
        fg_rough = clamp(mix(0.95, 0.88, crown_mask * 0.50) - 0.02 * straw_fleck - 0.015 * clod_fleck, 0.86, 0.96);
    }

    // 2. Physically based aggregate grass canopy BRDF for mid-to-far meadow hills (zero POM beyond 22m):
    //    - Toksvig / microflake normal-variance aggregation pushes effective roughness to 0.87..0.96 with distance
    //    - Deep inter-blade canopy micro-AO & cavity Fresnel occlusion eliminate smooth plastic-hill glare
    //    - Luminance & chromaticity harmonized with the 3D grass blade carpet for a seamless LOD handoff.
    vec3 far_col = fg_col;
    vec2 far_slope = fg_slope;
    float far_rough = 0.91;
    float h_turf_c = h_fg_c;
    if (far_turf > 0.001)
    {
        const float POM_DEPTH_TURF_M = 0.032;
        vec2 pt_m = p_m;
        float h_base;
        float h_c = terr_turf_height(pt_m, vigor, px_m, h_base);
        h_turf_c = h_c;

        // Softened 2-tap directional turf slope (skipped on far hills where analytical micro-grain suffices)
        far_slope = vec2(0.0);
        if (px_m < 0.055)
        {
            float eps_t = clamp(px_m * 0.70, 0.016, 0.075);
            float db0, db1;
            float h_px = terr_turf_height(pt_m + TERR_DIR0 * eps_t, vigor, px_m, db0);
            float h_py = terr_turf_height(pt_m + TERR_DIR1 * eps_t, vigor, px_m, db1);
            vec2 d_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_TURF_M / eps_t);
            far_slope = (TERR_DIR0 * d_dir.x + TERR_DIR1 * d_dir.y) * 0.68;
        }

        // Analytical intra-canopy micro-shadowing (vertical blade canopy traps ~12-18% light in root cavities
        // rather than brightening sunlit crests above 1.0, matching the deeper luminance of 3D grass blades).
        float thatch_ao = clamp(mix(0.56, 1.04, smoothstep(0.18, 0.84, h_c))
                              * clamp(0.90 + 0.38 * (h_c - h_base), 0.72, 1.05), 0.48, 1.06);

        // Analytical blade/clump grain + directional swept grass-stroke macro bands surviving out to ~250m.
        // Keep macro hill-wave normals soft so sunlit slopes read as fuzzy turf rather than molded plastic.
        vec2 pt_wu = pt_m * TERR_M_TO_WU;
        vec2 plt_wu = TERR_LAND_ROT * pt_wu;
        vec2 prt_wu = TERR_SPIN * pt_wu;
        vec3 g_macro  = terr_field2_cubic(plt_wu, 1.8, px);
        vec3 g_swell  = terr_field2_vec(prt_wu, vec2(4.2, 6.8), px);
        vec3 g_stroke = terr_field2_vec(plt_wu, vec2(5.8, 19.5), px);
        vec3 g_cross  = terr_field2_vec(prt_wu, vec2(17.5, 6.4), px);
        vec3 g_clump  = terr_field2_cubic(plt_wu, 12.0, px);
        vec3 g_tuft   = terr_field2_vec(plt_wu, vec2(24.0, 52.0), px);
        vec3 g_blade  = terr_field2_vec(prt_wu, vec2(140.0, 52.0), px);
        float dir_stroke = 0.62 * g_stroke.x + 0.38 * g_cross.x;
        far_slope += transpose(TERR_LAND_ROT) * (g_macro.yz * 0.062 + g_stroke.yz * vec2(0.055, 0.105)
                   + g_clump.yz * 0.075 + g_tuft.yz * vec2(0.080, 0.130))
                   + transpose(TERR_SPIN) * (g_swell.yz * vec2(0.060, 0.072) + g_cross.yz * vec2(0.085, 0.045)
                   + g_blade.yz * vec2(0.100, 0.050));

        // Biome-isolated straw-edged dry-border hue (Blood Gulch golden straw; a30 stays lush alpine emerald)
        float dry_scale = is_desert ? 1.0 : (is_forest ? 0.16 : 0.48);
        float border_scale = is_desert ? 0.88 : (is_forest ? 0.10 : 0.42);
        float dry_patch = smoothstep(0.16, 0.84, (1.0 - vigor) * 0.56 + 0.44 * (patch_dry - 0.5)
                                   + 0.22 * soil_arid + 0.24 * g_macro.x + 0.20 * g_clump.x) * dry_scale;
        float border_straw = border_dry * (0.55 + 0.45 * patch_dry + 0.18 * soil_arid) * border_scale;
        float straw_tip = smoothstep(0.38, 0.84, h_c + 0.16 * g_swell.x + 0.22 * dir_stroke
                                   + 0.18 * g_tuft.x + 0.14 * g_blade.x)
                        * clamp(0.20 * dry_scale + 0.72 * max(dry_patch, border_straw), 0.0, 1.0);

        vec3 green_lo = is_forest ? vec3(0.48, 1.16, 0.38) : (is_desert ? vec3(0.52, 1.10, 0.32) : vec3(0.58, 1.10, 0.45));
        vec3 green_hi = is_forest ? vec3(0.72, 1.28, 0.45) : (is_desert ? vec3(0.76, 1.22, 0.38) : vec3(0.80, 1.20, 0.52));
        vec3 green_turf = albedo * mix(green_lo, green_hi, clamp(vigor + 0.18 * g_macro.x + 0.08 * dir_stroke, 0.0, 1.0));
        vec3 meadow_floor = is_forest ? vec3(0.044, 0.135, 0.028) : (is_desert ? vec3(0.060, 0.128, 0.023) : vec3(0.054, 0.125, 0.034));
        green_turf = mix(green_turf, max(green_turf, meadow_floor), 0.34 * grass_w);

        // Astra grass.py sun-cured golden straw calibrated to 3D straw blade average luminance
        vec3 straw_tint = vec3(0.38, 0.245, 0.058) * (0.86 + 0.18 * g_swell.x + 0.20 * dir_stroke + 0.16 * g_tuft.x + 0.12 * g_blade.x);
        float straw_w_far = clamp(max(border_straw * 0.84, dry_patch * 0.30 + straw_tip * 0.46), 0.0, 0.84);
        float canopy_ao = mix(0.84, 0.90, smoothstep(14.0, 52.0, dist_m));
        far_col = mix(green_turf, straw_tint, straw_w_far);
        far_col *= thatch_ao * canopy_ao * clamp(1.0 + 0.10 * g_macro.x + 0.09 * g_swell.x + 0.10 * dir_stroke + 0.09 * g_tuft.x + 0.07 * g_blade.x, 0.72, 1.18);

        // Toksvig / microflake normal-variance roughness aggregation: sub-pixel vertical blades
        // increase effective GGX roughness monotonically with distance toward ultra-matte velvet turf.
        float canopy_toksvig = smoothstep(10.0, 55.0, dist_m);
        float canopy_px = smoothstep(0.008, 0.055, px_m);
        float agg_var = clamp(0.65 * canopy_toksvig + 0.35 * canopy_px, 0.0, 1.0);
        far_rough = clamp(mix(0.92, 0.87, h_c * 0.65) + 0.032 * straw_w_far + 0.048 * agg_var, 0.87, 0.96);
    }

    float canopy_far = smoothstep(10.0, 55.0, dist_m);
    out_col = mix(fg_col, far_col, far_turf);
    out_slope = mix(fg_slope * mix(1.0, 0.72, far_turf), far_slope, far_turf);
    out_rough = clamp(mix(fg_rough, far_rough, far_turf) + 0.022 * smoothstep(18.0, 68.0, dist_m), 0.86, 0.97);
    // Cavity-occluded aggregate turf Fresnel: dense vertical grass blades trap grazing reflections
    // inside the root canopy so sunlit hills never exhibit a glossy dielectric plastic highlight.
    out_f0 = vec3(mix(0.011, mix(0.011, 0.008, canopy_far) + 0.002 * h_turf_c, far_turf));
    out_f90 = vec3(mix(0.11, mix(0.12, 0.08, canopy_far), far_turf));
}

// Project analytical XY slope onto base_n, blend back to base_n on steep faces,
// and preserve the visible hemisphere on grazing silhouettes.
vec3 terr_apply_slope(vec3 base_n, vec3 face_n, vec3 v, vec2 slope_xy, float slope_fade, float max_slope)
{
    vec3 grad = vec3(slope_xy, 0.0);
    grad = (grad - base_n * dot(base_n, grad)) * slope_fade;
    float glen = length(grad);
    if (glen > max_slope)
        grad *= max_slope / glen;
    vec3 shaded = normalize(base_n - grad);
    if (dot(shaded, face_n) < 0.25)
        shaded = normalize(mix(face_n, shaded, 0.5));
    shaded = normalize(shaded + max(0.0, min(0.10, dot(face_n, v)) - dot(shaded, v)) * v);
    return shaded;
}

// quality: 2 = primary G-buffer (near 3-step macro POM + analytical cavity + Nyquist bands),
//          1 = secondary RT bounce (lightweight single-step height/cavity fallback),
//          0 = passthrough.
// blend_a: Halo's authored base.a blend mask (e.g. 1.0 = sand/dirt, 0.0 = grass on blended senv shaders; 1.0 on non-blended)
void terrain_pbr_eval(int quality, int biome, vec3 p, vec3 face_n, vec3 base_n, vec3 eye,
                      vec3 base_diffuse, float blend_a, float px,
                      out vec3 out_diffuse, out vec3 out_normal,
                      out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 bn = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    vec3 albedo = clamp(base_diffuse, 0.0, 1.0);
    float slope_fade = smoothstep(0.45, 0.72, fn.z);
    if (quality <= 0 || slope_fade <= 0.0)
    {
        out_diffuse = albedo;
        out_normal = bn;
        out_roughness = 0.88;
        out_f0 = vec3(0.022);
        out_f90 = vec3(0.42);
        return;
    }

    px = max(px, 1.0e-5);
    float px_m = px * TERR_WU_TO_M;
    vec3 to_eye = eye - p;
    float dist_wu = length(to_eye);
    float dist_m = dist_wu * TERR_WU_TO_M;
    vec3 v = to_eye * inversesqrt(max(dot(to_eye, to_eye), 1.0e-10));
    float a_clamped = clamp(blend_a, 0.0, 1.0);
    vec2 p_m = p.xy * TERR_WU_TO_M;

    // Lightweight single-step fallback for secondary RT bounces (wavefront / SER BSP hits)
    if (quality == 1)
    {
        vec3 b1 = terr_field2(p.xy, 8.0, px);
        vec3 b2 = terr_field2(TERR_SPIN * p.xy, 38.0, px);
        vec2 slope = b1.yz * 0.035 + (transpose(TERR_SPIN) * b2.yz) * 0.030;
        vec3 col = albedo * clamp(1.0 + 0.045 * b1.x + 0.035 * b2.x, 0.84, 1.18);
        float r = 0.86;
        vec3 f0 = vec3(0.022);
        vec3 f90 = vec3(0.42);

        if (biome == 0)
        {
            // BEACH: warm sunlit golden-ivory sand with macro dune coherence + coastal grass
            float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
            float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
            float luma = dot(col, TERR_LUM);
            vec3 sand_c = mix(col, vec3(luma), 0.08) * vec3(1.06, 1.03, 0.96);
            if (sand_w > 0.001)
            {
                vec2 d1_slope;
                float d1_crest, d1_cav, d1_tint;
                terr_beach_dunes(p_m, 0.55, px_m, dist_m, d1_slope, d1_crest, d1_cav, d1_tint);
                slope += d1_slope * sand_w;
                vec3 d1_hue = vec3(1.0 + 0.028 * d1_tint, 1.0 + 0.010 * d1_tint, 1.0 - 0.024 * d1_tint);
                sand_c *= d1_cav * (1.0 + 0.055 * d1_crest) * d1_hue;
            }
            vec3 grass_c = col * vec3(0.62, 1.00, 0.44);
            col = mix(grass_c, sand_c, sand_w);
            r = mix(0.92, 0.78, sand_w);
            f0 = vec3(mix(0.010, 0.025, sand_w));
            f90 = vec3(mix(0.10, 0.52, sand_w));
        }
        else if (biome == 1)
        {
            // DESERT: single-step macro height cavity + warm terracotta dirt / matte olive-straw turf
            float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
            float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
            float vein1, base1;
            float h1 = terr_desert_macro_h(p_m, 0.55, 0.35 * (1.0 - grass_w), vein1, base1);
            float cav1 = clamp(0.92 + 0.65 * (h1 - base1), 0.72, 1.06) * mix(1.0, 0.86, vein1);
            vec3 dirt_c = col * cav1;
            vec3 grass_c = col * mix(vec3(0.50, 0.68, 0.34), vec3(0.58, 1.04, 0.36), smoothstep(14.0, 38.0, dist_m));
            float border_straw1 = (1.0 - smoothstep(0.08, 0.50, grass_w)) * 0.54;
            grass_c = mix(grass_c, vec3(0.34, 0.22, 0.055), border_straw1);
            col = mix(dirt_c, grass_c, grass_w);
            r = mix(0.86, mix(0.91, 0.94, border_straw1), grass_w);
            f0 = vec3(mix(0.020, 0.010, grass_w));
            f90 = vec3(mix(0.36, 0.10, grass_w));
        }
        else if (biome == 2)
        {
            float moss_dom1 = smoothstep(0.015, 0.10, albedo.g - max(albedo.r, albedo.b) * 0.92);
            float moss_w1 = clamp(max(1.0 - a_clamped, moss_dom1), 0.0, 1.0);
            r = mix(0.80, 0.92, moss_w1);
            f0 = vec3(mix(0.026, 0.010, moss_w1));
            f90 = vec3(mix(0.46, 0.11, moss_w1));
        }
        else if (biome == 3)
        {
            r = 0.56;
            f0 = vec3(0.046);
            f90 = vec3(0.78);
        }
        else
        {
            r = 0.84;
            f0 = vec3(0.032);
            f90 = vec3(0.46);
        }

        out_diffuse = clamp(mix(albedo, col, slope_fade), 0.0, 1.0);
        out_normal = terr_apply_slope(bn, fn, v, slope, slope_fade, 0.42);
        out_roughness = r;
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    // ---- Full primary G-buffer path (quality >= 2) ----
    // Strict near-ground POM gate (dist_m < 14.0 && px_m < 0.018): 0 loop iterations beyond 14m!
    float ndv = dot(v, fn);
    float view_fade = smoothstep(0.10, 0.34, ndv);
    float near_pom = (1.0 - smoothstep(9.0, 14.0, dist_m)) * (1.0 - smoothstep(0.010, 0.018, px_m))
                   * slope_fade * view_fade;
    vec2 pom_ray_m = -(v.xy / max(max(v.z, ndv), 0.30));
    float pom_rlen = length(pom_ray_m);
    if (pom_rlen > 2.4)
        pom_ray_m *= (2.4 / pom_rlen);

    vec3 res_col = albedo;
    vec2 res_slope = vec2(0.0);
    float res_rough = 0.86;
    vec3 res_f0 = vec3(0.022);
    vec3 res_f90 = vec3(0.42);
    float max_slope = 0.48;

    if (biome == 0)
    {
        // =========================================================================
        // BIOME 0 — BEACH SAND (b30 Silent Cartographer)
        // Sculpted 3D eye-level coastal sand over real Layer-1 geometric dunes:
        // - Adaptive 6..12-step Steep POM + secant + midpoint refinement (0..22m,
        //   fading smoothly 14..22m) gated by angle-compensated px_rip_m so grazing
        //   eye-level views get real crest-over-trough occlusion!
        // - 4-step analytical soft horizon micro-self-shadowing (0.45..1.0) with warm
        //   golden-ochre bounced sand fill in ripple troughs (NEVER muddy grey!)
        // - Sunlit wind-crest quartz sand grain glints + physical 33 deg repose slope
        // - Seamless handoff to analytical 1.9m swells & 7.4m macro berms (22..120m+)
        // - Preserves lt2_pt_water_under.comp live wet shoreline cleanly.
        // =========================================================================
        float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
        float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
        float grass_w = 1.0 - sand_w;
        max_slope = 0.48;

        vec3 sand_col = albedo;
        vec2 sand_slope = vec2(0.0);
        float sand_rough = 0.80;
        vec3 sand_f0 = vec3(0.024);
        vec3 sand_f90 = vec3(0.52);
        float h_cavity = 0.95;

        if (sand_w > 0.001)
        {
            vec2 t_m0 = vec2(dot(p_m, vec2(0.82, -0.572)), dot(p_m, vec2(0.572, 0.82)));
            float loose = smoothstep(-0.60, 0.62,
                terr_val2(t_m0 * 1.15) + 0.58 * terr_val2(t_m0 * vec2(1.45, 2.75)) + 0.34 * terr_val2(p_m * 4.2));

            // Angle-compensated ripple footprint resists grazing-angle washout out to ~22-26m
            float px_rip_m = mix(px_m, dist_m * 0.0018, 0.55);

            // Eye-level grazing-safe Steep POM (0..22m, smooth fade 14..22m -> 0 steps beyond 22m!)
            // Dialed to gentle wind-formed coastal sand relief (~2.4cm max) without corduroy ribs.
            const float POM_DEPTH_BEACH_M = 0.024;
            float beach_view_fade = smoothstep(0.035, 0.14, ndv);
            float beach_pom_fade = (1.0 - smoothstep(14.0, 22.0, dist_m))
                                 * (1.0 - smoothstep(0.055, 0.118, px_rip_m))
                                 * slope_fade * beach_view_fade
                                 * smoothstep(0.02, 0.25, sand_w);
            vec2 p_pom_m = p_m;
            if (beach_pom_fade > 0.001)
            {
                vec2 beach_pom_ray_m = -(v.xy / max(max(v.z, ndv), 0.16));
                float brlen = length(beach_pom_ray_m);
                if (brlen > 4.2)
                    beach_pom_ray_m *= (4.2 / brlen);

                // Adaptive 6..12 step budget: 10..12 steps at near grazing angles, tapering cleanly with distance
                int pom_steps = int(mix(6.0, 12.0, clamp(beach_pom_fade * (1.15 - ndv), 0.0, 1.0)) + 0.5);
                float inv_steps = 1.0 / float(pom_steps);
                vec2 step_m = beach_pom_ray_m * (POM_DEPTH_BEACH_M * beach_pom_fade * inv_steps);

                float dc, db;
                float prev_l = 1.0, cur_l = 1.0;
                float prev_h = terr_beach_macro_h(p_pom_m, loose, px_rip_m, dc, db);
                float cur_h = prev_h;
                vec2 prev_p = p_pom_m, cur_p = p_pom_m;
                for (int s = 0; s < 12; s++)
                {
                    if (s >= pom_steps || cur_h >= cur_l)
                        break;
                    prev_l = cur_l;
                    prev_h = cur_h;
                    prev_p = cur_p;
                    cur_l -= inv_steps;
                    cur_p += step_m;
                    cur_h = terr_beach_macro_h(cur_p, loose, px_rip_m, dc, db);
                }
                // Linear secant + 1-step midpoint refinement for razor-sharp 4K ripple crest silhouettes
                float before = max(prev_l - prev_h, 0.0);
                float after  = max(cur_h - cur_l, 0.0);
                float denom  = before + after;
                float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
                vec2 p_sec = mix(prev_p, cur_p, wt);
                float l_sec = mix(prev_l, cur_l, wt);
                float h_sec = terr_beach_macro_h(p_sec, loose, px_rip_m, dc, db);
                if (h_sec > l_sec)
                {
                    float d2 = before + (h_sec - l_sec);
                    wt = d2 > 1.0e-5 ? clamp(wt * (before / d2), 0.0, 1.0) : wt;
                }
                else
                {
                    float b2 = l_sec - h_sec;
                    float d2 = b2 + after;
                    wt = d2 > 1.0e-5 ? clamp(mix(wt, 1.0, b2 / d2), 0.0, 1.0) : wt;
                }
                p_pom_m = mix(prev_p, cur_p, wt);
            }

            float crest_c = 0.5;
            float h_base = 0.50;
            float h_c = 0.50;
            float micro_shadow = 1.0;
            if (px_rip_m < 0.135)
            {
                h_c = terr_beach_height(p_pom_m, loose, px_m, px_rip_m, crest_c, h_base);

                // Soft 2-tap directional slope across gentle wind ripples & secondary undulations
                float eps_m = clamp(px_rip_m * 0.65, 0.005, 0.038);
                float dc0, db0;
                float h_px = terr_beach_height(p_pom_m + TERR_DIR0 * eps_m, loose, px_m, px_rip_m, dc0, db0);
                float h_py = terr_beach_height(p_pom_m + TERR_DIR1 * eps_m, loose, px_m, px_rip_m, dc0, db0);
                vec2 dh_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_BEACH_M / eps_m);
                float rip_fd_fade = 1.0 - smoothstep(0.105, 0.135, px_rip_m);
                sand_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * (0.95 * rip_fd_fade);

                // 4-step soft horizon contact micro-self-shadowing across neighboring ripple crests (0..22m):
                // Lifted ambient bounce floor (0.78..1.0) preserves sunlit golden warmth with zero dark shadow grooves.
                float micro_sh_fade = (1.0 - smoothstep(12.0, 22.0, dist_m))
                                    * (1.0 - smoothstep(0.055, 0.118, px_rip_m))
                                    * slope_fade * smoothstep(0.02, 0.25, sand_w);
                if (micro_sh_fade > 0.001)
                {
                    const vec2 L_RAKE = vec2(0.72, 0.69);
                    const float DH_PER_M = 0.32 / POM_DEPTH_BEACH_M;
                    float sh_h0 = terr_beach_macro_h(p_pom_m + L_RAKE * 0.024, loose, px_rip_m, dc0, db0) - (h_c + 0.024 * DH_PER_M);
                    float sh_h1 = terr_beach_macro_h(p_pom_m + L_RAKE * 0.052, loose, px_rip_m, dc0, db0) - (h_c + 0.052 * DH_PER_M);
                    float sh_h2 = terr_beach_macro_h(p_pom_m + L_RAKE * 0.090, loose, px_rip_m, dc0, db0) - (h_c + 0.090 * DH_PER_M);
                    float sh_h3 = terr_beach_macro_h(p_pom_m + L_RAKE * 0.135, loose, px_rip_m, dc0, db0) - (h_c + 0.135 * DH_PER_M);
                    float sh_occ = max(max(sh_h0 * 2.8, sh_h1 * 2.2), max(sh_h2 * 1.7, sh_h3 * 1.3));
                    micro_shadow = clamp(1.0 - clamp(sh_occ, 0.0, 1.0) * 0.22 * micro_sh_fade, 0.78, 1.0);
                }
            }

            // Multi-octave mid-scale wind swells (~1.9m) & macro beach berms (~7.4m) out to 120m+
            vec2 dune_slope;
            float dune_crest, dune_cavity, dune_tint;
            terr_beach_dunes(p_pom_m, loose, px_m, dist_m, dune_slope, dune_crest, dune_cavity, dune_tint);
            sand_slope += dune_slope;

            // Gentle analytical wind-trough depression cavity (near ripples + mid/macro dune troughs)
            h_cavity = clamp(clamp(0.96 + 0.26 * (h_c - h_base), 0.88, 1.05) * dune_cavity, 0.86, 1.08);
            crest_c = clamp(crest_c + 0.12 * dune_crest, 0.0, 1.0);

            // Astra strata/surface.glsl:197-243 — 5 Nyquist-bandlimited mineral sand grain bands
            // (fades strictly by pixel footprint px * rate, so beach stays tactile & granular across the whole shore!).
            vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
            vec2 rq_b = TERR_SPIN * p_pom_wu;
            vec3 b_bank  = terr_field2_cubic(rq_b, 36.0, px);
            vec3 b_grain = terr_field2_cubic(p_pom_wu, 115.0, px);
            vec3 b_grit  = terr_field2_cubic(rq_b, 296.0, px);
            vec3 b_dust  = terr_field2_cubic(p_pom_wu, 759.0, px);
            vec3 b_fine  = terr_field2_cubic(rq_b, 1630.0, px);

            // Multi-scale mineral grain normal relief (silky fine coastal sand under raking light)
            float gran_amp = mix(0.42, 0.68, loose);
            sand_slope += (transpose(TERR_SPIN) * (b_bank.yz * 0.034 + b_grit.yz * 0.056 + b_fine.yz * 0.044)
                        + b_grain.yz * 0.052 + b_dust.yz * 0.050) * gran_amp;

            // Wind-sorted mineral streaks, quartz mica crystal sparkle, & dark basalt flecks
            float stream_v = terr_field2_cubic(rq_b * vec2(0.37, 1.0), 24.0, px).x;
            float streak = smoothstep(0.18, 0.76, stream_v + 0.44 * b_bank.x + 0.21 * b_grit.x);
            float mica = smoothstep(0.46, 0.92, 0.55 * b_dust.x + 0.62 * b_fine.x + 0.48 * b_grit.x);
            float basalt = smoothstep(0.38, 0.86, -0.64 * b_grit.x - 0.42 * b_dust.x - 0.36 * b_fine.x) * (0.24 + 0.64 * streak);

            // Subtle fine sunlit quartz grain glints on crests (strictly bandlimited, zero noise/fireflies)
            float crest_sun = smoothstep(0.50, 0.88, crest_c) * smoothstep(0.80, 0.98, micro_shadow);
            float quartz_glint = mica * crest_sun * (1.0 - smoothstep(5.0, 16.0, dist_m));

            // Procedural embedded beach pebbles & scalloped shell chips (strata/surface.glsl:70-89)
            float chip_cov = sand_w * (0.04 + 0.24 * pow(1.0 - loose, 2.0));
            vec2 cs_big, cs_mid, cs_sm;
            vec4 ch_big = terr_beach_chips(p_pom_wu, 12.0, chip_cov * 0.65, px, 7, cs_big);
            vec4 ch_mid = terr_beach_chips(rq_b, 30.0, chip_cov + 0.045 * sand_w, px, 25, cs_mid);
            vec4 ch_sm  = terr_beach_chips(transpose(TERR_SPIN) * p_pom_wu, 76.0, chip_cov + 0.085 * sand_w, px, 37, cs_sm);
            vec4 ch_win = ch_big;
            vec2 ch_slp = cs_big;
            if (ch_mid.x > ch_win.x) { ch_win = ch_mid; ch_slp = transpose(TERR_SPIN) * cs_mid; }
            if (ch_sm.x  > ch_win.x) { ch_win = ch_sm;  ch_slp = TERR_SPIN * cs_sm; }
            float ch_rim = max(max(ch_big.z, ch_mid.z), ch_sm.z);
            sand_slope = mix(sand_slope, sand_slope * 0.35 + ch_slp, ch_win.w);

            // Neutralized sunlit coastal mineral sand albedo (gently compresses 2001 low-res sand blotches
            // while preserving b30's macro coastal hue so natural coastal sand stays clean & photographic).
            float luma = dot(albedo, TERR_LUM);
            float luma_comp = clamp(pow(0.30 / max(luma, 0.025), 0.28), 0.82, 1.24);
            sand_col = mix(albedo, vec3(luma), 0.22 * sand_w) * mix(1.0, luma_comp, 0.55 * sand_w) * vec3(1.03, 1.005, 0.955);
            float scatter = 0.095 * b_grain.x + 0.165 * b_grit.x + 0.195 * b_dust.x + 0.21 * b_fine.x;
            float broad_tint = clamp(0.055 * b_bank.x + 0.042 * terr_val2(p_pom_wu * 8.4) + 0.028 * b_grain.x, -0.12, 0.12);
            float grains_mod = clamp(1.0 + 0.72 * broad_tint + (0.55 + 0.14 * loose) * scatter, 0.62, 1.42);
            float crest_lift = mix(0.96, 1.05, crest_c);
            vec3 dune_hue = vec3(1.0 + 0.026 * dune_tint, 1.0 + 0.008 * dune_tint, 1.0 - 0.022 * dune_tint);
            // Soft warm-sand ambient bounce inside ripple troughs (zero dark shadow grooves)
            vec3 trough_shadow_tint = mix(vec3(0.84, 0.80, 0.74), vec3(1.0), (micro_shadow - 0.78) * (1.0 / 0.22));
            sand_col *= grains_mod * crest_lift * h_cavity * dune_hue * trough_shadow_tint;
            sand_col *= 1.0 + sand_w * (0.16 * mica - 0.26 * basalt - 0.055 * streak);
            sand_col *= mix(vec3(1.0), vec3(1.035, 1.012, 0.965), sand_w * loose);
            sand_col += vec3(0.032, 0.028, 0.020) * quartz_glint;

            // Embedded dark/tan rounded beach pebbles & pale pearlescent shell fragments
            if (ch_win.w > 0.001)
            {
                vec3 mineral = mix(vec3(0.30, 0.32, 0.36), vec3(0.84, 0.79, 0.76), ch_win.y);
                if (ch_win.y > 0.73)
                    mineral = mix(vec3(1.22, 1.14, 1.04), vec3(1.68, 1.68, 1.72), ch_win.y);
                sand_col = mix(sand_col, sand_col * mineral, ch_win.w);
            }
            sand_col *= (1.0 - 0.10 * ch_rim);

            // Natural silky coastal sand roughness with gentle sunlit quartz shimmer
            sand_rough = clamp(0.84 + 0.045 * loose - 0.025 * crest_sun - 0.020 * dune_crest
                             - 0.14 * ch_win.w + 0.02 * b_grit.x - 0.22 * mica - 0.15 * quartz_glint
                             + 0.04 * (1.0 - micro_shadow), 0.34, 0.94);
            sand_f0 = vec3(0.018 + 0.014 * ch_win.w + 0.026 * mica + 0.034 * quartz_glint);
            sand_f90 = vec3(0.46 + 0.12 * mica + 0.12 * crest_sun + 0.08 * ch_win.w);
        }

        // Inland grassy banks: seamless foreground root-thatch + mid/far coastal turf
        vec3 grass_col = sand_col;
        vec2 grass_slope = sand_slope;
        float grass_rough = sand_rough;
        vec3 grass_f0 = sand_f0;
        vec3 grass_f90 = sand_f90;
        if (grass_w > 0.001)
        {
            terr_eval_grass_carpet(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, grass_w, h_cavity, 0,
                grass_col, grass_slope, grass_rough, grass_f0, grass_f90);
        }

        res_col = mix(grass_col, sand_col, sand_w);
        res_slope = mix(grass_slope, sand_slope, sand_w);
        res_rough = mix(grass_rough, sand_rough, sand_w);
        res_f0 = mix(grass_f0, sand_f0, sand_w);
        res_f90 = mix(grass_f90, sand_f90, sand_w);
    }
    else if (biome == 1)
    {
        // =========================================================================
        // BIOME 1 — DESERT DIRT + GRASS HILLS (Blood Gulch, a50, ratrace)
        // Matches earth6dirt-0-0.webp & dust/land.py:42-69:
        // - Soft warm wind-swept & runoff-eroded granular terracotta-ochre soil
        // - Near-only 3-step macro POM + linear secant (< 14m)
        // - 2-tap directional slope + analytical curvature/depression cavity
        // - Subtle patchy hairline hardpan fissures ONLY in isolated dry-clay pockets (~10-15%)
        // - Matte dusty finish (roughness 0.78..0.92, zero plastic sheen)
        // - Lush olive-emerald + golden-straw meadow hills
        // =========================================================================
        float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
        float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
        float dirt_w = 1.0 - grass_w;
        max_slope = 0.58;

        vec2 pl_m = TERR_LAND_ROT * p_m;
        vec3 dirt_col = albedo;
        vec2 dirt_slope = vec2(0.0);
        float dirt_rough = 0.86;
        vec3 dirt_f0 = vec3(0.020);
        vec3 dirt_f90 = vec3(0.36);
        float h_cavity = 0.92;

        if (dirt_w > 0.001)
        {
            // Precompute low-frequency land.py soil state once at p_m (varies over 0.4m-2.5m)
            float loose = clamp(0.55 + 0.82 * terr_val2(pl_m * 1.12)
                              + 0.43 * terr_val2(pl_m * 3.28)
                              + 0.25 * terr_val2(pl_m * 7.55), 0.03, 1.0);
            float packed0 = clamp(0.48 + 0.68 * terr_val2(pl_m * vec2(1.57, 1.10))
                                + 0.30 * terr_val2(pl_m * 4.59)
                                - 0.48 * (loose - 0.5), 0.0, 1.0) * dirt_w;
            float packed = clamp(0.74 * packed0 + 0.19 * terr_val2(pl_m * 9.19)
                               + 0.12 * terr_val2(pl_m * 22.64), 0.0, 0.83) * dirt_w;
            float sand = 1.0 - packed;
            float mineral = terr_val2(pl_m * vec2(2.03, 0.75))
                          + 0.44 * terr_val2(pl_m * vec2(8.86, 4.78));

            // Gate hairline clay fissures strictly to near bare dirt (and packed0 > 0.66 inside terr_clay_crack)
            float crack_w = (1.0 - smoothstep(6.0, 12.0, dist_m))
                          * (1.0 - smoothstep(0.005, 0.015, px_m))
                          * smoothstep(0.15, 0.45, dirt_w);

            // Near-ground 3-step macro POM + 1 linear secant interpolation (4 cheap macro evals total)
            const float POM_DEPTH_DESERT_M = 0.032;
            float pom_fade = near_pom * smoothstep(0.05, 0.35, dirt_w);
            vec2 p_pom_m = p_m;
            if (pom_fade > 0.001)
            {
                const float INV_STEPS = 1.0 / 3.0;
                vec2 step_m = pom_ray_m * (POM_DEPTH_DESERT_M * pom_fade * INV_STEPS);
                float dv, db;
                float prev_l = 1.0, cur_l = 1.0;
                float prev_h = terr_desert_macro_h(p_pom_m, loose, packed, dv, db);
                float cur_h = prev_h;
                vec2 prev_p = p_pom_m, cur_p = p_pom_m;
                for (int s = 0; s < 3; s++)
                {
                    if (cur_h >= cur_l)
                        break;
                    prev_l = cur_l;
                    prev_h = cur_h;
                    prev_p = cur_p;
                    cur_l -= INV_STEPS;
                    cur_p += step_m;
                    cur_h = terr_desert_macro_h(cur_p, loose, packed, dv, db);
                }
                float before = prev_l - prev_h;
                float after = cur_h - cur_l;
                float denom = before + after;
                float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
                p_pom_m = mix(prev_p, cur_p, wt);
            }

            float vein_c, crack_c, gravel_c, h_base;
            float h_c = terr_desert_height(p_pom_m, loose, packed0, packed, px_m, crack_w,
                                           vein_c, crack_c, gravel_c, h_base);

            // Fast 2-tap directional slope across sculpted land.py heightfield
            float eps_m = clamp(px_m * 0.70, 0.0045, 0.050);
            float dv0, dc0, dg0, db0;
            float h_px = terr_desert_height(p_pom_m + TERR_DIR0 * eps_m, loose, packed0, packed, px_m, crack_w,
                                            dv0, dc0, dg0, db0);
            float h_py = terr_desert_height(p_pom_m + TERR_DIR1 * eps_m, loose, packed0, packed, px_m, crack_w,
                                            dv0, dc0, dg0, db0);
            vec2 dh_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_DESERT_M / eps_m);
            vec2 bed_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.25;

            // Cheap analytical curvature/depression cavity directly from (h_c - h_base) — zero extra taps!
            h_cavity = clamp(0.92 + 0.65 * (h_c - h_base), 0.72, 1.06);

            // Nyquist-bandlimited analytical silt & granular dust bands (dust/earth.comp)
            vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
            vec2 q = p_pom_wu + vec2(0.44, -0.68) * p.z;
            vec2 rq = TERR_SPIN * q;

            vec3 fa = terr_field2_cubic(q, 38.0, px);
            vec3 fb = terr_field2_cubic(rq, 117.0, px);
            vec3 fc = terr_field2_cubic(q, 310.0, px);
            vec3 fd = terr_field2_cubic(rq, 767.0, px);
            vec3 fe = terr_field2_cubic(q, 1660.0, px); // early-outs past ~3.5m -> 0.00 ms on >92% of screen

            float mixDust = smoothstep(-0.36, 0.50, terr_val2(q * 4.9) + 0.34 * fa.x);
            float amp = mix(0.66, 0.78 + 0.22 * mixDust, sand);

            dirt_slope = bed_slope
                       + (0.064 * fa.yz
                        + 0.082 * (transpose(TERR_SPIN) * fb.yz)
                        + 0.105 * fc.yz
                        + 0.115 * (transpose(TERR_SPIN) * fd.yz)
                        + 0.120 * fe.yz) * amp;

            vec4 grit = terr_grains2(rq, 194.0, px);
            vec4 dust_g = terr_grains2(q, 509.0, px); // early-outs past ~3.5m
            float granules = 0.50 + 0.38 * sand + 0.15 * loose;
            dirt_slope -= granules * ((transpose(TERR_SPIN) * grit.xy) * 0.44 + dust_g.xy * 0.36);

            // Rich warm dusty terracotta-ochre Blood Gulch tone (matching earth6dirt-0-0.webp)
            float fine = 0.082 * fa.x + 0.125 * fb.x + 0.180 * fc.x + 0.195 * fd.x + 0.215 * fe.x;
            float tone = clamp(1.0 + amp * fine * 0.88 + granules * (grit.z + dust_g.z) * 0.72, 0.48, 1.52);
            float clump = smoothstep(0.09, 0.72, 0.55 * fb.x + 0.20 * fd.x + 0.61 * fc.x);
            float silt = smoothstep(-0.69, 0.80, mineral + 0.24 * fa.x);
            float coarse_raw = fc.x + 0.34 * fb.x + 0.23 * fd.x;
            float coarse = smoothstep(0.12, 0.81, abs(coarse_raw)) * (1.0 - 0.34 * packed);

            float crest_w = smoothstep(0.46, 0.80, h_c) * sand;
            dirt_col = albedo * tone;
            dirt_col *= 1.0 + 0.18 * (clump - 0.33);
            dirt_col *= 1.0 + coarse * sign(coarse_raw) * 0.34;
            // Soft sunlit terracotta-ochre crests & loose dust vs compacted pockets
            dirt_col *= mix(vec3(0.94, 0.93, 0.89), vec3(1.04, 1.02, 0.98), sand);
            dirt_col *= mix(vec3(1.0), vec3(1.10, 1.04, 0.96), crest_w * 0.65);
            dirt_col *= mix(vec3(1.02, 0.96, 0.90), vec3(0.95, 0.99, 1.02), silt * 0.48);
            // Eroded hollows (analytical cavity), soft dendritic runoff veins, subtle hairline clay cracks
            dirt_col *= h_cavity * mix(1.0, 0.86, vein_c) * mix(1.0, 0.84, crack_c);
            // Subtle scattered pale sandstone/quartz grit flecks & embedded gravel
            float quartz_fleck = clamp((grit.w + 0.65 * dust_g.w) * granules * 0.78 + max(0.0, gravel_c) * 0.45, 0.0, 1.0);
            dirt_col += vec3(0.052, 0.036, 0.019) * quartz_fleck * (0.50 + 0.50 * h_cavity);

            // Matte dusty terracotta-ochre finish (roughness 0.78..0.92, zero plastic sheen)
            dirt_rough = clamp(mix(0.89, 0.81, packed) + 0.028 * fc.x - 0.04 * quartz_fleck + 0.02 * crack_c,
                               0.78, 0.92);
            dirt_f0 = vec3(mix(0.018, 0.023, packed) + 0.005 * quartz_fleck);
            dirt_f90 = vec3(mix(0.32, 0.40, packed));
        }

        // Seamless Grass-Transition: rich deep earthy olive under foreground 3D grass (0-18m)
        // blending smoothly into warm olive-emerald + golden-straw meadow hills
        vec3 grass_col = dirt_col;
        vec2 grass_slope = dirt_slope;
        float grass_rough = dirt_rough;
        vec3 grass_f0 = dirt_f0;
        vec3 grass_f90 = dirt_f90;
        if (grass_w > 0.001)
        {
            terr_eval_grass_carpet(p_m, pl_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, grass_w, h_cavity, 1,
                grass_col, grass_slope, grass_rough, grass_f0, grass_f90);
        }

        res_col = mix(grass_col, dirt_col, dirt_w);
        res_slope = mix(grass_slope, dirt_slope, dirt_w);
        res_rough = mix(grass_rough, dirt_rough, dirt_w);
        res_f0 = mix(grass_f0, dirt_f0, dirt_w);
        res_f90 = mix(grass_f90, dirt_f90, dirt_w);
    }
    else if (biome == 2)
    {
        // =========================================================================
        // BIOME 2 — FOREST / MUD / MOSS (a30, c10, beavercreek)
        // Near 3-step POM + 2-tap directional slope + analytical depression cavity
        // =========================================================================
        float moss_dom = smoothstep(0.015, 0.10, albedo.g - max(albedo.r, albedo.b) * 0.92);
        float moss_w = clamp(max(1.0 - a_clamped, moss_dom), 0.0, 1.0);
        max_slope = 0.52;
        vec3 soil_col = albedo;
        vec2 soil_slope = vec2(0.0);
        float soil_rough = 0.80;
        vec3 soil_f0 = vec3(0.028);
        vec3 soil_f90 = vec3(0.52);
        float h_cavity = 0.92;

        if (moss_w < 0.999)
        {
            float damp = smoothstep(-0.15, 0.65, terr_val2(p_m * 1.05) + 0.35 * terr_val2(p_m * 4.2)) * (1.0 - 0.35 * moss_w);

            const float POM_DEPTH_FOREST_M = 0.026;
            float pom_fade = near_pom * (1.0 - 0.60 * moss_w);
            vec2 p_pom_m = p_m;
            float h_base;
            float h_c = terr_forest_height(p_pom_m, damp, px_m, h_base);
            if (pom_fade > 0.001)
            {
                const float INV_STEPS = 1.0 / 3.0;
                vec2 step_m = pom_ray_m * (POM_DEPTH_FOREST_M * pom_fade * INV_STEPS);
                float prev_l = 1.0, cur_l = 1.0;
                float prev_h = h_c, cur_h = h_c;
                vec2 prev_p = p_pom_m, cur_p = p_pom_m;
                for (int s = 0; s < 3; s++)
                {
                    if (cur_h >= cur_l)
                        break;
                    prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                    cur_l -= INV_STEPS; cur_p += step_m;
                    float db;
                    cur_h = terr_forest_height(cur_p, damp, px_m, db);
                }
                float denom = (prev_l - prev_h) + (cur_h - cur_l);
                float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
                p_pom_m = mix(prev_p, cur_p, wt);
                h_c = terr_forest_height(p_pom_m, damp, px_m, h_base);
            }

            float eps_m = clamp(px_m * 0.70, 0.005, 0.050);
            float db0;
            float h_px = terr_forest_height(p_pom_m + TERR_DIR0 * eps_m, damp, px_m, db0);
            float h_py = terr_forest_height(p_pom_m + TERR_DIR1 * eps_m, damp, px_m, db0);
            vec2 dh_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_FOREST_M / eps_m);

            h_cavity = clamp(0.92 + 0.60 * (h_c - h_base), 0.72, 1.06);

            vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
            vec2 qr = TERR_SPIN * p_pom_wu;
            vec3 f1 = terr_field2(p_pom_wu, 24.0, px);
            vec3 f2 = terr_field2(qr, 85.0, px);
            vec3 f3 = terr_field2(p_pom_wu, 240.0, px);

            soil_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.15
                       + (f1.yz * 0.026 + (transpose(TERR_SPIN) * f2.yz) * 0.034 + f3.yz * 0.034)
                       * mix(1.0, 0.72, damp);

            float grain = clamp(1.0 + 0.05 * f1.x + 0.06 * f2.x + 0.05 * f3.x, 0.85, 1.16);
            soil_col = albedo * grain * mix(vec3(1.0), vec3(0.84, 0.85, 0.82), damp * 0.55) * h_cavity;
            soil_rough = clamp(mix(0.84, 0.62, damp) + 0.04 * f2.x, 0.60, 0.88);
            soil_f0 = vec3(mix(0.026, 0.038, damp));
            soil_f90 = vec3(mix(0.48, 0.68, damp));
        }

        vec3 moss_col = soil_col;
        vec2 moss_slope = soil_slope;
        float moss_rough = soil_rough;
        vec3 moss_f0 = soil_f0;
        vec3 moss_f90 = soil_f90;
        if (moss_w > 0.001)
        {
            terr_eval_grass_carpet(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, moss_w, h_cavity, 2,
                moss_col, moss_slope, moss_rough, moss_f0, moss_f90);
        }

        res_col = mix(soil_col, moss_col, moss_w);
        res_slope = mix(soil_slope, moss_slope, moss_w);
        res_rough = mix(soil_rough, moss_rough, moss_w);
        res_f0 = mix(soil_f0, moss_f0, moss_w);
        res_f90 = mix(soil_f90, moss_f90, moss_w);
    }
    else if (biome == 3)
    {
        // =========================================================================
        // BIOME 3 — SNOW (b40, c40, sidewinder)
        // Near 3-step POM + 2-tap directional slope + soft sky-blue trough scattering
        // =========================================================================
        max_slope = 0.50;
        const float POM_DEPTH_SNOW_M = 0.030;
        float pom_fade = near_pom;
        vec2 p_pom_m = p_m;
        float h_base;
        float h_c = terr_snow_height(p_pom_m, px_m, h_base);
        if (pom_fade > 0.001)
        {
            const float INV_STEPS = 1.0 / 3.0;
            vec2 step_m = pom_ray_m * (POM_DEPTH_SNOW_M * pom_fade * INV_STEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 3; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                cur_l -= INV_STEPS; cur_p += step_m;
                float db;
                cur_h = terr_snow_height(cur_p, px_m, db);
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            p_pom_m = mix(prev_p, cur_p, wt);
            h_c = terr_snow_height(p_pom_m, px_m, h_base);
        }

        float eps_m = clamp(px_m * 0.75, 0.008, 0.080);
        float db0;
        float h_px = terr_snow_height(p_pom_m + TERR_DIR0 * eps_m, px_m, db0);
        float h_py = terr_snow_height(p_pom_m + TERR_DIR1 * eps_m, px_m, db0);
        vec2 dh_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_SNOW_M / eps_m);
        vec2 slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.15;

        // Soft analytical trough tint (snow scatters sky-blue in sastrugi depressions)
        float trough = clamp((h_base - h_c) * 2.2, 0.0, 0.60);
        vec3 snow_cav = mix(vec3(1.0), vec3(0.86, 0.91, 0.99), trough);

        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 t = vec2(dot(p_pom_wu, vec2(0.866, -0.5)), dot(p_pom_wu, vec2(0.5, 0.866)));
        vec3 f_drift = terr_field2_vec(t, vec2(1.4, 2.8), px);
        vec3 f_crust = terr_field2(p_pom_wu, 42.0, px);
        vec3 f_powd  = terr_field2(TERR_SPIN * p_pom_wu, 155.0, px);

        float ice_hue = smoothstep(0.02, 0.12, albedo.b - albedo.r * 1.02);
        float packed = clamp(smoothstep(-0.20, 0.62, f_drift.x) + 0.55 * ice_hue, 0.0, 1.0);
        slope += (f_crust.yz * 0.032 + (transpose(TERR_SPIN) * f_powd.yz) * 0.042)
               * mix(1.0, 0.42, packed);

        // Nyquist-bandlimited ice-crystal micro-glints (close-range only, zero fireflies)
        float glint_aa = (1.0 - smoothstep(1.5, 4.5, dist_m)) * (1.0 - smoothstep(0.0010, 0.0038, px));
        float glint = 0.0;
        if (glint_aa > 0.001)
        {
            vec3 f_ice = terr_field2(TERR_SPIN * p_pom_wu, 720.0, px);
            glint = smoothstep(0.52, 0.92, 0.50 * f_powd.x + 0.72 * f_ice.x) * glint_aa;
        }

        float snow_mod = clamp(1.0 + 0.042 * f_drift.x + 0.040 * f_crust.x + 0.042 * f_powd.x, 0.86, 1.15);
        vec3 snow_col = albedo * snow_mod * snow_cav;
        snow_col *= mix(vec3(1.01, 1.01, 1.02), vec3(0.95, 0.98, 1.04), packed * 0.55);
        snow_col += vec3(0.045, 0.055, 0.070) * glint;

#ifdef LT2_COMMON_GLSL
        // Persistent GPU Snow Tracks, Warthog Tire Ruts, Scorpion Treads & Blast Craters
        // (strictly guarded by LT2_COMMON_GLSL so material_draw.frag never touches lt2_float[]).
        if (quality >= 1)
        {
            float trk_depth, trk_rim, trk_sheen;
            vec2 trk_grad;
            if (lt2_surface_sim_snow(p.xy, trk_depth, trk_rim, trk_sheen, trk_grad))
            {
                float trk_fade = 1.0 - smoothstep(14.0, 22.0, dist_m * TERR_M_TO_WU);
                float d_eff = clamp(trk_depth * trk_fade, 0.0, 1.0);
                float r_eff = clamp(trk_rim * trk_fade, 0.0, 1.0);
                float s_eff = clamp(trk_sheen * trk_fade, 0.0, 1.0);

                // Darkened cool-blue compacted snow trough shadow AO (0.68..0.82)
                snow_col *= mix(vec3(1.0), vec3(0.68, 0.74, 0.84), d_eff);
                // Brightened pushed-up powder rim ridge around track perimeter
                snow_col *= mix(1.0, 1.09, r_eff * (1.0 - 0.65 * d_eff));
                // Packed-snow specular glisten inside compressed track trough
                packed = clamp(packed + 0.52 * s_eff, 0.0, 1.0);
                // Crisp track-wall & rim normal perturbation (flattening sastrugi inside trough)
                slope = mix(slope, slope * 0.45, d_eff * 0.75) + trk_grad * (0.48 * trk_fade);
                max_slope = max(max_slope, 0.72);
            }
        }
#endif

        res_col = snow_col;
        res_slope = slope;
        res_rough = clamp(mix(0.80, 0.38, packed) + 0.04 * f_powd.x - 0.14 * glint, 0.36, 0.82);
        res_f0 = vec3(clamp(mix(0.035, 0.058, packed) + 0.030 * glint, 0.035, 0.088));
        res_f90 = vec3(clamp(mix(0.72, 0.86, packed) + 0.04 * glint, 0.72, 0.90));
    }
    else
    {
        // =========================================================================
        // BIOME 4 — VOLCANIC (d20): Near 3-step POM + 2-tap slope + analytical cavity
        // =========================================================================
        max_slope = 0.54;
        const float POM_DEPTH_VOLC_M = 0.028;
        float pom_fade = near_pom;
        vec2 p_pom_m = p_m;
        float pit_c, h_base;
        float h_c = terr_volcanic_height(p_pom_m, px_m, pit_c, h_base);
        if (pom_fade > 0.001)
        {
            const float INV_STEPS = 1.0 / 3.0;
            vec2 step_m = pom_ray_m * (POM_DEPTH_VOLC_M * pom_fade * INV_STEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 3; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                cur_l -= INV_STEPS; cur_p += step_m;
                float dp, db;
                cur_h = terr_volcanic_height(cur_p, px_m, dp, db);
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            p_pom_m = mix(prev_p, cur_p, wt);
            h_c = terr_volcanic_height(p_pom_m, px_m, pit_c, h_base);
        }

        float eps_m = clamp(px_m * 0.70, 0.0045, 0.050);
        float dp0, db0;
        float h_px = terr_volcanic_height(p_pom_m + TERR_DIR0 * eps_m, px_m, dp0, db0);
        float h_py = terr_volcanic_height(p_pom_m + TERR_DIR1 * eps_m, px_m, dp0, db0);
        vec2 dh_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_VOLC_M / eps_m);

        float h_cavity = clamp(0.92 + 0.65 * (h_c - h_base), 0.72, 1.06);

        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 qr = TERR_SPIN * p_pom_wu;
        vec3 f1 = terr_field2(p_pom_wu, 16.0, px);
        vec3 f2 = terr_field2(qr, 68.0, px);
        vec3 f3 = terr_field2(p_pom_wu, 220.0, px);

        float ash = smoothstep(-0.25, 0.55, f1.x + 0.30 * f2.x);
        res_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.25
                  + f1.yz * 0.030
                  + (transpose(TERR_SPIN) * f2.yz) * (0.038 + 0.022 * pit_c)
                  + f3.yz * 0.038;

        float mod_v = clamp(1.0 + 0.05 * f1.x + 0.06 * f2.x + 0.06 * f3.x, 0.82, 1.20);
        res_col = albedo * mod_v * (1.0 - 0.18 * pit_c) * h_cavity
                * mix(vec3(0.95, 0.94, 0.96), vec3(1.04, 1.00, 0.96), ash);
        res_rough = clamp(0.76 + 0.14 * ash + 0.06 * pit_c - 0.04 * f3.x, 0.72, 0.94);
        res_f0 = vec3(mix(0.040, 0.028, ash));
        res_f90 = vec3(mix(0.56, 0.40, ash));
    }

    out_diffuse = clamp(mix(albedo, res_col, slope_fade), 0.0, 1.0);
    out_normal = terr_apply_slope(bn, fn, v, res_slope, slope_fade, max_slope);
    out_roughness = mix(0.88, res_rough, slope_fade);
    out_f0 = mix(vec3(0.022), res_f0, slope_fade);
    out_f90 = mix(vec3(0.42), res_f90, slope_fade);
}

#ifndef PT_MAT_SCENERY_FAMILY_CLIFF
#define PT_MAT_SCENERY_FAMILY_CLIFF 7u
#endif

uint cliff_hash3(ivec3 cell)
{
    uvec3 v = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = (v.x ^ v.y ^ v.z) + 0x6a09e667u;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return h ^ (h >> 16u);
}

float cliff_val3(ivec3 cell)
{
    return float(cliff_hash3(cell) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 cliff_band(vec3 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.27, 0.92, px * rate);
    if (w <= 0.0)
        return vec4(0.0);
    vec3 q = p * rate;
    ivec3 i = ivec3(floor(q));
    vec3 f = fract(q);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec3 du = 6.0 * f * (1.0 - f);
    vec4 a = vec4(cliff_val3(i), cliff_val3(i + ivec3(0, 1, 0)),
                  cliff_val3(i + ivec3(0, 0, 1)), cliff_val3(i + ivec3(0, 1, 1)));
    vec4 b = vec4(cliff_val3(i + ivec3(1, 0, 0)), cliff_val3(i + ivec3(1, 1, 0)),
                  cliff_val3(i + ivec3(1, 0, 1)), cliff_val3(i + ivec3(1, 1, 1)));
    vec4 x = mix(a, b, u.x);
    vec2 y = mix(x.xz, x.yw, u.y);
    vec4 dx = b - a;
    vec3 grad = vec3(mix(mix(dx.x, dx.y, u.y), mix(dx.z, dx.w, u.y), u.z),
                     mix(x.y - x.x, x.w - x.z, u.z), y.y - y.x);
    return w * vec4(mix(y.x, y.y, u.z), du * grad);
}

vec4 cliff_grain(vec3 p, float rate, float px, mat3 basis)
{
    vec4 g = cliff_band(basis * p, rate, px);
    return vec4(g.x, transpose(basis) * g.yzw);
}

// Analytical world-space procedural cliff & ice wall PBR (faithful real-time port of
// tools/scenery/surface.glsl SC_CLIFF / SC_ICE — material-only, zero geometry shift).
// profile: 0=beach, 1=desert (Blood Gulch/a50 sandstone ledges & rinds), 2=forest,
//          3=snow (frosted rock), 4=volcanic, 5=ice (b40_cliff_ice / sidewinder cliff).
void cliff_pbr_eval(int quality, int profile, vec3 p, vec3 face_n, vec3 base_n, vec3 eye,
                    vec3 base_diffuse, float px,
                    out vec3 out_diffuse, out vec3 out_normal,
                    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    px = max(1.0e-5, px);
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 bn = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    vec3 v = (eye - p) / max(length(eye - p), 1.0e-5);
    vec3 base = max(base_diffuse, vec3(0.0));
    bool ice = (profile == 5);
    float rough = ice ? 0.39 : 0.82;
    vec3 f0 = ice ? vec3(0.026) : vec3(0.036);
    vec3 f90 = ice ? vec3(0.78) : vec3(0.56);

    if (quality <= 0)
    {
        out_diffuse = clamp(base, 0.0, 1.0);
        out_normal = bn;
        out_roughness = rough;
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    vec4 mass = cliff_band(p, 0.54, px);
    vec4 fracture = cliff_band(p, 2.65, px);
    vec4 shelf = cliff_band((p + vec3(0.03 * fracture.x + 0.07 * mass.x)) * vec3(0.51, 0.58, 1.55), 1.7, px);
    vec3 slope = 0.139 * mass.yzw + 0.173 * fracture.yzw + 0.125 * shelf.yzw;
    float gain = 1.0 + 0.14 * shelf.x + 0.124 * mass.x + 0.103 * fracture.x;

    if (quality >= 2)
    {
        vec3 q = p * vec3(0.77, 0.83, 1.22) + 0.074 * mass.x + 0.025 * fracture.x;
        const mat3 basis = mat3(0.36, 0.48, -0.80, -0.80, 0.60, 0.0, 0.48, 0.64, 0.60);
        vec4 chip = cliff_grain(q, 12.0, px, basis);
        vec4 grain = cliff_grain(p, 48.0, px, transpose(basis));
        vec4 grit = cliff_grain(p, 215.0, px, basis * basis);
        // Fast analytical crack ridge (avoids 27-tap 3x3x3 Voronoi cost on full-screen 4K cliffs)
        float seam_c = chip.x + 0.47 * fracture.x + 0.22 * grain.x;
        float cut = (1.0 - smoothstep(0.015, 0.14, abs(seam_c))) * smoothstep(-0.16, 0.61, chip.x + 0.47 * fracture.x);
        cut *= 1.0 - smoothstep(0.024, 0.128, px);
        slope += 0.136 * chip.yzw + 0.106 * grain.yzw + 0.061 * grit.yzw
               + (2.0 * smoothstep(-0.10, 0.10, seam_c) - 1.0) * chip.yzw * (0.38 * cut);
        gain += 0.107 * chip.x + 0.13 * grain.x + 0.11 * grit.x - 0.30 * cut;
        rough += 0.067 * grain.x + 0.08 * cut;

        if (profile == 1 && !ice)
        {
            // Blood Gulch / a50 Desert sandstone: broken local ledges, weathered rind & fine sand grit
            vec3 bed = vec3(0.57, 0.70, 1.87);
            vec4 layer = cliff_band((p + 0.058 * fracture.x + 0.014 * chip.x) * bed, 4.7, px);
            float seam = layer.x + 0.31 * shelf.x + 0.17 * chip.x + 0.065 * grain.x;
            float wear = smoothstep(-0.27, 0.49, 0.50 * fracture.x + 0.42 * chip.x + 0.37 * grain.x);
            float notch = 1.0 - smoothstep(0.005, 0.17, abs(seam));
            slope += (2.0 * smoothstep(-0.118, 0.118, seam) - 1.0) * layer.yzw * bed * (0.15 * notch * wear);
            gain += 0.125 * layer.x - 0.24 * notch * wear;
            vec4 sand = cliff_band(p, 451.0, px);
            float vein = chip.x + 0.38 * grain.x + 0.18 * grit.x;
            float rind = (1.0 - smoothstep(0.015, 0.18, abs(vein))) * smoothstep(-0.27, 0.52, fracture.x);
            slope += 0.112 * grit.yzw + 0.111 * sand.yzw + 0.095 * grain.yzw;
            slope += (2.0 * smoothstep(-0.116, 0.116, vein) - 1.0) * rind * (0.17 * chip.yzw + 0.085 * grain.yzw);
            gain += 0.134 * chip.x + 0.085 * grit.x + 0.15 * sand.x - 0.145 * rind;
            // Preserve the map's local hue while compressing baked low-res streaks
            float y = dot(base, vec3(0.27, 0.62, 0.11));
            base *= clamp(pow(0.207 / max(y, 0.015), 0.42), 0.68, 1.68);
            base *= vec3(1.0, 0.96, 0.92) + vec3(0.02, 0.065, 0.10) * chip.x;
        }
    }

    vec3 col = base * mix(1.0, clamp(gain, 0.36, 1.68), ice ? 0.52 : 1.0);
    vec3 s_tan = slope * (ice ? 0.56 : 1.0);
    s_tan -= bn * dot(bn, s_tan);
    vec3 shaded = normalize(bn - s_tan * min(0.88, 1.05 / max(length(s_tan), 1.0e-4)));
    shaded = normalize(shaded + max(0.0, min(0.10, dot(fn, v)) - dot(shaded, v)) * v);
    if (dot(shaded, fn) < 0.25)
        shaded = normalize(mix(fn, shaded, 0.5));

    if (profile == 3 || ice)
    {
        float frost = smoothstep(0.53, 0.94, fn.z + 0.10 * mass.x + 0.064 * fracture.x);
        col = mix(col, vec3(0.69, 0.75, 0.82), (ice ? 0.40 : 0.54) * frost);
        rough = mix(rough, 0.89, frost);
    }

    out_diffuse = clamp(col, 0.0, 1.0);
    out_normal = shaded;
    out_roughness = clamp(rough, 0.22, 0.96);
    out_f0 = f0;
    out_f90 = f90;
}

#endif
