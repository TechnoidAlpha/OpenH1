#version 460

// Layer 1: Mode 0 hardware raster vertex shader for host-subdivided & displaced BSP terrain.
// Pulls displaced world position, UV, oct16 normal & oct16 tangent directly from HitTable
// (set 4, binding 0) via gl_VertexIndex (zero vertex-buffer inputs, zero 16-bit index limit).
// Output interface matches material_draw[_opaque]_pt.frag (!MODEL) locations 0..10, 13, 14.

layout(set = 0, binding = 0, std140) uniform TerrainConstants
{
    vec4 proj[4];           // c[-96..-93] current world->clip projection
    vec4 prev_proj[4];      // previous frame world->clip projection
    vec4 sc_scale;          // c[-38] screen conversion scale
    vec4 sc_offset;         // c[-37] screen conversion offset
    vec4 tex_xform[3];      // c[-84..-82] environment diffuse texture transform constants
    uvec4 meta;             // x = group_corners_word, y = bsp_positions_word, z = bsp_attributes_word, w = max_vidx
} tc;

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

layout(location = 0) out vec4 d0;
layout(location = 1) out vec4 d1;
layout(location = 2) out vec4 t0;
layout(location = 3) out vec4 t1;
layout(location = 4) out vec4 t2;
layout(location = 5) out vec4 t3;
layout(location = 6) out float fog_in;
layout(location = 7) out vec4 world_normal;
layout(location = 8) out vec3 world_position;
layout(location = 9) out vec3 world_binormal;
layout(location = 10) out vec3 world_tangent;
layout(location = 13) out vec3 motion_current;
layout(location = 14) out vec3 motion_previous;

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

vec3 motion_screen_of(vec4 clip, vec2 vscale_xy, vec2 m_shift)
{
    vec2 xy = (clip.xy * tc.sc_scale.xy + ((tc.sc_offset.xy + m_shift) - draw.viewport_offset.xy) * clip.w) / vscale_xy;
    return vec3(xy, clip.w);
}

void main()
{
    uint vidx = min(table.words[tc.meta.x + uint(gl_VertexIndex)], tc.meta.w);
    uint p_at = tc.meta.y + vidx * 3u;
    uint a_at = tc.meta.z + vidx * 6u;

    vec3 wpos = vec3(
        uintBitsToFloat(table.words[p_at + 0u]),
        uintBitsToFloat(table.words[p_at + 1u]),
        uintBitsToFloat(table.words[p_at + 2u]));

    vec2 uv = vec2(
        uintBitsToFloat(table.words[a_at + 0u]),
        uintBitsToFloat(table.words[a_at + 1u]));
    vec3 wnorm = unfold_oct16(table.words[a_at + 2u]);
    vec3 wtan = unfold_oct16(table.words[a_at + 3u]);
    float bflip = (table.words[a_at + 5u] & 1u) != 0u ? -1.0 : 1.0;
    wtan = normalize(wtan - wnorm * dot(wnorm, wtan));
    vec3 wbinorm = cross(wnorm, wtan) * bflip;

    // Static terrain: prev_wpos == wpos (exact camera-only motion vectors)
    vec4 clip = project_point(tc.proj, wpos);
    vec4 prev_clip = project_point(tc.prev_proj, wpos);

    vec3 vscale = safe_vscale(draw.viewport_scale.xyz);
    vec2 m_shift = vec2(0.5 + draw.screen_offset, 0.5);

    vec3 pos_xyz = (clip.xyz * tc.sc_scale.xyz +
        ((tc.sc_offset.xyz + vec3(m_shift, 0.0)) - draw.viewport_offset.xyz) * clip.w) / vscale;

    float z_rev = clip.w - pos_xyz.z;
    if (tc.sc_scale.z == vscale.z && tc.sc_offset.z == draw.viewport_offset.z)
    {
        vec4 row = tc.proj[3] - tc.proj[2];
        z_rev = dot(wpos, row.xyz) + row.w;
    }
    z_rev += draw.depth_bias * clip.w;

    vec4 pos = vec4(pos_xyz.xy, z_rev, clip.w);
    if (!(abs(pos.w) > 0.0))
        pos = vec4(0.0, 0.0, 0.0, -1.0);
    // Vulkan framebuffer y-down (matches xgpu_spirv.c & material_skinned.vert)
    pos.y = -pos.y;
    gl_Position = pos;

    // Exact Halo environment texture transform (rasterizer_xbox_environment.c c[-84..-82])
    float u = dot(uv, tc.tex_xform[1].xy) + tc.tex_xform[1].w;
    float v = dot(uv, tc.tex_xform[2].xy) + tc.tex_xform[2].w;

    d0 = vec4(0.0);
    d1 = vec4(0.0);
    t0 = vec4(u, v, 0.0, 1.0);
    t1 = vec4(u * tc.tex_xform[0].x, v * tc.tex_xform[0].y, 0.0, 1.0);
    t2 = vec4(u * tc.tex_xform[0].z, v * tc.tex_xform[0].w, 0.0, 1.0);
    t3 = vec4(u * tc.tex_xform[1].z, v * tc.tex_xform[2].z, 0.0, 1.0);
    fog_in = 0.0;
    world_normal = vec4(wnorm, 1.0);
    world_position = wpos;
    world_binormal = wbinorm;
    world_tangent = wtan;
    motion_current = motion_screen_of(clip, vscale.xy, m_shift);
    motion_previous = motion_screen_of(prev_clip, vscale.xy, m_shift);
}
