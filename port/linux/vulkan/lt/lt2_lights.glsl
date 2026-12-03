// LT2_LIGHTS.GLSL
//
// lt2, lane D's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the frame's suns and changing lights, and the changing
// lights that can reach a point (its world cell's list, made as the lights change). Read from LT2_IMAGE_LIGHTS (and
// lane D's own slots) only through these functions. Lane D owns it; the others include it read-only, after
// lt2_common.glsl. The layouts are xgpu_vulkan_lt2_lights_grid.h's.
//
// A changing light (point, spot, panel; the flashlight a spot with its gel):
//     uvec2 r = lt2_lights_at(p);
//     for (uint i = r.x; i < r.x + r.y; i++)
//     {
//         uint row = lt2_light_row(i);
//         Lt2Light l = lt2_light_record(row);
//         Lt2LightMore m = lt2_light_more(row);
//         vec3 q = lt2_light_point(l, m, lt2_light_centre(l, m, first_person), p, xi);
//         vec3 e = lt2_light_unshadowed(l, m, q, p, n, shaded);   // then one shadow ray from p to q
//     }
// The list is strongest first (at the cell), at most LT2_CELL_CAP. A light's light is E / pi at p as the old pass has
// it (lt/di.glsl's di_light for a point of its disk: its units, falloff, cone, gel): power x profile x
// max(dot(shaded, l), 0) x the range window x the gel, zero where the geometric normal faces away. A sun's: power x
// max(dot(shaded, axis), 0) x the share of its disk seen (lt2_sun_direction samples the disk as the old pass's
// sun_real does). The still lights (lt2_still_count, lt2_still_row) read the same way.

#ifndef LT2_LIGHTS_GLSL
#define LT2_LIGHTS_GLSL

// one light (xgpu_vulkan_lt2.h's struct xgpu_vulkan_lt2_light; xgpu_vulkan_lt2_lights_grid.h's texels 0 to 3)
struct Lt2Light
{
    vec4 position;   // xyz the emitter's middle; w the range (0 none: no window). A sun: xyz its direction toward it, w 0
    vec4 colour;     // linear rgb power; w the cone's outer cosine (-1 none; a sun: its disk's half angle's cosine)
    vec4 axis;       // a spot's or panel's axis (forward; a sun's direction); w the shape (LT2_LIGHT_*)
    vec4 extent;     // x the emitter's radius (a sun: its angular diameter, radians), y the gel: 0 none, -1 the
                     // flashlight's cookie, k > 0 the hit set's gel cube k - 1, z the gel's half width (tan), w the
                     // cone's inner cosine (-1 none; a hard edge where it is no more than the outer)
};
#define LT2_LIGHT_POINT 0
#define LT2_LIGHT_SPOT 1
#define LT2_LIGHT_PANEL 2
#define LT2_LIGHT_SUN 3

// the rest of a light's row (texels 4 to 7)
struct Lt2LightMore
{
    vec3 up;          // the gel's and the disk's frame (with the axis)
    uint flags;       // LT2_LIGHT_FLAG_*
    vec3 left;
    uint unlit;       // the instance it leaves unlit (0 none: a projectile's or a "don't light own object" light's owner)
    vec3 gel_origin;  // where the cookie is projected from (the view's flashlight: behind the eye; its emitter is its lamp)
    uint owner;       // the instance its shadow rays leave out (its top parent's; 0 none)
    uint carrier;     // the instance it is on, left out by its shadow rays too (0 none)
    uint id;          // its id's hash (20 bits; the block's light alone: 0x80000 | its row)
};
#define LT2_LIGHT_FLAG_FIRST_PERSON 1u
#define LT2_LIGHT_FLAG_FLASHLIGHT 2u
#define LT2_LIGHT_FLAG_NO_SPECULAR 4u
#define LT2_LIGHT_FLAG_PROJECTILE 8u
#define LT2_LIGHT_FLAG_MODELS_ONLY 16u
#define LT2_LIGHT_FLAG_STILL 32u
#define LT2_LIGHT_FLAG_BLOCK_ONLY 64u
#define LT2_LIGHT_FLAG_SKY 128u

// (xgpu_vulkan_lt2_lights_grid.h's)
#define LT2_LIGHT_ROW_CHANGING 8u
#define LT2_LIGHT_ROW_STILL 264u
#define LT2_CELL 4.0
#define LT2_CELL_CAP 24u
#define LT2_GRID_WIDTH 128
#define LT2_COOKIE_ROW 2048
#define LT2_COOKIE_SIZE 80

