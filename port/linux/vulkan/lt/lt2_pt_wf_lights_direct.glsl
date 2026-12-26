// LT2_PT_WF_LIGHTS_DIRECT.GLSL
//
// Wavefront path tracer suns & dynamic changing lights sub-module (3f/4): Karis (2013)
// representative-point GGX specular and close-range-safe changing-light irradiance
// evaluation (WF_NEED_LIGHTS_DIRECT).
// Depends on lt2_pt_wf_lights_visibility.glsl.

#ifndef LT2_PT_WF_LIGHTS_DIRECT_GLSL
#define LT2_PT_WF_LIGHTS_DIRECT_GLSL

#include "lt2_pt_wf_lights_visibility.glsl"

// ---------- suns + changing lights (exact match to lt2_pt.comp lines 164-232)
#ifdef WF_NEED_LIGHTS_DIRECT
#ifdef WF_NO_PRIMARY_VIS
#include "scene_records.glsl"
#endif
// Optional Karis (2013) representative-point GGX toggle (HALO_PT_AREA_MRP=1, default 0 =
// unbiased finite-area sampling). Bit 29 of own.seed.w is free (bits 0..24 WF_FLAG_*,
// 25..27 PT_FLAG_*, 28 SER_OWN_FLAG_BOUNCE2); also triggered per-light via LT2_LIGHT_FLAG_AREA_MRP.
#ifndef WF_FLAG_AREA_MRP
#define WF_FLAG_AREA_MRP (1u << 29u)
#endif
#ifndef WF_SECONDARY_HAS_SUN
#define WF_SECONDARY_HAS_SUN true
#endif
#ifndef WF_SECONDARY_HAS_CHANGING
#define WF_SECONDARY_HAS_CHANGING true
#endif

// Karis (2013) representative-point GGX specular for finite rectangle / capsule emitters
// with roughness-energy normalization (alpha / alpha_prime)^2. Used ONLY when HALO_PT_AREA_MRP=1
// for highlight-stability A/B comparison; default path uses unbiased finite-area sample q.
vec3 wf_area_mrp_specular(PtVertex vs, Lt2Light l, Lt2LightMore m, int shape, vec3 fallback_l_dir)
{
    vec3 R = reflect(-vs.v, vs.n);
    vec3 to_mrp = vec3(0.0);
    float r_area = 0.0;
    if (shape == LT2_LIGHT_RECTANGLE)
    {
        vec3 c = l.position.xyz;
        vec3 ln = l.axis.xyz;
        float hx = max(l.extent.z, 0.0);
        float hy = max(l.extent.x, 0.0);
        float denom = dot(R, ln);
        vec3 plane_pt;
        if (abs(denom) > 1.0e-5)
        {
            float t_plane = dot(c - vs.p, ln) / denom;
            plane_pt = t_plane > 0.0 ? (vs.p + R * t_plane) : (vs.p + R * length(c - vs.p));
        }
        else
        {
            plane_pt = vs.p + R * length(c - vs.p);
        }
        vec3 rel = plane_pt - c;
        vec3 q_mrp = c + m.left * clamp(dot(rel, m.left), -hx, hx) + m.up * clamp(dot(rel, m.up), -hy, hy);
        to_mrp = q_mrp - vs.p;
        r_area = sqrt(max(4.0 * hx * hy * (1.0 / 3.14159265), 0.0));
    }
    else
    {
        float hl = max(l.extent.z, 0.0);
        float rad = max(l.extent.x, 0.0);
        vec3 L0 = (l.position.xyz - m.left * hl) - vs.p;
        vec3 Ld = m.left * (2.0 * hl);
        float rl0 = dot(R, L0), rld = dot(R, Ld), l0ld = dot(L0, Ld), ld2 = dot(Ld, Ld);
        float t_seg = ld2 > 1.0e-12 ? clamp((rl0 * rld - l0ld) / max(ld2 - rld * rld, 1.0e-6), 0.0, 1.0) : 0.5;
        vec3 L_seg = L0 + Ld * t_seg;
        vec3 ctr = dot(L_seg, R) * R - L_seg;
        float ctr_len = length(ctr);
        to_mrp = L_seg + (ctr_len > 1.0e-6 ? ctr * clamp(rad / ctr_len, 0.0, 1.0) : vec3(0.0));
        r_area = rad;
    }
    float d2_mrp = dot(to_mrp, to_mrp);
    if (!(d2_mrp > 1.0e-12))
        return pt_specular(vs, fallback_l_dir);
    float dist_mrp = sqrt(d2_mrp);
    vec3 l_mrp = to_mrp / dist_mrp;
    if (dot(vs.n, l_mrp) <= 0.0 || dot(vs.face, l_mrp) <= 0.0 ||
        (shape == LT2_LIGHT_RECTANGLE && dot(l.axis.xyz, -l_mrp) <= 0.0))
        return pt_specular(vs, fallback_l_dir);
    float alpha = max(vs.roughness * vs.roughness, 0.001);
    float alpha_prime = clamp(alpha + r_area / max(2.0 * dist_mrp, 1.0e-4), 0.001, 1.0);
    float ratio = alpha / alpha_prime;
    PtVertex vs_mrp = vs;
    vs_mrp.roughness = sqrt(alpha_prime);
    return pt_specular(vs_mrp, l_mrp) * (ratio * ratio);
}

