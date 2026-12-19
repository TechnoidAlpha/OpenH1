// LT2_LIGHTS.GLSL
//
// lt2, lane D's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the frame's suns and changing lights, and the changing
// lights that can reach a point (its world cell's list, made as the lights change). Read from LT2_IMAGE_LIGHTS (and
// lane D's own slots) only through these functions. Lane D owns it; the others include it read-only, after
// lt2_common.glsl. The layouts are xgpu_vulkan_lt2_lights_grid.h's.
//
// A changing light (point, spot, panel; the flashlight a spot with its gel):
//     uvec2 r = lt2_lights_at(p);
//     for (uint i = r.x; i < r.x + r.y; i++)
//     {
//         uint row = lt2_light_row(i);
//         Lt2Light l = lt2_light_record(row);
//         Lt2LightMore m = lt2_light_more(row);
//         vec3 q = lt2_light_point(l, m, lt2_light_centre(l, m, first_person), p, xi);
//         vec3 e = lt2_light_unshadowed(l, m, q, p, n, shaded);   // then one shadow ray from p to q
//     }
// The list is strongest first (at the cell), every light that reaches the cell (no cap: as long as the lights are
// many). A light's light is E / pi at p as the old pass has
// it (lt/di.glsl's di_light for a point of its disk: its units, falloff, cone, gel): power x profile x
// max(dot(shaded, l), 0) x the range window x the gel, zero where the geometric normal faces away. A sun's: power x
// max(dot(shaded, axis), 0) x the share of its disk seen (lt2_sun_direction samples the disk as the old pass's
// sun_real does). The still lights (lt2_still_count, lt2_still_row) read the same way.

#ifndef LT2_LIGHTS_GLSL
#define LT2_LIGHTS_GLSL

// one light (xgpu_vulkan_lt2.h's struct xgpu_vulkan_lt2_light; xgpu_vulkan_lt2_lights_grid.h's texels 0 to 3)
struct Lt2Light
{
    vec4 position;   // xyz the emitter's middle; w the range (0 none: no window). A sun: xyz its direction toward it, w
                     // its rays' reach (lt2_sun_reach)
    vec4 colour;     // linear rgb power; w the cone's outer cosine (-1 none; a sun: its disk's half angle's cosine)
    vec4 axis;       // a spot's or panel's axis (forward; a sun's direction; a line's along it); w the shape
                     // (LT2_LIGHT_*)
    vec4 extent;     // x the emitter's radius (a sun: its angular diameter, radians; a line: its body's, across it), y
                     // the gel: 0 none, -1 the flashlight's cookie, k > 0 the hit set's gel cube k - 1, z the gel's half
                     // width (tan; a line: its half length), w the cone's inner cosine (-1 none; a hard edge where it is
                     // no more than the outer)
};
#define LT2_LIGHT_POINT 0
#define LT2_LIGHT_SPOT 1
#define LT2_LIGHT_PANEL 2
#define LT2_LIGHT_SUN 3
// a long glow (a beam, a column: xgpu_vulkan_lt2_lights_grid.c's lt2_lamps): its power spread evenly along a segment,
// its middle +- extent.z along axis, no gel. Its range (position.w) from the segment, as every distance of it is
#define LT2_LIGHT_LINE 4
// physical finite-area emitters (docs/asset-handoff-spec.md §5):
// - RECTANGLE: forward (axis.xyz) = unit emission normal, m.left = long axis, m.up = short axis,
//   extent.x = half_width, extent.z = strip_half_len (extent.y == 0, no gel),
//   extent.w / colour.w = optional inner / outer cone cosines (-1 none).
// - CAPSULE: m.left = long axis, axis.xyz = optional emission normal (0 omnidirectional),
//   m.up = short axis, extent.x = tube radius, extent.z = strip_half_len (extent.y == 0),
//   extent.w / colour.w = optional inner / outer cone cosines (-1 none).
#define LT2_LIGHT_RECTANGLE 5
#define LT2_LIGHT_CAPSULE 6

