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

// Canonical 128-byte (32-word, 2x 64B cache line) PbrMaterial SSBO (xgpu_pbr_material_abi.h)
// bound at LT2_BUFFER_PBR_MATERIALS (slot 27).
#define LT2_MATERIALS_MOST 4096u
#define LT2_PBR_WORDS 32u
#define LT2_PBR_WORD(mat, w) (lt2_buffers[LT2_BUFFER_PBR_MATERIALS].words[((mat) << 5u) + (w)])

// Mirror of xgpu_pbr_material_abi.h header/flag bits (prefixed LT2_PBR_* to avoid
// macro collisions when pt_eval_pbr.glsl is also included).
#define LT2_PBR_DOMAIN_SENV          1u
#define LT2_PBR_DOMAIN_SOSO          2u
#define LT2_PBR_DOMAIN_SENV_ON_MODEL 3u
#define LT2_PBR_HDR_DOMAIN_MASK      0x7u
#define LT2_PBR_HDR_ASTRA_FAM_SHIFT  8u
#define LT2_PBR_HDR_ASTRA_FAM_MASK   0xFFu
#define LT2_PBR_HDR_ASTRA_PROF_SHIFT 16u
#define LT2_PBR_HDR_ASTRA_PROF_MASK  0xFFu

#define LT2_PBR_FLAG_VALID             (1u << 0u)
#define LT2_PBR_FLAG_FOLIAGE           (1u << 3u)
#define LT2_PBR_FLAG_BUMP_IS_SPEC_MASK (1u << 11u)
#define LT2_PBR_FLAG_IS_CONDUCTOR      (1u << 19u)
#define LT2_PBR_FLAG_IS_DYNAMIC_MIRROR (1u << 20u)
#define LT2_PBR_FLAG_HAS_CURATED_ROUGH (1u << 21u)
#define LT2_PBR_FLAG_HAS_CURATED_REFL  (1u << 22u)
#define LT2_PBR_FLAG_HAS_SPEC_TINT     (1u << 23u)
#define LT2_PBR_FLAG_HAS_CUBE_TINT     (1u << 24u)
#define LT2_PBR_FLAG_RUBBER_METAL      (1u << 26u)
#define LT2_PBR_FLAG_PT_TAG_POWER      (1u << 30u)
#define LT2_PBR_CURATED_BRDF_MASK      (LT2_PBR_FLAG_HAS_CURATED_ROUGH | LT2_PBR_FLAG_HAS_CURATED_REFL | LT2_PBR_FLAG_HAS_SPEC_TINT)

// Clear materials range from water (0.02) through diamond (0.17); higher table F0 denotes a conductor.
#define LT2_REFLECT_CONDUCTOR 0.2

// Scenery / vehicle / actor family IDs (shared with scenery_dispatch.glsl & xgpu_vulkan_scenery.h)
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
#define PT_MAT_SCENERY_FAMILY_CHIEF       24u
#define PT_MAT_SCENERY_FAMILY_FP_SNIPER   25u
#define PT_MAT_SCENERY_FAMILY_ARCH        26u
#define PT_MAT_SCENERY_FAMILY_ELITE       27u
#define PT_MAT_SCENERY_FAMILY_GRUNT       28u
#define PT_MAT_SCENERY_FAMILY_FLOOD       29u
#define PT_MAT_SCENERY_FAMILY_HUNTER      30u
#define PT_MAT_SCENERY_FAMILY_COV_WEAPONS 31u
#define PT_MAT_SCENERY_FAMILY_FP_AR       32u
#define PT_MAT_SCENERY_FAMILY_FORERUNNER  33u
#define PT_MAT_SCENERY_FAMILY_FLOOD_FORMS 34u
#define PT_MAT_SCENERY_FAMILY_CAPTAIN     35u
#define PT_MAT_SCENERY_FAMILY_COV_GEAR    36u
#define PT_MAT_SCENERY_FAMILY_FP_HANDS    37u
#define PT_MAT_SCENERY_FAMILY_MAGNUM      38u
#define PT_MAT_SCENERY_FAMILY_UNSC_ARSENAL 39u
#define PT_MAT_SCENERY_FAMILY_SPECIALS    40u
#define PT_MAT_SCENERY_FAMILY_OBJECTIVES  41u
#define PT_MAT_SCENERY_FAMILY_LANDMARKS   42u
#define PT_MAT_SCENERY_FAMILY_SHIP_INTERIORS 43u
#define PT_MAT_SCENERY_FAMILY_ARENA_PROPS 44u
#define PT_MAT_SCENERY_FAMILY_FINALE      45u

