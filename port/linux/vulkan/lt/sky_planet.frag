// SKY_PLANET.FRAG
//
// 4K procedural atmospheric planets, moons & Halo ring across all levels (F8 #8):
// Replaces Halo CE's low-resolution 2001 DXT planet/moon billboards & spheres
// with analytic sub-pixel AA true-round spheres, 7-8 octave AA domain-warped
// gas-giant zonal cloud bands, Kelvin-Helmholtz shear eddies, storm filaments,
// oval anticyclones & tight horizon Rayleigh scatter (Threshold), 3-octave 3D
// Worley impact craters + FBM regolith + Lommel-Seeliger lunar shading (Basis),
// and seamless periodic 3D-cylinder procedural Halo ring detail (organic
// continents, coastlines, ridged mountains, alpine snowcaps, ocean bathymetry &
// glint, wispy cloud decks, subtle non-grid outer-hull micro-sheen, and smooth
// horizon atmospheric haze), anchored faithfully to a smooth 4-tap cubic
// reconstruction of stage0's original color palette, daytime atmospheric veil,
// and alpha.
// Compiled offline by tools/vulkan_lt_shaders.py; bound by xgpu_vulkan_stream.c.
#version 460

layout(set = 0, binding = 1, std140) uniform Draw
{
    layout(offset = 40) float alpha_reference;
    layout(offset = 48) vec4 ps_c0[8];
    vec4 ps_c1[8];
    vec4 ps_final_c0;
    vec4 ps_final_c1;
    vec4 fog_color;
    vec4 fog_parameters;
    layout(offset = 496) vec4 texture_scale[4];
    layout(offset = 1520) vec4 material;
    vec4 material_view;
} draw;

layout(set = 1, binding = 0) uniform sampler2D stage0;
layout(set = 1, binding = 1) uniform sampler2D stage1;

#ifndef SKY_PLANET_BAKE
layout(location = 0) in vec4 d0;
layout(location = 1) in vec4 d1;
layout(location = 2) in vec4 t0;
layout(location = 3) in vec4 t1;
layout(location = 4) in vec4 t2;
layout(location = 5) in vec4 t3;
layout(location = 6) in float fog_in;
#endif

layout(location = 0) out vec4 frag_color;

vec2 projected(vec4 t)
{
    return t.xy / (t.w != 0.0 ? t.w : 1.0);
}

bool alpha_passes(uint function, float alpha, float reference)
{
    float value = floor(clamp(alpha, 0.0, 1.0) * 255.0 + 0.5);
    if (function == 1u)
        return false;
    if (function == 2u)
        return value < reference;
    if (function == 3u)
        return value == reference;
    if (function == 4u)
        return value <= reference;
    if (function == 5u)
        return value > reference;
    if (function == 6u)
        return value != reference;
    if (function == 7u)
        return value >= reference;
    return true;
}

// 4-tap bilinear-hardware cubic B-spline reconstruction of stage0:
// erases 2001 4x4 DXT blocks and bilinear diamonds while anchoring faithfully
// to Halo CE's original palette, daytime atmospheric veil, and alpha.
vec4 sample_cubic(sampler2D tex, vec2 uv)
{
    vec2 tex_size = vec2(max(textureSize(tex, 0), ivec2(1)));
    vec2 inv_size = 1.0 / tex_size;
    vec2 tc = uv * tex_size - 0.5;
    vec2 f = fract(tc);
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;

    vec2 w0 = (1.0 / 6.0) * (-f3 + 3.0 * f2 - 3.0 * f + 1.0);
    vec2 w1 = (1.0 / 6.0) * (3.0 * f3 - 6.0 * f2 + 4.0);
    vec2 w2 = (1.0 / 6.0) * (-3.0 * f3 + 3.0 * f2 + 3.0 * f + 1.0);
    vec2 w3 = (1.0 / 6.0) * f3;

    vec2 g0 = w0 + w1;
    vec2 g1 = w2 + w3;
    vec2 h0 = (w1 / max(g0, vec2(1.0e-5))) - 1.0;
    vec2 h1 = (w3 / max(g1, vec2(1.0e-5))) + 1.0;

    vec2 base = floor(tc) + 0.5;
    vec2 uv00 = (base + vec2(h0.x, h0.y)) * inv_size;
    vec2 uv10 = (base + vec2(h1.x, h0.y)) * inv_size;
    vec2 uv01 = (base + vec2(h0.x, h1.y)) * inv_size;
    vec2 uv11 = (base + vec2(h1.x, h1.y)) * inv_size;

    vec4 c00 = texture(tex, uv00);
    vec4 c10 = texture(tex, uv10);
    vec4 c01 = texture(tex, uv01);
    vec4 c11 = texture(tex, uv11);
    return mix(mix(c00, c10, g1.x), mix(c01, c11, g1.x), g1.y);
}

// ---------- seam-free 3D hash, value noise, FBM & Worley craters

vec3 hash33(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float hash31(vec3 p)
{
    p = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}

float vnoise3(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

    float n000 = hash31(i + vec3(0.0, 0.0, 0.0));
    float n100 = hash31(i + vec3(1.0, 0.0, 0.0));
    float n010 = hash31(i + vec3(0.0, 1.0, 0.0));
    float n110 = hash31(i + vec3(1.0, 1.0, 0.0));
    float n001 = hash31(i + vec3(0.0, 0.0, 1.0));
    float n101 = hash31(i + vec3(1.0, 0.0, 1.0));
    float n011 = hash31(i + vec3(0.0, 1.0, 1.0));
    float n111 = hash31(i + vec3(1.0, 1.0, 1.0));

    float nx00 = mix(n000, n100, u.x);
    float nx10 = mix(n010, n110, u.x);
    float nx01 = mix(n001, n101, u.x);
    float nx11 = mix(n011, n111, u.x);
    return mix(mix(nx00, nx10, u.y), mix(nx01, nx11, u.y), u.z);
}

float fbm3(vec3 p, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int k = 0; k < octaves; k++)
    {
        sum += amp * vnoise3(p);
        norm += amp;
        p = p * 2.03 + vec3(17.13, 31.41, 11.79);
        amp *= 0.5;
    }
    return sum / max(norm, 1.0e-5);
}

float ridged_fbm3(vec3 p, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int k = 0; k < octaves; k++)
    {
        float n = 1.0 - abs(vnoise3(p) * 2.0 - 1.0);
        sum += amp * (n * n);
        norm += amp;
        p = p * 2.07 + vec3(13.71, 27.19, 9.43);
        amp *= 0.5;
    }
    return sum / max(norm, 1.0e-5);
}

// Screen-space band-limited 3D FBM: resolves up to 8 octaves crisply at 4K
// while smoothly fading high frequencies to their DC mean before Nyquist.
float fbm3_aa(vec3 p, int octaves, float px_fp)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    float freq = 1.0;
    for (int k = 0; k < octaves; k++)
    {
        float w = 1.0 - smoothstep(0.18, 0.52, px_fp * freq);
        if (w <= 1.0e-4)
        {
            float rem = amp * (1.0 - pow(0.52, float(octaves - k))) * (1.0 / (1.0 - 0.52));
            sum += 0.5 * rem;
            norm += rem;
            break;
        }
        float n = vnoise3(p);
        sum += amp * mix(0.5, n, w);
        norm += amp;
        p = p * 2.04 + vec3(17.13, 31.41, 11.79);
        freq *= 2.04;
        amp *= 0.52;
    }
    return sum / max(norm, 1.0e-5);
}

