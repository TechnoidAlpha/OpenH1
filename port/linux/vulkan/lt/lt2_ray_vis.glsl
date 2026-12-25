#ifndef LT2_RAY_VIS_GLSL
#define LT2_RAY_VIS_GLSL

// Canonical 3-Tier Ray Visibility Library (zero cone-footprint, single-rayQueryEXT):
//   Tier 0: lt2_ray_vis_alpha_lod0()        - lean textureLod(..., 0.0) cutout/glass texel fetch
//                                             (zero vertex positions, to_world, wf_cone_footprint, textureGrad)
//           lt2_ray_vis_texel_cone()        - optional cone-footprint textureGrad (crisp specular glass only)
//   Tier 1: lt2_ray_vis_opaque()            - pure hardware-opaque binary test (zero hit_textures)
//           lt2_ray_vis_binary()            - single-rayQueryEXT opaque + alpha-cutout boolean test
//   Tier 2: lt2_ray_vis_blocks_3state()     - single-rayQueryEXT fused opaque + cutout + glass 3-state test
//                                             (0u = clear, 1u = occluded, 2u = glass_hit)
//   Tier 3: lt2_ray_vis_fused_glass()       - single-rayQueryEXT fused opaque + cutout + tinted-glass vec3
//           lt2_ray_vis_fused_glass_masked()- explicit-mask single-fetch fused opaque + cutout + tinted-glass vec3
//           lt2_ray_vis_path_fused_glass()  - path-skipping opaque + cutout + tinted-glass vec3
//                                             (fast-paths !has_skip to fused single-traversal, 1 rayQueryEXT)
//           lt2_ray_vis_transmission_cone() - glass-only transmittance (LOD-0 on rough/diffuse, cone on crisp spec)
//
// Works with both wavefront/SER shaders (lt2_pt_wf_common.glsl with WF_NEED_RAY_OPS) and
// non-wavefront LT2 shaders (lt2_direct.glsl, e.g. lt2_lights_air.comp) via LT2_RAY_VIS_CANDIDATE_MATERIAL.

#ifndef LT2_PATH_MASK_GLASS
#define LT2_PATH_MASK_GLASS 0x80u
#endif
#ifndef LT2_RAY_VIS_CANDIDATE_MATERIAL
#ifdef WF_NEED_RAY_OPS
#define LT2_RAY_VIS_CANDIDATE_MATERIAL(q) wf_candidate_material(q)
#else
#define LT2_RAY_VIS_CANDIDATE_MATERIAL(q) lt2_candidate_material(q)
#endif
#endif

#define LT2_RAY_VIS_CLEAR     0u
#define LT2_RAY_VIS_OCCLUDED  1u
#define LT2_RAY_VIS_GLASS_HIT 2u

