#include "pt_thin_film.glsl"
// VEHICLE_BANSHEE.GLSL
//
// Type-26 GSA Covenant Banshee R3 physically pure procedural PBR finish
// (faithful runtime port of Astra's Banshee R3 study: covenant-air/r2/etch.py,
// banshee/r3/material.glsl, enamel.glsl, root.glsl, inlay.glsl, hood.glsl,
// and glass.py).
//
// 100% procedural at runtime from the user's retail Banshee bitmaps (base sRGB +
// multipurpose gloss/self-illum); zero shipped textures.
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between:
//   - lt/material_draw.frag         (Mode 0 raster primary)
//   - lt/pt_eval_surface.glsl       (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT wavefront secondary)
//   - lt/lt2_pt_ser_model.rchit     (Mode 1/2 RT SER secondary)
//
// Family & Profile Contract:
// Assigned family ID: XGPU_SCENERY_FAMILY_BANSHEE = 18u (PT_MAT_SCENERY_FAMILY_BANSHEE = 18u)
// Profiles (0..7):
//   0 (BANSHEE_PROFILE_HULL)         : vehicles/banshee/shaders/banshee (full R3 atlas finish)
//   1 (BANSHEE_PROFILE_CANOPY_GLASS) : R3 smoked laminate glass canopy + refracted top lens
//   2 (BANSHEE_PROFILE_CANOPY)       : Dedicated smoky bronze-umber canopy cap finish
//   3 (BANSHEE_PROFILE_INTAKE)       : Dark brushed Covenant alloy intake & fluted recess
//   4 (BANSHEE_PROFILE_THRUSTER)     : Heat-tarnished aft thruster fairing & glowing lightwell
//   5 (BANSHEE_PROFILE_GUN)          : Plasma cannon / fuel-rod pod gunmetal & gasket alloy
//   6 (BANSHEE_PROFILE_TRIM)         : Burnished alloy trim, wing pivot steel & rim hardware
//   7 (BANSHEE_PROFILE_BURNED)       : vehicles/banshee/shaders/banshee_burned (charred hull)

#ifndef VEHICLE_BANSHEE_GLSL
#define VEHICLE_BANSHEE_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_BANSHEE
#define PT_MAT_SCENERY_FAMILY_BANSHEE 18u
#endif
#ifndef XGPU_SCENERY_FAMILY_BANSHEE
#define XGPU_SCENERY_FAMILY_BANSHEE   18u
#endif

#define BANSHEE_PROFILE_HULL          0
#define BANSHEE_PROFILE_CANOPY_GLASS  1
#define BANSHEE_PROFILE_CANOPY        2
#define BANSHEE_PROFILE_INTAKE        3
#define BANSHEE_PROFILE_THRUSTER      4
#define BANSHEE_PROFILE_GUN           5
#define BANSHEE_PROFILE_TRIM          6
#define BANSHEE_PROFILE_BURNED        7

float banshee_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

vec3 banshee_safe_norm(vec3 v, vec3 fallback)
{
    float l2 = dot(v, v);
    return (l2 > 1.0e-12) ? (v * inversesqrt(l2)) : fallback;
}

