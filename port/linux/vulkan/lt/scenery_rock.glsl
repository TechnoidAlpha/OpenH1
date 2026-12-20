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
vec3 rock_lut_sun_dir()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) == ROCK_LUT_MAGIC &&
        (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 1u) & 1u) != 0u)
    {
        vec3 s = vec3(
            uintBitsToFloat(PBR_MAT_WORD(ROCK_LUT_MAT_ID, 16u)),
            uintBitsToFloat(PBR_MAT_WORD(ROCK_LUT_MAT_ID, 17u)),
            uintBitsToFloat(PBR_MAT_WORD(ROCK_LUT_MAT_ID, 18u)));
        float l2 = dot(s, s);
        if (l2 > 1.0e-6)
            return s * inversesqrt(l2);
    }
    return normalize(vec3(0.42, 0.35, 0.837));
}

float rock_lut_water_z()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) == ROCK_LUT_MAGIC &&
        (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 1u) & 2u) != 0u)
        return uintBitsToFloat(PBR_MAT_WORD(ROCK_LUT_MAT_ID, 19u));
    return 0.0;
}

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

uvec2 rock_lut_snow_slots()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) != ROCK_LUT_MAGIC)
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 7u) >> 16u;
    uint os = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 8u) & 0xFFFFu;
    if (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES)
        return uvec2(ns, os);
    return uvec2(0u);
}

