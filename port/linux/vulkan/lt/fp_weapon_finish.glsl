// FP_WEAPON_FINISH.GLSL
//
// First-person weapon & knitted glove procedural PBR finishes shared identically across:
//   - lt/material_draw.frag         (Mode 0 raster primary; fragment wrappers via dFdx/dFdy)
//   - lt/pt_eval_surface.glsl       (Mode 1/2 VisBuf/RT primary compute; explicit derivatives)
// Finishes:
//   - M90 Shotgun R3 finish (VOZ79 / 8-gauge matte paper decal, tritium sights, parkerized steel)
//   - M6D Pistol R24b physically pure PT finish (anodized satin slide, flutes, graphite arch cap,
//     knurled barrel ring, recessed amber tritium sights, firing-pin block — zero baked cubemap-in-emission)
//   - Cyborg FP knitted backing + raised rubber pads glove finish
//   - M9 HE-DP Frag Grenade R2 finish (vector SDF stencil & forged steel)

#ifndef FP_WEAPON_FINISH_GLSL
#define FP_WEAPON_FINISH_GLSL

// ---------- Compute-safe analytical derivative & SDF helpers (zero dFdx/dFdy/fwidth)

vec3 fpw_bump_slope(vec3 n, float dh_dx, float dh_dy, vec3 a, vec3 b)
{
    vec3 s = cross(b, n), t = cross(n, a);
    float jac = dot(a, s);
    if (abs(jac) <= 1.0e-13)
        return normalize(n);
    vec3 slope = sign(jac) * (s * dh_dx + t * dh_dy) / max(abs(jac), 1.0e-13);
    return normalize(n - slope * min(1.0, 0.36 / max(length(slope), 1.0e-7)));
}

vec2 fpw_fw2(vec2 dc_x, vec2 dc_y)
{
    return abs(dc_x) + abs(dc_y);
}

float fpw_fw1(float dc_x, float dc_y)
{
    return abs(dc_x) + abs(dc_y);
}

float fpw_sdf_fw(vec2 dq_x, vec2 dq_y)
{
    return 0.70710678 * length(abs(dq_x) + abs(dq_y));
}

float fpw_fiber_ex(vec2 uv, vec2 dux, vec2 duy)
{
    const vec2 sc = vec2(1540.0, 1430.0);
    vec2 c = uv * sc;
    vec2 f = fpw_fw2(dux * sc, duy * sc);
    vec2 weave = sin(6.283185 * c) * (1.0 - smoothstep(vec2(0.23), vec2(0.58), f));
    return 0.5 * (weave.x + weave.y);
}

float fpw_grain_at_ex(vec2 uv, vec2 dux, vec2 duy)
{
    vec2 p = uv * 1890.0, q = floor(p), st = fract(p);
    vec4 h = fract(sin(dot(q, vec2(37.0, 317.0)) + vec4(0.0, 37.0, 317.0, 354.0)) * 1642.76);
    vec2 t = st * st * (3.0 - 2.0 * st);
    vec2 fw = fpw_fw2(dux * 1890.0, duy * 1890.0);
    return (mix(mix(h.x, h.y, t.x), mix(h.z, h.w, t.x), t.y) - 0.5) *
        (1.0 - smoothstep(0.57, 1.9, length(fw)));
}

float fpw_join_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 d = b - a;
    return length(p - a - d * clamp(dot(p - a, d) / max(dot(d, d), 1.0e-12), 0.0, 1.0));
}

float fpw_rect(vec2 q, vec2 b, float r)
{
    vec2 z = abs(q) - b + r;
    return length(max(z, vec2(0.0))) + min(max(z.x, z.y), 0.0) - r;
}

float fpw_stroke_fw(float d, float width, float fw)
{
    float aa = max(0.05, 0.6 * fw);
    return 1.0 - smoothstep(width - aa, width + aa, abs(d));
}

float fpw_inside_fw(float d, float fw)
{
    float aa = max(0.06, 0.57 * fw);
    return 1.0 - smoothstep(-aa, aa, d);
}

// ---------- M90 Shotgun R3 finish (compute-safe core + fragment wrapper)

float fpw_shotgun_label_ink(vec2 p, float detailAA, float p_fw, float label, out float outline)
{
    // Distances measured in texels of the source decal. Keep the 2:1 emblem, dots
    // and five-character block registered to the same UVs across all poses.
    vec2 q = p - vec2(20.5, 460.5);
    float emblem = min(length(q - vec2(0.0, 2.5)) - 7.1, length(q + vec2(0.0, 4.4)) - 5.65);
    float art = min(abs(emblem) - 1.37, length(q + vec2(0.0, 1.2)) - 2.37);
    art = min(art, length(vec2(abs(q.x) - 4.0, q.y - 30.0)) - 1.23);
    vec2 g = q - vec2(0.0, 37.0);
    float textD = fpw_join_dist(vec2(abs(g.x + 10.0), g.y), vec2(1.76, -1.96), vec2(0.28, 1.96));
    textD = min(textD, abs(fpw_rect(g + vec2(5.0, 0.0), vec2(1.53, 1.92), 1.14)));
    textD = min(textD, min(fpw_join_dist(vec2(g.x, abs(g.y)), vec2(-1.48, 1.92), vec2(1.48, 1.92)),
                           fpw_join_dist(g, vec2(1.48, -1.92), vec2(-1.48, 1.92))));
    textD = min(textD, min(fpw_join_dist(g, vec2(3.42, -1.92), vec2(6.52, -1.92)),
                           fpw_join_dist(g, vec2(6.52, -1.92), vec2(4.48, 1.92))));
    textD = min(textD, abs(fpw_rect(g - vec2(10.0, -0.72), vec2(1.45, 1.2), 0.81)));
    textD = min(textD, min(fpw_join_dist(g, vec2(11.45, -0.31), vec2(11.45, 1.68)),
                           fpw_join_dist(g, vec2(11.45, 1.68), vec2(8.69, 1.95))));
    art = min(art, textD - 0.59);
    float printMask = 1.0 - smoothstep(-detailAA, detailAA, art);
    outline = 1.0 - smoothstep(1.09 - detailAA, 1.09 + detailAA, art);
    float fine = fpw_inside_fw(fpw_rect(q - vec2(0.0, 17.9), vec2(11.0, 4.0), 1.0), p_fw);

    // Trace the small lowercase inscription ("8-gauge" / "gauge" glyphs).
    vec2 z = (q - vec2(0.0, 17.42)) * vec2(1.0, 0.81);
    vec2 c = z;
    c.x = z.x < -6.0 ? z.x + 8.5 : (z.x < -2.0 ? z.x + 4.25 : z.x - 4.25);
    float bowl = abs(length(c) - 1.49);
    float stem = fpw_join_dist(c, vec2(1.47, -1.41), vec2(1.47, 1.42));
    float desc = min(fpw_join_dist(c, vec2(1.47, 1.32), vec2(1.31, 2.66)),
                     fpw_join_dist(c, vec2(1.31, 2.66), vec2(-1.0, 2.91)));
    float smallD = min(bowl, stem);
    if (z.x < -6.0 || z.x > 2.0)
        smallD = min(smallD, desc);
    if (abs(z.x) < 2.1)
        smallD = min(abs(length(vec2(z.x, max(z.y, 0.0))) - 1.39) + max(-1.33 - z.y, 0.0),
                     fpw_join_dist(z, vec2(1.39, -1.27), vec2(1.39, 1.55)));
    if (z.x > 6.24)
    {
        vec2 e = z - vec2(8.46, 0.0);
        smallD = min(max(abs(length(e) - 1.51), min(0.86 - abs(e.y - 0.68), e.x - 0.49)),
                     fpw_join_dist(e, vec2(-1.41, -0.14), vec2(1.47, -0.14)));
    }
    float micro = 1.0 - smoothstep(0.49 - 0.78 * detailAA, 0.49 + 0.78 * detailAA, smallD);
    float ink = mix(printMask, micro, fine) * label;
    outline = max(outline, fine * (1.0 - smoothstep(0.85, 1.46, smallD)));
    return ink;
}

