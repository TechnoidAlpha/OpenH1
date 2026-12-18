// LT2_COMMON.GLSL
//
// The lt2 pipeline's contract on the GPU side (xgpu_vulkan_lt2.h, docs/lt2.md): every lt2 kernel (lt/lt2_*.comp)
// includes this first. It declares lt2's own pipeline layout, the uniforms, the image and buffer slots by name and the
// visibility image's reader. The frame lane alone edits it; a lane's own functions go in its own lt/lt2_<lane>.glsl,
// which others include read-only (an include of the old pass's lt/*.glsl is read-only too: never edited for lt2).
//
// A pixel kernel: local_size 8 x 8, one thread a pixel of the frame (lt2_pixel(); out of the frame: return).

#ifndef LT2_COMMON_GLSL
#define LT2_COMMON_GLSL

#extension GL_EXT_ray_query : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_GOOGLE_include_directive : require

#include "camera.glsl"
#include "hash.glsl"

// a ray query's walk (lt/e1.frag's RAY_WALK): RADV's set (LT_RQ_PROCEED_FIRST, the kernels' _radv forms that
// xgpu_vulkan_lt2_kernel takes on RADV) proceeds ahead of the initialize, as Mesa's lowering needs. Every lt2 ray
// query walks through it: LT2_RAY_WALK(q, rayQueryInitializeEXT(q, ...)) { candidates }
#ifdef LT_RQ_PROCEED_FIRST
#define LT2_RAY_WALK(q, initialize) for (bool q##_begun = false; ; q##_begun = true) \
    if (q##_begun && !rayQueryProceedEXT(q)) break; else if (!q##_begun) { initialize; } else
#else
#define LT2_RAY_WALK(q, initialize) initialize; while (rayQueryProceedEXT(q))
#endif

// a walk that leaves instances out (the light's owner and carrier, the receiver's own object: their custom indices,
// skip; 0 none: the structure, custom index 0, is never left out), in the one scene (xgpu_vulkan_rt.c: no twin with
// the objects' triangles candidates). The first walk keeps the hardware's opaque path, the left-out instances'
// candidates passed over; it is exact where it ends on nothing or on a surface taken. Only where the surface it ended
// on is a left-out instance's (an opaque triangle the hardware took unseen: with gl_RayFlagsTerminateOnFirstHitEXT any
// one ends it, without it the nearest may be the left-out one's, the one behind it unseen) is it walked again with
// every triangle a candidate (gl_RayFlagsNoOpaqueEXT), the left-out instances' passed over as they come (lt/e1.frag's
// visible_through, lt/indirect.glsl's trace: the old pass's same rule):
//     rayQueryEXT q;
//     for (uint walk = 0u; walk < 2u; walk++)
//     {
//         (the walk's own sums reset)
//         LT2_SKIP_WALK(q, walk, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, d, t_max)
//         {
//             if (lt2_walk_skipped(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false)), skip))
//                 continue;
//             (the candidate taken or passed, as the walk's own)
//         }
//         if (lt2_walk_final(q, walk, skip))
//             break;
//     }
//     (the committed hit, if any, is the answer)
#define LT2_SKIP_WALK(q, walk, flags, mask, origin, d, t_max) LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, \
    (flags) | ((walk) == 1u ? gl_RayFlagsNoOpaqueEXT : gl_RayFlagsNoneEXT), mask, origin, 0.0, d, t_max))

// whether an instance (its custom index) is left out
bool lt2_walk_skipped(uint custom, uvec3 skip)
{
    return custom != 0u && any(equal(uvec3(custom), skip));
}

// whether the walk's result stands: it met nothing taken, or the surface it ended on is not left out, or it was the
// walk again
bool lt2_walk_final(rayQueryEXT q, uint walk, uvec3 skip)
{
    return walk == 1u || rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ||
        !lt2_walk_skipped(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)), skip);
}

#define HIT_MESHES 4096u
#define LT2_SBT_STRIDE_SHIFT 2u
#define LT2_SBT_MESH(sbt) (((sbt) >> LT2_SBT_STRIDE_SHIFT) & (HIT_MESHES - 1u))
#define HIT_MATERIALS (4096u * 4u)
#define HIT_TEXTURES 1024u

