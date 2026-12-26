// VEHICLE_WARTHOG.GLSL
//
// M12 LRV Warthog R8 physically pure procedural PBR finish (faithful port of
// Astra's study08 + R4/R5/R6/R7/R8 Warthog studies: portrait.comp).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically across:
//   - lt/material_draw.frag          (Mode 0 raster PT-native G-buffer)
//   - lt/pt_eval_surface.glsl        (Mode 1/2 RT primary & VisBuf)
//   - lt/lt2_pt_wf_shade_model.comp  (Wavefront PT secondary bounce)
//
// Reserved family ID: PT_MAT_SCENERY_FAMILY_WARTHOG = 11u
// Part profiles (0..12):
//   0  (WARTHOG_PROF_HULL)           : vehicles/warthog/shaders/warthog hull
//   1  (WARTHOG_PROF_TIRES)          : vehicles/warthog/shaders/warthog tires
//   2  (WARTHOG_PROF_TURRET)         : vehicles/warthog/shaders/warthog chain gun
//   3  (WARTHOG_PROF_LIGHTS)         : vehicles/warthog/shaders/warthog lights (deck + lamps)
//   4  (WARTHOG_PROF_WINDSHIELD)     : vehicles/warthog/shaders/warthog windshield
//   5  (WARTHOG_PROF_DECAL_SPEED)    : vehicles/warthog/shaders/decal speedometer
//   6  (WARTHOG_PROF_DECAL_BUTTONS)  : vehicles/warthog/shaders/decal buttons
//   7  (WARTHOG_PROF_DECAL_SENSOR)   : vehicles/warthog/shaders/decal sensor
//   8  (WARTHOG_PROF_DECAL_VELOCITY) : vehicles/warthog/shaders/decal velocity
//   9  (WARTHOG_PROF_METER_ENGINE)   : vehicles/warthog/shaders/meter engine
//   10 (WARTHOG_PROF_METER_SENSOR)   : vehicles/warthog/shaders/meter sensor
//   11 (WARTHOG_PROF_METER_SPEED)    : vehicles/warthog/shaders/meter speedometer
//   12 (WARTHOG_PROF_AMMO_BELT)      : vehicles/warthog/shaders/chain gun belt ammo

#ifndef VEHICLE_WARTHOG_GLSL
#define VEHICLE_WARTHOG_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_WARTHOG
#define PT_MAT_SCENERY_FAMILY_WARTHOG 11u
#endif

#define WARTHOG_PROF_HULL           0
#define WARTHOG_PROF_TIRES          1
#define WARTHOG_PROF_TURRET         2
#define WARTHOG_PROF_LIGHTS         3
#define WARTHOG_PROF_WINDSHIELD     4
#define WARTHOG_PROF_DECAL_SPEED    5
#define WARTHOG_PROF_DECAL_BUTTONS  6
#define WARTHOG_PROF_DECAL_SENSOR   7
#define WARTHOG_PROF_DECAL_VELOCITY 8
#define WARTHOG_PROF_METER_ENGINE   9
#define WARTHOG_PROF_METER_SENSOR   10
#define WARTHOG_PROF_METER_SPEED    11
#define WARTHOG_PROF_AMMO_BELT      12

const float WH_PI = 3.14159265;

// ---------- Core math, noise, and anti-aliasing helpers

float wh_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

float wh_nyquist(float freq, float px)
{
    return 1.0 - smoothstep(0.20, 0.62, freq * px);
}

vec3 wh_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float wh_noise(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    vec3 u = vec3(1.0, 0.0, 0.0);
    vec3 v = u.yxz;
    vec3 w = u.yzx;
    float n000 = wh_hash3(i).x;
    float n100 = wh_hash3(i + u).x;
    float n010 = wh_hash3(i + v).x;
    float n110 = wh_hash3(i + u + v).x;
    float n001 = wh_hash3(i + w).x;
    float n101 = wh_hash3(i + w + u).x;
    float n011 = wh_hash3(i + w + v).x;
    float n111 = wh_hash3(i + w + u + v).x;
    return mix(
        mix(mix(n000, n100, t.x), mix(n010, n110, t.x), t.y),
        mix(mix(n001, n101, t.x), mix(n011, n111, t.x), t.y),
        t.z) - 0.5;
}

// 3D value noise returning (value in [-0.5, 0.5], analytical gradient d/dp).
vec4 wh_aggregate(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    vec3 u = t * t * (3.0 - 2.0 * t);
    vec3 X = vec3(1.0, 0.0, 0.0);
    vec3 Y = X.yxz;
    vec3 Z = X.yzx;
    vec4 a = vec4(wh_hash3(i).x, wh_hash3(i + Y).x, wh_hash3(i + Z).x, wh_hash3(i + Y + Z).x);
    vec4 b = vec4(wh_hash3(i + X).x, wh_hash3(i + X + Y).x, wh_hash3(i + X + Z).x, wh_hash3(i + vec3(1.0)).x);
    vec4 c = mix(a, b, u.x);
    vec4 dx = b - a;
    vec2 d = mix(c.xz, c.yw, u.y);
    vec3 grad = 6.0 * t * (1.0 - t) * vec3(
        mix(mix(dx.x, dx.y, u.y), mix(dx.z, dx.w, u.y), u.z),
        mix(c.y - c.x, c.w - c.z, u.z),
        d.y - d.x);
    return vec4(mix(d.x, d.y, u.z) - 0.5, grad);
}

float wh_strip(float d, float w, float aa)
{
    return 1.0 - smoothstep(w, w + max(aa, 1.0e-5), abs(d));
}

float wh_strip_aa(float d, float w, float aa, float extra_aa)
{
    return 1.0 - smoothstep(w, w + max(aa, extra_aa), abs(d));
}

float wh_segment(vec2 q, vec2 a, vec2 b)
{
    vec2 v = b - a;
    float vv = max(dot(v, v), 1.0e-12);
    return length(q - a - v * wh_sat(dot(q - a, v) / vv));
}

float wh_box2(vec2 q, vec2 s, float r)
{
    vec2 d = abs(q) - s + r;
    return length(max(d, vec2(0.0))) + min(max(d.x, d.y), 0.0) - r;
}

float wh_stud(vec2 q, float r)
{
    return max(wh_strip(length(q) - r, 0.22, 0.29),
               wh_strip(q.y + 0.56 * q.x, 0.13, 0.23) * step(length(q), 0.77 * r));
}

float wh_raised(float d, float width)
{
    float x = d / max(width, 1.0e-5);
    return x * exp(-x * x * 1.1);
}

float wh_inside_edge(float d, float extra_aa)
{
    float e = max(0.13, extra_aa);
    return 1.0 - smoothstep(-e, e, d);
}

vec3 wh_safe_norm(vec3 v, vec3 fallback)
{
    float l2 = dot(v, v);
    return (l2 > 1.0e-12) ? (v * inversesqrt(l2)) : fallback;
}