float ridged_fbm3_aa(vec3 p, int octaves, float px_fp)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    float freq = 1.0;
    for (int k = 0; k < octaves; k++)
    {
        float w = 1.0 - smoothstep(0.18, 0.52, px_fp * freq);
        if (w <= 1.0e-4)
        {
            float rem = amp * (1.0 - exp2(-float(octaves - k))) * 2.0;
            sum += 0.3333 * rem;
            norm += rem;
            break;
        }
        float n = 1.0 - abs(vnoise3(p) * 2.0 - 1.0);
        float rval = n * n;
        sum += amp * mix(0.3333, rval, w);
        norm += amp;
        p = p * 2.06 + vec3(13.71, 27.19, 9.43);
        freq *= 2.06;
        amp *= 0.50;
    }
    return sum / max(norm, 1.0e-5);
}

// Single-octave 3D Worley crater elevation: sunken bowl + sharp raised rim + subtle ejecta apron
float crater_layer(vec3 p, float scale)
{
    vec3 sp = p * scale;
    vec3 cell = floor(sp);
    vec3 frac_p = fract(sp);
    float min_d2 = 4.0;
    float best_r = 0.35;
    float best_present = 0.0;

    for (int dz = -1; dz <= 1; dz++)
    {
        for (int dy = -1; dy <= 1; dy++)
        {
            for (int dx = -1; dx <= 1; dx++)
            {
                vec3 neighbor = vec3(float(dx), float(dy), float(dz));
                vec3 rnd = hash33(cell + neighbor);
                vec3 offset = neighbor + rnd * 0.78 + 0.11 - frac_p;
                float d2 = dot(offset, offset);
                if (d2 < min_d2)
                {
                    min_d2 = d2;
                    best_r = mix(0.20, 0.44, rnd.z);
                    best_present = step(0.22, rnd.x);
                }
            }
        }
    }

    if (best_present < 0.5)
        return 0.0;

    float d = sqrt(min_d2);
    float x = d / best_r;
    // Parabolic crater bowl inside x < 1
    float bowl = (x < 1.0) ? (x * x - 1.0) : 0.0;
    // Sharp raised rim right around x == 1.0
    float rt = (x - 1.02) / 0.19;
    float rim = exp(-(rt * rt)) * 0.42;
    // Subtle outer ejecta apron
    float ejecta = exp(-max(0.0, x - 1.0) * 3.8) * smoothstep(0.95, 1.08, x) * 0.14;
    return bowl * 0.78 + rim + ejecta;
}

float moon_height(vec3 p)
{
    float h = 0.0;
    h += crater_layer(p + vec3(2.3, 1.7, 0.9), 2.8) * 0.55;
    h += crater_layer(p + vec3(7.1, 4.3, 5.2), 6.2) * 0.30;
    h += crater_layer(p + vec3(13.4, 9.8, 3.1), 13.5) * 0.15;
    float regolith = fbm3(p * 4.5 + vec3(3.1, 1.9, 5.7), 4) - 0.5;
    float micro = fbm3(p * 19.0 + vec3(9.2, 6.4, 2.8), 3) - 0.5;
    return h + regolith * 0.32 + micro * 0.08;
}

