// LT2_EFFECTS.GLSL
//
// lt2, lane I's interface (xgpu_vulkan_lt2.h, docs/lt2.md): what a ray meets of the frame's effects (particles,
// contrails, beams, sprites, muzzle flashes) over its first distance units from origin along the unit direction: rgb
// the light they add toward the origin, a the share of what lies behind them they let through (1: none in the way).
// A reader composes: seen = effects.rgb + effects.a * behind. Lane I owns it; the others include it read-only, after
// lt2_common.glsl.
//
// The effects are the game's effect draws of the frame before (xgpu_vulkan_lt2_effects.c: one frame late, in the
// world, so the camera's move between the frames does not matter), their quads in runs of LT2_EFFECTS_CLUSTER near
// one another, each run a procedural box in their own structure (set 0 binding 8, instance mask LT2_EFFECTS_MASK; the
// scene stands in where there are none, and has nothing of that mask). A quad as the game made it faces the eye it was drawn for; met by another ray it turns as the
// line of sight to its middle turns (xgpu_stream.h's XGPU_LT_EFFECT_FACING: a camera-facing sprite, turned whole;
// _AXIAL: a ribbon or a sprite locked to its direction, turned about that axis; _FIXED: one whose orientation is its
// own), so a ray from the eye meets each exactly where the game drew it, and a reflection's ray meets it as a viewer
// there would see it: a puff of smoke seen from below is still a puff, not a sliver edge-on.
//
// Each quad is a layer: its texel (its bitmap's, from the lane's atlas) times its vertices' colour, by its group's
// framebuffer blend function as an emission and a share let through:
//   alpha blend           alpha a (the texel's x the vertices'): adds src a, lets through 1 - a
//   alpha multiply add    premultiplied: adds src, lets through 1 - a
//   add (and max)         adds src x the vertices' alpha (their fade)
//   subtract              takes src away (negative light: a reader clamps its sum)
//   multiply (and min)    lets through src faded toward white by the vertices' alpha (its luminance: the contract's
//                         share is one channel)
//   double multiply       lets through 2 src faded toward grey
// in linear light (the 8-bit colours decoded by 2.2, as lt/fog.glsl's). A lit group's (a particle that is not
// self-illuminated) light is its colour in the probes' still light (lt2_movers.glsl: once a ray, at its nearest lit
// layer), as the classic look multiplies the light grid's in. The layers composite front to back: the
// LT2_EFFECTS_KEPT nearest along the ray in order (a ray query reports its candidates in no order), any farther ones
// after them order-independently (their light weighed by the share their absorbers leave: exact where they only add).

#ifndef LT2_EFFECTS_GLSL
#define LT2_EFFECTS_GLSL

#ifndef LT2_EFFECTS_NO_PROBES
#include "lt2_movers.glsl"
#endif

// (xgpu_stream.h's struct xgpu_lt_effect, 16 words a quad: middle 0-2, flags 3, along 4-6, taper 7, across 8-10, the
// map's coordinates 11-13, the colours 14-15; and its flags)
#define LT2_EFFECTS_WORDS 16u
#define LT2_EFFECT_FACING 0u
#define LT2_EFFECT_AXIAL 1u
#define LT2_EFFECT_FIXED 2u
#define LT2_EFFECT_BLEND_SHIFT 2u
#define LT2_EFFECT_LIT (1u << 5)
#define LT2_EFFECT_CLAMP_U (1u << 6)
#define LT2_EFFECT_CLAMP_V (1u << 7)
#define LT2_EFFECT_TILE_SHIFT 16u
// (a quad whose texture has no tile yet: met by nothing)
#define LT2_EFFECT_TILE_NONE 0xFFFFu
// the effects' instance mask (the scene's instances have none of it: xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_*)
#define LT2_EFFECTS_MASK 0x80u
// the atlas (LT2_IMAGE_OWN_EFFECTS, RGBA8, the bitmaps' texels as the game's: xgpu_vulkan_lt2_effects.c's): tiles of
// LT2_EFFECTS_TILE texels, LT2_EFFECTS_ACROSS a row
#define LT2_EFFECTS_TILE 128.0
#define LT2_EFFECTS_ACROSS 16u
#define LT2_EFFECTS_ATLAS 2048.0
// the quads a box of the structure holds (a run of them in the order of their middles' Morton codes, so near one
// another: xgpu_vulkan_lt2_effects.c)
#define LT2_EFFECTS_CLUSTER 8u
// the layers composited in order
#define LT2_EFFECTS_KEPT 4
// a layer that lets through less than this hides what is behind it
#define LT2_EFFECTS_OPAQUE 0.02

