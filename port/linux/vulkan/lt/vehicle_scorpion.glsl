// VEHICLE_SCORPION.GLSL
//
// M808B Scorpion Main Battle Tank R4 physically pure procedural PBR finish
// (faithful port of Astra's scorpion-study R4: surface.glsl, profile.glsl,
// band.glsl, guard.glsl, trim.glsl, wear.glsl, front.glsl, marks.glsl,
// lens.glsl, pads.glsl).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between:
//   - lt/material_draw.frag        (Mode 0 raster primary)
//   - lt/pt_eval_surface.glsl      (Mode 1/2 RT primary)
//   - lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT secondary bounce)
//
// Assigned family ID: XGPU_SCENERY_FAMILY_SCORPION = 13u
// Profiles (sc_prof):
//   0 (SCORPION_PROFILE_HULL)          : vehicles/scorpion/shaders/hull_reflective,
//                                        vehicles/scorpion/shaders/hull_non_reflective
//   1 (SCORPION_PROFILE_HULL_DARKENED) : vehicles/scorpion/shaders/hull_darkened
//   2 (SCORPION_PROFILE_HULL_DOUBLE)   : vehicles/scorpion/shaders/hull_double%
//   3 (SCORPION_PROFILE_HEADLIGHT)     : vehicles/scorpion/shaders/headlight
//   4 (SCORPION_PROFILE_TREAD)         : vehicles/scorpion/shaders/tread_left,
//                                        vehicles/scorpion/shaders/tread_right,
//                                        vehicles/scorpion/shaders/scorpion treads,
//                                        vehicles/scorpion/shaders/treads

#ifndef VEHICLE_SCORPION_GLSL
#define VEHICLE_SCORPION_GLSL

#define SCORPION_PROFILE_HULL           0
#define SCORPION_PROFILE_HULL_DARKENED  1
#define SCORPION_PROFILE_HULL_DOUBLE    2
#define SCORPION_PROFILE_HEADLIGHT      3
#define SCORPION_PROFILE_TREAD          4

float scorp_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

// Compute-safe edge-bevel / armor-crease estimator in [0, 1].
// Combines smooth-vs-flat normal roll (available on primary & secondary bounces)
// with screen-space curvature magnitude when differentials are provided.
float scorpion_edge_bevel(vec3 dpx, vec3 dpy, vec3 dnx, vec3 dny, vec3 geo_n, vec3 flat_n)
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

