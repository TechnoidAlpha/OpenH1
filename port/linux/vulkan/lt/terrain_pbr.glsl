// TERRAIN_PBR.GLSL
//
// Analytical, Nyquist-bandlimited, zero-raymarch world-space biome terrain PBR
// evaluator for walkable ground surfaces (XGPU_SCENERY_FAMILY_TERRAIN = 5u).
//
// Quality tiers:
//   quality >= 2 : primary G-buffer (full micro-optics, wind ripples / sastrugi / mineral grit)
//   quality == 1 : secondary RT bounce (fast 2-band coherent albedo / normal / roughness)
//   quality <= 0 : passthrough
//
// Biomes (matching xgpu_vulkan_scenery.h XGPU_SCENERY_ROCK_*):
//   0 = BEACH    (b30: wind-rippled coastal sand + inland meadow grass; wetness handled by lt2_pt_water_under.comp)
//   1 = DESERT   (bloodgulch, a50, ratrace: dry matte canyon silt/dust/grit + dry meadow grass)
//   2 = FOREST   (a30, c10, beavercreek: damp peat soil + lush mossy forest floor)
//   3 = SNOW     (b40, c40, sidewinder: wind-sculpted sastrugi ridges + powder/packed crust + ice glints)
//   4 = VOLCANIC (d20: dark basalt ash + pitted volcanic grit)

#ifndef TERRAIN_PBR_GLSL
#define TERRAIN_PBR_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN 5u
#endif

const mat2 TERR_SPIN = mat2(0.8, 0.6, -0.6, 0.8);
// Matches dust/land.py noise() domain rotation: q = (x*.79 + y*.613), v = (x*-.613 + y*.79)
const mat2 TERR_LAND_ROT = mat2(0.79, -0.613, 0.613, 0.79);
const vec3 TERR_LUM = vec3(0.25, 0.62, 0.13);

// Precision-safe integer 2D hash returning [-1, 1] (matches dust/earth.comp, no sin() drift).
float terr_hash2(ivec2 c)
{
    uvec2 r = uvec2(c) * uvec2(1597334677u, 3812015801u);
    uint n = (r.x ^ r.y) * 2246822519u;
    n ^= n >> 15u;
    n *= 3266489917u;
    n ^= n >> 16u;
    return float(n) * 4.65661287e-10 - 1.0;
}

// Fast value-only cubic Hermite 2D noise in [-1, 1] for macro/medium soil variation.
float terr_val2(vec2 q)
{
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Nyquist-bandlimited cubic Hermite 2D value noise + analytical gradient in lattice units
// (exact match to dust/earth.comp field()).
vec3 terr_field2_cubic(vec2 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.35, 1.15, px * rate);
    if (w <= 0.0)
        return vec3(0.0);
    vec2 q = p * rate;
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
    return vec3(val, grad) * w;
}

// Nyquist-bandlimited C2 quintic 2D value noise + analytical gradient in lattice units.
// Returns vec3(value, dval/dqx, dval/dqy) attenuated smoothly to 0 before sub-pixel aliasing.
vec3 terr_field2(vec2 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.25, 0.85, px * rate);
    if (w <= 0.0)
        return vec3(0.0);
    vec2 q = p * rate;
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
    return vec3(val, grad) * w;
}