float fpw_shotgun_height_at(vec2 p, vec2 uv, vec2 dux, vec2 duy,
                            float p_fw, float py_fw, float win_fw,
                            float detailAA, float metal, float pad, float aqua)
{
    float d = fpw_rect(p - vec2(20.5, 453.5), vec2(18.45, 54.5), 8.0);
    float label = fpw_inside_fw(d, p_fw);
    float lip = fpw_stroke_fw(d + 0.68, 0.43, p_fw);
    float border = fpw_stroke_fw(d - 1.0, 0.61, p_fw);
    float ink = 0.0;
    if (label > 0.001)
    {
        float unused_outline;
        ink = fpw_shotgun_label_ink(p, detailAA, p_fw, label, unused_outline);
    }
    float strip = fpw_inside_fw(fpw_rect(p - vec2(254.0, 14.0), vec2(254.0, 13.0), 1.0), p_fw);
    float line = fpw_stroke_fw(abs(p.y - 14.0) - 10.1, 0.32, py_fw) * strip;
    float panel = fpw_rect(p - vec2(201.0, 66.0), vec2(74.0, 28.0), 3.0);
    float socket = fpw_rect(p - vec2(384.5, 214.5), vec2(36.5, 9.5), 7.0);
    float chamfer = fpw_stroke_fw(socket - 1.37, 0.4, p_fw);
    float cut = max(fpw_stroke_fw(panel + 0.91, 0.37, p_fw), fpw_stroke_fw(socket - 0.35, 0.41, p_fw));
    float plate = fpw_inside_fw(panel, p_fw) * (1.0 - label);
    float grain = fpw_grain_at_ex(uv, dux, duy);
    float brush = fpw_grain_at_ex(uv * vec2(0.097, 0.64), dux * vec2(0.097, 0.64), duy * vec2(0.097, 0.64)) * 0.66
                + fpw_grain_at_ex(uv * vec2(0.28, 1.07), dux * vec2(0.28, 1.07), duy * vec2(0.28, 1.07)) * 0.34;
    float scuff = fpw_grain_at_ex((uv + uv.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44),
                                  (dux + dux.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44),
                                  (duy + duy.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44));
    vec2 gl = (p - vec2(13.45, 101.7)) / vec2(6.25, 2.52);
    float windowMask = fpw_inside_fw(fpw_rect(gl, vec2(1.0), 0.14), win_fw);
    vec2 span = clamp(gl, -1.0, 1.0);
    float dome = windowMask * max(0.0, 1.0 - span.x * span.x) * max(0.0, 1.0 - span.y * span.y);

    return 0.000037 * label + 0.000019 * lip - 0.000041 * border - 0.000008 * ink
         + 0.000034 * line + 0.000073 * chamfer - 0.000066 * cut
         + 0.000013 * scuff * plate + 0.000019 * brush * metal + 0.000005 * grain * (1.0 + pad)
         + 0.000091 * dome * aqua;
}

// M90 Shotgun R3 finish (exact port of shotgun-finish/finish.glsl; compute-safe).
// b0: stage0 sRGB base texel, b2: stage2 multipurpose (steel = b2.r),
// orm_tex: (ao, rough_in, wear_in, _).
void fpw_apply_shotgun_ex(vec2 uv, vec2 dux, vec2 duy, vec3 dpx, vec3 dpy,
                          vec4 b0, vec4 b2, vec4 orm_tex,
                          vec3 face_n, vec3 mapped_n,
                          out vec3 out_diffuse, out vec3 out_emission, out vec3 out_shaded,
                          out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 p = fract(uv) * 512.0;
    vec2 dp_x = dux * 512.0;
    vec2 dp_y = duy * 512.0;
    float p_fw = fpw_sdf_fw(dp_x, dp_y);
    float py_fw = fpw_fw1(dp_x.y, dp_y.y);
    float win_fw = fpw_sdf_fw(dp_x / vec2(6.25, 2.52), dp_y / vec2(6.25, 2.52));

    vec3 normal = face_n;
    vec3 mapped = mapped_n;
    vec4 base = b0;
    float grain = fpw_grain_at_ex(uv, dux, duy);
    // Directional grain stays in UV space and fades with pixel footprint.
    float brush = fpw_grain_at_ex(uv * vec2(0.097, 0.64), dux * vec2(0.097, 0.64), duy * vec2(0.097, 0.64)) * 0.66
                + fpw_grain_at_ex(uv * vec2(0.28, 1.07), dux * vec2(0.28, 1.07), duy * vec2(0.28, 1.07)) * 0.34;
    float wipe = fpw_grain_at_ex(uv * vec2(0.026, 0.049), dux * vec2(0.026, 0.049), duy * vec2(0.026, 0.049));
    float ao = orm_tex.r;
    float steel = b2.r;
    float wear = smoothstep(0.015, 0.49, orm_tex.b);
    float pad = fpw_inside_fw(fpw_rect(p - vec2(415.0, 458.0), vec2(86.0, 51.0), 14.0), p_fw);
    float cap = fpw_inside_fw(fpw_rect(p - vec2(199.0, 65.0), vec2(75.0, 27.0), 2.0), p_fw);
    float strip = fpw_inside_fw(fpw_rect(p - vec2(254.0, 14.0), vec2(254.0, 13.0), 1.0), p_fw);
    float aqua = smoothstep(0.09, 0.29, base.b - base.r) * smoothstep(0.22, 0.46, base.g);
    // Both cyan islands are solid color. Taper the tint under a quiet clear edge.
    vec2 gl = (p - vec2(13.45, 101.7)) / vec2(6.25, 2.52);
    float windowMask = fpw_inside_fw(fpw_rect(gl, vec2(1.0), 0.14), win_fw);
    vec2 span = clamp(gl, -1.0, 1.0);
    float dome = windowMask * max(0.0, 1.0 - span.x * span.x) * max(0.0, 1.0 - span.y * span.y);
    float glint = exp(-22.0 * pow(abs(span.y + 0.38 + 0.18 * span.x), 2.0)) * windowMask;
    float amber = fpw_inside_fw(length(p - vec2(285.0, 427.0)) - 8.0, p_fw) * smoothstep(0.08, 0.42, base.r - base.b);

    // Follow the original painted label, with separate satin ink and rim.
    float d = fpw_rect(p - vec2(20.5, 453.5), vec2(18.45, 54.5), 8.0);
    float label = fpw_inside_fw(d, p_fw);
    float detailAA = clamp(0.49 * length(fpw_fw2(dp_x, dp_y)), 0.135, 2.0);
    float outline = 0.0;
    float ink = 0.0;
    if (label > 0.001)
        ink = fpw_shotgun_label_ink(p, detailAA, p_fw, label, outline);

    vec2 q = p - vec2(20.5, 460.5);
    float stain = 1.0 - 0.46 * exp(-dot((q + vec2(0.0, 33.0)) / vec2(7.2, 10.5),
                                        (q + vec2(0.0, 33.0)) / vec2(7.2, 10.5)));
    vec3 paper = vec3(0.717, 0.717, 0.70) * stain * (1.0 + 0.019 * grain + 0.044 * wipe);
    paper = mix(paper, vec3(0.89), outline);
    paper = mix(paper, vec3(0.093, 0.084, 0.074), ink);
    base.rgb = mix(base.rgb, paper, label);

    ao = mix(ao, 1.0, label);
    float lip = fpw_stroke_fw(d + 0.68, 0.43, p_fw);
    float border = fpw_stroke_fw(d - 1.0, 0.61, p_fw);
    float line = fpw_stroke_fw(abs(p.y - 14.0) - 10.1, 0.32, py_fw) * strip;
    // Trace the boundaries of the existing darker glaze and inset on the atlas.
    float panel = fpw_rect(p - vec2(201.0, 66.0), vec2(74.0, 28.0), 3.0);
    float socket = fpw_rect(p - vec2(384.5, 214.5), vec2(36.5, 9.5), 7.0);
    float chamfer = fpw_stroke_fw(socket - 1.37, 0.4, p_fw);
    float cut = max(fpw_stroke_fw(panel + 0.91, 0.37, p_fw), fpw_stroke_fw(socket - 0.35, 0.41, p_fw));
    float bevel = 1.0 - smoothstep(0.0, 2.4, abs(panel + 1.08));
    float rub = bevel * smoothstep(-0.16, 0.255, 0.73 * wipe + 0.43 * fpw_grain_at_ex(uv * 0.17, dux * 0.17, duy * 0.17));
    float edge = clamp(0.26 * rub + 0.77 * wear + 0.86 * lip + 0.47 * line + 0.72 * chamfer, 0.0, 1.0);
    float metal = clamp(0.09 + 0.68 * steel + 0.33 * cap + 0.12 * strip + 0.62 * edge, 0.0, 1.0);
    metal *= 1.0 - 0.94 * max(pad, label);
    // The light stripe and the adjacent gradient are painted into the source.
    float crown = fpw_inside_fw(fpw_rect(p - vec2(400.0, 88.0), vec2(89.0, 10.0), 1.0), p_fw);
    float side = fpw_inside_fw(fpw_rect(p - vec2(327.0, 239.0), vec2(156.0, 17.0), 1.0), p_fw);
    float slope = max(crown, side);
    float pigment = smoothstep(0.16, 0.55, base.g) * slope;
    float black = max(pad, fpw_inside_fw(fpw_rect(p - vec2(412.0, 468.0), vec2(92.0, 60.0), 11.0), p_fw));
    black = max(black, fpw_inside_fw(fpw_rect(p - vec2(105.0, 455.0), vec2(54.0, 54.0), 6.0), p_fw));
    float trim = fpw_inside_fw(fpw_rect(p - vec2(259.0, 199.0), vec2(143.0, 53.0), 5.0), p_fw) *
                 (1.0 - smoothstep(0.19, 0.37, base.g)) * (1.0 - aqua);
    metal = mix(metal, 0.335 + 0.14 * wear, pigment);
    metal = mix(metal, 0.09, black);

    vec3 color = pow(max(base.rgb, vec3(0.0)), vec3(2.2));
    color *= 1.0 - 0.67 * pigment;
    color *= 1.0 - 0.416 * label;
    vec3 diff = (color * (1.01 - 0.18 * metal) + 0.002) * ao * (1.0 - 0.39 * border - 0.29 * cut);
    diff *= 1.0 + 0.066 * wipe + 0.045 * brush - 0.095 * pad - 0.13 * ink;
    diff += vec3(0.013, 0.016, 0.019) * edge * ao;
    vec3 cold = vec3(0.70, 0.85, 1.0);
    vec3 spec = mix(vec3(0.009, 0.011, 0.013), cold * 0.194, metal * metal) * ao;
    spec += cold * (0.066 * edge + 0.009 * label) * ao;
    vec3 graz = mix(vec3(0.076, 0.098, 0.125), cold * 0.89, metal) * ao;
    diff *= 1.0 - 0.29 * black - 0.35 * trim;
    diff *= vec3(1.0) + vec3(-0.19, -0.07, 0.03) * metal;
    diff *= 1.0 - 0.66 * aqua;
    spec *= 1.0 - 0.63 * black;
    graz *= 1.0 - 0.55 * black;
    spec = mix(spec, vec3(0.023, 0.026, 0.028) * (1.0 - 0.62 * ink), label);
    spec += vec3(0.003) * label + vec3(0.031, 0.047, 0.058) * aqua;
    vec3 em = vec3(0.005, 0.28, 0.54) * aqua * (0.055 + 0.52 * dome + 0.28 * glint + 0.035 * span.x)
            + vec3(0.27, 0.074, 0.013) * amber;

    float rough = 0.485 + 0.76 * (orm_tex.g - 0.47) - 0.092 * metal + 0.132 * brush + 0.095 * wipe;
    float plate = fpw_inside_fw(panel, p_fw) * (1.0 - label);
    float scuff = fpw_grain_at_ex((uv + uv.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44),
                                  (dux + dux.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44),
                                  (duy + duy.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44));
    float patina = fpw_grain_at_ex(uv * 0.014, dux * 0.014, duy * 0.014);
    rough = mix(rough, 0.424 + 0.055 * patina + 0.073 * scuff + 0.04 * brush - 0.053 * rub, plate);
    diff *= 1.0 + plate * (0.125 * scuff + 0.08 * patina);
    diff += vec3(0.015, 0.019, 0.023) * rub;
    rough = mix(rough, 0.626 + 0.04 * grain, max(trim, pad));
    rough = mix(rough, 0.697 + 0.049 * ink + 0.015 * grain, label);
    rough = mix(rough, 0.362 + 0.052 * wipe + 0.074 * brush, pigment);
    rough = mix(rough, 0.71 + 0.025 * grain, black);
    rough = mix(rough, 0.23, max(aqua, amber));
    rough = clamp(rough - 0.075 * edge + 0.035 * border, 0.22, 0.76);

    float h0 = 0.000037 * label + 0.000019 * lip - 0.000041 * border - 0.000008 * ink
             + 0.000034 * line + 0.000073 * chamfer - 0.000066 * cut
             + 0.000013 * scuff * plate + 0.000019 * brush * metal + 0.000005 * grain * (1.0 + pad)
             + 0.000091 * dome * aqua;
    float hx = fpw_shotgun_height_at(p + dp_x, uv + dux, dux, duy, p_fw, py_fw, win_fw, detailAA, metal, pad, aqua);
    float hy = fpw_shotgun_height_at(p + dp_y, uv + duy, dux, duy, p_fw, py_fw, win_fw, detailAA, metal, pad, aqua);
    mapped = normalize(mix(mapped, normal, max(0.53 * slope, 0.92 * label)));
    mapped = fpw_bump_slope(mapped, hx - h0, hy - h0, dpx, dpy);

    // Matte paint stays diffuse even on a reflective backing.
    graz = mix(graz, vec3(0.155, 0.161, 0.168) * (1.0 - 0.64 * ink), label);
    spec = mix(spec, vec3(0.019, 0.019, 0.02) * (1.0 - 0.64 * ink), label);

    out_diffuse = max(diff, vec3(0.0));
    out_emission = max(em, vec3(0.0));
    out_shaded = normalize(mix(normal, mapped, 0.87));
    out_roughness = clamp(rough, 0.085, 0.94);
    out_f0 = clamp(spec, 0.0, 1.0);
    out_f90 = clamp(graz, 0.0, 1.0);
}