bool lt2_material_specular_tint(uint material, out vec3 tint)
{
    tint = vec3(1.0);
    if (material >= LT2_MATERIALS_MOST)
        return false;
    uint flags = LT2_PBR_WORD(material, 1u);
    if ((flags & LT2_PBR_FLAG_HAS_SPEC_TINT) == 0u)
        return false;
    tint = unpackUnorm4x8(LT2_PBR_WORD(material, 14u)).rgb;
    return true;
}

uint lt2_material_finish_flags(uint material)
{
    if (material >= LT2_MATERIALS_MOST)
        return 0u;
    uint flags = LT2_PBR_WORD(material, 1u);
    return (flags & LT2_PBR_FLAG_HAS_SPEC_TINT) == 0u ? LT2_PBR_WORD(material, 14u) : 0u;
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

float lt2_material_roughness(uint material, float derived)
{
    if (material >= LT2_MATERIALS_MOST)
        return derived;
    uint flags = LT2_PBR_WORD(material, 1u);
    if ((flags & LT2_PBR_FLAG_HAS_CURATED_ROUGH) == 0u)
        return derived;
    return unpackHalf2x16(LT2_PBR_WORD(material, 11u)).x;
}

float lt2_material_reflection_scale(uint material, float derived)
{
    return derived;
}

float lt2_material_highlight_scale(uint material)
{
    return 1.0;
}

float lt2_material_emission_scale(uint material)
{
    if (material >= LT2_MATERIALS_MOST)
        return 1.0;
    uint w26 = LT2_PBR_WORD(material, 26u);
    if (w26 == 0u && LT2_PBR_WORD(material, 13u) == 0u)
        return 1.0;
    return unpackHalf2x16(w26).y;
}

// the material's reflectance head-on (F0) where the table sets it, else -1 (none: classic's albedo and the anchor)
float lt2_material_reflectance(uint material)
{
    if (material >= LT2_MATERIALS_MOST)
        return -1.0;
    uint flags = LT2_PBR_WORD(material, 1u);
    if ((flags & LT2_PBR_FLAG_HAS_CURATED_REFL) == 0u)
        return -1.0;
    return unpackHalf2x16(LT2_PBR_WORD(material, 11u)).y;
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
    if (material >= LT2_MATERIALS_MOST)
        return 0.0;
    return unpackHalf2x16(LT2_PBR_WORD(material, 31u)).x;
}

float lt2_material_bump_scale(uint material)
{
    if (material >= LT2_MATERIALS_MOST)
        return 1.0;
    uint w31 = LT2_PBR_WORD(material, 31u);
    if (w31 == 0u && LT2_PBR_WORD(material, 13u) == 0u)
        return 1.0;
    return unpackHalf2x16(w31).y;
}

uint lt2_material_scenery_family(uint material, out int profile)
{
    profile = 0;
    if (material >= LT2_MATERIALS_MOST)
        return 0u;
    uint hdr = LT2_PBR_WORD(material, 0u);
    profile = int((hdr >> LT2_PBR_HDR_ASTRA_PROF_SHIFT) & LT2_PBR_HDR_ASTRA_PROF_MASK);
    return (hdr >> LT2_PBR_HDR_ASTRA_FAM_SHIFT) & LT2_PBR_HDR_ASTRA_FAM_MASK;
}

#endif
