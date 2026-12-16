// Pack the diffuse and glossy contributions from changing lights into the RGBA32F diffuse alpha.
// Each positive half retains its exponent and six mantissa bits. The negative float distinguishes
// this value from an RR hit distance, and its clear bit 30 decodes as zero in the legacy highlight pass.
bool pt_change_valid(float packed_value)
{
    return (floatBitsToUint(packed_value) & 0xffc00000u) == 0xbf000000u;
}

vec2 pt_change_unpack(float packed_value)
{
    uint bits = floatBitsToUint(packed_value);
    if (!pt_change_valid(packed_value))
        return vec2(0.0);
    return unpackHalf2x16(((bits & 2047u) << 4) | (((bits >> 11) & 2047u) << 20));
}

float pt_change_pack(vec2 value)
{
    uint halfs = packHalf2x16(clamp(value, vec2(0.0), vec2(65000.0)));
    return uintBitsToFloat(0xbf000000u | ((halfs >> 4) & 2047u) | (((halfs >> 20) & 2047u) << 11));
}