// ---------- M6D Pistol R24b finish (compute-safe core + fragment wrapper)

float fpw_pistol_stripe_h(vec2 p, float p_fw)
{
    float hole = length(p - vec2(203.4, 29.1));
    return 0.000057 * fpw_stroke_fw(hole - 3.4, 0.34, p_fw) -
           0.000086 * fpw_inside_fw(hole - 3.0, p_fw);
}

float fpw_pistol_cap_h(vec2 p, vec2 uv, vec2 dux, vec2 duy, float p_fw, float py_fw)
{
    float edge = fpw_stroke_fw(p.y - 433.0, 0.54, py_fw);
    float cut = fpw_rect(p - vec2(372.66, 475.42), vec2(15.35, 8.23), 2.2);
    float pocket = fpw_inside_fw(cut, p_fw);
    float channel = fpw_stroke_fw(cut, 0.42, p_fw);
    vec2 disk = vec2(abs(p.x - 373.96) - 11.65, p.y - 416.95);
    float bore = 1.0 - smoothstep(3.96, 4.62, length(disk));
    float grain = fpw_grain_at_ex(uv, dux, duy);
    return -0.000085 * pocket - 0.000035 * channel - 0.000024 * edge - 0.000071 * bore + 0.000005 * grain;
}

float fpw_pistol_knurl_h(vec2 p, float py_fw, float attenuation)
{
    float z = (p.y - 155.0) / 20.0;
    float band = smoothstep(0.19, 0.28, z) * (1.0 - smoothstep(0.72, 0.81, z));
    float phase = (p.x - 155.3) * (20.0 / 118.0);
    float ridge = cos(phase * 6.2831853) * attenuation;
    float rim = fpw_stroke_fw(p.y - 172.7, 0.65, py_fw) + 0.58 * fpw_stroke_fw(p.y - 157.3, 0.49, py_fw);
    float cut = fpw_stroke_fw(p.y - 170.8, 0.36, py_fw) + 0.6 * fpw_stroke_fw(p.y - 159.25, 0.36, py_fw);
    return 0.000022 * ridge * band + 0.000030 * rim - 0.000045 * cut;
}

float fpw_pistol_amber_h(vec2 p)
{
    float radius = length((p - vec2(445.66, 497.72)) / 6.12);
    float lip = smoothstep(0.77, 0.965, radius);
    return -0.000125 * (1.0 - lip);
}