void wh_fallback_basis(vec3 n, out vec3 T, out vec3 B)
{
    vec3 ref = abs(n.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    T = wh_safe_norm(cross(ref, n), vec3(1.0, 0.0, 0.0));
    B = cross(n, T);
}

// Compute-safe world-space UV tangent frame from screen/ray differentials
// (for material_draw.frag where T/B varyings are not passed for MODEL draws).
void wh_tangent_from_derivs(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
                            out vec3 T, out vec3 B)
{
    float det = dux.x * duy.y - duy.x * dux.y;
    if (abs(det) > 1.0e-12)
    {
        float s = (det >= 0.0) ? 1.0 : -1.0;
        vec3 raw_t = (dpx * duy.y - dpy * dux.y) * s;
        vec3 raw_b = (dpy * dux.x - dpx * duy.x) * s;
        raw_t -= face_n * dot(face_n, raw_t);
        raw_b -= face_n * dot(face_n, raw_b);
        if (dot(raw_t, raw_t) > 1.0e-12 && dot(raw_b, raw_b) > 1.0e-12)
        {
            T = normalize(raw_t);
            B = normalize(raw_b);
            return;
        }
    }
    wh_fallback_basis(face_n, T, B);
}

// Hemisphere-safe normal tilt that never flips past the geometric face normal.
vec3 wh_tilt_safe(vec3 n, vec3 face_n, vec3 slope)
{
    vec3 s = slope - n * dot(slope, n);
    float sl2 = dot(s, s);
    if (sl2 > 0.64)
        s *= 0.80 * inversesqrt(sl2);
    vec3 res = wh_safe_norm(n + s, n);
    if (dot(res, face_n) < 0.15)
        res = wh_safe_norm(mix(face_n, res, 0.5), face_n);
    return res;
}

vec3 wh_rolled(vec2 q, vec2 extent, float r, vec3 T, vec3 B)
{
    vec2 a = abs(q) - extent + r;
    vec2 g = max(a, vec2(0.0));
    g = (dot(g, g) > 1.0e-6) ? normalize(g) : ((a.x > a.y) ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    g *= vec2(q.x >= 0.0 ? 1.0 : -1.0, q.y >= 0.0 ? 1.0 : -1.0);
    return T * g.x + B * g.y;
}

// Transform a 3D gradient in p-space into world space cleanly for both
// vehicle-local (l2w) and UV-anchored fallback (T, B, face_n).
vec3 wh_grad_to_world(vec3 g, bool has_local, mat3 l2w, vec3 T, vec3 B, vec3 fn)
{
    if (has_local)
        return l2w * g;
    return T * g.x + B * g.y + fn * g.z;
}

// ---------- R5/R8 Multi-octave 3D soil/mud deposit layer

void wh_soil_layer(vec3 p, float load, float powder, vec3 soil, float scale,
                   bool has_local, mat3 l2w, vec3 T, vec3 B, vec3 fn, float px,
                   inout vec3 color, inout vec3 F, inout vec3 f90, inout float rough, inout vec3 n)
{
    const mat3 rot = mat3(0.36, 0.48, -0.80, -0.80, 0.60, 0.0, 0.48, 0.64, 0.60);
    vec3 q = rot * p * scale;
    float ny0 = wh_nyquist(67.0 * scale, px);
    float ny1 = wh_nyquist(181.0 * scale, px);
    float ny2 = wh_nyquist(454.0 * scale, px);
    float ny3 = wh_nyquist(1020.0 * scale, px);

    vec4 sheet = wh_aggregate(q * 67.0) * ny0;
    vec4 clump = wh_aggregate(q * 181.0 + 0.61 * sheet.x) * ny1;
    vec4 crumb = (ny2 > 0.01) ? (wh_aggregate(q * 454.0 + 0.63 * clump.x) * ny2) : vec4(0.0);
    vec4 grit  = (ny3 > 0.01) ? (wh_aggregate(q * 1020.0 + 0.28 * crumb.x) * ny3) : vec4(0.0);

    float shape = 0.30 * sheet.x + 0.29 * clump.x + 0.201 * crumb.x + 0.124 * grit.x;
    float amount = load + shape;
    float cover = smoothstep(0.450, 0.603, amount);
    float broken = smoothstep(0.52, 0.83, amount + 0.13 * crumb.x);
    float border = 4.0 * cover * (1.0 - cover);
    float dust = powder * smoothstep(0.10, 0.66, load + 0.49 * shape);
    float damp = smoothstep(-0.14, 0.42, clump.x + 0.52 * sheet.x + 0.24 * crumb.x);
    float splash = smoothstep(0.22, 0.41, crumb.x + 0.62 * grit.x) * smoothstep(0.15, 0.43, load);
    cover = max(cover, 0.65 * splash);
    float weight = clamp(cover + dust * (1.0 - cover), 0.0, 1.0);

    vec3 dry = soil * (0.72 + 0.38 * sheet.x + 0.17 * clump.x + 0.39 * crumb.x + 0.41 * grit.x
                       + 0.15 * broken + 0.12 * damp);
    color = mix(color, dry, weight) * (1.0 - 0.295 * border);
    rough = mix(rough, 0.813 + 0.064 * clump.x + 0.07 * grit.x, weight);
    F = mix(F, vec3(0.019, 0.017, 0.014), weight);
    f90 = mix(f90, vec3(0.18, 0.16, 0.14), weight);

    vec3 local_slope = transpose(rot) * (
        (0.039 * sheet.yzw + 0.064 * clump.yzw + 0.058 * crumb.yzw + 0.043 * grit.yzw)
        * (0.12 + 0.80 * weight + 2.08 * border) + grit.yzw * 0.026);
    vec3 w_slope = wh_grad_to_world(local_slope, has_local, l2w, T, B, fn);
    n = wh_tilt_safe(n, fn, -w_slope);
}

// ---------- Hull panel seams, vents, fasteners, markers & coachwork

float wh_score(vec2 uv)
{
    if (uv.x > 382.0 && uv.y < 295.0)
    {
        vec2 q = uv - vec2(406.0, 122.0);
        float vent = wh_box2(q - vec2(-1.0, 21.2), vec2(12.6, 3.52), 1.1);
        float seam = min(wh_segment(uv, vec2(417.0, 113.0), vec2(427.0, 140.0)),
                         wh_segment(uv, vec2(427.0, 140.0), vec2(438.0, 161.0)));
        seam = min(seam, wh_segment(uv, vec2(438.0, 161.0), vec2(442.0, 173.0)));
        seam = min(seam, wh_segment(uv, vec2(442.0, 173.0), vec2(475.0, 193.0)));
        seam = min(seam, wh_segment(uv, vec2(475.0, 193.0), vec2(472.0, 259.0)));
        float panel = max(wh_strip(wh_box2(q, vec2(9.74, 6.98), 1.6), 0.18, 0.30),
                          wh_strip(seam, 0.125, 0.195));
        return max(max(panel, 0.84 * (1.0 - smoothstep(-0.5, 0.5, vent))),
                   max(wh_stud(uv - vec2(474.27, 195.47), 2.58),
                       wh_stud(uv - vec2(421.6, 170.55), 1.27)));
    }
    if (uv.y > 328.0 && uv.y < 456.0)
    {
        float seam = wh_segment(uv, vec2(33.5, 364.6), vec2(218.0, 364.6));
        seam = min(seam, wh_segment(uv, vec2(228.0, 373.0), vec2(279.0, 404.0)));
        seam = min(seam, wh_segment(uv, vec2(279.0, 404.0), vec2(329.0, 404.0)));
        seam = min(seam, wh_segment(uv, vec2(329.0, 404.0), vec2(377.0, 357.0)));
        float bolts = 0.0;
        if (uv.x < 220.0)
            bolts = wh_stud(vec2(mod(uv.x - 44.0 + 17.0, 34.0) - 17.0, uv.y - 366.33), 1.12);
        float vent = wh_strip(mod(uv.x + uv.y * 0.51, 8.0) - 4.0, 0.73, 0.54)
                   * wh_strip(uv.y - 349.0, 4.0, 1.0)
                   * wh_strip(uv.x - 196.0, 21.0, 0.94);
        return max(max(vent, bolts), wh_strip(seam, 0.235, 0.26));
    }
    return 0.0;
}

void wh_coachwork(vec3 p, bool has_local, vec2 uv, vec3 base, vec3 T, vec3 B, vec3 fn,
                  float dust, float grain, float px_uv,
                  inout vec3 n, inout vec3 albedo, inout vec3 F, inout vec3 f90,
                  inout float rough, inout vec3 emission)
{
    vec2 delta = vec2(max(0.245, px_uv * 0.35), 0.0);
    float d = wh_score(uv);
    if (d > 1.0e-4 || (uv.x > 380.0 && uv.y < 297.0) || (uv.y > 326.0 && uv.y < 458.0))
    {
        vec2 grad = vec2(wh_score(uv + delta) - wh_score(uv - delta),
                         wh_score(uv + delta.yx) - wh_score(uv - delta.yx));
        n = wh_tilt_safe(n, fn, 0.472 * (grad.x * T + grad.y * B));
        albedo *= 1.0 - 0.77 * d;
        F *= 1.0 - 0.69 * d;
        rough = min(0.85, rough + 0.187 * d);
    }
    // Side amber marker lamps on upper body
    if (uv.x > 421.0 && uv.x < 446.0 && uv.y > 98.0 && uv.y < 116.0)
    {
        vec2 q = uv - vec2(430.0, 105.52);
        if (q.x > 3.0)
            q -= vec2(8.6, 3.22);
        float r = length(q);
        float lamp = 1.0 - smoothstep(2.25, 2.74, r);
        float edge = wh_strip_aa(r - 3.51, 0.275, 0.36, px_uv * 0.35);
        emission += lamp * vec3(0.32, 0.198, 0.069) * (0.34 + 0.31 * cos(r * 2.43) + 0.27 * wh_strip(q.y, 0.13, 0.23));
        albedo = mix(albedo, vec3(0.134), edge);
        F = mix(F, vec3(0.19, 0.169, 0.128), edge);
    }
    // Seat upholstery base fallback (for portions outside R6 cabin inner pads)
    bool in_seat_base = (uv.x < 144.0 && uv.y < 161.0) &&
                        (!has_local || (p.x < 0.152 && p.z > 0.319 && abs(p.y) < 0.308));
    if (in_seat_base && (!has_local ? (base.b > base.g * 0.85 || base.r > 0.25) : true))
    {
        float stitch = wh_strip_aa(fract(uv.x * 0.531) - 0.5, 0.16, 0.074, px_uv * 0.25);
        vec2 a = uv - vec2(98.4, 56.0);
        if (uv.x < 69.0)
            a.x = uv.x - 44.0;
        float pad = wh_strip(a.y, 10.0, 1.95) * wh_strip(a.x, 21.0, 1.0);
        float cushion = sin(a.x * 1.28) * pad;
        float thread = cos(uv.x * 6.1) * cos(uv.y * 5.4) * (1.0 - smoothstep(0.35, 1.1, px_uv));
        float seam = wh_strip(abs(a.y) - 12.0, 0.34, 0.38) * wh_strip(a.x, 21.0, 1.0);
        vec3 cloth_col = pow(max(base, vec3(0.001)), vec3(2.03)) * (0.97 + 0.087 * thread + 0.07 * grain + 0.108 * cushion);
        albedo = mix(albedo, cloth_col, 0.89);
        albedo = mix(albedo, vec3(0.124, 0.119, 0.093), seam * stitch * 0.52);
        n = wh_tilt_safe(n, fn, T * (0.246 * cushion + 0.024 * thread));
        rough = 0.69 + 0.05 * grain;
        F = vec3(0.021);
        f90 = vec3(0.36, 0.35, 0.32);
    }
    if (has_local && p.x > 0.12 && p.x < 0.279 && abs(p.y) < 0.305 && p.z > 0.468 && p.z < 0.60)
    {
        albedo *= 0.695;
        F = vec3(0.023);
        f90 = vec3(0.30);
        rough = 0.544;
    }
    // Ribbed radiator / exhaust grille section
    if (uv.x > 449.0 && uv.y > 401.0 && uv.y < 467.0)
    {
        float ny_rip = 1.0 - smoothstep(0.6, 2.2, px_uv);
        float ripple = sin(uv.x * 1.82) * ny_rip;
        albedo = pow(max(base, vec3(0.001)), vec3(2.05)) * (0.94 + 0.28 * ripple + 0.10 * dust);
        F = vec3(0.068, 0.066, 0.059);
        f90 = vec3(0.70, 0.72, 0.70);
        rough = 0.473;
        n = wh_tilt_safe(n, fn, T * cos(uv.x * 1.82) * 0.61 * ny_rip);
    }
}

// ---------- Lower body castings, inner fender housings, and rear bumper

float wh_trim_top(float x)
{
    if (x < 178.0) return mix(389.0, 391.0, smoothstep(74.0, 103.0, x));
    if (x < 206.0) return mix(391.0, 406.0, wh_sat((x - 178.0) / 28.0));
    if (x < 231.0) return 406.0;
    if (x < 258.0) return mix(406.0, 423.0, wh_sat((x - 231.0) / 27.0));
    if (x < 354.0) return 423.0;
    if (x < 378.0) return mix(423.0, 403.0, wh_sat((x - 354.0) / 24.0));
    if (x < 412.0) return 403.0;
    if (x < 446.0) return mix(403.0, 380.0, wh_sat((x - 412.0) / 34.0));
    return mix(380.0, 374.0, wh_sat((x - 446.0) / 62.0));
}

void wh_rocker(vec2 st, vec3 p, bool has_local, vec3 T, vec3 B, vec3 fn, vec3 base,
               float grain, float cloud, float patches, float px, float px_uv,
               inout vec3 albedo, inout vec3 F, inout vec3 f90, inout float rough, inout vec3 n)
{
    if ((has_local && abs(p.y) < 0.30) || st.x < 76.0 || st.y < 373.0 || st.y > 476.0)
        return;
    if ((st.x < 168.0 && st.y > 402.0) ||
        (st.x < 207.0 && st.y > 405.0 + 1.48 * (st.x - 168.0)) ||
        (st.x > 452.0 && st.y > 393.0) ||
        (st.x > 396.0 && st.y > 474.0 - 1.18 * (st.x - 383.0)))
        return;

    float dist = st.y - wh_trim_top(st.x);
    float trim = smoothstep(-0.72, 0.32, dist);
    if (trim <= 0.0001)
        return;

    float lip = wh_strip_aa(dist - 1.15, 0.36, 0.55, px_uv * 0.4);
    float chamfer = wh_strip_aa(dist - 2.0, 0.23, 0.40, px_uv * 0.4);
    float recess = wh_box2(st - vec2(307.7, 460.1), vec2(60.0, 3.92), 2.42);
    float in_step = 1.0 - smoothstep(-0.36, 0.57, recess);
    float edge = wh_strip_aa(recess, 0.26, 0.52, px_uv * 0.4);
    float tread = wh_strip_aa(fract(st.x * 0.362) - 0.5, 0.112, 0.08, px_uv * 0.25) * in_step;
    float top = wh_segment(st, vec2(244.0, 437.7), vec2(372.0, 437.7));
    top = min(top, wh_segment(st, vec2(244.0, 437.7), vec2(175.0, 395.0)));
    top = min(top, wh_segment(st, vec2(372.0, 437.7), vec2(451.0, 381.0)));
    float join = wh_strip_aa(top, 0.30, 0.51, px_uv * 0.4);
    float pin = min(length(st - vec2(265.0, 426.5)), length(st - vec2(346.0, 426.5)));
    pin = min(pin, length(st - vec2(305.5, 426.5)));
    float socket = wh_strip_aa(pin - 1.16, 0.19, 0.30, px_uv * 0.35);

    float l = dot(base, vec3(0.25, 0.60, 0.15));
    vec3 original = pow(max(base, vec3(0.001)), vec3(2.10));
    float tint = base.r - base.b;
    float warm = smoothstep(0.015, 0.088, tint + 0.023 * grain + 0.02 * patches);
    float chalk = smoothstep(0.116, 0.263, l);
    float low_edge = smoothstep(462.0, 471.0, st.y);
    float dust = wh_sat(0.39 + 0.45 * patches + 0.15 * grain + 0.22 * cloud);
    float weather = wh_sat(warm * (0.87 + 0.44 * patches + 0.25 * grain) + 0.23 * chalk);
    float flecks = smoothstep(0.22, 0.60, wh_noise(p * 278.0) * wh_nyquist(278.0, px) + 0.39 * grain + 0.46 * patches);
    float grit = weather * (0.63 + 0.76 * flecks + 0.47 * dust);

    vec3 rubber = original * vec3(1.10, 1.08, 1.04) + vec3(0.0017, 0.0018, 0.0022);
    rubber *= 1.0 + 0.145 * grain + 0.104 * patches + 0.066 * cloud;
    rubber += vec3(0.071, 0.038, 0.006) * grit;
    rubber += vec3(0.044, 0.027, 0.008) * low_edge * flecks;
    rubber *= 1.0 - 0.39 * join - 0.16 * lip;

    float sill = wh_strip(st.y - 464.0, 1.26, 1.89) * wh_strip(st.x - 307.4, 60.0, 4.0);
    float shoulder = wh_strip(st.y - 451.8, 0.37, 1.48) * wh_strip(st.x - 307.0, 60.0, 4.0);
    float outer = wh_strip(top - 1.26, 0.22, 0.64);
    float abrasion = wh_sat((0.31 + dust + 0.33 * grain) * (0.69 * edge + 0.48 * chamfer + 0.47 * outer + 0.63 * sill + 0.23 * shoulder));
    rubber *= 1.0 - 0.24 * in_step - 0.24 * tread;
    rubber += vec3(0.038, 0.035, 0.029) * abrasion;
    rubber = mix(rubber, vec3(0.004), socket);
    rubber += vec3(0.016, 0.016, 0.014) * wh_strip(pin, 0.59, 0.18);

    float polish = wh_sat(0.55 * sill + 0.30 * edge + 0.45 * shoulder + 0.31 * chamfer + 0.16 * chalk);
    albedo = mix(albedo, rubber, trim);
    F = mix(F, vec3(0.016 + 0.026 * polish + 0.014 * abrasion), trim);
    f90 = mix(f90, vec3(0.24 + 0.22 * polish + 0.14 * abrasion), trim);
    rough = mix(rough, clamp(0.758 + 0.059 * grain + 0.042 * patches + 0.041 * warm - 0.236 * polish - 0.066 * abrasion, 0.45, 0.89), trim);
    vec3 bump = T * (0.061 * grain + 0.111 * tread) + B * (0.045 * patches + 0.112 * chamfer - 0.111 * lip + 0.168 * join + 0.155 * edge);
    n = wh_tilt_safe(n, fn, trim * bump);
}

float wh_indentation(vec2 s, int region)
{
    float d = 100.0;
    if (region == 1)
    {
        vec2 q = s - vec2(s.x < 113.0 ? 67.5 : 159.5, 478.0);
        d = wh_box2(q, vec2(10.28, 9.12), 1.38);
        float rib = wh_segment(s, vec2(85.0, 451.4), vec2(168.0, 451.4));
        rib = min(rib, wh_segment(s, vec2(84.9, 451.4), vec2(75.4, 439.0)));
        float boss = wh_stud(s - vec2(136.9, 467.7), 2.08);
        float flange = wh_strip(abs(d) - 1.47, 0.13, 0.24);
        return max(max(0.74 * wh_strip(d, 0.235, 0.29) + 0.20 * flange, 0.81 * boss),
                   0.66 * wh_strip(rib, 0.24, 0.37));
    }
    if (region == 2)
    {
        if (s.y > 44.0)
        {
            vec2 q = s - vec2(482.5, 75.5);
            float lines = wh_strip(mod(q.y + 1.38, 2.62) - 1.31, 0.47, 0.27)
                        * wh_strip(q.x, 6.0, 0.37) * wh_strip(q.y, 5.63, 0.52);
            return max(0.83 * lines, wh_strip(wh_box2(q, vec2(7.6, 6.57), 0.97), 0.29, 0.32));
        }
        d = wh_segment(s, vec2(428.4, 1.0), vec2(428.4, 18.9));
        d = min(d, wh_segment(s, vec2(428.4, 18.9), vec2(440.3, 18.9)));
        d = min(d, wh_segment(s, vec2(440.3, 18.9), vec2(440.3, 26.3)));
        d = min(d, wh_segment(s, vec2(440.3, 26.3), vec2(429.0, 26.3)));
        d = min(d, wh_segment(s, vec2(429.0, 26.3), vec2(429.0, 43.0)));
        d = min(d, abs(s.x - 471.3));
        float vents = wh_strip(mod(s.y - 29.0, 3.28) - 1.64, 0.61, 0.28)
                    * wh_strip(s.y - 33.8, 4.57, 0.30) * wh_strip(s.x - 434.5, 3.93, 0.29);
        float boss = wh_stud(s - vec2(482.3, 26.6), 6.65);
        return max(max(boss, 0.91 * vents), wh_strip(d, 0.28, 0.28));
    }
    if (region == 3)
    {
        vec2 q = vec2(mod(s.x - 43.0, 14.48) - 7.24, s.y - 425.55);
        float slot = wh_box2(q, vec2(6.09, 4.34), 1.03);
        float inset = (0.69 * wh_strip(slot, 0.21, 0.29) + 0.33 * (1.0 - smoothstep(-0.42, 0.20, slot)))
                    * wh_strip(s.x - 79.0, 35.97, 0.24);
        float seam = wh_strip(abs(s.x - 79.0) - 37.51, 0.29, 0.24);
        return max(seam, max(inset, 0.68 * wh_stud(vec2(abs(s.x - 79.0) - 43.26, s.y - 420.3), 1.71)));
    }
    if (region == 4)
    {
        if (s.x >= 87.0)
        {
            float transverse = wh_strip(s.y - 219.35, 0.27, 0.25);
            float ridge = wh_strip(abs(s.x - 106.05) - 9.35, 0.22, 0.26);
            return max(wh_stud(s - vec2(108.55, 231.43), 2.48), max(transverse, 0.55 * ridge));
        }
        if (s.x > 73.0)
            return wh_stud(vec2(s.x - 80.57, abs(s.y - 198.36) - 11.54), 1.65);
        d = wh_box2(s - vec2(43.0, 180.6), vec2(23.61, 14.38), 1.84);
        return max(wh_stud(s - vec2(43.0, 178.99), 2.65), wh_strip(d, 0.26, 0.24));
    }
    return 0.0;
}

void wh_lower_body(vec2 s, vec3 p, bool has_local, vec3 T, vec3 B, vec3 fn, vec3 base,
                   float grain, float patches, float cloud, float px, float px_uv,
                   inout vec3 n, inout vec3 albedo, inout vec3 F, inout vec3 f90, inout float rough)
{
    int zone = 0;
    if (s.x < 217.0 && s.y > 437.0 && s.y < 496.0)
        zone = 1;
    if (s.x > 404.0 && s.y < 93.0 && (!has_local || p.z < 0.30))
        zone = 2;
    if (s.x > 21.0 && s.x < 136.0 && s.y > 402.0 && s.y < 436.0 && (!has_local || p.x < -0.90))
        zone = 3;
    if (s.x < 131.0 && s.y > 170.0 && s.y < 252.0 && (!has_local || p.x < -0.74))
        zone = 4;
    if (zone == 0)
        return;

    vec2 h = vec2(max(0.23, px_uv * 0.35), 0.0);
    float groove = wh_indentation(s, zone);
    vec2 g = vec2(wh_indentation(s + h, zone) - wh_indentation(s - h, zone),
                  wh_indentation(s + h.yx, zone) - wh_indentation(s - h.yx, zone));
    float edge = length(g);
    float oxide = smoothstep(0.014, 0.099, base.r - base.b);
    float grit = wh_noise(p * 349.0) * wh_nyquist(349.0, px) + 0.41 * grain + 0.35 * patches;
    float worn = wh_sat(0.63 + cloud * 0.58 + 0.48 * patches + 0.54 * grain);
    float mud = wh_sat(oxide * (0.52 + 0.62 * worn) + smoothstep(0.35, 0.59, grit) * 0.28);
    float scuff = 0.0;
    vec3 steel = vec3(0.19, 0.178, 0.147);

    if (zone <= 2)
    {
        albedo = pow(max(base, vec3(0.001)), vec3(1.86)) * (1.0 + 0.39 * patches + 0.27 * cloud + 0.19 * grain);
        albedo += vec3(0.009, 0.008, 0.006) + vec3(0.058, 0.035, 0.010) * mud;
        if (zone == 1)
            albedo *= 0.84;
        rough = 0.573 + 0.055 * grain + 0.11 * mud;
        F = vec3(0.032, 0.031, 0.028);
        f90 = vec3(0.42, 0.40, 0.36);
    }
    else
    {
        float ny_b = 1.0 - smoothstep(0.3, 1.5, px_uv);
        float brush = ((zone == 4) ? wh_noise(vec3(s * vec2(6.7, 0.18), 1.65))
                                   : wh_noise(vec3(s * vec2(0.18, 6.7), 1.65))) * ny_b;
        scuff = smoothstep(0.24, 0.54, brush + 0.34 * patches + 0.26 * grain);
        albedo *= 0.94 + 0.38 * brush + 0.16 * patches + 0.11 * grain;
        albedo += vec3(0.027, 0.015, 0.003) * mud;
        F = mix(vec3(0.041), vec3(0.137, 0.131, 0.12), smoothstep(0.185, 0.68, base.r));
        f90 = mix(vec3(0.58), vec3(0.84, 0.84, 0.82), smoothstep(0.185, 0.68, base.r));
        rough = 0.475 + 0.07 * grain + 0.093 * patches - 0.103 * scuff;
    }

    float polish = wh_sat(edge * worn * 0.43 + 0.22 * scuff);
    albedo = mix(albedo, steel, polish) * (1.0 - 0.78 * groove);
    F = mix(F, vec3(0.165), polish) * (1.0 - 0.79 * groove);
    f90 = mix(f90, vec3(0.88), polish);
    rough = clamp(rough - 0.15 * polish + 0.17 * groove, 0.27, 0.84);
    n = wh_tilt_safe(n, fn, (0.48 * g.x + 0.045 * grain) * T + (0.48 * g.y + 0.024 * grit) * B);
}

// ---------- R5/R7/R8 Underbody liner & door-step kick plate

void wh_underbody(vec3 p, bool has_local, mat3 l2w, vec2 st, vec3 base, vec3 T, vec3 B,
                  vec3 body_n, vec3 fn, float region, bool liner, float px, float px_uv,
                  inout vec3 color, inout vec3 F, inout vec3 f90, inout float rough, inout vec3 n)
{
    vec3 coat = vec3(0.014, 0.016, 0.019);
    float spec = 0.026;
    float gloss = 0.715;
    float warm = smoothstep(0.008, liner ? 0.095 : 0.106, base.r - base.b);
    float lgt = smoothstep(0.085, 0.336, base.r);
    float gr = wh_noise(p * 1180.0) * wh_nyquist(1180.0, px);
    float wash = wh_noise(p * 67.0) * wh_nyquist(67.0, px);
    vec3 normal = body_n;
    float mass = 0.052 + 0.419 * warm + 0.164 * lgt;
    float coat_f90 = 0.24;

    if (liner)
    {
        coat *= 0.78 + 0.21 * wash + 0.23 * gr;
        gloss = 0.782 + 0.057 * gr;
        mass += 0.041;
        coat_f90 = 0.20;
    }
    else
    {
        float u = st.x;
        float d = st.y - wh_trim_top(u);
        float seam = st.y - 437.7 + max(0.0, u - 372.0) * 0.718 + max(0.0, 244.0 - u) * 0.619;
        float seam2 = seam - 14.65;
        float middle = wh_strip(u - 307.65, 62.8, 1.82);
        float split = min(abs(u - 371.65), abs(u - 243.6));
        float part = wh_strip_aa(split, 0.16, 0.44, px_uv * 0.35) * smoothstep(0.0, 1.0, seam);
        float bead = wh_strip_aa(seam - 15.9, 0.33, 0.51, px_uv * 0.35);

        // R8 7 recessed mounting sockets along upper & angled flanges
        float socket = min(min(length(st - vec2(266.0, 426.5)), length(st - vec2(346.5, 426.5))),
                           length(st - vec2(305.5, 426.5)));
        socket = min(socket, min(length(st - vec2(208.5, 409.5)), length(st - vec2(226.5, 409.5))));
        socket = min(socket, min(length(st - vec2(382.0, 407.5)), length(st - vec2(403.0, 407.5))));
        float pin = wh_strip_aa(socket, 1.08, 0.36, px_uv * 0.35);
        float pin_rim = wh_strip_aa(socket - 1.08, 0.19, 0.32, px_uv * 0.35);

        float channel = wh_box2(st - vec2(307.7, 460.1), vec2(60.0, 3.92), 2.42);
        float step_edge = wh_strip_aa(channel, 0.32, 0.53, px_uv * 0.35);
        float foot = 1.0 - smoothstep(-0.31, 0.68, channel);
        float bars = wh_strip_aa(fract(u * 0.362) - 0.5, 0.11, 0.091, px_uv * 0.25) * foot;
        float drain = wh_box2(vec2(mod(u - 246.0, 4.92) - 2.46, st.y - 445.7), vec2(1.38, 2.8), 0.8);
        float slot = (1.0 - smoothstep(-0.20, 0.44, drain)) * wh_strip(u - 260.78, 14.54, 0.30);
        float slot_rim = wh_strip_aa(drain, 0.21, 0.32, px_uv * 0.35) * wh_strip(u - 260.78, 14.54, 0.30);
        float lip = wh_strip_aa(seam, 0.36, 0.52, px_uv * 0.35) + wh_strip_aa(seam2, 0.28, 0.54, px_uv * 0.35);
        float edging = wh_strip_aa(seam - 1.01, 0.24, 0.43, px_uv * 0.35)
                     + wh_strip_aa(seam2 - 1.0, 0.24, 0.53, px_uv * 0.35);
        float inlay = smoothstep(0.08, 1.1, seam) * (1.0 - smoothstep(-0.86, 0.32, seam2));
        float lower = smoothstep(0.14, 2.2, seam2);
        float gloss_line = wh_strip_aa(d - 1.35, 0.39, 0.62, px_uv * 0.35);
        float scratch = smoothstep(-0.14, 0.31, wash + 0.70 * gr);

        coat = mix(vec3(0.013, 0.015, 0.021), vec3(0.026, 0.029, 0.034), lower);
        coat = mix(coat, vec3(0.009, 0.011, 0.012), inlay);
        coat *= 1.0 + 0.29 * gr + 0.17 * wash - 0.52 * lip - 0.66 * part;
        coat += vec3(0.045, 0.042, 0.039) * (0.54 + 0.46 * scratch) * (edging + 0.63 * gloss_line);
        gloss = 0.535 + 0.204 * inlay + 0.118 * lower - 0.155 * edging + 0.07 * gr;
        spec = 0.035 - 0.011 * inlay + 0.016 * edging;
        mass += 0.084 * lower - 0.052 * inlay - 0.061 * lip;

        float scrape = (0.17 + 0.91 * scratch) * (0.61 * bead + 0.46 * edging + 0.62 * step_edge + 0.42 * slot_rim + 0.61 * gloss_line);
        float polished = wh_strip(st.y - 464.7, 0.60, 1.41) * middle;
        coat *= 1.0 - 0.68 * foot + 0.21 * bars - 0.79 * slot;
        coat += vec3(0.062, 0.055, 0.044) * (scrape + polished * (0.45 + 0.53 * scratch));
        coat = mix(coat, vec3(0.003), pin) + vec3(0.035) * pin_rim + vec3(0.018) * wh_strip(socket, 0.45, 0.23);

        float wear = smoothstep(0.24, 0.46, 0.36 * wash + 0.59 * wh_noise(p * 193.0) * wh_nyquist(193.0, px) + 0.47 * gr);
        float scuff_zone = 0.42 * inlay + 0.51 * step_edge + 0.65 * edging;
        coat += vec3(0.058, 0.046, 0.026) * scuff_zone * wear;
        gloss -= 0.22 * polished + 0.21 * scrape + 0.11 * bars;
        spec += 0.04 * scrape + 0.024 * polished;
        mass += 0.092 * inlay + 0.080 * lower - 0.29 * foot - 0.18 * slot - 0.16 * pin;

        // R7 grained charcoal polymer upper guard + softer rubber insert + boot scuffs
        float upper = 1.0 - smoothstep(-0.25, 0.38, seam);
        float kick = wh_sat(upper + inlay);
        vec4 pebble = wh_aggregate(p * 676.0) * wh_nyquist(676.0, px);
        vec4 fine = wh_aggregate(p * 1540.0) * wh_nyquist(1540.0, px);
        vec3 kick_slope = wh_grad_to_world((0.100 * pebble.yzw + 0.046 * fine.yzw) * kick, has_local, l2w, T, B, fn);

        float drag = wh_noise(vec3(p.x * 59.0, p.y * 210.0, (p.z + 0.05 * p.x) * 891.0)) * wh_nyquist(320.0, px);
        float rub = smoothstep(0.01, 0.32, wh_noise(p * 24.0) + 0.64 * wash + 0.18 * drag);
        float toes = wh_strip(u - 312.0, 35.0, 18.0) * wh_strip(st.y - 446.0, 6.0, 8.0);
        float boot = rub * toes * (0.42 + 0.75 * drag + 0.38 * gr);
        float chalk = smoothstep(0.21, 0.47, drag + 0.20 * wash + 0.22 * gr);

        float mark = wh_segment(st, vec2(286.9, 443.1), vec2(291.8, 445.3));
        mark = min(mark, wh_segment(st, vec2(287.7, 444.0), vec2(289.3, 444.74)));
        mark = min(mark, wh_segment(st, vec2(340.0, 434.3), vec2(348.0, 432.4)));
        float scar = wh_strip_aa(mark, 0.064, 0.109, px_uv * 0.35) * smoothstep(-0.31, 0.06, wash + 0.52 * gr);
        float abrasion = wh_sat(0.31 * boot + 0.14 * toes * chalk + 0.52 * scar + 0.14 * edging);
        float bare = wh_sat(pin + pin_rim + slot + slot_rim + lip + part + 0.89 * gloss_line + 0.90 * edging);

        vec3 polymer = mix(vec3(0.014, 0.0144, 0.0149), vec3(0.008, 0.0086, 0.0092), inlay);
        polymer *= 1.0 + 0.50 * pebble.x + 0.24 * gr + 0.16 * wash + 0.12 * drag;
        polymer += vec3(0.069, 0.055, 0.041) * abrasion;
        float swipe = min(wh_segment(st, vec2(292.0, 441.1), vec2(306.0, 444.3)),
                          wh_segment(st, vec2(322.4, 448.9), vec2(335.9, 445.2)));
        float rubber_wear = wh_strip(swipe, 0.23, 1.17) * smoothstep(-0.11, 0.31, drag + 0.44 * gr + 0.53 * pebble.x + 0.30 * wash);
        polymer += vec3(0.038, 0.031, 0.023) * rubber_wear;
        polymer *= 1.0 - 0.18 * wh_strip(seam + 1.4, 0.23, 0.87);

        float face_m = kick * (1.0 - bare);
        coat = mix(coat, polymer, face_m);
        gloss = mix(gloss, 0.773 + 0.072 * pebble.x + 0.053 * gr + 0.042 * inlay - 0.16 * boot - 0.08 * rub - 0.135 * rubber_wear, face_m);
        spec = mix(spec, 0.019 + 0.008 * boot, face_m);

        float treads = bars * (0.42 + 0.33 * rub + 0.26 * drag + 0.21 * gr);
        coat = mix(coat, vec3(0.009, 0.011, 0.012) * (1.0 + 0.23 * gr) + vec3(0.025, 0.023, 0.019) * treads, foot);
        gloss = mix(gloss, 0.692 - 0.188 * treads + 0.06 * drag, foot);
        spec = mix(spec, 0.019 + 0.044 * treads, foot);
        mass += 0.026 * kick + 0.048 * inlay - 0.064 * boot;
        coat_f90 = mix(0.24, 0.44, wh_sat(scrape + polished + treads));

        // R8 normal handoff: yield macro step normal to R8 displaced geometry inside [203..410]
        float lean = (u > 372.0) ? 0.718 : ((u < 244.0) ? -0.619 : 0.0);
        vec3 across = wh_safe_norm(B + lean * T, B);
        float geo = smoothstep(203.0, 218.0, u) * (1.0 - smoothstep(395.0, 410.0, u));
        vec3 basis_n = body_n;
        if (has_local)
        {
            float ramp = smoothstep(451.0, 455.0, st.y);
            float cap = smoothstep(370.0, 379.0, u) * (1.0 - smoothstep(381.0, 387.0, u))
                      + smoothstep(230.0, 235.0, u) * (1.0 - smoothstep(238.0, 244.0, u));
            float step_mask = wh_strip(u - 307.5, 64.0, 9.0);
            float rise = ramp * (1.0 - smoothstep(461.0, 465.0, st.y));
            float fall = smoothstep(462.0, 467.0, st.y);
            vec3 bent_l = normalize(vec3(0.78 * cap * ramp * (p.x >= 0.0 ? 1.0 : -1.0),
                                         p.y >= 0.0 ? 1.0 : -1.0,
                                         (0.98 * rise - 0.85 * fall) * step_mask));
            vec3 bent_w = wh_safe_norm(l2w * bent_l, body_n);
            basis_n = wh_safe_norm(mix(body_n, bent_w, (1.0 - geo) * 0.93 * smoothstep(434.0, 447.0, st.y)), body_n);
        }
        vec3 step_tilt = kick_slope + T * (0.16 * slot_rim) - B * (0.12 * bead)
                       - (1.0 - geo) * across * (0.49 * wh_raised(seam, 0.91) + 0.43 * wh_raised(seam2, 1.17)
                                                 - 0.27 * wh_raised(d - 1.35, 0.79));
        normal = wh_tilt_safe(basis_n, fn, step_tilt);
    }

    vec3 f = vec3(spec);
    vec3 f90_u = vec3(coat_f90);
    wh_soil_layer(p, mass, liner ? 0.51 : 0.43,
                  liner ? vec3(0.095, 0.069, 0.031) : vec3(0.117, 0.086, 0.041), 0.9,
                  has_local, l2w, T, B, fn, px, coat, f, f90_u, gloss, normal);
    color = mix(color, coat, region);
    F = mix(F, f, region);
    f90 = mix(f90, f90_u, region);
    rough = mix(rough, gloss, region);
    n = wh_safe_norm(mix(n, normal, region), fn);
}

// ---------- R6 Cabin interior (seats, spine, dash, hood plate, walls, vents, switches)

void wh_cabin(vec3 p, bool has_local, mat3 l2w, vec2 s, vec3 base, vec3 normal, vec3 fn,
              vec3 T, vec3 B, float bevel, float grit, float speck, float tone, float px, float px_uv,
              inout vec3 n, inout vec3 col, inout vec3 F, inout vec3 f90, inout float rough, inout vec3 glow)
{
    float u = s.x;
    float v = s.y;
    float ay = abs(p.y);
    vec4 tooth = wh_aggregate(p * 1090.0) * wh_nyquist(1090.0, px);
    vec3 pores = wh_grad_to_world(tooth.yzw, has_local, l2w, T, B, fn);
    float grain = 0.64 * grit + 0.36 * tooth.x;
    float fleck = smoothstep(0.13, 0.39, 0.61 * grain + 0.52 * speck + 0.55 * tone);
    float rub = smoothstep(0.38, 0.89, bevel + 0.31 * grain + 0.29 * speck);
    float var = 1.0 + 0.14 * speck + 0.11 * tone + 0.16 * grain;

    // 1. Woven seat insert and bound indigo vinyl cushions
    if (u > 2.0 && u < 128.0 && v > 78.0 && v < 138.0 &&
        (!has_local || (ay > 0.075 && ay < 0.30 && p.z > 0.31 && p.x < 0.153)))
    {
        bool back = u < 71.0;
        vec2 q = s - vec2(back ? 26.0 : 111.4, 107.15);
        vec2 ext = back ? vec2(19.4, 10.2 - 0.27 * q.x) : vec2(12.1, 17.1);
        float pad = wh_box2(q, ext, 5.0);
        vec2 side = s - vec2(back ? 60.1 : 84.25, 107.1);
        side.y = abs(side.y) - 21.35;
        vec2 end_size = vec2(back ? 10.9 : 9.23, 6.73);
        float bolster = wh_box2(side, end_size, 5.7);
        vec3 dir = wh_rolled(q, ext, 5.0, T, B);
        if (bolster < pad)
            dir = wh_rolled(side, end_size, 5.7, T, B * (v >= 107.1 ? 1.0 : -1.0));
        float d = min(pad, bolster);
        float trim = back ? min(u - 25.0, min(v - 84.0, 130.0 - v)) : min(v - 80.6, 133.8 - v);
        float binding = wh_strip_aa(trim - 0.73, 0.12, 0.16, px_uv * 0.35);
        float bound = 1.0 - smoothstep(-0.10, 0.27, trim);
        float narrow = wh_box2(vec2(u - 36.0, abs(v - 107.1) - 21.42), vec2(14.82, 3.87), 3.7);
        d = min(d, narrow);
        float edge = wh_strip_aa(d, 0.21, 0.43, px_uv * 0.35);
        float seam = wh_strip_aa(d + 1.14, 0.07, 0.09, px_uv * 0.30);
        float stitch = seam * wh_strip_aa(fract((q.x + q.y) * 0.82) - 0.5, 0.24, 0.092, px_uv * 0.25);

        float ny_yarn = 1.0 - smoothstep(0.25, 0.75, px_uv);
        vec2 thread = s * vec2(2.14, 2.40);
        vec2 yarn = cos(2.0 * WH_PI * thread) * ny_yarn;
        float weave = 0.49 * yarn.x + 0.40 * yarn.y + 0.25 * cos(WH_PI * (thread.x + thread.y)) * ny_yarn;
        float stripe = mod(q.x + 2.51, 5.02) - 2.51;
        float ribs = (1.0 - smoothstep(-4.0, -2.0, pad)) * wh_strip(q.y, 12.2, 1.6);
        float channel = wh_strip_aa(stripe, 0.20, 0.43, px_uv * 0.35) * ribs;
        float shade = smoothstep(-3.1, -0.43, d);
        float cord = wh_strip(u - 71.3, 0.19, 0.77);
        float hem = wh_strip(abs(v - 107.1) - 25.0, 0.29, 0.48);
        float dye = wh_inside_edge(d, px_uv * 0.35);
        float fade = wh_strip(u - 87.0, 13.5, 3.0) * 0.14 + wh_strip(u - 53.0, 11.0, 9.0) * 0.09;

        vec3 textile = vec3(0.143, 0.136, 0.109) * (1.0 + fade + 0.20 * weave + 0.16 * grain + 0.09 * speck - 0.43 * cord - 0.42 * hem);
        vec3 vinyl = vec3(0.019, 0.024, 0.041) * var * (1.0 - 0.57 * channel - 0.32 * shade + 0.12 * cos(stripe * 1.25));
        col = mix(textile, vinyl, dye) * (1.0 - 0.68 * edge - 0.11 * wh_strip(d - 0.94, 0.36, 0.72));
        col += vec3(0.076, 0.071, 0.055) * stitch;
        rough = mix(.815, .695, dye) + 0.041 * grain + 0.11 * channel;
        F = vec3(0.018 + 0.016 * dye);
        f90 = mix(vec3(0.36, 0.35, 0.32), vec3(0.46, 0.48, 0.54), dye);

        col = mix(col, vec3(0.012, 0.014, 0.020) * var, bound);
        col *= 1.0 - 0.28 * wh_strip(trim, 0.20, 0.36);
        col *= 1.0 - 0.23 * wh_strip(d - 0.85, 0.34, 0.92);
        col *= 1.0 - 0.50 * binding;
        col += 0.041 * wh_strip(trim - 1.22, 0.10, 0.12) * wh_strip_aa(fract((u + v) * 0.89) - 0.5, 0.28, 0.10, px_uv * 0.25);
        rough = mix(rough, .641, bound);
        n = wh_tilt_safe(normal, fn,
            dir * (0.40 * exp(-0.55 * (d + 1.3) * (d + 1.3)) - 0.34 * wh_raised(d, 0.74))
            + T * (-0.38 * wh_raised(stripe, 0.61) * ribs - 0.27 * wh_raised(u - 71.3, 1.02))
            + 0.052 * (T * yarn.x + B * yarn.y) * (1.0 - dye) + 0.035 * pores);
        return;
    }

    // 2. Center console spine (7 molded ribs + dark recess)
    if (u > 10.0 && u < 136.0 && v > 29.0 && v < 80.0 &&
        (!has_local || (p.x < 0.165 && p.z > 0.374 && ay < 0.084)))
    {
        if (has_local || (base.r < 0.22 && base.g < 0.24))
        {
            float x = u - (u > 70.0 ? 99.25 : 43.3);
            vec2 q = vec2(x, v - 61.35);
            vec2 extent = vec2(1.77, 11.69);
            float dx = clamp(round(x / 5.91), -3.0, 3.0) * 5.91;
            vec2 cell = q - vec2(dx, 0.0);
            float rib = wh_box2(cell, extent, 1.95);
            float bank = wh_box2(q, vec2(21.8, 13.33), 3.11);
            vec2 slot = s - vec2(126.68, 61.48);
            float inset = wh_box2(slot, vec2(3.04, 8.51), 2.91);
            float edge = min(abs(bank), abs(inset));
            float shine = wh_strip_aa(rib + 0.46, 0.18, 0.30, px_uv * 0.35);
            float low = wh_strip(v - 45.0, 0.31, 0.65) + wh_strip(v - 77.5, 0.31, 0.65);
            float keyline = wh_strip_aa(edge, 0.16, 0.22, px_uv * 0.35);
            float band = wh_inside_edge(rib, px_uv * 0.35);
            float in_bank = wh_inside_edge(bank, px_uv * 0.35);
            float in_slot = wh_inside_edge(inset, px_uv * 0.35);

            vec3 skin = vec3(0.016, 0.018, 0.031) * var;
            col = skin * (1.0 - 0.54 * keyline - 0.44 * low - 0.53 * in_bank + 0.82 * band + 0.22 * shine);
            col = mix(col, vec3(0.003, 0.005, 0.009) * var, in_slot);
            col += vec3(0.028, 0.031, 0.034) * wh_strip(inset - 1.0, 0.10, 0.28) * (0.38 + fleck);
            col += vec3(0.049, 0.044, 0.035) * fleck * (0.28 * shine + 0.39 * rub);
            rough = 0.57 + 0.13 * in_bank - 0.18 * band + 0.07 * grain;
            F = vec3(0.030 + 0.014 * band);
            f90 = vec3(0.42 + 0.14 * band);

            float skirt = 1.0 - smoothstep(42.0, 47.5, v);
            float dash = wh_strip_aa(mod(u - 75.0, 3.9) - 1.95, 0.45, 0.13, px_uv * 0.25) * wh_strip(u - 100.0, 24.6, 0.34);
            float index_mark = dash * max(wh_strip(v - 41.1, 0.91, 0.14), wh_strip(v - 74.1, 0.40, 0.14));
            col = mix(col, vec3(0.011, 0.012, 0.016) * var, skirt);
            col = mix(col, vec3(0.073, 0.061, 0.048) * var, 0.36 * index_mark);
            rough = mix(rough, 0.716, skirt);
            F = mix(F, vec3(0.017), skirt);
            n = wh_tilt_safe(normal, fn,
                0.041 * pores
                + 0.46 * wh_rolled(cell, extent, 1.95, T, B) * exp(-1.27 * (rib + 0.31) * (rib + 0.31))
                - 0.46 * wh_rolled(slot, vec2(3.04, 8.51), 2.91, T, B) * exp(-inset * inset));
            return;
        }
    }

    // 3. Dash top pad (continuous central vent bar + triangular corner demisters)
    if (u < 94.0 && v > 266.0 && v < 350.0 &&
        (!has_local || (p.z > 0.555 && p.x > 0.25 && ay < 0.31)))
    {
        vec2 q = s - vec2(40.75, 266.8);
        float trough = wh_box2(q, vec2(7.45, 30.0), 1.06);
        float mid = wh_strip(q.x, 0.29, 0.56);
        float pitch = mod(q.y + 1.81, 3.65) - 1.825;
        float bar = wh_box2(vec2(abs(q.x) - 2.6, pitch), vec2(1.55, 1.23), 0.36);
        float pad = wh_inside_edge(trough, px_uv * 0.35);
        float chamfer = wh_strip_aa(trough - 0.64, 0.21, 0.40, px_uv * 0.35);
        float seam = min(wh_segment(s, vec2(48.0, 290.0), vec2(57.0, 289.0)),
                         wh_segment(s, vec2(57.0, 289.0), vec2(60.0, 285.0)));
        seam = min(seam, wh_segment(s, vec2(60.0, 285.0), vec2(60.0, 267.0)));
        float crease = wh_strip_aa(seam, 0.10, 0.16, px_uv * 0.35);
        float cut = wh_strip_aa(trough, 0.21, 0.24, px_uv * 0.35);
        float line = wh_strip_aa(abs(q.x) - 5.72, 0.245, 0.29, px_uv * 0.35) * pad;
        float cap = wh_strip(q.x - 4.8, 0.63, 0.17) * pad;
        float lip = wh_strip(q.x + 6.05, 0.41, 0.23) * pad;
        float tick = wh_inside_edge(bar, px_uv * 0.35) * pad;

        vec3 dash = mix(vec3(0.016, 0.020, 0.026), vec3(0.050, 0.053, 0.058), smoothstep(40.0, 66.0, u)) * var;
        col = mix(dash, vec3(0.003, 0.005, 0.007), pad);
        col *= 1.0 - 0.57 * crease - 0.60 * cut;
        col += vec3(0.035, 0.035, 0.032) * chamfer + 0.068 * line + 0.041 * cap + 0.089 * lip;
        col += mix(vec3(0.027, 0.036, 0.030), vec3(0.115, 0.124, 0.095), step(0.0, q.x))
             * tick * (0.75 + 0.23 * cos(q.y * 1.19) + 0.20 * speck);
        col += vec3(0.056, 0.051, 0.045) * fleck * rub;

        vec2 vent = s - vec2(36.8, 327.1);
        float notch = max(max(-0.70 * vent.x - 0.71 * vent.y - 4.0, 0.71 * vent.x - 0.69 * vent.y - 4.0),
                          vent.y + 0.15 * vent.x - 6.0);
        float louvers = wh_strip_aa(mod(vent.y + 0.15 * vent.x + 1.12, 2.22) - 1.11, 0.28, 0.32, px_uv * 0.35);
        col = mix(col, vec3(0.005, 0.005, 0.007) + 0.042 * louvers, wh_inside_edge(notch, px_uv * 0.35));
        col += 0.040 * wh_strip(notch - 0.68, 0.14, 0.24);

        rough = 0.64 - 0.26 * tick - 0.11 * line + 0.073 * grain;
        F = vec3(0.025 + 0.078 * tick + 0.026 * chamfer);
        f90 = vec3(0.36 + 0.34 * tick);
        n = wh_tilt_safe(normal, fn,
            0.046 * pores
            - 0.49 * wh_rolled(q, vec2(7.45, 30.0), 1.06, T, B) * exp(-trough * trough)
            + 0.22 * B * wh_raised(pitch, 1.11) * tick
            - 0.18 * T * wh_raised(q.x, 0.79) * mid);
        return;
    }

    // 4. Recessed hood access plate visible through windshield
    if (u > 418.0 && u < 446.0 && v > 307.0 && v < 344.0 &&
        (!has_local || (p.x > 0.54 && p.x < 0.68 && p.z > 0.577)))
    {
        vec2 q = s - vec2(435.5, 326.1);
        float d = wh_box2(vec2(q.x, q.y * 10.0 / (10.3 + 0.18 * q.x)), vec2(5.68, 10.41), 0.44);
        float l = length(q - vec2(-0.42, -4.39));
        float recess = wh_inside_edge(d, px_uv * 0.35);
        float lip = wh_strip_aa(d, 0.19, 0.31, px_uv * 0.35);
        float flange = wh_strip_aa(l - 4.18, 0.34, 0.36, px_uv * 0.35);
        float notch = wh_strip(q.x + 8.2, 1.8, 0.19) * wh_strip(q.y, 7.61, 0.22);
        float tabs = wh_strip_aa(mod(q.y + 0.98, 1.93) - 0.965, 0.38, 0.14, px_uv * 0.30) * notch;
        float socket = wh_inside_edge(wh_box2(q - vec2(0.86, 4.54), vec2(2.94, 1.98), 0.47), px_uv * 0.35);
        float ring = wh_inside_edge(l - 2.17, px_uv * 0.35);
        float blend = 1.0 - smoothstep(1.7, 3.0, min(d, wh_box2(q - vec2(-8.2, 0.0), vec2(2.0, 7.88), 0.16)));

        vec3 panel_col = mix(vec3(0.056, 0.073, 0.043), vec3(0.012, 0.013, 0.014), max(recess, notch)) * var;
        panel_col += vec3(0.057, 0.052, 0.044) * (flange + 0.70 * lip + 0.75 * tabs + socket);
        panel_col *= 1.0 - 0.83 * ring;
        col = mix(col, panel_col, blend);
        rough = mix(rough, 0.50 + 0.16 * ring + 0.04 * grain, blend);
        F = mix(F, vec3(0.031 + 0.073 * flange), blend);
        f90 = mix(f90, vec3(0.60 + 0.20 * flange), blend);
        n = wh_safe_norm(mix(n, wh_tilt_safe(normal, fn, T * (0.13 * flange) + B * (0.15 * tabs) + 0.04 * pores), blend), fn);
        return;
    }

    // 5. Interior side walls, narrow anodized return, gray pillar strip & 5 rear louvers
    bool rear = (u > 163.0 && u < 274.0 && v > 295.0 && v < 381.0) &&
                (has_local ? (p.z > 0.45 && ay > 0.16) : (v < 362.0 && u > 165.0 && u < 258.0));
    bool front = (u > 316.0 && u < 451.0 && v > 310.0 && v < 408.0) &&
                 (has_local ? (p.z > 0.439 && ay > 0.22) : (u < 395.0 && v < 396.0));
    if (rear || front)
    {
        float dx = rear ? 0.435 : (v < 354.0 ? -0.49 : 1.04);
        float bound = rear ? (235.4 - 0.435 * (v - 337.0))
                           : (v < 354.0 ? (362.0 + 0.49 * (v - 325.0)) : (376.21 - 1.04 * (v - 354.0)));
        float outer = rear ? (bound - u) : (u - bound);
        float width = rear ? 11.8 : 8.9;
        float joint = outer + width;
        float gap = min(abs(outer), abs(joint));
        float coarse = wh_noise(vec3(u * 0.164, v * 0.316, 1.32));
        float scratch = wh_noise(vec3(u * 0.57, v * 0.15, 1.84));
        float paint = smoothstep(-0.16, 0.16, outer);
        float inner = 1.0 - smoothstep(-0.21, 0.21, joint);
        float line = wh_strip_aa(gap, 0.065, 0.20, px_uv * 0.35);
        float ridge = wh_strip_aa(gap - 0.46, 0.084, 0.18, px_uv * 0.35);
        float wear = (0.16 + 0.84 * fleck) * ridge + 0.29 * fleck * rub;

        vec3 olive = vec3(0.065, 0.081, 0.047) * (1.0 + 0.10 * tone + 0.11 * speck + 0.074 * grain + 0.06 * wh_noise(p * 13.0));
        float scar = wh_strip_aa(gap - 0.30, 0.27, 0.29, px_uv * 0.35) * smoothstep(0.12, 0.34, scratch + 0.60 * speck + 0.45 * grain);
        olive *= 1.0 + 0.164 * coarse + 0.101 * scratch;
        vec3 return_paint = vec3(0.038, 0.039, 0.043) * var * (1.0 + 0.15 * coarse + 0.12 * scratch);
        vec3 rail = vec3(0.014, 0.020, 0.029) * var;
        vec3 paint_col = mix(mix(return_paint, rail, inner), olive, paint);
        paint_col *= 1.0 - 0.72 * line;
        paint_col += vec3(0.092, 0.081, 0.062) * scar;
        paint_col *= 1.0 - 0.17 * wh_strip(gap - 0.71, 0.15, 0.61);
        float abrasion = wh_strip(gap - 0.34, 0.18, 1.43) * smoothstep(0.21, 0.46, 0.46 * scratch + 0.73 * speck + 0.35 * grain);
        paint_col += vec3(0.084, 0.080, 0.064) * abrasion;

        float mix_in = rear
            ? (smoothstep(184.0, 217.0, u) * (1.0 - smoothstep(356.0, 375.0, v)) * (1.0 - smoothstep(255.0, 273.0, u)))
            : (smoothstep(313.0, 325.0, u) * (1.0 - smoothstep(395.0, 404.0, v)) * (1.0 - smoothstep(19.0, 32.0, outer)));
        vec3 across = wh_safe_norm((rear ? -T : T) + dx * B, T);
        float roll = wh_raised(outer, 0.43) + wh_raised(joint, 0.51);
        vec3 blended = normal;
        if (rear && has_local)
        {
            float over = smoothstep(323.8, 330.0, v);
            float sy = p.y >= 0.0 ? 1.0 : -1.0;
            vec3 arc_l = normalize(mix(vec3(-0.34, 0.22 * sy, 0.92), vec3(-0.045, 0.88 * sy, 0.47), over));
            vec3 arc_w = wh_safe_norm(l2w * arc_l, normal);
            blended = wh_safe_norm(mix(normal, arc_w, 0.87 * smoothstep(0.58, 0.66, p.z) * smoothstep(0.18, 0.235, ay)), normal);
        }
        vec3 nn = wh_tilt_safe(blended, fn, 0.046 * pores - 0.42 * across * roll + 0.061 * across * ridge);

        // Five short-to-long pressed louvers in the rear side panel
        if (rear && u < 225.0 && v > 335.0 && v < 361.0)
        {
            float slot = 100.0;
            vec2 slope = vec2(0.0);
            for (int i = 0; i < 5; ++i)
            {
                float k = float(i);
                vec2 a = vec2(169.3 + 9.33 * k, 355.2 + 0.46 * k);
                vec2 b = vec2(174.6 + 11.52 * k, 353.7 - 3.79 * k);
                vec2 axis = b - a;
                float h = dot(s - a, axis) / dot(axis, axis);
                vec2 off = s - a - axis * h;
                float wid = (0.42 + 0.195 * k) * (0.73 + 0.46 * wh_sat(h));
                vec2 side_v = off / max(0.18, length(off));
                vec2 cap_v = normalize(axis) * (h >= 0.5 ? 1.0 : -1.0);
                vec2 gap_v = vec2(length(off) - wid, max(-h, h - 1.0) * length(axis));
                vec2 round_e = max(gap_v + 0.26, vec2(0.0));
                float d = min(max(gap_v.x, gap_v.y) + 0.26, 0.0) + length(round_e) - 0.26;
                if (d < slot)
                {
                    slot = d;
                    float w_b = smoothstep(-0.32, 0.32, gap_v.y - gap_v.x);
                    slope = mix(side_v, cap_v, w_b);
                }
            }
            float depth = 1.0 - smoothstep(-0.52, 0.09, slot);
            paint_col *= 1.0 - 0.89 * depth;
            paint_col += vec3(0.041, 0.039, 0.034) * wh_strip_aa(slot - 0.23, 0.143, 0.24, px_uv * 0.35) * (0.32 + fleck);
            nn = wh_tilt_safe(nn, fn, -0.57 * (slope.x * T + slope.y * B) * exp(-slot * slot * 4.12));
            mix_in = max(mix_in, 1.0 - smoothstep(1.2, 2.9, slot));
        }

        col = mix(col, paint_col, mix_in);
        F = mix(F, vec3(0.031 + 0.014 * inner + 0.10 * wear), mix_in);
        f90 = mix(f90, vec3(0.72 + 0.14 * wear), mix_in);
        rough = mix(rough, 0.589 + 0.057 * grain + 0.044 * coarse - 0.04 * inner - 0.116 * wear + 0.091 * line, mix_in);
        n = wh_safe_norm(mix(n, nn, mix_in), fn);
        return;
    }

    // 6. Side door switch panel
    if (u > 274.0 && u < 333.0 && v > 386.0 && v < 405.0 && (!has_local || (p.z > 0.435 && ay > 0.31)))
    {
        vec2 q = s - vec2(305.0, 395.1);
        float line = wh_strip_aa(wh_box2(q, vec2(17.0, 6.28), 1.4), 0.14, 0.24, px_uv * 0.35);
        float cut = wh_inside_edge(wh_box2(q - vec2(-7.9, 0.3), vec2(6.0, 3.91), 1.1), px_uv * 0.35);
        float button = wh_box2(vec2(mod(q.x - 0.82, 4.5) - 2.25, mod(q.y + 4.4, 4.4) - 2.2), vec2(1.71, 1.7), 0.6);
        float keys = wh_inside_edge(button, px_uv * 0.35) * wh_strip(q.x - 7.0, 6.45, 0.16) * wh_strip(q.y, 4.21, 0.13);
        col = vec3(0.014, 0.017, 0.021) * var * (1.0 - 0.85 * line - 0.65 * cut) + keys * vec3(0.041, 0.037, 0.033);
        col *= 1.0 - 0.49 * wh_strip(button + 0.38, 0.12, 0.093) * keys;
        col += 0.019 * fleck;
        F = vec3(0.036);
        f90 = vec3(0.42);
        rough = 0.55 + 0.041 * grain;
        n = wh_tilt_safe(normal, fn, 0.044 * pores + 0.16 * T * keys);
    }

    // 7. Side cabin rail
    if (has_local && p.x > 0.12 && p.x < 0.26 && ay > 0.286 && ay < 0.35 &&
        p.z > 0.444 && p.z < 0.547 && u > 130.0 && u < 202.0 && v > 135.0 && v < 184.0)
    {
        col = vec3(0.012, 0.018, 0.026) * var + 0.044 * fleck * rub;
        F = vec3(0.041);
        f90 = vec3(0.48);
        rough = 0.48 + 0.06 * grain;
        n = wh_tilt_safe(normal, fn, 0.032 * pores);
    }
}

// ---------- R7 Structural rollbar steel, olive bed wings, rear threshold & bed liner

void wh_frame_steel(vec3 p, bool has_local, mat3 l2w, vec3 axis_l, float margin, float joint,
                    float bevel, float grain, float flecks, float cloud, vec3 normal, vec3 fn,
                    vec3 T, vec3 B, float px,
                    out vec3 out_n, out vec3 col, out vec3 F, out vec3 f90, out float rough)
{
    vec3 a = normalize(axis_l);
    vec3 across = p - a * dot(p, a);
    float ny_br = wh_nyquist(1430.0, px);
    float ny_sa = wh_nyquist(370.0, px);
    float brush = wh_noise(across * 1430.0 + a * dot(p, a) * 25.0) * ny_br;
    float satin = wh_noise(across * 370.0 + a * dot(p, a) * 13.0) * ny_sa;
    float mottled = wh_noise(p * 110.0) * wh_nyquist(110.0, px);
    float oxide = 0.38 * cloud + 0.51 * mottled + 0.35 * flecks + 0.29 * grain;
    float rub = wh_sat(0.53 * bevel + 0.65 * margin);
    float polish = smoothstep(0.19, 0.66, rub + 0.21 * oxide);
    float loss = smoothstep(0.45, 0.83, rub + 0.41 * brush + 0.76 * oxide);
    float scuff = smoothstep(0.32, 0.48, brush + 0.23 * satin + 0.18 * cloud) * (0.13 + 0.56 * polish);
    float exposed = wh_sat(loss + 0.41 * scuff);
    float seal = wh_strip(joint, 0.00054, max(0.00055, px * 0.4));
    float pressed = wh_strip(joint - 0.0022, 0.00044, max(0.00062, px * 0.4));

    vec3 graphite = vec3(0.024, 0.027, 0.030) * (1.0 + 0.27 * oxide + 0.23 * satin + 0.17 * brush + 0.16 * grain);
    col = mix(graphite, vec3(0.106, 0.101, 0.089) * (1.0 + 0.20 * brush), exposed);
    col *= 1.0 - 0.76 * seal;
    col += vec3(0.023, 0.024, 0.025) * pressed;
    F = mix(vec3(0.059, 0.064, 0.075), vec3(0.26, 0.27, 0.28), exposed) * (1.0 - 0.76 * seal);
    f90 = mix(vec3(0.76, 0.78, 0.82), vec3(0.92), exposed);
    rough = clamp(0.398 + 0.121 * oxide + 0.055 * brush + 0.065 * satin - 0.051 * polish - 0.061 * exposed + 0.28 * seal, 0.23, 0.77);

    vec4 metal = wh_aggregate(across * 995.0 + a * dot(a, p) * 36.0) * wh_nyquist(995.0, px);
    vec3 m_slope_l = 0.036 * (metal.yzw - a * dot(a, metal.yzw));
    vec3 a_w = has_local ? wh_safe_norm(l2w * a, T) : T;
    vec3 m_slope_w = wh_grad_to_world(m_slope_l, has_local, l2w, T, B, fn) + 0.055 * grain * cross(a_w, normal);
    out_n = wh_tilt_safe(normal, fn, m_slope_w);
}

void wh_structure(vec3 p, bool has_local, mat3 l2w, vec2 s, vec3 base, vec3 normal, vec3 fn,
                  vec3 T, vec3 B, float bevel, float grain, float flecks, float cloud, float px, float px_uv,
                  inout vec3 n, inout vec3 col, inout vec3 F, inout vec3 f90, inout float rough)
{
    float y = abs(p.y);
    float x = p.x;
    float z = p.z;
    float u = s.x;
    float v = s.y;
    float wear = smoothstep(-0.10, 0.34, 0.33 * grain + 0.57 * cloud + 0.48 * flecks);
    float var = 1.0 + 0.16 * grain + 0.19 * cloud + 0.18 * flecks;

    // 1. Roof rollbar bridge, crossbars, sloped windscreen uprights, and steel pillar bands
    bool roof = (u > 259.0 && u < 400.0 && v < 169.0) &&
                (has_local ? (z > 0.673 && x > -0.181 && x < 0.226 && y < 0.241)
                           : (base.r < 0.28 && base.g < 0.30 && abs(base.g - base.b) < 0.04));
    bool wind = (u < 16.0 && v > 341.0) &&
                (has_local ? (x > 0.18 && x < 0.30 && y > 0.207 && z > 0.548) : false);
    bool side = has_local && (y > 0.211 && x > -0.32 && x < -0.122 && v > 311.0 && v < 381.0 && u > 204.0 && u < 270.0);
    bool front = has_local && (y > 0.229 && x > 0.075 && x < 0.308 && z > 0.437 && u > 319.0 && u < 389.0 && v > 316.0 && v < 402.0);
    float boundary = side ? (235.4 - 0.435 * (v - 337.0) - u)
                          : (u - (v < 354.0 ? (362.0 + 0.49 * (v - 325.0)) : (376.21 - 1.04 * (v - 354.0))));
    float width = side ? 11.8 : 8.9;
    float seam = min(-boundary, boundary + width);
    float strip_mask = smoothstep(-0.16, 0.16, seam);

    if (roof || wind || ((side || front) && strip_mask > 0.0))
    {
        if (roof && has_local && u > 380.0 && x > 0.18 && z > 0.716)
            return;
        bool crossbar = has_local && (x < -0.114 || x > 0.172);
        vec3 axis = roof ? (crossbar ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0))
                         : vec3(side ? 0.43 : -0.39, (p.y >= 0.0 ? -0.40 : 0.40), 1.0);
        float gap = roof ? (has_local ? abs(y - 0.19) : 0.05) : abs(z - 0.713);
        vec3 frame_n = normal;
        if (side || front)
        {
            frame_n = wh_safe_norm(mix(normal, n, 0.76), normal);
            gap = abs(z - 0.719);
        }
        float edge = roof ? (has_local ? min(abs(z - 0.722), abs(z - 0.705)) : 0.01) : (seam * 0.00343);
        float margin = 1.0 - smoothstep(0.0002, 0.0027, edge);
        if (roof && has_local)
        {
            float lip = crossbar ? min(abs(x - (x < 0.0 ? -0.176 : 0.222)), abs(x - (x < 0.0 ? -0.135 : 0.165)))
                                 : abs(y - 0.019);
            float cap = 1.0 - smoothstep(0.00019, 0.0017, lip);
            float flank = 1.0 - smoothstep(0.00017, 0.0013, abs(z - 0.722));
            margin = mix(flank, cap, smoothstep(0.56, 0.91, abs(normal.z)));
            float axis_blend = smoothstep(0.071, 0.141, -x) + smoothstep(0.139, 0.19, x);
            axis = normalize(mix(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), axis_blend));
        }
        if (wind)
        {
            margin = wh_strip_aa(u - 2.3, 0.22, 0.63, px_uv * 0.35);
            gap = abs(z - 0.592);
        }
        float amount = (roof || wind) ? 1.0 : strip_mask;
        if (side || front)
            amount *= side ? smoothstep(0.546, 0.565, z) : smoothstep(0.448, 0.459, z);
        if (wind)
            amount *= smoothstep(0.557, 0.581, z);

        vec3 steel, refl, sf90, nn;
        float gloss;
        wh_frame_steel(p, has_local, l2w, axis, margin, gap, bevel, grain, flecks, cloud,
                       frame_n, fn, T, B, px, nn, steel, refl, sf90, gloss);
        if (!roof && !wind)
        {
            gloss += 0.066;
            refl *= 0.78;
            vec3 across = wh_safe_norm((side ? -T : T) + (side ? -0.435 : (v < 354.0 ? -0.49 : 1.04)) * B, T);
            nn = wh_tilt_safe(nn, fn, 0.32 * across * (exp(-seam * seam * 2.0) * (boundary + 0.5 * width >= 0.0 ? 1.0 : -1.0)));
            float binding = wh_strip_aa(seam, 0.11, 0.21, px_uv * 0.35);
            steel *= 1.0 - 0.83 * binding;
            refl *= 1.0 - 0.91 * binding;
            gloss += 0.17 * binding;
        }
        col = mix(col, steel, amount);
        F = mix(F, refl, amount);
        f90 = mix(f90, sf90, amount);
        n = wh_safe_norm(mix(n, nn, amount), fn);
        rough = mix(rough, gloss, amount);
        return;
    }

    if (has_local && (x > -0.218 || z < 0.404 || z > 0.603))
        return;

    float brush = wh_noise(vec3(1460.0 * p.x, 29.0 * p.y, 615.0 * p.z)) * wh_nyquist(900.0, px);
    float drag = wh_noise(vec3(39.0 * p.x, 1151.0 * p.y, 803.0 * p.z)) * wh_nyquist(900.0, px);

    // 2. Painted olive wings flanking the turret bed (two long pressed recesses + slotted bolts)
    if (u > 29.0 && u < 218.0 && v > 361.5 && v < 403.0 &&
        (!has_local || (x < -0.30 && y > 0.276 && z > 0.437)))
    {
        float blend = smoothstep(359.0, 364.0, v) * (1.0 - smoothstep(387.79, 389.4, v))
                    * smoothstep(29.0, 46.0, u) * (1.0 - smoothstep(180.0, 212.0, u));
        float seat = (u < 118.0) ? 99.3 : 136.1;
        vec2 recess = s - vec2(seat, 384.4);
        float d = wh_box2(recess, vec2(15.28, 2.89), 0.56);
        float well = wh_inside_edge(d, px_uv * 0.35);
        float seam_v = wh_strip_aa(v - 364.64, 0.168, 0.22, px_uv * 0.35);
        vec2 bolt = vec2(mod(u - 44.0 + 17.0, 34.0) - 17.0, v - 366.33);
        float r = length(bolt);
        float head = wh_inside_edge(r - 1.18, px_uv * 0.35);
        float slot = wh_strip_aa(bolt.y + 0.56 * bolt.x, 0.118, 0.13, px_uv * 0.30) * wh_inside_edge(r - 0.87, px_uv * 0.30);
        float shade = wh_strip_aa(d, 0.14, 0.34, px_uv * 0.35);
        float polished = wh_strip_aa(d - 0.59, 0.21, 0.44, px_uv * 0.35);
        float cloudlet = wh_noise(p * 42.0);
        float chips = smoothstep(0.17, 0.42, 0.40 * grain + 0.43 * flecks + 0.51 * cloudlet);
        float coarse = 1.0 + 0.13 * grain + 0.12 * flecks + 0.14 * cloud + 0.23 * cloudlet;

        vec3 paint = vec3(0.063, 0.081, 0.048) * coarse;
        paint *= 1.0 - 0.51 * well - 0.72 * seam_v;
        paint += vec3(0.040, 0.036, 0.025) * chips * (0.31 + 0.46 * well + 0.68 * polished + 0.62 * bevel);
        paint += vec3(0.018, 0.018, 0.016) * polished * (0.24 + wear);
        paint = mix(paint, vec3(0.065, 0.064, 0.058) * var, head);
        paint *= 1.0 - 0.79 * max(max(slot, wh_strip_aa(r - 1.12, 0.12, 0.19, px_uv * 0.30)), shade);

        col = mix(col, paint, blend);
        rough = mix(rough, 0.535 + 0.053 * grain + 0.036 * cloud + 0.093 * well - 0.11 * polished - 0.14 * head, blend);
        F = mix(F, vec3(0.036 + 0.051 * head + 0.012 * chips), blend);
        f90 = mix(f90, vec3(0.76 + 0.10 * head), blend);
        vec3 axis_w = wh_rolled(recess, vec2(15.28, 2.89), 0.56, T, B);
        vec3 fine_p = wh_grad_to_world(wh_aggregate(p * 1340.0).yzw * wh_nyquist(1340.0, px), has_local, l2w, T, B, fn);
        vec3 nn = wh_tilt_safe(normal, fn,
            -axis_w * 0.58 * exp(-1.11 * d * d)
            - 0.33 * B * wh_raised(v - 364.64, 0.53)
            + 0.052 * fine_p
            - 0.29 * wh_raised(r - 1.18, 0.29) * (T * bolt.x + B * bolt.y) / max(0.01, r));
        n = wh_safe_norm(mix(n, nn, blend), fn);
        return;
    }

    // 3. Cast rear threshold with transverse seams, folded lips & recessed slotted screws
    if (u > 84.0 && u < 135.0 && v > 170.0 && v < 258.0 && (!has_local || (x < -0.758 && z > 0.542)))
    {
        float split = abs(v - 219.35);
        float fold = abs(u - 106.05) - 9.35;
        vec2 q = s - vec2(108.55, 231.43);
        float r = length(q);
        float screw = wh_inside_edge(r - 2.42, px_uv * 0.35);
        float driver = wh_strip_aa(q.y + 0.56 * q.x, 0.17, 0.16, px_uv * 0.30) * wh_inside_edge(r - 1.97, px_uv * 0.30);
        float gap = max(wh_strip_aa(split, 0.19, 0.29, px_uv * 0.35), wh_strip_aa(fold, 0.17, 0.34, px_uv * 0.35));
        float lip = wh_strip_aa(split - 0.82, 0.18, 0.41, px_uv * 0.35) + wh_strip_aa(fold + 0.78, 0.21, 0.39, px_uv * 0.35);
        float scuff = smoothstep(0.29, 0.51, brush + 0.37 * flecks + 0.24 * cloud);
        float exposed = wh_sat(0.31 * bevel + 0.19 * scuff + 0.32 * lip + 0.31 * wear * lip);
        float oxidation = smoothstep(0.09, 0.42, 0.58 * cloud + 0.67 * flecks + 0.33 * grain);
        float stain = smoothstep(0.04, 0.48, wh_noise(p * 92.0) + 0.44 * cloud + 0.33 * flecks);
        float trail = wh_noise(vec3(p.x * 420.0, p.y * 27.0, p.z * 645.0)) * wh_nyquist(420.0, px);
        float skid = smoothstep(0.09, 0.43, 0.61 * trail + 0.42 * flecks + 0.34 * brush + 0.24 * cloud);
        float side_f = 1.0 - smoothstep(96.4, 98.6, u);
        float tint = smoothstep(0.15, 0.43, base.g);

        col = mix(vec3(0.050, 0.055, 0.061) * var, vec3(0.096, 0.098, 0.097), exposed);
        col *= 0.77 + 0.30 * tint + 0.16 * trail - 0.24 * stain - 0.28 * side_f;
        col += vec3(0.052, 0.042, 0.024) * skid * (0.24 + 0.59 * stain + 0.48 * lip);
        col += vec3(0.080, 0.078, 0.070) * scuff * (0.22 + 0.51 * bevel);
        col *= 1.0 + 0.23 * brush - 0.79 * gap - 0.22 * oxidation;
        col = mix(col, vec3(0.109, 0.104, 0.090) * var, screw);
        col *= 1.0 - 0.90 * max(driver, wh_strip_aa(r - 2.46, 0.18, 0.23, px_uv * 0.30));
        F = mix(vec3(0.056, 0.061, 0.067), vec3(0.187, 0.192, 0.209), wh_sat(exposed + 0.22 * screw)) * (1.0 - 0.72 * gap);
        f90 = mix(vec3(0.72), vec3(0.90), wh_sat(exposed + 0.25 * screw));
        rough = clamp(0.495 + 0.071 * brush + 0.075 * oxidation + 0.062 * stain + 0.094 * side_f
                      - 0.146 * exposed - 0.095 * skid + 0.153 * gap - 0.076 * screw, 0.22, 0.85);
        n = wh_tilt_safe(normal, fn,
            -0.41 * T * wh_raised(fold, 0.74) * (u >= 106.05 ? 1.0 : -1.0)
            - 0.49 * B * wh_raised(v - 219.35, 0.60)
            - 0.38 * (q.x * T + q.y * B) / max(r, 0.10) * wh_raised(r - 2.45, 0.41)
            + T * 0.055 * brush);
        return;
    }

    // 4. Bed protective caps, lined interior bed walls, floor panels & front bulkhead
    bool cap = (u > 29.0 && u < 130.0 && v > 349.0 && v < 361.5) && (!has_local || (z > 0.545 && x < -0.54));
    bool wall = (u > 140.0 && u < 299.0 && v > 251.0 && v < 287.0) && (!has_local || (y > 0.253 && z < 0.554));
    bool floor_panel = has_local && (u > 124.0 && u < 295.0 && v > 171.0 && v < 252.0 && z < 0.446);
    bool front_wall = has_local && (u >= 293.0 && u < 350.0 && v > 171.0 && v < 252.0 && z < 0.554);
    if (cap || wall || floor_panel || front_wall)
    {
        float crease = has_local ? min(abs(z - 0.526), abs(z - 0.452)) : 0.05;
        float gasket = wh_strip(crease, 0.00063, max(0.00061, px * 0.4));
        float rail = cap ? 1.0 : (wall && has_local ? smoothstep(0.521, 0.526, z) : 0.0);
        float contact = cap ? min(abs(v - 352.0), abs(v - 359.0)) : crease * 290.0;
        float line = cap ? wh_strip_aa(contact, 0.16, 0.37, px_uv * 0.35) : gasket;
        float bed = cap ? 0.0 : (has_local ? (1.0 - smoothstep(0.419, 0.47, z)) : 0.5);
        float rib = has_local ? (wh_strip(fract((z - 0.444) * 220.0) - 0.5, 0.16, 0.101) * wh_nyquist(220.0, px)) : 0.0;
        float abrade = smoothstep(0.20, 0.49, drag + 0.34 * cloud + 0.22 * grain);
        float dull = smoothstep(0.13, 0.48, cloud + 0.36 * flecks + 0.21 * grain);

        vec3 liner_c = vec3(0.011, 0.012, 0.014) * (1.0 + 0.22 * grain + 0.31 * flecks + 0.19 * cloud + 0.13 * rib);
        vec3 rim_c = vec3(0.043, 0.047, 0.053) * (1.0 + 0.25 * drag + 0.18 * grain + 0.17 * cloud);
        float soil = smoothstep(0.10, 0.51, wh_noise(p * 83.0) + 0.43 * cloud + 0.36 * flecks);
        float bands = has_local ? (wh_strip(z - 0.50, 0.00051, 0.00047) + wh_strip(z - 0.492, 0.00051, 0.00047)) : 0.0;
        float stamp = (wall && has_local) ? wh_strip(z - 0.537, 0.00057, 0.00041) : 0.0;

        col = mix(liner_c, rim_c, rail) * (1.0 - 0.71 * line);
        col *= 1.0 - 0.24 * soil - 0.43 * stamp - 0.26 * bands * float(wall);
        col += vec3(0.051, 0.048, 0.041) * rail * abrade * (0.44 + wear);
        col += vec3(0.031, 0.020, 0.009) * soil * (0.33 + 0.55 * bed);
        if (cap)
        {
            float slot = wh_box2(vec2(u - 65.7, v - 356.8), vec2(5.4, 1.52), 0.24);
            float inset = 1.0 - smoothstep(-0.16, 0.23, slot);
            float folds = wh_strip_aa(slot - 0.38, 0.16, 0.17, px_uv * 0.35);
            col *= 1.0 - 0.82 * inset - 0.18 * folds;
            col += vec3(0.022, 0.021, 0.017) * inset * wh_strip_aa(fract(u * 0.59) - 0.5, 0.16, 0.085, px_uv * 0.25);
            col *= 1.0 + 0.17 * drag + 0.11 * grain;
        }
        col += vec3(0.038, 0.029, 0.017) * dull * (0.29 + 0.33 * bed);
        col += vec3(0.045, 0.043, 0.039) * rail * (0.33 * abrade + 0.63 * bevel * wear);
        rough = mix(0.80 + 0.07 * grain, 0.521 + 0.067 * drag + 0.08 * soil - 0.106 * abrade, rail);
        F = mix(vec3(0.018), vec3(0.075, 0.080, 0.091), rail) * (1.0 - 0.60 * line);
        f90 = mix(vec3(0.24), vec3(0.76), rail);
        vec4 pebble = wh_aggregate(p * 707.0) * wh_nyquist(707.0, px);
        vec3 peb_w = wh_grad_to_world((0.097 - 0.073 * rail) * pebble.yzw, has_local, l2w, T, B, fn);
        n = wh_tilt_safe(normal, fn, peb_w + B * (0.052 * drag * rail + 0.09 * rib * (1.0 - rail)));
    }
}