vec3 eval_gas_giant(vec3 N, vec3 sun_dir, float band_angle, float z, float r, vec2 p_disc,
                    float disc_px_step, bool is_disc, bool is_space, float edge_fade,
                    vec4 orig_smooth, out float out_alpha)
{
    if ((is_disc && r > 1.03) || orig_smooth.a < (1.0 / 255.0))
    {
        out_alpha = 0.0;
        return vec3(0.0);
    }
    // Rotate sphere normal by -band_angle so zonal bands align with the original bitmap tilt
    float ca = cos(-band_angle);
    float sa = sin(-band_angle);
    vec3 R = vec3(ca * N.x - sa * N.y, sa * N.x + ca * N.y, N.z);

    // Screen-space footprint on the 3D sphere surface (accounts for grazing limb foreshortening)
    float px_surf = is_disc ? disc_px_step : max(length(dFdx(N)), length(dFdy(N)));
    float px_fp = clamp(px_surf / max(z, 0.22), 0.00025, 0.12);

    // Zonal coordinate frame stretched longitudinally along jet streams
    vec3 q_base = vec3(R.x * 1.60, R.y * 6.40, R.z * 1.60);
    float jet_profile = sin(R.y * 14.0 + 0.6) * 0.65 + sin(R.y * 29.0 - 1.1) * 0.35;
    float shear_zone = abs(cos(R.y * 14.0 + 0.6));

    // Stage 1: Macro planetary wave advection & Rossby meanders
    float jet_adv = (fbm3_aa(q_base * 0.72 + vec3(1.3, 4.7, 2.1), 4, px_fp * 2.4) - 0.5) * 0.95;
    vec3 warp1 = vec3(
        fbm3_aa(q_base + vec3(jet_adv + jet_profile * 0.45, 0.0, 2.4), 5, px_fp * 3.4) - 0.5,
        (fbm3_aa(q_base * 1.35 + vec3(5.2, 1.7, 8.3), 5, px_fp * 4.4) - 0.5) * 0.40,
        fbm3_aa(q_base + vec3(3.9, 6.1, jet_adv - jet_profile * 0.45), 5, px_fp * 3.4) - 0.5
    );
    vec3 q_warp1 = q_base + warp1 * vec3(1.25, 0.48, 1.25);

    // Stage 2: Kelvin-Helmholtz shear eddies & curled festoons along belt/zone boundaries
    float kh_phase = R.y * 28.0 + warp1.y * 6.5;
    vec3 q_kh = vec3(q_warp1.x * 2.20, q_warp1.y * 2.80, q_warp1.z * 2.20);
    float kh_a = fbm3_aa(q_kh + vec3(2.1, 7.4, 3.8), 5, px_fp * 9.0) - 0.5;
    float kh_b = fbm3_aa(q_kh + vec3(8.7, 1.9, 6.2), 5, px_fp * 9.0) - 0.5;
    float shear_amp = mix(0.28, 0.85, shear_zone);
    vec3 q_warp2 = q_warp1 + vec3(
        kh_a * 0.68,
        kh_b * 0.28 + sin(kh_phase + kh_a * 5.0) * 0.10,
        -kh_a * 0.68
    ) * shear_amp;

    // 7-8 octave AA turbulent zonal cloud bands + crisp 4K wispy storm filaments
    float bands_macro = fbm3_aa(vec3(q_warp2.x * 0.72, q_warp2.y * 1.55, q_warp2.z * 0.72), 8, px_fp * 4.2);
    float bands_fine  = fbm3_aa(vec3(q_warp2.x * 2.85, q_warp2.y * 5.40, q_warp2.z * 2.85) + vec3(4.1, 2.7, 6.3), 7, px_fp * 14.0);
    float wisps_ridge = ridged_fbm3_aa(vec3(q_warp2.x * 3.40, q_warp2.y * 6.80, q_warp2.z * 3.40) + vec3(9.3, 4.8, 1.9), 6, px_fp * 18.0);
    float lat_stripes = 0.5 + 0.5 * sin(R.y * 16.5 + warp1.y * 4.2 + bands_macro * 2.6 + kh_b * 1.4);
    float lat_sub     = 0.5 + 0.5 * sin(R.y * 38.0 + warp1.y * 7.8 + bands_fine * 2.8);
    float cloud_pattern = mix(bands_macro, lat_stripes, 0.34) * 0.60 +
                          mix(bands_fine, lat_sub, 0.28) * 0.25 +
                          wisps_ridge * 0.15;

    // Subtle anticyclonic oval storms (primary + secondary) with spiral swirl & collar
    float sgn_x = (sun_dir.x >= 0.0) ? 1.0 : -1.0;
    vec3 storm1_c = normalize(vec3(0.26 * sgn_x, -0.17, 0.95));
    vec3 sd1 = R - storm1_c;
    float s1_r = length(vec2(sd1.x * 1.65, sd1.y * 3.20)) + abs(sd1.z) * 1.4;
    float s1_oval = exp(-s1_r * s1_r * 15.0);
    if (s1_oval > 1.0e-3)
    {
        float s1_rt = (s1_r - 0.22) * 8.5;
        float s1_ring = exp(-(s1_rt * s1_rt)) * smoothstep(0.45, 0.12, s1_r);
        float s1_x_safe = sd1.x + ((sd1.x >= 0.0) ? 1.0e-5 : -1.0e-5);
        float s1_ang = atan(sd1.y * 2.0, s1_x_safe) + s1_oval * 4.2;
        vec3 s1_swirl_p = vec3(cos(s1_ang) * s1_r * 8.0, sin(s1_ang) * s1_r * 8.0, R.z * 6.0) + vec3(3.2, 5.1, 1.4);
        float s1_tex = fbm3_aa(s1_swirl_p, 5, px_fp * 16.0);
        cloud_pattern = mix(cloud_pattern, 0.72 + (s1_tex - 0.5) * 0.44 + s1_ring * 0.12, s1_oval * 0.62);
    }

    vec3 storm2_c = normalize(vec3(-0.18 * sgn_x, 0.29, 0.94));
    vec3 sd2 = R - storm2_c;
    float s2_r = length(vec2(sd2.x * 2.30, sd2.y * 4.40)) + abs(sd2.z) * 1.8;
    float s2_oval = exp(-s2_r * s2_r * 24.0);
    if (s2_oval > 1.0e-3)
    {
        float s2_tex = fbm3_aa(R * 18.0 + vec3(sd2.y * 9.0, -sd2.x * 9.0, 4.2), 4, px_fp * 20.0);
        cloud_pattern = mix(cloud_pattern, 0.78 + (s2_tex - 0.5) * 0.34, s2_oval * 0.48);
    }

    // Phase lighting & atmospheric limb darkening
    float ndl = dot(N, sun_dir);
    float lit_soft = smoothstep(-0.18, 0.26, ndl);

    // Directional sunlit cloud-top micro-relief gives razor-sharp 4K altitude depth
    float cloud_relief = 0.0;
    if (lit_soft > 1.0e-3)
    {
        vec3 sun_tang = sun_dir - N * dot(sun_dir, N);
        float st_len = length(sun_tang);
        vec3 sun_rot = (st_len > 1.0e-4) ? (sun_tang / st_len) : vec3(1.0, 0.0, 0.0);
        vec3 R_step = vec3(ca * sun_rot.x - sa * sun_rot.y, sa * sun_rot.x + ca * sun_rot.y, sun_rot.z);
        vec3 q_step = vec3(R_step.x * 1.60, R_step.y * 6.40, R_step.z * 1.60) * 0.016;
        float bands_sun = fbm3_aa(vec3((q_warp2.x + q_step.x) * 2.85,
                                       (q_warp2.y + q_step.y) * 5.40,
                                       (q_warp2.z + q_step.z) * 2.85) + vec3(4.1, 2.7, 6.3),
                                  5, px_fp * 14.0);
        cloud_relief = clamp((bands_fine - bands_sun) * 2.2, -0.18, 0.22);
    }
    float phase_arg = clamp((ndl + 0.14) / 1.14, 0.0, 1.0);
    float phase_diffuse = (phase_arg > 1.0e-5) ? pow(phase_arg, 0.72) : 0.0;
    float limb_dark = is_disc ? mix(0.68, 1.0, pow(max(clamp(z, 0.0, 1.0), 1.0e-5), 0.42)) : 1.0;

    // Anchor color palette & daytime atmospheric veil to orig_smooth while replacing
    // blurry 256x256 high-frequency detail with razor-sharp procedural turbulence.
    vec3 base_rgb = orig_smooth.rgb;
    if (is_disc)
    {
        // Neutralize any 2001 DXT magenta/purple compression fringe right at the outer limb
        float rim_fix = smoothstep(0.90, 1.0, r);
        float rb_min = min(base_rgb.r, base_rgb.b);
        float magenta_excess = max(0.0, rb_min - base_rgb.g);
        base_rgb.g += magenta_excess * rim_fix * 0.85;
    }

    float orig_lum = dot(base_rgb, vec3(0.2126, 0.7152, 0.0722));
    float pat = clamp(cloud_pattern, 0.0, 1.0);
    float detail_mod = mix(0.62, 1.42, smoothstep(0.14, 0.86, pat)) + cloud_relief * 0.36;

    // Preserve each map's authentic palette (cool blue-slate-amber on b30/bloodgulch,
    // warm golden-russet on a30) with adaptive belt/zone contrast and zero foreign hues.
    float warmth = clamp((base_rgb.r - base_rgb.b) * 1.8 + 0.5, 0.0, 1.0);
    vec3 belt_tint = mix(vec3(1.04, 0.96, 0.92), vec3(1.10, 0.95, 0.84), warmth);
    vec3 zone_tint = mix(vec3(0.95, 1.03, 1.08), vec3(1.04, 1.02, 0.96), warmth);
    vec3 band_tint = mix(belt_tint, zone_tint, smoothstep(0.28, 0.74, pat));

    float detail_weight = lit_soft * smoothstep(0.015, 0.14, orig_lum + 0.04);
    vec3 surface = base_rgb * mix(vec3(1.0), detail_mod * band_tint, detail_weight * 0.88);
    // High-altitude sunlit ammonia-ice wisps add fine crisp luminance sheen at 4K
    float filament_hi = smoothstep(0.66, 0.92, wisps_ridge) * (1.0 - smoothstep(0.015, 0.055, px_fp)) * 0.14;
    surface += mix(base_rgb * 1.25, vec3(0.96, 0.97, 1.0) * max(orig_lum * 1.25, 0.30), 0.35) *
               filament_hi * detail_weight;

    // Preserve daytime sky-veil lift while sculpting crisp 3D terminator and subtle limb shading
    surface *= mix(1.0, (0.90 + 0.22 * phase_diffuse) * mix(0.84, 1.0, limb_dark), detail_weight * 0.42);
    if (!is_space)
    {
        // Keep the shadowed hemisphere blended naturally into Halo's daytime atmospheric veil
        float shadow_veil = (1.0 - lit_soft) * 0.12;
        surface = mix(surface, max(surface, base_rgb * 1.12), shadow_veil);
    }

    if (is_space)
    {
        // Space/night sky: preserve subtle night-side cloud structure without double-crushing
        // texels that are already shadowed in the stock bitmap (e.g. ui.map Threshold)
        float space_shadow = mix(0.18, 1.0, lit_soft);
        float darken_w = 0.45 * smoothstep(0.08, 0.35, orig_lum);
        surface *= mix(1.0, space_shadow, darken_w);
        vec3 night_base = mix(vec3(0.13, 0.10, 0.09), max(base_rgb, vec3(0.09, 0.075, 0.065)),
                              smoothstep(0.02, 0.14, orig_lum));
        vec3 night_floor = night_base * mix(0.76, 1.24, pat) * (0.34 + 0.36 * limb_dark);
        surface = max(surface, night_floor * (1.0 - lit_soft) * 0.85);
    }

    // Physically smooth Rayleigh atmospheric scatter strictly matching the planet's sunlit side
    // (clean pale sky-blue to warm pale haze; never introduces magenta/purple fringe!)
    vec3 rayleigh_tint = mix(vec3(0.58, 0.78, 0.98), vec3(0.94, 0.85, 0.72), warmth * 0.65);
    vec3 night_limb_tint = vec3(0.48, 0.56, 0.82);

    vec3 col = surface;
    float alpha = orig_smooth.a;

    if (is_disc)
    {
        float aa = clamp(fwidth(r), 0.001, 0.04);
        float disc_mask = 1.0 - smoothstep(1.0 - aa, 1.0 + aa, r);
        float sun_rim_w = smoothstep(-0.18, 0.55, ndl);
        float night_rim_w = is_space ? (1.0 - sun_rim_w) * 0.16 : 0.0;
        float rim_base = max(1.0 - clamp(z, 0.0, 1.0), 1.0e-5);
        vec3 inner_limb = rayleigh_tint * (sun_rim_w * (is_space ? 0.32 : 0.20)) +
                          night_limb_tint * night_rim_w;
        float inner_rim_p = pow(rim_base, 3.8);

        // Tight Rayleigh horizon scatter hugging r <= 1.015 and fading strictly to 0 at r = 1.02
        // (eliminates detached bright halo rings while keeping a natural atmospheric limb)
        vec2 limb_dir = (r > 1.0e-4) ? (p_disc / r) : vec2(1.0, 0.0);
        float outer_sun_w = smoothstep(-0.20, 0.55, dot(vec3(limb_dir, 0.0), sun_dir));
        float outer_night_w = is_space ? (1.0 - outer_sun_w) * 0.12 : 0.0;
        float outer_t = clamp((r - 1.0) / 0.020, 0.0, 1.0);
        float outer_falloff = (1.0 - outer_t) * (1.0 - outer_t) *
                              (1.0 - smoothstep(1.012, 1.020, r)) *
                              (1.0 - disc_mask) * edge_fade;
        vec3 outer_scatter = (rayleigh_tint * (outer_sun_w * (is_space ? 0.22 : 0.13)) +
                              night_limb_tint * outer_night_w) * outer_falloff;
        float outer_alpha = (outer_sun_w * (is_space ? 0.22 : 0.13) + outer_night_w) * outer_falloff;

        col = (surface + inner_limb * inner_rim_p) * disc_mask + outer_scatter;
        float disc_alpha = mix(orig_smooth.a, 1.0, smoothstep(0.75, 0.92, orig_smooth.a)) * disc_mask;
        alpha = max(disc_alpha, outer_alpha * 0.65);
    }

    out_alpha = clamp(alpha, 0.0, 1.0);
    return max(col, vec3(0.0));
}