// the rest of a light's row (texels 4 to 7)
struct Lt2LightMore
{
    vec3 up;          // the gel's and the disk's frame (with the axis)
    uint flags;       // LT2_LIGHT_FLAG_*
    vec3 left;
    uint unlit;       // the instance it leaves unlit (0 none: a projectile's or a "don't light own object" light's owner)
    vec3 gel_origin;  // where the cookie is projected from (the view's flashlight: behind the eye; its emitter is its lamp)
    uint owner;       // the instance its shadow rays leave out (its object's, a held weapon's holder's; 0 none)
    uint carrier;     // the instance it is on, left out by its shadow rays too (0 none)
    uint id;          // its id's hash (20 bits; the block's light alone: 0x80000 | its row)
    uint emitter;     // an object's glow (LT2_LIGHT_FLAG_INSTANCES): its glowing instance's id plus one (the scene's,
                      // as a ray query and the vis name it), which its rays pass and it leaves unlit; 0 none
};
#define LT2_LIGHT_FLAG_FIRST_PERSON 1u
#define LT2_LIGHT_FLAG_FLASHLIGHT 2u
#define LT2_LIGHT_FLAG_NO_SPECULAR 4u
#define LT2_LIGHT_FLAG_PROJECTILE 8u
#define LT2_LIGHT_FLAG_MODELS_ONLY 16u
#define LT2_LIGHT_FLAG_STILL 32u
#define LT2_LIGHT_FLAG_BLOCK_ONLY 64u
#define LT2_LIGHT_FLAG_SKY 128u
#define LT2_LIGHT_FLAG_LIGHTMAP 256u
// (xgpu_vulkan_lt2_lights_grid.h's LT2_LIGHT_GLOWING: its emitter glows whole, e.g. explosions,
// fireballs, plasma bolts/grenades: XGPU_LT_LIGHT_GLOWING_EMITTER)
#ifndef LT2_LIGHT_FLAG_GLOWING
#define LT2_LIGHT_FLAG_GLOWING 512u
#endif
// (xgpu_vulkan_lt2_lights_grid.h's LT2_LIGHT_INSTANCES: an object's glow named by its emitter, texel 5's w its
// glowing instance's id plus one (0 none: its emitter one no ray meets), not its owner: its holder, a held weapon's
// owner, is lit by it and shadows it, a vehicle's legs about its glowing ring shadow it. Its rays end at its middle)
#define LT2_LIGHT_FLAG_INSTANCES 1024u
// (xgpu_vulkan_lt2_lights_grid.h's LT2_LIGHT_HEADLIGHT: a vehicle's lamp, a spot with a gel on a vehicle, the list's
// XGPU_LT_LIGHT_HEADLIGHT)
#define LT2_LIGHT_FLAG_HEADLIGHT 2048u
// (bit 4096u is LT2_LIGHT_FLAG_STILL_COPY in lt2_pt.comp / lt2_pt_wf_common.glsl)
// (sky directional light with a lens_flare tag in Halo's .sky: XGPU_LT_LIGHT_SUN_FLARE)
#define LT2_LIGHT_FLAG_SUN_FLARE 8192u
// (xgpu_vulkan_lt2_lights_grid.h's LT2_LIGHT_AREA_MRP: optional Karis MRP GGX comparison mode, HALO_PT_AREA_MRP=1)
#define LT2_LIGHT_FLAG_AREA_MRP 16384u
// (xgpu_vulkan_lt2_lights_grid.h's LT2_LIGHT_NO_VOLUME: surface-only micro-emitter excluded from
// volumetric air grid & beams, the list's XGPU_LT_LIGHT_NO_VOLUME)
#define LT2_LIGHT_FLAG_NO_VOLUME 32768u
#include "lt2_light_gain.h"

// (xgpu_vulkan_lt2_lights_grid.h's: the still lights' rows after the suns', as many as there are, the changing
// lights' after them (their first row the lane's w over 2, its room grown with the still set), as many as there are;
// a cell's entry one texel; the cells' lists in lane D's third buffer, a word a light)
#define LT2_LIGHT_ROW_STILL 8u
#define LT2_LIGHT_ROW_CHANGING (pass.lane[LT2_LANE_LIGHTS].w >> 1u)
// (the lane's w's low bit: the frame has the cookie and the falloff)
#define LT2_LIGHTS_COOKIE_ON ((pass.lane[LT2_LANE_LIGHTS].w & 1u) != 0u)
#define LT2_CELL 4.0
#define LT2_GRID_WIDTH 128
#define LT2_COOKIE_ROW 8192
#define LT2_LISTS_BUFFER (LT2_BUFFER_OWN_LIGHTS + 2)
#define LT2_COOKIE_SIZE 80

// (the hit set's gel cubes: xgpu_vulkan_rt.c's set 1 binding 4)
#ifndef LT2_GELS_DECLARED
#define LT2_GELS_DECLARED
// (one a scene texture slot: xgpu_stream.h's XGPU_WORLD_RT_TEXTURES, each slot's cube, a stand-in where it has none)
#ifdef HIT_TEXTURES
layout(set = 1, binding = 4) uniform samplerCube lt2_gel_cubes[HIT_TEXTURES];
#else
layout(set = 1, binding = 4) uniform samplerCube lt2_gel_cubes[1024];
#endif
#endif

// what this file gives beyond the contract's stub (lane F tests them)
#define LT2_LIGHTS_GEL
#define LT2_LIGHTS_OWNERS
#define LT2_LIGHTS_ID
#define LT2_LIGHTS_IRRADIANCE

// ---------- the rows

Lt2Light lt2_light_record(uint row)
{
    int r = int(row);
    return Lt2Light(texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0),
        texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0), texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0),
        texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0));
}

// a light's flags alone (texel 4's w: LT2_LIGHT_FLAG_*), without the rest of its row
uint lt2_light_flags(uint row)
{
    return floatBitsToUint(texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(4, int(row)), 0).w);
}