// Anisotropic Nyquist-bandlimited C2 2D value noise + analytical gradient in lattice units.
vec3 terr_field2_vec(vec2 p, vec2 rate, float px)
{
    float w = 1.0 - smoothstep(0.25, 0.85, px * max(rate.x, rate.y));
    if (w <= 0.0)
        return vec3(0.0);
    vec2 q = p * rate;
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = terr_hash2(i);
    float b = terr_hash2(i + ivec2(1, 0));
    float c = terr_hash2(i + ivec2(0, 1));
    float d = terr_hash2(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
    return vec3(val, grad) * w;
}

// Analytical Nyquist-filtered mineral grit granules (exact match to dust/earth.comp:63-72).
// Returns vec4(slope.xy, albedo_tone_delta, top_coverage).
vec4 terr_grains2(vec2 p, float rate, float px)
{
    float fp = px * rate;
    if (fp > 0.26)
        return vec4(0.0);
    vec2 q_in = p * rate;
    ivec2 id = ivec2(floor(q_in));
    vec2 q = fract(q_in) - 0.5 - 0.22 * vec2(terr_hash2(id), terr_hash2(id + ivec2(71, 71)));
    float r = 0.12 + 0.16 * (0.5 + 0.5 * terr_hash2(id - ivec2(39, 39)));
    vec2 v = q / r;
    float f = length(v);
    float amount = (1.0 - smoothstep(0.18, 0.92, fp / r)) *
                   smoothstep(-0.53, 0.17, terr_hash2(id + ivec2(4, 4)));
    if (amount <= 0.0)
        return vec4(0.0);
    float top = amount * (1.0 - smoothstep(0.55, 1.08, f));
    float tone = top * (terr_hash2(id + ivec2(115, 115)) * 0.67 - 0.22)
               - amount * 0.32 * exp(-24.0 * (f - 1.0) * (f - 1.0));
    return vec4(v * top, tone, top);
}

// Project analytical XY slope onto base_n, blend back to base_n on steep faces,
// and preserve the visible hemisphere on grazing silhouettes.
vec3 terr_apply_slope(vec3 base_n, vec3 face_n, vec3 v, vec2 slope_xy, float slope_fade, float max_slope)
{
    vec3 grad = vec3(slope_xy, 0.0);
    grad = (grad - base_n * dot(base_n, grad)) * slope_fade;
    float glen = length(grad);
    if (glen > max_slope)
        grad *= max_slope / glen;
    vec3 shaded = normalize(base_n - grad);
    if (dot(shaded, face_n) < 0.25)
        shaded = normalize(mix(face_n, shaded, 0.5));
    shaded = normalize(shaded + max(0.0, min(0.10, dot(face_n, v)) - dot(shaded, v)) * v);
    return shaded;
}

// quality: 2 = primary G-buffer (full micro-optics), 1 = secondary RT bounce (fast 2-band albedo/roughness)
// blend_a: Halo's authored base.a blend mask (e.g. 1.0 = sand/dirt, 0.0 = grass on blended senv shaders; 1.0 on non-blended)
void terrain_pbr_eval(int quality, int biome, vec3 p, vec3 face_n, vec3 base_n, vec3 eye,
                      vec3 base_diffuse, float blend_a, float px,
                      out vec3 out_diffuse, out vec3 out_normal,
                      out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 bn = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    vec3 albedo = clamp(base_diffuse, 0.0, 1.0);
    float slope_fade = smoothstep(0.45, 0.72, fn.z);
    if (quality <= 0 || slope_fade <= 0.0)
    {
        out_diffuse = albedo;
        out_normal = bn;
        out_roughness = 0.88;
        out_f0 = vec3(0.024);
        out_f90 = vec3(0.45);
        return;
    }

    px = max(px, 1.0e-5);
    vec3 to_eye = eye - p;
    vec3 v = to_eye * inversesqrt(max(dot(to_eye, to_eye), 1.0e-10));
    float a_clamped = clamp(blend_a, 0.0, 1.0);

    // Fast 2-band secondary bounce path (wavefront / SER BSP hits)
    if (quality == 1)
    {
        vec3 b1 = terr_field2(p.xy, 8.0, px);
        vec3 b2 = terr_field2(TERR_SPIN * p.xy, 42.0, px);
        vec2 slope = b1.yz * 0.045 + (transpose(TERR_SPIN) * b2.yz) * 0.055;
        vec3 col = albedo * clamp(1.0 + 0.06 * b1.x + 0.07 * b2.x, 0.78, 1.24);
        float r = 0.86;
        vec3 f0 = vec3(0.024);
        vec3 f90 = vec3(0.45);

        if (biome == 0)
        {
            // BEACH: neutralize yellow cast slightly on sand to match primary G-buffer
            float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
            float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
            float luma = dot(col, TERR_LUM);
            col = mix(col, vec3(luma), 0.22 * sand_w) * mix(vec3(1.0), vec3(1.01, 0.99, 0.95), sand_w);
            r = mix(0.86, 0.82, sand_w);
            f0 = vec3(mix(0.022, 0.025, sand_w));
            f90 = vec3(mix(0.42, 0.55, sand_w));
        }
        else if (biome == 1)
        {
            // DESERT: authentic matte canyon earth + dry grassy undergrowth
            float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
            float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
            r = mix(0.89, 0.80, grass_w);
            f0 = vec3(mix(0.021, 0.026, grass_w));
            f90 = vec3(mix(0.36, 0.34, grass_w));
        }
        else if (biome == 2)
        {
            // FOREST: damp forest floor / moss
            r = 0.76;
            f0 = vec3(0.030);
            f90 = vec3(0.54);
        }
        else if (biome == 3)
        {
            // SNOW: crisp packed snow / ice
            r = 0.56;
            f0 = vec3(0.046);
            f90 = vec3(0.78);
        }
        else
        {
            // VOLCANIC: dark basalt ash
            r = 0.84;
            f0 = vec3(0.032);
            f90 = vec3(0.46);
        }

        out_diffuse = clamp(mix(albedo, col, slope_fade), 0.0, 1.0);
        out_normal = terr_apply_slope(bn, fn, v, slope, slope_fade, 0.42);
        out_roughness = r;
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    // Full primary G-buffer path (quality >= 2)
    vec3 res_col = albedo;
    vec2 res_slope = vec2(0.0);
    float res_rough = 0.86;
    vec3 res_f0 = vec3(0.024);
    vec3 res_f90 = vec3(0.45);
    float max_slope = 0.42;

    if (biome == 0)
    {
        // BEACH (b30 Silent Cartographer — from strata/surface.glsl)
        // Preserve Halo's authored blend_a (sand vs inland grass). No wet darkening here;
        // lt2_pt_water_under.comp applies live animated wave-swash wetness cleanly.
        float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
        float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
        vec2 qr = TERR_SPIN * p.xy;

        // Wind-aligned coordinate frame t from strata/surface.glsl:30
        vec2 t = vec2(dot(p.xy, vec2(0.82, -0.572)), dot(p.xy, vec2(0.572, 0.82)));
        vec3 bank_f = terr_field2(t, 3.7, px);
        vec3 skew_f = terr_field2_vec(t, vec2(4.6, 9.1), px);
        vec3 wake_f = terr_field2_vec(t, vec2(8.1, 4.8), px);
        vec3 med_f  = terr_field2(p.xy, 14.0, px);
        float loose = smoothstep(-0.6, 0.62, bank_f.x + 0.61 * skew_f.x + 0.38 * med_f.x);

        // Asymmetric analytical wind ripples (strata/surface.glsl:33-38), differentiated analytically
        float s_y5 = sin(t.y * 5.0);
        float c_y5 = cos(t.y * 5.0);
        float a1 = t.x * 8.0 + 1.1 * s_y5;
        float a2 = t.x * 23.0 + t.y * 9.0;
        float phase = 74.0 * t.y + 2.4 * sin(a1) + 0.84 * sin(a2)
                    + 2.7 * bank_f.x + 1.34 * wake_f.x + 0.49 * skew_f.x;
        float c_a1 = cos(a1);
        float c_a2 = cos(a2);
        vec2 dphase_dt = vec2(
            2.4 * 8.0 * c_a1 + 0.84 * 23.0 * c_a2
                + 2.7 * 3.7 * bank_f.y + 1.34 * 8.1 * wake_f.y + 0.49 * 4.6 * skew_f.y,
            74.0 + 2.4 * 5.5 * c_y5 * c_a1 + 0.84 * 9.0 * c_a2
                + 2.7 * 3.7 * bank_f.z + 1.34 * 4.8 * wake_f.z + 0.49 * 9.1 * skew_f.z);
        float rip_w1 = 1.0 - smoothstep(0.25, 0.85, px * 24.0);
        float rip_w2 = 1.0 - smoothstep(0.25, 0.85, px * 48.0);
        float rip_env = 0.23 + 0.77 * smoothstep(-0.63, 0.4, wake_f.x + 0.52 * skew_f.x);
        float rip_amp = 0.00185 * (0.08 + 0.92 * loose * loose) * rip_env;
        float drip_dphase = cos(phase) * rip_w1 + 0.47 * cos(phase * 2.0 - 0.65) * rip_w2;
        vec2 slope_t = dphase_dt * (rip_amp * drip_dphase)
                     + bank_f.yz * (0.00202 * 3.7)
                     + skew_f.yz * vec2(0.00082 * 4.6, 0.00082 * 9.1);
        vec2 sand_slope = vec2(0.82 * slope_t.x + 0.572 * slope_t.y,
                              -0.572 * slope_t.x + 0.82 * slope_t.y);

        // Fine mineral grain octaves (36, 115, 296, 759 wu^-1) with analytical gradients
        vec3 f_bank  = terr_field2(qr, 36.0, px);
        vec3 f_grain = terr_field2(p.xy, 115.0, px);
        vec3 f_grit  = terr_field2(qr, 296.0, px);
        vec3 f_dust  = terr_field2(p.xy, 759.0, px);
        vec2 micro_slope = (transpose(TERR_SPIN) * f_bank.yz) * 0.015
                         + f_grain.yz * 0.024
                         + (transpose(TERR_SPIN) * f_grit.yz) * 0.032
                         + f_dust.yz * 0.034;
        sand_slope += micro_slope * mix(0.58, 1.0, loose);

        // Sorted dark basalt wash streaks + Nyquist-clamped quartz/mica micro-glints
        vec3 f_stream = terr_field2_vec(qr, vec2(24.0 * 0.37, 24.0), px);
        float streak = smoothstep(0.19, 0.76, f_stream.x + 0.44 * f_bank.x + 0.21 * f_grit.x);
        float basalt = smoothstep(0.35, 0.85, -0.67 * f_grit.x - 0.41 * f_dust.x - 0.25 * f_grain.x)
                     * (0.26 + 0.74 * streak);
        float glint_aa = 1.0 - smoothstep(0.0012, 0.0045, px);
        vec3 f_cryst = glint_aa > 0.0
            ? terr_field2(TERR_SPIN * (p.xy + 0.00023 * vec2(f_bank.x, f_grain.x)), 1280.0, px)
            : vec3(0.0);
        float mica = smoothstep(0.46, 0.92, 0.58 * f_dust.x + 0.45 * f_grit.x + 0.62 * f_cryst.x) * glint_aa;

        // Neutralize harsh yellow cast slightly on sunlit sand while preserving map tones
        float luma = dot(albedo, TERR_LUM);
        vec3 sand_col = mix(albedo, vec3(luma), 0.22) * vec3(1.01, 0.99, 0.95);
        float grain_mod = clamp(1.0 + 0.055 * bank_f.x + 0.045 * f_bank.x + 0.085 * f_grain.x
                                + 0.12 * f_grit.x + 0.14 * f_dust.x, 0.72, 1.32);
        sand_col *= grain_mod * (1.0 + 0.18 * mica - 0.36 * basalt - 0.065 * streak);
        sand_col *= mix(vec3(1.0), vec3(1.03, 1.01, 0.97), loose);

        float sand_rough = clamp(0.80 + 0.055 * loose + 0.035 * f_grit.x - 0.30 * mica, 0.36, 0.94);
        vec3 sand_f0 = vec3(0.024 + 0.032 * mica);
        vec3 sand_f90 = vec3(0.55 + 0.18 * mica);

        // Inland grass (1 - sand_w): velvety organic multi-scale meadow micro-normals
        vec3 g1 = terr_field2(p.xy, 18.0, px);
        vec3 g2 = terr_field2(qr, 64.0, px);
        vec3 g3 = terr_field2(p.xy, 195.0, px);
        vec2 grass_slope = g1.yz * 0.030 + (transpose(TERR_SPIN) * g2.yz) * 0.040 + g3.yz * 0.044;
        float g_clump = 0.5 + 0.5 * g1.x;
        vec3 grass_col = albedo * clamp(0.98 + 0.06 * g1.x + 0.06 * g2.x + 0.05 * g3.x, 0.85, 1.15);
        grass_col *= mix(vec3(0.96, 0.99, 0.93), vec3(1.03, 1.04, 0.96), g_clump);
        float grass_rough = clamp(0.87 - 0.05 * g2.x, 0.82, 0.92);
        vec3 grass_f0 = vec3(0.022);
        vec3 grass_f90 = vec3(0.42);

        res_col = mix(grass_col, sand_col, sand_w);
        res_slope = mix(grass_slope, sand_slope, sand_w);
        res_rough = mix(grass_rough, sand_rough, sand_w);
        res_f0 = mix(grass_f0, sand_f0, sand_w);
        res_f90 = mix(grass_f90, sand_f90, sand_w);
    }
    else if (biome == 1)
    {
        // DESERT (bloodgulch, a50, ratrace — exact port of Astra's dust/earth.comp + dust/land.py + grass.py)
        // Halo's blended ground shaders pass blend_a = stage0.a (1.0 = dirt, 0.0 = grass);
        // non-blended shaders pass blend_a = 1.0 and fall back to green-dominance.
        float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
        float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
        float dirt_w = 1.0 - grass_w;
        max_slope = 0.65;

        vec2 p_land = TERR_LAND_ROT * p.xy;
        vec2 q = p.xy + vec2(0.44, -0.68) * p.z;
        vec2 rq = TERR_SPIN * q;
        vec2 rtq = transpose(TERR_SPIN) * q;

        // Procedural soil state from dust/land.py lines 42-68: loose sediment, hardpan compaction, mineral drift
        float loose = clamp(0.55 + 0.82 * terr_val2(p_land * 3.4)
                          + 0.43 * terr_val2(p_land * 10.0)
                          + 0.25 * terr_val2(p_land * 23.0), 0.03, 1.0);
        float packed0 = clamp(0.48 + 0.68 * terr_val2(p_land * vec2(4.8, 4.8 * 0.7))
                            + 0.30 * terr_val2(p_land * 14.0)
                            - 0.48 * (loose - 0.5), 0.0, 1.0) * dirt_w;
        float mineral = terr_val2(p_land * vec2(6.2, 6.2 * 0.37))
                      + 0.44 * terr_val2(p_land * vec2(27.0, 27.0 * 0.54));

        // Shallow Voronoi clay hairline fissures (land.py lines 51-61), strictly gated by px < 0.008
        // so distant pixels pay zero cost and never alias.
        float split = 0.0;
        vec2 split_grad = vec2(0.0);
        float split_fade = 1.0 - smoothstep(0.003, 0.008, px);
        if (split_fade > 0.0 && packed0 > 0.35 && dirt_w > 0.05)
        {
            float w19 = terr_val2(p_land * 19.0);
            float w67 = terr_val2(p_land * 67.0);
            float w23 = terr_val2(p_land * 23.0 + vec2(7.1, -3.9));
            float w82 = terr_val2(p_land * 82.0 + vec2(3.4, 5.2));
            vec2 uv_c = vec2(p.x * 17.0 + 0.20 * w19 + 0.066 * w67,
                             p.y * 21.0 + 0.17 * w23 + 0.054 * w82);
            ivec2 cell = ivec2(floor(uv_c));
            vec2 frac_c = fract(uv_c);
            float d1 = 9.0;
            float d2 = 9.0;
            vec2 v1 = vec2(0.0);
            vec2 v2 = vec2(0.0);
            for (int cy = -1; cy <= 1; cy++)
            {
                for (int cx = -1; cx <= 1; cx++)
                {
                    ivec2 nb = cell + ivec2(cx, cy);
                    vec2 jitter = vec2(terr_hash2(nb), terr_hash2(nb.yx + ivec2(154, 0))) * 0.39;
                    vec2 diff = vec2(float(cx), float(cy)) + 0.5 - jitter - frac_c;
                    float r2 = dot(diff, diff);
                    if (r2 < d1)
                    {
                        d2 = d1; v2 = v1;
                        d1 = r2; v1 = diff;
                    }
                    else if (r2 < d2)
                    {
                        d2 = r2; v2 = diff;
                    }
                }
            }
            float r1 = sqrt(max(d1, 1.0e-8));
            float r2s = sqrt(max(d2, 1.0e-8));
            float seam = r2s - r1;
            float mask_cr = clamp(1.6 * packed0 - 1.02 + 0.46 * terr_val2(p_land * 42.0), 0.0, 1.0);
            float g_cr = exp(-(seam / 0.036) * (seam / 0.036));
            split = g_cr * mask_cr * split_fade;
            vec2 dseam = (v1 / r1 - v2 / r2s) * vec2(17.0, 21.0);
            split_grad = dseam * (split * (seam / (0.036 * 0.036)) * 0.00072);
        }

        float packed = clamp(0.74 * packed0 + 0.19 * terr_val2(p_land * 28.0)
                           + 0.12 * terr_val2(p_land * 69.0), 0.0, 0.83) * dirt_w;
        float sand = 1.0 - packed;

        // Medium-scale sculpted erosion relief from dust/land.py lines 44-46 (3.4..28 wu^-1 = 10cm-1m)
        // which Astra's 2.17M-tri offline patch encoded in mesh normals. Essential in real-time
        // so the canyon floor has bold 3D undulations, runoff veins & clod hollows from 1m to 40m!
        vec3 e_swell = terr_field2_cubic(p_land, 5.7, px);
        vec3 e_gully = terr_field2_vec(p_land, vec2(16.0, 16.0 * 0.55), px);
        vec3 e_clod  = terr_field2_cubic(p_land, 28.0, px);
        vec3 e_vein  = terr_field2_vec(p_land + vec2(3.1, -1.7), vec2(5.3, 5.3 * 0.52), px);
        float vein_v = e_vein.x + 0.25 * terr_val2(p_land * vec2(19.0, 19.0 * 0.63));
        float vein_trough = exp(-vein_v * vein_v * 22.0);
        float bed_rel = 0.42 * e_swell.x + 0.30 * e_gully.x + 0.28 * e_clod.x * (0.49 + 0.77 * loose)
                      - 0.38 * vein_trough;
        vec2 bed_slope = transpose(TERR_LAND_ROT) * (
            0.145 * e_swell.yz +
            0.165 * e_gully.yz * vec2(1.0, 0.55) +
            0.155 * e_clod.yz * (0.49 + 0.77 * loose) +
            e_vein.yz * vec2(1.0, 0.52) * (0.34 * vein_v * vein_trough)
        ) * (1.0 - 0.29 * packed);

        // 6 silt bands from dust/earth.comp lines 85-87 (highest two gated for speed at distance)
        vec3 fa = terr_field2_cubic(q, 38.0, px);
        vec3 fb = terr_field2_cubic(rq, 117.0, px);
        vec3 fc = terr_field2_cubic(q, 310.0, px);
        vec3 fd = terr_field2_cubic(rq, 767.0, px);
        vec3 fe = (px * 1660.0 < 1.15) ? terr_field2_cubic(q, 1660.0, px) : vec3(0.0);
        vec3 ff = (px * 2890.0 < 1.15) ? terr_field2_cubic(rtq, 2890.0, px) : vec3(0.0);

        float mixDust = smoothstep(-0.36, 0.50, terr_val2(q * 4.9) + 0.34 * fa.x);
        float amp = mix(0.73, 0.84 + 0.28 * mixDust, sand);

        // Analytical medium-scale erosion + fine silt & mineral grit slopes (earth.comp lines 92-97)
        vec2 dirt_slope = bed_slope
                        + (0.088 * fa.yz
                         + 0.115 * (transpose(TERR_SPIN) * fb.yz)
                         + 0.135 * fc.yz
                         + 0.145 * (transpose(TERR_SPIN) * fd.yz)
                         + 0.150 * fe.yz
                         + 0.130 * (TERR_SPIN * ff.yz)) * amp;

        vec4 grit = terr_grains2(rq, 194.0, px);
        vec4 dust = terr_grains2(q, 509.0, px);
        float granules = 0.52 + 0.39 * sand + 0.15 * loose;
        dirt_slope -= granules * ((transpose(TERR_SPIN) * grit.xy) * 0.55 + dust.xy * 0.46);

        // Subtle wind waves from land.py line 66-68 (203*x + 111*y, Nyquist-clamped at ~37 wu^-1)
        float wave_aa = 1.0 - smoothstep(0.35, 1.15, px * 37.0);
        if (wave_aa > 0.0 && dirt_w > 0.05)
        {
            float w_ph = 203.0 * p.x + 111.0 * p.y
                       + 2.8 * terr_val2(p_land * 6.0)
                       + 0.45 * terr_val2(p_land * 27.0);
            float dw = cos(w_ph) * 0.00045 * sand * wave_aa;
            dirt_slope += vec2(203.0, 111.0) * dw;
        }
        dirt_slope += split_grad;

        // Exact earth.comp desert pigment, clump, coarse breakup, mineral grit & silt/sand tints (lines 106-130)
        float fine = 0.090 * fa.x + 0.136 * fb.x + 0.200 * fc.x
                   + 0.220 * fd.x + 0.245 * fe.x + 0.310 * ff.x;
        float tone = clamp(1.0 + amp * fine + granules * (grit.z + dust.z), 0.24, 1.85);
        float macro_tone = clamp(1.0 + 0.16 * bed_rel + 0.075 * terr_val2(p_land * 3.0)
                               + 0.065 * terr_val2(p_land * 22.0), 0.66, 1.34);
        float clump = smoothstep(0.09, 0.72, 0.55 * fb.x + 0.20 * fd.x + 0.61 * fc.x);
        float silt = smoothstep(-0.69, 0.80, mineral + 0.24 * fa.x);
        float coarse_raw = fc.x + 0.34 * fb.x + 0.23 * fd.x;
        float coarse = smoothstep(0.12, 0.81, abs(coarse_raw)) * (1.0 - 0.34 * packed);

        vec3 dirt_col = albedo * tone * macro_tone;
        dirt_col *= 1.0 + 0.26 * (clump - 0.33);
        dirt_col *= 1.0 + coarse * sign(coarse_raw) * 0.40;
        dirt_col += vec3(0.068, 0.046, 0.022) * grit.w * granules;
        dirt_col *= mix(vec3(0.925, 0.920, 0.860), vec3(0.755, 1.010, 1.120), silt);
        dirt_col *= mix(1.01, 0.91, mixDust) * (1.0 - 0.26 * split - 0.16 * vein_trough);
        dirt_col *= mix(vec3(0.926, 0.940, 0.890), vec3(1.060, 1.140, 1.060), sand);

        float dirt_rough = clamp(0.84 + 0.083 * sand + 0.037 * fc.x, 0.81, 0.97);
        vec3 dirt_f0 = vec3(0.019 + 0.003 * packed);
        vec3 dirt_f90 = vec3(0.36);

        // Desert grassy hills undergrowth (matching earth6grass-0-0.webp & tools/scenery/grass.py):
        // multi-scale anisotropic green turf + golden dry straw streaks so distant hills blend
        // seamlessly with foreground 3D curved grass tufts & flat straw.
        vec3 grass_col = dirt_col;
        vec2 grass_slope = dirt_slope;
        float grass_rough = dirt_rough;
        vec3 grass_f0 = dirt_f0;
        vec3 grass_f90 = dirt_f90;
        if (grass_w > 0.001)
        {
            float vigor = clamp(0.49 + 0.58 * terr_val2(p_land * vec2(6.7, 6.7 * 0.63))
                              + 0.34 * terr_val2(p_land * 15.0)
                              + 0.18 * terr_val2(p_land * 41.0), 0.0, 1.0);
            float patch_dry = 0.62 * (0.5 + 0.5 * terr_val2(rq * 2.94))
                            + 0.38 * (0.5 + 0.5 * terr_val2(rq * 11.9));
            vec3 g_macro  = terr_field2_cubic(p_land, 5.2, px);
            vec3 g_clump  = terr_field2_cubic(p_land, 14.0, px);
            vec3 g_tuft   = terr_field2_vec(p_land, vec2(26.0, 48.0), px);
            vec3 g_blade1 = terr_field2_vec(p_land, vec2(84.0, 265.0), px);
            vec3 g_blade2 = terr_field2_vec(rq, vec2(215.0, 72.0), px);
            vec3 g_micro  = (px * 460.0 < 1.15) ? terr_field2_cubic(q, 460.0, px) : vec3(0.0);

            float dry_patch = smoothstep(0.14, 0.82, (1.0 - vigor) * 0.78 + 0.32 * (1.0 - grass_w)
                                       + 0.42 * (patch_dry - 0.5) + 0.24 * g_macro.x + 0.20 * g_clump.x);
            float straw_blade = smoothstep(0.14, 0.74, 0.38 * g_tuft.x + 0.36 * g_blade1.x + 0.26 * g_blade2.x)
                              * (0.28 + 0.72 * dry_patch);
            float thatch = smoothstep(-0.62, 0.46, 0.32 * g_macro.x + 0.36 * g_clump.x + 0.32 * g_tuft.x
                                    + 0.24 * g_blade1.x + 0.18 * g_blade2.x);

            // Vibrant chlorophyll green + golden dry straw (grass.py linear equivalent)
            vec3 green_turf = albedo * mix(vec3(0.72, 1.10, 0.52), vec3(0.92, 1.18, 0.58), vigor);
            vec3 straw_tint = vec3(0.38, 0.24, 0.068) * (0.84 + 0.30 * g_tuft.x + 0.22 * g_micro.x);
            grass_col = mix(green_turf, straw_tint, clamp(dry_patch * 0.34 + straw_blade * 0.48, 0.0, 0.78));
            grass_col *= mix(0.56, 1.24, thatch) * clamp(1.0 + 0.14 * g_tuft.x + 0.14 * g_micro.x + 0.10 * g_blade1.x, 0.70, 1.30);

            grass_slope = (transpose(TERR_LAND_ROT) * (g_macro.yz * 0.11 + g_clump.yz * 0.14
                        + g_tuft.yz * vec2(0.11, 0.17) + g_blade1.yz * vec2(0.09, 0.16)))
                        + (transpose(TERR_SPIN) * (g_blade2.yz * vec2(0.15, 0.08)))
                        + g_micro.yz * 0.12;
            grass_rough = clamp(mix(0.84, 0.64, thatch) - 0.06 * straw_blade, 0.60, 0.90);
            grass_f0 = vec3(0.024 + 0.006 * thatch);
            grass_f90 = vec3(0.34);
        }

        res_col = mix(grass_col, dirt_col, dirt_w);
        res_slope = mix(grass_slope, dirt_slope, dirt_w);
        res_rough = mix(grass_rough, dirt_rough, dirt_w);
        res_f0 = mix(grass_f0, dirt_f0, dirt_w);
        res_f90 = mix(grass_f90, dirt_f90, dirt_w);
    }
    else if (biome == 2)
    {
        // FOREST (a30, c10, beavercreek): damp rich peat soil + mossy forest floor grain
        vec2 qr = TERR_SPIN * p.xy;
        vec3 f_damp = terr_field2(p.xy, 3.2, px);
        vec3 f1 = terr_field2(p.xy, 24.0, px);
        vec3 f2 = terr_field2(qr, 85.0, px);
        vec3 f3 = terr_field2(p.xy, 240.0, px);
        vec3 f4 = terr_field2(qr, 620.0, px);

        float moss_dom = smoothstep(0.015, 0.10, albedo.g - max(albedo.r, albedo.b) * 0.92);
        float moss_w = clamp(max(1.0 - a_clamped, moss_dom), 0.0, 1.0);
        float damp = smoothstep(-0.15, 0.65, f_damp.x + 0.35 * f1.x) * (1.0 - 0.35 * moss_w);

        vec2 slope = f1.yz * 0.028
                   + (transpose(TERR_SPIN) * f2.yz) * 0.038
                   + f3.yz * 0.042
                   + (transpose(TERR_SPIN) * f4.yz) * 0.036;
        res_slope = slope * mix(1.0, 0.72, damp);

        float grain = clamp(1.0 + 0.05 * f1.x + 0.06 * f2.x + 0.06 * f3.x + 0.05 * f4.x, 0.84, 1.18);
        vec3 soil_col = albedo * grain * mix(vec3(1.0), vec3(0.84, 0.85, 0.82), damp * 0.55);
        vec3 moss_col = albedo * grain * mix(vec3(0.86, 0.96, 0.80), vec3(1.06, 1.12, 0.92), 0.5 + 0.5 * f2.x);

        res_col = mix(soil_col, moss_col, moss_w);
        res_rough = clamp(mix(0.84, 0.64, damp) + 0.04 * f2.x + 0.04 * moss_w, 0.64, 0.88);
        res_f0 = vec3(mix(0.026, 0.038, damp));
        res_f90 = vec3(mix(0.48, 0.68, damp));
    }
    else if (biome == 3)
    {
        // SNOW (b40, c40, sidewinder): wind-sculpted sastrugi ridges + powder/packed crust + ice glints
        vec2 t = vec2(dot(p.xy, vec2(0.866, -0.5)), dot(p.xy, vec2(0.5, 0.866)));
        vec3 f_drift = terr_field2_vec(t, vec2(1.4, 2.8), px);
        vec3 f_sast  = terr_field2_vec(t, vec2(4.2, 11.0), px);
        vec3 f_crust = terr_field2(p.xy, 42.0, px);
        vec3 f_powd  = terr_field2(TERR_SPIN * p.xy, 165.0, px);
        vec3 f_spark = terr_field2(p.xy, 480.0, px);

        // Analytical sastrugi anisotropic ridges at 2.8 & 11 wu^-1
        float sas_phase1 = 17.6 * t.y + 1.8 * sin(t.x * 3.1) + 2.1 * f_drift.x;
        float sas_w1 = 1.0 - smoothstep(0.25, 0.85, px * 6.0);
        float sas_phase2 = 69.0 * t.y + 1.4 * sin(t.x * 9.5 + 0.8 * t.y) + 1.5 * f_sast.x;
        float sas_w2 = 1.0 - smoothstep(0.25, 0.85, px * 22.0);

        float c_s1 = cos(t.x * 3.1);
        float c_s2 = cos(t.x * 9.5 + 0.8 * t.y);
        vec2 ds1_dt = vec2(1.8 * 3.1 * c_s1 + 2.1 * 1.4 * f_drift.y,
                           17.6 + 2.1 * 2.8 * f_drift.z);
        vec2 ds2_dt = vec2(1.4 * 9.5 * c_s2 + 1.5 * 4.2 * f_sast.y,
                           69.0 + 1.4 * 0.8 * c_s2 + 1.5 * 11.0 * f_sast.z);
        float d_wave1 = (cos(sas_phase1) + 0.35 * cos(sas_phase1 * 2.0 - 0.5)) * sas_w1;
        float d_wave2 = (cos(sas_phase2) + 0.30 * cos(sas_phase2 * 2.0 - 0.6)) * sas_w2;

        vec2 slope_t = ds1_dt * (0.0055 * d_wave1) + ds2_dt * (0.00095 * d_wave2)
                     + f_drift.yz * 0.045 + f_sast.yz * 0.040;
        vec2 slope = vec2(0.866 * slope_t.x + 0.5 * slope_t.y,
                         -0.5 * slope_t.x + 0.866 * slope_t.y);

        float ice_hue = smoothstep(0.02, 0.12, albedo.b - albedo.r * 1.02);
        float packed = clamp(smoothstep(-0.20, 0.62, f_drift.x + 0.45 * f_sast.x) + 0.55 * ice_hue, 0.0, 1.0);
        slope += (f_crust.yz * 0.038 + (transpose(TERR_SPIN) * f_powd.yz) * 0.055 + f_spark.yz * 0.052)
               * mix(1.0, 0.42, packed);

        // Nyquist-bandlimited ice-crystal micro-glints (zero temporal fireflies)
        float glint_aa = 1.0 - smoothstep(0.0014, 0.0052, px);
        vec3 f_ice = glint_aa > 0.0 ? terr_field2(TERR_SPIN * p.xy, 1180.0, px) : vec3(0.0);
        float glint = smoothstep(0.48, 0.92, 0.55 * f_spark.x + 0.68 * f_ice.x) * glint_aa;

        float snow_mod = clamp(1.0 + 0.045 * f_drift.x + 0.040 * f_sast.x
                               + 0.045 * f_crust.x + 0.055 * f_powd.x, 0.82, 1.18);
        vec3 snow_col = albedo * snow_mod;
        snow_col *= mix(vec3(1.01, 1.01, 1.02), vec3(0.95, 0.98, 1.04), packed * 0.55);
        snow_col += vec3(0.055, 0.065, 0.080) * glint;

        res_col = snow_col;
        res_slope = slope;
        res_rough = clamp(mix(0.80, 0.38, packed) + 0.04 * f_powd.x - 0.16 * glint, 0.34, 0.82);
        res_f0 = vec3(clamp(mix(0.035, 0.058, packed) + 0.037 * glint, 0.035, 0.095));
        res_f90 = vec3(clamp(mix(0.72, 0.86, packed) + 0.04 * glint, 0.72, 0.90));
    }
    else
    {
        // VOLCANIC (d20): dark basalt ash & pitted volcanic grit
        vec2 qr = TERR_SPIN * p.xy;
        vec3 f1 = terr_field2(p.xy, 16.0, px);
        vec3 f2 = terr_field2(qr, 68.0, px);
        vec3 f3 = terr_field2(p.xy, 220.0, px);
        vec3 f4 = terr_field2(qr, 580.0, px);

        float pits = smoothstep(0.28, 0.78, -f2.x - 0.55 * f3.x);
        float ash = smoothstep(-0.25, 0.55, f1.x + 0.30 * f2.x);

        res_slope = f1.yz * 0.032
                  + (transpose(TERR_SPIN) * f2.yz) * (0.042 + 0.025 * pits)
                  + f3.yz * 0.045
                  + (transpose(TERR_SPIN) * f4.yz) * 0.036;

        float mod_v = clamp(1.0 + 0.05 * f1.x + 0.07 * f2.x + 0.07 * f3.x + 0.05 * f4.x, 0.80, 1.22);
        res_col = albedo * mod_v * (1.0 - 0.24 * pits)
                * mix(vec3(0.95, 0.94, 0.96), vec3(1.04, 1.00, 0.96), ash);
        res_rough = clamp(0.76 + 0.14 * ash + 0.06 * pits - 0.04 * f3.x, 0.72, 0.94);
        res_f0 = vec3(mix(0.040, 0.028, ash));
        res_f90 = vec3(mix(0.56, 0.40, ash));
    }

    out_diffuse = clamp(mix(albedo, res_col, slope_fade), 0.0, 1.0);
    out_normal = terr_apply_slope(bn, fn, v, res_slope, slope_fade, max_slope);
    out_roughness = mix(0.88, res_rough, slope_fade);
    out_f0 = mix(vec3(0.024), res_f0, slope_fade);
    out_f90 = mix(vec3(0.45), res_f90, slope_fade);
}

#ifndef PT_MAT_SCENERY_FAMILY_CLIFF
#define PT_MAT_SCENERY_FAMILY_CLIFF 7u
#endif

uint cliff_hash3(ivec3 cell)
{
    uvec3 v = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = (v.x ^ v.y ^ v.z) + 0x6a09e667u;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return h ^ (h >> 16u);
}

float cliff_val3(ivec3 cell)
{
    return float(cliff_hash3(cell) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 cliff_band(vec3 p, float rate, float px)
{
    float w = 1.0 - smoothstep(0.27, 0.92, px * rate);
    if (w <= 0.0)
        return vec4(0.0);
    vec3 q = p * rate;
    ivec3 i = ivec3(floor(q));
    vec3 f = fract(q);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec3 du = 6.0 * f * (1.0 - f);
    vec4 a = vec4(cliff_val3(i), cliff_val3(i + ivec3(0, 1, 0)),
                  cliff_val3(i + ivec3(0, 0, 1)), cliff_val3(i + ivec3(0, 1, 1)));
    vec4 b = vec4(cliff_val3(i + ivec3(1, 0, 0)), cliff_val3(i + ivec3(1, 1, 0)),
                  cliff_val3(i + ivec3(1, 0, 1)), cliff_val3(i + ivec3(1, 1, 1)));
    vec4 x = mix(a, b, u.x);
    vec2 y = mix(x.xz, x.yw, u.y);
    vec4 dx = b - a;
    vec3 grad = vec3(mix(mix(dx.x, dx.y, u.y), mix(dx.z, dx.w, u.y), u.z),
                     mix(x.y - x.x, x.w - x.z, u.z), y.y - y.x);
    return w * vec4(mix(y.x, y.y, u.z), du * grad);
}

vec4 cliff_grain(vec3 p, float rate, float px, mat3 basis)
{
    vec4 g = cliff_band(basis * p, rate, px);
    return vec4(g.x, transpose(basis) * g.yzw);
}

// Analytical world-space procedural cliff & ice wall PBR (faithful real-time port of
// tools/scenery/surface.glsl SC_CLIFF / SC_ICE — material-only, zero geometry shift).
// profile: 0=beach, 1=desert (Blood Gulch/a50 sandstone ledges & rinds), 2=forest,
//          3=snow (frosted rock), 4=volcanic, 5=ice (b40_cliff_ice / sidewinder cliff).
void cliff_pbr_eval(int quality, int profile, vec3 p, vec3 face_n, vec3 base_n, vec3 eye,
                    vec3 base_diffuse, float px,
                    out vec3 out_diffuse, out vec3 out_normal,
                    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    px = max(1.0e-5, px);
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 bn = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    vec3 v = (eye - p) / max(length(eye - p), 1.0e-5);
    vec3 base = max(base_diffuse, vec3(0.0));
    bool ice = (profile == 5);
    float rough = ice ? 0.39 : 0.82;
    vec3 f0 = ice ? vec3(0.026) : vec3(0.036);
    vec3 f90 = ice ? vec3(0.78) : vec3(0.56);

    if (quality <= 0)
    {
        out_diffuse = clamp(base, 0.0, 1.0);
        out_normal = bn;
        out_roughness = rough;
        out_f0 = f0;
        out_f90 = f90;
        return;
    }

    vec4 mass = cliff_band(p, 0.54, px);
    vec4 fracture = cliff_band(p, 2.65, px);
    vec4 shelf = cliff_band((p + vec3(0.03 * fracture.x + 0.07 * mass.x)) * vec3(0.51, 0.58, 1.55), 1.7, px);
    vec3 slope = 0.139 * mass.yzw + 0.173 * fracture.yzw + 0.125 * shelf.yzw;
    float gain = 1.0 + 0.14 * shelf.x + 0.124 * mass.x + 0.103 * fracture.x;

    if (quality >= 2)
    {
        vec3 q = p * vec3(0.77, 0.83, 1.22) + 0.074 * mass.x + 0.025 * fracture.x;
        const mat3 basis = mat3(0.36, 0.48, -0.80, -0.80, 0.60, 0.0, 0.48, 0.64, 0.60);
        vec4 chip = cliff_grain(q, 12.0, px, basis);
        vec4 grain = cliff_grain(p, 48.0, px, transpose(basis));
        vec4 grit = cliff_grain(p, 215.0, px, basis * basis);
        // Fast analytical crack ridge (avoids 27-tap 3x3x3 Voronoi cost on full-screen 4K cliffs)
        float seam_c = chip.x + 0.47 * fracture.x + 0.22 * grain.x;
        float cut = (1.0 - smoothstep(0.015, 0.14, abs(seam_c))) * smoothstep(-0.16, 0.61, chip.x + 0.47 * fracture.x);
        cut *= 1.0 - smoothstep(0.024, 0.128, px);
        slope += 0.136 * chip.yzw + 0.106 * grain.yzw + 0.061 * grit.yzw
               + (2.0 * smoothstep(-0.10, 0.10, seam_c) - 1.0) * chip.yzw * (0.38 * cut);
        gain += 0.107 * chip.x + 0.13 * grain.x + 0.11 * grit.x - 0.30 * cut;
        rough += 0.067 * grain.x + 0.08 * cut;

        if (profile == 1 && !ice)
        {
            // Blood Gulch / a50 Desert sandstone: broken local ledges, weathered rind & fine sand grit
            vec3 bed = vec3(0.57, 0.70, 1.87);
            vec4 layer = cliff_band((p + 0.058 * fracture.x + 0.014 * chip.x) * bed, 4.7, px);
            float seam = layer.x + 0.31 * shelf.x + 0.17 * chip.x + 0.065 * grain.x;
            float wear = smoothstep(-0.27, 0.49, 0.50 * fracture.x + 0.42 * chip.x + 0.37 * grain.x);
            float notch = 1.0 - smoothstep(0.005, 0.17, abs(seam));
            slope += (2.0 * smoothstep(-0.118, 0.118, seam) - 1.0) * layer.yzw * bed * (0.15 * notch * wear);
            gain += 0.125 * layer.x - 0.24 * notch * wear;
            vec4 sand = cliff_band(p, 451.0, px);
            float vein = chip.x + 0.38 * grain.x + 0.18 * grit.x;
            float rind = (1.0 - smoothstep(0.015, 0.18, abs(vein))) * smoothstep(-0.27, 0.52, fracture.x);
            slope += 0.112 * grit.yzw + 0.111 * sand.yzw + 0.095 * grain.yzw;
            slope += (2.0 * smoothstep(-0.116, 0.116, vein) - 1.0) * rind * (0.17 * chip.yzw + 0.085 * grain.yzw);
            gain += 0.134 * chip.x + 0.085 * grit.x + 0.15 * sand.x - 0.145 * rind;
            // Preserve the map's local hue while compressing baked low-res streaks
            float y = dot(base, vec3(0.27, 0.62, 0.11));
            base *= clamp(pow(0.207 / max(y, 0.015), 0.42), 0.68, 1.68);
            base *= vec3(1.0, 0.96, 0.92) + vec3(0.02, 0.065, 0.10) * chip.x;
        }
    }

    vec3 col = base * mix(1.0, clamp(gain, 0.36, 1.68), ice ? 0.52 : 1.0);
    vec3 s_tan = slope * (ice ? 0.56 : 1.0);
    s_tan -= bn * dot(bn, s_tan);
    vec3 shaded = normalize(bn - s_tan * min(0.88, 1.05 / max(length(s_tan), 1.0e-4)));
    shaded = normalize(shaded + max(0.0, min(0.10, dot(fn, v)) - dot(shaded, v)) * v);
    if (dot(shaded, fn) < 0.25)
        shaded = normalize(mix(fn, shaded, 0.5));

    if (profile == 3 || ice)
    {
        float frost = smoothstep(0.53, 0.94, fn.z + 0.10 * mass.x + 0.064 * fracture.x);
        col = mix(col, vec3(0.69, 0.75, 0.82), (ice ? 0.40 : 0.54) * frost);
        rough = mix(rough, 0.89, frost);
    }

    out_diffuse = clamp(col, 0.0, 1.0);
    out_normal = shaded;
    out_roughness = clamp(rough, 0.22, 0.96);
    out_f0 = f0;
    out_f90 = f90;
}

#endif
