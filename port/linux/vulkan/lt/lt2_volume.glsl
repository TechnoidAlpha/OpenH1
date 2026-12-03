// LT2_VOLUME.GLSL
//
// lt2, lane V (xgpu_vulkan_lt2.h, docs/lt2.md): the lit air. Halo's own fog (lt/fog.glsl: the medium the window's fog
// record describes, the sky tag's atmospheric fog and the cluster's planar fog, read exactly) lit by the light in the
// air, laid out as the old pass's light grid's fog layers (xgpu.h's XGPU_LT_GRID_*, lt/indirect.glsl's grid_copy), so
// that what reads them is unchanged: the compose (lt/compose.frag's fogged: the surfaces seen through the fog and the
// fog screen) and the transparents (xgpu_spirv.c's lt_fog_register). Included after lt2_common.glsl.
//
// Why it is Halo's fog and nothing new: Halo blends each seen point toward the fog's colour C by its coverage, c (1 -
// f) + C f, whatever the light; read as a medium (lt/fog.glsl) the coverage is 1 - T, and C is the colour of open air
// in the sky's light (the tags' colours track their maps' light). The lit air keeps that medium and that colour, its
// transmittance exactly Halo's, and only modulates each step's in-scattered light by the light at its place over the
// open air's:
//   S = sum over steps of (A ds_a + P ds_p) x L(x) / L_open
// (ds the change of each fog's share, lt/fog.glsl's fog_shares, along the step; A, P the fogs' colours). L(x) is the
// light in the air at the cell, lane D's (lt/lt2_lights_air.comp: the suns through their shadows, one deterministic
// ray each; the still light from lane G's probes; the changing lights near it), as E(n) = e0 + e1 . n: e0 the light's
// mean over every direction (fluence over 4 pi: a sun of power P gives P / 4), e1 the first moment of its luminance.
// The phase function is Henyey-Greenstein's of a modest g, to its first order, p = (1 + 3 g cos) / (4 pi), which with
// e0 and e1 is exact for that order: the radiance scattered toward the eye along v is
//   L = e0 max(1 + (3 g / 2) (e1 . v) / lum(e0), 0)
// (a sun alone: P / 4 (1 + 3 g (d . v))). L_open is the open air's e0: the suns' P / 4 and the sky's mean radiance
// (lt/sky.glsl's sky_mean): the old pass's fog reference. Averaged over where one looks the phase is isotropic, so open,
// unshadowed air shows exactly Halo's colour; air in a shadow keeps the still light's share (the haze under a canopy,
// in a doorway's shadow, darker), the air the sun reaches through a gap the shaft; a lamp lights the haze about it.
// Where the frame has no light (no sun and a black sky), or lane D's air is off, L / L_open is 1: Halo's fog as drawn.
//
// The grid, the old one's: XGPU_LT_GRID_WIDTH x HEIGHT columns over the window, DEPTH slices of view distance
// logarithmic from the near clip to the far (camera[0].w, camera[1].w), 4 WIDTH x (HEIGHT DEPTH + 1) RGBA32F; a cell
// (x, y, s) at row s HEIGHT + y: x its e0 and 1 (live), x + WIDTH its e1 (lane D's, copied), x + 2 WIDTH the fog's
// in-scattered light from the eye to the cell's middle and the transmittance there, x + 3 WIDTH (0, the fog screen's
// in-scattered light by its noise); the last row: 0 the output's window corners, 1 the near and far clip, 2 to 4 the
// fog (struct Fog), 5 the open air's light and the atmosphere dominant, 6 the fog screen's ramp. No history, no noise:
// one deterministic function of the frame.

#ifndef LT2_VOLUME_GLSL
#define LT2_VOLUME_GLSL

#include "fog.glsl"
#include "sky.glsl"

#define LT2_VOLUME_W 160
#define LT2_VOLUME_H 90
#define LT2_VOLUME_D 64
#define LT2_VOLUME_ROWS (LT2_VOLUME_H * LT2_VOLUME_D + 1)
// the last row's first fog texel (lt/compose.frag's GRID_FOG_TEXEL)
#define LT2_VOLUME_FOG_TEXEL 2
// lane V's grid (its own slot), and lane D's light in the air (lt/lt2_lights_air.comp's AIR_IMAGE: 2 WIDTH wide, its
// e0 and e1; the stand-in where D drew none)
#define LT2_VOLUME_GRID (LT2_IMAGE_OWN_VOLUME + 0)
#define LT2_VOLUME_AIR (LT2_IMAGE_OWN_LIGHTS + 1)

// the dispatch's own (xgpu_vulkan_lt2_volume.c's struct volume_own), which a kernel declares before it includes
// lt2_common.glsl, as
//   #define LT2_OWN vec4 plane; vec4 atmospheric; vec4 planar; vec4 mode; vec4 screen; ivec4 corners;
// the fog (lt/fog.glsl's struct Fog); mode: x 1 lit (0: Halo's fog as drawn, L / L_open 1: the comparison), y the
// atmosphere dominant (lt/fog.glsl's fog_eye_share), z the phase function's g; screen: the fog screen's ramp
// (lt/fog.glsl's fog_screen_ramp; z 0 none); corners: the output's window corners (the draws' gl_FragCoord's)
#ifndef LT2_OWN
#error "lt2_volume.glsl: declare the dispatch's own first"
#endif

Fog lt2_volume_fog()
{
    return Fog(own.plane, own.atmospheric, own.planar);
}

// slice s's view distance (s + 0.5: a cell's middle; lt/indirect.glsl's grid_distance)
float lt2_volume_z(float s, float near, float far)
{
    return near * pow(far / near, s / float(LT2_VOLUME_D));
}

// the sky's mean radiance (lt/sky.glsl's sky_mean, read from LT2_IMAGE_SKY); 0 where the map is not made
vec3 lt2_volume_sky_mean()
{
    if (textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
        return vec3(0.0);
    return max(texelFetch(lt2_float[LT2_IMAGE_SKY], sky_level_texel(SKY_LEVELS, ivec2(0)), 0).rgb, vec3(0.0));
}

#endif