Lt2LightMore lt2_light_more(uint row)
{
    int r = int(row);
    vec4 t4 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(4, r), 0);
    vec4 t5 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(5, r), 0);
    vec4 t6 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(6, r), 0);
    vec4 t7 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(7, r), 0);
    Lt2LightMore m;
    m.up = t4.xyz;
    m.flags = floatBitsToUint(t4.w);
    m.left = t5.xyz;
    m.unlit = uint(t5.w);
    m.gel_origin = t6.xyz;
    m.owner = uint(t6.w);
    m.carrier = uint(t7.x);
    m.id = uint(t7.y);
    m.emitter = 0u;
    if ((m.flags & LT2_LIGHT_FLAG_INSTANCES) != 0u)
    {
        m.emitter = m.unlit;
        m.unlit = m.owner = 0u;
    }
    return m;
}


// ---------- the suns

// the suns this frame (their rows 0 to it)
int lt2_sun_count()
{
    return int(pass.lane[LT2_LANE_LIGHTS].x);
}

Lt2Light lt2_sun(int index)
{
    return lt2_light_record(uint(index));
}

// how far a sun's rays reach (an occluder farther along them casts no shadow): the sky tag's test distance, the light's
// own (lt_lights_build.c), as the lightmap tool traced it; LT2_SUN_TOOL_REACH where the light does not say
float lt2_sun_reach(Lt2Light sun)
{
    return sun.position.w > 0.0 ? sun.position.w : LT2_SUN_TOOL_REACH;
}

// a direction toward a point of the sun's disk for xi in [0, 1)^2 (its angular diameter's cone, sampled evenly over
// its solid angle as the old pass's sun_real: cos = 1 - r^2 (1 - cos(half))).
// Uses s.colour.w (already precomputed cos(0.5 * diameter)) to avoid cos() SFU + duplicate 64B lt2_sun() fetch.
vec3 lt2_sun_direction_from(int index, Lt2Light s, vec2 xi)
{
    Lt2LightMore m = lt2_light_more(uint(index));
    vec2 disk = lt2_concentric(xi);
    float half_cos = s.colour.w > 0.0 ? s.colour.w : cos(0.5 * s.extent.x);
    float r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos);
    float sine = sqrt(max(1.0 - c * c, 0.0));
    vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
    return normalize(s.axis.xyz * c + (m.left * around.x + m.up * around.y) * sine);
}

vec3 lt2_sun_direction(int index, vec2 xi)
{
    return lt2_sun_direction_from(index, lt2_sun(index), xi);
}

// ---------- the changing lights that reach a point

// the changing lights that can reach the point p: their first index in the lights' list and their count (none: 0, 0)
uvec2 lt2_lights_at(vec3 p)
{
    if (pass.lane[LT2_LANE_LIGHTS].y == 0u)
        return uvec2(0u);
    ivec3 c = clamp(ivec3(floor(p / LT2_CELL)), ivec3(-1023, -1023, -511), ivec3(1022, 1022, 510));
    uint key = uint(c.x + 1024) | uint(c.y + 1024) << 11 | uint(c.z + 512) << 22;
    ivec3 m = c & ivec3(127, 127, 63);
    uvec4 head = texelFetch(lt2_uint[LT2_IMAGE_OWN_LIGHTS], ivec2(m.x, m.z * 128 + m.y), 0);
    if (head.x != key)
        return uvec2(0u);
    // (the list's first word in the lists' buffer, its count)
    return uvec2(head.z, head.y);
}

// Extended cell query returning (first, count, head_w) where head_w bit 31 indicates an O(1) Vose alias table.
uvec3 lt2_lights_at_ex(vec3 p)
{
    if (pass.lane[LT2_LANE_LIGHTS].y == 0u)
        return uvec3(0u);
    ivec3 c = clamp(ivec3(floor(p / LT2_CELL)), ivec3(-1023, -1023, -511), ivec3(1022, 1022, 510));
    uint key = uint(c.x + 1024) | uint(c.y + 1024) << 11 | uint(c.z + 512) << 22;
    ivec3 m = c & ivec3(127, 127, 63);
    uvec4 head = texelFetch(lt2_uint[LT2_IMAGE_OWN_LIGHTS], ivec2(m.x, m.z * 128 + m.y), 0);
    if (head.x != key)
        return uvec3(0u);
    return uvec3(head.z, head.y, head.w);
}

// the list's index-th light's row in the lights' image (an index of lt2_lights_at's range)
uint lt2_light_row(uint index)
{
    return LT2_LIGHT_ROW_CHANGING + lt2_buffers[LT2_LISTS_BUFFER].words[index];
}

// PT cell lists append integer CDF endpoints and the explicitly lit flashlight's slot.
uint lt2_changing_flashlight(uvec2 range)
{
    if (range.y == 0u)
        return 0xffffffffu;
    uint slot = lt2_buffers[LT2_LISTS_BUFFER].words[range.x + 2u * range.y];
    return slot == 0xffffffffu ? slot : LT2_LIGHT_ROW_CHANGING + slot;
}

