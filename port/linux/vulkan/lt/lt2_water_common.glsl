// LT2_WATER_COMMON.GLSL
//
// Shared radiance clamping helper for all water reflection shaders
// (lt2_reflect_water*.comp, lt2_pt_ser_water.rgen).
#ifndef LT2_WATER_COMMON_GLSL
#define LT2_WATER_COMMON_GLSL

// NaN/Inf-safe pure linear HDR exponential soft-knee luminance clamp (identity below 4.5,
// C1 smooth roll-off to 8.0; zero pt_shoulder / zero fireflies for DLSS-RR stability).
vec3 water_clamp_radiance(vec3 rad)
{
    rad = vec3(
        (isnan(rad.r) || isinf(rad.r)) ? 0.0 : max(rad.r, 0.0),
        (isnan(rad.g) || isinf(rad.g)) ? 0.0 : max(rad.g, 0.0),
        (isnan(rad.b) || isinf(rad.b)) ? 0.0 : max(rad.b, 0.0));
    float lum = dot(rad, vec3(0.2126, 0.7152, 0.0722));
    const float knee = 4.5;
    const float cap = 8.0;
    if (lum > knee)
    {
        float compressed = knee + (cap - knee) * (1.0 - exp(-(lum - knee) / (cap - knee)));
        rad *= compressed / max(lum, 1.0e-5);
    }
    return rad;
}

#endif // LT2_WATER_COMMON_GLSL