vec3 eval_rocky_moon(vec3 N, vec3 sun_dir, float seed, float z, float r,
                     bool is_disc, bool is_space, vec4 orig_smooth, out float out_alpha)
{
    if ((is_disc && r > 1.02) || orig_smooth.a < (1.0 / 255.0))
    {
        out_alpha = 0.0;
        return vec3(0.0);
    }
    float orig_lum = dot(orig_smooth.rgb, vec3(0.2126, 0.7152, 0.0722));
    float terminator = smoothstep(-0.08, 0.15, dot(N, sun_dir));
    float lit_weight = terminator * smoothstep(0.015, 0.14, orig_lum + 0.03);
    vec3 surface = orig_smooth.rgb;
    if (lit_weight > 1.0e-3)
    {
        // Deterministic 3D orientation from moon seed
        float sa = sin(seed * 0.73), ca = cos(seed * 0.73);
        float sb = sin(seed * 0.41), cb = cos(seed * 0.41);
        vec3 P = vec3(ca * N.x - sa * N.z, N.y, sa * N.x + ca * N.z);
        P = vec3(P.x, cb * P.y - sb * P.z, sb * P.y + cb * P.z);

        // Orthonormal tangent frame on the sphere for finite-difference crater normals
        vec3 up_ref = abs(N.y) < 0.95 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        vec3 T = normalize(cross(up_ref, N));
        vec3 B = cross(N, T);
        vec3 T_rot = vec3(ca * T.x - sa * T.z, T.y, sa * T.x + ca * T.z);
        T_rot = vec3(T_rot.x, cb * T_rot.y - sb * T_rot.z, sb * T_rot.y + cb * T_rot.z);
        vec3 B_rot = vec3(ca * B.x - sa * B.z, B.y, sa * B.x + ca * B.z);
        B_rot = vec3(B_rot.x, cb * B_rot.y - sb * B_rot.z, sb * B_rot.y + cb * B_rot.z);

        const float eps = 0.0045;
        float h0 = moon_height(P);
        float hx = moon_height(normalize(P + T_rot * eps));
        float hy = moon_height(normalize(P + B_rot * eps));
        float dhdx = (hx - h0) / eps;
        float dhdy = (hy - h0) / eps;

        float bump_strength = 0.11;
        vec3 N_pert = normalize(N - (dhdx * T + dhdy * B) * bump_strength);

        // Basaltic maria (darker plains) vs highland regolith albedo variation
        float maria = smoothstep(0.36, 0.66, fbm3(P * 2.2 + vec3(4.2, 7.9, 1.5), 4));
        float regolith_grain = fbm3(P * 11.0 + vec3(2.1, 8.3, 6.4), 4);
        float albedo_var = mix(0.82, 1.16, maria) * mix(0.90, 1.10, regolith_grain);
        // Subtle brightening on crater rims
        albedo_var *= clamp(1.0 + h0 * 0.14, 0.84, 1.18);

        // Physical Lommel-Seeliger lunar shading: craters pop crisply along the crescent terminator
        float mu0_macro = max(dot(N, sun_dir), 0.0);
        float mu0 = max(dot(N_pert, sun_dir), 0.0);
        float mu = max(N_pert.z, 0.06);
        float ls_pert = (mu0 > 0.0) ? (2.0 * mu0 / (mu0 + mu)) : 0.0;
        float ls_macro = (mu0_macro > 0.0) ? (2.0 * mu0_macro / (mu0_macro + max(N.z, 0.06))) : 0.0;
        // Relative crater relief ratio around the smooth sphere's Lommel-Seeliger lighting
        float crater_relief = (ls_macro > 0.03) ? clamp(ls_pert / ls_macro, 0.38, 1.68) : (0.55 + 0.45 * ls_pert);

        surface = orig_smooth.rgb * mix(1.0, albedo_var * mix(1.0, crater_relief, 0.72), lit_weight * 0.78);
    }

    if (is_space)
    {
        float space_shadow = mix(0.04, 1.0, terminator);
        surface *= mix(1.0, space_shadow, 0.50);
    }

    vec3 col = surface;
    float alpha = orig_smooth.a;
    if (is_disc)
    {
        float aa = clamp(fwidth(r), 0.001, 0.06);
        float disc_mask = 1.0 - smoothstep(1.0 - aa, 1.0 + aa, r);
        col = surface * disc_mask;
        alpha = mix(orig_smooth.a, 1.0, smoothstep(0.75, 0.92, orig_smooth.a)) * disc_mask;
    }

    out_alpha = clamp(alpha, 0.0, 1.0);
    return max(col, vec3(0.0));
}