// Draw a further light. Each interval contains exactly its mass in the 31-bit draw.
uint lt2_sample_changing(uvec2 range, uint random_word, out float probability)
{
    uint cdf = range.x + range.y;
    uint sample_value = random_word >> 1;
    uint low = 0u, high = range.y;
    while (low < high)
    {
        uint mid = low + (high - low) / 2u;
        if (sample_value < lt2_buffers[LT2_LISTS_BUFFER].words[cdf + mid])
            high = mid;
        else
            low = mid + 1u;
    }
    probability = 0.0;
    if (low == range.y)
        return 0xffffffffu;
    uint before = low == 0u ? 0u : lt2_buffers[LT2_LISTS_BUFFER].words[cdf + low - 1u];
    uint mass = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + low] - before;
    probability = float(mass) * (1.0 / 2147483648.0);
    return lt2_light_row(range.x + low);
}

// O(1) Vose alias changing-light draw when head.w bit 31 is set; falls back cleanly to binary search otherwise.
uint lt2_sample_changing_fast(uvec3 range_ex, uint random_word, out float probability)
{
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
    {
        probability = 0.0;
        return 0xffffffffu;
    }
    if ((range_ex.z & 0x80000000u) == 0u)
        return lt2_sample_changing(range, random_word, probability);
    uint r_hi = random_word >> 16u;
    uint r_lo = random_word & 0xFFFFu;
    uint bucket = min((r_hi * range.y) >> 16u, range.y - 1u);
    uint aword = lt2_buffers[LT2_LISTS_BUFFER].words[range.x + 2u * range.y + 1u + bucket];
    uint pq = aword >> 16u;
    uint chosen = (pq == 65535u || r_lo < pq) ? bucket : (aword & 0xFFFFu);
    if (chosen >= range.y)
    {
        probability = 0.0;
        return 0xffffffffu;
    }
    uint cdf = range.x + range.y;
    uint before = chosen == 0u ? 0u : lt2_buffers[LT2_LISTS_BUFFER].words[cdf + chosen - 1u];
    uint mass = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + chosen] - before;
    probability = float(mass) * (1.0 / 2147483648.0);
    return lt2_light_row(range.x + chosen);
}

// the list's index-th light (an index of lt2_lights_at's range)
Lt2Light lt2_light(uint index)
{
    return lt2_light_record(lt2_light_row(index));
}

// ---------- the still lights (the bake's, lane C's: the suns are lt2_sun's)

uint lt2_still_count()
{
    return pass.lane[LT2_LANE_LIGHTS].z;
}

uint lt2_still_row(uint index)
{
    return LT2_LIGHT_ROW_STILL + index;
}

// ---------- a light's light at a point (the old pass's: lt/di.glsl's di_light, lt/e1.frag's helpers)

// the range window: (1 - (d / range)^4)^2; 1 where the light has no range
float lt2_range_window(float d, float range)
{
    if (range <= 0.0)
        return 1.0;
    if (d >= range)
        return 0.0;
    float x = d / range, x2 = x * x, w = clamp(1.0 - x2 * x2, 0.0, 1.0);
    return w * w;
}

// a spot's cone at the emitter's cosine e (inner, outer: -1 none)
float lt2_cone_ramp(float e, float inner, float outer)
{
    if (outer <= -1.0)
        return 1.0;
    if (inner <= outer)
        return e > outer ? 1.0 : 0.0;
    return clamp((e - outer) / (inner - outer), 0.0, 1.0);
}

// the flashlight's cookie (the gel's brightness, gamma), bilinear, at a, b in -1 to 1 (each axis warped, xgpu.h)
float lt2_cookie_byte(int x, int y)
{
    int k = y * LT2_COOKIE_SIZE + x, t = k >> 4;
    uvec4 words = texelFetch(lt2_uint[LT2_IMAGE_OWN_LIGHTS], ivec2(t & (LT2_GRID_WIDTH - 1),
        LT2_COOKIE_ROW + t / LT2_GRID_WIDTH), 0);
    return float((words[(k >> 2) & 3] >> uint((k & 3) * 8)) & 255u) / 255.0;
}

float lt2_cookie(float a, float b)
{
    if (!LT2_LIGHTS_COOKIE_ON)
        return 1.0;
    vec2 xy = (vec2(sign(a) * sqrt(abs(a)), sign(b) * sqrt(abs(b))) * 0.5 + 0.5) * float(LT2_COOKIE_SIZE) - 0.5;
    vec2 f = floor(xy), t = xy - f;
    ivec2 i0 = clamp(ivec2(f), ivec2(0), ivec2(LT2_COOKIE_SIZE - 1));
    ivec2 i1 = clamp(ivec2(f) + 1, ivec2(0), ivec2(LT2_COOKIE_SIZE - 1));
    return mix(mix(lt2_cookie_byte(i0.x, i0.y), lt2_cookie_byte(i1.x, i0.y), t.x),
        mix(lt2_cookie_byte(i0.x, i1.y), lt2_cookie_byte(i1.x, i1.y), t.x), t.y);
}

