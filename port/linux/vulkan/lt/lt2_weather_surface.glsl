// LT2_WEATHER_SURFACE.GLSL
//
// Shared GPU helpers for Unified RT Weather (Rain + Snow):
//   - Wind-aligned 4-tap PCF roof occlusion (LT2_IMAGE_WEATHER_ROOF)
//   - Organic world-space puddle mask & damped dual-crest concentric raindrop ripples
//   - Clean PBR wet surface modifier (lt2_weather_apply_surface) ready for Hybrid reflect,
//     water reflections, and Wavefront PT primary/secondary shading.
//
// Depends only on lt2_common.glsl.

#ifndef LT2_WEATHER_SURFACE_GLSL
#define LT2_WEATHER_SURFACE_GLSL

#define LT2_WEATHER_ROOF_SIZE 256.0
#define LT2_WEATHER_RIPPLE_CELL0 0.42
#define LT2_WEATHER_RIPPLE_CELL1 0.68

vec3 lt2_weather_fall_dir()
{
    float fall_speed = max(pass.weather_params.w, 1.0);
    return normalize(vec3(pass.weather_wind.xy, -fall_speed));
}

// Strictly vertical roof-occlusion ray direction so wind tilt never slips sideways past
// vaulted ceilings, overhangs, or doorways.
vec3 lt2_weather_roof_dir()
{
    return vec3(0.0, 0.0, -1.0);
}

float lt2_weather_hash21(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 lt2_weather_hash23(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return fract((p3.xxy + p3.yzz) * p3.zyx);
}

float lt2_weather_noise2(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = lt2_weather_hash21(i);
    float b = lt2_weather_hash21(i + vec2(1.0, 0.0));
    float c = lt2_weather_hash21(i + vec2(0.0, 1.0));
    float d = lt2_weather_hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Conservative vertical roof exposure at world point p.
// Returns 1.0 when p is exposed to the sky, 0.0 when sheltered under a roof/overhang/cave.
// Gates the 4-tap PCF by the strict center texel height so exposed doorway texels never
// bilinearly bleed indoors.
float lt2_weather_roof_pcf(vec3 p, float low_off, float high_off)
{
    if (pass.weather_params.x < 0.5 || pass.weather_roof.z <= 0.0)
        return 0.0;
    if (textureSize(lt2_float[LT2_IMAGE_WEATHER_ROOF], 0).x < 64)
        return 0.0;

    vec2 uv = (p.xy - pass.weather_roof.xy) * pass.weather_roof.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
        return 0.0;

    // Soft border fade near the outer edge of the 80x80 wu snapped roof grid.
    float border = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    float border_fade = smoothstep(0.0, 0.035, border);

    vec2 fc = uv * LT2_WEATHER_ROOF_SIZE - 0.5;
    ivec2 i0 = clamp(ivec2(floor(fc)), ivec2(0), ivec2(255));
    ivec2 i1 = min(i0 + 1, ivec2(255));
    vec2 f = clamp(fc - vec2(i0), vec2(0.0), vec2(1.0));

    float z00 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i0.x, i0.y), 0).r;
    float z10 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i1.x, i0.y), 0).r;
    float z01 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i0.x, i1.y), 0).r;
    float z11 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i1.x, i1.y), 0).r;

    float e00 = smoothstep(z00 + low_off, z00 + high_off, p.z);
    float e10 = smoothstep(z10 + low_off, z10 + high_off, p.z);
    float e01 = smoothstep(z01 + low_off, z01 + high_off, p.z);
    float e11 = smoothstep(z11 + low_off, z11 + high_off, p.z);

    // Strict nearest-center roof check prevents bilinear bleeding of exposed doorway texels indoors.
    float zc = (f.x < 0.5) ? ((f.y < 0.5) ? z00 : z01) : ((f.y < 0.5) ? z10 : z11);
    float ec = smoothstep(zc + low_off, zc + high_off, p.z);
    float pcf = mix(mix(e00, e10, f.x), mix(e01, e11, f.x), f.y);

    return min(pcf, ec) * border_fade;
}

// Surface sky exposure: p.z >= roof_z - 0.12 is exposed, with a soft eaves transition.
float lt2_weather_sky_exposure(vec3 p)
{
    return lt2_weather_roof_pcf(p, -0.28, -0.06);
}

// Strict conservative volumetric air sky exposure: uses max-of-4 neighbor roof heights so
// falling rain/snow NEVER bleeds bilinearly across doorways, archways, balconies, or roofs.
float lt2_weather_air_exposure(vec3 p)
{
    if (pass.weather_params.x < 0.5 || pass.weather_roof.z <= 0.0)
        return 0.0;
    if (textureSize(lt2_float[LT2_IMAGE_WEATHER_ROOF], 0).x < 64)
        return 0.0;

    vec2 uv = (p.xy - pass.weather_roof.xy) * pass.weather_roof.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
        return 0.0;

    float border = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    float border_fade = smoothstep(0.0, 0.035, border);

    vec2 fc = uv * LT2_WEATHER_ROOF_SIZE - 0.5;
    ivec2 i0 = clamp(ivec2(floor(fc)), ivec2(0), ivec2(255));
    ivec2 i1 = min(i0 + 1, ivec2(255));

    float z00 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i0.x, i0.y), 0).r;
    float z10 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i1.x, i0.y), 0).r;
    float z01 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i0.x, i1.y), 0).r;
    float z11 = texelFetch(lt2_float[LT2_IMAGE_WEATHER_ROOF], ivec2(i1.x, i1.y), 0).r;

    float z_max = max(max(z00, z10), max(z01, z11));
    return smoothstep(z_max + 0.04, z_max + 0.24, p.z) * border_fade;
}

