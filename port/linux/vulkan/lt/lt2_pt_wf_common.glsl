// LT2_PT_WF_COMMON.GLSL
//
// Shared definitions, buffer/image contracts, BRDF, fast area-sampled static lamps,
// visibility queries, and packing helpers for the striped wavefront path tracer
// (lt2_pt_wf_*.comp). Included after lt2_common.glsl.

#ifndef LT2_PT_WF_COMMON_GLSL
#define LT2_PT_WF_COMMON_GLSL

// Shade, combine and reuse must agree on the glossy history encoding.
#ifndef WF_DIRECTIONAL
#define WF_DIRECTIONAL 1
#endif

#include "lt2_weather_surface.glsl"
#include "pt_slots.h"

// ---------- flags (own.seed.w)
#define WF_FLAG_PLAYABLE         1u
#define WF_FLAG_AUTO_SPP         2u
#define WF_FLAG_RR               4u
#define WF_FLAG_DI_HISTORY       8u
#define WF_FLAG_SECONDARY_GUIDED 16u
#define WF_FLAG_SHARC            32u
#define WF_FLAG_RR_GUIDES        64u
#define WF_FLAG_LAMP_GRID        128u
#define WF_FLAG_RESTIR_GI        256u
#define WF_FLAG_GI_HISTORY       512u
#define WF_FLAG_RESTIR_SPEC      1024u
#define WF_FLAG_SPEC_HISTORY     2048u
#define WF_FLAG_LIGHT_CDF        4096u
#define WF_FLAG_RAY_SORT         8192u
#define WF_FLAG_ROUGH_SPEC_FOLD  16384u
#define WF_FLAG_COMPOSE_OUT      32768u
#define WF_FLAG_COMPOSE_CLEAR    65536u
#define WF_FLAG_COMPOSE_AIR      131072u
#define WF_FLAG_PRIM_RAD         262144u
#define WF_FLAG_PRE_TRANSP       524288u
#define WF_FLAG_CLEAN_GUIDES     1048576u
#define WF_FLAG_HALF_RES_BUF     2097152u
#define WF_FLAG_CHECKER_DI       4194304u
#define WF_FLAG_PT_NATIVE_GBUF   8388608u
#define WF_FLAG_QUAD_DI          16777216u
#ifndef PT_FLAG_REGIR_VIS
#define PT_FLAG_REGIR_VIS        (1u << 26u)
#endif

// ---------- Unified ReSTIR DI reservoir classes & flags (WF_IMG_DI_RES_{CURR,PREV})
#define WF_DI_CLASS_NONE         0u
#define WF_DI_CLASS_STATIC       1u
#define WF_DI_CLASS_CHANGING     2u
#define WF_DI_CLASS_SUN          3u
#define WF_DI_RES_FLAG_VERIFIED  0x40000000u
#define WF_DI_RES_FLAG_GI_DEFER  0x20000000u

// Image slots (WF_IMG_*) and buffer slots (WF_BUF_*, PT_BUF_*) are centralized in pt/pt_slots.h.

// ---------- ray packed_flags & pixel-map bits
#define WF_RAY_FLAG_SPECULAR      (1u << 28u)
#define WF_RAY_FLAG_DELTA         (1u << 29u) // when WF_RAY_FLAG_SPECULAR is set
#define WF_RAY_FLAG_FIRST_GLOSSY  (1u << 30u) // when WF_RAY_FLAG_SPECULAR is set
#define WF_RAY_FLAG_FIRST_DIFFUSE (1u << 30u) // when WF_RAY_FLAG_SPECULAR is clear
#define WF_RAY_FLAG_FIRST_PERSON  (1u << 31u)
#define WF_PMAP_FIRST_RAY_MASK     0x007FFFFFu
#define WF_PMAP_FLAG_SPEC_ZERO_DRAW (1u << 23u)
#define WF_PMAP_FLAG_GI_ELIGIBLE   (1u << 29u)
#define WF_PMAP_FLAG_SPEC_ELIGIBLE (1u << 30u)
#define WF_PMAP_FLAG_ROUGH_FOLD    (1u << 31u)

// World-Space ReGIR 2-cascade clipmap geometry (stored in WF_BUF_REGIR)
#define WF_REGIR_MAGIC       0x52454731u
#define WF_REGIR_HEADER      16u
#define WF_REGIR_SLOTS       64u
#define WF_REGIR_CELLS_PER_CASCADE 2048u
#define WF_REGIR_TOTAL_CELLS 4096u
#define WF_REGIR_C0_CELL     2.0
#define WF_REGIR_C1_CELL     8.0

// See tools/pt_probe.py. Keep all diagnostic branches out of shipped kernels.
#ifdef WF_PROBE
void wf_probe(ivec2 pixel, uint row, uvec4 value)
{
    if (own.wf.w != (0x80000000u | (uint(pixel.y) << 16u) | uint(pixel.x)))
        return;
    for (uint i = 0u; i < 4u; ++i)
        lt2_buffers[WF_BUF_COUNTS].words[288u + 4u * row + i] = value[i];
}
#define WF_RECORD(pixel, row, value) wf_probe(pixel, row, floatBitsToUint(value))
#else
#define WF_RECORD(pixel, row, value)
#endif

// 2-level cascaded 3D world-space static-lamp near grid in one 36 MiB buffer (stride 64 when WF_FLAG_LIGHT_CDF,
// else legacy stride 32 in the first 18 MiB):
// Cascade 1 (coarse): 64x64x32 over world lamp AABB (header words 0..11, cells at WF_LAMP_GRID_HEADER).
// Cascade 0 (fine):   32x32x16 @ 2.5 wu centered on camera (header words 12..15, cells at WF_LAMP_GRID_C0_BASE).
#define WF_LAMP_GRID_X       64u
#define WF_LAMP_GRID_Y       64u
#define WF_LAMP_GRID_Z       32u
#define WF_LAMP_GRID_NEAR    32u
#define WF_LAMP_GRID_STRIDE  64u
#define WF_LAMP_GRID_HEADER  16u
#define WF_LAMP_GRID_C0_X       32u
#define WF_LAMP_GRID_C0_Y       32u
#define WF_LAMP_GRID_C0_Z       16u
#define WF_LAMP_GRID_C0_CELLS   (WF_LAMP_GRID_C0_X * WF_LAMP_GRID_C0_Y * WF_LAMP_GRID_C0_Z)
#define WF_LAMP_GRID_C0_CELL    2.5
#define WF_LAMP_GRID_C0_INV     (1.0 / 2.5)
#define WF_LAMP_GRID_C0_BASE_LEGACY (WF_LAMP_GRID_HEADER + WF_LAMP_GRID_X * WF_LAMP_GRID_Y * WF_LAMP_GRID_Z * WF_LAMP_GRID_NEAR)
#define WF_LAMP_GRID_C0_BASE    (WF_LAMP_GRID_HEADER + WF_LAMP_GRID_X * WF_LAMP_GRID_Y * WF_LAMP_GRID_Z * WF_LAMP_GRID_STRIDE)
#define WF_LAMP_GRID_VOSE_FLAG  0x80000000u
#define WF_LAMP_GRID_C0_SLOT_FLAG 0x40000000u
#define WF_LAMP_BVH_MAGIC       0x4C425648u
#define WF_LAMP_BVH_HEADER      16u
#define WF_LAMP_BVH_NODE_WORDS  8u
#define WF_LAMP_BVH_PVS_WORDS   16u

// ---------- shared constants (matching lt2_bake.glsl / lt2_path_hit.glsl / material.glsl)
#ifndef LT2_INPUT_CARDS
#define LT2_INPUT_CARDS 0x800u
#endif
#ifndef LT2_LIGHT_FLAG_STILL_COPY
#define LT2_LIGHT_FLAG_STILL_COPY 4096u
#endif
#ifndef LT2_BAKE_HEADER
#define LT2_BAKE_HEADER 0u
#endif
#ifndef LT2_BAKE_LAMPS_BUFFER
#define LT2_BAKE_LAMPS_BUFFER (LT2_BUFFER_OWN_STILL + 1)
#endif
#ifndef LT2_BAKE_SUNS
#define LT2_BAKE_SUNS 8u
#endif
#ifndef LT2_BAKE_SKY_AT
#define LT2_BAKE_SKY_AT (4u + LT2_BAKE_SUNS * 16u)
#endif
#ifndef LT2_BAKE_SKY_MOST
#define LT2_BAKE_SKY_MOST 8u
#endif
#ifndef LT2_BAKE_LAMPS_AT
#define LT2_BAKE_LAMPS_AT (LT2_BAKE_SKY_AT + LT2_BAKE_SKY_MOST * 8u)
#endif
#ifndef LT2_BAKE_LAMP_TRIANGLE
#define LT2_BAKE_LAMP_TRIANGLE 0u
#endif
#ifndef LT2_BAKE_LAMP_FIXTURE
#define LT2_BAKE_LAMP_FIXTURE 1u
#endif
#ifndef LT2_BAKE_LAMP_STILL
#define LT2_BAKE_LAMP_STILL 3u
#endif
#ifndef LT2_BAKE_LAMP_BASE_MASK
#define LT2_BAKE_LAMP_BASE_MASK 3u
#endif
#ifndef LT2_BAKE_LAMP_QUAD
#define LT2_BAKE_LAMP_QUAD 4u
#endif
#ifndef LT2_BAKE_LAMP_ANIMATED
#define LT2_BAKE_LAMP_ANIMATED 8u
#endif
#ifndef LT2_BAKE_LAMP_SWAPPED
#define LT2_BAKE_LAMP_SWAPPED 16u
#endif
#ifndef LT2_BAKE_LAMP_KIND_BITS
#define LT2_BAKE_LAMP_KIND_BITS 8u
#endif
#ifndef LT2_BAKE_LAMP_LIFT_UNIT
#define LT2_BAKE_LAMP_LIFT_UNIT 1.0e-4
#endif
#ifndef LT2_BAKE_GLOW_FIXTURE_FRONT
#define LT2_BAKE_GLOW_FIXTURE_FRONT 1.0e-3
#endif
#ifndef LT2_BAKE_LAMP_NEAREST2
#define LT2_BAKE_LAMP_NEAREST2 0.0025
#endif
#ifndef LT2_SOLID_ANGLE_MIN
#define LT2_SOLID_ANGLE_MIN 1.0e-3
#endif
#ifndef LT2_SOLID_ANGLE_MAX
#define LT2_SOLID_ANGLE_MAX 6.22
#endif
#ifndef LT2_BAKE_NEAR
#define LT2_BAKE_NEAR 32u
#endif
#ifndef LT2_BAKE_NO_TRIANGLE
#define LT2_BAKE_NO_TRIANGLE 0xFFFFFFFFu
#endif
#ifndef LT2_BAKE_NO_LAMP
#define LT2_BAKE_NO_LAMP 0xFFFFFFFFu
#endif
#ifndef LT2_BAKE_REACH
#define LT2_BAKE_REACH 4096.0
#endif
#ifndef LT2_BAKE_PI
#define LT2_BAKE_PI 3.14159265358979323846
#endif
#ifndef HIT_EVALS
#define HIT_EVALS (4096u * 4u + 4096u * 16u)
#endif
#ifndef EVAL_CLASS_ENVIRONMENT
#define EVAL_CLASS_ENVIRONMENT 1u
#endif
#ifndef EVAL_CLASS_MODEL
#define EVAL_CLASS_MODEL 2u
#endif
#ifndef LT2_PATH_MASK_PHYSICAL
#define LT2_PATH_MASK_PHYSICAL 0x1fu
#define LT2_PATH_MASK_FIRST_PERSON 0x04u
#define LT2_PATH_MASK_PLAYER 0x08u
#define LT2_PATH_MASK_GLOW 0x20u
#endif
#ifndef LT2_MATERIAL_TRANSPARENT
#define LT2_MATERIAL_TRANSPARENT 4u
#define LT2_TRANSMISSION_ALPHA 2u
#define LT2_TRANSMISSION_SHAPE 3u
#define LT2_TRANSMISSION_MODE_SHIFT 24
#define LT2_TRANSMISSION_SCALE 127.0
#endif

// ---------- basic math & RNG
float wf_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// Remap row-major gl_WorkGroupID.xy into 8-workgroup-wide vertical super-tiles for L2/MALL
// spatial locality (exact bijection for any gl_NumWorkGroups.xy).
uvec2 wf_swizzle_wg(uvec2 wg, uvec2 num_wg)
{
    uint linear = wg.y * num_wg.x + wg.x;
    const uint TILE_W = 8u;
    uint full_strips = num_wg.x / TILE_W;
    uint full_wgs = full_strips * TILE_W * num_wg.y;
    if (linear < full_wgs)
    {
        uint strip_size = TILE_W * num_wg.y;
        uint strip = linear / strip_size;
        uint rem = linear - strip * strip_size;
        uint y = rem / TILE_W;
        uint x = strip * TILE_W + (rem - y * TILE_W);
        return uvec2(x, y);
    }
    uint rem = linear - full_wgs;
    uint tail_w = max(num_wg.x - full_strips * TILE_W, 1u);
    uint y = rem / tail_w;
    uint x = full_strips * TILE_W + (rem - y * tail_w);
    return uvec2(x, y);
}

#ifdef WF_HAVE_FP16
f16vec3 wf_to_f16_rad(vec3 c)
{
    vec3 safe = (any(isnan(c)) || any(isinf(c))) ? vec3(0.0) : clamp(c, vec3(0.0), vec3(65000.0));
    return f16vec3(safe);
}

f16vec3 wf_to_f16_nrm(vec3 n)
{
    return f16vec3(clamp(n, vec3(-1.0), vec3(1.0)));
}
#endif

uint wf_next(inout uint h)
{
    h = h * 747796405u + 2891336453u;
    uint w = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (w >> 22u) ^ w;
}

float wf_random(inout uint h)
{
    return float(wf_next(h) >> 8) * (1.0 / 16777216.0);
}

vec2 wf_random_pair(inout uint h)
{
    float x = wf_random(h);
    return vec2(x, wf_random(h));
}

// Spatiotemporal Blue Noise (STBN): 8 independent 64x64 Ulichney Void-and-Cluster
// spatial blue-noise channels (64x128 RGBA8, L1-resident) combined with exact integer-wrapped
// Golden Ratio (1D) / R2 (2D) temporal low-discrepancy shifts plus a per-64x64-tile
// Cranley-Patterson rotation. Preserves 100% spatial blue-noise anti-correlation inside every
// 64x64 tile while making distinct tiles statistically independent (zero 64x64 periodic dot grid).
float wf_blue_scalar(ivec2 pixel, uint dim)
{
    uint bank = dim >> 3u;
    uvec2 tile = uvec2(pixel) >> 6u;
    uint tile_rot = (tile.x * 0x9e3779b1u) ^ (tile.y * 0x85ebca77u) ^ ((tile.x + tile.y * 31u) * 0x27d4eb2du);
    ivec2 p = ivec2(int((uint(pixel.x) + bank * 17u) & 63u),
                    int(((uint(pixel.y) + bank * 31u) & 63u) + ((dim & 4u) << 4u)));
    vec4 bn = texelFetch(lt2_float[LT2_IMAGE_BLUE_NOISE], p, 0);
    uint c = dim & 3u;
    float v = c == 0u ? bn.r : (c == 1u ? bn.g : (c == 2u ? bn.b : bn.a));
    uint phase = ((uint(v * 255.0 + 0.5) << 24u) | 0x00800000u) + own.seed.x * 0x9e3779b9u + tile_rot;
    return float(phase >> 8u) * (1.0 / 16777216.0);
}

// Fetch wf_blue_scalar(pixel, 0u) and wf_blue_scalar(pixel, 1u) in a single texelFetch.
vec2 wf_blue_pair01(ivec2 pixel)
{
    uvec2 tile = uvec2(pixel) >> 6u;
    uint tile_rot = (tile.x * 0x9e3779b1u) ^ (tile.y * 0x85ebca77u) ^ ((tile.x + tile.y * 31u) * 0x27d4eb2du);
    ivec2 p = ivec2(int(uint(pixel.x) & 63u), int(uint(pixel.y) & 63u));
    vec2 bn = texelFetch(lt2_float[LT2_IMAGE_BLUE_NOISE], p, 0).rg;
    uint shift = own.seed.x * 0x9e3779b9u + tile_rot;
    uvec2 phase = ((uvec2(bn * 255.0 + 0.5) << 24u) | uvec2(0x00800000u)) + shift;
    return vec2(phase >> 8u) * (1.0 / 16777216.0);
}

vec2 wf_sample_pair(ivec2 pixel, uint dimension)
{
    uint pair = dimension & 3u;
    uint bank = dimension >> 2u;
    uvec2 tile = uvec2(pixel) >> 6u;
    uvec2 tile_rot = uvec2(
        (tile.x * 0x9e3779b1u) ^ (tile.y * 0x85ebca77u),
        (tile.x * 0xc2b2ae35u) ^ (tile.y * 0x27d4eb2du));
    ivec2 p = ivec2(int((uint(pixel.x) + bank * 23u) & 63u),
                    int(((uint(pixel.y) + bank * 41u) & 63u) + ((pair & 2u) << 5u)));
    vec4 bn = texelFetch(lt2_float[LT2_IMAGE_BLUE_NOISE], p, 0);
    vec2 v = (pair & 1u) == 0u ? bn.rg : bn.ba;
    uvec2 base = (uvec2(v * 255.0 + 0.5) << 24u) | uvec2(0x00800000u);
    uvec2 phase = base + own.seed.x * uvec2(0xc13fa9a9u, 0x91e10da5u) + tile_rot;
    return vec2(phase >> 8u) * (1.0 / 16777216.0);
}

float wf_lobe_sample(ivec2 pixel)
{
    return wf_blue_scalar(pixel, 7u);
}

// RR accumulates the reconstructed color. Interleave the two reservoirs
// at 1 spp so a stationary pixel refreshes each lobe every other frame.
// Non-reservoir paths still use their actual draw probability.
// Wave 25 Pillar A: 2x1 alternating checkerboard parity for world indirect bounce rays
// (50% of world pixels trace fresh GI/Glossy each frame, alternating every frame so every
// pixel refreshes at half rate while off-checkerboard pixels reuse ReSTIR or bilateral LDS).
bool wf_bounce_checker_on(ivec2 pixel)
{
    return ((uint(pixel.x ^ pixel.y) ^ own.seed.x) & 1u) == 0u;
}

// Wave 44: 2x1 alternating checkerboard primary DI parity & half-width storage coordinates.
int wf_checker_parity(int y, uint frame_idx)
{
    return (y ^ int(frame_idx)) & 1;
}

// Wave 65: 2x2 Gray-code rotating-quad primary DI offset: (0,0) -> (1,0) -> (1,1) -> (0,1).
// Every consecutive frame steps by exactly 1 pixel (Manhattan distance 1, zero diagonal jumps)
// for tight temporal ReSTIR DI/GI/Spec conditioning across grazing surfaces.
ivec2 wf_quad_offset(uint frame_idx)
{
    uint p = frame_idx & 3u;
    return ivec2(int(((p >> 1u) ^ p) & 1u), int((p >> 1u) & 1u));
}

ivec2 wf_di_coord(ivec2 pixel)
{
    if ((own.seed.w & WF_FLAG_QUAD_DI) != 0u)
        return (pixel - pass.rectangle.xy) >> 1;
    return (own.seed.w & WF_FLAG_CHECKER_DI) != 0u
        ? ivec2((pixel.x - pass.rectangle.x) >> 1, pixel.y - pass.rectangle.y)
        : pixel;
}

// Wave 32/44/65: Half-res (W/2 x H/2) diffuse GI anchor relative to pass.rectangle.xy.
// In 2x2 rotating-quad DI mode, every dispatched active pixel IS the W/2 x H/2 anchor.
// In 2x1 checkerboard DI mode, every even row has exactly one active pixel per 2 columns
// (alternating between even and odd X each frame), aligning 1:1 with the W/2 x H/2 GI grid.
bool wf_gi_half_anchor(ivec2 pixel)
{
    if ((own.seed.w & WF_FLAG_QUAD_DI) != 0u)
        return true;
    ivec2 rel = pixel - pass.rectangle.xy;
    if ((own.seed.w & WF_FLAG_CHECKER_DI) != 0u)
        return (rel.y & 1) == 0 && ((rel.x ^ pixel.y ^ int(own.seed.x)) & 1) == 0;
    return ((uint(rel.x) | uint(rel.y)) & 1u) == 0u;
}

// Wave 65: Pixel-map linear index — compacted to (W/2 x H/2) in 2x2 rotating-quad mode
// (single-stripe guaranteed by use_half_resolve), full-res stripe index otherwise.
uint wf_pmap_index(ivec2 pixel)
{
    if ((own.seed.w & WF_FLAG_QUAD_DI) != 0u)
    {
        uint half_w = uint((pass.rectangle.z - pass.rectangle.x + 1) >> 1);
        ivec2 hp = (pixel - pass.rectangle.xy) >> 1;
        return uint(hp.y) * half_w + uint(hp.x);
    }
    return uint(pixel.y - int(own.wf.x)) * uint(pass.rectangle.z - pass.rectangle.x) +
        uint(pixel.x - pass.rectangle.x);
}

// Wave 38: Half-res (W/2 x H/2) reservoir coordinate when WF_FLAG_HALF_RES_BUF is set
// (4x smaller GI/Spec reservoirs fit in GPU L2/MALL); full-res pixel otherwise.
ivec2 wf_res_coord(ivec2 pixel)
{
    return (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u ? ((pixel - pass.rectangle.xy) >> 1) : pixel;
}

bool wf_interleave(bool single_sample, bool gi, bool spec)
{
    return single_sample && gi && spec && (own.seed.w & WF_FLAG_RR) != 0u;
}

bool wf_glossy_phase(ivec2 pixel)
{
    return ((uint(pixel.x ^ pixel.y) ^ own.seed.x) & 1u) != 0u;
}

// An attempted glossy draw below the horizon is a zero observation. A
// scheduled diffuse turn has no glossy observation and can borrow one.
uint wf_glossy_draws(bool paired, ivec2 pixel, bool eligible, uint count)
{
    return paired ? uint(wf_glossy_phase(pixel)) : (eligible ? min(count, 1u) : 0u);
}

// The previous frame has the opposite parity. Require a draw at the
// reprojected source when there is no fresh one here. A carried winner
// can still represent a valid mixture with a fresh observation.
bool wf_glossy_history(bool paired, uint draws, ivec2 previous)
{
    return !paired || draws != 0u || !wf_glossy_phase(previous);
}

// Both direct-lighting kernels must use the same split and throughput
// probability. Advance the RNG for multi-path draws before stratifying
// so that the direction keeps its own random dimensions.
bool wf_draw_glossy(ivec2 pixel, uint i, uint samples, uint primary_paths, bool gi, bool spec,
    inout float chance, inout uint rh)
{
    if (wf_interleave(samples == 1u, gi, spec))
    {
        chance = 0.5;
        return wf_glossy_phase(pixel);
    }
    float lobe = samples == 1u ? wf_lobe_sample(pixel) : wf_random(rh);
    if (primary_paths > 1u && chance > 0.0 && chance < 1.0)
    {
        uint paths = clamp(uint(float(primary_paths) * chance + 0.5), 1u, primary_paths - 1u);
        chance = float(paths) / float(primary_paths);
        return i < paths;
    }
    return lobe < chance;
}

void wf_frame(vec3 n, out vec3 t, out vec3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n.z), c = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = vec3(c, s + n.y * n.y * a, -n.y);
}

vec3 wf_cosine(vec3 n, vec2 xi)
{
    vec3 t, b;
    wf_frame(n, t, b);
    float r = sqrt(xi.x), phi = 2.0 * LT2_BAKE_PI * xi.y;
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0 - xi.x, 0.0)));
}

vec3 wf_offset(vec3 p, vec3 n)
{
    const float origin = 1.0 / 32.0, float_scale = 1.0 / 65536.0, int_scale = 256.0;
    ivec3 of_i = ivec3(int_scale * n);
    vec3 p_i = intBitsToFloat(floatBitsToInt(p) + ivec3(mix(vec3(of_i), vec3(-of_i), lessThan(p, vec3(0.0)))));
    return vec3(abs(p.x) < origin ? p.x + float_scale * n.x : p_i.x,
                abs(p.y) < origin ? p.y + float_scale * n.y : p_i.y,
                abs(p.z) < origin ? p.z + float_scale * n.z : p_i.z);
}

float wf_lift(vec3 p)
{
    return 0.004 + 2.0e-6 * max(max(abs(p.x), abs(p.y)), abs(p.z));
}

vec3 wf_primary_origin_from_ray(vec3 p, vec3 view, float dist, vec3 face, uint owner)
{
    float coord_max = max(max(abs(p.x), abs(p.y)),
        max(abs(p.z), max(abs(pass.camera[0].x), max(abs(pass.camera[0].y), abs(pass.camera[0].z)))));
    float eps = owner == 0u
        ? clamp(max(0.0006, 2.5e-5 * dist + 3.0e-6 * coord_max), 0.0006, 0.008)
        : (lt2_first_person(owner)
            ? wf_lift(p)
            : clamp(max(0.0028, 2.0e-5 * dist + 3.0e-6 * coord_max), 0.0028, 0.0060));
    if (dist > 1.0e-6)
    {
        // Back off along the guaranteed-clear camera ray first so concave floor-to-wall
        // creases never punch shadow/bounce origins behind overhanging sloped walls.
        float fv = max(dot(face, view), 0.0);
        float view_back = min(eps / max(fv, 0.12), min(0.015 * dist, 0.04));
        float rem_face = max(eps - view_back * fv, 0.0);
        return p + view * view_back + face * rem_face;
    }
    return p + face * eps;
}

vec3 wf_primary_origin(vec3 p, vec3 face, uint owner)
{
    vec3 to_cam = pass.camera[0].xyz - p;
    float d2 = dot(to_cam, to_cam);
    float dist = d2 > 1.0e-12 ? sqrt(d2) : 0.0;
    vec3 view = dist > 0.0 ? (to_cam / dist) : vec3(0.0);
    return wf_primary_origin_from_ray(p, view, dist, face, owner);
}

float wf_cone_spread(float omega)
{
    return 2.0 * sqrt(max(omega, 0.0) / 3.14159265);
}

uint wf_path_mask_fp(bool first_person)
{
    return LT2_PATH_MASK_PHYSICAL & ~(first_person ? LT2_PATH_MASK_PLAYER : LT2_PATH_MASK_FIRST_PERSON);
}

uint wf_path_mask(uint owner)
{
    return wf_path_mask_fp(lt2_first_person(owner));
}

// Monotonic 1D/2D VkDispatchIndirectCommand update for 64-wide workgroups.
void wf_indirect_update(uint base_word, uint first, uint total_items)
{
    if (total_items <= first)
        return;
    uint groups = (total_items + 63u) >> 6u;
    uint gx = min(groups, 65535u);
    uint gy = (groups + 65534u) / 65535u;
    // A whole workgroup reserves [first,total_items). Only publish dimensions
    // that grew. Reservations may complete out of order, so never poll the
    // command with non-atomic loads while other workgroups publish it.
    uint previous = (first + 63u) >> 6u;
    if (gx > previous)
        atomicMax(lt2_buffers[WF_BUF_COUNTS].words[base_word], gx);
    if (gy > (previous + 65534u) / 65535u)
        atomicMax(lt2_buffers[WF_BUF_COUNTS].words[base_word + 1u], gy);
    if (first == 0u)
        atomicMax(lt2_buffers[WF_BUF_COUNTS].words[base_word + 2u], 1u);
}

