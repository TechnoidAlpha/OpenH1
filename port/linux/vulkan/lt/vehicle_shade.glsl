// VEHICLE_SHADE.GLSL
//
// Type-26 ASG Covenant Shade Turret R5 physically pure procedural PBR finish
// (faithful runtime port of Astra's Shade Turret R5 study: r3/shape.py,
// r4/seat.glsl, r5/finish.glsl, r5/panels.glsl, r5/wear.glsl, r5/portrait.comp).
//
// 100% procedural at runtime; zero shipped textures.
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between:
//   - lt/material_draw.frag         (Mode 0 raster primary)
//   - lt/pt_eval_surface.glsl       (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT wavefront secondary)
//   - lt/lt2_pt_ser_model.rchit     (Mode 1/2 RT SER secondary)
//
// Assigned family ID: XGPU_SCENERY_FAMILY_SHADE = 20u
// Profiles (sc_prof, 0..7):
//   0 (SHADE_PROFILE_BASE)   : vehicles/c gun turret/shaders/gun turret base
//   1 (SHADE_PROFILE_WEAPON) : vehicles/c gun turret/shaders/gun turret weapon
//   2 (SHADE_PROFILE_BEAM)   : vehicles/c gun turret/shaders/beam tendril

#ifndef VEHICLE_SHADE_GLSL
#define VEHICLE_SHADE_GLSL

#define SHADE_SCENERY_FAMILY  20u
#define SHADE_PROFILE_BASE    0
#define SHADE_PROFILE_WEAPON  1
#define SHADE_PROFILE_BEAM    2

float shade_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

float shade_strip(float d, float w, float aa)
{
    return 1.0 - smoothstep(w, w + aa, abs(d));
}

float shade_box_dist(vec2 s, vec2 b, float r)
{
    vec2 a = abs(s) - b + r;
    return length(max(a, vec2(0.0))) + min(max(a.x, a.y), 0.0) - r;
}

// Compute-safe edge-bevel estimator in [0, 1] (zero screen-space derivatives).
float shade_edge_bevel(vec3 dpx, vec3 dpy, vec3 dnx, vec3 dny, vec3 geo_n, vec3 flat_n)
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

