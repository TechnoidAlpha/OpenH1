// The engine's compose (~/dev/rt2-material-pass.md, M3): the light applied once, a deferred G-buffer lit once and
// demodulated. At each pixel the material pass drew (its diffuse albedo's alpha: the level's surfaces, the models
// and the first-person weapon, whose inputs the light pass lit: PRESENT), the pass's light the surfaces read (the
// bound light image, at the output's pixels: its left half the diffuse light, E / pi, the radiance a white Lambertian
// surface sends back; its right half, where it is wide, the reflections' radiance) times the surface's own material,
// plus the light the surface gives of itself:
//   linear = diffuse * diffuse_albedo + reflected * specular_albedo + emission
// (with lt2, + highlight * specular_pass_albedo: the lights' highlight, rgb, at classic's specular pass's own albedo;
// and with lt2 the four terms are added in Halo's gamma, as classic's passes add them: halo_gamma, below)
// then seen through the fog (lt/fog.glsl: the medium Halo's fog data describes, lit by the pass's light): the
// transmittance T from the eye to the pixel's point, exact at its point, and the light the medium scatters toward the
// eye in front of it, S (the light grid's fog layout, the old light pass's indirect_grid, read at the pixel's place and view
// distance as the transparents read the grid; with lt2, plus lane V's first sun along the lighting texels' own rays
// where the grid's cells are too coarse for its shadow's edge, lt/lt2_volume_sun.comp, upsampled with the light):
//   linear' = T linear + S
// (in linear light, as light adds: fogged; not Halo's fog pass's lerp in its framebuffer's gamma, the Xbox's limit)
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
//   linear'' = (1 - N R) linear' + N R S_R / R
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
#include "pt_display.glsl"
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
// -1 its mark; at a model's its still light, classic's v0, a -2; lt/material_draw.frag; read with lt2 alone, sizes.y;
// the decals' light)
layout(set = 1, binding = 5) uniform sampler2D specular_pass_albedo;
layout(set = 1, binding = 6) uniform sampler2D decals;
// (the occlusion's set: the light grid, xgpu_vulkan.h's XGPU_VULKAN_BINDING_LT_GRID; a 1x1 stand-in where none)
layout(set = 3, binding = 12) uniform sampler2D lt_grid;
// (the hit set's textures: past the scene's, the fog screen's layers' maps, xgpu_vulkan.h's
// XGPU_VULKAN_RT_FOG_SCREEN_SLOT)
#define FOG_SCREEN_SLOT 1024
layout(set = 4, binding = 1) uniform sampler2D hit_textures[FOG_SCREEN_SLOT + 4];

layout(location = 0) out vec4 result;
layout(location = 1) out vec4 out_rr_diffuse;
layout(location = 2) out vec4 out_rr_specular;

// (lt/material_draw.frag's MODEL_STILL_MARK, -2, in binding 5's alpha: below this a model's still light)
#define MODEL_STILL_BELOW -1.5
#define MODEL_STILL_MARK -2.0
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
// via 2 hardware bilinear textureLod fetches (one per adjacent depth slice; world_ao.sampler is LINEAR)
vec4 fog_cells(float z, int quarter)
{
    int last = GRID_HEIGHT * GRID_DEPTH;
    vec4 view = texelFetch(lt_grid, ivec2(0, last), 0), clip = texelFetch(lt_grid, ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    vec3 cell = vec3((gl_FragCoord.xy - view.xy) / max(view.zw - view.xy, vec2(1.0)) * vec2(GRID_WIDTH, GRID_HEIGHT),
        log2(max(z, near) / near) / log2(far / near) * float(GRID_DEPTH)) - 0.5;
    cell = clamp(cell, vec3(0.0), vec3(GRID_WIDTH - 1, GRID_HEIGHT - 1, GRID_DEPTH - 1));
    int z0 = int(floor(cell.z));
    int z1 = min(z0 + 1, GRID_DEPTH - 1);
    float fz = cell.z - float(z0);
    vec2 inv_size = 1.0 / vec2(textureSize(lt_grid, 0));
    float u = (float(quarter * GRID_WIDTH) + cell.x + 0.5) * inv_size.x;
    float v0 = (float(z0 * GRID_HEIGHT) + cell.y + 0.5) * inv_size.y;
    float v1 = (float(z1 * GRID_HEIGHT) + cell.y + 0.5) * inv_size.y;
    vec4 s0 = textureLod(lt_grid, vec2(u, v0), 0.0);
    vec4 s1 = z1 != z0 ? textureLod(lt_grid, vec2(u, v1), 0.0) : s0;
    return max(mix(s0, s1, fz), vec4(0.0));
}

// the atmosphere's eye share (lt/fog.glsl's fog_eye_share) with the window's dominance, lane V's (the light grid's view
// row, texel 5's w)
float fog_eye_share_given(Fog fog, vec3 eye)
{
    return fog_eye_share(fog, eye, texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 3, GRID_HEIGHT * GRID_DEPTH), 0).w);
}