// M6D Pistol R24b finish (physically pure real-time PT port of study24/edge/finish.glsl; compute-safe).
// Zero baked cubemap-in-emission hacks: emission is strictly physical (amber tritium sights
// and subtle red firing-pin block), while real GGX F0/F90/roughness let the path tracer
// reflect the actual sky, ground, plasma, and indoor lights.
void fpw_apply_pistol_ex(bool is_dark, vec2 uv, vec2 dux, vec2 duy, vec3 dpx, vec3 dpy,
                         vec4 b0, vec3 soft_b0, vec4 orm_tex,
                         vec3 face_n, vec3 mapped_n,
                         out vec3 out_diffuse, out vec3 out_emission, out vec3 out_shaded,
                         out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 p = fract(uv) * 512.0;
    vec2 dp_x = dux * 512.0;
    vec2 dp_y = duy * 512.0;
    float p_fw = fpw_sdf_fw(dp_x, dp_y);
    float px_fw = fpw_fw1(dp_x.x, dp_y.x);
    float py_fw = fpw_fw1(dp_x.y, dp_y.y);

    vec3 n = face_n;
    vec3 mapped = mapped_n;
    float ao = orm_tex.r;
    float wear = orm_tex.b;
    float grain = fpw_grain_at_ex(uv, dux, duy);
    vec3 clean = mix(b0.rgb, soft_b0, 0.61);
    float y = dot(clean, vec3(0.26, 0.63, 0.11));
    float grip = fpw_inside_fw(fpw_rect(p - vec2(133.0, 395.0), vec2(81.0, 60.0), 7.0), p_fw);
    float dark = is_dark ? 1.0 : 0.0;
    const mat2 rot45 = mat2(0.707, 0.707, -0.707, 0.707);
    float weave = fpw_fiber_ex(rot45 * uv, rot45 * dux, rot45 * duy);
    vec3 paint = pow(max(clean, vec3(0.0)), vec3(2.2));

    vec3 em = vec3(0.0);
    vec3 diff = (paint * vec3(0.82, 0.88, 0.96) + vec3(0.002, 0.0024, 0.003)) * ao *
                (1.0 - 0.16 * dark + 0.065 * grip * weave);
    vec3 spec = vec3(0.013, 0.014, 0.016) * ao * (1.0 + 1.75 * wear - 0.32 * grip);
    vec3 graz = vec3(0.16, 0.18, 0.20) * ao;
    float rough = 0.52 + 0.067 * dark + 0.12 * grip + 0.039 * grain - 0.065 * wear;
    mapped = normalize(mix(n, mapped, 0.46));

    bool flutes = p.x > 65.8 && p.x < 153.0 && p.y >= 62.0 && p.y < 112.6;
    bool stripe = p.x > 173.5 && p.x < 205.5 && p.y < 76.0;
    bool cap = p.x > 315.5 && p.x < 427.0 && p.y > 404.0;
    bool nose = p.x > 422.0 && p.y > 300.0;
    bool bridge = p.x > 63.0 && p.x < 293.0 && p.y < 62.0 && !stripe;
    bool amber = nose && p.x < 458.0 && p.x > 433.0 && p.y > 485.0;

    if (nose || bridge)
    {
        // Satin off-white anodized slide with rare exposed metallic chips.
        // Live Halo UVs are in [0, 1]; low-y dark triangular insert is darkened by shade.
        float chip = smoothstep(0.54, 0.94, wear);
        float detail = dot(b0.rgb - soft_b0, vec3(0.25, 0.60, 0.15));
        float pigment = clamp(0.518 + 0.176 * (y - 0.62) + 0.046 * detail + 0.011 * grain, 0.18, 0.73);
        pigment *= 1.0 - 0.062 * smoothstep(0.13, 0.52, abs(p.y - 407.0) / 110.0) * float(nose);
        float pocket = fpw_inside_fw(length(p - vec2(203.3, 29.0)) - 4.4, p_fw);
        pigment *= 1.0 - 0.75 * pocket;
        float shade = smoothstep(0.065, 0.47, y);
        float notch = 1.0 - shade;
        diff = mix(vec3(0.023, 0.025, 0.030), vec3(1.015, 0.96, 1.139) * pigment, shade) * (0.84 + 0.16 * ao);
        // Physical satin anodized metal / clearcoat F0 & F90 so real-time PT reflects real sky/ground/lights.
        spec = mix(vec3(0.048, 0.052, 0.058), vec3(0.18, 0.19, 0.21), chip) * (0.86 + 0.14 * ao);
        graz = vec3(0.58, 0.60, 0.64) * (0.86 + 0.14 * ao);
        spec *= 1.0 - 0.73 * notch;
        graz *= 1.0 - 0.58 * notch;
        rough = clamp(0.40 + 0.04 * grain - 0.06 * chip + 0.18 * notch, 0.30, 0.68);
        mapped = normalize(mix(n, mapped, 0.16));
    }

    if (stripe)
    {
        float hole = length(p - vec2(203.4, 29.1));
        diff = (0.024 + 0.29 * y * y) * vec3(0.85, 0.89, 1.15) * ao;
        diff *= 1.0 - 0.94 * fpw_inside_fw(hole - 3.1, p_fw);
        diff += 0.087 * fpw_stroke_fw(hole - 3.6, 0.37, p_fw);
        float h0 = 0.000057 * fpw_stroke_fw(hole - 3.4, 0.34, p_fw) -
                   0.000086 * fpw_inside_fw(hole - 3.0, p_fw);
        float hx = fpw_pistol_stripe_h(p + dp_x, p_fw);
        float hy = fpw_pistol_stripe_h(p + dp_y, p_fw);
        mapped = fpw_bump_slope(mapped, hx - h0, hy - h0, dpx, dpy);
        spec = vec3(0.028, 0.031, 0.036) * ao;
        graz = vec3(0.28, 0.30, 0.34) * ao;
        rough = 0.48 - 0.055 * wear;
    }

    if (flutes)
    {
        float u = mod(p.x - 76.0 + 6.5, 13.0) - 6.5;
        float gap = abs(u);
        float cavity = (1.0 - smoothstep(1.5, 3.48, gap)) * smoothstep(64.0, 71.0, p.y) *
                       (1.0 - smoothstep(104.0, 110.0, p.y));
        float lip = fpw_stroke_fw(gap - 3.56, 0.46, px_fw) * (1.0 - smoothstep(104.0, 110.0, p.y)) *
                    smoothstep(64.0, 71.0, p.y);
        float edgeFall = smoothstep(65.0, 71.0, p.y) * (1.0 - smoothstep(103.0, 110.0, p.y));
        float scuff = clamp(0.70 + 0.47 * grain + 0.23 * wear, 0.0, 1.0);
        float catchLight = fpw_stroke_fw(u + 3.45, 0.51, px_fw) * edgeFall * scuff;
        float low = fpw_stroke_fw(u - 2.04, 0.85, px_fw) * edgeFall;
        float upper = 1.0 - smoothstep(69.0, 105.0, p.y);
        float wall = exp(-0.578 * (u + 2.85) * (u + 2.85)) * edgeFall;
        float heel = exp(-0.45 * (u - 3.23) * (u - 3.23)) * edgeFall;
        float depth = 1.0 - 0.78 * cavity - 0.35 * low - 0.21 * heel;
        diff = vec3(1.0, 0.90, 1.03) * (0.078 + 0.093 * upper + 0.028 * lip + 0.008 * grain) * max(0.12, depth);
        diff += vec3(0.073, 0.084, 0.101) * (catchLight + 0.87 * wall);
        spec = vec3(0.024, 0.027, 0.032) * (1.0 + 1.32 * lip - 0.84 * cavity) +
               vec3(0.058, 0.061, 0.073) * lip * scuff;
        graz = vec3(0.28, 0.31, 0.36) * (1.0 - 0.75 * cavity);
        mapped = n;
        rough = 0.48 + 0.14 * cavity - 0.076 * lip;
    }

    if (cap)
    {
        // Rear graphite panel with superellipse curved arch inset & bore sockets.
        vec2 q = vec2(abs(p.x - 372.66), p.y);
        float upper = 1.0 - smoothstep(431.1, 434.5, p.y);
        float edge = fpw_stroke_fw(p.y - 433.0, 0.54, py_fw);
        vec2 axis = vec2(q.x / 33.2592, max(474.8 - q.y, 0.0) / 31.6192);
        float sd = 33.2592 * (pow(pow(max(axis.x, 1.0e-6), 2.13) + pow(max(axis.y, 1.0e-6), 2.13), 1.0 / 2.13) - 1.0);
        float sd_fw = fpw_sdf_fw(dp_x, dp_y * (33.2592 / 31.6192));
        float width = max(0.15, 0.58 * sd_fw);
        float recessed = 1.0 - smoothstep(-width, width, sd);
        float shadow = 1.0 - smoothstep(0.10, 1.5, abs(sd + 0.12));
        float roll = exp(-1.65 * (sd - 0.69) * (sd - 0.69));
        float cut = fpw_rect(p - vec2(372.66, 475.42), vec2(15.35, 8.23), 2.2);
        float pocket = fpw_inside_fw(cut, p_fw);
        float channel = fpw_stroke_fw(cut, 0.42, p_fw);
        float rim = fpw_stroke_fw(cut - 0.85, 0.31, p_fw) * smoothstep(469.0, 484.0, p.y);
        vec2 disk = vec2(abs(p.x - 373.96) - 11.65, p.y - 416.95);
        float radius = length(disk);
        float bore = 1.0 - smoothstep(3.96, 4.62, radius);
        float occ = (1.0 - (0.34 + 0.35 * recessed) * shadow) *
                    (1.0 - 0.39 * pocket - 0.36 * channel) *
                    (1.0 - 0.7 * edge) * (1.0 - 0.75 * bore);
        vec3 graphite = mix(vec3(0.032, 0.032, 0.040), vec3(0.117, 0.121, 0.151), upper);
        float enamel = 1.0 + 0.047 * grain + 0.024 * fpw_grain_at_ex(uv * 0.22, dux * 0.22, duy * 0.22);
        diff = graphite * occ * enamel + vec3(0.022, 0.024, 0.028) * (rim + 0.45 * roll);
        spec = vec3(0.030, 0.033, 0.040) * occ + vec3(0.024) * rim;
        graz = vec3(0.26, 0.28, 0.34) * occ;
        rough = 0.485 + 0.06 * recessed + 0.032 * grain - 0.05 * rim;
        float h0 = -0.000085 * pocket - 0.000035 * channel - 0.000024 * edge - 0.000071 * bore + 0.000005 * grain;
        float hx = fpw_pistol_cap_h(p + dp_x, uv + dux, dux, duy, p_fw, py_fw);
        float hy = fpw_pistol_cap_h(p + dp_y, uv + duy, dux, duy, p_fw, py_fw);
        mapped = fpw_bump_slope(n, hx - h0, hy - h0, dpx, dpy);
    }

    if (!is_dark && p.x > 154.0 && p.x < 274.0 && p.y > 154.0 && p.y < 176.0)
    {
        // Knurled stainless barrel ring with anisotropic ridge bump & crisp metallic sheen.
        float z = (p.y - 155.0) / 20.0;
        float band = smoothstep(0.19, 0.28, z) * (1.0 - smoothstep(0.72, 0.81, z));
        float phase = (p.x - 155.3) * (20.0 / 118.0);
        float attenuation = 1.0 - smoothstep(0.32, 0.95, px_fw * (20.0 / 118.0));
        float ridge = cos(phase * 6.2831853) * attenuation;
        float bright = smoothstep(0.13, 0.58, b0.r);
        float rim = fpw_stroke_fw(p.y - 172.7, 0.65, py_fw) + 0.58 * fpw_stroke_fw(p.y - 157.3, 0.49, py_fw);
        float cut = fpw_stroke_fw(p.y - 170.8, 0.36, py_fw) + 0.6 * fpw_stroke_fw(p.y - 159.25, 0.36, py_fw);
        float finish = 0.041 + 0.036 * ridge * band + 0.027 * bright + 0.111 * rim;
        diff = vec3(0.84, 0.93, 1.05) * finish * (1.0 - 0.53 * cut);
        spec = vec3(0.18, 0.20, 0.24) * (0.85 + 0.66 * rim + 0.22 * ridge * band) * (1.0 - 0.50 * cut);
        graz = vec3(0.72, 0.76, 0.84) * (1.0 - 0.40 * cut);
        rough = 0.38 - 0.105 * rim - 0.04 * ridge * band;
        float h0 = 0.000022 * ridge * band + 0.000030 * rim - 0.000045 * cut;
        float hx = fpw_pistol_knurl_h(p + dp_x, py_fw, attenuation);
        float hy = fpw_pistol_knurl_h(p + dp_y, py_fw, attenuation);
        mapped = fpw_bump_slope(n, hx - h0, hy - h0, dpx, dpy);
    }

    if (p.x > 205.6 && p.x < 351.8 && p.y >= 62.0 && p.y < 112.6)
    {
        float bevel = 1.0 - smoothstep(62.0, 81.0, p.y);
        diff = mix(diff, vec3(0.134, 0.106, 0.112) * (0.88 + 0.15 * y + 0.02 * grain), bevel);
        spec = mix(spec, vec3(0.032), bevel);
        rough = mix(rough, 0.52, bevel);
    }

    if (p.x > 293.0 && p.x < 350.0 && p.y < 24.0)
    {
        diff = vec3(0.026, 0.025, 0.030);
        spec = vec3(0.016);
        graz = vec3(0.14);
        rough = 0.59;
        mapped = n;
    }

    if (amber)
    {
        // Recessed glowing amber rear tritium night-sight dots.
        vec2 d = (p - vec2(445.66, 497.72)) / 6.12;
        float radius = length(d);
        float lip = smoothstep(0.77, 0.965, radius);
        float fall = smoothstep(-0.75, 0.69, d.y - 0.28 * d.x);
        float wall = smoothstep(0.04, 0.52, d.y) * lip;
        float under = (1.0 - 0.9 * lip) * (0.34 + 0.78 * fall);
        diff = vec3(0.31, 0.128, 0.019) * under;
        em = vec3(0.68, 0.30, 0.036) * under + vec3(0.08, 0.044, 0.01) * wall;
        spec = vec3(0.005, 0.004, 0.003);
        graz = vec3(0.06);
        rough = 0.62;
        float h0 = -0.000125 * (1.0 - lip);
        float hx = fpw_pistol_amber_h(p + dp_x);
        float hy = fpw_pistol_amber_h(p + dp_y);
        mapped = fpw_bump_slope(n, hx - h0, hy - h0, dpx, dpy);
    }

    float red = smoothstep(0.05, 0.4, clean.r - clean.b);
    if (red > 0.0 && !amber && !bridge && !nose)
    {
        diff = mix(diff, vec3(0.116, 0.004, 0.002) * ao, red);
        em += vec3(0.038, 0.0006, 0.0004) * red;
    }

    if (p.x > 47.9 && p.x < 61.5 && p.y > 334.7 && p.y < 360.0)
    {
        // Red firing-pin indicator block.
        vec2 u = (p - vec2(54.69, 347.5)) / vec2(4.57, 11.55);
        float sideFall = 1.0 - smoothstep(0.84, 1.16, abs(u.x));
        float band = smoothstep(-0.98, -0.87, u.y) * (1.0 - smoothstep(0.61, 1.0, u.y));
        float fill = sideFall * band * (1.0 - 0.26 * u.x);
        diff = vec3(0.135, 0.007, 0.004) * fill + vec3(0.008, 0.005, 0.005);
        spec = vec3(0.016, 0.012, 0.011);
        graz = vec3(0.086, 0.072, 0.070);
        em = vec3(0.036, 0.0018, 0.0009) * fill;
        rough = 0.48 + 0.09 * (1.0 - fill);
        mapped = n;
    }

    out_diffuse = max(diff, vec3(0.0));
    out_emission = max(em, vec3(0.0));
    out_shaded = normalize(mapped);
    out_roughness = clamp(rough, 0.085, 0.94);
    out_f0 = clamp(spec, 0.0, 1.0);
    out_f90 = clamp(graz, 0.0, 1.0);
}

