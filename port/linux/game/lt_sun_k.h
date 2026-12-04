/*
LT_SUN_K.H

The ray-traced lighting's narrow suns at the strength the level's own bake
gave them (lt_sun_k.c): k, the share of the sky tag's colour x power the
lightmap tool's lightmaps show for that sun, measured from the loaded BSP's
own lightmap at its first use. Render-only: it reads the structure, its
lightmap pages and the structure's collision, nothing the simulation keeps.
*/

#ifndef LT_SUN_K_H
#define LT_SUN_K_H

struct lt_input_sky_light;

/* the narrow sky light which of a sky's count lights (lt_lights_inputs.h's:
the others its fills) as the loaded BSP's lightmap shows it: k, by which
its power is taken; 1 where the bake does not tell (a weak fit, a model
that does not hold, no lightmap: logged, never extrapolated). Measured once
a BSP and light, then kept */
float lt_sun_bake_k(long sky_index, int which, int count, struct lt_input_sky_light const *lights);

#endif
