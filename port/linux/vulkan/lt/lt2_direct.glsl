// LT2_DIRECT.GLSL
//
// lt2, lane F (xgpu_vulkan_lt2.h, docs/lt2.md): the direct image's shared parts, for lt/lt2_tiles.comp,
// lt/lt2_direct_sun.comp and lt/lt2_direct.comp. Included after lt2_common.glsl and lt2_lights.glsl.
//
// The direct image (LT2_IMAGE_DIRECT, RGBA16F): rgb the suns' and the lightmap's live fixtures' direct light as E / pi
// at the shaded normal (the changing lights' apart, in Halo's gamma: LT2_IMAGE_DIRECT_CHANGING, below) (the old pass's units: lt/e1.frag's sun_real and light_sample), shadowed by everything; a the suns'
// visibility. Deterministic: no history, no reservoirs, a still pixel's rays the same every frame.
//
// The frame: lt2_tiles.comp, a work group a 16 x 16 tile, finds the tile's surface points' box, gathers the changing
// lights that reach it (each pixel's BSP cluster's list, lt2_lights_at, the distinct lists merged and the lights
// culled against the box), orders them by their light at the box and keeps at most LT2_TILE_MOST; then it writes
// the tile itself where there is nothing to trace (no surface, no sun and no light, the HALO_LT2_VIEW=lights view)
// or puts it in one of two lists the GPU counts: the suns' alone (lt2_direct_sun.comp) or the lights' and the suns'
// (lt2_direct.comp), each launched by an indirect dispatch, a work group a tile.

#ifndef LT2_DIRECT_GLSL
#define LT2_DIRECT_GLSL

// (lane B's: the vis's triangle, its corners and vertex normals: the shadow terminator's smooth origin)
#include "lt2_vis.glsl"
// (lane C's: the suns the bake found hidden, lt2_still_suns_unseen)
#include "lt2_still.glsl"

// a loop kept rolled ([[dont_unroll]]) where the includer enables GL_EXT_control_flow_attributes and says so with
// LT2_ROLLED: lane F's kernels in their RADV form alone (LT_RQ_PROCEED_FIRST), where the rolled loops cut AMD's
// registers (strix1's direct 208 to 192 VGPRs, 4 to 5 waves); NVIDIA's plain form is faster unrolled (the 4090's
// direct 0.548 ms unrolled, 0.646 rolled). A plain loop elsewhere
#ifdef LT2_ROLLED
#define LT2_DONT_UNROLL [[dont_unroll]]
#else
#define LT2_DONT_UNROLL
#endif

// ---------- the leaves (lane G's foliage: XGPU_WORLD_AO_INPUT_CARDS, the inputs' word y)
//
// A leaf card lit from behind lets a share of the light through to the side the eye sees, as lane G's movers let the
// still light through (lt/lt2_movers_main.glsl's LT2_FOLIAGE_TRANSMISSION, the same share: one constant both lanes
// must keep alike until it is in lt2_common.glsl).
#ifndef LT2_INPUT_CARDS
#define LT2_INPUT_CARDS 0x800u
#endif
#ifndef LT2_FOLIAGE_TRANSMISSION
#define LT2_FOLIAGE_TRANSMISSION 0.7
#endif

// ---------- the layout (xgpu_vulkan_lt2_direct.c's, which must agree)

#define LT2_TILE 16
// the lights a tile keeps (its record's room: the heat map's count; the pixels read their own cells' lists)
#define LT2_TILE_MOST 63u
#define LT2_TILE_WORDS 64u
// the heat map's scale (its yellow)
#define LT2_DIRECT_CAP 6
// a changing light's ray at a pixel: none below LOW of the pixel's strongest light's unshadowed light, its own ray
// wholly from HIGH, a smooth blend between (lt2_direct.comp); at most this many rays a pixel
#define LT2_DIRECT_TRACE_LOW 0.1
#define LT2_DIRECT_TRACE_HIGH 0.3
#define LT2_DIRECT_TRACED_MOST 8
// a tile's candidates before they are merged and culled; the distinct cluster lists a tile merges
#define LT2_TILE_CANDIDATES 256u
#define LT2_TILE_RANGES 16u
// the buffer (LT2_BUFFER_OWN_DIRECT): words 0-2 the suns' list's dispatch (VkDispatchIndirectCommand), 4-6 the
// lights' list's; own.lists.x the suns' list's first word, y the lights', z the tiles' records' (the heat map's)
#define LT2_DIRECT_SUN_DISPATCH 0u
#define LT2_DIRECT_LIGHT_DISPATCH 4u

// the kernels' own (xgpu_vulkan_lt2_direct.c's struct lt2_direct_own), which each kernel declares before it includes
// lt2_common.glsl: #define LT2_OWN uvec4 tiles; uvec4 lists; (tiles x, y the tiles across and down)

// a wide sun's rays a pixel: its disk drawn by a fixed pattern over a 4 x 4 block of pixels (16 x this many points
// of the disk between them, the same every frame); a sun narrower than LT2_SUN_SHARP_COS's half angle is one ray to
// its middle
#define LT2_SUN_FILL_RAYS 2
#define LT2_SUN_SHARP_COS 0.99939083
// a row wider than this (its angular diameter, radians) is the sky's dome (the bounce's: lt/e1.frag's DOME_DIAMETER)
#define LT2_SUN_DOME_DIAMETER 3.2

// (lt/e1.frag's masks: the direct light's shadow rays meet the structure, the objects and the viewer's body; the suns'
// leave out the objects that cast no shadow; the first-person weapon and hands alone)
#define LT2_MASK_SHADOW 0x1Bu
#define LT2_MASK_SUN 0x0Bu
#define LT2_MASK_FIRST_PERSON 0x04u
// (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_PLAYER: the viewer's own body in first person, which the raster does not
// draw. Its shadow falls on the world, but the first-person weapon's rays leave it out: they start at the eye, which
// is inside its head, so every one of them would meet it from within and the weapon would never see a light)
#define LT2_MASK_PLAYER 0x08u
// (an instance a ray leaves out: none; the structure's is 0, which no ray leaves out)
#define LT2_SKIP_NONE 0u

// ---------- lane D's interface (lt2_lights.glsl): lt2_light_row, _record, _more, _centre, _point, _unshadowed,
// lt2_sun_direction and its helpers (lt2_range_window, lt2_cone_ramp) are the one source of the lights' falloff, cones,
// gels and owners; the concentric map is lt2_common.glsl's

// ---------- small helpers (lt/e1.frag's, copied: the old pass's GLSL is not edited)

float lt2_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// two unit vectors across a unit vector (Duff et al.)
void lt2_across(vec3 d, out vec3 a, out vec3 b)
{
    float s = d.z >= 0.0 ? 1.0 : -1.0, k = -1.0 / (s + d.z), c = d.x * d.y * k;
    a = vec3(1.0 + s * d.x * d.x * k, s * c, -s * d.x);
    b = vec3(c, s + d.y * d.y * k, -d.y);
}

// the angle a pixel spans at the view's middle, and a pixel's footprint at p (the shadow rays' cone)
float lt2_pixel_wide(vec3 p)
{
    float angle = 2.0 * length(pass.camera[2].xyz) /
        (length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)) *
        max(float(pass.corners.z - pass.corners.x), 1.0));
    return angle * length(p - pass.camera[0].xyz);
}

// the least distance a ray's start is moved off its surface, in float steps of its largest coordinate
// (lt2_offset_ray)
#define LT2_OFFSET_STEPS 32.0

// a point of a surface moved off it along n by its position's floating-point error (Waechter and Binder, Ray Tracing
// Gems chapter 6; lt/e1.frag's offset_ray), and by at least LT2_OFFSET_STEPS of the step of the largest coordinate
// (the point's or the eye's). Waechter's offset is each coordinate's own error, right for a point a ray's hit made
// from that coordinate; a receiver's point is the eye's plus its ray times the depth, on a triangle whose corners are
// as far from the origin as the eye, so its error off the surface is the largest coordinate's, in every axis. On
// ground near z = 0 far from the origin (Blood Gulch's floor at z 0 to 1, x and y about 100) the offset along the
// normal was z's own 256 steps (about 1.5e-5 at z 0.9, half that under 0.5), no more than the point's error (about
// 1e-5): the sun's ray met its own triangle at t 0, and parts of the ground bounded by the triangles' edges and by
// where z crosses a power of two were black in the sun (the 2026-12-05 play-test's shadows with no caster)
vec3 lt2_offset_ray(vec3 p, vec3 n)
{
    const float origin = 1.0 / 32.0, float_scale = 1.0 / 65536.0, int_scale = 256.0;
    ivec3 of_i = ivec3(int_scale * n);
    vec3 p_i = intBitsToFloat(floatBitsToInt(p) + ivec3(mix(vec3(of_i), vec3(-of_i), lessThan(p, vec3(0.0)))));
    vec3 moved = vec3(abs(p.x) < origin ? p.x + float_scale * n.x : p_i.x,
        abs(p.y) < origin ? p.y + float_scale * n.y : p_i.y, abs(p.z) < origin ? p.z + float_scale * n.z : p_i.z);
    vec3 at = abs(p), eye = abs(pass.camera[0].xyz);
    float largest = max(max(max(at.x, at.y), at.z), max(max(eye.x, eye.y), eye.z));
    float least = LT2_OFFSET_STEPS * 1.1920929e-7 * largest, along = dot(moved - p, n);
    return along >= least ? moved : moved + n * (least - along);
}

