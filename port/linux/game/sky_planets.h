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

struct world_rt_sky_atmo;

/* Per-shader 3-bit sky part role encoded into draw_material[0]:
   bits 11..13 hold SKY_PART_ROLE_*, bit 22 holds SKY_PART_ROLE_MAGIC (0x400000u).
   Total value stays < 2^23 so IEEE-754 float32 round-tripping is bit-exact and
   bit 14 (SKY_PLANET_FLAG_MAGIC) still triggers sky_planet.frag for planets alone. */
enum
{
	SKY_PART_ROLE_SCENERY   = 0,
	SKY_PART_ROLE_CELESTIAL = 1,
	SKY_PART_ROLE_STARS     = 2,
	SKY_PART_ROLE_DOME      = 3,
	SKY_PART_ROLE_CLOUD     = 4,

	SKY_PART_ROLE_SHIFT     = 11,
	SKY_PART_ROLE_MASK      = 7,
	SKY_PART_ROLE_MAGIC     = (1 << 22),
};

void sky_planets_tags_loaded(void);
void sky_planets_tags_unloaded(void);
int sky_planets_shader_params(const void *shader, float out_params[8]);
int sky_planets_build_atmo(struct world_rt_sky_atmo *out);

#endif