// Tier 0: Zero-cone-footprint shadow texel lookup via textureLod(..., 0.0) without vertex
// position loads, object-to-world mat4x3, wf_cone_footprint, or textureGrad VGPR bloat.
vec4 lt2_ray_vis_alpha_lod0(rayQueryEXT q, uint at)
{
    uint mesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u;
    uint attributes = table.words[record + 1u];
    uint i0 = table.words[corners], i1 = table.words[corners + 1u], i2 = table.words[corners + 2u];
    vec2 uv0 = vec2(uintBitsToFloat(table.words[attributes + i0 * 6u]),
        uintBitsToFloat(table.words[attributes + i0 * 6u + 1u]));
    vec2 uv1 = vec2(uintBitsToFloat(table.words[attributes + i1 * 6u]),
        uintBitsToFloat(table.words[attributes + i1 * 6u + 1u]));
    vec2 uv2 = vec2(uintBitsToFloat(table.words[attributes + i2 * 6u]),
        uintBitsToFloat(table.words[attributes + i2 * 6u + 1u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 st = (uv0 + (uv1 - uv0) * b.x + (uv2 - uv0) * b.y) * scale;
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureLod(hit_textures[nonuniformEXT(slot)], st, 0.0);
}

// Candidate blocker test (opaque + alpha-cutout) with 1-bit transparent-glass flag.
bool lt2_ray_vis_blocks_candidate(rayQueryEXT q, out uint glass)
{
    glass = 0u;
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = LT2_RAY_VIS_CANDIDATE_MATERIAL(q);
    if ((table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) == 0u)
        return lt2_ray_vis_alpha_lod0(q, at).a > uintBitsToFloat(table.words[at + 3u]);
    glass = 1u;
    return false;
}

// Candidate blocker + tinted-glass transmittance evaluator.
// Returns true iff the candidate is an opaque or alpha-cutout blocker; otherwise writes
// linear per-channel transmittance into `through` (vec3(1.0) when !allow_glass or alpha miss).
bool lt2_ray_vis_glass_candidate(rayQueryEXT q, bool allow_glass, out vec3 through)
{
    through = vec3(1.0);
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = LT2_RAY_VIS_CANDIDATE_MATERIAL(q);
    bool transparent = (table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) != 0u;
    if (!transparent)
        return lt2_ray_vis_alpha_lod0(q, at).a > uintBitsToFloat(table.words[at + 3u]);
    if (!allow_glass)
        return false;
    vec4 texel = table.words[at + 4u] != 0u ? lt2_ray_vis_alpha_lod0(q, at) : vec4(1.0);
    uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
    if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
        return false;
    vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) *
        (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) : texel.rgb);
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

#ifdef WF_NEED_RAY_OPS
// Tier 1: Single-rayQueryEXT opaque + alpha-cutout binary visibility (true = clear, false = occluded).
bool lt2_ray_vis_binary(vec3 origin, vec3 d, float t_max)
{
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, wf_ray_mask, origin, 0.0, d, t_max))
    {
        uint glass;
        if (lt2_ray_vis_blocks_candidate(q, glass))
            rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// Tier 2: Single-rayQueryEXT fused opaque + alpha-cutout + glass 3-state visibility:
//   LT2_RAY_VIS_CLEAR     (0u) = completely clear (verified_clear)
//   LT2_RAY_VIS_OCCLUDED  (1u) = blocked by opaque or alpha-cutout geometry
//   LT2_RAY_VIS_GLASS_HIT (2u) = clear of opaque/cutout, passed through transparent glass
uint lt2_ray_vis_blocks_3state(vec3 origin, vec3 d, float t_max, bool has_glass)
{
    bool saw_glass = false;
    uint mask = wf_ray_mask | (has_glass ? LT2_PATH_MASK_GLASS : 0u);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, 0.0, d, t_max))
    {
        uint glass;
        if (lt2_ray_vis_blocks_candidate(q, glass))
            rayQueryConfirmIntersectionEXT(q);
        else if (glass != 0u && has_glass)
            saw_glass = true;
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        return LT2_RAY_VIS_OCCLUDED;
    return saw_glass ? LT2_RAY_VIS_GLASS_HIT : LT2_RAY_VIS_CLEAR;
}

// Tier 3: Single-rayQueryEXT fused opaque + alpha-cutout + tinted-glass shadow transmittance.
// With gl_RayFlagsTerminateOnFirstHitEXT, any opaque or cutout hit immediately terminates and
// returns vec3(0.0); if no opaque hit occurs, t_max is never shrunk and every non-opaque glass
// pane along [0, t_max] is visited and multiplied commutatively into `through`.
vec3 lt2_ray_vis_fused_glass(vec3 origin, vec3 d, float t_max, bool has_glass)
{
    uint mask = wf_ray_mask | (has_glass ? LT2_PATH_MASK_GLASS : 0u);
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, 0.0, d, t_max))
    {
        vec3 let_through;
        if (lt2_ray_vis_glass_candidate(q, has_glass, let_through))
            rayQueryConfirmIntersectionEXT(q);
        else if (has_glass)
            through *= let_through;
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT
        ? through : vec3(0.0);
}

