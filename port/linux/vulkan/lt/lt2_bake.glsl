// LT2_BAKE.GLSL
//
// lt2, lane C: the bake's own kernels' parts (lt/lt2_bake*.comp; xgpu_vulkan_lt2_bake.c), after lt2_common.glsl and
// lt2_still.glsl (the texels' layout). Not an interface: only the bake's kernels include it (it defines unfold and
// cone_footprint for lt/material.glsl, which it includes).
//
// A sample of a texel (lt/lt2_bake.comp) takes, at a point of the texel's hat support (lt/store_bake.glsl's
// placement: a sub-triangle about the lattice point, the hat's density in it, moved onto the surface the vertex
// normals describe, Hanika 2021), at the triangle's interpolated normal:
//   - the still lamps' direct light: RIS over LT2_BAKE_CANDIDATES lamps drawn half by their power, half from the
//     texel's triangle's near lamps (lt2_bake_near_*: the lamps that can light it most, lt/lt2_bake_near.comp) (the
//     level's emissive triangles, each drawn by the solid angle it fills where that is well defined; lane D's still
//     point, spot and panel lights, by lane D's own functions), one shadow ray through the still world (LT2_BAKE_MASK_STILL: the
//     structure and the scenery that never moves), alpha-tested, tinted by the transparent surfaces it passes; its
//     direction for the dominant direction;
//   - each sun's visibility (lane D's first LT2_BAKE_SUNS_HELD suns: one ray a sun, along its axis where its disk is
//     sharp, else a point of its disk, as lane F's lt2_suns draws them), for the bounce and the bake's readers; and
//     whether it saw any of each of the first LT2_BAKE_SUNS_SEEN suns' (the texel's suns seen, a bit each: lane F
//     traces no ray to a sun the still world hides from every sample about a point);
//   - the gather: the sky's light, the glowing surfaces' (their emission as drawn, where no lamp of the bake's is
//     theirs) and every bounce, two techniques by the balance heuristic: one cosine ray (at its hit the still world's
//     light there, albedo times the bake's light at its texels, or at a hit of no texels its
//     suns' and lamps' direct light and one cosine ray's light more, the sky's or the next surface's: lt2_bake.comp's
//     lt2_bake_hit_light; the sky's where it leaves the scene) and one ray drawn from the sky's wide fills
//     (lt2_sky_tag_sample). The sky is the sky tag's, as the lightmap tool lit the level (lt2_sky_tag.glsl: its dome, the
//     outdoor ambient, and its wide fills, in the tool's units; their light is the gather's alone, as no sun of lane
//     D's or F's is theirs), not the sky map of the sky as drawn, which the tool never saw. The two directions are the sample's R4 point (Roberts' generalized golden
//     ratio, a start of the texel's own): the texel's samples are a low-discrepancy set over its hemisphere, so its
//     error falls faster than a random set's.
// Every sample adds to the texel's sums (lt/lt2_still.glsl); the bake's rounds and its smoothing are
// xgpu_vulkan_lt2_bake.c's.

#ifndef LT2_BAKE_GLSL
#define LT2_BAKE_GLSL

