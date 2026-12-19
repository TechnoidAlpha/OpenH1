#ifndef PT_DI_STAGE1A_GLSL
#define PT_DI_STAGE1A_GLSL

// Canonical Wavefront PT Stage 1A (Unified ReSTIR DI Initial Candidate + Temporal Pairwise MIS)
// Shared by:
//   - lt2_pt_wf_di_unified.comp         (Ada/NVIDIA split Stage 1A; defines PT_DI_HAS_VIS_MASK)
//   - lt2_pt_wf_di_fused_decoupled.comp (RDNA 3.5 Wave32 fused Stage 1A+1B)
//
// Deliberately NOT included by lt2_pt_wf_di_shade_unified*.comp (Stage 1B) or
// lt2_pt_wf_bounce_raygen.comp (Stage 2A) so Ada Stage 1B VGPR allocation stays 100% locked.
//
// Wave 38A/39A fast paths shared across BOTH NVIDIA & AMD:
//   - Zero-cone-footprint single-rayQueryEXT 3-state visibility (lt2_ray_vis_blocks_3state)
//   - Exact convex-hull receiver-horizon culling BEFORE Arvo solid-angle sampling + hoisted hot_ok
//   - Fixed outdoor_sun_dom ReGIR fast path (restoring draws=1 + sub-LSB culling on sunlit terrain)
//   - Lean target+bound-only di_stage1a_eval_static_target + packed-normal di_stage1a_surf_match
//   - Identical (payload, u_pack) temporal MIS shortcut + Halton bump tolerance on same_pose_di

#ifdef WF_NEED_RAY_OPS
#include "lt2_ray_vis.glsl"
#endif

#ifndef PT_DI_IS_RR
#define PT_DI_IS_RR ((own.seed.w & WF_FLAG_RR) != 0u)
#endif
#ifndef PT_DI_RR_GUIDES_ALWAYS
#define PT_DI_RR_GUIDES_ALWAYS false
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

// Short-circuit identical face/bump packed words before calling lt2_unfold() (bit-exact with wf_di_surf_match).
bool di_stage1a_surf_match(uvec4 curr, uvec4 other, float expected_depth, float rough0)
{
    float other_depth = uintBitsToFloat(other.z);
    if (!(other_depth > 0.0) || isinf(other_depth) || isnan(other_depth))
        return false;
    if (curr.w != other.w || (curr.y & 0x7Fu) != (other.y & 0x7Fu))
        return false;
    if (curr.w == 0u)
    {
        if (abs(other_depth - expected_depth) > 0.05 * max(expected_depth, 0.001))
            return false;
    }
    else
    {
        float curr_depth = uintBitsToFloat(curr.z);
        if (min(abs(other_depth - expected_depth), abs(other_depth - curr_depth)) >
            max(0.05 * max(expected_depth, curr_depth), 0.04))
            return false;
    }
    if (curr.x != other.x)
    {
        vec3 n0 = lt2_unfold(unpackSnorm2x16(curr.x));
        vec3 n1 = lt2_unfold(unpackSnorm2x16(other.x));
        if (!(dot(n0, n1) > 0.9))
            return false;
    }
    if ((curr.y >> 16u) != (other.y >> 16u))
    {
        vec3 nb0 = lt2_unfold(unpackSnorm4x8(curr.y >> 16u).xy);
        vec3 nb1 = lt2_unfold(unpackSnorm4x8(other.y >> 16u).xy);
        return dot(nb0, nb1) >= (rough0 < 0.12 ? 0.55 : 0.35);
    }
    return true;
}

