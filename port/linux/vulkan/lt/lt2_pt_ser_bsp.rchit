// True Multi-Stage NVIDIA Hardware SER BSP Closest-Hit Stage:
// Independent register budget (PBR_EVAL_BSP_ONLY + wf_shade_secondary_vertex — zero
// model material/skinning, zero BVH traversal) invoked in hardware-reordered mat_id-coherent warps.
#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_ray_tracing : require
#extension GL_KHR_shader_subgroup_basic : enable
#extension GL_KHR_shader_subgroup_ballot : enable
#extension GL_KHR_shader_subgroup_arithmetic : enable
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : enable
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
#define PBR_EVAL_BSP_ONLY
#include "pt_eval_pbr.glsl"
#define WF_NEED_RAY_OPS
#define WF_NEED_LAMPS
#define WF_NEED_LIGHTS_DIRECT
#define WF_USE_PT_SECONDARY
#define WF_USE_SHARC
#define WF_NEED_SECONDARY_SHADE
#define WF_SECONDARY_FAST_LAMP
#include "lt2_pt_wf_common.glsl"
#include "lt2_pt_ser_payload.glsl"

layout(location = 0) rayPayloadInEXT SerPayload payload;
hitAttributeEXT vec2 attribs;
layout(shaderRecordEXT) buffer SbtMesh
{
    uint mesh;
} sbt_data;