uvec2 rock_lut_strata_slots()
{
    if (PBR_MAT_WORD(ROCK_LUT_MAT_ID, 0u) != ROCK_LUT_MAGIC)
        return uvec2(0u);
    uint ns = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 8u) >> 16u;
    uint os = PBR_MAT_WORD(ROCK_LUT_MAT_ID, 9u) & 0xFFFFu;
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
        const float SN8_S = 255.0 / 127.0;
        const float SN8_B = 128.0 / 127.0;
        vec2 uv0 = (q.xy + iz * vec2(17.0, 31.0)) * INV_P;
        vec2 uv1 = uv0 + vec2(17.0 * INV_P, 31.0 * INV_P);
        // Floor footprint at mip 1 (256^2 = 8 texels/cell = 4x Nyquist for P=32 C2 noise)
        float d = max(px * rate * INV_P, 1.0 / 256.0);
        vec3 r0 = textureGrad(hit_textures[nslot], uv0, vec2(d, 0.0), vec2(0.0, d)).rgb;
        vec3 r1 = textureGrad(hit_textures[nslot], uv1, vec2(d, 0.0), vec2(0.0, d)).rgb;
        vec3 s0 = vec3(r0.x * SN8_S - SN8_B, (r0.yz * SN8_S - SN8_B) * 4.0);
        vec3 s1 = vec3(r1.x * SN8_S - SN8_B, (r1.yz * SN8_S - SN8_B) * 4.0);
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
// replaces the 27-iteration 3x3x3 3D Voronoi loop with 1..3 LOD-0 taps.
// Sampling LOD 0 avoids box-mip cancellation of V-shaped `edge == 0` cracks and opposing
// `+axis / -axis` fracture bevel normals while analytical width/visible handles AA cleanly.
float stoneJointLut(uint vslot, vec3 q, vec3 tw, vec3 scale, float px, out vec3 axis, out float tint)
{
    const float INV_P = 1.0 / 12.0;
    const float SN8_S = 255.0 / 127.0;
    const float SN8_B = 128.0 / 127.0;
    float best_edge = 1.0;
    vec3 best_axis = vec3(1.0, 0.0, 0.0);
    tint = 0.0;

    if (tw.x > 0.02)
    {
        vec4 s = textureLod(hit_textures[vslot], q.yz * INV_P, 0.0);
        vec2 ax = s.yz * SN8_S - SN8_B;
        float e = mix(1.0, s.x, smoothstep(0.02, 0.25, tw.x));
        if (e < best_edge)
        {
            best_edge = e;
            best_axis = vec3(0.0, ax.x, ax.y);
        }
        tint += tw.x * ((s.w * SN8_S - SN8_B) * 0.5);
    }
    if (tw.y > 0.02)
    {
        vec4 s = textureLod(hit_textures[vslot], (q.xz + vec2(3.7, -2.3)) * INV_P, 0.0);
        vec2 ax = s.yz * SN8_S - SN8_B;
        float e = mix(1.0, s.x, smoothstep(0.02, 0.25, tw.y));
        if (e < best_edge)
        {
            best_edge = e;
            best_axis = vec3(ax.x, 0.0, ax.y);
        }
        tint += tw.y * ((s.w * SN8_S - SN8_B) * 0.5);
    }
    if (tw.z > 0.02)
    {
        vec4 s = textureLod(hit_textures[vslot], (q.xy + vec2(-4.1, 5.3)) * INV_P, 0.0);
        vec2 ax = s.yz * SN8_S - SN8_B;
        float e = mix(1.0, s.x, smoothstep(0.02, 0.25, tw.z));
        if (e < best_edge)
        {
            best_edge = e;
            best_axis = vec3(ax.x, ax.y, 0.0);
        }
        tint += tw.z * ((s.w * SN8_S - SN8_B) * 0.5);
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
    // Slight negative footprint bias keeps chiseled mineral facets crisp on mid-range boulders
    float d = px * UV_SCALE * 0.55;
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
// Dominant-axis 4-step linear + 1-step secant POM + 3-tap live sun horizon self-shadowing
// on baked ROCK_MICRO height channel (.a). Skips completely beyond 30m.
void rockPomAndHorizon(uint micro_norm_slot, vec3 p, vec3 n, vec3 v, vec3 sun_dir,
                       vec3 tw, float dist_m, float px,
                       out vec3 out_p_rel, out float out_sun_vis)
{
    out_p_rel = p;
    out_sun_vis = 1.0;

    float vz_abs = abs(dot(n, v));
    float px_m = px * 3.048;
    float pom_fade = (1.0 - smoothstep(18.0, 30.0, dist_m))
                   * (1.0 - smoothstep(0.036, 0.095, px_m))
                   * smoothstep(0.08, 0.28, vz_abs);
    if (pom_fade <= 0.001)
        return;

    const float UV_SCALE = 4.0;
    const float ROCK_DEPTH_WU = 0.042;
    float inv_vz = 1.0 / max(vz_abs, 0.28);

    // Project view & sun onto the dominant triplanar axis so POM & horizon shadows stay 1:1 with ROCK_MICRO
    vec2 uv0, ray_uv, sun_uv_dir;
    if (tw.x >= tw.y && tw.x >= tw.z)
    {
        uv0 = p.yz * UV_SCALE;
        ray_uv = -v.yz * (UV_SCALE * inv_vz);
        sun_uv_dir = sun_dir.yz * UV_SCALE;
    }
    else if (tw.y >= tw.z)
    {
        uv0 = (p.xz + vec2(0.13, -0.07)) * UV_SCALE;
        ray_uv = -v.xz * (UV_SCALE * inv_vz);
        sun_uv_dir = sun_dir.xz * UV_SCALE;
    }
    else
    {
        uv0 = (p.xy + vec2(-0.11, 0.17)) * UV_SCALE;
        ray_uv = -v.xy * (UV_SCALE * inv_vz);
        sun_uv_dir = sun_dir.xy * UV_SCALE;
    }

    const int STEPS = 4;
    const float INV_STEPS = 0.25;
    float depth_wu = ROCK_DEPTH_WU * pom_fade;
    vec2 step_uv = ray_uv * (depth_wu * INV_STEPS);
    float prev_l = 1.0, cur_l = 1.0;
    float prev_h = textureLod(hit_textures[micro_norm_slot], uv0, 0.0).a;
    float cur_h = prev_h;
    vec2 prev_u = uv0, cur_u = uv0;
    float prev_t = 0.0, cur_t = 0.0;

    for (int s = 0; s < STEPS; s++)
    {
        if (cur_h >= cur_l)
            break;
        prev_l = cur_l; prev_h = cur_h; prev_u = cur_u; prev_t = cur_t;
        cur_l -= INV_STEPS;
        cur_t += INV_STEPS;
        cur_u += step_uv;
        cur_h = textureLod(hit_textures[micro_norm_slot], cur_u, 0.0).a;
    }

    // 1-step secant refinement
    float d0 = max(prev_l - prev_h, 0.0);
    float d1 = max(cur_h - cur_l, 0.0);
    float w0 = (d0 + d1 > 1.0e-5) ? clamp(d0 / (d0 + d1), 0.0, 1.0) : 0.0;
    vec2 mid_u = mix(prev_u, cur_u, w0);
    float mid_l = mix(prev_l, cur_l, w0);
    float mid_h = textureLod(hit_textures[micro_norm_slot], mid_u, 0.0).a;
    float w1 = w0;
    if (mid_h < mid_l)
    {
        float dd = (mid_l - mid_h) + d1;
        w1 = dd > 1.0e-5 ? mix(w0, 1.0, clamp((mid_l - mid_h) / dd, 0.0, 1.0)) : w0;
    }
    else
    {
        float dd = d0 + (mid_h - mid_l);
        w1 = dd > 1.0e-5 ? mix(0.0, w0, clamp(d0 / dd, 0.0, 1.0)) : w0;
    }
    vec2 hit_uv = mix(prev_u, cur_u, w1);
    float hit_t = mix(prev_t, cur_t, w1);

    vec3 v_tan = v - n * dot(v, n);
    out_p_rel = p - v_tan * (depth_wu * hit_t * inv_vz);

    // 3-tap analytic sun-direction horizon self-shadowing
    float lz = dot(sun_dir, n);
    if (lz > 0.03)
    {
        float sun_gate = smoothstep(0.03, 0.16, lz);
        vec2 sun_uv = sun_uv_dir * (ROCK_DEPTH_WU * 1.45 / max(lz, 0.22));
        float slen = length(sun_uv);
        float max_s = UV_SCALE * ROCK_DEPTH_WU * 4.0;
        if (slen > max_s)
            sun_uv *= (max_s / slen);
        float h1 = textureLod(hit_textures[micro_norm_slot], hit_uv + sun_uv * 0.28, 0.0).a;
        float h2 = textureLod(hit_textures[micro_norm_slot], hit_uv + sun_uv * 0.64, 0.0).a;
        float h3 = textureLod(hit_textures[micro_norm_slot], hit_uv + sun_uv * 1.08, 0.0).a;
        float o1 = max(h1 - (mid_h + 0.24), 0.0) * 3.2;
        float o2 = max(h2 - (mid_h + 0.54), 0.0) * 2.4;
        float o3 = max(h3 - (mid_h + 0.92), 0.0) * 1.7;
        float occ = clamp(max(o1, max(o2, o3)), 0.0, 1.0);
        out_sun_vis = 1.0 - occ * 0.54 * pom_fade * sun_gate;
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
    vec3 to_eye = eye - p;
    float dist_wu = length(to_eye);
    float dist_m = dist_wu * 3.048;
    vec3 v = to_eye / max(dist_wu, 0.00001);

    vec3 sun_dir = normalize(vec3(0.42, 0.35, 0.837));
    float water_z = 0.0;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    sun_dir = rock_lut_sun_dir();
    water_z = rock_lut_water_z();
#endif

    // Broad macro cleavage & ridged sculptural planes (matching tools/rock_study/mesh.py relief)
    // break up planar low-poly Xbox boulder faces into deeply chiseled 3D rock facets.
    vec4 macro = stoneBand(p, 1.85, px);
    vec4 mass = stoneBand(p, 4.3, px);
    vec4 plate = stoneBand(p, 15.0, px);

    float macro_ridge = 1.0 - abs(macro.x);
    float mass_ridge  = 1.0 - abs(mass.x);
    float plate_ridge = 1.0 - abs(plate.x);
    vec3 macro_r_grad = -sign(macro.x) * macro.yzw;
    vec3 mass_r_grad  = -sign(mass.x)  * mass.yzw;
    vec3 plate_r_grad = -sign(plate.x) * plate.yzw;

    vec3 tw = pow(max(abs(n) - 0.20, 0.0), vec3(4.0));
    tw /= max(tw.x + tw.y + tw.z, 1.0e-5);

    float h_macro = clamp(0.45 * macro_ridge + 0.35 * mass_ridge + 0.20 * plate_ridge, 0.0, 1.0);
    vec3 p_rel = p;
    float rock_sun_vis = 1.0;

    float chip_x = 0.0, flake_x = 0.0, grain = 0.0, mica = 0.0, pits_val = 0.0;
    vec3 chip_grad = vec3(0.0);
    vec3 slope = 0.20 * macro.yzw + 0.17 * macro_r_grad
               + 0.21 * mass.yzw  + 0.17 * mass_r_grad
               + 0.19 * plate.yzw + 0.12 * plate_r_grad;
    float base_rough = 0.77;
    bool use_toksvig_rough = false;

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 micro_slots = rock_lut_micro_slots();
    if (micro_slots.x != 0u)
    {
        rockPomAndHorizon(micro_slots.x, p, n, v, sun_dir, tw, dist_m, px, p_rel, rock_sun_vis);
        vec3 micro_slope;
        float toksvig_r;
        stoneMicroLut(micro_slots, p_rel, tw, px, micro_slope, grain, chip_x, toksvig_r, mica, pits_val);
        flake_x = chip_x;
        chip_grad = micro_slope * 0.55;
        slope += micro_slope * 1.24;
        base_rough = toksvig_r;
        use_toksvig_rough = true;
    }
    else
#endif
    {
        float vz_abs = abs(dot(n, v));
        float rel_fade = (1.0 - smoothstep(18.0, 30.0, dist_m)) * smoothstep(0.08, 0.28, vz_abs);
        vec3 v_tan = v - n * dot(v, n);
        p_rel = p + v_tan * ((h_macro - 0.52) * 0.045 * rel_fade / max(vz_abs, 0.28));
        // Compact 1-band fallback when LUTs are unbaked
        vec4 chip = stoneBand(p_rel, 53.0, px);
        chip_x = chip.x;
        flake_x = chip.x * 0.6;
        chip_grad = chip.yzw;
        grain = 0.22 * chip.x;
        slope += 0.22 * chip.yzw;
        mica = smoothstep(0.35, 0.80, chip.x);
        pits_val = smoothstep(0.36, 0.75, -chip.x);
    }

    float bend = 0.14 * mass.x + 0.064 * plate.x + 0.028 * chip_x + 0.012 * flake_x;

    // World-Z sedimentary bedding continuity from Toksvig CLIFF_STRATA (ties boulders seamlessly to cliffs)
    float strata_band = 0.5;
    float strata_ao = 1.0;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
    uvec2 st_slots = rock_lut_strata_slots();
    if (st_slots.x != 0u && (tw.x + tw.y) > 0.05)
    {
        float wall_w = tw.x + tw.y;
        vec2 uv_st = (tw.x >= tw.y)
            ? vec2(p_rel.y * 0.85, (p_rel.z + 0.08 * macro.x) * 1.15)
            : vec2((p_rel.x + 0.31) * 0.85, (p_rel.z + 0.08 * macro.x) * 1.15);
        float ds = px * 1.05;
        vec4 stn = textureGrad(hit_textures[st_slots.x], uv_st, vec2(ds, 0.0), vec2(0.0, ds));
        vec4 sto = textureGrad(hit_textures[st_slots.y], uv_st, vec2(ds, 0.0), vec2(0.0, ds));
        vec3 sdec = (stn.rgb * 255.0 - vec3(128.0)) / vec3(127.0);
        vec2 ssl = (sdec.xy / max(sdec.z, 0.25)) * (0.42 * wall_w);
        slope += (tw.x >= tw.y) ? vec3(0.0, ssl.x, ssl.y) : vec3(ssl.x, 0.0, ssl.y);
        strata_band = mix(0.5, sto.b, wall_w * 0.72);
        strata_ao = mix(1.0, clamp(sto.r, 0.34, 1.0), wall_w * 0.65);
    }
#endif

    // Dual-plane sedimentary bedding faults, stepped rock ledges & sharp close-range fissures
    vec3 q_st = vec3(dot(p_rel, vec3(0.8, -0.6, 0.0)),
                     dot(p_rel, vec3(0.516, 0.688, -0.51)),
                     dot(p_rel, vec3(0.306, 0.408, 0.86)));
    float fault = dot(q_st, vec3(2.7, 0.64, 0.83)) + 0.34 * mass.x + 0.12 * plate.x + 0.038 * chip_x + 0.015 * flake_x;
    float split_f = dot(q_st, vec3(-0.86, 1.84, 1.46)) + 0.26 * mass.x + 0.15 * plate.x + 0.036 * chip_x + 0.014 * flake_x;
    float df_a = abs(fract(fault) - 0.5);
    float df_b = abs(fract(split_f) - 0.5) + 0.03 * (0.5 + chip_x);
    float fissure = min(df_a, df_b);
    float fissure_vis = 1.0 - smoothstep(0.016, 0.068, px);
    float seam = fissure_vis * (1.0 - smoothstep(0.002, 0.028 + px * 2.0, fissure))
               * smoothstep(-0.49, 0.24, plate.x + 0.38 * flake_x + 0.16);
    float lip = fissure_vis * (1.0 - smoothstep(0.004, 0.095, fissure));
    float stratum = dot(q_st, vec3(0.43, -9.3, 22.0)) + 0.92 * mass.x + 0.46 * plate.x + 0.14 * chip_x;
    float stripe_vis = 1.0 - smoothstep(0.008, 0.036, px);
    float stripe = sin(stratum * 6.2831853) * (0.65 + 0.35 * plate.x) * stripe_vis;
    // Stepped sedimentary shelf normal (matching tools/rock_study/mesh.py bedding ledges)
    float bed_s = sin(dot(q_st, vec3(0.32, 0.86, 3.85)) + 0.55 * macro.x + 0.25 * mass.x);
    float bed_step_deriv = (1.0 - pow(tanh(3.2 * bed_s), 2.0)) * cos(dot(q_st, vec3(0.32, 0.86, 3.85)) + 0.55 * macro.x + 0.25 * mass.x);
    vec3 bed_axis = vec3(
        0.8 * 0.32 + 0.516 * 0.86 + 0.306 * 3.85,
        -0.6 * 0.32 + 0.688 * 0.86 + 0.408 * 3.85,
        -0.51 * 0.86 + 0.86 * 3.85);
    slope += normalize(bed_axis) * (0.20 * bed_step_deriv * (1.0 - smoothstep(0.015, 0.065, px)));
    if (fissure_vis > 0.0)
    {
        bool use_a = (df_a <= df_b);
        vec3 f_axis_q = use_a ? vec3(2.7, 0.64, 0.83) : vec3(-0.86, 1.84, 1.46);
        float f_sgn = (fract(use_a ? fault : split_f) >= 0.5) ? 1.0 : -1.0;
        vec3 f_axis = vec3(
            0.8 * f_axis_q.x + 0.516 * f_axis_q.y + 0.306 * f_axis_q.z,
            -0.6 * f_axis_q.x + 0.688 * f_axis_q.y + 0.408 * f_axis_q.z,
            -0.51 * f_axis_q.y + 0.86 * f_axis_q.z);
        slope += normalize(f_axis) * (f_sgn * (0.40 * seam + 0.22 * lip));
    }

    float cut = 0.0, bevel = 0.0, tint = 0.0;
    float visible = 1.0 - smoothstep(0.018, 0.072, px);
    if (visible > 0.0)
    {
        vec3 axis = plate.yzw;
        vec3 scale = vec3(3.5, 4.2, 5.5);
        if (profile == 1) scale = vec3(2.6, 3.2, 7.3);
        if (profile == 2) scale = vec3(2.9, 2.6, 3.9);
        if (profile == 3) scale = vec3(3.3, 2.5, 3.1);
        if (profile == 4) scale = vec3(5.4, 5.2, 2.7);
        vec3 jq = p_rel * scale + bend * vec3(1.0, -0.6, 1.3);
        float edge = abs(plate.x + 0.5 * chip_x) * 0.25;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uint vslot = rock_lut_voronoi_slot();
        if (vslot != 0u)
            edge = stoneJointLut(vslot, jq, tw, scale, px, axis, tint);
        else
#endif
            tint = 0.25 * mass.x;
        float broken = visible * smoothstep(-0.46, 0.32, mass.x + 0.7 * chip_x + 0.29 * flake_x);
        if (profile == 3 || profile == 2)
            broken *= 0.72;
        float width = 0.024 + 3.5 * px;
        cut = broken * (1.0 - smoothstep(0.002, width, edge)) * (0.024 / width);
        bevel = broken * (1.0 - smoothstep(0.005, 0.125, edge));
        vec3 sc_axis = axis * scale;
        float sc_l2 = dot(sc_axis, sc_axis);
        if (sc_l2 > 1.0e-6)
            slope += (sc_axis * inversesqrt(sc_l2)) * (0.88 * bevel + 0.72 * cut);
    }

    // Mineral staining follows local fractures.
    float vein = plate.x + 0.27 * chip_x + 0.084 * flake_x;
    float iron = smoothstep(0.11, 0.66, vein) * smoothstep(-0.2, 0.58, mass.x);
    float silica = (1.0 - smoothstep(0.018, 0.135, abs(vein)))
                 * smoothstep(0.13, 0.74, mass.x + 0.42 * flake_x) * (1.0 - smoothstep(0.003, 0.017, px));
    slope += 0.085 * silica * plate.yzw;
    float macro_cav = clamp(1.0 - smoothstep(0.15, 0.78, h_macro), 0.0, 1.0);
    float ridge_crest = smoothstep(0.68, 0.96, h_macro) * (1.0 - cut);
    float cavity = clamp(0.60 * cut + 0.26 * bevel + 0.44 * seam + 0.14 * lip + 0.18 * macro_cav, 0.0, 0.84);
    // Preserve broad 2001 iron stains while letting sculpted macro-facets, crevices, strata & live sun shadows pop in 3D.
    vec3 color = base * clamp(1.04 + 0.30 * visible * tint + 0.16 * macro.x + 0.15 * mass.x + 0.16 * plate.x
                              + 0.20 * chip_x + 1.15 * grain + 0.12 * stripe + 0.16 * mica + 0.13 * ridge_crest
                              + 0.24 * (strata_band - 0.5), 0.30, 1.98);
    color *= 1.0 - iron * vec3(0.115, 0.244, 0.325);
    color = mix(color, vec3(0.44, 0.38, 0.306), 0.28 * silica + 0.16 * mica);
    color *= (1.0 - cavity) * strata_ao * mix(0.54, 1.04, rock_sun_vis);

    // Biome caps on upward-facing ledges (n.z > 0.62) + wet darkened base near terrain contact & waterlines
    // so boulders feel physically embedded in their biome's terrain!
    float z = groundHeight + 0.024 * mass.x + 0.014 * plate.x + 0.006 * chip_x + 0.002 * flake_x;
    float foot = 1.0 - smoothstep(0.004, 0.048, z);
    float close = 1.0 - smoothstep(0.022, 0.145, z);
    float up_cap = smoothstep(0.60, 0.86, n.z + 0.09 * macro.x + 0.05 * mass.x);
    float ledge = smoothstep(0.46, 0.92, n.z) * smoothstep(-0.35, 0.50, mass.x) * (1.0 - cavity);
    float wet = 0.0;
    float cover = 0.0;
    float cover_rough = 0.88;
    float cover_f0 = 0.022;
    vec3 coat = vec3(0.0);
    if (profile == 0)
    {
        // BEACH: coastal waterline capillary wetness (above live map water_z) + ground contact moisture
        float z_above = p.z - water_z;
        float shore_wet = (1.0 - smoothstep(-0.04, 0.62, z_above + 0.05 * macro.x)) * smoothstep(-1.4, -0.05, z_above);
        wet = clamp(max(close, shore_wet), 0.0, 1.0);
        float sand_cling = foot * smoothstep(-0.35, 0.55, 0.28 + flake_x + grain + 0.45 * n.z);
        cover = max(0.22 * up_cap * (1.0 - wet), 0.42 * sand_cling);
        coat = vec3(0.25, 0.20, 0.145) * mix(vec3(1.0), vec3(0.42, 0.45, 0.48), wet);
        cover_rough = mix(0.84, 0.26, wet);
        cover_f0 = mix(0.022, 0.036, wet);
    }
    else if (profile == 1)
    {
        // DESERT: stratified warm terracotta dust cap on upward faces & grounded skirt
        color *= mix(vec3(0.84, 0.76, 0.70), vec3(1.14, 1.04, 0.90), strata_band);
        cover = max(0.42 * up_cap * (1.0 - 0.5 * cavity), 0.30 * ledge + 0.30 * foot + 0.14 * cavity);
        coat = vec3(0.30, 0.19, 0.108);
        color *= 1.0 - iron * vec3(0.02, 0.09, 0.14);
        cover_rough = 0.93;
        cover_f0 = 0.017;
    }
    else if (profile == 2)
    {
        // FOREST / SWAMP: capillary wet darkened base + velvety emerald moss cap on upward ledges
        wet = min(1.0, 0.86 * close + 0.36 * cavity);
        float moss_n = smoothstep(-0.12, 0.46, plate.x + 0.38 * chip_x + 0.27 * flake_x + 0.20 * macro.x);
        cover = moss_n * max(0.72 * up_cap, 0.56 * close + 0.40 * ledge + 0.22 * cavity);
        coat = vec3(0.064, 0.120, 0.032);
        cover_rough = 0.93;
        cover_f0 = 0.011;
    }
    else if (profile == 3)
    {
        // SNOW: thick crisp snow/frost cap on upward faces using Toksvig SNOW_MICRO + cyan SSS troughs
        float snow_tex_ao = 1.0;
        float snow_tex_r = 0.62;
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        uvec2 sm_slots = rock_lut_snow_slots();
        if (sm_slots.x != 0u && (up_cap > 0.01 || foot > 0.01))
        {
            vec2 uv_sn = p_rel.xy * 0.76;
            float dsn = px * 0.76;
            vec4 sno = textureGrad(hit_textures[sm_slots.y], uv_sn, vec2(dsn, 0.0), vec2(0.0, dsn));
            snow_tex_ao = clamp(sno.r, 0.42, 1.0);
            snow_tex_r = clamp(sno.g, 0.36, 0.86);
        }
#endif
        float drift = smoothstep(0.54, 0.84, n.z + 0.125 * mass.x + 0.056 * chip_x);
        cover = max(0.88 * max(drift, up_cap), 0.70 * foot);
        wet = 0.28 * close;
        float s_occ = snow_tex_ao * mix(0.65, 1.0, rock_sun_vis);
        coat = vec3(0.78, 0.85, 0.93) * mix(vec3(0.64, 0.80, 0.98), vec3(1.03, 1.03, 1.04), s_occ);
        cover_rough = snow_tex_r;
        cover_f0 = 0.044;
    }
    else if (profile == 4)
    {
        // VOLCANIC: fractured dark basalt + glassy obsidian micro-facets vs matte charcoal ash cap
        color *= 1.0 - 0.42 * pits_val;
        slope += 0.14 * pits_val * chip_grad;
        float obsidian = smoothstep(0.48, 0.84, mica * (0.5 + 0.6 * ridge_crest)) * (1.0 - cavity);
        base_rough = clamp(mix(base_rough * 0.70, 0.18, obsidian), 0.16, 0.76);
        cover = max(0.40 * up_cap, 0.26 * ledge + 0.36 * foot + 0.32 * cavity);
        coat = vec3(0.084, 0.078, 0.074);
        cover_rough = 0.95;
        cover_f0 = 0.016;
    }
    cover = clamp(cover, 0.0, 1.0);
    color *= mix(vec3(1.0), vec3(0.44, 0.49, 0.54), wet);
    diffuse = clamp(mix(color, coat * (0.96 + 0.42 * grain), cover), 0.0, 1.0);
    float rock_r = use_toksvig_rough
        ? clamp(base_rough - 0.10 * silica + 0.18 * cavity - 0.34 * wet, 0.16, 0.95)
        : clamp(0.77 - 0.24 * mica - 0.09 * silica + 0.18 * cavity + 0.06 * flake_x - 0.34 * wet, 0.16, 0.95);
    roughness = clamp(mix(rock_r, cover_rough, cover), 0.16, 0.96);
    // Physical specular occlusion inside deep fractures, recessed cavities & horizon self-shadows
    float spec_occ = (1.0 - 0.65 * cavity) * mix(0.55, 1.0, rock_sun_vis);
    float rock_f0 = max(0.008, (0.034 + 0.028 * mica + 0.016 * wet) * spec_occ);
    f0 = vec3(mix(rock_f0, cover_f0, cover));
    f90 = vec3(mix((0.64 + 0.27 * wet) * mix(1.0, spec_occ, 0.55), profile == 3 ? 0.80 : (profile == 2 ? 0.18 : 0.38), cover));

    slope -= n * dot(n, slope);
    shaded = normalize(n - slope * min(1.0, 1.38 / max(length(slope), 0.0001)) * (1.0 - 0.55 * cover));
    if (dot(shaded, n) < 0.34)
        shaded = normalize(mix(n, shaded, 0.65));
    // Preserve the visible hemisphere on grazing silhouettes.
    shaded = normalize(shaded + max(0.0, min(0.13, dot(n, v)) - dot(shaded, v)) * v);
}

// ---------- Opt-in TRELLIS.2 OG-Voxel 2K PBR + Per-Rock 1024px OSNM Rock Evaluator ----------
// Self-contained synthetic PBR directory at PbrMaterials[4093] (magic 0x54524B32u "TRK2"),
// completely decoupled from PbrMaterials[4095] (TERRAIN_LUT_MAT_ID) and [4094] (ARCH_LUT_MAT_ID):
//   w[0] = 0x54524B32u ("TRK2")
//   w[2] = rock_face_03.albedo | (rock_face_03.normal << 16)
//   w[3] = rock_face_03.orm    | (fallback_osnm << 16)
//   w[4] = sandstone.albedo    | (sandstone.normal << 16)
//   w[5] = sandstone.orm       | (snow.albedo << 16)
//   w[6] = snow.normal         | (snow.orm << 16)
//   w[7] = moss.albedo         | (moss.normal << 16)
//   w[8] = moss.orm
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
#define ROCK_TRELLIS_MAT_ID 4093u
#define ROCK_TRELLIS_MAGIC  0x54524B32u

bool rock_trellis_slot_valid(uint slot)
{
    return (slot >= 640u && slot < HIT_TEXTURES);
}

uvec3 rock_lut_trellis_slots()
{
    if (PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 0u) != ROCK_TRELLIS_MAGIC)
        return uvec3(0u);
    uint w2 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 2u);
    uint w3 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 3u);
    uint sa = w2 & 0xFFFFu;
    uint sn = w2 >> 16u;
    uint so = w3 & 0xFFFFu;
    if (rock_trellis_slot_valid(sa) && rock_trellis_slot_valid(sn) && rock_trellis_slot_valid(so))
        return uvec3(sa, sn, so);
    return uvec3(0u);
}

