#version 460

// Layer 3: Mode 0 hardware instanced raster vertex shader for TLAS-instanced 3D opaque micro-clutter
// prototypes (lush meadow grass carpet, tall seed-head tufts, weathered desert scree/gravel, coastal shells).
// Pulls prototype vertices + per-instance rigid (s * R) transform & packed_tint directly from HitTable
// (set 4, binding 0) so rasterized primary geometry matches RT acceleration structures bit-for-bit.

layout(set = 0, binding = 0, std140) uniform ClutterConstants
{
    vec4 proj[4];           // current world->clip projection
    vec4 prev_proj[4];      // previous frame world->clip projection
    vec4 sc_scale;          // screen conversion scale
    vec4 sc_offset;         // screen conversion offset
    uvec4 chunk_meta;       // x = corners_word, y = positions_word, z = attributes_word, w = materials_word
    uvec4 extra;            // x = pt_flags, y = biome, z = tri_count, w = inst_base_word
} cc;

layout(set = 0, binding = 1, std140) uniform Draw
{
    layout(offset = 0) vec4 viewport_scale;
    layout(offset = 16) vec4 viewport_offset;
    layout(offset = 36) float screen_offset;
    layout(offset = 1156) float depth_bias;
} draw;

layout(set = 4, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;

invariant gl_Position;

layout(location = 0) out vec3 v_world_pos;
layout(location = 1) out vec3 v_world_normal;
layout(location = 2) out vec4 v_color_kind;
layout(location = 3) out vec2 v_uv;
layout(location = 4) flat out uint v_mat_id;
layout(location = 5) flat out uint v_pt_flags;

vec3 unfold_oct16(uint pk)
{
    vec2 e = unpackSnorm2x16(pk);
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

vec4 project_point(vec4 m[4], vec3 p)
{
    return vec4(
        dot(m[0].xyz, p) + m[0].w,
        dot(m[1].xyz, p) + m[1].w,
        dot(m[2].xyz, p) + m[2].w,
        dot(m[3].xyz, p) + m[3].w);
}

vec3 safe_vscale(vec3 s)
{
    return vec3(
        s.x != 0.0 ? s.x : 1.0,
        s.y != 0.0 ? s.y : 1.0,
        s.z != 0.0 ? s.z : 1.0);
}

void main()
{
    uint corner_idx = uint(gl_VertexIndex);
    uint prim = corner_idx / 3u;
    uint vidx = table.words[cc.chunk_meta.x + corner_idx];
    uint p_at = cc.chunk_meta.y + vidx * 3u;
    uint a_at = cc.chunk_meta.z + vidx * 6u;

    vec3 lpos = vec3(
        uintBitsToFloat(table.words[p_at + 0u]),
        uintBitsToFloat(table.words[p_at + 1u]),
        uintBitsToFloat(table.words[p_at + 2u]));

    vec2 uv = vec2(
        uintBitsToFloat(table.words[a_at + 0u]),
        uintBitsToFloat(table.words[a_at + 1u]));
    vec3 lnorm = unfold_oct16(table.words[a_at + 2u]);
    vec2 tint_rg = unpackUnorm2x16(table.words[a_at + 4u]);
    vec2 tint_bk = unpackUnorm2x16(table.words[a_at + 5u]);

    // Hardware-instanced rigid transform (s * R, row-major 3x4) & per-instance packed_tint from HitTable
    vec3 wpos = lpos;
    vec3 wnorm = lnorm;
    vec3 mod_rgb = vec3(tint_rg.x, tint_rg.y, tint_bk.x);
    float inst_alpha = tint_bk.y;
    if (cc.extra.w != 0u)
    {
        uint inst_at = cc.extra.w + uint(gl_InstanceIndex) * 16u;
        vec4 r0 = uintBitsToFloat(uvec4(
            table.words[inst_at + 0u], table.words[inst_at + 1u],
            table.words[inst_at + 2u], table.words[inst_at + 3u]));
        vec4 r1 = uintBitsToFloat(uvec4(
            table.words[inst_at + 4u], table.words[inst_at + 5u],
            table.words[inst_at + 6u], table.words[inst_at + 7u]));
        vec4 r2 = uintBitsToFloat(uvec4(
            table.words[inst_at + 8u], table.words[inst_at + 9u],
            table.words[inst_at + 10u], table.words[inst_at + 11u]));
        vec4 lp4 = vec4(lpos, 1.0);
        wpos = vec3(dot(r0, lp4), dot(r1, lp4), dot(r2, lp4));

        // Rigid uniform-scale rotation preserves normals under mat3(xform) * lnorm followed by normalize
        vec3 wn = vec3(dot(r0.xyz, lnorm), dot(r1.xyz, lnorm), dot(r2.xyz, lnorm));
        wnorm = dot(wn, wn) > 1.0e-12 ? normalize(wn) : vec3(0.0, 0.0, 1.0);

        uint packed_tint = table.words[inst_at + 12u];
        if (packed_tint != 0u && packed_tint != 0xFFFFFFFFu)
        {
            vec4 inst_tint = unpackUnorm4x8(packed_tint);
            mod_rgb *= (inst_tint.rgb * 2.0);
            inst_alpha = inst_tint.a;
        }
    }

    uint mword = table.words[cc.chunk_meta.w + (prim >> 1u)];
    uint mat_id = (mword >> ((prim & 1u) << 4u)) & 0xFFFFu;

    vec4 clip = project_point(cc.proj, wpos);
    vec3 vscale = safe_vscale(draw.viewport_scale.xyz);
    vec2 m_shift = vec2(0.5 + draw.screen_offset, 0.5);

    vec3 pos_xyz = (clip.xyz * cc.sc_scale.xyz +
        ((cc.sc_offset.xyz + vec3(m_shift, 0.0)) - draw.viewport_offset.xyz) * clip.w) / vscale;

    float z_rev = clip.w - pos_xyz.z;
    if (cc.sc_scale.z == vscale.z && cc.sc_offset.z == draw.viewport_offset.z)
    {
        vec4 row = cc.proj[3] - cc.proj[2];
        z_rev = dot(wpos, row.xyz) + row.w;
    }
    z_rev += draw.depth_bias * clip.w;

    vec4 pos = vec4(pos_xyz.xy, z_rev, clip.w);
    if (!(abs(pos.w) > 0.0))
        pos = vec4(0.0, 0.0, 0.0, -1.0);
    pos.y = -pos.y;
    gl_Position = pos;

    v_world_pos = wpos;
    v_world_normal = wnorm;
    v_color_kind = vec4(mod_rgb, inst_alpha);
    v_uv = uv;
    v_mat_id = mat_id;
    v_pt_flags = cc.extra.x;
}
