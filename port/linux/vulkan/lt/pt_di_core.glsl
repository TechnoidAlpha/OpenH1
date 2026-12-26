// Single-source Wavefront Direct Illumination (Stage 1B) & Bounce (Stage 2A) core shared by:
//   - lt2_pt_wf_di_shade_unified.comp   (PT_DI_NEED_STAGE1B + PT_DI_NEED_BOUNCE; Ada Stage 1B+2A)
//   - lt2_pt_wf_di_fused_decoupled.comp (PT_DI_NEED_STAGE1B; RDNA 3.5 Wave32, pairs with pt_di_stage1a.glsl)
//   - lt2_pt_wf_bounce_raygen.comp      (PT_DI_NEED_BOUNCE; dedicated Stage 2A overlapped with di_vis)
//
// Stage 1A (initial candidate sampling + temporal pairwise MIS) lives in pt_di_stage1a.glsl so
// Ada Stage 1B (lt2_pt_wf_di_shade_unified_decoupled.comp) VGPR allocation stays 100% isolated.
// Zero rayQueryEXT instructions anywhere in this file: all shadow visibility rays are
// compacted into WF_BUF_HITS / WF_BUF_RESULTS / WF_BUF_MODEL_META for lt2_pt_wf_di_vis.comp.

bool di_want_spatial(uint M, float roughness)
{
    // Always keep spatial reuse active (never shut off at M >= 8) so newly discovered
    // visible lamps propagate across surfaces and single-pixel DI variance stays low.
    return true;
}

#ifndef PT_DI_IS_RR
#define PT_DI_IS_RR ((own.seed.w & WF_FLAG_RR) != 0u)
#endif
#ifndef PT_DI_PRIM_RAD_ALWAYS
#define PT_DI_PRIM_RAD_ALWAYS false
#endif

#ifndef PT_DI_CAMERA_STILL_DEFINED
#define PT_DI_CAMERA_STILL_DEFINED
bool di_camera_still()
{
    // Under DLSS-RR (Halton-jittered camera), never freeze ReSTIR DI reservoirs across
    // frames (di_try_static_fast_skip / fresh_skip) or bypass sub-pixel reprojection:
    // temporally frozen 1-spp noise tricks DLSS 4.5's Transformer into treating salt-and-pepper
    // Monte Carlo noise as real high-frequency surface texture.
    if (PT_DI_IS_RR)
        return false;
    return all(equal(pass.camera[0].xyz, pass.previous[0].xyz)) &&
        all(equal(pass.camera[1].xyz, pass.previous[1].xyz)) &&
        all(equal(pass.camera[2].xyz, pass.previous[2].xyz)) &&
        all(equal(pass.camera[3].xyz, pass.previous[3].xyz));
}
#endif

#ifdef PT_DI_NEED_STAGE1B

void di_write_metadata_row(bool default_light, bool in_stripe, uvec2 swz_gid, bool spec_prim_rad)
{
    if (PT_DI_PRIM_RAD_ALWAYS)
        return;
    if (!(spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u) || default_light)
    {
        if (default_light
            ? (gl_GlobalInvocationID.x == 0u && gl_GlobalInvocationID.y == 0u)
            : (in_stripe && all(equal(swz_gid, uvec2(0u))) && int(own.wf.x) == pass.rectangle.y))
        {
            int row = pass.size.y;
            vec4 meta0 = vec4(pass.corners);
            vec4 meta1 = vec4(pass.rectangle);
            vec4 meta2 = vec4(pass.size.x, own.read.x, own.read.y, 0);
            vec4 meta3 = vec4(own.full_corners);
            vec4 meta8 = vec4(1.0, 1.0, 0.0, 0.0);
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], ivec2(0, row), meta0);
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], ivec2(1, row), meta1);
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], ivec2(2, row), meta2);
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], ivec2(3, row), meta3);
            imageStore(lt2_float_out[LT2_IMAGE_META], ivec2(0, 0), meta0);
            imageStore(lt2_float_out[LT2_IMAGE_META], ivec2(1, 0), meta1);
            imageStore(lt2_float_out[LT2_IMAGE_META], ivec2(2, 0), meta2);
            imageStore(lt2_float_out[LT2_IMAGE_META], ivec2(3, 0), meta3);
            for (int k = 0; k < 4; k++)
            {
                imageStore(lt2_float_out[LT2_IMAGE_FINAL], ivec2(4 + k, row), pass.camera[k]);
                imageStore(lt2_float_out[LT2_IMAGE_META], ivec2(4 + k, 0), pass.camera[k]);
            }
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], ivec2(8, row), meta8);
            imageStore(lt2_float_out[LT2_IMAGE_META], ivec2(8, 0), meta8);
        }
    }
}

void di_write_sky_outputs(ivec2 pixel, ivec2 di_px, bool spec_prim_rad)
{
    if (PT_DI_PRIM_RAD_ALWAYS || (spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u))
    {
        // WF_IMG_DI_RES_CURR is never read for sky pixels (next frame's di_fetch_prev_surf
        // rejects prev_surf.z == 0u before fetching WF_IMG_DI_RES_PREV).
        // WF_IMG_PRIM_RAD is also never read for sky pixels EXCEPT in checker_di mode where
        // lt2_pt_resolve.comp's isolated off-checker fallback may read the active partner's slot.
        if ((own.seed.w & WF_FLAG_CHECKER_DI) != 0u)
            imageStore(lt2_uint_out[WF_IMG_PRIM_RAD], di_px, uvec4(0u));
    }
    else
    {
        ivec2 offset = ivec2(pass.size.x, 0);
        imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel, vec4(0.0));
        imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel + offset,
            vec4(0.0, 0.0, 0.0, (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 0.0 : 1.0));
    }
}

// Geometric + plane compatibility test for a spatial neighbor BEFORE fetching its reservoir.
// Short-circuits identical face/bump packed words to skip up to 4 redundant lt2_unfold() calls
// per spatial tap while remaining bit-exact with wf_di_surf_match().
bool di_spatial_surf_ok(PtVertex v, uvec4 surf0, ivec2 q, uvec4 sn, out vec3 view_n)
{
    view_n = vec3(0.0);
    if (sn.z == 0u || surf0.w != sn.w || (surf0.y & 0x7Fu) != (sn.y & 0x7Fu))
        return false;
    float other_depth = uintBitsToFloat(sn.z);
    if (!(other_depth > 0.0) || isinf(other_depth) || isnan(other_depth))
        return false;
    float depth0 = uintBitsToFloat(surf0.z);
    float depth_tol = (surf0.w == 0u)
        ? (0.05 * max(depth0, 0.001))
        : max(0.05 * depth0, 0.04);
    if (abs(other_depth - depth0) > depth_tol)
        return false;
    if (v.roughness < 0.35 && abs(wf_surf_roughness(sn) - v.roughness) > 0.10)
        return false;
    if (surf0.x != sn.x)
    {
        vec3 n0 = lt2_unfold(unpackSnorm2x16(surf0.x));
        vec3 n1 = lt2_unfold(unpackSnorm2x16(sn.x));
        if (!(dot(n0, n1) > 0.9))
            return false;
    }
    if ((surf0.y >> 16u) != (sn.y >> 16u))
    {
        vec3 nb1 = lt2_unfold(unpackSnorm4x8(sn.y >> 16u).xy);
        vec3 nb0 = lt2_unfold(unpackSnorm4x8(surf0.y >> 16u).xy);
        if (dot(nb0, nb1) < (v.roughness < 0.12 ? 0.55 : 0.35))
            return false;
        if (v.roughness < 0.35 && dot(v.n, nb1) < mix(0.90, 0.65, v.roughness / 0.35))
            return false;
    }
    vec3 ray_q = lt2_pixel_ray(q, sn.w);
    vec3 pq = pass.camera[0].xyz + ray_q * other_depth;
    view_n = -ray_q;
    return abs(dot(pq - v.p, v.face)) <= max(0.025, 0.006 * depth0);
}

