// LT2_MOVERS_SHAPES.GLSL
//
// lt2, lane G: the window's shapes (the world AO's proxies, copied each frame into the lane's buffer: the block
// xgpu_stream.h's struct xgpu_world_ao_block as words, then each shape's light, LT2_SHAPE_LIGHT_AT) decoded as
// capsules (a sphere's ends the same) and boxes, for lt2_movers_main.glsl and lt2_movers_shapes.comp. Included after
// lt2_common.glsl.

#ifndef LT2_MOVERS_SHAPES_GLSL
#define LT2_MOVERS_SHAPES_GLSL

// (xgpu_stream.h's struct xgpu_world_ao_block, as words: the parameters' rows, the proxies')
#define BLOCK_COUNT_WORD 11u
#define BLOCK_DYNAMIC_WORD 13u
// (of the dynamic objects', the moving ones', first, and 1 where given: world_ao.c's parameters[1][2] and [1][3]; a
// recording made before has neither)
#define BLOCK_MOVING_WORD 14u
#define BLOCK_MOVING_GIVEN_WORD 15u
#define BLOCK_PROXIES_AT 16u
#define PROXIES_MOST 64u
#define PROXY_SPHERE 1
#define PROXY_CAPSULE 2
#define PROXY_BOX 3
#define PROXY_FIELD 4
// how far past a shape its shadow reaches (world units), and the cone's tangents at no share and at all of it
#define LT2_SHADOW_REACH 3.0
#define LT2_SHADOW_WIDE 0.25
#define LT2_SHADOW_NARROW 0.1
// the least occlusion of the light from every side worth computing (a shape is left out where its occlusion is
// under it, faded to it)
#define LT2_AO_LEAST 0.04

// each shape's record (lt2_movers_shapes.comp, once a frame), four vec4s a shape after the block's words (sizeof the
// block / 4: its size asserted by xgpu_vulkan_lt2_movers.c), all a tile and a pixel read of it (lt2_record_*):
//   0  its centre, its occlusion's reach (-1: no shape in the slot)
//   1  a capsule's end a and radius; a box's half axis x (its unit axis times its half extent) and half extent z
//   2  a capsule's end b and its bound; a box's half axis y and its bound negated (a box: the bound's sign)
//   3  its object's owner slot, then as half floats its light: the first sun's on it (rgb: the sun's colour, E / pi,
//      times whether the still world lets it through to the shape) and the still light about it from every side
//      (the probes' zeroth band, E / pi)
#define LT2_SHAPE_LIGHT_AT 6168u
#define LT2_SHAPE_RECORD_ROWS 4u
// the block's lighting points (xgpu_stream.h's struct xgpu_world_ao_block's lighting: by owner slot, the five points
// the game samples the object's lighting at, w 1 where it samples there: world_scene.c's
// world_scene_lighting_samples), and after the shapes' records each owner slot's light there, LT2_OWNER_LIGHT_WORDS
// words a slot (lt2_movers_shapes.comp's mean over its points, past the still world): its still light's harmonics in
// luminance (l0, lx, ly, lz), its suns' (lt2_owner_suns), and 1 where any point was measured (0 none)
#define LT2_LIGHTING_AT 4888u
#define LT2_LIGHTING_POINTS 5u
#define LT2_OWNER_LIGHT_AT (LT2_SHAPE_LIGHT_AT + PROXIES_MOST * LT2_SHAPE_RECORD_ROWS * 4u)
#define LT2_OWNER_LIGHT_WORDS 8u
// the objects' diffuse albedo their bounce is sent with (one for all: a marine's, a warthog's paint)
#define LT2_BOUNCE_ALBEDO 0.3