uvec4 rock_lut_trellis_sandstone_osnm_slots()
{
    if (PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 0u) != ROCK_TRELLIS_MAGIC)
        return uvec4(0u);
    uint w3 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 3u);
    uint w4 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 4u);
    uint w5 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 5u);
    uint sa = w4 & 0xFFFFu;
    uint sn = w4 >> 16u;
    uint so = w5 & 0xFFFFu;
    uint os = w3 >> 16u;
    uvec4 r = uvec4(0u);
    if (rock_trellis_slot_valid(sa) && rock_trellis_slot_valid(sn) && rock_trellis_slot_valid(so))
        r.xyz = uvec3(sa, sn, so);
    if (rock_trellis_slot_valid(os))
        r.w = os;
    return r;
}

uvec3 rock_lut_trellis_snow_slots()
{
    if (PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 0u) != ROCK_TRELLIS_MAGIC)
        return uvec3(0u);
    uint w5 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 5u);
    uint w6 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 6u);
    uint sa = w5 >> 16u;
    uint sn = w6 & 0xFFFFu;
    uint so = w6 >> 16u;
    if (rock_trellis_slot_valid(sa) && rock_trellis_slot_valid(sn) && rock_trellis_slot_valid(so))
        return uvec3(sa, sn, so);
    return uvec3(0u);
}

