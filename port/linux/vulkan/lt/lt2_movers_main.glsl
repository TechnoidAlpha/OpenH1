// LT2_MOVERS_MAIN.GLSL
//
// lt2, lane G: the movers kernel's body (lt2_movers.comp, and with LT2_MOVERS_DEBUG its debug views'
// lt2_movers_debug.comp: HALO_LT2_MOVERS_DEBUG). What it does: lt2_movers.comp's comment.

// the dispatch's own: the BSP's default lighting where the scene has no bake (xgpu_vulkan_lt2_movers.c), as the tag
// stores it: its ambient (w 1 on, 0 none), its two distant lights' colours and the directions their light travels
#define LT2_OWN vec4 default_ambient; vec4 default_color0; vec4 default_direction0; vec4 default_color1; \
    vec4 default_direction1;
#include "lt2_common.glsl"
#include "lt2_movers.glsl"
#include "lt2_movers_occlusion.glsl"
#include "lt2_lights.glsl"
#include "lt2_vis.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

#include "lt2_movers_shapes.glsl"

// a point of a surface moved off it along n by its position's floating-point error (Waechter and Binder, Ray Tracing
// Gems chapter 6), and by at least 32 float steps of the largest coordinate (the point's or the eye's): the
// triangle's corners are as far from the origin as that, so the point's error off the surface is the largest
// coordinate's in every axis, not each coordinate's own (lt/lt2_direct.glsl's lt2_offset_ray, copied: why there)
vec3 lt2_owner_offset_ray(vec3 p, vec3 n)
{
    const float origin = 1.0 / 32.0, float_scale = 1.0 / 65536.0, int_scale = 256.0;
    ivec3 of_i = ivec3(int_scale * n);
    vec3 p_i = intBitsToFloat(floatBitsToInt(p) + ivec3(mix(vec3(of_i), vec3(-of_i), lessThan(p, vec3(0.0)))));
    vec3 moved = vec3(abs(p.x) < origin ? p.x + float_scale * n.x : p_i.x,
        abs(p.y) < origin ? p.y + float_scale * n.y : p_i.y, abs(p.z) < origin ? p.z + float_scale * n.z : p_i.z);
    vec3 at = abs(p), eye = abs(pass.camera[0].xyz);
    float largest = max(max(max(at.x, at.y), at.z), max(max(eye.x, eye.y), eye.z));
    float least = 32.0 * 1.1920929e-7 * largest, along = dot(moved - p, n);
    return along >= least ? moved : moved + n * (least - along);
}

// a model's pixel's sun rays' start, on the side of its surface toward d: on the ray-traced scene's own triangle (the
// vis's: the drawn depth's point is not on it, by the raster's and the BLAS's precision), off it by its floating-point
// error (lt2_owner_offset_ray); and facing, the cosine between d and the triangle's own face on the side the eye sees.
// Not lifted onto the curved surface its corners' normals make (Hanika's shadow terminator): lt/lt2_direct.glsl's
// lt2_receiver_lift lifts only a ray that leaves below its triangle's plane, and these leave on d's side of it. False
// where the vis has no triangle there: p then
bool lt2_owner_ray_start(ivec2 pixel, vec3 p, vec3 d, out vec3 start, out float facing)
{
    start = p;
    facing = 0.0;
    Lt2Vis v = lt2_vis_read(pixel);
    uvec3 index;
    uint attributes, positions, skinned;
    if (v.kind == LT2_VIS_KIND_NONE || !lt2_vis_corners(v, index, attributes, positions, skinned))
        return false;
    mat4x3 to_world = lt2_vis_to_world(v.instance);
    vec3 c[3];
    // (a skinned object's corners as posed, as its structure was refit: lt/hit_skinned.glsl)
    for (int k = 0; k < 3; k++)
        c[k] = to_world * vec4(lt2_vis_position(skinned, positions, index[k]), 1.0);
    vec3 e1 = c[1] - c[0], e2 = c[2] - c[0], face = cross(e1, e2);
    float area = dot(face, face);
    if (!(area > 1.0e-12))
        return false;
    vec3 out_ = (dot(face, d) < 0.0 ? -face : face) * inversesqrt(area);
    facing = dot(face, pass.camera[0].xyz - p) < 0.0 ? -dot(face, d) * inversesqrt(area) : dot(face, d) * inversesqrt(area);
    // (p onto the triangle's plane, its barycentrics clamped to it)
    vec3 on = p - dot(p - c[0], out_) * out_, w = on - c[0];
    float d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), dw1 = dot(w, e1), dw2 = dot(w, e2);
    float denominator = d11 * d22 - d12 * d12;
    if (!(abs(denominator) > 0.0))
        return false;
    float b1 = (d22 * dw1 - d12 * dw2) / denominator, b2 = (d11 * dw2 - d12 * dw1) / denominator;
    vec3 b = clamp(vec3(1.0 - b1 - b2, b1, b2), 0.0, 1.0);
    b /= max(b.x + b.y + b.z, 1.0e-6);
    start = lt2_owner_offset_ray(b.x * c[0] + b.y * c[1] + b.z * c[2], out_);
    return true;
}

