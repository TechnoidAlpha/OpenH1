// The engine's material pass (~/dev/rt2-material-pass.md, M1b): a structure draw's surface evaluated once
// (lt/material.glsl's material_environment_at) where it is drawn. The draw is the texture pass's own (the game's
// structure_render_materials in the pre-pass), its vertex program Halo's (the texture pass's permutation, lit as the
// structure's so it also hands on the world's frame), so the maps' coordinates are the program's own: T0 the base
// map's, T1-T3 the detail maps' (the bump and self-illumination maps' the base's times their scales, as the lightmap
// pass's program makes them). Drawn into the pass's material targets over the pre-pass's depth (equal: the surface
// the pre-pass kept), each linear, a 1 in alpha where the pixel has a material: the diffuse albedo, the specular
// albedo at the view (Halo's reflection strength), the emission (xgpu_vulkan_lt.h's guides). Compiled offline by
// tools/vulkan_lt_shaders.py; paired with the draw's vertex shader by xgpu_vulkan_stream.c's material_draw.
#version 460
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#ifdef OPAQUE
layout(early_fragment_tests) in;
#endif

#define HIT_TEXTURES 512u
#define MATERIAL_NO_HITS
#define MATERIAL_DRAW_STAGES

// the draw's uniforms (xgpu_spirv.h's struct xgpu_spirv_uniforms): its material, x its index plus one, y where this
// frame's animated values start in the hit table; then the view's axis, the camera's forward (xgpu_vulkan_stream.c
// checks the offset)
layout(set = 0, binding = 1, std140) uniform Draw
{
    // (the combiners' constants, each stage's c0 and c1, and the final combiner's: a model's self-illumination,
    // change colour and fog, MODEL)
    // (the alpha test's reference, 0 to 255: a model's draw's own)
    layout(offset = 40) float alpha_reference;
    layout(offset = 48) vec4 ps_c0[8];
    vec4 ps_c1[8];
    vec4 ps_final_c0;
    vec4 ps_final_c1;
    // (the fog register's colour and its function's parameters: xgpu_spirv.c's fog_register)
    vec4 fog_color;
    vec4 fog_parameters;
    // (each stage's coordinates' scale, as the draws' pixel shaders take it: xgpu_spirv.c's U_TEXTURE_SCALE)
    layout(offset = 496) vec4 texture_scale[4];
    // (the model lighting's constants, xgpu_backend.h's XGPU_MODEL_LIGHT_REGISTER: c[-82], then c[-79] to c[-69], as
    // the game's rasterizer_set_model_lighting sets them for the draw's object: xgpu_spirv.c's model_lighting)
    layout(offset = 656) vec4 model_lights[13];
    // (the draw's object: its owner slot, its reference, its instance among the ray-traced scene's, its cards:
    // xgpu_spirv.h's world_ao)
    layout(offset = 1488) vec4 world_ao;
    layout(offset = 1520) vec4 material;
    // (xyz the view's axis on structure draws, or model relief parameters (parallax, relief_bump, relief_ao) on MODEL
    // draws; w the draw's twin words' flags, MATERIAL_FLAG_*: xgpu_vulkan_stream.c's material_flags)
    vec4 material_view;
} draw;
// (the occlusion's window block: its grid's middle, the eye, at XGPU_WORLD_AO_BLOCK_GRID)
layout(set = 3, binding = 2, std140) uniform WorldBlock
{
    layout(offset = 3136) vec4 grid0;
} world_block;
#if defined(PT_NATIVE) && defined(MODEL)
layout(set = 3, binding = 25, std430) readonly buffer PtCubes
{
    uint words[];
} pt_cubes;
#endif
#ifdef MODEL
// (a model's material maps, where its program reads them: xgpu_spirv.h's XGPU_SPIRV_BINDING_NORMAL_MAP, _ORM_MAP)
layout(set = 1, binding = 4) uniform sampler2D normal_map;
layout(set = 1, binding = 5) uniform sampler2D orm_map;
#else
// (a structure's: its bump map, as its lightmap pass's stage 0 samples it: xgpu_vulkan_stream.c's material.bump)
layout(set = 1, binding = 4) uniform sampler2D bump_map;
// (and its self-illumination map, as the lightmap pass's stage 1 samples it: xgpu_vulkan_stream.c's
// material.illumination)
layout(set = 1, binding = 5) uniform sampler2D illumination_map;
#endif
layout(set = 4, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;
layout(set = 4, binding = 1) uniform sampler2D hit_textures[HIT_TEXTURES];
// (the texture pass's own textures, as the draw binds them: xgpu_spirv.h's XGPU_SPIRV_SET_TEXTURES, a binding a stage)
layout(set = 1, binding = 0) uniform sampler2D stage0;
layout(set = 1, binding = 1) uniform sampler2D stage1;
layout(set = 1, binding = 2) uniform sampler2D stage2;
#ifdef MODEL
// (a model's: texture 3 its reflection's cube map)
layout(set = 1, binding = 3) uniform samplerCube stage3;
#else
layout(set = 1, binding = 3) uniform sampler2D stage3;
#endif

// a stage's texel at its coordinates (the draw's own sampling: implicit derivatives, the stage's sampler)
vec4 draw_stage_texel(int stage, vec2 st)
{
    if (stage == 0)
        return texture(stage0, st);
    if (stage == 1)
        return texture(stage1, st);
    if (stage == 2)
        return texture(stage2, st);
#ifdef MODEL
    return vec4(0.0);
#else
    if (stage == 3)
        return texture(stage3, st);
    if (stage == 5)
        return texture(illumination_map, st);
    return texture(bump_map, st);
#endif
}

// a projective stage's coordinates as the draws' pixel shaders make them (xT.xy / (xT.w != 0 ? xT.w : 1))
vec2 projected(vec4 t)
{
    return t.xy / (t.w != 0.0 ? t.w : 1.0);
}

// (the vertex program's: xgpu_spirv.h's XGPU_SPIRV_LOCATION_*)
// (a model's vertex colours: the light, its alpha the planar fog's share; the reflection's tint and strength; and
// the vertex's fog, the fog register's factor by draw.material.w's function: model_fog. Declared in the structure's
// variant too, which reads none of them: every vertex shader of the stream hands them on (xgpu_spirv.c's xD0, xD1,
// xFog), and an output no input takes is a validation warning)
layout(location = 0) in vec4 d0;
layout(location = 1) in vec4 d1;
layout(location = 6) in float fog_in;
layout(location = 2) in vec4 t0;
layout(location = 3) in vec4 t1;
layout(location = 4) in vec4 t2;
layout(location = 5) in vec4 t3;
layout(location = 7) in vec4 world_normal;
layout(location = 8) in vec3 world_position;
#ifndef MODEL
// (the structure's frame, which only the structure's vertex shader hands on (xgpu_spirv.c's environment lighting:
// key.lighting XGPU_LIGHTING_ENVIRONMENT, xgpu_vulkan_stream.c's material_draw); a model's has none, so its variant
// reads none: an input no output feeds is undefined (VUID-RuntimeSpirv-OpEntryPoint-08743))
layout(location = 9) in vec3 world_binormal;
layout(location = 10) in vec3 world_tangent;
#endif
// (the position this frame and the frame before, x, y and w as the screen's conversion has them)
layout(location = 13) in vec3 motion_current;
layout(location = 14) in vec3 motion_previous;

#ifdef PT_NATIVE
layout(location = 0) out vec4 diffuse_albedo;
layout(location = 1) out vec4 emission;
layout(location = 2) out uvec4 inputs;
layout(location = 3) out uvec4 guides;
vec4 specular_albedo;
vec4 fog;
#else
layout(location = 0) out vec4 diffuse_albedo;
layout(location = 1) out vec4 specular_albedo;
layout(location = 2) out vec4 emission;
// the light pass's inputs and guides (xgpu.h's XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS, xgpu_spirv.h's C1), the words the
// pre-pass's twin wrote (xgpu_spirv.c's world_ao_inputs, lt_e1_guides): material_words
layout(location = 3) out uvec4 inputs;
layout(location = 4) out uvec4 guides;
// (at an environment shader's pixel, which has no fog of its own here (the structure's fog is drawn after it by the
// fog's own passes): the specular pass's albedo in its place, rgb linear, a -1 its mark (a model's fog's a is 0 to 1).
// Classic's dynamic-light specular pass (rasterizer_xbox_environment.c's _rasterizer_environment_specular_light_draw)
// weighs a light's highlight by the shader's specular colours (perpendicular c0, parallel c1 of stage 3, lerped by
// the view as the reflection's tint), its specular brightness (stage 2's alpha, by the light's own brightness, which
// is the light's: lt2's lane F), combiner 4's output doubled where the specular is overbright, the bump map's colour
// where it is the specular mask, and the framebuffer's alpha, the mask M: so its albedo is
// (clamp(S B o, 0, 1) M bump)^2.2. lt2's compose applies the changing lights' and the suns' highlight by it (the
// light image's left half's alpha, lt/compose.frag), not by the reflection's albedo, whose tint and strength are
// another pass's and leave a highlight orange and dim where the reflection's tint is (b30's door panels). Read by
// lt2's compose alone (its sizes.y); the old pass's compose reads this target nowhere)
// a model's fog (M3): its final combiner's fog as an affine map of its colour in Halo's gamma, applied by the compose
// to the lit colour (lt/compose.frag: (1 - a) colour + rgb; lt/material.glsl's material_model_at); 0 none (the
// structure's, whose fog is drawn after it by the fog's own passes)
layout(location = 5) out vec4 fog;
#endif
// (HALO_LT_MATERIAL_CHECK, the CHECK variants, whose pipelines alone have their attachments bound: the evaluation's
// T and M, against classic's own texture pass's, xgpu_vulkan_stream.c's check)
// (HALO_LT_MATERIAL_CHECK: the pixel's class, the check's coverage: 0.25 the structure's, 0.5 a model's, 0.75 the
// first-person weapon's; 0 none; gba the structure's self-illumination S, gamma)
#ifdef CHECK
layout(location = 6) out vec4 check;
layout(location = 7) out vec4 klass;
#else
// (not checking: no attachment at 6 or 7, so no output there (a write to an output with no attachment is a
// validation warning, the log's noise); written as plain values the compiler drops)
vec4 check;
vec4 klass;
#endif

#define MATERIAL_FLAG_PT 64u
#define MATERIAL_FLAG_NO_FOG 128u
#define MATERIAL_PT ((uint(draw.material_view.w + 0.5) & MATERIAL_FLAG_PT) != 0u)
#define MATERIAL_NO_FOG ((uint(draw.material_view.w + 0.5) & MATERIAL_FLAG_NO_FOG) != 0u)
#include "material.glsl"
#if defined(MODEL) && defined(PT_NATIVE)
#include "scenery_rock.glsl"
#include "scenery_flora.glsl"
#include "fp_weapon_finish.glsl"
#include "fp_launcher_finish.glsl"
#include "vehicle_warthog.glsl"
#include "vehicle_pelican.glsl"
#include "vehicle_scorpion.glsl"
#include "actor_jackal.glsl"
#include "scenery_covenant.glsl"
#include "vehicle_ghost.glsl"
#elif !defined(MODEL) && defined(PT_NATIVE)
#include "terrain_pbr.glsl"
#endif

// ---------- the inputs' and guides' words (xgpu_spirv.c's world_ao_inputs, lt_octahedral, lt_e1_guides,
// lt_guides_motion), each operation as the twin's

// (xgpu_stream.c's material_flags)
#define MATERIAL_FLAG_NORMAL_MAP 1u
#define MATERIAL_FLAG_ORM_MAP 2u
#define MATERIAL_FLAG_PER_PIXEL 4u
#define MATERIAL_FLAG_CUBE 8u
#define MATERIAL_FLAG_INPUTS 16u
#define MATERIAL_FLAG_OCCLUDER 32u
#define MATERIAL_ALPHA_SHIFT 8u
// Track 4: GPU-synthesized physical PBR normal + ORM maps (true linear roughness, metallic, tint-safe albedo mod)
#define MATERIAL_FLAG_SYNTH_PBR 4096u
// (xgpu_vulkan_lt2_materials.h's XGPU_VULKAN_LT2_RELIEF_RUBBER_METAL_BIAS)
#define MATERIAL_RELIEF_RUBBER_METAL_BIAS 2.0
// (xgpu.h's XGPU_WORLD_AO_INPUT_*, xgpu_spirv.h's XGPU_SPIRV_GUIDES_*)
#define INPUT_LIGHTMAP 0x100u
#define INPUT_ALL_SHAPES 0x200u
#define INPUT_PRESENT 0x400u
#define INPUT_CARDS 0x800u
#define GUIDES_ROUGHNESS_NONE 255u
// (a model's draw: its material in the guides' third word's low bits, as lt/lt2_reflect.glsl's lt2_guide_material
// reads it: the material plus 1 below GUIDES_MATERIAL_AUTHORED, its roughness its .orm.png's there, and the mark. A
// model writes no bump variance there, which the structure's draws do)
#define GUIDES_MATERIAL_MARK 0x8000u
#define GUIDES_MATERIAL_AUTHORED 0x4000u
#define GUIDES_MOTION_FLIP 0x80008000u
#define GUIDES_MOTION_RANGE 0.25

uint material_flags()
{
    return uint(draw.material_view.w + 0.5);
}

// the alpha test as the translation's (xgpu_spirv.c: floor(sat(a) 255 + 0.5) by the function, 1 to 8 for D3DCMP_NEVER
// to _ALWAYS, against the reference): false where the pixel is cut
bool alpha_passes(uint function, float alpha, float reference)
{
    float value = floor(clamp(alpha, 0.0, 1.0) * 255.0 + 0.5);
    if (function == 1u)
        return false;
    if (function == 2u)
        return value < reference;
    if (function == 3u)
        return value == reference;
    if (function == 4u)
        return value <= reference;
    if (function == 5u)
        return value > reference;
    if (function == 6u)
        return value != reference;
    if (function == 7u)
        return value >= reference;
    return true;
}

// octahedral, packSnorm2x16, of n as it is (world_ao_inputs' folding)
vec2 octahedral_vec2(vec3 n)
{
    vec3 a = abs(n);
    vec2 folded = n.xy / max(a.x + a.y + a.z, 1.0e-24);
    vec2 flipped = (vec2(1.0) - abs(folded.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(folded, vec2(0.0)));
    return n.z < 0.0 ? flipped : folded;
}

uint octahedral(vec3 n)
{
    return packSnorm2x16(octahedral_vec2(n));
}

#ifdef PT_NATIVE
#define PT_MAT_REFLECT_CONDUCTOR 0.2
#define PT_MAT_SPECULAR_TINT_BIT (1u << 9u)
#define PT_SURF_FLAG_HAS_MAT 0x20u

uint pt_pack_u10_rgb(vec3 c)
{
    uvec3 q = uvec3(clamp(round(sqrt(clamp(c, 0.0, 1.0)) * 1023.0), 0.0, 1023.0));
    return q.r | (q.g << 10u) | (q.b << 20u);
}

vec3 pt_default_grazing(vec3 f0)
{
    return any(greaterThan(f0, vec3(0.0))) ? vec3(1.0) : vec3(0.0);
}

void pt_apply_reflectance(float reflectance, vec3 specular, vec3 grazing, vec3 env_mask,
    float model_mask, out vec3 f0, out vec3 f90)
{
    f0 = clamp(specular, 0.0, 1.0);
    f90 = grazing;
    if (reflectance >= 0.0)
    {
        f0 = vec3(clamp(reflectance, 0.0, 1.0));
        f90 = pt_default_grazing(f0);
        if (reflectance >= PT_MAT_REFLECT_CONDUCTOR && env_mask.r >= 0.0)
        {
            f0 *= env_mask;
            f90 = env_mask;
        }
        else if (reflectance >= PT_MAT_REFLECT_CONDUCTOR && model_mask >= 0.0)
        {
            float m = clamp(model_mask, 0.0, 1.0);
            vec3 authored = clamp(specular, 0.0, 1.0);
            vec3 authored_g = clamp(grazing, 0.0, 1.0);
            vec3 hue_src = max(authored, authored_g);
            float hue_mx = max(hue_src.r, max(hue_src.g, hue_src.b));
            vec3 tint = hue_mx > 1.0e-4 ? (hue_src / hue_mx) : vec3(1.0);
            vec3 metal_f0 = max(vec3(clamp(reflectance, 0.0, 1.0)) * tint, authored);
            f0 = mix(vec3(0.04), metal_f0, m);
            f90 = max(pt_default_grazing(f0), authored_g);
        }
    }
}

void pt_native_pack_outputs(vec3 raw_face, vec3 raw_n, float roughness, vec3 f0, vec3 f90,
    uint owner, uint gz_key, bool two_sided, bool foliage, float toksvig_a2, uint motion_w)
{
    uint pt_flags = floatBitsToUint(draw.model_lights[0].w);
    bool playable = (pt_flags & 1u) != 0u;
    bool rough_spec_fold_on = (pt_flags & 2u) != 0u;
    bool is_fp = (owner & 0xFFFFu) == 65535u;
    vec3 to_cam = world_block.grid0.xyz - world_position;
    float depth = length(to_cam);
    vec3 V = to_cam / max(depth, 1.0e-6);

    vec3 face = raw_face;
    float fv = dot(face, V);
    if (fv < 0.0)
        face = two_sided ? -face : normalize(face + V * (0.02 - fv));
    vec3 n = raw_n;
    if (dot(n, n) < 0.5 || dot(n, face) < 0.0)
        n = face;
    float nv = dot(n, V);
    if (nv < 0.04)
        n = normalize(n + V * (0.04 - nv));
    if (dot(n, face) <= 0.0)
        n = face;

    bool glossy_s = any(greaterThan(max(f0, f90), vec3(0.0)));
    bool mirror_s = glossy_s && all(equal(min(f0, f90), vec3(1.0)));
    // Kaplanyan-Hill screen-space normal variance adds to GGX alpha^2 = r^4 (not r^2).
    // Apply to all non-mirror glossy surfaces (including smooth bumped ice r = 0.07) so
    // sub-pixel crack/panel bump gradients broaden instead of producing 1-px fireflies.
    if (playable && !mirror_s && roughness >= 0.015 && roughness < 0.72 && toksvig_a2 > 1.0e-6)
    {
        float r2 = roughness * roughness;
        float cap = is_fp ? 0.04 : 0.24;
        roughness = sqrt(sqrt(clamp(r2 * r2 + min(toksvig_a2, cap), 0.0, 1.0)));
    }
    float f0_peak = max(f0.r, max(f0.g, f0.b));
    bool rough_fold = glossy_s && !mirror_s && !is_fp && rough_spec_fold_on && playable &&
        roughness >= 0.65 && f0_peak < 0.25;
    bool spec_el = glossy_s && !mirror_s && !rough_fold && roughness >= 0.045;
    bool has_mat = (owner != 0u) || glossy_s || foliage;

    uint mat_tag = ((gz_key ^ (gz_key >> 7u)) & 0x1Fu) |
        (has_mat ? PT_SURF_FLAG_HAS_MAT : 0u) | (spec_el ? 0x40u : 0u);
    uint rough8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint ts_bit = two_sided ? 0x8000u : 0u;
    uint b16 = packSnorm4x8(vec4(octahedral_vec2(n), 0.0, 0.0)) & 0xFFFFu;

    // Channel-aligned DI_SURF: (face_oct16, meta|bump8, depth, owner)
    inputs = uvec4(octahedral(raw_face), mat_tag | (rough8 << 7u) | ts_bit | (b16 << 16u),
        floatBitsToUint(depth), owner);
    if (has_mat)
    {
        uint nx = octahedral(n);
        uint f0_w = pt_pack_u10_rgb(f0) | (foliage ? (1u << 30u) : 0u) | (1u << 31u);
        uint f90_w = pt_pack_u10_rgb(f90) | (two_sided ? (1u << 30u) : 0u);
        guides = uvec4(nx, f0_w, f90_w, motion_w);
    }
    else
    {
        guides = uvec4(0u);
    }
}
#endif

// the interpolated normal by its inverse length (world_ao_inputs' n)
vec3 interpolated_normal()
{
    vec3 normal = world_normal.xyz;
    return normal * inversesqrt(max(dot(normal, normal), 1.0e-24));
}

// the inputs (world_ao_inputs): value the occlusion's (the structure's 1, no page read: the pass reads none of it)
uvec4 input_words(bool structure)
{
    uint flags = (uint(int(draw.world_ao.x) + 2) & 0xFFu) | INPUT_PRESENT;
    float value = draw.world_ao.y;
    if (structure)
    {
        value = 1.0;
        flags |= INPUT_LIGHTMAP | INPUT_ALL_SHAPES;
    }
    if (draw.world_ao.w != 0.0)
        flags |= INPUT_CARDS;
    return uvec4(octahedral(interpolated_normal()), flags | (packHalf2x16(vec2(value, 0.0)) << 16),
        floatBitsToUint(length(world_position - world_block.grid0.xyz)), uint(int(draw.world_ao.z)));
}

// the motion (lt_guides_motion)
uint motion_word()
{
    vec2 now = motion_current.xy / motion_current.z, before = motion_previous.xy / motion_previous.z;
    vec2 moved = (now - before) * vec2(0.5 / GUIDES_MOTION_RANGE, -0.5 / GUIDES_MOTION_RANGE);
    uint packed = packSnorm2x16(moved) ^ GUIDES_MOTION_FLIP;
    vec2 size = abs(moved);
    bool kept = motion_current.z > 0.0 && motion_previous.z > 0.0 && max(size.x, size.y) <= 1.0;
    return kept ? packed : 0u;
}

// a 0-1 share's byte (lt_e1_guides': floor(sat(x) 255 + 0.5))
uint share_byte(float x)
{
    return uint(int(floor(clamp(x, 0.0, 1.0) * 255.0 + 0.5)));
}

// Hardware quad-derivative specular AA (Kaplanyan-Hill / Toksvig): computes screen-space normal
// variance (0.25 * (|dFdxFine(n)|^2 + |dFdyFine(n)|^2)) in 1 cycle with zero memory traffic.
// Adds directly to GGX alpha^2 = r^4, capped at 0.18 (max widened r ~= 0.65).
float pt_toksvig_add_a2(vec3 shaded)
{
    vec3 dnx = dFdxFine(shaded);
    vec3 dny = dFdyFine(shaded);
    float dx2 = dot(dnx, dnx);
    float dy2 = dot(dny, dny);
    return (!isnan(dx2) && !isnan(dy2) && !isinf(dx2) && !isinf(dy2))
        ? clamp(0.25 * (dx2 + dy2), 0.0, 0.24) : 0.0;
}

// Packs add_a2 (clamped to [0, 0.18], wire range [0, 0.36]) into inputs.y[16..23] (bit 31 marker).
// Unused by non-PT World AO (which reads inputs.y[16..31] as AO half-float).
uint pt_toksvig_pack(float add_a2)
{
    float clamped = (!isnan(add_a2) && !isinf(add_a2)) ? clamp(add_a2, 0.0, 0.24) : 0.0;
    return 0x80000000u | (share_byte(clamped * (1.0 / 0.36)) << 16u);
}

uint pt_toksvig_word(vec3 shaded)
{
    return pt_toksvig_pack(pt_toksvig_add_a2(shaded));
}

// the guides (lt_e1_guides): shaded the shaded normal, or none (the interpolated one's), roughness < 0 none,
// variance < 0 none
uvec4 guide_words(vec3 shaded, bool has_shaded, float roughness, float variance)
{
    uint material = ((roughness >= 0.0 ? share_byte(roughness) : GUIDES_ROUGHNESS_NONE) << 16) |
        ((material_flags() & MATERIAL_FLAG_CUBE) != 0u ? 255u << 24 : 0u);
    if (variance >= 0.0)
        material |= share_byte(variance);
    vec3 normal = world_normal.xyz;
    return uvec4(octahedral(normalize(has_shaded ? shaded : normal)), octahedral(normalize(normal)), material,
        motion_word());
}

// PT's specular image already includes F0. The upsample needs the material and its per-texel mask to avoid
// carrying a glossy neighbour's radiance onto a coplanar matte surface. The top byte is free in this mode.
void pt_material_guide(uint index, vec3 f0, vec3 grazing_or_mask)
{
    if (MATERIAL_PT && index != 0u && index < GUIDES_MATERIAL_AUTHORED)
    {
        // inputs.x holds the geometric normal. PT uses guides.y for a model's F90 or
        // an environment's reflection coverage, at ten bits per gamma-2 channel.
        uvec3 q = uvec3(round(sqrt(grazing_or_mask) * 1023.0));
        guides.y = q.r | (q.g << 10u) | (q.b << 20u);
#ifndef MODEL
        // Preserve the unmodified endpoint even if a very small F0 rounds to zero in the albedo image.
        guides.y |= 1u << 30u;
        if (any(greaterThan(f0, vec3(0.0))))
            guides.y |= 1u << 31u;
#endif
        float peak = max(f0.r, max(f0.g, f0.b));
        guides.z = (guides.z & 0x00ff4000u) | GUIDES_MATERIAL_MARK | index | (share_byte(sqrt(peak)) << 24);
    }
}

#ifdef MODEL
// the fog register (xgpu_spirv.c's fog_register): its colour, and its factor by the draw's pixel program's function
// (xgpu_vulkan_stream.c's material_fog: 0 none, 1 exp, 2 exp2, 3 linear, 4 the vertex's fog itself)
vec4 model_fog()
{
    uint function = uint(draw.material.w + 0.5);
    float factor = 1.0;
    if (function == 1u)
        factor = exp(-draw.fog_parameters.z * fog_in);
    else if (function == 2u)
        factor = exp(-(draw.fog_parameters.z * fog_in) * (draw.fog_parameters.z * fog_in));
    else if (function == 3u)
        factor = (draw.fog_parameters.y - fog_in) / max(draw.fog_parameters.y - draw.fog_parameters.x, 1.0e-6);
    else if (function == 4u)
        factor = fog_in;
    return vec4(draw.fog_color.rgb, clamp(factor, 0.0, 1.0));
}

// Apply Track 4 GPU-synthesized physical PBR maps (R=AO/matrix, G=linear roughness, B=metallic,
// A=player-tint-safe albedo modulation centered at 0.5 -> [0.25, 1.75]).
void material_pt_apply_synth_pbr(vec4 orm, inout Material m)
{
    float ao = clamp(orm.r, 0.08, 1.0);
    float rough = clamp(orm.g, 0.06, 0.95);
    float metal = clamp(orm.b, 0.0, 1.0);
    float albedo_mod = mix(0.25, 1.75, clamp(orm.a, 0.0, 1.0));
    vec3 base_col = max(m.diffuse, vec3(0.0)) * albedo_mod;
    float spec_ao = mix(1.0, ao, 0.55);
    float graz_ao = mix(1.0, ao, 0.45);
    // Physical Schlick dielectric Fresnel: smooth dielectrics (glass, glossy enamel) reach F90 ~0.92;
    // rough dielectrics (matte rubber, pebbled polymer) suppress grazing to F90 ~0.14..0.18.
    float smooth_diel = 1.0 - smoothstep(0.16, 0.50, rough);
    vec3 diel_f0 = mix(vec3(0.020, 0.022, 0.025), vec3(0.036, 0.040, 0.044), smooth_diel);
    vec3 diel_f90 = mix(vec3(0.14, 0.15, 0.17), vec3(0.92, 0.94, 0.96), smooth_diel);
    // Conductor F0: dark low-chroma military gunmetal stays neutral steel, while high-purity bright
    // conductors (M6D chrome slide) and colored metals (Covenant metallic pearl, brass) tint F0 physically.
    float base_max = max(base_col.r, max(base_col.g, base_col.b));
    float base_min = min(base_col.r, min(base_col.g, base_col.b));
    float chroma = base_max - base_min;
    float f0_tint = clamp(0.32 + 0.50 * smoothstep(0.45, 0.90, metal) *
        max(smoothstep(0.38, 0.72, base_max), smoothstep(0.06, 0.22, chroma)), 0.32, 0.86);
    vec3 tinted_f0 = clamp(base_col * 1.25 + vec3(0.14), vec3(0.24), vec3(0.92));
    vec3 metal_f0 = mix(vec3(0.36, 0.38, 0.42), tinted_f0, f0_tint);
    vec3 metal_graz = mix(vec3(0.82, 0.85, 0.88), mix(vec3(0.94), tinted_f0, 0.30), smoothstep(0.55, 0.92, metal));
    float metal_w = smoothstep(0.02, 0.22, metal);
    m.specular = mix(diel_f0, metal_f0, metal * metal) * spec_ao;
    m.grazing = mix(diel_f90, metal_graz, metal_w) * graz_ao;
    m.diffuse = base_col * (1.0 - metal * 0.65) * ao;
    // On backlit emissive synth surfaces (e.g. AR LCD glass), let baked phosphor matrix/aperture shape emission
    if (any(greaterThan(m.emission, vec3(0.0))))
        m.emission *= mix(0.45, 1.25, ao);
}

// a model's shaded normal from its normal map (xgpu_spirv.c's material_read): the map's tangent frame from the
// position's and coordinates' derivatives
vec3 model_mapped_normal(vec3 n, vec2 uv)
{
    vec3 t = (texture(normal_map, uv).rgb * 255.0 - vec3(128.0)) / vec3(127.0);
    vec3 dp1 = dFdx(world_position), dp2 = dFdy(world_position);
    vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 binormal = dp2perp * duv1.y + dp1perp * duv2.y;
    float scale = inversesqrt(max(max(dot(tangent, tangent), dot(binormal, binormal)), 1.0e-30));
    return normalize(tangent * (scale * t.x) - binormal * (scale * t.y) + n * max(t.z, 0.001));
}

// explicit-derivative variant of model_mapped_normal for POM-shifted coordinates
vec3 model_mapped_normal_grad(vec3 n, vec2 uv_s, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2)
{
    vec3 t = (textureGrad(normal_map, uv_s, duv1, duv2).rgb * 255.0 - vec3(128.0)) / vec3(127.0);
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 binormal = dp2perp * duv1.y + dp1perp * duv2.y;
    float scale = inversesqrt(max(max(dot(tangent, tangent), dot(binormal, binormal)), 1.0e-30));
    return normalize(tangent * (scale * t.x) - binormal * (scale * t.y) + n * max(t.z, 0.001));
}

// height field for model relief mapping (POM + Sobel normals + cavity AO):
// MCC .orm.png blends AO with base luminance; stock Halo CE lifts tread lugs with a subtle
// metallic-rim dish recession via multipurpose b2.r so rubber sidewalls sit proud of recessed spokes
float relief_height(vec2 uv0_at, vec2 uv2_at, vec2 dux0, vec2 duy0, vec2 dux2, vec2 duy2, bool has_orm)
{
    vec3 base = textureGrad(stage0, uv0_at, dux0, duy0).rgb;
    float luma = clamp(dot(max(base, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    if (has_orm)
    {
        float orm_ao = clamp(textureGrad(orm_map, uv0_at, dux0, duy0).r, 0.0, 1.0);
        float luma_p = luma > 1.0e-5 ? pow(luma, 0.65) : 0.0;
        return clamp(0.70 * orm_ao + 0.30 * luma_p, 0.0, 1.0);
    }
    float b2_r = clamp(textureGrad(stage2, uv2_at, dux2, duy2).r, 0.0, 1.0);
    float luma_p = luma > 1.0e-5 ? pow(luma, 0.55) : 0.0;
    return clamp(luma_p * (1.0 - 0.18 * b2_r), 0.0, 1.0);
}

// a model's still light in Halo's gamma, classic's (rasterizer_xbox_vertex_shaders' model programs, whose oD0 the
// combiners' v0 is: xgpu_spirv.c's model_lighting has them per pixel): the ambient, the lightmap's light along the
// radiosity normal (its back lit by the translucency) and the light from below (the ground's colour), each from the
// object's lighting (object_lights.c's build_distant_lights: the lightmap and the ground's diffuse texel under the
// object, sampled at its points and eased), at the pixel's normal (the vertex's, at its length, as the program takes
// it). Not its point lights: lane F draws each changing light at a model's pixel with the game's own model term
// (lt/lt2_direct_classic.glsl) times its shadow ray, which classic leaves out, in Halo's gamma as classic's oD0 sums
// it. Clamped as the program's output is
// (and in a, the mark less the share of it that is not the lightmap's light along the radiosity normal: the ambient's
// and the light from below, which lt2's light from every side scales, where the compose scales the directional term
// by the light along it: lt/compose.frag)
#define MODEL_STILL_MARK -2.0
vec4 model_still_light()
{
    vec3 normal = world_normal.xyz;
    vec3 n = normal * (world_normal.w * inversesqrt(max(dot(normal, normal), 1.0e-24)));
    float facing = dot(n, -draw.model_lights[7].xyz);
    vec3 around = draw.model_lights[11].xyz + max(dot(n, -draw.model_lights[9].xyz), 0.0) * draw.model_lights[10].xyz;
    vec3 light = around + max(max(facing, -facing * draw.model_lights[0].z), 0.0) * draw.model_lights[8].xyz;
    vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    float whole = dot(max(light, vec3(0.0)), luma);
    float share = whole > 0.0 ? clamp(dot(max(around, vec3(0.0)), luma) / whole, 0.0, 1.0) : 1.0;
    return vec4(clamp(light, 0.0, 1.0), MODEL_STILL_MARK - share);
}

// a model's draw (M2): its own textures at its own coordinates, its colours its uniforms' (models.c's constants)
void main()
{
    diffuse_albedo = vec4(0.0);
    specular_albedo = vec4(0.0);
    emission = vec4(0.0);
    fog = vec4(0.0);
    inputs = uvec4(0u);
    guides = uvec4(0u);
    check = vec4(0.0);
    klass = vec4(0.0);
    uint index = uint(draw.material.x + 0.5), flags = material_flags();
    klass = vec4(draw.material.z >= 1.5 ? 0.75 : 0.5, 0.0, 0.0, 1.0);
    vec2 uv = projected(t0) * draw.texture_scale[0].xy;
    // (its alpha test, as its twin's: the base map's alpha, the final combiner's, by the draw's function and
    // reference)
    uint alpha_function = (flags >> MATERIAL_ALPHA_SHIFT) & 15u;
    // (an environment shader drawn on a model: its final combiner's G the bump map's alpha, stage 2)
    bool environment_on_model = index != 0u &&
        (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & (15u | EVAL_ENVIRONMENT_ON_MODEL)) ==
        (EVAL_CLASS_MODEL | EVAL_ENVIRONMENT_ON_MODEL);
#ifndef OPAQUE
    float base_alpha = environment_on_model ? texture(stage2, projected(t2) * draw.texture_scale[2].xy).a :
        texture(stage0, uv).a;
    if (alpha_function != 0u && !alpha_passes(alpha_function, base_alpha, draw.alpha_reference))
        discard;
#endif
    // (its inputs and guides as its twin's: an occluder's none, the first-person weapon's)
    bool has_orm = (flags & MATERIAL_FLAG_ORM_MAP) != 0u;
    bool has_normal = (flags & MATERIAL_FLAG_NORMAL_MAP) != 0u;
    bool has_synth_pbr = (flags & MATERIAL_FLAG_SYNTH_PBR) != 0u;
    float pom_depth = draw.material_view.x;
    float relief_bump = draw.material_view.y;
    float raw_relief_ao = draw.material_view.z;
    bool rubber_metal = raw_relief_ao >= 1.5;
    float relief_ao = rubber_metal ? (raw_relief_ao - MATERIAL_RELIEF_RUBBER_METAL_BIAS) : raw_relief_ao;
    // Uniform draw-level branch: zero overhead on all non-relief models
    bool has_relief = (pom_depth > 0.0 || relief_bump > 0.0 || rubber_metal) && index != 0u && !environment_on_model &&
        (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) == EVAL_CLASS_MODEL;

    vec4 orm_tex = vec4(1.0, 0.0, 0.0, 0.0);
    vec4 b0, b1, b2;
    float cavity = 1.0;
#ifdef PT_NATIVE
    vec3 pt_mdl_face = interpolated_normal();
    vec3 pt_mdl_shaded = pt_mdl_face;
    float pt_mdl_rough_raw = 1.0;
    float pt_mdl_toksvig_a2 = 0.0;
    uint pt_mdl_gz_key = 0u;
    bool pt_mdl_authored = false;
    bool pt_mdl_has_key = false;
#endif

    if (has_relief)
    {
        uint at = HIT_EVALS + (index - 1u) * 32u;
        vec2 uv0 = uv;
        vec2 uv1 = projected(t1) * draw.texture_scale[1].xy;
        vec2 uv2 = projected(t2) * draw.texture_scale[2].xy;
        // Precompute derivatives BEFORE any per-pixel POM control flow (Vulkan uniformity safe)
        vec2 dux0 = dFdx(uv0), duy0 = dFdy(uv0);
        vec2 dux1 = dFdx(uv1), duy1 = dFdy(uv1);
        vec2 dux2 = dFdx(uv2), duy2 = dFdy(uv2);
        vec3 dp1 = dFdx(world_position), dp2 = dFdy(world_position);

        vec3 N = interpolated_normal();
        vec3 to_cam = world_block.grid0.xyz - world_position;
        float dist = length(to_cam);
        vec3 V = to_cam / max(dist, 1.0e-6);
        float ndv = dot(N, V);
        float fade = (1.0 - smoothstep(10.0, 18.0, dist)) * smoothstep(0.12, 0.35, ndv);

        // World-space UV Jacobian: grad_u, grad_v in [uv / world_unit] on the tangent plane
        float area = dot(cross(dp1, dp2), N);
        vec3 e1 = cross(dp2, N);
        vec3 e2 = cross(N, dp1);
        float inv_area = abs(area) > 1.0e-12 ? (1.0 / area) : 0.0;
        vec3 grad_u = (e1 * dux0.x + e2 * duy0.x) * inv_area;
        vec3 grad_v = (e1 * dux0.y + e2 * duy0.y) * inv_area;
        float gu2 = dot(grad_u, grad_u), gv2 = dot(grad_v, grad_v);
        bool valid_jacobian = abs(area) > 1.0e-12 && gu2 > 1.0e-12 && gv2 > 1.0e-12;

        float bu = uintBitsToFloat(table.words[at + 10u]);
        float bv = uintBitsToFloat(table.words[at + 11u]);
        float du = uintBitsToFloat(table.words[at + 12u]);
        float dv = uintBitsToFloat(table.words[at + 13u]);
        vec2 b_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0) * draw.texture_scale[0].xy;
        vec2 d_scale = vec2(abs(du) > 1.0e-4 ? du : 1.0, abs(dv) > 1.0e-4 ? dv : 1.0) * draw.texture_scale[1].xy;
        vec2 detail_ratio = vec2(
            abs(b_scale.x) > 1.0e-4 ? d_scale.x / b_scale.x : 1.0,
            abs(b_scale.y) > 1.0e-4 ? d_scale.y / b_scale.y : 1.0);
        vec2 uv2_ratio = vec2(
            abs(draw.texture_scale[0].x) > 1.0e-4 ? draw.texture_scale[2].x / draw.texture_scale[0].x : 1.0,
            abs(draw.texture_scale[0].y) > 1.0e-4 ? draw.texture_scale[2].y / draw.texture_scale[0].y : 1.0);

        // Clamped POM ray offset (<= 0.05 UV so parallax never bleeds across UV atlas islands)
        vec2 max_duv = vec2(0.0);
        if (pom_depth > 0.0 && fade > 0.001 && valid_jacobian)
        {
            vec3 V_tan = V - N * ndv;
            max_duv = -vec2(dot(V_tan, grad_u), dot(V_tan, grad_v)) * (pom_depth * fade / max(ndv, 0.35));
            float max_len = length(max_duv);
            if (max_len > 0.05)
                max_duv *= 0.05 / max_len;
        }

        // Steep POM (10-14 adaptive steps) + linear secant refinement
        vec2 delta_uv = vec2(0.0);
        float h_hit = relief_height(uv0, uv2, dux0, duy0, dux2, duy2, has_orm);
        float pom_len = length(max_duv);
        if (pom_len > 1.0e-5)
        {
            int steps = int(mix(14.0, 10.0, clamp(ndv, 0.0, 1.0)));
            float step_h = 1.0 / float(steps);
            vec2 step_uv = max_duv * step_h;
            float prev_layer = 1.0, cur_layer = 1.0;
            float prev_h = h_hit, cur_h = h_hit;
            vec2 prev_delta = vec2(0.0), cur_delta = vec2(0.0);
            for (int i = 0; i < steps; i++)
            {
                if (cur_h >= cur_layer)
                    break;
                prev_layer = cur_layer;
                prev_h = cur_h;
                prev_delta = cur_delta;
                cur_layer -= step_h;
                cur_delta += step_uv;
                cur_h = relief_height(uv0 + cur_delta, uv2 + cur_delta * uv2_ratio, dux0, duy0, dux2, duy2, has_orm);
            }
            float after = cur_h - cur_layer;
            float before = prev_layer - prev_h;
            float denom = before + after;
            float weight = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
            delta_uv = mix(prev_delta, cur_delta, weight);
            h_hit = mix(prev_h, cur_h, weight);
        }

        vec2 uv0_s = uv0 + delta_uv;
        vec2 uv1_s = uv1 + delta_uv * detail_ratio;
        vec2 uv2_s = uv2 + delta_uv * uv2_ratio;

        b0 = textureGrad(stage0, uv0_s, dux0, duy0);
        b1 = textureGrad(stage1, uv1_s, dux1, duy1);
        b2 = textureGrad(stage2, uv2_s, dux2, duy2);
        if (has_orm)
            orm_tex = textureGrad(orm_map, uv0_s, dux0, duy0);

        // Cavity self-shadowing AO + cheap 2-tap sightline horizon occlusion
        if (relief_ao > 0.0 && fade > 0.001)
        {
            float cav_h = smoothstep(0.05, 0.72, h_hit);
            float horizon_occ = 0.0;
            if (pom_len > 1.0e-5)
            {
                vec2 h1_d = delta_uv - max_duv * 0.25;
                vec2 h2_d = delta_uv - max_duv * 0.55;
                float hh1 = relief_height(uv0 + h1_d, uv2 + h1_d * uv2_ratio, dux0, duy0, dux2, duy2, has_orm);
                float hh2 = relief_height(uv0 + h2_d, uv2 + h2_d * uv2_ratio, dux0, duy0, dux2, duy2, has_orm);
                horizon_occ = clamp(max(hh1 - (h_hit + 0.10), hh2 - (h_hit + 0.22)) * 1.2, 0.0, 0.35);
            }
            cavity = mix(1.0 - relief_ao * fade, 1.0, cav_h) * (1.0 - horizon_occ * relief_ao * fade);
            cavity = clamp(cavity, 0.12, 1.0);
        }

        // Relief normal (MCC normal map at POM UV, else Sobel + detail micro-bump)
        vec3 shaded = N;
        if (has_normal)
        {
            shaded = model_mapped_normal_grad(N, uv0_s, dp1, dp2, dux0, duy0);
        }
        else if (relief_bump > 0.0 && fade > 0.001 && valid_jacobian)
        {
            // 3-tap finite difference reusing h_hit (4 fetches instead of 16-fetch 8-tap Sobel)
            vec2 st = max(1.0 / max(vec2(textureSize(stage0, 0)), vec2(1.0)), 0.5 * (abs(dux0) + abs(duy0)));
            vec2 st2 = st * uv2_ratio;
            float h_r = relief_height(uv0_s + vec2(st.x, 0.0), uv2_s + vec2(st2.x, 0.0), dux0, duy0, dux2, duy2, has_orm);
            float h_t = relief_height(uv0_s + vec2(0.0, st.y), uv2_s + vec2(0.0, st2.y), dux0, duy0, dux2, duy2, has_orm);
            float gx = (h_r - h_hit) * 4.0;
            float gy = (h_t - h_hit) * 4.0;

            // Subtle close-range micro-bump from the detail map (stage1)
            float micro_fade = fade * (1.0 - smoothstep(4.0, 10.0, dist));
            vec2 d1_grad = vec2(0.0);
            if (micro_fade > 0.001)
            {
                float d1_c = dot(max(b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
                vec2 st1 = max(1.0 / max(vec2(textureSize(stage1, 0)), vec2(1.0)), 0.5 * (abs(dux1) + abs(duy1)));
                float d1_x = dot(max(textureGrad(stage1, uv1_s + vec2(st1.x, 0.0), dux1, duy1).rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)) - d1_c;
                float d1_y = dot(max(textureGrad(stage1, uv1_s + vec2(0.0, st1.y), dux1, duy1).rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)) - d1_c;
                d1_grad = vec2(d1_x, d1_y) * (0.35 * micro_fade);
            }

            float mirror_smooth = smoothstep(0.84, 0.96, b2.r);
            vec2 slope = (vec2(gx, gy) * 0.375 + d1_grad * (1.0 - 0.85 * mirror_smooth)) * (relief_bump * fade);
            vec3 t = normalize(vec3(-slope.x, -slope.y, 1.0));
            t.z = max(t.z, 0.40);
            t = normalize(t);
            vec3 T_hat = grad_u * inversesqrt(gu2);
            vec3 B_hat = grad_v * inversesqrt(gv2);
            shaded = normalize(T_hat * t.x + B_hat * t.y + N * t.z);
        }
        // Keep shaded normal facing the viewer so Wavefront PT's wf_primary_vertex_ex never snaps back to flat v.face
        float sdv = dot(shaded, V);
        if (sdv < 0.08 && ndv > 0.0)
            shaded = normalize(shaded + V * (0.08 - sdv) + N * 0.05);

        if ((flags & MATERIAL_FLAG_INPUTS) != 0u)
        {
            // CRITICAL PT SAFETY: inputs (geometric normal, depth) and motion_word are untouched
#ifndef PT_NATIVE
            inputs = input_words(false);
            if (MATERIAL_PT)
                inputs.y = (inputs.y & 0xFFFFu) | pt_toksvig_word(shaded);
#else
            pt_mdl_shaded = shaded;
            pt_mdl_toksvig_a2 = pt_toksvig_add_a2(shaded);
#endif
            float roughness;
            bool tire_split = rubber_metal || pom_depth >= 0.015;
            if (has_orm)
            {
                roughness = orm_tex.g;
                if (tire_split && b2.r < 0.25)
                    roughness = max(roughness, MATERIAL_PT ? 0.48 : 0.74);
            }
            else if (tire_split)
            {
                float metal_mask = smoothstep(0.18, 0.55, b2.r);
                float rubber_r = mix(0.86, 0.76, clamp(h_hit, 0.0, 1.0));
                float metal_r = mix(0.42, 0.28, clamp(h_hit, 0.0, 1.0));
                roughness = mix(rubber_r, metal_r, metal_mask);
            }
            else
            {
                float base_mr = model_roughness(HIT_EVALS + (index - 1u) * 32u);
                if (MATERIAL_PT)
                {
                    // Per-pixel roughness contrast for relief models (weapons, armor, vehicles):
                    // bare metal (b2.r high) stays crisp around 0.28 while painted/matte parts and
                    // relief cavities scale rougher, with subtle micro-grit from the detail map.
                    float d_luma = dot(max(b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
                    float grit = clamp((0.5 - d_luma) * 0.24, -0.08, 0.08);
                    if (base_mr < 0.5)
                    {
                        float metal_m = smoothstep(0.10, 0.78, b2.r);
                        float mirror_m = smoothstep(0.84, 0.96, b2.r);
                        float r_satin = mix(0.64, 0.28, metal_m) + (1.0 - cavity) * 0.30 + grit;
                        float r_mirror = clamp(min(base_mr, 0.08), 0.04, 0.14);
                        roughness = clamp(mix(r_satin, r_mirror, mirror_m), 0.04, 0.88);
                    }
                    else
                    {
                        roughness = clamp(0.76 + (1.0 - cavity) * 0.18 + grit, 0.58, 0.96);
                    }
                }
                else
                {
                    roughness = base_mr;
                }
            }
#ifdef PT_NATIVE
            pt_mdl_rough_raw = float(share_byte(roughness)) * (1.0 / 255.0);
            pt_mdl_authored = has_orm;
            pt_mdl_has_key = index < GUIDES_MATERIAL_AUTHORED;
            pt_mdl_gz_key = pt_mdl_has_key ? (GUIDES_MATERIAL_MARK | index | (has_orm ? GUIDES_MATERIAL_AUTHORED : 0u)) : 0u;
#else
            guides = guide_words(shaded, true, roughness, -1.0);
            if (index < GUIDES_MATERIAL_AUTHORED)
                guides.z |= GUIDES_MATERIAL_MARK | index |
                    ((has_orm || (tire_split && !MATERIAL_PT)) ? GUIDES_MATERIAL_AUTHORED : 0u);
#endif
        }
    }
    else
    {
        if (has_orm)
            orm_tex = texture(orm_map, uv);
        if ((flags & MATERIAL_FLAG_INPUTS) != 0u)
        {
#ifndef PT_NATIVE
            inputs = input_words(false);
#endif
            vec3 shaded = interpolated_normal();
            // (its roughness: its .orm.png's, authored, else its shader's data's, lt/material.glsl's model_roughness;
            // none where the draw has no material)
            float roughness = index != 0u && (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) == EVAL_CLASS_MODEL ?
                model_roughness(HIT_EVALS + (index - 1u) * 32u) : -1.0;
            if (has_normal)
            {
                shaded = model_mapped_normal(shaded, uv);
                if (has_synth_pbr)
                {
                    vec3 to_cam = world_block.grid0.xyz - world_position;
                    vec3 V = to_cam * inversesqrt(max(dot(to_cam, to_cam), 1.0e-12));
                    vec3 face_n = interpolated_normal();
                    float ndv = dot(face_n, V);
                    float sdv = dot(shaded, V);
                    if (sdv < 0.08 && ndv > 0.0)
                        shaded = normalize(shaded + V * (0.08 - sdv) + face_n * 0.05);
                }
            }
#ifndef PT_NATIVE
            if (MATERIAL_PT)
                inputs.y = (inputs.y & 0xFFFFu) | pt_toksvig_word(shaded);
#else
            pt_mdl_shaded = (flags & MATERIAL_FLAG_PER_PIXEL) != 0u ? shaded : pt_mdl_face;
            pt_mdl_toksvig_a2 = pt_toksvig_add_a2(shaded);
#endif
            if (has_orm)
                roughness = orm_tex.g;
#ifdef PT_NATIVE
            pt_mdl_rough_raw = float(roughness >= 0.0 ? share_byte(roughness) : GUIDES_ROUGHNESS_NONE) * (1.0 / 255.0);
            pt_mdl_authored = has_orm;
            pt_mdl_has_key = index != 0u && index < GUIDES_MATERIAL_AUTHORED &&
                (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) == EVAL_CLASS_MODEL;
            pt_mdl_gz_key = pt_mdl_has_key ? (GUIDES_MATERIAL_MARK | index | (has_orm ? GUIDES_MATERIAL_AUTHORED : 0u)) : 0u;
#else
            guides = guide_words(shaded, (flags & MATERIAL_FLAG_PER_PIXEL) != 0u, roughness, -1.0);
            // (its material, the draw's own: the light pass's vis finds a moving object's instance as last drawn, and
            // the first-person weapon's not at all, so its reflection's material comes from here: lt2_reflect_pixel.glsl)
            if (index != 0u && index < GUIDES_MATERIAL_AUTHORED &&
                (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
                guides.z |= GUIDES_MATERIAL_MARK | index |
                    (has_orm ? GUIDES_MATERIAL_AUTHORED : 0u);
#endif
        }
        if (index == 0u || (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) != EVAL_CLASS_MODEL)
        {
#ifdef PT_NATIVE
            if ((flags & MATERIAL_FLAG_INPUTS) != 0u)
                pt_native_pack_outputs(pt_mdl_face, pt_mdl_shaded, pt_mdl_rough_raw, vec3(0.0), vec3(0.0),
                    uint(int(draw.world_ao.z)), pt_mdl_gz_key, draw.world_ao.w != 0.0, false, pt_mdl_toksvig_a2, motion_word());
#endif
            return;
        }
        b0 = texture(stage0, uv);
        b1 = texture(stage1, projected(t1) * draw.texture_scale[1].xy);
        b2 = texture(stage2, projected(t2) * draw.texture_scale[2].xy);
    }
    uint bits = table.words[HIT_EVALS + (index - 1u) * 32u + 1u];
#ifdef CHECK
    vec4 cube = texture(stage3, t3.xyz);
#else
    vec4 cube = vec4(0.0);
#endif
    vec4 classic, fogged;
    vec4 m_fog = (MATERIAL_NO_FOG
#ifdef CHECK
        && false
#endif
        ) ? vec4(0.0) : model_fog();
    Material m = material_model_at(HIT_EVALS + (index - 1u) * 32u, bits, b0, b1, b2, cube, clamp(d0, 0.0, 1.0),
        clamp(d1, 0.0, 1.0), draw.ps_c0[1].rgb, draw.ps_c0[2].rgb, draw.ps_c0[5].rgb, draw.ps_c1[5].rgb,
        draw.ps_final_c0, m_fog, classic, fogged);
#ifdef PT_NATIVE
    vec3 raw_model_diffuse = m.diffuse;
#endif
    if (MATERIAL_PT && has_synth_pbr)
        material_pt_apply_synth_pbr(orm_tex, m);
    else if (MATERIAL_PT && has_orm)
        material_pt_apply_orm(orm_tex, m);
    float spec_mask = m.mask;
    if (has_relief)
    {
        float mirror_keep = smoothstep(0.84, 0.96, b2.r);
        float cav = mix(cavity, 1.0, mirror_keep);
        m.diffuse *= cav;
        m.specular *= mix(1.0, cav, 0.65);
        m.grazing *= mix(1.0, cav, 0.65);
        float d_luma = dot(max(b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
        float detail_mod = mix(clamp(0.84 + 0.32 * d_luma, 0.72, 1.16), 1.0, mirror_keep);
        spec_mask *= mix(1.0, cav, 0.70) * detail_mod;
        if (pom_depth >= 0.015)
        {
            m.specular = max(m.specular, vec3(0.028 * cavity));
            m.grazing = max(m.grazing, vec3(0.35 * cavity));
        }
    }
    if (MATERIAL_PT && has_synth_pbr)
        spec_mask = clamp(mix(0.20, 1.0, smoothstep(0.0, 0.35, orm_tex.b)) *
            mix(1.0, clamp(orm_tex.r, 0.0, 1.0), 0.50), 0.0, 1.0);
    else if (MATERIAL_PT && has_orm)
        spec_mask = clamp(max(spec_mask, clamp(orm_tex.b * 2.0, 0.0, 1.0)) *
            mix(1.0, clamp(orm_tex.r, 0.0, 1.0), 0.50), 0.0, 1.0);
    // (the specular albedo the draw's own v1, classic's exactly: its vertex program's lerp(parallel, perpendicular,
    // N.V) of the shader's tints and brightnesses by the object's reflection tint (object_lights.c's
    // build_distant_lights: the ground's diffuse texel and the lightmap's under the object, averaged over its
    // samples and eased) and its distance fade (reflection_fraction), rasterizer_xbox_models.c's constants. The
    // reflection it multiplies is classic's cube term (the anchor, lt2_reflect_pixel.glsl), so the tint is classic's
    // stand-in for the light no more than classic's own is)
    diffuse_albedo = vec4(m.diffuse, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
    specular_albedo = vec4(m.specular, clamp(spec_mask, 0.0, 1.0));
    emission = vec4(m.emission, 1.0);
#ifdef PT_NATIVE
    if ((flags & MATERIAL_FLAG_INPUTS) != 0u)
    {
        uint pt_flags = floatBitsToUint(draw.model_lights[0].w);
        uint sc_fam = (pt_flags >> 16u) & 15u;
        int sc_prof = int((pt_flags >> 20u) & 15u);
        uint owner_u = uint(int(draw.world_ao.z));
        bool is_fp = (owner_u & 0xFFFFu) == 65535u;
        if (sc_fam == 1u)
        {
            float px = max(length(dFdx(world_position)), length(dFdy(world_position)));
            vec4 gplane = draw.model_lights[1];
            float ground_h = world_position.z - (dot(gplane.xy, world_position.xy) + gplane.z);
            vec3 rock_diff, rock_n, rock_f0, rock_f90;
            float rock_r;
            scenery_rock_eval(2, world_position, pt_mdl_face, world_block.grid0.xyz,
                max(raw_model_diffuse, vec3(0.0)), px, ground_h, sc_prof,
                rock_diff, rock_n, rock_r, rock_f0, rock_f90);
            diffuse_albedo = vec4(rock_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
            pt_native_pack_outputs(pt_mdl_face, rock_n, rock_r, rock_f0, rock_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false, 0.0, motion_word());
        }
        else if (sc_fam == 2u)
        {
            vec4 sg_orm = has_orm ? orm_tex : vec4(1.0, 0.47, 0.0, 0.0);
            vec3 fp_diff, fp_em, fp_n, fp_f0, fp_f90;
            float fp_r;
            fpw_apply_shotgun(uv, b0, b2, sg_orm, pt_mdl_face, pt_mdl_shaded, world_position,
                fp_diff, fp_em, fp_n, fp_r, fp_f0, fp_f90);
            diffuse_albedo = vec4(fp_diff, any(greaterThan(fp_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(fp_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, fp_n, fp_r, fp_f0, fp_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(fp_n), motion_word());
        }
        else if (sc_fam == 3u && is_fp)
        {
            vec3 soft_b0 = textureLod(stage0, uv, 2.35).rgb;
            vec4 pi_orm = has_orm ? orm_tex : vec4(1.0, 0.52, 0.0, 0.0);
            vec3 fp_diff, fp_em, fp_n, fp_f0, fp_f90;
            float fp_r;
            fpw_apply_pistol(sc_prof == 1, uv, b0, soft_b0, pi_orm, pt_mdl_face, pt_mdl_shaded, world_position,
                fp_diff, fp_em, fp_n, fp_r, fp_f0, fp_f90);
            diffuse_albedo = vec4(fp_diff, any(greaterThan(fp_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(fp_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, fp_n, fp_r, fp_f0, fp_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(fp_n), motion_word());
        }
        else if (sc_fam == 4u && is_fp)
        {
            vec3 soft_b0 = textureLod(stage0, uv, 2.0).rgb;
            vec3 fp_diff, fp_n, fp_f0, fp_f90;
            float fp_r;
            fpw_apply_glove_rubber(uv, b0, soft_b0, raw_model_diffuse, pt_mdl_face, world_position,
                fp_diff, fp_n, fp_r, fp_f0, fp_f90);
            diffuse_albedo = vec4(fp_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
            pt_native_pack_outputs(pt_mdl_face, fp_n, fp_r, fp_f0, fp_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(fp_n), motion_word());
        }
        else if (sc_fam == 6u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            vec3 dnx = dFdx(pt_mdl_face), dny = dFdy(pt_mdl_face);
            vec3 grad_u, grad_v;
            fpw_frag_tangent_grads(pt_mdl_face, dpx, dpy, dux, duy, grad_u, grad_v);
            float curv_studio = fpw_frag_curv_studio(dpx, dpy, dnx, dny);
            float fg_wear = (!has_synth_pbr && has_orm) ? orm_tex.b : 0.0;
            vec3 fg_diff, fg_n, fg_f0, fg_f90;
            float fg_r;
            fpw_apply_frag_grenade(sc_prof, uv, max(raw_model_diffuse, vec3(0.0)), fg_wear,
                pt_mdl_face, grad_u, grad_v, curv_studio,
                fg_diff, fg_n, fg_r, fg_f0, fg_f90);
            diffuse_albedo = vec4(fg_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
            pt_native_pack_outputs(pt_mdl_face, fg_n, fg_r, fg_f0, fg_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(fg_n), motion_word());
        }
        else if (sc_fam == 8u)
        {
            float px = max(length(dFdx(world_position)), length(dFdy(world_position)));
            vec3 fl_diff, fl_n, fl_f0, fl_f90;
            float fl_r;
            flora_bark_eval(2, sc_prof, world_position, pt_mdl_face, pt_mdl_shaded,
                world_block.grid0.xyz, max(raw_model_diffuse, vec3(0.0)), px,
                fl_diff, fl_n, fl_r, fl_f0, fl_f90);
            diffuse_albedo = vec4(fl_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
            pt_native_pack_outputs(pt_mdl_face, fl_n, fl_r, fl_f0, fl_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false, 0.0, motion_word());
        }
        else if (sc_fam == 9u)
        {
            float px = max(length(dFdx(world_position)), length(dFdy(world_position)));
            vec3 fl_diff, fl_n, fl_f0, fl_f90;
            float fl_r, fl_tr;
            flora_leaf_eval(2, sc_prof, world_position, pt_mdl_face, pt_mdl_shaded,
                world_block.grid0.xyz, max(raw_model_diffuse, vec3(0.0)), px,
                fl_diff, fl_n, fl_r, fl_f0, fl_f90, fl_tr);
            diffuse_albedo = vec4(fl_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
            pt_native_pack_outputs(pt_mdl_face, fl_n, fl_r, fl_f0, fl_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, fl_tr > 0.05, 0.0, motion_word());
        }
        else if (sc_fam == 10u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            vec3 grad_u, grad_v;
            fpl_tangent_grads(pt_mdl_face, dpx, dpy, dux, duy, grad_u, grad_v);
            float rl_ao = (!has_synth_pbr && has_orm) ? orm_tex.r : 1.0;
            vec3 rl_diff, rl_em, rl_n, rl_f0, rl_f90;
            float rl_r;
            fpl_apply_launcher(sc_prof, uv, dux, duy, b0.rgb, rl_ao, m.emission,
                pt_mdl_face, grad_u, grad_v, 1,
                rl_diff, rl_em, rl_n, rl_r, rl_f0, rl_f90);
            diffuse_albedo = vec4(rl_diff, any(greaterThan(rl_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(rl_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, rl_n, rl_r, rl_f0, rl_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(rl_n), motion_word());
        }
        else if (sc_fam == 11u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            float px = max(length(dpx), length(dpy));
            vec3 wh_T, wh_B;
            wh_tangent_from_derivs(pt_mdl_face, dpx, dpy, dux, duy, wh_T, wh_B);
            vec3 wh_diff, wh_em, wh_n, wh_f0, wh_f90;
            float wh_r;
            warthog_pbr_eval_ex(sc_prof, vec3(0.0), false, mat3(1.0), uv,
                pt_mdl_face, pt_mdl_shaded, wh_T, wh_B,
                max(raw_model_diffuse, vec3(0.0)), pt_mdl_rough_raw,
                m.specular, m.grazing, m.emission, b2.r, b2.b, px,
                wh_diff, wh_n, wh_r, wh_f0, wh_f90, wh_em);
            diffuse_albedo = vec4(wh_diff, any(greaterThan(wh_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(wh_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, wh_n, wh_r, wh_f0, wh_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(wh_n), motion_word());
        }
        else if (sc_fam == 12u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            vec3 pel_t, pel_b;
            pelican_tangent_frame(pt_mdl_face, dpx, dpy, dux, duy, pel_t, pel_b);
            float pel_ao = (!has_synth_pbr && has_orm) ? orm_tex.r : 1.0;
            vec3 pel_diff, pel_em, pel_n, pel_f0, pel_f90;
            float pel_r;
            pelican_pbr_eval(sc_prof, false, vec3(0.0), vec3(0.0), mat3(1.0),
                pt_mdl_face, pel_t, pel_b, uv, abs(dux) + abs(duy),
                max(length(dpx), length(dpy)), max(raw_model_diffuse, vec3(0.0)),
                b2.rgb, pel_ao, m.emission, 2,
                pel_diff, pel_em, pel_n, pel_r, pel_f0, pel_f90);
            diffuse_albedo = vec4(pel_diff, any(greaterThan(pel_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(pel_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, pel_n, pel_r, pel_f0, pel_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(pel_n), motion_word());
        }
        else if (sc_fam == 13u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            vec3 dnx = dFdx(pt_mdl_face), dny = dFdy(pt_mdl_face);
            vec3 sc_T, sc_B;
            scorpion_tangent_basis(pt_mdl_face, dpx, dpy, dux, duy, sc_T, sc_B);
            float sc_bevel = scorpion_edge_bevel(dpx, dpy, dnx, dny, pt_mdl_face, pt_mdl_face);
            vec3 sc_diff, sc_em, sc_n, sc_f0, sc_f90;
            float sc_r;
            scorpion_pbr_eval(2, sc_prof, false, world_position, pt_mdl_face, mat3(1.0),
                pt_mdl_face, sc_T, sc_B, uv, b0.rgb, b2.rgb, m.emission, sc_bevel,
                sc_diff, sc_em, sc_n, sc_r, sc_f0, sc_f90);
            diffuse_albedo = vec4(sc_diff, any(greaterThan(sc_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(sc_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, sc_n, sc_r, sc_f0, sc_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(sc_n), motion_word());
        }
        else if (sc_fam == 14u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            vec3 grad_u, grad_v;
            jackal_tangent_grads(pt_mdl_face, dpx, dpy, dux, duy, grad_u, grad_v);
            vec3 jk_diff, jk_em, jk_n, jk_f0, jk_f90;
            float jk_r;
            jackal_pbr_eval(sc_prof, 2, uv, dux, duy, b0.rgb, b2.rgb, m.emission,
                pt_mdl_face, pt_mdl_shaded, grad_u, grad_v,
                jk_diff, jk_em, jk_n, jk_r, jk_f0, jk_f90);
            diffuse_albedo = vec4(jk_diff, any(greaterThan(jk_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(jk_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, jk_n, jk_r, jk_f0, jk_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(jk_n), motion_word());
        }
        else if (sc_fam == 15u && sc_prof >= GHOST_PROFILE_BASE)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            vec3 gh_T, gh_B;
            ghost_tangent_basis(pt_mdl_face, dpx, dpy, dux, duy, gh_T, gh_B);
            vec3 gh_V = normalize(world_block.grid0.xyz - world_position);
            vec3 gh_diff, gh_em, gh_n, gh_f0, gh_f90;
            float gh_r;
            ghost_pbr_eval(2, sc_prof, uv, dux, duy, b0.rgb, b2.rgb, m.emission,
                pt_mdl_face, pt_mdl_shaded, gh_V, gh_T, gh_B,
                gh_diff, gh_em, gh_n, gh_r, gh_f0, gh_f90);
            diffuse_albedo = vec4(gh_diff, any(greaterThan(gh_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(gh_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, gh_n, gh_r, gh_f0, gh_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(gh_n), motion_word());
        }
        else if (sc_fam == 15u)
        {
            vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
            vec2 dux = dFdx(uv), duy = dFdy(uv);
            float px = max(length(dpx), length(dpy));
            vec3 grad_u, grad_v;
            cov_tangent_grads(pt_mdl_face, dpx, dpy, dux, duy, grad_u, grad_v);
            vec3 cov_diff, cov_em, cov_n, cov_f0, cov_f90;
            float cov_r;
            cov_scenery_pbr_eval(2, sc_prof, world_position, world_position, false,
                uv, dux, duy, max(raw_model_diffuse, vec3(0.0)), m.emission,
                pt_mdl_face, pt_mdl_shaded, world_block.grid0.xyz, grad_u, grad_v, px,
                cov_diff, cov_em, cov_n, cov_r, cov_f0, cov_f90);
            diffuse_albedo = vec4(cov_diff, any(greaterThan(cov_em, vec3(0.0))) ? 1.0 : 0.75);
            emission = vec4(cov_em, 1.0);
            pt_native_pack_outputs(pt_mdl_face, cov_n, cov_r, cov_f0, cov_f90,
                owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, false,
                pt_toksvig_add_a2(cov_n), motion_word());
        }
        else
        {
        uint mat_idx = index - 1u;
        uint ev_at = HIT_EVALS + mat_idx * 32u;
        float curated_r = draw.model_lights[0].x;
        float curated_refl = draw.model_lights[0].y;
        uint mat_set = floatBitsToUint(draw.model_lights[0].z);
        float smask = clamp(spec_mask, 0.0, 1.0);
        vec3 f0, f90;
        pt_apply_reflectance(has_synth_pbr ? -1.0 : curated_refl, m.specular,
            pt_mdl_has_key ? m.grazing : pt_default_grazing(m.specular),
            vec3(-1.0), pt_mdl_has_key ? smask : -1.0, f0, f90);

        float cube_r = 0.0;
        bool has_refl = max(uintBitsToFloat(table.words[ev_at + 24u]), uintBitsToFloat(table.words[ev_at + 25u])) > 0.0;
        uint cube = table.words[ev_at + 8u];
        if (cube > 0u && cube < HIT_TEXTURES)
            cube_r = uintBitsToFloat(pt_cubes.words[cube]);

        float final_r = pt_mdl_rough_raw;
        if (has_synth_pbr)
        {
            final_r = clamp(orm_tex.g, 0.06, 0.95);
        }
        else if (pt_mdl_authored && pt_mdl_has_key)
        {
            float base_r = cube_r > 0.0 ? clamp(cube_r * 0.50, 0.06, 0.24) : 0.12;
            float r_orm = min(final_r * 2.0, 1.0);
            final_r = clamp(sqrt(base_r * base_r + r_orm * r_orm * 0.55), 0.06, 0.95);
            if (curated_r >= 0.0)
                final_r = clamp(curated_r + (final_r - 0.42) * 0.45, max(curated_r * 0.72, 0.06), 0.95);
        }
        else if (final_r > 0.002 && final_r < 0.998)
        {
            if (curated_r >= 0.0)
            {
                if (has_refl)
                {
                    float delta = final_r - 0.28;
                    float scale = mix(1.0, 0.45, smoothstep(0.45, 0.80, curated_r));
                    float satin_r = clamp(curated_r + delta * scale, max(curated_r * 0.78, 0.08), 0.92);
                    float mirror_w = smoothstep(0.22, 0.10, final_r);
                    final_r = mix(satin_r, clamp(final_r, 0.04, satin_r), mirror_w);
                }
                else
                    final_r = clamp(curated_r + (final_r - 0.76), max(curated_r * 0.82, 0.08), 0.96);
            }
        }
        else
        {
            if (final_r == 0.0 && cube_r > 0.0)
                final_r = cube_r;
            final_r = clamp(curated_r >= 0.0 ? curated_r : final_r, 0.0, 1.0);
        }

        if (!has_synth_pbr && cube > 0u && cube < HIT_TEXTURES)
        {
            vec4 ct = unpackUnorm4x8(pt_cubes.words[HIT_TEXTURES + cube]);
            if (ct.a > 0.0)
            {
                vec3 refl = max(f0, f90);
                float r_mx = max(refl.r, max(refl.g, refl.b));
                float r_mn = min(refl.r, min(refl.g, refl.b));
                float existing_sat = r_mx > 1.0e-4 ? (r_mx - r_mn) / r_mx : 0.0;
                float tint_w = ct.a * (1.0 - smoothstep(0.15, 0.45, existing_sat));
                f0 *= mix(vec3(1.0), ct.rgb, tint_w * 0.65);
                f90 *= mix(vec3(1.0), ct.rgb, tint_w * 0.50);
            }
        }

        if ((mat_set & PT_MAT_SPECULAR_TINT_BIT) != 0u)
        {
            vec3 curated_tint = vec3(float((mat_set >> 10u) & 127u), float((mat_set >> 17u) & 127u),
                float((mat_set >> 24u) & 127u)) * (1.0 / 127.0);
            float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(curated_refl, 0.90));
            f0 = clamp(curated_tint * m_f0, vec3(0.0), vec3(1.0));
            f90 = mix(vec3(1.0), curated_tint, 0.30);
        }

        if (!has_synth_pbr && pt_mdl_has_key && smask > 0.80)
        {
            float f0_mx = max(f0.r, max(f0.g, f0.b));
            float f0_mn = min(f0.r, min(f0.g, f0.b));
            float f0_sat = f0_mx > 1.0e-4 ? (f0_mx - f0_mn) / f0_mx : 0.0;
            if (f0_sat < 0.20)
            {
                vec3 base_albedo = m.diffuse;
                float a_mx = max(base_albedo.r, max(base_albedo.g, base_albedo.b));
                float a_mn = min(base_albedo.r, min(base_albedo.g, base_albedo.b));
                float a_sat = a_mx > 1.0e-4 ? (a_mx - a_mn) / a_mx : 0.0;
                if (a_sat > 0.12)
                {
                    float w_metal = smoothstep(0.80, 0.92, smask) * smoothstep(0.12, 0.35, a_sat) *
                        (1.0 - smoothstep(0.08, 0.20, f0_sat));
                    vec3 hue = base_albedo / a_mx;
                    float f0_mag = max(f0_mx, mix(f0_mx, 0.86, smoothstep(0.14, 0.06, final_r) * w_metal));
                    f0 = mix(f0, hue * f0_mag, w_metal);
                    f90 = mix(f90, mix(vec3(1.0), hue, 0.35), w_metal);
                }
            }
        }

        uint mat_at = HIT_MATERIALS + (mat_idx << 4);
        bool is_foliage = mat_idx < 4096u && table.words[mat_at + 1u] == 4u && (table.words[mat_at + 2u] & 3u) == 3u;
        pt_native_pack_outputs(pt_mdl_face, pt_mdl_shaded, final_r, f0, f90,
            owner_u, pt_mdl_gz_key, draw.world_ao.w != 0.0, is_foliage,
            pt_mdl_toksvig_a2, motion_word());
        }
    }
#else
    if ((flags & MATERIAL_FLAG_INPUTS) != 0u)
        pt_material_guide(index, m.specular, m.grazing);
#endif
    if (!MATERIAL_NO_FOG)
    {
        fog = fogged;
        // (with lt2, a model's still light as classic lights it, in the fog's place, which lt2 reads not as fog: the
        // compose's, lt/compose.frag, with lt2_final's share the other objects leave)
        if ((flags & MATERIAL_FLAG_INPUTS) != 0u && index < GUIDES_MATERIAL_AUTHORED)
            fog = model_still_light();
    }
#ifdef CHECK
    check = classic;
    // (HALO_LT_MATERIAL_CHECK: the reflection's tint and strength a ray's hit derives from the record, material_model's
    // v1, lerp(parallel, perpendicular, f) with f = N.V by the eye's direction, against the draw's own v1 (its
    // vertex program's, which also holds the object's reflection tint and distance fade, a hit's not): their largest
    // channel's difference in the class's green, xgpu_vulkan_stream.c's report)
    if ((flags & MATERIAL_FLAG_CUBE) != 0u)
    {
        uint at = HIT_EVALS + (index - 1u) * 32u;
        float f = reg(dot(interpolated_normal(), normalize(world_block.grid0.xyz - world_position)));
        vec4 perpendicular = vec4(eval_color(table.words[at + 22u]).rgb, uintBitsToFloat(table.words[at + 24u]));
        vec4 parallel = vec4(eval_color(table.words[at + 23u]).rgb, uintBitsToFloat(table.words[at + 25u]));
        vec4 apart = abs(clamp(mix(parallel, perpendicular, f), 0.0, 1.0) - clamp(d1, 0.0, 1.0));
        klass.g = max(max(apart.r, apart.g), max(apart.b, apart.a));
    }
#endif
}
#else
// Precision-safe integer 3D hash for world-space micro-detail (no sin() drift at large canyon coordinates).
float env_rock_hash(ivec3 c)
{
    uvec3 q = uvec3(c) * uvec3(1597334677u, 3812015801u, 2798796415u);
    uint h = (q.x ^ q.y ^ q.z) * 1597334677u;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Smooth 3D value noise with analytical spatial gradient: returns vec4(val in [-1, 1], dval/dp).
vec4 env_rock_noise3(vec3 p)
{
    vec3 pi = floor(p);
    ivec3 i = ivec3(pi);
    vec3 f = p - pi;
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec3 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float n000 = env_rock_hash(i + ivec3(0, 0, 0));
    float n100 = env_rock_hash(i + ivec3(1, 0, 0));
    float n010 = env_rock_hash(i + ivec3(0, 1, 0));
    float n110 = env_rock_hash(i + ivec3(1, 1, 0));
    float n001 = env_rock_hash(i + ivec3(0, 0, 1));
    float n101 = env_rock_hash(i + ivec3(1, 0, 1));
    float n011 = env_rock_hash(i + ivec3(0, 1, 1));
    float n111 = env_rock_hash(i + ivec3(1, 1, 1));
    float k0 = n000;
    float k1 = n100 - n000;
    float k2 = n010 - n000;
    float k3 = n001 - n000;
    float k4 = n000 - n100 - n010 + n110;
    float k5 = n000 - n010 - n001 + n011;
    float k6 = n000 - n100 - n001 + n101;
    float k7 = -n000 + n100 + n010 - n110 + n001 - n101 - n011 + n111;
    float val = k0 + k1 * u.x + k2 * u.y + k3 * u.z +
        k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x + k7 * u.x * u.y * u.z;
    vec3 grad = du * vec3(
        k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z,
        k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x,
        k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return vec4(val * 2.0 - 1.0, grad * 2.0);
}

void main()
{
    diffuse_albedo = vec4(0.0);
    specular_albedo = vec4(0.0);
    emission = vec4(0.0);
    fog = vec4(0.0);
    inputs = uvec4(0u);
    guides = uvec4(0u);
    check = vec4(0.0);
    klass = vec4(0.0);
    uint index = uint(draw.material.x + 0.5);
    if (index == 0u)
        return;
    uint material = index - 1u, frame_at = uint(draw.material.y + 0.5);
    uint at = HIT_EVALS + material * 32u;
    Coords c;
    vec2 base = projected(t0);
    vec2 bump_scale = vec2(uintBitsToFloat(table.words[at + 16u]), uintBitsToFloat(table.words[at + 17u]));
    float illumination_scale = uintBitsToFloat(table.words[at + 18u]);
    c.st[COORD_BASE] = base * draw.texture_scale[0].xy;
    c.st[COORD_PRIMARY] = projected(t1) * draw.texture_scale[1].xy;
    c.st[COORD_SECONDARY] = projected(t2) * draw.texture_scale[2].xy;
    c.st[COORD_MICRO] = projected(t3) * draw.texture_scale[3].xy;
    c.st[COORD_BUMP] = base * bump_scale;
    c.st[COORD_ILLUMINATION] = base * illumination_scale;
    for (int k = 0; k < 6; k++)
    {
        c.dx[k] = dFdx(c.st[k]);
        c.dy[k] = dFdy(c.st[k]);
    }
    vec3 dpx = dFdx(world_position), dpy = dFdy(world_position);
    // the inputs and guides as the lightmap pass's twin's: its shaded normal the bump map's filtered mean in the
    // surface's frame, as it is, and its roughness with the bump's spread within the pixel (Toksvig's) in
    vec4 bump_texel;
    vec3 env_surface = normalize(world_normal.xyz);
    vec3 env_shaded = env_surface;
    uint env_bits = table.words[at + 1u];
    float env_bump_var = 0.0;
#ifndef PT_NATIVE
    inputs = input_words(true);
    bool is_terrain_pbr = false;
    bool is_cliff_pbr = false;
#else
    float pt_env_rough_raw = 1.0;
    float pt_env_toksvig_a2 = 0.0;
    uint sc_flags = floatBitsToUint(draw.model_lights[0].w);
    uint sc_fam = (sc_flags >> 16u) & 15u;
    bool is_terrain_pbr = (sc_fam == PT_MAT_SCENERY_FAMILY_TERRAIN) && (env_surface.z > 0.45);
    bool is_cliff_pbr = (sc_fam == PT_MAT_SCENERY_FAMILY_CLIFF);
#endif
    klass = vec4(0.25, 0.0, 0.0, 0.0);
    {
        bump_texel = texture(bump_map, c.st[COORD_BUMP]);
        vec3 bump = 2.0 * bump_texel.rgb - vec3(1.0);
#ifndef OPAQUE
        // (the lightmap pass's alpha test, as its twin's: the bump map's alpha, its final combiner's G, greater
        // than its reference 0x7F: rasterizer_xbox_environment.c)
        if ((env_bits & EVAL_ALPHA_TESTED) != 0u && !alpha_passes(5u, bump_texel.a, 127.0))
            discard;
#endif
        // (a filtered mean of length 0 has no direction: by symmetry the surface's own)
        vec3 mean = world_tangent * bump.x + world_binormal * bump.y + env_surface * bump.z;
        env_shaded = dot(mean, mean) > 0.0 ? normalize(mean) : env_surface;
        if (MATERIAL_PT && ((env_bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u || dot(mean, mean) < 1.0e-8))
            env_shaded = env_surface;
        env_bump_var = (env_bits & (EVAL_DYNAMIC_MIRROR | EVAL_BUMP_IS_SPECULAR_MASK)) != 0u
            ? 0.0 : bump_variance(bump_texel);
        // (its roughness from its shader's own data, the bump's spread in: lt/material.glsl's environment_roughness,
        // the value a ray's hit of it takes too)
        float env_r = environment_roughness(at, env_bits, bump_texel);
#ifdef PT_NATIVE
        pt_env_rough_raw = float(share_byte(env_r)) * (1.0 / 255.0);
        pt_env_toksvig_a2 = pt_toksvig_add_a2(env_shaded);
#else
        guides = guide_words(env_shaded, true, env_r, -1.0);
        if (MATERIAL_PT)
        {
            float env_add_a2 = pt_toksvig_add_a2(env_shaded);
            if ((env_bits & (EVAL_REFLECTION | EVAL_DYNAMIC_MIRROR | EVAL_BUMP_IS_SPECULAR_MASK)) == 0u &&
                !(uintBitsToFloat(table.words[at + 24u]) > 0.0))
                env_add_a2 += 2.0 * env_bump_var;
            inputs.y = (inputs.y & 0xFFFFu) | pt_toksvig_pack(env_add_a2);
        }
#endif
    }
    mat3 tbn = mat3(normalize(world_tangent), normalize(world_binormal), env_surface);
    // (the view's axis: the reflection pass's, the camera's forward)
    Material m = material_environment_at(material, c, tbn, normalize(draw.material_view.xyz), frame_at);
    if (!m.known)
        return;
    if (MATERIAL_PT)
    {
        uint bits = table.words[at + 1u];
        // Preserve authored internal lamp texture & self-illumination pattern (lens ribs, diffuser
        // grain, dark metal bezel) on radiosity-emitting panels instead of outputting a flat uniform
        // HDR rectangle that posterizes into solid yellow/white islands.
        vec3 rad = uintBitsToFloat(uvec3(table.words[at + 28u], table.words[at + 29u], table.words[at + 30u]));
        if (any(greaterThan(rad, vec3(0.0))))
        {
            uint frame = frame_at + material * 8u;
            float tex_g = clamp(dot(m.texture_result, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
            float si_peak = max(m.illumination.r, max(m.illumination.g, m.illumination.b));
            bool has_si = (bits & EVAL_SELF_ILLUMINATION) != 0u &&
                any(greaterThan(
                    eval_color(table.words[frame + 3u]).rgb +
                    eval_color(table.words[frame + 4u]).rgb +
                    eval_color(table.words[at + 20u]).rgb +
                    eval_color(table.words[at + 21u]).rgb, vec3(1.0e-3)));
            float pat = has_si
                ? pow(clamp(si_peak * mix(0.25, 1.18, tex_g), 0.0, 1.25), 1.45)
                : mix(0.10, 1.18, pow(tex_g, 1.35));
            vec3 tex_tint = tex_g > 1.0e-3
                ? mix(vec3(1.0), clamp(m.texture_result / tex_g, 0.55, 1.35), 0.35)
                : vec3(1.0);
            m.emission = max(rad, vec3(0.0)) * pat * tex_tint;
        }
        // Subtle Nyquist-filtered world-space micro-rock detail strictly on matte, non-reflective,
        // low-texel-density environment surfaces (e.g. stretched b40 canyon cliff walls) at close-to-medium
        // range, breaking up blurry 2001 pixels without altering Halo's colors or metal panels.
        if (!is_terrain_pbr && !is_cliff_pbr &&
            (bits & (EVAL_REFLECTION | EVAL_DYNAMIC_MIRROR | EVAL_SELF_ILLUMINATION | EVAL_ALPHA_TESTED)) == 0u &&
            !(uintBitsToFloat(table.words[at + 24u]) > 0.0) && m.roughness >= 0.85)
        {
            vec3 to_cam = world_block.grid0.xyz - world_position;
            float cam_dist = length(to_cam);
            float dist_fade = 1.0 - smoothstep(10.0, 28.0, cam_dist);
            if (dist_fade > 0.001)
            {
                vec2 base_sz = vec2(textureSize(stage0, 0));
                vec2 dtx = c.dx[COORD_BASE] * base_sz;
                vec2 dty = c.dy[COORD_BASE] * base_sz;
                float wp_px = sqrt(max(0.5 * (dot(dpx, dpx) + dot(dpy, dpy)), 1.0e-12));
                float tx_px = sqrt(max(0.5 * (dot(dtx, dtx) + dot(dty, dty)), 1.0e-12));
                float texel_wu = wp_px / tx_px;
                float stretch_w = smoothstep(0.018, 0.055, texel_wu);
                float diff_lum = dot(max(m.diffuse, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
                float snow_damp = 1.0 - 0.75 * smoothstep(0.65, 0.90, env_surface.z) * smoothstep(0.35, 0.65, diff_lum);
                float rock_w = dist_fade * stretch_w * snow_damp;
                if (rock_w > 0.001)
                {
                    float aa1 = 1.0 - smoothstep(0.10, 0.28, wp_px * 3.0);
                    float aa2 = 1.0 - smoothstep(0.08, 0.20, wp_px * 7.5);
                    vec4 n1 = aa1 > 0.001 ? env_rock_noise3(world_position * vec3(2.2, 2.2, 3.6)) : vec4(0.0);
                    vec4 n2 = aa2 > 0.001 ? env_rock_noise3(world_position * 7.5) : vec4(0.0);
                    vec3 g_world = n1.yzw * (0.18 * aa1) + n2.yzw * (0.12 * aa2);
                    vec3 g_tan = g_world - env_shaded * dot(g_world, env_shaded);
                    vec3 shaded_rock = normalize(env_shaded - g_tan * rock_w);
                    vec3 V = to_cam / max(cam_dist, 1.0e-6);
                    if (dot(shaded_rock, env_surface) < 0.35)
                        shaded_rock = normalize(mix(env_surface, shaded_rock, 0.5));
                    float sdv = dot(shaded_rock, V);
                    if (sdv < 0.08 && dot(env_surface, V) > 0.0)
                        shaded_rock = normalize(shaded_rock + V * (0.08 - sdv) + env_surface * 0.05);
#ifdef PT_NATIVE
                    env_shaded = shaded_rock;
#else
                    guides.x = octahedral(shaded_rock);
#endif
                    float grain = n1.x * (0.095 * aa1) + n2.x * (0.065 * aa2);
                    m.diffuse = clamp(m.diffuse * (1.0 + grain * rock_w), vec3(0.0), vec3(1.0));
                }
            }
        }
    }
    diffuse_albedo = vec4(m.diffuse, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
    specular_albedo = vec4(m.specular, m.mask);
    emission = vec4(m.emission, 1.0);
#ifdef PT_NATIVE
    if (is_terrain_pbr)
    {
        int terr_biome = int((sc_flags >> 20u) & 15u);
        float px = max(length(dpx), length(dpy));
        vec4 base_s0 = textureGrad(stage0, c.st[COORD_BASE], c.dx[COORD_BASE], c.dy[COORD_BASE]);
        float blend_a = (env_bits & 48u) != 0u ? base_s0.a : 1.0;
        // Suppress Halo's noisy 2001 128x128 detail_ground popcorn so our 4K analytical biome PBR
        // + 3D clutter provide crisp micro-detail while preserving the map's authored macro tones.
        // CRITICAL: stage0 is raw sRGB UNORM, whereas m.diffuse is linear (pow 2.2 in material.glsl:450)!
        vec3 base_macro = pow(clamp(base_s0.rgb, 0.0, 1.0), vec3(2.2));
        vec3 terr_src = max(m.diffuse, vec3(0.0));
        if ((env_bits & 48u) != 0u)
            terr_src = mix(terr_src, base_macro, terr_biome == 1 ? 0.78 : 0.85);
        vec3 terr_diff, terr_n, terr_f0, terr_f90;
        float terr_rough;
        terrain_pbr_eval(2, terr_biome, world_position, env_surface, env_surface,
            world_block.grid0.xyz, terr_src, blend_a, px,
            terr_diff, terr_n, terr_rough, terr_f0, terr_f90);
        diffuse_albedo = vec4(terr_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
        uint gz_key = (index != 0u && index < GUIDES_MATERIAL_AUTHORED) ? (GUIDES_MATERIAL_MARK | index) : 0u;
        pt_native_pack_outputs(env_surface, terr_n, terr_rough, terr_f0, terr_f90,
            0u, gz_key, draw.world_ao.w != 0.0, false, 0.0, 0u);
    }
    else if (is_cliff_pbr)
    {
        int cliff_prof = int((sc_flags >> 20u) & 15u);
        float px = max(length(dpx), length(dpy));
        vec3 cliff_diff, cliff_n, cliff_f0, cliff_f90;
        float cliff_rough;
        cliff_pbr_eval(2, cliff_prof, world_position, env_surface, env_shaded,
            world_block.grid0.xyz, max(m.diffuse, vec3(0.0)), px,
            cliff_diff, cliff_n, cliff_rough, cliff_f0, cliff_f90);
        diffuse_albedo = vec4(cliff_diff, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75);
        uint gz_key = (index != 0u && index < GUIDES_MATERIAL_AUTHORED) ? (GUIDES_MATERIAL_MARK | index) : 0u;
        pt_native_pack_outputs(env_surface, cliff_n, cliff_rough, cliff_f0, cliff_f90,
            0u, gz_key, draw.world_ao.w != 0.0, false, 0.0, 0u);
    }
    else
    {
        float curated_r = draw.model_lights[0].x;
        float curated_refl = draw.model_lights[0].y;
        uint mat_set = floatBitsToUint(draw.model_lights[0].z);
        vec3 f0 = clamp(m.specular, 0.0, 1.0);
        vec3 env_mask = clamp(m.environment_mask, 0.0, 1.0);
        bool has_f0 = any(greaterThan(f0, vec3(0.0)));
        vec3 f90 = has_f0 ? env_mask : vec3(0.0);
        float final_r = pt_env_rough_raw;
        if (mat_set != 0u)
        {
            pt_apply_reflectance(curated_refl, f0, f90, env_mask, -1.0, f0, f90);
            if (curated_r >= 0.0)
            {
                // Preserve mipmap Toksvig variance (bump_variance) in alpha^2 = r^4 space
                // so curated low-roughness metals stay crisp up close and filter smoothly at distance.
                float cr = clamp(curated_r, 0.0, 1.0);
                final_r = roughness_of(cr * cr, env_bump_var);
            }
            else
            {
                final_r = pt_env_rough_raw;
            }
            if ((mat_set & PT_MAT_SPECULAR_TINT_BIT) != 0u)
            {
                vec3 curated_tint = vec3(float((mat_set >> 10u) & 127u), float((mat_set >> 17u) & 127u),
                    float((mat_set >> 24u) & 127u)) * (1.0 / 127.0);
                float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(curated_refl, 0.90));
                f0 = clamp(curated_tint * m_f0, vec3(0.0), vec3(1.0));
                f90 = mix(vec3(1.0), curated_tint, 0.30);
            }
        }
        else if (!has_f0)
        {
            f0 = vec3(0.0);
            f90 = vec3(0.0);
        }
        uint gz_key = (index != 0u && index < GUIDES_MATERIAL_AUTHORED) ? (GUIDES_MATERIAL_MARK | index) : 0u;
        pt_native_pack_outputs(env_surface, env_shaded, final_r, f0, f90,
            0u, gz_key, draw.world_ao.w != 0.0, false, pt_env_toksvig_a2, 0u);
    }
#else
    pt_material_guide(index, m.specular, m.environment_mask);
#endif
    check = vec4(m.texture_result, m.mask);
    // (the specular pass's albedo, in the fog's place: unused in PT mode, fog already vec4(0.0))
    if (!MATERIAL_PT)
    {
        uint bits = table.words[at + 1u];
        float brightness = uintBitsToFloat(table.words[at + 24u]);
        vec3 specular_pass = vec3(0.0);
        if (brightness > 0.0)
        {
            float f = reg(dot(m.normal, -normalize(draw.material_view.xyz)));
            f = reg(f * f);
            f = reg(f * f);
            vec3 tint = reg(mix(eval_color(table.words[at + 27u]).rgb, eval_color(table.words[at + 26u]).rgb, f));
            // (the brightness not clamped alone: classic's stage 2 alpha is the light's brightness times it, clamped
            // as a product; the light's is lane F's, so the product's clamp is the colour's below)
            // (by the framebuffer's alpha, which the specular lightmap pass blends by: the bump map's alpha times M,
            // as the reflection's: lt/material.glsl)
            vec3 x = clamp(tint * brightness * ((bits & (1u << 16)) != 0u ? 2.0 : 1.0), 0.0, 1.0) *
                (m.mask * bump_texel.a);
            if ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u)
                x *= bump_texel.rgb;
            specular_pass = pow(clamp(x, 0.0, 1.0), vec3(2.2));
        }
        fog = vec4(specular_pass, -1.0);
    }
    // (HALO_LT_MATERIAL_CHECK: the self-illumination S too, against classic's lightmap pass's r0,
    // xgpu_vulkan_stream.c's material_illumination_check)
    klass.gba = m.illumination;
}
#endif
