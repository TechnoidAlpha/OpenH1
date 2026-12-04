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

/* the narrow sky light light_index of sky sky_index (toward it: direction;
its tag colour and power) as the loaded BSP's lightmap shows it: k, by which
its power is taken; 1 where the bake does not tell (a weak fit, no
lightmap: logged once, never extrapolated). Measured once a BSP and light,
then kept */
float lt_sun_bake_k(long sky_index, long light_index, float const direction[3], float const color[3], float power);

#endif
