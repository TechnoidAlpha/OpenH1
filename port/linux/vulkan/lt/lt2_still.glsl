// LT2_STILL.GLSL
//
// lt2, lane C's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the bake read at a point of the structure, for the
// kernels that light a hit (the reflections', the probes') and the still image (lt/lt2_still.comp). Lane C owns it;
// the others include it read-only, after lt2_common.glsl. Everything here is lt2_still_* or lt2_bake_*.
//
// Where the bake lives (xgpu_vulkan_lt2_bake.c): the light store's lattice (lt/store.glsl, xgpu_vulkan_rt.c's
// rt_store_*: each triangle of the structure's mesh a lattice of R + 1 points a side, its points at barycentrics
// (i / R, j / R), R by its lightmap texel's side; the triangles' table in the hit table, its header at word 0, mesh
// 0's record: the table's word, the mesh, its triangles, its texels; a triangle's word its first texel << 10 | R, the
// triangles' words followed by their edges' three words each, xgpu_vulkan_rt.c's rt_store_edges),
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
//   4  its first moment's sum (each gather sample's luminance times its direction), w (its bits) the shares of the
//      texel's lamps' light once a whole bake is there (lt/lt2_bake_power.comp), two halves: x the lamps apart (the
//      glows'), y the others'; 0 none yet (none apart). The still image takes the lamps apart on top of the rest

//   5  what the bake's own rays read at their hits: a round's frozen whole light at the texel's interpolated normal
//      (lamps, suns, gather; w 1 where held then, 0 none: lt/lt2_bake_freeze.comp), or, in the bake's last step, its
//      gather's mean (the smoothing's input)
// and a word (24): the suns seen, a bit each of lane D's first LT2_BAKE_SUNS_SEEN suns (lt2_sun's order), set where any
// of the texel's samples found its ray toward a point of that sun's disk open past the level's own structure (the
// BSP's opaque triangles alone: lt/lt2_bake.glsl's lt2_bake_suns_seen_bits): bits 0 to 7
// the bake under way's samples', bits 8 to 15 those of the last whole bake (lt/lt2_bake_freeze.comp's last step, or a
// file's), bit 16 set where bits 8 to 15 hold one (none while the texel is baked again: its samples cleared). With the
// bits of the texels about a point, lane F leaves out the rays of a sun none of them saw (lt2_still_suns_unseen)
// A texel's light is its sums over their counts (one read from the disk cache has counts of 1). A texel whose samples
// met a back face more than half the time is inside the sealed structure: never read.
//
// The lane's row of the uniforms (pass.lane[LT2_LANE_STILL]): x 1 once the bake is whole (xgpu_vulkan_lt2_bake_ready),
// y its texels, z the structure's mesh it is of (the vis's and a hit's mesh record), w bit 0 while a whole bake is under
// way (every texel sampled by the still image's dispatch: its first pass made in its first frame, or its start seeded
// from the means shown) or a file is unpacked this frame: its means so far, which the still image shows till it is
// whole (lt2_still_shown; the other readers wait for x); w bit 1 the still light anchored to the BSP's lightmaps
// (HALO_LT2_ANCHOR, on unless 0: lt2_still_anchor_on, below).

#ifndef LT2_STILL_GLSL
#define LT2_STILL_GLSL

#include "lt2_lights.glsl"

#define LT2_BAKE_HEADER 0u
#define LT2_BAKE_SUNS_HELD 4
#define LT2_BAKE_TEXEL_WORDS 25u
// the suns seen's word in a texel, and the suns it has a bit for
#define LT2_BAKE_SUNS_SEEN_WORD 24u
#define LT2_BAKE_SUNS_SEEN 8
#define LT2_BAKE_SUNS_SEEN_WHOLE_SHIFT 8u
#define LT2_BAKE_SUNS_SEEN_WHOLE 0x10000u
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
    // the lamps apart's share of the lamps' light (lt/lt2_bake_power.comp's first half: 0 none)
    float shown;
    // the share of the lamps' light the lightmap holds of the lamps apart's (the lamps they took the place of, by
    // their marks: lt/lt2_bake_power.comp's second half), which the anchor's ratio counts as the lightmap's
    float held;
};

