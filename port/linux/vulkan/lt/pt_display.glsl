// The forward passes blend into a shouldered image. Join its intermediate
// encoding to a tangent where the inverse slope reaches 8. This preserves
// HDR for RR while limiting amplification of additive overlays.
const float pt_knee = 0.8;
const float pt_tail_slope = 0.125;
const float pt_encoded_join = 1.0 - (1.0 - pt_knee) * sqrt(pt_tail_slope);
const float pt_join = pt_knee + (1.0 - pt_knee) * (pt_encoded_join - pt_knee) / (1.0 - pt_encoded_join);
// Cap intermediate encoded peak so pt_unshoulder stays safely below FP16 max (65504.0)
// and RGBA16F LT2_IMAGE_COMPOSE_OUT never feeds +Inf/NaN into NVIDIA DLSS-RR.
const float pt_intermediate_max = 8000.0;

vec3 pt_shoulder(vec3 light, bool intermediate)
{
    if (any(isnan(light)))
        return vec3(0.0);
    light = clamp(light, vec3(0.0), vec3(65504.0));
    float peak = max(max(light.r, light.g), light.b);
    if (peak <= pt_knee)
        return light;
    float above = peak - pt_knee;
    float mapped = intermediate && peak > pt_join
        ? min(pt_encoded_join + (peak - pt_join) * pt_tail_slope, pt_intermediate_max)
        : pt_knee + (1.0 - pt_knee) * above / (above + 1.0 - pt_knee);
    vec3 out_rgb = light * (mapped / peak);
    if (!intermediate && peak > 1.8)
    {
        // Smooth filmic highlight desaturation on ultra-bright HDR peaks (> 1.8) while keeping
        // the max channel exactly equal to `mapped` (preserving pt_unshoulder bloom extraction):
        // hot lamps transition cleanly to incandescent white instead of flat posterized yellow islands.
        float desat = 0.62 * (1.0 - exp(-(peak - 1.8) * 0.26));
        out_rgb = mix(out_rgb, vec3(mapped), desat);
    }
    return out_rgb;
}

vec3 pt_unshoulder(vec3 light, bool intermediate)
{
    if (any(isnan(light)))
        return vec3(0.0);
    light = clamp(light, vec3(0.0), vec3(65504.0));
    float peak = max(max(light.r, light.g), light.b);
    if (peak <= pt_knee)
        return light;
    float linear = intermediate && peak >= pt_encoded_join
        ? min(pt_join + (peak - pt_encoded_join) / pt_tail_slope, 65504.0)
        : pt_knee + (1.0 - pt_knee) * (peak - pt_knee) / max(1.0 - peak, 1e-6);
    return min(light * (linear / peak), vec3(65504.0));
}
