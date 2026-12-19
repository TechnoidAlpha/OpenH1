// LT2_PT_SER_SHADE_CORE.GLSL
//
// 3-Role Compile-Time Specialized Closest-Hit Shading Core for NVIDIA Hardware SER:
//   Role 0 (SER_DIFFUSE_ONLY = 1):
//     - lt2_pt_ser_bsp_diff.rchit   (SER_MODEL_HIT = 0)
//     - lt2_pt_ser_model_diff.rchit (SER_MODEL_HIT = 1)
//     Ultra-lean diffuse-GI Bounce-1 hit groups: strictly ReGIR -> Light BVH static lamps
//     (zero legacy pre-BVH alias/near-list/secondary-guided), diffuse sun/changing, SHaRC,
//     ReSTIR GI/PT init, optional zero-rchit B2_SHARC_ONLY handoff. Zero specular/glossy
//     BRDF, zero tangent/bitangent, zero terrain_pbr, zero relief POM, zero inline rayQueryEXT.
//
//   Role 1 (SER_DIFFUSE_ONLY = 0, SER_BOUNCE2_TERMINAL = 0):
//     - lt2_pt_ser_bsp.rchit        (SER_MODEL_HIT = 0)
//     - lt2_pt_ser_model.rchit      (SER_MODEL_HIT = 1)
//     Bounce-1 specular/glossy hit groups: Canonical PBR (PBR_EVAL_NO_TERRAIN + PBR_EVAL_NO_RELIEF,
//     keeps full normal maps), Kulla-Conty GGX energy compensation, ReGIR -> Light BVH static
//     lamps + sun/changing, SHaRC, smooth glossy (<0.22) handoff to Hardware SER Phase 2 (Role 2).
//     COMPLETELY compiled out: legacy inline rayQueryEXT bounce-2 / mb_ray and all is_bounce2 code.
//
//   Role 2 (SER_BOUNCE2_TERMINAL = 1):
//     - lt2_pt_ser_bsp_b2.rchit     (SER_MODEL_HIT = 0)
//     - lt2_pt_ser_model_b2.rchit   (SER_MODEL_HIT = 1)
//     Ultra-lean Terminal Bounce-2 & Water/Glass Reflection hit groups:
//     Canonical PBR (PBR_EVAL_NO_TERRAIN + PBR_EVAL_NO_RELIEF), SHaRC fast early-out BEFORE
//     shadow rays on diffuse/rough hits, otherwise ReGIR -> Light BVH static lamp + sun/changing
//     + emission + optional media -> terminal return in payload.b2_origin / wf_result_add.
//     Zero bounce-3, zero ReSTIR GI/Spec init, zero Kulla-Conty continuation, zero inline bounce ray.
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

// Reuse SER_PAY_FLAG_B2_DELTA when SER_PAY_FLAG_B2_GLOSSY == 0u to mark a
// SHaRC/sky-only diffuse multi-bounce probe handled completely in .rgen (zero bounce-2 .rchit).
#define SER_PAY_FLAG_B2_SHARC_ONLY SER_PAY_FLAG_B2_DELTA

layout(location = 0) rayPayloadInEXT SerPayload payload;
hitAttributeEXT vec2 attribs;
layout(shaderRecordEXT) buffer SbtMesh
{
    uint mesh;
} sbt_data;

float ser_shadow_prob(float mean_weight)
{
    return clamp(mean_weight / 0.004, 0.01, 1.0);
}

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

void ser_sharc_accumulate(vec3 p, vec3 face, vec3 cam_pos, vec3 radiance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)) || any(lessThan(radiance, vec3(0.0))))
        return;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(cam_pos)) || any(isinf(cam_pos)))
        return;
    vec3 rad = min(radiance, vec3(SHARC_MAX_RADIANCE));
    uvec3 key = sharc_hash_key(p, face, cam_pos);
    uint slot = 0xFFFFFFFFu;
    uint first_empty = SHARC_PROBE_LIMIT;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
        uint at = bucket * SHARC_WORDS_PER_BUCKET;
        uint k0 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 0u], 0u);
        if (k0 == 0u)
        {
            if (first_empty == SHARC_PROBE_LIMIT)
                first_empty = probe;
            continue;
        }
        if (k0 == key.x)
        {
            uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 1u], 0u);
            if (k1 == key.y) { slot = at; break; }
            if (k1 == 0u) return;
        }
    }
    if (slot == 0xFFFFFFFFu)
    {
        for (uint probe = first_empty; probe < SHARC_PROBE_LIMIT; ++probe)
        {
            uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
            uint at = bucket * SHARC_WORDS_PER_BUCKET;
            uint prev = atomicCompSwap(lt2_buffers[SHARC_BUF].words[at + 0u], 0u, key.x);
            if (prev == 0u)
            {
                atomicExchange(lt2_buffers[SHARC_BUF].words[at + 1u], key.y);
                slot = at;
                break;
            }
            if (prev == key.x)
            {
                uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 1u], 0u);
                if (k1 == key.y) { slot = at; break; }
                if (k1 == 0u) return;
            }
        }
    }
    if (slot != 0xFFFFFFFFu)
        sharc_add_sample(slot, rad);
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

void sec_diff_static_lamps(PtVertex v, vec3 sharc_albedo, vec3 origin, inout uint h, int candidates, bool paired,
    out vec3 diffuse)
{
    diffuse = vec3(0.0);
    uint count = wf_lamp_word(0u);
    if (count == 0u || !(wf_lamp_float(2u) > 0.0))
        return;
    bool use_bvh = (own.seed.w & WF_FLAG_LAMP_GRID) != 0u && wf_lamp_bvh_ready(count);
    if (!use_bvh)
        return;

    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    if (playable && lt2_sun_count() > 0)
    {
        Lt2Light s0 = lt2_sun(0);
        float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
        float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.025;
        bool outdoor_sky = lt2_buffers[WF_BUF_COUNTS].words[12] != 0u;
        if (sun_floor > 0.01 || outdoor_sky)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            float imp_floor = sun_floor > 0.01 ? max(sun_floor, 0.015) : 0.008;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < imp_floor)
                return;
        }
    }

    uint regir_base = 0u;
    bool use_regir_bounce = false;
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

    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    float u0_bvh = wf_random(h);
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
            else
            {
                float u_bvh = fract(u0_bvh + float(m) * inv_loop_n);
                k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, chance);
            }
            if (k >= count || !(chance > 0.0))
                continue;
            vec2 xi = wf_random_pair(h);
            vec3 y;
            float density, bound;
            vec3 f = pt_wf_lamp_fast(k, v.p, v.n, v.face, xi, y, density, bound);
            float f_lum = wf_luminance(f);
            if (!(f_lum > 0.0) || !(density > 0.0))
                continue;
            vec3 ld = normalize(y - v.p);
            float target = wf_luminance(f * (sharc_albedo * pt_diffuse_share(v, ld)));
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
            }
        }
    }
    if (!(chosen_target > 0.0))
        return;
    if (paired)
    {
        float keep = ser_shadow_prob(sum / denom_candidates);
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
    vec3 lamp_vis = playable
        ? (lt2_ray_vis_binary(origin, ray / length_to, length_to) ? vec3(1.0) : vec3(0.0))
        : lt2_ray_vis_fused_glass(origin, ray / length_to, length_to, wf_has_glass());
    vec3 e = chosen_f * (sum / (denom_candidates * chosen_target)) * lamp_vis;
    vec3 to_l = chosen_y - v.p;
    if (dot(to_l, to_l) > 0.0)
    {
        diffuse = e * pt_diffuse_share(v, normalize(to_l));
        if (any(isnan(diffuse)) || any(isinf(diffuse)))
            diffuse = vec3(0.0);
        if (playable)
        {
            float rad_lum = wf_luminance(sharc_albedo * diffuse);
            if (rad_lum > 4.5)
                diffuse *= 4.5 / rad_lum;
        }
    }
}