// a leaf's (a two-sided model shader's card's) light through it against the light it reflects: green leaves let
// through about 0.7 of what they reflect (reflectance about 0.10, transmittance about 0.07 at 550 nm, the PROSPECT
// leaf model's typical blade, Jacquemoud and Baret 1990)
#define LT2_FOLIAGE_TRANSMISSION 0.7
// 1: the other objects' shapes darken a leaf too; 0 not (a canopy is porous: its leaves are lit through the other
// crowns' boxes, which stand for solid shapes)
#define LT2_FOLIAGE_OCCLUSION 0
#define LT2_INPUT_CARDS 0x800u
// the cosine to the sun of a model's face past which its own body shades it whole (below it, blended toward leaving
// the body out, down to 0)
#define LT2_OWN_SHADOW_FADE 0.25

shared uint tile_low[3], tile_high[3];
shared uint tile_count, tile_directed;
// the tile's shapes: their records (lt2_movers_shapes.glsl's four rows each), copied from the frame's
shared vec4 tile_shapes[PROXIES_MOST * LT2_SHAPE_RECORD_ROWS];
// each thread's point (and its object's slot) and normal (and kind), for its 2x2 quad's sharing of the shapes' work;
// then, once the quads have read them, its part of its quad's sums (the shapes' bounce and shares; open)
shared vec4 quad_point[64], quad_normal[64];
// each thread's whether an object's shape is near enough to shade it from every side (its quad's rays)
shared uint quad_near[64];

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

