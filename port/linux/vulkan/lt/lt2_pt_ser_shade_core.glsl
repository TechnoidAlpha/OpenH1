// LT2_PT_SER_SHADE_CORE.GLSL
//
// 3-Role Compile-Time Specialized Closest-Hit Shading Core for NVIDIA Hardware SER:
//   Role 0 (SER_DIFFUSE_ONLY = 1):
//     - lt2_pt_ser_bsp_diff.rchit   (SER_MODEL_HIT = 0)
//     - lt2_pt_ser_model_diff.rchit (SER_MODEL_HIT = 1)
//     Ultra-lean diffuse-GI Bounce-1 hit groups: strictly ReGIR -> Light BVH static lamps,
//     diffuse sun/changing, SHaRC, ReSTIR GI/PT init, optional zero-rchit B2_SHARC_ONLY handoff.
//     Zero specular/glossy BRDF, zero tangent/bitangent, zero terrain_pbr, zero relief POM,
//     zero inline rayQueryEXT bounce, zero media sun-shadow rayQueryEXT.
//
//   Role 1 (SER_DIFFUSE_ONLY = 0, SER_BOUNCE2_TERMINAL = 0):
//     - lt2_pt_ser_bsp.rchit        (SER_MODEL_HIT = 0)
//     - lt2_pt_ser_model.rchit      (SER_MODEL_HIT = 1)
//     Bounce-1 specular/glossy hit groups: Canonical PBR (PBR_EVAL_NO_TERRAIN + PBR_EVAL_NO_RELIEF,
//     keeps full normal maps), Kulla-Conty GGX energy compensation, ReGIR -> Light BVH static
//     lamps + sun/changing, SHaRC, smooth glossy (<0.22) & brushed conductor (<0.36) handoff to Phase 2 (Role 2).
//
//   Role 2 (SER_BOUNCE2_TERMINAL = 1):
//     - lt2_pt_ser_bsp_b2.rchit     (SER_MODEL_HIT = 0)
//     - lt2_pt_ser_model_b2.rchit   (SER_MODEL_HIT = 1)
//     Ultra-lean Terminal Bounce-2 & Water/Glass Reflection hit groups:
//     Canonical PBR (PBR_EVAL_NO_TERRAIN + PBR_EVAL_NO_RELIEF), SHaRC fast early-out BEFORE
//     shadow rays on diffuse/rough hits, otherwise ReGIR -> Light BVH static lamp + sun/changing
//     + emission + analytic media -> terminal return in payload.b2_origin / wf_result_add.
#extension GL_EXT_ray_tracing : require
#extension GL_KHR_shader_subgroup_basic : enable
#extension GL_KHR_shader_subgroup_ballot : enable
#extension GL_KHR_shader_subgroup_arithmetic : enable
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : enable

#ifndef SER_MODEL_HIT
#define SER_MODEL_HIT 0
#endif
#ifndef SER_DIFFUSE_ONLY
#define SER_DIFFUSE_ONLY 0
#endif
#ifndef SER_BOUNCE2_TERMINAL
#define SER_BOUNCE2_TERMINAL 0
#endif

#define LT2_RAYGEN 1
#define WF_HAVE_SUBGROUP_SHARC 1
#define WF_HAVE_FP16 1
#define LT2_OWN uvec4 seed; ivec4 full_corners; ivec4 read; uvec4 wf;
#include "lt2_common.glsl"
#include "lt2_material.glsl"
#include "lt2_lights.glsl"
#include "lt2_sky_tag.glsl"
#include "sky.glsl"
#include "lt2_pt_sharc.glsl"
#if !SER_MODEL_HIT
#define PBR_EVAL_BSP_ONLY
#define PBR_EVAL_NO_TERRAIN
#define PBR_EVAL_NO_RELIEF
#include "pt_eval_pbr.glsl"
#endif
#define WF_NEED_RAY_OPS
#define WF_NEED_LAMPS
#define WF_NEED_LIGHTS_DIRECT
#define WF_USE_SHARC
#define WF_SECONDARY_FAST_LAMP
#ifndef WF_SECONDARY_BUDGET
#define WF_SECONDARY_BUDGET 1
#endif
#include "lt2_pt_wf_common.glsl"
#include "lt2_ray_vis.glsl"
#include "lt2_pt_ser_payload.glsl"
#if SER_DIFFUSE_ONLY || SER_BOUNCE2_TERMINAL
#define LT2_MEDIA_NO_RAYQUERY
#endif
#include "lt2_pt_media.glsl"
#if SER_MODEL_HIT
vec3 unfold(vec2 e) { return lt2_unfold(e); }
void cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    wf_cone_footprint(d, wide, e1, e2, uv, dx, dy);
}
#include "material.glsl"
#define PBR_EVAL_MODEL_ONLY
#define PBR_EVAL_NO_SCENERY
#define PBR_EVAL_NO_RELIEF
#include "pt_eval_pbr.glsl"
#endif