// (the hit set's gel cubes, xgpu_vulkan_rt_gels' entries: lt/e1.frag's gels)
#ifndef LT2_GELS_DECLARED
#define LT2_GELS_DECLARED
layout(set = 1, binding = 4) uniform samplerCube lt2_gel_cubes[8];
#endif

// what this file gives beyond the contract's stub (lane F tests them)
#define LT2_LIGHTS_GEL
#define LT2_LIGHTS_OWNERS
#define LT2_LIGHTS_ID
#define LT2_LIGHTS_IRRADIANCE

// ---------- the rows

Lt2Light lt2_light_record(uint row)
{
    int r = int(row);
    return Lt2Light(texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0),
        texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0), texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0),
        texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0));
}

Lt2LightMore lt2_light_more(uint row)
{
    int r = int(row);
    vec4 t4 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(4, r), 0);
    vec4 t5 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(5, r), 0);
    vec4 t6 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(6, r), 0);
    vec4 t7 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(7, r), 0);
    Lt2LightMore m;
    m.up = t4.xyz;
    m.flags = floatBitsToUint(t4.w);
    m.left = t5.xyz;
    m.unlit = uint(t5.w);
    m.gel_origin = t6.xyz;
    m.owner = uint(t6.w);
    m.carrier = uint(t7.x);
    m.id = uint(t7.y);
    return m;
}

// a point of the unit disk for xi in [0, 1)^2 (Shirley and Chiu's concentric map, lt/e1.frag's concentric)
vec2 lt2_lights_concentric(vec2 xi)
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

// ---------- the suns

// the suns this frame (their rows 0 to it)
int lt2_sun_count()
{
    return int(pass.lane[LT2_LANE_LIGHTS].x);
}

Lt2Light lt2_sun(int index)
{
    return lt2_light_record(uint(index));
}

// a direction toward a point of the sun's disk for xi in [0, 1)^2 (its angular diameter's cone, sampled evenly over
// its solid angle as the old pass's sun_real: cos = 1 - r^2 (1 - cos(half)))
vec3 lt2_sun_direction(int index, vec2 xi)
{
    Lt2Light s = lt2_sun(index);
    Lt2LightMore m = lt2_light_more(uint(index));
    vec2 disk = lt2_lights_concentric(xi);
    float half_cos = cos(0.5 * s.extent.x), r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos);
    float sine = sqrt(max(1.0 - c * c, 0.0));
    vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
    return normalize(s.axis.xyz * c + (m.left * around.x + m.up * around.y) * sine);
}

// ---------- the changing lights that reach a point

// the changing lights that can reach the point p: their first index in the lights' list and their count (none: 0, 0)
uvec2 lt2_lights_at(vec3 p)
{
    if (pass.lane[LT2_LANE_LIGHTS].y == 0u)
        return uvec2(0u);
    ivec3 c = clamp(ivec3(floor(p / LT2_CELL)), ivec3(-1023, -1023, -511), ivec3(1022, 1022, 510));
    uint key = uint(c.x + 1024) | uint(c.y + 1024) << 11 | uint(c.z + 512) << 22;
    ivec3 m = c & ivec3(63, 63, 31);
    ivec2 texel = ivec2(m.x * 2, m.z * 64 + m.y);
    uvec4 head = texelFetch(lt2_uint[LT2_IMAGE_OWN_LIGHTS], texel, 0);
    if (head.x != key)
        return uvec2(0u);
    // (the list's bytes from the entry's ninth)
    return uvec2(uint(texel.y * LT2_GRID_WIDTH + texel.x) * 16u + 8u, min(head.y, LT2_CELL_CAP));
}

// the list's index-th light's row in the lights' image (an index of lt2_lights_at's range)
uint lt2_light_row(uint index)
{
    int t = int(index >> 4);
    uvec4 words = texelFetch(lt2_uint[LT2_IMAGE_OWN_LIGHTS], ivec2(t & (LT2_GRID_WIDTH - 1), t / LT2_GRID_WIDTH), 0);
    uint word = words[(index >> 2) & 3u];
    return LT2_LIGHT_ROW_CHANGING + ((word >> ((index & 3u) * 8u)) & 255u);
}

// the list's index-th light (an index of lt2_lights_at's range)
Lt2Light lt2_light(uint index)
{
    return lt2_light_record(lt2_light_row(index));
}

// ---------- the still lights (the bake's, lane C's: the suns are lt2_sun's)

uint lt2_still_count()
{
    return pass.lane[LT2_LANE_LIGHTS].z;
}

