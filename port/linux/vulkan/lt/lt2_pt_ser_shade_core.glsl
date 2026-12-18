// LT2_PT_SER_SHADE_CORE.GLSL
//
// Wave 25A: Single-source-of-truth closest-hit shading core for NVIDIA Hardware SER:
//   - lt2_pt_ser_bsp.rchit        (SER_MODEL_HIT = 0, SER_DIFFUSE_ONLY = 0)
//   - lt2_pt_ser_model.rchit      (SER_MODEL_HIT = 1, SER_DIFFUSE_ONLY = 0)
//   - lt2_pt_ser_bsp_diff.rchit   (SER_MODEL_HIT = 0, SER_DIFFUSE_ONLY = 1)
//   - lt2_pt_ser_model_diff.rchit (SER_MODEL_HIT = 1, SER_DIFFUSE_ONLY = 1)
//
// In SER_DIFFUSE_ONLY == 1 (Split-SBT lean diffuse-GI hit groups):
//   Compile-time strips specular/glossy BRDFs, Kulla-Conty multiscatter, tangent/bitangent
//   decoding, terrain_pbr heightfield POM, weather specular, bounce-2 glossy handoff,
//   spec_capture, is_bounce2, and inline rayQueryEXT mb_ray. Keeps ONLY diffuse albedo +
//   foliage thin-sheet transmission + diffuse ReGIR/sun/changing direct light + SHaRC
//   lookup/accumulate + participating media + ReSTIR GI/PT init store + zero-rchit
//   SHaRC/sky multi-bounce probe handoff to lt2_pt_ser_bounce.rgen's hObj2.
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

#define LT2_RAYGEN 1
#define WF_HAVE_SUBGROUP_SHARC 1
#define WF_HAVE_FP16 1
#define LT2_OWN uvec4 seed; ivec4 full_corners; ivec4 read; uvec4 wf;
#include "lt2_common.glsl"
#include "lt2_material.glsl"
#include "lt2_lights.glsl"
#include "lt2_sky_tag.glsl"
#include "sky.glsl"
#include "lt2_pt_secondary.glsl"
#include "lt2_pt_sharc.glsl"
#if !SER_MODEL_HIT
#define PBR_EVAL_BSP_ONLY
#if SER_DIFFUSE_ONLY
#define PBR_EVAL_NO_TERRAIN
#endif
#include "pt_eval_pbr.glsl"
#endif
#define WF_NEED_RAY_OPS
#define WF_NEED_LAMPS
#define WF_NEED_LIGHTS_DIRECT
#define WF_USE_PT_SECONDARY
#define WF_USE_SHARC
#define WF_NEED_SECONDARY_SHADE
#define WF_SECONDARY_FAST_LAMP
#include "lt2_pt_wf_common.glsl"
#include "lt2_pt_ser_payload.glsl"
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

#ifndef WF_READ_FLAG_SER_SPLIT_SBT
#define WF_READ_FLAG_SER_SPLIT_SBT    64
#endif
#ifndef WF_READ_FLAG_SER_NO_INLINE_MB
#define WF_READ_FLAG_SER_NO_INLINE_MB 128
#endif
// Wave 25A: Reuse SER_PAY_FLAG_B2_DELTA when SER_PAY_FLAG_B2_GLOSSY == 0u to mark a
// SHaRC/sky-only diffuse multi-bounce probe handled completely in .rgen (zero bounce-2 .rchit).
#define SER_PAY_FLAG_B2_SHARC_ONLY SER_PAY_FLAG_B2_DELTA

layout(location = 0) rayPayloadInEXT SerPayload payload;
hitAttributeEXT vec2 attribs;
layout(shaderRecordEXT) buffer SbtMesh
{
    uint mesh;
} sbt_data;

#if SER_DIFFUSE_ONLY

// ---------- Ultra-lean Diffuse-Only Secondary Direct Lighting (zero pt_specular / zero MRP)

