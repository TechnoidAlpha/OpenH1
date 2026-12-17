// LT2_MATERIAL.GLSL
//
// lt2's material table (xgpu_vulkan_lt2_materials.c, port/assets/rt/materials.toml): a material's curated value where
// the table sets one for its shader, else the lane's own derived value, in one call:
//   roughness = lt2_material_roughness(material, derived);
// material: the evaluated material's index (struct xgpu_world_rt_material_eval's, as the hit table's records and the
// material pass name it). The values:
//   roughness          0 to 1, GGX roughness, perceptual (as the guides' roughness byte / 255)
//   reflection scale   the reflection's strength (in the place of lane H's measured scale)
//   highlight scale    the lights' and suns' highlights times it (derived: 1)
//   emission scale     the material's emission times it (derived: 1)
//   reflectance        the surface's reflectance head-on (F0): lane H's reflection then the traced light by Schlick's
//                      Fresnel from it, in the place of classic's albedo and the anchor (derived: none, -1)
//   body               with a reflectance: the share of classic's own look kept under the reflection, by 1 - F
//                      (water's colour; derived: 0)
//   bump scale         the shaded normal's turn from the geometric one, for the reflection (derived: 1)
// Lane I owns it; the others include it read-only, after lt2_common.glsl. Read only in lt2's frames' dispatches (the
// buffer is lane I's, put in its slot by lane I's begin entry; an empty slot reads as none set: every value derived).

#ifndef LT2_MATERIAL_GLSL
#define LT2_MATERIAL_GLSL

// 16 words (64 bytes, 1 cache line) a material:
//   words 0..7   curated table (0: bitmask + spec tint bits 9..30, 1..7: curated floats)
//   words 8..15  pre-baked unified PBR block (PT_MAT_WORD_*, PT_MAT_FLAG_*)
#define LT2_MATERIALS_BUFFER (LT2_BUFFER_OWN_EFFECTS + 2)
#define LT2_MATERIALS_MOST 4096u
#define LT2_MATERIALS_WORDS 16u
#define LT2_MATERIAL_ROUGHNESS 0u
#define LT2_MATERIAL_REFLECTION_SCALE 1u
#define LT2_MATERIAL_HIGHLIGHT_SCALE 2u
#define LT2_MATERIAL_EMISSION_SCALE 3u
#define LT2_MATERIAL_REFLECTANCE 4u
#define LT2_MATERIAL_BODY 5u
#define LT2_MATERIAL_BUMP_SCALE 6u
#define LT2_MATERIAL_SPECULAR_TINT_BIT (1u << 9u)
// Clear materials range from water (0.02) through diamond (0.17); higher table F0 denotes a conductor.
#define LT2_REFLECT_CONDUCTOR 0.2

// Pre-baked unified PBR block (words 8..15 of each 64-byte material entry)
#define PT_MAT_WORD_FLAGS           8u
#define PT_MAT_WORD_CUBE_R          9u
#define PT_MAT_WORD_CUBE_TINT       10u
#define PT_MAT_WORD_ENV_BASE_A2_Q   11u
#define PT_MAT_WORD_CURATED_ROUGH   12u
#define PT_MAT_WORD_CURATED_REFL    13u
#define PT_MAT_WORD_EMISSION_SCALE  14u
#define PT_MAT_WORD_SPEC_TINT       15u

