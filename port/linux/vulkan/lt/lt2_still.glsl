// LT2_STILL.GLSL
//
// lt2, lane C's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the bake read at a point of the structure, for the
// kernels that light a hit (the reflections', the probes') and the still image (lt/lt2_still.comp). Lane C owns it;
// the others include it read-only, after lt2_common.glsl. Everything here is lt2_still_* or lt2_bake_*.
//
// Where the bake lives (xgpu_vulkan_lt2_bake.c): the light store's lattice (lt/store.glsl, xgpu_vulkan_rt.c's
// rt_store_*: each triangle of the structure's mesh a lattice of R + 1 points a side, its points at barycentrics
// (i / R, j / R), R by its lightmap texel's side; the triangles' table in the hit table, its header at word 0, mesh
// 0's record: the table's word, the mesh, its triangles, its texels; a triangle's word its first texel << 10 | R),
// its texels in lt2's own buffer (LT2_BUFFER_OWN_STILL), 24 words a texel, six vec4s:
//   0  the still lamps' direct light (E / pi at the triangle's interpolated normal, shadowed by the still world):
//      rgb its sum, w the samples' count
//   1  its dominant direction's sum (each sample's luminance times its unit direction toward the light: the
//      directional lightmap's), w the samples whose gather met a back face of the structure (a point inside a wall)
//   2  the suns' visibility from the still world, one each of lane D's first LT2_BAKE_SUNS_HELD suns (lt2_sun's
//      order), the share of the sun's disk the still world lets through, as lane F traces it per pixel: their sums. The
//      suns' light is power x the cosine at the sun's axis x this (lt2_still_sun_light); the bake's bounce reads it,
//      the still image does not (lane F traces the suns' own, with the objects' shadows and sharp edges)
//   3  the gather: every bounce of the still world's light, the sky's whole light and the bounce of the suns and the
//      lamps (E / pi at the interpolated normal), rgb its sum, w its count
//   4  its first moment's sum (each gather sample's luminance times its direction), w 0
//   5  what the bake's own rays read at their hits: a round's frozen whole light at the texel's interpolated normal
//      (lamps, suns, gather; w 1 where held then, 0 none: lt/lt2_bake_freeze.comp), or, in the bake's last step, its
//      gather's mean (the smoothing's input)
// A texel's light is its sums over their counts (one read from the disk cache has counts of 1). A texel whose samples
// met a back face more than half the time is inside the sealed structure: never read.
//
// The lane's row of the uniforms (pass.lane[LT2_LANE_STILL]): x 1 once the bake is whole (xgpu_vulkan_lt2_bake_ready),
// y its texels, z the structure's mesh it is of (the vis's and a hit's mesh record), w 1 while a whole bake is under way
// (every texel sampled by the still image's dispatch: its first pass made in its first frame, or its start seeded from
// the means shown) or a file is unpacked this frame: its means so far, which the still image shows till it is whole
// (lt2_still_shown; the other readers wait for x).

#ifndef LT2_STILL_GLSL
#define LT2_STILL_GLSL

#include "lt2_lights.glsl"

#define LT2_BAKE_HEADER 0u
#define LT2_BAKE_SUNS_HELD 4
#define LT2_BAKE_TEXEL_WORDS 24u
#define LT2_BAKE_MOST_R 1023u

vec4 lt2_bake_quad(uint t, uint q)
{
    uint at = t * LT2_BAKE_TEXEL_WORDS + q * 4u;
    return uintBitsToFloat(uvec4(lt2_buffers[LT2_BUFFER_OWN_STILL].words[at],
        lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 1u], lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 2u],
        lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 3u]));
}

// a lattice point's index in its triangle's texels (row j's first: j (2R + 3 - j) / 2)
uint lt2_bake_index(uint i, uint j, uint r)
{
    return j * (2u * r + 3u - j) / 2u + i;
}

