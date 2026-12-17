// Single-source Wavefront Direct Illumination (DI) & Bounce core shared by:
//   - lt2_pt_wf_di_unified.comp        (PT_DI_NEED_STAGE1A + PT_DI_HAS_VIS_MASK; Ada Stage 1A)
//   - lt2_pt_wf_di_shade_unified.comp  (PT_DI_NEED_STAGE1B [+ PT_DI_NEED_BOUNCE when !WF_DECOUPLED_VIS])
//   - lt2_pt_wf_di_fused_decoupled.comp (PT_DI_NEED_STAGE1A + PT_DI_NEED_STAGE1B; RDNA 3.5 Wave32)
//   - lt2_pt_wf_bounce_raygen.comp     (PT_DI_NEED_BOUNCE; dedicated Stage 2A overlapped with di_vis)
//
// Zero rayQueryEXT instructions anywhere in this file: all shadow visibility rays are
// compacted into WF_BUF_HITS / WF_BUF_RESULTS / WF_BUF_MODEL_META for lt2_pt_wf_di_vis.comp.

bool di_want_spatial(uint M, float roughness)
{
    // Always keep spatial reuse active (never shut off at M >= 8) so newly discovered
    // visible lamps propagate across surfaces and single-pixel DI variance stays low.
    return true;
}

bool di_camera_still()
{
    // Under DLSS-RR (Halton-jittered camera), never freeze ReSTIR DI reservoirs across
    // frames (di_try_static_fast_skip / fresh_skip) or bypass sub-pixel reprojection:
    // temporally frozen 1-spp noise tricks DLSS 4.5's Transformer into treating salt-and-pepper
    // Monte Carlo noise as real high-frequency surface texture.
    if ((own.seed.w & WF_FLAG_RR) != 0u)
        return false;
    return all(equal(pass.camera[0].xyz, pass.previous[0].xyz)) &&
        all(equal(pass.camera[1].xyz, pass.previous[1].xyz)) &&
        all(equal(pass.camera[2].xyz, pass.previous[2].xyz)) &&
        all(equal(pass.camera[3].xyz, pass.previous[3].xyz));
}

#ifdef PT_DI_NEED_STAGE1A

void di_write_rr_guides_empty(ivec2 pixel)
{
    imageStore(lt2_float_out[LT2_IMAGE_PT_RR_NORMAL], pixel, vec4(0.0));
    imageStore(lt2_float_out[LT2_IMAGE_PT_RR_DIFFUSE], pixel, vec4(vec3(0.5), 0.0));
    imageStore(lt2_float_out[LT2_IMAGE_PT_RR_SPECULAR], pixel, vec4(0.0, 0.0, 0.0, 1.0));
    imageStore(lt2_float_out[LT2_IMAGE_PT_RR_DEPTH], pixel, vec4(65504.0, 0.0, 0.0, 0.0));
}

void di_write_rr_guides_matte(ivec2 pixel, uvec4 surf, float rough_m, float depth_m,
    out vec3 vp_out, out bool have_vp)
{
    vp_out = vec3(0.0);
    have_vp = false;
    vec4 alb = lt2_fetch(LT2_IMAGE_FULL_DIFFUSE_ALBEDO, pixel);
    if (alb.a >= 0.5)
    {
        bool clean_g = (own.seed.w & WF_FLAG_CLEAN_GUIDES) != 0u;
        vec3 em = (!clean_g && alb.a > 0.875)
            ? max(lt2_fetch(LT2_IMAGE_FULL_EMISSION, pixel).rgb, vec3(0.0)) : vec3(0.0);
        float em_l = max(em.r, max(em.g, em.b));
        float base_r = clamp((own.seed.w & WF_FLAG_PLAYABLE) != 0u ? rough_m : 1.0, 0.0, 1.0);
        float nr_w = clean_g ? base_r : mix(base_r, 1.0, smoothstep(0.25, 1.5, em_l));
        vec3 rr_diff = clamp(clean_g ? alb.rgb : max(alb.rgb, em / (1.0 + em)), 0.0, 1.0);
        vec3 ray_m = lt2_pixel_ray(pixel, 0u);
        vp_out = pass.camera[0].xyz + ray_m * depth_m;
        have_vp = true;
        vec3 cam_axis = camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz);
        float z_view = max(dot(ray_m * depth_m, normalize(cam_axis)), 1.0e-4);
        vec3 n_m = wf_unpack_bump16(surf.y >> 16u);
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_NORMAL], pixel, vec4(n_m, nr_w));
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_DIFFUSE], pixel, vec4(rr_diff, 1.0));
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_SPECULAR], pixel, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_DEPTH], pixel, vec4(z_view, 0.0, 0.0, 0.0));
    }
    else
    {
        di_write_rr_guides_empty(pixel);
    }
}

void di_write_rr_guides_full(ivec2 pixel, PtVertex v)
{
    vec4 albedo = lt2_fetch(LT2_IMAGE_FULL_DIFFUSE_ALBEDO, pixel);
    if (albedo.a >= 0.5)
    {
        bool clean_guides = (own.seed.w & WF_FLAG_CLEAN_GUIDES) != 0u;
        vec3 em = (!clean_guides && albedo.a > 0.875)
            ? max(lt2_fetch(LT2_IMAGE_FULL_EMISSION, pixel).rgb, vec3(0.0)) : vec3(0.0);
        float em_l = max(em.r, max(em.g, em.b));
        bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
        bool pure_mirror = glossy_surface && all(equal(min(v.f0, v.f90), vec3(1.0)));
        bool spec_r_floor = (own.seed.w & WF_FLAG_RESTIR_SPEC) != 0u &&
            glossy_surface && !pure_mirror && v.roughness >= 0.045;
        float eff_r = spec_r_floor ? max(v.roughness, 0.10) : v.roughness;
        float base_r = clamp((own.seed.w & WF_FLAG_PLAYABLE) != 0u ? eff_r : 1.0, 0.0, 1.0);
        float nr_w = clean_guides ? base_r : mix(base_r, 1.0, smoothstep(0.25, 1.5, em_l));
        f16vec3 gs_h = f16vec3(wf_spec_env_albedo(v.f0, v.f90, nr_w, max(dot(v.n, v.v), 0.0)));
        // Truthful DLSS-RR guides matching lt2_pt_wf_compose.glsl (radiance = diffuse * albedo.rgb + specular + em)
        // and the exact shading normal v.n used during DI/GI evaluation (no bump-normal smoothing lie).
        f16vec3 rr_diff_h = f16vec3(clamp(clean_guides ? albedo.rgb : max(albedo.rgb, em / (1.0 + em)), 0.0, 1.0));
        vec3 cam_axis = camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz);
        float z_view = max(dot(v.p - pass.camera[0].xyz, normalize(cam_axis)), 1.0e-4);
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_NORMAL], pixel, vec4(v.n, nr_w));
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_DIFFUSE], pixel, vec4(vec3(rr_diff_h), 1.0));
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_SPECULAR], pixel, vec4(vec3(gs_h), 1.0));
        imageStore(lt2_float_out[LT2_IMAGE_PT_RR_DEPTH], pixel, vec4(z_view, 0.0, 0.0, 0.0));
    }
    else
    {
        di_write_rr_guides_empty(pixel);
    }
}

bool di_fetch_prev_surf(uvec4 surf, ivec2 prev_in, float expected, float rough,
    bool checker, bool quad_di, out ivec2 prev_out, out ivec2 prev_h, out uvec4 prev_surf)
{
    prev_out = prev_in;
    prev_h = ivec2(0);
    prev_surf = uvec4(0u);
    if (quad_di)
        return wf_quad_prev_surf(surf, prev_in, expected, rough, own.seed.x - 1u, prev_out, prev_h, prev_surf);
    if (checker)
    {
        int pp = wf_checker_parity(prev_in.y, own.seed.x - 1u);
        ivec2 pa = ivec2(pass.rectangle.x + ((prev_in.x - pass.rectangle.x) & ~1) + pp, prev_in.y);
        if (pa.x >= pass.rectangle.z)
            pa.x -= 2;
        // On even rows in half-res checker_di mode, active previous-frame surfaces live in the
        // 4x smaller L2-hot WF_IMG_HALF_SURF_PREV (33 MB vs 132 MB WF_IMG_DI_SURF_PREV).
        bool use_half_prev = (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u &&
            ((prev_in.y - pass.rectangle.y) & 1) == 0;
        int hy = (prev_in.y - pass.rectangle.y) >> 1;
        bool ok = false;
        if (pa.x >= pass.rectangle.x)
        {
            prev_surf = use_half_prev
                ? lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, ivec2((pa.x - pass.rectangle.x) >> 1, hy))
                : lt2_fetch_uint(WF_IMG_DI_SURF_PREV, pa);
            ok = wf_di_surf_match(surf, prev_surf, expected, rough);
        }
        if (!ok && pa.x != prev_in.x)
        {
            int ax = prev_in.x + (prev_in.x - pa.x);
            if (ax >= pass.rectangle.x && ax < pass.rectangle.z)
            {
                uvec4 as = use_half_prev
                    ? lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, ivec2((ax - pass.rectangle.x) >> 1, hy))
                    : lt2_fetch_uint(WF_IMG_DI_SURF_PREV, ivec2(ax, prev_in.y));
                if (wf_di_surf_match(surf, as, expected, rough))
                {
                    pa.x = ax;
                    prev_surf = as;
                    ok = true;
                }
            }
        }
        prev_out = pa;
        return ok;
    }
    prev_surf = lt2_fetch_uint(WF_IMG_DI_SURF_PREV, prev_in);
    return wf_di_surf_match(surf, prev_surf, expected, rough);
}

