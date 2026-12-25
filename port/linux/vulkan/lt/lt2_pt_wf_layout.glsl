// LT2_PT_WF_LAYOUT.GLSL
//
// Wavefront path tracer layout module (1/4): feature flags (WF_FLAG_*), buffer/image
// slot contracts, core structs (PtVertex), low-level bit/HDR packing & unpacking codecs,
// primary G-buffer decode helpers, and wavefront ray/result/hit/sort queue accessors.
// Included after lt2_common.glsl (directly or via lt2_pt_wf_common.glsl).

#ifndef LT2_PT_WF_LAYOUT_GLSL
#define LT2_PT_WF_LAYOUT_GLSL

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
// Wave 18B: Secondary-Vertex ReGIR light-grid sampling (own.seed.w bit 31, HALO_PT_SECONDARY_REGIR)
#define WF_FLAG_SECONDARY_REGIR  (1u << 31u)
// Wave 18B: Path-Space ReSTIR PT shift-mapped spatiotemporal reuse (own.read.w bit 4, HALO_PT_RESTIR_PT)
#define WF_READ_FLAG_RESTIR_PT      16
// Wave 22B: Unified Hardware SER primary DI-visibility + bounce-1 launch (own.read.w bit 5, HALO_PT_SER_DI_UNIFIED)
// Places DI-vis job headers (4 words/job) at WF_BUF_HITS[0 .. 4*max_jobs-1] and ray records at
// WF_BUF_HITS[4*max_jobs + (ray_base + i)*6 .. +5] so WF_BUF_RESULTS stays 100% exclusive to bounce SER,
// eliminating the standalone lt2_pt_wf_di_vis.comp dispatch and inter-pass GPU drain barrier.
#define WF_READ_FLAG_SER_DI_UNIFIED 32

uint wf_ser_di_hdr_words(uint max_jobs)
{
    return max_jobs * 4u;
}

uint wf_ser_di_ray_cap(uint di_vis_ray_cap, uint max_jobs)
{
    uint hdr_slots = (max_jobs * 4u + 5u) / 6u;
    return di_vis_ray_cap > hdr_slots ? (di_vis_ray_cap - hdr_slots) : 0u;
}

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
#define LT2_PATH_MASK_PHYSICAL 0x0fu
#define LT2_PATH_MASK_FIRST_PERSON 0x04u
#define LT2_PATH_MASK_PLAYER 0x08u
#define LT2_PATH_MASK_GLOW 0x20u
#endif
#ifndef LT2_PATH_MASK_GLASS
#define LT2_PATH_MASK_GLASS 0x80u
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

// Vertical pixel-cone spread per unit distance: exact 2 * tan(fov_y / 2) / height,
// scaled by first-person projection tangent camera[2].w when applicable.
// Reflects true pixel footprint under sniper scope zoom (8.7-20 deg) as well as unscoped FOVs.
float wf_pixel_cone_slope(bool first_person)
{
    float axis_len = max(length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)), 1.0e-4);
    float tan_y = length(pass.camera[3].xyz) / axis_len;
    if (first_person && pass.camera[2].w > 0.0)
        tan_y *= pass.camera[2].w;
    return max(2.0 * tan_y / max(float(pass.size.y), 1.0), 1.0e-6);
}

uint wf_path_mask_fp(bool first_person)
{
    return LT2_PATH_MASK_PHYSICAL & ~(first_person ? LT2_PATH_MASK_PLAYER : LT2_PATH_MASK_FIRST_PERSON);
}