// ---------- R5/R8 Tire rubber & stamped olive wheel rim (wheel-fixed UV coords!)

void wh_tires_and_rim(vec2 uv, vec3 base, vec3 fn, vec3 shaded_n, vec3 T, vec3 B, float px,
                      out vec3 color, out vec3 F, out vec3 f90, out float rough, out vec3 n)
{
    vec2 fuv = fract(uv);
    // Stock & warthog_tires_3d UV layout (verified on bloodgulch.map):
    //   - Tread strip : fract(uv.x) >= 0.72, uv.y wraps 2.0 per full tire revolution (16 lug pairs)
    //   - Sidewall/Rim: polar disc centered at (0.2367, 0.7588), scale 1/1.1435 m per UV unit
    bool is_tread = (fuv.x >= 0.72);
    float r;
    float theta;
    vec3 w_local;
    vec3 radial_w;
    vec3 axis_w;
    float side_dot;

    if (is_tread)
    {
        r = 0.195;
        theta = uv.y * WH_PI;
        float lat = ((fuv.x - 0.745) / 0.250 - 0.5) * 0.16;
        w_local = vec3(r * cos(theta), lat, r * sin(theta));
        // On tread, outward radial is approximately face_n; circumferential tangent is B
        radial_w = fn;
        axis_w = B;
        side_dot = 0.0;
    }
    else
    {
        vec2 duv = vec2(fract(uv.x - 0.2367 + 0.5) - 0.5, fract(uv.y - 0.7588 + 0.5) - 0.5);
        vec2 lx_lz = -duv / 1.1435;
        r = length(lx_lz);
        theta = atan(lx_lz.y, lx_lz.x);
        w_local = vec3(lx_lz.x, 0.082, lx_lz.y);
        float inv_r = 1.0 / max(r, 1.0e-4);
        vec2 dir2 = lx_lz * inv_r;
        // Since duv = -1.1435 * lx_lz, world radial points along -(dir2.x * T + dir2.y * B)
        radial_w = wh_safe_norm(-dir2.x * T - dir2.y * B, T);
        axis_w = wh_safe_norm(dir2.y * T - dir2.x * B, B);
        side_dot = 1.0;
    }

    n = shaded_n;
    // Multi-scale rubber vulcanization grain that holds up from 0.4m close-ups out to 5m
    float grain_fine = wh_noise(w_local * 1290.0) * wh_nyquist(520.0, px);
    float grain_mid = wh_noise(w_local * 340.0) * wh_nyquist(140.0, px);
    float grain = 0.55 * grain_fine + 0.45 * grain_mid;

    if (is_tread || r > 0.104)
    {
        // Military vulcanized rubber tire tread & sidewall (Wave 55D: crisp 16-lug off-road
        // chevron/shoulder tread aligned 1-to-1 with host 3D geometry, deep charcoal-black
        // matte rubber, subtle dry matte dust tucked strictly inside recessed tread grooves).
        float m = r * 1000.0;
        float side = is_tread ? 0.0 : smoothstep(104.0, 114.0, m);
        float lat_norm = is_tread ? clamp(((fuv.x - 0.745) / 0.250 - 0.5) * 2.0, -1.0, 1.0) : 0.0;

        // Analytic 16-lug chevron + staggered shoulder block mask (exact phase match to rt_mesh_refine.c)
        float tread_flank = is_tread ? (1.0 - smoothstep(0.62, 0.96, abs(dot(shaded_n, fn)))) : 0.0;
        float lug_geo = 0.0;
        if (is_tread)
        {
            float abs_lat = abs(lat_norm);
            float stagger = (lat_norm >= 0.0) ? 0.5 : 0.0;
            float base_ang = uv.y * 8.0; // 16 lug pairs per full revolution (uv.y wraps 2.0)
            float f_in = fract(base_ang + 0.36 * abs_lat + stagger);
            float lug_in = 1.0 - smoothstep(0.22, 0.30, abs(f_in - 0.5));
            float inner_band = smoothstep(0.08, 0.16, abs_lat) * (1.0 - smoothstep(0.50, 0.58, abs_lat));
            float f_sh = fract(base_ang + 0.14 * abs_lat + stagger + 0.25);
            float lug_sh = 1.0 - smoothstep(0.23, 0.31, abs(f_sh - 0.5));
            float shoulder_band = smoothstep(0.54, 0.63, abs_lat) * (1.0 - smoothstep(0.92, 1.01, abs_lat));
            lug_geo = clamp(lug_in * inner_band + lug_sh * shoulder_band, 0.0, 1.0);
        }
        float lug_crown = is_tread ? smoothstep(0.45, 0.85, lug_geo) * (1.0 - 0.40 * tread_flank) : 0.0;
        float lug_bevel = is_tread ? clamp(smoothstep(0.10, 0.50, lug_geo) - lug_crown + 0.35 * tread_flank, 0.0, 1.0) : 0.0;
        float tread_groove = is_tread ? (1.0 - smoothstep(0.08, 0.45, lug_geo)) : 0.0;

        float t = theta * 16.0 / (2.0 * WH_PI);
        float phase = fract(t + 0.5) - 0.5;
        float shoulder = smoothstep(158.0, 176.0, m);

        float bead = wh_strip(m - 111.9, 1.37, max(0.93, px * 260.0));
        float ring = wh_strip(m - 119.3, 0.44, max(0.43, px * 260.0))
                   + wh_strip(m - 155.7, 0.50, max(0.48, px * 260.0));
        float molding = wh_strip(m - 123.0, 0.54, max(0.69, px * 260.0))
                      + wh_strip(m - 152.6, 0.58, max(0.61, px * 260.0));
        float flank = wh_strip(m - 137.6, 12.8, 1.7);
        // Physical wavelength of sin(208*theta) at r=0.138m is ~26mm (~38 cycles/m)
        float ny_kn = wh_nyquist(75.0, px);
        float knurl = sin(208.0 * theta + (m - 137.0) * 0.27) * flank * ny_kn;
        float shoulder_rib = wh_strip(phase, 0.178, max(0.028, px * 12.0)) * shoulder;

        // Micro-siping & vulcanized rubber pebble relief across tread lug blocks
        float ny_sipe = wh_nyquist(150.0, px);
        float sipe_wave = sin(uv.y * 190.0 + abs(fuv.x - 0.86) * 28.0);
        float sipe_cut = is_tread ? smoothstep(0.86, 0.98, sipe_wave) * lug_crown * ny_sipe : 0.0;
        vec4 rub_peb = wh_aggregate(w_local * 440.0) * wh_nyquist(175.0, px);

        float flow = wh_noise(w_local * vec3(38.0, 96.0, 38.0));
        float buff = side * (0.18 + 0.28 * bead + 0.22 * molding + 0.30 * shoulder_rib)
                   + (is_tread ? (0.28 * lug_crown - 0.18 * tread_groove) : 0.0);
        float contrast = 1.0 + 0.12 * flow + 0.18 * grain
                       + side * (0.12 * knurl - 0.42 * ring - 0.34 * bead + 0.18 * molding + 0.22 * shoulder_rib)
                       + (is_tread ? (0.24 * lug_crown - 0.52 * tread_groove - 0.28 * sipe_cut - 0.16 * lug_bevel) : 0.0);
        // Deep charcoal-black vulcanized carbon-black rubber
        color = vec3(0.0155, 0.0165, 0.0185) * max(contrast, 0.28);
        F = vec3(0.024, 0.025, 0.027) * (1.0 + 0.14 * lug_crown - 0.38 * tread_groove);
        f90 = vec3(0.24 + 0.08 * max(buff, 0.0));
        // True matte vulcanized off-road rubber roughness: 0.66-0.74 on lug crowns, 0.72-0.82 sidewall, 0.86-0.93 grooves
        rough = clamp(0.755 + 0.048 * grain + 0.036 * flow - 0.11 * buff
                      + (is_tread ? (0.13 * tread_groove + 0.06 * lug_bevel - 0.065 * lug_crown) : 0.0),
                      0.58, 0.94);

        float bend = 0.42 * wh_raised(m - 111.9, 1.5) + 0.38 * wh_raised(m - 119.3, 0.74)
                   + 0.32 * wh_raised(m - 155.7, 0.78) - 0.32 * wh_raised(m - 123.0, 0.87)
                   - 0.34 * wh_raised(m - 152.6, 0.93);
        vec3 slope_w = radial_w * bend + axis_w * (0.068 * knurl
                     + 0.30 * (phase >= 0.0 ? 1.0 : -1.0) * wh_raised(abs(phase) - 0.18, 0.039) * shoulder);
        vec3 micro_w = T * (rub_peb.y * (is_tread ? 0.085 : 0.048))
                     + B * (rub_peb.z * (is_tread ? 0.085 : 0.048) + 0.14 * sipe_cut);
        n = wh_tilt_safe(n, fn, -side * slope_w + micro_w);

        // Subtle dry matte mineral dust tucked ONLY into recessed tread valleys & micro-crevices
        // (clean scrubbed charcoal rubber on raised lug crowns & taut sidewall — zero clay blobs).
        vec4 grit = wh_aggregate(w_local * 380.0) * wh_nyquist(160.0, px);
        float grit_var = clamp(0.50 + 0.35 * grit.x + 0.25 * grain_mid + 0.15 * flow, 0.0, 1.0);
        float groove_dust = is_tread
            ? (tread_groove * 0.26 + lug_bevel * 0.07) * (0.45 + 0.55 * grit_var)
            : (0.025 + 0.055 * (ring + 0.5 * bead + 0.4 * shoulder * (1.0 - shoulder_rib))) * grit_var;
        float dust_w = clamp(groove_dust, 0.0, 0.30);
        vec3 dry_dust = vec3(0.072, 0.062, 0.044) * (0.82 + 0.24 * grit.x + 0.16 * grain_mid);
        color = mix(color, dry_dust, dust_w);
        rough = clamp(.818+.31*(rough-.72)+.066*dust_w,.78,.88);
        F = mix(F, vec3(0.017, 0.016, 0.014), dust_w);
        f90 = mix(f90, vec3(0.18, 0.17, 0.15), dust_w);
        if (dust_w > 0.02)
        {
            vec3 dust_slope = (T * grit.y + B * grit.z) * (0.035 * dust_w);
            n = wh_tilt_safe(n, fn, dust_slope);
        }
    }
    else
    {
        // Stamped olive wheel rim, rolled lip, riveted crossbar & upper raised quadrant
        vec2 q = w_local.xz * 1000.0;
        float radius = length(q);
        float l = dot(base, vec3(0.26, 0.62, 0.12));
        float cloud = wh_noise(w_local * 38.0);
        float patches = wh_noise(w_local * 143.0) * wh_nyquist(143.0, px);
        float dust = wh_sat(0.27 + 0.69 * patches + 0.68 * grain + 0.47 * cloud);
        float scuff = smoothstep(0.34, 0.62, patches + 0.47 * grain + 0.18 * cloud);
        float patina = 0.97 + 0.41 * cloud + 0.38 * patches + 0.21 * grain;

        color = vec3(0.092, 0.084, 0.041) * patina;
        rough = 0.513 + 0.075 * grain + 0.057 * cloud;
        F = vec3(0.048, 0.046, 0.034);
        f90 = vec3(0.72, 0.70, 0.62);

        if (radius > 81.0)
        {
            // Rolled outer olive lip with wear on the two narrow edges
            float rim_e = wh_strip(radius - 85.8, 0.65, 1.09) + wh_strip(radius - 95.3, 0.66, 0.68);
            float reveal = wh_strip(radius - 88.4, 0.39, 0.65);
            float scrape = (0.16 + 0.72 * dust + 0.12 * scuff) * rim_e;
            color = vec3(0.061, 0.059, 0.033) * patina * (1.0 - 0.61 * reveal);
            color += vec3(0.102, 0.087, 0.059) * scrape;
            F += vec3(0.096, 0.085, 0.064) * scrape;
            f90 = mix(f90, vec3(0.88), wh_sat(scrape));
            rough = 0.52 + 0.053 * patches - 0.129 * scrape;
            n = wh_tilt_safe(n, fn, radial_w * (0.081 * reveal + 0.056 * grain));
        }
        else
        {
            // Center stamped olive face, horizontal riveted crossbar & upper quadrant markings
            float fade = smoothstep(0.09, 0.36, l);
            float moss = wh_noise(w_local * 71.0);
            float fleck = smoothstep(0.23, 0.42, patches * 0.65 + grain * 0.57 + 0.35 * moss);
            float trace = wh_strip(radius - 76.0, 0.60, 0.70) + wh_strip(radius - 48.0, 0.45, 0.72);
            vec3 paint = mix(vec3(0.045, 0.043, 0.021), vec3(0.088, 0.083, 0.038), fade);
            color = paint * (1.0 + 0.24 * moss + 0.19 * patches + 0.18 * grain + 0.12 * cloud);
            color += vec3(0.047, 0.033, 0.012) * fleck + vec3(0.033, 0.026, 0.012) * trace * (0.50 + 0.65 * moss);
            n = wh_tilt_safe(n, fn, radial_w * (0.053 * trace + 0.043 * grain));

            // Horizontal crossbar & dual rivets (matching hub.py overlay)
            float bar_d = wh_box2(q - vec2(-1.0, 0.0), vec2(80.0, 11.5), 3.0);
            float in_bar = 1.0 - smoothstep(-0.6, 0.8, bar_d);
            if (in_bar > 0.01)
            {
                float d_riv = min(length(q - vec2(71.0, 4.4)), length(q - vec2(71.0, -4.4)));
                float rivet = wh_strip(d_riv - 2.08, 0.43, 0.53);
                vec3 bar_col = vec3(0.101, 0.080, 0.044) * patina * (1.0 - 0.71 * rivet);
                bar_col += vec3(0.031) * wh_strip(d_riv, 0.87, 0.49);
                color = mix(color, bar_col, in_bar * 0.85);
                rough = mix(rough, 0.505 + 0.08 * grain, in_bar * 0.85);
            }

            // Upper-left quadrant: two pale oblong insets + one dark round recess
            if (q.x < 8.0 && q.y > -6.0)
            {
                float d1 = wh_box2(q - vec2(-10.0, 55.0), vec2(4.5, 8.1), 3.0);
                float d2 = wh_box2(q - vec2(-55.0, 7.8), vec2(8.1, 4.5), 3.0);
                float d = min(d1, d2);
                float cap = 1.0 - smoothstep(-1.73, -0.87, d);
                float well = 1.0 - smoothstep(0.14, 1.40, d);
                float pocket = length(q - vec2(-27.0, 25.0));
                float inset = 1.0 - smoothstep(8.0, 10.0, pocket);
                color = mix(color, vec3(0.012, 0.011, 0.008), max(well, 0.85 * inset));
                color += vec3(0.188, 0.181, 0.118) * cap + vec3(0.038) * wh_strip(pocket - 10.0, 0.40, 0.80);
                F += vec3(0.13) * cap;
                f90 = mix(f90, vec3(0.88), cap);
                rough -= 0.161 * cap;
            }
            else
            {
                float groove = wh_strip(radius - 77.0, 1.05, 0.65);
                float shade = wh_strip(q.y + 14.0, 1.0, 3.0) * wh_strip(q.x - 26.0, 48.0, 6.0);
                color *= 1.0 - 0.48 * groove - 0.37 * shade;
                n = wh_tilt_safe(n, fn, radial_w * groove * 0.144);
            }
        }

        // Turned alloy hub with an oxidized outer lip.
        float hub = 1.-smoothstep(62.,97.,radius);
        rough = mix(rough,.349+.033*grain+.021*cloud,.84*hub);
        F = mix(F,vec3(.247,.259,.274),.67*hub);
        f90 = mix(f90,vec3(.91),hub);
        color *= 1.-.36*hub;
        // Ochre soil/rust patina across wheel rim
        color = mix(color, vec3(0.123, 0.059, 0.014), 0.32 * smoothstep(0.04, 0.56, patches + 0.26 * grain - 0.36 * cloud));
        color += vec3(0.021, 0.014, 0.004) * dust + vec3(0.047, 0.042, 0.018) * scuff;
        float stain = smoothstep(0.12, 0.59, patches + 0.47 * cloud + 0.19 * grain);
        color = mix(color, vec3(0.102, 0.077, 0.015), stain * 0.34);
    }
}

