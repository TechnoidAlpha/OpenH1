// ACTOR_JACKAL.GLSL
//
// Covenant Jackal (Kig-Yar) & carried energy shield physically pure procedural PBR
// finish (faithful real-time 4K port of Astra's jackal-study R4: surfaces.py,
// finish.glsl, panel.glsl, clothes.glsl, helmet.glsl, hide.glsl, shield.glsl,
// and motion/pulse.py).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// All micro-details, cellular scales, weave, and chart seams are evaluated in
// pose-invariant UV chart space (fract(uv) * 256.0) with Nyquist footprint filtering
// so animated and ragdolled Jackals never swim or alias at any distance.
//
// Shared identically between lt/material_draw.frag (Mode 0 raster),
// lt/pt_eval_surface.glsl (Mode 1/2 RT primary), and
// lt/lt2_pt_wf_shade_model.comp / lt/lt2_pt_ser_model.rchit (secondary RT bounces).
//
// Assigned family ID: PT_MAT_SCENERY_FAMILY_JACKAL = 14u
// Part profiles (sc_prof, matching Halo CE characters/jackal/jackal shader slots 0..6):
//   0 (JACKAL_PART_TEETH)  : characters/jackal/shaders/jackal teeth and spikes
//   1 (JACKAL_PART_HEAD)   : characters/jackal/shaders/jackal head
//   2 (JACKAL_PART_EYES)   : characters/jackal/shaders/jackal eyes
//   3 (JACKAL_PART_ARMS)   : characters/jackal/shaders/jackal arms
//   4 (JACKAL_PART_TORSO)  : characters/jackal/shaders/jackal torso
//   5 (JACKAL_PART_LEGS)   : characters/jackal/shaders/jackal legs
//   6 (JACKAL_PART_SHIELD) : characters/jackal/shaders/jackal shield

#ifndef ACTOR_JACKAL_GLSL
#define ACTOR_JACKAL_GLSL

// The procedural finish starts from b0 on both canonical paths.
// Exclude the eye draw, which reuses the head multi bitmap without
// a change-color source.
void jackal_rank(uint p, float mask, vec3 cc, inout vec3 diffuse, inout vec3 f0)
{
    if (p != 1u && (p < 3u || p > 5u)) return;
    vec3 dye = pow(mix(vec3(1.), clamp(cc, 0., 1.), clamp(mask, 0., 1.)), vec3(2.2));
    diffuse *= dye;
    f0 = min(f0, vec3(.032)) + max(f0 - .032, vec3(0.)) * dye;
}

#ifndef PT_MAT_SCENERY_FAMILY_JACKAL
#define PT_MAT_SCENERY_FAMILY_JACKAL 14u
#endif

#define JACKAL_PART_TEETH  0
#define JACKAL_PART_HEAD   1
#define JACKAL_PART_EYES   2
#define JACKAL_PART_ARMS   3
#define JACKAL_PART_TORSO  4
#define JACKAL_PART_LEGS   5
#define JACKAL_PART_SHIELD 6

// Compute-safe tangent-plane UV gradients (world units^-1 per UV unit).
void jackal_tangent_grads(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
                          out vec3 grad_u, out vec3 grad_v)
{
    float area = dot(cross(dpx, dpy), face_n);
    if (abs(area) > 1.0e-12)
    {
        vec3 e1 = cross(dpy, face_n);
        vec3 e2 = cross(face_n, dpx);
        float inv_area = 1.0 / area;
        grad_u = (e1 * dux.x + e2 * duy.x) * inv_area;
        grad_v = (e1 * dux.y + e2 * duy.y) * inv_area;
    }
    else
    {
        grad_u = vec3(0.0);
        grad_v = vec3(0.0);
    }
}

// ---------- fast deterministic hashes & Nyquist-filtered 2D noise in UV chart space

