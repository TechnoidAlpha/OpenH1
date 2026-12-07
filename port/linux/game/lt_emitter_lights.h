/*
LT_EMITTER_LIGHTS.H

The ray-traced lighting's lights of the placed emitters that have none
(dynamic_lights.c's dynamic_lights_datumless): scenery whose glow is its
attached effects' or particle systems' sprites alone, with no light tag.
The sprites are lit as nothing (lt2 drops owner-less lamps, #1802), and
Halo's content was not made to emit real light, so each kind is decided
here, by hand, with its reason: whether it emits, its light's colour and
its power. Only the colour is measured (the mean of its sprites' bitmap,
linear: tag data); the power is authored (E / pi units, linear, as lane
D's lights: a reach of sqrt(power / 1e-3) world units). The light is a
point at the first effect or particle system attachment's marker, steady
(a flickering sprite's mean): with its object still
(world_rt_source_still) it is one of the bake's still lights, at no cost
a frame.

Kinds left dark, by decision:
  scenery\emitters\heavysmoke      alpha-blended grey smoke: no light source
  scenery\emitters\coolant bubble  alpha-blended bubbles: they show the light
                                   about them, they give none
  levels\a50\devices\grav_lift_particles  its sprites' mean is 3e-4: nothing
                                   to give; the lift's cards are lit
*/

#ifndef LT_EMITTER_LIGHTS_H
#define LT_EMITTER_LIGHTS_H

struct lt_emitter_light
{
	/* the object's definition (its tag path, backslashes, any case) */
	char const *object;
	/* its colour (linear; its luminance taken out) and power's luminance */
	float colour[3];
	float power;
};

static struct lt_emitter_light const lt_emitter_lights[] = {
	/* (c10, c20, d20, d40: additive green drops falling from the marker;
	sprite mean 0.020 0.065 0.003. A dim glow a few units across) */
	{ "scenery\\emitters\\glowingdrip\\glowingdrip", { 0.0198f, 0.0652f, 0.0026f }, 0.04f },
	/* (a10, c10, d40: additive orange sparks in bursts; sprite mean of the
	trail and impact 0.042 0.023 0.011. Their mean light, steady) */
	{ "scenery\\emitters\\sparks spurt\\sparks spurt", { 0.0418f, 0.0229f, 0.0113f }, 0.03f },
	/* (a10: an additive flame with no light, where its sibling
	burning_flame has one; sprite mean 0.034 0.018 0.003) */
	{ "scenery\\emitters\\burning_flame_nondynamic\\burning_flame_nondynamic", { 0.0339f, 0.0185f, 0.0026f }, 0.3f },
	/* (c10: the MRI machine's additive lightning flashes; sprite mean 0.051
	0.071 0.069. Their mean, steady: the flash itself stays drawn) */
	{ "levels\\c10\\scenery\\mri lightning\\mri lightning", { 0.0506f, 0.0711f, 0.0686f }, 0.08f },
};

#endif