// Unbiased 1-to-2-tap Bitterli 2022 Defensive Pairwise MIS step against geometrically matched neighbors.
// Reconstructs neighbor position & roughness on demand from (view_n, sn.yz) to save 10 VGPRs across
// spatial gather + MIS on both Ada split Stage 1B and RDNA fused Stage 1A+1B.
void di_spatial_mis_2tap(PtVertex v, uint count,
    uint M0, bool valid0, uint cls0, uint idx0, uint u0_pack, float W0, float target0,
    int n_count, vec3 view_n[2], uvec3 sn[2], uvec2 rn[2], inout uint h,
    inout uint M_out, inout uint chosen_cls, inout uint chosen_idx, inout uint chosen_u_pack,
    inout float chosen_target, inout int chosen_src, inout float W_final)
{
    uint M_n0 = n_count > 0 ? min(wf_di_rg32_M(rn[0]), 16u) : 0u;
    uint M_n1 = n_count > 1 ? min(wf_di_rg32_M(rn[1]), 16u) : 0u;
    uint M_nbr_sum = M_n0 + M_n1;
    if (M_nbr_sum == 0u)
        return;

    uint M_add_sum = min(M_n0, 4u) + min(M_n1, 4u);
    M_out = min(M0 + M_add_sum, 16u);
    float fM0 = float(M0);
    float fMnbr = float(M_nbr_sum);
    float fMtot = fM0 + fMnbr;
    float w_sum = 0.0;
    float m0_sum = fM0 / fMtot;
    float chosen_bound = 0.0;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool hot_ok = wf_hot_lamps_ready();
    DiBrdfCtx v_ctx = di_brdf_ctx_init(v);
    bool do_self_eval = valid0 && M0 > 0u && W0 > 0.0;

    // On RADV (LT_RQ_PROCEED_FIRST), a single [[dont_unroll]] 2-phase loop merges all 4 spatial
    // MIS evaluations into ONE lexical di_eval_static_target_ctx() call site (-24 KB code, -4
    // spilled SGPRs, -0.17 ms on Strix Halo). On NVIDIA Ada, the classic per-neighbor loop avoids
    // compiler local/shared spill (+1 KB) and stays slightly faster.
#ifdef LT_RQ_PROCEED_FIRST
    [[dont_unroll]]
    for (int step = 0; step < n_count * 2; ++step)
    {
        int i = step >> 1;
        bool is_nbr_eval = (step & 1) != 0;
        uint Mi = (i == 0) ? M_n0 : M_n1;
        if (Mi == 0u)
            continue;
        float fMi = float(Mi);
        uvec2 rni = (i == 0) ? rn[0] : rn[1];

        bool run_eval = false;
        PtVertex ve = v;
        DiBrdfCtx ect = v_ctx;
        uint eval_idx = idx0;
        uint eval_u_pack = u0_pack;
        float Wn = 0.0;
        uint cls_n = WF_DI_CLASS_NONE;
        uint idx_n = 0u;
        uint rn_u16 = 0u;

        if (!is_nbr_eval)
        {
            if (!do_self_eval)
                continue;
            if (cls0 == WF_DI_CLASS_STATIC)
            {
                vec3 vni = (i == 0) ? view_n[0] : view_n[1];
                uvec3 sni = (i == 0) ? sn[0] : sn[1];
                vec3 face_n = lt2_unfold(unpackSnorm2x16(sni.x));
                float fv_n = dot(face_n, vni);
                if (fv_n < 0.0)
                    face_n = ((sni.y & 0x8000u) != 0u) ? -face_n : normalize(face_n + vni * (0.02 - fv_n));
                vec3 n_n = wf_unpack_bump16(sni.y >> 16u);
                float nv_n = dot(n_n, vni);
                if (nv_n <= 0.0)
                    n_n = normalize(n_n + vni * (0.02 - nv_n));
                if (dot(n_n, face_n) <= 0.0)
                    n_n = face_n;
                ve.p = pass.camera[0].xyz - vni * uintBitsToFloat(sni.z);
                ve.v = vni;
                ve.face = face_n;
                ve.n = n_n;
                ve.roughness = float((sni.y >> 7u) & 0xFFu) * (1.0 / 255.0);
                ect = di_brdf_ctx_init(ve);
                run_eval = true;
            }
        }
        else
        {
            Wn = wf_di_rg32_W(rni);
            cls_n = wf_di_rg32_cls(rni);
            idx_n = wf_di_rg32_idx(rni);
            if (!(cls_n == WF_DI_CLASS_STATIC && Wn > 0.0))
                continue;
            rn_u16 = wf_di_rg32_u16(rni);
            eval_idx = idx_n;
            eval_u_pack = rn_u16;
            run_eval = true;
        }

        float ev_t = 0.0, ev_b = 0.0;
        bool ev_ok = run_eval && di_eval_static_target_ctx(ve, ect, eval_idx, count,
            unpackUnorm2x16(eval_u_pack), hot_ok, ev_t, ev_b);

        if (!is_nbr_eval)
        {
            float p_i_of_0 = ev_ok ? ev_t : 0.0;
            float denom0 = fM0 * target0 + fMnbr * p_i_of_0;
            m0_sum += (fMi / fMtot) * (denom0 > 0.0 ? (fM0 * target0 / denom0) : 1.0);
        }
        else if (ev_ok)
        {
            float ncap = playable
                ? min(4.0 * ev_b, 16.0)
                : min(24.0 * ev_b, 48.0);
            float Wn_clamped = min(Wn, ncap / max(ev_t, 1.0e-6));
            float p_i_self = wf_di_rg32_target(rni);
            float denom_i = fM0 * ev_t + fMnbr * p_i_self;
            float m_i = denom_i > 0.0 ? ((fMi / fMtot) * (fMnbr * p_i_self / denom_i)) : 0.0;
            float w_i = m_i * ev_t * Wn_clamped;
            if (w_i > 0.0 && !isinf(w_i) && !isnan(w_i))
            {
                w_sum += w_i;
                if (wf_random(h) * w_sum < w_i)
                {
                    chosen_cls = cls_n;
                    chosen_idx = idx_n;
                    chosen_u_pack = rn_u16;
                    chosen_target = ev_t;
                    chosen_bound = ev_b;
                    chosen_src = i + 1;
                }
            }
        }
    }
#else
    for (int i = 0; i < n_count; ++i)
    {
        uint Mi = (i == 0) ? M_n0 : M_n1;
        if (Mi == 0u)
            continue;
        float fMi = float(Mi);
        uvec2 rni = (i == 0) ? rn[0] : rn[1];
        if (do_self_eval)
        {
            PtVertex vq = v;
            vec3 vni = (i == 0) ? view_n[0] : view_n[1];
            uvec3 sni = (i == 0) ? sn[0] : sn[1];
            vec3 face_n = lt2_unfold(unpackSnorm2x16(sni.x));
            float fv_n = dot(face_n, vni);
            if (fv_n < 0.0)
                face_n = ((sni.y & 0x8000u) != 0u) ? -face_n : normalize(face_n + vni * (0.02 - fv_n));
            vec3 n_n = wf_unpack_bump16(sni.y >> 16u);
            float nv_n = dot(n_n, vni);
            if (nv_n <= 0.0)
                n_n = normalize(n_n + vni * (0.02 - nv_n));
            if (dot(n_n, face_n) <= 0.0)
                n_n = face_n;
            vq.p = pass.camera[0].xyz - vni * uintBitsToFloat(sni.z);
            vq.v = vni;
            vq.face = face_n;
            vq.n = n_n;
            vq.roughness = float((sni.y >> 7u) & 0xFFu) * (1.0 / 255.0);

            float p_i_of_0 = 0.0;
            float unused_b0;
            if (cls0 == WF_DI_CLASS_STATIC)
                di_eval_static_target_ctx(vq, di_brdf_ctx_init(vq), idx0, count, unpackUnorm2x16(u0_pack), hot_ok, p_i_of_0, unused_b0);
            float denom0 = fM0 * target0 + fMnbr * p_i_of_0;
            m0_sum += (fMi / fMtot) * (denom0 > 0.0 ? (fM0 * target0 / denom0) : 1.0);
        }

        float Wn = wf_di_rg32_W(rni);
        uint cls_n = wf_di_rg32_cls(rni);
        uint idx_n = wf_di_rg32_idx(rni);
        if (cls_n == WF_DI_CLASS_STATIC && Wn > 0.0)
        {
            uint rn_u16 = wf_di_rg32_u16(rni);
            float t_0_of_i, b_0_of_i;
            if (di_eval_static_target_ctx(v, v_ctx, idx_n, count, unpackUnorm2x16(rn_u16), hot_ok, t_0_of_i, b_0_of_i))
            {
                float ncap = playable
                    ? min(4.0 * b_0_of_i, 16.0)
                    : min(24.0 * b_0_of_i, 48.0);
                float Wn_clamped = min(Wn, ncap / max(t_0_of_i, 1.0e-6));
                float p_i_self = wf_di_rg32_target(rni);
                float denom_i = fM0 * t_0_of_i + fMnbr * p_i_self;
                float m_i = denom_i > 0.0 ? ((fMi / fMtot) * (fMnbr * p_i_self / denom_i)) : 0.0;
                float w_i = m_i * t_0_of_i * Wn_clamped;
                if (w_i > 0.0 && !isinf(w_i) && !isnan(w_i))
                {
                    w_sum += w_i;
                    if (wf_random(h) * w_sum < w_i)
                    {
                        chosen_cls = cls_n;
                        chosen_idx = idx_n;
                        chosen_u_pack = rn_u16;
                        chosen_target = t_0_of_i;
                        chosen_bound = b_0_of_i;
                        chosen_src = i + 1;
                    }
                }
            }
        }
    }
#endif

    if (valid0 && M0 > 0u && W0 > 0.0 && m0_sum > 0.0)
    {
        float w0 = m0_sum * target0 * W0;
        if (w0 > 0.0 && !isinf(w0) && !isnan(w0))
        {
            w_sum += w0;
            if (wf_random(h) * w_sum < w0)
            {
                chosen_cls = cls0;
                chosen_idx = idx0;
                chosen_u_pack = u0_pack;
                chosen_target = target0;
                chosen_src = 0;
            }
        }
    }

    W_final = (chosen_src >= 0 && chosen_target > 0.0 && w_sum > 0.0 && !isinf(w_sum) && !isnan(w_sum))
        ? (w_sum / chosen_target) : 0.0;
    if (W_final > 0.0 && playable)
    {
        float scap = chosen_src > 0 ? min(4.0 * chosen_bound, 16.0) : 16.0;
        W_final = min(W_final, scap / max(chosen_target, 1.0e-6));
    }
}