struct SecDiffChangingCand
{
    vec3 q;
    vec3 d;
    float reach;
    uvec3 skip;
    uint emitter;
    bool fp_self;
    bool back_lit;
    float target;
};

void sec_diff_direct_suns(PtVertex v, vec3 origin, inout uint h, inout vec3 diffuse)
{
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u)
        return;
    float cam_dist = length(pass.camera[0].xyz - v.p);
    vec3 sun_origin = lt2_first_person(v.owner)
        ? origin
        : (v.p + v.face * max(v.owner == 0u ? 0.0015 : wf_lift(v.p), min(0.0008 * cam_dist, 0.12)));
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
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
            float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
            vec3 s_orig = front_sun ? sun_origin : (v.p - v.face * back_lift);
            bool playable_sun = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
            vec3 sun_through = playable_sun
                ? (lt2_ray_vis_binary(s_orig, l, lt2_sun_reach(sun)) ? vec3(1.0) : vec3(0.0))
                : lt2_ray_vis_fused_glass(s_orig, l, lt2_sun_reach(sun), wf_has_glass());
            if (back_sun)
                diffuse += sun.colour.rgb * ((-nl) * t_share) * sun_through * pt_diffuse_share(v, -l);
            else
                diffuse += sun.colour.rgb * (nl * (v.foliage ? r_share : 1.0)) * sun_through * pt_diffuse_share(v, l);
        }
    }
}

bool sec_diff_eval_changing_cand(PtVertex v, vec3 sharc_albedo, uint row, float t_share,
    inout uint h, out SecDiffChangingCand out_c)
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
    if (any(isnan(cand_d)) || any(isinf(cand_d)))
        cand_d = vec3(0.0);
    float target = wf_luminance(sharc_albedo * cand_d);
    if (!(target > 0.0) || isinf(target))
        return false;

    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;
    out_c.q = q;
    out_c.d = cand_d;
    out_c.reach = (m.emitter != 0u || carried || projectile || finite_area) ? -1.0 : max(l.extent.x, 0.0);
    out_c.skip = carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self ? v.owner : 0u);
    out_c.emitter = carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter;
    out_c.fp_self = fp_self;
    out_c.back_lit = back_lit;
    out_c.target = target;
    return true;
}

void sec_diff_commit_changing_cand(PtVertex v, vec3 sharc_albedo, vec3 origin, SecDiffChangingCand c,
    float sample_weight, inout vec3 diffuse)
{
    float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
    vec3 l_orig = c.back_lit ? (v.p - v.face * back_lift) : origin;
    vec3 to = c.q - l_orig;
    float d = length(to);
    if (!(d > 0.0))
        return;
    float reach = c.reach < 0.0 ? d : (d - c.reach);
    vec3 vis = vec3(1.0);
    if (reach > 0.0)
    {
        uint saved_mask = wf_ray_mask;
        if (c.fp_self)
            wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
        vis = lt2_ray_vis_path_fused_glass(l_orig, to / d, reach, c.skip, c.emitter, wf_has_glass());
        wf_ray_mask = saved_mask;
        if (!(wf_luminance(vis) > 0.0))
            return;
    }
    vec3 dynamic_d = c.d * (vis * sample_weight);
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        float dlum = wf_luminance(sharc_albedo * dynamic_d);
        if (dlum > 12.0)
            dynamic_d *= 12.0 / dlum;
    }
    diffuse += dynamic_d;
}

