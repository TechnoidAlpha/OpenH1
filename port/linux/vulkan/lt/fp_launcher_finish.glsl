// FP_LAUNCHER_FINISH.GLSL
//
// SPNKr Rocket Launcher R5 physically pure procedural PBR finish (exact port of
// Astra's launcher-study R5 finish.glsl).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between lt/material_draw.frag (Mode 0 raster) and
// lt/pt_eval_surface.glsl (Mode 1/2 RT primary & bounce).
//
// Reserved family ID: PT_MAT_SCENERY_FAMILY_FP_LAUNCHER = 10u
// Part profiles (sc_prof):
//   0 (FP_LAUNCHER_PART_GRIP)  : weapons/rocket launcher/shaders/rocket launcher grip
//   1 (FP_LAUNCHER_PART_BODY)  : weapons/rocket launcher/shaders/rocket launcher body
//   2 (FP_LAUNCHER_PART_TUBES) : weapons/rocket launcher/shaders/rocket launcher tubes
//
// Five R5 material regions:
//   1. Painted shells (crown): warm black satin paint, broad color/gloss patina,
//      localized enamel wear/scars, dark return at inset
//   2. Ribbed rotary drum section (band): footprint-filtered edge polish,
//      directional brushed steel on exposed lands, matte recesses
//   3. Blue/olive-slate wrap (fabric): Nyquist-filtered crossed-yarn textile
//      weave, compressed dark border bands, crisp worn white directional arrow
//   4. Lower housing (casing): coarse pebbled matte coating + smoother top
//      plane with localized edge peel along the fold
//   5. Display (pane/bezel/seal/lip): recessed green TEST LCD graphic + glass
//      seal relief; preserves any authored emission outside the display/wrap

#ifndef FP_LAUNCHER_FINISH_GLSL
#define FP_LAUNCHER_FINISH_GLSL

#define FP_LAUNCHER_PART_GRIP  0
#define FP_LAUNCHER_PART_BODY  1
#define FP_LAUNCHER_PART_TUBES 2

// Compute-safe tangent-plane UV gradients (matches bumpHeight's Jacobian).
void fpl_tangent_grads(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Compute-safe exact equivalent of grainAt(uv_s) using explicit UV footprint
// fw_uv_s = abs(dux_s) + abs(duy_s) (exact match to fwidth(uv_s)).
float fpl_grain_at(vec2 uv_s, vec2 fw_uv_s)
{
    vec2 p = uv_s * 1890.0;
    vec2 q = floor(p);
    vec2 st = fract(p);
    vec4 h = fract(sin(dot(q, vec2(37.0, 317.0)) + vec4(0.0, 37.0, 317.0, 354.0)) * 1642.76);
    vec2 t = st * st * (3.0 - 2.0 * st);
    float fw_len = length(fw_uv_s * 1890.0);
    return (mix(mix(h.x, h.y, t.x), mix(h.z, h.w, t.x), t.y) - 0.5) *
        (1.0 - smoothstep(0.57, 1.9, fw_len));
}

float fpl_join_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 d = b - a;
    return length(p - a - d * clamp(dot(p - a, d) / max(dot(d, d), 1.0e-12), 0.0, 1.0));
}

float fpl_rect(vec2 q, vec2 b, float r)
{
    vec2 z = abs(q) - b + r;
    return length(max(z, vec2(0.0))) + min(max(z.x, z.y), 0.0) - r;
}

float fpl_stroke(float d, float width, float fw_d)
{
    float aa = max(0.05, 0.6 * fw_d);
    return 1.0 - smoothstep(width - aa, width + aa, abs(d));
}

float fpl_inside(float d, float fw_d)
{
    float aa = max(0.06, 0.57 * fw_d);
    return 1.0 - smoothstep(-aa, aa, d);
}