uvec3 rock_lut_trellis_moss_slots()
{
    if (PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 0u) != ROCK_TRELLIS_MAGIC)
        return uvec3(0u);
    uint w7 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 7u);
    uint w8 = PBR_MAT_WORD(ROCK_TRELLIS_MAT_ID, 8u);
    uint sa = w7 & 0xFFFFu;
    uint sn = w7 >> 16u;
    uint so = w8 & 0xFFFFu;
    if (rock_trellis_slot_valid(sa) && rock_trellis_slot_valid(sn) && rock_trellis_slot_valid(so))
        return uvec3(sa, sn, so);
    return uvec3(0u);
}

bool scenery_rock_trellis_available()
{
    return rock_lut_trellis_slots().x != 0u;
}

// Physically-motivated height-lerp blend: coat material (snow/moss) fills stone crevices first
// and breaks crisply along fractured granite ridges instead of a blurry linear crossfade.
float rock_height_blend(float h_rock, float h_coat, float mask, float contrast)
{
    float ma = h_rock + (1.0 - mask);
    float mb = h_coat + mask;
    float mx = max(ma, mb) - contrast;
    float ba = max(ma - mx, 0.0);
    float bb = max(mb - mx, 0.0);
    return bb / max(ba + bb, 1.0e-5);
}

