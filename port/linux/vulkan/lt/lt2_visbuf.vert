// LT2_VISBUF.VERT
//
// #4 GPU-Driven Compact VisBuf vertex shader: pulls geometry directly from the RT hit table
// (set 1 binding 0) and GPU-skinned vertex buffer (set 1 binding 2) via gl_InstanceIndex
// (built_id) and gl_VertexIndex (3 * prim_id + corner), emitting zero-vertex-input draws
// driven by vkCmdDrawIndirectCount.

#version 460
#extension GL_GOOGLE_include_directive : require

#include "scene_records.glsl"

#ifndef SCENE_INSTANCE_PREV_MESH_KIND
#define SCENE_INSTANCE_PREV_MESH_KIND 14u
#define SCENE_INSTANCE_PREV_OWNER 15u
#endif

#define HIT_MATERIALS (4096u * 4u)
#define VISBUF_SKINNED_WORDS 6u
#define VISBUF_MAT_TRANSPARENT 4u

layout(push_constant) uniform VisBufPush
{
    mat4 world_to_clip;
    uint scene_instance_base;
    uint scene_prev_base;
    uint flags;          // bit 0 = is_fp, bit 1 = opaque_only
    uint structure_mesh; // BSP structure mesh id (0 = fallback to table.words[1])
} pc;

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
layout(location = 2) flat out uint v_mat_kind;
layout(location = 3) out vec2 v_uv;

void main()
{
    uint built_id = uint(gl_InstanceIndex);
    uint vert_idx = uint(gl_VertexIndex);
    uint prim_id = vert_idx / 3u;
    bool is_fp = (pc.flags & 1u) != 0u;
    bool opaque_only = (pc.flags & 2u) != 0u;

    uint inst_at = pc.scene_instance_base + built_id * SCENE_INSTANCE_WORDS;
    uint prev_at = pc.scene_prev_base + built_id * SCENE_INSTANCE_PREV_WORDS;
    uint mesh_kind = table.words[prev_at + SCENE_INSTANCE_PREV_MESH_KIND];
    uint mesh = mesh_kind & 0xFFFFu;
    uint kind = mesh_kind >> 16u;

    uint record = mesh << 2u;
    uint corners_at = table.words[record + 0u];
    uint attributes_at = table.words[record + 1u];
    uint materials_at = table.words[record + 2u];
    uint tri_count = (attributes_at - corners_at) / 3u;

    uint mat_id = 0u;
    if (!opaque_only)
    {
        uint m_flags = VISBUF_MAT_TRANSPARENT;
        if (prim_id < tri_count)
        {
            uint mat_word = table.words[materials_at + (prim_id >> 1u)];
            mat_id = (mat_word >> ((prim_id & 1u) << 4u)) & 0xFFFFu;
            if (mat_id < 4096u)
                m_flags = table.words[HIT_MATERIALS + (mat_id << 4u) + 2u];
        }

        // Cull transparent triangles (glass/water) in vertex stage so primary VisBuf stays opaque-only.
        if ((m_flags & VISBUF_MAT_TRANSPARENT) != 0u)
        {
            v_instance = 0u;
            v_prim_id = 0u;
            v_mat_kind = 0u;
            v_uv = vec2(0.0);
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }

    uint corner_v = table.words[corners_at + vert_idx];
    if (!opaque_only)
    {
        uint attr_v = attributes_at + corner_v * 6u;
        v_uv = vec2(uintBitsToFloat(table.words[attr_v + 0u]), uintBitsToFloat(table.words[attr_v + 1u]));
    }
    else
    {
        v_uv = vec2(0.0);
    }

    uint skinned = table.words[inst_at + SCENE_INSTANCE_SKINNED];
    vec3 local_pos;
    if (skinned != 0u)
    {
        uint sk = (skinned - 1u) + corner_v * VISBUF_SKINNED_WORDS;
        local_pos = uintBitsToFloat(uvec3(hit_skinned.words[sk + 0u], hit_skinned.words[sk + 1u], hit_skinned.words[sk + 2u]));
    }
    else
    {
        uint positions_at = materials_at + ((tri_count + 1u) >> 1u);
        uint p_at = positions_at + corner_v * 3u;
        local_pos = uintBitsToFloat(uvec3(table.words[p_at + 0u], table.words[p_at + 1u], table.words[p_at + 2u]));
    }

    uint xf = inst_at + SCENE_INSTANCE_TRANSFORM;
    vec4 r0 = uintBitsToFloat(uvec4(table.words[xf + 0u], table.words[xf + 1u], table.words[xf + 2u], table.words[xf + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[xf + 4u], table.words[xf + 5u], table.words[xf + 6u], table.words[xf + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[xf + 8u], table.words[xf + 9u], table.words[xf + 10u], table.words[xf + 11u]));
    vec4 lp4 = vec4(local_pos, 1.0);
    vec3 world_pos = vec3(dot(r0, lp4), dot(r1, lp4), dot(r2, lp4));

    uint structure_mesh = pc.structure_mesh != 0u ? pc.structure_mesh : table.words[1u];
    bool is_bsp = (structure_mesh != 0u) ? (mesh == structure_mesh) : (kind == 0u);
    bool neg_det = !opaque_only && (dot(cross(r0.xyz, r1.xyz), r2.xyz) < 0.0);

    // Locked contract with Wave 3B: world = built_id + 1, FP = (built_id + 1) | 0x80000000u
    v_instance = (built_id + 1u) | (is_fp ? 0x80000000u : 0u);
    v_prim_id = prim_id;
    v_mat_kind = mat_id | ((kind & 0xFFu) << 16u) | (neg_det ? (1u << 24u) : 0u) | (is_bsp ? (1u << 25u) : 0u);

    gl_Position = pc.world_to_clip * vec4(world_pos, 1.0);
}
