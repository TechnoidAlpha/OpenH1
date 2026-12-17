// True Multi-Stage NVIDIA Hardware SER Model Closest-Hit Stage (Lean Pillar #1B):
// Independent register budget (PBR_EVAL_MODEL_ONLY + PBR_EVAL_NO_SCENERY + hit_skinned +
// wf_shade_secondary_vertex — zero BVH traversal, zero inline procedural scenery/actor trees;
// samples canonical PbrMaterial + Track 4 baked Toksvig synth_norm_slot / synth_orm_slot maps)
// invoked in hardware-reordered mat_id-coherent warps.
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
#define WF_NEED_RAY_OPS
#define WF_NEED_LAMPS
#define WF_NEED_LIGHTS_DIRECT
#define WF_USE_PT_SECONDARY
#define WF_USE_SHARC
#define WF_NEED_SECONDARY_SHADE
#define WF_SECONDARY_FAST_LAMP
#include "lt2_pt_wf_common.glsl"
#include "lt2_pt_ser_payload.glsl"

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

layout(location = 0) rayPayloadInEXT SerPayload payload;
hitAttributeEXT vec2 attribs;
layout(shaderRecordEXT) buffer SbtMesh
{
    uint mesh;
} sbt_data;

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
    uint h_instance = uint(gl_InstanceID);

    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool delta = specular_path && (packed_flags & WF_RAY_FLAG_DELTA) != 0u;
    bool spec_capture = wf_spec_capture(packed_flags, cone.y);
    ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
    wf_ray_mask = wf_path_mask_fp((packed_flags & WF_RAY_FLAG_FIRST_PERSON) != 0u);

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
    v.foliage = surf.foliage || (((pbr_hdr >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK) == 9u);

    if (is_still_scenery && !sharc_eligible && !delta && cone.y >= 0.09 && v.roughness >= 0.75 &&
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
    wf_shade_secondary_vertex(v, surf.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, spec_capture, hit_t, cone.y);
}
