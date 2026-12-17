// VEHICLE_PELICAN.GLSL
//
// D77-TC Pelican Dropship R6 physically pure procedural PBR material finish
// (exact real-time port of Astra's pelican-study R6: finish.glsl, materiel.glsl,
// coating.glsl, build.py, bay.py).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically across:
//   - lt/material_draw.frag       (Mode 0 raster)
//   - lt/pt_eval_surface.glsl     (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Wavefront RT bounce)
//   - lt/lt2_pt_ser_model.rchit   (SER RT bounce)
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

// Rounded rectangle SDF in 512x512 atlas pixels.
float pel_rbox(vec2 p, vec2 half_ext, float r)
{
    vec2 q = abs(p) - half_ext + r;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Distance to segment [a, b] in 512x512 atlas pixels.
float pel_seg(vec2 p, vec2 a, vec2 b)
{
    vec2 ba = b - a;
    vec2 pa = p - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-8), 0.0, 1.0);
    return length(pa - ba * h);
}

// Fold R6 clearcoat lobe (thin dielectric glaze over matte/satin substrate) into
// the engine's single-lobe GGX representation (f0, f90, roughness) preserving energy.
void pel_apply_coat(float coat, inout float rough, inout vec3 f0, inout vec3 f90)
{
    float c = clamp(coat, 0.0, 0.85);
    if (c > 0.001)
    {
        // Clearcoat subtly tightens specular lobe and adds clean grazing sheen
        rough = mix(rough, max(0.16, rough * 0.78), c * 0.45);
        f0 = mix(f0, max(f0, vec3(0.040)), c * 0.55);
        f90 = mix(f90, vec3(0.88, 0.90, 0.92), c * 0.50);
    }
}