// the lamps' buffer (xgpu_vulkan_lt2_bake.c's): its header (the lamps' count, the suns', the lamps' total power, the
// sky's lights'), LT2_BAKE_SUNS suns of 16 words (the light list's, for the disk cache's key alone: the kernels read
// lane D's suns, lt2_sun, so their visibilities are of lane F's suns in lane F's order), LT2_BAKE_SKY_MOST sky lights
// of 8 words (lt2_sky_tag.glsl), then the lamps (16
// words each: lt2_bake_lamp), then their alias table (2 words each: the chance a bucket keeps its own lamp, its alias)
#define LT2_BAKE_LAMPS_BUFFER (LT2_BUFFER_OWN_STILL + 1)
#define LT2_BAKE_LIST_BUFFER (LT2_BUFFER_OWN_STILL + 2)
// (LT2_BAKE_SUNS, LT2_BAKE_SKY_AT, LT2_BAKE_SKY_MOST and the sky's lights: lt2_sky_tag.glsl)
#include "lt2_sky_tag.glsl"
#define LT2_BAKE_LAMPS_AT (LT2_BAKE_SKY_AT + LT2_BAKE_SKY_MOST * 8u)
#define LT2_BAKE_LAMP_TRIANGLE 0u
// (a glow's fixture, xgpu_vulkan_lt2_bake.c's lt2_bake_glow_fixture: a triangle lamp that lights its mount about the
// glow, never the glow's own face: no point straight behind it, where the glow is drawn)
#define LT2_BAKE_LAMP_FIXTURE 1u
// (a lamp's kind: its word 3's low bits; a fixture's lift above them, in LT2_BAKE_LAMP_LIFT_UNIT wu: how far behind it
// its glow's own plane lies, xgpu_vulkan_lt2_bake.c's lt2_bake_glow_fixture)
#define LT2_BAKE_LAMP_KIND_BITS 8u
#define LT2_BAKE_LAMP_LIFT_UNIT 1.0e-4
// (lane D's still light: its index in lane D's still list, word 4; lt/lt2_lights.glsl evaluates it)
#define LT2_BAKE_LAMP_STILL 3u
#define LT2_BAKE_LAMP_BASE_MASK 3u
#define LT2_BAKE_LAMP_QUAD 4u
#define LT2_BAKE_CANDIDATES 8
// (each structure triangle's near lamps: LT2_BAKE_NEAR words a triangle after the lamps' alias table, each a lamp's
// index (low 16 bits, LT2_BAKE_NEAR_NONE none) and the list's cumulative chance to it in 65535ths (high 16 bits),
// the last 65535 where the list holds any; lt/lt2_bake_near.comp makes them, xgpu_vulkan_lt2_bake.c sizes them)
#define LT2_BAKE_NEAR 32u
#define LT2_BAKE_NEAR_NONE 0xFFFFu
// (a triangle of none: a hit's, the reference's)
#define LT2_BAKE_NO_TRIANGLE 0xFFFFFFFFu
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

// a ray's lift off a surface at p (lt/store_bake.glsl's store_lift, with the position's own float error far out)
float lt2_bake_lift(vec3 p)
{
    return 0.004 + 2.0e-6 * max(max(abs(p.x), abs(p.y)), abs(p.z));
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
// (a shape's: a breakable pane's flying shard, Halo's sprite of it its map: clear where its alpha is at most the
// cutoff, else the colour alone; world_rt.h's WORLD_RT_TRANSMISSION_SHAPE)
#define LT2_TRANSMISSION_SHAPE 3u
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
    // A cutout uses zero gradients. Only filtered glass needs its triangle in world space.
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
        cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
            position[2] - position[0], uv, dx, dy);
    }
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

// A candidate blocks the ray when opaque or when its cutout alpha passes. Its cutout map is read
// at its finest level, where the ray meets it: a ray has no footprint, and the texel's hundreds of samples, each through
// its own point of the map, take the share of it that is open. Read at the cone's footprint (the receiving texel's
// side, a tenth of a unit), the test took a mip in which the holes were gone: the Covenant's alpha grate (a P8 bump map
// 38% open, its mips from 8x8 down solid: the palette's clear entries do not survive the averaging) was a wall, and
// the circuits 9 cm behind it, a third of d20's and a50's lamps, lit nothing (the bake 2 to 4 stops under the
// lightmap, its rare leaks the anchor's dark slashes). The near lamps' visibility read it so already (cone 0:
// lt/lt2_bake_near.comp). A transparent one's transmission is a mean, at the footprint
// The material address is nonzero (HIT_MATERIALS onwards) only for glass. A hole in a
// cutout passes unit light. Only a caller integrating glass needs its textured transmission.
bool lt2_bake_blocks(rayQueryEXT q, vec3 d, out uint glass)
{
    glass = 0u;
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = lt2_bake_candidate_material(q);
    if ((table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) == 0u)
        return lt2_bake_candidate_texel(q, d, vec2(0.0), at).a > uintBitsToFloat(table.words[at + 3u]);
    glass = at;
    return false;
}