// The objects' shadows on the still light, traced against the objects that can move as they are drawn (their
// triangles), not their shapes: a shadow is the shape of what is there, a Shade's legs and gun, not its box's (a box
// is solid: a point under a Shade's was wholly dark, a square with hard edges). Each pixel casts LT2_MOVERS_RAYS rays,
// a pattern of Vogel's spiral turned about its middle by the pixel's place in a 4 x 4 block (an ordered dither's, as
// lane F's wide suns' pattern, lt/lt2_direct.glsl's lt2_sun_pattern), the same every frame: no noise, no history. Each
// of a pattern's points casts a hard shadow of the object, offset by its direction: one pattern for every pixel drew a
// penumbra as 8 offset copies of the shadow, hard-edged layers an eighth deep, faceted by the model's triangles (b40's
// Shade). Turned, a block's 16 patterns are 128 directions, and the frame lane takes each pixel's share as the mean of
// the 4 x 4 block about it on the pixel's own surface (lt/lt2_final.comp's lt2_movers_resolved): the penumbra is the
// 128 rays', without the dither's grain. Where all of them meet one, each ray's part changes smoothly with its distance
// (the fade at the reach's end, the measure 1 - (t / reach)^2), so their mean has no steps. The shapes only say where
// rays are worth casting.
// - The dominant direction's share: rays from p about L through the cone of tangent k (Vogel's spiral on its disk:
//   the share of the disk the objects leave, the penumbra), a hit at t taking its light, faded out from 0.6 to 1 times
//   LT2_SHADOW_REACH (the dominant direction is the still lights' mean, whose own distance is not known: a far mover's
//   shadow is left to the light from every side).
// - The light from every side (the sky's, the bounce's): the share of the cosine-weighted hemisphere about n the
//   objects block (Malley's: the spiral lifted onto the hemisphere), a hit at t counting 1 - (t / LT2_OPEN_REACH)^2:
//   the world AO's rays' measure (docs/world-ao.md, "The dynamic objects by rays"). A quad that shares them casts its
//   pattern together, a quarter at each pixel, turned by the quad's place in a 2 x 2 block (lt2_movers_quad_turn: any
//   4 x 4 block of pixels holds the four turns alike, so the resolve's mean is of 32 directions, evenly).
// skip: the receiver's own instance (an object's pixel; 0 none), which its own terms light.
#define LT2_MOVERS_RAYS 8u
#define LT2_OPEN_REACH 2.0
// (lt/lt2_direct.glsl's masks: the structure, which ends a ray (the still light holds what it blocks: a mover past a
// wall shades nothing); XGPU_VULKAN_INSTANCE_MOVING, the objects that can move; and the viewer's own body in first
// person (LT2_MASK_PLAYER), as the shapes held both. The objects classed still are the bake's, their shadow in the
// still light already, and those that cast no shadow are left out)
#define LT2_MOVERS_MASK 0x89u

// the pattern's index-th point on the unit disk (Vogel's spiral), turned by turn (its cosine and sine)
vec2 lt2_movers_point(uint index, vec2 turn)
{
    float r = sqrt((float(index) + 0.5) / float(LT2_MOVERS_RAYS)), a = float(index) * 2.39996323;
    vec2 at = vec2(cos(a), sin(a));
    return r * vec2(at.x * turn.x - at.y * turn.y, at.x * turn.y + at.y * turn.x);
}

// a pixel's turn of the pattern: sixteenths of the circle, by its place in a 4 x 4 block, an ordered dither's
// (neighbours far apart), the same every frame
vec2 lt2_movers_turn(ivec2 pixel)
{
    const uint bayer[16] = uint[16](0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u);
    float a = 6.28318531 * (float(bayer[(uint(pixel.y) & 3u) * 4u + (uint(pixel.x) & 3u)]) + 0.5) / 16.0;
    return vec2(cos(a), sin(a));
}

// a shared quad's turn: quarters of the circle, by the quad's place in a 2 x 2 block (quad: the pixel / 2), an
// ordered dither's
vec2 lt2_movers_quad_turn(ivec2 quad)
{
    const uint bayer[4] = uint[4](0u, 2u, 3u, 1u);
    float a = 6.28318531 * (float(bayer[(uint(quad.y) & 1u) * 2u + (uint(quad.x) & 1u)]) + 0.5) / 4.0;
    return vec2(cos(a), sin(a));
}

// the nearest distance along d from p within reach at which a ray meets an object that can move (the structure first:
// none), else -1
float lt2_movers_hit(vec3 p, vec3 d, float reach, uint skip)
{
    rayQueryEXT q;
    uvec3 skips = uvec3(skip, 0u, 0u);
    for (uint walk = 0u; walk < 2u; walk++)
    {
        LT2_SKIP_WALK(q, walk, gl_RayFlagsNoneEXT, LT2_MOVERS_MASK, p, d, reach)
        {
            if (lt2_walk_skipped(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false)), skips))
                continue;
            // (a candidate, an alpha-tested triangle's, taken whole: lt2_movers_shapes.glsl's lt2_light_sun_clear's
            // rule)
            if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT)
                rayQueryConfirmIntersectionEXT(q);
        }
        if (lt2_walk_final(q, walk, skips))
            break;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ||
        rayQueryGetIntersectionInstanceCustomIndexEXT(q, true) == 0)
        return -1.0;
    return rayQueryGetIntersectionTEXT(q, true);
}