bool lt2_bake_read(uint triangle, vec2 bary, bool bounce, out Lt2Still s)
{
    s.lamps = s.direction = s.gather = s.moment = vec3(0.0);
    s.seen = vec4(0.0);
    s.shown = s.held = 0.0;
    uint table_at = table.words[LT2_BAKE_HEADER];
    if (table_at == 0u || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    uint at[3];
    vec3 w;
    if (!lt2_bake_corners(table.words[table_at + triangle], bary, at, w))
        return false;
    float weights = 0.0, gathered = 0.0, apart = 0.0, held = 0.0;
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
        // (the lamps apart's share at the texel, layer 4's w's bits: none yet 0)
        vec2 share = unpackHalf2x16(lt2_buffers[LT2_BUFFER_OWN_STILL].words[at[k] * LT2_BAKE_TEXEL_WORDS + 19u]);
        bool good = share.x >= 0.0 && share.x <= 1.0 && share.y >= 0.0 && share.y <= share.x;
        apart += w[k] * (good ? share.x : 0.0);
        held += w[k] * (good ? share.y : 0.0);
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
    s.shown = apart / weights;
    s.held = held / weights;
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
// (the narrow suns' alone, the sky's sun, narrow true, or the fills' alone, LT2_SUN_FILL_NARROWEST)
vec3 lt2_still_sun_part(vec4 seen, vec3 n, vec3 shaded, bool narrow)
{
    vec3 light = vec3(0.0);
    int suns = min(lt2_sun_count(), LT2_BAKE_SUNS_HELD);
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        if ((sun.extent.x < LT2_SUN_FILL_NARROWEST) != narrow)
            continue;
        vec3 f = normalize(sun.axis.xyz);
        float half_cos = cos(0.5 * max(sun.extent.x, 0.0)), half_sin = sqrt(max(1.0 - half_cos * half_cos, 0.0));
        if (dot(n, f) <= -half_sin)
            continue;
        light += sun.colour.rgb * max(dot(shaded, f), 0.0) * seen[s];
    }
    return light;
}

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
    return (pass.lane[LT2_LANE_STILL].x != 0u || (pass.lane[LT2_LANE_STILL].w & 1u) != 0u) &&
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

// the suns of lane D's first LT2_BAKE_SUNS_SEEN that the level's own structure hides wholly at barycentrics bary of
// the structure's triangle (mesh: the vis's mesh record), a bit each: no sample of the last whole bake of the three
// texels about the point (lt2_bake_corners), whose hats cover the lattice's sub-triangle it is in and reach past it,
// found a ray toward any point of that sun's disk open past the BSP's opaque triangles. So a point where some of the
// sun shows, a shadow's edge among them, has a corner that saw it. 0 where the bake cannot say: not whole, not the
// structure, a corner being baked again. A pixel there needs no ray to such a sun: its rays would all end on the BSP,
// which nothing at run time moves or takes away (lane F's suns' rays meet it and more)
uint lt2_still_suns_unseen(uint mesh, uint triangle, vec3 bary)
{
    if (!lt2_still_ready(mesh))
        return 0u;
    uint table_at = table.words[LT2_BAKE_HEADER];
    if (table_at == 0u || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return 0u;
    uint at[3];
    vec3 w;
    if (!lt2_bake_corners(table.words[table_at + triangle], bary.yz, at, w))
        return 0u;
    uint seen = 0u;
    for (int k = 0; k < 3; k++)
    {
        uint word = lt2_buffers[LT2_BUFFER_OWN_STILL].words[at[k] * LT2_BAKE_TEXEL_WORDS + LT2_BAKE_SUNS_SEEN_WORD];
        if ((word & LT2_BAKE_SUNS_SEEN_WHOLE) == 0u)
            return 0u;
        seen |= word >> LT2_BAKE_SUNS_SEEN_WHOLE_SHIFT;
    }
    int suns = min(lt2_sun_count(), LT2_BAKE_SUNS_SEEN);
    return ~seen & ((1u << uint(suns)) - 1u);
}

// ---------- the anchor: the still light held to the BSP's own lightmaps (docs/lt2.md, lane C)
//
// The art's light is the lightmaps': Halo's makers lit each surface with them, and classic draws them (the lightmap
// pass, rasterizer_xbox_environment.c's _lightmap_draw: the page's texel, bilinear, times the material colour and the
// bump's incident shading, in Halo's gamma). The bake is the same still light computed again, and it drifts from them
// (docs/lt2-findings.md, "Drift from classic"). So the still light at a structure pixel is classic's light there, the
// lightmap's times its incident shading, times the detail the bake has and the lightmap cannot hold:
//     still = lightmap x incident shading x bake(pixel) / bake low-passed over the lightmap's texel there
// the ratio in luminance (the colour the lightmap's alone) at the triangle's interpolated normal, averaging to 1 over a
// lightmap texel: the bake's sharp shadows, nothing of its level or tint. The bump's response is classic's own, the
// incident shading (lt2_still_incident: the lightmap pass's lerp(1, dot(bump, incident), v0.a)), not the bake's at the
// shaded normal on top of it (the two together answered the bump twice). The suns are in the lightmaps (the tool's
// direct light), so the low-pass holds the bake's suns by their baked visibility and lane F's suns traced at the pixel
// (at the interpolated normal) are taken in the same ratio (LT2_IMAGE_STILL_ANCHOR's rgb, the lightmap times its
// incident shading over the low-pass, which lane F multiplies its suns' luminance by), never added on top; nor the
// changing lights the lightmap holds (lane D's LT2_LIGHT_FLAG_LIGHTMAP: the fixtures lit live). Units: the compose
// takes the light as E / pi and the albedo as
// (material colour x texture)^2.2, and classic's pixel is lightmap x incident shading x material colour x texture in
// Halo's gamma, so the lightmap's light in the compose's linear space is (its texel x its incident shading) ^2.2: at
// exposure 1 an anchored pixel is classic's.

// (the material record's lightmap slot: xgpu_stream.h's struct xgpu_world_rt_material, word 14)
#define LT2_STILL_MATERIAL_LIGHTMAP 14u
// the low-pass's least (E / pi) and the most the lightmap may be brighter than it (8 stops) for the ratio to be
// trusted at all; past either, the lightmap alone. The ratio's most: a pixel at most 3 stops over its texel's mean
#define LT2_ANCHOR_FLOOR 1.0e-6
#define LT2_ANCHOR_RANGE 256.0
#define LT2_ANCHOR_MOST 8.0
// the stops under LT2_ANCHOR_RANGE over which the ratio is trusted less and less (lt2_still_anchor_trust)
#define LT2_ANCHOR_SOFT_STOPS 2.0

// how far the anchor's ratio is trusted where the lightmap is light times brighter than the bake's low-pass low: 1
// up to 6 stops, falling to 0 at LT2_ANCHOR_RANGE's 8, the still light there the lightmap's and the anchored one mixed
// by it (lt/lt2_still.comp). A bake far under the lightmap holds little of the light the lightmap does, from few of
// its samples: the audit's halves (tools/lt2_audit.py, every campaign map) put one texel's noise at p90 0.2 stop where
// the two agree, 0.5 at 2 to 3 stops, past 1 stop from 5 to 6 stops on. Trusted wholly up to 8 stops and not at all
// past them, such a bake's rare samples flipped cells from one side to the other: d20's purple walls drew its few lit
// texels as dark slashes, the cells about them anchored to a low-pass at the edge, those beside them the lightmap's. 0
// where it is not trusted (the low-pass under LT2_ANCHOR_FLOOR, not finite)
float lt2_still_anchor_trust(float light, float low)
{
    if (!(low > LT2_ANCHOR_FLOOR) || isinf(low) || !(light > 0.0))
        return low > LT2_ANCHOR_FLOOR && !isinf(low) ? 1.0 : 0.0;
    return clamp((log2(LT2_ANCHOR_RANGE) - log2(light / low)) / LT2_ANCHOR_SOFT_STOPS, 0.0, 1.0);
}
// lane C's own slot 1: the anchor's image (xgpu_vulkan_lt2_bake.c's): rgb the lightmap's light (its incident shading
// in) over the low-pass at a structure pixel, a 1 where the pixel is anchored, 0 not
#define LT2_IMAGE_STILL_ANCHOR (LT2_IMAGE_OWN_STILL + 1)

bool lt2_still_anchor_on()
{
    return (pass.lane[LT2_LANE_STILL].w & 2u) != 0u;
}

// ---------- the sun apart (the maintainer's rule, 2026-12-05: shadows and visibility from the trace, Classic the
// reference for the light terms): lane F's narrow suns (the sky's sun, not its fills: LT2_SUN_FILL_NARROWEST) are
// Classic's sun term (lane D's, at the strength the lightmap shows, lt_sun_k.c) times their traced visibility, added on
// top, never through the anchor's ratio. The rest of the light, the bake's (its lamps', every bounce, its fills'), is
// taken at Classic's level by alpha, the lightmap's light over the bake's: where the bake holds no narrow sun, the
// pixel's own ratio, exact (the lightmap holds no sun there either); where it does, the local alpha, the ratio at the
// texels about the point the structure shades from the suns (lt2_alpha_at: a hash grid of cells over the BSP, as fine
// as the lattice there; the BSP's median, alpha, where no cell near holds any; lt/lt2_bake_alpha.comp, once a whole
// bake is there); and never more than the lightmap's whole light. The lightmap is never parted into its sun and the
// rest texel by texel where it holds a sun: a texel holds one number, and every way of parting it read the bake's
// shadows or its bounce as the tool's sun somewhere (b30's gate black, a30's ravine 0.7 stops dark). Through the
// anchor's ratio a traced sun took Classic's level where the bake's low-pass held a sun the lightmap did not (a30's
// square and its dark rim). The narrow suns at most what the lightmap shows less the rest (lane row w bit 3, on unless
// HALO_LT2_SUN_CAP=0): Classic's brightness where the sun reaches, its shadows the trace's (the anchor's a 3 and over:
// lt/lt2_direct.glsl's lt2_suns_anchored)
// (the scratch past the bake's texels: lt/lt2_bake_alpha.comp's histogram, then alpha, alpha_lo, the count)
#define LT2_ALPHA_BINS 256u
#define LT2_ALPHA_PER_STOP 16.0
#define LT2_ALPHA_STOPS 8.0
// (the local alpha: a hash grid of LT2_ALPHA_CELL cells, each the texels with no sun in it, the sum of their log2
// ratio (fixed point, LT2_ALPHA_FIXED a stop) and their count, a cell and facing (lt2_alpha_facing) at a time;
// lt2_alpha_slots() slots of three words, a key its cell's index in the BSP's grid (lt2_alpha_grid) and its facing,
// plus 1 (0 an empty slot), found by linear probing: 12 MB)
#define LT2_ALPHA_CELL 1.0
#define LT2_ALPHA_FIXED 1024.0
// (the table's slots: twice the lattice's texels, a power of two, at least 2^LT2_ALPHA_SLOTS_LEAST_LOG2
// (xgpu_vulkan_lt2_bake.c's lt2_bake_alpha_words the same). A texel fills one cell of each level at the most and a
// coarse cell holds a fine one at the least; a fine cell holds a few of the lattice's texels (a50's BSP 0: 2.1 million
// texels, cells of 1 unit), so the table stays about half full at the most, a walk ends at an empty slot within a few
// probes, and LT2_ALPHA_PROBES bounds it whatever the fill. A fixed table a big lattice fills makes every insert, and
// every lookup of a cell not there, walk all its probes)
#define LT2_ALPHA_SLOTS_LEAST_LOG2 16u
#define LT2_ALPHA_PROBES 16u
// (the grid's reach, the BSP's own: its texels' least and most world unit on each axis (lt/lt2_bake_alpha.comp's mode
// 3), each biased by LT2_ALPHA_BIAS and the least as its complement, so that both are an atomicMax over a cleared word)
#define LT2_ALPHA_BOUNDS_AT (LT2_ALPHA_BINS + 4u)
#define LT2_ALPHA_BIAS 1073741824
#define LT2_ALPHA_GRID_AT (LT2_ALPHA_BINS + 10u)
// (the grid's cells past the texels' reach on each side, the neighbours lt2_alpha_at reads; the keys a grid may have
// at the most, its cells times six facings under 2^32: past that its cells grow)
#define LT2_ALPHA_MARGIN 2
#define LT2_ALPHA_KEYS 4.0e9
// the table's slots, log2 (lt2_alpha_slots_log2) and the scratch's words for the lattice's texels
uint lt2_alpha_slots_log2()
{
    uint wanted = max(2u * table.words[LT2_BAKE_HEADER + 3u], 1u << LT2_ALPHA_SLOTS_LEAST_LOG2);
    return uint(findMSB(wanted - 1u)) + 1u;
}

uint lt2_alpha_scratch()
{
    return LT2_ALPHA_GRID_AT + 3u * (1u << lt2_alpha_slots_log2());
}
// (the least light a lightmap page's texel stands for, luminance in the compose's linear space: half the first step of
// the pages' r5g6b5 (red and blue 0.5 / 31, green 0.5 / 63), ^2.2; a 0 texel is under it, not none: the pixel's own
// ratio, lt/lt2_still.comp's)
#define LT2_ALPHA_PAGE_LEAST 5.0e-5
// (a texel with no sun: its suns' light under this share of the rest of its light)
#define LT2_ALPHA_SUNLESS 0.02
// (the texels with no sun alpha takes at the least)
#define LT2_ALPHA_LEAST 1000u

// a surface's facing among six (+-x, +-y, +-z: its normal's largest axis), the cells' second key: a floor, a wall and a
// ceiling in one cell are each lit their own way (a10's cryo bay's floor took its walls' ratio, 1.3 stops dark)
uint lt2_alpha_facing(vec3 n)
{
    vec3 a = abs(n);
    uint axis = a.x >= a.y && a.x >= a.z ? 0u : a.y >= a.z ? 1u : 2u;
    return axis * 2u + (n[axis] < 0.0 ? 1u : 0u);
}

// the local alpha's grid: the BSP's reach (its texels', LT2_ALPHA_MARGIN cells about it) in cells of LT2_ALPHA_CELL,
// or larger where a BSP's are too many for a key (b30's and d40's outdoor BSPs span 2000 units: the levels are not
// within any fixed reach, and a Custom Edition map's may be anywhere); size 0 where no texel set it
struct Lt2AlphaGrid
{
    vec3 origin;
    float cell;
    uvec3 size;
};

Lt2AlphaGrid lt2_alpha_grid()
{
    Lt2AlphaGrid g;
    uint at = table.words[LT2_BAKE_HEADER + 3u] * LT2_BAKE_TEXEL_WORDS + LT2_ALPHA_BOUNDS_AT;
    ivec3 lo, hi;
    for (int c = 0; c < 3; c++)
    {
        lo[c] = int(~lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + uint(c)]) - LT2_ALPHA_BIAS;
        hi[c] = int(lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 3u + uint(c)]) - LT2_ALPHA_BIAS;
    }
    g.origin = vec3(lo - LT2_ALPHA_MARGIN);
    g.cell = LT2_ALPHA_CELL;
    g.size = uvec3(0u);
    if (lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 3u] == 0u || any(lessThan(hi, lo)))
        return g;
    vec3 reach = vec3(hi - lo) + 1.0 + 2.0 * float(LT2_ALPHA_MARGIN);
    g.cell = max(LT2_ALPHA_CELL, pow(reach.x * reach.y * reach.z * 6.0 / LT2_ALPHA_KEYS, 1.0 / 3.0));
    g.size = uvec3(ceil(reach / g.cell));
    return g;
}

