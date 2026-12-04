// LT2_BAKE.GLSL
//
// lt2, lane C: the bake's own kernels' parts (lt/lt2_bake*.comp; xgpu_vulkan_lt2_bake.c), after lt2_common.glsl and
// lt2_still.glsl (the texels' layout). Not an interface: only the bake's kernels include it (it defines unfold and
// cone_footprint for lt/material.glsl, which it includes).
//
// A sample of a texel (lt/lt2_bake.comp) takes, at a point of the texel's hat support (lt/store_bake.glsl's
// placement: a sub-triangle about the lattice point, the hat's density in it, moved onto the surface the vertex
// normals describe, Hanika 2021), at the triangle's interpolated normal:
//   - the still lamps' direct light: RIS over LT2_BAKE_CANDIDATES lamps drawn by their power (the level's emissive
//     triangles, each drawn by the solid angle it fills where that is well defined; lane D's still point, spot and
//     panel lights, by lane D's own functions), one shadow ray through the still world (LT2_BAKE_MASK_STILL: the
//     structure and the scenery that never moves), alpha-tested, tinted by the transparent surfaces it passes; its
//     direction for the dominant direction;
//   - each sun's visibility (lane D's first LT2_BAKE_SUNS_HELD suns: one ray a sun, along its axis where its disk is
//     sharp, else a point of its disk, as lane F's lt2_suns draws them), for the bounce and the bake's readers;
//   - the gather: the sky's light, the glowing surfaces' (their emission as drawn, where no lamp of the bake's is
//     theirs) and every bounce, two techniques by the balance heuristic: one cosine ray (at its hit the still world's
//     light there, albedo times the bake's light at its texels, or at a hit of no texels its
//     suns' and lamps' direct light and one cosine ray's light more, the sky's or the next surface's: lt2_bake.comp's
//     lt2_bake_hit_light; the sky's where it leaves the scene) and one ray drawn from the sky map by its
//     luminance (lt/sky.glsl's tables). The two directions are the sample's R4 point (Roberts' generalized golden
//     ratio, a start of the texel's own): the texel's samples are a low-discrepancy set over its hemisphere, so its
//     error falls faster than a random set's.
// Every sample adds to the texel's sums (lt/lt2_still.glsl); the bake's rounds and its smoothing are
// xgpu_vulkan_lt2_bake.c's.

#ifndef LT2_BAKE_GLSL
#define LT2_BAKE_GLSL

// the lamps' buffer (xgpu_vulkan_lt2_bake.c's): its header (the lamps' count, the suns', the lamps' total power, 0),
// LT2_BAKE_SUNS suns of 16 words (the light list's, for the disk cache's key alone: the kernels read lane D's suns,
// lt2_sun, so their visibilities are of lane F's suns in lane F's order), then the lamps (16
// words each: lt2_bake_lamp), then their alias table (2 words each: the chance a bucket keeps its own lamp, its alias)
#define LT2_BAKE_LAMPS_BUFFER (LT2_BUFFER_OWN_STILL + 1)
#define LT2_BAKE_LIST_BUFFER (LT2_BUFFER_OWN_STILL + 2)
#define LT2_BAKE_SUNS 8u
#define LT2_BAKE_LAMPS_AT (4u + LT2_BAKE_SUNS * 16u)
#define LT2_BAKE_LAMP_TRIANGLE 0u
// (lane D's still light: its index in lane D's still list, word 4; lt/lt2_lights.glsl evaluates it)
#define LT2_BAKE_LAMP_STILL 3u
#define LT2_BAKE_CANDIDATES 8
// (lane D's still light's profile's floor where its emitter has no radius: 1 / d^2 no nearer than this, world units^2)
#define LT2_BAKE_LAMP_NEAREST2 0.0025
// (a dispatch's threads a row: its groups of 64 in x at most 16384, rows in y)
#define LT2_BAKE_ROW (16384u * 64u)
// the own words' flags: the work's texels are the list's (LT2_BAKE_LIST_BUFFER), not a run
#define LT2_BAKE_FROM_LIST 1u
// how far a sample's rays reach (past any BSP: lt/e1.frag's SUN_REACH)
#define LT2_BAKE_REACH 4096.0
#define LT2_BAKE_PI 3.14159265358979323846

