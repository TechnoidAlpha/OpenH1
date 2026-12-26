// SCENERY_FLORA.GLSL
//
// Procedural PBR bark & foliage surface synthesis for Halo CE flora
// (ported from tools/scenery/foliage.glsl and tools/scenery/surface.glsl:
// SC_BARK & SC_LEAF).
//
// Compute-safe AND fragment-safe: zero dFdx/dFdy, zero texture() calls,
// explicit ray-cone / pixel footprint `px` in world units. Works identically
// in material_draw.frag, pt_eval_surface.glsl, lt2_pt_wf_shade_model.comp,
// and lt2_pt_ser.rchit.

#ifndef SCENERY_FLORA_GLSL
#define SCENERY_FLORA_GLSL

#include "scenery_rock.glsl"

#ifndef PT_MAT_SCENERY_FAMILY_FLORA_BARK
#define PT_MAT_SCENERY_FAMILY_FLORA_BARK 8u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FLORA_LEAF
#define PT_MAT_SCENERY_FAMILY_FLORA_LEAF 9u
#endif

// Rotated multi-scale noise band (surface.glsl::sceneryGrain) so consecutive
// octaves never align with world axes or foliage card planes.
vec4 flora_grain(vec3 p, float rate, float px, mat3 basis)
{
    vec4 g = stoneBand(basis * p, rate, px);
    return vec4(g.x, transpose(basis) * g.yzw);
}

// Safeguarded hemisphere-preserving normal tilt.
vec3 flora_tilt_normal(vec3 face_n, vec3 base_n, vec3 slope, vec3 v)
{
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;
    vec3 t = sceneryRockTilt(n, slope, v);
    if (dot(t, fn) < 0.05)
        t = normalize(mix(fn, t, 0.5));
    return dot(t, t) > 1.0e-8 ? normalize(t) : fn;
}