// ---------- slots (xgpu_vulkan_lt2.h's LT2_IMAGE_*, LT2_BUFFER_*)
#define LT2_IMAGE_INPUTS 0
#define LT2_IMAGE_PREVIOUS_INPUTS 1
#define LT2_IMAGE_DIFFUSE_ALBEDO 2
#define LT2_IMAGE_SPECULAR_ALBEDO 3
#define LT2_IMAGE_EMISSION 4
#define LT2_IMAGE_SKY 5
#define LT2_IMAGE_VIS 6
#define LT2_IMAGE_STILL 7
#define LT2_IMAGE_LIGHTS 8
#define LT2_IMAGE_DIRECT 9
#define LT2_IMAGE_MOVERS 10
#define LT2_IMAGE_REFLECT 11
#define LT2_IMAGE_FINAL 12
#define LT2_IMAGE_GUIDES 13
#define LT2_IMAGE_STILL_DIRECTION 14
#define LT2_IMAGE_PROBES 15
#define LT2_IMAGE_OWN_VIS 16
#define LT2_IMAGE_META 18
#define LT2_IMAGE_PT_RR_DEPTH 19
#define LT2_IMAGE_PT_RR_NORMAL 20
#define LT2_IMAGE_PT_RR_DIFFUSE 21
#define LT2_IMAGE_PT_RR_SPECULAR 22
#define LT2_IMAGE_PT_RR_DISTANCE 23
// Scale RR hit distance (0.01..10000 wu) into normal FP16 range (4e-5..39.0)
// without subnormal loss or FP16 overflow when LT2_IMAGE_FINAL is RGBA16F.
#define LT2_PT_RR_HIT_SCALE 256.0
#define LT2_IMAGE_OWN_STILL 24
#define LT2_IMAGE_OWN_LIGHTS 32
#define LT2_IMAGE_OWN_DIRECT 40
#define LT2_IMAGE_OWN_MOVERS 48
#define LT2_IMAGE_OWN_REFLECT 56
#define LT2_IMAGE_FULL_INPUTS 64
#define LT2_IMAGE_FULL_GUIDES 65
#define LT2_IMAGE_FULL_DIFFUSE_ALBEDO 66
#define LT2_IMAGE_FULL_SPECULAR_ALBEDO 67
#define LT2_IMAGE_FULL_EMISSION 68
#define LT2_IMAGE_LIGHT_LOW 69
#define LT2_IMAGE_SHINE 70
// (the suns' highlight's split between lanes H and F: H's reflections take a sun narrower than this, of the first
// LT2_SUN_SHINE_SUNS; F's direct light every other)
#define LT2_SUN_SHINE_NARROWEST_SPLIT 0.2
// (a sun narrower than this is the sky's sun, its light an irradiance; one this wide or wider a fill, its cone's
// radiance: the game's lt_sky_fill.h's LT_SKY_FILL_NARROWEST, radians. Lane C takes the suns apart from the anchor,
// the fills in it: lt/lt2_still.glsl's "the sun apart")
#define LT2_SUN_FILL_NARROWEST 0.34732052
// (the lightmap tool's sun rays' reach, world units, where a sun's own is not said (lt/lt2_lights.glsl's
// lt2_sun_reach: the sky tag's test distance, each light's, 50 on a10, a30 and b30, 55 on b40): an occluder farther
// along a sun's ray than this cast no shadow in the tool's lightmaps. Its output agrees: on b40's BSP 0, where the
// moon's ray from the ground first meets the structure nearer than 53 units every texel is dark (L 0.03), past 57
// every one is lit as the open snow is (0.9), the change between them a lightmap texel's smear; a30's BSP 0 agrees
// (its shade lit past 55 to 60). The suns' rays of lane F and of the bake end there, so their shadows are the tool's:
// a canyon wall 160 units along the moon's ray no longer shades b40's moonlit clearings, the pines' among them
// (playtest 14.14.32))
#define LT2_SUN_TOOL_REACH 55.0
// (the suns' rays' reach in the air, past any BSP: the tool's reach is the lightmap's, the surfaces' alone. The air
// has no lightmap; ended at the tool's reach, the moon lit b40's whole canyon of fog through the rims above it, a haze
// over the shaded rock 0.2 linear brighter than Classic's)
#define LT2_SUN_AIR_REACH 4096.0
#define LT2_SUN_SHINE_SUNS 2
#define LT2_IMAGE_VOLUME 71
#define LT2_IMAGE_OWN_EFFECTS 72
#define LT2_IMAGE_OWN_VOLUME 80
#define LT2_IMAGE_WEATHER_ROOF (LT2_IMAGE_OWN_VOLUME + 3)
#define LT2_IMAGE_COMPOSE_OUT (LT2_IMAGE_OWN_VOLUME + 5)
#define LT2_IMAGE_BLUE_NOISE (LT2_IMAGE_OWN_VOLUME + 6)
#define LT2_IMAGE_SKY_MIP 88
#define LT2_IMAGE_SKY_TRANSMITTANCE 104
#define LT2_IMAGE_SKY_MULTISCATTER 105
#define LT2_IMAGE_SKY_VIEW 106
#define LT2_IMAGE_SKY_CLOUDS 107
#define LT2_IMAGE_SKY_CELESTIAL 108
#define LT2_IMAGE_SKY_SCENERY 109
#define LT2_IMAGE_SKY_ENV_RAW 110
#define LT2_IMAGE_SKY_CLOUD_NOISE 111
#define LT2_IMAGE_SKY_CLOUDS_HIST 112
#define LT2_IMAGE_SURFACE_SIM 114
#define LT2_IMAGE_WATER_SIM 115
#define LT2_IMAGES 116
#define LT2_BUFFER_FRAME 0
#define LT2_BUFFER_OWN_VIS 1
#define LT2_BUFFER_OWN_STILL 3
#define LT2_BUFFER_OWN_LIGHTS 6
#define LT2_BUFFER_OWN_DIRECT 9
#define LT2_BUFFER_OWN_MOVERS 12
#define LT2_BUFFER_OWN_REFLECT 14
#define LT2_BUFFER_OWN_EFFECTS 16
#define LT2_BUFFER_EXPOSURE 20
#define LT2_BUFFER_VOL_EFFECTS 24
#define LT2_BUFFER_SKY_ATMO 25
#define LT2_BUFFER_BLOOD_DECALS 26
#define LT2_BUFFER_PBR_MATERIALS 27
#define LT2_BUFFERS 28

