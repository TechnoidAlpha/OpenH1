/*
SKY_PLANETS.H

4K procedural atmospheric planets & moons across all levels (F8 #8):
classifies planet/moon shaders in the loaded scenario's skies, performs a
one-time CPU bitmap analysis to fit disc bounds, sun phase direction and
gas-giant cloud-band tilt, and supplies per-draw parameters to the Vulkan
sky_planet.frag shader.
*/

#ifndef SKY_PLANETS_H
#define SKY_PLANETS_H

void sky_planets_tags_loaded(void);
void sky_planets_tags_unloaded(void);
int sky_planets_shader_params(const void *shader, float out_params[8]);

#endif
