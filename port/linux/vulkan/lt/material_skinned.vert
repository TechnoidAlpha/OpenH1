#version 460

// Wave Next-B: Mode 0 hardware raster single-skinning vertex shader.
// Reads already-skinned local_pos and local_normal directly from hit_skinned (set 4, binding 2)
// and hit_skinned_prev (set 4, binding 3), reading ONLY v4 texcoord from the bound D3D8 VB and
// uploading only 320 bytes of constants (20 vec4s) instead of 6,144 bytes (384 vec4s).
// Output interface matches material_draw_model[_opaque]_pt.frag (locations 0..8, 13, 14).

layout(set = 0, binding = 0, std140) uniform SkinnedConstants
{
    vec4 proj[4];           // c[-96..-93] current world->clip projection
    vec4 prev_proj[4];      // previous frame world->clip projection
    vec4 sc_scale;          // c[-38] screen conversion scale
    vec4 sc_offset;         // c[-37] screen conversion offset
    vec4 uv_u;              // c[-83] u = dot(v4, uv_u.xy) + uv_u.w
    vec4 uv_v;              // c[-82] v = dot(v4, uv_v.xy) + uv_v.w (note: uv_v.z is translucency)
    vec4 uv_detail_flip;    // c[-84] xy = detail_map_scale, w = two-sided normal flip (+1 / -1)
    vec4 curr_root[3];      // current instance root_transform (row-major 3x4)
    vec4 prev_root[3];      // previous instance root_transform (row-major 3x4)
    uvec4 skin_meta;        // x = skin_base_word + minimum * 6, y = max_vidx, z = prev_valid, w = 0
} sc;

layout(set = 0, binding = 1, std140) uniform Draw
{
    layout(offset = 0) vec4 viewport_scale;
    layout(offset = 16) vec4 viewport_offset;
    layout(offset = 36) float screen_offset;
    layout(offset = 1156) float depth_bias;
} draw;

layout(set = 4, binding = 2, std430) readonly buffer HitSkinned
{
    uint words[];
} hit_skinned;

layout(set = 4, binding = 3, std430) readonly buffer HitSkinnedPrev
{
    uint words[];
} hit_skinned_prev;

layout(location = 4) in vec2 v4;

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
layout(location = 13) out vec3 motion_current;
layout(location = 14) out vec3 motion_previous;

vec3 transform_point(vec4 m[3], vec3 p)
{
    return vec3(
        dot(m[0].xyz, p) + m[0].w,
        dot(m[1].xyz, p) + m[1].w,
        dot(m[2].xyz, p) + m[2].w);
}

vec3 transform_normal(vec4 m[3], vec3 n)
{
    return vec3(
        dot(m[0].xyz, n),
        dot(m[1].xyz, n),
        dot(m[2].xyz, n));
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
    vec2 xy = (clip.xy * sc.sc_scale.xy + ((sc.sc_offset.xy + m_shift) - draw.viewport_offset.xy) * clip.w) / vscale_xy;
    return vec3(xy, clip.w);
}

void main()
{
    uint vidx = min(uint(gl_VertexIndex), sc.skin_meta.y);
    uint at = sc.skin_meta.x + vidx * 6u;

    vec3 local_pos = vec3(
        uintBitsToFloat(hit_skinned.words[at + 0u]),
        uintBitsToFloat(hit_skinned.words[at + 1u]),
        uintBitsToFloat(hit_skinned.words[at + 2u]));
    vec2 nxy = unpackHalf2x16(hit_skinned.words[at + 3u]);
    float nz = unpackHalf2x16(hit_skinned.words[at + 4u]).x;
    vec3 local_norm = vec3(nxy, nz);

    vec3 wpos = transform_point(sc.curr_root, local_pos);
    vec3 wnorm = transform_normal(sc.curr_root, local_norm) * sc.uv_detail_flip.w;

    vec3 prev_local_pos = (sc.skin_meta.z != 0u) ? vec3(
        uintBitsToFloat(hit_skinned_prev.words[at + 0u]),
        uintBitsToFloat(hit_skinned_prev.words[at + 1u]),
        uintBitsToFloat(hit_skinned_prev.words[at + 2u])) : local_pos;
    vec3 prev_wpos = transform_point(sc.prev_root, prev_local_pos);

    vec4 clip = project_point(sc.proj, wpos);
    vec4 prev_clip = project_point(sc.prev_proj, prev_wpos);

    vec3 vscale = safe_vscale(draw.viewport_scale.xyz);
    vec2 m_shift = vec2(0.5 + draw.screen_offset, 0.5);

    vec3 pos_xyz = (clip.xyz * sc.sc_scale.xyz +
        ((sc.sc_offset.xyz + vec3(m_shift, 0.0)) - draw.viewport_offset.xyz) * clip.w) / vscale;

    float z_rev = clip.w - pos_xyz.z;
    if (sc.sc_scale.z == vscale.z && sc.sc_offset.z == draw.viewport_offset.z)
    {
        vec4 row = sc.proj[3] - sc.proj[2];
        z_rev = dot(wpos, row.xyz) + row.w;
    }
    z_rev += draw.depth_bias * clip.w;

    vec4 pos = vec4(pos_xyz.xy, z_rev, clip.w);
    if (!(abs(pos.w) > 0.0))
        pos = vec4(0.0, 0.0, 0.0, -1.0);
    // Vulkan's rows from the top of the framebuffer, y down (xgpu_spirv.c)
    pos.y = -pos.y;
    gl_Position = pos;

    float u = dot(v4, sc.uv_u.xy) + sc.uv_u.w;
    float v = dot(v4, sc.uv_v.xy) + sc.uv_v.w;

    d0 = vec4(0.0);
    d1 = vec4(0.0);
    t0 = vec4(u, v, 0.0, 1.0);
    t1 = vec4(u * sc.uv_detail_flip.x, v * sc.uv_detail_flip.y, 0.0, 1.0);
    t2 = vec4(u, v, 0.0, 1.0);
    t3 = vec4(0.0);
    fog_in = 0.0;
    world_normal = vec4(wnorm, length(wnorm));
    world_position = wpos;
    motion_current = motion_screen_of(clip, vscale.xy, m_shift);
    motion_previous = motion_screen_of(prev_clip, vscale.xy, m_shift);
}