void sec_diff_direct_suns_and_changing(PtVertex v, vec3 sharc_albedo, vec3 origin, inout uint h, inout vec3 diffuse)
{
    if (WF_SECONDARY_HAS_SUN)
        sec_diff_direct_suns(v, origin, h, diffuse);
    if (!WF_SECONDARY_HAS_CHANGING)
        return;
    uvec3 range_ex = lt2_lights_at_ex(v.p);
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
        return;
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool exact_all = !playable || range.y <= 2u;
    uint flashlight = 0xffffffffu;
    if (!exact_all && dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
        flashlight = lt2_changing_flashlight(range);
    uint total_eval = exact_all ? range.y : ((flashlight != 0xffffffffu ? 1u : 0u) + 2u);
    SecDiffChangingCand win;
    win.target = 0.0;
    float w_sum = 0.0;
    uint loop_end = total_eval + (exact_all ? 0u : 1u);
    for (uint step = 0u; step < loop_end; ++step)
    {
        SecDiffChangingCand commit_c;
        float commit_w = 1.0;
        if (step < total_eval)
        {
            bool is_ris = !exact_all && (flashlight == 0xffffffffu || step > 0u);
            uint row;
            float prob = 1.0;
            if (exact_all)
                row = lt2_light_row(range.x + step);
            else if (!is_ris)
                row = flashlight;
            else
            {
                row = lt2_sample_changing_fast(range_ex, wf_next(h), prob);
                if (row == 0xffffffffu || !(prob > 0.0) || row == flashlight)
                    continue;
            }
            if (!sec_diff_eval_changing_cand(v, sharc_albedo, row, t_share, h, commit_c))
                continue;
            if (is_ris)
            {
                float w = commit_c.target / prob;
                if (!(w > 0.0) || isinf(w))
                    continue;
                w_sum += w;
                if (wf_random(h) * w_sum < w)
                    win = commit_c;
                continue;
            }
        }
        else
        {
            if (!(win.target > 0.0 && w_sum > 0.0 && !isinf(w_sum)))
                break;
            commit_c = win;
            commit_w = w_sum / (2.0 * win.target);
        }
        sec_diff_commit_changing_cand(v, sharc_albedo, origin, commit_c, commit_w, diffuse);
    }
}

void sec_shade_vertex_diffuse(PtVertex v, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool sharc_eligible, float hit_t)
{
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);

    vec3 origin = v.p + v.face * wf_lift(v.p);
    float rough_metal_w = smoothstep(0.35, 0.65, v.roughness);
    vec3 sharc_albedo = v.diffuse + v.f0 * (0.45 * rough_metal_w);

    bool paired = WF_SECONDARY_BUDGET != 0 && playable;
    int candidates = paired ? 2 : (playable && lt2_sun_count() > 0 ? 2 : 4);

    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    float r_share = 1.0 - t_share;
    vec3 diffuse;
    sec_diff_static_lamps(v, sharc_albedo, origin, h, candidates, paired, diffuse);
    if (t_share > 0.0)
        diffuse *= r_share;
    sec_diff_direct_suns_and_changing(v, sharc_albedo, origin, h, diffuse);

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

    vec4 media_b1 = ser_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h), false);

    if (want_b2)
    {
        bool fol_transmit = (t_share > 0.0) && (wf_random(h) < t_share);
        vec3 hemi_n = fol_transmit ? -v.n : v.n;
        vec3 hemi_face = fol_transmit ? -v.face : v.face;
        vec3 b_ray = wf_cosine(hemi_n, wf_random_pair(h));
        if (dot(hemi_face, b_ray) <= 0.0)
            b_ray = wf_cosine(hemi_face, wf_random_pair(h));
        vec3 b_origin = origin;
        if (fol_transmit)
        {
            float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
            b_origin = v.p - v.face * back_lift;
        }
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
            bool x2_glossy_flag = any(greaterThan(max(v.f0, v.f90), vec3(0.0))) && v.roughness < 0.35;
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

    if (sharc_eligible && sharc_on)
    {
        float s_lum = wf_luminance(sharc_rad);
        vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
        ser_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        uint refresh_mask = (uint(pass.size.x) * uint(pass.size.y) > 4500000u) ? 63u : 31u;
        if (hit_t >= 0.06 && ((ray_idx ^ own.seed.x) & refresh_mask) == 0u)
        {
            vec3 query_p = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query(query_p, v.face, pass.camera[0].xyz, cached_rad))
                rad = cached_rad;
        }
    }
    rad = rad * media_b1.a + media_b1.rgb;
    if (gi_cap)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        bool x2_glossy_flag = any(greaterThan(max(v.f0, v.f90), vec3(0.0))) && v.roughness < 0.35;
        uint pt_meta = ((own.read.w & WF_READ_FLAG_RESTIR_PT) != 0)
            ? wf_pt_pack_meta(v.roughness, x2_glossy_flag, false, false)
            : 0u;
        wf_gi_store_init_pt(ray_pixel, (-v.v) * ht, ht, out_rt * rad, v.face, pt_meta);
    }
    else
    {
        wf_result_add(ray_idx, out_pw * out_rt * rad);
    }
}

