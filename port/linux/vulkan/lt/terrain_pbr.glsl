// TERRAIN_PBR.GLSL
//
// Track 31C — Pre-Baked Tileable LUT + Toksvig-Mipmapped World-Space Terrain & Cliff PBR
// Evaluator (XGPU_SCENERY_FAMILY_TERRAIN = 5u, XGPU_SCENERY_FAMILY_CLIFF = 7u).
//
// Consumes load-time seamless tileable LUTs baked once by lt2_surface_bake_terrain.comp
// and published in PbrMaterials[4095]:
//   - TERR_LUT_NOISE        (512^2 RGBA16F, box mips):   P=32 periodic noise + analytical gradient
//   - TERR_LUT_VORONOI      (512^2 RGBA16F, box mips):   P=12 periodic Voronoi cracks/grains
//   - TERR_LUT_BEACH_RIPPLE (512^2 RGBA16F, box mips):   4.0m wind ripples + exact slope + 4-step shadow
//   - TERR_LUT_BEACH_MICRO  (512^2 Toksvig norm+ORM):    5-band coastal mineral sand + pebbles/shells
//   - TERR_LUT_GROUND_MICRO (512^2 Toksvig norm+ORM):    desert silt/dust + mineral grit + gravel
//   - TERR_LUT_TURF_MICRO   (512^2 Toksvig norm+ORM):    root-thatch + swept meadow grass blades
//   - TERR_LUT_ROCK_MICRO   (512^2 Toksvig norm+ORM):    high-frequency cliff/rock mineral grain
//
// Eliminates live 12-step procedural POM marches, 3x3 Voronoi crack loops, multi-layer
// procedural pebbles/shells, and 30+ per-pixel hash octaves while keeping 100% biome
// fidelity, dynamic snow tracks, Halo retail blend masks, and clean zero-loop fallbacks.
//
// Biomes (matching xgpu_vulkan_scenery.h XGPU_SCENERY_ROCK_*):
//   0 = BEACH    (b30: silky warm ivory-gold wind-rippled dunes + coastal turf)
//   1 = DESERT   (bloodgulch, a50, ratrace: eroded terracotta swells, dendritic runoff veins,
//                 drifted sand ripples, hairline clay fissures + olive/golden-straw meadow hills)
//   2 = FOREST   (a30, c10, beavercreek: damp peat/mud/roots + mossy turf)
//   3 = SNOW     (b40, c40, sidewinder: wind-sculpted sastrugi drifts + snow tracks + ice glints)
//   4 = VOLCANIC (d20: pitted basalt crust + ash hollows)

#ifndef TERRAIN_PBR_GLSL
#define TERRAIN_PBR_GLSL

#ifdef LT2_COMMON_GLSL
#include "lt2_surface_sim.glsl"
#endif

#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN 5u
#endif

#define TERR_LUT_MAT_ID 4095u
#define TERR_LUT_MAGIC  0x54455200u

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
bool terr_lut_ready()
{
    return PBR_MAT_WORD(TERR_LUT_MAT_ID, 0u) == TERR_LUT_MAGIC;
}

uint terr_lut_noise_slot()
{
    if (!terr_lut_ready())
        return 0u;
    uint s = PBR_MAT_WORD(TERR_LUT_MAT_ID, 2u) & 0xFFFFu;
    return (s > 0u && s < HIT_TEXTURES) ? s : 0u;
}

uint terr_lut_voronoi_slot()
{
    if (!terr_lut_ready())
        return 0u;
    uint s = PBR_MAT_WORD(TERR_LUT_MAT_ID, 2u) >> 16u;
    return (s > 0u && s < HIT_TEXTURES) ? s : 0u;
}

uint terr_lut_beach_ripple_slot()
{
    if (!terr_lut_ready())
        return 0u;
    uint s = PBR_MAT_WORD(TERR_LUT_MAT_ID, 3u) & 0xFFFFu;
    return (s > 0u && s < HIT_TEXTURES) ? s : 0u;
}

uvec2 terr_lut_beach_micro_slots()
{
    if (!terr_lut_ready())
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(TERR_LUT_MAT_ID, 3u) >> 16u;
    uint os = PBR_MAT_WORD(TERR_LUT_MAT_ID, 4u) & 0xFFFFu;
    return (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES) ? uvec2(ns, os) : uvec2(0u);
}

uvec2 terr_lut_ground_micro_slots()
{
    if (!terr_lut_ready())
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(TERR_LUT_MAT_ID, 4u) >> 16u;
    uint os = PBR_MAT_WORD(TERR_LUT_MAT_ID, 5u) & 0xFFFFu;
    return (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES) ? uvec2(ns, os) : uvec2(0u);
}

uvec2 terr_lut_turf_micro_slots()
{
    if (!terr_lut_ready())
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(TERR_LUT_MAT_ID, 5u) >> 16u;
    uint os = PBR_MAT_WORD(TERR_LUT_MAT_ID, 6u) & 0xFFFFu;
    return (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES) ? uvec2(ns, os) : uvec2(0u);
}

uvec2 terr_lut_rock_micro_slots()
{
    if (!terr_lut_ready())
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(TERR_LUT_MAT_ID, 6u) >> 16u;
    uint os = PBR_MAT_WORD(TERR_LUT_MAT_ID, 7u) & 0xFFFFu;
    return (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES) ? uvec2(ns, os) : uvec2(0u);
}

vec2 terr_decode_slope(vec3 enc)
{
    vec3 n = (enc * 255.0 - vec3(128.0)) / vec3(127.0);
    return n.xy / max(n.z, 0.25);
}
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

// Fast value-only 2D noise in [-1, 1] (1-tap hardware-filtered LUT, compact zero-hash fallback).
float terr_val2(vec2 q)
{
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = terr_lut_noise_slot();
    if (nslot != 0u)
        return textureLod(hit_textures[nslot], q * (1.0 / 32.0), 0.0).r;
#endif
    return 0.5 * (sin(q.x * 1.9 + q.y * 0.8) + sin(q.y * 2.1 - q.x * 0.7));
}

// Nyquist-bandlimited 2D value noise + analytical gradient in lattice units.
vec3 terr_field2_cubic(vec2 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.24, 0.78, px * rate);
    if (w <= 0.0)
        return vec3(0.0);
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = terr_lut_noise_slot();
    if (nslot != 0u)
    {
        const float INV_P = 1.0 / 32.0;
        float d = px * rate * INV_P;
        return textureGrad(hit_textures[nslot], p * (rate * INV_P), vec2(d, 0.0), vec2(0.0, d)).rgb * w;
    }