// Bark PBR evaluator (PT_MAT_SCENERY_FAMILY_FLORA_BARK = 8u).
//   quality: 2 = near/primary G-buffer, 1 = mid/secondary bounce, 0 = far/passthrough
//   profile: biome 0=BEACH, 1=DESERT, 2=FOREST, 3=SNOW, 4=VOLCANIC
//   p:       world-space shading point
//   face_n:  geometric face normal (already oriented toward eye)
//   base_n:  smooth/bump shading normal (already oriented toward eye)
//   eye:     camera or ray origin in world space
//   base_diffuse: linear RGB texture albedo
//   px:      pixel or ray-cone footprint in world units
void flora_bark_eval(int quality, int profile, vec3 p, vec3 face_n, vec3 base_n,
                     vec3 eye, vec3 base_diffuse, float px,
                     out vec3 out_diffuse, out vec3 out_normal, out float out_roughness,
                     out vec3 out_f0, out vec3 out_f90)
{
    px = max(px, 1.0e-5);
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;
    vec3 v = (eye - p) / max(length(eye - p), 1.0e-5);
    vec3 base = clamp(base_diffuse, 0.0, 1.0);

    bool dry = (profile == 1 || profile == 4);
    bool snow = (profile == 3);
    bool forest = (profile == 2);

    out_diffuse = base;
    out_normal = n;
    out_roughness = dry ? 0.89 : 0.83;
    out_f0 = vec3(dry ? 0.026 : 0.032);
    out_f90 = vec3(dry ? 0.38 : 0.49);

    if (quality <= 0)
        return;

    // Elongated vertical bark ridges with a slow helical twist around the trunk.
    vec3 axis = vec3(1.0, 1.0, 0.19);
    if (quality == 1)
    {
        vec3 q = p * axis;
        vec4 split_b = stoneBand(q, 18.0, px);
        vec4 fiber_b = stoneBand(q + 0.012 * split_b.x, 72.0, px);
        float x = split_b.x + 0.23 * fiber_b.x;
        float fissure = (1.0 - smoothstep(0.015, 0.14, abs(x))) * (1.0 - smoothstep(0.008, 0.045, px));
        vec3 slope = (0.105 * sign(x) * split_b.yzw + 0.076 * fiber_b.yzw) * axis;
        vec3 color = base * clamp(0.99 + 0.115 * x - 0.28 * fissure + 0.08 * fiber_b.x, 0.35, 1.55);
        float rough = (dry ? 0.84 : 0.78) + 0.08 * fissure + 0.05 * fiber_b.x;
        if (snow)
        {
            float frost = smoothstep(0.48, 0.90, n.z + 0.10 * split_b.x);
            color = mix(color, vec3(0.70, 0.76, 0.83), 0.50 * frost);
            rough = mix(rough, 0.89, frost);
        }
        out_diffuse = clamp(color, 0.0, 1.0);
        out_normal = flora_tilt_normal(fn, n, slope, v);
        out_roughness = clamp(rough, 0.78, 0.92);
        return;
    }

    // Quality >= 2: full multi-band weathered bark ridges, fissures, curled scales,
    // Nyquist-filtered fine fiber grain, and biome lichen/frost patina (foliage.glsl).
    mat3 rot = mat3(0.36, 0.48, -0.8, -0.8, 0.60, 0.0, 0.48, 0.64, 0.60);
    mat3 rot_t = transpose(rot);
    mat3 rot2 = rot * rot;

    vec4 burl  = flora_grain(p, 3.36, px, rot);
    vec4 fault = flora_grain(p, 12.7, px, rot_t);
    vec4 curl  = flora_grain(p, 34.0, px, rot2);
    vec4 flake = flora_grain(p, 83.0, px, rot_t);

    // Slow helical twist + organic warp across the vertical bark fibers.
    vec3 twist = vec3(-p.y, p.x, 0.0) * (0.045 * sin(0.65 * p.z));
    vec3 warp = vec3(0.019, -0.017, 0.011) * burl.x
              + vec3(0.006,  0.004, -0.002) * fault.x
              + vec3(0.0017, -0.002, 0.001) * curl.x;
    vec3 q = (p + twist) * axis + warp;

    vec4 flute = flora_grain(q, 17.0, px, rot_t);
    vec4 grain = flora_grain(q + 0.004 * flute.x, 49.0, px, rot);
    vec4 fiber = flora_grain(q + 0.002 * grain.x, 101.0, px, rot2);
    vec4 whisker = flora_grain(q + 0.00093 * fiber.x, 228.0, px, rot_t);

    float d = flute.x + 0.24 * grain.x + 0.09 * fiber.x + 0.099 * curl.x;
    float f = grain.x + 0.22 * fiber.x + 0.09 * flake.x;
    float m = 1.0 - smoothstep(0.004, 0.027, px);
    float h = 1.0 - smoothstep(0.0018, 0.012, px);

    float broken = smoothstep(-0.58, 0.47, 0.92 * fault.x + 0.51 * curl.x + 0.68 * burl.x);
    float opening = (1.0 - smoothstep(0.027, 0.22, abs(d))) * (0.27 + 0.73 * broken) * m;
    float split_c = (1.0 - smoothstep(0.014, 0.177, abs(f)))
                  * smoothstep(-0.54, 0.36, flute.x + 0.26 * fault.x) * h;
    float rolled = (1.0 - smoothstep(0.02, 0.155, abs(d - 0.221))) * broken * m;
    float ribbon = (1.0 - smoothstep(0.025, 0.216, abs(f + 0.26))) * h;
    float flank = smoothstep(-0.31, 0.58, grain.x + 0.41 * curl.x - 0.45 * fault.x);

    float lift = snow ? 0.24 : 0.14;
    float gain = 1.0 + 0.09 * burl.x + 0.105 * fault.x + 0.10 * curl.x + 0.10 * flake.x
               + 0.15 * flute.x + 0.19 * grain.x + 0.22 * fiber.x + 0.16 * whisker.x
               + lift * rolled - 0.36 * split_c + 0.15 * ribbon * broken + 0.08 * flank;

    vec3 slope = axis * ((0.115 + 0.42 * sign(d) * opening - 0.15 * rolled) * flute.yzw
                       + (0.130 + 0.24 * sign(f) * split_c) * grain.yzw
                       + 0.105 * fiber.yzw
                       + 0.085 * whisker.yzw)
               + 0.065 * curl.yzw + 0.055 * flake.yzw + 0.038 * fault.yzw;

    if (dry)
    {
        gain = mix(1.0, gain, 0.72) + 0.06 * fiber.x;
        opening *= 0.70;
        slope *= 0.74;
    }

    vec3 hue = vec3(1.0) + vec3(0.10, 0.016, -0.045) * flute.x;
    vec3 color = base * hue * clamp(gain, 0.38, 1.55) * (1.0 - 0.58 * opening);

    // Subtle weathered dry-ridge / lichen highlights in forest & beach biomes.
    if (forest || profile == 0)
    {
        float lichen = smoothstep(0.28, 0.78, burl.x + 0.45 * fault.x)
                     * smoothstep(0.15, 0.72, n.z + 0.35) * (1.0 - opening);
        vec3 lichen_tint = forest ? vec3(0.16, 0.21, 0.10) : vec3(0.26, 0.25, 0.20);
        color = mix(color, lichen_tint * (0.85 + 0.35 * flake.x), 0.22 * lichen);
    }

    float rough = (dry ? 0.86 : 0.81) + 0.08 * opening + 0.045 * fiber.x - 0.04 * rolled;
    float f0_val = dry ? 0.028 : 0.032;

    // Snow biome frost / rime on upward-facing trunk shoulders & bark shelves.
    if (snow)
    {
        float frost = smoothstep(0.46, 0.88, n.z + 0.12 * burl.x + 0.07 * fault.x) * (1.0 - 0.5 * opening);
        color = mix(color, vec3(0.71, 0.77, 0.84) * (0.94 + 0.12 * flake.x), 0.58 * frost);
        rough = mix(rough, 0.90, frost);
        f0_val = mix(f0_val, 0.024, frost);
        slope *= (1.0 - 0.42 * frost);
    }

    out_diffuse = clamp(color, 0.0, 1.0);
    out_normal = flora_tilt_normal(fn, n, slope, v);
    out_roughness = clamp(rough, 0.78, 0.92);
    out_f0 = vec3(f0_val);
    out_f90 = vec3(dry ? 0.40 : 0.49);
}

