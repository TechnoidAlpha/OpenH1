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

// eight words a material: 0 a bit for each value set, 1 to 7 the values (floats)
#define LT2_MATERIALS_BUFFER (LT2_BUFFER_OWN_EFFECTS + 2)
#define LT2_MATERIALS_MOST 4096u
#define LT2_MATERIALS_WORDS 8u
#define LT2_MATERIAL_ROUGHNESS 0u
#define LT2_MATERIAL_REFLECTION_SCALE 1u
#define LT2_MATERIAL_HIGHLIGHT_SCALE 2u
#define LT2_MATERIAL_EMISSION_SCALE 3u
#define LT2_MATERIAL_REFLECTANCE 4u
#define LT2_MATERIAL_BODY 5u
#define LT2_MATERIAL_BUMP_SCALE 6u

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

float lt2_material_body(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_BODY, 0.0);
}

float lt2_material_bump_scale(uint material)
{
    return lt2_material_value(material, LT2_MATERIAL_BUMP_SCALE, 1.0);
}

#endif
