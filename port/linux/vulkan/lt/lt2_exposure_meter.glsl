// LT2_EXPOSURE_METER.GLSL
//
// HALO_RT_AUTO_EXPOSURE's meter (xgpu_hdr.h's XGPU_HDR_CAMERA_KEY, xgpu_vulkan_exposure.c): each step-th pixel each
// way of the view's rectangle, its light (the frame's value made linear, as the tone map's hdr_camera takes it) as
// Rec. 709 luminance, counted into its view's histogram of log2 luminance: bin 0 black and what is under the range,
// bins 1 to bins - 1 the range evenly, what is over it the last. A pixel counts 4 at the view's centre, down to 2 at its
// edges and corners (the centre twice the edges). The sky is not metered (Halo's sky is art at a fixed brightness): a
// pixel the pre-pass drew no surface into (info.w 3, METER_INPUTS: surfaces its inputs, lt2's frame's, without
// XGPU_WORLD_AO_INPUT_PRESENT), else one the material pass drew none into (info.w 1: surfaces its diffuse albedo, the
// alpha under 0.5, as the compose tells the pixels it lights, lt/compose.frag), else one whose depth is the far plane's
// (info.w 2: surfaces the view's depth) is counted, with its weight, after the bins, for the share of surfaces alone (info.w 0: every pixel a
// surface's). A group counts into shared memory, then adds its counts to the view's.
// Included by lt2_exposure_meter.comp and lt2_exposure_meter_inputs.comp (METER_INPUTS: surfaces an unsigned image).
layout(local_size_x = 16, local_size_y = 16) in;

layout(set = 0, binding = 0) uniform sampler2D view;
#ifdef METER_INPUTS
layout(set = 0, binding = 3) uniform usampler2D surfaces;
#else
layout(set = 0, binding = 3) uniform sampler2D surfaces;
#endif
layout(set = 0, binding = 1, std430) buffer Bins
{
    uint bins[];
};
// (the views' states, xgpu_vulkan_exposure.c's: the third of a view's the value at its centre, for debug's log)
layout(set = 0, binding = 2, std430) buffer State
{
    vec4 state[];
};

layout(push_constant) uniform Meter
{
    // the rectangle metered (x0, y0, x1, y1: its pixels, the last ones excluded)
    ivec4 rect;
    // the step, the view's histogram's first bin, the bins (its sky's count after them), what surfaces is (above)
    ivec4 info;
    // log2 of the range's least and most, the view
    vec4 range;
} meter;

shared uint counts[65];

vec3 linear_of(vec3 value)
{
    vec3 v = max(value, vec3(0.0));
    return mix(pow((v + 0.055) / 1.055, vec3(2.4)), v / 12.92, lessThanEqual(v, vec3(0.04045)));
}

void main()
{
    uint local = gl_LocalInvocationIndex;
    int binned = meter.info.z;
    ivec2 at = meter.rect.xy + ivec2(gl_GlobalInvocationID.xy) * meter.info.x + meter.info.x / 2;

    if (local <= uint(binned))
        counts[local] = 0u;
    barrier();
    if (all(lessThan(at, meter.rect.zw)))
    {
        vec3 value = texelFetch(view, at, 0).rgb;
#ifdef METER_INPUTS
        // (the pre-pass's inputs: xgpu.h's XGPU_WORLD_AO_INPUT_PRESENT in y where it drew a surface, as the compose reads
        // it, lt/compose.frag's INPUT_PRESENT; info.w 3. Exclude first-person weapon/arms (owner 65535 in w & 0xFFFFu)
        // so melee swings and dark weapons crossing the center do not pump world exposure or shift the additive HUD.)
        uvec4 input_w = texelFetch(surfaces, at, 0);
        bool world_surface = input_w.z != 0u && (input_w.w & 0xFFFFu) != 65535u;
        vec4 surface = vec4(0.0, 0.0, 0.0, world_surface ? 1.0 : 0.0);
#else
        vec4 surface = texelFetch(surfaces, at, 0);
#endif
        ivec2 middle = meter.rect.xy + (meter.rect.zw - meter.rect.xy) / 2 / meter.info.x * meter.info.x +
            meter.info.x / 2;
        if (at == middle)
            state[3 * int(meter.range.z) + 2] = vec4(value, meter.info.w == 2 ? 1.0 - surface.r : surface.a);
        // (not a number, or infinite: not counted; the tone map shows them as 0 and its most)
        bool finite = !any(isnan(value)) && !any(isinf(value));
        vec3 lin_val = meter.range.w > 0.5 ? max(value, vec3(0.0)) : linear_of(value);
        float luminance = dot(lin_val, vec3(0.2126, 0.7152, 0.0722));
        vec2 size = vec2(meter.rect.zw - meter.rect.xy);
        vec2 off = (vec2(at - meter.rect.xy) + 0.5 - 0.5 * size) / (0.5 * size);
        uint weight = 2u + uint(2.0 * clamp(1.0 - dot(off, off), 0.0, 1.0) + 0.5);
        int bin = 0;

        if (((meter.info.w == 1 || meter.info.w == 3) && surface.a < 0.5) || (meter.info.w == 2 && surface.r >= 1.0))
            bin = binned;
        else if (luminance > 0.0 && log2(luminance) >= meter.range.x)
            bin = clamp(1 + int((log2(luminance) - meter.range.x) / (meter.range.y - meter.range.x) *
                float(binned - 1)), 1, binned - 1);
        if (finite)
            atomicAdd(counts[bin], weight);
    }
    barrier();
    if (local <= uint(binned) && counts[local] != 0u)
        atomicAdd(bins[meter.info.y + int(local)], counts[local]);
}
