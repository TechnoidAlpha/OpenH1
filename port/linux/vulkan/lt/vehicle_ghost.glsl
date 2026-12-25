#include "pt_thin_film.glsl"
// VEHICLE_GHOST.GLSL
//
// Type-32 RAV Covenant Ghost R7 physically pure procedural PBR finish
// (faithful runtime port of Astra's Ghost R7 study: r3/build.py, r6/seat.py,
// r6/reconstruct.py, r7/metal.py, r7/finish.glsl).
//
// 100% procedural at runtime from the user's retail Ghost bitmaps (base sRGB +
// multipurpose gloss/self-illum); zero shipped textures.
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between:
//   - lt/material_draw.frag         (Mode 0 raster primary)
//   - lt/pt_eval_surface.glsl       (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT wavefront secondary)
//   - lt/lt2_pt_ser_model.rchit     (Mode 1/2 RT SER secondary)
//
// Family & Profile Contract:
// Assigned family ID: PT_MAT_SCENERY_FAMILY_GHOST = 16u (XGPU_SCENERY_FAMILY_GHOST)
//   0 (GHOST_PROFILE_HULL)          : vehicles/ghost/shaders/ghost hull metal
//   1 (GHOST_PROFILE_SELF_ILLUM)    : vehicles/ghost/shaders/ghost self illuminated
//   2 (GHOST_PROFILE_DIFFUSE_SHINE) : vehicles/ghost/shaders/ghost hull diffuse shine

#ifndef VEHICLE_GHOST_GLSL
#define VEHICLE_GHOST_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_GHOST
#define PT_MAT_SCENERY_FAMILY_GHOST 16u
#endif

#define GHOST_PROFILE_HULL          0
#define GHOST_PROFILE_SELF_ILLUM    1
#define GHOST_PROFILE_DIFFUSE_SHINE 2

float ghost_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

