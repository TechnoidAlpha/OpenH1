#ifndef PT_FINISH_GLSL
#define PT_FINISH_GLSL
// Only selected environment shaders use reflection coverage as polish.
// Bit 31 selects the recipe. Bits 10..17 are free when there is no tint.
// The endpoints are perceptual roughness before footprint broadening.
float pt_finish(uint flags, float polished, float coverage)
{
    if ((flags & 0x80000000u) == 0u)
        return polished;
    float recess = float((flags >> 10u) & 255u) * (1.0 / 255.0);
    return mix(recess, polished, clamp(coverage, 0.0, 1.0));
}
#endif
