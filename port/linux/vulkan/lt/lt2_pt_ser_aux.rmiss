// Isolated Auxiliary Miss Stage for NVIDIA Hardware SER Bounce (Miss SBT slot 1):
// Invoked via hitObjectRecordMissNV(hAux, 1u, origin, 0.0, dir, hit_t) + hitObjectExecuteShaderNV
// ONLY on the tiny subset of bounce rays that cross transparent glass (nearest_glass <= hit_t)
// or glossy/mirror rays needing transparent glow meshes (wf_path_glow) or Lane I effects
// (lt2_effects_along). Keeping these rayQueryEXT walks, textureGrad/texelFetch ops, and
// 4 local-memory stack arrays out of lt2_pt_ser_bounce.rgen cuts .rgen SPIR-V by ~70% and
// keeps the 92.8% SHaRC fast path completely free of rayQueryEXT / stack-frame spills.
#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : enable
#define LT2_RAYGEN 1
#define WF_HAVE_FP16 1
#define LT2_OWN uvec4 seed; ivec4 full_corners; ivec4 read; uvec4 wf;
#include "lt2_common.glsl"
#include "lt2_material.glsl"
#include "lt2_lights.glsl"
#include "lt2_sky_tag.glsl"
#include "sky.glsl"
#include "hit_skinned.glsl"
#define WF_NEED_RAY_OPS
#include "lt2_pt_wf_common.glsl"
#include "lt2_ray_vis.glsl"

// Minimal helpers needed by lt2_glow_draw.glsl (avoids pulling material.glsl into Miss).
#define EVAL_CLASS_ENVIRONMENT 1u
#define EVAL_CLASS_MODEL 2u
#define EVAL_SELF_ILLUMINATION (1u << 12)
#define EVAL_REFLECTION (1u << 19)
#define EVAL_DYNAMIC_MIRROR (1u << 21)

vec4 eval_color(uint word)
{
    return unpackUnorm4x8(word).zyxw;
}

vec4 eval_texel(uint slot, vec2 st, vec2 dx, vec2 dy, bool point)
{
    slot = min(slot, HIT_TEXTURES - 1u);
    if (!point)
        return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx, dy);
    vec2 size = vec2(textureSize(hit_textures[nonuniformEXT(slot)], 0));
    float rho = max(length(dx * size), length(dy * size));
    int levels = textureQueryLevels(hit_textures[nonuniformEXT(slot)]);
    int level = clamp(int(floor(log2(max(rho, 1.0e-8)) + 0.5)), 0, levels - 1);
    ivec2 at = ivec2(floor(fract(st) * vec2(textureSize(hit_textures[nonuniformEXT(slot)], level))));
    return texelFetch(hit_textures[nonuniformEXT(slot)], at, level);
}

#include "lt2_glow_draw.glsl"
#define LT2_EFFECTS_NO_PROBES
#include "lt2_effects.glsl"
#include "lt2_pt_ser_payload.glsl"

// ser_flags bitmask passed from lt2_pt_ser_bounce.rgen into Miss SBT slot 1:
#define SER_AUX_FLAG_GLASS       (1u << 0u)
#define SER_AUX_FLAG_CRISP_GLASS (1u << 1u)
#define SER_AUX_FLAG_GLOW        (1u << 2u)
#define SER_AUX_FLAG_EFFECTS     (1u << 3u)
#define SER_AUX_FLAG_SKY         (1u << 4u)
#define SER_AUX_FLAG_SKY_GLOSSY  (1u << 5u)
#define SER_AUX_FLAG_SKY_DELTA   (1u << 6u)

layout(location = 0) rayPayloadInEXT SerPayload payload;

uint aux_glow_draw(uint instance, uint material)
{
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        instance * SCENE_INSTANCE_WORDS;
    uint submitted = (table.words[at + SCENE_INSTANCE_FLAGS] >> SCENE_INSTANCE_GLOW_INDEX_SHIFT) &
        SCENE_INSTANCE_GLOW_INDEX_MASK;
    uint lo = 0u, hi = pass.scene_at.w;
    while (lo < hi)
    {
        uint mid = (lo + hi) >> 1;
        if (table.words[pass.scene_at.z + mid * 96u] < submitted)
            lo = mid + 1u;
        else
            hi = mid;
    }
    for (uint i = lo; i < pass.scene_at.w; i++)
    {
        uint draw = pass.scene_at.z + i * 96u;
        if (table.words[draw] != submitted)
            break;
        if (table.words[draw + 1u] == material)
            return draw;
    }
    return 0u;
}

