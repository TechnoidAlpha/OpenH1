// LT2_PT_SECONDARY_SHADE.GLSL
//
// Canonical shared secondary-hit shading & direct-light core shared across:
//   - NVIDIA Hardware SER closest-hit roles (lt2_pt_ser_shade_core.glsl:
//       Role 0 SER_DIFFUSE_ONLY, Role 1 Bounce-1 Spec/Glossy, Role 2 SER_BOUNCE2_TERMINAL)
//   - AMD / Vulkan Wavefront secondary-hit compute stages
//       (lt2_pt_wf_shade_bsp.comp, lt2_pt_wf_shade_model.comp)
//
// All role- and backend-specific variations are compile-time preprocessor macros so every
// role and specialization constant (@0..@3) dead-strips identically with zero live-VGPR or
// rayQueryEXT bloat. All visibility rays route through single-rayQueryEXT lt2_ray_vis.glsl.
#ifndef LT2_PT_SECONDARY_SHADE_GLSL
#define LT2_PT_SECONDARY_SHADE_GLSL

#ifndef SEC_MODEL_HIT
#define SEC_MODEL_HIT 0
#endif
#ifndef SEC_DIFFUSE_ONLY
#define SEC_DIFFUSE_ONLY 0
#endif
#ifndef SEC_STATIC_ALLOW_NON_BVH
#define SEC_STATIC_ALLOW_NON_BVH 0
#endif
#ifndef SEC_STATIC_REGIR_JITTER
#define SEC_STATIC_REGIR_JITTER 0
#endif
#ifndef SEC_STATIC_OUTDOOR_FLOOR
#define SEC_STATIC_OUTDOOR_FLOOR 0
#endif
// 0 = fused glass always, 1 = binary when playable, 2 = binary when (playable && paired)
#ifndef SEC_STATIC_VIS_MODE
#define SEC_STATIC_VIS_MODE 0
#endif
// 0 = fused glass always, 1 = binary when playable, 2 = binary when (!delta && playable)
#ifndef SEC_SUN_VIS_MODE
#define SEC_SUN_VIS_MODE 0
#endif
// 0 = WF ((specular_path && range.y >= 4) ? 4 : 2), 1 = SER Role 1, 2 = fixed 2u
#ifndef SEC_CHANGING_M_MODE
#define SEC_CHANGING_M_MODE 0
#endif
// 1 = single-loop changing-light RIS (minimizes .rchit SBT code size on SER),
// 0 = non-overlapping exact/flashlight/RIS scopes (avoids live-range overlap of win + rayQueryEXT on RDNA Wave32).
#ifndef SEC_SINGLE_LOOP_CHANGING
#define SEC_SINGLE_LOOP_CHANGING 0
#endif
#ifndef SEC_NEED_WF_PBR_SHADE
#define SEC_NEED_WF_PBR_SHADE 0
#endif
#ifndef WF_SECONDARY_BUDGET
#define WF_SECONDARY_BUDGET 1
#endif

// ============================================================================
// 1. Shared Secondary Math, SHaRC, Foliage, Kulla-Conty & Lobe Sampling
// ============================================================================

float sec_shadow_prob(float mean_weight)
{
    return clamp(mean_weight / 0.004, 0.01, 1.0);
}

float sec_foliage_t_share(PtVertex v)
{
    return v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
}

vec3 sec_back_origin(PtVertex v)
{
    float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
    return v.p - v.face * back_lift;
}

vec3 sec_sharc_albedo(vec3 diffuse, vec3 orig_f0, float roughness)
{
    float f0_peak = max(orig_f0.r, max(orig_f0.g, orig_f0.b));
    if (f0_peak >= 0.20)
    {
        float metal_w = mix(0.22, 0.55, smoothstep(0.18, 0.50, roughness));
        return min(diffuse + orig_f0 * metal_w, vec3(0.95));
    }
    float rough_metal_w = smoothstep(0.35, 0.65, roughness);
    return diffuse + orig_f0 * (0.45 * rough_metal_w);
}

void sec_sharc_accumulate_clamped(vec3 p, vec3 face, vec3 cam_pos, vec3 sharc_rad)
{
    float s_lum = wf_luminance(sharc_rad);
    vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
    sharc_accumulate(p, face, cam_pos, s_clamped);
}

// Energy-conserving thin-sheet diffuse/transmission lobe selection:
// transmit through back hemisphere with probability t_share, front reflect with 1 - t_share.
void sec_sample_diffuse_bounce(PtVertex v, vec3 origin, float t_share, inout uint h,
    out bool fol_transmit, out vec3 hemi_face, out vec3 b_origin, out vec3 b_ray)
{
    fol_transmit = (t_share > 0.0) && (wf_random(h) < t_share);
    vec3 hemi_n = fol_transmit ? -v.n : v.n;
    hemi_face = fol_transmit ? -v.face : v.face;
    b_ray = wf_cosine(hemi_n, wf_random_pair(h));
    if (dot(hemi_face, b_ray) <= 0.0)
        b_ray = wf_cosine(hemi_face, wf_random_pair(h));
    if (fol_transmit)
        b_origin = sec_back_origin(v);
    else
        b_origin = origin;
}

#if !SEC_DIFFUSE_ONLY
float sec_emission_weight(bool delta, bool specular_path, float ray_cone_y, bool hit_is_nee_emitter)
{
    float cone_r = sqrt(max(ray_cone_y, 0.0));
    return delta ? 1.0 : (specular_path
        ? (1.0 - (hit_is_nee_emitter ? smoothstep(0.03, 0.12, cone_r) : smoothstep(0.35, 0.65, cone_r)))
        : 0.0);
}

// Exact height-correlated Smith GGX multiscatter energy compensation (shared via pt_kulla_conty_factor)
void sec_apply_kulla_conty(inout PtVertex v, vec3 orig_f0, vec3 orig_f90,
    bool glossy_surface, bool pure_mirror, float sec_nv)
{
    if (glossy_surface && !pure_mirror && v.roughness > 0.02)
    {
        vec3 f_ms = pt_kulla_conty_factor(orig_f0, v.roughness, sec_nv);
        v.f0 = orig_f0 * f_ms;
        v.f90 = orig_f90 * f_ms;
    }
}

void sec_sample_glossy_bounce(PtVertex v, bool term_delta, float chance, inout uint h,
    out vec3 b_ray, out vec3 b_w)
{
    float alpha = max(v.roughness * v.roughness, 0.001);
    vec2 u_spec = wf_random_pair(h);
    vec3 hv = term_delta ? v.n : pt_visible_normal(v.v, v.n, alpha, u_spec);
    b_ray = reflect(-v.v, hv);
    vec3 shade_n = v.n;
    if (dot(v.face, b_ray) <= 0.0 || dot(shade_n, b_ray) <= 0.0)
    {
        shade_n = v.face;
        hv = term_delta ? v.face : pt_visible_normal(v.v, v.face, alpha, u_spec);
        b_ray = reflect(-v.v, hv);
        if (dot(v.face, b_ray) <= 0.0)
        {
            hv = v.face;
            b_ray = reflect(-v.v, v.face);
        }
        float face_r = dot(v.face, b_ray);
        if (face_r < 0.08)
            b_ray = normalize(b_ray + v.face * (0.08 - face_r));
    }
    float nv = max(dot(shade_n, v.v), 1.0e-4), nl = max(dot(shade_n, b_ray), 1.0e-4);
    float sv = pt_smith(nv, alpha * alpha), sl = pt_smith(nl, alpha * alpha);
    float ratio = nl * (nv + sv) / max(nl * sv + nv * sl, 1.0e-9);
    b_w = pt_fresnel(v, max(dot(v.v, hv), 0.0)) * (ratio / max(chance, 0.08));
}
#endif // !SEC_DIFFUSE_ONLY

void sec_store_terminal_result(PtVertex v, uint ray_idx, uint packed_flags, float hit_t,
    bool specular_path, bool spec_capture, bool playable, bool glossy_surface,
    bool pt_b2_glossy, bool pt_b2_any,
    vec3 out_pw, vec3 out_rt, vec3 rad, vec3 sharc_rad)
{
    bool first_diffuse = !specular_path && (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    if (first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        uint pt_meta = ((own.read.w & WF_READ_FLAG_RESTIR_PT) != 0)
            ? wf_pt_pack_meta(v.roughness, glossy_surface && v.roughness < 0.35, pt_b2_glossy, pt_b2_any)
            : 0u;
        wf_gi_store_init_pt(ray_pixel, (-v.v) * ht, ht, out_rt * rad, v.face, pt_meta);
    }
#if !SEC_DIFFUSE_ONLY
    else if (spec_capture)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
#if WF_DIRECTIONAL
        vec3 reusable, local;
        wf_spec_split(out_rt * rad, out_rt * sharc_rad, playable ? 8.0 : 32.0, reusable, local);
        ivec2 rc = wf_res_coord(ray_pixel);
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc,
            wf_res_pack_pos(vec4(v.p, max(hit_t, 1.0e-4)), v.face, 1u, v.roughness, true));
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc,
            uvec4(wf_pack_rgb9e5(reusable), wf_pack_rgb9e5(local), 0u, 0u));