bool di_check_gi_defer(ivec2 pixel, ivec2 prev_px, uvec4 prev_surf, float expected, uint owner,
    uint m_est, bool quad_di)
{
    if (WF_GI_REFRESH == 0 || owner != 0u || prev_surf.w != 0u || !di_camera_still())
        return false;
    if ((own.seed.w & (WF_FLAG_AUTO_SPP | WF_FLAG_GI_HISTORY | WF_FLAG_RESTIR_GI)) !=
        (WF_FLAG_AUTO_SPP | WF_FLAG_GI_HISTORY | WF_FLAG_RESTIR_GI))
        return false;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    if (playable && !wf_gi_half_anchor(pixel))
        return false;
    // Skip the 16 B/px WF_IMG_GI_RES_POS_PREV DRAM read when di_emit_bounce_rays will already
    // checkerboard-skip this converged half-res anchor (gi_defer_px is never consulted there).
    if (playable && (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u && pass.size.w == 0)
    {
        uint half_chk_min_m = (own.seed.w & PT_FLAG_INTEGRATED_TIER) != 0u ? 6u : 12u;
        if (m_est >= half_chk_min_m)
        {
            uint chk_seed = quad_di ? (own.seed.x ^ (own.seed.x >> 2u)) : own.seed.x;
            ivec2 rc = (pixel - pass.rectangle.xy) >> 1;
            if ((((rc.x ^ rc.y) ^ int(chk_seed)) & 1) != 0)
                return false;
        }
    }
    if (abs(uintBitsToFloat(prev_surf.z) - expected) > 0.005 * expected)
        return false;
    const uint b4[4] = uint[4](0u, 3u, 1u, 2u);
    ivec2 gi_rel = (pixel - pass.rectangle.xy) >> (playable ? 1 : 0);
    uint phase = own.seed.x + b4[((uint(gi_rel.y) & 1u) << 1u) | (uint(gi_rel.x) & 1u)];
    if ((phase & 3u) == 0u)
        return false;
    ivec2 gi_prev_px = playable ? (pass.rectangle.xy + ((prev_px - pass.rectangle.xy) & ~1)) : prev_px;
    return wf_gi_defer(lt2_fetch_uint(WF_IMG_GI_RES_POS_PREV, wf_res_coord(gi_prev_px)).w, phase);
}

bool di_prev_verified_compat(uvec4 surf, uvec4 prev_surf, vec3 p_curr, vec3 face_curr,
    vec3 n_curr, float rough_curr, float exp_d, vec3 p_prev, bool same_px, bool quad_di)
{
    if (prev_surf.w != 0u)
        return false;
    if (abs(wf_surf_roughness(prev_surf) - rough_curr) > 0.08)
        return false;
    float prev_depth = uintBitsToFloat(prev_surf.z);
    if (abs(prev_depth - exp_d) > 0.01 * max(exp_d, 0.001))
        return false;
    vec3 prev_face = (prev_surf.x == surf.x) ? face_curr : lt2_unfold(unpackSnorm2x16(prev_surf.x));
    if (prev_surf.x != surf.x && dot(face_curr, prev_face) <= 0.99)
        return false;
    if ((prev_surf.y >> 16u) != (surf.y >> 16u) &&
        dot(n_curr, wf_unpack_bump16(prev_surf.y >> 16u)) <= (quad_di ? 0.98 : 0.96))
        return false;
    if (!same_px)
    {
        vec3 dp = p_prev - p_curr;
        if (abs(dot(dp, face_curr)) >= 0.002 || abs(dot(dp, prev_face)) >= 0.002)
            return false;
        float max_shift = max(0.015 * exp_d, 0.03);
        if (dot(dp, dp) > max_shift * max_shift)
            return false;
    }
    return true;
}

// Early zero-PT_MAT passthrough for converged static BSP (matte OR rough glossy r >= 0.40,
// verified static lamp OR confirmed empty cell). On a miss, exports the already-fetched
// previous surface/reservoir so di_decode_and_temporal never repeats reprojection or DRAM reads.
bool di_try_static_fast_skip(ivec2 pixel, uvec4 surf, float depth_m, float rough_m, uint b16,
    uint count, float total, bool ver_cadence, bool checker, bool quad_di,
    inout vec3 vp_m, inout bool have_vp_m,
    out bool prev_cached, out bool prev_ok, out bool have_pr,
    out ivec2 prev_m, out ivec2 prev_hm, out uvec4 ps, out uvec2 pr, out float exp_m,
    out uvec2 res_out)
{
    prev_cached = false;
    prev_ok = false;
    have_pr = false;
    prev_m = ivec2(0);
    prev_hm = ivec2(0);
    ps = uvec4(0u);
    pr = uvec2(WF_DI_PACK_NONE, 0u);
    exp_m = 0.0;
    res_out = uvec2(WF_DI_PACK_NONE, 0u);
    bool cam_still_m = di_camera_still();
    bool can_fast_skip = cam_still_m && ver_cadence &&
        (own.seed.w & (WF_FLAG_PLAYABLE | WF_FLAG_DI_HISTORY)) == (WF_FLAG_PLAYABLE | WF_FLAG_DI_HISTORY) &&
        pass.size.w == 0 && count > 0u && total > 0.0;
    if (!can_fast_skip)
        return false;
    prev_m = pixel;
    exp_m = depth_m;
    prev_cached = true;
    prev_ok = di_fetch_prev_surf(surf, prev_m, exp_m, rough_m, checker, quad_di, prev_m, prev_hm, ps);
    if (!prev_ok)
        return false;
    pr = lt2_fetch_uint(WF_IMG_DI_RES_PREV, quad_di ? prev_hm : wf_di_coord(prev_m)).xy;
    have_pr = true;
    bool same_px_m = all(equal(prev_m, pixel));
    vec3 prev_pm = vp_m;
    if (!same_px_m)
    {
        if (!have_vp_m)
        {
            vp_m = pass.camera[0].xyz + lt2_pixel_ray(pixel, 0u) * depth_m;
            have_vp_m = true;
        }
        prev_pm = pass.previous[0].xyz + wf_prev_pixel_ray(prev_m, 0u) * uintBitsToFloat(ps.z);
    }
    vec3 face_m = lt2_unfold(unpackSnorm2x16(surf.x));
    vec3 n_m = wf_unpack_bump16(b16);
    if (!di_prev_verified_compat(surf, ps, vp_m, face_m, n_m, rough_m, exp_m, prev_pm, same_px_m, quad_di))
        return false;
    uint pm = wf_di_rg32_M(pr);
    uint pcls = wf_di_rg32_cls(pr);
    if (pm > 0u && pcls == WF_DI_CLASS_NONE && (pr.y & WF_DI_PACK_EMPTY_CELL) != 0u)
    {
        uint next_m = min(pm + 1u, 16u);
        bool gd = di_check_gi_defer(pixel, prev_m, ps, exp_m, 0u, next_m, quad_di);
        res_out = uvec2(WF_DI_PACK_NONE,
            ((next_m & 0x1Fu) << 25u) | WF_DI_PACK_EMPTY_CELL | (gd ? WF_DI_PACK_GI_DEFER : 0u));
        return true;
    }
    uint pidx = wf_di_rg32_idx(pr);
    float pW = wf_di_rg32_W(pr);
    if (!(pm >= 12u && (pr.y & WF_DI_PACK_VERIFIED) != 0u &&
        pcls == WF_DI_CLASS_STATIC && pidx < count &&
        pW > 0.0 && !isinf(pW) && !isnan(pW) && wf_di_rg32_target(pr) > 0.0))
        return false;
    bool gd = di_check_gi_defer(pixel, prev_m, ps, exp_m, 0u, min(pm, 16u), quad_di);
    uint out_y = (pr.y & ~WF_DI_PACK_GI_DEFER) | (gd ? WF_DI_PACK_GI_DEFER : 0u);
    WF_RECORD(pixel, 2u, vec4(pcls, pidx, pm, pW));
    res_out = uvec2(pr.x, out_y);
    return true;
}

// Conservative top-3-level Light BVH upper bound on static-lamp irradiance at (p, face).
// Expanding past the root prevents canyon maps (e.g. Blood Gulch, where Red Base and
// Blue Base sit at opposite ends of the root bounding volume) from collapsing d_min to 0
// across sunlit open terrain, while remaining a strict conservative upper bound (never
// true near any real lamp cluster or inside bases).
float di_bvh_child_imp(uint node_idx, vec3 p, vec3 face, float thresh)
{
    uint m;
    float imp = wf_bvh_importance(node_idx, p, face, true, m);
    if (imp < thresh || (m & 0x80000000u) != 0u)
        return imp;
    uint ml, mr;
    float il = wf_bvh_importance(m & 0x7FFFu, p, face, true, ml);
    float ir = wf_bvh_importance((m >> 15u) & 0x7FFFu, p, face, true, mr);
    return min(imp, il + ir);
}

bool di_bvh_imp_below(uint root_idx, vec3 p, vec3 face, float thresh)
{
    uint m0;
    float imp0 = wf_bvh_importance(root_idx, p, face, true, m0);
    if (imp0 < thresh)
        return true;
    if ((m0 & 0x80000000u) != 0u)
        return false;

    uint ml, mr;
    float il = wf_bvh_importance(m0 & 0x7FFFu, p, face, true, ml);
    if (il >= thresh)
        return false;
    float ir = wf_bvh_importance((m0 >> 15u) & 0x7FFFu, p, face, true, mr);
    return (il + ir) < thresh;
}

// 2x1 checkerboard off-parity partner G-buffer transcode + half-res anchor + DLSS-RR guides.
void di_unpack_checker_partner(uvec2 swz_gid, int px_y, int px_par, int y_limit,
    bool active_in_bounds, bool checker, bool quad_di, bool pt_native, bool use_grid, bool rr_guides)
{
    if (!checker || quad_di)
        return;
    ivec2 partner = ivec2(pass.rectangle.x + (int(swz_gid.x) << 1) + (px_par ^ 1), px_y);
    if (partner.x >= pass.rectangle.z || partner.y >= y_limit)
        return;
    bool partner_half = !active_in_bounds && ((px_y - pass.rectangle.y) & 1) == 0 &&
        (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    ivec2 partner_hp = ivec2(int(swz_gid.x), (px_y - pass.rectangle.y) >> 1);
    if (pt_native)
    {
        if (partner_half || rr_guides)
        {
            uvec4 s_off = lt2_fetch_uint(WF_IMG_DI_SURF_CURR, partner);
            bool p_ok = s_off.z != 0u && all(greaterThanEqual(partner, pass.corners.xy)) &&
                all(lessThan(partner, pass.corners.zw));
            if (partner_half)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], partner_hp, p_ok ? s_off : uvec4(0u));
            if (rr_guides)
            {
                if (!p_ok)
                {
                    di_write_rr_guides_empty(partner);
                }
                else if (s_off.w == 0u && (s_off.y & WF_SURF_FLAG_HAS_MAT) == 0u)
                {
                    vec3 vp_unused;
                    bool have_unused;
                    di_write_rr_guides_matte(partner, s_off, wf_surf_roughness(s_off),
                        uintBitsToFloat(s_off.z), vp_unused, have_unused);
                }
                else
                {
                    PtVertex vp_off;
                    uvec4 wt_off, gt_off;
                    if (wf_primary_vertex_from_surf(partner, s_off, vp_off, wt_off, gt_off))
                    {
                        vp_off.roughness = wf_surf_roughness(s_off);
                        di_write_rr_guides_full(partner, vp_off);
                    }
                    else
                    {
                        di_write_rr_guides_empty(partner);
                    }
                }
            }
        }
        return;
    }

    uvec4 w_off = lt2_fetch_uint(LT2_IMAGE_INPUTS, partner);
    if ((w_off.y & LT2_INPUT_PRESENT) == 0u ||
        any(lessThan(partner, pass.corners.xy)) ||
        any(greaterThanEqual(partner, pass.corners.zw)))
    {
        imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], partner, uvec4(0u));
        if (partner_half)
            imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], partner_hp, uvec4(0u));
        return;
    }
    uvec4 g_off = lt2_fetch_uint(LT2_IMAGE_GUIDES, partner);
    uint k_off = g_off.z & 0x3fffu;
    bool hk_off = (g_off.z & 0x8000u) != 0u && k_off != 0u;
    uint mat_off = hk_off ? (k_off - 1u) : LT2_MATERIALS_MOST;
    if (w_off.w == 0u && hk_off && (g_off.y & (1u << 30u)) != 0u &&
        pass.weather_params.z == 0.0)
    {
        uvec4 s_off = wf_pack_world_bsp_partner_surf(partner, w_off, g_off, mat_off);
        imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], partner, s_off);
        if (partner_half)
            imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], partner_hp, s_off);
    }
    else
    {
        PtVertex vp_off;
        if (!wf_primary_vertex_from_words(partner, w_off, g_off, !use_grid, vp_off))
        {
            imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], partner, uvec4(0u));
            if (partner_half)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], partner_hp, uvec4(0u));
        }
        else
        {
            uvec4 s_off = wf_surf_pack(w_off, g_off, vp_off);
            imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], partner, s_off);
            if (partner_half)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], partner_hp, s_off);
            if ((s_off.y & WF_SURF_FLAG_HAS_MAT) != 0u && w_off.w != 0u)
                imageStore(lt2_uint_out[WF_IMG_PT_MAT], partner, wf_pt_mat_pack(vp_off, w_off, g_off));
        }
    }
}