// 4K procedural Halo ring detail (base_kind == 5u):
// Uses seamless periodic 3D cylinder coordinates (cos(u*2pi), sin(u*2pi), v) at physical
// ring aspect scale (>= 8:1) so tiling along the ring circumference NEVER stretches or seams.
// Uses a smooth wide low-pass biome guide (macro_rgb) to melt away chunky 2001 DXT1 blocks,
// then synthesizes crisp 4K fractal coastlines, ridged mountain chains with directional relief
// & snowcaps, bathymetric ocean shelves & glint, wispy multi-layer cloud decks with terrain
// shadow, and crisp brushed metallic outer rim walls faithfully anchored to each map's sky veil.
vec3 eval_halo_ring(vec2 uv0, vec3 ring_geom, vec4 ring_stats, bool is_space,
                    vec4 orig_smooth, vec3 macro_rgb, out float out_alpha)
{
    if (orig_smooth.a < (1.0 / 255.0))
    {
        out_alpha = 0.0;
        return vec3(0.0);
    }
    const float TWO_PI = 6.28318530718;

    bool is_vert = (ring_geom.x > 0.5);
    float band_min = clamp(ring_geom.y, 0.0, 0.90);
    float band_max = clamp(ring_geom.z, band_min + 0.08, 1.0);
    float band_span = max(band_max - band_min, 0.08);
    // Retail Halo ring atlases (ring dusk / clear afternoon / night / doom) pack tapered vertical
    // wedges side-by-side inside a square 512x512 bitmap (ring_stats.x ~ 1.0), so each wedge spans
    // only ~0.35 in U while stretching along the entire sky arch in V. Boost effective cyl_aspect
    // and topography/cloud frequencies for packed square atlases so continents, mountain ranges,
    // and cloud decks resolve crisply at 4K instead of 5-7 giant blurry blobs, while preserving
    // natural physical proportions on wide panoramic strips (ring_stats.x >= 3.5).
    float atlas_pack = 1.0 - smoothstep(1.2, 3.2, ring_stats.x);
    float cyl_aspect = clamp(max(ring_stats.x, is_vert ? 2.4 : 2.0), 1.5, 8.0);
    float topo_scale = mix(10.5, 15.5, atlas_pack);
    float cloud_scale = mix(8.0, 11.5, atlas_pack);
    float mean_lum = clamp(ring_stats.z, 0.06, 0.95);
    float seed = ring_stats.w;

    float u_along = is_vert ? uv0.y : uv0.x;
    float v_raw   = is_vert ? uv0.x : uv0.y;
    float v_unit  = (v_raw >= -0.02 && v_raw <= 1.02) ? clamp(v_raw, 0.0, 1.0) : fract(v_raw);
    float v_band  = clamp((v_unit - band_min) / band_span, 0.0, 1.0);

    // Continuous unwrapped screen-space derivatives in exact 3D cylinder metric for alias-free 4K detail
    float fw_u = fwidth(u_along) * cyl_aspect;
    float fw_v = fwidth(v_raw) / band_span;
    float pixel_fp = clamp(max(fw_u, fw_v), 0.00015, 0.35);
    float detail_mid   = 1.0 - smoothstep(0.12, 0.32, pixel_fp);
    if (detail_mid <= 1.0e-3)
    {
        out_alpha = clamp(orig_smooth.a, 0.0, 1.0);
        return max(orig_smooth.rgb, vec3(0.0));
    }
    float detail_fine  = 1.0 - smoothstep(0.020, 0.11, pixel_fp);
    float detail_micro = 1.0 - smoothstep(0.004, 0.032, pixel_fp);

    // Seam-free 3D periodic cylinder mapping with exact isotropic circumference = cyl_aspect
    float ang = u_along * TWO_PI;
    float ca = cos(ang);
    float sa = sin(ang);
    float cyl_r = cyl_aspect / TWO_PI;
    vec3 P_cyl = vec3(ca * cyl_r, sa * cyl_r, v_band);
    vec3 T_u = vec3(-sa, ca, 0.0);
    vec3 T_v = vec3(0.0, 0.0, 1.0);
    vec3 seed_off = vec3(seed * 0.37, seed * 0.61, seed * 0.23);

    // Smooth 9-tap macro biome guide completely melts 2001 DXT1 block silhouettes
    vec3 base_rgb = mix(orig_smooth.rgb, macro_rgb, 0.92 * detail_mid);
    float orig_lum = dot(base_rgb, vec3(0.2126, 0.7152, 0.0722));
    float cmax = max(base_rgb.r, max(base_rgb.g, base_rgb.b));
    float cmin = min(base_rgb.r, min(base_rgb.g, base_rgb.b));
    float sat = (cmax - cmin) / max(cmax, 1.0e-4);

    float edge_dist = min(v_band, 1.0 - v_band);
    float edge_rim = 1.0 - smoothstep(0.010, 0.055, edge_dist);
    float dark_lo = min(mean_lum * 0.36, 0.18);
    float dark_hi = min(mean_lum * 0.70, 0.32);
    float is_dark_hull = (1.0 - smoothstep(dark_lo, dark_hi, orig_lum)) *
                         (1.0 - smoothstep(0.08, 0.22, sat));
    float metal_w = clamp(max(edge_rim * 0.75, is_dark_hull * (is_space ? 0.90 : 0.55)), 0.0, 1.0);

    // Estimate daytime atmospheric sky veil (desaturated blue-white lift across the ring interior;
    // disabled on space, night, and dusk/twilight rings so starlight contrast stays crisp)
    vec3 sky_veil = is_space ? vec3(0.0) : vec3(0.42, 0.54, 0.76) * clamp((1.0 - sat) * orig_lum * 0.65, 0.0, 0.35);

    // Macro terrain/ocean/cloud probability guides from the smoothed bitmap.
    // Dusk, night, and daytime rings all carry a strong atmospheric blue shift (B > G > R even over
    // landmasses), so derive land vs ocean from tint-invariant relative luminance, local luminance
    // contrast, and relative warmth (orig_smooth vs macro_rgb) alongside excess-blue suppression.
    float local_lum = dot(orig_smooth.rgb, vec3(0.2126, 0.7152, 0.0722));
    float macro_lum = dot(macro_rgb, vec3(0.2126, 0.7152, 0.0722));
    float local_cmax = max(orig_smooth.r, max(orig_smooth.g, orig_smooth.b));
    float macro_cmax = max(macro_rgb.r, max(macro_rgb.g, macro_rgb.b));

    float cloud_lo = max(mean_lum * 0.90, is_space ? 0.16 : 0.36);
    float cloud_hi = max(mean_lum * 1.40, is_space ? 0.32 : 0.68);
    float bright_rel = smoothstep(cloud_lo, cloud_hi, orig_lum);
    float macro_cloud = bright_rel * (1.0 - smoothstep(0.14, 0.42, sat)) * (1.0 - edge_rim * 0.85);

    float lum_cue = clamp((orig_lum / max(mean_lum, 0.08) - 0.88) * 0.90, -0.32, 0.34);
    float local_contrast = clamp((local_lum - macro_lum) / max(macro_lum, 0.08) * 1.65, -0.26, 0.26);
    float blue_local = (orig_smooth.b - 0.5 * (orig_smooth.r + orig_smooth.g)) / max(local_cmax, 0.08);
    float blue_macro = (macro_rgb.b - 0.5 * (macro_rgb.r + macro_rgb.g)) / max(macro_cmax, 0.08);
    float rel_warm = clamp((blue_macro - blue_local) * 2.20, -0.24, 0.24);
    float green_warm = max((base_rgb.g - base_rgb.b), (base_rgb.r - base_rgb.b) * 0.9) / max(cmax, 0.10);
    float blue_excess = max((base_rgb.b - max(base_rgb.r, base_rgb.g * 0.96)) / max(cmax, 0.10) - 0.16, 0.0);
    float macro_land = clamp(
        0.44 + lum_cue + local_contrast + rel_warm +
        max(green_warm - 0.04, 0.0) * 0.65 - blue_excess * 1.20,
        0.10, 0.92);

    float vis_gate = smoothstep(0.015, 0.10, orig_lum) * smoothstep(0.04, 0.28, orig_smooth.a);
    float haze_atten = smoothstep(0.012, 0.10, edge_dist) * smoothstep(0.05, 0.30, orig_smooth.a);
    float synth_w = detail_mid * vis_gate * mix(0.72, 0.96, haze_atten);

    vec3 surface_col = base_rgb;
    if (metal_w < 0.999)
    {
        // Band-limited multi-scale domain-warped 3D cylinder topography (crisp 4K coastlines & ridges)
        vec3 P_topo = P_cyl * topo_scale + seed_off;
        float topo_fp = pixel_fp * topo_scale;
        vec3 warp = vec3(
            fbm3_aa(P_topo * 0.75, 4, topo_fp * 0.75),
            fbm3_aa(P_topo * 0.75 + vec3(5.3, 2.1, 7.9), 4, topo_fp * 0.75),
            fbm3_aa(P_topo * 0.75 + vec3(11.4, 8.7, 3.2), 4, topo_fp * 0.75)
        ) - 0.5;
        vec3 P_w = P_topo + warp * 1.05;

        float cont_noise = fbm3_aa(P_w * 1.25, 6, topo_fp * 1.25);
        float coast_fine = fbm3_aa(P_w * 3.8 + vec3(1.7, 4.3, 8.1), 5, topo_fp * 3.8);

        // Synthesize crisp 4K fractal coastline threshold anchored to macro_land
        float land_height = (macro_land - 0.5) * 0.76 + (cont_noise - 0.48) * 0.86 + (coast_fine - 0.5) * 0.36 * detail_fine;
        float shore_aa = clamp(pixel_fp * topo_scale * 0.16, 0.003, 0.045);
        float land_mask = smoothstep(-shore_aa, shore_aa, land_height);
        vec3 map_tint = clamp(base_rgb / max(orig_lum, 0.08), vec3(0.68), vec3(1.38));

        // 1. Crisp 4K continents, ridged mountain spines, directional sunlight relief & alpine snowcaps
        // Skip 20 octaves of land FBM/ridged slope entirely on pure ocean pixels.
        vec3 land_synth = vec3(0.0);
        if (land_mask > 1.0e-4)
        {
            float micro_tex = fbm3_aa(P_w * 9.5 + vec3(3.1, 7.4, 2.2), 4, topo_fp * 9.5);
            vec3 P_ridge = P_w * 2.15 + vec3(2.7, 4.1, 1.3);
            float ridge_fp = topo_fp * 2.15;
            float elev = ridged_fbm3_aa(P_ridge, 6, ridge_fp);
            float micro_ridge = ridged_fbm3_aa(P_w * 6.4 + vec3(5.9, 1.7, 8.3), 4, topo_fp * 6.4);
            float slope_eps = max(ridge_fp * 1.15, 0.010);
            float grad_u = (ridged_fbm3_aa(P_ridge + T_u * slope_eps, 5, ridge_fp) - elev) / slope_eps;
            float grad_v = (ridged_fbm3_aa(P_ridge + T_v * slope_eps, 5, ridge_fp) - elev) / slope_eps;
            float mtn_light = clamp(1.0 + (grad_u * 0.24 + grad_v * 0.16) * detail_mid, 0.48, 1.62);

            // Rich natural Halo ring biome palette (coastal forest -> highlands -> rocky ridges -> snowcaps)
            vec3 forest_col = vec3(0.16, 0.30, 0.19) * mix(0.80, 1.22, micro_tex);
            vec3 plains_col = vec3(0.35, 0.37, 0.24) * mix(0.85, 1.16, micro_tex);
            vec3 rock_col   = vec3(0.37, 0.35, 0.33) * mix(0.78, 1.25, micro_tex);
            vec3 biome_base = mix(forest_col, plains_col, smoothstep(0.28, 0.68, cont_noise));
            biome_base = mix(biome_base, rock_col, smoothstep(0.40, 0.70, elev));
            // Harmonize biome hue with Halo's map palette (cool twilight/starlit on dusk/night, natural on day)
            biome_base *= mix(vec3(1.0), map_tint, is_space ? 0.65 : 0.35);
            float land_lum_scale = max(orig_lum * 2.0, is_space ? 0.14 : 0.30);
            land_synth = mix(biome_base * land_lum_scale, base_rgb * mix(0.58, 1.42, elev), is_space ? 0.32 : 0.36);
            float crag_mod = mix(1.0, mix(0.86, 1.18, micro_ridge), detail_fine * 0.75);
            land_synth *= mtn_light * crag_mod * mix(1.0, mix(0.84, 1.18, micro_tex), detail_micro);
            float snow_cap = smoothstep(0.52, 0.78, elev) * smoothstep(0.02, 0.14, land_height) * detail_fine;
            vec3 snow_tint = is_space ? vec3(0.80, 0.87, 0.98) : vec3(0.88, 0.93, 1.0);
            vec3 snow_col = mix(snow_tint, base_rgb * 1.35 + vec3(is_space ? 0.12 : 0.22), 0.28) *
                            max(orig_lum * 1.48, is_space ? 0.18 : 0.48);
            land_synth = mix(land_synth, max(land_synth, snow_col), snow_cap * (is_space ? 0.74 : 0.62));
        }

        // 2. Crisp 4K oceans with turquoise coastal shelves, deep bathymetry & micro-wave glint
        // Skip 10 octaves of ocean FBM entirely on pure land pixels.
        vec3 ocean_synth = vec3(0.0);
        if (land_mask < 0.999)
        {
            float shelf = smoothstep(-0.20, 0.0, land_height);
            float bath_sc = topo_scale * 1.1;
            float swell_sc = topo_scale * 3.2;
            float bath = fbm3_aa(P_cyl * bath_sc + seed_off + vec3(4.1, 9.2, 1.7), 5, pixel_fp * bath_sc);
            float swell = fbm3_aa(P_cyl * swell_sc + seed_off + vec3(8.3, 2.7, 5.1), 4, pixel_fp * swell_sc);
            vec3 deep_tint = is_space ? vec3(0.04, 0.10, 0.24) : vec3(0.06, 0.15, 0.30);
            vec3 shallow_tint = is_space ? vec3(0.10, 0.26, 0.38) : vec3(0.13, 0.38, 0.46);
            vec3 deep_sea = deep_tint * max(orig_lum * 2.1, is_space ? 0.12 : 0.30);
            vec3 shallow_sea = shallow_tint * max(orig_lum * 2.1, is_space ? 0.16 : 0.36);
            ocean_synth = mix(deep_sea, shallow_sea, shelf * 0.75 + bath * 0.25);
            ocean_synth = mix(ocean_synth, base_rgb * mix(0.68, 1.18, bath), is_space ? 0.28 : 0.34);
            ocean_synth *= mix(0.90, 1.10, swell);
            if (detail_micro > 1.0e-3)
            {
                float glint_n = vnoise3(P_cyl * (topo_scale * 6.5) + seed_off + vec3(1.9, 6.3, 4.4));
                float glint = pow(max(clamp(glint_n, 0.0, 1.0), 1.0e-5), 7.0) * smoothstep(0.42, 0.82, swell) * detail_micro;
                ocean_synth += vec3(0.85, 0.93, 1.0) * glint * max(orig_lum * 1.3, is_space ? 0.14 : 0.25) * 0.24;
            }
        }

        surface_col = mix(ocean_synth, land_synth, land_mask);

        // 3. Crisp multi-octave wispy cloud decks + subtle cast cloud shadow on the ring terrain
        vec3 P_cloud = vec3(P_cyl.x * cloud_scale, P_cyl.y * cloud_scale, P_cyl.z * (cloud_scale * 1.35)) +
                       seed_off * 1.3 + vec3(2.9, 6.1, 1.4);
        float cloud_fp = pixel_fp * cloud_scale;
        vec3 cw = vec3(
            fbm3_aa(P_cloud * 0.78, 4, cloud_fp * 0.78),
            fbm3_aa(P_cloud * 0.78 + vec3(4.7, 1.3, 8.1), 4, cloud_fp * 0.78),
            fbm3_aa(P_cloud * 0.78 + vec3(9.2, 5.5, 2.6), 4, cloud_fp * 0.78)
        ) - 0.5;
        float cloud_n = fbm3_aa(P_cloud + cw * 1.25, 6, cloud_fp);
        float cloud_wisp = fbm3_aa(P_cloud * 3.4 + cw * 0.65 + vec3(3.3, 7.1, 5.2), 5, cloud_fp * 3.4);
        float cloud_field = mix(cloud_n, cloud_wisp, 0.48 * detail_fine) + (macro_cloud - 0.36) * 0.68;
        float cloud_cov = smoothstep(0.45, 0.74, cloud_field) * (1.0 - edge_rim * 0.85);
        // Subtle terrain darkening just offset from cloud decks (cloud cast shadow)
        float shadow_n = fbm3_aa(P_cloud + T_u * 0.14 + T_v * 0.09 + cw * 1.15, 4, cloud_fp) + (macro_cloud - 0.36) * 0.68;
        float cloud_shadow = smoothstep(0.46, 0.76, shadow_n) * (1.0 - cloud_cov) * 0.32 * detail_fine;
        surface_col *= (1.0 - cloud_shadow);

        float cloud_lit = clamp(0.84 + 0.34 * smoothstep(0.48, 0.84, cloud_wisp), 0.75, 1.22);
        vec3 cloud_hi_tint = is_space ? vec3(0.84, 0.90, 0.99) : vec3(0.98, 0.99, 1.0);
        vec3 cloud_lo_tint = is_space ? vec3(0.68, 0.76, 0.90) : vec3(0.88, 0.92, 0.98);
        vec3 cloud_col = mix(cloud_lo_tint, cloud_hi_tint, smoothstep(0.54, 0.85, cloud_field)) *
                         max(orig_lum * 1.45, is_space ? 0.18 : 0.48) * cloud_lit;
        surface_col = mix(surface_col, max(surface_col, cloud_col), cloud_cov * (is_space ? 0.82 : 0.84));

        // Re-apply subtle daytime atmospheric sky veil so ring sits naturally behind sky haze
        surface_col = mix(surface_col, max(surface_col, sky_veil + surface_col * 0.75), is_space ? 0.0 : 0.25);
    }

    // 4. Crisp brushed Forerunner metallic outer ring wall & rim bevel
    vec3 metal_col = base_rgb;
    if (metal_w > 1.0e-3)
    {
        float brushed = fbm3_aa(vec3(P_cyl.x * 36.0, P_cyl.y * 36.0, P_cyl.z * 56.0) + seed_off + vec3(6.7, 2.3, 9.1), 4, pixel_fp * 40.0);
        float bay_rib = 0.5 + 0.5 * sin(u_along * TWO_PI * cyl_aspect * 18.0);
        float alloy_mod = mix(0.80, 1.24, brushed) * mix(0.90, 1.10, smoothstep(0.3, 0.7, bay_rib) * detail_fine);
        vec3 alloy_col = mix(vec3(0.14, 0.16, 0.20), vec3(0.34, 0.38, 0.44), brushed) *
                         max(orig_lum * 2.2, is_space ? 0.12 : 0.28);
        metal_col = mix(base_rgb * alloy_mod, alloy_col * alloy_mod, 0.60);
        float rim_bevel = edge_rim * smoothstep(0.008, 0.024, edge_dist) * (1.0 - smoothstep(0.024, 0.048, edge_dist));
        metal_col += vec3(0.76, 0.84, 0.96) * rim_bevel * max(orig_lum * 1.15, is_space ? 0.14 : 0.22) * 0.48 * detail_fine;
    }

    vec3 synthesized = mix(surface_col, metal_col, metal_w);
    // Preserve macro luminance envelope of Halo's sky lighting (e.g. night/terminator fade along the arch)
    float synth_lum = max(dot(synthesized, vec3(0.2126, 0.7152, 0.0722)), 1.0e-4);
    float target_lum = mix(synth_lum, orig_lum, is_space ? 0.36 : 0.44);
    synthesized *= clamp(target_lum / synth_lum, 0.55, 1.65);

    vec3 col = mix(orig_smooth.rgb, synthesized, synth_w);
    out_alpha = clamp(orig_smooth.a, 0.0, 1.0);
    return max(col, vec3(0.0));
}

