// The host ranks lights before the shader evaluates them. Use the same
// gains for that ranking and for emitted power, including vehicle lamps.
// The original headlight illuminates the ground ahead at about 1/40
// of b30's sunlight. The gain keeps the beam visible in daylight.

#ifndef LT2_FLASHLIGHT_GAIN
#define LT2_FLASHLIGHT_GAIN 4.0
#endif
#ifndef LT2_GLOWING_GAIN
#define LT2_GLOWING_GAIN 4.5
#endif
#ifndef LT2_HEADLIGHT_GAIN
#define LT2_HEADLIGHT_GAIN 16.0
#endif

// Effective minimum aperture / near-field softening radii (world units) for
// smooth Lagarde/Frostbite finite-radius attenuation: 1 / (d^2 + r_eff^2).
// Preserves 96-99% long-range throw at 5-10 wu while eliminating point-blank
// 1/d^2 HDR whiteouts on close geometry (tree trunks, walls, fenders, gloves).
#ifndef LT2_HEADLIGHT_MIN_RADIUS
#define LT2_HEADLIGHT_MIN_RADIUS 0.95
#endif
#ifndef LT2_FLASHLIGHT_MIN_RADIUS
#define LT2_FLASHLIGHT_MIN_RADIUS 0.40
#endif
#ifndef LT2_SPOT_MIN_RADIUS
#define LT2_SPOT_MIN_RADIUS 0.15
#endif
#ifndef LT2_GLOWING_MIN_RADIUS2
#define LT2_GLOWING_MIN_RADIUS2 0.04
#endif
#ifndef LT2_GLOWING_MAX_RADIUS2
#define LT2_GLOWING_MAX_RADIUS2 0.25
#endif
#ifndef LT2_PROJECTILE_MIN_RADIUS2
#define LT2_PROJECTILE_MIN_RADIUS2 0.0225
#endif
#ifndef LT2_POINT_MIN_RADIUS2
#define LT2_POINT_MIN_RADIUS2 0.0144
#endif