// the emitter's point nearest p: a line light's on its segment, any other light's its middle
vec3 lt2_light_nearest(Lt2Light l, vec3 p)
{
    if (int(l.axis.w + 0.5) != LT2_LIGHT_LINE)
        return l.position.xyz;
    return l.position.xyz + l.axis.xyz * clamp(dot(p - l.position.xyz, l.axis.xyz), -l.extent.z, l.extent.z);
}

// exact nearest point on any finite-area emitter (rectangle, capsule, line) using its full frame
vec3 lt2_light_nearest(Lt2Light l, Lt2LightMore m, vec3 p)
{
    int shape = int(l.axis.w + 0.5);
    if (shape == LT2_LIGHT_LINE)
        return l.position.xyz + l.axis.xyz * clamp(dot(p - l.position.xyz, l.axis.xyz), -l.extent.z, l.extent.z);
    if (shape == LT2_LIGHT_RECTANGLE)
    {
        vec3 d = p - l.position.xyz;
        float sx = clamp(dot(d, m.left), -max(l.extent.z, 0.0), max(l.extent.z, 0.0));
        float sy = clamp(dot(d, m.up), -max(l.extent.x, 0.0), max(l.extent.x, 0.0));
        return l.position.xyz + m.left * sx + m.up * sy;
    }
    if (shape == LT2_LIGHT_CAPSULE)
    {
        float sx = clamp(dot(p - l.position.xyz, m.left), -max(l.extent.z, 0.0), max(l.extent.z, 0.0));
        return l.position.xyz + m.left * sx;
    }
    return l.position.xyz;
}

// the distance squared from the emitter (a line's segment, any other's middle) to the box low..high: the two nearest
// points by turns (each convex: a middle's exact at once, a segment's within a hair after three)
float lt2_light_box_d2(Lt2Light l, vec3 low, vec3 high)
{
    vec3 q = lt2_light_nearest(l, 0.5 * (low + high)), b = clamp(q, low, high);
    for (int k = 0; k < 3; k++)
    {
        q = lt2_light_nearest(l, b);
        b = clamp(q, low, high);
    }
    return dot(q - b, q - b);
}

// Numerically stable asinh(x) = sign(x) * ln(|x| + sqrt(x^2 + 1)): avoids catastrophic
// FP32 cancellation and log(0) = -Inf -> NaN when x is large and negative.
float lt2_asinh(float x)
{
    float ax = abs(x);
    float r = log(ax + sqrt(ax * ax + 1.0));
    return x < 0.0 ? -r : r;
}

// a line light's light at p as E / pi, unshadowed and before its window: its emission along it P / 2h (1 + k s / h), s
// from its middle, k its ramp (extent.w, -1 to 1: a beam hottest at its foot and thinning as it rises; its power P
// whatever k is), each piece a point, cos / d^2 integrated exactly over it, the cosine toward shaded, the part behind
// the geometric normal's plane cut off (the segment's points relative to p, v + t u: v from p square to the axis, t
// along it, s = t - along; n.(v + t u) > 0 the part in front). The axis's distance softened smoothly by the emitter's
// body (extent.x). Its limit as h goes to 0 is a point's cos / d^2: the same light, made long
float lt2_line_light(Lt2Light l, vec3 p, vec3 n, vec3 shaded)
{
    vec3 u = l.axis.xyz, c = l.position.xyz - p;
    if (dot(u, u) < 1.0e-12)
        return 0.0;
    float h = max(l.extent.z, 1.0e-4), along = dot(c, u);
    vec3 v = c - along * u;
    float t0 = along - h, t1 = along + h, nv = dot(n, v), nu = dot(n, u);
    if (abs(nu) > 1.0e-6)
    {
        float cut = -nv / nu;
        if (nu > 0.0)
            t0 = max(t0, cut);
        else
            t1 = min(t1, cut);
    }
    else if (nv <= 0.0)
        return 0.0;
    if (!(t1 > t0))
        return 0.0;
    float r2_line = max(l.extent.x * l.extent.x, 1.0e-4);
    float d2 = dot(v, v) + r2_line, d = sqrt(d2);
    float r0 = sqrt(d2 + t0 * t0), r1 = sqrt(d2 + t1 * t1), a = dot(shaded, v), b = dot(shaded, u);
    float k = clamp(l.extent.w, -1.0, 1.0);
    // (of (a + b t) / (d2 + t^2)^(3/2) from t0 to t1, by t^0, t^1, t^2: i0 = t / (d2 r), i1 = -1 / r,
    // i2 = asinh(t / d) - t / r)
    float i0 = t1 / (d2 * r1) - t0 / (d2 * r0), i1 = 1.0 / r0 - 1.0 / r1;
    float i2 = lt2_asinh(t1 / d) - lt2_asinh(t0 / d) - t1 / r1 + t0 / r0;
    float e = (1.0 - k * along / h) * (a * i0 + b * i1) + (k / h) * (a * i1 + b * i2);
    return max(e, 0.0) / (2.0 * h);
}

