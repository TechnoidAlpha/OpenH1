// LT2_PT_CAMO_REFINED.VERT
//
// Canonical refined-mesh Active Camouflage vertex shader: pulls posed object-space
// positions and normals directly from the RT HitTable (set 0 binding 0) and
// GPU-skinned vertex buffer HitSkinned (set 0 binding 2), so active-camouflaged
// Spartans/characters use the exact same refined skinned mesh as opaque VisBuf
// (zero fallback to Halo's unrefined D3D8 vertex buffer).
#version 460

#define CAMO_SKINNED_WORDS 6u

layout(push_constant) uniform CamoRefinedPush
{
    mat4 model_to_clip;
    vec4 view_right_refract;  // xyz = camera right in object space, w = refract UV scale
    vec4 view_up_intensity;   // xyz = camera up in object space, w = camo intensity (0..1]
    vec4 cam_obj_falloff;     // xyz = camera eye in object space, w = distance falloff rate
    uvec4 meta_tint;          // x = corners_at, y = skinned_at, z = packUnorm4x8(tint,1), w = flags
} pc;

layout(set = 0, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;

layout(set = 0, binding = 2, std430) readonly buffer HitSkinned
{
    uint words[];
} hit_skinned;

layout(location = 0) out vec3 v_pos_obj;
layout(location = 1) out vec3 v_nrm_obj;
layout(location = 2) out vec2 v_vp_uv;

void main()
{
    uint vidx = table.words[pc.meta_tint.x + uint(gl_VertexIndex)];
    uint sk = pc.meta_tint.y + vidx * CAMO_SKINNED_WORDS;

    vec3 p_obj = uintBitsToFloat(uvec3(
        hit_skinned.words[sk + 0u],
        hit_skinned.words[sk + 1u],
        hit_skinned.words[sk + 2u]));
    vec2 n01 = unpackHalf2x16(hit_skinned.words[sk + 3u]);
    vec2 n2t0 = unpackHalf2x16(hit_skinned.words[sk + 4u]);
    vec3 n_obj = vec3(n01.x, n01.y, n2t0.x);
    float n2 = dot(n_obj, n_obj);
    n_obj = (n2 > 1.0e-12) ? (n_obj * inversesqrt(n2)) : vec3(0.0, 0.0, 1.0);

    vec4 clip = pc.model_to_clip * vec4(p_obj, 1.0);
    gl_Position = clip;
    v_pos_obj = p_obj;
    v_nrm_obj = n_obj;
    float inv_w = (abs(clip.w) > 1.0e-6) ? (1.0 / clip.w) : 1.0;
    v_vp_uv = clip.xy * (0.5 * inv_w) + 0.5;
}
