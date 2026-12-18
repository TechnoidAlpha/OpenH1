// LT2_PT_WF_LIGHTS_VISIBILITY.GLSL
//
// Wavefront path tracer sky & ray visibility sub-module (3a/4): captured/physical sky
// sampling (LT_SKY_GLSL), JCGT 2021 ray-cone ellipse footprint, alpha-cutout & glass
// transmission visibility queries, and hardware-opaque owner/emitter skip traversal
// (WF_NEED_RAY_OPS). Depends on lt2_pt_wf_brdf.glsl.

#ifndef LT2_PT_WF_LIGHTS_VISIBILITY_GLSL
#define LT2_PT_WF_LIGHTS_VISIBILITY_GLSL

#include "lt2_pt_wf_brdf.glsl"

#ifdef LT_SKY_GLSL
// Sample the 1024x1024 captured sky mip chain (LT2_IMAGE_SKY_MIP) with cone-driven LOD
// (falling back to LT2_IMAGE_SKY, and to tag_sky for undrawn lower-hemisphere rays) with
// gentle sun-disk hotspot capping so analytic sun NEE is never double-counted.
vec3 wf_sample_captured_sky(vec3 dir, bool delta, float cone_y, vec3 tag_sky)
{
    vec3 captured = vec3(0.0);
    bool have_cap = false;
    if (textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x >= 256)
    {
        float lod = delta ? 0.0 : clamp(log2(max(cone_y * 96.0, 1.0)), 0.0, 3.0);
        captured = max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
            sky_square(normalize(dir)), lod).rgb, vec3(0.0));
        have_cap = true;
    }
    else if (textureSize(lt2_float[LT2_IMAGE_SKY], 0).x == 2 * SKY_SIZE)
    {
        vec2 sq = sky_square(normalize(dir)) * float(SKY_SIZE) - 0.5;
        ivec2 si = ivec2(floor(sq));
        vec2 sf = sq - vec2(si);
        ivec2 stop = ivec2(SKY_SIZE - 1);
        vec3 sa = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si, ivec2(0), stop), 0).rgb;
        vec3 sb = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si + ivec2(1, 0), ivec2(0), stop), 0).rgb;
        vec3 sc = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si + ivec2(0, 1), ivec2(0), stop), 0).rgb;
        vec3 sd = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(si + ivec2(1, 1), ivec2(0), stop), 0).rgb;
        captured = max(mix(mix(sa, sb, sf.x), mix(sc, sd, sf.x), sf.y), vec3(0.0));
        have_cap = true;
    }
    if (have_cap)
    {
        float cap_lum = wf_luminance(captured);
        if (cap_lum > 1.0e-4)
        {
            float tag_lum = max(wf_luminance(tag_sky), 0.15);
            float max_cap = max(tag_lum * 3.5, 2.2);
            if (cap_lum > max_cap)
                captured *= max_cap / cap_lum;
            return captured;
        }
    }
    return tag_sky;
}

// Unified diffuse PT GI sky radiance: when Hillaire physical sky is active, modulates Halo's
// exposure-calibrated lt2_sky_tag(dir) by the directional chromaticity & zenith-to-horizon
// gradient of LT2_IMAGE_SKY_MIP (low mip), giving diffuse GI bounce authentic physical sky
// color & cloud bounce with zero exposure drift on bright or night levels.
vec3 wf_diffuse_sky(vec3 dir, vec3 tag_sky)
{
    if ((lt2_buffers[LT2_BUFFER_SKY_ATMO].words[0] & 1u) == 0u ||
        textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x < 256)
        return tag_sky;
    float tag_l = wf_luminance(tag_sky);
    if (tag_l <= 1.0e-5)
        return tag_sky;
    vec3 env_dir = max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
        sky_square(normalize(dir)), 5.0).rgb, vec3(0.0));
    // Equal-area octahedral center (0.5, 0.5) at mip 7 averages the upper sky hemisphere
    vec3 env_mean = max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
        vec2(0.5, 0.5), 7.0).rgb, vec3(0.0));
    float mean_l = wf_luminance(env_mean);
    if (mean_l <= 1.0e-4)
        return tag_sky;
    // Preserve directional sky luminance variation from the physical skybox while keeping
    // Halo's per-level sky tag color grading intact (e.g. a50's violet-indigo twilight canyon).
    float dir_l = wf_luminance(env_dir);
    float l_ratio = clamp(dir_l / mean_l, 0.35, 2.40);
    vec3 dir_tinted = clamp(env_dir / mean_l, vec3(0.35), vec3(2.40)) * tag_l;
    vec3 tag_modulated = tag_sky * l_ratio;
    return mix(tag_modulated, dir_tinted, 0.35);
}
#endif

// ---------- ray footprint & alpha/glass visibility queries
#ifdef WF_NEED_RAY_OPS
uint wf_ray_mask;