// Sanitize and smoothly soft-cap a changing dynamic light's diffuse/specular contribution
// before adding into accumulated radiance (or packing to RGB9E5) so overlapping close combat
// blasts never inject NaN/Inf, blow out RGB9E5 shared-exponent precision, or crush sunlight/GI.
void di_soft_cap_chg(inout vec3 cd, inout vec3 cs)
{
    if (any(isnan(cd)) || any(isinf(cd))) cd = vec3(0.0);
    if (any(isnan(cs)) || any(isinf(cs))) cs = vec3(0.0);
    cd = max(cd, vec3(0.0));
    cs = max(cs, vec3(0.0));
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        float d_lum = wf_luminance(cd);
        if (d_lum > 10.0)
        {
            float ex = d_lum - 10.0;
            cd *= (10.0 + ex / (1.0 + ex * (1.0 / 6.0))) / d_lum;
        }
        float s_lum = wf_luminance(cs);
        if (s_lum > 2.5)
        {
            float ex = s_lum - 2.5;
            cs *= (2.5 + ex / (1.0 + ex * (1.0 / 1.5))) / s_lum;
        }
    }
}

// Select changing-light candidates (1P top-3, world 1-ray O(1) Vose-RIS + bounded-variance
// STBN RR relative to static DI, and deterministic flashlight) without tracing any rays.
// Packs the winning world RIS shadow ray into 5 uints (ris_pack + ris_fp_self) instead of
// holding a full WfUnifiedEval + vec3 diffuse + vec3 specular (~24 VGPRs -> 5 VGPRs).
bool wf_changing_select(PtVertex v, vec3 origin, ivec2 pixel, uvec3 cell_ex, uint flashlight,
    float static_di_est, uint di_hist_M, out uvec4 eval_rows, out uint eval_n, out uint ris_slot,
    out uint fl_slot, out uvec4 ris_pack, out bool ris_fp_self,
    inout vec3 diffuse, inout vec3 specular, out bool has_instant_chg)
{
    uvec2 cell = cell_ex.xy;
    eval_rows = uvec4(0xffffffffu);
    eval_n = 0u;
    ris_slot = 4u;
    fl_slot = 4u;
    ris_pack = uvec4(0u);
    ris_fp_self = false;
    has_instant_chg = false;
    if (cell.y == 0u)
        return false;
    bool transient = false;

    if (lt2_first_person(v.owner))
    {
        uint direct_n = min(cell.y, 3u);
        for (uint i = 0u; i < direct_n; ++i)
        {
            uint row = lt2_light_row(cell.x + i);
            if (row != flashlight)
            {
                if (eval_n == 0u) eval_rows.x = row;
                else if (eval_n == 1u) eval_rows.y = row;
                else eval_rows.z = row;
                eval_n++;
            }
        }
    }
    else
    {
        bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
        bool use_vose = playable && (cell.y > 6u || ((cell_ex.z & 0x80000000u) != 0u && cell.y > 4u));
        uint loop_count = use_vose ? (v.roughness >= 0.35 ? 2u : 3u) : cell.y;
        float inv_vose_n = 1.0 / float(loop_count);
        float u_pick = wf_blue_scalar(pixel, 2u);
        float u_alias0 = use_vose ? wf_blue_scalar(pixel, 3u) : 0.0;
        uint h_chg = use_vose ? pcg4d(uvec4(uvec2(pixel), own.seed.x, 0x43484752u)).x : 0u;
        uint ris_row = 0xffffffffu;
        float ris_target = 0.0;
        float ris_total = 0.0;
        vec3 ris_q = vec3(0.0);
        float ris_reach_in = 0.0;
        uint ris_flags = 0u;
        vec3 ris_d = vec3(0.0);
        vec3 ris_s = vec3(0.0);
        for (uint i = 0u; i < loop_count; ++i)
        {
            uint row;
            float inv_pdf = 1.0;
            if (use_vose)
            {
                uint r_hi = uint(fract(u_alias0 + float(i) * inv_vose_n) * 65536.0) & 0xFFFFu;
                uint r_lo = wf_next(h_chg) & 0xFFFFu;
                float prob = 0.0;
                row = lt2_sample_changing_fast(cell_ex, (r_hi << 16u) | r_lo, prob);
                if (row == 0xffffffffu || !(prob > 0.0))
                    continue;
                inv_pdf = inv_vose_n / prob;
            }
            else
            {
                row = lt2_light_row(cell.x + i);
            }
            WfUnifiedEval light;
            vec3 d, s;
            if (!wf_unified_eval_changing(v, row, flashlight, wf_sample_pair(pixel, row + 256u), light, d, s))
                continue;
            if (v.foliage)
            {
                d *= (1.0 - clamp(v.foliage_trans, 0.0, 0.50));
                light.target = wf_luminance(d + s);
                if (!(light.target > 0.0))
                    continue;
            }
            transient = transient || (light.flags & WF_UEV_FLAG_TRANSIENT) != 0u;
            float w = light.target * inv_pdf;
            if (use_vose)
            {
                float chg_bound = max(wf_luminance(d + s), 0.1);
                w = min(w, 24.0 * chg_bound);
            }
            if (w > 0.0 && !isinf(w) && !isnan(w) && wf_di_offer_stbn(w, u_pick, ris_total))
            {
                ris_row = row;
                ris_target = light.target;
                ris_q = light.y_or_dir;
                ris_reach_in = light.reach;
                ris_flags = light.flags;
                ris_d = d;
                ris_s = s;
            }
        }
        if (ris_target > 0.0 && ris_total > 0.0 && ris_row != 0xffffffffu)
        {
            if (playable)
            {
                float rr_scale = (v.owner == 0u && di_hist_M >= 8u && !transient) ? 0.35 : 0.20;
                float rr_ref = max(rr_scale * static_di_est, (v.owner == 0u && !transient) ? 0.025 : 0.015);
                if (ris_total < rr_ref)
                {
                    float p_floor = (v.owner == 0u && !transient) ? 0.08 : 0.25;
                    float p_keep = clamp(ris_total / rr_ref, p_floor, 1.0);
                    if (wf_blue_scalar(pixel, 5u) < p_keep)
                        ris_total /= p_keep;
                    else
                        ris_row = 0xffffffffu;
                }
            }
            if (ris_row != 0xffffffffu)
            {
                // Divide by ris_target before multiplying by ris_total so tiny ris_target
                // never overflows ris_total / ris_target to +Inf and creates 0 * Inf = NaN.
                vec3 cd = (ris_d / ris_target) * ris_total;
                vec3 cs = (ris_s / ris_target) * ris_total;
                di_soft_cap_chg(cd, cs);
                vec3 to = ris_q - origin;
                float d = length(to);
                if (d > 0.0)
                {
                    float reach = ris_reach_in < 0.0 ? d : (d - ris_reach_in);
                    if (!(reach > 0.0))
                    {
                        diffuse += cd;
                        specular += cs;
                        has_instant_chg = true;
                    }
                    else
                    {
                        ris_pack = uvec4(
                            packSnorm2x16(wf_oct_encode(to / d)),
                            floatBitsToUint(reach),
                            wf_pack_rgb9e5(cd),
                            wf_pack_rgb9e5(cs));
                        ris_fp_self = (ris_flags & WF_UEV_FLAG_FP_SELF) != 0u;
                        ris_slot = 0u;
                        eval_rows.x = ris_row;
                        eval_n = 1u;
                    }
                }
            }
        }
    }
    if (flashlight != 0xffffffffu)
    {
        fl_slot = eval_n;
        if (eval_n == 0u) eval_rows.x = flashlight;
        else if (eval_n == 1u) eval_rows.y = flashlight;
        else if (eval_n == 2u) eval_rows.z = flashlight;
        else eval_rows.w = flashlight;
        eval_n++;
    }
    return transient;
}