// Exact height field evaluation matching finish.glsl R5, shared by the primary
// evaluation and the compute-safe 3-tap UV finite-difference bump gradient.
float fpl_eval_height(int part_profile, vec2 uv, vec2 duv_dx, vec2 duv_dy)
{
    const mat2 rot = mat2(0.921, -0.389, 0.389, 0.921);
    const mat2 warp_rot = mat2(0.83, -0.56, 0.56, 0.83);
    vec2 at = fract(uv) * 512.0;
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);
    vec2 fw_at = fw_uv * 512.0;
    float fw_sdf = 0.70710678 * length(fw_at);
    vec2 fw_rot = abs(rot * duv_dx) + abs(rot * duv_dy);

    float fine = 0.63 * fpl_grain_at(rot * uv * 0.86, fw_rot * 0.86)
               + 0.37 * fpl_grain_at(uv * 1.65, fw_uv * 1.65);
    float stipple = fpl_grain_at(rot * uv * 0.36, fw_rot * 0.36);
    float height = 0.000006 * fine + 0.000005 * stipple;

    if (part_profile == FP_LAUNCHER_PART_GRIP)
    {
        return height + 0.000015 * stipple;
    }

    if (part_profile == FP_LAUNCHER_PART_BODY)
    {
        float crown = fpl_inside(fpl_rect(at - vec2(318.0, 143.0), vec2(66.0, 54.0), 1.0), fw_sdf);
        float casing = fpl_inside(fpl_rect(at - vec2(264.0, 364.0), vec2(16.0, 51.0), 1.0), fw_sdf);
        vec2 u_disp = vec2(354.45 - at.x, at.y - 488.43);
        float pane = fpl_rect(u_disp, vec2(14.0, 11.5), 1.9);
        float glass = fpl_inside(pane, fw_sdf);
        float seal = fpl_stroke(pane - 1.2, 0.78, fw_sdf);
        float lip = fpl_stroke(pane - 2.41, 0.32, fw_sdf);

        if (crown > 0.001 || casing > 0.001)
        {
            float oxide = 0.72 * fpl_grain_at(rot * uv * 0.074, fw_rot * 0.074)
                        + 0.28 * fpl_grain_at(uv * 0.18, fw_uv * 0.18);
            float stain = fpl_grain_at(uv * 0.018, fw_uv * 0.018);
            float lacquer = fpl_grain_at(uv * vec2(0.192, 0.285), fw_uv * vec2(0.192, 0.285));
            float ox = fpl_grain_at(rot * uv * 0.026, fw_rot * 0.026);
            float chipNoise = 0.65 * oxide + 0.43 * stipple + 0.4 * lacquer + 0.31 * ox + 0.22 * fine;
            float scour = fpl_grain_at(uv * vec2(0.036, 0.296), fw_uv * vec2(0.036, 0.296));
            float fleck = smoothstep(0.27, 0.52, chipNoise + 0.16 * scour);
            float pock = smoothstep(0.30, 0.49, chipNoise + 0.33 * scour) * smoothstep(0.02, 0.31, stain + 0.53 * ox);

            if (crown > 0.001)
            {
                float scar = fpl_stroke(fpl_join_dist(at, vec2(322.7, 116.6), vec2(328.5, 119.1)), 0.115, fw_sdf)
                           + fpl_stroke(fpl_join_dist(at, vec2(323.95, 116.2), vec2(327.1, 117.54)), 0.083, fw_sdf);
                float edgeDist = min(abs(at.y - 156.74), abs(at.y - 169.79));
                float lipSoft = 1.0 - smoothstep(0.14, 1.85, edgeDist);
                float chippedEdge = 1.0 - smoothstep(0.1, 0.39, edgeDist - 0.64 * chipNoise);
                float bare = chippedEdge * smoothstep(-0.28, 0.18, chipNoise + 0.24 * scour);
                float streak = fpl_join_dist(at, vec2(280.0, 105.7), vec2(316.0, 106.43));
                float scraped = (1.0 - smoothstep(0.0, 1.85, streak + 1.24 * scour + 0.7 * oxide))
                              * smoothstep(-0.27, 0.11, chipNoise + 0.26);
                float hairline = fpl_stroke(abs(at.y - 181.35) + 0.07 * scour, 0.095, fw_at.y)
                               * smoothstep(-0.27, 0.21, oxide + ox);
                float enamelLoss = clamp(bare + 0.83 * scraped + 0.5 * hairline + 0.52 * pock
                                       + scar * smoothstep(-0.32, 0.06, chipNoise), 0.0, 1.0);
                height = mix(height, 0.000003 * lacquer + 0.000002 * stipple + 0.000002 * fine, crown);
                height += crown * (0.000025 * lipSoft - 0.000021 * enamelLoss - 0.000004 * pock + 0.000005 * oxide);
            }

            if (casing > 0.001)
            {
                float exposed = fpl_stroke(at.x - 269.89 + 0.12 * chipNoise, 0.195, fw_at.x);
                float ridge = fpl_stroke(at.x - 269.89, 0.74, fw_at.x);
                float peel = clamp(exposed * smoothstep(-0.23, 0.16, chipNoise) + ridge * fleck + 0.19 * pock, 0.0, 1.0);
                height += casing * (0.000023 * ridge + 0.000007 * stipple - 0.000013 * peel);
            }
        }

        if (glass > 0.001 || seal > 0.001 || lip > 0.001)
        {
            float insetShade = smoothstep(-2.4, -0.4, pane);
            height = height * (1.0 - glass) + 0.000055 * lip - 0.000059 * seal + 0.00005 * glass * (1.0 - insetShade);
        }
        return height;
    }

    // FP_LAUNCHER_PART_TUBES (detail == 1.0)
    float band = fpl_inside(fpl_rect(at - vec2(249.0, 439.0), vec2(131.0, 21.0), 1.0), fw_sdf);
    float fabric = fpl_inside(fpl_rect(at - vec2(448.0, 210.0), vec2(64.0, 213.0), 1.0), fw_sdf);
    float trim = fpl_inside(fpl_rect(at - vec2(448.0, 452.0), vec2(64.0, 26.0), 1.0), fw_sdf);

    if (fabric > 0.001)
    {
        vec2 warp = warp_rot * at * vec2(0.81, 0.74);
        vec2 dw_dx = warp_rot * (duv_dx * 512.0) * vec2(0.81, 0.74);
        vec2 dw_dy = warp_rot * (duv_dy * 512.0) * vec2(0.81, 0.74);
        vec2 fw_warp = abs(dw_dx) + abs(dw_dy);
        vec2 weave = sin(6.283185 * warp) * (1.0 - smoothstep(vec2(0.22), vec2(0.6), fw_warp));
        float thread = 0.47 * weave.x + 0.41 * weave.y + 0.28 * weave.x * weave.y;

        float edgeLine = min(abs(at.y - 143.0), abs(at.y - 204.0));
        float press = 1.0 - smoothstep(1.1, 4.9, edgeLine);
        float binding = fpl_stroke(edgeLine - 3.4, 0.46, fw_at.y);
        vec2 tw = at * vec2(0.39, 0.44);
        float fw_tw_x = fw_at.x * 0.39;
        float yarnCross = sin(6.283185 * (tw.x + 0.19 * sin(3.14159 * tw.y)))
                        * (1.0 - smoothstep(0.25, 0.65, fw_tw_x));

        vec2 q = at - vec2(445.6, 157.2);
        float arrow = max(abs(q.x) * 0.71 - q.y, q.y - 10.8);
        for (int i = 0; i < 3; i++)
        {
            float halfWidth = (i == 2) ? 6.6 : 7.65;
            arrow = min(arrow, fpl_rect(q - vec2(0.0, 16.3 + 7.2 * float(i)), vec2(halfWidth, 1.94), 0.39));
        }
        float oxide = 0.72 * fpl_grain_at(rot * uv * 0.074, fw_rot * 0.074)
                    + 0.28 * fpl_grain_at(uv * 0.18, fw_uv * 0.18);
        float printWear = smoothstep(0.19, 0.5, stipple + 0.47 * oxide + 0.22 * thread
                                     + 0.3 * fpl_grain_at(uv * 0.54, fw_uv * 0.54));
        float symbol = fpl_inside(arrow, fw_sdf) * fabric * (1.0 - 0.83 * printWear);

        height = mix(height, 0.000013 * thread, fabric);
        height += fabric * (0.000031 * binding - 0.000063 * press + 0.000018 * yarnCross) + 0.000012 * symbol;
    }

    if (trim > 0.001)
    {
        height += 0.000015 * stipple * trim;
    }

    if (band > 0.001)
    {
        float rib = abs(fract((at.x - 121.3) / 14.222) - 0.5) * 14.222;
        float valley = 1.0 - smoothstep(0.4, 3.0, 7.111 - rib);
        float land = 1.0 - smoothstep(2.99, 3.62, rib);
        float stain = fpl_grain_at(uv * 0.018, fw_uv * 0.018);
        float drawgrain = fpl_grain_at(uv * vec2(0.82, 0.045), fw_uv * vec2(0.82, 0.045))
                        + 0.40 * fpl_grain_at(uv * vec2(0.37, 0.07), fw_uv * vec2(0.37, 0.07));
        float brush = fpl_grain_at(uv * vec2(0.31, 0.011), fw_uv * vec2(0.31, 0.011));
        float streaking = 0.47 * drawgrain + 0.51 * brush + 0.16 * stain;
        height += band * (-0.000024 * valley + 0.000009 * streaking * land);
    }

    return height;
}