// Primary surface decode + DLSS-RR guides + initial ReSTIR DI + temporal pairwise MIS.
// Returns true for present geometry pixels (even if count == 0), false for sky / OOB.
// When spec_vis_mask is true (only possible with PT_DI_HAS_VIS_MASK), no thread returns
// early before the tile visibility barrier.
bool di_decode_and_temporal(ivec2 pixel, uvec2 swz_wg, bool in_bounds,
    bool checker, bool quad_di, bool pt_native, bool use_grid,
    bool spec_rr_guides, bool spec_vis_mask, bool spec_regir, bool spec_has_sun,
    out uvec4 surf_out, out uvec2 res_out)
{
    surf_out = uvec4(0u);
    res_out = uvec2(0u);
    bool rr_guides = spec_rr_guides && (own.seed.w & WF_FLAG_RR_GUIDES) != 0u;
    // Break period-2 (checker_di) and period-4 (quad_di) parity lock with the 4-frame
    // tile verification cadence so every pixel refreshes on 1-of-4 of its active frames.
    uint cadence_step = quad_di ? (own.seed.x + (own.seed.x >> 2u))
        : (checker ? (own.seed.x + (own.seed.x >> 1u)) : own.seed.x);
    uint tile_phase = ((swz_wg.x & 1u) + ((swz_wg.y & 1u) << 1u)) + cadence_step;
    bool ver_cadence = (tile_phase & 3u) != 0u;
    ivec2 half_px = (pixel - pass.rectangle.xy) >> 1;
    bool half_res_buf = (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    bool is_half_anchor = half_res_buf && (quad_di ||
        (((pixel.y - pass.rectangle.y) & 1) == 0 && (checker || ((pixel.x - pass.rectangle.x) & 1) == 0)));

    uint count = wf_lamp_word(0u);
    float total = wf_lamp_float(2u);

    PtVertex v;
    uvec4 surf = uvec4(0u);
    uint guide_w = 0u;
    bool present = false;
    bool wrote_rr = false;
    bool prev_cached = false;
    bool prev_ok_c = false;
    bool have_pr_c = false;
    ivec2 prev_c = ivec2(0);
    ivec2 prev_hc = ivec2(0);
    uvec4 prev_surf_c = uvec4(0u);
    uvec2 prev_res_c = uvec2(WF_DI_PACK_NONE, 0u);
    float expected_c = 0.0;

    if (in_bounds && pt_native)
    {
        surf = lt2_fetch_uint(WF_IMG_DI_SURF_CURR, pixel);
        bool px_present = surf.z != 0u &&
            all(greaterThanEqual(pixel, pass.corners.xy)) &&
            all(lessThan(pixel, pass.corners.zw));
        if (!px_present)
        {
            if (is_half_anchor)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, uvec4(0u));
            if (rr_guides)
                di_write_rr_guides_empty(pixel);
            if (!spec_vis_mask)
                return false;
        }
        else
        {
            if (is_half_anchor)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, surf);
            bool has_mat = (surf.y & WF_SURF_FLAG_HAS_MAT) != 0u;
            float rough_m = wf_surf_roughness(surf);
            bool static_fast_bsp = !spec_vis_mask && use_grid && surf.w == 0u &&
                (!has_mat || (!rr_guides && rough_m >= 0.40));
            if (static_fast_bsp)
            {
                float depth_m = uintBitsToFloat(surf.z);
                uint b16 = surf.y >> 16u;
                vec3 vp_m = vec3(0.0);
                bool have_vp_m = false;
                if (!has_mat && rr_guides)
                {
                    di_write_rr_guides_matte(pixel, surf, rough_m, depth_m, vp_m, have_vp_m);
                    wrote_rr = true;
                }
                uvec2 fast_res;
                if (di_try_static_fast_skip(pixel, surf, depth_m, rough_m, b16, count, total,
                        ver_cadence, checker, quad_di, vp_m, have_vp_m,
                        prev_cached, prev_ok_c, have_pr_c, prev_c, prev_hc, prev_surf_c, prev_res_c,
                        expected_c, fast_res))
                {
                    surf_out = surf;
                    res_out = fast_res;
                    return true;
                }
                uvec4 w_tmp, g_tmp;
                if (!has_mat)
                {
                    if (wf_primary_vertex_surf_only(pixel, surf, v, w_tmp, g_tmp))
                    {
                        if (have_vp_m)
                            v.p = vp_m;
                        guide_w = 0u;
                        present = true;
                    }
                }
                else
                {
                    if (!wf_primary_vertex_from_surf(pixel, surf, v, w_tmp, g_tmp))
                    {
                        if (is_half_anchor)
                            imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, uvec4(0u));
                        if (rr_guides)
                            di_write_rr_guides_empty(pixel);
                        return false;
                    }
                    if (have_vp_m)
                        v.p = vp_m;
                    guide_w = g_tmp.w;
                    present = true;
                }
            }
            else
            {
                uvec4 w_tmp, g_tmp;
                if (!wf_primary_vertex_from_surf(pixel, surf, v, w_tmp, g_tmp))
                {
                    if (is_half_anchor)
                        imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, uvec4(0u));
                    if (rr_guides)
                        di_write_rr_guides_empty(pixel);
                    if (!spec_vis_mask)
                        return false;
                }
                else
                {
                    guide_w = g_tmp.w;
                    present = true;
                }
            }
        }
    }
    else if (in_bounds)
    {
        uvec4 words = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel);
        bool px_present = (words.y & LT2_INPUT_PRESENT) != 0u &&
            all(greaterThanEqual(pixel, pass.corners.xy)) &&
            all(lessThan(pixel, pass.corners.zw));
        if (!px_present)
        {
            imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], pixel, uvec4(0u));
            if (is_half_anchor)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, uvec4(0u));
            if (rr_guides)
                di_write_rr_guides_empty(pixel);
            if (!spec_vis_mask)
                return false;
        }
        else
        {
            uvec4 guide = lt2_fetch_uint(LT2_IMAGE_GUIDES, pixel);
            uint k_act = guide.z & 0x3fffu;
            bool hk_act = (guide.z & 0x8000u) != 0u && k_act != 0u;
            uint mat_act = hk_act ? (k_act - 1u) : LT2_MATERIALS_MOST;
            bool matte_bsp = !spec_vis_mask && use_grid && words.w == 0u && hk_act &&
                (guide.y & (1u << 30u)) != 0u && (guide.z & 0xFF000000u) == 0u &&
                pass.weather_params.z == 0.0 &&
                (mat_act >= LT2_MATERIALS_MOST ||
                 lt2_buffers[LT2_MATERIALS_BUFFER].words[mat_act * LT2_MATERIALS_WORDS] == 0u);
            if (matte_bsp)
            {
                uint mtag = (guide.z ^ (guide.z >> 7u)) & 0x1Fu;
                uint r8 = (guide.z >> 16u) & 0xFFu;
                uint ts = (words.y & LT2_INPUT_CARDS) != 0u ? 0x8000u : 0u;
                uint b16 = packSnorm4x8(vec4(unpackSnorm2x16(guide.x), 0.0, 0.0)) & 0xFFFFu;
                surf = uvec4(words.x, mtag | (r8 << 7u) | ts | (b16 << 16u), words.z, 0u);
                imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], pixel, surf);
                if (is_half_anchor)
                    imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, surf);
                float depth_m = uintBitsToFloat(words.z);
                float rough_m = float(r8) * (1.0 / 255.0);
                vec3 vp_m = vec3(0.0);
                bool have_vp_m = false;
                if (rr_guides)
                {
                    di_write_rr_guides_matte(pixel, surf, rough_m, depth_m, vp_m, have_vp_m);
                    wrote_rr = true;
                }
                uvec2 fast_res;
                if (di_try_static_fast_skip(pixel, surf, depth_m, rough_m, b16, count, total,
                        ver_cadence, checker, quad_di, vp_m, have_vp_m,
                        prev_cached, prev_ok_c, have_pr_c, prev_c, prev_hc, prev_surf_c, prev_res_c,
                        expected_c, fast_res))
                {
                    surf_out = surf;
                    res_out = fast_res;
                    return true;
                }
                vec3 ray_m = lt2_pixel_ray(pixel, 0u);
                v.p = have_vp_m ? vp_m : (pass.camera[0].xyz + ray_m * depth_m);
                v.v = -ray_m;
                v.face = lt2_unfold(unpackSnorm2x16(words.x));
                v.n = lt2_unfold(unpackSnorm2x16(guide.x));
                if (dot(v.n, v.n) < 0.5 || dot(v.n, v.face) < 0.0) v.n = v.face;
                float fv = dot(v.face, v.v);
                if (fv < 0.0) v.face = ts != 0u ? -v.face : normalize(v.face + v.v * (0.02 - fv));
                float nv = dot(v.n, v.v);
                if (nv <= 0.0) v.n = normalize(v.n + v.v * (0.02 - nv));
                if (dot(v.n, v.face) <= 0.0) v.n = v.face;
                v.owner = 0u;
                v.instance = 0xffffffffu;
                v.triangle = LT2_BAKE_NO_TRIANGLE;
                v.roughness = rough_m;
                v.f0 = vec3(0.0);
                v.f90 = vec3(0.0);
                v.diffuse = vec3(1.0);
                v.foliage = false;
                v.cone = vec2(0.0);
                guide_w = 0u;
                present = true;
            }
            else if (!wf_primary_vertex_from_words(pixel, words, guide, !use_grid, v))
            {
                imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], pixel, uvec4(0u));
                if (is_half_anchor)
                    imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, uvec4(0u));
                if (rr_guides)
                    di_write_rr_guides_empty(pixel);
                if (!spec_vis_mask)
                    return false;
            }
            else
            {
                surf = wf_surf_pack(words, guide, v);
                guide_w = guide.w;
                imageStore(lt2_uint_out[WF_IMG_DI_SURF_CURR], pixel, surf);
                if (is_half_anchor)
                    imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, surf);
                if ((surf.y & WF_SURF_FLAG_HAS_MAT) != 0u)
                    imageStore(lt2_uint_out[WF_IMG_PT_MAT], pixel, wf_pt_mat_pack(v, words, guide));
                present = true;
            }
        }
    }

    if (present)
    {
        surf_out = surf;
        // RIS, DLSS-RR guides, and final shading must all see the exact same quantized roughness.
        v.roughness = wf_surf_roughness(surf);
        if (rr_guides && !wrote_rr)
            di_write_rr_guides_full(pixel, v);
    }

    bool active_px = present && count > 0u && total > 0.0;
    bool use_bvh = use_grid && wf_lamp_bvh_ready(count);
    bool has_prev = false;
    bool gi_defer = false;
    ivec2 prev = ivec2(0);
    ivec2 prev_h = ivec2(0);
    uvec4 prev_surf = uvec4(0u);
    uvec2 prev_res = uvec2(WF_DI_PACK_NONE, 0u);
    float expected = 0.0;

    bool cam_still_p2 = active_px && v.owner == 0u && di_camera_still();
    bool got_prev_p2 = false;
    bool prev_surf_ok = false;
    if (active_px && (own.seed.w & WF_FLAG_DI_HISTORY) != 0u && pass.size.w == 0)
    {
        if (prev_cached)
        {
            prev = prev_c;
            prev_h = prev_hc;
            prev_surf = prev_surf_c;
            expected = expected_c;
            prev_surf_ok = prev_ok_c;
        }
        else
        {
            if (cam_still_p2)
            {
                prev = pixel;
                got_prev_p2 = true;
            }
            else
                got_prev_p2 = previous_pixel(pixel, v.p, v.owner, guide_w, prev);
            if (got_prev_p2)
            {
                float depth = uintBitsToFloat(surf.z);
                expected = (cam_still_p2 || lt2_first_person(v.owner)) ? depth : length(v.p - pass.previous[0].xyz);
                prev_surf_ok = di_fetch_prev_surf(surf, prev, expected, v.roughness, checker, quad_di, prev, prev_h, prev_surf);
            }
        }
    }
    if (prev_surf_ok)
    {
        prev_res = have_pr_c ? prev_res_c
            : lt2_fetch_uint(WF_IMG_DI_RES_PREV, quad_di ? prev_h : wf_di_coord(prev)).xy;
        uint cls = wf_di_rg32_cls(prev_res);
        uint index = wf_di_rg32_idx(prev_res);
        uint pr_m = wf_di_rg32_M(prev_res);
        has_prev = pr_m != 0u && (cls == WF_DI_CLASS_NONE ||
            (cls == WF_DI_CLASS_STATIC && index < count));
        if (!has_prev)
            prev_res = uvec2(WF_DI_PACK_NONE, 0u);
#ifdef PT_DI_HAS_VIS_MASK
        else if (spec_vis_mask && use_bvh && cls == WF_DI_CLASS_STATIC && (prev_res.y & 0xFFFFu) != 0u)
        {
            uint sid = wf_lamp_bvh_subtree(index);
            if (sid < 32u)
                atomicOr(s_tile_vis_mask.x, 1u << sid);
            else
                atomicOr(s_tile_vis_mask.y, 1u << (sid - 32u));
        }
#endif
        gi_defer = di_check_gi_defer(pixel, prev, prev_surf, expected, v.owner, has_prev ? pr_m : 0u, quad_di);
    }