// Evaluate analytical hull panel-seam & countersink exposure/relief in 512x512 UV atlas space
// (replaces the offline 2048^2 baked height/wear bank from r6/build.py with zero memory cost).
void pel_hull_atlas_features(
    vec2 plate, float fw_px,
    out float out_seam, out float out_lip, out float out_rivet_pit,
    out float out_rivet_head, out float out_wear_boost, out vec2 out_grad)
{
    out_seam = 0.0;
    out_lip = 0.0;
    out_rivet_pit = 0.0;
    out_rivet_head = 0.0;
    out_wear_boost = 0.0;
    out_grad = vec2(0.0);

    float aa = max(0.35, 0.70 * fw_px);
    if (aa > 4.5)
        return;

    // 1. Wing leading-edge folded guard & panel perimeter seam
    if (plate.x < 152.0 && plate.y > 350.0 && plate.y < 484.0)
    {
        // Wing leading edge strip: (22,396)->(25,412)->(50,445)->(71,474)->(76,477)
        float d_lead = min(
            min(pel_seg(plate, vec2(22.0, 396.0), vec2(25.0, 412.0)),
                pel_seg(plate, vec2(25.0, 412.0), vec2(50.0, 445.0))),
            pel_seg(plate, vec2(50.0, 445.0), vec2(74.0, 475.5)));
        float d_inner = min(
            pel_seg(plate, vec2(29.0, 411.0), vec2(53.0, 443.0)),
            pel_seg(plate, vec2(53.0, 443.0), vec2(77.0, 474.0)));
        float inner_cut = 1.0 - smoothstep(0.45, 0.95 + aa, d_inner);
        float lead_lip = exp(-pow((d_lead - 2.2) / max(0.85, aa), 2.0));
        out_seam = max(out_seam, inner_cut * 0.85);
        out_lip = max(out_lip, lead_lip * 0.65);
        out_wear_boost = max(out_wear_boost, (1.0 - smoothstep(1.0, 7.5, d_lead)) * 0.72);
        // Wing upper panel perimeter cuts
        float d_wcut = min(
            min(pel_seg(plate, vec2(24.0, 366.0), vec2(99.0, 399.0)),
                pel_seg(plate, vec2(99.0, 399.0), vec2(104.0, 413.0))),
            min(pel_seg(plate, vec2(104.0, 413.0), vec2(97.0, 464.0)),
                pel_seg(plate, vec2(97.0, 464.0), vec2(72.0, 476.0))));
        float wcut = 1.0 - smoothstep(0.45, 0.95 + aa, d_wcut);
        out_seam = max(out_seam, wcut * 0.80);
        out_wear_boost = max(out_wear_boost, (1.0 - smoothstep(0.5, 3.0, d_wcut)) * 0.45);
        // Three wing-root intake vent slots (x = 39, 43, 47; y in 355.8..363)
        if (plate.x > 34.0 && plate.x < 52.0 && plate.y > 352.0 && plate.y < 367.0)
        {
            float vx = plate.x - clamp(round((plate.x - 39.0) * 0.25) * 4.0 + 39.0, 39.0, 47.0);
            float dv = pel_rbox(vec2(vx, plate.y - 359.4), vec2(1.25, 3.6), 0.7);
            float vs = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dv);
            out_seam = max(out_seam, vs);
        }
        // Subtle normal slope across leading fold
        if (d_inner < 3.0)
        {
            vec2 fold_dir = normalize(vec2(0.80, -0.60));
            out_grad += fold_dir * (lead_lip * 0.18 - inner_cut * 0.22);
        }
    }

    // 2. Dorsal service deck, spine recess, latch, and countersunk rivet line (y < 64)
    if (plate.y < 64.0 && plate.x < 385.0)
    {
        // Spine service recess (87.4..146.3, 0.1..10.2)
        float d_spine = pel_rbox(plate - vec2(116.85, 5.15), vec2(29.45, 5.05), 1.0);
        float spine_seam = 1.0 - smoothstep(0.0, 0.95 + aa, abs(d_spine));
        out_seam = max(out_seam, spine_seam * 0.85);
        out_wear_boost = max(out_wear_boost, (1.0 - smoothstep(0.0, 3.5, abs(d_spine))) * 0.50);
        // Main longitudinal dorsal join y ~ 23..28 + cross joins at x = 75, 111, 180, 283
        float d_djoin = min(
            abs(plate.y - 24.0),
            min(min(abs(plate.x - 75.0), abs(plate.x - 111.0)),
                min(abs(plate.x - 180.0), abs(plate.x - 283.0))));
        float djoin_mask = (plate.y > 20.0 && plate.y < 61.0) ? (1.0 - smoothstep(0.35, 0.85 + aa, d_djoin)) : 0.0;
        out_seam = max(out_seam, djoin_mask * 0.72);
        // Dorsal rotary latch disk at (122.6, 34.5)
        float d_latch = length(plate - vec2(122.6, 34.5));
        if (d_latch < 5.0)
        {
            float ring = 1.0 - smoothstep(0.3, 0.9 + aa, abs(d_latch - 3.28));
            out_seam = max(out_seam, ring * 0.85);
            out_rivet_head = max(out_rivet_head, 1.0 - smoothstep(1.1, 1.6 + aa, d_latch));
        }
        // Countersunk fastener row along dorsal spine y = 16.0 (x = 38, 55, 75, 95, 125, 145, 167)
        if (plate.y > 12.0 && plate.y < 20.0 && plate.x > 33.0 && plate.x < 172.0)
        {
            float rx = plate.x - (38.0 + round((plate.x - 38.0) / 21.5) * 21.5);
            vec2 rv = vec2(rx, plate.y - 16.0);
            float rr = length(rv);
            if (rr < 2.2)
            {
                float pit = exp(-pow((rr - 0.85) / max(0.32, aa * 0.6), 2.0));
                float head = 1.0 - smoothstep(0.55, 0.85 + aa * 0.4, rr);
                out_rivet_pit = max(out_rivet_pit, pit);
                out_rivet_head = max(out_rivet_head, head);
                if (rr > 0.05)
                    out_grad += (rv / rr) * (pit * 0.28);
            }
        }
    }

    // 3. Paired side inspection cover above lettering (241.3..261.5, 249.2..256.8) + flank seams
    if (plate.y > 184.0 && plate.y < 336.0 && plate.x < 405.0)
    {
        float d_cov = pel_rbox(plate - vec2(251.4, 253.0), vec2(10.1, 3.8), 2.9);
        if (abs(d_cov) < 3.5)
        {
            float cseam = 1.0 - smoothstep(0.0, 0.70 + aa, abs(d_cov));
            float clip = exp(-pow((d_cov - 0.72) / max(0.45, aa), 2.0));
            out_seam = max(out_seam, cseam * 0.88);
            out_lip = max(out_lip, clip * 0.55);
            out_wear_boost = max(out_wear_boost, clip * 0.45);
        }
        // Two countersunk bolts on the inspection cover at (246, 253) and (257, 253)
        float d_b1 = length(plate - vec2(246.0, 253.0));
        float d_b2 = length(plate - vec2(257.0, 253.0));
        float db = min(d_b1, d_b2);
        if (db < 2.2)
        {
            out_rivet_pit = max(out_rivet_pit, exp(-pow((db - 0.82) / max(0.30, aa * 0.6), 2.0)));
            out_rivet_head = max(out_rivet_head, 1.0 - smoothstep(0.50, 0.82 + aa * 0.4, db));
        }
        // Flank horizontal seam & vertical drop cuts
        float d_flank = min(
            pel_seg(plate, vec2(24.0, 310.0), vec2(239.0, 310.0)),
            min(pel_seg(plate, vec2(136.0, 263.0), vec2(252.0, 229.0)),
                pel_seg(plate, vec2(252.0, 229.0), vec2(400.0, 226.0))));
        float d_vcut = min(
            pel_seg(plate, vec2(200.0, 250.0), vec2(200.0, 308.0)),
            pel_seg(plate, vec2(235.0, 230.0), vec2(235.0, 305.0)));
        float d_side = min(d_flank, d_vcut);
        float fseam = 1.0 - smoothstep(0.35, 0.85 + aa, d_side);
        out_seam = max(out_seam, fseam * 0.78);
        out_wear_boost = max(out_wear_boost, (1.0 - smoothstep(0.4, 2.5, d_side)) * 0.35);
        // Wing hinge recess & three louvers around (104..132, 265..302)
        if (plate.x > 100.0 && plate.x < 136.0 && plate.y > 262.0 && plate.y < 306.0)
        {
            out_wear_boost = max(out_wear_boost, 0.48);
        }
    }
}