#ifdef SKY_PLANET_SAMPLE
void main()
{
    uint code = uint(draw.material.x + 0.5);
    bool has_stage1 = (code & 32u) != 0u;
    bool linear_out = (code & 64u) != 0u;
    uint alpha_fn = (code >> 7u) & 15u;

    vec2 sc0 = (abs(draw.texture_scale[0].x) > 1.0e-6 && abs(draw.texture_scale[0].y) > 1.0e-6) ?
        draw.texture_scale[0].xy : vec2(1.0);
    vec2 uv0 = projected(t0) * sc0;
    vec4 baked = texture(stage0, uv0);
    vec3 col = baked.rgb;
    float alpha = baked.a;

    if (has_stage1)
    {
        vec2 sc1 = (abs(draw.texture_scale[1].x) > 1.0e-6 && abs(draw.texture_scale[1].y) > 1.0e-6) ?
            draw.texture_scale[1].xy : vec2(1.0);
        alpha *= texture(stage1, projected(t1) * sc1).a;
    }
    if (alpha_fn != 0u && !alpha_passes(alpha_fn, alpha, draw.alpha_reference))
        discard;
    if (linear_out)
        col = pow(max(col, vec3(1.0e-7)), vec3(2.2)) * step(vec3(1.0e-7), col);
    else
        col = clamp(col, 0.0, 1.0);
    frag_color = vec4(col, clamp(alpha, 0.0, 1.0));
}
#else
void main()
{
    uint code = uint(draw.material.x + 0.5);
    uint base_kind = code & 15u;
    bool is_space = (code & 16u) != 0u;
    bool has_stage1 = (code & 32u) != 0u;
    bool linear_out = (code & 64u) != 0u;
    uint alpha_fn = (code >> 7u) & 15u;
    uint aspect_q = (code >> 15u) & 127u;
    float disc_aspect_vu = (aspect_q != 0u) ? (0.375 + float(aspect_q - 1u) * (1.0 / 64.0)) : 1.0;

#ifdef SKY_PLANET_BAKE
    vec2 inv_bake = draw.texture_scale[0].xy;
    vec2 uv0 = gl_FragCoord.xy * inv_bake;
    vec2 duv_dx = vec2(inv_bake.x, 0.0);
    vec2 duv_dy = vec2(0.0, inv_bake.y);
#else
    vec2 sc0 = (abs(draw.texture_scale[0].x) > 1.0e-6 && abs(draw.texture_scale[0].y) > 1.0e-6) ?
        draw.texture_scale[0].xy : vec2(1.0);
    vec2 uv0 = projected(t0) * sc0;

    // Screen-space UV Jacobian (computed unconditionally on smooth unwrapped uv0)
    vec2 duv_dx = dFdx(uv0);
    vec2 duv_dy = dFdy(uv0);
#endif

    vec3 col;
    float alpha;
    if (base_kind == 5u)
    {
        vec4 orig_smooth = sample_cubic(stage0, uv0);
        // Smooth 9-tap alpha-weighted 2-ring Gaussian macro biome guide melts away 2001 DXT
        // block edges before 4K synthesis without bleeding black transparent wedge borders
        vec2 inv_sz = 1.0 / max(vec2(textureSize(stage0, 0)), vec2(1.0));
        vec2 r1 = 2.5 * inv_sz;
        vec2 r2 = 5.5 * inv_sz;
        vec4 s1 = texture(stage0, uv0 + vec2( r1.x,  r1.y));
        vec4 s2 = texture(stage0, uv0 + vec2(-r1.x,  r1.y));
        vec4 s3 = texture(stage0, uv0 + vec2( r1.x, -r1.y));
        vec4 s4 = texture(stage0, uv0 + vec2(-r1.x, -r1.y));
        vec4 s5 = texture(stage0, uv0 + vec2( r2.x,  0.0 ));
        vec4 s6 = texture(stage0, uv0 + vec2(-r2.x,  0.0 ));
        vec4 s7 = texture(stage0, uv0 + vec2( 0.0 ,  r2.y));
        vec4 s8 = texture(stage0, uv0 + vec2( 0.0 , -r2.y));
        // Weight each tap by kernel weight and opacity (soft gate near 0 prevents bilinear fringe
        // texels straddling alpha=0 wedge gaps from dragging dark halos into the ring edge)
        float w0 = 2.0 * max(orig_smooth.a, 0.0);
        float w1 = smoothstep(0.05, 0.50, s1.a) * s1.a;
        float w2 = smoothstep(0.05, 0.50, s2.a) * s2.a;
        float w3 = smoothstep(0.05, 0.50, s3.a) * s3.a;
        float w4 = smoothstep(0.05, 0.50, s4.a) * s4.a;
        float w5 = smoothstep(0.05, 0.50, s5.a) * s5.a * 0.75;
        float w6 = smoothstep(0.05, 0.50, s6.a) * s6.a * 0.75;
        float w7 = smoothstep(0.05, 0.50, s7.a) * s7.a * 0.75;
        float w8 = smoothstep(0.05, 0.50, s8.a) * s8.a * 0.75;
        float w_sum = w0 + w1 + w2 + w3 + w4 + w5 + w6 + w7 + w8;
        vec3 macro_rgb = (w_sum > 1.0e-4) ?
            (orig_smooth.rgb * w0 + s1.rgb * w1 + s2.rgb * w2 + s3.rgb * w3 + s4.rgb * w4 +
             s5.rgb * w5 + s6.rgb * w6 + s7.rgb * w7 + s8.rgb * w8) / w_sum :
            orig_smooth.rgb;
        col = eval_halo_ring(uv0, draw.material.yzw, draw.material_view, is_space, orig_smooth, macro_rgb, alpha);
    }
    else
    {
        vec2 disc_c = draw.material.yz;
        float disc_ru = max(draw.material.w, 0.05);
        float disc_rv = clamp(disc_ru * disc_aspect_vu, 0.05, 0.495);
        vec2 disc_rad = vec2(disc_ru, disc_rv);
        vec3 sun_dir = normalize(draw.material_view.xyz + vec3(0.0, 0.0, 1.0e-6));
        float band_or_seed = draw.material_view.w;

        bool is_disc = (base_kind == 1u || base_kind == 2u);
        bool is_gas = (base_kind == 1u || base_kind == 3u);

        vec2 p_disc = vec2(0.0);
        float r = 0.0;
        float z = 1.0;
        float edge_fade = 1.0;
        float disc_px_step = 0.004;
        vec3 N;
        vec4 orig_smooth;

        if (is_disc)
        {
            // Halo sky models can use wrapped/negative UVs (e.g. [-1,0] or [1,2]) with REPEAT sampling.
            // Use stable model-UV-locked coordinates (with constant model-space aspect folded into
            // disc_rad by sky_planets.c) so camera pan/roll/zoom never warps or drifts the planet.
            vec2 uv_disc = fract(uv0);
            p_disc = (uv_disc - disc_c) / disc_rad;
            disc_px_step = clamp(max(length(duv_dx / disc_rad), length(duv_dy / disc_rad)), 0.0005, 0.05);

            float r2 = dot(p_disc, p_disc);
            r = sqrt(max(r2, 1.0e-8));
            z = sqrt(max(0.0, 1.0 - min(r2, 1.0)));
            N = normalize(vec3(p_disc.x, p_disc.y, max(z, 1.0e-4)));
            float quad_edge = min(min(uv_disc.x, 1.0 - uv_disc.x), min(uv_disc.y, 1.0 - uv_disc.y));
            edge_fade = smoothstep(0.0, 0.06, quad_edge);

            // Sample stage0 directly at model-locked uv_disc so palette & lighting stay anchored
            vec2 uv_sample = clamp(uv_disc, vec2(0.001), vec2(0.999));
            orig_smooth = sample_cubic(stage0, uv_sample);
        }
        else
        {
            orig_smooth = sample_cubic(stage0, uv0);
            float lon = uv0.x * 6.28318530718;
            float lat = (0.5 - uv0.y) * 3.14159265359;
            N = normalize(vec3(cos(lat) * cos(lon), sin(lat), cos(lat) * sin(lon)));
        }

        if (is_gas)
            col = eval_gas_giant(N, sun_dir, band_or_seed, z, r, p_disc, disc_px_step,
                                 is_disc, is_space, edge_fade, orig_smooth, alpha);
        else
            col = eval_rocky_moon(N, sun_dir, band_or_seed, z, r, is_disc, is_space, orig_smooth, alpha);
    }

#ifdef SKY_PLANET_BAKE
    frag_color = vec4(clamp(col, 0.0, 1.0), clamp(alpha, 0.0, 1.0));
#else
    // Apply optional stage1 alpha mask (do NOT multiply by d0: Halo sky shaders leave d0 = 0!)
    if (has_stage1)
    {
        vec2 sc1 = (abs(draw.texture_scale[1].x) > 1.0e-6 && abs(draw.texture_scale[1].y) > 1.0e-6) ?
            draw.texture_scale[1].xy : vec2(1.0);
        vec4 s1 = texture(stage1, projected(t1) * sc1);
        alpha *= s1.a;
    }

    if (alpha_fn != 0u && !alpha_passes(alpha_fn, alpha, draw.alpha_reference))
        discard;

    if (linear_out)
        col = pow(max(col, vec3(1.0e-7)), vec3(2.2)) * step(vec3(1.0e-7), col);
    else
        col = clamp(col, 0.0, 1.0);

    frag_color = vec4(col, clamp(alpha, 0.0, 1.0));
#endif
}
#endif
