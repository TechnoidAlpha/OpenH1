// TERRAIN_PBR.GLSL
//
// Unified Data-Driven Outdoor Terrain & Cliff PBR Evaluator (Wave 51A):
//   - XGPU_SCENERY_FAMILY_TERRAIN = 5u  (archetypes 0..6)
//   - XGPU_SCENERY_FAMILY_CLIFF   = 7u  (archetypes 0..6)
//
// Consumes load-time seamless tileable LUTs baked ONCE by lt2_surface_bake_terrain.comp
// (repacked to RGBA8 4 B/texel in xgpu_vulkan_surface_synth.c) and published in PbrMaterials[4095]:
//   - TERR_LUT_NOISE        (512^2 RGBA8, box mips):     P=32 periodic noise + analytical gradient (snorm8)
//   - TERR_LUT_VORONOI      (512^2 RGBA8, box mips):     P=12 periodic Voronoi cracks/grains (snorm8)
//   - TERR_LUT_BEACH_RIPPLE (512^2 RGBA8, box mips):     4.0m wind ripples + exact slope (snorm8) + 4-step shadow
//   - TERR_LUT_BEACH_MICRO  (512^2 RGBA8 Toksvig+ORM):   0.5wu coastal mineral sand + sub-cm flecks
//   - TERR_LUT_GROUND_MICRO (512^2 RGBA8 Toksvig+ORM):   0.5wu desert silt/loam/mud + grit + gravel
//   - TERR_LUT_TURF_MICRO   (512^2 RGBA8 Toksvig+ORM):   1.0wu organic fibrous grass-thatch + entangled stems + mossy loam
//   - TERR_LUT_ROCK_MICRO   (512^2 RGBA8 Toksvig+ORM):   0.25wu chiseled rock/basalt mineral grain
//   - TERR_LUT_SNOW_MICRO   (512^2 RGBA8 Toksvig+ORM):   4.0m sastrugi ripples + horizon occ + snow grain
//   - TERR_LUT_CLIFF_STRATA (512^2 RGBA8 Toksvig+ORM):   2.0wu horizontal bedding shelves + vertical joints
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

// Optional per-map specialization bitmask (bits 0..6 = terrain archetypes 0..6,
// bits 8..14 = cliff profiles 0..6). Enabled strictly when PT_TERRAIN_HAS_SPEC_BIOME
// is defined (lt2_pt_primary_shade_terrain.comp) so fragment/secondary callers never
// incur a constant_id = 0 collision.
#ifdef PT_TERRAIN_HAS_SPEC_BIOME
layout(constant_id = 0) const uint SPEC_BIOME_MASK = 0x7F7Fu;
#define TERR_SPEC_TERRAIN(b)  ((SPEC_BIOME_MASK & (1u << uint(b))) != 0u)
#define TERR_SPEC_CLIFF(p)    ((SPEC_BIOME_MASK & (1u << (8u + uint(p)))) != 0u)
#define TERR_SPEC_ANY_TERRAIN ((SPEC_BIOME_MASK & 0x7Fu) != 0u)
#define TERR_SPEC_ANY_CLIFF   ((SPEC_BIOME_MASK & 0x7F00u) != 0u)
#else
#define TERR_SPEC_TERRAIN(b)  true
#define TERR_SPEC_CLIFF(p)    true
#define TERR_SPEC_ANY_TERRAIN true
#define TERR_SPEC_ANY_CLIFF   true
#endif

#define TERR_LUT_MAT_ID 4095u
#define TERR_LUT_MAGIC  0x54455200u
#define TERR_LUT_FLAG_HAS_SUN     1u
#define TERR_LUT_FLAG_HAS_WATER_Z 2u

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
bool terr_lut_ready()
{
    return PBR_MAT_WORD(TERR_LUT_MAT_ID, 0u) == TERR_LUT_MAGIC;
}

vec3 terr_lut_sun_dir(out bool has_sun)
{
    if (terr_lut_ready() && (PBR_MAT_WORD(TERR_LUT_MAT_ID, 1u) & TERR_LUT_FLAG_HAS_SUN) != 0u)
    {
        vec3 s = vec3(
            uintBitsToFloat(PBR_MAT_WORD(TERR_LUT_MAT_ID, 16u)),
            uintBitsToFloat(PBR_MAT_WORD(TERR_LUT_MAT_ID, 17u)),
            uintBitsToFloat(PBR_MAT_WORD(TERR_LUT_MAT_ID, 18u)));
        float l2 = dot(s, s);
        if (l2 > 1.0e-6)
        {
            has_sun = true;
            return s * inversesqrt(l2);
        }
    }
    has_sun = false;
    return normalize(vec3(0.42, 0.35, 0.837));
}

float terr_lut_water_z(out bool has_water_z)
{
    if (terr_lut_ready() && (PBR_MAT_WORD(TERR_LUT_MAT_ID, 1u) & TERR_LUT_FLAG_HAS_WATER_Z) != 0u)
    {
        has_water_z = true;
        return uintBitsToFloat(PBR_MAT_WORD(TERR_LUT_MAT_ID, 19u));
    }
#ifdef LT2_COMMON_GLSL
    if (lt2_water_sim_active())
    {
        SurfaceSimMeta wm = lt2_surface_sim_load_meta(LT2_IMAGE_WATER_SIM);
        if (wm.active_flag > 0.5)
        {
            has_water_z = true;
            return wm.water_z;
        }
    }
#endif
    has_water_z = false;
    return 0.0;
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

// Opt-in scanned (CC0) beach ground, PbrMaterials[4092] (xgpu_vulkan_surface_synth.c,
// HALO_PT_BEACH_SCAN): the ripple height (slot 0, as the ripple LUT), then a normal and an ORM
// for each of the dry grain (1, 2), damp sand (3, 4), grit drifts (5, 6), shell wrack (7, 8) and
// swash pebbles (9, 10), two slots to a word from word 2; the tiles' sizes in metres from word
// 16 (ripple, grain, damp, drift, shell, pebble). A layer's normal's alpha is its height.
#define TERR_BEACH_SCAN_MAT_ID 4092u
#define TERR_BEACH_SCAN_MAGIC  0x42534331u
#define TERR_BEACH_LAYER_DAMP   1u
#define TERR_BEACH_LAYER_DRIFT  2u
#define TERR_BEACH_LAYER_SHELL  3u
#define TERR_BEACH_LAYER_PEBBLE 4u

bool terr_beach_scan_ready()
{
    return PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 0u) == TERR_BEACH_SCAN_MAGIC;
}

uint terr_beach_scan_slot(uint i)
{
    uint w = PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 2u + (i >> 1u));
    uint s = ((i & 1u) != 0u) ? (w >> 16u) : (w & 0xFFFFu);
    return (s < HIT_TEXTURES) ? s : 0u;
}

float terr_beach_scan_tile_m(uint i)
{
    return uintBitsToFloat(PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 16u + i));
}

uvec3 terr_beach_scan_slots()
{
    if (!terr_beach_scan_ready())
        return uvec3(0u);
    uvec3 s = uvec3(terr_beach_scan_slot(0u), terr_beach_scan_slot(1u), terr_beach_scan_slot(2u));
    return (s.x != 0u && s.y != 0u && s.z != 0u) ? s : uvec3(0u);
}

// The beach boulders' mask (slot 11; its box in world units in words 22..25): R the collar of
// grit at a boulder's foot, G the sand drifted into its lee, B the scour ring.
vec3 terr_beach_rock_mask(vec2 p_wu, float px_wu)
{
    uint ms = terr_beach_scan_slot(11u);
    if (ms == 0u)
        return vec3(0.0);
    vec2 inv = vec2(uintBitsToFloat(PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 24u)),
                    uintBitsToFloat(PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 25u)));
    vec2 uv = (p_wu - vec2(uintBitsToFloat(PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 22u)),
                           uintBitsToFloat(PBR_MAT_WORD(TERR_BEACH_SCAN_MAT_ID, 23u)))) * inv;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return vec3(0.0);
    vec2 du = px_wu * inv;
    return textureGrad(hit_textures[ms], uv, vec2(du.x, 0.0), vec2(0.0, du.y)).rgb;
}

vec2 terr_beach_scan_tiles_m()
{
    return vec2(terr_beach_scan_tile_m(0u), terr_beach_scan_tile_m(1u));
}