// Main unified Pelican R6 PBR evaluator.
//
// Inputs:
//   profile        : PELICAN_PROFILE_* (0..6)
//   has_local_pos  : true in RT primary/bounce (exact aircraft coords from to_world),
//                    false in Mode 0 raster (UV-anchored fallback, zero flight swimming)
//   local_pos      : hit position in Pelican model space (ignored if !has_local_pos)
//   local_n        : unit geometric normal in Pelican model space (ignored if !has_local_pos)
//   local_to_world : 3x3 rotation from aircraft space to world space (identity if !has_local_pos)
//   world_n        : unit geometric/interpolated normal in world space
//   tangent_w      : unit tangent in world space (or zero to auto-build basis)
//   bitangent_w    : unit bitangent in world space (or zero to auto-build basis)
//   uv             : base-map UV coordinates
//   fw_uv          : UV footprint abs(dux) + abs(duy)
//   px             : world-space pixel/cone footprint size
//   base_lin       : linear base diffuse albedo from stock Halo shader evaluation
//   multi_mask     : stock multipurpose map (r = specular/detail, g = self-illum, b = detail/coat)
//   ao_in          : ORM AO channel if available, else 1.0
//   in_emission    : authored Halo model emission
//   quality        : 2 = full close-up R6 (normal micro-relief + full wear), 1 = bounce/medium, 0 = fast
//
// Outputs:
//   out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90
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
        // Preserve stock letter luminance modulation while matching R6 matte paint response
        float stock_lum = clamp(dot(albedo, vec3(0.30, 0.59, 0.11)) * 3.2, 0.25, 1.15);
        albedo = mix(albedo, stencil_col * clamp(stock_lum, 0.55, 1.05), 0.72)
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
    // PROFILE 5: COCKPIT CONSOLE / INTERIOR TRIM
    // =========================================================================
    if (profile == PELICAN_PROFILE_COCKPIT)
    {
        float abrasion = pel_noise(p * vec3(21.0, 203.0, 180.0)) * pel_aa(130.0, px);
        float chalk = pel_noise(p * vec3(12.0, 36.0, 27.0)) * pel_aa(28.0, px);
        albedo *= 1.0 + 0.085 * abrasion + 0.065 * chalk + 0.04 * grain;
        rough = clamp(0.52 + 0.055 * abrasion + 0.04 * grain - 0.12 * multi_mask.r, 0.22, 0.85);
        F = vec3(0.038 + 0.055 * multi_mask.r) * vec3(0.96, 0.99, 1.04);
        out_diffuse = max(albedo * ao, vec3(0.0));
        out_emission = emission;
        out_normal = n;
        out_roughness = rough;
        out_f0 = F;
        out_f90 = vec3(0.64);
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

        // Base material separation from stock Halo base + multipurpose maps
        float stock_luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
        float dark_recess = 1.0 - smoothstep(0.008, 0.032, stock_luma);
        // Stock 193.png red channel marks metallic/reflective trim & vents
        float metal_trim = smoothstep(0.32, 0.62, multi_mask.r);
        float is_lamp = smoothstep(0.05, 0.18, multi_mask.g);
        float painted = (1.0 - dark_recess) * (1.0 - metal_trim) * (1.0 - is_lamp);

        // Analytical atlas panel seams, lips, countersunk rivets & edge exposure
        float a_seam = 0.0, a_lip = 0.0, a_rpit = 0.0, a_rhead = 0.0, a_wear = 0.0;
        vec2 a_grad = vec2(0.0);
        if (quality >= 1)
            pel_hull_atlas_features(plate, fw_px, a_seam, a_lip, a_rpit, a_rhead, a_wear, a_grad);

        // Domain-warped aircraft-space weathering & aerodynamic streaks (r6/materiel.glsl)
        vec3 wc = p + pel_cloud3(p * 3.3).yzw * (0.014 * pel_aa(3.3, px));
        float chalkPatch = pel_noise(wc * vec3(4.0, 7.2, 5.0));
        float wash = pel_noise(wc * vec3(37.0, 42.0, 7.0)) * pel_aa(35.0, px);
        float air  = pel_noise(wc * vec3(5.0, 90.0, 99.0)) * pel_aa(85.0, px);
        float drag = pel_noise(p * vec3(14.0, 253.0, 184.0)) * pel_aa(210.0, px);

        float bloom  = smoothstep(-0.26, 0.37, 1.1 * chalkPatch + 0.58 * tide + 0.28 * cloud + 0.24 * wash);
        float bleach = smoothstep(-0.42, 0.61, 0.24 * top + 0.58 * chalkPatch + 0.46 * tide + 0.31 * cloud + 0.27 * air);

        // Sun-bleached dorsal sage, olive flanks, grime-loaded belly
        vec3 dry = mix(vec3(0.044, 0.057, 0.039), vec3(0.111, 0.132, 0.097), bloom);
        vec3 sun = mix(vec3(0.086, 0.107, 0.099), vec3(0.195, 0.213, 0.178), bleach);
        dry = mix(dry, sun, top * (0.91 - 0.16 * wing));
        dry *= 1.0 - 0.38 * belly;
        float streak = mix(wash, air, top);

        // Initialize baseline response (metallic trim & dark polymer outside painted areas)
        F = vec3(0.036 + 0.11 * metal_trim) * vec3(0.96, 0.99, 1.05);
        rough = mix(0.50, 0.35, metal_trim) + 0.036 * grain + 0.045 * cloudLayer.x;
        rough = mix(rough, 0.64, dark_recess);
        F = mix(F, vec3(0.028), dark_recess);
        coatAmount = mix(0.12, 0.02, dark_recess);
        albedo *= 1.0 + 0.11 * cloudLayer.x + 0.06 * grain + 0.055 * patches;

        // Blend R6 calibrated military sage/olive paint onto painted panels
        albedo = mix(albedo, dry, painted * (0.50 + 0.255 * top));
        albedo *= 1.0 + painted * (0.102 * cloud + 0.084 * grain + 0.115 * tide + 0.091 * streak + 0.036 * drag);
        F = mix(F, vec3(0.037, 0.038, 0.036), painted);
        coatAmount = mix(coatAmount, 0.069 + 0.061 * wing - 0.043 * bleach, painted);
        rough = mix(rough, 0.435 + 0.139 * bleach + 0.042 * cloud + 0.078 * streak + 0.10 * belly - 0.039 * wing, painted);

        // Apply analytical panel seams & countersunk rivets
        if (a_seam > 0.001)
        {
            albedo *= 1.0 - 0.62 * a_seam;
            F *= 1.0 - 0.50 * a_seam;
            rough = mix(rough, 0.68, a_seam * 0.80);
            coatAmount *= 1.0 - a_seam;
        }
        if (a_rpit > 0.001)
        {
            albedo = mix(albedo, vec3(0.025, 0.030, 0.027), a_rpit * 0.75);
            rough = mix(rough, 0.71, a_rpit * 0.75);
        }
        if (a_rhead > 0.001)
        {
            albedo = mix(albedo, vec3(0.145, 0.158, 0.148), a_rhead * 0.65);
            F = mix(F, vec3(0.125, 0.130, 0.132), a_rhead * 0.75);
            rough = mix(rough, 0.38, a_rhead * 0.75);
        }

        if (quality >= 2)
        {
            vec3 n_micro = painted * (0.012 * fine.yzw + 0.015 * streak * T + 0.013 * drag * B)
                         + (T * a_grad.x + B * a_grad.y);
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

        float rub = max(max(guard, a_lip * 0.76), max(a_wear * 0.78, 0.43 * maintenance));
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
                vec3 ridge = (0.045 * lip_c + 0.070 * pit_c) * fine.yzw;
                n = normalize(n + ridge - n * dot(ridge, n));
            }
        }

        // Belly & seam grime traps
        float trap = max(a_seam * 0.55, dark_recess * 0.35);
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

        // Hull amber wingtip lights & forward-flank domed amber LED (r6/finish.glsl:78-88)
        if (plate.y > 457.0 && plate.x < 109.0 && multi_mask.g > 0.02)
        {
            emission = max(emission, multi_mask.g * multi_mask.g * vec3(2.3, 1.31, 0.53));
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
    // PROFILES 1, 2, 3: TROOP BAY, CARGO FLOOR, BENCH SEATS & WEBBING (id == 5, 7, 8)
    // =========================================================================
    float x = plate.x;
    float y = plate.y;
    float abrasion = pel_noise(p * vec3(21.0, 203.0, 180.0)) * pel_aa(130.0, px);
    float chalk    = pel_noise(p * vec3(12.0, 36.0, 27.0))   * pel_aa(28.0,  px);
    vec4 cloudLayer = pel_cloud3(p * 7.5);

    // Baseline satin alloy interior (pelican_bay / bay_floor / seat frame ribs)
    float bay_spec = clamp(0.055 + 0.075 * multi_mask.r, 0.032, 0.18);
    F = vec3(bay_spec) * vec3(0.96, 0.99, 1.05);
    rough = 0.475 + 0.036 * grain + 0.045 * cloudLayer.x;
    coatAmount = 0.14 * 0.31;
    albedo *= 1.0 + 0.10 * cloudLayer.x + 0.06 * grain + 0.05 * patches;

    if (profile == PELICAN_PROFILE_BAY_FLOOR && x > 181.0 && x < 348.0 && y > 403.0 &&
        (!has_local_pos || local_pos.z < 0.56))
    {
        // Worn anti-slip diamond-plate walkways flanking central floor catches (r6/coating.glsl:31-44)
        float margin = min(min(x - 183.0, 346.0 - x), min(y - 406.0, 506.0 - y));
        float track = has_local_pos
            ? (smoothstep(0.025, 0.046, abs(local_pos.y)) * (1.0 - smoothstep(0.30, 0.335, abs(local_pos.y))))
            : (smoothstep(5.0, 10.0, abs(x - 264.5)) * (1.0 - smoothstep(66.0, 74.0, abs(x - 264.5))));
        float pad = track * smoothstep(1.0, 2.0, margin) * (1.0 - smoothstep(487.0, 489.0, y));

        float grit_aa = pel_aa(194.0 * 0.35, px);
        vec2 uv0 = vec2(p.x + p.y, p.x - p.y) * 194.0;
        float grit = grit_aa > 0.005 ? sin(uv0.x) * sin(uv0.y) * grit_aa : 0.0;
        float rubbed = smoothstep(-0.19, 0.66, abrasion + 0.35 * chalk + 0.21 * grain);

        albedo *= 1.0 + 0.17 * abrasion + 0.12 * chalk;
        albedo = mix(albedo, vec3(0.018, 0.022, 0.024) * (1.0 + 0.32 * rubbed + 0.12 * grit), pad);
        F = mix(F, vec3(0.032), pad);
        rough = mix(rough, 0.817 - 0.173 * rubbed, pad);
        coatAmount *= 1.0 - pad;
        if (quality >= 2 && pad > 0.01 && grit_aa > 0.01)
        {
            vec3 dn_f = local_to_world * vec3(sin(uv0.x + uv0.y), sin(uv0.x - uv0.y), 0.0) * (pad * 0.056 * grit_aa);
            n = normalize(n + dn_f - n * dot(n, dn_f));
        }
        // Bright bare alloy latches beside central floor joint at (216, 495) and (313, 495)
        if (y > 489.0 && y < 502.0)
        {
            float dx_l = min(abs(x - 216.5), abs(x - 313.0));
            if (dx_l < 11.0)
            {
                float latch_well = 1.0 - smoothstep(7.5, 9.5, dx_l);
                float latch_bar  = (1.0 - smoothstep(5.5, 6.8, dx_l)) * (1.0 - smoothstep(1.2, 2.0, abs(y - 495.4)));
                albedo = mix(albedo, vec3(0.028, 0.031, 0.035), latch_well * 0.75);
                albedo = mix(albedo, vec3(0.185, 0.195, 0.198), latch_bar * 0.85);
                F = mix(F, vec3(0.163), latch_bar);
                rough = mix(rough, 0.371, latch_bar);
            }
        }
    }
    else if (profile == PELICAN_PROFILE_BAY_SEAT_NET && x > 17.0 && x < 91.0 && y > 145.0 && y < 244.0)
    {
        // Bench seat leather/canvas pads: stitched piping, center compression, gathers (r6/coating.glsl:45-59)
        vec2 xy = plate - vec2(54.0, y < 191.0 ? 169.0 : 216.5);
        vec2 u = abs(xy) - vec2(25.0, y < 191.0 ? 12.0 : 15.5);
        float edge = length(max(u, vec2(0.0))) + min(max(u.x, u.y), 0.0) - 4.0;

        float stitch_aa = 1.0 - smoothstep(0.25, 0.85, fw_px * 0.45);
        float thread = (1.0 - smoothstep(0.24, 0.54 + 0.35 * fw_px, abs(edge + 1.25)))
                     * smoothstep(-0.47, 0.10, cos((xy.x + xy.y) * 2.85)) * stitch_aa;
        float crease = exp(-abs(edge) * 0.242) * pel_noise(p * vec3(89.0, 28.0, 38.0)) * pel_aa(55.0, px);
        float lint_aa = 1.0 - smoothstep(0.18, 0.55, fw_px * 1.85);
        float lint = lint_aa > 0.005 ? sin(x * 11.7) * sin(y * 9.6) * lint_aa : 0.0;

        // Warm brown heavy leather/canvas base (calibrated to match r6/bay.py + coating.glsl)
        vec3 warm_seat = clamp(albedo * vec3(3.15, 3.04, 2.89), vec3(0.035, 0.028, 0.022), vec3(0.165, 0.138, 0.112));
        albedo = mix(warm_seat * (1.0 + 0.11 * lint + 0.28 * crease), vec3(0.087, 0.072, 0.052), thread);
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
                      + 0.022 * lint_aa * (T * cos(x * 11.7) + B * cos(y * 9.6))
                      + 0.12 * crease * B;
            n = normalize(n + dn_s - n * dot(n, dn_s));
        }
    }
    else if (profile == PELICAN_PROFILE_BAY_SEAT_NET && x > 250.0 && x < 343.0 && y > 100.0 && y < 398.0)
    {
        // Woven olive-drab cargo webbing (r6/coating.glsl:60-64)
        float weft_aa = 1.0 - smoothstep(0.20, 0.60, fw_px * 1.25);
        float weft = weft_aa > 0.005 ? sin(8.3 * x) * sin(6.2 * y) * weft_aa : 0.0;
        albedo *= 1.36 + 0.27 * weft;
        rough = 0.853 + 0.044 * weft;
        F = vec3(0.018);
        F90 = vec3(0.28);
        coatAmount = 0.0;
    }
    else if (profile == PELICAN_PROFILE_BAY && x > 160.0 && x < 252.0 && y < 62.0)
    {
        // Medkit red-cross cases (r6/coating.glsl:65-67)
        rough = 0.641 + 0.048 * grain;
        F = vec3(0.032);
        F90 = vec3(0.45);
        coatAmount = 0.05;
    }
    else
    {
        // Scuffed satin alloy on cabin ribs, forward bulkhead door, service racks & recessed lamps
        rough += 0.051 * abrasion;
        albedo *= 1.0 + 0.098 * abrasion + 0.11 * chalk;

        // Hazard threshold stripes (x in 9..111, y in 494..511): matte painted safety markings
        if (profile == PELICAN_PROFILE_BAY && x > 9.0 && x < 111.0 && y > 494.0)
        {
            rough = 0.62 + 0.04 * grain;
            F = vec3(0.033);
            coatAmount = 0.01;
        }
        // Overhead ceiling service rack metallic rails & recessed dark wells (369..493, 154..332)
        if (profile == PELICAN_PROFILE_BAY && x > 369.0 && x < 493.0 && y > 154.0 && y < 332.0)
        {
            float rack_lum = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
            float rail_m = smoothstep(0.04, 0.14, rack_lum);
            F = mix(vec3(0.035), vec3(0.145, 0.152, 0.156), rail_m);
            rough = mix(0.67, 0.39 + 0.04 * abrasion, rail_m);
        }

        // Overhead cabin ceiling lamp emission (preserves & warms Halo bay ceiling emitters)
        if (multi_mask.g > 0.01)
        {
            emission = max(emission, vec3(4.46, 4.32, 4.04) * multi_mask.g);
        }

        // Recessed side cabin diffuser lenses (10 lamps lining the ribs, r6/coating.glsl:73-79)
        if (profile == PELICAN_PROFILE_BAY && y > 261.0 && y < 285.0 && x > 21.0 && x < 87.0 &&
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

    pel_apply_coat(coatAmount, rough, F, F90);
    out_diffuse = max(albedo * ao, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_normal = normalize(n);
    out_roughness = clamp(rough, 0.115, 0.96);
    out_f0 = clamp(F, 0.0, 1.0);
    out_f90 = clamp(F90, 0.0, 1.0);
}

#endif // VEHICLE_PELICAN_GLSL