// a point's cell in the grid
ivec3 lt2_alpha_cell_of(Lt2AlphaGrid g, vec3 p)
{
    return ivec3(floor((p - g.origin) / g.cell));
}

// (the local alpha's two levels: the grid's own cells, and coarse ones LT2_ALPHA_COARSE of them a side, keyed past
// the fine ones in the same table; a texel adds to its cell in both (lt/lt2_bake_alpha.comp). The coarse level is
// what a fine cell with few texels, or none, about a point falls back on, smoothly: lt2_alpha_at)
#define LT2_ALPHA_COARSE 4
// (a cell's confidence, its texels' count over that plus LT2_ALPHA_HALF: half at LT2_ALPHA_HALF texels; and the
// weight of each level's prior, the coarse estimate under the fine cells and the BSP's alpha under the coarse ones,
// against a cell's trilinear weight (1 at its centre))
#define LT2_ALPHA_HALF 4.0
#define LT2_ALPHA_FINE_PRIOR 0.5
#define LT2_ALPHA_COARSE_PRIOR 0.25

// a level's grid: the fine one's cells LT2_ALPHA_COARSE times as large, from the same origin
Lt2AlphaGrid lt2_alpha_level(Lt2AlphaGrid g, int level)
{
    if (level != 0)
    {
        g.cell *= float(LT2_ALPHA_COARSE);
        g.size = (g.size + uvec3(LT2_ALPHA_COARSE - 1)) / uint(LT2_ALPHA_COARSE);
    }
    return g;
}

