// LT2_VISBUF.FRAG
//
// Wave 3A: Cutout / two-sided / neg-det / FP VisBuf fragment shader (Streams 2 & 3).
// Performs per-material backface culling (handling BSP CW winding and negative-determinant
// mirrored transforms) and bindless animated-UV alpha testing, then writes
// uvec2(v_instance, v_prim_id) where v_instance = (built_id + 1) | (is_fp ? 0x80000000u : 0u).

#version 460
#extension GL_EXT_nonuniform_qualifier : require

#define HIT_MATERIALS (4096u * 4u)
#define HIT_TEXTURES 1024u
#define VISBUF_MAT_ALPHA_TESTED 1u
#define VISBUF_MAT_TWO_SIDED 2u
#define VISBUF_MAT_TRANSPARENT 4u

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

layout(set = 1, binding = 1) uniform sampler2D hit_textures[HIT_TEXTURES];

layout(location = 0) flat in uint v_instance;
layout(location = 1) flat in uint v_prim_id;
layout(location = 2) flat in uint v_mat_kind;
layout(location = 3) in vec2 v_uv;

layout(location = 0) out uvec2 out_vis;

void main()
{
    uint mat_id = v_mat_kind & 0xFFFFu;
    bool neg_det = (v_mat_kind & (1u << 24u)) != 0u;
    bool is_bsp = (v_mat_kind & (1u << 25u)) != 0u;
    if (mat_id >= 4096u)
        discard;
    uint m_at = HIT_MATERIALS + (mat_id << 4u);
    uint m_flags = table.words[m_at + 2u];

    if ((m_flags & VISBUF_MAT_TRANSPARENT) != 0u)
        discard;

    bool front_facing = is_bsp ? !gl_FrontFacing : gl_FrontFacing;
    if (neg_det)
        front_facing = !front_facing;
    if (!front_facing && (m_flags & VISBUF_MAT_TWO_SIDED) == 0u)
        discard;

    if ((m_flags & VISBUF_MAT_ALPHA_TESTED) != 0u)
    {
        uint alpha_slot = min(table.words[m_at + 4u], HIT_TEXTURES - 1u);
        vec2 alpha_scale = vec2(uintBitsToFloat(table.words[m_at + 5u]), uintBitsToFloat(table.words[m_at + 6u]));
        float alpha_cutoff = uintBitsToFloat(table.words[m_at + 3u]);
        vec2 uv = v_uv;
        if (primary_u.scene_at.z != 0u)
        {
            uint frame = primary_u.scene_at.z + mat_id * 8u;
            uv += vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
        }
        if (texture(hit_textures[nonuniformEXT(alpha_slot)], uv * alpha_scale).a <= alpha_cutoff)
            discard;
    }

    out_vis = uvec2(v_instance, v_prim_id);
}
