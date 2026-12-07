// LT2_REFLECT_SCALE.GLSL
//
// lt2, lane H (xgpu_vulkan_lt2_reflect_scale.c): each material's reflection scale, so that a traced reflection is on
// average as bright on this level as classic's cube-map reflection was, while it shows the real surroundings.
//
// Classic's reflection pass (rasterizer_xbox_environment.c's _rasterizer_environment_reflection_draw), its
// combiners: stage 0 r1 = C C (C the cube map's texel along the reflected vector), stages 1 and 2 square it again (C^8),
// stage 3 r0 = the tint T (the specular colours lerped by the view: c0 perpendicular, c1 parallel) and brightness,
// stage 4 r0 = lerp(C^8, C, T), the final combiner r0 x brightness x the specular mask. So classic sends
//   (lerp(C^8, C, T) B M)^2.2   (linear; Halo's gamma framebuffer's products are the linear light's)
// where lt2 sends traced x (T B M)^2.2, the material pass's specular albedo (lt/material.glsl: the tint, brightness and
// mask, linear in the reflected light). The radiance that stands for classic's, per unit of that albedo, is then
//   classic(d) = lum(lerp(C^8, C, T)^2.2) / lum(T^2.2)
// and a model's (rasterizer_xbox_models.c: the cube's texel times the tint and strength, linear in it) lum(C^2.2).
// A material's scale is mean(classic) over the directions it reflects / mean(traced) over the same directions: the
// numerator the classic term, the denominator what lt2's trace sees there, lit as the trace lights its hits.
//
// The buffer (LT2_BUFFER_OWN_REFLECT + 1), words:
//   0 to 4095                       each material's scale (float; 1 where none: no cube map, a dynamic mirror)
//   LT2_SCALE_DEFAULT               the level's scale (forward glass, whose shader has no evaluation)
//   LT2_SCALE_CUBE_MEANS + slot     a cube map's mean lum(C^2.2) over the sphere (by its texture slot, below
//                                   LT2_SCALE_CUBE_SLOTS)
//   LT2_SCALE_CUBE_BLURS + slot     a cube map's own blur: the reflection lobe's roughness its art shows
//                                   (lt2_reflect_cube_mean.comp; 0 not measured)
//   LT2_SCALE_RECORDS + 6 r         the measurement's samples: material (LT2_SCALE_NONE none), direction
//                                   (octahedral), weight (the triangle's area share), lum(traced), classic(d), 0
//   LT2_SCALE_CUBE_TILES + slot     a cube map's tile in the cube atlas plus 1 (0 none: not made yet, or past the
//                                   atlas's LT2_SCALE_ATLAS_TILES)
//
// The cube atlas (LT2_SCALE_ATLAS, RGBA16F, lt2_reflect_cube_atlas.comp's): every cube map the materials reflect, each
// an octahedral tile of LT2_SCALE_ATLAS_TILE texels a side, its texels C as stored (Halo's gamma), so that a pixel's
// reflection can read classic's cube along its own reflected direction (the anchor: lt2_reflect_pixel.glsl).

#ifndef LT2_REFLECT_SCALE_GLSL
#define LT2_REFLECT_SCALE_GLSL

#define LT2_SCALE_MATERIALS 4096u
#define LT2_SCALE_DEFAULT 4096u
#define LT2_SCALE_CUBE_MEANS 4097u
#define LT2_SCALE_CUBE_SLOTS 2048u
#define LT2_SCALE_CUBE_BLURS (LT2_SCALE_CUBE_MEANS + LT2_SCALE_CUBE_SLOTS)
#define LT2_SCALE_RECORDS 8192u
#define LT2_SCALE_RECORD_WORDS 6u
#define LT2_SCALE_SAMPLES 262144u
#define LT2_SCALE_PER_TRIANGLE 4u
#define LT2_SCALE_NONE 0xFFFFFFFFu
#define LT2_SCALE_BUFFER (LT2_BUFFER_OWN_REFLECT + 1)
// (the cube map's faces, copied into 2D images: +X, -X, +Y, -Y, +Z, -Z, as Vulkan's and D3D's cube faces)
#define LT2_SCALE_FACES (LT2_IMAGE_OWN_REFLECT + 1)
// (the cube atlas: LT2_SCALE_ATLAS_ACROSS tiles a row, as many rows; its slot the lane's first, free of the faces')
#define LT2_SCALE_ATLAS LT2_IMAGE_OWN_REFLECT
#define LT2_SCALE_ATLAS_TILE 64
#define LT2_SCALE_ATLAS_ACROSS 16u
#define LT2_SCALE_ATLAS_TILES 256u
#define LT2_SCALE_CUBE_TILES (LT2_SCALE_RECORDS + LT2_SCALE_SAMPLES * LT2_SCALE_RECORD_WORDS)