// ---------- a model's light against its lighting point's (the objects' still light, lt2_final.comp's classic_still)
//
// Classic lights a model with v0, built from the lightmap and the ground's texel under it at the points the game
// samples (object_lights.c's lights_prepare_for_object_static): what those points received, their shadows in.
// lt2 multiplies v0's ambient and directional terms by R = lt2's light at the pixel over lt2's light at those points,
// the same terms at both, each for a receiver facing as the pixel does (v0 turns the surface itself; at one facing
// at both, R holds no N.L of its own):
// - lane G's still light, the probes as filled (their rays take the lightmap's light where they meet the structure:
//   the still lights, the sky and the bounce at the art's level) as irradiance at the pixel's normal: at the points,
//   the mean of their harmonics read for a floor, turned to the pixel's normal; at the pixel, the probes about it
//   weighed by the side of its surface they are on, less those inside the object's own body (its shapes:
//   lt2_probes.glsl's bodies), mixed toward the points' light by the share of the probes' weight the body held. The
//   probes do not see the objects that move, so a probe inside one holds the light of the space it fills: about d40's
//   engine pistons the pit each stands in, read through it, R 0.1 to 0.5 over the pistons' tops where classic is
//   flat. Where the body holds every probe about the pixel, the grid cannot tell its light, and the still term is
//   the points', classic's level. Nor the probes held to the lightmap under each one (lt2_probes_floor's gain, an
//   object's own light's): v0 holds the level already, and a gain a probe, up to 32 times either way by the floor
//   under it (a pit beside a catwalk), drew blotches a probe wide on the pistons. The probes hold no sun's direct light (a ray
//   that leaves the scene takes the sky tag's light, lt2_sky_tag.glsl's, not the narrow suns': the lightmap's sunlit
//   ground they meet is their bounce), and the objects take the suns from rays;
// - each narrow sun's light on the receiver, its power times the pixel's normal's cosine to it (v0's directional
//   term is cosine shaped, and R scales that term alone: lt/compose.frag), where its ray reaches: from the pixel, past
//   everything (the structure, the objects, the ones classed still, the
//   model's own body as the caller says); from the game's points, past the still world (the structure and the
//   objects classed still, which the lightmap holds), the lightmap the game reads there holding no moving object:
//   there, the share of the suns' light from every side that reached the points, times the suns' light at n.
// Where nothing that moves blocks a sun, R is about 1 and the model is classic's; in a moving object's shadow, its
// share of the light from every side that is not the sun's. R once took the blocked sun's light off the still light,
// which holds none: on b30's beach 17 times the light left, R 0, the player in a landed Pelican's shadow a black
// silhouette (-3.8 stops against classic, where the sand beside him in lt2's shade is about -2.3)
#define LT2_LIGHT_MASK_STILL 0x41u
// (the structure, the objects and the objects classed still: lane F's suns' mask less the viewer's own body
// (lt2_direct.glsl's LT2_MASK_PLAYER, the first person's body the raster does not draw: with the camera off the
// player (a cinematic's, the script's), the player's model is drawn where that body stands, and its pixels' rays met
// it from inside), plus the still objects, which the probes' still light does not shade with the sun)
#define LT2_LIGHT_MASK_SUN 0x43u
#define LT2_LIGHT_SUN_WIDEST 3.2

// whether the sun's ray from p along d meets nothing of mask: skip (an instance's custom index, 0 none) let through
// whole; own (0 none) let through nearer than own_least along the ray (its own surface about the start)
bool lt2_light_sun_clear(vec3 p, vec3 d, float reach, uint mask, uint skip, uint own, float own_least)
{
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsNoOpaqueEXT, mask, p, 0.0, d, reach))
    {
        if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT)
        {
            uint hit = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
            if ((skip == 0u || hit != skip) &&
                (own == 0u || hit != own || rayQueryGetIntersectionTEXT(q, false) >= own_least))
                rayQueryConfirmIntersectionEXT(q);
        }
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// lt2's still light about p as the probes' harmonics in luminance (l0, lx, ly, lz), read for a receiver of normal n at
// p (the probes on its surface's side weigh more), as filled; zeros where the grid has none there
vec4 lt2_owner_still(vec3 p, vec3 n)
{
    Lt2Harmonics h;
    if (!lt2_probe_harmonics_as(p, n, false, h))
        return vec4(0.0);
    vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    return vec4(dot(h.l0, luma), dot(h.lx, luma), dot(h.ly, luma), dot(h.lz, luma));
}

// harmonics in luminance (lt2_owner_still's) as the irradiance at normal n, E / pi
float lt2_owner_still_at(vec4 h, vec3 n)
{
    return max(LT2_PROBES_Y0 * h.x + (2.0 / 3.0) * LT2_PROBES_Y1 * dot(h.yzw, n), 0.0);
}