#ifdef LT_SKY_GLSL
// Sample the 1024x1024 captured sky mip chain (LT2_IMAGE_SKY_MIP) with cone-driven LOD
// (falling back to LT2_IMAGE_SKY, and to tag_sky for undrawn lower-hemisphere rays) with
// gentle sun-disk hotspot capping so analytic sun NEE is never double-counted.
vec3 wf_sample_captured_sky(vec3 dir, bool delta, float cone_y, vec3 tag_sky)
{
    vec3 captured = vec3(0.0);
    bool have_cap = false;
    if (textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x >= 256)
    {
        float lod = delta ? 0.0 : clamp(log2(max(cone_y * 96.0, 1.0)), 0.0, 3.0);
        captured = max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
            sky_square(normalize(dir)), lod).rgb, vec3(0.0));
        have_cap = true;
    }
    else if (textureSize(lt2_float[LT2_IMAGE_SKY], 0).x == 2 * SKY_SIZE)
    {
        vec2 sq = sky_square(normalize(dir)) * float(SKY_SIZE) - 0.5;
        ivec2 si = ivec2(floor(sq));
        vec2 sf = sq - vec2(si);
        ivec2 stop = ivec2(SKY_SIZE - 1);
        vec3 sa = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si, ivec2(0), stop), 0).rgb;
        vec3 sb = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si + ivec2(1, 0), ivec2(0), stop), 0).rgb;
        vec3 sc = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si + ivec2(0, 1), ivec2(0), stop), 0).rgb;
        vec3 sd = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si + ivec2(1, 1), ivec2(0), stop), 0).rgb;
        captured = max(mix(mix(sa, sb, sf.x), mix(sc, sd, sf.x), sf.y), vec3(0.0));
        have_cap = true;
    }
    if (have_cap)
    {
        float cap_lum = wf_luminance(captured);
        if (cap_lum > 1.0e-4)
        {
            float tag_lum = max(wf_luminance(tag_sky), 0.15);
            float max_cap = max(tag_lum * 3.5, 2.2);
            if (cap_lum > max_cap)
                captured *= max_cap / cap_lum;
            return captured;
        }
    }
    return tag_sky;
}

// Unified diffuse PT GI sky radiance: when Hillaire physical sky is active, modulates Halo's
// exposure-calibrated lt2_sky_tag(dir) by the directional chromaticity & zenith-to-horizon
// gradient of LT2_IMAGE_SKY_MIP (low mip), giving diffuse GI bounce authentic physical sky
// color & cloud bounce with zero exposure drift on bright or night levels.
vec3 wf_diffuse_sky(vec3 dir, vec3 tag_sky)
{
    if ((lt2_buffers[LT2_BUFFER_SKY_ATMO].words[0] & 1u) == 0u ||
        textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x < 256)
        return tag_sky;
    float tag_l = wf_luminance(tag_sky);
    if (tag_l <= 1.0e-5)
        return tag_sky;
    vec3 env_dir = max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
        sky_square(normalize(dir)), 5.0).rgb, vec3(0.0));
    // Equal-area octahedral center (0.5, 0.5) at mip 7 averages the upper sky hemisphere
    vec3 env_mean = max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
        vec2(0.5, 0.5), 7.0).rgb, vec3(0.0));
    float mean_l = wf_luminance(env_mean);
    if (mean_l <= 1.0e-4)
        return tag_sky;
    // Preserve directional sky luminance variation from the physical skybox while keeping
    // Halo's per-level sky tag color grading intact (e.g. a50's violet-indigo twilight canyon).
    float dir_l = wf_luminance(env_dir);
    float l_ratio = clamp(dir_l / mean_l, 0.35, 2.40);
    vec3 dir_tinted = clamp(env_dir / mean_l, vec3(0.35), vec3(2.40)) * tag_l;
    vec3 tag_modulated = tag_sky * l_ratio;
    return mix(tag_modulated, dir_tinted, 0.35);
}
#endif

// ---------- vertex & BRDF (matching lt2_pt.comp)
struct PtVertex
{
    vec3 p, n, face, v, diffuse, f0, f90;
    vec2 cone;
    float roughness;
    uint triangle, owner, instance;
    bool foliage;
};

vec3 pt_fresnel(PtVertex v, float cosine)
{
    float t = 1.0 - clamp(cosine, 0.0, 1.0);
    float t2 = t * t;
    return v.f0 + (v.f90 - v.f0) * (t2 * t2 * t);
}

vec3 pt_visible_normal(vec3 v, vec3 n, float alpha, vec2 u)
{
    vec3 t, b;
    wf_frame(n, t, b);
    vec3 ve = vec3(dot(v, t), dot(v, b), dot(v, n));
    vec3 vh = normalize(vec3(alpha * ve.xy, ve.z));
    float len2 = dot(vh.xy, vh.xy);
    vec3 t1 = len2 > 0.0 ? vec3(-vh.y, vh.x, 0.0) * inversesqrt(len2) : vec3(1.0, 0.0, 0.0);
    vec3 t2 = cross(vh, t1);
    float r = sqrt(u.x), phi = 2.0 * LT2_BAKE_PI * u.y;
    float a = r * cos(phi), c = mix(sqrt(max(1.0 - a * a, 0.0)), r * sin(phi), 0.5 * (1.0 + vh.z));
    vec3 nh = a * t1 + c * t2 + sqrt(max(1.0 - a * a - c * c, 0.0)) * vh;
    vec3 ne = normalize(vec3(alpha * nh.xy, max(nh.z, 0.0)));
    return normalize(t * ne.x + b * ne.y + n * ne.z);
}

float pt_smith(float cosine, float alpha2)
{
    return sqrt(alpha2 + (1.0 - alpha2) * cosine * cosine);
}

vec3 pt_specular(PtVertex v, vec3 l)
{
    float nv = max(dot(v.n, v.v), 0.0), nl = max(dot(v.n, l), 0.0);
    if (nl <= 0.0 || nv <= 0.0 || all(equal(max(v.f0, v.f90), vec3(0.0))))
        return vec3(0.0);
    vec3 h_sum = v.v + l;
    float h_len2 = dot(h_sum, h_sum);
    if (!(h_len2 > 1.0e-12))
        return vec3(0.0);
    float nv_eff = max(nv, 0.05);
    vec3 h = h_sum * inversesqrt(h_len2);
    float nh = max(dot(v.n, h), 0.0), alpha = max(v.roughness * v.roughness, 0.001);
    float alpha2 = alpha * alpha, den = (1.0 - nh * nh) + nh * nh * alpha2;
    float vis = 0.5 / max(nl * pt_smith(nv_eff, alpha2) + nv_eff * pt_smith(nl, alpha2), 1.0e-8);
    vec3 spec = pt_fresnel(v, dot(v.v, h)) * (alpha2 * vis / max(den * den, 1.0e-14));
    if (any(isnan(spec)) || any(isinf(spec)))
        return vec3(0.0);
    return max(spec, vec3(0.0));
}

vec3 pt_diffuse_share(PtVertex v, vec3 l)
{
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
        return vec3(1.0);
    if (all(equal(min(v.f0, v.f90), vec3(1.0))))
        return vec3(0.0);
    vec3 f90_eff = mix(v.f90, v.f0, v.roughness * v.roughness * 0.65);
    vec3 h_sum = v.v + l;
    float h_len2 = dot(h_sum, h_sum);
    vec3 h = h_len2 > 1.0e-12 ? h_sum * inversesqrt(h_len2) : v.n;
    float vh = clamp(dot(v.v, h), 0.0, 1.0);
    float omvh = 1.0 - vh;
    float omvh2 = omvh * omvh;
    vec3 f = v.f0 + (f90_eff - v.f0) * (omvh2 * omvh2 * omvh);
    // Allow polished metallic conductors (e.g. MJOLNIR mirror gold visor) to drop diffuse share
    // near zero so reflections stay crisp optical metal instead of 18%-matte washed out.
    float f0_peak = max(v.f0.r, max(v.f0.g, v.f0.b));
    float diff_floor = mix(0.18, 0.02, smoothstep(0.75, 0.92, f0_peak) * smoothstep(0.14, 0.06, v.roughness));
    return clamp(vec3(1.0) - f, vec3(diff_floor), vec3(1.0));
}

bool pt_mirror(PtVertex v)
{
    return v.roughness == 0.0;
}

// Karis split-sum environment specular BRDF albedo (matches DLSS RR specular albedo guide
// and hemispherical GGX integral for ultra-rough matte specular folding).
vec3 wf_spec_env_albedo(vec3 f0, vec3 f90, float roughness, float nv)
{
    if (all(equal(max(f0, f90), vec3(0.0))))
        return vec3(0.0);
    vec4 r = roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a + r.zw;
    return clamp(f0 * ab.x + f90 * ab.y, 0.0, 1.0);
}

// Wave 69: Rough-specular fold into GI via Karis analytical GGX split-sum (wf_spec_env_albedo).
// At r >= 0.50, trace.comp already resolves specular rays from isotropic diffuse SHaRC, so
// folding r >= 0.55 dielectrics and r >= 0.72 metals gives cleaner noise-free specular while
// eliminating separate GGX rays, SPEC_RES traffic, and half_vis rays on ~35-55% of pixels.
// Never folds on first-person weapons, pure mirrors, or crisp glossy surfaces.
bool wf_is_rough_spec_fold(PtVertex v, bool glossy_surface, bool pure_mirror, bool first_person)
{
    if ((own.seed.w & WF_FLAG_ROUGH_SPEC_FOLD) == 0u || first_person || !glossy_surface || pure_mirror)
        return false;
    float f0_max = max(v.f0.r, max(v.f0.g, v.f0.b));
    return (v.roughness >= 0.55 && f0_max <= 0.15) || v.roughness >= 0.72;
}

#ifdef LT2_MATERIAL_GLSL
#include "lt2_pt_material.glsl"

// Two-sided alpha-tested shader_model surfaces (Halo foliage/leaves: tree_leafy_leaves,
// tree_leafydense_leaves, ferns) use thin-walled subsurface translucency (~0.35).
bool wf_is_foliage_material(uint material)
{
    if (material >= LT2_MATERIALS_MOST)
        return false;
    uint at = HIT_MATERIALS + (material << 4);
    return table.words[at + 1u] == 4u && (table.words[at + 2u] & 3u) == 3u;
}

// Decode primary camera surface vertex from already-fetched INPUTS + GUIDES words
// (zero duplicate G-buffer texture fetches on glossy/curated/model pixels).
bool wf_primary_vertex_from_words(ivec2 pixel, uvec4 words, uvec4 guide, bool need_vis, out PtVertex v)
{
    bool present = (words.y & LT2_INPUT_PRESENT) != 0u &&
        all(greaterThanEqual(pixel, pass.corners.xy)) &&
        all(lessThan(pixel, pass.corners.zw));
    if (!present)
        return false;
    v.face = lt2_unfold(unpackSnorm2x16(words.x));
    v.n = lt2_unfold(unpackSnorm2x16(guide.x));
    if (dot(v.n, v.n) < 0.5 || dot(v.n, v.face) < 0.0)
        v.n = v.face;
    v.owner = words.w;
    float depth = uintBitsToFloat(words.z);
    vec3 ray_dir = lt2_pixel_ray(pixel, v.owner);
    v.p = pass.camera[0].xyz + ray_dir * depth;
    v.v = -ray_dir;
    bool two_sided = (words.y & LT2_INPUT_CARDS) != 0u;
    float fv = dot(v.face, v.v);
    if (fv < 0.0)
        v.face = two_sided ? -v.face : normalize(v.face + v.v * (0.02 - fv));
    float nv = dot(v.n, v.v);
    if (nv <= 0.0)
        v.n = normalize(v.n + v.v * (0.02 - nv));
    if (dot(v.n, v.face) <= 0.0)
        v.n = v.face;
    uint key = guide.z & 0x3fffu;
    bool has_key = (guide.z & 0x8000u) != 0u && key != 0u;
    uint material;
    if (need_vis || !has_key)
    {
        Lt2Vis vis = lt2_vis_read(pixel);
        v.instance = vis.kind != LT2_VIS_KIND_NONE ? vis.instance : 0xffffffffu;
        v.triangle = vis.kind == LT2_VIS_KIND_STRUCTURE ? vis.triangle : LT2_BAKE_NO_TRIANGLE;
        material = has_key ? (key - 1u) : lt2_surface_material(guide.z, vis);
    }
    else
    {
        v.instance = 0xffffffffu;
        v.triangle = LT2_BAKE_NO_TRIANGLE;
        material = key - 1u;
    }
    // Wave 30: Environment BSP fast-path — material_draw.frag sets guide.y bit 30 exclusively
    // on environment shaders (never EVAL_CLASS_MODEL, never foliage, never model cube maps).
    // Collapses 6 SSBO buffer lookups (HIT_EVALS, HIT_MATERIALS, OWN_REFLECT+1, 3x MATERIALS)
    // down to 1 single L1-cached uint load from LT2_MATERIALS_BUFFER.
    if (has_key && (guide.y & (1u << 30u)) != 0u)
    {
        uint mat_base = material * LT2_MATERIALS_WORDS;
        uint mat_set = material < LT2_MATERIALS_MOST ? lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_base] : 0u;
        float r_raw = float((guide.z >> 16u) & 255u) * (1.0 / 255.0);
        if (mat_set == 0u)
        {
            v.roughness = r_raw;
            if ((guide.z & 0xFF000000u) == 0u)
            {
                v.f0 = vec3(0.0);
                v.f90 = vec3(0.0);
            }
            else
            {
                v.f0 = clamp(lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, pixel).rgb, 0.0, 1.0);
                if ((guide.y & (1u << 31u)) != 0u)
                {
                    vec3 gamma = vec3(uvec3(guide.y, guide.y >> 10u, guide.y >> 20u) & 1023u) * (1.0 / 1023.0);
                    v.f90 = gamma * gamma;
                }
                else
                    v.f90 = vec3(0.0);
            }
        }
        else
        {
            float reflectance = (mat_set & (1u << LT2_MATERIAL_REFLECTANCE)) != 0u
                ? uintBitsToFloat(lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_base + 1u + LT2_MATERIAL_REFLECTANCE])
                : -1.0;
            vec3 spec_rgb = (guide.z & 0xFF000000u) == 0u
                ? vec3(0.0) : lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, pixel).rgb;
            vec3 gamma = vec3(uvec3(guide.y, guide.y >> 10u, guide.y >> 20u) & 1023u) * (1.0 / 1023.0);
            vec3 env_mask = gamma * gamma;
            vec3 grazing = (guide.y & (1u << 31u)) != 0u ? env_mask : vec3(0.0);
            lt2_pt_reflectance(reflectance, spec_rgb, grazing, env_mask, -1.0, v.f0, v.f90);
            float curated_r = (mat_set & (1u << LT2_MATERIAL_ROUGHNESS)) != 0u
                ? uintBitsToFloat(lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_base + 1u + LT2_MATERIAL_ROUGHNESS])
                : -1.0;
            v.roughness = clamp(curated_r >= 0.0 ? pt_finish(mat_set, curated_r, env_mask.r) : r_raw, 0.0, 1.0);
            if ((mat_set & LT2_MATERIAL_SPECULAR_TINT_BIT) != 0u)
            {
                vec3 curated_tint = vec3(float((mat_set >> 10u) & 127u), float((mat_set >> 17u) & 127u),
                    float((mat_set >> 24u) & 127u)) * (1.0 / 127.0);
                float m_f0 = max(max(v.f0.r, max(v.f0.g, v.f0.b)), max(reflectance, 0.90));
                v.f0 = clamp(curated_tint * m_f0, vec3(0.0), vec3(1.0));
                v.f90 = mix(vec3(1.0), curated_tint, 0.30);
            }
        }
        v.foliage = false;
    }
    else
    {
        vec4 spec_tex = lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, pixel);
        lt2_pt_guide_reflectance(material, guide, spec_tex, v.f0, v.f90);
        v.roughness = pt_roughness(material, float((guide.z >> 16) & 255u) / 255.0, (guide.z & 0xc000u) == 0xc000u, pt_guide_coverage(guide));
        pt_cube_tint(material, v.f0, v.f90);
        // Curated physical conductor specular tint (materials.toml specular_tint, e.g. Master Chief gold visor).
        vec3 curated_tint;
        if (lt2_material_specular_tint(material, curated_tint))
        {
            float m_f0 = max(max(v.f0.r, max(v.f0.g, v.f0.b)), max(lt2_material_reflectance(material), 0.90));
            v.f0 = clamp(curated_tint * m_f0, vec3(0.0), vec3(1.0));
            v.f90 = mix(vec3(1.0), curated_tint, 0.30);
        }
        // True metallic-roughness PBR for multi-material Xbox models (e.g. Master Chief's gold visor
        // inside cyborg armor): when multipurpose reflection mask is high (> 0.80) and tag specular tint
        // is neutral, tint conductor F0 with the base diffuse map's hue (F0 = mix(0.04, albedo, metallic)).
        if (has_key && spec_tex.a > 0.80)
        {
            float f0_mx = max(v.f0.r, max(v.f0.g, v.f0.b));
            float f0_mn = min(v.f0.r, min(v.f0.g, v.f0.b));
            float f0_sat = f0_mx > 1.0e-4 ? (f0_mx - f0_mn) / f0_mx : 0.0;
            if (f0_sat < 0.20)
            {
                vec3 base_albedo = lt2_fetch(LT2_IMAGE_FULL_DIFFUSE_ALBEDO, pixel).rgb;
                float a_mx = max(base_albedo.r, max(base_albedo.g, base_albedo.b));
                float a_mn = min(base_albedo.r, min(base_albedo.g, base_albedo.b));
                float a_sat = a_mx > 1.0e-4 ? (a_mx - a_mn) / a_mx : 0.0;
                if (a_sat > 0.12)
                {
                    float w_metal = smoothstep(0.80, 0.92, spec_tex.a) * smoothstep(0.12, 0.35, a_sat) *
                        (1.0 - smoothstep(0.08, 0.20, f0_sat));
                    vec3 hue = base_albedo / a_mx;
                    float f0_mag = max(f0_mx, mix(f0_mx, 0.86, smoothstep(0.14, 0.06, v.roughness) * w_metal));
                    v.f0 = mix(v.f0, hue * f0_mag, w_metal);
                    v.f90 = mix(v.f90, mix(vec3(1.0), hue, 0.35), w_metal);
                }
            }
        }
        v.foliage = wf_is_foliage_material(material);
    }
    // Hardware-derivative Toksvig / Kaplanyan-Hill specular AA computed in material_draw.frag
    // via 1-cycle dFdxFine/dFdyFine quad shuffles and packed into words.y[16..23] (bit 31 marker).
    // Replaces 8 neighbor G-buffer texture fetches (128 B/px) with zero memory bandwidth.
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness >= 0.015 && v.roughness < 0.72 &&
        (words.y & 0x80000000u) != 0u)
    {
        float add_a2 = float((words.y >> 16u) & 255u) * (0.36 / 255.0);
        if (add_a2 > 0.0005)
        {
            float r2 = v.roughness * v.roughness;
            float cap = lt2_first_person(v.owner) ? 0.06 : 0.36;
            v.roughness = pow(clamp(r2 * r2 + min(add_a2, cap), 0.0, 1.0), 0.25);
        }
    }
    if (pass.weather_params.x > 0.5 && pass.weather_params.x < 1.5 && pass.weather_params.z > 0.0)
    {
        lt2_weather_apply_surface(v.p, v.face, v.owner, v.n, v.roughness, v.f0, v.f90);
        if (dot(v.n, v.v) <= 0.0)
            v.n = v.face;
    }
    v.diffuse = vec3(1.0);
    v.cone = vec2(max(depth * 2.0 / max(float(pass.size.y), 1.0), 1.0e-4), 0.0);
    return true;
}

bool wf_primary_vertex_ex(ivec2 pixel, bool need_vis, out PtVertex v, out uvec4 words, out uvec4 guide)
{
    words = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel);
    guide = lt2_fetch_uint(LT2_IMAGE_GUIDES, pixel);
    return wf_primary_vertex_from_words(pixel, words, guide, need_vis, v);
}

// Wave 58B: Fast-pack DI_SURF for ANY authored world BSP partner pixel (matte, glossy, or
// curated materials.toml!) with ZERO lt2_pixel_ray(), ZERO normalize(), ZERO WF_IMG_PT_MAT
// write (no pass ever reads PT_MAT for off-parity world BSP pixels), and skips SPECULAR_ALBEDO
// whenever matte or curated reflectance/tint already determines glossiness.
uvec4 wf_pack_world_bsp_partner_surf(ivec2 partner, uvec4 w_off, uvec4 g_off, uint mat_off)
{
    uint mat_base = mat_off * LT2_MATERIALS_WORDS;
    uint mat_set = mat_off < LT2_MATERIALS_MOST ? lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_base] : 0u;
    float r_raw = float((g_off.z >> 16u) & 255u) * (1.0 / 255.0);
    float rough = r_raw;
    bool glossy_s = false, mirror_s = false;
    float f0_peak = 0.0;
    if (mat_set == 0u)
    {
        uint peak_u8 = g_off.z >> 24u;
        if (peak_u8 != 0u)
        {
            // g_off.z[24..31] already encodes share_byte(sqrt(max(f0))) from material_draw.frag!
            // Skip SPECULAR_ALBEDO fetch for all non-mirror pixels (99.9% of glossy BSP).
            glossy_s = true;
            float s_pk = float(peak_u8) * (1.0 / 255.0);
            f0_peak = s_pk * s_pk;
            if (peak_u8 == 255u)
            {
                vec3 f0 = clamp(lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, partner).rgb, 0.0, 1.0);
                vec3 f90 = vec3(0.0);
                if ((g_off.y & (1u << 31u)) != 0u)
                {
                    vec3 gamma = vec3(uvec3(g_off.y, g_off.y >> 10u, g_off.y >> 20u) & 1023u) * (1.0 / 1023.0);
                    f90 = gamma * gamma;
                }
                mirror_s = all(equal(min(f0, f90), vec3(1.0)));
            }
        }
    }
    else
    {
        vec3 f0 = vec3(0.0), f90 = vec3(0.0);
        float reflectance = (mat_set & (1u << LT2_MATERIAL_REFLECTANCE)) != 0u
            ? uintBitsToFloat(lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_base + 1u + LT2_MATERIAL_REFLECTANCE])
            : -1.0;
        vec3 spec_rgb = (g_off.z & 0xFF000000u) == 0u
            ? vec3(0.0) : lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, partner).rgb;
        vec3 gamma = vec3(uvec3(g_off.y, g_off.y >> 10u, g_off.y >> 20u) & 1023u) * (1.0 / 1023.0);
        vec3 env_mask = gamma * gamma;
        vec3 grazing = (g_off.y & (1u << 31u)) != 0u ? env_mask : vec3(0.0);
        lt2_pt_reflectance(reflectance, spec_rgb, grazing, env_mask, -1.0, f0, f90);
        float curated_r = (mat_set & (1u << LT2_MATERIAL_ROUGHNESS)) != 0u
            ? uintBitsToFloat(lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_base + 1u + LT2_MATERIAL_ROUGHNESS])
            : -1.0;
        rough = clamp(curated_r >= 0.0 ? pt_finish(mat_set, curated_r, env_mask.r) : r_raw, 0.0, 1.0);
        if ((mat_set & LT2_MATERIAL_SPECULAR_TINT_BIT) != 0u)
        {
            vec3 curated_tint = vec3(float((mat_set >> 10u) & 127u), float((mat_set >> 17u) & 127u),
                float((mat_set >> 24u) & 127u)) * (1.0 / 127.0);
            float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(reflectance, 0.90));
            f0 = clamp(curated_tint * m_f0, vec3(0.0), vec3(1.0));
            f90 = mix(vec3(1.0), curated_tint, 0.30);
        }
        glossy_s = any(greaterThan(max(f0, f90), vec3(0.0)));
        mirror_s = glossy_s && all(equal(min(f0, f90), vec3(1.0)));
        f0_peak = max(f0.r, max(f0.g, f0.b));
    }
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && rough >= 0.015 && rough < 0.72 &&
        (w_off.y & 0x80000000u) != 0u)
    {
        float add_a2 = float((w_off.y >> 16u) & 255u) * (0.36 / 255.0);
        if (add_a2 > 0.0005)
        {
            float r2 = rough * rough;
            rough = pow(clamp(r2 * r2 + min(add_a2, 0.36), 0.0, 1.0), 0.25);
        }
    }
    bool rough_fold = glossy_s && !mirror_s && ((own.seed.w & WF_FLAG_ROUGH_SPEC_FOLD) != 0u) &&
        ((own.seed.w & WF_FLAG_PLAYABLE) != 0u) && rough >= 0.65 && f0_peak < 0.25;
    bool spec_el = glossy_s && !mirror_s && !rough_fold && rough >= 0.045;
    uint mat_tag = ((g_off.z ^ (g_off.z >> 7u)) & 0x1Fu) |
        (glossy_s ? 0x20u : 0u) | (spec_el ? 0x40u : 0u);
    uint rough8 = uint(clamp(round(rough * 255.0), 0.0, 255.0));
    uint two_sided = (w_off.y & LT2_INPUT_CARDS) != 0u ? 0x8000u : 0u;
    uint b16 = packSnorm4x8(vec4(unpackSnorm2x16(g_off.x), 0.0, 0.0)) & 0xFFFFu;
    return uvec4(w_off.x, mat_tag | (rough8 << 7u) | two_sided | (b16 << 16u), w_off.z, 0u);
}

bool wf_primary_vertex(ivec2 pixel, out PtVertex v, out uvec4 words, out uvec4 guide)
{
    return wf_primary_vertex_ex(pixel, true, v, words, guide);
}
#endif

vec2 wf_oct_encode(vec3 n)
{
    vec2 p = n.xy / max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-12);
    if (n.z < 0.0)
        p = (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return p;
}

uint wf_pack_bump16(vec3 n)
{
    return packSnorm4x8(vec4(wf_oct_encode(n), 0.0, 0.0)) & 0xFFFFu;
}

vec3 wf_unpack_bump16(uint b16)
{
    return lt2_unfold(unpackSnorm4x8(b16).xy);
}

// ---------- RGB9E5 shared-exponent HDR radiance packing (exact EXT_texture_shared_exponent)
// 32 bits: bits 0..8 = R mantissa (9b), 9..17 = G (9b), 18..26 = B (9b), 27..31 = shared biased exp (5b, bias 15).
// Range [0, 65408.0], exact 0.0 and 1.0 round-trip, zero NaN/Inf propagation, SFU-free bit exponent extraction.
uint wf_pack_rgb9e5(vec3 c)
{
    if (any(isnan(c)) || any(isinf(c)))
        return 0u;
    vec3 v = clamp(c, vec3(0.0), vec3(65408.0));
    float max_c = max(v.r, max(v.g, v.b));
    if (!(max_c > 0.0))
        return 0u;
    int exp_shared = max(-16, int(floatBitsToUint(max_c) >> 23u) - 127) + 16;
    float inv_denom = uintBitsToFloat(uint(151 - exp_shared) << 23u);
    int max_m = int(floor(max_c * inv_denom + 0.5));
    if (max_m >= 512)
    {
        exp_shared += 1;
        inv_denom *= 0.5;
    }
    uvec3 m = min(uvec3(floor(v * inv_denom + 0.5)), uvec3(511u));
    return m.r | (m.g << 9u) | (m.b << 18u) | (uint(exp_shared) << 27u);
}