// Compute-safe unit U/V tangent basis from position/UV differentials.
void shade_tangent_basis(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Exact hash3 / noise / hash / cloud3 from Astra's R5 portrait.comp.
vec3 shade_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float shade_noise(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    const vec3 u = vec3(1.0, 0.0, 0.0);
    const vec3 v = vec3(0.0, 1.0, 0.0);
    const vec3 w = vec3(0.0, 0.0, 1.0);
    return mix(
        mix(mix(shade_hash3(i).x,         shade_hash3(i + u).x,         t.x),
            mix(shade_hash3(i + v).x,     shade_hash3(i + u + v).x,     t.x), t.y),
        mix(mix(shade_hash3(i + w).x,     shade_hash3(i + u + w).x,     t.x),
            mix(shade_hash3(i + v + w).x, shade_hash3(i + u + v + w).x, t.x), t.y),
        t.z) - 0.5;
}

float shade_hash_cell(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 shade_cloud3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(
        shade_hash_cell(i),
        shade_hash_cell(i + ivec3(0, 1, 0)),
        shade_hash_cell(i + ivec3(0, 0, 1)),
        shade_hash_cell(i + ivec3(0, 1, 1)));
    vec4 b = vec4(
        shade_hash_cell(i + ivec3(1, 0, 0)),
        shade_hash_cell(i + ivec3(1, 1, 0)),
        shade_hash_cell(i + ivec3(1, 0, 1)),
        shade_hash_cell(i + ivec3(1, 1, 1)));
    vec4 c = mix(a, b, u.x);
    vec4 d = b - a;
    vec2 e = mix(c.xz, c.yw, u.y);
    return vec4(
        mix(e.x, e.y, u.z),
        6.0 * f * (1.0 - f) * vec3(
            mix(mix(d.x, d.y, u.y), mix(d.z, d.w, u.y), u.z),
            mix(c.y - c.x, c.w - c.z, u.z),
            e.y - e.x));
}

// ---------- R3 analytic engraved panel seams & recessed buttons (r3/shape.py + relief.py)

float shade_seg_dist2(vec2 p, vec2 a, vec2 b)
{
    vec2 v = b - a;
    float d2 = dot(v, v);
    float w = (d2 > 1.0e-9) ? clamp(dot(p - a, v) / d2, 0.0, 1.0) : 0.0;
    vec2 q = p - (a + v * w);
    return dot(q, q);
}

float shade_quad_arc_dist2(vec2 p, vec2 a, vec2 b, vec2 c)
{
    // 6-segment piecewise quadratic Bezier distance (sub-0.06 texel error in 256-space).
    float best = 1.0e9;
    vec2 prev = a;
    for (int s = 1; s <= 6; s++)
    {
        float t = float(s) * (1.0 / 6.0);
        float it = 1.0 - t;
        vec2 cur = (it * it) * a + (2.0 * it * t) * b + (t * t) * c;
        best = min(best, shade_seg_dist2(p, prev, cur));
        prev = cur;
    }
    return best;
}

void shade_btn_contrib(vec2 q, vec2 c, float r, inout float seam, inout float rim)
{
    vec2 d = q - c;
    if (abs(d.x) > 3.2 || abs(d.y) > 3.2)
        return;
    float dist = length(d);
    float ring = dist - 0.88 * r;
    float bs = 0.090 * (1.0 - smoothstep(0.0, 0.63 * r, dist))
             + 0.680 * exp(-(ring * ring) / (0.42 * 0.42));
    float br = 0.973 * (1.0 - smoothstep(0.71 * r - 0.52, 0.71 * r + 0.48, dist));
    seam = max(seam, bs);
    rim = max(rim, br);
}

// Evaluates exact analytic R3 (seam, rim) at 256-grid coordinate q.
vec2 shade_r3_seam_rim(int id, vec2 q)
{
    float d2 = 1.0e9;
    float seam = 0.0;
    float rim = 0.0;

    if (id == 0)
    {
        if (q.x < 70.0 && q.y < 86.0)
        {
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(18.0, 81.0), vec2(21.0, 42.0), vec2(41.0, 42.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(41.0, 42.0), vec2(64.0, 42.0), vec2(63.0, 81.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(27.0, 47.0), vec2(33.0, 30.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(33.0, 30.0), vec2(33.0, 25.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(33.0, 25.0), vec2(20.0, 18.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(53.0, 46.0), vec2(48.0, 29.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(48.0, 29.0), vec2(53.0, 21.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(53.0, 21.0), vec2(64.0, 22.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(30.0, 22.0), vec2(48.0,  3.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(33.0, 26.0), vec2(44.0, 17.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(44.0, 17.0), vec2(49.0, 17.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(49.0, 17.0), vec2(60.0,  8.0)));
            shade_btn_contrib(q, vec2(31.0, 13.0), 1.23, seam, rim);
            shade_btn_contrib(q, vec2(31.0, 51.0), 1.23, seam, rim);
            shade_btn_contrib(q, vec2(56.0, 58.0), 1.23, seam, rim);
            shade_btn_contrib(q, vec2(21.0, 65.0), 1.23, seam, rim);
        }
        else if (q.x > 165.0 && q.y < 100.0)
        {
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(174.0, 94.0), vec2(176.0, 77.0), vec2(195.0, 69.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(195.0, 69.0), vec2(212.0, 53.0), vec2(218.0, 36.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(218.0, 36.0), vec2(230.0, 13.0), vec2(245.0,  9.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(205.0, 56.0), vec2(186.0, 63.0), vec2(171.0, 66.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(207.0, 53.0), vec2(195.0, 53.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(195.0, 53.0), vec2(179.0, 53.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(186.0, 44.0), vec2(216.0, 35.0)));
            shade_btn_contrib(q, vec2(221.0, 29.0), 1.23, seam, rim);
            shade_btn_contrib(q, vec2(196.0, 51.0), 1.23, seam, rim);
            shade_btn_contrib(q, vec2(171.0, 73.0), 1.23, seam, rim);
        }
    }
    else if (id == 1)
    {
        if (q.x > 85.0 && q.y < 50.0)
        {
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(135.0, 22.0), vec2(136.0, 35.0), vec2(118.0, 39.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(167.0,  5.0), vec2(188.0, 13.0), vec2(197.0,  3.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(169.0,  7.0), vec2(171.0, 36.0), vec2(197.0, 18.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2( 94.0, 44.0), vec2(129.0, 39.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(129.0, 39.0), vec2(137.0, 39.0)));
        }
        else if (q.x > 85.0 && q.y > 100.0 && q.y < 215.0)
        {
            d2 = min(d2, shade_quad_arc_dist2(q, vec2( 92.0, 189.0), vec2(101.0, 179.0), vec2( 89.0, 163.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(222.0, 130.0), vec2(193.0, 147.0), vec2(223.0, 190.0)));
            d2 = min(d2, shade_quad_arc_dist2(q, vec2(223.0, 190.0), vec2(240.0, 203.0), vec2(255.0, 203.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(129.0, 171.0), vec2(140.0, 193.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(140.0, 193.0), vec2(113.0, 203.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(100.0, 209.0), vec2(160.0, 208.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(218.0, 105.0), vec2(224.0, 131.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(224.0, 131.0), vec2(241.0, 146.0)));
            d2 = min(d2, shade_seg_dist2(q, vec2(241.0, 146.0), vec2(255.0, 146.0)));
            shade_btn_contrib(q, vec2( 96.0, 196.0), 1.52, seam, rim);
            shade_btn_contrib(q, vec2(117.0, 183.0), 1.52, seam, rim);
            shade_btn_contrib(q, vec2(226.0, 109.0), 1.52, seam, rim);
            shade_btn_contrib(q, vec2(251.0, 192.0), 1.52, seam, rim);
        }
    }

    if (d2 < 3.5)
        seam = max(seam, 0.867 * exp(-3.95 * d2));

    return vec2(clamp(seam, 0.0, 1.0), clamp(rim, 0.0, 1.0));
}

// Returns vec4(slope.x, slope.y, seam, trim) matching R3 relief.py::bake.
vec4 shade_r3_detail(int id, vec2 q, int quality)
{
    vec2 sr = shade_r3_seam_rim(id, q);
    vec2 slope = vec2(0.0);
    if (quality >= 2 && (sr.x > 0.002 || sr.y > 0.002))
    {
        const float eps = 0.25;
        vec2 s_px = shade_r3_seam_rim(id, q + vec2(eps, 0.0));
        vec2 s_mx = shade_r3_seam_rim(id, q - vec2(eps, 0.0));
        vec2 s_py = shade_r3_seam_rim(id, q + vec2(0.0, eps));
        vec2 s_my = shade_r3_seam_rim(id, q - vec2(0.0, eps));
        float h_px = -1.65 * s_px.x + 0.32 * s_px.y;
        float h_mx = -1.65 * s_mx.x + 0.32 * s_mx.y;
        float h_py = -1.65 * s_py.x + 0.32 * s_py.y;
        float h_my = -1.65 * s_my.x + 0.32 * s_my.y;
        // Exact central diff on 1024-grid (eps=0.25 in 256-space == 1px in 1024-space):
        // slope = -1.08 * 0.5 * (h_plus - h_minus) = -0.54 * (h_plus - h_minus).
        slope = clamp(vec2(-0.54 * (h_px - h_mx), -0.54 * (h_py - h_my)), vec2(-0.85), vec2(0.85));
    }
    return vec4(slope, sr.x, sr.y);
}

// ---------- R5 finish.glsl: analytic material regions in 256-unit design grid

float shade_seat_rim(vec2 q)
{
    float x = q.x;
    float y = q.y;
    if (y < 96.0)
        return y - (x < 229.0 ? 82.0 - 0.68 * (x - 210.0) :
                    x < 247.0 ? 69.0 + 0.12 * (x - 229.0) :
                    71.16 - 0.36 * (x - 247.0));
    if (y < 195.0)
        return x - (y < 136.0 ? 198.26 - 0.446 * (y - 96.0) :
                    y < 170.0 ? 180.42 + 0.14  * (y - 136.0) :
                    185.18 + 0.34 * (y - 170.0));
    if (y < 205.0)
        return x - (193.68 - 1.08 * (y - 195.0));
    if (x < 200.0 && y < 220.0)
        return x - (182.88 + 0.57 * (y - 205.0));
    return 68.6 - length((q - vec2(251.4, 180.0)) * vec2(0.954, 1.0));
}

float shade_crown_edge(vec2 q)
{
    float x = abs(q.x - 41.0);
    return 78.0 + 0.0118 * x * x - q.y;
}

void shade_base_materials(int id, vec2 q, bool has_obj_space, vec3 p,
                          out vec3 color, out vec4 mask)
{
    float x = q.x;
    float y = q.y;
    float paint = 0.0;
    float tone = 0.15;
    float sh = 0.23;

    if (id == 0)
    {
        if (x < 77.0 && y < 109.0)
            paint = smoothstep(-0.21, 0.21, shade_crown_edge(q));
        if (x > 77.0 && y < 131.0)
        {
            float dx111 = x - 111.0;
            float inside = max(y - 65.0 + 0.0033 * dx111 * dx111, x - (208.0 - 0.012 * y * y));
            float outside = min(248.0 - 0.0019 * y * y - x, max(99.0 - y, 232.0 - x - 1.16 * y));
            paint = smoothstep(-0.22, 0.22, min(inside, outside));
        }
        tone = (y > 219.0) ? ((x > 88.0) ? 0.35 : 0.18) : 0.112;
        if (y < 109.0 && x < 76.0)
            tone = 0.31;
    }
    else if (id == 1)
    {
        if (x > 169.0 && y > 61.0)
        {
            paint = smoothstep(-0.21, 0.21, shade_seat_rim(q));
            tone = 0.63;
        }
        if (x < 36.0 && y < 156.0) tone = 0.63;
        if (x < 38.0 && y > 156.0) tone = 0.125;
        if (x > 36.0 && x < 70.0 && y > 110.0 && y < 211.0) tone = 0.50;
        if (has_obj_space)
        {
            if (p.z > 0.695) tone = mix(tone, 0.54, smoothstep(0.432, 0.476, p.x));
            if (p.z < 0.695) tone = mix(tone, 0.204, smoothstep(0.414, 0.475, p.x));
        }
        if (y < 39.0 && x < 105.0) tone = 0.392;
        if (x > 85.0 && x < 112.0 && y > 167.0) tone = 0.52;
        if (x > 112.0 && x < 162.0 && y > 166.0) tone = 0.26;
        if (x > 90.0 && x < 168.0 && y < 81.0) tone = 0.32;
        sh = clamp(0.08 + 0.59 * tone, 0.1, 0.5);
    }

    color = mix(tone * vec3(1.0, 0.956, 0.905), vec3(0.37, 0.087, 0.081), paint);
    mask = vec4(sh, 0.0, paint, 0.0);
}

// ---------- Unified Shade Turret R5 PBR evaluator
//
// Parameters:
//   quality      : 2 for primary/sharp specular rays, 1 for secondary diffuse bounces
//   profile      : SHADE_PROFILE_BASE (0), SHADE_PROFILE_WEAPON (1), SHADE_PROFILE_BEAM (2)
//   has_obj_space: true on RT paths when p_local is bind-pose object-space position;
//                  false on Mode 0 raster where p_local is world position
//   p_local      : object-space (bind-pose) position if has_obj_space, else world position
//   obj_to_world : instance object-to-world 3x3 matrix (mat3(1.0) if !has_obj_space)
//   geo_n        : unit geometric face normal (world space)
//   shaded_n     : unit interpolated vertex normal (world space)
//   view_dir     : unit vector from surface toward camera/ray origin (world space)
//   T_world      : unit UV tangent vector (world space)
//   B_world      : unit UV bitangent vector (world space)
//   uv0          : scaled base map UV coordinates
//   base_srgb    : retail base map sRGB sample (used as fallback only)
//   multi_rgb    : retail multipurpose map RGB sample
//   in_emission  : classic shader emission
//   bevel        : edge-bevel factor in [0, 1] (from shade_edge_bevel)
void shade_pbr_eval(
    int quality,
    int profile,
    bool has_obj_space,
    vec3 p_local,
    mat3 obj_to_world,
    vec3 geo_n,
    vec3 shaded_n,
    vec3 view_dir,
    vec3 T_world,
    vec3 B_world,
    vec2 uv0,
    vec3 base_srgb,
    vec3 multi_rgb,
    vec3 in_emission,
    float bevel,
    out vec3 out_diffuse,
    out vec3 out_emission,
    out vec3 out_n,
    out float out_rough,
    out vec3 out_f0,
    out vec3 out_f90)
{
    int id = (profile == SHADE_PROFILE_WEAPON) ? 1 :
             (profile == SHADE_PROFILE_BEAM)   ? 2 : 0;

    // Profile 2: Covenant grav-levitation energy field (beam tendril)
    if (id == 2)
    {
        float fy = 1.0 - abs(fract(uv0.y) * 2.0 - 1.0);
        float beam_e = 0.019 + 0.103 * fy * fy;
        vec3 beam_em = vec3(0.26, 0.085, 1.0) * (0.59 + 1.8 * beam_e);
        out_diffuse = vec3(0.0);
        out_emission = max(in_emission, beam_em);
        out_n = normalize(shaded_n);
        out_rough = 0.20;
        out_f0 = vec3(0.04);
        out_f90 = vec3(1.0);
        return;
    }

    // Orthonormal object<->world rotation so 3D noise gradients (tooth/orangePeel)
    // and object-space normal perturbations (fork ribs, shell breaks) stay exact.
    mat3 rot_o2w = mat3(1.0);
    mat3 rot_w2o = mat3(1.0);
    if (has_obj_space)
    {
        vec3 c0 = obj_to_world[0];
        vec3 c1 = obj_to_world[1];
        vec3 c2 = obj_to_world[2];
        float l0 = dot(c0, c0);
        float l1 = dot(c1, c1);
        float l2 = dot(c2, c2);
        if (l0 > 1.0e-10 && l1 > 1.0e-10 && l2 > 1.0e-10)
        {
            rot_o2w = mat3(c0 * inversesqrt(l0), c1 * inversesqrt(l1), c2 * inversesqrt(l2));
            rot_w2o = transpose(rot_o2w);
        }
    }

    vec3 n = has_obj_space ? normalize(rot_w2o * shaded_n) : normalize(shaded_n);
    vec3 v = has_obj_space ? normalize(rot_w2o * view_dir) : normalize(view_dir);
    vec3 T = has_obj_space ? (rot_w2o * T_world) : T_world;
    vec3 B = has_obj_space ? (rot_w2o * B_world) : B_world;
    T -= n * dot(n, T);
    B -= n * dot(n, B);
    T = (dot(T, T) > 1.0e-10) ? normalize(T) : vec3(1.0, 0.0, 0.0);
    B = (dot(B, B) > 1.0e-10) ? normalize(B) : vec3(0.0, 1.0, 0.0);

    vec3 p = p_local;
    vec2 q = fract(uv0) * 256.0;

    // Suppress unused parameter warning cleanly while keeping signature uniform.
    float multi_unused = (base_srgb.r + multi_rgb.r) * 0.0;

    // R5 analytic base material regions & R3 analytic panel relief.
    vec3 color;
    vec4 mask;
    shade_base_materials(id, q, has_obj_space, p, color, mask);
    vec4 detail = shade_r3_detail(id, q, quality);

    // Multi-scale 3D noise fields (exact R5 frequencies).
    float grain   = (quality >= 2) ? shade_noise(p * 1590.0) : 0.0;
    float cloud   = shade_noise(p * 38.0);
    float patches = shade_noise(p * 143.0);

    vec3 albedo = pow(max(color, vec3(0.0)), vec3(2.2)) + multi_unused;
    float rough = 0.55 - 0.16 * mask.r;
    vec3 F = vec3(0.022 + 0.026 * mask.r);
    float coatAmount = 0.0;
    float energy = mask.g;

    float luma = dot(color, vec3(0.28, 0.59, 0.13));
    float seam = detail.z;
    float red = smoothstep(0.2, 0.75, mask.b);
    float rubber = (1.0 - smoothstep(0.06, 0.19, luma)) * (1.0 - red);
    float pale = smoothstep(0.31, 0.62, luma) * (1.0 - red);

    // Cushion & pressed metal grilles in 256-wide atlas space.
    float seat = float(id == 1 && q.x > 152.0 && q.x < 213.0 && q.y < 80.0);
    float pad = seat * smoothstep(164.0, 171.0, q.x);
    float cushion = 0.0;
    vec2 padSlope = vec2(0.0);
    if (pad > 0.0)
    {
        vec2 loc = q - vec2(184.0, 20.0);
        loc.x -= 0.12 * loc.y;
        float radius = length(loc / vec2(12.0, 17.1));
        float split_p = loc.y + 0.011 * loc.x * loc.x;
        float joint_p = abs(radius - 1.0) * 12.0;
        cushion = 0.03 * (1.0 - smoothstep(0.07, 0.82, joint_p))
                + 0.02 * (1.0 - smoothstep(0.04, 0.57, abs(split_p)));
        padSlope = 0.008 * loc / vec2(13.0, 19.0)
                 - 0.01 * loc / vec2(13.0, 19.0) * sign(radius - 1.0) * exp(-2.0 * joint_p * joint_p);
        padSlope.y -= 0.01 * sign(split_p) * exp(-4.0 * split_p * split_p);
    }

    float toothBand = float(id == 0 && q.x > 186.0 && q.y > 151.0 && q.y < 190.0);
    float brushedLine = (quality >= 2) ? shade_noise(p * vec3(192.0, 1950.0, 237.0)) : 0.0;
    float tooling = smoothstep(0.095, 0.31, luma) * (1.0 - red);
    float stipple = (quality >= 2) ? shade_noise(p * 1250.0) : 0.0;
    float softFold = 0.48 * smoothstep(0.055, 0.18, luma)
                   + 0.52 * (1.0 - smoothstep(7.0, 29.0, length(q - vec2(184.0, 20.0))));
    albedo = mix(albedo, vec3(0.011, 0.021, 0.027) * (0.39 + 0.95 * softFold + 0.4 * stipple), pad * 0.72);

    float glow = smoothstep(0.1, 0.9, energy);
    float glancing = pow(1.0 - shade_sat(dot(v, n)), 3.0);
    vec4 orangePeel = (quality >= 2) ? shade_cloud3(p * 311.0) : vec4(0.0);
    vec4 tooth      = (quality >= 2) ? shade_cloud3(p * 754.0) : vec4(0.0);

    float edge_m = shade_sat(0.68 * bevel + 0.4 * seam);
    float chips = smoothstep(0.43, 0.76, edge_m + 0.39 * patches + 0.31 * grain) * red;

    // Burgundy glazed clearcoat lacquer (two-lobe resin response).
    float tint = shade_sat(0.32 + 0.15 * cloud + 0.21 * patches + 0.41 * color.r);
    vec3 resin = mix(vec3(0.089, 0.007, 0.011), vec3(0.189, 0.017, 0.018), tint);
    vec3 lacquer = mix(resin, albedo, 0.24) * (1.0 + 0.092 * patches + 0.13 * cloud + 0.06 * grain);
    coatAmount = red * 0.35 * (1.0 - 0.77 * chips);
    lacquer = mix(lacquer, vec3(0.069, 0.057, 0.075), chips);

    // Brushed Covenant alloy & graphite substrate.
    float panel_m = smoothstep(0.16, 0.49, luma);
    vec3 graphite = mix(vec3(0.003, 0.005, 0.009), vec3(0.033, 0.043, 0.054), smoothstep(0.01, 0.26, luma));
    vec3 neutral = mix(graphite, vec3(0.215, 0.196, 0.175), panel_m);
    float backing = float(id == 0 && q.y > 107.0 && q.y < 217.0);
    vec3 brushed = mix(neutral, albedo, 0.49);
    brushed *= 0.95 + 0.083 * cloud + 0.119 * patches + 0.083 * grain;
    brushed = mix(brushed, brushed * vec3(0.67, 0.73, 0.78), backing);
    brushed += vec3(0.005, 0.007, 0.009) * (1.0 - seam);
    albedo = mix(brushed, lacquer, red) * (1.0 - 0.44 * seam);

    vec3 alloy = mix(vec3(0.043, 0.055, 0.065), vec3(0.23, 0.215, 0.208),
                     shade_sat(0.30 * mask.r + 0.65 * pale + 0.19 * bevel));
    F = mix(alloy, vec3(0.024), rubber);
    F = mix(F, vec3(0.039, 0.026, 0.033) + glancing * vec3(0.032, 0.008, 0.052), red);
    F = mix(F, vec3(0.205, 0.167, 0.18), chips);
    rough = mix(0.53 - 0.20 * pale - 0.092 * mask.r, 0.78, rubber);
    rough = mix(rough, 0.409 - 0.054 * mask.r + 0.051 * cloud, red);
    rough = clamp(rough + 0.049 * patches + 0.026 * grain + 0.13 * seam - 0.046 * bevel, 0.18, 0.84);

    albedo *= 1.0 + 0.26 * brushedLine * tooling + 0.12 * toothBand * grain + 0.18 * stipple * pad;
    albedo = mix(albedo, vec3(0.011, 0.018, 0.022) * (1.0 - 0.79 * cushion) *
                 (0.61 + 0.50 * softFold + 0.41 * stipple + 0.34 * patches), pad);
    F = mix(F, vec3(0.021, 0.026, 0.03), pad);
    rough = mix(rough, 0.76 + 0.086 * stipple - 0.13 * softFold, pad);
    rough += 0.066 * brushedLine * tooling;

    vec2 slope = detail.xy;
    vec3 dn = T * (slope.x + 0.91 * padSlope.x * pad) + B * (slope.y + 0.91 * padSlope.y * pad);
    F *= 1.0 - 0.56 * seam;
    coatAmount *= 1.0 - 0.74 * seam;
    rough = mix(rough, 0.63, seam);

    float trim = detail.w;
    albedo = mix(albedo, vec3(0.058, 0.045, 0.042), trim);
    F = mix(F, vec3(0.24, 0.21, 0.16), trim);
    coatAmount *= 1.0 - trim;
    dn -= mix(tooth.yzw * (0.025 + 0.062 * pad), orangePeel.yzw * 0.017, red);

    // ---------- Part 1 painted inlays in 256-wide atlas coordinates (portrait.comp 323-425)
    if (id == 1)
    {
        // Repeated scalloped pattern on the pale rim.
        if (q.y > 102.0 && q.y < 137.0 && q.x < 30.0)
        {
            float widthMix = smoothstep(103.0, 107.0, q.y) * (1.0 - smoothstep(131.0, 136.0, q.y));
            float col = q.x + 0.206 * (q.y - 102.0);
            float plate = widthMix * smoothstep(6.0, 8.0, col) * (1.0 - smoothstep(28.0, 30.0, col));
            vec2 local = vec2((col - 17.5) * 0.19, (mod(q.y - 103.0, 9.15) - 4.575) * 0.296);
            local.x = abs(local.x) - 0.84 - 0.20 * local.y;
            float radius = length(local);
            float lip = 1.0 - smoothstep(0.02, 0.21, abs(radius - 0.74));
            float well = 1.0 - smoothstep(0.45, 0.68, radius);
            float sd = radius - 0.72;
            vec3 cream = vec3(0.212, 0.197, 0.157) * (1.0 + 0.23 * patches + 0.14 * grain);
            albedo = mix(albedo, cream * (1.0 - 0.72 * lip - 0.37 * well), plate * 0.92);
            F = mix(F, vec3(0.119, 0.107, 0.09) * (1.0 - 0.75 * lip), plate);
            rough = mix(rough, 0.361 + 0.23 * well + 0.06 * patches, plate);
            dn -= (T * local.x * sign(col - 17.5) + B * local.y) * plate * 0.21 * exp(-9.0 * sd * sd);
        }

        // Cool satin panel.
        if (q.x > 123.0 && q.x < 161.0 && q.y > 169.0 && q.y < 208.0)
        {
            float fade = smoothstep(124.0, 131.0, q.x) * (1.0 - smoothstep(156.0, 161.0, q.x))
                       * smoothstep(169.0, 175.0, q.y) * (1.0 - smoothstep(204.0, 208.0, q.y));
            vec3 satin = vec3(0.061, 0.078, 0.098) * (1.0 + 0.19 * patches + 0.16 * grain + 0.25 * brushedLine);
            albedo = mix(albedo, satin * (1.0 - 0.86 * seam), fade * 0.9);
            F = mix(F, vec3(0.087, 0.098, 0.111) * (1.0 - 0.76 * seam), fade);
            rough = mix(rough, 0.427 + 0.059 * cloud + 0.14 * seam, fade);
        }

        // Dark inset rows on squared atlas islands.
        if (q.x > 138.0 && q.x < 168.0 && q.y > 38.0 && q.y < 60.0)
        {
            vec2 d = q - vec2(153.5, 49.5);
            vec2 box = abs(d) - vec2(11.0, 7.0);
            float plate = 1.0 - smoothstep(0.1, 0.79, length(max(box, vec2(0.0))) - 1.5);
            float phase = mod(q.y - 41.8, 3.81) - 1.9;
            float slots = 1.0 - smoothstep(0.35, 0.79, abs(phase));
            float rib = 1.0 - smoothstep(-1.6, 0.28, max(box.x, box.y));
            albedo = mix(albedo, mix(vec3(0.071, 0.075, 0.085), vec3(0.004, 0.007, 0.012), slots * rib), plate * 0.78);
            F = mix(F, vec3(0.091, 0.089, 0.089) * (1.0 - 0.82 * slots), plate);
            rough = mix(rough, 0.35 + 0.39 * slots, plate);
            dn += B * (0.35 * sin(phase * 1.65) * plate * rib);
        }

        if (q.x > 85.0 && q.x < 109.0 && q.y > 81.0 && q.y < 103.0)
        {
            vec2 d = q - vec2(97.9, 92.28);
            d.x += 0.09 * d.y;
            vec2 box = abs(d) - vec2(3.2, 5.6);
            float sd = length(max(box, vec2(0.0))) - 2.61;
            float dark = 1.0 - smoothstep(0.05, 0.58, sd);
            float ridge = 1.0 - smoothstep(0.15, 1.03, abs(sd + 0.97));
            float slots = (1.0 - smoothstep(0.34, 0.71, abs(mod(d.y, 2.3) - 1.15))) * smoothstep(0.04, 1.4, d.x);
            albedo = mix(albedo, vec3(0.011, 0.012, 0.019) + vec3(0.041, 0.057, 0.068) * slots, dark);
            F = mix(F, vec3(0.027 + 0.067 * ridge + 0.052 * slots), dark);
            rough = mix(rough, 0.61 - 0.29 * ridge - 0.17 * slots, dark);
            dn += (T * d.x + B * d.y) * (0.033 * ridge);
        }

        if (q.x > 44.0 && q.x < 73.0 && q.y > 118.0 && q.y < 159.0)
        {
            vec2 d = q - vec2(58.3, 135.0);
            d.y = max(d.y, 0.0) * 0.42;
            float sr = length(d) - 8.42;
            float groove = 1.0 - smoothstep(0.07, 0.59, abs(sr));
            float fade = smoothstep(118.0, 124.0, q.y);
            albedo *= 1.0 - 0.57 * groove * fade;
            rough += 0.14 * groove * fade;
            dn -= T * sign(d.x) * 0.24 * exp(-sr * sr * 2.0) * sign(sr) * fade;
        }

        float voids = 0.0;
        vec2 grad = vec2(0.0);
        float mount = 0.0;

        // Staggered oval dots on paired light trim.
        if (q.x < 34.0 && q.y > 79.0 && q.y < 104.0)
        {
            vec2 uvPlate = vec2(q.x + 0.188 * (q.y - 79.0), q.y);
            vec2 cell = vec2((uvPlate.x - 14.3) / 3.08, (uvPlate.y - 80.0) / 4.69);
            cell.y += 0.5 * mod(floor(cell.x), 2.0);
            vec2 d = (fract(cell) - 0.5) * vec2(1.68, 1.0);
            float r = length(d);
            mount = smoothstep(14.0, 15.2, uvPlate.x) * (1.0 - smoothstep(29.5, 31.0, uvPlate.x))
                  * smoothstep(79.0, 81.0, q.y) * (1.0 - smoothstep(101.0, 104.0, q.y));
            voids = mount * (1.0 - smoothstep(0.249, 0.337, r));
            float dr = r - 0.28;
            grad = mount * d * exp(-120.0 * dr * dr);
        }

        // Two sizes of inset ribs.
        if (q.x > 161.9 && q.x < 178.0 && q.y > 174.0 && q.y < 189.0)
        {
            float k = clamp(round((q.x - 163.54) / 1.92), 0.0, 6.0);
            vec2 d = q - vec2(163.54 + 1.92 * k, 181.76 - 0.48 * k);
            d.y = sign(d.y) * max(abs(d.y) - max(0.39, 5.72 - 0.89 * k), 0.0);
            float dist = length(d);
            mount = 1.0 - smoothstep(0.84, 1.34, dist);
            voids = 1.0 - smoothstep(0.35, 0.64, dist);
            float dd = dist - 0.57;
            grad = d * 0.59 * exp(-31.0 * dd * dd);
        }

        if (q.x > 219.0 && q.y > 76.0 && q.y < 97.0)
        {
            float k = clamp(round((q.y - 79.72) / 1.998), 0.0, 7.0);
            vec2 d = q - vec2(229.13, 79.72 + 1.998 * k);
            float dk = k - 3.5;
            d.x = sign(d.x) * max(abs(d.x) - sqrt(max(0.0, 58.0 - 3.82 * dk * dk)), 0.0);
            float dist = length(d);
            mount = 1.0 - smoothstep(0.94, 1.34, dist);
            voids = 1.0 - smoothstep(0.355, 0.62, dist);
            float dd = dist - 0.54;
            grad = d * 0.54 * exp(-30.0 * dd * dd);
        }

        if (mount > 0.0 || voids > 0.0)
        {
            vec3 pressed = (q.x < 34.0) ? vec3(0.168, 0.161, 0.146) :
                           (q.x > 219.0) ? vec3(0.128, 0.018, 0.018) :
                           vec3(0.098, 0.104, 0.119);
            albedo = mix(albedo, pressed * (1.0 + 0.24 * grain + 0.19 * patches + 0.26 * cloud), mount * 0.77);
            albedo = mix(albedo, vec3(0.004, 0.004, 0.006), voids);
            F = mix(F, vec3(0.08, 0.074, 0.071), mount * float(q.x < 34.0));
            F = mix(F, vec3(0.012), voids);
            coatAmount *= 1.0 - voids;
            rough = mix(rough, 0.69, voids);
            dn -= T * grad.x + B * grad.y;
        }
    }

    // ---------- R4/R5 seat.glsl: backrest pad, outer seat frame, armrest bronze & ribbed box
    bool in_seat_back = (id == 1 && q.x > 166.0 && q.x < 215.0 && q.y < 59.0) &&
                        (!has_obj_space || (p.x < -0.086 && abs(p.y) < 0.114));
    if (in_seat_back)
    {
        float sx = has_obj_space ? (abs(p.y) * 208.8) : (abs(q.x - 190.5) * 0.92);
        float sy = has_obj_space ? ((0.659 - p.z) * 237.0 + 2.36) : q.y;
        float a = sy - (13.0 - 0.041 * sx * sx);
        float b = sy - (24.0 - 0.037 * sx * sx);
        float c = sy - (36.0 - 0.047 * sx * sx);
        float dx11 = abs(sx - 11.0) / 4.12;
        float upper = sy - 4.55 - 0.87 * (1.0 - exp(-(dx11 * dx11))) + 0.78 * cos(sx * 0.35);
        float spoke = min(abs(sx - (4.5 + 0.43 * (sy - 12.0))) + 1.3 * max(0.0, 12.0 - sy),
                          abs(sx - (4.5 - 0.55 * (sy - 12.0))) + 1.3 * max(0.0, sy - 12.0));
        spoke = max(spoke, max(sy - 23.0, 5.0 - sy));
        float split_s = abs(sx - 10.3 + 0.13 * (sy - 26.0)) + 0.85 * max(0.0, 21.0 - sy) + max(0.0, sy - 37.0);
        float gap = min(min(abs(a), abs(b)), min(min(abs(c), abs(upper)), min(spoke, split_s)));
        float channel = 1.0 - smoothstep(0.035, 0.53, gap);
        float fold = 1.0 - smoothstep(0.23, 1.11, gap);
        float shoulder = smoothstep(0.45, 1.35, upper) * (1.0 - smoothstep(-0.62, 2.7, b));
        float cheek = smoothstep(9.7, 12.3, sx) * (1.0 - smoothstep(16.0, 20.0, sx))
                    * (1.0 - smoothstep(13.0, 33.0, sy));
        float crown = max(shoulder, cheek) * (1.0 - smoothstep(11.0, 20.0, sx));
        float pore = (quality >= 2) ? shade_noise(p * 2950.0) : 0.0;
        float haze_s = shade_noise(p * 56.0) + 0.63 * shade_noise(p * 131.0);
        float rub_s = shade_noise(p * 440.0) + ((quality >= 2) ? 0.41 * shade_noise(p * 1117.0) : 0.0) + 0.54 * haze_s;
        float sheen_s = smoothstep(-0.4, 0.77, 0.32 * patches + 0.45 * grain + rub_s);
        float wear_s = smoothstep(0.19, 0.76, 0.59 * rub_s + 0.41 * grain + 0.25 * pore
                                  + 0.33 * abs(sin(sy * 0.46)) + 0.18 * cheek);
        float fade_s = 1.0 - smoothstep(13.0, 46.0, sy);
        float edge_s = shade_strip(gap - 1.2, 0.18, 0.84);
        vec3 skin = mix(vec3(0.008, 0.010, 0.011), vec3(0.022, 0.027, 0.025), fade_s);
        vec3 worn = mix(vec3(0.027, 0.046, 0.043), vec3(0.091, 0.112, 0.104), sheen_s);
        vec3 colorBand = mix(skin, worn, crown * 0.88 + 0.10 * fade_s);
        colorBand += vec3(0.026, 0.027, 0.022) * wear_s * (0.36 + 0.61 * crown + 0.18 * edge_s);
        colorBand *= 1.0 + 0.15 * pore + 0.17 * haze_s + 0.18 * tooth.x + 0.11 * grain;
        albedo = colorBand * (1.0 - 0.49 * fold - 0.15 * channel);
        rough = 0.747 - 0.137 * crown - 0.073 * wear_s - 0.104 * sheen_s + 0.063 * pore + 0.14 * fold;
        F = mix(vec3(0.019, 0.019, 0.017), vec3(0.052, 0.053, 0.051),
                crown * 0.58 + 0.28 * wear_s + 0.17 * sheen_s) * (1.0 - 0.70 * fold);
        coatAmount = 0.062 * wear_s;
        dn = (0.036 * tooth.yzw + 0.02 * orangePeel.yzw) * (0.91 - 0.23 * sheen_s);
    }

    // Satin outer seat frame with graphite welt and brushed pale return.
    if (has_obj_space && id == 1 && p.x < -0.065 && q.x > 151.0 && q.x < 168.35 && q.y < 59.0 && abs(p.y) > 0.10)
    {
        float edge_f = abs(p.y) - 0.107;
        float gasket = 1.0 - smoothstep(0.0, 0.004, edge_f);
        float ridge = shade_strip(edge_f - 0.005, 0.00068, 0.0013);
        float brush = (quality >= 2) ? shade_noise(vec3(p.x * 1939.0, p.y * 1911.0, p.z * 27.0)) : 0.0;
        float nick = smoothstep(0.12, 0.44, grain + 0.33 * patches + 0.63 * brush + 0.48 * bevel);
        vec3 face_c = vec3(0.052, 0.048, 0.044) * (1.0 + 0.18 * brush + 0.13 * patches + 0.16 * grain);
        albedo = mix(face_c + vec3(0.079, 0.071, 0.063) * nick * bevel, vec3(0.003, 0.004, 0.004), gasket);
        F = mix(vec3(0.043, 0.041, 0.04) + 0.095 * ridge, vec3(0.019), gasket);
        rough = mix(0.552 + 0.076 * brush - 0.103 * nick, 0.71, gasket);
        coatAmount = 0.0;
        dn = orangePeel.yzw * 0.026 + T * ridge * 0.18;
    }

    // Worn bronze impressions and dark inset at the front of the arm rest.
    if (id == 1 && q.x < 32.0 && q.y > 104.0 && q.y < 160.0)
    {
        vec2 st = vec2(q.x + 0.212 * (q.y - 106.0), q.y - 0.139 * (q.x - 15.0));
        float d_ax = abs(st.x - 16.1);
        float row = clamp(round((st.y - 111.2) / 9.5), 0.0, 2.0);
        vec2 z = vec2((d_ax - 4.73) * 0.325, (st.y - 111.2 - 9.5 * row) * 0.253);
        z.x += z.y * 0.27 * (row - 1.0);
        float r = length(z);
        float emboss = 1.0 - smoothstep(0.78, 1.04, r);
        float lip = shade_strip(r - 1.0, 0.065, 0.094);
        float wear_a = smoothstep(-0.16, 0.4, grain + 0.38 * patches + 0.14 * cloud);
        float seam_a = shade_strip(st.y - 105.4, 0.31, 0.45);
        float zone = smoothstep(104.0, 106.0, st.y) * (1.0 - smoothstep(133.0, 136.0, st.y));
        vec3 back = vec3(0.115, 0.103, 0.086) * (1.0 + 0.22 * grain + 0.27 * cloud + 0.23 * patches);
        vec3 brass = mix(vec3(0.055, 0.032, 0.011), vec3(0.093, 0.077, 0.048), wear_a);
        albedo = mix(albedo, mix(back, brass, emboss) * (1.0 - 0.78 * lip - 0.45 * seam_a), zone);
        F = mix(F, mix(vec3(0.097, 0.089, 0.076), vec3(0.095, 0.073, 0.052), emboss) * (1.0 - 0.69 * lip), zone);
        rough = mix(rough, 0.47 - 0.081 * wear_a + 0.16 * lip, zone);
        dn = mix(dn, (T * z.x * sign(st.x - 16.0) + B * z.y) * (0.39 * lip - 0.11 * emboss) + 0.029 * tooth.yzw, zone);

        float u_a = q.x - 12.83;
        float sd = max(abs(u_a) - 5.69, abs(q.y - 145.0) - 9.48);
        sd = max(sd, 135.5 - q.y + 0.96 * abs(u_a));
        float inset = 1.0 - smoothstep(-0.21, 0.12, sd);
        float edge_i = shade_strip(sd, 0.31, 0.28);
        float rowlight = shade_strip(mod(q.y - 140.0, 2.25) - 1.125, 0.25, 0.19)
                       * shade_strip(u_a, 3.47, 0.36) * shade_strip(q.y - 143.0, 3.62, 0.55);
        float slits = shade_strip(abs(u_a) - 2.22, 0.54, 0.21) * shade_strip(q.y - 150.0, 2.38, 0.45);
        albedo = mix(albedo, vec3(0.008, 0.007, 0.006) + vec3(0.069, 0.059, 0.046) * (rowlight + slits), inset);
        albedo += edge_i * vec3(0.057, 0.052, 0.043);
        rough = mix(rough, 0.65 - 0.33 * rowlight - 0.27 * slits, inset);
        F = mix(F, vec3(0.014 + 0.076 * rowlight + 0.12 * slits), inset);
        dn = mix(dn, B * 0.24 * rowlight + T * slits * 0.21, inset);
    }

    if (has_obj_space && id == 1 && p.x < -0.086 && q.x > 151.0 && q.x < 168.35 && q.y < 59.0 && abs(p.y) > 0.10)
    {
        float seam_b = q.y - 35.3 - 0.27 * (q.x - 165.0);
        float bend = shade_strip(seam_b, 0.26, 0.53);
        float rim_b = shade_strip(q.x - 154.8, 0.14, 0.51);
        float wear_b = smoothstep(0.16, 0.64, 0.46 * grain + 0.61 * patches + 0.23 * cloud);
        albedo *= 1.0 - 0.78 * bend - 0.26 * rim_b;
        albedo += vec3(0.046, 0.041, 0.032) * wear_b * (0.21 + 0.76 * shade_strip(seam_b - 0.71, 0.38, 0.6) + 0.8 * rim_b);
        F *= 1.0 - 0.81 * bend;
        rough += 0.19 * bend;
        dn += B * 0.31 * bend * sign(seam_b);
    }

    if (id == 1 && q.x > 138.0 && q.x < 168.0 && q.y > 38.0 && q.y < 60.0 && (!has_obj_space || p.x < -0.055))
    {
        vec2 d = q - vec2(153.5, 49.5);
        vec2 box = abs(d) - vec2(11.0, 7.0);
        float sd = length(max(box, vec2(0.0))) - 1.5;
        float rib = 1.0 - smoothstep(-1.12, 0.24, sd);
        float phase = mod(q.y - 41.8, 3.81) - 1.9;
        float slots = shade_strip(phase, 0.46, 0.43);
        albedo = mix(albedo, mix(vec3(0.015, 0.013, 0.012), vec3(0.072, 0.076, 0.081), slots), rib);
        F = mix(F, vec3(0.029 + 0.11 * slots), rib);
        rough = mix(rough, 0.615 - 0.26 * slots, rib);
        dn += B * (0.35 * sin(phase * 1.65) * rib);
    }

    // ---------- R5 panels.glsl: turntable belt, cockpit return, fork prism, ribs, controls, shell breaks, socket
    if (id == 0 && q.y > 215.0 && q.x > 66.0)
    {
        float x = q.x;
        float y = q.y;
        float cut = min(abs(x - 163.2 - 0.21 * (y - 237.0)), abs(x - 205.8 + 0.54 * (y - 236.0)));
        float groove = shade_strip(cut, 0.12, 0.37);
        float notch = shade_box_dist(vec2((x - 163.2) - 0.21 * (y - 237.0), y - 237.0), vec2(1.18, 3.15), 0.63);
        float fillFace = shade_strip(y - 247.0 - 0.27 * (x - 177.0), 0.15, 0.51) * shade_strip(x - 187.0, 5.0, 12.0);
        float inlet = shade_box_dist(vec2(x - 134.0, y - 244.0 + 0.12 * (x - 134.0)), vec2(5.2, 2.6), 1.45);
        float hole = 1.0 - smoothstep(0.0, 0.38, min(notch, inlet));
        float vents = shade_strip(x - 83.0, 10.0, 3.0) * shade_strip(y - 248.0, 3.0, 1.0);
        float louver = shade_strip(mod(x + 0.33 * (y - 248.0), 2.45) - 1.225, 0.51, 0.33);
        hole = max(hole, vents * (0.49 + 0.51 * louver));
        dn += T * (0.48 * vents * sin(2.565 * (x + 0.33 * (y - 248.0))));
        float face_b = 1.0 - smoothstep(0.12, 0.49, abs(y - 235.0 - 0.19 * (x - 166.0)));
        float edge_b = shade_strip(cut - 0.73, 0.11, 0.34);
        float up_b = smoothstep(217.0, 252.0, y);
        float chevron = shade_strip(abs(x - 179.0) * 0.58 + y - 241.0, 0.12, 0.25);
        float gouge = shade_strip(y - 246.0 - 0.46 * (x - 189.0), 0.06, 0.49) * shade_strip(x - 187.0, 4.0, 5.0);
        face_b = max(fillFace, max(max(chevron, gouge), face_b));
        vec3 steel = mix(vec3(0.053, 0.05, 0.05), vec3(0.131, 0.123, 0.118), up_b);
        albedo = steel * (1.0 + 0.23 * cloud + 0.25 * patches + 0.26 * grain + 0.28 * brushedLine
                          + 0.38 * face_b + 0.41 * edge_b) * (1.0 - 0.84 * max(hole, groove));
        F = vec3(0.101, 0.105, 0.112) * (1.0 - 0.88 * max(groove, hole));
        rough = 0.446 + 0.034 * grain + 0.12 * groove + 0.079 * patches;
        dn += (edge_b * 0.21 - groove * 0.11) * T + tooth.yzw * 0.014;
    }

    if (id == 1)
    {
        // Dark curved return along the pale cockpit rim.
        if (has_obj_space && q.y < 83.0 && q.y > 47.0 && q.x < 62.0 && p.x < -0.14 && p.z > 0.62)
        {
            float d = length((q - vec2(58.0, 88.5)) * vec2(0.84, 1.0)) - 31.9;
            float notch = shade_strip(d, 1.11, 0.43);
            float pinstripe = shade_strip(d - 3.36, 0.28, 0.42) * smoothstep(1.0, 12.0, abs(p.y) * 155.0);
            float groove = max(notch, pinstripe);
            float shine = shade_strip(abs(d) - 1.53, 0.17, 0.47);
            albedo = mix(vec3(0.298, 0.277, 0.243), vec3(0.011, 0.011, 0.012), groove) * (1.0 + 0.19 * patches + 0.16 * grain);
            F = vec3(0.143 - 0.12 * groove + 0.11 * shine);
            rough = 0.419 + 0.19 * groove - 0.108 * shine;
            dn += shine * sign(d) * 0.23 * (T * 0.41 + B);
        }

        // Violet two-lobed emissive prism on the back of the fork.
        if (q.x < 57.0 && q.y < 46.0)
        {
            vec2 z = q - vec2(32.0, 20.0);
            z.y -= 0.12 * z.x;
            float inner = length(vec2(z.x * 0.48, abs(z.y) - 6.57));
            float insert_m = 1.0 - smoothstep(4.2, 5.9, inner);
            float bevelLine = shade_strip(inner - 6.1, 0.15, 0.65);
            albedo = mix(vec3(0.038, 0.023, 0.065), vec3(0.087, 0.028, 0.19), insert_m);
            F = vec3(0.079, 0.062, 0.114) + bevelLine * 0.14;
            rough = 0.39 - 0.23 * insert_m;
            energy = insert_m * (0.71 + 0.49 * shade_strip(inner, 1.0, 3.7));
            glow = shade_sat(energy);
        }

        // Crisp seat rim groove & return line.
        if (q.x > 169.0 && q.y > 61.0)
        {
            float d = shade_seat_rim(q);
            float edge_r = shade_strip(d, 0.07, 0.44);
            float returnLine = shade_strip(d + 1.07, 0.06, 0.34);
            albedo *= 1.0 - 0.83 * edge_r - 0.24 * returnLine;
            F *= 1.0 - 0.78 * edge_r;
            dn += 0.28 * shade_strip(d, 0.15, 0.68) * sign(d) * ((q.y > 219.0 || q.y < 96.0) ? B : T);
        }

        // Bank of 9 raised metal ribs under the fork (registered in object space).
        if (has_obj_space && p.x > 0.54 && p.x < 0.805 && p.z > 0.572 && p.z < 0.691)
        {
            float k = clamp(round((p.x - 0.584) / 0.022), 0.0, 8.0);
            float d = (p.x - 0.584 - 0.022 * k) / 0.011;
            float band = smoothstep(0.618, 0.649, p.z) * smoothstep(0.567, 0.583, p.x)
                       * (1.0 - smoothstep(0.760, 0.782, p.x));
            float high = 1.0 - smoothstep(0.50, 0.81, abs(d));
            float rim_f = shade_strip(abs(d) - 0.54, 0.032, 0.2);
            float cut_f = shade_strip(p.z - 0.605, 0.00036, 0.0014);
            cut_f = max(cut_f, shade_strip(p.x - 0.763, 0.00058, 0.0012));
            vec3 metal_f = mix(vec3(0.009, 0.012, 0.018), vec3(0.066, 0.064, 0.058), high);
            albedo = mix(vec3(0.039, 0.036, 0.035), metal_f, band)
                   * (1.0 + 0.22 * cloud + 0.27 * patches + 0.24 * grain + 0.58 * rim_f * band) * (1.0 - 0.83 * cut_f);
            F = mix(vec3(0.097, 0.094, 0.09), vec3(0.025 + 0.119 * high + 0.064 * rim_f), band);
            rough = 0.519 - 0.18 * high * band + 0.056 * patches;
            dn += vec3(1.0, 0.0, 0.0) * band * rim_f * sign(d) * 0.69;
        }

        // Tapered shielded light guide with central socket, concentric lens, and controls.
        if (q.x > 84.0 && q.x < 112.5 && q.y > 165.0)
        {
            float x = q.x - 98.0;
            float y = q.y - 197.0;
            float r = length(vec2(x, y * 0.94));
            float well = 1.0 - smoothstep(6.62, 7.13, r);
            float ring = shade_strip(r - 4.85, 0.31, 0.43);
            float core = 1.0 - smoothstep(1.61, 2.18, r);
            float line = shade_strip(abs(x) - 10.3, 0.09, 0.43);
            float ridge = shade_strip(r - 6.45, 0.17, 0.64);
            float track = shade_strip(abs(x) - 5.61 - 0.078 * y, 0.68, 0.47) * smoothstep(5.0, 10.0, -y);
            float cable = shade_strip(abs(x) - 2.2 - 0.31 * sin(y * 0.36), 0.18, 0.52) * smoothstep(4.0, 11.0, -y);
            float emit_l = track * 0.64 + cable * 0.76 + core * 0.081 + ring * 0.17;
            float lead = shade_strip(abs(x) - 1.32, 0.23, 0.42) * smoothstep(3.85, 6.32, -y);
            float fork_l = shade_strip(abs(x) - 7.62 + 0.032 * y, 0.28, 0.44) * shade_strip(y + 17.0, 5.0, 6.0);
            float lug = shade_strip(abs(x) - 7.73 + 0.63 * (abs(y) - 6.6), 0.42, 0.45) * shade_strip(abs(y) - 6.6, 0.93, 0.66);
            float maskLine = max(lead, max(fork_l, lug));
            emit_l *= 1.0 - 0.88 * maskLine;
            vec3 housing = mix(vec3(0.178, 0.167, 0.156), vec3(0.012, 0.009, 0.018) + 0.023 * ring, well);
            albedo = housing * (1.0 - 0.85 * maskLine) * (1.0 + 0.18 * cloud + 0.27 * grain + 0.18 * patches) * (1.0 - 0.76 * line);
            F = mix(vec3(0.113, 0.107, 0.088), vec3(0.058 + 0.14 * ridge), well);
            rough = 0.421 + 0.08 * grain - 0.11 * ridge;
            dn += 0.42 * ridge * (T * x + B * y) / max(1.0, r);
            energy = emit_l + smoothstep(0.0, 22.0, -y) * shade_strip(x, 4.81, 6.9) * 1.17 * (1.0 - 0.98 * maskLine);
            glow = shade_sat(energy);

            if (q.y > 210.0)
            {
                vec2 local = q - vec2(98.0, 231.0);
                float slot = shade_box_dist(local - vec2(0.0, -4.7), vec2(8.21, 5.42), 4.97);
                float upper_c = 1.0 - smoothstep(0.06, 0.51, slot);
                float edge_c = shade_strip(slot, 0.24, 0.33);
                float rail = shade_strip(abs(x) - 8.33, 0.1, 0.36);
                float d_c = length(vec2(x, y - 43.0));
                float lever = shade_box_dist(local - vec2(0.0, 7.8), vec2(5.91, 2.37), 1.35);
                float circle = max(shade_strip(lever, 0.34, 0.61), shade_strip(d_c - 2.27, 0.19, 0.42));
                float split_c = shade_strip(local.y + 4.64, 0.44, 0.46) * upper_c;
                float tab = shade_strip(abs(x) - 3.8, 0.51, 0.3) * shade_strip(local.y - 7.8, 0.63, 0.31);
                dn += B * (0.49 * split_c * sign(local.y + 4.64) + 0.21 * circle * sign(local.y - 7.8));
                upper_c = shade_sat(0.53 * upper_c + 0.48 * split_c + 0.34 * tab);
                float bar = shade_strip(y - 47.8, 0.89, 0.87) * shade_strip(x, 7.5, 0.36);
                float grating = shade_strip(mod(x, 2.4) - 1.2, 0.37, 0.24);
                albedo = vec3(0.126, 0.108, 0.089) * (1.0 + 0.23 * grain + 0.32 * cloud + 0.2 * brushedLine)
                       * (1.0 - 0.64 * upper_c - 0.29 * edge_c)
                       * (1.0 - 0.86 * max(max(rail, circle), bar * (0.51 + 0.48 * grating)));
                F = vec3(0.11, 0.103, 0.079) * (1.0 - 0.74 * max(upper_c, circle));
                rough = 0.483 + 0.21 * upper_c - 0.21 * edge_c;
                dn += B * (edge_c * 0.33 * sign(local.y + 3.7) + 0.18 * bar)
                    + 0.26 * circle * (T * x + B * (y - 43.0)) / max(1.0, d_c);
            }
        }

        // Upper shell plating breaks.
        if (has_obj_space && p.x > 0.42 && p.z > 0.708)
        {
            float arc_u = abs(p.x - 0.62) + 0.49 * abs(p.y);
            float groove_u = shade_strip(arc_u - 0.126, 0.00045, 0.00115);
            float end_u = shade_strip(p.x - 0.815, 0.00053, 0.00123);
            float under = smoothstep(0.71, 0.826, p.z);
            albedo *= mix(0.29, 0.92, under) * (1.0 - 0.84 * max(groove_u, end_u));
            F *= mix(0.39, 0.94, under) * (1.0 - 0.84 * max(groove_u, end_u));
            rough += 0.11 * (1.0 - under);
            dn += vec3(1.0, 0.0, 0.0) * 0.22 * groove_u * sign(arc_u - 0.126);
        }

        // Circular toothed socket.
        if (q.x > 112.5 && q.x < 163.0 && q.y > 210.0)
        {
            vec2 local = q - vec2(130.0, 237.0);
            float r = length(local);
            float band = shade_strip(r - 9.6, 0.12, 0.45);
            float phi = atan(local.y, local.x);
            float spoke_s = mod(phi + 0.013 * r + 3.32, 0.47) - 0.235;
            float teeth = shade_strip(spoke_s, 0.019, 0.046) * shade_strip(r - 12.0, 2.25 + 1.91 * cos(phi * 7.0), 1.0);
            float socket = 1.0 - smoothstep(8.0, 9.56, r);
            albedo = mix(albedo, vec3(0.009, 0.009, 0.012) * (1.0 + 0.7 * cloud + 0.43 * grain), socket);
            F = mix(F, vec3(0.023 + 0.069 * shade_strip(r - 7.5, 0.16, 0.47)), socket);
            rough += 0.16 * socket;
            dn += socket * (T * local.x + B * local.y) * 0.017;
            albedo *= 1.0 - 0.79 * max(band, teeth);
            dn += 0.19 * band * (T * local.x + B * local.y) / max(r, 1.0);
        }
    }

    // ---------- R5 wear.glsl: object-space leg aging, paint chips, oxide, scoured foot pad
    {
        float fleck = (quality >= 2) ? shade_noise(p * 496.0) : 0.0;
        float stain = shade_noise(p * 16.3) + 0.63 * cloud + 0.32 * patches;
        float grit = 0.43 * grain + 0.48 * fleck + 0.28 * patches + 0.32 * stain;
        float scrape = (quality >= 2) ? shade_noise(vec3(p.x * 760.0, p.y * 683.0, p.z * 61.0)) : 0.0;
        float joint = smoothstep(0.046, 0.32, seam);
        float lip_w = smoothstep(0.045, 0.41, length(slope));
        float foot = 0.0;
        float armor = 0.0;
        float border = 0.0;
        float deposit = 0.0;
        float dent = 0.0;
        float polish = 0.0;

        if (id == 0 && q.x < 78.0 && q.y < 111.0)
        {
            float x = abs(q.x - 41.1);
            float rail = (18.7 + 0.185 * q.y) - x;
            float end_l = 78.0 + 0.0118 * x * x - q.y;
            armor = smoothstep(-0.52, 0.35, end_l);
            foot = 1.0 - armor;
            border = max(1.0 - smoothstep(0.0, 6.1, rail + stain * 2.0),
                         1.0 - smoothstep(0.3, 5.0, end_l + stain * 1.45));
            deposit = armor * max(border, 0.39 * smoothstep(12.0, 32.0, x));
            polish = armor * (1.0 - smoothstep(3.0, 19.0, x)) * smoothstep(30.0, 68.0, q.y);
            float hole = min(min(length(q - vec2(31.0, 13.0)), length(q - vec2(31.0, 51.0))),
                             min(length(q - vec2(56.0, 58.0)), length(q - vec2(21.0, 65.0))));
            dent = 1.0 - smoothstep(0.81, 2.04, hole + 0.67 * fleck + 0.34 * grain);
        }

        float cockpit = float(id == 1 && q.x > 169.0 && q.y > 61.0);
        if (cockpit > 0.0)
        {
            float rim_c = shade_seat_rim(q);
            float panel_c = length((q - vec2(251.0, 165.0)) * vec2(1.0, 0.92)) - 41.0;
            float line_c = shade_strip(rim_c + 1.43 * stain, 0.6, 3.15);
            border = max(line_c, 0.72 * shade_strip(panel_c + 1.53 * stain, 0.8, 6.0));
            deposit = max(line_c, 0.41 * shade_strip(rim_c, 2.0, 8.0));
            deposit = max(deposit, 0.53 * shade_strip(panel_c, 1.0, 6.3));
            float trail = shade_noise(p * vec3(271.0, 291.0, 21.0));
            deposit = shade_sat(deposit + 0.61 * smoothstep(0.15, 0.44, trail + 0.19 * cloud)
                                * shade_strip(rim_c - 3.0, 2.0, 10.0));
        }

        float paint = max(red, armor);
        float protectedArea = max(deposit, 0.68 * joint);
        float haze_w = smoothstep(-0.21, 0.58, stain + 0.51 * grit);
        float rub_w = shade_sat(0.43 * bevel + 0.53 * lip_w + 0.64 * border + 0.078 * paint);
        float scuff = smoothstep(0.52, 0.79, grit + 0.18 * scrape + 0.60 * rub_w);
        float chip = smoothstep(0.62, 0.86, grit + 0.21 * scrape + 0.61 * rub_w);
        float cavity = shade_sat(protectedArea * (0.74 + 0.68 * grit + 0.16 * stain));

        // Garnet primer & bare metal edge wear on painted panels.
        albedo *= mix(vec3(1.0), vec3(1.02, 1.02, 0.93) * (0.82 + 0.34 * haze_w + 0.23 * polish), paint);
        F *= 1.0 - paint * (0.21 + 0.18 * stain);
        rough += paint * (0.043 + 0.068 * stain - 0.102 * polish);
        coatAmount *= shade_sat(0.73 + 0.29 * polish - 0.79 * scuff - 0.68 * cavity);
        albedo *= 1.0 - 0.89 * cavity;
        F *= 1.0 - 0.68 * cavity;
        rough += 0.14 * cavity;

        vec3 primer = mix(vec3(0.04, 0.032, 0.037), vec3(0.096, 0.077, 0.066), haze_w);
        albedo = mix(albedo, primer, scuff * paint * 0.85);
        F = mix(F, vec3(0.06, 0.05, 0.05), scuff * paint);
        albedo = mix(albedo, vec3(0.143, 0.116, 0.093), chip * paint);
        F = mix(F, vec3(0.201, 0.174, 0.137), chip * paint);
        rough = mix(rough, 0.39, chip * paint);
        albedo = mix(albedo, vec3(0.014, 0.003, 0.002), dent);
        F = mix(F, vec3(0.009), dent);
        coatAmount *= 1.0 - dent;

        // Soot under the fork, warm tarnish in ivory trim recesses, palm burnishing.
        float trimZone = float(id == 1 && q.x < 34.0 && q.y > 77.0 && q.y < 162.0);
        float gun = float(has_obj_space && p.x > 0.23 && p.z > 0.47);
        float cushionZone = float(in_seat_back);

        if (cockpit > 0.0 && q.y > 135.0)
        {
            float rim_c2 = shade_seat_rim(q);
            float line_c2 = shade_strip(rim_c2 + 0.68 * stain, 0.29, 1.24);
            float nick_c2 = smoothstep(0.34, 0.64, grit + 0.61 * border);
            albedo = mix(albedo, vec3(0.035, 0.024, 0.022), line_c2 * 0.78);
            albedo = mix(albedo, vec3(0.133, 0.108, 0.09), nick_c2 * 0.68);
            F *= 1.0 - 0.69 * line_c2;
            rough += 0.16 * line_c2;
        }

        float alloyZone = (1.0 - paint) * (1.0 - cushionZone) * (1.0 - foot);
        float patina = shade_sat(0.21 + 0.46 * haze_w + 0.23 * bevel + 0.15 * lip_w + 0.16 * trimZone + 0.16 * gun);
        float oxidized = alloyZone * patina;
        albedo *= mix(vec3(1.0), vec3(0.56, 0.45, 0.33), oxidized);
        F *= mix(vec3(1.0), vec3(0.45, 0.37, 0.31), oxidized);
        rough += oxidized * 0.119;

        float touch = smoothstep(0.21, 0.64, grit + 0.49 * bevel + 0.27 * lip_w + 0.15 * trimZone) * alloyZone;
        albedo = mix(albedo, vec3(0.132, 0.115, 0.092), touch * 0.68);
        F = mix(F, vec3(0.246, 0.212, 0.169), touch * 0.82);
        rough = mix(rough, 0.331, touch);

        // Dark socket and gold-grey oxide around scoured foot contact pad.
        if (foot > 0.0)
        {
            vec2 sz = (q - vec2(41.0, 90.0)) / vec2(7.4, 10.6);
            float r = length(sz) + 0.081 * grit + 0.11 * stain;
            float core = 1.0 - smoothstep(0.66, 1.07, r + 0.21 * stain);
            float ring_f = shade_strip(r - 1.12, 0.058, 0.092);
            float buff = shade_sat(0.47 * core + 0.25 * ring_f + 0.49 * grit + 0.23 * scrape + 0.27 * bevel);
            float dirt = smoothstep(0.9, 1.23, r) * smoothstep(-0.38, 0.34, stain + 0.68 * grit);
            vec3 oxide = mix(vec3(0.024, 0.022, 0.021), vec3(0.041, 0.03, 0.021), dirt);
            albedo = mix(albedo, mix(oxide, vec3(0.166, 0.155, 0.138), buff), foot);
            F = mix(F, mix(vec3(0.032, 0.026, 0.018), vec3(0.272, 0.251, 0.21), buff), foot);
            rough = mix(rough, 0.66 - 0.38 * buff + 0.053 * scrape, foot);
            coatAmount *= 1.0 - foot;
            dn += foot * (0.055 * tooth.yzw + 0.07 * T * scrape + ring_f * 0.27 * (T * sz.x + B * sz.y));
        }

        dn += (0.074 * chip + 0.052 * scuff + 0.024 * oxidized) * tooth.yzw;
    }

    // Apply tangent/object-space normal perturbation cleanly and return to world space.
    if (quality >= 2)
    {
        vec3 proj = dn - n * dot(n, dn);
        float plen = length(proj);
        if (plen > 1.0e-6)
            proj *= min(1.0, 0.72 / plen);
        n = normalize(n + proj);
    }

    vec3 final_n = has_obj_space ? normalize(rot_o2w * n) : normalize(n);
    if (dot(final_n, geo_n) < 0.15)
        final_n = normalize(mix(geo_n, final_n, 0.5));

    // Emissive violet-blue Covenant indicators (fork prism + light guide).
    F = mix(F, vec3(0.064, 0.046, 0.105), glow);
    rough = mix(rough, 0.18, glow);
    vec3 emission = energy * vec3(0.31, 0.097, 1.41) + glow * glow * vec3(0.17, 0.19, 0.57);
    if (glow < 0.01)
        emission = max(emission, in_emission * 0.25);

    // Fold dielectric clearcoat (portrait.comp coatAlpha) into single-lobe PT GGX.
    float coat_amt = clamp(coatAmount, 0.0, 1.0);
    float coat_alpha = clamp(0.049 + 0.12 * (rough - 0.32), 0.024, 0.093);
    float coat_r = sqrt(coat_alpha);
    float eff_rough = mix(rough, coat_r, coat_amt * 0.55);
    vec3 eff_f0 = mix(F, max(F, vec3(0.042) + 0.62 * F), coat_amt);
    float peak_f0 = max(eff_f0.r, max(eff_f0.g, eff_f0.b));
    float rough_damp = 1.0 - 0.50 * smoothstep(0.48, 0.82, eff_rough);
    vec3 eff_f90 = mix(vec3(0.38), vec3(1.0), smoothstep(0.018, 0.090, peak_f0)) * mix(0.62, 1.0, rough_damp);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_n = final_n;
    out_rough = clamp(eff_rough, 0.115, 0.96);
    out_f0 = clamp(eff_f0, vec3(0.008), vec3(0.95));
    out_f90 = clamp(eff_f90, vec3(0.0), vec3(1.0));
}

#endif // VEHICLE_SHADE_GLSL