// (xgpu_stream.h's struct xgpu_world_rt_material_eval in the hit table: words 22 and 23 the reflection's
// perpendicular and parallel colours (D3DCOLOR: brightness in alpha, the tint in rgb), slot 6 the cube map's)
#define LT2_EVAL_WORDS(material) (HIT_EVALS + (material) * 32u)
#define LT2_EVAL_CUBE_SLOT 8u
#define LT2_EVAL_CLASS_ENVIRONMENT 1u
#define LT2_EVAL_CLASS_MODEL 2u
#define LT2_EVAL_REFLECTION (1u << 19)

float lt2_scale_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 lt2_scale_color(uint word)
{
    return vec3(float((word >> 16) & 255u), float((word >> 8) & 255u), float(word & 255u)) / 255.0;
}

// a unit direction octahedral (lt2_unfold's inverse)
vec2 lt2_scale_fold(vec3 d)
{
    vec2 p = d.xy / (abs(d.x) + abs(d.y) + abs(d.z));
    if (d.z < 0.0)
        p = (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return p;
}

// a material's scale (1 none)
float lt2_reflect_scale(uint material)
{
    if (material >= LT2_SCALE_MATERIALS)
        return 1.0;
    float s = uintBitsToFloat(lt2_buffers[LT2_SCALE_BUFFER].words[material]);
    return s > 0.0 && !isinf(s) && !isnan(s) ? s : 1.0;
}

float lt2_reflect_scale_default()
{
    float s = uintBitsToFloat(lt2_buffers[LT2_SCALE_BUFFER].words[LT2_SCALE_DEFAULT]);
    return s > 0.0 && !isinf(s) && !isnan(s) ? s : 1.0;
}

// the brightest classic's reflection could be at a pixel of the material, per unit of the compose's albedo (the
// reflection's, (T B M)^2.2): the cube map's texel at most white (C = 1). A model's reflection is linear in it
// (rasterizer_xbox_models.c: C times the tint and strength): at most 1. An environment shader's is
// lerp(C^8, C, T) B M, at most B M, so per unit of the albedo at most 1 / lum(T^2.2) (T the mean tint, as the
// scale's numerator takes it). No material known: 1. The scale lifts a traced reflection toward classic's
// brightness; past this, classic could never have been as bright, so the scale stops there (a sunlit view in a
// first-person weapon's chrome, scaled by its model's 25 or so, went far past white)
float lt2_reflect_scale_ceiling(uint material)
{
    if (material >= LT2_SCALE_MATERIALS)
        return 1.0;
    uint at = LT2_EVAL_WORDS(material), bits = table.words[at + 1u];
    if ((bits & 15u) != LT2_EVAL_CLASS_ENVIRONMENT)
        return 1.0;
    vec3 t = 0.5 * (lt2_scale_color(table.words[at + 22u]) + lt2_scale_color(table.words[at + 23u]));
    return 1.0 / max(lt2_scale_luminance(pow(t, vec3(2.2))), 1.0e-3);
}

// a traced reflection (its radiance per unit of the albedo) times its scale, the scale's lift no higher than the
// ceiling (lt2_reflect_scale_ceiling): the scaled luminance min(scale L, ceiling), never below the traced L itself (a
// reflection the trace finds brighter than the ceiling, the sun's, the sky's, is kept as found, unlifted); the hue
// the traced one's
vec3 lt2_reflect_scaled(vec3 traced, float scale, float ceiling)
{
    float l = lt2_scale_luminance(traced);
    if (!(l > 0.0))
        return traced * scale;
    float lifted = max(l, min(scale * l, ceiling));
    return traced * (lifted / l);
}

// a mesh's triangle's material (the hit table's: lt/material.glsl's hit_surface)
uint lt2_scale_material(uint mesh, uint triangle)
{
    uint record = (mesh & (HIT_MESHES - 1u)) << 2;
    if (table.words[record + 1u] == 0u)
        return LT2_SCALE_NONE;
    uint word = table.words[table.words[record + 2u] + (triangle >> 1)];
    return (word >> ((triangle & 1u) << 4)) & 0xFFFFu;
}

// the cube map's texel along d from its faces' copies (the face by the major axis, its (s, t) as Vulkan's table)
vec3 lt2_scale_cube(vec3 d)
{
    vec3 a = abs(d);
    int face;
    float sc, tc, ma;
    if (a.x >= a.y && a.x >= a.z)
    {
        face = d.x >= 0.0 ? 0 : 1;
        ma = a.x;
        sc = d.x >= 0.0 ? -d.z : d.z;
        tc = -d.y;
    }
    else if (a.y >= a.z)
    {
        face = d.y >= 0.0 ? 2 : 3;
        ma = a.y;
        sc = d.x;
        tc = d.y >= 0.0 ? d.z : -d.z;
    }
    else
    {
        face = d.z >= 0.0 ? 4 : 5;
        ma = a.z;
        sc = d.z >= 0.0 ? d.x : -d.x;
        tc = -d.y;
    }
    vec2 uv = 0.5 * (vec2(sc, tc) / max(ma, 1.0e-6) + 1.0);
    return clamp(textureLod(sampler2D(lt2_float[nonuniformEXT(LT2_SCALE_FACES + face)], lt2_linear), uv, 0.0).rgb,
        0.0, 1.0);
}

// classic's radiance along d per unit of the specular albedo, for an environment material of eval words at
vec3 lt2_scale_classic_environment(vec3 d, uint at)
{
    vec3 c = lt2_scale_cube(d);
    vec3 t = 0.5 * (lt2_scale_color(table.words[at + 22u]) + lt2_scale_color(table.words[at + 23u]));
    vec3 c2 = c * c, c4 = c2 * c2;
    return pow(mix(c4 * c4, c, t), vec3(2.2)) / max(lt2_scale_luminance(pow(t, vec3(2.2))), 1.0e-4);
}

// ---------- classic's cube term at a pixel (the anchor: lt2_reflect_pixel.glsl)

// a material's cube map's tile in the atlas; false none (no cube map, not made yet)
bool lt2_scale_atlas_tile(uint material, out uint tile)
{
    tile = 0u;
    if (material >= LT2_SCALE_MATERIALS)
        return false;
    uint slot = table.words[LT2_EVAL_WORDS(material) + LT2_EVAL_CUBE_SLOT];
    if (slot == 0u || slot >= LT2_SCALE_CUBE_SLOTS)
        return false;
    uint word = lt2_buffers[LT2_SCALE_BUFFER].words[LT2_SCALE_CUBE_TILES + slot];
    if (word == 0u || word > LT2_SCALE_ATLAS_TILES)
        return false;
    tile = word - 1u;
    return true;
}

// the atlas's texel of a tile along d (unit): the cube's C, bilinear within the tile (its border half a texel in, so
// that no neighbour's texels bleed in)
vec3 lt2_scale_atlas(uint tile, vec3 d)
{
    vec2 size = vec2(textureSize(lt2_float[LT2_SCALE_ATLAS], 0));
    vec2 corner = vec2(float(tile % LT2_SCALE_ATLAS_ACROSS), float(tile / LT2_SCALE_ATLAS_ACROSS)) *
        float(LT2_SCALE_ATLAS_TILE);
    vec2 inside = clamp((lt2_scale_fold(d) * 0.5 + 0.5) * float(LT2_SCALE_ATLAS_TILE), vec2(0.5),
        vec2(float(LT2_SCALE_ATLAS_TILE) - 0.5));
    return clamp(textureLod(sampler2D(lt2_float[LT2_SCALE_ATLAS], lt2_linear), (corner + inside) / size, 0.0).rgb,
        0.0, 1.0);
}

// classic's reflection along d (unit) at a pixel of the material, per unit of the compose's specular albedo there,
// per channel (the header's rule at the pixel itself: its own direction, its own tint): an environment shader's
// (lerp(C^8, C, T) / T)^2.2, T the reflection's tint lerped by the view as the material pass lerps it (f the shaded
// normal's cosine to the camera's axis, squared: lt/material.glsl), its brightness and mask cancelling; a model's
// C^2.2 (its reflection linear in the cube's texel, the tint and strength the albedo's). False where the material has
// no cube map in the atlas
bool lt2_scale_classic_at(uint material, vec3 d, vec3 normal, vec3 view, out vec3 classic)
{
    classic = vec3(0.0);
    uint tile;
    if (!lt2_scale_atlas_tile(material, tile))
        return false;
    uint at = LT2_EVAL_WORDS(material), bits = table.words[at + 1u];
    vec3 c = lt2_scale_atlas(tile, d);
    if ((bits & 15u) == LT2_EVAL_CLASS_MODEL)
    {
        classic = pow(c, vec3(2.2));
        return true;
    }
    if ((bits & 15u) != LT2_EVAL_CLASS_ENVIRONMENT || (bits & LT2_EVAL_REFLECTION) == 0u)
        return false;
    float f = clamp(dot(normal, -view), 0.0, 1.0);
    f = f * f;
    vec3 t = clamp(mix(lt2_scale_color(table.words[at + 23u]), lt2_scale_color(table.words[at + 22u]), f), 0.0, 1.0);
    vec3 c2 = c * c, c4 = c2 * c2;
    // (a channel the tint leaves at 0 sends nothing in either: 0 there)
    classic = mix(vec3(0.0), pow(mix(c4 * c4, c, t) / max(t, vec3(1.0 / 255.0)), vec3(2.2)),
        greaterThanEqual(t, vec3(1.0 / 255.0)));
    return true;
}

#endif
