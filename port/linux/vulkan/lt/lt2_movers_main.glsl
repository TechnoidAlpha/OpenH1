// LT2_MOVERS_MAIN.GLSL
//
// lt2, lane G: the movers kernel's body (lt2_movers.comp, and with LT2_MOVERS_DEBUG its debug views'
// lt2_movers_debug.comp: HALO_LT2_MOVERS_DEBUG). What it does: lt2_movers.comp's comment.

#include "lt2_common.glsl"
#include "lt2_movers.glsl"
#include "lt2_movers_occlusion.glsl"
#include "lt2_lights.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

#include "lt2_movers_shapes.glsl"

shared uint tile_low[3], tile_high[3];
shared uint tile_count, tile_directed;
// the tile's shapes, decoded once (lt2_shape_pack's six rows each, then their light's two: lt2_movers_shapes.comp's)
#define TILE_SHAPE_ROWS 8u
shared vec4 tile_shapes[PROXIES_MOST * TILE_SHAPE_ROWS];
// each thread's point (and its object's slot) and normal (and kind), for its 2x2 quad's sharing of the shapes' work,
// and its part of the quad's products
shared vec4 quad_point[64], quad_normal[64];
shared float quad_open[64], quad_left[64];
shared vec3 quad_bounce[64];

// (floats ordered as unsigned words, for the tile's box by atomics)
uint lt2_order(float x)
{
    uint u = floatBitsToUint(x);
    return (u & 0x80000000u) != 0u ? ~u : u | 0x80000000u;
}

float lt2_unorder(uint u)
{
    return uintBitsToFloat((u & 0x80000000u) != 0u ? u & 0x7fffffffu : ~u);
}

void lt2_shape_pack(uint at, Lt2Shape shape)
{
    tile_shapes[at] = vec4(shape.a, shape.radius);
    tile_shapes[at + 1u] = vec4(shape.b, shape.box ? 1.0 : 0.0);
    tile_shapes[at + 2u] = vec4(shape.axes[0], shape.extents.x);
    tile_shapes[at + 3u] = vec4(shape.axes[1], shape.extents.y);
    tile_shapes[at + 4u] = vec4(shape.centre, shape.extents.z);
    tile_shapes[at + 5u] = vec4(shape.bound, shape.owner, shape.reach, 0.0);
}

Lt2Shape lt2_shape_unpack(uint at)
{
    Lt2Shape shape;
    vec4 r0 = tile_shapes[at], r1 = tile_shapes[at + 1u], r2 = tile_shapes[at + 2u], r3 = tile_shapes[at + 3u];
    vec4 r4 = tile_shapes[at + 4u], r5 = tile_shapes[at + 5u];
    shape.a = r0.xyz;
    shape.radius = r0.w;
    shape.b = r1.xyz;
    shape.box = r1.w > 0.5;
    shape.axes = mat3(r2.xyz, r3.xyz, cross(r2.xyz, r3.xyz));
    shape.extents = vec3(r2.w, r3.w, r4.w);
    shape.centre = r4.xyz;
    shape.bound = r5.x;
    shape.owner = r5.y;
    shape.reach = r5.z;
    return shape;
}

float lt2_shape_cover(Lt2Shape shape, vec3 p, vec3 L, float k)
{
    // (the ray's nearest approach to the shape: a capsule's segment's, a box's centre's)
    float along;
    if (shape.box || dot(shape.b - shape.a, shape.b - shape.a) < 1.0e-8)
        along = dot(shape.centre - p, L);
    else
    {
        vec3 u = shape.b - shape.a, w = p - shape.a;
        float b = dot(L, u), c = dot(u, u), d = dot(L, w), e = dot(u, w), denominator = c - b * b;
        float s = denominator > 1.0e-6 ? clamp((d * b - e) / denominator, 0.0, 1.0) : 0.5;
        along = dot(shape.a + u * s - p, L);
    }
    if (along + shape.bound < LT2_SHADOW_NEAR || along - shape.bound > LT2_SHADOW_REACH)
        return 1.0;
    float cover = 1.0, at = along;
    for (int k_step = -2; k_step <= 2; k_step++)
    {
        float t = along + float(k_step) * 0.5 * shape.bound;
        if (t < LT2_SHADOW_NEAR || t > LT2_SHADOW_REACH)
            continue;
        float c = clamp(0.5 + 0.5 * lt2_shape_distance(shape, p + L * t) / (k * t), 0.0, 1.0);
        if (c < cover)
        {
            cover = c;
            at = t;
        }
    }
    cover = smoothstep(0.0, 1.0, cover);
    return mix(cover, 1.0, smoothstep(0.6 * LT2_SHADOW_REACH, LT2_SHADOW_REACH, at));
}