// a unit vector's two perpendiculars
void lt2_movers_frame(vec3 axis, out vec3 u, out vec3 v)
{
    u = normalize(abs(axis.z) < 0.9 ? cross(axis, vec3(0.0, 0.0, 1.0)) : cross(axis, vec3(1.0, 0.0, 0.0)));
    v = cross(axis, u);
}

// the share of the dominant direction's light the objects leave
float lt2_movers_cover(vec3 p, vec3 L, float k, vec2 turn, uint skip)
{
    vec3 u, v;
    lt2_movers_frame(L, u, v);
    float sum = 0.0;
    for (uint index = 0u; index < LT2_MOVERS_RAYS; index++)
    {
        vec2 disk = k * lt2_movers_point(index, turn);
        float t = lt2_movers_hit(p, normalize(L + disk.x * u + disk.y * v), LT2_SHADOW_REACH, skip);
        sum += t < 0.0 ? 1.0 : smoothstep(0.6 * LT2_SHADOW_REACH, LT2_SHADOW_REACH, t);
    }
    return sum / float(LT2_MOVERS_RAYS);
}

// the share of the light from every side the objects block, by the pattern's points first, first + step, ... (a
// quad's quarter of them, or all)
float lt2_movers_blocked(vec3 p, vec3 n, uint first, uint step, vec2 turn, uint skip)
{
    vec3 u, v;
    lt2_movers_frame(n, u, v);
    float sum = 0.0, rays = 0.0;
    for (uint index = first; index < LT2_MOVERS_RAYS; index += step)
    {
        vec2 disk = lt2_movers_point(index, turn);
        float t = lt2_movers_hit(p, disk.x * u + disk.y * v + sqrt(max(1.0 - dot(disk, disk), 0.0)) * n,
            LT2_OPEN_REACH, skip);
        if (t >= 0.0)
            sum += 1.0 - (t / LT2_OPEN_REACH) * (t / LT2_OPEN_REACH);
        rays += 1.0;
    }
    return rays > 0.0 ? sum / rays : 0.0;
}

