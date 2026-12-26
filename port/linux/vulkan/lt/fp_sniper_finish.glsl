// FP_SNIPER_FINISH.GLSL
//
// SRS99C-S2 AM Sniper Rifle R9 procedural PBR finish (faithful compute-safe port
// of Astra's sniper-r9 study: surface.frag finishSuite + body.glsl statusWindow).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically across:
//   - lt/material_draw.frag               (Mode 0 raster PT-native G-buffer)
//   - lt/lt2_pt_primary_shade_actors.comp (Mode 1/2 RT primary & VisBuf)
//   - lt/lt2_pt_wf_shade_model.comp       (Wavefront PT secondary bounce)
//
// Reserved family ID: PT_MAT_SCENERY_FAMILY_FP_SNIPER = 25u
// Part profiles:
//   0 (SNIPER_PROF_METAL): weapons/sniper rifle/shaders/sniper rifle metal
//   1 (SNIPER_PROF_GRIP) : weapons/sniper rifle/shaders/sniper rifle grip

#ifndef FP_SNIPER_FINISH_GLSL
#define FP_SNIPER_FINISH_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_FP_SNIPER
#define PT_MAT_SCENERY_FAMILY_FP_SNIPER 25u
#endif

#define SNIPER_PROF_METAL 0
#define SNIPER_PROF_GRIP  1

// ---------- Compute-safe SDF, noise & analytical-gradient helpers

float sn_rect(vec2 q, vec2 b, float r)
{
    vec2 z = abs(q) - b + r;
    return length(max(z, vec2(0.0))) + min(max(z.x, z.y), 0.0) - r;
}

float sn_join_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 d = b - a;
    float dd = max(dot(d, d), 1.0e-12);
    return length(p - a - d * clamp(dot(p - a, d) / dd, 0.0, 1.0));
}

float sn_stroke(float d, float width, float fw)
{
    float aa = max(0.05, 0.60 * fw);
    return 1.0 - smoothstep(width - aa, width + aa, abs(d));
}

float sn_inside(float d, float fw)
{
    float aa = max(0.06, 0.57 * fw);
    return 1.0 - smoothstep(-aa, aa, d);
}

float sn_rf_edge(float d, float w, float fw)
{
    float aa = max(0.012, 0.57 * fw);
    return 1.0 - smoothstep(w - aa, w + aa, abs(d));
}

float sn_rf_fill(float d, float fw)
{
    float aa = max(0.012, 0.56 * fw);
    return 1.0 - smoothstep(-aa, aa, d);
}

// Compute-safe value noise matching Astra's grainAt(uv) with Nyquist attenuation.
// Returns vec3(value in [-0.5, 0.5], d/du_scaled, d/dv_scaled).
vec3 sn_grain_grad(vec2 uv, vec2 fw_uv)
{
    vec2 p = uv * 1890.0;
    vec2 fw_p = fw_uv * 1890.0;
    float nyq = 1.0 - smoothstep(0.57, 1.90, length(fw_p));
    if (nyq <= 1.0e-4)
        return vec3(0.0);
    vec2 q = floor(p);
    vec2 st = fract(p);
    vec4 h = fract(sin(dot(q, vec2(37.0, 317.0)) + vec4(0.0, 37.0, 317.0, 354.0)) * 1642.76);
    vec2 t = st * st * (3.0 - 2.0 * st);
    vec2 dt = 6.0 * st * (1.0 - st);
    float a = mix(h.x, h.y, t.x);
    float b = mix(h.z, h.w, t.x);
    float val = (mix(a, b, t.y) - 0.5) * nyq;
    float gx = mix(h.y - h.x, h.w - h.z, t.y) * dt.x * nyq;
    float gy = (b - a) * dt.y * nyq;
    return vec3(val, gx, gy);
}

float sn_grain(vec2 uv, vec2 fw_uv)
{
    return sn_grain_grad(uv, fw_uv).x;
}

float sn_fiber(vec2 uv, vec2 fw_uv)
{
    vec2 c = uv * vec2(1540.0, 1430.0);
    vec2 f = fw_uv * vec2(1540.0, 1430.0);
    vec2 weave = sin(6.283185 * c) * (1.0 - smoothstep(vec2(0.23), vec2(0.58), f));
    return 0.5 * (weave.x + weave.y);
}

vec3 sn_safe_norm(vec3 v, vec3 fb)
{
    float l2 = dot(v, v);
    return (l2 > 1.0e-12) ? (v * inversesqrt(l2)) : fb;
}

// Compute-safe tangent basis (world-space dP/d(at.x) and dP/d(at.y) unit directions, plus
// meters per UV unit) matching Astra's surface.frag:1009-1013 orientation & handedness.
void sn_chart_basis(vec3 n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy, bool has_derivs,
                    vec3 tbn_t, vec3 tbn_b, out vec3 U, out vec3 B, out float inv_du_m, out float inv_dv_m)
{
    if (has_derivs)
    {
        vec2 ux = dux * 512.0;
        vec2 uy = duy * 512.0;
        float det = ux.x * uy.y - ux.y * uy.x;
        if (abs(det) > 1.0e-12)
        {
            float handed = (det >= 0.0) ? 1.0 : -1.0;
            vec3 rawU = (dpx * uy.y - dpy * ux.y) * handed;
            vec3 rawB = (dpy * ux.x - dpx * uy.x) * handed;
            float inv_det = 1.0 / abs(det);
            vec3 dp_du512 = rawU * inv_det;
            vec3 dp_dv512 = rawB * inv_det;
            float lu = length(dp_du512);
            float lv = length(dp_dv512);
            U = sn_safe_norm(dp_du512 - n * dot(n, dp_du512), sn_safe_norm(tbn_t, vec3(1.0, 0.0, 0.0)));
            B = sn_safe_norm(dp_dv512 - n * dot(n, dp_dv512), sn_safe_norm(tbn_b, vec3(0.0, 1.0, 0.0)));
            inv_du_m = (lu > 1.0e-6) ? (1.0 / (lu * 512.0)) : 5.0;
            inv_dv_m = (lv > 1.0e-6) ? (1.0 / (lv * 512.0)) : 5.0;
            return;
        }
    }
    U = sn_safe_norm(tbn_t - n * dot(n, tbn_t), vec3(1.0, 0.0, 0.0));
    B = sn_safe_norm(tbn_b - n * dot(n, tbn_b), vec3(0.0, 1.0, 0.0));
    inv_du_m = 5.0;
    inv_dv_m = 5.0;
}