// JCGT 2021 principal-axis ray-cone ellipse projection (k1/k2 dot-product form for low VGPR count).
// Aligns textureGrad() major/minor differentials with the grazing ellipse so hardware 16x AF stays sharp.
void wf_cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane);
    if (area < 1.0e-24)
        return;
    float inv_len = inversesqrt(area);
    vec3 n_p = plane * inv_len;
    float dn = dot(d, n_p);
    float cos_t = abs(dn);
    if (cos_t < 1.0e-10)
        return;
    vec3 proj = d - dn * n_p;
    float p2 = dot(proj, proj);
    vec3 t_maj, t_min;
    if (p2 > 1.0e-12)
    {
        t_maj = proj * inversesqrt(p2);
        t_min = cross(n_p, t_maj);
    }
    else
    {
        wf_frame(n_p, t_maj, t_min);
    }
    vec3 v_maj = t_maj * (wide / max(cos_t, 0.01));
    vec3 v_min = t_min * wide;
    vec3 k1 = cross(e2, n_p) * inv_len;
    vec3 k2 = cross(n_p, e1) * inv_len;
    vec2 du1 = uv[1] - uv[0], du2 = uv[2] - uv[0];
    dx = dot(v_maj, k1) * du1 + dot(v_maj, k2) * du2;
    dy = dot(v_min, k1) * du1 + dot(v_min, k2) * du2;
}

uint wf_candidate_material(rayQueryEXT q)
{
    uint mesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 wf_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uvec3 indices = uvec3(table.words[corners], table.words[corners + 1u], table.words[corners + 2u]);
    vec2 uv[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint first = attributes + indices[corner] * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
    }
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    vec2 dx = vec2(0.0), dy = vec2(0.0);
    if (any(notEqual(cone, vec2(0.0))))
    {
        uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
        mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
        vec3 position[3];
        for (int corner = 0; corner < 3; corner++)
        {
            uint where = positions + indices[corner] * 3u;
            position[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
                uintBitsToFloat(table.words[where + 2u]), 1.0);
        }
        wf_cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
            position[2] - position[0], uv, dx, dy);
    }
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

bool wf_blocks(rayQueryEXT q, vec3 d, out uint glass)
{
    glass = 0u;
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = wf_candidate_material(q);
    if ((table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) == 0u)
        return wf_candidate_texel(q, d, vec2(0.0), at).a > uintBitsToFloat(table.words[at + 3u]);
    glass = at;
    return false;
}

bool wf_candidate(rayQueryEXT q, vec3 d, vec2 cone, out vec3 through)
{
    through = vec3(1.0);
    uint at;
    if (wf_blocks(q, d, at))
        return true;
    if (at == 0u)
        return false;
    vec4 texel = table.words[at + 4u] != 0u ? wf_candidate_texel(q, d, cone, at) : vec4(1.0);
    uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
    if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
        return false;
    vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) :
        texel.rgb);
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

// Per-scene-copy count of separated transmissive-glass TLAS instances (written by
// rt_scene_make into SCENE_TEXTURE_AT + copy * 2 + 1). Uniform across the screen:
// skips wf_transmission() and glass visibility checks in 0.000 ms on glass-free scenes.
bool wf_has_glass()
{
    return pass.scene_at.x != 0u &&
        table.words[pass.scene_at.x + pass.scene_at.y * 2u + 1u] != 0u;
}

vec3 wf_transmission(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    if (!wf_has_glass())
        return vec3(1.0);
    vec3 through = vec3(1.0);
    rayQueryEXT again;
    LT2_RAY_WALK(again, rayQueryInitializeEXT(again, scene, gl_RayFlagsCullOpaqueEXT, LT2_PATH_MASK_GLASS, origin, 0.0, d, t_max))
    {
        vec3 let_through;
        if (!wf_candidate(again, d, cone, let_through))
            through *= let_through;
    }
    return through;
}