// Tier 3 (path-skipping): Opaque + cutout + tinted-glass transmittance with owner/carrier skip
// and emitter self-hit tolerance. Unifies the !has_skip fast path, 4-hop skip loop, and glass
// pass behind ONE lexical rayQueryEXT traversal (1 iteration with TerminateOnFirstHitEXT when
// !has_skip; up to 4 opaque hops + 1 glass pass when has_skip) to cut BVH ISA & VGPR bloat 3x.
vec3 lt2_ray_vis_path_fused_glass(vec3 origin, vec3 d, float t_max, uvec3 skip, uint emitter, bool has_glass)
{
    bool has_skip = (skip.x != 0u || skip.y != 0u || skip.z != 0u || emitter != 0u);
    bool glass_only = false;
    float t_min = 0.0;
    float t_end = t_max;
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    for (uint hop = 0u; hop < 5u; ++hop)
    {
        uint rq_flags = glass_only
            ? gl_RayFlagsCullOpaqueEXT
            : (has_skip ? gl_RayFlagsNoneEXT : gl_RayFlagsTerminateOnFirstHitEXT);
        uint rq_mask = glass_only
            ? LT2_PATH_MASK_GLASS
            : (wf_ray_mask | ((!has_skip && has_glass) ? LT2_PATH_MASK_GLASS : 0u));
        bool allow_glass = glass_only || (!has_skip && has_glass);
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, rq_flags, rq_mask, origin, t_min, d, t_end))
        {
            if (has_skip && !glass_only)
            {
                uint c_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
                uint c_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
                if (lt2_walk_skipped(c_cust, skip) ||
                    (wf_emitter_match(c_inst, emitter) &&
                     rayQueryGetIntersectionTEXT(q, false) >= t_max - 0.12))
                    continue;
            }
            vec3 let_through;
            if (lt2_ray_vis_glass_candidate(q, allow_glass, let_through))
            {
                if (!glass_only)
                    rayQueryConfirmIntersectionEXT(q);
            }
            else if (allow_glass)
            {
                through *= let_through;
            }
        }
        if (!has_skip || glass_only)
            return (glass_only || rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
                ? through : vec3(0.0);
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        {
            if (!has_glass)
                return vec3(1.0);
            glass_only = true;
            t_min = 0.0;
            continue;
        }
        uint h_cust = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
        uint h_inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
        float t_hit = rayQueryGetIntersectionTEXT(q, true);
        if (lt2_walk_skipped(h_cust, skip))
        {
            t_min = t_hit + max(0.002, t_hit * 1.0e-4);
            if (!(t_min < t_end))
            {
                if (!has_glass)
                    return vec3(1.0);
                glass_only = true;
                t_min = 0.0;
            }
            else if (hop == 3u)
            {
                if (!has_glass)
                    return vec3(1.0);
                glass_only = true;
                t_min = 0.0;
            }
            continue;
        }
        if (wf_emitter_match(h_inst, emitter))
        {
            if (t_hit >= t_max - 0.12)
            {
                t_end = t_hit;
                if (!has_glass)
                    return vec3(1.0);
                glass_only = true;
                t_min = 0.0;
                continue;
            }
            return vec3(0.0);
        }
        return vec3(0.0);
    }
    return through;
}

