// HIT_SKINNED.GLSL
//
// A skinned object's triangles as they are traced and drawn (xgpu_vulkan_rt.c's skinning: xgpu_spirv.c's
// xgpu_spirv_rt_skin). Its mesh's own positions, normals and tangents in the hit table are its rest pose's; each object
// of it is posed each frame into the skinning's output (the hit set's binding 2), each vertex
// XGPU_SPIRV_RT_SKIN_OUT_WORDS words: its position (three floats, the instance's space, which its structure is refit
// from) and its normal and tangent, turned as the position is (halves, two a word: nx ny, nz tx, ty tz; not unit: the
// nodes' blend). An instance's scene record names its output (SCENE_INSTANCE_SKINNED). A reader of a hit's corners
// asks hit_skinned_at once for its instance, then each corner's position and directions from the output where it names
// one, else from the hit table as before: a skinned hit read from its rest pose put the surface where the object stood
// at rest, its normals turned with it (b30's marines: the points 0.1 world units off, the normals 70 degrees, HALO_LT2_
// VIEW=pose). Included after lt2_common.glsl.

#ifndef HIT_SKINNED_GLSL
#define HIT_SKINNED_GLSL

#include "scene_records.glsl"

// (xgpu_spirv.h's XGPU_SPIRV_RT_SKIN_OUT_WORDS)
#define HIT_SKINNED_WORDS 6u
// an instance not known (a hit made of a job, not a ray's: lt2_lights_glow.comp's): read as its mesh's own
#define HIT_INSTANCE_UNKNOWN 0xffffffffu

layout(set = 1, binding = 2, std430) readonly buffer HitSkinned
{
    uint words[];
} hit_skinned;

// the posed vertices' first word in the skinning's output, plus 1, of a built instance in the frame's scene copy (its
// id, rayQueryGetIntersectionInstanceIdEXT's); 0 where it has none (a rigid instance, or not known)
uint hit_skinned_at(uint instance)
{
    if (instance >= SCENE_INSTANCES_MOST)
        return 0u;
    return table.words[pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        instance * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_SKINNED];
}

// a vertex's position in its instance's space: posed (skinned, hit_skinned_at's), else the hit table's at positions
// (a mesh's positions' first word: after its triangles' materials)
vec3 hit_skinned_position(uint skinned, uint positions, uint index)
{
    if (skinned != 0u)
    {
        uint at = skinned - 1u + index * HIT_SKINNED_WORDS;
        return uintBitsToFloat(uvec3(hit_skinned.words[at], hit_skinned.words[at + 1u], hit_skinned.words[at + 2u]));
    }
    uint where = positions + index * 3u;
    return uintBitsToFloat(uvec3(table.words[where], table.words[where + 1u], table.words[where + 2u]));
}

// a vertex's normal and tangent in its instance's space, not unit: posed (skinned), else the hit table's attributes'
// (attributes: the mesh's attributes' first word, six a vertex; the packed directions folded, unfold: lt2_unfold)
void hit_skinned_axes(uint skinned, uint attributes, uint index, out vec3 normal, out vec3 tangent)
{
    if (skinned != 0u)
    {
        uint at = skinned - 1u + index * HIT_SKINNED_WORDS + 3u;
        vec2 a = unpackHalf2x16(hit_skinned.words[at]), b = unpackHalf2x16(hit_skinned.words[at + 1u]);
        vec2 c = unpackHalf2x16(hit_skinned.words[at + 2u]);
        normal = vec3(a, b.x);
        tangent = vec3(b.y, c);
        return;
    }
    uint first = attributes + index * 6u;
    normal = lt2_unfold(unpackSnorm2x16(table.words[first + 2u]));
    tangent = lt2_unfold(unpackSnorm2x16(table.words[first + 3u]));
}

vec3 hit_skinned_normal(uint skinned, uint attributes, uint index)
{
    if (skinned != 0u)
    {
        uint at = skinned - 1u + index * HIT_SKINNED_WORDS + 3u;
        vec2 a = unpackHalf2x16(hit_skinned.words[at]), b = unpackHalf2x16(hit_skinned.words[at + 1u]);
        return vec3(a, b.x);
    }
    uint first = attributes + index * 6u;
    return lt2_unfold(unpackSnorm2x16(table.words[first + 2u]));
}

#endif