// ---------- the shadow rays' walk (lt/e1.frag's visible_through, the alpha tests and the transparent surfaces'
// tint as it has them)

#define LT2_MATERIAL_TRANSPARENT 4u
#define LT2_TRANSMISSION_ALPHA 2u
// (a shape's: a breakable pane's flying shard, Halo's sprite of it its map: clear where its alpha is at most the
// cutoff, else the colour alone; world_rt.h's WORLD_RT_TRANSMISSION_SHAPE)
#define LT2_TRANSMISSION_SHAPE 3u
#define LT2_TRANSMISSION_MODE_SHIFT 24
#define LT2_TRANSMISSION_SCALE 127.0

// (the RADV form's, AMD's: the footprint as two dot products a diameter, fewer values live in the walk; the plain
// form's, NVIDIA's, as it was, faster there)
#ifdef LT_RQ_PROCEED_FIRST
void lt2_cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 du1, vec2 du2, out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    // (a diameter's vector v = wide (a - d (a . plane) / facing), a across d, laid onto the plane; its coordinates
    // wy = (v x e2) . plane / area = v . (e2 x plane) / area, wz = (e1 x v) . plane / area = v . (plane x e1) / area:
    // the same sums as two dot products a diameter, so only these few values are live inside the ray's walk)
    vec3 k2 = cross(e2, plane) * (wide / area), k1 = cross(plane, e1) * (wide / area), toward = plane / facing;
    float s2 = dot(d, k2), s1 = dot(d, k1);
    vec3 a0, a1;
    lt2_across(d, a0, a1);
    float p0 = dot(a0, toward), p1 = dot(a1, toward);
    dx = (dot(a0, k2) - s2 * p0) * du1 + (dot(a0, k1) - s1 * p0) * du2;
    dy = (dot(a1, k2) - s2 * p1) * du1 + (dot(a1, k1) - s1 * p1) * du2;
}
#else
void lt2_cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 du1, vec2 du2, out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    vec3 a0, a1;
    lt2_across(d, a0, a1);
    vec3 v0 = a0 * wide;
    v0 -= d * (dot(v0, plane) / facing);
    dx = (dot(cross(v0, e2), plane) / area) * du1 + (dot(cross(e1, v0), plane) / area) * du2;
    vec3 v1 = a1 * wide;
    v1 -= d * (dot(v1, plane) / facing);
    dy = (dot(cross(v1, e2), plane) / area) * du1 + (dot(cross(e1, v1), plane) / area) * du2;
}
#endif

uint lt2_candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

// the hit table's floats from word at
vec2 lt2_hit_vec2(uint at)
{
    return vec2(uintBitsToFloat(table.words[at]), uintBitsToFloat(table.words[at + 1u]));
}

vec3 lt2_hit_vec3(uint at)
{
    return vec3(uintBitsToFloat(table.words[at]), uintBitsToFloat(table.words[at + 1u]),
        uintBitsToFloat(table.words[at + 2u]));
}

#ifdef LT_RQ_PROCEED_FIRST
vec4 lt2_candidate_texel(rayQueryEXT q, vec3 d, float wide, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    // (the triangle's two edges in the world: the object's 3 x 3 part on its object-space edges, the translation
    // cancelling, so fewer values are live inside the walk: AMD's registers)
    uint i0 = table.words[corners], i1 = table.words[corners + 1u], i2 = table.words[corners + 2u];
    vec2 uv0 = lt2_hit_vec2(attributes + i0 * 6u);
    vec2 du1 = lt2_hit_vec2(attributes + i1 * 6u) - uv0, du2 = lt2_hit_vec2(attributes + i2 * 6u) - uv0;
    vec3 p0 = lt2_hit_vec3(positions + i0 * 3u);
    mat3 to_world = mat3(rayQueryGetIntersectionObjectToWorldEXT(q, false));
    vec3 e1 = to_world * (lt2_hit_vec3(positions + i1 * 3u) - p0);
    vec3 e2 = to_world * (lt2_hit_vec3(positions + i2 * 3u) - p0);
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv0 + du1 * b.x + du2 * b.y) * scale;
    vec2 dx, dy;
    lt2_cone_footprint(d, wide, e1, e2, du1, du2, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}
#else
vec4 lt2_candidate_texel(rayQueryEXT q, vec3 d, float wide, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    uint i0 = table.words[corners], i1 = table.words[corners + 1u], i2 = table.words[corners + 2u];
    vec2 uv0 = lt2_hit_vec2(attributes + i0 * 6u);
    vec2 du1 = lt2_hit_vec2(attributes + i1 * 6u) - uv0, du2 = lt2_hit_vec2(attributes + i2 * 6u) - uv0;
    vec3 p0 = lt2_hit_vec3(positions + i0 * 3u);
    mat3 to_world = mat3(rayQueryGetIntersectionObjectToWorldEXT(q, false));
    vec3 e1 = to_world * (lt2_hit_vec3(positions + i1 * 3u) - p0);
    vec3 e2 = to_world * (lt2_hit_vec3(positions + i2 * 3u) - p0);
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv0 + du1 * b.x + du2 * b.y) * scale;
    vec2 dx, dy;
    lt2_cone_footprint(d, wide, e1, e2, du1, du2, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}
#endif

// a candidate taken (it blocks: opaque, or alpha-tested and its alpha passes), or not, and then the light it lets
// through (a transparent one's tint, linear; 1 an alpha-tested one's cut-out). Every walk here is a light's
// visibility, so an alpha-tested map is read at its finest level where the ray meets it, not at the pixel's footprint
// there: a ray has no footprint, and a map's coarse levels may have lost its holes (lt/lt2_bake.glsl's
// lt2_bake_candidate: the Covenant's alpha grate, solid from its 8x8 level down). A transparent one's tint at the
// footprint: a mean
bool lt2_candidate_taken(rayQueryEXT q, vec3 d, float wide, out vec3 through)
{
    through = vec3(1.0);
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = lt2_candidate_material(q);
    bool transparent = (table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) != 0u;
    vec4 texel = !transparent ? lt2_candidate_texel(q, d, 0.0, at) :
        table.words[at + 4u] != 0u ? lt2_candidate_texel(q, d, wide, at) : vec4(1.0);
    if (!transparent)
        return texel.a > uintBitsToFloat(table.words[at + 3u]);
    uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
    if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
        return false;
    vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) :
        texel.rgb);
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

// the light the segment from origin along the unit d for t_max lets through: 0 where something blocks it, else the
// product of the transparent surfaces' tints. skip: up to three instances (their custom index) that do not block it
// (the light's owner and carrier; 0 none: the structure is never left out). One scene, its
// opaque triangles opaque (xgpu_vulkan_rt.c: no candidates' twin): the walk keeps the hardware's opaque path, the
// left-out instances' alpha-tested and transparent candidates passed over; it is exact where it ends on nothing or on
// a surface taken. Only where the surface it ended on is a left-out instance's (an opaque triangle the hardware took
// unseen; any one ends it, so another may lie before it) is it walked again with every triangle a candidate
// (gl_RayFlagsNoOpaqueEXT), the left-out instances' passed over (lt/e1.frag's visible_through). The first surface
// taken ends a walk
// whether a ray passes a candidate: its owner among skip (custom indices, 0 none), or its instance the emitter's:
// its id plus one (an object's glow's own glowing instance, lt2_lights.glsl's LT2_LIGHT_FLAG_INSTANCES), or with
// LT2_EMITTER_OBJECT any instance made for that object (the rest its index plus one, as a light's carrier: the
// scene record's SCENE_INSTANCE_OBJECT, a held weapon's its own, not its holder's); 0 none
#define LT2_EMITTER_OBJECT 0x80000000u
bool lt2_passed(uint custom, uint instance, uvec3 skip, uint emitter)
{
    if (custom != 0u && any(equal(uvec3(custom), skip)))
        return true;
    if ((emitter & LT2_EMITTER_OBJECT) == 0u)
        return instance + 1u == emitter;
    uint object = table.words[lt2_vis_instance_at(instance) + SCENE_INSTANCE_OBJECT];
    return object != 0xffffffffu && (object & 0xFFFFu) + 1u == (emitter & ~LT2_EMITTER_OBJECT);
}