#else
        wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), out_rt * rad, v.face);
#endif
    }
#endif
    else
    {
        wf_result_add(ray_idx, out_pw * out_rt * rad);
    }
}

// ============================================================================
// 2. Canonical Secondary Static Lamps (ReGIR -> Light BVH, single-rayQueryEXT)
// ============================================================================

#if SEC_DIFFUSE_ONLY
void sec_static_lamps(PtVertex v, vec3 sharc_albedo, vec3 origin, inout uint h, int candidates, bool paired,
    out vec3 diffuse)
#else
void sec_static_lamps(PtVertex v, vec3 origin, inout uint h, int candidates, bool paired, bool glossy_b2,
    out vec3 diffuse, out vec3 specular, out uint winner)
#endif
{
    diffuse = vec3(0.0);
#if !SEC_DIFFUSE_ONLY
    specular = vec3(0.0);
    winner = LT2_BAKE_NO_LAMP;
#endif
    uint count = wf_lamp_word(0u);
    if (count == 0u || !(wf_lamp_float(2u) > 0.0))
        return;
    bool use_bvh = (own.seed.w & WF_FLAG_LAMP_GRID) != 0u && wf_lamp_bvh_ready(count);
#if !SEC_STATIC_ALLOW_NON_BVH
    if (!use_bvh)
        return;
#endif

    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
#if SEC_STATIC_ALLOW_NON_BVH
    if (use_bvh && playable && lt2_sun_count() > 0)
#else
    if (playable && lt2_sun_count() > 0)
#endif
    {
        Lt2Light s0 = lt2_sun(0);
        float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
        float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.025;
#if SEC_STATIC_OUTDOOR_FLOOR
        bool outdoor_sky = lt2_buffers[WF_BUF_COUNTS].words[12] != 0u;
        if (sun_floor > 0.01 || outdoor_sky)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            float imp_floor = sun_floor > 0.01 ? max(sun_floor, 0.015) : 0.008;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < imp_floor)
                return;
        }
#else
        if (sun_floor > 0.01)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < max(sun_floor, 0.015))
                return;
        }
#endif
    }

    uint regir_base = 0u;
    bool use_regir_bounce = false;
#if SEC_STATIC_REGIR_JITTER
    if ((own.seed.w & WF_FLAG_SECONDARY_REGIR) != 0u && use_bvh)
        use_regir_bounce = wf_regir_cell_lookup(v.p, v.face, wf_random_pair(h), count, regir_base);
#else
    if ((own.seed.w & WF_FLAG_SECONDARY_REGIR) != 0u &&
        lt2_buffers[WF_BUF_REGIR].words[7u] == count)
    {
        bool cell_ok;
        uint cid = wf_regir_cell_id(v.p, v.face, cell_ok);
        if (cell_ok)
        {
            regir_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
            use_regir_bounce = true;
        }
    }
#endif

#if !SEC_DIFFUSE_ONLY
    bool is_matte = all(equal(max(v.f0, v.f90), vec3(0.0)));
    uint chosen_k = LT2_BAKE_NO_LAMP;
    bool chosen_still = false;
#endif
    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
#if SEC_STATIC_ALLOW_NON_BVH
    float u0_bvh = use_bvh ? wf_random(h) : 0.0;
#else
    float u0_bvh = wf_random(h);
#endif
    int eff_candidates = use_regir_bounce ? (paired ? 2 : 3) : candidates;
    uint regir_stride = use_regir_bounce ? max(WF_REGIR_SLOTS / uint(max(eff_candidates, 1)), 1u) : 1u;
    uint regir_start = use_regir_bounce ? (wf_next(h) & (WF_REGIR_SLOTS - 1u)) : 0u;
    bool saw_valid_regir = false;
    float denom_candidates = float(eff_candidates);
    for (int pass_i = 0; pass_i < 2; ++pass_i)
    {
        bool regir_pass = (pass_i == 0) && use_regir_bounce;
        int loop_n = (pass_i == 0) ? eff_candidates : candidates;
        if (pass_i == 1)
        {
            if (!use_regir_bounce || saw_valid_regir)
                break;
            denom_candidates = float(candidates);
        }
        float inv_loop_n = 1.0 / float(max(loop_n, 1));
        for (int m = 0; m < loop_n; ++m)
        {
            uint k;
            float chance = 0.0;
            if (regir_pass)
            {
                uint rslot = (regir_start + uint(m) * regir_stride) & (WF_REGIR_SLOTS - 1u);
                uint rword = lt2_buffers[WF_BUF_REGIR].words[regir_base + rslot];
                uint rk = rword & 0xFFFFu;
                k = rk == 0xFFFFu ? LT2_BAKE_NO_LAMP : rk;
                chance = wf_unpack_e6m10(rword >> 16u);
                if (k < count && chance > 0.0)
                    saw_valid_regir = true;
            }
#if SEC_STATIC_ALLOW_NON_BVH
            else if (use_bvh)
            {
                float u_bvh = fract(u0_bvh + float(m) * inv_loop_n);
                k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, chance);
            }
            else
            {
                uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u;
                uint bucket = min(uint(wf_random(h) * float(count)), count - 1u);
                k = wf_random(h) < wf_lamp_float(alias_at + 2u * bucket) ? bucket :
                    wf_lamp_word(alias_at + 2u * bucket + 1u);
                if (k < count)
                    chance = wf_lamp_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / wf_lamp_float(2u);
            }
#else
            else
            {
                float u_bvh = fract(u0_bvh + float(m) * inv_loop_n);
                k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, chance);
            }
#endif
            if (k >= count || !(chance > 0.0))
                continue;
            vec2 xi = wf_random_pair(h);
            vec3 y;
            float density, bound;
#if SEC_DIFFUSE_ONLY
            vec3 f = pt_wf_lamp_fast(k, v.p, v.n, v.face, xi, y, density, bound);
            float f_lum = wf_luminance(f);
            if (!(f_lum > 0.0) || !(density > 0.0))
                continue;
            vec3 ld = normalize(y - v.p);
            float target = wf_luminance(f * (sharc_albedo * pt_diffuse_share(v, ld)));
#else
            float unused_area;
            bool is_still;
            vec3 f = pt_wf_lamp_fast_ex(k, v.p, v.n, v.face, xi, y, density, bound, is_still, unused_area);
            float f_lum = wf_luminance(f);
            if (!(f_lum > 0.0) || !(density > 0.0))
                continue;
            float target;
            if (is_matte)
            {
                target = wf_luminance(f * v.diffuse);
            }
            else
            {
                vec3 l = normalize(y - v.p);
                vec3 response = v.diffuse * pt_diffuse_share(v, l);
                if (!pt_mirror(v) || is_still)
                {
                    float nl_ratio = 1.0;
                    if (!is_still)
                    {
                        float fl = max(dot(v.face, l), 0.0);
                        float nl = max(dot(v.n, l), 0.0);
                        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
                        nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
                    }
                    PtVertex vs = v;
                    vs.roughness = max(v.roughness, 0.25);
                    response += pt_specular(vs, l) * nl_ratio;
                }
                target = wf_luminance(f * response);
            }
#endif
            if (!(target > 0.0) || isinf(target))
                continue;
            float q = chance * density;
            float max_w = playable
                ? min(16.0 * bound, 32.0)
                : (bound * min(target / max(f_lum, 1.0e-12), 8.0)) / max(chance, 1.0e-6);
            float weight = q > 0.0 ? min(target / q, max_w) : 0.0;
            if (!(weight > 0.0) || isinf(weight))
                continue;
            sum += weight;
            if (wf_random(h) * sum < weight)
            {
                chosen_target = target;
                chosen_f = f;
                chosen_y = y;
#if !SEC_DIFFUSE_ONLY
                chosen_k = k;
                chosen_still = is_still;
#endif
            }
        }
    }
    if (!(chosen_target > 0.0))
        return;
    if (paired)
    {
        float keep = sec_shadow_prob(sum / denom_candidates);
        if (keep < 1.0)
        {
            if (wf_random(h) >= keep)
                return;
            sum /= keep;
        }
    }
    else if (playable && sum < 0.00025 * denom_candidates)
        return;
    vec3 ray = chosen_y - origin;
    float length_to = length(ray);
    if (!(length_to > 0.0))
        return;
