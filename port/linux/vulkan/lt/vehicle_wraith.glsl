#include "pt_thin_film.glsl"
// VEHICLE_WRAITH.GLSL
//
// Type-25 Assault Gun Carriage Covenant Wraith R4 physically pure procedural PBR
// finish (faithful runtime port of Astra's Wraith R4 study: r4/shape.py,
// r4/relief.py, r4/inlays.py, r4/surface.glsl).
//
// 100% procedural at runtime from the user's retail Wraith bitmaps (base sRGB +
// multipurpose gloss/self-illum); zero shipped textures.
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between:
//   - lt/material_draw.frag         (Mode 0 raster primary)
//   - lt/pt_eval_surface.glsl       (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT wavefront secondary)
//   - lt/lt2_pt_ser_model.rchit     (Mode 1/2 RT SER secondary)
//
// Family & Profile Contract (XGPU_SCENERY_FAMILY_WRAITH = 19u, profiles 0..7):
//   0 (WRAITH_PROFILE_SHINY)      : vehicles/wraith/shaders/wraith shiny
//   1 (WRAITH_PROFILE_DIFFUSE)    : vehicles/wraith/shaders/wraith diffuse
//   2 (WRAITH_PROFILE_CARAPACE)   : direct override — upper ceramic purple carapace
//   3 (WRAITH_PROFILE_RIDGE)      : direct override — warm rose lacquer center ridge
//   4 (WRAITH_PROFILE_JADE_INSET) : direct override — emerald/jade inset & 6 lights
//   5 (WRAITH_PROFILE_FLANK)      : direct override — brushed side flank & pivot collar
//   6 (WRAITH_PROFILE_ARCH)       : direct override — recessed arch liner & openings
//   7 (WRAITH_PROFILE_METAL)      : direct override — carbon underbody & cast alloy

#ifndef VEHICLE_WRAITH_GLSL
#define VEHICLE_WRAITH_GLSL

#define WRAITH_SCENERY_FAMILY       19u

#define WRAITH_PROFILE_SHINY        0
#define WRAITH_PROFILE_DIFFUSE      1
#define WRAITH_PROFILE_CARAPACE     2
#define WRAITH_PROFILE_RIDGE        3
#define WRAITH_PROFILE_JADE_INSET   4
#define WRAITH_PROFILE_FLANK        5
#define WRAITH_PROFILE_ARCH         6
#define WRAITH_PROFILE_METAL        7

float wraith_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