vec3 aux_path_glow(vec3 origin, vec3 d, float t_max, vec2 cone, bool crisp_glass, float nearest_glass,
    bool have_h_through, float hit_t, vec3 h_through)
{
    vec3 sum = vec3(0.0);
    if (pass.scene_at.w == 0u || t_max < 0.05)
        return sum;
    vec3 pend_em = vec3(0.0);
    float pend_t = 0.0;
    uint glow_hits = 0u;
    {
        rayQueryEXT q;
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsNoOpaqueEXT, LT2_PATH_MASK_GLOW, origin, 0.0, d, t_max))
        {
            float ct = rayQueryGetIntersectionTEXT(q, false);
            int geom = rayQueryGetIntersectionGeometryIndexEXT(q, false);
            uint sbt = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
            uint instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
            uint prim = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
            vec2 bary = rayQueryGetIntersectionBarycentricsEXT(q, false);
            mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);

            uint mesh = sbt;
            uint record = mesh << 2, attributes = table.words[record + 1u];
            if (attributes == 0u)
                continue;
            uint primitive = prim + (geom == 1 ? table.words[record + 3u] : 0u);
            uint corners = table.words[record] + primitive * 3u;
            uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
            uint material = (material_word >> ((primitive & 1u) << 4)) & 0xFFFFu;
            uint draw = aux_glow_draw(instance, material);
            if (draw == 0u)
                continue;

            uint triangles = (attributes - table.words[record]) / 3u;
            uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;
            uint skinned = hit_skinned_at(instance);
            vec2 uv[3];
            vec3 p[3];
            for (int corner = 0; corner < 3; corner++)
            {
                uint index = table.words[corners + uint(corner)];
                uint first = attributes + index * 6u;
                uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
                p[corner] = to_world * vec4(hit_skinned_position(skinned, positions, index), 1.0);
            }
            vec3 e1 = p[1] - p[0], e2 = p[2] - p[0];
            if (dot(cross(e1, e2), d) >= 0.0)
                continue;
            vec3 w = vec3(1.0 - bary.x - bary.y, bary);
            vec2 st = w.x * uv[0] + w.y * uv[1] + w.z * uv[2];
            vec2 dx, dy;
            // Cap mip spread to r <= 0.20 (alpha 0.04) so tiny glowing door status bars are not
            // mip-crushed to black on satin/brushed floors (GGX rays + RR already integrate blur).
            wf_cone_footprint(d, cone.x + min(cone.y, 0.04) * ct, e1, e2, uv, dx, dy);
            vec3 emission = pow(glow_run(draw, st, dx, dy), vec3(2.2)) * lt2_material_emission_scale(material) * 1.35;
            if (any(greaterThan(emission, vec3(0.0))))
            {
                if (nearest_glass <= ct)
                {
                    pend_em += emission;
                    pend_t = max(pend_t, ct);
                }
                else
                    sum += emission;
                if (++glow_hits >= 8u)
                    break;
            }
        }
    }
    if (pend_t > 0.0)
    {
        vec3 g_thru = (have_h_through && pend_t >= hit_t - 0.05)
            ? h_through
            : lt2_ray_vis_transmission_cone(origin, d, pend_t, crisp_glass ? cone : vec2(0.0));
        sum += pend_em * g_thru;
    }
    return sum;
}