vec3 lt2_through(vec3 origin, vec3 d, float t_max, uint mask, uvec3 skip, uint emitter)
{
    vec3 through = vec3(1.0);
    if (!(t_max > 0.0))
        return through;
    bool skips = any(notEqual(skip, uvec3(0u))) || emitter != 0u;
    float wide = lt2_pixel_wide(origin);
    rayQueryEXT q;
    for (uint walk = 0u; walk < 2u; walk++)
    {
        through = vec3(1.0);
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT |
            (walk == 1u ? gl_RayFlagsNoOpaqueEXT : 0u), mask, origin, 0.0, d, t_max))
        {
            if (lt2_passed(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false)),
                uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), skip, emitter))
                continue;
            vec3 let_through;
            if (lt2_candidate_taken(q, d, wide, let_through))
                rayQueryConfirmIntersectionEXT(q);
            else
                through *= let_through;
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            return through;
        if (walk == 1u || !skips || !lt2_passed(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)),
            uint(rayQueryGetIntersectionInstanceIdEXT(q, true)), skip, emitter))
            return vec3(0.0);
    }
    return vec3(0.0);
}

vec3 lt2_through(vec3 origin, vec3 d, float t_max, uint mask, uvec3 skip)
{
    return lt2_through(origin, d, t_max, mask, skip, 0u);
}

// whether the first-person weapon and hands leave the segment from their point start toward end clear (their own
// instances, as drawn in the world: they shadow themselves)
bool lt2_weapon_clear(vec3 start, vec3 end)
{
    vec3 to = end - start;
    float length_to = length(to);
    if (!(length_to > 0.0))
        return true;
    vec3 along = to / length_to;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, LT2_MASK_FIRST_PERSON, start,
        0.0, along, length_to))
    {
        vec3 let_through;
        if (lt2_candidate_taken(q, along, 0.0, let_through))
            rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// ---------- the pixel's receiver: where its shadow rays start

struct Lt2Receiver
{
    vec3 p, n, shaded;
    uint owner;
    // the scene's instance its triangle is of (the vis's: its id as a ray query names it); 0xffffffff not known
    uint instance;
    // the first-person weapon's pixel: its rays toward a light start at the eye (the world shadows it where it
    // shadows the eye; a wall the gun clips into does not darken it), and the weapon and hands shadow it from its own
    // point (lt/e1.frag's from_eye, weapon_here)
    bool weapon;
    // a leaf card's pixel (the pre-pass's inputs' XGPU_WORLD_AO_INPUT_CARDS): its far side's sun let through
    bool card;
    // the shadow terminator's lift (lt2_receiver_smooth): the point on the smooth surface less the point, and the
    // vis's triangle's own normal on the side the eye sees; a ray that leaves below that triangle's plane starts
    // lifted (lt2_receiver_lift). Zero where there is none
    vec3 lift, face;
#ifndef LT_RQ_PROCEED_FIRST
    // (kept, the plain form's: NVIDIA's; the RADV form makes them where used, fewer registers across the walks)
    vec3 origin, weapon_start;
#endif
};

// where its rays start (the eye at the weapon's pixels, else its point off its surface by its position's error; a ray
// toward d lifted as lt2_receiver_lift says) and where the weapon's own walk starts: made where a ray needs them, not
// kept (AMD's registers across the walks)
vec3 lt2_receiver_facing(Lt2Receiver r)
{
    return dot(r.n, pass.camera[0].xyz - r.p) < 0.0 ? -r.n : r.n;
}

// the lift of a ray along d (lt2_receiver_smooth's): all of it where the ray leaves below the plane of the receiver's
// own triangle, none where it leaves above it. Hanika's lift is for the first: a facet's ray below its own plane meets
// the facet and the ring about it at once, which the smooth surface the shading draws would not. A ray above its own
// plane meets no part of a convex ring (the facet's plane bounds it), so what it meets is real: a facet of the mesh
// that rises above the plane, as the flat mesh is (and as the level's lightmap shades it). Lifted, such a ray started
// 0.2 to 0.3 m above the facets that block it, and cleared them: a30's big rock's top facets were lit in
// a hard-edged, speckled triangle at a grazing sun (cosine 0.05 to 0.13) where the facets beside them block it
vec3 lt2_receiver_lift(Lt2Receiver r, vec3 d)
{
    return dot(r.face, d) < 0.0 ? r.lift : vec3(0.0);
}

vec3 lt2_receiver_origin(Lt2Receiver r, vec3 d)
{
#ifdef LT_RQ_PROCEED_FIRST
    return r.weapon ? pass.camera[0].xyz : lt2_offset_ray(r.p, lt2_receiver_facing(r)) + lt2_receiver_lift(r, d);
#else
    return r.origin + lt2_receiver_lift(r, d);
#endif
}

// the start of the rays toward a point (target): lifted where the ray from the lifted start leaves below the
// triangle's plane (so that the ray's direction from the start it is given says the same, lt2_receiver_origin)
vec3 lt2_receiver_origin_toward(Lt2Receiver r, vec3 target)
{
    vec3 lifted = lt2_receiver_origin(r, -r.face);
    return dot(r.face, target - lifted) < 0.0 ? lifted : lt2_receiver_origin(r, r.face);
}

vec3 lt2_receiver_weapon_start(Lt2Receiver r)
{
#ifdef LT_RQ_PROCEED_FIRST
    return r.p + lt2_receiver_facing(r) * (0.004 + 1.5 * lt2_pixel_wide(r.p));
#else
    return r.weapon_start;
#endif
}

void lt2_receiver_origins(inout Lt2Receiver r)
{
    r.weapon = lt2_first_person(r.owner);
    r.lift = r.face = vec3(0.0);
#ifndef LT_RQ_PROCEED_FIRST
    vec3 facing = dot(r.n, pass.camera[0].xyz - r.p) < 0.0 ? -r.n : r.n;
    r.origin = r.weapon ? pass.camera[0].xyz : lt2_offset_ray(r.p, facing);
    r.weapon_start = r.p + facing * (0.004 + 1.5 * lt2_pixel_wide(r.p));
#endif
}

// the instances a receiver's rays toward a light meet: mask, without the viewer's own body at the first-person weapon's
// pixels (LT2_MASK_PLAYER)
uint lt2_receiver_mask(Lt2Receiver r, uint mask)
{
    return r.weapon ? mask & ~LT2_MASK_PLAYER : mask;
}

// (its point on its own triangle at any lighting scale: the scaled inputs' distance is its own ray's to the vis's
// triangle's plane, lt2_scale_snap.comp)
bool lt2_receiver(ivec2 pixel, out Lt2Receiver r)
{
    bool present = lt2_surface(pixel, r.p, r.n, r.shaded, r.owner);
    r.instance = present ? lt2_vis_read(pixel).instance : 0xffffffffu;
    r.card = (lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel).y & LT2_INPUT_CARDS) != 0u;
    lt2_receiver_origins(r);
    return present;
}

// the same at the output's resolution (the lighting scale's: the frame lane's full slots, the output's corners
// given; lt2_direct_sun_full.comp's)
bool lt2_receiver_full(ivec2 pixel, ivec4 corners, out Lt2Receiver r)
{
    uvec4 words = lt2_fetch_uint(LT2_IMAGE_FULL_INPUTS, pixel);
    r.n = lt2_unfold(unpackSnorm2x16(words.x));
    r.shaded = lt2_unfold(unpackSnorm2x16(lt2_fetch_uint(LT2_IMAGE_FULL_GUIDES, pixel).x));
    if (dot(r.shaded, r.shaded) < 0.5 || dot(r.shaded, r.n) < 0.0)
        r.shaded = r.n;
    r.owner = words.w;
    r.instance = 0xffffffffu;
    r.card = (words.y & LT2_INPUT_CARDS) != 0u;
    vec2 low = vec2(corners.xy), size = vec2(corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = lt2_first_person(r.owner) && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    r.p = pass.camera[0].xyz + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen,
        t)) * uintBitsToFloat(words.z);
    lt2_receiver_origins(r);
    return (words.y & LT2_INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, corners.xy)) &&
        all(lessThan(pixel, corners.zw));
}