// World-space organic puddle coverage for upward-facing exposed surfaces.
float lt2_weather_puddle_mask(vec3 p, vec3 n_geom, float sky_vis)
{
    float up_flat = smoothstep(0.86, 0.96, n_geom.z);
    if (up_flat <= 0.001 || sky_vis <= 0.01)
        return 0.0;
    float n0 = lt2_weather_noise2(p.xy * 0.14);
    float n1 = lt2_weather_noise2(p.xy * 0.37 + vec2(11.3, 4.7));
    float fbm = n0 * 0.65 + n1 * 0.35;
    float inten = clamp(pass.weather_params.z, 0.0, 1.0);
    float thresh = mix(0.66, 0.42, inten);
    return smoothstep(thresh, thresh + 0.16, fbm) * up_flat * sky_vis * inten;
}

// Evaluate one layer of damped dual-crest concentric raindrop ripples across a 2x2 cell neighborhood.
vec2 lt2_weather_ripple_layer(vec2 xy, float cell_size, vec2 offset, float t, float rate)
{
    vec2 p = (xy + offset) / cell_size;
    vec2 base = floor(p - 0.5);
    vec2 grad = vec2(0.0);

    for (int dy = 0; dy <= 1; ++dy)
    {
        for (int dx = 0; dx <= 1; ++dx)
        {
            vec2 cell = base + vec2(float(dx), float(dy));
            vec3 h = lt2_weather_hash23(cell);
            float life = fract(t * rate * (0.78 + 0.44 * h.z) + h.x * 6.2831853);
            if (life > 0.88)
                continue;

            vec2 center = cell + vec2(0.22) + h.xy * 0.56;
            vec2 delta = p - center;
            float r2 = dot(delta, delta);
            float max_r = 0.46;
            if (r2 >= max_r * max_r || r2 < 1.0e-7)
                continue;

            float r = sqrt(r2);
            float wave_r = life * max_r;
            float dr = r - wave_r;

            // Dual-crest expanding packet: leading crest + damped trailing crest.
            float env = (1.0 - life / 0.88);
            env *= env * smoothstep(0.0, 0.05, life) * smoothstep(max_r, max_r * 0.65, r);
            float w1 = exp(-dr * dr * 115.0);
            float dr2 = dr + 0.075;
            float w2 = exp(-dr2 * dr2 * 95.0) * 0.52;
            float dh_dr = (-2.0 * dr * 115.0 * w1 * cos(dr * 36.0) - 36.0 * sin(dr * 36.0) * w1) +
                          (-2.0 * dr2 * 95.0 * w2 * cos(dr2 * 30.0) - 30.0 * sin(dr2 * 30.0) * w2);

            grad += (delta / r) * (dh_dr * env * 0.0085);
        }
    }
    return grad;
}

// 2-layer staggered world-space concentric raindrop ripple height gradient.
vec2 lt2_weather_ripple_grad(vec2 xy, float t, float rate)
{
    if (rate <= 0.0)
        return vec2(0.0);
    vec2 g0 = lt2_weather_ripple_layer(xy, LT2_WEATHER_RIPPLE_CELL0, vec2(0.0), t, rate);
    vec2 g1 = lt2_weather_ripple_layer(xy, LT2_WEATHER_RIPPLE_CELL1, vec2(17.3, 9.1), t, rate * 0.72);
    return g0 + g1 * 0.75;
}

// Pillar 1 PBR wet surface modification (Rain ONLY, never first-person viewmodel):
//   - Drops roughness on exposed damp surfaces (<= 0.24) and mirror-like puddles (0.04)
//   - Raises dielectric water film Fresnel (f0 >= 0.02, f90 -> 1.0)
//   - Flattens base micro-bump in puddles and adds concentric raindrop ripple slopes
//     clamped to <= 8 degrees (slope <= 0.14) for ReSTIR / DLSS-RR temporal stability.
void lt2_weather_apply_surface(vec3 p, vec3 n_geom, uint owner,
    inout vec3 n, inout float roughness, inout vec3 f0, inout vec3 f90)
{
    if (pass.weather_params.x < 0.5 || pass.weather_params.x > 1.5 || lt2_first_person(owner))
        return;

    float sky_vis = lt2_weather_sky_exposure(p);
    float inten = clamp(pass.weather_params.z, 0.0, 1.0);
    float wet_strength = sky_vis * inten;
    if (wet_strength <= 0.01)
        return;

    float up_wet = smoothstep(-0.05, 0.55, n_geom.z);
    float damp = wet_strength * mix(0.28, 1.0, up_wet);
    float puddle = lt2_weather_puddle_mask(p, n_geom, sky_vis);

    float damp_rough = mix(roughness, min(roughness, 0.24), damp * 0.85);
    roughness = mix(damp_rough, 0.04, puddle);

    f0 = max(f0, mix(vec3(0.02 * damp), vec3(0.025), puddle));
    f90 = mix(f90, vec3(1.0), max(damp * 0.5, puddle));

    if (puddle > 0.01)
    {
        n = normalize(mix(n, n_geom, puddle * 0.82));
        float dist_fade = smoothstep(32.0, 8.0, length(p - pass.camera[0].xyz));
        float ripple_w = puddle * dist_fade * inten;
        if (ripple_w > 0.01 && pass.weather_roof.w > 0.0)
        {
            vec2 rg = lt2_weather_ripple_grad(p.xy, pass.time.x, pass.weather_roof.w);
            float rg_len = length(rg);
            if (rg_len > 0.14)
                rg *= 0.14 / rg_len;
            n = normalize(n - vec3(rg * ripple_w, 0.0));
        }
    }
}

#endif
