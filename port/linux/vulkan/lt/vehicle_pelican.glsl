// VEHICLE_PELICAN.GLSL
//
// D77-TC Pelican Dropship R6 physically pure procedural PBR material finish
// (exact real-time port of Astra's pelican-study R6: finish.glsl, materiel.glsl,
// coating.glsl, build.py, bay.py).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically across:
//   - lt/material_draw.frag         (Mode 0 raster)
//   - lt/pt_eval_surface.glsl       (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Wavefront RT bounce)
//   - lt/lt2_pt_ser_model.rchit     (SER RT bounce)
//
// Assigned family ID: XGPU_SCENERY_FAMILY_PELICAN = 12u
// Profiles (sc_prof, 0u..6u):
//   0 (PELICAN_PROFILE_HULL)         : vehicles/pelican/shaders/hull
//   1 (PELICAN_PROFILE_BAY)          : vehicles/pelican/shaders/pelican_bay
//   2 (PELICAN_PROFILE_BAY_FLOOR)    : vehicles/pelican/shaders/bay_floor
//   3 (PELICAN_PROFILE_BAY_SEAT_NET) : vehicles/pelican/shaders/bay_cargo_net
//   4 (PELICAN_PROFILE_DECALS)       : vehicles/pelican/shaders/decals
//   5 (PELICAN_PROFILE_COCKPIT)      : vehicles/pelican/shaders/cockpit
//   6 (PELICAN_PROFILE_GLASS)        : vehicles/pelican/shaders/pelican_glass

#ifndef VEHICLE_PELICAN_GLSL
#define VEHICLE_PELICAN_GLSL

#define PELICAN_PROFILE_HULL         0
#define PELICAN_PROFILE_BAY          1
#define PELICAN_PROFILE_BAY_FLOOR    2
#define PELICAN_PROFILE_BAY_SEAT_NET 3
#define PELICAN_PROFILE_DECALS       4
#define PELICAN_PROFILE_COCKPIT      5
#define PELICAN_PROFILE_GLASS        6

// ---------- Compute-safe tangent & basis helpers

mat3 pel_basis(vec3 n)
{
    vec3 up = abs(n.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    vec3 t = normalize(cross(up, n));
    return mat3(t, cross(n, t), n);
}

// Compute-safe tangent-frame derivation from screen-space or ray-differential derivatives.
void pelican_tangent_frame(
    vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
    out vec3 out_t, out vec3 out_b)
{
    float det = dux.x * duy.y - duy.x * dux.y;
    if (abs(det) > 1.0e-12)
    {
        float inv_det = 1.0 / det;
        vec3 tv = (dpx * duy.y - dpy * dux.y) * inv_det;
        vec3 bv = (dpy * dux.x - dpx * duy.x) * inv_det;
        tv -= face_n * dot(tv, face_n);
        bv -= face_n * dot(bv, face_n);
        float tl = dot(tv, tv);
        float bl = dot(bv, bv);
        if (tl > 1.0e-12 && bl > 1.0e-12)
        {
            out_t = tv * inversesqrt(tl);
            out_b = bv * inversesqrt(bl);
            return;
        }
    }
    mat3 b = pel_basis(face_n);
    out_t = b[0];
    out_b = b[1];
}

// ---------- Exact procedural noise primitives from R6 portrait.comp

vec3 pel_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float pel_noise(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    vec3 u = vec3(1.0, 0.0, 0.0);
    vec3 v = u.yxz;
    vec3 w = u.yzx;
    return mix(
        mix(mix(pel_hash3(i).x, pel_hash3(i + u).x, t.x),
            mix(pel_hash3(i + v).x, pel_hash3(i + u + v).x, t.x), t.y),
        mix(mix(pel_hash3(i + w).x, pel_hash3(i + w + u).x, t.x),
            mix(pel_hash3(i + w + v).x, pel_hash3(i + w + u + v).x, t.x), t.y),
        t.z) - 0.5;
}

float pel_hash_i(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 pel_cloud3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(
        pel_hash_i(i),
        pel_hash_i(i + ivec3(0, 1, 0)),
        pel_hash_i(i + ivec3(0, 0, 1)),
        pel_hash_i(i + ivec3(0, 1, 1)));
    vec4 b = vec4(
        pel_hash_i(i + ivec3(1, 0, 0)),
        pel_hash_i(i + ivec3(1, 1, 0)),
        pel_hash_i(i + ivec3(1, 0, 1)),
        pel_hash_i(i + ivec3(1, 1, 1)));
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

// Nyquist attenuation for world/model-space frequency `freq` at pixel footprint `px`.
float pel_aa(float freq, float px)
{
    return 1.0 - smoothstep(0.22, 0.72, freq * px);
}

// ---------- Analytical 2D SDF + gradient helpers (512x512 atlas space)

float pel_rbox(vec2 p, vec2 half_ext, float r)
{
    vec2 q = abs(p) - half_ext + r;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

float pel_rbox_grad(vec2 p, vec2 half_ext, float r, out vec2 g)
{
    vec2 s = vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    vec2 q = abs(p) - half_ext + r;
    if (q.x > 0.0 && q.y > 0.0)
    {
        float l = length(q);
        g = s * (q / max(l, 1.0e-6));
        return l - r;
    }
    if (q.x > q.y)
    {
        g = vec2(s.x, 0.0);
        return q.x - r;
    }
    g = vec2(0.0, s.y);
    return q.y - r;
}

float pel_seg(vec2 p, vec2 a, vec2 b)
{
    vec2 ba = b - a;
    vec2 pa = p - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-8), 0.0, 1.0);
    return length(pa - ba * h);
}

float pel_seg_grad(vec2 p, vec2 a, vec2 b, out vec2 g)
{
    vec2 ba = b - a;
    vec2 pa = p - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-8), 0.0, 1.0);
    vec2 v = pa - ba * h;
    float d = length(v);
    g = d > 1.0e-5 ? (v / d) : vec2(0.0);
    return d;
}

// Accumulate a panel groove seam with beveled shoulder and tangent-space normal slope.
// `g` points away from the seam centerline (d >= 0).
void pel_add_seam(
    float d, vec2 g, float width, float strength, float aa,
    inout float out_seam, inout float out_lip, inout float out_wear, inout vec2 out_grad)
{
    if (d > width + 3.2 + aa)
        return;
    float w = max(width, 0.35);
    float groove = 1.0 - smoothstep(w * 0.45, w + aa, d);
    float lip = exp(-pow((d - (w + 0.65)) / max(0.55, aa * 0.7), 2.0));
    out_seam = max(out_seam, groove * strength);
    out_lip = max(out_lip, lip * strength * 0.55);
    out_wear = max(out_wear, lip * strength * 0.48);
    // Groove slope tilts normal into the cut on both walls (dH/dd > 0 near d = w*0.65)
    float slope = exp(-pow((d - w * 0.65) / max(0.45, aa * 0.65), 2.0));
    out_grad -= g * (slope * strength * 0.34);
}

// Accumulate an inset rectangular/rounded plate border matching r6/build.py::inset().
// Signed `d` < 0 inside the plate, `d` > 0 outside; `g` points outward (+d).
void pel_add_inset(
    float d, vec2 g, float thickness, float lip_off, float strength, float aa,
    inout float out_seam, inout float out_lip, inout float out_wear, inout vec2 out_grad)
{
    float ad = abs(d);
    if (ad > thickness + lip_off + 2.8 + aa)
        return;
    float seam = 1.0 - smoothstep(thickness * 0.35, thickness * 0.55 + aa, ad);
    float bead = exp(-pow((d - lip_off) / max(0.42, aa * 0.65), 2.0));
    float rim  = exp(-pow((d + lip_off) / max(0.56, aa * 0.70), 2.0));
    out_seam = max(out_seam, seam * strength);
    out_lip  = max(out_lip,  bead * strength * 0.72);
    out_wear = max(out_wear, (bead + 0.42 * rim) * strength * 0.65);
    // Outward bevel at d ~ 0 + raised bead slope
    float s_dir = d >= 0.0 ? 1.0 : -1.0;
    float groove_wall = exp(-pow((ad - thickness * 0.42) / max(0.38, aa * 0.60), 2.0)) * s_dir;
    out_grad -= g * ((groove_wall * 0.36 - bead * 0.14 + rim * 0.12) * strength);
}

// Accumulate a countersunk flush rivet matching r6/build.py:70-75, 255-264.
void pel_add_rivet(
    vec2 dv, float r, float aa,
    inout float out_pit, inout float out_head, inout vec2 out_grad)
{
    float rr = length(dv);
    if (rr > r + 1.8 + aa)
        return;
    float pit = exp(-pow((rr - r) / max(0.30, aa * 0.55), 2.0));
    float head = 1.0 - smoothstep(r * 0.55, r * 0.92 + aa * 0.35, rr);
    out_pit = max(out_pit, pit);
    out_head = max(out_head, head);
    if (rr > 0.05)
        out_grad += (dv / rr) * (pit * 0.32 - head * 0.08);
}

// Fold R6 clearcoat lobe (thin dielectric glaze over matte/satin substrate) into
// the engine's single-lobe GGX representation (f0, f90, roughness) preserving energy.
void pel_apply_coat(float coat, inout float rough, inout vec3 f0, inout vec3 f90)
{
    float c = clamp(coat, 0.0, 0.85);
    if (c > 0.001)
    {
        rough = mix(rough, max(0.16, rough * 0.78), c * 0.45);
        f0 = mix(f0, max(f0, vec3(0.040)), c * 0.55);
        f90 = mix(f90, vec3(0.88, 0.90, 0.92), c * 0.50);
    }
}