// ---------- R7 Circular turret deck platform (exact in both local and UV coords)

void wh_platform_surface(vec3 p, bool has_local, mat3 l2w, vec2 st, vec3 T, vec3 B, vec3 fn,
                         float grain, float flecks, float cloud, float px,
                         inout vec3 n, out vec3 col, out vec3 F, out vec3 f90, out float rough)
{
    vec2 q = has_local
        ? (p.xy + vec2(0.499104, 0.0))
        : vec2(0.00372 * st.x - 0.8592, 0.00372 * st.y - 0.64263);
    float r = length(q);
    float inv_r = 1.0 / max(r, 1.0e-4);
    vec2 qn = q * inv_r;
    vec3 radial_w = has_local
        ? wh_safe_norm(l2w * vec3(qn, 0.0), T)
        : wh_safe_norm(qn.x * T + qn.y * B, T);
    vec3 tang_w = has_local
        ? wh_safe_norm(l2w * vec3(-qn.y, qn.x, 0.0), B)
        : wh_safe_norm(-qn.y * T + qn.x * B, B);
    vec3 x_axis_w = has_local ? wh_safe_norm(l2w * vec3(1.0, 0.0, 0.0), T) : T;

    float az = atan(q.y, q.x);
    float perimeter = smoothstep(0.1754, 0.1762, r) * (1.0 - smoothstep(0.1938, 0.1947, r));
    float gap = min(abs(r - 0.1755), abs(r - 0.1944));
    float seam = wh_strip(gap, 0.00062, max(0.00047, px * 0.4));
    float phase = (fract(az * 1.909859317 + 0.5) - 0.5) * 0.523598776;
    vec2 screw = vec2(r - 0.186, phase * 0.186);
    float hole = length(screw);
    float head = 1.0 - smoothstep(0.00272, 0.00321, hole);
    float pocket = wh_strip(hole - 0.00313, 0.00037, max(0.00045, px * 0.4));
    float notch = wh_strip(dot(screw, vec2(0.64, 0.768)), 0.00026, max(0.00025, px * 0.35)) * head;

    float ny_rib = wh_nyquist(85.0, px);
    float stripe = fract(q.x * 85.0 + 0.5) - 0.5;
    float rib = mix(0.5, wh_strip(stripe, 0.241, max(0.144, px * 40.0)), ny_rib);
    float teeth = wh_strip(stripe, 0.17, max(0.074, px * 40.0)) * ny_rib;
    float contact = wh_strip(r - 0.135, 0.020, 0.031);
    float rub = wh_sat(0.47 + 0.48 * cloud + 0.44 * flecks + 0.29 * grain);
    float dust = smoothstep(0.11, 0.47, 0.47 * grain + 0.58 * cloud + 0.48 * flecks + 0.21 * (1.0 - rib));
    float polish = rib * contact * rub;
    float pressed = wh_strip(r - 0.1714, 0.00064, max(0.00049, px * 0.4));
    float rings = wh_noise(vec3(1440.0 * r, 36.0 * q)) * wh_nyquist(1440.0, px);
    float bright = wh_strip(gap - 0.00146, 0.00025, max(0.00049, px * 0.4)) * rub;

    vec3 mat_c = vec3(0.012, 0.013, 0.015) * (1.0 + 0.45 * rib + 0.33 * grain + 0.14 * cloud + 0.21 * flecks);
    mat_c += vec3(0.058, 0.039, 0.019) * dust * 0.58 + vec3(0.014, 0.014, 0.013) * polish;
    vec3 steel = vec3(0.060, 0.065, 0.070) * (1.0 + 0.37 * rings + 0.23 * grain + 0.22 * cloud);
    steel += vec3(0.084, 0.079, 0.066) * bright;
    col = mix(mat_c, steel, perimeter);
    col += vec3(0.036, 0.026, 0.014) * rub * dust * (0.27 + perimeter + 0.66 * contact);
    col *= 1.0 - 0.58 * pressed;
    col = mix(col, vec3(0.112, 0.104, 0.092) * (1.0 + 0.31 * grain), head);
    float recess = max(seam, max(pocket, notch));
    col *= 1.0 - 0.91 * recess;

    rough = mix(0.772 - 0.14 * rib - 0.17 * polish + 0.056 * grain,
                0.361 + 0.086 * rings + 0.078 * cloud - 0.081 * bright, perimeter);
    F = mix(vec3(0.018 + 0.008 * teeth), vec3(0.166, 0.177, 0.191), perimeter) * (1.0 - 0.79 * recess);
    f90 = mix(vec3(0.26 + 0.14 * polish), vec3(0.86, 0.88, 0.90), perimeter);

    vec4 pores = wh_aggregate(vec3(q * 1080.0, 0.0)) * wh_nyquist(1080.0, px);
    vec3 grad = x_axis_w * (0.31 * exp(-55.0 * pow(abs(abs(stripe) - 0.284), 2.0)) * (stripe >= 0.0 ? 1.0 : -1.0) * ny_rib)
              + wh_grad_to_world(0.079 * pores.yzw, has_local, l2w, T, B, fn);
    vec3 bevel_n = radial_w * (0.44 * wh_raised(r - 0.1944, 0.0012) + 0.41 * wh_raised(r - 0.1755, 0.0012) + 0.051 * rings);
    vec3 lip_n = (radial_w * screw.x + tang_w * screw.y) / max(1.0e-5, hole) * 0.41 * wh_raised(hole - 0.0031, 0.00069);
    n = wh_tilt_safe(n, fn, mix(grad, bevel_n + lip_n, perimeter) - radial_w * 0.41 * wh_raised(r - 0.1714, 0.00092));
}

