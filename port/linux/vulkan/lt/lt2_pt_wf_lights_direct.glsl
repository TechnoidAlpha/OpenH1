// LT2_PT_WF_LIGHTS_DIRECT.GLSL
//
// Wavefront path tracer suns & dynamic changing lights sub-module (3f/4): Karis (2013)
// representative-point GGX specular, close-range-safe changing irradiance, sun direct
// evaluation, primary crowded-cell dominance budgeting + 4-stratum tail RIS reservoir,
// and secondary alias/CDF changing-light dispatch (WF_NEED_LIGHTS_DIRECT).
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

#ifdef WF_NEED_RAY_OPS
bool wf_eval_changing_light(PtVertex v, vec3 origin, uint row, float sample_weight, bool primary,
    bool sampled, inout uint h, inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light)
{
    Lt2Light l = lt2_light_record(row);
    Lt2LightMore m = lt2_light_more(row);
    int shape = int(l.axis.w + 0.5);
    if (shape == LT2_LIGHT_SUN || (m.unlit != 0u && m.unlit == v.owner) ||
        (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return false;
    // Fast range-sphere reject before emitter lookup and light sampling.
    if (l.position.w > 0.0)
    {
        vec3 dl = v.p - l.position.xyz;
        float max_r = l.position.w + max(l.extent.x, 0.0) +
            ((shape == LT2_LIGHT_LINE || shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE) ?
                max(l.extent.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return false;
    }
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return false;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return false;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return false;
#endif
    vec3 q;
    vec3 e = wf_eval_changing_irradiance(v, l, m, wf_random_pair(h), q);
    vec3 to = q - origin;
    float d = length(to);
    if (!(wf_luminance(e) > 0.0) || !(d > 0.0))
        return false;
    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;
    bool finite_area = (shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE);
    float reach = (m.emitter != 0u || carried || projectile || finite_area) ? d : d - max(l.extent.x, 0.0);
    if (reach > 0.0)
    {
        uint saved_mask = wf_ray_mask;
        if (fp_self_light)
            wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
        e *= wf_path_visible(origin, to / d, reach, v.cone,
            carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self_light ? v.owner : 0u),
            carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter);
        wf_ray_mask = saved_mask;
        if (!(wf_luminance(e) > 0.0))
            return false;
    }
    e *= sample_weight;
    vec3 dynamic_d = e * pt_diffuse_share(v, to / d);
    vec3 dynamic_s = vec3(0.0);
    if ((m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u && (!pt_mirror(v) || m.emitter == 0u))
    {
        // Crisp glossy reflections (roughness < 0.30) trace exact 3D combat glow meshes in wf_trace;
        // smoothly fade NEE emitter specular over [0.08, 0.30] so reflections never double-count.
        float emitter_spec = (primary && m.emitter != 0u) ? smoothstep(0.08, 0.30, v.roughness) : 1.0;
        if (emitter_spec > 0.0)
        {
            vec3 l_dir = to / d;
            float fl = max(dot(v.face, l_dir), 0.0);
            float nl = max(dot(v.n, l_dir), 0.0);
            float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
            float nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
            PtVertex vs = v;
            if (!primary)
                vs.roughness = max(v.roughness, 0.25);
            else if (sampled && sample_weight > 1.0 && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.0)
                vs.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.18);
            bool use_mrp = finite_area &&
                (((own.seed.w & WF_FLAG_AREA_MRP) != 0u) || ((m.flags & LT2_LIGHT_FLAG_AREA_MRP) != 0u));
            vec3 spec_brdf = use_mrp ? wf_area_mrp_specular(vs, l, m, shape, l_dir) : pt_specular(vs, l_dir);
            dynamic_s = e * spec_brdf * (emitter_spec * nl_ratio);
        }
    }
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        if (!primary)
        {
            float dlum = wf_luminance(v.diffuse * dynamic_d + dynamic_s);
            if (dlum > 12.0)
            {
                float s = 12.0 / dlum;
                dynamic_d *= s;
                dynamic_s *= s;
            }
        }
        else
        {
            if (sampled && sample_weight > 1.0)
            {
                float ddlum = wf_luminance(dynamic_d);
                if (ddlum > 16.0)
                    dynamic_d *= 16.0 / ddlum;
                float rough_t = smoothstep(0.10, 0.30, v.roughness);
                float tail_s_cap = clamp(max(mix(2.6, 1.4, rough_t), ddlum * 2.5), 0.08, 4.0);
                float dslum = wf_luminance(dynamic_s);
                if (dslum > tail_s_cap)
                    dynamic_s *= tail_s_cap / dslum;
            }
            if (lt2_first_person(v.owner))
            {
                float dslum = wf_luminance(dynamic_s);
                if (dslum > 2.2)
                    dynamic_s *= 2.2 / dslum;
            }
        }
    }
    diffuse += dynamic_d;
    specular += dynamic_s;
    if (primary && (own.seed.w & WF_FLAG_RR) == 0u && lt2_first_person(v.owner) &&
        (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        row >= LT2_LIGHT_ROW_CHANGING && (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u)
        weapon_light += vec2(wf_luminance(dynamic_d), wf_luminance(dynamic_s));
    return true;
}

// Fast early-rejecting target estimator for dynamic changing lights (shared by crowded-cell scan,
// stratified tail draws, and 8x8 spatial tail reuse). Fetches t0/t2/t3 first so out-of-range and
// back-facing lights skip t1, lt2_light_more, emitter lookup, and lt2_light_unshadowed completely.
float wf_changing_light_est(PtVertex v, PtVertex vs, bool glossy_est, uint row)
{
    int r = int(row);
    vec4 t0 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0);
    vec4 t2 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0);
    int shape = int(t2.w + 0.5);
    if (shape == LT2_LIGHT_SUN)
        return 0.0;
    vec4 t3 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0);
    float rad = max(t3.x, 0.0);
    bool has_len = (shape == LT2_LIGHT_LINE || shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE);
    float half_len = has_len ? max(t3.z, 0.0) : 0.0;
    if (t0.w > 0.0)
    {
        vec3 dl = v.p - t0.xyz;
        float max_r = t0.w + rad + half_len;
        if (dot(dl, dl) >= max_r * max_r)
            return 0.0;
    }
    if (shape != LT2_LIGHT_LINE && dot(v.face, t0.xyz - v.p) <= -(rad + half_len))
        return 0.0;
    Lt2LightMore m = lt2_light_more(row);
    if ((m.unlit != 0u && m.unlit == v.owner) || (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return 0.0;
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return 0.0;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return 0.0;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return 0.0;
#endif
    vec4 t1 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0);
    Lt2Light l = Lt2Light(t0, t1, t2, t3);
    vec3 q0 = lt2_light_nearest(l, m, v.p);
    if (dot(v.face, q0 - v.p) <= 0.0 && l.extent.x > 0.0)
        q0 += v.face * l.extent.x;
    vec3 e0 = lt2_light_unshadowed(l, m, q0, v.p, v.face, v.n);
    if (!(wf_luminance(e0) > 0.0))
        return 0.0;
    vec3 resp = v.diffuse;
    if (glossy_est && (m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u)
    {
        vec3 to_q = q0 - v.p;
        float d2_q = dot(to_q, to_q);
        if (d2_q > 1.0e-12)
            resp += pt_specular(vs, to_q * inversesqrt(d2_q));
    }
    return wf_luminance(e0 * max(resp, vec3(0.05)));
}

void wf_direct_suns(PtVertex v, vec3 origin, bool primary, inout uint h, inout vec3 diffuse, inout vec3 specular)
{
    if (!primary && (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u)
        return;
    float cam_dist = length(pass.camera[0].xyz - v.p);
    // Clean face-aligned shadow-ray bias on world/terrain surfaces so grazing cliffs & hills
    // don't alternate between self-shadowing and full sunlight frame-to-frame (keep tight origin
    // on close-up 1P viewmodels).
    vec3 sun_origin = lt2_first_person(v.owner)
        ? origin
        : (v.p + v.face * max(v.owner == 0u ? 0.0015 : wf_lift(v.p), min(0.0008 * cam_dist, 0.12)));
    for (int s = 0; s < lt2_sun_count(); ++s)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 sun_axis = normalize(sun.axis.xyz);
        vec3 l_raw = lt2_sun_direction(s, wf_random_pair(h));
        // Reduce stochastic sun angular-disk jitter at extreme grazing angles so static terrain
        // and cliff edges stay temporally rock-solid instead of dipping below the horizon plane.
        float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
        float disk_w = smoothstep(0.02, 0.22, grazing_sun);
        vec3 l = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
        float nl = dot(v.n, l);
        float fl = dot(v.face, l);
        bool front_sun = v.foliage ? (fl >= 0.0) : (nl > 0.0 && fl > 0.0);
        bool back_sun = !front_sun && v.foliage;
        if (front_sun || back_sun)
        {
            float back_lift = (v.foliage && v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
            vec3 s_orig = front_sun ? sun_origin : (v.p - v.face * back_lift);
            vec3 sun_through = wf_visible(s_orig, l, lt2_sun_reach(sun), v.cone);
            if (v.foliage)
            {
                // Astra earth.comp:140 thin-walled chlorophyll subsurface transmission + grazing fill
                vec3 fol_lobe = vec3(0.225) + max(nl, 0.0) * 0.85 + max(-nl, 0.0) * vec3(0.57, 0.85, 0.39);
                diffuse += sun.colour.rgb * fol_lobe * sun_through * pt_diffuse_share(v, front_sun ? l : -l);
                if (nl > 0.0 && fl > 0.0)
                {
                    PtVertex vs = v;
                    if (!primary)
                        vs.roughness = max(v.roughness, 0.25);
                    vec3 sun_spec = sun.colour.rgb * nl * sun_through * pt_specular(vs, l);
                    if (!primary)
                    {
                        float ss_lum = wf_luminance(sun_spec);
                        if (ss_lum > 4.0)
                            sun_spec *= 4.0 / ss_lum;
                    }
                    specular += sun_spec;
                }
            }
            else
            {
                vec3 e = sun.colour.rgb * nl * sun_through;
                diffuse += e * pt_diffuse_share(v, l);
                PtVertex vs = v;
                if (!primary)
                    vs.roughness = max(v.roughness, 0.25);
                vec3 sun_spec = e * pt_specular(vs, l);
                if (!primary)
                {
                    float ss_lum = wf_luminance(sun_spec);
                    if (ss_lum > 4.0)
                        sun_spec *= 4.0 / ss_lum;
                }
                specular += sun_spec;
            }
        }
    }
}

// Primary suns + deterministic dominant changing lights, returning the tail RIS reservoir
// (dyn_row, dyn_W, dyn_t), canonicalized deterministic exclusion rows (dyn_det), and cell ID
// (dyn_cell = range.x, or 0xffffffffu when not in a crowded cell) for zero-lag 8x8 spatial reuse.
void wf_direct_suns_and_changing_det(PtVertex v, vec3 origin, inout uint h,
    inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light,
    out uint dyn_row, out float dyn_W, out float dyn_t, out uvec3 dyn_det, out uint dyn_cell)
{
    dyn_row = 0xffffffffu;
    dyn_W = 0.0;
    dyn_t = 0.0;
    dyn_det = uvec3(0xffffffffu);
    dyn_cell = 0xffffffffu;

    wf_direct_suns(v, origin, true, h, diffuse, specular);
    uvec2 range = lt2_lights_at(v.p);
    if (range.y == 0u)
        return;
    // Reference mode or small cells: enumerate every changing light deterministically (zero variance).
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    if (!playable || range.y <= 4u)
    {
        for (uint i = 0u; i < range.y; ++i)
            wf_eval_changing_light(v, origin, lt2_light_row(range.x + i), 1.0, true, false, h,
                diffuse, specular, weapon_light);
        return;
    }
    uint flashlight = lt2_changing_flashlight(range);
    if (flashlight != 0xffffffffu)
        wf_eval_changing_light(v, origin, flashlight, 1.0, true, false, h, diffuse, specular, weapon_light);

    // Crowded primary combat cells (>4 changing lights): scan up to 32 strongest lights + 4 stratified
    // tail draws, evaluate dominant lights deterministically via relative dominance budgeting (prioritizing
    // LT2_LIGHT_FLAG_GLOWING transient explosion lights into dyn_det ahead of dim static lamps), and
    // return the tail reservoir for unbiased same-frame 8x8 spatial reuse.
    uint top0_row = 0xffffffffu, top1_row = 0xffffffffu, top2_row = 0xffffffffu, res_row = 0xffffffffu;
    float top0_t = 0.0, top1_t = 0.0, top2_t = 0.0, res_t = 0.0, res_wsum = 0.0;
    float top0_p = 0.0, top1_p = 0.0, top2_p = 0.0;
    bool top0_glow = false, top1_glow = false, top2_glow = false;
    bool glossy_est = v.roughness < 0.50 && any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    PtVertex vs = v;
    vs.roughness = max(v.roughness, 0.20);
    uint scan = min(range.y, (own.seed.w & WF_FLAG_LIGHT_CDF) != 0u ? 6u : 32u);
    for (uint i = 0u; i < scan; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        if (row == flashlight)
            continue;
        float t_est = wf_changing_light_est(v, vs, glossy_est, row);
        if (!(t_est > 0.0))
            continue;
        bool is_glow = (lt2_light_flags(row) & LT2_LIGHT_FLAG_GLOWING) != 0u && t_est >= 0.004;
        float p_est = is_glow ? (t_est * 4.0) : t_est;
        uint drop_row = 0xffffffffu;
        float drop_t = 0.0;
        if (p_est > top0_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = top1_row; top2_t = top1_t; top2_p = top1_p; top2_glow = top1_glow;
            top1_row = top0_row; top1_t = top0_t; top1_p = top0_p; top1_glow = top0_glow;
            top0_row = row;      top0_t = t_est;  top0_p = p_est;  top0_glow = is_glow;
        }
        else if (p_est > top1_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = top1_row; top2_t = top1_t; top2_p = top1_p; top2_glow = top1_glow;
            top1_row = row;      top1_t = t_est;  top1_p = p_est;  top1_glow = is_glow;
        }
        else if (p_est > top2_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = row;      top2_t = t_est;  top2_p = p_est;  top2_glow = is_glow;
        }
        else
        {
            drop_row = row;      drop_t = t_est;
        }
        if (drop_row != 0xffffffffu && drop_t > 0.0)
        {
            res_wsum += drop_t;
            if (wf_random(h) * res_wsum < drop_t)
            {
                res_row = drop_row;
                res_t = drop_t;
            }
        }
    }
    // Unbiased 4-stratum CDF sampling over tail lights [scan, range.y) with irradiance-bounded weights.
    if (range.y > scan)
    {
        uint cdf = range.x + range.y;
        uint cdf_start = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + scan - 1u];
        uint cdf_end = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + range.y - 1u];
        if (cdf_end > cdf_start)
        {
            uint tail_mass = cdf_end - cdf_start;
            for (uint ts = 0u; ts < 4u; ++ts)
            {
                float u_stratum = (float(ts) + wf_random(h)) * 0.25;
                uint target_cdf = cdf_start + min(uint(u_stratum * float(tail_mass)), tail_mass - 1u);
                uint lo = scan, hi = range.y;
                while (lo < hi)
                {
                    uint mid = lo + ((hi - lo) >> 1u);
                    if (target_cdf < lt2_buffers[LT2_LISTS_BUFFER].words[cdf + mid])
                        hi = mid;
                    else
                        lo = mid + 1u;
                }
                if (lo >= range.y)
                    continue;
                uint before = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + lo - 1u];
                uint mass = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + lo] - before;
                if (mass == 0u)
                    continue;
                uint row = lt2_light_row(range.x + lo);
                if (row == flashlight)
                    continue;
                float t_est = wf_changing_light_est(v, vs, glossy_est, row);
                if (!(t_est > 0.0))
                    continue;
                float inv_p = min(float(tail_mass) / (4.0 * float(mass)), float(range.y - scan));
                float w_tail = min(t_est * inv_p, min(8.0 * t_est, 16.0));
                if (w_tail > 0.0 && !isinf(w_tail))
                {
                    res_wsum += w_tail;
                    if (wf_random(h) * res_wsum < w_tail)
                    {
                        res_row = row;
                        res_t = t_est;
                    }
                }
            }
        }
    }
    // Deterministic, shadow-independent dominance budgeting with capped relative thresholds so a
    // very bright nearby held weapon never demotes room/console lights into the 1-sample tail and
    // noisy shadow rays never flip dyn_det membership frame-to-frame across spatial neighbors.
    if (top0_row != 0xffffffffu)
    {
        if (top0_t >= 0.0005)
        {
            dyn_det.x = top0_row;
            wf_eval_changing_light(v, origin, top0_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top0_t;
            if (wf_random(h) * res_wsum < top0_t)
            {
                res_row = top0_row;
                res_t = top0_t;
            }
        }
    }
    if (top1_row != 0xffffffffu)
    {
        if (top1_glow || top1_t >= max(0.03, min(0.18 * top0_t, 0.25)))
        {
            dyn_det.y = top1_row;
            wf_eval_changing_light(v, origin, top1_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top1_t;
            if (wf_random(h) * res_wsum < top1_t)
            {
                res_row = top1_row;
                res_t = top1_t;
            }
        }
    }
    if (top2_row != 0xffffffffu)
    {
        if (top2_glow || top2_t >= max(0.08, min(0.30 * top0_t, 0.45)))
        {
            dyn_det.z = top2_row;
            wf_eval_changing_light(v, origin, top2_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top2_t;
            if (wf_random(h) * res_wsum < top2_t)
            {
                res_row = top2_row;
                res_t = top2_t;
            }
        }
    }
    // Canonicalize exclusion set so adjacent pixels swapping top0/top1 still match in spatial reuse.
    if (dyn_det.x > dyn_det.y) { uint tmp = dyn_det.x; dyn_det.x = dyn_det.y; dyn_det.y = tmp; }
    if (dyn_det.y > dyn_det.z) { uint tmp = dyn_det.y; dyn_det.y = dyn_det.z; dyn_det.z = tmp; }
    if (dyn_det.x > dyn_det.y) { uint tmp = dyn_det.x; dyn_det.x = dyn_det.y; dyn_det.y = tmp; }
    dyn_cell = range.x;
    if (res_row != 0xffffffffu && res_t > 0.0 && res_wsum > 0.0 && !isinf(res_wsum))
    {
        dyn_row = res_row;
        dyn_W = min(res_wsum / res_t, 16.0);
        dyn_t = res_t;
    }
}

void wf_direct_suns_and_changing(PtVertex v, vec3 origin, inout uint h, bool primary,
    inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light)
{
    if (primary)
    {
        uint dyn_row, dyn_cell;
        float dyn_W, dyn_t;
        uvec3 dyn_det;
        wf_direct_suns_and_changing_det(v, origin, h, diffuse, specular, weapon_light,
            dyn_row, dyn_W, dyn_t, dyn_det, dyn_cell);
        if (dyn_row != 0xffffffffu && dyn_W > 0.0 && dyn_W * dyn_t >= 0.001)
            wf_eval_changing_light(v, origin, dyn_row, dyn_W, true, true, h, diffuse, specular, weapon_light);
        return;
    }
#ifndef WF_SECONDARY_HAS_SUN
#define WF_SECONDARY_HAS_SUN true
#endif
#ifndef WF_SECONDARY_HAS_CHANGING
#define WF_SECONDARY_HAS_CHANGING true
#endif
    if (WF_SECONDARY_HAS_SUN)
        wf_direct_suns(v, origin, false, h, diffuse, specular);
    if (!WF_SECONDARY_HAS_CHANGING)
        return;
    uvec3 range_ex = lt2_lights_at_ex(v.p);
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
        return;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    // Let lanes with different list lengths shade together. Cells with 2+
    // changing lights evaluate the nearby flashlight first, then draw once
    // from the alias table or CDF (built for all count >= 1). Keep the draw
    // inside the loop because evaluating the flashlight can advance h.
    bool draw = playable && range.y > 1u;
    uint flashlight = 0xffffffffu;
    if (draw && dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
        flashlight = lt2_changing_flashlight(range);
    uint count = draw ? (flashlight != 0xffffffffu ? 2u : 1u) : range.y;
    for (uint i = 0u; i < count; ++i)
    {
        uint row;
        float weight = 1.0;
        bool sampled = draw && i + 1u == count;
        if (!draw)
            row = lt2_light_row(range.x + i);
        else if (!sampled)
            row = flashlight;
        else
        {
            float probability;
            row = lt2_sample_changing_fast(range_ex, wf_next(h), probability);
            if (row == 0xffffffffu || !(probability > 0.0))
                break;
            weight = 1.0 / probability;
        }
        wf_eval_changing_light(v, origin, row, weight, false, sampled, h, diffuse, specular, weapon_light);
    }
}
#endif
#endif

#endif // LT2_PT_WF_LIGHTS_DIRECT_GLSL
