// SCENERY_PICKUPS.GLSL
//
// Physically pure procedural PBR & volumetric emissive finishes for Halo CE
// pickup equipment (faithful runtime port of Astra's Pickups Study:
// health-study/molded/material.glsl, emissive/power.glsl, emissive/emit.glsl).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between lt/material_draw.frag (Mode 0 raster),
// lt/pt_eval_surface.glsl (Mode 1/2 RT primary),
// lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT wavefront secondary), and
// lt/lt2_pt_ser_model.rchit (Mode 1/2 RT SER secondary).
//
// Assigned family ID: XGPU_SCENERY_FAMILY_PICKUPS = 17u
// Profiles (sc_prof, 0..7):
//   0 (PICKUP_PROFILE_HEALTH_PACK)  : powerups/healthpack/shaders/healthpack
//   1 (PICKUP_PROFILE_CAMO_CORE)    : powerups/over shield/shaders/over shield
//                                     (retail Active Camouflage blue pyramid core)
//   2 (PICKUP_PROFILE_CAMO_GLASS)   : powerups/over shield/shaders/powerup glass
//                                     (retail Active Camouflage beveled pyramid glass)
//   3 (PICKUP_PROFILE_CAMO_EDGE)    : powerups/active camoflage/shaders/powerup edge
//                                     (retail Active Camouflage metallic corner frame)
//   4 (PICKUP_PROFILE_SHIELD_CORE)  : powerups/active camoflage/shaders/active camoflage
//                                     (retail Overshield red/coral cube core)
//   5 (PICKUP_PROFILE_SHIELD_GLASS) : powerups/active camoflage/shaders/powerup glass
//                                     (retail Overshield beveled cube glass)
//   6 (PICKUP_PROFILE_SHIELD_EDGE)  : powerups/active camoflage/shaders/powerup edge
//                                     (retail Overshield metallic corner frame)

#ifndef SCENERY_PICKUPS_GLSL
#define SCENERY_PICKUPS_GLSL

#ifndef XGPU_SCENERY_FAMILY_PICKUPS
#define XGPU_SCENERY_FAMILY_PICKUPS 17u
#endif

#ifndef PT_MAT_SCENERY_FAMILY_PICKUPS
#define PT_MAT_SCENERY_FAMILY_PICKUPS XGPU_SCENERY_FAMILY_PICKUPS
#endif

#define PICKUP_PROFILE_HEALTH_PACK  0
#define PICKUP_PROFILE_CAMO_CORE    1
#define PICKUP_PROFILE_CAMO_GLASS   2
#define PICKUP_PROFILE_CAMO_EDGE    3
#define PICKUP_PROFILE_SHIELD_CORE  4
#define PICKUP_PROFILE_SHIELD_GLASS 5
#define PICKUP_PROFILE_SHIELD_EDGE  6

// ---------- Self-Contained Hash, Nyquist Noise & Frame Helpers ----------

uint pickup_hash(ivec3 cell)
{
    uvec3 v = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = (v.x ^ v.y ^ v.z) + 0x6a09e667u;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return h ^ (h >> 16u);
}