// (the RADV form's, AMD's: one walk a call, its steps a rolled loop; the plain form's, NVIDIA's: the walks apart, as
// they were, faster there)
#ifdef LT_RQ_PROCEED_FIRST
// the light one ray from the receiver's origin along the unit d for t_max lets through (lt2_through's two walks), and
// at the weapon's pixels whether the weapon and hands leave the segment from its own point to weapon_end clear
// (lt2_weapon_clear's): the three walks one ray query's, in one loop kept rolled, so a kernel inlines the walk and
// its candidates' alpha test once a call, not once a walk (each copy the texel's footprint and its sampling: the
// registers a kernel is given are its largest region's, and AMD's occupancy falls with them). The same rays, the same
// results as the functions it stands for
vec3 lt2_receiver_ray(Lt2Receiver r, vec3 d, float t_max, uint mask, uvec3 skip, uint emitter, vec3 weapon_end)
{
    vec3 through = vec3(1.0);
    if (!(t_max > 0.0))
        return through;
    bool skips = any(notEqual(skip, uvec3(0u))) || emitter != 0u;
    rayQueryEXT q;
    // (walk 0 the opaque walk, 1 every triangle a candidate (a left-out instance's opaque surface ended walk 0), 2 the
    // weapon's own)
    uint walk = 0u;
    LT2_DONT_UNROLL for (uint step = 0u; step < 3u; step++)
    {
        bool own = walk == 2u;
        vec3 origin = own ? lt2_receiver_weapon_start(r) : lt2_receiver_origin(r, d), along = d;
        float reach = t_max;
        if (own)
        {
            vec3 to = weapon_end - origin;
            reach = length(to);
            if (!(reach > 0.0))
                return through;
            along = to / reach;
        }
        float wide = own ? 0.0 : lt2_pixel_wide(origin);
        vec3 walked = vec3(1.0);
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT |
            (walk == 1u ? gl_RayFlagsNoOpaqueEXT : 0u), own ? LT2_MASK_FIRST_PERSON : mask, origin, 0.0, along, reach))
        {
            if (!own && lt2_passed(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false)),
                uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), skip, emitter))
                continue;
            vec3 let_through;
            if (lt2_candidate_taken(q, along, wide, let_through))
                rayQueryConfirmIntersectionEXT(q);
            else if (!own)
                walked *= let_through;
        }
        bool clear = rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
        if (own)
            return clear ? through : vec3(0.0);
        if (clear)
        {
            through = walked;
            if (!r.weapon || !any(greaterThan(through, vec3(0.0))))
                return through;
            walk = 2u;
            continue;
        }
        if (walk == 1u || !skips || !lt2_passed(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)),
            uint(rayQueryGetIntersectionInstanceIdEXT(q, true)), skip, emitter))
            return vec3(0.0);
        walk = 1u;
    }
    return vec3(0.0);
}

// the light through toward a point (target), from the receiver's origin; short ends the segment that far before the
// target (an emitter's own body)
vec3 lt2_receiver_through(Lt2Receiver r, vec3 target, float short_by, uint mask, uvec3 skip, uint emitter)
{
    vec3 ray = target - lt2_receiver_origin_toward(r, target);
    float length_to = length(ray);
    if (!(length_to > short_by))
        return vec3(1.0);
    return lt2_receiver_ray(r, ray / length_to, length_to - short_by, mask, skip, emitter, target);
}

// along a sun's direction d, as far as its reach (lt2_sun_reach)
vec3 lt2_receiver_through_sun(Lt2Receiver r, vec3 d, float reach)
{
    return lt2_receiver_ray(r, d, reach, lt2_receiver_mask(r, LT2_MASK_SUN), uvec3(LT2_SKIP_NONE), 0u,
        lt2_receiver_weapon_start(r) + d * reach);
}
#else
// the light through toward a point (target) or along a direction (sun: d, as far as its reach), from the
// receiver's origin; short ends the segment that far before the target (an emitter's own body)
vec3 lt2_receiver_through(Lt2Receiver r, vec3 target, float short_by, uint mask, uvec3 skip, uint emitter)
{
    vec3 origin = lt2_receiver_origin_toward(r, target), ray = target - origin;
    float length_to = length(ray);
    if (!(length_to > short_by))
        return vec3(1.0);
    vec3 d = ray / length_to;
    vec3 through = lt2_through(origin, d, length_to - short_by, mask, skip, emitter);
    if (r.weapon && any(greaterThan(through, vec3(0.0))) && !lt2_weapon_clear(r.weapon_start, target))
        through = vec3(0.0);
    return through;
}

vec3 lt2_receiver_through_sun(Lt2Receiver r, vec3 d, float reach)
{
    vec3 through = lt2_through(lt2_receiver_origin(r, d), d, reach, lt2_receiver_mask(r, LT2_MASK_SUN),
        uvec3(LT2_SKIP_NONE));
    if (r.weapon && any(greaterThan(through, vec3(0.0))) &&
        !lt2_weapon_clear(r.weapon_start, r.weapon_start + d * reach))
        through = vec3(0.0);
    return through;
}
#endif

// ---------- the shadow terminator: the rays' start on the smooth surface (Hanika, "Hacking the Shadow Terminator",
// Ray Tracing Gems II, chapter 4)
//
// A surface shaded by its interpolated vertex normals is lit as if it were smooth, but the rays toward a light leave
// its flat facets: at a low sun on gently curved terrain a ray from one facet clips the next facets of the same
// surface, and the light falls in bands that follow the facets (b30's grass slopes and its beach in the evening sun;
// at the output's resolution the jitter moved the points across them, so they flickered). The start is moved to the
// smooth surface the vertex normals describe: at the point p, each corner's tangent plane (its position, its vertex
// normal) gives p projected onto it, and those three, by p's barycentrics, are the curved surface's point above p.
// Never inward (only where it lies outside the facet), zero where the corners' normals are the face's (flat ground:
// no offset, contact shadows stay attached), as much as the curvature where the facets would shadow themselves. Only
// the rays that leave below the facet's own plane start there (lt2_receiver_lift): the others meet no part of the
// facet's own surface, and what they meet shades the point.

// the receiver's lift onto the smooth surface of the vis's triangle (the lighting texel's, texel), and that triangle's
// normal on the side the eye sees; none where the vis has no triangle, the point is not on it (another triangle's, at
// the output's resolution), or the smooth surface is not above it. Not at the weapon's pixels (their rays start at the
// eye)
void lt2_receiver_smooth(ivec2 texel, inout Lt2Receiver r)
{
    if (r.weapon)
        return;
    Lt2Vis v = lt2_vis_read(texel);
    uvec3 index;
    uint attributes, positions, skinned;
    if (!lt2_vis_corners(v, index, attributes, positions, skinned))
        return;
    mat4x3 to_world = lt2_vis_to_world(v.instance);
    vec3 c0 = to_world * vec4(lt2_vis_position(skinned, positions, index.x), 1.0);
    vec3 c1 = to_world * vec4(lt2_vis_position(skinned, positions, index.y), 1.0);
    vec3 c2 = to_world * vec4(lt2_vis_position(skinned, positions, index.z), 1.0);
    vec3 vn0 = normalize(mat3(to_world) * hit_skinned_normal(skinned, attributes, index.x));
    vec3 vn1 = normalize(mat3(to_world) * hit_skinned_normal(skinned, attributes, index.y));
    vec3 vn2 = normalize(mat3(to_world) * hit_skinned_normal(skinned, attributes, index.z));
    vec3 e1 = c1 - c0, e2 = c2 - c0, w = r.p - c0, face = cross(e1, e2);
    float area = dot(face, face);
    if (!(area > 1.0e-12))
        return;
    vec3 out_ = dot(face, pass.camera[0].xyz - r.p) < 0.0 ? -face : face;
    out_ *= inversesqrt(area);
    // (the point on this triangle: near its plane, its barycentrics within it)
    float distance = length(r.p - pass.camera[0].xyz);
    if (abs(dot(w, out_)) > 0.002 * distance + 0.005)
        return;
    float d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), dw1 = dot(w, e1), dw2 = dot(w, e2);
    float denominator = d11 * d22 - d12 * d12;
    if (!(abs(denominator) > 0.0))
        return;
    float b1 = (d22 * dw1 - d12 * dw2) / denominator, b2 = (d11 * dw2 - d12 * dw1) / denominator;
    vec3 b = vec3(1.0 - b1 - b2, b1, b2);
    if (any(lessThan(b, vec3(-0.01))) || any(greaterThan(b, vec3(1.01))))
        return;
    b = clamp(b, 0.0, 1.0);
    vec3 n0 = dot(vn0, out_) < 0.0 ? -vn0 : vn0;
    vec3 n1 = dot(vn1, out_) < 0.0 ? -vn1 : vn1;
    vec3 n2 = dot(vn2, out_) < 0.0 ? -vn2 : vn2;
    vec3 smooth_ = b.x * (r.p - min(dot(r.p - c0, n0), 0.0) * n0)
        + b.y * (r.p - min(dot(r.p - c1, n1), 0.0) * n1)
        + b.z * (r.p - min(dot(r.p - c2, n2), 0.0) * n2);
    // (only outward: the curved surface's point above the facet)
    if (dot(smooth_ - r.p, out_) > 0.0 && !any(isnan(smooth_)))
    {
        r.lift = smooth_ - r.p;
        r.face = out_;
    }
}