// =========================================================================
// ANALYTICAL HULL ATLAS FEATURES (r6/build.py:76-271)
// Crisp panel seams, inset bevel lips, countersunk rivets, intake vents,
// wing louvers, dorsal service doors, canopy seal, and tangent-space normal
// gradients evaluated analytically in 512x512 atlas space (zero memory cost).
// =========================================================================
void pel_hull_atlas_features(
    vec2 plate, float fw_px,
    out float out_seam, out float out_lip, out float out_rivet_pit,
    out float out_rivet_head, out float out_wear_boost,
    out float out_recess, out float out_metal_insert, out float out_panel_tint,
    out vec2 out_grad)
{
    out_seam = 0.0;
    out_lip = 0.0;
    out_rivet_pit = 0.0;
    out_rivet_head = 0.0;
    out_wear_boost = 0.0;
    out_recess = 0.0;
    out_metal_insert = 0.0;
    out_panel_tint = 0.0;
    out_grad = vec2(0.0);

    float aa = max(0.30, 0.65 * fw_px);
    if (aa > 5.0)
        return;

    vec2 g;

    // 1. Wing upper sheet, leading-edge folded guard, intake vents, tip lamp & vanes
    if (plate.x < 156.0 && plate.y > 348.0 && plate.y < 488.0)
    {
        // Wing leading edge strip & inner return groove (build.py:206-212)
        vec2 g1, g2, g3;
        float d1 = pel_seg_grad(plate, vec2(22.0, 396.0), vec2(25.0, 412.0), g1);
        float d2 = pel_seg_grad(plate, vec2(25.0, 412.0), vec2(50.0, 445.0), g2);
        float d3 = pel_seg_grad(plate, vec2(50.0, 445.0), vec2(75.0, 476.0), g3);
        float d_lead = d1; vec2 g_lead = g1;
        if (d2 < d_lead) { d_lead = d2; g_lead = g2; }
        if (d3 < d_lead) { d_lead = d3; g_lead = g3; }

        float di1 = pel_seg_grad(plate, vec2(26.0, 396.0), vec2(29.0, 411.0), g1);
        float di2 = pel_seg_grad(plate, vec2(29.0, 411.0), vec2(53.0, 443.0), g2);
        float di3 = pel_seg_grad(plate, vec2(53.0, 443.0), vec2(77.0, 474.0), g3);
        float d_in = di1; vec2 g_in = g1;
        if (di2 < d_in) { d_in = di2; g_in = g2; }
        if (di3 < d_in) { d_in = di3; g_in = g3; }

        pel_add_seam(d_in, g_in, 0.90, 0.90, aa, out_seam, out_lip, out_wear_boost, out_grad);
        float lead_lip = exp(-pow((d_lead - 2.3) / max(0.85, aa), 2.0));
        out_lip = max(out_lip, lead_lip * 0.75);
        out_wear_boost = max(out_wear_boost, (1.0 - smoothstep(0.8, 7.2, d_lead)) * 0.80);
        out_grad -= g_lead * (lead_lip * 0.24);

        // Wing upper panel perimeter cuts (build.py:108-109, 204-205)
        float dw1 = pel_seg_grad(plate, vec2(24.0, 366.0), vec2(39.0, 389.0), g1);
        float dw2 = pel_seg_grad(plate, vec2(39.0, 389.0), vec2(99.0, 399.0), g2);
        float dw3 = pel_seg_grad(plate, vec2(99.0, 399.0), vec2(151.0, 398.0), g3);
        float dw = dw1; vec2 gw = g1;
        if (dw2 < dw) { dw = dw2; gw = g2; }
        if (dw3 < dw) { dw = dw3; gw = g3; }
        float dw4 = pel_seg_grad(plate, vec2(99.0, 399.0), vec2(104.0, 413.0), g1);
        float dw5 = pel_seg_grad(plate, vec2(104.0, 413.0), vec2(97.0, 464.0), g2);
        float dw6 = pel_seg_grad(plate, vec2(97.0, 464.0), vec2(72.0, 476.0), g3);
        if (dw4 < dw) { dw = dw4; gw = g1; }
        if (dw5 < dw) { dw = dw5; gw = g2; }
        if (dw6 < dw) { dw = dw6; gw = g3; }
        float dw7 = pel_seg_grad(plate, vec2(22.0, 365.0), vec2(98.0, 355.0), g1);
        float dw8 = pel_seg_grad(plate, vec2(98.0, 355.0), vec2(137.0, 365.0), g2);
        if (dw7 < dw) { dw = dw7; gw = g1; }
        if (dw8 < dw) { dw = dw8; gw = g2; }
        pel_add_seam(dw, gw, 0.85, 0.88, aa, out_seam, out_lip, out_wear_boost, out_grad);

        // Slight cool panel value contrast between upper wing fin & root cover (build.py:200-203)
        if (plate.y > 394.0 && plate.x < 103.0)
            out_panel_tint = 0.08;

        // Three wing-root intake vent slots + 3 pitched metallic grille blades (build.py:189-198)
        if (plate.x > 34.0 && plate.x < 52.0 && plate.y > 352.0 && plate.y < 367.0)
        {
            float vcx = clamp(round((plate.x - 39.0) * 0.25) * 4.0 + 39.0, 39.0, 47.0);
            float dv = pel_rbox_grad(plate - vec2(vcx, 359.4), vec2(1.25, 3.6), 0.7, g);
            float vs = 1.0 - smoothstep(-aa * 0.4, aa * 0.5, dv);
            pel_add_inset(dv, g, 0.66, 0.48, 0.88, aa, out_seam, out_lip, out_wear_boost, out_grad);
            out_recess = max(out_recess, vs);
            // Pitched blade sitting inside each vent slot
            float d_blade = abs(plate.x - (vcx - 0.55));
            float blade = (1.0 - smoothstep(0.25, 0.50 + aa * 0.5, d_blade)) * vs;
            out_metal_insert = max(out_metal_insert, blade);
            out_recess *= (1.0 - blade * 0.85);
        }

        // Wingtip recessed slot at (86.2..88.8, 447.4..456.9) (build.py:222-224)
        if (plate.x > 82.0 && plate.x < 93.0 && plate.y > 444.0 && plate.y < 461.0)
        {
            float ds = pel_rbox_grad(plate - vec2(87.5, 452.15), vec2(1.3, 4.75), 0.85, g);
            pel_add_inset(ds, g, 0.79, 0.56, 0.85, aa, out_seam, out_lip, out_wear_boost, out_grad);
            out_recess = max(out_recess, 1.0 - smoothstep(-aa * 0.4, aa * 0.5, ds));
        }

        // Dark wingtip cap strip (74,479)->(99,466) (build.py:225-227)
        if (plate.x > 68.0 && plate.x < 105.0 && plate.y > 460.0)
        {
            float dt = pel_seg_grad(plate, vec2(74.0, 479.0), vec2(99.0, 466.0), g);
            float cap_m = 1.0 - smoothstep(2.4, 3.2 + aa, dt);
            out_recess = max(out_recess, cap_m * 0.78);
            pel_add_seam(abs(dt - 2.9), g, 0.65, 0.75, aa, out_seam, out_lip, out_wear_boost, out_grad);
        }
    }

    // 2. Dorsal service deck: 3 service hatch panels, spine recess, cap, latch & 7 rivets (y < 64)
    if (plate.y < 66.0 && plate.x < 395.0)
    {
        // Spine service recess (87.4..146.3, 0.1..10.2) & machined cap (94.6..106.7, 0.1..6.8)
        float d_spine = pel_rbox_grad(plate - vec2(116.85, 5.15), vec2(29.45, 5.05), 1.0, g);
        pel_add_inset(d_spine, g, 1.05, 1.08, 0.90, aa, out_seam, out_lip, out_wear_boost, out_grad);
        if (d_spine < 0.0)
            out_metal_insert = max(out_metal_insert, (1.0 - smoothstep(-aa, aa, d_spine)) * 0.65);

        float d_cap = pel_rbox_grad(plate - vec2(100.65, 3.45), vec2(6.05, 3.35), 0.52, g);
        pel_add_inset(d_cap, g, 0.66, 0.51, 0.85, aa, out_seam, out_lip, out_wear_boost, out_grad);
        if (d_cap < 0.0)
            out_metal_insert = max(out_metal_insert, (1.0 - smoothstep(-aa, aa, d_cap)) * 0.85);

        // Three dorsal service panels (78..96, 98..171, 174..238, y = 24..59) (build.py:169-171)
        if (plate.y > 19.0 && plate.y < 64.0 && plate.x > 72.0 && plate.x < 245.0)
        {
            float dp1 = pel_rbox_grad(plate - vec2(87.0, 41.8), vec2(9.0, 17.6), 0.8, g);
            pel_add_inset(dp1, g, 0.65, 0.61, 0.82, aa, out_seam, out_lip, out_wear_boost, out_grad);
            if (dp1 < -0.5) out_panel_tint = max(out_panel_tint, 0.10);

            float dp2 = pel_rbox_grad(plate - vec2(134.5, 41.6), vec2(36.5, 17.2), 0.8, g);
            pel_add_inset(dp2, g, 0.65, 0.61, 0.82, aa, out_seam, out_lip, out_wear_boost, out_grad);
            if (dp2 < -0.5) out_panel_tint = max(out_panel_tint, 0.07);

            float dp3 = pel_rbox_grad(plate - vec2(198.0, 41.2), vec2(24.0, 17.0), 0.8, g);
            pel_add_inset(dp3, g, 0.65, 0.61, 0.80, aa, out_seam, out_lip, out_wear_boost, out_grad);
        }

        // Main longitudinal dorsal join y ~ 24 + cross joins at x = 75, 111, 180, 283 (build.py:112-114)
        {
            vec2 g_y = vec2(0.0, plate.y >= 24.0 ? 1.0 : -1.0);
            pel_add_seam(abs(plate.y - 24.0), g_y, 0.72, 0.82, aa, out_seam, out_lip, out_wear_boost, out_grad);
            if (plate.y > 20.0 && plate.y < 61.0)
            {
                float dx = abs(plate.x - 75.0); float sx = plate.x >= 75.0 ? 1.0 : -1.0;
                float d2 = abs(plate.x - 111.0); if (d2 < dx) { dx = d2; sx = plate.x >= 111.0 ? 1.0 : -1.0; }
                float d3 = abs(plate.x - 180.0); if (d3 < dx) { dx = d3; sx = plate.x >= 180.0 ? 1.0 : -1.0; }
                float d4 = abs(plate.x - 283.0); if (d4 < dx) { dx = d4; sx = plate.x >= 283.0 ? 1.0 : -1.0; }
                pel_add_seam(dx, vec2(sx, 0.0), 0.70, 0.78, aa, out_seam, out_lip, out_wear_boost, out_grad);
            }
        }

        // Dorsal rotary latch disk at (122.6, 34.5) (build.py:178-181)
        vec2 lv = plate - vec2(122.6, 34.5);
        float d_latch = length(lv);
        if (d_latch < 6.0)
        {
            vec2 gl = d_latch > 1.0e-4 ? (lv / d_latch) : vec2(1.0, 0.0);
            pel_add_inset(d_latch - 3.28, gl, 0.71, 0.58, 0.88, aa, out_seam, out_lip, out_wear_boost, out_grad);
            out_metal_insert = max(out_metal_insert, (1.0 - smoothstep(2.9, 3.3 + aa, d_latch)) * 0.82);
            pel_add_rivet(lv, 1.44, aa, out_rivet_pit, out_rivet_head, out_grad);
        }

        // 7 countersunk fasteners along dorsal spine y = 16.0 (build.py:145)
        if (plate.y > 12.0 && plate.y < 20.0 && plate.x > 33.0 && plate.x < 172.0)
        {
            float rx = 38.0 + round((plate.x - 38.0) / 21.5) * 21.5;
            pel_add_rivet(plate - vec2(rx, 16.0), 0.82, aa, out_rivet_pit, out_rivet_head, out_grad);
        }
    }

    // 3. Belly panel seams & dark equipment recesses (y in 64..184, x < 445)
    if (plate.y >= 64.0 && plate.y <= 184.0 && plate.x < 445.0)
    {
        vec2 g1, g2;
        float db1 = pel_seg_grad(plate, vec2(34.0, 70.0), vec2(45.0, 122.0), g1);
        float db2 = pel_seg_grad(plate, vec2(45.0, 122.0), vec2(45.0, 178.0), g2);
        pel_add_seam(db1 < db2 ? db1 : db2, db1 < db2 ? g1 : g2, 0.70, 0.75, aa, out_seam, out_lip, out_wear_boost, out_grad);
        float db3 = pel_seg_grad(plate, vec2(61.0, 125.0), vec2(108.0, 125.0), g1);
        float db4 = pel_seg_grad(plate, vec2(256.0, 139.0), vec2(344.0, 139.0), g2);
        pel_add_seam(db3 < db4 ? db3 : db4, db3 < db4 ? g1 : g2, 0.70, 0.75, aa, out_seam, out_lip, out_wear_boost, out_grad);
        // Belly dark recesses (build.py:92)
        float dr1 = pel_rbox(plate - vec2(240.0, 104.0), vec2(39.0, 15.0), 1.8);
        float dr2 = pel_rbox(plate - vec2(96.5, 165.0), vec2(51.5, 17.0), 1.8);
        float dr3 = pel_rbox(plate - vec2(183.5, 105.5), vec2(15.5, 11.5), 1.8);
        float dr = min(dr1, min(dr2, dr3));
        out_recess = max(out_recess, (1.0 - smoothstep(-aa, aa, dr)) * 0.85);
    }

    // 4. Fuselage flanks: chine seams, inspection cover, wing hinge + 3 louvers, vents & rivets
    if (plate.y > 182.0 && plate.y < 342.0 && plate.x < 408.0)
    {
        // Paired inspection cover above MARINES/E419 lettering (241.3..261.5, 249.2..256.8)
        if (plate.x > 234.0 && plate.x < 268.0 && plate.y > 243.0 && plate.y < 263.0)
        {
            float d_cov = pel_rbox_grad(plate - vec2(251.4, 253.0), vec2(10.1, 3.8), 2.9, g);
            pel_add_inset(d_cov, g, 0.65, 0.72, 0.90, aa, out_seam, out_lip, out_wear_boost, out_grad);
            pel_add_rivet(plate - vec2(246.0, 253.0), 0.80, aa, out_rivet_pit, out_rivet_head, out_grad);
            pel_add_rivet(plate - vec2(257.0, 253.0), 0.80, aa, out_rivet_pit, out_rivet_head, out_grad);
        }

        // Main flank horizontal, diagonal, and vertical drop cuts (build.py:102-107)
        {
            vec2 g1, g2, g3;
            float df = pel_seg_grad(plate, vec2(24.0, 310.0), vec2(239.0, 310.0), g1);
            vec2 gf = g1;
            float d2 = pel_seg_grad(plate, vec2(60.0, 261.0), vec2(118.0, 239.0), g2);
            if (d2 < df) { df = d2; gf = g2; }
            float d3 = pel_seg_grad(plate, vec2(118.0, 239.0), vec2(246.0, 207.0), g3);
            if (d3 < df) { df = d3; gf = g3; }
            float d4 = pel_seg_grad(plate, vec2(246.0, 207.0), vec2(343.0, 185.0), g2);
            if (d4 < df) { df = d4; gf = g2; }
            float d5 = pel_seg_grad(plate, vec2(136.0, 263.0), vec2(252.0, 229.0), g3);
            if (d5 < df) { df = d5; gf = g3; }
            float d6 = pel_seg_grad(plate, vec2(252.0, 229.0), vec2(400.0, 226.0), g2);
            if (d6 < df) { df = d6; gf = g2; }
            float d7 = pel_seg_grad(plate, vec2(200.0, 250.0), vec2(200.0, 308.0), g3);
            if (d7 < df) { df = d7; gf = g3; }
            float d8 = pel_seg_grad(plate, vec2(235.0, 230.0), vec2(235.0, 305.0), g2);
            if (d8 < df) { df = d8; gf = g2; }
            float d9 = pel_seg_grad(plate, vec2(98.6, 270.0), vec2(98.6, 307.0), g3);
            if (d9 < df) { df = d9; gf = g3; }
            float d10 = pel_seg_grad(plate, vec2(281.0, 207.0), vec2(281.0, 226.0), g2);
            if (d10 < df) { df = d10; gf = g2; }
            float d11 = pel_seg_grad(plate, vec2(325.0, 205.0), vec2(325.0, 226.0), g3);
            if (d11 < df) { df = d11; gf = g3; }
            pel_add_seam(df, gf, 0.72, 0.84, aa, out_seam, out_lip, out_wear_boost, out_grad);
        }

        // Wing hinge dark recess & 3 angled brushed violet-steel louver ribs (build.py:135-143)
        if (plate.x > 100.0 && plate.x < 136.0 && plate.y > 262.0 && plate.y < 306.0)
        {
            float dh = pel_rbox_grad(plate - vec2(117.5, 284.0), vec2(12.5, 17.0), 2.5, g);
            pel_add_inset(dh, g, 0.67, 0.57, 0.88, aa, out_seam, out_lip, out_wear_boost, out_grad);
            float h_in = 1.0 - smoothstep(-aa, aa, dh);
            out_recess = max(out_recess, h_in * 0.85);
            out_wear_boost = max(out_wear_boost, 0.55);
            // 3 louver ribs at y = 272, 283, 293
            float ry = 272.0 + clamp(round((plate.y - 272.0) / 10.5), 0.0, 2.0) * 10.5;
            float dr = pel_rbox_grad(plate - vec2(115.5, ry + 1.5), vec2(7.5, 2.6), 0.8, g);
            float rib = (1.0 - smoothstep(-aa * 0.5, aa * 0.5, dr)) * h_in;
            pel_add_inset(dr, g, 0.56, 0.42, 0.82 * h_in, aa, out_seam, out_lip, out_wear_boost, out_grad);
            out_metal_insert = max(out_metal_insert, rib);
            out_recess *= (1.0 - rib * 0.90);
        }

        // Forward chin 3 dark vent slots at x = 71.5, 80.5, 89.5, y = 321..328 (build.py:148)
        if (plate.x > 66.0 && plate.x < 95.0 && plate.y > 317.0 && plate.y < 332.0)
        {
            float vx = 71.5 + clamp(round((plate.x - 71.5) / 9.0), 0.0, 2.0) * 9.0;
            float dv = pel_rbox_grad(plate - vec2(vx, 324.5), vec2(1.64, 3.5), 1.4, g);
            pel_add_inset(dv, g, 0.62, 0.49, 0.88, aa, out_seam, out_lip, out_wear_boost, out_grad);
            out_recess = max(out_recess, 1.0 - smoothstep(-aa * 0.4, aa * 0.5, dv));
        }

        // Mid-flank twin vertical vents at x = 183..190, 215..222, y = 283..300 (build.py:149)
        if (plate.x > 179.0 && plate.x < 226.0 && plate.y > 279.0 && plate.y < 304.0)
        {
            float vx = plate.x < 202.5 ? 186.5 : 218.5;
            float dv = pel_rbox_grad(plate - vec2(vx, 291.5), vec2(3.5, 8.5), 1.0, g);
            pel_add_inset(dv, g, 0.62, 0.49, 0.88, aa, out_seam, out_lip, out_wear_boost, out_grad);
            out_recess = max(out_recess, 1.0 - smoothstep(-aa * 0.4, aa * 0.5, dv));
        }

        // Flank countersunk rivets along y = 236 (x = 302, 339, 376, 399) & forward (build.py:144-146)
        if (plate.y > 232.0 && plate.y < 240.0 && plate.x > 297.0 && plate.x < 404.0)
        {
            float rx = plate.x < 387.5
                ? (302.0 + clamp(round((plate.x - 302.0) / 37.0), 0.0, 2.0) * 37.0)
                : 399.0;
            pel_add_rivet(plate - vec2(rx, 236.0), 0.80, aa, out_rivet_pit, out_rivet_head, out_grad);
        }
        if (plate.x > 262.0 && plate.x < 297.0 && plate.y > 209.0 && plate.y < 219.0)
        {
            pel_add_rivet(plate - vec2(267.0, 215.0), 0.78, aa, out_rivet_pit, out_rivet_head, out_grad);
            pel_add_rivet(plate - vec2(287.0, 213.0), 0.78, aa, out_rivet_pit, out_rivet_head, out_grad);
            pel_add_rivet(plate - vec2(292.0, 213.0), 0.78, aa, out_rivet_pit, out_rivet_head, out_grad);
        }
    }

    // 5. Cockpit canopy frame & rubber gasket seal (plate.x > 410, plate.y < 174) (build.py:125-132)
    if (plate.x > 412.0 && plate.y < 172.0)
    {
        // Canopy metal trim surround around the dark glass apertures
        out_panel_tint = 0.14;
        out_wear_boost = max(out_wear_boost, 0.35);
    }
}