vec3 wf_unpack_rgb9e5(uint p)
{
    uint e = p >> 27u;
    float scale = uintBitsToFloat((e + 103u) << 23u);
    return vec3(float(p & 0x1FFu), float((p >> 9u) & 0x1FFu), float((p >> 18u) & 0x1FFu)) * scale;
}

// ---------- Compact ReSTIR GI & Glossy sample & reservoir packing (24 B/px: 16 B POS + 8 B RAD)
// POS (RGBA32_UINT):
//   xyz: floatBitsToUint(x_s_or_dir) (full FP32 precision)
//   w:   bits  0..1  = kind (0 = invalid, 1 = surface hit, 2 = distant sky dir)
//        bit   2     = eligible (0 or 1)
//        bits  3..7  = M (0..31)
//        bits  8..15 = glossy normal residual or GI carry, age and change
//        bits 16..31 = wf_pack_bump16(n_s) (8+8 snorm octahedral normal)
// GI RAD (RG32_UINT for both the initial sample and temporal history):
//   x: wf_pack_rgb9e5(L_o) (shared-exponent HDR RGB9E5)
//   y: floatBitsToUint(W) (full FP32 weight, zero for initial samples)
// Directional glossy RAD keeps the two components separate. Initially both
// are incident RGB9E5. History stores W * L_diffuse and the already shaded
// local reflection. Only the first component can be reconnected.
#define WF_RES_KIND_NONE    0u
#define WF_RES_KIND_SURFACE 1u
#define WF_RES_KIND_SKY     2u
#define WF_RES_ELIGIBLE_BIT 4u
// Mark reprojected winners for visibility validation. Glossy M fits
// in four bits. GI needs five, but has no normal residual.
#define WF_GI_CARRIED 256u
#define WF_SPEC_CARRIED 128u

uvec4 wf_res_pack_pos(vec4 pos, vec3 n_s, uint M, float roughness, bool eligible)
{
    uint kind = (pos.w > 0.0) ? WF_RES_KIND_SURFACE : ((pos.w < 0.0) ? WF_RES_KIND_SKY : WF_RES_KIND_NONE);
    uvec3 xyz = uvec3(0u);
    if (kind != WF_RES_KIND_NONE)
    {
        if (any(isnan(pos.xyz)) || any(isinf(pos.xyz)))
            kind = WF_RES_KIND_NONE;
        else
            xyz = floatBitsToUint(pos.xyz);
    }
    uint r8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint meta = kind
        | (eligible ? WF_RES_ELIGIBLE_BIT : 0u)
        | (min(M, 31u) << 3u)
        | (r8 << 8u)
        | (wf_pack_bump16(n_s) << 16u);
    return uvec4(xyz, meta);
}

void wf_res_unpack_pos(uvec4 raw, out vec4 pos, out vec3 n_s, out uint M, out float roughness, out bool eligible)
{
    uint meta = raw.w;
    uint kind = meta & 3u;
    float w = (kind == WF_RES_KIND_SURFACE) ? 1.0 : ((kind == WF_RES_KIND_SKY) ? -1.0 : 0.0);
    pos = vec4(uintBitsToFloat(raw.xyz), w);
    eligible = (meta & WF_RES_ELIGIBLE_BIT) != 0u;
    M = (meta >> 3u) & 31u;
    roughness = float((meta >> 8u) & 0xFFu) * (1.0 / 255.0);
    n_s = wf_unpack_bump16(meta >> 16u);
}

uvec4 wf_res_pack_rad(vec3 L_o, float W)
{
    float w_clean = (isnan(W) || isinf(W) || !(W > 0.0)) ? 0.0 : W;
    return uvec4(wf_pack_rgb9e5(L_o), floatBitsToUint(w_clean), 0u, 0u);
}

void wf_res_unpack_rad(uvec2 raw, out vec3 L_o, out float W)
{
    L_o = wf_unpack_rgb9e5(raw.x);
    W = uintBitsToFloat(raw.y);
    if (isnan(W) || isinf(W) || !(W > 0.0))
        W = 0.0;
}

vec3 wf_gi_clamp_radiance(vec3 L_o, float max_lum)
{
    if (any(isnan(L_o)) || any(isinf(L_o)))
        return vec3(0.0);
    L_o = max(L_o, vec3(0.0));
    float lum = wf_luminance(L_o);
    if (lum > max_lum)
        L_o *= max_lum / lum;
    return L_o;
}

uint wf_pack_weighted_radiance(vec3 L, float W)
{
    vec3 weighted = L * W;
    float peak = max(weighted.r, max(weighted.g, weighted.b));
    if (!(peak > 0.0) || isinf(peak) || any(isnan(weighted)))
        return 0u;
    uint exponent = floatBitsToUint(peak) >> 23u;
    if (exponent == 0u)
        return 0u;
    vec3 normalized = weighted / uintBitsToFloat(exponent << 23u);
    uvec3 rgb = uvec3(round(normalized * 128.0));
    if (any(greaterThanEqual(rgb, uvec3(256u))) && exponent < 254u)
    {
        ++exponent;
        rgb = uvec3(round(normalized * 64.0));
    }
    rgb = min(rgb, uvec3(255u));
    return rgb.r | (rgb.g << 8u) | (rgb.b << 16u) | (exponent << 24u);
}

void wf_unpack_weighted_radiance(uint raw, out vec3 L, out float W)
{
    L = vec3(uvec3(raw, raw >> 8u, raw >> 16u) & 255u) * (1.0 / 128.0);
    W = uintBitsToFloat((raw >> 24u) << 23u);
}

// Single-image 16 B/px ReSTIR GI reservoir (RGBA32_UINT, eliminates separate gi_res_rad image):
//   x: packHalf2x16(rel.xy) where rel = (kind == SKY) ? dir : (x_s - origin_p)
//   y: packHalf2x16(vec2(rel.z, 0.0))
//   z: wf_pack_weighted_radiance(L_o, W) (scale-invariant L*W with full FP32 exponent)
//   w: meta (kind:2, eligible:1, M:5, carry/confidence:8, n_s:16)
uvec4 wf_gi_pack(vec3 origin_p, vec4 pos, vec3 n_s, uint M, bool eligible, vec3 L_o, float W)
{
    uint kind = (pos.w > 0.0) ? WF_RES_KIND_SURFACE : ((pos.w < 0.0) ? WF_RES_KIND_SKY : WF_RES_KIND_NONE);
    uint xy = 0u, z0 = 0u, rad_w = 0u;
    if (kind != WF_RES_KIND_NONE)
    {
        vec3 rel = (kind == WF_RES_KIND_SURFACE) ? (pos.xyz - origin_p) : pos.xyz;
        if (any(isnan(rel)) || any(isinf(rel)))
            kind = WF_RES_KIND_NONE;
        else
        {
            rel = clamp(rel, vec3(-65504.0), vec3(65504.0));
            xy = packHalf2x16(rel.xy);
            z0 = packHalf2x16(vec2(rel.z, 0.0));
            rad_w = wf_pack_weighted_radiance(L_o, W);
        }
    }
    uint meta = kind
        | (eligible ? WF_RES_ELIGIBLE_BIT : 0u)
        | (min(M, 31u) << 3u)
        | (wf_pack_bump16(n_s) << 16u);
    return uvec4(xy, z0, rad_w, meta);
}

void wf_gi_unpack(uvec4 raw, vec3 origin_p, out vec4 pos, out vec3 n_s, out uint M, out bool eligible,
    out vec3 L_o, out float W)
{
    uint meta = raw.w;
    uint kind = meta & 3u;
    float w = (kind == WF_RES_KIND_SURFACE) ? 1.0 : ((kind == WF_RES_KIND_SKY) ? -1.0 : 0.0);
    vec3 rel = vec3(unpackHalf2x16(raw.x), unpackHalf2x16(raw.y).x);
    pos = vec4((kind == WF_RES_KIND_SURFACE) ? (origin_p + rel) : rel, w);
    eligible = (meta & WF_RES_ELIGIBLE_BIT) != 0u;
    M = (meta >> 3u) & 31u;
    n_s = wf_unpack_bump16(meta >> 16u);
    wf_unpack_weighted_radiance(raw.z, L_o, W);
}

void wf_gi_store_init(ivec2 pixel, vec3 rel_or_dir, float signed_t, vec3 L_o, vec3 n_s)
{
    float cap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 6.0 : 24.0;
    vec3 c = wf_gi_clamp_radiance(L_o, cap);
    imageStore(lt2_uint_out[WF_IMG_GI_INIT_POS], wf_res_coord(pixel),
        wf_gi_pack(vec3(0.0), vec4(rel_or_dir, signed_t), n_s, 1u, true, c, 1.0));
}

vec3 wf_prev_pixel_ray(ivec2 prev, uint owner)
{
    vec2 low = vec2(pass.previous_corners.xy), sz = vec2(pass.previous_corners.zw) - low;
    vec2 screen = (vec2(prev) + 0.5 - low) * 2.0 / sz - 1.0;
    float t = lt2_first_person(owner) && pass.previous[2].w > 0.0 ? pass.previous[2].w : 1.0;
    return normalize(camera_ray(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz, screen, t));
}

// Target function p_hat(x_v, n_v, r) = luminance(L_o) * max(dot(n_v, wi), 0), rejecting backfaces.
float wf_gi_target(vec3 x_v, vec3 n_v, vec3 face_v, vec4 pos, vec3 n_s, vec3 L_o, out vec3 wi)
{
    wi = vec3(0.0);
    if (pos.w == 0.0)
        return 0.0;
    if (pos.w < 0.0)
    {
        float l2 = dot(pos.xyz, pos.xyz);
        if (!(l2 > 1.0e-8))
            return 0.0;
        wi = pos.xyz * inversesqrt(l2);
    }
    else
    {
        vec3 to = pos.xyz - x_v;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-6))
            return 0.0;
        wi = to * inversesqrt(d2);
        if (!(dot(n_s, -wi) > 1.0e-3))
            return 0.0;
    }
    if (dot(face_v, wi) <= 0.0)
        return 0.0;
    float cos_v = dot(n_v, wi);
    if (!(cos_v > 0.0))
        return 0.0;
    return wf_luminance(L_o) * cos_v;
}

// Ouyang et al. 2021 Eq. 11 shift Jacobian |d omega_dst / d omega_src| for shifting
// sample (pos, n_s) from shading point x_src to x_dst:
//   J_{src -> dst} = (cos_phi_dst / cos_phi_src) * (d_src^2 / d_dst^2)
// Forward and reverse MIS must use reciprocal densities. Reject an
// ill-conditioned pair in both directions instead of clipping either ratio.
float wf_reconnect_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s, float limit)
{
    if (pos.w == 0.0)
        return 0.0;
    if (pos.w < 0.0)
        return 1.0;
    vec3 to_src = pos.xyz - x_src;
    vec3 to_dst = pos.xyz - x_dst;
    float d_src2 = dot(to_src, to_src);
    float d_dst2 = dot(to_dst, to_dst);
    // Reject ultra-close floor-to-wall crease hits (min(d_src, d_dst) < 0.04) symmetrically.
    if (!(d_src2 >= 1.6e-3) || !(d_dst2 >= 1.6e-3))
        return 0.0;
    float cos_src = dot(n_s, -to_src * inversesqrt(d_src2));
    float cos_dst = dot(n_s, -to_dst * inversesqrt(d_dst2));
    if (!(cos_src > 1.0e-3) || !(cos_dst > 1.0e-3))
        return 0.0;
    float a = cos_dst * d_src2;
    float b = cos_src * d_dst2;
    return max(a, b) <= limit * min(a, b) ? a / b : 0.0;
}

float wf_gi_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s)
{
    return wf_reconnect_jacobian(x_src, x_dst, pos, n_s, 4.0);
}

// ---------- ReSTIR Glossy sample store + exact GGX target/VNDF/Jacobian helpers
void wf_spec_unpack_history(uvec2 raw, out vec3 L, out float W)
{
#if WF_DIRECTIONAL
    wf_unpack_weighted_radiance(raw.x, L, W);
#else
    wf_res_unpack_rad(raw, L, W);
#endif
}

// Share the existing incident-radiance limit between the two lobes. Their
// sum at the sampled view must equal the original unsplit estimate.
void wf_spec_split(vec3 total, vec3 diffuse, float cap, out vec3 reusable, out vec3 local)
{
    float lum = wf_luminance(total);
    float scale = lum > cap ? cap / lum : 1.0;
    reusable = min(total, diffuse) * scale;
    local = total * scale - reusable;
}

void wf_spec_store_init(ivec2 pixel, vec3 x_s_or_dir, float signed_t, vec3 L_o, vec3 n_s)
{
    float cap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 8.0 : 32.0;
    vec3 c = wf_gi_clamp_radiance(L_o, cap);
    ivec2 rc = wf_res_coord(pixel);
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc,
        wf_res_pack_pos(vec4(x_s_or_dir, signed_t), n_s, 1u, 0.0, true));
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc, uvec4(wf_pack_rgb9e5(c), 0u, 0u, 0u));
}

// Pi-scaled GGX VNDF source PDF matching pt_specular()'s E/pi convention:
//   p_vndf_pi(v, wi) = pi * D(h) * G1(v) / (4 * nv) = alpha^2 / (2 * den^2 * (nv + sv))
// Uses the same max(v.roughness, 0.10) floor as di_shade.comp's spec_eligible VNDF draw,
// wf_spec_target(), and lt2_pt_wf_reuse.comp's final shading so low-roughness GGX peaks
// never mismatch or explode.
float wf_spec_vndf_pdf_pi(PtVertex v, vec3 wi)
{
    float nv = max(dot(v.n, v.v), 0.0);
    float nl = max(dot(v.n, wi), 0.0);
    if (nv <= 1.0e-5 || nl <= 1.0e-5)
        return 0.0;
    vec3 h_sum = v.v + wi;
    float hl2 = dot(h_sum, h_sum);
    if (!(hl2 > 1.0e-12))
        return 0.0;
    vec3 h = h_sum * inversesqrt(hl2);
    float nh = max(dot(v.n, h), 0.0);
    float r_eff = max(v.roughness, 0.10);
    float alpha = max(r_eff * r_eff, 0.001);
    float alpha2 = alpha * alpha;
    float den = (1.0 - nh * nh) + nh * nh * alpha2;
    float sv = pt_smith(nv, alpha2);
    return alpha2 / max(2.0 * den * den * (nv + sv), 1.0e-14);
}

// Both parts of a fresh glossy sample use this receiver response and
// the same VNDF proposal, even if only one part carries light.
vec3 wf_spec_response(PtVertex v, vec4 pos, vec3 n_s, out vec3 wi)
{
    wi = vec3(0.0);
    if (pos.w == 0.0)
        return vec3(0.0);
    if (pos.w < 0.0)
    {
        float l2 = dot(pos.xyz, pos.xyz);
        if (!(l2 > 1.0e-8))
            return vec3(0.0);
        wi = pos.xyz * inversesqrt(l2);
    }
    else
    {
        vec3 to = pos.xyz - v.p;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-6))
            return vec3(0.0);
        wi = to * inversesqrt(d2);
        if (!(dot(n_s, -wi) > 1.0e-3))
            return vec3(0.0);
    }
    if (dot(v.face, wi) <= 0.0)
        return vec3(0.0);
    float cos_v = dot(v.n, wi);
    if (!(cos_v > 0.0))
        return vec3(0.0);
    PtVertex vs = v;
    vs.roughness = max(v.roughness, 0.10);
    return pt_specular(vs, wi) * cos_v;
}

float wf_spec_target(PtVertex v, vec4 pos, vec3 n_s, vec3 L_o, out vec3 wi)
{
    return wf_luminance(L_o * wf_spec_response(v, pos, n_s, wi));
}

float wf_spec_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s)
{
    return wf_reconnect_jacobian(x_src, x_dst, pos, n_s, 2.5);
}

// ---------- WF_IMG_DI_SURF packing & validation
// Surface texel layout (RGBA32_UINT) — channel-aligned with prepass.inputs (.x/.z/.w identical!):
//   x: words.x (geometric face normal, snorm16x2 octahedral)
//   y: bits  0..4  = 5-bit material key tag ((guide.z ^ (guide.z >> 7)) & 0x1F)
//      bit   5     = WF_SURF_FLAG_HAS_MAT (0x20: owner != 0 || glossy || foliage -> WF_IMG_PT_MAT valid)
//      bit   6     = ReSTIR Glossy surface eligibility (guarantees matte pixels never match glossy history)
//      bits  7..14 = 8-bit Toksvig-AA'd + weather roughness (0..255, preserves exact 0.0 mirror)
//      bit  15     = two_sided ((words.y & LT2_INPUT_CARDS) != 0)
//      bits 16..31 = wf_pack_bump16(v.n) (8+8 snorm octahedral bump/rippled normal)
//   z: words.z (linear depth floatBits; 0u = sky/not present)
//   w: words.w (owner; 0u = BSP, 65535u = first-person weapon)
#define WF_SURF_FLAG_HAS_MAT 0x20u

uvec4 wf_surf_pack(uvec4 words, uvec4 guide, PtVertex v)
{
    bool glossy_s = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    bool mirror_s = glossy_s && all(equal(min(v.f0, v.f90), vec3(1.0)));
    bool spec_el = glossy_s && !mirror_s &&
        !wf_is_rough_spec_fold(v, glossy_s, mirror_s, lt2_first_person(v.owner)) && v.roughness >= 0.045;
    bool has_mat = (v.owner != 0u) || glossy_s || v.foliage;
    uint mat_tag = ((guide.z ^ (guide.z >> 7u)) & 0x1Fu) |
        (has_mat ? WF_SURF_FLAG_HAS_MAT : 0u) | (spec_el ? 0x40u : 0u);
    uint rough8 = uint(clamp(round(v.roughness * 255.0), 0.0, 255.0));
    uint two_sided = (words.y & LT2_INPUT_CARDS) != 0u ? 0x8000u : 0u;
    return uvec4(words.x,
        mat_tag | (rough8 << 7u) | two_sided | (wf_pack_bump16(v.n) << 16u),
        words.z, words.w);
}

float wf_surf_roughness(uvec4 surf)
{
    return float((surf.y >> 7u) & 0xFFu) * (1.0 / 255.0);
}

// The surface already stores roughness. In glossy history use that duplicate
// byte for two four-bit residuals around the surface's oct8 shading normal.
// At roughness 0.1 the oct8 error can be as wide as the GGX lobe itself,
// changing the source target by orders of magnitude during pairwise MIS.
uvec4 wf_spec_pack_pos(vec4 pos, vec3 ns, uint M, uvec4 surf, vec3 n)
{
    vec2 base = unpackSnorm4x8(surf.y >> 16u).xy;
    vec2 error = (wf_oct_encode(n) - base) * 127.0;
    uvec2 fine = uvec2(clamp(floor(error * 16.0 + 8.5), 0.0, 15.0));
    uvec4 raw = wf_res_pack_pos(pos, ns, M, 0.0, true);
    raw.w |= (fine.x << 8u) | (fine.y << 12u);
    return raw;
}

void wf_spec_unpack_pos(uvec4 raw, out vec4 pos, out vec3 ns, out uint M, out bool eligible)
{
    float unused;
    raw.w &= ~WF_SPEC_CARRIED;
    wf_res_unpack_pos(raw, pos, ns, M, unused, eligible);
}

vec3 wf_spec_source_normal(uvec4 surf, uint meta)
{
    vec2 base = unpackSnorm4x8(surf.y >> 16u).xy;
    vec2 fine = vec2(uvec2(meta >> 8u, meta >> 12u) & 15u);
    return lt2_unfold(clamp(base + (fine - 8.0) / (16.0 * 127.0), -1.0, 1.0));
}

// A frame without a fresh glossy draw has no competing proposal to bound
// the reconnection weight. Only carry a path between overlapping lobes.
bool wf_spec_overlap(PtVertex v, vec3 source_n, vec3 source_v, float source_r)
{
    float r = max(min(v.roughness, source_r), 0.10);
    vec3 shift = reflect(-v.v, v.n) - reflect(-source_v, source_n);
    // Roughness-scaled lobe overlap + bump-shift floor absorbs oct8 quantization
    // and 2-px half-res camera motion across bumped metal (r=0.14..0.28).
    float tol = 4.0 * r * r * r * r + 2.5 * r * r + 0.18;
    return dot(shift, shift) <= tol;
}

bool wf_surf_two_sided(uvec4 surf)
{
    return (surf.y & 0x8000u) != 0u;
}

bool wf_di_surf_match(uvec4 curr, uvec4 other, float expected_depth, float rough0)
{
    float other_depth = uintBitsToFloat(other.z);
    if (!(other_depth > 0.0) || isinf(other_depth) || isnan(other_depth))
        return false;
    if (curr.w != other.w || (curr.y & 0x7Fu) != (other.y & 0x7Fu))
        return false;
    if (curr.w == 0u)
    {
        if (abs(other_depth - expected_depth) > 0.05 * max(expected_depth, 0.001))
            return false;
    }
    else
    {
        float curr_depth = uintBitsToFloat(curr.z);
        if (min(abs(other_depth - expected_depth), abs(other_depth - curr_depth)) >
            max(0.05 * max(expected_depth, curr_depth), 0.04))
            return false;
    }
    vec3 n0 = lt2_unfold(unpackSnorm2x16(curr.x));
    vec3 n1 = lt2_unfold(unpackSnorm2x16(other.x));
    if (!(dot(n0, n1) > 0.9))
        return false;
    vec3 nb0 = lt2_unfold(unpackSnorm4x8(curr.y >> 16u).xy);
    vec3 nb1 = lt2_unfold(unpackSnorm4x8(other.y >> 16u).xy);
    // Gate ReSTIR-DI domain matching on geometric face normal + depth, with only a loose
    // hemisphere sanity check on per-texel bump normals so subpixel jitter on bump-mapped
    // Forerunner walls doesn't reset M to 1 every frame (p_hat evaluates the exact bump normal).
    return dot(nb0, nb1) >= (rough0 < 0.12 ? 0.55 : 0.35);
}

// Wave 65: 2D half-res previous-surface lookup for 2x2 rotating-quad DI.
// Reads ONLY L2-hot WF_IMG_HALF_SURF_PREV (33 MB vs 132 MB DI_SURF_PREV) with
// 2D silhouette fallback (horizontal, vertical, diagonal) on edge pixels.
bool wf_quad_prev_surf(uvec4 curr_surf, ivec2 prev_full, float exp_d, float curr_rough,
    uint prev_frame_idx, out ivec2 out_px, out ivec2 out_half, out uvec4 out_surf)
{
    ivec2 rect_xy = pass.rectangle.xy;
    ivec2 rect_max = pass.rectangle.zw - 1;
    ivec2 half_max = max(((pass.rectangle.zw - rect_xy + 1) >> 1) - 1, ivec2(0));
    ivec2 prev_off = wf_quad_offset(prev_frame_idx);
    ivec2 h0 = clamp((prev_full - rect_xy) >> 1, ivec2(0), half_max);
    ivec2 pa0 = min(rect_xy + (h0 << 1) + prev_off, rect_max);
    uvec4 s0 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h0);
    if (s0.z != 0u && wf_di_surf_match(curr_surf, s0, exp_d, curr_rough))
    {
        out_px = pa0;
        out_half = h0;
        out_surf = s0;
        return true;
    }
    ivec2 d = clamp(prev_full - pa0, ivec2(-1), ivec2(1));
    if (d.x != 0)
    {
        ivec2 h1 = h0 + ivec2(d.x, 0);
        if (h1.x >= 0 && h1.x <= half_max.x)
        {
            uvec4 s1 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h1);
            if (s1.z != 0u && wf_di_surf_match(curr_surf, s1, exp_d, curr_rough))
            {
                out_px = min(rect_xy + (h1 << 1) + prev_off, rect_max);
                out_half = h1;
                out_surf = s1;
                return true;
            }
        }
    }
    if (d.y != 0)
    {
        ivec2 h2 = h0 + ivec2(0, d.y);
        if (h2.y >= 0 && h2.y <= half_max.y)
        {
            uvec4 s2 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h2);
            if (s2.z != 0u && wf_di_surf_match(curr_surf, s2, exp_d, curr_rough))
            {
                out_px = min(rect_xy + (h2 << 1) + prev_off, rect_max);
                out_half = h2;
                out_surf = s2;
                return true;
            }
        }
    }
    if (d.x != 0 && d.y != 0)
    {
        ivec2 h3 = h0 + d;
        if (h3.x >= 0 && h3.x <= half_max.x && h3.y >= 0 && h3.y <= half_max.y)
        {
            uvec4 s3 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h3);
            if (s3.z != 0u && wf_di_surf_match(curr_surf, s3, exp_d, curr_rough))
            {
                out_px = min(rect_xy + (h3 << 1) + prev_off, rect_max);
                out_half = h3;
                out_surf = s3;
                return true;
            }
        }
    }
    out_px = pa0;
    out_half = h0;
    out_surf = s0;
    return false;
}

uint wf_pack_u10_rgb(vec3 c)
{
    uvec3 q = uvec3(clamp(round(sqrt(clamp(c, 0.0, 1.0)) * 1023.0), 0.0, 1023.0));
    return q.r | (q.g << 10u) | (q.b << 20u);
}

vec3 wf_unpack_u10_rgb(uint p)
{
    vec3 s = vec3(uvec3(p, p >> 10u, p >> 20u) & 1023u) * (1.0 / 1023.0);
    return s * s;
}

uvec4 wf_pt_mat_pack(PtVertex v, uvec4 words, uvec4 guide)
{
    uint nx = packSnorm2x16(wf_oct_encode(v.n));
    uint f0_w = wf_pack_u10_rgb(v.f0) | (v.foliage ? (1u << 30u) : 0u) | (1u << 31u);
    uint f90_w = wf_pack_u10_rgb(v.f90) | ((words.y & LT2_INPUT_CARDS) != 0u ? (1u << 30u) : 0u);
    return uvec4(nx, f0_w, f90_w, guide.w);
}