// a line light's point that gives p the most light, for p's shadow ray (n the receiver's normal): its integrand's
// peak, (a + b t) / (d2 + t^2)^(3/2) at t = 2 b d2 / (3 a + sqrt(9 a^2 + 8 b^2 d2)) (a = n.v, b = n.u), kept on the
// segment's part in front of p. Its nearest point is that for a wall beside it (b = 0); for the ground under a column
// the peak is up it, where the light comes from, not at its foot behind a ledge
vec3 lt2_line_peak(Lt2Light l, vec3 p, vec3 n)
{
    vec3 u = l.axis.xyz, c = l.position.xyz - p;
    if (dot(u, u) < 1.0e-12)
        return l.position.xyz;
    float h = max(l.extent.z, 1.0e-4), along = dot(c, u);
    vec3 v = c - along * u;
    float d2 = dot(v, v) + max(l.extent.x * l.extent.x, 1.0e-4), a = dot(n, v), b = dot(n, u);
    float denom = 3.0 * a + sqrt(max(9.0 * a * a + 8.0 * b * b * d2, 0.0));
    float t = denom > 1.0e-8 ? (2.0 * b * d2 / denom) : (b > 0.0 ? along + h : along - h);
    float t0 = along - h, t1 = along + h;
    if (abs(b) > 1.0e-6)
    {
        float cut = -a / b;
        if (b > 0.0)
            t0 = max(t0, cut);
        else
            t1 = min(t1, cut);
    }
    return p + v + u * clamp(t, t0, max(t0, t1));
}