void main()
{
    uint thread = gl_LocalInvocationIndex;
    if (thread == 0u)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            tile_low[axis] = 0xffffffffu;
            tile_high[axis] = 0u;
        }
        tile_count = 0u;
        tile_directed = 0u;
    }
    barrier();

    // (the thread's pixel: four threads in a row a 2x2 quad, four quads a row, so a quad shares the shapes' work)
    uint quad = thread >> 2, lane = thread & 3u;
    ivec2 pixel = ivec2(gl_WorkGroupID.xy) * 8 + ivec2((quad & 3u) * 2u + (lane & 1u), (quad >> 2) * 2u + (lane >> 1)) +
        pass.rectangle.xy;
    bool inside = all(lessThan(pixel, pass.rectangle.zw));
    vec3 p = vec3(0.0), n = vec3(0.0, 0.0, 1.0), shaded = n;
    uint owner = 0u, kind = LT2_VIS_KIND_NONE;
    vec4 direction = vec4(0.0);
    Lt2Harmonics harmonics;
    bool has_light = false;
    // (the structure's: no object's slot, so every shape shades it)
    float own_slot = -1000.0;
    bool unbaked = false;
    if (inside)
    {
        bool present = lt2_surface(pixel, p, n, shaded, owner);
        kind = lt2_vis_read(pixel).kind;
        // (until vis has a kind at the pixel: the pre-pass's owner, 0 the structure)
        if (kind == LT2_VIS_KIND_NONE && present)
            kind = owner == 0u ? LT2_VIS_KIND_STRUCTURE : lt2_first_person(owner) ? LT2_VIS_KIND_FIRST_PERSON :
                LT2_VIS_KIND_MOVING;
        // (a structure pixel the bake does not hold (a triangle with no texels, a static placement in the structure's
        // instance): lit from the grid as an object is, the final reading movers' rgb there)
        unbaked = kind == LT2_VIS_KIND_STRUCTURE && !(lt2_fetch(LT2_IMAGE_STILL, pixel).a > 0.0);
        if (kind == LT2_VIS_KIND_STRUCTURE && !unbaked)
            direction = lt2_fetch(LT2_IMAGE_STILL_DIRECTION, pixel);
        else if (kind != LT2_VIS_KIND_NONE)
        {
            // (the weapon in hand lit from the grid at the eye: its pixels' points are where its own projection puts
            // them, which a wall the gun clips into can put behind the wall; the eye is always in the open, and moves
            // smoothly through the grid, so the weapon's light is the player's place's and steady)
            vec3 at = kind == LT2_VIS_KIND_FIRST_PERSON ? pass.camera[0].xyz : p;
            has_light = (pass.lane[LT2_LANE_MOVERS].w & 2u) == 0u && lt2_probe_harmonics(at, shaded, harmonics);
            // (the pre-pass's owner slot plus 2 in the low byte of its second word: xgpu.h's
            // XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS)
            own_slot = float(lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel).y & 0xffu) - 2.0;
        }
    }
    // (the block's counts are floats: d3d8_device.c's halo_world_ao_window)
    uint count = min(min(lt2_proxy_count(BLOCK_COUNT_WORD), lt2_proxy_count(BLOCK_DYNAMIC_WORD)), PROXIES_MOST);
    bool shadowed = kind != LT2_VIS_KIND_NONE && kind != LT2_VIS_KIND_FIRST_PERSON && count > 0u &&
        (pass.lane[LT2_LANE_MOVERS].w & 1u) == 0u;
    bool directed = shadowed && direction.w > 0.0 && dot(direction.xyz, direction.xyz) > 0.25;
    if (shadowed)
        for (int axis = 0; axis < 3; axis++)
        {
            atomicMin(tile_low[axis], lt2_order(p[axis]));
            atomicMax(tile_high[axis], lt2_order(p[axis]));
        }
    if (directed)
        atomicOr(tile_directed, 1u);
    quad_point[thread] = vec4(p, own_slot);
    quad_normal[thread] = vec4(n, shadowed && inside ? float(kind) : -1.0);
    barrier();

    // the tile's proxies: a thread a proxy, those whose bound grown by the shadow's reach meets the tile's box
    if (tile_low[0] <= tile_high[0] && thread < count)
    {
        Lt2Shape shape;
        if (lt2_shape(thread, shape))
        {
            vec3 low = vec3(lt2_unorder(tile_low[0]), lt2_unorder(tile_low[1]), lt2_unorder(tile_low[2]));
            vec3 high = vec3(lt2_unorder(tile_high[0]), lt2_unorder(tile_high[1]), lt2_unorder(tile_high[2]));
            vec3 nearest = clamp(shape.centre, low, high);
            float reach = max(shape.reach, tile_directed != 0u ? shape.bound + LT2_SHADOW_REACH : 0.0);
            if (length(shape.centre - nearest) <= reach)
            {
                uint at = atomicAdd(tile_count, 1u) * TILE_SHAPE_ROWS, light = LT2_SHAPE_LIGHT_AT + thread * 8u;
                lt2_shape_pack(at, shape);
                for (uint row = 0u; row < 2u; row++)
                    tile_shapes[at + 6u + row] = uintBitsToFloat(uvec4(
                        lt2_buffers[LT2_MOVERS_PROXIES].words[light + row * 4u],
                        lt2_buffers[LT2_MOVERS_PROXIES].words[light + row * 4u + 1u],
                        lt2_buffers[LT2_MOVERS_PROXIES].words[light + row * 4u + 2u],
                        lt2_buffers[LT2_MOVERS_PROXIES].words[light + row * 4u + 3u]));
            }
        }
    }
    barrier();

    // the shapes' shadows: where the quad's four pixels are of one surface (one kind, one object, normals and points
    // close), each of them takes a quarter of the shapes at its own point, and each pixel the product of the four
    // (the occlusion is smooth over two pixels); else each pixel all of them
    float distance = length(p - pass.camera[0].xyz);
    bool split = shadowed && inside;
    for (uint other = 0u; other < 4u && split; other++)
    {
        uint at = (quad << 2) | other;
        split = quad_normal[at].w == float(kind) && quad_point[at].w == own_slot &&
            dot(quad_normal[at].xyz, n) > 0.9 && length(quad_point[at].xyz - p) < 0.02 * distance + 0.02;
    }
    // (every pair of the quad: the four come to the same answer)
    for (uint first = 0u; first < 4u && split; first++)
        for (uint second = first + 1u; second < 4u && split; second++)
        {
            vec4 pa = quad_point[(quad << 2) | first], pb = quad_point[(quad << 2) | second];
            vec4 na = quad_normal[(quad << 2) | first], nb = quad_normal[(quad << 2) | second];
            split = na.w == nb.w && pa.w == pb.w && dot(na.xyz, nb.xyz) > 0.9 &&
                length(pa.xyz - pb.xyz) < 0.02 * distance + 0.02;
        }
    vec3 L = directed ? normalize(direction.xyz) : n;
    float share = directed ? clamp(direction.w, 0.0, 1.0) : 0.0, k = mix(LT2_SHADOW_WIDE, LT2_SHADOW_NARROW, share);
    float left = 1.0, open = 1.0;
    // (the objects' light they send onto the still ground: each shape's share of the receiver's hemisphere times its
    // light toward it, E / pi; at the bake's structure alone)
    vec3 bounce = vec3(0.0), sun_toward = lt2_sun_count() > 0 ? normalize(lt2_sun(0).axis.xyz) : vec3(0.0, 0.0, 1.0);
    if (shadowed && inside)
    {
        // (the share from the dominant direction: each shape's soft shadow about it; the rest, the light from every
        // side: the share of the cosine-weighted hemisphere each shape leaves. Off the surface a little, so a shape
        // resting on it is not inside the receiver's own point)
        vec3 from = p + n * 0.005;
        bool receiver_object = kind != LT2_VIS_KIND_STRUCTURE || unbaked;
        uint listed = tile_count, step = split ? 4u : 1u;
        for (uint k_item = split ? lane : 0u; k_item < listed && (left > 0.0 || open > 0.0); k_item += step)
        {
            Lt2Shape shape = lt2_shape_unpack(k_item * TILE_SHAPE_ROWS);
            if (shape.owner == own_slot)
                continue;
            // (at an object's pixel, a shape about the receiver's own point is its own, whatever its slot says: a
            // static placement's box of its collision geometry, a slot the pre-pass did not get)
            if (receiver_object && lt2_shape_distance(shape, from) < 0.02 + 0.05 * shape.bound)
                continue;
            if (directed)
                left *= lt2_shape_cover(shape, from, L, k);
            // (the light from every side: past the shape's reach none, faded to it over its last fifth)
            float away = length(shape.centre - from);
            if (away < shape.reach)
            {
                float occluded = (1.0 - smoothstep(0.8 * shape.reach, shape.reach, away)) *
                    (shape.box ? lt2_box_occlusion(shape.centre, shape.axes, shape.extents, from, n) :
                    lt2_capsule_occlusion(shape.a, shape.b, shape.radius, from, n));
                open *= 1.0 - occluded;
                if (!receiver_object && occluded > 0.0)
                {
                    // (the shape as a Lambertian sphere seen from the receiver: its disk's mean radiance at phase
                    // angle alpha, 2/3 of its albedo times the light's E / pi at full phase, by the Lambert sphere's
                    // phase function (sin alpha + (pi - alpha) cos alpha) / pi; and the light from every side)
                    uint at = k_item * TILE_SHAPE_ROWS;
                    float alpha = acos(clamp(dot(sun_toward, normalize(from - shape.centre)), -1.0, 1.0));
                    float phase = (sin(alpha) + (3.14159265 - alpha) * cos(alpha)) / 3.14159265;
                    bounce += occluded * LT2_BOUNCE_ALBEDO *
                        ((2.0 / 3.0) * phase * tile_shapes[at + 6u].rgb + tile_shapes[at + 7u].rgb);
                }
            }
        }
    }
    quad_open[thread] = open;
    quad_left[thread] = left;
    quad_bounce[thread] = bounce;
    barrier();
    if (split)
    {
        uint at = quad << 2;
        open = quad_open[at] * quad_open[at + 1u] * quad_open[at + 2u] * quad_open[at + 3u];
        left = quad_left[at] * quad_left[at + 1u] * quad_left[at + 2u] * quad_left[at + 3u];
        bounce = quad_bounce[at] + quad_bounce[at + 1u] + quad_bounce[at + 2u] + quad_bounce[at + 3u];
    }

    if (!inside)
        return;
    vec4 result = vec4(0.0, 0.0, 0.0, 1.0);
    if (has_light)
        result.rgb = lt2_harmonics_light(harmonics, shaded);
    // (at the bake's structure: the objects' bounce, which the final adds to the still light)
    else if (kind == LT2_VIS_KIND_STRUCTURE && !unbaked)
        result.rgb = bounce;
    if (shadowed)
        result.a = clamp(1.0 - share * (1.0 - left) - (1.0 - share) * (1.0 - open), 0.0, 1.0);