float pickup_val(ivec3 cell)
{
    return float(pickup_hash(cell) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

// Exact match to Astra's stoneBand (Nyquist-filtered value noise + analytical gradient).
vec4 pickup_band(vec3 p, float rate, float px)
{
    float weight = 1.0 - smoothstep(0.27, 0.92, px * rate);
    if (weight <= 0.0)
        return vec4(0.0);
    vec3 q = p * rate;
    ivec3 i = ivec3(floor(q));
    vec3 f = fract(q);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec3 du = 6.0 * f * (1.0 - f);
    vec4 a = vec4(pickup_val(i), pickup_val(i + ivec3(0, 1, 0)),
                  pickup_val(i + ivec3(0, 0, 1)), pickup_val(i + ivec3(0, 1, 1)));
    vec4 b = vec4(pickup_val(i + ivec3(1, 0, 0)), pickup_val(i + ivec3(1, 1, 0)),
                  pickup_val(i + ivec3(1, 0, 1)), pickup_val(i + ivec3(1, 1, 1)));
    vec4 x = mix(a, b, u.x);
    vec2 y = mix(x.xz, x.yw, u.y);
    vec4 dx = b - a;
    vec3 grad = vec3(mix(mix(dx.x, dx.y, u.y), mix(dx.z, dx.w, u.y), u.z),
                     mix(x.y - x.x, x.w - x.z, u.z), y.y - y.x);
    return weight * vec4(mix(y.x, y.y, u.z), du * grad);
}

// Exact match to Astra's sceneryGrain (rotated lattice grain with gradient back-projected).
vec4 pickup_grain(vec3 p, float rate, float px, mat3 basis)
{
    vec4 g = pickup_band(basis * p, rate, px);
    return vec4(g.x, transpose(basis) * g.yzw);
}

// Fine rub marks with irregular length, orientation and pressure (molded/material.glsl).
float pickup_abrasion(vec2 p, float px, float scale)
{
    vec2 cell = floor(p / scale);
    vec2 uv = fract(p / scale) - 0.5;
    uint h = pickup_hash(ivec3(ivec2(cell), 231));
    vec3 u = vec3(uvec3(h, h >> 10u, h >> 20u) & 1023u) / 1023.0;
    float phi = u.z * 3.14159265;
    vec2 offset = uv - (u.xy - 0.5) * 0.34;
    float c = cos(phi);
    float s = sin(phi);
    vec2 q = mat2(c, s, -s, c) * offset;
    float cap = 1.0 - smoothstep(0.01, 0.13 + 0.19 * u.x, abs(q.x));
    float width = 0.043 + 0.038 * u.y;
    float d = abs(q.y * scale + 0.052 * sin(q.x * 17.0 + u.y * 17.0));
    return cap * (1.0 - smoothstep(0.0, width + px * 0.68, d)) * min(1.0, width * 2.5 / max(px, 1.0e-4));
}

float pickup_box(vec2 p, vec2 s, float r)
{
    vec2 d = abs(p) - s + vec2(r);
    return length(max(d, vec2(0.0))) + min(max(d.x, d.y), 0.0) - r;
}

float pickup_into(float d, float w)
{
    return 1.0 - smoothstep(-w, w, d);
}

mat2 pickup_spin(float a)
{
    float c = cos(a);
    float s = sin(a);
    return mat2(c, s, -s, c);
}

// Invert rigid/scaled 4x3 instance transform to recover Halo model-space coordinates.
vec3 pickup_world_to_local(mat4x3 to_world, vec3 wp)
{
    vec3 c0 = to_world[0];
    vec3 c1 = to_world[1];
    vec3 c2 = to_world[2];
    vec3 d = wp - to_world[3];
    return vec3(
        dot(d, c0) / max(dot(c0, c0), 1.0e-12),
        dot(d, c1) / max(dot(c1, c1), 1.0e-12),
        dot(d, c2) / max(dot(c2, c2), 1.0e-12));
}

// Safe orthonormal world-space tangent frame from normal + (grad_u, grad_v).
void pickup_orthonormal_tb(vec3 n, vec3 grad_u, vec3 grad_v, out vec3 T, out vec3 B)
{
    vec3 t = grad_u - n * dot(grad_u, n);
    float tl = dot(t, t);
    if (tl > 1.0e-10)
    {
        T = t * inversesqrt(tl);
    }
    else
    {
        vec3 ref = abs(n.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
        T = normalize(cross(n, ref));
    }
    vec3 b = grad_v - n * dot(grad_v, n);
    float bl = dot(b, b);
    if (bl > 1.0e-10)
    {
        b = b * inversesqrt(bl);
        float sgn = dot(cross(n, T), b) < 0.0 ? -1.0 : 1.0;
        B = normalize(cross(n, T)) * sgn;
    }
    else
    {
        B = cross(n, T);
    }
}

// View-safe normal tilt matching sceneryTilt + geometric hemisphere guard.
vec3 pickup_apply_tangent_tilt(vec3 sn, vec3 geo_n, vec3 T, vec3 B, vec2 slope_tb, vec3 v)
{
    vec3 ws = T * slope_tb.x + B * slope_tb.y;
    vec3 t = normalize(sn - (ws - sn * dot(sn, ws)));
    t = normalize(t + max(0.0, min(0.1, dot(sn, v)) - dot(t, v)) * v);
    if (dot(t, geo_n) < 0.15)
        t = normalize(mix(geo_n, t, 0.5));
    return t;
}

// ---------- 1. Health Pack R3 (molded/material.glsl exact port) ----------

void pickup_eval_health_pack(
    int quality,
    vec3 local_pos, bool has_local,
    vec2 uv, vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 sn, vec3 v,
    vec3 T, vec3 B, float px,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 uv_px = uv * 256.0;
    float px_mm = max(px * 1000.0, 0.04);

    // Disjoint zone classification:
    //   kind 1 (side wall)  : uv.y * 256 >= 211.95
    //   kind 2 (bottom tray): local z <= 20.15 mm (or UV fallback u > 212.1)
    //   kind 0 (top lid)    : remaining top sculpted lid
    int kind = 0;
    if (uv_px.y >= 211.95)
    {
        kind = 1;
    }
    else if ((has_local && local_pos.z * 1000.0 <= 20.15) ||
             (!has_local && uv_px.x > 212.1))
    {
        kind = 2;
    }

    // Millimeter coordinates matching stage.py & molded/material.glsl.
    vec3 p;
    if (has_local)
    {
        p = local_pos * 1000.0;
    }
    else if (kind == 1)
    {
        float py_est = (uv_px.x - 106.6) / 1.0537;
        float pz_est = 60.0 - (uv_px.y - 211.6) / 1.054;
        float px_est = 80.0 - 0.6381 * max(abs(py_est) - 37.31, 0.0);
        p = vec3(px_est, py_est, pz_est);
    }
    else
    {
        p = vec3((uv_px.y - 127.32) / 1.0537, (uv_px.x - 106.61) / 1.0537, 78.0);
    }

    const mat3 rot = mat3(
         0.36, 0.48, -0.80,
        -0.80, 0.60,  0.00,
         0.48, 0.64,  0.60);

    vec4 mold = pickup_grain(p, 0.36, px_mm, rot);
    vec4 tint = pickup_grain(p, 0.081, px_mm, rot);
    vec4 grain = vec4(0.0);
    vec4 fleck = vec4(0.0);
    vec4 pore = vec4(0.0);
    float scratch = 0.0;

    if (quality >= 2)
    {
        fleck = pickup_grain(p, 2.13, px_mm, transpose(rot));
        pore = pickup_grain(p, 4.30, px_mm, rot);
        grain = pickup_grain(p, 1.23, px_mm, rot * rot);
        vec2 plane = (kind == 0) ? p.xy : vec2(p.x + p.y, p.z);
        scratch = pickup_abrasion(plane, px_mm, 12.0)
                + 0.64 * pickup_abrasion(plane + vec2(18.0, -36.0), px_mm, 5.2);
        scratch *= smoothstep(-0.47, 0.48, tint.x + grain.x * 0.53);
    }

    float m = 0.61 * mold.x + 0.62 * grain.x + 0.73 * fleck.x + 0.23 * pore.x;
    float dust = tint.x * 0.37 + mold.x * 0.47 + fleck.x * 0.34 + pore.x * 0.20;
    float chip = smoothstep(0.31, 0.65, dust + 0.18 * fleck.x);
    vec3 slope = 0.016 * mold.yzw + 0.047 * grain.yzw + 0.088 * fleck.yzw + 0.044 * pore.yzw;

    vec3 color = vec3(0.697, 0.711, 0.714) * (1.0 + 0.034 * m - 0.097 * chip + 0.081 * scratch + 0.024 * tint.x);
    float rough = 0.447 + 0.043 * m + 0.047 * tint.x - 0.041 * scratch;
    vec3 spec = vec3(0.037);
    float cross_emit = 0.0;

    if (kind == 0)
    {
        vec2 q = uv_px - vec2(106.28, 127.5);
        vec2 a = abs(q);
        float crossD = min(pickup_box(q, vec2(32.6, 9.36), 0.45),
                           pickup_box(q, vec2(9.36, 32.6), 0.45));
        float crossMask = pickup_into(crossD, 0.24);
        float cup = max(pickup_box(vec2(a.x - 73.5, q.y), vec2(29.0, 38.0), 6.0),
                        20.7 - length(vec2(a.x - 32.0, q.y)));
        float ends = pickup_box(vec2(q.x, a.y - 73.0), vec2(34.2, 28.0), 5.0);
        float rim = min(ends, cup);
        float dirt = smoothstep(0.10, 0.54,
            max(max(base_diffuse.r - base_diffuse.b, 0.0),
                1.0 - dot(base_diffuse, vec3(0.31, 0.52, 0.17))));
        float outer = 1.0 - smoothstep(1.0, 3.7, abs(rim - 1.2));
        float contact = 1.0 - smoothstep(0.0, 8.5, min(abs(crossD), abs(rim)));

        // Rotation-invariant local lid bevel slope (nx^2 + ny^2 on octagonal shoulder).
        float sx_b = 0.5 * smoothstep(37.0, 43.0, abs(p.x));
        float sy_b = 0.319 * smoothstep(34.0, 41.0, abs(p.y));
        float shoulder_nxy2 = (sx_b * sx_b + sy_b * sy_b) / (1.0 + sx_b * sx_b + sy_b * sy_b);

        float rub = clamp(outer * 0.63 + contact * 0.32 + max(0.0, shoulder_nxy2 - 0.21) * 0.43, 0.0, 1.0);
        float wear = clamp(0.33 * dirt + 0.67 * dust + 0.14 * fleck.x - 0.11, 0.0, 1.0)
                   * (1.0 - pickup_into(crossD - 2.0, 0.7));
        float stain = smoothstep(0.19, 0.63, wear + 0.077 * grain.x + 0.11 * contact);
        float scuff = smoothstep(0.12, 0.49, grain.x - 0.29 * fleck.x + 0.18 * tint.x) * rub;

        color *= 1.0 - 0.25 * wear - 0.17 * stain - 0.09 * scuff;
        color *= mix(vec3(1.0), vec3(0.938, 0.904, 0.845), stain);
        color += 0.077 * outer * smoothstep(0.02, 0.53, mold.x) + 0.20 * scratch * (0.35 + rub);
        rough = clamp(rough - 0.103 * rub + 0.147 * stain - 0.07 * scuff, 0.25, 0.76);
        slope *= 1.0 - 0.49 * rub;

        // Finger relief depression shading & bright separating lip.
        float pocket = pickup_into(cup, 0.33);
        float deep = pocket * (1.0 - smoothstep(48.0, 91.0, a.x));
        float cavity = pickup_into(rim, 0.5) * (1.0 - smoothstep(0.55, 5.0, -rim));
        float groove = pickup_into(abs(rim + 0.22) - 0.54, 0.30);
        color *= 1.0 - 0.078 * pickup_into(rim, 0.6) - 0.24 * deep - 0.24 * cavity - 0.29 * groove;
        color += 0.085 * pickup_into(abs(rim - 1.12) - 0.21, 0.32) * (1.0 - wear);
        color *= 1.0 - 0.73 * pickup_into(abs(crossD - 0.55) - 0.49, 0.22);

        // Flush dark elastomer latch/strap wrapping the surface.
        float band = pickup_box(vec2(q.x, q.y - 83.0), vec2(14.35, 11.55), 0.35);
        float line = pickup_into(band, 0.2);
        float polish = smoothstep(0.07, 0.71, grain.x * 0.6 + mold.x * 0.49 + tint.x * 0.21 + 0.11 * fleck.x);
        float rubBand = polish * smoothstep(69.0, 84.0, q.y);
        vec3 elastomer = vec3(0.033, 0.032, 0.031) * (1.0 + 0.17 * m + 0.27 * chip + 0.32 * scratch);
        elastomer += vec3(0.068, 0.062, 0.055) * rubBand;
        color = mix(color, elastomer, line);
        color *= 1.0 - 0.66 * pickup_into(abs(band) - 0.55, 0.21);
        rough = mix(rough, 0.649 + 0.070 * dust - 0.091 * rubBand, line);
        spec = mix(spec, vec3(0.024), line);

        // Raised glossy crimson medical resin cross.
        color = mix(color, vec3(0.482, 0.0025, 0.003) * (1.0 + 0.036 * m + 0.085 * scratch), crossMask);
        rough = mix(rough + 0.16 * wear, 0.295 + 0.032 * m + 0.032 * scratch, crossMask);
        slope *= 1.0 - 0.72 * crossMask;
        cross_emit = 0.193 * crossMask;
    }
    else if (kind == 1)
    {
        slope *= 0.62;
        float seam = 36.75 + 11.0 * smoothstep(-38.0, 38.0, p.x);
        float gap = pickup_into(abs(p.z - seam) - 0.70, 0.18);
        float end_cap = smoothstep(77.0, 79.0, abs(p.x));
        float pad = pickup_into(abs(p.y) - 32.2, 0.32) * end_cap;
        float row = p.z - (p.x < 0.0 ? 2.1 : 0.0);
        float ribs = min(min(abs(row - 25.5), abs(row - 30.25)), abs(row - 35.0));
        float grooves = pickup_into(abs(row - 29.65) - 7.41, 0.18) * pad;
        float trough = grooves * smoothstep(1.34, 2.18, ribs);
        float contact = clamp(
            0.63 * grooves +
            0.72 * pickup_into(abs(p.z - seam) - 2.2, 0.48) +
            0.52 * pickup_into(abs(p.z - 23.0) - 2.1, 0.85), 0.0, 1.0);

        color *= 1.0 - 0.72 * trough - 0.126 * grooves;
        color *= 1.0 - chip * (0.109 + 0.26 * contact) - 0.18 * contact * smoothstep(0.05, 0.63, dust + 0.16 * grain.x);
        color += scratch * (0.17 + 0.21 * contact);
        rough -= 0.078 * contact;
        color *= 1.0 - 0.36 * pickup_into(abs(abs(p.y) - 32.2) - 0.41, 0.23) * end_cap;
        rough += 0.18 * gap - 0.04 * pad;

        float band = pickup_into(abs(p.y) - 13.63, 0.23) * end_cap;
        if (p.x > 0.0)
        {
            float trim = smoothstep(36.0, 47.65, p.z) * band;
            float ink = smoothstep(46.7, 48.3, p.z) * band;
            color *= 1.0 - 0.60 * trim;
            color = mix(color, vec3(0.037, 0.037, 0.038) * (1.0 + 0.17 * m + 0.35 * chip + 0.34 * scratch), ink);
            rough = mix(rough, 0.656 + 0.074 * dust, ink);
            spec = mix(spec, vec3(0.024), ink);
            color *= 1.0 - 0.60 * pickup_into(abs(abs(p.y) - 13.63) - 0.55, 0.23) * end_cap * smoothstep(37.0, 45.0, p.z);
        }
        else
        {
            float panel = pickup_into(abs(p.z - 47.8) - 10.92, 0.25) * pad;
            float marks = pickup_into(abs(abs(p.y) - 24.4) - 8.0, 0.20) * panel;
            float rim_m = pickup_into(abs(abs(p.y) - 16.1) - 0.78, 0.18) * panel;
            float edge_m = pickup_into(abs(abs(p.z - 47.8) - 10.16) - 0.76, 0.23) * pad;
            color *= 1.0 - 0.542 * panel - 0.25 * marks - 0.33 * rim_m;
            color *= 1.0 - 0.67 * edge_m;
            float insetReturn = marks * smoothstep(3.2, 9.1, abs(p.z - 46.7));
            color *= 1.0 - 0.71 * insetReturn;
            color *= 1.0 - 0.61 * marks * pickup_into(abs(abs(p.y) - 31.5) - 0.68, 0.32);
            color += marks * 0.204 * smoothstep(0.25, 0.92, 1.0 - abs(p.z - 48.0) / 11.0);
            color *= 1.0 - 0.36 * marks * pickup_into(abs(abs(p.y) - 26.3) - 0.39, 0.19);
            color += vec3(0.076, 0.071, 0.064) * panel * smoothstep(0.12, 0.52, dust + 0.34 * grain.x);
            rough = mix(rough, 0.53 + 0.062 * m, panel);
        }
        color = mix(color, vec3(0.022, 0.023, 0.024) * (1.0 + 0.14 * m), gap);
    }
    else
    {
        color *= 0.13;
    }

    vec3 n_out = sn;
    if (quality >= 2)
    {
        // Map local gradient into world tangent plane (u ~ local Y, v ~ local X on top;
        // u ~ local Y, v ~ -local Z on side) for rotation-invariant micro-grain bump.
        vec2 slope_tb = (kind == 0) ? vec2(slope.y, slope.x) : vec2(slope.y, -slope.z);
        n_out = pickup_apply_tangent_tilt(sn, geo_n, T, B, slope_tb, v);
    }

    out_diffuse = max(color, vec3(0.0));
    out_emission = max(in_emission, vec3(0.0)) + max(color, vec3(0.0)) * cross_emit;
    out_normal = n_out;
    out_roughness = clamp(rough, 0.18, 0.92);
    out_f0 = clamp(spec, vec3(0.015), vec3(0.12));
    out_f90 = vec3(0.85);
}

// ---------- 2. Active Camo & Overshield Emissive Core (emissive/power.glsl) ----------

float pickup_emitter_gain(bool shield, float phaseT)
{
    float pulse = shield ? (cos(2.0 * phaseT) + 0.28 * cos(4.0 * phaseT)) : sin(phaseT);
    return (shield ? 5.65 : 5.35) * (1.0 + (shield ? 0.14 : 0.095) * pulse);
}

void pickup_eval_power_core(
    int quality, bool shield,
    vec3 local_pos, bool has_local,
    vec2 uv, vec3 base_diffuse, vec3 in_emission,
    vec3 sn, vec3 v, float time_sec,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    // Exact Astra emissive study identities:
    //   Active Camouflage (blue pyramid): deep cobalt + cyan-blue plasma filaments
    //   Overshield (red/coral cube)     : vivid crimson + coral-scarlet plasma filaments
    vec3 tone = shield ? vec3(1.0, 0.003, 0.005) : vec3(0.002, 0.066, 1.0);
    vec3 hot  = shield ? vec3(1.0, 0.047, 0.036) : vec3(0.048, 0.28, 1.0);
    vec3 center_mm = vec3(0.0, 0.0, shield ? 119.073 : 112.5);
    float phaseT = mod(time_sec * 1.5707963, 6.2831853);

    float mu = clamp(abs(dot(sn, v)), 0.001, 1.0);
    float fres = pow(max(0.0, 1.0 - mu), 1.65);

    // Compute-safe procedural charge modulation (zero texture() calls; blends
    // upstream retail bitmap luminance with analytic UV turbulence).
    float tex_luma = dot(max(base_diffuse + in_emission * 0.5, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    vec3 uv3 = vec3(uv * vec2(3.2, 2.0), phaseT * 0.15);
    float n_uv = 0.5 + 0.5 * pickup_band(uv3, 2.4, 0.01).x;
    float charge = clamp(0.45 + 0.35 * n_uv + 0.25 * clamp(tex_luma, 0.0, 1.0), 0.15, 1.15);

    // Unit sphere entry point in core coordinates (radius = 78.518 mm).
    vec3 start;
    if (has_local)
    {
        start = (local_pos * 1000.0 - center_mm) / 78.518;
        float sl = length(start);
        if (sl > 1.0e-4)
            start /= max(sl, 1.0);
        else
            start = vec3(0.0, 0.0, 1.0);
    }
    else
    {
        // Spherical reconstruction from UV when local_pos is unavailable (Mode 0 raster).
        float phi = uv.x * 6.2831853;
        float theta = clamp(uv.y, 0.01, 0.99) * 3.14159265;
        start = vec3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta));
    }

    // Construct a physically consistent chord through the unit sphere with exact
    // chord length 2 * mu (rotation-invariant under rigid pickup transforms).
    vec3 radial = normalize(start);
    vec3 tang_ref = (abs(radial.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 tang = normalize(cross(radial, tang_ref));
    vec3 ray_in = normalize(-radial * mu + tang * sqrt(max(0.0, 1.0 - mu * mu)));
    float chord = 2.0 * mu;

    int steps = (quality >= 2) ? 12 : 4;
    float stepSize = chord / float(steps);
    vec3 flow = vec3(0.42 * cos(phaseT), 0.53 * sin(phaseT), 0.23 * sin(2.0 * phaseT));

    float trans = 1.0;
    vec3 outL = vec3(0.0);
    for (int i = 0; i < 12; ++i)
    {
        if (i >= steps)
            break;
        vec3 pos = start + ray_in * stepSize * (float(i) + 0.5);
        float radius = length(pos);
        vec3 q = pos;
        if (shield)
            q.xy = pickup_spin(phaseT + 0.84 * q.z) * q.xy;
        else
            q.xz = pickup_spin(-phaseT + 0.55 * q.y) * q.xz;

        float plume = pickup_band(q + flow, 1.42, 0.001).x;
        float curl = pickup_band(q + plume * 0.25 - flow * 0.53, 3.96, 0.001).x;
        float turb = (quality >= 2) ? pickup_band(q + curl * 0.102 + flow * 0.32, 8.7, 0.001).x : 0.0;
        float band = shield ? (radius + 0.185 * plume + 0.078 * curl)
                            : (0.54 * q.z + 0.14 * curl + 0.53 * plume);
        float field = shield ? sin(band * 14.0 - phaseT * 2.0) : sin(band * 8.0 + phaseT);
        float streamer = (1.0 - smoothstep(0.045, 0.35, abs(field + 0.24 * turb)))
                       * (0.26 + 0.74 * abs(curl));
        float edge = smoothstep(0.74, 0.985, radius);
        float density = clamp(0.47 + 0.83 * plume + 0.47 * curl + 0.23 * turb + 0.55 * edge, 0.048, 1.6);
        float scatter = 1.0 - exp(-stepSize * (density * 1.65 + 0.83 * streamer));
        vec3 light = tone * (0.045 + 0.96 * density * density + 0.09 * charge)
                   + hot * (0.008 + streamer * 3.1 + 0.12 * edge);
        outL += trans * scatter * light;
        trans *= 1.0 - scatter;
    }

    vec3 boundary = (tone * 0.73 + hot * 0.39) * fres * (0.76 + 0.59 * charge);
    vec3 emission = (outL + boundary) * pickup_emitter_gain(shield, phaseT);

    out_diffuse = tone * 0.04;
    out_emission = max(emission, vec3(0.0));
    out_normal = sn;
    out_roughness = 0.22;
    out_f0 = mix(vec3(0.04), tone * 0.12, 0.5);
    out_f90 = vec3(0.92);
}

// ---------- 3. Active Camo & Overshield Beveled Glass (emissive/power.glsl) ----------

float pickup_glass_edge_dist(vec3 p_mm, bool shield)
{
    vec3 h = shield
        ? (vec3(112.5) - abs(p_mm - vec3(0.0, 0.0, 119.073)))
        : vec3(((306.573 - p_mm.z) * 0.5 - abs(p_mm.xy)) * 0.8944272, p_mm.z - 6.573);
    // Second-smallest face margin = exact distance to nearest polyhedron edge.
    float lo = min(h.x, h.y);
    float hi = max(h.x, h.y);
    return max(lo, min(hi, h.z));
}

void pickup_eval_power_glass(
    int quality, bool shield,
    vec3 local_pos, bool has_local,
    vec3 base_diffuse, vec3 in_emission,
    vec3 sn, vec3 v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    // Borosilicate optical glass (IOR = 1.46 -> F0 = 0.0349) with beveled chamfer.
    vec3 tone = shield ? vec3(1.0, 0.008, 0.006) : vec3(0.008, 0.12, 1.0);
    float mu = clamp(abs(dot(sn, v)), 0.0, 1.0);
    float grazing = pow(1.0 - mu, 3.0);

    float bevel = 0.0;
    if (has_local)
    {
        float d_edge = pickup_glass_edge_dist(local_pos * 1000.0, shield);
        bevel = 1.0 - smoothstep(0.15, 3.6, d_edge);
    }

    // Keep flat panes optically clean; chamfered bevels carry subtle frosted scatter
    // and faint grazing internal refraction tint without constant glow.
    vec3 tint_abs = shield ? vec3(0.016, 0.006, 0.007) : vec3(0.006, 0.012, 0.020);
    out_diffuse = mix(tint_abs, max(base_diffuse, vec3(0.0)) * 0.08 + tint_abs, 0.35);
    out_emission = max(in_emission, vec3(0.0))
                 + tone * (bevel * (0.045 + 0.075 * grazing));
    out_normal = sn;
    out_roughness = (quality >= 2) ? mix(0.045, 0.115, bevel) : 0.075;
    out_f0 = vec3(0.033, 0.036, 0.041);
    out_f90 = vec3(0.96, 0.98, 1.0);
}

// ---------- 4. Active Camo & Overshield Metallic Corner Frame (emissive/power.glsl) ----------

void pickup_eval_power_edge(
    int quality,
    vec3 local_pos, bool has_local, vec3 world_pos,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 sn, vec3 v,
    vec3 T, vec3 B, float px,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 p_mm = (has_local ? local_pos : world_pos) * 1000.0;
    float px_mm = max(px * 1000.0, 0.10);

    // Exact emissive/power.glsl lines 191-199 brushed metallic corner hardware.
    vec4 g_band = pickup_band(p_mm, 0.71, px_mm);
    float grain = g_band.x;
    float luma = dot(max(base_diffuse, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    float edge_mask = clamp(smoothstep(0.04, 0.36, luma) * 0.85 + 0.15 * smoothstep(-0.3, 0.5, grain), 0.0, 1.0);
    float metal = clamp(0.29 + edge_mask * 0.58, 0.15, 0.93);

    vec3 base_lin = max(base_diffuse, vec3(0.015, 0.018, 0.022));
    vec3 albedo = base_lin * (1.0 - metal) * (1.0 + grain * 0.125);
    vec3 f0 = mix(vec3(0.043), vec3(0.43, 0.46, 0.49), metal);
    float rough = clamp(0.243 + 0.046 * grain - 0.135 * edge_mask, 0.11, 0.34);

    vec3 n_out = sn;
    if (quality >= 2)
    {
        vec2 slope_tb = vec2(g_band.y, g_band.z) * 0.028;
        n_out = pickup_apply_tangent_tilt(sn, geo_n, T, B, slope_tb, v);
    }

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(in_emission, vec3(0.0));
    out_normal = n_out;
    out_roughness = rough;
    out_f0 = clamp(f0, vec3(0.02), vec3(0.95));
    out_f90 = mix(vec3(0.75), vec3(0.95), metal);
}

// ---------- Unified Entry Points (Raster + RT Primary + RT Secondary) ----------
//
// Inputs:
//   quality     : 2 = primary / near specular (full grain, abrasion, 12-step core),
//                 1 = secondary PT bounce (fast regional PBR & 4-step core GI spill),
//                 0 = passthrough
//   profile     : PICKUP_PROFILE_* (0..6)
//   world_pos   : world-space hit position
//   local_pos   : Halo model-space hit position (pass world_pos if unavailable)
//   has_local   : true in RT (pt_eval_surface / lt2_pt_wf_shade_model), false in Mode 0 frag
//   uv          : base-map UV coordinates (st * base_scale)
//   duv_dx,dy   : screen/cone UV differentials
//   base_diffuse: linear RGB base albedo (m.diffuse / raw_model_diffuse)
//   in_emission : linear RGB authored model emission (m.emission)
//   geo_n       : unit geometric face normal (oriented toward eye)
//   shaded_n    : unit smooth/interpolated shading normal (oriented toward eye)
//   eye         : camera or ray origin in world space
//   grad_u,v    : world-space UV tangent gradients
//   px          : world-space pixel or ray-cone footprint
//   time_sec    : elapsed animation time in seconds (0.0 matches Astra still frame 0)
//
// Outputs:
//   out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90

void pickups_pbr_eval_animated(
    int quality, int profile,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 shaded_n, vec3 eye,
    vec3 grad_u, vec3 grad_v, float px,
    float time_sec,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    px = max(px, 1.0e-5);
    vec3 fn = dot(geo_n, geo_n) > 1.0e-8 ? normalize(geo_n) : vec3(0.0, 0.0, 1.0);
    vec3 sn = dot(shaded_n, shaded_n) > 1.0e-8 ? normalize(shaded_n) : fn;
    if (dot(sn, fn) < 0.0)
        sn = fn;

    if (quality <= 0)
    {
        out_diffuse = max(base_diffuse, vec3(0.0));
        out_emission = max(in_emission, vec3(0.0));
        out_normal = sn;
        out_roughness = 0.45;
        out_f0 = vec3(0.04);
        out_f90 = vec3(0.75);
        return;
    }

    vec3 v = (eye - world_pos) / max(length(eye - world_pos), 1.0e-5);
    vec3 T, B;
    pickup_orthonormal_tb(sn, grad_u, grad_v, T, B);

    // Silence unused parameter warnings while matching cov_scenery_pbr_eval ABI.
    float uv_foot_guard = length(duv_dx) + length(duv_dy);
    if (uv_foot_guard < -1.0)
        px = 1.0e-5;

    if (profile == PICKUP_PROFILE_HEALTH_PACK)
    {
        pickup_eval_health_pack(quality, local_pos, has_local,
            uv, base_diffuse, in_emission, fn, sn, v, T, B, px,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
    else if (profile == PICKUP_PROFILE_CAMO_CORE || profile == PICKUP_PROFILE_SHIELD_CORE)
    {
        pickup_eval_power_core(quality, profile == PICKUP_PROFILE_SHIELD_CORE,
            local_pos, has_local, uv, base_diffuse, in_emission, sn, v, time_sec,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
    else if (profile == PICKUP_PROFILE_CAMO_GLASS || profile == PICKUP_PROFILE_SHIELD_GLASS)
    {
        pickup_eval_power_glass(quality, profile == PICKUP_PROFILE_SHIELD_GLASS,
            local_pos, has_local, base_diffuse, in_emission, sn, v,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
    else
    {
        pickup_eval_power_edge(quality, local_pos, has_local, world_pos,
            base_diffuse, in_emission, fn, sn, v, T, B, px,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
}

// Mirror of cov_scenery_pbr_eval(...) signature (evaluates at time_sec = 0.0).
void pickups_pbr_eval(
    int quality, int profile,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 shaded_n, vec3 eye,
    vec3 grad_u, vec3 grad_v, float px,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    pickups_pbr_eval_animated(quality, profile,
        world_pos, local_pos, has_local,
        uv, duv_dx, duv_dy,
        base_diffuse, in_emission,
        geo_n, shaded_n, eye,
        grad_u, grad_v, px, 0.0,
        out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
}

#endif // SCENERY_PICKUPS_GLSL
