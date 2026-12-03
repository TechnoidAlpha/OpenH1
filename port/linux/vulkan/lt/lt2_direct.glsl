// LT2_DIRECT.GLSL
//
// lt2, lane F (xgpu_vulkan_lt2.h, docs/lt2.md): the direct image's shared parts, for lt/lt2_tiles.comp,
// lt/lt2_direct_sun.comp and lt/lt2_direct.comp. Included after lt2_common.glsl and lt2_lights.glsl.
//
// The direct image (LT2_IMAGE_DIRECT, RGBA16F): rgb the suns' and the changing lights' direct light as E / pi at the
// shaded normal (the old pass's units: lt/e1.frag's sun_real and light_sample), shadowed by everything; a the suns'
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

// ---------- the layout (xgpu_vulkan_lt2_direct.c's, which must agree)

#define LT2_TILE 16
// the lights a tile keeps (its record's room); a pixel traces the first LT2_DIRECT_CAP of them that light it, one
// ray each, and past that one more, drawn from the rest by its light
#define LT2_TILE_MOST 63u
#define LT2_TILE_WORDS 64u
#define LT2_DIRECT_CAP 6
// a tile's candidates before they are merged and culled; the distinct cluster lists a tile merges
#define LT2_TILE_CANDIDATES 256u
#define LT2_TILE_RANGES 16u
// the buffer (LT2_BUFFER_OWN_DIRECT): words 0-2 the suns' list's dispatch (VkDispatchIndirectCommand), 4-6 the
// lights' list's; own.lists.x the suns' list's first word, y the lights', z the tiles' records' first word
#define LT2_DIRECT_SUN_DISPATCH 0u
#define LT2_DIRECT_LIGHT_DISPATCH 4u

// the kernels' own (xgpu_vulkan_lt2_direct.c's struct lt2_direct_own), which each kernel declares before it includes
// lt2_common.glsl: #define LT2_OWN uvec4 tiles; uvec4 lists; (tiles x, y the tiles across and down)

// a wide sun's rays a pixel: its disk drawn by a fixed pattern over a 4 x 4 block of pixels (16 x this many points
// of the disk between them, the same every frame); a sun narrower than LT2_SUN_SHARP_COS's half angle is one ray to
// its middle
#define LT2_SUN_FILL_RAYS 2
#define LT2_SUN_SHARP_COS 0.99939083
// a row wider than this half angle is the sky's dome (the bounce's: lt/e1.frag's DOME_DIAMETER / 2)
#define LT2_SUN_DOME_COS -0.0291995

// (lt/e1.frag's masks: the direct light's shadow rays meet the structure, the objects and the viewer's body; the suns'
// leave out the objects that cast no shadow; the first-person weapon and hands alone)
#define LT2_MASK_SHADOW 0x1Bu
#define LT2_MASK_SUN 0x0Bu
#define LT2_MASK_FIRST_PERSON 0x04u
#define LT2_SUN_REACH 4096.0
#define LT2_SKIP_NONE 0xffffffffu

// ---------- lane D's optional parts (lt2_lights.glsl): a light's gel and the instances its rays leave out. Until lane
// D defines them, no gel, and nothing left out
#ifdef LT2_LIGHTS_GEL
#define lt2_direct_gel(index, light, p) lt2_light_gel(index, p)
#else
#define lt2_direct_gel(index, light, p) vec3(1.0)
#endif
// x the object it is on (its owner, the wearer of a flashlight), y the part of it the light is on (its carrier), z the
// instance it leaves unlit ("don't light own object", a projectile's body); LT2_SKIP_NONE none
#ifdef LT2_LIGHTS_OWNERS
#define lt2_direct_owners(index) lt2_light_owners(index)
#else
#define lt2_direct_owners(index) uvec3(LT2_SKIP_NONE)
#endif
// a light's identity, the same in every cluster's list (the tiles' merging of lists); the place's bits until lane D
// gives one
#ifdef LT2_LIGHTS_ID
#define lt2_direct_id(index, light) lt2_light_id(index)
#else
#define lt2_direct_id(index, light) (floatBitsToUint(light.position.x) ^ (floatBitsToUint(light.position.y) * 0x9E3779B1u) ^ (floatBitsToUint(light.position.z) * 0x85EBCA77u) ^ (floatBitsToUint(light.colour.g) * 0xC2B2AE3Du))
#endif

