// The engine's compose (~/dev/rt2-material-pass.md, M3): the light applied once, a deferred G-buffer lit once and
// demodulated. At each pixel the material pass drew (its diffuse albedo's alpha: the level's surfaces, the models
// and the first-person weapon, whose inputs the light pass lit: PRESENT), the pass's light the surfaces read (the
// bound light image, at the output's pixels: its left half the diffuse light, E / pi, the radiance a white Lambertian
// surface sends back; its right half, where it is wide, the reflections' radiance) times the surface's own material,
// plus the light the surface gives of itself:
//   linear = diffuse * diffuse_albedo + reflected * specular_albedo + emission
// (with lt2, + highlight * specular_pass_albedo: the lights' highlight, rgb, at classic's specular pass's own albedo)
// then seen through the fog (lt/fog.glsl: the medium Halo's fog data describes, lit by the pass's light): the
// transmittance T from the eye to the pixel's point, exact at its point, and the light the medium scatters toward the
// eye in front of it, S (the light grid's fog layout, the old light pass's indirect_grid, read at the pixel's place and view
// distance as the transparents read the grid):
//   linear' = T linear + S
// written as the window's colour in Halo's gamma (its framebuffer's 1 / 2.2: what the passes it replaces wrote, the
// structure's lightmap, diffuse texture, dynamic lights, specular lightmap, reflection mask and reflection passes and
// a model's one pass, which the backend then draws without colour: xgpu_vulkan_stream.c's compose; and the
// structure's fog pass and a model's own fog, which the fog replaces: xgpu_vulkan_stream.c's fog_pass, the material
// pass's fog target no longer read). No light curve, no clamp but light's own floor (light is never negative: the
// light image's sun share below 0 is the lightmap's, never read here), no lightmap. A pixel with no material (the
// sky, an effect, a blended draw) is left as it is: the sky stays as Halo draws it.
// and seen through Halo's fog screen where the eye is inside the planar fog (lt/fog.glsl's fog_screen_ramp: its
// layers' noise N at the pixel, fog_screen_noise, as its draws had it the frame before; its depth ramp R at the
// pixel's view distance; its in-scattered light S_R, the grid's fourth quarter's g, b, a, by N), in front of the fog:
//   linear'' = (1 - N R) linear' + N S_R
// With lt2 (sizes.y 1) the light is read at the lighting's resolution, each half at the pixel's own surface
// (lt/lt2_light_read.glsl's lt2_light_both, the upsample at one pixel): there is no light image at the output's.
// The level's decals (deferred: xgpu_vulkan_stream.c's decal_draw) are drawn into the material pass's targets by their
// own blends after this compose, and the light decals' light (Halo's light and alpha-tested layers, added to the light
// before its diffuse texture multiplies it in) into the decals' light (rgb, a 1 where a decal drew). The compose is
// then drawn again at the pixels a decal drew alone (DECALS, its sizes.x 1), their light the pass's plus the decals':
//   linear = (diffuse + decals) * diffuse_albedo + reflected * specular_albedo + emission
#version 460
#extension GL_GOOGLE_include_directive : require

#include "camera.glsl"
#include "fog.glsl"
#include "lt2_highlight.glsl"
// (lt2's light, sizes.y 1: read at the lighting's resolution, lt2_light_both, from the occlusion set's bindings)
#define LT2_LIGHT_READ_HAS_CAMERA
#include "lt2_light_read.glsl"

layout(set = 0, binding = 1, std140) uniform Pass
{
    vec4 camera[4];
    ivec4 corners;
    // (at 1024: xgpu_vulkan_lt.c's lt_scale_params) x 1 drawn again at the decals' pixels alone
    layout(offset = 1024) ivec4 other_corners;
    ivec4 sizes;
    // the fog screen's layers as its draws had them the frame before (xgpu_vulkan_lt.c's lt_scale_params,
    // xgpu_vulkan_lt.h's struct xgpu_vulkan_lt_fog_screen): each layer's two rows of texture coordinates from the
    // window's corners (x, y, 0, 1: x -1 at the left, y 1 at the top), its weights of its map's r, g, b, and x how
    // many layers (0 none), y how many times they were drawn over the window
    vec4 fog_screen_transforms[8];
    vec4 fog_screen_colours[4];
    vec4 fog_screen_count;
} pass;

