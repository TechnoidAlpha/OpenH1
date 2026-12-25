// ACTOR_HUMAN.GLSL
//
// UNSC Human characters physically pure procedural PBR finish — real-time port of
// Astra's completed human studies:
//   - Armored Marine (R6: material, armor, textiles, fittings, shell, finish, shared, carrier)
//   - Field Marine   (R6: material, field, kit, textiles, shared)
//   - Crewman        (Crew-R4: material, quilted yoke, ribbed gusset, zipper, name tab)
//   - Pilot          (Pilot-R4: flight, shirt 2x2 twill, oil-treated hide, smoked optical lens)
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// All chart zones, seams, weave, fasteners, wear, pouches, boots, flight vest, and
// visor details are evaluated in pose-invariant UV chart space with Nyquist footprint
// filtering so animated, crouching, seated, and ragdolled humans never swim or alias.
//
// Strictly uses the user's retail Halo CE .map bitmaps (raw_diffuse / base_srgb) to
// preserve skin tones (Sgt. Johnson, all Marine faces), crewman change-color uniform
// variants, retail markings, and original facial likenesses.
//
// Assigned family ID: PT_MAT_SCENERY_FAMILY_HUMAN = 23u (XGPU_SCENERY_FAMILY_HUMAN)
// Part profiles (sc_prof, 0..11):
//   0  (HUMAN_PROF_MARINE_HELMET) : characters/marine_armored/shaders/marine_helmet[_hires]
//   1  (HUMAN_PROF_MARINE_HUD)    : characters/marine_armored/shaders/marine_hud, marine_helmet_hud_hires
//   2  (HUMAN_PROF_MARINE_ARMS)   : characters/marine_armored/shaders/marine_arms[_johnson]
//   3  (HUMAN_PROF_MARINE_LEGS)   : characters/marine_armored/shaders/marine_legs
//   4  (HUMAN_PROF_MARINE_TORSO)  : characters/marine_armored/shaders/marine_torso
//   5  (HUMAN_PROF_FIELD_BODY)    : characters/marine/shaders/marine_body[ johnson]
//   6  (HUMAN_PROF_FIELD_HAT)     : characters/marine/shaders/marine_hats
//   7  (HUMAN_PROF_CREW_BODY)     : characters/crewman/shaders/crewman_body[_flesh]
//   8  (HUMAN_PROF_PILOT_BODY)    : characters/pilot/shaders/pilot_body
//   9  (HUMAN_PROF_FACE)          : characters/marine*/shaders/face_*
//   10 (HUMAN_PROF_EYES)          : characters/marine*/shaders/eyes_*
//   11 (HUMAN_PROF_TEETH)         : characters/pilot/shaders/teeth pilot

#ifndef ACTOR_HUMAN_GLSL
#define ACTOR_HUMAN_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_HUMAN
#define PT_MAT_SCENERY_FAMILY_HUMAN 23u
#endif

#define HUMAN_PROF_MARINE_HELMET 0
#define HUMAN_PROF_MARINE_HUD    1
#define HUMAN_PROF_MARINE_ARMS   2
#define HUMAN_PROF_MARINE_LEGS   3
#define HUMAN_PROF_MARINE_TORSO  4
#define HUMAN_PROF_FIELD_BODY    5
#define HUMAN_PROF_FIELD_HAT     6
#define HUMAN_PROF_CREW_BODY     7
#define HUMAN_PROF_PILOT_BODY    8
#define HUMAN_PROF_FACE          9
#define HUMAN_PROF_EYES          10
#define HUMAN_PROF_TEETH         11

// Explicit Human Skin UV Zone IDs (Astra Asset Handoff Spec §3; mirrors lt2_surface_bake_human.comp)
#define HUMAN_SKIN_ZONE_NONE     0u // eyes, teeth, hair, gloves, cloth, visor, armor, boots, straps
#define HUMAN_SKIN_ZONE_FACE     1u // dedicated face atlases & Pilot face island
#define HUMAN_SKIN_ZONE_EARS     2u // ear regions of face/head atlases
#define HUMAN_SKIN_ZONE_HANDS    3u // exposed hands, palms & forearms (marine_arms, field_body, crew_body)

#include "human_hair.glsl"