#ifdef LT2_MATERIAL_GLSL
// Fast PT-native primary unpack from WF_IMG_DI_SURF_CURR alone (skips 16 B/px WF_IMG_PT_MAT
// on matte static BSP pixels where owner == 0, f0 == f90 == 0, motion == 0, and oct8 normal suffices).
bool wf_primary_vertex_surf_only(ivec2 pixel, uvec4 surf, out PtVertex v, out uvec4 words, out uvec4 guide)
{
    float depth = uintBitsToFloat(surf.z);
    if (surf.z == 0u || !(depth > 0.0) || isnan(depth) || isinf(depth))
    {
        words = uvec4(0u);
        guide = uvec4(0u);
        return false;
    }
    bool two_sided = wf_surf_two_sided(surf);
    words = uvec4(surf.x, LT2_INPUT_PRESENT | (two_sided ? LT2_INPUT_CARDS : 0u), surf.z, surf.w);
    guide = uvec4(0u);
    v.owner = surf.w;
    vec3 ray_dir = lt2_pixel_ray(pixel, v.owner);
    v.p = pass.camera[0].xyz + ray_dir * depth;
    v.v = -ray_dir;
    v.face = lt2_unfold(unpackSnorm2x16(surf.x));
    float fv = dot(v.face, v.v);
    if (fv < 0.0)
        v.face = two_sided ? -v.face : normalize(v.face + v.v * (0.02 - fv));
    v.n = wf_unpack_bump16(surf.y >> 16u);
    float nv = dot(v.n, v.v);
    if (nv <= 0.0)
        v.n = normalize(v.n + v.v * (0.02 - nv));
    if (dot(v.n, v.face) <= 0.0)
        v.n = v.face;
    v.f0 = vec3(0.0);
    v.f90 = vec3(0.0);
    v.roughness = wf_surf_roughness(surf);
    v.instance = 0xffffffffu;
    v.triangle = LT2_BAKE_NO_TRIANGLE;
    v.diffuse = vec3(1.0);
    v.cone = vec2(max(depth * 2.0 / max(float(pass.size.y), 1.0), 1.0e-4), 0.0);
    v.foliage = false;
    return true;
}

// Decode primary camera surface vertex directly from the PT-native G-buffer:
// Wave 30: sky (surf.z == 0) and matte static BSP ((surf.y & WF_SURF_FLAG_HAS_MAT) == 0)
// never touch WF_IMG_PT_MAT (16 B/px read saved on ~75% of pixels across every PT pass).
bool wf_primary_vertex_from_surf(ivec2 pixel, uvec4 surf, out PtVertex v, out uvec4 words, out uvec4 guide)
{
    if (surf.z == 0u)
    {
        words = uvec4(0u);
        guide = uvec4(0u);
        return false;
    }
    if ((surf.y & WF_SURF_FLAG_HAS_MAT) == 0u)
        return wf_primary_vertex_surf_only(pixel, surf, v, words, guide);
    uvec4 mat = lt2_fetch_uint(WF_IMG_PT_MAT, pixel);
    if ((mat.y & (1u << 31u)) == 0u)
    {
        words = uvec4(0u);
        guide = uvec4(0u);
        return false;
    }
    bool two_sided = (mat.z & (1u << 30u)) != 0u;
    words = uvec4(surf.x, LT2_INPUT_PRESENT | (two_sided ? LT2_INPUT_CARDS : 0u), surf.z, surf.w);
    guide = uvec4(mat.x, 0u, 0u, mat.w);
    v.owner = surf.w;
    float depth = uintBitsToFloat(surf.z);
    if (!(depth > 0.0) || isnan(depth) || isinf(depth))
    {
        words = uvec4(0u);
        guide = uvec4(0u);
        return false;
    }
    vec3 ray_dir = lt2_pixel_ray(pixel, v.owner);
    v.p = pass.camera[0].xyz + ray_dir * depth;
    v.v = -ray_dir;
    v.face = lt2_unfold(unpackSnorm2x16(surf.x));
    if (any(isnan(v.face)) || any(isinf(v.face)) || !(dot(v.face, v.face) > 1.0e-8))
        v.face = v.v;
    float fv = dot(v.face, v.v);
    if (fv < 0.0)
        v.face = two_sided ? -v.face : normalize(v.face + v.v * (0.02 - fv));
    v.n = lt2_unfold(unpackSnorm2x16(mat.x));
    if (any(isnan(v.n)) || any(isinf(v.n)) || !(dot(v.n, v.n) > 1.0e-8))
        v.n = v.face;
    float nv = dot(v.n, v.v);
    if (nv <= 0.0)
        v.n = normalize(v.n + v.v * (0.02 - nv));
    if (dot(v.n, v.face) <= 0.0)
        v.n = v.face;
    v.f0 = wf_unpack_u10_rgb(mat.y);
    v.f90 = wf_unpack_u10_rgb(mat.z);
    v.roughness = wf_surf_roughness(surf);
    v.instance = 0xffffffffu;
    v.triangle = LT2_BAKE_NO_TRIANGLE;
    v.diffuse = vec3(1.0);
    v.cone = vec2(max(depth * 2.0 / max(float(pass.size.y), 1.0), 1.0e-4), 0.0);
    v.foliage = (mat.y & (1u << 30u)) != 0u;
    return true;
}

bool wf_primary_vertex_cached(ivec2 pixel, out PtVertex v, out uvec4 words, out uvec4 guide, out uvec4 surf)
{
    surf = lt2_fetch_uint(WF_IMG_DI_SURF_CURR, pixel);
    return wf_primary_vertex_from_surf(pixel, surf, v, words, guide);
}
#endif

// ---------- WF_BUF_RAYS (8 uints = 32 B per ray, SoA layout for 100% coalesced 128B warp transactions)
void wf_ray_write_packed(uint ray_idx, uint ox, uint oy, uint oz, uvec4 r, uint w1)
{
    uint s = own.wf.z;
    lt2_buffers[WF_BUF_RAYS].words[0u * s + ray_idx] = ox;
    lt2_buffers[WF_BUF_RAYS].words[1u * s + ray_idx] = oy;
    lt2_buffers[WF_BUF_RAYS].words[2u * s + ray_idx] = oz;
    lt2_buffers[WF_BUF_RAYS].words[3u * s + ray_idx] = r.x;
    lt2_buffers[WF_BUF_RAYS].words[4u * s + ray_idx] = r.y;
    lt2_buffers[WF_BUF_RAYS].words[5u * s + ray_idx] = r.z;
    lt2_buffers[WF_BUF_RAYS].words[6u * s + ray_idx] = r.w;
    lt2_buffers[WF_BUF_RAYS].words[7u * s + ray_idx] = w1;
}

void wf_ray_write(uint ray_idx, vec3 origin, uint packed_flags, vec3 dir, uint seed_h,
    vec3 weight, float cone_y)
{
    vec3 w = clamp(weight, vec3(0.0), vec3(65504.0));
    float cy = clamp(cone_y, 0.0, 65504.0);
    wf_ray_write_packed(ray_idx, floatBitsToUint(origin.x), floatBitsToUint(origin.y), floatBitsToUint(origin.z),
        uvec4(packed_flags, packSnorm2x16(wf_oct_encode(dir)), seed_h, packHalf2x16(w.rg)),
        packHalf2x16(vec2(w.b, cy)));
}

void wf_ray_read(uint ray_idx, out vec3 origin, out uint packed_flags, out vec3 dir, out uint seed_h,
    out vec3 weight, out vec2 cone)
{
    uint s = own.wf.z;
    origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_RAYS].words[0u * s + ray_idx],
        lt2_buffers[WF_BUF_RAYS].words[1u * s + ray_idx],
        lt2_buffers[WF_BUF_RAYS].words[2u * s + ray_idx]));
    packed_flags = lt2_buffers[WF_BUF_RAYS].words[3u * s + ray_idx];
    dir = lt2_unfold(unpackSnorm2x16(lt2_buffers[WF_BUF_RAYS].words[4u * s + ray_idx]));
    seed_h = lt2_buffers[WF_BUF_RAYS].words[5u * s + ray_idx];
    vec2 w_rg = unpackHalf2x16(lt2_buffers[WF_BUF_RAYS].words[6u * s + ray_idx]);
    vec2 w_bc = unpackHalf2x16(lt2_buffers[WF_BUF_RAYS].words[7u * s + ray_idx]);
    weight = vec3(w_rg, w_bc.x);
    float cx = max(length(pass.camera[0].xyz - origin) * 2.0 / max(float(pass.size.y), 1.0), 1.0e-4);
    cone = vec2(cx, w_bc.y);
}

// ---------- WF_BUF_RESULTS (2 uints = 8 B per ray, FP16 SoA layout; -50% vs 16 B FP32)
// Word 0 (0*s + idx): packHalf2x16(rgb.rg)
// Word 1 (1*s + idx): low 16 = half(rgb.b), bits 16..30 = positive half(hit_dist), bit 31 = is_spec
void wf_result_write(uint ray_idx, vec3 rgb, bool is_spec, float hit_dist)
{
    vec3 c = (any(isnan(rgb)) || any(isinf(rgb))) ? vec3(0.0) : clamp(rgb, vec3(-65000.0), vec3(65000.0));
    uint s = own.wf.z;
    uint b_lo = packHalf2x16(vec2(c.b, 0.0)) & 0xFFFFu;
    uint d_hi = (hit_dist > 0.0 && !isnan(hit_dist) && !isinf(hit_dist))
        ? (packHalf2x16(vec2(0.0, clamp(hit_dist, 0.0, 65000.0))) & 0x7FFF0000u)
        : 0u;
    lt2_buffers[WF_BUF_RESULTS].words[0u * s + ray_idx] = packHalf2x16(c.rg);
    lt2_buffers[WF_BUF_RESULTS].words[1u * s + ray_idx] = b_lo | d_hi | (is_spec ? 0x80000000u : 0u);
}

void wf_result_add(uint ray_idx, vec3 rgb)
{
    if (any(isnan(rgb)) || any(isinf(rgb)))
        return;
    uint s = own.wf.z;
    uint w0 = lt2_buffers[WF_BUF_RESULTS].words[0u * s + ray_idx];
    uint w1 = lt2_buffers[WF_BUF_RESULTS].words[1u * s + ray_idx];
    vec2 cur_rg = unpackHalf2x16(w0);
    float cur_b = unpackHalf2x16(w1 & 0xFFFFu).x;
    vec3 sum = clamp(vec3(cur_rg, cur_b) + rgb, vec3(-65000.0), vec3(65000.0));
    lt2_buffers[WF_BUF_RESULTS].words[0u * s + ray_idx] = packHalf2x16(sum.rg);
    lt2_buffers[WF_BUF_RESULTS].words[1u * s + ray_idx] =
        (w1 & 0xFFFF0000u) | (packHalf2x16(vec2(sum.b, 0.0)) & 0xFFFFu);
}

bool wf_spec_capture(uint flags, float spread)
{
    uint mask = WF_RAY_FLAG_SPECULAR | WF_RAY_FLAG_FIRST_GLOSSY | WF_RAY_FLAG_DELTA;
    return (own.seed.w & WF_FLAG_RESTIR_SPEC) != 0u &&
        (flags & mask) == (WF_RAY_FLAG_SPECULAR | WF_RAY_FLAG_FIRST_GLOSSY) && spread >= 0.002025;
}

// A glossy SHaRC hit completes the position left by trace. Reuse the ray fields
// already loaded by shade, including the original weight before FP16 clamping.
void wf_cached_result(uint ray_idx, vec3 rgb, bool spec_capture, uint flags, vec3 weight)
{
    if (!spec_capture)
    {
        wf_result_add(ray_idx, rgb);
        return;
    }
    if (any(isnan(rgb)) || any(isinf(rgb)))
        return;
    vec3 lo = vec3(
        weight.r > 1.0e-5 ? rgb.r / weight.r : 0.0,
        weight.g > 1.0e-5 ? rgb.g / weight.g : 0.0,
        weight.b > 1.0e-5 ? rgb.b / weight.b : 0.0);
    ivec2 ray_pixel = ivec2(int(flags & 0x3FFFu), int((flags >> 14u) & 0x3FFFu));
    ivec2 rc = wf_res_coord(ray_pixel);
    uvec4 pre_pos = lt2_fetch_uint(WF_IMG_SPEC_INIT_POS, rc);
    pre_pos.w = (pre_pos.w & 0xFFFF0003u) | WF_RES_ELIGIBLE_BIT | (1u << 3u);
    float cap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 8.0 : 32.0;
    vec3 c = wf_gi_clamp_radiance(lo, cap);
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc, pre_pos);
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc, uvec4(wf_pack_rgb9e5(c), 0u, 0u, 0u));
}

void wf_result_read(uint ray_idx, out vec3 rgb, out bool is_spec, out float hit_dist)
{
    uint s = own.wf.z;
    uint w0 = lt2_buffers[WF_BUF_RESULTS].words[0u * s + ray_idx];
    uint w1 = lt2_buffers[WF_BUF_RESULTS].words[1u * s + ray_idx];
    is_spec = (w1 & 0x80000000u) != 0u;
    vec2 rg = unpackHalf2x16(w0);
    vec2 bd = unpackHalf2x16(w1 & 0x7FFFFFFFu);
    rgb = vec3(rg, bd.x);
    hit_dist = (w1 & 0x7FFF0000u) != 0u ? bd.y : 0.0;
}

// ---------- Shared hit queue (six SoA planes plus one model-only word).
// A ray emits at most one hit. BSP grows from 0, models from capacity - 1,
// so even a stripe with no misses fits without splitting the capacity in advance.
// The first four planes hold a header, FP32 distance, full primitive and UNORM16
// barycentrics. The optional tail holds FP16 transmission and a 16-bit instance.
// Most BSP hits carry the instance inline and skip both tail planes.
#define WF_HIT_EXTENDED 0x40000000u
#define WF_HIT_GLASS    0x80000000u

void wf_hit_write(uint idx, uint header, float hit_t, uint prim, vec2 bary, vec3 through, uint instance)
{
    uint s = own.wf.z;
    if (any(notEqual(through, vec3(1.0))))
        header |= WF_HIT_GLASS;
    lt2_buffers[WF_BUF_HITS].words[idx] = header;
    lt2_buffers[WF_BUF_HITS].words[1u * s + idx] = floatBitsToUint(hit_t);
    lt2_buffers[WF_BUF_HITS].words[2u * s + idx] = prim;
    lt2_buffers[WF_BUF_HITS].words[3u * s + idx] = packUnorm2x16(clamp(bary, vec2(0.0), vec2(1.0)));
    if ((header & (WF_HIT_EXTENDED | WF_HIT_GLASS)) != 0u)
    {
        uint tail = instance << 16u;
        if ((header & WF_HIT_GLASS) != 0u)
        {
            vec3 th = clamp(through, vec3(0.0), vec3(65000.0));
            lt2_buffers[WF_BUF_HITS].words[4u * s + idx] = packHalf2x16(th.rg);
            tail |= packHalf2x16(vec2(th.b, 0.0));
        }
        lt2_buffers[WF_BUF_HITS].words[5u * s + idx] = tail;
    }
}

uint wf_hit_read(uint idx, out uint ray_idx, out float hit_t, out uint prim, out vec2 bary,
    out vec3 through, out uint instance)
{
    uint s = own.wf.z;
    uint header = lt2_buffers[WF_BUF_HITS].words[idx];
    ray_idx = header & 0x00FFFFFFu;
    hit_t = uintBitsToFloat(lt2_buffers[WF_BUF_HITS].words[1u * s + idx]);
    prim = lt2_buffers[WF_BUF_HITS].words[2u * s + idx];
    bary = unpackUnorm2x16(lt2_buffers[WF_BUF_HITS].words[3u * s + idx]);
    through = vec3(1.0);
    instance = header >> 24u;
    if ((header & (WF_HIT_EXTENDED | WF_HIT_GLASS)) != 0u)
    {
        uint tail = lt2_buffers[WF_BUF_HITS].words[5u * s + idx];
        instance = tail >> 16u;
        if ((header & WF_HIT_GLASS) != 0u)
            through = vec3(unpackHalf2x16(lt2_buffers[WF_BUF_HITS].words[4u * s + idx]),
                unpackHalf2x16(tail & 0xFFFFu).x);
    }
    return header;
}

void wf_hit_bsp_write(uint hit_idx, uint ray_idx, float hit_t, uint prim, vec2 bary,
    vec3 through, uint instance)
{
    uint header = ray_idx | (instance < 64u ? instance << 24u : WF_HIT_EXTENDED);
    wf_hit_write(hit_idx, header, hit_t, prim, bary, through, instance);
}

// Models use bits 24..27 for the upper four mesh bits, bit 28 for geometry.
// The model-only word carries the low eight mesh bits and the full 24-bit owner.
void wf_hit_model_write(uint hit_idx, uint ray_idx, float hit_t, uint primitive, uint instance,
    uint sbt, uint custom, uint geom, vec2 bary, vec3 through)
{
    uint mesh = sbt & (HIT_MESHES - 1u);
    uint header = ray_idx | ((mesh >> 8u) << 24u) | ((geom & 1u) << 28u) | WF_HIT_EXTENDED;
    wf_hit_write(own.wf.z - 1u - hit_idx, header, hit_t, primitive, bary, through, instance);
    lt2_buffers[WF_BUF_MODEL_META].words[hit_idx] = (mesh << 24u) | (custom & 0x00FFFFFFu);
}

void wf_hit_model_read(uint hit_idx, out uint ray_idx, out float hit_t, out uint primitive, out uint instance,
    out uint sbt, out uint custom, out uint geom, out vec2 bary, out vec3 through)
{
    uint header = wf_hit_read(own.wf.z - 1u - hit_idx, ray_idx, hit_t, primitive, bary, through, instance);
    uint extra = lt2_buffers[WF_BUF_MODEL_META].words[hit_idx];
    sbt = ((header >> 16u) & 0xF00u) | (extra >> 24u);
    custom = extra & 0x00FFFFFFu;
    geom = (header >> 28u) & 1u;
}

// ---------- Compute-SER: 8-bucket coherent secondary ray classification & material hit bucket counts
//   Bucket 0: crisp specular / mirror glossy (delta || roughness < 0.15)
//   Bucket 1: medium / rough glossy (glossy && roughness >= 0.15)
//   Buckets 2..7: 6 cube-face dominant-axis diffuse cones (+X, -X, +Y, -Y, +Z, -Z)
#define WF_RAY_BUCKETS       8u
#define WF_BSP_MAT_BUCKETS   8u
#define WF_MODEL_MAT_BUCKETS 4u

// 128-bin global cross-platform bounce ray sorting (WF_BUF_COUNTS[16..271] + WF_BUF_RAY_ORDER):
//   Bit  6:    ray type (0 = specular/glossy, 1 = diffuse)
//   Bits 2..5: 4x4 octahedral direction grid (16 tight ~45-deg cones)
//   Bits 0..1: 2x2 coarse screen spatial quadrant ((px >> 8) & 1, (py >> 8) & 1)
#define WF_RAY_SORT_BINS     128u
#define WF_SORT_HIST_BASE    16u
#define WF_SORT_OFF_BASE     144u

uint wf_ray_sort_bin(uint packed_flags, uint dir_oct)
{
    uint type_bit = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u ? 0u : 1u;
    vec2 oct = unpackSnorm2x16(dir_oct);
    uint u = uint(clamp((oct.x * 0.5 + 0.5) * 4.0, 0.0, 3.0));
    uint v = uint(clamp((oct.y * 0.5 + 0.5) * 4.0, 0.0, 3.0));
    uint dir_bin = (v << 2u) | u;
    uint px = packed_flags & 0x3FFFu;
    uint py = (packed_flags >> 14u) & 0x3FFFu;
    // Wave 69: True 2x2 screen quadrants (fixes modulo-512 aliasing of ((px >> 8) & 1)).
    uint mid_x = uint(pass.rectangle.x + pass.rectangle.z) >> 1u;
    uint mid_y = uint(pass.rectangle.y + pass.rectangle.w) >> 1u;
    uint spatial_bin = (px >= mid_x ? 1u : 0u) | (py >= mid_y ? 2u : 0u);
    return (type_bit << 6u) | (dir_bin << 2u) | spatial_bin;
}

uint wf_ray_bucket(bool glossy, bool delta, float roughness, vec3 dir)
{
    if (glossy)
        return (delta || roughness < 0.15) ? 0u : 1u;
    vec3 ad = abs(dir);
    if (ad.x >= ad.y && ad.x >= ad.z)
        return dir.x >= 0.0 ? 2u : 3u;
    if (ad.y >= ad.z)
        return dir.y >= 0.0 ? 4u : 5u;
    return dir.z >= 0.0 ? 6u : 7u;
}

// ---------- ray footprint & alpha/glass visibility queries
#ifdef WF_NEED_RAY_OPS
uint wf_ray_mask;

// JCGT 2021 principal-axis ray-cone ellipse projection (k1/k2 dot-product form for low VGPR count).
// Aligns textureGrad() major/minor differentials with the grazing ellipse so hardware 16x AF stays sharp.
void wf_cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane);
    if (area < 1.0e-24)
        return;
    float inv_len = inversesqrt(area);
    vec3 n_p = plane * inv_len;
    float dn = dot(d, n_p);
    float cos_t = abs(dn);
    if (cos_t < 1.0e-10)
        return;
    vec3 proj = d - dn * n_p;
    float p2 = dot(proj, proj);
    vec3 t_maj, t_min;
    if (p2 > 1.0e-12)
    {
        t_maj = proj * inversesqrt(p2);
        t_min = cross(n_p, t_maj);
    }
    else
    {
        wf_frame(n_p, t_maj, t_min);
    }
    vec3 v_maj = t_maj * (wide / max(cos_t, 0.01));
    vec3 v_min = t_min * wide;
    vec3 k1 = cross(e2, n_p) * inv_len;
    vec3 k2 = cross(n_p, e1) * inv_len;
    vec2 du1 = uv[1] - uv[0], du2 = uv[2] - uv[0];
    dx = dot(v_maj, k1) * du1 + dot(v_maj, k2) * du2;
    dy = dot(v_min, k1) * du1 + dot(v_min, k2) * du2;
}

uint wf_candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 wf_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uvec3 indices = uvec3(table.words[corners], table.words[corners + 1u], table.words[corners + 2u]);
    vec2 uv[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint first = attributes + indices[corner] * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
    }
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    vec2 dx = vec2(0.0), dy = vec2(0.0);
    if (any(notEqual(cone, vec2(0.0))))
    {
        uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
        mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
        vec3 position[3];
        for (int corner = 0; corner < 3; corner++)
        {
            uint where = positions + indices[corner] * 3u;
            position[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
                uintBitsToFloat(table.words[where + 2u]), 1.0);
        }
        wf_cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
            position[2] - position[0], uv, dx, dy);
    }
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

bool wf_blocks(rayQueryEXT q, vec3 d, out uint glass)
{
    glass = 0u;
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = wf_candidate_material(q);
    if ((table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) == 0u)
        return wf_candidate_texel(q, d, vec2(0.0), at).a > uintBitsToFloat(table.words[at + 3u]);
    glass = at;
    return false;
}

bool wf_candidate(rayQueryEXT q, vec3 d, vec2 cone, out vec3 through)
{
    through = vec3(1.0);
    uint at;
    if (wf_blocks(q, d, at))
        return true;
    if (at == 0u)
        return false;
    vec4 texel = table.words[at + 4u] != 0u ? wf_candidate_texel(q, d, cone, at) : vec4(1.0);
    uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
    if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
        return false;
    vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) :
        texel.rgb);
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

vec3 wf_visible(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        vec3 let_through;
        // Shadow transmission rays skip per-candidate vertex position + to_world + cone-footprint math.
        if (wf_candidate(q, d, vec2(0.0), let_through))
            rayQueryConfirmIntersectionEXT(q);
        else
            through *= let_through;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return vec3(0.0);
    return through;
}

// Fast boolean visibility (ReSTIR GI/Glossy validation): skips glass transmission texture fetch,
// RGB tint math, and pow(2.2), slashing VGPR pressure inside resolve_rr.comp while matching
// wf_luminance(wf_visible()) > 0.0 on opaque + alpha-cutout geometry.
bool wf_visible_binary(vec3 origin, vec3 d, float t_max)
{
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        uint glass;
        if (wf_blocks(q, d, glass))
            rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// Fast 3-state visibility check for di_unified.comp:
//   0u = blocked, 1u = completely clear (verified_clear), 2u = passed through transparent glass.
// Eliminates glass texture fetch, RGB tint math, and pow(2.2) from di_unified.comp.
uint wf_visible_check(vec3 origin, vec3 d, float t_max)
{
    bool saw_glass = false;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        uint glass;
        if (wf_blocks(q, d, glass))
            rayQueryConfirmIntersectionEXT(q);
        else if (glass != 0u)
            saw_glass = true;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return 0u;
    return saw_glass ? 2u : 1u;
}

vec3 wf_transmission(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT again;
    LT2_RAY_WALK(again, rayQueryInitializeEXT(again, scene, gl_RayFlagsCullOpaqueEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        vec3 let_through;
        if (!wf_candidate(again, d, cone, let_through))
            through *= let_through;
    }
    return through;
}

#include "scene_records.glsl"
#define WF_EMITTER_OBJECT 0x80000000u

// Reconstruct an instance's row-major 3x4 object-to-world transform from SCENE_INSTANCE_TRANSFORM
// (exact match to lt2_vis_to_world() in lt2_vis.glsl).
mat4x3 wf_instance_to_world(uint instance)
{
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_TRANSFORM;
    vec4 r0 = uintBitsToFloat(uvec4(table.words[at + 0u], table.words[at + 1u], table.words[at + 2u], table.words[at + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[at + 4u], table.words[at + 5u], table.words[at + 6u], table.words[at + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[at + 8u], table.words[at + 9u], table.words[at + 10u], table.words[at + 11u]));
    return mat4x3(vec3(r0.x, r1.x, r2.x), vec3(r0.y, r1.y, r2.y), vec3(r0.z, r1.z, r2.z), vec3(r0.w, r1.w, r2.w));
}

bool wf_emitter_match(uint instance, uint emitter)
{
    if (emitter == 0u)
        return false;
    if ((emitter & WF_EMITTER_OBJECT) == 0u)
        return instance + 1u == emitter;
    uint em_inst = min(instance, SCENE_INSTANCES_MOST - 1u);
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
    uint obj = table.words[at];
    return obj != 0xffffffffu && (obj & 0xFFFFu) + 1u == (emitter & ~WF_EMITTER_OBJECT);
}

// Wave 29: pure hardware-opaque shadow traversal with zero gl_RayFlagsNoOpaqueEXT fallback.
// - No skip (!has_skip): 1-hop TerminateOnFirstHitEXT.
// - Emitter/carrier self-hit: only treat as unoccluded when hit_t >= t_max - 0.12 (so rays
//   reaching the emitter surface pass, while intervening opaque hull walls block cleanly).
// - Skipped owner/carrier (flashlight/FP/projectile): hardware closest-hit proves [t_min, t_hit)
//   clear, then advances t_min past t_hit in full hardware-opaque mode (never NoOpaqueEXT).
vec3 wf_path_visible(vec3 origin, vec3 d, float t_max, vec2 cone, uvec3 skip, uint emitter)
{
    bool has_skip = (skip.x != 0u || skip.y != 0u || skip.z != 0u || emitter != 0u);
    uint rflags = has_skip ? gl_RayFlagsNoneEXT : gl_RayFlagsTerminateOnFirstHitEXT;
    vec3 through = vec3(1.0);
    float t_min = 0.0;
    rayQueryEXT q;
    for (uint hop = 0u; hop < 4u; ++hop)
    {
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, rflags, wf_ray_mask, origin, t_min, d, t_max))
        {
            if (has_skip)
            {
                uint c_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
                uint c_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
                if (lt2_walk_skipped(c_cust, skip) ||
                    (wf_emitter_match(c_inst, emitter) &&
                     rayQueryGetIntersectionTEXT(q, false) >= t_max - 0.12))
                    continue;
            }
            vec3 let_through;
            if (wf_candidate(q, d, vec2(0.0), let_through))
                rayQueryConfirmIntersectionEXT(q);
            else
                through *= let_through;
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            return through;
        if (!has_skip)
            return vec3(0.0);
        uint h_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
        uint h_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
        float t_hit = rayQueryGetIntersectionTEXT(q, true);
        if (lt2_walk_skipped(h_cust, skip))
        {
            t_min = t_hit + max(0.002, t_hit * 1.0e-4);
            if (!(t_min < t_max))
                return through;
            continue;
        }
        if (wf_emitter_match(h_inst, emitter))
            return (t_hit >= t_max - 0.12) ? through : vec3(0.0);
        return vec3(0.0);
    }
    return through;
}
#endif

// Lightweight ReGIR cell ID & Light BVH subtree helpers (available without WF_NEED_LAMPS
// so Stage 1C visibility feedback in lt2_pt_wf_di_vis.comp stays lean).
uint wf_lamp_bvh_subtree(uint lamp_idx)
{
    uint table_at = lt2_buffers[WF_BUF_LAMP_GRID].words[5u];
    if (table_at == 0u)
        return 0u;
    uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[table_at + (lamp_idx >> 2u)];
    return (word >> ((lamp_idx & 3u) * 8u)) & 63u;
}

uint wf_regir_cell_id(vec3 p, vec3 face, out bool ok)
{
    ok = false;
    if (lt2_buffers[WF_BUF_REGIR].words[3u] != WF_REGIR_MAGIC)
        return 0u;
    vec3 p_safe = p + face * 0.20;
    vec3 c0_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[0u],
        lt2_buffers[WF_BUF_REGIR].words[1u],
        lt2_buffers[WF_BUF_REGIR].words[2u]));
    vec3 f0 = (p_safe - c0_origin) * (1.0 / WF_REGIR_C0_CELL);
    if (all(greaterThanEqual(f0, vec3(0.0))) && all(lessThan(f0, vec3(16.0, 16.0, 8.0))))
    {
        uvec3 c = uvec3(f0);
        ok = true;
        return c.x | (c.y << 4u) | (c.z << 8u);
    }
    vec3 c1_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[4u],
        lt2_buffers[WF_BUF_REGIR].words[5u],
        lt2_buffers[WF_BUF_REGIR].words[6u]));
    vec3 f1 = (p_safe - c1_origin) * (1.0 / WF_REGIR_C1_CELL);
    if (all(greaterThanEqual(f1, vec3(0.0))) && all(lessThan(f1, vec3(16.0, 16.0, 8.0))))
    {
        uvec3 c = uvec3(f1);
        ok = true;
        return WF_REGIR_CELLS_PER_CASCADE + (c.x | (c.y << 4u) | (c.z << 8u));
    }
    return 0u;
}