vec3 sn_bump_tilt(vec3 n, vec3 U, vec3 B, vec2 slope_uv)
{
    vec3 s = U * slope_uv.x + B * slope_uv.y;
    float sl = length(s);
    if (sl > 1.0e-7)
        s *= min(1.0, 0.36 / sl);
    return sn_safe_norm(n - s, n);
}

// ---------- Side status window (body.glsl:32-74, Zone 8 authored insert on node 0)
// Local face coordinates s in mm relative to (42.36, 9.95, 66.05).
void sn_status_window(
    vec2 s, vec2 fw_s, mat3 pose, vec3 n_in, vec3 view_dir,
    out vec3 out_diff, out vec3 out_em, out vec3 out_n,
    out float out_rough, out vec3 out_f0, out vec3 out_f90)
{
    vec3 U = sn_safe_norm(pose[0], vec3(1.0, 0.0, 0.0));
    vec3 arc = sn_safe_norm(pose * vec3(0.013 * s.x, 1.0, s.y * (0.07 + 0.000672 * s.y * s.y)), n_in);
    float face_w = 1.0 - smoothstep(-0.185, 0.045, sn_rect(s, vec2(3.55, 6.20), 1.73));
    vec3 n = sn_safe_norm(mix(n_in, arc, face_w), n_in);
    vec3 H = sn_safe_norm(cross(U, n), vec3(0.0, 0.0, 1.0));
    U = sn_safe_norm(cross(n, H), U);

    vec3 v = sn_safe_norm(view_dir, n);
    float ci = clamp(dot(n, v), 0.0, 1.0);
    vec3 ray = refract(-v, n, 1.0 / 1.49);
    float ct = max(0.65, -dot(ray, n));
    vec2 rear = s + 0.43 * vec2(dot(ray, U), dot(ray, H)) / ct;

    float fw_mm = max(fw_s.x, fw_s.y);
    float wall = sn_rect(s, vec2(3.55, 6.20), 1.73);
    float frame = sn_rf_edge(wall - 0.91, 0.19, fw_mm);
    float seal = sn_rf_edge(wall - 0.18, 0.15, fw_mm);
    float glass = sn_rf_fill(wall, fw_mm);

    float row = clamp(floor((4.05 - rear.y) / 2.23), 0.0, 3.0);
    vec2 cell = rear - vec2(0.0, 2.91 - row * 2.23);
    float segment = sn_rect(cell, vec2(2.48, 0.737), 0.23);
    float witness = length(rear - vec2(0.0, 4.94)) - 0.54;
    float d = min(segment, witness);
    float aa = max(0.025, 0.55 * fw_mm);
    float lit = 1.0 - smoothstep(-aa, aa, d);
    float bleed = exp(-max(d, 0.0) * 4.7);
    float edge = sn_rf_edge(d - 0.135, 0.081, fw_mm);

    float chip = sn_grain(s * (4.4 / 1890.0), fw_s * (4.4 / 1890.0));
    float fresnel = 0.039 + 0.961 * pow(1.0 - ci, 5.0);
    vec3 pass_t = exp(-vec3(0.31, 0.105, 0.22) / ct) * (1.0 - fresnel);
    float depth = sn_rf_fill(sn_rect(rear, vec2(3.27, 5.93), 1.52), fw_mm);

    vec3 light = mix(vec3(0.028, 0.54, 0.004), vec3(0.115, 1.23, 0.022),
                     0.5 + 0.5 * cos(clamp(cell.y, -0.83, 0.83) * 3.45));
    if (witness < segment)
        light = vec3(0.24, 1.55, 0.09);

    float rim = frame * (0.75 + 0.35 * chip) + 0.16 * sn_rf_edge(wall - 0.59, 0.076, fw_mm);
    out_diff = mix(vec3(0.011, 0.015, 0.021) * (1.0 - 0.77 * seal),
                   vec3(0.002, 0.006, 0.004) * (1.0 + 0.88 * edge), glass);
    out_f0 = mix(vec3(0.064, 0.073, 0.090) * (1.0 - 0.86 * seal) + rim * vec3(0.21, 0.23, 0.25),
                 vec3(0.027, 0.030, 0.028), glass);
    out_em = glass * pass_t * depth * (light * lit * (1.0 + 0.043 * chip)
                                       + vec3(0.003, 0.056, 0.001) * bleed
                                       + vec3(0.001, 0.006, 0.001));
    out_f90 = vec3(mix(0.62, 0.67, glass));
    out_rough = clamp(mix(0.37 - 0.13 * frame + 0.24 * seal + 0.046 * chip, 0.115, glass), 0.085, 0.94);
    out_n = n;
}

// ---------- Main Sniper R9 procedural PBR evaluation (surface.frag:783-1079)