// ---------- small helpers (lt/e1.frag's, copied: the old pass's GLSL is not edited)

float lt2_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// a point of the unit disk for xi in [0, 1)^2 (Shirley and Chiu's concentric map: strata stay strata)
vec2 lt2_concentric(vec2 xi)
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

// a point of a surface moved off it along n by its position's floating-point error (Waechter and Binder, Ray Tracing
// Gems chapter 6; lt/e1.frag's offset_ray)
vec3 lt2_offset_ray(vec3 p, vec3 n)
{
    const float origin = 1.0 / 32.0, float_scale = 1.0 / 65536.0, int_scale = 256.0;
    ivec3 of_i = ivec3(int_scale * n);
    vec3 p_i = intBitsToFloat(floatBitsToInt(p) + ivec3(mix(vec3(of_i), vec3(-of_i), lessThan(p, vec3(0.0)))));
    return vec3(abs(p.x) < origin ? p.x + float_scale * n.x : p_i.x, abs(p.y) < origin ? p.y + float_scale * n.y : p_i.y,
        abs(p.z) < origin ? p.z + float_scale * n.z : p_i.z);
}

// the range window (1 - (d / r)^4)^2 (lt/e1.frag's)
float lt2_range_window(float d, float inverse_range)
{
    float x = d * inverse_range, w = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    return w * w;
}

// a cone's ramp at the emitter's cosine e (inner, outer; outer -1 none)
float lt2_cone_ramp(float e, float inner, float outer)
{
    if (outer <= -1.0)
        return 1.0;
    if (inner <= outer)
        return e > outer ? 1.0 : 0.0;
    return clamp((e - outer) / (inner - outer), 0.0, 1.0);
}

// ---------- the shadow rays' walk (lt/e1.frag's visible_through, the alpha tests and the transparent surfaces'
// tint as it has them)

#define LT2_MATERIAL_TRANSPARENT 4u
#define LT2_TRANSMISSION_ALPHA 2u
#define LT2_TRANSMISSION_MODE_SHIFT 24
#define LT2_TRANSMISSION_SCALE 127.0

void lt2_cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    vec3 across[2];
    lt2_across(d, across[0], across[1]);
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

uint lt2_candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 lt2_candidate_texel(rayQueryEXT q, vec3 d, float wide, uint at)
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
    lt2_cone_footprint(d, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

// a candidate taken (it blocks: opaque, or alpha-tested and its alpha passes), or not, and then the light it lets
// through (a transparent one's tint, linear; 1 an alpha-tested one's cut-out)
bool lt2_candidate_taken(rayQueryEXT q, vec3 d, float wide, out vec3 through)
{
    through = vec3(1.0);
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = lt2_candidate_material(q);
    bool transparent = (table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) != 0u;
    vec4 texel = !transparent || table.words[at + 4u] != 0u ? lt2_candidate_texel(q, d, wide, at) : vec4(1.0);
    if (!transparent)
        return texel.a > uintBitsToFloat(table.words[at + 3u]);
    uint word = table.words[at + 15u];
    vec3 let_through = (word >> LT2_TRANSMISSION_MODE_SHIFT) == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * texel.rgb;
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

// the light the segment from origin along the unit d for t_max lets through: 0 where something blocks it, else the
// product of the transparent surfaces' tints. skip: up to three instances (their custom index) that do not block it
// (the light's owner and carrier, the receiver's own object; never the structure, 0). lt2 has no candidates' twin of
// the scene (lt/e1.frag's scene_candidates), so a ray that leaves an instance out is walked with every triangle a
// candidate (gl_RayFlagsNoOpaqueEXT), each opaque one taken unless it is left out; a ray that leaves none out keeps the
// hardware's opaque path. The first surface taken ends the walk
vec3 lt2_through(vec3 origin, vec3 d, float t_max, uint mask, uvec3 skip)
{
    vec3 through = vec3(1.0);
    if (!(t_max > 0.0))
        return through;
    bool skips = any(notEqual(skip, uvec3(LT2_SKIP_NONE)));
    float wide = lt2_pixel_wide(origin);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT |
        (skips ? gl_RayFlagsNoOpaqueEXT : 0u), mask, origin, 0.0, d, t_max))
    {
        uint candidate = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
        if (candidate != 0u && any(equal(uvec3(candidate), skip)))
            continue;
        vec3 let_through;
        if (lt2_candidate_taken(q, d, wide, let_through))
            rayQueryConfirmIntersectionEXT(q);
        else
            through *= let_through;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return vec3(0.0);
    return through;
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
    // the first-person weapon's pixel: its rays toward a light start at the eye (the world shadows it where it
    // shadows the eye; a wall the gun clips into does not darken it), and the weapon and hands shadow it from its own
    // point (lt/e1.frag's from_eye, weapon_here)
    bool weapon;
    vec3 origin, weapon_start;
};

void lt2_receiver_origins(inout Lt2Receiver r)
{
    r.weapon = lt2_first_person(r.owner);
    vec3 facing = dot(r.n, pass.camera[0].xyz - r.p) < 0.0 ? -r.n : r.n;
    r.origin = r.weapon ? pass.camera[0].xyz : lt2_offset_ray(r.p, facing);
    r.weapon_start = r.p + facing * (0.004 + 1.5 * lt2_pixel_wide(r.p));
}

bool lt2_receiver(ivec2 pixel, out Lt2Receiver r)
{
    bool present = lt2_surface(pixel, r.p, r.n, r.shaded, r.owner);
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
    vec2 low = vec2(corners.xy), size = vec2(corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = lt2_first_person(r.owner) && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    r.p = pass.camera[0].xyz + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen,
        t)) * uintBitsToFloat(words.z);
    lt2_receiver_origins(r);
    return (words.y & LT2_INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, corners.xy)) &&
        all(lessThan(pixel, corners.zw));
}