// the still world the bake's rays meet: the structure (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_STRUCTURE, the static
// placements it holds with it) and the objects classed still (XGPU_VULKAN_INSTANCE_STILL: scenery that can never
// move, xgpu_vulkan_rt.c's rt_instance_of)
#define RT_MASK_STRUCTURE 0x01u
#define LT2_BAKE_MASK_STILL 0x41u
// (the instances the walks below meet: the still world's, but where an includer names others first: lt2's reference,
// lt/lt2_reference.comp, the whole scene's)
#ifndef LT2_BAKE_MASK_TRACED
#define LT2_BAKE_MASK_TRACED LT2_BAKE_MASK_STILL
#endif

// ---------- the work's texel

// the dispatch's k-th texel: its index, false past the work
bool lt2_bake_texel(uint first, uint count, uint flags, out uint t)
{
    uint k = gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * LT2_BAKE_ROW;
    t = 0u;
    if (k >= count)
        return false;
    t = (flags & LT2_BAKE_FROM_LIST) != 0u ? lt2_buffers[LT2_BAKE_LIST_BUFFER].words[first + k] : first + k;
    return t < table.words[LT2_BAKE_HEADER + 3u] && table.words[LT2_BAKE_HEADER] != 0u;
}

void lt2_bake_put(uint t, uint q, vec4 v)
{
    uint at = t * LT2_BAKE_TEXEL_WORDS + q * 4u;
    uvec4 w = floatBitsToUint(v);
    lt2_buffers[LT2_BUFFER_OWN_STILL].words[at] = w.x;
    lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 1u] = w.y;
    lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 2u] = w.z;
    lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 3u] = w.w;
}

// the texel's triangle (the last whose first texel is at most t: the table's words are in order), its R and its
// lattice point (i, j); false where the triangle has none
bool lt2_bake_point(uint t, out uint triangle, out uint r, out uint i, out uint j)
{
    uint table_at = table.words[LT2_BAKE_HEADER], triangles = table.words[LT2_BAKE_HEADER + 2u];
    uint lo = 0u, hi = triangles - 1u;
    while (lo < hi)
    {
        uint mid = (lo + hi + 1u) >> 1;
        if ((table.words[table_at + mid] >> 10) <= t)
            lo = mid;
        else
            hi = mid - 1u;
    }
    uint word = table.words[table_at + lo], local = t - (word >> 10);
    triangle = lo;
    r = word & LT2_BAKE_MOST_R;
    i = j = 0u;
    if (r == 0u)
        return false;
    float a2 = float(2u * r + 3u);
    j = uint(max(floor(0.5 * (a2 - sqrt(max(a2 * a2 - 8.0 * float(local), 0.0)))), 0.0));
    while (j > 0u && lt2_bake_index(0u, j, r) > local)
        j--;
    while (j < r && lt2_bake_index(0u, j + 1u, r) <= local)
        j++;
    i = local - lt2_bake_index(0u, j, r);
    return i + j <= r;
}

// ---------- numbers

float lt2_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

uint lt2_bake_next(inout uint h)
{
    h = h * 747796405u + 2891336453u;
    uint w = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (w >> 22u) ^ w;
}

float lt2_bake_random(inout uint h)
{
    return float(lt2_bake_next(h) >> 8) * (1.0 / 16777216.0);
}

// the texel's s-th point of the R4 sequence (the generalized golden ratio's, phi the root of x^5 = x + 1) from a
// start of the texel's own
vec4 lt2_bake_r4(uint t, float s)
{
    const vec4 alpha = vec4(0.85667488385450930, 0.73388185658578310, 0.62870011112196190, 0.53859326073829130);
    vec4 start = vec4(pcg4d(uvec4(t, 0x52344c54u, 0x42414b45u, 1u)) >> 8) * (1.0 / 16777216.0);
    // (s exact in floats to 2^24; fract of the product's rounding is the sequence's to ~1e-7 a step)
    return fract(start + fract(s * alpha));
}

// ---------- directions

vec3 unfold(vec2 e)
{
    return lt2_unfold(e);
}