// a cell's key at a level (fine: its index in the grid and a facing; coarse: the same in the coarse grid, past every
// fine key), 0 outside the grid or past what a key holds
uint lt2_alpha_key(Lt2AlphaGrid g, int level, ivec3 cell, uint facing)
{
    Lt2AlphaGrid l = lt2_alpha_level(g, level);
    if (any(lessThan(cell, ivec3(0))) || any(greaterThanEqual(uvec3(cell), l.size)))
        return 0u;
    float past = level != 0 ? float(g.size.x) * float(g.size.y) * float(g.size.z) * 6.0 : 0.0;
    float index = ((float(cell.z) * float(l.size.y) + float(cell.y)) * float(l.size.x) + float(cell.x)) * 6.0;
    if (past + index + 7.0 > 4294967295.0)
        return 0u;
    return (level != 0 ? g.size.x * g.size.y * g.size.z * 6u : 0u) +
        ((uint(cell.z) * l.size.y + uint(cell.y)) * l.size.x + uint(cell.x)) * 6u + facing + 1u;
}

uint lt2_alpha_hash(uint key)
{
    return (key * 2654435761u) >> (32u - lt2_alpha_slots_log2());
}

// a cell's log2 alpha and its count (0 none) in the grid past the bake's texels (lt/lt2_bake_alpha.comp's)
float lt2_alpha_cell(Lt2AlphaGrid g, int level, ivec3 cell, uint facing, out uint count)
{
    count = 0u;
    uint key = lt2_alpha_key(g, level, cell, facing);
    if (key == 0u)
        return 0.0;
    uint grid = table.words[LT2_BAKE_HEADER + 3u] * LT2_BAKE_TEXEL_WORDS + LT2_ALPHA_GRID_AT;
    uint slot = lt2_alpha_hash(key);
    for (uint probe = 0u; probe < LT2_ALPHA_PROBES; probe++)
    {
        uint at = grid + 3u * ((slot + probe) & ((1u << lt2_alpha_slots_log2()) - 1u));
        uint held = lt2_buffers[LT2_BUFFER_OWN_STILL].words[at];
        if (held == 0u)
            return 0.0;
        if (held == key)
        {
            count = lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 2u];
            return count > 0u ? float(int(lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 1u])) /
                (LT2_ALPHA_FIXED * float(count)) : 0.0;
        }
    }
    return 0.0;
}