bool lt2_bake_candidate(rayQueryEXT q, vec3 d, vec2 cone, out vec3 through)
{
    through = vec3(1.0);
    uint at;
    if (lt2_bake_blocks(q, d, at))
        return true;
    if (at == 0u)
        return false;
    vec4 texel = table.words[at + 4u] != 0u ? lt2_bake_candidate_texel(q, d, cone, at) : vec4(1.0);
    uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
    if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
        return false;
    vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) :
        texel.rgb);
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

// Transmission along a segment ending at or before its nearest blocking surface.
vec3 lt2_bake_transmission(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT again;
    LT2_RAY_WALK(again, rayQueryInitializeEXT(again, scene, gl_RayFlagsCullOpaqueEXT, LT2_BAKE_MASK_TRACED, origin, 0.0,
        d, t_max))
    {
        vec3 let_through;
        if (!lt2_bake_candidate(again, d, cone, let_through))
            through *= let_through;
    }
    return through;
}

// A ray's nearest blocking hit and the light transparent surfaces transmit in front of it.
struct Lt2BakeHit
{
    bool hit;
    float t, nearest_glass;
    vec3 through;
    Committed c;
    uint instance;
};

Lt2BakeHit lt2_bake_trace(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    Lt2BakeHit hit;
    hit.hit = false;
    hit.t = t_max;
    hit.instance = 0u;
    hit.nearest_glass = uintBitsToFloat(0x7f800000u);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, LT2_BAKE_MASK_TRACED, origin, 0.0, d, t_max))
    {
        uint glass;
        if (lt2_bake_blocks(q, d, glass))
            rayQueryConfirmIntersectionEXT(q);
        else if (glass != 0u)
            hit.nearest_glass = min(hit.nearest_glass, rayQueryGetIntersectionTEXT(q, false));
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
    {
        hit.hit = true;
        hit.c = hit_committed(q);
        hit.t = hit.c.t;
        hit.instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
    }
    // Candidates arrive in traversal order. Glass behind the final hit cannot tint it.
    // Where the interval contains glass, gather against the final endpoint as before.
    hit.through = vec3(1.0);
    if (hit.nearest_glass <= hit.t)
        hit.through = lt2_bake_transmission(origin, d, hit.t, cone);
    return hit;
}

// ---------- the lamps (the sky's lights: lt2_sky_tag.glsl)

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

// 2-triangle Arvo solid-angle draw for a parallelogram quad (c0, e1, e2): splits into T0 = (c0, e1, e2) and
// T1 = (c0 + e1 + e2, -e1, -e2), picks by omega0 / (omega0 + omega1), writes linear quad (u, v) to xi, and returns
// area * cos_light / ((omega0 + omega1) * d2) (or 1.0 on fallback, leaving xi unchanged for uniform quad sampling).
float lt2_bake_quad_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi)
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
    xi = uv;
    vec3 point = c0 + e1 * uv.x + e2 * uv.y, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// lamp k's light at p (n: the normal the light is taken for; flat: the surface's own, whose side a ray leaves from),
// unshadowed, E / pi, for its point xi; its point (where the shadow ray ends) into y, and the density its point was
// drawn with into density (over area, a triangle's; 1 lane D's light's: its chance alone)
// (how far in front of a glow's plane a point must be for its fixture to light it: the structure's coplanar faces
// are a float's rounding apart, a decal's are behind its wall's, both well inside this)
#define LT2_BAKE_GLOW_FIXTURE_FRONT 1.0e-3