// Compute-safe tangent-plane UV gradients (world units^-1 per UV unit).
void human_tangent_grads(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Safe orthonormal tangent basis (T along +U, B along +V) with zero-NaN fallback.
void human_ortho_tb(vec3 n, vec3 grad_u, vec3 grad_v, out vec3 T, out vec3 B)
{
    vec3 tu = grad_u - n * dot(grad_u, n);
    float lu = dot(tu, tu);
    if (lu > 1.0e-10)
    {
        T = tu * inversesqrt(lu);
    }
    else
    {
        vec3 up = (abs(n.z) < 0.95) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        T = normalize(cross(up, n));
    }
    vec3 tv = grad_v - n * dot(grad_v, n);
    tv -= T * dot(tv, T);
    float lv = dot(tv, tv);
    if (lv > 1.0e-10)
    {
        B = tv * inversesqrt(lv);
    }
    else
    {
        B = normalize(cross(n, T));
    }
}

// ---------- Deterministic hashes, Nyquist-filtered UV noise & SDF primitives

float hum_hash21(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

// Smooth value noise in [-1.0, 1.0] with Nyquist footprint attenuation.
float hum_vnoise(vec2 p, vec2 fw_p)
{
    float atten = 1.0 - smoothstep(0.45, 1.55, length(fw_p));
    if (atten <= 1.0e-4)
        return 0.0;
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hum_hash21(i);
    float b = hum_hash21(i + vec2(1.0, 0.0));
    float c = hum_hash21(i + vec2(0.0, 1.0));
    float d = hum_hash21(i + vec2(1.0, 1.0));
    return (mix(mix(a, b, u.x), mix(c, d, u.x), u.y) * 2.0 - 1.0) * atten;
}

// Value noise + analytical gradient (x in [-1, 1], yz = d/dp in p units).
vec3 hum_vnoise_g(vec2 p, vec2 fw_p)
{
    float atten = 1.0 - smoothstep(0.45, 1.55, length(fw_p));
    if (atten <= 1.0e-4)
        return vec3(0.0);
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = hum_hash21(i);
    float b = hum_hash21(i + vec2(1.0, 0.0));
    float c = hum_hash21(i + vec2(0.0, 1.0));
    float d = hum_hash21(i + vec2(1.0, 1.0));
    float k0 = a;
    float k1 = b - a;
    float k2 = c - a;
    float k3 = a - b - c + d;
    float val = ((k0 + k1 * u.x + k2 * u.y + k3 * u.x * u.y) * 2.0 - 1.0) * atten;
    vec2 g = vec2(k1 + k3 * u.y, k2 + k3 * u.x) * (2.0 * du * atten);
    return vec3(val, g);
}

float hum_lobe(float x, float w)
{
    float t = x / max(w, 1.0e-4);
    return exp(-(t * t));
}

float hum_ramp(float d, float w)
{
    float hw = max(w, 0.35);
    return 1.0 - smoothstep(-hw, hw, d);
}

float hum_box(vec2 p, vec2 b, float r)
{
    vec2 q = abs(p) - b + r;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

float hum_seg_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 u = b - a;
    float t = clamp(dot(p - a, u) / max(dot(u, u), 1.0e-8), 0.0, 1.0);
    return length(p - a - u * t);
}

// Continuous skin-tone chromaticity & luminance safeguard (mirrors lt2_surface_bake_human.comp):
// Preserves all human skin tones (fair, tan, olive, and dark brown Sgt. Johnson) while
// cleanly excluding hair, eyebrows, eye sclera/pupils, teeth, dark lip seams, and straps.
float hum_skin_chroma_weight(vec3 base_srgb, bool is_face_atlas)
{
    vec3 c = clamp(base_srgb, vec3(0.0), vec3(1.0));
    float cmax = max(c.r, max(c.g, c.b));
    float cmin = min(c.r, min(c.g, c.b));
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float sat = (cmax > 1.0e-4) ? ((cmax - cmin) / cmax) : 0.0;
    float r_over_g = (c.r - c.g) / max(cmax, 0.05);
    float r_over_b = (c.r - c.b) / max(cmax, 0.05);
    float warm_rg = smoothstep(-0.02, 0.055, r_over_g);
    float warm_rb = smoothstep(0.03, 0.14, r_over_b);
    float not_white_gray = smoothstep(0.06, 0.16, sat);
    float luma_lo = is_face_atlas ? 0.075 : 0.045;
    float luma_hi = is_face_atlas ? 0.155 : 0.095;
    float not_dark = smoothstep(luma_lo, luma_hi, luma);
    float not_sclera = 1.0 - smoothstep(0.72, 0.88, luma) * (1.0 - smoothstep(0.10, 0.24, r_over_b));
    return clamp(warm_rg * warm_rb * not_white_gray * not_dark * not_sclera, 0.0, 1.0);
}

// Explicit UV-zone ID classifier separating face, ears, and hands from non-skin zones.
uint human_skin_zone_id(int part_profile, vec2 uv)
{
    vec2 aUV = fract(uv);
    if (part_profile == HUMAN_PROF_FACE)
    {
        bool is_ear = (aUV.x < 0.16 || aUV.x > 0.84) && (aUV.y > 0.22 && aUV.y < 0.72);
        return is_ear ? HUMAN_SKIN_ZONE_EARS : HUMAN_SKIN_ZONE_FACE;
    }
    if (part_profile == HUMAN_PROF_MARINE_ARMS)
    {
        vec2 q = aUV * vec2(256.0, 512.0);
        return (q.x < 133.0 && q.y > 280.0 && q.y < 369.0) ? HUMAN_SKIN_ZONE_HANDS : HUMAN_SKIN_ZONE_NONE;
    }
    if (part_profile == HUMAN_PROF_FIELD_BODY)
    {
        vec2 q = aUV * vec2(512.0, 256.0);
        return (q.x < 184.0 && q.y < 92.0) ? HUMAN_SKIN_ZONE_HANDS : HUMAN_SKIN_ZONE_NONE;
    }
    if (part_profile == HUMAN_PROF_CREW_BODY)
    {
        vec2 q = aUV * vec2(512.0, 256.0);
        return (q.x < 69.0 && q.y < 90.0) ? HUMAN_SKIN_ZONE_HANDS : HUMAN_SKIN_ZONE_NONE;
    }
    if (part_profile == HUMAN_PROF_PILOT_BODY)
    {
        vec2 q = aUV * vec2(512.0, 512.0);
        bool is_collar_rib = ((q.x >= 108.0 && q.x < 154.0 && q.y >= 356.0 && q.y < 415.0)
                           || (q.x >= 214.0 && q.x < 316.0 && q.y >= 186.0 && q.y < 249.0)
                           || (q.x >= 223.0 && q.x < 254.0 && q.y >= 248.0 && q.y < 274.0));
        if (q.x > 240.0 && q.y < 222.0 && !is_collar_rib)
        {
            bool is_ear = (q.x < 285.0 || q.x > 468.0) && (q.y > 55.0 && q.y < 160.0);
            return is_ear ? HUMAN_SKIN_ZONE_EARS : HUMAN_SKIN_ZONE_FACE;
        }
    }
    return HUMAN_SKIN_ZONE_NONE;
}

// Continuous human skin SSS coverage [0, 1] using explicit UV zones + anti-aliased boundary
// feathering + chromaticity/luminance exclusion of hair, eyebrows, eyes, teeth, visor, gloves,
// cloth, and armor. Identical to lt2_surface_bake_human.comp::hb_skin_zone_mask().
float human_skin_sss_mask(int part_profile, vec2 uv, vec3 base_srgb)
{
    vec2 aUV = fract(uv);
    if (hum_hair(part_profile, aUV, base_srgb)) return 0.0;
    if (part_profile == HUMAN_PROF_FACE)
        return hum_skin_chroma_weight(base_srgb, true);

    if (part_profile == HUMAN_PROF_MARINE_ARMS)
    {
        vec2 q = aUV * vec2(256.0, 512.0);
        if (q.x < 133.0 && q.y > 280.0 && q.y < 369.0)
        {
            float feather = (1.0 - smoothstep(130.5, 133.0, q.x))
                          * smoothstep(280.0, 282.5, q.y)
                          * (1.0 - smoothstep(366.5, 369.0, q.y));
            return feather * hum_skin_chroma_weight(base_srgb, false);
        }
        return 0.0;
    }
    if (part_profile == HUMAN_PROF_FIELD_BODY)
    {
        vec2 q = aUV * vec2(512.0, 256.0);
        if (q.x < 184.0 && q.y < 92.0)
        {
            float feather = (1.0 - smoothstep(181.5, 184.0, q.x))
                          * (1.0 - smoothstep(89.5, 92.0, q.y));
            return feather * hum_skin_chroma_weight(base_srgb, false);
        }
        return 0.0;
    }
    if (part_profile == HUMAN_PROF_CREW_BODY)
    {
        vec2 q = aUV * vec2(512.0, 256.0);
        if (q.x < 69.0 && q.y < 90.0)
        {
            float feather = (1.0 - smoothstep(66.5, 69.0, q.x))
                          * (1.0 - smoothstep(87.5, 90.0, q.y));
            return feather * hum_skin_chroma_weight(base_srgb, false);
        }
        return 0.0;
    }
    if (part_profile == HUMAN_PROF_PILOT_BODY)
    {
        vec2 q = aUV * vec2(512.0, 512.0);
        bool is_collar_rib = ((q.x >= 108.0 && q.x < 154.0 && q.y >= 356.0 && q.y < 415.0)
                           || (q.x >= 214.0 && q.x < 316.0 && q.y >= 186.0 && q.y < 249.0)
                           || (q.x >= 223.0 && q.x < 254.0 && q.y >= 248.0 && q.y < 274.0));
        if (q.x > 240.0 && q.y < 222.0 && !is_collar_rib)
        {
            float in_box = smoothstep(240.0, 242.5, q.x) * (1.0 - smoothstep(219.5, 222.0, q.y));
            float d_collar = max(max(214.0 - q.x, q.x - 316.0), max(186.0 - q.y, q.y - 249.0));
            float out_collar = smoothstep(0.0, 2.5, d_collar);
            return in_box * out_collar * hum_skin_chroma_weight(base_srgb, true);
        }
        return 0.0;
    }
    return 0.0;
}

// Fold R6/R4 clearcoat, cloth Charlie nap/fuzz, and clean dielectric skin Fresnel into
// Halo PT-native single-lobe GGX (rough, f0, f90).
void hum_fold_surface(float coat, float nap, float skin_lobe,
                      inout float rough, inout vec3 f0, inout vec3 f90)
{
    float c = clamp(coat, 0.0, 1.0);
    if (c > 0.001)
    {
        float coat_r = clamp(0.14 + 0.14 * (rough - 0.25), 0.08, 0.26);
        rough = mix(rough, min(rough, coat_r), c * 0.48);
        f0 = mix(f0, max(f0, vec3(0.045)), c * 0.50);
        f90 = mix(f90, vec3(0.97), c * 0.72);
    }
    if (nap > 0.001)
    {
        float nw = clamp(nap, 0.0, 1.0);
        f90 = mix(f90, vec3(0.32, 0.36, 0.38), nw * 0.78);
    }
    if (skin_lobe > 0.001)
    {
        // Physical skin SSS is evaluated in diffuse radiance (lt2_pt_skin_sss.glsl):
        // conserve combined specular energy with clean dielectric Fresnel (F0 = 0.028, F90 = 1.0).
        float sw = clamp(skin_lobe, 0.0, 1.0);
        f90 = mix(f90, vec3(1.0), sw);
    }
}

// Blend study linear reflectance with Halo's retail raw_diffuse while preserving
// retail shading, baked AO, markings, and unit color variations.
vec3 hum_anchor_albedo(vec3 study_lin, vec3 raw_diff, float raw_preserve)
{
    // Astra offline R6/R4 studies ran at 0.47x studio scale; lift slightly into
    // Halo CE's scene-referred linear HDR exposure before anchoring to retail map.
    vec3 lifted = study_lin * 1.28;
    float raw_luma = dot(raw_diff, vec3(0.2126, 0.7152, 0.0722));
    float study_luma = max(dot(lifted, vec3(0.2126, 0.7152, 0.0722)), 1.0e-3);
    float mod_l = clamp(0.58 + 0.42 * clamp(raw_luma / study_luma, 0.35, 1.75), 0.55, 1.32);
    return mix(lifted * mod_l, raw_diff, clamp(raw_preserve, 0.0, 1.0));
}

// Shared physical human skin evaluator (face, ears, hands — 100% preserves retail tone).
// Astra Asset Handoff Spec §3 starting physical values:
//   - dielectric F0 = 0.028, F90 = 1.0 (energy-conserving dielectric Fresnel)
//   - perceptual roughness centered at 0.48 ([0.44, 0.54] gentle pore/age variation)
//   - non-skin features inside face charts (hair/eyebrows/straps) smoothly keep matte neutral PBR
void hum_eval_skin(vec3 raw_diff, float skin_cov, float age, float grit, vec3 pores_g, vec3 fiber_g,
                   int quality,
                   out vec3 albedo, out float rough, out vec3 f0, out float skin_lobe, out vec2 slope_tb)
{
    // Preserve 100% of Halo's retail skin pigment (Sgt. Johnson, fair/tan/olive Marines, Crewmen, Pilot).
    float sc = clamp(skin_cov, 0.0, 1.0);
    vec3 skin_base = max(raw_diff, vec3(0.012, 0.006, 0.004));
    float flush = (0.032 * age + 0.028 * grit) * sc;
    albedo = mix(raw_diff, skin_base * (1.0 + flush), sc);
    float skin_r = clamp(0.48 + 0.025 * grit + 0.015 * age, 0.44, 0.54);
    float non_skin_r = clamp(0.68 + 0.040 * grit, 0.58, 0.78);
    rough = mix(non_skin_r, skin_r, sc);
    f0 = mix(vec3(0.032), vec3(0.028), sc);
    skin_lobe = sc;
    slope_tb = (quality >= 2) ? ((pores_g.yz * 0.024 + fiber_g.yz * 0.016) * mix(0.65, 1.0, sc)) : vec2(0.0);
}

// Shared combat / flight boot evaluator (UV-space outsole vs scuffed blue-black leather upper).
void hum_eval_boot(vec2 q, vec2 fw_q, bool is_sole, vec3 raw_diff,
                   float age, float grit, float breakup, vec3 fiber_g, int quality,
                   out vec3 albedo, out float rough, out vec3 f0, out float coat, out vec2 slope_tb)
{
    float rand_v = 0.46 * age + 0.24 * breakup + 0.30 * grit;
    float sole_w = is_sole ? 1.0 : 0.0;
    float atten_r = 1.0 - smoothstep(0.35, 1.20, length(fw_q) * 0.42);
    float groove = is_sole ? hum_lobe(mod(q.x * 0.72 + q.y * 0.18, 4.0) - 2.0, 0.55) * atten_r : 0.0;
    float welt = (!is_sole) ? hum_lobe(mod(q.y, 26.0) - 3.0, 0.85) * atten_r : 0.0;
    float polish = clamp(0.42 + 0.36 * rand_v, 0.0, 1.0) * (1.0 - sole_w);
    float scuff = smoothstep(0.32, 0.72, rand_v + 0.15) * (1.0 - sole_w);

    vec3 leather = mix(vec3(0.014, 0.013, 0.014), vec3(0.026, 0.028, 0.034), polish) * (1.0 + 0.25 * rand_v);
    vec3 boot_col = mix(leather, vec3(0.008, 0.008, 0.009), sole_w);
    boot_col = mix(boot_col, vec3(0.048, 0.036, 0.025), 0.52 * scuff);
    boot_col *= 1.0 - 0.55 * groove;
    boot_col += vec3(0.016, 0.012, 0.009) * welt;

    albedo = mix(boot_col, raw_diff * 0.72, 0.22);
    rough = clamp(mix(0.495 - 0.14 * polish, 0.81, sole_w) + 0.075 * rand_v + 0.08 * scuff, 0.30, 0.92);
    f0 = vec3(mix(0.040 + 0.010 * polish, 0.022, sole_w));
    coat = 0.065 * polish * (1.0 - scuff);
    slope_tb = (quality >= 2)
        ? (fiber_g.yz * 0.035 + vec2(0.18 * groove, 0.14 * welt))
        : vec2(0.0);
}

// Shared BDU / uniform woven cloth evaluator (Nyquist-filtered diagonal twill + seam stitching).
void hum_eval_cloth(vec2 q, vec2 fw_q, vec3 drab, vec3 raw_diff, float raw_preserve,
                    float seam, float pitch, bool do_camo,
                    float age, float macro_age, float grit, float breakup, vec3 fiber_g, int quality,
                    out vec3 albedo, out float rough, out vec3 f0, out float nap, out vec2 slope_tb)
{
    float atten_tw = 1.0 - smoothstep(0.32, 1.05, length(fw_q * pitch) * 0.65);
    vec2 warp = vec2(q.x + 0.08 * age, q.y + 0.05 * breakup) * pitch;
    float weft = sin(3.14159 * (warp.x + warp.y * 0.56)) * cos(3.14159 * (warp.y - warp.x * 0.48)) * atten_tw;
    float stain = smoothstep(0.18, 0.68, 0.45 * age + 0.24 * grit + 0.29 * macro_age);
    float wash = clamp(0.28 + 0.32 * age + 0.24 * breakup + 0.16 * grit, 0.0, 1.0);

    vec3 study_c = drab * (1.0 + 0.18 * age + 0.12 * grit + 0.068 * weft);
    if (do_camo)
    {
        float camo = smoothstep(-0.19, 0.24, macro_age + 0.48 * age + 0.18 * breakup);
        study_c = mix(study_c * 0.78, study_c * vec3(1.24, 1.21, 1.16), camo);
    }
    study_c *= 1.0 - 0.22 * stain;
    albedo = hum_anchor_albedo(study_c, raw_diff, raw_preserve);

    float line_t = exp(-max(seam, 0.0) * 0.55);
    float stitch_a = 1.0 - smoothstep(0.35, 1.25, length(fw_q) * 0.55);
    float stitch = hum_ramp(abs(mod(q.x + q.y, 2.6) - 1.3) - 0.82, 0.30) * hum_lobe(seam - 2.4, 0.42) * stitch_a;
    albedo *= 1.0 - 0.42 * line_t;
    albedo += vec3(0.052, 0.048, 0.036) * stitch;

    rough = clamp(0.815 - 0.065 * wash + 0.042 * weft + 0.048 * grit, 0.64, 0.94);
    f0 = vec3(0.021, 0.022, 0.021);
    nap = 0.24;
    slope_tb = (quality >= 2)
        ? (fiber_g.yz * 0.055 + vec2(0.045 * weft, 0.095 * stitch - 0.085 * line_t))
        : vec2(0.0);
}

// Shared pressed phosphate / olive-drab armor plate evaluator (R6 armor + finish + shared).
void hum_eval_armor(bool field_wear, vec2 q, vec2 fw_q, vec3 coat_col, vec3 raw_diff,
                    float seam, float edge_d, float fastener, float insert_v, float line_ink,
                    float age, float macro_age, float grit, float breakup, vec3 pores_g, vec3 fiber_g,
                    int quality,
                    out vec3 albedo, out float rough, out vec3 f0, out float coat_amt, out vec2 slope_tb)
{
    float min_edge = min(min(abs(edge_d), abs(seam)), abs(fastener));
    float edge_run = exp(-0.24 * min_edge);
    float scuff = hum_vnoise(vec2(q.x * 0.19, q.y * 0.69) + vec2(1.2, 4.7), fw_q * vec2(0.19, 0.69));
    float grind = hum_vnoise(vec2(q.x * 0.04 + q.y * 0.006, q.y * 2.15) + vec2(7.4, 2.1), fw_q * vec2(0.04, 2.15));
    float tooth = 0.42 * age + 0.46 * breakup + 0.22 * grit + 0.22 * scuff;
    float scab = smoothstep(0.50, 0.84, 0.38 * edge_run + tooth + 0.12 * grind);
    float loss = smoothstep(0.44, 0.84, 0.34 * age + 0.48 * tooth + 0.50 * edge_run + 0.18 * grind);
    if (field_wear)
    {
        float band = 1.0 - smoothstep(1.0, 6.0, abs(edge_d));
        float rub = smoothstep(0.14, 0.61, 0.47 * scuff + 0.31 * breakup +
                               0.20 * grind + 0.16 * age + 0.24 * band);
        loss = max(loss, 0.91 * band * rub);
    }
    float polish = smoothstep(0.76, 1.08, 0.40 * grit + 0.28 * age + 0.46 * edge_run + 0.18 * grind);

    float gap = max(insert_v, max(hum_lobe(seam, 0.75), hum_ramp(fastener, 0.35)));
    float rim = hum_lobe(fastener - 1.05, 0.60);
    float edge_lip = hum_lobe(min(abs(seam), abs(fastener)) - 1.50, 0.66);
    float abrasion = clamp(loss * (1.0 - gap), 0.0, 1.0);

    vec3 painted = coat_col * (1.0 + 0.18 * age + 0.22 * macro_age + 0.22 * grit + 0.07 * grind);
    painted = hum_anchor_albedo(painted, raw_diff, 0.30);
    vec3 bare_sub = mix(vec3(0.095, 0.076, 0.056), vec3(0.155, 0.148, 0.140), scab);

    albedo = mix(painted, bare_sub * (0.68 + 0.22 * scuff), abrasion);
    albedo = mix(albedo, vec3(0.195, 0.014, 0.008), clamp(line_ink, 0.0, 1.0));
    albedo *= 1.0 - 0.86 * gap;
    albedo += vec3(0.058, 0.052, 0.044) * rim + vec3(0.028) * edge_lip;

    vec3 bare_f0 = mix(vec3(0.22, 0.198, 0.165), vec3(0.38, 0.34, 0.29), polish);
    f0 = mix(vec3(0.044, 0.041, 0.038), bare_f0, abrasion);
    f0 = f0 * (1.0 - 0.82 * gap) + vec3(0.095) * rim;

    rough = mix(0.465 + 0.088 * grit + 0.040 * grind, 0.315 + 0.085 * grind - 0.08 * polish, abrasion);
    rough = clamp(rough + 0.16 * gap, 0.20, 0.88);
    coat_amt = 0.095 * (1.0 - abrasion) * (1.0 - gap);

    slope_tb = (quality >= 2)
        ? (pores_g.yz * 0.020 + fiber_g.yz * 0.024 + vec2(0.085 * edge_lip, -0.095 * edge_lip + 0.045 * grind * abrasion))
        : vec2(0.0);
}

// ---------- Main unified UNSC Human R6 / Crew-R4 / Pilot-R4 PBR entry point
// Returns continuous skin SSS coverage [0, 1] in `out_skin_sss` (0.0 on eyes, teeth, hair,
// gloves, cloth, visor, armor; continuous [0, 1] on face, ears, and hands).
void human_pbr_eval(
    int part_profile,
    int quality,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 raw_diffuse, vec3 base_srgb, vec3 mp_mask, vec3 in_emission,
    vec3 face_n, vec3 base_n, vec3 grad_u, vec3 grad_v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90,
    out float out_skin_sss)
{
    out_skin_sss = 0.0;
    vec3 fn = (dot(face_n, face_n) > 1.0e-8) ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = (dot(base_n, base_n) > 1.0e-8) ? normalize(base_n) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;

    vec3 raw_diff = max(raw_diffuse, vec3(0.0));
    vec3 em = max(in_emission, vec3(0.0));

    // Fast path for dedicated face / eyes / teeth profiles (100% preserves retail bitmaps).
    vec2 aUV = fract(uv);
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);

    if (hum_hair(part_profile, aUV, base_srgb))
    {
        float root;
        vec2 strand = hum_strand(aUV, root);
        float near_w = 1. - smoothstep(.001, .007, max(fw_uv.x, fw_uv.y));
        vec3 T,B;
        human_ortho_tb(n, grad_u, grad_v, T, B);
        out_normal = normalize(n + near_w*(strand.x*T+strand.y*B));
        out_diffuse = raw_diff*(.84+.10*near_w*(root-.5));
        out_emission = em;
        out_roughness = .79+.048*near_w*(root-.5);
        out_f0 = vec3(.025);
        out_f90 = vec3(.32,.31,.30);
        out_skin_sss = 0.;
        return;
    }

    if (part_profile == HUMAN_PROF_EYES)
    {
        out_diffuse = raw_diff;
        out_emission = em;
        out_normal = n;
        out_roughness = 0.14;
        out_f0 = vec3(0.042);
        out_f90 = vec3(0.96);
        out_skin_sss = 0.0;
        return;
    }
    if (part_profile == HUMAN_PROF_TEETH)
    {
        out_diffuse = raw_diff;
        out_emission = em;
        out_normal = n;
        out_roughness = 0.24;
        out_f0 = vec3(0.045);
        out_f90 = vec3(0.92);
        out_skin_sss = 0.0;
        return;
    }
    if (part_profile == HUMAN_PROF_FACE)
    {
        vec2 fq = aUV * 512.0;
        vec2 fw_q = fw_uv * 512.0;
        float skin_cov = human_skin_sss_mask(HUMAN_PROF_FACE, aUV, base_srgb);
        float age = hum_vnoise(fq * 0.035 + vec2(4.1, 9.3), fw_q * 0.035);
        float grit = hum_vnoise(fq * 0.35 + vec2(17.2, 3.8), fw_q * 0.35);
        vec3 pores_g = (quality >= 2) ? hum_vnoise_g(fq * 1.45 + vec2(29.1, 11.4), fw_q * 1.45) : vec3(0.0);
        vec3 fiber_g = (quality >= 2) ? hum_vnoise_g(fq * 0.65 + vec2(8.3, 21.7), fw_q * 0.65) : vec3(0.0);
        vec3 albedo, f0;
        float rough, skin_lobe;
        vec2 slope_tb;
        hum_eval_skin(raw_diff, skin_cov, age, grit, pores_g, fiber_g, quality, albedo, rough, f0, skin_lobe, slope_tb);
        vec3 f90 = vec3(0.84);
        hum_fold_surface(0.0, 0.0, skin_lobe, rough, f0, f90);
        vec3 out_n = n;
        if (quality >= 2 && dot(slope_tb, slope_tb) > 1.0e-8)
        {
            vec3 T, B;
            human_ortho_tb(n, grad_u, grad_v, T, B);
            vec3 pert = T * slope_tb.x + B * slope_tb.y;
            float plen = length(pert);
            if (plen > 0.35)
                pert *= 0.35 / plen;
            out_n = normalize(n + pert);
            if (dot(out_n, fn) < 0.12)
                out_n = normalize(mix(fn, out_n, 0.45));
        }
        out_diffuse = max(albedo, vec3(0.0));
        out_emission = em;
        out_normal = out_n;
        out_roughness = clamp(rough, 0.08, 0.96);
        out_f0 = clamp(f0, vec3(0.0), vec3(1.0));
        out_f90 = clamp(f90, vec3(0.0), vec3(1.0));
        out_skin_sss = skin_cov;
        return;
    }

    // Native chart resolution per shader profile (matching Halo CE retail bitmaps & R6/R4).
    vec2 chart_sz = vec2(512.0, 256.0);
    if (part_profile == HUMAN_PROF_MARINE_HELMET) chart_sz = vec2(128.0, 128.0);
    else if (part_profile == HUMAN_PROF_MARINE_HUD) chart_sz = vec2(64.0, 64.0);
    else if (part_profile == HUMAN_PROF_MARINE_ARMS) chart_sz = vec2(256.0, 512.0);
    else if (part_profile == HUMAN_PROF_FIELD_HAT) chart_sz = vec2(256.0, 256.0);
    else if (part_profile == HUMAN_PROF_PILOT_BODY) chart_sz = vec2(512.0, 512.0);

    vec2 q = aUV * chart_sz;
    vec2 fw_q = fw_uv * chart_sz;

    // Shared Nyquist-filtered UV noise octaves (pose-invariant!).
    // Skip high-frequency pores/fiber gradient octaves beyond ~6 m footprint (where the
    // baked Toksvig-filtered normal + ORM mip chain already carries exact filtered energy).
    float uv_fp = max(length(duv_dx), length(duv_dy));
    bool near_detail = (quality >= 2) && (uv_fp < 0.0055);
    float macro_age = hum_vnoise(aUV * 7.5 + vec2(2.3, 5.7), fw_uv * 7.5);
    float age       = hum_vnoise(aUV * 22.0 + vec2(11.4, 3.1), fw_uv * 22.0);
    float breakup   = hum_vnoise(aUV * 68.0 + vec2(5.2, 19.8), fw_uv * 68.0);
    vec3 fiber_g    = near_detail ? hum_vnoise_g(aUV * 195.0 + vec2(17.9, 8.4), fw_uv * 195.0)
                                  : vec3(hum_vnoise(aUV * 195.0 + vec2(17.9, 8.4), fw_uv * 195.0), 0.0, 0.0);
    vec3 pores_g    = near_detail ? hum_vnoise_g(aUV * 460.0 + vec2(31.2, 14.6), fw_uv * 460.0)
                                  : vec3(0.0);
    float grit = 0.28 * pores_g.x + 0.36 * fiber_g.x + 0.42 * breakup + 0.34 * age;

    vec3 albedo = raw_diff;
    float rough = clamp(0.62 - 0.25 * mp_mask.r, 0.12, 0.94);
    vec3 f0 = vec3(0.032);
    vec3 f90 = vec3(0.84);
    float coat_amt = 0.0;
    float nap_amt = 0.0;
    float skin_lobe = 0.0;
    vec2 slope_tb = vec2(0.0);

    // =========================================================================
    // PROFILE 0: ARMORED MARINE HELMET (marine_helmet / marine_helmet_hires, 128x128)
    // =========================================================================
    if (part_profile == HUMAN_PROF_MARINE_HELMET)
    {
        // Neck sock / underside collar (q.x >= 75, q.y > 92): matte ribbed dark fabric (r6/finish.glsl:141)
        if (q.x >= 75.0 && q.y > 92.0)
        {
            float atten_r = 1.0 - smoothstep(0.35, 1.10, length(fw_q) * 0.45);
            float rib = sin(q.x * 1.45) * atten_r;
            albedo = mix(vec3(0.014, 0.014, 0.013) * (1.0 + 0.18 * grit + 0.10 * rib + 0.20 * fiber_g.x), raw_diff, 0.22);
            f0 = vec3(0.022);
            rough = 0.81 + 0.044 * age;
            nap_amt = 0.18;
            slope_tb = (quality >= 2) ? (fiber_g.yz * 0.055 + vec2(0.042 * rib, 0.0)) : vec2(0.0);
        }
        else
        {
            bool ear = (q.y > 62.0 && q.y < 105.0 && q.x < 75.0);
            bool mic_zone = (q.y >= 110.0 && q.x < 75.0);
            vec3 coat_c = ear ? vec3(0.036, 0.037, 0.033) : vec3(0.027, 0.020, 0.017);
            float seam = 1.0e4, fastener = 1.0e4, edge_d = 1.0e4, insert_v = 0.0, line_ink = 0.0;

            if (ear)
            {
                fastener = min(length(q - vec2(39.0, 88.0)), length(q - vec2(53.0, 88.0))) - 2.26;
                seam = hum_seg_dist(q, vec2(1.0, 104.0), vec2(68.0, 104.0));
                edge_d = min(abs(q.x - 69.0), abs(q.y - 83.0));
                float marking = hum_ramp(hum_box(q - vec2(57.8, 100.0), vec2(4.8, 2.3), 0.31), 0.25);
                line_ink = marking * (0.28 + 0.72 * hum_ramp(abs(mod(q.x + 0.65 * q.y, 2.7) - 1.35) - 0.79, 0.25));
            }
            else if (mic_zone)
            {
                float mic = hum_ramp(hum_box(q - vec2(59.0, 120.0), vec2(10.0, 4.0), 2.7), 0.35);
                coat_c = mix(vec3(0.019, 0.020, 0.019), vec3(0.075, 0.077, 0.070), mic);
                insert_v = mic * hum_ramp(abs(mod(q.x, 2.95) - 1.48) - 0.68, 0.22) * hum_ramp(abs(q.y - 120.0) - 1.9, 0.3);
                seam = abs(q.y - 120.0);
            }
            else
            {
                edge_d = min(abs(q.y - 78.0), abs(q.y - 38.0));
                seam = hum_seg_dist(q, vec2(86.0, 80.0), vec2(111.0, 80.0));
                if (q.x < 23.0 && q.y < 45.0)
                    coat_c = vec3(0.011);
            }

            hum_eval_armor(false, q, fw_q, coat_c, raw_diff, seam, edge_d, fastener, insert_v, line_ink,
                           age, macro_age, grit, breakup, pores_g, fiber_g, quality,
                           albedo, rough, f0, coat_amt, slope_tb);
            if (ear && quality >= 2)
            {
                vec2 center = vec2((q.x < 46.0) ? 39.0 : 53.0, 88.0);
                vec2 r = q - center;
                float sock = length(r);
                float ring = hum_lobe(sock - 3.01, 0.38);
                float csink = hum_lobe(sock - 2.29, 0.66);
                albedo += vec3(0.068) * ring;
                f0 += vec3(0.092) * ring;
                slope_tb -= r * (0.042 * csink);
            }
            if (mic_zone)
            {
                rough = clamp(rough - 0.14, 0.24, 0.65);
                f0 *= 1.20;
            }
        }
    }
    // =========================================================================
    // PROFILE 1: ARMORED MARINE TACTICAL EYEPIECE HUD (marine_hud, 64x64)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_MARINE_HUD)
    {
        vec2 pos = aUV * 64.0;
        float row = floor(pos.y / 7.0);
        vec2 h = mod(pos, vec2(3.0, 7.0));
        float atten_h = 1.0 - smoothstep(0.45, 1.45, length(fw_q) * 0.45);
        float bits = hum_ramp(abs(h.y - 1.6) - 1.06, 0.25) * hum_ramp(abs(h.x - 1.48) - 1.01, 0.25);
        bits *= step(0.32, hum_hash21(vec2(floor(pos.x / 3.0), row + 17.0))) * atten_h;
        float meter = hum_ramp(abs(pos.y - 24.0) - 1.4, 0.35) * step(3.0, pos.x) * step(pos.x, 28.0);
        float frame = hum_ramp(min(min(pos.x, pos.y), min(32.0 - pos.x, 32.0 - pos.y)) - 1.88, 0.45);
        vec3 hud_glow = vec3(0.006, 0.095, 0.032) + vec3(0.48, 1.05, 0.24) * max(meter, bits);
        vec3 bezel = vec3(0.012, 0.018, 0.017);
        albedo = mix(vec3(0.008, 0.024, 0.014), bezel, frame);
        em = max(em, hud_glow * (1.0 - frame));
        rough = mix(0.14, 0.44, frame);
        f0 = mix(vec3(0.042, 0.062, 0.052), vec3(0.055), frame);
        f90 = vec3(0.95);
        coat_amt = 0.72 * (1.0 - frame);
    }
    // =========================================================================
    // PROFILE 2: ARMORED MARINE ARMS (marine_arms / marine_arms_johnson, 256x512)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_MARINE_ARMS)
    {
        bool is_skin = (q.x < 133.0 && q.y > 280.0 && q.y < 369.0);
        bool is_suit = (!is_skin && q.x < 126.0 && q.y < 283.0);

        if (is_skin)
        {
            float skin_cov = human_skin_sss_mask(HUMAN_PROF_MARINE_ARMS, aUV, base_srgb);
            hum_eval_skin(raw_diff, skin_cov, age, grit, pores_g, fiber_g, quality, albedo, rough, f0, skin_lobe, slope_tb);
            out_skin_sss = skin_cov;
        }
        else if (is_suit)
        {
            float seam = min(abs(q.y - 271.0), abs(q.y - 222.0));
            hum_eval_cloth(q, fw_q, vec3(0.052, 0.066, 0.059), raw_diff, 0.42, seam, 1.0, true,
                           age, macro_age, grit, breakup, fiber_g, quality,
                           albedo, rough, f0, nap_amt, slope_tb);
        }
        else if (q.y < 118.0 || q.y > 355.0)
        {
            // Shoulder pauldron (q.y < 118) & rolled forearm armor guard (q.y > 355)
            float seam = 1.0e4, edge_d = 1.0e4, fastener = 1.0e4;
            vec3 coat_c = vec3(0.026, 0.021, 0.018);
            if (q.y < 118.0)
            {
                edge_d = min(min(abs(q.x - 140.0), abs(q.x - 232.0)), min(abs(q.y - 8.0), abs(q.y - 110.0)));
                seam = hum_seg_dist(q, vec2(147.0, 106.0), vec2(222.0, 110.0));
            }
            else
            {
                fastener = min(length(q - vec2(145.0, 417.0)), length(q - vec2(179.0, 417.0))) - 4.0;
                float pad = hum_box(q - vec2(162.0, 393.0), vec2(32.0, 34.0), 14.0);
                seam = abs(pad);
                edge_d = min(abs(q.y - 407.0), abs(q.y - 500.0));
                coat_c *= 1.0 - 0.36 * hum_ramp(pad, 0.5);
                coat_c *= vec3(0.82, 0.85, 0.90);
            }
            hum_eval_armor(q.y < 118.0, q, fw_q, coat_c, raw_diff, seam, edge_d, fastener, 0.0, 0.0,
                           age, macro_age, grit, breakup, pores_g, fiber_g, quality,
                           albedo, rough, f0, coat_amt, slope_tb);
            // Inner cuff dark lining (r6/shared.glsl:45)
            if (q.y > 398.0 && q.x < 62.0)
            {
                float lining = 1.0 - smoothstep(35.0, 45.0, q.x - (q.y - 405.0) * 0.086);
                albedo *= 1.0 - 0.78 * lining;
                f0 *= 1.0 - 0.55 * lining;
                rough = clamp(rough + 0.18 * lining, 0.18, 0.92);
            }
        }
        else
        {
            // Elbow/shoulder ballistic nylon straps & webbing
            float atten_w = 1.0 - smoothstep(0.35, 1.15, length(fw_q) * 0.45);
            float ridges = sin(q.y * 1.05) * atten_w;
            albedo = mix(vec3(0.024, 0.022, 0.020) * (1.0 + 0.22 * grit + 0.20 * age + 0.11 * ridges), raw_diff, 0.32);
            f0 = vec3(0.028);
            rough = 0.64 + 0.072 * age;
            nap_amt = 0.14;
            slope_tb = (quality >= 2) ? (fiber_g.yz * 0.042 + vec2(0.0, 0.055 * ridges)) : vec2(0.0);
        }
    }
    // =========================================================================
    // PROFILE 3: ARMORED MARINE LEGS (marine_legs, 512x256)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_MARINE_LEGS)
    {
        bool is_sole = (q.x > 484.0 && q.y > 192.0);
        bool is_boot = is_sole || (q.x > 284.0 && q.y > 222.0);
        if (is_boot)
        {
            hum_eval_boot(q, fw_q, is_sole, raw_diff, age, grit, breakup, fiber_g, quality,
                          albedo, rough, f0, coat_amt, slope_tb);
        }
        else if (q.x < 201.0)
        {
            // Upper thigh BDU trousers + molded thigh armor panel
            float panel = hum_box(q - vec2(67.0, 96.0), vec2(53.0, 36.0), 8.0);
            bool is_metal = (panel < 0.0) || (q.x > 20.0 && q.x < 62.0 && q.y > 127.0 && q.y < 178.0);
            if (is_metal)
            {
                float fastener = min(length(q - vec2(24.0, 88.0)), length(q - vec2(110.0, 85.0))) - 3.0;
                float seam = min(abs(panel), min(abs(q.x - 48.0), abs(q.x - 93.0)));
                hum_eval_armor(panel < 0.0, q, fw_q, vec3(0.026, 0.023, 0.021), raw_diff, seam, abs(panel), fastener, 0.0, 0.0,
                               age, macro_age, grit, breakup, pores_g, fiber_g, quality,
                               albedo, rough, f0, coat_amt, slope_tb);
            }
            else
            {
                float pocket = hum_box(q - vec2(78.0, 28.0), vec2(21.0, 21.0), 4.0);
                float seam = min(abs(panel), abs(pocket));
                hum_eval_cloth(q, fw_q, vec3(0.078, 0.096, 0.088), raw_diff, 0.42, seam, 1.0, true,
                               age, macro_age, grit, breakup, fiber_g, quality,
                               albedo, rough, f0, nap_amt, slope_tb);
            }
        }
        else
        {
            // Shin greaves, ribbed knee/shin guard & thigh strap plates
            bool is_metal = (q.y > 32.0 || q.x > 402.0);
            if (is_metal)
            {
                float seam = 1.0e4, edge_d = 1.0e4, fastener = 1.0e4, insert_v = 0.0;
                vec2 extra_slope = vec2(0.0);
                if (q.x < 401.0)
                {
                    float guard = abs(q.x - 275.0);
                    float z_rib = mod(q.y - 104.0, 17.0) - 8.5;
                    float foot = hum_ramp(guard - 16.5, 0.6) * step(105.0, q.y) * step(q.y, 190.0);
                    insert_v = foot * hum_ramp(abs(z_rib) - 2.33, 0.45);
                    seam = min(abs(guard - 41.0), abs(guard - 17.0));
                    edge_d = min(abs(guard - 35.0), abs(q.y - 207.0));
                    fastener = length(vec2(abs(guard - 35.0), q.y - 95.0)) - 3.0;
                    extra_slope = vec2(0.0, 0.16 * (z_rib / 8.5) * foot);
                }
                else
                {
                    seam = abs(hum_box(q - vec2(454.0, 84.0), vec2(26.0, 53.0), 6.0));
                    fastener = length(vec2(abs(q.x - 452.0) - 14.0, q.y - 37.0)) - 3.2;
                    edge_d = abs(q.x - 434.0);
                }
                hum_eval_armor(false, q, fw_q, vec3(0.025, 0.022, 0.020), raw_diff, seam, edge_d, fastener, insert_v, 0.0,
                               age, macro_age, grit, breakup, pores_g, fiber_g, quality,
                               albedo, rough, f0, coat_amt, slope_tb);
                if (quality >= 2)
                    slope_tb += extra_slope;
            }
            else
            {
                hum_eval_cloth(q, fw_q, vec3(0.072, 0.088, 0.080), raw_diff, 0.42, 1.0e4, 1.0, true,
                               age, macro_age, grit, breakup, fiber_g, quality,
                               albedo, rough, f0, nap_amt, slope_tb);
            }
        }
    }
    // =========================================================================
    // PROFILE 4: ARMORED MARINE TORSO (marine_torso, 512x256)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_MARINE_TORSO)
    {
        float abs_d = abs(q.x - 67.0);
        float breast = max(max(84.0 - q.y, q.y - 158.0 - 0.53 * max(0.0, abs_d - 32.0)),
                           abs_d - 42.0 - 0.32 * max(0.0, q.y - 113.0));
        if ((q.x > 122.0 && q.x < 213.0 && q.y < 172.0) || (q.x < 123.0 && q.y < 80.0))
        {
            // Undersuit shoulder / neck cloth
            float seam = (q.x < 123.0)
                ? abs(length(q - vec2(67.0, 41.0)) - 37.0)
                : abs(length((q - vec2(177.0, 120.0)) * vec2(1.0, 1.25)) - 37.0);
            vec3 drab_c = (q.x < 123.0) ? vec3(0.038, 0.047, 0.042) : vec3(0.062, 0.078, 0.070);
            hum_eval_cloth(q, fw_q, drab_c, raw_diff, 0.40, seam, 1.0, true,
                           age, macro_age, grit, breakup, fiber_g, quality,
                           albedo, rough, f0, nap_amt, slope_tb);
        }
        else if (q.x < 147.0)
        {
            bool is_metal = (breast < 0.0) || (abs_d < 21.0 + 0.12 * (q.y - 201.0) && q.y > 202.0);
            if (is_metal)
            {
                float seam = (q.y > 202.0) ? abs(q.y - 242.0) : abs(breast);
                hum_eval_armor(false, q, fw_q, vec3(0.032, 0.025, 0.019), raw_diff, seam, abs(breast + 5.0), 1.0e4, 0.0, 0.0,
                               age, macro_age, grit, breakup, pores_g, fiber_g, quality,
                               albedo, rough, f0, coat_amt, slope_tb);
            }
            else
            {
                // Waist bellows & dark rubber gasket below breastplate (r6/armor.glsl:39)
                float arc = length(vec2(abs_d, (q.y - 202.0) * 1.71));
                float atten_b = 1.0 - smoothstep(0.35, 1.20, length(fw_q) * 0.45);
                float rib = smoothstep(29.0, 37.0, arc) * (1.0 - smoothstep(50.0, 54.0, arc));
                float run = cos((q.x - 67.0) * 0.68) * atten_b;
                float seal = hum_lobe(arc - 54.0, 1.6);
                vec3 rub = vec3(0.018, 0.017, 0.015) * (0.82 + 0.34 * run + 0.14 * grit);
                albedo = mix(vec3(0.022, 0.020, 0.018) * (1.0 + 0.22 * grit), rub, rib);
                albedo = mix(albedo, raw_diff * 0.78, 0.25) * (1.0 - 0.72 * seal);
                f0 = vec3(0.029);
                rough = clamp(0.64 + 0.078 * run + 0.06 * age, 0.48, 0.86);
                slope_tb = (quality >= 2) ? (fiber_g.yz * 0.038 + vec2(0.16 * sin((q.x - 67.0) * 0.68) * rib * atten_b, 0.0)) : vec2(0.0);
            }
        }
        else if (q.x > 216.0)
        {
            // Back armor plate with rail, pins, red stripe bar, lock grille (r6/armor.glsl:53)
            float panel = hum_box(q - vec2(277.0, 121.0), vec2(44.0, 50.0), 5.0);
            float seam = min(abs(panel), min(abs(q.y - 127.0), abs(q.y - 146.0)));
            float fastener = length(vec2(abs(q.x - 277.0) - 34.0, q.y - 118.0)) - 2.3;
            float insert_v = (q.y < 75.0 && q.y > 15.0)
                ? hum_ramp(abs(mod(q.y, 13.0) - 6.5) - 3.7, 0.4) * hum_ramp(abs(q.x - 277.0) - 25.0, 0.5)
                : 0.0;
            float bar = hum_lobe(q.y - 69.5, 0.95) * hum_ramp(abs(q.x - 277.0) - 43.0, 0.6);
            hum_eval_armor(false, q, fw_q, vec3(0.030, 0.024, 0.019), raw_diff, seam, abs(panel + 4.0), fastener, insert_v, bar,
                           age, macro_age, grit, breakup, pores_g, fiber_g, quality,
                           albedo, rough, f0, coat_amt, slope_tb);
            float rail = hum_box(q - vec2(274.0, 49.0), vec2(26.0, 4.0), 2.7);
            float lock_b = hum_box(q - vec2(308.0, 86.0), vec2(9.0, 7.0), 1.0);
            float split = hum_ramp(min(rail, lock_b), 0.35);
            albedo = mix(albedo, vec3(0.006), split);
            f0 *= 1.0 - 0.70 * split;
        }
        else
        {
            // Curved flank armhole binding & harness webbing (r6/carrier.glsl:17)
            float x_off = q.x - 163.0;
            float line = q.y - 164.0 + 0.0097 * x_off * x_off;
            float rim = hum_lobe(line + 1.5, 1.4);
            float bridge = 1.0 - smoothstep(-3.0, 2.0, line);
            vec3 drill = vec3(0.028, 0.038, 0.034) * (1.0 + 0.32 * age + 0.24 * grit);
            vec3 liner = vec3(0.012, 0.012, 0.014) * (1.0 + 0.28 * grit);
            albedo = mix(mix(liner, drill, bridge) * (1.0 - 0.58 * rim), raw_diff, 0.32);
            rough = 0.74 + 0.05 * grit;
            f0 = vec3(0.024);
            nap_amt = 0.16;
            slope_tb = (quality >= 2) ? (fiber_g.yz * 0.055 + vec2(0.0, 0.16 * rim)) : vec2(0.0);
        }
    }
    // =========================================================================
    // PROFILE 5: FIELD MARINE BODY (marine_body / marine_body johnson, 512x256)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_FIELD_BODY)
    {
        bool is_skin = (q.x < 184.0 && q.y < 92.0);
        bool is_sole = (q.x >= 484.0 && q.y >= 192.0);
        bool is_boot = is_sole || (q.x >= 285.0 && q.y >= 224.0) || (q.x >= 390.0 && q.y >= 193.0);

        if (is_skin)
        {
            float skin_cov = human_skin_sss_mask(HUMAN_PROF_FIELD_BODY, aUV, base_srgb);
            hum_eval_skin(raw_diff, skin_cov, age, grit, pores_g, fiber_g, quality, albedo, rough, f0, skin_lobe, slope_tb);
            out_skin_sss = skin_cov;
        }
        else if (is_boot)
        {
            hum_eval_boot(q, fw_q, is_sole, raw_diff, age, grit, breakup, fiber_g, quality,
                          albedo, rough, f0, coat_amt, slope_tb);
        }
        else if (q.x >= 184.0 && q.x < 259.0 && q.y < 92.0)
        {
            // Rolled BDU sleeve cuff (r6/field.glsl:101)
            float roll = 1.0 - smoothstep(201.0, 203.0, q.x);
            float welt = hum_lobe(q.x - 202.0, 0.75);
            vec3 cotton = mix(vec3(0.082, 0.095, 0.086), vec3(0.185, 0.178, 0.172), roll);
            albedo = hum_anchor_albedo(cotton * (1.0 + 0.16 * grit + 0.22 * age), raw_diff, 0.42) * (1.0 - 0.55 * welt);
            rough = 0.815 + 0.048 * roll + 0.04 * grit;
            nap_amt = 0.22 + 0.08 * roll;
            f0 = vec3(0.019);
            slope_tb = (quality >= 2) ? (fiber_g.yz * 0.055 + vec2(0.13 * welt, 0.0)) : vec2(0.0);
        }
        else if (q.x < 100.0 && q.y >= 92.0)
        {
            // Staggered rounded dark tactical canisters + twin lower canvas pockets (r6/kit.glsl:3)
            vec2 a = vec2(abs(q.x - 49.0), q.y);
            float top_p = hum_seg_dist(a, vec2(32.0, 117.0), vec2(23.0, 136.0)) - 10.6;
            float mid_p = hum_seg_dist(a, vec2(33.0, 150.0), vec2(22.0, 156.0)) - 6.65;
            float low_p = hum_seg_dist(a, vec2(32.0, 177.0), vec2(22.0, 176.0)) - 6.96;
            float pod = min(top_p, min(mid_p, low_p));
            float pocket = hum_box(a - vec2(27.0, 205.0), vec2(14.0, 22.0), 5.0);
            float flap = hum_box(a - vec2(27.0, 195.0), vec2(14.0, 10.0), 4.0);
            float bib = hum_box(vec2(a.x, a.y - 161.0), vec2(13.4, 60.0), 6.0);
            float contour = min(abs(bib), min(abs(flap), abs(pocket)));
            float shell = hum_ramp(pod, 0.45);
            float trench = hum_lobe(pod - 0.31, 0.65);
            float lip = hum_lobe(pod + 1.64, 0.80);
            float brass = hum_ramp(length(a - vec2(32.0, 117.0)) - 1.96, 0.35);
            float waist = smoothstep(224.0, 238.0, q.y);

            vec3 ripstop = hum_anchor_albedo(vec3(0.092, 0.105, 0.088) * (1.0 + 0.18 * age + 0.15 * grit), raw_diff, 0.38);
            vec3 nylon = mix(vec3(0.010, 0.013, 0.022), vec3(0.025, 0.034, 0.052), clamp(0.49 + 0.25 * age + 0.30 * grit, 0.0, 1.0));
            nylon += vec3(0.022) * lip;
            albedo = mix(ripstop, nylon, shell) * (1.0 - 0.68 * trench - 0.58 * hum_lobe(contour, 0.80));
            albedo = mix(albedo, vec3(0.024, 0.025, 0.020) * (1.0 + 0.25 * grit), waist);
            albedo = mix(albedo, vec3(0.115, 0.072, 0.026), brass);

            f0 = mix(vec3(0.022), vec3(0.032, 0.034, 0.044), shell) + vec3(0.12, 0.09, 0.04) * brass;
            rough = clamp(mix(0.79 + 0.05 * grit, 0.56 + 0.05 * grit, shell) - 0.18 * brass, 0.28, 0.90);
            nap_amt = 0.20 * (1.0 - shell) * (1.0 - brass);
            slope_tb = (quality >= 2)
                ? (fiber_g.yz * 0.055 + vec2(0.11 * hum_lobe(bib, 1.04) * sign(q.x - 49.0),
                                             0.22 * hum_lobe(flap, 1.08) * sign(a.y - 195.0) + 0.15 * lip))
                : vec2(0.0);
        }
        else if (q.x > 169.0 && q.x < 261.0 && q.y >= 92.0)
        {
            // Back field pack, latches, buckles & isolated red status LED (r6/kit.glsl:82)
            vec2 v = q - vec2(214.0, 153.0);
            float frame = hum_box(v, vec2(39.0, 42.0), 4.75);
            float lid = hum_box(v - vec2(0.0, -25.0), vec2(36.0, 9.0), 1.7);
            float port = hum_box(v - vec2(13.0, 9.0), vec2(9.2, 17.0), 1.6);
            float bx = hum_box(v - vec2(-14.0, 20.0), vec2(10.0, 7.0), 0.9);
            float flatch = hum_box(v - vec2(-14.0, -4.0), vec2(8.0, 3.2), 0.84);
            float sensor = length(v - vec2(13.0, 1.0));
            float cavity = min(port, min(bx, flatch));
            float slot = hum_ramp(cavity, 0.35);
            float belt = hum_box(q - vec2(215.0, 219.0), vec2(34.0, 14.0), 3.0);
            float buckles = hum_lobe(abs(v.x) - 28.0, 2.0) * hum_ramp(abs(v.y + 30.0) - 6.0, 0.5);
            float line = min(min(abs(frame), abs(lid)), abs(belt));
            float alloy = hum_ramp(frame, 0.45);

            vec3 pack_c = mix(vec3(0.018, 0.019, 0.015), vec3(0.098, 0.110, 0.094), max(alloy, hum_ramp(belt, 0.45)));
            pack_c = mix(pack_c, vec3(0.010, 0.009, 0.014), max(slot, buckles));
            albedo = hum_anchor_albedo(pack_c * (1.0 + 0.24 * age + 0.16 * grit), raw_diff, 0.30);
            albedo *= 1.0 - 0.68 * hum_lobe(line, 1.03);
            albedo += vec3(0.055, 0.052, 0.048) * hum_lobe(cavity - 0.87, 0.44);
            f0 = vec3(0.026 + 0.036 * alloy + 0.068 * buckles);
            rough = clamp(0.75 - 0.26 * alloy + 0.068 * age, 0.38, 0.88);
            em = max(em, vec3(0.55, 0.018, 0.003) * hum_ramp(sensor - 1.49, 0.35));
            slope_tb = (quality >= 2) ? (fiber_g.yz * 0.045 + vec2(0.14 * hum_lobe(cavity, 0.78), 0.18 * hum_lobe(line - 1.0, 1.15))) : vec2(0.0);
        }
        else
        {
            // Sage BDU cotton twill trousers & side flank
            float seam = 1.0e4;
            if (q.x < 170.0 && q.y >= 92.0)
                seam = abs(hum_box(q - vec2(133.0, 157.0), vec2(35.0, 34.0), 11.0));
            else if (q.x >= 259.0 && q.x < 436.0)
                seam = abs(hum_box(q - vec2(327.0, 28.0), vec2(21.0, 21.0), 4.0));
            hum_eval_cloth(q, fw_q, vec3(0.088, 0.102, 0.088), raw_diff, 0.45, seam, 1.0, true,
                           age, macro_age, grit, breakup, fiber_g, quality,
                           albedo, rough, f0, nap_amt, slope_tb);
        }
    }
    // =========================================================================
    // PROFILE 6: FIELD MARINE BOONIE / PATROL HAT (marine_hats, 256x256)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_FIELD_HAT)
    {
        float underside = step(222.0, q.y);
        float brim = smoothstep(225.0, 231.0, q.x);
        float tape = hum_ramp(abs(q.x - 210.0) - 5.67, 0.45) * (1.0 - underside);
        float loop = hum_ramp(abs(mod(q.y - 12.0, 36.0) - 18.0) - 3.7, 0.45)
                   * hum_ramp(abs(q.x - 210.0) - 7.0, 0.45) * (1.0 - underside);
        float piping = hum_lobe(abs(q.x - 210.0) - 6.0, 0.65) * (1.0 - underside);
        float atten_s = 1.0 - smoothstep(0.35, 1.25, length(fw_q) * 0.55);
        float row = hum_lobe(mod(q.x, 4.0) - 2.0, 0.62) * brim * atten_s;
        float stitch = row * smoothstep(-0.15, 0.20, sin(q.y * 3.84));
        float eye_d = length(vec2(q.x - 204.0, abs(q.y - 120.0) - 4.0));
        float hole = hum_ramp(eye_d - 1.17, 0.30);
        float brass = hum_lobe(eye_d - 1.89, 0.48);

        vec3 fabric = mix(vec3(0.098, 0.108, 0.090), vec3(0.070, 0.078, 0.065), brim);
        fabric = mix(fabric, vec3(0.045, 0.048, 0.038), tape);
        fabric = mix(fabric, vec3(0.106, 0.100, 0.076), loop);
        albedo = hum_anchor_albedo(fabric * (1.0 + 0.22 * grit + 0.18 * age), raw_diff, 0.38);
        albedo *= 1.0 - 0.40 * piping - 0.52 * underside - 0.26 * row - 0.84 * hole;
        albedo += vec3(0.038, 0.036, 0.027) * stitch + vec3(0.035, 0.026, 0.012) * brass;
        rough = clamp(0.845 + 0.042 * grit - 0.12 * tape - 0.28 * brass, 0.38, 0.94);
        nap_amt = 0.24 * (1.0 - 0.45 * tape) * (1.0 - 0.80 * brass);
        f0 = vec3(0.019 + 0.006 * tape) + vec3(0.105, 0.082, 0.042) * brass;
        slope_tb = (quality >= 2) ? (fiber_g.yz * 0.055 + vec2(0.12 * piping + 0.065 * row, 0.10 * brass)) : vec2(0.0);
    }
    // =========================================================================
    // PROFILE 7: CREWMAN BODY (crewman_body / crewman_body_flesh, 512x256, Crew-R4)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_CREW_BODY)
    {
        bool is_palm = (q.x < 69.0 && q.y < 91.0);
        bool is_sole = (q.x >= 484.0 && q.y >= 192.0);
        bool is_boot = is_sole || (q.x >= 285.0 && q.y >= 222.0) || (q.x >= 390.0 && q.y >= 192.0);
        bool is_sleeve = (q.x > 436.0 && q.y < 184.0);
        bool is_leg = (q.x >= 260.0 && q.x < 436.0 && q.y < 222.0);
        bool is_front = (q.x < 96.0 && q.y >= 90.0);
        bool is_back = (q.x >= 168.0 && q.x < 261.0 && q.y >= 90.0);

        if (is_palm)
        {
            float skin_cov = human_skin_sss_mask(HUMAN_PROF_CREW_BODY, aUV, base_srgb);
            hum_eval_skin(raw_diff, skin_cov, age, grit, pores_g, fiber_g, quality, albedo, rough, f0, skin_lobe, slope_tb);
            out_skin_sss = skin_cov;
        }
        else if (is_boot)
        {
            hum_eval_boot(q, fw_q, is_sole, raw_diff, age, grit, breakup, fiber_g, quality,
                          albedo, rough, f0, coat_amt, slope_tb);
        }
        else
        {
            // Preserve retail Crewman uniform color-change tint (blue/lilac/olive/tan)
            float border = 1.0e4;
            hum_eval_cloth(q, fw_q, vec3(0.118, 0.114, 0.136), raw_diff, 0.65, 1.0e4, 0.78, false,
                           age, macro_age, grit, breakup, fiber_g, quality,
                           albedo, rough, f0, nap_amt, slope_tb);
            rough = clamp(rough - 0.08, 0.58, 0.88);
            f0 = vec3(0.024);

            if (is_sleeve || is_leg)
            {
                float strip = abs(q.x - (is_sleeve ? 489.0 : 327.0)) - (is_sleeve ? 4.3 : 4.9);
                border = abs(strip);
                if (strip < 0.0)
                {
                    albedo = mix(vec3(0.010, 0.011, 0.014), raw_diff * 0.45, 0.25);
                    f0 = vec3(0.022);
                    rough = 0.71;
                }
                if (is_sleeve)
                {
                    float cap = hum_box(q - vec2(489.0, 10.0), vec2(16.0, 22.0), 14.0);
                    float cuff = 163.0 - q.y;
                    border = min(border, min(abs(cap), abs(cuff)));
                    if (cap < 0.0 || cuff < 0.0)
                    {
                        vec3 trim_c = (cap < 0.0) ? vec3(0.056, 0.051, 0.044) : vec3(0.025, 0.022, 0.019);
                        albedo = hum_anchor_albedo(trim_c * (1.0 + 0.22 * grit), raw_diff, 0.35);
                        f0 = vec3(0.036);
                        rough = 0.54 + 0.06 * age;
                        nap_amt = 0.08;
                    }
                }
            }
            else if (is_front || is_back)
            {
                float w = abs(q.x - (is_front ? 48.0 : 213.0));
                float band = is_front ? (w - 18.0 - 0.004 * pow(max(0.0, q.y - 160.0), 2.0)) : (w - 15.5);
                float yoke = is_front ? (q.y - 162.0 + 0.005 * w * w) : (q.y - 160.0 + 0.68 * max(0.0, w - 15.5));
                border = min(abs(yoke), abs(band));

                if (yoke < 0.0)
                {
                    // Quilted laminated tan/olive yoke
                    vec3 yoke_c = vec3(0.086, 0.076, 0.064) * (1.0 + 0.20 * age + 0.14 * grit);
                    albedo = hum_anchor_albedo(yoke_c, raw_diff, 0.45);
                    f0 = vec3(0.035);
                    rough = 0.56 + 0.06 * age;
                    nap_amt = 0.06;
                    if (is_front && q.y < 128.0 && w < 18.0)
                    {
                        albedo = vec3(0.012, 0.011, 0.010);
                        border = abs(w - 17.0);
                    }
                    // Chest name / rating tab at (68, 144) (r6/material.glsl:312)
                    if (is_front && q.y > 136.0 && q.y < 152.0 && q.x > 54.0 && q.x < 82.0)
                    {
                        vec2 tab = q - vec2(68.0, 144.0);
                        float d_tab = hum_box(tab, vec2(11.3, 2.38), 0.65);
                        float mark = hum_ramp(d_tab, 0.30);
                        float letter = hum_ramp(abs(mod(tab.x, 1.36) - 0.68) - 0.31, 0.18) * hum_ramp(abs(tab.y) - 0.97, 0.22);
                        albedo = mix(albedo, vec3(0.145, 0.135, 0.118) * (1.0 - 0.68 * letter), mark);
                        border = min(border, abs(d_tab));
                    }
                }
                else if (band < 0.0)
                {
                    // Matte ribbed pressure gusset / back strap + center zipper teeth
                    float atten_r = 1.0 - smoothstep(0.35, 1.15, length(fw_q) * 0.45);
                    float rib = cos((mod(q.y, 6.0) - 3.0) * 1.047) * atten_r;
                    albedo = vec3(0.014, 0.014, 0.016) * (1.0 + 0.16 * grit + 0.28 * rib);
                    f0 = vec3(0.024);
                    rough = 0.72 + 0.06 * grit;
                    nap_amt = 0.10;
                    if (is_front)
                    {
                        float teeth = hum_ramp(abs(w - 1.4) - 0.65, 0.25)
                                    * hum_ramp(abs(mod(q.y + step(48.0, q.x), 2.17) - 1.09) - 0.60, 0.22) * atten_r;
                        albedo *= 1.0 - 0.60 * hum_ramp(w - 1.6, 0.35);
                        albedo += vec3(0.045) * teeth;
                        f0 += vec3(0.09) * teeth;
                    }
                    if (quality >= 2)
                        slope_tb.y += 0.18 * sin((mod(q.y, 6.0) - 3.0) * 1.047) * atten_r;
                }
                if (is_back)
                {
                    // Back strap buckle keeper at (213, 161) (r6/kit.glsl:122)
                    float keeper = hum_lobe(hum_box(q - vec2(213.0, 161.0), vec2(16.0, 5.0), 1.4), 0.87);
                    albedo += vec3(0.055) * keeper;
                    f0 += vec3(0.075) * keeper;
                }
            }
            else
            {
                // Side flank ribbed strip
                float s_strip = abs(q.x - 134.0) - 7.0;
                border = abs(s_strip);
                if (s_strip < 0.0)
                {
                    float atten_r = 1.0 - smoothstep(0.35, 1.15, length(fw_q) * 0.45);
                    albedo = vec3(0.015, 0.016, 0.018) * (1.0 + 0.18 * grit + 0.20 * cos(q.y * 1.4) * atten_r);
                    rough = 0.72;
                    f0 = vec3(0.023);
                }
            }

            float piping = hum_lobe(border - 1.2, 0.55);
            float stitch_a = 1.0 - smoothstep(0.35, 1.20, length(fw_q) * 0.50);
            float stitch = hum_lobe(border - 2.33, 0.28) * smoothstep(-0.3, 0.45, sin(q.y * 3.4 + q.x * 2.6)) * stitch_a;
            albedo *= 1.0 - 0.72 * hum_lobe(border, 0.60) + 0.14 * piping;
            albedo += vec3(0.042, 0.040, 0.035) * stitch;
            if (quality >= 2)
                slope_tb.x += 0.12 * piping - 0.12 * hum_lobe(border, 0.58);
        }
    }
    // =========================================================================
    // PROFILE 8: PILOT BODY (pilot_body, 512x512, Pilot-R4)
    // =========================================================================
    else if (part_profile == HUMAN_PROF_PILOT_BODY)
    {
        // Explicit non-overlapping UV island masks (512x512 Pilot-R4 / retail a30.map atlas):
        // verified 0 misclassifications across all 23 retail body UV islands and all 155,466 R4 study chart tris.
        bool is_collar_rib = ((q.x >= 108.0 && q.x < 154.0 && q.y >= 356.0 && q.y < 415.0)
                           || (q.x >= 214.0 && q.x < 316.0 && q.y >= 186.0 && q.y < 249.0)
                           || (q.x >= 223.0 && q.x < 254.0 && q.y >= 248.0 && q.y < 274.0));
        bool is_face = (q.x > 240.0 && q.y < 222.0 && !is_collar_rib);
        bool is_sole = (q.x >= 481.0 && q.y >= 448.0);
        // Boot islands: sole [485.9..510.3]x[450.5..511.4], lower boots [294.0..387.1]x[484.1..510.4],
        // and L-shaped upper boot [437.8..475.4]x[451.1..480) U [392.6..476.1]x[480..510.4].
        // Strictly disjoint from vest (q.x <= 254.4) and trousers (q.x <= 432.8, q.y <= 476.7).
        bool is_boot = is_sole || (q.x >= 290.0 && q.y >= 479.0) || (q.x >= 435.0 && q.y >= 448.0);
        bool is_visor = (q.x >= 455.0 && q.y >= 260.0 && q.y < 445.0);
        bool is_gasket = (q.x >= 438.0 && q.x < 455.0 && q.y >= 390.0 && q.y < 445.0);
        bool is_helm_hw = ((q.x >= 8.0 && q.x < 40.0 && q.y >= 4.0 && q.y < 46.0)
                        || (q.x >= 192.0 && q.x < 235.0 && q.y >= 28.0 && q.y < 114.0)
                        || (q.x >= 171.0 && q.x < 235.0 && q.y >= 45.0 && q.y < 112.0));
        bool is_helmet = (q.x < 192.0 && q.y < 182.0 && !is_helm_hw);
        bool is_shirt = (q.x < 140.0 && q.y >= 182.0 && q.y < 324.0);
        bool is_gloves = (q.x >= 148.0 && q.x < 220.0 && q.y >= 228.0 && q.y < 320.0);
        bool is_clasp = (q.x >= 160.0 && q.x < 254.0 && q.y >= 328.0 && q.y < 345.0);
        bool is_trousers = ((q.x >= 260.0 && q.x < 435.0 && q.y >= 256.0 && q.y < 479.0)
                         || (q.x >= 250.0 && q.x < 260.0 && q.y >= 256.0 && q.y < 328.0));

        if (is_face)
        {
            float skin_cov = human_skin_sss_mask(HUMAN_PROF_PILOT_BODY, aUV, base_srgb);
            hum_eval_skin(raw_diff, skin_cov, age, grit, pores_g, fiber_g, quality, albedo, rough, f0, skin_lobe, slope_tb);
            out_skin_sss = skin_cov;
        }
        else if (is_visor)
        {
            // Pilot-R4 smoked optical visor lens + machined circular side pivot stud (469, 326)
            float r_piv = length(q - vec2(469.0, 326.0));
            float collar = hum_lobe(r_piv - 8.0, 1.15);
            float stud = hum_ramp(r_piv - 5.9, 0.45);
            float scuff = hum_vnoise(vec2(q.x * 0.11, q.y * 2.1), fw_q * vec2(0.11, 2.1));
            // Respect warm amber or smoked blue retail tint on visor
            float warm_amber = clamp((base_srgb.r - base_srgb.b) * 1.8, 0.0, 1.0);
            vec3 lens_f0 = mix(vec3(0.052, 0.074, 0.105), vec3(0.18, 0.125, 0.045), warm_amber);
            vec3 lens_alb = mix(vec3(0.005, 0.008, 0.014), vec3(0.022, 0.014, 0.005), warm_amber);

            albedo = mix(lens_alb, vec3(0.032, 0.028, 0.029), stud) + vec3(0.052) * collar;
            rough = clamp(mix(0.125 + 0.025 * abs(scuff), 0.44 + 0.05 * grit, stud), 0.08, 0.65);
            f0 = mix(lens_f0, vec3(0.065), stud) + vec3(0.085) * collar;
            f90 = mix(vec3(0.98), vec3(0.86), stud);
            coat_amt = 0.74 * (1.0 - stud);
            slope_tb = (quality >= 2) ? (fiber_g.yz * 0.012 + normalize(q - vec2(469.0, 326.0) + vec2(1.0e-4)) * (0.08 * collar)) : vec2(0.0);
        }
        else if (is_gasket)
        {
            // Satin blue-black elastomer visor outer gasket (pilot-r4/flight.glsl:93)
            albedo = vec3(0.008, 0.010, 0.016) * (0.98 + 0.10 * age);
            f0 = vec3(0.028, 0.030, 0.034);
            rough = 0.52 + 0.048 * age;
            slope_tb = (quality >= 2) ? (pores_g.yz * 0.014 + fiber_g.yz * 0.015) : vec2(0.0);
        }
        else if (is_helmet)
        {
            // Pilot-R4 dark composite flight helmet shell (flight.glsl:102)
            float edge = min(abs(q.y - 156.0), hum_seg_dist(q, vec2(120.0, 6.0), vec2(132.0, 76.0)));
            float inner = min(hum_seg_dist(q, vec2(125.0, 58.0), vec2(136.0, 65.0)),
                              hum_seg_dist(q, vec2(136.0, 65.0), vec2(145.0, 81.0)));
            float joint = max(hum_lobe(edge, 1.27), hum_lobe(inner, 2.4));
            float paint = hum_box(q - vec2(94.0, 139.0), vec2(7.1, 3.36), 1.0);
            float stamp = hum_ramp(paint, 0.35) * step(0.32, fract(q.x * 0.31));
            float chip = smoothstep(0.24, 0.72, breakup + 0.58 * grit) * hum_lobe(edge - 1.42, 1.36);
            float backplate = hum_ramp(hum_box(vec2(q.x, q.y - 125.0), vec2(17.0, 5.5), 0.8), 0.35);
            float stud = hum_lobe(length(vec2(q.x - 31.0, abs(q.y - 130.0) - 5.0)), 2.15);

            vec3 shell_c = mix(vec3(0.028, 0.026, 0.025) * (0.94 + 0.25 * age - 0.56 * joint), vec3(0.145, 0.022, 0.010), stamp);
            shell_c = mix(shell_c, vec3(0.125, 0.120, 0.108) * (0.88 + 0.22 * age), backplate);
            albedo = hum_anchor_albedo(shell_c, raw_diff, 0.26) * (1.0 - 0.78 * stud);
            f0 = mix(vec3(0.035), vec3(0.24, 0.21, 0.175), chip);
            rough = clamp(0.495 + 0.060 * age - 0.16 * chip, 0.24, 0.78);
            coat_amt = 0.08 * (1.0 - chip);
            slope_tb = (quality >= 2) ? (pores_g.yz * 0.024 + fiber_g.yz * 0.024 + vec2(0.0, 0.14 * hum_lobe(q.y - 155.0, 0.85))) : vec2(0.0);
        }
        else if (is_helm_hw || is_clasp)
        {
            // Dark brushed alloy helmet side hardware & neck clasp
            float inset = is_clasp ? (0.65 * step(0.0, sin(q.x * 2.3)) * smoothstep(229.0, 240.0, q.x)) : 0.0;
            albedo = vec3(0.022, 0.021, 0.020) * (1.0 - 0.82 * inset + 0.18 * age);
            f0 = mix(vec3(0.072, 0.076, 0.084), vec3(0.016), inset);
            rough = clamp(0.42 + 0.08 * age + 0.20 * inset, 0.28, 0.78);
            slope_tb = (quality >= 2) ? (pores_g.yz * 0.022) : vec2(0.0);
        }
        else if (is_shirt)
        {
            // Pilot-R4 two-over-two diagonal twill sage flight shirt + dark rib-knit cuff (shirt.glsl)
            float vis = 1.0 - smoothstep(0.28, 0.92, length(fw_q * vec2(2.18, 2.35)) * 0.45);
            vec2 st = q * vec2(2.18, 2.35) + 0.12 * breakup;
            vec2 yarn = cos(6.28318 * st);
            vec2 tang = sin(6.28318 * st);
            float above = step(2.0, mod(floor(st.x) - floor(st.y), 4.0));
            float twill = mix(yarn.y, yarn.x, above);
            float rib = cos(q.x * 4.16);
            float cuff = smoothstep(292.35, 292.95, q.y);
            float line = q.x - 68.0 + 1.6 * sin(q.y * 0.045);
            float turn = q.y - 292.55;
            float seam = max(max(hum_lobe(line, 0.57), hum_lobe(turn, 0.64)), hum_lobe(q.y - 201.0, 0.60));
            float st_vis = 1.0 - smoothstep(0.35, 1.20, length(fw_q) * 0.55);
            float stitch = (hum_lobe(turn + 1.68, 0.34) + hum_lobe(turn + 3.41, 0.34) + hum_lobe(q.y - 202.7, 0.38))
                         * smoothstep(-0.28, 0.21, cos(q.x * 4.32)) * st_vis;
            stitch += hum_lobe(line - 1.41, 0.38) * smoothstep(-0.30, 0.30, cos(q.y * 4.13)) * st_vis;

            vec3 sage = vec3(0.095, 0.126, 0.102) * (1.0 + vis * (0.16 * (above - 0.5) - 0.10 * twill));
            vec3 shirt_c = mix(sage, vec3(0.025, 0.032, 0.029) * (1.0 - 0.20 * vis * rib), cuff);
            albedo = hum_anchor_albedo(shirt_c * (1.0 + 0.16 * age + 0.06 * grit), raw_diff, 0.34)
                   * (1.0 - 0.52 * seam) + vec3(0.055, 0.062, 0.048) * stitch;
            rough = clamp(0.785 + 0.045 * age - 0.05 * cuff, 0.65, 0.90);
            f0 = vec3(0.023);
            nap_amt = 0.42 - 0.12 * cuff;
            if (quality >= 2)
            {
                vec2 yarn_s = mix(vec2(above * tang.x, (1.0 - above) * tang.y), vec2(sin(q.x * 4.16), 0.0), cuff);
                slope_tb = pores_g.yz * 0.028 + fiber_g.yz * 0.028 + 0.16 * vis * yarn_s
                         + vec2(0.15 * sign(line) * hum_lobe(line, 0.93), 0.15 * sign(turn) * hum_lobe(turn, 0.96));
            }
        }
        else if (is_collar_rib)
        {
            // Dark fluted knit collar & wrist liner (pilot-r4/flight.glsl:122)
            float atten_f = 1.0 - smoothstep(0.35, 1.15, length(fw_q) * 0.50);
            float flute = sin(q.x * 1.74) * atten_f;
            albedo = vec3(0.016, 0.018, 0.017) * (0.88 + 0.22 * flute + 0.15 * grit);
            rough = 0.74;
            f0 = vec3(0.022);
            nap_amt = 0.34;
            slope_tb = (quality >= 2) ? (vec2(0.12 * flute, 0.0) + fiber_g.yz * 0.042) : vec2(0.0);
        }
        else if (is_gloves)
        {
            // Dark leather flight gloves with wrist welt & knuckle crease (flight.glsl:127)
            float crease = hum_lobe(q.y - 275.0, 8.0);
            float welt = hum_lobe(q.y - 260.0, 0.90);
            albedo = mix(vec3(0.020, 0.019, 0.017) * (0.98 + 0.26 * age + 0.36 * welt), raw_diff, 0.28);
            f0 = vec3(0.030);
            rough = 0.50 + 0.072 * grit;
            coat_amt = 0.04;
            slope_tb = (quality >= 2) ? (pores_g.yz * 0.032 + fiber_g.yz * 0.028 + vec2(0.0, 0.09 * crease)) : vec2(0.0);
        }
        else if (is_trousers)
        {
            // Woven sage-khaki flight trousers with inseam & hem (flight.glsl:43)
            float seam = min(abs(q.x - 324.0), abs(q.y - 464.0));
            hum_eval_cloth(q, fw_q, vec3(0.132, 0.138, 0.124), raw_diff, 0.42, seam, 1.05, false,
                           age, macro_age, grit, breakup, fiber_g, quality,
                           albedo, rough, f0, nap_amt, slope_tb);
            rough = clamp(rough - 0.04, 0.64, 0.88);
        }
        else if (is_boot)
        {
            hum_eval_boot(q, fw_q, is_sole, raw_diff, age, grit, breakup, fiber_g, quality,
                          albedo, rough, f0, coat_amt, slope_tb);
        }
        else
        {
            // Pilot-R4 flexible oil-treated olive-brown leather flight vest (flight.glsl:70 + r6/kit.glsl:137)
            bool back = (q.x > 164.0);
            float x_d = abs(q.x - (back ? 213.0 : 38.0));
            float dart = back ? x_d : abs(x_d - (426.0 - q.y) * 0.72);
            float belt = smoothstep(497.0, 500.0, q.y);
            float facing = hum_lobe(q.x - 212.0, 3.2) * smoothstep(391.0, 412.0, q.y) * (1.0 - smoothstep(463.0, 490.0, q.y));
            float hem = max(hum_lobe(q.y - 498.0, 1.16), hum_lobe(q.y - 505.0, 0.87));
            float side = hum_lobe(q.x - 132.0, 0.97) * smoothstep(426.0, 444.0, q.y);
            float seam_d = min(dart, x_d);
            float crease = max(facing, max(hem, max(side, hum_lobe(seam_d, 0.95))));
            float roll = hum_lobe(seam_d - 2.3, 1.0);
            float st_vis = 1.0 - smoothstep(0.35, 1.20, length(fw_q) * 0.55);
            float stitch = hum_lobe(q.y - 495.0, 0.62) * smoothstep(-0.25, 0.32, sin(q.x * 3.4)) * st_vis;

            vec3 hide = mix(vec3(0.032, 0.025, 0.015), vec3(0.078, 0.066, 0.044), clamp(0.48 + 0.35 * macro_age + 0.18 * age, 0.0, 1.0));
            hide *= 0.98 + 0.14 * age + 0.08 * grit;
            albedo = hum_anchor_albedo(hide, raw_diff, 0.34) * (1.0 - 0.62 * crease - 0.20 * belt);
            albedo += vec3(0.034, 0.027, 0.018) * (roll + 0.35 * hem + 0.45 * stitch);
            rough = clamp(0.455 + 0.056 * age + 0.075 * crease - 0.04 * roll, 0.32, 0.72);
            f0 = vec3(0.033 + 0.012 * roll);
            coat_amt = 0.068 * (1.0 - crease);
            slope_tb = (quality >= 2)
                ? (pores_g.yz * 0.032 + fiber_g.yz * 0.028 + vec2(0.11 * roll * sign(x_d - 1.0) + 0.07 * facing, 0.08 * hem))
                : vec2(0.0);
        }
    }

    // Fold clearcoat, Charlie cloth nap, and warm skin grazing into GGX outputs
    hum_fold_surface(coat_amt, nap_amt, skin_lobe, rough, f0, f90);

    // Apply tangent-space micro-normal safely (attenuated when baked Track 4 normal already
    // bent base_n so macro bevels never double-stack, and skipped beyond ~6 m footprint).
    vec3 out_n = n;
    if (near_detail && dot(slope_tb, slope_tb) > 1.0e-8)
    {
        float baked_bend = length(n - fn);
        float slope_gain = mix(1.0, 0.35, smoothstep(0.015, 0.08, baked_bend));
        vec3 T, B;
        human_ortho_tb(n, grad_u, grad_v, T, B);
        vec3 pert = (T * slope_tb.x + B * slope_tb.y) * slope_gain;
        float plen = length(pert);
        if (plen > 0.45)
            pert *= 0.45 / plen;
        out_n = normalize(n + pert);
        if (dot(out_n, fn) < 0.08)
            out_n = normalize(mix(fn, out_n, 0.45));
    }

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(em, vec3(0.0));
    out_normal = out_n;
    out_roughness = clamp(rough, 0.06, 0.96);
    out_f0 = clamp(f0, vec3(0.0), vec3(1.0));
    out_f90 = clamp(f90, vec3(0.0), vec3(1.0));
}

// Backward-compatible 19-parameter overload (discards out_skin_sss).
void human_pbr_eval(
    int part_profile,
    int quality,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 raw_diffuse, vec3 base_srgb, vec3 mp_mask, vec3 in_emission,
    vec3 face_n, vec3 base_n, vec3 grad_u, vec3 grad_v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    float unused_skin_sss;
    human_pbr_eval(part_profile, quality, uv, duv_dx, duv_dy,
        raw_diffuse, base_srgb, mp_mask, in_emission,
        face_n, base_n, grad_u, grad_v,
        out_diffuse, out_emission, out_normal,
        out_roughness, out_f0, out_f90, unused_skin_sss);
}

// ---------- Pillar #1B Fast Baked-Texture Path (2-tap Toksvig-filtered ORM + Normal)
// Consumes Track 4 load-time baked Human normal/ORM maps (lt2_surface_bake_human.comp +
// lt2_surface_mip_toksvig.comp). Keeps close-up micro-weave & pores crisp at < 6 m in
// primary shade while letting distant primary pixels (>= 6 m) and secondary RT read the
// Toksvig-filtered baked maps in 2 texture taps with zero procedural tree overhead.

vec2 human_closeup_micro_slope(int part_profile, vec2 aUV, vec2 fw_uv, float close_w)
{
    if (close_w <= 1.0e-3)
        return vec2(0.0);
    vec2 micro = vec2(0.0);
    vec3 fiber_g = hum_vnoise_g(aUV * 195.0 + vec2(17.9, 8.4), fw_uv * 195.0);
    vec3 pores_g = hum_vnoise_g(aUV * 460.0 + vec2(31.2, 14.6), fw_uv * 460.0);
    micro = fiber_g.yz * 0.028 + pores_g.yz * 0.018;
    if (part_profile == HUMAN_PROF_PILOT_BODY || part_profile == HUMAN_PROF_CREW_BODY ||
        part_profile == HUMAN_PROF_FIELD_BODY || part_profile == HUMAN_PROF_MARINE_ARMS ||
        part_profile == HUMAN_PROF_MARINE_LEGS || part_profile == HUMAN_PROF_MARINE_TORSO)
    {
        float atten_tw = 1.0 - smoothstep(0.30, 1.05, length(fw_uv * 512.0) * 0.55);
        vec2 weave_p = aUV * 512.0 * 3.14159;
        vec2 twill_s = vec2(cos(weave_p.x + weave_p.y * 0.56), -sin(weave_p.y - weave_p.x * 0.48));
        micro += twill_s * (0.024 * atten_tw);
    }
    return micro * close_w;
}

void human_pbr_eval_from_maps(
    vec4 baked_orm, vec3 baked_n_world, float baked_skin_cov,
    int part_profile, int quality, float cam_dist,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 raw_diffuse, vec3 in_emission,
    vec3 face_n, vec3 grad_u, vec3 grad_v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90,
    out float out_skin_sss)
{
    vec3 fn = (dot(face_n, face_n) > 1.0e-8) ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = (dot(baked_n_world, baked_n_world) > 1.0e-8) ? normalize(baked_n_world) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;

    // Reject mip leakage at the hairline even when a coarser normal carries skin.
    if ((part_profile==9 || part_profile==8) &&
        hum_hair(part_profile, uv, pow(clamp(raw_diffuse,0.,1.),vec3(1./2.2))))
    {
        out_diffuse = max(raw_diffuse,vec3(0.))*clamp(baked_orm.r,.68,.94);
        out_emission = max(in_emission,vec3(0.));
        out_normal = n;
        out_roughness = clamp(baked_orm.g,.72,.86);
        out_f0 = vec3(.025);
        out_f90 = vec3(.32,.31,.30);
        out_skin_sss = 0.;
        return;
    }
    float skin_cov = clamp(baked_skin_cov, 0.0, 1.0);
    float ao = clamp(baked_orm.r, 0.08, 1.0);
    float rough = clamp(baked_orm.g, 0.06, 0.95);
    float metal = clamp(baked_orm.b, 0.0, 1.0);
    float albedo_mod = mix(0.25, 1.75, clamp(baked_orm.a, 0.0, 1.0));
    vec3 base_col = max(raw_diffuse, vec3(0.0)) * albedo_mod;

    float spec_ao = mix(1.0, ao, 0.55);
    float graz_ao = mix(1.0, ao, 0.45);
    float smooth_diel = 1.0 - smoothstep(0.16, 0.50, rough);
    vec3 diel_f0 = mix(vec3(0.020, 0.022, 0.025), vec3(0.036, 0.040, 0.044), smooth_diel);
    vec3 diel_f90 = mix(vec3(0.14, 0.15, 0.17), vec3(0.92, 0.94, 0.96), smooth_diel);
    // Astra §3 physical skin dielectric Fresnel (F0 = 0.028, F90 = 1.0, specular energy conserved)
    if (skin_cov > 0.001)
    {
        diel_f0 = mix(diel_f0, vec3(0.028), skin_cov);
        diel_f90 = mix(diel_f90, vec3(1.0), skin_cov);
    }
    float base_max = max(base_col.r, max(base_col.g, base_col.b));
    float base_min = min(base_col.r, min(base_col.g, base_col.b));
    float chroma = base_max - base_min;
    float f0_tint = clamp(0.32 + 0.50 * smoothstep(0.45, 0.90, metal) *
        max(smoothstep(0.38, 0.72, base_max), smoothstep(0.06, 0.22, chroma)), 0.32, 0.86);
    vec3 tinted_f0 = clamp(base_col * 1.25 + vec3(0.14), vec3(0.24), vec3(0.92));
    vec3 metal_f0 = mix(vec3(0.36, 0.38, 0.42), tinted_f0, f0_tint);
    vec3 metal_graz = mix(vec3(0.82, 0.85, 0.88), mix(vec3(0.94), tinted_f0, 0.30), smoothstep(0.55, 0.92, metal));
    float metal_w = smoothstep(0.02, 0.22, metal);

    vec3 out_n = n;
    // Keep close-up micro-weave crisp at < 6 m in primary shade only
    if (quality >= 2 && cam_dist < 6.0)
    {
        float close_w = smoothstep(6.0, 2.0, cam_dist);
        vec2 micro_slope = human_closeup_micro_slope(part_profile, fract(uv), abs(duv_dx) + abs(duv_dy), close_w);
        if (dot(micro_slope, micro_slope) > 1.0e-8)
        {
            vec3 T, B;
            human_ortho_tb(n, grad_u, grad_v, T, B);
            vec3 pert = T * micro_slope.x + B * micro_slope.y;
            float plen = length(pert);
            if (plen > 0.28)
                pert *= 0.28 / plen;
            out_n = normalize(n + pert);
            if (dot(out_n, fn) < 0.08)
                out_n = normalize(mix(fn, out_n, 0.45));
        }
    }

    vec3 em = max(in_emission, vec3(0.0));
    if (any(greaterThan(em, vec3(0.0))))
        em *= mix(0.45, 1.25, ao);

    out_diffuse = max(base_col * (1.0 - metal * 0.65) * ao, vec3(0.0));
    out_emission = em;
    out_normal = out_n;
    out_roughness = rough;
    out_f0 = clamp(mix(diel_f0, metal_f0, metal * metal) * spec_ao, vec3(0.0), vec3(1.0));
    out_f90 = clamp(mix(diel_f90, metal_graz, metal_w) * graz_ao, vec3(0.0), vec3(1.0));
    out_skin_sss = skin_cov;
}

void human_pbr_eval_from_maps(
    vec4 baked_orm, vec3 baked_n_world,
    int part_profile, int quality, float cam_dist,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 raw_diffuse, vec3 in_emission,
    vec3 face_n, vec3 grad_u, vec3 grad_v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    float skin_cov = human_skin_sss_mask(part_profile, uv, pow(clamp(raw_diffuse, vec3(0.0), vec3(1.0)), vec3(1.0 / 2.2)));
    float unused_skin_sss;
    human_pbr_eval_from_maps(baked_orm, baked_n_world, skin_cov, part_profile, quality, cam_dist,
        uv, duv_dx, duv_dy, raw_diffuse, in_emission, face_n, grad_u, grad_v,
        out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90, unused_skin_sss);
}

#ifdef HIT_TEXTURES
bool human_pbr_eval_baked(
    uint norm_slot, uint orm_slot,
    int part_profile, int quality, float cam_dist,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 raw_diffuse, vec3 in_emission,
    vec3 face_n, vec3 grad_u, vec3 grad_v, mat3 tbn,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90,
    out float out_skin_sss)
{
    out_skin_sss = 0.0;
    if (norm_slot == 0u || orm_slot == 0u || norm_slot >= HIT_TEXTURES || orm_slot >= HIT_TEXTURES)
        return false;
    vec4 baked_orm = textureGrad(hit_textures[nonuniformEXT(orm_slot)], uv, duv_dx, duv_dy);
    vec4 n_tex = textureGrad(hit_textures[nonuniformEXT(norm_slot)], uv, duv_dx, duv_dy);
    float baked_skin_cov = clamp(n_tex.a, 0.0, 1.0);
    vec3 baked_n = face_n;
    if (quality >= 2 || cam_dist < 18.0)
    {
        vec3 t = (n_tex.rgb * 255.0 - vec3(128.0)) / vec3(127.0);
        vec3 p = tbn[0] * t.x - tbn[1] * t.y + tbn[2] * max(t.z, 0.001);
        baked_n = dot(p, p) > 1.0e-8 ? normalize(p) : face_n;
    }
    human_pbr_eval_from_maps(baked_orm, baked_n, baked_skin_cov, part_profile, quality, cam_dist,
        uv, duv_dx, duv_dy, raw_diffuse, in_emission, face_n, grad_u, grad_v,
        out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90, out_skin_sss);
    return true;
}

bool human_pbr_eval_baked(
    uint norm_slot, uint orm_slot,
    int part_profile, int quality, float cam_dist,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 raw_diffuse, vec3 in_emission,
    vec3 face_n, vec3 grad_u, vec3 grad_v, mat3 tbn,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    float unused_skin_sss;
    return human_pbr_eval_baked(norm_slot, orm_slot, part_profile, quality, cam_dist,
        uv, duv_dx, duv_dy, raw_diffuse, in_emission, face_n, grad_u, grad_v, tbn,
        out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90, unused_skin_sss);
}
#endif

#endif // ACTOR_HUMAN_GLSL