// ---------- static lamps (exact uniform area re-evaluation + near-triangle Arvo solid-angle draw)
#ifdef WF_NEED_LAMPS
uint wf_lamp_word(uint at)
{
    return lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at];
}

float wf_lamp_float(uint at)
{
    return uintBitsToFloat(lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at]);
}

vec4 wf_lamp_vec4(uint at)
{
    return vec4(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u), wf_lamp_float(at + 3u));
}

uint wf_near_at(uint count)
{
    return LT2_BAKE_LAMPS_AT + count * 18u;
}

bool wf_near_list(uint triangle, uint count, out uint at)
{
    at = 0u;
    if (triangle == LT2_BAKE_NO_TRIANGLE || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    at = wf_near_at(count) + triangle * LT2_BAKE_NEAR;
    return (wf_lamp_word(at + LT2_BAKE_NEAR - 1u) >> 16) == 65535u;
}

bool wf_grid_near_list(vec3 p, uint count, out uint at)
{
    at = 0u;
    if (count == 0u)
        return false;
    bool vose = (own.seed.w & WF_FLAG_LIGHT_CDF) != 0u;
    uint want_count = vose ? (count | WF_LAMP_GRID_VOSE_FLAG) : count;
    uint stride = vose ? WF_LAMP_GRID_STRIDE : WF_LAMP_GRID_NEAR;
    uint c0_base = vose ? WF_LAMP_GRID_C0_BASE : WF_LAMP_GRID_C0_BASE_LEGACY;
    uint w15 = lt2_buffers[WF_BUF_LAMP_GRID].words[15u];
    if ((w15 & ~WF_LAMP_GRID_C0_SLOT_FLAG) == want_count)
    {
        uint c0_slot = (w15 & WF_LAMP_GRID_C0_SLOT_FLAG) != 0u ? 1u : 0u;
        vec3 c0_min = uintBitsToFloat(uvec3(
            lt2_buffers[WF_BUF_LAMP_GRID].words[12u],
            lt2_buffers[WF_BUF_LAMP_GRID].words[13u],
            lt2_buffers[WF_BUF_LAMP_GRID].words[14u]));
        ivec3 c0 = ivec3(floor((p - c0_min) * WF_LAMP_GRID_C0_INV));
        if (c0.x >= 0 && c0.x < int(WF_LAMP_GRID_C0_X) && c0.y >= 0 && c0.y < int(WF_LAMP_GRID_C0_Y) &&
            c0.z >= 0 && c0.z < int(WF_LAMP_GRID_C0_Z))
        {
            uint cell0 = uint(c0.x) + uint(c0.y) * WF_LAMP_GRID_C0_X +
                uint(c0.z) * (WF_LAMP_GRID_C0_X * WF_LAMP_GRID_C0_Y);
            uint at0 = c0_base + (c0_slot * WF_LAMP_GRID_C0_CELLS + cell0) * stride;
            bool valid0 = vose
                ? ((lt2_buffers[WF_BUF_LAMP_GRID].words[at0] & 0xFFFFu) != 0xFFFFu)
                : ((lt2_buffers[WF_BUF_LAMP_GRID].words[at0 + WF_LAMP_GRID_NEAR - 1u] >> 16u) == 65535u);
            if (valid0)
            {
                at = at0;
                return true;
            }
        }
    }
    if (lt2_buffers[WF_BUF_LAMP_GRID].words[3u] != want_count)
        return false;
    vec3 gmin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_LAMP_GRID].words[0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[2u]));
    vec3 inv_cell = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_LAMP_GRID].words[4u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[5u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[6u]));
    ivec3 c = ivec3(floor((p - gmin) * inv_cell));
    if (c.x < 0 || c.x >= int(WF_LAMP_GRID_X) || c.y < 0 || c.y >= int(WF_LAMP_GRID_Y) ||
        c.z < 0 || c.z >= int(WF_LAMP_GRID_Z))
        return false;
    uint cell = uint(c.x) + uint(c.y) * WF_LAMP_GRID_X + uint(c.z) * (WF_LAMP_GRID_X * WF_LAMP_GRID_Y);
    at = WF_LAMP_GRID_HEADER + cell * stride;
    return vose
        ? ((lt2_buffers[WF_BUF_LAMP_GRID].words[at] & 0xFFFFu) != 0xFFFFu)
        : ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + WF_LAMP_GRID_NEAR - 1u] >> 16u) == 65535u);
}

float wf_grid_near_chance(uint at, uint k)
{
    if ((own.seed.w & WF_FLAG_LIGHT_CDF) != 0u)
    {
        uint w0 = lt2_buffers[WF_BUF_LAMP_GRID].words[at];
        uint id0 = w0 & 0xFFFFu;
        if (k < id0 || id0 == 0xFFFFu)
            return 0.0;
        if (k == id0)
            return float(w0 >> 16u) * (1.0 / 65535.0);
        uint lo = 0u;
        for (uint step = 16u; step > 0u; step >>= 1u)
        {
            uint probe = lo + step;
            if ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + probe] & 0xFFFFu) <= k)
                lo = probe;
        }
        uint w = lt2_buffers[WF_BUF_LAMP_GRID].words[at + lo];
        return ((w & 0xFFFFu) == k) ? (float(w >> 16u) * (1.0 / 65535.0)) : 0.0;
    }
    uint below = 0u;
    for (uint m = 0u; m < WF_LAMP_GRID_NEAR; m++)
    {
        uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[at + m], upto = word >> 16u;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

uint wf_grid_near_draw(uint at, float u, out float chance)
{
    if ((own.seed.w & WF_FLAG_LIGHT_CDF) != 0u)
    {
        float su = u * 32.0;
        uint bucket = min(uint(su), 31u);
        float u_rem = su - float(bucket);
        uint aword = lt2_buffers[WF_BUF_LAMP_GRID].words[at + WF_LAMP_GRID_NEAR + bucket];
        float prob = float(aword >> 16u) * (1.0 / 65535.0);
        uint slot = (u_rem < prob) ? bucket : (aword & 0x1Fu);
        uint lword = lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot];
        chance = float(lword >> 16u) * (1.0 / 65535.0);
        return lword & 0xFFFFu;
    }
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = WF_LAMP_GRID_NEAR / 2u; half_step > 0u; half_step >>= 1u)
        if ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot + half_step - 1u] >> 16u) <= scaled)
            slot += half_step;
    uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot];
    uint below = slot > 0u ? (lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot - 1u] >> 16u) : 0u;
    chance = float((word >> 16u) - below) * (1.0 / 65535.0);
    return word & 0xFFFFu;
}

// Conty & Kulla (2018) hierarchical Light BVH (stored in WF_BUF_LAMP_GRID when magic == WF_LAMP_BVH_MAGIC).
// Compact 32-byte (8-word) L1-resident nodes, 1 inversesqrt per child, strictly conservative upper bound (0 bias).
bool wf_lamp_bvh_ready(uint count)
{
    return count > 0u &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[1u] == count &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[2u] > 0u;
}

vec3 wf_bvh_oct_decode(uint packed)
{
    vec2 e = unpackSnorm2x16(packed);
    vec3 v = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0)
        v.xy = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

float wf_bvh_node_flux(uint node_idx)
{
    return uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS + 4u]);
}

vec3 wf_bvh_node_extents(uint node_idx, float fallback_r)
{
    uint at = lt2_buffers[WF_BUF_LAMP_GRID].words[7u];
    if (at == 0u)
        return vec3(fallback_r);
    uint ebase = at + node_idx * 2u;
    vec2 exy = unpackHalf2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[ebase + 0u]);
    vec2 ez0 = unpackHalf2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[ebase + 1u]);
    return vec3(exy.x, exy.y, ez0.x);
}

float wf_bvh_importance(uint node_idx, vec3 p, vec3 n, bool has_normal, out uint meta)
{
    uint base = WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u]);
    meta = lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = wf_bvh_node_extents(node_idx, cr.w);
    vec3 v = cr.xyz - p;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    float inv_d2 = 1.0 / max(d_box2, 0.25);
    bool outside = d_box2 > 1.0e-12;
    float inv_d_box = outside ? inversesqrt(d_box2) : 0.0;

    // Strictly conservative AABB hyperplane upper bound on max_{x in AABB} dot(n, normalize(x - p)).
    float geo_n = 1.0;
    if (has_normal && outside)
    {
        float h_n = dot(n, v) + dot(abs(n), ext);
        float cos_n = h_n > 0.0 ? (h_n * inv_d_box) : 0.0;
        geo_n = clamp(cos_n, 0.04, 1.0);
    }

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u]);
        if (st.y > -0.99 && outside)
        {
            vec3 axis = wf_bvh_oct_decode(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u]);
            float h_e = dot(axis, -v) + dot(abs(axis), ext);
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e * inv_d_box, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                cos_axis = max(h_e * inversesqrt(max(dot(dv_max, dv_max), 1.0e-12)), -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_box2 <= 0.25) ? 0.01 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * geo_n * emit_att;
}

uvec2 wf_bvh_node_mask(uint node_idx)
{
    uint at = lt2_buffers[WF_BUF_LAMP_GRID].words[4u];
    if (at == 0u)
        return uvec2(0u);
    uint base = at + node_idx * 2u;
    return uvec2(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u]);
}

bool wf_bvh_node_cluster_visible(uint node_idx, uvec4 pvs0, uvec4 pvs1, uvec4 pvs2, uvec4 pvs3,
    uint cmasks_at, uint active_vecs)
{
    uint base = cmasks_at + node_idx * WF_LAMP_BVH_PVS_WORDS;
    uvec4 m0 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]);
    if (any(notEqual(m0 & pvs0, uvec4(0u))))
        return true;
    if (active_vecs <= 1u)
        return false;
    uvec4 m1 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u]);
    if (any(notEqual(m1 & pvs1, uvec4(0u))))
        return true;
    if (active_vecs <= 2u)
        return false;
    uvec4 m2 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 8u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 9u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 10u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 11u]);
    if (any(notEqual(m2 & pvs2, uvec4(0u))))
        return true;
    if (active_vecs <= 3u)
        return false;
    uvec4 m3 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 12u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 13u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 14u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 15u]);
    return any(notEqual(m3 & pvs3, uvec4(0u)));
}

uint wf_lamp_bvh_draw_vis(vec3 p, vec3 n, bool has_normal, uvec2 vis_mask, float u, out float pdf)
{
    uint node = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
    uint masks_at = (vis_mask.x != 0u || vis_mask.y != 0u) ? lt2_buffers[WF_BUF_LAMP_GRID].words[4u] : 0u;
    uint meta = lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node * WF_LAMP_BVH_NODE_WORDS + 7u];
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = wf_bvh_importance(left, p, n, has_normal, meta_l);
        float ir = wf_bvh_importance(right, p, n, has_normal, meta_r);
        // Visibility-guided top-6-level pruning: focus 94% of sampling mass onto subtrees
        // verified visible in this 8x8 tile (pruning lamps behind closed blast doors & walls),
        // while keeping 6% defensive exploration so newly opened doors/moving rooms stay 100% unbiased.
        if (masks_at != 0u && depth < 6)
        {
            uvec2 ml = uvec2(
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + left * 2u + 0u],
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + left * 2u + 1u]);
            uvec2 mr = uvec2(
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + right * 2u + 0u],
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + right * 2u + 1u]);
            bool vl = ((ml.x & vis_mask.x) | (ml.y & vis_mask.y)) != 0u;
            bool vr = ((mr.x & vis_mask.x) | (mr.y & vis_mask.y)) != 0u;
            if (vl != vr)
            {
                if (!vl)
                    il *= 0.06;
                else
                    ir *= 0.06;
            }
        }
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = wf_bvh_node_flux(left);
            ir = wf_bvh_node_flux(right);
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = 0.5;
                ir = 0.5;
                tot = 1.0;
            }
        }
        float pl = il / tot;
        if (u < pl)
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return LT2_BAKE_NO_LAMP;
}

uint wf_lamp_bvh_draw(vec3 p, vec3 n, bool has_normal, float u, out float pdf)
{
    return wf_lamp_bvh_draw_vis(p, n, has_normal, uvec2(0u), u, pdf);
}

// Conservative Minkowski-sum tight-AABB importance over a world-space ReGIR cell
// (center c, half-diagonal radius cell_r) for 100% unbiased omnidirectional cell pre-sampling.
float wf_bvh_importance_cell(uint node_idx, vec3 c, float cell_r, out uint meta)
{
    uint base = WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u]);
    meta = lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = wf_bvh_node_extents(node_idx, cr.w);
    vec3 v = cr.xyz - c;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    // Preserve near-field 1/d^2 contrast for lights inside or touching the cell:
    // subtracting the full cell half-diagonal collapsed every light within cell_r to the
    // same floor so large corridor lights starved close-range ceiling fixtures.
    float half_cell = cell_r * 0.57735027;
    vec3 dv_cell = max(abs(v) - ext - vec3(half_cell), vec3(0.0));
    float d_cell2 = dot(dv_cell, dv_cell);
    float d_min = sqrt(d_cell2);
    float d2_eff = max(d_cell2, 0.25 * d_box2);
    float inv_d2 = 1.0 / max(d2_eff, 0.0625);

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u]);
        if (st.y > -0.99 && d_min > 1.0e-6)
        {
            vec3 axis = wf_bvh_oct_decode(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u]);
            float h_e = dot(axis, -v) + dot(abs(axis), ext) + cell_r;
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e / d_min, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                float d_max = sqrt(max(dot(dv_max, dv_max), 1.0e-12)) + cell_r;
                cos_axis = max(h_e / d_max, -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_min <= 0.5) ? 0.02 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * emit_att;
}

uint wf_lamp_bvh_draw_cell_vis(vec3 c, float cell_r,
    uvec4 cell_pvs0, uvec4 cell_pvs1, uvec4 cell_pvs2, uvec4 cell_pvs3, uint active_pvs_vecs,
    uvec2 vis_mask, uvec2 occ_mask, float u, out float pdf)
{
    uint node = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
    uint meta = lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node * WF_LAMP_BVH_NODE_WORDS + 7u];
    uint masks_at = lt2_buffers[WF_BUF_LAMP_GRID].words[4u];
    uint cmasks_at = lt2_buffers[WF_BUF_LAMP_GRID].words[6u];
    uvec4 pvs_and = cell_pvs0;
    if (active_pvs_vecs >= 2u)
        pvs_and &= cell_pvs1;
    if (active_pvs_vecs >= 3u)
        pvs_and &= cell_pvs2;
    if (active_pvs_vecs >= 4u)
        pvs_and &= cell_pvs3;
    bool have_pvs = cmasks_at != 0u && any(notEqual(pvs_and, uvec4(0xFFFFFFFFu)));
    bool has_vis = (vis_mask.x | vis_mask.y) != 0u;
    bool have_fb = masks_at != 0u && has_vis;
    int vis_nudges = 0;
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = wf_bvh_importance_cell(left, c, cell_r, meta_l);
        float ir = wf_bvh_importance_cell(right, c, cell_r, meta_r);
        // Frame-0 exact structural 512-bit PVS culling (100% unbiased: cell_pvs is the
        // conservative union of PVS of all clusters overlapping the cell AABB).
        bool pvs_l = true;
        bool pvs_r = true;
        if (have_pvs)
        {
            pvs_l = wf_bvh_node_cluster_visible(left, cell_pvs0, cell_pvs1, cell_pvs2, cell_pvs3,
                cmasks_at, active_pvs_vecs);
            pvs_r = wf_bvh_node_cluster_visible(right, cell_pvs0, cell_pvs1, cell_pvs2, cell_pvs3,
                cmasks_at, active_pvs_vecs);
            if (pvs_l != pvs_r)
            {
                if (!pvs_l)
                    il = 0.0;
                else
                    ir = 0.0;
            }
        }
        // Online positive visibility preference: up to 2 splits (depth < 6, 0.35x each -> ~8x
        // preference for verified-visible subtrees with 12% defensive exploration).
        // Per-cell occ_mask suppression stays removed to prevent limit-cycle oscillation.
        if (have_fb && vis_nudges < 2 && depth < 6 && il > 0.0 && ir > 0.0)
        {
            uvec2 ml = wf_bvh_node_mask(left);
            uvec2 mr = wf_bvh_node_mask(right);
            bool vl = ((ml.x & vis_mask.x) | (ml.y & vis_mask.y)) != 0u;
            bool vr = ((mr.x & vis_mask.x) | (mr.y & vis_mask.y)) != 0u;
            if (vl != vr)
            {
                if (vl)
                    ir *= 0.35;
                else
                    il *= 0.35;
                vis_nudges++;
            }
        }
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = wf_bvh_node_flux(left);
            ir = wf_bvh_node_flux(right);
            if (have_pvs && pvs_l != pvs_r)
            {
                if (!pvs_l)
                    il = 0.0;
                else
                    ir = 0.0;
            }
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = (have_pvs && !pvs_l && pvs_r) ? 0.0 : 0.5;
                ir = (have_pvs && !pvs_r && pvs_l) ? 0.0 : 0.5;
                tot = il + ir;
                if (!(tot > 0.0))
                {
                    il = 0.5;
                    ir = 0.5;
                    tot = 1.0;
                }
            }
        }
        float pl = il / tot;
        if (ir == 0.0 || (il > 0.0 && u < pl))
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return LT2_BAKE_NO_LAMP;
}

uint wf_lamp_bvh_draw_cell(vec3 c, float cell_r, float u, out float pdf)
{
    return wf_lamp_bvh_draw_cell_vis(c, cell_r,
        uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), 1u,
        uvec2(0u), uvec2(0u), u, pdf);
}

uint wf_pack_e6m10(float v)
{
    if (!(v > 0.0) || isnan(v) || isinf(v))
        return 0u;
    uint bits = floatBitsToUint(v);
    int e = int((bits >> 23u) & 0xFFu) - 96;
    if (e <= 0)
        return 0u;
    if (e >= 63)
        return 0xFFFFu;
    return (uint(e) << 10u) | ((bits >> 13u) & 0x3FFu);
}

float wf_unpack_e6m10(uint p)
{
    uint c = p & 0xFFFFu;
    if (c == 0u)
        return 0.0;
    return uintBitsToFloat((((c >> 10u) + 96u) << 23u) | ((c & 0x3FFu) << 13u));
}

bool wf_regir_cell_lookup(vec3 p, vec3 face, vec2 u_jit, uint count, out uint cell_base)
{
    cell_base = 0u;
    if (lt2_buffers[WF_BUF_REGIR].words[3u] != WF_REGIR_MAGIC ||
        lt2_buffers[WF_BUF_REGIR].words[7u] != count)
        return false;
    vec3 p_safe = p + face * 0.20;
    vec3 c0_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[0u],
        lt2_buffers[WF_BUF_REGIR].words[1u],
        lt2_buffers[WF_BUF_REGIR].words[2u]));
    vec3 f0 = (p_safe - c0_origin) * (1.0 / WF_REGIR_C0_CELL);
    if (all(greaterThanEqual(f0, vec3(0.0))) && all(lessThan(f0, vec3(16.0, 16.0, 8.0))))
    {
        // Tangent-plane jitter (orthogonal to face) erases cell boundaries without crossing walls.
        vec3 t1 = abs(face.z) < 0.9 ? normalize(cross(face, vec3(0.0, 0.0, 1.0)))
                                    : normalize(cross(face, vec3(1.0, 0.0, 0.0)));
        vec3 t2 = cross(face, t1);
        vec3 j = (t1 * (u_jit.x - 0.5) + t2 * (u_jit.y - 0.5)) * (0.35 * WF_REGIR_C0_CELL);
        vec3 fj = clamp((p_safe + j - c0_origin) * (1.0 / WF_REGIR_C0_CELL), vec3(0.0), vec3(15.999, 15.999, 7.999));
        uvec3 c = uvec3(fj);
        uint cid = c.x | (c.y << 4u) | (c.z << 8u);
        cell_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
        return true;
    }
    vec3 c1_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[4u],
        lt2_buffers[WF_BUF_REGIR].words[5u],
        lt2_buffers[WF_BUF_REGIR].words[6u]));
    vec3 f1 = (p_safe - c1_origin) * (1.0 / WF_REGIR_C1_CELL);
    if (all(greaterThanEqual(f1, vec3(0.0))) && all(lessThan(f1, vec3(16.0, 16.0, 8.0))))
    {
        vec3 t1 = abs(face.z) < 0.9 ? normalize(cross(face, vec3(0.0, 0.0, 1.0)))
                                    : normalize(cross(face, vec3(1.0, 0.0, 0.0)));
        vec3 t2 = cross(face, t1);
        vec3 j = (t1 * (u_jit.x - 0.5) + t2 * (u_jit.y - 0.5)) * (0.35 * WF_REGIR_C1_CELL);
        vec3 fj = clamp((p_safe + j - c1_origin) * (1.0 / WF_REGIR_C1_CELL), vec3(0.0), vec3(15.999, 15.999, 7.999));
        uvec3 c = uvec3(fj);
        uint cid = WF_REGIR_CELLS_PER_CASCADE + (c.x | (c.y << 4u) | (c.z << 8u));
        cell_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
        return true;
    }
    return false;
}