// (xgpu_vulkan_lt2.h's LT2_VIEW_*, LT2_VIS_*, LT2_LANE_*)
#define LT2_VIEW_NONE 0
#define LT2_VIEW_VIS 1
#define LT2_VIEW_STILL 2
#define LT2_VIEW_DIRECT 3
#define LT2_VIEW_MOVERS 4
#define LT2_VIEW_REFLECT 5
#define LT2_VIEW_LIGHTS 6
#define LT2_VIEW_VOLUME 7
#define LT2_VIEW_UPSAMPLE 8
#define LT2_VIEW_POSE 9
#define LT2_VIS_NONE 0xffffffffu
#define LT2_VIS_KIND_NONE 0u
#define LT2_VIS_KIND_STRUCTURE 1u
#define LT2_VIS_KIND_STILL 2u
#define LT2_VIS_KIND_MOVING 3u
#define LT2_VIS_KIND_FIRST_PERSON 4u
#define LT2_LANE_VIS 0
#define LT2_LANE_STILL 1
#define LT2_LANE_LIGHTS 2
#define LT2_LANE_DIRECT 3
#define LT2_LANE_MOVERS 4
#define LT2_LANE_REFLECT 5
#define LT2_LANE_EFFECTS 6
#define LT2_LANE_VOLUME 7
#define LT2_LANES 8

