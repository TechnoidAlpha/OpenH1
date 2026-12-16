// FP_WEAPON_FINISH.GLSL
//
// First-person weapon & knitted glove procedural PBR finishes for PT-native
// G-buffer emission (lt/material_draw.frag under #ifdef MODEL && #ifdef PT_NATIVE):
//   - M90 Shotgun R3 finish (VOZ79 / 8-gauge matte paper decal, tritium sights, parkerized steel)
//   - M6D Pistol R24b physically pure PT finish (anodized satin slide, flutes, graphite arch cap,
//     knurled barrel ring, recessed amber tritium sights, firing-pin block — zero baked cubemap-in-emission)
//   - Cyborg FP knitted backing + raised rubber pads glove finish

#ifndef FP_WEAPON_FINISH_GLSL
#define FP_WEAPON_FINISH_GLSL

vec3 fpw_bump_height(vec3 n, float h, vec3 world_pos)
{
    vec3 a = dFdx(world_pos), b = dFdy(world_pos);
    vec3 s = cross(b, n), t = cross(n, a);
    float jac = dot(a, s);
    vec3 slope = sign(jac) * (s * dFdx(h) + t * dFdy(h)) / max(abs(jac), 1.0e-13);
    return normalize(n - slope * min(1.0, 0.36 / max(length(slope), 1.0e-7)));
}

float fpw_fiber(vec2 uv)
{
    vec2 c = uv * vec2(1540.0, 1430.0);
    vec2 f = fwidth(c);
    vec2 weave = sin(6.283185 * c) * (1.0 - smoothstep(vec2(0.23), vec2(0.58), f));
    return 0.5 * (weave.x + weave.y);
}