// the three texels about barycentrics bary (corners 1's and 2's weights) on a triangle of table word word, and their
// linear weights (the sub-triangle's: the texels' hat basis); false where the triangle has none (lt/store.glsl's
// store_corners)
bool lt2_bake_corners(uint word, vec2 bary, out uint at[3], out vec3 w)
{
    uint r = word & LT2_BAKE_MOST_R, first = word >> 10;
    at[0] = at[1] = at[2] = 0u;
    w = vec3(0.0);
    if (r == 0u)
        return false;
    vec2 x = clamp(bary, vec2(0.0), vec2(1.0)) * float(r);
    ivec2 base = clamp(ivec2(floor(x)), ivec2(0), ivec2(int(r) - 1));
    if (base.x + base.y > int(r) - 1)
        base.x = int(r) - 1 - base.y;
    vec2 f = x - vec2(base);
    bool upper = f.x + f.y > 1.0 && base.x + base.y <= int(r) - 2;
    ivec2 corner[3];
    if (upper)
    {
        corner[0] = base + ivec2(1, 1);
        corner[1] = base + ivec2(1, 0);
        corner[2] = base + ivec2(0, 1);
        w = vec3(f.x + f.y - 1.0, 1.0 - f.y, 1.0 - f.x);
    }
    else
    {
        corner[0] = base;
        corner[1] = base + ivec2(1, 0);
        corner[2] = base + ivec2(0, 1);
        w = vec3(1.0 - f.x - f.y, f.x, f.y);
    }
    w = max(w, vec3(0.0));
    for (int k = 0; k < 3; k++)
        at[k] = first + lt2_bake_index(uint(corner[k].x), uint(corner[k].y), r);
    return true;
}

// whether a texel is held: sampled, and on the level's open side
bool lt2_bake_held(uint t)
{
    vec4 a = lt2_bake_quad(t, 0u), b = lt2_bake_quad(t, 1u);
    return a.w > 0.0 && 2.0 * b.w <= a.w;
}

// the bake's light at a point of a triangle: its texels' means interpolated over the held ones and renormalized (as
// lt/store.glsl's readers): the lamps' E / pi and dominant direction, the suns', the gather's and its moment, all at
// the triangle's interpolated normal. bounce: the gather the bake's own rays read (layer 5 where a round froze it)
struct Lt2Still
{
    vec3 lamps;
    vec3 direction;
    vec4 seen;
    vec3 gather;
    vec3 moment;
};

