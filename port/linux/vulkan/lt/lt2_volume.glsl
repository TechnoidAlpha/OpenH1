// LT2_VOLUME.GLSL
//
// lt2, lane V (xgpu_vulkan_lt2.h, docs/lt2.md): the lit air. Halo's own fog (lt/fog.glsl: the medium the window's fog
// record describes, the sky tag's atmospheric fog and the cluster's planar fog, read exactly) lit by the suns through
// their shadows and by the still light, on a grid of cells along the view (froxels), integrated along each pixel's
// ray. Included after lt2_common.glsl by lt/lt2_volume*.comp, each of which declares the dispatch's own first
// (LT2_VOLUME_OWN).
//
// Why it is Halo's fog and nothing new: Halo blends each seen point toward the fog's colour C by its coverage, c (1 -
// f) + C f, whatever the light; read as a medium (lt/fog.glsl) the coverage is 1 - T, and C is the colour of open air
// in the sky's light (the tags' colours track their maps' light). The lit air keeps that medium and that colour and
// only modulates each step's in-scattered light by the light at its place over the open air's:
//   S = sum over steps of (A ds_a + P ds_p) x L(x) / L_open
// (ds the change of each fog's share, lt/fog.glsl's fog_shares, along the step; A, P the fogs' colours), with
//   L(x)   = sum over suns of V_i(x) pi power_i p(cos theta_i)  +  the still light's mean radiance at x
//   L_open = sum over suns of power_i / 4                         +  the sky's mean radiance (lt/sky.glsl's sky_mean)
// (a sun's power is its E / pi, so its fluence over 4 pi is power / 4: an isotropic phase function's in-scattering;
// p the Henyey-Greenstein phase function of a modest g, whose mean over the view's directions is the isotropic 1 /
// (4 pi): averaged over where one looks, open air unshadowed shows exactly Halo's colour, L / L_open = 1). Shadowed
// air (V 0) keeps only the still light's share: the haze under a canopy or in a doorway's shadow is darker, and the
// air the sun reaches through a gap shows the shaft. The transmittance stays Halo's exactly: the surface's light is
// seen through the same coverage as the game draws. Where the frame has no light (no sun and a black sky) L / L_open
// is 1: Halo's fog as drawn.
//
// The grid: LT2_VOLUME_W x LT2_VOLUME_H columns over the window's corners (at the lighting's resolution), each the
// ray through its middle, LT2_VOLUME_D slices along the view's axis between zs and zf (the fog's start where only the
// atmospheric fog is, else the eye; the fogs' furthest distance), closer near the start (z_j = zs + (zf - zs)
// (j / D)^2). Images (lane V's own slots):
//   tiles  (LT2_VOLUME_W x LT2_VOLUME_H, RGBA32F): x the greatest view distance (along the axis) of the pixels of the
//          column's tile (a pixel with no surface: the far)
//   cells  (LT2_VOLUME_W x D * LT2_VOLUME_H, RGBA16F; cell (x, y, k) at texel (x, k H + y)): rgb L / L_open at the
//          slice's middle on the column's ray, a 1 where found (0: hidden behind every surface of the tile, or no fog
//          changes over the slice: no ray traced; the column carries the cell before's light over it)
//   sums   (the same layout): rgb S from the eye to the end of slice k on the column's ray
// No history, no noise: every cell's light is one deterministic function of the frame (its middle, one shadow ray to
// each sun's middle), the same frame to frame where nothing moves; nothing for DLSS Super Resolution to clean.

#ifndef LT2_VOLUME_GLSL
#define LT2_VOLUME_GLSL

#include "fog.glsl"

#define LT2_VOLUME_W 160
#define LT2_VOLUME_H 90
#define LT2_VOLUME_D 64
#define LT2_VOLUME_TILES (LT2_IMAGE_OWN_VOLUME + 0)
#define LT2_VOLUME_CELLS (LT2_IMAGE_OWN_VOLUME + 1)
#define LT2_VOLUME_SUMS (LT2_IMAGE_OWN_VOLUME + 2)
// the suns traced (more: unshadowed)
#define LT2_VOLUME_SUNS_TRACED 2
// how far a sun's shadow ray looks (lt/e1.frag's SUN_REACH)
#define LT2_VOLUME_SUN_REACH 4096.0
// the sun's blockers (lt/e1.frag's RT_MASK_SUN: the structure, the objects, the viewer's own body; not an object that
// casts no shadow)
#define LT2_VOLUME_MASK_SUN 0x0Bu

// the dispatch's own (xgpu_vulkan_lt2_volume.c's struct volume_own), which each kernel declares before it includes
// lt2_common.glsl, as
//   #define LT2_OWN vec4 plane; vec4 atmospheric; vec4 planar; vec4 range; vec4 mode;
// the fog (lt/fog.glsl's struct Fog), then range: x zs, y zf, z the atmosphere dominant (lt/fog.glsl's
// fog_eye_share), w the phase function's g; mode: x 1 lit (0: Halo's fog as drawn, L / L_open 1 everywhere: the
// comparison)
#ifndef LT2_OWN
#error "lt2_volume.glsl: declare the dispatch's own first"
#endif

Fog lt2_volume_fog()
{
    return Fog(own.plane, own.atmospheric, own.planar);
}

// slice boundary j's view distance (0 to D)
float lt2_volume_z(float j)
{
    float u = j / float(LT2_VOLUME_D);
    return own.range.x + (own.range.y - own.range.x) * u * u;
}

// a view distance's place among the boundaries (0 to D)
float lt2_volume_slice(float z)
{
    float u = clamp((z - own.range.x) / max(own.range.y - own.range.x, 1.0e-6), 0.0, 1.0);
    return sqrt(u) * float(LT2_VOLUME_D);
}

// the window's point (-1 to 1 over the corners) of a column's middle
vec2 lt2_volume_screen(ivec2 column)
{
    return (vec2(column) + 0.5) / vec2(LT2_VOLUME_W, LT2_VOLUME_H) * 2.0 - 1.0;
}

// a column's ray (not unit: one unit along the view's axis per unit of it, so eye + ray z is at view distance z)
vec3 lt2_volume_ray(vec2 screen)
{
    return camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, 1.0);
}

// the cells' texel of (column, slice)
ivec2 lt2_volume_texel(ivec2 column, int slice)
{
    return ivec2(column.x, slice * LT2_VOLUME_H + column.y);
}

// a pixel's view distance along the axis and its point (its owner's projection, as lt/compose.frag's fogged: the
// weapon's its own); false where the pre-pass drew none there
bool lt2_volume_pixel(ivec2 pixel, out float z, out vec3 p)
{
    uvec4 words = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel);
    z = 0.0;
    p = pass.camera[0].xyz;
    if ((words.y & LT2_INPUT_PRESENT) == 0u || any(lessThan(pixel, pass.corners.xy)) ||
        any(greaterThanEqual(pixel, pass.corners.zw)))
        return false;
    p = pass.camera[0].xyz + lt2_pixel_ray(pixel, words.w) * uintBitsToFloat(words.z);
    camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - pass.camera[0].xyz, 1.0, z);
    return true;
}

#endif
