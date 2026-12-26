#include "lt2_glow_draw.glsl"
#include "lt2_material.glsl"

// xgpu_stream.h's instance kinds. The body and first-person weapon occupy different projections.
// Additive draw meshes have their own bit and never block a shadow or end a path.
#define LT2_PATH_MASK_PHYSICAL 0x1fu
#define LT2_PATH_MASK_FIRST_PERSON 0x04u
#define LT2_PATH_MASK_PLAYER 0x08u
#define LT2_PATH_MASK_GLOW 0x20u

uint lt2_path_mask(uint owner)
{
    uint omit = lt2_first_person(owner) ? LT2_PATH_MASK_PLAYER
        : (lt2_player_legs(owner) ? (LT2_PATH_MASK_PLAYER | LT2_PATH_MASK_FIRST_PERSON) : LT2_PATH_MASK_FIRST_PERSON);
    return LT2_PATH_MASK_PHYSICAL & ~omit;
}

// The hit table's current draw records are sorted by submitted instance. The TLAS contains only the built instances.
uint lt2_path_glow_draw(uint instance, uint material)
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

// A delta continuation has no explicit area-light sample. Add each visible card to the background
// along that ray. The physical closest hit clips the segment, and glass is integrated up to each card.
vec3 lt2_path_glow(vec3 origin, vec3 d, float t_max, vec2 cone, float nearest_glass)
{
    vec3 sum = vec3(0.0);
    if (pass.scene_at.w == 0u)
        return sum;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsNoOpaqueEXT, LT2_PATH_MASK_GLOW, origin, 0.0, d, t_max))
    {
        Committed c;
        c.t = rayQueryGetIntersectionTEXT(q, false);
        c.geometry = rayQueryGetIntersectionGeometryIndexEXT(q, false);
        c.sbt = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
        c.custom = rayQueryGetIntersectionInstanceCustomIndexEXT(q, false);
        c.instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
        c.primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
        c.barycentrics = rayQueryGetIntersectionBarycentricsEXT(q, false);
        c.to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
        uint material;
        vec2 st, uv[3];
        vec3 p[3];
        mat3 tbn;
        if (!hit_surface(c, material, st, uv, p, tbn))
            continue;
        // world_rt_face_out winds each emitting side outward. A two-sided model has two opposite triangles.
        vec3 e1 = p[1] - p[0], e2 = p[2] - p[0];
        if (dot(cross(e1, e2), d) >= 0.0)
            continue;
        uint draw = lt2_path_glow_draw(c.instance, material);
        if (draw == 0u)
            continue;
        vec2 dx, dy;
        cone_footprint(d, cone.x + cone.y * c.t, e1, e2, uv, dx, dy);
        vec3 emission = pow(glow_run(draw, st, dx, dy), vec3(2.2)) * lt2_material_emission_scale(material);
        if (any(greaterThan(emission, vec3(0.0))))
        {
            if (nearest_glass <= c.t)
                emission *= lt2_bake_transmission(origin, d, c.t, cone);
            sum += emission;
        }
    }
    return sum;
}

// a ray's lift off a surface at p (lt2_bake.comp's)
float lt2_reference_lift(vec3 p)
{
    return 0.004 + 2.0e-6 * max(max(abs(p.x), abs(p.y)), abs(p.z));
}

// the light the scene lets through from origin along d for t_max, the instances skip leaves out (a light's owner
// and carrier; lt2_common.glsl's LT2_SKIP_WALK): 0 where blocked, else the transparent
// surfaces' transmissions on it
bool lt2_path_skip(uint custom, uint instance, uvec3 skip, uint emitter)
{
    return lt2_walk_skipped(custom, skip) || instance + 1u == emitter;
}

vec3 lt2_path_visible(vec3 origin, vec3 d, float t_max, vec2 cone, uvec3 skip, uint emitter)
{
    vec3 through = vec3(1.0);
    rayQueryEXT q;
    for (uint walk = 0u; walk < 2u; walk++)
    {
        through = vec3(1.0);
        LT2_SKIP_WALK(q, walk, gl_RayFlagsTerminateOnFirstHitEXT, LT2_BAKE_MASK_TRACED, origin, d, t_max)
        {
            if (lt2_path_skip(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false)),
                uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), skip, emitter))
                continue;
            vec3 let_through;
            if (lt2_bake_candidate(q, d, cone, let_through))
                rayQueryConfirmIntersectionEXT(q);
            else
                through *= let_through;
        }
        if (walk == 1u || rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ||
            !lt2_path_skip(uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)),
                uint(rayQueryGetIntersectionInstanceIdEXT(q, true)), skip, emitter))
            break;
    }
    return rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT ? vec3(0.0) : through;
}

// Evaluate the posed mesh and texture footprint at a committed path hit.
bool lt2_path_hit(Lt2BakeHit hit, vec3 d, vec2 cone, out Material m, out vec3 p, out vec3 n,
    out vec3 flat_n, out bool lamp, out float wide, out uint material, out uint triangle)
{
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!hit_surface(hit.c, material, st, uv, position, tbn))
        return false;
    flat_n = cross(position[1] - position[0], position[2] - position[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : tbn[2];
    // (its front the side its interpolated normal is on: the triangles' winding does not say it (the structure's
    // is the other way round), and tested so every structure hit was taken for its back, the path ended, no
    // bounce off the structure at all; the bake's test, lt/lt2_bake.comp's, and lt2_still.comp's front)
    flat_n = dot(flat_n, tbn[2]) < 0.0 ? -flat_n : flat_n;
    // (the structure seen from behind: a point inside the sealed level, no light)
    uint mesh = hit.c.sbt & (HIT_MESHES - 1u);
    bool structure = mesh == table.words[LT2_BAKE_HEADER + 1u];
    if (dot(flat_n, d) > 0.0)
    {
        if (structure)
            return false;
        flat_n = -flat_n;
    }
    n = tbn[2] * (dot(tbn[2], flat_n) < 0.0 ? -1.0 : 1.0);
    wide = cone.x + cone.y * hit.t;
    vec2 dx, dy;
    cone_footprint(d, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    if ((table.words[HIT_EVALS + material * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
    {
        vec3 si, cc;
        instance_colours(pass.owners.z, hit.instance, material, si, cc);
        m = material_model(material, st, dx, dy, tbn, d, si, cc);
    }
    else
        m = material_environment(material, st, dx, dy, tbn, d, pass.owners.y);
    if (!m.known)
        return false;
    lamp = structure && uintBitsToFloat(table.words[HIT_EVALS + material * 32u + 31u]) > 0.0;
    vec3 bumped = m.normal * (dot(m.normal, flat_n) < 0.0 ? -1.0 : 1.0);
    if (dot(bumped, bumped) > 0.5)
        n = normalize(bumped);
    vec3 w = vec3(1.0 - hit.c.barycentrics.x - hit.c.barycentrics.y, hit.c.barycentrics);
    p = w.x * position[0] + w.y * position[1] + w.z * position[2];
    triangle = structure ? hit.c.primitive + (hit.c.geometry == 1 ? table.words[(mesh << 2) + 3u] : 0u) :
        LT2_BAKE_NO_TRIANGLE;
    return true;
}