float ghost_ramp(float x)
{
    float t = clamp(x, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

float ghost_step(float a, float b, float x)
{
    float t = clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Compute-safe unit U/V tangent basis from position/UV differentials.
void ghost_tangent_basis(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Exact saddleNoise from Astra's r7/finish.glsl (returns [-0.5, 0.5]).
float ghost_saddle_noise(vec2 p)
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

// Smooth zero-mean pseudo-Gaussian 2D grain in atlas texel coordinates (~unit std).
float ghost_grain2(vec2 p, vec2 off)
{
    float n0 = ghost_saddle_noise(p + off);
    float n1 = ghost_saddle_noise(p * 1.93 + off * 1.7 + vec2(11.3, 7.1));
    return (n0 * 0.72 + n1 * 0.28) * 3.1;
}

float ghost_seg_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 v = b - a;
    float d2 = dot(v, v);
    float w = (d2 > 1.0e-9) ? clamp(dot(p - a, v) / d2, 0.0, 1.0) : 0.0;
    return length(p - a - v * w);
}

float ghost_cubic_dist4(vec2 p, vec2 c0, vec2 c1, vec2 c2, vec2 c3)
{
    // 4-segment cubic Bezier approximation (sub-0.1 texel accuracy on Ghost paths).
    vec2 p1 = 0.421875 * c0 + 0.421875 * c1 + 0.140625 * c2 + 0.015625 * c3;
    vec2 p2 = 0.125    * c0 + 0.375    * c1 + 0.375    * c2 + 0.125    * c3;
    vec2 p3 = 0.015625 * c0 + 0.140625 * c1 + 0.421875 * c2 + 0.421875 * c3;
    float d = ghost_seg_dist(p, c0, p1);
    d = min(d, ghost_seg_dist(p, p1, p2));
    d = min(d, ghost_seg_dist(p, p2, p3));
    d = min(d, ghost_seg_dist(p, p3, c3));
    return d;
}

float ghost_capsule_x(vec2 p, float cx, float cy, float half_len)
{
    return length(vec2(max(abs(p.x - cx) - half_len, 0.0), p.y - cy));
}

// Signed distance to a convex/near-convex polygon given by vertices (negative inside, positive outside).
void ghost_poly_edge(vec2 p, vec2 a, vec2 b, inout float d2, inout float sign_w)
{
    vec2 e = b - a;
    vec2 w = p - a;
    vec2 q = w - e * clamp(dot(w, e) / max(dot(e, e), 1.0e-9), 0.0, 1.0);
    d2 = min(d2, dot(q, q));
    bvec3 cond = bvec3(p.y >= a.y, p.y < b.y, e.x * w.y > e.y * w.x);
    if (all(cond) || all(not(cond)))
        sign_w = -sign_w;
}

// Exact curved bronze upper plate polygon SDF from r3/build.py & r7/metal.py (neg inside, pos outside).
float ghost_arc_panel_sdf(vec2 p)
{
    // Sampled exact boundary of cubic((304,85),(310,58),(390,63),(415,122)) +
    // cubic((415,122),(425,140),(454,152),(442,180)) + (313,175), (335,125), (321,102).
    const vec2 v0  = vec2(304.0,  85.0);
    const vec2 v1  = vec2(321.0,  69.6);
    const vec2 v2  = vec2(352.4,  68.1);
    const vec2 v3  = vec2(387.9,  85.4);
    const vec2 v4  = vec2(415.0, 122.0);
    const vec2 v5  = vec2(429.2, 141.6);
    const vec2 v6  = vec2(445.0, 159.4);
    const vec2 v7  = vec2(442.0, 180.0);
    const vec2 v8  = vec2(313.0, 175.0);
    const vec2 v9  = vec2(335.0, 125.0);
    const vec2 v10 = vec2(321.0, 102.0);
    float d2 = 1.0e9;
    float s = 1.0;
    ghost_poly_edge(p, v0,  v1,  d2, s);
    ghost_poly_edge(p, v1,  v2,  d2, s);
    ghost_poly_edge(p, v2,  v3,  d2, s);
    ghost_poly_edge(p, v3,  v4,  d2, s);
    ghost_poly_edge(p, v4,  v5,  d2, s);
    ghost_poly_edge(p, v5,  v6,  d2, s);
    ghost_poly_edge(p, v6,  v7,  d2, s);
    ghost_poly_edge(p, v7,  v8,  d2, s);
    ghost_poly_edge(p, v8,  v9,  d2, s);
    ghost_poly_edge(p, v9,  v10, d2, s);
    ghost_poly_edge(p, v10, v0,  d2, s);
    return s * sqrt(d2);
}

// Exact long titanium cheek panel SDF from r3/build.py lines 136-139 (neg inside, pos outside).
float ghost_cheek_sdf(vec2 p)
{
    const vec2 v0 = vec2(200.0, 140.0);
    const vec2 v1 = vec2(217.5, 113.2);
    const vec2 v2 = vec2(232.1,  98.8);
    const vec2 v3 = vec2(246.0,  96.0);
    const vec2 v4 = vec2(292.0, 104.0);
    const vec2 v5 = vec2(320.0, 100.0);
    const vec2 v6 = vec2(340.0, 112.0);
    const vec2 v7 = vec2(347.0, 138.0);
    const vec2 v8 = vec2(317.0, 166.0);
    const vec2 v9 = vec2(302.0, 173.0);
    const vec2 v10 = vec2(239.0, 158.0);
    float d2 = 1.0e9;
    float s = 1.0;
    ghost_poly_edge(p, v0,  v1,  d2, s);
    ghost_poly_edge(p, v1,  v2,  d2, s);
    ghost_poly_edge(p, v2,  v3,  d2, s);
    ghost_poly_edge(p, v3,  v4,  d2, s);
    ghost_poly_edge(p, v4,  v5,  d2, s);
    ghost_poly_edge(p, v5,  v6,  d2, s);
    ghost_poly_edge(p, v6,  v7,  d2, s);
    ghost_poly_edge(p, v7,  v8,  d2, s);
    ghost_poly_edge(p, v8,  v9,  d2, s);
    ghost_poly_edge(p, v9,  v10, d2, s);
    ghost_poly_edge(p, v10, v0,  d2, s);
    return s * sqrt(d2);
}

// Exact R6 seat.py::paths(x, y) — all 9 traced saddle seam paths.
float ghost_seat_paths(vec2 p)
{
    float d = 1.0e9;
    // spine
    d = min(d, ghost_cubic_dist4(p, vec2(511.0, 375.2), vec2(499.0, 372.0), vec2(494.8, 360.0), vec2(495.6, 350.0)));
    d = min(d, ghost_cubic_dist4(p, vec2(495.6, 350.0), vec2(495.6, 350.0), vec2(495.6, 332.0), vec2(495.9, 325.5)));
    // shoulder
    d = min(d, ghost_cubic_dist4(p, vec2(484.4, 355.8), vec2(487.0, 355.8), vec2(493.3, 353.8), vec2(495.6, 352.0)));
    // ribs
    d = min(d, ghost_cubic_dist4(p, vec2(489.7, 354.0), vec2(490.0, 350.0), vec2(490.7, 348.0), vec2(486.2, 345.4)));
    d = min(d, ghost_cubic_dist4(p, vec2(486.2, 345.4), vec2(490.0, 345.0), vec2(489.0, 339.0), vec2(489.4, 326.7)));
    d = min(d, ghost_cubic_dist4(p, vec2(489.4, 326.7), vec2(485.8, 326.7), vec2(486.9, 323.8), vec2(489.4, 324.0)));
    d = min(d, ghost_cubic_dist4(p, vec2(489.4, 324.0), vec2(490.0, 319.0), vec2(489.0, 316.0), vec2(493.0, 313.5)));
    // lumbar + fork + pan
    d = min(d, ghost_cubic_dist4(p, vec2(511.0, 329.3), vec2(505.0, 329.2), vec2(500.0, 326.0), vec2(495.9, 325.5)));
    d = min(d, ghost_cubic_dist4(p, vec2(495.9, 325.5), vec2(494.6, 314.6), vec2(488.5, 306.2), vec2(480.1, 298.35)));
    d = min(d, ghost_cubic_dist4(p, vec2(487.6, 306.8), vec2(494.0, 296.4), vec2(502.0, 289.3), vec2(511.0, 289.5)));
    // wing
    d = min(d, ghost_cubic_dist4(p, vec2(484.4, 355.8), vec2(476.0, 344.7), vec2(467.0, 329.5), vec2(463.5, 321.8)));
    d = min(d, ghost_cubic_dist4(p, vec2(463.5, 321.8), vec2(460.5, 315.0), vec2(458.9, 303.0), vec2(458.9, 298.6)));
    d = min(d, ghost_cubic_dist4(p, vec2(458.9, 298.6), vec2(461.0, 298.1), vec2(476.0, 298.5), vec2(480.1, 298.35)));
    // frame + front
    d = min(d, ghost_cubic_dist4(p, vec2(511.0, 384.2), vec2(506.0, 383.6), vec2(491.0, 381.4), vec2(486.1, 380.5)));
    d = min(d, ghost_cubic_dist4(p, vec2(486.1, 380.5), vec2(483.5, 380.0), vec2(484.4, 374.6), vec2(484.4, 355.8)));
    d = min(d, ghost_cubic_dist4(p, vec2(480.1, 298.35), vec2(485.0, 294.5), vec2(504.6, 277.9), vec2(511.0, 272.1)));
    return d;
}

// Exact R7 metal.py::arc 20 traced radial grooves.
float ghost_arc_grooves(vec2 p)
{
    float d = 1.0e9;
    d = min(d, ghost_seg_dist(p, vec2(321.0,  76.0), vec2(335.0,  87.0)));
    d = min(d, ghost_seg_dist(p, vec2(335.0,  87.0), vec2(339.0,  85.4)));
    d = min(d, ghost_seg_dist(p, vec2(339.0,  85.4), vec2(352.6,  97.7)));
    d = min(d, ghost_seg_dist(p, vec2(341.0,  73.0), vec2(348.0,  90.0)));
    d = min(d, ghost_seg_dist(p, vec2(357.0,  71.0), vec2(358.0,  97.0)));
    d = min(d, ghost_seg_dist(p, vec2(360.0,  91.0), vec2(360.0,  97.0)));
    d = min(d, ghost_seg_dist(p, vec2(385.0,  79.0), vec2(370.0,  99.0)));
    d = min(d, ghost_seg_dist(p, vec2(383.0,  87.0), vec2(375.0,  99.0)));
    d = min(d, ghost_seg_dist(p, vec2(405.0, 106.0), vec2(398.0, 116.0)));
    d = min(d, ghost_seg_dist(p, vec2(398.0, 116.0), vec2(391.0, 121.0)));
    d = min(d, ghost_seg_dist(p, vec2(393.0,  97.0), vec2(385.0, 105.0)));
    d = min(d, ghost_seg_dist(p, vec2(385.0, 105.0), vec2(384.0, 111.0)));
    d = min(d, ghost_seg_dist(p, vec2(384.0, 111.0), vec2(375.0, 122.0)));
    d = min(d, ghost_seg_dist(p, vec2(420.0, 131.0), vec2(409.0, 130.0)));
    d = min(d, ghost_seg_dist(p, vec2(409.0, 130.0), vec2(407.0, 128.0)));
    d = min(d, ghost_seg_dist(p, vec2(407.0, 128.0), vec2(392.0, 128.0)));
    d = min(d, ghost_seg_dist(p, vec2(410.0, 131.0), vec2(421.0, 131.0)));
    d = min(d, ghost_seg_dist(p, vec2(442.0, 161.0), vec2(419.0, 150.0)));
    d = min(d, ghost_seg_dist(p, vec2(442.0, 167.0), vec2(409.0, 146.0)));
    d = min(d, ghost_seg_dist(p, vec2(427.0, 176.0), vec2(400.0, 149.0)));
    d = min(d, ghost_seg_dist(p, vec2(415.0, 177.0), vec2(392.0, 151.0)));
    d = min(d, ghost_seg_dist(p, vec2(387.0, 177.0), vec2(386.0, 154.0)));
    d = min(d, ghost_seg_dist(p, vec2(353.0, 175.0), vec2(375.0, 157.0)));
    d = min(d, ghost_seg_dist(p, vec2(327.0, 165.0), vec2(369.0, 149.0)));
    d = min(d, ghost_seg_dist(p, vec2(337.0, 139.0), vec2(353.0, 139.0)));
    d = min(d, ghost_seg_dist(p, vec2(353.0, 139.0), vec2(356.0, 141.0)));
    d = min(d, ghost_seg_dist(p, vec2(356.0, 141.0), vec2(374.0, 141.0)));
    d = min(d, ghost_seg_dist(p, vec2(338.0, 128.0), vec2(354.0, 126.0)));
    d = min(d, ghost_seg_dist(p, vec2(354.0, 126.0), vec2(359.0, 114.0)));
    d = min(d, ghost_seg_dist(p, vec2(359.0, 114.0), vec2(359.0, 105.0)));
    d = min(d, ghost_seg_dist(p, vec2(318.0,  90.0), vec2(349.0, 102.0)));
    return d;
}

// Exact R7 metal.py::joint 11 traced dark swept wing-joint grooves.
float ghost_joint_grooves(vec2 p)
{
    float d = 1.0e9;
    d = min(d, ghost_seg_dist(p, vec2( 95.0, 170.0), vec2(117.0, 177.0)));
    d = min(d, ghost_seg_dist(p, vec2(117.0, 177.0), vec2(131.0, 170.0)));
    d = min(d, ghost_seg_dist(p, vec2( 92.0, 193.0), vec2(122.0, 189.0)));
    d = min(d, ghost_seg_dist(p, vec2(122.0, 189.0), vec2(134.0, 188.0)));
    d = min(d, ghost_seg_dist(p, vec2(104.0, 195.0), vec2(126.0, 192.0)));
    d = min(d, ghost_seg_dist(p, vec2(126.0, 192.0), vec2(136.0, 190.0)));
    d = min(d, ghost_seg_dist(p, vec2(112.0, 253.0), vec2(129.0, 243.0)));
    d = min(d, ghost_seg_dist(p, vec2(129.0, 243.0), vec2(137.0, 216.0)));
    d = min(d, ghost_seg_dist(p, vec2(142.0, 268.0), vec2(146.0, 228.0)));
    d = min(d, ghost_seg_dist(p, vec2(146.0, 228.0), vec2(147.0, 219.0)));
    d = min(d, ghost_seg_dist(p, vec2(148.0, 219.0), vec2(148.0, 232.0)));
    d = min(d, ghost_seg_dist(p, vec2(148.0, 232.0), vec2(151.0, 233.0)));
    d = min(d, ghost_seg_dist(p, vec2(151.0, 233.0), vec2(151.0, 224.0)));
    d = min(d, ghost_seg_dist(p, vec2(149.0, 265.0), vec2(148.0, 244.0)));
    d = min(d, ghost_seg_dist(p, vec2(148.0, 244.0), vec2(153.0, 244.0)));
    d = min(d, ghost_seg_dist(p, vec2(153.0, 244.0), vec2(153.0, 250.0)));
    d = min(d, ghost_seg_dist(p, vec2(168.0, 261.0), vec2(160.0, 223.0)));
    d = min(d, ghost_seg_dist(p, vec2(160.0, 223.0), vec2(160.0, 214.0)));
    d = min(d, ghost_seg_dist(p, vec2(172.0, 255.0), vec2(164.0, 220.0)));
    d = min(d, ghost_seg_dist(p, vec2(178.0, 228.0), vec2(165.0, 217.0)));
    d = min(d, ghost_seg_dist(p, vec2(165.0, 217.0), vec2(156.0, 215.0)));
    d = min(d, ghost_seg_dist(p, vec2(170.0, 185.0), vec2(183.0, 180.0)));
    return d;
}

// Exact R7 metal.py::hub relief field + channels/tabs/sockets/studs.
void ghost_hub_fields(vec2 px,
                      out float r, out float cut_m, out float roll,
                      out float tab_m, out float slot_m, out float stud_m,
                      out float relief)
{
    vec2 uv_h = px - vec2(55.6, 418.9);
    r = length(uv_h);
    float seam = abs(uv_h.y - 0.443 * uv_h.x) * 0.915;
    float p = 0.914 * uv_h.x + 0.405 * uv_h.y;
    float q = 0.914 * uv_h.y - 0.405 * uv_h.x;
    float slot_d = length(vec2(max(0.0, abs(p) - 2.95), abs(q) - 11.13));

    float cut_d = ghost_seg_dist(px, vec2(37.0, 389.0), vec2(48.8, 404.2));
    cut_d = min(cut_d, ghost_seg_dist(px, vec2(48.8, 404.2), vec2(51.9, 417.3)));
    cut_d = min(cut_d, ghost_seg_dist(px, vec2(38.4, 398.2), vec2(48.8, 404.2)));
    cut_d = min(cut_d, ghost_seg_dist(px, vec2(22.0, 427.0), vec2(32.0, 420.0)));
    cut_d = min(cut_d, ghost_seg_dist(px, vec2(32.0, 420.0), vec2(45.0, 414.3)));
    cut_d = min(cut_d, ghost_seg_dist(px, vec2(76.0, 409.0), vec2(85.0, 407.0)));

    float tab_d = 100.0;
    float cen_d = 100.0;
    float ins_d = 100.0;
    const float angles[3] = float[3](-2.19, -0.13, 1.99);
    for (int k = 0; k < 3; k++)
    {
        float ca = cos(angles[k]);
        float sa = sin(angles[k]);
        float ci = uv_h.x * ca + uv_h.y * sa;
        float cj = uv_h.y * ca - uv_h.x * sa;
        tab_d = min(tab_d, max(abs(ci - 33.8) - 7.9, abs(cj) - 4.3 - 0.19 * (ci - 33.8)));
        cen_d = min(cen_d, length(vec2(ci - 36.0, cj)));
        ins_d = min(ins_d, max(abs(ci - 33.0) - 4.7, abs(cj) - 1.83 - 0.17 * (ci - 33.0)));
    }

    float face = ghost_step(27.8, 26.8, r);
    float r1 = (r - 28.6) / 1.43;
    float r2 = (r - 43.7) / 0.68;
    cut_m = max(exp(-r1 * r1), exp(-r2 * r2));
    cut_m = max(cut_m, face * ghost_step(0.98, 0.34, seam));
    cut_m = max(cut_m, face * ghost_step(1.35, 0.75, slot_d));
    cut_m = max(cut_m, ghost_step(0.57, 0.15, cut_d));
    roll = ghost_step(29.0, 31.5, r) * ghost_step(44.0, 39.0, r);
    tab_m = ghost_step(0.7, -0.4, tab_d);
    slot_m = ghost_step(0.4, -0.39, ins_d);
    stud_m = ghost_step(1.9, 1.05, cen_d);
    float rim1 = (r - 26.7) / 0.49;
    float rim2 = (r - 30.8) / 0.55;
    float rim = exp(-rim1 * rim1) + exp(-rim2 * rim2);
    relief = 0.24 * rim + 0.91 * tab_m - 0.70 * slot_m + 0.37 * stud_m - 0.93 * cut_m;
}

// Exact R3 build.py hull seam + fastener + cheek + crown relief field.
float ghost_hull_relief(vec2 px, out float out_groove, out float out_bolt,
                        out float out_cheek_plate, out float out_cheek_border,
                        out float out_cheek_stroke, out float out_slot,
                        out float out_glow, out float out_arc_dist)
{
    // 5 straight + 5 Bezier panel seams (r3/build.py lines 54-59)
    float ds = ghost_seg_dist(px, vec2(214.0, 171.0), vec2(219.0, 321.0));
    ds = min(ds, ghost_seg_dist(px, vec2(280.0,   0.0), vec2(280.0, 105.0)));
    ds = min(ds, ghost_seg_dist(px, vec2( 21.0, 129.0), vec2(214.0,  98.0)));
    ds = min(ds, ghost_seg_dist(px, vec2(127.0, 297.0), vec2(180.0, 296.0)));
    ds = min(ds, ghost_seg_dist(px, vec2(192.0, 278.0), vec2(217.0, 278.0)));
    ds = min(ds, ghost_cubic_dist4(px, vec2(191.0, 278.0), vec2(190.0, 248.0), vec2(200.0, 239.0), vec2(219.0, 242.0)));
    ds = min(ds, ghost_cubic_dist4(px, vec2(219.0, 242.0), vec2(271.0, 252.0), vec2(284.0, 226.0), vec2(296.5, 174.0)));
    ds = min(ds, ghost_cubic_dist4(px, vec2(180.0, 296.0), vec2(193.0, 296.0), vec2(184.0, 309.0), vec2(190.0, 330.0)));
    ds = min(ds, ghost_cubic_dist4(px, vec2( 39.0, 128.0), vec2( 15.0, 161.0), vec2( 40.0, 205.0), vec2( 49.0, 247.0)));
    ds = min(ds, ghost_cubic_dist4(px, vec2(258.0, 362.0), vec2(264.0, 394.0), vec2(197.0, 402.0), vec2(215.0, 480.0)));
    float channel = ghost_step(1.05, 0.35, ds);

    // 8 recessed fasteners (r3/build.py line 122)
    float pinR = 100.0;
    pinR = min(pinR, length(px - vec2(209.0, 223.5)) - 1.98);
    pinR = min(pinR, length(px - vec2(221.0, 254.0)) - 1.98);
    pinR = min(pinR, length(px - vec2(285.0,  51.0)) - 1.98);
    pinR = min(pinR, length(px - vec2(285.0,  16.0)) - 1.98);
    pinR = min(pinR, length(px - vec2(199.0,  96.0)) - 1.98);
    pinR = min(pinR, length(px - vec2(125.0, 110.0)) - 1.98);
    pinR = min(pinR, length(px - vec2(412.0, 128.0)) - 1.98);
    pinR = min(pinR, length(px - vec2(326.0,  80.0)) - 1.98);
    out_bolt = ghost_ramp(0.26 - pinR);

    // Arc upper plate border rim
    out_arc_dist = ghost_arc_panel_sdf(px);
    float rim_t = (out_arc_dist - 1.0) / 0.52;
    float rim = exp(-rim_t * rim_t);

    // Titanium cheek panel, display slot, and blue lens bars (r3/build.py lines 136-158)
    float d_cheek = ghost_cheek_sdf(px);
    out_cheek_plate = ghost_ramp(0.15 - d_cheek);
    float cb_t = (d_cheek + 0.75) / 0.87;
    out_cheek_border = exp(-cb_t * cb_t);

    float d_chase = 100.0;
    if (d_cheek < 6.0)
    {
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(235.0, 139.0), vec2(265.0, 139.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(265.0, 139.0), vec2(270.0, 135.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(270.0, 135.0), vec2(315.0, 135.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(315.0, 135.0), vec2(321.0, 130.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(289.0, 119.0), vec2(294.0, 115.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(294.0, 115.0), vec2(310.0, 115.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(266.0, 132.0), vec2(266.0, 140.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(266.0, 140.0), vec2(274.0, 146.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(274.0, 146.0), vec2(293.0, 146.0)));
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(237.0, 129.0), vec2(237.0, 134.0)) - 0.35);
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(243.0, 129.0), vec2(243.0, 134.0)) - 0.35);
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(258.0, 129.0), vec2(258.0, 134.0)) - 0.35);
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(318.0, 129.0), vec2(318.0, 134.0)) - 0.35);
        d_chase = min(d_chase, ghost_seg_dist(px, vec2(324.0, 129.0), vec2(324.0, 134.0)) - 0.35);
    }
    out_cheek_stroke = ghost_step(1.15, 0.35, d_chase) * out_cheek_plate;

    out_slot = ghost_capsule_x(px, 275.0, 125.0, 42.0);
    float lens = min(ghost_capsule_x(px, 244.0, 124.55, 2.5),
                     ghost_capsule_x(px, 310.6, 124.55, 2.5));
    out_glow = ghost_ramp((1.86 - lens) * 2.0);

    float pin_ring_t = (pinR - 0.63) / 0.49;
    float inset = max(ghost_ramp((out_slot - 5.0) * 2.0) * ghost_ramp((6.26 - out_slot) * 2.0),
                      exp(-pin_ring_t * pin_ring_t));
    out_groove = max(max(channel, rim), inset);

    float trim_m = ghost_ramp((1.72 - abs(out_arc_dist + 0.98)) / 0.62);
    float band = ghost_ramp((9.9 + 0.031 * (px.x - 250.0) - px.y) * 2.0)
               * ghost_ramp((px.x - 227.0) * 0.6) * ghost_ramp((365.0 - px.x) * 0.59);
    float stripe = band * ghost_ramp(1.0 - abs(px.y - 7.6 - 0.033 * (px.x - 250.0)));

    return -1.84 * out_groove + 1.01 * trim_m - 0.61 * out_bolt + 0.35 * out_glow
           - 1.91 * out_cheek_border - 1.11 * out_cheek_stroke - 0.96 * stripe;
}

// Fast scalar relief lookup for finite-difference normal slopes in UV space.
float ghost_zone_height_sample(int zone_id, vec2 px, float grey, float gloss)
{
    if (zone_id == 1) // Hub (R7 metal.py)
    {
        float r, cut_m, roll, tab_m, slot_m, stud_m, rel;
        ghost_hub_fields(px, r, cut_m, roll, tab_m, slot_m, stud_m, rel);
        float mid = ghost_grain2(px * 0.25, vec2(17.1, 3.7));
        float fine = ghost_grain2(px * 1.15, vec2(5.3, 29.4));
        float brush = ghost_grain2(vec2(px.x * 0.14, px.y * 1.1), vec2(2.1, 13.7));
        float radial = sin(7.45 * r + 0.18 * mid);
        return (rel + 0.019 * radial + 0.032 * brush + 0.031 * fine) * 0.58;
    }
    if (zone_id == 2 || zone_id == 3) // Arc plate (2) or dark wing joint (3)
    {
        float dist, lip, border, grooves, stud;
        if (zone_id == 2)
        {
            dist = -ghost_arc_panel_sdf(px);
            lip = ghost_step(3.4, 1.9, dist) * ghost_step(-0.5, 0.45, dist);
            border = 1.0 - ghost_step(0.25, 1.04, min(abs(dist - 0.02), abs(dist - 3.08)));
            grooves = ghost_arc_grooves(px);
            float pin = min(length(px - vec2(322.0, 76.8)),
                        min(length(px - vec2(405.1, 106.5)),
                            length(px - vec2(419.7, 131.3))));
            stud = ghost_step(1.78, 0.92, pin);
            float pin_s = ghost_step(2.71, 1.88, pin);
            float seam = max(max(ghost_step(0.84, 0.21, grooves), border), pin_s);
            float bt = (grooves - 1.06) / 0.46;
            float bevel = exp(-bt * bt);
            return (0.52 * lip - 0.81 * seam + 0.19 * bevel + 0.35 * stud) * 0.58;
        }
        else
        {
            float dbox = min(min(px.x - 90.0, 188.0 - px.x), min(px.y - 156.0, 274.0 - px.y));
            lip = ghost_step(1.7, 0.6, dbox) * 0.5;
            grooves = ghost_joint_grooves(px);
            float seam = ghost_step(0.84, 0.21, grooves);
            float bt = (grooves - 1.06) / 0.46;
            float bevel = exp(-bt * bt);
            return (0.52 * lip - 0.81 * seam + 0.19 * bevel) * 0.58;
        }
    }
    if (zone_id == 4) // Saddle (R6 reconstruct.py)
    {
        float dist = ghost_seat_paths(px);
        float trench = 1.0 - ghost_step(0.16, 0.68, dist);
        float wt = (dist - 1.18) / 0.46;
        float welt = exp(-wt * wt);
        float dt = dist / 1.18;
        float fine = ghost_grain2(px * 1.15, vec2(4.2, 8.7));
        float med = ghost_grain2(px * 0.48, vec2(12.5, 3.1));
        return (-0.73 * trench - 0.58 * exp(-dt * dt) + 0.46 * welt + 0.032 * fine + 0.023 * med) * 0.50;
    }
    if (zone_id == 5) // Plasma cannon rail (island 170)
    {
        float b = 0.0;
        float t0 = (px.y - 9.1) / 0.65;
        float t1 = (px.y - 32.15) / 0.65;
        float t2 = (px.y - 61.3) / 0.65;
        b = max(exp(-t0 * t0), max(exp(-t1 * t1), exp(-t2 * t2)));
        float edgeB = min(abs(px.x - 466.0), abs(px.x - 497.0));
        float joint = max(ghost_ramp(1.11 - edgeB),
                          ghost_ramp(0.75 - min(abs(px.y - 18.24), abs(px.y - 67.45))));
        return (-1.06 * b - 0.94 * joint) * 0.48;
    }
    // Hull lacquer + cheek + seams + bolts
    float og, ob, ocp, ocb, ocs, osl, ogl, oad;
    float h = ghost_hull_relief(px, og, ob, ocp, ocb, ocs, osl, ogl, oad);
    return h * 0.42;
}

// Smooth 3-octave procedural plasma turbulence for the Type-32 grav-drive core.
float ghost_core_fbm(vec2 p)
{
    return 0.58 * ghost_saddle_noise(p) +
           0.29 * ghost_saddle_noise(p * 2.07 + vec2(7.3, 13.1)) +
           0.13 * ghost_saddle_noise(p * 4.19 + vec2(19.7, 3.9));
}

// 3-fold mirror-symmetric Covenant magnetic containment prongs (0 deg and +/-120 deg
// around the core centerline px.y = 202.0; cy = max(px.y - 202.0, 0.0)).
float ghost_core_prong_sdf(vec2 c)
{
    float d = 1.0e9;
    // Prong 0: along +X (ang = 0, mirror-symmetric across cy = 0)
    {
        float u = c.x;
        float v = sqrt(c.y * c.y + 0.04);
        float t = clamp((u - 12.5) / 17.0, 0.0, 1.0);
        float hw = 1.05 + 2.35 * (t * t * 0.65 + t * 0.35);
        vec2 q = vec2(max(12.5 - u, u - 29.5), v - hw);
        d = min(d, length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0));
    }
    // Prongs 1 & 2: +/-120 deg (cos = -0.5, sin = +0.8660254 in mirrored cy >= 0 half)
    {
        float u = -0.5 * c.x + 0.8660254 * c.y;
        float v = abs(0.8660254 * c.x + 0.5 * c.y);
        float t = clamp((u - 12.5) / 17.0, 0.0, 1.0);
        float hw = 1.05 + 2.35 * (t * t * 0.65 + t * 0.35);
        vec2 q = vec2(max(12.5 - u, u - 29.5), v - hw);
        d = min(d, length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0));
    }
    return d;
}