// each quad's sphere (xyz its middle, w the square of the radius that holds it however it turns)
#define LT2_EFFECTS_SPHERES lt2_buffers[LT2_BUFFER_OWN_EFFECTS + 1].words

uint lt2_effects_word(uint quad, uint k)
{
    return lt2_buffers[LT2_BUFFER_OWN_EFFECTS].words[quad * LT2_EFFECTS_WORDS + k];
}

vec3 lt2_effects_vector(uint quad, uint k)
{
    return uintBitsToFloat(uvec3(lt2_effects_word(quad, k), lt2_effects_word(quad, k + 1u),
        lt2_effects_word(quad, k + 2u)));
}

// the lane's row: x the quads, yzw the eye they were drawn for
vec3 lt2_effects_eye()
{
    return uintBitsToFloat(pass.lane[LT2_LANE_EFFECTS].yzw);
}

// x turned as the unit a turns to the unit b (the least turn; a half turn through the middle)
vec3 lt2_effects_turn(vec3 x, vec3 a, vec3 b)
{
    float c = dot(a, b);
    if (c < -0.9999)
        return -x;
    vec3 v = cross(a, b);
    return x * c + cross(v, x) + v * (dot(v, x) / (1.0 + c));
}

float lt2_effects_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// a D3DCOLOR's channels (red in bits 16 to 23)
vec4 lt2_effects_colour(uint c)
{
    return unpackUnorm4x8(c).zyxw;
}

// the quad's texel at uv (its tile's: wrapped or clamped as the game's map is)
vec4 lt2_effects_texel(uint flags, vec2 uv)
{
    uint tile = flags >> LT2_EFFECT_TILE_SHIFT;
    vec2 at = vec2(float(tile % LT2_EFFECTS_ACROSS), float(tile / LT2_EFFECTS_ACROSS)) * LT2_EFFECTS_TILE;
    uv.x = (flags & LT2_EFFECT_CLAMP_U) != 0u ? clamp(uv.x, 0.0, 1.0) : fract(uv.x);
    uv.y = (flags & LT2_EFFECT_CLAMP_V) != 0u ? clamp(uv.y, 0.0, 1.0) : fract(uv.y);
    vec2 texel = at + clamp(uv * LT2_EFFECTS_TILE, vec2(0.5), vec2(LT2_EFFECTS_TILE - 0.5));
    return textureLod(sampler2D(lt2_float[LT2_IMAGE_OWN_EFFECTS], lt2_linear), texel / LT2_EFFECTS_ATLAS, 0.0);
}