// a narrow sun's light on a receiver: n zero, a quarter of its power (the mean of a surface's cosine to it over every
// way it faces: its light from every side); else its power times the receiver of normal n's cosine to it, 0 facing away
float lt2_owner_sun_weight(Lt2Light sun, vec3 n)
{
    float power = dot(max(sun.colour.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    if (!(power > 0.0) || sun.extent.x > LT2_LIGHT_SUN_WIDEST)
        return 0.0;
    return dot(n, n) > 0.0 ? power * max(dot(n, normalize(sun.axis.xyz)), 0.0) : 0.25 * power;
}

// each narrow sun's light (lt2_owner_sun_weight's, for n) where the sun's ray from p + lift reaches it past mask (skip
// let through whole, own nearer than own_least); no ray for a sun the receiver faces away from
float lt2_owner_suns(vec3 p, vec3 lift, vec3 n, uint mask, uint skip, uint own, float own_least)
{
    float light = 0.0;
    int suns = lt2_sun_count();
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        float weight = lt2_owner_sun_weight(sun, n);
        if (!(weight > 0.0))
            continue;
        if (lt2_light_sun_clear(p + lift, normalize(sun.axis.xyz), lt2_sun_reach(sun), mask, skip, own, own_least))
            light += weight;
    }
    return light;
}

// an owner slot's still light at its lighting points (lt2_movers_shapes.comp's) for a receiver of normal n; 0 none
float lt2_owner_still_light(int slot, vec3 n)
{
    if (slot < 0 || slot >= int(PROXIES_MOST))
        return 0.0;
    uint at = LT2_OWNER_LIGHT_AT + uint(slot) * LT2_OWNER_LIGHT_WORDS;
    if (!(uintBitsToFloat(lt2_buffers[LT2_MOVERS_PROXIES].words[at + 5u]) > 0.0))
        return 0.0;
    vec4 h = uintBitsToFloat(uvec4(lt2_buffers[LT2_MOVERS_PROXIES].words[at], lt2_buffers[LT2_MOVERS_PROXIES].words[at + 1u],
        lt2_buffers[LT2_MOVERS_PROXIES].words[at + 2u], lt2_buffers[LT2_MOVERS_PROXIES].words[at + 3u]));
    return lt2_owner_still_at(h, n);
}

// an owner slot's light at its lighting points for a receiver of normal n, its still light's and its suns'; 0 none
float lt2_owner_light(int slot, vec3 n)
{
    if (slot < 0 || slot >= int(PROXIES_MOST))
        return 0.0;
    uint at = LT2_OWNER_LIGHT_AT + uint(slot) * LT2_OWNER_LIGHT_WORDS;
    if (!(uintBitsToFloat(lt2_buffers[LT2_MOVERS_PROXIES].words[at + 5u]) > 0.0))
        return 0.0;
    // (the points' suns as the share of the narrow suns' light from every side that reached them (word 4 over the
    // whole), on a receiver of normal n: that share of the suns' light at n's cosine, as the pixel's suns are taken)
    float every = 0.0, facing = 0.0;
    int suns = lt2_sun_count();
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        every += lt2_owner_sun_weight(sun, vec3(0.0));
        facing += lt2_owner_sun_weight(sun, n);
    }
    float seen = every > 0.0 ?
        clamp(uintBitsToFloat(lt2_buffers[LT2_MOVERS_PROXIES].words[at + 4u]) / every, 0.0, 1.0) : 0.0;
    return lt2_owner_still_light(slot, n) + seen * facing;
}

// R where the owner's light is known: the pixel's over it, clamped to 4 (a model in the sun over a shaded point);
// 1 where it is not known or too dark to measure against
float lt2_owner_light_ratio(float here, float there)
{
    if (!(there > 1.0e-4))
        return 1.0;
    return clamp(here / there, 0.0, 4.0);
}

// one of the block's counts (a float's word: 0 where it is not a count)
uint lt2_proxy_count(uint word)
{
    float count = uintBitsToFloat(lt2_buffers[LT2_MOVERS_PROXIES].words[word]);
    return count >= 0.0 && count <= 1.0e6 ? uint(count) : 0u;
}

// the shapes the movers take: the objects' that can move (world_proxies_window_moving). The others never move: the
// bake traced them in its still world (LT2_BAKE_MASK_STILL, the same rule, world_rt_source_still), so their shadow and
// bounce on the still light are in it already, and the probes' rays meet them. Where the block does not say (a
// recording made before), the dynamic objects' all, as then
uint lt2_proxy_moving_count()
{
    uint count = min(min(lt2_proxy_count(BLOCK_COUNT_WORD), lt2_proxy_count(BLOCK_DYNAMIC_WORD)), PROXIES_MOST);
    return uintBitsToFloat(lt2_buffers[LT2_MOVERS_PROXIES].words[BLOCK_MOVING_GIVEN_WORD]) == 1.0 ?
        min(count, lt2_proxy_count(BLOCK_MOVING_WORD)) : count;
}