bool lt2_bake_read(uint triangle, vec2 bary, bool bounce, out Lt2Still s)
{
    s.lamps = s.direction = s.gather = s.moment = vec3(0.0);
    s.seen = vec4(0.0);
    uint table_at = table.words[LT2_BAKE_HEADER];
    if (table_at == 0u || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    uint at[3];
    vec3 w;
    if (!lt2_bake_corners(table.words[table_at + triangle], bary, at, w))
        return false;
    float weights = 0.0, gathered = 0.0;
    for (int k = 0; k < 3; k++)
    {
        if (!(w[k] > 0.0) || !lt2_bake_held(at[k]))
            continue;
        vec4 q0 = lt2_bake_quad(at[k], 0u), q3 = lt2_bake_quad(at[k], 3u), frozen = lt2_bake_quad(at[k], 5u);
        // (a texel whose sums went past floats' range, never shown: as one not held)
        vec4 q1 = lt2_bake_quad(at[k], 1u);
        if (any(isinf(q0)) || any(isnan(q0)) || any(isinf(q1)) || any(isnan(q1)) || any(isinf(q3)) || any(isnan(q3)))
            continue;
        s.lamps += w[k] * q0.rgb / q0.w;
        s.direction += w[k] * q1.xyz / q0.w;
        s.seen += w[k] * lt2_bake_quad(at[k], 2u) / q0.w;
        weights += w[k];
        if (bounce && frozen.w > 0.0)
        {
            s.gather += w[k] * frozen.rgb;
            gathered += w[k];
        }
        else if (q3.w > 0.0)
        {
            s.gather += w[k] * q3.rgb / q3.w;
            s.moment += w[k] * lt2_bake_quad(at[k], 4u).xyz / q3.w;
            gathered += w[k];
        }
    }
    if (!(weights > 0.0))
        return false;
    s.lamps /= weights;
    s.direction /= weights;
    s.seen /= weights;
    if (gathered > 0.0)
    {
        s.gather /= gathered;
        s.moment /= gathered;
    }
    return true;
}

// the bake's frozen light at a point of a triangle (layer 5: a round's whole still light at the texels' interpolated
// normal, E / pi, lt/lt2_bake_freeze.comp), its texels interpolated over the ones it held when it froze; false none.
// What the bake's own rays read at their hits: never a mean still filling, so the bake is the same however it is sliced
bool lt2_bake_frozen(uint triangle, vec2 bary, out vec3 e)
{
    e = vec3(0.0);
    uint table_at = table.words[LT2_BAKE_HEADER];
    if (table_at == 0u || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    uint at[3];
    vec3 w;
    if (!lt2_bake_corners(table.words[table_at + triangle], bary, at, w))
        return false;
    float weights = 0.0;
    for (int k = 0; k < 3; k++)
    {
        vec4 frozen = lt2_bake_quad(at[k], 5u);
        if (!(w[k] > 0.0) || !(frozen.w > 0.0))
            continue;
        e += w[k] * frozen.rgb;
        weights += w[k];
    }
    if (!(weights > 0.0))
        return false;
    e /= weights;
    return true;
}

// the dominant direction's cosine below which a texel's lamps are taken as spread, not one light (about 87 degrees: past
// it the light's own cosine at n is under a twentieth of its strength, less than the normal's own change across a
// lattice cell, so its direction there is not the bake's to know)
#define LT2_STILL_GRAZING 0.05

// the still light at a receiver of interpolated normal n (the one the texels were lit for) and shaded (bump-mapped)
// normal shaded, E / pi, into e; lamps: the lamps' part alone; false where it is not a finite light (then e, lamps 0).
// The lamps' by their dominant direction D (unit), as far as they are one light: their samples' luminance-weighted
// directions' sum over their luminance, k = |D| / lum in [0, 1] (1 one light, 0 light from all about), is that share.
// One light's irradiance at the shaded normal is E dot(shaded, D) / dot(n, D) (exact at n, and for one lamp at every
// normal; lt/store.glsl's store_direct): at most E / dot(n, D), the light's own strength, its cosine at n floored at
// LT2_STILL_GRAZING; the spread rest's is a hemisphere's about n seen by the tilted normal, E (1 + dot(shaded, n)) / 2.
// The gather's by its first moment (the radiance's SH L1 fit, e (s.n) + 8/3 m_t.s; lt/store.glsl's store_indirect),
// the moment at most the gather's luminance (each sample's luminance times a unit direction: the smoothing's gather,
// its neighbours', may be less than the texel's own moment's)
bool lt2_still_shaded(Lt2Still s, vec3 n, vec3 shaded, out vec3 e, out vec3 lamps)
{
    float lamps_lum = dot(s.lamps, vec3(0.2126, 0.7152, 0.0722)), d = length(s.direction);
    float one = lamps_lum > 0.0 ? clamp(d / lamps_lum, 0.0, 1.0) : 0.0;
    vec3 toward = d > 0.0 ? s.direction / d : n;
    float facing = dot(n, toward);
    float directed = facing > 0.0 ? max(dot(shaded, toward), 0.0) / max(facing, LT2_STILL_GRAZING) : 1.0;
    float spread = 0.5 * (1.0 + clamp(dot(shaded, n), -1.0, 1.0));
    lamps = s.lamps * (one * directed + (1.0 - one) * spread);
    float lum = dot(s.gather, vec3(0.2126, 0.7152, 0.0722));
    vec3 across = s.moment - dot(s.moment, n) * n;
    float reach = length(across);
    across = reach > lum ? across * (lum / reach) : across;
    vec3 gather = lum > 0.0 ? s.gather * max(dot(shaded, n) + (8.0 / 3.0) * dot(shaded, across) / lum, 0.0) :
        vec3(0.0);
    e = lamps + gather;
    if (any(isnan(e)) || any(isinf(e)) || any(isnan(lamps)) || any(isinf(lamps)))
    {
        e = lamps = vec3(0.0);
        return false;
    }
    return true;
}

// the suns' direct light at a receiver of geometric normal n and shaded normal shaded from the visibilities seen (lane
// D's suns' first LT2_BAKE_SUNS_HELD; their light as lane F's lt2_suns has it: power x the shaded cosine at the axis x
// the share seen, none where the whole disk is below n's horizon), E / pi
vec3 lt2_still_sun_light(vec4 seen, vec3 n, vec3 shaded)
{
    vec3 light = vec3(0.0);
    int suns = min(lt2_sun_count(), LT2_BAKE_SUNS_HELD);
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 f = normalize(sun.axis.xyz);
        float half_cos = cos(0.5 * max(sun.extent.x, 0.0)), half_sin = sqrt(max(1.0 - half_cos * half_cos, 0.0));
        if (dot(n, f) <= -half_sin)
            continue;
        light += sun.colour.rgb * max(dot(shaded, f), 0.0) * seen[s];
    }
    return light;
}

// whether the bake is whole and of this mesh (a hit's or the vis's mesh record)
bool lt2_still_ready(uint mesh)
{
    return pass.lane[LT2_LANE_STILL].x != 0u && mesh == pass.lane[LT2_LANE_STILL].z && mesh != 0u;
}

// whether the still image shows the bake: whole, or (its preview) under way, the means so far (the lamps' at once, the
// bounces as its rounds add them): never a level dark a frame while its bake runs
bool lt2_still_shown(uint mesh)
{
    return (pass.lane[LT2_LANE_STILL].x != 0u || pass.lane[LT2_LANE_STILL].w != 0u) &&
        mesh == pass.lane[LT2_LANE_STILL].z && mesh != 0u;
}

// the still light at barycentrics bary (1 - u - v, u, v) of the structure's triangle triangle (mesh: the hit's mesh
// record), for a receiver of interpolated normal n and shaded normal s: E / pi into e, as the still image has it (the
// still lamps' direct light and every bounce; not the suns' direct light); false where the bake holds none of it (not
// yet whole, not the structure, a triangle with no texels, or inside a wall)
bool lt2_still_at(uint mesh, uint triangle, vec3 bary, vec3 n, vec3 s, out vec3 e)
{
    e = vec3(0.0);
    Lt2Still still;
    if (!lt2_still_ready(mesh) || !lt2_bake_read(triangle, bary.yz, false, still))
        return false;
    vec3 lamps;
    return lt2_still_shaded(still, n, s, e, lamps);
}

// the same with the suns' direct light added from the baked visibilities (shadowed by the still world alone, at the
// shaded normal): the whole still answer at a hit, with no ray (a probe's, a reflection's), E / pi
bool lt2_still_whole_at(uint mesh, uint triangle, vec3 bary, vec3 n, vec3 s, out vec3 e)
{
    e = vec3(0.0);
    Lt2Still still;
    if (!lt2_still_ready(mesh) || !lt2_bake_read(triangle, bary.yz, false, still))
        return false;
    vec3 lamps;
    if (!lt2_still_shaded(still, n, s, e, lamps))
        return false;
    e += lt2_still_sun_light(still.seen, n, s);
    if (any(isnan(e)) || any(isinf(e)))
    {
        e = vec3(0.0);
        return false;
    }
    return true;
}

// a sun's visibility from the still world at barycentrics bary of the structure's triangle (sun: lane D's lt2_sun
// index): the share of its disk the still world lets through, as lane F traces it per pixel (not the objects' shadows);
// false where the bake holds none of it (not whole, not the structure, past the suns it holds)
bool lt2_still_sun_at(uint mesh, uint triangle, vec3 bary, int sun, out float visibility)
{
    visibility = 0.0;
    Lt2Still still;
    if (sun < 0 || sun >= LT2_BAKE_SUNS_HELD || sun >= lt2_sun_count() || !lt2_still_ready(mesh) ||
        !lt2_bake_read(triangle, bary.yz, false, still))
        return false;
    visibility = clamp(still.seen[sun], 0.0, 1.0);
    return true;
}

#endif