// Shared by the legacy FP path and the R9 atlas. 'at' is in study texels.
void sn_r9_faceplate(vec2 at, vec2 fw_uv, vec3 n, vec3 U, vec3 B, vec3 view_dir,
                     float inv_du_m, float inv_dv_m, float plate, float gritB,
                     inout vec3 diff, inout vec3 spec, inout vec3 f90, inout vec3 em,
                     inout float rough, inout vec3 mapped)
{
    vec2 uv = at / 512.0;
    float px_at = max(fw_uv.x, fw_uv.y) * 512.0;
    vec2 q = at - vec2(381.6, 484.96);
    float dial = length(at - vec2(340.6, 483.6)) - 7.96;
    float scope = sn_rect(at - vec2(378.1, 483.5), vec2(25.62, 7.78), 1.55);
    vec2 ip = at - vec2(420.45, 483.1);
    float ir = sn_rect(ip, vec2(7.85, 7.72), ip.y < 0.0 ? 7.70 : 0.52);
    float display = min(dial, scope);
    float bezel = min(display, ir);
    float glass = sn_inside(display, px_at);
    float sensor = sn_inside(ir, px_at);
    float pane = max(glass, sensor);
    float seal = sn_stroke(bezel - 0.16, 0.42, px_at);
    float turned = sn_stroke(bezel - 0.88, 0.38, px_at);
    float channel = sn_stroke(bezel - 1.53, 0.31, px_at);

    // Recessed hex-socket fasteners + "+ / -" and "IR" stencil markings
    vec2 p = at - vec2(340.45, 502.0);
    vec2 b = vec2(mod(p.x + 9.34, 18.68) - 9.34, p.y);
    float row = plate * (1.0 - smoothstep(31.0, 34.0, abs(p.x - 28.0)));
    float seat = sn_stroke(length(b) - 3.22, 0.53, px_at) * row;
    float head = sn_inside(length(b) - 2.68, px_at) * row;
    float rim = sn_stroke(length(b) - 2.32, 0.28, px_at) * row;
    vec2 a = abs(b);
    float socket = sn_inside(max(dot(a, vec2(0.866, 0.5)), a.y) - 0.96, px_at) * row;
    float plus = min(sn_rect(b - vec2(-2.52, -6.4), vec2(1.32, 0.32), 0.12),
                     sn_rect(b - vec2(-2.52, -6.4), vec2(0.31, 1.37), 0.12));
    float minus = sn_rect(b - vec2(2.52, -6.4), vec2(1.18, 0.32), 0.12);
    float ink = sn_inside(min(plus, minus), px_at) * row;

    vec2 label = at - vec2(420.45, 496.2);
    float I_ch = sn_rect(label - vec2(-2.45, 0.0), vec2(0.36, 1.94), 0.08);
    float R_ch = min(sn_rect(label - vec2(-0.54, 0.0), vec2(0.34, 1.94), 0.08),
                     abs(sn_rect(label - vec2(0.72, -0.87), vec2(1.29, 0.89), 0.58)) - 0.29);
    R_ch = min(R_ch, sn_join_dist(label, vec2(0.74, 0.04), vec2(2.33, 1.68)) - 0.35);
    ink = max(ink, sn_inside(min(I_ch, R_ch), px_at));

    float stain = sn_grain(uv * 0.102, fw_uv * 0.102);
    vec3 fine_g = sn_grain_grad(uv * vec2(0.58, 0.89), fw_uv * vec2(0.58, 0.89));
    float fine = fine_g.x;
    float etch = sn_grain(uv * vec2(0.56, 0.105), fw_uv * vec2(0.56, 0.105));
    float scratch = sn_stroke(sn_join_dist(q, vec2(6.0, 13.0), vec2(12.0, 17.0)), 0.075, px_at)
                  + sn_stroke(sn_join_dist(q, vec2(-34.0, -16.0), vec2(-31.0, -19.0)), 0.11, px_at);
    float burnish = clamp(0.14 + 0.46 * stain + 0.45 * fine + 0.47 * etch, 0.0, 1.0);
    float scuff = (0.56 * turned + 0.81 * rim + 0.74 * scratch) * burnish;
    float aoFace = (1.0 - 0.78 * channel) * (1.0 - 0.76 * seal) * (1.0 - 0.91 * seat);

    vec3 face = vec3(0.009, 0.011, 0.015) * (0.95 + 0.13 * stain + 0.11 * fine + 0.06 * gritB);
    face = mix(face, vec3(0.032, 0.034, 0.036) * (1.0 + 0.12 * etch), head);
    face += vec3(0.041, 0.044, 0.046) * scuff + vec3(0.009, 0.011, 0.014) * turned;
    face = mix(face, vec3(0.0018, 0.002, 0.003), socket);
    face = mix(face, vec3(0.245, 0.248, 0.224), ink * (0.92 + 0.13 * fine));

    // Optical parallax refraction into dial, wide screen & ruby IR collector
    vec3 V = sn_safe_norm(view_dir, n);
    vec2 slope = clamp((at - vec2(378.1, 483.5)) / vec2(25.62, 7.78), -1.0, 1.0) * vec2(0.006, 0.014);
    if (dial < scope)
        slope = (at - vec2(340.6, 483.6)) * 0.006;
    if (ir < display)
        slope = ip * 0.0095;
    vec3 clearN = sn_safe_norm(n + U * slope.x + B * slope.y, n);
    float cosI = clamp(dot(V, clearN), 0.0, 1.0);
    float eta = mix(1.495, 1.53, sensor);
    vec3 ray = refract(-V, clearN, 1.0 / eta);
    float cosT = max(0.40, -dot(ray, clearN));
    float mm = 1.32 + 0.41 * sensor;
    vec2 thick = mm * vec2(dot(ray, U), dot(ray, B)) / cosT;
    vec3 exitRay = refract(ray, n, eta);
    vec2 gap = (1.15 + sensor * 1.18) * vec2(dot(exitRay, U), dot(exitRay, B)) / max(0.34, -dot(exitRay, n));
    vec2 rear = at + thick + gap;

    float tube = length(rear - vec2(340.6, 483.6)) - 7.96;
    float screen = sn_rect(rear - vec2(378.1, 483.5), vec2(25.62, 7.78), 1.55);
    vec2 red = rear - vec2(420.45, 483.1);
    float redWall = sn_rect(red, vec2(7.85, 7.72), red.y < 0.0 ? 7.70 : 0.52);
    float rearD = min(redWall, min(tube, screen));
    float visible = 1.0 - smoothstep(-1.00, -0.58, rearD);
    float edgeGlass = 1.0 - smoothstep(0.04, 0.68, abs(bezel + 0.38));

    float reflectance = pow((eta - 1.0) / (eta + 1.0), 2.0);
    float reflectOuter = reflectance + (1.0 - reflectance) * pow(1.0 - cosI, 5.0);
    float reflectInner = reflectance + (1.0 - reflectance) * pow(1.0 - cosT, 5.0);
    vec3 medium = mix(vec3(0.085, 0.020, 0.052), vec3(0.192, 1.34, 1.02), sensor);
    vec3 tau = exp(-medium * mm / cosT);
    vec3 rt = tau * tau;
    vec3 multiple = 1.0 / max(1.0 - rt * reflectOuter * reflectInner, vec3(0.05));
    vec3 trans = tau * (1.0 - reflectOuter) * (1.0 - reflectInner) * multiple;

    float iris = length(red - vec2(0.0, -0.05));
    float annulus = sn_stroke(iris - 4.32, 0.25, px_at);
    float ringIR = sn_stroke(iris - 5.17, 0.12, px_at);
    float lens = 1.0 - smoothstep(3.20, 4.18, iris);
    float concavity = 0.33 + 0.67 * smoothstep(0.0, 7.0, iris);
    vec3 ruby = vec3(0.274, 0.086, 0.079) * concavity * (1.0 - 0.77 * lens)
              + vec3(0.167, 0.046, 0.025) * (annulus + 0.48 * ringIR);
    float innerLip = sn_stroke(rearD + 1.24, 0.14, px_at);
    vec3 phosphor = vec3(0.0022, 0.0075, 0.0048) * (1.0 + 0.27 * fine);
    vec3 backing = mix(phosphor, ruby, sensor);
    vec3 wall = vec3(0.0046, 0.005, 0.0058) + vec3(0.026, 0.029, 0.032) * sn_stroke(rearD + 0.52, 0.17, px_at);
    vec3 cavity = mix(wall, backing, visible) + innerLip * vec3(0.013, 0.017, 0.013);

    face = mix(face * aoFace, cavity * rt * multiple, pane);
    diff = mix(diff, face, plate);

    vec3 f0_p = mix(vec3(0.024, 0.026, 0.030), vec3(0.105, 0.112, 0.122), turned);
    f0_p = mix(f0_p, vec3(0.205, 0.215, 0.230), head);
    f0_p = (f0_p + vec3(0.082) * scuff) * aoFace * (1.0 - 0.95 * socket);
    vec3 glassF0 = vec3(reflectance) * vec3(0.91, 0.96, 1.05)
                 + rt * multiple * reflectInner * (1.0 - reflectOuter) * (1.0 - reflectOuter);
    glassF0 += vec3(0.045, 0.033, 0.026) * sensor * lens + vec3(0.024) * edgeGlass;
    spec = mix(spec, mix(f0_p, glassF0, pane), plate);
    f90 = mix(f90, mix(vec3(0.265 + 0.35 * head) * aoFace, vec3(0.985), pane), plate);

    float satin = 0.492 + 0.061 * stain + 0.052 * fine - 0.12 * turned - 0.115 * head - 0.07 * scuff + 0.21 * socket;
    rough = mix(rough, mix(satin, 0.105 + 0.018 * fine + 0.021 * sensor + 0.04 * edgeGlass, pane), plate);

    float sweep = exp(-0.079 * pow(abs(rear.y - 483.5), 2.0));
    float bounce = exp(-0.88 * abs(display + 0.74)) * (0.14 + 0.86 * sweep);
    float fringe = exp(-1.35 * abs(display - 0.22));
    em += vec3(0.0018, 0.029, 0.007) * trans * (glass * (0.28 + 0.38 * visible * sweep) + 1.33 * bounce + 0.33 * fringe) * plate;

    vec2 panel_dh = (0.000006 * (1.0 - pane) * fine_g.yz * vec2(0.58, 0.89)) * 1890.0 * vec2(inv_du_m, inv_dv_m);
    // Differentiate the socket wall in chart space. The original study
    // subtracted socket depth from height, which was lost in the port.
    float hex = max(dot(a, vec2(.8660254, .5)), a.y);
    float aa = max(.16, .64 * px_at);
    float w = clamp(.5 + .5 * (hex - .96) / aa, 0., 1.);
    vec2 side = (a.x * .8660254 > .5 * a.y) ? vec2(.8660254, .5) : vec2(0., 1.);
    vec2 recess = sign(b) * side * (.000045 * 3. * w * (1. - w) / aa);
    vec2 crown = b / max(length(b), .001) * (.000035 * rim);
    panel_dh += (recess - crown) * (512. * row * (1. - smoothstep(.55, 1.85, px_at)))
              * vec2(inv_du_m, inv_dv_m);
    vec3 panelN = sn_bump_tilt(n, U, B, panel_dh);
    mapped = sn_safe_norm(mix(mapped, mix(panelN, clearN, pane), plate), n);
}