float wf_near_chance(uint at, uint k)
{
    uint below = 0u;
    for (uint m = 0u; m < LT2_BAKE_NEAR; m++)
    {
        uint word = wf_lamp_word(at + m), upto = word >> 16;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

uint wf_near_draw(uint at, float u, out float chance)
{
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = LT2_BAKE_NEAR / 2u; half_step > 0u; half_step >>= 1u)
    {
        uint upper = wf_lamp_word(at + slot + half_step - 1u) >> 16;
        if (upper <= scaled)
            slot += half_step;
    }
    uint word = wf_lamp_word(at + slot);
    uint lower = slot > 0u ? wf_lamp_word(at + slot - 1u) >> 16 : 0u;
    chance = float((word >> 16) - lower) * (1.0 / 65535.0);
    return word & 0xFFFFu;
}

// Arvo spherical-triangle solid-angle draw (matching lt2_bake_triangle_draw in lt2_bake.glsl).
// Transforms uniform xi into area-parameterized xi such that
//   s = sqrt(xi.x); y = c0 + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y)
// is distributed by solid angle seen from p. Returns the dimensionless density multiplier `drawn`
// so area density is `drawn / area` (returns 1.0 and leaves xi unchanged on fallback).
float wf_triangle_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi, bool quantize_unorm16)
{
    vec3 a = c0 - p, b = a + e1, c = a + e2;
    float la = length(a), lb = length(b), lc = length(c);
    if (la < 1.0e-5 || lb < 1.0e-5 || lc < 1.0e-5)
        return 1.0;
    a /= la;
    b /= lb;
    c /= lc;
    float triple = dot(a, cross(b, c));
    float omega = 2.0 * atan(abs(triple), 1.0 + dot(a, b) + dot(b, c) + dot(c, a));
    if (!(omega >= LT2_SOLID_ANGLE_MIN && omega <= LT2_SOLID_ANGLE_MAX))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    float part = xi.x * omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    float hit = dot(c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
        sum = 1.0;
    }
    vec2 xi_area = vec2(sum * sum, sum > 0.0 ? b2 / sum : 0.0);
    if (quantize_unorm16)
    {
        xi_area = floor(xi_area * 255.0 + 0.5) * (1.0 / 255.0);
        float sq = sqrt(xi_area.x);
        b1 = sq * (1.0 - xi_area.y);
        b2 = sq * xi_area.y;
    }
    xi = xi_area;
    vec3 point = c0 + e1 * b1 + e2 * b2, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// 2-triangle Arvo solid-angle draw for a parallelogram quad (c0, e1, e2): writes linear quad (u, v) back to xi
// (with optional unorm16 quantization matching wf_triangle_draw) so ReSTIR re-evaluation via pt_wf_lamp_fast
// reproduces the exact point with a unit Jacobian. Returns `drawn` so area density is `drawn / area`.
float wf_quad_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi, bool quantize_unorm16)
{
    vec3 v00 = c0 - p, v10 = v00 + e1, v01 = v00 + e2, v11 = v10 + e2;
    float l00 = length(v00), l10 = length(v10), l01 = length(v01), l11 = length(v11);
    if (l00 < 1.0e-5 || l10 < 1.0e-5 || l01 < 1.0e-5 || l11 < 1.0e-5)
        return 1.0;
    vec3 a00 = v00 / l00, a10 = v10 / l10, a01 = v01 / l01, a11 = v11 / l11;
    float omega0 = 2.0 * atan(abs(dot(a00, cross(a10, a01))), 1.0 + dot(a00, a10) + dot(a10, a01) + dot(a01, a00));
    float omega1 = 2.0 * atan(abs(dot(a11, cross(a01, a10))), 1.0 + dot(a11, a01) + dot(a01, a10) + dot(a10, a11));
    float omega = omega0 + omega1;
    if (!(omega >= LT2_SOLID_ANGLE_MIN && omega <= LT2_SOLID_ANGLE_MAX))
        return 1.0;
    float p0 = omega0 / omega;
    bool pick_t1 = xi.x >= p0;
    float ux = pick_t1 ? clamp((xi.x - p0) / max(1.0 - p0, 1.0e-12), 0.0, 1.0)
        : clamp(xi.x / max(p0, 1.0e-12), 0.0, 1.0);
    vec3 a = pick_t1 ? a11 : a00;
    vec3 b = pick_t1 ? a01 : a10;
    vec3 c = pick_t1 ? a10 : a01;
    float sub_omega = pick_t1 ? omega1 : omega0;
    if (!(sub_omega > 1.0e-7))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    float part = ux * sub_omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    vec3 sub_c0 = pick_t1 ? (c0 + e1 + e2) : c0;
    vec3 sub_e1 = pick_t1 ? -e1 : e1;
    vec3 sub_e2 = pick_t1 ? -e2 : e2;
    float hit = dot(sub_c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - sub_c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, sub_e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(sub_e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
    }
    vec2 uv = pick_t1 ? vec2(1.0 - b1, 1.0 - b2) : vec2(b1, b2);
    if (quantize_unorm16)
        uv = floor(uv * 255.0 + 0.5) * (1.0 / 255.0);
    xi = uv;
    vec3 point = c0 + e1 * uv.x + e2 * uv.y, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// Fast exact uniform area evaluation for triangle/quad/fixture lamps, exact still local lights.
// Always maps area-parameterized xi -> y with zero trig so ReSTIR temporal/spatial reuse has
// an exact unit shift Jacobian (= 1.0). Defers colour (w3) fetch until after backface/horizon
// culling and returns is_still + area_scale directly to eliminate duplicate buffer loads and divides.
// Evaluate spatially and temporally varying L_e(u, v, t) for an animated BSP shader_environment
// area emitter triangle at barycentrics (b1, b2) along (e1, e2). Zero cost for static lamps
// (guarded by (kind_word & LT2_BAKE_LAMP_ANIMATED) != 0u before calling).
vec3 pt_wf_lamp_animated_radiance(uint kind_word, float b1, float b2, vec3 col)
{
    uint prim_plus1 = kind_word >> LT2_BAKE_LAMP_KIND_BITS;
    if (prim_plus1 == 0u)
        return col;
    uint primitive = prim_plus1 - 1u;
    uint mesh = table.words[LT2_BAKE_HEADER + 1u] & (HIT_MESHES - 1u);
    uint record = mesh << 2u;
    uint attributes = table.words[record + 1u];
    if (attributes == 0u)
        return col;
    uint corners = table.words[record] + primitive * 3u;
    uint mat_word = table.words[table.words[record + 2u] + (primitive >> 1u)];
    uint material = (mat_word >> ((primitive & 1u) << 4u)) & 0xFFFFu;
    uint eat = HIT_EVALS + material * 32u;
    uint bits = table.words[eat + 1u];
    if ((bits & 15u) != 1u || (bits & (1u << 12u)) == 0u)
        return col;
    uint i0 = table.words[corners];
    uint i1_v = table.words[corners + 1u];
    uint i2_v = table.words[corners + 2u];
    vec2 uv0 = vec2(uintBitsToFloat(table.words[attributes + i0 * 6u]),
        uintBitsToFloat(table.words[attributes + i0 * 6u + 1u]));
    vec2 uv1 = vec2(uintBitsToFloat(table.words[attributes + i1_v * 6u]),
        uintBitsToFloat(table.words[attributes + i1_v * 6u + 1u]));
    vec2 uv2 = vec2(uintBitsToFloat(table.words[attributes + i2_v * 6u]),
        uintBitsToFloat(table.words[attributes + i2_v * 6u + 1u]));
    bool swapped = (kind_word & LT2_BAKE_LAMP_SWAPPED) != 0u;
    float w0 = max(1.0 - b1 - b2, 0.0);
    vec2 uv = swapped ? (w0 * uv0 + b2 * uv1 + b1 * uv2) : (w0 * uv0 + b1 * uv1 + b2 * uv2);
    uint frame = pass.owners.y + material * 8u;
    vec2 base_uv = uv + vec2(uintBitsToFloat(table.words[frame + 1u]),
        uintBitsToFloat(table.words[frame + 2u]));
    vec2 si_uv = base_uv * uintBitsToFloat(table.words[eat + 18u]);
    uint slot = min(table.words[eat + 7u], HIT_TEXTURES - 1u);
    vec4 i1 = textureLod(hit_textures[nonuniformEXT(slot)], si_uv, 0.0);
    vec3 primary = unpackUnorm4x8(table.words[frame + 3u]).zyx;
    vec3 secondary = unpackUnorm4x8(table.words[frame + 4u]).zyx;
    float plasma = unpackUnorm4x8(table.words[frame + 5u]).w;
    vec3 plasma_on = unpackUnorm4x8(table.words[eat + 20u]).zyx;
    vec3 plasma_off = unpackUnorm4x8(table.words[eat + 21u]).zyx;
    // Halo's exact self-illumination plasma band combiner (material.glsl lines 390-402)
    float a0 = clamp(plasma + 0.5 - i1.a, -1.0, 1.0);
    float b0 = clamp(i1.a + 0.5 - plasma, -1.0, 1.0);
    float a1 = clamp(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0), -1.0, 1.0);
    float a2 = clamp(a1 * a1, -1.0, 1.0);
    float band = a2 >= 0.5 ? clamp((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0), -1.0, 1.0) : 0.0;
    vec3 r1 = clamp(i1.r * primary + i1.g * secondary, -1.0, 1.0);
    vec3 plasma_color = clamp(plasma_on * band + plasma_off, -1.0, 1.0);
    vec3 live_s = clamp(plasma_color * i1.b + r1, 0.0, 1.0);
    vec3 live_lin = pow(live_s, vec3(2.2));
    float live_luma = wf_luminance(live_lin);
    if (!(live_luma > 1.0e-5))
        return vec3(0.0);
    // Normalize by analytical cycle-mean emission (still primary/secondary + plasma cycle average)
    // so time-averaged room illumination stays energy-conserving while waves/pulses move vividly.
    vec3 still_p = (table.words[frame + 6u] >> 24u) == 0xFFu
        ? unpackUnorm4x8(table.words[frame + 6u]).zyx : primary;
    vec3 still_s2 = (table.words[frame + 6u] >> 24u) == 0xFFu
        ? unpackUnorm4x8(table.words[frame + 7u]).zyx : secondary;
    vec3 base_lin = pow(clamp(still_p + still_s2 + plasma_off, 0.0, 1.0), vec3(2.2));
    vec3 peak_lin = pow(clamp(still_p + still_s2 + plasma_off + plasma_on, 0.0, 1.0), vec3(2.2));
    float pl_weight = any(greaterThan(plasma_on, vec3(1.0e-3))) ? 0.085 : 0.0;
    float mean_luma = max(wf_luminance(mix(base_lin, peak_lin, pl_weight)) * 0.55, 1.0e-3);
    float scale = clamp(live_luma / mean_luma, 0.0, 6.0);
    vec3 live_chroma = live_lin / live_luma;
    vec3 col_luma_v = vec3(wf_luminance(col));
    return mix(col * scale, col_luma_v * live_chroma * scale, 0.65);
}

vec3 pt_wf_lamp_fast_ex(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi,
    out vec3 y, out float density, out float bound, out bool is_still, out float area_scale)
{
    uint at = LT2_BAKE_LAMPS_AT + k * 16u;
    vec3 p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
    uint kind_word = wf_lamp_word(at + 3u);
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    area_scale = 1.0;
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        vec4 w1 = wf_lamp_vec4(at + 4u);
        vec3 e1 = w1.xyz;
        float area = w1.w;
        vec3 e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        vec3 facing = cross(e1, e2);
        vec3 rel = p - p0;
        if (dot(facing, rel) < -1.0e-5 * (is_quad ? area : 2.0 * area))
            return vec3(0.0);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return vec3(0.0);
        float inv_f = inversesqrt(f2);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return vec3(0.0);
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return vec3(0.0);
        }
        float b1_tri = 0.0, b2_tri = 0.0;
        if (is_quad)
        {
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        area_scale = max(area, 1.0e-12);
        density = 1.0 / area_scale;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return vec3(0.0);
        // Tame the bump-map shadow terminator at grazing angles to wall-mounted area lights
        // (Estevez/Chiang): when the lamp is strictly above the geometric face (fl > 0), blend
        // the perturbed bump normal smoothly toward flat_n as fl -> 0 so steep 2001 Xbox bump
        // grooves don't hard-clip into black salt-and-pepper acne beside recessed strip lights.
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return vec3(0.0);
        y = wf_offset(y, normal);
        vec3 col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
        {
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
            if (!(wf_luminance(col) > 0.0))
                return vec3(0.0);
        }
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        bound = wf_luminance(col) * fixture_fade * min(1.0, area / (LT2_BAKE_PI * d2_eff));
        return col * (fixture_fade * emitting * lit / (LT2_BAKE_PI * d2_eff));
    }
    uint index = wf_lamp_word(at + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

vec3 pt_wf_lamp_fast(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi, out vec3 y, out float density, out float bound)
{
    bool unused_still;
    float unused_area;
    return pt_wf_lamp_fast_ex(k, p, n, flat_n, xi, y, density, bound, unused_still, unused_area);
}

// Initial lamp candidate draw: uses Arvo spherical-triangle/quad solid-angle sampling for near or
// elongated light panels (writing exact area-parameterized coordinates back to xi so ReSTIR
// re-evaluation via pt_wf_lamp_fast keeps an exact unit Jacobian) and zero-trig uniform area
// sampling for distant lamps. When fast_arvo is true (converged playable pixels, prev_M >= 8),
// tightens the Arvo solid-angle trigger radius while staying 100% unbiased.
vec3 pt_wf_lamp_draw_ex(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi, bool quantize_unorm16,
    bool fast_arvo, out vec3 y, out float density, out float bound, out bool is_still, out float area_scale)
{
    uint at = LT2_BAKE_LAMPS_AT + k * 16u;
    vec3 p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
    uint kind_word = wf_lamp_word(at + 3u);
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    area_scale = 1.0;
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        vec4 w1 = wf_lamp_vec4(at + 4u);
        vec3 e1 = w1.xyz;
        float area = w1.w;
        vec3 e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        vec3 facing = cross(e1, e2);
        vec3 rel = p - p0;
        if (dot(facing, rel) < -1.0e-5 * (is_quad ? area : 2.0 * area))
            return vec3(0.0);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return vec3(0.0);
        float inv_f = inversesqrt(f2);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return vec3(0.0);
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return vec3(0.0);
        }
        vec3 mid = p0 + (e1 + e2) * (is_quad ? 0.5 : (1.0 / 3.0));
        float d2_mid = dot(mid - p, mid - p);
        float extent2;
        if (is_quad)
        {
            vec3 d0 = e1 + e2, d1 = e1 - e2;
            extent2 = max(dot(d0, d0), dot(d1, d1));
        }
        else
        {
            vec3 e3 = e2 - e1;
            extent2 = max(dot(e1, e1), max(dot(e2, e2), dot(e3, e3)));
        }
        float arvo_thresh = fast_arvo
            ? max(2.0 * max(area, 1.0e-6), 0.5 * extent2)
            : max(6.0 * max(area, 1.0e-6), 2.0 * extent2);
        float drawn = 1.0;
        float b1_tri = 0.0, b2_tri = 0.0;
        if (is_quad)
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_quad_draw(p0, e1, e2, area, p, xi, quantize_unorm16);
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_triangle_draw(p0, e1, e2, area, p, xi, quantize_unorm16);
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        area_scale = max(area, 1.0e-12);
        density = drawn / area_scale;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return vec3(0.0);
        // Tame the bump-map shadow terminator at grazing angles to wall-mounted area lights
        // (Estevez/Chiang): when the lamp is strictly above the geometric face (fl > 0), blend
        // the perturbed bump normal smoothly toward flat_n as fl -> 0 so steep 2001 Xbox bump
        // grooves don't hard-clip into black salt-and-pepper acne beside recessed strip lights.
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return vec3(0.0);
        y = wf_offset(y, normal);
        vec3 col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
        {
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
            if (!(wf_luminance(col) > 0.0))
                return vec3(0.0);
        }
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        bound = wf_luminance(col) * fixture_fade * min(1.0, area / (LT2_BAKE_PI * d2_eff));
        return col * (fixture_fade * emitting * lit / (LT2_BAKE_PI * d2_eff));
    }
    uint index = wf_lamp_word(at + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

vec3 pt_wf_lamp_draw(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi, bool quantize_unorm16,
    out vec3 y, out float density, out float bound)
{
    bool unused_still;
    float unused_area;
    return pt_wf_lamp_draw_ex(k, p, n, flat_n, xi, quantize_unorm16, false,
        y, density, bound, unused_still, unused_area);
}

float pt_lamp_target(PtVertex v, vec3 f, vec3 y, uint lamp)
{
    vec3 l = normalize(y - v.p);
    vec3 response = v.diffuse * pt_diffuse_share(v, l);
    uint kind = wf_lamp_word(LT2_BAKE_LAMPS_AT + lamp * 16u + 3u) & 255u;
    if (!pt_mirror(v) || kind == LT2_BAKE_LAMP_STILL)
    {
        float nl_ratio = 1.0;
        if ((kind & LT2_BAKE_LAMP_BASE_MASK) != LT2_BAKE_LAMP_STILL)
        {
            float fl = max(dot(v.face, l), 0.0);
            float nl = max(dot(v.n, l), 0.0);
            float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
            nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
        }
        PtVertex vs = v;
        vs.roughness = max(v.roughness, 0.25);
        response += pt_specular(vs, l) * nl_ratio;
    }
    return wf_luminance(f * response);
}

// ReSTIR DI selection target: floors GGX roughness to 0.15 so needle-sharp specular
// peaks don't hijack reservoirs or explode weights across bump-mapped neighbors.
// Actual shading still uses the exact surface roughness.
float pt_lamp_target_ris(PtVertex v, vec3 f, vec3 y, uint lamp)
{
    vec3 l = normalize(y - v.p);
    vec3 response = v.diffuse * pt_diffuse_share(v, l);
    uint kind = wf_lamp_word(LT2_BAKE_LAMPS_AT + lamp * 16u + 3u) & 255u;
    if (!pt_mirror(v) || kind == LT2_BAKE_LAMP_STILL)
    {
        PtVertex vs = v;
        vs.roughness = max(v.roughness, 0.15);
        response += pt_specular(vs, l);
    }
    return wf_luminance(f * response);
}
#endif

// ---------- suns + changing lights (exact match to lt2_pt.comp lines 164-232)
#ifdef WF_NEED_LIGHTS_DIRECT
#ifdef WF_NO_PRIMARY_VIS
#include "scene_records.glsl"
#endif
// Evaluate close-range-safe unshadowed irradiance for a changing light (point/spot/panel/line).
// Guards lt2_light_point against zero-length normalize NaNs, smoothly softens micro-normal
// bump-map terminators under point-blank combat lights (spherical/line angular spread), and
// applies a smooth C1 soft-knee above 16.0 so ultra-close blasts never flatten into binary
// {0, max} bump speckles or overwhelm RIS weights.
vec3 wf_eval_changing_irradiance(PtVertex v, Lt2Light l, Lt2LightMore m, vec2 u_uv, out vec3 q_out)
{
    int shape = int(l.axis.w + 0.5);
    bool glowing = (m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;

    vec3 nearest = lt2_light_nearest(l, v.p);
    vec3 to_c = nearest - v.p;
    float dc2 = dot(to_c, to_c);
    vec3 centre = l.position.xyz;
    vec3 q;
    if (dc2 <= 1.0e-8)
    {
        // Guard lt2_light_point's normalize(p - centre) against zero-length NaN when the
        // emitter center or line axis coincides with the shaded surface point.
        q = nearest + v.face * 0.02;
        dc2 = 4.0e-4;
    }
    else
    {
        q = lt2_light_point(l, m, centre, v.p, u_uv);
        if (any(isnan(q)) || any(isinf(q)))
            q = nearest + v.face * 0.02;
    }

    if (shape == LT2_LIGHT_POINT && (glowing || projectile || fp_self_light))
    {
        float h_above = dot(v.face, q - v.p);
        float min_h = glowing ? min(max(l.extent.x * 0.35, 0.06), 0.35) : 0.05;
        if (h_above < min_h)
        {
            float c_above = dot(v.face, l.position.xyz - v.p);
            if (c_above + max(l.extent.x, glowing ? 0.15 : 0.08) > 0.0)
                q += v.face * (min_h - h_above);
        }
    }
    q_out = q;

    vec3 n_eval = v.n;
    if (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE)
    {
        // Finite-emitter angular spread: as a close combat light (Needler impact, Sentinel
        // beam, charged Plasma Pistol) approaches a normal-mapped surface, blend v.n smoothly
        // toward v.face so steep bump valleys stay softly lit instead of hard-clipping to 0.
        float d_c = sqrt(max(dc2, 1.0e-8));
        float r_ang = max(l.extent.x, (fp_self_light || glowing || projectile) ? 0.45 : 0.30);
        float near_t = smoothstep(0.12, 0.80, r_ang / max(d_c, 1.0e-4));
        if (near_t > 0.0)
        {
            vec3 n_mix = mix(v.n, v.face, near_t * 0.80);
            float n_len2 = dot(n_mix, n_mix);
            n_eval = n_len2 > 1.0e-8 ? (n_mix * inversesqrt(n_len2)) : v.face;
        }
    }

    vec3 e = lt2_light_unshadowed(l, m, q, v.p, v.face, n_eval);
    if (any(isnan(e)) || any(isinf(e)))
        return vec3(0.0);
    if ((glowing || fp_self_light || projectile) && !(wf_luminance(e) > 0.0) &&
        (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE))
    {
        vec3 to_q = q - v.p;
        float dq2 = dot(to_q, to_q);
        if (dq2 > 1.0e-8 && dot(v.face, to_q) > 0.0)
        {
            vec3 n_fb = normalize(mix(n_eval, v.face, 0.85));
            e = lt2_light_unshadowed(l, m, q, v.p, v.face, n_fb);
            if (any(isnan(e)) || any(isinf(e)))
                return vec3(0.0);
        }
    }
    e = max(e, vec3(0.0));
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE))
    {
        // Smooth C1 soft-knee on raw per-light irradiance above 16.0 (asymptote 36.0)
        // so point-blank combat blasts keep smooth tonal rolloff without flattening
        // micro-normal gradients into a hard plateau or dominating RIS weights by 1000x.
        float e_lum = wf_luminance(e);
        if (e_lum > 16.0)
        {
            float ex = e_lum - 16.0;
            e *= (16.0 + ex / (1.0 + ex * (1.0 / 20.0))) / e_lum;
        }
    }
    return e;
}

#ifdef WF_NEED_RAY_OPS
bool wf_eval_changing_light(PtVertex v, vec3 origin, uint row, float sample_weight, bool primary,
    bool sampled, inout uint h, inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light)
{
    Lt2Light l = lt2_light_record(row);
    Lt2LightMore m = lt2_light_more(row);
    if (int(l.axis.w + 0.5) == LT2_LIGHT_SUN || (m.unlit != 0u && m.unlit == v.owner) ||
        (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return false;
    // Fast range-sphere reject before emitter lookup and light sampling.
    if (l.position.w > 0.0)
    {
        vec3 dl = v.p - l.position.xyz;
        float max_r = l.position.w + max(l.extent.x, 0.0) +
            (int(l.axis.w + 0.5) == LT2_LIGHT_LINE ? max(l.extent.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return false;
    }
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return false;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return false;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return false;
#endif
    vec3 q;
    vec3 e = wf_eval_changing_irradiance(v, l, m, wf_random_pair(h), q);
    vec3 to = q - origin;
    float d = length(to);
    if (!(wf_luminance(e) > 0.0) || !(d > 0.0))
        return false;
    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;
    float reach = (m.emitter != 0u || carried || projectile) ? d : d - max(l.extent.x, 0.0);
    if (reach > 0.0)
    {
        uint saved_mask = wf_ray_mask;
        if (fp_self_light)
            wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
        e *= wf_path_visible(origin, to / d, reach, v.cone,
            carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self_light ? v.owner : 0u),
            carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter);
        wf_ray_mask = saved_mask;
        if (!(wf_luminance(e) > 0.0))
            return false;
    }
    e *= sample_weight;
    vec3 dynamic_d = e * pt_diffuse_share(v, to / d);
    vec3 dynamic_s = vec3(0.0);
    if ((m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u && (!pt_mirror(v) || m.emitter == 0u))
    {
        // Crisp glossy reflections (roughness < 0.30) trace exact 3D combat glow meshes in wf_trace;
        // smoothly fade NEE emitter specular over [0.08, 0.30] so reflections never double-count.
        float emitter_spec = (primary && m.emitter != 0u) ? smoothstep(0.08, 0.30, v.roughness) : 1.0;
        if (emitter_spec > 0.0)
        {
            vec3 l_dir = to / d;
            float fl = max(dot(v.face, l_dir), 0.0);
            float nl = max(dot(v.n, l_dir), 0.0);
            float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
            float nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
            PtVertex vs = v;
            if (!primary)
                vs.roughness = max(v.roughness, 0.25);
            else if (sampled && sample_weight > 1.0 && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.0)
                vs.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.18);
            dynamic_s = e * pt_specular(vs, l_dir) * (emitter_spec * nl_ratio);
        }
    }
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        if (!primary)
        {
            float dlum = wf_luminance(v.diffuse * dynamic_d + dynamic_s);
            if (dlum > 12.0)
            {
                float s = 12.0 / dlum;
                dynamic_d *= s;
                dynamic_s *= s;
            }
        }
        else
        {
            if (sampled && sample_weight > 1.0)
            {
                float ddlum = wf_luminance(dynamic_d);
                if (ddlum > 16.0)
                    dynamic_d *= 16.0 / ddlum;
                float rough_t = smoothstep(0.10, 0.30, v.roughness);
                float tail_s_cap = clamp(max(mix(2.6, 1.4, rough_t), ddlum * 2.5), 0.08, 4.0);
                float dslum = wf_luminance(dynamic_s);
                if (dslum > tail_s_cap)
                    dynamic_s *= tail_s_cap / dslum;
            }
            if (lt2_first_person(v.owner))
            {
                float dslum = wf_luminance(dynamic_s);
                if (dslum > 2.2)
                    dynamic_s *= 2.2 / dslum;
            }
        }
    }
    diffuse += dynamic_d;
    specular += dynamic_s;
    if (primary && (own.seed.w & WF_FLAG_RR) == 0u && lt2_first_person(v.owner) &&
        (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        row >= LT2_LIGHT_ROW_CHANGING && (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u)
        weapon_light += vec2(wf_luminance(dynamic_d), wf_luminance(dynamic_s));
    return true;
}

// Fast early-rejecting target estimator for dynamic changing lights (shared by crowded-cell scan,
// stratified tail draws, and 8x8 spatial tail reuse). Fetches t0/t2/t3 first so out-of-range and
// back-facing lights skip t1, lt2_light_more, emitter lookup, and lt2_light_unshadowed completely.
float wf_changing_light_est(PtVertex v, PtVertex vs, bool glossy_est, uint row)
{
    int r = int(row);
    vec4 t0 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0);
    vec4 t2 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0);
    int shape = int(t2.w + 0.5);
    if (shape == LT2_LIGHT_SUN)
        return 0.0;
    vec4 t3 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0);
    float rad = max(t3.x, 0.0);
    if (t0.w > 0.0)
    {
        vec3 dl = v.p - t0.xyz;
        float max_r = t0.w + rad + (shape == LT2_LIGHT_LINE ? max(t3.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return 0.0;
    }
    if (shape != LT2_LIGHT_LINE && dot(v.face, t0.xyz - v.p) <= -rad)
        return 0.0;
    Lt2LightMore m = lt2_light_more(row);
    if ((m.unlit != 0u && m.unlit == v.owner) || (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return 0.0;
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return 0.0;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return 0.0;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return 0.0;
#endif
    vec4 t1 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0);
    Lt2Light l = Lt2Light(t0, t1, t2, t3);
    vec3 q0 = lt2_light_nearest(l, v.p);
    if (dot(v.face, q0 - v.p) <= 0.0 && l.extent.x > 0.0)
        q0 += v.face * l.extent.x;
    vec3 e0 = lt2_light_unshadowed(l, m, q0, v.p, v.face, v.n);
    if (!(wf_luminance(e0) > 0.0))
        return 0.0;
    vec3 resp = v.diffuse;
    if (glossy_est && (m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u)
    {
        vec3 to_q = q0 - v.p;
        float d2_q = dot(to_q, to_q);
        if (d2_q > 1.0e-12)
            resp += pt_specular(vs, to_q * inversesqrt(d2_q));
    }
    return wf_luminance(e0 * max(resp, vec3(0.05)));
}

void wf_direct_suns(PtVertex v, vec3 origin, bool primary, inout uint h, inout vec3 diffuse, inout vec3 specular)
{
    if (!primary && (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u)
        return;
    float cam_dist = length(pass.camera[0].xyz - v.p);
    // Clean face-aligned shadow-ray bias on world/terrain surfaces so grazing cliffs & hills
    // don't alternate between self-shadowing and full sunlight frame-to-frame (keep tight origin
    // on close-up 1P viewmodels).
    vec3 sun_origin = lt2_first_person(v.owner)
        ? origin
        : (v.p + v.face * max(v.owner == 0u ? 0.0015 : wf_lift(v.p), min(0.0008 * cam_dist, 0.12)));
    for (int s = 0; s < lt2_sun_count(); ++s)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 sun_axis = normalize(sun.axis.xyz);
        vec3 l_raw = lt2_sun_direction(s, wf_random_pair(h));
        // Reduce stochastic sun angular-disk jitter at extreme grazing angles so static terrain
        // and cliff edges stay temporally rock-solid instead of dipping below the horizon plane.
        float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
        float disk_w = smoothstep(0.02, 0.22, grazing_sun);
        vec3 l = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
        float nl = dot(v.n, l);
        float fl = dot(v.face, l);
        bool front_sun = v.foliage ? (fl >= 0.0) : (nl > 0.0 && fl > 0.0);
        bool back_sun = !front_sun && v.foliage;
        if (front_sun || back_sun)
        {
            float back_lift = (v.foliage && v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
            vec3 s_orig = front_sun ? sun_origin : (v.p - v.face * back_lift);
            vec3 sun_through = wf_visible(s_orig, l, lt2_sun_reach(sun), v.cone);
            if (v.foliage)
            {
                // Astra earth.comp:140 thin-walled chlorophyll subsurface transmission + grazing fill
                vec3 fol_lobe = vec3(0.225) + max(nl, 0.0) * 0.85 + max(-nl, 0.0) * vec3(0.57, 0.85, 0.39);
                diffuse += sun.colour.rgb * fol_lobe * sun_through * pt_diffuse_share(v, front_sun ? l : -l);
                if (nl > 0.0 && fl > 0.0)
                {
                    PtVertex vs = v;
                    if (!primary)
                        vs.roughness = max(v.roughness, 0.25);
                    vec3 sun_spec = sun.colour.rgb * nl * sun_through * pt_specular(vs, l);
                    if (!primary)
                    {
                        float ss_lum = wf_luminance(sun_spec);
                        if (ss_lum > 4.0)
                            sun_spec *= 4.0 / ss_lum;
                    }
                    specular += sun_spec;
                }
            }
            else
            {
                vec3 e = sun.colour.rgb * nl * sun_through;
                diffuse += e * pt_diffuse_share(v, l);
                PtVertex vs = v;
                if (!primary)
                    vs.roughness = max(v.roughness, 0.25);
                vec3 sun_spec = e * pt_specular(vs, l);
                if (!primary)
                {
                    float ss_lum = wf_luminance(sun_spec);
                    if (ss_lum > 4.0)
                        sun_spec *= 4.0 / ss_lum;
                }
                specular += sun_spec;
            }
        }
    }
}

// Primary suns + deterministic dominant changing lights, returning the tail RIS reservoir
// (dyn_row, dyn_W, dyn_t), canonicalized deterministic exclusion rows (dyn_det), and cell ID
// (dyn_cell = range.x, or 0xffffffffu when not in a crowded cell) for zero-lag 8x8 spatial reuse.
void wf_direct_suns_and_changing_det(PtVertex v, vec3 origin, inout uint h,
    inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light,
    out uint dyn_row, out float dyn_W, out float dyn_t, out uvec3 dyn_det, out uint dyn_cell)
{
    dyn_row = 0xffffffffu;
    dyn_W = 0.0;
    dyn_t = 0.0;
    dyn_det = uvec3(0xffffffffu);
    dyn_cell = 0xffffffffu;

    wf_direct_suns(v, origin, true, h, diffuse, specular);
    uvec2 range = lt2_lights_at(v.p);
    if (range.y == 0u)
        return;
    // Reference mode or small cells: enumerate every changing light deterministically (zero variance).
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    if (!playable || range.y <= 4u)
    {
        for (uint i = 0u; i < range.y; ++i)
            wf_eval_changing_light(v, origin, lt2_light_row(range.x + i), 1.0, true, false, h,
                diffuse, specular, weapon_light);
        return;
    }
    uint flashlight = lt2_changing_flashlight(range);
    if (flashlight != 0xffffffffu)
        wf_eval_changing_light(v, origin, flashlight, 1.0, true, false, h, diffuse, specular, weapon_light);

    // Crowded primary combat cells (>4 changing lights): scan up to 32 strongest lights + 4 stratified
    // tail draws, evaluate dominant lights deterministically via relative dominance budgeting (prioritizing
    // LT2_LIGHT_FLAG_GLOWING transient explosion lights into dyn_det ahead of dim static lamps), and
    // return the tail reservoir for unbiased same-frame 8x8 spatial reuse.
    uint top0_row = 0xffffffffu, top1_row = 0xffffffffu, top2_row = 0xffffffffu, res_row = 0xffffffffu;
    float top0_t = 0.0, top1_t = 0.0, top2_t = 0.0, res_t = 0.0, res_wsum = 0.0;
    float top0_p = 0.0, top1_p = 0.0, top2_p = 0.0;
    bool top0_glow = false, top1_glow = false, top2_glow = false;
    bool glossy_est = v.roughness < 0.50 && any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    PtVertex vs = v;
    vs.roughness = max(v.roughness, 0.20);
    uint scan = min(range.y, (own.seed.w & WF_FLAG_LIGHT_CDF) != 0u ? 6u : 32u);
    for (uint i = 0u; i < scan; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        if (row == flashlight)
            continue;
        float t_est = wf_changing_light_est(v, vs, glossy_est, row);
        if (!(t_est > 0.0))
            continue;
        bool is_glow = (lt2_light_flags(row) & LT2_LIGHT_FLAG_GLOWING) != 0u && t_est >= 0.004;
        float p_est = is_glow ? (t_est * 4.0) : t_est;
        uint drop_row = 0xffffffffu;
        float drop_t = 0.0;
        if (p_est > top0_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = top1_row; top2_t = top1_t; top2_p = top1_p; top2_glow = top1_glow;
            top1_row = top0_row; top1_t = top0_t; top1_p = top0_p; top1_glow = top0_glow;
            top0_row = row;      top0_t = t_est;  top0_p = p_est;  top0_glow = is_glow;
        }
        else if (p_est > top1_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = top1_row; top2_t = top1_t; top2_p = top1_p; top2_glow = top1_glow;
            top1_row = row;      top1_t = t_est;  top1_p = p_est;  top1_glow = is_glow;
        }
        else if (p_est > top2_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = row;      top2_t = t_est;  top2_p = p_est;  top2_glow = is_glow;
        }
        else
        {
            drop_row = row;      drop_t = t_est;
        }
        if (drop_row != 0xffffffffu && drop_t > 0.0)
        {
            res_wsum += drop_t;
            if (wf_random(h) * res_wsum < drop_t)
            {
                res_row = drop_row;
                res_t = drop_t;
            }
        }
    }
    // Unbiased 4-stratum CDF sampling over tail lights [scan, range.y) with irradiance-bounded weights.
    if (range.y > scan)
    {
        uint cdf = range.x + range.y;
        uint cdf_start = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + scan - 1u];
        uint cdf_end = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + range.y - 1u];
        if (cdf_end > cdf_start)
        {
            uint tail_mass = cdf_end - cdf_start;
            for (uint ts = 0u; ts < 4u; ++ts)
            {
                float u_stratum = (float(ts) + wf_random(h)) * 0.25;
                uint target_cdf = cdf_start + min(uint(u_stratum * float(tail_mass)), tail_mass - 1u);
                uint lo = scan, hi = range.y;
                while (lo < hi)
                {
                    uint mid = lo + ((hi - lo) >> 1u);
                    if (target_cdf < lt2_buffers[LT2_LISTS_BUFFER].words[cdf + mid])
                        hi = mid;
                    else
                        lo = mid + 1u;
                }
                if (lo >= range.y)
                    continue;
                uint before = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + lo - 1u];
                uint mass = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + lo] - before;
                if (mass == 0u)
                    continue;
                uint row = lt2_light_row(range.x + lo);
                if (row == flashlight)
                    continue;
                float t_est = wf_changing_light_est(v, vs, glossy_est, row);
                if (!(t_est > 0.0))
                    continue;
                float inv_p = min(float(tail_mass) / (4.0 * float(mass)), float(range.y - scan));
                float w_tail = min(t_est * inv_p, min(8.0 * t_est, 16.0));
                if (w_tail > 0.0 && !isinf(w_tail))
                {
                    res_wsum += w_tail;
                    if (wf_random(h) * res_wsum < w_tail)
                    {
                        res_row = row;
                        res_t = t_est;
                    }
                }
            }
        }
    }
    // Deterministic, shadow-independent dominance budgeting with capped relative thresholds so a
    // very bright nearby held weapon never demotes room/console lights into the 1-sample tail and
    // noisy shadow rays never flip dyn_det membership frame-to-frame across spatial neighbors.
    if (top0_row != 0xffffffffu)
    {
        if (top0_t >= 0.0005)
        {
            dyn_det.x = top0_row;
            wf_eval_changing_light(v, origin, top0_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top0_t;
            if (wf_random(h) * res_wsum < top0_t)
            {
                res_row = top0_row;
                res_t = top0_t;
            }
        }
    }
    if (top1_row != 0xffffffffu)
    {
        if (top1_glow || top1_t >= max(0.03, min(0.18 * top0_t, 0.25)))
        {
            dyn_det.y = top1_row;
            wf_eval_changing_light(v, origin, top1_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top1_t;
            if (wf_random(h) * res_wsum < top1_t)
            {
                res_row = top1_row;
                res_t = top1_t;
            }
        }
    }
    if (top2_row != 0xffffffffu)
    {
        if (top2_glow || top2_t >= max(0.08, min(0.30 * top0_t, 0.45)))
        {
            dyn_det.z = top2_row;
            wf_eval_changing_light(v, origin, top2_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top2_t;
            if (wf_random(h) * res_wsum < top2_t)
            {
                res_row = top2_row;
                res_t = top2_t;
            }
        }
    }
    // Canonicalize exclusion set so adjacent pixels swapping top0/top1 still match in spatial reuse.
    if (dyn_det.x > dyn_det.y) { uint tmp = dyn_det.x; dyn_det.x = dyn_det.y; dyn_det.y = tmp; }
    if (dyn_det.y > dyn_det.z) { uint tmp = dyn_det.y; dyn_det.y = dyn_det.z; dyn_det.z = tmp; }
    if (dyn_det.x > dyn_det.y) { uint tmp = dyn_det.x; dyn_det.x = dyn_det.y; dyn_det.y = tmp; }
    dyn_cell = range.x;
    if (res_row != 0xffffffffu && res_t > 0.0 && res_wsum > 0.0 && !isinf(res_wsum))
    {
        dyn_row = res_row;
        dyn_W = min(res_wsum / res_t, 16.0);
        dyn_t = res_t;
    }
}

void wf_direct_suns_and_changing(PtVertex v, vec3 origin, inout uint h, bool primary,
    inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light)
{
    if (primary)
    {
        uint dyn_row, dyn_cell;
        float dyn_W, dyn_t;
        uvec3 dyn_det;
        wf_direct_suns_and_changing_det(v, origin, h, diffuse, specular, weapon_light,
            dyn_row, dyn_W, dyn_t, dyn_det, dyn_cell);
        if (dyn_row != 0xffffffffu && dyn_W > 0.0 && dyn_W * dyn_t >= 0.001)
            wf_eval_changing_light(v, origin, dyn_row, dyn_W, true, true, h, diffuse, specular, weapon_light);
        return;
    }
#ifndef WF_SECONDARY_HAS_SUN
#define WF_SECONDARY_HAS_SUN true
#endif
#ifndef WF_SECONDARY_HAS_CHANGING
#define WF_SECONDARY_HAS_CHANGING true
#endif
    if (WF_SECONDARY_HAS_SUN)
        wf_direct_suns(v, origin, false, h, diffuse, specular);
    if (!WF_SECONDARY_HAS_CHANGING)
        return;
    uvec3 range_ex = lt2_lights_at_ex(v.p);
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
        return;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    // Let lanes with different list lengths shade together. Cells with 2+
    // changing lights evaluate the nearby flashlight first, then draw once
    // from the alias table or CDF (built for all count >= 1). Keep the draw
    // inside the loop because evaluating the flashlight can advance h.
    bool draw = playable && range.y > 1u;
    uint flashlight = 0xffffffffu;
    if (draw && dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
        flashlight = lt2_changing_flashlight(range);
    uint count = draw ? (flashlight != 0xffffffffu ? 2u : 1u) : range.y;
    for (uint i = 0u; i < count; ++i)
    {
        uint row;
        float weight = 1.0;
        bool sampled = draw && i + 1u == count;
        if (!draw)
            row = lt2_light_row(range.x + i);
        else if (!sampled)
            row = flashlight;
        else
        {
            float probability;
            row = lt2_sample_changing_fast(range_ex, wf_next(h), probability);
            if (row == 0xffffffffu || !(probability > 0.0))
                break;
            weight = 1.0 / probability;
        }
        wf_eval_changing_light(v, origin, row, weight, false, sampled, h, diffuse, specular, weapon_light);
    }
}
#endif
#endif

// ---------- Unified ReSTIR DI (static lamps + changing/combat lights + suns in one reservoir)
#ifdef WF_NEED_UNIFIED_DI
#ifndef WF_EMITTER_OBJECT
#define WF_EMITTER_OBJECT 0x80000000u
#endif
#define WF_UEV_FLAG_ALLOW_SPEC    1u
#define WF_UEV_FLAG_TRANSIENT     2u
#define WF_UEV_FLAG_BACK_FOLIAGE  4u
#define WF_UEV_FLAG_FP_SELF       8u
#define WF_UEV_FLAG_STILL_LAMP    16u

struct WfUnifiedEval
{
    vec3 e;          // unshadowed E / pi at v.p (identical units across all 3 light classes)
    vec3 l_dir;      // unit direction from v.p toward emitter
    vec3 y_or_dir;   // world point y (STATIC/CHANGING) or unit ray direction (SUN)
    float target;    // RIS target p_hat = lum(e * BRDF_ris)
    float bound;     // irradiance bound in E/pi units for firefly capping
    float reach;     // CHANGING: <0 means full distance d, >=0 means emitter radius; SUN: sun reach
    uvec3 skip;      // shadow ray skip owners (CHANGING)
    uint emitter;    // shadow ray emitter skip (CHANGING)
    uint flags;      // WF_UEV_FLAG_*
};

WfUnifiedEval wf_unified_eval_zero()
{
    WfUnifiedEval ev;
    ev.e = vec3(0.0);
    ev.l_dir = vec3(0.0);
    ev.y_or_dir = vec3(0.0);
    ev.target = 0.0;
    ev.bound = 0.0;
    ev.reach = 0.0;
    ev.skip = uvec3(0u);
    ev.emitter = 0u;
    ev.flags = 0u;
    return ev;
}

// Candidate selection, reuse and final shading must see the same lobe.
// A stochastic reservoir weight crossing 1 must never change the material.
vec3 wf_unified_specular(PtVertex v, vec3 l_dir, uint cls, bool still_lamp, bool has_emitter)
{
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
        return vec3(0.0);
    float scale = (cls == WF_DI_CLASS_CHANGING && has_emitter) ? smoothstep(0.08, 0.30, v.roughness)
        : (cls == WF_DI_CLASS_STATIC && !still_lamp) ? smoothstep(0.03, 0.12, v.roughness) : 1.0;
    if (scale == 0.0)
        return vec3(0.0);
    // Decouple diffuse bump-terminator wrap (lit) from GGX specular so bump ridges with tiny
    // nl = dot(v.n, l_dir) never amplify GGX by lit / nl (~20x).
    if ((cls == WF_DI_CLASS_STATIC && !still_lamp) || cls == WF_DI_CLASS_CHANGING)
    {
        float fl = max(dot(v.face, l_dir), 0.0);
        float nl = max(dot(v.n, l_dir), 0.0);
        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
        scale *= min(nl / max(lit, 1.0e-6), 1.0);
        if (scale == 0.0)
            return vec3(0.0);
    }
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.0)
    {
        if (cls == WF_DI_CLASS_STATIC)
            v.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.16);
        else if (cls == WF_DI_CLASS_CHANGING)
            v.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.18);
    }
    return pt_specular(v, l_dir) * scale;
}

float wf_unified_target(PtVertex v, vec3 e, vec3 l_dir, bool allow_spec, bool back_foliage,
    uint cls, bool still_lamp, bool has_emitter)
{
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
        return wf_luminance(e * v.diffuse);
    vec3 response = v.diffuse * pt_diffuse_share(v, back_foliage ? -l_dir : l_dir);
    if (allow_spec && !back_foliage)
        response += wf_unified_specular(v, l_dir, cls, still_lamp, has_emitter);
    return wf_luminance(e * response);
}

// Evaluate a static lamp k in exact E/pi units (area-integrated so shift Jacobian in u_uv is 1.0),
// also returning pre-evaluated diff_share and spec_brdf so Stage 1B shades without computing GGX twice.
bool wf_unified_eval_static_shaded(PtVertex v, uint k, uint lamp_count, vec2 u_uv,
    out WfUnifiedEval ev, out vec3 diff_share, out vec3 spec_brdf)
{
    ev = wf_unified_eval_zero();
    diff_share = vec3(0.0);
    spec_brdf = vec3(0.0);
    if (k >= lamp_count)
        return false;
    vec3 y;
    float density, bound, area_scale;
    bool is_still;
    vec3 f = pt_wf_lamp_fast_ex(k, v.p, v.n, v.face, u_uv, y, density, bound, is_still, area_scale);
    if (!(density > 0.0) || !(wf_luminance(f) > 0.0))
        return false;
    vec3 to_l = y - v.p;
    float d2 = dot(to_l, to_l);
    if (!(d2 > 1.0e-12))
        return false;
    vec3 e = f * area_scale;
    vec3 l_dir = to_l * inversesqrt(d2);
    bool allow_spec = !pt_mirror(v) || is_still;
    float t;
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
    {
        diff_share = vec3(1.0);
        spec_brdf = vec3(0.0);
        t = wf_luminance(e * v.diffuse);
    }
    else
    {
        diff_share = pt_diffuse_share(v, l_dir);
        spec_brdf = allow_spec ? wf_unified_specular(v, l_dir, WF_DI_CLASS_STATIC, is_still, false) : vec3(0.0);
        t = wf_luminance(e * (v.diffuse * diff_share + spec_brdf));
    }
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;
    ev.e = e;
    ev.l_dir = l_dir;
    ev.y_or_dir = y;
    ev.target = t;
    ev.bound = bound;
    ev.flags = (allow_spec ? WF_UEV_FLAG_ALLOW_SPEC : 0u) | (is_still ? WF_UEV_FLAG_STILL_LAMP : 0u);
    return true;
}

bool wf_unified_eval_static(PtVertex v, uint k, uint lamp_count, vec2 u_uv, out WfUnifiedEval ev)
{
    vec3 unused_d, unused_s;
    return wf_unified_eval_static_shaded(v, k, lamp_count, u_uv, ev, unused_d, unused_s);
}

#ifdef WF_NEED_LIGHTS_DIRECT
// Keep the two contributions that define the sampling density. Re-evaluating
// either lobe after selection could give the winner a different response.
bool wf_unified_eval_changing(PtVertex v, uint row, uint exclude_flashlight, vec2 u_uv,
    out WfUnifiedEval ev, out vec3 diffuse, out vec3 specular)
{
    ev = wf_unified_eval_zero();
    if (row == 0xffffffffu || row == exclude_flashlight)
        return false;
    int r = int(row);
    vec4 t0 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0);
    vec4 t2 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0);
    int shape = int(t2.w + 0.5);
    if (shape == LT2_LIGHT_SUN)
        return false;
    vec4 t3 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0);
    if (t0.w > 0.0)
    {
        vec3 dl = v.p - t0.xyz;
        float max_r = t0.w + max(t3.x, 0.0) +
            (shape == LT2_LIGHT_LINE ? max(t3.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return false;
    }
    if (shape != LT2_LIGHT_LINE && dot(v.face, t0.xyz - v.p) + max(t3.x, 0.15) <= 0.0)
        return false;
    Lt2LightMore m = lt2_light_more(row);
    if ((m.unlit != 0u && m.unlit == v.owner) || (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return false;
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return false;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return false;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return false;
#endif
    vec4 t1 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0);
    Lt2Light l = Lt2Light(t0, t1, t2, t3);
    bool glowing = (m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u;
    vec3 q;
    vec3 e = wf_eval_changing_irradiance(v, l, m, u_uv, q);
    float e_lum = wf_luminance(e);
    vec3 to_l = q - v.p;
    float d2 = dot(to_l, to_l);
    if (!(e_lum > 0.0) || !(d2 > 1.0e-12))
        return false;
    vec3 l_dir = to_l * inversesqrt(d2);
    bool allow_spec = (m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u && (!pt_mirror(v) || m.emitter == 0u);
    diffuse = e * pt_diffuse_share(v, l_dir);
    if (any(isnan(diffuse)) || any(isinf(diffuse)))
        diffuse = vec3(0.0);
    diffuse = max(diffuse, vec3(0.0));
    specular = allow_spec ? e * wf_unified_specular(v, l_dir, WF_DI_CLASS_CHANGING, false, m.emitter != 0u)
                          : vec3(0.0);
    if (any(isnan(specular)) || any(isinf(specular)))
        specular = vec3(0.0);
    specular = max(specular, vec3(0.0));
    float t = wf_luminance(diffuse + specular);
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;

    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;

    ev.y_or_dir = q;
    ev.target = t;
    ev.reach = (m.emitter != 0u || carried || projectile) ? -1.0 : max(l.extent.x, 0.0);
    ev.skip = carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self_light ? v.owner : 0u);
    ev.emitter = carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter;
    ev.flags = (glowing || projectile ? WF_UEV_FLAG_TRANSIENT : 0u) |
               (fp_self_light ? WF_UEV_FLAG_FP_SELF : 0u);
    return true;
}
#endif

// Evaluate a sun s in exact E/pi units.
bool wf_unified_eval_sun(PtVertex v, uint s, vec2 u_uv, out WfUnifiedEval ev)
{
    ev.e = vec3(0.0);
    ev.l_dir = vec3(0.0);
    ev.y_or_dir = vec3(0.0);
    ev.target = 0.0;
    ev.bound = 0.0;
    ev.reach = 0.0;
    ev.skip = uvec3(0u);
    ev.emitter = 0u;
    ev.flags = 0u;
    if (s >= uint(max(lt2_sun_count(), 0)))
        return false;
    Lt2Light sun = lt2_sun(int(s));
    vec3 sun_axis = normalize(sun.axis.xyz);
    vec3 l_raw = lt2_sun_direction(int(s), u_uv);
    float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
    float disk_w = smoothstep(0.02, 0.22, grazing_sun);
    vec3 l_dir = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
    float nl = dot(v.n, l_dir);
    float fl = dot(v.face, l_dir);
    vec3 e = vec3(0.0);
    bool back_foliage = false;
    if (nl > 0.0 && fl > 0.0)
    {
        e = sun.colour.rgb * nl;
    }
    else if (v.foliage && nl < 0.0 && fl < 0.0)
    {
        e = sun.colour.rgb * (-nl * 0.35);
        back_foliage = true;
    }
    else
        return false;
    if (!(wf_luminance(e) > 0.0))
        return false;
    bool allow_spec = !back_foliage;
    float t = wf_unified_target(v, e, l_dir, allow_spec, back_foliage, WF_DI_CLASS_SUN, false, false);
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;
    ev.e = e;
    ev.l_dir = l_dir;
    ev.y_or_dir = l_dir;
    ev.target = t;
    ev.bound = max(wf_luminance(sun.colour.rgb), 1.0);
    ev.reach = lt2_sun_reach(sun);
    ev.flags = (allow_spec ? WF_UEV_FLAG_ALLOW_SPEC : 0u) |
               (back_foliage ? WF_UEV_FLAG_BACK_FOLIAGE : 0u);
    return true;
}

// Only emitters with a persistent sampling domain can cross pixels or frames.
bool wf_eval_persistent(PtVertex v, uint cls, uint index, uint count, vec2 uv, out WfUnifiedEval ev)
{
    if (cls == WF_DI_CLASS_STATIC)
        return wf_unified_eval_static(v, index, count, uv, ev);
    if (cls == WF_DI_CLASS_SUN)
        return wf_unified_eval_sun(v, index, uv, ev);
    ev = wf_unified_eval_zero();
    return false;
}

#ifdef WF_NEED_RAY_OPS
// Only this traversal can certify visibility in persistent history. Keep
// owner exclusions and mask changes in the changing-light pass.
vec3 wf_persistent_visible(PtVertex v, vec3 origin, uint cls, WfUnifiedEval ev)
{
    vec3 vis_origin = origin;
    vec3 vis_dir;
    float vis_reach;
    if (cls == WF_DI_CLASS_SUN)
    {
        float cam_dist = length(pass.camera[0].xyz - v.p);
        vis_origin = (ev.flags & WF_UEV_FLAG_BACK_FOLIAGE) != 0u
            ? (v.p - v.face * wf_lift(v.p))
            : (lt2_first_person(v.owner)
                ? origin
                : (origin + v.face * min(v.owner == 0u ? (0.0005 + 1.0e-4 * cam_dist) : 0.002, 0.004)));
        vis_dir = ev.y_or_dir;
        vis_reach = ev.reach;
    }
    else
    {
        vec3 to = ev.y_or_dir - origin;
        float d = length(to);
        if (!(d > 0.0))
            return vec3(0.0);
        vis_dir = to / d;
        vis_reach = d;
    }
    return wf_visible(vis_origin, vis_dir, vis_reach, v.cone);
}

vec3 wf_changing_visible(PtVertex v, vec3 origin, WfUnifiedEval ev)
{
    vec3 to = ev.y_or_dir - origin;
    float d = length(to);
    if (!(d > 0.0))
        return vec3(0.0);
    float reach = ev.reach < 0.0 ? d : (d - ev.reach);
    if (!(reach > 0.0))
        return vec3(1.0);
    uint saved_mask = wf_ray_mask;
    if ((ev.flags & WF_UEV_FLAG_FP_SELF) != 0u)
        wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
    vec3 through = wf_path_visible(origin, to / d, reach, v.cone, ev.skip, ev.emitter);
    wf_ray_mask = saved_mask;
    return through;
}
#endif
#endif

// ---------- secondary hit shading (shared by shade_bsp & shade_model)
#ifdef WF_NEED_SECONDARY_SHADE
#ifndef WF_SECONDARY_BUDGET
#define WF_SECONDARY_BUDGET 1
#endif

// The default BSP sampler draws once from each half of the mixture. The
// global draw preserves support for lights absent from the nearby list.
bool wf_secondary_near_draw(bool paired, int draw, inout uint h)
{
    return paired ? draw == 0 : wf_random(h) < 0.5;
}

// The reservoir's mean weight estimates unshadowed luminance. Randomize
// visibility work for dim samples and compensate surviving rays. This
// preserves the expected signal even below the old hard cutoff.
float wf_secondary_shadow_probability(float mean_weight)
{
    return clamp(mean_weight / 0.004, 0.01, 1.0);
}

void wf_secondary_static_lamps(PtVertex v, vec3 origin, inout uint h, int candidates, bool paired, bool glossy_b2,
    out vec3 diffuse, out vec3 specular, out uint winner)
{
    diffuse = vec3(0.0);
    specular = vec3(0.0);
    winner = LT2_BAKE_NO_LAMP;
    uint count = wf_lamp_word(0u);
    float total = wf_lamp_float(2u);
    if (count == 0u || !(total > 0.0))
        return;
    uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u, near_at = 0u;
    bool use_bvh = false;
    bool use_grid_near = false;
    bool near = false;
    if ((own.seed.w & WF_FLAG_LAMP_GRID) != 0u)
    {
        if (wf_lamp_bvh_ready(count))
            use_bvh = true;
        else
        {
            near = wf_grid_near_list(v.p + v.face * 0.15, count, near_at);
            use_grid_near = near;
        }
    }
    // Sunlit outdoor bounce hits whose underground facility lamps contribute < 2.5% of
    // local sun irradiance skip all static-lamp draws and the secondary static shadow ray.
    if (use_bvh && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && lt2_sun_count() > 0)
    {
        Lt2Light s0 = lt2_sun(0);
        float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
        float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.025;
        if (sun_floor > 0.01)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < max(sun_floor, 0.015))
                return;
        }
    }
    if (!use_bvh && !near && (own.seed.w & WF_FLAG_LAMP_GRID) == 0u)
        near = wf_near_list(v.triangle, count, near_at);
#ifdef WF_USE_PT_SECONDARY
    bool secondary = !use_bvh && pt_secondary_key != 0u;
    uvec3 ids = secondary ? pt_secondary_ids(count) : uvec3(0u);
    bool use_ids = (own.read.w & 1) != 0 && any(notEqual(ids, uvec3(0u)));
    float original_share = 1.0 - dot(vec3(notEqual(ids, uvec3(0u))), vec3(1.0 / 6.0));
#endif
    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    uint chosen_k = LT2_BAKE_NO_LAMP;
    float u0_bvh = use_bvh ? wf_random(h) : 0.0;
    uint regir_base = 0u;
    bool use_regir_bounce = use_bvh && wf_regir_cell_lookup(v.p, v.face, wf_random_pair(h), count, regir_base);
    uint regir_stride = use_regir_bounce ? max(WF_REGIR_SLOTS / uint(max(candidates, 1)), 1u) : 1u;
    uint regir_start = use_regir_bounce ? (uint(u0_bvh * float(regir_stride)) % regir_stride) : 0u;
    for (int m = 0; m < candidates; ++m)
    {
        uint k;
        float listed = 0.0;
        bool lookup = false;
        if (use_regir_bounce)
        {
            uint rslot = (regir_start + uint(m) * regir_stride) & (WF_REGIR_SLOTS - 1u);
            uint rword = lt2_buffers[WF_BUF_REGIR].words[regir_base + rslot];
            uint rk = rword & 0xFFFFu;
            k = rk == 0xFFFFu ? LT2_BAKE_NO_LAMP : rk;
            listed = wf_unpack_e6m10(rword >> 16u);
        }
        else if (use_bvh)
        {
            float u_bvh = fract(u0_bvh + float(m) / float(candidates));
            k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, listed);
        }
        else
        {
#ifdef WF_USE_PT_SECONDARY
        uint id = 0u;
        if (use_ids)
        {
            uint slot = uint(wf_random(h) * 6.0);
            if (slot < 3u)
                id = ids[slot];
        }
        if (id != 0u)
        {
            k = id - 1u;
            lookup = near;
        }
        else
#endif
        if (near && wf_secondary_near_draw(paired, m, h))
            k = use_grid_near ? wf_grid_near_draw(near_at, wf_random(h), listed) : wf_near_draw(near_at, wf_random(h), listed);
        else
        {
            uint bucket = min(uint(wf_random(h) * float(count)), count - 1u);
            k = wf_random(h) < wf_lamp_float(alias_at + 2u * bucket) ? bucket :
                wf_lamp_word(alias_at + 2u * bucket + 1u);
            lookup = near;
        }
        }
        if (k >= count)
            continue;
        vec2 xi = wf_random_pair(h);
        vec3 y;
        float density, bound;
#ifdef WF_SECONDARY_FAST_LAMP
        vec3 f = pt_wf_lamp_fast(k, v.p, v.n, v.face, xi, y, density, bound);
#else
        vec3 f = pt_wf_lamp_draw(k, v.p, v.n, v.face, xi, false, y, density, bound);
#endif
        float f_lum = wf_luminance(f);
        float target = f_lum > 0.0 ? pt_lamp_target(v, f, y, k) : 0.0;
        if (!(target > 0.0) || !(density > 0.0) || isinf(target))
            continue;
        float chance;
        if (use_bvh)
            chance = listed;
        else
        {
            if (lookup)
                listed = use_grid_near ? wf_grid_near_chance(near_at, k) : wf_near_chance(near_at, k);
            float powered = wf_lamp_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
            chance = near ? 0.5 * (powered + listed) : powered;
#ifdef WF_USE_PT_SECONDARY
            if (use_ids)
                chance = original_share * chance + dot(vec3(equal(ids, uvec3(k + 1u))), vec3(1.0 / 6.0));
#endif
        }
        float q = chance * density;
        float brdf_ratio = target / max(f_lum, 1.0e-12);
        // Bound secondary RIS weight by irradiance in playable mode (never divide by tiny chance,
        // which injected 100x fireflies into SHaRC voxels and flashed walls behind panels).
        float max_w = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
            ? min(16.0 * bound, 32.0)
            : (bound * min(brdf_ratio, 8.0)) / max(chance, 1.0e-6);
        float weight = q > 0.0 ? min(target / q, max_w) : 0.0;
        if (!(weight > 0.0) || isinf(weight))
            continue;
        sum += weight;
        if (wf_random(h) * sum < weight)
        {
            chosen_target = target;
            chosen_f = f;
            chosen_y = y;
            chosen_k = k;
        }
    }
    if (!(chosen_target > 0.0))
        return;
    if (paired)
    {
        float keep = wf_secondary_shadow_probability(sum / float(candidates));
        if (keep < 1.0)
        {
            if (wf_random(h) >= keep)
                return;
            sum /= keep;
        }
    }
    else if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && sum < 0.00025 * float(candidates))
        return;
    vec3 ray = chosen_y - origin;
    float length_to = length(ray);
    if (!(length_to > 0.0))
        return;
    vec3 e = chosen_f * (sum / (float(candidates) * chosen_target)) *
        wf_visible(origin, ray / length_to, length_to, v.cone);
    vec3 to_l = chosen_y - v.p;
    if (dot(to_l, to_l) > 0.0)
    {
        vec3 l = normalize(to_l);
        diffuse = e * pt_diffuse_share(v, l);
        uint kind = wf_lamp_word(LT2_BAKE_LAMPS_AT + chosen_k * 16u + 3u) & 255u;
        if (!pt_mirror(v) || kind == LT2_BAKE_LAMP_STILL)
        {
            float lamp_spec = (glossy_b2 && kind != LT2_BAKE_LAMP_STILL && v.roughness < 0.08)
                ? smoothstep(0.0, 0.08, v.roughness) : 1.0;
            if (lamp_spec > 0.0)
            {
                float nl_ratio = 1.0;
                if ((kind & LT2_BAKE_LAMP_BASE_MASK) != LT2_BAKE_LAMP_STILL)
                {
                    float fl = max(dot(v.face, l), 0.0);
                    float nl = max(dot(v.n, l), 0.0);
                    float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
                    nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
                }
                PtVertex vs = v;
                vs.roughness = max(v.roughness, 0.25);
                specular = e * pt_specular(vs, l) * (lamp_spec * nl_ratio);
            }
        }
        if (any(isnan(diffuse)) || any(isinf(diffuse)))
            diffuse = vec3(0.0);
        if (any(isnan(specular)) || any(isinf(specular)))
            specular = vec3(0.0);
        if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            float spec_lum = wf_luminance(specular);
            if (spec_lum > 2.0)
                specular *= 2.0 / spec_lum;
            float rad_lum = wf_luminance(v.diffuse * diffuse + specular);
            if (rad_lum > 4.5)
            {
                float scale = 4.5 / rad_lum;
                diffuse *= scale;
                specular *= scale;
            }
        }
        winner = chosen_k;
    }
}