// Configure canonical shared secondary-hit core for this SER role.
#define SEC_MODEL_HIT SER_MODEL_HIT
#define SEC_DIFFUSE_ONLY SER_DIFFUSE_ONLY
#define SEC_STATIC_ALLOW_NON_BVH 0
#define SEC_STATIC_REGIR_JITTER 0
#define SEC_STATIC_OUTDOOR_FLOOR 1
#if SER_DIFFUSE_ONLY
#define SEC_STATIC_VIS_MODE 1
#define SEC_SUN_VIS_MODE 1
#define SEC_CHANGING_M_MODE 2
#elif SER_BOUNCE2_TERMINAL
#define SEC_STATIC_VIS_MODE 2
#define SEC_SUN_VIS_MODE 2
#define SEC_CHANGING_M_MODE 2
#else
#define SEC_STATIC_VIS_MODE 0
#define SEC_SUN_VIS_MODE 0
#define SEC_CHANGING_M_MODE 1
#endif
#define SEC_SINGLE_LOOP_CHANGING 1
#define SEC_NEED_WF_PBR_SHADE 0
#include "lt2_pt_secondary_shade.glsl"

// Reuse SER_PAY_FLAG_B2_DELTA when SER_PAY_FLAG_B2_GLOSSY == 0u to mark a
// SHaRC/sky-only diffuse multi-bounce probe handled completely in .rgen (zero bounce-2 .rchit).
#define SER_PAY_FLAG_B2_SHARC_ONLY SER_PAY_FLAG_B2_DELTA

layout(constant_id = 1) const uint SER_SPEC_PT_STATS = 0u;

layout(location = 0) rayPayloadInEXT SerPayload payload;
hitAttributeEXT vec2 attribs;
layout(shaderRecordEXT) buffer SbtMesh
{
    uint mesh;
} sbt_data;

// Role-specialized participating media helper: diffuse bounce-1 (Role 0) and terminal bounce-2
// (Role 2) compile with LT2_MEDIA_NO_RAYQUERY and evaluate pure analytic atmospheric + planar
// fog transmittance & open-air in-scatter with ZERO rayQueryEXT code in SPIR-V; Role 1 keeps
// shadowed sun shafts only for crisp specular/mirror reflections (delta || cone.y < 0.09).
vec4 ser_media_eval_bounce(vec3 ro, vec3 rd, float hit_t, float jitter, bool sun_shaft_tap)
{
    if (hit_t < 2.0)
        return vec4(0.0, 0.0, 0.0, 1.0);
    PtMediaDesc md;
    if (!pt_media_load(md))
        return vec4(0.0, 0.0, 0.0, 1.0);
#if SER_DIFFUSE_ONLY || SER_BOUNCE2_TERMINAL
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
#else
    return pt_media_eval_segment(md, ro, rd, hit_t, sun_shaft_tap ? PT_MEDIA_FLAG_SUN_1TAP : 0u, jitter);
#endif
}

#if !SER_BOUNCE2_TERMINAL
float ser_sharc_b2_prob(bool playable, bool can_see_sky, bool do_sharc_acc, bool sharc_eligible,
    float mb_albedo, vec3 direct_irr, vec3 sharc_rad, float hit_t)
{
    if (mb_albedo < 0.02 || !(can_see_sky || do_sharc_acc))
        return 0.0;
    if (!playable)
        return 1.0;
    float b1_irr = max(wf_luminance(direct_irr), 0.0);
    if (can_see_sky && do_sharc_acc)
    {
        // Albedo-invariant variance-bounded RR for SHaRC-populating outdoor rays:
        // shadowed crevices/overhangs (b1_irr < 0.08) keep b2_p = 1.0 (zero RR variance/bias,
        // locks SHARC_STABLE cleanly), while sunlit terrain stays 0.25..0.35.
        vec3 sky_dc = textureSize(lt2_float[LT2_IMAGE_SKY], 0).x == 2 * SKY_SIZE
            ? max(texelFetch(lt2_float[LT2_IMAGE_SKY], ivec2(SKY_SIZE, SKY_SH_ROW), 0).rgb * 0.28209479, vec3(0.0))
            : vec3(0.0);
        float e_sky = max(wf_luminance(sky_dc), 0.12);
        float r_sky = e_sky / (b1_irr + e_sky);
        const float cv2 = 0.35 * 0.35;
        float p_var = 1.0 / (1.0 + cv2 / max(r_sky * r_sky, 1.0e-4));
        return (b1_irr < 0.08) ? 1.0 : clamp(max(p_var, mb_albedo * 0.55), 0.25, 1.0);
    }
    if (can_see_sky)
    {
        // Non-SHaRC outdoor rays: unbiased Russian Roulette weighted by albedo, direct-sun dominance,
        // and distance.
        float b1_direct_lum = wf_luminance(sharc_rad);
        float sun_damp = mix(1.0, 0.45, smoothstep(0.12, 0.65, b1_direct_lum));
        float dist_damp = mix(1.0, 0.65, smoothstep(8.0, 32.0, hit_t));
        float dyn_damp = sharc_eligible ? 1.0 : 0.50;
        float b2_p = clamp(mb_albedo * 1.15 * sun_damp * dist_damp * dyn_damp, 0.18, 0.70);
        // Bound mb_albedo / b2_p <= 1.82 so b_w never clips at vec3(2.0) (preserves exact unbiased energy).
        return max(b2_p, min(mb_albedo * 0.55, 0.70));
    }
    // Dark indoor alcoves (!can_see_sky && do_sharc_acc): lift b2_p floor when direct irradiance is tiny
    // so dark indoor corners lock SHARC_STABLE cleanly without bimodal RR dropouts.
    float b2_p = clamp(mb_albedo * 0.85, 0.18, 0.70);
    if (b1_irr < 0.05 && mb_albedo >= 0.05)
        b2_p = clamp(max(b2_p, 0.85), 0.18, 1.0);
    return b2_p;
}
#endif