// Authored R9 housing. Both routes supply unwrapped study coordinates and
// the footprint in normalized source UVs, independent of the atlas pitch.
void sn_r9_housing(vec2 housing, vec2 fw_uv, vec3 n, vec3 U, vec3 B,
                   float inv_du_m, float inv_dv_m, out vec3 out_diff,
                   out vec3 out_f0, out vec3 out_f90, out vec3 out_em,
                   out float out_rough, out vec3 out_n)
{
    float pos = housing.x - 303.0;
    float barrel = step(360.0, housing.x);
    float band = (housing.x - 318.0) * (32.0 / 39.0);
    float cap = 1.0 - smoothstep(15.5, 17.0, band);
    float bead = 1.0 - smoothstep(3.5, 4.6, band);
    float seal = max(smoothstep(3.5, 4.6, band) * (1.0 - smoothstep(6.8, 7.9, band)),
                     smoothstep(15.7, 17.0, band) * (1.0 - smoothstep(19.0, 20.5, band)));
    float seat = max(1.0 - smoothstep(0.11, 0.38, abs(pos - 75.03)),
                     1.0 - smoothstep(0.19, 0.54, abs(pos - 118.72)));
    float turned = max(0.86 * exp(-pow(abs(band - 10.2) * 0.83, 2.0)),
                       0.48 * exp(-pow(abs(band - 21.5), 2.0)));
    turned += 0.60 * exp(-pow(abs(band - 2.4) * 1.15, 2.0));
    turned += 0.62 * exp(-pow(abs(pos - 75.56) * 6.0, 2.0))
            + 0.72 * exp(-pow(abs(pos - 119.26) * 6.0, 2.0));

    vec2 m_scale = vec2(mix(0.25, 0.72, barrel), 0.57);
    vec2 mUV = housing * m_scale / 512.0;
    vec2 fw_m = fw_uv * m_scale;
    float broad = sn_grain(mUV * 0.063, fw_m * 0.063);
    vec3 fine_g = sn_grain_grad(mUV * 0.83, fw_m * 0.83);
    vec3 stip_g = sn_grain_grad(mUV * 0.414, fw_m * 0.414);
    float fine = fine_g.x;
    float stipple = stip_g.x;
    float touch = sn_grain(mUV * vec2(0.091, 0.17), fw_m * vec2(0.091, 0.17));

    float polished = turned * clamp(0.27 + 0.75 * broad + 0.70 * fine + 0.68 * stipple + 0.34 * touch, 0.0, 1.0);
    float gasket = max(seal, seat);
    float roll = exp(-pow(abs(band - 3.36) * 1.71, 2.0)) + 0.65 * exp(-pow(abs(band - 16.0) * 0.93, 2.0));
    float exposed = roll * smoothstep(0.12, 0.43, broad + 0.45 * stipple + 0.38 * fine);
    polished = clamp(polished + 0.38 * roll + 0.73 * exposed, 0.0, 1.0);

    vec3 color = mix(vec3(0.016, 0.020, 0.025), vec3(0.009, 0.011, 0.014), barrel);
    color = mix(color, vec3(0.009, 0.011, 0.014), cap);
    color = mix(color, vec3(0.015, 0.018, 0.021), bead);
    color = mix(color, vec3(0.0019, 0.0024, 0.0031), gasket);

    out_diff = color * (1.0 + 0.17 * broad + 0.16 * stipple + 0.14 * fine)
             + vec3(0.019, 0.021, 0.022) * polished;
    out_f0 = mix(vec3(0.026, 0.029, 0.032), vec3(0.021, 0.024, 0.028), barrel);
    out_f0 += vec3(0.025, 0.027, 0.028) * cap + vec3(0.064, 0.072, 0.078) * polished;
    out_f0 += vec3(0.048, 0.052, 0.058) * bead;
    out_f0 = (out_f0 + vec3(0.10, 0.11, 0.12) * exposed) * (1.0 - 0.84 * gasket);
    out_f90 = vec3(0.26, 0.27, 0.29) * (1.0 - 0.68 * gasket) + vec3(0.22) * polished;
    out_em = vec3(0.0);
    out_rough = clamp(0.436 + 0.042 * barrel - 0.061 * cap + 0.20 * gasket - 0.112 * polished
                      + 0.086 * broad + 0.075 * fine + 0.063 * stipple - 0.082 * touch - 0.046 * exposed,
                      0.085, 0.94);

    vec2 dh = (0.0000058 * 0.414 * stip_g.yz + 0.000006 * 0.83 * fine_g.yz) * (1890.0 * m_scale) * vec2(inv_du_m, inv_dv_m);
    out_n = sn_bump_tilt(n, U, B, dh);
}