#ifdef WF_USE_SHARC
// Resolve or claim the bucket per lane, then combine coherent samples in
// sharc_add_sample without serializing the subgroup over distinct voxels.
void wf_sharc_accumulate(vec3 p, vec3 face, vec3 cam_pos, vec3 radiance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)) || any(lessThan(radiance, vec3(0.0))))
        return;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(cam_pos)) || any(isinf(cam_pos)))
        return;

    vec3 rad = min(radiance, vec3(SHARC_MAX_RADIANCE));
    uvec3 key = sharc_hash_key(p, face, cam_pos);

    uint slot = 0xFFFFFFFFu;
    uint first_empty = SHARC_PROBE_LIMIT;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
        uint at = bucket * SHARC_WORDS_PER_BUCKET;
        uint k0 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 0u], 0u);
        if (k0 == 0u)
        {
            if (first_empty == SHARC_PROBE_LIMIT)
                first_empty = probe;
            continue;
        }
        if (k0 == key.x)
        {
            uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 1u], 0u);
            if (k1 == key.y)
            {
                slot = at;
                break;
            }
            if (k1 == 0u)
                return;
        }
    }

    if (slot == 0xFFFFFFFFu)
    {
        for (uint probe = first_empty; probe < SHARC_PROBE_LIMIT; ++probe)
        {
            uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
            uint at = bucket * SHARC_WORDS_PER_BUCKET;
            uint prev = atomicCompSwap(lt2_buffers[SHARC_BUF].words[at + 0u], 0u, key.x);
            if (prev == 0u)
            {
                atomicExchange(lt2_buffers[SHARC_BUF].words[at + 1u], key.y);
                slot = at;
                break;
            }
            if (prev == key.x)
            {
                uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 1u], 0u);
                if (k1 == key.y)
                {
                    slot = at;
                    break;
                }
                if (k1 == 0u)
                    return;
            }
        }
    }

    if (slot != 0xFFFFFFFFu)
        sharc_add_sample(slot, rad);
}
#endif