void scenery_rock_trellis_eval(int quality, vec3 p_world, vec3 p_local, mat4x3 to_world,
                               bool has_local, vec3 surface, vec3 eye, vec3 base, float px,
                               bool has_derivs, vec3 dpx_w, vec3 dpy_w, float groundHeight,
                               int profile, float vertex_ao,
                               bool has_osnm_uv, uint osnm_slot, vec2 osnm_uv, vec2 osnm_dux, vec2 osnm_duy,
                               out vec3 diffuse, out vec3 shaded,
                               out float roughness, out vec3 f0, out vec3 f90)
{
    px = max(0.00001, px);
    vec3 n = dot(surface, surface) > 1.0e-8 ? normalize(surface) : vec3(0.0, 0.0, 1.0);
    vec3 v = (eye - p_world) / max(length(eye - p_world), 0.00001);
    float v_ao = clamp(vertex_ao, 0.0, 1.0);

    uvec3 tslots = rock_lut_trellis_slots();
    if (tslots.x == 0u || quality <= 0)
    {
        diffuse = clamp(base * mix(0.22, 1.0, v_ao), 0.0, 1.0);
        shaded = n;
        roughness = 0.78;
        f0 = vec3(0.034 * mix(0.30, 1.0, v_ao));
        f90 = vec3(0.68);
        return;
    }

    vec3 c0 = to_world[0];
    vec3 c1 = to_world[1];
    vec3 c2 = to_world[2];
    float s0_sq = max(dot(c0, c0), 1.0e-12);
    float s1_sq = max(dot(c1, c1), 1.0e-12);
    float s2_sq = max(dot(c2, c2), 1.0e-12);

    vec3 n_obj = n;
    vec3 p_obj = p_local;
    vec3 dpx_obj = vec3(0.0);
    vec3 dpy_obj = vec3(0.0);
    float px_obj = px;
    if (has_local)
    {
        vec3 ln_raw = vec3(dot(n, c0), dot(n, c1), dot(n, c2));
        n_obj = dot(ln_raw, ln_raw) > 1.0e-12 ? normalize(ln_raw) : vec3(0.0, 0.0, 1.0);
        float avg_scale = max(sqrt((s0_sq + s1_sq + s2_sq) * (1.0 / 3.0)), 1.0e-4);
        px_obj = px / avg_scale;
        if (has_derivs)
        {
            dpx_obj = vec3(dot(dpx_w, c0) / s0_sq, dot(dpx_w, c1) / s1_sq, dot(dpx_w, c2) / s2_sq);
            dpy_obj = vec3(dot(dpy_w, c0) / s0_sq, dot(dpy_w, c1) / s1_sq, dot(dpy_w, c2) / s2_sq);
        }
    }
    else
    {
        p_obj = p_world;
        if (has_derivs)
        {
            dpx_obj = dpx_w;
            dpy_obj = dpy_w;
        }
    }

    // Dedicated 2K CC0 stratified sandstone PBR (cliff_side) on desert profile == 1 when loaded
    uvec4 ext_slots = rock_lut_trellis_sandstone_osnm_slots();
    bool use_sandstone = (profile == 1 && ext_slots.x != 0u && ext_slots.y != 0u && ext_slots.z != 0u);
    uvec3 pbr_slots = use_sandstone ? ext_slots.xyz : tslots;
    uint pbr_a = min(pbr_slots.x, HIT_TEXTURES - 1u);
    uint pbr_n = min(pbr_slots.y, HIT_TEXTURES - 1u);
    uint pbr_o = min(pbr_slots.z, HIT_TEXTURES - 1u);
    vec3 pbr_wb_mean = use_sandstone ? vec3(0.2137, 0.0921, 0.0338) : vec3(0.233, 0.146, 0.084);

    // Sample per-rock 1024x1024 6M-poly Object-Space Macro Normal (RGB) + 32-ray Micro-AO (A)
    vec3 n_macro_obj = n_obj;
    float osnm_ao = 1.0;
    uint use_osnm_slot = rock_trellis_slot_valid(osnm_slot) ? osnm_slot : ext_slots.w;
    if (quality >= 2 && has_osnm_uv && rock_trellis_slot_valid(use_osnm_slot))
    {
        uint os_idx = min(use_osnm_slot, HIT_TEXTURES - 1u);
        vec4 os_s = has_derivs
            ? textureGrad(hit_textures[nonuniformEXT(os_idx)], osnm_uv, osnm_dux * 0.75, osnm_duy * 0.75)
            : textureLod(hit_textures[nonuniformEXT(os_idx)], osnm_uv, 0.0);
        osnm_ao = clamp(os_s.a, 0.10, 1.0);
        vec3 n_os = os_s.rgb * 2.0 - 1.0;
        if (dot(n_os, n_os) > 0.15)
        {
            n_os = normalize(n_os);
            float agree = dot(n_os, n_obj);
            if (agree > 0.15)
                n_macro_obj = normalize(mix(n_obj, n_os, smoothstep(0.15, 0.45, agree)));
        }
    }

    float UV_SCALE = use_sandstone ? 1.55 : ((profile == 1) ? 2.25 : 1.15);
    float deriv_sharp = (profile == 1) ? 0.56 : 0.72;
    float iso_d = max(px_obj * UV_SCALE * deriv_sharp, 1.0e-5);
    if (has_derivs)
    {
        dpx_obj *= deriv_sharp;
        dpy_obj *= deriv_sharp;
    }
    vec3 tw = pow(max(abs(n_obj) - 0.18, 0.0), vec3(4.0));
    tw *= step(vec3(0.04), tw / max(tw.x + tw.y + tw.z, 1.0e-5));
    float tw_sum = max(tw.x + tw.y + tw.z, 1.0e-5);
    tw /= tw_sum;

    vec3 tex_alb = vec3(0.0);
    vec3 tex_orm = vec3(0.0);
    vec3 n_blend_obj = vec3(0.0);
    float normal_strength = (quality >= 2) ? ((profile == 1) ? 1.55 : 1.15) : 0.60;

    vec3 n_sgn = vec3(n_macro_obj.x >= 0.0 ? 1.0 : -1.0,
                      n_macro_obj.y >= 0.0 ? 1.0 : -1.0,
                      n_macro_obj.z >= 0.0 ? 1.0 : -1.0);

    if (tw.x > 0.02)
    {
        vec2 uv = p_obj.yz * UV_SCALE;
        vec2 gx = has_derivs ? dpx_obj.yz * UV_SCALE : vec2(iso_d, 0.0);
        vec2 gy = has_derivs ? dpy_obj.yz * UV_SCALE : vec2(0.0, iso_d);
        if (dot(gx, gx) + dot(gy, gy) < iso_d * iso_d * 0.25) { gx = vec2(iso_d, 0.0); gy = vec2(0.0, iso_d); }
        vec3 a_s = textureGrad(hit_textures[nonuniformEXT(pbr_a)], uv, gx, gy).rgb;
        vec3 n_s = textureGrad(hit_textures[nonuniformEXT(pbr_n)], uv, gx, gy).rgb;
        vec3 o_s = textureGrad(hit_textures[nonuniformEXT(pbr_o)], uv, gx, gy).rgb;
        vec3 tn = (n_s * 255.0 - vec3(128.0)) / vec3(127.0);
        tn.xy *= normal_strength;
        vec3 nx_o = vec3(abs(tn.z) * n_macro_obj.x, tn.x * n_sgn.x + n_macro_obj.y, tn.y + n_macro_obj.z);
        tex_alb += tw.x * a_s;
        tex_orm += tw.x * o_s;
        n_blend_obj += tw.x * nx_o;
    }
    if (tw.y > 0.02)
    {
        vec2 uv = (p_obj.xz + vec2(0.17, -0.11)) * UV_SCALE;
        vec2 gx = has_derivs ? dpx_obj.xz * UV_SCALE : vec2(iso_d, 0.0);
        vec2 gy = has_derivs ? dpy_obj.xz * UV_SCALE : vec2(0.0, iso_d);
        if (dot(gx, gx) + dot(gy, gy) < iso_d * iso_d * 0.25) { gx = vec2(iso_d, 0.0); gy = vec2(0.0, iso_d); }
        vec3 a_s = textureGrad(hit_textures[nonuniformEXT(pbr_a)], uv, gx, gy).rgb;
        vec3 n_s = textureGrad(hit_textures[nonuniformEXT(pbr_n)], uv, gx, gy).rgb;
        vec3 o_s = textureGrad(hit_textures[nonuniformEXT(pbr_o)], uv, gx, gy).rgb;
        vec3 tn = (n_s * 255.0 - vec3(128.0)) / vec3(127.0);
        tn.xy *= normal_strength;
        vec3 ny_o = vec3(-tn.x * n_sgn.y + n_macro_obj.x, abs(tn.z) * n_macro_obj.y, tn.y + n_macro_obj.z);
        tex_alb += tw.y * a_s;
        tex_orm += tw.y * o_s;
        n_blend_obj += tw.y * ny_o;
    }
    if (tw.z > 0.02)
    {
        vec2 uv = (p_obj.xy + vec2(-0.13, 0.19)) * UV_SCALE;
        vec2 gx = has_derivs ? dpx_obj.xy * UV_SCALE : vec2(iso_d, 0.0);
        vec2 gy = has_derivs ? dpy_obj.xy * UV_SCALE : vec2(0.0, iso_d);
        if (dot(gx, gx) + dot(gy, gy) < iso_d * iso_d * 0.25) { gx = vec2(iso_d, 0.0); gy = vec2(0.0, iso_d); }
        vec3 a_s = textureGrad(hit_textures[nonuniformEXT(pbr_a)], uv, gx, gy).rgb;
        vec3 n_s = textureGrad(hit_textures[nonuniformEXT(pbr_n)], uv, gx, gy).rgb;
        vec3 o_s = textureGrad(hit_textures[nonuniformEXT(pbr_o)], uv, gx, gy).rgb;
        vec3 tn = (n_s * 255.0 - vec3(128.0)) / vec3(127.0);
        tn.xy *= normal_strength;
        vec3 nz_o = vec3(tn.x * n_sgn.z + n_macro_obj.x, tn.y + n_macro_obj.y, abs(tn.z) * n_macro_obj.z);
        tex_alb += tw.z * a_s;
        tex_orm += tw.z * o_s;
        n_blend_obj += tw.z * nz_o;
    }

    float tex_ao = clamp(tex_orm.r, 0.05, 1.0);
    float tex_rough = clamp(tex_orm.g, 0.05, 1.0);
    float tex_disp = clamp(tex_orm.b, 0.0, 1.0);

    // Dual-scale rotated anti-tiling macro breakup (0.38x rotated +37 deg; un-rotated -37 deg tangent normal)
    if (quality >= 2)
    {
        float mac_s = UV_SCALE * 0.38;
        bool dom_x = (tw.x >= tw.y && tw.x >= tw.z);
        bool dom_y = (!dom_x && tw.y >= tw.z);
        vec2 p2 = dom_x ? p_obj.yz : (dom_y ? p_obj.xz : p_obj.xy);
        const mat2 rot37 = mat2(0.7986, -0.6018, 0.6018, 0.7986);
        const mat2 inv37 = mat2(0.7986, 0.6018, -0.6018, 0.7986);
        vec2 m_uv = rot37 * (p2 * mac_s) + vec2(0.41, -0.29);
        float m_d = max(px_obj * mac_s, 1.0e-5);
        vec3 mac_a = textureGrad(hit_textures[nonuniformEXT(pbr_a)], m_uv, vec2(m_d, 0.0), vec2(0.0, m_d)).rgb;
        vec3 mac_n = textureGrad(hit_textures[nonuniformEXT(pbr_n)], m_uv, vec2(m_d, 0.0), vec2(0.0, m_d)).rgb;
        vec3 mac_o = textureGrad(hit_textures[nonuniformEXT(pbr_o)], m_uv, vec2(m_d, 0.0), vec2(0.0, m_d)).rgb;
        vec3 mtn = (mac_n * 255.0 - vec3(128.0)) / vec3(127.0);
        mtn.xy = inv37 * (mtn.xy * normal_strength * 1.15);
        vec3 n_mac_o = dom_x
            ? vec3(abs(mtn.z) * n_macro_obj.x, mtn.x * n_sgn.x + n_macro_obj.y, mtn.y + n_macro_obj.z)
            : (dom_y
                ? vec3(-mtn.x * n_sgn.y + n_macro_obj.x, abs(mtn.z) * n_macro_obj.y, mtn.y + n_macro_obj.z)
                : vec3(mtn.x * n_sgn.z + n_macro_obj.x, mtn.y + n_macro_obj.y, abs(mtn.z) * n_macro_obj.z));
        n_blend_obj = mix(n_blend_obj, n_mac_o, 0.48);
        tex_alb = mix(tex_alb, tex_alb * (mac_a / max(pbr_wb_mean, vec3(0.02))), 0.48);
        tex_disp = clamp(mix(tex_disp, mac_o.b, 0.42), 0.0, 1.0);
        tex_ao = clamp(tex_ao * mix(0.68, 1.10, mac_o.r), 0.05, 1.0);
    }

    vec3 wb_alb = tex_alb / pbr_wb_mean;
    float wb_luma = dot(wb_alb, vec3(0.2126, 0.7152, 0.0722));
    vec3 grain_chroma = clamp(wb_alb / max(wb_luma, 0.08), vec3(0.76), vec3(1.26));
    float detail_mod = clamp(pow(max(wb_luma, 0.05), (profile == 1) ? 1.45 : 0.95), 0.18, 1.95);
    float base_luma = dot(base, vec3(0.2126, 0.7152, 0.0722));
    vec3 coastal_base = base;
    if (profile == 0)
        coastal_base = mix(base, vec3(base_luma) * vec3(1.02, 0.98, 0.89), 0.24);
    else if (profile == 1)
    {
        float target_l = clamp(base_luma, 0.14, 0.26);
        coastal_base = base * (target_l / max(base_luma, 0.01));
    }
    vec3 color = coastal_base * detail_mod * mix(vec3(1.0), grain_chroma, (profile == 1) ? 0.58 : 0.42);

    float steep = 1.0 - smoothstep(0.18, 0.68, n.z);
    float shelf = smoothstep(0.48, 0.92, n.z) * smoothstep(0.42, 0.86, v_ao);
    color *= mix(vec3(1.0), (profile == 1) ? vec3(0.94, 0.87, 0.81) : vec3(0.84, 0.91, 1.02), steep * 0.42);
    color *= mix(vec3(1.0), vec3(1.10, 1.04, 0.92), shelf * 0.30);

    // Near-field 1-tap micro-mineral normal detail (< 5.2m)
    float view_dist = length(eye - p_world);
    float near_w = (quality >= 2) ? (1.0 - smoothstep(2.0, 5.2, view_dist)) : 0.0;
    if (near_w > 0.02)
    {
        float m_scale = UV_SCALE * 3.4;
        vec2 m_uv = (tw.x >= tw.y && tw.x >= tw.z) ? p_obj.yz * m_scale
                  : (tw.y >= tw.z) ? (p_obj.xz + vec2(0.31, -0.23)) * m_scale
                  : (p_obj.xy + vec2(-0.27, 0.37)) * m_scale;
        float m_d = max(px_obj * m_scale * 0.65, 1.0e-5);
        vec3 mn_s = textureGrad(hit_textures[nonuniformEXT(pbr_n)], m_uv, vec2(m_d, 0.0), vec2(0.0, m_d)).rgb;
        vec3 mtn = (mn_s * 255.0 - vec3(128.0)) / vec3(127.0);
        mtn.xy *= 0.42 * near_w;
        if (tw.x >= tw.y && tw.x >= tw.z)
            n_blend_obj += vec3(0.0, mtn.x * n_sgn.x, mtn.y);
        else if (tw.y >= tw.z)
            n_blend_obj += vec3(-mtn.x * n_sgn.y, 0.0, mtn.y);
        else
            n_blend_obj += vec3(mtn.x * n_sgn.z, mtn.y, 0.0);
    }

    float hi_ao = v_ao * mix(0.38, 1.04, smoothstep(0.28, 0.92, osnm_ao));
    float combined_ao = clamp(hi_ao * mix(0.28, 1.0, tex_ao), 0.04, 1.0);
    float crevice = clamp(1.0 - smoothstep(0.20, 0.80, combined_ao), 0.0, 0.96);
    color *= mix(0.08, 1.08, smoothstep(0.18, 0.80, combined_ao));

    float ridge_hi = smoothstep(0.74, 0.95, v_ao) * smoothstep(0.44, 0.84, tex_disp);
    color = mix(color, color * 1.28 + vec3(0.026, 0.022, 0.018), ((profile == 1) ? 0.45 : 0.48) * ridge_hi);

    float z = groundHeight + 0.028 * (tex_disp - 0.5);
    float foot = 1.0 - smoothstep(0.004, 0.046, z);
    float close = 1.0 - smoothstep(0.022, 0.138, z);
    float ledge = smoothstep(0.44, 0.94, n.z) * smoothstep(0.38, 0.88, v_ao);
    float wet = 0.0;
    float cover = 0.0;
    float coat_rough = 0.88;
    float coat_f0 = 0.026;
    float coat_f90 = 0.68;
    float normal_flatten = 0.52;
    vec3 coat = vec3(0.0);
    vec3 coat_n_obj = n_macro_obj;
    bool has_coat_norm = false;
    if (profile == 0)
    {
        wet = close;
        float sand_cling = foot * smoothstep(-0.30, 0.60, 0.34 + (tex_disp - 0.5) * 0.85 + 0.45 * n.z);
        cover = max(0.14 * ledge, 0.40 * sand_cling);
        coat = vec3(0.30, 0.275, 0.212) * mix(vec3(1.0), vec3(0.48, 0.51, 0.54), wet);
        coat_rough = 0.90;
        coat_f0 = 0.026;
        coat_f90 = 0.64;
        normal_flatten = 0.52;
    }
    else if (profile == 1)
    {
        float soil_h = 1.0 - smoothstep(0.01, 0.23, groundHeight);
        float soil_crevice = smoothstep(0.18, 0.82, (1.0 - v_ao * 0.60) * 0.65 + (1.0 - tex_disp) * 0.50);
        float soil_collar = clamp(max(foot * 0.90, soil_h * (0.25 + 0.75 * soil_crevice)), 0.0, 0.82);
        color *= mix(vec3(1.0), vec3(0.68, 0.55, 0.45), soil_collar * 0.65);
        float dust_shelf = smoothstep(0.72, 0.96, n.z) * smoothstep(0.50, 0.90, v_ao);
        cover = clamp(0.12 * dust_shelf + 0.62 * soil_collar, 0.0, 0.72);
        coat = mix(vec3(0.24, 0.12, 0.055), base * 0.78, 0.32);
        wet = 0.0;
        coat_rough = 0.94;
        coat_f0 = 0.018;
        coat_f90 = 0.52;
        normal_flatten = 0.24;
    }
    else if (profile == 2)
    {
        float rain_w = sin(p_world.x * 2.9 + p_world.y * 2.3 + tex_disp * 2.2) * 0.5 + 0.5;
        float rain_streak = smoothstep(0.48, 0.90, rain_w) * (1.0 - smoothstep(0.25, 0.78, n.z)) * smoothstep(0.18, 0.75, 1.0 - v_ao * 0.55);
        color *= mix(vec3(1.0), vec3(0.64, 0.67, 0.63), rain_streak * 0.55);
        float lichen_w = smoothstep(0.64, 0.88, sin(p_world.x * 1.9 - p_world.y * 2.4 + p_world.z * 1.7) * 0.5 + 0.5 + (tex_disp - 0.5) * 0.45);
        color = mix(color, color * 1.15 + vec3(0.035, 0.042, 0.028), lichen_w * 0.35 * smoothstep(0.45, 0.85, v_ao));

        float swamp_wet = clamp(0.88 * (1.0 - smoothstep(0.02, 0.28, z)) + 0.35 * crevice, 0.0, 1.0);
        float base_green = clamp((base.g - 0.5 * (base.r + base.b)) * 4.5, 0.0, 1.0);
        float moss_macro = sin(p_world.x * 1.4 + p_world.y * 1.7) * 0.5 + 0.5;
        float moss_slope = smoothstep(0.22, 0.76, n.z);
        float raw_moss = clamp((0.45 + 0.55 * moss_macro) * (0.78 * moss_slope + 0.42 * crevice * smoothstep(-0.1, 0.5, n.z)) + 0.45 * base_green * moss_slope, 0.0, 1.0);

        uvec3 mslots = rock_lut_trellis_moss_slots();
        if (quality >= 2 && mslots.x != 0u)
        {
            uint ma_idx = min(mslots.x, HIT_TEXTURES - 1u);
            uint mn_idx = min(mslots.y, HIT_TEXTURES - 1u);
            uint mo_idx = min(mslots.z, HIT_TEXTURES - 1u);
            float ms = 1.65;
            vec2 muv = (tw.z >= 0.45) ? (p_obj.xy * ms) : ((tw.x >= tw.y) ? (p_obj.yz * ms) : (p_obj.xz * ms));
            float md = max(px_obj * ms * 0.65, 1.0e-5);
            vec3 ma = textureGrad(hit_textures[nonuniformEXT(ma_idx)], muv, vec2(md, 0.0), vec2(0.0, md)).rgb;
            vec3 mn = textureGrad(hit_textures[nonuniformEXT(mn_idx)], muv, vec2(md, 0.0), vec2(0.0, md)).rgb;
            vec3 mo = textureGrad(hit_textures[nonuniformEXT(mo_idx)], muv, vec2(md, 0.0), vec2(0.0, md)).rgb;
            float base_moss = (1.0 - smoothstep(0.01, 0.24, groundHeight)) * 0.62;
            float moss_mask = clamp(max(raw_moss, base_moss), 0.0, 1.0);
            cover = rock_height_blend(tex_disp * 0.85, mo.b * 0.95, moss_mask, 0.18);
            vec3 moss_tint = vec3(ma.r * 0.38, ma.g * 0.54, ma.b * 0.19);
            coat = clamp(moss_tint * mix(0.52, 1.15, mo.r) * mix(0.42, 1.08, smoothstep(0.25, 0.85, v_ao)), vec3(0.010), vec3(0.16));
            vec3 mtn = (mn * 255.0 - vec3(128.0)) / vec3(127.0);
            mtn.xy *= 1.15;
            coat_n_obj = normalize(n_macro_obj + vec3(mtn.x, mtn.y, 0.0) * 0.65);
            has_coat_norm = true;
            coat_rough = clamp(mix(0.86, 0.96, mo.g), 0.84, 0.96);
        }
        else
        {
            cover = clamp(raw_moss * 0.85, 0.0, 0.92);
            coat = mix(vec3(0.045, 0.088, 0.026), vec3(0.095, 0.148, 0.045), smoothstep(0.35, 0.88, v_ao));
            coat_rough = 0.95;
        }
        wet = swamp_wet * (1.0 - 0.90 * cover);
        coat_f0 = 0.014;
        coat_f90 = 0.96;
        normal_flatten = 0.25;
    }
    else if (profile == 3)
    {
        float rain_w = sin(p_world.x * 2.5 - p_world.y * 2.9 + tex_disp * 2.0) * 0.5 + 0.5;
        float runoff = smoothstep(0.52, 0.90, rain_w) * (1.0 - smoothstep(0.25, 0.72, n.z));
        color *= mix(vec3(1.0), vec3(0.72, 0.76, 0.82), runoff * 0.45);

        float raw_drift = smoothstep(0.24, 0.76, n.z + (1.0 - v_ao) * 0.26);
        float raw_bank = (1.0 - smoothstep(0.01, 0.30, groundHeight)) * 0.88;
        float raw_snow = clamp(max(raw_drift, raw_bank), 0.0, 1.0);

        uvec3 nslots = rock_lut_trellis_snow_slots();
        if (quality >= 2 && nslots.x != 0u)
        {
            uint sa_idx = min(nslots.x, HIT_TEXTURES - 1u);
            uint sn_idx = min(nslots.y, HIT_TEXTURES - 1u);
            uint so_idx = min(nslots.z, HIT_TEXTURES - 1u);
            float ss = 1.45;
            vec2 suv = (tw.z >= 0.40) ? (p_obj.xy * ss) : ((tw.x >= tw.y) ? (p_obj.yz * ss) : (p_obj.xz * ss));
            float sd = max(px_obj * ss * 0.65, 1.0e-5);
            vec3 sa = textureGrad(hit_textures[nonuniformEXT(sa_idx)], suv, vec2(sd, 0.0), vec2(0.0, sd)).rgb;
            vec3 sn = textureGrad(hit_textures[nonuniformEXT(sn_idx)], suv, vec2(sd, 0.0), vec2(0.0, sd)).rgb;
            vec3 so = textureGrad(hit_textures[nonuniformEXT(so_idx)], suv, vec2(sd, 0.0), vec2(0.0, sd)).rgb;
            cover = rock_height_blend(tex_disp * 0.90, so.b * 0.95, raw_snow, 0.14);
            vec3 snow_wb = clamp(sa / vec3(0.3760, 0.3759, 0.3853), vec3(0.65), vec3(1.30));
            coat = vec3(0.50, 0.56, 0.64) * snow_wb * mix(0.76, 1.08, so.r);
            vec3 stn = (sn * 255.0 - vec3(128.0)) / vec3(127.0);
            stn.xy *= 0.85;
            coat_n_obj = normalize(n_macro_obj + vec3(stn.x, stn.y, 0.0) * 0.55);
            has_coat_norm = true;
            coat_rough = clamp(mix(0.42, 0.68, so.g), 0.38, 0.72);
        }
        else
        {
            cover = clamp(raw_snow, 0.0, 0.95);
            coat = vec3(0.48, 0.54, 0.62);
            coat_rough = mix(0.46, 0.66, tex_disp);
        }

        float ice_rim = smoothstep(0.06, 0.30, cover) * (1.0 - smoothstep(0.38, 0.68, cover));
        wet = clamp(0.32 * close * (1.0 - cover) + 0.95 * ice_rim, 0.0, 1.0);
        color *= mix(0.80, 1.0, cover);
        coat_f0 = 0.042;
        coat_f90 = 0.92;
        normal_flatten = 0.28;
    }
    else if (profile == 4)
    {
        cover = 0.24 * ledge + 0.32 * foot;
        coat = vec3(0.088, 0.08, 0.075);
    }
    cover = clamp(cover, 0.0, 1.0);
    color *= mix(vec3(1.0), vec3(0.48, 0.53, 0.58), wet);
    diffuse = clamp(mix(color, coat * (0.90 + 0.22 * tex_disp), cover), 0.0, 1.0);

    float crystal_sheen = smoothstep(0.42, 0.84, tex_disp) * smoothstep(0.55, 0.90, combined_ao);
    float base_r = mix(0.40, 0.90, smoothstep(0.58, 0.96, tex_rough));
    float rock_rough = clamp(base_r - 0.14 * crystal_sheen + 0.16 * crevice - 0.48 * wet, wet > 0.05 ? 0.14 : 0.38, 0.95);
    roughness = clamp(mix(rock_rough, coat_rough, cover), 0.14, 0.96);

    float spec_occ = mix(0.22, 1.0, combined_ao);
    float rock_f0 = max(0.008, (0.038 + 0.012 * crystal_sheen + 0.016 * wet) * spec_occ);
    float rock_f90 = (0.70 + 0.12 * crystal_sheen + 0.24 * wet) * mix(1.0, spec_occ, 0.55);
    f0 = vec3(mix(rock_f0, coat_f0 * mix(0.45, 1.0, spec_occ), cover));
    f90 = vec3(mix(rock_f90, coat_f90, cover));

    vec3 n_world_raw = n;
    if (dot(n_blend_obj, n_blend_obj) > 1.0e-8)
    {
        vec3 n_rock_wet = normalize(mix(n_blend_obj, n_macro_obj, 0.62 * wet * (1.0 - cover)));
        vec3 n_coat_use = has_coat_norm ? coat_n_obj : n_macro_obj;
        vec3 n_o = normalize(mix(n_rock_wet, n_coat_use, has_coat_norm ? cover : (normal_flatten * cover)));
        if (has_local)
            n_world_raw = c0 * (n_o.x / s0_sq) + c1 * (n_o.y / s1_sq) + c2 * (n_o.z / s2_sq);
        else
            n_world_raw = n_o;
    }
    shaded = dot(n_world_raw, n_world_raw) > 1.0e-12 ? normalize(n_world_raw) : n;
    if (dot(shaded, n) < 0.34)
        shaded = normalize(mix(n, shaded, 0.65));
    shaded = normalize(shaded + max(0.0, min(0.13, dot(n, v)) - dot(shaded, v)) * v);

    // Specular roughness AA (Kaplanyan-Hill variance filtering) for distant snow/wet/fracture normals
    // since scenery_dispatch disables the stock base-normal Toksvig pass for TRELLIS rocks.
    float ndev = max(0.0, 1.0 - dot(shaded, n));
    float dist_aa = smoothstep(0.012, 0.14, px_obj * UV_SCALE);
    float spec_var = min(0.28, dist_aa * (0.18 * ndev + 0.08 * (1.0 - smoothstep(0.40, 0.85, roughness))));
    float r2 = roughness * roughness;
    roughness = clamp(sqrt(sqrt(clamp(r2 * r2 + spec_var, 0.0, 1.0))), roughness, 0.96);
}
#endif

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