#endif
    vec2 q = p * rate;
    vec2 ph = vec2(q.x * 1.9 + q.y * 0.8, q.y * 2.1 - q.x * 0.7);
    vec2 s = sin(ph);
    vec2 c = cos(ph);
    return vec3(0.5 * (s.x + s.y), 0.5 * (1.9 * c.x - 0.7 * c.y), 0.5 * (0.8 * c.x + 2.1 * c.y)) * w;
}

vec3 terr_field2(vec2 p, float rate, float px)
{
    return terr_field2_cubic(p, rate, px);
}

vec3 terr_field2_vec(vec2 p, vec2 rate, float px)
{
    float w = 1.0 - smoothstep(0.20, 0.68, px * max(rate.x, rate.y));
    if (w <= 0.0)
        return vec3(0.0);
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = terr_lut_noise_slot();
    if (nslot != 0u)
    {
        const float INV_P = 1.0 / 32.0;
        vec2 duv = px * rate * INV_P;
        return textureGrad(hit_textures[nslot], p * (rate * INV_P), vec2(duv.x, 0.0), vec2(0.0, duv.y)).rgb * w;
    }
#endif
    vec2 q = p * rate;
    vec2 ph = vec2(q.x * 1.9 + q.y * 0.8, q.y * 2.1 - q.x * 0.7);
    vec2 s = sin(ph);
    vec2 c = cos(ph);
    return vec3(0.5 * (s.x + s.y), 0.5 * (1.9 * c.x - 0.7 * c.y), 0.5 * (0.8 * c.x + 2.1 * c.y)) * w;
}

// Patchy hairline hardpan fissures in isolated compacted dry-clay pockets (~10-15% of bare dirt).
// Uses 1-tap lookup of pre-baked periodic Voronoi LUT (zero 3x3 Voronoi loop!).
float terr_clay_crack(vec2 p_m, vec2 pl_m, float packed0, float crack_w)
{
    if (crack_w <= 0.001 || packed0 <= 0.66)
        return 0.0;
    float pocket = clamp(1.85 * packed0 - 1.28 + 0.30 * terr_val2(pl_m * 13.78), 0.0, 1.0) * crack_w;
    if (pocket <= 0.001)
        return 0.0;
    float w1 = 0.20 * terr_val2(pl_m * 6.23) + 0.066 * terr_val2(pl_m * 21.98);
    float w2 = 0.17 * terr_val2(pl_m * 7.55 + vec2(7.1, -3.9)) + 0.054 * terr_val2(pl_m * 26.90);
    vec2 uv_c = vec2(p_m.x * 5.58 + w1, p_m.y * 6.89 + w2);
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint vslot = terr_lut_voronoi_slot();
    if (vslot != 0u)
    {
        float seam = 2.0 * textureLod(hit_textures[vslot], uv_c * (1.0 / 12.0), 0.0).r;
        return exp(-(seam / 0.036) * (seam / 0.036)) * pocket;
    }
#endif
    float seam_fb = abs(terr_val2(uv_c));
    return exp(-(seam_fb / 0.055) * (seam_fb / 0.055)) * pocket;
}

// ---- Biome 1 (DESERT) sculpted heightfield in meters ----
float terr_desert_macro_h(vec2 p_m, float loose, float packed, out float out_vein, out float out_base)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    float swell = 0.19 * terr_val2(pl * 1.87) + 0.11 * terr_val2(pl * vec2(5.25, 2.89));
    float v_sig = terr_val2(pl * vec2(1.74, 0.90)) + 0.25 * terr_val2(pl * vec2(6.23, 3.93));
    float vein = exp(-v_sig * v_sig * 35.0);
    float clod = 0.15 * terr_val2(pl * 9.19) * (0.49 + 0.77 * loose);
    float damp_p = 1.0 - 0.29 * packed;
    out_vein = vein;
    out_base = clamp(0.54 + 0.85 * swell * damp_p - 0.020 * packed, 0.0, 1.0);
    float h = 0.54 + (swell + clod - 0.085 * vein) * damp_p - 0.020 * packed;
    return clamp(h, 0.0, 1.0);
}

float terr_desert_height(vec2 p_m, float loose, float packed0, float packed, float px_m, float crack_w,
                         out float out_vein, out float out_crack, out float out_base)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    float vein, base_h;
    float h = terr_desert_macro_h(p_m, loose, packed, vein, base_h);

    float rough_w = (0.49 + 0.77 * loose) * (1.0 - 0.29 * packed);
    float w64 = 1.0 - smoothstep(0.008, 0.032, px_m);
    if (w64 > 0.001)
        h += 0.085 * terr_val2(pl * 21.0) * rough_w * w64;

    float sand = 1.0 - packed;
    float wave_w = (1.0 - smoothstep(0.006, 0.022, px_m)) * sand;
    if (wave_w > 0.001)
    {
        float wave = sin(66.6 * p_m.x + 36.4 * p_m.y + 2.8 * terr_val2(pl * 1.97));
        h += (0.040 * wave + 0.038 * terr_val2(pl * 27.6)) * wave_w;
    }

    float crack = terr_clay_crack(p_m, pl, packed0, crack_w);
    h -= 0.034 * crack;

    out_vein = vein;
    out_crack = crack;
    out_base = base_h;
    return clamp(h, 0.0, 1.0);
}