vec3 wf_visible(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    {
        rayQueryEXT q;
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
        {
            uint glass;
            if (wf_blocks(q, d, glass))
                rayQueryConfirmIntersectionEXT(q);
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
            return vec3(0.0);
    }
    // Shadow transmission rays skip per-candidate vertex position + to_world + cone-footprint math.
    return wf_transmission(origin, d, t_max, vec2(0.0));
}

// Fast boolean visibility (ReSTIR GI/Glossy validation): skips glass transmission texture fetch,
// RGB tint math, and pow(2.2), slashing VGPR pressure inside resolve_rr.comp while matching
// wf_luminance(wf_visible()) > 0.0 on opaque + alpha-cutout geometry.
bool wf_visible_binary(vec3 origin, vec3 d, float t_max)
{
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        uint glass;
        if (wf_blocks(q, d, glass))
            rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// Fast 3-state visibility check for di_unified.comp:
//   0u = blocked, 1u = completely clear (verified_clear), 2u = passed through transparent glass.
// Eliminates glass texture fetch, RGB tint math, and pow(2.2) from di_unified.comp.
uint wf_visible_check(vec3 origin, vec3 d, float t_max)
{
    {
        rayQueryEXT q;
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
        {
            uint glass;
            if (wf_blocks(q, d, glass))
                rayQueryConfirmIntersectionEXT(q);
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
            return 0u;
    }
    if (wf_has_glass())
    {
        rayQueryEXT gq;
        LT2_RAY_WALK(gq, rayQueryInitializeEXT(gq, scene,
            gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, LT2_PATH_MASK_GLASS, origin, 0.0, d, t_max))
        {
        }
        if (rayQueryGetIntersectionTypeEXT(gq, true) != gl_RayQueryCommittedIntersectionNoneEXT)
            return 2u;
    }
    return 1u;
}

#include "scene_records.glsl"
#define WF_EMITTER_OBJECT 0x80000000u

// Reconstruct an instance's row-major 3x4 object-to-world transform from SCENE_INSTANCE_TRANSFORM
// (exact match to lt2_vis_to_world() in lt2_vis.glsl).
mat4x3 wf_instance_to_world(uint instance)
{
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_TRANSFORM;
    vec4 r0 = uintBitsToFloat(uvec4(table.words[at + 0u], table.words[at + 1u], table.words[at + 2u], table.words[at + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[at + 4u], table.words[at + 5u], table.words[at + 6u], table.words[at + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[at + 8u], table.words[at + 9u], table.words[at + 10u], table.words[at + 11u]));
    return mat4x3(vec3(r0.x, r1.x, r2.x), vec3(r0.y, r1.y, r2.y), vec3(r0.z, r1.z, r2.z), vec3(r0.w, r1.w, r2.w));
}

bool wf_emitter_match(uint instance, uint emitter)
{
    if (emitter == 0u)
        return false;
    if ((emitter & WF_EMITTER_OBJECT) == 0u)
        return instance + 1u == emitter;
    uint em_inst = min(instance, SCENE_INSTANCES_MOST - 1u);
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
    uint obj = table.words[at];
    return obj != 0xffffffffu && (obj & 0xFFFFu) + 1u == (emitter & ~WF_EMITTER_OBJECT);
}

// Wave 29: pure hardware-opaque shadow traversal with zero gl_RayFlagsNoOpaqueEXT fallback.
// - No skip (!has_skip): 1-hop TerminateOnFirstHitEXT.
// - Emitter/carrier self-hit: only treat as unoccluded when hit_t >= t_max - 0.12 (so rays
//   reaching the emitter surface pass, while intervening opaque hull walls block cleanly).
// - Skipped owner/carrier (flashlight/FP/projectile): hardware closest-hit proves [t_min, t_hit)
//   clear, then advances t_min past t_hit in full hardware-opaque mode (never NoOpaqueEXT).
vec3 wf_path_visible(vec3 origin, vec3 d, float t_max, vec2 cone, uvec3 skip, uint emitter)
{
    bool has_skip = (skip.x != 0u || skip.y != 0u || skip.z != 0u || emitter != 0u);
    uint rflags = has_skip ? gl_RayFlagsNoneEXT : gl_RayFlagsTerminateOnFirstHitEXT;
    float t_min = 0.0;
    float t_end = t_max;
    {
        rayQueryEXT q;
        for (uint hop = 0u; hop < 4u; ++hop)
        {
            LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, rflags, wf_ray_mask, origin, t_min, d, t_max))
            {
                if (has_skip)
                {
                    uint c_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
                    uint c_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
                    if (lt2_walk_skipped(c_cust, skip) ||
                        (wf_emitter_match(c_inst, emitter) &&
                         rayQueryGetIntersectionTEXT(q, false) >= t_max - 0.12))
                        continue;
                }
                uint glass;
                if (wf_blocks(q, d, glass))
                    rayQueryConfirmIntersectionEXT(q);
            }
            if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
                break;
            if (!has_skip)
                return vec3(0.0);
            uint h_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
            uint h_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
            float t_hit = rayQueryGetIntersectionTEXT(q, true);
            if (lt2_walk_skipped(h_cust, skip))
            {
                t_min = t_hit + max(0.002, t_hit * 1.0e-4);
                if (!(t_min < t_max))
                    break;
                continue;
            }
            if (wf_emitter_match(h_inst, emitter))
            {
                if (t_hit >= t_max - 0.12)
                {
                    t_end = t_hit;
                    break;
                }
                return vec3(0.0);
            }
            return vec3(0.0);
        }
    }
    return wf_transmission(origin, d, t_end, vec2(0.0));
}
#endif

#endif // LT2_PT_WF_LIGHTS_VISIBILITY_GLSL