// 3 sleek curved rear intake cooling gill louvers behind the grav-drive core collar.
float ghost_core_gill_sdf(float px_x, float dy)
{
    float d = 1.0e9;
    float dy14 = dy - 14.0;
    float arc = 0.0085 * dy14 * dy14;
    float ly0 = max(abs(dy - 21.0) - 5.5, 0.0);
    float ly1 = max(abs(dy - 21.0) - 7.0, 0.0);
    float ly2 = max(abs(dy - 21.0) - 8.0, 0.0);
    d = min(d, length(vec2((px_x - 355.0) - arc, ly0)) - 1.35);
    d = min(d, length(vec2((px_x - 368.0) - arc, ly1)) - 1.35);
    d = min(d, length(vec2((px_x - 381.0) - arc, ly2)) - 1.35);
    return d;
}

// Analytic relief height field for the Ghost grav-drive plasma core & containment bay.
float ghost_core_height(vec2 px)
{
    float dy = max(px.y - 202.0, 0.0);
    vec2 c = vec2((px.x - 434.0) / 1.04, dy);
    float r = length(c);
    float ang = atan(c.y, c.x);
    float p_d = ghost_core_prong_sdf(c);
    float prong_m = ghost_step(0.9, -0.35, p_d);

    float r_norm = min(r / 21.0, 1.0);
    float bowl = -1.35 * (1.0 - r_norm * r_norm) * ghost_step(21.5, 19.5, r);
    float collar = 0.72 * ghost_step(19.6, 21.6, r) * ghost_step(29.8, 27.6, r);
    float tr_t = (r - 30.2) / 1.05;
    float or_t = (r - 41.5) / 0.85;
    float trench = -0.85 * exp(-tr_t * tr_t);
    float outer_ring = -0.42 * exp(-or_t * or_t);
    float coil = -0.45 * ghost_step(0.72, 0.88, cos(6.0 * ang))
                 * ghost_step(22.4, 23.6, r) * ghost_step(27.8, 26.6, r);
    float prong_h = (0.85 + 0.25 * ghost_step(1.6, 0.2, abs(p_d + 1.0))) * prong_m;
    float g_d = ghost_core_gill_sdf(px.x, dy);
    float gill_h = -0.78 * ghost_step(0.8, -0.6, g_d);
    return (bowl * (1.0 - prong_m) + collar + trench + outer_ring + coil + prong_h + gill_h) * 0.55;
}