#if SEC_STATIC_VIS_MODE == 1
    vec3 lamp_vis = lt2_ray_vis_fused_glass(origin, ray / length_to, length_to, !playable && wf_has_glass());
#elif SEC_STATIC_VIS_MODE == 2
    vec3 lamp_vis = lt2_ray_vis_fused_glass(origin, ray / length_to, length_to, !(playable && paired) && wf_has_glass());
#else
    vec3 lamp_vis = lt2_ray_vis_fused_glass(origin, ray / length_to, length_to, wf_has_glass());
#endif
    vec3 e = chosen_f * (sum / (denom_candidates * chosen_target)) * lamp_vis;
    vec3 to_l = chosen_y - v.p;
    float to_l2 = dot(to_l, to_l);
    if (to_l2 > 0.0)
    {
#if SEC_DIFFUSE_ONLY
        diffuse = e * pt_diffuse_share(v, to_l * inversesqrt(to_l2));
        if (any(isnan(diffuse)) || any(isinf(diffuse)))
            diffuse = vec3(0.0);
        if (playable)
        {
            float rad_lum = wf_luminance(sharc_albedo * diffuse);
            if (rad_lum > 4.5)
                diffuse *= 4.5 / rad_lum;
        }
#else
        if (is_matte)
        {
            diffuse = e;
        }
        else
        {
            vec3 l = to_l * inversesqrt(to_l2);
            diffuse = e * pt_diffuse_share(v, l);
            if (!pt_mirror(v) || chosen_still)
            {
                float lamp_spec = (glossy_b2 && !chosen_still && v.roughness < 0.08)
                    ? smoothstep(0.0, 0.08, v.roughness) : 1.0;
                if (lamp_spec > 0.0)
                {
                    float nl_ratio = 1.0;
                    if (!chosen_still)
                    {
                        float fl = max(dot(v.face, l), 0.0);
                        float nl = max(dot(v.n, l), 0.0);
                        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
                        nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
                    }
                    PtVertex vs = v;
                    vs.roughness = max(v.roughness, 0.25);
                    specular = e * pt_specular(vs, l) * (lamp_spec * nl_ratio);
                }
            }
        }
        if (any(isnan(diffuse)) || any(isinf(diffuse)))
            diffuse = vec3(0.0);
        if (any(isnan(specular)) || any(isinf(specular)))
            specular = vec3(0.0);
        if (playable)
        {
            float spec_lum = wf_luminance(specular);
            if (spec_lum > 2.0)
                specular *= 2.0 / spec_lum;
            float rad_lum = wf_luminance(v.diffuse * diffuse + specular);
            if (rad_lum > 4.5)
            {
                float scale = 4.5 / rad_lum;
                diffuse *= scale;
                specular *= scale;
            }
        }
        winner = chosen_k;
#endif
    }
}

// ============================================================================
// 3. Canonical Secondary Direct Suns & Dynamic Changing Lights (Single-Loop RIS)
// ============================================================================

struct SecChangingCand
{
    vec3 q;
    f16vec3 d;
#if !SEC_DIFFUSE_ONLY
    f16vec3 s;
#endif
    float reach;
    uvec3 skip;
    uint emitter;
    uint flags; // bit 0 = fp_self, bit 1 = back_lit
    float target;
};

#if SEC_DIFFUSE_ONLY
void sec_direct_suns(PtVertex v, vec3 origin, inout uint h, inout vec3 diffuse)
#else
void sec_direct_suns(PtVertex v, vec3 origin, bool specular_path, bool delta, inout uint h,
    inout vec3 diffuse, inout vec3 specular)
#endif
{
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u)
        return;
    float cam_dist = length(pass.camera[0].xyz - v.p);
    vec3 sun_origin = lt2_first_person(v.owner)
        ? origin
        : (v.p + v.face * max(v.owner == 0u ? 0.0015 : wf_lift(v.p), min(0.0008 * cam_dist, 0.12)));
    float t_share = sec_foliage_t_share(v);
    float r_share = 1.0 - t_share;
    for (int s = 0; s < lt2_sun_count(); ++s)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 sun_axis = normalize(sun.axis.xyz);
        vec3 l_raw = lt2_sun_direction_from(s, sun, wf_random_pair(h));
        float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
        float disk_w = smoothstep(0.02, 0.22, grazing_sun);
        vec3 l = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
        float nl = dot(v.n, l);
        float fl = dot(v.face, l);
        bool front_sun = (nl > 0.0 && fl > 0.0);
        bool back_sun = v.foliage && (t_share > 0.0) && (nl < 0.0 && fl < 0.0);
        if (front_sun || back_sun)
        {
            vec3 back_orig = sec_back_origin(v);
            vec3 s_orig = front_sun ? sun_origin : back_orig;
#if SEC_SUN_VIS_MODE == 1
            bool playable_sun = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
            vec3 sun_through = lt2_ray_vis_fused_glass(s_orig, l, lt2_sun_reach(sun), !playable_sun && wf_has_glass());
#elif SEC_SUN_VIS_MODE == 2
            bool fast_sun_vis = !delta && (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
            vec3 sun_through = lt2_ray_vis_fused_glass(s_orig, l, lt2_sun_reach(sun), !fast_sun_vis && wf_has_glass());
#else
            vec3 sun_through = lt2_ray_vis_fused_glass(s_orig, l, lt2_sun_reach(sun), wf_has_glass());
#endif
            if (back_sun)
            {
                diffuse += sun.colour.rgb * ((-nl) * t_share) * sun_through * pt_diffuse_share(v, -l);
            }
            else
            {
#if SEC_DIFFUSE_ONLY
                diffuse += sun.colour.rgb * (nl * (v.foliage ? r_share : 1.0)) * sun_through * pt_diffuse_share(v, l);
#else
                vec3 e = sun.colour.rgb * nl * sun_through;
                diffuse += e * (v.foliage ? r_share : 1.0) * pt_diffuse_share(v, l);
                PtVertex vs = v;
                vs.roughness = max(v.roughness, specular_path ? (delta ? 0.06 : 0.12) : 0.25);
                vec3 sun_spec = e * pt_specular(vs, l);
                float ss_cap = specular_path ? (delta ? 12.0 : 8.0) : 4.0;
                float ss_lum = wf_luminance(sun_spec);
                if (ss_lum > ss_cap)
                    sun_spec *= ss_cap / ss_lum;
                specular += sun_spec;
#endif
            }
        }
    }
}

#if SEC_DIFFUSE_ONLY
bool sec_eval_changing_cand(PtVertex v, vec3 sharc_albedo, uint row, float t_share,
    inout uint h, out SecChangingCand out_c)
#else
bool sec_eval_changing_cand(PtVertex v, uint row, bool specular_path, bool delta,
    float t_share, inout uint h, out SecChangingCand out_c)