// ---------- Cyborg FP knitted backing + raised rubber pads glove finish (compute-safe core)

float fpw_glove_rib(vec2 cell, vec2 attenuation)
{
    vec2 stitch = cos(6.283185 * (cell + vec2(0.17, 0.15) * sin(3.14159265 * cell.yx))) * attenuation;
    return 0.46 * stitch.x + 0.54 * stitch.y;
}

void fpw_apply_glove_rubber_ex(vec2 uv, vec2 dux, vec2 duy, vec3 dpx, vec3 dpy, vec2 dseam_dxy,
                               vec4 b0, vec3 soft_b0, vec3 orig_diffuse, vec3 face_n,
                               out vec3 out_diffuse, out vec3 out_shaded,
                               out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 clean = clamp(b0.rgb + 0.65 * (b0.rgb - soft_b0), 0.0, 1.0);
    float y = dot(clean, vec3(0.25, 0.60, 0.15));
    float grain = fpw_grain_at_ex(uv, dux, duy);
    float seam = dot(b0.rgb - soft_b0, vec3(0.25, 0.60, 0.15));
    float ridge = smoothstep(0.02, 0.16, seam);
    vec2 p = fract(uv) * 512.0;
    vec2 dp_x = dux * 512.0;
    vec2 dp_y = duy * 512.0;

    // Knitted dark backing, raised rubber pads, and highlights on the folds.
    // Filter the two angled rows separately so distant fibers converge to gray.
    const mat2 rot_g = mat2(0.83, -0.56, 0.56, 0.83);
    const vec2 sc_g = vec2(1.031, 0.86);
    vec2 cell = (rot_g * p) * sc_g;
    vec2 dcell_x = (rot_g * dp_x) * sc_g;
    vec2 dcell_y = (rot_g * dp_y) * sc_g;
    vec2 attenuation = 1.0 - smoothstep(vec2(0.18), vec2(0.53), fpw_fw2(dcell_x, dcell_y));
    float rib = fpw_glove_rib(cell, attenuation);
    float fuzz = fpw_grain_at_ex(uv * 0.27, dux * 0.27, duy * 0.27);
    float rubberPad = smoothstep(0.095, 0.27, y + 0.025 * fuzz);
    vec3 charcoal = mix(vec3(0.011, 0.015, 0.021), vec3(0.075, 0.086, 0.096), smoothstep(0.0, 0.35, y));
    vec3 dye = charcoal + 0.42 * max(orig_diffuse, vec3(0.0)) + 0.12 * clean * clean;
    float micro = mix(rib, 0.53 * grain, rubberPad);

    float rib_x = fpw_glove_rib(cell + dcell_x, attenuation);
    float rib_y = fpw_glove_rib(cell + dcell_y, attenuation);
    float grain_x = fpw_grain_at_ex(uv + dux, dux, duy);
    float grain_y = fpw_grain_at_ex(uv + duy, dux, duy);
    float fuzz_x = fpw_grain_at_ex((uv + dux) * 0.27, dux * 0.27, duy * 0.27);
    float fuzz_y = fpw_grain_at_ex((uv + duy) * 0.27, dux * 0.27, duy * 0.27);
    float micro_x = mix(rib_x, 0.53 * grain_x, rubberPad);
    float micro_y = mix(rib_y, 0.53 * grain_y, rubberPad);
    float dh_dx = 0.00049 * dseam_dxy.x + 0.000025 * (micro_x - micro) + 0.000023 * (fuzz_x - fuzz);
    float dh_dy = 0.00049 * dseam_dxy.y + 0.000025 * (micro_y - micro) + 0.000023 * (fuzz_y - fuzz);

    out_diffuse = max(dye * (1.0 + 0.18 * micro + 0.205 * fuzz + 0.20 * ridge + 0.065 * grain), vec3(0.0));
    out_f0 = mix(vec3(0.014, 0.018, 0.022), vec3(0.027, 0.029, 0.033), rubberPad);
    out_f90 = mix(vec3(0.21, 0.27, 0.32), vec3(0.13, 0.15, 0.18), rubberPad);
    out_shaded = fpw_bump_slope(face_n, dh_dx, dh_dy, dpx, dpy);
    out_roughness = clamp(0.707 - 0.124 * rubberPad - 0.079 * ridge + 0.044 * fuzz, 0.085, 0.94);
}

