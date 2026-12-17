// True Multi-Stage NVIDIA Hardware SER BSP Closest-Hit Stage:
// Independent register budget (ONLY material_environment + wf_shade_secondary_vertex — zero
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
#define MATERIAL_PT true
#define MATERIAL_SECONDARY_FAST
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
#include "terrain_pbr.glsl"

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

    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    bool delta = specular_path && (packed_flags & WF_RAY_FLAG_DELTA) != 0u;
    bool spec_capture = wf_spec_capture(packed_flags, cone.y);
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
    float wide = cone.x + cone.y * hit_t;
    bool sharc_eligible = !specular_path || (!delta && cone.y >= 0.25);
    vec2 dx, dy;
    wf_cone_footprint(dir, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    material_secondary_diffuse = !specular_path;
    Material m = material_environment(material, st, dx, dy, tbn, dir, pass.owners.y);
    if (!m.known)
        return;
    vec3 bumped = m.normal * (dot(m.normal, flat_n) < 0.0 ? -1.0 : 1.0);
    if (dot(bumped, bumped) > 0.5)
        n = normalize(bumped);

    PtVertex v;
    v.p = bw.x * position[0] + bw.y * position[1] + bw.z * position[2];
    v.face = flat_n;
    v.v = -dir;
    v.n = dot(n, v.v) <= 0.0 ? v.face : n;
    v.diffuse = max(m.diffuse, vec3(0.0));
    v.owner = 0u;
    v.instance = uint(gl_InstanceID);
    v.cone = vec2(wide, 0.0);
    v.triangle = prim;
    lt2_pt_reflectance(lt2_material_reflectance(material), m.specular, m.grazing, m.environment_mask,
        m.environment_mask.r < 0.0 ? m.mask : -1.0, v.f0, v.f90);
    v.roughness = pt_roughness(material, m.roughness, false);
    int terr_biome;
    uint bsp_sc_fam = lt2_material_scenery_family(material, terr_biome);
    if (bsp_sc_fam == PT_MAT_SCENERY_FAMILY_TERRAIN && flat_n.z > 0.45)
    {
        vec3 terr_diff, terr_n, terr_f0, terr_f90;
        float terr_r;
        terrain_pbr_eval(1, terr_biome, v.p, v.face, v.n, v.p + v.v * hit_t,
            v.diffuse, 1.0, max(wide, 1.0e-5),
            terr_diff, terr_n, terr_r, terr_f0, terr_f90);
        v.diffuse = terr_diff;
        v.n = dot(terr_n, v.v) <= 0.0 ? v.face : terr_n;
        v.f0 = terr_f0;
        v.f90 = terr_f90;
        v.roughness = terr_r;
    }
    else if (bsp_sc_fam == PT_MAT_SCENERY_FAMILY_CLIFF)
    {
        vec3 cliff_diff, cliff_n, cliff_f0, cliff_f90;
        float cliff_r;
        cliff_pbr_eval(1, terr_biome, v.p, v.face, v.n, v.p + v.v * hit_t,
            v.diffuse, max(wide, 1.0e-5),
            cliff_diff, cliff_n, cliff_r, cliff_f0, cliff_f90);
        v.diffuse = cliff_diff;
        v.n = dot(cliff_n, v.v) <= 0.0 ? v.face : cliff_n;
        v.f0 = cliff_f0;
        v.f90 = cliff_f90;
        v.roughness = cliff_r;
    }
    if (pass.weather_params.x > 0.5 && pass.weather_params.x < 1.5 && pass.weather_params.z > 0.0)
    {
        lt2_weather_apply_surface(v.p, v.face, v.owner, v.n, v.roughness, v.f0, v.f90);
        if (dot(v.n, v.v) <= 0.0)
            v.n = v.face;
    }
    v.foliage = false;

    if (!sharc_eligible && !delta && cone.y >= 0.09 && v.roughness >= 0.75 &&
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
    if ((own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
        pt_vote_random = pcg4d(uvec4(ray_idx, own.seed.x, ray_idx, 0x564f5445u)).yz;
    wf_shade_secondary_vertex(v, m.emission, weight_f, through_f,
        ray_idx, packed_flags, h, delta, sharc_eligible, spec_capture, hit_t, cone.y);
}