#ifndef WF_DI_RETRACE
#define WF_DI_RETRACE 0
#endif

// Cloud-to-world coupling: soft drifting volumetric cloud shadows projected onto outdoor
// direct sunlight using the pre-baked 64^3 Nubis cloud noise atlas (2 hardware fetches, ~0.02 ms).
float di_cloud_sun_transmittance(vec3 world_pos_wu, vec3 sun_dir)
{
    uint flags = lt2_buffers[LT2_BUFFER_SKY_ATMO].words[0];
    if ((flags & 3u) != 3u || (flags & 8u) != 0u || sun_dir.z < 0.08)
        return 1.0;
    float night_factor = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[3]);
    if (night_factor > 0.72)
        return 1.0;
    float cov = clamp(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[24]), 0.0, 0.90);
    if (cov <= 0.05)
        return 1.0;
    float time_sec = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[2]);
    float wind_speed = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[31]);
    uint arch = (flags >> 8u) & 15u;

    float h_proj = 180.0;
    vec2 proj_wu = world_pos_wu.xy + sun_dir.xy * (h_proj / max(sun_dir.z, 0.18));
    vec2 xy_km = proj_wu * 0.028 + vec2(0.84, 0.54) * (time_sec * wind_speed * 5.5);
    vec2 flow = vec2(xy_km.x * 0.84 + xy_km.y * 0.54, -xy_km.x * 0.54 + xy_km.y * 0.84);
    vec2 stretch = (arch == 2u) ? vec2(0.45, 1.35) : ((arch == 1u) ? vec2(0.58, 1.22) : vec2(0.85, 1.0));
    vec2 axy = flow * stretch;

    vec2 uv0 = (vec2(1.0, 1.0) + (fract(axy * 0.045 + vec2(0.27, 0.61)) * 62.0 + 1.0) * (1.0 / 64.0)) * 0.125;
    vec2 uv1 = (vec2(3.0, 3.0) + (fract(axy * 0.092 + vec2(0.53, 0.17)) * 62.0 + 1.0) * (1.0 / 64.0)) * 0.125;
    float w_macro = textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_CLOUD_NOISE], lt2_linear), uv0, 0.0).g;
    float w_shape = textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_CLOUD_NOISE], lt2_linear), uv1, 0.0).r;

    float local_cov = clamp(cov + (w_macro - 0.52) * 1.45, 0.0, 1.0);
    float cloud_d = clamp((w_shape - (1.0 - local_cov) * 0.86) / max(1.0 - (1.0 - local_cov) * 0.86, 0.12), 0.0, 1.0);
    float day_w = 1.0 - smoothstep(0.30, 0.72, night_factor);
    return mix(1.0, mix(1.0, 0.62, cloud_d * cloud_d), day_w * 0.92);
}