// ============================================================================
// ROLE 0: SER_DIFFUSE_ONLY (Bounce-1 Diffuse-GI, Zero Specular, Zero Inline RT)
// ============================================================================
#if SER_DIFFUSE_ONLY

void sec_shade_vertex_diffuse(PtVertex v, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool sharc_eligible, float hit_t)
{
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);

    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 sharc_albedo = sec_sharc_albedo(v.diffuse, v.f0, v.roughness);

    bool paired = WF_SECONDARY_BUDGET != 0 && playable;
    int candidates = paired ? 2 : (playable && lt2_sun_count() > 0 ? 2 : 4);

    float t_share = sec_foliage_t_share(v);
    vec3 diffuse;
    sec_static_lamps(v, sharc_albedo, origin, h, candidates, paired, diffuse);
    if (t_share > 0.0)
        diffuse *= (1.0 - t_share);
    sec_direct_suns_and_changing(v, sharc_albedo, origin, h, diffuse);

    vec3 rad = sharc_albedo * diffuse;
    vec3 sharc_rad = rad;

    // Hand off sky + SHaRC multi-bounce probe to .rgen's hardware RT hObj2 (ZERO inline rayQueryEXT mb_ray in .rchit!).
    bool has_sky_scene = lt2_sky_tag_count() > 0u &&
        (lt2_buffers[WF_BUF_COUNTS].words[12] != 0u || !playable);
    bool can_see_sky = has_sky_scene && (v.foliage || v.face.z > -0.35);
    bool sharc_on = (own.seed.w & WF_FLAG_SHARC) != 0u;
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
    bool do_sharc_acc = sharc_eligible && sharc_on && all(greaterThan(out_rt, vec3(0.99)));
    float mb_albedo = max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b));
    float b2_p = ser_sharc_b2_prob(playable, can_see_sky, do_sharc_acc, sharc_eligible,
        mb_albedo, diffuse, sharc_rad, hit_t);
    bool want_b2 = b2_p >= 1.0 || (b2_p > 0.0 && wf_random(h) < b2_p);

    bool first_diffuse = (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    bool gi_cap = first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u;
    bool silent_sharc_refresh = !gi_cap && (payload.ser_flags & SER_PAY_FLAG_SHARC_REFRESH) != 0u;
    bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));

    vec4 media_b1 = silent_sharc_refresh
        ? vec4(0.0, 0.0, 0.0, 1.0)
        : ser_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h), false);

    if (want_b2)
    {
        bool fol_transmit;
        vec3 hemi_face, b_origin, b_ray;
        sec_sample_diffuse_bounce(v, origin, t_share, h, fol_transmit, hemi_face, b_origin, b_ray);
        vec3 dshare = pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray);
        float inv_b2_p = 1.0 / max(b2_p, 0.18);
        vec3 b_w = can_see_sky
            ? min(sharc_albedo * dshare * inv_b2_p, vec3(2.0))
            : min(sharc_albedo * dshare * inv_b2_p, vec3(1.5));

        if (dot(hemi_face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))) &&
            !any(isnan(b_w)) && !any(isinf(b_w)))
        {
            // Keep SHaRC strictly pre-media: when gi_cap packs media_b1.a into b2_thru,
            // skip SHaRC accumulation under significant fog attenuation.
            bool b2_sharc_acc = do_sharc_acc && (!gi_cap || media_b1.a > 0.95);
            vec3 leg1_rad = rad * media_b1.a + media_b1.rgb;
            if (gi_cap)
            {
                payload.wt_th = ser_pack_wt_th(out_rt * b_w * media_b1.a, out_rt * leg1_rad);
                payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(sharc_rad));
            }
            else if (silent_sharc_refresh)
            {
                if (!b2_sharc_acc)
                {
                    payload.ser_flags = 0u;
                    if (sharc_eligible && sharc_on)
                        sec_sharc_accumulate_clamped(v.p, v.face, pass.camera[0].xyz, sharc_rad);
                    return;
                }
                // Silent background refresh: .rgen already wrote warm cached_rad to WF_BUF_RESULTS.
                // Zero b2_thru so Phase-2 updates SHaRC via b2_aux without adding 1-SPP noise to the pixel.
                payload.wt_th = ser_pack_wt_th(vec3(0.0), b_w);
                payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(sharc_rad));
            }
            else
            {
                wf_result_add(ray_idx, out_pw * out_rt * leg1_rad);
                payload.wt_th = ser_pack_wt_th(out_pw * out_rt * b_w * media_b1.a, b2_sharc_acc ? b_w : vec3(0.0));
                if (b2_sharc_acc)
                    payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(sharc_rad));
            }
            payload.b2_origin = b_origin;
            payload.b2_dir_oct = packSnorm2x16(wf_oct_encode(b_ray));
            payload.cone_x = v.cone.x;
            payload.cone_y = wf_cone_spread(1.0 / LT2_BAKE_PI);
            payload.seed_h = h;
            uint x2_r8 = uint(clamp(round(v.roughness * 255.0), 0.0, 255.0));
            bool x2_glossy_flag = glossy_surface && v.roughness < 0.35;
            payload.ser_flags = SER_PAY_FLAG_BOUNCE2_NEXT |
                SER_PAY_FLAG_B2_SHARC_ONLY |
                (gi_cap ? SER_PAY_FLAG_B2_DEFER_INIT : 0u) |
                (b2_sharc_acc ? SER_PAY_FLAG_B2_SHARC_ACC : 0u) |
                (gi_cap && x2_glossy_flag ? SER_PAY_FLAG_X2_GLOSSY : 0u) |
                (gi_cap ? (x2_r8 << SER_PAY_X2_ROUGH_SHIFT) : 0u) |
                ((gi_cap || b2_sharc_acc) ? (wf_pack_bump16(v.face) << 16u) : 0u);
            return;
        }
    }

    payload.ser_flags = 0u;
    if (sharc_eligible && sharc_on)
        sec_sharc_accumulate_clamped(v.p, v.face, pass.camera[0].xyz, sharc_rad);
    if (silent_sharc_refresh)
        return;
    rad = rad * media_b1.a + media_b1.rgb;
    sec_store_terminal_result(v, ray_idx, packed_flags, hit_t, false, false, playable,
        glossy_surface, false, false, out_pw, out_rt, rad, sharc_rad);
}