void main()
{
    WF_STAT_INC(WF_STAT_B1_DIFF_RCHIT, true);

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

#if !SER_MODEL_HIT
    uint mesh = sbt_data.mesh & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    if (attributes == 0u)
        return;
    uint prim = uint(gl_PrimitiveID) + (gl_GeometryIndexEXT == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + prim * 3u;
    uint material_word = table.words[table.words[record + 2u] + (prim >> 1)];
    uint material = (material_word >> ((prim & 1u) << 4)) & 0xFFFFu;
    uint triangles = (attributes - table.words[record]) / 3u;
    uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;

    vec2 uv[3];
    vec3 position[3];
    f16vec3 normal[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)];
        uint first = attributes + index * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        normal[corner] = wf_to_f16_nrm(lt2_unfold(unpackSnorm2x16(table.words[first + 2u])));
        uint where = positions + index * 3u;
        position[corner] = uintBitsToFloat(uvec3(table.words[where], table.words[where + 1u], table.words[where + 2u]));
    }

    vec3 bw = vec3(1.0 - h_bary.x - h_bary.y, h_bary);
    f16vec3 bw16 = f16vec3(bw);
    vec2 st = bw.x * uv[0] + bw.y * uv[1] + bw.z * uv[2];
    vec3 nn = normalize(vec3(bw16.x * normal[0] + bw16.y * normal[1] + bw16.z * normal[2]));
    mat3 tbn = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), nn);

    vec3 flat_n = cross(position[1] - position[0], position[2] - position[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : nn;
    flat_n = dot(flat_n, nn) < 0.0 ? -flat_n : flat_n;
    if (dot(flat_n, dir) > 0.0)
        return;

    vec3 n = nn * (dot(nn, flat_n) < 0.0 ? -1.0 : 1.0);
    vec3 world_pos = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
    float wide = cone.x + cone.y * hit_t;
    vec2 dx, dy;
    wf_cone_footprint(dir, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);

    PbrEvalContext ctx = pbr_eval_context_init();
    ctx.mat_id = material;
    ctx.is_primary = false;
    ctx.is_specular_path = false;
    ctx.st = st;
    ctx.dst_dx = dx;
    ctx.dst_dy = dy;
    ctx.world_pos = world_pos;
    ctx.geo_n = n;
    ctx.flat_n = flat_n;
    ctx.tbn = tbn;
    ctx.eye = gl_WorldRayOriginEXT;
    ctx.view_dir = -dir;
    ctx.cone_width = wide;
    ctx.frame_at = pass.owners.y;
    PbrSurface surf = pt_eval_canonical_pbr(ctx);
    if (!surf.valid)
        return;

    PtVertex v;
    v.p = world_pos;
    v.face = flat_n;
    v.v = -dir;
    v.n = dot(surf.normal, v.v) <= 0.0 ? v.face : surf.normal;
    v.diffuse = surf.diffuse;
    v.f0 = surf.f0;
    v.f90 = surf.f90;
    v.roughness = surf.roughness;
    v.owner = 0u;
    v.instance = uint(gl_InstanceID);
    v.cone = vec2(wide, 0.0);
    v.triangle = prim;
    v.foliage = surf.foliage;
    v.foliage_trans = surf.foliage ? clamp(surf.aux_weight, 0.0, 0.50) : 0.0;
    if (v.foliage && v.foliage_trans <= 0.001 && material < PBR_MATERIALS_MAX)
    {
        float cold_trans = unpackHalf2x16(PBR_MAT_WORD(material, 31u)).x;
        v.foliage_trans = (cold_trans > 0.001) ? clamp(cold_trans, 0.0, 0.50) : 0.16;
    }

    sec_shade_vertex_diffuse(v, weight_f, through_f, ray_idx, packed_flags, h, true, hit_t);
#else
    uint h_instance = uint(gl_InstanceID);
    Committed c;
    c.t = hit_t;
    c.custom = gl_InstanceCustomIndexEXT;
    c.geometry = gl_GeometryIndexEXT;
    c.sbt = sbt_data.mesh;
    c.primitive = uint(gl_PrimitiveID);
    c.instance = h_instance;
    c.barycentrics = h_bary;
    c.to_world = gl_ObjectToWorldEXT;

    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!hit_surface_ex(c, false, material, st, uv, position, tbn))
        return;

    vec3 flat_n = cross(position[1] - position[0], position[2] - position[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : tbn[2];
    flat_n = dot(flat_n, tbn[2]) < 0.0 ? -flat_n : flat_n;
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    bool structure = mesh == table.words[LT2_BAKE_HEADER + 1u];
    if (dot(flat_n, dir) > 0.0)
    {
        if (structure)
            return;
        flat_n = -flat_n;
    }

    vec3 n = tbn[2] * (dot(tbn[2], flat_n) < 0.0 ? -1.0 : 1.0);
    float wide = cone.x + cone.y * hit_t;
    vec3 bw = vec3(1.0 - h_bary.x - h_bary.y, h_bary);
    vec3 world_pos = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
    uint inst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(h_instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
    bool is_still_scenery = (table.words[inst_at + SCENE_INSTANCE_FLAGS] & (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
        table.words[inst_at + SCENE_INSTANCE_SKINNED] == 0u;

    vec2 dx, dy;
    wf_cone_footprint(dir, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);

    PbrEvalContext ctx = pbr_eval_context_init();
    ctx.mat_id = material;
    ctx.is_primary = false;
    ctx.is_specular_path = false;
    ctx.st = st;
    ctx.dst_dx = dx;
    ctx.dst_dy = dy;
    ctx.world_pos = world_pos;
    ctx.geo_n = n;
    ctx.flat_n = flat_n;
    ctx.tbn = tbn;
    ctx.eye = gl_WorldRayOriginEXT;
    ctx.view_dir = -dir;
    ctx.cone_width = wide;
    ctx.frame_at = pass.owners.y;
    uint pbr_hdr = pbr_mat_header(material);
    if ((pbr_mat_flags(material) & PBR_MAT_INSTANCE_TINT) != 0u)
        ctx.instance_tint = table.words[inst_at + SCENE_INSTANCE_CLUSTER];
    else
    {
        uint pbr_dom = (pbr_hdr >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK;
        if (pbr_dom == PBR_DOMAIN_SOSO || pbr_dom == PBR_DOMAIN_SENV_ON_MODEL)
            instance_colours(pass.owners.z, h_instance, material, ctx.inst_si, ctx.inst_cc);
    }
    PbrSurface surf = pt_eval_canonical_pbr(ctx);
    if (!surf.valid)
        return;

    PtVertex v;
    v.p = world_pos;
    v.face = flat_n;
    v.v = -dir;
    v.n = dot(surf.normal, v.v) <= 0.0 ? v.face : surf.normal;
    v.diffuse = surf.diffuse;
    v.f0 = surf.f0;
    v.f90 = surf.f90;
    v.roughness = surf.roughness;
    v.owner = uint(c.custom);
    v.instance = h_instance;
    v.cone = vec2(wide, 0.0);
    v.triangle = structure ? (c.primitive + (c.geometry == 1 ? table.words[(mesh << 2) + 3u] : 0u)) :
        LT2_BAKE_NO_TRIANGLE;
    uint astra_fam = (pbr_hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK;
    bool is_foliage = surf.foliage && (astra_fam != PT_MAT_SCENERY_FAMILY_FLORA_BARK);
    v.foliage = is_foliage;
    v.foliage_trans = is_foliage ? clamp(surf.aux_weight, 0.0, 0.50) : 0.0;
    if (v.foliage && v.foliage_trans <= 0.001 && material < PBR_MATERIALS_MAX)
    {
        float cold_trans = unpackHalf2x16(PBR_MAT_WORD(material, 31u)).x;
        v.foliage_trans = (cold_trans > 0.001) ? clamp(cold_trans, 0.0, 0.50) : 0.16;
    }

    sec_shade_vertex_diffuse(v, weight_f, through_f, ray_idx, packed_flags, h, is_still_scenery, hit_t);
#endif
}

#else // !SER_DIFFUSE_ONLY (Shared Direct-Light Core for Role 1 & Role 2)

// ============================================================================
// Shared Direct Lighting (ReGIR -> Light BVH Static Lamps + Sun + Changing)
// Used by BOTH Role 1 (Bounce-1 Spec/Glossy) and Role 2 (Terminal Bounce-2).
// Zero legacy pre-BVH alias / near-list / secondary-guided code.
// ============================================================================
struct SecChangingCand
{
    vec3 q;
    vec3 d;
    vec3 s;
    float reach;
    uvec3 skip;
    uint emitter;
    bool fp_self;
    bool back_lit;
    float target;
};

void sec_spec_static_lamps(PtVertex v, vec3 origin, inout uint h, int candidates, bool paired,
    out vec3 diffuse, out vec3 specular)
{
    diffuse = vec3(0.0);
    specular = vec3(0.0);
    uint count = wf_lamp_word(0u);
    if (count == 0u || !(wf_lamp_float(2u) > 0.0))
        return;
    bool use_bvh = (own.seed.w & WF_FLAG_LAMP_GRID) != 0u && wf_lamp_bvh_ready(count);
    if (!use_bvh)
        return;

    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    if (playable && lt2_sun_count() > 0)
    {
        Lt2Light s0 = lt2_sun(0);
        float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
        float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.025;
        bool outdoor_sky = lt2_buffers[WF_BUF_COUNTS].words[12] != 0u;
        if (sun_floor > 0.01 || outdoor_sky)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            float imp_floor = sun_floor > 0.01 ? max(sun_floor, 0.015) : 0.008;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < imp_floor)
                return;
        }
    }

    uint regir_base = 0u;
    bool use_regir_bounce = false;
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

    bool is_matte = all(equal(max(v.f0, v.f90), vec3(0.0)));
    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    bool chosen_still = false;
    float u0_bvh = wf_random(h);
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
            else
            {
                float u_bvh = fract(u0_bvh + float(m) * inv_loop_n);
                k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, chance);
            }
            if (k >= count || !(chance > 0.0))
                continue;
            vec2 xi = wf_random_pair(h);
            vec3 y;
            float density, bound, unused_area;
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
                chosen_still = is_still;
            }
        }
    }
    if (!(chosen_target > 0.0))
        return;
    if (paired)
    {
        float keep = ser_shadow_prob(sum / denom_candidates);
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
#if SER_BOUNCE2_TERMINAL
    vec3 lamp_vis = (playable && paired)
        ? (lt2_ray_vis_binary(origin, ray / length_to, length_to) ? vec3(1.0) : vec3(0.0))
        : lt2_ray_vis_fused_glass(origin, ray / length_to, length_to, wf_has_glass());
    vec3 e = chosen_f * (sum / (denom_candidates * chosen_target)) * lamp_vis;
#else
    vec3 e = chosen_f * (sum / (denom_candidates * chosen_target)) *
        lt2_ray_vis_fused_glass(origin, ray / length_to, length_to, wf_has_glass());
#endif
    vec3 to_l = chosen_y - v.p;
    float to_l2 = dot(to_l, to_l);
    if (to_l2 > 0.0)
    {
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
                specular = e * pt_specular(vs, l) * nl_ratio;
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
    }
}

void sec_direct_suns(PtVertex v, vec3 origin, bool specular_path, bool delta, inout uint h,
    inout vec3 diffuse, inout vec3 specular)
{
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u)
        return;
    float cam_dist = length(pass.camera[0].xyz - v.p);
    vec3 sun_origin = lt2_first_person(v.owner)
        ? origin
        : (v.p + v.face * max(v.owner == 0u ? 0.0015 : wf_lift(v.p), min(0.0008 * cam_dist, 0.12)));
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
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
            float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
            vec3 s_orig = front_sun ? sun_origin : (v.p - v.face * back_lift);
#if SER_BOUNCE2_TERMINAL
            bool fast_sun_vis = !delta && (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
            vec3 sun_through = fast_sun_vis
                ? (lt2_ray_vis_binary(s_orig, l, lt2_sun_reach(sun)) ? vec3(1.0) : vec3(0.0))
                : lt2_ray_vis_fused_glass(s_orig, l, lt2_sun_reach(sun), wf_has_glass());
#else
            vec3 sun_through = lt2_ray_vis_fused_glass(s_orig, l, lt2_sun_reach(sun), wf_has_glass());
#endif
            if (back_sun)
            {
                diffuse += sun.colour.rgb * ((-nl) * t_share) * sun_through * pt_diffuse_share(v, -l);
            }
            else
            {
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
            }
        }
    }
}

