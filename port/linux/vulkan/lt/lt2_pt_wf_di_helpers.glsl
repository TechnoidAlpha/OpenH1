// Keep the target at the surface that actually selected the sample. Rebuilding
// it with the receiver's material and an oct8 normal can miss a narrow highlight.
// DI_RES.w bits 16..28 and 31 are free even when a fallback kernel reads the
// reservoir. Keep M in the low half and the two visibility/lifetime flags intact.
// A positive float with 6 exponent bits (-36..27) and 8 fraction bits keeps
// the relative rounding error below 0.2% across the working range.
const uint WF_DI_TARGET_BIAS = (127u - 36u) << 8u;

uint wf_di_pack_target(float target)
{
    if (!(target > 0.0))
        return 0u;
    uint rounded = (floatBitsToUint(target) + 0x4000u) >> 15u;
    uint code = clamp(rounded, WF_DI_TARGET_BIAS + 1u, WF_DI_TARGET_BIAS + 0x3fffu) - WF_DI_TARGET_BIAS;
    return ((code & 0x1fffu) << 16u) | ((code & 0x2000u) << 18u);
}

float wf_di_source_target(uint meta)
{
    uint code = ((meta >> 16u) & 0x1fffu) | ((meta >> 18u) & 0x2000u);
    return code != 0u ? uintBitsToFloat((code + WF_DI_TARGET_BIAS) << 15u) : 0.0;
}