// ---- Biome 0 (BEACH) mid-scale wind swells (~1.9m) & macro beach berms (~7.4m) ----
void terr_beach_dunes(vec2 p_m, float loose, float px_m, float dist_m,
                      out vec2 out_slope, out float out_crest, out float out_cavity,
                      out float out_tint)
{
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

// Smooth handoff between foreground 3D grass carpet (0-20m) and mid-far meadow hills (22-44m+).
// grass_biome: 0 = BEACH (b30 coastal turf), 1 = DESERT (Blood Gulch straw hills), 2 = FOREST (a30 emerald).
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

    float far_turf = smoothstep(9.0, 30.0, dist_m);
    vec2 p_wu = p_m * TERR_M_TO_WU;
    vec3 g_macro = terr_field2_cubic(TERR_LAND_ROT * p_wu, 1.8, px);
    vec2 macro_slope = transpose(TERR_LAND_ROT) * (g_macro.yz * 0.062);

    vec2 micro_slope = vec2(0.0);
    float h_turf_c = 0.50;
    float thatch_ao = 0.86;
    float toksvig_r = 0.90;
    float straw_dir = 0.50;
    float turf_mod = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 turf_slots = terr_lut_turf_micro_slots();
    if (turf_slots.x != 0u)
    {
        const float POM_DEPTH_FG_M = 0.038;
        float fg_pom_fade = (1.0 - smoothstep(14.0, 22.0, dist_m))
                          * (1.0 - smoothstep(0.010, 0.022, px_m))
                          * slope_fade * view_fade;
        vec2 uv_turf = TERR_LAND_ROT * p_wu;
        if (far_turf < 0.999 && fg_pom_fade > 0.001)
        {
            vec2 step_uv = TERR_LAND_ROT * (pom_ray_m * (POM_DEPTH_FG_M * fg_pom_fade * 0.5 * TERR_M_TO_WU));
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = textureLod(hit_textures[turf_slots.x], uv_turf, 0.0).a;
            float cur_h = prev_h;
            vec2 prev_u = uv_turf, cur_u = uv_turf;
            for (int s = 0; s < 2; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_u = cur_u;
                cur_l -= 0.5; cur_u += step_uv;
                cur_h = textureLod(hit_textures[turf_slots.x], cur_u, 0.0).a;
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            uv_turf = mix(prev_u, cur_u, wt);
        }

        vec4 tn = textureGrad(hit_textures[turf_slots.x], uv_turf, vec2(px, 0.0), vec2(0.0, px));
        vec4 to = textureGrad(hit_textures[turf_slots.y], uv_turf, vec2(px, 0.0), vec2(0.0, px));
        micro_slope = transpose(TERR_LAND_ROT) * terr_decode_slope(tn.rgb);
        h_turf_c = tn.a;
        thatch_ao = clamp(to.r, 0.42, 1.0);
        toksvig_r = clamp(to.g, 0.86, 0.97);
        straw_dir = to.b;
        turf_mod = mix(0.25, 1.75, to.a);
    }
    else
#endif
    {
        // Compact zero-loop fallback when turf LUT is unbaked
        vec3 g_fb = terr_field2_cubic(TERR_LAND_ROT * p_wu, 12.0, px);
        micro_slope = transpose(TERR_LAND_ROT) * (g_fb.yz * 0.14);
        h_turf_c = clamp(0.50 + 0.25 * g_fb.x, 0.0, 1.0);
        thatch_ao = clamp(0.76 + 0.20 * g_fb.x, 0.52, 1.0);
        straw_dir = clamp(0.5 + 0.45 * g_fb.x, 0.0, 1.0);
        turf_mod = clamp(1.0 + 0.12 * g_fb.x, 0.80, 1.20);
    }

    // 1. Foreground root-thatch & mossy humus crowns (0..22m)
    vec3 fg_col = albedo;
    vec2 fg_slope = micro_slope * 1.15;
    float fg_rough = clamp(toksvig_r, 0.86, 0.96);
    if (far_turf < 0.999)
    {
        float crown_mask = smoothstep(0.24, 0.80, h_turf_c);
        float root_ao = clamp(mix(0.46, 1.12, crown_mask) * thatch_ao * mix(0.76, 1.0, soil_cavity), 0.42, 1.16);
        vec3 humus_scale = is_desert ? vec3(0.44, 0.58, 0.32) : (is_forest ? vec3(0.36, 0.56, 0.28) : vec3(0.42, 0.55, 0.32));
        vec3 dark_soil = is_desert ? vec3(0.052, 0.042, 0.022) : (is_forest ? vec3(0.024, 0.036, 0.014) : vec3(0.038, 0.042, 0.022));
        vec3 moss_crown = is_desert ? vec3(0.056, 0.098, 0.024) : (is_forest ? vec3(0.034, 0.092, 0.020) : vec3(0.046, 0.088, 0.026));
        vec3 bed_base = mix(dark_soil, mix(albedo * humus_scale, moss_crown, clamp(0.28 + 0.26 * vigor, 0.0, 0.58)),
                            smoothstep(0.18, 0.78, crown_mask));
        bed_base *= clamp(turf_mod, 0.78, 1.24);
        float fg_dry = is_desert
            ? clamp(border_dry * (0.62 + 0.38 * patch_dry) + (1.0 - vigor) * 0.32 * patch_dry, 0.0, 0.90)
            : (is_forest ? 0.05 * (1.0 - vigor) : border_dry * 0.35);
        float straw_fleck = smoothstep(0.48, 0.82, straw_dir)
                          * clamp(0.12 + (1.0 - vigor) * 0.30 + fg_dry * 0.48, 0.0, 0.72)
                          * smoothstep(0.28, 0.72, h_turf_c);
        fg_col = mix(bed_base * root_ao, vec3(0.30, 0.20, 0.058) * root_ao, straw_fleck);
        fg_col = mix(fg_col, vec3(0.24, 0.16, 0.048) * root_ao, fg_dry * 0.40);
        fg_rough = clamp(mix(0.95, toksvig_r, crown_mask * 0.50) - 0.02 * straw_fleck, 0.86, 0.96);
    }

    // 2. Mid-to-far aggregate grass canopy BRDF (14m..horizon)
    vec3 far_col = fg_col;
    vec2 far_slope = macro_slope + micro_slope * 0.72;
    float far_rough = toksvig_r;
    if (far_turf > 0.001)
    {
        float dry_scale = is_desert ? 1.0 : (is_forest ? 0.16 : 0.48);
        float border_scale = is_desert ? 0.88 : (is_forest ? 0.10 : 0.42);
        float dry_patch = smoothstep(0.16, 0.84, (1.0 - vigor) * 0.56 + 0.44 * (patch_dry - 0.5)
                                   + 0.22 * soil_arid + 0.24 * g_macro.x) * dry_scale;
        float border_straw = border_dry * (0.55 + 0.45 * patch_dry + 0.18 * soil_arid) * border_scale;
        float straw_tip = smoothstep(0.38, 0.84, h_turf_c + 0.24 * (straw_dir - 0.5))
                        * clamp(0.20 * dry_scale + 0.72 * max(dry_patch, border_straw), 0.0, 1.0);

        vec3 green_lo = is_forest ? vec3(0.50, 1.18, 0.39) : (is_desert ? vec3(0.55, 1.12, 0.34) : vec3(0.64, 1.14, 0.44));
        vec3 green_hi = is_forest ? vec3(0.74, 1.30, 0.46) : (is_desert ? vec3(0.78, 1.24, 0.40) : vec3(0.84, 1.24, 0.50));
        vec3 green_turf = albedo * mix(green_lo, green_hi, clamp(vigor + 0.18 * g_macro.x + 0.10 * (straw_dir - 0.5), 0.0, 1.0));
        vec3 meadow_floor = is_forest ? vec3(0.044, 0.135, 0.028) : (is_desert ? vec3(0.060, 0.128, 0.023) : vec3(0.060, 0.136, 0.038));
        green_turf = mix(green_turf, max(green_turf, meadow_floor), 0.34 * grass_w);

        vec3 straw_tint = vec3(0.38, 0.245, 0.058) * clamp(0.86 + 0.36 * (turf_mod - 1.0) + 0.20 * (straw_dir - 0.5), 0.70, 1.25);
        float straw_w_far = clamp(max(border_straw * 0.84, dry_patch * 0.30 + straw_tip * 0.46), 0.0, 0.84);
        float canopy_ao = mix(0.90, 0.96, smoothstep(28.0, 95.0, dist_m));
        far_col = mix(green_turf, straw_tint, straw_w_far);
        far_col *= thatch_ao * canopy_ao * clamp(turf_mod * (1.0 + 0.10 * g_macro.x), 0.72, 1.18);

        float canopy_toksvig = smoothstep(10.0, 55.0, dist_m);
        far_rough = clamp(max(toksvig_r, mix(0.91, 0.87, h_turf_c * 0.65)) + 0.032 * straw_w_far + 0.038 * canopy_toksvig, 0.87, 0.96);
    }

    float canopy_far = smoothstep(10.0, 55.0, dist_m);
    out_col = mix(fg_col, far_col, far_turf);
    out_slope = mix(fg_slope * mix(1.0, 0.72, far_turf), far_slope, far_turf);
    out_rough = clamp(mix(fg_rough, far_rough, far_turf) + 0.022 * smoothstep(18.0, 68.0, dist_m), 0.86, 0.97);
    out_f0 = vec3(mix(0.011, mix(0.011, 0.008, canopy_far) + 0.002 * h_turf_c, far_turf));
    out_f90 = vec3(mix(0.11, mix(0.12, 0.08, canopy_far), far_turf));
}

// Non-periodic world-space hash for sparse organic beach pebbles & scalloped shell chips.
uint terr_beach_chip_hash(ivec2 cell, uint seed)
{
    uint h = uint(cell.x) * 1664525u + uint(cell.y) * 1013904223u + seed * 374761393u;
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    return h ^ (h >> 16u);
}

// Evaluate one domain-warped world-space layer of sparse organic pebbles & scalloped shell fragments.
// Returns vec4(hit, luma_mul, rim_ao, shell_flag); out_slope is world-space tangent slope.
vec4 terr_beach_world_chip_layer(vec2 p_m, mat2 basis, float freq, float cover, uint seed, out vec2 out_slope)
{
    out_slope = vec2(0.0);
    vec2 q = (basis * p_m) * freq;
    ivec2 cell = ivec2(floor(q));
    uint h0 = terr_beach_chip_hash(cell, seed);
    float r = float(h0 & 0xFFFFu) * (1.0 / 65535.0);
    float exists = smoothstep(r, r + 0.10, cover);
    if (exists <= 0.001)
        return vec4(0.0);

    uint h1 = h0 * 747796405u + 2891336453u;
    uint h2 = h1 * 1597334677u + 1442695041u;
    float f = float((h0 >> 16u) & 0xFFFFu) * (1.0 / 65535.0);
    float rad = 0.055 + 0.105 * f * f;
    // Full non-clipping cell jitter (0.31 + 0.16 = 0.47 < 0.50) + domain warp completely destroys any lattice
    vec2 shift = vec2(float(h1 & 0xFFu), float((h1 >> 8u) & 0xFFu)) * (1.0 / 255.0) - 0.5;
    vec2 dv = fract(q) - 0.5 - 0.62 * shift;
    if (dot(dv, dv) > rad * rad * 2.25)
        return vec4(0.0);

    float ang = float((h1 >> 16u) & 0xFFu) * (6.2831853 / 255.0);
    float ca = cos(ang), sa = sin(ang);
    mat2 R = mat2(ca, sa, -sa, ca);
    vec2 v = (R * dv) / rad;
    float asp = 1.08 + 0.80 * float((h1 >> 24u) & 0xFFu) * (1.0 / 255.0);
    v.y *= asp;

    float mineral = float(h2 & 0xFFFFu) * (1.0 / 65535.0);
    float facet = float((h2 >> 16u) & 0xFFFFu) * (1.0 / 65535.0);
    float d = max(max(abs(v.x - 0.14 * v.y), abs(v.y + 0.19 * v.x)), 0.80 * abs(v.x + v.y));
    d = mix(d, length(v), 0.38 + 0.46 * mineral);
    float is_shell = (mineral > 0.56) ? 1.0 : 0.0;
    if (is_shell > 0.5)
    {
        float ribs = cos((9.0 + facet * 7.0) * atan(v.y, v.x + 1.15) + 0.55 * v.x);
        d = max(d + 0.030 * ribs + 0.12 * v.y, 0.36 + abs(v.y + 0.16 * v.x) * 0.92 - 0.22 * v.x);
    }
    float hit = (1.0 - smoothstep(0.84, 1.04, d)) * exists;
    float rim = exists * exp(-16.0 * (d - 1.0) * (d - 1.0));
    if (hit > 0.01)
    {
        vec2 g_loc = -v * (0.58 * hit * (0.55 + 0.45 * facet));
        out_slope = transpose(basis) * (transpose(R) * vec2(g_loc.x, g_loc.y * asp));
    }
    // Natural beach tones: pale sun-bleached ivory/cream shell chips & warm weathered tan/grey pebbles
    float luma_mul = (is_shell > 0.5)
        ? mix(1.12, 1.38, (mineral - 0.56) * (1.0 / 0.44))
        : mix(0.62, 0.94, mineral * (1.0 / 0.56));
    return vec4(hit, luma_mul, rim, is_shell);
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

// quality: 2 = primary G-buffer (pre-baked LUT POM + Toksvig micro-PBR + macro dunes/swells),
//          1 = secondary RT bounce (lightweight single-step height/cavity fallback),
//          0 = passthrough.
// blend_a: Halo's authored base.a blend mask (e.g. 1.0 = sand/dirt, 0.0 = grass; 1.0 on non-blended)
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
        // Pre-baked 4.0m ripple height+slope+horizon-shadow LUT + Toksvig mineral
        // sand/pebble/shell micro-PBR + analytical 1.9m swells & 7.4m macro berms.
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
            const vec2 B_R0 = vec2(0.82, -0.572);
            const vec2 B_R1 = vec2(0.572, 0.82);
            vec2 t_m0 = vec2(dot(p_m, B_R0), dot(p_m, B_R1));
            float loose = smoothstep(-0.60, 0.62,
                terr_val2(t_m0 * 1.15) + 0.58 * terr_val2(t_m0 * vec2(1.45, 2.75)) + 0.34 * terr_val2(p_m * 4.2));
            float px_rip_m = mix(px_m, dist_m * 0.0018, 0.55);

            const float POM_DEPTH_BEACH_M = 0.024;
            float beach_view_fade = smoothstep(0.035, 0.14, ndv);
            float beach_pom_fade = (1.0 - smoothstep(14.0, 22.0, dist_m))
                                 * (1.0 - smoothstep(0.055, 0.118, px_rip_m))
                                 * slope_fade * beach_view_fade
                                 * smoothstep(0.02, 0.25, sand_w);

            vec2 p_pom_m = p_m;
            float crest_c = 0.50;
            float h_c = 0.50;
            float micro_shadow = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uint rip_slot = terr_lut_beach_ripple_slot();
            uvec2 bm_slots = terr_lut_beach_micro_slots();
            if (rip_slot != 0u && bm_slots.x != 0u)
            {
                const float INV_TILE_M = 0.25; // 4.0m seamless ripple tile
                vec2 drift_w = vec2(terr_val2(p_m * 0.032 + vec2(3.7, -1.9)),
                                    terr_val2(p_m * 0.032 + vec2(-2.4, 5.1)));
                float drift_fbm = 0.65 * terr_val2(p_m * 0.040 + 0.85 * drift_w)
                                + 0.35 * terr_val2(t_m0 * 0.092 + 0.45 * drift_w);
                float drift_patch = smoothstep(-0.20, 0.48, drift_fbm);
                float rip_env = 0.08 + 0.92 * drift_patch;
                float rip_amp = (0.30 + 0.70 * loose) * rip_env;

                vec2 uv_rip = t_m0 * INV_TILE_M + drift_w * 0.14;
                if (beach_pom_fade > 0.001)
                {
                    vec2 beach_pom_ray_m = -(v.xy / max(max(v.z, ndv), 0.16));
                    float brlen = length(beach_pom_ray_m);
                    if (brlen > 4.2)
                        beach_pom_ray_m *= (4.2 / brlen);
                    vec2 ray_t = vec2(dot(beach_pom_ray_m, B_R0), dot(beach_pom_ray_m, B_R1));
                    const float INV_STEPS = 0.25;
                    vec2 step_uv = ray_t * (POM_DEPTH_BEACH_M * beach_pom_fade * INV_STEPS * INV_TILE_M);
                    float prev_l = 1.0, cur_l = 1.0;
                    float h0_raw = textureLod(hit_textures[rip_slot], uv_rip, 0.0).r;
                    float prev_h = clamp(0.50 + (h0_raw - 0.50) * rip_amp, 0.0, 1.0);
                    float cur_h = prev_h;
                    vec2 prev_u = uv_rip, cur_u = uv_rip;
                    float prev_t = 0.0, cur_t = 0.0;
                    for (int s = 0; s < 4; s++)
                    {
                        if (cur_h >= cur_l)
                            break;
                        prev_l = cur_l; prev_h = cur_h; prev_u = cur_u; prev_t = cur_t;
                        cur_l -= INV_STEPS;
                        cur_t += INV_STEPS;
                        cur_u += step_uv;
                        float hr = textureLod(hit_textures[rip_slot], cur_u, 0.0).r;
                        cur_h = clamp(0.50 + (hr - 0.50) * rip_amp, 0.0, 1.0);
                    }
                    float before = max(prev_l - prev_h, 0.0);
                    float after  = max(cur_h - cur_l, 0.0);
                    float denom  = before + after;
                    float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
                    uv_rip = mix(prev_u, cur_u, wt);
                    float hit_frac = mix(prev_t, cur_t, wt);
                    p_pom_m = p_m + beach_pom_ray_m * (POM_DEPTH_BEACH_M * beach_pom_fade * hit_frac);
                }

                if (px_rip_m < 0.135)
                {
                    float du_rip = px_rip_m * INV_TILE_M;
                    vec4 rtex = textureGrad(hit_textures[rip_slot], uv_rip, vec2(du_rip, 0.0), vec2(0.0, du_rip));
                    float rip_delta = (rtex.r - 0.50) * rip_amp;
                    h_c = clamp(0.50 + rip_delta, 0.0, 1.0);
                    crest_c = clamp(0.50 + rip_delta * 1.35, 0.0, 1.0);
                    float rip_fd_fade = 1.0 - smoothstep(0.105, 0.135, px_rip_m);
                    vec2 st = rtex.gb * (rip_amp * 0.95 * rip_fd_fade);
                    sand_slope = st.x * B_R0 + st.y * B_R1;

                    float micro_sh_fade = (1.0 - smoothstep(12.0, 22.0, dist_m))
                                        * (1.0 - smoothstep(0.055, 0.118, px_rip_m))
                                        * slope_fade * smoothstep(0.02, 0.25, sand_w);
                    micro_shadow = clamp(1.0 - rtex.a * rip_amp * 0.22 * micro_sh_fade, 0.78, 1.0);
                }

                vec2 dune_slope;
                float dune_crest, dune_cavity, dune_tint;
                terr_beach_dunes(p_pom_m, loose, px_m, dist_m, dune_slope, dune_crest, dune_cavity, dune_tint);
                sand_slope += dune_slope;

                h_cavity = clamp(clamp(0.96 + 0.26 * (h_c - 0.50), 0.88, 1.05) * dune_cavity, 0.86, 1.08);
                crest_c = clamp(crest_c + 0.12 * dune_crest, 0.0, 1.0);

                // Toksvig-mipmapped isotropic mineral sand grain (0.5wu tile; zero periodic macro dots)
                vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
                vec2 uv_bm = p_pom_wu * 2.0;
                float du_bm = px * 2.0;
                vec4 bmn = textureGrad(hit_textures[bm_slots.x], uv_bm, vec2(du_bm, 0.0), vec2(0.0, du_bm));
                vec4 bmo = textureGrad(hit_textures[bm_slots.y], uv_bm, vec2(du_bm, 0.0), vec2(0.0, du_bm));
                vec2 bm_slope = terr_decode_slope(bmn.rgb);
                float chip_hit = clamp(bmn.a * (0.35 + 0.65 * pow(1.0 - loose, 1.5)), 0.0, 1.0);
                float micro_ao = bmo.r;
                float toksvig_r = bmo.g;
                float mica = bmo.b;
                float micro_mul = mix(0.25, 1.75, bmo.a);

                float gran_amp = mix(0.76, 1.18, loose);
                sand_slope = mix(sand_slope + bm_slope * gran_amp, sand_slope * 0.35 + bm_slope, chip_hit);

                // Near-field world-space organic coastal pebbles & pale scalloped shell fragments:
                // domain-warped across two incommensurate rotated scales and gathered into sparse
                // irregular wrack-line pockets (zero square grid, zero tile repetition across the beach).
                float chip_dist_fade = 1.0 - smoothstep(6.0, 13.0, dist_m);
                if (chip_dist_fade > 0.001)
                {
                    float wrack = smoothstep(0.14, 0.72,
                        0.62 * terr_val2(p_pom_m * 0.14 + vec2(3.1, -4.7))
                      + 0.38 * terr_val2(t_m0 * 0.38 + vec2(-1.8, 2.9)));
                    if (wrack > 0.01)
                    {
                        vec2 w_off = 0.36 * vec2(
                            terr_val2(p_pom_m * 0.62 + vec2(4.3, -1.7)),
                            terr_val2(p_pom_m * 0.62 + vec2(-2.9, 5.1)));
                        vec2 p_chip = p_pom_m + w_off;
                        float firm = 0.40 + 0.60 * (1.0 - loose);
                        float cov_a = (0.03 + 0.16 * wrack) * firm;
                        float cov_b = (0.04 + 0.20 * wrack) * firm;
                        vec2 slp_a, slp_b;
                        vec4 ca = terr_beach_world_chip_layer(p_chip, TERR_SPIN, 2.05, cov_a, 701u, slp_a);
                        vec4 cb = terr_beach_world_chip_layer(p_chip + vec2(1.73, -0.91), TERR_LAND_ROT, 4.15, cov_b, 919u, slp_b);
                        vec4 cw = (ca.x >= cb.x) ? ca : cb;
                        vec2 cslp = (ca.x >= cb.x) ? slp_a : slp_b;
                        float w_hit = cw.x * chip_dist_fade;
                        float w_rim = max(ca.z, cb.z) * chip_dist_fade;
                        if (w_hit > 0.001)
                        {
                            chip_hit = max(chip_hit, w_hit);
                            sand_slope = mix(sand_slope, sand_slope * 0.35 + cslp, w_hit);
                            micro_mul = mix(micro_mul, micro_mul * cw.y, w_hit);
                            toksvig_r = mix(toksvig_r, cw.w > 0.5 ? 0.52 : 0.68, w_hit);
                        }
                        micro_ao *= (1.0 - 0.10 * w_rim);
                    }
                }

                float crest_sun = smoothstep(0.50, 0.88, crest_c) * smoothstep(0.80, 0.98, micro_shadow);
                float quartz_glint = mica * crest_sun * (1.0 - smoothstep(5.0, 16.0, dist_m));

                float luma = dot(albedo, TERR_LUM);
                float luma_comp = clamp(pow(0.30 / max(luma, 0.025), 0.28), 0.82, 1.24);
                sand_col = mix(albedo, vec3(luma), 0.22 * sand_w) * mix(1.0, luma_comp, 0.55 * sand_w) * vec3(1.03, 1.005, 0.955);
                float crest_lift = mix(0.96, 1.05, crest_c);
                vec3 dune_hue = vec3(1.0 + 0.026 * dune_tint, 1.0 + 0.008 * dune_tint, 1.0 - 0.022 * dune_tint);
                vec3 trough_shadow_tint = mix(vec3(0.84, 0.80, 0.74), vec3(1.0), (micro_shadow - 0.78) * (1.0 / 0.22));
                sand_col *= mix(1.0, micro_mul, sand_w) * mix(1.0, micro_ao, sand_w)
                          * crest_lift * h_cavity * dune_hue * trough_shadow_tint;
                sand_col *= mix(vec3(1.0), vec3(1.035, 1.012, 0.965), sand_w * loose);
                sand_col += vec3(0.032, 0.028, 0.020) * quartz_glint;

                sand_rough = clamp(toksvig_r + 0.045 * loose - 0.025 * crest_sun - 0.020 * dune_crest
                                 - 0.15 * quartz_glint + 0.04 * (1.0 - micro_shadow), 0.34, 0.94);
                sand_f0 = vec3(0.018 + 0.014 * chip_hit + 0.026 * mica + 0.034 * quartz_glint);
                sand_f90 = vec3(0.46 + 0.12 * mica + 0.12 * crest_sun + 0.08 * chip_hit);
            }
            else
#endif
            {
                // Clean zero-loop fallback when beach LUTs are unbaked
                vec2 dune_slope;
                float dune_crest, dune_cavity, dune_tint;
                terr_beach_dunes(p_m, loose, px_m, dist_m, dune_slope, dune_crest, dune_cavity, dune_tint);
                vec3 b_grain = terr_field2_cubic(p.xy, 115.0, px);
                sand_slope = dune_slope + b_grain.yz * 0.055;
                h_cavity = dune_cavity;
                float luma = dot(albedo, TERR_LUM);
                sand_col = mix(albedo, vec3(luma), 0.18 * sand_w) * vec3(1.03, 1.005, 0.955)
                         * dune_cavity * (1.0 + 0.08 * b_grain.x);
                sand_rough = clamp(0.84 + 0.04 * loose - 0.02 * dune_crest, 0.42, 0.94);
                sand_f0 = vec3(0.022);
                sand_f90 = vec3(0.50);
            }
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
        // 2-step LUT POM + 2-tap directional slope + Voronoi crack LUT + Toksvig
        // dusty terracotta-ochre micro-PBR + pre-baked meadow grass carpet.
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

            float crack_w = (1.0 - smoothstep(6.0, 12.0, dist_m))
                          * (1.0 - smoothstep(0.005, 0.015, px_m))
                          * smoothstep(0.15, 0.45, dirt_w);

            // Near-ground 2-step macro POM + linear secant
            const float POM_DEPTH_DESERT_M = 0.032;
            float pom_fade = near_pom * smoothstep(0.05, 0.35, dirt_w);
            vec2 p_pom_m = p_m;
            if (pom_fade > 0.001)
            {
                const float INV_STEPS = 0.5;
                vec2 step_m = pom_ray_m * (POM_DEPTH_DESERT_M * pom_fade * INV_STEPS);
                float dv, db;
                float prev_l = 1.0, cur_l = 1.0;
                float prev_h = terr_desert_macro_h(p_pom_m, loose, packed, dv, db);
                float cur_h = prev_h;
                vec2 prev_p = p_pom_m, cur_p = p_pom_m;
                for (int s = 0; s < 2; s++)
                {
                    if (cur_h >= cur_l)
                        break;
                    prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                    cur_l -= INV_STEPS; cur_p += step_m;
                    cur_h = terr_desert_macro_h(cur_p, loose, packed, dv, db);
                }
                float before = prev_l - prev_h;
                float after = cur_h - cur_l;
                float denom = before + after;
                float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
                p_pom_m = mix(prev_p, cur_p, wt);
            }

            float vein_c, crack_c, h_base;
            float h_c = terr_desert_height(p_pom_m, loose, packed0, packed, px_m, crack_w,
                                           vein_c, crack_c, h_base);

            // Fast 2-tap directional slope (skips crack LUT on FD taps when crack_c == 0)
            float eps_m = clamp(px_m * 0.70, 0.0045, 0.050);
            float dv0, dc0, db0;
            float fd_crack_w = (crack_c > 0.001) ? crack_w : 0.0;
            float h_px = terr_desert_height(p_pom_m + TERR_DIR0 * eps_m, loose, packed0, packed, px_m, fd_crack_w,
                                            dv0, dc0, db0);
            float h_py = terr_desert_height(p_pom_m + TERR_DIR1 * eps_m, loose, packed0, packed, px_m, fd_crack_w,
                                            dv0, dc0, db0);
            vec2 dh_dir = vec2(h_px - h_c, h_py - h_c) * (POM_DEPTH_DESERT_M / eps_m);
            vec2 bed_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.25;

            h_cavity = clamp(0.92 + 0.65 * (h_c - h_base), 0.72, 1.06);

            vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
            vec2 q = p_pom_wu + vec2(0.44, -0.68) * p.z;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uvec2 gm_slots = terr_lut_ground_micro_slots();
            if (gm_slots.x != 0u)
            {
                vec2 uv_gm = q * 2.0;
                float du_gm = px * 2.0;
                vec4 gmn = textureGrad(hit_textures[gm_slots.x], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                vec4 gmo = textureGrad(hit_textures[gm_slots.y], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                float fa_x = gmn.a * 2.0 - 1.0;
                float mixDust = smoothstep(-0.36, 0.50, terr_val2(q * 4.9) + 0.34 * fa_x);
                float amp = mix(0.72, 0.90 + 0.24 * mixDust, sand);
                dirt_slope = bed_slope + terr_decode_slope(gmn.rgb) * amp;

                float micro_ao = gmo.r;
                float toksvig_r = gmo.g;
                float quartz_fleck = clamp(gmo.b * (0.65 + 0.45 * sand), 0.0, 1.0);
                float micro_mul = mix(0.25, 1.75, gmo.a);
                float silt = smoothstep(-0.69, 0.80, mineral + 0.24 * fa_x);
                float crest_w = smoothstep(0.46, 0.80, h_c) * sand;

                dirt_col = albedo * micro_mul * micro_ao;
                dirt_col *= mix(vec3(0.94, 0.93, 0.89), vec3(1.04, 1.02, 0.98), sand);
                dirt_col *= mix(vec3(1.0), vec3(1.10, 1.04, 0.96), crest_w * 0.65);
                dirt_col *= mix(vec3(1.02, 0.96, 0.90), vec3(0.95, 0.99, 1.02), silt * 0.48);
                dirt_col *= h_cavity * mix(1.0, 0.86, vein_c) * mix(1.0, 0.84, crack_c);
                dirt_col += vec3(0.052, 0.036, 0.019) * quartz_fleck * (0.50 + 0.50 * h_cavity);

                dirt_rough = clamp(mix(toksvig_r + 0.03, toksvig_r - 0.05, packed) + 0.02 * crack_c,
                                   0.78, 0.92);
                dirt_f0 = vec3(mix(0.018, 0.023, packed) + 0.005 * quartz_fleck);
                dirt_f90 = vec3(mix(0.32, 0.40, packed));
            }
            else
#endif
            {
                // Clean 1-band fallback when ground micro LUT is unbaked
                vec3 fa = terr_field2_cubic(q, 38.0, px);
                dirt_slope = bed_slope + fa.yz * 0.08;
                dirt_col = albedo * clamp(1.0 + 0.10 * fa.x, 0.82, 1.18) * h_cavity * mix(1.0, 0.86, vein_c);
                dirt_rough = clamp(mix(0.89, 0.81, packed), 0.78, 0.92);
                dirt_f0 = vec3(mix(0.018, 0.023, packed));
                dirt_f90 = vec3(mix(0.32, 0.40, packed));
            }
        }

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
                const float INV_STEPS = 0.5;
                vec2 step_m = pom_ray_m * (POM_DEPTH_FOREST_M * pom_fade * INV_STEPS);
                float prev_l = 1.0, cur_l = 1.0;
                float prev_h = h_c, cur_h = h_c;
                vec2 prev_p = p_pom_m, cur_p = p_pom_m;
                for (int s = 0; s < 2; s++)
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
        // =========================================================================
        max_slope = 0.50;
        const float POM_DEPTH_SNOW_M = 0.030;
        float pom_fade = near_pom;
        vec2 p_pom_m = p_m;
        float h_base;
        float h_c = terr_snow_height(p_pom_m, px_m, h_base);
        if (pom_fade > 0.001)
        {
            const float INV_STEPS = 0.5;
            vec2 step_m = pom_ray_m * (POM_DEPTH_SNOW_M * pom_fade * INV_STEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 2; s++)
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

                snow_col *= mix(vec3(1.0), vec3(0.68, 0.74, 0.84), d_eff);
                snow_col *= mix(1.0, 1.09, r_eff * (1.0 - 0.65 * d_eff));
                packed = clamp(packed + 0.52 * s_eff, 0.0, 1.0);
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
        // BIOME 4 — VOLCANIC (d20): 2-step LUT POM + 2-tap slope + analytical cavity
        // =========================================================================
        max_slope = 0.54;
        const float POM_DEPTH_VOLC_M = 0.028;
        float pom_fade = near_pom;
        vec2 p_pom_m = p_m;
        float pit_c, h_base;
        float h_c = terr_volcanic_height(p_pom_m, px_m, pit_c, h_base);
        if (pom_fade > 0.001)
        {
            const float INV_STEPS = 0.5;
            vec2 step_m = pom_ray_m * (POM_DEPTH_VOLC_M * pom_fade * INV_STEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 2; s++)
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

vec4 cliff_band(vec3 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.27, 0.92, px * rate);
    if (w <= 0.0)
        return vec4(0.0);
    vec3 q = p * rate;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = terr_lut_noise_slot();
    if (nslot != 0u)
    {
        float iz = floor(q.z);
        float fz = fract(q.z);
        float uz = fz * fz * (3.0 - 2.0 * fz);
        float duz = 6.0 * fz * (1.0 - fz);
        const float INV_P = 1.0 / 32.0;
        vec2 uv0 = (q.xy + iz * vec2(17.0, 31.0)) * INV_P;
        vec2 uv1 = uv0 + vec2(17.0 * INV_P, 31.0 * INV_P);
        float d = px * rate * INV_P;
        vec3 s0 = textureGrad(hit_textures[nslot], uv0, vec2(d, 0.0), vec2(0.0, d)).rgb;
        vec3 s1 = textureGrad(hit_textures[nslot], uv1, vec2(d, 0.0), vec2(0.0, d)).rgb;
        float val = mix(s0.x, s1.x, uz);
        vec3 grad = vec3(mix(s0.yz, s1.yz, uz), duz * (s1.x - s0.x));
        return w * vec4(val, grad);
    }
#endif
    vec3 ph = q * 1.7 + q.yzx * 0.9;
    vec3 s = sin(ph);
    vec3 c = cos(ph);
    float val = (s.x + s.y + s.z) * (1.0 / 3.0);
    vec3 grad = (c * 1.7 + c.zxy * 0.9) * (1.0 / 3.0);
    return w * vec4(val, grad);
}

vec4 cliff_grain(vec3 p, float rate, float px, mat3 basis)
{
    vec4 g = cliff_band(basis * p, rate, px);
    return vec4(g.x, transpose(basis) * g.yzw);
}

// Analytical world-space procedural cliff & ice wall PBR.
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

        float grain_x = 0.0, grit_x = 0.0, sand_x = 0.0;
        vec3 micro_slope = vec3(0.0);
        float toksvig_r = rough;
        bool use_toksvig_r = false;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uvec2 rm_slots = terr_lut_rock_micro_slots();
        if (rm_slots.x != 0u)
        {
            vec3 tw = pow(max(abs(bn) - 0.20, 0.0), vec3(4.0));
            tw /= max(tw.x + tw.y + tw.z, 1.0e-5);
            const float UV_SCALE = 4.0;
            float d = px * UV_SCALE;
            vec2 gx = vec2(d, 0.0);
            vec2 gy = vec2(0.0, d);
            toksvig_r = 0.0;
            if (tw.x > 0.02)
            {
                vec2 uv = p.yz * UV_SCALE;
                vec4 nt = textureGrad(hit_textures[rm_slots.x], uv, gx, gy);
                vec4 ot = textureGrad(hit_textures[rm_slots.y], uv, gx, gy);
                vec2 sl = terr_decode_slope(nt.rgb);
                micro_slope += tw.x * vec3(0.0, sl.x, sl.y);
                grain_x += tw.x * (nt.a * 2.0 - 1.0);
                grit_x += tw.x * (ot.r * 2.0 - 1.0);
                toksvig_r += tw.x * ot.g;
            }
            if (tw.y > 0.02)
            {
                vec2 uv = (p.xz + vec2(0.13, -0.07)) * UV_SCALE;
                vec4 nt = textureGrad(hit_textures[rm_slots.x], uv, gx, gy);
                vec4 ot = textureGrad(hit_textures[rm_slots.y], uv, gx, gy);
                vec2 sl = terr_decode_slope(nt.rgb);
                micro_slope += tw.y * vec3(sl.x, 0.0, sl.y);
                grain_x += tw.y * (nt.a * 2.0 - 1.0);
                grit_x += tw.y * (ot.r * 2.0 - 1.0);
                toksvig_r += tw.y * ot.g;
            }
            if (tw.z > 0.02)
            {
                vec2 uv = (p.xy + vec2(-0.11, 0.17)) * UV_SCALE;
                vec4 nt = textureGrad(hit_textures[rm_slots.x], uv, gx, gy);
                vec4 ot = textureGrad(hit_textures[rm_slots.y], uv, gx, gy);
                vec2 sl = terr_decode_slope(nt.rgb);
                micro_slope += tw.z * vec3(sl.x, sl.y, 0.0);
                grain_x += tw.z * (nt.a * 2.0 - 1.0);
                grit_x += tw.z * (ot.r * 2.0 - 1.0);
                toksvig_r += tw.z * ot.g;
            }
            sand_x = grain_x;
            use_toksvig_r = true;
        }
        else
#endif
        {
            // Compact 1-band fallback when rock micro LUT is unbaked
            vec4 gr = cliff_grain(p, 48.0, px, transpose(basis));
            grain_x = gr.x;
            grit_x = gr.x * 0.5;
            sand_x = gr.x * 0.5;
            micro_slope = gr.yzw * 0.25;
        }

        float seam_c = chip.x + 0.47 * fracture.x + 0.22 * grain_x;
        float cut = (1.0 - smoothstep(0.015, 0.14, abs(seam_c))) * smoothstep(-0.16, 0.61, chip.x + 0.47 * fracture.x);
        cut *= 1.0 - smoothstep(0.024, 0.128, px);
        slope += 0.136 * chip.yzw + micro_slope * 0.46
               + (2.0 * smoothstep(-0.10, 0.10, seam_c) - 1.0) * chip.yzw * (0.38 * cut);
        gain += 0.107 * chip.x + 0.18 * grain_x + 0.09 * grit_x - 0.30 * cut;
        rough = (use_toksvig_r && !ice)
            ? clamp(max(rough, toksvig_r) + 0.08 * cut, 0.22, 0.96)
            : (rough + 0.067 * grain_x + 0.08 * cut);

        if (profile == 1 && !ice)
        {
            vec3 bed = vec3(0.57, 0.70, 1.87);
            vec4 layer = cliff_band((p + 0.058 * fracture.x + 0.014 * chip.x) * bed, 4.7, px);
            float seam = layer.x + 0.31 * shelf.x + 0.17 * chip.x + 0.065 * grain_x;
            float wear = smoothstep(-0.27, 0.49, 0.50 * fracture.x + 0.42 * chip.x + 0.37 * grain_x);
            float notch = 1.0 - smoothstep(0.005, 0.17, abs(seam));
            slope += (2.0 * smoothstep(-0.118, 0.118, seam) - 1.0) * layer.yzw * bed * (0.15 * notch * wear);
            gain += 0.125 * layer.x - 0.24 * notch * wear;
            float vein = chip.x + 0.38 * grain_x + 0.18 * grit_x;
            float rind = (1.0 - smoothstep(0.015, 0.18, abs(vein))) * smoothstep(-0.27, 0.52, fracture.x);
            slope += micro_slope * 0.42;
            slope += (2.0 * smoothstep(-0.116, 0.116, vein) - 1.0) * rind * (0.17 * chip.yzw + 0.06 * micro_slope);
            gain += 0.134 * chip.x + 0.085 * grit_x + 0.15 * sand_x - 0.145 * rind;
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