// the ray's meeting with the quad between t_min and t_max: its distance t, and the quad's layer there (rgb the light
// it adds, a the share it lets through); false where it misses, or the layer there is nothing
bool lt2_effects_hit(uint quad, vec3 origin, vec3 direction, float t_min, float t_max, out float t, out vec4 layer)
{
    t = 0.0;
    layer = vec4(0.0, 0.0, 0.0, 1.0);
    uint flags = lt2_effects_word(quad, 3u);
    if ((flags >> LT2_EFFECT_TILE_SHIFT) == LT2_EFFECT_TILE_NONE)
        return false;
    vec3 middle = lt2_effects_vector(quad, 0u), along = lt2_effects_vector(quad, 4u);
    vec3 across = lt2_effects_vector(quad, 8u);
    float taper = uintBitsToFloat(lt2_effects_word(quad, 7u));
    uint kind = flags & 3u;

    // (turned toward this ray's origin as the game turned it toward its eye)
    vec3 eye_sight = middle - lt2_effects_eye(), ray_sight = middle - origin;
    if (kind == LT2_EFFECT_FACING)
    {
        float e = length(eye_sight), r = length(ray_sight);
        if (e > 1.0e-4 && r > 1.0e-4)
        {
            along = lt2_effects_turn(along, eye_sight / e, ray_sight / r);
            across = lt2_effects_turn(across, eye_sight / e, ray_sight / r);
        }
    }
    else if (kind == LT2_EFFECT_AXIAL)
    {
        vec3 a = normalize(along);
        vec3 pe = eye_sight - a * dot(eye_sight, a), pr = ray_sight - a * dot(ray_sight, a);
        float le = length(pe), lr = length(pr);
        if (le > 1.0e-4 && lr > 1.0e-4)
        {
            pe /= le;
            pr /= lr;
            float c = dot(pe, pr), s = dot(a, cross(pe, pr));
            across = across * c + cross(a, across) * s + a * (dot(a, across) * (1.0 - c));
        }
    }

    // (its plane, and the point's coordinates in it: r = s along + q across, q = w (1 + taper s))
    vec3 normal = cross(along, across);
    float facing = dot(direction, normal);
    if (abs(facing) <= 1.0e-6 * length(normal))
        return false;
    t = dot(middle - origin, normal) / facing;
    if (!(t > t_min && t < t_max))
        return false;
    vec3 r = origin + direction * t - middle;
    float aa = dot(along, along), ab = dot(along, across), bb = dot(across, across);
    float ra = dot(r, along), rb = dot(r, across), determinant = aa * bb - ab * ab;
    if (!(determinant > 0.0))
        return false;
    float s = (ra * bb - rb * ab) / determinant, q = (rb * aa - ra * ab) / determinant;
    float width = 1.0 + taper * s;
    if (abs(s) > 1.0 || width <= 1.0e-4 || abs(q) > width)
        return false;
    float w = q / width;

    vec2 uv = unpackHalf2x16(lt2_effects_word(quad, 11u)) + s * unpackHalf2x16(lt2_effects_word(quad, 12u)) +
        w * unpackHalf2x16(lt2_effects_word(quad, 13u));
    vec4 texel = lt2_effects_texel(flags, uv);
    vec4 colour = mix(lt2_effects_colour(lt2_effects_word(quad, 14u)), lt2_effects_colour(lt2_effects_word(quad, 15u)),
        0.5 * (s + 1.0));
    vec3 source = texel.rgb * colour.rgb;
    vec3 light = pow(max(source, vec3(0.0)), vec3(2.2));
    float fade = colour.a;
    vec3 emitted = vec3(0.0);
    float through = 1.0;
    switch ((flags >> LT2_EFFECT_BLEND_SHIFT) & 7u)
    {
    case 0u: // alpha blend
    {
        float alpha = clamp(texel.a * fade, 0.0, 1.0);
        emitted = light * alpha;
        through = 1.0 - alpha;
        break;
    }
    case 1u: // multiply
    case 5u: // component min
        through = lt2_effects_luminance(pow(mix(vec3(1.0), source, fade), vec3(2.2)));
        break;
    case 2u: // double multiply
        through = lt2_effects_luminance(pow(2.0 * mix(vec3(0.5), source, fade), vec3(2.2)));
        break;
    case 4u: // subtract
        emitted = -light * fade;
        break;
    case 7u: // alpha multiply add
        emitted = light * fade;
        through = 1.0 - clamp(texel.a * fade, 0.0, 1.0);
        break;
    default: // add, component max
        emitted = light * fade;
        break;
    }
    // (a lit group's light: its colour, which the still light where it is multiplies, lt2_effects_along's; its
    // share let through moved up by 2 to say so)
    layer = vec4(emitted, through);
    bool met = any(notEqual(emitted, vec3(0.0))) || through != 1.0;
    if ((flags & LT2_EFFECT_LIT) != 0u && any(notEqual(emitted, vec3(0.0))))
        layer.a += 2.0;
    return met;
}

