// LT2_PT_WF_LIGHTS.GLSL
//
// Wavefront path tracer lights & visibility module (3/4): captured/physical sky sampling,
// ray-cone footprint & alpha/glass visibility queries (WF_NEED_RAY_OPS), Light BVH
// traversal, ReGIR cell lookup, Arvo solid-angle & area-sampled static lamps
// (WF_NEED_LAMPS), and suns + dynamic changing lights (WF_NEED_LIGHTS_DIRECT).
// Depends on lt2_pt_wf_brdf.glsl (and transitively lt2_pt_wf_layout.glsl).

#ifndef LT2_PT_WF_LIGHTS_GLSL
#define LT2_PT_WF_LIGHTS_GLSL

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
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 wf_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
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

vec3 wf_visible(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        vec3 let_through;
        // Shadow transmission rays skip per-candidate vertex position + to_world + cone-footprint math.
        if (wf_candidate(q, d, vec2(0.0), let_through))
            rayQueryConfirmIntersectionEXT(q);
        else
            through *= let_through;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return vec3(0.0);
    return through;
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
    bool saw_glass = false;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        uint glass;
        if (wf_blocks(q, d, glass))
            rayQueryConfirmIntersectionEXT(q);
        else if (glass != 0u)
            saw_glass = true;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return 0u;
    return saw_glass ? 2u : 1u;
}

vec3 wf_transmission(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT again;
    LT2_RAY_WALK(again, rayQueryInitializeEXT(again, scene, gl_RayFlagsCullOpaqueEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        vec3 let_through;
        if (!wf_candidate(again, d, cone, let_through))
            through *= let_through;
    }
    return through;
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
    vec3 through = vec3(1.0);
    float t_min = 0.0;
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
            vec3 let_through;
            if (wf_candidate(q, d, vec2(0.0), let_through))
                rayQueryConfirmIntersectionEXT(q);
            else
                through *= let_through;
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            return through;
        if (!has_skip)
            return vec3(0.0);
        uint h_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
        uint h_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
        float t_hit = rayQueryGetIntersectionTEXT(q, true);
        if (lt2_walk_skipped(h_cust, skip))
        {
            t_min = t_hit + max(0.002, t_hit * 1.0e-4);
            if (!(t_min < t_max))
                return through;
            continue;
        }
        if (wf_emitter_match(h_inst, emitter))
            return (t_hit >= t_max - 0.12) ? through : vec3(0.0);
        return vec3(0.0);
    }
    return through;
}
#endif

// Lightweight ReGIR cell ID & Light BVH subtree helpers (available without WF_NEED_LAMPS
// so Stage 1C visibility feedback in lt2_pt_wf_di_vis.comp stays lean).
uint wf_lamp_bvh_subtree(uint lamp_idx)
{
    uint table_at = lt2_buffers[WF_BUF_LAMP_GRID].words[5u];
    if (table_at == 0u)
        return 0u;
    uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[table_at + (lamp_idx >> 2u)];
    return (word >> ((lamp_idx & 3u) * 8u)) & 63u;
}

uint wf_regir_cell_id(vec3 p, vec3 face, out bool ok)
{
    ok = false;
    if (lt2_buffers[WF_BUF_REGIR].words[3u] != WF_REGIR_MAGIC)
        return 0u;
    vec3 p_safe = p + face * 0.20;
    vec3 c0_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[0u],
        lt2_buffers[WF_BUF_REGIR].words[1u],
        lt2_buffers[WF_BUF_REGIR].words[2u]));
    vec3 f0 = (p_safe - c0_origin) * (1.0 / WF_REGIR_C0_CELL);
    if (all(greaterThanEqual(f0, vec3(0.0))) && all(lessThan(f0, vec3(16.0, 16.0, 8.0))))
    {
        uvec3 c = uvec3(f0);
        ok = true;
        return c.x | (c.y << 4u) | (c.z << 8u);
    }
    vec3 c1_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[4u],
        lt2_buffers[WF_BUF_REGIR].words[5u],
        lt2_buffers[WF_BUF_REGIR].words[6u]));
    vec3 f1 = (p_safe - c1_origin) * (1.0 / WF_REGIR_C1_CELL);
    if (all(greaterThanEqual(f1, vec3(0.0))) && all(lessThan(f1, vec3(16.0, 16.0, 8.0))))
    {
        uvec3 c = uvec3(f1);
        ok = true;
        return WF_REGIR_CELLS_PER_CASCADE + (c.x | (c.y << 4u) | (c.z << 8u));
    }
    return 0u;
}

// ---------- static lamps (exact uniform area re-evaluation + near-triangle Arvo solid-angle draw)
#ifdef WF_NEED_LAMPS
uint wf_lamp_word(uint at)
{
    return lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at];
}

float wf_lamp_float(uint at)
{
    return uintBitsToFloat(lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at]);
}

vec4 wf_lamp_vec4(uint at)
{
    return vec4(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u), wf_lamp_float(at + 3u));
}

uint wf_near_at(uint count)
{
    return LT2_BAKE_LAMPS_AT + count * 18u;
}

bool wf_near_list(uint triangle, uint count, out uint at)
{
    at = 0u;
    if (triangle == LT2_BAKE_NO_TRIANGLE || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    at = wf_near_at(count) + triangle * LT2_BAKE_NEAR;
    return (wf_lamp_word(at + LT2_BAKE_NEAR - 1u) >> 16) == 65535u;
}

bool wf_grid_near_list(vec3 p, uint count, out uint at)
{
    at = 0u;
    if (count == 0u)
        return false;
    bool vose = (own.seed.w & WF_FLAG_LIGHT_CDF) != 0u;
    uint want_count = vose ? (count | WF_LAMP_GRID_VOSE_FLAG) : count;
    uint stride = vose ? WF_LAMP_GRID_STRIDE : WF_LAMP_GRID_NEAR;
    uint c0_base = vose ? WF_LAMP_GRID_C0_BASE : WF_LAMP_GRID_C0_BASE_LEGACY;
    uint w15 = lt2_buffers[WF_BUF_LAMP_GRID].words[15u];
    if ((w15 & ~WF_LAMP_GRID_C0_SLOT_FLAG) == want_count)
    {
        uint c0_slot = (w15 & WF_LAMP_GRID_C0_SLOT_FLAG) != 0u ? 1u : 0u;
        vec3 c0_min = uintBitsToFloat(uvec3(
            lt2_buffers[WF_BUF_LAMP_GRID].words[12u],
            lt2_buffers[WF_BUF_LAMP_GRID].words[13u],
            lt2_buffers[WF_BUF_LAMP_GRID].words[14u]));
        ivec3 c0 = ivec3(floor((p - c0_min) * WF_LAMP_GRID_C0_INV));
        if (c0.x >= 0 && c0.x < int(WF_LAMP_GRID_C0_X) && c0.y >= 0 && c0.y < int(WF_LAMP_GRID_C0_Y) &&
            c0.z >= 0 && c0.z < int(WF_LAMP_GRID_C0_Z))
        {
            uint cell0 = uint(c0.x) + uint(c0.y) * WF_LAMP_GRID_C0_X +
                uint(c0.z) * (WF_LAMP_GRID_C0_X * WF_LAMP_GRID_C0_Y);
            uint at0 = c0_base + (c0_slot * WF_LAMP_GRID_C0_CELLS + cell0) * stride;
            bool valid0 = vose
                ? ((lt2_buffers[WF_BUF_LAMP_GRID].words[at0] & 0xFFFFu) != 0xFFFFu)
                : ((lt2_buffers[WF_BUF_LAMP_GRID].words[at0 + WF_LAMP_GRID_NEAR - 1u] >> 16u) == 65535u);
            if (valid0)
            {
                at = at0;
                return true;
            }
        }
    }
    if (lt2_buffers[WF_BUF_LAMP_GRID].words[3u] != want_count)
        return false;
    vec3 gmin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_LAMP_GRID].words[0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[2u]));
    vec3 inv_cell = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_LAMP_GRID].words[4u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[5u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[6u]));
    ivec3 c = ivec3(floor((p - gmin) * inv_cell));
    if (c.x < 0 || c.x >= int(WF_LAMP_GRID_X) || c.y < 0 || c.y >= int(WF_LAMP_GRID_Y) ||
        c.z < 0 || c.z >= int(WF_LAMP_GRID_Z))
        return false;
    uint cell = uint(c.x) + uint(c.y) * WF_LAMP_GRID_X + uint(c.z) * (WF_LAMP_GRID_X * WF_LAMP_GRID_Y);
    at = WF_LAMP_GRID_HEADER + cell * stride;
    return vose
        ? ((lt2_buffers[WF_BUF_LAMP_GRID].words[at] & 0xFFFFu) != 0xFFFFu)
        : ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + WF_LAMP_GRID_NEAR - 1u] >> 16u) == 65535u);
}

