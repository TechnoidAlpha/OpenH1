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