void lt2_bake_frame(vec3 n, out vec3 t, out vec3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n.z), c = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = vec3(c, s + n.y * n.y * a, -n.y);
}

vec3 lt2_bake_cosine(vec3 n, vec2 xi)
{
    vec3 t, b;
    lt2_bake_frame(n, t, b);
    float r = sqrt(xi.x), phi = 2.0 * LT2_BAKE_PI * xi.y;
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0 - xi.x, 0.0)));
}

vec2 lt2_bake_concentric(vec2 xi)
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

// a point moved off a surface of normal n by its position's floating-point error alone (lt/e1.frag's offset_ray,
// Wachter and Binder 2019)
vec3 lt2_bake_offset(vec3 p, vec3 n)
{
    const float origin = 1.0 / 32.0, float_scale = 1.0 / 65536.0, int_scale = 256.0;
    ivec3 of_i = ivec3(int_scale * n);
    vec3 p_i = intBitsToFloat(floatBitsToInt(p) + ivec3(mix(vec3(of_i), vec3(-of_i), lessThan(p, vec3(0.0)))));
    return vec3(abs(p.x) < origin ? p.x + float_scale * n.x : p_i.x, abs(p.y) < origin ? p.y + float_scale * n.y : p_i.y,
        abs(p.z) < origin ? p.z + float_scale * n.z : p_i.z);
}

// ---------- the hit table's surfaces (lt/e1.frag's, for the bake's rays)

// a ray cone's footprint on a triangle (lt/e1.frag's cone_footprint, which lt/material.glsl reads)
void cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    float s = d.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + d.z), c = d.x * d.y * a;
    vec3 across[2] = vec3[2](vec3(1.0 + s * d.x * d.x * a, s * c, -s * d.x), vec3(c, s + d.y * d.y * a, -d.y));
    vec2 duv[2];
    for (int k = 0; k < 2; k++)
    {
        vec3 v = across[k] * wide;
        v -= d * (dot(v, plane) / facing);
        float wy = dot(cross(v, e2), plane) / area, wz = dot(cross(e1, v), plane) / area;
        duv[k] = wy * (uv[1] - uv[0]) + wz * (uv[2] - uv[0]);
    }
    dx = duv[0];
    dy = duv[1];
}

#include "material.glsl"
#include "lt2_lights.glsl"

// (lt/e1.frag's: a transparent material's flag and transmission)
#define LT2_MATERIAL_TRANSPARENT 4u
#define LT2_TRANSMISSION_ALPHA 2u
#define LT2_TRANSMISSION_MODE_SHIFT 24
#define LT2_TRANSMISSION_SCALE 127.0

uint lt2_bake_candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

// a geometry-1 candidate's alpha map's texel at the footprint of the ray's cone there (lt/e1.frag's candidate_texel)
vec4 lt2_bake_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
    vec2 uv[3];
    vec3 position[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)], first = attributes + index * 6u, where = positions + index * 3u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        position[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
            uintBitsToFloat(table.words[where + 2u]), 1.0);
    }
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    vec2 dx, dy;
    cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
        position[2] - position[0], uv, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

// a candidate: taken (an opaque one, an alpha-tested one whose map passes), or not and through the light it lets
// through (a transparent one's transmission, linear: lt/e1.frag's candidate_taken)
bool lt2_bake_candidate(rayQueryEXT q, vec3 d, vec2 cone, out vec3 through)
{
    through = vec3(1.0);
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = lt2_bake_candidate_material(q);
    bool transparent = (table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) != 0u;
    vec4 texel = !transparent || table.words[at + 4u] != 0u ? lt2_bake_candidate_texel(q, d, cone, at) : vec4(1.0);
    if (!transparent)
        return texel.a > uintBitsToFloat(table.words[at + 3u]);
    uint word = table.words[at + 15u];
    vec3 let_through = (word >> LT2_TRANSMISSION_MODE_SHIFT) == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * texel.rgb;
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

// the light the still world (its structure and still objects) lets through the segment from origin along d for
// t_max: 0 where it is blocked, else the product of the transparent surfaces' transmissions on it
vec3 lt2_bake_visible(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, LT2_BAKE_MASK_TRACED, origin, 0.0,
        d, t_max))
    {
        vec3 let_through;
        if (lt2_bake_candidate(q, d, cone, let_through))
            rayQueryConfirmIntersectionEXT(q);
        else
            through *= let_through;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return vec3(0.0);
    return through;
}