bool sec_eval_changing_cand(PtVertex v, uint row, bool specular_path, bool delta,
    float t_share, inout uint h, out SecChangingCand out_c)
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
    if (!(target > 0.0) || isinf(target))
        return false;

    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;
    out_c.q = q;
    out_c.d = cand_d;
    out_c.s = cand_s;
    out_c.reach = (m.emitter != 0u || carried || projectile || finite_area) ? -1.0 : max(l.extent.x, 0.0);
    out_c.skip = carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self ? v.owner : 0u);
    out_c.emitter = carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter;
    out_c.fp_self = fp_self;
    out_c.back_lit = back_lit;
    out_c.target = target;
    return true;
}

void sec_commit_changing_cand(PtVertex v, vec3 origin, SecChangingCand c, float sample_weight,
    bool specular_path, bool delta, inout vec3 diffuse, inout vec3 specular)
{
    float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
    vec3 l_orig = c.back_lit ? (v.p - v.face * back_lift) : origin;
    vec3 to = c.q - l_orig;
    float d = length(to);
    if (!(d > 0.0))
        return;
    float reach = c.reach < 0.0 ? d : (d - c.reach);
    vec3 vis = vec3(1.0);
    if (reach > 0.0)
    {
        uint saved_mask = wf_ray_mask;
        if (c.fp_self)
            wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
        vis = lt2_ray_vis_path_fused_glass(l_orig, to / d, reach, c.skip, c.emitter, wf_has_glass());
        wf_ray_mask = saved_mask;
        if (!(wf_luminance(vis) > 0.0))
            return;
    }
    vec3 dynamic_d = c.d * (vis * sample_weight);
    vec3 dynamic_s = c.s * (vis * sample_weight);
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
}

void sec_direct_suns_and_changing(PtVertex v, vec3 origin, bool specular_path, bool delta,
    float ray_cone_y, inout uint h, inout vec3 diffuse, inout vec3 specular)
{
    if (WF_SECONDARY_HAS_SUN)
        sec_direct_suns(v, origin, specular_path, delta, h, diffuse, specular);
    if (!WF_SECONDARY_HAS_CHANGING)
        return;
    uvec3 range_ex = lt2_lights_at_ex(v.p);
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
        return;
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool exact_all = !playable || range.y <= 2u;
    uint flashlight = 0xffffffffu;
    if (!exact_all && dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
        flashlight = lt2_changing_flashlight(range);
#if SER_BOUNCE2_TERMINAL
    uint M = 2u;
#else
    // Reserve 4-candidate changing-light RIS for sharp mirrors & crisp glossy (r < 0.19);
    // rougher glossy hits use M = 2u to halve changing-light ALU/SSBO work.
    uint M = (specular_path && (delta || ray_cone_y < 0.036) && range.y >= 4u) ? 4u : 2u;
#endif
    uint total_eval = exact_all ? range.y : ((flashlight != 0xffffffffu ? 1u : 0u) + M);
    SecChangingCand win;
    win.target = 0.0;
    float w_sum = 0.0;
    uint loop_end = total_eval + (exact_all ? 0u : 1u);
    for (uint step = 0u; step < loop_end; ++step)
    {
        SecChangingCand commit_c;
        float commit_w = 1.0;
        if (step < total_eval)
        {
            bool is_ris = !exact_all && (flashlight == 0xffffffffu || step > 0u);
            uint row;
            float prob = 1.0;
            if (exact_all)
                row = lt2_light_row(range.x + step);
            else if (!is_ris)
                row = flashlight;
            else
            {
                row = lt2_sample_changing_fast(range_ex, wf_next(h), prob);
                if (row == 0xffffffffu || !(prob > 0.0) || row == flashlight)
                    continue;
            }
            if (!sec_eval_changing_cand(v, row, specular_path, delta, t_share, h, commit_c))
                continue;
            if (is_ris)
            {
                float w = commit_c.target / prob;
                if (!(w > 0.0) || isinf(w))
                    continue;
                w_sum += w;
                if (wf_random(h) * w_sum < w)
                    win = commit_c;
                continue;
            }
        }
        else
        {
            if (!(win.target > 0.0 && w_sum > 0.0 && !isinf(w_sum)))
                break;
            commit_c = win;
            commit_w = w_sum / (float(M) * win.target);
        }
        sec_commit_changing_cand(v, origin, commit_c, commit_w, specular_path, delta, diffuse, specular);
    }
}

// ============================================================================
// ROLE 2: SER_BOUNCE2_TERMINAL (Ultra-Lean Terminal Bounce-2 & Water/Glass)
// ============================================================================
#if SER_BOUNCE2_TERMINAL

void sec_shade_vertex_b2_terminal(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool b2_can_sharc,
    float hit_t, float ray_cone_y, bool hit_is_nee_emitter)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    float cone_r = sqrt(max(ray_cone_y, 0.0));
    float em_w = delta ? 1.0 : (specular_path
        ? (1.0 - (hit_is_nee_emitter ? smoothstep(0.03, 0.12, cone_r) : smoothstep(0.35, 0.65, cone_r)))
        : 0.0);
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);

    float f0_peak = max(v.f0.r, max(v.f0.g, v.f0.b));
    bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    bool need_direct_spec = glossy_surface && v.roughness < 0.35 && f0_peak >= 0.15;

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
        bool playable_bounce = playable && !delta;
        int candidates = playable_bounce ? 2 : 4;
        float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
        sec_spec_static_lamps(v, origin, h, candidates, playable_bounce, diffuse, specular);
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
                float rough_metal_w = smoothstep(0.35, 0.65, v.roughness);
                vec3 sharc_rad = (v.diffuse + v.f0 * (0.45 * rough_metal_w)) * diffuse;
                float s_lum = wf_luminance(sharc_rad);
                vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
                ser_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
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