// One scanned layer over the beach grain, blended by its height so that its edge follows its
// own stones and grains: w is how much of it the place has (0..1). Returns the blend used.
float terr_beach_scan_layer(uint layer, float contrast, float w, vec2 p_m, float px_m,
    inout vec2 bm_slope, inout float micro_ao, inout float toksvig_r, inout float mica, inout float micro_mul)
{
    if (w < 0.004)
        return 0.0;
    uint ns = terr_beach_scan_slot(1u + 2u * layer);
    uint os = terr_beach_scan_slot(2u + 2u * layer);
    if (ns == 0u || os == 0u)
        return 0.0;
    float inv_tile = 1.0 / clamp(terr_beach_scan_tile_m(1u + layer), 0.25, 16.0);
    // each layer turned and offset so that no two tile together
    float ang = 0.9 + 1.7 * float(layer);
    mat2 rot = mat2(cos(ang), sin(ang), -sin(ang), cos(ang));
    vec2 uv = (rot * p_m) * inv_tile + vec2(0.37, 0.61) * float(layer);
    float du = px_m * inv_tile;
    vec4 ln = textureGrad(hit_textures[ns], uv, vec2(du, 0.0), vec2(0.0, du));
    vec4 lo = textureGrad(hit_textures[os], uv, vec2(du, 0.0), vec2(0.0, du));
    float b = clamp((w + (ln.a - 0.5) * 0.70 - 0.5) / 0.22 + 0.5, 0.0, 1.0);
    if (b <= 0.0)
        return 0.0;
    vec3 lnn = (ln.rgb * 255.0 - vec3(128.0)) / vec3(127.0);  // as terr_decode_slope, below
    vec2 ls = lnn.xy / max(lnn.z, 0.25);
    bm_slope = mix(bm_slope, transpose(rot) * ls, b);
    micro_ao = mix(micro_ao, lo.r, b);
    toksvig_r = mix(toksvig_r, lo.g, b);
    mica = mix(mica, lo.b * 0.35, b);
    micro_mul = mix(micro_mul, mix(1.0, mix(0.25, 1.75, lo.a), contrast), b);
    return b;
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

const float TERR_SNORM8_SCALE = 255.0 / 127.0;
const float TERR_SNORM8_BIAS  = 128.0 / 127.0;

float terr_pom_lod(float du_uv)
{
    return clamp(log2(max(du_uv * 512.0, 1.0)), 0.0, 2.5);
}

// Clean band-limited 3-step linear + linear-root Parallax Occlusion Mapping.
// Samples baked RGBA8 LUT height channel (R if use_r, else A) at footprint-matched pom_lod.
vec2 terr_pom_march(uint slot, vec2 uv0, vec2 ray_uv, float depth_scale, float amp, bool use_r,
                    float pom_lod, out float out_h, out float out_t)
{
    const int STEPS = 3;
    const float INV_STEPS = 1.0 / 3.0;
    vec2 step_uv = ray_uv * (depth_scale * INV_STEPS);
    float prev_l = 1.0, cur_l = 1.0;
    vec4 s0 = textureLod(hit_textures[slot], uv0, pom_lod);
    float raw0 = use_r ? s0.r : s0.a;
    float prev_h = clamp(0.5 + (raw0 - 0.5) * amp, 0.0, 1.0);
    float cur_h = prev_h;
    vec2 prev_u = uv0, cur_u = uv0;
    float prev_t = 0.0, cur_t = 0.0;

    for (int s = 0; s < STEPS; s++)
    {
        if (cur_h >= cur_l)
            break;
        prev_l = cur_l; prev_h = cur_h; prev_u = cur_u; prev_t = cur_t;
        cur_l -= INV_STEPS;
        cur_t += INV_STEPS;
        cur_u += step_uv;
        vec4 si = textureLod(hit_textures[slot], cur_u, pom_lod);
        float rawi = use_r ? si.r : si.a;
        cur_h = clamp(0.5 + (rawi - 0.5) * amp, 0.0, 1.0);
    }

    float d0 = max(prev_l - prev_h, 0.0);
    float d1 = max(cur_h - cur_l, 0.0);
    float w0 = (d0 + d1 > 1.0e-5) ? clamp(d0 / (d0 + d1), 0.0, 1.0) : 0.0;
    out_h = mix(prev_h, cur_h, w0);
    out_t = mix(prev_t, cur_t, w0);
    return mix(prev_u, cur_u, w0);
}

// Fast distance-adaptive 1..2-tap analytic horizon self-shadowing along live sun direction.
// sun_uv_dir = (L_ts.x * uv_scale_x, L_ts.y * uv_scale_y), lz = L_ts.z.
// Returns visibility in [1 - strength, 1]. Skips all taps when fade <= 0.001 or back-facing sun.
float terr_horizon_shadow(uint slot, vec2 uv, float h0, vec2 sun_uv_dir, float lz,
                          float depth_scale, float amp, bool use_r, float strength, float fade,
                          float pom_lod, bool two_tap)
{
    if (fade <= 0.001 || lz <= 0.03)
        return 1.0;
    float sun_gate = smoothstep(0.03, 0.16, lz);
    vec2 sun_uv = sun_uv_dir * (depth_scale / max(lz, 0.22));
    float slen = length(sun_uv);
    float max_step = max(length(sun_uv_dir), 1.0e-4) * depth_scale * 3.4;
    if (slen > max_step)
        sun_uv *= (max_step / slen);

    vec4 s1 = textureLod(hit_textures[slot], uv + sun_uv * 0.42, pom_lod);
    float h1 = clamp(0.5 + ((use_r ? s1.r : s1.a) - 0.5) * amp, 0.0, 1.0);
    float occ = max(h1 - (h0 + 0.34), 0.0) * 3.0;
    if (two_tap)
    {
        vec4 s2 = textureLod(hit_textures[slot], uv + sun_uv * 0.96, pom_lod);
        float h2 = clamp(0.5 + ((use_r ? s2.r : s2.a) - 0.5) * amp, 0.0, 1.0);
        occ = max(occ, max(h2 - (h0 + 0.78), 0.0) * 2.1);
    }
    occ = clamp(occ, 0.0, 1.0);
    return 1.0 - occ * strength * fade * sun_gate;
}
#endif

// Smooth distance + footprint + grazing-angle POM weight (skips POM & horizon shadow loops >= 30m).
float terr_pom_fade(float dist_m, float px_m, float vz_abs)
{
    return (1.0 - smoothstep(18.0, 30.0, dist_m))
         * (1.0 - smoothstep(0.036, 0.095, px_m))
         * smoothstep(0.08, 0.28, vz_abs);
}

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
// Prevailing meadow breeze basis for anisotropic wind-bent grass sweeps (~32 deg rotation)
const vec2 TERR_WIND_R0 = vec2(0.8480481, -0.5299193);
const vec2 TERR_WIND_R1 = vec2(0.5299193,  0.8480481);
const vec3 TERR_LUM = vec3(0.25, 0.62, 0.13);

// Select Nyquist-matched mip >= 1.0 for P=32 C2 noise on a 512^2 RGBA8 LUT:
// mip 1 (256^2 = 8 texels/cell = 4x Nyquist) keeps the entire noise working set <= 256 KB in L1/L2!
float terr_noise_lod(float px_lattice)
{
    return clamp(log2(max(px_lattice * 16.0, 2.0)), 1.0, 5.0);
}

// Fast value-only 2D noise in [-1, 1] at explicit mip level (1-tap hardware-filtered RGBA8 LUT).
float terr_val2_lod(vec2 q, float lod)
{
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = terr_lut_noise_slot();
    if (nslot != 0u)
        return textureLod(hit_textures[nslot], q * (1.0 / 32.0), lod).r * TERR_SNORM8_SCALE - TERR_SNORM8_BIAS;
#endif
    return 0.5 * (sin(q.x * 1.9 + q.y * 0.8) + sin(q.y * 2.1 - q.x * 0.7));
}

// Two independent value-noise channels (.r = seed 0, .a = seed 7) in [-1, 1]^2 from ONE texture tap.
vec2 terr_val2_pair_lod(vec2 q, float lod)
{
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = terr_lut_noise_slot();
    if (nslot != 0u)
        return textureLod(hit_textures[nslot], q * (1.0 / 32.0), lod).ra * TERR_SNORM8_SCALE - TERR_SNORM8_BIAS;
#endif
    return vec2(0.5 * (sin(q.x * 1.9 + q.y * 0.8) + sin(q.y * 2.1 - q.x * 0.7)),
                0.5 * (sin(q.x * 1.3 - q.y * 1.7) + sin(q.y * 1.5 + q.x * 1.1)));
}

float terr_val2(vec2 q)
{
    return terr_val2_lod(q, 1.0);
}

// Universal 2-octave world-space macro tiling breakup (~3.6m + ~19.2m from baked NOISE LUT).
// Breaks up 2001 256x256 wallpaper repetition across 100m spans while preserving Bungie's palette.
// Returns: x = broad macro [-1,1], y = mid-scale [-1,1], z = moisture/frost/dust [0,1], w = albedo_mul [0.90,1.10].
vec4 terr_macro_breakup(vec2 p_m, float px_m)
{
    float mid = terr_val2_lod(p_m * 0.28 + vec2(1.7, -3.1), terr_noise_lod(px_m * 0.28));
    float mac = terr_val2_lod((TERR_SPIN * p_m) * 0.052 + vec2(-4.3, 2.9), 1.0);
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
        // Floor footprint at mip 1 (256^2 = 8 texels/cell) so noise never spills mip 0 into L1/L2
        float d = max(px * rate * INV_P, 1.0 / 256.0);
        vec3 raw = textureGrad(hit_textures[nslot], p * (rate * INV_P), vec2(d, 0.0), vec2(0.0, d)).rgb;
        return vec3(raw.x * TERR_SNORM8_SCALE - TERR_SNORM8_BIAS,
                    (raw.yz * TERR_SNORM8_SCALE - TERR_SNORM8_BIAS) * 4.0) * w;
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

// Footprint-band-limited stochastic ice-crystal micro-glints in direct sunlight (zero fireflies!).
// Strictly Nyquist-filtered by pixel footprint px_m, distance dist_m, and live sun half-vector h_sun.
float terr_snow_glint_band(vec2 p_m, vec3 h_sun, float freq, float px_m, float crust, uint seed)
{
    float aa = 1.0 - smoothstep(0.08, 0.28, px_m * freq);
    if (aa <= 0.001)
        return 0.0;
    vec2 q = p_m * freq;
    ivec2 cell = ivec2(floor(q));
    uint h0 = terr_cell_hash(cell, seed);
    float prob = float(h0 & 0xFFFFu) * (1.0 / 65535.0);
    float thresh = mix(0.930, 0.855, crust);
    if (prob < thresh)
        return 0.0;

    uint h1 = h0 * 747796405u + 2891336453u;
    vec2 shift = vec2(float(h1 & 0xFFu), float((h1 >> 8u) & 0xFFu)) * (1.0 / 255.0) - 0.5;
    vec2 dv = fract(q) - 0.5 - 0.54 * shift;
    float r2 = dot(dv, dv);
    float spot = exp(-28.0 * r2);
    if (spot <= 0.01)
        return 0.0;

    // Deterministic ice-crystal facet normal catching direct sunlight smoothly
    vec2 tilt = (vec2(float((h1 >> 16u) & 0xFFu), float((h1 >> 24u) & 0xFFu)) * (1.0 / 255.0) - 0.5) * 0.92;
    vec3 n_c = normalize(vec3(tilt.x, tilt.y, 1.0));
    float spec = pow(max(dot(n_c, h_sun), 0.0), 14.0);
    float bright = (prob - thresh) / max(1.0 - thresh, 0.01);
    return clamp(spot * spec * (0.45 + 0.55 * bright) * aa, 0.0, 1.0);
}

float terr_snow_glint(vec2 p_m, vec3 v, vec3 sun_dir, float px_m, float dist_m, float crust, float sun_vis)
{
    float dist_fade = (1.0 - smoothstep(6.0, 18.0, dist_m)) * smoothstep(0.05, 0.22, sun_dir.z) * sun_vis;
    if (dist_fade <= 0.001)
        return 0.0;
    vec3 h_sun = normalize(v + sun_dir);
    float g0 = terr_snow_glint_band(TERR_SPIN * p_m, h_sun, 15.5, px_m, crust, 811u);
    float g1 = terr_snow_glint_band(TERR_LAND_ROT * p_m + vec2(2.3, -1.7), h_sun, 7.8, px_m, crust, 947u) * 0.72;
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
    float sw_w    = 1.0 - smoothstep(0.22, 0.60, px_mid_m);
    float sw_h2_w = 1.0 - smoothstep(0.11, 0.32, px_mid_m);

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

        float sw_amp_m = (0.022 + 0.012 * loose) * sw_env * sw_w;
        vec2 grad_s = (sw_amp_m * dsw_dphi) * dphi_ds + sw_mound.yz * (0.022 * sw_w);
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

        float bm_amp_m = (0.078 + 0.026 * loose) * bm_env * bm_w;
        vec2 grad_b = (bm_amp_m * dbm_dphi) * dbm_ds + bm_bank.yz * (0.032 * bm_w);
        bm_slope = grad_b.x * BM_R0 + grad_b.y * BM_R1;
        bm_val = (0.68 * bm_wave * bm_env + 0.32 * bm_bank.x) * bm_w;
    }

    out_slope  = sw_slope + bm_slope;
    out_crest  = clamp(0.58 * sw_val + 0.42 * bm_val, -1.0, 1.0);
    out_cavity = clamp(1.0 + 0.085 * sw_val + 0.070 * bm_val, 0.84, 1.16);
    out_tint   = clamp(0.50 * sw_val + 0.50 * bm_val, -1.0, 1.0);
}

// Unified Organic Grass-Canopy BRDF + Fibrous Turf-Thatch Depth (Wave 53.5A):
// Faithfully realizes Bungie's iconic Halo CE wild olive/sage-gold ringworld turf across ALL grassy
// biomes (0 = BEACH coastal turf, 1 = DESERT Blood Gulch valleys, 2 = FOREST/SWAMP a30/beavercreek/
// timberland/infinity/c10 meadows), strictly albedo-faithful to Bungie's retail diffuse:
//   1. Near/mid (0..32m): 5-step band-limited POM + 3-tap live-sun horizon self-shadowing into the
//      organic fibrous thatch/loam heightfield (loop-skipped >= 32m for zero distant cost).
//   2. All-distance (0..inf): subtle view-angle thatch reveal, sun-gated warm velvet & backlit
//      chlorophyll sheen (zero chalk-white grazing blowout on slopes), and 10..40m wind-swept
//      meadow waves + hollow/crest moisture variation.
//   3. Seamless value, hue, and matte-waxy roughness handoff with 3D grass blades (zero dark mud pits).
void terr_eval_grass_canopy(vec2 p_m, vec2 pl_m, vec2 rq_wu, vec2 pom_ray_m,
                            vec3 bn, vec3 v, vec3 sun_dir, vec4 macro,
                            float dist_m, float px, float px_m,
                            float slope_fade, float vz_abs,
                            vec3 albedo, float grass_w, float soil_cavity, int grass_biome,
                            out vec3 out_col, out vec2 out_slope, out float out_rough,
                            out vec3 out_f0, out vec3 out_f90)
{
    bool is_desert = (grass_biome == 1);
    bool is_forest = (grass_biome == 2);

    // 1. Broad-scale living meadow variation (10..40m hollows/crests + wind-bent sweeps + 2..5m mottling)
    float vigor_hi = (px_m * 13.4 < 0.78)
        ? terr_val2_lod(pl_m * 13.4, terr_noise_lod(px_m * 13.4))
        : 0.0;
    float vigor = clamp(0.49 + 0.56 * terr_val2_lod(pl_m * vec2(2.20, 1.38), terr_noise_lod(px_m * 2.20))
                      + 0.32 * terr_val2_lod(pl_m * 4.92, terr_noise_lod(px_m * 4.92))
                      + 0.16 * vigor_hi, 0.0, 1.0);
    // Exact rotated-lattice dry patch field aligned 1:1 with xgpu_vulkan_terrain.c (0.68 & 2.45 wu^-1)
    float patch_hi = (px * 2.45 < 0.78)
        ? terr_val2_lod(rq_wu * 2.45, terr_noise_lod(px * 2.45))
        : 0.0;
    float patch_dry = 0.62 * (0.5 + 0.5 * terr_val2_lod(rq_wu * 0.68, terr_noise_lod(px * 0.68)))
                    + 0.38 * (0.5 + 0.5 * patch_hi);
    float border_dry = 1.0 - smoothstep(0.08, 0.50, grass_w);
    float soil_arid = smoothstep(0.62, 1.42, albedo.r / max(0.015, albedo.g));

    // Broad (~23m..34m) dual-channel noise reused for both moisture hollow and turf UV low-freq warp
    vec2 broad_pair = terr_val2_pair_lod(p_m * 0.043 + vec2(-5.3, 1.9), 1.0);
    float broad_hollow = broad_pair.x;
    float hollow_lush = clamp(0.50 + 0.30 * broad_hollow + 0.22 * macro.x
                            + 0.12 * (bn.z - 0.85) * 2.5, 0.0, 1.0);
    float dry_crest = clamp(1.0 - hollow_lush + 0.22 * (patch_dry - 0.5), 0.0, 1.0);

    // Mid-scale (~2.2m..4.5m) soft meadow mottling keeps 35..120m hills organically varied, never flat paint
    float tussock_m = 0.50 + 0.28 * terr_val2_lod(pl_m * 0.46 + vec2(2.3, -1.9), terr_noise_lod(px_m * 0.46))
                    + 0.18 * macro.y;
    float tussock_patch = clamp(tussock_m, 0.0, 1.0);

    // Anisotropic 10..38m wind-bent meadow sweeps (stretched ~3.2:1 across breeze axis)
    vec2 w_m = vec2(dot(p_m, TERR_WIND_R0), dot(p_m, TERR_WIND_R1));
    vec3 w_band0 = terr_field2_cubic(w_m * vec2(0.032, 0.105) + vec2(1.4, -2.6), 1.0, px_m * 0.06);
    float w_band1 = terr_val2_lod(w_m * vec2(0.068, 0.210) + vec2(-4.1, 3.3), terr_noise_lod(px_m * 0.21));
    float wind_wave = clamp(0.66 * w_band0.x + 0.34 * w_band1, -1.0, 1.0);
    // Coherent wind-combed canopy normal lean survives FSR + ReBLUR across entire valleys
    vec2 wind_slope = (TERR_WIND_R0 * (0.080 + 0.095 * wind_wave)
                     + TERR_WIND_R1 * (0.038 * w_band0.z)) * (0.55 + 0.45 * grass_w);

    vec2 p_wu = p_m * TERR_M_TO_WU;
    vec3 g_macro = terr_field2_cubic(TERR_LAND_ROT * p_wu, 1.8, px);
    vec2 macro_slope = transpose(TERR_LAND_ROT) * (g_macro.yz * 0.072);

    // 2. Near/Mid Fibrous Turf-Thatch Parallax Depth + Live-Sun Horizon Self-Shadowing
    vec2 micro_slope = vec2(0.0);
    float h_canopy = 0.52;
    float thatch_ao = 0.82;
    float toksvig_r = 0.76;
    float tip_density = 0.54;
    float turf_mod = 1.0;
    float turf_sun_vis = 1.0;
    float ray_depth_t = 0.0;
    float canopy_pom_fade = 0.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 turf_slots = terr_lut_turf_micro_slots();
    if (turf_slots.x != 0u)
    {
        const float POM_DEPTH_TURF_M = 0.068;
        canopy_pom_fade = (1.0 - smoothstep(18.0, 32.0, dist_m))
                        * (1.0 - smoothstep(10.0, 16.0, dist_m))
                        * (1.0 - smoothstep(0.040, 0.120, px_m))
                        * slope_fade * smoothstep(0.08, 0.26, vz_abs)
                        * smoothstep(0.15, 0.40, grass_w);
        // Two-scale low-frequency warp (~8m + ~23m) from 1 packed pair + reused broad_pair
        vec2 uv_warp = terr_val2_pair_lod(p_m * 0.120 + vec2(4.1, -2.3), terr_noise_lod(px_m * 0.120)) * 0.11
                     + broad_pair * 0.07;
        vec2 uv_turf = TERR_LAND_ROT * p_wu + uv_warp;
        if (canopy_pom_fade > 0.001)
        {
            float turf_lod = terr_pom_lod(px);
            vec2 ray_uv = TERR_LAND_ROT * (pom_ray_m * TERR_M_TO_WU);
            float h_hit, t_hit;
            uv_turf = terr_pom_march(turf_slots.x, uv_turf, ray_uv,
                POM_DEPTH_TURF_M * canopy_pom_fade, 1.0, false, turf_lod, h_hit, t_hit);
            ray_depth_t = t_hit;
            vec2 sun_uv_dir = TERR_LAND_ROT * (sun_dir.xy * TERR_M_TO_WU);
            turf_sun_vis = terr_horizon_shadow(turf_slots.x, uv_turf, h_hit,
                sun_uv_dir, sun_dir.z, POM_DEPTH_TURF_M * 1.35, 1.0, false, 0.36, canopy_pom_fade,
                turf_lod, false);
        }

        vec4 tn = textureGrad(hit_textures[turf_slots.x], uv_turf, vec2(px, 0.0), vec2(0.0, px));
        vec4 to = textureGrad(hit_textures[turf_slots.y], uv_turf, vec2(px, 0.0), vec2(0.0, px));
        micro_slope = transpose(TERR_LAND_ROT) * terr_decode_slope(tn.rgb);
        h_canopy = tn.a;
        thatch_ao = clamp(to.r, 0.32, 1.0);
        toksvig_r = clamp(to.g, 0.62, 0.90);
        tip_density = to.b;
        turf_mod = mix(0.25, 1.75, to.a);
    }
    else
#endif
    {
        vec3 g_fb = terr_field2_cubic(TERR_LAND_ROT * p_wu, 12.0, px);
        micro_slope = transpose(TERR_LAND_ROT) * (g_fb.yz * 0.14);
        h_canopy = clamp(0.52 + 0.26 * g_fb.x, 0.16, 0.94);
        thatch_ao = clamp(0.76 + 0.20 * g_fb.x, 0.36, 1.0);
        tip_density = clamp(0.50 + 0.40 * g_fb.x, 0.0, 1.0);
        turf_mod = clamp(1.0 + 0.12 * g_fb.x, 0.80, 1.18);
    }

    // 3. All-Distance Organic Grass-Canopy Reflectance (0..inf m)
    // (A) Subtle Beer-Lambert view-angle thatch reveal (steep gaze sees slightly deeper into
    //     warm root-thatch/loam pores; grazing gaze sees across upper matted grass fibers).
    float mu_v = clamp(dot(bn, v), 0.06, 1.0);
    float tau_canopy = mix(0.80, 1.65, clamp(grass_w * (0.50 + 0.50 * vigor), 0.0, 1.0));
    float tip_view = clamp(1.0 - exp(-tau_canopy / max(mu_v, 0.16)), 0.0, 1.0);
    float thatch_reveal = clamp((1.0 - tip_view) * 1.15, 0.0, 1.0);

    // Wave 56B: Physical Canopy-Shadowed Turf Bed underneath the 3D Grass Blade Carpet (0..68m)
    // seamlessly relaxing into vibrant Classic Halo 1 emerald meadow optics at far distances (68..inf m).
    // Destroys the "dark cutouts glued onto bright yellow wallpaper" inversion: dark shaded humus/turf
    // floor -> dark blade roots (0.18 AO) -> deep emerald blades -> sunlit translucent chlorophyll tips!
    float fg_bed = 1.0 - smoothstep(10.0, 30.0, dist_m);
    float carpet_bed_w = (1.0 - smoothstep(22.0, 68.0, dist_m)) * smoothstep(0.10, 0.44, grass_w);
    float canopy_elev = clamp(mix(h_canopy, max(h_canopy, 0.36 + 0.48 * tip_density),
                                  1.0 - thatch_reveal * 0.65) * (0.88 + 0.22 * tussock_patch), 0.0, 1.0);
    float crown_mask = smoothstep(0.20, 0.80, canopy_elev);

    // Physical canopy interception AO: dense overhead 3D blades shadow the soil bed (~0.46..0.64)
    // near/mid, relaxing smoothly to full sunlit canopy luminance beyond 68m for seamless horizon blending.
    float vol_ray_ao = mix(1.0, exp(-0.42 * ray_depth_t), canopy_pom_fade * 0.60);
    float ao_base = mix(0.54, 0.96, clamp((thatch_ao - 0.32) * (1.0 / 0.68), 0.0, 1.0));
    float ao_view = mix(ao_base, 1.0, tip_view * 0.24);
    float bed_canopy_ao = mix(1.0, mix(0.46, 0.64, crown_mask), carpet_bed_w);
    float root_ground = mix(1.0, 0.86, fg_bed * (1.0 - crown_mask));
    float cavity_occ = clamp(ao_view * vol_ray_ao * turf_sun_vis * root_ground * bed_canopy_ao
                           * mix(0.86, 1.04, soil_cavity), 0.26, 1.06);

    // Classic Halo 1 turf strata modulated by Bungie's retail diffuse:
    // On DESERT_HARDPAN (Blood Gulch), Bungie's ground texture is yellow-olive in the bands where
    // the grass blends into the dirt and deep green inside the lawns. A texel's g/r follows the
    // painted blades (0.8 to 1.25 inside one lawn), so desert_yellow answers only to the low end
    // (under 0.86, the margins' texels) and to border_dry: the lawns' interior turf is as it was.
    // FOREST & BEACH remain 100% unchanged!
    float desert_gr = albedo.g / max(albedo.r, 0.008);
    float desert_yellow = is_desert
        ? clamp(smoothstep(0.86, 0.72, desert_gr) * 0.85 + border_dry * 0.40, 0.0, 1.0)
        : 0.0;

    vec3 thatch_scale = is_desert
        ? mix(vec3(0.56, 0.68, 0.42), vec3(0.66, 0.62, 0.36), desert_yellow)
        : (is_forest ? vec3(0.48, 0.66, 0.38) : vec3(0.54, 0.68, 0.42));
    vec3 lush_mod = is_desert
        ? mix(vec3(0.82, 1.12, 0.72), vec3(1.06, 1.00, 0.62), desert_yellow)
        : (is_forest ? vec3(0.76, 1.14, 0.70) : vec3(0.80, 1.12, 0.72));
    vec3 warm_mod = is_desert
        ? mix(vec3(0.96, 1.10, 0.68), vec3(1.14, 1.02, 0.60), desert_yellow)
        : (is_forest ? vec3(0.90, 1.12, 0.70) : vec3(0.94, 1.10, 0.70));

    vec3 thatch_col = albedo * thatch_scale;
    float wave_warm = clamp(dry_crest * 0.55 + 0.16 * (1.0 - vigor) + 0.16 * wind_wave
                          + (is_desert ? 0.30 * desert_yellow : 0.0), 0.0, 1.0);
    vec3 blade_body = albedo * mix(lush_mod, warm_mod, wave_warm);
    vec3 blade_tip  = blade_body * (is_desert
        ? mix(vec3(1.08, 1.12, 0.82), vec3(1.16, 1.08, 0.72), desert_yellow)
        : vec3(1.08, 1.12, 0.82));

    // Restrained cured dry-straw wisps strictly on arid dirt/sand border transitions (keep lush interiors emerald!)
    float dry_scale = is_desert ? mix(0.16, 0.28, desert_yellow) : (is_forest ? 0.08 : 0.18);
    float border_scale = is_desert ? mix(0.30, 0.42, desert_yellow) : (is_forest ? 0.08 : 0.26);
    float dry_patch = smoothstep(0.32, 0.88, (1.0 - vigor) * 0.48 + 0.36 * (patch_dry - 0.5)
                               + 0.16 * soil_arid + 0.18 * g_macro.x
                               + (is_desert ? 0.24 * desert_yellow : 0.0)) * dry_scale;
    float border_straw = border_dry * (0.48 + 0.46 * patch_dry + 0.14 * soil_arid) * border_scale;
    float straw_tip = smoothstep(0.42, 0.88, canopy_elev + 0.16 * (tip_density - 0.5))
                    * clamp(0.10 * dry_scale + 0.54 * max(dry_patch, border_straw), 0.0, 1.0);
    float straw_w = clamp(max(border_straw * 0.68, dry_patch * 0.22 + straw_tip * 0.32)
                        * mix(1.0, is_desert ? mix(0.35, 0.62, desert_yellow) : 0.35, carpet_bed_w), 0.0, 0.56);
    vec3 straw_col = mix(albedo * vec3(1.08, 0.96, 0.60), vec3(0.30, 0.23, 0.080), 0.26)
                   * clamp(0.90 + 0.20 * (turf_mod - 1.0) + 0.08 * wind_wave, 0.78, 1.14);

    // Layered vertical canopy blend: dark humus/thatch bed -> blade body -> sunlit tips
    vec3 canopy_col = mix(thatch_col, mix(blade_body, blade_tip, smoothstep(0.42, 0.88, canopy_elev)), crown_mask);
    // Deepen soil bed chlorophyll richness where dense 3D grass sits overhead (keep Blood Gulch yellow-olive warm!)
    vec3 bed_chroma_mul = is_desert
        ? mix(vec3(0.84, 1.02, 0.80), vec3(1.00, 0.94, 0.72), desert_yellow)
        : vec3(0.84, 1.02, 0.80);
    canopy_col *= mix(vec3(1.0), bed_chroma_mul, carpet_bed_w * 0.75);
    canopy_col = mix(canopy_col, straw_col, straw_w);
    float macro_tussock = clamp(0.92 + 0.16 * tussock_patch + 0.05 * wind_wave, 0.84, 1.12);
    canopy_col *= cavity_occ * clamp(turf_mod, 0.78, 1.18) * macro_tussock * macro.w;

    // Wave 57A: Radiometric Shadowed Chlorophyll Humus Ground Coupling (0..68m)
    // Shift the under-canopy bed toward deep shadowed humus/thatch whose hue & value physically
    // match the shaded 3D blade roots (preserving Blood Gulch's warm yellow-olive vs olive-green patches!).
    float humus_luma = max(dot(albedo, TERR_LUM), 0.035);
    vec3 desert_humus_base = mix(vec3(0.028, 0.076, 0.014), vec3(0.056, 0.054, 0.016), desert_yellow);
    vec3 deep_emerald_humus = (is_forest
        ? vec3(0.022, 0.072, 0.013)
        : (is_desert ? desert_humus_base : vec3(0.026, 0.078, 0.015)))
        * clamp(pow(humus_luma / 0.14, 0.45), 0.65, 1.35)
        * mix(0.72, 1.12, crown_mask)
        * macro.w;
    float humus_bed_w = carpet_bed_w * smoothstep(0.12, 0.36, grass_w) * mix(0.76, 0.56, crown_mask);
    canopy_col = mix(canopy_col, deep_emerald_humus, humus_bed_w * 0.65);

    // (B) Restrained Sun-Gated Grazing Velvet & Backlit Translucency:
    //     Strictly gated by ndl_canopy so shaded slopes stay clean and grounded with ZERO chalk-white
    //     grazing sheen blowout, while sunlit wind-swept crests catch subtle warm Halo velvet.
    float sun_up = smoothstep(0.04, 0.24, sun_dir.z);
    float ndl_canopy = smoothstep(0.06, 0.38, dot(bn, sun_dir));
    float graze_velvet = pow(clamp(1.0 - mu_v, 0.0, 1.0), 4.0) * smoothstep(0.04, 0.22, mu_v);
    float backlit = pow(max(dot(-v, sun_dir), 0.0), 3.2);
    float sun_gate = sun_up * ndl_canopy * mix(0.45, 1.0, turf_sun_vis);

    vec3 sss_live = is_desert
        ? (blade_tip * mix(vec3(1.04, 1.24, 0.64), vec3(1.16, 1.10, 0.62), desert_yellow))
        : (blade_tip * vec3(1.04, 1.24, 0.64));
    vec3 vel_live = is_desert
        ? (blade_tip * mix(vec3(0.98, 1.12, 0.76), vec3(1.08, 1.02, 0.70), desert_yellow))
        : (blade_tip * vec3(0.98, 1.12, 0.76));
    vec3 sss_tint = mix(sss_live, straw_col * vec3(1.10, 1.04, 0.72), straw_w);
    vec3 velvet_tint = mix(vel_live, straw_col * vec3(1.04, 0.98, 0.78), straw_w);

    // Suppress grazing glow on the shadowed bed right under 3D grass; full velvet/backlit on distant hills
    float canopy_glow_w = mix(1.0, 0.28, carpet_bed_w);
    float velvet_w = graze_velvet * tip_view * (0.25 + 0.75 * crown_mask)
                   * sun_gate * (0.90 + 0.18 * wind_wave) * canopy_glow_w;
    float backlit_w = backlit * tip_view * (0.25 + 0.75 * crown_mask) * sun_gate * canopy_glow_w;

    canopy_col += velvet_tint * (0.08 * velvet_w) + sss_tint * (0.18 * backlit_w);

    // 4. Canopy Slope, Matte-Waxy Roughness (0.62..0.90) & Restrained Cuticle Fresnel
    float dist_blend = smoothstep(14.0, 52.0, dist_m);
    out_col = clamp(canopy_col, 0.0, 1.0);
    out_slope = wind_slope + macro_slope + micro_slope * mix(0.95, 0.68, dist_blend);

    // Matte-waxy continuity with 3D grass blades: upper wind-combed fibers (0.62..0.74),
    // entangled dry stems (0.76..0.84), recessed mossy loam pockets (0.84..0.90).
    float tip_smooth = crown_mask * tip_view * (0.50 + 0.50 * tip_density);
    float wind_align = clamp(0.5 + 0.5 * wind_wave, 0.0, 1.0);
    float base_r = toksvig_r - 0.045 * wind_align * tip_smooth + 0.055 * straw_w + 0.040 * dist_blend;
    out_rough = clamp(mix(0.89, base_r, 0.45 + 0.55 * crown_mask), 0.62, 0.90);

    // Physical waxy cuticle F0 (0.012..0.028) + restrained olive/straw F90 (0.12..0.30) matching 3D blades
    // with grazing silhouette damping so steep/grazing grass slopes never blow out chalk-white.
    float f0_val = mix(0.014, 0.024 + 0.004 * wind_align, tip_smooth) * mix(0.65, 1.0, turf_sun_vis);
    f0_val = mix(f0_val, 0.015, straw_w * 0.65);
    f0_val = mix(f0_val, 0.014, dist_blend * 0.55);
    out_f0 = vec3(clamp(f0_val, 0.012, 0.028));

    vec3 f90_green = is_desert
        ? mix(vec3(0.24, 0.28, 0.17), vec3(0.26, 0.23, 0.13), desert_yellow)
        : vec3(0.24, 0.28, 0.17);
    vec3 f90_straw = vec3(0.24, 0.20, 0.12);
    float graze_damp = smoothstep(0.04, 0.26, mu_v);
    vec3 f90_sheen = mix(f90_green, f90_straw, straw_w)
                   * mix(0.55, 1.0, crown_mask)
                   * mix(0.70, 1.0, graze_damp)
                   * mix(1.0, 0.68, dist_blend)
                   * mix(0.70, 1.0, turf_sun_vis);
    out_f90 = clamp(f90_sheen, vec3(0.12), vec3(0.30));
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
    float is_shell = (mineral > 0.72) ? 1.0 : 0.0;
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
        ? mix(1.16, 1.44, (mineral - 0.72) * (1.0 / 0.28))
        : mix(0.42, 0.84, mineral * (1.0 / 0.72));
    return vec4(hit, luma_mul, rim, is_shell);
}

// Unified Toksvig snow-surface evaluator shared by SNOW_DRIFT terrain and SNOW_LEDGE cliffs.
// Samples baked SNOW_MICRO (4.0m wind-sculpted sastrugi) with 5-step POM + secant refinement,
// 3-tap live sun-direction horizon self-shadowing, cool cyan subsurface scatter in shadowed troughs,
// dry-powder vs wind-crust specular contrast, and sun-aligned band-limited ice-crystal glints.
void terr_eval_snow_surface(vec2 p_m, vec2 pom_ray_m, vec3 v, vec3 sun_dir, float px_m, float dist_m,
                            float near_pom, vec3 albedo, vec4 macro,
                            out vec3 out_col, out vec2 out_slope, out float out_rough,
                            out vec3 out_f0, out vec3 out_f90)
{
    vec2 t_m = vec2(dot(p_m, TERR_SNOW_R0), dot(p_m, TERR_SNOW_R1));
    // Gentle low-frequency warp eliminates any visible 4.0m periodicity across wide snow canyons
    vec2 warp = terr_val2_pair_lod(p_m * 0.042 + vec2(3.1, -2.7), 1.0);
    const float INV_TILE_M = 0.25; // 4.0m seamless sastrugi tile
    vec2 uv_s = t_m * INV_TILE_M + warp * 0.13;

    vec2 slope = vec2(0.0);
    float h_s = 0.50;
    float sh_ao = 0.90;
    float sun_vis = 1.0;
    float toksvig_r = 0.64;
    float crust_tex = 0.45;
    float snow_mul = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 sm_slots = terr_lut_snow_micro_slots();
    if (sm_slots.x != 0u)
    {
        const float POM_DEPTH_SNOW_M = 0.040;
        float du = px_m * INV_TILE_M;
        if (near_pom > 0.001)
        {
            float snow_lod = terr_pom_lod(du);
            vec2 ray_t = vec2(dot(pom_ray_m, TERR_SNOW_R0), dot(pom_ray_m, TERR_SNOW_R1));
            float h_hit, t_hit;
            uv_s = terr_pom_march(sm_slots.x, uv_s, ray_t * INV_TILE_M,
                POM_DEPTH_SNOW_M * near_pom, 1.0, false, snow_lod, h_hit, t_hit);
            vec2 sun_t = vec2(dot(sun_dir.xy, TERR_SNOW_R0), dot(sun_dir.xy, TERR_SNOW_R1));
            sun_vis = terr_horizon_shadow(sm_slots.x, uv_s, h_hit,
                sun_t * INV_TILE_M, sun_dir.z, POM_DEPTH_SNOW_M * 1.30, 1.0, false, 0.40, near_pom,
                snow_lod, dist_m < 10.0);
        }

        vec4 sn = textureGrad(hit_textures[sm_slots.x], uv_s, vec2(du, 0.0), vec2(0.0, du));
        vec4 so = textureGrad(hit_textures[sm_slots.y], uv_s, vec2(du, 0.0), vec2(0.0, du));
        vec2 sl_t = terr_decode_slope(sn.rgb);
        slope = sl_t.x * TERR_SNOW_R0 + sl_t.y * TERR_SNOW_R1;
        h_s = sn.a;
        sh_ao = clamp(so.r, 0.36, 1.0);
        toksvig_r = clamp(so.g, 0.30, 0.90);
        crust_tex = so.b;
        snow_mul = mix(0.25, 1.75, so.a);
    }
    else
#endif
    {
        vec3 f_fb = terr_field2_cubic(t_m, 1.6, px_m);
        slope = (f_fb.y * TERR_SNOW_R0 + f_fb.z * TERR_SNOW_R1) * 0.09;
        h_s = clamp(0.5 + 0.25 * f_fb.x, 0.0, 1.0);
        sh_ao = clamp(0.84 + 0.14 * f_fb.x, 0.56, 1.0);
        crust_tex = clamp(0.5 + 0.4 * f_fb.x, 0.0, 1.0);
    }

    // Strong dry-powder vs wind-compacted crust contrast (survives FSR + ReBLUR)
    float ice_hue = smoothstep(0.02, 0.12, albedo.b - albedo.r * 1.02);
    float crust = smoothstep(0.24, 0.78, 0.54 * crust_tex + 0.36 * macro.z + 0.30 * ice_hue);
    float glint = terr_snow_glint(p_m, v, sun_dir, px_m, dist_m, crust, sun_vis);

    // Sculpted sastrugi self-shadowing + natural cool subsurface tint in troughs (preserving retail albedo)
    float trough_occ = clamp((1.0 - sun_vis) * 1.05 + (1.0 - sh_ao) * 0.75 + max(0.0, 0.50 - h_s) * 0.45, 0.0, 1.0);
    vec3 crest_sun = mix(vec3(1.00, 1.00, 1.00), vec3(1.04, 1.03, 1.01), smoothstep(0.54, 0.86, h_s) * sun_vis);
    vec3 sss_tint = mix(crest_sun, vec3(0.76, 0.87, 0.98), trough_occ * 0.42);
    vec3 crust_tint = mix(vec3(1.01, 1.01, 1.00), vec3(0.95, 0.98, 1.02), crust * 0.38);

    out_col = albedo * snow_mul * macro.w * sss_tint * crust_tint * mix(0.76, 1.03, sun_vis);
    // Band-limited direct-sun crystal sparkle lift (clamped cleanly -> zero ReBLUR fireflies)
    out_col += vec3(0.045, 0.058, 0.075) * glint;
    out_slope = slope * mix(0.84, 0.44, crust);
    // Crisp dry-powder roughness (0.76..0.88) vs compacted wind-crust specular (0.28..0.44)
    out_rough = clamp(mix(max(toksvig_r, 0.76), min(toksvig_r, 0.38), crust)
                    + 0.04 * (macro.y * 0.5) - 0.24 * glint, 0.18, 0.88);
    out_f0 = vec3(clamp(mix(0.028, 0.056, crust) * mix(0.65, 1.0, sun_vis) + 0.065 * glint, 0.022, 0.125));
    out_f90 = vec3(clamp(mix(0.66, 0.88, crust) + 0.06 * glint, 0.66, 0.94));
}

// Unified glacial ice evaluator (shared by GLACIAL_ICE terrain and CLIFF_ICE walls):
// Physically flat mirror-clear dark-blue/slate glacial lake ice (crisp reflections, zero lumpy waves)
// over sparse organic 3-depth Snell-refracted internal thermal frost fractures + subtle snow-dust edges.
void terr_eval_glacial_ice(vec2 p_m, vec3 v, vec3 sun_dir, float px_m, float dist_m, vec3 albedo, vec4 macro,
                           out vec3 out_col, out vec2 out_slope, out float out_rough,
                           out vec3 out_f0, out vec3 out_f90)
{
    // Refracted ray inside glacial ice (IOR = 1.31), strictly clamped at grazing angles (>= 0.28)
    vec2 refr_xy = -(v.xy / max(abs(v.z), 0.28)) * (1.0 / 1.31);
    float rlen = length(refr_xy);
    if (rlen > 1.85)
        refr_xy *= (1.85 / rlen);

    float vein_shallow = 0.0;
    float vein_mid = 0.0;
    float vein_deep = 0.0;
    float frac_aa = 1.0 - smoothstep(0.018, 0.090, px_m);

    vec2 p_d0 = p_m + refr_xy * 0.055;
    vec2 p_d1 = p_m + refr_xy * 0.180;
    vec2 p_d2 = p_m + refr_xy * 0.390;
    float cloud_mid  = 0.5 + 0.5 * terr_val2_lod((TERR_SPIN * p_d1) * 0.52 + vec2(2.1, -3.4), terr_noise_lod(px_m * 0.52));
    float cloud_deep = 0.5 + 0.5 * terr_val2_lod((TERR_LAND_ROT * p_d2) * 0.28 + vec2(-4.7, 1.9), terr_noise_lod(px_m * 0.28));

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint vslot = terr_lut_voronoi_slot();
    if (vslot != 0u && frac_aa > 0.001)
    {
        // Strong multi-scale organic domain warp + broad thermal-stress gating eliminates uniform
        // hexagonal/Voronoi tiling mosaic and creates delicate sporadic glacial stress fractures!
        vec2 w_lo = 0.52 * terr_val2_pair_lod(p_d0 * 0.28 + vec2(-3.1, 1.7), terr_noise_lod(px_m * 0.28));
        vec2 w_hi = 0.22 * terr_val2_pair_lod(p_d0 * 1.15, terr_noise_lod(px_m * 1.15));
        vec2 w_tot = w_lo + w_hi;
        float stress_a = smoothstep(0.26, 0.78, 0.50 + 0.38 * macro.x + 0.28 * terr_val2_lod(p_d0 * 0.24 + vec2(1.9, -4.1), terr_noise_lod(px_m * 0.24)));
        float stress_b = smoothstep(0.32, 0.82, 0.50 - 0.32 * macro.x + 0.34 * terr_val2_lod(p_d1 * 0.34 + vec2(-2.7, 3.3), terr_noise_lod(px_m * 0.34)));

        float e0 = textureLod(hit_textures[vslot], (p_d0 * 0.78 + w_tot) * (1.0 / 12.0), 0.0).r;
        float e1 = textureLod(hit_textures[vslot], ((TERR_SPIN * p_d1) * 0.54 + w_tot * 0.72) * (1.0 / 12.0), 0.0).r;
        float e2 = textureLod(hit_textures[vslot], ((TERR_LAND_ROT * p_d2) * 0.36 - w_tot * 0.55) * (1.0 / 12.0), 0.0).r;
        vein_shallow = exp(-pow(e0 / 0.015, 2.0)) * frac_aa * stress_a;
        vein_mid     = exp(-pow(e1 / 0.024, 2.0)) * frac_aa * stress_b;
        vein_deep    = exp(-pow(e2 / 0.036, 2.0)) * frac_aa * (0.45 + 0.55 * stress_a);
    }
#endif

    // Ultra-subtle scoured ice glaze + sparse windblown frost-dust wisps from SNOW_MICRO
    vec2 surf_slope = vec2(0.0);
    float drift_h = 0.4;
    float frost_tex = 0.0;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 sm_slots = terr_lut_snow_micro_slots();
    if (sm_slots.x != 0u)
    {
        vec2 uv_f = (TERR_SPIN * p_m) * 0.25;
        float du = px_m * 0.25;
        vec4 sn = textureGrad(hit_textures[sm_slots.x], uv_f, vec2(du, 0.0), vec2(0.0, du));
        vec4 so = textureGrad(hit_textures[sm_slots.y], uv_f, vec2(du, 0.0), vec2(0.0, du));
        surf_slope = transpose(TERR_SPIN) * terr_decode_slope(sn.rgb);
        drift_h = sn.a;
        frost_tex = so.b;
    }
#endif

    // Sparser, softer frost-dust drift patches so wide lake surfaces stay crystal-clear flat ice
    float snow_collar = smoothstep(0.70, 0.90, 0.58 * macro.z + 0.22 * drift_h + 0.20 * frost_tex);
    float glint = terr_snow_glint(p_m, v, sun_dir, px_m, dist_m, 0.65, 1.0) * (0.15 + 0.85 * snow_collar);

    // Crystal-clear dark-blue/slate glacial depth + delicate internal parallax frost fractures
    float ice_luma = max(dot(albedo, TERR_LUM), 0.14);
    vec3 depth_mod = mix(vec3(0.84, 0.92, 0.99), vec3(1.01, 1.02, 1.03), 0.45 + 0.55 * cloud_mid);
    vec3 col = albedo * depth_mod * mix(0.92, 1.03, cloud_deep) * macro.w;
    vec3 deep_crack = mix(albedo * vec3(0.84, 0.93, 1.04), vec3(0.54, 0.66, 0.78) * (0.65 + 0.65 * ice_luma), 0.26);
    vec3 mid_crack  = mix(albedo * 1.14, vec3(0.76, 0.84, 0.92), 0.22);
    vec3 top_crack  = mix(albedo * 1.24, vec3(0.88, 0.93, 0.97), 0.32);
    col = mix(col, deep_crack, vein_deep * 0.22);
    col = mix(col, mid_crack,  vein_mid * 0.24);
    col = mix(col, top_crack,  vein_shallow * 0.28);

    vec3 collar_col = mix(albedo * 1.10, vec3(0.84, 0.88, 0.93), 0.42) * macro.w;
    col = mix(col, collar_col, snow_collar * 0.34);
    col += vec3(0.030, 0.038, 0.046) * glint;

    out_col = clamp(col, 0.0, 1.0);
    // Physically flat mirror-smooth ice top glaze (zero lumpy macro bump waves!)
    out_slope = surf_slope * mix(0.025, 0.26, snow_collar);
    // Razor-crisp clear lake ice (0.035..0.085) vs soft frosted snow-dust wisps (0.68..0.82)
    float clear_r = 0.035 + 0.045 * cloud_mid + 0.018 * vein_shallow;
    out_rough = clamp(mix(clear_r, 0.74, snow_collar) - 0.08 * glint, 0.035, 0.86);
    // Pure dielectric water-ice Fresnel (IOR 1.31 -> F0 = 0.020) with crisp reflections
    out_f0 = vec3(clamp(mix(0.021, 0.034, snow_collar) + 0.035 * glint, 0.018, 0.090));
    out_f90 = vec3(mix(0.96, 0.76, snow_collar));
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
// How much of the surface terrain_pbr_eval last shaded has grains that glint (0..1): read by
// its one caller, pt_eval_canonical_pbr, beside its outputs
float terr_out_glint = 0.0;

void terrain_pbr_eval(int quality, int biome, vec3 p, vec3 face_n, vec3 base_n, vec3 eye,
                      vec3 base_diffuse, float blend_a, float px,
                      out vec3 out_diffuse, out vec3 out_normal,
                      out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    terr_out_glint = 0.0;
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
    vec4 macro = terr_macro_breakup(p_m, px_m);

    // Lightweight single-step path for secondary RT bounces (wavefront / SER BSP hits)
    if (quality == 1)
    {
        vec3 b1 = terr_field2(p.xy, 8.0, px);
        vec2 slope = b1.yz * 0.036;
        vec3 col = albedo * macro.w * clamp(1.0 + 0.045 * b1.x, 0.86, 1.15);
        float r = 0.86;
        vec3 f0 = vec3(0.022);
        vec3 f90 = vec3(0.42);

        if (TERR_SPEC_TERRAIN(0) && biome == 0)
        {
            float max_rb = max(albedo.r, albedo.b);
            float green_ex = albedo.g - max_rb;
            float g_ratio = albedo.g / max(max_rb, 0.008);
            float chroma_ok = smoothstep(1.01, 1.14, g_ratio) * smoothstep(0.002, 0.012, green_ex);
            float gdom = smoothstep(1.04, 1.22, g_ratio) * smoothstep(0.004, 0.018, green_ex);
            float blend_g = smoothstep(0.22, 0.62, 1.0 - a_clamped);
            float grass_w = clamp(max(blend_g * chroma_ok, gdom), 0.0, 1.0);
            float sand_w = 1.0 - grass_w;
            float z_sh = p.z + 0.04 * macro.x;
            float shore_wet = (1.0 - smoothstep(-0.02, 0.48, z_sh)) * smoothstep(-1.4, -0.10, p.z) * sand_w;
            float luma = dot(col, TERR_LUM);
            vec3 sand_c = mix(col, vec3(luma), 0.08) * vec3(1.05, 1.02, 0.96);
            sand_c *= mix(vec3(1.0), vec3(0.46, 0.49, 0.53), shore_wet);
            vec3 grass_c = col * vec3(0.94, 1.01, 0.88);
            col = mix(grass_c, sand_c, sand_w);
            r = mix(0.78, mix(0.79, 0.20, shore_wet), sand_w);
            f0 = vec3(mix(0.018, mix(0.024, 0.042, shore_wet), sand_w));
            f90 = vec3(mix(0.24, mix(0.50, 0.88, shore_wet), sand_w));
        }
        else if (TERR_SPEC_TERRAIN(1) && biome == 1)
        {
            float max_rb = max(albedo.r, albedo.b);
            float g_ratio = albedo.g / max(albedo.r, 0.008);
            float g_ratio_rb = albedo.g / max(max_rb, 0.008);
            float grass_dom = smoothstep(1.02, 1.18, g_ratio_rb) * smoothstep(0.004, 0.025, albedo.g - max_rb);
            float blend_g = smoothstep(0.30, 0.66, 1.0 - a_clamped);
            float chroma_ok = smoothstep(0.66, 0.78, g_ratio) * smoothstep(0.002, 0.018, albedo.g - albedo.b * 1.15) * (1.0 - smoothstep(0.22, 0.30, albedo.r));
            float grass_w = clamp(max(blend_g * chroma_ok, grass_dom), 0.0, 1.0);
            float bg_yel_b = smoothstep(0.86, 0.72, g_ratio);
            vec3 grass_c = col * mix(vec3(0.95, 1.01, 0.87), vec3(1.03, 0.98, 0.80), bg_yel_b);
            col = mix(col, grass_c, grass_w);
            r = mix(0.90, 0.78, grass_w);
            f0 = vec3(mix(0.018, 0.018, grass_w));
            f90 = vec3(mix(0.28, 0.24, grass_w));
        }
        else if (TERR_SPEC_TERRAIN(2) && biome == 2)
        {
            float max_rb = max(albedo.r, albedo.b);
            float green_ex = albedo.g - max_rb;
            float g_ratio = albedo.g / max(max_rb, 0.008);
            float chroma_ok = smoothstep(1.00, 1.12, g_ratio) * smoothstep(0.001, 0.010, green_ex);
            float moss_dom = smoothstep(1.03, 1.18, g_ratio) * smoothstep(0.003, 0.016, green_ex);
            float blend_g = smoothstep(0.20, 0.58, 1.0 - a_clamped);
            float moss_w = clamp(max(blend_g * chroma_ok, moss_dom), 0.0, 1.0);
            r = mix(0.82, 0.76, moss_w);
            f0 = vec3(mix(0.024, 0.020, moss_w));
            f90 = vec3(mix(0.40, 0.24, moss_w));
        }
        else if (TERR_SPEC_TERRAIN(3) && biome == 3)
        {
            float snow_luma = dot(albedo, TERR_LUM);
            float luma_snow = smoothstep(0.18, 0.42, snow_luma);
            float warm_dirt = smoothstep(0.012, 0.055, albedo.r - albedo.b);
            float snow_w = clamp(a_clamped * luma_snow * (1.0 - 0.85 * warm_dirt), 0.0, 1.0);
            col *= mix(vec3(1.0), vec3(0.96, 0.99, 1.03), snow_w);
            r = mix(0.74, 0.58, snow_w);
            f0 = vec3(mix(0.036, 0.042, snow_w));
            f90 = vec3(mix(0.58, 0.78, snow_w));
        }
        else if (TERR_SPEC_TERRAIN(5) && biome == 5)
        {
            col *= vec3(0.76, 0.90, 1.02);
            r = 0.18;
            f0 = vec3(0.024);
            f90 = vec3(0.90);
        }
        else if (TERR_SPEC_TERRAIN(6) && biome == 6)
        {
            float puddle = smoothstep(0.52, 0.72, -macro.x - 0.35 * macro.y) * smoothstep(0.82, 0.95, fn.z);
            col *= mix(vec3(0.86, 0.87, 0.84), vec3(0.46, 0.49, 0.44), puddle);
            r = mix(0.56, 0.07, puddle);
            f0 = vec3(mix(0.032, 0.020, puddle));
            f90 = vec3(mix(0.62, 0.90, puddle));
        }
        else if (TERR_SPEC_TERRAIN(4))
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
    bool has_sun = false;
    bool has_water_z = false;
    vec3 sun_dir = normalize(vec3(0.42, 0.35, 0.837));
    float water_z = 0.0;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    sun_dir = terr_lut_sun_dir(has_sun);
    water_z = terr_lut_water_z(has_water_z);
#endif
    float ndv = max(dot(v, fn), 0.0);
    float vz_abs = abs(v.z);
    float view_fade = smoothstep(0.08, 0.28, vz_abs);
    float near_pom = (1.0 - smoothstep(18.0, 30.0, dist_m))
                   * (1.0 - smoothstep(0.036, 0.095, px_m))
                   * slope_fade * view_fade;
    // Grazing view-ray tangent slope strictly clamped (>= 0.28) so silhouettes never stretch or swim
    vec2 pom_ray_m = -(v.xy / max(vz_abs, 0.28));
    float pom_rlen = length(pom_ray_m);
    if (pom_rlen > 3.2)
        pom_ray_m *= (3.2 / pom_rlen);

    vec3 res_col = albedo;
    vec2 res_slope = vec2(0.0);
    float res_rough = 0.86;
    vec3 res_f0 = vec3(0.022);
    vec3 res_f90 = vec3(0.42);
    float max_slope = 0.56;

    if (TERR_SPEC_TERRAIN(0) && biome == 0)
    {
        // =========================================================================
        // ARCHETYPE 0 — BEACH_SAND (b30 Silent Cartographer, deathisland, CE beaches)
        // Continuous shoreline water-table porosity + recessed wet-sand puddles &
        // wave-wash mirror sheen (roughness 0.03..0.08) -> 5-step POM dry golden
        // wind-rippled sand + live sun-direction horizon self-shadowing.
        // =========================================================================
        // Wave 58: Chrominance-gated coastal grass vs bare beach sand & cliffside worn dirt/sand trails
        // (1:1 with lt2_clutter_scatter.comp: zero green humus over worn Warthog paths!).
        float max_rb = max(albedo.r, albedo.b);
        float green_ex = albedo.g - max_rb;
        float g_ratio = albedo.g / max(max_rb, 0.008);
        float chroma_ok = smoothstep(1.01, 1.14, g_ratio) * smoothstep(0.002, 0.012, green_ex);
        float gdom = smoothstep(1.04, 1.22, g_ratio) * smoothstep(0.004, 0.018, green_ex);
        float blend_g = smoothstep(0.22, 0.62, 1.0 - a_clamped);
        float grass_w = clamp(max(blend_g * chroma_ok, gdom), 0.0, 1.0);
        float sand_w = 1.0 - grass_w;
        max_slope = 0.56;

        // Wave 63D: Astra two-zone waterline wash (glossy thin-film wet surf -> darker capillary
        // damp sand -> broken double pale mineral tide-rim line) with ZERO extra texture taps!
        float z_above = p.z - water_z;
        float z_above_m = z_above * TERR_WU_TO_M;
        // Inland compacted sandy/dirt cliffside Warthog paths above the coastal beach zone
        float trail_compact = has_water_z
            ? (smoothstep(3.2, 6.5, z_above_m) * sand_w * smoothstep(0.72, 0.92, fn.z))
            : 0.0;
        float swash_wave = 0.020 * sin(p_m.x * 1.45 + p_m.y * 0.95 + 1.6 * macro.x)
                         + 0.009 * sin(p_m.x * 4.30 - p_m.y * 2.80 + 2.2 * macro.y);
        float z_cap_m = z_above_m + 0.056 * macro.x + 0.028 * macro.y + swash_wave;
        float sub_gate = smoothstep(-1.45, -0.05, z_above_m) * sand_w;
        float shore_film = (1.0 - smoothstep(0.04, 0.34, z_cap_m + 0.014 * macro.y)) * sub_gate;
        float shore_wet  = (1.0 - smoothstep(0.14, 0.62, z_cap_m)) * sub_gate;
        float shore_damp = (1.0 - smoothstep(0.32, 1.12, z_cap_m)) * sub_gate;
        // Delicate interrupted double pale mineral run-up line along the upper capillary margin
        float rim_a = exp(-pow((z_cap_m - 0.42) * 16.5, 2.0));
        float rim_b = 0.58 * exp(-pow((z_cap_m - 0.29) * 20.0, 2.0));
        float rim_break = smoothstep(-0.35, 0.45,
            macro.y + 0.55 * sin(p_m.x * 3.1 - p_m.y * 2.4 + 2.5 * macro.x));
        float tide_rim = (rim_a + rim_b) * rim_break * sub_gate * smoothstep(0.02, 0.14, z_above_m);
        float flat_beach = smoothstep(0.76, 0.94, fn.z);

        vec3 sand_col = albedo;
        vec2 sand_slope = vec2(0.0);
        float sand_rough = 0.82;
        vec3 sand_f0 = vec3(0.024);
        vec3 sand_f90 = vec3(0.52);
        float h_cavity = 0.95;
        float wave_puddle = 0.0;
        float sand_glint = 0.0;

        if (sand_w > 0.01)
        {
            const vec2 B_R0 = vec2(0.82, -0.572);
            const vec2 B_R1 = vec2(0.572, 0.82);
            vec2 t_m0 = vec2(dot(p_m, B_R0), dot(p_m, B_R1));
            float loose_hi = (px_m * 4.2 < 0.78)
                ? terr_val2_lod(p_m * 4.2, terr_noise_lod(px_m * 4.2))
                : 0.0;
            float loose = smoothstep(-0.60, 0.62,
                terr_val2_lod(t_m0 * 1.15, terr_noise_lod(px_m * 1.15))
              + 0.58 * terr_val2_lod(t_m0 * vec2(1.45, 2.75), terr_noise_lod(px_m * 2.75))
              + 0.34 * loose_hi);
            loose *= (1.0 - 0.75 * shore_wet);
            float px_rip_m = mix(px_m, dist_m * 0.0018, 0.55);

            // Keep wind-ripple POM and live horizon shadows active across standing mid-beach (5..26 m)
            const float POM_DEPTH_BEACH_M = 0.052;
            float beach_pom_fade = (1.0 - smoothstep(16.0, 26.0, dist_m))
                                 * (1.0 - smoothstep(0.060, 0.145, px_rip_m))
                                 * slope_fade * smoothstep(0.06, 0.22, vz_abs)
                                 * smoothstep(0.15, 0.35, sand_w)
                                 * (1.0 - 0.68 * shore_wet);

            vec2 p_pom_m = p_m;
            float crest_c = 0.50;
            float h_c = 0.50;
            float micro_shadow = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uint rip_slot = terr_lut_beach_ripple_slot();
            uvec2 bm_slots = terr_lut_beach_micro_slots();
            float inv_rip_m = 0.25;     // 4.0m seamless ripple tile
            float inv_grain_m = 0.0;    // 0: the procedural grain's 0.5wu tile
            vec3 rock_m = vec3(0.0);
            uvec3 scan_slots = terr_beach_scan_slots();
            if (scan_slots.x != 0u)
            {
                vec2 tiles = terr_beach_scan_tiles_m();
                rip_slot = scan_slots.x;
                bm_slots = scan_slots.yz;
                inv_rip_m = 1.0 / clamp(tiles.x, 1.0, 64.0);
                inv_grain_m = 1.0 / clamp(tiles.y, 0.25, 16.0);
                rock_m = terr_beach_rock_mask(p.xy, px);
            }
            if (rip_slot != 0u && bm_slots.x != 0u)
            {
                float INV_TILE_M = inv_rip_m;
                vec2 drift_w = terr_val2_pair_lod(p_m * 0.032 + vec2(3.7, -1.9), 1.0);
                float drift_fbm = 0.65 * terr_val2_lod(p_m * 0.040 + 0.85 * drift_w, 1.0)
                                + 0.35 * terr_val2_lod(t_m0 * 0.092 + 0.45 * drift_w, terr_noise_lod(px_m * 0.092));
                // Vary ripple strength organically from calm sheltered patches (0.28) to wind-carved
                // banks (1.15) without flattening half the beach into uniform wallpaper.
                float drift_patch = smoothstep(-0.40, 0.46, drift_fbm);
                float rip_env = mix(0.28, 1.15, drift_patch) * mix(1.0, (inv_grain_m > 0.0) ? 0.55 : 0.22, shore_wet) * mix(1.0, 0.35, trail_compact);
                rip_env *= 1.0 - 0.85 * max(rock_m.g, rock_m.r * rock_m.r * 0.70);
                float rip_amp = (0.48 + 0.58 * loose) * rip_env;
                vec2 meander = terr_val2_pair_lod(p_m * 0.105 + vec2(-5.3, 8.1), terr_noise_lod(px_m * 0.105));

                // Gentle meander breaks 10m scan periodicity as well as 4m procedural ripples
                vec2 uv_rip = t_m0 * INV_TILE_M + drift_w * 0.14 + meander * (inv_grain_m > 0.0 ? 0.035 : 0.075);
                if (beach_pom_fade > 0.001)
                {
                    float rip_lod = terr_pom_lod(px_rip_m * INV_TILE_M);
                    vec2 ray_t = vec2(dot(pom_ray_m, B_R0), dot(pom_ray_m, B_R1));
                    float h_hit, hit_frac;
                    uv_rip = terr_pom_march(rip_slot, uv_rip, ray_t * INV_TILE_M,
                        POM_DEPTH_BEACH_M * beach_pom_fade, rip_amp, true, rip_lod, h_hit, hit_frac);
                    p_pom_m = p_m + pom_ray_m * (POM_DEPTH_BEACH_M * beach_pom_fade * hit_frac);
                    vec2 sun_t = vec2(dot(sun_dir.xy, B_R0), dot(sun_dir.xy, B_R1));
                    micro_shadow = terr_horizon_shadow(rip_slot, uv_rip, h_hit,
                        sun_t * INV_TILE_M, sun_dir.z, POM_DEPTH_BEACH_M * 1.45, rip_amp, true, 0.62, beach_pom_fade,
                        rip_lod, dist_m < 14.0);
                }

                if (px_rip_m < 0.245)
                {
                    float du_rip = px_rip_m * INV_TILE_M;
                    vec4 rtex = textureGrad(hit_textures[rip_slot], uv_rip, vec2(du_rip, 0.0), vec2(0.0, du_rip));
                    float rip_delta = (rtex.r - 0.50) * rip_amp;
                    h_c = clamp(0.50 + rip_delta, 0.0, 1.0);
                    crest_c = clamp(0.50 + rip_delta * 1.55, 0.0, 1.0);
                    float rip_fd_fade = 1.0 - smoothstep(0.165, 0.245, px_rip_m);
                    float rip_slope_gain = (inv_grain_m > 0.0) ? 1.65 : 1.48;
                    vec2 st = (rtex.gb * TERR_SNORM8_SCALE - TERR_SNORM8_BIAS) * (rip_amp * rip_slope_gain * rip_fd_fade);
                    sand_slope = st.x * B_R0 + st.y * B_R1;

                    // Blend baked raking shadow seamlessly past 22m where live sun_dir taps fade out
                    float baked_sh = clamp(1.0 - rtex.a * rip_amp * 0.52 * rip_fd_fade, 0.54, 1.0);
                    micro_shadow = min(micro_shadow, mix(baked_sh, 1.0, beach_pom_fade * 0.55));
                }

                // Recessed wet-sand puddles & thin wave-wash water film in low height basins near water_z
                float puddle_gate = smoothstep(0.08, 0.45, shore_wet + 0.55 * shore_damp)
                                  * flat_beach * sand_w * smoothstep(-0.35, -0.02, z_above);
                if (puddle_gate > 0.001)
                {
                    float swash_basin = 0.52 * (0.5 + 0.5 * terr_val2_lod(p_m * 0.18 + vec2(-1.4, 2.8), terr_noise_lod(px_m * 0.18)))
                                      + 0.24 * (0.5 + 0.5 * macro.y)
                                      + 0.24 * h_c;
                    float puddle_thresh = shore_wet * 0.62 + shore_damp * 0.14;
                    wave_puddle = smoothstep(puddle_thresh + 0.055, puddle_thresh - 0.095, swash_basin) * puddle_gate;
                }

                vec2 dune_slope;
                float dune_crest, dune_cavity, dune_tint;
                terr_beach_dunes(p_pom_m, loose, px_m, dist_m, dune_slope, dune_crest, dune_cavity, dune_tint);
                sand_slope += dune_slope * mix(1.0, 0.25, shore_wet);

                h_cavity = clamp(clamp(0.94 + 0.38 * (h_c - 0.50), 0.78, 1.10) * dune_cavity, 0.74, 1.16);
                crest_c = clamp(crest_c + 0.18 * dune_crest, 0.0, 1.0);

                // Toksvig-mipmapped mineral sand grain with low-frequency domain warp (reusing
                // drift_w & meander, zero extra taps) to eliminate 2.0m / 0.5wu wallpaper tiling.
                vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
                vec2 grain_warp = drift_w * 0.22 + meander * 0.075;
                vec2 uv_bm = (inv_grain_m > 0.0)
                    ? (p_pom_m * inv_grain_m + grain_warp)
                    : (p_pom_wu * 2.0 + grain_warp);
                float du_bm = (inv_grain_m > 0.0) ? px_m * inv_grain_m : px * 2.0;
                vec4 bmn = textureGrad(hit_textures[bm_slots.x], uv_bm, vec2(du_bm, 0.0), vec2(0.0, du_bm));
                vec4 bmo = textureGrad(hit_textures[bm_slots.y], uv_bm, vec2(du_bm, 0.0), vec2(0.0, du_bm));
                vec2 bm_slope = terr_decode_slope(bmn.rgb);
                float chip_hit = clamp(bmn.a * (0.35 + 0.65 * pow(1.0 - loose, 1.5)), 0.0, 1.0);
                float micro_ao = bmo.r;
                float toksvig_r = bmo.g;
                float mica = bmo.b;
                float micro_mul = mix(0.25, 1.75, bmo.a);

                // The scans' layers over the dry grain: damp sand below the run-up, shell wrack
                // along the tide rim, pebbles in the swash, grit drifts in the dry sand
                float b_peb = 0.0, b_shell = 0.0, swash_foam = 0.0;
                if (inv_grain_m > 0.0)
                {
                    // The swash: a sheet of water only at the very edge and in broken backwash
                    // tongues above it (not one even mirror band), and a lace of foam where it ends
                    float n_f = 0.5 + 0.5 * (0.65 * terr_val2_lod(p_m * 0.70 + vec2(2.2, -5.3), terr_noise_lod(px_m * 0.70))
                                           + 0.35 * terr_val2_lod(p_m * 2.30 + vec2(-4.1, 0.7), terr_noise_lod(px_m * 2.30)));
                    // b30's beach is so flat that a few centimetres of height are metres of sand
                    float edge_film = (1.0 - smoothstep(0.0, 0.028, z_cap_m + 0.030 * (n_f - 0.5))) * sub_gate;
                    shore_film = max(edge_film, shore_film * smoothstep(0.58, 0.82, n_f));
                    wave_puddle *= smoothstep(0.34, 0.62, n_f);
                    float bubbles = 0.5 + 0.5 * (0.6 * terr_val2_lod(p_m * 7.5 + vec2(1.3, 3.1), terr_noise_lod(px_m * 7.5))
                                               + 0.4 * terr_val2_lod(p_m * 19.0 + vec2(-2.7, 0.4), terr_noise_lod(px_m * 19.0)));
                    float lace_z = (z_cap_m - 0.012 - 0.030 * (n_f - 0.5)) / 0.010;
                    swash_foam = exp(-lace_z * lace_z) * smoothstep(0.40, 0.70, bubbles) * sub_gate
                               * smoothstep(-0.06, 0.0, z_above_m);

                    float n_lod = terr_noise_lod(px_m * 0.24);
                    float n_a = 0.5 + 0.5 * (0.70 * terr_val2_lod(p_m * 0.24 + vec2(5.1, -2.3), n_lod)
                                           + 0.30 * terr_val2_lod(p_m * 0.95 + vec2(-3.7, 1.2), terr_noise_lod(px_m * 0.95)));
                    float n_b = 0.5 + 0.5 * (0.70 * terr_val2_lod(p_m * 0.19 + vec2(-8.2, 4.4), n_lod)
                                           + 0.30 * terr_val2_lod(p_m * 1.10 + vec2(2.6, 7.9), terr_noise_lod(px_m * 1.10)));
                    float w_damp = smoothstep(0.10, 0.55, shore_damp);
                    // Wind-sorted coarse grit streaks settling slightly in shallow dune troughs
                    float n_c = 0.5 + 0.5 * terr_val2_lod(TERR_SPIN * p_m * vec2(0.9, 2.6) + vec2(1.9, -6.1),
                                                          terr_noise_lod(px_m * 2.6));
                    float trough_bias = clamp(-dune_crest * 0.18, -0.10, 0.14);
                    float w_drift = (1.0 - shore_damp) * smoothstep(0.46, 0.76, n_b + trough_bias) * smoothstep(0.42, 0.74, n_c) * 0.90;
                    // grit and broken shell gathered at a boulder's foot, less in its lee's drift
                    float collar = rock_m.r * (1.0 - 0.60 * rock_m.g);
                    w_drift = max(w_drift, clamp(collar * (0.80 + 0.40 * n_c) * 1.15, 0.0, 1.0) * (1.0 - 0.5 * shore_wet));
                    float w_shell = clamp(tide_rim * 1.5, 0.0, 1.0) * smoothstep(0.30, 0.62, n_a);
                    float w_peb = smoothstep(0.18, 0.62, shore_wet) * smoothstep(0.40, 0.66, n_a);
                    terr_beach_scan_layer(TERR_BEACH_LAYER_DAMP, 0.55, w_damp, p_pom_m, px_m,
                        bm_slope, micro_ao, toksvig_r, mica, micro_mul);
                    float b_drift = terr_beach_scan_layer(TERR_BEACH_LAYER_DRIFT, mix(0.55, 0.85, collar), w_drift, p_pom_m, px_m,
                        bm_slope, micro_ao, toksvig_r, mica, micro_mul);
                    b_shell = terr_beach_scan_layer(TERR_BEACH_LAYER_SHELL, 0.75, w_shell, p_pom_m, px_m,
                        bm_slope, micro_ao, toksvig_r, mica, micro_mul);
                    b_peb = terr_beach_scan_layer(TERR_BEACH_LAYER_PEBBLE, 0.85, w_peb, p_pom_m, px_m,
                        bm_slope, micro_ao, toksvig_r, mica, micro_mul);
                    // the scour ring at a boulder's foot is shadowed and damp; its lee drift is fine,
                    // pale, loose sand
                    micro_ao *= 1.0 - 0.28 * rock_m.b;
                    toksvig_r = mix(toksvig_r, toksvig_r * 0.90, rock_m.b);
                    micro_mul *= 1.0 + 0.07 * rock_m.g - 0.10 * rock_m.b;
                    bm_slope *= 1.0 - 0.35 * rock_m.g;
                    // shells and pebbles cover ripples; coarse grit drifts let ripples undulate beneath
                    sand_slope *= 1.0 - 0.85 * max(max(b_drift * 0.40, b_shell * 0.85), b_peb);
                }

                float gran_amp = mix(0.78, 1.24, loose) * mix(1.0, (inv_grain_m > 0.0) ? 0.75 : 0.28, shore_wet);
                sand_slope = mix(sand_slope + bm_slope * gran_amp, sand_slope * 0.35 + bm_slope, chip_hit);

                // Near-field world-space organic coastal pebbles & pale scalloped shell chips
                float chip_dist_fade = 1.0 - smoothstep(7.0, 15.0, dist_m);
                if (chip_dist_fade > 0.001)
                {
                    float wrack = smoothstep(0.14, 0.72,
                        0.62 * terr_val2_lod(p_pom_m * 0.14 + vec2(3.1, -4.7), terr_noise_lod(px_m * 0.14))
                      + 0.38 * terr_val2_lod(t_m0 * 0.38 + vec2(-1.8, 2.9), terr_noise_lod(px_m * 0.38)));
                    if (wrack > 0.01)
                    {
                        vec2 w_off = 0.36 * terr_val2_pair_lod(p_pom_m * 0.62 + vec2(4.3, -1.7), terr_noise_lod(px_m * 0.62));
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
                        micro_ao *= (1.0 - 0.12 * w_rim);
                    }
                }


                float luma = dot(albedo, TERR_LUM);
                float luma_comp = clamp(pow(0.30 / max(luma, 0.025), 0.28), 0.82, 1.24);
                sand_col = mix(albedo, vec3(luma), 0.20 * sand_w) * mix(1.0, luma_comp, 0.55 * sand_w) * vec3(1.05, 1.015, 0.945);
                // Zero-mean macro drift & dune tonal sorting (no sun-direction albedo brightening)
                float sand_drift_var = clamp(0.55 * drift_fbm + 0.45 * macro.x, -1.0, 1.0);
                float macro_sand_mul = clamp(1.0 + 0.095 * sand_drift_var + 0.045 * macro.y, 0.84, 1.16);
                float crest_lift = mix(0.88, 1.10, crest_c);
                vec3 dune_hue = vec3(1.0 + 0.055 * dune_tint + 0.025 * sand_drift_var,
                                     1.0 + 0.020 * dune_tint + 0.008 * sand_drift_var,
                                     1.0 - 0.048 * dune_tint - 0.022 * sand_drift_var);
                vec3 trough_shadow_tint = mix(vec3(0.46, 0.42, 0.39), vec3(1.0), clamp((micro_shadow - 0.42) * (1.0 / 0.58), 0.0, 1.0));
                sand_col *= mix(1.0, micro_mul, sand_w) * mix(1.0, micro_ao, sand_w)
                          * crest_lift * h_cavity * dune_hue * trough_shadow_tint
                          * mix(macro.w, macro_sand_mul, sand_w * (1.0 - shore_wet));
                sand_col *= mix(vec3(1.0), vec3(1.045, 1.018, 0.955), sand_w * loose);
                // swash pebbles are greyer than the sand they lie in; shells paler
                float l_sc = dot(sand_col, TERR_LUM);
                sand_col = mix(sand_col, vec3(l_sc) * vec3(0.94, 0.97, 1.02), 0.55 * b_peb);
                sand_col = mix(sand_col, vec3(l_sc) * vec3(1.04, 1.01, 0.95), 0.30 * b_shell);
                // Delicate pale sun-dried salt/shell-flour tide-rim mineral streak (Astra surface.glsl:229)
                sand_col *= (1.0 + 0.34 * tide_rim);

                // Wave 63D: Astra two-zone wet waterline darkening (capillary damp cool-slate sand ->
                // glossy thin-film wet surf wash & recessed puddles; matches weatheredslope40.png)
                vec3 damp_sand_col = sand_col * vec3(0.76, 0.78, 0.80);
                vec3 wet_sand_col = sand_col * vec3(0.42, 0.455, 0.495);
                vec3 puddle_sand_col = sand_col * vec3(0.37, 0.405, 0.445);
                sand_col = mix(sand_col, mix(damp_sand_col, wet_sand_col, shore_wet), shore_damp);
                sand_col = mix(sand_col, puddle_sand_col, max(wave_puddle, shore_film * 0.45));
                sand_col = mix(sand_col, sand_col * vec3(1.06, 1.04, 0.98) + vec3(0.035, 0.034, 0.030), tide_rim * 0.28);

                float dry_rough = clamp(toksvig_r + 0.065 * loose + 0.055 * sand_drift_var
                                      - 0.040 * dune_crest + 0.07 * (1.0 - micro_shadow), 0.36, 0.94);
                // Two-zone waterline roughness: capillary damp (0.24..0.46) -> glossy thin-film surf (0.08..0.14)
                float damp_rough = clamp(mix(dry_rough * 0.72, 0.30, shore_wet) + 0.04 * (1.0 - micro_ao), 0.22, 0.72);
                float surf_film_r = mix(0.14, 0.082, shore_film);
                float puddle_r = mix(0.070, 0.032, shore_wet);
                sand_rough = mix(dry_rough, damp_rough, shore_damp);
                sand_rough = mix(sand_rough, surf_film_r, shore_film);
                sand_rough = mix(sand_rough, puddle_r, wave_puddle);
                sand_rough = mix(sand_rough, 0.62, tide_rim * 0.25);
                if (inv_grain_m > 0.0)
                {
                    // a scanned beach's wet sand is glossy, not a mirror: the sky blurred in it
                    // and broken by the grain
                    sand_rough = max(sand_rough, mix(0.16, 0.30, 1.0 - micro_ao) * max(shore_film, wave_puddle)
                                               + 0.10 * (1.0 - max(shore_film, wave_puddle)));
                    sand_col = mix(sand_col, vec3(0.60, 0.61, 0.59), swash_foam * 0.85);
                    sand_rough = mix(sand_rough, 0.52, swash_foam);
                }

                float dry_f0 = (0.018 + 0.014 * chip_hit + 0.026 * mica) * mix(0.65, 1.0, micro_shadow);
                float wet_f0 = mix(0.030 + 0.008 * chip_hit, 0.050, shore_film);
                sand_f0 = vec3(mix(mix(dry_f0, wet_f0, max(shore_wet, shore_film)), 0.020, wave_puddle));
                sand_f90 = vec3(mix(mix(0.46 + 0.12 * mica + 0.08 * chip_hit,
                                        mix(0.84, 0.94, shore_film), max(shore_wet, shore_film)),
                                    0.95, wave_puddle));
                // Thin-film water smooths sand micro-ripple normals gently in the glossy surf band
                sand_slope *= mix(1.0, (inv_grain_m > 0.0) ? 0.70 : 0.32, shore_film);
                if (inv_grain_m > 0.0)
                {
                    // wet sand off the sheets of water drains in patches: less sky in it there
                    float drained = shore_wet * (1.0 - shore_film) * (1.0 - wave_puddle);
                    sand_f90 = mix(sand_f90, vec3(0.50), drained * mix(0.25, 0.80, micro_ao * (1.0 - b_peb * 0.5)));
                }
                sand_f0 = mix(sand_f0, vec3(0.020), swash_foam);
                sand_f90 = mix(sand_f90, vec3(0.50), swash_foam);
                // dry sand's grains glint in the sun (pt_glint.glsl); damp sand, water and stones do not
                sand_glint = (1.0 - shore_damp) * (1.0 - wave_puddle) * (1.0 - swash_foam) * (1.0 - b_peb);
                if (wave_puddle > 0.001)
                {
                    vec2 wave_film_rip = terr_field2_cubic(p_m, 3.0, px_m).yz * 0.003;
                    sand_slope = mix(sand_slope, wave_film_rip, wave_puddle);
                }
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
                sand_col *= mix(vec3(1.0), vec3(0.54, 0.55, 0.58), shore_wet);
                sand_rough = mix(clamp(0.84 + 0.04 * loose - 0.02 * dune_crest, 0.42, 0.94), 0.18, shore_wet);
                sand_f0 = vec3(mix(0.022, 0.032, shore_wet));
                sand_f90 = vec3(mix(0.50, 0.88, shore_wet));
            }
        }

        vec3 grass_col = sand_col;
        vec2 grass_slope = sand_slope;
        float grass_rough = sand_rough;
        vec3 grass_f0 = sand_f0;
        vec3 grass_f90 = sand_f90;
        if (grass_w > 0.01)
        {
            terr_eval_grass_canopy(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                bn, v, sun_dir, macro, dist_m, px, px_m, slope_fade, vz_abs,
                albedo, grass_w, h_cavity, 0,
                grass_col, grass_slope, grass_rough, grass_f0, grass_f90);
        }

        float blend_s = (sand_w <= 0.01) ? 0.0 : ((grass_w <= 0.01) ? 1.0 : sand_w);
        res_col = mix(grass_col, sand_col, blend_s);
        res_slope = mix(grass_slope, sand_slope, blend_s);
        res_rough = mix(grass_rough, sand_rough, blend_s);
        res_f0 = mix(grass_f0, sand_f0, blend_s);
        res_f90 = mix(grass_f90, sand_f90, blend_s);
        terr_out_glint = sand_glint * blend_s;
        if (wave_puddle > 0.01)
            bn = normalize(mix(bn, vec3(0.0, 0.0, 1.0), wave_puddle * 0.88));
    }
    else if (TERR_SPEC_TERRAIN(1) && biome == 1)
    {
        // =========================================================================
        // ARCHETYPE 1 — DESERT_HARDPAN (Blood Gulch, a50, d40, CE desert/canyon)
        // Halo CE-faithful warm dusty red-ochre packed canyon dirt & fine dry sand:
        // subtle wind-silt drift, fine dry gravel grit & matte dusty Oren-Nayar sheen
        // (zero bubbly orange-foam crater bumps!) + strict green-turf canyon meadows.
        // =========================================================================
        // Wave 58: 1:1 with lt2_clutter_scatter.comp — preserves red-ochre Blood Gulch / a50 canyon
        // Warthog tracks & worn dirt roads with zero green turf wash!
        float max_rb = max(albedo.r, albedo.b);
        float g_ratio = albedo.g / max(albedo.r, 0.008);
        float g_ratio_rb = albedo.g / max(max_rb, 0.008);
        float grass_dom = smoothstep(1.02, 1.18, g_ratio_rb) * smoothstep(0.004, 0.025, albedo.g - max_rb);
        float blend_g = smoothstep(0.30, 0.66, 1.0 - a_clamped);
        float chroma_ok = smoothstep(0.66, 0.78, g_ratio) * smoothstep(0.002, 0.018, albedo.g - albedo.b * 1.15) * (1.0 - smoothstep(0.22, 0.30, albedo.r));
        float grass_w = clamp(max(blend_g * chroma_ok, grass_dom), 0.0, 1.0);
        float dirt_w = 1.0 - grass_w;
        max_slope = 0.42;

        vec2 pl_m = TERR_LAND_ROT * p_m;
        vec3 dirt_col = albedo;
        vec2 dirt_slope = vec2(0.0);
        float dirt_rough = 0.90;
        vec3 dirt_f0 = vec3(0.017);
        vec3 dirt_f90 = vec3(0.28);
        float h_cavity = 0.96;

        if (dirt_w > 0.01)
        {
            // Broad macro zone variation (~6m..24m): fine wind-swept silt vs packed canyon hardpan vs fine gravel wash
            float loose = clamp(0.50 + 0.48 * macro.x
                              + 0.28 * terr_val2_lod(pl_m * 0.34, terr_noise_lod(px_m * 0.34))
                              + 0.18 * terr_val2_lod(pl_m * 1.15, terr_noise_lod(px_m * 1.15)), 0.02, 1.0);
            float sand_pocket = smoothstep(0.42, 0.82, loose) * dirt_w;
            float gravel_wash = smoothstep(0.34, 0.80, -macro.x * 0.55 + 0.48 * macro.y
                              + 0.24 * terr_val2_lod(pl_m * 0.68, terr_noise_lod(px_m * 0.68)))
                              * (1.0 - 0.65 * sand_pocket) * dirt_w;
            float packed0 = clamp(0.52 + 0.58 * terr_val2_lod(pl_m * vec2(1.57, 1.10), terr_noise_lod(px_m * 1.57))
                                + 0.26 * terr_val2_lod(pl_m * 4.59, terr_noise_lod(px_m * 4.59))
                                - 0.50 * (loose - 0.48), 0.0, 1.0) * dirt_w;
            float packed_hi = (px_m * 9.19 < 0.78) ? terr_val2_lod(pl_m * 9.19, terr_noise_lod(px_m * 9.19)) : 0.0;
            float packed = clamp(0.76 * packed0 + 0.18 * packed_hi, 0.0, 0.88) * dirt_w;
            float sand = 1.0 - packed;
            float min_hi = (px_m * 8.86 < 0.78) ? terr_val2_lod(pl_m * vec2(8.86, 4.78), terr_noise_lod(px_m * 8.86)) : 0.0;
            float mineral = terr_val2_lod(pl_m * vec2(2.03, 0.75), terr_noise_lod(px_m * 2.03)) + 0.40 * min_hi;

            float crack_w = (1.0 - smoothstep(10.0, 22.0, dist_m))
                          * (1.0 - smoothstep(0.010, 0.028, px_m))
                          * smoothstep(0.15, 0.45, dirt_w);

            float pom_fade = near_pom * (1.0 - smoothstep(10.0, 18.0, dist_m)) * smoothstep(0.15, 0.35, dirt_w);
            float sun_vis = 1.0;
            float rip_h = 0.50;
            vec2 rip_slope = vec2(0.0);
            vec2 p_pom_m = p_m;

            // 1. Subtle dry wind-swept desert silt drift (low-relief, NOT deep coastal dune waves)
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uint rip_slot = terr_lut_beach_ripple_slot();
            uvec2 gm_slots = terr_lut_ground_micro_slots();
            if (rip_slot != 0u && sand_pocket > 0.04)
            {
                const vec2 D_R0 = vec2(0.642788, -0.766044);
                const vec2 D_R1 = vec2(0.766044,  0.642788);
                const float INV_RIP_M = 0.26;
                const float POM_DEPTH_RIP_M = 0.014;
                vec2 t_dm = vec2(dot(p_m, D_R0), dot(p_m, D_R1));
                vec2 d_warp = terr_val2_pair_lod(p_m * 0.038 + vec2(-2.1, 4.3), 1.0);
                vec2 uv_dr = t_dm * INV_RIP_M + d_warp * 0.14;
                float dr_amp = (0.35 + 0.45 * sand_pocket);
                float du_dr = px_m * INV_RIP_M;
                if (pom_fade > 0.001)
                {
                    float dr_lod = terr_pom_lod(du_dr);
                    vec2 ray_dr = vec2(dot(pom_ray_m, D_R0), dot(pom_ray_m, D_R1));
                    float h_r, t_r;
                    uv_dr = terr_pom_march(rip_slot, uv_dr, ray_dr * INV_RIP_M,
                        POM_DEPTH_RIP_M * pom_fade * sand_pocket, dr_amp, true, dr_lod, h_r, t_r);
                    p_pom_m = p_m + pom_ray_m * (POM_DEPTH_RIP_M * pom_fade * sand_pocket * t_r);
                    vec2 sun_dr = vec2(dot(sun_dir.xy, D_R0), dot(sun_dir.xy, D_R1));
                    float r_vis = terr_horizon_shadow(rip_slot, uv_dr, h_r,
                        sun_dr * INV_RIP_M, sun_dir.z, POM_DEPTH_RIP_M * 1.30, dr_amp, true, 0.18, pom_fade * sand_pocket,
                        dr_lod, false);
                    sun_vis = min(sun_vis, r_vis);
                }
                vec4 rtex = textureGrad(hit_textures[rip_slot], uv_dr, vec2(du_dr, 0.0), vec2(0.0, du_dr));
                rip_h = clamp(0.50 + (rtex.r - 0.50) * dr_amp, 0.0, 1.0);
                vec2 st = (rtex.gb * TERR_SNORM8_SCALE - TERR_SNORM8_BIAS) * (dr_amp * 0.30 * sand_pocket * (1.0 - smoothstep(0.08, 0.16, px_m)));
                rip_slope = st.x * D_R0 + st.y * D_R1;
                float baked_sh = clamp(1.0 - rtex.a * dr_amp * 0.12 * sand_pocket, 0.86, 1.0);
                sun_vis = min(sun_vis, mix(baked_sh, 1.0, pom_fade * 0.60));
            }
#endif

            float crack_c = terr_clay_crack(p_pom_m, TERR_LAND_ROT * p_pom_m, packed0, crack_w);
            float dusty_retro = 1.0 + 0.070 * pow(1.0 - ndv, 2.0) * sand;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            if (gm_slots.x != 0u)
            {
                const float POM_DEPTH_GM_WU = 0.008;
                vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
                vec2 q = p_pom_wu + vec2(0.44, -0.68) * p.z;
                vec2 uv_gm = q * 2.0;
                float du_gm = px * 2.0;
                float gm_vis = 1.0;
                if (pom_fade > 0.001)
                {
                    float gm_lod = terr_pom_lod(du_gm);
                    vec2 ray_gm = (pom_ray_m * TERR_M_TO_WU) * 2.0;
                    float h_g, t_g;
                    uv_gm = terr_pom_march(gm_slots.x, uv_gm, ray_gm,
                        POM_DEPTH_GM_WU * pom_fade * (1.0 - 0.45 * sand_pocket), 1.0, false, gm_lod, h_g, t_g);
                    gm_vis = terr_horizon_shadow(gm_slots.x, uv_gm, h_g,
                        sun_dir.xy * 2.0, sun_dir.z, POM_DEPTH_GM_WU * 1.40, 1.0, false, 0.18, pom_fade,
                        gm_lod, dist_m < 10.0);
                    sun_vis = min(sun_vis, gm_vis);
                }

                vec4 gmn = textureGrad(hit_textures[gm_slots.x], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                vec4 gmo = textureGrad(hit_textures[gm_slots.y], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                float h_g_c = gmn.a;
                float fa_x = h_g_c * 2.0 - 1.0;
                float amp = mix(0.32, 0.48, gravel_wash) * (1.0 - 0.28 * sand_pocket);
                dirt_slope = rip_slope + terr_decode_slope(gmn.rgb) * amp;

                float micro_ao = mix(1.0, clamp(gmo.r, 0.62, 1.0), 0.55);
                float toksvig_r = gmo.g;
                float quartz_fleck = clamp(gmo.b * (0.45 + 0.45 * gravel_wash), 0.0, 1.0);
                float micro_mul = mix(1.0, mix(0.25, 1.75, gmo.a), 0.42);

                // Subtle fine dry desert gravel grit (replaces retired flat tan 3D pebble blocks honestly!)
                float peb_fade = (1.0 - smoothstep(8.0, 18.0, dist_m)) * smoothstep(0.12, 0.60, gravel_wash + 0.20 * (1.0 - sand_pocket));
                float peb_hit = 0.0;
                if (peb_fade > 0.01)
                {
                    vec2 pslp_a, pslp_b;
                    float cov_p = (0.06 + 0.18 * gravel_wash) * peb_fade;
                    vec4 pa = terr_beach_world_chip_layer(p_pom_m, TERR_SPIN, 3.40, cov_p, 511u, pslp_a);
                    vec4 pb = terr_beach_world_chip_layer(p_pom_m + vec2(-1.4, 2.1), TERR_LAND_ROT, 6.80, cov_p * 1.10, 643u, pslp_b);
                    vec4 pw = (pa.x >= pb.x) ? pa : pb;
                    vec2 pslp = (pa.x >= pb.x) ? pslp_a : pslp_b;
                    peb_hit = pw.x * peb_fade;
                    float peb_rim = max(pa.z, pb.z) * peb_fade;
                    if (peb_hit > 0.001)
                    {
                        dirt_slope = mix(dirt_slope, dirt_slope * 0.50 + pslp * 0.36, peb_hit);
                        micro_mul = mix(micro_mul, micro_mul * mix(0.84, 1.12, pw.y * 0.72), peb_hit);
                    }
                    micro_ao *= (1.0 - 0.07 * peb_rim);
                }

                float silt = smoothstep(-0.65, 0.75, mineral + 0.22 * fa_x);
                float crest_w = clamp(smoothstep(0.50, 0.88, mix(h_g_c, rip_h, sand_pocket)) * sand, 0.0, 1.0);
                h_cavity = clamp(0.93 + 0.14 * (mix(h_g_c, rip_h, sand_pocket) - 0.50), 0.86, 1.05);

                // Halo CE classic warm dusty red-ochre canyon dirt (restrained, faithful, zero bubbly orange foam!)
                vec3 sand_tint = vec3(1.04, 1.01, 0.96);
                vec3 hardpan_tint = vec3(0.93, 0.91, 0.88);
                vec3 wash_tint = vec3(0.89, 0.86, 0.83);
                vec3 zone_tint = mix(hardpan_tint, sand_tint, sand_pocket);
                zone_tint = mix(zone_tint, wash_tint, gravel_wash * 0.55);
                vec3 sh_tint = mix(vec3(0.80, 0.77, 0.74), vec3(1.01, 1.00, 0.99), clamp((sun_vis - 0.55) * (1.0 / 0.45), 0.0, 1.0));

                dirt_col = albedo * micro_mul * micro_ao * macro.w * zone_tint * sh_tint;
                dirt_col *= mix(vec3(1.0), vec3(1.04, 1.02, 0.98), crest_w * 0.45);
                dirt_col *= mix(vec3(1.02, 0.98, 0.94), vec3(0.96, 0.98, 1.01), silt * 0.40);
                dirt_col *= h_cavity * mix(1.0, 0.76, crack_c) * dusty_retro;
                dirt_col += vec3(0.022, 0.017, 0.011) * quartz_fleck * sun_vis * (0.50 + 0.50 * h_cavity);

                float base_r = mix(toksvig_r + 0.02, toksvig_r + 0.07, sand_pocket);
                base_r = mix(base_r, 0.78, peb_hit);
                dirt_rough = clamp(base_r + 0.03 * crack_c + 0.02 * (macro.x * 0.5), 0.82, 0.96);
                dirt_f0 = vec3(clamp(mix(0.022, 0.014, sand_pocket) + 0.008 * peb_hit + 0.003 * quartz_fleck, 0.012, 0.034)
                             * mix(0.75, 1.0, sun_vis));
                dirt_f90 = vec3(mix(0.32, 0.22, sand_pocket) + 0.08 * peb_hit);
            }
            else
#endif
            {
                vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
                vec3 fa = terr_field2_cubic(p_pom_wu, 38.0, px);
                dirt_slope = rip_slope + fa.yz * 0.09;
                dirt_col = albedo * macro.w * clamp(1.0 + 0.12 * fa.x, 0.80, 1.20)
                         * mix(1.0, 0.65, crack_c) * dusty_retro;
                dirt_rough = clamp(mix(0.92, 0.76, packed), 0.72, 0.95);
                dirt_f0 = vec3(mix(0.016, 0.024, packed));
                dirt_f90 = vec3(mix(0.26, 0.40, packed));
            }
        }

        vec3 grass_col = dirt_col;
        vec2 grass_slope = dirt_slope;
        float grass_rough = dirt_rough;
        vec3 grass_f0 = dirt_f0;
        vec3 grass_f90 = dirt_f90;
        if (grass_w > 0.01)
        {
            terr_eval_grass_canopy(p_m, pl_m, TERR_SPIN * p.xy, pom_ray_m,
                bn, v, sun_dir, macro, dist_m, px, px_m, slope_fade, vz_abs,
                albedo, grass_w, h_cavity, 1,
                grass_col, grass_slope, grass_rough, grass_f0, grass_f90);
        }

        float blend_d = (dirt_w <= 0.01) ? 0.0 : ((grass_w <= 0.01) ? 1.0 : dirt_w);
        res_col = mix(grass_col, dirt_col, blend_d);
        res_slope = mix(grass_slope, dirt_slope, blend_d);
        res_rough = mix(grass_rough, dirt_rough, blend_d);
        res_f0 = mix(grass_f0, dirt_f0, blend_d);
        res_f90 = mix(grass_f90, dirt_f90, blend_d);
    }
    else if (TERR_SPEC_TERRAIN(2) && biome == 2)
    {
        // =========================================================================
        // ARCHETYPE 2 — FOREST_LOAM (a30, beavercreek, timberland, infinity, c10 moss)
        // 5-step POM loam/pebble soil + live sun horizon shadowing + rich humus &
        // damp organic soil hollows contrasting with lush mossy root-thatch carpet.
        // =========================================================================
        // Wave 58: Chrominance-gated woodland meadow vs worn brown Warthog roads & dirt paths
        // (1:1 with lt2_clutter_scatter.comp: zero green humus over a30 dirt roads or c10 mud!).
        float max_rb = max(albedo.r, albedo.b);
        float green_ex = albedo.g - max_rb;
        float g_ratio = albedo.g / max(max_rb, 0.008);
        float chroma_ok = smoothstep(1.00, 1.12, g_ratio) * smoothstep(0.001, 0.010, green_ex);
        float moss_dom = smoothstep(1.03, 1.18, g_ratio) * smoothstep(0.003, 0.016, green_ex);
        float blend_g = smoothstep(0.20, 0.58, 1.0 - a_clamped);
        float moss_w = clamp(max(blend_g * chroma_ok, moss_dom), 0.0, 1.0);
        float path_compact = (1.0 - smoothstep(0.02, 0.25, moss_w)) * smoothstep(0.60, 0.92, fn.z);
        max_slope = 0.58;

        vec3 soil_col = albedo;
        vec2 soil_slope = vec2(0.0);
        float soil_rough = 0.84;
        vec3 soil_f0 = vec3(0.024);
        vec3 soil_f90 = vec3(0.42);
        float h_cavity = 0.94;

        if (moss_w < 0.99)
        {
            float damp_field = smoothstep(0.26, 0.76, macro.z + 0.24 * terr_val2_lod(p_m * 0.65, terr_noise_lod(px_m * 0.65)))
                             * mix(1.0, 0.40, path_compact);
            float damp = damp_field * (1.0 - 0.35 * moss_w);
            vec2 p_wu = p.xy;
            vec3 mound = terr_field2_cubic(p_wu, 2.2, px);
            vec2 mound_slope = mound.yz * mix(0.088, 0.044, path_compact);
            h_cavity = clamp(0.90 + 0.18 * mound.x, 0.76, 1.08);
            float soil_sun_vis = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uvec2 gm_slots = terr_lut_ground_micro_slots();
            if (gm_slots.x != 0u)
            {
                const float POM_DEPTH_LOAM_WU = 0.020;
                vec2 uv_gm = p_wu * 2.0;
                float du_gm = px * 2.0;
                float loam_pom = near_pom * (1.0 - smoothstep(10.0, 18.0, dist_m))
                               * smoothstep(0.15, 0.35, 1.0 - moss_w) * mix(1.0, 0.55, path_compact);
                if (loam_pom > 0.001)
                {
                    float gm_lod = terr_pom_lod(du_gm);
                    vec2 ray_gm = (pom_ray_m * TERR_M_TO_WU) * 2.0;
                    float h_l, t_l;
                    uv_gm = terr_pom_march(gm_slots.x, uv_gm, ray_gm,
                        POM_DEPTH_LOAM_WU * loam_pom, 1.0, false, gm_lod, h_l, t_l);
                    soil_sun_vis = terr_horizon_shadow(gm_slots.x, uv_gm, h_l,
                        sun_dir.xy * 2.0, sun_dir.z, POM_DEPTH_LOAM_WU * 1.50, 1.0, false, 0.40, loam_pom,
                        gm_lod, dist_m < 10.0);
                }

                vec4 gmn = textureGrad(hit_textures[gm_slots.x], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                vec4 gmo = textureGrad(hit_textures[gm_slots.y], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
                vec2 gm_slope = terr_decode_slope(gmn.rgb);
                float h_loam = gmn.a;
                float micro_ao = mix(1.0, clamp(gmo.r, 0.48, 1.0), mix(1.0, 0.65, path_compact));
                float toksvig_r = gmo.g;
                float micro_mul = mix(1.0, mix(0.25, 1.75, gmo.a), mix(0.85, 0.52, path_compact));

                // Preserve Bungie's warm brown/earth Warthog road albedo & compacted-earth roughness
                // while keeping damp organic brown loam in off-trail woodland hollows (never green mud!).
                float damp_crev = clamp(damp + (1.0 - h_loam) * 0.42 * damp_field, 0.0, 1.0);
                soil_slope = mound_slope + gm_slope * mix(1.00, 0.52, max(damp_crev, path_compact * 0.65));
                soil_col = albedo * micro_mul * micro_ao * macro.w * mix(h_cavity, 1.0, path_compact * 0.45) * soil_sun_vis;
                vec3 damp_soil = pow(max(soil_col, vec3(0.001)), vec3(1.22)) * vec3(0.68, 0.63, 0.56);
                soil_col = mix(soil_col * vec3(1.03, 1.00, 0.96), damp_soil, damp_crev * 0.72);
                float packed_r = clamp(mix(toksvig_r, 0.80, path_compact * 0.45), 0.68, 0.92);
                soil_rough = clamp(mix(packed_r, 0.38 + 0.14 * (1.0 - micro_ao), damp_crev) + 0.03 * (macro.x * 0.5), 0.36, 0.94);
                soil_f0 = vec3(mix(0.022, 0.036, damp_crev) * mix(0.65, 1.0, soil_sun_vis));
                soil_f90 = vec3(mix(0.36, 0.68, damp_crev));
            }
            else
#endif
            {
                vec3 f1 = terr_field2_cubic(TERR_SPIN * p_wu, 28.0, px);
                soil_slope = mound_slope + (transpose(TERR_SPIN) * f1.yz) * 0.06;
                soil_col = albedo * macro.w * h_cavity * clamp(1.0 + 0.08 * f1.x, 0.86, 1.14)
                         * mix(vec3(1.0), vec3(0.72, 0.68, 0.62), damp * 0.65);
                soil_rough = clamp(mix(0.84, 0.46, damp), 0.42, 0.90);
                soil_f0 = vec3(mix(0.024, 0.034, damp));
                soil_f90 = vec3(mix(0.40, 0.64, damp));
            }
        }

        vec3 moss_col = soil_col;
        vec2 moss_slope = soil_slope;
        float moss_rough = soil_rough;
        vec3 moss_f0 = soil_f0;
        vec3 moss_f90 = soil_f90;
        if (moss_w > 0.01)
        {
            terr_eval_grass_canopy(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                bn, v, sun_dir, macro, dist_m, px, px_m, slope_fade, vz_abs,
                albedo, moss_w, h_cavity, 2,
                moss_col, moss_slope, moss_rough, moss_f0, moss_f90);
        }

        float blend_m = (moss_w <= 0.01) ? 0.0 : ((moss_w >= 0.99) ? 1.0 : moss_w);
        res_col = mix(soil_col, moss_col, blend_m);
        res_slope = mix(soil_slope, moss_slope, blend_m);
        res_rough = mix(soil_rough, moss_rough, blend_m);
        res_f0 = mix(soil_f0, moss_f0, blend_m);
        res_f90 = mix(soil_f90, moss_f90, blend_m);
    }
    else if (TERR_SPEC_TERRAIN(3) && biome == 3)
    {
        // =========================================================================
        // ARCHETYPE 3 — SNOW_DRIFT (b40/c40 cmap, sidewinder/icefields/gephyrophobia)
        // 5-step POM sastrugi + live sun horizon self-shadowing + cyan SSS troughs +
        // powder/crust specular contrast + direct-sun glints + snow tracks.
        // =========================================================================
        max_slope = 0.58;
        // Wave 58: Preserve dark-grey/brown/packed-ice Warthog tracks & rock-cut trails through snowfields
        // (b40, c40, sidewinder, icefields): require BOTH alpha AND bright cool snow luminance for deep
        // sastrugi snow so trodden dark/warm paths are never bleached white or erased by procedural snow noise!
        float snow_luma = dot(albedo, TERR_LUM);
        float luma_snow = smoothstep(0.18, 0.42, snow_luma);
        float warm_dirt = smoothstep(0.012, 0.055, albedo.r - albedo.b);
        float snow_chroma = 1.0 - 0.85 * warm_dirt;
        float snow_w = clamp(a_clamped * luma_snow * snow_chroma, 0.0, 1.0);
        float path_tread = (1.0 - snow_w) * smoothstep(0.08, 0.30, snow_luma);

        vec3 snow_col = albedo;
        vec2 snow_slope = vec2(0.0);
        float snow_rough = 0.64;
        vec3 snow_f0 = vec3(0.040);
        vec3 snow_f90 = vec3(0.76);
        if (snow_w > 0.01)
        {
            terr_eval_snow_surface(p_m, pom_ray_m, v, sun_dir, px_m, dist_m,
                near_pom * (1.0 - smoothstep(10.0, 18.0, dist_m)) * snow_w,
                albedo, macro, snow_col, snow_slope, snow_rough, snow_f0, snow_f90);
        }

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

                snow_col *= mix(vec3(1.0), vec3(0.62, 0.74, 0.90), d_eff);
                snow_col *= mix(1.0, 1.08, r_eff * (1.0 - 0.65 * d_eff));
                snow_rough = clamp(mix(snow_rough, 0.34, s_eff * 0.68), 0.22, 0.88);
                snow_f0 = mix(snow_f0, vec3(0.056), s_eff * 0.55);
                snow_slope = mix(snow_slope, snow_slope * 0.45, d_eff * 0.75) + trk_grad * (0.48 * trk_fade);
                max_slope = max(max_slope, 0.72);
            }
        }
#endif

        // Exposed dark frozen rock, compacted gravel, and trodden packed-ice Warthog tracks (snow_w < 1.0)
        if (snow_w < 0.99)
        {
            vec3 rock_col = albedo * mix(1.0, macro.w, 0.65);
            vec2 rock_slope = vec2(0.0);
            float rock_rough = mix(0.76, 0.46, path_tread * 0.55);
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uvec2 rm_slots = terr_lut_rock_micro_slots();
            if (rm_slots.x != 0u)
            {
                vec2 uv_r = p.xy * 4.0;
                float du_r = px * 4.0;
                vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
                vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
                rock_slope = terr_decode_slope(rn.rgb) * mix(0.84, 0.42, path_tread);
                float gr = rn.a * 2.0 - 1.0;
                rock_col = albedo * mix(1.0, macro.w, 0.65)
                         * clamp(1.0 + 0.18 * gr, 0.78, 1.22) * mix(0.84, 1.04, ro.r);
                rock_rough = clamp(mix(ro.g, 0.42, path_tread * 0.55), 0.34, 0.92);
            }
#endif
            res_col = mix(rock_col, snow_col, snow_w);
            res_slope = mix(rock_slope, snow_slope, snow_w);
            res_rough = mix(rock_rough, snow_rough, snow_w);
            res_f0 = mix(vec3(mix(0.036, 0.044, path_tread)), snow_f0, snow_w);
            res_f90 = mix(vec3(mix(0.60, 0.74, path_tread)), snow_f90, snow_w);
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
    else if (TERR_SPEC_TERRAIN(4) && biome == 4)
    {
        // =========================================================================
        // ARCHETYPE 4 — VOLCANIC_ASH (d20 Keyes, dangercanyon, CE volcanic)
        // 5-step POM fractured dark basalt ledges + live sun horizon self-shadowing
        // + glassy obsidian micro-facets (roughness 0.14..0.28) vs ash-filled crevices.
        // =========================================================================
        max_slope = 0.64;
        vec2 p_wu = p.xy;
        vec3 broad = terr_field2_cubic(p_wu, 2.8, px);
        // Wave 58: Respect Bungie's worn cracked-mud/ash trail mask (a_clamped) & warm trail albedo
        // so worn volcanic paths stay super readable without procedural basalt washout!
        float path_w = smoothstep(0.42, 0.82, a_clamped);
        float warm_trail = smoothstep(1.12, 1.45, albedo.r / max(albedo.b, 0.015));
        float ash_macro = clamp(max(path_w * 0.82, smoothstep(-0.18, 0.55, macro.x * 0.55 + broad.x * 0.62)
                              * mix(0.85, 0.45, path_w)), 0.0, 1.0);

        vec2 rock_slope = broad.yz * 0.10;
        float rock_r = 0.44;
        float rock_mul = 1.0;
        float h_volc = 0.50;
        float pits = 0.0;
        float mica = 0.25;
        float volc_sun_vis = 1.0;
        vec2 ash_slope = vec2(0.0);
        float ash_r = 0.94;
        float ash_ao = 0.88;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uvec2 rm_slots = terr_lut_rock_micro_slots();
        uvec2 gm_slots = terr_lut_ground_micro_slots();
        if (rm_slots.x != 0u)
        {
            const float POM_DEPTH_VOLC_WU = 0.026;
            vec2 uv_r = p_wu * 3.2;
            float du_r = px * 3.2;
            float volc_pom = near_pom * (1.0 - smoothstep(10.0, 18.0, dist_m));
            if (volc_pom > 0.001)
            {
                float r_lod = terr_pom_lod(du_r);
                vec2 ray_r = (pom_ray_m * TERR_M_TO_WU) * 3.2;
                float h_v, t_v;
                uv_r = terr_pom_march(rm_slots.x, uv_r, ray_r,
                    POM_DEPTH_VOLC_WU * volc_pom, 1.0, false, r_lod, h_v, t_v);
                volc_sun_vis = terr_horizon_shadow(rm_slots.x, uv_r, h_v,
                    sun_dir.xy * 3.2, sun_dir.z, POM_DEPTH_VOLC_WU * 1.50, 1.0, false, 0.54, volc_pom,
                    r_lod, dist_m < 10.0);
            }
            vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
            vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_r, vec2(du_r, 0.0), vec2(0.0, du_r));
            rock_slope += terr_decode_slope(rn.rgb) * 1.10;
            h_volc = rn.a;
            rock_r = clamp(ro.g * 0.62, 0.24, 0.62);
            mica = ro.b;
            pits = ro.a;
            rock_mul = clamp((0.82 + 0.44 * h_volc) * (1.0 - 0.36 * pits), 0.46, 1.32);
        }
        if (gm_slots.x != 0u)
        {
            vec2 uv_g = (TERR_SPIN * p_wu) * 2.0;
            float du_g = px * 2.0;
            vec4 gn = textureGrad(hit_textures[gm_slots.x], uv_g, vec2(du_g, 0.0), vec2(0.0, du_g));
            vec4 go = textureGrad(hit_textures[gm_slots.y], uv_g, vec2(du_g, 0.0), vec2(0.0, du_g));
            ash_slope = transpose(TERR_SPIN) * terr_decode_slope(gn.rgb) * 0.58;
            ash_ao = go.r;
            ash_r = clamp(go.g + 0.08, 0.90, 0.97);
        }
#endif

        // Ash collects naturally inside recessed basalt crevices & Bungie's worn cracked-mud trails
        float ash = clamp(max(ash_macro * 0.85, smoothstep(0.46, 0.16, h_volc) * 0.72 + pits * 0.35), 0.0, 1.0);
        // Glassy obsidian cleavage micro-facets on exposed dark basalt ridges (damped on worn trails)
        float obsidian = smoothstep(0.48, 0.86, mica * (0.55 + 0.65 * h_volc)) * (1.0 - ash) * (1.0 - 0.75 * path_w);

        vec3 basalt_tint = mix(vec3(0.86, 0.88, 0.96), vec3(0.98, 0.96, 0.93), warm_trail * 0.85);
        vec3 basalt_col = albedo * mix(1.0, macro.w, 0.72) * mix(rock_mul, clamp(rock_mul, 0.80, 1.16), path_w)
                        * volc_sun_vis * mix(basalt_tint, vec3(0.66, 0.70, 0.80), obsidian * 0.55);
        vec3 ash_tint = mix(vec3(0.88, 0.85, 0.82), vec3(1.00, 0.98, 0.95), max(path_w, warm_trail) * 0.75);
        vec3 ash_col = albedo * mix(1.0, macro.w, 0.72) * mix(ash_ao, 1.0, path_w * 0.45)
                     * mix(0.76, 1.0, volc_sun_vis) * ash_tint;
        res_col = mix(basalt_col, ash_col, ash);
        res_slope = mix(rock_slope, ash_slope * mix(1.0, 0.65, path_w), ash * 0.78);
        // Unmistakable contrast: glassy obsidian micro-facets (0.14..0.28) vs fractured basalt (0.34..0.56) vs matte ash (0.92..0.96)
        float basalt_r = mix(rock_r + 0.12 * pits, 0.16 + 0.10 * (1.0 - obsidian), obsidian);
        res_rough = clamp(mix(basalt_r, ash_r, ash), 0.14, 0.97);
        res_f0 = vec3(mix(mix(0.048, 0.066, obsidian) * mix(0.60, 1.0, volc_sun_vis), 0.016, ash));
        res_f90 = vec3(mix(mix(0.72, 0.86, obsidian), 0.22, ash));
    }
    else if (TERR_SPEC_TERRAIN(5) && biome == 5)
    {
        // =========================================================================
        // ARCHETYPE 5 — GLACIAL_ICE (sidewinder ice, b40_cliff_ice, icefields ice)
        // Physically flat mirror-clear dark-blue/slate glacial ice + crisp reflections.
        // =========================================================================
        max_slope = 0.12;
        terr_eval_glacial_ice(p_m, v, sun_dir, px_m, dist_m, albedo, macro,
            res_col, res_slope, res_rough, res_f0, res_f90);
    }
    else if (TERR_SPEC_TERRAIN(6))
    {
        // =========================================================================
        // ARCHETYPE 6 — SWAMP_MUD (c10 swamp_a/b/underwater, a30 riverbed, CE mud)
        // 5-step POM sculpted mud ruts + live sun horizon self-shadowing + real
        // height-basin puddles (flat horizontal normal, roughness 0.03, sky refl,
        // darkened wet-mud rim) + mossy hummocks.
        // =========================================================================
        max_slope = 0.56;
        // Wave 58: Exact ratio-gated moss hue (1:1 with biome 2 & scatter) so c10 brown mud trails stay pure mud
        float max_rb_m = max(albedo.r, albedo.b);
        float moss_hue = smoothstep(1.03, 1.18, albedo.g / max(max_rb_m, 0.008))
                       * smoothstep(0.003, 0.016, albedo.g - max_rb_m);
        float flat_mask = smoothstep(0.78, 0.94, fn.z);

        // Broad organic terrain depression field (~2.8m + ~9.5m)
        float basin_macro = 0.50 + 0.34 * terr_val2_lod(p_m * 0.105 + vec2(2.3, -4.1), terr_noise_lod(px_m * 0.105))
                          + 0.24 * terr_val2_lod((TERR_SPIN * p_m) * 0.36 + vec2(-1.7, 3.2), terr_noise_lod(px_m * 0.36));

        vec2 p_wu = p.xy;
        vec2 mud_slope = vec2(0.0);
        float h_mud = 0.52;
        float mud_ao = 0.88;
        float mud_r = 0.72;
        float mud_mul = 1.0;
        float mud_sun_vis = 1.0;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uvec2 gm_slots = terr_lut_ground_micro_slots();
        if (gm_slots.x != 0u)
        {
            const float POM_DEPTH_MUD_WU = 0.024;
            vec2 uv_gm = p_wu * 2.0;
            float du_gm = px * 2.0;
            float mud_pom = near_pom * (1.0 - smoothstep(10.0, 18.0, dist_m));
            if (mud_pom > 0.001)
            {
                float gm_lod = terr_pom_lod(du_gm);
                vec2 ray_gm = (pom_ray_m * TERR_M_TO_WU) * 2.0;
                float h_m, t_m;
                uv_gm = terr_pom_march(gm_slots.x, uv_gm, ray_gm,
                    POM_DEPTH_MUD_WU * mud_pom, 1.0, false, gm_lod, h_m, t_m);
                mud_sun_vis = terr_horizon_shadow(gm_slots.x, uv_gm, h_m,
                    sun_dir.xy * 2.0, sun_dir.z, POM_DEPTH_MUD_WU * 1.50, 1.0, false, 0.44, mud_pom,
                    gm_lod, dist_m < 10.0);
            }
            vec4 gmn = textureGrad(hit_textures[gm_slots.x], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
            vec4 gmo = textureGrad(hit_textures[gm_slots.y], uv_gm, vec2(du_gm, 0.0), vec2(0.0, du_gm));
            mud_slope = terr_decode_slope(gmn.rgb);
            h_mud = gmn.a;
            mud_ao = clamp(gmo.r, 0.44, 1.0);
            mud_r = gmo.g;
            mud_mul = mix(0.25, 1.75, gmo.a);
        }
        else
#endif
        {
            vec3 f_m = terr_field2_cubic(p_wu, 24.0, px);
            mud_slope = f_m.yz * 0.08;
            h_mud = clamp(0.50 + 0.25 * f_m.x, 0.0, 1.0);
            mud_mul = clamp(1.0 + 0.08 * f_m.x, 0.86, 1.14);
        }

        // True height-basin puddle criterion: h_basin < puddle_thresh -> stagnant mirror water pool!
        float h_basin = clamp(0.58 * basin_macro + 0.42 * h_mud + 0.16 * moss_hue, 0.0, 1.0);
        const float PUDDLE_THRESH = 0.43;
        float puddle_w = smoothstep(PUDDLE_THRESH + 0.045, PUDDLE_THRESH - 0.055, h_basin) * flat_mask;
        float damp_rim = smoothstep(PUDDLE_THRESH + 0.22, PUDDLE_THRESH - 0.02, h_basin) * flat_mask;
        float moss_w = clamp(moss_hue * (1.0 - 0.90 * puddle_w) * (1.0 - 0.40 * damp_rim), 0.0, 1.0);

        mud_slope *= mix(1.05, 0.42, damp_rim);

        // Darkened saturated capillary wet mud rim contrasting sharply against drier crusty ridges
        vec3 dry_mud = albedo * mud_mul * mud_ao * macro.w * mud_sun_vis;
        vec3 wet_mud = pow(max(dry_mud, vec3(0.001)), vec3(1.30)) * vec3(0.46, 0.48, 0.42);
        vec3 mud_col = mix(dry_mud, wet_mud, damp_rim);
        float mud_rough = clamp(mix(mud_r * 0.92, 0.16 + 0.08 * (1.0 - mud_ao), damp_rim), 0.14, 0.92);
        vec3 mud_f0 = vec3(mix(0.024, 0.038, damp_rim) * mix(0.65, 1.0, mud_sun_vis));
        vec3 mud_f90 = vec3(mix(0.44, 0.78, damp_rim));

        // Mossy hummocks evaluated through unified volumetric grass-canopy evaluator
        if (moss_w > 0.01)
        {
            vec3 moss_col, moss_f0, moss_f90;
            vec2 moss_slope;
            float moss_rough;
            terr_eval_grass_canopy(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                bn, v, sun_dir, macro, dist_m, px, px_m, slope_fade, vz_abs,
                albedo, moss_w, mud_ao, 2,
                moss_col, moss_slope, moss_rough, moss_f0, moss_f90);
            mud_col = mix(mud_col, moss_col, moss_w);
            mud_slope = mix(mud_slope, moss_slope, moss_w);
            mud_rough = mix(mud_rough, moss_rough, moss_w);
            mud_f0 = mix(mud_f0, moss_f0, moss_w);
            mud_f90 = mix(mud_f90, moss_f90, moss_w);
        }

        // Stagnant mirror-smooth swamp puddles: flat horizontal normal (0,0,1), roughness 0.03,
        // pure dielectric water Fresnel (IOR 1.333 -> F0 0.020), dark tea-stained submerged silt
        vec3 puddle_col = dry_mud * vec3(0.32, 0.36, 0.28);
        vec2 calm_ripple = (puddle_w > 0.001) ? (terr_field2_cubic(p_m, 2.4, px_m).yz * 0.002) : vec2(0.0);
        res_col = mix(mud_col, puddle_col, puddle_w);
        res_slope = mix(mud_slope, calm_ripple, puddle_w);
        res_rough = mix(mud_rough, 0.03, puddle_w);
        res_f0 = mix(mud_f0, vec3(0.020), puddle_w);
        res_f90 = mix(mud_f90, vec3(0.95), puddle_w);
        bn = normalize(mix(bn, vec3(0.0, 0.0, 1.0), puddle_w * 0.92));
    }

    // Wave 57A: Physical capillary wet shoreline band (0..0.45 m above live map water_z) on
    // marsh/swamp/woodland banks (c10_swamp, a30 riverbed): pow(albedo, 1.35) * 0.52 + roughness 0.10..0.22
    if (has_water_z && ((TERR_SPEC_TERRAIN(2) && biome == 2) || (TERR_SPEC_TERRAIN(6) && biome == 6)))
    {
        float z_above_m = (p.z - water_z) * TERR_WU_TO_M;
        float z_cap_m = z_above_m + 0.045 * macro.x + 0.022 * macro.y;
        float cap_wet = (1.0 - smoothstep(-0.02, 0.45, z_cap_m))
                      * smoothstep(-1.35, -0.04, z_above_m);
        if (cap_wet > 0.001)
        {
            float foam_m = smoothstep(-0.03, 0.02, z_cap_m) * (1.0 - smoothstep(0.03, 0.09, z_cap_m))
                         * smoothstep(0.32, 0.80, 0.50 + 0.50 * terr_val2(p_m * 2.6 + vec2(-2.1, 4.3)));
            vec3 cap_col = pow(max(res_col, vec3(0.001)), vec3(1.35)) * 0.52;
            res_col = mix(res_col, cap_col, cap_wet);
            res_col = mix(res_col, vec3(0.48, 0.52, 0.44) * macro.w, foam_m * 0.10);
            res_rough = mix(res_rough, mix(0.22, 0.10, cap_wet), cap_wet);
            res_f0 = mix(res_f0, vec3(0.028), cap_wet);
            res_f90 = mix(res_f90, vec3(0.90), cap_wet);
            res_slope *= mix(1.0, 0.45, cap_wet);
        }
    }

    // Wave 57A: Cliff-to-floor slope-transition scree & moss apron (0.42 < fn.z < 0.85)
    // Softens sharp 2001 canyon/valley floor-to-cliff creases across bloodgulch, a30, and b30
    // while keeping snow (3) and glacial ice (5) 100% untouched.
    if ((TERR_SPEC_TERRAIN(0) && biome == 0) || (TERR_SPEC_TERRAIN(1) && biome == 1) ||
        (TERR_SPEC_TERRAIN(2) && biome == 2) || (TERR_SPEC_TERRAIN(6) && biome == 6))
    {
        float bank_band = smoothstep(0.42, 0.56, fn.z) * (1.0 - smoothstep(0.74, 0.85, fn.z));
        if (bank_band > 0.01)
        {
            float talus_n = 0.50 + 0.50 * terr_val2_lod(p_m * 0.72 + vec2(3.1, -2.7), terr_noise_lod(px_m * 0.72));
            float scree_w = clamp(bank_band * (0.48 + 0.52 * talus_n) * (0.78 + 0.22 * macro.z), 0.0, 1.0);
            vec2 scree_slope = vec2(0.0);
            float scree_ao = 1.0;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
            uvec2 rm_slots = terr_lut_rock_micro_slots();
            if (rm_slots.x != 0u)
            {
                vec2 uv_sc = p.xy * 3.0;
                float d_sc = px * 3.0;
                vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_sc, vec2(d_sc, 0.0), vec2(0.0, d_sc));
                vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_sc, vec2(d_sc, 0.0), vec2(0.0, d_sc));
                scree_slope = terr_decode_slope(rn.rgb) * 0.62;
                scree_ao = clamp(ro.r, 0.55, 1.0);
            }
#endif
            if (TERR_SPEC_TERRAIN(1) && biome == 1)
            {
                // Desert gravelly sandstone talus scree (Blood Gulch / a50 cliff bases)
                vec3 scree_col = albedo * vec3(0.84, 0.78, 0.72) * (0.86 + 0.24 * talus_n) * scree_ao * macro.w;
                res_col = mix(res_col, scree_col, scree_w * 0.55);
                res_rough = mix(res_rough, 0.88, scree_w * 0.58);
                res_f0 = mix(res_f0, vec3(0.026), scree_w * 0.50);
            }
            else if ((TERR_SPEC_TERRAIN(2) && biome == 2) || (TERR_SPEC_TERRAIN(6) && biome == 6))
            {
                // Woodland/swamp mossy damp stone on green banks; clean brown talus gravel on sloping dirt roads!
                float moss_apron_ok = smoothstep(0.98, 1.10, albedo.g / max(max(albedo.r, albedo.b), 0.008));
                vec3 earth_talus = albedo * vec3(0.86, 0.82, 0.76) * scree_ao * macro.w;
                vec3 moss_stone = mix(albedo * vec3(0.76, 0.82, 0.72), vec3(0.048, 0.095, 0.026), 0.38 * talus_n)
                                * scree_ao * macro.w;
                res_col = mix(res_col, mix(earth_talus, moss_stone, moss_apron_ok), scree_w * 0.55);
                res_rough = mix(res_rough, 0.82, scree_w * 0.52);
                res_f0 = mix(res_f0, vec3(0.024), scree_w * 0.45);
            }
            else if (TERR_SPEC_TERRAIN(0))
            {
                // Coastal sandstone pebble & damp stone bank (b30)
                vec3 coast_scree = albedo * vec3(0.86, 0.82, 0.76) * (0.88 + 0.22 * talus_n) * scree_ao * macro.w;
                res_col = mix(res_col, coast_scree, scree_w * 0.50);
                res_rough = mix(res_rough, 0.84, scree_w * 0.50);
            }
            res_slope = mix(res_slope, res_slope * 0.55 + scree_slope, scree_w * 0.65);
        }
    }

    out_diffuse = clamp(mix(albedo, res_col, slope_fade), 0.0, 1.0);
    out_normal = terr_apply_slope(bn, fn, v, res_slope, slope_fade, max_slope);
    out_roughness = mix(0.88, res_rough, slope_fade);
    out_f0 = mix(vec3(0.022), res_f0, slope_fade);
    out_f90 = mix(vec3(0.42), res_f90, slope_fade);
    terr_out_glint *= slope_fade;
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
    bool is_ice = TERR_SPEC_CLIFF(5) && (profile == 5);
    bool is_snow_ledge = TERR_SPEC_CLIFF(6) && (profile == 6);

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
    vec4 macro = terr_macro_breakup(p_m + vec2(0.0, p.z * 0.85), px_m);
    bool has_sun = false;
    bool has_water_z = false;
    vec3 sun_dir = normalize(vec3(0.42, 0.35, 0.837));
    float water_z = 0.0;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    sun_dir = terr_lut_sun_dir(has_sun);
    water_z = terr_lut_water_z(has_water_z);
#endif

    // Archetype 6: wind-sculpted snowbank & snow-draped cliff ledges (b40_cliff_snow)
    if (TERR_SPEC_CLIFF(6) && is_snow_ledge)
    {
        vec3 s_col, s_f0, s_f90;
        vec2 s_slope2;
        float s_rough;
        if (quality >= 2)
        {
            float vz_abs = abs(dot(v, fn));
            float ledge_pom = terr_pom_fade(dist_m, px_m, vz_abs) * smoothstep(0.15, 0.55, fn.z);
            vec2 ledge_ray_m = -(v.xy / max(vz_abs, 0.28));
            float lrlen = length(ledge_ray_m);
            if (lrlen > 3.2)
                ledge_ray_m *= (3.2 / lrlen);
            terr_eval_snow_surface(p_m + vec2(p.z * 0.45, -p.z * 0.35), ledge_ray_m, v, sun_dir,
                px_m, dist_m, ledge_pom, base, macro, s_col, s_slope2, s_rough, s_f0, s_f90);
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
        float rock_peek = (1.0 - smoothstep(-0.05, 0.24, fn.z)) * 0.48;
        vec3 s_tan = vec3(s_slope2.x, s_slope2.y, 0.0);
        s_tan -= bn * dot(bn, s_tan);
        vec3 shaded = normalize(bn - s_tan * min(0.76, 1.02 / max(length(s_tan), 1.0e-4)));
        shaded = normalize(shaded + max(0.0, min(0.10, dot(fn, v)) - dot(shaded, v)) * v);
        if (dot(shaded, fn) < 0.25)
            shaded = normalize(mix(fn, shaded, 0.5));
        out_diffuse = clamp(mix(s_col, base * macro.w * 0.82, rock_peek), 0.0, 1.0);
        out_normal = shaded;
        out_roughness = clamp(mix(s_rough, 0.84, rock_peek), 0.18, 0.94);
        out_f0 = mix(s_f0, vec3(0.034), rock_peek);
        out_f90 = mix(s_f90, vec3(0.56), rock_peek);
        return;
    }

    // Secondary bounce fast path (quality == 1): 1-tap macro + gentle strata tint
    if (quality == 1)
    {
        float z_band = sin(p.z * 4.2 + 1.4 * macro.x);
        vec3 col = base * macro.w * clamp(1.0 + 0.12 * z_band, 0.82, 1.18);
        if (profile == 3 || is_ice)
        {
            float snow_cap = smoothstep(0.54, 0.86, fn.z + 0.08 * macro.x);
            col = mix(col, vec3(0.76, 0.84, 0.92), snow_cap * 0.68);
            rough = mix(rough, 0.72, snow_cap);
        }
        else if (profile == 2)
        {
            float moss_cap = smoothstep(0.60, 0.88, fn.z + 0.08 * macro.x);
            col = mix(col, vec3(0.072, 0.125, 0.036), moss_cap * 0.52);
            rough = mix(rough, 0.90, moss_cap);
        }
        out_diffuse = clamp(col, 0.0, 1.0);
        out_normal = bn;
        out_roughness = clamp(rough, 0.12, 0.96);
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    // ---- Full primary G-buffer cliff evaluation (quality >= 2) ----
    // Per-archetype world-Z bedding scale & POM shelf depth (Wave 63C: tame SNOW_ROCK & SANDSTONE relief)
    float scale_u = (profile == 1 || profile == 0) ? 0.18 : (profile == 4 ? 0.25 : (profile == 3 ? 0.14 : 0.20));
    float scale_v = (profile == 1 || profile == 0) ? 0.24 : (profile == 4 ? 0.20 : (profile == 3 ? 0.14 : 0.22));
    float strata_amp = is_ice ? 0.0
        : (profile == 1 ? 0.80 : (profile == 0 ? 0.88 : (profile == 4 ? 0.94 : (profile == 3 ? 0.46 : 0.84))));

    vec3 tw = pow(max(abs(bn) - 0.24, 0.0), vec3(4.0));
    tw /= max(tw.x + tw.y + tw.z, 1.0e-5);

    vec3 world_slope = vec3(0.0);
    float strata_h = 0.55;
    float strata_band = 0.50;
    float crevice_ao = 1.0;
    float sun_vis = 1.0;
    float toksvig_r = rough;
    float weather = 0.35;
    float strata_mul = 1.0;
    float mica = 0.0;
    float obsidian = 0.0;

    // Broad macro geological warp along world Z breaks horizontal band periodicity across huge canyon walls
    float z_warp = p.z + (profile == 3 ? 0.36 : 0.58) * macro.x + (profile == 3 ? 0.14 : 0.22) * macro.y;
    float z_pom = z_warp;

    // Grazing-safe tangent-space POM depth & sun horizon self-shadowing (skips >= 24m cleanly!)
    float ndv_wall = abs(dot(v, bn));
    float wall_pom_fade = is_ice ? 0.0
        : (terr_pom_fade(dist_m, px_m, ndv_wall) * (1.0 - smoothstep(14.0, 24.0, dist_m)) * smoothstep(0.22, 0.62, tw.x + tw.y));
    float shelf_depth_wu = is_ice ? 0.0
        : (profile == 1 ? 0.082 : (profile == 4 ? 0.088 : (profile == 3 ? 0.044 : 0.078)));
    float hsh_strength = (profile == 3) ? 0.30 : (profile == 1 ? 0.48 : 0.60);

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 cs_slots = terr_lut_cliff_strata_slots();
    uvec2 rm_slots = terr_lut_rock_micro_slots();
    if (cs_slots.x != 0u)
    {
        float d_u = px * scale_u;
        float d_v = px * scale_v;
        float cs_lod = terr_pom_lod(max(d_u, d_v));
        vec2 gx = vec2(d_u, 0.0);
        vec2 gy = vec2(0.0, d_v);
        float wall_w = tw.x + tw.y;

        // Tangent-space view & sun projections on dominant vertical plane (strict >= 0.28 grazing clamp!)
        float v_vz = max(ndv_wall, 0.28);
        float l_wall = dot(sun_dir, bn);
        vec3 w_slope = vec3(0.0);
        float w_h = 0.0, w_band = 0.0, w_ao = 0.0, w_r = 0.0, w_mul = 0.0;

        if (tw.x > 0.02)
        {
            vec2 uv = vec2(p.y * scale_u, z_warp * scale_v);
            if (wall_pom_fade > 0.001 && tw.x >= tw.y)
            {
                vec2 ray_uv = -vec2(v.y * scale_u, v.z * scale_v) / v_vz;
                float h_hit, t_hit;
                vec2 uv_p = terr_pom_march(cs_slots.x, uv, ray_uv,
                    shelf_depth_wu * wall_pom_fade, 1.0, false, cs_lod, h_hit, t_hit);
                z_pom = z_warp + (uv_p.y - uv.y) / max(scale_v, 1.0e-4);
                uv = uv_p;
                sun_vis = terr_horizon_shadow(cs_slots.x, uv, h_hit,
                    vec2(sun_dir.y * scale_u, sun_dir.z * scale_v), l_wall,
                    shelf_depth_wu * 1.45, 1.0, false, hsh_strength, wall_pom_fade, cs_lod, dist_m < 12.0);
            }
            vec4 nt = textureGrad(hit_textures[cs_slots.x], uv, gx, gy);
            vec4 ot = textureGrad(hit_textures[cs_slots.y], uv, gx, gy);
            vec2 sl = terr_decode_slope(nt.rgb);
            w_slope += tw.x * vec3(0.0, sl.x, sl.y);
            w_h     += tw.x * nt.a;
            w_ao    += tw.x * ot.r;
            w_r     += tw.x * ot.g;
            w_band  += tw.x * ot.b;
            w_mul   += tw.x * mix(0.25, 1.75, ot.a);
        }
        if (tw.y > 0.02)
        {
            vec2 uv = vec2((p.x + 0.37) * scale_u, (z_warp - 0.19) * scale_v);
            if (wall_pom_fade > 0.001 && tw.y > tw.x)
            {
                vec2 ray_uv = -vec2(v.x * scale_u, v.z * scale_v) / v_vz;
                float h_hit, t_hit;
                vec2 uv_p = terr_pom_march(cs_slots.x, uv, ray_uv,
                    shelf_depth_wu * wall_pom_fade, 1.0, false, cs_lod, h_hit, t_hit);
                z_pom = z_warp + (uv_p.y - uv.y) / max(scale_v, 1.0e-4);
                uv = uv_p;
                sun_vis = terr_horizon_shadow(cs_slots.x, uv, h_hit,
                    vec2(sun_dir.x * scale_u, sun_dir.z * scale_v), l_wall,
                    shelf_depth_wu * 1.45, 1.0, false, hsh_strength, wall_pom_fade, cs_lod, dist_m < 12.0);
            }
            vec4 nt = textureGrad(hit_textures[cs_slots.x], uv, gx, gy);
            vec4 ot = textureGrad(hit_textures[cs_slots.y], uv, gx, gy);
            vec2 sl = terr_decode_slope(nt.rgb);
            w_slope += tw.y * vec3(sl.x, 0.0, sl.y);
            w_h     += tw.y * nt.a;
            w_ao    += tw.y * ot.r;
            w_r     += tw.y * ot.g;
            w_band  += tw.y * ot.b;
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
                w_slope += tw.z * vec3(sl.x, sl.y, 0.0) * 0.90;
                w_h     += tw.z * nt.a;
                w_ao    += tw.z * mix(0.64, 1.0, ot.r);
                w_r     += tw.z * ot.g;
                w_band  += tw.z * 0.50;
                w_mul   += tw.z * clamp(0.84 + 0.32 * nt.a, 0.68, 1.22);
                mica    += tw.z * ot.b;
            }
            else
            {
                w_h    += tw.z * 0.55;
                w_band += tw.z * 0.50;
                w_ao   += tw.z * 0.90;
                w_r    += tw.z * rough;
                w_mul  += tw.z * 1.0;
            }
        }
        world_slope = w_slope * strata_amp;
        strata_h    = clamp(w_h, 0.0, 1.0);
        strata_band = clamp(w_band, 0.0, 1.0);
        crevice_ao  = clamp(w_ao, 0.24, 1.0);
        toksvig_r   = clamp(w_r, 0.36, 0.96);
        weather     = clamp(1.0 - crevice_ao * 0.75 + 0.25 * (1.0 - strata_band), 0.0, 1.0);
        strata_mul  = clamp(w_mul, 0.56, 1.44);

        // Close-range crisp mineral grain kick from ROCK_MICRO on vertical faces (<22m); skip on glossy glacial ice
        float close_rock = is_ice ? 0.0 : ((1.0 - smoothstep(12.0, 24.0, dist_m)) * wall_w);
        if (rm_slots.x != 0u && close_rock > 0.01)
        {
            vec2 uv_c = (tw.x >= tw.y) ? vec2(p.y * 3.2, z_pom * 3.2) : vec2(p.x * 3.2, z_pom * 3.2);
            float dc = px * 3.2;
            vec4 rn = textureGrad(hit_textures[rm_slots.x], uv_c, vec2(dc, 0.0), vec2(0.0, dc));
            vec4 ro = textureGrad(hit_textures[rm_slots.y], uv_c, vec2(dc, 0.0), vec2(0.0, dc));
            vec2 rsl = terr_decode_slope(rn.rgb) * ((profile == 3 ? 0.34 : 0.58) * close_rock * (is_ice ? 0.30 : 1.0));
            world_slope += (tw.x >= tw.y) ? vec3(0.0, rsl.x, rsl.y) : vec3(rsl.x, 0.0, rsl.y);
            mica = max(mica, ro.b * close_rock);
            obsidian = max(obsidian, smoothstep(0.45, 0.85, ro.b * (0.5 + 0.7 * rn.a)) * close_rock);
            strata_mul *= mix(1.0, clamp(0.82 + 0.36 * rn.a, 0.72, 1.24), close_rock * (profile == 3 ? 0.40 : 0.70));
        }
    }
    else
#endif
    {
        vec3 fb = terr_field2_cubic(vec2(p.x + p.y, z_warp), 1.4, px);
        world_slope = vec3(fb.y * 0.10, fb.y * 0.10, fb.z * 0.18);
        strata_band = 0.5 + 0.35 * fb.x;
        crevice_ao = clamp(0.80 + 0.18 * fb.x, 0.50, 1.0);
    }

    // Bold macro world-Z geological rock-bed stratification (survives 0.58x FSR + ReBLUR even at 40..100m!)
    float z_geo = z_pom * TERR_WU_TO_M;
    float bed_a = 0.5 + 0.5 * tanh(2.1 * sin(z_geo * 0.82 + 1.15 * macro.x));
    float bed_b = 0.5 + 0.5 * tanh(1.8 * sin(z_geo * 2.15 - 0.90 * macro.y + 0.65 * macro.x));
    float bed_crev = exp(-14.0 * pow(sin(z_geo * 0.82 + 1.15 * macro.x), 2.0)) * smoothstep(0.20, 0.65, tw.x + tw.y);
    float macro_strata = clamp(0.58 * bed_a + 0.42 * bed_b, 0.0, 1.0);
    float strata_comb = clamp(0.52 * strata_band + 0.48 * macro_strata, 0.0, 1.0);

    // Wave 63C: Physical sun-vs-sky crevice fill & profile-calibrated cliff relief (#01, #10):
    //   - Direct-sun walls keep crisp geological shelf contrast.
    //   - Shadowed walls lit by diffuse sky/ground bounce soften narrow crevice occlusion so
    //     Blood Gulch overhangs & c40 cyan-lit alpine cliffs stay readable without dark wavy stripes.
    float ndl_wall = smoothstep(-0.15, 0.38, dot(bn, sun_dir));
    float eff_crev_ao = crevice_ao;
    float eff_strata_mul = strata_mul;
    float eff_sun_vis = sun_vis;
    float bed_crev_w = 0.34;
    float occ_floor = 0.18;
    if (profile == 3)
    {
        eff_crev_ao = mix(mix(0.72, 0.58, ndl_wall), 1.0, clamp((crevice_ao - 0.24) * (1.0 / 0.76), 0.0, 1.0));
        eff_strata_mul = mix(1.0, strata_mul, 0.50);
        eff_sun_vis = mix(mix(0.86, 1.0, sun_vis), sun_vis, ndl_wall);
        bed_crev_w = mix(0.06, 0.12, ndl_wall);
        occ_floor = mix(0.56, 0.46, ndl_wall);
    }
    else if (profile == 1)
    {
        eff_crev_ao = mix(mix(0.62, 0.42, ndl_wall), 1.0, clamp((crevice_ao - 0.24) * (1.0 / 0.76), 0.0, 1.0));
        eff_strata_mul = mix(1.0, strata_mul, mix(0.76, 0.92, ndl_wall));
        eff_sun_vis = mix(mix(0.84, 1.0, sun_vis), sun_vis, ndl_wall);
        bed_crev_w = mix(0.12, 0.24, ndl_wall);
        occ_floor = mix(0.52, 0.34, ndl_wall);
    }
    float total_occ = clamp(eff_crev_ao * eff_sun_vis * (1.0 - bed_crev_w * bed_crev), occ_floor, 1.0);

    vec3 col = base * eff_strata_mul * total_occ * macro.w;

    // Wave 57A: Cliff-base crease & slope-transition detector (smooth normal vs geometric face_n
    // divergence + transition slope 0.36..0.86) softens razor-sharp 2001 cliff-to-floor seams!
    float crease_div = smoothstep(0.015, 0.14, 1.0 - clamp(dot(fn, bn), 0.0, 1.0));
    float skirt_slope = smoothstep(0.36, 0.56, max(fn.z, bn.z)) * (1.0 - smoothstep(0.76, 0.88, fn.z));
    float seam_apron = clamp(max(skirt_slope * 0.85, crease_div * smoothstep(0.10, 0.55, bn.z) * 0.90)
                           * (0.65 + 0.35 * macro.z), 0.0, 1.0);

    if (TERR_SPEC_CLIFF(0) && profile == 0)
    {
        // COASTAL_SANDSTONE (b30, deathisland cliffs): warm stratified coastal ochre/buff beds + wet waterline base
        // Luminance-balanced with shadowed coastal rock floor (matching profile 1/3) so shaded cliffs flanking
        // bright Forerunner structures stay rich stratified stone instead of crushing to muddy black.
        float y = dot(base, vec3(0.27, 0.62, 0.11));
        float luma_bal = clamp(pow(0.16 / max(y, 0.016), 0.28), 0.82, 1.48);
        vec3 band_lo = vec3(0.80, 0.73, 0.66);
        vec3 band_hi = vec3(1.22, 1.13, 0.98);
        col *= luma_bal * mix(band_lo, band_hi, strata_comb);
        vec3 shade_floor = base * luma_bal * vec3(0.58, 0.54, 0.49) * (1.0 - 0.40 * ndl_wall);
        col = max(col, shade_floor);
        float z_above_m = (p.z - water_z) * TERR_WU_TO_M;
        float wet_base = (1.0 - smoothstep(-0.04, 0.72, z_above_m + 0.08 * macro.x)) * smoothstep(-1.5, -0.05, z_above_m);
        vec3 wet_cliff = pow(max(col, vec3(0.001)), vec3(1.35)) * vec3(0.46, 0.50, 0.54);
        col = mix(col, wet_cliff, wet_base);
        rough = clamp(mix(mix(toksvig_r + 0.10, toksvig_r - 0.12, strata_comb), 0.18, wet_base), 0.14, 0.96);
        f0 = vec3(mix((0.032 + 0.014 * mica) * mix(0.55, 1.0, total_occ), 0.042, wet_base));
        f90 = vec3(mix(0.54, 0.88, wet_base));
        float ledge = smoothstep(0.58, 0.88, fn.z + 0.08 * macro.x) * (1.0 - wet_base);
        col = mix(col, vec3(0.30, 0.25, 0.17) * macro.w, max(ledge * 0.30, seam_apron * 0.42 * (1.0 - wet_base)));
        rough = mix(rough, 0.90, max(ledge * 0.50, seam_apron * 0.50 * (1.0 - wet_base)));
        world_slope *= mix(1.0, 0.72, seam_apron);
    }
    else if (TERR_SPEC_CLIFF(1) && profile == 1)
    {
        // SANDSTONE (bloodgulch, a50): unmistakable physical sedimentary canyon stratification
        // Alternating warm ironstone/terracotta, pale buff sandstone, and readable siltstone ledges!
        float y = dot(base, vec3(0.27, 0.62, 0.11));
        float luma_bal = clamp(pow(0.21 / max(y, 0.018), 0.30), 0.76, 1.40);
        vec3 silt_dark = mix(vec3(0.84, 0.74, 0.66), vec3(0.76, 0.66, 0.58), ndl_wall);
        vec3 iron_mid  = vec3(1.16, 0.92, 0.74);
        vec3 buff_hi   = vec3(1.22, 1.10, 0.90);
        vec3 band_tint = (strata_comb < 0.5)
            ? mix(silt_dark, iron_mid, strata_comb * 2.0)
            : mix(iron_mid, buff_hi, (strata_comb - 0.5) * 2.0);
        col *= luma_bal * band_tint;
        col *= mix(vec3(1.0), vec3(0.86, 0.77, 0.70), weather * mix(0.16, 0.24, ndl_wall));
        // Shadowed-overhang terracotta floor so shaded Blood Gulch cliffs stay readable under sky bounce
        vec3 shade_floor = base * luma_bal * vec3(0.56, 0.52, 0.48) * (1.0 - 0.45 * ndl_wall);
        col = max(col, shade_floor);
        // Dusty desert silt cap on upward canyon shelves + gravelly sandstone talus scree on floor seams
        float dust_cap = smoothstep(0.58, 0.88, fn.z + 0.09 * macro.x) * clamp(eff_crev_ao + 0.25, 0.0, 1.0);
        vec3 talus_col = base * vec3(0.86, 0.76, 0.64) * macro.w * (0.86 + 0.22 * macro.z);
        col = mix(col, vec3(0.31, 0.20, 0.11) * macro.w, dust_cap * 0.42);
        col = mix(col, talus_col, seam_apron * 0.48);
        // Distinct roughness per rock bed: hard quartz-sandstone (0.60) vs soft dusty siltstone (0.94)
        float bed_r = mix(toksvig_r + 0.10, toksvig_r - 0.12, strata_comb) + 0.09 * bed_crev;
        rough = clamp(mix(bed_r, 0.94, max(dust_cap, seam_apron * 0.68)), 0.54, 0.97);
        f0 = vec3(mix((0.032 + 0.012 * mica) * mix(0.55, 1.0, total_occ), 0.018, max(dust_cap, seam_apron * 0.55)));
        f90 = vec3(mix(0.48, 0.28, max(dust_cap, seam_apron * 0.55)));
        world_slope *= mix(1.0, 0.70, seam_apron);
    }
    else if (TERR_SPEC_CLIFF(2) && profile == 2)
    {
        // GRANITE_SLATE (a30, beavercreek, timberland, infinity): bold cool alpine granite + mossy ledges & skirts
        vec3 band_tint = mix(vec3(0.76, 0.81, 0.87), vec3(1.14, 1.12, 1.08), strata_comb);
        col *= band_tint;
        float moss_cap = smoothstep(0.58, 0.88, fn.z + 0.10 * macro.x) * smoothstep(0.20, 0.72, macro.z + 0.28 * weather);
        float moss_seam = max(moss_cap * 0.68, seam_apron * 0.58);
        col = mix(col, vec3(0.056, 0.114, 0.028) * macro.w, moss_seam);
        rough = clamp(mix(toksvig_r - 0.06 * mica, 0.90, max(moss_cap, seam_apron * 0.60)), 0.40, 0.96);
        f0 = vec3(mix((0.040 + 0.016 * mica) * mix(0.50, 1.0, total_occ), 0.014, max(moss_cap, seam_apron * 0.55)));
        f90 = vec3(mix(0.62, 0.18, max(moss_cap, seam_apron * 0.55)));
        world_slope *= mix(1.0, 0.74, seam_apron);
    }
    else if (TERR_SPEC_CLIFF(3) && profile == 3)
    {
        // SNOW_ROCK (b40_cliff_wall, c40, gephyrophobia): clean alpine slate + crisp snow cap + Toksvig AA
        vec3 band_tint = mix(vec3(0.86, 0.90, 0.96), vec3(1.10, 1.12, 1.15), strata_comb);
        col *= band_tint;
        col = max(col, base * vec3(0.56, 0.58, 0.62) * (1.0 - 0.35 * ndl_wall));
        float snow_cap = smoothstep(0.50, 0.84, fn.z + 0.13 * macro.x + 0.08 * weather);
        vec3 cap_col = mix(vec3(0.66, 0.80, 0.95), vec3(0.88, 0.93, 0.98), eff_sun_vis) * macro.w;
        float glint = terr_snow_glint(p_m, v, sun_dir, px_m, dist_m, 0.58, eff_sun_vis) * snow_cap;
        col = mix(col, cap_col, snow_cap * 0.84) + vec3(0.04, 0.05, 0.065) * glint;
        float slope_var = dot(world_slope, world_slope);
        float base_r_aa = sqrt(clamp(toksvig_r * toksvig_r + 0.14 * slope_var, 0.0, 0.92));
        rough = clamp(mix(max(base_r_aa, 0.58) - 0.04 * mica, 0.66 - 0.24 * glint, snow_cap), 0.24, 0.95);
        f0 = vec3(mix((0.036 + 0.012 * mica) * mix(0.62, 1.0, total_occ), 0.046 + 0.05 * glint, snow_cap));
        f90 = vec3(mix(0.56, 0.82, snow_cap));
    }
    else if (TERR_SPEC_CLIFF(4) && profile == 4)
    {
        // BASALT (d20, dangercanyon cliffs): fractured dark basalt strata ledges + glassy obsidian
        // micro-facets + dead-matte ash-filled crevices & shelves
        vec3 band_tint = mix(vec3(0.70, 0.73, 0.82), vec3(1.16, 1.12, 1.08), strata_comb);
        col *= band_tint;
        float ash_cap = clamp(max(smoothstep(0.60, 0.88, fn.z + 0.08 * macro.x),
                                  (1.0 - crevice_ao) * 0.55 + bed_crev * 0.50), 0.0, 1.0);
        col = mix(col, vec3(0.082, 0.078, 0.074) * macro.w, ash_cap * 0.58);
        float obs_w = obsidian * (1.0 - ash_cap);
        float basalt_r = mix(toksvig_r * 0.72 - 0.08 * mica, 0.16 + 0.10 * (1.0 - obs_w), obs_w);
        rough = clamp(mix(basalt_r, 0.95, ash_cap), 0.15, 0.97);
        f0 = vec3(mix(mix(0.050, 0.066, obs_w) * mix(0.55, 1.0, total_occ), 0.016, ash_cap));
        f90 = vec3(mix(mix(0.72, 0.86, obs_w), 0.24, ash_cap));
    }
    else if (TERR_SPEC_CLIFF(5))
    {
        // CLIFF_ICE (profile == 5, sidewinder cliff, icefields ice cliff):
        // Dual-layer glacial blue-ice wall (glossy 0.05..0.12 top glaze over 3-depth parallax
        // sapphire/cyan fracture planes) bounded by powdery snow-drift collars & ledge caps!
        vec2 ice_p_m = (tw.x >= tw.y) ? vec2(p.y, z_pom) * TERR_WU_TO_M : vec2(p.x, z_pom) * TERR_WU_TO_M;
        // Project view into vertical wall tangent frame for clean Snell refraction across cliff faces
        vec3 v_wall = (tw.x >= tw.y) ? vec3(v.y, v.z, max(ndv_wall, 0.28)) : vec3(v.x, v.z, max(ndv_wall, 0.28));
        vec3 ice_col, ice_f0, ice_f90;
        vec2 ice_slp;
        float ice_r;
        terr_eval_glacial_ice(ice_p_m, v_wall, sun_dir, px_m, dist_m, base, macro,
            ice_col, ice_slp, ice_r, ice_f0, ice_f90);
        // Glacial ice wall preserves Bungie's exact retail cliff palette + smooth glaze normals
        world_slope = (tw.x >= tw.y) ? vec3(0.0, ice_slp.x, ice_slp.y) : vec3(ice_slp.x, 0.0, ice_slp.y);
        col = mix(base * macro.w, ice_col, 0.62);
        col = max(col, base * vec3(0.58, 0.62, 0.68) * (1.0 - 0.35 * ndl_wall));

        float snow_cap = smoothstep(0.48, 0.82, fn.z + 0.12 * macro.x);
        float glint = terr_snow_glint(p_m, v, sun_dir, px_m, dist_m, 0.62, eff_sun_vis) * snow_cap;
        vec3 cap_col = mix(vec3(0.76, 0.82, 0.89), vec3(0.90, 0.93, 0.97), eff_sun_vis) * macro.w;
        col = mix(col, cap_col, snow_cap * 0.78) + vec3(0.035, 0.042, 0.050) * glint;
        // Frosted alpine ice cliff wall: crisp icy specular with Toksvig AA without mirror-noise shimmer
        float ice_slope_var = dot(world_slope, world_slope);
        float ice_r_aa = sqrt(clamp(max(ice_r + 0.12, 0.16) * max(ice_r + 0.12, 0.16) + 0.10 * ice_slope_var, 0.0, 0.90));
        rough = clamp(mix(ice_r_aa, 0.74 - 0.20 * glint, snow_cap), 0.14, 0.88);
        f0 = mix(ice_f0, vec3(0.042 + 0.05 * glint), snow_cap);
        f90 = mix(ice_f90, vec3(0.78), snow_cap);
    }

    vec3 s_tan = world_slope;
    s_tan -= bn * dot(bn, s_tan);
    float max_cliff_slope = (profile == 3) ? 0.62 : (profile == 1 ? 0.84 : 0.95);
    vec3 shaded = normalize(bn - s_tan * min(max_cliff_slope, 1.15 / max(length(s_tan), 1.0e-4)));
    shaded = normalize(shaded + max(0.0, min(0.10, dot(fn, v)) - dot(shaded, v)) * v);
    if (dot(shaded, fn) < 0.25)
        shaded = normalize(mix(fn, shaded, 0.5));

    out_diffuse = clamp(col, 0.0, 1.0);
    out_normal = shaded;
    out_roughness = clamp(rough, 0.04, 0.97);
    out_f0 = f0;
    out_f90 = f90;
}

#endif