#elif SER_BOUNCE2_TERMINAL

// ============================================================================
// ROLE 2: SER_BOUNCE2_TERMINAL (Ultra-Lean Terminal Bounce-2 & Water/Glass)
// ============================================================================
void sec_shade_vertex_b2_terminal(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool b2_can_sharc,
    float hit_t, float ray_cone_y, bool hit_is_nee_emitter)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    float em_w = sec_emission_weight(delta, specular_path, ray_cone_y, hit_is_nee_emitter);
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);

    float f0_peak = max(v.f0.r, max(v.f0.g, v.f0.b));
    bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    bool need_direct_spec = glossy_surface && v.roughness < 0.36 && f0_peak >= 0.15;

    // Fast SHaRC check FIRST: diffuse/rough terminal hits early-out immediately with ZERO shadow rays!
    vec3 cached2 = vec3(0.0);
    bool b2_sharc_hit = false;
    if (b2_can_sharc && !v.foliage && (own.seed.w & WF_FLAG_SHARC) != 0u && hit_t >= 0.06)
    {
        vec3 qp2 = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
        if (sharc_query(qp2, v.face, pass.camera[0].xyz, cached2) ||
            sharc_query_lod(v.p, v.face, pass.camera[0].xyz, 1, cached2))
        {
            b2_sharc_hit = true;
        }
    }

    vec3 rad;
    if (b2_sharc_hit && !need_direct_spec)
    {
        rad = vec3(em_h) + cached2;
    }
    else
    {
        vec3 origin = v.p + v.face * wf_lift(v.p);
        vec3 diffuse, specular;
        uint unused_winner;
        bool playable_bounce = playable && !delta;
        int candidates = playable_bounce ? 2 : 4;
        float t_share = sec_foliage_t_share(v);
        sec_static_lamps(v, origin, h, candidates, playable_bounce, false, diffuse, specular, unused_winner);
        if (t_share > 0.0)
            diffuse *= (1.0 - t_share);
        sec_direct_suns_and_changing(v, origin, specular_path, delta, ray_cone_y, h, diffuse, specular);

        if (b2_sharc_hit)
        {
            rad = vec3(em_h) + specular + cached2;
        }
        else
        {
            rad = vec3(em_h) + v.diffuse * diffuse + specular;
            if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
            {
                vec3 sharc_rad = sec_sharc_albedo(v.diffuse, v.f0, v.roughness) * diffuse;
                sec_sharc_accumulate_clamped(v.p, v.face, pass.camera[0].xyz, sharc_rad);
            }
        }
    }

    uint b2_sf = payload.ser_flags;
    bool b2_glossy = (b2_sf & SER_PAY_FLAG_B2_GLOSSY) != 0u;
    bool b2_defer_init = (b2_sf & SER_PAY_FLAG_B2_DEFER_INIT) != 0u;
    bool b2_sharc_acc = (b2_sf & SER_PAY_FLAG_B2_SHARC_ACC) != 0u;
    if ((b2_sf & LT2_SER_PAY_FLAG_NO_MEDIA) == 0u)
    {
        vec4 media_b2 = ser_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h), false);
        rad = rad * media_b2.a + media_b2.rgb;
    }
    vec3 rad_th = max(vec3(rt_h) * rad, vec3(0.0));
    if (any(isnan(rad_th)) || any(isinf(rad_th)))
        rad_th = vec3(0.0);
    if (!b2_defer_init)
    {
        float b2_cap = playable ? (b2_glossy ? 10.0 : 6.0) : 24.0;
        vec3 contrib = max(vec3(pw_h) * rad_th, vec3(0.0));
        if (any(isnan(contrib)) || any(isinf(contrib)))
            contrib = vec3(0.0);
        float c_lum = wf_luminance(contrib);
        if (c_lum > b2_cap)
            contrib *= b2_cap / c_lum;
        wf_result_add(ray_idx, contrib);
    }
    if (b2_defer_init || b2_sharc_acc)
        payload.b2_origin = vec3(wf_to_f16_rad(rad_th));
}