// ---------- R6 Cockpit instruments & gauges (profiles 5..11)

void wh_instruments(int profile, vec2 uv, vec3 base_diff, vec3 base_em, vec3 T, vec3 B, vec3 fn,
                    float grain, float px_uv,
                    inout vec3 n, out vec3 col, out vec3 F, out vec3 f90, out float rough, out vec3 glow)
{
    vec2 pos = fract(uv) * 512.0;
    vec3 value = pow(max(base_diff, vec3(0.0)), vec3(1.0 / 2.2));
    col = vec3(0.003, 0.006, 0.012);
    F = vec3(0.013, 0.019, 0.027);
    f90 = vec3(0.75, 0.82, 0.88);
    rough = 0.26;
    glow = max(base_em, value * 0.35);

    if (profile == WARTHOG_PROF_METER_ENGINE || profile == WARTHOG_PROF_METER_SPEED)
    {
        bool is_engine = (profile == WARTHOG_PROF_METER_ENGINE);
        vec2 lo = is_engine ? vec2(0.645, 0.0) : vec2(0.0, 0.0);
        vec2 coords = (fract(uv) - lo) / vec2(is_engine ? 0.355 : 0.637, 1.0);
        float x = clamp(coords.x, 0.0, 1.0);
        float y = clamp(coords.y, 0.0, 1.0);
        float tick = wh_strip(fract(22.0 * x) - 0.5, 0.055, 0.026) * step(0.77, y);
        float cell = wh_strip(fract(30.0 * x) - 0.5, 0.347, 0.032)
                   * wh_strip(y - 0.443, 0.231, 0.014)
                   * wh_strip(x - 0.50, 0.459, 0.015);
        vec3 tint = (x > 0.80) ? vec3(0.98, 0.21, 0.047) : vec3(0.096, 0.645, 0.94);
        glow = vec3(0.008, 0.029, 0.063) + cell * tint * mix(0.112, 1.07, step(x, is_engine ? 0.60 : 0.73)) + 0.73 * tick;
        rough = 0.386;
        F = vec3(0.021, 0.025, 0.029);
        return;
    }

    if (profile == WARTHOG_PROF_METER_SENSOR)
    {
        vec2 q = fract(uv) - 0.5;
        float r = length(q);
        float rings = wh_strip(mod(r + 0.063, 0.126) - 0.063, 0.004, 0.004) * step(r, 0.39);
        float angle = fract(atan(q.y, q.x) * 0.159155 + 0.113);
        float grid = max(wh_strip(q.x, 0.003, 0.004), wh_strip(q.y, 0.003, 0.004));
        glow = vec3(0.009, 0.029, 0.024) + vec3(0.048, 0.86, 0.339) * (0.53 * rings + 0.23 * grid + 0.61 * exp(-angle * 13.0)) * step(r, 0.40);
        rough = 0.386;
        F = vec3(0.021, 0.025, 0.029);
        return;
    }

    if (profile == WARTHOG_PROF_DECAL_BUTTONS)
    {
        bool keyboard = pos.y > 391.0;
        vec2 first = keyboard ? vec2(32.0, 416.0) : vec2(20.0, 296.0);
        vec2 stride = keyboard ? vec2(32.0) : vec2(42.0, 64.0);
        vec2 cell = clamp(round((pos - first) / stride), vec2(0.0), keyboard ? vec2(2.0) : vec2(2.0, 1.0));
        vec2 q = pos - first - stride * cell;
        float valid = keyboard ? 1.0 : float(!(cell.x == 1.0 && cell.y == 1.0));
        float d = wh_box2(q, vec2(13.3), 2.3);
        float socket = wh_inside_edge(d - 2.0, px_uv * 0.35) * valid;
        float button = wh_inside_edge(d + 2.16, px_uv * 0.35) * valid;
        float rim = wh_strip_aa(d + 2.51, 0.41, 0.71, px_uv * 0.35) * valid;
        float stud = wh_strip_aa(length(q) - 5.39, 0.46, 0.51, px_uv * 0.35) * button;
        float on = (!keyboard) ? (wh_inside_edge(length(q + vec2(0.0, 28.0)) - 5.05, px_uv * 0.35) * valid) : 0.0;
        float inset = keyboard ? wh_inside_edge(wh_box2(pos - vec2(64.0, 448.0), vec2(49.3), 2.0), px_uv * 0.35) : 0.0;

        col = vec3(0.064, 0.076, 0.087) * (1.0 + 0.14 * grain - 0.50 * inset - 0.44 * socket);
        col = mix(col, vec3(0.006, 0.008, 0.012), socket);
        col += vec3(0.018, 0.025, 0.033) * button + 0.022 * rim + 0.016 * stud;
        F = vec3(0.022 + 0.012 * button + 0.018 * on);
        f90 = vec3(0.45 + 0.25 * on);
        rough = 0.605 - 0.155 * button - 0.234 * on + 0.051 * grain;
        glow = on * (cell.x == 2.0 ? vec3(0.025, 0.50, 0.086) : vec3(0.38, 0.017, 0.007))
             * (0.78 + 0.15 * cos(length(q + vec2(0.0, 28.0)) * 0.53));
        n = wh_tilt_safe(n, fn,
            0.44 * wh_rolled(q, vec2(13.3), 2.3, T, B) * exp(-0.29 * (d + 3.0) * (d + 3.0)) * valid
            + 0.14 * button * (T * q.x + B * q.y) / 11.0);
        return;
    }

    rough = (profile == WARTHOG_PROF_DECAL_SENSOR || profile == WARTHOG_PROF_DECAL_SPEED) ? 0.41 : 0.386;
    F = vec3(0.021, 0.025, 0.029);
    if (profile == WARTHOG_PROF_DECAL_SENSOR)
    {
        vec2 xy = pos - vec2(256.0);
        float dial = length(xy);
        float grid = max(wh_strip_aa(mod(xy.x + 8.0, 16.0) - 8.0, 0.45, 0.50, px_uv * 0.35),
                         wh_strip_aa(mod(xy.y + 8.0, 16.0) - 8.0, 0.45, 0.50, px_uv * 0.35));
        col = vec3(0.011, 0.013, 0.019) + vec3(0.031) * wh_strip(dial - 122.0, 1.0, 1.3);
        glow = vec3(0.023, 0.056, 0.119) * grid * wh_inside_edge(dial - 120.0, px_uv * 0.35);
    }
    else if (profile == WARTHOG_PROF_DECAL_VELOCITY)
    {
        vec2 q = pos - vec2(64.0, 192.0);
        float bezel = wh_strip(wh_box2(q, vec2(59.0, 60.0), 3.0), 1.04, 1.33);
        col = vec3(0.005, 0.007, 0.013) + vec3(0.020, 0.014, 0.034) * bezel;
        glow *= 1.39;
    }
}