uint wf_path_mask(uint owner)
{
    uint omit = lt2_first_person(owner) ? LT2_PATH_MASK_PLAYER
        : (lt2_player_legs(owner) ? (LT2_PATH_MASK_PLAYER | LT2_PATH_MASK_FIRST_PERSON) : LT2_PATH_MASK_FIRST_PERSON);
    return LT2_PATH_MASK_PHYSICAL & ~omit;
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

// ---------- vertex & BRDF (matching lt2_pt.comp)
struct PtVertex
{
    vec3 p, n, face, v, diffuse, f0, f90;
    vec2 cone;
    float roughness;
    float foliage_trans;
    uint triangle, owner, instance;
    bool foliage;
    bool glint;     // dry sand's grains glint in the sun (pt_glint.glsl; WF_IMG_PT_MAT.z bit 31)
};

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
    uint f90_w = wf_pack_u10_rgb(v.f90) | ((words.y & LT2_INPUT_CARDS) != 0u ? (1u << 30u) : 0u) |
        (v.glint ? (1u << 31u) : 0u);
    return uvec4(nx, f0_w, f90_w, guide.w);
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

float wf_surf_roughness(uvec4 surf)
{
    return float((surf.y >> 7u) & 0xFFu) * (1.0 / 255.0);
}

bool wf_surf_two_sided(uvec4 surf)
{
    return (surf.y & 0x8000u) != 0u;
}

#ifdef LT2_MATERIAL_GLSL
#include "lt2_pt_material.glsl"

// Authoritative foliage leaf test: prefer canonical PbrMaterial flags (PBR_MAT_VALID | PBR_MAT_FOLIAGE)
// so stems/bark/trunks/branches stay strictly opaque; fall back to legacy shader_model two-sided alpha-test.
bool wf_is_foliage_material(uint material)
{
    if (material >= LT2_MATERIALS_MOST)
        return false;
    uint pbr_flags = LT2_PBR_WORD(material, 1u);
    if ((pbr_flags & 1u) != 0u)
        return (pbr_flags & (1u << 3u)) != 0u;
    uint at = HIT_MATERIALS + (material << 4);
    return table.words[at + 1u] == 4u && (table.words[at + 2u] & 3u) == 3u;
}

// Decode per-pixel thin-sheet foliage transmitted share from LT2_IMAGE_FULL_DIFFUSE_ALBEDO.a
// (zero-VRAM G-buffer contract: [0.51..0.75] = 0.75 - 0.48 * foliage_trans; fallback 0.16 on legacy 0.75).
float wf_decode_foliage_trans(ivec2 pixel)
{
    float alb_a = lt2_fetch(LT2_IMAGE_FULL_DIFFUSE_ALBEDO, pixel).a;
    if (alb_a >= 0.5 && alb_a <= 0.875)
    {
        if (alb_a >= 0.748)
            return 0.16;
        return clamp((0.75 - alb_a) / 0.48, 0.0, 0.50);
    }
    return 0.16;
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
    // Collapses 6 SSBO buffer lookups down to 1 single L1-cached uint load from LT2_BUFFER_PBR_MATERIALS.
    if (has_key && (guide.y & (1u << 30u)) != 0u)
    {
        uint pbr_flags = material < LT2_MATERIALS_MOST ? LT2_PBR_WORD(material, 1u) : 0u;
        float r_raw = float((guide.z >> 16u) & 255u) * (1.0 / 255.0);
        if ((pbr_flags & LT2_PBR_CURATED_BRDF_MASK) == 0u)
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
            vec2 crr = unpackHalf2x16(LT2_PBR_WORD(material, 11u));
            float reflectance = (pbr_flags & LT2_PBR_FLAG_HAS_CURATED_REFL) != 0u ? crr.y : -1.0;
            vec3 spec_rgb = (guide.z & 0xFF000000u) == 0u
                ? vec3(0.0) : lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, pixel).rgb;
            vec3 gamma = vec3(uvec3(guide.y, guide.y >> 10u, guide.y >> 20u) & 1023u) * (1.0 / 1023.0);
            vec3 env_mask = gamma * gamma;
            vec3 grazing = (guide.y & (1u << 31u)) != 0u ? env_mask : vec3(0.0);
            lt2_pt_reflectance(reflectance, spec_rgb, grazing, env_mask, -1.0, v.f0, v.f90);
            float curated_r = (pbr_flags & LT2_PBR_FLAG_HAS_CURATED_ROUGH) != 0u ? crr.x : -1.0;
            uint w14 = LT2_PBR_WORD(material, 14u);
            uint finish_flags = (pbr_flags & LT2_PBR_FLAG_HAS_SPEC_TINT) == 0u ? w14 : 0u;
            v.roughness = clamp(curated_r >= 0.0 ? pt_finish(finish_flags, curated_r, env_mask.r) : r_raw, 0.0, 1.0);
            if ((pbr_flags & LT2_PBR_FLAG_HAS_SPEC_TINT) != 0u)
            {
                vec3 curated_tint = unpackUnorm4x8(w14).rgb;
                float m_f0 = max(max(v.f0.r, max(v.f0.g, v.f0.b)), max(reflectance, 0.90));
                v.f0 = clamp(curated_tint * m_f0, vec3(0.0), vec3(1.0));
                v.f90 = mix(vec3(1.0), curated_tint, 0.30);
            }
        }
        v.foliage = false;
        v.foliage_trans = 0.0;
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
        v.foliage_trans = v.foliage ? wf_decode_foliage_trans(pixel) : 0.0;
    }
    v.glint = false;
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
    v.cone = vec2(max(depth * wf_pixel_cone_slope(lt2_first_person(v.owner)), 1.0e-4), 0.0);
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
    uint pbr_flags = mat_off < LT2_MATERIALS_MOST ? LT2_PBR_WORD(mat_off, 1u) : 0u;
    float r_raw = float((g_off.z >> 16u) & 255u) * (1.0 / 255.0);
    float rough = r_raw;
    bool glossy_s = false, mirror_s = false;
    float f0_peak = 0.0;
    if ((pbr_flags & LT2_PBR_CURATED_BRDF_MASK) == 0u)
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
        vec2 crr = unpackHalf2x16(LT2_PBR_WORD(mat_off, 11u));
        float reflectance = (pbr_flags & LT2_PBR_FLAG_HAS_CURATED_REFL) != 0u ? crr.y : -1.0;
        vec3 spec_rgb = (g_off.z & 0xFF000000u) == 0u
            ? vec3(0.0) : lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, partner).rgb;
        vec3 gamma = vec3(uvec3(g_off.y, g_off.y >> 10u, g_off.y >> 20u) & 1023u) * (1.0 / 1023.0);
        vec3 env_mask = gamma * gamma;
        vec3 grazing = (g_off.y & (1u << 31u)) != 0u ? env_mask : vec3(0.0);
        lt2_pt_reflectance(reflectance, spec_rgb, grazing, env_mask, -1.0, f0, f90);
        float curated_r = (pbr_flags & LT2_PBR_FLAG_HAS_CURATED_ROUGH) != 0u ? crr.x : -1.0;
        uint w14 = LT2_PBR_WORD(mat_off, 14u);
        uint finish_flags = (pbr_flags & LT2_PBR_FLAG_HAS_SPEC_TINT) == 0u ? w14 : 0u;
        rough = clamp(curated_r >= 0.0 ? pt_finish(finish_flags, curated_r, env_mask.r) : r_raw, 0.0, 1.0);
        if ((pbr_flags & LT2_PBR_FLAG_HAS_SPEC_TINT) != 0u)
        {
            vec3 curated_tint = unpackUnorm4x8(w14).rgb;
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
        ((own.seed.w & WF_FLAG_PLAYABLE) != 0u) &&
        (((own.seed.w & WF_FLAG_RR) == 0u)
            ? ((rough >= 0.35 && f0_peak <= 0.15) || rough >= 0.55)
            : ((rough >= 0.55 && f0_peak <= 0.15) || rough >= 0.72));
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
    v.cone = vec2(max(depth * wf_pixel_cone_slope(lt2_first_person(v.owner)), 1.0e-4), 0.0);
    v.foliage = false;
    v.foliage_trans = 0.0;
    v.glint = false;
    return true;
}