void di_write_rr_guides_empty(ivec2 pixel)
{
    // Sky/background pixels are noise-free analytical/pre-baked radiance, NOT roughness=0 mirrors.
    // Roughness=1.0 prevents DLSS-RR from running long-horizon mirror temporal accumulation on sky
    // pixels (which dragged transient plasma explosions/particles as vertical streaks across moons).
    imageStore(lt2_float_out[LT2_IMAGE_PT_RR_NORMAL], pixel, vec4(0.0, 0.0, 0.0, 1.0));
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
        bool use_half_prev = !PT_DI_IS_RR && (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u &&
            ((prev_in.y - pass.rectangle.y) & 1) == 0;
        int hy = (prev_in.y - pass.rectangle.y) >> 1;
        bool ok = false;
        if (pa.x >= pass.rectangle.x)
        {
            prev_surf = use_half_prev
                ? lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, ivec2((pa.x - pass.rectangle.x) >> 1, hy))
                : lt2_fetch_uint(WF_IMG_DI_SURF_PREV, pa);
            ok = di_stage1a_surf_match(surf, prev_surf, expected, rough);
        }
        if (!ok && pa.x != prev_in.x)
        {
            int ax = prev_in.x + (prev_in.x - pa.x);
            if (ax >= pass.rectangle.x && ax < pass.rectangle.z)
            {
                uvec4 as = use_half_prev
                    ? lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, ivec2((ax - pass.rectangle.x) >> 1, hy))
                    : lt2_fetch_uint(WF_IMG_DI_SURF_PREV, ivec2(ax, prev_in.y));
                if (di_stage1a_surf_match(surf, as, expected, rough))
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
    return di_stage1a_surf_match(surf, prev_surf, expected, rough);
}

bool di_check_gi_defer(ivec2 pixel, ivec2 prev_px, uvec4 prev_surf, float expected, uint owner,
    uint m_est, bool quad_di)
{
    if (!di_camera_still() || WF_GI_REFRESH == 0 || owner != 0u || prev_surf.w != 0u)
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

// Conservative top-2-level Light BVH upper bound on static-lamp irradiance at (p, face).
// Expanding past the root prevents canyon maps (e.g. Blood Gulch, where Red Base and
// Blue Base sit at opposite ends of the root bounding volume) from collapsing d_min to 0
// across sunlit open terrain, while remaining a strict conservative upper bound (never
// true near any real lamp cluster or inside bases).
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

// Fast initial static-lamp draw with hoisted hot_ok, exact convex-hull receiver-horizon culling
// BEFORE Arvo solid-angle sampling, zero-radiance early skip, and direct u_density (= drawn)
// algebra (cancelling density = drawn / area_scale with u_density = density * area_scale).
bool di_stage1a_lamp_draw(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi,
    bool fast_arvo, bool hot_ok, bool is_matte,
    out vec3 y, out float u_density, out float bound, out bool is_still,
    out vec3 e_out, out float e_lum_out)
{
    uint hat = LT2_HOT_LAMP_HEADER_WORDS + (k << 3u);
    vec3 p0;
    uint kind_word;
    if (hot_ok)
    {
        uvec4 hw0 = wf_hot_lamp_uvec4(hat);
        p0 = uintBitsToFloat(hw0.xyz);
        kind_word = hw0.w;
    }
    else
    {
        uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
        p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
        kind_word = wf_lamp_word(at + 3u);
    }
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    u_density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    e_out = vec3(0.0);
    e_lum_out = 0.0;

    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        bool use_hot_tri = hot_ok && ((kind & LT2_HOT_LAMP_FALLBACK_BIT) == 0u);
        vec3 e1, e2;
        uint col_pk = 0u;
        if (use_hot_tri)
        {
            uvec4 hw1 = wf_hot_lamp_uvec4(hat + 4u);
            col_pk = hw1.w;
            if (col_pk == 0u && (kind & LT2_BAKE_LAMP_ANIMATED) == 0u)
                return false;
            vec2 h0 = unpackHalf2x16(hw1.x);
            vec2 h1 = unpackHalf2x16(hw1.y);
            vec2 h2 = unpackHalf2x16(hw1.z);
            e1 = vec3(h0.x, h0.y, h1.x);
            e2 = vec3(h1.y, h2.x, h2.y);
        }
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            e1 = vec3(wf_lamp_float(at + 4u), wf_lamp_float(at + 5u), wf_lamp_float(at + 6u));
            e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        }
        vec3 rel = p - p0;
        // Exact convex-hull horizon test: if every corner of the triangle/quad is at or below
        // the receiver's geometric plane flat_n, skip cross/Arvo/trig completely (100% lossless).
        float h0 = -dot(flat_n, rel);
        float he1 = dot(flat_n, e1);
        float he2 = dot(flat_n, e2);
        float h_max = is_quad ? (h0 + max(0.0, he1) + max(0.0, he2)) : (h0 + max(0.0, max(he1, he2)));
        if (h_max <= 0.0)
            return false;

        vec3 facing = cross(e1, e2);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return false;
        float inv_f = inversesqrt(f2);
        float mag_f = f2 * inv_f;
        if (dot(facing, rel) < -1.0e-5 * mag_f)
            return false;
        float area = is_quad ? mag_f : (0.5 * mag_f);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return false;
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return false;
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return false;
        }
        vec3 mid = p0 + (e1 + e2) * (is_quad ? 0.5 : (1.0 / 3.0));
        float d2_mid = dot(mid - p, mid - p);
        float extent2;
        if (is_quad)
        {
            vec3 d0 = e1 + e2, d1 = e1 - e2;
            extent2 = max(dot(d0, d0), dot(d1, d1));
        }
        else
        {
            vec3 e3 = e2 - e1;
            extent2 = max(dot(e1, e1), max(dot(e2, e2), dot(e3, e3)));
        }
        float arvo_thresh = fast_arvo
            ? max(2.0 * max(area, 1.0e-6), 0.5 * extent2)
            : max(6.0 * max(area, 1.0e-6), 2.0 * extent2);
        float drawn = 1.0;
        float b1_tri = 0.0, b2_tri = 0.0;
        if (is_quad)
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_quad_draw(p0, e1, e2, area, p, xi, true);
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_triangle_draw(p0, e1, e2, area, p, xi, true);
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        if (!(drawn > 0.0))
            return false;
        float area_scale = max(area, 1.0e-12);
        u_density = drawn;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return false;
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return false;
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return false;
        y = wf_offset(y, normal);
        vec3 col;
        if (use_hot_tri)
            col = wf_unpack_rgb9e5(col_pk);
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        }
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
        float col_lum = wf_luminance(col);
        if (!(col_lum > 0.0))
            return false;
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        float inv_pi_d2 = 1.0 / (LT2_BAKE_PI * d2_eff);
        bound = col_lum * fixture_fade * min(1.0, area * inv_pi_d2);
        float geom = fixture_fade * emitting * lit * area_scale * inv_pi_d2;
        if (is_matte)
            e_lum_out = col_lum * geom;
        else
        {
            e_out = col * geom;
            e_lum_out = col_lum * geom;
        }
        return e_lum_out > 0.0;
    }

    uint index = hot_ok
        ? lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[hat + 4u]
        : wf_lamp_word(LT2_BAKE_LAMPS_AT + (k << 4u) + 4u);
    if (index >= lt2_still_count())
        return false;
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return false;
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    vec3 f = lt2_light_unshadowed(light, more, y, p, n, n);
    e_out = f;
    e_lum_out = wf_luminance(f);
    return e_lum_out > 0.0;
}