// ---------- the suns

// a pixel's point of the fixed pattern a wide sun's disk is drawn with: its place in a 4 x 4 block (an ordered
// dither's, so neighbours take points far apart) and its k-th ray give the point's index among the block's
// 16 x LT2_SUN_FILL_RAYS, a Hammersley set over the square (stratified as a whole, the same every frame)
vec2 lt2_sun_pattern(ivec2 pixel, int k)
{
    uint bx = uint(pixel.x) & 3u, by = uint(pixel.y) & 3u, bxor = bx ^ by;
    uint b = ((bxor & 1u) << 3u) | ((by & 1u) << 2u) | (bxor & 2u) | ((by & 2u) >> 1u);
    uint i = b * uint(LT2_SUN_FILL_RAYS) + uint(k);
    float n = 16.0 * float(LT2_SUN_FILL_RAYS);
    return vec2((float(i) + 0.5) / n, float(bitfieldReverse(i)) * 2.3283064365386963e-10);
}

// the wide suns' highlight (the shine's units: the sun's power x the cosine at its axis x the share of its disk the
// pixel's rays found clear (its visibility here, no ray of its own) x the GGX lobe toward its axis, the lobe widened
// by half its angular diameter as lane H's narrow suns' is). Lane H's reflections give the narrow suns' highlight
// (lt2_reflect.glsl's LT2_SUN_SHINE_WIDEST, its first LT2_SUNS_MOST suns); a wider sun's (b30's 50 degree fill) is
// nobody else's: H's misses read the sky map, the sky as the game draws it (its art), not the energy of the level's
// sky-light tags, whose power the fill sun carries (lt_light_colour.h), so this is no double count of H's misses.
// (the split: lt2_common.glsl's, shared with lt2_reflect.glsl)
#define LT2_SHINE_H_SUN_WIDEST LT2_SUN_SHINE_NARROWEST_SPLIT
// (the lobe: the highlight's section below)
float lt2_shine_lobe(vec3 n, vec3 v, vec3 l, float alpha);
#define LT2_SHINE_H_SUNS LT2_SUN_SHINE_SUNS

bool lt2_shine_wide_sun(int index, Lt2Light sun)
{
    return index >= LT2_SHINE_H_SUNS || sun.extent.x >= LT2_SHINE_H_SUN_WIDEST;
}

// whether the frame has a sun whose highlight is lt2_suns_shine's
bool lt2_shine_wide_suns_any()
{
    int suns = lt2_sun_count();
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        if (lt2_luminance(sun.colour.rgb) > 0.0 && sun.extent.x <= LT2_SUN_DOME_DIAMETER && lt2_shine_wide_sun(s, sun))
            return true;
    }
    return false;
}

// the suns' direct light at the receiver (each its unblocked irradiance, power x the shaded cosine at its axis, by the
// share of its disk the rays find clear: lt/e1.frag's sun_real), and their visibility (a), weighed by their light
// (kinds: LT2_SUNS_NARROW the suns narrower than LT2_SUN_FILL_NARROWEST, LT2_SUNS_WIDE the fills, or both; weight: the
// suns' power taken, the visibility's weight)
#define LT2_SUNS_NARROW 1u
#define LT2_SUNS_WIDE 2u
#define LT2_SUNS_ALL 3u

vec4 lt2_suns_kinds(Lt2Receiver r, ivec2 pixel, float alpha, vec3 normal, vec3 v, inout vec3 shine, uint kinds,
    uint unseen, out float weight)
{
    vec3 light = vec3(0.0);
    float seen_sum = 0.0;
    weight = 0.0;
    int suns = lt2_sun_count();
    LT2_DONT_UNROLL for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 f = normalize(sun.axis.xyz);
        float half_cos = cos(0.5 * max(sun.extent.x, 0.0));
        float power = lt2_luminance(sun.colour.rgb);
        if (!(power > 0.0) || sun.extent.x > LT2_SUN_DOME_DIAMETER ||
            (kinds & (sun.extent.x < LT2_SUN_FILL_NARROWEST ? LT2_SUNS_NARROW : LT2_SUNS_WIDE)) == 0u)
            continue;
        float half_sin = sqrt(max(1.0 - half_cos * half_cos, 0.0));
        float axis = max(dot(r.shaded, f), 0.0);
        weight += power;
        // (a leaf card backlit, its whole disk behind the side the eye sees: the sun let through it, one ray from its
        // far side; then no other light of this sun)
        if (r.card && !r.weapon)
        {
            vec3 toward = dot(r.n, pass.camera[0].xyz - r.p) < 0.0 ? -r.n : r.n;
            if (dot(toward, f) <= -half_sin)
            {
                vec3 shaded = dot(r.shaded, toward) < 0.0 ? -r.shaded : r.shaded;
                float through = max(dot(-shaded, f), 0.0);
                if (through > 0.0)
                    light += LT2_FOLIAGE_TRANSMISSION * sun.colour.rgb * through *
                        lt2_through(lt2_offset_ray(r.p, -toward), f, lt2_sun_reach(sun), LT2_MASK_SUN,
                            uvec3(LT2_SKIP_NONE));
                continue;
            }
        }
        // (none of its disk above the surface's horizon, or none of it seen past the level's structure from about here:
        // the bake's, lt2_direct_suns_unseen; its rays would all end on the BSP)
        if (dot(r.n, f) <= -half_sin || (s < 32 && ((unseen >> uint(s)) & 1u) != 0u))
            continue;
#ifdef LT_RQ_PROCEED_FIRST
        // (a sharp sun one ray to its middle, a wide one LT2_SUN_FILL_RAYS of the fixed pattern: one call of the ray,
        // its loop kept rolled)
        vec3 seen = vec3(0.0);
        bool sharp = half_cos >= LT2_SUN_SHARP_COS;
        int rays = sharp ? 1 : LT2_SUN_FILL_RAYS;
        LT2_DONT_UNROLL for (int k = 0; k < rays; k++)
        {
            vec3 d = sharp ? f : lt2_sun_direction(s, lt2_sun_pattern(pixel, k));
            if (dot(r.n, d) > 0.0)
                seen += lt2_receiver_through_sun(r, d, lt2_sun_reach(sun));
        }
        seen /= float(rays);
#else
        // (the plain form's, NVIDIA's: the sharp sun's ray and the fill's apart, as they were)
        vec3 seen = vec3(0.0);
        if (half_cos >= LT2_SUN_SHARP_COS)
        {
            if (dot(r.n, f) > 0.0)
                seen = lt2_receiver_through_sun(r, f, lt2_sun_reach(sun));
        }
        else
        {
            for (int k = 0; k < LT2_SUN_FILL_RAYS; k++)
            {
                vec3 d = lt2_sun_direction(s, lt2_sun_pattern(pixel, k));
                if (dot(r.n, d) > 0.0)
                    seen += lt2_receiver_through_sun(r, d, lt2_sun_reach(sun));
            }
            seen /= float(LT2_SUN_FILL_RAYS);
        }
#endif
        light += sun.colour.rgb * seen * axis;
        // (its highlight where lane H's sun shine has none: lt2_shine_wide_sun)
        if (alpha > 0.0 && lt2_shine_wide_sun(s, sun) && dot(normal, f) > 0.0)
            shine += sun.colour.rgb * seen * (max(dot(normal, f), 0.0) *
                lt2_shine_lobe(normal, v, f, min(alpha + 0.5 * max(sun.extent.x, 0.0), 1.0)));
        seen_sum += power * dot(seen, vec3(1.0 / 3.0));
    }
    return vec4(light, weight > 0.0 ? seen_sum / weight : 1.0);
}

