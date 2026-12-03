// LT2_DIRECT_LIGHTS.GLSL
//
// lt2, lane F (lt/lt2_direct.glsl, xgpu_vulkan_lt2.h): the changing lights at the tiles they reach (lt2_tiles.comp's
// lights' list, launched by its indirect dispatch after the suns' kernel: a work group a tile), added to the base the
// suns' kernel wrote there (the suns, the wide suns' and the still lamps' highlights). Each pixel: the changing lights
// of its own cell's list (lane D's lt2_lights_at at its point: what a pixel gets depends on where it is in the world,
// never on its tile, whose lights' union lit whole tiles in blocks before).
// Which lights a pixel traces is a smooth weight of its own, not a rank: t = smoothstep over a light's unshadowed light
// as a share of the pixel's strongest (LT2_DIRECT_TRACE_LOW to _HIGH), so a light's ray fades in and out with its
// light, with no edge where it changes rank. A light traced (t above 0, at most LT2_DIRECT_TRACED_MOST a pixel) is
// shadowed by its own ray in t's share; the rest of every light's light (1 - t) by the traced lights' mean visibility
// at the pixel (each's light by its weight): deterministic, no number drawn, no noise. Exact where the traced lights
// are all seen or all blocked; a weak light's shadow is its stronger neighbours'.
//
// The kernel's body. Where the RADV forms are taken (AMD's: xgpu_vulkan_lt2_direct.c's split), in three kernels by
// what their tiles hold (lt2_tiles.comp sorts each tile into one list), after the suns' kernels' base: the plain one
// (lt2_direct_plain.comp: no pixel of the first-person weapon, none with a highlight; LT2_DIRECT_NO_WEAPON,
// LT2_DIRECT_NO_SHINE), the shine one (lt2_direct_shine.comp: no weapon's pixel) and the full one
// (lt2_direct_full.comp: a tile with the weapon's pixels): each leaves out the code its tiles cannot need, so its
// registers are fewer (RDNA 3.5's 8 waves at 128 VGPRs). Elsewhere (NVIDIA's, faster as one dispatch) one kernel,
// lt2_direct.comp (LT2_DIRECT_WITH_SUNS), the suns and the changing lights at once. The same light at every pixel
// whichever kernel lights it. The includer defines LT2_DIRECT_LIST, its list's first word.

layout(local_size_x = LT2_TILE, local_size_y = LT2_TILE) in;

#define WORDS lt2_buffers[LT2_BUFFER_OWN_DIRECT].words

