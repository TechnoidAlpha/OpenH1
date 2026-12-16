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
//   S = sum over steps of (A ds_a + P ds_p) x L_sky(x) / L_open + (a_A ds_a + a_P ds_p) x lum(L_lamps(x))
// (ds the change of each fog's share, lt/fog.glsl's fog_shares, along the step; A, P the fogs' colours). L(x) is the
// light in the air at the cell, lane D's (lt/lt2_lights_air.comp: the suns through their shadows, deterministic rays
// from points spread through the cell; the still light from lane G's probes; the changing lights near it), as E(n) = e0 + e1 . n: e0 the light's
// mean over every direction (fluence over 4 pi: a sun of power P gives P / 4), e1 the first moment of its luminance.
// The phase function is Henyey-Greenstein's of a modest g, to its first order, p = (1 + 3 g cos) / (4 pi), which with
// e0 and e1 is exact for that order: the radiance scattered toward the eye along v is
//   L = e0 max(1 + (3 g / 2) (e1 . v) / lum(e0), 0)
// (a sun alone: P / 4 (1 + 3 g (d . v))). L_open is the open air's e0: the suns' P / 4 and the sky tag's mean
// radiance over the sphere (own.sky: xgpu_vulkan_lt2_sky_tag_mean, its dome and wide fills, as the lightmap tool, the
// bake and lane G's probes light the level; the same sky lane D's air takes past the probes), the same quantity as
// a cell's e0. Not the drawn sky map's mean: the probes inside the air are lit by the tag's sky, so the drawn sky's
// reference put the air in the shadows at a level of another light's (b40's night sky all but black, its dome not:
// the canyon's far fog in the moon's shadow dark). Averaged over where one looks the phase is isotropic, so open,
// unshadowed air shows exactly Halo's colour; air in a shadow keeps the still light's share (the haze under a canopy,
// in a doorway's shadow, darker), the air the sun reaches through a gap the shaft; a lamp lights the haze about it.
// a_A and a_P keep each tag colour divided by open-air luminance, limited in peak to unit scattering albedo.
// L(x) in two parts: the sky's and the suns' (the suns through their shadows, the probes' light less its lamps' share,
// the sky tag's past them), by channel over L_open, which is theirs: air lit by them takes their hue against the open
// air's (b40's canyon in the moon's shadow, lit by the sky tag's blue dome, blue); and the lamps' (the probes' lamps'
// share, lane G's, the changing lights; lane D's e1's a), by its luminance alone: air lit by lamps keeps Halo's fog
// colour. By channel, the lamps' light over the sky's gave c10's lamp-lit facility's blue fog the lamps' green.
// Where the frame has no light (no sun and a black sky), or lane D's air is off, L / L_open is 1: Halo's fog as drawn.
//
// The grid, the old one's: XGPU_LT_GRID_WIDTH x HEIGHT columns over the window, DEPTH slices of view distance
// logarithmic from the near clip to the far (camera[0].w, camera[1].w), 4 WIDTH x (HEIGHT DEPTH + 1) RGBA32F; a cell
// (x, y, s) at row s HEIGHT + y: x its e0 and 1 (live), x + WIDTH its e1 (lane D's, copied), x + 2 WIDTH the light
// in the fog from the eye to the cell's middle over the open air's (lt/lt2_volume_grid.comp) and the transmittance
// there, x + 3 WIDTH (the fog screen's share of its coverage before the cell's middle, R, and its in-scattered light
// by its noise); the last row: 0 the
// output's window corners, 1 the near and far clip, 2 to 4 the fog (struct Fog), 5 the open air's light and the
// atmosphere dominant, 6 the fog screen's ramp. No history, no noise: one deterministic function of the frame.

#ifndef LT2_VOLUME_GLSL
#define LT2_VOLUME_GLSL

#include "lt2_volume_read.glsl"

// lane D's light in the air (lt/lt2_lights_air.comp's AIR_IMAGE: 2 WIDTH wide, carrying temporally reprojected still
// froxel lighting plus live dynamic lights as e0 and e1; the stand-in where D drew none)
#define LT2_VOLUME_AIR (LT2_IMAGE_OWN_LIGHTS + 1)

// the dispatch's own (xgpu_vulkan_lt2_volume.c's struct volume_own), which a kernel declares before it includes
// lt2_common.glsl, as
//   #define LT2_OWN vec4 plane; vec4 atmospheric; vec4 planar; vec4 mode; vec4 screen; ivec4 corners; ivec4 sun;
//   vec4 sky;
// the fog (lt/fog.glsl's struct Fog); mode: x 1 lit (0: Halo's fog as drawn, L / L_open 1: the comparison), y the
// atmosphere dominant (lt/fog.glsl's fog_eye_share), z the phase function's g; screen: the fog screen's ramp
// (lt/fog.glsl's fog_screen_ramp; z 0 none); corners: the output's window corners (the draws' gl_FragCoord's); sun:
// x lane D's stamp of the first sun's visibility (0 none); sky: the sky tag's mean radiance (L_open's, above)
#ifndef LT2_OWN
#error "lt2_volume.glsl: declare the dispatch's own first"
#endif

Fog lt2_volume_fog()
{
    return Fog(own.plane, own.atmospheric, own.planar);
}

#endif