// Main unified Ghost R7 PBR evaluator (compute-safe + fragment-safe).
//
// Parameters:
//   quality     : 2 = primary / sharp specular (full relief slopes + micro-grain),
//                 1 = secondary diffuse/rough bounce (fast analytic PBR, no extra FD taps)
//   profile     : GHOST_PROFILE_HULL (0), GHOST_PROFILE_SELF_ILLUM (1), GHOST_PROFILE_DIFFUSE_SHINE (2)
//   uv0         : base atlas UV (raw * base_map_scale)
//   dux0, duy0  : UV screen-space differentials (for saddle micro-grain anti-aliasing)
//   b0_srgb     : stock Xbox vehicles/ghost/bitmaps/ghost diffuse (sRGB [0,1])
//   multi_rgb   : stock Xbox vehicles/ghost/bitmaps/ghost multi (R=gloss, G=self-illum)
//   base_em     : classic shader emission
//   geo_n       : unit geometric normal (world space)
//   shaded_n    : unit interpolated vertex normal (world space)
//   view_dir    : unit vector from surface toward camera/ray origin (world space)
//   T, B        : unit UV tangent / bitangent vectors (world space)
void ghost_pbr_eval(
    int quality,
    int profile,
    float local_z,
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
    vec2 px = fract(uv0) * 512.0;
    vec3 b0 = clamp(b0_srgb, vec3(0.0), vec3(1.0));
    float luma = dot(b0, vec3(0.26, 0.61, 0.13));
    float gloss = clamp(multi_rgb.r, 0.0, 1.0);
    float em_mask = clamp(multi_rgb.g, 0.0, 1.0);

    // Multi-scale deterministic atlas noise (matching r3/build.py, r6/reconstruct.py, r7/metal.py)
    float coarse  = ghost_saddle_noise(px * 0.082);
    float fleck   = ghost_saddle_noise(px * 0.453 + vec2(3.7, 11.9));
    float fine    = ghost_saddle_noise(px * 2.05 + vec2(19.1, 5.3));
    float micro   = ghost_saddle_noise(px * 4.0 + vec2(7.7, 23.4));
    float brushed = ghost_saddle_noise(vec2(px.x * 2.83, px.y * 0.166) + vec2(13.2, 4.1));
    float patina  = ghost_grain2(px * 0.062, vec2(2.3, 9.1));
    float mid_g   = ghost_grain2(px * 0.24, vec2(14.7, 6.2));
    float fine_g  = ghost_grain2(px * 1.15, vec2(5.1, 21.8));
    float brush_g = ghost_grain2(vec2(px.x * 1.10, px.y * 0.14), vec2(8.4, 1.9));

    // Stock high-frequency detail proxy (centered around 0) without baked gradient bias.
    float shade = luma;
    float alloy = ghost_sat(0.38 + 0.51 * shade + 0.22 * fleck + 0.14 * fine);

    // Default neutral Covenant bare alloy substrate (other minor UV islands).
    vec3 rgb = vec3(0.24 * alloy, 0.28 * alloy, 0.335 * alloy);
    vec3 spec = vec3(0.048 + 0.19 * alloy, 0.054 + 0.20 * alloy, 0.063 + 0.21 * alloy);
    float rough = 0.54 - 0.23 * alloy + 0.075 * fleck;
    float coat = 0.0;
    float pearl_w = 0.0;
    float glow = 0.0;
    vec2 slope = vec2(0.0);
    int zone_id = 0;

    // Identify primary Ghost UV chart zones cleanly.
    bool in_hub_box = (px.x >= 0.0 && px.x <= 114.0 && px.y >= 362.0 && px.y <= 478.0);
    float r_hub = length(px - vec2(55.6, 418.9));
    bool is_hub = in_hub_box && ((profile == GHOST_PROFILE_DIFFUSE_SHINE) || (r_hub < 48.0 && px.y < 465.0));
    bool is_seat = (px.x > 451.0 && px.x < 511.5 && px.y > 264.0 && px.y < 389.0);
    bool is_rail = (px.x > 454.0 && px.x < 510.5 && px.y >= 0.0 && px.y < 90.0);
    bool is_self_illum = (profile == GHOST_PROFILE_SELF_ILLUM) ||
                         (px.x > 326.0 && px.x < 484.0 && px.y > 198.0 && px.y < 274.0 && em_mask > 0.08);
    float arc_sdf = ghost_arc_panel_sdf(px);
    bool is_arc = (px.x > 294.0 && px.x < 454.0 && px.y > 58.0 && px.y < 184.0 && arc_sdf < 1.8);
    bool is_joint = (px.x > 88.0 && px.x < 191.0 && px.y > 154.0 && px.y < 277.0) &&
                    ((b0.g - b0.b > -0.015) || (px.x > 102.0 && px.x < 176.0 && px.y > 168.0 && px.y < 262.0 && b0.r > b0.b * 0.94));
    bool is_warm126 = (px.x > 236.0 && px.x < 346.0 && px.y > 384.0 && px.y < 476.0 && (b0.r - b0.b > 0.012));
    bool is_strip_other = ((px.x > 18.0 && px.x < 84.0 && px.y > 464.0 && px.y < 510.0) ||
                           (px.x > 400.0 && px.x < 495.0 && px.y > 386.0 && px.y < 509.0));
    bool is_apron = (px.x > 48.0 && px.x < 84.0 && px.y > 150.0 && px.y < 194.0);

    if (is_self_illum)
    {
        // Covenant Type-32 Grav-Drive Plasma Core (chart 895, mirrored across px.y = 202.0):
        // Replaces the low-res 256px DXT1 self-illum orb smear with a machined titanium
        // 3-prong containment assembly, concave sapphire lens, multi-layer parallax plasma
        // nucleus, electric-cobalt containment tendrils, and crisp tangent-space normal relief.
        float dy = max(px.y - 202.0, 0.0);
        vec2 c = vec2((px.x - 434.0) / 1.04, dy);
        float r = length(c);
        float ang = atan(c.y, c.x);

        float p_d = ghost_core_prong_sdf(c);
        float prong_m = ghost_step(0.85, -0.35, p_d);
        float aperture_m = ghost_step(21.0, 19.4, r) * (1.0 - prong_m);

        float bezel_inner = ghost_step(19.4, 20.6, r) * ghost_step(22.4, 21.1, r);
        float bezel_body = ghost_step(20.0, 21.5, r) * ghost_step(29.6, 27.8, r);
        float tr_t = (r - 30.2) / 1.05;
        float or_t = (r - 41.5) / 0.85;
        float trench = exp(-tr_t * tr_t);
        float outer_ring = exp(-or_t * or_t);
        float coil_m = ghost_step(0.72, 0.88, cos(6.0 * ang))
                     * ghost_step(22.4, 23.6, r) * ghost_step(27.8, 26.6, r);

        float g_d = ghost_core_gill_sdf(px.x, dy);
        float gill_cavity = ghost_step(0.7, -0.5, g_d);
        float gill_core = ghost_step(-0.15, -1.25, g_d);

        // Dark brushed Covenant violet-titanium containment housing
        float c_grain = ghost_saddle_noise(vec2(px.x, dy) * 0.45);
        float c_brush = ghost_saddle_noise(vec2(px.x * 2.1, dy * 0.25));
        rgb = vec3(0.068 + 0.014 * c_grain + 0.010 * c_brush,
                   0.068 + 0.013 * c_grain + 0.009 * c_brush,
                   0.098 + 0.018 * c_grain + 0.013 * c_brush);
        spec = vec3(0.105, 0.112, 0.140);
        rough = 0.37 + 0.06 * c_brush + 0.04 * c_grain;

        // Machined titanium collar bezel & inner chamfered lip
        vec3 col_bezel = vec3(0.145, 0.152, 0.188);
        rgb = mix(rgb, col_bezel, bezel_body * 0.70);
        spec = mix(spec, vec3(0.185, 0.195, 0.228), bezel_body * 0.70);
        rough = mix(rough, 0.27 + 0.04 * c_brush, bezel_body * 0.70);

        rgb = mix(rgb, col_bezel * 1.42, bezel_inner * 0.65);
        spec = mix(spec, vec3(0.26, 0.28, 0.33), bezel_inner * 0.65);
        rough = mix(rough, 0.21, bezel_inner * 0.65);

        // 3 sculpted dark metallic magnetic containment prongs with bright center spine
        float prong_ridge = ghost_step(1.3, 0.0, abs(p_d + 1.0)) * prong_m;
        vec3 col_prong = vec3(0.088, 0.094, 0.125) + vec3(0.085) * prong_ridge;
        rgb = mix(rgb, col_prong, prong_m);
        spec = mix(spec, vec3(0.16, 0.175, 0.215) + vec3(0.09) * prong_ridge, prong_m);
        rough = mix(rough, 0.29 - 0.07 * prong_ridge, prong_m);

        // Recessed channels, mechanical coil notches & cooling gill cavities
        float dark_recess = max(trench * 0.82, max(outer_ring * 0.55, max(coil_m * 0.72, gill_cavity * 0.86)));
        rgb *= (1.0 - dark_recess);
        spec *= (1.0 - dark_recess * 0.75);
        rough = mix(rough, 0.68, dark_recess * 0.75);

        // Deep sapphire dielectric crystal lens over the plasma core aperture
        rgb = mix(rgb, vec3(0.012, 0.022, 0.048), aperture_m);
        spec = mix(spec, vec3(0.055, 0.068, 0.092), aperture_m);
        rough = mix(rough, 0.09, aperture_m);

        // Volumetric multi-layer parallax plasma interior (seamlessly mirror-symmetric at dy = 0)
        float ndotv = clamp(dot(shaded_n, view_dir), 0.08, 1.0);
        vec2 view_tb = vec2(dot(view_dir, T), dot(view_dir, B)) / (ndotv + 0.40);
        float p_fade = ghost_step(21.0, 11.0, r);

        // Layer 1: Deep concentrated incandescent white-cyan plasma nucleus
        vec2 d1 = c - view_tb * (5.5 * p_fade);
        float r1 = length(d1);
        float n1 = ghost_core_fbm(vec2(d1.x, abs(d1.y)) * 0.15 + vec2(3.1, 7.4));
        float nuc_hot = exp(-(r1 * r1) / (2.0 * 3.8 * 3.8)) * (0.90 + 0.25 * n1);
        float nuc_mid = exp(-(r1 * r1) / (2.0 * 7.6 * 7.6)) * (0.85 + 0.30 * n1);

        // Layer 2: Mid volumetric electric-cobalt containment corona & 3-prong plasma tendrils
        vec2 d2 = c - view_tb * (2.6 * p_fade);
        float r2 = length(d2);
        float ang2 = atan(abs(d2.y), d2.x);
        float n2 = ghost_core_fbm(vec2(d2.x, abs(d2.y)) * 0.13 + vec2(14.3, 5.1));
        float n3 = ghost_core_fbm(vec2(d2.x, abs(d2.y)) * 0.28 + vec2(1.9, 18.7));
        float prong_arc = pow(ghost_sat(0.5 + 0.5 * cos(3.0 * (ang2 + 0.28 * n2))), 4.0);
        float ring_wave = pow(ghost_sat(0.5 + 0.5 * sin(r2 * 0.52 - 5.2 * n2 + 2.4 * n3)), 2.5);
        float shell = exp(-(r2 * r2) / (2.0 * 11.8 * 11.8)) * ghost_step(20.6, 14.0, r);
        float tendril = shell * (0.30 + 0.95 * ring_wave + 0.70 * prong_arc * ghost_step(2.5, 9.0, r2));

        // Grazing Fresnel electric-cobalt containment aura & subtle inner bezel plasma bleed
        float fresnel = pow(1.0 - ndotv, 2.4) * ghost_step(20.6, 16.0, r) * ghost_step(7.0, 15.5, r);
        float lip_t = (r - 20.1) / 0.85;
        float lip_bleed = exp(-lip_t * lip_t) * (1.0 - prong_m);

        // Pinpoint ionized emitter tips at the 3 magnetic prong ends
        float tip_d = min(length(c - vec2(13.0, 0.0)),
                          length(c - vec2(-6.5, 11.2583)));
        float tip_glow = exp(-(tip_d * tip_d) / (2.0 * 1.15 * 1.15)) * ghost_step(1.2, -0.2, p_d);

        vec3 core_em = aperture_m * (vec3(3.20, 4.80, 6.60) * nuc_hot +
                                     vec3(0.42, 1.65, 3.80) * nuc_mid +
                                     vec3(0.04, 0.42, 1.95) * tendril +
                                     vec3(0.03, 0.26, 1.25) * fresnel) +
                       vec3(0.06, 0.42, 1.55) * lip_bleed +
                       vec3(0.55, 1.65, 3.40) * tip_glow +
                       vec3(0.04, 0.32, 1.35) * (gill_core * gill_core);

        // Tangent-space normal relief for primary / sharp specular rays
        vec3 n_core = shaded_n;
        if (quality >= 2)
        {
            float eps = 0.45;
            float h0 = ghost_core_height(px);
            float hx = ghost_core_height(px + vec2(eps, 0.0));
            float hy = ghost_core_height(px + vec2(0.0, eps));
            vec2 c_slope = clamp(vec2(-(hx - h0), -(hy - h0)) / eps, vec2(-0.75), vec2(0.75));
            // Smoothly damp tangent slope across the centerline symmetry seam (px.y = 202.0)
            c_slope.y *= ghost_step(0.0, 1.2, dy);
            if (dot(c_slope, c_slope) > 1.0e-8)
            {
                vec3 bump = T * c_slope.x + B * c_slope.y;
                n_core = normalize(n_core + bump - dot(bump, n_core) * n_core);
                if (dot(n_core, geo_n) < 0.15)
                    n_core = normalize(mix(geo_n, n_core, 0.5));
            }
        }

        out_diffuse = pow(max(rgb, vec3(0.0)), vec3(2.2));
        out_f0 = clamp(spec, vec3(0.008), vec3(0.95));
        out_f90 = mix(vec3(1.0), vec3(0.82, 0.94, 1.0), aperture_m);
        out_rough = clamp(rough, 0.085, 0.96);
        out_emission = max(core_em, vec3(0.0));
        out_n = n_core;
        return;
    }
    else if (is_hub)
    {
        // Exact R7 metal.py::hub — machined circular side cover with dome, collar, 3 clamps, slots, lathe grain
        zone_id = 1;
        float r, cut_m, roll, tab_m, slot_m, stud_m, rel_unused;
        ghost_hub_fields(px, r, cut_m, roll, tab_m, slot_m, stud_m, rel_unused);
        float scuff = ghost_step(1.13, 2.58, 0.75 * mid_g + 0.36 * fine_g + 0.44 * brush_g + 0.44 * patina);
        float radial = sin(7.45 * r + 0.18 * mid_g);
        float silver = ghost_step(-0.1, 1.19, 0.43 + 0.134 * patina + 0.082 * mid_g + 0.067 * brush_g);
        float wear = ghost_sat(0.19 + 0.35 * silver + 0.116 * scuff + 0.36 * roll);
        float seam = max(cut_m, slot_m);
        float value = 0.107 + 0.219 * wear + 0.009 * patina + 0.008 * mid_g + 0.009 * fine_g + 0.015 * radial;
        float sp = 0.087 + 0.197 * wear + 0.007 * mid_g;
        rough = 0.377 - 0.131 * wear + 0.021 * mid_g + 0.021 * fine_g + 0.022 * radial;
        float rim1 = (r - 26.7) / 0.49;
        float rim2 = (r - 30.8) / 0.55;
        float rim = exp(-rim1 * rim1) + exp(-rim2 * rim2);
        value += 0.055 * rim;
        value = mix(value, 0.446 + 0.017 * patina + 0.018 * brush_g, tab_m);
        sp = mix(sp, 0.376, tab_m);
        value = value * (1.0 - 0.715 * seam) + 0.40 * stud_m;
        sp = sp * (1.0 - 0.87 * seam) + 0.31 * stud_m;
        rough += 0.17 * seam - 0.34 * stud_m;
        rgb = value * vec3(0.971, 1.0, 1.036);
        spec = sp * vec3(0.975, 1.0, 1.025);
        coat = 0.033;
    }
    else if (is_arc)
    {
        // Exact R7 metal.py::arc — curved upper bronze-gold ribbed plate, bright lip, 3 pins, 20 grooves
        zone_id = 2;
        float dist = -arc_sdf;
        float lip = ghost_step(3.4, 1.9, dist) * ghost_step(-0.5, 0.45, dist);
        float border = 1.0 - ghost_step(0.25, 1.04, min(abs(dist - 0.02), abs(dist - 3.08)));
        float grooves = ghost_arc_grooves(px);
        float pin = min(length(px - vec2(322.0, 76.8)),
                    min(length(px - vec2(405.1, 106.5)),
                        length(px - vec2(419.7, 131.3))));
        float stud = ghost_step(1.78, 0.92, pin);
        float seam = max(max(ghost_step(0.84, 0.21, grooves), border), ghost_step(2.71, 1.88, pin));
        float bt = (grooves - 1.06) / 0.46;
        float bevel = exp(-bt * bt);
        float scuff = ghost_step(1.13, 2.58, 0.75 * mid_g + 0.36 * fine_g + 0.44 * brush_g + 0.44 * patina);
        float rimfade = ghost_step(0.0, 13.0, dist);
        float exposed = ghost_sat(0.21 + 0.59 * rimfade + 0.071 * mid_g + 0.106 * patina + 0.078 * brush_g);
        float rub = ghost_step(0.2, 0.97, scuff + bevel * 0.5 + lip * 0.27);
        float value = (0.109 + 0.143 * exposed + 0.061 * rub + 0.012 * brush_g + 0.009 * fine_g) + 0.081 * lip;
        float sp = (0.052 + 0.112 * exposed + 0.071 * rub + 0.044 * bevel) + 0.087 * lip;
        rough = 0.478 - 0.107 * exposed - 0.069 * rub + 0.028 * mid_g + 0.018 * fine_g;
        // Attenuation here precedes gamma expansion. Keep fasteners and physical slots.
        float ink = 0.715 - 0.155 * smoothstep(0.30, 0.80, -local_z);
        value = value * (1.0 - ink * seam) + 0.40 * stud;
        sp = sp * (1.0 - 0.87 * seam) + 0.31 * stud;
        rough += 0.17 * seam - 0.34 * stud;
        rgb = value * vec3(1.0, 0.856 + 0.144 * lip, 0.719 + 0.28 * lip);
        spec = sp * vec3(1.0, 0.811 + 0.185 * lip, 0.621 + 0.36 * lip);
        // Outer silvery edging trim around dist in [-1.8..+0.8]
        float outer_trim = ghost_ramp((1.72 - abs(arc_sdf + 0.98)) / 0.62) * ghost_step(0.2, -0.8, dist);
        rgb = mix(rgb, vec3(0.224, 0.227, 0.241) * (1.0 + 0.13 * brushed + 0.135 * fleck), outer_trim);
        spec = mix(spec, vec3(0.193, 0.183, 0.167), outer_trim);
        rough = mix(rough, 0.339 + 0.093 * brushed, outer_trim);
        coat = 0.033;
    }
    else if (is_joint)
    {
        // Exact R7 metal.py::joint — darker swept bronze-gold wing joint (tone = 0.627), 11 grooves
        zone_id = 3;
        float dbox = min(min(px.x - 90.0, 188.0 - px.x), min(px.y - 156.0, 274.0 - px.y));
        float lip = ghost_step(1.7, 0.6, dbox) * 0.5;
        float grooves = ghost_joint_grooves(px);
        float seam = ghost_step(0.84, 0.21, grooves);
        float bt = (grooves - 1.06) / 0.46;
        float bevel = exp(-bt * bt);
        float scuff = ghost_step(1.13, 2.58, 0.75 * mid_g + 0.36 * fine_g + 0.44 * brush_g + 0.44 * patina);
        float rimfade = ghost_step(0.0, 10.0, dbox);
        float exposed = ghost_sat(0.21 + 0.59 * rimfade + 0.071 * mid_g + 0.106 * patina + 0.078 * brush_g);
        float rub = ghost_step(0.2, 0.97, scuff + bevel * 0.5 + lip * 0.27);
        float value = (0.109 + 0.143 * exposed + 0.061 * rub + 0.012 * brush_g + 0.009 * fine_g) * 0.627 + 0.081 * lip;
        float sp = (0.052 + 0.112 * exposed + 0.071 * rub + 0.044 * bevel) * 0.627 + 0.087 * lip;
        rough = 0.478 - 0.107 * exposed - 0.069 * rub + 0.028 * mid_g + 0.018 * fine_g;
        value *= (1.0 - 0.715 * seam);
        sp *= (1.0 - 0.87 * seam);
        rough += 0.17 * seam;
        rgb = value * vec3(1.0, 0.856 + 0.144 * lip, 0.719 + 0.28 * lip);
        spec = sp * vec3(1.0, 0.811 + 0.185 * lip, 0.621 + 0.36 * lip);
        coat = 0.033;
    }
    else if (is_seat)
    {
        // Exact R6 seat.py + reconstruct.py::rebuild — layered cockpit saddle
        zone_id = 4;
        float grey = dot(b0, vec3(0.27, 0.57, 0.16));
        float guide = ghost_step(0.087, 0.58, grey) * 0.86 + 0.14 * ghost_step(0.08, 0.45, gloss);
        float dist = ghost_seat_paths(px);
        float d_cen = max(0.0, 510.0 - px.x);
        float a_b = 1.0 - pow((px.y - 348.0) / 28.0, 2.0) - pow(d_cen / 15.0, 2.0);
        float b_p = 1.0 - pow((px.y - 307.0) / 18.0, 2.0) - pow(d_cen / 25.5, 2.0);
        float pad_m = max(ghost_step(-0.16, 0.21, a_b) * ghost_step(321.0, 332.0, px.y),
                          ghost_step(-0.27, 0.13, b_p));
        float rail_m = (1.0 - ghost_step(2.1, 4.6, abs(d_cen - 17.6)))
                     * ghost_step(313.0, 319.0, px.y) * ghost_step(356.0, 352.0, px.y);
        float broad = ghost_grain2(px * 0.13, vec2(3.1, 17.4));
        float scrape = ghost_grain2(vec2(px.x * 0.14, px.y * 1.12), vec2(9.2, 4.8));
        float cross_g = ghost_grain2(vec2(px.x * 1.05, px.y * 0.15), vec2(2.7, 14.3));
        float score = 0.74 * guide + 0.066 * broad + 0.082 * mid_g + 0.055 * fine_g + 0.048 * scrape + 0.031 * cross_g;
        float trench = 1.0 - ghost_step(0.16, 0.68, dist);
        float wt = (dist - 1.18) / 0.46;
        float welt = exp(-wt * wt);
        float et = (dist - 1.45) / 0.87;
        float edge_m = exp(-et * et);
        float stripped = ghost_step(0.385, 0.56, score + 0.135 * edge_m);
        float residue = ghost_step(-0.34, 1.63, 0.43 * broad + 0.52 * mid_g + 0.22 * scrape + 0.30 * cross_g + 0.24 * fine_g);
        stripped *= (1.0 - 0.69 * residue);
        float fleck_s = ghost_step(1.40, 2.72, mid_g + 0.47 * fine_g + 0.28 * scrape)
                      * ghost_step(0.09, 0.43, guide + edge_m * 0.27);
        float scuff_s = ghost_step(0.09, 0.75, score);
        float steel = max(fleck_s, stripped);
        float v = 0.118 + 0.016 * pad_m + 0.047 * rail_m + 0.132 * scuff_s + 0.16 * steel + 0.076 * welt + 0.047 * guide;
        v += 0.009 * fine_g + 0.008 * broad + 0.025 * scrape * steel + 0.014 * cross_g * steel;
        v *= (1.0 - 0.69 * trench);
        rgb = vec3(v * 0.927, v * 0.997, v * (1.049 + 0.048 * rail_m));
        float sp = (0.034 + 0.024 * rail_m + 0.106 * steel + 0.057 * welt + 0.021 * scuff_s) * (1.0 - 0.76 * trench);
        spec = vec3(sp * 0.965, sp, sp * 1.035);
        rough = 0.472 + 0.024 * pad_m - 0.075 * rail_m - 0.137 * steel + 0.194 * trench - 0.083 * welt
              + 0.024 * fine_g + 0.032 * mid_g + 0.029 * scrape;
        float pad = 1.-clamp(steel+rail_m,0.,1.);
        rough = mix(rough,.704+.03*fleck,pad);
        spec = mix(spec,vec3(.032),pad);
        coat = .205*steel+.098*rail_m;
    }
    else if (is_rail)
    {
        // Exact R3 build.py::strip + bands + rail — twin plasma cannons brushed steel & dark joints
        zone_id = 5;
        float mod_s = 0.94 + 0.26 * fleck + 0.20 * brushed + 0.18 * (luma - 0.16);
        rgb = vec3(0.122, 0.131, 0.145) * mod_s;
        spec = vec3(0.128, 0.140, 0.152);
        rough = 0.359 + 0.093 * brushed + 0.055 * fleck;
        float t0 = (px.y - 9.1) / 0.65;
        float t1 = (px.y - 32.15) / 0.65;
        float t2 = (px.y - 61.3) / 0.65;
        float bands = max(exp(-t0 * t0), max(exp(-t1 * t1), exp(-t2 * t2)));
        rgb = mix(rgb, vec3(0.059, 0.057, 0.076), bands);
        spec = mix(spec, vec3(0.042, 0.043, 0.050), bands);
        rough = mix(rough, 0.63, bands);
        float edgeBand = min(abs(px.x - 466.0), abs(px.x - 497.0));
        float dark_strip = ghost_ramp(3.1 - edgeBand);
        float joint = max(ghost_ramp(1.11 - edgeBand),
                          ghost_ramp(0.75 - min(abs(px.y - 18.24), abs(px.y - 67.45))));
        rgb = mix(rgb, vec3(0.052, 0.053, 0.066), dark_strip);
        spec = mix(spec, vec3(0.032, 0.032, 0.034), dark_strip);
        rough = mix(rough, 0.635, dark_strip);
        rgb = mix(rgb, vec3(0.013, 0.017, 0.019), joint);
        spec = mix(spec, vec3(0.016, 0.016, 0.016), joint);
        rough = mix(rough, 0.665, joint);
    }
    else if (is_warm126)
    {
        // Lower warm bronze inlay (island 126)
        float mod_w = 1.0 + 0.23 * brushed + 0.13 * coarse + 0.12 * fleck;
        rgb = vec3(0.158, 0.129, 0.111) * mod_w;
        spec = vec3(0.099, 0.074, 0.049);
        rough = 0.458 + 0.07 * brushed + 0.046 * fleck;
    }
    else if (is_strip_other)
    {
        // Bare Covenant steel struts & trim (islands 2, 1000)
        float mod_s = 0.94 + 0.26 * fleck + 0.20 * brushed + 0.22 * (luma - 0.16);
        rgb = vec3(0.122, 0.131, 0.145) * mod_s;
        spec = vec3(0.128, 0.140, 0.152);
        rough = 0.359 + 0.093 * brushed + 0.055 * fleck;
    }
    else
    {
        // Primary Covenant Iridescent Purple Lacquer Hull (charts 104, 119, 186, 425) +
        // engraved panel seams, 8 rivets, titanium cheek + glowing blue bars, red emblem,
        // crown band, wing lozenges, chipped collar paint, and under-seat silver apron!
        zone_id = 6;
        // Softly detect hull skin vs small bare-metal secondary islands using UV + stock purple hue
        float purple_hue = ghost_step(-0.01, 0.035, max(b0.r, b0.b) - b0.g);
        float in_main_hull = (px.x < 473.0 && px.y < 488.0) ? 1.0 : 0.0;
        float skin = in_main_hull * max(purple_hue, ghost_step(0.06, 0.18, b0.b));
        skin *= ghost_ramp((arc_sdf - 0.1) / 1.25);

        float mod_skin = 1.0 + 0.214 * coarse + 0.132 * fleck + 0.077 * fine + 0.097 * (luma - 0.14);
        rgb = mix(rgb, vec3(0.197, 0.125, 0.237) * mod_skin, skin);
        spec = mix(spec, vec3(0.019, 0.013, 0.025), skin);
        rough = mix(rough, 0.368 + 0.092 * coarse + 0.061 * fleck, skin);

        // Blue-green pearlescent cloud mottling from stock texture (r3/build.py lines 119-121)
        float shift = ghost_sat((b0.b - b0.r - 0.03) * 5.0) * ghost_sat((b0.g - b0.r + 0.04) * 9.0);
        float flame = ghost_sat(0.13 + 0.71 * shift + 0.24 * coarse + 0.21 * fleck);
        float sf = skin * flame;
        rgb = mix(rgb, vec3(0.089, 0.146, 0.196) * (1.0 + 0.16 * fine), sf);
        spec = mix(spec, vec3(0.016, 0.027, 0.044), sf);
        rough = mix(rough, 0.41, sf);

        // Crisp red Covenant oval emblem & datum marks (r3/build.py lines 61-68)
        float red = 0.0;
        if (px.x > 235.0 && px.x < 285.0 && px.y > 248.0 && px.y < 286.0)
        {
            float ov_out = length((px - vec2(259.9, 267.0)) / vec2(20.0, 12.1));
            float ov_in  = length((px - vec2(263.8, 269.5)) / vec2(14.87, 8.41));
            red = ghost_ramp((1.016 - ov_out) * 34.0) * ghost_ramp((ov_in - 0.98) * 27.0);
            float stamp_d = min(length(px - vec2(275.45, 254.25)) - 1.48,
                                length(px - vec2(245.10, 279.43)) - 1.48);
            stamp_d = min(stamp_d, ghost_seg_dist(px, vec2(245.0, 270.3), vec2(264.0, 270.3)) - 2.1);
            stamp_d = min(stamp_d, length(px - vec2(264.0, 270.3)) - 2.0);
            stamp_d = min(stamp_d, ghost_seg_dist(px, vec2(257.0, 265.5), vec2(264.4, 265.5)) - 0.55);
            red = max(red, ghost_step(0.65, -0.25, stamp_d));
            rgb = mix(rgb, vec3(0.395, 0.017, 0.046) * (1.0 + 0.07 * fine), red);
            spec = mix(spec, vec3(0.032, 0.029, 0.035), red);
            rough = mix(rough, 0.48 + 0.043 * fine, red);
        }

        // Relief, panel seams, bolts, titanium cheek, light bar slot & glow
        float groove, bolt, cheek_plate, cheek_border, cheek_stroke, slot_d, glow_m, ad_unused;
        ghost_hull_relief(px, groove, bolt, cheek_plate, cheek_border,
                          cheek_stroke, slot_d, glow_m, ad_unused);
        groove *= skin;
        cheek_plate *= skin;
        cheek_border *= skin;
        cheek_stroke *= skin;

        // Silvery collar edging trim along bronze upper plate
        float collar_trim = ghost_ramp((1.72 - abs(arc_sdf + 0.98)) / 0.62);
        rgb = mix(rgb, vec3(0.224, 0.227, 0.241) * (1.0 + 0.13 * brushed + 0.135 * fleck), collar_trim);
        spec = mix(spec, vec3(0.193, 0.183, 0.167), collar_trim);
        rough = mix(rough, 0.339 + 0.093 * brushed, collar_trim);

        // Dark recessed panel seams & bolt collars
        float ink = 1.0 - 0.20 * smoothstep(0.30, 0.80, -local_z);
        rgb = mix(rgb, vec3(0.054, 0.038, 0.073), ink * groove);
        spec = mix(spec, vec3(0.018, 0.015, 0.021), groove);
        rough = mix(rough, 0.68, groove);

        // Bright recessed fastener bolt heads
        rgb = mix(rgb, vec3(0.214, 0.194, 0.197), bolt);
        spec = mix(spec, vec3(0.258, 0.225, 0.218), bolt);
        rough = mix(rough, 0.26, bolt);

        // Titanium cheek panel, dark border undercut, chased lines, rolled lip & blue glow bars
        rgb = mix(rgb, vec3(0.219, 0.225, 0.249) * (1.0 + 0.22 * brushed + 0.18 * coarse), cheek_plate);
        spec = mix(spec, vec3(0.109, 0.114, 0.123), cheek_plate);
        rough = mix(rough, 0.368 + 0.098 * brushed + 0.052 * fleck, cheek_plate);

        rgb = mix(rgb, vec3(0.030, 0.030, 0.040), cheek_border);
        spec = mix(spec, vec3(0.027, 0.027, 0.029), cheek_border);
        rough = mix(rough, 0.644, cheek_border);

        rgb = mix(rgb, vec3(0.046, 0.045, 0.063), cheek_stroke);
        spec = mix(spec, vec3(0.029, 0.029, 0.036), cheek_stroke);
        rough = mix(rough, 0.621, cheek_stroke);

        // Metal crown strip & recessed stripe (r3/build.py lines 152-155)
        float band = skin * ghost_ramp((9.9 + 0.031 * (px.x - 250.0) - px.y) * 2.0)
                   * ghost_ramp((px.x - 227.0) * 0.6) * ghost_ramp((365.0 - px.x) * 0.59);
        float stripe = band * ghost_ramp(1.0 - abs(px.y - 7.6 - 0.033 * (px.x - 250.0)));
        rgb = mix(rgb, vec3(0.189, 0.195, 0.218) * (1.0 + 0.24 * brushed), band);
        spec = mix(spec, vec3(0.129, 0.147, 0.170), band);
        rough = mix(rough, 0.37 + 0.052 * brushed, band);
        rgb = mix(rgb, vec3(0.037, 0.041, 0.054), stripe);
        spec = mix(spec, vec3(0.033, 0.032, 0.031), stripe);
        rough = mix(rough, 0.64, stripe);

        // Display barrel recess, rolled metallic lip, end caps & twin glowing blue light bars
        float slot_rec = ghost_ramp(5.68 - slot_d);
        rgb = mix(rgb, vec3(0.037, 0.046, 0.075), slot_rec);
        spec = mix(spec, vec3(0.033, 0.031, 0.040), slot_rec);
        rough = mix(rough, 0.589, slot_rec);

        float lip_bar = ghost_ramp((1.0 - abs(slot_d - 6.8)) * 1.52) * cheek_plate;
        rgb = mix(rgb, vec3(0.218, 0.225, 0.282) * (1.0 + 0.214 * brushed), lip_bar);
        spec = mix(spec, vec3(0.211, 0.219, 0.258), lip_bar);
        rough = mix(rough, 0.259, lip_bar);

        float cap_m = max(ghost_ramp(1.14 - length(px - vec2(233.0, 138.0))),
                          ghost_ramp(1.14 - length(px - vec2(315.0, 138.0))));
        rgb = mix(rgb, vec3(0.243, 0.250, 0.285), cap_m);
        spec = mix(spec, vec3(0.180, 0.185, 0.212), cap_m);
        rough = mix(rough, 0.245, cap_m);

        glow = glow_m;
        rgb = mix(rgb, vec3(0.068, 0.183, 0.384), glow);
        spec = mix(spec, vec3(0.057, 0.061, 0.085), glow);
        rough = mix(rough, 0.133, glow);

        // Bare metal chipped paint along collars & seams (r3/build.py lines 190-192)
        float chip_field = 0.53 * fleck + 0.37 * fine + 0.24 * micro + 0.40 * coarse;
        float hotspot = ghost_ramp((chip_field - 0.20) * 7.0)
                      * max(groove, 0.74 * ghost_ramp(6.0 - abs(arc_sdf))) * skin;
        rgb = mix(rgb, vec3(0.360, 0.352, 0.415), hotspot);
        spec = mix(spec, vec3(0.145, 0.126, 0.178), hotspot);
        rough = mix(rough, 0.321, hotspot);

        // Clearcoat mask + contact scour + collar edge-flake wear (r3/build.py lines 205-215)
        float coat_mask = skin * (1.0 - cheek_plate) * (1.0 - band) * (1.0 - groove)
                        * (1.0 - red) * (1.0 - bolt) * (1.0 - hotspot) * (1.0 - collar_trim);
        float mottle = ghost_saddle_noise(px * 0.211 + vec2(4.9, 17.2)) + 0.47 * fleck + 0.26 * fine;
        float scour = coat_mask * ghost_ramp(0.36 + 1.32 * mottle + 0.50 * coarse);
        float edge_flake = coat_mask * ghost_ramp((1.26 * fleck + 0.88 * fine + 0.53 * micro - 0.48) * 6.0)
                         * ghost_ramp(1.0 - abs(arc_sdf - 3.0) / 11.0);
        float aluminum = cheek_plate * (1.0 - cheek_border) * (1.0 - cheek_stroke) * ghost_ramp(slot_d - 6.1);
        rough += coat_mask * (0.043 * fine - 0.089 * scour) + aluminum * (0.16 * fleck + 0.051 * fine);
        spec *= (1.0 + 0.46 * scour - 0.073 * coat_mask + 0.21 * coarse * coat_mask);
        rgb *= (1.0 + 0.034 * micro + coat_mask * (0.098 * fine + 0.119 * mottle) + 0.17 * aluminum * fleck);
        rgb = mix(rgb, vec3(0.235, 0.295, 0.390), edge_flake);
        spec = mix(spec, vec3(0.097, 0.113, 0.161), edge_flake);
        rough = mix(rough, 0.337, edge_flake);

        // 4 dark wing lozenges & bright metallic pinpricks (r3/build.py lines 217-222)
        if (px.x > 196.0 && px.x < 250.0 && px.y > 170.0 && px.y < 190.0)
        {
            const vec2 loz[4] = vec2[4](
                vec2(204.0, 177.45), vec2(222.0, 178.90),
                vec2(231.5, 180.80), vec2(241.0, 182.70)
            );
            for (int k = 0; k < 4; k++)
            {
                vec2 dl = px - loz[k];
                float cap_d = length(vec2(max(0.0, abs(dl.x) - 2.4), dl.y - 0.14 * dl.x));
                float gm = ghost_ramp((2.31 - cap_d) * 2.0);
                float pm = ghost_ramp(1.15 - length(px - vec2(loz[k].x + 1.31, loz[k].y)));
                rgb = mix(rgb, vec3(0.029, 0.019, 0.047), gm);
                spec = mix(spec, vec3(0.016, 0.012, 0.024), gm);
                rough = mix(rough, 0.43, gm);
                rgb = mix(rgb, vec3(0.328, 0.304, 0.386), pm);
                spec = mix(spec, vec3(0.220, 0.216, 0.244), pm);
                rough = mix(rough, 0.231, pm);
                coat_mask *= (1.0 - gm);
            }
        }

        // Under-seat worn silver apron blend (r6/seat.py lines 132-146)
        if (is_apron)
        {
            float silver_ap = ghost_step(-0.56, 0.65, px.x - 58.0 - (px.y - 163.0) * 0.238)
                            * ghost_step(153.0, 157.0, px.y);
            if (silver_ap > 0.001)
            {
                float grey_ap = (b0.r + b0.g + b0.b) * (1.0 / 3.0);
                float guide_ap = ghost_step(0.087, 0.58, grey_ap) * 0.86 + 0.14 * ghost_step(0.08, 0.45, gloss);
                float d_ap = min(abs(px.x - 58.0 - (px.y - 163.0) * 0.238), abs(px.y - 157.0));
                float trench_ap = 1.0 - ghost_step(0.16, 0.68, d_ap);
                float steel_ap = ghost_step(0.35, 0.56, 0.74 * guide_ap + 0.12 * mid_g + 0.06 * fine_g);
                float v_ap = (0.165 + 0.132 * guide_ap + 0.16 * steel_ap) * (1.0 - 0.69 * trench_ap);
                vec3 rgb_ap = vec3(v_ap * 0.927, v_ap * 0.997, v_ap * 1.097);
                float sp_ap = (0.058 + 0.106 * steel_ap) * (1.0 - 0.76 * trench_ap);
                rgb = mix(rgb, rgb_ap, silver_ap);
                spec = mix(spec, vec3(sp_ap * 0.965, sp_ap, sp_ap * 1.035), silver_ap);
                rough = mix(rough, 0.397 - 0.137 * steel_ap + 0.194 * trench_ap, silver_ap);
                coat_mask *= (1.0 - silver_ap);
            }
        }

        pearl_w = coat_mask * (0.83 + 0.22 * fleck);
        coat = coat_mask * 0.38;
    }

    // Finite-difference atlas relief slope in UV tangent frame (primary / sharp specular rays).
    if (quality >= 2 && zone_id != 0)
    {
        float eps = 0.45;
        float h0 = ghost_zone_height_sample(zone_id, px, luma, gloss);
        float hx = ghost_zone_height_sample(zone_id, px + vec2(eps, 0.0), luma, gloss);
        float hy = ghost_zone_height_sample(zone_id, px + vec2(0.0, eps), luma, gloss);
        slope = clamp(vec2(-(hx - h0), -(hy - h0)) / eps, vec2(-0.75), vec2(0.75));
    }

    // Convert pigment from gamma 2.2 space to linear albedo (matching r7/finish.glsl line 19).
    vec3 albedo = pow(max(rgb, vec3(0.0)), vec3(2.2));
    vec3 F = clamp(spec, vec3(0.0), vec3(0.95));

    // Exact r7/finish.glsl lines 25-41: footprint-filtered saddle micro-stipple & lengthwise brush.
    if (is_seat)
    {
        float width = 510.0 - px.x;
        float bound = min(388.5 - 0.21 * width - px.y, px.y - min(292.0, 264.4 + 0.92 * width));
        float x_min_b = mix(mix(451.5, 458.5, clamp((px.y - 292.0) / 31.0, 0.0, 1.0)),
                            479.5, clamp((px.y - 323.0) / 30.5, 0.0, 1.0));
        bound = min(bound, px.x - x_min_b);
        float fade = smoothstep(0.0, 1.0, bound);
        float px_foot = max(length(dux0 * 512.0), length(duy0 * 512.0));
        if (px_foot > 1.0e-5)
            fade *= 1.0 - smoothstep(0.075, 0.36, px_foot);
        if (fade > 0.001)
        {
            float silver_s = smoothstep(0.045, 0.146, F.g);
            vec2 cell = px * 7.7;
            vec2 stipple = vec2(ghost_saddle_noise(cell), ghost_saddle_noise(cell + vec2(4.7, 19.3)));
            float brush_s = ghost_saddle_noise(vec2(cell.x * 0.83 + cell.y * 0.11, cell.y * 0.084));
            float tooth = mix(stipple.x, brush_s, silver_s);
            slope += fade * (stipple * 0.117 + vec2(0.082 * silver_s * brush_s, 0.0));
            albedo *= 1.0 + fade * (tooth * 0.40 + stipple.y * 0.14);
            rough += fade * (0.087 * tooth + 0.035 * stipple.y);
        }
    }

    // Apply tangent-space slope perturbation safely in the geometric hemisphere.
    vec3 n = shaded_n;
    if (dot(slope, slope) > 1.0e-8)
    {
        vec3 bump = T * slope.x + B * slope.y;
        n = normalize(n + bump - dot(bump, n) * n);
        if (dot(n, geo_n) < 0.15)
            n = normalize(mix(geo_n, n, 0.5));
    }

    // Fold dielectric clearcoat into effective single-lobe PT GGX (preserving energy & sharp film highlight).
    float coat_amt = clamp(coat, 0.0, 1.0);
    float coat_r = clamp(0.14 + 0.30 * rough, 0.12, 0.34);
    float eff_rough = mix(rough, coat_r, coat_amt * 0.58);
    vec3 eff_f0 = mix(F, max(F, vec3(0.042) + 0.62 * F), coat_amt);
    vec3 eff_f90 = mix(vec3(1.0), vec3(0.82, 0.94, 1.0), clamp(pearl_w * 0.32, 0.0, 0.35));

    // Exact R7 twin light-bar cyan-blue plasma emission ramp (suppress DXT1 em_mask halo bleed
    // around the engine core bay chart 895, which is shaded procedurally in is_self_illum above).
    vec3 em = glow * mix(vec3(0.19, 1.03, 4.4), vec3(1.2, 3.15, 5.9), glow * glow);
    bool in_core_bleed = (px.x > 320.0 && px.x < 490.0 && px.y > 175.0 && px.y < 276.0);
    if (em_mask > 0.12 && !is_seat && !is_hub && !in_core_bleed)
        em = max(em, base_em);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(em, vec3(0.0));
    out_n = n;
    out_rough = clamp(eff_rough, 0.115, 0.96);
    out_f0 = clamp(eff_f0, vec3(0.008), vec3(0.95));
    out_f90 = eff_f90;
    float filmCoverage = clamp(pearl_w,0.,1.)*(1.-smoothstep(.04,.18,em_mask));
    if (filmCoverage>.005 && dot(out_emission,out_emission)<1.e-6)
        pt_thin_film_apply(out_f0,out_f90,clamp(dot(out_n,view_dir),0.,1.),321.,1.46,
                           0.47*min(filmCoverage,1.));
}

#endif // VEHICLE_GHOST_GLSL