// Lean target+bound-only static lamp evaluator for temporal pairwise MIS (no WfUnifiedEval,
// no unused diff/spec outputs, hoisted hot_ok, matte short-circuit).
bool di_stage1a_eval_static_target(PtVertex v, uint k, uint lamp_count, vec2 u_uv,
    bool hot_ok, bool is_matte, out float target, out float bound)
{
    target = 0.0;
    bound = 0.0;
    if (k >= lamp_count)
        return false;

    uint hat = LT2_HOT_LAMP_HEADER_WORDS + (k << 3u);
    vec3 p0;
    uint kind_word;
    if (hot_ok)
    {
        uvec4 hw0 = wf_hot_lamp_uvec4(hat);
        p0 = uintBitsToFloat(hw0.xyz);
        kind_word = hw0.w;
    }
    else
    {
        uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
        p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
        kind_word = wf_lamp_word(at + 3u);
    }
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;

    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        bool use_hot_tri = hot_ok && ((kind & LT2_HOT_LAMP_FALLBACK_BIT) == 0u);
        vec3 e1, e2;
        uint col_pk = 0u;
        if (use_hot_tri)
        {
            uvec4 hw1 = wf_hot_lamp_uvec4(hat + 4u);
            col_pk = hw1.w;
            if (col_pk == 0u && (kind & LT2_BAKE_LAMP_ANIMATED) == 0u)
                return false;
            vec2 h0 = unpackHalf2x16(hw1.x);
            vec2 h1 = unpackHalf2x16(hw1.y);
            vec2 h2 = unpackHalf2x16(hw1.z);
            e1 = vec3(h0.x, h0.y, h1.x);
            e2 = vec3(h1.y, h2.x, h2.y);
        }
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            e1 = vec3(wf_lamp_float(at + 4u), wf_lamp_float(at + 5u), wf_lamp_float(at + 6u));
            e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        }
        vec3 rel = v.p - p0;
        float b1_tri = 0.0, b2_tri = 0.0;
        vec3 y;
        if (is_quad)
        {
            y = p0 + e1 * u_uv.x + e2 * u_uv.y;
        }
        else
        {
            float s = sqrt(u_uv.x);
            b1_tri = s * (1.0 - u_uv.y);
            b2_tri = s * u_uv.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        vec3 to = y - v.p;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-12) || dot(v.face, to) <= 0.0)
            return false;

        vec3 facing = cross(e1, e2);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return false;
        float inv_f = inversesqrt(f2);
        float mag_f = f2 * inv_f;
        if (dot(facing, rel) < -1.0e-5 * mag_f)
            return false;
        float area = is_quad ? mag_f : (0.5 * mag_f);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return false;
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return false;
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return false;
        }
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(v.face, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return false;
        float lit = mix(fl, max(dot(v.n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return false;
        vec3 col;
        if (use_hot_tri)
            col = wf_unpack_rgb9e5(col_pk);
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        }
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
        float col_lum = wf_luminance(col);
        if (!(col_lum > 0.0))
            return false;
        float area_scale = max(area, 1.0e-12);
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        float inv_pi_d2 = 1.0 / (LT2_BAKE_PI * d2_eff);
        bound = col_lum * fixture_fade * min(1.0, area * inv_pi_d2);
        float geom = fixture_fade * emitting * lit * area_scale * inv_pi_d2;
        if (is_matte)
        {
            target = col_lum * geom;
        }
        else
        {
            vec3 to_off = wf_offset(y, normal) - v.p;
            float d2_off = dot(to_off, to_off);
            if (!(d2_off > 1.0e-12))
                return false;
            vec3 l_dir = to_off * inversesqrt(d2_off);
            vec3 e = col * geom;
            bool allow_spec = !pt_mirror(v);
            target = wf_unified_target(v, e, l_dir, allow_spec, false, WF_DI_CLASS_STATIC, false, false);
        }
        return (target > 0.0) && !isnan(target) && !isinf(target);
    }

    uint index = hot_ok
        ? lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[hat + 4u]
        : wf_lamp_word(LT2_BAKE_LAMPS_AT + (k << 4u) + 4u);
    if (index >= lt2_still_count())
        return false;
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    vec3 y = lt2_light_point(light, more, light.position.xyz, v.p, u_uv);
    vec3 to = y - v.p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(v.face, to) <= 0.0)
        return false;
    vec3 f = lt2_light_unshadowed(light, more, y, v.p, v.n, v.n);
    float f_lum = wf_luminance(f);
    if (!(f_lum > 0.0))
        return false;
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    if (is_matte)
    {
        target = f_lum;
    }
    else
    {
        vec3 l_dir = to * inversesqrt(d2);
        target = wf_unified_target(v, f, l_dir, true, false, WF_DI_CLASS_STATIC, true, false);
    }
    return (target > 0.0) && !isnan(target) && !isinf(target);
}