vec4 lt2_suns_shine(Lt2Receiver r, ivec2 pixel, float alpha, vec3 normal, vec3 v, inout vec3 shine, uint unseen)
{
    float weight;
    return lt2_suns_kinds(r, pixel, alpha, normal, v, shine, LT2_SUNS_ALL, unseen, weight);
}

// the suns at a pixel under lane C's anchor (its slot 1, lt/lt2_still.glsl's "the anchor" and "the sun apart"): a 0
// none, every sun as traced at the shaded normal; a 1 the lightmap holds them, their traced light in its ratio (rgb,
// the lightmap over the bake's light low-passed), at the interpolated normal, never on top of it: their shadows' detail
// kept, their level, colour and bump response the lightmap's (0 where the pixel is the lightmap alone); a 2 the suns
// apart: the narrow suns as traced, Classic's sun term times their visibility at the shaded normal, on top of the
// lightmap's light without them, and the fills, which it holds, in its ratio as a 1's
vec4 lt2_suns_anchored(Lt2Receiver r, ivec2 pixel, float alpha, vec3 normal, vec3 v, inout vec3 shine, vec4 anchor,
    uint unseen)
{
    Lt2Receiver lit = r;
    lit.shaded = r.n;
    if (!(anchor.a > 0.0))
        return lt2_suns_shine(r, pixel, alpha, normal, v, shine, unseen);
    if (!(anchor.a > 1.5))
    {
        vec4 held = lt2_suns_shine(lit, pixel, alpha, normal, v, shine, unseen);
        return vec4(max(anchor.rgb, vec3(0.0)) * lt2_luminance(held.rgb), held.a);
    }
    float narrow_weight, wide_weight;
    vec4 narrow = lt2_suns_kinds(r, pixel, alpha, normal, v, shine, LT2_SUNS_NARROW, unseen, narrow_weight);
    // (a 3 and over: the narrow suns at most the anchor's a less 3, what the lightmap shows less its rest)
    float most = anchor.a - 3.0, narrow_light = lt2_luminance(narrow.rgb);
    if (anchor.a > 2.5 && narrow_light > most)
        narrow.rgb *= max(most, 0.0) / narrow_light;
    vec4 wide = lt2_suns_kinds(lit, pixel, alpha, normal, v, shine, LT2_SUNS_WIDE, unseen, wide_weight);
    float weights = narrow_weight + wide_weight;
    return vec4(narrow.rgb + max(anchor.rgb, vec3(0.0)) * lt2_luminance(wide.rgb),
        weights > 0.0 ? (narrow.a * narrow_weight + wide.a * wide_weight) / weights : 1.0);
}

// the same without a highlight (lt2_direct_sun_full.comp's: the output's resolution has no shine image), every sun
// traced
vec4 lt2_suns(Lt2Receiver r, ivec2 pixel)
{
    vec3 shine = vec3(0.0);
    return lt2_suns_shine(r, pixel, 0.0, vec3(0.0, 0.0, 1.0), vec3(0.0, 0.0, 1.0), shine, 0u);
}

// the suns the level's structure hides wholly about a receiver at the lighting's pixel (a bit each, lane D's order):
// the bake's (lt2_still_suns_unseen) at the vis's point of the structure; none at an object's pixel or the weapon's,
// whose rays start elsewhere, or where the bake cannot say. Its rays need not be traced: they would all be blocked
uint lt2_direct_suns_unseen(ivec2 pixel, Lt2Receiver r)
{
    if (r.weapon || r.owner != 0u)
        return 0u;
    Lt2Vis v = lt2_vis_read(pixel);
    return v.mesh == LT2_VIS_NONE ? 0u : lt2_still_suns_unseen(v.mesh, v.triangle, v.bary);
}

// the lane's row of the uniforms (xgpu_vulkan_lt2_direct.c's): x 1 where the suns are traced at the output's
// resolution (lt2_direct_sun_full.comp) and not here
bool lt2_suns_full()
{
    return pass.lane[LT2_LANE_DIRECT].x != 0u;
}

// whether the frame has a sun the lighting's kernels trace
bool lt2_suns_any()
{
    if (lt2_suns_full())
        return false;
    int suns = lt2_sun_count();
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        if (lt2_luminance(sun.colour.rgb) > 0.0 && sun.extent.x <= LT2_SUN_DOME_DIAMETER)
            return true;
    }
    return false;
}

// ---------- the changing lights (lane D's rows: its lt2_light_unshadowed is the old pass's light, units, falloff,
// cone, range window and gel; one shadow ray to the emitter's middle)

// whether a light's range reaches the box (low, high); a light with no range (0) reaches everywhere
bool lt2_light_reaches(Lt2Light light, vec3 low, vec3 high, out float d2)
{
    // (from its emitter: a line's segment, any other's middle)
    d2 = lt2_light_box_d2(light, low, high);
    return !(light.position.w > 0.0) || d2 < light.position.w * light.position.w;
}

// a light's (its row's) unshadowed light at the receiver (0 none), and its shadow ray's end (to: the emitter's
// middle as the receiver sees it, lt2_light_centre) and how far short of it the ray stops (its emitter's body)
vec3 lt2_light_at(Lt2Light light, Lt2LightMore more, Lt2Receiver r, out vec3 to, out float short_by)
{
    to = int(light.axis.w + 0.5) == LT2_LIGHT_LINE ? lt2_line_peak(light, r.p, r.n) :
        lt2_light_point(light, more, lt2_light_centre(light, more, r.weapon), r.p, vec2(0.5));
    // (short of the emitter's body, its rays not to end inside it; an object's glow named by its emitter passes its
    // emitter, and its rays end at its middle: whatever else lies near it, a vehicle's legs about its glowing ring,
    // shadows it. A glow whose emitter no ray meets (a GLOW instance with no rigid carrier: one riding a skinned body,
    // a Jackal's shield's) passes nothing, so its rays stop short of its body as any light's: ending at its middle, on
    // the shield's face, the shield shadowed its own light or not as the arm moved by a hair, a pool of blue light at
    // the Jackal's feet on and off from one frame to the next (the a50 playtest, 2026-12-06))
    short_by = (more.flags & LT2_LIGHT_FLAG_INSTANCES) != 0u && more.emitter != 0u ? 0.0 : max(light.extent.x, 0.0);
    // (an object's glow leaves its own glowing instances unlit: their light is their emission, and its middle is
    // inside them)
    if (int(light.axis.w + 0.5) == LT2_LIGHT_SUN || (more.unlit != 0u && more.unlit == r.owner) ||
        (more.emitter != 0u && r.instance + 1u == more.emitter))
        return vec3(0.0);
    return lt2_light_unshadowed(light, more, to, r.p, r.n, r.shaded);
}

// whether a light's record alone shows it gives the receiver none, before the rest of its row is read (lt2_light_at
// would give exactly 0: past its range, behind the receiver's geometric normal, behind a spot's or panel's face, a
// sun's row). Not at the weapon's pixels, where the view's flashlight's middle is another point (lt2_light_centre)
bool lt2_light_misses(Lt2Light light, Lt2Receiver r)
{
    int shape = int(light.axis.w + 0.5);
    if (shape == LT2_LIGHT_SUN)
        return true;
    if (r.weapon)
        return false;
    // (a line's from its segment's nearest point, and behind only where both its ends are)
    vec3 to = lt2_light_nearest(light, r.p) - r.p;
    float d2 = dot(to, to);
    if (shape == LT2_LIGHT_LINE)
        return (light.position.w > 0.0 && d2 >= light.position.w * light.position.w) ||
            max(dot(r.n, light.position.xyz + light.axis.xyz * light.extent.z - r.p),
                dot(r.n, light.position.xyz - light.axis.xyz * light.extent.z - r.p)) <= -max(light.extent.x, 0.0);
    // (wholly behind the surface: its emitter's sphere below the horizon, lt/lt2_direct_classic.glsl's sphere lights)
    return (light.position.w > 0.0 && d2 >= light.position.w * light.position.w) ||
        dot(r.n, to) <= -max(light.extent.x, 0.0) ||
        ((shape == LT2_LIGHT_SPOT || shape == LT2_LIGHT_PANEL) && dot(light.axis.xyz, to) >= 0.0);
}