vec2 jkl_hash22(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

float jkl_hash21(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

// Smooth value noise in [-0.5, 0.5] with Nyquist footprint attenuation.
float jkl_vnoise(vec2 p, vec2 fw_p)
{
    float atten = 1.0 - smoothstep(0.45, 1.55, length(fw_p));
    if (atten <= 1.0e-4)
        return 0.0;
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = jkl_hash21(i);
    float b = jkl_hash21(i + vec2(1.0, 0.0));
    float c = jkl_hash21(i + vec2(0.0, 1.0));
    float d = jkl_hash21(i + vec2(1.0, 1.0));
    return (mix(mix(a, b, u.x), mix(c, d, u.x), u.y) - 0.5) * atten;
}

// Value noise + analytical gradient (val in [-0.5, 0.5], grad in p units).
vec3 jkl_vnoise_g(vec2 p, vec2 fw_p)
{
    float atten = 1.0 - smoothstep(0.45, 1.55, length(fw_p));
    if (atten <= 1.0e-4)
        return vec3(0.0);
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = jkl_hash21(i);
    float b = jkl_hash21(i + vec2(1.0, 0.0));
    float c = jkl_hash21(i + vec2(0.0, 1.0));
    float d = jkl_hash21(i + vec2(1.0, 1.0));
    float k0 = a;
    float k1 = b - a;
    float k2 = c - a;
    float k3 = a - b - c + d;
    float val = (k0 + k1 * u.x + k2 * u.y + k3 * u.x * u.y - 0.5) * atten;
    vec2 g = vec2(k1 + k3 * u.y, k2 + k3 * u.x) * du * atten;
    return vec3(val, g);
}

// Linearize sRGB color (matching pow(color, vec3(2.2)) in R4 portrait.comp).
vec3 jkl_srgb_to_lin(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

// ---------- SDF & contour primitives matching r4/surfaces.py, panel.glsl, helmet.glsl

float jkl_stripe(float x, float s)
{
    float t = x / max(s, 1.0e-4);
    return exp(-(t * t));
}

float jkl_strip(float d, float w, float aa)
{
    return 1.0 - smoothstep(w, w + aa, abs(d));
}

float jkl_patch(float d, float s)
{
    return smoothstep(s, -s, d);
}

float jkl_seg_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 u = b - a;
    float q = clamp(dot(p - a, u) / max(dot(u, u), 1.0e-8), 0.0, 1.0);
    return length(p - a - u * q);
}

vec3 jkl_joint(vec2 p, vec2 a, vec2 b)
{
    vec2 u = b - a;
    vec2 x = p - a - u * clamp(dot(p - a, u) / max(dot(u, u), 1.0e-8), 0.0, 1.0);
    return vec3(x, length(x));
}

vec3 jkl_inner(vec3 a, vec3 b)
{
    return (a.z < b.z) ? a : b;
}

float jkl_box(vec2 at, vec2 center, vec2 half_sz, float r, float slope)
{
    vec2 u = at - center;
    vec2 q = vec2(abs(u.x + u.y * slope), abs(u.y - u.x * slope)) - half_sz + r;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Fold clearcoat and cloth grazing sheen into Halo PT-native single-lobe GGX (rough, f0, f90).
void jkl_fold_coat_and_fabric(float coat, float fabric, inout float rough, inout vec3 f0, inout vec3 f90)
{
    float c = clamp(coat, 0.0, 1.0);
    if (c > 0.001)
    {
        float coat_r = clamp(0.18 + 0.16 * (rough - 0.30), 0.11, 0.28);
        rough = mix(rough, min(rough, coat_r), c * 0.42);
        f0 = mix(f0, max(f0, vec3(0.044)), c * 0.48);
        f90 = mix(f90, vec3(0.96), c * 0.65);
    }
    if (fabric > 0.001)
    {
        // Soft cool slate grazing cloth response (portrait.comp::response fuzz term).
        f90 = mix(f90, vec3(0.36, 0.44, 0.56), fabric);
    }
}

// ---------- Live 3x3 Voronoi cellular reptilian scales (r4/surfaces.py::scales)
// Average cell spacing ~1.94 chart-px (20,340 seeds over 256 x 256*1.17).
// Computes dome = tanh(1.75 * (d2 - d1)), per-cell random in [-1, 1], and exact
// analytical dome gradient in chart-px units in a single 9-tap pass.
void jkl_voronoi_scales(vec2 at, float mottled, float cloud, vec2 fw_at,
                        out float dome, out float cell_rand, out vec2 grad_dome)
{
    float freq_x = 0.515;
    float freq_y = 0.515 * 1.17;
    float atten = 1.0 - smoothstep(0.65, 2.2, length(fw_at * vec2(freq_x, freq_y)));
    if (atten <= 1.0e-4)
    {
        dome = 0.62;
        cell_rand = 0.0;
        grad_dome = vec2(0.0);
        return;
    }

    vec2 q = vec2((at.x + 0.18 * mottled) * freq_x, (at.y + 0.197 * cloud) * freq_y);
    vec2 n_id = floor(q);
    vec2 f = fract(q);

    float d1 = 8.0;
    float d2 = 8.0;
    vec2 v1 = vec2(0.0);
    vec2 v2 = vec2(0.0);
    vec2 best_cell = n_id;

    for (int j = -1; j <= 1; j++)
    {
        for (int i = -1; i <= 1; i++)
        {
            vec2 g = vec2(float(i), float(j));
            vec2 cid = n_id + g;
            vec2 o = 0.12 + 0.76 * jkl_hash22(cid + vec2(17.3, 41.9));
            vec2 r = g + o - f;
            float dist = length(r);
            if (dist < d1)
            {
                d2 = d1;
                v2 = v1;
                d1 = dist;
                v1 = r;
                best_cell = cid;
            }
            else if (dist < d2)
            {
                d2 = dist;
                v2 = r;
            }
        }
    }

    // Scale F2-F1 back to nominal 256-chart pixel units (1 / 0.515 ~= 1.94).
    float edge_d = (d2 - d1) * 1.94;
    float th = tanh(1.75 * edge_d);
    dome = mix(0.62, th, atten);
    cell_rand = (jkl_hash21(best_cell + vec2(73.1, 19.7)) * 2.0 - 1.0) * atten;

    // Exact analytical gradient of edge_d wrt q: grad(d2 - d1) = (v1/d1 - v2/d2)
    vec2 g1 = v1 / max(d1, 1.0e-4);
    vec2 g2 = v2 / max(d2, 1.0e-4);
    vec2 grad_d_at = (g1 - g2) * 1.94 * vec2(freq_x, freq_y);
    float dth = 1.75 * (1.0 - th * th);
    grad_dome = grad_d_at * (dth * atten);
}

// Raised dark-outlined upper-arm & shoulder reptilian scutes (r4/surfaces.py::arm).
// Fast 3x3 wavy Voronoi-ellipse cluster masked to the shoulder/bicep UV band.
void jkl_shoulder_scutes(vec2 at, vec2 fw_at, out float pad, out float ring, out vec2 grad_scute)
{
    pad = 0.0;
    ring = 0.0;
    grad_scute = vec2(0.0);

    float band_mask = smoothstep(38.0, 50.0, at.x) * (1.0 - smoothstep(82.0, 96.0, at.x))
                    * smoothstep(2.0, 10.0, at.y) * (1.0 - smoothstep(178.0, 188.0, at.y));
    if (band_mask <= 0.001)
        return;

    vec2 freq = vec2(0.092, 0.088);
    float atten = 1.0 - smoothstep(0.35, 1.25, length(fw_at * freq));
    if (atten <= 1.0e-4)
        return;

    vec2 q = vec2(at.x + 0.13 * at.y, at.y) * freq;
    vec2 n_id = floor(q);
    vec2 f = fract(q);

    float best_d = 80.0;
    vec2 best_dir = vec2(0.0);
    for (int j = -1; j <= 1; j++)
    {
        for (int i = -1; i <= 1; i++)
        {
            vec2 g = vec2(float(i), float(j));
            vec2 cid = n_id + g;
            vec2 rnd = jkl_hash22(cid + vec2(53.7, 11.2));
            vec2 o = 0.18 + 0.64 * rnd;
            vec2 diff = (f - (g + o)) / freq; // chart-px offset from cell center
            float rad_u = 3.6 + 1.3 * rnd.x;
            float rad_v = 3.5 + 1.8 * rnd.y;
            vec2 e = vec2(diff.x / rad_u, diff.y / rad_v);
            float er = length(e);
            float th = atan(diff.y, diff.x);
            float wobble = 0.088 * sin(5.0 * th + cid.x * 3.1) + 0.055 * cos(3.0 * th - cid.y * 2.7);
            float d = (er - 1.0 - wobble) * rad_u;
            if (d < best_d)
            {
                best_d = d;
                best_dir = diff / max(length(diff), 0.1);
            }
        }
    }

    float w = band_mask * atten;
    pad = smoothstep(0.0, -2.0, best_d) * w;
    ring = jkl_stripe(best_d, 0.44) * w;
    // Outward bevel slope along scute rim
    float dpad = -smoothstep(-2.4, -0.2, best_d) * (1.0 - smoothstep(-0.2, 0.4, best_d)) * 0.5;
    float dring = -2.0 * best_d / (0.44 * 0.44) * ring;
    grad_scute = best_dir * (0.254 * dpad - 0.133 * dring) * w;
}

// ---------- Profile 1: Helmet panel seams & circular cheek fitting (r4/panel.glsl)
void jkl_helmet_panel_seams(vec2 at, out float seam, out float trim, out float insert_disk, out vec2 slope_at)
{
    vec3 edge = jkl_inner(jkl_joint(at, vec2(86.0, 16.0), vec2(130.0, 25.0)),
                          jkl_joint(at, vec2(130.0, 25.0), vec2(182.0, 39.0)));
    edge = jkl_inner(edge, jkl_joint(at, vec2(182.0, 39.0), vec2(208.0, 50.0)));
    edge = jkl_inner(edge, jkl_joint(at, vec2(208.0, 50.0), vec2(229.0, 77.0)));
    edge = jkl_inner(edge, jkl_joint(at, vec2(79.0, 76.0), vec2(118.0, 64.0)));
    edge = jkl_inner(edge, jkl_joint(at, vec2(79.0, 76.0), vec2(99.0, 93.0)));
    edge = jkl_inner(edge, jkl_joint(at, vec2(99.0, 93.0), vec2(143.0, 89.0)));
    edge = jkl_inner(edge, jkl_joint(at, vec2(143.0, 89.0), vec2(150.0, 108.0)));

    vec2 h = at - vec2(173.15, 62.15);
    float radius = length(h);
    vec2 radial = h / max(0.001, radius);
    edge = jkl_inner(edge, vec3(radial * (radius - 5.25), abs(radius - 5.25)));

    float d = edge.z;
    seam = 1.0 - smoothstep(0.12, 0.49, d);
    trim = exp(-pow((d - 0.87) / 0.36, 2.0));
    insert_disk = 1.0 - smoothstep(4.32, 5.16, radius);
    slope_at = -edge.xy * (0.32 * exp(-d * d * 0.66)) + 0.055 * radial * insert_disk;
}

// ---------- Profile 4 (Torso) chart height helper for crisp 2-tap analytical relief
float jkl_torso_chart_height(vec2 at, float cloud, float grain, float fine, vec2 fw_at)
{
    float x = at.x, y = at.y;
    float atten_weave = 1.0 - smoothstep(0.28, 0.72, length(fw_at) * 0.85);
    float twill = sin(4.84 * x + 1.1 * y + 0.34 * cloud) * cos(5.4 * y - 1.2 * x + 0.18 * grain) * atten_weave;
    float h = 0.08 * twill + 0.017 * fine;

    // Mirrored chest undersuit & folds
    if (x < 143.0 && y > 96.0 && !(x > 125.0 && y > 140.0 && y < 184.0))
    {
        float neck = y - 119.4 + 0.0157 * x * x;
        float collar = jkl_stripe(neck, 0.85);
        float pipes = jkl_stripe(neck - 2.85, 0.47);
        float r1 = min(jkl_seg_dist(at, vec2(25.0, 187.0), vec2(65.0, 188.0)),
                       jkl_seg_dist(at, vec2(65.0, 188.0), vec2(94.0, 180.0)));
        float r2 = min(jkl_seg_dist(at, vec2(29.0, 223.0), vec2(70.0, 222.0)),
                       jkl_seg_dist(at, vec2(70.0, 222.0), vec2(93.0, 216.0)));
        float r3 = jkl_seg_dist(at, vec2(30.0, 206.0), vec2(90.0, 199.0));
        float sh = min(jkl_seg_dist(at, vec2(26.0, 171.0), vec2(45.0, 155.0)),
                       jkl_seg_dist(at, vec2(45.0, 155.0), vec2(66.0, 126.0)));
        float fold = 0.48 * (jkl_stripe(r1 - 3.49, 2.37) + jkl_stripe(r2 - 3.49, 2.37) + jkl_stripe(r3 - 3.49, 2.37))
                   - 0.57 * (jkl_stripe(r1, 1.1) + jkl_stripe(r2, 1.1) + jkl_stripe(r3, 1.1))
                   + 0.42 * jkl_stripe(sh - 4.3, 4.2) - 0.26 * jkl_stripe(sh, 1.35)
                   + 0.65 * jkl_stripe(neck - 6.0, 3.2) - 0.56 * jkl_stripe(neck - 9.8, 1.21);
        float warp = sin(x * 5.3 + y * 1.2 + 0.29 * cloud) * atten_weave;
        float weft = cos(y * 4.9 - x * 1.41 + 0.48 * grain) * atten_weave;
        h = 0.072 * (0.55 * warp + 0.45 * weft) + 1.41 * fold - 0.37 * collar + 0.22 * pipes;

        // Compressed folds beside chest strap
        float fm = smoothstep(34.0, 43.0, x) * smoothstep(111.0, 87.0, x) * smoothstep(143.0, 178.0, y);
        if (fm > 0.001)
        {
            float vf = y + 0.0017 * (x - 69.0) * (x - 69.0) + 0.61 * cloud;
            float cf = (sin(0.456 * vf + 0.062 * x + 0.35 * sin(0.42 * y)) * 0.41 + sin(0.197 * vf + 0.9) * 0.22);
            h += fm * cf * 1.36;
        }
        // Buckle, keeper, harness belt
        float belt = min(jkl_seg_dist(at, vec2(45.0, 96.0), vec2(34.0, 127.0)),
                         jkl_seg_dist(at, vec2(34.0, 127.0), vec2(23.0, 164.0)));
        float keeper = jkl_box(at, vec2(31.0, 136.0), vec2(12.7, 3.6), 1.35, 0.33);
        float clasp = jkl_box(at, vec2(28.0, 162.0), vec2(13.8, 13.0), 2.0, 0.08);
        float recess = jkl_box(at, vec2(30.0, 168.0), vec2(6.7, 4.45), 1.3, 0.08);
        float bmask = jkl_patch(belt - 8.25, 0.33);
        h = mix(h, 0.45 - 0.16 * jkl_stripe(belt - 6.9, 0.4), bmask);
        float d_hw = min(clasp, keeper);
        float hw_m = jkl_patch(d_hw, 0.33);
        h = mix(h, 0.53 * jkl_patch(d_hw + 0.7, 0.33) - 0.41 * jkl_patch(recess, 0.33) + 0.08 * jkl_stripe(d_hw + 1.0, 0.42), hw_m);
        float pin_d = length(at - vec2(27.0, 168.0));
        h = mix(h, 0.40 + 0.30 * jkl_stripe(pin_d, 1.7), jkl_patch(pin_d - 2.2, 0.33));
        return h;
    }

    // Chest emblem (x > 219, y > 188)
    if (x > 219.0 && y > 188.0)
    {
        float d = length(at - vec2(250.92, 213.05));
        float r_e = min(min(jkl_seg_dist(at, vec2(222.0, 208.0), vec2(250.95, 201.3)),
                            jkl_seg_dist(at, vec2(222.0, 210.0), vec2(250.96, 223.48))),
                        min(jkl_seg_dist(at, vec2(222.0, 228.0), vec2(251.0, 230.1)),
                            jkl_seg_dist(at, vec2(228.0, 238.0), vec2(251.0, 240.8))));
        float slot = jkl_patch(jkl_box(at, vec2(251.0, 225.3), vec2(1.2, 4.4), 1.05, 0.0), 0.2);
        h = 0.22 * jkl_stripe(r_e - 0.93, 0.48) - 0.31 * jkl_stripe(r_e, 0.3)
          + 0.19 * jkl_stripe(d - 4.4, 0.44) - 0.37 * jkl_patch(d - 3.7, 0.33) - 0.26 * slot + 0.10 * jkl_stripe(d, 7.8);
        return h;
    }

    // Articulated waist plate (39 < x < 120, y < 112)
    if (x > 39.0 && x < 120.0 && y < 112.0)
    {
        float groove = min(
            min(jkl_seg_dist(at, vec2(53.0, 29.0), vec2(73.0, 48.0)),
                jkl_seg_dist(at, vec2(73.0, 48.0), vec2(74.0, 95.0))),
            min(jkl_seg_dist(at, vec2(88.0, 95.0), vec2(89.0, 48.0)),
                jkl_seg_dist(at, vec2(89.0, 48.0), vec2(108.0, 29.0))));
        groove = min(groove, jkl_seg_dist(at, vec2(74.0, 95.0), vec2(81.0, 102.0)));
        groove = min(groove, jkl_seg_dist(at, vec2(81.0, 102.0), vec2(88.0, 95.0)));
        float ridge = jkl_seg_dist(at, vec2(81.0, 36.0), vec2(81.0, 95.0));
        h = 0.19 * jkl_stripe(groove - 1.31, 0.42) - 0.42 * jkl_stripe(groove, 0.56) + 0.33 * jkl_stripe(ridge, 4.0);
        return h;
    }

    // Lower spine & back plate
    if (x > 144.0 && y < 112.0)
    {
        float u = abs(x - 199.0);
        float det = min(abs(u - 8.0 - 0.10 * (y - 53.0)), abs(y - 78.0 + 0.66 * u));
        h = 0.33 * jkl_stripe(u, 5.0) + 0.19 * jkl_stripe(det - 1.04, 0.39) - 0.63 * jkl_stripe(det, 0.51);
        return h;
    }
    if (x > 136.0 && y > 112.0 && x < 219.0 && y < 222.0)
    {
        float u = abs(x - 183.0);
        float ln = min(abs(u - 14.0 - 0.03 * (y - 157.0)),
                       min(abs(y - 127.0 - 0.18 * u), abs(y - 182.0 + 0.28 * u)));
        h = 0.34 * jkl_stripe(u, 9.0) - 0.39 * jkl_stripe(ln, 0.65);
        return h;
    }
    return h;
}

// Piecewise-linear hoof outsole curve (r4/surfaces.py::legs route).
float jkl_hoof_route_y(float x)
{
    if (x < 176.0) return mix(245.0, 244.0, clamp((x - 167.0) / 9.0, 0.0, 1.0));
    if (x < 187.0) return mix(244.0, 241.0, (x - 176.0) / 11.0);
    if (x < 196.0) return mix(241.0, 238.0, (x - 187.0) / 9.0);
    if (x < 205.0) return mix(238.0, 230.0, (x - 196.0) / 9.0);
    if (x < 217.0) return mix(230.0, 215.0, (x - 205.0) / 12.0);
    if (x < 219.0) return mix(215.0, 203.0, (x - 217.0) / 2.0);
    if (x < 225.0) return mix(203.0, 196.0, (x - 219.0) / 6.0);
    return mix(196.0, 190.0, clamp((x - 225.0) / 7.0, 0.0, 1.0));
}

// ---------- Profile 5 (Legs) chart height helper for crisp 2-tap analytical relief
float jkl_legs_chart_height(vec2 at, float cloud, float grain, vec2 fw_at)
{
    float x = at.x, y = at.y;
    float atten_weave = 1.0 - smoothstep(0.28, 0.72, length(fw_at) * 0.85);
    float twill = sin(5.1 * x - 0.83 * y + 0.17 * cloud) * cos(4.8 * y + 1.34 * x + 0.32 * grain) * atten_weave;

    // Ground heel pad (x > 218, y < 46)
    if (x > 218.0 && y < 46.0)
    {
        float r = length(vec2((x - 237.0) * 0.84, (y - 20.0) * 0.64));
        float tread = jkl_stripe(r - 9.0, 0.62) + jkl_stripe(r - 4.0, 0.70);
        return 0.21 * smoothstep(8.0, 15.0, r) - 0.37 * tread + 0.062 * grain;
    }

    // Hoof armor, flexible U-instep, and ochre scalloped outsole (x > 166, y > 180)
    if (x > 166.0 && y > 180.0)
    {
        float above = jkl_hoof_route_y(x) - y;
        float flex = min(
            min(jkl_seg_dist(at, vec2(172.0, 229.0), vec2(185.0, 209.0)),
                jkl_seg_dist(at, vec2(185.0, 209.0), vec2(199.0, 193.0))),
            jkl_seg_dist(at, vec2(199.0, 193.0), vec2(201.0, 182.0)));
        float top = min(jkl_seg_dist(at, vec2(176.0, 228.0), vec2(193.0, 206.0)),
                        jkl_seg_dist(at, vec2(193.0, 206.0), vec2(215.0, 181.0)));
        float studs = min(min(length(at - vec2(189.0, 236.0)), length(at - vec2(214.0, 214.0))),
                          min(length(at - vec2(207.0, 195.0)), length(at - vec2(191.0, 183.0))));
        float tongue = jkl_patch(flex - 4.1, 0.33);
        float h = 0.19 * tongue + 0.04 * grain;
        float shell_m = (1.0 - tongue) * smoothstep(173.0, 186.0, x) * step(-0.77, above);
        float lip = jkl_stripe(top - 1.43, 0.51) + jkl_stripe(studs - 1.7, 0.34) + jkl_stripe(flex - 5.14, 0.41);
        float gap = jkl_stripe(top, 0.67) + jkl_stripe(above, 0.72) + jkl_patch(studs - 1.36, 0.33) + jkl_stripe(flex - 4.1, 0.46);
        h = mix(h, 0.21 * lip - 0.36 * gap, shell_m);
        float sole_m = jkl_patch(above, 0.33);
        if (sole_m > 0.001)
        {
            float edge = jkl_stripe(above + 0.31, 0.89) + 0.46 * jkl_stripe(above + 2.35, 0.56);
            float sc = min(min(abs(length(at - vec2(200.0, 234.0)) - 6.0), abs(length(at - vec2(206.0, 227.0)) - 6.0)),
                           min(abs(length(at - vec2(213.0, 218.0)) - 5.0), abs(length(at - vec2(218.0, 209.0)) - 5.0)));
            float hs = 0.25 * jkl_stripe(above + 3.0, 2.0) - 0.41 * edge - 0.37 * jkl_stripe(sc, 0.54) + 0.039 * grain;
            h = mix(h, hs, sole_m);
        }
        return h;
    }

    // Front & side greaves
    bool greave = ((x < 121.0 && y > 122.0 && (x < 84.0 || y < 201.0)) || (x > 122.0 && x < 162.0 && y > 186.0));
    if (greave)
    {
        float ridge = min(jkl_seg_dist(at, vec2(43.0, 126.0), vec2(32.0, 187.0)),
                          jkl_seg_dist(at, vec2(32.0, 187.0), vec2(36.0, 221.0)));
        float inner_e = min(jkl_seg_dist(at, vec2(17.0, 177.0), vec2(27.0, 216.0)),
                            jkl_seg_dist(at, vec2(44.0, 228.0), vec2(58.0, 190.0)));
        float b_e = min(jkl_seg_dist(at, vec2(68.0, 132.0), vec2(110.0, 133.0)),
                        jkl_seg_dist(at, vec2(110.0, 133.0), vec2(116.0, 171.0)));
        float edge = min(inner_e, b_e);
        float pin = min(min(length(at - vec2(71.0, 168.0)), length(at - vec2(71.0, 177.0))),
                        min(length(at - vec2(110.0, 184.0)), length(at - vec2(114.0, 179.0))));
        pin = min(pin, min(length(at - vec2(138.0, 235.0)), min(length(at - vec2(145.0, 234.0)), length(at - vec2(153.0, 232.0)))));
        float cut = jkl_stripe(edge, 0.57) + jkl_patch(pin - 1.74, 0.33);
        float trim = jkl_stripe(edge - 1.0, 0.42) + jkl_stripe(pin - 2.2, 0.38);
        return 0.43 * jkl_stripe(ridge, 7.0) - 0.51 * cut + 0.12 * trim;
    }

    // Upper thigh vent
    float rim = jkl_box(at, vec2(159.0, 48.0), vec2(9.0, 35.0), 8.0, 0.0);
    if (rim < 2.0)
    {
        float vent = jkl_box(at, vec2(159.0, 48.0), vec2(4.0, 31.0), 3.6, 0.0);
        return mix(0.08 * twill, 0.24 * jkl_patch(rim + 1.0, 0.33) - 0.56 * jkl_patch(vent, 0.33), jkl_patch(rim, 0.33));
    }

    // Rear articulated knee shell
    float knee = jkl_box(at, vec2(202.0, 139.0), vec2(13.3, 19.0), 4.9, -0.27);
    if (knee < 2.0 && y < 160.0)
    {
        float bolts = min(length(at - vec2(197.0, 131.0)), length(at - vec2(202.0, 133.0)));
        float km = jkl_patch(knee, 0.33) * smoothstep(158.0, 140.0, y);
        return mix(0.08 * twill, 0.33 * jkl_patch(knee + 1.5, 0.33) - 0.40 * jkl_patch(bolts - 1.5, 0.33) + 0.19 * jkl_stripe(knee + 1.1, 0.43), km);
    }

    // Knit foundation folds
    float f1 = jkl_seg_dist(at, vec2(134.0, 34.0), vec2(184.0, 42.0));
    float f2 = jkl_seg_dist(at, vec2(141.0, 88.0), vec2(206.0, 85.0));
    float f3 = jkl_seg_dist(at, vec2(137.0, 117.0), vec2(173.0, 124.0));
    float f4 = jkl_seg_dist(at, vec2(156.0, 137.0), vec2(173.0, 210.0));
    float folds = 0.62 * (jkl_stripe(f1 - 3.61, 2.67) + jkl_stripe(f2 - 3.61, 2.67) + jkl_stripe(f3 - 3.61, 2.67) + jkl_stripe(f4 - 3.61, 2.67))
                - 0.59 * (jkl_stripe(f1, 1.12) + jkl_stripe(f2, 1.12) + jkl_stripe(f3, 1.12) + jkl_stripe(f4, 1.12));
    return 0.083 * twill + 0.041 * grain + 1.24 * folds;
}

// ---------- Carried Energy Shield evaluator (r4/shield.glsl + r4/motion/pulse.py)
//
// Evaluates Astra's R4 glowing translucent plasma shield membrane with counter-drifting
// clouds, radial wave streams, azimuthal filaments, dual-exponential rim emission,
// central projector aperture glow, and spectral cyan (Minor) or amber (Major) tinting.
//
// Inputs:
//   uv           : shield base-map UV
//   facing       : dot(V, N)
//   time_s       : elapsed game time in seconds (for animated plasma drift & pulse)
//   mask_rgba    : characters/jackal/bitmaps/shield mask (tag 2047)
//   offset_a     : characters/jackal/bitmaps/shield offset alpha (tag 2046)
//   edge_dist    : distance to shield outer boundary in [0, 1] (0 at rim; pass -1.0 to approximate analytically)
//   cloud_a      : shield noise sample 1 (uv + 0.43 + drift)
//   cloud_b      : shield noise sample 2 (vec2(-uv.y, uv.x) + (0.2, 0.55) - drift.yx)
//   cloud_fine   : shield noise sample 3 (uv * 3.4 + (0.11, -0.19) + 0.5 * drift)
//   tint_override: linear shield color tint (pass vec3(0.0) for stock Minor electric cyan-blue;
//                  pass warm amber/orange for Jackal Major shields)
// Outputs:
//   out_emission      : linear HDR plasma radiance
//   out_transmittance : scalar transmission factor in [0.12, 0.84]
//   out_tint          : spectral transmission color multiplier
void jackal_shield_eval(
    vec2 uv, float facing, float time_s,
    vec4 mask_rgba, float offset_a, float edge_dist,
    float cloud_a, float cloud_b, float cloud_fine,
    vec3 tint_override,
    out vec3 out_emission, out float out_transmittance, out vec3 out_tint)
{
    vec2 q = fract(uv) - 0.5;
    float cycle = fract(time_s * 0.25);

    float energy = sqrt(max(0.0, dot(mask_rgba.rgb, vec3(0.31, 0.55, 0.14))));
    float r = length(q * vec2(1.11, 0.89));
    float aperture = exp(-pow(abs(r - 0.067) / 0.013, 2.0));
    float radial = sin(135.0 * r - 25.132741 * cycle + offset_a * 3.8 + 1.7 * cloud_b);
    float stream = (0.50 + 0.50 * radial) * smoothstep(0.28, 0.93, offset_a);
    float wave = 0.68 * cloud_a + 0.32 * cloud_fine;
    float ang = atan(q.y, q.x);
    float filament = pow(0.5 + 0.5 * cos(150.0 * ang + 12.56637 * cycle + 15.0 * wave), 4.0);

    // Analytical boundary distance fallback when precomputed EDT red channel is absent.
    float edge = (edge_dist >= 0.0) ? edge_dist : clamp(1.0 - mask_rgba.a, 0.0, 1.0);
    float outer = 1.35 * exp(-edge * 32.0) + 0.75 * exp(-edge * 6.0)
                + 0.11 * pow(smoothstep(0.61, 0.85, mask_rgba.a), 2.0) * smoothstep(0.215, 0.36, length(q));
    float rim = outer * (0.66 + 0.48 * wave + 0.22 * filament);
    float grazing = pow(1.0 - clamp(abs(facing), 0.0, 1.0), 3.0);

    // Stock Minor cyan-blue plasma palette vs Major amber/orange adaptation.
    vec3 core_lo = vec3(0.008, 0.128, 0.96);
    vec3 core_hi = vec3(0.045, 0.78, 1.48);
    vec3 rim_col = vec3(0.19, 1.14, 2.50);
    vec3 mask_tint = vec3(0.085, 0.23, 0.35);
    vec3 spec_tint = vec3(0.84, 0.96, 1.0);

    float ov_max = max(tint_override.r, max(tint_override.g, tint_override.b));
    if (ov_max > 0.01)
    {
        vec3 hue = tint_override / ov_max;
        float warm = clamp((hue.r - hue.b) * 1.4, 0.0, 1.0);
        core_lo = mix(core_lo, vec3(0.92, 0.26, 0.012), warm);
        core_hi = mix(core_hi, vec3(1.52, 0.68, 0.065), warm);
        rim_col = mix(rim_col, vec3(2.45, 1.08, 0.22), warm);
        mask_tint = mix(mask_tint, vec3(0.35, 0.19, 0.06), warm);
        spec_tint = mix(spec_tint, vec3(1.0, 0.92, 0.80), warm);
    }

    vec3 e = mix(core_lo, core_hi, clamp(0.34 + 0.44 * wave + 0.15 * offset_a, 0.0, 1.0));
    float pulse = 1.0 + 0.115 * sin(12.56637 * cycle);
    vec3 L = (e * (0.035 + 0.105 * energy + 0.043 * cloud_a + 0.093 * stream + 0.16 * offset_a * cloud_b + 0.068 * grazing)
           + rim_col * (rim * 1.12 + aperture * 0.73)
           + mask_rgba.rgb * mask_tint) * pulse;

    out_emission = max(L, vec3(0.0));
    out_transmittance = clamp(0.75 - 0.105 * offset_a - 0.31 * rim - 0.18 * grazing - 0.32 * aperture, 0.12, 0.84);
    out_tint = spec_tint;
}

// ---------- Main unified Jackal R4 PBR entry point
//
// Works identically in raster (material_draw.frag), primary RT (pt_eval_surface.glsl),
// and secondary RT bounces (lt2_pt_wf_shade_model.comp / lt2_pt_ser_model.rchit).
void jackal_pbr_eval(
    int part_profile,
    int quality,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_srgb, vec3 mp_mask, vec3 in_emission,
    vec3 face_n, vec3 base_n, vec3 grad_u, vec3 grad_v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 fn = (dot(face_n, face_n) > 1.0e-8) ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = (dot(base_n, base_n) > 1.0e-8) ? normalize(base_n) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;

    vec2 at = fract(uv) * 256.0;
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);
    vec2 fw_at = fw_uv * 256.0;
    float x = at.x;
    float y = at.y;

    vec3 base_lin = jkl_srgb_to_lin(base_srgb);
    float base_val = dot(clamp(base_srgb, 0.0, 1.0), vec3(0.27, 0.58, 0.15));

    // Default fallback values
    vec3 albedo = base_lin;
    vec3 em = max(in_emission, vec3(0.0));
    float rough = clamp(0.60 - 0.31 * mp_mask.r, 0.12, 0.94);
    vec3 f0 = vec3(0.024 + 0.056 * mp_mask.r);
    vec3 f90 = vec3(0.75);
    float coat = 0.0;
    float fabric = 0.0;

    if (quality <= 0)
    {
        out_diffuse = max(albedo, vec3(0.0));
        out_emission = em;
        out_normal = n;
        out_roughness = rough;
        out_f0 = clamp(f0, 0.0, 1.0);
        out_f90 = clamp(f90, 0.0, 1.0);
        return;
    }

    // Shared pose-invariant Nyquist-filtered UV noise octaves (replaces baked
    // surfaces.py cloud/mottled/grain/fine + portrait.comp world-space noise).
    float cloud   = jkl_vnoise(at * 0.085 + vec2(3.1, 7.4), fw_at * 0.085) * 2.0;
    float mottled = jkl_vnoise(at * 0.24  + vec2(11.7, 2.3), fw_at * 0.24) * 2.0;
    float grain   = jkl_vnoise(at * 0.75  + vec2(5.9, 19.1), fw_at * 0.75) * 2.0;
    float fine    = jkl_vnoise(at * 2.40  + vec2(23.4, 8.2), fw_at * 2.40) * 2.0;
    float pore    = jkl_vnoise(at * 4.20  + vec2(41.2, 13.7), fw_at * 4.20);

    vec2 slope_at = vec2(0.0); // Tangent-space height gradient in chart-px units
    float bump_gain = 1.0;     // World-space slope gain multiplier

    // =========================================================================
    // PROFILE 0: TEETH & QUILLS / SPIKES (jackal teeth and spikes)
    // =========================================================================
    if (part_profile == JACKAL_PART_TEETH)
    {
        if (x < 49.0 && y < 129.0)
        {
            // Enamel teeth strips (surfaces.py::head lines 73-83, finish.glsl id==0)
            float ridges = cos(1.86 * y + 0.45 * grain) * (1.0 - smoothstep(0.35, 1.1, fw_at.y * 0.6));
            float tip_grad = clamp(base_val * 1.35, 0.45, 1.08);
            vec3 ivory_srgb = vec3(0.72, 0.65, 0.415) * (0.55 + 0.45 * tip_grad + 0.02 * fine + 0.03 * ridges + 0.05 * cloud);
            albedo = jkl_srgb_to_lin(ivory_srgb);
            f0 = vec3(0.045);
            rough = 0.36 + 0.035 * grain;
            coat = 0.29;
            slope_at = vec2(0.0, -0.05 * sin(1.86 * y + 0.45 * grain));
            bump_gain = 0.0020;
        }
        else
        {
            // Head crest & forearm keratin quills/spikes
            float fiber = jkl_vnoise(at * vec2(0.35, 2.8), fw_at * vec2(0.35, 2.8));
            albedo = base_lin * (1.0 + 0.14 * fiber + 0.06 * grain);
            f0 = vec3(0.042);
            f90 = vec3(0.62);
            rough = 0.42 + 0.06 * fiber;
            coat = 0.10;
        }
    }
    // =========================================================================
    // PROFILE 1: HEAD — ARMORED HELMET & SCALY SNOUT/NECK (jackal head)
    // =========================================================================
    else if (part_profile == JACKAL_PART_HEAD)
    {
        bool is_helmet = (x > 50.0 && y < 113.0 && (y < 91.0 || x < 166.0));
        bool is_skin = (y > 130.0 && x < 211.0);

        if (is_helmet)
        {
            // Exact port of r4/helmet.glsl + r4/panel.glsl + r4/surfaces.py::head
            float brow = (x < 86.0)  ? mix(23.1, 16.5, (x - 57.5) / 28.5) :
                         (x < 155.0) ? mix(16.5, 29.2, (x - 86.0) / 69.0) :
                         (x < 208.0) ? mix(29.2, 50.1, (x - 155.0) / 53.0) :
                                       mix(50.1, 71.0, clamp((x - 208.0) / 18.0, 0.0, 1.0));
            float dy_brow = y - brow;
            vec2 q = at - vec2(173.15, 62.15);
            float radius = length(q);
            float cheek = smoothstep(1.0, 5.0, dy_brow);
            float join = jkl_strip(dy_brow, 0.39, 1.1);
            float temple = jkl_strip(length((at - vec2(149.0, 57.0)) * vec2(0.69, 1.0)) - 21.0, 0.87, 2.5);
            float eye_well = 1.0 - smoothstep(15.0, 21.8, length((at - vec2(137.0, 55.0)) * vec2(0.704, 1.0)));
            float notch_y = (x < 106.0) ? (68.0 + 0.2 * (x - 89.0)) :
                            (x < 121.0) ? (71.0 + 0.93 * (x - 106.0)) : 84.0;
            float notch = (1.0 - smoothstep(0.91, 2.25, abs(y - notch_y)))
                        * smoothstep(86.0, 99.0, x) * (1.0 - smoothstep(143.0, 152.0, x));
            float edge = max(join, max(eye_well, notch));

            float large = cloud * 0.5;
            float mid = mottled * 0.5;
            float flake = grain * 0.5;
            float fine_h = fine * 0.5;
            float rub = large + 0.59 * mid + 0.53 * flake + 0.36 * fine_h;
            float stain = smoothstep(-0.41, 0.49, rub + 0.10 * cheek);
            float pits = smoothstep(0.30, 0.56, mid * 0.42 + flake + 0.51 * fine_h);
            float bright = smoothstep(0.24, 0.48, -rub + 0.19 * temple + 0.13 * join);

            vec3 chalk = mix(vec3(0.227, 0.218, 0.203), vec3(0.117, 0.096, 0.086), stain);
            vec3 cheek_m = mix(vec3(0.168, 0.149, 0.133), vec3(0.070, 0.055, 0.047), stain);
            vec3 metal = mix(chalk, cheek_m, cheek);
            metal *= 1.0 + 0.14 * fine_h + 0.09 * flake - 0.34 * pits;
            metal += bright * vec3(0.036, 0.031, 0.027);
            float shading = clamp(dot(base_srgb, vec3(0.3, 0.5, 0.2)) * 2.33, 0.43, 1.09);
            albedo = metal * shading * (1.0 - 0.39 * edge);
            f0 = (mix(vec3(0.073, 0.069, 0.064), vec3(0.035, 0.031, 0.028), stain) + 0.042 * bright) * (1.0 - 0.39 * edge);
            f0 *= vec3(0.956, 0.996, 1.08); // cool metallic finish (finish.glsl:42)
            rough = 0.496 + 0.114 * stain + 0.063 * pits - 0.15 * bright + 0.018 * fine_h;
            coat = 0.075 * (1.0 - stain);

            // Brow & mandible engraved seams (panel.glsl)
            if (quality >= 2)
            {
                float seam, trim, insert_disk;
                vec2 p_slp;
                jkl_helmet_panel_seams(at, seam, trim, insert_disk, p_slp);
                albedo *= 1.0 - 0.48 * seam + 0.14 * trim;
                f0 *= 1.0 - 0.45 * seam + 0.24 * trim;
                rough += 0.11 * seam - 0.06 * trim;
                slope_at += p_slp + vec2(fine_h + 0.42 * mid, flake + 0.37 * large) * 0.28;
                bump_gain = 0.0022;
            }

            // Circular cheek fitting / bolt at (173.15, 62.15)
            float disk = 1.0 - smoothstep(4.35, 4.93, radius);
            float rim = jkl_strip(radius - 5.25, 0.51, 0.66);
            albedo = mix(albedo, vec3(0.082, 0.047, 0.032) * (1.0 + 0.38 * mid + 0.29 * fine_h), disk);
            albedo += rim * vec3(0.114, 0.095, 0.066);
            f0 = mix(f0, vec3(0.107, 0.074, 0.052), disk) + 0.071 * rim;
            rough = mix(rough, 0.392 + 0.053 * mid, disk);
            f90 = vec3(0.84);
        }
        else if (is_skin)
        {
            // Exact port of r4/surfaces.py::head (snout/neck/jaw scales) + r4/hide.glsl
            float cheek_d = length(at - vec2(64.0, 214.0));
            float brown = jkl_patch(cheek_d - 13.0 + 0.38 * cloud, 4.0);
            float light_c = jkl_stripe(cheek_d, 8.4);
            float edge_c = jkl_stripe(cheek_d - 13.0, 1.6);
            float lip = min(jkl_seg_dist(at, vec2(91.0, 205.0), vec2(126.0, 209.0)),
                            jkl_seg_dist(at, vec2(126.0, 209.0), vec2(152.0, 213.0)));
            float top_sn = min(jkl_seg_dist(at, vec2(101.0, 188.0), vec2(134.0, 179.0)),
                               jkl_seg_dist(at, vec2(134.0, 179.0), vec2(151.0, 174.0)));
            float fold = min(jkl_seg_dist(at, vec2(30.0, 222.0), vec2(65.0, 231.0)),
                             jkl_seg_dist(at, vec2(65.0, 231.0), vec2(100.0, 224.0)));
            float neck_m = smoothstep(112.0, 65.0, x);
            float creases = jkl_stripe(fold - 0.34 * cloud, 1.0)
                          + 0.74 * jkl_stripe(fold - 6.4 - 0.52 * mottled, 1.25)
                          + 0.37 * jkl_stripe(fold - 10.4 - 0.25 * cloud, 1.3);
            float jaw = jkl_patch(jkl_box(at, vec2(141.0, 198.0), vec2(49.0, 10.0), 9.0, 0.08), 4.0);
            float spots = jkl_patch(min(length(at - vec2(124.0, 169.0)), length(at - vec2(111.0, 172.0))) - 2.31, 0.91);

            vec3 pig = vec3(0.688, 0.528, 0.269)
                     * (0.91 + 0.058 * cloud + 0.039 * mottled - 0.34 * neck_m * smoothstep(228.0, 254.0, y)
                        + 0.18 * jkl_stripe(lip, 3.0) - 0.27 * edge_c - 0.28 * neck_m * creases);
            pig = mix(pig, vec3(0.51, 0.303, 0.169) * (0.79 + 0.63 * light_c + 0.067 * grain), brown);
            pig = mix(pig, vec3(0.187, 0.085, 0.076) * (0.74 + 0.28 * mottled), jaw);
            pig *= 1.0 - 0.83 * spots;
            pig *= 1.0 - 0.48 * jkl_stripe(top_sn, 1.1);

            // Back-of-neck crest ringed markings
            float crest_path = min(jkl_seg_dist(at, vec2(14.0, 193.0), vec2(47.0, 155.0)),
                                   jkl_seg_dist(at, vec2(47.0, 155.0), vec2(91.0, 158.0)));
            float crest_ring = jkl_stripe(abs(fract(crest_path * 0.14) - 0.5) * 7.0 - 2.5 - 0.32 * mottled, 0.53)
                             * (1.0 - smoothstep(4.0, 12.0, crest_path));
            pig *= 1.0 - 0.42 * crest_ring;

            // Cellular reptilian scales + hide.glsl oil/pore/blemish
            float dome, cell_r;
            vec2 grad_dome;
            jkl_voronoi_scales(at, mottled, cloud, fw_at, dome, cell_r, grad_dome);
            float scale_shade = 0.869 + 0.16 * dome + 0.036 * cell_r + 0.017 * fine + 0.021 * grain + 0.016 * mottled;
            vec3 skin_srgb = clamp(pig * scale_shade, 0.0, 1.0);

            float oil = mottled * 0.5 + 0.18 * grain;
            float blemish = smoothstep(0.28, 0.57, oil + 0.45 * pore + 0.29 * fine);
            float neck_smooth = smoothstep(211.0, 237.0, y);

            albedo = jkl_srgb_to_lin(skin_srgb) * vec3(0.915, 0.901, 0.849) * (1.0 + 0.11 * oil + 0.078 * pore - 0.196 * blemish);
            float base_r = 0.584 - 0.238 * dome + 0.017 * grain + 0.034 * cell_r;
            rough = clamp(base_r + 0.061 * oil + 0.078 * blemish - 0.026 * neck_smooth, 0.29, 0.68);
            f0 = vec3(0.034 + 0.011 * oil);
            coat = 0.47 * (0.029 + 0.076 * dome);
            f90 = vec3(0.72);

            if (quality >= 2)
            {
                vec2 crease_dir = vec2(0.0, -0.23 * neck_m * (jkl_stripe(fold - 0.6, 1.0) - jkl_stripe(fold + 0.6, 1.0)));
                slope_at = 0.42 * grad_dome + crease_dir + vec2(pore, jkl_vnoise(at * 3.8 + vec2(9.1, 4.3), fw_at * 3.8)) * 0.18;
                bump_gain = 0.0026;
            }
        }
        else
        {
            // Remaining head collar/trim fallback
            albedo = base_lin * (1.0 + 0.063 * fine);
            f0 = vec3(0.042);
            rough = 0.50 + 0.03 * grain;
            coat = 0.08;
        }
    }
    // =========================================================================
    // PROFILE 2: EYES — SPHERICAL GLOSSY CRIMSON-AMBER IRIS (jackal eyes)
    // =========================================================================
    else if (part_profile == JACKAL_PART_EYES)
    {
        // Pose-invariant UV mapping of r4/finish.glsl lines 44-56
        // Pupil apex sits at UV256 = (197.0, 149.7) on both mirrored eyeballs.
        vec2 eq = (at - vec2(197.0, 149.7)) / vec2(27.5, 29.0);
        float cosine = clamp(sqrt(max(0.0, 1.0 - min(dot(eq, eq) * 0.82, 0.99))), 0.0, 1.0);
        float ang = atan(eq.y, eq.x);
        float wisp = sin(ang * 96.0 + 2.6 * mottled) * (1.0 - smoothstep(0.18, 0.65, length(fw_at) * 0.12));
        float radial = smoothstep(0.52, 0.96, cosine);
        float limbus = exp(-pow((cosine - 0.651) / 0.026, 2.0));

        albedo = mix(vec3(0.082, 0.006, 0.0024), vec3(0.29, 0.022, 0.003), radial);
        albedo *= 1.0 - 0.43 * limbus + 0.075 * wisp + 0.062 * fine;
        f0 = vec3(0.042);
        f90 = vec3(0.96);
        rough = 0.194;
        coat = 0.63; // Wet glossy cornea clearcoat -> effective r ~ 0.135
    }
    // =========================================================================
    // PROFILE 3: ARMS — SCALES, SCUTES, HANDS/NAILS, CUFFS & PROJECTOR
    // =========================================================================
    else if (part_profile == JACKAL_PART_ARMS)
    {
        bool upper_skin = (x < 144.0 && y < 190.0);
        bool hand_skin = (x > 145.0 && y > 172.0);
        bool leather_cuff = (x < 139.0 && y > 190.0);
        bool rail_cuff = (x > 180.0 && y > 98.0 && y < 171.0);
        vec2 q_proj = at - vec2(192.7, 46.9);
        float r_proj = length(q_proj);

        if (r_proj < 42.0)
        {
            // Shield projector emitter hardware (r4/finish.glsl lines 58-74)
            float ring = exp(-pow((r_proj - 35.8) / 1.56, 2.0));
            float lens = 1.0 - smoothstep(13.0, 15.0, r_proj);
            float cut = 1.0 - smoothstep(0.28, 1.08, min(abs(r_proj - 16.0), abs(r_proj - 33.5)));
            float slots = pow(0.5 + 0.5 * cos(16.0 * atan(q_proj.y, q_proj.x)), 9.0)
                        * smoothstep(19.0, 26.0, r_proj) * (1.0 - smoothstep(30.0, 32.0, r_proj));

            albedo = base_lin * (1.0 - 0.64 * cut - 0.39 * slots) * (1.0 + 0.06 * fine);
            f0 = mix(vec3(0.095, 0.090, 0.088), vec3(0.055), lens);
            f90 = mix(vec3(0.82), vec3(0.96), lens);
            rough = mix(0.31, 0.154, lens) + 0.12 * slots + 0.035 * mottled;
            coat = 0.86 * lens;
            em = vec3(1.6, 0.076, 0.019) * (0.70 * ring + 0.39 * mp_mask.g + 0.85 * lens);

            if (quality >= 2)
            {
                vec2 rad = q_proj / max(r_proj, 0.1);
                slope_at = rad * (0.23 * lens + 0.19 * ring * (r_proj - 35.8)) * 1.4;
                bump_gain = 0.0028;
            }
        }
        else if (upper_skin || hand_skin)
        {
            // Scaly arms, outlined shoulder scutes, hands & glossy keratin nails
            float dome, cell_r;
            vec2 grad_dome;
            jkl_voronoi_scales(at, mottled, cloud, fw_at, dome, cell_r, grad_dome);

            vec3 pig;
            if (upper_skin)
            {
                float shoulder = 1.0 - smoothstep(22.0, 58.0, abs(x - 71.0 + 0.11 * y));
                float elbow = jkl_stripe(y - 111.0 + 0.14 * (x - 57.0), 13.0);
                pig = mix(vec3(0.43, 0.307, 0.201), vec3(0.783, 0.662, 0.447), shoulder);
                pig *= 1.0 + 0.033 * cloud + 0.03 * mottled - 0.064 * elbow + 0.059 * jkl_stripe(y - 53.0, 38.0);
            }
            else
            {
                pig = vec3(0.61, 0.432, 0.22) * (1.0 + 0.068 * cloud + 0.051 * mottled - 0.33 * jkl_stripe(y - 196.0, 11.0));
            }

            float scale_shade = 0.869 + 0.16 * dome + 0.036 * cell_r + 0.017 * fine + 0.021 * grain + 0.016 * mottled;
            vec3 skin_srgb = clamp(pig * scale_shade, 0.0, 1.0);
            float base_r = 0.584 - 0.238 * dome + 0.017 * grain + 0.034 * cell_r;
            float base_coat = 0.029 + 0.076 * dome;
            vec2 extra_slp = vec2(0.0);

            // Outlined shoulder & upper-arm scutes
            if (upper_skin)
            {
                float sc_pad, sc_ring;
                vec2 sc_grad;
                jkl_shoulder_scutes(at, fw_at, sc_pad, sc_ring, sc_grad);
                skin_srgb *= 1.0 + 0.065 * sc_pad - 0.405 * sc_ring;
                base_r += sc_ring * 0.112 - 0.052 * sc_pad;
                extra_slp += sc_grad * 1.4;
            }

            float oil = mottled * 0.5 + 0.18 * grain;
            float blemish = smoothstep(0.28, 0.57, oil + 0.45 * pore + 0.29 * fine);
            albedo = jkl_srgb_to_lin(skin_srgb) * vec3(0.915, 0.901, 0.849) * (1.0 + 0.11 * oil + 0.078 * pore - 0.196 * blemish);
            rough = clamp(base_r + 0.061 * oil + 0.078 * blemish, 0.29, 0.68);
            f0 = vec3(0.034 + 0.011 * oil);
            coat = 0.47 * base_coat;
            f90 = vec3(0.72);
            slope_at = 0.42 * grad_dome + extra_slp + vec2(pore, jkl_vnoise(at * 3.8 + vec2(3.7, 8.9), fw_at * 3.8)) * 0.16;
            bump_gain = 0.0025;

            // Fingernails / claws on hand chart (surfaces.py::forearms line 274)
            if (hand_skin)
            {
                float n_d = min(
                    min(length(at - vec2(151.0, 204.0)) - 5.0, length(at - vec2(190.5, 208.0)) - 4.8),
                    min(length(at - vec2(175.5, 249.0)) - 6.1, length(at - vec2(202.0, 207.0)) - 3.9));
                n_d = min(n_d, min(length(at - vec2(242.5, 207.0)) - 4.8, length(at - vec2(219.5, 249.0)) - 6.0));
                float nail_m = jkl_patch(n_d, 0.35);
                if (nail_m > 0.001)
                {
                    vec3 nail_lin = jkl_srgb_to_lin(vec3(0.76, 0.704, 0.54) * (1.0 + 0.06 * grain + 0.04 * cloud));
                    albedo = mix(albedo, nail_lin, nail_m);
                    f0 = mix(f0, vec3(0.046), nail_m);
                    rough = mix(rough, 0.29, nail_m);
                    coat = mix(coat, 0.29, nail_m);
                    slope_at *= (1.0 - nail_m);
                }
            }
            em = vec3(0.0);
        }
        else if (leather_cuff)
        {
            // Forearm leather carrier, stitched border, and brushed metallic keeper
            float edge = min(min(abs(y - 199.0), abs(y - 237.0)), min(abs(x - 12.0), abs(x - 29.0)));
            float pip = jkl_stripe(edge, 0.44);
            float stitch = pip * smoothstep(0.24, 0.44, sin((y + x) * 1.75)) * (1.0 - smoothstep(0.3, 0.9, length(fw_at) * 0.4));
            vec3 lth_srgb = vec3(0.174, 0.136, 0.129) * (1.0 + 0.10 * grain + 0.073 * cloud - 0.30 * pip + 0.76 * stitch);
            float patina = cloud * 0.5 + 0.24 * mottled;
            float dirt = smoothstep(-0.36, 0.48, patina + 0.25 * grain + 0.30 * pore);
            float scuff = smoothstep(0.17, 0.50, -patina + 0.30 * grain + 0.51 * pore);

            albedo = jkl_srgb_to_lin(lth_srgb) * vec3(0.83, 0.73, 0.69) + vec3(0.034, 0.020, 0.011) * scuff;
            f0 = vec3(0.045, 0.041, 0.038);
            rough = 0.52 + 0.17 * dirt - 0.18 * scuff;
            coat = 0.084;

            // Brushed metallic wrist keeper buckle
            float band = jkl_box(at, vec2(91.5, 216.0), vec2(20.0, 14.0), 4.75, 0.0);
            float bm = jkl_patch(band, 0.33);
            if (bm > 0.001)
            {
                float slot = jkl_box(at, vec2(91.5, 209.9), vec2(16.0, 5.5), 4.0, 0.0);
                float trim = jkl_stripe(band + 1.2, 0.67) + jkl_stripe(slot - 1.2, 0.60);
                float grv = 0.91 * jkl_patch(slot, 0.33);
                vec3 mcol = vec3(0.405, 0.412, 0.441) * (1.0 + 0.04 * mottled + 0.14 * trim - 0.59 * grv);
                albedo = mix(albedo, jkl_srgb_to_lin(mcol) * (1.0 - 0.20 * dirt) + 0.04 * scuff, bm);
                f0 = mix(f0, vec3(0.115, 0.110, 0.106) * (1.0 - 0.4 * grv), bm);
                rough = mix(rough, 0.36 + 0.10 * dirt - 0.10 * scuff + 0.06 * grv, bm);
                coat = mix(coat, 0.20, bm);
            }
            em = vec3(1.95, 0.14, 0.035) * pow(mp_mask.g, 1.8);
        }
        else if (rail_cuff)
        {
            // Opposite gauntlet cuff with two stepped metallic rails
            float rails = min(jkl_box(at, vec2(201.0, 123.8), vec2(21.0, 4.0), 0.86, -0.055),
                              jkl_box(at, vec2(201.0, 146.0), vec2(21.0, 3.7), 0.90, -0.113));
            float edge = min(abs(y - 106.0), abs(y - 158.0));
            float trim = jkl_stripe(rails + 0.94, 0.41);
            float grv = jkl_stripe(rails - 0.67, 0.64) + jkl_stripe(edge, 0.49);
            float patina = cloud * 0.5 + 0.24 * mottled;
            float dirt = smoothstep(-0.36, 0.48, patina + 0.25 * grain + 0.30 * pore);
            float scuff = smoothstep(0.17, 0.50, -patina + 0.30 * grain + 0.51 * pore);
            vec3 mcol = vec3(0.264, 0.224, 0.208) * (1.0 + 0.04 * mottled + 0.14 * trim - 0.59 * grv);
            albedo = jkl_srgb_to_lin(mcol) * mix(vec3(1.04, 0.99, 0.95), vec3(0.59, 0.435, 0.36), 0.65 * dirt)
                   + scuff * vec3(0.045, 0.040, 0.034);
            f0 = mix(vec3(0.105, 0.096, 0.091), vec3(0.035, 0.027, 0.022), 0.65 * dirt) + 0.05 * scuff;
            rough = 0.41 + 0.14 * dirt - 0.14 * scuff + 0.05 * grv;
            coat = 0.06;
            em = vec3(1.95, 0.14, 0.035) * pow(mp_mask.g, 1.8);
        }
        else
        {
            // Remaining projector housing around the emitter
            albedo = base_lin * (1.0 + 0.08 * fine);
            f0 = vec3(0.068, 0.070, 0.075);
            rough = 0.40 + 0.035 * mottled;
            coat = 0.10;
            em = vec3(1.95, 0.14, 0.035) * pow(mp_mask.g, 1.8);
        }
    }
    // =========================================================================
    // PROFILE 4: TORSO — SUIT, HARNESS, CHEST EMBLEM, WAIST & BACK ARMOR
    // =========================================================================
    else if (part_profile == JACKAL_PART_TORSO)
    {
        float patina = cloud * 0.5 + 0.24 * mottled;
        float dirt = smoothstep(-0.36, 0.48, patina + 0.25 * grain + 0.30 * pore);
        float scuff = smoothstep(0.17, 0.50, -patina + 0.30 * grain + 0.51 * pore);
        float pits = smoothstep(0.25, 0.50, grain * 0.5 + 0.68 * pore);
        float atten_weave = 1.0 - smoothstep(0.28, 0.72, length(fw_at) * 0.85);
        float lint = jkl_vnoise(at * 2.04 + vec2(7.3, 15.2), fw_at * 2.04);

        // Start with dark blue-slate twill undersuit foundation
        float twill = sin(4.84 * x + 1.1 * y + 0.34 * cloud) * cos(5.4 * y - 1.2 * x + 0.18 * mottled) * atten_weave;
        vec3 suit_srgb = vec3(0.146, 0.169, 0.206) * (1.0 + 0.114 * twill + 0.034 * cloud + 0.052 * grain);
        albedo = jkl_srgb_to_lin(suit_srgb) * (1.0 + 0.195 * lint);
        f0 = vec3(0.017, 0.019, 0.023);
        rough = clamp(0.777 + 0.034 * grain + 0.052 * lint, 0.69, 0.93);
        fabric = 1.0;

        bool is_chest_cloth = (x < 143.0 && y > 96.0 && !(x > 125.0 && y > 140.0 && y < 184.0));
        bool is_badge = (x > 219.0 && y > 188.0);
        bool is_waist = (x > 39.0 && x < 120.0 && y < 112.0);
        bool is_spine = (x > 144.0 && y < 112.0);
        bool is_back  = (x > 136.0 && y > 112.0 && x < 219.0 && y < 222.0 && y < (214.0 - 0.011 * (x - 182.0) * (x - 182.0)));

        if (is_chest_cloth)
        {
            float neck = y - 119.4 + 0.0157 * x * x;
            float collar = jkl_stripe(neck, 0.85);
            float pipes = jkl_stripe(neck - 2.85, 0.47);
            float r1 = min(jkl_seg_dist(at, vec2(25.0, 187.0), vec2(65.0, 188.0)),
                           jkl_seg_dist(at, vec2(65.0, 188.0), vec2(94.0, 180.0)));
            float r2 = min(jkl_seg_dist(at, vec2(29.0, 223.0), vec2(70.0, 222.0)),
                           jkl_seg_dist(at, vec2(70.0, 222.0), vec2(93.0, 216.0)));
            float r3 = jkl_seg_dist(at, vec2(30.0, 206.0), vec2(90.0, 199.0));
            float sh = min(jkl_seg_dist(at, vec2(26.0, 171.0), vec2(45.0, 155.0)),
                           jkl_seg_dist(at, vec2(45.0, 155.0), vec2(66.0, 126.0)));
            float fold = 0.48 * (jkl_stripe(r1 - 3.49, 2.37) + jkl_stripe(r2 - 3.49, 2.37) + jkl_stripe(r3 - 3.49, 2.37))
                       - 0.57 * (jkl_stripe(r1, 1.1) + jkl_stripe(r2, 1.1) + jkl_stripe(r3, 1.1))
                       + 0.42 * jkl_stripe(sh - 4.3, 4.2) - 0.26 * jkl_stripe(sh, 1.35)
                       + 0.65 * jkl_stripe(neck - 6.0, 3.2) - 0.56 * jkl_stripe(neck - 9.8, 1.21);
            float warp = sin(x * 5.3 + y * 1.2 + 0.29 * cloud) * atten_weave;
            float weft = cos(y * 4.9 - x * 1.41 + 0.48 * grain) * atten_weave;
            float knit = 0.58 * sin(x * 4.38 + y * 0.85 + 0.42 * cloud) * sin(y * 5.05 - x * 0.93 + 0.22 * grain) * atten_weave
                       + 0.42 * (0.55 * warp + 0.45 * weft);
            vec3 cloth_srgb = vec3(0.17, 0.197, 0.248)
                            * (0.92 + 0.13 * knit + 0.042 * fine + 0.048 * cloud + 0.54 * fold - 0.68 * collar + 0.66 * pipes + 0.04 * smoothstep(145.0, 182.0, y));

            // Compressed suit folds alongside chest strap
            float fm = smoothstep(34.0, 43.0, x) * smoothstep(111.0, 87.0, x) * smoothstep(143.0, 178.0, y);
            if (fm > 0.001)
            {
                float vf = y + 0.0017 * (x - 69.0) * (x - 69.0) + 0.61 * cloud;
                float cf = sin(0.456 * vf + 0.062 * x + 0.35 * sin(0.42 * y)) * 0.41 + sin(0.197 * vf + 0.9) * 0.22;
                cloth_srgb *= 1.0 + 0.19 * fm * cf * 1.36;
            }
            albedo = jkl_srgb_to_lin(cloth_srgb) * (1.0 + 0.195 * lint);
            rough = clamp(0.786 + 0.024 * fine + 0.036 * mottled + 0.052 * lint, 0.69, 0.93);

            // Exposed throat skin triangle (x <= 30, neck < -0.2)
            float throat = step(x, 30.0) * smoothstep(-0.2, -1.2, neck);
            if (throat > 0.001)
            {
                float oil = mottled * 0.5 + 0.18 * grain;
                float blemish = smoothstep(0.28, 0.57, oil + 0.45 * pore + 0.29 * fine);
                vec3 sk = jkl_srgb_to_lin(vec3(0.403, 0.277, 0.148) * (0.96 + 0.114 * cloud + 0.097 * mottled + 0.032 * grain))
                        * vec3(0.915, 0.901, 0.849) * (1.0 + 0.11 * oil + 0.078 * pore - 0.196 * blemish);
                albedo = mix(albedo, sk, throat);
                rough = mix(rough, clamp(0.416 + 0.056 * grain + 0.061 * oil, 0.29, 0.68), throat);
                f0 = mix(f0, vec3(0.036 + 0.011 * oil), throat);
                coat = mix(coat, 0.04, throat);
                fabric *= (1.0 - throat);
            }

            // Stitched leather harness, clasp, keeper, pin, and lower tab
            float belt = min(jkl_seg_dist(at, vec2(45.0, 96.0), vec2(34.0, 127.0)),
                             jkl_seg_dist(at, vec2(34.0, 127.0), vec2(23.0, 164.0)));
            float b_m = jkl_patch(belt - 8.25, 0.33);
            if (b_m > 0.001)
            {
                float seam_s = jkl_stripe(belt - 6.9, 0.4);
                float st = seam_s * smoothstep(0.15, 0.53, sin(2.15 * (0.31 * x - y))) * atten_weave;
                vec3 lth = jkl_srgb_to_lin(vec3(0.175, 0.145, 0.125) * (0.78 + 0.58 * st + 0.035 * grain + 0.05 * cloud))
                         * vec3(0.83, 0.73, 0.69) + vec3(0.034, 0.020, 0.011) * scuff;
                albedo = mix(albedo, lth, b_m);
                f0 = mix(f0, vec3(0.045, 0.041, 0.038), b_m);
                rough = mix(rough, 0.52 + 0.17 * dirt - 0.18 * scuff, b_m);
                coat = mix(coat, 0.084, b_m);
                fabric *= (1.0 - b_m);
            }

            float keeper = jkl_box(at, vec2(31.0, 136.0), vec2(12.7, 3.6), 1.35, 0.33);
            float clasp = jkl_box(at, vec2(28.0, 162.0), vec2(13.8, 13.0), 2.0, 0.08);
            float d_hw = min(clasp, keeper);
            float hw_m = jkl_patch(d_hw, 0.33);
            if (hw_m > 0.001)
            {
                float recess = jkl_box(at, vec2(30.0, 168.0), vec2(6.7, 4.45), 1.3, 0.08);
                float rim = jkl_stripe(d_hw + 1.0, 0.42);
                float grv = 0.72 * jkl_patch(recess, 0.33) + 0.36 * jkl_stripe(d_hw + 1.8, 0.51);
                vec3 mc = jkl_srgb_to_lin(vec3(0.33, 0.303, 0.266) * (1.0 + 0.14 * rim - 0.59 * grv));
                float ox = clamp(0.76 * dirt + 0.15, 0.0, 1.0);
                mc = mc * mix(vec3(1.04, 0.99, 0.95), vec3(0.59, 0.435, 0.36), ox) + scuff * vec3(0.056, 0.051, 0.043);
                albedo = mix(albedo, mc, hw_m);
                f0 = mix(f0, mix(vec3(0.105, 0.096, 0.091), vec3(0.035, 0.027, 0.022), ox) + 0.064 * scuff, hw_m);
                rough = mix(rough, 0.39 + 0.14 * ox - 0.15 * scuff, hw_m);
                coat = mix(coat, 0.09, hw_m);
                fabric *= (1.0 - hw_m);
            }

            // Lower waist leather tab
            float tab_d = min(jkl_seg_dist(at, vec2(0.0, 169.0), vec2(6.0, 197.0)),
                              jkl_seg_dist(at, vec2(6.0, 197.0), vec2(0.8, 224.0)));
            float tab_m = jkl_patch(tab_d - 8.7, 0.33);
            if (tab_m > 0.001)
            {
                albedo = mix(albedo, jkl_srgb_to_lin(vec3(0.146, 0.129, 0.115) * (1.0 + 0.05 * grain)), tab_m);
                f0 = mix(f0, vec3(0.046), tab_m);
                rough = mix(rough, 0.45, tab_m);
                coat = mix(coat, 0.09, tab_m);
                fabric *= (1.0 - tab_m);
            }
        }
        else if (is_badge || is_waist || is_spine || is_back)
        {
            // Covenant tarnished metallic torso armor plates (surfaces.py::torso/suit + clothes.glsl)
            vec3 tone = is_badge ? vec3(0.399, 0.366, 0.343) :
                        is_waist ? vec3(0.356, 0.334, 0.313) :
                        is_spine ? vec3(0.334, 0.311, 0.290) : vec3(0.328, 0.316, 0.309);
            float trim_v = 0.0;
            float grv_v = 0.0;

            if (is_badge)
            {
                float d = length(at - vec2(250.92, 213.05));
                float r_e = min(min(jkl_seg_dist(at, vec2(222.0, 208.0), vec2(250.95, 201.3)),
                                    jkl_seg_dist(at, vec2(222.0, 210.0), vec2(250.96, 223.48))),
                                min(jkl_seg_dist(at, vec2(222.0, 228.0), vec2(251.0, 230.1)),
                                    jkl_seg_dist(at, vec2(228.0, 238.0), vec2(251.0, 240.8))));
                trim_v = jkl_stripe(r_e - 0.93, 0.48) + 0.59 * jkl_stripe(d - 4.4, 0.44);
                grv_v = 0.82 * jkl_stripe(r_e, 0.3) + 0.78 * jkl_patch(d - 3.7, 0.33)
                      + jkl_patch(jkl_box(at, vec2(251.0, 225.3), vec2(1.2, 4.4), 1.05, 0.0), 0.2);
                tone = mix(tone, vec3(0.28, 0.258, 0.238), jkl_patch(d - 2.15, 0.33));
            }
            else if (is_waist)
            {
                float groove = min(
                    min(jkl_seg_dist(at, vec2(53.0, 29.0), vec2(73.0, 48.0)),
                        jkl_seg_dist(at, vec2(73.0, 48.0), vec2(74.0, 95.0))),
                    min(jkl_seg_dist(at, vec2(88.0, 95.0), vec2(89.0, 48.0)),
                        jkl_seg_dist(at, vec2(89.0, 48.0), vec2(108.0, 29.0))));
                groove = min(groove, jkl_seg_dist(at, vec2(74.0, 95.0), vec2(81.0, 102.0)));
                groove = min(groove, jkl_seg_dist(at, vec2(81.0, 102.0), vec2(88.0, 95.0)));
                trim_v = jkl_stripe(groove - 1.31, 0.42);
                grv_v = jkl_stripe(groove, 0.59);
            }
            else if (is_spine)
            {
                float u = abs(x - 199.0);
                float det = min(abs(u - 8.0 - 0.10 * (y - 53.0)), abs(y - 78.0 + 0.66 * u));
                trim_v = jkl_stripe(det - 1.04, 0.39);
                grv_v = jkl_stripe(det, 0.51);
            }
            else
            {
                float u = abs(x - 183.0);
                float ln = min(abs(u - 14.0 - 0.03 * (y - 157.0)),
                               min(abs(y - 127.0 - 0.18 * u), abs(y - 182.0 + 0.28 * u)));
                trim_v = jkl_stripe(ln - 1.4, 0.46);
                grv_v = jkl_stripe(ln, 0.51);
            }

            float bare = clamp(0.38 * trim_v * (1.0 + 0.22 * grain) + 0.06, 0.0, 1.0);
            vec3 m_srgb = tone * (1.0 + 0.028 * cloud + 0.042 * mottled + 0.021 * grain + 0.14 * trim_v - 0.59 * grv_v) + bare * 0.22;
            float ox = clamp(0.76 * dirt + 0.70 * (0.39 - dot(clamp(m_srgb, 0.0, 1.0), vec3(0.27, 0.58, 0.15))), 0.0, 1.0);
            float rub = clamp(scuff * (0.63 + 1.2 * trim_v), 0.0, 1.0);
            albedo = jkl_srgb_to_lin(m_srgb) * mix(vec3(1.04, 0.99, 0.95), vec3(0.59, 0.435, 0.36), ox);
            albedo *= 1.0 + 0.14 * pore - 0.32 * pits;
            albedo += rub * vec3(0.056, 0.051, 0.043);
            f0 = mix(vec3(0.105, 0.096, 0.091), vec3(0.035, 0.027, 0.022), ox) + 0.064 * rub;
            rough = (is_badge ? 0.364 : 0.399) + 0.152 * ox - 0.164 * rub + 0.048 * grain * 0.5;
            coat = is_badge ? 0.169 : 0.045;
            f90 = vec3(0.84);
            fabric = 0.0;

            // Dark belt straps over waist top (surfaces.py::suit line 309)
            if (is_waist)
            {
                float st_d = min(jkl_seg_dist(at, vec2(63.0, 0.0), vec2(65.0, 24.0)),
                                 jkl_seg_dist(at, vec2(98.0, 0.0), vec2(97.0, 23.0)));
                float st_m = jkl_patch(st_d - 4.26, 0.33);
                if (st_m > 0.001)
                {
                    albedo = mix(albedo, jkl_srgb_to_lin(vec3(0.105, 0.097, 0.094) * (1.0 + 0.08 * grain)), st_m);
                    f0 = mix(f0, vec3(0.034), st_m);
                    rough = mix(rough, 0.59, st_m);
                    coat = mix(coat, 0.045, st_m);
                }
            }
        }

        // Crisp 2-tap finite-difference relief for torso folds/straps/plates (quality >= 2)
        if (quality >= 2)
        {
            float eps = clamp(0.5 * max(fw_at.x, fw_at.y), 0.12, 1.5);
            float h0 = jkl_torso_chart_height(at, cloud, grain, fine, fw_at);
            float hu = jkl_torso_chart_height(at + vec2(eps, 0.0), cloud, grain, fine, fw_at);
            float hv = jkl_torso_chart_height(at + vec2(0.0, eps), cloud, grain, fine, fw_at);
            slope_at = vec2((hu - h0) / eps, (hv - h0) / eps)
                     + (1.0 - fabric) * vec2(pore + 0.21 * grain, 0.25 * grain + 0.22 * patina) * 0.22;
            bump_gain = 0.0022;
        }
        em = vec3(0.0);
    }
    // =========================================================================
    // PROFILE 5: LEGS — KNIT SUIT, THIGH VENTS, KNEE, GREAVES, INSTEP & SOLE
    // =========================================================================
    else if (part_profile == JACKAL_PART_LEGS)
    {
        float patina = cloud * 0.5 + 0.24 * mottled;
        float dirt = smoothstep(-0.36, 0.48, patina + 0.25 * grain + 0.30 * pore);
        float scuff = smoothstep(0.17, 0.50, -patina + 0.30 * grain + 0.51 * pore);
        float pits = smoothstep(0.25, 0.50, grain * 0.5 + 0.68 * pore);
        float atten_weave = 1.0 - smoothstep(0.28, 0.72, length(fw_at) * 0.85);
        float lint = jkl_vnoise(at * 2.04 + vec2(17.1, 3.8), fw_at * 2.04);

        // Knit foundation beneath leg armor
        float twill = sin(5.1 * x - 0.83 * y + 0.17 * cloud) * cos(4.8 * y + 1.34 * x + 0.32 * grain) * atten_weave;
        float f1 = jkl_seg_dist(at, vec2(134.0, 34.0), vec2(184.0, 42.0));
        float f2 = jkl_seg_dist(at, vec2(141.0, 88.0), vec2(206.0, 85.0));
        float f3 = jkl_seg_dist(at, vec2(137.0, 117.0), vec2(173.0, 124.0));
        float f4 = jkl_seg_dist(at, vec2(156.0, 137.0), vec2(173.0, 210.0));
        float folds = 0.62 * (jkl_stripe(f1 - 3.61, 2.67) + jkl_stripe(f2 - 3.61, 2.67) + jkl_stripe(f3 - 3.61, 2.67) + jkl_stripe(f4 - 3.61, 2.67))
                    - 0.59 * (jkl_stripe(f1, 1.12) + jkl_stripe(f2, 1.12) + jkl_stripe(f3, 1.12) + jkl_stripe(f4, 1.12));
        vec3 cloth_srgb = vec3(0.145, 0.167, 0.214) * (1.06 + 0.14 * twill + 0.076 * grain + 0.062 * cloud + 0.47 * folds);
        albedo = jkl_srgb_to_lin(cloth_srgb) * (1.0 + 0.195 * lint);
        f0 = vec3(0.017, 0.019, 0.023);
        rough = clamp(0.765 + 0.028 * grain + 0.052 * lint, 0.69, 0.93);
        fabric = 1.0;

        bool is_pad = (x > 218.0 && y < 46.0);
        bool is_hoof = (x > 166.0 && y > 180.0);
        bool is_greave = ((x < 121.0 && y > 122.0 && (x < 84.0 || y < 201.0)) || (x > 122.0 && x < 162.0 && y > 186.0));

        if (is_pad)
        {
            // Ground heel contact pad (ochre moulded rubber)
            float r = length(vec2((x - 237.0) * 0.84, (y - 20.0) * 0.64));
            float tread = jkl_stripe(r - 9.0, 0.62) + jkl_stripe(r - 4.0, 0.70);
            float worn = smoothstep(8.0, 15.0, r);
            vec3 pad_srgb = vec3(0.29, 0.175, 0.074) * (1.0 + 0.12 * grain + 0.066 * fine + 0.13 * worn - 0.37 * tread);
            albedo = jkl_srgb_to_lin(pad_srgb) * (1.0 + 0.12 * pore - 0.22 * dirt);
            f0 = vec3(0.027);
            rough = 0.745 + 0.072 * grain;
            fabric = 0.0;
        }
        else if (is_hoof)
        {
            // Hoof armor, flexible dark U-shaped rubber instep, and scalloped ochre outsole
            float above = jkl_hoof_route_y(x) - y;
            float flex = min(
                min(jkl_seg_dist(at, vec2(172.0, 229.0), vec2(185.0, 209.0)),
                    jkl_seg_dist(at, vec2(185.0, 209.0), vec2(199.0, 193.0))),
                jkl_seg_dist(at, vec2(199.0, 193.0), vec2(201.0, 182.0)));
            float tongue = jkl_patch(flex - 4.1, 0.33);

            // Dark flexible rubber instep
            vec3 inst_srgb = vec3(0.087, 0.094, 0.124) * (1.0 + 0.113 * grain + 0.08 * cloud + 0.31 * jkl_stripe(flex, 2.3));
            albedo = jkl_srgb_to_lin(inst_srgb);
            f0 = vec3(0.028);
            rough = 0.61 + 0.054 * mottled;
            fabric = 0.0;

            // Silver hoof upper shell
            float shell_m = (1.0 - tongue) * smoothstep(173.0, 186.0, x) * step(-0.77, above);
            if (shell_m > 0.001)
            {
                float top = min(jkl_seg_dist(at, vec2(176.0, 228.0), vec2(193.0, 206.0)),
                                jkl_seg_dist(at, vec2(193.0, 206.0), vec2(215.0, 181.0)));
                float studs = min(min(length(at - vec2(189.0, 236.0)), length(at - vec2(214.0, 214.0))),
                                  min(length(at - vec2(207.0, 195.0)), length(at - vec2(191.0, 183.0))));
                float lip = jkl_stripe(top - 1.43, 0.51) + jkl_stripe(studs - 1.7, 0.34) + jkl_stripe(flex - 5.14, 0.41);
                float gap = jkl_stripe(top, 0.67) + jkl_stripe(above, 0.72) + jkl_patch(studs - 1.36, 0.33) + jkl_stripe(flex - 4.1, 0.46);
                vec3 m_srgb = vec3(0.443, 0.397, 0.376) * (0.93 + 0.105 * cloud + 0.054 * mottled + 0.14 * lip - 0.59 * gap);
                float ox = clamp(0.76 * dirt + 0.12, 0.0, 1.0);
                vec3 sh_lin = jkl_srgb_to_lin(m_srgb) * mix(vec3(1.04, 0.99, 0.95), vec3(0.59, 0.435, 0.36), ox) * (1.0 + 0.14 * pore - 0.32 * pits)
                            + scuff * vec3(0.035, 0.032, 0.027);
                albedo = mix(albedo, sh_lin, shell_m);
                f0 = mix(f0, mix(vec3(0.105, 0.096, 0.091), vec3(0.035, 0.027, 0.022), ox) + 0.04 * scuff, shell_m);
                rough = mix(rough, 0.487 + 0.152 * ox - 0.164 * scuff + 0.048 * grain * 0.5, shell_m);
                coat = mix(coat, 0.045, shell_m);
                f90 = mix(f90, vec3(0.82), shell_m);
            }

            // Moulded ochre scalloped outsole (above <= 0)
            float sole_m = jkl_patch(above, 0.33);
            if (sole_m > 0.001)
            {
                float edge = jkl_stripe(above + 0.31, 0.89) + 0.46 * jkl_stripe(above + 2.35, 0.56);
                float sc = min(min(abs(length(at - vec2(200.0, 234.0)) - 6.0), abs(length(at - vec2(206.0, 227.0)) - 6.0)),
                               min(abs(length(at - vec2(213.0, 218.0)) - 5.0), abs(length(at - vec2(218.0, 209.0)) - 5.0)));
                vec3 s_srgb = vec3(0.442, 0.276, 0.121) * (1.0 - 0.43 * edge - 0.34 * jkl_stripe(sc, 0.54) + 0.068 * grain + 0.095 * mottled + 0.077 * cloud);
                // Pose-invariant welt seam gradient (replaces posed p.z in clothes.glsl)
                float sole_seam = smoothstep(-10.0, -2.0, above);
                vec3 s_lin = jkl_srgb_to_lin(s_srgb) * (1.0 + 0.16 * pore - 0.28 * dirt) * (1.0 - 0.22 * sole_seam);
                albedo = mix(albedo, s_lin, sole_m);
                f0 = mix(f0, vec3(0.029), sole_m);
                rough = mix(rough, 0.72 + 0.11 * grain * 0.5, sole_m);
                coat = mix(coat, 0.012, sole_m);
            }
        }
        else if (is_greave)
        {
            // Front & side tarnished Covenant silver-ivory greave plates with dark rivets
            float inner_e = min(jkl_seg_dist(at, vec2(17.0, 177.0), vec2(27.0, 216.0)),
                                jkl_seg_dist(at, vec2(44.0, 228.0), vec2(58.0, 190.0)));
            float b_e = min(jkl_seg_dist(at, vec2(68.0, 132.0), vec2(110.0, 133.0)),
                            jkl_seg_dist(at, vec2(110.0, 133.0), vec2(116.0, 171.0)));
            float edge = min(inner_e, b_e);
            float pin = min(min(length(at - vec2(71.0, 168.0)), length(at - vec2(71.0, 177.0))),
                            min(length(at - vec2(110.0, 184.0)), length(at - vec2(114.0, 179.0))));
            pin = min(pin, min(length(at - vec2(138.0, 235.0)), min(length(at - vec2(145.0, 234.0)), length(at - vec2(153.0, 232.0)))));
            float cut = jkl_stripe(edge, 0.57) + jkl_patch(pin - 1.74, 0.33);
            float trim = jkl_stripe(edge - 1.0, 0.42) + jkl_stripe(pin - 2.2, 0.38);

            vec3 tone = vec3(0.409, 0.389, 0.382) * (0.946 + 0.038 * mottled + 0.044 * cloud - 0.18 * jkl_patch(inner_e - 2.0, 0.33));
            float bare = clamp(0.38 * trim + 0.06, 0.0, 1.0);
            vec3 m_srgb = tone * (1.0 + 0.028 * cloud + 0.042 * mottled + 0.14 * trim - 0.59 * cut) + bare * 0.22;
            float m_val = dot(clamp(m_srgb, 0.0, 1.0), vec3(0.27, 0.58, 0.15));
            float ox = clamp(0.76 * dirt + 0.70 * (0.39 - m_val), 0.0, 1.0);
            float rub = clamp(scuff * (0.63 + 1.2 * trim), 0.0, 1.0);

            albedo = jkl_srgb_to_lin(m_srgb) * mix(vec3(1.04, 0.99, 0.95), vec3(0.59, 0.435, 0.36), ox);
            albedo *= (1.0 + 0.14 * pore - 0.32 * pits) * (0.61 + 0.39 * smoothstep(0.15, 0.31, m_val));
            albedo += rub * vec3(0.056, 0.051, 0.043) * 0.62;
            f0 = (mix(vec3(0.105, 0.096, 0.091), vec3(0.035, 0.027, 0.022), ox) + 0.064 * rub) * (0.31 + 0.69 * smoothstep(0.14, 0.33, m_val));
            rough = 0.487 + 0.152 * ox - 0.164 * rub + 0.048 * grain * 0.5 + 0.18 * (1.0 - smoothstep(0.14, 0.33, m_val));
            coat = 0.045;
            f90 = vec3(0.84);
            fabric = 0.0;
        }
        else
        {
            // Upper thigh blue-steel shield, vent, and rear articulated knee shell
            float arch = min(jkl_seg_dist(at, vec2(145.0, 20.0), vec2(163.0, 17.0)),
                             jkl_seg_dist(at, vec2(163.0, 17.0), vec2(171.0, 44.0)));
            float shield_m = jkl_patch(arch - 14.0, 5.2) * smoothstep(65.0, 22.0, y) * smoothstep(4.0, 18.0, y);
            if (shield_m > 0.001)
            {
                vec3 bs = jkl_srgb_to_lin(vec3(0.313, 0.351, 0.398) * (1.0 + 0.08 * cloud + 0.07 * mottled + 0.046 * grain));
                albedo = mix(albedo, bs, shield_m);
                f0 = mix(f0, vec3(0.051, 0.056, 0.064), shield_m);
                rough = mix(rough, 0.431 + 0.037 * mottled, shield_m);
                coat = mix(coat, 0.21, shield_m);
                fabric *= (1.0 - shield_m);
            }

            float rim = jkl_box(at, vec2(159.0, 48.0), vec2(9.0, 35.0), 8.0, 0.0);
            float rim_m = jkl_patch(rim, 0.33);
            if (rim_m > 0.001)
            {
                float vent = jkl_box(at, vec2(159.0, 48.0), vec2(4.0, 31.0), 3.6, 0.0);
                float vm = jkl_patch(vent, 0.33);
                vec3 vc = jkl_srgb_to_lin(vec3(0.243, 0.254, 0.298) * (1.0 + 0.14 * jkl_stripe(vent - 0.85, 0.46) - 0.59 * vm));
                albedo = mix(albedo, vc, rim_m);
                f0 = mix(f0, vec3(0.095, 0.098, 0.105) * (1.0 - 0.4 * vm), rim_m);
                rough = mix(rough, 0.38 + 0.12 * vm, rim_m);
                coat = mix(coat, 0.14, rim_m);
                fabric *= (1.0 - rim_m);
            }

            float knee = jkl_box(at, vec2(202.0, 139.0), vec2(13.3, 19.0), 4.9, -0.27);
            float km = jkl_patch(knee, 0.33) * smoothstep(158.0, 140.0, y);
            if (km > 0.001)
            {
                float bolts = min(length(at - vec2(197.0, 131.0)), length(at - vec2(202.0, 133.0)));
                float ins = jkl_patch(bolts - 1.5, 0.33);
                float kr = jkl_stripe(knee + 1.1, 0.43) + jkl_stripe(bolts - 2.0, 0.39);
                vec3 kc = jkl_srgb_to_lin(vec3(0.397, 0.385, 0.372) * (1.0 + 0.14 * kr - 0.59 * ins));
                albedo = mix(albedo, kc * mix(vec3(1.04, 0.99, 0.95), vec3(0.59, 0.435, 0.36), 0.65 * dirt), km);
                f0 = mix(f0, vec3(0.10, 0.094, 0.088), km);
                rough = mix(rough, 0.42 + 0.12 * dirt - 0.12 * scuff, km);
                coat = mix(coat, 0.08, km);
                fabric *= (1.0 - km);
            }
        }

        // Crisp 2-tap finite-difference relief for greaves/outsole/instep/folds (quality >= 2)
        if (quality >= 2)
        {
            float eps = clamp(0.5 * max(fw_at.x, fw_at.y), 0.12, 1.5);
            float h0 = jkl_legs_chart_height(at, cloud, grain, fw_at);
            float hu = jkl_legs_chart_height(at + vec2(eps, 0.0), cloud, grain, fw_at);
            float hv = jkl_legs_chart_height(at + vec2(0.0, eps), cloud, grain, fw_at);
            slope_at = vec2((hu - h0) / eps, (hv - h0) / eps)
                     + (1.0 - fabric) * vec2(pore + 0.21 * grain, 0.25 * grain + 0.22 * patina) * 0.20;
            bump_gain = 0.0020;
        }
        em = vec3(0.0);
    }
    // =========================================================================
    // PROFILE 6: CARRIED ENERGY SHIELD (opaque/fallback path if routed here)
    // =========================================================================
    else if (part_profile == JACKAL_PART_SHIELD)
    {
        float cloud_a = 0.5 + jkl_vnoise(uv * 3.8 + vec2(0.43), fw_uv * 3.8);
        float cloud_b = 0.5 + jkl_vnoise(vec2(-uv.y, uv.x) * 3.8 + vec2(0.20, 0.55), fw_uv.yx * 3.8);
        float cloud_f = 0.5 + jkl_vnoise(uv * 11.5 + vec2(0.11, -0.19), fw_uv * 11.5);
        float tr;
        vec3 sp_tint;
        jackal_shield_eval(uv, 0.75, 0.0, vec4(base_srgb, 0.5), mp_mask.r, -1.0,
            cloud_a, cloud_b, cloud_f, in_emission, em, tr, sp_tint);
        albedo = vec3(0.02, 0.08, 0.14);
        f0 = vec3(0.06, 0.12, 0.18);
        f90 = vec3(0.85, 0.95, 1.0);
        rough = 0.18;
    }

    // Fold clearcoat & soft cloth grazing sheen into PT-native GGX parameters.
    jkl_fold_coat_and_fabric(coat, fabric, rough, f0, f90);

    // Apply tangent-space micro-relief normal perturbation safely in world space.
    vec3 shaded = n;
    if (quality >= 2 && (abs(slope_at.x) + abs(slope_at.y)) > 1.0e-5
        && dot(grad_u, grad_u) > 1.0e-12 && dot(grad_v, grad_v) > 1.0e-12)
    {
        // Convert chart-px slope (1/256 UV) to UV-space derivative and project onto tangent plane.
        vec3 slope_w = (grad_u * slope_at.x + grad_v * slope_at.y) * (256.0 * bump_gain);
        slope_w -= n * dot(n, slope_w);
        float slen = length(slope_w);
        if (slen > 1.0e-6)
        {
            shaded = normalize(n - slope_w * min(1.0, 0.38 / slen));
            if (dot(shaded, fn) < 0.20)
                shaded = normalize(mix(fn, shaded, 0.5));
        }
    }

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(em, vec3(0.0));
    out_normal = normalize(shaded);
    out_roughness = clamp(rough, 0.085, 0.95);
    out_f0 = clamp(f0, 0.0, 1.0);
    out_f90 = clamp(f90, 0.0, 1.0);
}

#endif // ACTOR_JACKAL_GLSL