#ifdef LT2_MOVERS_DEBUG
    // (HALO_LT2_MOVERS_DEBUG: an object's pixel shows the finer cascade's state about it: magenta the grid not read;
    // else r 1 inside the box, g the share of its 8 probes filled for their cells, b the share of those in the open)
    // (=7: the structure's still light (in a, as the view shows it) and the objects' from the grid, each as a grey of
    // its decade: 0.1 under 0.01, 0.35 to 0.1, 0.65 to 1, 1 past)
    // (=9: at the structure, the grid's light against its still light: a 0.5 the same, 0 four times darker, 1 four
    // times brighter, as the view's grey)
    if (pass.lane[LT2_LANE_MOVERS].z == 9u && kind == LT2_VIS_KIND_STRUCTURE)
    {
        vec3 grid;
        const vec3 lum = vec3(0.2126, 0.7152, 0.0722);
        float still = dot(lt2_fetch(LT2_IMAGE_STILL, pixel).rgb, lum);
        bool has = lt2_probe_at(p, shaded, grid);
        result = vec4(0.0, 0.0, 0.0, has && still > 1.0e-4 ?
            clamp(0.5 + 0.25 * log2(max(dot(grid, lum), 1.0e-6) / still), 0.0, 1.0) : 0.0);
    }
    // (=8: the same with the structure's light from the grid too, in place of its still light)
    if ((pass.lane[LT2_LANE_MOVERS].z == 7u || pass.lane[LT2_LANE_MOVERS].z == 8u) && kind != LT2_VIS_KIND_NONE)
    {
        vec3 grid = vec3(0.0);
        if (kind == LT2_VIS_KIND_STRUCTURE && pass.lane[LT2_LANE_MOVERS].z == 8u)
            lt2_probe_at(p, shaded, grid);
        float v = dot(kind != LT2_VIS_KIND_STRUCTURE ? result.rgb : pass.lane[LT2_LANE_MOVERS].z == 8u ? grid :
            lt2_fetch(LT2_IMAGE_STILL, pixel).rgb, vec3(0.2126, 0.7152, 0.0722));
        float grey = v < 0.01 ? 0.1 : v < 0.1 ? 0.35 : v < 1.0 ? 0.65 : 1.0;
        result = vec4(vec3(grey), grey);
    }
    else if (pass.lane[LT2_LANE_MOVERS].z != 0u && kind != LT2_VIS_KIND_NONE && kind != LT2_VIS_KIND_STRUCTURE)
    {
        // (=4: the screen's quarters, left to right: the nearest probe's bake light at its hits, their albedo, the
        // sky where its rays left, and the pixel's light from the grid, each by its decade)
        uint mode = pass.lane[LT2_LANE_MOVERS].z;
        if (mode == 4u)
        {
            vec4 t = lt2_probes_debug_record(p);
            int quarter = clamp((pixel.x - pass.rectangle.x) * 4 / max(pass.rectangle.z - pass.rectangle.x, 1), 0, 3);
            float v = quarter == 3 ? dot(result.rgb, vec3(0.2126, 0.7152, 0.0722)) : t[quarter];
            result.rgb = lt2_probes_decade(v);
        }
        // (=5: the pixel's light from the grid by its decade; =6: the nearest probe's light from every side, Y0 L0)
        else if (mode == 5u)
            result.rgb = lt2_probes_decade(dot(result.rgb, vec3(0.2126, 0.7152, 0.0722)));
        else if (mode == 6u)
            result.rgb = lt2_probes_decade(LT2_PROBES_Y0 * dot(lt2_probes_debug_probe(p, 3) * 0.25,
                vec3(0.2126, 0.7152, 0.0722)));
        else
            result.rgb = mode == 1u ? lt2_probes_debug(p, shaded) : lt2_probes_debug_probe(p, int(mode));
    }