// Evaluate close-range-safe unshadowed irradiance for a changing light (point/spot/panel/line/rectangle/capsule).
// Guards lt2_light_point against zero-length normalize NaNs, smoothly softens micro-normal
// bump-map terminators under point-blank combat lights (spherical/line angular spread), and
// applies a smooth C1 soft-knee above 16.0 so ultra-close blasts never flatten into binary
// {0, max} bump speckles or overwhelm RIS weights.
vec3 wf_eval_changing_irradiance(PtVertex v, Lt2Light l, Lt2LightMore m, vec2 u_uv, out vec3 q_out)
{
    int shape = int(l.axis.w + 0.5);
    bool glowing = (m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;

    vec3 nearest = lt2_light_nearest(l, m, v.p);
    vec3 to_c = nearest - v.p;
    float dc2 = dot(to_c, to_c);
    vec3 centre = l.position.xyz;
    vec3 q;
    if (dc2 <= 1.0e-8)
    {
        // Guard lt2_light_point's normalize(p - centre) against zero-length NaN when the
        // emitter center or line axis coincides with the shaded surface point.
        q = nearest + v.face * 0.02;
        dc2 = 4.0e-4;
    }
    else
    {
        q = lt2_light_point(l, m, centre, v.p, u_uv);
        if (any(isnan(q)) || any(isinf(q)))
            q = nearest + v.face * 0.02;
    }

    if (shape == LT2_LIGHT_POINT && (glowing || projectile || fp_self_light))
    {
        float h_above = dot(v.face, q - v.p);
        float min_h = glowing ? min(max(l.extent.x * 0.35, 0.06), 0.35) : 0.05;
        if (h_above < min_h)
        {
            float c_above = dot(v.face, l.position.xyz - v.p);
            if (c_above + max(l.extent.x, glowing ? 0.15 : 0.08) > 0.0)
                q += v.face * (min_h - h_above);
        }
    }
    q_out = q;

    vec3 n_eval = v.n;
    if (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE)
    {
        // Finite-emitter angular spread: as a close combat light (Needler impact, Sentinel
        // beam, charged Plasma Pistol) approaches a normal-mapped surface, blend v.n smoothly
        // toward v.face so steep bump valleys stay softly lit instead of hard-clipping to 0.
        float d_c = sqrt(max(dc2, 1.0e-8));
        float r_ang = max(l.extent.x, (fp_self_light || glowing || projectile) ? 0.45 : 0.30);
        float near_t = smoothstep(0.12, 0.80, r_ang / max(d_c, 1.0e-4));
        if (near_t > 0.0)
        {
            vec3 n_mix = mix(v.n, v.face, near_t * 0.80);
            float n_len2 = dot(n_mix, n_mix);
            n_eval = n_len2 > 1.0e-8 ? (n_mix * inversesqrt(n_len2)) : v.face;
        }
    }

    vec3 e = lt2_light_unshadowed(l, m, q, v.p, v.face, n_eval);
    if (any(isnan(e)) || any(isinf(e)))
        return vec3(0.0);
    if ((glowing || fp_self_light || projectile) && !(wf_luminance(e) > 0.0) &&
        (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE))
    {
        vec3 to_q = q - v.p;
        float dq2 = dot(to_q, to_q);
        if (dq2 > 1.0e-8 && dot(v.face, to_q) > 0.0)
        {
            vec3 n_fb = normalize(mix(n_eval, v.face, 0.85));
            e = lt2_light_unshadowed(l, m, q, v.p, v.face, n_fb);
            if (any(isnan(e)) || any(isinf(e)))
                return vec3(0.0);
        }
    }
    e = max(e, vec3(0.0));
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE))
    {
        // Smooth C1 soft-knee on raw per-light irradiance above 16.0 (asymptote 36.0)
        // so point-blank combat blasts keep smooth tonal rolloff without flattening
        // micro-normal gradients into a hard plateau or dominating RIS weights by 1000x.
        float e_lum = wf_luminance(e);
        if (e_lum > 16.0)
        {
            float ex = e_lum - 16.0;
            e *= (16.0 + ex / (1.0 + ex * (1.0 / 20.0))) / e_lum;
        }
    }
    return e;
}
#endif

#endif // LT2_PT_WF_LIGHTS_DIRECT_GLSL
