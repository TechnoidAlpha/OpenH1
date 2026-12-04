// LT2_HIGHLIGHT.GLSL
//
// lt2: the lights' highlight carried in the light image's left half's alpha (lt2_final.comp writes it,
// lt2_scale_up.comp upsamples it, lt/compose.frag adds it times the specular pass's albedo): its rgb, linear radiance
// per unit of that albedo, the light's own hue (classic's specular pass took the light's brightness alone, for want
// of a combiner constant: an era limit, not copied), in the 32 bits of one float.
// Each channel an unsigned float of 5 exponent and 5 mantissa bits (R11G11B10's blue's form: 3% steps, 6.1e-5 to
// 64512), the three in 30 bits; the float's bits: 31 the payload's bit 29, 30 set, 29 clear, 28 to 0 its bits 0 to
// 28. So its exponent field (bits 23 to 30) is 128 to 191: always a normal, finite float, never NaN, Inf, zero or a
// denormal, which nothing between the writer and the readers can flush or sanitize (the light image is RGBA32F,
// written by imageStore and read by texelFetch; rt_bounce_add and the forward reflections read the left half's xyz,
// the right half's alpha). 0 none: the packed zero (bit 30 alone), which decodes to 0.

#ifndef LT2_HIGHLIGHT_GLSL
#define LT2_HIGHLIGHT_GLSL

// the smallest normal of the 5-bit exponent (2^-14), and the largest value kept (exponent 30, mantissa 31)
#define LT2_HIGHLIGHT_NORMAL 6.103515625e-05
#define LT2_HIGHLIGHT_MOST 64512.0

uint lt2_highlight_channel(float x)
{
    x = clamp(x, 0.0, LT2_HIGHLIGHT_MOST);
    if (!(x >= LT2_HIGHLIGHT_NORMAL))
        return min(uint(round(x / LT2_HIGHLIGHT_NORMAL * 32.0)), 32u);
    int e;
    float m = frexp(x, e);
    int exponent = e - 1 + 15;
    uint mantissa = uint(round((m * 2.0 - 1.0) * 32.0));
    if (mantissa >= 32u)
    {
        mantissa = 0u;
        exponent++;
    }
    if (exponent > 30)
        return (30u << 5) | 31u;
    return (uint(exponent) << 5) | mantissa;
}

float lt2_highlight_unchannel(uint v)
{
    uint exponent = (v >> 5) & 31u, mantissa = v & 31u;
    if (exponent == 0u)
        return float(mantissa) / 32.0 * LT2_HIGHLIGHT_NORMAL;
    return (1.0 + float(mantissa) / 32.0) * exp2(float(int(exponent) - 15));
}

float lt2_highlight_pack(vec3 rgb)
{
    if (any(isnan(rgb)))
        rgb = vec3(0.0);
    uint payload = lt2_highlight_channel(rgb.r) | (lt2_highlight_channel(rgb.g) << 10) |
        (lt2_highlight_channel(rgb.b) << 20);
    uint bits = (payload & 0x1FFFFFFFu) | (1u << 30) | ((payload >> 29) << 31);
    return uintBitsToFloat(bits);
}

vec3 lt2_highlight_unpack(float packed)
{
    uint bits = floatBitsToUint(packed);
    // (not one of ours: bit 30 clear or 29 set, an old 1.0 (0x3F800000 has 29 set) or 0: none)
    if ((bits & (1u << 30)) == 0u || (bits & (1u << 29)) != 0u)
        return vec3(0.0);
    uint payload = (bits & 0x1FFFFFFFu) | ((bits >> 31) << 29);
    return vec3(lt2_highlight_unchannel(payload & 1023u), lt2_highlight_unchannel((payload >> 10) & 1023u),
        lt2_highlight_unchannel((payload >> 20) & 1023u));
}

#endif