// an object's light from the BSP's default lighting at normal s, E / pi: the game's object lighting where no lightmap is
// under it (object_lights.c's lights_distant_lighting_at_point, the model shader's): the ambient and each distant
// light by the cosine to where it comes from, as the vertex shader sums them into its colour, which holds 0 to 1; in
// the lightmap's units, display-encoded, so linearised as the lightmap is (the bake's light is the page's ^2.2)
vec3 lt2_default_light(vec3 s)
{
    vec3 light = own.default_ambient.rgb +
        own.default_color0.rgb * max(dot(s, -own.default_direction0.xyz), 0.0) +
        own.default_color1.rgb * max(dot(s, -own.default_direction1.xyz), 0.0);
    return pow(clamp(light, vec3(0.0), vec3(1.0)), vec3(2.2));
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
    // (a two-sided model shader's cards, a plant's leaves: lit from both sides)
    bool cards = false;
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
            // (the pre-pass's owner slot plus 2 in the low byte of its second word, and the cards' bit: xgpu.h's
            // XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS, XGPU_WORLD_AO_INPUT_CARDS)
            uint word = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel).y;
            own_slot = float(word & 0xffu) - 2.0;
            cards = (word & LT2_INPUT_CARDS) != 0u;
            // (a card's side the eye sees: the light it reflects comes from that side, what it lets through from the
            // other; its probes are read from that side's point)
            if (cards)
            {
                vec3 view = pass.camera[0].xyz - p;
                n = dot(n, view) < 0.0 ? -n : n;
                shaded = dot(shaded, view) < 0.0 ? -shaded : shaded;
            }
            // (held to the lightmap under each probe: the game lights an object by the lightmap below it)
            has_light = (pass.lane[LT2_LANE_MOVERS].w & 2u) == 0u && lt2_probe_harmonics_as(at, shaded, true, harmonics);
        }
    }
    // (the block's counts are floats: d3d8_device.c's halo_world_ao_window)
    uint count = lt2_proxy_moving_count();
    bool shadowed = kind != LT2_VIS_KIND_NONE && kind != LT2_VIS_KIND_FIRST_PERSON && count > 0u &&
        (pass.lane[LT2_LANE_MOVERS].w & 1u) == 0u && !(cards && LT2_FOLIAGE_OCCLUSION == 0);
    bool directed = shadowed && direction.w > 0.0 && dot(direction.xyz, direction.xyz) > 0.25;
    // (the tile's box of its shadowed points: each subgroup's least and most first, one atomic a subgroup)
    for (int axis = 0; axis < 3; axis++)
    {
        uint low = subgroupMin(shadowed ? lt2_order(p[axis]) : 0xffffffffu);
        uint high = subgroupMax(shadowed ? lt2_order(p[axis]) : 0u);
        if (subgroupElect())
        {
            atomicMin(tile_low[axis], low);
            atomicMax(tile_high[axis], high);
        }
    }
    if (subgroupAny(directed) && subgroupElect())
        atomicOr(tile_directed, 1u);
    quad_point[thread] = vec4(p, own_slot);
    quad_normal[thread] = vec4(n, shadowed && inside ? float(kind) : -1.0);
    barrier();

    // the tile's shapes: a thread a shape, its record's centre and reach (the shadow's longer one where a pixel of the
    // tile has a dominant direction) against the tile's box; those that meet it copied whole
    if (tile_low[0] <= tile_high[0] && thread < count)
    {
        uint record = LT2_SHAPE_LIGHT_AT + thread * LT2_SHAPE_RECORD_ROWS * 4u;
        vec4 r0 = lt2_record_row(record, 0u);
        float bound = abs(uintBitsToFloat(lt2_buffers[LT2_MOVERS_PROXIES].words[record + 11u]));
        float reach = max(r0.w, tile_directed != 0u ? bound + LT2_SHADOW_REACH : -1.0);
        vec3 low = vec3(lt2_unorder(tile_low[0]), lt2_unorder(tile_low[1]), lt2_unorder(tile_low[2]));
        vec3 high = vec3(lt2_unorder(tile_high[0]), lt2_unorder(tile_high[1]), lt2_unorder(tile_high[2]));
        if (r0.w > 0.0 && length(r0.xyz - clamp(r0.xyz, low, high)) <= reach)
        {
            uint at = atomicAdd(tile_count, 1u) * LT2_SHAPE_RECORD_ROWS;
            tile_shapes[at] = r0;
            for (uint row = 1u; row < LT2_SHAPE_RECORD_ROWS; row++)
                tile_shapes[at + row] = lt2_record_row(record, row);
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
    // (off the surface a little, so a shape resting on it is not inside the receiver's own point; from the ray-traced
    // scene's own triangle there, on the side the eye sees (lt2_owner_ray_start, as a model's sun rays start), not
    // the drawn depth's point, which the raster's and the BLAS's precision put off it, the more so where the surface
    // is seen edge-on: a ray from behind the triangle meets it, the structure, which ends a ray as unshadowed)
    vec3 from = p + n * 0.005;
    if (inside && kind != LT2_VIS_KIND_NONE)
    {
        vec3 start;
        float facing;
        if (lt2_owner_ray_start(pixel, p, normalize(pass.camera[0].xyz - p), start, facing))
            from = start + n * 0.005;
    }
    bool receiver_object = kind != LT2_VIS_KIND_STRUCTURE || unbaked;
    // (the objects' light they send onto the still ground: each shape's share of the receiver's hemisphere times its
    // light toward it, E / pi; at the bake's structure alone. The shapes' shares (their sum, shares) only divide the
    // share the rays found blocked among them, by which shape's light reaches the receiver)
    vec3 bounce = vec3(0.0), sun_toward = lt2_sun_count() > 0 ? normalize(lt2_sun(0).axis.xyz) : vec3(0.0, 0.0, 1.0);
    float shares = 0.0;
    // (whether an object's shape is near enough to shade the point: along the dominant direction, from every side)
    bool cover_near = false, open_near = false;
    if (shadowed && inside)
        for (uint k_item = 0u; k_item < tile_count && !(cover_near && open_near); k_item++)
        {
            uint at = k_item * LT2_SHAPE_RECORD_ROWS;
            if (tile_shapes[at + 3u].x == own_slot)
                continue;
            // (along the dominant direction: the shape's bound within the cone's width of the ray toward L over its
            // reach; from every side: within the reach of the shape's occlusion, LT2_AO_LEAST's)
            vec3 to = tile_shapes[at].xyz - from;
            float bound = abs(tile_shapes[at + 2u].w), along = clamp(dot(to, L), 0.0, LT2_SHADOW_REACH);
            cover_near = cover_near || (directed && length(to - L * along) < bound + k * along + 0.05);
            open_near = open_near || length(to) < min(tile_shapes[at].w, bound + LT2_OPEN_REACH);
        }
    // (a split quad's four cast the rays from every side together, each a quarter of them: where any of them is near)
    quad_near[thread] = open_near ? 1u : 0u;
    barrier();
    if (split)
        open_near = (quad_near[quad << 2] | quad_near[(quad << 2) + 1u] | quad_near[(quad << 2) + 2u] |
            quad_near[(quad << 2) + 3u]) != 0u;
    if (shadowed && inside)
    {
        if (cover_near)
            left = lt2_movers_cover(from, L, k, lt2_movers_turn(pixel), receiver_object ? owner : 0u);
        if (open_near)
            open = 1.0 - lt2_movers_blocked(from, n, split ? lane : 0u, split ? 4u : 1u,
                split ? lt2_movers_quad_turn(pixel >> 1) : lt2_movers_turn(pixel), receiver_object ? owner : 0u);
        uint listed = receiver_object ? 0u : tile_count, step = split ? 4u : 1u;
        for (uint k_item = split ? lane : 0u; k_item < listed; k_item += step)
        {
            // (the record's centre and reach first: most of a tile's shapes are past most of its pixels)
            uint at = k_item * LT2_SHAPE_RECORD_ROWS;
            vec4 r0 = tile_shapes[at], r2 = tile_shapes[at + 2u];
            float away = length(r0.xyz - from);
            if (!(away < r0.w))
                continue;
            vec4 r3 = tile_shapes[at + 3u];
            if (r3.x == own_slot)
                continue;
            Lt2Shape shape = lt2_record_shape(r0, tile_shapes[at + 1u], r2, r3.x);
            // (its share of the hemisphere: past the shape's reach none, faded to it over its last fifth)
            float occluded = (1.0 - smoothstep(0.8 * shape.reach, shape.reach, away)) *
                (shape.box ? lt2_box_occlusion(shape.centre, shape.axes, shape.extents, from, n) :
                lt2_capsule_occlusion(shape.a, shape.b, shape.radius, from, n));
            if (occluded > 0.0)
            {
                // (the shape as a Lambertian sphere seen from the receiver: its disk's mean radiance at phase
                // angle alpha, 2/3 of its albedo times the light's E / pi at full phase, by the Lambert sphere's
                // phase function (sin a + (pi - a) cos a) / pi, here as the quadratic in c = cos a through its
                // ends and middle, 1/pi + c/2 + (1/2 - 1/pi) c^2 (within 0.008 of it); and the light from every
                // side)
                vec3 sun, around;
                lt2_record_light(r3, sun, around);
                float c = dot(sun_toward, (from - shape.centre) / max(away, 1.0e-6));
                float phase = max(0.31830989 + 0.5 * c + 0.18169011 * c * c, 0.0);
                bounce += occluded * LT2_BOUNCE_ALBEDO * ((2.0 / 3.0) * phase * sun + around);
                shares += occluded;
            }
        }
    }
    // (the quads' points and normals read: their slots take each thread's parts of the shapes' bounce)
    barrier();
    quad_point[thread] = vec4(bounce, shares);
    quad_normal[thread].x = open;
    barrier();
    if (split)
    {
        uint at = quad << 2;
        vec4 a0 = quad_point[at], a1 = quad_point[at + 1u], a2 = quad_point[at + 2u], a3 = quad_point[at + 3u];
        bounce = a0.rgb + a1.rgb + a2.rgb + a3.rgb;
        shares = a0.w + a1.w + a2.w + a3.w;
        // (each cast a quarter of the rays from every side: their mean)
        open = 0.25 * (quad_normal[at].x + quad_normal[at + 1u].x + quad_normal[at + 2u].x + quad_normal[at + 3u].x);
    }
    // (the bounce of the share the rays found blocked, divided among the shapes as their shares are)
    bounce = shares > 0.0 ? bounce * ((1.0 - open) / shares) : vec3(0.0);

    if (!inside)
        return;
    vec4 result = vec4(0.0, 0.0, 0.0, 1.0);
    // (a scene with no bake (no structure it takes: the menu's sky box), so none of its still light in the probes:
    // an object's light the BSP's default lighting, the game's light for an object with no lightmap under it; a
    // level's objects have the bake's, over the void too)
    if (own.default_ambient.w > 0.0 && kind != LT2_VIS_KIND_NONE && kind != LT2_VIS_KIND_STRUCTURE)
    {
        result.rgb = lt2_default_light(shaded);
        if (cards)
            result.rgb += LT2_FOLIAGE_TRANSMISSION * lt2_default_light(-shaded);
    }
    else if (has_light)
    {
        result.rgb = lt2_harmonics_light(harmonics, shaded);
        // (a leaf: the light from its far side its blade lets through, as much again as it reflects times
        // LT2_FOLIAGE_TRANSMISSION; the compose's albedo then stands for both)
        if (cards)
            result.rgb += LT2_FOLIAGE_TRANSMISSION * lt2_harmonics_light(harmonics, -shaded);
    }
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
    // (=14, 15, 16: at the structure, the shadow's parts in a, as the view shows it: the light from every side the
    // shapes leave (open), the dominant direction's (left), the dominant direction's share)
    if (pass.lane[LT2_LANE_MOVERS].z >= 14u && pass.lane[LT2_LANE_MOVERS].z <= 16u && kind == LT2_VIS_KIND_STRUCTURE)
        result.a = pass.lane[LT2_LANE_MOVERS].z == 14u ? open : pass.lane[LT2_LANE_MOVERS].z == 15u ? left : share;
#endif
    // (a model's pixel whose draw gave its material, which classic's v0 lights (lt2_final.comp's classic_still): rgb
    // R, its light over its lighting points' (lt2_movers_shapes.glsl), a as above. Its rays start on the ray-traced
    // scene's own triangle there (lt2_owner_ray_start), a skinned object's as posed. On the side of the model that
    // faces the sun its own body is in them (an arm's shadow on its torso), past its own surface about the start
    // (0.005 + 0.002 x the distance along the ray: the triangle the ray leaves and its neighbours, met again by the
    // ray's float error). On the side away from it its body is left out: v0's own term turns that side from the sun,
    // and the body would shade it again from inside. Between them, where the triangle's own face turns from the sun
    // while its smooth normals still face it (a low model's terminator: whole facets shadowed by their neighbours), the
    // two are blended over the face's cosine 0 to LT2_OWN_SHADOW_FADE. Where the vis has no triangle the start is off
    // the drawn point and the body is left out too. The weapon in hand: the player's lighting, 1)
    if (inside && kind != LT2_VIS_KIND_STRUCTURE && kind != LT2_VIS_KIND_NONE &&
        (lt2_fetch_uint(LT2_IMAGE_GUIDES, pixel).z & 0x8000u) != 0u)
    {
        // (both for a receiver facing as the pixel does: lt2_movers_shapes.glsl's R)
        float there = kind == LT2_VIS_KIND_FIRST_PERSON ? 0.0 : lt2_owner_light(int(own_slot), n);
        float ratio = 1.0, around = 1.0;
        if (there > 0.0)
        {
            vec3 toward = lt2_sun_count() > 0 ? normalize(lt2_sun(0).axis.xyz) : vec3(0.0, 0.0, 1.0);
            float distance = length(p - pass.camera[0].xyz);
            vec3 start;
            float facing;
            bool on = lt2_owner_ray_start(pixel, p, toward, start, facing);
            if (!on)
                start = p + (dot(n, toward) >= 0.0 ? n : -n) * (0.01 + 0.002 * distance);
            float own_share = on ? smoothstep(0.0, LT2_OWN_SHADOW_FADE, min(facing, dot(n, toward))) : 0.0;
            float suns = own_share < 1.0 ? lt2_owner_suns(p, start - p, n, LT2_LIGHT_MASK_SUN, owner, 0u, 0.0) : 0.0;
            if (own_share > 0.0)
                suns = mix(suns, lt2_owner_suns(p, start - p, n, LT2_LIGHT_MASK_SUN, 0u, owner, 0.005 + 0.002 * distance),
                    own_share);
            // (the still light at the pixel from the probes outside the object's own body (its shapes in the tile),
            // as far as they can tell it: where the body holds the probes about the pixel, the light at the lighting
            // points, classic's level; lt2_movers_shapes.glsl's R)
            lt2_probes_body_count = 0;
            lt2_probes_body_all = lt2_probes_body_kept = 0.0;
            for (uint k_item = 0u; k_item < tile_count && lt2_probes_body_count < LT2_PROBES_BODIES; k_item++)
            {
                uint at = k_item * LT2_SHAPE_RECORD_ROWS;
                if (tile_shapes[at + 3u].x != own_slot)
                    continue;
                Lt2Shape shape = lt2_record_shape(tile_shapes[at], tile_shapes[at + 1u], tile_shapes[at + 2u],
                    own_slot);
                int b = lt2_probes_body_count++;
                lt2_probes_body_centre[b] = shape.box ? shape.centre : shape.a;
                lt2_probes_body_axes[b] = shape.box ? shape.axes : mat3(shape.b, vec3(0.0), vec3(0.0));
                lt2_probes_body_extents[b] = shape.box ? shape.extents : vec3(-1.0, shape.radius, 0.0);
            }
            float probed = lt2_owner_still_at(lt2_owner_still(p, n), n);
            float told = lt2_probes_body_count == 0 ? 1.0 :
                lt2_probes_body_all > 0.0 ? clamp(lt2_probes_body_kept / lt2_probes_body_all, 0.0, 1.0) : 0.0;
            lt2_probes_body_count = 0;
            float here = mix(lt2_owner_still_light(int(own_slot), n), probed, told) + suns;
            for (uint k_item = 0u; k_item < tile_count && lt2_probes_body_count < LT2_PROBES_BODIES; k_item++)
            {
                uint at = k_item * LT2_SHAPE_RECORD_ROWS;
                if (tile_shapes[at + 3u].x != own_slot)
                    continue;
                Lt2Shape shape = lt2_record_shape(tile_shapes[at], tile_shapes[at + 1u], tile_shapes[at + 2u],
                    own_slot);
                int b = lt2_probes_body_count++;
                lt2_probes_body_centre[b] = shape.box ? shape.centre : shape.a;
                lt2_probes_body_axes[b] = shape.box ? shape.axes : mat3(shape.b, vec3(0.0), vec3(0.0));
                lt2_probes_body_extents[b] = shape.box ? shape.extents : vec3(-1.0, shape.radius, 0.0);
            }
            lt2_probes_body_count = 0;
            ratio = lt2_owner_light_ratio(here, there);
            // (the light from every side alone, the still light's at both ends: what v0's ambient and light from
            // below stand for, which the suns' shadows do not touch)
            around = lt2_owner_light_ratio(mix(lt2_owner_still_light(int(own_slot), n), probed, told),
                lt2_owner_still_light(int(own_slot), n));
        }
        result.rgb = vec3(ratio, ratio, around);
    }
    imageStore(lt2_float_out[LT2_IMAGE_MOVERS], pixel, result);
}