// =========================================================================
// ANALYTICAL TROOP BAY ARCHITECTURE (r6/build.py:290-341 + r6/bay.py:1-93)
// Reconstructs crisp brushed alloy panels, kick plates, roll-cage ribs &
// clamp stops, forward bulkhead door, medkit red-cross, overhead service
// racks, hazard threshold stripes, floor latches, and wall rivets with
// real tangent-space normal gradients.
// =========================================================================
void pel_bay_atlas_eval(
    int profile, vec2 plate, float fw_px, float stock_luma, float brushed, float meso,
    float abrasion, float chalk, float grain,
    inout vec3 albedo, inout vec3 F, inout float rough, inout float coatAmount,
    inout vec2 ngrad)
{
    float aa = max(0.30, 0.65 * fw_px);
    float seam = 0.0, lip = 0.0, wear = 0.0, rpit = 0.0, rhead = 0.0;
    vec2 g;
    float x = plate.x;
    float y = plate.y;

    // Calibrated R6 linear interior palette (pow(srgb, 2.2) from build.py + bay.py)
    vec3 col_dark   = vec3(0.0055, 0.0065, 0.0085); // recessed housings / wells
    vec3 col_tool   = vec3(0.0185, 0.0225, 0.0230); // brushed tool steel
    vec3 col_alloy  = vec3(0.048,  0.052,  0.050);  // machined bare alloy
    vec3 col_panel  = vec3(0.024,  0.029,  0.035);  // cool satin cabin steel-blue
    float brush_mod = 1.0 + 0.094 * brushed + 0.048 * meso;

    // Preserve macro AO & structural shading from stock texture while removing 2001 DXT1 blur
    float macro_ao = clamp(0.55 + 2.4 * stock_luma, 0.42, 1.30);
    albedo = mix(albedo, col_panel * macro_ao * brush_mod, 0.72);
    albedo *= 1.0 + 0.095 * abrasion + 0.105 * chalk + 0.055 * grain;
    F = vec3(0.068, 0.072, 0.078);
    rough = 0.475 + 0.048 * abrasion + 0.036 * grain;
    coatAmount = 0.045;

    // 1. Hazard threshold stripes & exit ramp plate (x in 6..114, y in 442..512)
    // Present on PELICAN_PROFILE_BAY_FLOOR tri[32..35] (the exit ramp!) and bay sill
    if (x > 5.0 && x < 115.0 && y > 440.0)
    {
        // Brushed steel ramp plate (y in 442..493) with anti-slip micro-tread ribs
        float ramp_plate = 1.0 - smoothstep(491.5, 493.5 + aa, y);
        if (ramp_plate > 0.001)
        {
            float d_rp = pel_rbox_grad(plate - vec2(60.0, 468.0), vec2(51.0, 24.0), 1.5, g);
            pel_add_inset(d_rp, g, 1.0, 1.2, 0.85, aa, seam, lip, wear, ngrad);
            // Subtle anti-slip transverse grip ribs on ramp deck
            float rib_aa = 1.0 - smoothstep(0.25, 0.85, fw_px * 0.45);
            float rib_ph = y * 1.57; // every 4 atlas px
            float rib_s = sin(rib_ph) * rib_aa;
            vec3 ramp_col = vec3(0.028, 0.032, 0.036) * brush_mod * (1.0 + 0.16 * abrasion + 0.10 * chalk + 0.08 * rib_s);
            albedo = mix(albedo, ramp_col, ramp_plate);
            F = mix(F, vec3(0.085, 0.089, 0.094), ramp_plate);
            rough = mix(rough, 0.48 + 0.08 * abrasion - 0.04 * rib_s, ramp_plate);
            ngrad.y -= cos(rib_ph) * 0.10 * rib_aa * ramp_plate;
        }
        // Crisp yellow & black safety hazard stripes (x in 9..111, y in 493..512) (build.py:333-337)
        float stripe_zone = smoothstep(492.0 - aa, 493.5 + aa, y)
                          * smoothstep(7.5 - aa, 9.5 + aa, x)
                          * (1.0 - smoothstep(110.5 - aa, 112.5 + aa, x));
        if (stripe_zone > 0.001)
        {
            // Horizontal transition seam between steel ramp plate and hazard strip
            pel_add_seam(abs(y - 493.2), vec2(0.0, y >= 493.2 ? 1.0 : -1.0), 0.80, 0.85, aa, seam, lip, wear, ngrad);
            // 13 yellow bars: x in [11 + 8*j, 14 + 8*j], j = 0..12
            float cell = x - 11.0;
            float local_x = cell - floor(cell * 0.125) * 8.0; // [0..8)
            float yellow_bar = smoothstep(-aa * 0.5, aa * 0.5, local_x)
                             * (1.0 - smoothstep(3.4 - aa * 0.5, 3.4 + aa * 0.5, local_x));
            float scuff = smoothstep(0.15, 0.72, abrasion + 0.35 * chalk);
            vec3 haz_blk = vec3(0.0085, 0.0080, 0.0070) * (1.0 + 0.18 * abrasion);
            vec3 haz_yel = vec3(0.356, 0.202, 0.015) * (1.0 - 0.18 * scuff + 0.06 * chalk);
            vec3 haz_col = mix(haz_blk, haz_yel, yellow_bar);
            albedo = mix(albedo, haz_col, stripe_zone);
            F = mix(F, vec3(0.032), stripe_zone);
            rough = mix(rough, mix(0.68, 0.59, yellow_bar) + 0.05 * abrasion, stripe_zone);
            coatAmount *= (1.0 - stripe_zone);
        }
    }

    // 2. Side wall riveted panels above each bench seat (x in 15..94, y in 282..346) (build.py:299,304)
    if (x > 14.0 && x < 96.0 && y > 280.0 && y < 348.0)
    {
        float dp = pel_rbox_grad(plate - vec2(54.0, 314.0), vec2(37.0, 30.0), 1.0, g);
        pel_add_inset(dp, g, 0.85, 0.90, 0.82, aa, seam, lip, wear, ngrad);
        // 4 crisp countersunk corner rivets at (29,295), (80,295), (29,335), (80,335)
        float rx = x < 54.5 ? 29.0 : 80.0;
        float ry = y < 315.0 ? 295.0 : 335.0;
        pel_add_rivet(plate - vec2(rx, ry), 2.10, aa, rpit, rhead, ngrad);
    }

    // 3. Recessed light wells & kick plates beneath every folding seat (bay.py:17-21)
    if (profile == PELICAN_PROFILE_BAY && x > 18.0 && x < 91.0 &&
        ((y > 249.0 && y < 280.0) || (y > 399.0 && y < 430.0)))
    {
        float y0 = y < 330.0 ? 252.0 : 402.0;
        float dw = pel_rbox_grad(plate - vec2(54.5, y0 + 11.5), vec2(32.5, 11.5), 2.0, g);
        float well_in = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dw);
        pel_add_inset(dw, g, 0.69, 0.74, 0.88, aa, seam, lip, wear, ngrad);
        albedo = mix(albedo, col_dark * (1.0 + 0.12 * grain), well_in);
        F = mix(F, vec3(0.026), well_in);
        rough = mix(rough, 0.72, well_in);
        coatAmount *= (1.0 - well_in);
        // Twin horizontal brushed tool-steel kick bars (y0+5..8 and y0+13..16)
        float by_c = y < (y0 + 10.5) ? (y0 + 6.5) : (y0 + 14.5);
        float db = pel_rbox_grad(plate - vec2(54.5, by_c), vec2(24.5, 1.6), 1.0, g);
        float bar_in = (1.0 - smoothstep(-aa * 0.4, aa * 0.5, db)) * well_in;
        pel_add_inset(db, g, 0.55, 0.45, 0.75 * well_in, aa, seam, lip, wear, ngrad);
        albedo = mix(albedo, col_tool * brush_mod, bar_in);
        F = mix(F, vec3(0.104), bar_in);
        rough = mix(rough, 0.42 + 0.04 * abrasion, bar_in);
    }

    // 4. Overhead trunking / angled roll-cage ribs & 9 machined clamp stops (bay.py:23-32)
    if (profile == PELICAN_PROFILE_BAY && x > 110.0 && x < 242.0 && y > 1.0 && y < 345.0)
    {
        float rx_c = 128.5 + 0.277 * y;
        float dr = abs(x - rx_c) - 10.5;
        vec2 gr = vec2(x >= rx_c ? 1.0 : -1.0, 0.0);
        if (abs(dr) < 4.0)
            pel_add_inset(dr, gr, 0.95, 1.15, 0.85, aa, seam, lip, wear, ngrad);
        float rib_in = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dr);
        if (rib_in > 0.001)
        {
            albedo = mix(albedo, vec3(0.017, 0.022, 0.019) * brush_mod, rib_in * 0.75);
            F = mix(F, vec3(0.055), rib_in);
            rough = mix(rough, 0.54 + 0.04 * abrasion, rib_in);
            // 9 horizontal machined clamp stops at y = 9 + 37*i
            float iy = clamp(round((y - 9.0) / 37.0), 0.0, 8.0);
            float sy = 9.0 + iy * 37.0;
            float sx = 118.0 + 0.277 * sy;
            float ds = pel_seg_grad(plate, vec2(sx - 1.0, sy + 6.0), vec2(sx + 21.0, sy), g);
            float stop_m = (1.0 - smoothstep(1.2, 1.8 + aa, ds)) * rib_in;
            albedo = mix(albedo, col_tool * brush_mod * 1.25, stop_m);
            F = mix(F, vec3(0.152), stop_m);
            rough = mix(rough, 0.398, stop_m);
            ngrad -= g * (stop_m * 0.22);
        }
    }

    // 5. Three dark rectangular vent slots at x = 26, 61, 96, y = 88..123 (build.py:324-327)
    if (profile == PELICAN_PROFILE_BAY && x > 22.0 && x < 118.0 && y > 84.0 && y < 127.0)
    {
        float vx = 35.0 + clamp(round((x - 35.0) / 35.0), 0.0, 2.0) * 35.0;
        float dv = pel_rbox_grad(plate - vec2(vx, 105.5), vec2(9.0, 17.5), 0.6, g);
        float vin = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dv);
        pel_add_inset(dv, g, 0.98, 0.87, 0.90, aa, seam, lip, wear, ngrad);
        albedo = mix(albedo, vec3(0.002, 0.003, 0.004), vin);
        F = mix(F, vec3(0.022), vin);
        rough = mix(rough, 0.68, vin);
    }

    // 6. Medkit off-white casing & razor-sharp red cross (x in 160..252, y in 2..62) (build.py:328-332)
    if (profile == PELICAN_PROFILE_BAY && x > 156.0 && x < 256.0 && y < 66.0)
    {
        float dc = pel_rbox_grad(plate - vec2(206.0, 32.0), vec2(46.0, 30.0), 1.5, g);
        float c_in = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dc);
        pel_add_inset(dc, g, 1.65, 1.45, 0.90, aa, seam, lip, wear, ngrad);
        if (c_in > 0.001)
        {
            vec3 case_col = vec3(0.365, 0.352, 0.300) * (1.0 + 0.025 * meso + 0.04 * grain);
            float d_h = pel_rbox(plate - vec2(205.5, 39.5), vec2(17.5, 5.5), 0.2);
            float d_v = pel_rbox(plate - vec2(205.5, 39.0), vec2(5.5, 18.0), 0.2);
            float cross_m = 1.0 - smoothstep(-aa * 0.4, aa * 0.4, min(d_h, d_v));
            vec3 red_col = vec3(0.225, 0.0035, 0.0035) * (1.0 + 0.03 * grain);
            albedo = mix(albedo, mix(case_col, red_col, cross_m), c_in);
            F = mix(F, mix(vec3(0.044), vec3(0.031), cross_m), c_in);
            rough = mix(rough, mix(0.49, 0.58, cross_m) + 0.045 * grain, c_in);
            coatAmount = mix(coatAmount, mix(0.12, 0.03, cross_m), c_in);
        }
    }

    // 7. Forward bulkhead access door, inset panel, catches & adjacent wall panels (build.py:316-323, bay.py:46-54)
    if (profile == PELICAN_PROFILE_BAY && x > 352.0 && y > 334.0)
    {
        // Two adjacent bulkhead wall panels (358..453, 347..398 & 406..457)
        if (x < 458.0 && y > 343.0 && y < 462.0)
        {
            float py_c = y < 402.0 ? 372.5 : 431.5;
            float dp = pel_rbox_grad(plate - vec2(405.5, py_c), vec2(47.5, 25.5), 2.3, g);
            pel_add_inset(dp, g, 0.72, 0.83, 0.84, aa, seam, lip, wear, ngrad);
        }
        // Main bulkhead access door (463..512, 338..485)
        if (x > 459.0 && y < 489.0)
        {
            float dh = pel_rbox_grad(plate - vec2(487.5, 411.5), vec2(24.5, 73.5), 1.5, g);
            float h_in = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dh);
            pel_add_inset(dh, g, 1.16, 1.75, 0.90, aa, seam, lip, wear, ngrad);
            if (h_in > 0.001)
            {
                albedo = mix(albedo, vec3(0.017, 0.022, 0.029) * brush_mod, h_in * 0.70);
                // Horizontal mid-door seam y = 419 & upper seam y = 343
                float ds1 = abs(y - 419.0);
                pel_add_seam(ds1, vec2(0.0, y >= 419.0 ? 1.0 : -1.0), 1.10, 0.88, aa, seam, lip, wear, ngrad);
                // Lower raised inset door plate (471..511, 425..475)
                if (x > 468.0 && y > 422.0 && y < 478.0)
                {
                    float di = pel_rbox_grad(plate - vec2(491.0, 450.0), vec2(20.0, 25.0), 1.2, g);
                    pel_add_inset(di, g, 0.85, 0.95, 0.85, aa, seam, lip, wear, ngrad);
                    float i_in = 1.0 - smoothstep(-aa, aa, di);
                    albedo = mix(albedo, vec3(0.022, 0.027, 0.034) * brush_mod, i_in * 0.75);
                    F = mix(F, vec3(0.078), i_in);
                    rough = mix(rough, 0.438 + 0.04 * abrasion, i_in);
                }
            }
            // Twin machined alloy door catches at (468.5, 353.5) and (468.5, 406.5) + rivets
            if (x > 462.0 && x < 475.0)
            {
                float cy = y < 380.0 ? 353.5 : 406.5;
                float dc = pel_rbox_grad(plate - vec2(468.5, cy), vec2(3.5, 1.6), 0.65, g);
                float c_m = 1.0 - smoothstep(-aa * 0.4, aa * 0.5, dc);
                albedo = mix(albedo, col_alloy * brush_mod, c_m);
                F = mix(F, vec3(0.145), c_m);
                rough = mix(rough, 0.386, c_m);
                pel_add_rivet(plate - vec2(471.0, y < 380.0 ? 348.0 : 414.0), 1.12, aa, rpit, rhead, ngrad);
            }
        }
    }

    // 8. Overhead ceiling service racks (369..493, 154..332) (bay.py:61-74)
    if (profile == PELICAN_PROFILE_BAY && x > 365.0 && x < 497.0 && y > 150.0 && y < 336.0)
    {
        float drk = pel_rbox_grad(plate - vec2(431.0, 243.0), vec2(62.0, 89.0), 4.0, g);
        float rk_in = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, drk);
        pel_add_inset(drk, g, 1.24, 1.26, 0.92, aa, seam, lip, wear, ngrad);
        if (rk_in > 0.001)
        {
            // Deep recessed dark rack well preserving subtle hardware contrast
            albedo = mix(albedo, col_dark * (0.7 + 1.8 * stock_luma), rk_in * 0.85);
            F = mix(F, vec3(0.041), rk_in);
            rough = mix(rough, 0.67, rk_in);

            // Twin vertical tubular alloy rails (x = 375..380 & 482..487, y = 162..319)
            float rail_x = x < 431.0 ? 377.5 : 484.5;
            float drl = pel_rbox_grad(plate - vec2(rail_x, 240.5), vec2(2.5, 78.5), 1.8, g);
            float rail_m = (1.0 - smoothstep(-aa * 0.4, aa * 0.5, drl)) * rk_in;
            if (rail_m > 0.001)
            {
                albedo = mix(albedo, col_alloy * brush_mod, rail_m);
                F = mix(F, vec3(0.155), rail_m);
                rough = mix(rough, 0.38, rail_m);
                ngrad.x -= ((x - rail_x) / 2.5) * 0.28 * rail_m;
            }

            // Horizontal louvered grille slats (y = 172,181,190,208 and 283,292,301,310)
            if (x > 387.0 && x < 475.0 && ((y > 169.0 && y < 215.0) || (y > 280.0 && y < 318.0)))
            {
                float y_base = y < 248.0 ? 174.5 : 285.5;
                float sy = y_base + clamp(round((y - y_base) / 9.0), 0.0, 3.0) * 9.0;
                if (y < 248.0 && sy > 195.0) sy = 210.5;
                float dsl = pel_rbox_grad(plate - vec2(431.0, sy), vec2(42.0, 2.5), 1.0, g);
                float slat_m = 1.0 - smoothstep(-aa * 0.4, aa * 0.5, dsl);
                if (slat_m > 0.001)
                {
                    float top_hi = 1.0 - smoothstep(0.0, 1.3 + aa, abs(y - (sy - 1.8)));
                    albedo = mix(albedo, mix(col_tool, col_alloy, top_hi) * brush_mod, slat_m);
                    F = mix(F, mix(vec3(0.112), vec3(0.164), top_hi), slat_m);
                    rough = mix(rough, mix(0.46, 0.33, top_hi), slat_m);
                    ngrad -= g * (slat_m * 0.20);
                }
            }

            // Twin concentric machined round ports at (407, 248) & (456, 248) (bay.py:70-74)
            if (y > 224.0 && y < 272.0 && x > 383.0 && x < 480.0)
            {
                vec2 pc = plate - vec2(x < 431.5 ? 407.0 : 456.0, 248.0);
                float pr = length(pc);
                if (pr < 23.0)
                {
                    vec2 pg = pr > 1.0e-4 ? (pc / pr) : vec2(1.0, 0.0);
                    float outer_r = 1.0 - smoothstep(21.5 - aa, 22.5 + aa, pr);
                    float bright_r = 1.0 - smoothstep(18.5 - aa, 19.5 + aa, pr);
                    float well_r = 1.0 - smoothstep(15.5 - aa, 16.5 + aa, pr);
                    float hub_r = 1.0 - smoothstep(10.5 - aa, 11.5 + aa, pr);
                    float bore_r = 1.0 - smoothstep(7.5 - aa, 8.5 + aa, pr);
                    vec3 pcol = col_tool;
                    vec3 pf0 = vec3(0.102);
                    pcol = mix(pcol, col_alloy, bright_r);
                    pf0 = mix(pf0, vec3(0.204), bright_r);
                    pcol = mix(pcol, col_dark, well_r);
                    pf0 = mix(pf0, vec3(0.034), well_r);
                    pcol = mix(pcol, vec3(0.008, 0.009, 0.007), hub_r);
                    pcol = mix(pcol, vec3(0.003, 0.003, 0.004), bore_r);
                    albedo = mix(albedo, pcol * brush_mod, outer_r);
                    F = mix(F, pf0, outer_r);
                    rough = mix(rough, mix(0.42, 0.34, bright_r * (1.0 - well_r)), outer_r);
                    float rim_n = exp(-pow((pr - 19.0) / max(0.8, aa), 2.0)) - exp(-pow((pr - 16.0) / max(0.8, aa), 2.0));
                    ngrad += pg * (rim_n * 0.32);
                }
            }
        }
    }

    // Apply accumulated bay seams, metallic bevel lips, and countersunk rivets
    if (lip > 0.001)
    {
        albedo = mix(albedo, col_alloy * 0.92, lip * 0.48);
        F = mix(F, vec3(0.125, 0.130, 0.135), lip * 0.55);
        rough = mix(rough, 0.36, lip * 0.50);
    }
    if (seam > 0.001)
    {
        albedo *= 1.0 - 0.68 * seam;
        F *= 1.0 - 0.55 * seam;
        rough = mix(rough, 0.70, seam * 0.85);
        coatAmount *= 1.0 - seam;
    }
    if (rpit > 0.001)
    {
        albedo = mix(albedo, col_dark, rpit * 0.80);
        rough = mix(rough, 0.72, rpit * 0.75);
    }
    if (rhead > 0.001)
    {
        albedo = mix(albedo, col_alloy, rhead * 0.70);
        F = mix(F, vec3(0.140, 0.145, 0.148), rhead * 0.75);
        rough = mix(rough, 0.37, rhead * 0.75);
    }
}