// the light's gel at p (linear: the old pass's pow(gel, 2.2)): 1 none; the cookie's from the gel's origin (0 outside
// its frame), a gel cube's from the emitter's middle (lt/e1.frag's gel_cube), the flashlight's cube from the gel's
// origin (its texels whole: the cookie's 80 squared, warped, lost the gel's rings)
vec3 lt2_light_gel(Lt2Light l, Lt2LightMore m, vec3 p)
{
    if (l.extent.y == 0.0)
        return vec3(1.0);
    vec3 f = l.axis.xyz;
    if (l.extent.y < 0.0)
    {
        vec3 v = p - m.gel_origin;
        float z = dot(v, f);
        if (z <= 1.0e-4 || l.extent.z <= 0.0)
            return vec3(0.0);
        float a = dot(v, m.left) / (z * l.extent.z), b = dot(v, m.up) / (z * l.extent.z);
        if (abs(a) >= 1.0 || abs(b) >= 1.0)
            return vec3(0.0);
        return vec3(pow(max(lt2_cookie(a, b), 0.0), 2.2));
    }
    // (the flashlight's gel from where the game projects it, behind the eye, as the cookie is: its lamp is its emitter)
    vec3 v = p - ((m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u ? m.gel_origin : l.position.xyz);
    vec3 gel_dir = dot(v, v) > 1.0e-12 ? vec3(dot(v, f), dot(v, m.left), dot(v, m.up)) : vec3(1.0, 0.0, 0.0);
    vec3 c = textureLod(lt2_gel_cubes[nonuniformEXT(int(l.extent.y) - 1)], gel_dir, 0.0).rgb;
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

// the light's middle as a pixel sees it: the emitter's, but the view's flashlight at the weapon in hand's pixels
// (first_person: the receiver is the view's own weapon), whose light there is the game's from behind the eye (the old
// pass's di_centre)
vec3 lt2_light_centre(Lt2Light l, Lt2LightMore m, bool first_person)
{
    return first_person && (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u && int(l.axis.w) == LT2_LIGHT_SPOT ?
        m.gel_origin : l.position.xyz;
}

// a point on the emitter's finite area for xi in [0, 1)^2 (0.5, 0.5: its middle), about centre:
// - RECTANGLE: uniform sample over [-half_len, +half_len] x [-half_width, +half_width] in (m.left, m.up)
// - CAPSULE: uniform point along segment [-half_len, +half_len] along m.left + perpendicular tube radius offset facing p
// - POINT / LINE: concentric disk facing p
// - SPOT (disk) / PANEL: concentric disk of radius extent.x in (m.left, m.up)
vec3 lt2_light_point(Lt2Light l, Lt2LightMore m, vec3 centre, vec3 p, vec2 xi)
{
    int shape = int(l.axis.w + 0.5);
    if (shape == LT2_LIGHT_RECTANGLE)
    {
        float sx = (xi.x * 2.0 - 1.0) * max(l.extent.z, 0.0);
        float sy = (xi.y * 2.0 - 1.0) * max(l.extent.x, 0.0);
        return centre + m.left * sx + m.up * sy;
    }
    if (shape == LT2_LIGHT_CAPSULE)
    {
        float half_len = max(l.extent.z, 0.0);
        float rad = max(l.extent.x, 0.0);
        vec3 q_seg = centre + m.left * ((xi.x * 2.0 - 1.0) * half_len);
        if (!(rad > 0.0))
            return q_seg;
        vec3 to_p = p - q_seg;
        vec3 perp = to_p - m.left * dot(to_p, m.left);
        float p2 = dot(perp, perp);
        vec3 radial = p2 > 1.0e-12 ? (perp * inversesqrt(p2)) : m.up;
        vec3 tangent = cross(m.left, radial);
        float t2 = dot(tangent, tangent);
        tangent = t2 > 1.0e-12 ? (tangent * inversesqrt(t2)) : m.up;
        float u_rad = fract(xi.y * 1.61803399 + xi.x * 0.75487767);
        float ang = (xi.y * 2.0 - 1.0) * 1.57079633;
        float r_off = rad * sqrt(u_rad);
        return q_seg + radial * (r_off * cos(ang)) + tangent * (r_off * sin(ang));
    }
    vec2 disk = lt2_concentric(xi) * l.extent.x;
    // (a line's: its disk about its segment's point nearest p)
    if (shape == LT2_LIGHT_LINE)
        centre += l.axis.xyz * clamp(dot(p - centre, l.axis.xyz), -l.extent.z, l.extent.z);
    if (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE)
    {
        vec3 to_p = p - centre;
        float len2 = dot(to_p, to_p);
        vec3 w = len2 > 1.0e-12 ? to_p * inversesqrt(len2) : vec3(0.0, 0.0, 1.0);
        vec3 a = normalize(abs(w.z) < 0.9 ? cross(w, vec3(0.0, 0.0, 1.0)) : cross(w, vec3(1.0, 0.0, 0.0)));
        return centre + a * disk.x + cross(w, a) * disk.y;
    }
    return centre + m.left * disk.x + m.up * disk.y;
}

// the light at p from the emitter's point q, unshadowed, as E / pi (n the geometric normal, shaded the bump-mapped
// one): power x profile x max(dot(shaded, l), 0) x the range window x the gel; 0 where n faces away, past its range,
// outside its cone (the old pass's di_light; the window and the profile's floor by the emitter's radius as there)
vec3 lt2_light_unshadowed(Lt2Light l, Lt2LightMore m, vec3 q, vec3 p, vec3 n, vec3 shaded)
{
    // (a line's: its segment's whole, whatever point of it q is; its window from its nearest point)
    if (int(l.axis.w + 0.5) == LT2_LIGHT_LINE)
    {
        float lit = lt2_line_light(l, p, n, shaded) * lt2_range_window(length(lt2_light_nearest(l, p) - p),
            l.position.w);
        return lit > 0.0 ? l.colour.rgb * lit : vec3(0.0);
    }
    vec3 to = q - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-12))
        return vec3(0.0);
    float inv_d = inversesqrt(d2);
    float d = d2 * inv_d;
    vec3 dir = to * inv_d;
    float window = lt2_range_window(d, l.position.w);
    float fl = dot(n, dir);
    if (fl <= 0.0 || window <= 0.0)
        return vec3(0.0);
    int shape = int(l.axis.w + 0.5);
    float r = max(l.extent.x, 0.0), r2 = r * r, e = dot(l.axis.xyz, -dir), profile;
    if (shape == LT2_LIGHT_SPOT)
    {
        if (e <= 0.0)
            return vec3(0.0);
        // Physical finite-aperture attenuation 1 / (d^2 + r_eff^2) (Lagarde/Frostbite):
        // preserves 96-99% long-range beam throw while preventing point-blank HDR whiteouts.
        float r_min = (m.flags & LT2_LIGHT_FLAG_HEADLIGHT) != 0u ? LT2_HEADLIGHT_MIN_RADIUS :
            (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u ? LT2_FLASHLIGHT_MIN_RADIUS :
            LT2_SPOT_MIN_RADIUS;
        float r_eff = max(r, r_min);
        profile = lt2_cone_ramp(e, l.extent.w, l.colour.w) * e / (d2 + r_eff * r_eff);
    }
    else if (shape == LT2_LIGHT_PANEL)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = e * r2 / max(r2 + d2, 1.0e-8);
    }
    else if (shape == LT2_LIGHT_RECTANGLE)
    {
        // Flux-normalized 1-sample Monte Carlo area estimator for total linear RGB power:
        // uniform PDF 1/A cancels emitter area A = 4*half_len*half_width so resizing the
        // rectangle preserves total integrated flux while shaping shadows & highlights.
        // Tiny near-field singularity guard r_min = 0.015 (r_min^2 = 0.000225).
        if (e <= 0.0)
            return vec3(0.0);
        float cone = l.colour.w > -0.99 ? lt2_cone_ramp(e, l.extent.w, l.colour.w) : 1.0;
        profile = cone * e / (d2 + 0.000225);
    }
    else if (shape == LT2_LIGHT_CAPSULE)
    {
        // Flux-normalized 1-sample estimator along finite capsule segment + tube cross-section:
        // uniform segment PDF 1/(2*half_len) cancels segment length so total flux is invariant.
        float r2_cap = max(r2, 0.0004);
        if (dot(l.axis.xyz, l.axis.xyz) > 0.5 && l.colour.w > -0.99)
        {
            if (e <= 0.0)
                return vec3(0.0);
            profile = lt2_cone_ramp(e, l.extent.w, l.colour.w) * e / (d2 + r2_cap);
        }
        else
        {
            profile = 1.0 / (d2 + r2_cap);
        }
    }
    else
    {
        // Smooth finite-radius attenuation 1 / (d^2 + r2_eff): eliminates 1/d^2 singularities
        // when projectiles/sparks sit centimeters from geometry, while capping expanding
        // fireball radius so detonations stay punchy. Check PROJECTILE before GLOWING because
        // Halo sets GLOWING on projectiles with visible_radius > 0.
        float r2_eff = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u ?
            clamp(r2, LT2_PROJECTILE_MIN_RADIUS2, LT2_GLOWING_MAX_RADIUS2) :
            (m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u ?
            clamp(r2, LT2_GLOWING_MIN_RADIUS2, LT2_GLOWING_MAX_RADIUS2) :
            max(r2, LT2_POINT_MIN_RADIUS2);
        profile = 1.0 / (d2 + r2_eff);
    }
    // Tame grazing bump-map shadow terminator when shaded != geometric normal n (identity when shaded == n).
    float cos_l = mix(fl, max(dot(shaded, dir), 0.0), smoothstep(0.02, 0.35, fl));
    float lit = profile * cos_l * window;
    if (lit <= 0.0)
        return vec3(0.0);
    // (the flashlight LT2_FLASHLIGHT_GAIN times its derived power: the game's light reads dim beside a torch
    // ray-traced, and the view's eye adaptation (lt2_final.comp's exposure) takes the hot spot close up;
    // effect/explosion glowing emitters get LT2_GLOWING_GAIN so plasma detonations light walls & valleys)
    float gain = (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u ? LT2_FLASHLIGHT_GAIN :
        (m.flags & LT2_LIGHT_FLAG_HEADLIGHT) != 0u ? LT2_HEADLIGHT_GAIN :
        ((m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u && (m.flags & LT2_LIGHT_FLAG_PROJECTILE) == 0u) ? LT2_GLOWING_GAIN :
        1.0;
    return l.colour.rgb * (lit * gain) * lt2_light_gel(l, m, p);
}

// the light at p from its emitter's middle, unshadowed, as E / pi, the one definition every lane lights by (lane C's
// bake, lane G's probes, lane F's direct light): lt2_light_unshadowed's with n the normal both ways, no gel (a record
// alone has not its frame: the row's form below has). A sun: colour x max(dot(n, axis), 0) (its colour is already
// E / pi at normal incidence: not divided by pi again)
vec3 lt2_light_irradiance(Lt2Light light, vec3 p, vec3 n)
{
    if (int(light.axis.w) == LT2_LIGHT_SUN)
        return light.colour.rgb * max(dot(n, light.axis.xyz), 0.0);
    Lt2LightMore none;
    none.up = vec3(0.0);
    none.flags = 0u;
    none.left = vec3(0.0);
    none.unlit = 0u;
    none.gel_origin = light.position.xyz;
    none.owner = 0u;
    none.carrier = 0u;
    none.id = 0u;
    none.emitter = 0u;
    light.extent.y = 0.0;
    return lt2_light_unshadowed(light, none, light.position.xyz, p, n, n);
}

// the same of a row of the lights' image (a changing light's, lt2_light_row; a still one's, lt2_still_row; a sun's,
// its index), its gel with it
vec3 lt2_light_irradiance(uint row, vec3 p, vec3 n)
{
    Lt2Light light = lt2_light_record(row);
    if (int(light.axis.w) == LT2_LIGHT_SUN)
        return lt2_light_irradiance(light, p, n);
    return lt2_light_unshadowed(light, lt2_light_more(row), light.position.xyz, p, n, n);
}

// ---------- by the list's index (lt2_lights_at's range), lane F's

// the light's gel at p, linear (1 none)
vec3 lt2_light_gel(uint index, vec3 p)
{
    uint row = lt2_light_row(index);
    return lt2_light_gel(lt2_light_record(row), lt2_light_more(row), p);
}

// x its owner (the flashlight's wearer; a held weapon's holder), y its carrier (the part it is on), z the instance it
// leaves unlit (a projectile's own body): the scene's instances' custom indices (the owner, world_rt_owner's),
// 0xffffffff none
uvec3 lt2_light_owners(uint index)
{
    Lt2LightMore m = lt2_light_more(lt2_light_row(index));
    uvec3 owners = uvec3(m.owner, m.carrier, m.unlit);
    return mix(owners, uvec3(0xffffffffu), equal(owners, uvec3(0u)));
}

// its identity, the same in every cell's list and from frame to frame while it is listed: its slot
uint lt2_light_id(uint index)
{
    return lt2_light_row(index) - LT2_LIGHT_ROW_CHANGING;
}

#endif