// 2x1 checkerboard off-parity partner half-res anchor + DLSS-RR guides.
void di_unpack_checker_partner(uvec2 swz_gid, int px_y, int px_par, int y_limit,
    bool active_in_bounds, bool checker, bool quad_di, bool rr_guides)
{
    if (!checker || quad_di)
        return;
    ivec2 partner = ivec2(pass.rectangle.x + (int(swz_gid.x) << 1) + (px_par ^ 1), px_y);
    if (partner.x >= pass.rectangle.z || partner.y >= y_limit)
        return;
    bool partner_half = !PT_DI_IS_RR && !active_in_bounds && ((px_y - pass.rectangle.y) & 1) == 0 &&
        (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    ivec2 partner_hp = ivec2(int(swz_gid.x), (px_y - pass.rectangle.y) >> 1);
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
}

// Primary surface decode + DLSS-RR guides + initial ReSTIR DI + temporal pairwise MIS.
// Returns true for present geometry pixels (even if count == 0), false for sky / OOB.
// When spec_vis_mask is true (only possible with PT_DI_HAS_VIS_MASK), no thread returns
// early before the tile visibility barrier.
bool di_decode_and_temporal(ivec2 pixel, uvec2 swz_wg, bool in_bounds,
    bool checker, bool quad_di, bool use_grid,
    bool spec_rr_guides, bool spec_vis_mask, bool spec_regir, bool spec_has_sun,
    out uvec4 surf_out, out uvec2 res_out)
{
    surf_out = uvec4(0u);
    res_out = uvec2(0u);
    if (!spec_vis_mask && !in_bounds)
        return false;

    bool rr_guides = PT_DI_RR_GUIDES_ALWAYS || (spec_rr_guides && (own.seed.w & WF_FLAG_RR_GUIDES) != 0u);
    ivec2 half_px = (pixel - pass.rectangle.xy) >> 1;
    bool half_res_buf = !PT_DI_IS_RR && (own.seed.w & WF_FLAG_HALF_RES_BUF) != 0u;
    bool is_half_anchor = half_res_buf && (quad_di ||
        (((pixel.y - pass.rectangle.y) & 1) == 0 && (checker || ((pixel.x - pass.rectangle.x) & 1) == 0)));

    uvec4 surf = uvec4(0u);
    bool px_present = false;
    if (in_bounds)
    {
        surf = lt2_fetch_uint(WF_IMG_DI_SURF_CURR, pixel);
        px_present = surf.z != 0u &&
            all(greaterThanEqual(pixel, pass.corners.xy)) &&
            all(lessThan(pixel, pass.corners.zw));
        if (!px_present)
        {
            if (is_half_anchor)
                imageStore(lt2_uint_out[WF_IMG_HALF_SURF_CURR], half_px, uvec4(0u));
            if (rr_guides)
                di_write_rr_guides_empty(pixel);
            // Fast sky early-exit before touching LT2_BUFFER_LAMPS or cadence state.
            if (!spec_vis_mask)
                return false;
        }
    }

    // Break period-2 (checker_di) and period-4 (quad_di) parity lock with the 4-frame
    // tile verification cadence so every pixel refreshes on 1-of-4 of its active frames.
    uint cadence_step = quad_di ? (own.seed.x + (own.seed.x >> 2u))
        : (checker ? (own.seed.x + (own.seed.x >> 1u)) : own.seed.x);
    uint tile_phase = ((swz_wg.x & 1u) + ((swz_wg.y & 1u) << 1u)) + cadence_step;
    bool ver_cadence = (tile_phase & 3u) != 0u;

    uint count = wf_lamp_word(0u);
    float total = wf_lamp_float(2u);

    PtVertex v;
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

    if (px_present)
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

    bool cam_still_p2 = di_camera_still() && active_px && v.owner == 0u;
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
            bool got_prev_p2 = false;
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
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool is_matte = all(equal(max(v.f0, v.f90), vec3(0.0)));
    bool hot_ok = wf_hot_lamps_ready();

    bool prev_same_px = all(equal(prev, pixel));
    bool prev_same_pose_px = prev_same_px && cam_still_p2;
    bool glossy_shifted = (surf.y & WF_SURF_FLAG_HAS_MAT) != 0u && v.roughness < 0.40 && !prev_same_px;
    vec3 prev_ray = vec3(0.0);
    vec3 prev_p_est = v.p;
    bool have_prev_ray = prev_same_pose_px;
    bool need_ver_compat = has_prev && (v.owner == 0u) && playable && ver_cadence &&
        (cam_still_p2 || ((prev_res.y & WF_DI_PACK_VERIFIED) != 0u));
    if (need_ver_compat && !have_prev_ray)
    {
        prev_ray = wf_prev_pixel_ray(prev, prev_surf.w);
        prev_p_est = pass.previous[0].xyz + prev_ray * uintBitsToFloat(prev_surf.z);
        have_prev_ray = true;
    }
    bool prev_ver_compat = need_ver_compat &&
        di_prev_verified_compat(surf, prev_surf, v.p, v.face, v.n, v.roughness,
            expected, prev_p_est, prev_same_pose_px, quad_di);

    bool prev_empty_cell = has_prev && wf_di_rg32_cls(prev_res) == WF_DI_CLASS_NONE &&
        ((prev_res.y & WF_DI_PACK_EMPTY_CELL) != 0u);
    if (cam_still_p2 && prev_empty_cell && prev_ver_compat && !glossy_shifted &&
        playable && pass.size.w == 0 && ver_cadence)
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
        (wf_hot_lamp_kind(prev_payload_hint) & LT2_BAKE_LAMP_ANIMATED) != 0u;

    // 8x8 tile-coherent 3-of-4 alternating fresh DI skip on converged verified static BSP
    // (prev_M >= 12), restricted to stationary camera so moving pixels always resample lamps
    // and re-evaluate W for their exact bump normal.
    bool fresh_skip = cam_still_p2 && prev_ver_compat && !glossy_shifted && !prev_lamp_animated &&
        playable && pass.size.w == 0 &&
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
    float chosen_bound = 0.0;
    bool init_verified_clear = false;
    bool empty_static_cell = false;
    bool outdoor_sun_dom_out = false;

#ifdef WF_PROBE
    int static_draws = 0;
#endif

    if (!fresh_skip)
    {
        uint h = pcg4d(uvec4(uvec2(pixel), own.seed.x, 0x4449544du)).x;
        float w_sum = 0.0;
        vec3 chosen_y = vec3(0.0);

        int draws = wf_di_static_draws(playable, v.owner,
            v.roughness, wf_surf_roughness(prev_surf), prev_M_hint);
        uint regir_base = 0u;
        bool use_regir_cell = false;
        if (spec_regir && use_bvh && playable)
        {
            vec2 u_jit = vec2(wf_random(h), wf_random(h));
            use_regir_cell = wf_regir_cell_lookup(v.p, v.face, u_jit, count, regir_base);
            if (use_regir_cell && ((lt2_buffers[WF_BUF_REGIR].words[regir_base] & 0xFFFFu) == 0xFFFFu))
            {
                empty_static_cell = true;
                draws = 0;
            }
        }
        if (!empty_static_cell && use_bvh && playable)
        {
            bool bsp_stable = (v.owner == 0u &&
                abs(wf_surf_roughness(prev_surf) - v.roughness) <= 0.08);
            bool outdoor_sun_dom = false;
            // Wave 38A fix: always evaluate outdoor_sun_dom on spec_has_sun scenes (even when
            // ReGIR is active and converged!) so sunlit open terrain drops to 1 draw AND enables
            // sub-LSB (< 0.0015) culling + WF_DI_PACK_EMPTY_CELL (preventing 100m cross-map
            // shadow rays in di_unified / di_fused_decoupled / di_vis on b30 / bloodgulch).
            if (spec_has_sun && lt2_sun_count() > 0)
            {
                vec3 s0_col = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, 0), 0).rgb;
                vec3 s0_ax = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, 0), 0).xyz;
                float sn = max(dot(v.face, normalize(s0_ax)), 0.0);
                float sun_floor = wf_luminance(s0_col) * sn * 0.03;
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
                    // Keep power-of-2 stratified ReGIR draws (4:8 on lamp-dense interiors like c40's
                    // 2,548-lamp corridors so nearby strip lights aren't missed on ribbed walls;
                    // 2:4 on sparse maps with <= 256 lamps). Keep 8 draws on glossy lamp-dense
                    // surfaces (r < 0.35) so spherical ReGIR cells don't starve narrow GGX specular
                    // lobes next to multi-segment vertical strip lights.
                    bool glossy_dense = (count > 256u) && (surf.y & WF_SURF_FLAG_HAS_MAT) != 0u && v.roughness < 0.35;
                    draws = (bsp_stable && prev_M_hint >= 8u && !glossy_dense)
                        ? ((count > 256u) ? 4 : 2)
                        : ((count > 256u) ? 8 : 4);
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
        if (draws > 0)
        {
            vec2 u01 = wf_blue_pair01(pixel);
            float u0_bvh = u01.x;
            float u_ris = u01.y;
            float inv_draws = 1.0 / float(draws);
            bool fast_arvo = playable && prev_M_hint >= 8u;
            uint regir_stride = use_regir_cell ? max(WF_REGIR_SLOTS / uint(draws), 1u) : 1u;
            uint regir_start = use_regir_cell ? (uint(u0_bvh * float(regir_stride)) & (regir_stride - 1u)) : 0u;
            for (int m = 0; m < draws; ++m)
            {
                uint k;
                float chance = 0.0;
                if (use_regir_cell)
                {
                    uint rslot = (regir_start + uint(m) * regir_stride) & (WF_REGIR_SLOTS - 1u);
                    uint rword = lt2_buffers[WF_BUF_REGIR].words[regir_base + rslot];
                    uint rk = rword & 0xFFFFu;
                    k = rk == 0xFFFFu ? LT2_BAKE_NO_LAMP : rk;
                    chance = wf_unpack_e6m10(rword >> 16u);
                }
                else if (use_bvh)
                {
                    float u_bvh = fract(u0_bvh + float(m) * inv_draws);
                    k = wf_lamp_bvh_draw_vis(v.p, v.face, true, tile_vis, u_bvh, chance);
                }
                else if (!spec_regir)
                {
                    // Cold non-BVH fallback (HALO_PT_LAMP_BVH=0 or >16384 lamps): global Vose alias table.
                    uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u;
                    uint bucket = min(uint(wf_random(h) * float(count)), count - 1u);
                    k = wf_random(h) < wf_lamp_float(alias_at + 2u * bucket) ? bucket :
                        wf_lamp_word(alias_at + 2u * bucket + 1u);
                    if (k < count)
                        chance = wf_lamp_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
                }
                else
                    k = LT2_BAKE_NO_LAMP;
                if (k >= count || !(chance > 0.0))
                    continue;
                vec2 u_uv = floor(wf_random_pair(h) * 255.0 + 0.5) * (1.0 / 255.0);
                vec3 y, e_vec;
                float u_density, bound, e_lum;
                bool is_still;
                if (!di_stage1a_lamp_draw(k, v.p, v.n, v.face, u_uv, fast_arvo, hot_ok, is_matte,
                        y, u_density, bound, is_still, e_vec, e_lum))
                    continue;
                vec3 to_l = y - v.p;
                float d2 = dot(to_l, to_l);
                if (!(d2 > 1.0e-12))
                    continue;
                float target;
                if (is_matte)
                {
                    target = e_lum;
                }
                else
                {
                    vec3 l_dir = to_l * inversesqrt(d2);
                    bool allow_spec = !pt_mirror(v) || is_still;
                    target = wf_unified_target(v, e_vec, l_dir, allow_spec, false, WF_DI_CLASS_STATIC, is_still, false);
                }
                if (!(target > 0.0) || isnan(target) || isinf(target))
                    continue;
                float q = chance * u_density;
                // Physically sane playable ceiling matching lt2_pt_wf_di.comp (4*bound, 16.0).
                float max_w = playable
                    ? min(4.0 * bound, 16.0)
                    : (bound * min(target / max(e_lum, 1.0e-12), 6.0)) / max(chance, 1.0e-6);
                float w = (q > 0.0) ? min(target / q, max_w) * inv_draws : 0.0;
                if (!(w > 0.0) || isinf(w) || isnan(w))
                    continue;
                if (wf_di_offer_stbn(w, u_ris, w_sum))
                {
                    chosen_cls = WF_DI_CLASS_STATIC;
                    chosen_payload = k;
                    chosen_u_pack = packUnorm2x16(u_uv);
                    chosen_y = y;
                    chosen_target = target;
                    chosen_bound = bound;
                }
            }
        }

#ifdef WF_PROBE
        float static_sum = w_sum;
#endif
        WF_RECORD(pixel, 1u, vec4(static_sum, static_draws, 0.0, chosen_target));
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
        if (has_prev && W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE && playable)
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
            init_verified_clear = prev_ver_compat && playable &&
                (prev_res.y & WF_DI_PACK_VERIFIED) != 0u &&
                chosen_cls == wf_di_rg32_cls(prev_res) && chosen_payload == wf_di_rg32_idx(prev_res) &&
                ver_cadence;
#ifdef WF_NEED_RAY_OPS
            // True RTXDI visibility reuse order (Bitterli 2020 Section 4.3): test the single
            // winning initial candidate's visibility BEFORE temporal merge via single-rayQueryEXT
            // zero-cone-footprint 3-state traversal so occluded lamps behind walls never assassinate
            // a valid M=16 visible temporal reservoir. Clear hits earn init_verified_clear=true so
            // Stage 1C / inline vis skips the redundant ray; glass hits defer exact tinted tinting.
            if (!init_verified_clear && chosen_cls == WF_DI_CLASS_STATIC)
            {
                vec3 origin_v = wf_primary_origin_from_ray(v.p, v.v, uintBitsToFloat(surf.z), v.face, v.owner);
                vec3 to_v = chosen_y - origin_v;
                float d2_v = dot(to_v, to_v);
                if (d2_v > 0.0)
                {
                    float inv_dv = inversesqrt(d2_v);
                    wf_ray_mask = wf_path_mask_fp(lt2_first_person(v.owner));
                    uint vis3 = lt2_ray_vis_blocks_3state(origin_v, to_v * inv_dv, d2_v * inv_dv, wf_has_glass());
                    if (vis3 == LT2_RAY_VIS_OCCLUDED)
                    {
                        W_curr = 0.0;
                        chosen_cls = WF_DI_CLASS_NONE;
                        chosen_target = 0.0;
                    }
                    else if (vis3 == LT2_RAY_VIS_CLEAR)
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
        vec3 dmid_di = pass.camera[1].xyz - pass.previous[1].xyz;
        float curr_z_di = uintBitsToFloat(surf.z);
        float prev_z_di = uintBitsToFloat(prev_surf.z);
        bool same_pose_di = !glossy_shifted && !prev_lamp_animated && v.owner == 0u && dot(dcam_di, dcam_di) < 1.0e-6 &&
            ((prev_same_px && (all(equal(prev_surf, surf)) ||
              (dot(dmid_di, dmid_di) < 1.0e-5 &&
               ((surf.y & WF_SURF_FLAG_HAS_MAT) == 0u || v.roughness >= 0.40) &&
               prev_surf.w == 0u && prev_surf.x == surf.x &&
               ((prev_surf.y & 0xFFFFu) == (surf.y & 0xFFFFu)) &&
               ((prev_surf.y >> 16u) == (surf.y >> 16u) || dot(v.n, wf_unpack_bump16(prev_surf.y >> 16u)) > 0.998) &&
               abs(prev_z_di - curr_z_di) <= 0.002 * curr_z_di))) ||
             ((checker || quad_di) &&
              (quad_di ? all(equal(prev_h, half_px)) : (prev.y == pixel.y && abs(prev.x - pixel.x) <= 1)) &&
              prev_surf.w == 0u && prev_surf.x == surf.x &&
              ((prev_surf.y & 0xFFFFu) == (surf.y & 0xFFFFu)) &&
              ((prev_surf.y >> 16u) == (surf.y >> 16u) || dot(v.n, wf_unpack_bump16(prev_surf.y >> 16u)) > 0.995) &&
              abs(prev_z_di - curr_z_di) <= 0.005 * curr_z_di));

        // Algebraic zero-eval passthrough on fresh_skip static BSP when prev_W is finite and positive.
        if (fresh_skip && prev_cls == WF_DI_CLASS_STATIC &&
            prev_W > 0.0 && !isinf(prev_W) && !isnan(prev_W) &&
            wf_di_rg32_target(prev_res) > 0.0)
        {
            WF_RECORD(pixel, 2u, vec4(prev_cls, prev_payload, prev_M, prev_W));
            uint out_y = (prev_res.y & ~(WF_DI_PACK_VERIFIED | WF_DI_PACK_GI_DEFER))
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
                if (!have_prev_ray)
                {
                    prev_ray = wf_prev_pixel_ray(prev, prev_surf.w);
                    prev_p_est = pass.previous[0].xyz + prev_ray * prev_z_di;
                    have_prev_ray = true;
                }
                PtVertex vp = v;
                vp.p = prev_p_est;
                vp.v = prev_same_pose_px ? v.v : -prev_ray;
                vec3 pface = (prev_same_pose_px && prev_surf.x == surf.x) ? v.face : lt2_unfold(unpackSnorm2x16(prev_surf.x));
                float pfv = dot(pface, vp.v);
                if (pfv < 0.0)
                    pface = wf_surf_two_sided(prev_surf) ? -pface : normalize(pface + vp.v * (0.02 - pfv));
                vec3 pn = (prev_same_pose_px && (prev_surf.y >> 16u) == (surf.y >> 16u)) ? v.n : wf_unpack_bump16(prev_surf.y >> 16u);
                float pnv = dot(pn, vp.v);
                if (pnv <= 0.0)
                    pn = normalize(pn + vp.v * (0.02 - pnv));
                if (dot(pn, pface) <= 0.0)
                    pn = pface;
                vp.face = pface;
                vp.n = pn;
                vp.roughness = wf_surf_roughness(prev_surf);

                float unused_b0;
                if (chosen_cls == WF_DI_CLASS_STATIC)
                    di_stage1a_eval_static_target(vp, chosen_payload, count,
                        unpackUnorm2x16(chosen_u_pack), hot_ok, is_matte, p1_of_0, unused_b0);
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
            if (same_pose_di && playable && p1_self > 0.0)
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
                float prev_t, prev_b;
                bool ok_prev_eval;
                if (chosen_cls == WF_DI_CLASS_STATIC && prev_payload == chosen_payload &&
                    prev_u_pack == chosen_u_pack && chosen_target > 0.0)
                {
                    prev_t = chosen_target;
                    prev_b = chosen_bound;
                    ok_prev_eval = true;
                }
                else
                {
                    ok_prev_eval = di_stage1a_eval_static_target(v, prev_payload, count,
                        unpackUnorm2x16(prev_u_pack), hot_ok, is_matte, prev_t, prev_b);
                }
                if (ok_prev_eval)
                {
                    prev_target_curr = prev_t;
                    float pcap = playable
                        ? min(4.0 * prev_b, 16.0)
                        : min(24.0 * prev_b, 48.0);
                    prev_W = min(prev_W, pcap / max(prev_t, 1.0e-6));
                    float denom1 = fM0 * prev_t + fM1 * p1_self;
                    float m1 = denom1 > 0.0 ? ((fM1 / fMtot) * (fM1 * p1_self / denom1)) : 0.0;
                    w1 = m1 * prev_t * prev_W;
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
            bool static_bsp = prev_verified && prev_ver_compat && playable;
            // Stage 1B only trusts own_verified_clear when chosen_src == 0 (own reservoir wins
            // spatial reuse); require prev_same_px so moving cameras re-verify carried lights
            // against newly crossed pillar edges with zero shadow lag.
            verified_clear = static_bsp && prev_same_px && ver_cadence;
        }
    }

    // Playable safety ceiling (16.0) — prevents multi-frame outlier spikes without darkening rooms.
    if (W_curr > 0.0 && chosen_cls != WF_DI_CLASS_NONE && chosen_target > 0.0 && playable)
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

#endif // PT_DI_STAGE1A_GLSL