// a ray's nearest hit in the still world (alpha-tested), and the light the transparent surfaces short of it let
// through (a second walk of the non-opaque geometry alone, to the hit)
struct Lt2BakeHit
{
    bool hit;
    float t;
    vec3 through;
    Committed c;
    uint instance;
};

Lt2BakeHit lt2_bake_trace(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    Lt2BakeHit hit;
    hit.hit = false;
    hit.t = t_max;
    hit.through = vec3(1.0);
    hit.instance = 0u;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, LT2_BAKE_MASK_TRACED, origin, 0.0, d, t_max))
    {
        vec3 unused;
        if (lt2_bake_candidate(q, d, cone, unused))
            rayQueryConfirmIntersectionEXT(q);
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
    {
        hit.hit = true;
        hit.c = hit_committed(q);
        hit.t = hit.c.t;
        hit.instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
    }
    rayQueryEXT again;
    LT2_RAY_WALK(again, rayQueryInitializeEXT(again, scene, gl_RayFlagsCullOpaqueEXT, LT2_BAKE_MASK_TRACED, origin, 0.0,
        d, hit.t))
    {
        vec3 let_through;
        if (!lt2_bake_candidate(again, d, cone, let_through))
            hit.through *= let_through;
    }
    return hit;
}

// ---------- the sky map (lt/sky.glsl's layout, read from LT2_IMAGE_SKY: xgpu_vulkan_lt_sky_image)

#include "sky.glsl"

bool lt2_sky_made()
{
    return textureSize(lt2_float[LT2_IMAGE_SKY], 0).x == 2 * SKY_SIZE && pass.sky.x != 0u;
}

vec4 lt2_sky_fetch(ivec2 t)
{
    return texelFetch(lt2_float[LT2_IMAGE_SKY], t, 0);
}

// the sky's light along d (lt/sky.glsl's sky_light: its radiance where the sky is a light)
vec3 lt2_sky_light(vec3 d)
{
    if (!lt2_sky_made() || !(lt2_sky_fetch(ivec2(SKY_SIZE, SKY_SH_ROW)).a > 0.0))
        return vec3(0.0);
    vec2 q = sky_square(normalize(d)) * float(SKY_SIZE) - 0.5;
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    ivec2 top = ivec2(SKY_SIZE - 1);
    vec3 a = lt2_sky_fetch(clamp(i, ivec2(0), top)).rgb;
    vec3 b = lt2_sky_fetch(clamp(i + ivec2(1, 0), ivec2(0), top)).rgb;
    vec3 c = lt2_sky_fetch(clamp(i + ivec2(0, 1), ivec2(0), top)).rgb;
    vec3 e = lt2_sky_fetch(clamp(i + ivec2(1, 1), ivec2(0), top)).rgb;
    return mix(mix(a, b, f.x), mix(c, e, f.x), f.y);
}

// (lt/sky.glsl's sky_texel_pdf and sky_alias_keeps, which it keeps with its own map's binding)
float lt2_sky_texel_pdf(float leaf, float root)
{
    precise float pdf = leaf / root * (1.0 / (4.0 * SKY_PI));
    return pdf;
}

bool lt2_sky_alias_keeps(vec4 e, inout vec2 u)
{
    bool keep = u.x < e.x;
    u.x = keep ? u.x / e.x : (u.x - e.x) / (1.0 - e.x);
    u = min(u, vec2(0.99999994));
    return keep;
}

float lt2_sky_root()
{
    return lt2_sky_made() ? lt2_sky_fetch(sky_level_texel(SKY_LEVELS, ivec2(0))).a : 0.0;
}

// lt/sky.glsl's sky_pdf and sky_sample, on the slot's map
float lt2_sky_pdf(vec3 d)
{
    float root = lt2_sky_root();
    if (!(root > 0.0))
        return 0.0;
    return lt2_sky_texel_pdf(lt2_sky_fetch(sky_level_texel(0, sky_texel(d))).a, root);
}