// Unified GPU 3D emissive & volumetric effects along a ray (LT2_BUFFER_VOL_EFFECTS, slot 24).
// Fast per-primitive sphere reject + exact analytical CAPSULE/BEAM/ARC/SMOKE_TUBE evaluation
// so water, glass, and glossy armor reflections see the exact same 3D plasma bolts, Sentinel
// beams, contrails, and electric arcs with zero 1-frame lag.
#define LT2_VOL_EFFECTS_MAX 512u
#define LT2_VOL_KIND_CAPSULE 0u
#define LT2_VOL_KIND_BEAM 1u
#define LT2_VOL_KIND_SMOKE_TUBE 2u
#define LT2_VOL_KIND_ARC 3u
#define LT2_VOL_FLAG_ADDITIVE 0x400u

void lt2_vol_ray_segment(vec3 ro, vec3 rd, vec3 p0, vec3 p1, out float t, out float s, out float dist2)
{
    vec3 u = p1 - p0;
    vec3 w0 = ro - p0;
    float c = dot(u, u);
    float d = dot(rd, w0);
    if (c < 1.0e-8)
    {
        s = 0.0;
        t = max(-d, 0.0);
    }
    else
    {
        float b = dot(rd, u);
        float e = dot(u, w0);
        float denom = c - b * b;
        s = denom > 1.0e-7 ? clamp((e - b * d) / denom, 0.0, 1.0) : clamp(e / c, 0.0, 1.0);
        t = max(b * s - d, 0.0);
        if (t <= 0.0)
            s = clamp(e / c, 0.0, 1.0);
    }
    vec3 diff = (ro + rd * t) - (p0 + u * s);
    dist2 = dot(diff, diff);
}

vec3 lt2_vol_arc_pt(vec3 p0, vec3 p1, vec3 bu, vec3 bv, float s, uint seed, float phase, float amp)
{
    vec3 base = mix(p0, p1, s);
    float env = sin(s * 3.14159265);
    if (env <= 1.0e-4 || amp <= 1.0e-5)
        return base;
    float k0 = fract(float(seed & 0xFFFFu) * 0.007919) * 6.2831853;
    float k1 = fract(float((seed >> 8u) & 0xFFFFu) * 0.011317) * 6.2831853;
    float hum = phase * 18.0;
    float du = 0.62 * sin(s * 9.424778 + k0 + hum * 0.12) + 0.38 * sin(s * 21.99115 + k1 - hum * 0.25);
    float dv = 0.62 * cos(s * 10.68142 + k1 - hum * 0.14) + 0.38 * cos(s * 24.50442 + k0 + hum * 0.28);
    return base + (bu * du + bv * dv) * (amp * env);
}