void main()
{
    uint tile = WORDS[LT2_DIRECT_LIST + gl_WorkGroupID.x];
    ivec2 pixel;
    if (!lt2_tile_pixel(tile, pixel))
        return;
    // (the split kernels, AMD's: the suns' kernel wrote the base here, before (the suns, the wide suns' and the still
    // lamps' highlights), and this one adds the changing lights alone, so it holds no sun's ray walk and fewer
    // registers. The single kernel, NVIDIA's (LT2_DIRECT_WITH_SUNS): it makes the base itself, as one dispatch)
    Lt2Receiver r;
    if (!lt2_receiver(pixel, r))
    {
#ifdef LT2_DIRECT_WITH_SUNS
        imageStore(lt2_float_out[LT2_IMAGE_DIRECT], pixel, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(lt2_float_out[LT2_IMAGE_SHINE], pixel, vec4(0.0));
        imageStore(lt2_float_out[LT2_IMAGE_DIRECT_STILL_SHINE], pixel, vec4(0.0));
#endif
        return;
    }
    // (the lobe's alpha; its normal and view made again at each light, not kept across the walks)
#ifdef LT2_DIRECT_NO_SHINE
    // (a tile none of whose pixels has a highlight: lt2_tiles.comp's test, lt2_shine_alpha 0 at each)
    float alpha = 0.0;
#elif defined(LT_RQ_PROCEED_FIRST)
    // (the RADV form's: the normal and view made again at each light, not kept across the walks)
    float alpha;
    {
        vec3 normal, v;
        alpha = lt2_shine_alpha(pixel, r, normal, v);
    }
#else
    // (the plain form's, NVIDIA's: made once, kept)
    vec3 normal, v;
    float alpha = lt2_shine_alpha(pixel, r, normal, v);
#endif
    vec3 direct = vec3(0.0), shine = vec3(0.0);
#ifdef LT2_DIRECT_WITH_SUNS
    vec3 base_shine, still_shine;
    vec4 base = lt2_direct_base(pixel, r, alpha, base_shine, still_shine);
#endif
    // (pass 1: the strongest light's unshadowed light at the pixel, the traced share's measure)
    uvec2 range = lt2_lights_at(r.p);
    float strongest = 0.0;
    LT2_DONT_UNROLL for (uint i = range.x; i < range.x + range.y; i++)
    {
        uint row = lt2_light_row(i);
        Lt2Light light = lt2_light_record(row);
        if (lt2_light_misses(light, r))
            continue;
        vec3 to;
        float short_by;
        vec3 e = lt2_light_at(light, lt2_light_more(row), r, to, short_by);
        float w = lt2_luminance(e);
        if (w > strongest && !isinf(w))
            strongest = w;
    }
    // (pass 2: each light's light and highlight, its traced share t by its own ray, the rest by the mean visibility;
    // what a traced light adds is made before its ray, so only that is kept across the walk)
    vec3 traced_light = vec3(0.0), traced_weight = vec3(0.0), rest_light = vec3(0.0);
    vec3 traced_shine = vec3(0.0), rest_shine = vec3(0.0);
    int traced = 0;
    LT2_DONT_UNROLL for (uint i = range.x; strongest > 0.0 && i < range.x + range.y; i++)
    {
        uint row = lt2_light_row(i);
        Lt2Light light = lt2_light_record(row);
        if (lt2_light_misses(light, r))
            continue;
        Lt2LightMore more = lt2_light_more(row);
        vec3 to;
        float short_by;
        vec3 e = lt2_light_at(light, more, r, to, short_by);
        float w = lt2_luminance(e);
        if (!(w > 0.0) || any(isinf(e)) || any(isnan(e)))
            continue;
        float t = smoothstep(LT2_DIRECT_TRACE_LOW, LT2_DIRECT_TRACE_HIGH, w / strongest);
        if (traced >= LT2_DIRECT_TRACED_MOST)
            t = 0.0;
        float lobe = 0.0;
        if (alpha > 0.0)
        {
#if defined(LT_RQ_PROCEED_FIRST) || defined(LT2_DIRECT_NO_SHINE)
            vec3 normal, v;
            lt2_shine_frame(r, normal, v);
#endif
            lobe = lt2_shine_lobe(normal, v, normalize(to - r.p), alpha);
        }
        rest_light += e * (1.0 - t);
        rest_shine += e * (lobe * (1.0 - t));
        if (t > 0.0)
        {
            vec3 lit = e * t;
            traced_weight += lit;
            vec3 seen = lt2_light_shadow(more, r, to, short_by);
            traced++;
            traced_light += lit * seen;
            traced_shine += lit * (lobe * seen);
        }
    }
    // (the traced lights' mean visibility, each channel's: their light seen over their light)
    vec3 mean_seen = vec3(traced_weight.r > 0.0 ? traced_light.r / traced_weight.r : 1.0,
        traced_weight.g > 0.0 ? traced_light.g / traced_weight.g : 1.0,
        traced_weight.b > 0.0 ? traced_light.b / traced_weight.b : 1.0);
    direct = traced_light + rest_light * mean_seen;
    shine = traced_shine + rest_shine * mean_seen;
    shine = any(isnan(shine)) || any(isinf(shine)) ? vec3(0.0) : max(shine, vec3(0.0));
    direct = any(isnan(direct)) || any(isinf(direct)) ? vec3(0.0) : max(direct, vec3(0.0));
#ifdef LT2_DIRECT_WITH_SUNS
    // (the base and the changing lights at once)
    if (lt2_direct_debug_shine())
        base.rgb = base_shine + still_shine;
    imageStore(lt2_float_out[LT2_IMAGE_SHINE], pixel, vec4(base_shine + shine, 1.0));
    imageStore(lt2_float_out[LT2_IMAGE_DIRECT_STILL_SHINE], pixel, vec4(still_shine, 1.0));
#else
    // (onto the base the suns' kernel wrote: the direct light's, its suns' visibility kept; the shine's)
    vec4 base = lt2_fetch(LT2_IMAGE_DIRECT, pixel);
    imageStore(lt2_float_out[LT2_IMAGE_SHINE], pixel, vec4(lt2_fetch(LT2_IMAGE_SHINE, pixel).rgb + shine, 1.0));
#endif
    imageStore(lt2_float_out[LT2_IMAGE_DIRECT], pixel,
        vec4(max(base.rgb + (lt2_direct_debug_shine() ? shine : direct), vec3(0.0)), base.a));
}
