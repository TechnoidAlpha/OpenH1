// TERRAIN_PBR.GLSL
//
// Unified Data-Driven Outdoor Terrain & Cliff PBR Evaluator (Wave 51A):
//   - XGPU_SCENERY_FAMILY_TERRAIN = 5u  (archetypes 0..6)
//   - XGPU_SCENERY_FAMILY_CLIFF   = 7u  (archetypes 0..6)
//
// Consumes load-time seamless tileable LUTs baked ONCE by lt2_surface_bake_terrain.comp
// and published in PbrMaterials[4095]:
//   - TERR_LUT_NOISE        (512^2 RGBA16F, box mips):   P=32 periodic noise + analytical gradient
//   - TERR_LUT_VORONOI      (512^2 RGBA16F, box mips):   P=12 periodic Voronoi cracks/grains
//   - TERR_LUT_BEACH_RIPPLE (512^2 RGBA16F, box mips):   4.0m wind ripples + exact slope + 4-step shadow
//   - TERR_LUT_BEACH_MICRO  (512^2 Toksvig norm+ORM):    0.5wu coastal mineral sand + sub-cm flecks
//   - TERR_LUT_GROUND_MICRO (512^2 Toksvig norm+ORM):    0.5wu desert silt/loam/mud + grit + gravel
//   - TERR_LUT_TURF_MICRO   (512^2 Toksvig norm+ORM):    1.0wu root-thatch + swept meadow grass blades
//   - TERR_LUT_ROCK_MICRO   (512^2 Toksvig norm+ORM):    0.25wu chiseled rock/basalt mineral grain
//   - TERR_LUT_SNOW_MICRO   (512^2 Toksvig norm+ORM):    4.0m sastrugi ripples + horizon occ + snow grain
//   - TERR_LUT_CLIFF_STRATA (512^2 Toksvig norm+ORM):    2.0wu horizontal bedding shelves + vertical joints
//
// Terrain Archetypes (matching xgpu_vulkan_scenery.h XGPU_SCENERY_TERRAIN_*):
//   0 = BEACH_SAND     (b30: waterline porosity darkening + thin-film wet sand -> rippled dry dunes + coastal turf)
//   1 = DESERT_HARDPAN (bloodgulch, a50, d40: windblown silt, alkali hardpan, clay fissures, dusty Oren-Nayar, straw hills)
//   2 = FOREST_LOAM    (a30, beavercreek, c10 moss: organic damp loam/thatch + lush mossy meadow carpet)
//   3 = SNOW_DRIFT     (b40/c40 cmap, sidewinder ground: Toksvig sastrugi + cyan SSS + glints + exposed rock + snow tracks)
//   4 = VOLCANIC_ASH   (d20: fractured glassy basalt crust vs matte charcoal ash hollows)
//   5 = GLACIAL_ICE    (sidewinder ice, b40/c40 ice: mirror clearcoat over 2-layer parallax blue-cyan fractures + frost)
//   6 = SWAMP_MUD      (c10 swamp, a30 riverbed: saturated organic mud, hollow darkening & mirror stagnant puddles)
//
// Cliff Archetypes (matching xgpu_vulkan_scenery.h XGPU_SCENERY_CLIFF_*):
//   0 = COASTAL_SANDSTONE (b30 cliffs: warm coastal sandstone + wet waterline base)
//   1 = SANDSTONE         (a50, bloodgulch: world-Z stratified desert sandstone + dusty ledges)
//   2 = GRANITE_SLATE     (a30, beavercreek: weathered alpine granite/slate + mossy ledges)
//   3 = SNOW_ROCK         (b40_cliff_wall: dark fractured alpine rock + snow/frost cap on upward ledges)
//   4 = BASALT            (d20 cliffs: dark fractured volcanic basalt + ash ledges)
//   5 = CLIFF_ICE         (sidewinder cliff: glacial blue-ice wall with internal fractures + snow-ledge cap)
//   6 = SNOW_LEDGE        (b40_cliff_snow: wind-sculpted sastrugi snowbank + rock peeks on sheer undercuts)

#ifndef TERRAIN_PBR_GLSL
#define TERRAIN_PBR_GLSL

#ifdef LT2_COMMON_GLSL
#include "lt2_surface_sim.glsl"
#endif

#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN 5u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_CLIFF
#define PT_MAT_SCENERY_FAMILY_CLIFF   7u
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

uvec2 terr_lut_snow_micro_slots()
{
    if (!terr_lut_ready())
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(TERR_LUT_MAT_ID, 7u) >> 16u;
    uint os = PBR_MAT_WORD(TERR_LUT_MAT_ID, 8u) & 0xFFFFu;
    return (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES) ? uvec2(ns, os) : uvec2(0u);
}