float wf_grid_near_chance(uint at, uint k)
{
    if ((own.seed.w & WF_FLAG_LIGHT_CDF) != 0u)
    {
        uint w0 = lt2_buffers[WF_BUF_LAMP_GRID].words[at];
        uint id0 = w0 & 0xFFFFu;
        if (k < id0 || id0 == 0xFFFFu)
            return 0.0;
        if (k == id0)
            return float(w0 >> 16u) * (1.0 / 65535.0);
        uint lo = 0u;
        for (uint step = 16u; step > 0u; step >>= 1u)
        {
            uint probe = lo + step;
            if ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + probe] & 0xFFFFu) <= k)
                lo = probe;
        }
        uint w = lt2_buffers[WF_BUF_LAMP_GRID].words[at + lo];
        return ((w & 0xFFFFu) == k) ? (float(w >> 16u) * (1.0 / 65535.0)) : 0.0;
    }
    uint below = 0u;
    for (uint m = 0u; m < WF_LAMP_GRID_NEAR; m++)
    {
        uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[at + m], upto = word >> 16u;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

uint wf_grid_near_draw(uint at, float u, out float chance)
{
    if ((own.seed.w & WF_FLAG_LIGHT_CDF) != 0u)
    {
        float su = u * 32.0;
        uint bucket = min(uint(su), 31u);
        float u_rem = su - float(bucket);
        uint aword = lt2_buffers[WF_BUF_LAMP_GRID].words[at + WF_LAMP_GRID_NEAR + bucket];
        float prob = float(aword >> 16u) * (1.0 / 65535.0);
        uint slot = (u_rem < prob) ? bucket : (aword & 0x1Fu);
        uint lword = lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot];
        chance = float(lword >> 16u) * (1.0 / 65535.0);
        return lword & 0xFFFFu;
    }
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = WF_LAMP_GRID_NEAR / 2u; half_step > 0u; half_step >>= 1u)
        if ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot + half_step - 1u] >> 16u) <= scaled)
            slot += half_step;
    uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot];
    uint below = slot > 0u ? (lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot - 1u] >> 16u) : 0u;
    chance = float((word >> 16u) - below) * (1.0 / 65535.0);
    return word & 0xFFFFu;
}

// Conty & Kulla (2018) hierarchical Light BVH (stored in WF_BUF_LAMP_GRID when magic == WF_LAMP_BVH_MAGIC).
// Compact 32-byte (8-word) L1-resident nodes, 1 inversesqrt per child, strictly conservative upper bound (0 bias).
bool wf_lamp_bvh_ready(uint count)
{
    return count > 0u &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[1u] == count &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[2u] > 0u;
}

vec3 wf_bvh_oct_decode(uint packed)
{
    vec2 e = unpackSnorm2x16(packed);
    vec3 v = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0)
        v.xy = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

float wf_bvh_node_flux(uint node_idx)
{
    return uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS + 4u]);
}

vec3 wf_bvh_node_extents(uint node_idx, float fallback_r)
{
    uint at = lt2_buffers[WF_BUF_LAMP_GRID].words[7u];
    if (at == 0u)
        return vec3(fallback_r);
    uint ebase = at + node_idx * 2u;
    vec2 exy = unpackHalf2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[ebase + 0u]);
    vec2 ez0 = unpackHalf2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[ebase + 1u]);
    return vec3(exy.x, exy.y, ez0.x);
}

float wf_bvh_importance(uint node_idx, vec3 p, vec3 n, bool has_normal, out uint meta)
{
    uint base = WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u]);
    meta = lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = wf_bvh_node_extents(node_idx, cr.w);
    vec3 v = cr.xyz - p;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    float inv_d2 = 1.0 / max(d_box2, 0.25);
    bool outside = d_box2 > 1.0e-12;
    float inv_d_box = outside ? inversesqrt(d_box2) : 0.0;

    // Strictly conservative AABB hyperplane upper bound on max_{x in AABB} dot(n, normalize(x - p)).
    float geo_n = 1.0;
    if (has_normal && outside)
    {
        float h_n = dot(n, v) + dot(abs(n), ext);
        float cos_n = h_n > 0.0 ? (h_n * inv_d_box) : 0.0;
        geo_n = clamp(cos_n, 0.04, 1.0);
    }

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u]);
        if (st.y > -0.99 && outside)
        {
            vec3 axis = wf_bvh_oct_decode(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u]);
            float h_e = dot(axis, -v) + dot(abs(axis), ext);
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e * inv_d_box, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                cos_axis = max(h_e * inversesqrt(max(dot(dv_max, dv_max), 1.0e-12)), -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_box2 <= 0.25) ? 0.01 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * geo_n * emit_att;
}

uvec2 wf_bvh_node_mask(uint node_idx)
{
    uint at = lt2_buffers[WF_BUF_LAMP_GRID].words[4u];
    if (at == 0u)
        return uvec2(0u);
    uint base = at + node_idx * 2u;
    return uvec2(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u]);
}

bool wf_bvh_node_cluster_visible(uint node_idx, uvec4 pvs0, uvec4 pvs1, uvec4 pvs2, uvec4 pvs3,
    uint cmasks_at, uint active_vecs)
{
    uint base = cmasks_at + node_idx * WF_LAMP_BVH_PVS_WORDS;
    uvec4 m0 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]);
    if (any(notEqual(m0 & pvs0, uvec4(0u))))
        return true;
    if (active_vecs <= 1u)
        return false;
    uvec4 m1 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u]);
    if (any(notEqual(m1 & pvs1, uvec4(0u))))
        return true;
    if (active_vecs <= 2u)
        return false;
    uvec4 m2 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 8u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 9u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 10u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 11u]);
    if (any(notEqual(m2 & pvs2, uvec4(0u))))
        return true;
    if (active_vecs <= 3u)
        return false;
    uvec4 m3 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 12u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 13u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 14u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 15u]);
    return any(notEqual(m3 & pvs3, uvec4(0u)));
}

uint wf_lamp_bvh_draw_vis(vec3 p, vec3 n, bool has_normal, uvec2 vis_mask, float u, out float pdf)
{
    uint node = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
    uint masks_at = (vis_mask.x != 0u || vis_mask.y != 0u) ? lt2_buffers[WF_BUF_LAMP_GRID].words[4u] : 0u;
    uint meta = lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node * WF_LAMP_BVH_NODE_WORDS + 7u];
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = wf_bvh_importance(left, p, n, has_normal, meta_l);
        float ir = wf_bvh_importance(right, p, n, has_normal, meta_r);
        // Visibility-guided top-6-level pruning: focus 94% of sampling mass onto subtrees
        // verified visible in this 8x8 tile (pruning lamps behind closed blast doors & walls),
        // while keeping 6% defensive exploration so newly opened doors/moving rooms stay 100% unbiased.
        if (masks_at != 0u && depth < 6)
        {
            uvec2 ml = uvec2(
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + left * 2u + 0u],
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + left * 2u + 1u]);
            uvec2 mr = uvec2(
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + right * 2u + 0u],
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + right * 2u + 1u]);
            bool vl = ((ml.x & vis_mask.x) | (ml.y & vis_mask.y)) != 0u;
            bool vr = ((mr.x & vis_mask.x) | (mr.y & vis_mask.y)) != 0u;
            if (vl != vr)
            {
                if (!vl)
                    il *= 0.06;
                else
                    ir *= 0.06;
            }
        }
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = wf_bvh_node_flux(left);
            ir = wf_bvh_node_flux(right);
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = 0.5;
                ir = 0.5;
                tot = 1.0;
            }
        }
        float pl = il / tot;
        if (u < pl)
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return LT2_BAKE_NO_LAMP;
}

uint wf_lamp_bvh_draw(vec3 p, vec3 n, bool has_normal, float u, out float pdf)
{
    return wf_lamp_bvh_draw_vis(p, n, has_normal, uvec2(0u), u, pdf);
}

// Conservative Minkowski-sum tight-AABB importance over a world-space ReGIR cell
// (center c, half-diagonal radius cell_r) for 100% unbiased omnidirectional cell pre-sampling.
float wf_bvh_importance_cell(uint node_idx, vec3 c, float cell_r, out uint meta)
{
    uint base = WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u]);
    meta = lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = wf_bvh_node_extents(node_idx, cr.w);
    vec3 v = cr.xyz - c;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    // Preserve near-field 1/d^2 contrast for lights inside or touching the cell:
    // subtracting the full cell half-diagonal collapsed every light within cell_r to the
    // same floor so large corridor lights starved close-range ceiling fixtures.
    float half_cell = cell_r * 0.57735027;
    vec3 dv_cell = max(abs(v) - ext - vec3(half_cell), vec3(0.0));
    float d_cell2 = dot(dv_cell, dv_cell);
    float d_min = sqrt(d_cell2);
    float d2_eff = max(d_cell2, 0.25 * d_box2);
    float inv_d2 = 1.0 / max(d2_eff, 0.0625);

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u]);
        if (st.y > -0.99 && d_min > 1.0e-6)
        {
            vec3 axis = wf_bvh_oct_decode(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u]);
            float h_e = dot(axis, -v) + dot(abs(axis), ext) + cell_r;
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e / d_min, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                float d_max = sqrt(max(dot(dv_max, dv_max), 1.0e-12)) + cell_r;
                cos_axis = max(h_e / d_max, -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_min <= 0.5) ? 0.02 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * emit_att;
}