// a level's log2 alpha at a point of a facing over prior (log2): the eight cells about its cell's corner nearest it,
// each by its trilinear weight times its confidence, over the prior by its weight. Every cell's weight falls to 0 at
// the edge of the eight it is among, so the estimate is continuous wherever the cells are: the eight's mean
// renormalized over those with texels, then the 27 about the point's cell, then the BSP's alpha, each where the one
// before had none, switched at the cells' edges, and a moonlit cliff whose cells held only the few texels the
// structure shades from the moon took one cell's ratio a block at a time, hard edged (a50's cliff, the pale squares)
float lt2_alpha_level_at(Lt2AlphaGrid g, int level, vec3 p, uint facing, float prior, float prior_weight)
{
    Lt2AlphaGrid l = lt2_alpha_level(g, level);
    vec3 at = (p - l.origin) / l.cell - 0.5;
    ivec3 base = ivec3(floor(at));
    vec3 f = at - vec3(base);
    float sum = prior_weight * prior, weights = prior_weight;
    for (int k = 0; k < 8; k++)
    {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
        uint count;
        float c = lt2_alpha_cell(g, level, base + o, facing, count);
        vec3 w3 = mix(1.0 - f, f, vec3(o));
        float w = w3.x * w3.y * w3.z * float(count) / (float(count) + LT2_ALPHA_HALF);
        sum += w * c;
        weights += w;
    }
    return sum / weights;
}

