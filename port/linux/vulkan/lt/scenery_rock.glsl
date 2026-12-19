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
// replaces the 27-iteration 3x3x3 3D Voronoi loop with 1..3 LOD-0 taps.
// Sampling LOD 0 avoids box-mip cancellation of V-shaped `edge == 0` cracks and opposing
// `+axis / -axis` fracture bevel normals while analytical width/visible handles AA cleanly.
float stoneJointLut(uint vslot, vec3 q, vec3 tw, vec3 scale, float px, out vec3 axis, out float tint)
{
    const float INV_P = 1.0 / 12.0;
    float best_edge = 1.0;
    vec3 best_axis = vec3(1.0, 0.0, 0.0);
    tint = 0.0;

    if (tw.x > 0.02)
    {
        vec4 s = textureLod(hit_textures[vslot], q.yz * INV_P, 0.0);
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
        vec4 s = textureLod(hit_textures[vslot], (q.xz + vec2(3.7, -2.3)) * INV_P, 0.0);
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
        vec4 s = textureLod(hit_textures[vslot], (q.xy + vec2(-4.1, 5.3)) * INV_P, 0.0);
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