// ---------- Main unified evaluator (extended + clean wrapper)

void warthog_pbr_eval_ex(
    int profile,
    vec3 local_pos,
    bool has_local,
    mat3 local_to_world,
    vec2 uv,
    vec3 face_n,
    vec3 shaded_n,
    vec3 T_in,
    vec3 B_in,
    vec3 base_diff,
    float base_rough,
    vec3 base_f0,
    vec3 base_f90,
    vec3 base_em,
    float spec_mask,
    float paint_mask,
    float px,
    out vec3 out_diff,
    out vec3 out_n,
    out float out_rough,
    out vec3 out_f0,
    out vec3 out_f90,
    out vec3 out_em)
{
    px = max(px, 1.0e-5);
    vec3 fn = wh_safe_norm(face_n, vec3(0.0, 0.0, 1.0));
    vec3 n = wh_safe_norm(shaded_n, fn);
    if (dot(n, fn) < 0.0)
        n = fn;

    vec3 T = T_in;
    vec3 B = B_in;
    if (dot(T, T) < 1.0e-6 || dot(B, B) < 1.0e-6)
        wh_fallback_basis(fn, T, B);
    else
    {
        T = wh_safe_norm(T - fn * dot(fn, T), vec3(1.0, 0.0, 0.0));
        B = wh_safe_norm(B - fn * dot(fn, B), vec3(0.0, 1.0, 0.0));
    }

    // UV-anchored pseudo-local fallback when caller lacks vehicle-local coordinates
    // (zero texture swimming on a moving Warthog in Mode 0 raster!).
    vec3 p = has_local ? local_pos : vec3(fract(uv) * 1.4, (uv.x + uv.y) * 0.25);
    vec3 base = pow(clamp(base_diff, 0.0, 1.0), vec3(1.0 / 2.10));
    vec2 st = fract(uv) * 512.0;
    float px_uv = px * 250.0;

    float grain = wh_noise(p * 1590.0) * wh_nyquist(1590.0, px);
    float cloud = wh_noise(p * 38.0) * wh_nyquist(38.0, px);
    float patches = wh_noise(p * 143.0) * wh_nyquist(143.0, px);

    vec3 albedo = max(base_diff, vec3(0.0));
    vec3 F = clamp(base_f0, 0.0, 1.0);
    vec3 f90 = clamp(base_f90, 0.0, 1.0);
    float rough = clamp(base_rough, 0.06, 0.96);
    vec3 emission = max(base_em, vec3(0.0));

    // Distant LOD fast-path (> ~75 m away): keep physically tuned Warthog PBR at ~0 cost
    if (px > 0.065)
    {
        if (profile == WARTHOG_PROF_TIRES)
        {
            bool is_rim = (fract(uv.x) < 0.72) && (length(vec2(fract(uv.x - 0.2367 + 0.5) - 0.5, fract(uv.y - 0.7588 + 0.5) - 0.5)) < 0.118);
            albedo = is_rim ? vec3(0.088, 0.082, 0.040) : mix(vec3(0.015, 0.016, 0.018), vec3(0.095, 0.072, 0.036), smoothstep(0.01, 0.11, base.r - base.b));
            rough = is_rim ? .425 : .824;
            F = is_rim ? vec3(0.048, 0.046, 0.034) : vec3(0.023);
            f90 = is_rim ? vec3(0.72) : vec3(0.24);
        }
        else if (profile == WARTHOG_PROF_WINDSHIELD)
        {
            rough = 0.08;
            F = vec3(0.043, 0.050, 0.052);
            f90 = vec3(0.95);
        }
        out_diff = max(albedo, vec3(0.0));
        out_n = n;
        out_rough = clamp(rough, 0.06, 0.96);
        out_f0 = clamp(F, 0.0, 1.0);
        out_f90 = clamp(f90, 0.0, 1.0);
        out_em = max(emission, vec3(0.0));
        return;
    }

    if (profile == WARTHOG_PROF_HULL)
    {
        // Check steering wheel leather grip (study08/cabin.py, Astra id==18)
        if (has_local)
        {
            vec3 rel = p - vec3(0.147, 0.1707, 0.5376);
            vec3 sw_front = normalize(vec3(-0.98544, 0.0, 0.170));
            float axial = dot(rel, sw_front);
            vec3 rad_v = rel - axial * sw_front;
            float rad = length(rad_v);
            if (abs(axial) < 0.018 && rad > 0.049 && rad < 0.071)
            {
                vec3 sw_up = normalize(vec3(0.170, 0.0, 0.98544));
                float alpha = atan(dot(rad_v, sw_up), rad_v.y);
                if (alpha < 0.0)
                    alpha += 2.0 * WH_PI;
                float beta = atan(axial, rad - 0.0584);
                if (beta < 0.0)
                    beta += 2.0 * WH_PI;
                float seam = wh_strip(abs(beta - WH_PI) - 0.39, 0.064, 0.04);
                float dash = wh_strip(fract(alpha * 14.0) - 0.5, 0.26, 0.065);
                albedo = mix(vec3(0.012, 0.014, 0.018) * (1.0 + 0.26 * grain), vec3(0.153, 0.119, 0.068), dash * seam);
                albedo = mix(albedo, vec3(0.315, 0.216, 0.063), wh_strip(alpha - 1.5708, 0.038, 0.007));
                F = vec3(0.026);
                f90 = vec3(0.34);
                rough = 0.511 + 0.052 * grain;
                out_diff = max(albedo, vec3(0.0));
                out_n = n;
                out_rough = clamp(rough, 0.08, 0.95);
                out_f0 = clamp(F, 0.0, 1.0);
                out_f90 = clamp(f90, 0.0, 1.0);
                out_em = max(emission, vec3(0.0));
                return;
            }
        }

        vec3 body_n = n;
        float olive = smoothstep(0.009, 0.061, base.g - base.b) * smoothstep(0.05, 0.18, base.g);
        float paint = max(olive, smoothstep(0.21, 0.85, paint_mask));
        float rubber = (1.0 - paint) * (1.0 - smoothstep(0.064, 0.16, base.g));
        // Curvature / edge-wear proxy (matching prepare.py detail.a + bevel)
        float bevel = wh_sat(length(shaded_n - fn) * 1.65);
        float scratch_w = wh_sat((wh_noise(p * 260.0) * wh_nyquist(260.0, px) + 0.18 * spec_mask - 0.10) * 1.9);
        float detail_a = wh_sat(0.55 * scratch_w + 0.35 * max(0.0, spec_mask - 0.35) * (0.74 + 0.68 * cloud + 0.39 * patches));
        float detail_b = clamp(0.525 - 0.19 * spec_mask + 0.042 * cloud + 0.031 * patches + 0.016 * grain - 0.126 * detail_a, 0.25, 0.745);

        float worn = wh_sat(detail_a * 0.69 + bevel * (0.42 + 0.72 * cloud + 0.52 * grain));
        float chip = smoothstep(0.41, 0.85, worn + 0.27 * patches + 0.14 * grain);
        float dirt = (has_local ? (1.0 - smoothstep(0.105, 0.447, p.z)) : smoothstep(370.0, 480.0, st.y))
                   * wh_sat(0.39 + 0.57 * cloud + 0.43 * patches + 0.17 * grain);
        float oxide = smoothstep(0.012, 0.11, base.r - base.b) * smoothstep(0.01, 0.07, base.r - base.g);

        vec3 col = base * (1.0 + 0.056 * patches + 0.021 * grain + 0.042 * cloud);
        col *= 1.0 + 0.08 * paint * (patches + cloud);
        col = mix(col, vec3(0.52, 0.50, 0.44), chip * 0.55);
        col += vec3(0.071, 0.052, 0.021) * dirt * (0.28 + oxide);
        albedo = pow(max(col, vec3(0.001)), vec3(2.09));
        rough = clamp(detail_b + 0.029 * grain + 0.052 * cloud + 0.019 * paint + 0.073 * dirt + 0.077 * rubber, 0.25, 0.745);
        F = mix(vec3(0.024), vec3(0.072, 0.079, 0.079), spec_mask);
        F = mix(F, vec3(0.28, 0.277, 0.25), chip * 0.47);
        F = mix(F, vec3(0.021), rubber);
        f90 = mix(vec3(0.76, 0.78, 0.74), vec3(0.92), chip * 0.60);
        f90 = mix(f90, vec3(0.26), rubber);

        // Intact lacquer and exposed rolled metal share one filtered lobe.
        float lacquer = clamp(paint*(1.-chip)*(1.-dirt),0.,1.);
        rough = mix(rough,.401+.022*grain,.64*lacquer);
        F = mix(F,max(F,vec3(.044)),lacquer);
        F = mix(F,vec3(.235,.247,.258),.43*clamp(chip,0.,1.));
        // R8 stamped olive side plates & twin recessed panels
        if (st.x > 190.0 && st.x < 282.0 && st.y > 382.0 && st.y < 421.0 && (!has_local || abs(p.y) > 0.355))
        {
            float plate = wh_box2(st - vec2(207.0, 394.5), vec2(10.0, 5.7), 1.7);
            float stamp = wh_box2(vec2(abs(st.x - 266.65) - 4.95, st.y - 416.6), vec2(3.0, 2.47), 0.68);
            float edge = min(plate, stamp);
            float area = 1.0 - smoothstep(0.82, 2.95, edge);
            float inset = 1.0 - smoothstep(-0.64, -0.10, edge);
            float line = wh_strip_aa(edge, 0.11, 0.31, px_uv * 0.35);
            vec3 olive_ref = vec3(0.23, 0.27, 0.18);
            vec3 pigment = mix(olive_ref, base, 0.55) * (1.0 + 0.10 * cloud + 0.04 * patches + 0.035 * grain);
            albedo = mix(albedo, pow(max(pigment, vec3(0.001)), vec3(2.10)) * (1.0 - 0.095 * inset - 0.44 * line), area);
            rough = mix(rough, 0.441 + 0.08 * patches + 0.10 * line, area);
            F = mix(F, vec3(0.049 - 0.023 * line), area);
            n = wh_safe_norm(mix(n, body_n, area), fn);
        }

        // R8 paired fastener sockets on the green side flange
        if (st.x > 229.0 && st.x < 385.0 && st.y > 403.0 && st.y < 426.0 && (!has_local || abs(p.y) > 0.355))
        {
            float row = wh_strip(st.x - 322.0, 25.0, 6.0) * wh_strip(st.y - 413.0, 4.0, 3.0);
            float rad = min(length(st - vec2(319.6, 413.0)), length(st - vec2(328.0, 413.0)));
            vec3 pigment = base * (1.0 + 0.11 * cloud + 0.071 * patches + 0.09 * grain);
            albedo = mix(albedo, pow(max(pigment, vec3(0.001)), vec3(2.10)), row);
            n = wh_safe_norm(mix(n, body_n, row), fn);
            float bolt = 1.0 - smoothstep(0.84, 1.04, rad);
            float ring = wh_strip_aa(rad - 1.21, 0.11, 0.23, px_uv * 0.35);
            albedo = mix(albedo, vec3(0.005), bolt) + ring * vec3(0.042, 0.039, 0.029);
            rough = mix(rough, 0.39, ring);
            F = mix(F, vec3(0.139, 0.144, 0.151), ring);
        }

        wh_coachwork(p, has_local, st, base, T, B, fn, dirt, grain, px_uv, n, albedo, F, f90, rough, emission);
        wh_lower_body(st, p, has_local, T, B, fn, base, grain, patches, cloud, px, px_uv, n, albedo, F, f90, rough);
        wh_rocker(st, p, has_local, T, B, fn, base, grain, cloud, patches, px, px_uv, albedo, F, f90, rough, n);

        float liner_m = (has_local ? ((1.0 - smoothstep(0.387, 0.397, abs(p.y))) * smoothstep(0.305, 0.411, abs(p.x))) : 1.0)
                      * smoothstep(432.0, 444.0, st.y) * (1.0 - smoothstep(494.0, 500.0, st.y))
                      * (1.0 - smoothstep(204.0, 218.0, st.x));
        float trim_m = (has_local ? (smoothstep(0.305, 0.35, abs(p.y)) * (1.0 - smoothstep(0.475, 0.51, abs(p.x)))) : 1.0)
                     * smoothstep(171.0, 179.0, st.x)
                     * smoothstep(-0.18, 0.69, st.y - wh_trim_top(st.x))
                     * smoothstep(380.0, 390.0, st.y) * (1.0 - smoothstep(473.0, 477.0, st.y));
        if (liner_m + trim_m > 0.001)
        {
            wh_underbody(p, has_local, local_to_world, st, base, T, B, body_n, fn,
                         max(liner_m, trim_m), liner_m > trim_m, px, px_uv, albedo, F, f90, rough, n);
        }

        wh_cabin(p, has_local, local_to_world, st, base, body_n, fn, T, B, bevel,
                 grain, patches, cloud, px, px_uv, n, albedo, F, f90, rough, emission);
        wh_structure(p, has_local, local_to_world, st, base, body_n, fn, T, B, bevel,
                     grain, patches, cloud, px, px_uv, n, albedo, F, f90, rough);
    }
    else if (profile == WARTHOG_PROF_TIRES)
    {
        wh_tires_and_rim(uv, base, fn, n, T, B, px, albedo, F, f90, rough, n);
    }
    else if (profile == WARTHOG_PROF_TURRET)
    {
        float bevel = wh_sat(length(shaded_n - fn) * 1.65);
        float painted = smoothstep(0.012, 0.07, base.g - base.b);
        float edge = smoothstep(0.31, 0.92, bevel + 0.29 * patches + 0.23 * grain);
        float scratch_t = wh_sat((wh_noise(p * 240.0) * wh_nyquist(240.0, px) + 0.16 * spec_mask - 0.12) * 1.8);
        float rubbed = wh_sat(edge * 0.46 + 0.77 * scratch_t + 0.12 * patches + 0.14 * grain);
        float brush = wh_noise(vec3(uv * vec2(92.0, 1740.0), 2.0)) * wh_nyquist(900.0, px);

        albedo = pow(max(base, vec3(0.001)), vec3(1.964)) * (1.0 + 0.11 * cloud + 0.11 * patches + 0.18 * grain + 0.13 * brush);
        albedo += vec3(0.007, 0.008, 0.009);
        albedo = mix(albedo, vec3(0.176, 0.166, 0.140), rubbed * 0.67);
        rough = clamp(0.464 - 0.134 * spec_mask + 0.052 * grain + 0.06 * painted - 0.088 * rubbed, 0.29, 0.71);
        F = vec3(0.051 + 0.072 * spec_mask + 0.105 * rubbed);
        f90 = mix(vec3(0.74, 0.76, 0.74), vec3(0.90), wh_sat(spec_mask + rubbed));
        n = wh_tilt_safe(n, fn, T * (0.032 * grain) + B * (0.043 * brush));
    }
    else if (profile == WARTHOG_PROF_LIGHTS)
    {
        // Part 3 carries BOTH the circular turret deck floor AND the headlight/taillight/roof lamps
        bool is_deck = has_local
            ? (p.x < -0.26 && p.x > -0.74 && p.z < 0.45)
            : (st.x > 165.0 && st.x < 300.0 && st.y > 165.0 && st.y < 245.0);
        if (is_deck)
        {
            wh_platform_surface(p, has_local, local_to_world, st, T, B, fn,
                                grain, patches, cloud, px, n, albedo, F, f90, rough);
            emission = vec3(0.0);
        }
        else
        {
            bool tail = has_local ? (p.x < -0.85) : (st.x >= 14.0 && st.x < 40.0);
            vec3 lamp = tail ? vec3(1.0, 0.056, 0.008) : vec3(1.0, 0.91, 0.73);
            float L = dot(base, vec3(0.46, 0.43, 0.11));
            float ny_gr = wh_nyquist(1800.0, px);
            float grooves = cos((has_local ? p.y * 1875.0 : st.x * 16.0)) * ny_gr;
            float cross_g = sin((has_local ? p.z * 1700.0 : st.y * 16.0)) * ny_gr;
            emission = lamp * max(L, 0.35) * (tail ? 0.91 : 1.74) * (0.883 + 0.30 * grooves + 0.17 * cross_g);
            albedo = lamp * 0.08 * max(L, 0.25);
            rough = 0.21;
            F = vec3(0.078);
            f90 = vec3(0.92);
            n = wh_tilt_safe(n, fn, T * (0.18 * grooves));
        }
    }
    else if (profile == WARTHOG_PROF_WINDSHIELD)
    {
        float edge_frit = has_local
            ? wh_strip(abs(p.y) - 0.266, 0.006, 0.003)
            : wh_strip(min(min(st.x - 347.0, 450.0 - st.x), min(st.y - 173.0, 306.0 - st.y)), 0.0, 4.0);
        albedo = mix(vec3(0.004, 0.011, 0.013), vec3(0.006, 0.007, 0.008), edge_frit);
        rough = mix(0.077, 0.45, edge_frit);
        F = mix(vec3(0.043, 0.050, 0.052), vec3(0.028), edge_frit);
        f90 = mix(vec3(0.95, 0.98, 0.99), vec3(0.42), edge_frit);
    }
    else if (profile >= WARTHOG_PROF_DECAL_SPEED && profile <= WARTHOG_PROF_METER_SPEED)
    {
        wh_instruments(profile, uv, base_diff, base_em, T, B, fn, grain, px_uv,
                       n, albedo, F, f90, rough, emission);
    }
    else if (profile == WARTHOG_PROF_AMMO_BELT)
    {
        float brass = smoothstep(0.03, 0.16, base.r - base.b) * smoothstep(0.18, 0.45, base.r);
        float brush = wh_noise(vec3(uv * vec2(640.0, 48.0), 3.1)) * wh_nyquist(640.0, px);
        vec3 brass_c = vec3(0.42, 0.30, 0.10) * (1.0 + 0.18 * brush + 0.12 * grain);
        vec3 link_c = vec3(0.032, 0.035, 0.038) * (1.0 + 0.16 * grain + 0.12 * patches);
        albedo = mix(link_c, brass_c * 0.22, brass);
        F = mix(vec3(0.12, 0.13, 0.14), vec3(0.76, 0.58, 0.22), brass);
        f90 = mix(vec3(0.78), vec3(0.95, 0.88, 0.65), brass);
        rough = mix(0.46 + 0.06 * grain, 0.27 + 0.05 * brush, brass);
    }

    out_diff = max(albedo, vec3(0.0));
    out_n = wh_safe_norm(n, fn);
    out_rough = clamp(rough, 0.06, 0.96);
    out_f0 = clamp(F, 0.0, 1.0);
    out_f90 = clamp(f90, 0.0, 1.0);
    out_em = max(emission, vec3(0.0));
}

// Clean unified entry point matching the cross-pipeline PBR contract.
void warthog_pbr_eval(
    int profile,
    vec3 local_pos,
    vec2 uv,
    vec3 face_n,
    vec3 shaded_n,
    vec3 base_diff,
    float base_rough,
    vec3 base_f0,
    vec3 base_f90,
    vec3 base_em,
    float px,
    out vec3 out_diff,
    out vec3 out_n,
    out float out_rough,
    out vec3 out_f0,
    out vec3 out_f90,
    out vec3 out_em)
{
    bool has_local = (dot(local_pos, local_pos) > 1.0e-8 && dot(local_pos, local_pos) < 3.0);
    float spec_mask = clamp((max(base_f0.r, max(base_f0.g, base_f0.b)) - 0.025) * 4.5, 0.0, 1.0);
    warthog_pbr_eval_ex(
        profile, local_pos, has_local, mat3(1.0), uv, face_n, shaded_n,
        vec3(0.0), vec3(0.0), base_diff, base_rough, base_f0, base_f90, base_em,
        spec_mask, 0.0, px,
        out_diff, out_n, out_rough, out_f0, out_f90, out_em);
}

#endif // VEHICLE_WARTHOG_GLSL