#ifndef FPW_COMPUTE_SAFE
// ---------- Fragment-shader compatibility wrappers (material_draw.frag)

vec3 fpw_bump_height(vec3 n, float h, vec3 world_pos)
{
    return fpw_bump_slope(n, dFdx(h), dFdy(h), dFdx(world_pos), dFdy(world_pos));
}

float fpw_fiber(vec2 uv)
{
    return fpw_fiber_ex(uv, dFdx(uv), dFdy(uv));
}

float fpw_grain_at(vec2 uv)
{
    return fpw_grain_at_ex(uv, dFdx(uv), dFdy(uv));
}

float fpw_stroke(float d, float width)
{
    return fpw_stroke_fw(d, width, fwidth(d));
}

float fpw_inside(float d)
{
    return fpw_inside_fw(d, fwidth(d));
}

void fpw_apply_shotgun(vec2 uv, vec4 b0, vec4 b2, vec4 orm_tex,
                       vec3 face_n, vec3 mapped_n, vec3 world_pos,
                       out vec3 out_diffuse, out vec3 out_emission, out vec3 out_shaded,
                       out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    fpw_apply_shotgun_ex(uv, dFdx(uv), dFdy(uv), dFdx(world_pos), dFdy(world_pos),
        b0, b2, orm_tex, face_n, mapped_n,
        out_diffuse, out_emission, out_shaded, out_roughness, out_f0, out_f90);
}

void fpw_apply_pistol(bool is_dark, vec2 uv, vec4 b0, vec3 soft_b0, vec4 orm_tex,
                      vec3 face_n, vec3 mapped_n, vec3 world_pos,
                      out vec3 out_diffuse, out vec3 out_emission, out vec3 out_shaded,
                      out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    fpw_apply_pistol_ex(is_dark, uv, dFdx(uv), dFdy(uv), dFdx(world_pos), dFdy(world_pos),
        b0, soft_b0, orm_tex, face_n, mapped_n,
        out_diffuse, out_emission, out_shaded, out_roughness, out_f0, out_f90);
}

void fpw_apply_glove_rubber(vec2 uv, vec4 b0, vec3 soft_b0, vec3 orig_diffuse,
                            vec3 face_n, vec3 world_pos,
                            out vec3 out_diffuse, out vec3 out_shaded,
                            out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    float seam = dot(b0.rgb - soft_b0, vec3(0.25, 0.60, 0.15));
    vec2 dseam_dxy = vec2(dFdx(seam), dFdy(seam));
    fpw_apply_glove_rubber_ex(uv, dFdx(uv), dFdy(uv), dFdx(world_pos), dFdy(world_pos), dseam_dxy,
        b0, soft_b0, orig_diffuse, face_n,
        out_diffuse, out_shaded, out_roughness, out_f0, out_f90);
}
#endif // !FPW_COMPUTE_SAFE

// ============================================================================
// Frag Grenade R2 (M9 HE-DP): Vector SDF Stencil & Forged-Steel PBR
// Compute-safe (zero dFdx/dFdy/fwidth calls): shared identically between
// lt/material_draw.frag (Mode 0 raster) and lt/pt_eval_surface.glsl (Mode 1/2).
// ============================================================================

