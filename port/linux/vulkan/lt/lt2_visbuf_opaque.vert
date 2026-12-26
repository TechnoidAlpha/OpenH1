// LT2_VISBUF_OPAQUE.VERT
//
// Wave 17B: Ultra-lean opaque-only VisBuf vertex shader for Stream 0 (World Opaque BSP,
// CW backface cull) and Stream 1 (World Opaque Models, CCW backface cull).
// Paired with lt2_visbuf_opaque.frag (Hardware Early-Z, zero discard):
//   - Exports ONLY 2 flat uints (v_instance, v_prim_id) instead of 5 scalars (60% less
//     VS->PS parameter cache bandwidth).
//   - Zero material table / flag / UV reads and zero per-vertex tri_count integer division.
//   - Skinned opaque models skip mesh materials/tri_count reads completely.

#version 460
#extension GL_GOOGLE_include_directive : require

#include "scene_records.glsl"

#ifndef SCENE_MESH_TRI_COUNT
#define SCENE_MESH_TRI_COUNT 1u
#endif
#ifndef SCENE_INSTANCE_PREV_MESH_KIND
#define SCENE_INSTANCE_PREV_MESH_KIND 14u
#endif

#define VISBUF_SKINNED_WORDS 6u

layout(push_constant) uniform VisBufPush
{
    mat4 world_to_clip;
    uint scene_instance_base;
    uint scene_prev_base;
    uint flags;
    uint structure_mesh;
} pc;

layout(set = 0, binding = 0, std140) uniform PrimaryUniforms
{
    vec4 camera[4];
    ivec4 corners;
    ivec4 rectangle;
    uvec4 scene_at;
    vec4 world_to_clip[4];
    vec4 prev_world_to_clip[4];
    vec4 frustum[6];
    vec4 depth_motion;
    uvec4 counts;
    vec4 fp_camera[4];
    vec4 fp_world_to_clip[4];
    vec4 fp_prev_world_to_clip[4];
    vec4 fp_depth_range;
} primary_u;

layout(set = 1, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;

layout(set = 1, binding = 2, std430) readonly buffer HitSkinned
{
    uint words[];
} hit_skinned;

layout(location = 0) flat out uint v_instance;
layout(location = 1) flat out uint v_prim_id;

void main()
{
    uint built_id = uint(gl_InstanceIndex);
    uint vert_idx = uint(gl_VertexIndex);

    uint inst_at = pc.scene_instance_base + built_id * SCENE_INSTANCE_WORDS;
    uint prev_at = pc.scene_prev_base + built_id * SCENE_INSTANCE_PREV_WORDS;
    uint mesh = table.words[prev_at + SCENE_INSTANCE_PREV_MESH_KIND] & 0xFFFFu;

    uint record = mesh << 2u;
    uint corners_at = table.words[record + 0u];
    uint corner_v = table.words[corners_at + vert_idx];

    uint skinned = table.words[inst_at + SCENE_INSTANCE_SKINNED];
    vec3 local_pos;
    if (skinned != 0u)
    {
        uint sk = (skinned - 1u) + corner_v * VISBUF_SKINNED_WORDS;
        local_pos = uintBitsToFloat(uvec3(
            hit_skinned.words[sk + 0u],
            hit_skinned.words[sk + 1u],
            hit_skinned.words[sk + 2u]));
    }
    else
    {
        uint materials_at = table.words[record + 2u];
        uint mesh_rec = primary_u.scene_at.x + SCENE_MESH_OFFSET + mesh * SCENE_MESH_WORDS;
        uint tri_count = table.words[mesh_rec + SCENE_MESH_TRI_COUNT];
        uint positions_at = materials_at + ((tri_count + 1u) >> 1u);
        uint p_at = positions_at + corner_v * 3u;
        local_pos = uintBitsToFloat(uvec3(
            table.words[p_at + 0u],
            table.words[p_at + 1u],
            table.words[p_at + 2u]));
    }

    uint xf = inst_at + SCENE_INSTANCE_TRANSFORM;
    vec4 r0 = uintBitsToFloat(uvec4(table.words[xf + 0u], table.words[xf + 1u], table.words[xf + 2u], table.words[xf + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[xf + 4u], table.words[xf + 5u], table.words[xf + 6u], table.words[xf + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[xf + 8u], table.words[xf + 9u], table.words[xf + 10u], table.words[xf + 11u]));
    vec4 lp4 = vec4(local_pos, 1.0);
    vec3 world_pos = vec3(dot(r0, lp4), dot(r1, lp4), dot(r2, lp4));

    v_instance = built_id + 1u;
    v_prim_id = vert_idx / 3u;
    gl_Position = pc.world_to_clip * vec4(world_pos, 1.0);
}
