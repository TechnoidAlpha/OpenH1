// Halo's hue-preserving PT display shoulder. On the way to RR only, continue
// on a tangent above radiance 2.6. The float target then retains bright
// Monte Carlo samples that the asymptote would round to white.
const float pt_knee = 0.8;
const float pt_join = 2.6;
const float pt_encoded_join = 0.98;
const float pt_tail_slope = 0.01;

vec3 pt_shoulder(vec3 light, bool intermediate)
{
    float peak = max(max(light.r, light.g), light.b);
    if (peak <= pt_knee)
        return light;
    float above = peak - pt_knee;
    float mapped = intermediate && peak > pt_join ? pt_encoded_join + (peak - pt_join) * pt_tail_slope :
        pt_knee + (1.0 - pt_knee) * above / (above + 1.0 - pt_knee);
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

vec3 pt_unshoulder(vec3 light)
{
    float peak = max(max(light.r, light.g), light.b);
    if (peak <= pt_knee)
        return light;
    float linear = peak >= pt_encoded_join ? pt_join + (peak - pt_encoded_join) / pt_tail_slope :
        pt_knee + (1.0 - pt_knee) * (peak - pt_knee) / (1.0 - peak);
    return light * (linear / peak);
}