void lt2_vol_effects_along(vec3 origin, vec3 dir, float dist, inout vec3 add_rad, inout float trans)
{
    uint vol_count = min(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[0], LT2_VOL_EFFECTS_MAX);
    if (vol_count == 0u || !(dist > 0.0))
        return;

    vec3 vol_rgb = vec3(0.0);
    float vol_T = 1.0;

    for (uint i = 0u; i < vol_count; ++i)
    {
        uint b = 4u + i * 20u;
        vec3 p0 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 0u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 1u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 2u]));
        float r0 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 3u]);
        vec3 p1 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 4u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 5u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 6u]));
        float r1 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 7u]);

        vec3 mid = 0.5 * (p0 + p1);
        float half_len = 0.5 * length(p1 - p0);
        float r_max = max(r0, r1);
        float r_bound = half_len * 1.35 + r_max * 3.6 + 0.18;

        vec3 to_c = mid - origin;
        float proj = dot(to_c, dir);
        if (proj + r_bound < 0.0 || proj - r_bound > dist)
            continue;
        float perp2 = dot(to_c, to_c) - proj * proj;
        if (perp2 > r_bound * r_bound)
            continue;

        uint kf = lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 16u];
        uint kind = kf & 0xFu;
        vec3 color0 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 8u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 9u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 10u]));
        float alpha0 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 11u]);
        vec3 color1 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 12u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 13u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 14u]));
        float alpha1 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 15u]);

        if (kind == LT2_VOL_KIND_CAPSULE || kind == LT2_VOL_KIND_BEAM)
        {
            float t, s, dist2;
            lt2_vol_ray_segment(origin, dir, p0, p1, t, s, dist2);
            float r = max(mix(r0, r1, s), 0.008);
            float r_halo = r * 3.4;
            if (dist2 >= r_halo * r_halo || t <= 0.01 || t - r_halo >= dist)
                continue;
            float alpha = mix(alpha0, alpha1, s);
            if (alpha <= 1.0e-4)
                continue;

            float depth_vis = smoothstep(-r * 0.8, r * 0.9, dist - t);
            float q2 = dist2 / (r * r);
            float core = exp(-q2 * 2.1);
            float halo = (0.40 * exp(-q2 * 0.42) + 0.10 / (1.0 + q2 * 0.85)) * smoothstep(11.56, 3.6, q2);
            vec3 col = max(mix(color0, color1, s), vec3(0.0));
            float peak_c = max(col.r, max(col.g, col.b));
            vec3 core_col = mix(col, vec3(peak_c * 1.12 + 0.08), core * 0.42);
            vol_rgb += vol_T * (core_col * (core * 1.30) + col * halo) * (alpha * depth_vis);
            if ((kf & LT2_VOL_FLAG_ADDITIVE) == 0u)
                vol_T *= (1.0 - clamp(core * alpha * 0.40, 0.0, 0.60));
        }
        else if (kind == LT2_VOL_KIND_SMOKE_TUBE)
        {
            float t, s, dist2;
            lt2_vol_ray_segment(origin, dir, p0, p1, t, s, dist2);
            float r = max(mix(r0, r1, s), 0.015);
            if (dist2 >= r * r * 1.96 || t <= 0.02 || t >= dist)
                continue;
            float alpha = mix(alpha0, alpha1, s);
            if (alpha <= 1.0e-4)
                continue;
            float q2 = dist2 / (r * r);
            float cov = exp(-q2 * 1.35) * alpha * 0.62 * smoothstep(0.0, r * 0.8, dist - t);
            vec3 alb = max(mix(color0, color1, s), vec3(0.04));
            vol_rgb += vol_T * (alb * vec3(0.32, 0.34, 0.38)) * cov;
            vol_T *= (1.0 - clamp(cov, 0.0, 0.85));
        }
        else if (kind == LT2_VOL_KIND_ARC)
        {
            vec3 seg = p1 - p0;
            float seg_len = length(seg);
            if (seg_len < 1.0e-4)
                continue;
            uint seed = lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 17u];
            float phase = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 18u]);
            float amp = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 19u]), 0.01);
            vec3 u_dir = seg / seg_len;
            vec3 up_ref = abs(u_dir.z) < 0.92 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
            vec3 bu = normalize(cross(u_dir, up_ref));
            vec3 bv = cross(u_dir, bu);

            float best_d2 = 1.0e30, best_t = 1.0e30, best_s = 0.0;
            vec3 prev_v = p0;
            for (int k = 1; k <= 4; ++k)
            {
                float s1 = float(k) * 0.25;
                vec3 cur_v = (k == 4) ? p1 : lt2_vol_arc_pt(p0, p1, bu, bv, s1, seed, phase, amp);
                float tk, sk, d2k;
                lt2_vol_ray_segment(origin, dir, prev_v, cur_v, tk, sk, d2k);
                if (d2k < best_d2)
                {
                    best_d2 = d2k;
                    best_t = tk;
                    best_s = (float(k - 1) + sk) * 0.25;
                }
                prev_v = cur_v;
            }
            if (best_t <= 0.02 || best_t >= dist)
                continue;
            float r = max(mix(r0, r1, best_s), 0.012);
            if (best_d2 >= r * r * 14.0)
                continue;
            float alpha = mix(alpha0, alpha1, best_s);
            if (alpha <= 1.0e-4)
                continue;
            float q2 = best_d2 / (r * r);
            float core = exp(-q2 * 2.4);
            float aura = 0.40 * exp(-q2 * 0.30) * smoothstep(14.0, 3.5, q2);
            vec3 col = max(mix(color0, color1, best_s), vec3(0.0));
            float peak_c = max(col.r, max(col.g, col.b));
            vec3 core_col = mix(col, vec3(peak_c * 1.30 + 0.20), 0.68);
            vol_rgb += vol_T * (core_col * (core * 1.75) + col * aura) * alpha;
        }
        if (vol_T <= 0.02)
            break;
    }

    if (!any(isnan(vol_rgb)) && !any(isinf(vol_rgb)))
    {
        add_rad += trans * max(vol_rgb, vec3(0.0));
        trans *= clamp(vol_T, 0.0, 1.0);
    }
}