vec3 lt2_sky_sample(vec2 u, out float pdf)
{
    pdf = 0.0;
    float root = lt2_sky_root();
    if (!(root > 0.0))
        return vec3(0.0, 0.0, 1.0);
    vec2 q = u * float(SKY_BLOCKS);
    ivec2 b = min(ivec2(q), ivec2(SKY_BLOCKS - 1));
    u = min(q - vec2(b), vec2(0.99999994));
    vec4 e = lt2_sky_fetch(sky_block_entry(b));
    if (!lt2_sky_alias_keeps(e, u))
    {
        int i = int(e.y);
        b = ivec2(i % SKY_BLOCKS, i / SKY_BLOCKS);
    }
    q = u * float(SKY_BLOCK);
    ivec2 l = min(ivec2(q), ivec2(SKY_BLOCK - 1));
    u = min(q - vec2(l), vec2(0.99999994));
    ivec2 t = b * SKY_BLOCK + l;
    e = lt2_sky_fetch(sky_leaf_entry(t));
    float leaf = e.z;
    if (!lt2_sky_alias_keeps(e, u))
    {
        int i = int(e.y);
        t = b * SKY_BLOCK + ivec2(i % SKY_BLOCK, i / SKY_BLOCK);
        leaf = e.w;
    }
    pdf = lt2_sky_texel_pdf(leaf, root);
    return sky_direction((vec2(t) + u) / float(SKY_SIZE));
}

// ---------- the lamps

uint lt2_bake_word(uint at)
{
    return lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at];
}

float lt2_bake_float(uint at)
{
    return uintBitsToFloat(lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at]);
}

vec4 lt2_bake_vec4(uint at)
{
    return vec4(lt2_bake_float(at), lt2_bake_float(at + 1u), lt2_bake_float(at + 2u), lt2_bake_float(at + 3u));
}

// (lt/light_tree.glsl's triangle_draw: a point of a triangle drawn by the solid angle it fills seen from p where that
// is well defined (Arvo), xi made the point's area coordinates; its density over xi, 1 drawn by area)
#define LT2_SOLID_ANGLE_MIN 1.0e-3
#define LT2_SOLID_ANGLE_MAX 6.22
float lt2_bake_triangle_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi)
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
    xi = vec2(sum * sum, sum > 0.0 ? b2 / sum : 0.0);
    vec3 point = c0 + e1 * b1 + e2 * b2, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// lamp k's light at p (n: the normal the light is taken for; flat: the surface's own, whose side a ray leaves from),