// (the receiver's own object is not left out: it shadows itself, as from the suns. Left out, every changing light
// reached all of an object through its own body: an empty Shade's ring, hidden under its lowered pod, lit its legs
// and the pod's top cyan from inside)
// A light on an object (its carrier: a held weapon's glow or charge, a bolt in flight, a lamp on a body), not the
// view's own (the flashlight, the first-person weapon's), passes that object's own triangles alone, not its owner's
// whole: a held weapon's owner is its holder (the scene's custom index is the holder's on the weapon too), and left
// out whole, the holder cast no shadow from its own weapon's light (a30 at night, 2026-12-06: the grunts' plasma
// pistols lit the grass all about them, no grunt's shadow in it). The holder shadows it now as any body does; the
// ray still passes the emitting object, which holds the light, so it never shuts its own light in
vec3 lt2_light_shadow(Lt2LightMore more, Lt2Receiver r, vec3 to, float short_by)
{
    bool carried = more.carrier != 0u && more.emitter == 0u &&
        (more.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    return lt2_receiver_through(r, to, short_by, lt2_receiver_mask(r, LT2_MASK_SHADOW),
        carried ? uvec3(LT2_SKIP_NONE) : uvec3(more.owner, more.carrier, LT2_SKIP_NONE),
        carried ? LT2_EMITTER_OBJECT | more.carrier : more.emitter);
}

// ---------- the changing lights' highlight (LT2_IMAGE_SHINE: classic's dynamic-light specular pass,
// rasterizer_xbox_environment.c's _rasterizer_environment_specular_light_draw)
//
// Classic draws each dynamic light's highlight on the environment shaders with a specular map, a Phong-like lobe whose
// exponent is the shader's (8, 32 extra shiny), times the shader's specular colour and its perpendicular / parallel
// brightness at the view. lt2's: GGX at the alpha lt/material.glsl's environment_roughness gives that exponent
// (phong_alpha: sqrt(2 / (4 n + 2)), widened by the bump map's variance; lt2_shine_alpha below), with Smith's
// height-correlated geometry term. No
// Fresnel term: the specular-pass albedo the frame lane multiplies by is the material's at the view already (its
// perpendicular / parallel brightness by the view's angle, as classic's pass has it). The value: the light's E / pi
// (lane D's lt2_light_unshadowed, the cosine at the shaded normal in it) x pi D Vis x the shadow ray's visibility:
// radiance toward the eye per unit of that albedo. The light's full colour, not classic's: classic's pass weighs
// the highlight by the light's brightness alone (_rasterizer_environment_specular_light_begin's
// real_rgb_color_brightness), its rgb the shader's specular colours, as its combiners had no constant left for the
// light's hue; an era's limit, not a look (the maintainers' decision), so a coloured light's highlight keeps its
// colour here. Not clamped (classic clamps brightness x the specular brightness to 1, in gamma).

// GGX's lobe toward l, pi D Vis (lane H's lt2_ggx_lobe, copied: lt2_reflect.glsl is not included here)
float lt2_shine_lobe(vec3 n, vec3 v, vec3 l, float alpha)
{
    vec3 h = normalize(l + v);
    float nl = max(dot(n, l), 0.0), nv = max(dot(n, v), 1.0e-4), nh = max(dot(n, h), 0.0);
    float a2 = alpha * alpha, q = nh * nh * (a2 - 1.0) + 1.0;
    float vis = 0.5 / (nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2) + 1.0e-7);
    return a2 / max(q * q, 1.0e-12) * vis;
}

// (lt/material.glsl's: the material evaluation records, their class bits and flags. Its phong_alpha: classic's
// exponent n a Phong one (about the reflected ray), its half-vector equivalent about 4 n, and that as GGX's alpha by
// Walter et al.'s sqrt(2 / (4 n + 2)))
#define LT2_HIT_EVALS (4096u * 4u + 4096u * 16u)
#define LT2_EVAL_CLASS_ENVIRONMENT 1u
#define LT2_EVAL_BUMP_IS_SPECULAR_MASK (1u << 11)
#define LT2_EVAL_SPECULAR_OVERBRIGHT (1u << 16)
#define LT2_EVAL_SPECULAR_EXTRA_SHINY (1u << 17)
#define LT2_EVAL_DYNAMIC_MIRROR (1u << 21)

// (lane I's material table: a shader's curated roughness over the derived one)
#include "lt2_material.glsl"

// the pixel's highlight lobe: its alpha (0 none: no highlight there), and the normal and view it is taken about.
// The roughness is the pixel's material's (the vis's triangle's environment record: lt/material.glsl's
// environment_roughness), not the guides': the guides carry a roughness only where a material has an ORM map (255
// elsewhere: every stock map). An environment shader with a specular brightness (word 24) has classic's highlight, its
// exponent 8 (32 extra shiny) as GGX's alpha, widened by its bump map's variance within the pixel (the guides' low
// byte, Toksvig's) and by how much the shaded normal turns to the next pixels (specular antialiasing, Kaplanyan et
// al., as lane H's reflections). None elsewhere: classic draws the dynamic lights' specular pass on environment
// shaders alone (a model's lights are its own, diffuse; a dynamic mirror reflects the light, it has no lobe). The
// material table's roughness for the shader in the place of classic's exponent's where it sets one (lt2_material.glsl),
// widened as that is
// the lobe's normal and view at the receiver
void lt2_shine_frame(Lt2Receiver r, out vec3 normal, out vec3 v)
{
    v = normalize(pass.camera[0].xyz - r.p);
    vec3 n = dot(r.n, v) < 0.0 ? -r.n : r.n;
    normal = dot(r.shaded, v) > 0.0 ? r.shaded : n;
}

// the pixel's material's evaluation record (its first word in the table) where it has classic's highlight: an
// environment shader with a specular brightness, not a dynamic mirror; 0 none
uint lt2_shine_record(ivec2 pixel)
{
    Lt2Vis seen = lt2_vis_read(pixel);
    if (seen.kind != LT2_VIS_KIND_STRUCTURE && seen.kind != LT2_VIS_KIND_STILL && seen.kind != LT2_VIS_KIND_MOVING)
        return 0u;
    uint record = (seen.mesh & (HIT_MESHES - 1u)) << 2;
    if (table.words[record + 1u] == 0u)
        return 0u;
    uint word = table.words[table.words[record + 2u] + (seen.triangle >> 1)];
    uint material = (word >> ((seen.triangle & 1u) << 4)) & 0xFFFFu;
    uint at = LT2_HIT_EVALS + material * 32u;
    uint bits = table.words[at + 1u];
    if ((bits & 15u) != LT2_EVAL_CLASS_ENVIRONMENT || (bits & LT2_EVAL_DYNAMIC_MIRROR) != 0u ||
        !(uintBitsToFloat(table.words[at + 24u]) > 0.0))
        return 0u;
    return at;
}

float lt2_shine_alpha(ivec2 pixel, Lt2Receiver r, out vec3 normal, out vec3 v)
{
    lt2_shine_frame(r, normal, v);
    uint at = lt2_shine_record(pixel);
    if (at == 0u)
        return 0.0;
    uint bits = table.words[at + 1u];
    uint material = (at - LT2_HIT_EVALS) / 32u;
    uvec4 guide = lt2_fetch_uint(LT2_IMAGE_GUIDES, pixel);
    float exponent = (bits & LT2_EVAL_SPECULAR_EXTRA_SHINY) != 0u ? 32.0 : 8.0;
    float phong = sqrt(2.0 / (4.0 * exponent + 2.0));
    // (a model's draw holds its material there, not a variance: lt/material_draw.frag's GUIDES_MATERIAL_MARK)
    float variance = (bits & LT2_EVAL_BUMP_IS_SPECULAR_MASK) != 0u || (guide.z & 0x8000u) != 0u ? 0.0 :
        float(guide.z & 255u) / 255.0;
    // (lt/material.glsl's roughness_of: the linear roughness, alpha its square)
    float roughness = clamp(sqrt(sqrt(phong * phong + 2.0 * variance)), 0.0, 1.0);
    roughness = clamp(lt2_material_roughness(material, roughness), 0.0, 1.0);
    float alpha2 = roughness * roughness * roughness * roughness;
    ivec2 last = pass.rectangle.zw - 1;
    vec3 nx = lt2_unfold(unpackSnorm2x16(lt2_fetch_uint(LT2_IMAGE_GUIDES, min(pixel + ivec2(1, 0), last)).x));
    vec3 ny = lt2_unfold(unpackSnorm2x16(lt2_fetch_uint(LT2_IMAGE_GUIDES, min(pixel + ivec2(0, 1), last)).x));
    vec3 dx = dot(nx, nx) > 0.5 ? nx - normal : vec3(0.0), dy = dot(ny, ny) > 0.5 ? ny - normal : vec3(0.0);
    alpha2 += min(0.5 * (dot(dx, dx) + dot(dy, dy)), 0.5);
    return clamp(sqrt(alpha2), 1.0e-2, 1.0);
}