// Decode primary camera surface vertex directly from the PT-native G-buffer:
// Wave 30: sky (surf.z == 0) and matte static BSP ((surf.y & WF_SURF_FLAG_HAS_MAT) == 0)
// never touch WF_IMG_PT_MAT (16 B/px read saved on ~75% of pixels across every PT pass).
bool wf_primary_vertex_from_surf_mat(ivec2 pixel, uvec4 surf, uvec4 cached_mat,
    out PtVertex v, out uvec4 words, out uvec4 guide)
{
    if (surf.z == 0u)
    {
        words = uvec4(0u);
        guide = uvec4(0u);
        return false;
    }
    if ((surf.y & WF_SURF_FLAG_HAS_MAT) == 0u)
        return wf_primary_vertex_surf_only(pixel, surf, v, words, guide);
    uvec4 mat = ((cached_mat.y & (1u << 31u)) != 0u) ? cached_mat : lt2_fetch_uint(WF_IMG_PT_MAT, pixel);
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
    v.cone = vec2(max(depth * wf_pixel_cone_slope(lt2_first_person(v.owner)), 1.0e-4), 0.0);
    v.foliage = (mat.y & (1u << 30u)) != 0u;
    v.foliage_trans = v.foliage ? wf_decode_foliage_trans(pixel) : 0.0;
    v.glint = (mat.z & (1u << 31u)) != 0u;
    return true;
}

bool wf_primary_vertex_from_surf(ivec2 pixel, uvec4 surf, out PtVertex v, out uvec4 words, out uvec4 guide)
{
    return wf_primary_vertex_from_surf_mat(pixel, surf, uvec4(0u), v, words, guide);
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
    float cx = max(length(pass.camera[0].xyz - origin) * wf_pixel_cone_slope((packed_flags & WF_RAY_FLAG_FIRST_PERSON) != 0u), 1.0e-4);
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

#endif // LT2_PT_WF_LAYOUT_GLSL
