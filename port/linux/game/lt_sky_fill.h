/*
LT_SKY_FILL.H

Where a sky light stops being a sun and is a fill: its angular diameter, one
bound for the light list (lt_lights_build.c's lt_sky_light_scale: a fill's
power its disk's radiance, a sun's an irradiance; the bakes' measurement is
there) and for the pass (xgpu_vulkan_lt.c: a sky light's kind, the terms'
split, HALO_LT_REAL_SKY's scale). Both are the replay's side, so this
header is too (tools/rt2_bench_hosts.py's NOT_RENDER_SIDE): the recordings
keep their key (not in lt_light_colour.h, which the game's side reads).
*/

#ifndef LT_SKY_FILL_H
#define LT_SKY_FILL_H

/* (19.9 degrees in radians: the bakes' 20 degrees less 0.1 degree, so that
a tag's 20 degrees stored a float's hair under it still counts as a fill) */
#define LT_SKY_FILL_NARROWEST 0.34732052f

#endif