// Compute-safe & fragment-safe SPNKr Rocket Launcher R5 PBR material evaluation.
//
// Inputs:
//   part_profile : 0 = grip, 1 = body, 2 = tubes (sc_prof)
//   uv           : base-map UV coordinates
//   duv_dx,duv_dy: screen-space UV differentials (dFdx/dFdy in frag, ray diffs in compute)
//   base_srgb    : stage0 sRGB base texel (b0.rgb / mr.b0.rgb)
//   ao_in        : ORM AO channel (orm_tex.r if available, else 1.0)
//   in_emission  : authored model emission (preserved outside display/wrap regions)
//   geo_n        : unit geometric/interpolated normal in world space
//   grad_u,grad_v: world-space tangent-plane UV gradients from fpl_tangent_grads()
//   quality      : >= 1 full R5 + height-gradient micro-normal, 0 albedo/roughness/F0 only
//
// Outputs:
//   out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90
void fpl_apply_launcher(
    int part_profile,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_srgb, float ao_in, vec3 in_emission,
    vec3 geo_n, vec3 grad_u, vec3 grad_v,
    int quality,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    const mat2 rot = mat2(0.921, -0.389, 0.389, 0.921);
    const mat2 warp_rot = mat2(0.83, -0.56, 0.56, 0.83);

    vec2 at = fract(uv) * 512.0;
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);
    vec2 fw_at = fw_uv * 512.0;
    float fw_sdf = 0.70710678 * length(fw_at);
    vec2 fw_rot = abs(rot * duv_dx) + abs(rot * duv_dy);

    float ao = clamp(ao_in, 0.62, 1.0);
    float body = (part_profile == FP_LAUNCHER_PART_BODY) ? 1.0 : 0.0;
    float detail = (part_profile == FP_LAUNCHER_PART_TUBES) ? 1.0 : 0.0;

    float band = fpl_inside(fpl_rect(at - vec2(249.0, 439.0), vec2(131.0, 21.0), 1.0), fw_sdf) * detail;
    float fabric = fpl_inside(fpl_rect(at - vec2(448.0, 210.0), vec2(64.0, 213.0), 1.0), fw_sdf) * detail;
    float crown = fpl_inside(fpl_rect(at - vec2(318.0, 143.0), vec2(66.0, 54.0), 1.0), fw_sdf) * body;
    float silk = fpl_inside(fpl_rect(at - vec2(249.0, 488.0), vec2(79.0, 22.0), 1.0), fw_sdf) * detail;
    float casing = fpl_inside(fpl_rect(at - vec2(264.0, 364.0), vec2(16.0, 51.0), 1.0), fw_sdf) * body;
    float trim = detail * fpl_inside(fpl_rect(at - vec2(448.0, 452.0), vec2(64.0, 26.0), 1.0), fw_sdf);
    float elastomer = (part_profile == FP_LAUNCHER_PART_GRIP) ? 1.0 : trim;

    // Procedural micro-textures (Nyquist-filtered in UV space; zero baked lighting).
    float fine = 0.63 * fpl_grain_at(rot * uv * 0.86, fw_rot * 0.86)
               + 0.37 * fpl_grain_at(uv * 1.65, fw_uv * 1.65);
    float stipple = fpl_grain_at(rot * uv * 0.36, fw_rot * 0.36);
    float oxide = 0.72 * fpl_grain_at(rot * uv * 0.074, fw_rot * 0.074)
                + 0.28 * fpl_grain_at(uv * 0.18, fw_uv * 0.18);
    float stain = fpl_grain_at(uv * 0.018, fw_uv * 0.018);
    float drawgrain = fpl_grain_at(uv * vec2(0.82, 0.045), fw_uv * vec2(0.82, 0.045))
                    + 0.40 * fpl_grain_at(uv * vec2(0.37, 0.07), fw_uv * vec2(0.37, 0.07));
    float bristle = fpl_grain_at(uv * vec2(0.045, 0.65), fw_uv * vec2(0.045, 0.65));

    vec3 pigment = pow(max(base_srgb, vec3(0.0)), vec3(2.2));
    vec3 c = vec3(0.022, 0.026, 0.032) + 0.53 * clamp(pigment, vec3(0.0), vec3(0.09));
    float rough = 0.53 + 0.039 * oxide + 0.05 * stipple;
    float height = 0.000006 * fine + 0.000005 * stipple;
    vec3 f0 = vec3(0.034, 0.037, 0.042);
    vec3 f90 = vec3(0.42, 0.46, 0.50);
    c *= 1.0 + 0.22 * oxide + 0.152 * stain + 0.068 * stipple;

    float wear = 0.0;
    float lacquer = fpl_grain_at(uv * vec2(0.192, 0.285), fw_uv * vec2(0.192, 0.285));
    float yarn = fpl_grain_at(uv * vec2(0.317, 0.045), fw_uv * vec2(0.317, 0.045));
    float rib = abs(fract((at.x - 121.3) / 14.222) - 0.5) * 14.222;
    float plane = smoothstep(269.53, 270.1, at.x) * casing;

    // Dark trim and polished support, outside the painted region.
    c = mix(c, vec3(0.075, 0.086, 0.101) * (1.0 + 0.24 * bristle), silk);
    rough = mix(rough, 0.266 + 0.076 * bristle, silk);
    f0 = mix(f0, vec3(0.215, 0.242, 0.26), silk);
    f90 = mix(f90, vec3(0.77, 0.81, 0.84), silk);

    // Region 3 (base): Crossed yarn in the blue-slate sleeve. Filter each strand
    // family separately before evaluating the crossing.
    vec2 warp = warp_rot * at * vec2(0.81, 0.74);
    vec2 dw_dx = warp_rot * (duv_dx * 512.0) * vec2(0.81, 0.74);
    vec2 dw_dy = warp_rot * (duv_dy * 512.0) * vec2(0.81, 0.74);
    vec2 fw_warp = abs(dw_dx) + abs(dw_dy);
    vec2 weave = sin(6.283185 * warp) * (1.0 - smoothstep(vec2(0.22), vec2(0.6), fw_warp));
    float thread = 0.47 * weave.x + 0.41 * weave.y + 0.28 * weave.x * weave.y;

    f0 = mix(f0, vec3(0.018, 0.023, 0.029), fabric);
    f90 = mix(f90, vec3(0.43, 0.52, 0.56), fabric);
    height = mix(height, 0.000013 * thread, fabric);

    // Grip & tube trim elastomer.
    c = mix(c, vec3(0.012, 0.015, 0.018) * (1.0 + 0.14 * oxide + 0.19 * stipple), elastomer);
    rough = mix(rough, 0.76 + 0.048 * oxide + 0.071 * stipple, elastomer);
    f0 = mix(f0, vec3(0.022), elastomer);
    f90 = mix(f90, vec3(0.155), elastomer);
    height += 0.000015 * stipple * elastomer;

    f0 = mix(f0, mix(vec3(0.024, 0.027, 0.030), vec3(0.074, 0.078, 0.081), plane), casing);
    f90 = mix(f90, vec3(0.73, 0.715, 0.67), crown);
    height = mix(height, 0.000003 * lacquer + 0.000002 * stipple + 0.000002 * fine, crown);

    // Region 1: Painted shells (warm black satin paint, patina, localized wear,
    // dark return at inset).
    float scar = fpl_stroke(fpl_join_dist(at, vec2(322.7, 116.6), vec2(328.5, 119.1)), 0.115, fw_sdf)
               + fpl_stroke(fpl_join_dist(at, vec2(323.95, 116.2), vec2(327.1, 117.54)), 0.083, fw_sdf);
    float edgeDist = min(abs(at.y - 156.74), abs(at.y - 169.79));
    float bevelZone = smoothstep(156.1, 158.75, at.y) * (1.0 - smoothstep(167.84, 170.5, at.y));
    float lipSoft = 1.0 - smoothstep(0.14, 1.85, edgeDist);
    float ox = fpl_grain_at(rot * uv * 0.026, fw_rot * 0.026);
    float chipNoise = 0.65 * oxide + 0.43 * stipple + 0.4 * lacquer + 0.31 * ox + 0.22 * fine;
    float scour = fpl_grain_at(uv * vec2(0.036, 0.296), fw_uv * vec2(0.036, 0.296));
    float chippedEdge = 1.0 - smoothstep(0.1, 0.39, edgeDist - 0.64 * chipNoise);
    float bare = chippedEdge * smoothstep(-0.28, 0.18, chipNoise + 0.24 * scour);
    float streak = fpl_join_dist(at, vec2(280.0, 105.7), vec2(316.0, 106.43));
    float patina = smoothstep(0.07, 0.46, 0.72 * oxide + 0.65 * stain + 0.32 * stipple + 0.52 * ox);
    float fleck = smoothstep(0.27, 0.52, chipNoise + 0.16 * scour);
    float scraped = (1.0 - smoothstep(0.0, 1.85, streak + 1.24 * scour + 0.7 * oxide))
                  * smoothstep(-0.27, 0.11, chipNoise + 0.26);
    float pock = smoothstep(0.30, 0.49, chipNoise + 0.33 * scour) * smoothstep(0.02, 0.31, stain + 0.53 * ox);
    float hairline = fpl_stroke(abs(at.y - 181.35) + 0.07 * scour, 0.095, fw_at.y)
                   * smoothstep(-0.27, 0.21, oxide + ox);
    float enamelLoss = clamp(bare + 0.83 * scraped + 0.5 * hairline + 0.52 * pock
                           + scar * smoothstep(-0.32, 0.06, chipNoise), 0.0, 1.0);
    vec3 kiln = vec3(0.069, 0.061, 0.058) * (1.0 + 0.56 * stain + 0.39 * oxide + 0.27 * ox + 0.11 * scour + 0.15 * stipple);
    kiln = mix(kiln, vec3(0.037, 0.024, 0.02), 0.57 * patina);
    kiln = mix(kiln, vec3(0.008, 0.009, 0.012) * (1.0 + 0.24 * scour), bevelZone);
    kiln += vec3(0.036, 0.031, 0.025) * lipSoft * (1.0 + 0.5 * scour);
    c = mix(c, kiln, crown);
    rough = mix(rough, 0.31 + 0.18 * patina + 0.067 * oxide + 0.081 * scour + 0.22 * bevelZone, crown);
    f0 = mix(f0, mix(vec3(0.064, 0.056, 0.053), vec3(0.023), bevelZone), crown);
    height += crown * (0.000025 * lipSoft - 0.000021 * enamelLoss - 0.000004 * pock + 0.000005 * oxide);
    wear = mix(wear, enamelLoss, crown);

    // Region 2: Ribbed rotary drum section (brushed steel lands, matte valleys,
    // footprint-filtered edge polish; slope carried by R5 smooth mesh bevel).
    float valley = 1.0 - smoothstep(0.4, 3.0, 7.111 - rib);
    float land = 1.0 - smoothstep(2.99, 3.62, rib);
    f90 = mix(f90, mix(vec3(0.42), vec3(0.84, 0.87, 0.90), land), band);
    float blur = max(0.38, 0.85 * fw_at.x);
    float roll_d = (rib - 3.19) / blur;
    float roll = exp(-(roll_d * roll_d)) * (0.38 / blur);
    float endPolish = fpl_stroke(abs(at.y - 439.18) - 17.1, 0.46, fw_at.y) * land;
    float brush = fpl_grain_at(uv * vec2(0.31, 0.011), fw_uv * vec2(0.31, 0.011));
    float streaking = 0.47 * drawgrain + 0.51 * brush + 0.16 * stain;
    vec3 brushed = vec3(0.139, 0.162, 0.181) * (1.0 + 0.63 * streaking - 0.19 * patina);
    c = mix(c, mix(vec3(0.018, 0.020, 0.025) * (1.0 - 0.77 * valley), brushed, land), band);
    rough = mix(rough, mix(0.63, 0.245 + 0.062 * streaking + 0.10 * patina, land), band);
    f0 = mix(f0, mix(vec3(0.025), vec3(0.34, 0.376, 0.413), land), band);
    height += band * (-0.000024 * valley + 0.000009 * streaking * land);
    wear = mix(wear, clamp((roll + endPolish) * (0.59 + 0.41 * streaking), 0.0, 1.0), band);

    // Region 3 (finish): Coarse blue twill and pressed dark border bands.
    float edgeLine = min(abs(at.y - 143.0), abs(at.y - 204.0));
    float press = 1.0 - smoothstep(1.1, 4.9, edgeLine);
    float binding = fpl_stroke(edgeLine - 3.4, 0.46, fw_at.y);
    vec2 tw = at * vec2(0.39, 0.44);
    float yarnCross = sin(6.283185 * (tw.x + 0.19 * sin(3.14159 * tw.y)))
                    * (1.0 - smoothstep(0.25, 0.65, fw_at.x * 0.39));
    vec3 dyed = vec3(0.031, 0.069, 0.091) * (1.0 + 0.38 * thread + 0.18 * yarnCross + 0.28 * stain + 0.21 * oxide + 0.17 * yarn);
    c = mix(c, dyed * (1.0 - 0.75 * press + 0.29 * binding), fabric);
    height += fabric * (0.000031 * binding - 0.000063 * press + 0.000018 * yarnCross);
    rough = mix(rough, 0.78 - 0.22 * press + 0.07 * thread, fabric);

    // Region 4: Lower housing (coarse pebbled coating + smoother top plane with
    // edge abrasion concentrated along the fold).
    float exposed = fpl_stroke(at.x - 269.89 + 0.12 * chipNoise, 0.195, fw_at.x);
    float ridge = fpl_stroke(at.x - 269.89, 0.74, fw_at.x);
    float peel = clamp(exposed * smoothstep(-0.23, 0.16, chipNoise) + ridge * fleck + 0.19 * pock, 0.0, 1.0);
    c = mix(c, mix(vec3(0.011, 0.016, 0.022), vec3(0.049, 0.064, 0.078), plane)
               * (1.0 + 0.43 * stipple + 0.36 * oxide + 0.22 * stain), casing);
    rough = mix(rough, 0.73 - 0.34 * plane + 0.072 * stipple, casing);
    height += casing * (0.000023 * ridge + 0.000007 * stipple - 0.000013 * peel);
    wear = mix(wear, peel, casing);

    wear = clamp(wear, 0.0, 1.0);
    c = mix(c, vec3(0.21, 0.219, 0.228), wear);
    rough = mix(rough, 0.213 + 0.06 * fine, wear);

    vec3 diff = c * ao;
    vec3 spec = mix(f0, vec3(0.316, 0.34, 0.37), wear) * ao;
    vec3 graz = mix(f90, vec3(0.89), wear);

    // Region 3 (stencil): Crisp worn white directional arrow pictogram in UV space.
    vec2 q = at - vec2(445.6, 157.2);
    float arrow = max(abs(q.x) * 0.71 - q.y, q.y - 10.8);
    for (int i = 0; i < 3; i++)
    {
        float halfWidth = (i == 2) ? 6.6 : 7.65;
        arrow = min(arrow, fpl_rect(q - vec2(0.0, 16.3 + 7.2 * float(i)), vec2(halfWidth, 1.94), 0.39));
    }
    float printWear = smoothstep(0.19, 0.5, stipple + 0.47 * oxide + 0.22 * thread
                                 + 0.3 * fpl_grain_at(uv * 0.54, fw_uv * 0.54));
    float symbol = fpl_inside(arrow, fw_sdf) * fabric * (1.0 - 0.83 * printWear);
    diff = mix(diff, vec3(0.42, 0.55, 0.61) * (1.0 + 0.112 * thread + 0.154 * oxide), symbol);
    rough = mix(rough, 0.55, symbol);
    spec = mix(spec, vec3(0.038), symbol);
    graz = mix(graz, vec3(0.39), symbol);

    // Region 5: Recessed glass, charcoal gasket, and crisp green TEST LCD graphic.
    vec2 u_disp = vec2(354.45 - at.x, at.y - 488.43);
    float pane = fpl_rect(u_disp, vec2(14.0, 11.5), 1.9);
    float glass = fpl_inside(pane, fw_sdf) * body;
    float bezel = fpl_inside(pane - 3.7, fw_sdf) * body;
    float seal = fpl_stroke(pane - 1.2, 0.78, fw_sdf) * body;
    float lip = fpl_stroke(pane - 2.41, 0.32, fw_sdf) * body;

    float ink = 100.0;
    if (glass > 0.001)
    {
        for (int j = 0; j < 4; j++)
        {
            vec2 p = u_disp - vec2(-9.3 + float(j) * 6.2, 0.0);
            float glyph = fpl_rect(p + vec2(0.0, 3.67), vec2(2.58, 0.73), 0.14);
            if (j == 0 || j == 3)
            {
                glyph = min(glyph, fpl_rect(p, vec2(0.76, 4.17), 0.16));
            }
            else
            {
                glyph = min(glyph, fpl_rect(p - vec2(0.0, 3.66), vec2(2.58, 0.73), 0.13));
                glyph = min(glyph, fpl_rect(p, vec2(2.42, 0.68), 0.16));
                glyph = min(glyph, fpl_rect(p + vec2(1.95, 1.87), vec2(0.71, 2.0), 0.14));
                glyph = min(glyph, fpl_rect(p - vec2((j == 1) ? -1.95 : 1.95, 1.87), vec2(0.71, 2.0), 0.14));
            }
            ink = min(ink, glyph);
        }
    }
    float lcd = (1.0 - fpl_inside(ink, fw_sdf)) * (0.67 + 0.33 * smoothstep(0.01, 2.8, -pane));

    // Preserve any authored emission outside the procedural display bezel / arrow wrap.
    vec3 em = max(in_emission, vec3(0.0)) * (1.0 - max(bezel, fabric));
    em += vec3(0.11, 0.18, 0.23) * symbol;

    diff = mix(diff, vec3(0.031, 0.038, 0.043) * (1.0 + 1.72 * lip - 0.71 * seal), bezel);
    diff = mix(diff, vec3(0.009, 0.013, 0.007) + vec3(0.105, 0.132, 0.025) * lcd, glass);
    em += vec3(0.132, 0.197, 0.024) * glass * lcd * clamp(0.81 - 0.026 * u_disp.y, 0.54, 1.2);
    spec = mix(spec, vec3(0.041, 0.049, 0.056), glass);
    graz = mix(graz, vec3(0.67, 0.74, 0.81), glass);
    float insetShade = smoothstep(-2.4, -0.4, pane);
    diff *= 1.0 - 0.44 * insetShade * glass;
    em *= 1.0 - 0.35 * insetShade * glass;
    rough = mix(rough, 0.139 + 0.03 * stain, glass);
    height = height * (1.0 - glass) + 0.000055 * lip - 0.000059 * seal + 0.00005 * glass * (1.0 - insetShade) + 0.000012 * symbol;
    rough = mix(rough, 0.79, seal);
    spec = mix(spec, vec3(0.017), seal);
    graz = mix(graz, vec3(0.16), seal);

    // Compute-safe surface normal perturbation from analytical UV height gradient:
    // slope = grad_u * dH/du + grad_v * dH/dv == bumpHeight(geo_n, height).
    vec3 shaded = geo_n;
    if (quality > 0 && dot(grad_u, grad_u) > 1.0e-12 && dot(grad_v, grad_v) > 1.0e-12)
    {
        vec2 eps = clamp(0.5 * fw_uv, vec2(1.0 / 4096.0), vec2(1.0 / 128.0));
        vec2 fuv = fract(uv);
        float sx = (fuv.x > 1.0 - eps.x) ? -eps.x : eps.x;
        float sy = (fuv.y > 1.0 - eps.y) ? -eps.y : eps.y;
        float h_u = fpl_eval_height(part_profile, uv + vec2(sx, 0.0), duv_dx, duv_dy);
        float h_v = fpl_eval_height(part_profile, uv + vec2(0.0, sy), duv_dx, duv_dy);
        float dh_du = (h_u - height) / sx;
        float dh_dv = (h_v - height) / sy;
        vec3 slope = grad_u * dh_du + grad_v * dh_dv;
        float slen = length(slope);
        if (slen > 1.0e-7)
        {
            shaded = normalize(geo_n - slope * min(1.0, 0.36 / slen));
            if (dot(shaded, geo_n) < 0.25)
                shaded = normalize(mix(geo_n, shaded, 0.5));
        }
    }

    out_diffuse = max(diff, vec3(0.0));
    out_emission = max(em, vec3(0.0));
    out_normal = normalize(shaded);
    out_roughness = clamp(rough, 0.085, 0.94);
    out_f0 = clamp(spec, 0.0, 1.0);
    out_f90 = clamp(graz, 0.0, 1.0);
}

#endif // FP_LAUNCHER_FINISH_GLSL
