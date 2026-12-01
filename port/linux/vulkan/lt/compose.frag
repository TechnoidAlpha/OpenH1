// The engine's compose (~/dev/rt2-material-pass.md, M3): the light applied once, a deferred G-buffer lit once and
// demodulated. At each pixel the material pass drew (its diffuse albedo's alpha: the level's surfaces, the models
// and the first-person weapon, whose inputs the light pass lit: PRESENT), the pass's light the surfaces read (the
// bound light image, at the output's pixels: its left half the diffuse light, E / pi, the radiance a white Lambertian
// surface sends back; its right half, where it is wide, the reflections' radiance) times the surface's own material,
// plus the light the surface gives of itself:
//   linear = diffuse * diffuse_albedo + reflected * specular_albedo + emission
// then seen through the fog (lt/fog.glsl: the medium Halo's fog data describes, lit by the pass's light): the
// transmittance T from the eye to the pixel's point, exact at its point, and the light the medium scatters toward the
// eye in front of it, S (the light grid's fog layout, xgpu_vulkan_lt_indirect.c's indirect_grid, read at the pixel's place and view
// distance as the transparents read the grid):
//   linear' = T linear + S
// written as the window's colour in Halo's gamma (its framebuffer's 1 / 2.2: what the passes it replaces wrote, the
// structure's lightmap, diffuse texture, dynamic lights, specular lightmap, reflection mask and reflection passes and
// a model's one pass, which the backend then draws without colour: xgpu_vulkan_stream.c's compose; and the
// structure's fog pass and a model's own fog, which the fog replaces: xgpu_vulkan_stream.c's fog_pass, the material
// pass's fog target no longer read). No light curve, no clamp but light's own floor (light is never negative: the
// light image's sun share below 0 is the lightmap's, never read here), no lightmap. A pixel with no material (the
// sky, an effect, a blended draw) is left as it is: the sky stays as Halo draws it.
// The level's decals (deferred: xgpu_vulkan_stream.c's decal_draw) are drawn into the material pass's targets by their
// own blends after this compose, and the light decals' light (Halo's light and alpha-tested layers, added to the light
// before its diffuse texture multiplies it in) into the decals' light (rgb, a 1 where a decal drew). The compose is
// then drawn again at the pixels a decal drew alone (DECALS, its sizes.x 1), their light the pass's plus the decals':
//   linear = (diffuse + decals) * diffuse_albedo + reflected * specular_albedo + emission
#version 460
#extension GL_GOOGLE_include_directive : require

#include "camera.glsl"
#include "fog.glsl"

layout(set = 0, binding = 1, std140) uniform Pass
{
    vec4 camera[4];
    ivec4 corners;
    // (at 1024: xgpu_vulkan_lt.c's lt_scale_params) x 1 drawn again at the decals' pixels alone
    layout(offset = 1024) ivec4 other_corners;
    ivec4 sizes;
} pass;

layout(set = 1, binding = 0) uniform sampler2D light;
layout(set = 1, binding = 1) uniform sampler2D diffuse_albedo;
layout(set = 1, binding = 2) uniform sampler2D specular_albedo;
layout(set = 1, binding = 3) uniform sampler2D emission;
layout(set = 1, binding = 4) uniform usampler2D inputs;
// (binding 5 the models' fog, no longer read; the decals' light)
layout(set = 1, binding = 6) uniform sampler2D decals;
// (the occlusion's set: the light grid, xgpu_vulkan.h's XGPU_VULKAN_BINDING_LT_GRID; a 1x1 stand-in where none)
layout(set = 3, binding = 12) uniform sampler2D lt_grid;

layout(location = 0) out vec4 result;

// (xgpu.h's XGPU_WORLD_AO_INPUT_PRESENT: a pixel the light pass lit, lt/material_draw.frag's input_words)
#define INPUT_PRESENT 0x400u
// (xgpu.h's XGPU_LT_GRID_*)
#define GRID_WIDTH 160
#define GRID_HEIGHT 90
#define GRID_DEPTH 64
#define GRID_FOG_TEXEL 2
// (world_rt.h's WORLD_RT_OWNER_FIRST_PERSON: the first-person weapon's projection is its own, lt/e1.frag's)
#define RECEIVER_FIRST_PERSON 65535u

// the light grid's fog layout at view distance z, trilinear between the 8 cells about the pixel's place
vec3 fog_scattered(float z)
{
    int last = GRID_HEIGHT * GRID_DEPTH;
    vec4 view = texelFetch(lt_grid, ivec2(0, last), 0), clip = texelFetch(lt_grid, ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    vec3 cell = vec3((gl_FragCoord.xy - view.xy) / max(view.zw - view.xy, vec2(1.0)) * vec2(GRID_WIDTH, GRID_HEIGHT),
        log2(max(z, near) / near) / log2(far / near) * float(GRID_DEPTH)) - 0.5;
    cell = clamp(cell, vec3(0.0), vec3(GRID_WIDTH - 1, GRID_HEIGHT - 1, GRID_DEPTH - 1));
    ivec3 base = ivec3(floor(cell));
    vec3 f = cell - vec3(base);
    vec3 scattered = vec3(0.0);
    for (int k = 0; k < 8; k++)
    {
        ivec3 c = min(base + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1), ivec3(GRID_WIDTH - 1, GRID_HEIGHT - 1,
            GRID_DEPTH - 1));
        vec3 w = mix(vec3(1.0) - f, f, vec3(ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1)));
        scattered += w.x * w.y * w.z * texelFetch(lt_grid, ivec2(2 * GRID_WIDTH + c.x, c.z * GRID_HEIGHT + c.y), 0).rgb;
    }
    return max(scattered, vec3(0.0));
}

// the pixel's light seen through the fog
vec3 fogged(ivec2 pixel, uvec4 words, vec3 linear)
{
    // (no grid this frame, the stand-in: the indirect light off, which draws no grid)
    if (textureSize(lt_grid, 0).x < 3 * GRID_WIDTH)
        return linear;
    int last = GRID_HEIGHT * GRID_DEPTH;
    Fog fog = Fog(texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL, last), 0), texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 1,
        last), 0), texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 2, last), 0));
    if (!fog_present(fog))
        return linear;
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = (words.w & 0xFFFFu) == RECEIVER_FIRST_PERSON && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    vec3 eye = pass.camera[0].xyz;
    vec3 p = eye + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, t)) *
        uintBitsToFloat(words.z);
    float z;
    camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - eye, 1.0, z);
    return fog_transmittance(fog, eye, p, z) * linear + fog_scattered(z);
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 albedo = texelFetch(diffuse_albedo, pixel, 0);
    uvec4 words = texelFetch(inputs, pixel, 0);
    if (albedo.a < 0.5 || (words.y & INPUT_PRESENT) == 0u)
        discard;
    vec4 decal = texelFetch(decals, pixel, 0);
    if (pass.sizes.x == 1 && decal.a <= 0.0)
        discard;
    vec3 linear = max(texelFetch(light, pixel, 0).rgb + decal.rgb, vec3(0.0)) * albedo.rgb +
        texelFetch(emission, pixel, 0).rgb;
    // (wide: twice the window's width, the reflections' radiance in its right half)
    int half_width = textureSize(diffuse_albedo, 0).x;
    if (textureSize(light, 0).x >= 2 * half_width)
        linear += max(texelFetch(light, pixel + ivec2(half_width, 0), 0).rgb, vec3(0.0)) *
            texelFetch(specular_albedo, pixel, 0).rgb;
    result = vec4(pow(max(fogged(pixel, words, linear), vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
}