void wf_shade_secondary_vertex(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool spec_capture, float hit_t,
    float ray_cone_y)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    float em_w = delta ? 1.0 : (specular_path ? (1.0 - smoothstep(0.03, 0.12, sqrt(max(ray_cone_y, 0.0)))) : 0.0);
#ifdef WF_HAVE_FP16
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);
#endif
    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    uint winner;
#ifdef WF_HAVE_FP16
    bool want_glossy_b2 = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.owner == 0u && specular_path && !sharc_eligible &&
        v.roughness < 0.15 && any(greaterThan(max(v.f0, v.f90), vec3(0.05))) &&
        wf_luminance(vec3(pw_h) * vec3(rt_h) * max(v.f0, v.f90)) >= 0.008;
#else
    bool want_glossy_b2 = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.owner == 0u && specular_path && !sharc_eligible &&
        v.roughness < 0.15 && any(greaterThan(max(v.f0, v.f90), vec3(0.05))) &&
        wf_luminance(primary_weight * ray_through * max(v.f0, v.f90)) >= 0.008;
#endif
    bool playable_bounce = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && !delta;
    int candidates = playable_bounce && lt2_sun_count() > 0 ? 2 : 4;
    bool paired = false;
#ifdef WF_USE_PT_SECONDARY
    if ((own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
    {
        pt_secondary_receiver(v.triangle, v.v);
        candidates = pt_secondary_key != 0u ? max(own.read.z, 1) : 4;
    }
    else
    {
        pt_secondary_key = 0u;
        paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
        if (paired)
            candidates = 2;
    }
#else
    paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
    if (paired)
        candidates = 2;
#endif
    wf_secondary_static_lamps(v, origin, h, candidates, paired, want_glossy_b2, diffuse, specular, winner);
#ifdef WF_USE_PT_SECONDARY
    if (pt_secondary_key != 0u && winner != LT2_BAKE_NO_LAMP)
        pt_secondary_record(winner, wf_luminance(v.diffuse * diffuse + specular));
#endif
    vec2 unused_wl = vec2(0.0);
    wf_direct_suns_and_changing(v, origin, h, false, diffuse, specular, unused_wl);

#ifdef WF_HAVE_FP16
    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    // View-independent diffuse radiance for SHaRC accumulation (never poison diffuse cache voxels
    // with view-dependent glossy specular highlights from random incoming bounce directions).
    f16vec3 sharc_rad_h = wf_to_f16_rad(v.diffuse * diffuse);
#else
    vec3 rad = (em_w > 0.0 ? max(emission_if_delta, vec3(0.0)) * em_w : vec3(0.0)) + v.diffuse * diffuse + specular;
    // View-independent diffuse radiance for SHaRC accumulation (never poison diffuse cache voxels
    // with view-dependent glossy specular highlights from random incoming bounce directions).
    vec3 sharc_rad = v.diffuse * diffuse;
#endif

    // Unified terminal bounce ray: handles sky visibility (on miss), recursive multi-bounce SHaRC
    // GI (on SHaRC-eligible hits), AND targeted 2-bounce glossy/specular reflections on shiny
    // non-SHaRC hits (mirrors, chrome, polished armor) in a SINGLE rayQueryEXT.
    // Skip terminal sky rays on sealed interior frames where neither primary pixels nor first-bounce
    // rays saw the sky. Multi-bounce closest-hit rays still evaluate sky if one escapes through an opening.
    bool want_sky = lt2_sky_tag_count() > 0u &&
        (lt2_buffers[WF_BUF_COUNTS].words[12] != 0u || (own.seed.w & WF_FLAG_PLAYABLE) == 0u);
    float dyn_sky_rr = 1.0;
    if (want_sky && !sharc_eligible && !specular_path && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && hit_t > 1.5)
    {
        if ((wf_next(h) & 1u) != 0u)
            want_sky = false;
        else
            dyn_sky_rr = 2.0;
    }
#ifdef WF_USE_SHARC
    // Unbiased Russian roulette on multi-bounce SHaRC continuation rays: dark metallic surfaces
    // (low diffuse albedo) skip most bounce-2 closest-hit BVH traversals while SHaRC averages the
    // survived samples to exact multi-bounce radiance.
    bool want_multibounce = false;
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float mb_albedo = max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b));
        float mb_p = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
            ? (mb_albedo >= 0.02 ? clamp(mb_albedo, 0.20, 0.85) : 0.0)
            : 1.0;
        want_multibounce = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);
    }
#else
    bool want_multibounce = false;
#endif
    if (want_sky || want_multibounce || want_glossy_b2)
    {
        float f = max(v.f0.r, max(v.f0.g, v.f0.b));
        bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
        float chance;
        bool glossy;
        if (want_glossy_b2 && !want_sky && !want_multibounce)
        {
            chance = 1.0;
            glossy = true;
        }
        else if (want_glossy_b2 && want_sky)
        {
            chance = all(equal(min(v.f0, v.f90), vec3(1.0))) ? 1.0 : clamp(max(f, 0.5), 0.5, 0.90);
            glossy = wf_random(h) < chance;
        }
        else
        {
            chance = !glossy_surface ? 0.0 : all(equal(min(v.f0, v.f90), vec3(1.0))) ? 1.0 : clamp(f, 0.15, 0.85);
            // When there is no sky (pure interior), always shoot a diffuse cosine ray for multi-bounce GI.
            glossy = want_sky && (wf_random(h) < chance);
        }
        bool term_delta = glossy && pt_mirror(v);
        vec3 b_ray, b_w = vec3(1.0);
        bool valid = true;
        if (glossy)
        {
            float alpha = max(v.roughness * v.roughness, 0.001);
            vec2 u_spec = wf_random_pair(h);
            vec3 hv = term_delta ? v.n : pt_visible_normal(v.v, v.n, alpha, u_spec);
            b_ray = reflect(-v.v, hv);
            vec3 shade_n = v.n;
            if (dot(v.face, b_ray) <= 0.0 || dot(shade_n, b_ray) <= 0.0)
            {
                // Bumped-normal reflection pointed below the geometric triangle: fall back to
                // reflecting around v.face so bumped chrome bevels don't drop bounce-2.
                shade_n = v.face;
                hv = term_delta ? v.face : pt_visible_normal(v.v, v.face, alpha, u_spec);
                b_ray = reflect(-v.v, hv);
                if (dot(v.face, b_ray) <= 0.0)
                {
                    hv = v.face;
                    b_ray = reflect(-v.v, v.face);
                }
                float face_r = dot(v.face, b_ray);
                if (face_r < 0.08)
                    b_ray = normalize(b_ray + v.face * (0.08 - face_r));
            }
            float nv = max(dot(shade_n, v.v), 1.0e-4), nl = max(dot(shade_n, b_ray), 1.0e-4);
            float sv = pt_smith(nv, alpha * alpha), sl = pt_smith(nl, alpha * alpha);
            float ratio = nl * (nv + sv) / max(nl * sv + nv * sl, 1.0e-9);
            b_w = pt_fresnel(v, max(dot(v.v, hv), 0.0)) * (ratio / chance);
        }
        else
        {
            b_ray = wf_cosine(v.n, wf_random_pair(h));
            float diff_pdf = want_sky ? max(1.0 - chance, 0.05) : 1.0;
            b_w = v.diffuse * pt_diffuse_share(v, b_ray) / diff_pdf;
        }
        if (valid && dot(v.face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))))
        {
            vec3 sky = want_sky ? lt2_sky_tag(b_ray) : vec3(0.0);
#ifdef WF_HAVE_FP16
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(vec3(pw_h) * vec3(rt_h) * b_w * sky) >= 0.0004);
#else
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(primary_weight * ray_through * b_w * sky) >= 0.0004);
#endif
            bool need_mb_ray = want_multibounce && !glossy;
            bool need_glossy_b2_ray = want_glossy_b2 && glossy;
            bool need_closest_hit = need_mb_ray || need_glossy_b2_ray;
            if (need_sky_ray || need_closest_hit)
            {
#ifdef WF_HAVE_FP16
                f16vec3 b_w_h = wf_to_f16_rad(b_w);
                f16vec3 sky_h = wf_to_f16_rad(sky);
#endif
                vec2 b_cone = vec2(v.cone.x, glossy ? v.roughness * v.roughness : wf_cone_spread(1.0 / LT2_BAKE_PI));
                rayQueryEXT bq;
                float nearest_glass = uintBitsToFloat(0x7f800000u);
                // When only checking sky visibility, terminate on the first opaque blocker instead of
                // doing a full closest-hit BVH traversal.
                uint b_flags = need_closest_hit ? 0u : gl_RayFlagsTerminateOnFirstHitEXT;
                LT2_RAY_WALK(bq, rayQueryInitializeEXT(bq, scene, b_flags, wf_ray_mask, origin, 0.0, b_ray, LT2_BAKE_REACH))
                {
                    uint glass;
                    if (wf_blocks(bq, b_ray, glass))
                        rayQueryConfirmIntersectionEXT(bq);
                    else if (glass != 0u)
                        nearest_glass = min(nearest_glass, rayQueryGetIntersectionTEXT(bq, false));
                }
                if (rayQueryGetIntersectionTypeEXT(bq, true) == gl_RayQueryCommittedIntersectionNoneEXT)
                {
                    if (need_sky_ray || (need_glossy_b2_ray && want_sky) || (need_mb_ray && lt2_sky_tag_count() > 0u))
                    {
#ifdef WF_HAVE_FP16
                        vec3 miss_sky = want_sky ? vec3(sky_h) : lt2_sky_tag(b_ray);
#else
                        vec3 miss_sky = want_sky ? sky : lt2_sky_tag(b_ray);
#endif
#ifdef LT_SKY_GLSL
                        if (need_glossy_b2_ray && want_sky)
                            miss_sky = wf_sample_captured_sky(b_ray, term_delta, b_cone.y, miss_sky);
                        else if (want_sky)
                            miss_sky = wf_diffuse_sky(b_ray, miss_sky);
#endif
                        vec3 through = nearest_glass <= LT2_BAKE_REACH ?
                            wf_transmission(origin, b_ray, LT2_BAKE_REACH, b_cone) : vec3(1.0);
#ifdef WF_HAVE_FP16
                        vec3 sky_add = vec3(b_w_h) * miss_sky * through * dyn_sky_rr;
#else
                        vec3 sky_add = b_w * miss_sky * through * dyn_sky_rr;
#endif
                        if (need_glossy_b2_ray)
                        {
                            float sl = wf_luminance(sky_add);
                            if (sl > 12.0)
                                sky_add *= 12.0 / sl;
                        }
#ifdef WF_HAVE_FP16
                        rad_h = wf_to_f16_rad(vec3(rad_h) + sky_add);
                        if (!glossy)
                            sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + sky_add);
#else
                        rad += sky_add;
                        if (!glossy)
                            sharc_rad += sky_add;
#endif
                    }
                }
#ifdef WF_USE_SHARC
                else if (need_mb_ray || need_glossy_b2_ray)
                {
                    // Extract ALL committed hit fields from bq BEFORE any wf_transmission() call so
                    // two rayQueryEXT handles are NEVER live simultaneously (RADV requirement).
                    float bt = rayQueryGetIntersectionTEXT(bq, true);
                    uint bsbt = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(bq, true));
                    uint bmesh = bsbt & (HIT_MESHES - 1u);
                    uint binst = uint(rayQueryGetIntersectionInstanceIdEXT(bq, true));
                    uint bgeom = uint(rayQueryGetIntersectionGeometryIndexEXT(bq, true));
                    uint bprim_raw = uint(rayQueryGetIntersectionPrimitiveIndexEXT(bq, true));
                    mat4x3 b_to_world = rayQueryGetIntersectionObjectToWorldEXT(bq, true);

                    bool b_is_bsp = bmesh == table.words[LT2_BAKE_HEADER + 1u];
                    bool b_is_still = false;
                    bool b_is_skinned = false;
                    if (!b_is_bsp)
                    {
                        uint binst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
                            min(binst, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
                        b_is_skinned = table.words[binst_at + SCENE_INSTANCE_SKINNED] != 0u;
                        b_is_still = (table.words[binst_at + SCENE_INSTANCE_FLAGS] & (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
                            !b_is_skinned;
                    }
                    if (b_is_bsp || b_is_still || need_glossy_b2_ray)
                    {
                        uint rec = bmesh << 2, attrs = table.words[rec + 1u];
                        if (attrs != 0u)
                        {
                            uint bprim = bprim_raw + (bgeom == 1u ? table.words[rec + 3u] : 0u);
                            uint bmat_word = table.words[table.words[rec + 2u] + (bprim >> 1)];
                            uint bmat = (bmat_word >> ((bprim & 1u) << 4)) & 0xFFFFu;
                            vec3 bface = -b_ray;
                            bool b_backface = false;
                            if (!b_is_skinned)
                            {
                                // Wave 67: 1-load precomputed oct16 face normal (replaces 13 scattered SSBO loads).
                                uint btris = (attrs - table.words[rec]) / 3u;
                                uint bmats = table.words[rec + 2u];
                                uint bface_at = bmats + (btris + 1u) / 2u + ((bmats - attrs) >> 1u);
                                bface = lt2_unfold(unpackSnorm2x16(table.words[bface_at + bprim]));
                                if (b_is_bsp)
                                {
                                    b_backface = dot(bface, b_ray) > 0.0;
                                }
                                else
                                {
                                    bface = mat3(b_to_world) * bface;
                                    float bf2 = dot(bface, bface);
                                    bface = bf2 > 0.0 ? bface * inversesqrt(bf2) : -b_ray;
                                    if (dot(bface, b_ray) > 0.0)
                                        bface = -bface;
                                }
                            }
                            if (!b_backface)
                            {
                                vec3 bp = origin + b_ray * bt;
                                vec3 brad = vec3(0.0);
                                bool have_sharc = false;
                                if ((own.seed.w & WF_FLAG_SHARC) != 0u)
                                {
                                    vec3 bquery = sharc_jitter_pos(bp, bface, pass.camera[0].xyz, wf_random_pair(h));
                                    have_sharc = sharc_query(bquery, bface, pass.camera[0].xyz, brad) ||
                                        sharc_query_lod(bp, bface, pass.camera[0].xyz, 1, brad);
                                }
                                if (need_glossy_b2_ray)
                                {
                                    vec3 b_emit = vec3(0.0);
                                    if (v.roughness < 0.08 && bmat < LT2_MATERIALS_MOST)
                                    {
                                        uint eat = HIT_EVALS + bmat * 32u;
                                        b_emit = max(uintBitsToFloat(uvec3(
                                            table.words[eat + 28u], table.words[eat + 29u], table.words[eat + 30u])), vec3(0.0));
                                        b_emit *= (1.0 - smoothstep(0.0, 0.08, v.roughness));
                                    }
                                    vec3 b2_rad = b_emit + (have_sharc ? min(brad, vec3(8.0)) :
                                        (want_sky ? lt2_sky_tag(bface) * 0.12 : vec3(0.0)));
                                    if (any(greaterThan(b2_rad, vec3(0.0))))
                                    {
                                        vec3 through = nearest_glass <= bt ? wf_transmission(origin, b_ray, bt, b_cone) : vec3(1.0);
#ifdef WF_HAVE_FP16
                                        vec3 b2_add = min(vec3(b_w_h), vec3(1.5)) * b2_rad * through;
#else
                                        vec3 b2_add = min(b_w, vec3(1.5)) * b2_rad * through;
#endif
                                        float b2_lum = wf_luminance(b2_add);
                                        if (b2_lum > 12.0)
                                            b2_add *= 12.0 / b2_lum;
#ifdef WF_HAVE_FP16
                                        rad_h = wf_to_f16_rad(vec3(rad_h) + b2_add);
#else
                                        rad += b2_add;
#endif
                                    }
                                }
                                else if (need_mb_ray && have_sharc)
                                {
                                    vec3 through = nearest_glass <= bt ? wf_transmission(origin, b_ray, bt, b_cone) : vec3(1.0);
                                    // Spectral-radius contraction (<= 0.92) prevents multi-bounce energy runaway
                                    // without systematically discarding 28% of bounce-2+ indirect lighting.
                                    float mb_p_hit = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                                        ? clamp(max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b)), 0.20, 0.85)
                                        : 1.0;
                                    vec3 mb_w = min((v.diffuse / mb_p_hit) * pt_diffuse_share(v, b_ray), vec3(0.92));
                                    vec3 mb_add = mb_w * min(brad, vec3(8.0)) * through;
#ifdef WF_HAVE_FP16
                                    rad_h = wf_to_f16_rad(vec3(rad_h) + mb_add);
                                    sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + mb_add);
#else
                                    rad += mb_add;
                                    sharc_rad += mb_add;
#endif
                                }
                            }
                        }
                    }
                }
#endif
            }
        }
    }
#ifdef WF_HAVE_FP16
    vec3 rad = vec3(rad_h);
    vec3 sharc_rad = vec3(sharc_rad_h);
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
#else
    vec3 out_rt = ray_through;
    vec3 out_pw = primary_weight;
#endif
#ifdef WF_USE_SHARC
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float s_lum = wf_luminance(sharc_rad);
        vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
        wf_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        // On 1/32 refresh rays, return the smooth jittered SHaRC radiance if the cell is already
        // warm so refresh pixels don't pop as single-pixel sparkles against 31/32 cached neighbors.
        // Keep close-crevice hits (hit_t < 0.06) live so contact lighting isn't washed out by SHaRC.
        if (hit_t >= 0.06 && !specular_path)
        {
            vec3 query_p = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query(query_p, v.face, pass.camera[0].xyz, cached_rad))
            {
                rad = cached_rad;
                sharc_rad = cached_rad;
            }
        }
    }
#endif
    bool first_diffuse = (packed_flags & WF_RAY_FLAG_SPECULAR) == 0u &&
        (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    if (first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        wf_gi_store_init(ray_pixel, (-v.v) * ht, ht, out_rt * rad, v.face);
    }
    else if (spec_capture)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
#if WF_DIRECTIONAL
        // The cache accumulator excludes specular direct lighting, glossy
        // terminal paths and reflected sky. Those depend on the outgoing
        // direction at v, which changes when the path is reconnected.
        vec3 reusable, local;
        wf_spec_split(out_rt * rad, out_rt * sharc_rad,
            (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 8.0 : 32.0, reusable, local);
        ivec2 rc = wf_res_coord(ray_pixel);
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc,
            wf_res_pack_pos(vec4(v.p, max(hit_t, 1.0e-4)), v.face, 1u, 0.0, true));
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc,
            uvec4(wf_pack_rgb9e5(reusable), wf_pack_rgb9e5(local), 0u, 0u));
#else
        wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), out_rt * rad, v.face);
#endif
    }
    else
    {
        wf_result_add(ray_idx, out_pw * out_rt * rad);
    }
}
#endif

#endif
