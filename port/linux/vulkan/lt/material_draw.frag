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
    // (xyz the view's axis; w the draw's twin words' flags, MATERIAL_FLAG_*: xgpu_vulkan_stream.c's material_flags)
    vec4 material_view;
} draw;
// (the occlusion's window block: its grid's middle, the eye, at XGPU_WORLD_AO_BLOCK_GRID)
layout(set = 3, binding = 2, std140) uniform WorldBlock
{
    layout(offset = 3136) vec4 grid0;
} world_block;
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

#include "material.glsl"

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
uint octahedral(vec3 n)
{
    vec3 a = abs(n);
    vec2 folded = n.xy / max(a.x + a.y + a.z, 1.0e-24);
    vec2 flipped = (vec2(1.0) - abs(folded.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(folded, vec2(0.0)));
    return packSnorm2x16(n.z < 0.0 ? flipped : folded);
}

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
    float base_alpha = environment_on_model ? texture(stage2, projected(t2) * draw.texture_scale[2].xy).a :
        texture(stage0, uv).a;
    if (alpha_function != 0u && !alpha_passes(alpha_function, base_alpha, draw.alpha_reference))
        discard;
    // (its inputs and guides as its twin's: an occluder's none, the first-person weapon's)
    if ((flags & MATERIAL_FLAG_INPUTS) != 0u)
    {
        inputs = input_words(false);
        vec3 shaded = interpolated_normal();
        // (its roughness: its .orm.png's, authored, else its shader's data's, lt/material.glsl's model_roughness;
        // none where the draw has no material)
        float roughness = index != 0u && (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) == EVAL_CLASS_MODEL ?
            model_roughness(HIT_EVALS + (index - 1u) * 32u) : -1.0;
        if ((flags & MATERIAL_FLAG_NORMAL_MAP) != 0u)
            shaded = model_mapped_normal(shaded, uv);
        if ((flags & MATERIAL_FLAG_ORM_MAP) != 0u)
            roughness = texture(orm_map, uv).g;
        guides = guide_words(shaded, (flags & MATERIAL_FLAG_PER_PIXEL) != 0u, roughness, -1.0);
        // (its material, the draw's own: the light pass's vis finds a moving object's instance as last drawn, and
        // the first-person weapon's not at all, so its reflection's material comes from here: lt2_reflect_pixel.glsl)
        if (index != 0u && index < GUIDES_MATERIAL_AUTHORED &&
            (table.words[HIT_EVALS + (index - 1u) * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
            guides.z |= GUIDES_MATERIAL_MARK | index |
                ((flags & MATERIAL_FLAG_ORM_MAP) != 0u ? GUIDES_MATERIAL_AUTHORED : 0u);
    }
    if (index == 0u)
        return;
    uint bits = table.words[HIT_EVALS + (index - 1u) * 32u + 1u];
    if ((bits & 15u) != EVAL_CLASS_MODEL)
        return;
    vec4 b0 = texture(stage0, uv);
    vec4 b1 = texture(stage1, projected(t1) * draw.texture_scale[1].xy);
    vec4 b2 = texture(stage2, projected(t2) * draw.texture_scale[2].xy);
    vec4 cube = texture(stage3, t3.xyz);
    vec4 classic, fogged;
    Material m = material_model_at(bits, b0, b1, b2, cube, clamp(d0, 0.0, 1.0), clamp(d1, 0.0, 1.0),
        draw.ps_c0[1].rgb, draw.ps_c0[2].rgb, draw.ps_c0[5].rgb, draw.ps_c1[5].rgb, draw.ps_final_c0, model_fog(),
        classic, fogged);
    // (the specular albedo the draw's own v1, classic's exactly: its vertex program's lerp(parallel, perpendicular,
    // N.V) of the shader's tints and brightnesses by the object's reflection tint (object_lights.c's
    // build_distant_lights: the ground's diffuse texel and the lightmap's under the object, averaged over its
    // samples and eased) and its distance fade (reflection_fraction), rasterizer_xbox_models.c's constants. The
    // reflection it multiplies is classic's cube term (the anchor, lt2_reflect_pixel.glsl), so the tint is classic's
    // stand-in for the light no more than classic's own is)
    diffuse_albedo = vec4(m.diffuse, 1.0);
    specular_albedo = vec4(m.specular, m.mask);
    emission = vec4(m.emission, 1.0);
    fog = fogged;
    // (with lt2, a model's still light as classic lights it, in the fog's place, which lt2 reads not as fog: the
    // compose's, lt/compose.frag, with lt2_final's share the other objects leave)
    if ((flags & MATERIAL_FLAG_INPUTS) != 0u && index < GUIDES_MATERIAL_AUTHORED)
        fog = model_still_light();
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
}
#else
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
    // the inputs and guides as the lightmap pass's twin's: its shaded normal the bump map's filtered mean in the
    // surface's frame, as it is, and its roughness with the bump's spread within the pixel (Toksvig's) in
    vec4 bump_texel;
    inputs = input_words(true);
    klass = vec4(0.25, 0.0, 0.0, 0.0);
    {
        bump_texel = texture(bump_map, c.st[COORD_BUMP]);
        vec3 bump = 2.0 * bump_texel.rgb - vec3(1.0);
        // (the lightmap pass's alpha test, as its twin's: the bump map's alpha, its final combiner's G, greater
        // than its reference 0x7F: rasterizer_xbox_environment.c)
        if ((table.words[at + 1u] & EVAL_ALPHA_TESTED) != 0u && !alpha_passes(5u, bump_texel.a, 127.0))
            discard;
        vec3 surface = normalize(world_normal.xyz);
        // (a filtered mean of length 0 has no direction: by symmetry the surface's own)
        vec3 mean = world_tangent * bump.x + world_binormal * bump.y + surface * bump.z;
        vec3 shaded = dot(mean, mean) > 0.0 ? normalize(mean) : surface;
        // (its roughness from its shader's own data, the bump's spread in: lt/material.glsl's environment_roughness,
        // the value a ray's hit of it takes too)
        guides = guide_words(shaded, true, environment_roughness(at, table.words[at + 1u], bump_texel), -1.0);
    }
    vec3 n = normalize(world_normal.xyz);
    mat3 tbn = mat3(normalize(world_tangent), normalize(world_binormal), n);
    // (the view's axis: the reflection pass's, the camera's forward)
    Material m = material_environment_at(material, c, tbn, normalize(draw.material_view.xyz), frame_at);
    if (!m.known)
        return;
    diffuse_albedo = vec4(m.diffuse, 1.0);
    specular_albedo = vec4(m.specular, m.mask);
    emission = vec4(m.emission, 1.0);
    check = vec4(m.texture_result, m.mask);
    // (the specular pass's albedo, in the fog's place: above)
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