// Fast reflection-specialized volumetric effects walk used when ONLY volumetric 3D primitives
// (no billboard quads) are active: avoids lt2_effects_along()'s kept_t stack arrays and
// uses sqrt-free broad-phase bounding reject.
void aux_vol_effects_fast(vec3 origin, vec3 dir, float dist, inout vec3 add_rad, inout float trans)
{
    uint vol_count = min(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[0], LT2_VOL_EFFECTS_MAX);
    if (vol_count == 0u || !(dist > 0.05))
        return;

    vec3 vol_rgb = vec3(0.0);
    float vol_T = 1.0;

    for (uint i = 0u; i < vol_count; ++i)
    {
        uint b = 4u + i * 20u;
        vec3 p0 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 0u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 1u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 2u]));
        float r0 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 3u]);
        vec3 p1 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 4u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 5u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 6u]));
        float r1 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 7u]);

        vec3 seg = p1 - p0;
        vec3 mid = p0 + 0.5 * seg;
        // Conservative sqrt-free upper bound on 0.5 * length(seg) (L1 <= sqrt(3)*L2, scaled by 0.5 <= 0.87*half_len;
        // use L1 * 0.5 directly since L1 >= L2 so half_len_est >= exact half_len with zero sqrt!).
        float half_len_est = 0.5 * (abs(seg.x) + abs(seg.y) + abs(seg.z));
        float r_max = max(r0, r1);
        float r_bound = half_len_est * 1.35 + r_max * 3.6 + 0.18;

        vec3 to_c = mid - origin;
        float proj = dot(to_c, dir);
        if (proj + r_bound < 0.0 || proj - r_bound > dist)
            continue;
        float perp2 = dot(to_c, to_c) - proj * proj;
        if (perp2 > r_bound * r_bound)
            continue;

        uint kf = lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 16u];
        uint kind = kf & 0xFu;
        if (kind == LT2_VOL_KIND_SMOKE_TUBE && proj - r_bound > 16.0)
            continue;

        vec3 color0 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 8u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 9u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 10u]));
        float alpha0 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 11u]);
        vec3 color1 = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 12u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 13u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 14u]));
        float alpha1 = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 15u]);

        if (kind == LT2_VOL_KIND_CAPSULE || kind == LT2_VOL_KIND_BEAM)
        {
            float t, s, dist2;
            lt2_vol_ray_segment(origin, dir, p0, p1, t, s, dist2);
            float r = max(mix(r0, r1, s), 0.008);
            float r_halo = r * 3.4;
            if (dist2 >= r_halo * r_halo || t <= 0.01 || t - r_halo >= dist)
                continue;
            float alpha = mix(alpha0, alpha1, s);
            if (alpha <= 1.0e-4)
                continue;
            float depth_vis = smoothstep(-r * 0.8, r * 0.9, dist - t);
            float q2 = dist2 / (r * r);
            float core = exp(-q2 * 2.1);
            float halo = (0.40 * exp(-q2 * 0.42) + 0.10 / (1.0 + q2 * 0.85)) * smoothstep(11.56, 3.6, q2);
            vec3 col = max(mix(color0, color1, s), vec3(0.0));
            float peak_c = max(col.r, max(col.g, col.b));
            vec3 core_col = mix(col, vec3(peak_c * 1.12 + 0.08), core * 0.42);
            vol_rgb += vol_T * (core_col * (core * 1.30) + col * halo) * (alpha * depth_vis);
            if ((kf & LT2_VOL_FLAG_ADDITIVE) == 0u)
                vol_T *= (1.0 - clamp(core * alpha * 0.40, 0.0, 0.60));
        }
        else if (kind == LT2_VOL_KIND_SMOKE_TUBE)
        {
            float t, s, dist2;
            lt2_vol_ray_segment(origin, dir, p0, p1, t, s, dist2);
            float r = max(mix(r0, r1, s), 0.015);
            if (dist2 >= r * r * 1.96 || t <= 0.02 || t >= min(dist, 16.0))
                continue;
            float alpha = mix(alpha0, alpha1, s);
            if (alpha <= 1.0e-4)
                continue;
            float q2 = dist2 / (r * r);
            float cov = exp(-q2 * 1.35) * alpha * 0.62 * smoothstep(0.0, r * 0.8, dist - t);
            vec3 alb = max(mix(color0, color1, s), vec3(0.04));
            vol_rgb += vol_T * (alb * vec3(0.32, 0.34, 0.38)) * cov;
            vol_T *= (1.0 - clamp(cov, 0.0, 0.85));
        }
        else if (kind == LT2_VOL_KIND_ARC)
        {
            float seg_len = length(seg);
            if (seg_len < 1.0e-4)
                continue;
            uint seed = lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 17u];
            float phase = uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 18u]);
            float amp = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_VOL_EFFECTS].words[b + 19u]), 0.01);
            vec3 u_dir = seg / seg_len;
            vec3 up_ref = abs(u_dir.z) < 0.92 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
            vec3 bu = normalize(cross(u_dir, up_ref));
            vec3 bv = cross(u_dir, bu);

            float best_d2 = 1.0e30, best_t = 1.0e30, best_s = 0.0;
            vec3 prev_v = p0;
            for (int k = 1; k <= 4; ++k)
            {
                float s1 = float(k) * 0.25;
                vec3 cur_v = (k == 4) ? p1 : lt2_vol_arc_pt(p0, p1, bu, bv, s1, seed, phase, amp);
                float tk, sk, d2k;
                lt2_vol_ray_segment(origin, dir, prev_v, cur_v, tk, sk, d2k);
                if (d2k < best_d2)
                {
                    best_d2 = d2k;
                    best_t = tk;
                    best_s = (float(k - 1) + sk) * 0.25;
                }
                prev_v = cur_v;
            }
            if (best_t <= 0.02 || best_t >= dist)
                continue;
            float r = max(mix(r0, r1, best_s), 0.012);
            if (best_d2 >= r * r * 14.0)
                continue;
            float alpha = mix(alpha0, alpha1, best_s);
            if (alpha <= 1.0e-4)
                continue;
            float q2 = best_d2 / (r * r);
            float core = exp(-q2 * 2.4);
            float aura = 0.40 * exp(-q2 * 0.30) * smoothstep(14.0, 3.5, q2);
            vec3 col = max(mix(color0, color1, best_s), vec3(0.0));
            float peak_c = max(col.r, max(col.g, col.b));
            vec3 core_col = mix(col, vec3(peak_c * 1.30 + 0.20), 0.68);
            vol_rgb += vol_T * (core_col * (core * 1.75) + col * aura) * alpha;
        }
        if (vol_T <= 0.02)
            break;
    }

    if (!any(isnan(vol_rgb)) && !any(isinf(vol_rgb)))
    {
        add_rad += trans * max(vol_rgb, vec3(0.0));
        trans *= clamp(vol_T, 0.0, 1.0);
    }
}

