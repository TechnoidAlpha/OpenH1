// SCENERY_ROCK.GLSL
//
// Procedural world-space rock PBR (ported from tools/rock_study/rock.glsl and
// tools/scenery/surface.glsl) with quality tiers for primary G-buffer and
// secondary wavefront/SER path-traced hits.
//
// Track 31C: Consumes load-time seamless tileable LUTs (lt2_surface_bake_terrain.comp)
// published in PbrMaterials[4095]:
//   - stoneBand(): 2-tap hardware-mipmapped 3D-from-2D periodic noise (replaces 8x 3D hashes)
//   - stoneJointLut(): dominant-axis triplanar Voronoi LUT (replaces 27-cell 3x3x3 Voronoi loop)
//   - stoneMicroLut(): dominant-axis triplanar Toksvig-mipmapped rock micro-PBR (replaces
//     4x high-frequency 3D bands: chip@53, flake@174, grit@487, fine@982)
// Falls back cleanly to a compact zero-loop fast path if LUTs are unbaked.

#ifndef SCENERY_ROCK_GLSL
#define SCENERY_ROCK_GLSL

#define ROCK_LUT_MAT_ID 4095u
#define ROCK_LUT_MAGIC  0x54455200u

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
uint rock_lut_noise_slot()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) != ROCK_LUT_MAGIC)
        return 0u;
    uint s = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 2u) & 0xFFFFu;
    return (s > 0u && s < HIT_TEXTURES) ? s : 0u;
}

uint rock_lut_voronoi_slot()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) != ROCK_LUT_MAGIC)
        return 0u;
    uint s = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 2u) >> 16u;
    return (s > 0u && s < HIT_TEXTURES) ? s : 0u;
}

uvec2 rock_lut_micro_slots()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) != ROCK_LUT_MAGIC)
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 6u) >> 16u;
    uint os = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 7u) & 0xFFFFu;
    if (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES)
        return uvec2(ns, os);
    return uvec2(0u);
}
#endif

// Value and analytical gradient in lattice units. Each octave disappears
// when its cells are smaller than the footprint.
vec4 stoneBand(vec3 p, float rate, float px)
{
    float weight = 1.0 - smoothstep(0.27, 0.92, px * rate);
    if (weight <= 0.0)
        return vec4(0.0);
    vec3 q = p * rate;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uint nslot = rock_lut_noise_slot();
    if (nslot != 0u)
    {
        float iz = floor(q.z);
        float fz = fract(q.z);
        float uz = fz * fz * (3.0 - 2.0 * fz);
        float duz = 6.0 * fz * (1.0 - fz);
        const float INV_P = 1.0 / 32.0;
        vec2 uv0 = (q.xy + iz * vec2(17.0, 31.0)) * INV_P;
        vec2 uv1 = uv0 + vec2(17.0 * INV_P, 31.0 * INV_P);
        float d = px * rate * INV_P;
        vec3 s0 = textureGrad(hit_textures[nslot], uv0, vec2(d, 0.0), vec2(0.0, d)).rgb;
        vec3 s1 = textureGrad(hit_textures[nslot], uv1, vec2(d, 0.0), vec2(0.0, d)).rgb;
        float val = mix(s0.x, s1.x, uz);
        vec3 gradient = vec3(mix(s0.yz, s1.yz, uz), duz * (s1.x - s0.x));
        return weight * vec4(val, gradient);
    }
#endif
    // Compact zero-hash C-infinity fallback when noise LUT is unbaked
    vec3 ph = q * 1.7 + q.yzx * 0.9;
    vec3 s = sin(ph);
    vec3 c = cos(ph);
    float val = (s.x + s.y + s.z) * (1.0 / 3.0);
    vec3 gradient = (c * 1.7 + c.zxy * 0.9) * (1.0 / 3.0);
    return weight * vec4(val, gradient);
}

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
// Dominant-axis triplanar lookup of pre-baked periodic Voronoi LUT (P=12 cells/tile):
// replaces the 27-iteration 3x3x3 3D Voronoi loop with 1..3 hardware-mipmapped taps.
float stoneJointLut(uint vslot, vec3 q, vec3 tw, vec3 scale, float px, out vec3 axis, out float tint)
{
    const float INV_P = 1.0 / 12.0;
    float best_edge = 1.0;
    vec3 best_axis = vec3(1.0, 0.0, 0.0);
    tint = 0.0;

    if (tw.x > 0.02)
    {
        vec2 du = vec2(px * scale.y * INV_P, px * scale.z * INV_P);
        vec4 s = textureGrad(hit_textures[vslot], q.yz * INV_P, vec2(du.x, 0.0), vec2(0.0, du.y));
        float e = mix(1.0, s.x, smoothstep(0.02, 0.25, tw.x));
        if (e < best_edge)
        {
            best_edge = e;
            best_axis = vec3(0.0, s.y, s.z);
        }
        tint += tw.x * s.w;
    }
    if (tw.y > 0.02)
    {
        vec2 du = vec2(px * scale.x * INV_P, px * scale.z * INV_P);
        vec4 s = textureGrad(hit_textures[vslot], (q.xz + vec2(3.7, -2.3)) * INV_P, vec2(du.x, 0.0), vec2(0.0, du.y));
        float e = mix(1.0, s.x, smoothstep(0.02, 0.25, tw.y));
        if (e < best_edge)
        {
            best_edge = e;
            best_axis = vec3(s.y, 0.0, s.z);
        }
        tint += tw.y * s.w;
    }
    if (tw.z > 0.02)
    {
        vec2 du = vec2(px * scale.x * INV_P, px * scale.y * INV_P);
        vec4 s = textureGrad(hit_textures[vslot], (q.xy + vec2(-4.1, 5.3)) * INV_P, vec2(du.x, 0.0), vec2(0.0, du.y));
        float e = mix(1.0, s.x, smoothstep(0.02, 0.25, tw.z));
        if (e < best_edge)
        {
            best_edge = e;
            best_axis = vec3(s.y, s.z, 0.0);
        }
        tint += tw.z * s.w;
    }
    float al2 = dot(best_axis, best_axis);
    axis = al2 > 1.0e-6 ? (best_axis * inversesqrt(al2)) : vec3(1.0, 0.0, 0.0);
    return best_edge;
}