void fp_sniper_r9_eval(
    int profile,
    bool has_local,
    vec3 local_pos,
    mat3 l2w,
    vec2 uv,
    vec2 dux,
    vec2 duy,
    vec3 dpx,
    vec3 dpy,
    bool has_derivs,
    vec3 base_srgb,
    vec3 soft_base_srgb,
    vec4 orm,
    vec3 face_n,
    vec3 shaded_n,
    vec3 view_dir,
    vec3 tbn_t,
    vec3 tbn_b,
    out vec3 out_diff,
    out vec3 out_em,
    out vec3 out_n,
    out float out_rough,
    out vec3 out_f0,
    out vec3 out_f90)
{
    bool is_grip = (profile == SNIPER_PROF_GRIP);
    vec3 n = sn_safe_norm(shaded_n, face_n);
    vec2 fw_uv = has_derivs ? (abs(dux) + abs(duy)) : vec2(1.0 / 512.0);
    fw_uv = max(fw_uv, vec2(1.0e-5));
    vec2 fw_at = fw_uv * 512.0;
    float px_at = max(fw_at.x, fw_at.y);

    // 1. Authored side status window insert on node 0 (rt_recipe_sniper_r9.c:562-579)
    //    Located at local_pos in mm around (42.36 +/- 5.5, 7.0..11.0, 66.05 +/- 8.5),
    //    with uv = (x/20 + 0.25, h/16 + 0.5). Double-check local_pos AND uv to avoid
    //    any false trigger on retail body triangles.
    if (!is_grip && has_local &&
        local_pos.x > 0.0365 && local_pos.x < 0.0485 &&
        local_pos.y > 0.0065 && local_pos.y < 0.0115 &&
        local_pos.z > 0.0575 && local_pos.z < 0.0745)
    {
        vec2 s_mm = vec2(local_pos.x * 1000.0 - 42.36, local_pos.z * 1000.0 - 66.05);
        vec2 expected_q = vec2(s_mm.x / 20.0 + 0.25, s_mm.y / 16.0 + 0.5);
        if (abs(uv.x - expected_q.x) < 0.06 && abs(uv.y - expected_q.y) < 0.06)
        {
            vec2 fw_s = fw_uv * vec2(20.0, 16.0);
            sn_status_window(s_mm, max(fw_s, vec2(0.02)), l2w, n, view_dir,
                             out_diff, out_em, out_n, out_rough, out_f0, out_f90);
            return;
        }
    }

    vec3 U, B;
    float inv_du_m, inv_dv_m;
    sn_chart_basis(n, dpx, dpy, dux, duy, has_derivs, tbn_t, tbn_b, U, B, inv_du_m, inv_dv_m);

    vec2 chart = fract(uv) * 512.0;

    // 2. Closed machined adjustment wheel (surface.frag:784-799)
    if (!is_grip && all(greaterThan(chart, vec2(9.0, 3.0))) && all(lessThan(chart, vec2(111.0, 52.0))))
    {
        float ring = (chart.y - 6.0) / 2.5;
        float core = smoothstep(13.5, 15.2, ring);
        float shank = 1.0 - smoothstep(2.4, 4.4, ring);
        vec3 rake_g = sn_grain_grad(chart * vec2(0.000072, 0.00147), fw_at * vec2(0.000072, 0.00147));
        float rake = rake_g.x;
        float rub = sn_grain(chart * 0.00038, fw_at * 0.00038);
        float cut = smoothstep(0.02, 0.96, cos((chart.x - 12.0) * 1.04719755))
                  * smoothstep(5.0, 7.0, ring) * (1.0 - smoothstep(8.0, 10.0, ring));
        float edge = exp(-pow(abs(ring - 11.0) * 0.72, 2.0));
        float dirt = clamp(0.74 * core + 0.34 * cut + 0.27 * shank, 0.0, 1.0);
        out_diff = vec3(0.078, 0.081, 0.083) * (1.0 - 0.82 * dirt + 0.15 * rub);
        out_f0 = vec3(0.36, 0.385, 0.406) * (1.0 - 0.93 * dirt + 0.15 * rake + 0.30 * edge);
        out_f90 = vec3(0.82, 0.83, 0.85) * (1.0 - 0.58 * dirt);
        out_em = vec3(0.0);
        out_rough = clamp(0.318 + 0.20 * dirt - 0.074 * edge + 0.047 * rake + 0.041 * rub, 0.085, 0.94);
        vec2 slope = vec2(rake_g.y * 0.000072 * 512.0, rake_g.z * 0.00147 * 512.0) * (1890.0 * 0.000003) * vec2(inv_du_m, inv_dv_m);
        out_n = sn_bump_tilt(n, U, B, slope);
        return;
    }

    // 3. Authored scope housing & optical barrel loft (surface.frag:800-837)
    vec2 housing = chart;
    if (!is_grip && all(greaterThan(housing, vec2(315.0, 362.0))) && all(lessThan(housing, vec2(443.0, 457.0))))
    {
        sn_r9_housing(housing, fw_uv, n, U, B, inv_du_m, inv_dv_m,
                      out_diff, out_f0, out_f90, out_em, out_rough, out_n);
        return;
    }

    // 4. Full rifle receiver, powder-coated spine, blackened steel, grip & rear faceplate (surface.frag:839-1079)
    float ao = clamp(orm.r, 0.15, 1.0);
    float wear = clamp(orm.b, 0.0, 1.0);
    float gloss = clamp(orm.a, 0.0, 1.0);
    vec2 at = chart;
    vec3 grit_g = sn_grain_grad(uv, fw_uv);
    float grit = grit_g.x;
    vec3 pigment = pow(clamp(mix(base_srgb, soft_base_srgb, 0.39), 0.0, 1.0), vec3(2.2));
    vec3 mapped = n;
    float dark = is_grip ? 1.0 : 0.0;

    float shell = sn_inside(sn_rect(at - vec2(378.0, 413.0), vec2(65.0, 45.0), 1.0), px_at);
    float plate = sn_inside(sn_rect(at - vec2(381.0, 485.0), vec2(65.0, 25.0), 3.0), px_at);
    float grip = sn_inside(sn_rect(at - vec2(203.0, 145.0), vec2(56.0, 15.0), 3.0), px_at);
    vec2 hatch_uv = mat2(0.707, 0.707, -0.707, 0.707) * uv;
    float hatching = sn_fiber(hatch_uv, fw_uv * 1.414);
    float nickel = sn_inside(sn_rect(at - vec2(206.0, 288.0), vec2(52.0, 33.0), 2.0), px_at);

    float wearMask = smoothstep(0.25, 0.90, wear) * (1.0 - dark);
    float polish = clamp(0.08 + 0.51 * gloss + 0.24 * wearMask + 0.17 * nickel - 0.10 * shell, 0.0, 1.0) * (1.0 - dark);
    float rough = 0.51 - 0.14 * polish + 0.13 * dark + 0.85 * (orm.g - 0.49 + 0.16 * gloss + 0.14 * wear) + 0.024 * grit;

    vec3 diff = (pigment * vec3(0.83, 0.87, 0.94) * (1.0 - 0.35 * polish) + vec3(0.005, 0.0059, 0.0075)) * ao;
    diff += vec3(0.010, 0.011, 0.013) * (shell + 0.72 * nickel) + vec3(0.013, 0.015, 0.017) * wearMask;
    diff *= 1.0 + 0.058 * grit + 0.14 * hatching * grip;
    vec3 spec = mix(vec3(0.014, 0.015, 0.017), vec3(0.23, 0.24, 0.26), polish * polish) * ao;
    vec3 f90 = mix(vec3(0.16, 0.18, 0.21), vec3(0.65, 0.68, 0.71), polish) * ao;
    vec3 em = vec3(0.0);

    // Longitudinal insets on scope shell fallback chart
    float line = abs(at.y - 412.6) - 35.2;
    float seam = sn_stroke(line, 0.36, px_at) * shell;
    float edge = sn_stroke(abs(line) - 0.61, 0.19, px_at) * shell;
    diff *= 1.0 - 0.55 * seam;
    spec += vec3(0.064) * edge;

    vec2 stria = mat2(0.983, -0.18, 0.18, 0.983) * uv;
    vec3 brush_g1 = sn_grain_grad(stria * vec2(0.108, 0.72), fw_uv * vec2(0.25, 0.74));
    vec3 brush_g2 = sn_grain_grad(uv * vec2(0.31, 0.78), fw_uv * vec2(0.31, 0.78));
    float brush = brush_g1.x + 0.46 * brush_g2.x;
    float haze = sn_grain(uv * 0.042, fw_uv * 0.042);

    float tool = sn_inside(sn_rect(at - vec2(128.0, 458.0), vec2(125.0, 39.0), 2.0), px_at) * (1.0 - dark);
    float coat = sn_inside(sn_rect(at - vec2(396.0, 310.0), vec2(54.0, 49.0), 2.0), px_at) * (1.0 - dark);

    diff *= mix(vec3(1.0), vec3(0.71, 0.83, 1.03), coat) * (1.0 + 0.096 * brush + 0.091 * haze);
    diff += vec3(0.010, 0.012, 0.016) * tool;
    spec += vec3(0.032, 0.036, 0.040) * tool * (1.0 + 0.27 * brush);
    spec *= 1.0 - 0.22 * coat;
    rough = mix(rough, 0.401 + 0.06 * haze + 0.102 * brush - 0.045 * wearMask, tool);
    rough = mix(rough, 0.370 + 0.052 * haze + 0.056 * brush, coat);
    rough = mix(rough, 0.656 + 0.055 * grit, dark);

    vec2 base_slope = (0.000011 * (0.55 + tool) * (brush_g1.yz * vec2(0.108, 0.72) + 0.46 * brush_g2.yz * vec2(0.31, 0.78)))
                    * 1890.0 * vec2(inv_du_m, inv_dv_m);
    mapped = sn_bump_tilt(mapped, U, B, base_slope);

    // Satin brushed alloy receiver & blued collar (aligned across rotated top strip)
    float strip = sn_inside(sn_rect(at - vec2(480.55, 361.8), vec2(10.75, 133.3), 0.2), px_at);
    float side = sn_inside(sn_rect(at - vec2(260.0, 195.0), vec2(246.0, 22.0), 0.5), px_at);
    float front = sn_inside(sn_rect(at - vec2(405.0, 171.0), vec2(101.0, 4.0), 0.5), px_at);
    float alloy = max(max(side, front), strip) * (1.0 - dark);
    float metalZone = max(tool, alloy);

    vec2 stripUV = vec2(305.7 - (at.y - 230.4) * 1.081, 174.4 - (at.x - 471.7) * 0.72);
    vec2 aligned = mix(uv, stripUV / 512.0, strip);
    vec2 fw_al = mix(fw_uv, fw_uv.yx * vec2(1.081, 0.72), strip);

    vec3 gritA_g = sn_grain_grad(aligned * vec2(0.408, 0.532), fw_al * vec2(0.408, 0.532));
    vec3 gritB_g = sn_grain_grad(aligned * vec2(0.916, 0.799), fw_al * vec2(0.916, 0.799));
    float gritA = gritA_g.x;
    float gritB = gritB_g.x;
    vec3 brushed_g = sn_grain_grad(aligned * vec2(0.142, 0.815), fw_al * vec2(0.142, 0.815));
    float brushed = brushed_g.x + 0.42 * sn_grain(aligned * vec2(0.24, 1.18), fw_al * vec2(0.24, 1.18));
    float broad = sn_grain(aligned * vec2(0.067, 0.109), fw_al * vec2(0.067, 0.109));
    float worn = clamp(0.42 + 0.55 * broad + 0.41 * gritB + 0.30 * brushed, 0.0, 1.0);

    float fleck = sn_grain(aligned * 0.285, fw_al * 0.285);
    float scald = sn_grain(aligned * vec2(0.013, 0.031), fw_al * vec2(0.013, 0.031));
    float corrosion = smoothstep(-0.05, 0.245, scald + 0.41 * broad);
    float oxide = smoothstep(0.29, 0.57, fleck + 0.53 * broad + 0.18 * gritB) * alloy * corrosion;
    vec3 lathe_g = sn_grain_grad(aligned * vec2(0.029, 0.62), fw_al * vec2(0.029, 0.62));
    float lathe = lathe_g.x;
    float rub = smoothstep(0.12, 0.46, brushed + 0.30 * broad) * alloy;

    vec3 metalColor = mix(vec3(0.039, 0.045, 0.051), vec3(0.042, 0.046, 0.050), tool);
    diff = mix(diff, metalColor * (1.0 + 0.18 * brushed + 0.10 * gritB + 0.18 * broad), metalZone);
    spec = mix(spec, vec3(0.136, 0.148, 0.161) * (1.0 + 0.18 * gritA + 0.14 * broad + 0.23 * lathe), metalZone);
    f90 = mix(f90, vec3(0.52, 0.55, 0.58), metalZone);
    rough = mix(rough, 0.379 + 0.06 * broad + 0.074 * brushed + 0.044 * gritB + 0.058 * lathe, metalZone);
    diff *= mix(vec3(1.0), vec3(0.63, 0.405, 0.285), oxide);
    spec *= 1.0 - 0.76 * oxide + 0.51 * rub;
    rough += 0.128 * oxide - 0.046 * rub;

    vec2 metal_dh = (0.0000042 * gritB_g.yz * vec2(0.916, 0.799)
                   + 0.0000054 * gritA_g.yz * vec2(0.408, 0.532)
                   + 0.0000040 * brushed_g.yz * vec2(0.142, 0.815)
                   + 0.0000060 * lathe_g.yz * vec2(0.029, 0.62)) * 1890.0 * vec2(inv_du_m, inv_dv_m);
    vec3 metalN = sn_bump_tilt(n, U, B, metal_dh);
    mapped = sn_safe_norm(mix(mapped, metalN, metalZone), n);

    // Quiet powder-coated broad spine with chipped bare-metal shoulder rolls
    float shoulder = max(1.0 - smoothstep(0.35, 3.4, abs(at.y - 283.7)),
                         1.0 - smoothstep(0.38, 3.6, abs(at.y - 331.3)));
    float chip = shoulder * smoothstep(0.23, 0.49, fleck + 0.37 * gritB + 0.21 * gritA + 0.50 * broad);
    float rubEdge = shoulder * worn;
    vec3 coatColor = vec3(0.013, 0.016, 0.020) * (1.0 + 0.17 * gritA + 0.15 * gritB + 0.22 * broad);
    coatColor += vec3(0.026, 0.028, 0.031) * chip + vec3(0.006) * rubEdge;
    diff = mix(diff, coatColor, coat);
    spec = mix(spec, vec3(0.027, 0.030, 0.034) * (1.0 + 0.15 * gritB + 0.41 * rubEdge) + vec3(0.105, 0.113, 0.124) * chip, coat);
    f90 = mix(f90, vec3(0.266, 0.281, 0.297) + vec3(0.21) * chip, coat);
    rough = mix(rough, 0.462 + 0.052 * broad + 0.078 * gritA + 0.06 * gritB - 0.09 * rubEdge - 0.103 * chip, coat);
    vec2 enam_dh = (0.0000044 * gritB_g.yz * vec2(0.916, 0.799) + 0.0000051 * gritA_g.yz * vec2(0.408, 0.532)) * 1890.0 * vec2(inv_du_m, inv_dv_m);
    mapped = sn_safe_norm(mix(mapped, sn_bump_tilt(n, U, B, enam_dh), coat), n);

    // Rolled blackened steel guard & phosphate saddle
    float loopMask = sn_inside(sn_rect(at - vec2(385.0, 113.0), vec2(32.4, 35.0), 0.75), px_at) * (1.0 - dark);
    float mount = sn_inside(sn_rect(at - vec2(71.0, 403.0), vec2(60.0, 14.4), 0.56), px_at) * (1.0 - dark);
    float stock = max(loopMask, mount);
    float edgeLight = smoothstep(71.0, 80.0, abs(at.y - 165.0)) * loopMask;
    float collarWear = smoothstep(0.20, 0.49, gritA + 0.44 * broad + 0.27 * gritB) * edgeLight;
    float touch = smoothstep(-0.11, 0.35, sn_grain(uv * 0.033, fw_uv * 0.033) + 0.31 * gritA);
    vec3 steel = mix(vec3(0.013, 0.015, 0.018), vec3(0.009, 0.011, 0.014), loopMask);
    steel = steel * (1.0 + 0.15 * broad + 0.14 * gritB) + vec3(0.029) * collarWear;
    diff = mix(diff, steel, stock);
    spec = mix(spec, vec3(0.051, 0.056, 0.062) * (0.71 + 0.50 * loopMask + 0.21 * touch) + vec3(0.097) * collarWear, stock);
    f90 = mix(f90, vec3(0.37 + 0.15 * loopMask), stock);
    rough = mix(rough, 0.494 - 0.086 * loopMask - 0.051 * touch + 0.056 * gritB - 0.089 * collarWear, stock);
    vec2 sad_dh = (0.000005 * gritB_g.yz * vec2(0.916, 0.799) + 0.000004 * gritA_g.yz * vec2(0.408, 0.532)) * 1890.0 * vec2(inv_du_m, inv_dv_m);
    mapped = sn_safe_norm(mix(mapped, sn_bump_tilt(n, U, B, sad_dh), stock), n);

    // Mold-tool stippled elastomer grip & buttstock (profile == SNIPER_PROF_GRIP)
    if (is_grip)
    {
        vec3 dimp1_g = sn_grain_grad(uv * 0.41, fw_uv * 0.41);
        vec3 dimp2_g = sn_grain_grad(uv * 0.76, fw_uv * 0.76);
        float dimple = dimp1_g.x + 0.62 * dimp2_g.x;
        float compression = smoothstep(-0.18, 0.38, haze + 0.24 * gritA);
        float nib = smoothstep(0.025, 0.33, dimple) * (1.0 - 0.65 * compression);
        vec3 rubber = vec3(0.0081, 0.0094, 0.0116) * (1.0 + 0.24 * dimple + 0.19 * broad + 0.15 * nib);
        diff = rubber;
        spec = vec3(0.023, 0.024, 0.027) * (1.0 + 0.15 * compression - 0.14 * nib);
        f90 = vec3(0.265);
        rough = 0.658 - 0.096 * compression + 0.065 * dimple;
        vec2 rub_dh = (0.000022 * (dimp1_g.yz * 0.41 + 0.62 * dimp2_g.yz * 0.76)) * 1890.0 * vec2(inv_du_m, inv_dv_m);
        mapped = sn_bump_tilt(n, U, B, rub_dh);
    }

    // 5. Rear scope faceplate: dual optical panes, ruby IR collector, hex fasteners & stencil ink (surface.frag:961-1077)
    if (!is_grip && plate > 0.001)
    {
        sn_r9_faceplate(at, fw_uv, n, U, B, view_dir, inv_du_m, inv_dv_m, plate, gritB,
                        diff, spec, f90, em, rough, mapped);
    }

    out_diff = max(diff, vec3(0.0));
    out_em = max(em, vec3(0.0));
    out_n = sn_safe_norm(mapped, face_n);
    out_rough = clamp(rough, 0.085, 0.94);
    out_f0 = clamp(spec, 0.0, 1.0);
    out_f90 = clamp(f90, 0.0, 1.0);
}

#endif // FP_SNIPER_FINISH_GLSL