#define PT_MAT_FLAG_VALID               (1u << 0u)
#define PT_MAT_FLAG_IS_MODEL            (1u << 1u)
#define PT_MAT_FLAG_IS_ENV              (1u << 2u)
#define PT_MAT_FLAG_HAS_REFL            (1u << 3u)
#define PT_MAT_FLAG_ENV_TOKSVIG         (1u << 4u)
#define PT_MAT_FLAG_HAS_CURATED_ROUGH   (1u << 5u)
#define PT_MAT_FLAG_HAS_CURATED_REFL    (1u << 6u)
#define PT_MAT_FLAG_HAS_CUBE_TINT       (1u << 7u)
#define PT_MAT_FLAG_HAS_SPEC_TINT       (1u << 8u)
#define PT_MAT_FLAG_IS_CONDUCTOR        (1u << 9u)
// Bits 10..15 reserved for future PT_MAT_FLAG_* flags; bits 16..27 hold widened scenery IDs
// matching xgpu_vulkan_scenery.h (family: 8 bits 0..255, profile: 4 bits 0..15).
#define PT_MAT_SCENERY_FAMILY_SHIFT       16u
#define PT_MAT_SCENERY_FAMILY_MASK        255u
#define PT_MAT_SCENERY_PROFILE_SHIFT      24u
#define PT_MAT_SCENERY_PROFILE_MASK       15u
#define PT_MAT_SCENERY_FAMILY_NONE        0u
#define PT_MAT_SCENERY_FAMILY_ROCK        1u
#define PT_MAT_SCENERY_FAMILY_FP_SHOTGUN  2u
#define PT_MAT_SCENERY_FAMILY_FP_PISTOL   3u
#define PT_MAT_SCENERY_FAMILY_FP_GLOVE    4u
#define PT_MAT_SCENERY_FAMILY_TERRAIN     5u
#define PT_MAT_SCENERY_FAMILY_FRAG_GRENADE 6u
#define PT_MAT_SCENERY_FAMILY_CLIFF       7u
#define PT_MAT_SCENERY_FAMILY_FLORA_BARK  8u
#define PT_MAT_SCENERY_FAMILY_FLORA_LEAF  9u
#define PT_MAT_SCENERY_FAMILY_FP_LAUNCHER 10u
#define PT_MAT_SCENERY_FAMILY_WARTHOG     11u
#define PT_MAT_SCENERY_FAMILY_PELICAN     12u
#define PT_MAT_SCENERY_FAMILY_SCORPION    13u
#define PT_MAT_SCENERY_FAMILY_JACKAL      14u
#define PT_MAT_SCENERY_FAMILY_COV_SCENERY 15u
#define PT_MAT_SCENERY_FAMILY_GHOST       16u
#define PT_MAT_SCENERY_FAMILY_PICKUPS     17u
#define PT_MAT_SCENERY_FAMILY_BANSHEE     18u
#define PT_MAT_SCENERY_FAMILY_WRAITH      19u
#define PT_MAT_SCENERY_FAMILY_SHADE       20u
#define PT_MAT_SCENERY_FAMILY_SPIRIT      21u
#define PT_MAT_SCENERY_FAMILY_BUMBLEBEE   22u
#define PT_MAT_SCENERY_FAMILY_HUMAN       23u

bool lt2_material_specular_tint(uint material, out vec3 tint)
{
    tint = vec3(1.0);
    if (material >= LT2_MATERIALS_MOST)
        return false;
    uint set = lt2_buffers[LT2_MATERIALS_BUFFER].words[material * LT2_MATERIALS_WORDS];
    if ((set & LT2_MATERIAL_SPECULAR_TINT_BIT) == 0u)
        return false;
    tint = vec3(float((set >> 10u) & 127u), float((set >> 17u) & 127u), float((set >> 24u) & 127u)) * (1.0 / 127.0);
    return true;
}

// The authored material key, or the triangle's evaluated shader in an older
// frame. The path tracer and its reconstruction guides must agree on this.
uint lt2_surface_material(uint guide, Lt2Vis vis)
{
    uint key = guide & 0x3fffu;
    if ((guide & 0x8000u) != 0u && key != 0u)
        return key - 1u;
    if (vis.kind != LT2_VIS_KIND_NONE)
    {
        uint record = vis.mesh << 2;
        if (table.words[record + 1u] != 0u)
            return (table.words[table.words[record + 2u] + (vis.triangle >> 1)] >> ((vis.triangle & 1u) * 16u)) & 65535u;
    }
    return 0xffffffffu;
}

// Default dielectric endpoint where a material supplied no grazing response.
vec3 lt2_pt_default_grazing(vec3 f0)
{
    return any(greaterThan(f0, vec3(0.0))) ? vec3(1.0) : vec3(0.0);
}

// the material's value of field (LT2_MATERIAL_*) where the table sets it, else derived
float lt2_material_value(uint material, uint field, float derived)
{
    if (material >= LT2_MATERIALS_MOST)
        return derived;
    uint at = material * LT2_MATERIALS_WORDS;
    uint set = lt2_buffers[LT2_MATERIALS_BUFFER].words[at];
    return (set & (1u << field)) != 0u ? uintBitsToFloat(lt2_buffers[LT2_MATERIALS_BUFFER].words[at + 1u + field]) :
        derived;
}