// the local alpha at a point of a surface of normal n: the fine cells of its facing about it over the coarse ones',
// over the BSP's (fallback) (lt2_alpha_level_at)
float lt2_alpha_at(vec3 p, vec3 n, float fallback)
{
    uint facing = lt2_alpha_facing(n);
    Lt2AlphaGrid grid = lt2_alpha_grid();
    if (grid.size.x == 0u)
        return fallback;
    float coarse = lt2_alpha_level_at(grid, 1, p, facing, log2(fallback), LT2_ALPHA_COARSE_PRIOR);
    return exp2(lt2_alpha_level_at(grid, 0, p, facing, coarse, LT2_ALPHA_FINE_PRIOR));
}

// whether the suns are apart (lane row w bit 2, the bake's alpha made for the bake shown: xgpu_vulkan_lt2_bake.c), and
// its alpha and alpha_lo; false where not (no alpha yet, or too few texels with no sun to tell: the whole ratio)
bool lt2_still_sun_apart(out float alpha, out float alpha_lo)
{
    alpha = alpha_lo = 0.0;
    if ((pass.lane[LT2_LANE_STILL].w & 4u) == 0u)
        return false;
    uint at = table.words[LT2_BAKE_HEADER + 3u] * LT2_BAKE_TEXEL_WORDS + LT2_ALPHA_BINS;
    alpha = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_STILL].words[at]);
    alpha_lo = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_STILL].words[at + 1u]);
    return alpha > 0.0 && alpha_lo > 0.0 && !isinf(alpha) && !isnan(alpha) && !isnan(alpha_lo);
}

// ---------- the lamps apart (#1785): the glows' direct light (the Remaster's: self-illuminated surfaces with no
// radiosity power, lit at their drawn radiance times their BSP's lamp ratio, xgpu_vulkan_lt2_bake.c's lt2_bake_glows)
// is the bake's own, traced (its shadows, its pool beside each glow), added on top of the rest of the light, never
// through the anchor's ratio: the lightmap holds none of it (Bungie's tool lit nothing from a surface with no power),
// so through the ratio it took the lightmap's texel's level and lit no pool of its own. The rest (every other lamp,
// the bounce, the fills) at each texel's own ratio, the lightmap's over the bake's rest less the glows'
// (lt/lt2_still.comp)

// whether the lamps are apart (lane row w bit 4: their shares made for the bake shown, xgpu_vulkan_lt2_bake.c)
bool lt2_still_lamps_apart()
{
    return (pass.lane[LT2_LANE_STILL].w & 16u) != 0u;
}

// a triangle's lightmap page: its texture slot, its size in texels and its corners' lightmap coordinates (the
// vertices' fifth word, two signed 16-bit values over 32767: world_rt.c's lightmap_uv); false where it has none: no
// page, or the slot's texels not in the hit set (its texture the stand-in, not the page's size)
bool lt2_still_lightmap_page(uint mesh, uint triangle, out uint slot, out vec2 size, out vec2 uv[3])
{
    slot = 0u;
    size = vec2(0.0);
    uv[0] = uv[1] = uv[2] = vec2(0.0);
    uint record = mesh << 2;
    uint corners = table.words[record], attributes = table.words[record + 1u], materials = table.words[record + 2u];
    if (mesh == 0u || attributes == 0u)
        return false;
    uint material = (table.words[materials + (triangle >> 1)] >> ((triangle & 1u) << 4)) & 0xFFFFu;
    slot = table.words[HIT_MATERIALS + (material << 4) + LT2_STILL_MATERIAL_LIGHTMAP];
    if (slot == 0u || slot >= HIT_TEXTURES)
        return false;
    uint page = table.words[pass.scene_at.x + slot * 2u];
    ivec2 texels = textureSize(hit_textures[nonuniformEXT(slot)], 0);
    if (page == 0u || texels.x != int(page & 0xFFFFu) || texels.y != int(page >> 16) || texels.x < 2 || texels.y < 2)
        return false;
    size = vec2(texels);
    for (int c = 0; c < 3; c++)
    {
        uint packed = table.words[attributes + 6u * table.words[corners + triangle * 3u + uint(c)] + 4u];
        uv[c] = vec2(float(int(packed << 16) >> 16), float(int(packed) >> 16)) / 32767.0;
    }
    return true;
}