// ---------- set 0: lt2's own
// the frame's uniforms (xgpu_vulkan_lt2.h's struct xgpu_vulkan_lt2_common)
layout(set = 0, binding = 0, std140) uniform Lt2Uniforms
{
    // struct xgpu_world_ao_pass (lt/camera.glsl: camera[0] the eye, [1] the middle ray, [2] and [3] a unit of x, y)
    vec4 camera[4];
    ivec4 corners;
    vec4 cascades[4];
    vec4 previous[4];
    ivec4 previous_corners;
    vec4 history;
    // x width, y height, z LT2_VIEW_*, w 1 on a cut
    ivec4 size;
    ivec4 rectangle;
    uvec4 owners;
    uvec4 scene_at;
    // x seconds, y delta
    vec4 time;
    // x 1 the sky map whole this frame
    uvec4 sky;
    uvec4 lane[LT2_LANES];
    // unified RT weather:
    //   weather_params: x kind (0=none, 1=rain, 2=snow), y precip_intensity, z surface_intensity, w fall_speed
    //   weather_wind:   xyz wind velocity (wu/s), w flake_size
    //   weather_roof:   xy snapped roof map origin (wu), z inv_extent (1/80.0), w ripple_rate
    //   weather_tint:   xyz linear tint RGB, w visor_enabled (1.0 in 1P gameplay, 0.0 otherwise)
    vec4 weather_params;
    vec4 weather_wind;
    vec4 weather_roof;
    vec4 weather_tint;
} pass;
layout(set = 0, binding = 1) uniform accelerationStructureEXT scene;
// every slot sampled, by its texels' kind (a slot of the other kind, or empty, holds a stand-in of zeros)
layout(set = 0, binding = 2) uniform texture2D lt2_float[LT2_IMAGES];
layout(set = 0, binding = 3) uniform utexture2D lt2_uint[LT2_IMAGES];
// and written
layout(set = 0, binding = 4) uniform writeonly image2D lt2_float_out[LT2_IMAGES];
layout(set = 0, binding = 5) uniform writeonly uimage2D lt2_uint_out[LT2_IMAGES];
layout(set = 0, binding = 6, std430) buffer Lt2Buffer
{
    uint words[];
} lt2_buffers[LT2_BUFFERS];
layout(set = 0, binding = 7) uniform sampler lt2_linear;
// the frame's effects (lane I: lt/lt2_effects.glsl reads it; the scene's in its place, its row's count 0, where none)
layout(set = 0, binding = 8) uniform accelerationStructureEXT effects;
// the dispatch's own (xgpu_vulkan_lt2_dispatch's own, at most LT2_OWN_BYTES); a kernel declares its own with
// LT2_OWN(...) before it includes this: #define LT2_OWN vec4 a; uvec4 b;
#ifdef LT2_OWN
layout(push_constant) uniform Lt2Own
{
    LT2_OWN
} own;
#endif