// the light through toward a point (target) or along a direction (sun: d, as far as LT2_SUN_REACH), from the
// receiver's origin; short ends the segment that far before the target (an emitter's own body)
vec3 lt2_receiver_through(Lt2Receiver r, vec3 target, float short_by, uint mask, uvec3 skip)
{
    vec3 ray = target - r.origin;
    float length_to = length(ray);
    if (!(length_to > short_by))
        return vec3(1.0);
    vec3 d = ray / length_to;
    vec3 through = lt2_through(r.origin, d, length_to - short_by, mask, skip);
    if (r.weapon && any(greaterThan(through, vec3(0.0))) && !lt2_weapon_clear(r.weapon_start, target))
        through = vec3(0.0);
    return through;
}

vec3 lt2_receiver_through_sun(Lt2Receiver r, vec3 d)
{
    vec3 through = lt2_through(r.origin, d, LT2_SUN_REACH, LT2_MASK_SUN, uvec3(LT2_SKIP_NONE));
    if (r.weapon && any(greaterThan(through, vec3(0.0))) &&
        !lt2_weapon_clear(r.weapon_start, r.weapon_start + d * LT2_SUN_REACH))
        through = vec3(0.0);
    return through;
}

// ---------- the suns

// a pixel's point of the fixed pattern a wide sun's disk is drawn with: its place in a 4 x 4 block (an ordered
// dither's, so neighbours take points far apart) and its k-th ray give the point's index among the block's
// 16 x LT2_SUN_FILL_RAYS, a Hammersley set over the square (stratified as a whole, the same every frame)
vec2 lt2_sun_pattern(ivec2 pixel, int k)
{
    const uint bayer[16] = uint[16](0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u);
    uint i = bayer[(uint(pixel.y) & 3u) * 4u + (uint(pixel.x) & 3u)] * uint(LT2_SUN_FILL_RAYS) + uint(k);
    float n = 16.0 * float(LT2_SUN_FILL_RAYS);
    return vec2((float(i) + 0.5) / n, float(bitfieldReverse(i)) * 2.3283064365386963e-10);
}