// the light in the fog at view distance z over the open air's, rgb (lane V's, the light grid's third quarter: its
// cells' in-scattered light over what the same steps scatter in the open air's light), trilinear about the pixel as
// fog_cells reads it. 1 in the open air and with lane V's light off; less in a shadow, more by a lamp
vec3 fog_light_ratio(float z)
{
    vec3 r = max(fog_cells(z, 2).rgb, vec3(0.0));
    // Soft knee above 1.15 keeps sunlit outdoor atmospheric fog (e.g. Blood Gulch) from clipping
    // distant canyon cliffs into washed-out flat beige when phase + combat lights stack.
    float peak = max(r.r, max(r.g, r.b));
    if (peak > 1.15)
    {
        float mapped = 1.15 + 0.45 * (peak - 1.15) / (peak - 1.15 + 0.45);
        r *= mapped / peak;
    }
    return r;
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

// the medium's own colour toward the eye in Halo's gamma, from the light it scatters, S, and its coverage, 1 - T: S over
// the coverage (its light by the share each fog's colour has of it, lt/fog.glsl's fog_step_scatter), as the
// transparents' fog register takes it (xgpu_spirv.c's lt_fog_register)
vec3 fog_medium(vec3 scattered, float coverage)
{
    return pow(max(scattered, vec3(0.0)) / max(coverage, 1.0e-6), vec3(1.0 / 2.2));
}

// the pixel seen through the fog, in Halo's gamma (linear: its light; air: lt2's sun in the fog at the pixel,
// lt2_light_both's). Composited in linear light, as light adds: the point's light by T plus the light the medium
// scatters toward the eye, S. Halo's fog pass lerps in its framebuffer's gamma instead (an era's limit, as its
// passes added there); with that lerp (#1860) a fog of coverage f over a surface showed f of the fog's colour in
// gamma, which over a surface darker than the medium is less than the medium's light makes it: Blood Gulch's
// aerial haze over its cliffs was gone (the 2026-12-06 playtest's 17.06.11). How bright the medium is where it
// stands in shadow is its lighting's (lane V), and a level whose mist the eye stands in under cover is given its
// share of Classic's flat brightness in port/linux/game/lt_fog_levels.c
vec3 fogged_linear(ivec2 pixel, uvec4 words, vec3 linear, vec3 air)
{
    vec3 seen = max(linear, vec3(0.0));
    // (lt2, sizes.y 1: lt2_light_both's air, the light the air scatters toward the eye at the pixel that the grid's fog
    // does not hold: the projectors' beams (lt/lt2_volume_sun.comp), in clear air as in fog, and where the window has
    // fog the first sun along the pixel's own ray where the grid's cells do not agree)
    vec3 air_light = air;
    // (no grid this frame, the stand-in: the indirect light off, which draws no grid; or no fog)
    if (textureSize(lt_grid, 0).x < 3 * GRID_WIDTH)
        return max(seen + air_light, vec3(0.0));
    int last = GRID_HEIGHT * GRID_DEPTH;
    Fog fog = Fog(texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL, last), 0), texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 1,
        last), 0), texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 2, last), 0));
    vec4 screen_ramp = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 4, last), 0);
    bool screened = fog_screen_present(screen_ramp) && pass.fog_screen_count.x > 0.5;
    if (!fog_present(fog) && !screened)
        return max(seen + air_light, vec3(0.0));
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = (words.w & 0xFFFFu) == RECEIVER_FIRST_PERSON && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    vec3 eye = pass.camera[0].xyz;
    vec3 p = eye + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, t)) *
        uintBitsToFloat(words.z);
    float z;
    camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - eye, 1.0, z);
    if (fog_present(fog))
    {
        // (the medium's own light at the pixel: what Halo's fog shows there, each fog's colour by its share of the
        // pixel's exact coverage (fog_shares), times the light in the air over the open air's, lane V's cells'
        // (fog_light_ratio). Not the cells' in-scattered light itself: past the surface a column's points are under
        // it, the planar fog's share deeper there, so the light read between a slice before the surface and one after
        // it took the after's planar colour by how far into the slice the surface was, and the colour swung at every
        // slice, bands across c10's swamp)
        float transmittance = fog_transmittance(fog, eye, p, z);
        vec2 shares = fog_shares(fog_coverage(fog, eye, p, z), fog_eye_share_given(fog, eye));
        vec3 atm_col = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 5, last), 0).rgb;
        vec3 pln_col = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 6, last), 0).rgb;
        vec3 scattered = (atm_col * shares.x + pln_col * shares.y) *
            fog_light_ratio(z);
        // (lt2, sizes.y 1: lane V's first sun along the lighting texels' own rays about the pixel where the grid's
        // cells do not agree on it, the difference from their blend, and the beams: lt/lt2_volume_sun.comp,
        // lt2_light_both's air)
        scattered = max(scattered + air_light, vec3(0.0));
        seen = transmittance * seen + max(scattered, vec3(0.0));
    }
    else
        seen = max(seen + air_light, vec3(0.0));
    if (!screened)
        return seen;
    // (the fog screen over it, as Halo draws it over the fogged picture: its coverage N R, its light N R times its
    // colour, as the fog's: the cells' light over the cells' own share, lane V's in the quarter's r)
    float noise = fog_screen_noise(screen, size), ramp = fog_screen_ramp(screen_ramp, z);
    vec4 screen_cells = fog_cells(z, 3);
    return (1.0 - noise * ramp) * seen + noise * ramp * max(screen_cells.gba, vec3(0.0)) /
        max(screen_cells.r, 1.0e-6);
}