// Dominant-axis triplanar lookup of Toksvig-mipmapped rock micro-detail (0.25wu tile).
void stoneMicroLut(uvec2 slots, vec3 p, vec3 tw, float px,
                   out vec3 micro_slope, out float grain, out float chip_x,
                   out float toksvig_rough, out float mica, out float pits)
{
    const float UV_SCALE = 4.0;
    float d = px * UV_SCALE;
    vec2 gx = vec2(d, 0.0);
    vec2 gy = vec2(0.0, d);
    micro_slope = vec3(0.0);
    grain = 0.0;
    chip_x = 0.0;
    toksvig_rough = 0.0;
    mica = 0.0;
    pits = 0.0;

    if (tw.x > 0.02)
    {
        vec2 uv = p.yz * UV_SCALE;
        vec4 nt = textureGrad(hit_textures[slots.x], uv, gx, gy);
        vec4 ot = textureGrad(hit_textures[slots.y], uv, gx, gy);
        vec3 dec = (nt.rgb * 255.0 - vec3(128.0)) / vec3(127.0);
        vec2 sl = dec.xy / max(dec.z, 0.25);
        micro_slope += tw.x * vec3(0.0, sl.x, sl.y);
        grain += tw.x * (nt.a * 2.0 - 1.0);
        chip_x += tw.x * (ot.r * 2.0 - 1.0);
        toksvig_rough += tw.x * ot.g;
        mica += tw.x * ot.b;
        pits += tw.x * ot.a;
    }
    if (tw.y > 0.02)
    {
        vec2 uv = (p.xz + vec2(0.13, -0.07)) * UV_SCALE;
        vec4 nt = textureGrad(hit_textures[slots.x], uv, gx, gy);
        vec4 ot = textureGrad(hit_textures[slots.y], uv, gx, gy);
        vec3 dec = (nt.rgb * 255.0 - vec3(128.0)) / vec3(127.0);
        vec2 sl = dec.xy / max(dec.z, 0.25);
        micro_slope += tw.y * vec3(sl.x, 0.0, sl.y);
        grain += tw.y * (nt.a * 2.0 - 1.0);
        chip_x += tw.y * (ot.r * 2.0 - 1.0);
        toksvig_rough += tw.y * ot.g;
        mica += tw.y * ot.b;
        pits += tw.y * ot.a;
    }
    if (tw.z > 0.02)
    {
        vec2 uv = (p.xy + vec2(-0.11, 0.17)) * UV_SCALE;
        vec4 nt = textureGrad(hit_textures[slots.x], uv, gx, gy);
        vec4 ot = textureGrad(hit_textures[slots.y], uv, gx, gy);
        vec3 dec = (nt.rgb * 255.0 - vec3(128.0)) / vec3(127.0);
        vec2 sl = dec.xy / max(dec.z, 0.25);
        micro_slope += tw.z * vec3(sl.x, sl.y, 0.0);
        grain += tw.z * (nt.a * 2.0 - 1.0);
        chip_x += tw.z * (ot.r * 2.0 - 1.0);
        toksvig_rough += tw.z * ot.g;
        mica += tw.z * ot.b;
        pits += tw.z * ot.a;
    }
}
#endif