#else

// ============================================================================
// ROLE 1: Bounce-1 Specular/Glossy (Zero Inline rayQueryEXT, Zero is_bounce2)
// ============================================================================
#define SER_TRY_SHARC_EARLY_OUT_OR_RETURN(v_in, em_in, can_sharc_in, sharc_elig_in, delta_in, spec_cap_in, ray_px_in, dir_in, hit_t_in, cone_in, ray_idx_in, wf_in, tf_in, h_io) \
    if ((can_sharc_in) && !(sharc_elig_in) && !(delta_in) && !(v_in).foliage && (cone_in).y >= 0.036 && (v_in).roughness >= 0.45 && \
        max((v_in).f0.r, max((v_in).f0.g, (v_in).f0.b)) < 0.20 && all(lessThanEqual((em_in), vec3(0.0))) && \
        (own.seed.w & WF_FLAG_SHARC) != 0u) { \
        float _ser_csz = sharc_cell_size((v_in).p, pass.camera[0].xyz); \
        if ((hit_t_in) > 0.55 * _ser_csz && ((cone_in).x + 2.0 * (cone_in).y * (hit_t_in)) >= _ser_csz) { \
            vec3 _ser_qp = sharc_jitter_pos((v_in).p, (v_in).face, pass.camera[0].xyz, wf_random_pair(h_io)); \
            vec3 _ser_cr; \
            if (sharc_query_min(_ser_qp, (v_in).face, pass.camera[0].xyz, SHARC_MIN_SAMPLES, _ser_cr) || \
                sharc_query_min((v_in).p, (v_in).face, pass.camera[0].xyz, SHARC_MIN_SAMPLES, _ser_cr)) { \
                vec4 _ser_mc = ser_media_eval_bounce(gl_WorldRayOriginEXT, (dir_in), (hit_t_in), wf_random(h_io), (cone_in).y < 0.09); \
                _ser_cr = _ser_cr * _ser_mc.a + _ser_mc.rgb; \
                if (spec_cap_in) \
                    wf_spec_store_init((ray_px_in), (v_in).p, max((hit_t_in), 1.0e-4), (tf_in) * _ser_cr, (v_in).face); \
                else \
                    wf_result_add((ray_idx_in), (wf_in) * (tf_in) * _ser_cr); \
                return; \
            } \
        } \
    }