uvec2 terr_lut_cliff_strata_slots()
{
    if (!terr_lut_ready())
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(TERR_LUT_MAT_ID, 8u) >> 16u;
    uint os = PBR_MAT_WORD(TERR_LUT_MAT_ID, 9u) & 0xFFFFu;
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
// Wind-aligned basis for sastrugi snow drifts (30 deg rotation)
const vec2 TERR_SNOW_R0 = vec2(0.8660254, -0.5);
const vec2 TERR_SNOW_R1 = vec2(0.5, 0.8660254);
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

// Universal 2-octave world-space macro tiling breakup (~3.6m + ~19.2m from baked NOISE LUT).
// Breaks up 2001 256x256 wallpaper repetition across 100m spans while preserving Bungie's palette.
// Returns: x = broad macro [-1,1], y = mid-scale [-1,1], z = moisture/frost/dust [0,1], w = albedo_mul [0.90,1.10].
vec4 terr_macro_breakup(vec2 p_m)
{
    float mid = terr_val2(p_m * 0.28 + vec2(1.7, -3.1));
    float mac = terr_val2((TERR_SPIN * p_m) * 0.052 + vec2(-4.3, 2.9));
    float accum = clamp(0.50 + 0.34 * mac + 0.24 * mid, 0.0, 1.0);
    float mul = clamp(1.0 + 0.055 * mac + 0.038 * mid, 0.90, 1.10);
    return vec4(mac, mid, accum, mul);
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

// Deterministic integer cell hash for world-space pebbles/shells & band-limited snow micro-glints.
uint terr_cell_hash(ivec2 cell, uint seed)
{
    uint h = uint(cell.x) * 1664525u + uint(cell.y) * 1013904223u + seed * 374761393u;
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    return h ^ (h >> 16u);
}

// Footprint-band-limited stochastic ice-crystal micro-glints for snow & frosted ledges.
// Strictly Nyquist-filtered by pixel footprint px_m and distance dist_m so near-to-mid snow
// sparkles crisply under sun/flashlight/plasma while smoothly vanishing with distance (zero fizz!).
float terr_snow_glint_band(vec2 p_m, vec3 v, float freq, float px_m, float crust, uint seed)
{
    float aa = 1.0 - smoothstep(0.10, 0.34, px_m * freq);
    if (aa <= 0.001)
        return 0.0;
    vec2 q = p_m * freq;
    ivec2 cell = ivec2(floor(q));
    uint h0 = terr_cell_hash(cell, seed);
    float prob = float(h0 & 0xFFFFu) * (1.0 / 65535.0);
    float thresh = mix(0.935, 0.865, crust);
    if (prob < thresh)
        return 0.0;

    uint h1 = h0 * 747796405u + 2891336453u;
    vec2 shift = vec2(float(h1 & 0xFFu), float((h1 >> 8u) & 0xFFu)) * (1.0 / 255.0) - 0.5;
    vec2 dv = fract(q) - 0.5 - 0.56 * shift;
    float r2 = dot(dv, dv);
    float spot = exp(-30.0 * r2);
    if (spot <= 0.01)
        return 0.0;

    // Smooth deterministic crystal facet orientation -> catches real light & view smoothly
    vec2 tilt = (vec2(float((h1 >> 16u) & 0xFFu), float((h1 >> 24u) & 0xFFu)) * (1.0 / 255.0) - 0.5) * 0.90;
    vec3 n_c = normalize(vec3(tilt.x, tilt.y, 1.0));
    vec3 h_v = normalize(v + vec3(0.0, 0.0, 0.92));
    float spec = pow(max(dot(n_c, h_v), 0.0), 8.0);
    float bright = (prob - thresh) / max(1.0 - thresh, 0.01);
    return clamp(spot * spec * (0.45 + 0.55 * bright) * aa, 0.0, 1.0);
}

float terr_snow_glint(vec2 p_m, vec3 v, float px_m, float dist_m, float crust)
{
    float dist_fade = 1.0 - smoothstep(5.5, 16.5, dist_m);
    if (dist_fade <= 0.001)
        return 0.0;
    float g0 = terr_snow_glint_band(TERR_SPIN * p_m, v, 16.5, px_m, crust, 811u);
    float g1 = terr_snow_glint_band(TERR_LAND_ROT * p_m + vec2(2.3, -1.7), v, 8.2, px_m, crust, 947u) * 0.72;
    return clamp(max(g0, g1) * dist_fade, 0.0, 1.0);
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

// ---- Archetype 1 (DESERT_HARDPAN) sculpted heightfield in meters ----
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

// ---- Archetype 0 (BEACH_SAND) mid-scale wind swells (~1.9m) & macro beach berms (~7.4m) ----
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

// Smooth handoff between foreground 3D grass carpet (0-20m) and mid-far meadow hills (22-44m+).
// grass_biome: 0 = BEACH (b30 coastal turf), 1 = DESERT (Blood Gulch straw hills), 2 = FOREST/SWAMP (a30/c10 emerald moss).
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

// Evaluate one domain-warped world-space layer of sparse organic beach pebbles & scalloped shell chips.
// Returns vec4(hit, luma_mul, rim_ao, shell_flag); out_slope is world-space tangent slope.
vec4 terr_beach_world_chip_layer(vec2 p_m, mat2 basis, float freq, float cover, uint seed, out vec2 out_slope)
{
    out_slope = vec2(0.0);
    vec2 q = (basis * p_m) * freq;
    ivec2 cell = ivec2(floor(q));
    uint h0 = terr_cell_hash(cell, seed);
    float r = float(h0 & 0xFFFFu) * (1.0 / 65535.0);
    float exists = smoothstep(r, r + 0.10, cover);
    if (exists <= 0.001)
        return vec4(0.0);

    uint h1 = h0 * 747796405u + 2891336453u;
    uint h2 = h1 * 1597334677u + 1442695041u;
    float f = float((h0 >> 16u) & 0xFFFFu) * (1.0 / 65535.0);
    float rad = 0.055 + 0.105 * f * f;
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
    float luma_mul = (is_shell > 0.5)
        ? mix(1.12, 1.38, (mineral - 0.56) * (1.0 / 0.44))
        : mix(0.62, 0.94, mineral * (1.0 / 0.56));
    return vec4(hit, luma_mul, rim, is_shell);
}

// Unified Toksvig snow-surface evaluator shared by SNOW_DRIFT terrain and SNOW_LEDGE cliffs.
// Samples baked SNOW_MICRO (4.0m sastrugi + horizon occlusion + crystalline crust variance) with
// 2-step close-range POM, cool cyan-blue SSS wrap, and footprint-band-limited ice-crystal glints.
void terr_eval_snow_surface(vec2 p_m, vec2 pom_ray_m, vec3 v, float px_m, float dist_m,
                            float near_pom, vec3 albedo, vec4 macro,
                            out vec3 out_col, out vec2 out_slope, out float out_rough,
                            out vec3 out_f0, out vec3 out_f90)
{
    vec2 t_m = vec2(dot(p_m, TERR_SNOW_R0), dot(p_m, TERR_SNOW_R1));
    // Gentle low-frequency warp eliminates any visible 4.0m periodicity across wide snow canyons
    vec2 warp = vec2(terr_val2(p_m * 0.042 + vec2(3.1, -2.7)),
                     terr_val2(p_m * 0.042 + vec2(-1.9, 4.3)));
    const float INV_TILE_M = 0.25; // 4.0m seamless sastrugi tile
    vec2 uv_s = t_m * INV_TILE_M + warp * 0.13;

    vec2 slope = vec2(0.0);
    float h_s = 0.50;
    float sh_ao = 0.90;
    float toksvig_r = 0.64;
    float crust_tex = 0.45;
    float snow_mul = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 sm_slots = terr_lut_snow_micro_slots();
    if (sm_slots.x != 0u)
    {
        const float POM_DEPTH_SNOW_M = 0.032;
        if (near_pom > 0.001)
        {
            vec2 ray_t = vec2(dot(pom_ray_m, TERR_SNOW_R0), dot(pom_ray_m, TERR_SNOW_R1));
            vec2 step_uv = ray_t * (POM_DEPTH_SNOW_M * near_pom * 0.5 * INV_TILE_M);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = textureLod(hit_textures[sm_slots.x], uv_s, 0.0).a;
            float cur_h = prev_h;
            vec2 prev_u = uv_s, cur_u = uv_s;
            for (int s = 0; s < 2; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_u = cur_u;
                cur_l -= 0.5; cur_u += step_uv;
                cur_h = textureLod(hit_textures[sm_slots.x], cur_u, 0.0).a;
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            uv_s = mix(prev_u, cur_u, wt);
        }

        float du = px_m * INV_TILE_M;
        vec4 sn = textureGrad(hit_textures[sm_slots.x], uv_s, vec2(du, 0.0), vec2(0.0, du));
        vec4 so = textureGrad(hit_textures[sm_slots.y], uv_s, vec2(du, 0.0), vec2(0.0, du));
        vec2 sl_t = terr_decode_slope(sn.rgb);
        slope = sl_t.x * TERR_SNOW_R0 + sl_t.y * TERR_SNOW_R1;
        h_s = sn.a;
        sh_ao = clamp(so.r, 0.46, 1.0);
        toksvig_r = clamp(so.g, 0.38, 0.88);
        crust_tex = so.b;
        snow_mul = mix(0.25, 1.75, so.a);
    }
    else
#endif
    {
        vec3 f_fb = terr_field2_cubic(t_m, 1.6, px_m);
        slope = (f_fb.y * TERR_SNOW_R0 + f_fb.z * TERR_SNOW_R1) * 0.08;
        h_s = clamp(0.5 + 0.25 * f_fb.x, 0.0, 1.0);
        sh_ao = clamp(0.84 + 0.14 * f_fb.x, 0.60, 1.0);
        crust_tex = clamp(0.5 + 0.4 * f_fb.x, 0.0, 1.0);
    }

    // Wind-compacted crust vs soft powdery drift macro contrast
    float ice_hue = smoothstep(0.02, 0.12, albedo.b - albedo.r * 1.02);
    float crust = clamp(0.52 * crust_tex + 0.42 * macro.z + 0.35 * ice_hue, 0.0, 1.0);
    float glint = terr_snow_glint(p_m, v, px_m, dist_m, crust);

    // Cool cyan-blue subsurface scattering wrap in wind-carved troughs & horizon self-shadowing
    float trough = clamp((1.0 - sh_ao) * 1.45 + max(0.0, 0.48 - h_s) * 0.70, 0.0, 1.0);
    vec3 sss_tint = mix(vec3(1.01, 1.015, 1.02), vec3(0.76, 0.88, 1.00), trough * 0.72);
    vec3 crust_tint = mix(vec3(1.01, 1.01, 1.015), vec3(0.94, 0.98, 1.04), crust * 0.48);

    out_col = albedo * snow_mul * macro.w * sss_tint * crust_tint;
    // Gentle luminous crystal sparkle lift under indirect sky bounce; main sparkle comes from low-roughness F0
    out_col += vec3(0.032, 0.042, 0.056) * glint;
    out_slope = slope * mix(1.08, 0.72, crust);
    out_rough = clamp(mix(max(toksvig_r, 0.70), min(toksvig_r, 0.48), crust)
                    + 0.04 * (macro.y * 0.5) - 0.34 * glint, 0.16, 0.86);
    out_f0 = vec3(clamp(mix(0.032, 0.052, crust) + 0.075 * glint, 0.030, 0.135));
    out_f90 = vec3(clamp(mix(0.70, 0.86, crust) + 0.08 * glint, 0.70, 0.94));
}

// Unified glacial ice evaluator (shared by GLACIAL_ICE terrain and CLIFF_ICE walls):
// Mirror-crisp clearcoat over two refracted parallax-offset internal blue-cyan fracture vein layers.
void terr_eval_glacial_ice(vec2 p_m, vec3 v, float px_m, float dist_m, vec3 albedo, vec4 macro,
                           out vec3 out_col, out vec2 out_slope, out float out_rough,
                           out vec3 out_f0, out vec3 out_f90)
{
    // Refracted ray inside glacial ice (IOR = 1.31)
    vec2 refr_xy = -(v.xy / max(max(v.z, 0.38), 0.38)) * (1.0 / 1.31);
    float rlen = length(refr_xy);
    if (rlen > 1.6)
        refr_xy *= (1.6 / rlen);

    float vein_deep = 0.0;
    float vein_mid = 0.0;
    float cloud_depth = 0.5;
    float frac_aa = 1.0 - smoothstep(0.015, 0.085, px_m);

    vec2 p_d1 = p_m + refr_xy * 0.085;
    vec2 p_d2 = p_m + refr_xy * 0.230;
    cloud_depth = 0.5 + 0.5 * terr_val2((TERR_SPIN * p_d1) * 0.85 + vec2(2.1, -3.4));

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint vslot = terr_lut_voronoi_slot();
    if (vslot != 0u && frac_aa > 0.001)
    {
        vec2 w1 = 0.18 * vec2(terr_val2(p_d1 * 1.4), terr_val2(p_d1 * 1.4 + vec2(5.3, -2.7)));
        float e1 = textureLod(hit_textures[vslot], (p_d1 * 1.35 + w1) * (1.0 / 12.0), 0.0).r;
        float e2 = textureLod(hit_textures[vslot], ((TERR_LAND_ROT * p_d2) * 0.78 + w1 * 0.6) * (1.0 / 12.0), 0.0).r;
        vein_mid  = exp(-pow(e1 / 0.028, 2.0)) * frac_aa;
        vein_deep = exp(-pow(e2 / 0.042, 2.0)) * frac_aa;
    }
#endif

    // Subtle surface skate/glaze normal & wind-dusted frost patches from SNOW_MICRO
    vec2 surf_slope = vec2(0.0);
    float frost_tex = 0.0;
    float frost_r = 0.52;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 sm_slots = terr_lut_snow_micro_slots();
    if (sm_slots.x != 0u)
    {
        vec2 uv_f = (TERR_SPIN * p_m) * 0.25;
        float du = px_m * 0.25;
        vec4 sn = textureGrad(hit_textures[sm_slots.x], uv_f, vec2(du, 0.0), vec2(0.0, du));
        vec4 so = textureGrad(hit_textures[sm_slots.y], uv_f, vec2(du, 0.0), vec2(0.0, du));
        surf_slope = transpose(TERR_SPIN) * terr_decode_slope(sn.rgb) * 0.24;
        frost_tex = so.b;
        frost_r = so.g;
    }
#endif

    // Wind-blown frost dusting concentrates softly in macro patches while leaving clear mirror pools
    float frost = smoothstep(0.46, 0.86, 0.62 * macro.z + 0.38 * frost_tex) * 0.62;
    float glint = terr_snow_glint(p_m, v, px_m, dist_m, 0.65) * (0.25 + 0.75 * frost);

    // Deep sapphire-cyan internal absorption + glowing pale-cyan parallax fracture veins
    vec3 deep_tint = mix(vec3(0.56, 0.84, 1.00), vec3(0.84, 0.94, 1.02), cloud_depth * 0.65);
    vec3 col = albedo * macro.w * deep_tint;
    col = mix(col, vec3(0.28, 0.62, 0.86) * max(dot(albedo, TERR_LUM), 0.18) * 1.45, vein_deep * 0.58);
    col = mix(col, vec3(0.76, 0.92, 1.00), vein_mid * 0.42);
    col = mix(col, mix(albedo, vec3(0.82, 0.90, 0.98), 0.45), frost * 0.55);
    col += vec3(0.03, 0.04, 0.05) * glint;

    out_col = clamp(col, 0.0, 1.0);
    out_slope = surf_slope * mix(0.42, 1.15, frost);
    // Clear glacial glaze stays mirror-crisp (0.07..0.14); frost-dusted zones roughen smoothly (0.34..0.58)
    out_rough = clamp(mix(0.08 + 0.05 * cloud_depth, max(0.36, frost_r * 0.78), frost) - 0.12 * glint, 0.06, 0.68);
    // Physical water-ice Fresnel (IOR 1.31 -> F0 ~ 0.018..0.026) with crisp grazing clearcoat reflection
    out_f0 = vec3(clamp(mix(0.022, 0.036, frost) + 0.04 * glint, 0.018, 0.085));
    out_f90 = vec3(mix(0.92, 0.78, frost));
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

// quality: 2 = primary G-buffer (Toksvig LUT micro-PBR + macro breakup + archetype light transport),
//          1 = secondary RT bounce (lightweight fast physical bounce),
//          0 = passthrough.
// blend_a: Halo's authored base.a blend mask (e.g. 1.0 = sand/dirt/snow, 0.0 = grass/rock; 1.0 on non-blended)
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
    vec4 macro = terr_macro_breakup(p_m);

    // Lightweight single-step path for secondary RT bounces (wavefront / SER BSP hits)
    if (quality == 1)
    {
        vec3 b1 = terr_field2(p.xy, 8.0, px);
        vec2 slope = b1.yz * 0.036;
        vec3 col = albedo * macro.w * clamp(1.0 + 0.045 * b1.x, 0.86, 1.15);
        float r = 0.86;
        vec3 f0 = vec3(0.022);
        vec3 f90 = vec3(0.42);

        if (biome == 0)
        {
            float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
            float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
            float z_sh = p.z + 0.04 * macro.x;
            float shore_wet = (1.0 - smoothstep(-0.02, 0.44, z_sh)) * smoothstep(-1.4, -0.10, p.z) * sand_w;
            float luma = dot(col, TERR_LUM);
            vec3 sand_c = mix(col, vec3(luma), 0.08) * vec3(1.05, 1.02, 0.96);
            sand_c *= mix(vec3(1.0), vec3(0.56, 0.58, 0.62), shore_wet);
            vec3 grass_c = col * vec3(0.62, 1.00, 0.44);
            col = mix(grass_c, sand_c, sand_w);
            r = mix(0.92, mix(0.79, 0.24, shore_wet), sand_w);
            f0 = vec3(mix(0.010, mix(0.024, 0.036, shore_wet), sand_w));
            f90 = vec3(mix(0.10, mix(0.50, 0.84, shore_wet), sand_w));
        }
        else if (biome == 1)
        {
            float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
            float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
            vec3 grass_c = col * mix(vec3(0.50, 0.68, 0.34), vec3(0.58, 1.04, 0.36), smoothstep(14.0, 38.0, dist_m));
            col = mix(col, grass_c, grass_w);
            r = mix(0.88, 0.92, grass_w);
            f0 = vec3(mix(0.019, 0.010, grass_w));
            f90 = vec3(mix(0.32, 0.10, grass_w));
        }
        else if (biome == 2)
        {
            float moss_dom = smoothstep(0.015, 0.10, albedo.g - max(albedo.r, albedo.b) * 0.92);
            float moss_w = clamp(max(1.0 - a_clamped, moss_dom), 0.0, 1.0);
            r = mix(0.80, 0.92, moss_w);
            f0 = vec3(mix(0.025, 0.010, moss_w));
            f90 = vec3(mix(0.44, 0.11, moss_w));
        }
        else if (biome == 3)
        {
            col *= vec3(0.96, 0.99, 1.03);
            r = 0.58;
            f0 = vec3(0.042);
            f90 = vec3(0.78);
        }
        else if (biome == 5)
        {
            col *= vec3(0.76, 0.90, 1.02);
            r = 0.18;
            f0 = vec3(0.024);
            f90 = vec3(0.90);
        }
        else if (biome == 6)
        {
            float puddle = smoothstep(0.52, 0.72, -macro.x - 0.35 * macro.y) * smoothstep(0.82, 0.95, fn.z);
            col *= mix(vec3(0.86, 0.87, 0.84), vec3(0.46, 0.49, 0.44), puddle);
            r = mix(0.56, 0.07, puddle);
            f0 = vec3(mix(0.032, 0.020, puddle));
            f90 = vec3(mix(0.62, 0.90, puddle));
        }
        else
        {
            r = 0.82;
            f0 = vec3(0.034);
            f90 = vec3(0.48);
        }

        out_diffuse = clamp(mix(albedo, col, slope_fade), 0.0, 1.0);
        out_normal = terr_apply_slope(bn, fn, v, slope, slope_fade, 0.42);
        out_roughness = r;
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    // ---- Full primary G-buffer path (quality >= 2) ----
    float ndv = max(dot(v, fn), 0.0);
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
        // ARCHETYPE 0 — BEACH_SAND (b30 Silent Cartographer + CE beaches)
        // Physically continuous waterline porosity darkening & thin-film wet sheen
        // transitioning smoothly into wind-rippled dry sand + baked mineral grain.
        // =========================================================================
        float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
        float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
        float grass_w = 1.0 - sand_w;
        max_slope = 0.48;

        // Continuous wave-warped shoreline wetness (b30 ocean sits at world Z = 0.0 WU;
        // z in [-0.02, 0.44] WU = 0..1.35m capillary swash zone, zero abrupt synthetic bands).
        float z_shore = p.z + 0.048 * macro.x + 0.024 * macro.y;
        float shore_wet = (1.0 - smoothstep(-0.02, 0.44, z_shore))
                        * smoothstep(-1.45, -0.08, p.z) * sand_w;
        float shore_damp = (1.0 - smoothstep(0.18, 0.78, z_shore))
                         * smoothstep(-1.45, -0.08, p.z) * sand_w;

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
            loose *= (1.0 - 0.72 * shore_wet);
            float px_rip_m = mix(px_m, dist_m * 0.0018, 0.55);

            const float POM_DEPTH_BEACH_M = 0.024;
            float beach_view_fade = smoothstep(0.035, 0.14, ndv);
            float beach_pom_fade = (1.0 - smoothstep(14.0, 22.0, dist_m))
                                 * (1.0 - smoothstep(0.055, 0.118, px_rip_m))
                                 * slope_fade * beach_view_fade
                                 * smoothstep(0.02, 0.25, sand_w)
                                 * (1.0 - 0.65 * shore_wet);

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
                float rip_env = (0.08 + 0.92 * drift_patch) * mix(1.0, 0.20, shore_wet);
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
                sand_slope += dune_slope * mix(1.0, 0.35, shore_wet);

                h_cavity = clamp(clamp(0.96 + 0.26 * (h_c - 0.50), 0.88, 1.05) * dune_cavity, 0.86, 1.08);
                crest_c = clamp(crest_c + 0.12 * dune_crest, 0.0, 1.0);

                // Toksvig-mipmapped isotropic mineral sand grain (0.5wu tile)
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

                float gran_amp = mix(0.76, 1.18, loose) * mix(1.0, 0.32, shore_wet);
                sand_slope = mix(sand_slope + bm_slope * gran_amp, sand_slope * 0.35 + bm_slope, chip_hit);

                // Near-field world-space organic coastal pebbles & pale scalloped shell chips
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

                float crest_sun = smoothstep(0.50, 0.88, crest_c) * smoothstep(0.80, 0.98, micro_shadow) * (1.0 - shore_wet);
                float quartz_glint = mica * crest_sun * (1.0 - smoothstep(5.0, 16.0, dist_m));

                float luma = dot(albedo, TERR_LUM);
                float luma_comp = clamp(pow(0.30 / max(luma, 0.025), 0.28), 0.82, 1.24);
                sand_col = mix(albedo, vec3(luma), 0.22 * sand_w) * mix(1.0, luma_comp, 0.55 * sand_w) * vec3(1.03, 1.005, 0.955);
                float crest_lift = mix(0.96, 1.05, crest_c);
                vec3 dune_hue = vec3(1.0 + 0.026 * dune_tint, 1.0 + 0.008 * dune_tint, 1.0 - 0.022 * dune_tint);
                vec3 trough_shadow_tint = mix(vec3(0.84, 0.80, 0.74), vec3(1.0), (micro_shadow - 0.78) * (1.0 / 0.22));
                sand_col *= mix(1.0, micro_mul, sand_w) * mix(1.0, micro_ao, sand_w)
                          * crest_lift * h_cavity * dune_hue * trough_shadow_tint * macro.w;
                sand_col *= mix(vec3(1.0), vec3(1.035, 1.012, 0.965), sand_w * loose);
                sand_col += vec3(0.032, 0.028, 0.020) * quartz_glint;

                // Physical capillary porosity darkening (water fills pores -> higher absorption + richer chroma)
                vec3 wet_sand_col = pow(max(sand_col, vec3(0.001)), vec3(1.24)) * vec3(0.68, 0.67, 0.65);
                sand_col = mix(sand_col, mix(sand_col * 0.84, wet_sand_col, shore_wet), shore_damp);

                float dry_rough = clamp(toksvig_r + 0.045 * loose + 0.03 * (macro.x * 0.5)
                                      - 0.025 * crest_sun - 0.020 * dune_crest
                                      - 0.15 * quartz_glint + 0.04 * (1.0 - micro_shadow), 0.34, 0.94);
                // Thin-film wet swash sheen: textured micro-grain keeps wet sand organic, never plastic
                float wet_rough = clamp(0.18 + 0.14 * (1.0 - shore_wet) + 0.08 * (1.0 - micro_ao), 0.16, 0.42);
                sand_rough = mix(mix(dry_rough, dry_rough * 0.74, shore_damp * 0.65), wet_rough, shore_wet);
                sand_f0 = vec3(mix(0.018 + 0.014 * chip_hit + 0.026 * mica + 0.034 * quartz_glint,
                                   0.036, shore_wet));
                sand_f90 = vec3(mix(0.46 + 0.12 * mica + 0.12 * crest_sun + 0.08 * chip_hit,
                                    0.85, shore_wet));
            }
            else
#endif
            {
                vec2 dune_slope;
                float dune_crest, dune_cavity, dune_tint;
                terr_beach_dunes(p_m, loose, px_m, dist_m, dune_slope, dune_crest, dune_cavity, dune_tint);
                vec3 b_grain = terr_field2_cubic(p.xy, 115.0, px);
                sand_slope = dune_slope + b_grain.yz * 0.055;
                h_cavity = dune_cavity;
                float luma = dot(albedo, TERR_LUM);
                sand_col = mix(albedo, vec3(luma), 0.18 * sand_w) * vec3(1.03, 1.005, 0.955)
                         * dune_cavity * macro.w * (1.0 + 0.08 * b_grain.x);
                sand_col *= mix(vec3(1.0), vec3(0.58, 0.59, 0.62), shore_wet);
                sand_rough = mix(clamp(0.84 + 0.04 * loose - 0.02 * dune_crest, 0.42, 0.94), 0.24, shore_wet);
                sand_f0 = vec3(mix(0.022, 0.036, shore_wet));
                sand_f90 = vec3(mix(0.50, 0.84, shore_wet));
            }
        }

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
        // ARCHETYPE 1 — DESERT_HARDPAN (Blood Gulch, a50, d40, CE desert/canyon)
        // Windblown silt vs alkali hardpan, hairline clay fissures, warm dusty
        // Oren-Nayar retro-reflection, Toksvig GROUND_MICRO + meadow straw hills.
        // =========================================================================
        float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
        float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
        float dirt_w = 1.0 - grass_w;
        max_slope = 0.58;

        vec2 pl_m = TERR_LAND_ROT * p_m;
        vec3 dirt_col = albedo;
        vec2 dirt_slope = vec2(0.0);
        float dirt_rough = 0.88;
        vec3 dirt_f0 = vec3(0.019);
        vec3 dirt_f90 = vec3(0.32);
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
            // Warm Oren-Nayar dusty grazing retro-reflection (eliminates plastic rim on dry silt)
            float dusty_retro = 1.0 + 0.065 * pow(1.0 - ndv, 2.0) * sand;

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

                dirt_col = albedo * micro_mul * micro_ao * macro.w;
                dirt_col *= mix(vec3(0.94, 0.93, 0.89), vec3(1.04, 1.02, 0.98), sand);
                dirt_col *= mix(vec3(1.0), vec3(1.10, 1.04, 0.96), crest_w * 0.65);
                dirt_col *= mix(vec3(1.02, 0.96, 0.90), vec3(0.95, 0.99, 1.02), silt * 0.48);
                dirt_col *= h_cavity * mix(1.0, 0.86, vein_c) * mix(1.0, 0.84, crack_c) * dusty_retro;
                dirt_col += vec3(0.052, 0.036, 0.019) * quartz_fleck * (0.50 + 0.50 * h_cavity);

                dirt_rough = clamp(mix(toksvig_r + 0.04, toksvig_r - 0.04, packed)
                                 + 0.025 * crack_c + 0.03 * (macro.x * 0.5), 0.80, 0.94);
                dirt_f0 = vec3(mix(0.016, 0.022, packed) + 0.005 * quartz_fleck);
                dirt_f90 = vec3(mix(0.28, 0.38, packed));
            }
            else
#endif
            {
                vec3 fa = terr_field2_cubic(q, 38.0, px);
                dirt_slope = bed_slope + fa.yz * 0.08;
                dirt_col = albedo * macro.w * clamp(1.0 + 0.10 * fa.x, 0.82, 1.18)
                         * h_cavity * mix(1.0, 0.86, vein_c) * dusty_retro;
                dirt_rough = clamp(mix(0.90, 0.82, packed), 0.80, 0.94);
                dirt_f0 = vec3(mix(0.016, 0.022, packed));
                dirt_f90 = vec3(mix(0.28, 0.38, packed));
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
        // ARCHETYPE 2 — FOREST_LOAM (a30, beavercreek, c10 moss)
        // Toksvig-baked organic loam/pebble soil + lush mossy root-thatch meadow.
        // =========================================================================
        float moss_dom = smoothstep(0.015, 0.10, albedo.g - max(albedo.r, albedo.b) * 0.92);
        float moss_w = clamp(max(1.0 - a_clamped, moss_dom), 0.0, 1.0);
        max_slope = 0.52;

        vec3 soil_col = albedo;
        vec2 soil_slope = vec2(0.0);
        float soil_rough = 0.82;
        vec3 soil_f0 = vec3(0.025);
        vec3 soil_f90 = vec3(0.46);
        float h_cavity = 0.94;

        if (moss_w < 0.999)
        {
            float damp = smoothstep(0.32, 0.78, macro.z + 0.18 * terr_val2(p_m * 1.4)) * (1.0 - 0.35 * moss_w);
            vec2 p_wu = p.xy;
            vec3 mound = terr_field2_cubic(p_wu, 2.2, px);
            vec2 mound_slope = mound.yz * 0.075;
            h_cavity = clamp(0.92 + 0.14 * mound.x, 0.78, 1.06);

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uvec2 gm_slots = terr_lut_ground_micro_slots();
            if (gm_slots.x != 0u)
            {
                vec2 uv_gm = p_wu * 2.0;
                float du_gm = px * 2.0;
                vec4 gmn = textureGrad(hit_textures[gm_slots.x], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                vec4 gmo = textureGrad(hit_textures[gm_slots.y], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                vec2 gm_slope = terr_decode_slope(gmn.rgb);
                float micro_ao = gmo.r;
                float toksvig_r = gmo.g;
                float micro_mul = mix(0.25, 1.75, gmo.a);

                soil_slope = mound_slope + gm_slope * mix(0.88, 0.58, damp);
                soil_col = albedo * micro_mul * micro_ao * macro.w * h_cavity;
                soil_col *= mix(vec3(1.0), vec3(0.76, 0.78, 0.74), damp * 0.65);
                soil_rough = clamp(mix(toksvig_r, toksvig_r * 0.68, damp) + 0.03 * (macro.x * 0.5), 0.48, 0.92);
                soil_f0 = vec3(mix(0.024, 0.036, damp));
                soil_f90 = vec3(mix(0.42, 0.66, damp));
            }
            else
#endif
            {
                vec3 f1 = terr_field2_cubic(TERR_SPIN * p_wu, 28.0, px);
                soil_slope = mound_slope + (transpose(TERR_SPIN) * f1.yz) * 0.06;
                soil_col = albedo * macro.w * h_cavity * clamp(1.0 + 0.08 * f1.x, 0.86, 1.14)
                         * mix(vec3(1.0), vec3(0.80, 0.82, 0.78), damp * 0.60);
                soil_rough = clamp(mix(0.84, 0.58, damp), 0.52, 0.90);
                soil_f0 = vec3(mix(0.024, 0.036, damp));
                soil_f90 = vec3(mix(0.44, 0.66, damp));
            }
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
            moss_col *= mix(1.0, macro.w, 0.55);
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
        // ARCHETYPE 3 — SNOW_DRIFT (b40/c40 cmap, sidewinder ground, CE snow)
        // Toksvig SNOW_MICRO sastrugi + cool cyan SSS + crust/powder contrast +
        // band-limited crystal micro-glints + exposed dark rock blend + snow tracks.
        // =========================================================================
        max_slope = 0.52;
        // Blended snow maps (b40_cliff_cmap*, sidewinder ground) encode snow in blend_a -> 1
        // and exposed dark rocky trails in blend_a -> 0; non-blended snow has a_clamped == 1.0.
        float snow_luma = dot(albedo, TERR_LUM);
        float snow_w = clamp(max(a_clamped, smoothstep(0.32, 0.56, snow_luma) * 0.85), 0.0, 1.0);

        vec3 snow_col;
        vec2 snow_slope;
        float snow_rough;
        vec3 snow_f0, snow_f90;
        terr_eval_snow_surface(p_m, pom_ray_m, v, px_m, dist_m, near_pom * snow_w,
            albedo, macro, snow_col, snow_slope, snow_rough, snow_f0, snow_f90);

#ifdef LT2_COMMON_GLSL
        // Persistent GPU Snow Tracks, Warthog Tire Ruts, Scorpion Treads & Blast Craters
        if (quality >= 1 && snow_w > 0.05)
        {
            float trk_depth, trk_rim, trk_sheen;
            vec2 trk_grad;
            if (lt2_surface_sim_snow(p.xy, trk_depth, trk_rim, trk_sheen, trk_grad))
            {
                float trk_fade = (1.0 - smoothstep(14.0, 22.0, dist_m * TERR_M_TO_WU)) * snow_w;
                float d_eff = clamp(trk_depth * trk_fade, 0.0, 1.0);
                float r_eff = clamp(trk_rim * trk_fade, 0.0, 1.0);
                float s_eff = clamp(trk_sheen * trk_fade, 0.0, 1.0);

                snow_col *= mix(vec3(1.0), vec3(0.68, 0.76, 0.88), d_eff);
                snow_col *= mix(1.0, 1.08, r_eff * (1.0 - 0.65 * d_eff));
                snow_rough = clamp(mix(snow_rough, 0.36, s_eff * 0.65), 0.24, 0.86);
                snow_f0 = mix(snow_f0, vec3(0.056), s_eff * 0.55);
                snow_slope = mix(snow_slope, snow_slope * 0.45, d_eff * 0.75) + trk_grad * (0.48 * trk_fade);
                max_slope = max(max_slope, 0.72);
            }
        }
#endif

        // Exposed dark frozen rock patches where snow thins out (a_clamped < 1.0)
        if (snow_w < 0.999)
        {
            vec3 rock_col = albedo * macro.w;
            vec2 rock_slope = vec2(0.0);
            float rock_rough = 0.78;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uvec2 rm_slots = terr_lut_rock_micro_slots();
            if (rm_slots.x != 0u)
            {
                vec2 uv_r = p.xy * 4.0;
                float du_r = px * 4.0;
                vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
                vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
                rock_slope = terr_decode_slope(rn.rgb) * 0.78;
                float gr = rn.a * 2.0 - 1.0;
                rock_col = albedo * macro.w * clamp(1.0 + 0.22 * gr, 0.72, 1.28) * mix(0.84, 1.04, ro.r);
                rock_rough = clamp(ro.g, 0.46, 0.92);
            }
#endif
            res_col = mix(rock_col, snow_col, snow_w);
            res_slope = mix(rock_slope, snow_slope, snow_w);
            res_rough = mix(rock_rough, snow_rough, snow_w);
            res_f0 = mix(vec3(0.036), snow_f0, snow_w);
            res_f90 = mix(vec3(0.62), snow_f90, snow_w);
        }
        else
        {
            res_col = snow_col;
            res_slope = snow_slope;
            res_rough = snow_rough;
            res_f0 = snow_f0;
            res_f90 = snow_f90;
        }
    }
    else if (biome == 4)
    {
        // =========================================================================
        // ARCHETYPE 4 — VOLCANIC_ASH (d20 Keyes, CE volcanic)
        // Fractured glassy basalt/obsidian ribs (ROCK_MICRO) contrasted against
        // matte charcoal ash pockets (GROUND_MICRO) + 2-octave macro breakup.
        // =========================================================================
        max_slope = 0.56;
        vec2 p_wu = p.xy;
        vec3 broad = terr_field2_cubic(p_wu, 2.8, px);
        float ash = clamp(smoothstep(-0.22, 0.58, macro.x * 0.55 + broad.x * 0.65)
                        * mix(1.0, 0.55, a_clamped * 0.4), 0.0, 1.0);

        vec2 rock_slope = broad.yz * 0.08;
        float rock_r = 0.48;
        float rock_mul = 1.0;
        float pits = 0.0;
        float mica = 0.2;
        vec2 ash_slope = vec2(0.0);
        float ash_r = 0.92;
        float ash_ao = 0.92;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uvec2 rm_slots = terr_lut_rock_micro_slots();
        uvec2 gm_slots = terr_lut_ground_micro_slots();
        if (rm_slots.x != 0u)
        {
            vec2 uv_r = p_wu * 3.5;
            float du_r = px * 3.5;
            vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
            vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
            rock_slope += terr_decode_slope(rn.rgb) * 0.92;
            float gr = rn.a * 2.0 - 1.0;
            rock_r = clamp(ro.g * 0.72, 0.34, 0.68);
            mica = ro.b;
            pits = ro.a;
            rock_mul = clamp((1.0 + 0.24 * gr) * (1.0 - 0.32 * pits), 0.58, 1.28);
        }
        if (gm_slots.x != 0u)
        {
            vec2 uv_g = (TERR_SPIN * p_wu) * 2.0;
            float du_g = px * 2.0;
            vec4 gn = textureGrad(hit_textures[gm_slots.x], uv_g, vec2(du_g, 0.0), vec2(0.0, du_g));
            vec4 go = textureGrad(hit_textures[gm_slots.y], uv_g, vec2(du_g, 0.0), vec2(0.0, du_g));
            ash_slope = transpose(TERR_SPIN) * terr_decode_slope(gn.rgb) * 0.62;
            ash_ao = go.r;
            ash_r = clamp(go.g + 0.06, 0.86, 0.96);
        }
#endif

        vec3 basalt_col = albedo * macro.w * rock_mul * vec3(0.94, 0.95, 0.99);
        vec3 ash_col = albedo * macro.w * ash_ao * vec3(1.02, 0.99, 0.96) * 0.88;
        res_col = mix(basalt_col, ash_col, ash);
        res_slope = mix(rock_slope, ash_slope, ash * 0.75);
        // Crisp physical contrast: glassy fractured basalt ridges vs powdery matte charcoal ash
        res_rough = clamp(mix(rock_r - 0.08 * mica + 0.14 * pits, ash_r, ash), 0.32, 0.96);
        res_f0 = vec3(mix(0.050 + 0.014 * mica, 0.018, ash));
        res_f90 = vec3(mix(0.72, 0.28, ash));
    }
    else if (biome == 5)
    {
        // =========================================================================
        // ARCHETYPE 5 — GLACIAL_ICE (sidewinder ice, b40_cliff_ice, b40_cliff_iceb)
        // Mirror-crisp clearcoat over two parallax-offset deep blue-cyan fracture
        // layers + wind-dusted frost roughness variation.
        // =========================================================================
        max_slope = 0.28;
        terr_eval_glacial_ice(p_m, v, px_m, dist_m, albedo, macro,
            res_col, res_slope, res_rough, res_f0, res_f90);
    }
    else
    {
        // =========================================================================
        // ARCHETYPE 6 — SWAMP_MUD (c10 swamp_a/b, a30 riverbed, CE swamp/mud)
        // Rich saturated organic mud (GROUND_MICRO) + mossy hummocks (TURF_MICRO) +
        // terrain-hollow moisture darkening & mirror-smooth stagnant puddles!
        // =========================================================================
        max_slope = 0.50;
        // Distinguish mossy raised hummocks vs bare mud (c10 swamp_a/b uses d1=fungal moss, d2=mud)
        float moss_hue = smoothstep(0.015, 0.095, albedo.g - max(albedo.r, albedo.b) * 0.90);
        float flat_mask = smoothstep(0.82, 0.96, fn.z);

        // Smooth organic hollow basin field (~2.8m + ~9.5m) for stagnant swamp puddles
        float basin_raw = 0.62 * terr_val2(p_m * 0.105 + vec2(2.3, -4.1))
                        + 0.38 * terr_val2((TERR_SPIN * p_m) * 0.36 + vec2(-1.7, 3.2));
        // Puddles settle strictly in flat low hollows away from lush green mossy hummocks
        float puddle_field = (-basin_raw - 0.12 * moss_hue) * flat_mask;
        float puddle_w = smoothstep(0.18, 0.36, puddle_field);
        float damp_rim = smoothstep(-0.18, 0.28, puddle_field);
        float moss_w = clamp(moss_hue * (1.0 - 0.85 * puddle_w) * (1.0 - 0.35 * damp_rim), 0.0, 1.0);

        vec2 p_wu = p.xy;
        vec2 mud_slope = vec2(0.0);
        float mud_ao = 0.90;
        float mud_r = 0.68;
        float mud_mul = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uvec2 gm_slots = terr_lut_ground_micro_slots();
        if (gm_slots.x != 0u)
        {
            vec2 uv_gm = p_wu * 2.0;
            float du_gm = px * 2.0;
            vec4 gmn = textureGrad(hit_textures[gm_slots.x], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
            vec4 gmo = textureGrad(hit_textures[gm_slots.y], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
            mud_slope = terr_decode_slope(gmn.rgb) * mix(0.86, 0.42, damp_rim);
            mud_ao = gmo.r;
            mud_r = gmo.g;
            mud_mul = mix(0.25, 1.75, gmo.a);
        }
        else
#endif
        {
            vec3 f_m = terr_field2_cubic(p_wu, 24.0, px);
            mud_slope = f_m.yz * 0.07;
            mud_mul = clamp(1.0 + 0.08 * f_m.x, 0.86, 1.14);
        }

        // Saturated mud darkens in capillary hollows around puddles
        vec3 dry_mud = albedo * mud_mul * mud_ao * macro.w;
        vec3 wet_mud = pow(max(dry_mud, vec3(0.001)), vec3(1.22)) * vec3(0.62, 0.64, 0.58);
        vec3 mud_col = mix(dry_mud, wet_mud, damp_rim);
        float mud_rough = clamp(mix(mud_r * 0.88, 0.24 + 0.08 * (1.0 - mud_ao), damp_rim), 0.20, 0.88);
        vec3 mud_f0 = vec3(mix(0.026, 0.036, damp_rim));
        vec3 mud_f90 = vec3(mix(0.48, 0.72, damp_rim));

        // Mossy hummocks evaluated through unified turf LUT
        if (moss_w > 0.001)
        {
            vec3 moss_col, moss_f0, moss_f90;
            vec2 moss_slope;
            float moss_rough;
            terr_eval_grass_carpet(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, moss_w, mud_ao, 2,
                moss_col, moss_slope, moss_rough, moss_f0, moss_f90);
            mud_col = mix(mud_col, moss_col * macro.w, moss_w);
            mud_slope = mix(mud_slope, moss_slope, moss_w);
            mud_rough = mix(mud_rough, moss_rough, moss_w);
            mud_f0 = mix(mud_f0, moss_f0, moss_w);
            mud_f90 = mix(mud_f90, moss_f90, moss_w);
        }

        // Stagnant mirror-smooth swamp puddles: flatten normal toward horizontal water plane,
        // tea-stained dark submerged silt floor, crisp dielectric water Fresnel (IOR 1.333 -> F0 0.020)
        vec3 puddle_col = dry_mud * vec3(0.40, 0.44, 0.36);
        vec2 calm_ripple = terr_field2_cubic(p_m, 2.4, px_m).yz * 0.004;
        res_col = mix(mud_col, puddle_col, puddle_w);
        res_slope = mix(mud_slope, calm_ripple, puddle_w);
        res_rough = mix(mud_rough, 0.045, puddle_w);
        res_f0 = mix(mud_f0, vec3(0.020), puddle_w);
        res_f90 = mix(mud_f90, vec3(0.92), puddle_w);
        // Pull puddle normal smoothly to true horizontal (0, 0, 1) so reflections stay level
        bn = normalize(mix(bn, vec3(0.0, 0.0, 1.0), puddle_w * 0.85));
    }

    out_diffuse = clamp(mix(albedo, res_col, slope_fade), 0.0, 1.0);
    out_normal = terr_apply_slope(bn, fn, v, res_slope, slope_fade, max_slope);
    out_roughness = mix(0.88, res_rough, slope_fade);
    out_f0 = mix(vec3(0.022), res_f0, slope_fade);
    out_f90 = mix(vec3(0.42), res_f90, slope_fade);
}

// =========================================================================
// UNIFIED TOKSVIG CLIFF PBR EVALUATOR (XGPU_SCENERY_FAMILY_CLIFF = 7u)
// Replaces expensive live 3D cliff_band()/cliff_grain() loops with baked
// Toksvig CLIFF_STRATA (world-Z bedding + vertical joints + chip relief) +
// ROCK_MICRO (flat cap / close mineral grain) + SNOW_MICRO (snow/ice cliffs).
//
// Profiles (matching xgpu_vulkan_scenery.h XGPU_SCENERY_CLIFF_*):
//   0 = COASTAL_SANDSTONE (b30 cliffs)
//   1 = SANDSTONE         (a50, bloodgulch)
//   2 = GRANITE_SLATE     (a30, beavercreek)
//   3 = SNOW_ROCK         (b40_cliff_wall)
//   4 = BASALT            (d20 cliffs)
//   5 = CLIFF_ICE         (sidewinder cliff)
//   6 = SNOW_LEDGE        (b40_cliff_snow)
// =========================================================================
void cliff_pbr_eval(int quality, int profile, vec3 p, vec3 face_n, vec3 base_n, vec3 eye,
                    vec3 base_diffuse, float px,
                    out vec3 out_diffuse, out vec3 out_normal,
                    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    px = max(1.0e-5, px);
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 bn = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    vec3 to_eye = eye - p;
    float dist_wu = length(to_eye);
    float dist_m = dist_wu * TERR_WU_TO_M;
    vec3 v = to_eye * inversesqrt(max(dot(to_eye, to_eye), 1.0e-10));
    vec3 base = clamp(base_diffuse, 0.0, 1.0);
    bool is_ice = (profile == 5);
    bool is_snow_ledge = (profile == 6);

    float rough = is_ice ? 0.24 : (is_snow_ledge ? 0.64 : 0.80);
    vec3 f0 = is_ice ? vec3(0.024) : (is_snow_ledge ? vec3(0.042) : vec3(0.034));
    vec3 f90 = is_ice ? vec3(0.86) : (is_snow_ledge ? vec3(0.78) : vec3(0.56));

    if (quality <= 0)
    {
        out_diffuse = base;
        out_normal = bn;
        out_roughness = rough;
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    vec2 p_m = p.xy * TERR_WU_TO_M;
    float px_m = px * TERR_WU_TO_M;
    vec4 macro = terr_macro_breakup(p_m + vec2(0.0, p.z * 0.85));

    // Archetype 6: wind-sculpted snowbank & snow-draped cliff ledges (b40_cliff_snow)
    if (is_snow_ledge)
    {
        vec3 s_col, s_f0, s_f90;
        vec2 s_slope2;
        float s_rough;
        if (quality >= 2)
        {
            terr_eval_snow_surface(p_m + vec2(p.z * 0.45, -p.z * 0.35), vec2(0.0), v,
                px_m, dist_m, 0.0, base, macro, s_col, s_slope2, s_rough, s_f0, s_f90);
        }
        else
        {
            s_col = base * macro.w * vec3(0.96, 0.99, 1.03);
            s_slope2 = vec2(0.0);
            s_rough = 0.62;
            s_f0 = vec3(0.042);
            s_f90 = vec3(0.78);
        }
        // Subtle alpine slate strata peek only on sheer overhangs / vertical walls (fn.z < 0.22)
        float rock_peek = (1.0 - smoothstep(-0.05, 0.24, fn.z)) * 0.45;
        vec3 s_tan = vec3(s_slope2.x, s_slope2.y, 0.0);
        s_tan -= bn * dot(bn, s_tan);
        vec3 shaded = normalize(bn - s_tan * min(0.70, 0.95 / max(length(s_tan), 1.0e-4)));
        shaded = normalize(shaded + max(0.0, min(0.10, dot(fn, v)) - dot(shaded, v)) * v);
        if (dot(shaded, fn) < 0.25)
            shaded = normalize(mix(fn, shaded, 0.5));
        out_diffuse = clamp(mix(s_col, base * macro.w * 0.78, rock_peek), 0.0, 1.0);
        out_normal = shaded;
        out_roughness = clamp(mix(s_rough, 0.82, rock_peek), 0.18, 0.94);
        out_f0 = mix(s_f0, vec3(0.034), rock_peek);
        out_f90 = mix(s_f90, vec3(0.56), rock_peek);
        return;
    }

    // Secondary bounce fast path (quality == 1): 1-tap macro + gentle strata tint
    if (quality == 1)
    {
        float z_band = sin(p.z * 4.2 + 1.4 * macro.x);
        vec3 col = base * macro.w * clamp(1.0 + 0.08 * z_band, 0.86, 1.14);
        if (profile == 3 || is_ice)
        {
            float snow_cap = smoothstep(0.56, 0.88, fn.z + 0.08 * macro.x);
            col = mix(col, vec3(0.74, 0.82, 0.90), snow_cap * 0.62);
            rough = mix(rough, 0.72, snow_cap);
        }
        else if (profile == 2)
        {
            float moss_cap = smoothstep(0.62, 0.90, fn.z + 0.08 * macro.x);
            col = mix(col, vec3(0.075, 0.125, 0.038), moss_cap * 0.45);
            rough = mix(rough, 0.90, moss_cap);
        }
        out_diffuse = clamp(col, 0.0, 1.0);
        out_normal = bn;
        out_roughness = clamp(rough, 0.16, 0.96);
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    // ---- Full primary G-buffer cliff evaluation (quality >= 2) ----
    // Per-archetype world-Z bedding scale & material parameters (~13-16m tile avoids corduroy striping)
    float scale_u = (profile == 1 || profile == 0) ? 0.17 : (profile == 4 ? 0.24 : 0.20);
    float scale_v = (profile == 1 || profile == 0) ? 0.22 : (profile == 4 ? 0.18 : 0.20);
    float strata_amp = is_ice ? 0.44 : (profile == 1 ? 0.72 : (profile == 0 ? 0.68 : (profile == 4 ? 0.74 : 0.66)));

    vec3 tw = pow(max(abs(bn) - 0.18, 0.0), vec3(4.0));
    tw /= max(tw.x + tw.y + tw.z, 1.0e-5);

    vec3 world_slope = vec3(0.0);
    float strata_band = 0.5;
    float crevice_ao = 1.0;
    float toksvig_r = rough;
    float weather = 0.35;
    float strata_mul = 1.0;
    float mica = 0.0;

    // Broad macro geological warp along world Z breaks horizontal band periodicity across huge canyon walls
    float z_warp = p.z + 0.62 * macro.x + 0.24 * macro.y;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 cs_slots = terr_lut_cliff_strata_slots();
    uvec2 rm_slots = terr_lut_rock_micro_slots();
    if (cs_slots.x != 0u)
    {
        float d_u = px * scale_u;
        float d_v = px * scale_v;
        vec2 gx = vec2(d_u, 0.0);
        vec2 gy = vec2(0.0, d_v);
        float wall_w = tw.x + tw.y;

        vec3 w_slope = vec3(0.0);
        float w_band = 0.0, w_ao = 0.0, w_r = 0.0, w_wea = 0.0, w_mul = 0.0;
        if (tw.x > 0.02)
        {
            vec2 uv = vec2(p.y * scale_u, z_warp * scale_v);
            vec4 nt = textureGrad(hit_textures[cs_slots.x], uv, gx, gy);
            vec4 ot = textureGrad(hit_textures[cs_slots.y], uv, gx, gy);
            vec2 sl = terr_decode_slope(nt.rgb);
            w_slope += tw.x * vec3(0.0, sl.x, sl.y);
            w_band  += tw.x * nt.a;
            w_ao    += tw.x * ot.r;
            w_r     += tw.x * ot.g;
            w_wea   += tw.x * ot.b;
            w_mul   += tw.x * mix(0.25, 1.75, ot.a);
        }
        if (tw.y > 0.02)
        {
            vec2 uv = vec2((p.x + 0.37) * scale_u, (z_warp - 0.19) * scale_v);
            vec4 nt = textureGrad(hit_textures[cs_slots.x], uv, gx, gy);
            vec4 ot = textureGrad(hit_textures[cs_slots.y], uv, gx, gy);
            vec2 sl = terr_decode_slope(nt.rgb);
            w_slope += tw.y * vec3(sl.x, 0.0, sl.y);
            w_band  += tw.y * nt.a;
            w_ao    += tw.y * ot.r;
            w_r     += tw.y * ot.g;
            w_wea   += tw.y * ot.b;
            w_mul   += tw.y * mix(0.25, 1.75, ot.a);
        }
        if (tw.z > 0.02)
        {
            // Flat upward cliff tops / ledges sample isotropic ROCK_MICRO (zero stretched strata!)
            if (rm_slots.x != 0u)
            {
                vec2 uv = (p.xy + vec2(-0.11, 0.17)) * 2.5;
                float dr = px * 2.5;
                vec4 nt = textureGrad(hit_textures[rm_slots.x], uv, vec2(dr, 0.0), vec2(0.0, dr));
                vec4 ot = textureGrad(hit_textures[rm_slots.y], uv, vec2(dr, 0.0), vec2(0.0, dr));
                vec2 sl = terr_decode_slope(nt.rgb);
                w_slope += tw.z * vec3(sl.x, sl.y, 0.0) * 0.80;
                w_band  += tw.z * nt.a;
                w_ao    += tw.z * mix(0.72, 1.0, ot.r);
                w_r     += tw.z * ot.g;
                w_wea   += tw.z * 0.35;
                w_mul   += tw.z * clamp(0.88 + 0.24 * nt.a, 0.72, 1.18);
                mica    += tw.z * ot.b;
            }
            else
            {
                w_band += tw.z * 0.5;
                w_ao   += tw.z * 0.92;
                w_r    += tw.z * rough;
                w_wea  += tw.z * 0.35;
                w_mul  += tw.z * 1.0;
            }
        }
        world_slope = w_slope * strata_amp;
        strata_band = w_band;
        crevice_ao  = clamp(w_ao, 0.34, 1.0);
        toksvig_r   = clamp(w_r, 0.42, 0.95);
        weather     = clamp(w_wea, 0.0, 1.0);
        strata_mul  = clamp(w_mul, 0.65, 1.38);

        // Close-range crisp mineral grain kick from ROCK_MICRO on vertical faces (<18m)
        float close_rock = (1.0 - smoothstep(8.0, 20.0, dist_m)) * wall_w;
        if (rm_slots.x != 0u && close_rock > 0.01)
        {
            vec2 uv_c = (tw.x >= tw.y) ? (p.yz * 3.2) : (p.xz * 3.2);
            float dc = px * 3.2;
            vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_c, vec2(dc, 0.0), vec2(0.0, dc));
            vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_c, vec2(dc, 0.0), vec2(0.0, dc));
            vec2 rsl = terr_decode_slope(rn.rgb) * (0.48 * close_rock * (is_ice ? 0.35 : 1.0));
            world_slope += (tw.x >= tw.y) ? vec3(0.0, rsl.x, rsl.y) : vec3(rsl.x, 0.0, rsl.y);
            mica = max(mica, ro.b * close_rock);
            strata_mul *= mix(1.0, clamp(0.86 + 0.28 * rn.a, 0.78, 1.18), close_rock * 0.65);
        }
    }
    else
#endif
    {
        vec3 fb = terr_field2_cubic(vec2(p.x + p.y, z_warp), 1.4, px);
        world_slope = vec3(fb.y * 0.08, fb.y * 0.08, fb.z * 0.14);
        strata_band = 0.5 + 0.35 * fb.x;
        crevice_ao = clamp(0.84 + 0.14 * fb.x, 0.58, 1.0);
    }

    vec3 col = base * strata_mul * crevice_ao * macro.w;

    if (profile == 0)
    {
        // COASTAL_SANDSTONE (b30 cliffs): warm coastal ochre bedding + salt-weathered wet base near waterline
        vec3 band_tint = mix(vec3(0.95, 0.90, 0.84), vec3(1.06, 1.02, 0.95), strata_band);
        col *= band_tint;
        float wet_base = (1.0 - smoothstep(0.0, 0.68, p.z + 0.08 * macro.x)) * smoothstep(-1.5, -0.05, p.z);
        col *= mix(vec3(1.0), vec3(0.52, 0.56, 0.60), wet_base);
        rough = clamp(mix(toksvig_r, 0.30, wet_base), 0.24, 0.95);
        f0 = vec3(mix(0.032 + 0.012 * mica, 0.042, wet_base));
        f90 = vec3(mix(0.54, 0.82, wet_base));
        // Subtle sun-bleached coastal dust on upward ledges
        float ledge = smoothstep(0.62, 0.92, fn.z + 0.08 * macro.x) * (1.0 - wet_base);
        col = mix(col, vec3(0.28, 0.23, 0.16) * macro.w, ledge * 0.22);
        rough = mix(rough, 0.90, ledge * 0.45);
    }
    else if (profile == 1)
    {
        // SANDSTONE (a50, bloodgulch): iconic stratified desert terracotta/ochre canyon ledges
        float y = dot(base, vec3(0.27, 0.62, 0.11));
        float luma_bal = clamp(pow(0.21 / max(y, 0.018), 0.32), 0.76, 1.42);
        vec3 band_tint = mix(vec3(0.92, 0.84, 0.76), vec3(1.09, 1.02, 0.92), strata_band);
        col *= luma_bal * band_tint;
        col *= mix(vec3(1.0), vec3(0.90, 0.80, 0.72), weather * 0.32);
        // Dusty desert silt cap on upward ledges (fn.z > 0.65)
        float dust_cap = smoothstep(0.62, 0.92, fn.z + 0.09 * macro.x) * crevice_ao;
        col = mix(col, vec3(0.29, 0.19, 0.11) * macro.w, dust_cap * 0.34);
        rough = clamp(mix(toksvig_r + 0.04, 0.93, dust_cap), 0.56, 0.96);
        f0 = vec3(mix(0.028 + 0.010 * mica, 0.018, dust_cap));
        f90 = vec3(mix(0.46, 0.30, dust_cap));
    }
    else if (profile == 2)
    {
        // GRANITE_SLATE (a30, beavercreek): cool weathered alpine granite/slate + mossy upward ledges
        vec3 band_tint = mix(vec3(0.90, 0.93, 0.96), vec3(1.05, 1.05, 1.03), strata_band);
        col *= band_tint;
        float moss_cap = smoothstep(0.62, 0.92, fn.z + 0.10 * macro.x) * smoothstep(0.25, 0.75, macro.z + 0.25 * weather);
        col = mix(col, vec3(0.068, 0.120, 0.034) * macro.w, moss_cap * 0.58);
        rough = clamp(mix(toksvig_r - 0.04 * mica, 0.92, moss_cap), 0.44, 0.95);
        f0 = vec3(mix(0.038 + 0.014 * mica, 0.012, moss_cap));
        f90 = vec3(mix(0.60, 0.16, moss_cap));
    }
    else if (profile == 3)
    {
        // SNOW_ROCK (b40_cliff_wall): dark fractured alpine slate with thick crisp snow/frost cap
        vec3 band_tint = mix(vec3(0.88, 0.92, 0.98), vec3(1.04, 1.05, 1.07), strata_band);
        col *= band_tint;
        float snow_cap = smoothstep(0.54, 0.86, fn.z + 0.12 * macro.x + 0.06 * weather);
        vec3 cap_col = vec3(0.76, 0.84, 0.92) * macro.w;
        float glint = terr_snow_glint(p_m, v, px_m, dist_m, 0.55) * snow_cap;
        col = mix(col, cap_col, snow_cap * 0.78) + vec3(0.03, 0.04, 0.05) * glint;
        rough = clamp(mix(toksvig_r - 0.04 * mica, 0.64 - 0.24 * glint, snow_cap), 0.26, 0.94);
        f0 = vec3(mix(0.036 + 0.012 * mica, 0.045 + 0.05 * glint, snow_cap));
        f90 = vec3(mix(0.58, 0.80, snow_cap));
    }
    else if (profile == 4)
    {
        // BASALT (d20 cliffs): fractured dark volcanic basalt with glassy facet sheen vs matte ash ledges
        vec3 band_tint = mix(vec3(0.84, 0.86, 0.92), vec3(1.06, 1.04, 1.02), strata_band);
        col *= band_tint;
        float ash_cap = smoothstep(0.64, 0.92, fn.z + 0.08 * macro.x);
        col = mix(col, vec3(0.085, 0.080, 0.076) * macro.w, ash_cap * 0.45);
        rough = clamp(mix(toksvig_r * 0.76 - 0.08 * mica, 0.94, ash_cap), 0.34, 0.96);
        f0 = vec3(mix(0.050 + 0.015 * mica, 0.018, ash_cap));
        f90 = vec3(mix(0.70, 0.30, ash_cap));
    }
    else
    {
        // CLIFF_ICE (profile == 5, sidewinder cliff): glacial blue-ice wall + parallax internal fractures
        // + wind-packed snow-ledge cap on upward shelves (fn.z > 0.55)
        vec2 ice_p_m = (tw.x >= tw.y) ? vec2(p.y, p.z) * TERR_WU_TO_M : vec2(p.x, p.z) * TERR_WU_TO_M;
        vec3 ice_col, ice_f0, ice_f90;
        vec2 ice_slp;
        float ice_r;
        terr_eval_glacial_ice(ice_p_m, v, px_m, dist_m, base, macro,
            ice_col, ice_slp, ice_r, ice_f0, ice_f90);
        col = mix(ice_col * mix(0.84, 1.08, crevice_ao), col * vec3(0.82, 0.92, 1.02), 0.35);

        float snow_cap = smoothstep(0.52, 0.84, fn.z + 0.11 * macro.x);
        float glint = terr_snow_glint(p_m, v, px_m, dist_m, 0.60) * snow_cap;
        col = mix(col, vec3(0.78, 0.86, 0.94) * macro.w, snow_cap * 0.76) + vec3(0.03, 0.04, 0.05) * glint;
        rough = clamp(mix(max(ice_r, 0.14), 0.62 - 0.22 * glint, snow_cap), 0.12, 0.88);
        f0 = mix(ice_f0, vec3(0.044 + 0.05 * glint), snow_cap);
        f90 = mix(ice_f90, vec3(0.80), snow_cap);
    }

    vec3 s_tan = world_slope;
    s_tan -= bn * dot(bn, s_tan);
    vec3 shaded = normalize(bn - s_tan * min(0.88, 1.05 / max(length(s_tan), 1.0e-4)));
    shaded = normalize(shaded + max(0.0, min(0.10, dot(fn, v)) - dot(shaded, v)) * v);
    if (dot(shaded, fn) < 0.25)
        shaded = normalize(mix(fn, shaded, 0.5));

    out_diffuse = clamp(col, 0.0, 1.0);
    out_normal = shaded;
    out_roughness = clamp(rough, 0.12, 0.96);
    out_f0 = f0;
    out_f90 = f90;
}

#endif
