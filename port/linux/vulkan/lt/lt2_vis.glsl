// LT2_VIS.GLSL
//
// lt2, lane B (xgpu_vulkan_lt2.h, docs/lt2.md): the visibility image's helpers. Included after lt2_common.glsl.
//
// For every lane, read-only:
//   lt2_vis_world(v, p, n)  a Lt2Vis's point in the world and its interpolated vertex normal (unit, the world's), from
//                           the triangle's corners and the instance's transform in the frame's scene copy: the point
//                           the eye sees at the pixel, on the traced triangle (not the pre-pass's depth), a skinned
//                           object's as posed (lt/hit_skinned.glsl). False where v has no triangle or its mesh has no
//                           record.
//   lt2_vis_corners(v, ...) the triangle's three corners' places in the hit table's mesh data (a lane that reads
//                           more of a corner: its uv, its tangent), and a skinned object's posed vertices' (the
//                           corners' positions and directions read with lt2_vis_position and hit_skinned_axes)
// Both need the frame's scene copy (Lt2Uniforms' scene_at.y): the instance's transform is read from it.
//
// For lt2_vis.comp: the alpha test of a candidate (lt/e1.frag's alpha_passes, copied: e1.frag's bindings are not
// lt2's).

#ifndef LT2_VIS_GLSL
#define LT2_VIS_GLSL

#include "scene_records.glsl"
#include "hit_skinned.glsl"

// the instances' masks (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_*): the structure; the objects as the eye sees them
// (an object, one that casts no shadow, one classed still, 0x40: not the structure, the first-person models, the
// viewer's own body in first person, which the raster does not draw, the glows, which no ray meets, nor the effects'
// boxes, 0x80, lane I's: procedural, no triangle of the raster's); the first-person weapon and hands, in a view of
// their own
#define LT2_VIS_MASK_STRUCTURE 0x01u
#define LT2_VIS_MASK_OBJECTS 0x52u
#define LT2_VIS_MASK_FIRST_PERSON 0x04u

// ---------- the alpha test (lt/e1.frag's alpha_passes, candidate_material, candidate_texel, cone_footprint)
#define LT2_VIS_MATERIAL_TRANSPARENT 4u

void lt2_vis_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    float s = d.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + d.z), c = d.x * d.y * a;
    vec3 across[2] = vec3[2](vec3(1.0 + s * d.x * d.x * a, s * c, -s * d.x), vec3(c, s + d.y * d.y * a, -d.y));
    vec2 duv[2];
    for (int k = 0; k < 2; k++)
    {
        vec3 v = across[k] * wide;
        v -= d * (dot(v, plane) / facing);
        float wy = dot(cross(v, e2), plane) / area, wz = dot(cross(e1, v), plane) / area;
        duv[k] = wy * (uv[1] - uv[0]) + wz * (uv[2] - uv[0]);
    }
    dx = duv[0];
    dy = duv[1];
}

// a candidate taken: an opaque one (its geometry 0); an alpha-tested one where its alpha map passes at the cone's
// footprint (cone: its width where the ray left, its apex angle), as the raster's alpha test; never a transparent one
// (the pre-pass draws no glass or water: the eye's pixel is what is behind it)
bool lt2_vis_alpha_passes(rayQueryEXT q, vec3 d, vec2 cone)
{
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    uint at = HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
    if ((table.words[at + 2u] & LT2_VIS_MATERIAL_TRANSPARENT) != 0u)
        return false;
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
    vec2 uv[3];
    vec3 position[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)], first = attributes + index * 6u, where = positions + index * 3u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        position[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
            uintBitsToFloat(table.words[where + 2u]), 1.0);
    }
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    vec2 dx, dy;
    lt2_vis_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
        position[2] - position[0], uv, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale).a >
        uintBitsToFloat(table.words[at + 3u]);
}

// ---------- reading a Lt2Vis back (every lane)

// the instance's record in the frame's scene copy (lt/scene_records.glsl's SCENE_INSTANCE)
uint lt2_vis_instance_at(uint instance)
{
    return pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
}

// the triangle's corners' indices into its mesh's attributes (6 words a corner: uv, the packed normal, ...) and
// positions (3 floats a corner, the mesh's space), the attributes' and positions' first words, and a skinned object's
// posed vertices' (lt/hit_skinned.glsl's hit_skinned_at: 0 none, the positions and directions the hit table's). False
// where v has no triangle or its mesh's record is empty
bool lt2_vis_corners(Lt2Vis v, out uvec3 index, out uint attributes, out uint positions, out uint skinned)
{
    index = uvec3(0u);
    attributes = positions = skinned = 0u;
    if (v.kind == LT2_VIS_KIND_NONE || v.mesh == 0u || v.mesh >= HIT_MESHES)
        return false;
    uint record = v.mesh << 2;
    attributes = table.words[record + 1u];
    if (attributes == 0u || table.words[record] == 0u)
        return false;
    positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    uint corners = table.words[record] + v.triangle * 3u;
    index = uvec3(table.words[corners], table.words[corners + 1u], table.words[corners + 2u]);
    skinned = hit_skinned_at(v.instance);
    return true;
}

// a corner's place in the instance's space, a skinned object's posed (index, positions and skinned:
// lt2_vis_corners')
vec3 lt2_vis_position(uint skinned, uint positions, uint index)
{
    return hit_skinned_position(skinned, positions, index);
}

// the instance's object-to-world transform this frame (the scene copy's, row-major 3x4)
mat4x3 lt2_vis_to_world(uint instance)
{
    uint at = lt2_vis_instance_at(instance) + SCENE_INSTANCE_TRANSFORM;
    vec4 r0 = uintBitsToFloat(uvec4(table.words[at], table.words[at + 1u], table.words[at + 2u], table.words[at + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[at + 4u], table.words[at + 5u], table.words[at + 6u],
        table.words[at + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[at + 8u], table.words[at + 9u], table.words[at + 10u],
        table.words[at + 11u]));
    return mat4x3(vec3(r0.x, r1.x, r2.x), vec3(r0.y, r1.y, r2.y), vec3(r0.z, r1.z, r2.z), vec3(r0.w, r1.w, r2.w));
}

// the visible point p on the triangle (the world's) and the interpolated vertex normal n (unit, the world's; the
// side the eye sees not forced: a caller that wants it flips it toward the eye)
bool lt2_vis_world(Lt2Vis v, out vec3 p, out vec3 n)
{
    p = n = vec3(0.0);
    uvec3 index;
    uint attributes, positions, skinned;
    if (!lt2_vis_corners(v, index, attributes, positions, skinned))
        return false;
    mat4x3 to_world = lt2_vis_to_world(v.instance);
    vec3 local = vec3(0.0), normal = vec3(0.0);
    for (int corner = 0; corner < 3; corner++)
    {
        local += v.bary[corner] * lt2_vis_position(skinned, positions, index[corner]);
        normal += v.bary[corner] * normalize(hit_skinned_normal(skinned, attributes, index[corner]));
    }
    p = to_world * vec4(local, 1.0);
    n = normalize(mat3(to_world) * normal);
    return true;
}

#endif