// the page's light at lightmap coordinates st, E / pi in the compose's linear space: its texel as the lightmap pass
// samples it (bilinear, clamped to the page), ^2.2
vec3 lt2_still_lightmap_sample(uint slot, vec2 size, vec2 st)
{
    st = clamp(st, 0.5 / size, vec2(1.0) - 0.5 / size);
    vec3 t = textureLod(hit_textures[nonuniformEXT(slot)], st, 0.0).rgb;
    return pow(clamp(t, vec3(0.0), vec3(1.0)), vec3(2.2));
}

// the lightmap's light at barycentrics bary (1 - u - v, u, v) of a triangle; false none
bool lt2_still_lightmap_at(uint mesh, uint triangle, vec3 bary, out vec3 e)
{
    e = vec3(0.0);
    uint slot;
    vec2 size, uv[3];
    if (!lt2_still_lightmap_page(mesh, triangle, slot, size, uv))
        return false;
    e = lt2_still_lightmap_sample(slot, size, bary.x * uv[0] + bary.y * uv[1] + bary.z * uv[2]);
    return !any(isnan(e)) && !any(isinf(e));
}

// the lightmap pass's incident shading at barycentrics bary (1 - u - v, u, v) of a triangle, for a receiver of shaded
// (bump-mapped) normal shaded: what classic multiplies the lightmap's texel by in Halo's gamma, ^2.2 for the compose's
// linear space (rasterizer_xbox_environment.c's _lightmap_draw with lightmap_incident_radiosity_enabled, the default:
// combiner 0 the bump's dot with the incident direction's cube, combiner 1's alpha (1 - v0.a) + v0.a max(dot, 0)), from
// its vertex shader's inputs (program 16: oT3 the lightmap vertex's incident radiosity vector normalized, oD0.w its
// length squared) as the vertices' flags carry them (xgpu_stream.h's XGPU_WORLD_RT_VERTEX_INCIDENT_*), interpolated as
// the raster interpolates them. The texel holds the light at the triangle's normal, its cosine in (lt_sun_k.c's fit),
// and classic darkens it again by how far the bump turns from the light's dominant direction: flat ground under a sun
// that is not overhead shows less than its texel. 1 where the vertices have none (a model's, no lightmap vertex)
float lt2_still_incident(uint mesh, uint triangle, vec3 bary, vec3 shaded)
{
    uint record = mesh << 2;
    uint corners = table.words[record], attributes = table.words[record + 1u];
    if (mesh == 0u || attributes == 0u)
        return 1.0;
    float a = 0.0;
    vec3 d = vec3(0.0);
    for (int c = 0; c < 3; c++)
    {
        uint f = table.words[attributes + 6u * table.words[corners + triangle * 3u + uint(c)] + 5u];
        float squared = float((f >> 1) & 255u) / 255.0;
        if (squared > 0.0)
            d += bary[c] * lt2_unfold(vec2(float((f >> 9) & 2047u), float((f >> 20) & 2047u)) * (2.0 / 2047.0) - 1.0);
        a += bary[c] * squared;
    }
    if (!(a > 0.0) || !(dot(d, d) > 0.0))
        return 1.0;
    float shading = mix(1.0, clamp(dot(shaded, normalize(d)), 0.0, 1.0), clamp(a, 0.0, 1.0));
    return isnan(shading) ? 1.0 : pow(shading, 2.2);
}

// the bake's still light at a point of a triangle for a receiver of normal n, its luminance, E / pi, in three parts: x
// its lamps', every bounce and the fills' direct light, y the narrow suns' direct light, by their baked visibility, z
// the lamps apart's alone less the share the lightmap holds of them (in x too: lt2_still_shaded's lamps by the apart
// ones' share less the held, lt2_bake_read's): the anchor's low-pass's measure;
// false none
bool lt2_still_flat_at(uint triangle, vec2 bary, vec3 n, out vec3 light)
{
    light = vec3(0.0);
    Lt2Still s;
    vec3 e, lamps;
    if (!lt2_bake_read(triangle, bary, false, s) || !lt2_still_shaded(s, n, n, e, lamps))
        return false;
    light = vec3(dot(e + lt2_still_sun_part(s.seen, n, n, false), vec3(0.2126, 0.7152, 0.0722)),
        dot(lt2_still_sun_part(s.seen, n, n, true), vec3(0.2126, 0.7152, 0.0722)),
        (s.shown - s.held) * dot(lamps, vec3(0.2126, 0.7152, 0.0722)));
    return !any(isnan(light)) && !any(isinf(light));
}

