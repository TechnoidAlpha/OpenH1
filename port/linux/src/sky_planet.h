/*
SKY_PLANET.H

The menu sky's planet (ui.map's sky\planets\threshold space) as a lit
sphere (sky_planet.c): baked once from the sprite's own bitmap as the game has
loaded it, into the image drawn in the sprite's place (sky_layers.c registers
it with the sky's other layers, under display.menu_galaxy).
*/

#ifndef SKY_PLANET_H
#define SKY_PLANET_H

#include <stdint.h>

/* the baked image's side for a sprite of source_size texels */
unsigned long sky_planet_size(unsigned long source_size);
/* the sphere baked from the sprite's first level (source_size square, ARGB
words, its rows top first), turned by spin radians about its axis (0: as the
original), its relief this strong (bump: 0 none, as the original, to 2),
into rgba (sky_planet_size(source_size) square, RGBA bytes): nonzero if baked,
0 if out of memory. Evaluated once, on the CPU: a spin, a bump or moved lights
mean another bake, from the same sprite. */
int sky_planet_bake(const uint32_t *argb, unsigned long source_size, float spin, float bump, unsigned char *rgba);

#endif