vec3 sceneryRockTilt(vec3 n, vec3 slope, vec3 v)
{
    vec3 t = normalize(n - (slope - n * dot(n, slope)));
    return normalize(t + max(0.0, min(0.1, dot(n, v)) - dot(t, v)) * v);
}

// Profiles 0 beach, 1 desert, 2 forest, 3 snow, 4 volcanic.
// base is linear RGB. groundHeight is signed distance above the local
// ground along world Z. Pass a large positive value for an unplaced sample.
void rockSurface(vec3 p, vec3 surface, vec3 eye, vec3 base, float px, float groundHeight,
                 int profile, out vec3 diffuse, out vec3 shaded, out float roughness,
                 out vec3 f0, out vec3 f90)
{
    px = max(0.00001, px);
    vec3 n = dot(surface, surface) > 1.0e-8 ? normalize(surface) : vec3(0.0, 0.0, 1.0);
    vec3 v = (eye - p) / max(length(eye - p), 0.00001);
    vec4 mass = stoneBand(p, 4.3, px);
    vec4 plate = stoneBand(p, 15.0, px);

    float chip_x = 0.0, flake_x = 0.0, grain = 0.0, mica = 0.0, pits_val = 0.0;
    vec3 chip_grad = vec3(0.0);
    vec3 slope = 0.10 * mass.yzw + 0.125 * plate.yzw;
    float base_rough = 0.77;
    bool use_toksvig_rough = false;

    vec3 tw = pow(max(abs(n) - 0.20, 0.0), vec3(4.0));
    tw /= max(tw.x + tw.y + tw.z, 1.0e-5);

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 micro_slots = rock_lut_micro_slots();
    if (micro_slots.x != 0u)
    {
        vec3 micro_slope;
        float toksvig_r;
        stoneMicroLut(micro_slots, p, tw, px, micro_slope, grain, chip_x, toksvig_r, mica, pits_val);
        flake_x = chip_x;
        chip_grad = micro_slope * 0.45;
        slope += micro_slope;
        base_rough = toksvig_r;
        use_toksvig_rough = true;
    }
    else
#endif
    {
        // Compact 1-band fallback when LUTs are unbaked
        vec4 chip = stoneBand(p, 53.0, px);
        chip_x = chip.x;
        flake_x = chip.x * 0.6;
        chip_grad = chip.yzw;
        grain = 0.22 * chip.x;
        slope += 0.18 * chip.yzw;
        mica = smoothstep(0.35, 0.80, chip.x);
        pits_val = smoothstep(0.36, 0.75, -chip.x);
    }

    float bend = 0.14 * mass.x + 0.064 * plate.x + 0.028 * chip_x + 0.012 * flake_x;

    // Dual-plane sedimentary bedding faults & sharp close-range fissures
    vec3 q_st = vec3(dot(p, vec3(0.8, -0.6, 0.0)),
                     dot(p, vec3(0.516, 0.688, -0.51)),
                     dot(p, vec3(0.306, 0.408, 0.86)));
    float fault = dot(q_st, vec3(2.7, 0.64, 0.83)) + 0.34 * mass.x + 0.12 * plate.x + 0.038 * chip_x + 0.015 * flake_x;
    float split_f = dot(q_st, vec3(-0.86, 1.84, 1.46)) + 0.26 * mass.x + 0.15 * plate.x + 0.036 * chip_x + 0.014 * flake_x;
    float df_a = abs(fract(fault) - 0.5);
    float df_b = abs(fract(split_f) - 0.5) + 0.03 * (0.5 + chip_x);
    float fissure = min(df_a, df_b);
    float fissure_vis = 1.0 - smoothstep(0.012, 0.055, px);
    float seam = fissure_vis * (1.0 - smoothstep(0.002, 0.024 + px * 2.0, fissure))
               * smoothstep(-0.49, 0.26, plate.x + 0.38 * flake_x + 0.14);
    float lip = fissure_vis * (1.0 - smoothstep(0.003, 0.072, fissure));
    float stratum = dot(q_st, vec3(0.43, -9.3, 22.0)) + 0.92 * mass.x + 0.46 * plate.x + 0.14 * chip_x;
    float stripe = sin(stratum * 6.2831853) * (0.65 + 0.35 * plate.x) * (1.0 - smoothstep(0.006, 0.028, px));
    if (fissure_vis > 0.0)
    {
        bool use_a = (df_a <= df_b);
        vec3 f_axis_q = use_a ? vec3(2.7, 0.64, 0.83) : vec3(-0.86, 1.84, 1.46);
        float f_sgn = (fract(use_a ? fault : split_f) >= 0.5) ? 1.0 : -1.0;
        vec3 f_axis = vec3(
            0.8 * f_axis_q.x + 0.516 * f_axis_q.y + 0.306 * f_axis_q.z,
            -0.6 * f_axis_q.x + 0.688 * f_axis_q.y + 0.408 * f_axis_q.z,
            -0.51 * f_axis_q.y + 0.86 * f_axis_q.z);
        slope += normalize(f_axis) * (f_sgn * (0.28 * seam + 0.14 * lip));
    }

    float cut = 0.0, bevel = 0.0, tint = 0.0;
    float visible = 1.0 - smoothstep(0.014, 0.058, px);
    if (visible > 0.0)
    {
        vec3 axis = plate.yzw;
        vec3 scale = vec3(3.5, 4.2, 5.5);
        if (profile == 1) scale = vec3(2.6, 3.2, 7.3);
        if (profile == 2) scale = vec3(2.9, 2.6, 3.9);
        if (profile == 3) scale = vec3(3.3, 2.5, 3.1);
        if (profile == 4) scale = vec3(5.4, 5.2, 2.7);
        vec3 jq = p * scale + bend * vec3(1.0, -0.6, 1.3);
        float edge = abs(plate.x + 0.5 * chip_x) * 0.25;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uint vslot = rock_lut_voronoi_slot();
        if (vslot != 0u)
            edge = stoneJointLut(vslot, jq, tw, scale, px, axis, tint);
        else
#endif
            tint = 0.25 * mass.x;
        float broken = visible * smoothstep(-0.43, 0.36, mass.x + 0.7 * chip_x + 0.29 * flake_x);
        if (profile == 3 || profile == 2)
            broken *= 0.7;
        float width = 0.02 + 3.5 * px;
        cut = broken * (1.0 - smoothstep(0.002, width, edge)) * (0.02 / width);
        bevel = broken * (1.0 - smoothstep(0.005, 0.094, edge));
        vec3 sc_axis = axis * scale;
        float sc_l2 = dot(sc_axis, sc_axis);
        if (sc_l2 > 1.0e-6)
            slope += (sc_axis * inversesqrt(sc_l2)) * (0.61 * bevel + 0.52 * cut);
    }

    // Mineral staining follows local fractures.
    float vein = plate.x + 0.27 * chip_x + 0.084 * flake_x;
    float iron = smoothstep(0.11, 0.66, vein) * smoothstep(-0.2, 0.58, mass.x);
    float silica = (1.0 - smoothstep(0.018, 0.135, abs(vein)))
                 * smoothstep(0.13, 0.74, mass.x + 0.42 * flake_x) * (1.0 - smoothstep(0.003, 0.017, px));
    slope += 0.067 * silica * plate.yzw;
    float cavity = clamp(0.52 * cut + 0.20 * bevel + 0.36 * seam + 0.08 * lip, 0.0, 0.78);
    // Preserve broad 2001 iron stains while letting high-frequency mineral grain & strata sharpen close-ups.
    vec3 color = base * clamp(1.03 + 0.29 * visible * tint + 0.12 * mass.x + 0.16 * plate.x
                              + 0.20 * chip_x + 1.35 * grain + 0.09 * stripe + 0.14 * mica, 0.36, 1.92);
    color *= 1.0 - iron * vec3(0.115, 0.244, 0.325);
    color = mix(color, vec3(0.44, 0.38, 0.306), 0.28 * silica + 0.16 * mica);
    color *= 1.0 - cavity;

    // Dust settles on exposed ledges; damp dark edge anchors the rock footprint cleanly to the ground.
    float z = groundHeight + 0.024 * mass.x + 0.014 * plate.x + 0.006 * chip_x + 0.002 * flake_x;
    float foot = 1.0 - smoothstep(0.004, 0.044, z);
    float close = 1.0 - smoothstep(0.022, 0.135, z);
    float ledge = smoothstep(0.44, 0.94, n.z) * smoothstep(-0.4, 0.5, mass.x) * (1.0 - cavity);
    float wet = 0.0;
    float cover = 0.0;
    vec3 coat = vec3(0.0);
    if (profile == 0)
    {
        wet = close;
        float sand_cling = foot * smoothstep(-0.35, 0.55, 0.28 + flake_x + grain + 0.45 * n.z);
        cover = max(0.15 * ledge, 0.38 * sand_cling);
        coat = vec3(0.24, 0.195, 0.142) * mix(vec3(1.0), vec3(0.46, 0.49, 0.52), wet);
    }
    else if (profile == 1)
    {
        cover = 0.28 * ledge + 0.26 * foot + 0.14 * cavity;
        coat = vec3(0.28, 0.175, 0.102);
        color *= 1.0 - iron * vec3(0.02, 0.09, 0.14);
    }
    else if (profile == 2)
    {
        wet = min(1.0, 0.81 * close + 0.39 * cavity);
        float moss = smoothstep(-0.06, 0.49, plate.x + 0.38 * chip_x + 0.27 * flake_x);
        cover = moss * (0.52 * close + 0.38 * ledge + 0.23 * cavity);
        coat = vec3(0.078, 0.11, 0.037);
    }
    else if (profile == 3)
    {
        float drift = smoothstep(0.54, 0.87, n.z + 0.125 * mass.x + 0.056 * chip_x);
        cover = max(0.84 * drift, 0.67 * foot);
        wet = 0.27 * close;
        coat = vec3(0.72, 0.78, 0.84);
    }
    else if (profile == 4)
    {
        color *= 1.0 - 0.38 * pits_val;
        slope += 0.13 * pits_val * chip_grad;
        cover = 0.24 * ledge + 0.32 * foot;
        coat = vec3(0.088, 0.08, 0.075);
    }
    cover = clamp(cover, 0.0, 1.0);
    color *= mix(vec3(1.0), vec3(0.50, 0.55, 0.59), wet);
    diffuse = clamp(mix(color, coat * (0.96 + 0.55 * grain), cover), 0.0, 1.0);
    if (use_toksvig_rough)
        roughness = clamp(base_rough - 0.09 * silica + 0.15 * cavity - 0.33 * wet + 0.19 * cover, 0.24, 0.96);
    else
        roughness = clamp(0.77 - 0.24 * mica - 0.09 * silica + 0.15 * cavity + 0.06 * flake_x
                          - 0.33 * wet + 0.19 * cover, 0.24, 0.96);
    f0 = vec3(0.033 + 0.026 * mica + 0.014 * wet - 0.009 * cover);
    f90 = vec3(0.64 + 0.27 * wet);

    slope -= n * dot(n, slope);
    shaded = normalize(n - slope * min(0.91, 1.1 / max(length(slope), 0.0001)) * (1.0 - 0.62 * cover));
    // Preserve the visible hemisphere on grazing silhouettes.
    shaded = normalize(shaded + max(0.0, min(0.13, dot(n, v)) - dot(shaded, v)) * v);
}