#endif
#ifdef LT2_MOVERS_DEBUG
    // (=10: at the structure, the shapes: 1 none in the window, 0.65 none reaching the tile, 0.35 some, 0.1 the
    // block's count past the most)
    if (pass.lane[LT2_LANE_MOVERS].z == 10u && kind == LT2_VIS_KIND_STRUCTURE)
        result.a = lt2_proxy_count(BLOCK_COUNT_WORD) > 64u ? 0.1 : count == 0u ? 1.0 : tile_count == 0u ? 0.65 : 0.35;
    // (=11: at the structure, the distance to the nearest shape's centre over 8 world units; =12: the kinds' sum over
    // 64, the shapes read)
    // (=13: as 11, the boxes alone (a vehicle's boxes, or its field as its box): whether the vehicles have theirs)
    if ((pass.lane[LT2_LANE_MOVERS].z >= 11u && pass.lane[LT2_LANE_MOVERS].z <= 13u) && kind == LT2_VIS_KIND_STRUCTURE)
    {
        float nearest = 1.0e9, kinds = 0.0;
        for (uint k_item = 0u; k_item < count; k_item++)
        {
            Lt2Shape shape;
            kinds += lt2_proxy_row(k_item, 0u).w;
            if (lt2_shape(k_item, shape) && (pass.lane[LT2_LANE_MOVERS].z != 13u || shape.box))
                nearest = min(nearest, length(shape.centre - p));
        }
        result.a = pass.lane[LT2_LANE_MOVERS].z != 12u ? clamp(nearest / 8.0, 0.0, 1.0) : clamp(kinds / 64.0, 0.0, 1.0);
    }
#endif
    imageStore(lt2_float_out[LT2_IMAGE_MOVERS], pixel, result);
}