#ifdef PT_DI_HAS_VIS_MASK
    if (spec_vis_mask)
        barrier();
#endif
    if (!active_px)
        return present;

#ifdef PT_DI_HAS_VIS_MASK
    uvec2 tile_vis = spec_vis_mask ? s_tile_vis_mask : uvec2(0u);
#else
    uvec2 tile_vis = uvec2(0u);
#endif
    uint prev_M_hint = has_prev ? wf_di_rg32_M(prev_res) : 0u;
    uint h = pcg4d(uvec4(uvec2(pixel), own.seed.x, 0x4449544du)).x;

    bool prev_same_px = all(equal(prev, pixel));
    bool prev_same_pose_px = prev_same_px && cam_still_p2;
    bool glossy_shifted = (surf.y & WF_SURF_FLAG_HAS_MAT) != 0u && v.roughness < 0.40 && !prev_same_px;
    vec3 prev_ray = vec3(0.0);
    vec3 prev_p_est = v.p;
    if (has_prev && !prev_same_pose_px)
    {
        prev_ray = wf_prev_pixel_ray(prev, prev_surf.w);
        prev_p_est = pass.previous[0].xyz + prev_ray * uintBitsToFloat(prev_surf.z);
    }
    bool prev_ver_compat = has_prev && (v.owner == 0u) &&
        di_prev_verified_compat(surf, prev_surf, v.p, v.face, v.n, v.roughness,
            expected, prev_p_est, prev_same_pose_px, quad_di);

    bool prev_empty_cell = has_prev && wf_di_rg32_cls(prev_res) == WF_DI_CLASS_NONE &&
        ((prev_res.y & WF_DI_PACK_EMPTY_CELL) != 0u);
    if (cam_still_p2 && prev_empty_cell && prev_ver_compat && !glossy_shifted &&
        (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 && ver_cadence)
    {
        uint next_m = min(prev_M_hint + 1u, 16u);
        res_out = uvec2(WF_DI_PACK_NONE,
            ((next_m & 0x1Fu) << 25u) | WF_DI_PACK_EMPTY_CELL | (gi_defer ? WF_DI_PACK_GI_DEFER : 0u));
        return true;
    }

    // Animated BSP emitters change L_e(u, v, t) every frame even on a stationary camera:
    // never skip fresh candidate sampling or target re-evaluation when carrying one.
    uint prev_payload_hint = wf_di_rg32_idx(prev_res);
    bool prev_lamp_animated = has_prev &&
        wf_di_rg32_cls(prev_res) == WF_DI_CLASS_STATIC &&
        prev_payload_hint < count &&
        (wf_lamp_word(LT2_BAKE_LAMPS_AT + prev_payload_hint * 16u + 3u) & LT2_BAKE_LAMP_ANIMATED) != 0u;

    // 8x8 tile-coherent 3-of-4 alternating fresh DI skip on converged verified static BSP
    // (prev_M >= 12), restricted to stationary camera so moving pixels always resample lamps
    // and re-evaluate W for their exact bump normal.
    bool fresh_skip = cam_still_p2 && prev_ver_compat && !glossy_shifted && !prev_lamp_animated &&
        (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
        prev_M_hint >= 12u &&
        (prev_res.y & WF_DI_PACK_VERIFIED) != 0u &&
        wf_di_rg32_cls(prev_res) == WF_DI_CLASS_STATIC &&
        ver_cadence;

    uint M_curr = fresh_skip ? 0u : 1u;
    float W_curr = 0.0;
    uint chosen_cls = WF_DI_CLASS_NONE;
    uint chosen_payload = 0u;
    uint chosen_u_pack = 0u;
    float chosen_target = 0.0;
    bool init_verified_clear = false;
    bool empty_static_cell = false;
    bool outdoor_sun_dom_out = false;

#ifdef WF_PROBE
    int static_draws = 0;
#endif

    if (!fresh_skip)
    {
        float w_sum = 0.0;
        WfUnifiedEval chosen_ev = wf_unified_eval_zero();

        uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u, near_at = 0u;
        bool near_from_grid = false;
        bool near = false;
        if (!spec_regir && !use_bvh && use_grid)
        {
            near = wf_grid_near_list(v.p + v.face * 0.15, count, near_at);
            near_from_grid = near;
        }
        if (!spec_regir && !use_bvh && !near && v.owner == 0u && !use_grid)
            near = wf_near_list(v.triangle, count, near_at);

        int draws = wf_di_static_draws((own.seed.w & WF_FLAG_PLAYABLE) != 0u, v.owner,
            v.roughness, wf_surf_roughness(prev_surf), prev_M_hint);
        uint regir_base = 0u;
        bool use_regir_cell = false;
        if (spec_regir && use_bvh && (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            vec2 u_jit = vec2(wf_random(h), wf_random(h));
            use_regir_cell = wf_regir_cell_lookup(v.p, v.face, u_jit, count, regir_base);
            if (use_regir_cell && ((lt2_buffers[WF_BUF_REGIR].words[regir_base] & 0xFFFFu) == 0xFFFFu))
            {
                empty_static_cell = true;
                draws = 0;
            }
        }
        if (!empty_static_cell && use_bvh && (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            // Gate outdoor_sun_dom STRICTLY on spec_has_sun so indoor BSPs whose map happens to
            // contain a sky-culled sun never drop to 1 draw. Skip the BVH test when converged
            // ReGIR matte BSP already runs draws == 1.
            bool bsp_stable = (v.owner == 0u &&
                abs(wf_surf_roughness(prev_surf) - v.roughness) <= 0.08);
            bool outdoor_sun_dom = false;
            if (spec_has_sun && lt2_sun_count() > 0 &&
                !(use_regir_cell && bsp_stable && prev_M_hint >= 8u && v.roughness >= 0.35))
            {
                Lt2Light s0 = lt2_sun(0);
                float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
                float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.03;
                if (sun_floor > 0.01)
                {
                    uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
                    outdoor_sun_dom = di_bvh_imp_below(root_idx, v.p, v.face, max(sun_floor, 0.02));
                    outdoor_sun_dom_out = outdoor_sun_dom;
                }
            }
            if (outdoor_sun_dom)
            {
                draws = 1;
                tile_vis = uvec2(0u);
            }
            else
            {
                if (use_regir_cell)
                {
                    // Unified ReGIR draw schedule: each ReGIR slot is an O(1) L2 scalar read,
                    // so draw 4 stratified slots out of 64 when converged (8 when cold) to
                    // eliminate near-fixture light dropout & fireflies while staying BVH-free.
                    draws = (bsp_stable && prev_M_hint >= 8u) ? 4 : 8;
                }
                else if (count > 512u)
                {
                    draws = (bsp_stable && prev_M_hint >= 12u) ? 2 :
                        ((bsp_stable && prev_M_hint >= 6u) ? 4 : 6);
                }
                else if (bsp_stable && prev_M_hint >= 8u)
                {
                    draws = min(draws, 2);
                }
            }
        }
#ifdef WF_PROBE
        static_draws = draws;
#endif
        vec2 u01 = wf_blue_pair01(pixel);
        float u0_bvh = u01.x;
        float u_ris = u01.y;
        bool fast_arvo = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && prev_M_hint >= 8u;
        uint regir_stride = use_regir_cell ? max(WF_REGIR_SLOTS / uint(draws), 1u) : 1u;
        uint regir_start = use_regir_cell ? (uint(u0_bvh * float(regir_stride)) & (regir_stride - 1u)) : 0u;
        for (int m = 0; m < draws; ++m)
        {
            uint k;
            float listed = 0.0;
            bool lookup = false;
            if (use_regir_cell)
            {
                uint rslot = (regir_start + uint(m) * regir_stride) & (WF_REGIR_SLOTS - 1u);
                uint rword = lt2_buffers[WF_BUF_REGIR].words[regir_base + rslot];
                uint rk = rword & 0xFFFFu;
                k = rk == 0xFFFFu ? LT2_BAKE_NO_LAMP : rk;
                listed = wf_unpack_e6m10(rword >> 16u);
            }
            else if (use_bvh)
            {
                float u_bvh = fract(u0_bvh + float(m) / float(draws));
                k = wf_lamp_bvh_draw_vis(v.p, v.face, true, tile_vis, u_bvh, listed);
            }
            else if (!spec_regir && near && m < draws - 1)
            {
                float u_near = m == 0 ? u0_bvh : wf_random(h);
                k = near_from_grid ? wf_grid_near_draw(near_at, u_near, listed) : wf_near_draw(near_at, u_near, listed);
            }
            else if (!spec_regir)
            {
                uint bucket = min(uint(wf_random(h) * float(count)), count - 1u);
                k = wf_random(h) < wf_lamp_float(alias_at + 2u * bucket) ? bucket :
                    wf_lamp_word(alias_at + 2u * bucket + 1u);
                lookup = near;
            }
            else
                k = LT2_BAKE_NO_LAMP;
            if (k >= count)
                continue;
            vec2 u_uv = floor(wf_random_pair(h) * 255.0 + 0.5) * (1.0 / 255.0);
            vec3 y;
            float density, bound, area_scale;
            bool is_still;
            vec3 f = pt_wf_lamp_draw_ex(k, v.p, v.n, v.face, u_uv, true, fast_arvo,
                y, density, bound, is_still, area_scale);
            if (!(density > 0.0) || !(wf_luminance(f) > 0.0))
                continue;
            vec3 to_l = y - v.p;
            float d2 = dot(to_l, to_l);
            if (!(d2 > 1.0e-12))
                continue;
            vec3 e = f * area_scale;
            float u_density = density * area_scale;
            vec3 l_dir = to_l * inversesqrt(d2);
            bool allow_spec = !pt_mirror(v) || is_still;
            float target = wf_unified_target(v, e, l_dir, allow_spec, false, WF_DI_CLASS_STATIC, is_still, false);
            if (!(target > 0.0) || isnan(target) || isinf(target))
                continue;
            float chance, share;
            if (spec_regir || use_bvh)
            {
                chance = listed;
                share = 1.0 / float(draws);
            }
            else
            {
                if (lookup)
                    listed = near_from_grid ? wf_grid_near_chance(near_at, k) : wf_near_chance(near_at, k);
                uint at = LT2_BAKE_LAMPS_AT + k * 16u;
                float powered = wf_lamp_float(at + 15u) / total;
                chance = wf_di_static_pdf(near, listed, powered);
                share = wf_di_static_share(near, draws, m);
            }
            float q = chance * u_density;
            float brdf_ratio = target / max(wf_luminance(e), 1.0e-12);
            // Physically sane playable ceiling matching lt2_pt_wf_di.comp (4*bound, 16.0).
            float max_w = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                ? min(4.0 * bound, 16.0)
                : (bound * min(brdf_ratio, 6.0)) / max(chance, 1.0e-6);
            float w = (q > 0.0) ? min(target / q, max_w) * share : 0.0;
            if (!(w > 0.0) || isinf(w) || isnan(w))
                continue;
            if (wf_di_offer_stbn(w, u_ris, w_sum))
            {
                chosen_cls = WF_DI_CLASS_STATIC;
                chosen_payload = k;
                chosen_u_pack = packUnorm2x16(u_uv);
                chosen_ev.y_or_dir = y;
                chosen_ev.target = target;
            }
        }

#ifdef WF_PROBE
        float static_sum = w_sum;
#endif
        WF_RECORD(pixel, 1u, vec4(static_sum, static_draws, 0.0, chosen_ev.target));
        chosen_target = chosen_ev.target;
        W_curr = (chosen_cls != WF_DI_CLASS_NONE && chosen_target > 0.0 && w_sum > 0.0)
            ? (w_sum / chosen_target) : 0.0;
        if (isnan(W_curr) || isinf(W_curr))
            W_curr = 0.0;
        // Outdoor sunlit sub-LSB static-lamp culling: on sunlit outdoor terrain (outdoor_sun_dom),
        // discard distant lamps whose unshadowed radiance is strictly sub-LSB (< 0.0015) so open
        // canyons never burn temporal/spatial ReSTIR DI + 100m shadow rays on invisible base lights.
        if (outdoor_sun_dom_out && chosen_cls != WF_DI_CLASS_NONE && (W_curr * chosen_target) < 0.0015)
        {
            chosen_cls = WF_DI_CLASS_NONE;
            W_curr = 0.0;
            chosen_target = 0.0;
            empty_static_cell = true;
        }
        if (empty_static_cell && (!has_prev || wf_di_rg32_cls(prev_res) == WF_DI_CLASS_NONE))
        {
            uint next_m = min(prev_M_hint + 1u, 16u);
            res_out = uvec2(WF_DI_PACK_NONE,
                ((next_m & 0x1Fu) << 25u) | WF_DI_PACK_EMPTY_CELL | (gi_defer ? WF_DI_PACK_GI_DEFER : 0u));
            return true;
        }
        if (has_prev && W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE &&
            (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            // Sub-LSB Russian Roulette only (matching lt2_pt_wf_di.comp:233): never cull
            // real secondary lights (e.g. floor sconces) at 35% of prev_est with 25x boosts.
            float est = W_curr * chosen_target;
            const float rr_cap = 0.0005;
            if (est < rr_cap)
            {
                float p_keep = clamp(est / rr_cap, 0.01, 1.0);
                if (wf_random(h) < p_keep)
                    W_curr /= p_keep;
                else
                    W_curr = 0.0;
            }
        }
        if (W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE)
        {
            init_verified_clear = prev_ver_compat && ((own.seed.w & WF_FLAG_PLAYABLE) != 0u) &&
                (prev_res.y & WF_DI_PACK_VERIFIED) != 0u &&
                chosen_cls == wf_di_rg32_cls(prev_res) && chosen_payload == wf_di_rg32_idx(prev_res) &&
                ver_cadence;
#ifdef WF_NEED_RAY_OPS
            // True RTXDI visibility reuse order (Bitterli 2020 Section 4.3): test the single
            // winning initial candidate's visibility BEFORE temporal merge so an occluded lamp
            // behind a wall or pillar can NEVER assassinate a valid M=16 visible temporal reservoir.
            // Passing candidates earn init_verified_clear=true so Stage 1C skips the redundant ray.
            if (!init_verified_clear && chosen_cls == WF_DI_CLASS_STATIC)
            {
                vec3 origin_v = wf_primary_origin_from_ray(v.p, v.v, uintBitsToFloat(surf.z), v.face, v.owner);
                vec3 to_v = chosen_ev.y_or_dir - origin_v;
                float d_v = length(to_v);
                if (d_v > 0.0)
                {
                    wf_ray_mask = wf_path_mask_fp(lt2_first_person(v.owner));
                    vec3 through_v = wf_visible(origin_v, to_v / d_v, d_v, vec2(0.0));
                    if (!(wf_luminance(through_v) > 0.0))
                    {
                        W_curr = 0.0;
                        chosen_cls = WF_DI_CLASS_NONE;
                        chosen_target = 0.0;
                    }
                    else if (through_v.r >= 0.999 && through_v.g >= 0.999 && through_v.b >= 0.999)
                        init_verified_clear = true;
                }
                else
                {
                    W_curr = 0.0;
                    chosen_cls = WF_DI_CLASS_NONE;
                    chosen_target = 0.0;
                }
            }
#endif
        }
    }

    // Temporal reuse via Bitterli 2022 Defensive Pairwise MIS (exact unit Jacobian in u_uv).
    bool verified_clear = init_verified_clear;
    if (has_prev)
    {
        uint prev_M = min(wf_di_rg32_M(prev_res), prev_lamp_animated ? 4u : 16u);
        uint prev_cls = wf_di_rg32_cls(prev_res);
        uint prev_payload = wf_di_rg32_idx(prev_res);
        float prev_W = wf_di_rg32_W(prev_res);
        uint prev_u_pack = wf_di_rg32_u16(prev_res);
        vec3 dcam_di = pass.camera[0].xyz - pass.previous[0].xyz;
        bool same_pose_di = !glossy_shifted && !prev_lamp_animated && v.owner == 0u && dot(dcam_di, dcam_di) < 1.0e-6 &&
            ((prev_same_px && all(equal(prev_surf, surf))) ||
             ((checker || quad_di) &&
              (quad_di ? all(equal(prev_h, half_px)) : (prev.y == pixel.y && abs(prev.x - pixel.x) <= 1)) &&
              prev_surf.w == 0u && prev_surf.x == surf.x &&
              ((prev_surf.y & 0xFFFFu) == (surf.y & 0xFFFFu)) &&
              ((prev_surf.y >> 16u) == (surf.y >> 16u) || dot(v.n, wf_unpack_bump16(prev_surf.y >> 16u)) > 0.995) &&
              abs(uintBitsToFloat(prev_surf.z) - uintBitsToFloat(surf.z)) <= 0.005 * uintBitsToFloat(surf.z)));

        // Algebraic zero-eval passthrough on fresh_skip static BSP when prev_W is finite and positive.
        if (fresh_skip && prev_cls == WF_DI_CLASS_STATIC &&
            prev_W > 0.0 && !isinf(prev_W) && !isnan(prev_W) &&
            wf_di_rg32_target(prev_res) > 0.0)
        {
            bool prev_verified = (prev_res.y & WF_DI_PACK_VERIFIED) != 0u;
            bool will_spatial = di_want_spatial(prev_M, v.roughness);
            bool out_verified = prev_verified && prev_ver_compat && ((own.seed.w & WF_FLAG_PLAYABLE) != 0u) &&
                !will_spatial && ver_cadence;
            WF_RECORD(pixel, 2u, vec4(prev_cls, prev_payload, prev_M, prev_W));
            uint out_y = (prev_res.y & ~(WF_DI_PACK_VERIFIED | WF_DI_PACK_GI_DEFER))
                | (out_verified ? WF_DI_PACK_VERIFIED : 0u)
                | (gi_defer ? WF_DI_PACK_GI_DEFER : 0u);
            res_out = uvec2(prev_res.x, out_y);
            return true;
        }

        float fM0 = float(M_curr);
        float fM1 = float(prev_M);
        float fMtot = fM0 + fM1;

        float w0 = 0.0;
        if (W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE && chosen_target > 0.0)
        {
            float p1_of_0 = 0.0;
            if (same_pose_di)
            {
                p1_of_0 = chosen_target;
            }
            else
            {
                PtVertex vp = v;
                vp.p = prev_p_est;
                vp.v = prev_same_pose_px ? v.v : -prev_ray;
                vec3 pface = lt2_unfold(unpackSnorm2x16(prev_surf.x));
                float pfv = dot(pface, vp.v);
                if (pfv < 0.0)
                    pface = wf_surf_two_sided(prev_surf) ? -pface : normalize(pface + vp.v * (0.02 - pfv));
                vec3 pn = wf_unpack_bump16(prev_surf.y >> 16u);
                float pnv = dot(pn, vp.v);
                if (pnv <= 0.0)
                    pn = normalize(pn + vp.v * (0.02 - pnv));
                if (dot(pn, pface) <= 0.0)
                    pn = pface;
                vp.face = pface;
                vp.n = pn;
                vp.roughness = wf_surf_roughness(prev_surf);

                WfUnifiedEval ev_prev_of_0;
                if (chosen_cls == WF_DI_CLASS_STATIC &&
                    wf_unified_eval_static(vp, chosen_payload, count,
                        unpackUnorm2x16(chosen_u_pack), ev_prev_of_0))
                    p1_of_0 = ev_prev_of_0.target;
            }
            float denom0 = fM0 * chosen_target + fM1 * p1_of_0;
            float pair0 = denom0 > 0.0 ? (fM0 * chosen_target / denom0) : 1.0;
            float m0 = (fM0 + fM1 * pair0) / fMtot;
            w0 = m0 * chosen_target * W_curr;
        }

        float w1 = 0.0;
        float prev_target_curr = 0.0;
        if (prev_cls == WF_DI_CLASS_STATIC && prev_W > 0.0 && !isinf(prev_W) && !isnan(prev_W))
        {
            float p1_self = wf_di_rg32_target(prev_res);
            if (same_pose_di && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && p1_self > 0.0)
            {
                // Static BSP, stationary camera, identical surface: target at current pixel equals
                // p1_self (skip full 64B lamp fetch + BRDF re-evaluation).
                prev_target_curr = p1_self;
                prev_W = min(prev_W, 16.0 / max(p1_self, 1.0e-6));
                float r1 = fM1 / fMtot;
                w1 = (r1 * r1) * p1_self * prev_W;
            }
            else
            {
                WfUnifiedEval prev_ev;
                vec2 prev_u = unpackUnorm2x16(prev_u_pack);
                if (wf_unified_eval_static(v, prev_payload, count, prev_u, prev_ev))
                {
                    prev_target_curr = prev_ev.target;
                    float pcap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                        ? min(4.0 * prev_ev.bound, 16.0)
                        : min(24.0 * prev_ev.bound, 48.0);
                    prev_W = min(prev_W, pcap / max(prev_ev.target, 1.0e-6));
                    float denom1 = fM0 * prev_ev.target + fM1 * p1_self;
                    float m1 = denom1 > 0.0 ? ((fM1 / fMtot) * (fM1 * p1_self / denom1)) : 0.0;
                    w1 = m1 * prev_ev.target * prev_W;
                }
            }
        }

        bool picked_prev = false;
        float comb_sum = w0 + w1;
        M_curr = min(M_curr + prev_M, 16u);
        if (comb_sum > 0.0 && !isinf(comb_sum) && !isnan(comb_sum))
        {
            if (w1 > 0.0 && (w0 <= 0.0 || wf_blue_scalar(pixel, 4u) * comb_sum < w1))
            {
                chosen_cls = prev_cls;
                chosen_payload = prev_payload;
                chosen_u_pack = prev_u_pack;
                chosen_target = prev_target_curr;
                picked_prev = true;
                verified_clear = false;
            }
            W_curr = (chosen_target > 0.0) ? (comb_sum / chosen_target) : 0.0;
        }
        else
        {
            W_curr = 0.0;
            if (fresh_skip)
                M_curr = 0u;
        }
        if (isnan(W_curr) || isinf(W_curr))
            W_curr = 0.0;

        if (picked_prev && W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE)
        {
            bool prev_verified = (prev_res.y & WF_DI_PACK_VERIFIED) != 0u;
            bool static_bsp = prev_verified && prev_ver_compat &&
                ((own.seed.w & WF_FLAG_PLAYABLE) != 0u);
            // Stage 1B only trusts own_verified_clear when chosen_src == 0 (own reservoir wins
            // spatial reuse); require prev_same_px so moving cameras re-verify carried lights
            // against newly crossed pillar edges with zero shadow lag.
            verified_clear = static_bsp && prev_same_px && ver_cadence;
        }
    }

    // Playable safety ceiling (16.0) — prevents multi-frame outlier spikes without darkening rooms.
    if (W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE && chosen_target > 0.0 &&
        (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        if (W_curr * chosen_target > 16.0)
            W_curr = 16.0 / chosen_target;
    }

    WF_RECORD(pixel, 2u, vec4(chosen_cls, chosen_payload, M_curr, W_curr));
    res_out = wf_di_pack_rg32(chosen_cls, chosen_payload, chosen_u_pack, W_curr, chosen_target,
        M_curr, verified_clear, gi_defer);
    if (chosen_cls == WF_DI_CLASS_NONE && (empty_static_cell || outdoor_sun_dom_out))
        res_out.y |= WF_DI_PACK_EMPTY_CELL;
    return true;
}

#endif // PT_DI_NEED_STAGE1A

#ifdef PT_DI_NEED_STAGE1B

void di_write_metadata_row(bool default_light, bool in_stripe, uvec2 swz_gid, bool spec_prim_rad)
{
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
    imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
    if (spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u)
        imageStore(lt2_uint_out[WF_IMG_PRIM_RAD], di_px, uvec4(0u));
    else
    {
        ivec2 offset = ivec2(pass.size.x, 0);
        imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel, vec4(0.0));
        imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel + offset,
            vec4(0.0, 0.0, 0.0, (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 0.0 : 1.0));
    }
}

// Geometric + plane compatibility test for a spatial neighbor BEFORE fetching its reservoir.
bool di_spatial_surf_ok(PtVertex v, uvec4 surf0, ivec2 q, uvec4 sn,
    out vec3 pq, out vec3 view_n, out float rough_n)
{
    pq = vec3(0.0);
    view_n = vec3(0.0);
    rough_n = wf_surf_roughness(sn);
    float depth0 = uintBitsToFloat(surf0.z);
    if (sn.z == 0u || !wf_di_surf_match(surf0, sn, depth0, v.roughness))
        return false;
    if (v.roughness < 0.35)
    {
        if (abs(rough_n - v.roughness) > 0.10)
            return false;
        if ((surf0.y >> 16u) != (sn.y >> 16u))
        {
            vec3 nb1 = lt2_unfold(unpackSnorm4x8(sn.y >> 16u).xy);
            if (dot(v.n, nb1) < mix(0.90, 0.65, v.roughness / 0.35))
                return false;
        }
    }
    vec3 ray_q = lt2_pixel_ray(q, sn.w);
    pq = pass.camera[0].xyz + ray_q * uintBitsToFloat(sn.z);
    view_n = -ray_q;
    return abs(dot(pq - v.p, v.face)) <= max(0.025, 0.006 * depth0);
}

// Unbiased 1-to-2-tap Bitterli 2022 Defensive Pairwise MIS step against geometrically matched neighbors.
void di_spatial_mis_2tap(PtVertex v, uint count,
    uint M0, bool valid0, uint cls0, uint idx0, uint u0_pack, float W0, float target0,
    int n_count, vec3 pq[2], vec3 view_n[2], uvec4 sn[2], float rough_n[2], uvec2 rn[2], inout uint h,
    inout uint M_out, inout uint chosen_cls, inout uint chosen_idx, inout uint chosen_u_pack,
    inout float chosen_target, inout int chosen_src, inout float W_final)
{
    uint Mn_arr[2];
    uint M_nbr_sum = 0u;
    uint M_add_sum = 0u;
    for (int i = 0; i < n_count; ++i)
    {
        uint mi = min(wf_di_rg32_M(rn[i]), 16u);
        Mn_arr[i] = mi;
        M_nbr_sum += mi;
        M_add_sum += min(mi, 4u);
    }
    if (M_nbr_sum == 0u)
        return;

    M_out = min(M0 + M_add_sum, 16u);
    float fM0 = float(M0);
    float fMnbr = float(M_nbr_sum);
    float fMtot = fM0 + fMnbr;
    float w_sum = 0.0;
    float m0_sum = fM0 / fMtot;
    float chosen_bound = 0.0;

    for (int i = 0; i < n_count; ++i)
    {
        if (Mn_arr[i] == 0u)
            continue;
        float fMi = float(Mn_arr[i]);
        if (valid0 && M0 > 0u && W0 > 0.0)
        {
            PtVertex vq = v;
            vec3 face_n = lt2_unfold(unpackSnorm2x16(sn[i].x));
            float fv_n = dot(face_n, view_n[i]);
            if (fv_n < 0.0)
                face_n = wf_surf_two_sided(sn[i]) ? -face_n : normalize(face_n + view_n[i] * (0.02 - fv_n));
            vec3 n_n = wf_unpack_bump16(sn[i].y >> 16u);
            float nv_n = dot(n_n, view_n[i]);
            if (nv_n <= 0.0)
                n_n = normalize(n_n + view_n[i] * (0.02 - nv_n));
            if (dot(n_n, face_n) <= 0.0)
                n_n = face_n;
            vq.p = pq[i];
            vq.v = view_n[i];
            vq.face = face_n;
            vq.n = n_n;
            vq.roughness = rough_n[i];

            float p_i_of_0 = 0.0;
            WfUnifiedEval ev_q_of_0;
            if (cls0 == WF_DI_CLASS_STATIC &&
                wf_unified_eval_static(vq, idx0, count, unpackUnorm2x16(u0_pack), ev_q_of_0))
                p_i_of_0 = ev_q_of_0.target;
            float denom0 = fM0 * target0 + fMnbr * p_i_of_0;
            m0_sum += (fMi / fMtot) * (denom0 > 0.0 ? (fM0 * target0 / denom0) : 1.0);
        }

        float Wn = wf_di_rg32_W(rn[i]);
        uint cls_n = wf_di_rg32_cls(rn[i]);
        uint idx_n = wf_di_rg32_idx(rn[i]);
        if (cls_n == WF_DI_CLASS_STATIC && Wn > 0.0)
        {
            uint rn_u16 = wf_di_rg32_u16(rn[i]);
            WfUnifiedEval ev_0_of_i;
            if (wf_unified_eval_static(v, idx_n, count, unpackUnorm2x16(rn_u16), ev_0_of_i))
            {
                float t_0_of_i = ev_0_of_i.target;
                float b_0_of_i = ev_0_of_i.bound;
                float ncap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                    ? min(4.0 * b_0_of_i, 16.0)
                    : min(24.0 * b_0_of_i, 48.0);
                float Wn_clamped = min(Wn, ncap / max(t_0_of_i, 1.0e-6));
                float p_i_self = wf_di_rg32_target(rn[i]);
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
    if (W_final > 0.0 && (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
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
                    float p_keep = clamp(ris_total / rr_ref, 0.35, 1.0);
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
    front_sun = v.foliage ? (fl >= 0.0) : (nl > 0.0 && fl > 0.0);
    bool back_sun = !front_sun && v.foliage;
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
        // Astra earth.comp:140 thin-blade chlorophyll backlit translucency + grazing fill
        vec3 fol_lobe = vec3(0.225) + max(nl, 0.0) * 0.85 + max(-nl, 0.0) * vec3(0.57, 0.85, 0.39);
        sd = sun_col * fol_lobe * pt_diffuse_share(v, front_sun ? l_dir : -l_dir);
    }
    else
    {
        sd = sun_col * nl * pt_diffuse_share(v, l_dir);
    }
    vec3 ss = (nl > 0.0 && fl > 0.0) ? (sun_col * nl * pt_specular(v, l_dir)) : vec3(0.0);
    sd_pk = wf_pack_rgb9e5(max(sd, vec3(0.0)));
    ss_pk = wf_pack_rgb9e5(max(ss, vec3(0.0)));
    if (sd_pk == 0u && ss_pk == 0u)
        return false;
    dir_pk = packSnorm2x16(wf_oct_encode(l_dir));
    return true;
}

// Stream unverified shadow rays (DI winner, sun, changing lights, flashlight) to
// lt2_pt_wf_di_vis.comp (Stage 1C) or write already-verified radiance directly.
// Stores the true unbiased W_final into WF_IMG_DI_RES_CURR (no 4*bound chop).
void di_emit_decoupled_vis(PtVertex v, vec3 origin, ivec2 pixel, ivec2 di_px, uvec2 swz_wg,
    uint count, uint chosen_cls, uint chosen_idx, uint chosen_u_pack, int chosen_src,
    float W_final, float static_di_est, uint M_out, uint di_hist_M, bool own_verified_clear,
    bool empty_cell, bool spec_has_sun, bool spec_prim_rad, bool spec_has_changing, out bool transient)
{
    transient = false;
    vec3 diffuse = vec3(0.0), specular = vec3(0.0);
    bool need_di_eval = chosen_src >= 0 && chosen_cls == WF_DI_CLASS_STATIC &&
        W_final > 0.0 && !isinf(W_final) && !isnan(W_final);
    bool di_skip_ray = (WF_DI_RETRACE == 0 && chosen_src == 0 && own_verified_clear);
    bool has_di_ray = false;

    uint sun_slots = 0u;
    float sun_lift_delta = 0.0;
    float back_lift_delta = 0.0;
    if (spec_has_sun)
    {
        int sun_count = lt2_sun_count();
        uint prev_vis = 272u + ((own.seed.x ^ 1u) & 1u) * 2u;
        // Only cull sun when NEITHER sky NOR direct sun was seen anywhere on the previous frame
        // (genuinely indoors); probe 1-in-8 rotating tiles so stepping out of shadow or turning
        // toward a sunlit cliff (e.g. a30 bridge overlook) detects sunlight immediately.
        bool indoor_cull_sun = (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
            pass.size.w == 0 && pass.history.x > 0.0 &&
            lt2_buffers[WF_BUF_COUNTS].words[prev_vis] == 0u &&
            lt2_buffers[WF_BUF_COUNTS].words[prev_vis + 1u] == 0u &&
            ((((swz_wg.x & 3u) + ((swz_wg.y & 1u) << 2u) + own.seed.x) & 7u) != 0u);
        if (sun_count > 0 && !indoor_cull_sun)
        {
            bool any_sun_facing = false;
            for (int s = 0; s < sun_count; ++s)
            {
                vec3 sax = normalize(lt2_sun(s).axis.xyz);
                if (dot(v.face, sax) > -0.15 || v.foliage)
                {
                    any_sun_facing = true;
                    break;
                }
            }
            if (any_sun_facing)
            {
                sun_slots = uint(min(sun_count, 2));
                float prim_lift = dot(origin - v.p, v.face);
                float cam_dist = length(pass.camera[0].xyz - v.p);
                // Rely on wf_primary_origin's camera-ray backoff plus a tiny <= 0.004 wu residual
                // along v.face so indoor-adjacent creases never punch into walls while preserving
                // non-negative terrain clearance on distant Bloodgulch slopes.
                float front_lift = lt2_first_person(v.owner)
                    ? prim_lift
                    : (prim_lift + min(v.owner == 0u ? (0.0005 + 1.0e-4 * cam_dist) : 0.002, 0.004));
                sun_lift_delta = max(front_lift - prim_lift, 0.0);
                float back_lift = (v.foliage && v.owner == 0u)
                    ? min(wf_lift(v.p), 0.0009 + 2.5e-5 * cam_dist)
                    : wf_lift(v.p);
                back_lift_delta = -back_lift - prim_lift;
            }
        }
    }

    uint my_flashlight = 0xffffffffu;
    uvec4 eval_rows = uvec4(0xffffffffu);
    uint eval_n = 0u, ris_slot = 4u, fl_slot = 4u;
    uvec4 ris_pack = uvec4(0u);
    bool ris_fp_self = false;
    bool has_instant_chg = false;
    if (spec_has_changing)
    {
        uvec3 chg_range_ex = lt2_lights_at_ex(v.p);
        if (chg_range_ex.y > 0u)
        {
            my_flashlight = lt2_changing_flashlight(chg_range_ex.xy);
            transient = wf_changing_select(v, origin, pixel, chg_range_ex, my_flashlight, static_di_est, di_hist_M,
                eval_rows, eval_n, ris_slot, fl_slot, ris_pack, ris_fp_self,
                diffuse, specular, has_instant_chg);
        }
    }

    bool prim_rad = spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u;
    // Fast path for sunlit outdoor matte pixels (empty_cell / no DI winner, no changing lights,
    // single sun, PRIM_RAD output): pre-lift origin and pack sun dir + diffuse rgb9e5 inline
    // into WF_BUF_RESULTS + WF_BUF_MODEL_META with n_vis == 0 sentinel, eliminating 100% of
    // WF_BUF_HITS writes/reads, words[280] atomics, and v.face oct encode/decode (48 B -> 24 B/px).
    bool inline_sun_job = false;
    bool cached_glossy_sun = false;
    uint sun0_dir_pk = 0u, sun0_sd_pk = 0u, sun0_ss_pk = 0u;
    float sun0_vtmax = 0.0;
    bool sun0_front = true;
    vec3 inline_sun_orig = origin;
    if (spec_has_sun && prim_rad && !need_di_eval && !has_instant_chg && eval_n == 0u && sun_slots == 1u)
    {
        if (di_eval_sun_ray(v, pixel, 0u, sun0_dir_pk, sun0_vtmax, sun0_sd_pk, sun0_ss_pk, sun0_front))
        {
            if (sun0_ss_pk == 0u)
            {
                inline_sun_job = true;
                inline_sun_orig = origin + v.face * (sun0_front ? sun_lift_delta : back_lift_delta);
                sun_slots = 0u;
            }
            else
            {
                cached_glossy_sun = true;
            }
        }
        else
        {
            sun_slots = 0u;
        }
    }

    bool need_di_cand = need_di_eval && !di_skip_ray;
    bool may_have_base_carry = ((need_di_eval && di_skip_ray) || has_instant_chg) &&
        (need_di_cand || sun_slots > 0u || eval_n > 0u);
    uint di_vis_ray_cap = ((own.wf.w & 0x80000000u) == 0u && own.wf.w > 0u) ? own.wf.w : own.wf.z;
    uint alloc_rays = min((need_di_cand ? 1u : 0u) + (may_have_base_carry ? 1u : 0u) + sun_slots + eval_n, 7u);
    uint sg_rays = subgroupAdd(alloc_rays);
    uint sg_ray_off = subgroupExclusiveAdd(alloc_rays);
    uint sg_ray_base = 0u;
    if (subgroupElect() && sg_rays > 0u)
        sg_ray_base = atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[280], sg_rays);
    sg_ray_base = subgroupBroadcastFirst(sg_ray_base);
    uint my_ray_base = sg_ray_base + sg_ray_off;
    uint n_vis = 0u;

    // 1. Persistent ReSTIR DI winner (true unbiased W_final stored in WF_IMG_DI_RES_CURR)
    if (need_di_eval)
    {
        WfUnifiedEval ev;
        vec3 diff_share, spec_brdf;
        if (wf_unified_eval_static_shaded(v, chosen_idx, count,
                unpackUnorm2x16(chosen_u_pack), ev, diff_share, spec_brdf))
        {
            if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && ev.target > 0.0)
                W_final = min(W_final, min(4.0 * ev.bound, 16.0) / max(ev.target, 1.0e-6));
            vec3 light_e = ev.e * W_final;
            vec3 ld = light_e * diff_share;
            vec3 ls = light_e * spec_brdf;
            if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.06)
            {
                float spec_cap;
                if (lt2_first_person(v.owner))
                {
                    spec_cap = clamp(2.0 * ev.bound, 0.08, 1.5);
                }
                else
                {
                    float ld_lum = wf_luminance(ld);
                    float rough_t = smoothstep(0.08, 0.30, v.roughness);
                    float graze_t = 1.0 - smoothstep(0.08, 0.32, max(dot(v.n, v.v), 0.0));
                    float graze_scale = mix(1.0, 0.62, graze_t * smoothstep(0.06, 0.16, v.roughness));
                    float ctx_cap = mix(2.0, 1.2, rough_t) * max(ev.bound, ld_lum * 2.2) * graze_scale;
                    spec_cap = clamp(ctx_cap, 0.05, mix(2.2, 1.25, rough_t) * graze_scale);
                }
                float ls_lum = wf_luminance(ls);
                if (ls_lum > spec_cap)
                    ls *= spec_cap / ls_lum;
            }
            if (di_skip_ray)
            {
                uvec2 packed_curr = wf_di_pack_rg32(chosen_cls, chosen_idx, chosen_u_pack,
                    W_final, ev.target, M_out, true, false);
                imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(packed_curr, 0u, 0u));
                // Subsample ReGIR visibility reinforcement to 1-in-8 pixels rotating per frame
                // (Stage 1C still records 100% of freshly traced rays; every 3m ReGIR cell still
                // receives hundreds of feedback votes per frame with 8x less atomic contention).
                if ((own.seed.w & (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS)) ==
                    (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS) &&
                    ((uint(pixel.x) + uint(pixel.y) * 3u + own.seed.x) & 7u) == 0u)
                {
                    uint lamp_count = lt2_buffers[WF_BUF_LAMP_GRID].words[1u];
                    if (lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
                        lt2_buffers[WF_BUF_LAMP_GRID].words[5u] != 0u &&
                        chosen_idx < lamp_count)
                    {
                        bool cell_ok;
                        uint cid = wf_regir_cell_id(origin, v.face, cell_ok);
                        if (cell_ok)
                        {
                            uint sid = wf_lamp_bvh_subtree(chosen_idx);
                            uint word_off = sid >> 5u;
                            uint bit = 1u << (sid & 31u);
                            uint vidx = cid * 4u + word_off;
                            if ((lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx] & bit) == 0u)
                                atomicOr(lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx], bit);
                        }
                    }
                }
                if (!any(isnan(ld)) && !any(isinf(ld)))
                    diffuse += max(ld, vec3(0.0));
                if (!any(isnan(ls)) && !any(isinf(ls)))
                    specular += max(ls, vec3(0.0));
            }
            else
            {
                vec3 to = ev.y_or_dir - origin;
                float d = length(to);
                if (d > 0.0 && (my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
                {
                    uvec2 packed_curr = wf_di_pack_rg32(chosen_cls, chosen_idx, chosen_u_pack,
                        W_final, ev.target, M_out, true, false);
                    uint hb = (my_ray_base + n_vis) * 6u;
                    lt2_buffers[WF_BUF_HITS].words[hb + 0u] = packSnorm2x16(wf_oct_encode(to / d));
                    lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(d);
                    lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(max(ld, vec3(0.0)));
                    lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(max(ls, vec3(0.0)));
                    lt2_buffers[WF_BUF_HITS].words[hb + 4u] = packed_curr.x;
                    lt2_buffers[WF_BUF_HITS].words[hb + 5u] = packed_curr.y;
                    n_vis++;
                    has_di_ray = true;
                }
                else
                {
                    imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
                }
            }
        }
        else
        {
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
        }
    }
    else
    {
        if (empty_cell)
        {
            uint m_keep = clamp(max(M_out, 1u), 1u, 16u);
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px,
                uvec4(WF_DI_PACK_NONE, ((m_keep & 0x1Fu) << 25u) | WF_DI_PACK_EMPTY_CELL, 0u, 0u));
        }
        else
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
    }

    // 2. Direct sun shadow rays
    if (spec_has_sun && sun_slots > 0u)
    {
        if (cached_glossy_sun)
        {
            if ((my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
            {
                uint hb = (my_ray_base + n_vis) * 6u;
                lt2_buffers[WF_BUF_HITS].words[hb + 0u] = sun0_dir_pk;
                lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(sun0_vtmax);
                lt2_buffers[WF_BUF_HITS].words[hb + 2u] = sun0_sd_pk;
                lt2_buffers[WF_BUF_HITS].words[hb + 3u] = sun0_ss_pk;
                lt2_buffers[WF_BUF_HITS].words[hb + 4u] = floatBitsToUint(sun0_front ? sun_lift_delta : back_lift_delta);
                lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 1u;
                n_vis++;
            }
        }
        else
        {
            for (uint s = 0u; s < sun_slots; ++s)
            {
                uint s_dir_pk, s_sd_pk, s_ss_pk;
                float s_vtmax;
                bool s_front;
                if (!di_eval_sun_ray(v, pixel, s, s_dir_pk, s_vtmax, s_sd_pk, s_ss_pk, s_front))
                    continue;
                if ((my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
                {
                    uint hb = (my_ray_base + n_vis) * 6u;
                    lt2_buffers[WF_BUF_HITS].words[hb + 0u] = s_dir_pk;
                    lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(s_vtmax);
                    lt2_buffers[WF_BUF_HITS].words[hb + 2u] = s_sd_pk;
                    lt2_buffers[WF_BUF_HITS].words[hb + 3u] = s_ss_pk;
                    lt2_buffers[WF_BUF_HITS].words[hb + 4u] = floatBitsToUint(s_front ? sun_lift_delta : back_lift_delta);
                    lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 1u;
                    n_vis++;
                }
            }
        }
    }

    // 3. Changing lights & flashlight
    if (spec_has_changing && eval_n > 0u)
    {
        for (uint k = 0u; k < eval_n; ++k)
        {
            uint row = (k == 0u) ? eval_rows.x : ((k == 1u) ? eval_rows.y : ((k == 2u) ? eval_rows.z : eval_rows.w));
            bool is_fl = (k == fl_slot);
            if (k == ris_slot)
            {
                if ((my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
                {
                    uint hb = (my_ray_base + n_vis) * 6u;
                    lt2_buffers[WF_BUF_HITS].words[hb + 0u] = ris_pack.x;
                    lt2_buffers[WF_BUF_HITS].words[hb + 1u] = ris_pack.y;
                    lt2_buffers[WF_BUF_HITS].words[hb + 2u] = ris_pack.z;
                    lt2_buffers[WF_BUF_HITS].words[hb + 3u] = ris_pack.w;
                    lt2_buffers[WF_BUF_HITS].words[hb + 4u] = (row & 0xFFFFu) | ((v.owner & 0xFFFFu) << 16u);
                    lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 2u | (ris_fp_self ? 4u : 0u);
                    n_vis++;
                }
                continue;
            }
            WfUnifiedEval light;
            vec3 cd, cs;
            if (!wf_unified_eval_changing(v, row, is_fl ? 0xffffffffu : my_flashlight,
                    wf_sample_pair(pixel, row + 256u), light, cd, cs))
                continue;
            if (!is_fl)
                transient = transient || (light.flags & WF_UEV_FLAG_TRANSIENT) != 0u;
            if (is_fl)
            {
                if (any(isnan(cd)) || any(isinf(cd))) cd = vec3(0.0);
                if (any(isnan(cs)) || any(isinf(cs))) cs = vec3(0.0);
                cd = max(cd, vec3(0.0));
                cs = max(cs, vec3(0.0));
            }
            else
            {
                di_soft_cap_chg(cd, cs);
            }
            vec3 to = light.y_or_dir - origin;
            float d = length(to);
            if (!(d > 0.0))
                continue;
            float reach = light.reach < 0.0 ? d : (d - light.reach);
            if (!(reach > 0.0))
            {
                diffuse += cd;
                specular += cs;
                continue;
            }
            if ((my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
            {
                uint hb = (my_ray_base + n_vis) * 6u;
                bool fp_self = (light.flags & WF_UEV_FLAG_FP_SELF) != 0u;
                lt2_buffers[WF_BUF_HITS].words[hb + 0u] = packSnorm2x16(wf_oct_encode(to / d));
                lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(reach);
                lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(cd);
                lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(cs);
                lt2_buffers[WF_BUF_HITS].words[hb + 4u] = (row & 0xFFFFu) | ((v.owner & 0xFFFFu) << 16u);
                lt2_buffers[WF_BUF_HITS].words[hb + 5u] = (is_fl ? 3u : 2u) | (fp_self ? 4u : 0u);
                n_vis++;
            }
        }
    }

    // Carry already-verified base radiance when sun/changing rays are queued so di_vis does 1 store.
    if (n_vis > 0u && any(greaterThan(diffuse + specular, vec3(0.0))) &&
        (my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
    {
        uint hb = (my_ray_base + n_vis) * 6u;
        lt2_buffers[WF_BUF_HITS].words[hb + 0u] = 0u;
        lt2_buffers[WF_BUF_HITS].words[hb + 1u] = 0u;
        lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(max(diffuse, vec3(0.0)));
        lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(max(specular, vec3(0.0)));
        lt2_buffers[WF_BUF_HITS].words[hb + 4u] = 0u;
        lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 0u;
        n_vis++;
    }

    bool emit_vis_job = inline_sun_job || (n_vis > 0u);
    uvec4 vis_ballot = subgroupBallot(emit_vis_job);
    uint sg_jobs = subgroupBallotBitCount(vis_ballot);
    uint sg_job_base = 0u;
    uint max_vis_jobs = own.wf.z >> 1u;
    if (subgroupElect() && sg_jobs > 0u)
    {
        sg_job_base = atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[279], sg_jobs);
        wf_indirect_update(276u, sg_job_base, min(sg_job_base + sg_jobs, max_vis_jobs));
    }
    sg_job_base = subgroupBroadcastFirst(sg_job_base);
    if (emit_vis_job)
    {
        uint job_id = sg_job_base + subgroupBallotExclusiveBitCount(vis_ballot);
        if (job_id < max_vis_jobs)
        {
            uint rbase = job_id * 4u;
            uint mbase = job_id * 2u;
            bool fp_px = lt2_first_person(v.owner);
            ivec2 out_px = prim_rad ? di_px : pixel;
            if (inline_sun_job)
            {
                // n_vis == 0 sentinel: inline single-sun matte job (pre-lifted origin, 0 WF_BUF_HITS traffic).
                uint px_meta = (uint(out_px.x) & 0x1FFFu) | ((uint(out_px.y) & 0x1FFFu) << 13u) |
                    (fp_px ? (1u << 26u) : 0u) | (1u << 27u);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 0u] = floatBitsToUint(inline_sun_orig.x);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 1u] = floatBitsToUint(inline_sun_orig.y);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 2u] = floatBitsToUint(inline_sun_orig.z);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 3u] = px_meta;
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 0u] = sun0_dir_pk;
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 1u] = sun0_sd_pk;
            }
            else
            {
                uint px_meta = (uint(out_px.x) & 0x1FFFu) | ((uint(out_px.y) & 0x1FFFu) << 13u) |
                    (fp_px ? (1u << 26u) : 0u) | (prim_rad ? (1u << 27u) : 0u) |
                    (has_di_ray ? (1u << 28u) : 0u) | ((n_vis & 0x7u) << 29u);
                uint r_u6 = uint(clamp(v.roughness, 0.0, 1.0) * 63.0 + 0.5) & 0x3Fu;
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 0u] = floatBitsToUint(origin.x);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 1u] = floatBitsToUint(origin.y);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 2u] = floatBitsToUint(origin.z);
                lt2_buffers[WF_BUF_RESULTS].words[rbase + 3u] = px_meta;
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 0u] =
                    (my_ray_base & 0x01FFFFFFu) | (r_u6 << 25u);
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 1u] = packSnorm2x16(wf_oct_encode(v.face));
            }
        }
    }
    else
    {
        if (any(isnan(diffuse)) || any(isinf(diffuse))) diffuse = vec3(0.0);
        if (any(isnan(specular)) || any(isinf(specular))) specular = vec3(0.0);
        diffuse = max(diffuse, vec3(0.0));
        specular = max(specular, vec3(0.0));
        if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            float d_lum = wf_luminance(diffuse);
            if (d_lum > 16.0)
            {
                float d_ex = d_lum - 16.0;
                diffuse *= (16.0 + d_ex / (1.0 + d_ex * (1.0 / 16.0))) / d_lum;
            }
            float s_knee = mix(12.0, 4.0, smoothstep(0.10, 0.35, v.roughness));
            float s_lum = wf_luminance(specular);
            if (s_lum > s_knee)
            {
                float s_ex = s_lum - s_knee;
                specular *= (s_knee + s_ex / (1.0 + s_ex / s_knee)) / s_lum;
            }
        }
        if (prim_rad)
        {
            imageStore(lt2_uint_out[WF_IMG_PRIM_RAD], di_px,
                uvec4(wf_pack_rgb9e5(diffuse), wf_pack_rgb9e5(specular), 0u, 0u));
        }
        else
        {
            float s_alpha = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? v.roughness : 1.0;
            ivec2 offset = ivec2(pass.size.x, 0);
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel, vec4(diffuse, 0.0));
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel + offset, vec4(specular, s_alpha));
        }
    }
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
    bool half_res_buf = (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    bool is_even_anchor = wf_gi_half_anchor(pixel);
    if (half_res_buf && !is_even_anchor && (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        pass.size.w == 0 && own.seed.y > 0u && restir_gi && !pure_mirror && !v.foliage &&
        (!glossy_surface || rough_spec_fold || (can_spec && (own.seed.w & WF_FLAG_RR) == 0u)))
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
        else if (can_spec || (own.seed.w & WF_FLAG_RR) != 0u)
            samples = (!integrated_tier && first_person && ((own.seed.w & WF_FLAG_RR) == 0u || v.roughness < 0.30)) ? 2u : 1u;
        else if (first_person)
            samples = pt_mirror(v) ? 2u : 3u;
        else if (v.roughness < 0.62)
        {
            if (f >= 0.2 || v.roughness < 0.25)
                samples = 2u;
        }
    }

    if (own.seed.y > 0u)
    {
        uint primary_paths = (own.seed.w & WF_FLAG_AUTO_SPP) != 0u ? samples : 1u;
        float base_chance = (!glossy_surface || rough_spec_fold) ? 0.0 : pure_mirror ? 1.0 : clamp(f, 0.15, 0.85);
        gi_eligible = restir_gi && !pure_mirror && !v.foliage;
        spec_eligible = can_spec;
        uint pixel_bits = (uint(pixel.x) & 0x3FFFu) | ((uint(pixel.y) & 0x3FFFu) << 14u) |
            (first_person ? WF_RAY_FLAG_FIRST_PERSON : 0u);
        bool had_glossy = false;
        bool had_diffuse = false;
        bool gi_half_mode = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
            gi_eligible && (half_res_buf || !first_person) && !pure_mirror && !v.foliage;
        bool my_gi_anchor = !gi_half_mode || is_even_anchor;
        bool spec_half_mode = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
            (own.seed.w & WF_FLAG_RR) == 0u && spec_eligible &&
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
            // On discrete RT GPUs under DLSS-RR, disable 2x1 bounce checkerboard so every pixel
            // emits an independent 1-spp bounce ray (no 2x1 horizontal firefly bars fed into DLSS 4.5).
            bool checker_eligible = !checker && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && pass.size.w == 0 &&
                samples == 1u && !first_person && !pure_mirror &&
                ((own.seed.w & WF_FLAG_RR) == 0u || integrated_tier) &&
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
                if (WF_GI_REFRESH != 0 && gi_eligible && !transient && samples == 1u && gi_defer_px)
                    continue;
                bool transmit = v.foliage && samples == 1u && wf_random(rh) < 0.35;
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
                    weight = v.diffuse * vec3(0.82, 1.15, 0.58) * pt_diffuse_share(v, -ray) / (1.0 - chance);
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
    else if (restir_gi && (((own.seed.w & WF_FLAG_HALF_RES_BUF) == 0u && first_person) || wf_gi_half_anchor(pixel)))
        imageStore(lt2_uint_out[WF_IMG_GI_INIT_POS], wf_res_coord(pixel), uvec4(0u));
}

void di_write_pmap_word(ivec2 pixel, bool saw_sky, bool skip_pmap, bool spec_prim_rad,
    uint first_ray, uint ray_count, uint samples, bool is_fp_pixel,
    bool gi_eligible, bool spec_eligible, bool rough_spec_fold, bool zero_spec_draw)
{
    WF_RECORD(pixel, 15u, vec4(ray_count, samples, gi_eligible, spec_eligible));
    if (!(spec_prim_rad &&
        (own.seed.w & (WF_FLAG_PRIM_RAD | WF_FLAG_HALF_RES_BUF | WF_FLAG_RR)) == (WF_FLAG_PRIM_RAD | WF_FLAG_HALF_RES_BUF) &&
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
