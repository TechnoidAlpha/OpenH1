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

// Wave 40: 8-Byte (RG32_UINT) ReSTIR DI Reservoir Packing (-333 MB/frame at 4K).
//   r.x: [0..15]  lamp_index (0xFFFF = WF_DI_CLASS_NONE, else WF_DI_CLASS_STATIC)
//        [16..23] u (unorm8), [24..31] v (unorm8)
//   r.y: [0..15]  W (unsigned E6M10: bias 31, range [2^-30, 2^32], 0.05% precision)
//        [16..24] source_target (unsigned E6M3: bias 36, range [2^-35, 2^27])
//        [25..29] M (0..31)
//        [30]     VERIFIED_CLEAR
//        [31]     GI_DEFER
#define WF_DI_PACK_NONE       0xFFFFu
#define WF_DI_PACK_VERIFIED   0x40000000u
#define WF_DI_PACK_GI_DEFER   0x80000000u

uint wf_pack_e6m10(float v)
{
    if (!(v > 0.0) || isnan(v) || isinf(v))
        return 0u;
    uint bits = floatBitsToUint(v);
    int e = int((bits >> 23u) & 0xFFu) - 96;
    if (e <= 0)
        return 0u;
    if (e >= 63)
        return 0xFFFFu;
    return (uint(e) << 10u) | ((bits >> 13u) & 0x3FFu);
}

float wf_unpack_e6m10(uint p)
{
    uint c = p & 0xFFFFu;
    if (c == 0u)
        return 0.0;
    return uintBitsToFloat((((c >> 10u) + 96u) << 23u) | ((c & 0x3FFu) << 13u));
}

uint wf_pack_e6m3(float v)
{
    if (!(v > 0.0) || isnan(v) || isinf(v))
        return 0u;
    uint bits = floatBitsToUint(v);
    int e = int((bits >> 23u) & 0xFFu) - 91;
    if (e <= 0)
        return 0u;
    if (e >= 63)
        return 0x1FFu;
    return (uint(e) << 3u) | ((bits >> 20u) & 0x7u);
}

float wf_unpack_e6m3(uint p)
{
    uint c = p & 0x1FFu;
    if (c == 0u)
        return 0.0;
    return uintBitsToFloat((((c >> 3u) + 91u) << 23u) | ((c & 0x7u) << 20u));
}

uvec2 wf_di_pack_rg32(uint cls, uint idx, uint u_unorm16_pack, float W, float target, uint M,
    bool verified, bool gi_defer)
{
    bool valid = (cls == WF_DI_CLASS_STATIC) && (idx < WF_DI_PACK_NONE) && (W > 0.0) && !isnan(W) && !isinf(W);
    uint u8 = min(((u_unorm16_pack & 0xFFFFu) + 128u) >> 8u, 255u);
    uint v8 = min(((u_unorm16_pack >> 16u) + 128u) >> 8u, 255u);
    uint rx = valid ? ((idx & 0xFFFFu) | (u8 << 16u) | (v8 << 24u)) : WF_DI_PACK_NONE;
    uint ry = (valid ? wf_pack_e6m10(W) : 0u)
        | ((valid ? wf_pack_e6m3(target) : 0u) << 16u)
        | ((min(M, 31u) & 0x1Fu) << 25u)
        | ((valid && verified) ? WF_DI_PACK_VERIFIED : 0u)
        | (gi_defer ? WF_DI_PACK_GI_DEFER : 0u);
    return uvec2(rx, ry);
}

uint wf_di_rg32_M(uvec2 r)
{
    return (r.y >> 25u) & 0x1Fu;
}

uint wf_di_rg32_idx(uvec2 r)
{
    return r.x & 0xFFFFu;
}

float wf_di_rg32_W(uvec2 r)
{
    return wf_unpack_e6m10(r.y);
}

float wf_di_rg32_target(uvec2 r)
{
    return wf_unpack_e6m3(r.y >> 16u);
}

uint wf_di_rg32_cls(uvec2 r)
{
    return ((r.x & 0xFFFFu) < WF_DI_PACK_NONE && (r.y & 0xFFFFu) != 0u) ? WF_DI_CLASS_STATIC : WF_DI_CLASS_NONE;
}

uint wf_di_rg32_u16(uvec2 r)
{
    uint u8 = (r.x >> 16u) & 0xFFu;
    uint v8 = r.x >> 24u;
    return (u8 * 257u) | ((v8 * 257u) << 16u);
}