uint lt2_still_row(uint index)
{
    return LT2_LIGHT_ROW_STILL + index;
}

// ---------- a light's light at a point (the old pass's: lt/di.glsl's di_light, lt/e1.frag's helpers)

// the range window: (1 - (d / range)^4)^2; 1 where the light has no range
float lt2_lights_window(float d, float range)
{
    if (range <= 0.0)
        return 1.0;
    float x = d / range, w = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    return w * w;
}

// a spot's cone at the emitter's cosine e (inner, outer: -1 none)
float lt2_lights_cone_ramp(float e, float inner, float outer)
{
    if (outer <= -1.0)
        return 1.0;
    if (inner <= outer)
        return e > outer ? 1.0 : 0.0;
    return clamp((e - outer) / (inner - outer), 0.0, 1.0);
}

// the flashlight's cookie (the gel's brightness, gamma), bilinear, at a, b in -1 to 1 (each axis warped, xgpu.h)
float lt2_lights_cookie_byte(int x, int y)
{
    int k = y * LT2_COOKIE_SIZE + x, t = k >> 4;
    uvec4 words = texelFetch(lt2_uint[LT2_IMAGE_OWN_LIGHTS], ivec2(t & (LT2_GRID_WIDTH - 1),
        LT2_COOKIE_ROW + t / LT2_GRID_WIDTH), 0);
    return float((words[(k >> 2) & 3] >> uint((k & 3) * 8)) & 255u) / 255.0;
}

float lt2_lights_cookie(float a, float b)
{
    if (pass.lane[LT2_LANE_LIGHTS].w == 0u)
        return 1.0;
    vec2 xy = (vec2(sign(a) * sqrt(abs(a)), sign(b) * sqrt(abs(b))) * 0.5 + 0.5) * float(LT2_COOKIE_SIZE) - 0.5;
    vec2 f = floor(xy), t = xy - f;
    ivec2 i0 = clamp(ivec2(f), ivec2(0), ivec2(LT2_COOKIE_SIZE - 1));
    ivec2 i1 = clamp(ivec2(f) + 1, ivec2(0), ivec2(LT2_COOKIE_SIZE - 1));
    return mix(mix(lt2_lights_cookie_byte(i0.x, i0.y), lt2_lights_cookie_byte(i1.x, i0.y), t.x),
        mix(lt2_lights_cookie_byte(i0.x, i1.y), lt2_lights_cookie_byte(i1.x, i1.y), t.x), t.y);
}

// the light's gel at p (linear: the old pass's pow(gel, 2.2)): 1 none; the cookie's from the gel's origin (0 outside
// its frame), a gel cube's from the emitter's middle (lt/e1.frag's gel_cube)
vec3 lt2_light_gel(Lt2Light l, Lt2LightMore m, vec3 p)
{
    if (l.extent.y == 0.0)
        return vec3(1.0);
    vec3 f = l.axis.xyz;
    if (l.extent.y < 0.0)
    {
        vec3 v = p - m.gel_origin;
        float z = dot(v, f);
        if (z <= 1.0e-4 || l.extent.z <= 0.0)
            return vec3(0.0);
        float a = dot(v, m.left) / (z * l.extent.z), b = dot(v, m.up) / (z * l.extent.z);
        if (abs(a) >= 1.0 || abs(b) >= 1.0)
            return vec3(0.0);
        return vec3(pow(max(lt2_lights_cookie(a, b), 0.0), 2.2));
    }
    vec3 v = p - l.position.xyz;
    vec3 c = textureLod(lt2_gel_cubes[nonuniformEXT(int(l.extent.y) - 1)], vec3(dot(v, f), dot(v, m.left),
        dot(v, m.up)), 0.0).rgb;
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

// the light's middle as a pixel sees it: the emitter's, but the view's flashlight at the weapon in hand's pixels
// (first_person: the receiver is the view's own weapon), whose light there is the game's from behind the eye (the old
// pass's di_centre)
vec3 lt2_light_centre(Lt2Light l, Lt2LightMore m, bool first_person)
{
    return first_person && (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u && int(l.axis.w) == LT2_LIGHT_SPOT ?
        m.gel_origin : l.position.xyz;
}

// a point of the emitter's disk for xi in [0, 1)^2 (0.5, 0.5: its middle), about centre: a point light's disk faces p,
// a spot's and a panel's face their axis (the old pass's)
vec3 lt2_light_point(Lt2Light l, Lt2LightMore m, vec3 centre, vec3 p, vec2 xi)
{
    vec2 disk = lt2_lights_concentric(xi) * l.extent.x;
    if (int(l.axis.w) == LT2_LIGHT_POINT)
    {
        vec3 w = normalize(p - centre);
        vec3 a = normalize(abs(w.z) < 0.9 ? cross(w, vec3(0.0, 0.0, 1.0)) : cross(w, vec3(1.0, 0.0, 0.0)));
        return centre + a * disk.x + cross(w, a) * disk.y;
    }
    return centre + m.left * disk.x + m.up * disk.y;
}

// the light at p from the emitter's point q, unshadowed, as E / pi (n the geometric normal, shaded the bump-mapped
// one): power x profile x max(dot(shaded, l), 0) x the range window x the gel; 0 where n faces away, past its range,
// outside its cone (the old pass's di_light; the window and the profile's floor by the emitter's radius as there)
vec3 lt2_light_unshadowed(Lt2Light l, Lt2LightMore m, vec3 q, vec3 p, vec3 n, vec3 shaded)
{
    vec3 to = q - p;
    float d2 = max(dot(to, to), 1.0e-8), d = sqrt(d2);
    vec3 dir = to / d;
    float window = lt2_lights_window(d, l.position.w);
    if (dot(n, dir) <= 0.0 || window <= 0.0)
        return vec3(0.0);
    int shape = int(l.axis.w);
    float r2 = l.extent.x * l.extent.x, e = dot(l.axis.xyz, -dir), profile;
    if (shape == LT2_LIGHT_SPOT)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = lt2_lights_cone_ramp(e, l.extent.w, l.colour.w) * e / max(d2, r2);
    }
    else if (shape == LT2_LIGHT_PANEL)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = e * r2 / (r2 + d2);
    }
    else
        profile = 1.0 / max(d2, r2);
    float lit = profile * max(dot(shaded, dir), 0.0) * window;
    if (lit <= 0.0)
        return vec3(0.0);
    return l.colour.rgb * lit * lt2_light_gel(l, m, p);
}