layout(set = 1, binding = 0) uniform sampler2D light;
layout(set = 1, binding = 1) uniform sampler2D diffuse_albedo;
layout(set = 1, binding = 2) uniform sampler2D specular_albedo;
layout(set = 1, binding = 3) uniform sampler2D emission;
layout(set = 1, binding = 4) uniform usampler2D inputs;
// (binding 5 the models' fog, no longer read as fog: at an environment shader's pixel the specular pass's albedo, a
// -1 its mark, lt/material_draw.frag; read with lt2 alone, sizes.y; the decals' light)
layout(set = 1, binding = 5) uniform sampler2D specular_pass_albedo;
layout(set = 1, binding = 6) uniform sampler2D decals;
// (the occlusion's set: the light grid, xgpu_vulkan.h's XGPU_VULKAN_BINDING_LT_GRID; a 1x1 stand-in where none)
layout(set = 3, binding = 12) uniform sampler2D lt_grid;
// (the hit set's textures: past the scene's, the fog screen's layers' maps, xgpu_vulkan.h's
// XGPU_VULKAN_RT_FOG_SCREEN_SLOT)
#define FOG_SCREEN_SLOT 512
layout(set = 4, binding = 1) uniform sampler2D hit_textures[FOG_SCREEN_SLOT + 4];

layout(location = 0) out vec4 result;

// (xgpu.h's XGPU_WORLD_AO_INPUT_PRESENT: a pixel the light pass lit, lt/material_draw.frag's input_words)
#define INPUT_PRESENT 0x400u
// (xgpu.h's XGPU_LT_GRID_*)
#define GRID_WIDTH 160
#define GRID_HEIGHT 90
#define GRID_DEPTH 64
#define GRID_FOG_TEXEL 2
// (world_rt.h's WORLD_RT_OWNER_FIRST_PERSON: the first-person weapon's projection is its own, the old light pass's)
#define RECEIVER_FIRST_PERSON 65535u

// the light grid's quarter at view distance z, trilinear between the 8 cells about the pixel's place
vec4 fog_cells(float z, int quarter)
{
    int last = GRID_HEIGHT * GRID_DEPTH;
    vec4 view = texelFetch(lt_grid, ivec2(0, last), 0), clip = texelFetch(lt_grid, ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    vec3 cell = vec3((gl_FragCoord.xy - view.xy) / max(view.zw - view.xy, vec2(1.0)) * vec2(GRID_WIDTH, GRID_HEIGHT),
        log2(max(z, near) / near) / log2(far / near) * float(GRID_DEPTH)) - 0.5;
    cell = clamp(cell, vec3(0.0), vec3(GRID_WIDTH - 1, GRID_HEIGHT - 1, GRID_DEPTH - 1));
    ivec3 base = ivec3(floor(cell));
    vec3 f = cell - vec3(base);
    vec4 scattered = vec4(0.0);
    for (int k = 0; k < 8; k++)
    {
        ivec3 c = min(base + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1), ivec3(GRID_WIDTH - 1, GRID_HEIGHT - 1,
            GRID_DEPTH - 1));
        vec3 w = mix(vec3(1.0) - f, f, vec3(ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1)));
        scattered += w.x * w.y * w.z * texelFetch(lt_grid, ivec2(quarter * GRID_WIDTH + c.x, c.z * GRID_HEIGHT + c.y), 0);
    }
    return max(scattered, vec4(0.0));
}

// a fog screen layer's coverage n at the window's point at (x, y, 0, 1), d its change a pixel across and down: its
// map's frame sampled as the game's screen draw samples it (wrapped, filtered) at its texture coordinates, r, g and
// b by its weights (the combiner's dot product, read clamped to 0 to 1 as the layers' products read it)
float fog_screen_layer(int layer, vec4 at, vec2 dx, vec2 dy)
{
    vec4 u = pass.fog_screen_transforms[2 * layer], v = pass.fog_screen_transforms[2 * layer + 1];
    vec2 st = vec2(dot(u, at), dot(v, at));
    vec2 gx = vec2(u.x, v.x) * dx.x + vec2(u.y, v.y) * dx.y, gy = vec2(u.x, v.x) * dy.x + vec2(u.y, v.y) * dy.y;
    vec3 texel = textureGrad(hit_textures[FOG_SCREEN_SLOT + layer], st, gx, gy).rgb;
    return clamp(dot(texel, pass.fog_screen_colours[layer].rgb), 0.0, 1.0);
}