uint wf_lamp_bvh_draw_cell_vis(vec3 c, float cell_r,
    uvec4 cell_pvs0, uvec4 cell_pvs1, uvec4 cell_pvs2, uvec4 cell_pvs3, uint active_pvs_vecs,
    uvec2 vis_mask, uvec2 occ_mask, float u, out float pdf)
{
    uint node = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
    uint meta = lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node * WF_LAMP_BVH_NODE_WORDS + 7u];
    uint masks_at = lt2_buffers[WF_BUF_LAMP_GRID].words[4u];
    uint cmasks_at = lt2_buffers[WF_BUF_LAMP_GRID].words[6u];
    uvec4 pvs_and = cell_pvs0;
    if (active_pvs_vecs >= 2u)
        pvs_and &= cell_pvs1;
    if (active_pvs_vecs >= 3u)
        pvs_and &= cell_pvs2;
    if (active_pvs_vecs >= 4u)
        pvs_and &= cell_pvs3;
    bool have_pvs = cmasks_at != 0u && any(notEqual(pvs_and, uvec4(0xFFFFFFFFu)));
    bool has_vis = (vis_mask.x | vis_mask.y) != 0u;
    bool have_fb = masks_at != 0u && has_vis;
    int vis_nudges = 0;
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = wf_bvh_importance_cell(left, c, cell_r, meta_l);
        float ir = wf_bvh_importance_cell(right, c, cell_r, meta_r);
        // Frame-0 exact structural 512-bit PVS culling (100% unbiased: cell_pvs is the
        // conservative union of PVS of all clusters overlapping the cell AABB).
        bool pvs_l = true;
        bool pvs_r = true;
        if (have_pvs)
        {
            pvs_l = wf_bvh_node_cluster_visible(left, cell_pvs0, cell_pvs1, cell_pvs2, cell_pvs3,
                cmasks_at, active_pvs_vecs);
            pvs_r = wf_bvh_node_cluster_visible(right, cell_pvs0, cell_pvs1, cell_pvs2, cell_pvs3,
                cmasks_at, active_pvs_vecs);
            if (pvs_l != pvs_r)
            {
                if (!pvs_l)
                    il = 0.0;
                else
                    ir = 0.0;
            }
        }
        // Online positive visibility preference: up to 2 splits (depth < 6, 0.35x each -> ~8x
        // preference for verified-visible subtrees with 12% defensive exploration).
        // Per-cell occ_mask suppression stays removed to prevent limit-cycle oscillation.
        if (have_fb && vis_nudges < 2 && depth < 6 && il > 0.0 && ir > 0.0)
        {
            uvec2 ml = wf_bvh_node_mask(left);
            uvec2 mr = wf_bvh_node_mask(right);
            bool vl = ((ml.x & vis_mask.x) | (ml.y & vis_mask.y)) != 0u;
            bool vr = ((mr.x & vis_mask.x) | (mr.y & vis_mask.y)) != 0u;
            if (vl != vr)
            {
                if (vl)
                    ir *= 0.35;
                else
                    il *= 0.35;
                vis_nudges++;
            }
        }
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = wf_bvh_node_flux(left);
            ir = wf_bvh_node_flux(right);
            if (have_pvs && pvs_l != pvs_r)
            {
                if (!pvs_l)
                    il = 0.0;
                else
                    ir = 0.0;
            }
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = (have_pvs && !pvs_l && pvs_r) ? 0.0 : 0.5;
                ir = (have_pvs && !pvs_r && pvs_l) ? 0.0 : 0.5;
                tot = il + ir;
                if (!(tot > 0.0))
                {
                    il = 0.5;
                    ir = 0.5;
                    tot = 1.0;
                }
            }
        }
        float pl = il / tot;
        if (ir == 0.0 || (il > 0.0 && u < pl))
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return LT2_BAKE_NO_LAMP;
}

uint wf_lamp_bvh_draw_cell(vec3 c, float cell_r, float u, out float pdf)
{
    return wf_lamp_bvh_draw_cell_vis(c, cell_r,
        uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), 1u,
        uvec2(0u), uvec2(0u), u, pdf);
}
bool wf_regir_cell_lookup_ex(vec3 p, vec3 face, vec2 u_jit, uint count, out uint cell_base, out bool is_c0)
{
    cell_base = 0u;
    is_c0 = false;
    if (lt2_buffers[WF_BUF_REGIR].words[3u] != WF_REGIR_MAGIC ||
        lt2_buffers[WF_BUF_REGIR].words[7u] != count)
        return false;
    vec3 p_safe = p + face * 0.20;
    vec3 c0_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[0u],
        lt2_buffers[WF_BUF_REGIR].words[1u],
        lt2_buffers[WF_BUF_REGIR].words[2u]));
    vec3 f0 = (p_safe - c0_origin) * (1.0 / WF_REGIR_C0_CELL);
    if (all(greaterThanEqual(f0, vec3(0.0))) && all(lessThan(f0, vec3(16.0, 16.0, 8.0))))
    {
        // Tangent-plane jitter (orthogonal to face) erases cell boundaries without crossing walls.
        vec3 t1 = abs(face.z) < 0.9 ? normalize(cross(face, vec3(0.0, 0.0, 1.0)))
                                    : normalize(cross(face, vec3(1.0, 0.0, 0.0)));
        vec3 t2 = cross(face, t1);
        vec3 j = (t1 * (u_jit.x - 0.5) + t2 * (u_jit.y - 0.5)) * (0.35 * WF_REGIR_C0_CELL);
        vec3 fj = clamp((p_safe + j - c0_origin) * (1.0 / WF_REGIR_C0_CELL), vec3(0.0), vec3(15.999, 15.999, 7.999));
        uvec3 c = uvec3(fj);
        uint cid = c.x | (c.y << 4u) | (c.z << 8u);
        cell_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
        is_c0 = true;
        return true;
    }
    vec3 c1_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[4u],
        lt2_buffers[WF_BUF_REGIR].words[5u],
        lt2_buffers[WF_BUF_REGIR].words[6u]));
    vec3 f1 = (p_safe - c1_origin) * (1.0 / WF_REGIR_C1_CELL);
    if (all(greaterThanEqual(f1, vec3(0.0))) && all(lessThan(f1, vec3(16.0, 16.0, 8.0))))
    {
        vec3 t1 = abs(face.z) < 0.9 ? normalize(cross(face, vec3(0.0, 0.0, 1.0)))
                                    : normalize(cross(face, vec3(1.0, 0.0, 0.0)));
        vec3 t2 = cross(face, t1);
        vec3 j = (t1 * (u_jit.x - 0.5) + t2 * (u_jit.y - 0.5)) * (0.35 * WF_REGIR_C1_CELL);
        vec3 fj = clamp((p_safe + j - c1_origin) * (1.0 / WF_REGIR_C1_CELL), vec3(0.0), vec3(15.999, 15.999, 7.999));
        uvec3 c = uvec3(fj);
        uint cid = WF_REGIR_CELLS_PER_CASCADE + (c.x | (c.y << 4u) | (c.z << 8u));
        cell_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
        return true;
    }
    return false;
}

bool wf_regir_cell_lookup(vec3 p, vec3 face, vec2 u_jit, uint count, out uint cell_base)
{
    bool unused_c0;
    return wf_regir_cell_lookup_ex(p, face, u_jit, count, cell_base, unused_c0);
}

