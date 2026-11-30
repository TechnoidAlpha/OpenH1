// The engine's compose (~/dev/rt2-material-pass.md, M3): the light applied once, a deferred G-buffer lit once and
// demodulated. At each pixel the material pass drew (its diffuse albedo's alpha: the level's surfaces, the models
// and the first-person weapon, whose inputs the light pass lit: PRESENT), the pass's light the surfaces read (the
// bound light image, at the output's pixels: its left half the diffuse light, E / pi, the radiance a white Lambertian
// surface sends back; its right half, where it is wide, the reflections' radiance) times the surface's own material,
// plus the light the surface gives of itself:
//   linear = diffuse * diffuse_albedo + reflected * specular_albedo + emission
// written as the window's colour in Halo's gamma (its framebuffer's 1 / 2.2: what the passes it replaces wrote, the
// structure's lightmap, diffuse texture, dynamic lights, specular lightmap, reflection mask and reflection passes and
// a model's one pass, which the backend then draws without colour: xgpu_vulkan_stream.c's compose), then a model's
// fog as its final combiner applies it to its colour in that gamma, (1 - fog.a) colour + fog.rgb (0 for the
// structure, whose fog its own passes draw after). No light curve, no clamp but light's own floor (light is never
// negative: the light image's sun share below 0 is the lightmap's, never read here), no lightmap. A pixel with no
// material (the sky, an effect, a blended draw) is left as it is.
#version 460

layout(set = 1, binding = 0) uniform sampler2D light;
layout(set = 1, binding = 1) uniform sampler2D diffuse_albedo;
layout(set = 1, binding = 2) uniform sampler2D specular_albedo;
layout(set = 1, binding = 3) uniform sampler2D emission;
layout(set = 1, binding = 4) uniform usampler2D inputs;
layout(set = 1, binding = 5) uniform sampler2D fog;

layout(location = 0) out vec4 result;

// (xgpu.h's XGPU_WORLD_AO_INPUT_PRESENT: a pixel the light pass lit, lt/material_draw.frag's input_words)
#define INPUT_PRESENT 0x400u

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 albedo = texelFetch(diffuse_albedo, pixel, 0);
    if (albedo.a < 0.5 || (texelFetch(inputs, pixel, 0).y & INPUT_PRESENT) == 0u)
        discard;
    vec3 linear = max(texelFetch(light, pixel, 0).rgb, vec3(0.0)) * albedo.rgb + texelFetch(emission, pixel, 0).rgb;
    // (wide: twice the window's width, the reflections' radiance in its right half)
    int half_width = textureSize(diffuse_albedo, 0).x;
    if (textureSize(light, 0).x >= 2 * half_width)
        linear += max(texelFetch(light, pixel + ivec2(half_width, 0), 0).rgb, vec3(0.0)) *
            texelFetch(specular_albedo, pixel, 0).rgb;
    vec4 fogged = texelFetch(fog, pixel, 0);
    result = vec4((1.0 - fogged.a) * pow(max(linear, vec3(0.0)), vec3(1.0 / 2.2)) + fogged.rgb, 1.0);
}