// Compute-safe unit U/V tangent basis from position/UV differentials.
void banshee_tangent_basis(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Compute-safe edge-bevel weight estimator in [0, 1].
float banshee_edge_bevel(vec3 dpx, vec3 dpy, vec3 dnx, vec3 dny, vec3 geo_n, vec3 flat_n)
{
    float roll = smoothstep(0.04, 0.34, length(geo_n - flat_n));
    float dx2 = dot(dpx, dpx);
    float dy2 = dot(dpy, dpy);
    float k = 0.0;
    if (dx2 > 1.0e-10 && dot(dnx, dnx) < 0.75)
        k = max(k, sqrt(dot(dnx, dnx) / dx2));
    if (dy2 > 1.0e-10 && dot(dny, dny) < 0.75)
        k = max(k, sqrt(dot(dny, dny) / dy2));
    float curv_bevel = smoothstep(3.5, 26.0, k);
    return clamp(max(roll, curv_bevel * 0.88), 0.0, 1.0);
}

// ---------- Exact portrait.comp procedural 3D noise & gradient field

vec3 banshee_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

// Exact noise(vec3 p) from banshee/r3/portrait.comp (returns [-0.5, 0.5]).
float banshee_noise(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    vec3 u = vec3(1.0, 0.0, 0.0);
    vec3 v = u.yxz;
    vec3 w = u.yzx;
    return mix(
        mix(mix(banshee_hash3(i).x, banshee_hash3(i + u).x, t.x),
            mix(banshee_hash3(i + v).x, banshee_hash3(i + u + v).x, t.x), t.y),
        mix(mix(banshee_hash3(i + w).x, banshee_hash3(i + w + u).x, t.x),
            mix(banshee_hash3(i + w + v).x, banshee_hash3(i + w + u + v).x, t.x), t.y),
        t.z) - 0.5;
}

// Exact integer cell hash from portrait.comp lines 106-112 (returns [-1, 1]).
float banshee_cell_hash(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

// Exact cloud3(vec3 p) from portrait.comp lines 113-122 (value in [-1, 1] + gradient).
vec4 banshee_cloud3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(
        banshee_cell_hash(i),
        banshee_cell_hash(i + ivec3(0, 1, 0)),
        banshee_cell_hash(i + ivec3(0, 0, 1)),
        banshee_cell_hash(i + ivec3(0, 1, 1)));
    vec4 b = vec4(
        banshee_cell_hash(i + ivec3(1, 0, 0)),
        banshee_cell_hash(i + ivec3(1, 1, 0)),
        banshee_cell_hash(i + ivec3(1, 0, 1)),
        banshee_cell_hash(i + ivec3(1, 1, 1)));
    vec4 c = mix(a, b, u.x);
    vec4 d = b - a;
    vec2 e = mix(c.xz, c.yw, u.y);
    vec3 grad = 6.0 * f * (1.0 - f) * vec3(
        mix(mix(d.x, d.y, u.y), mix(d.z, d.w, u.y), u.z),
        mix(c.y - c.x, c.w - c.z, u.z),
        e.y - e.x);
    return vec4(mix(e.x, e.y, u.z), grad);
}

// ---------- Exact 2D procedural reconstruction of covenant-air/r2/etch.py
// (cuts SDF + analytical gradient, zone masks, and decal markings in 512-texel atlas space)

void banshee_seg_min(vec2 p, vec2 a, vec2 b, inout float best_d2, inout vec2 best_vec)
{
    vec2 e = b - a;
    float ee = dot(e, e);
    float w = (ee > 1.0e-9) ? clamp(dot(p - a, e) / ee, 0.0, 1.0) : 0.0;
    vec2 diff = p - (a + e * w);
    float d2 = dot(diff, diff);
    if (d2 < best_d2)
    {
        best_d2 = d2;
        best_vec = diff;
    }
}

void banshee_catmull_seg4(vec2 p, vec2 a, vec2 b, vec2 c, vec2 d,
                          inout float best_d2, inout vec2 best_vec)
{
    vec2 prev = b;
    for (int s = 1; s <= 4; s++)
    {
        float t = float(s) * 0.25;
        float t2 = t * t;
        float t3 = t2 * t;
        vec2 cur = b + 0.5 * ((c - a) * t
            + (2.0 * a - 5.0 * b + 4.0 * c - d) * t2
            + (3.0 * (b - c) - a + d) * t3);
        banshee_seg_min(p, prev, cur, best_d2, best_vec);
        prev = cur;
    }
}

void banshee_poly_edge(vec2 p, vec2 a, vec2 b, inout float d2, inout float sign_w)
{
    vec2 e = b - a;
    vec2 w = p - a;
    vec2 q = w - e * clamp(dot(w, e) / max(dot(e, e), 1.0e-9), 0.0, 1.0);
    d2 = min(d2, dot(q, q));
    bvec3 cond = bvec3(p.y >= a.y, p.y < b.y, e.x * w.y > e.y * w.x);
    if (all(cond) || all(not(cond)))
        sign_w = -sign_w;
}

float banshee_poly_cov(float d2, float sign_w)
{
    float sd = sign_w * sqrt(max(d2, 0.0));
    return 1.0 - smoothstep(-0.45, 0.45, sd);
}

// Evaluate exact Banshee cut-line SDF distance in [0, 6] and analytical 2D unit gradient.
void banshee_eval_cuts(vec2 at, out float out_dist, out vec2 out_grad)
{
    float best_d2 = 36.0;
    vec2 best_vec = vec2(0.0);

    // Band 1: Canopy / hood (y <= 176)
    if (at.y <= 176.0)
    {
        if (at.x >= 1.0 && at.x <= 484.0 && at.y >= 30.0 && at.y <= 139.0)
        {
            const vec2 k_bdy[19] = vec2[19](
                vec2(9.0, 131.0), vec2(16.0, 112.0), vec2(33.0, 93.0), vec2(55.0, 78.0),
                vec2(83.0, 64.0), vec2(116.0, 58.0), vec2(145.0, 59.0), vec2(173.0, 61.0),
                vec2(218.0, 64.0), vec2(250.0, 65.0), vec2(276.0, 62.0), vec2(313.0, 61.0),
                vec2(334.0, 65.0), vec2(356.0, 59.0), vec2(389.0, 60.0), vec2(441.0, 65.0),
                vec2(458.0, 62.0), vec2(469.0, 52.0), vec2(476.0, 38.0)
            );
            for (int i = 0; i < 18; i++)
                banshee_catmull_seg4(at, k_bdy[max(i - 1, 0)], k_bdy[i], k_bdy[i + 1], k_bdy[min(i + 2, 18)], best_d2, best_vec);
        }
        if (at.x >= 35.0 && at.x <= 174.0 && at.y >= 82.0 && at.y <= 175.0)
        {
            const vec2 k_ina[13] = vec2[13](
                vec2(43.0, 167.0), vec2(45.0, 130.0), vec2(77.0, 113.0), vec2(104.0, 94.0),
                vec2(129.0, 90.0), vec2(133.0, 94.0), vec2(132.0, 99.0), vec2(144.0, 99.0),
                vec2(145.0, 102.0), vec2(161.0, 99.0), vec2(166.0, 116.0), vec2(103.0, 138.0),
                vec2(43.0, 167.0)
            );
            for (int i = 0; i < 12; i++)
                banshee_catmull_seg4(at, k_ina[max(i - 1, 0)], k_ina[i], k_ina[i + 1], k_ina[min(i + 2, 12)], best_d2, best_vec);
        }
        if (at.x >= 214.0 && at.x <= 331.0 && at.y >= 79.0 && at.y <= 122.0)
        {
            const vec2 k_cr[6] = vec2[6](
                vec2(222.0, 114.0), vec2(236.0, 103.0), vec2(260.0, 91.0),
                vec2(278.0, 87.0), vec2(304.0, 90.0), vec2(323.0, 96.0)
            );
            for (int i = 0; i < 5; i++)
                banshee_catmull_seg4(at, k_cr[max(i - 1, 0)], k_cr[i], k_cr[i + 1], k_cr[min(i + 2, 5)], best_d2, best_vec);
        }
    }

    // Band 2: Side fairing & aft stern fins (y in [104, 286])
    if (at.y >= 104.0 && at.y <= 286.0)
    {
        if (at.x >= 356.0 && at.x <= 478.0)
        {
            const vec2 k_sw[9] = vec2[9](
                vec2(364.0, 114.0), vec2(412.0, 112.0), vec2(448.0, 127.0), vec2(465.0, 149.0),
                vec2(470.0, 170.0), vec2(441.0, 170.0), vec2(427.0, 190.0), vec2(403.0, 232.0),
                vec2(377.0, 277.0)
            );
            for (int i = 0; i < 8; i++)
                banshee_catmull_seg4(at, k_sw[max(i - 1, 0)], k_sw[i], k_sw[i + 1], k_sw[min(i + 2, 8)], best_d2, best_vec);
        }
        if (at.x >= 368.0 && at.x <= 384.0 && at.y >= 126.0 && at.y <= 285.0)
            banshee_seg_min(at, vec2(376.0, 134.0), vec2(376.0, 277.0), best_d2, best_vec);
        if (at.x >= 209.0 && at.x <= 259.0 && at.y >= 146.0 && at.y <= 214.0)
        {
            banshee_seg_min(at, vec2(217.0, 154.0), vec2(217.0, 206.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(217.0, 206.0), vec2(229.0, 206.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(229.0, 206.0), vec2(229.0, 154.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(239.0, 154.0), vec2(239.0, 206.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(239.0, 206.0), vec2(251.0, 206.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(251.0, 206.0), vec2(251.0, 154.0), best_d2, best_vec);
        }
        if (at.x >= 63.0 && at.x <= 188.0 && at.y >= 168.0 && at.y <= 248.0)
        {
            const vec2 k_sl[14] = vec2[14](
                vec2(71.0, 213.0), vec2(75.0, 198.0), vec2(100.0, 182.0), vec2(124.0, 177.0),
                vec2(161.0, 176.0), vec2(177.0, 177.0), vec2(180.0, 183.0), vec2(172.0, 197.0),
                vec2(152.0, 220.0), vec2(140.0, 229.0), vec2(136.0, 240.0), vec2(120.0, 236.0),
                vec2(74.0, 230.0), vec2(71.0, 213.0)
            );
            for (int i = 0; i < 13; i++)
                banshee_catmull_seg4(at, k_sl[max(i - 1, 0)], k_sl[i], k_sl[i + 1], k_sl[min(i + 2, 13)], best_d2, best_vec);
        }
        if (at.x >= 242.0 && at.x <= 374.0 && at.y >= 171.0 && at.y <= 232.0)
        {
            const vec2 k_sr[8] = vec2[8](
                vec2(250.0, 222.0), vec2(260.0, 208.0), vec2(295.0, 182.0), vec2(315.0, 179.0),
                vec2(366.0, 179.0), vec2(365.0, 193.0), vec2(335.0, 224.0), vec2(250.0, 222.0)
            );
            for (int i = 0; i < 7; i++)
                banshee_catmull_seg4(at, k_sr[max(i - 1, 0)], k_sr[i], k_sr[i + 1], k_sr[min(i + 2, 7)], best_d2, best_vec);
        }
        if (at.x >= 139.0 && at.x <= 308.0 && at.y >= 148.0 && at.y <= 183.0)
        {
            const vec2 k_sm[6] = vec2[6](
                vec2(147.0, 156.0), vec2(188.0, 161.0), vec2(207.0, 170.0),
                vec2(244.0, 175.0), vec2(276.0, 173.0), vec2(300.0, 160.0)
            );
            for (int i = 0; i < 5; i++)
                banshee_catmull_seg4(at, k_sm[max(i - 1, 0)], k_sm[i], k_sm[i + 1], k_sm[min(i + 2, 5)], best_d2, best_vec);
        }
        if (at.x >= 186.0 && at.x <= 219.0 && at.y >= 162.0 && at.y <= 261.0)
        {
            banshee_seg_min(at, vec2(194.0, 170.0), vec2(195.0, 232.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(195.0, 232.0), vec2(211.0, 232.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(211.0, 232.0), vec2(211.0, 253.0), best_d2, best_vec);
        }
        if (at.x >= 74.0 && at.x <= 147.0 && at.y >= 249.0 && at.y <= 279.0)
        {
            banshee_seg_min(at, vec2(82.0, 271.0), vec2(108.0, 259.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(108.0, 259.0), vec2(119.0, 257.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(119.0, 257.0), vec2(139.0, 259.0), best_d2, best_vec);
        }
    }

    // Band 3: Upper wing chart (x <= 272, y >= 305)
    if (at.x <= 272.0 && at.y >= 305.0)
    {
        if (at.x >= 10.0 && at.x <= 228.0 && at.y >= 316.0 && at.y <= 373.0)
        {
            const vec2 k_wh[9] = vec2[9](
                vec2(18.0, 329.0), vec2(18.0, 362.0), vec2(38.0, 364.0), vec2(64.0, 365.0),
                vec2(90.0, 364.0), vec2(131.0, 350.0), vec2(165.0, 336.0), vec2(195.0, 327.0),
                vec2(220.0, 324.0)
            );
            for (int i = 0; i < 8; i++)
                banshee_catmull_seg4(at, k_wh[max(i - 1, 0)], k_wh[i], k_wh[i + 1], k_wh[min(i + 2, 8)], best_d2, best_vec);
        }
        if (at.x >= 2.0 && at.x <= 257.0 && at.y >= 326.0 && at.y <= 423.0)
        {
            const vec2 k_wl[8] = vec2[8](
                vec2(10.0, 415.0), vec2(38.0, 410.0), vec2(85.0, 410.0), vec2(118.0, 400.0),
                vec2(155.0, 383.0), vec2(191.0, 363.0), vec2(219.0, 348.0), vec2(249.0, 334.0)
            );
            for (int i = 0; i < 7; i++)
                banshee_catmull_seg4(at, k_wl[max(i - 1, 0)], k_wl[i], k_wl[i + 1], k_wl[min(i + 2, 7)], best_d2, best_vec);
        }
        if (at.x >= 2.0 && at.x <= 18.0 && at.y >= 318.0 && at.y <= 435.0)
            banshee_seg_min(at, vec2(10.0, 326.0), vec2(10.0, 427.0), best_d2, best_vec);
        if (at.x >= 239.0 && at.x <= 270.0 && at.y >= 305.0 && at.y <= 337.0)
        {
            const vec2 k_ws[6] = vec2[6](
                vec2(247.0, 318.0), vec2(254.0, 313.0), vec2(262.0, 320.0),
                vec2(256.0, 329.0), vec2(248.0, 327.0), vec2(247.0, 318.0)
            );
            for (int i = 0; i < 5; i++)
                banshee_catmull_seg4(at, k_ws[max(i - 1, 0)], k_ws[i], k_ws[i + 1], k_ws[min(i + 2, 5)], best_d2, best_vec);
        }
    }

    // Band 4: Rear spar chart (x >= 122, y >= 424)
    if (at.x >= 122.0 && at.y >= 424.0)
    {
        if (at.x >= 143.0 && at.x <= 415.0 && at.y >= 424.0 && at.y <= 462.0)
        {
            const vec2 k_sh[11] = vec2[11](
                vec2(151.0, 432.0), vec2(169.0, 447.0), vec2(189.0, 439.0), vec2(217.0, 441.0),
                vec2(235.0, 439.0), vec2(255.0, 437.0), vec2(284.0, 439.0), vec2(306.0, 449.0),
                vec2(327.0, 449.0), vec2(382.0, 445.0), vec2(407.0, 454.0)
            );
            for (int i = 0; i < 10; i++)
                banshee_catmull_seg4(at, k_sh[max(i - 1, 0)], k_sh[i], k_sh[i + 1], k_sh[min(i + 2, 10)], best_d2, best_vec);
        }
        if (at.x >= 122.0 && at.x <= 183.0 && at.y >= 439.0 && at.y <= 485.0)
        {
            banshee_seg_min(at, vec2(130.0, 477.0), vec2(159.0, 454.0), best_d2, best_vec);
            banshee_seg_min(at, vec2(159.0, 454.0), vec2(175.0, 447.0), best_d2, best_vec);
        }
    }

    if (best_d2 < 36.0)
    {
        out_dist = sqrt(best_d2);
        out_grad = (best_d2 > 1.0e-6) ? (best_vec / out_dist) : vec2(0.0);
    }
    else
    {
        out_dist = 6.0;
        out_grad = vec2(0.0);
    }
}

// Evaluate exact Banshee zone masks (painted = .r, second = .g, rubber = .b)
// in painter's order from covenant-air/r2/etch.py lines 44-75.
vec3 banshee_eval_zones(vec2 at)
{
    vec3 z = vec3(0.0);

    // Band 1: Canopy / hood (y <= 188)
    if (at.y <= 188.0)
    {
        // Lacquer polygon 1
        if (at.x >= 2.0 && at.y >= 4.0)
        {
            const vec2 p1[9] = vec2[9](
                vec2(4.0, 6.0), vec2(474.0, 6.0), vec2(511.0, 62.0), vec2(511.0, 95.0),
                vec2(395.0, 113.0), vec2(316.0, 112.0), vec2(210.0, 144.0), vec2(24.0, 185.0),
                vec2(4.0, 122.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 9; i++)
                banshee_poly_edge(at, p1[i], p1[(i + 1) % 9], d2, sw);
            z = mix(z, vec3(1.0, 0.0, 0.0), banshee_poly_cov(d2, sw));
        }
        // Canopy bronze cap above boundary curve (x <= 478, y <= 134)
        if (at.x <= 478.0 && at.y <= 134.0)
        {
            const vec2 cap1[22] = vec2[22](
                vec2(9.0, 131.0), vec2(16.0, 112.0), vec2(33.0, 93.0), vec2(55.0, 78.0),
                vec2(83.0, 64.0), vec2(116.0, 58.0), vec2(145.0, 59.0), vec2(173.0, 61.0),
                vec2(218.0, 64.0), vec2(250.0, 65.0), vec2(276.0, 62.0), vec2(313.0, 61.0),
                vec2(334.0, 65.0), vec2(356.0, 59.0), vec2(389.0, 60.0), vec2(441.0, 65.0),
                vec2(458.0, 62.0), vec2(469.0, 52.0), vec2(476.0, 38.0),
                vec2(476.0, -2.0), vec2(0.0, -2.0), vec2(0.0, 132.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 22; i++)
                banshee_poly_edge(at, cap1[i], cap1[(i + 1) % 22], d2, sw);
            z = mix(z, vec3(0.0, 1.0, 0.0), banshee_poly_cov(d2, sw));
        }
        // Forward arch insetA (rubber)
        if (at.x >= 40.0 && at.x <= 170.0 && at.y >= 88.0 && at.y <= 170.0)
        {
            const vec2 ina[12] = vec2[12](
                vec2(43.0, 167.0), vec2(45.0, 130.0), vec2(77.0, 113.0), vec2(104.0, 94.0),
                vec2(129.0, 90.0), vec2(133.0, 94.0), vec2(132.0, 99.0), vec2(144.0, 99.0),
                vec2(145.0, 102.0), vec2(161.0, 99.0), vec2(166.0, 116.0), vec2(103.0, 138.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 12; i++)
                banshee_poly_edge(at, ina[i], ina[(i + 1) % 12], d2, sw);
            z = mix(z, vec3(0.0, 0.0, 1.0), banshee_poly_cov(d2, sw));
        }
    }

    // Band 2: Side fairing & aft stern fins (y in [104, 328])
    if (at.y >= 104.0 && at.y <= 328.0)
    {
        if (at.x >= 6.0 && at.x <= 486.0 && at.y >= 118.0 && at.y <= 326.0)
        {
            const vec2 p2[12] = vec2[12](
                vec2(8.0, 192.0), vec2(164.0, 143.0), vec2(250.0, 149.0), vec2(313.0, 122.0),
                vec2(427.0, 120.0), vec2(483.0, 161.0), vec2(441.0, 269.0), vec2(319.0, 279.0),
                vec2(261.0, 251.0), vec2(161.0, 253.0), vec2(46.0, 324.0), vec2(18.0, 287.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 12; i++)
                banshee_poly_edge(at, p2[i], p2[(i + 1) % 12], d2, sw);
            z = mix(z, vec3(1.0, 0.0, 0.0), banshee_poly_cov(d2, sw));
        }
        if (at.x >= 359.0 && at.x <= 512.0 && at.y >= 104.0 && at.y <= 285.0)
        {
            const vec2 cap2[13] = vec2[13](
                vec2(364.0, 114.0), vec2(412.0, 112.0), vec2(448.0, 127.0), vec2(465.0, 149.0),
                vec2(470.0, 170.0), vec2(441.0, 170.0), vec2(427.0, 190.0), vec2(403.0, 232.0),
                vec2(377.0, 277.0), vec2(433.0, 283.0), vec2(510.0, 237.0), vec2(510.0, 106.0),
                vec2(361.0, 106.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 13; i++)
                banshee_poly_edge(at, cap2[i], cap2[(i + 1) % 13], d2, sw);
            z = mix(z, vec3(0.0, 1.0, 0.0), banshee_poly_cov(d2, sw));
        }
        if (at.x >= 69.0 && at.x <= 183.0 && at.y >= 174.0 && at.y <= 243.0)
        {
            const vec2 sil[13] = vec2[13](
                vec2(71.0, 213.0), vec2(75.0, 198.0), vec2(100.0, 182.0), vec2(124.0, 177.0),
                vec2(161.0, 176.0), vec2(177.0, 177.0), vec2(180.0, 183.0), vec2(172.0, 197.0),
                vec2(152.0, 220.0), vec2(140.0, 229.0), vec2(136.0, 240.0), vec2(120.0, 236.0),
                vec2(74.0, 230.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 13; i++)
                banshee_poly_edge(at, sil[i], sil[(i + 1) % 13], d2, sw);
            z = mix(z, vec3(0.0, 0.0, 1.0), banshee_poly_cov(d2, sw));
        }
        if (at.x >= 248.0 && at.x <= 368.0 && at.y >= 177.0 && at.y <= 227.0)
        {
            const vec2 sir[7] = vec2[7](
                vec2(250.0, 222.0), vec2(260.0, 208.0), vec2(295.0, 182.0), vec2(315.0, 179.0),
                vec2(366.0, 179.0), vec2(365.0, 193.0), vec2(335.0, 224.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 7; i++)
                banshee_poly_edge(at, sir[i], sir[(i + 1) % 7], d2, sw);
            z = mix(z, vec3(0.0, 0.0, 1.0), banshee_poly_cov(d2, sw));
        }
        if (at.x >= 144.0 && at.x <= 262.0 && at.y >= 262.0 && at.y <= 310.0)
        {
            const vec2 p3[4] = vec2[4](
                vec2(149.0, 266.0), vec2(260.0, 264.0), vec2(214.0, 308.0), vec2(146.0, 295.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 4; i++)
                banshee_poly_edge(at, p3[i], p3[(i + 1) % 4], d2, sw);
            z = mix(z, vec3(1.0, 0.0, 0.0), banshee_poly_cov(d2, sw));
        }
    }

    // Band 3: Upper wing chart (x <= 290, y >= 292)
    if (at.x <= 290.0 && at.y >= 292.0)
    {
        const vec2 p4[7] = vec2[7](
            vec2(1.0, 322.0), vec2(105.0, 351.0), vec2(239.0, 295.0), vec2(282.0, 302.0),
            vec2(288.0, 327.0), vec2(49.0, 475.0), vec2(1.0, 506.0)
        );
        float d2 = 1.0e9, sw = 1.0;
        for (int i = 0; i < 7; i++)
            banshee_poly_edge(at, p4[i], p4[(i + 1) % 7], d2, sw);
        z = mix(z, vec3(1.0, 0.0, 0.0), banshee_poly_cov(d2, sw));

        if (at.x >= 245.0 && at.x <= 264.0 && at.y >= 311.0 && at.y <= 331.0)
        {
            const vec2 ws[5] = vec2[5](
                vec2(247.0, 318.0), vec2(254.0, 313.0), vec2(262.0, 320.0),
                vec2(256.0, 329.0), vec2(248.0, 327.0)
            );
            float sd2 = 1.0e9, ssw = 1.0;
            for (int i = 0; i < 5; i++)
                banshee_poly_edge(at, ws[i], ws[(i + 1) % 5], sd2, ssw);
            z = mix(z, vec3(0.0, 0.0, 1.0), banshee_poly_cov(sd2, ssw));
        }
    }

    // Band 4: Lower wing / rear spar / corner inset (y >= 368)
    if (at.y >= 368.0)
    {
        if (at.x >= 92.0 && at.x <= 443.0 && at.y >= 390.0)
        {
            const vec2 p5[10] = vec2[10](
                vec2(94.0, 511.0), vec2(167.0, 402.0), vec2(195.0, 427.0), vec2(377.0, 429.0),
                vec2(426.0, 392.0), vec2(441.0, 421.0), vec2(399.0, 484.0), vec2(314.0, 465.0),
                vec2(195.0, 461.0), vec2(143.0, 500.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 10; i++)
                banshee_poly_edge(at, p5[i], p5[(i + 1) % 10], d2, sw);
            z = mix(z, vec3(1.0, 0.0, 0.0), banshee_poly_cov(d2, sw));
        }
        if (at.x >= 441.0 && at.y <= 506.0)
        {
            const vec2 ci[5] = vec2[5](
                vec2(450.0, 380.0), vec2(508.0, 370.0), vec2(511.0, 469.0),
                vec2(480.0, 504.0), vec2(443.0, 474.0)
            );
            float d2 = 1.0e9, sw = 1.0;
            for (int i = 0; i < 5; i++)
                banshee_poly_edge(at, ci[i], ci[(i + 1) % 5], d2, sw);
            z = mix(z, vec3(0.0, 0.0, 1.0), banshee_poly_cov(d2, sw));
        }
    }

    return clamp(z, vec3(0.0), vec3(1.0));
}

float banshee_rect_cov(vec2 at, float x0, float y0, float x1, float y1)
{
    vec2 c = 0.5 * vec2(x0 + x1, y0 + y1);
    vec2 h = 0.5 * vec2(x1 - x0, y1 - y0);
    vec2 q = abs(at - c) - h;
    float d = max(q.x, q.y);
    return 1.0 - smoothstep(-0.30, 0.30, d);
}

// Exact Banshee decal glyphs from covenant-air/r2/etch.py lines 77-82.
float banshee_eval_markings(vec2 at)
{
    float m = 0.0;
    // Wing segmented glyph
    if (at.x >= 55.0 && at.x <= 81.0 && at.y >= 381.0 && at.y <= 404.0)
    {
        m = max(m, banshee_rect_cov(at, 56.0, 382.0, 63.0, 401.0));
        m = max(m, banshee_rect_cov(at, 63.0, 382.0, 80.0, 385.0));
        m = max(m, banshee_rect_cov(at, 77.0, 385.0, 80.0, 392.0));
        m = max(m, banshee_rect_cov(at, 66.0, 393.0, 73.0, 395.0));
        m = max(m, banshee_rect_cov(at, 66.0, 396.0, 80.0, 398.0));
        m = max(m, banshee_rect_cov(at, 71.0, 401.0, 80.0, 403.0));
    }
    // Aft fairing crescent emblem
    if (at.x >= 453.0 && at.x <= 493.0 && at.y >= 187.0 && at.y <= 215.0)
    {
        vec2 eo = (at - vec2(473.0, 202.5)) / vec2(19.0, 11.5);
        vec2 ei = (at - vec2(472.0, 200.0)) / vec2(15.0, 8.0);
        float outer_e = 1.0 - smoothstep(0.95, 1.05, length(eo));
        float inner_e = 1.0 - smoothstep(0.95, 1.05, length(ei));
        m = max(m, outer_e * (1.0 - inner_e));
        m = max(m, banshee_rect_cov(at, 468.0, 196.0, 483.0, 198.0));
        m = max(m, banshee_rect_cov(at, 463.0, 201.0, 475.0, 203.0));
        m = max(m, banshee_rect_cov(at, 485.0, 188.0, 488.0, 191.0));
    }
    return m;
}

// ---------- Main extended evaluator (exact Banshee R3 + profiles 0..7)

void banshee_pbr_eval_ex(
    int quality,
    int profile,
    bool has_local,
    vec3 local_pos,
    mat3 local_to_world,
    vec2 uv0,
    vec2 dux0,
    vec2 duy0,
    vec3 b0_srgb,
    vec3 multi_rgb,
    vec3 base_em,
    vec3 geo_n,
    vec3 shaded_n,
    vec3 view_dir,
    vec3 T_in,
    vec3 B_in,
    float bevel_in,
    out vec3 out_diffuse,
    out vec3 out_emission,
    out vec3 out_n,
    out float out_rough,
    out vec3 out_f0,
    out vec3 out_f90)
{
    vec2 at = fract(uv0) * 512.0;
    vec3 color = clamp(b0_srgb, vec3(0.0), vec3(1.0));
    vec3 mask = clamp(multi_rgb, vec3(0.0), vec3(1.0));

    vec3 gn = banshee_safe_norm(geo_n, vec3(0.0, 0.0, 1.0));
    vec3 n = banshee_safe_norm(shaded_n, gn);
    if (dot(n, gn) < 0.0)
        n = gn;
    vec3 v = banshee_safe_norm(view_dir, n);

    vec3 T = T_in;
    vec3 B = B_in;
    if (dot(T, T) < 1.0e-6 || dot(B, B) < 1.0e-6)
    {
        vec3 ref = (abs(gn.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
        T = normalize(cross(gn, ref));
        B = cross(gn, T);
    }
    else
    {
        T = banshee_safe_norm(T - n * dot(n, T), vec3(1.0, 0.0, 0.0));
        B = banshee_safe_norm(B - n * dot(n, B), vec3(0.0, 1.0, 0.0));
    }

    // UV-anchored deterministic pseudo-local fallback when caller lacks vehicle-local coordinates
    // (zero texture swimming on a flying Banshee in Mode 0 raster).
    vec3 p = has_local
        ? local_pos
        : vec3(fract(uv0.x) * 1.45 - 0.72, fract(uv0.y) * 1.45 - 0.72, (fract(uv0.x) + fract(uv0.y)) * 0.35 + 0.35);

    // Optional pixel footprint fade to suppress sub-pixel moire on fine hardware at distance.
    float px_foot = max(length(dux0 * 512.0), length(duy0 * 512.0));
    float detail_aa = (px_foot > 1.0e-5) ? (1.0 - smoothstep(1.2, 5.5, px_foot)) : 1.0;

    float bevel = clamp(bevel_in, 0.0, 1.0);
    float facing = banshee_sat(dot(n, v));
    float edge = pow(1.0 - facing, 2.0);

    // Exact multi-scale 3D noise & gradient fields (portrait.comp lines 147, 167-169).
    float grain = banshee_noise(p * 1590.0);
    float cloud = banshee_noise(p * 38.0);
    float patches = banshee_noise(p * 143.0);
    vec4 field = banshee_cloud3(p * 216.0);
    vec4 tooth = (quality >= 2) ? banshee_cloud3(p * 1010.0) : vec4(grain * 0.5, vec3(0.0));
    float oxide = 0.42 * grain + 0.26 * patches + 0.46 * field.x + 0.51 * cloud;

    // Evaluate procedural etch.py cuts, zones, and decal markings.
    float line = 6.0;
    vec2 cut_grad = vec2(0.0);
    if (quality >= 1)
        banshee_eval_cuts(at, line, cut_grad);
    vec3 zones = banshee_eval_zones(at);
    float markings = (quality >= 1) ? banshee_eval_markings(at) : 0.0;

    // Profile-specific zone overrides for isolated component profiles (2..6).
    if (profile == BANSHEE_PROFILE_CANOPY)
        zones = vec3(0.0, 1.0, 0.0);
    else if (profile == BANSHEE_PROFILE_INTAKE)
        zones = vec3(0.0, 0.0, 0.35);
    else if (profile == BANSHEE_PROFILE_THRUSTER)
        zones = vec3(0.0, 0.85, 0.0);
    else if (profile == BANSHEE_PROFILE_GUN)
        zones = vec3(0.0, 0.0, 0.45);
    else if (profile == BANSHEE_PROFILE_TRIM)
        zones = vec3(0.0, 0.0, 0.0);

    float valley = (1.0 - smoothstep(0.10, 0.52, line)) * detail_aa;
    float roll = exp(-pow(abs(line - 0.58) / 0.265, 2.0)) * detail_aa;
    vec3 direction = cut_grad.x * T + cut_grad.y * B;
    float scuffed = smoothstep(0.28, 0.69, oxide + 0.3 * bevel);
    float wear = banshee_sat((bevel * 0.33 + 0.31 * roll) * scuffed);

    // Base retail conversion & opaque interior Covenant alloy substrate (material.glsl lines 3-31).
    vec3 albedo = pow(color, vec3(2.2));
    float luma = dot(color, vec3(0.26, 0.60, 0.14));
    float deep = 1.0 - smoothstep(0.04, 0.178, luma);
    float bright = smoothstep(0.21, 0.54, luma);
    float brush = banshee_noise(vec3(at.x * 2.56, at.y * 0.096, 0.12));
    float rim = banshee_sat(0.82 * bright + 0.44 * mask.r);
    albedo = mix(clamp(albedo, vec3(0.002), vec3(0.12)), vec3(0.054, 0.048, 0.061), 0.32 * (1.0 - deep));
    albedo *= 1.0 + 0.12 * oxide + 0.32 * brush;
    vec3 F = mix(mix(vec3(0.046, 0.041, 0.058), vec3(0.249, 0.240, 0.273), rim), vec3(0.019), deep);
    float rough = mix(0.51 - 0.22 * rim + 0.065 * brush, 0.68 + 0.081 * grain, deep);
    float coatAmount = 0.0;

    float painted = zones.r;
    float second = zones.g;
    float rubber = zones.b;
    float lacquer = banshee_sat(painted + second);

    // Iridescent Covenant plum/violet enamel & smoked-bronze canopy lacquer (enamel.glsl / material.glsl 37-76).
    if (lacquer > 0.001)
    {
        vec3 pt = p * vec3(11.0, 24.0, 16.0);
        float stain = banshee_cloud3(pt).x + 0.41 * banshee_cloud3(pt * 2.6).x
            + ((quality >= 2) ? (0.236 * banshee_cloud3(pt * 7.0).x) : 0.0);
        float salt = smoothstep(0.16, 0.83, field.x * 0.67 + tooth.x * 0.51 + stain * 0.44);
        float speck = smoothstep(0.32, 0.93, tooth.x + 0.61 * field.x + stain * 0.55);
        float tarnish = smoothstep(-0.55, 0.64, stain + 0.36 * oxide);
        float shoulder = smoothstep(0.15, 0.74, mask.r);
        float pigment = smoothstep(0.014, 0.089, color.b - color.r + 0.013);

        float plume = banshee_noise(p * vec3(34.0, 105.0, 90.0));
        float wing = step(293.0, at.y);
        float under = 1.0 - smoothstep(0.051, 0.243, mask.r);
        float plum = (1.0 - second) * mix(0.31, 1.0, pigment);
        vec3 purple = mix(vec3(0.014, 0.009, 0.016), vec3(0.029, 0.012, 0.043), plum);
        vec3 blue = vec3(0.014, 0.019, 0.039);
        vec3 bronze = mix(vec3(0.014, 0.012, 0.014), vec3(0.032, 0.016, 0.012), tarnish);
        bronze += vec3(0.019, 0.004, 0.001) * salt * (0.29 + 0.71 * tarnish);
        vec3 enamel = mix(purple, bronze, second);
        enamel *= 1.0 + 0.10 * cloud + 0.16 * field.x + 0.11 * plume;

        // Wing smoked-edge cobalt blue fade below the plum coat.
        float dxw = at.x - 70.0;
        float sweep = at.y - (410.0 - 0.115 * dxw - 0.00188 * dxw * dxw);
        float fade = wing * smoothstep(-7.0, 12.0, sweep) * float(at.x < 286.0 && at.y < 453.0);
        float heat = smoothstep(-0.11, 0.7, stain + oxide * 0.39 + plume * 0.38);
        enamel = mix(enamel, blue, fade * 0.48 + edge * 0.14);
        enamel += vec3(0.015, 0.016, 0.046) * speck * plum * (0.25 + 0.8 * heat);
        enamel *= 1.0 - 0.47 * under - 0.21 * fade;

        vec3 pearly = mix(vec3(0.030, 0.018, 0.043), vec3(0.051, 0.036, 0.029), second);
        pearly += mix(vec3(0.021, 0.043, 0.073), vec3(0.052, 0.019, 0.008), second) * salt;
        pearly = mix(pearly, vec3(0.038, 0.068, 0.113), banshee_sat(0.34 * edge + 0.18 * fade + 0.17 * heat));
        pearly *= 0.71 + 0.45 * shoulder;

        albedo = mix(albedo, enamel, lacquer);
        rough = mix(rough, 0.409 - 0.081 * shoulder + 0.037 * field.x + 0.048 * stain + 0.017 * grain, lacquer);
        F = mix(F, pearly, lacquer);
        coatAmount = lacquer * (0.31 + 0.36 * shoulder) * (1.0 - 0.72 * wear);
    }

    // Optional smoked dielectric laminate canopy (banshee/r3/glass.py lines 4-16).
    if (profile == BANSHEE_PROFILE_CANOPY_GLASS && second > 0.0 && at.y < 135.0)
    {
        float glazed = second * (1.0 - rubber) * (1.0 - wear);
        vec3 inward = refract(-v, n, 1.0 / 1.485);
        float cosine = max(0.25, -dot(n, inward));
        vec3 filterRGB = exp(-vec3(0.159, 0.285, 0.362) * 2.0 / cosine);
        albedo = mix(albedo, vec3(0.058, 0.029, 0.025) * filterRGB * (1.0 + 0.16 * cloud + 0.13 * oxide), glazed);
        F = mix(F, vec3(0.078, 0.056, 0.043) * filterRGB, glazed);
        rough = mix(rough, 0.429 + 0.053 * oxide, glazed);
        coatAmount = mix(coatAmount, 0.975, glazed);
    }

    // Dark rubberized insets & gaskets (material.glsl lines 85-87).
    rough = mix(rough, 0.725 + 0.062 * patches, rubber * 0.72);
    F = mix(F, vec3(0.027), rubber * 0.71);
    albedo = mix(albedo, vec3(0.014, 0.016, 0.023) * (1.0 + 0.29 * tooth.x + 0.10 * patches), rubber * 0.42);

    float glow = mask.g;
    vec3 emission = max(base_em, glow * color * 2.1);

    // Unified atlas hardware, recesses, markings, lens, pivot, sill & hood (profiles 0, 1, 7).
    bool use_atlas_details = (profile == BANSHEE_PROFILE_HULL ||
                              profile == BANSHEE_PROFILE_CANOPY_GLASS ||
                              profile == BANSHEE_PROFILE_BURNED);

    if (use_atlas_details)
    {
        if (quality >= 2)
        {
            // Canopy rim fasteners (material.glsl lines 91-102)
            if (at.y < 127.0 && at.x < 469.0)
            {
                float dotD = length((at - vec2(158.0, 51.0)) * vec2(0.85, 1.0));
                dotD = min(dotD, length(at - vec2(281.6, 59.6)));
                dotD = min(dotD, length(at - vec2(54.0, 77.0)));
                float stud = (1.0 - smoothstep(1.7, 2.05, dotD)) * detail_aa;
                float core = 1.0 - smoothstep(0.7, 1.46, dotD);
                albedo = mix(albedo, vec3(0.008) + vec3(0.058, 0.044, 0.027) * core, stud);
                F = mix(F, vec3(0.025) + vec3(0.276, 0.227, 0.195) * core, stud);
                rough = mix(rough, 0.54 - 0.29 * core, stud);
                coatAmount *= 1.0 - stud;
            }
            // Wing service spot (material.glsl lines 103-112)
            float spot = length((at - vec2(253.0, 323.0)) * vec2(0.9, 1.0));
            if (spot < 7.0)
            {
                float ellipse = (1.0 - smoothstep(4.83, 6.36, spot)) * detail_aa;
                float guard = 1.0 - smoothstep(0.4, 0.87, abs(spot - 3.74));
                float dark = 1.0 - smoothstep(2.34, 3.1, spot);
                albedo = mix(albedo, vec3(0.021, 0.02, 0.023) * (1.0 - 0.86 * dark), ellipse);
                rough = mix(rough, 0.48 - 0.18 * guard, ellipse);
                coatAmount *= 1.0 - ellipse;
                F = mix(F, vec3(0.038) + vec3(0.12) * guard, ellipse);
            }
            // Elliptical fluted recess above paired aft insignia (material.glsl lines 114-129)
            if (at.x > 393.0 && at.x < 465.0 && at.y > 121.0 && at.y < 166.0)
            {
                vec2 x = at - vec2(401.0, 168.0);
                float radius = length(x * vec2(0.72, 1.0));
                float d = max(max(abs(radius - 33.4) - 5.1, -3.45 - x.x), x.y + 7.1);
                float opening = (1.0 - smoothstep(-0.51, 0.15, d)) * detail_aa;
                float rim_f = exp(-pow(abs(d - 0.57) / 0.41, 2.0)) * detail_aa;
                float inside = 1.0 - smoothstep(-1.46, -0.7, d);
                float flutes = cos(63.0 * atan(x.x, -x.y));
                albedo = mix(albedo, vec3(0.011, 0.012, 0.016) * (1.0 + 0.28 * flutes + 0.28 * field.x), opening);
                F = mix(F, mix(vec3(0.084, 0.091, 0.107), vec3(0.019), inside), opening);
                F += vec3(0.054) * rim_f;
                rough = mix(rough, 0.57 + 0.145 * inside, opening);
                coatAmount *= 1.0 - opening;
                vec2 radial = normalize(x * vec2(0.72, 1.0) + vec2(1.0e-5, 0.0));
                n = normalize(n + (T * radial.x + B * radial.y) * (0.39 * rim_f * sign(radius - 33.4)));
            }
            // Paired off-white dashes on aft dark coating edge (material.glsl lines 130-136)
            if (at.x > 376.0 && at.x < 511.0 && at.y > 163.0 && at.y < 276.0)
            {
                float dash = (1.0 - smoothstep(-0.24, 0.23, max(abs(at.x - 441.0) - 4.6, abs(at.y - 178.7) - 0.96))) * detail_aa;
                albedo = mix(albedo, vec3(0.191, 0.169, 0.121), dash);
                F = mix(F, vec3(0.034), dash);
                rough = mix(rough, 0.48, dash);
                coatAmount *= 1.0 - dash;
            }
            // Repeating slots around leading canopy rim setback (material.glsl lines 138-148)
            if (at.x > 49.0 && at.x < 159.0 && at.y > 93.0 && at.y < 155.0)
            {
                float t = at.x - 106.0;
                float y = at.y - 113.1 + 0.31 * t - 0.008 * t * t;
                float x = mod(t - 0.26 * y + 4.0, 9.0) - 4.5;
                float ribs = smoothstep(-0.27, 0.3, min(11.0 - abs(y), 3.53 - abs(x))) * rubber * detail_aa;
                float core = 1.0 - smoothstep(1.83, 3.35, abs(x));
                albedo = mix(albedo, vec3(0.033, 0.035, 0.038) * (1.0 + 0.25 * field.x), ribs);
                rough = mix(rough, 0.51 - 0.16 * core, ribs);
                F = mix(F, vec3(0.079, 0.083, 0.088), ribs);
                n = normalize(n + T * 0.54 * sign(x) * (1.0 - core) * ribs);
            }
        }

        // Red decals & small cyan emblem (material.glsl lines 150-155)
        float cyan = smoothstep(0.04, 0.13, color.g - color.r) * float(at.y < 61.0);
        markings = max(markings, cyan);
        albedo = mix(albedo, mix(vec3(0.263, 0.005, 0.012), vec3(0.015, 0.178, 0.181), cyan) * (1.0 + 0.195 * field.x), markings);
        F = mix(F, vec3(0.032), markings);
        rough = mix(rough, 0.493, markings);
        coatAmount *= 1.0 - markings;

        // Recessed long top optical lens & two dark painted breaks (material.glsl lines 157-173 + glass.py)
        if (at.x > 7.0 && at.x < 120.0 && at.y < 45.0 && second > 0.5)
        {
            float u = at.x;
            float rail = 43.2 - 0.726 * u + 0.00345 * u * u;
            float w = (2.87 + 1.02 * sin(0.0356 * (u - 9.0)))
                * smoothstep(10.4, 16.2, u) * (1.0 - smoothstep(96.0, 111.0, u));
            float dist = length(vec2(max(0.0, max(14.0 - u, u - 105.0)), at.y - rail)) - w;
            float area = 1.0 - smoothstep(2.7, 5.0, dist);
            float stripe = clamp(min(abs(u - 46.0), abs(u - 55.0)) - 0.59, 0.0, 1.0);
            float face = (1.0 - smoothstep(-0.14, 0.23, dist)) * smoothstep(0.32, 0.99, stripe);
            float frame = exp(-pow(abs(dist - 1.27) / 0.47, 2.0));
            albedo = mix(albedo, vec3(0.005) + frame * vec3(0.072, 0.067, 0.059), area);
            rough = mix(rough, 0.46 - 0.24 * frame - 0.32 * face, area);
            F = mix(F, vec3(0.043) + frame * vec3(0.169), area);
            if (profile == BANSHEE_PROFILE_CANOPY_GLASS)
            {
                vec3 ray = refract(-v, n, 1.0 / 1.485);
                float mu = max(0.20, -dot(n, ray));
                vec2 under_uv = at + vec2(dot(T, ray), dot(B, ray)) * 1.17 / mu;
                float mid_r = 43.2 - 0.726 * under_uv.x + 0.00345 * under_uv.x * under_uv.x;
                float well = abs(under_uv.y - mid_r) / max(w, 0.01);
                float gain = (1.0 - smoothstep(0.69, 0.97, well)) * (1.0 - 0.34 * well);
                float rho = 0.038 + 0.962 * pow(1.0 - facing, 5.0);
                emission = mix(emission, vec3(0.87, 0.87, 0.803) * exp(-vec3(0.14, 0.068, 0.043) / mu)
                    * (1.0 - rho) * (0.069 + 1.34 * gain), face);
                albedo = mix(albedo, vec3(0.002, 0.005, 0.008), face);
            }
            else
            {
                emission += face * vec3(0.89, 0.86, 0.707);
                albedo += face * vec3(0.29, 0.28, 0.27);
                emission *= 1.0 - 0.59 * face;
            }
            coatAmount *= 1.0 - area;
            n = normalize(n + frame * B * 0.24 * sign(at.y - rail));
        }
    }

    // Topological cut recesses, specular rolls, wear, and micro-bump (material.glsl lines 176-183).
    albedo *= 1.0 - 0.79 * valley;
    F = mix(F, vec3(0.022), valley * 0.94);
    rough = mix(rough, 0.71, valley);
    coatAmount *= 1.0 - valley;
    F = mix(F, vec3(0.29, 0.296, 0.325), wear);
    rough = mix(rough, 0.26, wear);

    vec3 grad_field = has_local ? (local_to_world * field.yzw) : (T * field.y + B * field.z);
    vec3 grad_tooth = has_local ? (local_to_world * tooth.yzw) : (T * tooth.y + B * tooth.z);
    vec3 bump = -0.294 * direction * roll
        + grad_field * (0.021 - 0.014 * lacquer) * detail_aa
        + grad_tooth * (0.021 - 0.017 * lacquer) * detail_aa;
    n = normalize(n + bump - n * dot(n, bump));

    if (use_atlas_details)
    {
        // Wing pivot burnished steel barrel & recessed rings (root.glsl / material.glsl lines 186-217).
        vec2 delta = (at - vec2(8.6, 406.45)) * vec2(1.0, 0.927);
        float distanceToHub = length(delta);
        if (distanceToHub < 28.0)
        {
            float r = distanceToHub;
            vec2 h = delta / max(r, 0.01);
            float housing = 1.0 - smoothstep(20.8, 23.0, r);
            float lip = exp(-pow((r - 19.5) / 1.45, 2.0));
            float outer_r = exp(-pow((r - 15.4) / 1.99, 2.0));
            float inner_r = exp(-pow((r - 9.5) / 1.03, 2.0));
            float slot = 1.0 - smoothstep(0.7, 1.17, abs(r - 11.8));
            float rib = outer_r * (0.5 + 0.5 * cos(16.0 * atan(h.y, h.x)));
            float bore = 1.0 - smoothstep(7.3, 9.25, r);
            float roll_h = abs(at.x - 9.5);
            float side_h = abs(at.y - 406.1);
            float band = (1.0 - smoothstep(3.85, 4.95, roll_h)) * (1.0 - smoothstep(29.0, 32.0, side_h));
            float seam = 1.0 - smoothstep(0.49, 1.21, min(abs(side_h - 10.2), abs(side_h - 21.1)));
            float steel = 0.091 + 0.38 * lip + 0.22 * outer_r + 0.32 * inner_r - 0.16 * rib - 0.17 * slot;
            steel = mix(steel, 0.412 + 0.275 * cos(roll_h * 0.68) - 0.4 * seam, band);
            float fade_h = max(band, housing);
            float occluded = banshee_sat(bore * (1.0 - band) + 0.75 * slot * (1.0 - band));
            float groove = sin(r * 4.4) * 0.021;
            steel = clamp(steel + 0.041 * grain + 0.044 * field.x, 0.01, 0.95) * (1.0 - occluded * 0.89);
            vec3 guard = mix(vec3(0.007, 0.006, 0.011), vec3(0.102, 0.107, 0.113), steel);
            albedo = mix(albedo, guard, fade_h);
            rough = mix(rough, 0.61 - 0.39 * steel + 0.046 * tooth.x, fade_h);
            F = mix(F, vec3(0.014) + vec3(0.138, 0.148, 0.163) * steel, fade_h);
            coatAmount *= 1.0 - fade_h;
            emission *= 1.0 - fade_h;
            if (quality >= 2)
            {
                vec2 slope = h * (groove + 0.28 * lip * (r - 19.5) + 0.19 * outer_r * (r - 15.4) + 0.26 * inner_r * (r - 9.5));
                slope = mix(slope, vec2(0.125 * (at.x - 9.5), 0.14 * sign(at.y - 406.0) * seam), band);
                n = normalize(n + (T * slope.x + B * slope.y) * fade_h * detail_aa);
            }
        }

        // Graduated wing service studs (root.glsl / material.glsl lines 219-237)
        if (quality >= 2 && at.y > 315.0 && at.y < 392.0 && at.x > 112.0 && at.x < 262.0)
        {
            const vec2 centers[3] = vec2[3](
                vec2(119.5, 382.2), vec2(165.2, 355.2), vec2(253.0, 323.4)
            );
            for (int k = 0; k < 3; k++)
            {
                vec2 u = at - centers[k];
                float r = length(u);
                float sz = (k == 2) ? 4.68 : 2.28;
                if (r < sz + 0.86)
                {
                    float weld = 1.0 - smoothstep(sz - 0.68, sz, r);
                    float bright_s = 1.0 - smoothstep(sz * 0.4, sz * 0.62, r);
                    float bezel = exp(-pow((r - sz * 0.8) / 0.39, 2.0));
                    float cover = max(weld, bezel) * detail_aa;
                    vec3 dir = T * u.x + B * u.y;
                    n = normalize(n + dir * (0.17 * bright_s + 0.094 * bezel) * detail_aa);
                    albedo = mix(albedo, vec3(0.006) + vec3(0.121, 0.11, 0.107) * bright_s, cover);
                    F = mix(F, vec3(0.015) + vec3(0.246, 0.237, 0.219) * bright_s + vec3(0.062) * bezel, cover);
                    rough = mix(rough, 0.59 - 0.33 * bright_s, cover);
                    coatAmount *= 1.0 - cover;
                }
            }
        }

        // Dark lower return band & tarnished aft engine fairing (inlay.glsl / material.glsl lines 239-255)
        float returnBand = has_local
            ? ((1.0 - smoothstep(0.445, 0.582, p.z)) * (1.0 - smoothstep(0.22, 0.295, abs(p.y))) * smoothstep(0.188, 0.371, p.x))
            : 0.0;
        float engine = step(377.0, at.x) * step(107.0, at.y) * (1.0 - step(280.0, at.y))
            * (1.0 - step(150.0, at.y) * float(at.x < 401.0));
        if (returnBand > 0.0 && painted > 0.0)
        {
            float region = returnBand * painted;
            albedo = mix(albedo, vec3(0.015, 0.01, 0.009) * (1.0 + 0.26 * field.x + 0.31 * brush + 0.17 * grain), region);
            F = mix(F, vec3(0.065, 0.052, 0.043) * (1.0 + 0.24 * field.x + 0.32 * brush), region);
            rough = mix(rough, 0.433 + 0.046 * oxide, region);
            coatAmount *= 1.0 - region * 0.87;
        }
        if (engine > 0.5 && second > 0.1)
        {
            float perimeter = smoothstep(0.1, 0.85, field.x + 0.46 * grain + 0.44 * patches + 0.35 * edge);
            float tarnished = second * (1.0 - markings);
            albedo = mix(albedo, vec3(0.018, 0.013, 0.012) * (1.0 + 0.26 * patches) + perimeter * vec3(0.018, 0.006, 0.002), tarnished);
            F = mix(F, vec3(0.049, 0.04, 0.033) * (1.0 + 0.42 * patches + 0.19 * brush), tarnished);
            rough = mix(rough, 0.401 + 0.059 * oxide, tarnished);
            coatAmount *= 1.0 - tarnished * 0.55;
        }

        // Pale lightwell cap & dark bezel (inlay.glsl / material.glsl lines 256-265)
        if (at.y > 390.0 && at.x > 378.0 && at.x < 443.0)
        {
            float lightwell = smoothstep(0.16, 0.64, mask.g);
            float bezel = 4.0 * lightwell * (1.0 - lightwell);
            albedo = mix(albedo, vec3(0.043, 0.045, 0.057) * (0.91 + 0.27 * grain), lightwell);
            F = mix(F, vec3(0.068, 0.085, 0.096), lightwell);
            emission = vec3(0.29, 0.34, 0.368) * lightwell * (0.65 + 0.18 * patches + 0.14 * grain) * (1.0 - 0.89 * bezel);
            rough = mix(rough, 0.23 + 0.12 * bezel, lightwell);
            coatAmount = mix(coatAmount, 0.82, lightwell);
        }

        // Layered cylindrical insert mirrored on the two rear spars (inlay.glsl / material.glsl lines 267-279)
        if (quality >= 2 && at.x > 130.0 && at.x < 165.0 && at.y > 404.0 && at.y < 451.0)
        {
            vec2 u = at - vec2(146.5, 430.0);
            u = mat2(0.73, 0.683, -0.683, 0.73) * u;
            float housing = (1.0 - smoothstep(0.05, 0.75, max(abs(u.x) - 6.0, abs(u.y) - 12.0))) * detail_aa;
            float ring = 1.0 - smoothstep(1.0, 1.47, abs(abs(u.y) - 7.9));
            float channel = 1.0 - smoothstep(0.19, 0.68, abs(mod(u.y + 0.25, 3.0) - 1.5));
            float steel = 0.12 + 0.31 * ring + 0.19 * (1.0 - channel);
            albedo = mix(albedo, vec3(0.077, 0.071, 0.081) * steel, housing);
            rough = mix(rough, 0.49 - 0.24 * steel, housing);
            F = mix(F, vec3(0.176, 0.165, 0.145) * steel, housing);
            n = normalize(n + housing * (T + B) * u.x * 0.07);
            coatAmount *= 1.0 - housing;
        }

        // Gently rolled edge around both sides of the thin aft stern fins (inlay.glsl lines 280-289)
        if (has_local && at.x > 377.0 && at.x < 510.0 && at.y > 107.0 && at.y < 283.0)
        {
            vec2 uvR = vec2(-p.x - 0.784, p.z - 0.673);
            float profile_r = length(uvR * vec2(1.04, 1.0));
            float edgeRoll = smoothstep(0.258, 0.288, profile_r) * smoothstep(-0.026, 0.053, uvR.x);
            vec3 out_local = vec3(-uvR.x, 0.0, uvR.y) / max(0.001, length(uvR));
            vec3 outwards = banshee_safe_norm(local_to_world * out_local, n);
            n = normalize(n + outwards * (0.54 * edgeRoll));
            F += vec3(0.031, 0.024, 0.022) * edgeRoll;
            rough -= 0.067 * edgeRoll;
        }

        // Smoky umber hood, warm violet lower return, pale rolled cowl & 3 paired catches (hood.glsl 291-323)
        if (at.y < 122.0 && at.x < 473.0)
        {
            float intact = 1.0 - max(markings, rubber);
            float lens = 1.0 - smoothstep(6.0, 10.0, abs(at.y - (43.2 - 0.726 * at.x + 0.00345 * at.x * at.x)));
            float cap = second * intact * (1.0 - lens * (1.0 - smoothstep(109.0, 114.0, at.x)));
            float front = 1.0 - smoothstep(53.0, 229.0, at.x);
            float sep = abs(line - 0.6);
            float cowl = (1.0 - smoothstep(0.23, 1.03, sep)) * painted;
            float side = painted * intact * smoothstep(49.0, 86.0, at.y);
            float blush = banshee_noise(p * vec3(21.0, 77.0, 37.0)) * 0.53 + 0.48 * field.x;
            float luster = smoothstep(-0.52, 0.57, blush + 0.18 * grain);
            float warm = cap * (0.51 + 0.37 * front);
            if (profile != BANSHEE_PROFILE_CANOPY_GLASS)
            {
                albedo = mix(albedo, mix(vec3(0.010, 0.007, 0.006), vec3(0.023, 0.012, 0.010), luster), warm);
                F = mix(F, mix(vec3(0.031, 0.029, 0.026), vec3(0.050, 0.039, 0.034), luster), warm);
                rough = mix(rough, 0.446 + 0.036 * blush - 0.023 * front, cap);
                coatAmount *= 1.0 - 0.56 * cap;
            }
            albedo += vec3(0.024, 0.006, 0.006) * side * (0.44 + 0.83 * luster);
            F += vec3(0.021, 0.006, 0.003) * side;
            albedo = mix(albedo, vec3(0.118, 0.077, 0.064), cowl * 0.65);

            // Three pale paired rim catches straddling the canopy edge.
            if (quality >= 2)
            {
                const vec2 stns[3] = vec2[3](
                    vec2(54.6, 77.4), vec2(160.4, 56.4), vec2(281.6, 62.1)
                );
                for (int j = 0; j < 3; j++)
                {
                    vec2 z = at - stns[j];
                    if (dot(z, z) < 36.0)
                    {
                        if (j == 0)
                            z = mat2(0.91, 0.414, -0.414, 0.91) * z;
                        float ring_c = length(vec2(z.x, abs(z.y) - 2.42));
                        float tab = 1.0 - smoothstep(0.03, 0.55, max(abs(z.x) - 1.91, abs(z.y) - 3.73));
                        float plate = 1.0 - smoothstep(1.44, 1.95, ring_c);
                        float shape = max(tab, plate) * detail_aa;
                        albedo = mix(albedo, mix(vec3(0.007), vec3(0.31, 0.259, 0.186), plate), shape);
                        F = mix(F, vec3(0.023) + vec3(0.324, 0.316, 0.288) * plate, shape);
                        n = normalize(n + 0.23 * (T * z.x + B * (abs(z.y) - 2.42) * sign(z.y)) * plate * detail_aa);
                        rough = mix(rough, 0.46 - 0.19 * plate, shape);
                        coatAmount *= 1.0 - shape;
                    }
                }
            }
        }

        // Six ivory plates and dark spacers inside the forward arch (hood.glsl lines 325-339)
        if (at.x > 41.0 && at.x < 164.0 && at.y > 88.0 && at.y < 159.0)
        {
            float t = at.x - 105.0;
            float y = at.y - 112.8 + 0.312 * t - 0.008 * t * t;
            float q = t - 0.26 * y;
            float x = mod(q + 3.0, 10.0) - 5.0;
            float plate = 1.0 - smoothstep(-0.38, 0.41, max(abs(y) - 8.0, abs(x) - 4.23));
            float fade_p = (1.0 - smoothstep(27.0, 39.0, abs(q + 2.0)))
                * (1.0 - smoothstep(8.1, 10.0, abs(y))) * detail_aa;
            float roll_p = 1.0 - smoothstep(1.9, 4.32, abs(x));
            float glint = plate * (0.44 + 0.56 * roll_p) * (0.91 + 0.14 * brush + 0.13 * field.x);
            albedo = mix(albedo, vec3(0.005) + vec3(0.327, 0.325, 0.299) * glint, fade_p);
            F = mix(F, vec3(0.021) + vec3(0.196, 0.196, 0.175) * glint, fade_p);
            rough = mix(rough, 0.57 - 0.25 * plate, fade_p);
            n = normalize(n + T * 0.49 * fade_p * sign(x) * (1.0 - roll_p));
            coatAmount *= 1.0 - fade_p;
        }

        // Original cyan & violet cockpit readout below open hood (hood.glsl lines 341-345)
        if (at.y > 461.0 && at.x > 129.0 && at.x < 471.0)
        {
            float cold = smoothstep(0.035, 0.14, color.b - color.r) * smoothstep(0.02, 0.145, color.g - color.r);
            float violet = smoothstep(0.04, 0.174, color.b - color.g);
            float consoleMatte = profile==BANSHEE_PROFILE_BURNED ? 0. : 1.-max(cold,violet);
            rough = mix(rough,.66+.03*brush,consoleMatte);
            coatAmount *= 1.-consoleMatte;
            emission = max(emission, vec3(0.004, 0.039, 0.076) * cold * cold
                + vec3(0.008, 0.0008, 0.026) * violet * violet);
        }
    }

    // Specialized component profiles (2..7)
    if (profile == BANSHEE_PROFILE_INTAKE)
    {
        float flute_i = cos(at.x * 1.15);
        albedo = vec3(0.014, 0.015, 0.020) * (1.0 + 0.26 * flute_i * detail_aa + 0.22 * field.x);
        F = mix(vec3(0.082, 0.088, 0.104), vec3(0.022), deep);
        rough = mix(.433+.047*brush,.76,deep);
        coatAmount = 0.0;
    }
    else if (profile == BANSHEE_PROFILE_THRUSTER)
    {
        float lightwell = smoothstep(0.16, 0.64, mask.g);
        float heat_t = smoothstep(-0.2, 0.75, field.x + 0.4 * patches + 0.35 * edge);
        albedo = mix(vec3(0.018, 0.013, 0.012) + heat_t * vec3(0.018, 0.006, 0.002),
                     vec3(0.043, 0.045, 0.057), lightwell);
        F = mix(vec3(0.056, 0.046, 0.038), vec3(0.068, 0.085, 0.096), lightwell);
        rough = mix(0.39 + 0.06 * oxide, 0.23, lightwell);
        emission = max(emission, vec3(0.32, 0.40, 0.48) * lightwell * (0.7 + 0.2 * patches));
        coatAmount = mix(0.15, 0.82, lightwell);
    }
    else if (profile == BANSHEE_PROFILE_GUN)
    {
        float gun_metal = banshee_sat(0.55 * bright + 0.35 * mask.r + 0.18 * field.x);
        albedo = mix(vec3(0.012, 0.013, 0.018), vec3(0.068, 0.064, 0.078), gun_metal);
        F = mix(vec3(0.036, 0.036, 0.044), vec3(0.215, 0.210, 0.238), gun_metal);
        rough = mix(0.62, 0.31, gun_metal) + 0.04 * brush;
        coatAmount = 0.0;
    }
    else if (profile == BANSHEE_PROFILE_TRIM)
    {
        float steel_t = banshee_sat(0.32 + 0.50 * rim + 0.12 * field.x + 0.08 * grain);
        albedo = mix(vec3(0.012, 0.011, 0.015), vec3(0.112, 0.116, 0.124), steel_t);
        F = vec3(0.022) + vec3(0.220, 0.228, 0.246) * steel_t;
        rough = 0.54 - 0.30 * steel_t + 0.04 * brush;
        coatAmount = 0.0;
    }
    else if (profile == BANSHEE_PROFILE_BURNED)
    {
        float soot = smoothstep(0.06, 0.42, 1.0 - luma + 0.28 * cloud + 0.22 * field.x);
        vec3 charred = vec3(0.008, 0.007, 0.007) * (1.0 + 0.25 * tooth.x);
        albedo = mix(albedo * 0.52, charred, soot * 0.78);
        F = mix(F * 0.65, vec3(0.024, 0.021, 0.020), soot * 0.80);
        rough = mix(max(rough, 0.52), 0.84 + 0.07 * patches, soot * 0.82);
        coatAmount *= (1.0 - soot) * 0.25;
        emission *= 0.25;
    }

    // Clamp roughness & guard normal in geometric + view hemisphere (portrait.comp lines 497-498).
    rough = clamp(rough, 0.115, 0.96);
    if (dot(n, gn) < 0.15)
        n = normalize(mix(gn, n, 0.5));
    if (dot(n, v) < 0.035)
        n = normalize(n + v * (0.035 - dot(n, v)));

    // Fold clear dielectric topcoat into effective PT-native GGX lobe (preserving sharp highlight & energy).
    float coat_amt = clamp(coatAmount, 0.0, 1.0);
    float coat_r = clamp(0.11 + 0.28 * rough, 0.10, 0.30);
    float eff_rough = mix(rough, coat_r, coat_amt * 0.56);
    vec3 eff_f0 = mix(F, max(F, vec3(0.042) + 0.62 * F), coat_amt);
    vec3 eff_f90 = mix(vec3(1.0), vec3(0.84, 0.93, 1.0), clamp(lacquer * 0.30, 0.0, 0.32));

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_n = n;
    out_rough = clamp(eff_rough, 0.115, 0.96);
    out_f0 = clamp(eff_f0, vec3(0.008), vec3(0.95));
    out_f90 = eff_f90;
    float filmCoverage = (profile==BANSHEE_PROFILE_HULL || profile==BANSHEE_PROFILE_CANOPY) ? painted*coat_amt*(1.-smoothstep(.03,.18,mask.g)) : 0.;
    if (filmCoverage>.005 && dot(out_emission,out_emission)<1.e-6)
        pt_thin_film_apply(out_f0,out_f90,clamp(dot(out_n,view_dir),0.,1.),336.,1.46,
                           0.65*min(filmCoverage,1.));
}

// Clean unified entry point matching ghost_pbr_eval(...) 1-for-1.
void banshee_pbr_eval(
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
    float bevel = smoothstep(0.04, 0.34, length(shaded_n - geo_n));
    banshee_pbr_eval_ex(
        quality, profile, false, vec3(0.0), mat3(1.0),
        uv0, dux0, duy0, b0_srgb, multi_rgb, base_em,
        geo_n, shaded_n, view_dir, T, B, bevel,
        out_diffuse, out_emission, out_n, out_rough, out_f0, out_f90);
}

#endif // VEHICLE_BANSHEE_GLSL