float lt2_material_roughness(uint material, float derived)
{
    return lt2_material_value(material, LT2_MATERIAL_ROUGHNESS, derived);
}

float lt2_material_reflection_scale(uint material, float derived)
{
    return lt2_material_value(material, LT2_MATERIAL_REFLECTION_SCALE, derived);
}

float lt2_material_highlight_scale(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_HIGHLIGHT_SCALE, 1.0);
}

float lt2_material_emission_scale(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_EMISSION_SCALE, 1.0);
}

// the material's reflectance head-on (F0) where the table sets it, else -1 (none: classic's albedo and the anchor)
float lt2_material_reflectance(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_REFLECTANCE, -1.0);
}

// On curated metals F0 describes the exposed metal. The environment shader's
// texture and bump masks cover both the normal and grazing endpoints.
void lt2_pt_reflectance(float reflectance, vec3 specular, vec3 grazing, vec3 environment_mask,
    float model_mask, out vec3 f0, out vec3 f90)
{
    f0 = clamp(specular, 0.0, 1.0);
    f90 = grazing;
    if (reflectance >= 0.0)
    {
        f0 = vec3(clamp(reflectance, 0.0, 1.0));
        f90 = lt2_pt_default_grazing(f0);
        if (reflectance >= LT2_REFLECT_CONDUCTOR && environment_mask.r >= 0.0)
        {
            f0 *= environment_mask;
            f90 = environment_mask;
        }
        else if (reflectance >= LT2_REFLECT_CONDUCTOR && model_mask >= 0.0)
        {
            // Multipurpose reflection mask interpolates between painted dielectric and exposed
            // conductor while preserving Halo's authored metallic chroma (e.g. gold visors,
            // Covenant hulls) and never clamping brighter authored specular down to a flat grey.
            float m = clamp(model_mask, 0.0, 1.0);
            vec3 authored = clamp(specular, 0.0, 1.0);
            vec3 authored_g = clamp(grazing, 0.0, 1.0);
            vec3 hue_src = max(authored, authored_g);
            float hue_mx = max(hue_src.r, max(hue_src.g, hue_src.b));
            vec3 tint = hue_mx > 1.0e-4 ? (hue_src / hue_mx) : vec3(1.0);
            vec3 metal_f0 = max(vec3(clamp(reflectance, 0.0, 1.0)) * tint, authored);
            f0 = mix(vec3(0.04), metal_f0, m);
            f90 = max(lt2_pt_default_grazing(f0), authored_g);
        }
    }
}

void lt2_pt_guide_reflectance(uint material, uvec4 guide, vec4 specular_tex, out vec3 f0, out vec3 f90)
{
    vec3 specular = specular_tex.rgb;
    vec3 grazing = lt2_pt_default_grazing(specular), mask = vec3(-1.0);
    bool is_model_guide = false;
    if ((guide.z & 0x8000u) != 0u)
    {
        vec3 gamma = vec3(uvec3(guide.y, guide.y >> 10u, guide.y >> 20u) & 1023u) / 1023.0;
        if ((guide.y & (1u << 30u)) != 0u)
        {
            mask = gamma * gamma;
            grazing = (guide.y & (1u << 31u)) != 0u ? mask : vec3(0.0);
        }
        else
        {
            is_model_guide = true;
            grazing = gamma * gamma;
        }
    }
    float reflectance = lt2_material_reflectance(material);
    lt2_pt_reflectance(reflectance, specular, grazing, mask, is_model_guide ? specular_tex.a : -1.0, f0, f90);
}

float lt2_material_body(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_BODY, 0.0);
}

float lt2_material_bump_scale(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_BUMP_SCALE, 1.0);
}

uint lt2_material_scenery_family(uint material, out int profile)
{
    profile = 0;
    if (material >= LT2_MATERIALS_MOST)
        return 0u;
    uint flags = lt2_buffers[LT2_MATERIALS_BUFFER].words[material * LT2_MATERIALS_WORDS + PT_MAT_WORD_FLAGS];
    profile = int((flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
    return (flags >> PT_MAT_SCENERY_FAMILY_SHIFT) & PT_MAT_SCENERY_FAMILY_MASK;
}

#endif