#else // ROLE 1: Bounce-1 Specular/Glossy (Zero Inline rayQueryEXT, Zero is_bounce2)

void sec_shade_vertex_b1_spec(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool b2_can_sharc,
    bool spec_capture, float hit_t, float ray_cone_y, bool hit_is_nee_emitter)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool full_ser_b2_on = (own.seed.w & SER_OWN_FLAG_BOUNCE2) != 0u;
    bool spec_mb_on = (own.seed.w & SER_OWN_FLAG_SPEC_MULTIBOUNCE) != 0u;
    float cone_r = sqrt(max(ray_cone_y, 0.0));
    float em_w = delta ? 1.0 : (specular_path
        ? (1.0 - (hit_is_nee_emitter ? smoothstep(0.03, 0.12, cone_r) : smoothstep(0.35, 0.65, cone_r)))
        : 0.0);
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);

    vec3 orig_f0 = v.f0;
    vec3 orig_f90 = v.f90;
    float f0_peak = max(orig_f0.r, max(orig_f0.g, orig_f0.b));
    bool glossy_surface = any(greaterThan(max(orig_f0, orig_f90), vec3(0.0)));
    bool pure_mirror = glossy_surface && all(equal(min(orig_f0, orig_f90), vec3(1.0)));
    float sec_nv = clamp(dot(v.n, v.v), 0.0, 1.0);
    if (glossy_surface && !pure_mirror && v.roughness > 0.02)
    {
        vec4 rk = v.roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
        float ak = min(rk.x * rk.x, exp2(-9.28 * sec_nv)) * rk.x + rk.y;
        vec2 abk = vec2(-1.04, 1.04) * ak + rk.zw;
        float e_ss = clamp(abk.x + abk.y, 0.22, 1.0);
        vec3 f_ms = min(vec3(1.0) + orig_f0 * (1.0 / e_ss - 1.0), vec3(2.2));
        v.f0 = orig_f0 * f_ms;
        v.f90 = orig_f90 * f_ms;
    }

    vec3 sec_fresnel = glossy_surface ? pt_fresnel(v, sec_nv) : vec3(0.0);
    float fresnel_peak = max(sec_fresnel.r, max(sec_fresnel.g, sec_fresnel.b));
    vec3 spec_thru_est = vec3(pw_h) * vec3(rt_h) * sec_fresnel;
    float spec_thru_peak = max(spec_thru_est.r, max(spec_thru_est.g, spec_thru_est.b));
    // Smooth glossy (<0.22) hands off cleanly to coherent Hardware SER Phase 2 (Role 2 Terminal Bounce-2);
    // satin/rough glossy (>=0.22) terminates cleanly after Bounce-1 direct light + SHaRC (ZERO inline rayQueryEXT!).
    bool smooth_spec_b2 = spec_mb_on && glossy_surface && v.roughness < 0.22 &&
        fresnel_peak >= 0.04 && spec_thru_peak >= 0.022;

    bool is_glossy_conductor = f0_peak >= 0.20 && v.roughness < 0.22;
    if ((specular_path && is_glossy_conductor) || smooth_spec_b2)
        sharc_eligible = false;

    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    bool playable_bounce = playable && !delta;
    bool paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
    int candidates = paired ? 2 : (playable_bounce && lt2_sun_count() > 0 ? 2 : 4);
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    sec_spec_static_lamps(v, origin, h, candidates, paired, diffuse, specular);
    if (t_share > 0.0)
        diffuse *= (1.0 - t_share);
    sec_direct_suns_and_changing(v, origin, specular_path, delta, ray_cone_y, h, diffuse, specular);

    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    float rough_metal_w = smoothstep(0.35, 0.65, v.roughness);
    vec3 sharc_albedo = v.diffuse + orig_f0 * (0.45 * rough_metal_w);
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
        else
        {
            fol_transmit = (t_share > 0.0) && (wf_random(h) < t_share);
            vec3 hemi_n = fol_transmit ? -v.n : v.n;
            hemi_face = fol_transmit ? -v.face : v.face;
            b_ray = wf_cosine(hemi_n, wf_random_pair(h));
            if (dot(hemi_face, b_ray) <= 0.0)
                b_ray = wf_cosine(hemi_face, wf_random_pair(h));
            if (fol_transmit)
            {
                float back_lift = (v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
                b_origin = v.p - v.face * back_lift;
            }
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
    payload.ser_flags = 0u;
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        if (!want_ser_b2 || b2_peak < 0.008)
        {
            float s_lum = wf_luminance(sharc_rad);
            vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
            ser_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        }
        uint refresh_mask = (uint(pass.size.x) * uint(pass.size.y) > 4500000u) ? 63u : 31u;
        if (hit_t >= 0.06 && !specular_path && !is_glossy_conductor && ((ray_idx ^ own.seed.x) & refresh_mask) == 0u)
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
        vec4 media_b1 = ser_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h),
            specular_path && (delta || ray_cone_y < 0.09));
        rad = rad * media_b1.a + media_b1.rgb;
        sharc_rad = sharc_rad * media_b1.a + media_b1.rgb;
    }
    bool first_diffuse = !specular_path && (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    if (first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        uint pt_meta = ((own.read.w & WF_READ_FLAG_RESTIR_PT) != 0)
            ? wf_pt_pack_meta(v.roughness, glossy_surface && v.roughness < 0.35, false, false)
            : 0u;
        wf_gi_store_init_pt(ray_pixel, (-v.v) * ht, ht, out_rt * rad, v.face, pt_meta);
    }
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
    else
    {
        wf_result_add(ray_idx, out_pw * out_rt * rad);
    }
}

