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
// the nearest distance along the ray a shape is looked at (a receiver's own contact)
#define LT2_SHADOW_NEAR 0.01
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
#define LT2_SHAPE_LIGHT_AT 4888u
#define LT2_SHAPE_RECORD_ROWS 4u
// the objects' diffuse albedo their bounce is sent with (one for all: a marine's, a warthog's paint)
#define LT2_BOUNCE_ALBEDO 0.3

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

// the share of the cone (apex p, axis L, tangent k) the shape leaves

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