vec4 lt2_proxy_row(uint proxy, uint row)
{
    uint at = BLOCK_PROXIES_AT + proxy * 12u + row * 4u;
    return uintBitsToFloat(uvec4(lt2_buffers[LT2_MOVERS_PROXIES].words[at],
        lt2_buffers[LT2_MOVERS_PROXIES].words[at + 1u], lt2_buffers[LT2_MOVERS_PROXIES].words[at + 2u],
        lt2_buffers[LT2_MOVERS_PROXIES].words[at + 3u]));
}

// a proxy as one of two shapes: a capsule (a, b, radius: a sphere's a == b) or a box (centre, its unit axes, half
// extents); bound: its centre and the radius of a sphere about it. False where it is none (a field's other slots)
// a box's reach (world_proxies.c's world_proxy_reach at LT2_AO_LEAST: its faces' areas seen from afar)
float lt2_box_reach(vec3 e)
{
    float areas = length(vec3(e.y * e.z, e.x * e.z, e.x * e.y));
    return length(e) + sqrt(4.0 / (3.14159265 * LT2_AO_LEAST) * areas);
}

struct Lt2Shape
{
    bool box;
    vec3 a, b;
    float radius;
    mat3 axes;
    vec3 extents;
    vec3 centre;
    float bound;
    // its object's owner slot in the window (the world AO's: an object's own shapes do not shade it)
    float owner;
    // how far from its centre its occlusion of the light from every side is worth computing (under LT2_AO_LEAST)
    float reach;
};

bool lt2_shape(uint proxy, out Lt2Shape shape)
{
    vec4 r0 = lt2_proxy_row(proxy, 0u), r1 = lt2_proxy_row(proxy, 1u), r2 = lt2_proxy_row(proxy, 2u);
    int kind = int(r0.w + 0.5);
    shape.box = false;
    shape.a = shape.b = shape.centre = r0.xyz;
    shape.radius = 0.0;
    shape.axes = mat3(1.0);
    shape.extents = vec3(0.0);
    shape.bound = 0.0;
    shape.owner = r1.w;
    shape.reach = 0.0;
    if (kind == PROXY_SPHERE || kind == PROXY_CAPSULE)
    {
        shape.b = kind == PROXY_CAPSULE ? r1.xyz : r0.xyz;
        shape.radius = r2.x;
        shape.centre = 0.5 * (shape.a + shape.b);
        shape.bound = 0.5 * length(shape.b - shape.a) + shape.radius;
        // (world_proxies.c's world_proxy_reach at LT2_AO_LEAST: (r / d)^2 for a sphere; a capsule as a sphere of its
        // silhouette's area seen side on)
        float len = length(shape.b - shape.a);
        shape.reach = 0.5 * len + inversesqrt(LT2_AO_LEAST) *
            sqrt(shape.radius * shape.radius + 2.0 * shape.radius * len / 3.14159265);
        return shape.radius > 0.0;
    }
    if (kind == PROXY_BOX)
    {
        float x = length(r1.xyz), y = length(r2.xyz);
        if (!(x > 0.0) || !(y > 0.0) || !(r2.w > 0.0))
            return false;
        shape.box = true;
        shape.axes[0] = r1.xyz / x;
        shape.axes[1] = r2.xyz / y;
        shape.axes[2] = cross(shape.axes[0], shape.axes[1]);
        shape.extents = vec3(x, y, r2.w);
        shape.bound = length(shape.extents);
        shape.reach = lt2_box_reach(shape.extents);
        return true;
    }
    if (kind == PROXY_FIELD && proxy + 2u < PROXIES_MOST)
    {
        // (a vehicle's occlusion field, xgpu_stream.h's XGPU_WORLD_AO_PROXY_FIELD: the world to its voxels' place g =
        // M p + t, M's rows a turn over one scale, so p = M^T (g - t) / scale^2; its geometry's box, half extents in
        // voxels about the grid's middle)
        vec4 s0 = lt2_proxy_row(proxy + 1u, 0u), s1 = lt2_proxy_row(proxy + 1u, 1u), s2 = lt2_proxy_row(proxy + 1u, 2u);
        vec4 u2 = lt2_proxy_row(proxy + 2u, 2u);
        mat3 rows = transpose(mat3(r1.xyz, s0.xyz, s1.xyz));
        float scale = length(r1.xyz);
        if (!(scale > 0.0) || !(u2.x > 0.0) || !(u2.y > 0.0) || !(u2.z > 0.0))
            return false;
        vec3 middle = 0.5 * s2.xyz;
        shape.box = true;
        shape.axes = mat3(r1.xyz / scale, s0.xyz / scale, s1.xyz / scale);
        shape.centre = transpose(rows) * (middle - r2.xyz) / (scale * scale);
        shape.extents = u2.xyz / scale;
        shape.bound = length(shape.extents);
        shape.reach = lt2_box_reach(shape.extents);
        return true;
    }
    return false;
}