// unshadowed, E / pi, for its point xi; its point (where the shadow ray ends) into y, and the density its point was
// drawn with into density (over area, a triangle's; 1 lane D's light's: its chance alone)
vec3 lt2_bake_lamp(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi, out vec3 y, out float density, out float bound)
{
    uint at = LT2_BAKE_LAMPS_AT + k * 16u;
    vec4 w0 = lt2_bake_vec4(at), w1 = lt2_bake_vec4(at + 4u), w2 = lt2_bake_vec4(at + 8u),
        w3 = lt2_bake_vec4(at + 12u);
    uint kind = lt2_bake_word(at + 3u);
    y = w0.xyz;
    density = 1.0;
    // (the most light, E / pi's luminance, the lamp can give a point: a triangle its radiance's, all of a point's
    // hemisphere filled with it; lane D's its colour's by its profile's floor, 1 / max(d^2, r^2))
    bound = lt2_luminance(w3.rgb);
    if (kind == LT2_BAKE_LAMP_TRIANGLE)
    {
        vec3 e1 = w1.xyz, e2 = w2.xyz;
        float area = w1.w;
        float drawn = lt2_bake_triangle_draw(w0.xyz, e1, e2, area, p, xi);
        float s = sqrt(xi.x);
        y = w0.xyz + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y);
        density = drawn / max(area, 1.0e-12);
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2), normal = normalize(cross(e1, e2));
        float emitting = dot(normal, -l), lit = dot(n, l);
        if (emitting <= 0.0 || lit <= 0.0 || dot(flat_n, l) <= 0.0)
            return vec3(0.0);
        y = lt2_bake_offset(y, normal);
        return w3.rgb * (emitting * lit / (LT2_BAKE_PI * d2));
    }
    // (lane D's still light, by its own functions: a point of its emitter, its light there; drawn by its chance alone)
    uint index = lt2_bake_word(at + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    bound = lt2_luminance(light.colour.rgb) / max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    if (!(dot(to, to) > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

// the still lamps' direct light at p (RIS: LT2_BAKE_CANDIDATES drawn by their power, one by its unshadowed light's
// luminance over its density, one shadow ray from origin; unbiased), E / pi; its luminance times its unit direction
// toward the light into toward
vec3 lt2_bake_lamps(vec3 p, vec3 origin, vec3 n, vec3 flat_n, vec2 cone, inout uint h, out vec3 toward)
{
    toward = vec3(0.0);
    uint count = lt2_bake_word(0u);
    float total = lt2_bake_float(2u);
    if (count == 0u || !(total > 0.0))
        return vec3(0.0);
    uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u;
    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    for (int m = 0; m < LT2_BAKE_CANDIDATES; m++)
    {
        uint bucket = min(uint(lt2_bake_random(h) * float(count)), count - 1u);
        uint k = lt2_bake_random(h) < lt2_bake_float(alias_at + 2u * bucket) ? bucket :
            lt2_bake_word(alias_at + 2u * bucket + 1u);
        float chance = lt2_bake_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
        vec3 y;
        float density, bound;
        vec3 f = lt2_bake_lamp(k, p, n, flat_n, vec2(lt2_bake_random(h), lt2_bake_random(h)), y, density, bound);
        float target = lt2_luminance(f), q = chance * density;
        // (a candidate's estimate of its lamp's light, target / density, never past the most that lamp can give a
        // point (bound): one past it is the sampler's spike, not light (a point beside a lamp drawn by area, its
        // 1 / d^2), which a texel's mean of hundreds keeps for good as a white speck. The light so is a hair low at
        // worst, never bright)
        float weight = q > 0.0 && target > 0.0 ? min(target / q, bound / chance) : 0.0;
        if (!(weight > 0.0) || isinf(weight))
            continue;
        sum += weight;
        if (lt2_bake_random(h) * sum < weight)
        {
            chosen_target = target;
            chosen_f = f;
            chosen_y = y;
        }
    }
    if (!(chosen_target > 0.0))
        return vec3(0.0);
    vec3 ray = chosen_y - origin;
    float length_to = length(ray);
    if (!(length_to > 0.0))
        return vec3(0.0);
    vec3 d = ray / length_to;
    vec3 e = chosen_f * (sum / (float(LT2_BAKE_CANDIDATES) * chosen_target)) * lt2_bake_visible(origin, d, length_to,
        cone);
    toward = lt2_luminance(e) * normalize(chosen_y - p);
    return e;
}

// (lane F's lt/lt2_direct.glsl: a sun whose disk is narrower than this is traced along its axis; a sun as wide as the
// dome is no sun of its)
#define LT2_BAKE_SUN_SHARP_COS 0.99939083
#define LT2_BAKE_SUN_DOME_DIAMETER 3.2

// the suns' visibility from origin (flat: the surface's own normal), one ray a sun: the share of light the still world
// lets through along its axis (a sharp sun) or a point of its disk (lt2_sun_direction), 0 below the surface
vec4 lt2_bake_suns_seen(vec3 origin, vec3 flat_n, vec2 cone, inout uint h)
{
    vec4 seen = vec4(0.0);
    int suns = min(lt2_sun_count(), LT2_BAKE_SUNS_HELD);
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        if (!(lt2_luminance(sun.colour.rgb) > 0.0) || sun.extent.x > LT2_BAKE_SUN_DOME_DIAMETER)
            continue;
        float half_cos = cos(0.5 * max(sun.extent.x, 0.0));
        vec2 xi = vec2(lt2_bake_random(h), lt2_bake_random(h));
        vec3 d = half_cos >= LT2_BAKE_SUN_SHARP_COS ? normalize(sun.axis.xyz) : lt2_sun_direction(s, xi);
        if (dot(flat_n, d) > 0.0)
            seen[s] = dot(lt2_bake_visible(origin, d, LT2_BAKE_REACH, cone), vec3(1.0 / 3.0));
    }
    return seen;
}

#endif