// the bake's light low-passed over the lightmap's texel at barycentrics bary of a triangle of the bake's structure, in
// lt2_still_flat_at's three parts (centre: the bake's flat light there, as lt2_still_flat_at has it): a tent a texel wide
// each way along the page's texel axes (taps half a texel apart, weights 1 2 1), where the bake's lattice is finer than
// the page; else the bake itself, which is then no finer than the lightmap. The texel's axes in barycentrics: the
// inverse of the triangle's lightmap coordinates' Jacobian. The taps go in pairs opposite each other about the pixel,
// each pair drawn in toward it as far as keeps both on the triangle (near an edge, a pair along it whole, one across it
// short): the kernel stays symmetric, so a gradient's mean over it is the pixel's own light, and it changes smoothly
// over the triangle, so the ratio does too. A tap off the triangle left out alone made the kernel one-sided near the
// edges (a lightmap texel is often as wide as a wall's triangles), its mean the light a half texel off to one side, and
// taps left out in whole pairs made the kernel jump where each pair left: the ratio drew the triangles on smooth walls
// as streaks and wedges (a10's bay, its back wall under the windows) and, where the light fell steeply, lit their edges
// (b30's ground under the Warthog, lane F's sun taken in that ratio)
vec3 lt2_still_low_pass(uint triangle, vec3 bary, vec3 n, vec3 centre, vec2 size, vec2 uv[3])
{
    vec2 e1 = (uv[1] - uv[0]) * size, e2 = (uv[2] - uv[0]) * size;
    float det = e1.x * e2.y - e2.x * e1.y;
    uint word = table.words[table.words[LT2_BAKE_HEADER] + triangle];
    float r = float(word & LT2_BAKE_MOST_R);
    if (!(abs(det) > 1.0e-8) || !(r > 0.0))
        return centre;
    vec2 du = vec2(e2.y, -e1.y) / det, dv = vec2(-e2.x, e1.x) / det;
    // (the page's texel across the lattice's cells: a cell is 1 / r of the barycentrics)
    if (max(length(du), length(dv)) * r <= 1.5)
        return centre;
    vec3 sum = 4.0 * centre;
    float weights = 4.0;
    // (the four pairs: along each axis, weight 2 a tap, and the two diagonals, 1; each pair drawn in toward the pixel as
    // far as it must to stay on the triangle, its span s the most of 1 that keeps both taps there: b +- s step in it)
    const ivec2 pairs[4] = ivec2[4](ivec2(1, 0), ivec2(0, 1), ivec2(1, 1), ivec2(1, -1));
    vec2 b = clamp(bary.yz, vec2(0.0), vec2(1.0));
    float rest = max(1.0 - b.x - b.y, 0.0);
    for (int k = 0; k < 4; k++)
    {
        vec2 step = 0.5 * (float(pairs[k].x) * du + float(pairs[k].y) * dv);
        float s = 1.0;
        if (abs(step.x) > 0.0)
            s = min(s, b.x / abs(step.x));
        if (abs(step.y) > 0.0)
            s = min(s, b.y / abs(step.y));
        if (abs(step.x + step.y) > 0.0)
            s = min(s, rest / abs(step.x + step.y));
        step *= max(s, 0.0);
        vec3 light_a, light_b;
        if (!lt2_still_flat_at(triangle, b + step, n, light_a) || !lt2_still_flat_at(triangle, b - step, n, light_b))
            light_a = light_b = centre;
        float w = float((2 - abs(pairs[k].x)) * (2 - abs(pairs[k].y)));
        sum += w * (light_a + light_b);
        weights += 2.0 * w;
    }
    return sum / weights;
}

// the anchored still light at a hit of the structure (a probe's ray's): the lightmap's light there, E / pi, which
// holds every still light (the lamps, the bounces, the suns' direct); else (the anchor off, no page) the bake's whole
// still light (lt2_still_whole_at). False where neither holds it
bool lt2_still_anchored_at(uint mesh, uint triangle, vec3 bary, vec3 n, vec3 s, out vec3 e)
{
    if (lt2_still_anchor_on() && mesh == pass.lane[LT2_LANE_STILL].z && lt2_still_lightmap_at(mesh, triangle, bary, e))
        return true;
    return lt2_still_whole_at(mesh, triangle, bary, n, s, e);
}

#endif