float fpw_frag_hash(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 fpw_frag_cloud(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(fpw_frag_hash(i), fpw_frag_hash(i + ivec3(0, 1, 0)),
                  fpw_frag_hash(i + ivec3(0, 0, 1)), fpw_frag_hash(i + ivec3(0, 1, 1)));
    vec4 b = vec4(fpw_frag_hash(i + ivec3(1, 0, 0)), fpw_frag_hash(i + ivec3(1, 1, 0)),
                  fpw_frag_hash(i + ivec3(1, 0, 1)), fpw_frag_hash(i + ivec3(1, 1, 1)));
    vec4 c = mix(a, b, u.x);
    vec4 d = b - a;
    vec2 e = mix(c.xz, c.yw, u.y);
    return vec4(mix(e.x, e.y, u.z),
                6.0 * f * (1.0 - f) * vec3(mix(mix(d.x, d.y, u.y), mix(d.z, d.w, u.y), u.z),
                                           mix(c.y - c.x, c.w - c.z, u.z),
                                           e.y - e.x));
}

float fpw_frag_stroke_d(vec2 p, vec2 a, vec2 b)
{
    vec2 d = b - a;
    return length(p - a - d * clamp(dot(p - a, d) / max(dot(d, d), 1.0e-12), 0.0, 1.0));
}

// Vector SDF stencil: "AP FRAG / HGR / LOT 02 DN 71" (exact port of r2/portrait.comp:59-186)
float fpw_frag_stencil(vec2 p)
{
    float d = 9.0;
    if (abs(p.x - 7.150) < 4.400 && abs(p.y - 7.050) < 5.300)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(4.000, 11.100), vec2(7.150, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(7.150, 3.000), vec2(10.300, 11.100)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(5.575, 8.400), vec2(8.725, 8.400)) - 0.778);
    }
    if (abs(p.x - 15.400) < 4.400 && abs(p.y - 7.050) < 5.300)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(12.250, 11.100), vec2(12.250, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(12.250, 3.000), vec2(16.188, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(16.188, 3.000), vec2(17.762, 3.900)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(17.762, 3.900), vec2(17.762, 5.700)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(17.762, 5.700), vec2(16.188, 6.600)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(16.188, 6.600), vec2(12.250, 6.600)) - 0.778);
    }
    if (abs(p.x - 30.650) < 4.200 && abs(p.y - 7.050) < 5.300)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(27.700, 11.100), vec2(27.700, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(27.700, 3.000), vec2(33.600, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(27.700, 6.600), vec2(32.125, 6.600)) - 0.778);
    }
    if (abs(p.x - 39.380) < 4.200 && abs(p.y - 7.050) < 5.300)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(36.430, 11.100), vec2(36.430, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(36.430, 3.000), vec2(40.117, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(40.117, 3.000), vec2(41.593, 3.900)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(41.593, 3.900), vec2(41.593, 5.700)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(41.593, 5.700), vec2(40.117, 6.600)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(40.117, 6.600), vec2(36.430, 6.600)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(39.380, 6.600), vec2(42.330, 11.100)) - 0.778);
    }
    if (abs(p.x - 48.110) < 4.200 && abs(p.y - 7.050) < 5.300)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(45.160, 11.100), vec2(48.110, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(48.110, 3.000), vec2(51.060, 11.100)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(46.635, 8.400), vec2(49.585, 8.400)) - 0.778);
    }
    if (abs(p.x - 56.840) < 4.200 && abs(p.y - 7.050) < 5.300)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(59.053, 4.800), vec2(58.315, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(58.315, 3.000), vec2(55.365, 3.000)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(55.365, 3.000), vec2(53.890, 4.800)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(53.890, 4.800), vec2(53.890, 9.300)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(53.890, 9.300), vec2(55.365, 11.100)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(55.365, 11.100), vec2(58.315, 11.100)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(58.315, 11.100), vec2(59.790, 9.300)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(59.790, 9.300), vec2(59.790, 7.500)) - 0.778);
        d = min(d, fpw_frag_stroke_d(p, vec2(59.790, 7.500), vec2(57.578, 7.500)) - 0.778);
    }
    if (abs(p.x - 24.400) < 3.250 && abs(p.y - 17.675) < 4.025)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(22.400, 14.900), vec2(22.400, 20.450)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(22.400, 17.367), vec2(26.400, 17.367)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(26.400, 14.900), vec2(26.400, 20.450)) - 0.533);
    }
    if (abs(p.x - 31.460) < 3.250 && abs(p.y - 17.675) < 4.025)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(32.960, 16.133), vec2(32.460, 14.900)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(32.460, 14.900), vec2(30.460, 14.900)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(30.460, 14.900), vec2(29.460, 16.133)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(29.460, 16.133), vec2(29.460, 19.217)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(29.460, 19.217), vec2(30.460, 20.450)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(30.460, 20.450), vec2(32.460, 20.450)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(32.460, 20.450), vec2(33.460, 19.217)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(33.460, 19.217), vec2(33.460, 17.983)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(33.460, 17.983), vec2(31.960, 17.983)) - 0.533);
    }
    if (abs(p.x - 38.520) < 3.250 && abs(p.y - 17.675) < 4.025)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(36.520, 20.450), vec2(36.520, 14.900)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(36.520, 14.900), vec2(39.020, 14.900)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(39.020, 14.900), vec2(40.020, 15.517)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(40.020, 15.517), vec2(40.020, 16.750)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(40.020, 16.750), vec2(39.020, 17.367)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(39.020, 17.367), vec2(36.520, 17.367)) - 0.533);
        d = min(d, fpw_frag_stroke_d(p, vec2(38.520, 17.367), vec2(40.520, 20.450)) - 0.533);
    }
    if (abs(p.x - 6.130) < 3.080 && abs(p.y - 26.755) < 4.005)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(4.300, 24.000), vec2(4.300, 29.510)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(4.300, 29.510), vec2(7.960, 29.510)) - 0.529);
    }
    if (abs(p.x - 11.340) < 3.080 && abs(p.y - 26.755) < 4.005)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(10.425, 24.000), vec2(12.255, 24.000)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(12.255, 24.000), vec2(13.170, 25.224)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(13.170, 25.224), vec2(13.170, 28.286)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(13.170, 28.286), vec2(12.255, 29.510)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(12.255, 29.510), vec2(10.425, 29.510)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(10.425, 29.510), vec2(9.510, 28.286)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(9.510, 28.286), vec2(9.510, 25.224)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(9.510, 25.224), vec2(10.425, 24.000)) - 0.529);
    }
    if (abs(p.x - 16.550) < 3.080 && abs(p.y - 26.755) < 4.005)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(14.720, 24.000), vec2(18.380, 24.000)) - 0.529);
        d = min(d, fpw_frag_stroke_d(p, vec2(16.550, 24.000), vec2(16.550, 29.510)) - 0.529);
    }
    if (abs(p.x - 25.920) < 2.970 && abs(p.y - 26.185) < 3.435)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(25.060, 24.000), vec2(26.780, 24.000)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(26.780, 24.000), vec2(27.640, 24.971)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(27.640, 24.971), vec2(27.640, 27.399)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(27.640, 27.399), vec2(26.780, 28.370)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(26.780, 28.370), vec2(25.060, 28.370)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(25.060, 28.370), vec2(24.200, 27.399)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(24.200, 27.399), vec2(24.200, 24.971)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(24.200, 24.971), vec2(25.060, 24.000)) - 0.420);
    }
    if (abs(p.x - 31.570) < 2.970 && abs(p.y - 26.185) < 3.435)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(29.850, 24.486), vec2(30.710, 24.000)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(30.710, 24.000), vec2(32.430, 24.000)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(32.430, 24.000), vec2(33.290, 24.971)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(33.290, 24.971), vec2(33.290, 25.942)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(33.290, 25.942), vec2(29.850, 28.370)) - 0.420);
        d = min(d, fpw_frag_stroke_d(p, vec2(29.850, 28.370), vec2(33.290, 28.370)) - 0.420);
    }
    if (abs(p.x - 40.210) < 3.160 && abs(p.y - 26.710) < 3.960)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(38.300, 24.000), vec2(41.165, 24.000)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(41.165, 24.000), vec2(42.120, 25.204)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(42.120, 25.204), vec2(42.120, 28.216)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(42.120, 28.216), vec2(41.165, 29.420)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(41.165, 29.420), vec2(38.300, 29.420)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(38.300, 29.420), vec2(38.300, 24.000)) - 0.520);
    }
    if (abs(p.x - 46.210) < 3.160 && abs(p.y - 26.710) < 3.960)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(44.300, 29.420), vec2(44.300, 24.000)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(44.300, 24.000), vec2(48.120, 29.420)) - 0.520);
        d = min(d, fpw_frag_stroke_d(p, vec2(48.120, 29.420), vec2(48.120, 24.000)) - 0.520);
    }
    if (abs(p.x - 55.920) < 2.770 && abs(p.y - 26.070) < 3.320)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(54.400, 24.000), vec2(57.440, 24.000)) - 0.397);
        d = min(d, fpw_frag_stroke_d(p, vec2(57.440, 24.000), vec2(55.160, 28.140)) - 0.397);
    }
    if (abs(p.x - 60.240) < 2.770 && abs(p.y - 26.070) < 3.320)
    {
        d = min(d, fpw_frag_stroke_d(p, vec2(58.720, 25.380), vec2(60.240, 24.000)) - 0.397);
        d = min(d, fpw_frag_stroke_d(p, vec2(60.240, 24.000), vec2(60.240, 28.140)) - 0.397);
    }
    return 1.0 - smoothstep(-0.10, 0.10, d);
}

// Exact piecewise-linear inverse of shape.py:22 (v -> sphere latitude)
float fpw_frag_v_to_lat(float v)
{
    float v256 = v * 256.0;
    if (v256 <= 4.5)
        return 0.967;
    if (v256 <= 16.3)
        return mix(0.967, 0.61, (v256 - 4.5) / (16.3 - 4.5));
    if (v256 <= 53.0)
        return mix(0.61, 0.095, (v256 - 16.3) / (53.0 - 16.3));
    if (v256 <= 67.0)
        return mix(0.095, -0.11, (v256 - 53.0) / (67.0 - 53.0));
    if (v256 <= 95.0)
        return mix(-0.11, -0.59, (v256 - 67.0) / (95.0 - 67.0));
    if (v256 <= 122.0)
        return mix(-0.59, -1.24, (v256 - 95.0) / (122.0 - 95.0));
    return mix(-1.24, -1.5707963268, clamp(v256 - 122.0, 0.0, 1.0));
}