// the suns' direct light at the receiver (each its unblocked irradiance, power x the shaded cosine at its axis, by the
// share of its disk the rays find clear: lt/e1.frag's sun_real), and their visibility (a), weighed by their light
vec4 lt2_suns(Lt2Receiver r, ivec2 pixel)
{
    vec3 light = vec3(0.0);
    float seen_sum = 0.0, weight = 0.0;
    int suns = lt2_sun_count();
    for (int s = 0; s < suns; s++)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 f = normalize(sun.position.xyz);
        float half_cos = sun.colour.w > -1.0 ? clamp(sun.colour.w, -1.0, 1.0) : 1.0;
        float power = lt2_luminance(sun.colour.rgb);
        if (!(power > 0.0) || half_cos < LT2_SUN_DOME_COS)
            continue;
        float half_sin = sqrt(max(1.0 - half_cos * half_cos, 0.0));
        float axis = max(dot(r.shaded, f), 0.0);
        weight += power;
        // (none of its disk above the surface's horizon)
        if (dot(r.n, f) <= -half_sin)
            continue;
        vec3 seen = vec3(0.0);
        if (half_cos >= LT2_SUN_SHARP_COS)
        {
            if (dot(r.n, f) > 0.0)
                seen = lt2_receiver_through_sun(r, f);
        }
        else
        {
            vec3 left, up;
            lt2_across(f, left, up);
            for (int k = 0; k < LT2_SUN_FILL_RAYS; k++)
            {
                vec2 disk = lt2_concentric(lt2_sun_pattern(pixel, k));
                float r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos), sine = sqrt(max(1.0 - c * c, 0.0));
                vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
                vec3 d = normalize(f * c + (left * around.x + up * around.y) * sine);
                if (dot(r.n, d) > 0.0)
                    seen += lt2_receiver_through_sun(r, d);
            }
            seen /= float(LT2_SUN_FILL_RAYS);
        }
        light += sun.colour.rgb * seen * axis;
        seen_sum += power * dot(seen, vec3(1.0 / 3.0));
    }
    return vec4(light, weight > 0.0 ? seen_sum / weight : 1.0);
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
        if (lt2_luminance(sun.colour.rgb) > 0.0 && (sun.colour.w <= -1.0 || sun.colour.w >= LT2_SUN_DOME_COS))
            return true;
    }
    return false;
}

// ---------- the changing lights (lane D's records: lt/e1.frag's light_sample's units and falloffs, its emitter's
// middle the shadow ray's end)

// the light's reach: its range (position.w), 0 none
float lt2_light_range(Lt2Light light)
{
    return max(light.position.w, 0.0);
}

// a light's unshadowed light at the receiver (0 none), and its shadow ray's end (to) and how far short of it the
// ray stops (its emitter's body)
vec3 lt2_light_at(uint index, Lt2Light light, Lt2Receiver r, out vec3 to, out float short_by)
{
    int kind = int(light.axis.w + 0.5);
    vec3 centre = light.position.xyz;
    to = centre;
    short_by = 0.0;
    float range = lt2_light_range(light);
    if (kind == LT2_LIGHT_SUN || !(range > 0.0))
        return vec3(0.0);
    uvec3 owners = lt2_direct_owners(index);
    if (owners.z != LT2_SKIP_NONE && owners.z == r.owner && r.owner != 0u)
        return vec3(0.0);
    vec3 v = centre - r.p;
    float d2 = max(dot(v, v), 1.0e-8), d = sqrt(d2);
    vec3 l = v / d;
    float window = lt2_range_window(d, 1.0 / range);
    if (dot(r.n, l) <= 0.0 || window <= 0.0)
        return vec3(0.0);
    float lit = max(dot(r.shaded, l), 0.0);
    if (lit <= 0.0)
        return vec3(0.0);
    float radius = max(light.extent.x, 0.0), r2 = radius * radius, profile;
    vec3 f = normalize(light.axis.xyz);
    float e = dot(f, -l);
    if (kind == LT2_LIGHT_SPOT)
    {
        // (the cone: colour.w its outer cosine, extent.w its inner one where lane D gives one, else a hard edge)
        if (e <= 0.0)
            return vec3(0.0);
        profile = lt2_cone_ramp(e, light.extent.w, light.colour.w) * e / max(d2, r2);
    }
    else if (kind == LT2_LIGHT_PANEL)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = e * r2 / (r2 + d2);
    }
    else
        profile = 1.0 / max(d2, r2);
    vec3 power = light.colour.rgb;
    if (profile <= 0.0 || all(lessThanEqual(power, vec3(0.0))))
        return vec3(0.0);
    power *= lt2_direct_gel(index, light, r.p);
    short_by = radius;
    return power * (profile * lit * window);
}

vec3 lt2_light_shadow(uint index, Lt2Receiver r, vec3 to, float short_by)
{
    uvec3 owners = lt2_direct_owners(index);
    return lt2_receiver_through(r, to, short_by, LT2_MASK_SHADOW,
        uvec3(owners.x, owners.y, r.owner != 0u && !r.weapon ? r.owner : LT2_SKIP_NONE));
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