vec4 lt2_effects_along(vec3 origin, vec3 direction, float distance)
{
    if (!(distance > 0.0))
        return vec4(0.0, 0.0, 0.0, 1.0);
    uint raw_lane_x = pass.lane[LT2_LANE_EFFECTS].x;
    uint count = raw_lane_x & 0x00FFFFFFu;
    bool has_vol = (raw_lane_x & 0x80000000u) != 0u;
    if (count == 0u && !has_vol)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec3 seen = vec3(0.0);
    float through = 1.0;

    if (count > 0u)
    {

    // the nearest layers in order (t; the layer's rgb and a as halves, a past 2 a lit one's), empty at an infinite t
    float kept_t[LT2_EFFECTS_KEPT];
    uvec2 kept[LT2_EFFECTS_KEPT];
    for (int k = 0; k < LT2_EFFECTS_KEPT; k++)
    {
        kept_t[k] = 1.0e30;
        kept[k] = uvec2(0u, packHalf2x16(vec2(0.0, 1.0)));
    }
    // and the rest, after them: their light (the lit ones' apart), the product of their shares let through, the sum
    // of what they absorb; and the nearest lit one of them
    vec3 rest_light = vec3(0.0), rest_lit = vec3(0.0);
    float rest_through = 1.0, rest_absorbed = 0.0;
#ifndef LT2_EFFECTS_NO_PROBES
    float rest_lit_t = 1.0e30;
#endif

    // (an all but opaque layer ends the walk there: the query's candidates past it culled, its own met)
    float limit = distance;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, effects, gl_RayFlagsNoneEXT, LT2_EFFECTS_MASK, origin, 0.0, direction,
        distance))
    {
        if (rayQueryGetIntersectionTypeEXT(q, false) != gl_RayQueryCandidateIntersectionAABBEXT)
            continue;
        // (a box holds a cluster's quads)
        uint first = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) * LT2_EFFECTS_CLUSTER;
        uint last = min(first + LT2_EFFECTS_CLUSTER, count);
        float opaque = limit;
        // (the run's spheres read at once, the ray tested against each: the quads it may meet, a bit each)
        uint near = 0u;
        for (uint k = 0u; k < LT2_EFFECTS_CLUSTER; k++)
        {
            uint at = min(first + k, count - 1u) * 4u;
            vec4 sphere = uintBitsToFloat(uvec4(LT2_EFFECTS_SPHERES[at], LT2_EFFECTS_SPHERES[at + 1u],
                LT2_EFFECTS_SPHERES[at + 2u], LT2_EFFECTS_SPHERES[at + 3u]));
            vec3 to = sphere.xyz - origin;
            float closest = dot(to, direction), radius = sqrt(sphere.w);
            if (first + k < last && dot(to, to) - closest * closest <= sphere.w && closest + radius >= 0.0 &&
                closest - radius <= limit)
                near |= 1u << k;
        }
        while (near != 0u)
        {
            uint quad = first + uint(findLSB(near));
            near &= near - 1u;
            float t;
            vec4 layer;
            if (!lt2_effects_hit(quad, origin, direction, 0.0, limit, t, layer))
                continue;
            if (layer.a < LT2_EFFECTS_OPAQUE || (layer.a > 1.5 && layer.a - 2.0 < LT2_EFFECTS_OPAQUE))
                opaque = min(opaque, t);
            // (into the kept ones in order, the farthest of them out; constant indices: the arrays stay in registers)
            uvec2 item = uvec2(packHalf2x16(layer.rg), packHalf2x16(layer.ba));
            for (int k = 0; k < LT2_EFFECTS_KEPT; k++)
            {
                if (t < kept_t[k])
                {
                    float swap_t = kept_t[k];
                    uvec2 swap = kept[k];
                    kept_t[k] = t;
                    kept[k] = item;
                    t = swap_t;
                    item = swap;
                }
            }
            if (t < 1.0e29)
            {
                vec2 rg = unpackHalf2x16(item.x), ba = unpackHalf2x16(item.y);
                bool lit = ba.y > 1.5;
                float through = clamp(lit ? ba.y - 2.0 : ba.y, 0.0, 1.0);
                if (lit)
                {
                    rest_lit += vec3(rg, ba.x);
#ifndef LT2_EFFECTS_NO_PROBES
                    rest_lit_t = min(rest_lit_t, t);
#endif
                }
                else
                    rest_light += vec3(rg, ba.x);
                rest_through *= through;
                rest_absorbed += 1.0 - through;
            }
        }
        // (the kept layers' cap: where the nearest LT2_EFFECTS_KEPT already let through less than LT2_EFFECTS_OPAQUE
        // together (their product: the same in any order), what lies past the farthest of them shows at most that
        // share of itself; the walk ends there, its candidates past it culled. The rest met so far past it is weighed by
        // that share as before)
        if (kept_t[LT2_EFFECTS_KEPT - 1] < opaque)
        {
            float together = 1.0;
            for (int k = 0; k < LT2_EFFECTS_KEPT; k++)
            {
                float a = unpackHalf2x16(kept[k].y).y;
                together *= clamp(a > 1.5 ? a - 2.0 : a, 0.0, 1.0);
            }
            if (together < LT2_EFFECTS_OPAQUE)
                opaque = kept_t[LT2_EFFECTS_KEPT - 1];
        }
        if (opaque < limit)
        {
            rayQueryGenerateIntersectionEXT(q, opaque);
            limit = opaque;
        }
    }

    vec3 light = vec3(1.0);