// ---------- set 1: the hit set (xgpu_vulkan_rt_hit_layout), as lt/e1.frag names it
layout(set = 1, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;
layout(set = 1, binding = 1) uniform sampler2D hit_textures[HIT_TEXTURES];

// ---------- helpers

#ifndef LT2_RAYGEN
// the thread's pixel, or false out of the frame's rectangle (a pixel kernel's first line: if (!lt2_pixel(p)) return;)
bool lt2_pixel(out ivec2 pixel)
{
    pixel = ivec2(gl_GlobalInvocationID.xy) + pass.rectangle.xy;
    return all(lessThan(pixel, pass.rectangle.zw));
}
#endif

vec4 lt2_fetch(int slot, ivec2 pixel)
{
    return texelFetch(lt2_float[slot], pixel, 0);
}

uvec4 lt2_fetch_uint(int slot, ivec2 pixel)
{
    return texelFetch(lt2_uint[slot], pixel, 0);
}

// the visibility image's texel (xgpu_vulkan_lt2.h, lane B)
struct Lt2Vis
{
    uint mesh;       // the mesh record; LT2_VIS_NONE none
    uint triangle;   // in the mesh, the second geometry's offset added
    vec3 bary;       // (1 - u - v, u, v)
    uint instance;   // in the frame's scene copy
    uint kind;       // LT2_VIS_KIND_*
};

Lt2Vis lt2_vis_decode(uvec4 t)
{
    Lt2Vis v;
    v.mesh = t.x;
    v.triangle = t.y;
    vec2 b = unpackUnorm2x16(t.z);
    v.bary = vec3(1.0 - b.x - b.y, b.x, b.y);
    v.instance = t.w & 0xffffffu;
    v.kind = t.x == LT2_VIS_NONE ? LT2_VIS_KIND_NONE : t.w >> 24;
    return v;
}

Lt2Vis lt2_vis_read(ivec2 pixel)
{
    return lt2_vis_decode(lt2_fetch_uint(LT2_IMAGE_VIS, pixel));
}

uvec4 lt2_vis_encode(uint mesh, uint triangle, vec2 uv, uint instance, uint kind)
{
    return uvec4(mesh, triangle, packUnorm2x16(uv), (instance & 0xffffffu) | (kind << 24));
}

// ---------- the pixel's surface, from the pre-pass's inputs (lt/indirect.glsl's surface_at, lt/e1.frag's pixel_ray)
#define LT2_INPUT_PRESENT 0x400u
#define LT2_RECEIVER_FIRST_PERSON 65535u

vec3 lt2_unfold(vec2 e)
{
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

bool lt2_first_person(uint owner)
{
    return (owner & 0xFFFFu) == LT2_RECEIVER_FIRST_PERSON;
}

// the unit ray through a pixel's middle, its owner's projection (the first-person weapon's tangents its own,
// camera[2].w)
vec3 lt2_pixel_ray(ivec2 pixel, uint owner)
{
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = lt2_first_person(owner) && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    return normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, t));
}

// the pixel's surface: its point p, geometric normal n, shaded (bump-mapped) normal shaded and owner (the receiver:
// 0 the structure, else the object's, LT2_RECEIVER_FIRST_PERSON the weapon in hand); false where the pre-pass drew
// none there
bool lt2_surface(ivec2 pixel, out vec3 p, out vec3 n, out vec3 shaded, out uint owner)
{
    uvec4 words = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel);
    n = lt2_unfold(unpackSnorm2x16(words.x));
    shaded = lt2_unfold(unpackSnorm2x16(lt2_fetch_uint(LT2_IMAGE_GUIDES, pixel).x));
    if (dot(shaded, shaded) < 0.5 || dot(shaded, n) < 0.0)
        shaded = n;
    owner = words.w;
    p = pass.camera[0].xyz + lt2_pixel_ray(pixel, owner) * uintBitsToFloat(words.z);
    return (words.y & LT2_INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, pass.corners.xy)) &&
        all(lessThan(pixel, pass.corners.zw));
}

// a point of the unit disk from two uniform numbers, area-preserving (Shirley and Chiu's concentric map): lights'
// and suns' disks
vec2 lt2_concentric(vec2 xi)
{
    vec2 o = xi * 2.0 - 1.0;
    if (o.x == 0.0 && o.y == 0.0)
        return vec2(0.0);
    float r, theta;
    if (abs(o.x) > abs(o.y))
    {
        r = o.x;
        theta = 0.78539816 * (o.y / o.x);
    }
    else
    {
        r = o.y;
        theta = 1.57079633 - 0.78539816 * (o.x / o.y);
    }
    return r * vec2(cos(theta), sin(theta));
}

// the pixel's ray through the window's view (lt/camera.glsl's, not a unit long). The first-person weapon's pixels have
// a projection of their own (lt/e1.frag's pixel_ray, its owner's): lane B's vis takes that into account; the other
// lanes take the point from the vis's triangle, never from this ray
vec3 lt2_view_ray(ivec2 pixel)
{
    vec2 screen = (vec2(pixel) + 0.5 - vec2(pass.corners.xy)) / vec2(pass.corners.zw - pass.corners.xy) * 2.0 - 1.0;
    return camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, 1.0);
}

#endif