// Evaluate sun s at primary vertex v. Returns true iff the sun contributes non-zero
// rgb9e5 radiance with positive reach, outputting packed direction, diffuse/specular,
// reach, and front-facing flag.
bool di_eval_sun_ray(PtVertex v, ivec2 pixel, uint s,
    out uint dir_pk, out float vtmax, out uint sd_pk, out uint ss_pk, out bool front_sun)
{
    Lt2Light sun = lt2_sun(int(s));
    vec3 sun_axis = normalize(sun.axis.xyz);
    vec3 l_raw = lt2_sun_direction_from(int(s), sun, wf_sample_pair(pixel, 3u + s));
    float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
    float disk_w = smoothstep(0.02, 0.22, grazing_sun);
    vec3 l_dir = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
    float nl = dot(v.n, l_dir);
    float fl = dot(v.face, l_dir);
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    front_sun = v.foliage ? (fl >= 0.0) : (nl > 0.0 && fl > 0.0);
    bool back_sun = !front_sun && v.foliage && (t_share > 0.0);
    if (!(front_sun || back_sun))
        return false;
    vtmax = lt2_sun_reach(sun);
    if (!(vtmax > 0.0))
        return false;
    float cloud_sun_t = (s == 0u) ? di_cloud_sun_transmittance(v.p, sun_axis) : 1.0;
    vec3 sun_col = sun.colour.rgb * cloud_sun_t;
    vec3 sd;
    if (v.foliage)
    {
        // Wave 56B physical thin-sheet chlorophyll translucent BRDF (strictly RT shadow-ray gated!):
        //   - Front-lit reflection: soft wrap diffuse + N.L weighted by R_share = 1 - T_share.
        //   - Forward-scattered backlit chlorophyll subsurface transmission: pow(max(dot(V, -L), 0), 3)
        //     passes through thin vertical blades even when upward canopy normal has fl >= 0, tinted warm
        //     emerald-gold (chlorophyll transmits green/yellow-green and absorbs blue).
        //   - Zero ambient fill: di_vis multiplies sd by 0 when sun ray is occluded -> rich deep forest
        //     green in shadow and living sunlit chlorophyll glow in direct sun!
        float r_share = 1.0 - t_share;
        float v_back = pow(max(dot(v.v, -l_dir), 0.0), 2.5);
        vec3 chloro_sss = vec3(1.12, 1.58, 0.36);
        if (front_sun)
        {
            float wrap_front = max(0.0, (nl + 0.25) / 1.25);
            float front_term = mix(max(nl, 0.0), wrap_front, 0.45) * r_share;
            vec3 back_sss = chloro_sss * (t_share * (0.35 + 1.35 * v_back));
            sd = sun_col * (vec3(front_term) + back_sss) * pt_diffuse_share(v, l_dir);
        }
        else
        {
            float back_wrap = max(0.0, (-nl + 0.38) / 1.38);
            vec3 back_sss = chloro_sss * (t_share * (0.72 * back_wrap + 1.65 * v_back));
            sd = sun_col * back_sss * pt_diffuse_share(v, -l_dir);
        }
    }
    else
    {
        sd = sun_col * nl * pt_diffuse_share(v, l_dir);
    }
    vec3 ss = (nl > 0.0 && fl > 0.0) ? (sun_col * nl * pt_specular(v, l_dir)) : vec3(0.0);
    // dry sand: the sun's highlight as the grains that face it (pt_glint.glsl).
    // Use deterministic sun_axis (not temporally jittered l_dir) so glints stay world-locked
    // across frames instead of strobing across angular cells and getting blurred by DLSS-RR/ReBLUR.
    if (v.glint && any(greaterThan(ss, vec3(0.0))))
    {
        vec3 h_sum = v.v + sun_axis;
        float h_len2 = dot(h_sum, h_sum);
        if (h_len2 > 1.0e-12)
            ss *= pt_glint_ratio(v.p, v.n, v.v, h_sum * inversesqrt(h_len2), max(v.roughness * v.roughness, 0.001), v.cone.x);
    }
    sd_pk = wf_pack_rgb9e5(max(sd, vec3(0.0)));
    ss_pk = wf_pack_rgb9e5(max(ss, vec3(0.0)));
    if (sd_pk == 0u && ss_pk == 0u)
        return false;
    dir_pk = packSnorm2x16(wf_oct_encode(l_dir));
    return true;
}

void di_record_saw_sky(bool saw_sky)
{
    uint curr_vis = 272u + (own.seed.x & 1u) * 2u;
    if (any(notEqual(subgroupBallot(saw_sky), uvec4(0u))) && subgroupElect())
    {
        lt2_buffers[WF_BUF_COUNTS].words[12] = 1u;
        lt2_buffers[WF_BUF_COUNTS].words[curr_vis] = 1u;
        // Outdoor views with primary sky visible on screen must never latch host sun_absent
        // while walking through shade (prevents delayed cliff sunlight pop-in on a30).
        if (lt2_sun_count() > 0)
            lt2_buffers[WF_BUF_COUNTS].words[13] = 1u;
    }
}