void fpw_frag_tangent_grads(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

float fpw_frag_curv_studio(vec3 dpx, vec3 dpy, vec3 dnx, vec3 dny)
{
    float dx2 = dot(dpx, dpx);
    float dy2 = dot(dpy, dpy);
    float kx = (dx2 > 1.0e-10 && dot(dnx, dnx) < 1.0) ? (dot(dnx, dpx) / dx2) : 0.0;
    float ky = (dy2 > 1.0e-10 && dot(dny, dny) < 1.0) ? (dot(dny, dpy) / dy2) : 0.0;
    return clamp(0.5 * (kx + ky) * (1.0 / 13.639423275816), -80.0, 80.0);
}

// Frag Grenade R2 PBR material evaluation (rotation-invariant in object space).
// part_profile == 0: olive cast-iron sphere + recessed equatorial seam + vector SDF stencil.
// part_profile == 1: brushed forged-steel fuze + dark parkerized spoon + rounded side inset.
void fpw_apply_frag_grenade(int part_profile, vec2 uv, vec3 base_diffuse, float wear_in,
                            vec3 face_n, vec3 grad_u, vec3 grad_v, float curv_studio,
                            out vec3 out_diffuse, out vec3 out_shaded,
                            out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    if (part_profile == 0)
    {
        const float PI = 3.14159265359;
        const mat3 basis = mat3(
            vec3( 0.96578447, -0.00102126, -0.25934401),
            vec3( 0.00000000,  0.99999225, -0.00393782),
            vec3( 0.25934602,  0.00380309,  0.96577698));
        float a = uv.x * (2.0 * PI) - 2.1;
        float lat = fpw_frag_v_to_lat(uv.y);
        float cl = cos(lat), sl = sin(lat);
        float ca = cos(a), sa = sin(a);
        vec3 q = vec3(ca * cl, sa * cl, sl);
        float d_seam = lat - 0.095;
        float t0 = d_seam / 0.010;
        float t1 = (abs(d_seam) - 0.021) / 0.010;
        float r_body = 0.378 - 0.0033 * exp(-(t0 * t0)) + 0.0014 * exp(-(t1 * t1));
        vec3 p_studio = vec3(-0.00209248, 0.05490299, -0.15001387) + basis * (q * r_body);

        vec4 fade = fpw_frag_cloud(p_studio * 16.0);
        vec4 granule = fpw_frag_cloud(p_studio * 182.0);
        vec4 pits = fpw_frag_cloud(p_studio * 574.0);
        vec4 fine = fpw_frag_cloud(p_studio * 1100.0);
        vec3 gradient = 0.06 * granule.yzw + 0.028 * pits.yzw + 0.018 * fine.yzw;
        float patina = fade.x * 0.107 + granule.x * 0.09 + pits.x * 0.08;

        float angle = mod(a - 1.669 + PI * 0.5, PI) - PI * 0.5;
        vec2 texel = vec2(31.9 + angle * (39.0 - 3.9 * lat), 26.0 - 40.0 * lat);
        texel.y -= 0.96 * smoothstep(20.8, 23.95, texel.y);
        float printMask = fpw_frag_stencil(texel + 0.101 * vec2(granule.x, pits.x));
        float age = smoothstep(0.13, 0.72, 0.37 * fade.x + 0.44 * granule.x + 0.57 * pits.x + 0.29 * fine.x);
        float ink = printMask * (0.81 - 0.76 * age);

        float seam = abs(lat - 0.095);
        float edge = 1.0 - smoothstep(0.001, 0.013, abs(seam - 0.021));
        float recess = 1.0 - smoothstep(0.003, 0.019, seam);
        float abrasion = smoothstep(0.41, 0.89, wear_in + 0.27 * pits.x + 0.29 * granule.x + 0.35 * edge);
        vec3 pigment = mix(vec3(0.144, 0.121, 0.047), max(base_diffuse, vec3(0.0)), 0.635);
        float fleck = smoothstep(0.60, 0.92, granule.x + 0.33 * pits.x + 0.41 * fade.x);
        pigment *= 1.0 + patina + 0.13 * fade.x - 0.24 * fleck;
        abrasion = max(abrasion, fleck * (0.24 + 0.67 * edge));
        pigment = mix(pigment, vec3(0.134, 0.129, 0.106), abrasion);
        vec3 diff = mix(pigment, vec3(0.757, 0.485, 0.142) * (1.0 + patina), ink);
        diff *= (1.0 - 0.44 * recess) * (1.0 - 0.31 * smoothstep(0.805, 0.967, lat));
        vec3 spec = mix(vec3(0.036, 0.034, 0.028), vec3(0.31, 0.32, 0.33), abrasion * (1.0 - ink));
        float rough = clamp(0.508 + 0.071 * granule.x + 0.063 * fade.x + 0.036 * pits.x + 0.074 * ink - 0.178 * abrasion, 0.28, 0.77);
        gradient *= 1.0 - 0.38 * ink;

        // Project studio-space micro-normal gradient onto world-space tangent frame (+u = east, +v = south)
        vec3 e_a_studio = basis * vec3(-sa, ca, 0.0);
        vec3 e_l_studio = basis * vec3(-ca * sl, -sa * sl, cl);
        float g_a = dot(gradient, e_a_studio);
        float g_l = dot(gradient, e_l_studio);
        vec3 T_u = grad_u - face_n * dot(grad_u, face_n);
        vec3 B_v = grad_v - face_n * dot(grad_v, face_n);
        float tu2 = dot(T_u, T_u);
        float bv2 = dot(B_v, B_v);
        vec3 shaded = face_n;
        if (tu2 > 1.0e-12 && bv2 > 1.0e-12)
        {
            T_u *= inversesqrt(tu2);
            B_v *= inversesqrt(bv2);
            vec3 pert = -g_a * T_u + g_l * B_v;
            float plen = length(pert);
            if (plen > 0.40)
                pert *= 0.40 / plen;
            shaded = normalize(face_n + pert);
        }

        out_diffuse = max(diff, vec3(0.0));
        out_shaded = shaded;
        out_roughness = rough;
        out_f0 = clamp(spec, 0.0, 1.0);
        out_f90 = mix(mix(vec3(0.26, 0.25, 0.22), vec3(0.84, 0.86, 0.88), abrasion),
                      vec3(0.16, 0.15, 0.13), ink);
    }
    else
    {
        // Upper forged-steel fuze & dark parkerized spoon lever:
        // uv encodes exact object-space (side, h) in [0, 1], bypassing the yellow-polluted Xbox atlas.
        const float INV_HALO_SCALE = 1.0 / 13.639423275816;
        float side = uv.x * 0.84 - 0.27;
        float h = uv.y * 0.70;

        // World-space tangent projections of sideAxis and axis from UV Jacobian
        vec3 g_side = grad_u * (0.84 * INV_HALO_SCALE);
        vec3 g_axis = grad_v * (0.70 * INV_HALO_SCALE);
        g_side -= face_n * dot(g_side, face_n);
        g_axis -= face_n * dot(g_axis, face_n);
        float gs2 = min(dot(g_side, g_side), 1.0);
        float ga2 = min(dot(g_axis, g_axis), 1.0);
        float nc = sqrt(clamp(gs2 + ga2 - 1.0, 0.0, 1.0));

        vec3 p_obj = vec3(side, nc * 0.24, h);
        vec4 fade = fpw_frag_cloud(p_obj * 16.0);
        vec4 granule = fpw_frag_cloud(p_obj * 182.0);
        vec4 pits = fpw_frag_cloud(p_obj * 574.0);
        vec4 fine = fpw_frag_cloud(p_obj * 1100.0);
        vec4 satin = fpw_frag_cloud(vec3(side * 36.0, nc * 8.64, h * 642.0));
        vec4 broad = fpw_frag_cloud(p_obj * 24.0);
        float patina = fade.x * 0.107 + granule.x * 0.09 + pits.x * 0.08;

        float convex = smoothstep(11.0, 64.0, curv_studio);
        float concave = smoothstep(13.0, 57.0, -curv_studio);

        float facet = smoothstep(0.267, 0.339, side);
        float shine = clamp(0.29 + 0.24 * smoothstep(0.44, 0.66, h) - 0.19 * facet + 0.054 * broad.x + 0.069 * granule.x, 0.0, 1.0);
        vec3 diff = mix(vec3(0.033, 0.039, 0.048), vec3(0.011, 0.016, 0.024), facet);
        diff *= 1.0 + 0.32 * patina + 0.048 * satin.x + 0.072 * broad.x;
        vec3 spec = mix(vec3(0.051, 0.053, 0.060), vec3(0.32, 0.36, 0.39), shine * shine);
        float rough = clamp(0.528 - 0.21 * shine + 0.043 * granule.x + 0.036 * broad.x + 0.023 * pits.x + 0.029 * satin.x, 0.28, 0.66);

        float lip = convex * smoothstep(-0.41, 0.54, broad.x + 0.37 * granule.x + 0.25 * pits.x);
        diff *= 1.0 - 0.32 * concave;
        spec = mix(spec, vec3(0.28, 0.285, 0.291), lip * 0.57);
        rough += 0.086 * concave - 0.056 * lip;

        // Crisp rounded side inset evaluated directly in object-space (side, h)
        float w = smoothstep(0.35, 0.55, nc) * (1.0 - smoothstep(0.372, 0.411, side)) * smoothstep(0.301, 0.320, h);
        vec2 lineCoords = vec2(abs(side - 0.176) - 0.135, h - 0.503);
        float sd = length(max(lineCoords, vec2(0.0))) + min(max(lineCoords.x, lineCoords.y), 0.0) - 0.029;
        float line = w * (1.0 - smoothstep(0.00055, 0.0021, abs(sd)));
        float edgeGloss = w * (1.0 - smoothstep(0.00012, 0.0017, abs(sd - 0.00235)));
        float enamel = w * (1.0 - smoothstep(-0.002, 0.001, sd));
        float distressed = smoothstep(0.51, 0.85, 0.42 * broad.x + 0.56 * granule.x + 0.37 * fine.x);
        diff *= 1.0 - 0.24 * enamel - 0.64 * line;
        spec *= 1.0 - 0.23 * enamel - 0.53 * line;
        spec += vec3(0.038, 0.040, 0.045) * edgeGloss;
        rough += 0.031 * enamel + 0.055 * line - 0.049 * edgeGloss;
        float speckle = distressed * (0.12 + 0.58 * convex + 0.20 * edgeGloss);
        diff += vec3(0.052, 0.046, 0.034) * speckle;
        spec += vec3(0.055, 0.052, 0.048) * speckle;

        // World-space micro-grain, horizontal lathe brushing, and inset bevel normal
        vec3 g_obj = 0.33 * (0.06 * granule.yzw + 0.028 * pits.yzw + 0.018 * fine.yzw);
        vec2 D = normalize(max(vec2(0.000001), lineCoords));
        float sgn_side = (side >= 0.176) ? 1.0 : -1.0;
        float sgn_sd = (sd >= 0.0) ? 1.0 : -1.0;
        vec3 g_world = g_obj.x * g_side + (g_obj.z + 0.021 * satin.w) * g_axis +
            0.19 * (D.y * g_axis + D.x * sgn_side * g_side) * sgn_sd * line;
        g_world -= face_n * dot(g_world, face_n);
        float glen = length(g_world);
        if (glen > 0.45)
            g_world *= 0.45 / glen;
        vec3 shaded = normalize(face_n - g_world);

        out_diffuse = max(diff, vec3(0.0));
        out_shaded = shaded;
        out_roughness = clamp(rough, 0.22, 0.78);
        out_f0 = clamp(spec, 0.0, 1.0);
        out_f90 = clamp(mix(vec3(0.45, 0.48, 0.52), vec3(0.88, 0.91, 0.94), shine) *
                        (1.0 - 0.25 * concave) * (1.0 - 0.30 * line), 0.0, 1.0);
    }
}

#endif