// Leaf / Frond / Needle PBR evaluator (PT_MAT_SCENERY_FAMILY_FLORA_LEAF = 9u).
//   quality: 2 = near/primary G-buffer, 1 = mid/secondary bounce, 0 = far/passthrough
//   profile: biome 0=BEACH, 1=DESERT, 2=FOREST, 3=SNOW, 4=VOLCANIC
//   out_transmission: subsurface leaf translucency share (0.32 standard, 0.14 snow pine)
void flora_leaf_eval(int quality, int profile, vec3 p, vec3 face_n, vec3 base_n,
                     vec3 eye, vec3 base_diffuse, float px,
                     out vec3 out_diffuse, out vec3 out_normal, out float out_roughness,
                     out vec3 out_f0, out vec3 out_f90, out float out_transmission)
{
    px = max(px, 1.0e-5);
    vec3 fn = dot(face_n, face_n) > 1.0e-8 ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = dot(base_n, base_n) > 1.0e-8 ? normalize(base_n) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;
    vec3 v = (eye - p) / max(length(eye - p), 1.0e-5);
    vec3 base = clamp(base_diffuse, 0.0, 1.0);

    bool snow = (profile == 3);
    bool dry = (profile == 1 || profile == 4);
    bool damp = (profile == 2);

    float luma = dot(base, vec3(0.24, 0.68, 0.08));
    // Detect already-cool bright snow patches on snowpine / snowbush bitmaps
    // without frosting dark needles or green leaves (foliage.glsl:230).
    float snow_powder = snow
        ? smoothstep(0.14, 0.49, luma) * smoothstep(0.48, 0.91, base.b / max(0.001, base.g))
        : 0.0;
    // Distinguish green/yellow leaf lamina from dark brown painted stems inside cutouts.
    float blade = dry
        ? smoothstep(0.015, 0.17, luma)
        : smoothstep(-0.06, 0.20, (base.g - base.r) / max(0.018, base.g + base.r));
    float tissue = mix(0.38, 1.0, blade) * (1.0 - 0.78 * snow_powder);

    float base_trans = snow ? 0.14 : 0.32;
    out_transmission = base_trans * tissue;

    float base_rough = snow ? mix(0.74, 0.85, snow_powder)
                            : (damp ? 0.50 : (dry ? 0.59 : 0.54));
    float f0_base = snow ? mix(0.028, 0.020, snow_powder) : (damp ? 0.033 : 0.030);
    out_f0 = vec3(f0_base);
    out_f90 = vec3(mix(0.74, 0.56, snow_powder));
    out_diffuse = base;
    out_normal = n;
    out_roughness = base_rough;

    if (quality <= 0)
        return;

    if (quality == 1)
    {
        vec4 curl = stoneBand(p, 16.0, px);
        vec4 wax = stoneBand(p, 88.0, px);
        out_diffuse = clamp(base * (1.0 + 0.055 * curl.x + 0.027 * wax.x), 0.0, 1.0);
        out_normal = flora_tilt_normal(fn, n, (0.057 * curl.yzw + 0.025 * wax.yzw) * (1.0 - 0.34 * snow_powder), v);
        out_roughness = clamp(base_rough + 0.062 * curl.x, snow ? 0.66 : 0.46, snow ? 0.88 : 0.62);
        return;
    }

    // Quality >= 2: crisp frond/leaf vein & wax curl micro-normals + chlorophyll variation.
    mat3 rot = mat3(0.36, 0.48, -0.8, -0.8, 0.60, 0.0, 0.48, 0.64, 0.60);
    mat3 rot_t = transpose(rot);
    mat3 rot2 = rot * rot;

    float scale = snow ? 0.75 : 1.0;
    vec4 variation = flora_grain(p, 3.2 * scale, px, rot);
    vec4 fold = flora_grain(p + 0.017 * variation.x, 15.0 * scale, px, rot_t);
    vec4 cell = flora_grain(p, 52.0 * scale, px, rot2);
    vec4 wax = flora_grain(p, 193.0 * scale, px, rot);

    vec3 slope = 0.112 * fold.yzw + 0.072 * cell.yzw + 0.044 * wax.yzw;
    float gain = 1.0 + 0.13 * variation.x + 0.095 * fold.x + 0.075 * cell.x + 0.095 * wax.x;
    float gloss = 0.052 * fold.x - 0.048 * variation.x + 0.032 * wax.x;

    // Nyquist-filtered fine lateral vein relief along leaf blades (or needle spray scatter on snow).
    float vein_fade = (1.0 - smoothstep(0.0012, 0.0075, px)) * (1.0 - snow_powder);
    if (vein_fade > 0.0)
    {
        if (snow)
        {
            vec4 tip = flora_grain(p + 0.004 * cell.x, 93.0, px, rot_t);
            gain += 0.14 * tip.x * vein_fade;
            slope += 0.115 * tip.yzw * vein_fade;
            gloss += 0.060 * tip.x * vein_fade;
        }
        else
        {
            float phase = dot(p, vec3(23.0, 19.0, 14.0)) + 0.28 * fold.x + 0.11 * cell.x;
            float ridge = 1.0 - smoothstep(0.015, 0.14, abs(fract(phase + 0.5) - 0.5));
            float relief = ridge * vein_fade * tissue;
            gain += 0.10 * relief;
            gloss += 0.038 * relief;
            slope += 0.078 * relief * cell.yzw;
            out_transmission *= (1.0 - 0.28 * relief);
        }
    }

    vec3 hue = vec3(1.0) + vec3(0.105, 0.018, -0.085) * variation.x * tissue;
    out_diffuse = clamp(base * hue * clamp(gain, 0.62, 1.44), 0.0, 1.0);
    out_normal = flora_tilt_normal(fn, n, slope * (1.0 - 0.34 * snow_powder), v);

    float wax_sheen = clamp(0.5 + 0.5 * wax.x - 0.35 * fold.x, 0.0, 1.0) * tissue;
    float f0_out = snow ? mix(0.028, 0.020, snow_powder) : mix(0.027, 0.035, wax_sheen);
    out_f0 = vec3(f0_out);
    out_f90 = vec3(mix(0.74, 0.56, snow_powder));
    out_roughness = clamp(base_rough + gloss, snow ? 0.66 : 0.46, snow ? 0.88 : 0.62);
}

#endif