vec3 lt2_bake_lamp(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi, out vec3 y, out float density, out float bound)
{
    uint at = LT2_BAKE_LAMPS_AT + k * 16u;
    vec4 w0 = lt2_bake_vec4(at), w1 = lt2_bake_vec4(at + 4u), w2 = lt2_bake_vec4(at + 8u),
        w3 = lt2_bake_vec4(at + 12u);
    uint kind = lt2_bake_word(at + 3u) & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(lt2_bake_word(at + 3u) >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = w0.xyz;
    density = 1.0;
    // (the most light, E / pi's luminance, the lamp can give a point: a triangle its radiance's, all of a point's
    // hemisphere filled with it; lane D's its colour's by its profile's floor, 1 / max(d^2, r^2))
    bound = lt2_luminance(w3.rgb);
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        vec3 e1 = w1.xyz, e2 = w2.xyz;
        float area = w1.w;
#ifdef LT2_BAKE_PT_LAMPS
        // Every point on a planar triangle/quad emits into the same half-space.
        // Retain the original per-sample check near the plane.
        if (dot(cross(e1, e2), p - w0.xyz) < -1.0e-5 * (is_quad ? area : 2.0 * area))
            return vec3(0.0);
#endif
        // (a fixture's footprint: a point whose foot on its plane is inside it; lit there, a lit panel's bars and the
        // gaps between them were washed into one blob. And a flat emitter puts no light on the plane it lies in: a
        // fixture lights only what is in front of its glow's own plane (its lift behind it, LT2_BAKE_GLOW_FIXTURE_FRONT
        // short of it), a recess's sides, a lip, the floor below, never the glow's own face or its sign's face
        // around it, which Blood Gulch's emblems tinted)
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            vec3 facing = cross(e1, e2), rel = p - w0.xyz;
            float f2 = dot(facing, facing);
            float b1 = dot(cross(rel, e2), facing) / max(f2, 1.0e-24), b2 = dot(cross(e1, rel), facing) / max(f2, 1.0e-24);
            if (f2 > 0.0 && b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            if (!(f2 > 0.0) || dot(rel, facing) * inversesqrt(f2) >= lift - LT2_BAKE_GLOW_FIXTURE_FRONT)
                return vec3(0.0);
        }
        float drawn;
        if (is_quad)
        {
            drawn = lt2_bake_quad_draw(w0.xyz, e1, e2, area, p, xi);
            y = w0.xyz + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            drawn = lt2_bake_triangle_draw(w0.xyz, e1, e2, area, p, xi);
            float s = sqrt(xi.x);
            y = w0.xyz + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y);
        }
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

// ---------- the near lamps: each structure triangle's list of the lamps that can light it most
//
// Drawn by power alone, a lamp a texel sits beside was among a sample's candidates only as often as its share of the
// BSP's power (a10's cryo bay: a halogen's few triangles among hundreds of lamps), so a texel's lamps' light came from
// a handful of its 640 samples, and the anchor's ratio drew that noise on the walls as streaks along the lattice's
// cells (a10's bay wall between the halogens, b40's lamp-lit corridors). Half the candidates now come from the texel's
// triangle's own list, each lamp by the most light it can give the triangle (lt2_bake_near_bound), half by power as
// before: every lamp still has a chance, and each candidate's density is the mixture's, so the estimate stays unbiased.

// the near lamps' words' first in the lamps' buffer (past the alias table)
uint lt2_bake_near_at(uint count)
{
    return LT2_BAKE_LAMPS_AT + count * 18u;
}

// a triangle's near lamps' first word, false where it has none (no triangle, or its list empty)
bool lt2_bake_near_list(uint triangle, uint count, out uint at)
{
    at = 0u;
    if (triangle == LT2_BAKE_NO_TRIANGLE || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    at = lt2_bake_near_at(count) + triangle * LT2_BAKE_NEAR;
    return (lt2_bake_word(at + LT2_BAKE_NEAR - 1u) >> 16) == 65535u;
}

// lamp k's chance in a triangle's list (0 not in it)
float lt2_bake_near_chance(uint at, uint k)
{
    uint below = 0u;
    for (uint m = 0u; m < LT2_BAKE_NEAR; m++)
    {
        uint word = lt2_bake_word(at + m), upto = word >> 16;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

// a lamp drawn from a triangle's list by u in [0, 1), and its chance there
uint lt2_bake_near_draw(uint at, float u, out float chance)
{
#ifdef LT2_BAKE_PT_LAMPS
    // lt2_bake_near_list admits only complete CDFs. Find the first of the 32
    // cumulative weights strictly above the draw, skipping zero-width intervals.
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = LT2_BAKE_NEAR / 2u; half_step > 0u; half_step >>= 1u)
    {
        uint upper = lt2_bake_word(at + slot + half_step - 1u) >> 16;
        if (upper <= scaled)
            slot += half_step;
    }
    uint word = lt2_bake_word(at + slot);
    uint lower = slot > 0u ? lt2_bake_word(at + slot - 1u) >> 16 : 0u;
    chance = float((word >> 16) - lower) * (1.0 / 65535.0);
    return word & 0xFFFFu;
#else
    uint below = 0u, scaled = min(uint(u * 65535.0), 65534u);
    for (uint m = 0u; m < LT2_BAKE_NEAR; m++)
    {
        uint word = lt2_bake_word(at + m), upto = word >> 16;
        if (scaled < upto)
        {
            chance = float(upto - below) * (1.0 / 65535.0);
            return word & 0xFFFFu;
        }
        below = upto;
    }
    chance = 0.0;
    return LT2_BAKE_NEAR_NONE;
#endif
}

// the still lamps' direct light at p (RIS: LT2_BAKE_CANDIDATES drawn half by their power, half from the near lamps of
// triangle (LT2_BAKE_NO_TRIANGLE: all by power), one by its unshadowed light's luminance over its density, one shadow
// ray from origin; unbiased), E / pi; its luminance times its unit direction toward the light into toward, and the
// lamp it took into which (LT2_BAKE_NO_LAMP none)
#define LT2_BAKE_NO_LAMP 0xFFFFFFFFu
vec3 lt2_bake_lamps_near_which(
#ifdef LT2_BAKE_PT_LAMPS
    PtVertex receiver,
#endif
    uint triangle, vec3 p, vec3 origin, vec3 n, vec3 flat_n, vec2 cone, inout uint h,
    out vec3 toward, out uint which)
{
    toward = vec3(0.0);
    which = LT2_BAKE_NO_LAMP;
    uint count = lt2_bake_word(0u);
    float total = lt2_bake_float(2u);
    if (count == 0u || !(total > 0.0))
        return vec3(0.0);
    uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u, near_at;
    bool near = lt2_bake_near_list(triangle, count, near_at);
    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    uint chosen_k = LT2_BAKE_NO_LAMP;
#ifdef PT_FEEDBACK
    bool history = pt_primary && pt_tile.x != 0u;
    bool use_tile = history && own.read.w != 0;
    int candidates = history ? own.read.z : LT2_BAKE_CANDIDATES;
#ifdef PT_FEEDBACK_DIAGNOSTICS
    if (pt_primary) pt_draws += float(candidates);
#endif
#elif defined(PT_SECONDARY)
    bool secondary = pt_secondary_key != 0u;
    int candidates = secondary ? own.read.z : LT2_BAKE_CANDIDATES;
    uvec3 ids = secondary ? pt_secondary_ids(count) : uvec3(0u);
    bool use_ids = (own.read.w & 1) != 0 && any(notEqual(ids, uvec3(0u)));
    // Each occupied slot has probability 1/6. Missing slots draw from the
    // original proposal. All three slots remain distinct when their IDs repeat.
    float original_share = 1.0 - dot(vec3(notEqual(ids, uvec3(0u))), vec3(1.0 / 6.0));
#ifdef PT_SECONDARY_DIAGNOSTICS
    if (secondary)
    {
        pt_secondary_reads.x += 1.0;
        pt_secondary_reads.y += any(notEqual(ids, uvec3(0u))) ? 1.0 : 0.0;
        pt_secondary_writes.x += float(candidates);
    }
#endif
#else
    const int candidates = LT2_BAKE_CANDIDATES;
#endif
    for (int m = 0; m < candidates; m++)
    {
        uint k;
        float listed = 0.0;
#ifdef LT2_BAKE_PT_LAMPS
        bool lookup = false;
#endif
#ifdef PT_FEEDBACK
        if (use_tile && lt2_bake_random(h) < 0.5)
        {
            k = pt_tile[min(uint(lt2_bake_random(h) * 4.0), 3u)] - 1u;
            lookup = near;
#ifdef PT_FEEDBACK_DIAGNOSTICS
            pt_tile_draws += 1.0;
#endif
        }
        else
#endif
#ifdef PT_SECONDARY
        uint id = 0u;
        if (use_ids)
        {
            uint slot = uint(lt2_bake_random(h) * 6.0);
            if (slot < 3u)
                id = ids[slot];
        }
        if (id != 0u)
        {
            k = id - 1u;
            lookup = near;
#ifdef PT_SECONDARY_DIAGNOSTICS
            pt_secondary_reads.z += 1.0;
#endif
        }
        else
#endif
        if (near && lt2_bake_random(h) < 0.5)
            k = lt2_bake_near_draw(near_at, lt2_bake_random(h), listed);
        else
        {
            uint bucket = min(uint(lt2_bake_random(h) * float(count)), count - 1u);
            k = lt2_bake_random(h) < lt2_bake_float(alias_at + 2u * bucket) ? bucket :
                lt2_bake_word(alias_at + 2u * bucket + 1u);
#ifdef LT2_BAKE_PT_LAMPS
            lookup = near;
#else
            listed = near ? lt2_bake_near_chance(near_at, k) : 0.0;
#endif
        }
        if (k >= count)
            continue;
#ifndef LT2_BAKE_PT_LAMPS
        float powered = lt2_bake_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
        float chance = near ? 0.5 * (powered + listed) : powered;
#endif
        vec3 y;
        float density, bound;
        vec3 f = lt2_bake_lamp(k, p, n, flat_n, vec2(lt2_bake_random(h), lt2_bake_random(h)), y, density, bound);
        float target = lt2_luminance(f);
#ifdef LT2_BAKE_PT_LAMPS
        // The selected sample serves both lobes through one visibility ray. Dividing
        // by this same target below leaves each lobe's expected RGB unchanged.
        if (target > 0.0)
            target = pt_lamp_target(receiver, f, y, k);
        // Zero-contribution candidates cannot win. A globally or temporally
        // drawn ID needs its 32-entry local PDF only if it can contribute.
        if (!(target > 0.0) || !(density > 0.0))
            continue;
        if (lookup)
            listed = lt2_bake_near_chance(near_at, k);
        float powered = lt2_bake_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
        float chance = near ? 0.5 * (powered + listed) : powered;
#ifdef PT_FEEDBACK
        if (use_tile)
        {
            // Conditional on this tile, every slot has mass 1/4. Repeated
            // IDs add, including when a different technique drew the ID.
            float tile_chance = dot(vec4(equal(pt_tile, uvec4(k + 1u))), vec4(0.25));
            chance = 0.5 * (chance + tile_chance);
        }
#endif
#ifdef PT_SECONDARY
        if (use_ids)
            chance = original_share * chance + dot(vec3(equal(ids, uvec3(k + 1u))), vec3(1.0 / 6.0));
#endif
        float q = chance * density;
        float weight = q > 0.0 && target > 0.0 ? target / q : 0.0;
#else
        float q = chance * density;
        // (a candidate's estimate of its lamp's light, target / density, never past the most that lamp can give a
        // point (bound): one past it is the sampler's spike, not light (a point beside a lamp drawn by area, its
        // 1 / d^2), which a texel's mean of hundreds keeps for good as a white speck. The light so is a hair low at
        // worst, never bright)
        float weight = q > 0.0 && target > 0.0 ? min(target / q, bound / chance) : 0.0;
#endif
        if (!(weight > 0.0) || isinf(weight))
            continue;
        sum += weight;
        if (lt2_bake_random(h) * sum < weight)
        {
            chosen_target = target;
            chosen_f = f;
            chosen_y = y;
            chosen_k = k;
        }
    }
    if (!(chosen_target > 0.0))
        return vec3(0.0);
    vec3 ray = chosen_y - origin;
    float length_to = length(ray);
    if (!(length_to > 0.0))
        return vec3(0.0);
    vec3 d = ray / length_to;
    vec3 e = chosen_f * (sum / (float(candidates) * chosen_target)) * lt2_bake_visible(origin, d, length_to,
        cone);
    toward = lt2_luminance(e) * normalize(chosen_y - p);
    which = chosen_k;
    return e;
}

#ifndef LT2_BAKE_PT_LAMPS
// the same without the lamp it took
vec3 lt2_bake_lamps_near(uint triangle, vec3 p, vec3 origin, vec3 n, vec3 flat_n, vec2 cone, inout uint h,
    out vec3 toward)
{
    uint which;
    return lt2_bake_lamps_near_which(triangle, p, origin, n, flat_n, cone, h, toward, which);
}

// the same with every candidate drawn by power (a point of no texels' triangle: a hit's, the reference's)
vec3 lt2_bake_lamps_which(vec3 p, vec3 origin, vec3 n, vec3 flat_n, vec2 cone, inout uint h, out vec3 toward,
    out uint which)
{
    return lt2_bake_lamps_near_which(LT2_BAKE_NO_TRIANGLE, p, origin, n, flat_n, cone, h, toward, which);
}

vec3 lt2_bake_lamps(vec3 p, vec3 origin, vec3 n, vec3 flat_n, vec2 cone, inout uint h, out vec3 toward)
{
    uint which;
    return lt2_bake_lamps_near_which(LT2_BAKE_NO_TRIANGLE, p, origin, n, flat_n, cone, h, toward, which);
}
#endif

// (lane F's lt/lt2_direct.glsl: a sun whose disk is narrower than this is traced along its axis; a sun as wide as the
// dome is no sun of its)
#define LT2_BAKE_SUN_SHARP_COS 0.99939083
#define LT2_BAKE_SUN_DOME_DIAMETER 3.2

// the suns' visibility from origin, one ray a sun: the share of light the still world lets through along its axis (a
// sharp sun) or a point of its disk (lt2_sun_direction), 0 below the surface. Below by the normal n the suns are
// judged by: at a texel the triangle's interpolated normal, lane F's rule (lt/lt2_direct.glsl's lt2_suns_shine: none
// where the whole disk is below n's horizon, a ray only where it is above it), so that the bake's sun and lane F's
// traced sun, which the anchor holds in a ratio, answer one question (with the flat normal the bake left a facet
// facing away from a high sun dark while lane F lit it by its vertex normals, and the ratio lit b40's overhangs under a
// 69 degree moon 6 stops over the lightmap); at a hit of the bake's or the reference's rays, the surface's flat normal.
// A ray that leaves below the plane of the texel's triangle (face, its flat normal) starts lifted onto the smooth
// surface (origin + lift), lane F's rule (lt/lt2_direct.glsl's lt2_receiver_lift); the others from origin (a hit's lift
// none)
// one sun's (s) visibility from origin, a point of its disk (xi) or its axis
float lt2_bake_sun_seen(int s, vec3 origin, vec3 lift, vec3 face, vec3 n, vec2 cone, vec2 xi)
{
    Lt2Light sun = lt2_sun(s);
    if (!(lt2_luminance(sun.colour.rgb) > 0.0) || sun.extent.x > LT2_BAKE_SUN_DOME_DIAMETER)
        return 0.0;
    float half_cos = cos(0.5 * max(sun.extent.x, 0.0)), half_sin = sqrt(max(1.0 - half_cos * half_cos, 0.0));
    vec3 d = half_cos >= LT2_BAKE_SUN_SHARP_COS ? normalize(sun.axis.xyz) : lt2_sun_direction(s, xi);
    if (!(dot(n, normalize(sun.axis.xyz)) > -half_sin && dot(n, d) > 0.0))
        return 0.0;
    return dot(lt2_bake_visible(origin + (dot(face, d) < 0.0 ? lift : vec3(0.0)), d, lt2_sun_reach(sun), cone),
        vec3(1.0 / 3.0));
}

vec4 lt2_bake_suns_seen(vec3 origin, vec3 lift, vec3 face, vec3 n, vec2 cone, inout uint h)
{
    vec4 seen = vec4(0.0);
    int suns = min(lt2_sun_count(), LT2_BAKE_SUNS_HELD);
    for (int s = 0; s < suns; s++)
    {
        vec2 xi = vec2(lt2_bake_random(h), lt2_bake_random(h));
        seen[s] = lt2_bake_sun_seen(s, origin, lift, face, n, cone, xi);
    }
    return seen;
}

// whether the level's own structure (the lattice's mesh, the BSP: never another instance, not a placement or an object,
// which a script may move or take away) leaves the segment from origin along d for t_max open, its opaque triangles
// alone (an alpha-tested or transparent one may be open to a ray at another footprint, lane F's). The hardware's opaque
// walk of the structure's instances first; only where it ends on a placement's triangle, a walk of every triangle a
// candidate, the BSP's opaque ones taken
bool lt2_bake_bsp_open(vec3 origin, vec3 d, float t_max)
{
    uint bsp = table.words[LT2_BAKE_HEADER + 1u];
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsCullNoOpaqueEXT,
        RT_MASK_STRUCTURE, origin, 0.0, d, t_max))
    {
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        return true;
    if ((uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true)) & (HIT_MESHES - 1u)) == bsp)
        return false;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsNoOpaqueEXT,
        RT_MASK_STRUCTURE, origin, 0.0, d, t_max))
    {
        if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1 &&
            (uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u)) == bsp)
            rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// the same at a texel's sample, and its suns seen (bits: lt/lt2_still.glsl's word 24): a sun's bit where the level's