void sec_shade_vertex_b1_spec(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool b2_can_sharc,
    bool spec_capture, float hit_t, float ray_cone_y, bool hit_is_nee_emitter)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool full_ser_b2_on = (own.seed.w & SER_OWN_FLAG_BOUNCE2) != 0u;
    bool spec_mb_on = (own.seed.w & SER_OWN_FLAG_SPEC_MULTIBOUNCE) != 0u;
    float em_w = sec_emission_weight(delta, specular_path, ray_cone_y, hit_is_nee_emitter);
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);

    vec3 orig_f0 = v.f0;
    vec3 orig_f90 = v.f90;
    float f0_peak = max(orig_f0.r, max(orig_f0.g, orig_f0.b));
    bool glossy_surface = any(greaterThan(max(orig_f0, orig_f90), vec3(0.0)));
    bool pure_mirror = glossy_surface && all(equal(min(orig_f0, orig_f90), vec3(1.0)));
    float sec_nv = clamp(dot(v.n, v.v), 0.0, 1.0);
    sec_apply_kulla_conty(v, orig_f0, orig_f90, glossy_surface, pure_mirror, sec_nv);

    vec3 sec_fresnel = glossy_surface ? pt_fresnel(v, sec_nv) : vec3(0.0);
    float fresnel_peak = max(sec_fresnel.r, max(sec_fresnel.g, sec_fresnel.b));
    vec3 spec_thru_est = vec3(pw_h) * vec3(rt_h) * sec_fresnel;
    float spec_thru_peak = max(spec_thru_est.r, max(spec_thru_est.g, spec_thru_est.b));
    // Smooth glossy (<0.22) and crisp brushed conductors (f0 >= 0.30, <0.30 on specular paths,
    // tightly throughput-gated >= 0.045) hand off cleanly to coherent Hardware SER Phase 2 (Role 2
    // Terminal Bounce-2); rougher ceilings (>0.30) and matte walls pay 0 extra Bounce-2 rays.
    bool smooth_spec_b2 = spec_mb_on && glossy_surface &&
        ((v.roughness < 0.22 && fresnel_peak >= 0.04 && spec_thru_peak >= 0.022) ||
         (specular_path && f0_peak >= 0.30 && v.roughness < 0.30 && spec_thru_peak >= 0.045));

    bool is_glossy_conductor = (f0_peak >= 0.20 && v.roughness < 0.22) ||
        (f0_peak >= 0.30 && v.roughness < 0.30);
    if ((specular_path && is_glossy_conductor) || smooth_spec_b2)
        sharc_eligible = false;

    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    uint unused_winner;
    bool playable_bounce = playable && !delta;
    bool paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
    int candidates = paired ? 2 : (playable_bounce && lt2_sun_count() > 0 ? 2 : 4);
    float t_share = sec_foliage_t_share(v);
    sec_static_lamps(v, origin, h, candidates, paired, false, diffuse, specular, unused_winner);
    if (t_share > 0.0)
        diffuse *= (1.0 - t_share);
    sec_direct_suns_and_changing(v, origin, specular_path, delta, ray_cone_y, h, diffuse, specular);

    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    vec3 sharc_albedo = sec_sharc_albedo(v.diffuse, orig_f0, v.roughness);
    f16vec3 sharc_rad_h = wf_to_f16_rad(sharc_albedo * diffuse);

    float spec_e = max(fresnel_peak, max(v.f0.r, max(v.f0.g, v.f0.b)));
    float diff_e = max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b));
    bool want_spec_ser_b2 = smooth_spec_b2 && !full_ser_b2_on;
    bool want_ser_b2 = want_spec_ser_b2 || (full_ser_b2_on && (spec_e + diff_e) >= 0.005);
    float b2_peak = 0.0;

    if (want_spec_ser_b2 && b2_can_sharc && !v.foliage && diff_e >= 0.008 &&
        (own.seed.w & WF_FLAG_SHARC) != 0u && hit_t >= 0.06)
    {
        vec3 qp_d = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
        vec3 cached_d;
        if (sharc_query(qp_d, v.face, pass.camera[0].xyz, cached_d))
        {
            rad_h = wf_to_f16_rad(vec3(em_h) + specular + cached_d);
            sharc_rad_h = wf_to_f16_rad(cached_d);
        }
    }

    // Optional SHaRC/sky-only diffuse multi-bounce handoff when SPLIT_SBT=0 routes diffuse hits here.
    bool want_offload_mb = false;
    bool want_sky = false;
    float mb_p_used = 1.0;
    if (!want_ser_b2 && !specular_path && all(greaterThan(vec3(rt_h), vec3(0.99))))
    {
        bool has_sky_scene = lt2_sky_tag_count() > 0u && (lt2_buffers[WF_BUF_COUNTS].words[12] != 0u || !playable);
        want_sky = has_sky_scene && (v.foliage || v.face.z > -0.35);
        bool sharc_acc_ok = sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u;
        float mb_albedo = max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b));
        float mb_p = ser_sharc_b2_prob(playable, want_sky, sharc_acc_ok, sharc_eligible,
            mb_albedo, diffuse, vec3(sharc_rad_h), hit_t);
        mb_p_used = max(mb_p, 0.18);
        want_offload_mb = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);
    }

    if (want_ser_b2 || want_offload_mb)
    {
        float chance;
        bool glossy;
        if (want_spec_ser_b2)
        {
            chance = 1.0;
            glossy = true;
        }
        else if (want_ser_b2)
        {
            if (!glossy_surface || (!pure_mirror && v.roughness >= 0.85 && spec_e < 0.08))
            {
                chance = 0.0;
                glossy = false;
            }
            else if (pure_mirror)
            {
                chance = 1.0;
                glossy = true;
            }
            else
            {
                float spec_share = spec_e / max(spec_e + diff_e, 1.0e-4);
                chance = clamp(spec_share, 0.15, 0.90);
                glossy = wf_random(h) < chance;
            }
        }
        else
        {
            chance = 0.0;
            glossy = false;
        }
        bool term_delta = glossy && pt_mirror(v);
        bool fol_transmit = false;
        vec3 b_origin = want_spec_ser_b2
            ? (wf_offset(v.p, v.face) + v.face * (v.owner == 0u ? 0.0005 : 0.0012))
            : origin;
        vec3 hemi_face = v.face;
        vec3 b_ray, b_w = vec3(1.0);
        if (glossy)
        {
            sec_sample_glossy_bounce(v, term_delta, chance, h, b_ray, b_w);
        }
        else
        {
            sec_sample_diffuse_bounce(v, origin, t_share, h, fol_transmit, hemi_face, b_origin, b_ray);
            float diff_pdf = want_ser_b2 ? max(1.0 - chance, 0.08) : 1.0;
            b_w = v.diffuse * pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray) / diff_pdf;
        }

        vec3 handoff_w = b_w;
        bool ok_handoff = false;
        float inv_rr = 1.0;
        if (want_offload_mb)
        {
            vec3 dshare = pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray);
            handoff_w = want_sky
                ? min((sharc_albedo / mb_p_used) * dshare, vec3(2.0))
                : min((sharc_albedo / mb_p_used) * dshare, vec3(1.5));
            ok_handoff = dot(hemi_face, b_ray) > 0.0 && any(greaterThan(handoff_w, vec3(0.0))) &&
                !any(isnan(handoff_w)) && !any(isinf(handoff_w));
        }
        else if (dot(hemi_face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))) &&
            !any(isnan(b_w)) && !any(isinf(b_w)))
        {
            vec3 raw_thru = vec3(pw_h) * vec3(rt_h) * b_w;
            b2_peak = max(raw_thru.r, max(raw_thru.g, raw_thru.b));
            float b2_min = want_spec_ser_b2 ? 0.012 : 0.008;
            if (b2_peak >= b2_min && !isnan(b2_peak) && !isinf(b2_peak))
            {
                float p_rr = want_spec_ser_b2
                    ? clamp(b2_peak * 2.0, 0.20, 1.0)
                    : clamp(b2_peak, 0.15, 0.85);
                if (p_rr >= 1.0 || wf_random(h) < p_rr)
                {
                    inv_rr = 1.0 / p_rr;
                    ok_handoff = true;
                }
            }
        }
        if (ok_handoff)
        {
            float thru_cap = glossy ? 4.0 : 2.5;
            vec3 b2_thru = want_offload_mb ? (vec3(pw_h) * vec3(rt_h) * handoff_w)
                : min(vec3(pw_h) * vec3(rt_h) * handoff_w * inv_rr, vec3(thru_cap));
            vec3 b2_local_thru = want_offload_mb ? (vec3(rt_h) * handoff_w)
                : min(vec3(rt_h) * handoff_w * inv_rr, vec3(thru_cap));
            vec3 b2_sharc_w = want_offload_mb ? handoff_w : min(handoff_w * inv_rr, vec3(2.5));
            vec4 media_b1 = ser_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h),
                specular_path && (delta || ray_cone_y < 0.09));
            vec3 leg1_rad = vec3(rad_h) * media_b1.a + media_b1.rgb;
            b2_thru *= media_b1.a;
            b2_local_thru *= media_b1.a;
            bool first_diffuse = !specular_path && (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
            bool gi_cap = first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u;
            bool defer_init = gi_cap || spec_capture;
            bool silent_sharc_refresh = !defer_init && (payload.ser_flags & SER_PAY_FLAG_SHARC_REFRESH) != 0u;
            bool do_sharc_acc = ((want_offload_mb && sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u) ||
                (sharc_eligible && !glossy && (own.seed.w & WF_FLAG_SHARC) != 0u &&
                 all(greaterThan(vec3(rt_h), vec3(0.99))))) &&
                (!defer_init || media_b1.a > 0.95);
            if (defer_init)
            {
                if (spec_capture)
                {
                    ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
                    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], wf_res_coord(ray_pixel),
                        wf_res_pack_pos(vec4(v.p, max(hit_t, 1.0e-4)), v.face, 1u, v.roughness, true));
                }
                payload.wt_th = ser_pack_wt_th(b2_local_thru, vec3(rt_h) * leg1_rad);
                payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(vec3(rt_h) * vec3(sharc_rad_h)));
            }
            else if (silent_sharc_refresh)
            {
                if (!do_sharc_acc)
                {
                    payload.ser_flags = 0u;
                    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
                        sec_sharc_accumulate_clamped(v.p, v.face, pass.camera[0].xyz, vec3(sharc_rad_h));
                    return;
                }
                payload.wt_th = ser_pack_wt_th(vec3(0.0), b2_sharc_w);
                payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(vec3(sharc_rad_h)));
            }
            else
            {
                wf_result_add(ray_idx, vec3(pw_h) * vec3(rt_h) * leg1_rad);
                payload.wt_th = ser_pack_wt_th(b2_thru, do_sharc_acc ? b2_sharc_w : vec3(0.0));
                if (do_sharc_acc)
                    payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(vec3(sharc_rad_h)));
            }
            payload.b2_origin = b_origin;
            payload.b2_dir_oct = packSnorm2x16(wf_oct_encode(b_ray));
            payload.cone_x = v.cone.x;
            payload.cone_y = want_offload_mb ? wf_cone_spread(1.0 / LT2_BAKE_PI)
                : (term_delta ? (ray_cone_y * 1.5)
                    : max(glossy ? (v.roughness * v.roughness) : wf_cone_spread(1.0 / LT2_BAKE_PI),
                        ray_cone_y * 1.5));
            payload.seed_h = h;
            uint x2_r8 = uint(clamp(round(v.roughness * 255.0), 0.0, 255.0));
            bool x2_glossy_flag = glossy_surface && v.roughness < 0.35;
            payload.ser_flags = SER_PAY_FLAG_BOUNCE2_NEXT |
                (want_offload_mb ? SER_PAY_FLAG_B2_SHARC_ONLY
                    : ((glossy ? SER_PAY_FLAG_B2_GLOSSY : 0u) | (term_delta ? SER_PAY_FLAG_B2_DELTA : 0u))) |
                (defer_init ? SER_PAY_FLAG_B2_DEFER_INIT : 0u) |
                (do_sharc_acc ? SER_PAY_FLAG_B2_SHARC_ACC : 0u) |
                (defer_init && x2_glossy_flag ? SER_PAY_FLAG_X2_GLOSSY : 0u) |
                (defer_init ? (x2_r8 << SER_PAY_X2_ROUGH_SHIFT) : 0u) |
                ((defer_init || do_sharc_acc) ? (wf_pack_bump16(v.face) << 16u) : 0u);
            return;
        }
    }

    vec3 rad = vec3(rad_h);
    vec3 sharc_rad = vec3(sharc_rad_h);
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
    bool silent_sharc_refresh = (payload.ser_flags & SER_PAY_FLAG_SHARC_REFRESH) != 0u;
    payload.ser_flags = 0u;
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        if (!want_ser_b2 || b2_peak < 0.008)
            sec_sharc_accumulate_clamped(v.p, v.face, pass.camera[0].xyz, sharc_rad);
    }
    if (silent_sharc_refresh)
        return;
    {
        vec4 media_b1 = ser_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h),
            specular_path && (delta || ray_cone_y < 0.09));
        rad = rad * media_b1.a + media_b1.rgb;
        sharc_rad = sharc_rad * media_b1.a + media_b1.rgb;
    }
    sec_store_terminal_result(v, ray_idx, packed_flags, hit_t, specular_path, spec_capture, playable,
        glossy_surface, false, false, out_pw, out_rt, rad, sharc_rad);
}