// a pixel the compose does not light (no surface of the material pass's) as (its colour by its coverage, its
// coverage), blended over what is there:
// - the window's clear, where the game drew no sky before the compose (pass.fog_screen_count.z 1): Halo clears the
//   window to the atmospheric fog's colour (rasterizer_xbox.c's rasterizer_window_begin), the colour of the fog at
//   the far clip, where its fog ends the view; with the light in the air that colour times the air's light over the
//   open air's at the far clip there (fog_light_ratio), as the fog over the surfaces before it is. Left the game's,
//   the far trees faded to the medium's colour under c10's canopy and the clear between them showed Classic's,
//   brighter, in hard-edged patches;
// - then Halo's fog screen over it (its layers blend over the whole window, and its ramp's pre-pass draws no surface
//   there, so the layers' whole coverage N falls on it, R 1), its colour the medium's at the far clip (fog_medium).
//   With the ray-traced lighting the layers are the medium's (xgpu_vulkan_stream.c's fog_screen_take) and the game
//   draws none of them: without this, where nothing is drawn the screen was missing
vec4 fog_undrawn(ivec2 pixel, vec3 sky_air, bool pt_mode, bool rr_target, bool linear_hdr, float exposure,
    out bool clear_applied)
{
    clear_applied = false;
    if (textureSize(lt_grid, 0).x < 3 * GRID_WIDTH)
        return vec4(0.0);
    int last = GRID_HEIGHT * GRID_DEPTH;
    Fog fog = Fog(texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL, last), 0), texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 1,
        last), 0), texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 2, last), 0));
    float far = texelFetch(lt_grid, ivec2(1, last), 0).y;
    vec4 screen_ramp = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 4, last), 0);
    bool clear = pass.fog_screen_count.z > 0.5 && fog_present(fog);
    bool screened = fog_screen_present(screen_ramp) && pass.fog_screen_count.x > 0.5;
    vec4 over = vec4(0.0);
    if (clear)
    {
        clear_applied = true;
        // Apply signed volume_sun correction + sky beams in linear space before gamma so open
        // canyon sky behind cliffs cancels coarse 24px froxel stairsteps cleanly.
        vec3 atm_col = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 5, last), 0).rgb;
        vec3 clear_lin = max(atm_col * fog_light_ratio(far) + sky_air, vec3(0.0));
        if (linear_hdr)
        {
            clear_lin *= exposure;
            if (any(isnan(clear_lin)) || any(isinf(clear_lin)))
                clear_lin = vec3(0.0);
            over = vec4(clamp(clear_lin, vec3(0.0), vec3(512.0)), 1.0);
        }
        else
        {
            if (pt_mode)
                clear_lin = pt_shoulder(clear_lin * exposure, rr_target);
            over = vec4(pow(max(clear_lin, vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
        }
    }
    if (screened)
    {
        vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
        vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
        float noise = fog_screen_noise(screen, size);
        vec4 cells = fog_cells(far, 3);
        if (linear_hdr)
        {
            vec3 screen_lin = max(cells.gba, vec3(0.0)) / max(cells.r, 1.0e-6);
            over = vec4(clamp(noise * screen_lin + (1.0 - noise) * over.rgb, vec3(0.0), vec3(512.0)),
                noise + (1.0 - noise) * over.a);
        }
        else
        {
            // (premultiplied: the screen's colour by its coverage over what is under it, the clear's colour if taken)
            over = vec4(noise * fog_medium(cells.gba, cells.r) + (1.0 - noise) * over.rgb, noise + (1.0 - noise) * over.a);
        }
    }
    return over;
}

// a term's light in Halo's gamma (its framebuffer's, x^(1 / 2.2); signed: a model's emission may be): classic adds its
// passes there, not in linear light. Its lightmap pass adds the self-illumination to the lightmap's light in its
// combiners and the texture pass multiplies the sum by the texture; the specular passes and the reflection pass add
// their colour to the framebuffer (D3DBLEND_ONE, D3DBLEND_DESTALPHA by ONE: rasterizer_xbox_environment.c's
// _specular_light_draw, _specular_lightmap_draw, _reflection_draw); a model's one pass adds its reflection to its lit
// texture in its combiners. So with lt2 each term (the lit surface, its emission, the lights' highlight, the
// reflection) is taken to Halo's gamma, the terms added there and the sum taken back to linear light:
//   linear = (g(diffuse * diffuse_albedo) + g(emission) + g(highlight * specular_pass_albedo)
//             + g(reflected * specular_albedo))^2.2,  g(x) = x^(1 / 2.2)
// which is classic's pixel where lt2's terms are classic's. Added in linear light instead, a term as bright as the lit
// surface under it added 2^(1 / 2.2) - 1 = 37% of it where classic adds 100% (a50's Covenant metal: its pink and
// purple, the cube term's, all but lost; docs/lt2-findings.md, "Classic adds its passes in its gamma")
vec3 halo_gamma(vec3 x)
{
    return sign(x) * pow(abs(x), vec3(1.0 / 2.2));
}

// Triangular-PDF Interleaved Gradient Noise dither (Jimenez 2014) at 1 LSB of 8-bit SDR
// to eliminate color banding in smooth sky, fog and gradient transitions. Disabled when
// writing the high-bit-depth invertible target feeding Ray Reconstruction (LT2_READ_PT_RR).
float compose_dither(vec2 pixel)
{
    float n = fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
    float tri = n * 2.0 - 1.0;
    tri = sign(tri) * (1.0 - sqrt(max(1.0 - abs(tri), 0.0)));
    return tri * (1.0 / 255.0);
}

vec3 compose_apply_dither(vec3 rgb, vec2 pixel)
{
    float d = compose_dither(pixel);
    return max(rgb + d * min(rgb * 255.0, vec3(1.0)), vec3(0.0));
}

void main()
{
    out_rr_diffuse = vec4(vec3(0.5), 0.0);
    out_rr_specular = vec4(0.0, 0.0, 0.0, 1.0);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    uint mode_flags = uint(max(pass.fog_screen_count.w, 0.0) + 0.5);
    bool linear_hdr = (mode_flags & 1u) != 0u;
    bool no_spec_half = (mode_flags & 2u) != 0u;
    vec4 decal = vec4(0.0);
    if (pass.sizes.x == 1)
    {
        decal = texelFetch(decals, pixel, 0);
        if (decal.a <= 0.0)
            discard;
    }
    vec4 albedo = texelFetch(diffuse_albedo, pixel, 0);
    uvec4 words = texelFetch(inputs, pixel, 0);
    if (albedo.a < 0.5 || words.z == 0u)
    {
        // (no surface of the compose's: the clear's fog and the fog screen over it, blended, fog_undrawn; not again
        // at the decals' pixels; plus signed volume_sun correction on clears & spotlight beams in the sky)
        bool have_sky_read = (pass.sizes.x == 0 && pass.sizes.y == 1);
        Lt2Read sky_read;
        vec3 sky_air = vec3(0.0);
        bool pt_mode = false;
        bool rr_target = false;
        float sky_exposure = 1.0;
        if (have_sky_read)
        {
            sky_read = lt2_read_parameters();
            pt_mode = (sky_read.flags & LT2_READ_PT) != 0u;
            rr_target = (sky_read.flags & LT2_READ_PT_RR) != 0u;
            sky_exposure = sky_read.exposure;
            // Only fetch signed sky sun-in-fog correction when fog_undrawn will actually paint a fog clear;
            // drawn skyboxes (pass.fog_screen_count.z <= 0.5) never read LT2_VOLUME_GRID.
            if (pass.fog_screen_count.z > 0.5)
                sky_air = lt2_read_sky_air(sky_read, pixel);
        }
        bool clear_applied = false;
        vec4 over = pass.sizes.x == 1 ? vec4(0.0) :
            fog_undrawn(pixel, sky_air, pt_mode, rr_target, linear_hdr, sky_exposure, clear_applied);
        if (have_sky_read && !clear_applied)
        {
            vec3 sky_beams = lt2_read_sky_beams(sky_read, pixel);
            if (any(greaterThan(sky_beams, vec3(1.0e-5))))
            {
                vec3 beam = sky_beams * sky_exposure;
                // Smoothly taper microscopic glow tails before gamma encoding so additive blending
                // onto dark drawn skyboxes (e.g. b40 chasm) never blows up faint edges via pow(x, 1/2.2).
                beam *= smoothstep(0.0, 0.012, lt2_read_luminance(beam));
                if (linear_hdr)
                {
                    vec3 out_lin = over.rgb + beam;
                    if (any(isnan(out_lin)) || any(isinf(out_lin)))
                        out_lin = vec3(0.0);
                    over.rgb = clamp(out_lin, vec3(0.0), vec3(512.0));
                    result = over;
                    return;
                }
                if (pt_mode)
                    beam = pt_shoulder(beam, rr_target);
                vec3 over_lin = over.a > 0.0 ? pow(max(over.rgb, vec3(0.0)), vec3(2.2)) : vec3(0.0);
                over.rgb = pow(max(over_lin + beam, vec3(0.0)), vec3(1.0 / 2.2));
                if (!rr_target)
                    over.rgb = compose_apply_dither(over.rgb, gl_FragCoord.xy);
                result = over;
                return;
            }
        }
        if (!(over.a > 0.0))
            discard;
        if (!rr_target && !linear_hdr)
            over.rgb = compose_apply_dither(over.rgb, gl_FragCoord.xy);
        result = over;
        return;
    }
    // decal was already early-fetched & tested at top of main() when pass.sizes.x == 1.
    out_rr_diffuse = vec4(clamp(albedo.rgb, vec3(0.0), vec3(1.0)), 1.0);
    out_rr_specular = vec4(0.0, 0.0, 0.0, 1.0);
    // (lt2, sizes.y 1: its light at the pixel from the lighting's resolution, both halves, lt/lt2_light_read.glsl; else
    // the bound light at the pixel)
    vec4 diffuse_light, reflected_light = vec4(0.0);
    vec3 air = vec3(0.0);
    Lt2Read read;
    if (pass.sizes.y == 1)
    {
        read = lt2_read_parameters();
        if ((read.flags & LT2_READ_PT) != 0u && (read.flags & LT2_READ_PT_DEFAULT_LIGHT) != 0u)
        {
            // No-lattice skybox map (e.g. ui.map): compose directly from Halo's classic model_still_light()
            // + emission without PT reflections or shoulder curve so the 3D Halo ring stays clean.
            vec4 sp = texelFetch(specular_pass_albedo, pixel, 0);
            vec3 em = texelFetch(emission, pixel, 0).rgb;
            vec3 base_lit = (sp.a < MODEL_STILL_BELOW ? pow(max(sp.rgb, vec3(0.0)), vec3(2.2)) : vec3(1.0)) * albedo.rgb;
            vec3 seen = fogged_linear(pixel, words, base_lit + max(em, vec3(0.0)), vec3(0.0));
            if (linear_hdr)
            {
                if (any(isnan(seen)) || any(isinf(seen)))
                    seen = vec3(0.0);
                result = vec4(clamp(seen, vec3(0.0), vec3(512.0)), 1.0);
                return;
            }
            vec3 out_rgb = pow(max(seen, vec3(0.0)), vec3(1.0 / 2.2));
            if ((read.flags & LT2_READ_PT_RR) == 0u)
                out_rgb = compose_apply_dither(out_rgb, gl_FragCoord.xy);
            result = vec4(out_rgb, 1.0);
            return;
        }
        lt2_light_both(read, pixel, diffuse_light, reflected_light, air);
    }
    else
        diffuse_light = texelFetch(light, pixel, 0);
    vec3 lit = max(diffuse_light.rgb + decal.rgb, vec3(0.0)) * albedo.rgb, emitted = texelFetch(emission, pixel, 0).rgb;
    if (pass.sizes.y == 1 && (read.flags & LT2_READ_PT) != 0u)
    {
        // The integrator returns E/pi for the diffuse lobe and outgoing radiance for the glossy lobe.
        // Both lobes, the surface's own light and the intervening medium are combined in scene-linear RGB.
        // Soft-compress ultra-bright direct emissives (> 1.2) so high-HDR lamps (e.g. b40 floor panels)
        // retain internal lens/bezel tonal separation instead of flattening into solid clipped islands.
        vec3 em = max(emitted, vec3(0.0));
        float em_peak = max(em.r, max(em.g, em.b));
        if (linear_hdr)
        {
            if (em_peak > 8.0)
            {
                float em_mapped = 8.0 + 24.0 * (em_peak - 8.0) / ((em_peak - 8.0) + 24.0);
                em *= em_mapped / em_peak;
            }
        }
        else if (em_peak > 1.2)
        {
            float em_mapped = 1.2 + 1.35 * log(1.0 + (em_peak - 1.2) / 1.35);
            em *= em_mapped / em_peak;
        }
        vec3 pt_refl = no_spec_half ? vec3(0.0) : max(reflected_light.rgb, vec3(0.0));
        vec3 radiance = lit + pt_refl + em;
        // Procedural path-traced wet blood puddle clearcoat & meniscus catchlight (lt/decal_blood.frag):
        // Driven purely by real path-traced room lighting (zero glow in darkness).
        if (pass.sizes.x == 1 && decal.a > 16.0)
        {
            float wet = clamp((decal.a - 16.0) * (1.0 / 240.0), 0.0, 1.0);
            radiance += pt_refl * (0.20 * wet + 0.16 * wet * wet);
        }
        vec3 seen = fogged_linear(pixel, words, radiance, air) * read.exposure;
        if (linear_hdr)
        {
            if (any(isnan(seen)) || any(isinf(seen)))
                seen = vec3(0.0);
            result = vec4(clamp(seen, vec3(0.0), vec3(512.0)), 1.0);
            return;
        }
        bool rr_target = (read.flags & LT2_READ_PT_RR) != 0u;
        seen = pt_shoulder(seen, rr_target);
        vec3 out_rgb = pow(max(seen, vec3(0.0)), vec3(1.0 / 2.2));
        if (!rr_target)
            out_rgb = compose_apply_dither(out_rgb, gl_FragCoord.xy);
        result = vec4(out_rgb, 1.0);
        return;
    }
    vec3 linear = lit + emitted;
    // (lt2, sizes.y 1: each of classic's terms in Halo's gamma, added there: halo_gamma)
    vec3 halo = vec3(0.0);
    if (pass.sizes.y == 1)
        halo = halo_gamma(lit) + halo_gamma(emitted);
    // (lt2, sizes.y 1: the lights' highlight, the light image's left half's alpha (lt2_final: rgb radiance per unit of
    // the specular pass's albedo in the light's own hue, packed: lt/lt2_highlight.glsl), times that albedo: classic's
    // dynamic-light and sun specular, at its own albedo, not the reflection's)
    if (pass.sizes.y == 1)
    {
        vec4 specular_pass = texelFetch(specular_pass_albedo, pixel, 0);
        vec3 highlight = lt2_highlight_unpack(diffuse_light.a), albedo_s = max(specular_pass.rgb, vec3(0.0));
        // (a model's pixel: its still light as classic lights it, in Halo's gamma, in the specular pass's albedo's
        // place (lt/material_draw.frag's model_still_light, its a MODEL_STILL_MARK less the ambient's share f of it):
        // classic's v0 times its texture, g(A) v0, by R, lt2's light at the pixel over lt2's light at the points the
        // game sampled the object's lighting at (lane G's, the highlight's r, in its place: a model has no specular
        // pass): what reaches the pixel that did not reach them, a moving object's shadow on it; 1 where nothing
        // blocks. R taken to Halo's gamma as v0 is: a light R times brighter, R^(1 / 2.2) there. Lane G's occlusion by
        // the objects' proxies is not taken on top: R holds the objects' sun shadows, and the light from every side
        // was classic's (by it, b30's marines and a10's crewman 0.4 to 0.8 stops under classic; without it 0.1 to 0.4)
        // The lightmap's light along the radiosity normal by R; the ambient's and the light from below by lt2's light
        // from every side alone at the pixel over at the points (the highlight's b): a sun's shadow takes the
        // directional term, never the light from every side, which a surface turned from the sun keeps in classic as
        // in the shade. One R over both left the faces of a pod's cabin that turn toward the sun, its hull between,
        // at R near 0 with v0 their ambient and their sun, darker than the faces turned away, facet by facet
        // (a MODEL_STILL_MARK less that share f, 0 to 1)
        bool model_still = specular_pass.a < MODEL_STILL_BELOW;
        if (model_still)
        {
            float around = clamp(MODEL_STILL_MARK - specular_pass.a, 0.0, 1.0);
            halo += halo_gamma(albedo.rgb) * albedo_s * ((1.0 - around) * pow(clamp(highlight.r, 0.0, 4.0), 1.0 / 2.2) +
                around * pow(clamp(highlight.b, 0.0, 4.0), 1.0 / 2.2));
        }
        else if (specular_pass.a < 0.0)
            halo += halo_gamma(highlight * albedo_s);
        // (HALO_LT2_HIGHLIGHT_VIEW, sizes.z: 1 the highlight times the specular pass's albedo alone, 2 that albedo
        // alone (by 10), 3 the highlight alone (its radiance per unit albedo); black where the pixel has no specular
        // pass's albedo (not an environment shader's pixel: its a not -1))
        if (pass.sizes.z != 0)
        {
            vec3 shown = pass.sizes.z == 4 ? (model_still ? vec3(0.5 * highlight.r, highlight.g, 0.0) : vec3(0.0)) :
                specular_pass.a >= 0.0 || model_still ? vec3(0.0) : pass.sizes.z == 1 ? highlight * albedo_s :
                pass.sizes.z == 2 ? 10.0 * albedo_s : highlight;
            result = vec4(pow(max(shown, vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
            return;
        }
    }
    // (wide: twice the window's width, the reflections' radiance in its right half; lt2's always, read with its left)
    int half_width = textureSize(diffuse_albedo, 0).x;
    if (pass.sizes.y == 1)
    {
        halo += halo_gamma(max(reflected_light.rgb, vec3(0.0)) * texelFetch(specular_albedo, pixel, 0).rgb);
        linear = pow(max(halo, vec3(0.0)), vec3(2.2));
    }
    else if (textureSize(light, 0).x >= 2 * half_width)
        linear += max(texelFetch(light, pixel + ivec2(half_width, 0), 0).rgb, vec3(0.0)) *
            texelFetch(specular_albedo, pixel, 0).rgb;
    result = vec4(pow(max(fogged_linear(pixel, words, linear, air), vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
    // (lt2: the eye's adaptation, lt/lt2_final.comp's exposure, and with it a shoulder: past LT2_SHOULDER_KNEE of
    // white the light rolls off as a log, its slope 1 at the knee, white at LT2_SHOULDER_WHITE, the hue kept, so a hot
    // spot keeps its texture where it clipped flat. The shoulder by how far the eye stopped down (none at 1): a
    // picture with nothing past white is the one it was)
    if (pass.sizes.y == 1)
    {
        float exposure = read.exposure;
        if (exposure < 1.0)
        {
            const float knee = 0.6, white = 16.0, c = 13.3;
            vec3 shown = result.rgb * exposure;
            float m = max(max(shown.r, shown.g), shown.b);
            vec3 rolled = m > knee ? shown * ((knee + (1.0 - knee) * log(1.0 + c * (m - knee)) /
                log(1.0 + c * (white - knee))) / m) : shown;
            result.rgb = mix(shown, rolled, clamp((1.0 - exposure) * 4.0, 0.0, 1.0));
        }
    }
    if (!(pass.sizes.y == 1 && (read.flags & LT2_READ_PT_RR) != 0u))
        result.rgb = compose_apply_dither(result.rgb, gl_FragCoord.xy);
}