float wraith_step(float a, float b, float x)
{
    float t = clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Compute-safe unit U/V tangent basis from position/UV differentials.
void wraith_tangent_basis(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
                          out vec3 out_T, out vec3 out_B)
{
    float det = dux.x * duy.y - duy.x * dux.y;
    if (abs(det) > 1.0e-12)
    {
        float s = (det >= 0.0) ? 1.0 : -1.0;
        vec3 t = (dpx * duy.y - dpy * dux.y) * s;
        vec3 b = (dpy * dux.x - dpx * duy.x) * s;
        t -= face_n * dot(face_n, t);
        b -= face_n * dot(face_n, b);
        if (dot(t, t) > 1.0e-12 && dot(b, b) > 1.0e-12)
        {
            out_T = normalize(t);
            out_B = normalize(b);
            return;
        }
    }
    vec3 ref = (abs(face_n.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    out_T = normalize(cross(face_n, ref));
    out_B = cross(face_n, out_T);
}

// Deterministic hash & smooth 3D value noise (matching r4/portrait.comp, UV-anchored).
vec3 wraith_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float wraith_noise3(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    vec3 u = vec3(1.0, 0.0, 0.0);
    vec3 v = u.yxz;
    vec3 w = u.yzx;
    return mix(
        mix(mix(wraith_hash3(i).x, wraith_hash3(i + u).x, t.x),
            mix(wraith_hash3(i + v).x, wraith_hash3(i + u + v).x, t.x), t.y),
        mix(mix(wraith_hash3(i + w).x, wraith_hash3(i + w + u).x, t.x),
            mix(wraith_hash3(i + w + v).x, wraith_hash3(i + w + u + v).x, t.x), t.y),
        t.z) - 0.5;
}

float wraith_ihash3(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

// Analytical value + gradient noise (exact r4/portrait.comp cloud3).
vec4 wraith_cloud3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(wraith_ihash3(i),
                  wraith_ihash3(i + ivec3(0, 1, 0)),
                  wraith_ihash3(i + ivec3(0, 0, 1)),
                  wraith_ihash3(i + ivec3(0, 1, 1)));
    vec4 b = vec4(wraith_ihash3(i + ivec3(1, 0, 0)),
                  wraith_ihash3(i + ivec3(1, 1, 0)),
                  wraith_ihash3(i + ivec3(1, 0, 1)),
                  wraith_ihash3(i + ivec3(1, 1, 1)));
    vec4 c = mix(a, b, u.x);
    vec4 d = b - a;
    vec2 e = mix(c.xz, c.yw, u.y);
    return vec4(mix(e.x, e.y, u.z),
                6.0 * f * (1.0 - f) * vec3(
                    mix(mix(d.x, d.y, u.y), mix(d.z, d.w, u.y), u.z),
                    mix(c.y - c.x, c.w - c.z, u.z),
                    e.y - e.x));
}

// Smooth zero-mean pseudo-Gaussian 2D grain in atlas space (~unit std, matching inlays.py).
float wraith_noise2(vec2 p)
{
    vec2 q = floor(p);
    vec2 f = fract(p);
    f *= f * (3.0 - 2.0 * f);
    vec4 h = fract(vec4(q.x, q.x + 1.0, q.x, q.x + 1.0) * 0.1031 +
                   vec4(q.y, q.y, q.y + 1.0, q.y + 1.0) * 0.1797);
    h *= h + 33.33;
    h = fract(h * (h + h));
    return mix(mix(h.x, h.y, f.x), mix(h.z, h.w, f.x), f.y) - 0.5;
}

float wraith_grain2(vec2 p, vec2 off)
{
    float n0 = wraith_noise2(p + off);
    float n1 = wraith_noise2(p * 1.93 + off * 1.7 + vec2(11.3, 7.1));
    return (n0 * 0.72 + n1 * 0.28) * 3.1;
}

// 2D distance primitives in 512-unit atlas coordinates.
float wraith_seg_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 v = b - a;
    float d2 = dot(v, v);
    float w = (d2 > 1.0e-9) ? clamp(dot(p - a, v) / d2, 0.0, 1.0) : 0.0;
    return length(p - a - v * w);
}

// 4-segment quadratic Bezier distance (matches shape.py arcs to <0.1 texel).
float wraith_quad_dist4(vec2 p, vec2 a, vec2 b, vec2 c)
{
    vec2 p1 = 0.5625 * a + 0.375 * b + 0.0625 * c;
    vec2 p2 = 0.25   * a + 0.50  * b + 0.25   * c;
    vec2 p3 = 0.0625 * a + 0.375 * b + 0.5625 * c;
    float d = wraith_seg_dist(p, a, p1);
    d = min(d, wraith_seg_dist(p, p1, p2));
    d = min(d, wraith_seg_dist(p, p2, p3));
    d = min(d, wraith_seg_dist(p, p3, c));
    return d;
}

// Polygon signed distance accumulator (inlays.py convention: POSITIVE inside, NEGATIVE outside).
void wraith_poly_edge(vec2 p, vec2 a, vec2 b, inout float d2, inout float sign_in)
{
    vec2 e = b - a;
    vec2 w = p - a;
    vec2 q = w - e * clamp(dot(w, e) / max(dot(e, e), 1.0e-9), 0.0, 1.0);
    d2 = min(d2, dot(q, q));
    bvec3 cond = bvec3(p.y >= a.y, p.y < b.y, e.x * w.y > e.y * w.x);
    if (all(cond) || all(not(cond)))
        sign_in = -sign_in;
}

// ---------- Exact R4 inlays.py polygon SDFs (POSITIVE inside, NEGATIVE outside)

float wraith_jade_sdf(vec2 p)
{
    // Leaf 0
    const vec2 a0 = vec2(149.0, 165.0), a1 = vec2(186.0, 129.5), a2 = vec2(205.7, 133.3);
    const vec2 a3 = vec2(200.0, 166.0), a4 = vec2(185.0, 179.0), a5 = vec2(148.8, 171.8);
    float d2a = 1.0e9, sa = -1.0;
    wraith_poly_edge(p, a0, a1, d2a, sa);
    wraith_poly_edge(p, a1, a2, d2a, sa);
    wraith_poly_edge(p, a2, a3, d2a, sa);
    wraith_poly_edge(p, a3, a4, d2a, sa);
    wraith_poly_edge(p, a4, a5, d2a, sa);
    wraith_poly_edge(p, a5, a0, d2a, sa);
    float da = sa * sqrt(d2a);

    // Leaf 1
    const vec2 b0 = vec2(210.5, 135.6), b1 = vec2(225.6, 138.0), b2 = vec2(251.4, 173.2);
    const vec2 b3 = vec2(247.4, 194.5), b4 = vec2(210.6, 187.4), b5 = vec2(203.6, 164.6);
    float d2b = 1.0e9, sb = -1.0;
    wraith_poly_edge(p, b0, b1, d2b, sb);
    wraith_poly_edge(p, b1, b2, d2b, sb);
    wraith_poly_edge(p, b2, b3, d2b, sb);
    wraith_poly_edge(p, b3, b4, d2b, sb);
    wraith_poly_edge(p, b4, b5, d2b, sb);
    wraith_poly_edge(p, b5, b0, d2b, sb);
    float db = sb * sqrt(d2b);

    return max(da, db);
}

// Exact 19 branching etched vein paths in the two jade leaves (inlays.py lines 76-84).
float wraith_jade_grooves(vec2 p)
{
    float d = 1.0e9;
    // Leaf 0 forks (left of x = 205)
    if (p.x < 208.0)
    {
        d = min(d, wraith_seg_dist(p, vec2(151.0, 166.0), vec2(161.0, 163.0)));
        d = min(d, wraith_seg_dist(p, vec2(161.0, 163.0), vec2(171.0, 155.0)));
        d = min(d, wraith_seg_dist(p, vec2(171.0, 155.0), vec2(180.0, 154.0)));
        d = min(d, wraith_seg_dist(p, vec2(180.0, 154.0), vec2(186.0, 146.0)));
        d = min(d, wraith_seg_dist(p, vec2(186.0, 146.0), vec2(181.0, 139.0)));
        d = min(d, wraith_seg_dist(p, vec2(161.0, 163.0), vec2(165.0, 169.0)));
        d = min(d, wraith_seg_dist(p, vec2(165.0, 169.0), vec2(157.0, 174.0)));
        d = min(d, wraith_seg_dist(p, vec2(167.0, 175.0), vec2(174.0, 161.0)));
        d = min(d, wraith_seg_dist(p, vec2(174.0, 161.0), vec2(181.0, 160.0)));
        d = min(d, wraith_seg_dist(p, vec2(181.0, 160.0), vec2(186.0, 155.0)));
        d = min(d, wraith_seg_dist(p, vec2(180.0, 178.0), vec2(183.0, 166.0)));
        d = min(d, wraith_seg_dist(p, vec2(183.0, 166.0), vec2(188.0, 165.0)));
        d = min(d, wraith_seg_dist(p, vec2(188.0, 165.0), vec2(191.0, 158.0)));
        d = min(d, wraith_seg_dist(p, vec2(191.0, 158.0), vec2(196.0, 158.0)));
        d = min(d, wraith_seg_dist(p, vec2(196.0, 158.0), vec2(195.0, 165.0)));
        d = min(d, wraith_seg_dist(p, vec2(195.0, 165.0), vec2(201.0, 167.0)));
        d = min(d, wraith_seg_dist(p, vec2(193.0, 130.0), vec2(191.0, 137.0)));
        d = min(d, wraith_seg_dist(p, vec2(191.0, 137.0), vec2(195.0, 142.0)));
        d = min(d, wraith_seg_dist(p, vec2(195.0, 142.0), vec2(203.0, 136.0)));
        d = min(d, wraith_seg_dist(p, vec2(200.0, 132.0), vec2(198.0, 139.0)));
        d = min(d, wraith_seg_dist(p, vec2(198.0, 139.0), vec2(203.0, 145.0)));
        d = min(d, wraith_seg_dist(p, vec2(203.0, 145.0), vec2(190.0, 151.0)));
        d = min(d, wraith_seg_dist(p, vec2(190.0, 151.0), vec2(195.0, 157.0)));
        d = min(d, wraith_seg_dist(p, vec2(195.0, 157.0), vec2(202.0, 157.0)));
        d = min(d, wraith_seg_dist(p, vec2(174.0, 141.0), vec2(181.0, 147.0)));
        d = min(d, wraith_seg_dist(p, vec2(181.0, 147.0), vec2(178.0, 151.0)));
    }
    // Leaf 1 forks (right of x = 200)
    if (p.x > 200.0)
    {
        d = min(d, wraith_seg_dist(p, vec2(211.0, 137.0), vec2(215.0, 144.0)));
        d = min(d, wraith_seg_dist(p, vec2(215.0, 144.0), vec2(209.0, 145.0)));
        d = min(d, wraith_seg_dist(p, vec2(220.0, 136.0), vec2(224.0, 147.0)));
        d = min(d, wraith_seg_dist(p, vec2(224.0, 147.0), vec2(226.0, 150.0)));
        d = min(d, wraith_seg_dist(p, vec2(226.0, 150.0), vec2(222.0, 155.0)));
        d = min(d, wraith_seg_dist(p, vec2(222.0, 155.0), vec2(213.0, 156.0)));
        d = min(d, wraith_seg_dist(p, vec2(213.0, 156.0), vec2(213.0, 164.0)));
        d = min(d, wraith_seg_dist(p, vec2(213.0, 164.0), vec2(204.0, 164.0)));
        d = min(d, wraith_seg_dist(p, vec2(226.0, 140.0), vec2(229.0, 150.0)));
        d = min(d, wraith_seg_dist(p, vec2(229.0, 150.0), vec2(235.0, 147.0)));
        d = min(d, wraith_seg_dist(p, vec2(235.0, 152.0), vec2(231.0, 155.0)));
        d = min(d, wraith_seg_dist(p, vec2(231.0, 155.0), vec2(235.0, 160.0)));
        d = min(d, wraith_seg_dist(p, vec2(235.0, 160.0), vec2(244.0, 160.0)));
        d = min(d, wraith_seg_dist(p, vec2(206.0, 151.0), vec2(219.0, 150.0)));
        d = min(d, wraith_seg_dist(p, vec2(219.0, 150.0), vec2(222.0, 155.0)));
        d = min(d, wraith_seg_dist(p, vec2(233.0, 159.0), vec2(234.0, 165.0)));
        d = min(d, wraith_seg_dist(p, vec2(234.0, 165.0), vec2(229.0, 168.0)));
        d = min(d, wraith_seg_dist(p, vec2(229.0, 168.0), vec2(213.0, 168.0)));
        d = min(d, wraith_seg_dist(p, vec2(213.0, 168.0), vec2(206.0, 175.0)));
        d = min(d, wraith_seg_dist(p, vec2(218.0, 168.0), vec2(216.0, 174.0)));
        d = min(d, wraith_seg_dist(p, vec2(216.0, 174.0), vec2(209.0, 181.0)));
        d = min(d, wraith_seg_dist(p, vec2(226.0, 168.0), vec2(221.0, 176.0)));
        d = min(d, wraith_seg_dist(p, vec2(221.0, 176.0), vec2(216.0, 190.0)));
        d = min(d, wraith_seg_dist(p, vec2(231.0, 167.0), vec2(230.0, 177.0)));
        d = min(d, wraith_seg_dist(p, vec2(230.0, 177.0), vec2(227.0, 191.0)));
        d = min(d, wraith_seg_dist(p, vec2(235.0, 170.0), vec2(237.0, 178.0)));
        d = min(d, wraith_seg_dist(p, vec2(237.0, 178.0), vec2(241.0, 191.0)));
        d = min(d, wraith_seg_dist(p, vec2(242.0, 161.0), vec2(239.0, 168.0)));
        d = min(d, wraith_seg_dist(p, vec2(239.0, 168.0), vec2(246.0, 174.0)));
        d = min(d, wraith_seg_dist(p, vec2(246.0, 174.0), vec2(250.0, 175.0)));
        d = min(d, wraith_seg_dist(p, vec2(242.0, 171.0), vec2(244.0, 180.0)));
        d = min(d, wraith_seg_dist(p, vec2(244.0, 180.0), vec2(249.0, 182.0)));
    }
    return d;
}

float wraith_arch_outer_sdf(vec2 p)
{
    const vec2 v0 = vec2(0.0, 148.0),  v1 = vec2(23.0, 105.0), v2 = vec2(33.0, 100.0);
    const vec2 v3 = vec2(46.0, 100.0), v4 = vec2(61.0, 83.0),  v5 = vec2(63.0, 68.0);
    const vec2 v6 = vec2(105.0, 33.0), v7 = vec2(118.0, 32.0), v8 = vec2(118.0, 182.0);
    const vec2 v9 = vec2(0.0, 188.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v7, d2, s); wraith_poly_edge(p, v7, v8, d2, s);
    wraith_poly_edge(p, v8, v9, d2, s); wraith_poly_edge(p, v9, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_arch_lip_sdf(vec2 p)
{
    const vec2 v0 = vec2(8.0, 177.0),  v1 = vec2(30.0, 142.0), v2 = vec2(45.0, 117.0);
    const vec2 v3 = vec2(67.0, 96.0),  v4 = vec2(110.0, 57.0), v5 = vec2(112.0, 145.0);
    const vec2 v6 = vec2(83.0, 180.0), v7 = vec2(20.0, 190.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v7, d2, s); wraith_poly_edge(p, v7, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_arch_roll_sdf(vec2 p)
{
    const vec2 v0 = vec2(20.0, 186.0), v1 = vec2(42.0, 163.0), v2 = vec2(58.0, 154.0);
    const vec2 v3 = vec2(68.0, 149.0), v4 = vec2(79.0, 141.0), v5 = vec2(87.0, 133.0);
    const vec2 v6 = vec2(95.0, 127.0), v7 = vec2(106.0, 120.0), v8 = vec2(107.0, 176.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v7, d2, s); wraith_poly_edge(p, v7, v8, d2, s);
    wraith_poly_edge(p, v8, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_arch_opening_sdf(vec2 p, vec2 c)
{
    vec2 v0 = c + vec2(-6.0,  3.0);
    vec2 v1 = c + vec2(-3.0,  6.0);
    vec2 v2 = c + vec2( 4.0,  2.0);
    vec2 v3 = c + vec2( 6.0, -6.0);
    vec2 v4 = c + vec2( 3.0, -7.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_outer_sdf(vec2 p)
{
    const vec2 v0 = vec2(55.0, 377.0),  v1 = vec2(241.0, 377.0), v2 = vec2(312.0, 405.0);
    const vec2 v3 = vec2(384.0, 406.0), v4 = vec2(384.0, 506.0), v5 = vec2(56.0, 506.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_deck_sdf(vec2 p)
{
    const vec2 v0 = vec2(58.0, 413.0),  v1 = vec2(106.0, 417.0), v2 = vec2(209.0, 422.0);
    const vec2 v3 = vec2(309.0, 431.0), v4 = vec2(370.0, 427.0), v5 = vec2(371.0, 505.0);
    const vec2 v6 = vec2(54.0, 505.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_lower_sdf(vec2 p)
{
    const vec2 v0 = vec2(70.0, 429.0),  v1 = vec2(108.0, 432.0), v2 = vec2(201.0, 439.0);
    const vec2 v3 = vec2(286.0, 443.0), v4 = vec2(322.0, 457.0), v5 = vec2(363.0, 472.0);
    const vec2 v6 = vec2(366.0, 502.0), v7 = vec2(67.0, 502.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v7, d2, s); wraith_poly_edge(p, v7, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_cuff_sdf(vec2 p)
{
    const vec2 v0 = vec2(271.0, 465.0), v1 = vec2(265.0, 448.0), v2 = vec2(243.0, 442.0);
    const vec2 v3 = vec2(220.0, 446.0), v4 = vec2(208.0, 454.0), v5 = vec2(209.0, 482.0);
    const vec2 v6 = vec2(236.0, 492.0), v7 = vec2(265.0, 485.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v7, d2, s); wraith_poly_edge(p, v7, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_core_sdf(vec2 p)
{
    const vec2 v0 = vec2(232.0, 467.0), v1 = vec2(228.0, 452.0), v2 = vec2(214.0, 445.0);
    const vec2 v3 = vec2(200.0, 443.0), v4 = vec2(198.0, 489.0), v5 = vec2(222.0, 486.0);
    const vec2 v6 = vec2(229.0, 481.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v6, d2, s);
    wraith_poly_edge(p, v6, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_ear_sdf(vec2 p, vec2 c)
{
    vec2 v0 = c + vec2(-14.0, 11.0);
    vec2 v1 = c + vec2( -4.0, -6.0);
    vec2 v2 = c + vec2(  3.0, -6.0);
    vec2 v3 = c + vec2( 14.0, 12.0);
    vec2 v4 = c + vec2( 10.0, 21.0);
    vec2 v5 = c + vec2( -9.0, 19.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v5, d2, s); wraith_poly_edge(p, v5, v0, d2, s);
    return s * sqrt(d2);
}

float wraith_flank_plate_sdf(vec2 p, float ci, float sgn, float cj)
{
    vec2 v0 = vec2(ci - sgn * 9.0, cj - 5.0);
    vec2 v1 = vec2(ci + sgn * 6.0, cj - 3.0);
    vec2 v2 = vec2(ci + sgn * 8.0, cj);
    vec2 v3 = vec2(ci + sgn * 5.0, cj + 3.0);
    vec2 v4 = vec2(ci - sgn * 9.0, cj + 5.0);
    float d2 = 1.0e9, s = -1.0;
    wraith_poly_edge(p, v0, v1, d2, s); wraith_poly_edge(p, v1, v2, d2, s);
    wraith_poly_edge(p, v2, v3, d2, s); wraith_poly_edge(p, v3, v4, d2, s);
    wraith_poly_edge(p, v4, v0, d2, s);
    return s * sqrt(d2);
}

// ---------- Exact R4 shape.py + relief.py full-body relief channels

void wraith_add_button(vec2 p, vec2 c, float r, bool light,
                       inout float seam, inout float rim, inout float glow)
{
    float d = length(p - c);
    float outer = wraith_step(r + 0.45, r - 0.35, d);
    float inner_cut = wraith_step(r * 0.63 - 0.30, r * 0.63 + 0.35, d);
    seam = max(seam, outer * (0.09 + 0.91 * inner_cut));
    rim = max(rim, wraith_step(r * 0.71 + 0.35, r * 0.71 - 0.30, d));
    if (light)
        glow = max(glow, wraith_step(r * 0.38 + 0.32, r * 0.38 - 0.22, d));
}

// Evaluates exact R4 shape.py + relief.py (seam, recess, rim, glow, surface height).
float wraith_base_relief(vec2 p, out float out_seam, out float out_recess,
                         out float out_rim, out float out_glow)
{
    float d_std = 1.0e9;
    float seam = 0.0;
    float recess = 0.0;
    float rim = 0.0;
    float glow = 0.0;

    // Standard width 0.86 lines & quadratic arcs (shape.py lines 4-13, 17-19)
    d_std = min(d_std, wraith_seg_dist(p, vec2(193.0, 22.0), vec2(192.0, 92.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(192.0, 92.0), vec2(192.0, 140.0), vec2(116.0, 153.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(190.0, 283.0), vec2(190.0, 259.0), vec2(225.0, 259.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(225.0, 259.0), vec2(309.0, 259.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(309.0, 259.0), vec2(309.0, 238.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(309.0, 238.0), vec2(316.0, 225.0), vec2(325.0, 237.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(325.0, 237.0), vec2(325.0, 257.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(78.0, 365.0), vec2(99.0, 318.0), vec2(168.0, 318.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(168.0, 318.0), vec2(265.0, 320.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(265.0, 320.0), vec2(328.0, 320.0), vec2(387.0, 405.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(66.0, 430.0), vec2(290.0, 442.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(290.0, 442.0), vec2(310.0, 452.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(310.0, 452.0), vec2(312.0, 467.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(312.0, 467.0), vec2(260.0, 467.0)));
    d_std = min(d_std, wraith_seg_dist(p, vec2(310.0, 112.0), vec2(372.0, 112.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(310.0, 112.0), vec2(311.0, 150.0), vec2(350.0, 143.0)));
    d_std = min(d_std, wraith_quad_dist4(p, vec2(350.0, 143.0), vec2(382.0, 138.0), vec2(380.0, 181.0)));
    seam = max(seam, wraith_step(0.88, 0.25, d_std));

    // Wider lines (widths 1.30, 1.36, 1.84)
    seam = max(seam, wraith_step(1.12, 0.42, wraith_seg_dist(p, vec2(114.0, 23.0), vec2(225.0, 23.0))));
    float d_flk = min(wraith_seg_dist(p, vec2(67.0, 450.0), vec2(101.0, 490.0)),
                      wraith_seg_dist(p, vec2(101.0, 490.0), vec2(305.0, 496.0)));
    seam = max(seam, wraith_step(1.16, 0.44, d_flk));
    float d_anc = min(wraith_seg_dist(p, vec2(100.0, 449.0), vec2(145.0, 449.0)),
                      wraith_seg_dist(p, vec2(101.0, 449.0), vec2(126.0, 471.0)));
    seam = max(seam, wraith_step(1.42, 0.62, d_anc));

    // Wells: two jade windows + aft fin well (shape.py lines 20-22)
    if (p.x > 142.0 && p.x < 258.0 && p.y > 122.0 && p.y < 200.0)
    {
        float dj = wraith_jade_sdf(p);
        recess = max(recess, wraith_step(-0.45, 0.55, dj));
        seam = max(seam, wraith_step(0.95, 0.25, abs(dj)));
    }
    if (p.x > 335.0 && p.x < 376.0 && p.y > 92.0 && p.y < 140.0)
    {
        const vec2 f0 = vec2(340.0, 97.0), f1 = vec2(370.0, 97.0), f2 = vec2(369.0, 127.0);
        const vec2 f3 = vec2(358.0, 135.0), f4 = vec2(346.0, 133.0);
        float d2f = 1.0e9, sf = -1.0;
        wraith_poly_edge(p, f0, f1, d2f, sf); wraith_poly_edge(p, f1, f2, d2f, sf);
        wraith_poly_edge(p, f2, f3, d2f, sf); wraith_poly_edge(p, f3, f4, d2f, sf);
        wraith_poly_edge(p, f4, f0, d2f, sf);
        float df = sf * sqrt(d2f);
        recess = max(recess, wraith_step(-0.45, 0.55, df));
        seam = max(seam, wraith_step(0.95, 0.25, abs(df)));
    }

    // 8 flank vent wells (shape.py lines 31-32)
    if (p.x > 52.0 && p.x < 245.0 && p.y > 374.0 && p.y < 390.0)
    {
        float kx = floor((p.x - 55.0) / 24.0 + 0.5);
        float fx = clamp(55.0 + kx * 24.0, 55.0, 223.0);
        vec2 w0 = vec2(fx, 378.0), w1 = vec2(fx + 13.0, 378.0);
        vec2 w2 = vec2(fx + 11.0, 386.0), w3 = vec2(fx + 2.0, 386.0);
        float d2v = 1.0e9, sv = -1.0;
        wraith_poly_edge(p, w0, w1, d2v, sv); wraith_poly_edge(p, w1, w2, d2v, sv);
        wraith_poly_edge(p, w2, w3, d2v, sv); wraith_poly_edge(p, w3, w0, d2v, sv);
        float dv = sv * sqrt(d2v);
        recess = max(recess, wraith_step(-0.45, 0.55, dv));
        seam = max(seam, wraith_step(0.88, 0.25, abs(dv)));
    }

    // Buttons & fasteners (shape.py lines 23-30)
    if (p.x > 160.0 && p.x < 265.0 && p.y > 62.0 && p.y < 260.0)
    {
        wraith_add_button(p, vec2(175.0, 157.0), 2.09, true, seam, rim, glow);
        wraith_add_button(p, vec2(191.0, 159.0), 2.09, true, seam, rim, glow);
        wraith_add_button(p, vec2(219.0, 150.0), 2.09, true, seam, rim, glow);
        wraith_add_button(p, vec2(238.0, 168.0), 2.09, true, seam, rim, glow);
        wraith_add_button(p, vec2(229.0, 176.0), 2.09, true, seam, rim, glow);
        wraith_add_button(p, vec2(189.0,  73.0), 1.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(198.0,  70.0), 1.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(165.0, 127.0), 1.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(175.0, 135.0), 1.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(209.0, 252.0), 1.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(257.0, 253.0), 1.08, false, seam, rim, glow);
    }
    if (p.x > 305.0 && p.x < 390.0 && p.y > 104.0 && p.y < 122.0)
    {
        wraith_add_button(p, vec2(313.0, 112.0), 3.15, true, seam, rim, glow);
        wraith_add_button(p, vec2(382.0, 112.0), 3.15, true, seam, rim, glow);
        wraith_add_button(p, vec2(354.0, 114.0), 1.08, false, seam, rim, glow);
    }
    if (p.y > 438.0 && p.y < 485.0 && p.x > 90.0 && p.x < 336.0)
    {
        wraith_add_button(p, vec2(330.0, 450.0), 1.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(101.0, 449.0), 7.04, false, seam, rim, glow);
        wraith_add_button(p, vec2(145.0, 449.0), 7.04, false, seam, rim, glow);
        wraith_add_button(p, vec2(125.0, 470.0), 7.04, false, seam, rim, glow);
        wraith_add_button(p, vec2(172.0, 460.0), 2.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(172.0, 474.0), 2.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(250.0, 460.0), 2.08, false, seam, rim, glow);
        wraith_add_button(p, vec2(250.0, 474.0), 2.08, false, seam, rim, glow);
    }

    out_seam = seam;
    out_recess = recess;
    out_rim = rim;
    out_glow = glow;
    return -1.65 * seam - 1.38 * recess + 0.32 * rim;
}

// ---------- Exact R4 inlays.py region paint / cut / fastener helpers

void wraith_inlay_paint(float m, vec3 c, vec3 f, float r, float coat, float glow,
                        inout vec3 io_c, inout vec3 io_f, inout float io_r,
                        inout float io_coat, inout float io_glow)
{
    io_c += m * (c - io_c);
    io_f += m * (f * 2.0 - io_f);
    io_r += m * (r - io_r);
    io_coat += m * (coat - io_coat);
    io_glow += m * (glow - io_glow);
}

void wraith_inlay_cut(float d, float width, float mask, float depth,
                      inout vec3 io_c, inout vec3 io_f, inout float io_r,
                      inout float io_coat, inout float io_glow, inout float io_h)
{
    float mid = (1.0 - wraith_step(width * 0.44, width + 0.19, d)) * mask;
    float lt = (d - width - 0.32) / 0.27;
    float lip = exp(-(lt * lt)) * mask;
    wraith_inlay_paint(mid, vec3(0.039, 0.042, 0.062), vec3(0.019), 0.69, 0.025, 0.0,
                       io_c, io_f, io_r, io_coat, io_glow);
    wraith_inlay_paint(lip * 0.58, vec3(0.30, 0.31, 0.345), vec3(0.199), 0.32, 0.025, 0.0,
                       io_c, io_f, io_r, io_coat, io_glow);
    io_h += lip * 0.29 - mid * depth;
}

void wraith_inlay_fastener(vec2 px, vec2 c, float r, bool bright,
                           inout vec3 io_c, inout vec3 io_f, inout float io_r,
                           inout float io_coat, inout float io_glow, inout float io_h)
{
    float d = length(px - c) / r;
    if (d > 1.35)
        return;
    wraith_inlay_paint(1.0 - wraith_step(0.89, 1.08, d),
                       vec3(0.046, 0.046, 0.064), vec3(0.017), 0.65, 0.025, 0.0,
                       io_c, io_f, io_r, io_coat, io_glow);
    wraith_inlay_paint(1.0 - wraith_step(0.72, 0.85, d),
                       vec3(0.244, 0.215, 0.175), vec3(0.27, 0.24, 0.19), 0.255, 0.025, 0.0,
                       io_c, io_f, io_r, io_coat, io_glow);
    wraith_inlay_paint(1.0 - wraith_step(0.46, 0.59, d),
                       vec3(0.15, 0.17, 0.175), vec3(0.09), 0.21, 0.70, bright ? 1.0 : 0.0,
                       io_c, io_f, io_r, io_coat, io_glow);
    float dt = d / 0.36;
    io_h += -0.54 * (1.0 - wraith_step(0.88, 1.10, d))
          +  0.85 * (1.0 - wraith_step(0.55, 0.82, d))
          +  0.23 * exp(-(dt * dt));
}

// Evaluate exact R4 inlays.py::jade() at atlas texel px.
float wraith_eval_jade(vec2 px, float grain, float brush, float patch_n, float wear_n,
                       out float out_m, out vec3 out_c, out vec3 out_f,
                       out float out_r, out float out_coat, out float out_glow)
{
    out_m = 0.0;
    out_c = vec3(0.0);
    out_f = vec3(0.0);
    out_r = 0.5;
    out_coat = 0.0;
    out_glow = 0.0;
    if (px.x < 141.0 || px.x > 258.0 || px.y < 123.0 || px.y > 202.0)
        return 0.0;

    float d = wraith_jade_sdf(px);
    float m = wraith_step(-1.2, -0.52, d);
    out_m = m;
    if (m <= 0.002)
        return 0.0;

    vec3 c = vec3(0.046, 0.035, 0.072);
    vec3 f = vec3(0.031) * 2.0;
    float r = 0.53;
    float coat = 0.025;
    float glow = 0.0;
    float h = 0.0;

    wraith_inlay_paint(wraith_step(-0.6, -0.23, d),
                       vec3(0.16, 0.15, 0.162), vec3(0.119, 0.109, 0.112), 0.356, 0.025, 0.0,
                       c, f, r, coat, glow);
    wraith_inlay_paint(wraith_step(0.24, 0.61, d),
                       vec3(0.022, 0.039, 0.050), vec3(0.033), 0.40, 0.025, 0.0,
                       c, f, r, coat, glow);
    float dt0 = (d + 0.10) / 0.48;
    h = 0.23 * exp(-(dt0 * dt0)) - 0.87 * wraith_step(0.06, 1.49, d);

    float groove = wraith_jade_grooves(px);
    float core = wraith_step(0.86, 1.24, d);
    float shine = 0.71 + 0.069 * patch_n + 0.085 * wear_n + 0.24 * wraith_step(1.0, 10.0, d);
    wraith_inlay_paint(core,
                       vec3(0.106, 0.231, 0.204) * shine, vec3(0.022, 0.038, 0.035), 0.358, 0.21, 0.0,
                       c, f, r, coat, glow);
    h += core * 0.22;

    float shadow = 1.0 - wraith_step(1.0, 10.0, d);
    wraith_inlay_paint(core * shadow * 0.63,
                       vec3(0.019, 0.061, 0.063), vec3(0.025), 0.475, 0.025, 0.0,
                       c, f, r, coat, glow);
    wraith_inlay_cut(abs(d - 1.82), 0.13, core * 0.8, 0.48, c, f, r, coat, glow, h);
    h -= 0.40 * shadow * core;

    float channel = core * (1.0 - wraith_step(0.16, 0.54, groove));
    wraith_inlay_paint(channel,
                       vec3(0.03, 0.075, 0.066), vec3(0.018), 0.524, 0.025, 0.0,
                       c, f, r, coat, glow);
    float gt = (groove - 0.66) / 0.23;
    h += -0.54 * channel + 0.23 * core * exp(-(gt * gt));

    // Exact 6 milled light collars (inlays.py lines 97-99)
    const vec2 pts[6] = vec2[6](
        vec2(174.7, 156.9), vec2(190.8, 158.7), vec2(193.3, 141.8),
        vec2(219.8, 150.0), vec2(238.4, 167.6), vec2(228.5, 176.8)
    );
    for (int k = 0; k < 6; k++)
    {
        float dist_k = length(px - pts[k]);
        if (dist_k < 5.0)
        {
            wraith_inlay_fastener(px, pts[k], 1.96, true, c, f, r, coat, glow, h);
            wraith_inlay_cut(abs(dist_k - 2.86), 0.135, core * 0.57, 0.31, c, f, r, coat, glow, h);
        }
    }

    h += 0.029 * grain + 0.016 * brush;
    r += 0.015 * grain + 0.018 * brush;

    out_c = c;
    out_f = f;
    out_r = r;
    out_coat = coat;
    out_glow = glow;
    return h;
}

// Evaluate exact R4 inlays.py::arch() at atlas texel px.
float wraith_eval_arch(vec2 px, float grain, float brush, float patch_n,
                       out float out_m, out vec3 out_c, out vec3 out_f,
                       out float out_r, out float out_coat, out float out_glow)
{
    out_m = 0.0;
    out_c = vec3(0.0);
    out_f = vec3(0.0);
    out_r = 0.5;
    out_coat = 0.0;
    out_glow = 0.0;
    if (px.x < 0.0 || px.x > 120.0 || px.y < 32.0 || px.y > 190.0)
        return 0.0;

    float d = wraith_arch_outer_sdf(px);
    float m = wraith_step(-0.5, 0.14, d) * wraith_step(112.0, 109.0, px.x) * wraith_step(177.0, 170.0, px.y);
    out_m = m;
    if (m <= 0.002)
        return 0.0;

    vec3 c = vec3(0.109, 0.130, 0.160) * (0.91 + 0.053 * patch_n + 0.061 * grain);
    vec3 f = vec3(0.049, 0.064, 0.099) * 2.0;
    float r = 0.508;
    float coat = 0.025;
    float glow = 0.0;

    float edge = min(min(wraith_seg_dist(px, vec2(9.0, 177.0), vec2(29.0, 147.0)),
                         wraith_seg_dist(px, vec2(29.0, 147.0), vec2(45.0, 117.0))),
                     min(wraith_seg_dist(px, vec2(45.0, 117.0), vec2(68.0, 96.0)),
                         wraith_seg_dist(px, vec2(68.0, 96.0), vec2(110.0, 57.0))));
    wraith_inlay_paint(wraith_step(0.0, 1.0, d) * (1.0 - wraith_step(0.0, 1.2, edge)),
                       vec3(0.145, 0.157, 0.184), vec3(0.117), 0.352, 0.025, 0.0,
                       c, f, r, coat, glow);

    float lip = wraith_arch_lip_sdf(px);
    float lt = (lip + 1.4) / 0.86;
    float h = -0.65 * wraith_step(-1.35, 0.48, lip) + 0.23 * exp(-(lt * lt));
    wraith_inlay_paint(wraith_step(0.18, 0.92, lip),
                       vec3(0.065, 0.074, 0.098) * (1.0 + 0.071 * patch_n),
                       vec3(0.041), 0.644, 0.025, 0.0, c, f, r, coat, glow);
    wraith_inlay_cut(abs(lip + 0.2), 0.32, 1.0, 0.66, c, f, r, coat, glow, h);

    float rib = min(min(wraith_seg_dist(px, vec2(27.0, 167.0), vec2(47.0, 141.0)),
                        wraith_seg_dist(px, vec2(47.0, 141.0), vec2(67.0, 118.0))),
                    min(wraith_seg_dist(px, vec2(67.0, 118.0), vec2(91.0, 99.0)),
                        wraith_seg_dist(px, vec2(91.0, 99.0), vec2(109.0, 88.0))));
    wraith_inlay_paint((1.0 - wraith_step(0.3, 2.0, rib)) * 0.82,
                       vec3(0.165, 0.178, 0.195), vec3(0.139), 0.394, 0.025, 0.0,
                       c, f, r, coat, glow);
    float rt = rib / 1.8;
    h += 0.44 * exp(-(rt * rt));

    const vec2 ops[5] = vec2[5](
        vec2(34.0, 148.0), vec2(46.6, 128.0), vec2(61.6, 107.0),
        vec2(80.8, 89.0),  vec2(97.5, 74.0)
    );
    for (int k = 0; k < 5; k++)
    {
        vec2 dv = px - ops[k];
        if (dot(dv, dv) < 130.0)
        {
            float op = wraith_arch_opening_sdf(px, ops[k]);
            wraith_inlay_paint(wraith_step(-0.52, 0.46, op),
                               vec3(0.017, 0.021, 0.026), vec3(0.016), 0.739, 0.025, 0.0,
                               c, f, r, coat, glow);
            h -= 0.59 * wraith_step(-0.81, 0.62, op);
            wraith_inlay_cut(abs(op), 0.16, 1.0, 0.24, c, f, r, coat, glow, h);
        }
    }

    float vcut = min(wraith_seg_dist(px, vec2(106.0, 53.0), vec2(111.0, 96.0)),
                     wraith_seg_dist(px, vec2(111.0, 96.0), vec2(110.0, 165.0)));
    wraith_inlay_cut(vcut, 0.75, 1.0, 0.66, c, f, r, coat, glow, h);

    float roll = wraith_arch_roll_sdf(px);
    wraith_inlay_paint(wraith_step(-10.0, -3.0, roll),
                       vec3(0.135, 0.165, 0.213) * (1.0 + 0.055 * patch_n + 0.06 * grain),
                       vec3(0.049, 0.063, 0.096), 0.468, 0.025, 0.0, c, f, r, coat, glow);
    float rlt = (roll + 2.3) / 1.76;
    wraith_inlay_paint(exp(-(rlt * rlt)),
                       vec3(0.191, 0.216, 0.263) * (1.0 + 0.038 * brush),
                       vec3(0.101, 0.140, 0.174), 0.361, 0.025, 0.0, c, f, r, coat, glow);
    wraith_inlay_paint(wraith_step(-1.2, 0.43, roll),
                       vec3(0.023, 0.027, 0.039), vec3(0.020), 0.721, 0.025, 0.0,
                       c, f, r, coat, glow);
    wraith_inlay_paint(wraith_step(1.7, 5.2, roll),
                       vec3(0.069, 0.081, 0.108) * (1.0 + 0.09 * patch_n + 0.11 * grain),
                       vec3(0.035), 0.615, 0.025, 0.0, c, f, r, coat, glow);
    h -= 0.91 * wraith_step(-0.6, 0.63, roll);

    h += 0.029 * grain + 0.016 * brush;
    r += 0.015 * grain + 0.018 * brush;

    out_c = c;
    out_f = f;
    out_r = r;
    out_coat = coat;
    out_glow = glow;
    return h;
}

// Evaluate exact R4 inlays.py::flank() at atlas texel px.
float wraith_eval_flank(vec2 px, float grain, float brush, float patch_n, float wear_n,
                        out float out_m, out vec3 out_c, out vec3 out_f,
                        out float out_r, out float out_coat, out float out_glow)
{
    out_m = 0.0;
    out_c = vec3(0.0);
    out_f = vec3(0.0);
    out_r = 0.5;
    out_coat = 0.0;
    out_glow = 0.0;
    if (px.x < 32.0 || px.x > 384.0 || px.y < 362.0 || px.y > 509.0)
        return 0.0;

    float d = wraith_flank_outer_sdf(px);
    float m = wraith_step(-0.8, 0.28, d) * wraith_step(360.0, 338.0, px.x);
    out_m = m;
    if (m <= 0.002)
        return 0.0;

    float stone = 0.96 + 0.048 * patch_n + 0.03 * grain + 0.038 * brush;
    vec3 c = vec3(0.081, 0.085, 0.110) * stone;
    vec3 f = vec3(0.047, 0.047, 0.067) * 2.0;
    float r = 0.512;
    float coat = 0.025;
    float glow = 0.0;
    float h = 0.0;

    // 11 dark vent slots under the crown (inlays.py lines 143-147)
    if (px.y < 420.0)
    {
        const vec2 vents[11] = vec2[11](
            vec2( 72.0, 377.0), vec2( 99.0, 377.0), vec2(126.0, 377.0),
            vec2(152.0, 377.0), vec2(179.0, 377.0), vec2(206.0, 377.0),
            vec2(231.0, 377.0), vec2(255.0, 382.0), vec2(281.0, 392.0),
            vec2(303.0, 402.0), vec2(323.0, 405.0)
        );
        for (int k = 0; k < 11; k++)
        {
            vec2 vc = vents[k];
            if (abs(px.x - vc.x) < 14.0 && abs(px.y - (vc.y + 3.5)) < 11.0)
            {
                vec2 g0 = vc + vec2(-9.0, -1.0), g1 = vc + vec2(8.0, -1.0);
                vec2 g2 = vc + vec2( 6.0,  8.0), g3 = vc + vec2(-5.0, 8.0);
                float d2g = 1.0e9, sg = -1.0;
                wraith_poly_edge(px, g0, g1, d2g, sg); wraith_poly_edge(px, g1, g2, d2g, sg);
                wraith_poly_edge(px, g2, g3, d2g, sg); wraith_poly_edge(px, g3, g0, d2g, sg);
                float gv = sg * sqrt(d2g);
                h -= 0.72 * wraith_step(-1.2, 0.53, gv);
                wraith_inlay_paint(wraith_step(-0.48, 0.50, gv),
                                   vec3(0.014, 0.017, 0.024), vec3(0.013), 0.70, 0.025, 0.0,
                                   c, f, r, coat, glow);
                wraith_inlay_cut(abs(gv), 0.33, 1.0, 0.31, c, f, r, coat, glow, h);
            }
        }
    }

    // Stepped deck & horizontal seam cut (inlays.py lines 148-152)
    float deck = wraith_flank_deck_sdf(px);
    wraith_inlay_paint(wraith_step(-0.38, 0.75, deck),
                       vec3(0.184, 0.184, 0.212) * stone, vec3(0.113, 0.117, 0.142), 0.406, 0.025, 0.0,
                       c, f, r, coat, glow);
    h += 0.64 * wraith_step(-1.6, 1.3, deck);
    float d_dline = min(min(wraith_seg_dist(px, vec2(58.0, 413.0), vec2(106.0, 417.0)),
                            wraith_seg_dist(px, vec2(106.0, 417.0), vec2(209.0, 422.0))),
                        min(wraith_seg_dist(px, vec2(209.0, 422.0), vec2(309.0, 431.0)),
                            wraith_seg_dist(px, vec2(309.0, 431.0), vec2(370.0, 427.0))));
    wraith_inlay_cut(d_dline, 0.51, 1.0, 0.66, c, f, r, coat, glow, h);

    // Two graphite anchor ears across the reveal (inlays.py lines 154-163)
    if (px.y > 395.0 && px.y < 445.0 && px.x > 130.0 && px.x < 276.0)
    {
        const vec2 ears[2] = vec2[2](vec2(159.0, 409.0), vec2(247.0, 415.0));
        for (int k = 0; k < 2; k++)
        {
            vec2 ec = ears[k];
            if (abs(px.x - ec.x) < 28.0 && abs(px.y - (ec.y + 8.0)) < 22.0)
            {
                float ge = wraith_flank_ear_sdf(px, ec);
                h += 0.76 * wraith_step(-0.8, 0.83, ge);
                wraith_inlay_paint(wraith_step(-0.46, 0.36, ge),
                                   vec3(0.066, 0.070, 0.095) * stone, vec3(0.052), 0.415, 0.025, 0.0,
                                   c, f, r, coat, glow);
                wraith_inlay_cut(abs(ge), 0.21, 1.0, 0.66, c, f, r, coat, glow, h);
                wraith_inlay_fastener(px, ec, 4.25, false, c, f, r, coat, glow, h);
                wraith_inlay_paint(1.0 - wraith_step(1.6, 2.44, length(px - ec)),
                                   vec3(0.028, 0.030, 0.040), vec3(0.029), 0.67, 0.025, 0.0,
                                   c, f, r, coat, glow);
                float tip = min(wraith_seg_dist(px, ec + vec2(-10.0, 16.0), ec + vec2(-8.0, 19.0)),
                            min(wraith_seg_dist(px, ec + vec2(-8.0, 19.0),  ec + vec2( 8.0, 20.0)),
                                wraith_seg_dist(px, ec + vec2( 8.0, 20.0),  ec + vec2(10.0, 17.0))));
                wraith_inlay_paint(1.0 - wraith_step(0.20, 0.93, tip),
                                   vec3(0.34, 0.279, 0.225), vec3(0.26, 0.205, 0.17), 0.269, 0.025, 0.0,
                                   c, f, r, coat, glow);
                wraith_inlay_fastener(px, ec + vec2(-21.0, 4.0), 1.41, false, c, f, r, coat, glow, h);
                wraith_inlay_fastener(px, ec + vec2( 20.0, 4.0), 1.41, false, c, f, r, coat, glow, h);
            }
        }
    }

    // Lower satin shell & broken edge wear (inlays.py lines 164-174)
    float lower = wraith_flank_lower_sdf(px);
    wraith_inlay_paint(wraith_step(-0.7, 0.4, lower),
                       vec3(0.149, 0.148, 0.175) * stone, vec3(0.082, 0.085, 0.104), 0.435, 0.025, 0.0,
                       c, f, r, coat, glow);
    h += 0.53 * wraith_step(-0.7, 1.0, lower);
    wraith_inlay_cut(abs(lower), 0.39, 1.0, 0.66, c, f, r, coat, glow, h);

    float wt_l = (lower + 0.86) / 1.43;
    float wear_m = wraith_step(0.09, 0.73, wear_n + 0.53 * patch_n) * exp(-(wt_l * wt_l));
    wraith_inlay_paint(wear_m * 0.58,
                       vec3(0.25, 0.246, 0.234), vec3(0.165, 0.155, 0.144), 0.328, 0.025, 0.0,
                       c, f, r, coat, glow);
    h -= 0.042 * wear_m;

    // Casing seam cuts & 3 large 7.04r forged anchors (inlays.py lines 172-174)
    float d_cs = wraith_seg_dist(px, vec2(101.0, 449.0), vec2(145.0, 449.0));
    d_cs = min(d_cs, wraith_seg_dist(px, vec2(101.0, 449.0), vec2(125.0, 470.0)));
    d_cs = min(d_cs, wraith_seg_dist(px, vec2(265.0, 468.0), vec2(310.0, 468.0)));
    d_cs = min(d_cs, wraith_seg_dist(px, vec2(310.0, 468.0), vec2(316.0, 459.0)));
    d_cs = min(d_cs, wraith_seg_dist(px, vec2(174.0, 489.0), vec2(217.0, 501.0)));
    d_cs = min(d_cs, wraith_seg_dist(px, vec2(217.0, 501.0), vec2(250.0, 488.0)));
    wraith_inlay_cut(d_cs, 0.45, 1.0, 0.69, c, f, r, coat, glow, h);

    if (px.x > 88.0 && px.x < 160.0 && px.y > 436.0 && px.y < 484.0)
    {
        wraith_inlay_fastener(px, vec2(101.0, 449.0), 7.04, false, c, f, r, coat, glow, h);
        wraith_inlay_fastener(px, vec2(145.0, 449.0), 7.04, false, c, f, r, coat, glow, h);
        wraith_inlay_fastener(px, vec2(125.0, 470.0), 7.04, false, c, f, r, coat, glow, h);
    }

    // Tapered brushed cool-alloy aft pivot collar, crown & dark socket (inlays.py lines 176-187)
    if (px.x > 192.0 && px.x < 278.0 && px.y > 435.0 && px.y < 498.0)
    {
        float cuff = wraith_flank_cuff_sdf(px);
        float core = wraith_flank_core_sdf(px);
        float alloy_m = wraith_step(-0.48, 0.60, cuff);
        wraith_inlay_paint(alloy_m,
                           vec3(0.143, 0.161, 0.184) * (1.0 + 0.11 * brush + 0.023 * patch_n),
                           vec3(0.265, 0.318, 0.380), 0.288, 0.025, 0.0, c, f, r, coat, glow);
        float ct = (cuff - 1.37) / 1.11;
        wraith_inlay_paint(exp(-(ct * ct)),
                           vec3(0.233, 0.226, 0.218), vec3(0.398, 0.431, 0.446), 0.220, 0.025, 0.0,
                           c, f, r, coat, glow);
        wraith_inlay_cut(abs(cuff), 0.52, 1.0, 0.66, c, f, r, coat, glow, h);

        wraith_inlay_paint(wraith_step(-3.2, -2.36, core),
                           vec3(0.084, 0.093, 0.126), vec3(0.113, 0.134, 0.163), 0.408, 0.025, 0.0,
                           c, f, r, coat, glow);
        float crt = (core + 1.28) / 0.81;
        wraith_inlay_paint(exp(-(crt * crt)),
                           vec3(0.221, 0.234, 0.270), vec3(0.323, 0.374, 0.411), 0.207, 0.025, 0.0,
                           c, f, r, coat, glow);
        wraith_inlay_paint(wraith_step(-0.68, 0.27, core),
                           vec3(0.035, 0.046, 0.067), vec3(0.032), 0.581, 0.025, 0.0,
                           c, f, r, coat, glow);
        wraith_inlay_cut(abs(core), 0.35, 1.0, 0.66, c, f, r, coat, glow, h);
    }

    // 4 mounting plates & 8 polished fasteners (inlays.py lines 189-199)
    if (px.y > 448.0 && px.y < 486.0 && px.x > 152.0 && px.x < 274.0)
    {
        for (int side = 0; side < 2; side++)
        {
            float ci = (side == 0) ? 168.0 : 257.0;
            float sgn = (side == 0) ? 1.0 : -1.0;
            if (abs(px.x - ci) < 16.0)
            {
                for (int row = 0; row < 2; row++)
                {
                    float cj = (row == 0) ? 459.0 : 474.0;
                    if (abs(px.y - cj) < 10.0)
                    {
                        float gp = wraith_flank_plate_sdf(px, ci, sgn, cj);
                        wraith_inlay_paint(wraith_step(-0.5, 0.7, gp),
                                           vec3(0.057, 0.056, 0.071), vec3(0.044), 0.53, 0.025, 0.0,
                                           c, f, r, coat, glow);
                        h -= 0.42 * wraith_step(-0.6, 0.6, gp);
                        if (sgn < 0.0)
                            wraith_inlay_cut(abs(gp), 0.22, 1.0, 0.66, c, f, r, coat, glow, h);
                        wraith_inlay_fastener(px, vec2(ci - sgn * 5.0, cj), 1.89, false, c, f, r, coat, glow, h);
                        wraith_inlay_fastener(px, vec2(ci + sgn * 2.0, cj), 1.89, false, c, f, r, coat, glow, h);
                    }
                }
            }
        }
    }

    h += 0.029 * grain + 0.016 * brush;
    r += 0.015 * grain + 0.018 * brush;

    out_c = c;
    out_f = f;
    out_r = r;
    out_coat = coat;
    out_glow = glow;
    return h;
}

// Fast scalar height probe for compute-safe finite-difference tangent slopes.
float wraith_height_sample(int region_mode, vec2 px, float grain, float brush, float patch_n, float wear_n)
{
    float dm, dr, dc, dg;
    vec3 dv1, dv2;
    if (region_mode == 1)
        return wraith_eval_jade(px, grain, brush, patch_n, wear_n, dm, dv1, dv2, dr, dc, dg) * 0.51;
    if (region_mode == 2)
        return wraith_eval_arch(px, grain, brush, patch_n, dm, dv1, dv2, dr, dc, dg) * 0.51;
    if (region_mode == 3)
        return wraith_eval_flank(px, grain, brush, patch_n, wear_n, dm, dv1, dv2, dr, dc, dg) * 0.51;
    float s, rec, rm, gl;
    return wraith_base_relief(px, s, rec, rm, gl) * 0.54;
}

// ---------- Main unified Wraith R4 PBR evaluator (compute-safe + fragment-safe)
//
// Parameters (exact 1:1 match with ghost_pbr_eval):
//   quality     : 2 = primary / sharp specular (full relief slopes + micro-grain),
//                 1 = secondary diffuse/rough bounce (fast analytic PBR, no extra FD taps)
//   profile     : WRAITH_PROFILE_* (0..7 under XGPU_SCENERY_FAMILY_WRAITH = 19u)
//   uv0         : base atlas UV (raw * base_map_scale)
//   dux0, duy0  : UV screen-space differentials (footprint anti-aliasing)
//   b0_srgb     : stock Xbox vehicles/wraith/bitmaps/wraith diffuse (sRGB [0,1])
//   multi_rgb   : stock Xbox vehicles/wraith/bitmaps/wraith multipurpose (R=polish, G=self-illum)
//   base_em     : classic shader emission
//   geo_n       : unit geometric normal (world space)
//   shaded_n    : unit interpolated vertex normal (world space)
//   view_dir    : unit vector from surface toward camera/ray origin (world space)
//   T, B        : unit UV tangent / bitangent vectors (world space)
#ifndef PT_DONT_UNROLL
#define PT_DONT_UNROLL
#endif

// Compute-safe finite-difference gradient helper kept rolled when PT_DONT_UNROLL is set
// to avoid 3x inline explosion of hero SDFs and RDNA Wave32 VGPR spills.
vec2 wraith_height_grad(int region_mode, vec2 at, float eps, float grain, float brush, float patch_n, float wear_n)
{
    float h0 = 0.0, hx = 0.0, hy = 0.0;
    PT_DONT_UNROLL
    for (int k = 0; k < 3; ++k)
    {
        vec2 p = at + vec2(k == 1 ? eps : 0.0, k == 2 ? eps : 0.0);
        float hv = wraith_height_sample(region_mode, p, grain, brush, patch_n, wear_n);
        if (k == 0) h0 = hv;
        else if (k == 1) hx = hv;
        else hy = hv;
    }
    return clamp(vec2(-(hx - h0), -(hy - h0)) / eps, vec2(-0.85), vec2(0.85));
}

void wraith_pbr_eval(
    int quality,
    int profile,
    vec2 uv0,
    vec2 dux0,
    vec2 duy0,
    vec3 b0_srgb,
    vec3 multi_rgb,
    vec3 base_em,
    vec3 geo_n,
    vec3 shaded_n,
    vec3 view_dir,
    vec3 T,
    vec3 B,
    out vec3 out_diffuse,
    out vec3 out_emission,
    out vec3 out_n,
    out float out_rough,
    out vec3 out_f0,
    out vec3 out_f90)
{
    vec2 at = fract(uv0) * 512.0;
    vec3 color = clamp(b0_srgb, vec3(0.0), vec3(1.0));
    float ctl_r = clamp(multi_rgb.r, 0.0, 1.0);
    float ctl_g = clamp(multi_rgb.g, 0.0, 1.0);
    float value = dot(color, vec3(0.25, 0.60, 0.15));

    // UV-anchored deterministic 3D coordinate (zero texture swimming on moving/rotating Wraiths).
    vec3 p3 = vec3(at * (1.0 / 256.0), (at.x * 0.37 - at.y * 0.29) * (1.0 / 512.0));
    float grain   = wraith_noise3(p3 * 1590.0 * 0.25);
    float cloud   = wraith_noise3(p3 * 38.0 * 0.25);
    float patches = wraith_noise3(p3 * 143.0 * 0.25);
    vec4 fleck    = wraith_cloud3(p3 * 1224.0 * 0.25);
    vec4 peel     = wraith_cloud3(p3 * 236.0 * 0.25);
    float vein    = wraith_noise3(p3 * 28.0 * 0.25 + 0.24 * peel.x);
    float brush_s = wraith_noise3(at.x * vec3(0.064) + at.y * vec3(2.4, 1.17, 3.6));

    // Inlays.py 2D grain channels (pseudo-Gaussian ~unit std).
    float in_grain = wraith_grain2(at * 1.15, vec2(4.2, 8.7));
    float in_brush = wraith_grain2(vec2(at.x * 0.12, at.y * 1.15), vec2(8.4, 1.9));
    float in_patch = wraith_grain2(at * 0.14, vec2(2.3, 9.1));
    float in_wear  = wraith_grain2(at * 0.42, vec2(14.7, 6.2)) * 0.62 + in_grain * 0.40 + in_patch * 0.25;

    // Classify retail Wraith UV chart from (at, profile) — 99%+ exact match to islands.py.
    bool is_diffuse_part = (profile == WRAITH_PROFILE_DIFFUSE);
    bool is_top = false;
    bool is_c99 = false;
    bool is_c110 = false;
    bool is_fin = false;
    bool is_cap = false;
    bool is_shell_generic = false;
    bool is_carbon = false;
    bool is_machinery = false;

    if (profile == WRAITH_PROFILE_RIDGE)
    {
        is_top = true;
    }
    else if (profile == WRAITH_PROFILE_CARAPACE)
    {
        is_c110 = true;
    }
    else if (profile == WRAITH_PROFILE_JADE_INSET || profile == WRAITH_PROFILE_ARCH)
    {
        is_c99 = true;
    }
    else if (profile == WRAITH_PROFILE_FLANK)
    {
        is_c110 = true;
    }
    else if (profile == WRAITH_PROFILE_METAL)
    {
        is_carbon = true;
    }
    else
    {
        // Automatic UV + Part chart dispatch matching Wraith R4 surface.glsl
        if (at.x >= 395.0 && at.y < 201.0)
        {
            if (!is_diffuse_part && at.x < 459.4)
                is_top = true;       // chart 498 (raised center rose-lacquer ridge)
            // else chart 84 (mortar cast alloy)
        }
        else if (at.x >= 352.0 && at.y >= 202.0 && at.y < 231.7 && is_diffuse_part)
        {
            is_shell_generic = true; // chart 716
        }
        else if (at.x >= 353.0 && at.y >= 231.7 && at.y < 307.0)
        {
            // charts 79, 275 (cast alloy mortar base)
        }
        else if (at.x >= 384.0 && at.y >= 307.0)
        {
            if (at.x < 441.5)
                is_carbon = true;    // chart 652 (+ overlapping 767/1071 dark carbon belly)
            else if (at.x >= 465.0)
                ;                    // chart 680 (cast alloy cover)
            else if (at.y >= 470.5)
                is_machinery = true; // chart 737 (machinery)
            // else chart 751 (cast alloy)
        }
        else if (at.x >= 292.0 && at.x <= 390.0 && at.y < 186.5)
        {
            if (at.y < 92.5)
                is_carbon = true;    // chart 283 (aft vane underside)
            else
                is_fin = true;       // chart 30 (aft hover vanes + graphite insert)
        }
        else if (!is_diffuse_part && at.x < 62.0 && at.y < 41.0)
        {
            is_carbon = true;        // chart 0 (front retro underside)
        }
        else if (!is_diffuse_part && at.x >= 61.5 && at.x < 97.0 && at.y < 41.0)
        {
            // chart 12 (retro cast alloy edge)
        }
        else if (!is_diffuse_part && at.x < 62.0 && at.y >= 41.0 && at.y < 103.0)
        {
            is_cap = true;           // charts 160, 259 (front burnished violet metal caps)
        }
        else if (!is_diffuse_part && at.x >= 250.0 && at.x <= 290.5 && at.y < 38.0)
        {
            is_shell_generic = true; // chart 88
        }
        else if (!is_diffuse_part && at.x >= 22.0 && at.x <= 77.0 && at.y >= 176.0 && at.y <= 227.0)
        {
            is_shell_generic = true; // chart 434
        }
        else if (!is_diffuse_part && at.x < 66.0 && at.y >= 291.0 && at.y <= 330.0)
        {
            is_shell_generic = true; // chart 104 (hatch)
        }
        else if (at.y < 286.0)
        {
            is_c99 = true;           // chart 99 (front wing, prow, jade insets, arch interior)
        }
        else if (is_diffuse_part && ((at.x >= 346.0 && at.y >= 420.0 && at.y <= 485.0) ||
                                     (at.x < 40.0 && at.y > 427.0)))
        {
            is_carbon = true;        // chart 652 edge / bulkheads 672, 676
        }
        else
        {
            is_c110 = true;          // chart 110 (upper dorsal hull + brushed flank)
        }
    }

    // Analytic painted-seam cleanup on chart 110 (surface.glsl lines 12-21, zero texture fetches).
    if (is_c110 && at.x > 265.0 && at.x < 383.0 && at.y > 300.0 && at.y < 404.0)
    {
        float u_e = clamp((at.x - 265.0) / 122.0, 0.0, 1.0);
        float erase = (1.0 - wraith_step(7.0, 13.0, abs(at.y - (320.0 + 85.0 * u_e * u_e))))
                    * (1.0 - wraith_step(356.0, 382.0, at.x)) * wraith_step(265.0, 280.0, at.x);
        // Lift painted dark seam dips back toward clean upper ceramic purple.
        float dark_dip = wraith_step(0.24, 0.08, value);
        color = mix(color, max(color, vec3(0.21, 0.17, 0.30)), erase * dark_dip * 0.72);
        value = dot(color, vec3(0.25, 0.60, 0.15));
        ctl_r = mix(ctl_r, max(ctl_r, 0.32), erase * dark_dip * 0.65);
    }

    // Full-body base relief from shape.py + relief.py.
    float seam, recess_mask, rim, btn_glow;
    wraith_base_relief(at, seam, recess_mask, rim, btn_glow);

    // Surface classification masks (matching r4/surface.glsl lines 23-38).
    float shell = (is_shell_generic || is_c99 || is_fin || is_cap || is_top) ? 1.0 : 0.0;
    if (is_c110)
    {
        shell = (1.0 - wraith_step(375.0, 399.0, at.y))
              + wraith_step(325.0, 375.0, at.x) * wraith_step(375.0, 399.0, at.y)
                * (1.0 - wraith_step(395.0, 408.0, at.y));
    }
    if (is_c99 && at.x < 114.0 && at.y < 184.0)
        shell = wraith_step(0.016, 0.065, color.b - color.g);

    float machinery = (is_carbon || is_machinery) ? 1.0 : 0.0;
    float insert = (is_fin || is_c99) ? recess_mask : 0.0;
    float window = insert * ((at.x < 264.0) ? 1.0 : 0.0);
    float gill = recess_mask * (1.0 - insert);
    float lamp = wraith_step(0.07, 0.32, ctl_g) * wraith_step(0.11, 0.57, max(color.b, color.g));
    float glint = pow(1.0 - wraith_sat(dot(shaded_n, view_dir)), 2.0);
    float bevel = wraith_sat(rim * 0.55 + seam * 0.25);

    // Charcoal undercarriage & warmer cast-alloy covers (surface.glsl lines 38-45).
    float metal = wraith_sat(0.55 * ctl_r + 0.38 * value + 0.20 * brush_s + 0.32 * bevel);
    float raw = wraith_step(0.09, 0.42, value);
    vec3 carbon = mix(vec3(0.008, 0.009, 0.015), vec3(0.049, 0.046, 0.057), raw);
    vec3 silver = mix(vec3(0.018, 0.021, 0.030), vec3(0.095, 0.103, 0.120), raw);
    vec3 albedo = mix(mix(carbon, silver, 1.0 - machinery), pow(color, vec3(2.2)), 0.40)
                * (1.0 + 0.23 * brush_s + 0.19 * grain + 0.13 * vein);
    vec3 F = mix(vec3(0.029), vec3(0.21, 0.235, 0.26), metal);
    float rough = 0.62 - 0.29 * metal + 0.046 * brush_s + 0.068 * patches + 0.12 * machinery;
    float coatAmount = 0.0;
    vec3 emission = ctl_g * color * 1.5;

    // Colored Covenant violet-pearl carapace & chipped turquoise edge wear (surface.glsl lines 48-63).
    float warm = wraith_sat(0.16 + wraith_step(0.34, 0.51, color.r) * 0.39 + 0.29 * vein + 0.11 * cloud);
    vec3 pearl = mix(vec3(0.026, 0.017, 0.070), vec3(0.071, 0.029, 0.092), warm);
    pearl = mix(pearl, vec3(0.022, 0.056, 0.109), glint * 0.56);

    float eroded = wraith_step(0.018, 0.058, color.g - color.r + 0.027 * peel.x + 0.021 * grain)
                 * wraith_step(0.086, 0.28, color.g)
                 * (1.0 - wraith_step(0.48, 0.66, color.b));
    float mark = wraith_step(0.19, 0.62, 0.58 * bevel + 0.24 * grain + 0.32 * peel.x + 0.31 * patches);
    float abraded = wraith_sat(eroded + 0.56 * mark);
    pearl *= 1.0 + 0.055 * fleck.x + 0.14 * vein + 0.06 * patches;
    pearl = mix(pearl, vec3(0.042, 0.118, 0.114) * (0.94 + 0.44 * grain + 0.26 * vein), abraded);
    pearl = mix(pearl, pow(color, vec3(2.2)), 0.162);

    float border = 1.0 - wraith_step(0.03, 0.296, value);
    pearl *= 1.0 - 0.49 * border;

    // UV-proxied lower skirt roll-in (replaces world-unsafe p.z darkEdge/edgeRoll cleanly).
    float skirt_uv = 0.0;
    if (is_c110)
        skirt_uv = wraith_step(465.0, 500.0, at.y);
    else if (is_fin)
        skirt_uv = wraith_step(362.0, 386.0, at.x);
    else if (is_c99)
        skirt_uv = wraith_step(0.24, 0.06, value) * wraith_step(110.0, 290.0, at.x);
    pearl *= 1.0 - 0.23 * skirt_uv;

    // Per-chart material separation (surface.glsl lines 66-125).
    float polish = wraith_step(0.047, 0.64, ctl_r);
    float wing = is_c99 ? (1.0 - wraith_step(165.0, 205.0, at.y)) : 0.0;
    float prow = is_c99 ? (1.0 - wing) : 0.0;
    float cap_w = is_cap ? 1.0 : 0.0;
    float fin_w = is_fin ? 1.0 : 0.0;
    float top_w = is_top ? 1.0 : 0.0;
    float dorsal_w = is_c110 ? 1.0 : 0.0;

    // Exact quadratic forefoot outboard seam (shape.py + surface.glsl lines 77-80).
    float seamT = sqrt(clamp((192.0 - at.x) / 76.0, 0.0, 1.0));
    float arcY = 92.0 + 96.0 * seamT - 35.0 * seamT * seamT;
    float outboard = wing * wraith_step(109.0, 117.0, at.x)
                   * (1.0 - wraith_step(-0.45, 0.45, (at.y > 92.0) ? (at.y - arcY) : (at.x - 192.0)));
    float divider = is_c99 ? ((1.0 - wraith_step(19.0, 21.0, at.y)) * wraith_step(11.0, 14.0, at.y)) : 0.0;
    float seal = wraith_step(0.34, 0.74, border + 0.17 * vein + 0.07 * peel.x) * (1.0 - 0.68 * polish);

    float rcoat = 0.562 - 0.222 * polish;
    float film = 0.045 + 0.20 * polish;
    vec3 fres = mix(vec3(0.029, 0.024, 0.045), vec3(0.055, 0.044, 0.079), polish);

    // Upper dorsal cool ceramic & warm rose-lacquer center ridge (surface.glsl lines 87-91)
    pearl *= mix(vec3(1.0), vec3(0.87, 0.91, 1.06), dorsal_w);
    pearl = mix(pearl, pearl * vec3(1.23, 0.89, 0.97) + vec3(0.011, 0.002, 0.004), top_w);
    rcoat = mix(rcoat, 0.317 - 0.069 * polish, top_w);
    film  = mix(film,  0.63 + 0.16 * polish, top_w);
    fres  = mix(fres,  vec3(0.086, 0.052, 0.074), top_w);

    // Forefoot wing, satin outboard panel, dark divider gasket & prow (surface.glsl lines 94-105)
    pearl = mix(pearl, pearl * vec3(1.15, 1.19, 1.15), wing);
    rcoat = mix(rcoat, 0.563 - 0.172 * polish, wing);
    film  = mix(film,  0.022 + 0.12 * polish, wing);
    pearl = mix(pearl, pearl * vec3(0.806, 0.896, 1.16), outboard);
    fres  = mix(fres,  vec3(0.025, 0.031, 0.056), outboard);
    rcoat = mix(rcoat, 0.556 + 0.03 * peel.x, outboard);
    film *= 1.0 - 0.91 * outboard;
    pearl = mix(pearl, vec3(0.017, 0.015, 0.028), divider);
    film *= 1.0 - divider;
    rcoat = mix(rcoat, 0.724, divider);
    rcoat = mix(rcoat, 0.521 - 0.181 * polish, prow);
    film  = mix(film,  0.053 + 0.19 * polish, prow);

    // Front burnished violet metal toe caps (surface.glsl lines 106-109)
    pearl = mix(pearl, vec3(0.051, 0.019, 0.073) * (0.77 + 0.25 * vein + 0.35 * polish), cap_w);
    fres  = mix(fres,  vec3(0.136, 0.086, 0.139), cap_w);
    rcoat = mix(rcoat, 0.372 - 0.108 * polish, cap_w);
    film  = mix(film,  0.06, cap_w);

    // Aft hover vanes blue-violet enamel (surface.glsl lines 112-114)
    pearl = mix(pearl, pearl * vec3(0.78, 0.84, 1.14), fin_w);
    rcoat = mix(rcoat, 0.40 - 0.097 * polish, fin_w);
    film  = mix(film,  0.26 + 0.20 * polish, fin_w);

    // Dark rubberized lower skirt seal (surface.glsl lines 115-119)
    float skirt = max(seal * 0.67, skirt_uv * (1.0 - cap_w) * (0.82 + 0.23 * vein));
    pearl = mix(pearl, vec3(0.006, 0.006, 0.016) * (0.83 + 0.28 * peel.x + 0.22 * vein), skirt);
    fres  = mix(fres,  vec3(0.021, 0.017, 0.035), skirt);
    film *= 1.0 - skirt;
    rcoat = mix(rcoat, 0.667 + 0.065 * peel.x, skirt);

    fres += vec3(0.014, 0.052, 0.072) * glint * (1.0 - skirt);
    albedo = mix(albedo, pearl, shell);
    F = mix(F, mix(fres, vec3(0.035), abraded), shell);
    rough = mix(rough, rcoat + 0.032 * vein + 0.017 * peel.x + 0.19 * abraded, shell);
    coatAmount = shell * film * (1.0 - abraded);

    // Coarse dark graphite underbody & retro/vane undersides (surface.glsl lines 126-130)
    if (is_carbon)
    {
        albedo = carbon * (0.64 + 0.15 * grain + 0.13 * vein);
        rough = 0.725 + 0.056 * peel.x;
        coatAmount = 0.0;
        F = vec3(0.023, 0.025, 0.028);
    }

    // Articulated emerald base windows, recessed gills, warm rim studs & dark seams (lines 132-162)
    if (window > 0.001)
    {
        vec2 q = at - ((at.x < 205.0) ? vec2(190.0, 158.0) : vec2(229.0, 173.0));
        float qlen = length(q);
        float ray = abs(sin(atan(q.y, q.x) * 7.0 + 0.064 * qlen)) * qlen / 7.0;
        float rib_w = (1.0 - wraith_step(0.04, 0.46, ray)) * wraith_step(2.0, 8.0, qlen);
        float circ = 1.0 - wraith_step(0.04, 0.49, abs(qlen - 6.5));
        float line_w = max(circ, rib_w) * window;
        vec3 emerald = mix(vec3(0.004, 0.021, 0.024), vec3(0.026, 0.099, 0.081),
                           wraith_sat(0.41 + glint * 0.64 + vein * 0.18));
        emerald *= (0.53 + 0.22 * value + 0.18 * patches) * (1.0 - 0.74 * line_w);
        albedo = mix(albedo, emerald, window);
        F = mix(F, vec3(0.030, 0.049, 0.045), window);
        rough = mix(rough, 0.206 + 0.017 * peel.x + 0.24 * line_w, window);
        coatAmount = mix(coatAmount, 0.35, window);
    }

    float rec_other = gill + insert - window;
    albedo = mix(albedo, vec3(0.008, 0.009, 0.015) * (1.0 + 0.31 * patches), rec_other * 0.93);
    F = mix(F, vec3(0.023), rec_other);
    rough = mix(rough, 0.66, rec_other);
    coatAmount *= 1.0 - rec_other;

    albedo = mix(albedo, vec3(0.072, 0.061, 0.048), rim);
    F = mix(F, vec3(0.25, 0.22, 0.17), rim);
    rough = mix(rough, 0.29, rim);
    coatAmount *= 1.0 - rim;

    albedo *= 1.0 - 0.77 * seam;
    rough = mix(rough, 0.73, seam);
    F *= 1.0 - 0.61 * seam;
    coatAmount *= 1.0 - seam;

    float lens = max(lamp, btn_glow);
    emission = mix(emission, vec3(0.16, 0.73, 0.72) * 1.65, btn_glow);
    emission = mix(emission, color * 2.71, lamp);
    rough = mix(rough, 0.15, lens);

    // Base relief & micro-orange-peel/metallic-flake tangent normal perturbation (lines 163-165)
    vec3 n = shaded_n;
    vec2 base_slope = vec2(0.0);
    if (quality >= 2)
        base_slope = wraith_height_grad(0, at, 0.45, in_grain, in_brush, in_patch, in_wear);
    vec3 micro_bump = (T * base_slope.x + B * base_slope.y) * 0.82
                    - (T * peel.y + B * peel.z) * 0.009
                    - (T * fleck.y + B * fleck.z) * (0.023 - 0.016 * shell);
    n = normalize(n + (micro_bump - dot(n, micro_bump) * n) * (1.0 - lens));

    // Aft hover vane graphite insert & two relieved vertical ribs (surface.glsl lines 167-178)
    if (is_fin && insert > 0.01)
    {
        vec2 local = at - vec2(354.0, 114.0);
        float rail = (1.0 - wraith_step(0.31, 0.95, abs(abs(local.x) - 4.7)))
                   * wraith_step(-13.0, -10.0, local.y) * (1.0 - wraith_step(7.0, 10.0, local.y));
        float bead = (1.0 - wraith_step(0.28, 0.68, abs(abs(local.x) - 5.68)))
                   * (rail + 0.64 * wraith_step(-14.0, -9.0, local.y) * (1.0 - wraith_step(7.0, 10.0, local.y)));
        float rubber = clamp(rec_other * (1.0 - rim) * (1.0 - seam), 0.0, 1.0);
        albedo = mix(albedo, vec3(0.011, 0.011, 0.019) * (0.98 + 0.2 * peel.x + 0.1 * grain - 0.7 * rail + 0.83 * bead), rubber);
        F = mix(F, vec3(0.027) + 0.073 * bead, rubber);
        rough = mix(rough, 0.74 - 0.28 * bead + 0.052 * grain, rubber);
        n = normalize(n + T * (0.346 * bead * sign(local.x)) * rubber);
    }

    // ---------- Three R4 high-resolution rematerialized hero regions (surface.glsl lines 180-229)
    int hero_mode = 0;
    if ((is_c99 || profile == WRAITH_PROFILE_JADE_INSET) && at.x > 140.0 && at.x < 258.0 && at.y > 123.0 && at.y < 202.0)
        hero_mode = 1; // Paired emerald/jade glowing inset pair
    else if ((is_c99 || profile == WRAITH_PROFILE_ARCH) && at.x < 120.0 && at.y > 32.0 && at.y < 190.0)
        hero_mode = 2; // Arch recessed interior liner, inner rib & 5 openings
    else if ((is_c110 || profile == WRAITH_PROFILE_FLANK) && at.x > 32.0 && at.x < 384.0 && at.y > 362.0 && at.y < 509.0)
        hero_mode = 3; // Brushed side flank, 11 vents, 2 anchors, pivot alloy collar & mounting plates

    if (hero_mode != 0)
    {
        float m_hero = 0.0;
        vec3 tint_rgb = vec3(0.0);
        vec3 sheen_rgb = vec3(0.0);
        float sheen_a = 0.5;
        float micro_z = 0.0;
        float micro_w = 0.0;

        if (hero_mode == 1)
            wraith_eval_jade(at, in_grain, in_brush, in_patch, in_wear, m_hero, tint_rgb, sheen_rgb, sheen_a, micro_z, micro_w);
        else if (hero_mode == 2)
            wraith_eval_arch(at, in_grain, in_brush, in_patch, m_hero, tint_rgb, sheen_rgb, sheen_a, micro_z, micro_w);
        else
            wraith_eval_flank(at, in_grain, in_brush, in_patch, in_wear, m_hero, tint_rgb, sheen_rgb, sheen_a, micro_z, micro_w);

        if (m_hero > 0.002)
        {
            if (hero_mode == 1)
            {
                // Jade inset plates & bezels (surface.glsl lines 188-194)
                float jade = wraith_step(0.026, 0.075, tint_rgb.g - tint_rgb.r);
                float polishFilm = jade * (1.0 - wraith_step(0.38, 0.50, sheen_a));
                tint_rgb *= mix(vec3(1.0), vec3(0.90, 0.94, 0.92), jade);
                sheen_a = mix(sheen_a, 0.159 + 0.022 * peel.x, polishFilm);
                micro_z = mix(micro_z, 0.73, polishFilm);
                sheen_rgb = mix(sheen_rgb, vec3(0.059, 0.094, 0.091), jade);
            }
            else if (hero_mode == 2)
            {
                // Arch recessed dry graphite cavity & inner rib (surface.glsl lines 195-200)
                float cavity = wraith_step(0.392, 0.578, sheen_a);
                tint_rgb *= mix(vec3(1.05, 1.08, 1.13), vec3(0.69, 0.74, 0.80), cavity);
                sheen_a = mix(sheen_a, 0.736 + 0.055 * peel.x, cavity);
                sheen_rgb *= 1.0 - 0.43 * cavity;
                micro_z = 0.0;
            }
            else
            {
                // Brushed flank reveal, bright rail, dry liner & forged pivot alloy (lines 201-216)
                float shelf = 1.0 - wraith_step(0.337, 0.464, sheen_a);
                float liner = wraith_step(0.44, 0.53, sheen_a);
                float brightMetal = wraith_step(0.165, 0.201, tint_rgb.r) * (1.0 - liner);
                float forged = wraith_step(0.41, 0.50, sheen_rgb.b);
                vec3 steel = sheen_rgb;
                tint_rgb *= mix(vec3(1.0), vec3(0.72, 0.71, 0.76), liner);
                sheen_a = mix(sheen_a, 0.71 + 0.033 * patches, liner);
                sheen_rgb *= 1.0 - 0.47 * liner;
                sheen_a = mix(sheen_a, 0.257 + 0.038 * brush_s, brightMetal);
                sheen_rgb = mix(sheen_rgb, vec3(0.377, 0.384, 0.409), brightMetal);
                sheen_rgb *= 1.0 + 0.14 * shelf;
                sheen_rgb = mix(sheen_rgb, steel * vec3(0.284, 0.269, 0.248), forged);
                sheen_a = mix(sheen_a, 0.401 + 0.05 * brush_s, forged);
                micro_z = 0.0;
            }

            // Compute-safe finite-difference slope on the hero inlay height field
            if (quality >= 2)
            {
                float px_foot = max(length(dux0 * 512.0), length(duy0 * 512.0));
                float fade_fd = (px_foot > 1.0e-5) ? (1.0 - wraith_step(0.55, 2.4, px_foot)) : 1.0;
                if (fade_fd > 0.001)
                {
                    vec2 grad = wraith_height_grad(hero_mode, at, 0.42, in_grain, in_brush, in_patch, in_wear) * fade_fd;
                    vec3 slope2 = T * grad.x + B * grad.y;
                    vec3 raised = normalize(shaded_n + slope2 - shaded_n * dot(slope2, shaded_n));
                    n = normalize(mix(n, raised, m_hero));
                }
            }

            albedo = mix(albedo, pow(max(tint_rgb, vec3(0.0)), vec3(2.2)) * (1.0 + 0.075 * grain), m_hero);
            rough = mix(rough, sheen_a + 0.034 * grain, m_hero);
            F = mix(F, sheen_rgb * 0.5, m_hero);
            coatAmount = mix(coatAmount, micro_z, m_hero);
            emission = mix(emission, vec3(0.19, 0.74, 0.65) * micro_w * 2.2, m_hero);
        }
    }

    // Keep perturbed normal safely inside the geometric hemisphere.
    if (dot(n, geo_n) < 0.15)
        n = normalize(mix(geo_n, n, 0.5));
    if (dot(n, view_dir) < 0.035)
        n = normalize(n + view_dir * (0.035 - dot(n, view_dir)));

    // Fold dielectric clearcoat film into single-lobe PT GGX (matching vehicle_ghost.glsl).
    float coat_amt = clamp(coatAmount, 0.0, 1.0);
    float coat_r = clamp(0.12 + 0.28 * rough, 0.115, 0.32);
    float eff_rough = mix(rough, coat_r, coat_amt * 0.60);
    vec3 eff_f0 = mix(F, max(F, vec3(0.042) + 0.64 * F), coat_amt);
    vec3 eff_f90 = mix(vec3(1.0), vec3(0.84, 0.93, 1.0), clamp(shell * 0.30, 0.0, 0.32));

    if (profile==WRAITH_PROFILE_METAL && ctl_g<.04)
        eff_rough = max(eff_rough,.435);
    // Preserve any stock engine emission floor where active.
    if (ctl_g > 0.12)
        emission = max(emission, base_em);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_n = normalize(n);
    out_rough = clamp(eff_rough, 0.115, 0.96);
    out_f0 = clamp(eff_f0, vec3(0.008), vec3(0.95));
    out_f90 = eff_f90;
    float filmCoverage = shell*coat_amt*(1.-abraded)*(1.-smoothstep(.03,.16,ctl_g));
    if (filmCoverage>.005 && dot(out_emission,out_emission)<1.e-6)
        pt_thin_film_apply(out_f0,out_f90,clamp(dot(out_n,view_dir),0.,1.),386.,1.46,
                           0.72*min(filmCoverage,1.));
}

#endif // VEHICLE_WRAITH_GLSL