#endif // SER_DIFFUSE_ONLY / SER_BOUNCE2_TERMINAL

void main()
{
    if (SER_SPEC_PT_STATS != 0u)
    {
#if SER_DIFFUSE_ONLY
        WF_STAT_INC(WF_STAT_B1_DIFF_RCHIT, true);
#elif SER_BOUNCE2_TERMINAL
        WF_STAT_INC(WF_STAT_B2_RCHIT, true);
#else
        WF_STAT_INC(WF_STAT_B1_SPEC_RCHIT, true);
#endif
    }

    uint ray_idx = payload.ray_idx;
    uint packed_flags = payload.packed_flags;
    uint h = payload.seed_h;
    vec3 weight_f, through_f;
    ser_unpack_wt_th(payload.wt_th, weight_f, through_f);
    vec2 cone = vec2(payload.cone_x, payload.cone_y);
    vec3 dir = gl_WorldRayDirectionEXT;
    float hit_t = gl_HitTEXT;
    vec2 h_bary = attribs;
    wf_ray_mask = wf_path_mask_fp((packed_flags & WF_RAY_FLAG_FIRST_PERSON) != 0u);

#if !SER_DIFFUSE_ONLY
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool delta = specular_path && (packed_flags & WF_RAY_FLAG_DELTA) != 0u;
#if !SER_BOUNCE2_TERMINAL
    bool spec_capture = wf_spec_capture(packed_flags, cone.y);
    ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
#endif
#endif

    PtVertex v;
    PbrSurface surf;
    uint material;
    float wide;
#if !SER_MODEL_HIT
    uint mesh = sbt_data.mesh & (HIT_MESHES - 1u);
#if SER_DIFFUSE_ONLY
    SEC_BUILD_BSP_VERTEX_OR_RETURN(mesh, uint(gl_PrimitiveID), gl_GeometryIndexEXT, uint(gl_InstanceID),
        h_bary, gl_WorldRayOriginEXT, dir, hit_t, cone, false, false, false,
        v, surf, material, wide);
    sec_shade_vertex_diffuse(v, weight_f, through_f, ray_idx, packed_flags, h, true, hit_t);
#else
    bool need_tbn = specular_path && (delta || cone.y < 0.16);
    SEC_BUILD_BSP_VERTEX_OR_RETURN(mesh, uint(gl_PrimitiveID), gl_GeometryIndexEXT, uint(gl_InstanceID),
        h_bary, gl_WorldRayOriginEXT, dir, hit_t, cone, specular_path, need_tbn, true,
        v, surf, material, wide);
    bool can_sharc = true;
#endif
#else
    Committed c;
    c.t = hit_t;
    c.custom = gl_InstanceCustomIndexEXT;
    c.geometry = gl_GeometryIndexEXT;
    c.sbt = sbt_data.mesh;
    c.primitive = uint(gl_PrimitiveID);
    c.instance = uint(gl_InstanceID);
    c.barycentrics = h_bary;
    c.to_world = gl_ObjectToWorldEXT;
    bool is_still_scenery;
#if SER_DIFFUSE_ONLY
    SEC_BUILD_MODEL_VERTEX_OR_RETURN(c, gl_WorldRayOriginEXT, dir, hit_t, cone, false,
        v, surf, material, wide, is_still_scenery);
    sec_shade_vertex_diffuse(v, weight_f, through_f, ray_idx, packed_flags, h, is_still_scenery, hit_t);
#else
    SEC_BUILD_MODEL_VERTEX_OR_RETURN(c, gl_WorldRayOriginEXT, dir, hit_t, cone, specular_path,
        v, surf, material, wide, is_still_scenery);
    bool can_sharc = is_still_scenery;
#endif
#endif

#if !SER_DIFFUSE_ONLY
    bool sharc_eligible = can_sharc && (!specular_path || (!delta && cone.y >= 0.20));
#if SER_BOUNCE2_TERMINAL
    sec_shade_vertex_b2_terminal(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, can_sharc, hit_t, cone.y,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#else
    SER_TRY_SHARC_EARLY_OUT_OR_RETURN(v, surf.emission, can_sharc, sharc_eligible, delta, spec_capture,
        ray_pixel, dir, hit_t, cone, ray_idx, weight_f, through_f, h);
    sec_shade_vertex_b1_spec(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, can_sharc, spec_capture, hit_t, cone.y,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#endif
#endif
}