// own structure leaves its ray toward a point of its disk open (lt2_bake_bsp_open: no object, placement, alpha test or
// transparent surface taken as blocking it, so that nothing a level does at run time, a door opened, a placement taken
// away, uncovers what the bits say is hidden), whatever the texel's normal (a ray below the surface meets the surface
// itself, as lane F's would, from the start it lifts as lane F does). The first LT2_BAKE_SUNS_HELD suns' where their
// visibility is above 0 (the still world blocks more than the structure alone), else a ray each more; the rest's (to
// LT2_BAKE_SUNS_SEEN) a ray each. Their disk's points from a hash of their own (more_h), so that h's draws, and with
// them the rest of the sample, are as they were
vec4 lt2_bake_suns_seen_bits(vec3 origin, vec3 lift, vec3 face, vec3 n, vec2 cone, inout uint h, uint more_h,
    out uint bits)
{
    vec4 seen = lt2_bake_suns_seen(origin, lift, face, n, cone, h);
    bits = 0u;
    int suns = min(lt2_sun_count(), LT2_BAKE_SUNS_SEEN);
    for (int s = 0; s < suns; s++)
    {
        vec2 xi = vec2(lt2_bake_random(more_h), lt2_bake_random(more_h));
        if (s < LT2_BAKE_SUNS_HELD && seen[s] > 0.0)
        {
            bits |= 1u << uint(s);
            continue;
        }
        Lt2Light sun = lt2_sun(s);
        if (!(lt2_luminance(sun.colour.rgb) > 0.0) || sun.extent.x > LT2_BAKE_SUN_DOME_DIAMETER)
            continue;
        float half_cos = cos(0.5 * max(sun.extent.x, 0.0));
        vec3 d = half_cos >= LT2_BAKE_SUN_SHARP_COS ? normalize(sun.axis.xyz) : lt2_sun_direction(s, xi);
        if (lt2_bake_bsp_open(origin + (dot(face, d) < 0.0 ? lift : vec3(0.0)), d, lt2_sun_reach(sun)))
            bits |= 1u << uint(s);
    }
    return seen;
}

#endif