#ifndef LT2_EFFECTS_NO_PROBES
    // (the lit ones' light: the probes' still light at the nearest of them, once a ray, toward the ray's origin)
    float lit_t = rest_lit_t;
    for (int k = LT2_EFFECTS_KEPT - 1; k >= 0; k--)
        if (unpackHalf2x16(kept[k].y).y > 1.5)
            lit_t = kept_t[k];
    if (lit_t < 1.0e29)
    {
        vec3 e;
        if (lt2_probe_at(origin + direction * lit_t, -direction, e))
            light = e;
    }
#else
    // Path tracing does not populate the hybrid probe grid; keep non-emissive lit smoke/dust
    // grounded while unlit additive/emissive beams and glows remain at full intensity (vec3(1.0)).
    light = vec3(0.35);
#endif

    vec3 quad_seen = vec3(0.0);
    float quad_through = 1.0;
    for (int k = 0; k < LT2_EFFECTS_KEPT; k++)
    {
        vec2 rg = unpackHalf2x16(kept[k].x), ba = unpackHalf2x16(kept[k].y);
        bool lit = ba.y > 1.5;
        quad_seen += quad_through * vec3(rg, ba.x) * (lit ? light : vec3(1.0));
        quad_through *= clamp(lit ? ba.y - 2.0 : ba.y, 0.0, 1.0);
    }
    rest_light += rest_lit * light;
    if (rest_absorbed > 1.0e-4)
        rest_light *= (1.0 - rest_through) / rest_absorbed;
    quad_seen += quad_through * rest_light;
    quad_through *= rest_through;
    seen = quad_seen;
    through = quad_through;
    }

    if (has_vol)
        lt2_vol_effects_along(origin, direction, distance, seen, through);
    return vec4(seen, through);
}

#endif
