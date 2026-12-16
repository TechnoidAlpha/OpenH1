// LT2_VISBUF.FRAG
//
// #4 GPU-Driven Compact VisBuf fragment shader: performs per-material backface culling
// (one-sided surfaces discarded on backfaces; two-sided kept) and bindless alpha testing,
// then writes uvec2(built_instance_id + 1, prim_id) into the RG32_UINT visibility buffer.

#version 460
#extension GL_EXT_nonuniform_qualifier : require

#define HIT_MATERIALS (4096u * 4u)
#define HIT_EVALS (4096u * 4u + 4096u * 16u)
#define EVAL_CLASS_ENVIRONMENT 1u
#define HIT_TEXTURES 512u
#define VISBUF_MAT_ALPHA_TESTED 1u
#define VISBUF_MAT_TWO_SIDED 2u
#define VISBUF_MAT_TRANSPARENT 4u

layout(set = 1, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;

layout(set = 1, binding = 1) uniform sampler2D hit_textures[HIT_TEXTURES];

layout(location = 0) flat in uint v_instance;
layout(location = 1) flat in uint v_prim_id;
layout(location = 2) flat in uint v_mat_kind;
layout(location = 3) in vec2 v_uv;

layout(location = 0) out uvec2 out_vis;

void main()
{
    uint mat_id = v_mat_kind & 0xFFFFu;
    uint kind = v_mat_kind >> 16u;
    uint m_at = HIT_MATERIALS + (mat_id << 4u);
    uint m_flags = table.words[m_at + 2u];

    if ((m_flags & VISBUF_MAT_TRANSPARENT) != 0u)
        discard;
    uint ev_class = table.words[HIT_EVALS + mat_id * 32u + 1u] & 15u;
    bool is_bsp = (kind == 0u && ev_class == EVAL_CLASS_ENVIRONMENT);
    bool front_facing = is_bsp ? !gl_FrontFacing : gl_FrontFacing;
    if (!front_facing && (m_flags & VISBUF_MAT_TWO_SIDED) == 0u)
        discard;

    if ((m_flags & VISBUF_MAT_ALPHA_TESTED) != 0u)
    {
        uint alpha_slot = min(table.words[m_at + 4u], HIT_TEXTURES - 1u);
        vec2 alpha_scale = vec2(uintBitsToFloat(table.words[m_at + 5u]), uintBitsToFloat(table.words[m_at + 6u]));
        float alpha_cutoff = uintBitsToFloat(table.words[m_at + 3u]);
        if (texture(hit_textures[nonuniformEXT(alpha_slot)], v_uv * alpha_scale).a <= alpha_cutoff)
            discard;
    }

    out_vis = uvec2(v_instance + 1u, v_prim_id);
}