float lt2_shape_distance(Lt2Shape shape, vec3 x)
{
    if (shape.box)
    {
        vec3 local = transpose(shape.axes) * (x - shape.centre);
        vec3 d = abs(local) - shape.extents;
        return length(max(d, vec3(0.0))) + min(max(d.x, max(d.y, d.z)), 0.0);
    }
    vec3 ba = shape.b - shape.a, pa = x - shape.a;
    float h = dot(ba, ba) > 0.0 ? clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0) : 0.0;
    return length(pa - ba * h) - shape.radius;
}

// a record's row in the frame's records (record: its first word)
vec4 lt2_record_row(uint record, uint row)
{
    uint at = record + row * 4u;
    return uintBitsToFloat(uvec4(lt2_buffers[LT2_MOVERS_PROXIES].words[at],
        lt2_buffers[LT2_MOVERS_PROXIES].words[at + 1u], lt2_buffers[LT2_MOVERS_PROXIES].words[at + 2u],
        lt2_buffers[LT2_MOVERS_PROXIES].words[at + 3u]));
}

// a record's four rows from the shape and its light
void lt2_record_make(Lt2Shape shape, vec3 sun, vec3 around, out vec4 rows[4])
{
    rows[0] = vec4(shape.centre, shape.reach);
    if (shape.box)
    {
        rows[1] = vec4(shape.axes[0] * shape.extents.x, shape.extents.z);
        rows[2] = vec4(shape.axes[1] * shape.extents.y, -shape.bound);
    }
    else
    {
        rows[1] = vec4(shape.a, shape.radius);
        rows[2] = vec4(shape.b, shape.bound);
    }
    rows[3] = vec4(shape.owner, uintBitsToFloat(packHalf2x16(sun.rg)), uintBitsToFloat(packHalf2x16(vec2(sun.b,
        around.r))), uintBitsToFloat(packHalf2x16(around.gb)));
}

// a record's shape (rows 0 to 2; its owner from row 3)
Lt2Shape lt2_record_shape(vec4 r0, vec4 r1, vec4 r2, float owner)
{
    Lt2Shape shape;
    shape.centre = r0.xyz;
    shape.reach = r0.w;
    shape.box = r2.w < 0.0;
    shape.bound = abs(r2.w);
    shape.owner = owner;
    if (shape.box)
    {
        float x = length(r1.xyz), y = length(r2.xyz);
        shape.axes[0] = r1.xyz / x;
        shape.axes[1] = r2.xyz / y;
        shape.axes[2] = cross(shape.axes[0], shape.axes[1]);
        shape.extents = vec3(x, y, r1.w);
        shape.a = shape.b = r0.xyz;
        shape.radius = 0.0;
    }
    else
    {
        shape.a = r1.xyz;
        shape.radius = r1.w;
        shape.b = r2.xyz;
        shape.axes = mat3(1.0);
        shape.extents = vec3(0.0);
    }
    return shape;
}

// a record's light: the sun's on it (rgb), the light about it from every side
void lt2_record_light(vec4 r3, out vec3 sun, out vec3 around)
{
    vec2 rg = unpackHalf2x16(floatBitsToUint(r3.y)), ba = unpackHalf2x16(floatBitsToUint(r3.z));
    vec2 gb = unpackHalf2x16(floatBitsToUint(r3.w));
    sun = vec3(rg, ba.x);
    around = vec3(ba.y, gb);
}

#endif