// the still lamps' highlight at the pixel (classic's specular lightmap pass's counterpart for the lamps), in the
// shine's units: the still lamps' E / pi at the pixel (the still image's light by the lamps' share of it, lane C's
// still direction's w: its colour the still light's) x the lobe toward their dominant direction (the still direction's
// xyz: the directional lightmap's, as classic's specular lightmap takes its highlight from the lightmap's incident
// direction). No ray: the bake's shadows are the lamps'. Only the lamps: the rest of the still light (the gather: the
// sky and every bounce) is the environment lane H's reflection rays bring back (their hits lit from the same bake,
// their misses the sky map), so a lobe of it here would count it twice; a still lamp is a point no reflection ray
// meets. 0 where the bake holds no lamp's light at the pixel (lane G: outdoors the direction is about 0, there being
// no lamps)
// (the lane's own slot it goes to, apart from the rest of the shine, so that the final can take the objects' shadows on
// the still light (lane G's movers' a) off it as it does off the still light: RGBA16F at the lighting's size, rgb the
// still lamps' highlight in LT2_IMAGE_SHINE's units, a 1; zeros where none)
#define LT2_IMAGE_DIRECT_STILL_SHINE (LT2_IMAGE_OWN_DIRECT + 1)

// The changing lights apart (the lane's own slot LT2_IMAGE_DIRECT_CHANGING, RGBA16F at the lighting's size): rgb their
// light in Halo's gamma, the sum of each light's x^(1 / 2.2), not in the direct image. Classic draws its dynamic lights
// as a pass of their own between the lightmap pass and the texture pass, a draw each light, each added to the
// framebuffer's light in its gamma (rasterizer_xbox_environment.c's _diffuse_lights_begin: D3DBLEND_ONE by ONE into the
// 8-bit framebuffer, which the texture pass then multiplies by the texture: DESTCOLOR by ZERO), so a pixel shows
//   (g(lightmap) + sum of g(light i)) x T,   g(x) = x^(1 / 2.2)
// where light i is the light's term at the pixel; lt2_final.comp adds this to the rest of the pixel's light (the still
// light, its suns, the objects' bounce: light the lightmap stands for, linear, added as light adds) in that gamma. Each
// light's share of it is its own light by its visibility, g(e v) = g(e) g(v): a traced light's g(e) t g(seen), the rest
// g(e) (1 - t) g(the traced lights' mean visibility) (exact where t is 0 or 1, and with shadows off; between, the two
// visibilities' gamma mixed by t). The lights the lightmap holds (LT2_LIGHT_FLAG_LIGHTMAP, the fixtures the tool baked,
// lit live where the still light is not anchored) are the lightmap's light, not classic's dynamic lights: they stay in
// the direct image, linear. Zeros where no changing light reaches
#define LT2_IMAGE_DIRECT_CHANGING (LT2_IMAGE_OWN_DIRECT + 2)

vec3 lt2_direct_gamma(vec3 x)
{
    return pow(max(x, vec3(0.0)), vec3(1.0 / 2.2));
}

bool lt2_still_lamps_at(ivec2 pixel, out vec3 lamps, out vec3 d)
{
    vec4 direction = lt2_fetch(LT2_IMAGE_STILL_DIRECTION, pixel);
    vec4 still = lt2_fetch(LT2_IMAGE_STILL, pixel);
    lamps = still.rgb * clamp(direction.w, 0.0, 1.0);
    d = direction.xyz;
    return still.a > 0.0 && direction.w > 0.0 && dot(d, d) > 0.25 && lt2_luminance(lamps) > 0.0;
}

vec3 lt2_still_shine(vec3 lamps, vec3 d, vec3 n, vec3 normal, vec3 v, float alpha)
{
    d = normalize(d);
    if (!(alpha > 0.0) || dot(n, d) <= 0.0 || dot(normal, d) <= 0.0)
        return vec3(0.0);
    return lamps * lt2_shine_lobe(normal, v, d, alpha);
}

// the still lamps' highlight alone (the kernels with no changing light: their alpha found only where there are lamps)
vec3 lt2_still_shine_only(ivec2 pixel, Lt2Receiver r)
{
    vec3 lamps, d, normal, v;
    if (!lt2_still_lamps_at(pixel, lamps, d))
        return vec3(0.0);
    float alpha = lt2_shine_alpha(pixel, r, normal, v);
    vec3 shine = lt2_still_shine(lamps, d, r.n, normal, v, alpha);
    return any(isnan(shine)) || any(isinf(shine)) ? vec3(0.0) : max(shine, vec3(0.0));
}

// the lane's row's y: HALO_LT2_DIRECT_DEBUG (xgpu_vulkan_lt2_direct.c's LT2_DIRECT_DEBUG_*): 1 the shine shown in the
// direct image's rgb
#define LT2_DIRECT_DEBUG_SHINE 1u

bool lt2_direct_debug_shine()
{
    return pass.lane[LT2_LANE_DIRECT].y == LT2_DIRECT_DEBUG_SHINE;
}

// ---------- the direct image's base at a pixel with a surface: its suns' light (rgb) and visibility (a; none with the
// suns at the output's resolution), the wide suns' highlight (shine) and the still lamps' (still_shine), at the lobe's
// alpha (0 none). lt2_direct_sun.comp writes it, lt2_direct.comp makes it before it adds the changing lights: the same
// base in both
vec4 lt2_direct_base(ivec2 pixel, Lt2Receiver r, float alpha, out vec3 shine, out vec3 still_shine)
{
    vec4 direct = vec4(0.0, 0.0, 0.0, 1.0);
    vec3 normal, v, lamps, d;
    lt2_shine_frame(r, normal, v);
    shine = still_shine = vec3(0.0);
    if (!lt2_suns_full())
    {
        // (lane C's anchor at a structure pixel: lt2_suns_anchored)
        direct = lt2_suns_anchored(r, pixel, alpha, normal, v, shine, lt2_fetch(LT2_IMAGE_OWN_STILL + 1, pixel),
            lt2_direct_suns_unseen(pixel, r));
    }
    if (lt2_still_lamps_at(pixel, lamps, d))
        still_shine = lt2_still_shine(lamps, d, r.n, normal, v, alpha);
    shine = any(isnan(shine)) || any(isinf(shine)) ? vec3(0.0) : max(shine, vec3(0.0));
    still_shine = any(isnan(still_shine)) || any(isinf(still_shine)) ? vec3(0.0) : max(still_shine, vec3(0.0));
    return direct;
}

// ---------- the tiles' records (not in lt2_direct_sun_full.comp, whose own is other)
#ifndef LT2_DIRECT_NO_TILES

uint lt2_tile_record(uint tile)
{
    return own.lists.z + tile * LT2_TILE_WORDS;
}

// a tile's pixel (false outside the frame's rectangle)
bool lt2_tile_pixel(uint tile, out ivec2 pixel)
{
    ivec2 at = ivec2(int(tile % own.tiles.x), int(tile / own.tiles.x));
    pixel = pass.rectangle.xy + at * LT2_TILE + ivec2(gl_LocalInvocationID.xy);
    return all(lessThan(pixel, pass.rectangle.zw));
}

// a heat colour for n lights: black none, then blue, green, yellow up to the cap, red past it, white at 4 x the cap
#endif

vec3 lt2_heat(uint n)
{
    if (n == 0u)
        return vec3(0.0);
    float t = float(n) / float(LT2_DIRECT_CAP);
    if (t <= 1.0)
        return t < 0.5 ? mix(vec3(0.0, 0.1, 0.9), vec3(0.0, 0.9, 0.2), t * 2.0) :
            mix(vec3(0.0, 0.9, 0.2), vec3(1.0, 1.0, 0.0), t * 2.0 - 1.0);
    return mix(vec3(1.0, 0.1, 0.0), vec3(1.0), clamp((t - 1.0) / 3.0, 0.0, 1.0));
}

#endif