// Pass the 6-bit DI history / GI-defer bounce hint from Stage 1B to Stage 2A via
// WF_BUF_PIXEL_MAP (unread by Stage 1C di_vis, so di_vis || bounce_raygen overlap safely).
void di_write_bounce_hint(ivec2 pixel, bool spec_rr, uint di_hist_M, bool gi_defer_px, bool transient)
{
    bool half_res_buf = !spec_rr && (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    if (!half_res_buf || wf_gi_half_anchor(pixel))
    {
        uint hint = (di_hist_M & 0x1Fu) | ((gi_defer_px && !transient) ? 0x20u : 0u);
        lt2_buffers[WF_BUF_PIXEL_MAP].words[wf_pmap_index(pixel)] = hint;
    }
}

#endif // PT_DI_NEED_STAGE1B

#ifdef PT_DI_NEED_BOUNCE

// Generate 0..3 primary bounce rays into r0..r2 (leaving them untouched until this phase).
void di_emit_bounce_rays(PtVertex v, inout vec3 origin, ivec2 pixel,
    bool checker, bool quad_di, bool restir_gi, bool restir_spec, bool ray_sort,
    bool transient, bool gi_defer_px, uint di_hist_M,
    inout uint ray_count, out uint samples, inout uint ray_bucket,
    out bool is_fp_pixel, out bool gi_eligible, out bool spec_eligible,
    out bool rough_spec_fold, out bool zero_spec_draw,
    inout uvec4 r0, inout uvec4 r1, inout uvec4 r2,
    inout uint r0_w1, inout uint r1_w1, inout uint r2_w1)
{
    samples = clamp(own.seed.z, 1u, 3u);
    bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    bool pure_mirror = glossy_surface && all(equal(min(v.f0, v.f90), vec3(1.0)));
    bool first_person = lt2_first_person(v.owner);
    rough_spec_fold = wf_is_rough_spec_fold(v, glossy_surface, pure_mirror, first_person);
    bool can_spec = restir_spec && glossy_surface && !pure_mirror && !rough_spec_fold && v.roughness >= 0.045;
    is_fp_pixel = first_person;
    gi_eligible = false;
    spec_eligible = false;
    zero_spec_draw = false;

    // Fast-exit for non-anchor pixels in half-res ReSTIR mode (e.g. every odd row under 2x1
    // checker_di): matte, rough-fold, and ReSTIR-spec surfaces never emit bounce rays or touch
    // half-res INIT images, so skip Schlick Fresnel, auto-SPP, and ray-loop setup completely.
    bool half_res_buf = !PT_DI_IS_RR && (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    bool is_even_anchor = wf_gi_half_anchor(pixel);
    if (half_res_buf && !is_even_anchor && (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        pass.size.w == 0 && own.seed.y > 0u && restir_gi && !pure_mirror && !v.foliage &&
        (!glossy_surface || rough_spec_fold || (can_spec && !PT_DI_IS_RR)))
    {
        gi_eligible = true;
        spec_eligible = can_spec;
        return;
    }

    f16vec3 fresnel_h = wf_to_f16_rad(glossy_surface ? pt_fresnel(v, dot(v.n, v.v)) : vec3(0.0));
    float f = float(max(fresnel_h.r, max(fresnel_h.g, fresnel_h.b)));
    bool integrated_tier = (own.seed.w & PT_FLAG_INTEGRATED_TIER) != 0u;
    if ((own.seed.w & WF_FLAG_AUTO_SPP) != 0u && glossy_surface && !rough_spec_fold)
    {
        if (pure_mirror)
            samples = 1u;
        else if (can_spec || PT_DI_IS_RR)
            samples = (!integrated_tier && first_person && (!PT_DI_IS_RR || v.roughness < 0.30)) ? 2u : 1u;
        else if (first_person)
            samples = ((own.seed.w & WF_FLAG_PLAYABLE) != 0u || pt_mirror(v)) ? 2u : 3u;
        else if (v.roughness < 0.62)
        {
            if (f >= 0.2 || v.roughness < 0.25)
                samples = 2u;
        }
    }
    float fol_t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    // Transmissive foliage uses 1 bounce ray per frame so front reflection and back transmission
    // never conflict on the shared per-pixel ray origin in di_compact_and_write_rays (exact match
    // across playable and multi-sample/reference modes, since WF_BUF_PIXEL_MAP stores samples=1).
    if (fol_t_share > 0.0)
        samples = 1u;

    if (own.seed.y > 0u)
    {
        uint primary_paths = (own.seed.w & WF_FLAG_AUTO_SPP) != 0u ? samples : 1u;
        // Energy-weighted diffuse/specular lobe selection probability using Karis split-sum
        // hemispherical specular albedo vs diffuse albedo. On dark brushed metals (e.g. c40's
        // metal flat generic: diffuse ~0.056, spec_env ~0.070), raw Fresnel clamped to 0.15
        // starved glossy bounce rays (85% black diffuse, 15% glossy amplified 6.67x), feeding
        // sparse blue specular spikes that DLSS-RR smeared into crawling blotches. Balancing
        // P_spec = E_spec / (E_spec + E_diff) raises glossy coverage to ~57% (14.7x lower
        // specular variance) at zero extra rays while remaining strictly unbiased.
        float base_chance = 0.0;
        if (glossy_surface && !rough_spec_fold)
        {
            if (pure_mirror)
                base_chance = 1.0;
            else
            {
                vec3 spec_env = wf_spec_env_albedo(v.f0, v.f90, v.roughness, max(dot(v.n, v.v), 0.0));
                float e_spec = max(wf_luminance(spec_env), 0.35 * max(spec_env.r, max(spec_env.g, spec_env.b)));
                float e_diff = wf_luminance(v.diffuse * max(vec3(1.0) - spec_env, vec3(0.0)));
                float lobe_p = (e_spec + e_diff) > 1.0e-5 ? (e_spec / (e_spec + e_diff)) : f;
                base_chance = clamp(lobe_p, 0.15, 0.85);
            }
        }
        gi_eligible = restir_gi && !pure_mirror && !v.foliage;
        spec_eligible = can_spec;
        uint pixel_bits = (uint(pixel.x) & 0x3FFFu) | ((uint(pixel.y) & 0x3FFFu) << 14u) |
            ((first_person || lt2_player_legs(v.owner)) ? WF_RAY_FLAG_FIRST_PERSON : 0u);
        bool had_glossy = false;
        bool had_diffuse = false;
        bool gi_half_mode = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
            gi_eligible && (half_res_buf || !first_person) && !pure_mirror && !v.foliage;
        bool my_gi_anchor = !gi_half_mode || is_even_anchor;
        bool spec_half_mode = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
            !PT_DI_IS_RR && spec_eligible &&
            (half_res_buf || (!first_person && v.roughness >= 0.20));
        bool my_spec_anchor = !spec_half_mode || is_even_anchor;
        bool checker_skip;
        if (gi_half_mode)
        {
            bool matte_only = !glossy_surface || rough_spec_fold;
            if (my_gi_anchor)
            {
                uint chk_seed = quad_di ? (own.seed.x ^ (own.seed.x >> 2u)) : own.seed.x;
                // Require converged DI history (M >= 12) and stationary camera before
                // checkerboard-skipping half-res bounce rays so moving walls and freshly
                // disoccluded pixels receive full half-res GI + Specular rays every frame.
                uint half_chk_min_m = integrated_tier ? 6u : 12u;
                bool half_chk_off = half_res_buf && di_camera_still() &&
                    !first_person && !pure_mirror && !v.foliage &&
                    di_hist_M >= half_chk_min_m && ((((wf_res_coord(pixel).x ^ wf_res_coord(pixel).y) ^ int(chk_seed)) & 1) != 0);
                checker_skip = half_chk_off;
            }
            else
                checker_skip = matte_only || !my_spec_anchor ||
                    (samples == 1u && !wf_bounce_checker_on(pixel));
        }
        else
        {
            // Disable 2x1 bounce checkerboard on full-res pure STBN+SHaRC paths (both DLSS-RR
            // on discrete RT GPUs and ReBLUR with !restir_gi && !restir_spec) so every pixel
            // emits an independent 1-spp bounce ray (no 2x1 firefly bars or 50% wall holes).
            bool checker_eligible = !checker && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
                samples == 1u && !first_person && !pure_mirror &&
                (restir_gi || restir_spec || (PT_DI_IS_RR && integrated_tier)) &&
                ((!restir_gi && !restir_spec) || gi_eligible || spec_eligible);
            checker_skip = (!my_spec_anchor && !gi_eligible) ||
                (checker_eligible && !wf_bounce_checker_on(pixel));
        }

        for (uint i = 0u; !checker_skip && i < samples; ++i)
        {
            uint rh = pcg4d(uvec4(uvec2(pixel), own.seed.x, i)).x;
            float chance = base_chance;
            bool glossy = wf_draw_glossy(pixel, i, samples, primary_paths, gi_eligible, spec_eligible, chance, rh);
            if (!glossy && !my_gi_anchor)
                continue;
            if (glossy && !my_spec_anchor)
                continue;
            if (!glossy && gi_eligible && had_diffuse)
                continue;
            bool delta = glossy && pt_mirror(v);
            if (glossy && ((delta && (own.seed.w & WF_FLAG_AUTO_SPP) != 0u) || spec_eligible) && had_glossy)
                continue;
            vec3 ray;
            vec3 weight = vec3(1.0);
            bool valid = true;
            if (glossy)
            {
                float sample_r = spec_eligible ? max(v.roughness, 0.10) : v.roughness;
                float alpha = max(sample_r * sample_r, 0.001);
                vec2 u_spec = wf_sample_pair(pixel, i * 2u);
                vec3 hv = delta ? v.n : pt_visible_normal(v.v, v.n, alpha, u_spec);
                ray = reflect(-v.v, hv);
                vec3 shade_n = v.n;
                if (dot(v.face, ray) <= 0.0 || dot(shade_n, ray) <= 0.0)
                {
                    if (spec_eligible)
                    {
                        zero_spec_draw = true;
                        had_glossy = true;
                        continue;
                    }
                    shade_n = v.face;
                    hv = delta ? v.face : pt_visible_normal(v.v, v.face, alpha, u_spec);
                    ray = reflect(-v.v, hv);
                    if (dot(v.face, ray) <= 0.0)
                    {
                        hv = v.face;
                        ray = reflect(-v.v, v.face);
                    }
                    float face_r = dot(v.face, ray);
                    if (face_r < 0.08)
                        ray = normalize(ray + v.face * (0.08 - face_r));
                }
                float nv = max(dot(shade_n, v.v), 1.0e-4), nl = max(dot(shade_n, ray), 1.0e-4);
                float sv = pt_smith(nv, alpha * alpha), sl = pt_smith(nl, alpha * alpha);
                float ratio = nl * (nv + sv) / max(nl * sv + nv * sl, 1.0e-9);
                weight = pt_fresnel(v, max(dot(v.v, hv), 0.0)) * (ratio / chance);
            }
            else
            {
                if (!PT_DI_IS_RR && WF_GI_REFRESH != 0 && gi_eligible && !transient && samples == 1u && gi_defer_px)
                    continue;
                // Energy-conserving thin-sheet diffuse/transmission lobe selection:
                // back-hemisphere transmission at probability T_share, front reflection at 1 - T_share,
                // unit diffuse weight on each branch -> exact R_share * L_front + T_share * L_back
                // with retail linear albedo hue (zero hardcoded tint).
                bool transmit = (fol_t_share > 0.0) && (wf_random(rh) < fol_t_share);
                vec3 hemi_n = transmit ? -v.n : v.n;
                vec3 hemi_face = transmit ? -v.face : v.face;
                vec2 u_diff = wf_sample_pair(pixel, 1u + i * 2u);
                ray = wf_cosine(hemi_n, u_diff);
                if (dot(hemi_face, ray) <= 0.0)
                    ray = wf_cosine(hemi_face, u_diff);
                if (transmit)
                {
                    float tl = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
                    origin = v.p - v.face * tl;
                    // Chlorophyll-filtered back-hemisphere transmission lets backlit canopy leaves
                    // glow warm translucent green from bright sky and sunlit neighboring fronds.
                    weight = v.diffuse * vec3(1.05, 1.38, 0.52) * pt_diffuse_share(v, -ray) / (1.0 - chance);
                }
                else
                    weight = v.diffuse * pt_diffuse_share(v, ray) / (1.0 - chance);
                if (dot(hemi_face, ray) <= 0.0)
                    valid = false;
            }
            if (!valid || (glossy && dot(v.face, ray) <= 0.0) || all(lessThanEqual(weight, vec3(0.0))) ||
                any(isnan(weight)) || any(isinf(weight)))
                continue;

            vec3 w_clamped = clamp(weight, vec3(0.0), vec3(65504.0));
            float glossy_cy = max(v.roughness * v.roughness, min(2.0 / max(float(pass.size.y), 1.0), 0.006));
            bool first_glossy = glossy && !had_glossy && !(restir_spec && !spec_eligible && glossy_cy >= 0.002025) &&
                (!half_res_buf || is_even_anchor);
            if (glossy)
                had_glossy = true;
            bool first_diffuse = !glossy && gi_eligible && !had_diffuse && (!half_res_buf || is_even_anchor);
            if (first_diffuse)
                had_diffuse = true;

            float cy_clamped = clamp(glossy ? glossy_cy : wf_cone_spread(1.0 / LT2_BAKE_PI),
                0.0, 65504.0);
            uint p_flags = pixel_bits |
                (glossy ? WF_RAY_FLAG_SPECULAR : 0u) |
                (delta ? WF_RAY_FLAG_DELTA : 0u) |
                (first_glossy ? WF_RAY_FLAG_FIRST_GLOSSY : 0u) |
                (first_diffuse ? WF_RAY_FLAG_FIRST_DIFFUSE : 0u);
            uvec4 packed_r = uvec4(p_flags, packSnorm2x16(wf_oct_encode(ray)), rh, packHalf2x16(w_clamped.rg));
            uint packed_w1 = packHalf2x16(vec2(w_clamped.b, cy_clamped));
            if (ray_count == 0u)
            {
                r0 = packed_r;
                r0_w1 = packed_w1;
                if (!ray_sort)
                    ray_bucket = wf_ray_bucket(glossy, delta, v.roughness, ray);
            }
            else if (ray_count == 1u) { r1 = packed_r; r1_w1 = packed_w1; }
            else { r2 = packed_r; r2_w1 = packed_w1; }
            ray_count++;
        }
        if (restir_gi && my_gi_anchor && (!half_res_buf || is_even_anchor) && (!gi_eligible || had_diffuse))
            imageStore(lt2_uint_out[WF_IMG_GI_INIT_POS], wf_res_coord(pixel), uvec4(0u));
        if (spec_eligible && my_spec_anchor && (!half_res_buf || is_even_anchor) && had_glossy && !zero_spec_draw)
            imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], wf_res_coord(pixel), uvec4(0u));
    }
    else if (restir_gi && ((!half_res_buf && first_person) || wf_gi_half_anchor(pixel)))
        imageStore(lt2_uint_out[WF_IMG_GI_INIT_POS], wf_res_coord(pixel), uvec4(0u));
}

void di_write_pmap_word(ivec2 pixel, bool saw_sky, bool skip_pmap, bool spec_prim_rad,
    uint first_ray, uint ray_count, uint samples, bool is_fp_pixel,
    bool gi_eligible, bool spec_eligible, bool rough_spec_fold, bool zero_spec_draw)
{
    WF_RECORD(pixel, 15u, vec4(ray_count, samples, gi_eligible, spec_eligible));
    if (!((PT_DI_PRIM_RAD_ALWAYS || (spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u)) &&
        !PT_DI_IS_RR && (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u &&
        (skip_pmap || (saw_sky && !wf_gi_half_anchor(pixel))) && ray_count == 0u))
    {
        uint local_idx = wf_pmap_index(pixel);
        lt2_buffers[WF_BUF_PIXEL_MAP].words[local_idx] =
            (first_ray & WF_PMAP_FIRST_RAY_MASK) |
            (zero_spec_draw ? WF_PMAP_FLAG_SPEC_ZERO_DRAW : 0u) |
            ((ray_count & 0x3u) << 24u) | ((samples & 0x3u) << 26u) |
            (is_fp_pixel ? (1u << 28u) : 0u) | (gi_eligible ? WF_PMAP_FLAG_GI_ELIGIBLE : 0u) |
            (spec_eligible ? WF_PMAP_FLAG_SPEC_ELIGIBLE : 0u) |
            (rough_spec_fold ? WF_PMAP_FLAG_ROUGH_FOLD : 0u);
    }
}

// Workgroup ray compaction, WF_BUF_PIXEL_MAP write, WF_BUF_RAYS SoA store, and ray-sort histogram flush.
void di_compact_and_write_rays(uint lid, bool in_stripe, ivec2 pixel, bool saw_sky, bool skip_pmap,
    bool ray_sort, bool spec_prim_rad, vec3 origin, uint ray_count, uint samples, uint ray_bucket,
    bool is_fp_pixel, bool gi_eligible, bool spec_eligible, bool rough_spec_fold, bool zero_spec_draw,
    uvec4 r0, uvec4 r1, uvec4 r2, uint r0_w1, uint r1_w1, uint r2_w1)
{
    uint local_off = 0u;
    if (ray_sort)
    {
        uint sg_sum = subgroupAdd(ray_count);
        uint sg_off = subgroupExclusiveAdd(ray_count);
        uint sg_base = 0u;
        if (subgroupElect() && sg_sum > 0u)
            sg_base = atomicAdd(s_bucket_count[0], sg_sum);
        sg_base = subgroupBroadcastFirst(sg_base);
        local_off = sg_base + sg_off;
        barrier();

        if (lid == 0u)
        {
            uint total_r = s_bucket_count[0];
            s_bucket_base[0] = total_r > 0u ? atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[3], total_r) : 0u;
        }
        barrier();
    }
    else
    {
        local_off = wf_queue_offset(ray_bucket, ray_count);
        if (lid == 0u)
        {
            uint total_r = 0u;
            for (uint b = 0u; b < WF_RAY_BUCKETS; ++b)
                total_r += s_bucket_count[b];
            uint wg_base = total_r > 0u ? atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[3], total_r) : 0u;
            if (total_r > 0u)
                wf_indirect_update(0u, wg_base, min(wg_base + total_r, own.wf.z));
            uint run = wg_base;
            for (uint b = 0u; b < WF_RAY_BUCKETS; ++b)
            {
                s_bucket_base[b] = run;
                run += s_bucket_count[b];
            }
        }
        barrier();
    }

    if (in_stripe)
    {
        uint first_ray = ray_count > 0u ? ((ray_sort ? s_bucket_base[0] : s_bucket_base[ray_bucket]) + local_off) : 0u;
        if (first_ray >= own.wf.z)
            ray_count = 0u;
        else if (first_ray + ray_count > own.wf.z)
            ray_count = own.wf.z - first_ray;

        di_write_pmap_word(pixel, saw_sky, skip_pmap, spec_prim_rad,
            first_ray, ray_count, samples, is_fp_pixel,
            gi_eligible, spec_eligible, rough_spec_fold, zero_spec_draw);

        if (ray_count > 0u)
        {
            uint ox = floatBitsToUint(origin.x);
            uint oy = floatBitsToUint(origin.y);
            uint oz = floatBitsToUint(origin.z);
            wf_ray_write_packed(first_ray + 0u, ox, oy, oz, r0, r0_w1);
            if (ray_count >= 2u) wf_ray_write_packed(first_ray + 1u, ox, oy, oz, r1, r1_w1);
            if (ray_count >= 3u) wf_ray_write_packed(first_ray + 2u, ox, oy, oz, r2, r2_w1);
            if (ray_sort)
            {
                atomicAdd(s_hist[wf_ray_sort_bin(r0.x, r0.y)], 1u);
                if (ray_count >= 2u) atomicAdd(s_hist[wf_ray_sort_bin(r1.x, r1.y)], 1u);
                if (ray_count >= 3u) atomicAdd(s_hist[wf_ray_sort_bin(r2.x, r2.y)], 1u);
            }
        }
    }

    if (ray_sort)
    {
        barrier();
        uint c0 = s_hist[lid];
        if (c0 > 0u)
            atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[WF_SORT_HIST_BASE + lid], c0);
        uint c1 = s_hist[lid + 64u];
        if (c1 > 0u)
            atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[WF_SORT_HIST_BASE + lid + 64u], c1);
    }
}

#endif // PT_DI_NEED_BOUNCE
