// Keep the target at the surface that actually selected the sample. Rebuilding
// it with the receiver's material and an oct8 normal can miss a narrow highlight.
// DI_RES.w stores the target in bits 16..28 and 31. Keep M and visibility intact.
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

// Set to four for a fixed-budget replay comparison.
#ifndef WF_DI_STABLE_DRAWS
#define WF_DI_STABLE_DRAWS 2
#endif
#if WF_DI_STABLE_DRAWS < 2 || WF_DI_STABLE_DRAWS > 4
#error A static DI stream needs one global draw and one to three near draws.
#endif

// M is zero for rejected history. Keep the full budget on moving objects,
// narrow highlights, and surfaces with changing roughness.
int wf_di_static_draws(bool playable, uint owner, float roughness, float previous_roughness, uint previous_meta)
{
    bool stable = playable && owner == 0u && roughness >= 0.40 &&
        abs(previous_roughness - roughness) <= 0.08 &&
        (previous_meta & 0xffffu) >= 8u;
    return stable ? WF_DI_STABLE_DRAWS : 4;
}

// The near draws share 3/4 of the estimator. The last draw always uses
// the global table, even when a matching pixel needs only two draws.
// Without a near list every draw samples the same global distribution.
float wf_di_static_share(bool near, int draws, int draw)
{
    if (!near)
        return 1.0 / float(draws);
    return draw == draws - 1 ? 0.25 : 0.75 / float(draws - 1);
}

float wf_di_static_pdf(bool near, float listed, float powered)
{
    return near ? (0.75 * listed + 0.25 * powered) : powered;
}

// A fresh weighted draw over the receiver's changing lights. The probability
// of selecting i is t_i / sum(t). No history, cell PDF or static power enters
// this sum. Normalize the two lobes together before applying the total so a
// tiny target never requires a potentially overflowing total / target.
bool wf_di_offer(float target, float u, inout float total)
{
    total += target;
    return u * total < target;
}

// Single-uniform inverse-CDF reservoir step: preserves Uniform(0,1) across all candidates
// so one STBN scalar stratifies multi-light RIS cleanly across neighboring pixels.
bool wf_di_offer_stbn(float w, inout float u, inout float total)
{
    float prev = total;
    total += w;
    float scaled = u * total;
    if (scaled < w)
    {
        u = clamp(scaled / max(w, 1.0e-30), 0.0, 0.99999994);
        return true;
    }
    u = clamp((scaled - w) / max(prev, 1.0e-30), 0.0, 0.99999994);
    return false;
}

vec3 wf_di_resolve(vec3 lobe, float target, float total, vec3 transmission)
{
    return (lobe / target) * total * transmission;
}