// Wave 8D + Wave 10C secondary shading: Kulla-Conty / Turquin multiscatter GGX energy compensation
// + true 2-bounce Russian-roulette-gated NVIDIA Hardware SER diffuse + glossy GI continuation
// for hardware-reordered SER BSP hits (Forerunner brushed metal corridors, PoA steel halls, caves).
void sec_shade_vertex_pbr(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool spec_capture, float hit_t,
    float ray_cone_y, bool is_bounce2)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    bool ser_b2_on = !is_bounce2 && (own.seed.w & SER_OWN_FLAG_BOUNCE2) != 0u;
    float em_w = delta ? 1.0 : (specular_path ? (1.0 - smoothstep(0.03, 0.12, sqrt(max(ray_cone_y, 0.0)))) : 0.0);
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);

    // Kulla-Conty / Turquin multiscatter GGX energy compensation:
    //   M_ms = 1 + F0 * (1 / E_ss(NoV, roughness) - 1)
    vec3 orig_f0 = v.f0;
    vec3 orig_f90 = v.f90;
    float f0_peak = max(orig_f0.r, max(orig_f0.g, orig_f0.b));
    bool glossy_surface = any(greaterThan(max(orig_f0, orig_f90), vec3(0.0)));
    bool pure_mirror = glossy_surface && all(equal(min(orig_f0, orig_f90), vec3(1.0)));
    if (glossy_surface && !pure_mirror && v.roughness > 0.02)
    {
        float sec_nv = clamp(dot(v.n, v.v), 0.0, 1.0);
        vec4 rk = v.roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
        float ak = min(rk.x * rk.x, exp2(-9.28 * sec_nv)) * rk.x + rk.y;
        vec2 abk = vec2(-1.04, 1.04) * ak + rk.zw;
        float e_ss = clamp(abk.x + abk.y, 0.22, 1.0);
        vec3 f_ms = min(vec3(1.0) + orig_f0 * (1.0 / e_ss - 1.0), vec3(2.2));
        v.f0 = orig_f0 * f_ms;
        v.f90 = orig_f90 * f_ms;
    }

    bool is_glossy_conductor = f0_peak >= 0.20 && v.roughness < 0.45;
    if (specular_path && is_glossy_conductor)
        sharc_eligible = false;

    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    uint winner;
    bool want_glossy_b2 = !is_bounce2 &&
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
    wf_secondary_static_lamps(v, origin, h, candidates, paired, want_glossy_b2, diffuse, specular, winner);
    if (!is_bounce2 && pt_secondary_key != 0u && winner != LT2_BAKE_NO_LAMP)
        pt_secondary_record(winner, wf_luminance(v.diffuse * diffuse + specular));
    vec2 unused_wl = vec2(0.0);
    wf_direct_suns_and_changing(v, origin, h, false, diffuse, specular, unused_wl);

    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    float rough_metal_w = smoothstep(0.35, 0.65, v.roughness);
    vec3 sharc_albedo = v.diffuse + orig_f0 * (0.45 * rough_metal_w);
    f16vec3 sharc_rad_h = wf_to_f16_rad(sharc_albedo * diffuse);

    // At bounce 2, check SHaRC for bounce 3+ + sky (replaces diffuse portion only to avoid double-counting).
    bool b2_sharc_hit = false;
    if (is_bounce2 && sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u && hit_t >= 0.06)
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

    float spec_e = max(v.f0.r, max(v.f0.g, v.f0.b));
    float diff_e = max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b));
    bool want_ser_b2 = ser_b2_on && (spec_e + diff_e) >= 0.005;
    float b2_peak = 0.0;

    bool want_sky = !ser_b2_on && !b2_sharc_hit && lt2_sky_tag_count() > 0u &&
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
    if (!ser_b2_on && !is_bounce2 && sharc_eligible && !(want_glossy_b2 && is_glossy_conductor) &&
        (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float mb_albedo = max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b));
        float mb_p = playable
            ? (mb_albedo >= 0.02 ? clamp(mb_albedo, 0.20, 0.85) : 0.0)
            : 1.0;
        want_multibounce = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);
    }
    bool want_glossy_b2_inline = !ser_b2_on && !is_bounce2 && want_glossy_b2;
    if (want_ser_b2 || want_sky || want_multibounce || want_glossy_b2_inline)
    {
        float f_lobe = clamp(f0_peak, 0.0, 1.0);
        float chance;
        bool glossy;
        if (want_ser_b2)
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
            b_ray = wf_cosine(v.n, wf_random_pair(h));
            float diff_pdf = (want_ser_b2 || want_sky || want_glossy_b2_inline) ? max(1.0 - chance, 0.08) : 1.0;
            b_w = v.diffuse * pt_diffuse_share(v, b_ray) / diff_pdf;
        }
        if (want_ser_b2)
        {
            if (dot(v.face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))))
            {
                vec3 raw_thru = vec3(pw_h) * vec3(rt_h) * b_w;
                b2_peak = max(raw_thru.r, max(raw_thru.g, raw_thru.b));
                if (b2_peak >= 0.008)
                {
                    float p_rr = clamp(b2_peak, 0.15, 0.85);
                    if (wf_random(h) < p_rr)
                    {
                        float inv_rr = 1.0 / p_rr;
                        float thru_cap = glossy ? 3.5 : 2.5;
                        vec3 b2_thru = min(raw_thru * inv_rr, vec3(thru_cap));
                        vec3 b2_local_thru = min(vec3(rt_h) * b_w * inv_rr, vec3(thru_cap));
                        vec3 b2_sharc_w = min(b_w * inv_rr, vec3(2.5));
                        bool first_diffuse = !specular_path && (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
                        bool gi_cap = first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u;
                        bool defer_init = gi_cap || spec_capture;
                        bool do_sharc_acc = sharc_eligible && !glossy &&
                            (own.seed.w & WF_FLAG_SHARC) != 0u && all(greaterThan(vec3(rt_h), vec3(0.99)));
                        if (defer_init)
                        {
                            if (spec_capture)
                            {
                                ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
                                imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], wf_res_coord(ray_pixel),
                                    wf_res_pack_pos(vec4(v.p, max(hit_t, 1.0e-4)), v.face, 1u, 0.0, true));
                            }
                            payload.wt_th = ser_pack_wt_th(b2_local_thru, vec3(rt_h) * vec3(rad_h));
                            payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(vec3(rt_h) * vec3(sharc_rad_h)));
                        }
                        else
                        {
                            wf_result_add(ray_idx, vec3(pw_h) * vec3(rt_h) * vec3(rad_h));
                            payload.wt_th = ser_pack_wt_th(b2_thru, do_sharc_acc ? b2_sharc_w : vec3(0.0));
                            if (do_sharc_acc)
                                payload.nearest_glass = uintBitsToFloat(wf_pack_rgb9e5(vec3(sharc_rad_h)));
                        }
                        payload.b2_origin = origin;
                        payload.b2_dir_oct = packSnorm2x16(wf_oct_encode(b_ray));
                        payload.cone_x = v.cone.x;
                        payload.cone_y = term_delta ? (ray_cone_y * 1.8)
                            : max(glossy ? (v.roughness * v.roughness) : wf_cone_spread(1.0 / LT2_BAKE_PI),
                                ray_cone_y * 1.8);
                        payload.seed_h = h;
                        payload.ser_flags = SER_PAY_FLAG_BOUNCE2_NEXT |
                            (glossy ? SER_PAY_FLAG_B2_GLOSSY : 0u) |
                            (term_delta ? SER_PAY_FLAG_B2_DELTA : 0u) |
                            (defer_init ? SER_PAY_FLAG_B2_DEFER_INIT : 0u) |
                            (do_sharc_acc ? SER_PAY_FLAG_B2_SHARC_ACC : 0u) |
                            ((defer_init || do_sharc_acc) ? (wf_pack_bump16(v.face) << 16u) : 0u);
                        return;
                    }
                }
            }
        }
        else if (dot(v.face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))))
        {
            vec3 sky = want_sky ? lt2_sky_tag(b_ray) : vec3(0.0);
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(vec3(pw_h) * vec3(rt_h) * b_w * sky) >= 0.0004);
            bool need_mb_ray = want_multibounce && !glossy;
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
                LT2_RAY_WALK(bq, rayQueryInitializeEXT(bq, scene, b_flags, wf_ray_mask, origin, 0.0, b_ray, LT2_BAKE_REACH))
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
                            wf_transmission(origin, b_ray, LT2_BAKE_REACH, b_cone) : vec3(1.0);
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
                                vec3 bp = origin + b_ray * bt;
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
                                        vec3 through = nearest_glass <= bt ? wf_transmission(origin, b_ray, bt, b_cone) : vec3(1.0);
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
                                    vec3 through = nearest_glass <= bt ? wf_transmission(origin, b_ray, bt, b_cone) : vec3(1.0);
                                    float mb_p_hit = playable
                                        ? clamp(max(sharc_albedo.r, max(sharc_albedo.g, sharc_albedo.b)), 0.20, 0.85)
                                        : 1.0;
                                    vec3 mb_w = min((sharc_albedo / mb_p_hit) * pt_diffuse_share(v, b_ray), vec3(0.92));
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
        float b2_cap = playable ? (b2_glossy ? 10.0 : 6.0) : 24.0;
        vec3 rad_th = out_rt * rad;
        if (!b2_defer_init)
        {
            vec3 contrib = out_pw * rad_th;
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
        if (!ser_b2_on || b2_peak < 0.008)
        {
            float s_lum = wf_luminance(sharc_rad);
            vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
            wf_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        }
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
    bool first_diffuse = (packed_flags & WF_RAY_FLAG_SPECULAR) == 0u &&
        (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    if (first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        wf_gi_store_init(ray_pixel, (-v.v) * ht, ht, out_rt * rad, v.face);
    }
    else if (spec_capture)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
#if WF_DIRECTIONAL
        vec3 reusable, local;
        wf_spec_split(out_rt * rad, out_rt * sharc_rad, playable ? 8.0 : 32.0, reusable, local);
        ivec2 rc = wf_res_coord(ray_pixel);
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc,
            wf_res_pack_pos(vec4(v.p, max(hit_t, 1.0e-4)), v.face, 1u, 0.0, true));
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
    if (pass.weather_params.x > 0.5 && pass.weather_params.x < 1.5 && pass.weather_params.z > 0.0)
    {
        lt2_weather_apply_surface(v.p, v.face, v.owner, v.n, v.roughness, v.f0, v.f90);
        if (dot(v.n, v.v) <= 0.0)
            v.n = v.face;
    }

    if (!is_bounce2 && !sharc_eligible && !delta && cone.y >= 0.09 && v.roughness >= 0.75 &&
        max(v.f0.r, max(v.f0.g, v.f0.b)) < 0.20 &&
        (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float cell_sz = sharc_cell_size(v.p, pass.camera[0].xyz);
        if (hit_t > cell_sz && wide >= cell_sz)
        {
            vec3 qp = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query_min(qp, v.face, pass.camera[0].xyz, 8u, cached_rad))
            {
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
        ray_idx, packed_flags, h, delta, sharc_eligible, spec_capture, hit_t, cone.y, is_bounce2);
}