// the light at p from its emitter's middle, unshadowed, as E / pi, the one definition every lane lights by (lane C's
// bake, lane G's probes, lane F's direct light): lt2_light_unshadowed's with n the normal both ways, no gel (a record
// alone has not its frame: the row's form below has). A sun: colour x max(dot(n, axis), 0) (its colour is already
// E / pi at normal incidence: not divided by pi again)
vec3 lt2_light_irradiance(Lt2Light light, vec3 p, vec3 n)
{
    if (int(light.axis.w) == LT2_LIGHT_SUN)
        return light.colour.rgb * max(dot(n, light.axis.xyz), 0.0);
    Lt2LightMore none;
    none.up = vec3(0.0);
    none.flags = 0u;
    none.left = vec3(0.0);
    none.unlit = 0u;
    none.gel_origin = light.position.xyz;
    none.owner = 0u;
    none.carrier = 0u;
    none.id = 0u;
    light.extent.y = 0.0;
    return lt2_light_unshadowed(light, none, light.position.xyz, p, n, n);
}

// the same of a row of the lights' image (a changing light's, lt2_light_row; a still one's, lt2_still_row; a sun's,
// its index), its gel with it
vec3 lt2_light_irradiance(uint row, vec3 p, vec3 n)
{
    Lt2Light light = lt2_light_record(row);
    if (int(light.axis.w) == LT2_LIGHT_SUN)
        return lt2_light_irradiance(light, p, n);
    return lt2_light_unshadowed(light, lt2_light_more(row), light.position.xyz, p, n, n);
}

// ---------- by the list's index (lt2_lights_at's range), lane F's

// the light's gel at p, linear (1 none)
vec3 lt2_light_gel(uint index, vec3 p)
{
    uint row = lt2_light_row(index);
    return lt2_light_gel(lt2_light_record(row), lt2_light_more(row), p);
}

// x its owner (the flashlight's wearer: its top parent), y its carrier (the part it is on), z the instance it leaves
// unlit (a projectile's own body): the scene's instances' custom indices (the owner, world_rt_owner's), 0xffffffff
// none
uvec3 lt2_light_owners(uint index)
{
    Lt2LightMore m = lt2_light_more(lt2_light_row(index));
    uvec3 owners = uvec3(m.owner, m.carrier, m.unlit);
    return mix(owners, uvec3(0xffffffffu), equal(owners, uvec3(0u)));
}

// its identity, the same in every cell's list and from frame to frame while it is listed: its slot
uint lt2_light_id(uint index)
{
    return lt2_light_row(index) - LT2_LIGHT_ROW_CHANGING;
}

#endif
