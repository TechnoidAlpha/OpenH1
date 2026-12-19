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

vec3 aux_path_glow(vec3 origin, vec3 d, float t_max, vec2 cone, bool crisp_glass, float nearest_glass)
{
    vec3 sum = vec3(0.0);
    if (pass.scene_at.w == 0u)
        return sum;
    vec3 pend_em = vec3(0.0);
    float pend_t = 0.0;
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
            }
        }
    }
    if (pend_t > 0.0)
        sum += pend_em * lt2_ray_vis_transmission_cone(origin, d, pend_t, crisp_glass ? cone : vec2(0.0));
    return sum;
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

    vec3 h_through = (flags & SER_AUX_FLAG_GLASS) != 0u
        ? lt2_ray_vis_transmission_cone(origin, dir, hit_t, crisp_glass ? cone : vec2(0.0))
        : vec3(1.0);

    vec3 add_rad = vec3(0.0);
    if ((flags & SER_AUX_FLAG_GLOW) != 0u)
    {
        float t_glow = payload.b2_origin.x;
        add_rad += aux_path_glow(origin, dir, t_glow, cone, crisp_glass, nearest_glass);
    }
    if ((flags & SER_AUX_FLAG_EFFECTS) != 0u)
    {
        float t_eff = payload.b2_origin.y;
        vec4 eff = lt2_effects_along(origin, dir, t_eff);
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