// =========================================================================
// MAIN UNIFIED PELICAN R6 PBR EVALUATOR
// =========================================================================
void pelican_pbr_eval(
    int profile,
    bool has_local_pos,
    vec3 local_pos,
    vec3 local_n,
    mat3 local_to_world,
    vec3 world_n,
    vec3 tangent_w,
    vec3 bitangent_w,
    vec2 uv,
    vec2 fw_uv,
    float px,
    vec3 base_lin,
    vec3 multi_mask,
    float ao_in,
    vec3 in_emission,
    int quality,
    out vec3 out_diffuse,
    out vec3 out_emission,
    out vec3 out_normal,
    out float out_roughness,
    out vec3 out_f0,
    out vec3 out_f90)
{
    vec3 n = normalize(world_n);
    vec3 T = tangent_w;
    vec3 B = bitangent_w;
    if (dot(T, T) < 0.25 || dot(B, B) < 0.25)
    {
        mat3 tb = pel_basis(n);
        T = tb[0];
        B = tb[1];
    }
    else
    {
        T = normalize(T - n * dot(T, n));
        B = normalize(B - n * dot(B, n));
    }

    vec2 fuv = fract(uv);
    vec2 plate = fuv * 512.0;
    vec2 fw_at = fw_uv * 512.0;
    float fw_px = max(fw_at.x, fw_at.y);

    // Aircraft-locked 3D coordinates: exact local_pos in RT, UV-locked proxy in raster
    // so grain, streaks, and paint chips NEVER swim while the Pelican is flying!
    vec3 p = has_local_pos ? local_pos : vec3(fuv * 10.0, dot(n, vec3(0.31, 0.53, 0.79)) * 0.45);
    vec3 an = has_local_pos ? normalize(local_n) : n;

    float aa_grain   = pel_aa(1590.0, px);
    float aa_fine    = pel_aa(282.0,  px);
    float aa_patches = pel_aa(143.0,  px);
    float aa_cloud   = pel_aa(38.0,   px);

    float grain   = aa_grain   > 0.005 ? pel_noise(p * 1590.0) * aa_grain   : 0.0;
    float patches = aa_patches > 0.005 ? pel_noise(p * 143.0)  * aa_patches : 0.0;
    float cloud   = aa_cloud   > 0.005 ? pel_noise(p * 38.0)   * aa_cloud   : 0.0;

    float ao = clamp(ao_in, 0.55, 1.0);
    vec3 albedo = max(base_lin, vec3(0.0));
    vec3 F = vec3(0.036);
    vec3 F90 = vec3(0.68);
    float rough = 0.52;
    float coatAmount = 0.0;
    vec3 emission = max(in_emission, vec3(0.0));

    // =========================================================================
    // PROFILE 6: COCKPIT CANOPY GLASS (r6/finish.glsl id == 9)
    // =========================================================================
    if (profile == PELICAN_PROFILE_GLASS)
    {
        if (has_local_pos && quality > 0)
        {
            vec3 local = local_pos - vec3(4.38, 0.0, 1.27);
            vec3 bow_l = local - dot(local, an) * an;
            vec3 bow_w = local_to_world * bow_l;
            vec3 gn_pert = bow_w * 0.138 + 0.004 * pel_cloud3(9.0 * p).yzw * pel_aa(9.0, px);
            n = normalize(n + gn_pert - n * dot(gn_pert, n));
        }
        out_diffuse = vec3(0.006, 0.014, 0.021);
        out_emission = vec3(0.0);
        out_normal = n;
        out_roughness = 0.065;
        out_f0 = vec3(0.052, 0.056, 0.062);
        out_f90 = vec3(1.0);
        return;
    }

    // =========================================================================
    // PROFILE 4: HULL DECALS — MARINES & E419 STENCILS (r6/coating.glsl + finish.glsl id == 6)
    // =========================================================================
    if (profile == PELICAN_PROFILE_DECALS)
    {
        // Stock 196.png: E419 serial at u in [0.345..0.517], MARINES at u in [0.530..0.701]
        bool is_serial = (fuv.x < 0.525);
        float dry = pel_noise(p * vec3(778.0, 456.0, 643.0)) * pel_aa(620.0, px);
        float flake = pel_noise(p * vec3(74.0, 199.0, 267.0)) * pel_aa(180.0, px);
        float loss = 0.55 * patches + 0.43 * dry + 0.38 * grain + 0.59 * cloud + 0.52 * flake;
        vec3 stencil_col = is_serial ? vec3(0.537, 0.525, 0.463) : vec3(0.160, 0.171, 0.164);
        float stock_lum = clamp(dot(albedo, vec3(0.30, 0.59, 0.11)) * 3.2, 0.25, 1.15);
        albedo = mix(albedo, stencil_col * clamp(stock_lum, 0.55, 1.05), 0.78)
               * clamp(0.87 + 0.19 * cloud + 0.128 * dry - 0.186 * loss, 0.45, 1.25);
        out_diffuse = max(albedo * ao, vec3(0.0));
        out_emission = vec3(0.0);
        out_normal = n;
        out_roughness = clamp(0.695 + 0.063 * dry, 0.52, 0.88);
        out_f0 = vec3(0.026);
        out_f90 = vec3(0.36);
        return;
    }

    // =========================================================================
    // PROFILE 5: COCKPIT CONSOLE / LOD1-2 CANOPY GLAZING & FRAME
    // =========================================================================
    if (profile == PELICAN_PROFILE_COCKPIT)
    {
        // On LOD1/LOD2, `cockpit` maps to 192/193 canopy glass (high multi_mask.r) + olive frame
        float glass_m = smoothstep(0.42, 0.68, multi_mask.r) * (plate.x > 405.0 && plate.y < 180.0 ? 1.0 : 0.0);
        float abrasion = pel_noise(p * vec3(21.0, 203.0, 180.0)) * pel_aa(130.0, px);
        float chalk = pel_noise(p * vec3(12.0, 36.0, 27.0)) * pel_aa(28.0, px);
        vec3 frame_col = mix(albedo, vec3(0.048, 0.060, 0.042), 0.55) * (1.0 + 0.08 * abrasion + 0.06 * chalk);
        vec3 glass_col = vec3(0.006, 0.014, 0.021);
        out_diffuse = max(mix(frame_col, glass_col, glass_m) * ao, vec3(0.0));
        out_emission = vec3(0.0);
        out_normal = n;
        out_roughness = mix(clamp(0.44 + 0.05 * abrasion, 0.24, 0.78), 0.085, glass_m);
        out_f0 = mix(vec3(0.042, 0.044, 0.042), vec3(0.052, 0.056, 0.062), glass_m);
        out_f90 = mix(vec3(0.64), vec3(1.0), glass_m);
        return;
    }

    // =========================================================================
    // PROFILE 0: EXTERIOR HULL, WINGS, ENGINE PODS, AFT EXHAUSTS, LAMPS (id == 0)
    // =========================================================================
    if (profile == PELICAN_PROFILE_HULL)
    {
        vec4 cloudLayer = pel_cloud3(p * 7.5);
        vec4 fine = aa_fine > 0.005 ? pel_cloud3(p * 282.0) * aa_fine : vec4(0.0);
        float tide = pel_noise(p * vec3(12.0, 12.0, 4.0)) * pel_aa(10.0, px);

        float top = smoothstep(0.17, 0.87, an.z);
        float wing = has_local_pos
            ? ((abs(local_pos.y) > 1.95 && local_pos.x > 0.35) ? 1.0 : 0.0)
            : ((plate.x < 148.0 && plate.y > 350.0 && plate.y < 482.0) ? 1.0 : 0.0);
        float belly = has_local_pos
            ? ((1.0 - smoothstep(1.18, 1.67, local_pos.z)) * (1.0 - top))
            : (((plate.y > 65.0 && plate.y < 183.0 && plate.x < 420.0) ? 1.0 : 0.0) * (1.0 - top));

        // Analytical atlas panel seams, bevel lips, countersunk rivets, recesses & hardware inserts
        float a_seam = 0.0, a_lip = 0.0, a_rpit = 0.0, a_rhead = 0.0, a_wear = 0.0;
        float a_recess = 0.0, a_metal = 0.0, a_ptint = 0.0;
        vec2 a_grad = vec2(0.0);
        if (quality >= 1)
        {
            pel_hull_atlas_features(plate, fw_px, a_seam, a_lip, a_rpit, a_rhead, a_wear,
                a_recess, a_metal, a_ptint, a_grad);
        }

        // Material separation: do NOT use stock 193.png multi_mask.r on dorsal/wing surfaces
        // (Bungie painted R = 0.35..0.50 across the entire upper hull for Xbox cubemap sheen).
        // Separate painted skin from dark recesses & analytical metallic hardware inserts instead.
        float stock_luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
        float dark_recess = max(a_recess, 1.0 - smoothstep(0.006, 0.022, stock_luma));
        float metal_trim = a_metal;
        // Only treat stock multi_mask.r as bright metallic hardware on non-dorsal hardware inserts
        if (plate.y > 185.0 && plate.y < 345.0 && plate.x > 100.0 && plate.x < 145.0)
            metal_trim = max(metal_trim, smoothstep(0.50, 0.75, multi_mask.r));
        float is_lamp = (plate.y > 455.0 && plate.x < 109.0) ? smoothstep(0.05, 0.18, multi_mask.g) : 0.0;
        float painted = (1.0 - dark_recess) * (1.0 - metal_trim) * (1.0 - is_lamp);

        // Domain-warped aircraft-space weathering & aerodynamic streaks (r6/materiel.glsl)
        vec3 wc = p + pel_cloud3(p * 3.3).yzw * (0.014 * pel_aa(3.3, px));
        float chalkPatch = pel_noise(wc * vec3(4.0, 7.2, 5.0));
        float wash = pel_noise(wc * vec3(37.0, 42.0, 7.0)) * pel_aa(35.0, px);
        float air  = pel_noise(wc * vec3(5.0, 90.0, 99.0)) * pel_aa(85.0, px);
        float drag = pel_noise(p * vec3(14.0, 253.0, 184.0)) * pel_aa(210.0, px);

        float bloom  = smoothstep(-0.26, 0.37, 1.1 * chalkPatch + 0.58 * tide + 0.28 * cloud + 0.24 * wash);
        float bleach = smoothstep(-0.42, 0.61, 0.24 * top + 0.58 * chalkPatch + 0.46 * tide + 0.31 * cloud + 0.27 * air);

        // Sun-bleached dorsal sage, olive flanks, grime-loaded belly (exact r6/materiel.glsl:29-33)
        vec3 dry = mix(vec3(0.044, 0.057, 0.039), vec3(0.111, 0.132, 0.097), bloom);
        vec3 sun = mix(vec3(0.086, 0.107, 0.099), vec3(0.195, 0.213, 0.178), bleach);
        dry = mix(dry, sun, top * (0.91 - 0.16 * wing));
        dry *= (1.0 - 0.38 * belly) * (1.0 + a_ptint);
        float streak = mix(wash, air, top);

        // Crisp procedural R6 olive skin base (eliminating blurry 2001 DXT1 blotches while
        // preserving subtle stock structural AO modulation)
        float stock_struct = clamp(0.76 + 1.15 * stock_luma, 0.55, 1.18);
        vec3 r6_olive_base = mix(vec3(0.032, 0.041, 0.028), vec3(0.068, 0.080, 0.064), top) * stock_struct;
        vec3 metal_col = vec3(0.022, 0.021, 0.032) * (1.0 + 0.18 * cloud + 0.14 * drag);
        vec3 recess_col = vec3(0.006, 0.008, 0.009) * (1.0 + 0.12 * grain);

        // Baseline response for hardware inserts & dark polymer recesses
        albedo = mix(mix(albedo, r6_olive_base, 0.78), metal_col, metal_trim);
        albedo = mix(albedo, recess_col, dark_recess);
        albedo *= 1.0 + 0.11 * cloudLayer.x + 0.06 * grain + 0.055 * patches;
        F = vec3(0.036 + 0.116 * metal_trim) * vec3(0.96, 0.99, 1.05);
        rough = mix(0.49, 0.342, metal_trim) + 0.036 * grain + 0.045 * cloudLayer.x;
        rough = mix(rough, 0.68, dark_recess);
        F = mix(F, vec3(0.026), dark_recess);
        coatAmount = mix(0.12, 0.02, dark_recess);

        // Blend R6 calibrated sun-bleached dorsal sage & weathered olive onto painted panels
        albedo = mix(albedo, dry, painted * (0.64 + 0.24 * top));
        albedo *= 1.0 + painted * (0.102 * cloud + 0.084 * grain + 0.115 * tide + 0.091 * streak + 0.036 * drag);
        F = mix(F, vec3(0.037, 0.038, 0.036), painted);
        coatAmount = mix(coatAmount, 0.069 + 0.061 * wing - 0.043 * bleach, painted);
        rough = mix(rough, 0.435 + 0.139 * bleach + 0.042 * cloud + 0.078 * streak + 0.10 * belly - 0.039 * wing, painted);

        // Apply crisp analytical panel lips, recessed seams, and countersunk rivets
        if (a_lip > 0.001)
        {
            albedo = mix(albedo, vec3(0.065, 0.074, 0.064) * (1.0 + 0.45 * top), a_lip * 0.48);
            F = mix(F, vec3(0.118, 0.122, 0.118), a_lip * 0.52);
            rough = mix(rough, 0.37, a_lip * 0.50);
        }
        if (a_seam > 0.001)
        {
            // Test only the painted-in shadow of underside grooves. Keep the actual groove and dirt.
            float shadow = a_seam;
            if (plate.x < 355.0 && plate.y >= 64.0 && plate.y <= 184.0)
            {
                float underside = has_local_pos ? smoothstep(0.20, 0.75, -an.z) : 1.0;
                shadow *= 1.0 - 0.40 * underside * (1.0 - smoothstep(4.0, 7.5, fw_px));
            }
            albedo *= 1.0 - 0.68 * shadow;
            F *= 1.0 - 0.55 * a_seam;
            rough = mix(rough, 0.69, a_seam * 0.85);
            coatAmount *= 1.0 - a_seam;
        }
        if (a_rpit > 0.001)
        {
            albedo = mix(albedo, vec3(0.012, 0.015, 0.013), a_rpit * 0.80);
            rough = mix(rough, 0.71, a_rpit * 0.78);
        }
        if (a_rhead > 0.001)
        {
            albedo = mix(albedo, vec3(0.055, 0.062, 0.056), a_rhead * 0.70);
            F = mix(F, vec3(0.125, 0.130, 0.132), a_rhead * 0.78);
            rough = mix(rough, 0.38, a_rhead * 0.78);
        }

        if (quality >= 1)
        {
            vec3 n_micro = (T * a_grad.x + B * a_grad.y);
            if (quality >= 2)
                n_micro += painted * (0.014 * fine.yzw + 0.016 * streak * T + 0.014 * drag * B);
            n = normalize(n + n_micro - n * dot(n_micro, n));
        }

        // Leading-edge wing guard strip & dorsal maintenance hatch wear (r6/materiel.glsl:41-71)
        float guard = 0.0;
        if (plate.x < 111.0 && plate.y > 397.0 && plate.y < 480.0 && wing > 0.5)
        {
            float d = plate.x - (25.0 + 0.744 * (plate.y - 408.0));
            guard = (1.0 - smoothstep(0.4, 6.7, abs(d - 1.4)))
                  * smoothstep(397.0, 417.0, plate.y)
                  * (1.0 - smoothstep(460.0, 479.0, plate.y));
        }
        float maintenance = 0.0;
        if (plate.y < 60.0 && plate.x > 65.0 && plate.x < 205.0)
        {
            vec2 dist = abs(plate - vec2(116.0, 5.0)) - vec2(29.0, 5.0);
            maintenance = 1.0 - smoothstep(0.0, 12.0, length(max(dist, vec2(0.0))));
        }

        float rub = max(max(guard, a_lip * 0.80), max(a_wear * 0.82, 0.45 * maintenance));
        if (rub > 0.03 && painted > 0.02)
        {
            float scratch = pel_noise(p * vec3(17.0, 316.0, 297.0) + 0.18 * fine.yzw) * pel_aa(240.0, px);
            float fracture = 0.54 * fine.x + 0.60 * patches + 0.42 * cloud + 0.30 * air + 0.31 * scratch;
            float loss = rub * (0.88 + 0.39 * chalkPatch + 0.21 * cloud) + 0.67 * fracture;
            float scuffed = smoothstep(0.24, 0.88, loss) * rub;
            float primer  = smoothstep(0.76, 0.91, loss) * smoothstep(0.22, 0.47, rub);
            float alloy   = smoothstep(0.97, 1.095, loss) * smoothstep(0.32, 0.62, rub);
            float coatingLoss = (1.0 - is_lamp) * painted;

            albedo = mix(albedo, vec3(0.137, 0.155, 0.129), 0.51 * coatingLoss * scuffed);
            albedo = mix(albedo, vec3(0.159, 0.151, 0.099) * (1.0 + 0.17 * patches), primer * coatingLoss);
            albedo = mix(albedo, vec3(0.036, 0.042, 0.044), alloy * coatingLoss);
            F = mix(F, vec3(0.315, 0.325, 0.333), alloy * coatingLoss);
            rough = mix(rough, 0.612 + 0.04 * grain, primer * coatingLoss);
            rough = mix(rough, 0.354 + 0.067 * scratch, alloy * coatingLoss);
            coatAmount *= 1.0 - primer * coatingLoss;
            if (quality >= 2)
            {
                float lip_c = 4.0 * primer * (1.0 - primer);
                float pit_c = 4.0 * alloy * (1.0 - alloy);
                vec3 ridge = (0.048 * lip_c + 0.074 * pit_c) * fine.yzw;
                n = normalize(n + ridge - n * dot(ridge, n));
            }
        }

        // Belly & seam grime traps
        float trap = max(a_seam * 0.58, dark_recess * 0.35);
        float dirt = trap * (0.46 + 0.22 * wash + 0.18 * chalkPatch)
                   + belly * 0.21 * smoothstep(-0.15, 0.32, cloud + wash);
        dirt = clamp(dirt, 0.0, 0.72);
        albedo *= 1.0 - dirt;
        F *= 1.0 - 0.64 * dirt;
        rough += 0.135 * dirt;

        // Tempered steel covers on the two trailing wing vanes (r6/materiel.glsl:72-79)
        if (plate.y > 408.0 && plate.y < 467.0 && plate.x > 106.0 && plate.x < 143.0 &&
            (!has_local_pos || abs(local_pos.y) > 2.25))
        {
            float heat = smoothstep(406.0, 466.0, plate.y + 4.0 * wash);
            albedo = mix(vec3(0.031, 0.036, 0.043), vec3(0.045, 0.034, 0.051), heat)
                   * (1.0 + 0.29 * air + 0.23 * drag);
            F = mix(vec3(0.081, 0.083, 0.103), vec3(0.091, 0.084, 0.104), heat);
            rough = 0.513 + 0.091 * drag + 0.057 * air;
            coatAmount = 0.0;
        }

        // Pale dorsal cowling dark intake channel & three dorsal equipment vanes (r6/materiel.glsl:80-94)
        if (plate.x > 111.0 && plate.x < 195.0 && plate.y > 479.0 &&
            (!has_local_pos || local_pos.z > 2.42))
        {
            float channel = smoothstep(480.0, 487.0, plate.y) * (1.0 - smoothstep(505.0, 510.0, plate.y));
            albedo = mix(albedo, vec3(0.018, 0.018, 0.019) * (1.0 + 0.20 * drag + 0.25 * cloud), channel);
            rough = mix(rough, 0.58 + 0.05 * air, channel);
            F = mix(F, vec3(0.033, 0.032, 0.033), channel);
            coatAmount *= 1.0 - channel;
        }
        if (plate.x > 249.0 && plate.x < 285.0 && plate.y > 62.0 && plate.y < 92.0 &&
            (!has_local_pos || local_pos.z > 2.18))
        {
            albedo = vec3(0.037, 0.033, 0.044) * (1.0 + 0.18 * cloud + 0.21 * drag);
            rough = 0.465 + 0.11 * air;
            F = vec3(0.049, 0.048, 0.055);
            coatAmount = 0.014;
        }

        // Twin rear engine pods & aft heat-blued thruster nozzles (r6/materiel.glsl:95-217)
        bool in_rear_pod_uv = (plate.x > 243.0 && plate.x < 395.0 && plate.y > 271.0);
        bool in_rear_pod = has_local_pos
            ? (local_pos.x < -2.765 && abs(local_pos.y) > 0.657 && plate.x > 243.0 && plate.y > 271.0)
            : in_rear_pod_uv;

        if (in_rear_pod)
        {
            float fade  = pel_noise(p * vec3(4.1, 6.29, 3.6));
            float run   = pel_noise(p * vec3(68.0, 51.0, 15.0) + 0.29 * cloudLayer.yzw)
                        * smoothstep(-0.39, 0.45, fade - 0.53 * cloud) * pel_aa(55.0, px);
            float brush = pel_noise(p * vec3(4.0, 158.0, 211.0)) * pel_aa(170.0, px);
            float scuff = pel_noise(p * vec3(14.0, 138.0, 88.0) + 0.16 * fine.yzw) * pel_aa(110.0, px);
            float wear  = 0.46 * cloud + 0.40 * patches + 0.39 * fine.x + 0.18 * grain + 0.34 * scuff;

            vec3 raw_n = normalize(world_n);
            vec3 dn = vec3(0.0);

            if (has_local_pos)
            {
                float x = -local_pos.x;
                float y = abs(local_pos.y);
                float z = local_pos.z;
                vec3 pole_w = normalize(local_to_world * vec3(1.0, 0.0, 0.0));
                vec3 up_w   = normalize(local_to_world * vec3(0.0, 0.0, 1.0));

                float crown = smoothstep(2.963, 3.136, z);
                float hot = x < 3.91 ? 2.512
                          : (x < 4.409 ? 2.512 + 0.917 * (x - 3.91)
                                       : 2.969 + 0.129 * (x - 4.409));
                float gap = z - hot;
                float cowl = smoothstep(-0.006, 0.006, gap);
                float shield = 1.0 - cowl;
                float aft = smoothstep(3.90, 4.09, x);

                // Transverse & longitudinal pod cowl join seams
                float split = z - 3.097;
                float back = x - 3.587 - 0.15 * max(0.0, 2.88 - z);
                float access = x - 3.11;
                float rail = abs(split);
                float endmask = 1.0 - smoothstep(4.54, 4.89, x);
                float across = min(abs(back), abs(access) + 0.027 * (1.0 - smoothstep(3.086, 3.095, z)));
                float joint = min(rail, across);
                float j_aa = max(0.0018, 0.8 * px);
                float line = (1.0 - smoothstep(j_aa, j_aa + 0.0033, joint)) * endmask * cowl;
                float lip = (1.0 - smoothstep(0.002, 0.007 + 0.5 * px, abs(joint - 0.008))) * endmask * cowl;
                float nick = smoothstep(0.39, 0.74, wear + 0.32 * lip + 0.22 * run);
                float splitWear = (1.0 - smoothstep(0.0, 0.042, abs(gap - 0.014)))
                                * smoothstep(0.24, 0.57, wear + 0.19 * run + 0.25);

                // Pale chalked cap & harder sage flanks
                float haze = 0.55 + 0.53 * fade + 0.19 * cloud + 0.15 * run;
                float deposits = smoothstep(0.12, 0.82, haze);
                float sheen = smoothstep(0.62, 0.80, wear + 0.16);
                float stress = 1.0 - smoothstep(0.0, 0.162, gap + 0.042 * run + 0.03 * patches);
                vec3 color = mix(vec3(0.046, 0.060, 0.049), vec3(0.095, 0.111, 0.092), deposits);
                color = mix(color, vec3(0.124, 0.143, 0.133), crown * 0.72);
                color *= 1.0 + 0.14 * cloud + 0.093 * patches + 0.063 * run + 0.13 * grain - 0.33 * stress;
                albedo = color * (1.0 - 0.80 * line);
                F = vec3(0.036, 0.037, 0.036) * (1.0 - 0.63 * line);
                rough = 0.535 + 0.067 * crown + 0.044 * run + 0.057 * fade + 0.048 * patches - 0.068 * lip + 0.137 * line;
                coatAmount = 0.085 + 0.062 * deposits;
                emission = vec3(0.0);

                vec3 ridge = (rail < across)
                    ? up_w * sign(split)
                    : -pole_w * sign(abs(back) < abs(access) ? back : access);
                dn = ridge * (lip * 0.128 - 0.065 * line) + fine.yzw * 0.011 + up_w * (brush * 0.013);

                // Recessed lower heat-affected violet titanium heat shield
                float turn = 1.0 - smoothstep(0.006, 0.020, abs(gap));
                float returnLine = 1.0 - smoothstep(0.002, 0.007, abs(gap + 0.033));
                float blot = smoothstep(0.08, 0.89, 0.56 + fade + 0.22 * run + 0.32 * brush);
                vec3 temper = mix(vec3(0.021, 0.024, 0.025), vec3(0.028, 0.026, 0.049), blot);
                vec3 metal = mix(vec3(0.028, 0.031, 0.028), temper, aft);
                albedo = mix(albedo, metal * (1.0 + 0.18 * cloud + 0.12 * brush), shield);
                F = mix(F, mix(vec3(0.069, 0.077, 0.076), vec3(0.092, 0.095, 0.128), aft) * (0.87 + 0.31 * blot), shield);
                rough = mix(rough, 0.44 + 0.075 * scuff + 0.084 * cloud + 0.041 * brush, shield);
                coatAmount *= cowl;
                albedo *= 1.0 - 0.64 * turn - 0.40 * returnLine;
                F *= 1.0 - 0.57 * turn - 0.31 * returnLine;
                dn += up_w * (turn * 0.16 * sign(gap) + returnLine * 0.14 * sign(gap + 0.033) + 0.053 * shield * brush);

                // Narrow broken primer & rubbed metal core along cowl seams
                float damage = max(0.77 * nick, splitWear * 0.66);
                albedo = mix(albedo, vec3(0.168, 0.164, 0.127), damage * 0.86);
                F = mix(F, vec3(0.061, 0.057, 0.047), damage);
                F = mix(F, vec3(0.216, 0.218, 0.211), sheen * damage);
                rough = mix(rough, 0.375, damage);
                dn += fine.yzw * (damage * 0.03);

                // Three inboard top cooling louvres
                vec2 ld = vec2(x - 2.941, y - 0.984);
                ld.x -= clamp(round(ld.x / 0.041), -1.0, 1.0) * 0.041;
                float sd = length(vec2(ld.x, max(abs(ld.y) - 0.036, 0.0))) - 0.009;
                float slot = (1.0 - smoothstep(-0.002, 0.002 + 0.5 * px, sd)) * smoothstep(2.956, 3.009, z);
                albedo = mix(albedo, vec3(0.003, 0.004, 0.004), slot);
                F = mix(F, vec3(0.013), slot);
                rough = mix(rough, 0.71, slot);
                dn += pole_w * (0.29 * slot * sign(ld.x));
            }
            else
            {
                // Mode 0 raster UV-only fallback: separate violet heat shield from chalky sage cowl
                float violet_cue = smoothstep(0.004, 0.025, base_lin.b - base_lin.g) * (1.0 - smoothstep(0.08, 0.16, stock_luma));
                float shield = clamp(violet_cue + smoothstep(0.10, -0.35, an.z) * 0.65, 0.0, 1.0);
                float blot = smoothstep(0.08, 0.89, 0.56 + fade + 0.22 * run + 0.32 * brush);
                vec3 temper = mix(vec3(0.021, 0.024, 0.025), vec3(0.028, 0.026, 0.049), blot);
                albedo = mix(albedo, temper * (1.0 + 0.18 * cloud + 0.12 * brush), shield * 0.85);
                F = mix(F, vec3(0.092, 0.095, 0.128) * (0.87 + 0.31 * blot), shield * 0.85);
                rough = mix(rough, 0.44 + 0.075 * scuff + 0.084 * cloud + 0.041 * brush, shield);
                coatAmount *= (1.0 - shield);
            }

            // Paired aft jets (276,485) & (312,485), plus ventral nozzle (295.6,423)
            bool is_tail_jet = (plate.y > 456.0 && plate.x > 252.0 && plate.x < 336.0);
            bool is_ventral  = (plate.y > 406.0 && plate.y < 442.0 && plate.x > 276.0 && plate.x < 316.0 &&
                                (!has_local_pos || (-local_pos.x) < 3.83));
            if (is_tail_jet || is_ventral)
            {
                vec2 q = is_tail_jet
                    ? plate - vec2(plate.x < 294.0 ? 276.0 : 312.0, 485.0)
                    : plate - vec2(295.6, 423.0);
                float rad = is_tail_jet ? 14.6 : 8.8;
                float r = length(q) / rad;
                float base_m = is_tail_jet ? 1.0 : (1.0 - smoothstep(1.38, 1.49, r));
                float ring = 1.0 - smoothstep(0.86, 1.019, r);
                float bore = 1.0 - smoothstep(0.60, 0.69, r);
                float deep = 1.0 - smoothstep(0.24, 0.55, r);
                float rim = exp(-pow(abs(r - 0.942) * 36.0, 2.0))
                          + 0.54 * exp(-pow(abs(r - 0.675) * 46.0, 2.0));
                vec3 ferrule = mix(vec3(0.018, 0.021, 0.026), vec3(0.041, 0.038, 0.064), ring);
                albedo = mix(albedo, ferrule * (1.0 - 0.91 * bore), base_m);
                vec3 response_f = mix(vec3(0.055, 0.053, 0.061), vec3(0.102, 0.117, 0.193), ring);
                F = mix(F, (response_f + 0.199 * rim) * (1.0 - 0.88 * bore), base_m);
                rough = mix(rough, 0.46 - 0.171 * ring + 0.29 * bore + 0.07 * brush, base_m);
                dn += base_m * (T * q.x + B * q.y) / rad * (rim * 0.49 - 0.33 * ring);

                // Straw heat tint -> violet temper band -> carbon soot at outlet
                float front = r + 0.037 * brush + 0.038 * fade + 0.019 * fine.x;
                float tint = exp(-pow(abs(front - 1.02) * 4.9, 2.0));
                float temperBand = exp(-pow(abs(front - 0.839) * 7.2, 2.0));
                float carbon = 1.0 - smoothstep(0.53, 0.87, front);
                F = mix(F, vec3(0.209, 0.157, 0.108), tint * 0.51 * base_m);
                F = mix(F, vec3(0.131, 0.129, 0.262), temperBand * 0.64 * base_m);
                albedo = mix(albedo, vec3(0.067, 0.044, 0.029), tint * 0.43 * base_m);
                albedo *= 1.0 - 0.52 * carbon * base_m;
                rough += (0.127 * carbon + 0.051 * tint) * base_m;

                // 28 radial turbine cooling slots (Nyquist-filtered)
                float slot_aa = 1.0 - smoothstep(0.35, 1.15, fw_px * 28.0 / max(2.0 * 3.14159 * max(length(q), 1.0), 1.0));
                float phase = atan(q.y, q.x) * 28.0;
                float slots = smoothstep(0.41, 0.84, cos(phase))
                            * (1.0 - smoothstep(0.78, 0.86, r))
                            * smoothstep(0.56, 0.68, r) * slot_aa * base_m;
                vec3 tangent_r = (-T * q.y + B * q.x) / rad;
                dn += tangent_r * (slots * 0.32 * sin(phase));
                albedo *= 1.0 - 0.66 * slots;
                F *= 1.0 - 0.63 * slots;
                rough += 0.095 * slots;

                // Subtle deep blue heat-liner glow inside jet bore
                float glow = exp(-pow(abs(r - 0.633) * 12.0, 2.0));
                emission = mix(emission, vec3(0.004, 0.008, 0.017) * glow * (1.0 - slots), base_m);
                albedo *= 1.0 - 0.63 * deep * base_m;
            }

            if (quality >= 1)
                n = normalize(raw_n + dn - raw_n * dot(raw_n, dn));
        }

        // Mid-wing paired thruster ports at (202.6, 437.4) & (222.0, 437.4) (r6/build.py:246)
        if (plate.x > 188.0 && plate.x < 236.0 && plate.y > 422.0 && plate.y < 452.0)
        {
            vec2 qm = plate - vec2(plate.x < 212.3 ? 202.6 : 222.0, 437.4);
            float rm = length(qm) / 9.0;
            if (rm < 1.35)
            {
                float ring_m = 1.0 - smoothstep(0.84, 1.02, rm);
                float bore_m = 1.0 - smoothstep(0.60, 0.70, rm);
                float rim_m = exp(-pow(abs(rm - 0.94) * 32.0, 2.0));
                vec3 fer_m = mix(vec3(0.022, 0.025, 0.030), vec3(0.044, 0.041, 0.068), ring_m);
                albedo = mix(albedo, fer_m * (1.0 - 0.88 * bore_m), 1.0 - smoothstep(1.15, 1.35, rm));
                F = mix(F, (vec3(0.095, 0.108, 0.165) + 0.18 * rim_m) * (1.0 - 0.85 * bore_m), ring_m);
                rough = mix(rough, 0.34 + 0.34 * bore_m, ring_m);
                if (quality >= 2)
                {
                    vec3 dn_m = (T * qm.x + B * qm.y) / 9.0 * (rim_m * 0.35 - 0.22 * ring_m);
                    n = normalize(n + dn_m - n * dot(n, dn_m));
                }
            }
        }

        // Hull amber wingtip lights & forward-flank domed amber LED (r6/finish.glsl:78-88, build.py:228-234)
        if (plate.y > 457.0 && plate.x < 109.0 && multi_mask.g > 0.02)
        {
            emission = max(emission, multi_mask.g * multi_mask.g * vec3(2.3, 1.31, 0.53));
        }
        // Crisp amber wingtip marker disk at (80, 462)
        float d_wled = length(plate - vec2(80.0, 462.0));
        if (d_wled < 2.6)
        {
            float wglow = 1.0 - smoothstep(1.5, 2.2, d_wled);
            emission = max(emission, wglow * vec3(1.85, 0.95, 0.25));
            rough = mix(rough, 0.16, wglow);
        }
        vec2 led = plate - vec2(93.0, 295.0);
        float led_r = length(led);
        if (led_r < 2.10)
        {
            float led_glow = 1.0 - smoothstep(1.46, 1.88, led_r);
            emission = max(emission, led_glow * vec3(3.1, 0.49, 0.021) * (0.77 + 0.57 * exp(-led_r * led_r)));
            if (quality >= 1)
            {
                vec3 bn = 0.164 * led_glow * (led.x * T + led.y * B);
                n = normalize(n + bn - n * dot(bn, n));
            }
            rough = mix(rough, 0.145, led_glow);
        }

        pel_apply_coat(coatAmount, rough, F, F90);
        out_diffuse = max(albedo * ao, vec3(0.0));
        out_emission = max(emission, vec3(0.0));
        out_normal = normalize(n);
        out_roughness = clamp(rough, 0.115, 0.95);
        out_f0 = clamp(F, 0.0, 1.0);
        out_f90 = clamp(F90, 0.0, 1.0);
        return;
    }

    // =========================================================================
    // PROFILES 1, 2, 3: TROOP BAY, EXIT RAMP, CARGO FLOOR, BENCH SEATS & WEBBING
    // =========================================================================
    float x = plate.x;
    float y = plate.y;
    float abrasion = pel_noise(p * vec3(21.0, 203.0, 180.0)) * pel_aa(130.0, px);
    float chalk    = pel_noise(p * vec3(12.0, 36.0, 27.0))   * pel_aa(28.0,  px);
    float brushed  = pel_noise(p * vec3(12.0, 165.0, 145.0)) * pel_aa(120.0, px);
    float meso     = pel_noise(p * 32.0)                     * pel_aa(32.0,  px);
    float stock_luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    vec2 bay_grad = vec2(0.0);

    // IMPORTANT: `bay_floor` (PELICAN_PROFILE_BAY_FLOOR) has NO multipurpose map in Halo,
    // so Vulkan binds the 1x1 white stand-in (multi_mask == (1, 1, 1)). Neither `bay_floor`
    // nor `bay_cargo_net` has any self-illumination; only `pelican_bay` has cabin emitters!
    emission = vec3(0.0);

    if (profile == PELICAN_PROFILE_BAY_FLOOR && x > 181.0 && x < 348.0 && y > 403.0 &&
        (!has_local_pos || local_pos.z < 0.56))
    {
        // Main troop-bay floor: brushed steel surround, perimeter & central joint seams,
        // dark anti-slip diamond-plate walkways, and twin over-centre alloy latches
        // (r6/build.py:294-303, r6/bay.py:56-58, r6/coating.glsl:31-44)
        float aa = max(0.30, 0.65 * fw_px);
        float seam = 0.0, lip = 0.0, wear = 0.0;
        vec2 g;
        float dp = pel_rbox_grad(plate - vec2(264.0, 456.0), vec2(83.0, 53.0), 2.0, g);
        pel_add_inset(dp, g, 1.18, 1.85, 0.88, aa, seam, lip, wear, bay_grad);
        pel_add_seam(abs(x - 264.0), vec2(x >= 264.0 ? 1.0 : -1.0, 0.0), 0.85, 0.90, aa, seam, lip, wear, bay_grad);

        vec3 deck_alloy = vec3(0.026, 0.030, 0.035) * (1.0 + 0.094 * brushed + 0.048 * meso)
                        * (1.0 + 0.17 * abrasion + 0.12 * chalk + 0.05 * grain);
        albedo = deck_alloy;
        F = vec3(0.105, 0.110, 0.116);
        rough = 0.50 + 0.05 * abrasion + 0.035 * grain;
        coatAmount = 0.022;

        // Worn dark anti-slip diamond-plate walkways flanking central floor catches
        float margin = min(min(x - 183.0, 346.0 - x), min(y - 406.0, 506.0 - y));
        float track = has_local_pos
            ? (smoothstep(0.025, 0.046, abs(local_pos.y)) * (1.0 - smoothstep(0.30, 0.335, abs(local_pos.y))))
            : (smoothstep(5.0, 10.0, abs(x - 264.5)) * (1.0 - smoothstep(66.0, 74.0, abs(x - 264.5))));
        float pad = track * smoothstep(1.0, 2.0, margin) * (1.0 - smoothstep(487.0, 489.0, y));

        float grit_aa = pel_aa(194.0 * 0.35, px);
        vec2 uv0 = vec2(p.x + p.y, p.x - p.y) * 194.0;
        float grit = grit_aa > 0.005 ? sin(uv0.x) * sin(uv0.y) * grit_aa : 0.0;
        float rubbed = smoothstep(-0.19, 0.66, abrasion + 0.35 * chalk + 0.21 * grain);

        albedo = mix(albedo, vec3(0.018, 0.022, 0.024) * (1.0 + 0.32 * rubbed + 0.12 * grit), pad);
        F = mix(F, vec3(0.032), pad);
        rough = mix(rough, 0.817 - 0.173 * rubbed, pad);
        coatAmount *= 1.0 - pad;

        if (quality >= 2 && pad > 0.01 && grit_aa > 0.01)
        {
            vec3 dn_f = local_to_world * vec3(sin(uv0.x + uv0.y), sin(uv0.x - uv0.y), 0.0) * (pad * 0.062 * grit_aa);
            n = normalize(n + dn_f - n * dot(n, dn_f));
        }

        // Apply perimeter & central split seam shading
        if (lip > 0.001)
        {
            albedo = mix(albedo, vec3(0.048, 0.052, 0.054), lip * 0.45);
            F = mix(F, vec3(0.145), lip * 0.50);
            rough = mix(rough, 0.38, lip * 0.45);
        }
        if (seam > 0.001)
        {
            albedo *= 1.0 - 0.72 * seam;
            F *= 1.0 - 0.55 * seam;
            rough = mix(rough, 0.72, seam * 0.85);
        }

        // Twin recessed over-centre bare-alloy latches at (216.5, 495.4) and (313.0, 495.4)
        if (y > 488.0 && y < 503.0)
        {
            float lx = x < 264.5 ? 216.5 : 313.0;
            float dw = pel_rbox_grad(plate - vec2(lx, 495.5), vec2(9.2, 3.8), 1.8, g);
            float well_m = 1.0 - smoothstep(-aa * 0.4, aa * 0.5, dw);
            pel_add_inset(dw, g, 0.80, 0.90, 0.88, aa, seam, lip, wear, bay_grad);
            float db = pel_rbox_grad(plate - vec2(lx, 495.4), vec2(6.2, 1.4), 0.65, g);
            float bar_m = 1.0 - smoothstep(-aa * 0.4, aa * 0.5, db);
            albedo = mix(albedo, vec3(0.005, 0.006, 0.008), well_m * 0.90);
            F = mix(F, vec3(0.025), well_m);
            rough = mix(rough, 0.74, well_m);
            albedo = mix(albedo, vec3(0.048, 0.052, 0.052) * (1.0 + 0.09 * brushed), bar_m);
            F = mix(F, vec3(0.163), bar_m);
            rough = mix(rough, 0.371, bar_m);
            bay_grad -= g * (bar_m * 0.25);
        }

        if (quality >= 1)
        {
            vec3 dn_b = T * bay_grad.x + B * bay_grad.y;
            n = normalize(n + dn_b - n * dot(n, dn_b));
        }
    }
    else if (profile == PELICAN_PROFILE_BAY_SEAT_NET && x > 17.0 && x < 91.0 && y > 145.0 && y < 244.0)
    {
        // Bench seat leather/canvas pads: piped perimeter, center compression, stitched thread,
        // gathers, and fine micro-grain (r6/bay.py:41-44 + r6/coating.glsl:45-59)
        vec2 xy = plate - vec2(54.0, y < 191.0 ? 169.0 : 216.5);
        vec2 u = abs(xy) - vec2(25.0, y < 191.0 ? 12.0 : 15.5);
        float edge = length(max(u, vec2(0.0))) + min(max(u.x, u.y), 0.0) - 4.0;

        float stitch_aa = 1.0 - smoothstep(0.25, 0.85, fw_px * 0.45);
        float thread = (1.0 - smoothstep(0.24, 0.54 + 0.35 * fw_px, abs(edge + 1.25)))
                     * smoothstep(-0.47, 0.10, cos((xy.x + xy.y) * 2.85)) * stitch_aa;
        float crease = exp(-abs(edge) * 0.242) * pel_noise(p * vec3(89.0, 28.0, 38.0)) * pel_aa(55.0, px);
        float lint_aa = 1.0 - smoothstep(0.18, 0.55, fw_px * 1.85);
        float lint = lint_aa > 0.005 ? sin(x * 11.7) * sin(y * 9.6) * lint_aa : 0.0;

        // Exact R6 linear brown leather base: outer piped roll vs inner panel (pelican-bench-seats.webp)
        float inner_pad = smoothstep(0.0, 2.5, -edge - 1.5);
        vec3 leather_base = mix(vec3(0.030, 0.020, 0.013), vec3(0.024, 0.016, 0.010), inner_pad)
                          * (1.0 + 0.06 * meso);
        float seat_seam = 1.0 - smoothstep(0.35, 1.15 + 0.4 * fw_px, abs(edge));
        leather_base *= 1.0 - 0.55 * seat_seam;

        albedo = mix(leather_base * (1.0 + 0.11 * lint + 0.28 * crease), vec3(0.087, 0.072, 0.052), thread);
        float compression = smoothstep(1.0, 10.0, -edge) * smoothstep(-0.32, 0.47, pel_noise(p * 8.0) + chalk * 0.30);
        float gather_aa = 1.0 - smoothstep(0.25, 0.80, fw_px * 0.15);
        float gather = exp(-abs(edge + 2.0) * 0.16) * sin(0.83 * x + 0.45 * y + 1.8 * chalk) * gather_aa;
        albedo *= 1.0 + 0.18 * compression + 0.17 * gather;
        rough = 0.746 + 0.045 * lint - 0.11 * compression + 0.061 * gather;
        F = vec3(0.029);
        F90 = vec3(0.40);
        coatAmount = 0.0;
        if (quality >= 2)
        {
            vec3 dn_s = 0.066 * gather * T
                      + 0.024 * lint_aa * (T * cos(x * 11.7) + B * cos(y * 9.6))
                      + 0.12 * crease * B;
            n = normalize(n + dn_s - n * dot(n, dn_s));
        }
    }
    else if (profile == PELICAN_PROFILE_BAY_SEAT_NET && x > 250.0 && x < 343.0 && y > 100.0 && y < 398.0)
    {
        // Interwoven olive-drab cargo webbing matching r6/bay.py:76-92 + r6/coating.glsl:60-64
        float ix = clamp(round((x - 259.5) / 12.0), 0.0, 6.0);
        float iy = clamp(round((y - 118.5) / 12.0), 0.0, 22.0);
        float ex = abs(x - (259.5 + 12.0 * ix));
        float ey = abs(y - (118.5 + 12.0 * iy));
        bool is_vert = (ex < 2.85) && (ey >= 2.85 || mod(ix + iy, 2.0) < 0.5);
        float weft_aa = 1.0 - smoothstep(0.20, 0.60, fw_px * 1.25);
        float weft = weft_aa > 0.005 ? sin(8.3 * x) * sin(6.2 * y) * weft_aa : 0.0;
        vec3 strap_col = is_vert ? vec3(0.015, 0.015, 0.008) : vec3(0.022, 0.020, 0.011);
        albedo = strap_col * (1.0 + 0.09 * meso + 0.22 * weft);
        rough = (is_vert ? 0.86 : 0.83) + 0.044 * weft;
        F = vec3(0.018);
        F90 = vec3(0.28);
        coatAmount = 0.0;
    }
    else
    {
        // All remaining troop bay surfaces: exit ramp (BAY_FLOOR), 10 side wall panels (BAY_FLOOR),
        // cabin ribs, kick plates, forward bulkhead door, medkit red-cross, and ceiling service racks
        pel_bay_atlas_eval(profile, plate, fw_px, stock_luma, brushed, meso, abrasion, chalk, grain,
            albedo, F, rough, coatAmount, bay_grad);

        if (quality >= 1)
        {
            vec3 dn_b = T * bay_grad.x + B * bay_grad.y;
            n = normalize(n + dn_b - n * dot(n, dn_b));
        }

        // Emissive cabin lighting ONLY on PELICAN_PROFILE_BAY (never BAY_FLOOR or BAY_SEAT_NET!):
        if (profile == PELICAN_PROFILE_BAY)
        {
            // 1. Overhead bay entrance trapezoid lamp at (38..79, 374..390) (r6/build.py:339-341)
            if (x > 34.0 && x < 83.0 && y > 371.0 && y < 393.0 && multi_mask.g > 0.05)
            {
                float t_y = clamp((y - 374.0) / 16.0, 0.0, 1.0);
                float x_lo = mix(46.0, 38.0, t_y);
                float x_hi = mix(72.0, 79.0, t_y);
                float aa_l = max(0.4, 0.5 * fw_px);
                float trap_m = smoothstep(x_lo - aa_l, x_lo + aa_l, x)
                             * (1.0 - smoothstep(x_hi - aa_l, x_hi + aa_l, x))
                             * smoothstep(374.0 - aa_l, 374.0 + aa_l, y)
                             * (1.0 - smoothstep(390.0 - aa_l, 390.0 + aa_l, y));
                albedo = mix(albedo, vec3(0.55, 0.56, 0.54), trap_m);
                emission = max(emission, vec3(2.35, 2.26, 2.12) * trap_m * multi_mask.g);
                rough = mix(rough, 0.20, trap_m);
            }

            // 2. Ten recessed side cabin fluted diffuser lenses lining the ribs (r6/coating.glsl:73-79)
            if (y > 260.0 && y < 285.0 && x > 21.0 && x < 87.0 &&
                (!has_local_pos || local_pos.z > 1.25))
            {
                vec2 boxDist = abs(plate - vec2(54.0, 271.0)) - vec2(19.0, 2.8);
                float lens = 1.0 - smoothstep(0.0, 1.4 + 0.4 * fw_px, length(max(boxDist, vec2(0.0))));
                float roll = exp(-0.24 * abs(y - 271.0)) * (1.0 - smoothstep(20.0, 29.0, abs(x - 54.0)));
                float flute_aa = 1.0 - smoothstep(0.25, 0.85, fw_px * 0.8);
                float flute = 1.27 + 0.20 * sin(x * 5.0) * flute_aa;
                albedo = mix(albedo, vec3(0.61, 0.58, 0.54), lens);
                emission = max(emission, vec3(1.0, 0.958, 0.879) * (0.14 * roll + lens * flute));
                rough = mix(rough, 0.20, lens);
            }
        }
    }

    pel_apply_coat(coatAmount, rough, F, F90);
    out_diffuse = max(albedo * ao, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_normal = normalize(n);
    out_roughness = clamp(rough, 0.115, 0.96);
    out_f0 = clamp(F, 0.0, 1.0);
    out_f90 = clamp(F90, 0.0, 1.0);
}

#endif // VEHICLE_PELICAN_GLSL