float wf_near_chance(uint at, uint k)
{
    uint below = 0u;
    for (uint m = 0u; m < LT2_BAKE_NEAR; m++)
    {
        uint word = wf_lamp_word(at + m), upto = word >> 16;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

uint wf_near_draw(uint at, float u, out float chance)
{
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = LT2_BAKE_NEAR / 2u; half_step > 0u; half_step >>= 1u)
    {
        uint upper = wf_lamp_word(at + slot + half_step - 1u) >> 16;
        if (upper <= scaled)
            slot += half_step;
    }
    uint word = wf_lamp_word(at + slot);
    uint lower = slot > 0u ? wf_lamp_word(at + slot - 1u) >> 16 : 0u;
    chance = float((word >> 16) - lower) * (1.0 / 65535.0);
    return word & 0xFFFFu;
}

// Arvo spherical-triangle solid-angle draw (matching lt2_bake_triangle_draw in lt2_bake.glsl).
// Transforms uniform xi into area-parameterized xi such that
//   s = sqrt(xi.x); y = c0 + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y)
// is distributed by solid angle seen from p. Returns the dimensionless density multiplier `drawn`
// so area density is `drawn / area` (returns 1.0 and leaves xi unchanged on fallback).
float wf_triangle_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi, bool quantize_unorm16)
{
    vec3 a = c0 - p, b = a + e1, c = a + e2;
    float la = length(a), lb = length(b), lc = length(c);
    if (la < 1.0e-5 || lb < 1.0e-5 || lc < 1.0e-5)
        return 1.0;
    a /= la;
    b /= lb;
    c /= lc;
    float triple = dot(a, cross(b, c));
    float omega = 2.0 * atan(abs(triple), 1.0 + dot(a, b) + dot(b, c) + dot(c, a));
    if (!(omega >= LT2_SOLID_ANGLE_MIN && omega <= LT2_SOLID_ANGLE_MAX))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    float part = xi.x * omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    float hit = dot(c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
        sum = 1.0;
    }
    vec2 xi_area = vec2(sum * sum, sum > 0.0 ? b2 / sum : 0.0);
    if (quantize_unorm16)
    {
        xi_area = floor(xi_area * 255.0 + 0.5) * (1.0 / 255.0);
        float sq = sqrt(xi_area.x);
        b1 = sq * (1.0 - xi_area.y);
        b2 = sq * xi_area.y;
    }
    xi = xi_area;
    vec3 point = c0 + e1 * b1 + e2 * b2, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// 2-triangle Arvo solid-angle draw for a parallelogram quad (c0, e1, e2): writes linear quad (u, v) back to xi
// (with optional unorm16 quantization matching wf_triangle_draw) so ReSTIR re-evaluation via pt_wf_lamp_fast
// reproduces the exact point with a unit Jacobian. Returns `drawn` so area density is `drawn / area`.
float wf_quad_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi, bool quantize_unorm16)
{
    vec3 v00 = c0 - p, v10 = v00 + e1, v01 = v00 + e2, v11 = v10 + e2;
    float l00 = length(v00), l10 = length(v10), l01 = length(v01), l11 = length(v11);
    if (l00 < 1.0e-5 || l10 < 1.0e-5 || l01 < 1.0e-5 || l11 < 1.0e-5)
        return 1.0;
    vec3 a00 = v00 / l00, a10 = v10 / l10, a01 = v01 / l01, a11 = v11 / l11;
    float omega0 = 2.0 * atan(abs(dot(a00, cross(a10, a01))), 1.0 + dot(a00, a10) + dot(a10, a01) + dot(a01, a00));
    float omega1 = 2.0 * atan(abs(dot(a11, cross(a01, a10))), 1.0 + dot(a11, a01) + dot(a01, a10) + dot(a10, a11));
    float omega = omega0 + omega1;
    if (!(omega >= LT2_SOLID_ANGLE_MIN && omega <= LT2_SOLID_ANGLE_MAX))
        return 1.0;
    float p0 = omega0 / omega;
    bool pick_t1 = xi.x >= p0;
    float ux = pick_t1 ? clamp((xi.x - p0) / max(1.0 - p0, 1.0e-12), 0.0, 1.0)
        : clamp(xi.x / max(p0, 1.0e-12), 0.0, 1.0);
    vec3 a = pick_t1 ? a11 : a00;
    vec3 b = pick_t1 ? a01 : a10;
    vec3 c = pick_t1 ? a10 : a01;
    float sub_omega = pick_t1 ? omega1 : omega0;
    if (!(sub_omega > 1.0e-7))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    float part = ux * sub_omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    vec3 sub_c0 = pick_t1 ? (c0 + e1 + e2) : c0;
    vec3 sub_e1 = pick_t1 ? -e1 : e1;
    vec3 sub_e2 = pick_t1 ? -e2 : e2;
    float hit = dot(sub_c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - sub_c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, sub_e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(sub_e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
    }
    vec2 uv = pick_t1 ? vec2(1.0 - b1, 1.0 - b2) : vec2(b1, b2);
    if (quantize_unorm16)
        uv = floor(uv * 255.0 + 0.5) * (1.0 / 255.0);
    xi = uv;
    vec3 point = c0 + e1 * uv.x + e2 * uv.y, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// Fast exact uniform area evaluation for triangle/quad/fixture lamps, exact still local lights.
// Always maps area-parameterized xi -> y with zero trig so ReSTIR temporal/spatial reuse has
// an exact unit shift Jacobian (= 1.0). Defers colour (w3) fetch until after backface/horizon
// culling and returns is_still + area_scale directly to eliminate duplicate buffer loads and divides.
// Evaluate spatially and temporally varying L_e(u, v, t) for an animated BSP shader_environment
// area emitter triangle at barycentrics (b1, b2) along (e1, e2). Zero cost for static lamps
// (guarded by (kind_word & LT2_BAKE_LAMP_ANIMATED) != 0u before calling).
vec3 pt_wf_lamp_animated_radiance(uint kind_word, float b1, float b2, vec3 col)
{
    uint prim_plus1 = kind_word >> LT2_BAKE_LAMP_KIND_BITS;
    if (prim_plus1 == 0u)
        return col;
    uint primitive = prim_plus1 - 1u;
    uint mesh = table.words[LT2_BAKE_HEADER + 1u] & (HIT_MESHES - 1u);
    uint record = mesh << 2u;
    uint attributes = table.words[record + 1u];
    if (attributes == 0u)
        return col;
    uint corners = table.words[record] + primitive * 3u;
    uint mat_word = table.words[table.words[record + 2u] + (primitive >> 1u)];
    uint material = (mat_word >> ((primitive & 1u) << 4u)) & 0xFFFFu;
    uint eat = HIT_EVALS + material * 32u;
    uint bits = table.words[eat + 1u];
    if ((bits & 15u) != 1u || (bits & (1u << 12u)) == 0u)
        return col;
    uint i0 = table.words[corners];
    uint i1_v = table.words[corners + 1u];
    uint i2_v = table.words[corners + 2u];
    vec2 uv0 = vec2(uintBitsToFloat(table.words[attributes + i0 * 6u]),
        uintBitsToFloat(table.words[attributes + i0 * 6u + 1u]));
    vec2 uv1 = vec2(uintBitsToFloat(table.words[attributes + i1_v * 6u]),
        uintBitsToFloat(table.words[attributes + i1_v * 6u + 1u]));
    vec2 uv2 = vec2(uintBitsToFloat(table.words[attributes + i2_v * 6u]),
        uintBitsToFloat(table.words[attributes + i2_v * 6u + 1u]));
    bool swapped = (kind_word & LT2_BAKE_LAMP_SWAPPED) != 0u;
    float w0 = max(1.0 - b1 - b2, 0.0);
    vec2 uv = swapped ? (w0 * uv0 + b2 * uv1 + b1 * uv2) : (w0 * uv0 + b1 * uv1 + b2 * uv2);
    uint frame = pass.owners.y + material * 8u;
    vec2 base_uv = uv + vec2(uintBitsToFloat(table.words[frame + 1u]),
        uintBitsToFloat(table.words[frame + 2u]));
    vec2 si_uv = base_uv * uintBitsToFloat(table.words[eat + 18u]);
    uint slot = min(table.words[eat + 7u], HIT_TEXTURES - 1u);
    vec4 i1 = textureLod(hit_textures[nonuniformEXT(slot)], si_uv, 0.0);
    vec3 primary = unpackUnorm4x8(table.words[frame + 3u]).zyx;
    vec3 secondary = unpackUnorm4x8(table.words[frame + 4u]).zyx;
    float plasma = unpackUnorm4x8(table.words[frame + 5u]).w;
    vec3 plasma_on = unpackUnorm4x8(table.words[eat + 20u]).zyx;
    vec3 plasma_off = unpackUnorm4x8(table.words[eat + 21u]).zyx;
    // Halo's exact self-illumination plasma band combiner (material.glsl lines 390-402)
    float a0 = clamp(plasma + 0.5 - i1.a, -1.0, 1.0);
    float b0 = clamp(i1.a + 0.5 - plasma, -1.0, 1.0);
    float a1 = clamp(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0), -1.0, 1.0);
    float a2 = clamp(a1 * a1, -1.0, 1.0);
    float band = a2 >= 0.5 ? clamp((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0), -1.0, 1.0) : 0.0;
    vec3 r1 = clamp(i1.r * primary + i1.g * secondary, -1.0, 1.0);
    vec3 plasma_color = clamp(plasma_on * band + plasma_off, -1.0, 1.0);
    vec3 live_s = clamp(plasma_color * i1.b + r1, 0.0, 1.0);
    vec3 live_lin = pow(live_s, vec3(2.2));
    float live_luma = wf_luminance(live_lin);
    if (!(live_luma > 1.0e-5))
        return vec3(0.0);
    // Normalize by analytical cycle-mean emission (still primary/secondary + plasma cycle average)
    // so time-averaged room illumination stays energy-conserving while waves/pulses move vividly.
    vec3 still_p = (table.words[frame + 6u] >> 24u) == 0xFFu
        ? unpackUnorm4x8(table.words[frame + 6u]).zyx : primary;
    vec3 still_s2 = (table.words[frame + 6u] >> 24u) == 0xFFu
        ? unpackUnorm4x8(table.words[frame + 7u]).zyx : secondary;
    vec3 base_lin = pow(clamp(still_p + still_s2 + plasma_off, 0.0, 1.0), vec3(2.2));
    vec3 peak_lin = pow(clamp(still_p + still_s2 + plasma_off + plasma_on, 0.0, 1.0), vec3(2.2));
    float pl_weight = any(greaterThan(plasma_on, vec3(1.0e-3))) ? 0.085 : 0.0;
    float mean_luma = max(wf_luminance(mix(base_lin, peak_lin, pl_weight)) * 0.55, 1.0e-3);
    float scale = clamp(live_luma / mean_luma, 0.0, 6.0);
    vec3 live_chroma = live_lin / live_luma;
    vec3 col_luma_v = vec3(wf_luminance(col));
    return mix(col * scale, col_luma_v * live_chroma * scale, 0.65);
}

vec3 pt_wf_lamp_fast_ex(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi,
    out vec3 y, out float density, out float bound, out bool is_still, out float area_scale)
{
    uint at = LT2_BAKE_LAMPS_AT + k * 16u;
    vec3 p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
    uint kind_word = wf_lamp_word(at + 3u);
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    area_scale = 1.0;
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        vec4 w1 = wf_lamp_vec4(at + 4u);
        vec3 e1 = w1.xyz;
        float area = w1.w;
        vec3 e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        vec3 facing = cross(e1, e2);
        vec3 rel = p - p0;
        if (dot(facing, rel) < -1.0e-5 * (is_quad ? area : 2.0 * area))
            return vec3(0.0);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return vec3(0.0);
        float inv_f = inversesqrt(f2);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return vec3(0.0);
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return vec3(0.0);
        }
        float b1_tri = 0.0, b2_tri = 0.0;
        if (is_quad)
        {
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        area_scale = max(area, 1.0e-12);
        density = 1.0 / area_scale;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return vec3(0.0);
        // Tame the bump-map shadow terminator at grazing angles to wall-mounted area lights
        // (Estevez/Chiang): when the lamp is strictly above the geometric face (fl > 0), blend
        // the perturbed bump normal smoothly toward flat_n as fl -> 0 so steep 2001 Xbox bump
        // grooves don't hard-clip into black salt-and-pepper acne beside recessed strip lights.
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return vec3(0.0);
        y = wf_offset(y, normal);
        vec3 col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
        {
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
            if (!(wf_luminance(col) > 0.0))
                return vec3(0.0);
        }
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        bound = wf_luminance(col) * fixture_fade * min(1.0, area / (LT2_BAKE_PI * d2_eff));
        return col * (fixture_fade * emitting * lit / (LT2_BAKE_PI * d2_eff));
    }
    uint index = wf_lamp_word(at + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

vec3 pt_wf_lamp_fast(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi, out vec3 y, out float density, out float bound)
{
    bool unused_still;
    float unused_area;
    return pt_wf_lamp_fast_ex(k, p, n, flat_n, xi, y, density, bound, unused_still, unused_area);
}

// Initial lamp candidate draw: uses Arvo spherical-triangle/quad solid-angle sampling for near or
// elongated light panels (writing exact area-parameterized coordinates back to xi so ReSTIR
// re-evaluation via pt_wf_lamp_fast keeps an exact unit Jacobian) and zero-trig uniform area
// sampling for distant lamps. When fast_arvo is true (converged playable pixels, prev_M >= 8),
// tightens the Arvo solid-angle trigger radius while staying 100% unbiased.
vec3 pt_wf_lamp_draw_ex(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi, bool quantize_unorm16,
    bool fast_arvo, out vec3 y, out float density, out float bound, out bool is_still, out float area_scale)
{
    uint at = LT2_BAKE_LAMPS_AT + k * 16u;
    vec3 p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
    uint kind_word = wf_lamp_word(at + 3u);
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    area_scale = 1.0;
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        vec4 w1 = wf_lamp_vec4(at + 4u);
        vec3 e1 = w1.xyz;
        float area = w1.w;
        vec3 e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        vec3 facing = cross(e1, e2);
        vec3 rel = p - p0;
        if (dot(facing, rel) < -1.0e-5 * (is_quad ? area : 2.0 * area))
            return vec3(0.0);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return vec3(0.0);
        float inv_f = inversesqrt(f2);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return vec3(0.0);
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return vec3(0.0);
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
                drawn = wf_quad_draw(p0, e1, e2, area, p, xi, quantize_unorm16);
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_triangle_draw(p0, e1, e2, area, p, xi, quantize_unorm16);
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        area_scale = max(area, 1.0e-12);
        density = drawn / area_scale;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return vec3(0.0);
        // Tame the bump-map shadow terminator at grazing angles to wall-mounted area lights
        // (Estevez/Chiang): when the lamp is strictly above the geometric face (fl > 0), blend
        // the perturbed bump normal smoothly toward flat_n as fl -> 0 so steep 2001 Xbox bump
        // grooves don't hard-clip into black salt-and-pepper acne beside recessed strip lights.
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return vec3(0.0);
        y = wf_offset(y, normal);
        vec3 col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
        {
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
            if (!(wf_luminance(col) > 0.0))
                return vec3(0.0);
        }
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        bound = wf_luminance(col) * fixture_fade * min(1.0, area / (LT2_BAKE_PI * d2_eff));
        return col * (fixture_fade * emitting * lit / (LT2_BAKE_PI * d2_eff));
    }
    uint index = wf_lamp_word(at + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

vec3 pt_wf_lamp_draw(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi, bool quantize_unorm16,
    out vec3 y, out float density, out float bound)
{
    bool unused_still;
    float unused_area;
    return pt_wf_lamp_draw_ex(k, p, n, flat_n, xi, quantize_unorm16, false,
        y, density, bound, unused_still, unused_area);
}

float pt_lamp_target(PtVertex v, vec3 f, vec3 y, uint lamp)
{
    vec3 l = normalize(y - v.p);
    vec3 response = v.diffuse * pt_diffuse_share(v, l);
    uint kind = wf_lamp_word(LT2_BAKE_LAMPS_AT + lamp * 16u + 3u) & 255u;
    if (!pt_mirror(v) || kind == LT2_BAKE_LAMP_STILL)
    {
        float nl_ratio = 1.0;
        if ((kind & LT2_BAKE_LAMP_BASE_MASK) != LT2_BAKE_LAMP_STILL)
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
    return wf_luminance(f * response);
}

// ReSTIR DI selection target: floors GGX roughness to 0.15 so needle-sharp specular
// peaks don't hijack reservoirs or explode weights across bump-mapped neighbors.
// Actual shading still uses the exact surface roughness.
float pt_lamp_target_ris(PtVertex v, vec3 f, vec3 y, uint lamp)
{
    vec3 l = normalize(y - v.p);
    vec3 response = v.diffuse * pt_diffuse_share(v, l);
    uint kind = wf_lamp_word(LT2_BAKE_LAMPS_AT + lamp * 16u + 3u) & 255u;
    if (!pt_mirror(v) || kind == LT2_BAKE_LAMP_STILL)
    {
        PtVertex vs = v;
        vs.roughness = max(v.roughness, 0.15);
        response += pt_specular(vs, l);
    }
    return wf_luminance(f * response);
}
#endif

// ---------- suns + changing lights (exact match to lt2_pt.comp lines 164-232)
#ifdef WF_NEED_LIGHTS_DIRECT
#ifdef WF_NO_PRIMARY_VIS
#include "scene_records.glsl"
#endif
// Optional Karis (2013) representative-point GGX toggle (HALO_PT_AREA_MRP=1, default 0 =
// unbiased finite-area sampling). Bit 29 of own.seed.w is free (bits 0..24 WF_FLAG_*,
// 25..27 PT_FLAG_*, 28 SER_OWN_FLAG_BOUNCE2); also triggered per-light via LT2_LIGHT_FLAG_AREA_MRP.
#ifndef WF_FLAG_AREA_MRP
#define WF_FLAG_AREA_MRP (1u << 29u)
#endif

// Karis (2013) representative-point GGX specular for finite rectangle / capsule emitters
// with roughness-energy normalization (alpha / alpha_prime)^2. Used ONLY when HALO_PT_AREA_MRP=1
// for highlight-stability A/B comparison; default path uses unbiased finite-area sample q.
vec3 wf_area_mrp_specular(PtVertex vs, Lt2Light l, Lt2LightMore m, int shape, vec3 fallback_l_dir)
{
    vec3 R = reflect(-vs.v, vs.n);
    vec3 to_mrp = vec3(0.0);
    float r_area = 0.0;
    if (shape == LT2_LIGHT_RECTANGLE)
    {
        vec3 c = l.position.xyz;
        vec3 ln = l.axis.xyz;
        float hx = max(l.extent.z, 0.0);
        float hy = max(l.extent.x, 0.0);
        float denom = dot(R, ln);
        vec3 plane_pt;
        if (abs(denom) > 1.0e-5)
        {
            float t_plane = dot(c - vs.p, ln) / denom;
            plane_pt = t_plane > 0.0 ? (vs.p + R * t_plane) : (vs.p + R * length(c - vs.p));
        }
        else
        {
            plane_pt = vs.p + R * length(c - vs.p);
        }
        vec3 rel = plane_pt - c;
        vec3 q_mrp = c + m.left * clamp(dot(rel, m.left), -hx, hx) + m.up * clamp(dot(rel, m.up), -hy, hy);
        to_mrp = q_mrp - vs.p;
        r_area = sqrt(max(4.0 * hx * hy * (1.0 / 3.14159265), 0.0));
    }
    else
    {
        float hl = max(l.extent.z, 0.0);
        float rad = max(l.extent.x, 0.0);
        vec3 L0 = (l.position.xyz - m.left * hl) - vs.p;
        vec3 Ld = m.left * (2.0 * hl);
        float rl0 = dot(R, L0), rld = dot(R, Ld), l0ld = dot(L0, Ld), ld2 = dot(Ld, Ld);
        float t_seg = ld2 > 1.0e-12 ? clamp((rl0 * rld - l0ld) / max(ld2 - rld * rld, 1.0e-6), 0.0, 1.0) : 0.5;
        vec3 L_seg = L0 + Ld * t_seg;
        vec3 ctr = dot(L_seg, R) * R - L_seg;
        float ctr_len = length(ctr);
        to_mrp = L_seg + (ctr_len > 1.0e-6 ? ctr * clamp(rad / ctr_len, 0.0, 1.0) : vec3(0.0));
        r_area = rad;
    }
    float d2_mrp = dot(to_mrp, to_mrp);
    if (!(d2_mrp > 1.0e-12))
        return pt_specular(vs, fallback_l_dir);
    float dist_mrp = sqrt(d2_mrp);
    vec3 l_mrp = to_mrp / dist_mrp;
    if (dot(vs.n, l_mrp) <= 0.0 || dot(vs.face, l_mrp) <= 0.0 ||
        (shape == LT2_LIGHT_RECTANGLE && dot(l.axis.xyz, -l_mrp) <= 0.0))
        return pt_specular(vs, fallback_l_dir);
    float alpha = max(vs.roughness * vs.roughness, 0.001);
    float alpha_prime = clamp(alpha + r_area / max(2.0 * dist_mrp, 1.0e-4), 0.001, 1.0);
    float ratio = alpha / alpha_prime;
    PtVertex vs_mrp = vs;
    vs_mrp.roughness = sqrt(alpha_prime);
    return pt_specular(vs_mrp, l_mrp) * (ratio * ratio);
}

// Evaluate close-range-safe unshadowed irradiance for a changing light (point/spot/panel/line/rectangle/capsule).
// Guards lt2_light_point against zero-length normalize NaNs, smoothly softens micro-normal
// bump-map terminators under point-blank combat lights (spherical/line angular spread), and
// applies a smooth C1 soft-knee above 16.0 so ultra-close blasts never flatten into binary
// {0, max} bump speckles or overwhelm RIS weights.
vec3 wf_eval_changing_irradiance(PtVertex v, Lt2Light l, Lt2LightMore m, vec2 u_uv, out vec3 q_out)
{
    int shape = int(l.axis.w + 0.5);
    bool glowing = (m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;

    vec3 nearest = lt2_light_nearest(l, m, v.p);
    vec3 to_c = nearest - v.p;
    float dc2 = dot(to_c, to_c);
    vec3 centre = l.position.xyz;
    vec3 q;
    if (dc2 <= 1.0e-8)
    {
        // Guard lt2_light_point's normalize(p - centre) against zero-length NaN when the
        // emitter center or line axis coincides with the shaded surface point.
        q = nearest + v.face * 0.02;
        dc2 = 4.0e-4;
    }
    else
    {
        q = lt2_light_point(l, m, centre, v.p, u_uv);
        if (any(isnan(q)) || any(isinf(q)))
            q = nearest + v.face * 0.02;
    }

    if (shape == LT2_LIGHT_POINT && (glowing || projectile || fp_self_light))
    {
        float h_above = dot(v.face, q - v.p);
        float min_h = glowing ? min(max(l.extent.x * 0.35, 0.06), 0.35) : 0.05;
        if (h_above < min_h)
        {
            float c_above = dot(v.face, l.position.xyz - v.p);
            if (c_above + max(l.extent.x, glowing ? 0.15 : 0.08) > 0.0)
                q += v.face * (min_h - h_above);
        }
    }
    q_out = q;

    vec3 n_eval = v.n;
    if (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE)
    {
        // Finite-emitter angular spread: as a close combat light (Needler impact, Sentinel
        // beam, charged Plasma Pistol) approaches a normal-mapped surface, blend v.n smoothly
        // toward v.face so steep bump valleys stay softly lit instead of hard-clipping to 0.
        float d_c = sqrt(max(dc2, 1.0e-8));
        float r_ang = max(l.extent.x, (fp_self_light || glowing || projectile) ? 0.45 : 0.30);
        float near_t = smoothstep(0.12, 0.80, r_ang / max(d_c, 1.0e-4));
        if (near_t > 0.0)
        {
            vec3 n_mix = mix(v.n, v.face, near_t * 0.80);
            float n_len2 = dot(n_mix, n_mix);
            n_eval = n_len2 > 1.0e-8 ? (n_mix * inversesqrt(n_len2)) : v.face;
        }
    }

    vec3 e = lt2_light_unshadowed(l, m, q, v.p, v.face, n_eval);
    if (any(isnan(e)) || any(isinf(e)))
        return vec3(0.0);
    if ((glowing || fp_self_light || projectile) && !(wf_luminance(e) > 0.0) &&
        (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE))
    {
        vec3 to_q = q - v.p;
        float dq2 = dot(to_q, to_q);
        if (dq2 > 1.0e-8 && dot(v.face, to_q) > 0.0)
        {
            vec3 n_fb = normalize(mix(n_eval, v.face, 0.85));
            e = lt2_light_unshadowed(l, m, q, v.p, v.face, n_fb);
            if (any(isnan(e)) || any(isinf(e)))
                return vec3(0.0);
        }
    }
    e = max(e, vec3(0.0));
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        (shape == LT2_LIGHT_POINT || shape == LT2_LIGHT_LINE))
    {
        // Smooth C1 soft-knee on raw per-light irradiance above 16.0 (asymptote 36.0)
        // so point-blank combat blasts keep smooth tonal rolloff without flattening
        // micro-normal gradients into a hard plateau or dominating RIS weights by 1000x.
        float e_lum = wf_luminance(e);
        if (e_lum > 16.0)
        {
            float ex = e_lum - 16.0;
            e *= (16.0 + ex / (1.0 + ex * (1.0 / 20.0))) / e_lum;
        }
    }
    return e;
}

#ifdef WF_NEED_RAY_OPS
bool wf_eval_changing_light(PtVertex v, vec3 origin, uint row, float sample_weight, bool primary,
    bool sampled, inout uint h, inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light)
{
    Lt2Light l = lt2_light_record(row);
    Lt2LightMore m = lt2_light_more(row);
    int shape = int(l.axis.w + 0.5);
    if (shape == LT2_LIGHT_SUN || (m.unlit != 0u && m.unlit == v.owner) ||
        (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return false;
    // Fast range-sphere reject before emitter lookup and light sampling.
    if (l.position.w > 0.0)
    {
        vec3 dl = v.p - l.position.xyz;
        float max_r = l.position.w + max(l.extent.x, 0.0) +
            ((shape == LT2_LIGHT_LINE || shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE) ?
                max(l.extent.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return false;
    }
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return false;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return false;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return false;
#endif
    vec3 q;
    vec3 e = wf_eval_changing_irradiance(v, l, m, wf_random_pair(h), q);
    vec3 to = q - origin;
    float d = length(to);
    if (!(wf_luminance(e) > 0.0) || !(d > 0.0))
        return false;
    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;
    bool finite_area = (shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE);
    float reach = (m.emitter != 0u || carried || projectile || finite_area) ? d : d - max(l.extent.x, 0.0);
    if (reach > 0.0)
    {
        uint saved_mask = wf_ray_mask;
        if (fp_self_light)
            wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
        e *= wf_path_visible(origin, to / d, reach, v.cone,
            carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self_light ? v.owner : 0u),
            carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter);
        wf_ray_mask = saved_mask;
        if (!(wf_luminance(e) > 0.0))
            return false;
    }
    e *= sample_weight;
    vec3 dynamic_d = e * pt_diffuse_share(v, to / d);
    vec3 dynamic_s = vec3(0.0);
    if ((m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u && (!pt_mirror(v) || m.emitter == 0u))
    {
        // Crisp glossy reflections (roughness < 0.30) trace exact 3D combat glow meshes in wf_trace;
        // smoothly fade NEE emitter specular over [0.08, 0.30] so reflections never double-count.
        float emitter_spec = (primary && m.emitter != 0u) ? smoothstep(0.08, 0.30, v.roughness) : 1.0;
        if (emitter_spec > 0.0)
        {
            vec3 l_dir = to / d;
            float fl = max(dot(v.face, l_dir), 0.0);
            float nl = max(dot(v.n, l_dir), 0.0);
            float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
            float nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
            PtVertex vs = v;
            if (!primary)
                vs.roughness = max(v.roughness, 0.25);
            else if (sampled && sample_weight > 1.0 && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.0)
                vs.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.18);
            bool use_mrp = finite_area &&
                (((own.seed.w & WF_FLAG_AREA_MRP) != 0u) || ((m.flags & LT2_LIGHT_FLAG_AREA_MRP) != 0u));
            vec3 spec_brdf = use_mrp ? wf_area_mrp_specular(vs, l, m, shape, l_dir) : pt_specular(vs, l_dir);
            dynamic_s = e * spec_brdf * (emitter_spec * nl_ratio);
        }
    }
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        if (!primary)
        {
            float dlum = wf_luminance(v.diffuse * dynamic_d + dynamic_s);
            if (dlum > 12.0)
            {
                float s = 12.0 / dlum;
                dynamic_d *= s;
                dynamic_s *= s;
            }
        }
        else
        {
            if (sampled && sample_weight > 1.0)
            {
                float ddlum = wf_luminance(dynamic_d);
                if (ddlum > 16.0)
                    dynamic_d *= 16.0 / ddlum;
                float rough_t = smoothstep(0.10, 0.30, v.roughness);
                float tail_s_cap = clamp(max(mix(2.6, 1.4, rough_t), ddlum * 2.5), 0.08, 4.0);
                float dslum = wf_luminance(dynamic_s);
                if (dslum > tail_s_cap)
                    dynamic_s *= tail_s_cap / dslum;
            }
            if (lt2_first_person(v.owner))
            {
                float dslum = wf_luminance(dynamic_s);
                if (dslum > 2.2)
                    dynamic_s *= 2.2 / dslum;
            }
        }
    }
    diffuse += dynamic_d;
    specular += dynamic_s;
    if (primary && (own.seed.w & WF_FLAG_RR) == 0u && lt2_first_person(v.owner) &&
        (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        row >= LT2_LIGHT_ROW_CHANGING && (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u)
        weapon_light += vec2(wf_luminance(dynamic_d), wf_luminance(dynamic_s));
    return true;
}

// Fast early-rejecting target estimator for dynamic changing lights (shared by crowded-cell scan,
// stratified tail draws, and 8x8 spatial tail reuse). Fetches t0/t2/t3 first so out-of-range and
// back-facing lights skip t1, lt2_light_more, emitter lookup, and lt2_light_unshadowed completely.
float wf_changing_light_est(PtVertex v, PtVertex vs, bool glossy_est, uint row)
{
    int r = int(row);
    vec4 t0 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0);
    vec4 t2 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0);
    int shape = int(t2.w + 0.5);
    if (shape == LT2_LIGHT_SUN)
        return 0.0;
    vec4 t3 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0);
    float rad = max(t3.x, 0.0);
    bool has_len = (shape == LT2_LIGHT_LINE || shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE);
    float half_len = has_len ? max(t3.z, 0.0) : 0.0;
    if (t0.w > 0.0)
    {
        vec3 dl = v.p - t0.xyz;
        float max_r = t0.w + rad + half_len;
        if (dot(dl, dl) >= max_r * max_r)
            return 0.0;
    }
    if (shape != LT2_LIGHT_LINE && dot(v.face, t0.xyz - v.p) <= -(rad + half_len))
        return 0.0;
    Lt2LightMore m = lt2_light_more(row);
    if ((m.unlit != 0u && m.unlit == v.owner) || (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return 0.0;
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return 0.0;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return 0.0;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return 0.0;
#endif
    vec4 t1 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0);
    Lt2Light l = Lt2Light(t0, t1, t2, t3);
    vec3 q0 = lt2_light_nearest(l, m, v.p);
    if (dot(v.face, q0 - v.p) <= 0.0 && l.extent.x > 0.0)
        q0 += v.face * l.extent.x;
    vec3 e0 = lt2_light_unshadowed(l, m, q0, v.p, v.face, v.n);
    if (!(wf_luminance(e0) > 0.0))
        return 0.0;
    vec3 resp = v.diffuse;
    if (glossy_est && (m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u)
    {
        vec3 to_q = q0 - v.p;
        float d2_q = dot(to_q, to_q);
        if (d2_q > 1.0e-12)
            resp += pt_specular(vs, to_q * inversesqrt(d2_q));
    }
    return wf_luminance(e0 * max(resp, vec3(0.05)));
}

void wf_direct_suns(PtVertex v, vec3 origin, bool primary, inout uint h, inout vec3 diffuse, inout vec3 specular)
{
    if (!primary && (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
        lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u)
        return;
    float cam_dist = length(pass.camera[0].xyz - v.p);
    // Clean face-aligned shadow-ray bias on world/terrain surfaces so grazing cliffs & hills
    // don't alternate between self-shadowing and full sunlight frame-to-frame (keep tight origin
    // on close-up 1P viewmodels).
    vec3 sun_origin = lt2_first_person(v.owner)
        ? origin
        : (v.p + v.face * max(v.owner == 0u ? 0.0015 : wf_lift(v.p), min(0.0008 * cam_dist, 0.12)));
    for (int s = 0; s < lt2_sun_count(); ++s)
    {
        Lt2Light sun = lt2_sun(s);
        vec3 sun_axis = normalize(sun.axis.xyz);
        vec3 l_raw = lt2_sun_direction(s, wf_random_pair(h));
        // Reduce stochastic sun angular-disk jitter at extreme grazing angles so static terrain
        // and cliff edges stay temporally rock-solid instead of dipping below the horizon plane.
        float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
        float disk_w = smoothstep(0.02, 0.22, grazing_sun);
        vec3 l = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
        float nl = dot(v.n, l);
        float fl = dot(v.face, l);
        bool front_sun = v.foliage ? (fl >= 0.0) : (nl > 0.0 && fl > 0.0);
        bool back_sun = !front_sun && v.foliage;
        if (front_sun || back_sun)
        {
            float back_lift = (v.foliage && v.owner == 0u) ? min(wf_lift(v.p), 0.0012) : wf_lift(v.p);
            vec3 s_orig = front_sun ? sun_origin : (v.p - v.face * back_lift);
            vec3 sun_through = wf_visible(s_orig, l, lt2_sun_reach(sun), v.cone);
            if (v.foliage)
            {
                // Astra earth.comp:140 thin-walled chlorophyll subsurface transmission + grazing fill
                vec3 fol_lobe = vec3(0.225) + max(nl, 0.0) * 0.85 + max(-nl, 0.0) * vec3(0.57, 0.85, 0.39);
                diffuse += sun.colour.rgb * fol_lobe * sun_through * pt_diffuse_share(v, front_sun ? l : -l);
                if (nl > 0.0 && fl > 0.0)
                {
                    PtVertex vs = v;
                    if (!primary)
                        vs.roughness = max(v.roughness, 0.25);
                    vec3 sun_spec = sun.colour.rgb * nl * sun_through * pt_specular(vs, l);
                    if (!primary)
                    {
                        float ss_lum = wf_luminance(sun_spec);
                        if (ss_lum > 4.0)
                            sun_spec *= 4.0 / ss_lum;
                    }
                    specular += sun_spec;
                }
            }
            else
            {
                vec3 e = sun.colour.rgb * nl * sun_through;
                diffuse += e * pt_diffuse_share(v, l);
                PtVertex vs = v;
                if (!primary)
                    vs.roughness = max(v.roughness, 0.25);
                vec3 sun_spec = e * pt_specular(vs, l);
                if (!primary)
                {
                    float ss_lum = wf_luminance(sun_spec);
                    if (ss_lum > 4.0)
                        sun_spec *= 4.0 / ss_lum;
                }
                specular += sun_spec;
            }
        }
    }
}

// Primary suns + deterministic dominant changing lights, returning the tail RIS reservoir
// (dyn_row, dyn_W, dyn_t), canonicalized deterministic exclusion rows (dyn_det), and cell ID
// (dyn_cell = range.x, or 0xffffffffu when not in a crowded cell) for zero-lag 8x8 spatial reuse.
void wf_direct_suns_and_changing_det(PtVertex v, vec3 origin, inout uint h,
    inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light,
    out uint dyn_row, out float dyn_W, out float dyn_t, out uvec3 dyn_det, out uint dyn_cell)
{
    dyn_row = 0xffffffffu;
    dyn_W = 0.0;
    dyn_t = 0.0;
    dyn_det = uvec3(0xffffffffu);
    dyn_cell = 0xffffffffu;

    wf_direct_suns(v, origin, true, h, diffuse, specular);
    uvec2 range = lt2_lights_at(v.p);
    if (range.y == 0u)
        return;
    // Reference mode or small cells: enumerate every changing light deterministically (zero variance).
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    if (!playable || range.y <= 4u)
    {
        for (uint i = 0u; i < range.y; ++i)
            wf_eval_changing_light(v, origin, lt2_light_row(range.x + i), 1.0, true, false, h,
                diffuse, specular, weapon_light);
        return;
    }
    uint flashlight = lt2_changing_flashlight(range);
    if (flashlight != 0xffffffffu)
        wf_eval_changing_light(v, origin, flashlight, 1.0, true, false, h, diffuse, specular, weapon_light);

    // Crowded primary combat cells (>4 changing lights): scan up to 32 strongest lights + 4 stratified
    // tail draws, evaluate dominant lights deterministically via relative dominance budgeting (prioritizing
    // LT2_LIGHT_FLAG_GLOWING transient explosion lights into dyn_det ahead of dim static lamps), and
    // return the tail reservoir for unbiased same-frame 8x8 spatial reuse.
    uint top0_row = 0xffffffffu, top1_row = 0xffffffffu, top2_row = 0xffffffffu, res_row = 0xffffffffu;
    float top0_t = 0.0, top1_t = 0.0, top2_t = 0.0, res_t = 0.0, res_wsum = 0.0;
    float top0_p = 0.0, top1_p = 0.0, top2_p = 0.0;
    bool top0_glow = false, top1_glow = false, top2_glow = false;
    bool glossy_est = v.roughness < 0.50 && any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    PtVertex vs = v;
    vs.roughness = max(v.roughness, 0.20);
    uint scan = min(range.y, (own.seed.w & WF_FLAG_LIGHT_CDF) != 0u ? 6u : 32u);
    for (uint i = 0u; i < scan; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        if (row == flashlight)
            continue;
        float t_est = wf_changing_light_est(v, vs, glossy_est, row);
        if (!(t_est > 0.0))
            continue;
        bool is_glow = (lt2_light_flags(row) & LT2_LIGHT_FLAG_GLOWING) != 0u && t_est >= 0.004;
        float p_est = is_glow ? (t_est * 4.0) : t_est;
        uint drop_row = 0xffffffffu;
        float drop_t = 0.0;
        if (p_est > top0_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = top1_row; top2_t = top1_t; top2_p = top1_p; top2_glow = top1_glow;
            top1_row = top0_row; top1_t = top0_t; top1_p = top0_p; top1_glow = top0_glow;
            top0_row = row;      top0_t = t_est;  top0_p = p_est;  top0_glow = is_glow;
        }
        else if (p_est > top1_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = top1_row; top2_t = top1_t; top2_p = top1_p; top2_glow = top1_glow;
            top1_row = row;      top1_t = t_est;  top1_p = p_est;  top1_glow = is_glow;
        }
        else if (p_est > top2_p)
        {
            drop_row = top2_row; drop_t = top2_t;
            top2_row = row;      top2_t = t_est;  top2_p = p_est;  top2_glow = is_glow;
        }
        else
        {
            drop_row = row;      drop_t = t_est;
        }
        if (drop_row != 0xffffffffu && drop_t > 0.0)
        {
            res_wsum += drop_t;
            if (wf_random(h) * res_wsum < drop_t)
            {
                res_row = drop_row;
                res_t = drop_t;
            }
        }
    }
    // Unbiased 4-stratum CDF sampling over tail lights [scan, range.y) with irradiance-bounded weights.
    if (range.y > scan)
    {
        uint cdf = range.x + range.y;
        uint cdf_start = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + scan - 1u];
        uint cdf_end = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + range.y - 1u];
        if (cdf_end > cdf_start)
        {
            uint tail_mass = cdf_end - cdf_start;
            for (uint ts = 0u; ts < 4u; ++ts)
            {
                float u_stratum = (float(ts) + wf_random(h)) * 0.25;
                uint target_cdf = cdf_start + min(uint(u_stratum * float(tail_mass)), tail_mass - 1u);
                uint lo = scan, hi = range.y;
                while (lo < hi)
                {
                    uint mid = lo + ((hi - lo) >> 1u);
                    if (target_cdf < lt2_buffers[LT2_LISTS_BUFFER].words[cdf + mid])
                        hi = mid;
                    else
                        lo = mid + 1u;
                }
                if (lo >= range.y)
                    continue;
                uint before = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + lo - 1u];
                uint mass = lt2_buffers[LT2_LISTS_BUFFER].words[cdf + lo] - before;
                if (mass == 0u)
                    continue;
                uint row = lt2_light_row(range.x + lo);
                if (row == flashlight)
                    continue;
                float t_est = wf_changing_light_est(v, vs, glossy_est, row);
                if (!(t_est > 0.0))
                    continue;
                float inv_p = min(float(tail_mass) / (4.0 * float(mass)), float(range.y - scan));
                float w_tail = min(t_est * inv_p, min(8.0 * t_est, 16.0));
                if (w_tail > 0.0 && !isinf(w_tail))
                {
                    res_wsum += w_tail;
                    if (wf_random(h) * res_wsum < w_tail)
                    {
                        res_row = row;
                        res_t = t_est;
                    }
                }
            }
        }
    }
    // Deterministic, shadow-independent dominance budgeting with capped relative thresholds so a
    // very bright nearby held weapon never demotes room/console lights into the 1-sample tail and
    // noisy shadow rays never flip dyn_det membership frame-to-frame across spatial neighbors.
    if (top0_row != 0xffffffffu)
    {
        if (top0_t >= 0.0005)
        {
            dyn_det.x = top0_row;
            wf_eval_changing_light(v, origin, top0_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top0_t;
            if (wf_random(h) * res_wsum < top0_t)
            {
                res_row = top0_row;
                res_t = top0_t;
            }
        }
    }
    if (top1_row != 0xffffffffu)
    {
        if (top1_glow || top1_t >= max(0.03, min(0.18 * top0_t, 0.25)))
        {
            dyn_det.y = top1_row;
            wf_eval_changing_light(v, origin, top1_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top1_t;
            if (wf_random(h) * res_wsum < top1_t)
            {
                res_row = top1_row;
                res_t = top1_t;
            }
        }
    }
    if (top2_row != 0xffffffffu)
    {
        if (top2_glow || top2_t >= max(0.08, min(0.30 * top0_t, 0.45)))
        {
            dyn_det.z = top2_row;
            wf_eval_changing_light(v, origin, top2_row, 1.0, true, false, h, diffuse, specular, weapon_light);
        }
        else
        {
            res_wsum += top2_t;
            if (wf_random(h) * res_wsum < top2_t)
            {
                res_row = top2_row;
                res_t = top2_t;
            }
        }
    }
    // Canonicalize exclusion set so adjacent pixels swapping top0/top1 still match in spatial reuse.
    if (dyn_det.x > dyn_det.y) { uint tmp = dyn_det.x; dyn_det.x = dyn_det.y; dyn_det.y = tmp; }
    if (dyn_det.y > dyn_det.z) { uint tmp = dyn_det.y; dyn_det.y = dyn_det.z; dyn_det.z = tmp; }
    if (dyn_det.x > dyn_det.y) { uint tmp = dyn_det.x; dyn_det.x = dyn_det.y; dyn_det.y = tmp; }
    dyn_cell = range.x;
    if (res_row != 0xffffffffu && res_t > 0.0 && res_wsum > 0.0 && !isinf(res_wsum))
    {
        dyn_row = res_row;
        dyn_W = min(res_wsum / res_t, 16.0);
        dyn_t = res_t;
    }
}

void wf_direct_suns_and_changing(PtVertex v, vec3 origin, inout uint h, bool primary,
    inout vec3 diffuse, inout vec3 specular, inout vec2 weapon_light)
{
    if (primary)
    {
        uint dyn_row, dyn_cell;
        float dyn_W, dyn_t;
        uvec3 dyn_det;
        wf_direct_suns_and_changing_det(v, origin, h, diffuse, specular, weapon_light,
            dyn_row, dyn_W, dyn_t, dyn_det, dyn_cell);
        if (dyn_row != 0xffffffffu && dyn_W > 0.0 && dyn_W * dyn_t >= 0.001)
            wf_eval_changing_light(v, origin, dyn_row, dyn_W, true, true, h, diffuse, specular, weapon_light);
        return;
    }
#ifndef WF_SECONDARY_HAS_SUN
#define WF_SECONDARY_HAS_SUN true
#endif
#ifndef WF_SECONDARY_HAS_CHANGING
#define WF_SECONDARY_HAS_CHANGING true
#endif
    if (WF_SECONDARY_HAS_SUN)
        wf_direct_suns(v, origin, false, h, diffuse, specular);
    if (!WF_SECONDARY_HAS_CHANGING)
        return;
    uvec3 range_ex = lt2_lights_at_ex(v.p);
    uvec2 range = range_ex.xy;
    if (range.y == 0u)
        return;
    bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
    // Let lanes with different list lengths shade together. Cells with 2+
    // changing lights evaluate the nearby flashlight first, then draw once
    // from the alias table or CDF (built for all count >= 1). Keep the draw
    // inside the loop because evaluating the flashlight can advance h.
    bool draw = playable && range.y > 1u;
    uint flashlight = 0xffffffffu;
    if (draw && dot(v.p - pass.camera[0].xyz, v.p - pass.camera[0].xyz) < 324.0)
        flashlight = lt2_changing_flashlight(range);
    uint count = draw ? (flashlight != 0xffffffffu ? 2u : 1u) : range.y;
    for (uint i = 0u; i < count; ++i)
    {
        uint row;
        float weight = 1.0;
        bool sampled = draw && i + 1u == count;
        if (!draw)
            row = lt2_light_row(range.x + i);
        else if (!sampled)
            row = flashlight;
        else
        {
            float probability;
            row = lt2_sample_changing_fast(range_ex, wf_next(h), probability);
            if (row == 0xffffffffu || !(probability > 0.0))
                break;
            weight = 1.0 / probability;
        }
        wf_eval_changing_light(v, origin, row, weight, false, sampled, h, diffuse, specular, weapon_light);
    }
}
#endif
#endif

#endif // LT2_PT_WF_LIGHTS_GLSL