float fpw_grain_at(vec2 uv)
{
    vec2 p = uv * 1890.0, q = floor(p), st = fract(p);
    vec4 h = fract(sin(dot(q, vec2(37.0, 317.0)) + vec4(0.0, 37.0, 317.0, 354.0)) * 1642.76);
    vec2 t = st * st * (3.0 - 2.0 * st);
    return (mix(mix(h.x, h.y, t.x), mix(h.z, h.w, t.x), t.y) - 0.5) *
        (1.0 - smoothstep(0.57, 1.9, length(fwidth(p))));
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

float fpw_stroke(float d, float width)
{
    float aa = max(0.05, 0.6 * fwidth(d));
    return 1.0 - smoothstep(width - aa, width + aa, abs(d));
}

float fpw_inside(float d)
{
    float aa = max(0.06, 0.57 * fwidth(d));
    return 1.0 - smoothstep(-aa, aa, d);
}

// M90 Shotgun R3 finish (exact port of shotgun-finish/finish.glsl).
// b0: stage0 sRGB base texel, b2: stage2 multipurpose (steel = b2.r),
// orm_tex: (ao, rough_in, wear_in, _).
void fpw_apply_shotgun(vec2 uv, vec4 b0, vec4 b2, vec4 orm_tex,
                       vec3 face_n, vec3 mapped_n, vec3 world_pos,
                       out vec3 out_diffuse, out vec3 out_emission, out vec3 out_shaded,
                       out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 p = fract(uv) * 512.0;
    vec3 normal = face_n;
    vec3 mapped = mapped_n;
    vec4 base = b0;
    float grain = fpw_grain_at(uv);
    // Directional grain stays in UV space and fades with pixel footprint.
    float brush = fpw_grain_at(uv * vec2(0.097, 0.64)) * 0.66
                + fpw_grain_at(uv * vec2(0.28, 1.07)) * 0.34;
    float wipe = fpw_grain_at(uv * vec2(0.026, 0.049));
    float ao = orm_tex.r;
    float steel = b2.r;
    float wear = smoothstep(0.015, 0.49, orm_tex.b);
    float pad = fpw_inside(fpw_rect(p - vec2(415.0, 458.0), vec2(86.0, 51.0), 14.0));
    float cap = fpw_inside(fpw_rect(p - vec2(199.0, 65.0), vec2(75.0, 27.0), 2.0));
    float strip = fpw_inside(fpw_rect(p - vec2(254.0, 14.0), vec2(254.0, 13.0), 1.0));
    float aqua = smoothstep(0.09, 0.29, base.b - base.r) * smoothstep(0.22, 0.46, base.g);
    // Both cyan islands are solid color. Taper the tint under a quiet clear edge.
    vec2 gl = (p - vec2(13.45, 101.7)) / vec2(6.25, 2.52);
    float windowMask = fpw_inside(fpw_rect(gl, vec2(1.0), 0.14));
    vec2 span = clamp(gl, -1.0, 1.0);
    float dome = windowMask * max(0.0, 1.0 - span.x * span.x) * max(0.0, 1.0 - span.y * span.y);
    float glint = exp(-22.0 * pow(abs(span.y + 0.38 + 0.18 * span.x), 2.0)) * windowMask;
    float amber = fpw_inside(length(p - vec2(285.0, 427.0)) - 8.0) * smoothstep(0.08, 0.42, base.r - base.b);

    // Follow the original painted label, with separate satin ink and rim.
    float d = fpw_rect(p - vec2(20.5, 453.5), vec2(18.45, 54.5), 8.0);
    float label = fpw_inside(d);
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
    float detailAA = clamp(0.49 * length(fwidth(p)), 0.135, 2.0);
    float printMask = 1.0 - smoothstep(-detailAA, detailAA, art);
    float outline = 1.0 - smoothstep(1.09 - detailAA, 1.09 + detailAA, art);
    float fine = fpw_inside(fpw_rect(q - vec2(0.0, 17.9), vec2(11.0, 4.0), 1.0));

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

    float stain = 1.0 - 0.46 * exp(-dot((q + vec2(0.0, 33.0)) / vec2(7.2, 10.5),
                                        (q + vec2(0.0, 33.0)) / vec2(7.2, 10.5)));
    vec3 paper = vec3(0.717, 0.717, 0.70) * stain * (1.0 + 0.019 * grain + 0.044 * wipe);
    paper = mix(paper, vec3(0.89), outline);
    paper = mix(paper, vec3(0.093, 0.084, 0.074), ink);
    base.rgb = mix(base.rgb, paper, label);

    ao = mix(ao, 1.0, label);
    float lip = fpw_stroke(d + 0.68, 0.43);
    float border = fpw_stroke(d - 1.0, 0.61);
    float line = fpw_stroke(abs(p.y - 14.0) - 10.1, 0.32) * strip;
    // Trace the boundaries of the existing darker glaze and inset on the atlas.
    float panel = fpw_rect(p - vec2(201.0, 66.0), vec2(74.0, 28.0), 3.0);
    float socket = fpw_rect(p - vec2(384.5, 214.5), vec2(36.5, 9.5), 7.0);
    float chamfer = fpw_stroke(socket - 1.37, 0.4);
    float cut = max(fpw_stroke(panel + 0.91, 0.37), fpw_stroke(socket - 0.35, 0.41));
    float bevel = 1.0 - smoothstep(0.0, 2.4, abs(panel + 1.08));
    float rub = bevel * smoothstep(-0.16, 0.255, 0.73 * wipe + 0.43 * fpw_grain_at(uv * 0.17));
    float edge = clamp(0.26 * rub + 0.77 * wear + 0.86 * lip + 0.47 * line + 0.72 * chamfer, 0.0, 1.0);
    float metal = clamp(0.09 + 0.68 * steel + 0.33 * cap + 0.12 * strip + 0.62 * edge, 0.0, 1.0);
    metal *= 1.0 - 0.94 * max(pad, label);
    // The light stripe and the adjacent gradient are painted into the source.
    float crown = fpw_inside(fpw_rect(p - vec2(400.0, 88.0), vec2(89.0, 10.0), 1.0));
    float side = fpw_inside(fpw_rect(p - vec2(327.0, 239.0), vec2(156.0, 17.0), 1.0));
    float slope = max(crown, side);
    float pigment = smoothstep(0.16, 0.55, base.g) * slope;
    float black = max(pad, fpw_inside(fpw_rect(p - vec2(412.0, 468.0), vec2(92.0, 60.0), 11.0)));
    black = max(black, fpw_inside(fpw_rect(p - vec2(105.0, 455.0), vec2(54.0, 54.0), 6.0)));
    float trim = fpw_inside(fpw_rect(p - vec2(259.0, 199.0), vec2(143.0, 53.0), 5.0)) *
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
    float plate = fpw_inside(panel) * (1.0 - label);
    float scuff = fpw_grain_at((uv + uv.yx * vec2(0.135, 0.022)) * vec2(0.11, 0.44));
    float patina = fpw_grain_at(uv * 0.014);
    rough = mix(rough, 0.424 + 0.055 * patina + 0.073 * scuff + 0.04 * brush - 0.053 * rub, plate);
    diff *= 1.0 + plate * (0.125 * scuff + 0.08 * patina);
    diff += vec3(0.015, 0.019, 0.023) * rub;
    rough = mix(rough, 0.626 + 0.04 * grain, max(trim, pad));
    rough = mix(rough, 0.697 + 0.049 * ink + 0.015 * grain, label);
    rough = mix(rough, 0.362 + 0.052 * wipe + 0.074 * brush, pigment);
    rough = mix(rough, 0.71 + 0.025 * grain, black);
    rough = mix(rough, 0.23, max(aqua, amber));
    rough = clamp(rough - 0.075 * edge + 0.035 * border, 0.22, 0.76);

    float height = 0.000037 * label + 0.000019 * lip - 0.000041 * border - 0.000008 * ink
                 + 0.000034 * line + 0.000073 * chamfer - 0.000066 * cut
                 + 0.000013 * scuff * plate + 0.000019 * brush * metal + 0.000005 * grain * (1.0 + pad);
    mapped = normalize(mix(mapped, normal, max(0.53 * slope, 0.92 * label)));
    mapped = fpw_bump_height(mapped, height + 0.000091 * dome * aqua, world_pos);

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

// M6D Pistol R24b finish (physically pure real-time PT port of study24/edge/finish.glsl).
// Zero baked cubemap-in-emission hacks: emission is strictly physical (amber tritium sights
// and subtle red firing-pin block), while real GGX F0/F90/roughness let the path tracer
// reflect the actual sky, ground, plasma, and indoor lights.
void fpw_apply_pistol(bool is_dark, vec2 uv, vec4 b0, vec3 soft_b0, vec4 orm_tex,
                      vec3 face_n, vec3 mapped_n, vec3 world_pos,
                      out vec3 out_diffuse, out vec3 out_emission, out vec3 out_shaded,
                      out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 p = fract(uv) * 512.0;
    vec3 n = face_n;
    vec3 mapped = mapped_n;
    float ao = orm_tex.r;
    float wear = orm_tex.b;
    float grain = fpw_grain_at(uv);
    vec3 clean = mix(b0.rgb, soft_b0, 0.61);
    float y = dot(clean, vec3(0.26, 0.63, 0.11));
    float grip = fpw_inside(fpw_rect(p - vec2(133.0, 395.0), vec2(81.0, 60.0), 7.0));
    float dark = is_dark ? 1.0 : 0.0;
    float weave = fpw_fiber(mat2(0.707, 0.707, -0.707, 0.707) * uv);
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
        float pocket = fpw_inside(length(p - vec2(203.3, 29.0)) - 4.4);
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
        diff *= 1.0 - 0.94 * fpw_inside(hole - 3.1);
        diff += 0.087 * fpw_stroke(hole - 3.6, 0.37);
        mapped = fpw_bump_height(mapped, 0.000057 * fpw_stroke(hole - 3.4, 0.34) -
                                         0.000086 * fpw_inside(hole - 3.0), world_pos);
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
        float lip = fpw_stroke(gap - 3.56, 0.46) * (1.0 - smoothstep(104.0, 110.0, p.y)) *
                    smoothstep(64.0, 71.0, p.y);
        float edgeFall = smoothstep(65.0, 71.0, p.y) * (1.0 - smoothstep(103.0, 110.0, p.y));
        float scuff = clamp(0.70 + 0.47 * grain + 0.23 * wear, 0.0, 1.0);
        float catchLight = fpw_stroke(u + 3.45, 0.51) * edgeFall * scuff;
        float low = fpw_stroke(u - 2.04, 0.85) * edgeFall;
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
        float edge = fpw_stroke(p.y - 433.0, 0.54);
        vec2 axis = vec2(q.x / 33.2592, max(474.8 - q.y, 0.0) / 31.6192);
        float sd = 33.2592 * (pow(pow(max(axis.x, 1.0e-6), 2.13) + pow(max(axis.y, 1.0e-6), 2.13), 1.0 / 2.13) - 1.0);
        float width = max(0.15, 0.58 * fwidth(sd));
        float recessed = 1.0 - smoothstep(-width, width, sd);
        float shadow = 1.0 - smoothstep(0.10, 1.5, abs(sd + 0.12));
        float roll = exp(-1.65 * (sd - 0.69) * (sd - 0.69));
        float cut = fpw_rect(p - vec2(372.66, 475.42), vec2(15.35, 8.23), 2.2);
        float pocket = fpw_inside(cut);
        float channel = fpw_stroke(cut, 0.42);
        float rim = fpw_stroke(cut - 0.85, 0.31) * smoothstep(469.0, 484.0, p.y);
        vec2 disk = vec2(abs(p.x - 373.96) - 11.65, p.y - 416.95);
        float radius = length(disk);
        float bore = 1.0 - smoothstep(3.96, 4.62, radius);
        float occ = (1.0 - (0.34 + 0.35 * recessed) * shadow) *
                    (1.0 - 0.39 * pocket - 0.36 * channel) *
                    (1.0 - 0.7 * edge) * (1.0 - 0.75 * bore);
        vec3 graphite = mix(vec3(0.032, 0.032, 0.040), vec3(0.117, 0.121, 0.151), upper);
        float enamel = 1.0 + 0.047 * grain + 0.024 * fpw_grain_at(uv * 0.22);
        diff = graphite * occ * enamel + vec3(0.022, 0.024, 0.028) * (rim + 0.45 * roll);
        spec = vec3(0.030, 0.033, 0.040) * occ + vec3(0.024) * rim;
        graz = vec3(0.26, 0.28, 0.34) * occ;
        rough = 0.485 + 0.06 * recessed + 0.032 * grain - 0.05 * rim;
        mapped = fpw_bump_height(n, -0.000085 * pocket - 0.000035 * channel -
                                    0.000024 * edge - 0.000071 * bore + 0.000005 * grain, world_pos);
    }

    if (!is_dark && p.x > 154.0 && p.x < 274.0 && p.y > 154.0 && p.y < 176.0)
    {
        // Knurled stainless barrel ring with anisotropic ridge bump & crisp metallic sheen.
        float z = (p.y - 155.0) / 20.0;
        float band = smoothstep(0.19, 0.28, z) * (1.0 - smoothstep(0.72, 0.81, z));
        float phase = (p.x - 155.3) * (20.0 / 118.0);
        float attenuation = 1.0 - smoothstep(0.32, 0.95, fwidth(phase));
        float ridge = cos(phase * 6.2831853) * attenuation;
        float bright = smoothstep(0.13, 0.58, b0.r);
        float rim = fpw_stroke(p.y - 172.7, 0.65) + 0.58 * fpw_stroke(p.y - 157.3, 0.49);
        float cut = fpw_stroke(p.y - 170.8, 0.36) + 0.6 * fpw_stroke(p.y - 159.25, 0.36);
        float finish = 0.041 + 0.036 * ridge * band + 0.027 * bright + 0.111 * rim;
        diff = vec3(0.84, 0.93, 1.05) * finish * (1.0 - 0.53 * cut);
        spec = vec3(0.18, 0.20, 0.24) * (0.85 + 0.66 * rim + 0.22 * ridge * band) * (1.0 - 0.50 * cut);
        graz = vec3(0.72, 0.76, 0.84) * (1.0 - 0.40 * cut);
        rough = 0.38 - 0.105 * rim - 0.04 * ridge * band;
        mapped = fpw_bump_height(n, 0.000022 * ridge * band + 0.000030 * rim - 0.000045 * cut, world_pos);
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
        mapped = fpw_bump_height(n, -0.000125 * (1.0 - lip), world_pos);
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

// Cyborg FP knitted backing + raised rubber pads glove finish (exact port of shotgun-finish/textile.glsl).
void fpw_apply_glove_rubber(vec2 uv, vec4 b0, vec3 soft_b0, vec3 orig_diffuse,
                            vec3 face_n, vec3 world_pos,
                            out vec3 out_diffuse, out vec3 out_shaded,
                            out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 clean = clamp(b0.rgb + 0.65 * (b0.rgb - soft_b0), 0.0, 1.0);
    float y = dot(clean, vec3(0.25, 0.60, 0.15));
    float grain = fpw_grain_at(uv);
    float seam = dot(b0.rgb - soft_b0, vec3(0.25, 0.60, 0.15));
    float ridge = smoothstep(0.02, 0.16, seam);
    vec2 p = fract(uv) * 512.0;

    // Knitted dark backing, raised rubber pads, and highlights on the folds.
    // Filter the two angled rows separately so distant fibers converge to gray.
    vec2 cell = mat2(0.83, -0.56, 0.56, 0.83) * p * vec2(1.031, 0.86);
    vec2 attenuation = 1.0 - smoothstep(vec2(0.18), vec2(0.53), fwidth(cell));
    vec2 stitch = cos(6.283185 * (cell + vec2(0.17, 0.15) * sin(3.14159265 * cell.yx))) * attenuation;
    float rib = 0.46 * stitch.x + 0.54 * stitch.y;
    float fuzz = fpw_grain_at(uv * 0.27);
    float rubberPad = smoothstep(0.095, 0.27, y + 0.025 * fuzz);
    vec3 charcoal = mix(vec3(0.011, 0.015, 0.021), vec3(0.075, 0.086, 0.096), smoothstep(0.0, 0.35, y));
    vec3 dye = charcoal + 0.42 * max(orig_diffuse, vec3(0.0)) + 0.12 * clean * clean;
    float micro = mix(rib, 0.53 * grain, rubberPad);

    out_diffuse = max(dye * (1.0 + 0.18 * micro + 0.205 * fuzz + 0.20 * ridge + 0.065 * grain), vec3(0.0));
    out_f0 = mix(vec3(0.014, 0.018, 0.022), vec3(0.027, 0.029, 0.033), rubberPad);
    out_f90 = mix(vec3(0.21, 0.27, 0.32), vec3(0.13, 0.15, 0.18), rubberPad);
    out_shaded = fpw_bump_height(face_n, 0.00049 * seam + 0.000025 * micro + 0.000023 * fuzz, world_pos);
    out_roughness = clamp(0.707 - 0.124 * rubberPad - 0.079 * ridge + 0.044 * fuzz, 0.085, 0.94);
}

#endif