// Tier 0b: Cone-footprint glass texel lookup — executes lean textureLod(..., 0.0) whenever
// cone == vec2(0.0) (all rough/diffuse rays), and reserves vertex positions / to_world /
// wf_cone_footprint / textureGrad strictly for crisp specular glass reflections.
vec4 lt2_ray_vis_texel_cone(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u;
    uint attributes = table.words[record + 1u];
    uint i0 = table.words[corners], i1 = table.words[corners + 1u], i2 = table.words[corners + 2u];
    vec2 uv[3];
    uv[0] = vec2(uintBitsToFloat(table.words[attributes + i0 * 6u]),
        uintBitsToFloat(table.words[attributes + i0 * 6u + 1u]));
    uv[1] = vec2(uintBitsToFloat(table.words[attributes + i1 * 6u]),
        uintBitsToFloat(table.words[attributes + i1 * 6u + 1u]));
    uv[2] = vec2(uintBitsToFloat(table.words[attributes + i2 * 6u]),
        uintBitsToFloat(table.words[attributes + i2 * 6u + 1u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    if (any(notEqual(cone, vec2(0.0))))
    {
        uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
        mat3 to_world = mat3(rayQueryGetIntersectionObjectToWorldEXT(q, false));
        vec3 p0 = uintBitsToFloat(uvec3(table.words[positions + i0 * 3u],
            table.words[positions + i0 * 3u + 1u], table.words[positions + i0 * 3u + 2u]));
        vec3 e1 = to_world * (uintBitsToFloat(uvec3(table.words[positions + i1 * 3u],
            table.words[positions + i1 * 3u + 1u], table.words[positions + i1 * 3u + 2u])) - p0);
        vec3 e2 = to_world * (uintBitsToFloat(uvec3(table.words[positions + i2 * 3u],
            table.words[positions + i2 * 3u + 1u], table.words[positions + i2 * 3u + 2u])) - p0);
        vec2 dx, dy;
        wf_cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), e1, e2, uv, dx, dy);
        return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
    }
    return textureLod(hit_textures[nonuniformEXT(slot)], st, 0.0);
}

// Tier 3b: Glass-only transmittance walk (caller checks wf_has_glass()).
// Rough/diffuse rays pass cone = vec2(0.0) for zero-cone-footprint LOD-0; crisp specular glass
// reflections (delta || cone.y < 0.09) pass live cone for textureGrad mip filtering.
vec3 lt2_ray_vis_transmission_cone(vec3 origin, vec3 d, float t_max, vec2 cone)
{
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsCullOpaqueEXT, LT2_PATH_MASK_GLASS, origin, 0.0, d, t_max))
    {
        if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
            continue;
        uint at = LT2_RAY_VIS_CANDIDATE_MATERIAL(q);
        if ((table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) == 0u)
            continue;
        vec4 texel = vec4(1.0);
        if (table.words[at + 4u] != 0u)
            texel = lt2_ray_vis_texel_cone(q, d, cone, at);
        uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
        if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
            continue;
        vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
            unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) *
            (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) : texel.rgb);
        through *= pow(max(let_through, vec3(0.0)), vec3(2.2));
    }
    return through;
}
#endif // WF_NEED_RAY_OPS

// Tier 1a: Pure hardware-opaque binary visibility (zero hit_textures / alpha-cutout fetches).
// Available to both wavefront/SER and non-wavefront LT2 shaders (e.g. lt2_lights_air.comp).
bool lt2_ray_vis_opaque(vec3 origin, vec3 d, float t_min, float t_max, uint mask)
{
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene,
        gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT,
        mask, origin, t_min, d, t_max))
    {
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// Tier 3 (explicit mask, single texel fetch): Fused opaque + alpha-cutout + tinted-glass
// visibility with caller-supplied ray mask (include LT2_PATH_MASK_GLASS in mask for glass).
vec3 lt2_ray_vis_fused_glass_masked(vec3 origin, vec3 d, float t_max, uint mask)
{
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, 0.0, d, t_max))
    {
        if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        {
            rayQueryConfirmIntersectionEXT(q);
            continue;
        }
        uint at = LT2_RAY_VIS_CANDIDATE_MATERIAL(q);
        bool transparent = (table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) != 0u;
        vec4 texel = vec4(1.0);
        if (!transparent || table.words[at + 4u] != 0u)
            texel = lt2_ray_vis_alpha_lod0(q, at);
        if (!transparent)
        {
            if (texel.a > uintBitsToFloat(table.words[at + 3u]))
                rayQueryConfirmIntersectionEXT(q);
        }
        else
        {
            uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
            if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
                continue;
            vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
                unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) *
                (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) : texel.rgb);
            through *= pow(max(let_through, vec3(0.0)), vec3(2.2));
        }
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT
        ? through : vec3(0.0);
}

#endif // LT2_RAY_VIS_GLSL