// the fog screen's noise at the window's pixel (screen: -1 to 1, y down): its layers' coverage, 1 - prod (1 - n),
// the layers drawn over the window as many times as the game drew them (its draws' blend: each multiplies the
// colour under it by prod (1 - n))
float fog_screen_noise(vec2 screen, vec2 size)
{
    int layers = int(pass.fog_screen_count.x + 0.5);
    vec4 at = vec4(screen.x, -screen.y, 0.0, 1.0);
    vec2 dx = vec2(2.0 / size.x, 0.0), dy = vec2(0.0, -2.0 / size.y);
    float through = 1.0 - fog_screen_layer(0, at, dx, dy);
    if (layers > 1)
        through *= 1.0 - fog_screen_layer(1, at, dx, dy);
    if (layers > 2)
        through *= 1.0 - fog_screen_layer(2, at, dx, dy);
    if (layers > 3)
        through *= 1.0 - fog_screen_layer(3, at, dx, dy);
    return 1.0 - pow(through, max(pass.fog_screen_count.y, 1.0));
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
    vec4 screen_ramp = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 4, last), 0);
    bool screened = screen_ramp.z > 0.0 && pass.fog_screen_count.x > 0.5;
    if (!fog_present(fog) && !screened)
        return linear;
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = (words.w & 0xFFFFu) == RECEIVER_FIRST_PERSON && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    vec3 eye = pass.camera[0].xyz;
    vec3 p = eye + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, t)) *
        uintBitsToFloat(words.z);
    float z;
    camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - eye, 1.0, z);
    vec3 seen = fog_present(fog) ? fog_transmittance(fog, eye, p, z) * linear + fog_cells(z, 2).rgb : linear;
    if (!screened)
        return seen;
    float noise = fog_screen_noise(screen, size);
    return (1.0 - noise * fog_screen_ramp(screen_ramp, z)) * seen + noise * fog_cells(z, 3).gba;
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
    // (lt2, sizes.y 1: its light at the pixel from the lighting's resolution, both halves, lt/lt2_light_read.glsl; else
    // the bound light at the pixel)
    vec4 diffuse_light, reflected_light = vec4(0.0);
    if (pass.sizes.y == 1)
        lt2_light_both(pixel, diffuse_light, reflected_light);
    else
        diffuse_light = texelFetch(light, pixel, 0);
    vec3 linear = max(diffuse_light.rgb + decal.rgb, vec3(0.0)) * albedo.rgb + texelFetch(emission, pixel, 0).rgb;
    // (lt2, sizes.y 1: the lights' highlight, the light image's left half's alpha (lt2_final: rgb radiance per unit of
    // the specular pass's albedo in the light's own hue, packed: lt/lt2_highlight.glsl), times that albedo: classic's
    // dynamic-light and sun specular, at its own albedo, not the reflection's)
    if (pass.sizes.y == 1)
    {
        vec4 specular_pass = texelFetch(specular_pass_albedo, pixel, 0);
        vec3 highlight = lt2_highlight_unpack(diffuse_light.a), albedo_s = max(specular_pass.rgb, vec3(0.0));
        if (specular_pass.a < 0.0)
            linear += highlight * albedo_s;
        // (HALO_LT2_HIGHLIGHT_VIEW, sizes.z: 1 the highlight times the specular pass's albedo alone, 2 that albedo
        // alone (by 10), 3 the highlight alone (its radiance per unit albedo); black where the pixel has no specular
        // pass's albedo (not an environment shader's pixel: its a not -1))
        if (pass.sizes.z != 0)
        {
            vec3 shown = specular_pass.a >= 0.0 ? vec3(0.0) : pass.sizes.z == 1 ? highlight * albedo_s :
                pass.sizes.z == 2 ? 10.0 * albedo_s : highlight;
            result = vec4(pow(max(shown, vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
            return;
        }
    }
    // (wide: twice the window's width, the reflections' radiance in its right half; lt2's always, read with its left)
    int half_width = textureSize(diffuse_albedo, 0).x;
    if (pass.sizes.y == 1)
        linear += max(reflected_light.rgb, vec3(0.0)) * texelFetch(specular_albedo, pixel, 0).rgb;
    else if (textureSize(light, 0).x >= 2 * half_width)
        linear += max(texelFetch(light, pixel + ivec2(half_width, 0), 0).rgb, vec3(0.0)) *
            texelFetch(specular_albedo, pixel, 0).rgb;
    result = vec4(pow(max(fogged(pixel, words, linear), vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
}