// Compute-safe unit U/V tangent basis from position/UV differentials (for raster
// and RT primary paths where explicit tangent vectors are not already orthogonal).
void scorpion_tangent_basis(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Exact hash3 / noise / hash / cloud3 from Astra's R4 portrait.comp.
vec3 scorp_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float scorp_noise(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    const vec3 u = vec3(1.0, 0.0, 0.0);
    const vec3 v = vec3(0.0, 1.0, 0.0);
    const vec3 w = vec3(0.0, 0.0, 1.0);
    return mix(
        mix(mix(scorp_hash3(i).x,         scorp_hash3(i + u).x,         t.x),
            mix(scorp_hash3(i + v).x,     scorp_hash3(i + u + v).x,     t.x), t.y),
        mix(mix(scorp_hash3(i + w).x,     scorp_hash3(i + u + w).x,     t.x),
            mix(scorp_hash3(i + v + w).x, scorp_hash3(i + u + v + w).x, t.x), t.y),
        t.z) - 0.5;
}

float scorp_hash_cell(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 scorp_cloud3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(
        scorp_hash_cell(i),
        scorp_hash_cell(i + ivec3(0, 1, 0)),
        scorp_hash_cell(i + ivec3(0, 0, 1)),
        scorp_hash_cell(i + ivec3(0, 1, 1)));
    vec4 b = vec4(
        scorp_hash_cell(i + ivec3(1, 0, 0)),
        scorp_hash_cell(i + ivec3(1, 1, 0)),
        scorp_hash_cell(i + ivec3(1, 0, 1)),
        scorp_hash_cell(i + ivec3(1, 1, 1)));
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

// Exact R4 side-strip geometry profile in 512x512 atlas texel space (profile.glsl).
// Returns vec4(height, bore_or_socket_dist, latch_sdf, seam_dist).
vec4 scorp_trim_metric(vec2 st)
{
    float x = st.x;
    float y = st.y;
    float bore = length(vec2(
        x - 425.0,
        min(abs(y - 353.0), min(abs(y - 366.4), abs(y - 380.0)))));
    float socket = length(vec2(
        x - 414.5,
        min(min(abs(y - 330.0), abs(y - 350.0)),
            min(min(abs(y - 365.5), abs(y - 380.0)),
                min(abs(y - 400.0), abs(y - 435.0))))));
    vec2 k = abs(st - vec2(415.3, 447.0)) - vec2(2.03, 4.97);
    float latch = length(max(k, vec2(0.0))) + min(max(k.x, k.y), 0.0) - 0.82;
    float seam = abs(x - 414.5);
    float channel = smoothstep(281.0, 288.0, y) * (1.0 - smoothstep(458.0, 464.0, y));
    float h = (-0.0036 * (1.0 - smoothstep(0.31, 1.14, seam))
               + 0.00092 * (1.0 - smoothstep(0.15, 0.64, abs(seam - 1.52)))) * channel;
    float cap = 0.0062 * (1.0 - smoothstep(-0.56, 0.22, latch))
              - 0.0016 * (1.0 - smoothstep(0.22, 0.61, abs(y - 447.0)))
                       * (1.0 - smoothstep(2.34, 2.86, abs(x - 415.3)));
    h = h * smoothstep(-0.7, 0.22, latch) + cap;
    float r = min(bore, socket);
    h = mix(0.0021 - 0.0079 * (1.0 - smoothstep(0.74, 1.19, r)), h, smoothstep(1.41, 2.03, r));
    h *= smoothstep(409.0, 411.0, x) * (1.0 - smoothstep(428.0, 430.0, x));
    return vec4(h, r, latch, seam);
}

// Analytic superellipse radial metric matching pads.py (exp_p = 0.53) and
// make.py::tread (exp_p = 0.52). Equals k on scaled outline k (<= 1.0 inside pad).
float scorp_superellipse_k(vec2 d, vec2 rad, float shear, float exp_p, float inv_exp_p)
{
    float by = abs(d.y) / max(rad.y, 1.0e-5);
    float ax = abs(d.x - shear * d.y) / max(rad.x, 1.0e-5);
    return pow(pow(ax, inv_exp_p) + pow(by, inv_exp_p), exp_p);
}

// Exact mounted spare-pad footprint test matching pads.py (exp_p = 0.53).
// Returns mask in [0, 1] for raised spare track pad (id == 3) vs rack backplate (id == 0).
float scorp_mounted_pad_mask(vec2 tex, out float is_central)
{
    const float EP = 0.53;
    const float IEP = 1.0 / 0.53;
    float best_k = 10.0;
    is_central = 0.0;

    if (tex.y > 137.0)
    {
        // Upper front glacis rack: 6 rows x 2 pads
        const float xs[6] = float[6](89.5, 103.5, 117.0, 134.9, 148.5, 162.5);
        for (int i = 0; i < 6; i++)
        {
            float k0 = scorp_superellipse_k(tex - vec2(xs[i], 169.88), vec2(3.71, 5.90), 0.0, EP, IEP);
            if (k0 < best_k)
            {
                best_k = k0;
                is_central = 1.0;
            }
            float k1 = scorp_superellipse_k(tex - vec2(xs[i] + 1.1, 150.0), vec2(3.77, 4.92), -0.53, EP, IEP);
            if (k1 < best_k)
            {
                best_k = k1;
                is_central = 0.0;
            }
        }
    }
    else
    {
        // Hull side racks: 3 rows x 3 pads
        const float ys[3] = float[3](17.95, 30.62, 43.56);
        for (int i = 0; i < 3; i++)
        {
            float k0 = scorp_superellipse_k(tex - vec2(146.4, ys[i]), vec2(12.62, 2.88), 0.0, EP, IEP);
            if (k0 < best_k)
            {
                best_k = k0;
                is_central = 1.0;
            }
            float k1 = scorp_superellipse_k(tex - vec2(119.2, ys[i]), vec2(5.34, 3.81), 0.77, EP, IEP);
            if (k1 < best_k)
            {
                best_k = k1;
                is_central = 0.0;
            }
            float k2 = scorp_superellipse_k(tex - vec2(173.0, ys[i]), vec2(5.34, 3.81), -0.77, EP, IEP);
            if (k2 < best_k)
            {
                best_k = k2;
                is_central = 0.0;
            }
        }
    }
    return 1.0 - smoothstep(1.04, 1.15, best_k);
}

// Exact repeating 6-pad tread footprint test matching make.py::tread (exp_p = 0.52).
// Scroll-safe: depends strictly on fract(uv.x * 6.0) and fract(uv.y * 2.0).
// Returns raised pad mask in [0, 1] and outputs central-vs-end flag + analytic rim gradient.
float scorp_tread_pad_eval(vec2 uv, out float is_central, out vec2 pad_grad_uv)
{
    const float EP = 0.52;
    const float IEP = 1.0 / 0.52;
    const float PERIOD = 128.0 / 6.0; // 21.333333
    float rx = fract(uv.x * 6.0) * PERIOD;
    float vy = fract(uv.y * 2.0) * 128.0;

    float d0x = mod(rx - 7.0 + 0.5 * PERIOD, PERIOD) - 0.5 * PERIOD;
    float d1x = mod(rx - 10.0 + 0.5 * PERIOD, PERIOD) - 0.5 * PERIOD;
    vec2 d0 = vec2(d0x, vy - 64.0);
    vec2 d1 = vec2(d1x, vy - 15.0);
    vec2 d2 = vec2(d1x, vy - 111.0);

    float k0 = scorp_superellipse_k(d0, vec2(5.1, 26.8), 0.0,   EP, IEP);
    float k1 = scorp_superellipse_k(d1, vec2(6.2, 7.2),  -0.52, EP, IEP);
    float k2 = scorp_superellipse_k(d2, vec2(6.2, 7.2),   0.52, EP, IEP);

    float best_k = k0;
    vec2 best_d = d0;
    vec2 best_rad = vec2(5.1, 26.8);
    float best_sh = 0.0;
    is_central = 1.0;

    if (k1 < best_k)
    {
        best_k = k1;
        best_d = d1;
        best_rad = vec2(6.2, 7.2);
        best_sh = -0.52;
        is_central = 0.0;
    }
    if (k2 < best_k)
    {
        best_k = k2;
        best_d = d2;
        best_rad = vec2(6.2, 7.2);
        best_sh = 0.52;
        is_central = 0.0;
    }

    float rim = (1.0 - smoothstep(0.84, 1.13, best_k)) * smoothstep(0.76, 1.02, best_k);
    vec2 q = vec2((best_d.x - best_sh * best_d.y) / best_rad.x, best_d.y / best_rad.y);
    float qlen = max(length(q), 1.0e-4);
    pad_grad_uv = (q / qlen) * rim;

    return 1.0 - smoothstep(1.02, 1.13, best_k);
}

// Helper: Astra's R3/R4 raised track pad shading (used for both mounted spare pads
// id == 3 and repeating tread grouser pads id == 2, plus tread belt id == 1).
void scorp_eval_pad_or_tread(
    int quality,
    bool is_mounted_spare,
    float raised_pad,
    float central,
    vec2 pad_grad_uv,
    vec3 p,
    vec2 uv,
    vec3 color,
    float luma,
    float dust,
    float erode,
    float variation,
    float grain,
    vec4 broad,
    vec4 patina,
    vec4 flakes,
    vec4 pores,
    vec3 T_work,
    vec3 B_work,
    inout vec3 albedo,
    inout vec3 F,
    inout float rough,
    inout vec3 n_work)
{
    float treadPhase = floor(6.0 * uv.x);
    float roll = scorp_hash3(vec3(treadPhase, sign(p.y + 1.0e-6), sign(p.x + 1.0e-6))).x;
    float chip = smoothstep(0.58, 0.95, flakes.x + 0.34 * patina.x + 0.18 * grain);

    vec3 rubber = vec3(0.013, 0.014, 0.016) * (0.88 + variation + 0.08 * roll);
    vec3 plateColor = mix(
        vec3(0.049, 0.047, 0.041),
        vec3(0.14, 0.13, 0.112),
        0.54 * roll + 0.27 * central + 0.19 * erode);
    plateColor *= 1.0 + 0.19 * broad.x + 0.14 * flakes.x + 0.066 * pores.x;

    float worn = smoothstep(0.13, 0.46, luma + 0.067 * flakes.x + 0.061 * pores.x);
    float polished = mix(0.39, 0.88, 1.0 - central) * worn;

    vec3 base_albedo = mix(rubber, plateColor, raised_pad * (0.61 + 0.39 * worn));
    base_albedo = mix(base_albedo, vec3(0.113, 0.078, 0.045), dust * (0.32 + 0.18 * chip));
    vec3 base_F = mix(vec3(0.015), vec3(0.117, 0.114, 0.106), raised_pad * (0.23 + 0.68 * polished));
    float base_rough = mix(0.805, 0.587 - 0.185 * polished, raised_pad) + 0.043 * flakes.x;

    // Belt branch (id == 1): repeating bars and rivet dots between the 6 pads.
    vec3 belt_albedo = base_albedo;
    vec3 belt_F = base_F;
    float belt_rough = base_rough;
    if (!is_mounted_spare && raised_pad < 0.999)
    {
        float vy = fract(uv.y * 2.0) * 128.0;
        float across = abs(vy - 64.0);
        float repeatX = fract(uv.x * 6.0) * 21.333333;
        float under = 1.0 - smoothstep(0.64, 1.23, abs(repeatX - 17.75));
        float endZone = 1.0 - smoothstep(1.71, 2.63, abs(across - 33.0));
        float dots = 1.0 - smoothstep(0.79, 1.28, length(vec2(repeatX - 3.7, across - 32.0)));
        float bar = under * (1.0 - smoothstep(18.0, 22.0, across));
        float band = max(max(bar, dots), smoothstep(0.10, 0.27, luma) * 0.64);
        float edgeLight = 1.0 - smoothstep(0.04, 0.58, abs(repeatX - 17.2));
        belt_albedo = mix(belt_albedo, vec3(0.096, 0.078, 0.046) * (1.0 + 0.24 * flakes.x + 0.42 * roll), band);
        belt_albedo *= 0.83 + 0.22 * edgeLight + 0.28 * endZone + 0.17 * pores.x;
        belt_F = mix(belt_F, vec3(0.074, 0.068, 0.056), band * 0.91);
        belt_rough = mix(belt_rough, 0.55, band);
    }

    // Raised pad branch (id == 2 / id == 3): witness wear, fade, chips.
    vec3 pad_albedo = base_albedo;
    vec3 pad_F = base_F;
    float pad_rough = base_rough;
    if (raised_pad > 0.001)
    {
        float witness = smoothstep(0.24, 0.53, pores.x * 0.34 + patina.x * 0.47 + flakes.x * 0.46 + 0.22 * broad.x);
        float fade = mix(0.74, 1.02, smoothstep(0.07, 0.42, luma));
        pad_albedo *= fade * (1.0 - 0.39 * witness);
        pad_albedo += vec3(0.15, 0.11, 0.064) * (0.51 * chip + 0.07 * erode);
        pad_F *= 0.71 + 0.24 * erode;
        pad_rough += 0.052 * witness;
    }

    float pad_blend = is_mounted_spare ? raised_pad : raised_pad;
    if (is_mounted_spare)
    {
        albedo = mix(albedo, pad_albedo, pad_blend);
        F = mix(F, pad_F, pad_blend);
        rough = mix(rough, pad_rough, pad_blend);
    }
    else
    {
        albedo = mix(belt_albedo, pad_albedo, pad_blend);
        F = mix(belt_F, pad_F, pad_blend);
        rough = mix(belt_rough, pad_rough, pad_blend);
    }

    if (quality >= 2)
    {
        vec3 ridges = 0.028 * pores.yzw + 0.037 * flakes.yzw + 0.014 * patina.yzw;
        if (!is_mounted_spare)
            ridges += (T_work * pad_grad_uv.x + B_work * pad_grad_uv.y) * 0.28;
        float w_n = is_mounted_spare ? pad_blend : 1.0;
        vec3 proj = ridges - n_work * dot(ridges, n_work);
        float plen = length(proj);
        if (plen > 1.0e-6)
            proj *= min(1.0, 0.48 / plen);
        n_work = normalize(n_work - proj * w_n);
    }
}

// Unified Scorpion R4 PBR evaluator.
void scorpion_pbr_eval(
    int quality,
    int profile,
    bool has_obj_space,
    vec3 p_local,
    vec3 ng_local,
    mat3 obj_to_world,
    vec3 geo_n,
    vec3 T_world,
    vec3 B_world,
    vec2 uv,
    vec3 base_srgb,
    vec3 multi_rgb,
    vec3 in_emission,
    float bevel,
    out vec3 out_diffuse,
    out vec3 out_emission,
    out vec3 out_normal,
    out float out_roughness,
    out vec3 out_f0,
    out vec3 out_f90)
{
    vec3 color = clamp(base_srgb, 0.0, 1.0);
    vec3 mask = clamp(multi_rgb, 0.0, 1.0);
    float reflectance = mask.r;
    vec2 tex = fract(uv) * 512.0;

    // Build orthonormal object<->world rotation so all procedural slopes and
    // normals stay strictly invariant to vehicle orientation and slope.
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

    vec3 n_work = has_obj_space ? normalize(rot_w2o * geo_n) : normalize(geo_n);
    vec3 ng = normalize(ng_local);
    vec3 T_work = has_obj_space ? (rot_w2o * T_world) : T_world;
    vec3 B_work = has_obj_space ? (rot_w2o * B_world) : B_world;
    T_work = T_work - n_work * dot(n_work, T_work);
    B_work = B_work - n_work * dot(n_work, B_work);
    T_work = (dot(T_work, T_work) > 1.0e-10) ? normalize(T_work) : vec3(1.0, 0.0, 0.0);
    B_work = (dot(B_work, B_work) > 1.0e-10) ? normalize(B_work) : vec3(0.0, 1.0, 0.0);

    vec3 p = p_local;

    // Baseline physical conversion before R4 finish layers.
    vec3 albedo = pow(color, vec3(2.2));
    float rough = 0.55 - 0.16 * reflectance;
    vec3 F = vec3(0.022 + 0.026 * reflectance);
    vec3 emission = max(in_emission, vec3(0.0));

    // Shared multi-scale 3D noise fields (exact R4 frequencies & warps).
    vec4 broad = scorp_cloud3(p * 13.0);
    vec4 patina = scorp_cloud3(p * 42.0 + 0.16 * broad.x);
    vec4 flakes = scorp_cloud3(p * 240.0 + 0.24 * patina.x);
    vec4 pores = (quality >= 2) ? scorp_cloud3(p * 619.0) : vec4(0.0);
    float grain = (quality >= 2) ? scorp_noise(p * 1590.0) : 0.0;

    float luma = dot(color, vec3(0.27, 0.62, 0.11));
    float rust = smoothstep(0.043, 0.148, color.r - color.g);

    // Height proxy when Mode 0 raster lacks object-space root transform.
    float p_z_eff = p.z;
    if (!has_obj_space)
    {
        if (profile == SCORPION_PROFILE_TREAD)
            p_z_eff = 0.18;
        else if (profile != SCORPION_PROFILE_HULL_DOUBLE && tex.y >= 179.3 && tex.y <= 231.6 && tex.x <= 230.0)
            p_z_eff = mix(0.29, 0.08, clamp((tex.y - 179.3) * (1.0 / 52.3), 0.0, 1.0));
        else if (tex.x >= 389.0 && tex.y >= 250.0)
            p_z_eff = 0.36;
        else
            p_z_eff = mix(0.42, 0.85, clamp(ng.z * 0.5 + 0.5, 0.0, 1.0));
    }

    float dust = scorp_sat(0.49 - 0.79 * p_z_eff + 0.17 * broad.x + 0.11 * patina.x);
    float erode = smoothstep(0.37, 0.79, flakes.x + 0.31 * patina.x + 0.47 * pores.x);
    float edge = smoothstep(0.18, 0.71, bevel + 0.19 * patina.x + 0.22 * flakes.x + 0.095 * grain);
    float variation = 0.072 * patina.x + 0.048 * flakes.x + 0.032 * pores.x + 0.043 * grain;

    if (profile == SCORPION_PROFILE_TREAD)
    {
        // Repeating 6-pad tank treads (belt id==1 + raised superellipse pads id==2).
        float central = 0.0;
        vec2 pad_grad_uv = vec2(0.0);
        float raised_pad = scorp_tread_pad_eval(uv, central, pad_grad_uv);
        scorp_eval_pad_or_tread(
            quality, false, raised_pad, central, pad_grad_uv,
            p, uv, color, luma, dust, erode, variation, grain,
            broad, patina, flakes, pores, T_work, B_work,
            albedo, F, rough, n_work);
    }
    else
    {
        // Scorpion body / hull / turret / cannon / headlight (id == 0, plus mounted pads id == 3).
        float side = has_obj_space ? abs(p.y) : 0.65;
        float x = has_obj_space ? p.x : 0.5;
        float upper = smoothstep(0.265, 0.398, p_z_eff);
        float shoulder = has_obj_space ? (smoothstep(0.46, 0.59, side) * upper) : (0.55 * upper);

        float shade = 1.0 - smoothstep(0.062, 0.178, luma);
        float green = smoothstep(0.013, 0.072, color.g - color.b);
        float keep = smoothstep(0.09, 0.18, luma + 0.021 * pores.x + 0.031 * flakes.x);
        float coating = scorp_sat(0.24 + 0.69 * green + 0.63 * shoulder) * (1.0 - 0.84 * rust) * keep;
        float paintedLabel = step(tex.x, 304.0) * step(151.0, tex.x) * step(376.0, tex.y) * step(tex.y, 429.0);
        coating *= mix(1.0, smoothstep(0.064, 0.20, luma), paintedLabel);

        float handle = step(467.0, tex.x) * step(tex.y, 205.0) * step(180.0, tex.y);
        float cover = step(468.3, tex.x) * step(42.0, tex.y) * step(tex.y, 111.0);
        float stowed = step(107.0, tex.x) * step(tex.x, 182.0) * step(10.0, tex.y) * step(tex.y, 50.0);
        stowed = clamp(stowed + step(82.0, tex.x) * step(tex.x, 174.0) * step(139.0, tex.y) * step(tex.y, 178.5), 0.0, 1.0);
        if (profile != SCORPION_PROFILE_HULL)
            stowed = 0.0;

        float recess = shade * (1.0 - 0.75 * handle);
        float metal = max(max(handle, cover), stowed);
        metal = max(metal, (1.0 - coating) * smoothstep(0.30, 0.65, reflectance) * (1.0 - shade));
        coating *= 1.0 - metal;

        // Olive armor enamel with satin highlight and muted broad patina.
        vec3 olive = vec3(0.061, 0.067, 0.037) * (0.92 + 0.107 * broad.x + variation);
        olive *= mix(0.46, 1.28, smoothstep(0.08, 0.52, luma));
        vec3 intact = mix(albedo * 0.82, olive, coating * 0.81);
        intact *= 1.0 - 0.39 * recess;

        // Gunmetal / dark iron for cannon barrel, vents, rear engine grilles, handles, covers.
        vec3 iron = vec3(0.041, 0.047, 0.052) * (0.90 + 0.17 * patina.x + variation);
        iron *= mix(0.42, 1.6, smoothstep(0.10, 0.48, luma));
        intact = mix(intact, iron, metal * 0.86);

        float damage = smoothstep(0.36, 0.75, bevel * 0.64 + 0.28 * flakes.x + 0.22 * pores.x + 0.22 * patina.x);
        float exposed = scorp_sat(0.18 * edge + 0.45 * damage) * (1.0 - 0.58 * shade);
        float damp = smoothstep(0.10, 0.38, reflectance);

        albedo = mix(intact, vec3(0.126, 0.124, 0.109) * (1.0 + variation), exposed);
        F = mix(vec3(0.022, 0.023, 0.021), vec3(0.092, 0.104, 0.112), metal * 0.90) * (1.0 - 0.57 * recess);
        F = mix(F, vec3(0.128, 0.129, 0.127), exposed * 0.69);
        rough = mix(0.63 - 0.094 * damp, 0.491 - 0.049 * damp, metal) + 0.024 * flakes.x + 0.038 * broad.x;
        rough = mix(rough, 0.63, exposed);
        rough = mix(rough, 0.77, recess);

        // Ochre soil / mud band (exclude upper driver roll-cage hull_double%).
        float band = (profile != SCORPION_PROFILE_HULL_DOUBLE)
            ? (step(179.3, tex.y) * step(tex.y, 231.6) * step(tex.x, 230.0))
            : 0.0;
        float baseStroke = smoothstep(0.15, 0.39, luma + 0.053 * flakes.x + 0.018 * grain);
        float mudField = 0.30 * rust + 0.38 * dust + 0.23 * baseStroke + 0.12 * patina.x + 0.094 * flakes.x + 0.067 * broad.x;
        float dirt = smoothstep(0.195, 0.50, mudField) * scorp_sat(0.32 * rust + 0.38 * dust + 0.21 * shoulder);
        dirt *= 1.0 - metal;
        vec3 ochre = mix(vec3(0.067, 0.039, 0.023), vec3(0.152, 0.099, 0.058), baseStroke)
                   * (0.91 + 0.20 * flakes.x + 0.10 * pores.x);
        albedo = mix(albedo, ochre, dirt);
        rough = mix(rough, 0.845, dirt);
        F = mix(F, vec3(0.015), dirt);

        vec3 grainSlope = 0.014 * pores.yzw + 0.008 * flakes.yzw;
        if (band > 0.5)
        {
            // R4 band.glsl: continuous object-space dried mud crust & raised lip over dark rubber skirts.
            vec4 drift = scorp_cloud3(p * vec3(26.0, 32.0, 49.0) + 0.25 * broad.x);
            vec4 lump = scorp_cloud3(p * 111.0 + 0.34 * drift.x);
            vec4 grit = (quality >= 2) ? scorp_cloud3(p * 445.0 + 0.31 * flakes.x) : vec4(0.0);
            float pooled = 0.44 * luma + 0.15 * rust + 0.71 * dust + 0.07 * baseStroke;
            float bank = pooled + 0.080 * drift.x + 0.123 * lump.x + 0.102 * flakes.x
                       + 0.08 * grit.x + 0.059 * pores.x + 0.035 * grain;
            float wash = smoothstep(0.139, 0.52, bank);
            float crust = smoothstep(0.446, 0.545, bank);
            float ridge = 1.0 - smoothstep(0.0, 0.062, abs(bank - 0.49));
            float sand = smoothstep(0.51, 0.64, grit.x + 0.38 * pores.x + 0.18 * grain) * wash;
            vec3 rubber = vec3(0.014, 0.015, 0.016) * (0.95 + 0.19 * patina.x + 0.11 * flakes.x + 0.055 * pores.x);
            vec3 soil = vec3(0.104, 0.063, 0.035) * (1.0 + 0.16 * drift.x + 0.22 * lump.x + 0.19 * grit.x + 0.115 * pores.x + 0.12 * grain);
            albedo = mix(rubber, soil, 0.14 * wash + 0.49 * crust + 0.20 * sand);
            albedo *= (1.0 - 0.45 * smoothstep(0.145, 0.294, p_z_eff)) * (1.0 - 0.24 * ridge * (1.0 - crust));
            F = mix(vec3(0.024, 0.025, 0.026), vec3(0.014), wash);
            rough = mix(0.737, 0.884, crust) + 0.05 * grit.x + 0.042 * wash;
            if (quality >= 2)
            {
                vec3 edgeSlope = 0.15 * lump.yzw + 0.25 * flakes.yzw + 0.32 * grit.yzw + 0.18 * pores.yzw;
                grainSlope = 0.021 * pores.yzw + ridge * edgeSlope
                           + crust * (0.092 * grit.yzw + 0.06 * pores.yzw + 0.053 * lump.yzw);
            }
        }
        if (quality >= 2)
        {
            vec3 gproj = grainSlope - n_work * dot(grainSlope, n_work);
            float glen = length(gproj);
            if (glen > 1.0e-6)
                gproj *= min(1.0, 0.55 / glen);
            n_work = normalize(n_work - gproj);
        }

        // Emissive accents from multipurpose green channel (turret/hull marker lights),
        // preserving any stronger engine-authored emission.
        vec3 r4_em = vec3(0.92, 0.78, 0.51) * smoothstep(0.23, 0.88, mask.g) * 0.38;
        emission = max(emission, r4_em);

        // R3/R4 wear.glsl: object-space breakup on vertical & sloping armor faces.
        float vertical = 1.0 - smoothstep(0.58, 0.949, abs(ng.z));
        float underLip = 1.0 - smoothstep(0.48, 0.60, p_z_eff);
        float skirt = has_obj_space ? smoothstep(0.77, 0.946, side) : (0.5 * vertical);
        float baseFace = smoothstep(0.214, 0.315, p_z_eff) * (1.0 - smoothstep(0.62, 0.865, p_z_eff));
        float flank = max(vertical * baseFace, skirt * underLip);
        float apron = has_obj_space
            ? (smoothstep(1.04, 1.21, p.x) * (1.0 - smoothstep(0.34, 0.49, side)) * underLip)
            : 0.0;
        float wind = smoothstep(0.49, 0.863, p_z_eff) * vertical * green;
        float repaint = max(max(flank, apron), wind * 0.72) * (1.0 - stowed) * (1.0 - cover) * (1.0 - handle) * (1.0 - band);

        vec4 speck = (quality >= 2) ? scorp_cloud3(p * 460.0 + 0.21 * flakes.x) : vec4(0.0);
        if (repaint > 0.001)
        {
            float blendGuide = smoothstep(0.063, 0.224, luma);
            float field = patina.x * 0.112 + flakes.x * 0.147 + speck.x * 0.112 + pores.x * 0.078 + grain * 0.060;
            float primer = smoothstep(0.428, 0.497, luma + 0.038 * bevel + field);
            float clay = smoothstep(0.279, 0.395, 0.45 * rust + 0.48 * luma + 0.34 * dust + field);
            float scrape = smoothstep(0.490, 0.655, 0.40 * bevel + 0.17 * erode + 0.21 * patina.x + 0.42 * speck.x + 0.32 * flakes.x);
            vec3 greenCoat = vec3(0.058, 0.064, 0.036) * (0.87 + 0.11 * broad.x + 0.054 * patina.x + 0.058 * flakes.x + 0.062 * speck.x);
            greenCoat *= mix(0.29, 1.12, blendGuide);
            vec3 primerTint = vec3(0.133, 0.122, 0.091) * (1.0 + 0.18 * speck.x + 0.24 * pores.x + 0.13 * patina.x);
            vec3 soilTint = vec3(0.104, 0.063, 0.032) * (0.91 + 0.25 * patina.x + 0.18 * flakes.x + 0.19 * pores.x);
            vec3 pigment = mix(greenCoat, primerTint, scorp_sat(0.74 * primer + 0.64 * scrape));
            float lowerSoil = clay * max(0.26 * rust, smoothstep(0.474, 0.738, 1.0 - p_z_eff));
            lowerSoil *= mix(0.26, 0.85, skirt);
            pigment = mix(pigment, soilTint, lowerSoil);
            float protect = smoothstep(0.038, 0.143, luma) * (1.0 - metal * 0.73);
            float applyPaint = repaint * 0.81 * protect;
            albedo = mix(albedo, pigment, applyPaint);
            F = mix(F, vec3(0.020, 0.021, 0.019) + 0.042 * scrape, applyPaint);
            rough = mix(rough, 0.563 + 0.10 * lowerSoil + 0.043 * speck.x + 0.064 * primer, applyPaint);
            if (quality >= 2)
            {
                vec3 spotSlope = applyPaint * (0.015 + 0.031 * primer + 0.027 * lowerSoil) * speck.yzw;
                n_work = normalize(n_work - (spotSlope - n_work * dot(spotSlope, n_work)));
            }
        }

        // R4 guard.glsl: narrow nose return & fender skirt enamel/primer/bare-steel/mud breakup.
        float guard = step(389.0, tex.x) * step(250.0, tex.y) * (1.0 - band);
        float skirtWeight = 0.0;
        if (has_obj_space)
        {
            guard *= smoothstep(0.418, 0.448, side);
            float lip = smoothstep(1.22, 1.55, x) * smoothstep(0.265, 0.343, p.z);
            float lower = max(smoothstep(0.952, 0.996, side), 1.0 - smoothstep(0.35, 0.435, p.z));
            skirtWeight = guard * max(lip, lower);
        }
        else
        {
            skirtWeight = guard * (1.0 - smoothstep(0.55, 0.90, abs(ng.z))) * 0.72;
        }
        if (skirtWeight > 0.001)
        {
            vec4 rake = scorp_cloud3(p * vec3(58.0, 78.0, 141.0) + 0.31 * patina.x);
            vec4 oxide = scorp_cloud3(p * 158.0 + 0.26 * rake.x);
            vec4 grit = (quality >= 2) ? scorp_cloud3(p * 794.0 + 0.26 * flakes.x) : vec4(0.0);
            float breakUp = 0.082 * rake.x + 0.092 * oxide.x + 0.116 * flakes.x
                          + 0.086 * speck.x + 0.055 * grit.x + 0.045 * grain;
            float sourceTint = smoothstep(0.165, 0.545, luma);
            float rubbed = 0.0;
            if (has_obj_space)
            {
                float lipDist = min(abs(p.z - 0.348), abs(p.z - 0.386));
                rubbed = (1.0 - smoothstep(0.0008, 0.006, lipDist)) * smoothstep(1.64, 1.68, x);
            }
            float exposedEdge = scorp_sat(0.63 * bevel + 0.37 * rubbed);
            float gfield = 0.36 * sourceTint + 0.056 * rust + 0.074 * exposedEdge + breakUp;
            float chipped = smoothstep(0.236, 0.287, gfield);
            float ledge = 1.0 - smoothstep(0.0, 0.038, abs(gfield - 0.263));
            float bare = smoothstep(0.382, 0.452, gfield + 0.056 * exposedEdge);
            float lowerGrime = 1.0 - smoothstep(0.257, 0.42, p_z_eff);
            float deposit = smoothstep(0.218, 0.30, 0.17 * rust + 0.212 * lowerGrime + 0.046 * patina.x + breakUp + 0.02 * broad.x);
            vec3 enamel = vec3(0.055, 0.062, 0.035) * (0.86 + 0.31 * sourceTint + 0.16 * broad.x + 0.081 * oxide.x + 0.07 * rake.x + 0.06 * speck.x);
            vec3 undercoat = vec3(0.135, 0.108, 0.072) * (1.0 + 0.15 * speck.x + 0.16 * oxide.x + 0.12 * grit.x);
            vec3 coat = mix(enamel, undercoat, chipped);
            coat = mix(coat, vec3(0.164, 0.154, 0.135) * (0.97 + 0.20 * grit.x), bare);
            coat = mix(coat, vec3(0.102, 0.052, 0.024) * (0.97 + 0.21 * oxide.x + 0.21 * grit.x), deposit * 0.77);
            coat *= 1.0 - 0.155 * ledge * chipped;
            float glint = bare * (1.0 - deposit);
            float weight = skirtWeight * 0.96;
            albedo = mix(albedo, coat, weight);
            rough = mix(rough, mix(0.542 + 0.065 * chipped - 0.184 * glint + 0.049 * rake.x, 0.831, deposit), weight);
            F = mix(F, mix(vec3(0.031), vec3(0.127, 0.123, 0.12), glint) * (1.0 - 0.48 * deposit), weight);
            if (quality >= 2)
            {
                vec3 grainDir = 0.12 * oxide.yzw + 0.248 * flakes.yzw + 0.292 * speck.yzw + 0.222 * grit.yzw;
                vec3 slope = -0.33 * ledge * grainDir + 0.128 * deposit * grainDir + 0.022 * grit.yzw;
                vec3 sproj = slope - n_work * dot(n_work, slope);
                float slen = length(sproj);
                if (slen > 1.0e-6)
                    sproj *= min(1.0, 0.55 / slen);
                n_work = normalize(n_work - weight * sproj);
            }
        }

        // Stowed spare track pad racks (backplate id==0 + raised 3D spare pads id==3).
        if (stowed > 0.5)
        {
            float rivet = smoothstep(0.10, 0.39, luma + 0.079 * pores.x + 0.118 * flakes.x);
            vec3 backplate = vec3(0.013, 0.013, 0.014) * (1.0 + 0.26 * flakes.x + 0.21 * broad.x);
            albedo = mix(backplate, vec3(0.093, 0.078, 0.056), rivet * 0.87);
            F = mix(vec3(0.014), vec3(0.068, 0.056, 0.053), rivet * 0.57);
            rough = 0.653 - 0.081 * rivet + 0.048 * patina.x;

            float pad_central = 0.0;
            float pad_mask = scorp_mounted_pad_mask(tex, pad_central);
            if (pad_mask > 0.001)
            {
                scorp_eval_pad_or_tread(
                    quality, true, pad_mask, pad_central, vec2(0.0),
                    p, uv, color, luma, dust, erode, variation, grain,
                    broad, patina, flakes, pores, T_work, B_work,
                    albedo, F, rough, n_work);
            }
        }

        // Front silkscreened cover plate and folded lip return (front.glsl).
        if (cover > 0.5)
        {
            float turn = smoothstep(99.88, 100.34, tex.y);
            float fold = 1.0 - smoothstep(0.09, 0.67, abs(tex.y - 100.0));
            float sideLip = 1.0 - smoothstep(0.16, 0.85, abs(abs(tex.x - 489.0) - 19.06));
            float burnish = smoothstep(0.27, 0.63, 0.35 * flakes.x + 0.43 * pores.x + 0.21 * patina.x + 0.24 * grain);
            float wearEdge = sideLip + 0.59 * fold + smoothstep(107.9, 109.71, tex.y);
            float nick = scorp_sat(0.29 * burnish + wearEdge * (0.51 + 0.49 * burnish));
            vec3 enamel = vec3(0.045, 0.050, 0.056) * (0.91 + 0.22 * broad.x + 0.14 * patina.x + variation);
            vec3 returnColor = vec3(0.027, 0.029, 0.031) * (0.96 + 0.091 * broad.x + 0.086 * patina.x + 0.115 * flakes.x + 0.084 * pores.x);
            vec3 wornSteel = vec3(0.144, 0.134, 0.114) * (1.0 + 0.13 * flakes.x + 0.11 * grain);
            albedo = mix(mix(enamel, returnColor, turn), wornSteel, nick);
            albedo *= 1.0 - 0.43 * fold;
            F = mix(vec3(0.048, 0.05, 0.053), vec3(0.029), turn) + vec3(0.027) * nick;
            rough = 0.502 + 0.156 * turn + 0.046 * fold + 0.031 * patina.x - 0.057 * sideLip;
        }

        // R4 side strip relief (trim.glsl + profile.glsl): recessed channel, 3 upper bores,
        // 6 side sockets, rounded steel end clasp, and exact profile shading normal.
        bool in_strip = (profile == SCORPION_PROFILE_HULL)
                     && tex.x > 408.0 && tex.x < 430.0 && tex.y > 279.0 && tex.y < 467.0
                     && (!has_obj_space || (p.x > 0.0 && abs(p.y) > 0.95));
        if (in_strip)
        {
            vec4 shape = scorp_trim_metric(tex);
            float r = shape.y;
            float plateDist = shape.z;
            float chip = smoothstep(0.17, 0.63, flakes.x + 0.36 * speck.x + 0.46 * grain);
            float inset = 1.0 - smoothstep(0.73, 1.16, r);
            float ring = 1.0 - smoothstep(0.18, 0.48, abs(r - 1.43));
            float channel = smoothstep(281.0, 288.0, tex.y) * (1.0 - smoothstep(458.0, 464.0, tex.y));
            float slot = (1.0 - smoothstep(0.36, 1.14, shape.w)) * channel;
            float bevelStrip = (1.0 - smoothstep(0.09, 0.29, abs(shape.w - 1.47))) * channel;
            float clipOn = 1.0 - smoothstep(-0.23, 0.07, plateDist);
            float edgeLine = 1.0 - smoothstep(0.06, 0.29, abs(plateDist + 0.22));
            float lipLine = 1.0 - smoothstep(0.12, 0.39, abs(tex.y - 447.0));
            float clipClose = 1.0 - smoothstep(0.01, 0.68, plateDist);
            vec3 shadowed = vec3(0.009, 0.012, 0.007) * (1.0 + 0.17 * speck.x);
            float tint = 1.0 + 0.09 * patina.x + 0.09 * pores.x + 0.12 * grain;
            vec3 under = vec3(0.047, 0.055, 0.033) * tint;
            float trimArea = max(max(1.0 - smoothstep(1.93, 3.0, r), clipClose),
                                 channel * (1.0 - smoothstep(1.66, 2.36, shape.w)));
            albedo = mix(albedo, under, trimArea);
            albedo = mix(albedo, shadowed, slot * 0.91);
            albedo = mix(albedo, vec3(0.124, 0.114, 0.083) * tint, 0.47 * ring + bevelStrip * 0.18);
            albedo = mix(albedo, vec3(0.004, 0.005, 0.004), inset);
            albedo = mix(albedo, vec3(0.060, 0.065, 0.064) * tint * (1.0 - 0.48 * lipLine), clipOn);
            float polish = scorp_sat(edgeLine * 0.74 + ring * (0.22 + 0.54 * chip) + bevelStrip * 0.49 * chip);
            albedo = mix(albedo, vec3(0.128, 0.132, 0.127) * (1.0 + 0.23 * pores.x), polish);
            F = mix(F, vec3(0.047), trimArea);
            F = mix(F, vec3(0.096, 0.102, 0.105), max(0.63 * clipOn, polish));
            rough = mix(rough, 0.554 + 0.053 * flakes.x, trimArea);
            rough = mix(rough, 0.347 + 0.039 * speck.x, max(0.74 * clipOn, polish));
            if (quality >= 2)
            {
                const vec2 d = vec2(0.069, 0.0);
                float dx = scorp_trim_metric(tex + d).x - scorp_trim_metric(tex - d).x;
                float dy = scorp_trim_metric(tex + d.yx).x - scorp_trim_metric(tex - d.yx).x;
                vec3 axis = has_obj_space ? vec3(0.0, sign(p.y) * 0.924, 0.383) : n_work;
                vec3 t0 = T_work - axis * dot(axis, T_work);
                vec3 t1 = B_work - axis * dot(axis, B_work);
                t0 = (dot(t0, t0) > 1.0e-8) ? normalize(t0) : T_work;
                t1 = (dot(t1, t1) > 1.0e-8) ? normalize(t1) : B_work;
                vec3 slope = (t0 * dx + t1 * dy) * (1.0 / 0.000966);
                vec3 sproj = slope - n_work * dot(n_work, slope);
                float slen = length(sproj);
                if (slen > 1.0e-6)
                    sproj *= min(1.0, 0.65 / slen);
                n_work = normalize(n_work - sproj);
            }
        }

        // Front hull number label plate (marks.glsl).
        vec2 uvLabel = tex - vec2(489.0, 93.0);
        float plate = (1.0 - smoothstep(16.7, 18.8, abs(uvLabel.x)))
                    * (1.0 - smoothstep(4.0, 6.0, abs(uvLabel.y)));
        if (plate > 0.001)
        {
            float cloud_n = scorp_noise(p * 38.0);
            float patches_n = scorp_noise(p * 143.0);
            float letters = smoothstep(0.436, 0.599, luma + 0.031 * flakes.x + 0.051 * grain);
            vec3 plateColor = vec3(0.075, 0.073, 0.077) * (1.0 + 0.16 * flakes.x + 0.19 * cloud_n + 0.27 * patches_n);
            albedo = mix(albedo, mix(plateColor, vec3(0.475, 0.461, 0.425), letters * (1.0 - 0.46 * erode)), plate);
            rough = mix(rough, 0.42 + 0.19 * letters + 0.053 * grain, plate);
            F = mix(F, vec3(0.051 - 0.021 * letters), plate);
        }

        // Front ribbed halogen headlight lens & bezel (lens.glsl).
        bool in_headlight = tex.x < 34.0 && tex.y > 236.0 && tex.y < 251.0
                         && (profile == SCORPION_PROFILE_HEADLIGHT || (has_obj_space && p.x > 1.26));
        if (in_headlight)
        {
            vec2 q = tex - vec2(17.5, 243.7);
            float d = length(vec2(max(0.0, abs(q.x) - 8.8), q.y)) - 6.0;
            float glass = 1.0 - smoothstep(-0.36, 0.12, d);
            float rib = cos(4.79 * q.x + 0.09 * q.y);
            float facets = 0.5 + 0.5 * sin(q.x * 4.79 + 0.09 * q.y);
            float shine = smoothstep(0.04, 0.61, facets);
            float edgeShade = 1.0 - smoothstep(-3.9, -0.41, d);
            vec3 inner = mix(vec3(0.056, 0.063, 0.064), vec3(0.35, 0.30, 0.20), edgeShade);
            inner *= 0.88 + 0.21 * shine + 0.08 * cos(q.y * 3.14);
            emission = max(emission * (1.0 - glass), inner * vec3(0.67, 0.58, 0.44) * glass);
            albedo = mix(vec3(0.022, 0.024, 0.026), inner * 0.48, glass);
            rough = mix(0.32, 0.126 + 0.08 * shine, glass);
            F = mix(vec3(0.095), vec3(0.047), glass);
            if (quality >= 2)
            {
                vec3 lens_dome = has_obj_space ? vec3(0.0, q.x / 15.0, -q.y / 6.0) : (T_work * (q.x / 15.0) - B_work * (q.y / 6.0));
                vec3 shaped = 0.128 * rib * T_work + 0.053 * sin(q.y * 2.96) * B_work + 0.18 * lens_dome;
                n_work = normalize(n_work + (shaped - n_work * dot(n_work, shaped)) * glass);
            }
        }

        // Preserve recessed cavity darkening on Halo's hull_darkened inner shrouds.
        if (profile == SCORPION_PROFILE_HULL_DARKENED)
        {
            albedo *= 0.72;
            F *= 0.78;
            rough = clamp(rough + 0.08, 0.085, 0.94);
        }
    }

    // Transform final normal back to world space and guard against hemisphere flip.
    vec3 final_n = has_obj_space ? normalize(rot_o2w * n_work) : normalize(n_work);
    if (dot(final_n, geo_n) < 0.20)
        final_n = normalize(mix(geo_n, final_n, 0.5));

    float peak_f0 = max(F.r, max(F.g, F.b));
    float rough_damp = 1.0 - 0.55 * smoothstep(0.47, 0.78, rough);
    vec3 graz = mix(vec3(0.32), vec3(0.95), smoothstep(0.014, 0.085, peak_f0)) * mix(0.55, 1.0, rough_damp);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_normal = final_n;
    out_roughness = clamp(rough, 0.085, 0.94);
    out_f0 = clamp(F, vec3(0.0), vec3(1.0));
    out_f90 = clamp(graz, vec3(0.0), vec3(1.0));
}

#endif // VEHICLE_SCORPION_GLSL