void main()
{
    uint flags = payload.ser_flags;
    vec3 origin = gl_WorldRayOriginEXT;
    vec3 dir = gl_WorldRayDirectionEXT;
    float hit_t = gl_RayTmaxEXT;
    vec2 cone = vec2(payload.cone_x, payload.cone_y);
    float nearest_glass = payload.nearest_glass;
    bool crisp_glass = (flags & SER_AUX_FLAG_CRISP_GLASS) != 0u;
    bool did_glass = (flags & SER_AUX_FLAG_GLASS) != 0u;

    vec3 h_through = did_glass
        ? lt2_ray_vis_transmission_cone(origin, dir, hit_t, crisp_glass ? cone : vec2(0.0))
        : vec3(1.0);

    vec3 add_rad = vec3(0.0);
    if ((flags & SER_AUX_FLAG_GLOW) != 0u)
    {
        float t_glow = payload.b2_origin.x;
        add_rad += aux_path_glow(origin, dir, t_glow, cone, crisp_glass, nearest_glass,
            did_glass, hit_t, h_through);
    }
    if ((flags & SER_AUX_FLAG_EFFECTS) != 0u)
    {
        float t_eff = payload.b2_origin.y;
        uint raw_fx = pass.lane[LT2_LANE_EFFECTS].x;
        vec4 eff = vec4(0.0, 0.0, 0.0, 1.0);
        if ((raw_fx & 0x00FFFFFFu) != 0u)
        {
            eff = lt2_effects_along(origin, dir, t_eff);
        }
        else if ((raw_fx & 0x80000000u) != 0u)
        {
            vec3 v_rgb = vec3(0.0);
            float v_t = 1.0;
            aux_vol_effects_fast(origin, dir, t_eff, v_rgb, v_t);
            eff = vec4(v_rgb, v_t);
        }
        if (any(greaterThan(eff.rgb, vec3(0.0))) && !any(isnan(eff.rgb)) && !any(isinf(eff.rgb)))
            add_rad += max(eff.rgb, vec3(0.0));
        if (eff.a < 1.0 && !isnan(eff.a) && !isinf(eff.a))
            h_through *= clamp(eff.a, 0.0, 1.0);
    }

    if ((flags & SER_AUX_FLAG_SKY) != 0u)
    {
        vec3 sky_col = lt2_sky_tag(dir);
        if ((flags & SER_AUX_FLAG_SKY_GLOSSY) != 0u)
            sky_col = wf_sample_captured_sky(dir, (flags & SER_AUX_FLAG_SKY_DELTA) != 0u, cone.y, sky_col);
        else
            sky_col = wf_diffuse_sky(dir, sky_col);
        payload.b2_origin = h_through * sky_col;
    }
    else
    {
        payload.b2_origin = h_through;
    }
    payload.wt_th = floatBitsToUint(add_rad);
}