void sec_diff_static_lamps(PtVertex v, vec3 sharc_albedo, vec3 origin, inout uint h, int candidates, bool paired,
    out vec3 diffuse, out uint winner)
{
    diffuse = vec3(0.0);
    winner = LT2_BAKE_NO_LAMP;
    uint count = wf_lamp_word(0u);
    float total = wf_lamp_float(2u);
    if (count == 0u || !(total > 0.0))
        return;
    uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u, near_at = 0u;
    bool use_bvh = false;
    bool use_grid_near = false;
    bool near = false;
    if ((own.seed.w & WF_FLAG_LAMP_GRID) != 0u)
    {
        if (wf_lamp_bvh_ready(count))
            use_bvh = true;
        else
        {
            near = wf_grid_near_list(v.p + v.face * 0.15, count, near_at);
            use_grid_near = near;
        }
    }
    if (use_bvh && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && lt2_sun_count() > 0)
    {
        Lt2Light s0 = lt2_sun(0);
        float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
        float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.025;
        if (sun_floor > 0.01)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < max(sun_floor, 0.015))
                return;
        }
    }
    if (!use_bvh && !near && (own.seed.w & WF_FLAG_LAMP_GRID) == 0u)
        near = wf_near_list(v.triangle, count, near_at);
    bool secondary = !use_bvh && pt_secondary_key != 0u;
    uvec3 ids = secondary ? pt_secondary_ids(count) : uvec3(0u);
    bool use_ids = (own.read.w & 1) != 0 && any(notEqual(ids, uvec3(0u)));
    float original_share = 1.0 - dot(vec3(notEqual(ids, uvec3(0u))), vec3(1.0 / 6.0));

    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    uint chosen_k = LT2_BAKE_NO_LAMP;
    float u0_bvh = use_bvh ? wf_random(h) : 0.0;
    uint regir_base = 0u;
    bool regir_c0 = false;
    bool sec_regir_on = (own.seed.w & WF_FLAG_SECONDARY_REGIR) != 0u;
    bool use_regir_bounce = sec_regir_on && use_bvh &&
        wf_regir_cell_lookup_ex(v.p, v.face, wf_random_pair(h), count, regir_base, regir_c0);
    int eff_candidates = use_regir_bounce
        ? (paired ? 2 : 3)
        : candidates;
    uint regir_stride = use_regir_bounce ? max(WF_REGIR_SLOTS / uint(max(eff_candidates, 1)), 1u) : 1u;
    uint regir_mask = regir_stride - 1u;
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
        for (int m = 0; m < loop_n; ++m)
        {
            uint k;
            float listed = 0.0;
            bool lookup = false;
            if (regir_pass)
            {
                uint rslot = (uint(m) * regir_stride + (wf_next(h) & regir_mask)) & (WF_REGIR_SLOTS - 1u);
                uint rword = lt2_buffers[WF_BUF_REGIR].words[regir_base + rslot];
                uint rk = rword & 0xFFFFu;
                k = rk == 0xFFFFu ? LT2_BAKE_NO_LAMP : rk;
                listed = wf_unpack_e6m10(rword >> 16u);
                if (k < count && listed > 0.0)
                    saw_valid_regir = true;
            }
            else if (use_bvh)
            {
                float u_bvh = fract(u0_bvh + float(m) / float(loop_n));
                k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, listed);
            }
            else
            {
                uint id = 0u;
                if (use_ids)
                {
                    uint slot = uint(wf_random(h) * 6.0);
                    if (slot < 3u)
                        id = ids[slot];
                }
                if (id != 0u)
                {
                    k = id - 1u;
                    lookup = near;
                }
                else if (near && wf_secondary_near_draw(paired, m, h))
                    k = use_grid_near ? wf_grid_near_draw(near_at, wf_random(h), listed) : wf_near_draw(near_at, wf_random(h), listed);
                else
                {
                    uint bucket = min(uint(wf_random(h) * float(count)), count - 1u);
                    k = wf_random(h) < wf_lamp_float(alias_at + 2u * bucket) ? bucket :
                        wf_lamp_word(alias_at + 2u * bucket + 1u);
                    lookup = near;
                }
            }
            if (k >= count || (use_bvh && !(listed > 0.0)))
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
            float chance;
            if (use_bvh)
                chance = listed;
            else
            {
                if (lookup)
                    listed = use_grid_near ? wf_grid_near_chance(near_at, k) : wf_near_chance(near_at, k);
                float powered = wf_lamp_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
                chance = near ? 0.5 * (powered + listed) : powered;
                if (use_ids)
                    chance = original_share * chance + dot(vec3(equal(ids, uvec3(k + 1u))), vec3(1.0 / 6.0));
            }
            float q = chance * density;
            float brdf_ratio = target / max(f_lum, 1.0e-12);
            float max_w = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                ? min(16.0 * bound, 32.0)
                : (bound * min(brdf_ratio, 8.0)) / max(chance, 1.0e-6);
            float weight = q > 0.0 ? min(target / q, max_w) : 0.0;
            if (!(weight > 0.0) || isinf(weight))
                continue;
            sum += weight;
            if (wf_random(h) * sum < weight)
            {
                chosen_target = target;
                chosen_f = f;
                chosen_y = y;
                chosen_k = k;
            }
        }
    }
    if (!(chosen_target > 0.0))
        return;
    if (paired)
    {
        float keep = wf_secondary_shadow_probability(sum / denom_candidates);
        if (keep < 1.0)
        {
            if (wf_random(h) >= keep)
                return;
            sum /= keep;
        }
    }
    else if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && sum < 0.00025 * denom_candidates)
        return;
    vec3 ray = chosen_y - origin;
    float length_to = length(ray);
    if (!(length_to > 0.0))
        return;
    vec3 e = chosen_f * (sum / (denom_candidates * chosen_target)) *
        wf_visible(origin, ray / length_to, length_to, v.cone);
    vec3 to_l = chosen_y - v.p;
    if (dot(to_l, to_l) > 0.0)
    {
        diffuse = e * pt_diffuse_share(v, normalize(to_l));
        if (any(isnan(diffuse)) || any(isinf(diffuse)))
            diffuse = vec3(0.0);
        if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            float rad_lum = wf_luminance(sharc_albedo * diffuse);
            if (rad_lum > 4.5)
                diffuse *= 4.5 / rad_lum;
        }
        winner = chosen_k;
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
            vec3 sun_through = wf_visible(s_orig, l, lt2_sun_reach(sun), v.cone);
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
        vis = wf_path_visible(l_orig, to / d, reach, v.cone, c.skip, c.emitter);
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
    for (uint step = 0u; step < total_eval; ++step)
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
        SecDiffChangingCand cand;
        if (!sec_diff_eval_changing_cand(v, sharc_albedo, row, t_share, h, cand))
            continue;
        if (!is_ris)
        {
            sec_diff_commit_changing_cand(v, sharc_albedo, origin, cand, 1.0, diffuse);
        }
        else
        {
            float w = cand.target / prob;
            if (!(w > 0.0) || isinf(w))
                continue;
            w_sum += w;
            if (wf_random(h) * w_sum < w)
                win = cand;
        }
    }
    if (!exact_all && win.target > 0.0 && w_sum > 0.0 && !isinf(w_sum))
    {
        float W = w_sum / (2.0 * win.target);
        sec_diff_commit_changing_cand(v, sharc_albedo, origin, win, W, diffuse);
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

    int candidates = playable && lt2_sun_count() > 0 ? 2 : 4;
    bool paired = false;
#if !SER_MODEL_HIT
    if ((own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
    {
        pt_secondary_receiver(v.triangle, v.v);
        candidates = pt_secondary_key != 0u ? max(own.read.z, 1) : 4;
    }
    else
#endif
    {
        pt_secondary_key = 0u;
        paired = WF_SECONDARY_BUDGET != 0 && playable;
        if (paired)
            candidates = 2;
    }

    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    float r_share = 1.0 - t_share;
    vec3 diffuse;
    uint winner;
    sec_diff_static_lamps(v, sharc_albedo, origin, h, candidates, paired, diffuse, winner);
    if (t_share > 0.0)
        diffuse *= r_share;
#if !SER_MODEL_HIT
    if (pt_secondary_key != 0u && winner != LT2_BAKE_NO_LAMP)
        pt_secondary_record(winner, wf_luminance(sharc_albedo * diffuse));
#endif
    sec_diff_direct_suns_and_changing(v, sharc_albedo, origin, h, diffuse);

    vec3 rad = sharc_albedo * diffuse;
    vec3 sharc_rad = rad;

    // Hand off sky + SHaRC multi-bounce probe to .rgen's hardware RT hObj2 (ZERO inline rayQueryEXT mb_ray in .rchit!).
    bool want_sky = lt2_sky_tag_count() > 0u &&
        (lt2_buffers[WF_BUF_COUNTS].words[12] != 0u || !playable);
    float dyn_sky_rr = 1.0;
    if (want_sky && !sharc_eligible && playable && hit_t > 1.5)
    {
        if ((wf_next(h) & 1u) != 0u)
            want_sky = false;
        else
            dyn_sky_rr = 2.0;
    }
    bool sharc_on = (own.seed.w & WF_FLAG_SHARC) != 0u;
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
    bool do_sharc_acc = sharc_eligible && sharc_on && all(greaterThan(out_rt, vec3(0.99)));
    float mb_albedo = max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b));
    float mb_p = do_sharc_acc
        ? (playable ? (mb_albedo >= 0.02 ? clamp(mb_albedo, 0.20, 0.85) : 0.0) : 1.0)
        : 0.0;
    bool want_mb = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);

    bool first_diffuse = (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    bool gi_cap = first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u;

    vec4 media_b1 = pt_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h));

    if (want_sky || want_mb)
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
        vec3 b_w = want_sky
            ? min(sharc_albedo * dshare * dyn_sky_rr, vec3(2.0))
            : min((sharc_albedo / max(mb_p, 0.20)) * dshare, vec3(0.92));

        if (dot(hemi_face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))) &&
            !any(isnan(b_w)) && !any(isinf(b_w)))
        {
            vec3 leg1_rad = rad * media_b1.a + media_b1.rgb;
            if (gi_cap)
            {
                payload.wt_th = ser_pack_wt_th(out_rt * b_w * media_b1.a, out_rt * leg1_rad);
                payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(sharc_rad));
            }
            else
            {
                wf_result_add(ray_idx, out_pw * out_rt * leg1_rad);
                payload.wt_th = ser_pack_wt_th(out_pw * out_rt * b_w * media_b1.a, do_sharc_acc ? b_w : vec3(0.0));
                if (do_sharc_acc)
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
                (do_sharc_acc ? SER_PAY_FLAG_B2_SHARC_ACC : 0u) |
                (gi_cap && x2_glossy_flag ? SER_PAY_FLAG_X2_GLOSSY : 0u) |
                (gi_cap ? (x2_r8 << SER_PAY_X2_ROUGH_SHIFT) : 0u) |
                ((gi_cap || do_sharc_acc) ? (wf_pack_bump16(v.face) << 16u) : 0u);
            return;
        }
    }

    if (sharc_eligible && sharc_on)
    {
        float s_lum = wf_luminance(sharc_rad);
        vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
        wf_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        // Only re-query SHaRC on refresh rays (non-refresh rays already missed in .rgen).
        if (hit_t >= 0.06 && ((ray_idx ^ own.seed.x) & 31u) == 0u)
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

    if ((own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
        pt_vote_random = pcg4d(uvec4(ray_idx, own.seed.x, ray_idx, 0x564f5445u)).yz;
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

#else // !SER_DIFFUSE_ONLY (Full Specular / Glossy / Bounce-2 / Water / Glass Closest-Hit Stage)

// Wave 13C: Secondary direct sun & dynamic changing-light evaluation with full parity for:
//   - Astra §3 species-exact PBR_SURF_FOLIAGE_THIN energy conservation (R = 1 - T front, T back,
//     retail linear albedo hue, strictly non-emissive when shadowed, zero ambient fill)
//   - Wave 12C physical finite-area emitters (LT2_LIGHT_RECTANGLE / LT2_LIGHT_CAPSULE) with
//     exact emitter-local sample point reuse, crisp glossy reflection roughness/cap, and O(1) Vose RIS.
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
            vec3 sun_through = wf_visible(s_orig, l, lt2_sun_reach(sun), v.cone);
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
        vis = wf_path_visible(l_orig, to / d, reach, v.cone, c.skip, c.emitter);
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

void sec_direct_suns_and_changing(PtVertex v, vec3 origin, bool specular_path, bool delta, bool is_bounce2,
    inout uint h, inout vec3 diffuse, inout vec3 specular)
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
    uint M = (!is_bounce2 && specular_path && range.y >= 4u) ? 4u : 2u;
    uint total_eval = exact_all ? range.y : ((flashlight != 0xffffffffu ? 1u : 0u) + M);
    SecChangingCand win;
    win.target = 0.0;
    float w_sum = 0.0;
    for (uint step = 0u; step < total_eval; ++step)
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
        SecChangingCand cand;
        if (!sec_eval_changing_cand(v, row, specular_path, delta, t_share, h, cand))
            continue;
        if (!is_ris)
        {
            sec_commit_changing_cand(v, origin, cand, 1.0, specular_path, delta, diffuse, specular);
        }
        else
        {
            float w = cand.target / prob;
            if (!(w > 0.0) || isinf(w))
                continue;
            w_sum += w;
            if (wf_random(h) * w_sum < w)
                win = cand;
        }
    }
    if (!exact_all && win.target > 0.0 && w_sum > 0.0 && !isinf(w_sum))
    {
        float W = w_sum / (float(M) * win.target);
        sec_commit_changing_cand(v, origin, win, W, specular_path, delta, diffuse, specular);
    }
}

// Wave 8D + Wave 10C + Wave 17A + Wave 25A secondary shading: Kulla-Conty / Turquin multiscatter GGX
// + roughness-gated (<0.25) true 2nd-bounce Hardware SER specular/glossy continuation
// (HALO_PT_SPEC_MULTIBOUNCE) with rough diffuse hits handing off SHaRC multi-bounce cleanly to .rgen.
void sec_shade_vertex_pbr(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool b2_can_sharc,
    bool spec_capture, float hit_t, float ray_cone_y, bool is_bounce2, bool hit_is_nee_emitter)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool full_ser_b2_on = !is_bounce2 && (own.seed.w & SER_OWN_FLAG_BOUNCE2) != 0u;
    bool spec_mb_on = !is_bounce2 && (own.seed.w & SER_OWN_FLAG_SPEC_MULTIBOUNCE) != 0u;
    bool no_inline_mb = (own.read.w & WF_READ_FLAG_SER_NO_INLINE_MB) != 0;
    // Keep tight [0.03, 0.12] rolloff ONLY for NEE-sampled radiosity emitters (prevents double-counting);
    // non-NEE emissive models (e.g., door lock lights, consoles) reflect cleanly on glossy floors!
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
    // Wave 27: Route smooth glossy 2nd bounces (<0.22) strictly through coherent Hardware SER
    // Phase 2 (hObj2) and terminate medium/satin bounces (>=0.22) cleanly into Fast-Reacting SHaRC
    // instead of tracing incoherent inline rayQueryEXT + full PBR inside .rchit.
    bool smooth_spec_b2 = spec_mb_on && glossy_surface && v.roughness < 0.22 &&
        fresnel_peak >= 0.04 && spec_thru_peak >= 0.022;

    bool is_glossy_conductor = f0_peak >= 0.20 && v.roughness < (spec_mb_on ? 0.22 : 0.45);
    if ((specular_path && is_glossy_conductor) || smooth_spec_b2)
        sharc_eligible = false;

    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    uint winner;
    bool want_glossy_b2 = !spec_mb_on && !is_bounce2 &&
        ((specular_path && !sharc_eligible && v.roughness < 0.45 &&
          any(greaterThan(max(orig_f0, orig_f90), vec3(0.05)))) ||
         (is_glossy_conductor && (specular_path || hit_t < 12.0))) &&
        wf_luminance(vec3(pw_h) * vec3(rt_h) * max(v.f0, v.f90)) >= 0.010;
    bool playable_bounce = playable && !delta;
    int candidates = playable_bounce && (is_bounce2 || lt2_sun_count() > 0) ? 2 : 4;
    bool paired = false;
    if (!is_bounce2 && (own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
    {
        pt_secondary_receiver(v.triangle, v.v);
        candidates = pt_secondary_key != 0u ? max(own.read.z, 1) : 4;
    }
    else
    {
        pt_secondary_key = 0u;
        paired = !is_bounce2 && WF_SECONDARY_BUDGET != 0 && playable_bounce;
        if (paired)
            candidates = 2;
    }
    float t_share = v.foliage ? clamp(v.foliage_trans, 0.0, 0.50) : 0.0;
    float r_share = 1.0 - t_share;
    wf_secondary_static_lamps(v, origin, h, candidates, paired, want_glossy_b2, diffuse, specular, winner);
    if (t_share > 0.0)
        diffuse *= r_share;
    if (!is_bounce2 && pt_secondary_key != 0u && winner != LT2_BAKE_NO_LAMP)
        pt_secondary_record(winner, wf_luminance(v.diffuse * diffuse + specular));
    sec_direct_suns_and_changing(v, origin, specular_path, delta, is_bounce2, h, diffuse, specular);

    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    float rough_metal_w = smoothstep(0.35, 0.65, v.roughness);
    vec3 sharc_albedo = v.diffuse + orig_f0 * (0.45 * rough_metal_w);
    f16vec3 sharc_rad_h = wf_to_f16_rad(sharc_albedo * diffuse);

    bool b2_sharc_hit = false;
    if (is_bounce2 && b2_can_sharc && !v.foliage && (own.seed.w & WF_FLAG_SHARC) != 0u && hit_t >= 0.06)
    {
        vec3 qp2 = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
        vec3 cached2;
        if (sharc_query(qp2, v.face, pass.camera[0].xyz, cached2) ||
            sharc_query_lod(v.p, v.face, pass.camera[0].xyz, 1, cached2))
        {
            rad_h = wf_to_f16_rad(vec3(em_h) + specular + cached2);
            sharc_rad_h = wf_to_f16_rad(cached2);
            b2_sharc_hit = true;
        }
    }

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

    bool want_sky = !want_ser_b2 && !b2_sharc_hit && lt2_sky_tag_count() > 0u &&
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
    float mb_p_used = 1.0;
    if (!want_ser_b2 && !is_bounce2 && sharc_eligible && !(want_glossy_b2 && is_glossy_conductor) &&
        (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float mb_albedo = max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b));
        float mb_p = playable
            ? (mb_albedo >= 0.02 ? clamp(mb_albedo, 0.20, 0.85) : 0.0)
            : 1.0;
        mb_p_used = max(mb_p, 0.20);
        want_multibounce = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);
    }
    bool want_glossy_b2_inline = !want_ser_b2 && !is_bounce2 && want_glossy_b2;
    if (want_ser_b2 || want_sky || want_multibounce || want_glossy_b2_inline)
    {
        float f_lobe = clamp(f0_peak, 0.0, 1.0);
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
        else if (want_glossy_b2_inline && !want_sky && !want_multibounce)
        {
            chance = 1.0;
            glossy = true;
        }
        else if (want_glossy_b2_inline)
        {
            float spec_share = f_lobe / max(f_lobe + diff_e, 1.0e-4);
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
            float diff_pdf = (want_ser_b2 || want_sky || want_glossy_b2_inline) ? max(1.0 - chance, 0.08) : 1.0;
            b_w = v.diffuse * pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray) / diff_pdf;
        }
        bool offloaded_mb = !want_ser_b2 && no_inline_mb && !is_bounce2 && want_multibounce &&
            !glossy && !want_glossy_b2_inline && all(greaterThan(vec3(rt_h), vec3(0.99)));
        if (want_ser_b2 || offloaded_mb)
        {
            vec3 handoff_w = b_w;
            bool ok_handoff = false;
            float inv_rr = 1.0;
            if (offloaded_mb)
            {
                vec3 dshare = pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray);
                handoff_w = want_sky
                    ? min(sharc_albedo * dshare * dyn_sky_rr, vec3(2.0))
                    : min((sharc_albedo / mb_p_used) * dshare, vec3(0.92));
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
                vec3 b2_thru = offloaded_mb ? (vec3(pw_h) * vec3(rt_h) * handoff_w)
                    : min(vec3(pw_h) * vec3(rt_h) * handoff_w * inv_rr, vec3(thru_cap));
                vec3 b2_local_thru = offloaded_mb ? (vec3(rt_h) * handoff_w)
                    : min(vec3(rt_h) * handoff_w * inv_rr, vec3(thru_cap));
                vec3 b2_sharc_w = offloaded_mb ? handoff_w : min(handoff_w * inv_rr, vec3(2.5));
                vec4 media_b1 = pt_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h));
                vec3 leg1_rad = vec3(rad_h) * media_b1.a + media_b1.rgb;
                b2_thru *= media_b1.a;
                b2_local_thru *= media_b1.a;
                bool first_diffuse = !specular_path && (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
                bool gi_cap = first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u;
                bool defer_init = gi_cap || spec_capture;
                bool do_sharc_acc = offloaded_mb || (sharc_eligible && !glossy &&
                    (own.seed.w & WF_FLAG_SHARC) != 0u && all(greaterThan(vec3(rt_h), vec3(0.99))));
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
                payload.cone_y = offloaded_mb ? wf_cone_spread(1.0 / LT2_BAKE_PI)
                    : (term_delta ? (ray_cone_y * 1.5)
                        : max(glossy ? (v.roughness * v.roughness) : wf_cone_spread(1.0 / LT2_BAKE_PI),
                            ray_cone_y * 1.5));
                payload.seed_h = h;
                uint x2_r8 = uint(clamp(round(v.roughness * 255.0), 0.0, 255.0));
                bool x2_glossy_flag = glossy_surface && v.roughness < 0.35;
                payload.ser_flags = SER_PAY_FLAG_BOUNCE2_NEXT |
                    (offloaded_mb ? SER_PAY_FLAG_B2_SHARC_ONLY
                        : ((glossy ? SER_PAY_FLAG_B2_GLOSSY : 0u) | (term_delta ? SER_PAY_FLAG_B2_DELTA : 0u))) |
                    (defer_init ? SER_PAY_FLAG_B2_DEFER_INIT : 0u) |
                    (do_sharc_acc ? SER_PAY_FLAG_B2_SHARC_ACC : 0u) |
                    (defer_init && x2_glossy_flag ? SER_PAY_FLAG_X2_GLOSSY : 0u) |
                    (defer_init ? (x2_r8 << SER_PAY_X2_ROUGH_SHIFT) : 0u) |
                    ((defer_init || do_sharc_acc) ? (wf_pack_bump16(v.face) << 16u) : 0u);
                return;
            }
        }
        else if (dot(hemi_face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))))
        {
            vec3 sky = want_sky ? lt2_sky_tag(b_ray) : vec3(0.0);
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(vec3(pw_h) * vec3(rt_h) * b_w * sky) >= 0.0004);
            bool need_mb_ray = !no_inline_mb && want_multibounce && !glossy;
            bool need_glossy_b2_ray = want_glossy_b2_inline && glossy;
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
                    if (wf_blocks(bq, b_ray, glass))
                        rayQueryConfirmIntersectionEXT(bq);
                    else if (glass != 0u)
                        nearest_glass = min(nearest_glass, rayQueryGetIntersectionTEXT(bq, false));
                }
                if (rayQueryGetIntersectionTypeEXT(bq, true) == gl_RayQueryCommittedIntersectionNoneEXT)
                {
                    if (need_sky_ray || (need_glossy_b2_ray && want_sky) || (need_mb_ray && lt2_sky_tag_count() > 0u))
                    {
                        vec3 miss_sky = want_sky ? vec3(sky_h) : lt2_sky_tag(b_ray);
                        if (need_glossy_b2_ray && want_sky)
                            miss_sky = wf_sample_captured_sky(b_ray, term_delta, b_cone.y, miss_sky);
                        else if (want_sky)
                            miss_sky = wf_diffuse_sky(b_ray, miss_sky);
                        vec3 through = nearest_glass <= LT2_BAKE_REACH ?
                            wf_transmission(b_origin, b_ray, LT2_BAKE_REACH, b_cone) : vec3(1.0);
                        vec3 sky_add = vec3(b_w_h) * miss_sky * through * dyn_sky_rr;
                        if (need_glossy_b2_ray)
                        {
                            float sky_cap = playable ? (v.roughness < 0.15 ? 12.0 : 8.0) : 24.0;
                            float sl = wf_luminance(sky_add);
                            if (sl > sky_cap)
                                sky_add *= sky_cap / sl;
                        }
                        rad_h = wf_to_f16_rad(vec3(rad_h) + sky_add);
                        if (!glossy)
                            sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + sky_add);
                    }
                }
                else if (need_mb_ray || need_glossy_b2_ray)
                {
                    float bt = rayQueryGetIntersectionTEXT(bq, true);
                    uint bsbt = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(bq, true));
                    uint bmesh = bsbt & (HIT_MESHES - 1u);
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
                                    if (v.roughness < 0.08 && bmat < LT2_MATERIALS_MOST)
                                    {
                                        uint eat = HIT_EVALS + bmat * 32u;
                                        b_emit = max(uintBitsToFloat(uvec3(
                                            table.words[eat + 28u], table.words[eat + 29u], table.words[eat + 30u])), vec3(0.0));
                                        b_emit *= (1.0 - smoothstep(0.0, 0.08, v.roughness));
                                    }
                                    float sharc_cap = v.roughness < 0.15 ? 8.0 : 6.0;
                                    vec3 b2_rad = b_emit + (have_sharc ? min(brad, vec3(sharc_cap)) :
                                        (want_sky ? lt2_sky_tag(bface) * 0.12 : vec3(0.0)));
                                    if (any(greaterThan(b2_rad, vec3(0.0))))
                                    {
                                        vec3 through = nearest_glass <= bt ? wf_transmission(b_origin, b_ray, bt, b_cone) : vec3(1.0);
                                        vec3 b2_add = min(vec3(b_w_h), vec3(1.6)) * b2_rad * through;
                                        float b2_cap = playable ? (v.roughness < 0.15 ? 12.0 : 6.0) : 24.0;
                                        float b2_lum = wf_luminance(b2_add);
                                        if (b2_lum > b2_cap)
                                            b2_add *= b2_cap / b2_lum;
                                        rad_h = wf_to_f16_rad(vec3(rad_h) + b2_add);
                                    }
                                }
                                else if (need_mb_ray && have_sharc)
                                {
                                    vec3 through = nearest_glass <= bt ? wf_transmission(b_origin, b_ray, bt, b_cone) : vec3(1.0);
                                    float mb_p_hit = playable
                                        ? clamp(max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b)), 0.20, 0.85)
                                        : 1.0;
                                    vec3 mb_w = min((sharc_albedo / mb_p_hit) * pt_diffuse_share(v, fol_transmit ? -b_ray : b_ray), vec3(0.92));
                                    vec3 mb_add = mb_w * min(brad, vec3(8.0)) * through;
                                    rad_h = wf_to_f16_rad(vec3(rad_h) + mb_add);
                                    sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + mb_add);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    vec3 rad = vec3(rad_h);
    vec3 sharc_rad = vec3(sharc_rad_h);
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
    if (is_bounce2)
    {
        if (!b2_sharc_hit && sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
        {
            float s_lum = wf_luminance(sharc_rad);
            vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
            wf_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        }
        uint b2_sf = payload.ser_flags;
        bool b2_glossy = (b2_sf & SER_PAY_FLAG_B2_GLOSSY) != 0u;
        bool b2_defer_init = (b2_sf & SER_PAY_FLAG_B2_DEFER_INIT) != 0u;
        bool b2_sharc_acc = (b2_sf & SER_PAY_FLAG_B2_SHARC_ACC) != 0u;
        if ((b2_sf & LT2_SER_PAY_FLAG_NO_MEDIA) == 0u)
        {
            vec4 media_b2 = pt_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h));
            rad = rad * media_b2.a + media_b2.rgb;
        }
        float b2_cap = playable ? (b2_glossy ? 10.0 : 6.0) : 24.0;
        vec3 rad_th = max(out_rt * rad, vec3(0.0));
        if (any(isnan(rad_th)) || any(isinf(rad_th)))
            rad_th = vec3(0.0);
        if (!b2_defer_init)
        {
            vec3 contrib = max(out_pw * rad_th, vec3(0.0));
            if (any(isnan(contrib)) || any(isinf(contrib)))
                contrib = vec3(0.0);
            float c_lum = wf_luminance(contrib);
            if (c_lum > b2_cap)
                contrib *= b2_cap / c_lum;
            wf_result_add(ray_idx, contrib);
        }
        if (b2_defer_init || b2_sharc_acc)
            payload.b2_origin = vec3(wf_to_f16_rad(rad_th));
        return;
    }
    payload.ser_flags = 0u;
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        if (!want_ser_b2 || b2_peak < 0.008)
        {
            float s_lum = wf_luminance(sharc_rad);
            vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
            wf_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        }
        if (hit_t >= 0.06 && !specular_path && !is_glossy_conductor && ((ray_idx ^ own.seed.x) & 31u) == 0u)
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
        vec4 media_b1 = pt_media_eval_bounce(gl_WorldRayOriginEXT, -v.v, hit_t, wf_random(h));
        rad = rad * media_b1.a + media_b1.rgb;
        sharc_rad = sharc_rad * media_b1.a + media_b1.rgb;
    }
    bool first_diffuse = (packed_flags & WF_RAY_FLAG_SPECULAR) == 0u &&
        (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    if (first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        uint pt_meta = ((own.read.w & WF_READ_FLAG_RESTIR_PT) != 0)
            ? wf_pt_pack_meta(v.roughness, glossy_surface && v.roughness < 0.35,
                want_glossy_b2_inline, want_multibounce || want_glossy_b2_inline)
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

void main()
{
    uint ray_idx = payload.ray_idx;
    uint packed_flags = payload.packed_flags;
    uint h = payload.seed_h;
    bool is_bounce2 = (payload.ser_flags & SER_PAY_FLAG_IS_BOUNCE2) != 0u;
    vec3 weight_f, through_f;
    ser_unpack_wt_th(payload.wt_th, weight_f, through_f);
    vec2 cone = vec2(payload.cone_x, payload.cone_y);
    vec3 dir = gl_WorldRayDirectionEXT;
    float hit_t = gl_HitTEXT;
    vec2 h_bary = attribs;

    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool delta = specular_path && (packed_flags & WF_RAY_FLAG_DELTA) != 0u;
    bool spec_capture = !is_bounce2 && wf_spec_capture(packed_flags, cone.y);
    ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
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
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)];
        uint first = attributes + index * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        normal[corner] = wf_to_f16_nrm(lt2_unfold(unpackSnorm2x16(table.words[first + 2u])));
        if (specular_path)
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
    if (specular_path)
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
    bool sharc_eligible = !specular_path || (!delta && cone.y >= 0.25);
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

    if (!is_bounce2 && !sharc_eligible && !delta && !v.foliage && cone.y >= 0.09 && v.roughness >= 0.75 &&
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
                vec4 media_c = pt_media_eval_bounce(gl_WorldRayOriginEXT, dir, hit_t, wf_random(h));
                cached_rad = cached_rad * media_c.a + media_c.rgb;
                if (spec_capture)
                    wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), through_f * cached_rad, v.face);
                else
                    wf_result_add(ray_idx, weight_f * through_f * cached_rad);
                return;
            }
        }
    }
    if (!is_bounce2 && (own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
        pt_vote_random = pcg4d(uvec4(ray_idx, own.seed.x, ray_idx, 0x564f5445u)).yz;
    sec_shade_vertex_pbr(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, true, spec_capture, hit_t, cone.y, is_bounce2,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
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
    bool sharc_eligible = is_still_scenery && (!specular_path || (!delta && cone.y >= 0.25));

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

    if (!is_bounce2 && is_still_scenery && !sharc_eligible && !delta && !v.foliage && cone.y >= 0.09 && v.roughness >= 0.75 &&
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
                vec4 media_c = pt_media_eval_bounce(gl_WorldRayOriginEXT, dir, hit_t, wf_random(h));
                cached_rad = cached_rad * media_c.a + media_c.rgb;
                if (spec_capture)
                    wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), through_f * cached_rad, v.face);
                else
                    wf_result_add(ray_idx, weight_f * through_f * cached_rad);
                return;
            }
        }
    }
    sec_shade_vertex_pbr(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, is_still_scenery, spec_capture, hit_t, cone.y, is_bounce2,
        (pbr_mat_flags(material) & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
#endif
}

#endif // SER_DIFFUSE_ONLY