#endif // SER_BOUNCE2_TERMINAL

void main()
{
#if SER_BOUNCE2_TERMINAL
    WF_STAT_INC(WF_STAT_B2_RCHIT, true);
#else
    WF_STAT_INC(WF_STAT_B1_SPEC_RCHIT, true);
#endif

    uint ray_idx = payload.ray_idx;
    uint packed_flags = payload.packed_flags;
    uint h = payload.seed_h;
    vec3 weight_f, through_f;
    ser_unpack_wt_th(payload.wt_th, weight_f, through_f);
    vec2 cone = vec2(payload.cone_x, payload.cone_y);
    vec3 dir = gl_WorldRayDirectionEXT;
    float hit_t = gl_HitTEXT;
    vec2 h_bary = attribs;

    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool delta = specular_path && (packed_flags & WF_RAY_FLAG_DELTA) != 0u;
#if !SER_BOUNCE2_TERMINAL
    bool spec_capture = wf_spec_capture(packed_flags, cone.y);
    ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
#endif
    wf_ray_mask = wf_path_mask_fp((packed_flags & WF_RAY_FLAG_FIRST_PERSON) != 0u);

#if !SER_MODEL_HIT
    uint mesh = sbt_data.mesh & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    if (attributes == 0u)
        return;
    uint prim = uint(gl_PrimitiveID) + (gl_GeometryIndexEXT == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + prim * 3u;
    uint material_word = table.words[table.words[record + 2u] + (prim >> 1)];
    uint material = (material_word >> ((prim & 1u) << 4)) & 0xFFFFu;
    uint triangles = (attributes - table.words[record]) / 3u;
    uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;

    vec2 uv[3];
    vec3 position[3];
    f16vec3 normal[3], tangent[3];
    float flip = 1.0;
    bool need_tbn = specular_path && (delta || cone.y < 0.16);
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)];
        uint first = attributes + index * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        normal[corner] = wf_to_f16_nrm(lt2_unfold(unpackSnorm2x16(table.words[first + 2u])));
        if (need_tbn)
        {
            tangent[corner] = wf_to_f16_nrm(lt2_unfold(unpackSnorm2x16(table.words[first + 3u])));
            if ((table.words[first + 5u] & 1u) != 0u)
                flip = -1.0;
        }
        uint where = positions + index * 3u;
        position[corner] = uintBitsToFloat(uvec3(table.words[where], table.words[where + 1u], table.words[where + 2u]));
    }

    vec3 bw = vec3(1.0 - h_bary.x - h_bary.y, h_bary);
    f16vec3 bw16 = f16vec3(bw);
    vec2 st = bw.x * uv[0] + bw.y * uv[1] + bw.z * uv[2];
    vec3 nn = normalize(vec3(bw16.x * normal[0] + bw16.y * normal[1] + bw16.z * normal[2]));
    mat3 tbn;
    if (need_tbn)
    {
        vec3 tt = vec3(bw16.x * tangent[0] + bw16.y * tangent[1] + bw16.z * tangent[2]);
        tt = normalize(tt - nn * dot(nn, tt));
        tbn = mat3(tt, cross(nn, tt) * flip, nn);
    }
    else
        tbn = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), nn);

    vec3 flat_n = cross(position[1] - position[0], position[2] - position[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : tbn[2];
    flat_n = dot(flat_n, tbn[2]) < 0.0 ? -flat_n : flat_n;
    if (dot(flat_n, dir) > 0.0)
        return;

    vec3 n = tbn[2] * (dot(tbn[2], flat_n) < 0.0 ? -1.0 : 1.0);
    vec3 world_pos = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
    float wide = cone.x + cone.y * hit_t;
    bool sharc_eligible = !specular_path || (!delta && cone.y >= 0.20);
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
    ctx.eye = gl_WorldRayOriginEXT;
    ctx.view_dir = -dir;
    ctx.cone_width = wide;
    ctx.frame_at = pass.owners.y;
    PbrSurface surf = pt_eval_canonical_pbr(ctx);
    if (!surf.valid)
        return;

    PtVertex v;
    v.p = world_pos;
    v.face = flat_n;
    v.v = -dir;
    v.n = dot(surf.normal, v.v) <= 0.0 ? v.face : surf.normal;
    v.diffuse = surf.diffuse;
    v.f0 = surf.f0;
    v.f90 = surf.f90;
    v.roughness = surf.roughness;
    v.owner = 0u;
    v.instance = uint(gl_InstanceID);
    v.cone = vec2(wide, 0.0);
    v.triangle = prim;
    v.foliage = surf.foliage;
    v.foliage_trans = surf.foliage ? clamp(surf.aux_weight, 0.0, 0.50) : 0.0;
    if (v.foliage && v.foliage_trans <= 0.001 && material < PBR_MATERIALS_MAX)
    {
        float cold_trans = unpackHalf2x16(PBR_MAT_WORD(material, 31u)).x;
        v.foliage_trans = (cold_trans > 0.001) ? clamp(cold_trans, 0.0, 0.50) : 0.16;
    }
    if (pass.weather_params.x > 0.5 && pass.weather_params.x < 1.5 && pass.weather_params.z > 0.0)
    {
        lt2_weather_apply_surface(v.p, v.face, v.owner, v.n, v.roughness, v.f0, v.f90);
        if (dot(v.n, v.v) <= 0.0)
            v.n = v.face;
    }

#if SER_BOUNCE2_TERMINAL
    sec_shade_vertex_b2_terminal(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, true, hit_t, cone.y,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#else
    if (!sharc_eligible && !delta && !v.foliage && cone.y >= 0.036 && v.roughness >= 0.45 &&
        max(v.f0.r, max(v.f0.g, v.f0.b)) < 0.20 && all(lessThanEqual(surf.emission, vec3(0.0))) &&
        (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float cell_sz = sharc_cell_size(v.p, pass.camera[0].xyz);
        if (hit_t > 0.55 * cell_sz && (cone.x + 2.0 * cone.y * hit_t) >= cell_sz)
        {
            vec3 qp = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query_min(qp, v.face, pass.camera[0].xyz, SHARC_MIN_SAMPLES, cached_rad) ||
                sharc_query_min(v.p, v.face, pass.camera[0].xyz, SHARC_MIN_SAMPLES, cached_rad))
            {
                vec4 media_c = ser_media_eval_bounce(gl_WorldRayOriginEXT, dir, hit_t, wf_random(h), cone.y < 0.09);
                cached_rad = cached_rad * media_c.a + media_c.rgb;
                if (spec_capture)
                    wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), through_f * cached_rad, v.face);
                else
                    wf_result_add(ray_idx, weight_f * through_f * cached_rad);
                return;
            }
        }
    }
    sec_shade_vertex_b1_spec(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, true, spec_capture, hit_t, cone.y,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#endif
#else
    uint h_instance = uint(gl_InstanceID);
    Committed c;
    c.t = hit_t;
    c.custom = gl_InstanceCustomIndexEXT;
    c.geometry = gl_GeometryIndexEXT;
    c.sbt = sbt_data.mesh;
    c.primitive = uint(gl_PrimitiveID);
    c.instance = h_instance;
    c.barycentrics = h_bary;
    c.to_world = gl_ObjectToWorldEXT;

    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!hit_surface_ex(c, specular_path, material, st, uv, position, tbn))
        return;

    vec3 flat_n = cross(position[1] - position[0], position[2] - position[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : tbn[2];
    flat_n = dot(flat_n, tbn[2]) < 0.0 ? -flat_n : flat_n;
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    bool structure = mesh == table.words[LT2_BAKE_HEADER + 1u];
    if (dot(flat_n, dir) > 0.0)
    {
        if (structure)
            return;
        flat_n = -flat_n;
    }

    vec3 n = tbn[2] * (dot(tbn[2], flat_n) < 0.0 ? -1.0 : 1.0);
    float wide = cone.x + cone.y * hit_t;
    vec3 bw = vec3(1.0 - h_bary.x - h_bary.y, h_bary);
    vec3 world_pos = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
    uint inst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(h_instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
    bool is_still_scenery = (table.words[inst_at + SCENE_INSTANCE_FLAGS] & (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
        table.words[inst_at + SCENE_INSTANCE_SKINNED] == 0u;
    bool sharc_eligible = is_still_scenery && (!specular_path || (!delta && cone.y >= 0.20));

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
    ctx.eye = gl_WorldRayOriginEXT;
    ctx.view_dir = -dir;
    ctx.cone_width = wide;
    ctx.frame_at = pass.owners.y;
    uint pbr_hdr = pbr_mat_header(material);
    if ((pbr_mat_flags(material) & PBR_MAT_INSTANCE_TINT) != 0u)
        ctx.instance_tint = table.words[inst_at + SCENE_INSTANCE_CLUSTER];
    else
    {
        uint pbr_dom = (pbr_hdr >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK;
        if (pbr_dom == PBR_DOMAIN_SOSO || pbr_dom == PBR_DOMAIN_SENV_ON_MODEL)
            instance_colours(pass.owners.z, h_instance, material, ctx.inst_si, ctx.inst_cc);
    }
    PbrSurface surf = pt_eval_canonical_pbr(ctx);
    if (!surf.valid)
        return;

    PtVertex v;
    v.p = world_pos;
    v.face = flat_n;
    v.v = -dir;
    v.n = dot(surf.normal, v.v) <= 0.0 ? v.face : surf.normal;
    v.diffuse = surf.diffuse;
    v.f0 = surf.f0;
    v.f90 = surf.f90;
    v.roughness = surf.roughness;
    v.owner = uint(c.custom);
    v.instance = h_instance;
    v.cone = vec2(wide, 0.0);
    v.triangle = structure ? (c.primitive + (c.geometry == 1 ? table.words[(mesh << 2) + 3u] : 0u)) :
        LT2_BAKE_NO_TRIANGLE;
    uint astra_fam = (pbr_hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK;
    bool is_foliage = surf.foliage && (astra_fam != PT_MAT_SCENERY_FAMILY_FLORA_BARK);
    v.foliage = is_foliage;
    v.foliage_trans = is_foliage ? clamp(surf.aux_weight, 0.0, 0.50) : 0.0;
    if (v.foliage && v.foliage_trans <= 0.001 && material < PBR_MATERIALS_MAX)
    {
        float cold_trans = unpackHalf2x16(PBR_MAT_WORD(material, 31u)).x;
        v.foliage_trans = (cold_trans > 0.001) ? clamp(cold_trans, 0.0, 0.50) : 0.16;
    }

#if SER_BOUNCE2_TERMINAL
    sec_shade_vertex_b2_terminal(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, is_still_scenery, hit_t, cone.y,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#else
    if (is_still_scenery && !sharc_eligible && !delta && !v.foliage && cone.y >= 0.036 && v.roughness >= 0.45 &&
        max(v.f0.r, max(v.f0.g, v.f0.b)) < 0.20 && all(lessThanEqual(surf.emission, vec3(0.0))) &&
        (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float cell_sz = sharc_cell_size(v.p, pass.camera[0].xyz);
        if (hit_t > 0.55 * cell_sz && (cone.x + 2.0 * cone.y * hit_t) >= cell_sz)
        {
            vec3 qp = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query_min(qp, v.face, pass.camera[0].xyz, SHARC_MIN_SAMPLES, cached_rad) ||
                sharc_query_min(v.p, v.face, pass.camera[0].xyz, SHARC_MIN_SAMPLES, cached_rad))
            {
                vec4 media_c = ser_media_eval_bounce(gl_WorldRayOriginEXT, dir, hit_t, wf_random(h), cone.y < 0.09);
                cached_rad = cached_rad * media_c.a + media_c.rgb;
                if (spec_capture)
                    wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), through_f * cached_rad, v.face);
                else
                    wf_result_add(ray_idx, weight_f * through_f * cached_rad);
                return;
            }
        }
    }
    sec_shade_vertex_b1_spec(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, is_still_scenery, spec_capture, hit_t, cone.y,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#endif
#endif
}

#endif // SER_DIFFUSE_ONLY