// Tiered evaluator:
//   quality >= 2 : full rockSurface()
//   quality == 1 : fast 2-band stoneBand (rates 5.3, 35.0; tools/scenery/surface.glsl:85-89)
//   quality <= 0 : passthrough
void scenery_rock_eval(int quality, vec3 p, vec3 surface, vec3 eye, vec3 base, float px,
                       float groundHeight, int profile, out vec3 diffuse, out vec3 shaded,
                       out float roughness, out vec3 f0, out vec3 f90)
{
    vec3 n = dot(surface, surface) > 1.0e-8 ? normalize(surface) : vec3(0.0, 0.0, 1.0);
    if (quality >= 2)
    {
        rockSurface(p, n, eye, base, px, groundHeight, profile, diffuse, shaded, roughness, f0, f90);
    }
    else if (quality == 1)
    {
        px = max(0.00001, px);
        vec3 v = (eye - p) / max(length(eye - p), 0.00001);
        vec4 cut = stoneBand(p, 5.3, px);
        vec4 grain = stoneBand(p, 35.0, px);
        diffuse = clamp(base * (1.0 + 0.14 * cut.x + 0.11 * grain.x), 0.0, 1.0);
        shaded = sceneryRockTilt(n, 0.108 * cut.yzw + 0.083 * grain.yzw, v);
        roughness = 0.77;
        f0 = vec3(0.035);
        f90 = vec3(0.72);
    }
    else
    {
        diffuse = clamp(base, 0.0, 1.0);
        shaded = n;
        roughness = 0.79;
        f0 = vec3(0.035);
        f90 = vec3(0.72);
    }
}

#endif
