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
    layout(offset = 48) vec4 ps_c0[8];
    vec4 ps_c1[8];
    vec4 ps_final_c0;
    vec4 ps_final_c1;
    // (the fog register's colour and its function's parameters: xgpu_spirv.c's fog_register)
    vec4 fog_color;
    vec4 fog_parameters;
    // (each stage's coordinates' scale, as the draws' pixel shaders take it: xgpu_spirv.c's U_TEXTURE_SCALE)
    layout(offset = 496) vec4 texture_scale[4];
    layout(offset = 1520) vec4 material;
    vec4 material_view;
} draw;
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
    return texture(stage3, st);
#endif
}

// a projective stage's coordinates as the draws' pixel shaders make them (xT.xy / (xT.w != 0 ? xT.w : 1))
vec2 projected(vec4 t)
{
    return t.xy / (t.w != 0.0 ? t.w : 1.0);
}

// (the vertex program's: xgpu_spirv.h's XGPU_SPIRV_LOCATION_*)
#ifdef MODEL
// (a model's vertex colours: the light, its alpha the planar fog's share; the reflection's tint and strength)
layout(location = 0) in vec4 d0;
layout(location = 1) in vec4 d1;
// (the vertex's fog, the fog register's factor by draw.material.w's function: model_fog)
layout(location = 6) in float fog_in;
#endif
layout(location = 2) in vec4 t0;
layout(location = 3) in vec4 t1;
layout(location = 4) in vec4 t2;
layout(location = 5) in vec4 t3;
layout(location = 7) in vec4 world_normal;
layout(location = 8) in vec3 world_position;
layout(location = 9) in vec3 world_binormal;
layout(location = 10) in vec3 world_tangent;

layout(location = 0) out vec4 diffuse_albedo;
layout(location = 1) out vec4 specular_albedo;
layout(location = 2) out vec4 emission;
// (HALO_LT_MATERIAL_CHECK, where its attachment is bound: the evaluation's T and M, against classic's own texture
// pass's, xgpu_vulkan_stream.c's check)
layout(location = 3) out vec4 check;
// (HALO_LT_MATERIAL_CHECK: the pixel's class, the check's coverage: 0.25 the structure's, 0.5 a model's, 0.75 the
// first-person weapon's; 0 none)
layout(location = 4) out vec4 klass;

#include "material.glsl"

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

// a model's draw (M2): its own textures at its own coordinates, its colours its uniforms' (models.c's constants)
void main()
{
    diffuse_albedo = vec4(0.0);
    specular_albedo = vec4(0.0);
    emission = vec4(0.0);
    check = vec4(0.0);
    klass = vec4(0.0);
    uint index = uint(draw.material.x + 0.5);
    if (index == 0u)
        return;
    uint bits = table.words[HIT_EVALS + (index - 1u) * 32u + 1u];
    if ((bits & 15u) != EVAL_CLASS_MODEL)
        return;
    vec4 b0 = texture(stage0, projected(t0) * draw.texture_scale[0].xy);
    vec4 b1 = texture(stage1, projected(t1) * draw.texture_scale[1].xy);
    vec4 b2 = texture(stage2, projected(t2) * draw.texture_scale[2].xy);
    vec4 cube = texture(stage3, t3.xyz);
    vec4 classic;
    Material m = material_model_at(bits, b0, b1, b2, cube, clamp(d0, 0.0, 1.0), clamp(d1, 0.0, 1.0),
        draw.ps_c0[1].rgb, draw.ps_c0[2].rgb, draw.ps_c0[5].rgb, draw.ps_c1[5].rgb, draw.ps_final_c0, model_fog(),
        classic);
    diffuse_albedo = vec4(m.diffuse, 1.0);
    specular_albedo = vec4(m.specular, m.mask);
    emission = vec4(m.emission, 1.0);
    check = classic;
    klass = vec4(draw.material.z >= 1.5 ? 0.75 : 0.5, 0.0, 0.0, 1.0);
}
#else
void main()
{
    diffuse_albedo = vec4(0.0);
    specular_albedo = vec4(0.0);
    emission = vec4(0.0);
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
    klass = vec4(0.25, 0.0, 0.0, 1.0);
}
#endif