#endif
{
    out_c.target = 0.0;
    Lt2Light l = lt2_light_record(row);
    Lt2LightMore m = lt2_light_more(row);
    int shape = int(l.axis.w + 0.5);
    if (shape == LT2_LIGHT_SUN || (m.unlit != 0u && m.unlit == v.owner) ||
        (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return false;
    bool finite_area = (shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE);
    if (l.position.w > 0.0)
    {
        vec3 dl = v.p - l.position.xyz;
        float max_r = l.position.w + max(l.extent.x, 0.0) +
            ((shape == LT2_LIGHT_LINE || finite_area) ? max(l.extent.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return false;
    }
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return false;

    vec2 u_uv = wf_random_pair(h);
    vec3 q;
    vec3 e = wf_eval_changing_irradiance(v, l, m, u_uv, q);
    bool back_lit = false;
    if (!(wf_luminance(e) > 0.0) && v.foliage && t_share > 0.0)
    {
        PtVertex vb = v;
        vb.face = -v.face;
        vb.n = -v.n;
        e = wf_eval_changing_irradiance(vb, l, m, u_uv, q);
        back_lit = wf_luminance(e) > 0.0;
    }
    if (!(wf_luminance(e) > 0.0))
        return false;
    vec3 to_l = q - v.p;
    float d2 = dot(to_l, to_l);
    if (!(d2 > 1.0e-12))
        return false;
    vec3 l_dir = to_l * inversesqrt(d2);

    float fol_scale = v.foliage ? (back_lit ? t_share : (1.0 - t_share)) : 1.0;
    vec3 cand_d = e * pt_diffuse_share(v, back_lit ? -l_dir : l_dir) * fol_scale;
#if SEC_DIFFUSE_ONLY
    if (any(isnan(cand_d)) || any(isinf(cand_d)))
        cand_d = vec3(0.0);
    float target = wf_luminance(sharc_albedo * cand_d);
#else
    vec3 cand_s = vec3(0.0);
    if (!back_lit && (m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u && (!pt_mirror(v) || m.emitter == 0u))
    {
        float fl = max(dot(v.face, l_dir), 0.0);
        float nl = max(dot(v.n, l_dir), 0.0);
        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
        float nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
        PtVertex vs = v;
        if (specular_path)
        {
            float r_floor = finite_area ? (delta ? 0.04 : 0.08) : (delta ? 0.08 : 0.14);
            vs.roughness = max(v.roughness, r_floor);
        }
        else
        {
            vs.roughness = max(v.roughness, 0.25);
        }
        bool use_mrp = finite_area &&
            (((own.seed.w & WF_FLAG_AREA_MRP) != 0u) || ((m.flags & LT2_LIGHT_FLAG_AREA_MRP) != 0u));
        vec3 spec_brdf = use_mrp ? wf_area_mrp_specular(vs, l, m, shape, l_dir) : pt_specular(vs, l_dir);
        cand_s = e * spec_brdf * nl_ratio;
    }
    if (any(isnan(cand_d)) || any(isinf(cand_d)))
        cand_d = vec3(0.0);
    if (any(isnan(cand_s)) || any(isinf(cand_s)))
        cand_s = vec3(0.0);
    float target = wf_luminance(v.diffuse * cand_d + cand_s);
#endif
    if (!(target > 0.0) || isinf(target))
        return false;

    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;
    out_c.q = q;
    out_c.d = wf_to_f16_rad(cand_d);
#if !SEC_DIFFUSE_ONLY
    out_c.s = wf_to_f16_rad(cand_s);
#endif
    out_c.reach = (m.emitter != 0u || carried || projectile || finite_area) ? -1.0 : max(l.extent.x, 0.0);
    out_c.skip = carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self ? v.owner : 0u);
    out_c.emitter = carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter;
    out_c.flags = (fp_self ? 1u : 0u) | (back_lit ? 2u : 0u);
    out_c.target = target;
    return true;
}

#if SEC_DIFFUSE_ONLY
void sec_commit_changing_cand(PtVertex v, vec3 sharc_albedo, vec3 origin, SecChangingCand c,
    float sample_weight, inout vec3 diffuse)
#else
void sec_commit_changing_cand(PtVertex v, vec3 origin, SecChangingCand c, float sample_weight,
    bool specular_path, bool delta, inout vec3 diffuse, inout vec3 specular)
#endif
{
    vec3 back_orig = sec_back_origin(v);
    vec3 l_orig = ((c.flags & 2u) != 0u) ? back_orig : origin;
    vec3 to = c.q - l_orig;
    float d = length(to);
    if (!(d > 0.0))
        return;
    float reach = c.reach < 0.0 ? d : (d - c.reach);
    vec3 vis = vec3(1.0);
    if (reach > 0.0)
    {
        uint saved_mask = wf_ray_mask;
        if ((c.flags & 1u) != 0u)
            wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
        vis = lt2_ray_vis_path_fused_glass(l_orig, to / d, reach, c.skip, c.emitter, wf_has_glass());
        wf_ray_mask = saved_mask;
        if (!(wf_luminance(vis) > 0.0))
            return;
    }
    vec3 dynamic_d = vec3(c.d) * (vis * sample_weight);
#if SEC_DIFFUSE_ONLY
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        float dlum = wf_luminance(sharc_albedo * dynamic_d);
        if (dlum > 12.0)
            dynamic_d *= 12.0 / dlum;
    }
    diffuse += dynamic_d;
#else
    vec3 dynamic_s = vec3(c.s) * (vis * sample_weight);
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        float dcap = specular_path ? (delta ? 48.0 : 24.0) : 12.0;
        float dlum = wf_luminance(v.diffuse * dynamic_d + dynamic_s);
        if (dlum > dcap)
        {
            float s = dcap / dlum;
            dynamic_d *= s;
            dynamic_s *= s;
        }
    }
    diffuse += dynamic_d;
    specular += dynamic_s;
#endif
}

#if SEC_DIFFUSE_ONLY
void sec_direct_suns_and_changing(PtVertex v, vec3 sharc_albedo, vec3 origin, inout uint h, inout vec3 diffuse)
#else
void sec_direct_suns_and_changing(PtVertex v, vec3 origin, bool specular_path, bool delta,
    float ray_cone_y, inout uint h, inout vec3 diffuse, inout vec3 specular)
#endif
{
    if (WF_SECONDARY_HAS_SUN)
    {
#if SEC_DIFFUSE_ONLY
        sec_direct_suns(v, origin, h, diffuse);
#else
        sec_direct_suns(v, origin, specular_path, delta, h, diffuse, specular);
#endif
    }
    if (!WF_SECONDARY_HAS_CHANGING)
        return;
    uvec3 range_ex = lt2_lights_at_ex(v.p);
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
        return;
    float t_share = sec_foliage_t_share(v);
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool exact_all = !playable || range.y <= 2u;
#if SEC_CHANGING_M_MODE == 0
    uint M = (specular_path && range.y >= 4u) ? 4u : 2u;
#elif SEC_CHANGING_M_MODE == 1
    uint M = (specular_path && (delta || ray_cone_y < 0.036) && range.y >= 4u) ? 4u : 2u;
#else
    uint M = 2u;
#endif
#if SEC_SINGLE_LOOP_CHANGING
    // Two-phase zero-overlap changing-light RIS + single lexical sec_commit_changing_cand() site:
    // Phase 1 runs M-tap RIS with ZERO rayQueryEXT live ranges and retains only 3 scalars
    // (win_row, win_h, win_W) instead of a 14-VGPR SecChangingCand struct.
    // Phase 2 commits exact_all OR (flashlight + RIS winner) through ONE rayQueryEXT traversal,
    // cutting HAS_CHANGING code size by ~70 KB while avoiding RDNA Wave32 VGPR spills.
    uint flashlight = 0xffffffffu;
    uint win_row = 0xffffffffu;
    uint win_h = 0u;
    float win_W = 1.0;
    uint commit_count = range.y;
    if (!exact_all)
    {
        if (dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
            flashlight = lt2_changing_flashlight(range);
        float w_sum = 0.0;
        float win_target = 0.0;
        for (uint m = 0u; m < M; ++m)
        {
            float prob;
            uint row = lt2_sample_changing_fast(range_ex, wf_next(h), prob);
            if (row == 0xffffffffu || !(prob > 0.0) || row == flashlight)
                continue;
            uint cand_h = h;
            SecChangingCand cand;
#if SEC_DIFFUSE_ONLY
            if (!sec_eval_changing_cand(v, sharc_albedo, row, t_share, h, cand))
                continue;
#else
            if (!sec_eval_changing_cand(v, row, specular_path, delta, t_share, h, cand))
                continue;
#endif
            float w = cand.target / prob;
            if (!(w > 0.0) || isinf(w))
                continue;
            w_sum += w;
            if (wf_random(h) * w_sum < w)
            {
                win_row = row;
                win_h = cand_h;
                win_target = cand.target;
            }
        }
        if (win_row != 0xffffffffu && win_target > 0.0 && w_sum > 0.0 && !isinf(w_sum))
            win_W = w_sum / (float(M) * win_target);
        else
            win_row = 0xffffffffu;
        commit_count = (flashlight != 0xffffffffu ? 1u : 0u) + (win_row != 0xffffffffu ? 1u : 0u);
    }
    for (uint step = 0u; step < commit_count; ++step)
    {
        uint row;
        uint eval_h;
        float commit_w = 1.0;
        bool use_win_h = false;
        if (exact_all)
        {
            row = lt2_light_row(range.x + step);
            eval_h = h;
        }
        else if (flashlight != 0xffffffffu && step == 0u)
        {
            row = flashlight;
            eval_h = h;
        }
        else
        {
            row = win_row;
            eval_h = win_h;
            commit_w = win_W;
            use_win_h = true;
        }
        SecChangingCand commit_c;
#if SEC_DIFFUSE_ONLY
        bool ok_c = sec_eval_changing_cand(v, sharc_albedo, row, t_share, eval_h, commit_c);
#else
        bool ok_c = sec_eval_changing_cand(v, row, specular_path, delta, t_share, eval_h, commit_c);
#endif
        if (!use_win_h)
            h = eval_h;
        if (ok_c)
        {
#if SEC_DIFFUSE_ONLY
            sec_commit_changing_cand(v, sharc_albedo, origin, commit_c, commit_w, diffuse);
#else
            sec_commit_changing_cand(v, origin, commit_c, commit_w, specular_path, delta, diffuse, specular);
#endif
        }
    }
#else
    if (exact_all)
    {
        for (uint i = 0u; i < range.y; ++i)
        {
            SecChangingCand cand;
#if SEC_DIFFUSE_ONLY
            if (sec_eval_changing_cand(v, sharc_albedo, lt2_light_row(range.x + i), t_share, h, cand))
                sec_commit_changing_cand(v, sharc_albedo, origin, cand, 1.0, diffuse);
#else
            if (sec_eval_changing_cand(v, lt2_light_row(range.x + i), specular_path, delta, t_share, h, cand))
                sec_commit_changing_cand(v, origin, cand, 1.0, specular_path, delta, diffuse, specular);
#endif
        }
        return;
    }
    uint flashlight = 0xffffffffu;
    if (dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
        flashlight = lt2_changing_flashlight(range);
    if (flashlight != 0xffffffffu)
    {
        SecChangingCand fl_c;
#if SEC_DIFFUSE_ONLY
        if (sec_eval_changing_cand(v, sharc_albedo, flashlight, t_share, h, fl_c))
            sec_commit_changing_cand(v, sharc_albedo, origin, fl_c, 1.0, diffuse);
#else
        if (sec_eval_changing_cand(v, flashlight, specular_path, delta, t_share, h, fl_c))
            sec_commit_changing_cand(v, origin, fl_c, 1.0, specular_path, delta, diffuse, specular);
#endif
    }
    SecChangingCand win;
    win.target = 0.0;
    float w_sum = 0.0;
    for (uint m = 0u; m < M; ++m)
    {
        float prob;
        uint row = lt2_sample_changing_fast(range_ex, wf_next(h), prob);
        if (row == 0xffffffffu || !(prob > 0.0) || row == flashlight)
            continue;
        SecChangingCand cand;
#if SEC_DIFFUSE_ONLY
        if (!sec_eval_changing_cand(v, sharc_albedo, row, t_share, h, cand))
            continue;
#else
        if (!sec_eval_changing_cand(v, row, specular_path, delta, t_share, h, cand))
            continue;
#endif
        float w = cand.target / prob;
        if (!(w > 0.0) || isinf(w))
            continue;
        w_sum += w;
        if (wf_random(h) * w_sum < w)
            win = cand;
    }
    if (win.target > 0.0 && w_sum > 0.0 && !isinf(w_sum))
    {
        float W = w_sum / (float(M) * win.target);
#if SEC_DIFFUSE_ONLY
        sec_commit_changing_cand(v, sharc_albedo, origin, win, W, diffuse);
#else
        sec_commit_changing_cand(v, origin, win, W, specular_path, delta, diffuse, specular);
#endif
    }
#endif
}

// ============================================================================
// 4. Canonical Secondary Surface Reconstruction (BSP & Model -> PtVertex)
// ============================================================================
// Zero-early-return void helper for PtVertex assembly + direct-return macros so
// glslang/spirv-opt emit ZERO synthetic OpPhi merge blocks for out-struct fields.

void sec_populate_vertex(vec3 world_pos, vec3 flat_n, vec3 dir, float wide,
    uint owner, uint instance, uint triangle, uint material, bool is_foliage,
    PbrSurface surf, out PtVertex v)
{
    v.p = world_pos;
    v.face = flat_n;
    v.v = -dir;
    v.n = dot(surf.normal, v.v) <= 0.0 ? v.face : surf.normal;
    v.diffuse = surf.diffuse;
    v.f0 = surf.f0;
    v.f90 = surf.f90;
    v.roughness = surf.roughness;
    v.owner = owner;
    v.instance = instance;
    v.cone = vec2(wide, 0.0);
    v.triangle = triangle;
    v.foliage = is_foliage;
    v.foliage_trans = is_foliage ? clamp(surf.aux_weight, 0.0, 0.50) : 0.0;
    if (v.foliage && v.foliage_trans <= 0.001 && material < PBR_MATERIALS_MAX)
    {
        float cold_trans = unpackHalf2x16(PBR_MAT_WORD(material, 31u)).x;
        v.foliage_trans = (cold_trans > 0.001) ? clamp(cold_trans, 0.0, 0.50) : 0.16;
    }
}

#if !SEC_MODEL_HIT
void sec_decode_bsp_tri(uint record, uint attributes, uint prim, vec2 bary, bool need_tbn,
    out uint material, out vec2 uv[3], out vec3 position[3], out vec2 st, out mat3 tbn, out vec3 flat_n, out vec3 world_pos)
{
    uint corners = table.words[record] + prim * 3u;
    uint material_word = table.words[table.words[record + 2u] + (prim >> 1)];
    material = (material_word >> ((prim & 1u) << 4)) & 0xFFFFu;
    uint triangles = (attributes - table.words[record]) / 3u;
    uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;

    f16vec3 normal[3];
#if !SEC_DIFFUSE_ONLY
    f16vec3 tangent[3];
    float flip = 1.0;
#endif
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)];
        uint first = attributes + index * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        normal[corner] = wf_to_f16_nrm(lt2_unfold(unpackSnorm2x16(table.words[first + 2u])));
#if !SEC_DIFFUSE_ONLY
        if (need_tbn)
        {
            tangent[corner] = wf_to_f16_nrm(lt2_unfold(unpackSnorm2x16(table.words[first + 3u])));
            if ((table.words[first + 5u] & 1u) != 0u)
                flip = -1.0;
        }
#endif
        uint where = positions + index * 3u;
        position[corner] = uintBitsToFloat(uvec3(table.words[where], table.words[where + 1u], table.words[where + 2u]));
    }

    vec3 bw = vec3(1.0 - bary.x - bary.y, bary);
    f16vec3 bw16 = f16vec3(bw);
    st = bw.x * uv[0] + bw.y * uv[1] + bw.z * uv[2];
    vec3 nn = normalize(vec3(bw16.x * normal[0] + bw16.y * normal[1] + bw16.z * normal[2]));
#if !SEC_DIFFUSE_ONLY
    if (need_tbn)
    {
        vec3 tt = vec3(bw16.x * tangent[0] + bw16.y * tangent[1] + bw16.z * tangent[2]);
        tt = normalize(tt - nn * dot(nn, tt));
        tbn = mat3(tt, cross(nn, tt) * flip, nn);
    }
    else
#endif
        tbn = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), nn);

    flat_n = cross(position[1] - position[0], position[2] - position[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : nn;
    flat_n = dot(flat_n, nn) < 0.0 ? -flat_n : flat_n;
    world_pos = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
}

PbrSurface sec_eval_bsp_pbr(uint material, bool specular_path, vec2 st,
    vec2 uv[3], vec3 position[3], mat3 tbn, vec3 flat_n, vec3 world_pos, vec3 ray_origin, vec3 dir, float wide)
{
    vec3 n = tbn[2] * (dot(tbn[2], flat_n) < 0.0 ? -1.0 : 1.0);
    vec2 dx, dy;
    wf_cone_footprint(dir, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);

    PbrEvalContext ctx = pbr_eval_context_init();
    ctx.mat_id = material;
    ctx.is_primary = false;
    ctx.is_specular_path = specular_path;
    ctx.st = st;
    ctx.dst_dx = dx;
    ctx.dst_dy = dy;
    ctx.world_pos = world_pos;
    ctx.geo_n = n;
    ctx.flat_n = flat_n;
    ctx.tbn = tbn;
    ctx.eye = ray_origin;
    ctx.view_dir = -dir;
    ctx.cone_width = wide;
    ctx.frame_at = pass.owners.y;
    return pt_eval_canonical_pbr(ctx);
}

#if !SEC_DIFFUSE_ONLY
#define SEC_APPLY_BSP_WEATHER(v_out, apply_weather) \
    if ((apply_weather) && pass.weather_params.x > 0.5 && pass.weather_params.x < 1.5 && pass.weather_params.z > 0.0) { \
        lt2_weather_apply_surface((v_out).p, (v_out).face, (v_out).owner, (v_out).n, (v_out).roughness, (v_out).f0, (v_out).f90); \
        if (dot((v_out).n, (v_out).v) <= 0.0) (v_out).n = (v_out).face; \
    }
#else
#define SEC_APPLY_BSP_WEATHER(v_out, apply_weather)
#endif

#define SEC_BUILD_BSP_VERTEX_OR_RETURN(mesh_in, prim_raw_in, geom_in, inst_in, bary_in, ro_in, dir_in, hit_t_in, cone_in, spec_in, need_tbn_in, weather_in, v_out, surf_out, mat_out, wide_out) \
    uint _sec_rec = (mesh_in) << 2; \
    uint _sec_attrs = table.words[_sec_rec + 1u]; \
    if (_sec_attrs == 0u) return; \
    uint _sec_prim = (prim_raw_in) + ((geom_in) == 1 ? table.words[_sec_rec + 3u] : 0u); \
    vec2 _sec_uv[3], _sec_st; \
    vec3 _sec_pos[3], _sec_flat_n, _sec_wp; \
    mat3 _sec_tbn; \
    sec_decode_bsp_tri(_sec_rec, _sec_attrs, _sec_prim, (bary_in), (need_tbn_in), mat_out, _sec_uv, _sec_pos, _sec_st, _sec_tbn, _sec_flat_n, _sec_wp); \
    if (dot(_sec_flat_n, (dir_in)) > 0.0) return; \
    wide_out = (cone_in).x + (cone_in).y * (hit_t_in); \
    surf_out = sec_eval_bsp_pbr(mat_out, (spec_in), _sec_st, _sec_uv, _sec_pos, _sec_tbn, _sec_flat_n, _sec_wp, (ro_in), (dir_in), wide_out); \
    if (!(surf_out).valid) return; \
    sec_populate_vertex(_sec_wp, _sec_flat_n, (dir_in), wide_out, 0u, (inst_in), _sec_prim, mat_out, (surf_out).foliage, surf_out, v_out); \
    SEC_APPLY_BSP_WEATHER(v_out, weather_in)
#else
PbrSurface sec_eval_model_pbr(Committed c, uint material, bool specular_path, vec2 st,
    vec2 uv[3], vec3 position[3], mat3 tbn, vec3 flat_n, vec3 ray_origin, vec3 dir, float wide,
    out vec3 world_pos, out bool is_still_scenery, out uint pbr_hdr)
{
    vec3 n = tbn[2] * (dot(tbn[2], flat_n) < 0.0 ? -1.0 : 1.0);
    vec3 bw = vec3(1.0 - c.barycentrics.x - c.barycentrics.y, c.barycentrics);
    world_pos = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
    uint inst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(c.instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
    is_still_scenery = (table.words[inst_at + SCENE_INSTANCE_FLAGS] & (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
        table.words[inst_at + SCENE_INSTANCE_SKINNED] == 0u;

    vec2 dx, dy;
    wf_cone_footprint(dir, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);

    PbrEvalContext ctx = pbr_eval_context_init();
    ctx.mat_id = material;
    ctx.is_primary = false;
    ctx.is_specular_path = specular_path;
    ctx.st = st;
    ctx.dst_dx = dx;
    ctx.dst_dy = dy;
    ctx.world_pos = world_pos;
    ctx.geo_n = n;
    ctx.flat_n = flat_n;
    ctx.tbn = tbn;
    ctx.eye = ray_origin;
    ctx.view_dir = -dir;
    ctx.cone_width = wide;
    ctx.frame_at = pass.owners.y;
    pbr_hdr = pbr_mat_header(material);
    if ((pbr_mat_flags(material) & PBR_MAT_INSTANCE_TINT) != 0u)
    {
        ctx.instance_tint = table.words[inst_at + SCENE_INSTANCE_CLUSTER];
        // a scanned clutter stone's albedo from its vertices (pt_eval_pbr.glsl's clutter domain)
        if (st.y < 0.0 && ((pbr_hdr >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK) == PBR_DOMAIN_CLUTTER)
            ctx.vertex_albedo = hit_vertex_albedo(c);
    }
    else
    {
        uint pbr_dom = (pbr_hdr >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK;
        if (pbr_dom == PBR_DOMAIN_SOSO || pbr_dom == PBR_DOMAIN_SENV_ON_MODEL)
            instance_colours(pass.owners.z, c.instance, material, ctx.inst_si, ctx.inst_cc);
    }
    return pt_eval_canonical_pbr(ctx);
}

#define SEC_BUILD_MODEL_VERTEX_OR_RETURN(c_in, ro_in, dir_in, hit_t_in, cone_in, spec_in, v_out, surf_out, mat_out, wide_out, still_out) \
    vec2 _sec_st, _sec_uv[3]; \
    vec3 _sec_pos[3], _sec_wp; \
    mat3 _sec_tbn; \
    if (!hit_surface_ex((c_in), (spec_in), mat_out, _sec_st, _sec_uv, _sec_pos, _sec_tbn)) return; \
    vec3 _sec_flat_n = cross(_sec_pos[1] - _sec_pos[0], _sec_pos[2] - _sec_pos[0]); \
    _sec_flat_n = dot(_sec_flat_n, _sec_flat_n) > 0.0 ? normalize(_sec_flat_n) : _sec_tbn[2]; \
    _sec_flat_n = dot(_sec_flat_n, _sec_tbn[2]) < 0.0 ? -_sec_flat_n : _sec_flat_n; \
    uint _sec_mesh = (c_in).sbt & (HIT_MESHES - 1u); \
    bool _sec_structure = _sec_mesh == table.words[LT2_BAKE_HEADER + 1u]; \
    if (dot(_sec_flat_n, (dir_in)) > 0.0) { \
        if (_sec_structure) return; \
        _sec_flat_n = -_sec_flat_n; \
    } \
    wide_out = (cone_in).x + (cone_in).y * (hit_t_in); \
    uint _sec_pbr_hdr; \
    surf_out = sec_eval_model_pbr((c_in), mat_out, (spec_in), _sec_st, _sec_uv, _sec_pos, _sec_tbn, _sec_flat_n, (ro_in), (dir_in), wide_out, _sec_wp, still_out, _sec_pbr_hdr); \
    if (!(surf_out).valid) return; \
    uint _sec_tri = _sec_structure ? ((c_in).primitive + ((c_in).geometry == 1 ? table.words[(_sec_mesh << 2) + 3u] : 0u)) : LT2_BAKE_NO_TRIANGLE; \
    uint _sec_fam = (_sec_pbr_hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK; \
    sec_populate_vertex(_sec_wp, _sec_flat_n, (dir_in), wide_out, uint((c_in).custom), (c_in).instance, _sec_tri, mat_out, (surf_out).foliage && (_sec_fam != PT_MAT_SCENERY_FAMILY_FLORA_BARK), surf_out, v_out)
#endif // !SEC_MODEL_HIT

// ============================================================================
// 5. Shared Wavefront Secondary PBR Shade & SHaRC Early-Out (BSP + Model)
// ============================================================================

#if SEC_NEED_WF_PBR_SHADE
#ifdef LT2_MEDIA_NO_RAYQUERY
vec4 sec_wf_media_bounce(vec3 ro, vec3 rd, float hit_t, float jitter)
{
    if (hit_t < 2.0)
        return vec4(0.0, 0.0, 0.0, 1.0);
    PtMediaDesc md;
    if (!pt_media_load(md))
        return vec4(0.0, 0.0, 0.0, 1.0);
    vec2 cov, shares;
    float T_total, t_fog_start, t_p0, t_p1;
    pt_media_segment_coverage(md, ro, rd, hit_t, false,
        cov, shares, T_total, t_fog_start, t_p0, t_p1);
    if ((1.0 - T_total) < 1.0e-4)
        return vec4(0.0, 0.0, 0.0, 1.0);
    vec3 base_scatter = md.atm_col * shares.x + md.pln_col * shares.y;
    vec3 lit_ratio = md.indoor_only ? vec3(mix(1.0, 0.32, md.lit_share)) : vec3(1.0);
    vec3 S_out = base_scatter * max(lit_ratio, vec3(0.0));
    if (any(isnan(S_out)) || any(isinf(S_out)))
        S_out = vec3(0.0);
    if (isnan(T_total) || isinf(T_total))
        T_total = 1.0;
    return vec4(max(S_out, vec3(0.0)), clamp(T_total, 0.0, 1.0));
}
#else
vec4 sec_wf_media_bounce(vec3 ro, vec3 rd, float hit_t, float jitter)
{
    return pt_media_eval_bounce(ro, rd, hit_t, jitter);
}
#endif

bool sec_wf_try_sharc_early_out(PtVertex v, bool can_sharc, bool sharc_eligible, bool delta,
    vec3 ray_origin, vec3 dir, float hit_t, float wide, vec2 cone,
    uint ray_idx, uint packed_flags, bool spec_capture,
    vec3 weight_f, f16vec3 weight_h, f16vec3 through_h, inout uint h)
{
    if (can_sharc && !sharc_eligible && !delta && !v.foliage && cone.y >= 0.09 && v.roughness >= 0.75 &&
        max(v.f0.r, max(v.f0.g, v.f0.b)) < 0.20 &&
        (own.seed.w & WF_FLAG_SHARC) != 0u && lt2_lights_at(v.p).y == 0u)
    {
        float cell_sz = sharc_cell_size(v.p, pass.camera[0].xyz);
        if (hit_t > cell_sz && wide >= cell_sz)
        {
            vec3 qp = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query_min(qp, v.face, pass.camera[0].xyz, 8u, cached_rad))
            {
                vec4 media_c = sec_wf_media_bounce(ray_origin, dir, hit_t, wf_random(h));
                cached_rad = cached_rad * media_c.a + media_c.rgb;
                wf_cached_result(ray_idx, vec3(weight_h) * vec3(through_h) * cached_rad,
                    spec_capture, packed_flags, weight_f);
                return true;
            }
        }
    }
    return false;
}

// Kulla-Conty / Turquin multiscatter GGX energy compensation + colored conductor Fresnel
// + glossy metallic / SHaRC multi-bounce continuation for Wavefront BSP & Model shading.
void sec_wf_shade_vertex_pbr(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool spec_capture, float hit_t,
    float ray_cone_y, bool hit_is_nee_emitter)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    float em_w = sec_emission_weight(delta, specular_path, ray_cone_y, hit_is_nee_emitter);
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);

    vec3 orig_f0 = v.f0;
    vec3 orig_f90 = v.f90;
    float f0_peak = max(orig_f0.r, max(orig_f0.g, orig_f0.b));
    bool glossy_surface = any(greaterThan(max(orig_f0, orig_f90), vec3(0.0)));
    bool pure_mirror = glossy_surface && all(equal(min(orig_f0, orig_f90), vec3(1.0)));
    sec_apply_kulla_conty(v, orig_f0, orig_f90, glossy_surface, pure_mirror, clamp(dot(v.n, v.v), 0.0, 1.0));

    bool is_glossy_conductor = f0_peak >= 0.20 && v.roughness < 0.45;
    if (specular_path && is_glossy_conductor)
        sharc_eligible = false;

    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    uint winner;
    bool want_glossy_b2 =
        ((specular_path && !sharc_eligible && v.roughness < 0.45 &&
          any(greaterThan(max(orig_f0, orig_f90), vec3(0.05)))) ||
         (is_glossy_conductor && (specular_path || hit_t < 12.0))) &&
        wf_luminance(vec3(pw_h) * vec3(rt_h) * max(v.f0, v.f90)) >= 0.010;
    bool playable_bounce = playable && !delta;
    int candidates = playable_bounce && lt2_sun_count() > 0 ? 2 : 4;
#ifdef WF_USE_PT_SECONDARY
    bool paired = false;
    if ((own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
    {
        pt_secondary_receiver(v.triangle, v.v);
        candidates = pt_secondary_key != 0u ? max(own.read.z, 1) : 4;
    }
    else
    {
        pt_secondary_key = 0u;
        paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
        if (paired)
            candidates = 2;
    }
#else
    bool paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
    if (paired)
        candidates = 2;
#endif
    float t_share = sec_foliage_t_share(v);
    float r_share = 1.0 - t_share;
    sec_static_lamps(v, origin, h, candidates, paired, want_glossy_b2, diffuse, specular, winner);
    if (t_share > 0.0)
        diffuse *= r_share;
#ifdef WF_USE_PT_SECONDARY
    if (pt_secondary_key != 0u && winner != LT2_BAKE_NO_LAMP)
        pt_secondary_record(winner, wf_luminance(v.diffuse * diffuse + specular));
#endif
    sec_direct_suns_and_changing(v, origin, specular_path, delta, ray_cone_y, h, diffuse, specular);

    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    vec3 sharc_albedo = sec_sharc_albedo(v.diffuse, orig_f0, v.roughness);
    f16vec3 sharc_rad_h = wf_to_f16_rad(sharc_albedo * diffuse);

    bool want_sky = lt2_sky_tag_count() > 0u &&
        (lt2_buffers[WF_BUF_COUNTS].words[12] != 0u || !playable);
    float dyn_sky_rr = 1.0;
    if (want_sky && !sharc_eligible && !specular_path && !is_glossy_conductor && playable && hit_t > 1.5)
    {
        if ((wf_next(h) & 1u) != 0u)
            want_sky = false;
        else
            dyn_sky_rr = 2.0;
    }
    bool want_multibounce = false;
    if (sharc_eligible && !(want_glossy_b2 && is_glossy_conductor) && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float mb_albedo = max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b));
        float mb_p = playable
            ? (mb_albedo >= 0.02 ? clamp(mb_albedo, 0.20, 0.85) : 0.0)
            : 1.0;
        want_multibounce = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);
    }
    if (want_sky || want_multibounce || want_glossy_b2)
    {
        float f_lobe = clamp(f0_peak, 0.0, 1.0);
        float diff_lobe = max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b));
        float chance;
        bool glossy;
        if (want_glossy_b2 && !want_sky && !want_multibounce)
        {
            chance = 1.0;
            glossy = true;
        }
        else if (want_glossy_b2)
        {
            float spec_share = f_lobe / max(f_lobe + diff_lobe, 1.0e-4);
            chance = pure_mirror ? 1.0 : clamp(max(f_lobe, spec_share), 0.45, 0.92);
            glossy = wf_random(h) < chance;
        }
        else
        {
            chance = !glossy_surface ? 0.0 : pure_mirror ? 1.0 : clamp(f_lobe, 0.15, 0.85);
            glossy = want_sky && (wf_random(h) < chance);
        }
        bool term_delta = glossy && pt_mirror(v);
        bool fol_transmit = false;
        vec3 b_origin = origin;
        vec3 hemi_face = v.face;
        vec3 b_ray, b_w = vec3(1.0);
        if (glossy)
        {
            sec_sample_glossy_bounce(v, term_delta, chance, h, b_ray, b_w);
        }
        else
        {
            sec_sample_diffuse_bounce(v, origin, t_share, h, fol_transmit, hemi_face, b_origin, b_ray);
            float diff_pdf = (want_sky || want_glossy_b2) ? max(1.0 - chance, 0.08) : 1.0;
            b_w = v.diffuse * pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray) / diff_pdf;
        }
        if (dot(hemi_face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))))
        {
            vec3 sky = want_sky ? lt2_sky_tag(b_ray) : vec3(0.0);
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(vec3(pw_h) * vec3(rt_h) * b_w * sky) >= 0.0004);
            bool need_mb_ray = want_multibounce && !glossy;
            bool need_glossy_b2_ray = want_glossy_b2 && glossy;
            bool need_closest_hit = need_mb_ray || need_glossy_b2_ray;
            if (need_sky_ray || need_closest_hit)
            {
                f16vec3 b_w_h = wf_to_f16_rad(b_w);
                f16vec3 sky_h = wf_to_f16_rad(sky);
                vec2 b_cone = vec2(v.cone.x, glossy ? v.roughness * v.roughness : wf_cone_spread(1.0 / LT2_BAKE_PI));
                rayQueryEXT bq;
                float nearest_glass = uintBitsToFloat(0x7f800000u);
                uint b_flags = need_closest_hit ? 0u : gl_RayFlagsTerminateOnFirstHitEXT;
                LT2_RAY_WALK(bq, rayQueryInitializeEXT(bq, scene, b_flags, wf_ray_mask, b_origin, 0.0, b_ray, LT2_BAKE_REACH))
                {
                    uint glass;
                    if (lt2_ray_vis_blocks_candidate(bq, glass))
                        rayQueryConfirmIntersectionEXT(bq);
                    else if (glass != 0u)
                        nearest_glass = min(nearest_glass, rayQueryGetIntersectionTEXT(bq, false));
                }
                vec3 b2_contrib = vec3(0.0);
                float b2_glass_t = -1.0;
                float b2_cap_limit = 0.0;
                bool b2_add_sharc = false;
                if (rayQueryGetIntersectionTypeEXT(bq, true) == gl_RayQueryCommittedIntersectionNoneEXT)
                {
                    if (need_sky_ray || (need_glossy_b2_ray && want_sky) || (need_mb_ray && lt2_sky_tag_count() > 0u))
                    {
                        vec3 miss_sky = want_sky ? vec3(sky_h) : lt2_sky_tag(b_ray);
                        if (need_glossy_b2_ray && want_sky)
                            miss_sky = wf_sample_captured_sky(b_ray, term_delta, b_cone.y, miss_sky);
                        else if (want_sky)
                            miss_sky = wf_diffuse_sky(b_ray, miss_sky);
                        b2_contrib = vec3(b_w_h) * miss_sky * dyn_sky_rr;
                        b2_glass_t = LT2_BAKE_REACH;
                        if (need_glossy_b2_ray)
                            b2_cap_limit = playable ? (v.roughness < 0.15 ? 12.0 : 8.0) : 24.0;
                        b2_add_sharc = !glossy;
                    }
                }
                else if (need_mb_ray || need_glossy_b2_ray)
                {
                    float bt = rayQueryGetIntersectionTEXT(bq, true);
                    uint bmesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(bq, true)));
                    uint binst = uint(rayQueryGetIntersectionInstanceIdEXT(bq, true));
                    uint bgeom = uint(rayQueryGetIntersectionGeometryIndexEXT(bq, true));
                    uint bprim_raw = uint(rayQueryGetIntersectionPrimitiveIndexEXT(bq, true));
                    mat4x3 b_to_world = rayQueryGetIntersectionObjectToWorldEXT(bq, true);

                    bool b_is_bsp = bmesh == table.words[LT2_BAKE_HEADER + 1u];
                    bool b_is_still = false;
                    bool b_is_skinned = false;
                    if (!b_is_bsp)
                    {
                        uint binst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
                            min(binst, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
                        b_is_skinned = table.words[binst_at + SCENE_INSTANCE_SKINNED] != 0u;
                        b_is_still = (table.words[binst_at + SCENE_INSTANCE_FLAGS] & (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
                            !b_is_skinned;
                    }
                    if (b_is_bsp || b_is_still || need_glossy_b2_ray)
                    {
                        uint rec = bmesh << 2, attrs = table.words[rec + 1u];
                        if (attrs != 0u)
                        {
                            uint bprim = bprim_raw + (bgeom == 1u ? table.words[rec + 3u] : 0u);
                            uint bmat_word = table.words[table.words[rec + 2u] + (bprim >> 1)];
                            uint bmat = (bmat_word >> ((bprim & 1u) << 4)) & 0xFFFFu;
                            vec3 bface = -b_ray;
                            bool b_backface = false;
                            if (!b_is_skinned)
                            {
                                uint btris = (attrs - table.words[rec]) / 3u;
                                uint bmats = table.words[rec + 2u];
                                uint bface_at = bmats + (btris + 1u) / 2u + ((bmats - attrs) >> 1u);
                                bface = lt2_unfold(unpackSnorm2x16(table.words[bface_at + bprim]));
                                if (b_is_bsp)
                                    b_backface = dot(bface, b_ray) > 0.0;
                                else
                                {
                                    bface = mat3(b_to_world) * bface;
                                    float bf2 = dot(bface, bface);
                                    bface = bf2 > 0.0 ? bface * inversesqrt(bf2) : -b_ray;
                                    if (dot(bface, b_ray) > 0.0)
                                        bface = -bface;
                                }
                            }
                            if (!b_backface)
                            {
                                vec3 bp = b_origin + b_ray * bt;
                                vec3 brad = vec3(0.0);
                                bool have_sharc = false;
                                if ((own.seed.w & WF_FLAG_SHARC) != 0u)
                                {
                                    vec3 bquery = sharc_jitter_pos(bp, bface, pass.camera[0].xyz, wf_random_pair(h));
                                    have_sharc = sharc_query(bquery, bface, pass.camera[0].xyz, brad) ||
                                        sharc_query_lod(bp, bface, pass.camera[0].xyz, 1, brad);
                                }
                                if (need_glossy_b2_ray)
                                {
                                    vec3 b_emit = vec3(0.0);
                                    if (v.roughness < 0.08 && bmat < PBR_MATERIALS_MAX)
                                    {
                                        uint bf = pbr_mat_flags(bmat);
                                        if ((bf & PBR_MAT_VALID) != 0u)
                                        {
                                            if ((bf & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u)
                                                b_emit = max(pbr_mat_load_cold(bmat).emit_rad, vec3(0.0));
                                        }
                                        else
                                        {
                                            uint eat = HIT_EVALS + bmat * 32u;
                                            b_emit = max(uintBitsToFloat(uvec3(
                                                table.words[eat + 28u], table.words[eat + 29u], table.words[eat + 30u])), vec3(0.0));
                                        }
                                        b_emit *= (1.0 - smoothstep(0.0, 0.08, v.roughness));
                                    }
                                    float sharc_cap = v.roughness < 0.15 ? 8.0 : 6.0;
                                    vec3 b2_rad = b_emit + (have_sharc ? min(brad, vec3(sharc_cap)) :
                                        (want_sky ? lt2_sky_tag(bface) * 0.12 : vec3(0.0)));
                                    if (any(greaterThan(b2_rad, vec3(0.0))))
                                    {
                                        b2_contrib = min(vec3(b_w_h), vec3(1.6)) * b2_rad;
                                        b2_glass_t = bt;
                                        b2_cap_limit = playable ? (v.roughness < 0.15 ? 12.0 : 6.0) : 24.0;
                                    }
                                }
                                else if (need_mb_ray && have_sharc)
                                {
                                    float mb_p_hit = playable
                                        ? clamp(max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b)), 0.20, 0.85)
                                        : 1.0;
                                    vec3 mb_w = min((sharc_albedo / mb_p_hit) * pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray), vec3(0.92));
                                    b2_contrib = mb_w * min(brad, vec3(8.0));
                                    b2_glass_t = bt;
                                    b2_add_sharc = true;
                                }
                            }
                        }
                    }
                }
                if (any(greaterThan(b2_contrib, vec3(0.0))))
                {
                    if (b2_glass_t > 0.0 && nearest_glass <= b2_glass_t && wf_has_glass())
                    {
                        vec2 g_cone = (glossy && (term_delta || b_cone.y < 0.09)) ? b_cone : vec2(0.0);
                        b2_contrib *= lt2_ray_vis_transmission_cone(b_origin, b_ray, b2_glass_t, g_cone);
                    }
                    if (b2_cap_limit > 0.0)
                    {
                        float cl = wf_luminance(b2_contrib);
                        if (cl > b2_cap_limit)
                            b2_contrib *= b2_cap_limit / cl;
                    }
                    rad_h = wf_to_f16_rad(vec3(rad_h) + b2_contrib);
                    if (b2_add_sharc)
                        sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + b2_contrib);
                }
            }
        }
    }
    vec3 rad = vec3(rad_h);
    vec3 sharc_rad = vec3(sharc_rad_h);
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        sec_sharc_accumulate_clamped(v.p, v.face, pass.camera[0].xyz, sharc_rad);
        if (hit_t >= 0.06 && !specular_path && !is_glossy_conductor)
        {
            vec3 query_p = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query(query_p, v.face, pass.camera[0].xyz, cached_rad))
            {
                rad = cached_rad;
                sharc_rad = cached_rad;
            }
        }
    }
    {
        vec4 media_b = sec_wf_media_bounce(v.p + v.v * hit_t, -v.v, hit_t, wf_random(h));
        rad = rad * media_b.a + media_b.rgb;
        sharc_rad = sharc_rad * media_b.a + media_b.rgb;
    }
    sec_store_terminal_result(v, ray_idx, packed_flags, hit_t, specular_path, spec_capture, playable,
        glossy_surface, want_glossy_b2, want_multibounce || want_glossy_b2,
        out_pw, out_rt, rad, sharc_rad);
}
#endif // SEC_NEED_WF_PBR_SHADE

#endif // LT2_PT_SECONDARY_SHADE_GLSL
