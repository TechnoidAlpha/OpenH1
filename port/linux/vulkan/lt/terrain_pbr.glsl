// TERRAIN_PBR.GLSL
//
// SOTA real-time GPU Heightfield POM + Multi-Scale Horizon Cavity Occlusion +
// Nyquist-bandlimited world-space biome terrain PBR evaluator for walkable ground
// surfaces (XGPU_SCENERY_FAMILY_TERRAIN = 5u).
//
// Quality tiers:
//   quality >= 2 : primary G-buffer (6-step POM + binary/secant refinement + 4-dir 2-radius
//                  horizon cavity AO + analytical/CD micro-normals + seamless Turf-POM)
//   quality == 1 : secondary RT bounce (lightweight single-step height/cavity fallback)
//   quality <= 0 : passthrough
//
// Biomes (matching xgpu_vulkan_scenery.h XGPU_SCENERY_ROCK_*):
//   0 = BEACH    (b30: 6-step POM asymmetric wind dunes/ripples + clean ivory-gold sand + coastal Turf-POM)
//   1 = DESERT   (bloodgulch, a50, ratrace: 6-step POM sculpted desert floor — swells, runoff rills,
//                 Voronoi hardpan clay cracks, embedded gravel + root-thatch / mid-far Turf-POM)
//   2 = FOREST   (a30, c10, beavercreek: 4-step POM damp peat/mud/roots + lush mossy Turf-POM)
//   3 = SNOW     (b40, c40, sidewinder: 4-step POM wind-sculpted sastrugi drifts + ice crystal glints)
//   4 = VOLCANIC (d20: 4-step POM pitted basalt crust + ash hollows)

#ifndef TERRAIN_PBR_GLSL
#define TERRAIN_PBR_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN 5u
#endif

const float TERR_WU_TO_M = 3.048;
const float TERR_M_TO_WU = 1.0 / 3.048;

const mat2 TERR_SPIN = mat2(0.8, 0.6, -0.6, 0.8);
// Matches dust/land.py noise() domain rotation: q = (x*.79 + y*.613), v = (x*-.613 + y*.79)
const mat2 TERR_LAND_ROT = mat2(0.79, -0.613, 0.613, 0.79);
// Non-axis-aligned cardinal basis for 4-direction horizon cavity AO
const vec2 TERR_DIR0 = vec2(0.79, 0.613);
const vec2 TERR_DIR1 = vec2(-0.613, 0.79);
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

// Fast value-only cubic Hermite 2D noise in [-1, 1] for POM marches and macro/medium fields.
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

// Fast single-cell domed embedded gravel/pebble bump (zero neighbor loops, jitter + radius < 0.5).
// Produces smooth protruding embedded stones with a subtle recessed dust collar so close dirt
// blends seamlessly under 3D scree & gravel chips.
float terr_pebble_cell(vec2 q)
{
    ivec2 id = ivec2(floor(q));
    vec2 j = vec2(terr_hash2(id), terr_hash2(id + ivec2(71, 37))) * 0.21;
    vec2 d = fract(q) - 0.5 - j;
    float r = 0.14 + 0.11 * (0.5 + 0.5 * terr_hash2(id - ivec2(39, 19)));
    float exist = smoothstep(-0.32, 0.28, terr_hash2(id + ivec2(13, 53)));
    float u = dot(d, d) / (r * r);
    float dome = max(0.0, 1.0 - u);
    float collar = -0.18 * exp(-6.0 * (u - 1.15) * (u - 1.15));
    return exist * (dome * sqrt(dome) + collar);
}

// Voronoi desiccated hardpan clay cracks in meters (4cm-18cm polygonal cells, matching land.py:51-61).
// Returns vec2(crack_groove in [0,1], upturned_plate_lip in [0,1]).
vec2 terr_clay_crack(vec2 p_m, vec2 pl_m, float packed0, float crack_w)
{
    if (crack_w <= 0.001 || packed0 <= 0.30)
        return vec2(0.0);
    float w1 = terr_val2(pl_m * 6.2);
    float w2 = terr_val2(pl_m * 7.5 + vec2(7.1, -3.9));
    vec2 uv_c = vec2(p_m.x * 6.4 + 0.22 * w1, p_m.y * 7.8 + 0.20 * w2);
    ivec2 cell = ivec2(floor(uv_c));
    vec2 frac_c = fract(uv_c);
    float d1 = 9.0;
    float d2 = 9.0;
    for (int cy = -1; cy <= 1; cy++)
    {
        for (int cx = -1; cx <= 1; cx++)
        {
            ivec2 nb = cell + ivec2(cx, cy);
            vec2 jitter = vec2(terr_hash2(nb), terr_hash2(nb.yx + ivec2(154, 0))) * 0.38;
            vec2 diff = vec2(float(cx), float(cy)) + 0.5 - jitter - frac_c;
            float r2 = dot(diff, diff);
            if (r2 < d1)
            {
                d2 = d1;
                d1 = r2;
            }
            else if (r2 < d2)
            {
                d2 = r2;
            }
        }
    }
    float seam = sqrt(max(d2, 1.0e-8)) - sqrt(max(d1, 1.0e-8));
    float mask_cr = clamp(1.58 * packed0 - 0.58 + 0.42 * terr_val2(pl_m * 13.5), 0.0, 1.0) * crack_w;
    float groove = exp(-(seam / 0.052) * (seam / 0.052)) * mask_cr;
    float lip = exp(-((seam - 0.095) / 0.052) * ((seam - 0.095) / 0.052)) * mask_cr;
    return vec2(groove, lip);
}

// ---- Biome 1 (DESERT) sculpted heightfield in meters (from dust/land.py + dust/earth.comp) ----
// Macro + medium only (swell, dry washes, runoff rills, clods) — used for 10cm horizon cavity taps.
float terr_desert_macro_h(vec2 p_m, float loose, float packed0, out float out_vein)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    // Broad terrain swell & compacted dry washes (0.6m-2.5m)
    float swell = 0.65 * terr_val2(pl * 0.62) + 0.35 * terr_val2(pl * vec2(1.45, 0.92));
    // Eroded dendritic runoff rills & shallow gully veins (12cm-50cm)
    float v_warp = 0.22 * terr_val2(pl * 2.1 + vec2(4.3, -2.7));
    float v_sig = terr_val2((pl + vec2(v_warp, -v_warp * 0.7)) * vec2(1.74, 0.92))
                + 0.28 * terr_val2(pl * vec2(6.2, 3.9));
    float vein = exp(-v_sig * v_sig * 24.0);
    // Eroded clod relief (~15-25cm)
    float clod = terr_val2(pl * 4.8) * (0.48 + 0.74 * loose);
    out_vein = vein;
    float h = 0.56 + 0.16 * swell + 0.105 * clod * (1.0 - 0.28 * packed0)
            - 0.22 * vein * (1.0 - 0.18 * packed0) - 0.035 * packed0;
    return clamp(h, 0.0, 1.0);
}

// Full multi-scale desert heightfield: swells + runoff rills + Voronoi clay cracks + embedded gravel.
float terr_desert_height(vec2 p_m, float loose, float packed0, float px_m, float crack_w,
                         out float out_vein, out float out_crack, out float out_gravel)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    float vein;
    float h = terr_desert_macro_h(p_m, loose, packed0, vein);

    // Voronoi desiccated hardpan clay cracks (4cm-18cm polygonal plates)
    vec2 cr = terr_clay_crack(p_m, pl, packed0, crack_w);
    h += -0.25 * cr.x + 0.045 * cr.y;

    // Embedded fine gravel / granular micro-relief (8mm-3cm) + subtle loose sand wind ripples
    float grav_w = 1.0 - smoothstep(0.0045, 0.024, px_m);
    float gravel = 0.0;
    if (grav_w > 0.001)
    {
        float p_coarse = terr_pebble_cell(pl * 36.0);
        float p_fine_w = 1.0 - smoothstep(0.0020, 0.011, px_m);
        float p_fine = p_fine_w > 0.001 ? terr_pebble_cell((TERR_SPIN * p_m) * 78.0) * p_fine_w : 0.0;
        gravel = (0.65 * p_coarse + 0.45 * p_fine) * grav_w;
        float wave_w = 1.0 - smoothstep(0.006, 0.026, px_m);
        float wave = sin(66.6 * p_m.x + 36.4 * p_m.y + 2.6 * terr_val2(pl * 1.95)) * (1.0 - packed0) * wave_w;
        h += 0.095 * gravel * (0.55 + 0.65 * loose) + 0.028 * wave;
    }

    out_vein = vein;
    out_crack = cr.x;
    out_gravel = gravel;
    return clamp(h, 0.0, 1.0);
}

// ---- Biome 0 (BEACH) asymmetric wind-driven sand-ripple heightfield in meters (strata/surface.glsl) ----
float terr_beach_height(vec2 p_m, float loose, float px_m, out float out_crest)
{
    vec2 t_m = vec2(dot(p_m, vec2(0.82, -0.572)), dot(p_m, vec2(0.572, 0.82)));
    float bank = terr_val2(t_m * 1.21);
    float skew = terr_val2(t_m * vec2(1.51, 2.98));
    float wake = terr_val2(t_m * vec2(2.65, 1.57));
    float rip_env = 0.26 + 0.74 * smoothstep(-0.60, 0.42, wake + 0.50 * skew);

    // Primary wind dunes (20-35cm wavelength -> ~24.5 rad/m) with steep leeward slip-face
    float phase1 = 24.3 * t_m.y + 2.3 * sin(t_m.x * 2.62 + 1.1 * sin(t_m.y * 1.64))
                 + 0.82 * sin(t_m.x * 7.5 + t_m.y * 2.95)
                 + 2.5 * bank + 1.30 * wake + 0.48 * skew;
    float rip1_w = 1.0 - smoothstep(0.020, 0.095, px_m);
    float rip1 = (sin(phase1) + 0.27 * sin(phase1 * 2.0 - 0.65)) * rip1_w;

    // Crisp secondary wind ripples (4-8cm wavelength -> ~96 rad/m)
    float rip2_w = 1.0 - smoothstep(0.005, 0.026, px_m);
    float rip2 = 0.0;
    if (rip2_w > 0.001)
    {
        float phase2 = 96.0 * t_m.y + 1.45 * sin(t_m.x * 9.8 + 0.9 * t_m.y) + 1.9 * wake;
        rip2 = (sin(phase2) + 0.22 * sin(phase2 * 2.0 - 0.60)) * rip2_w;
    }

    float amp = (0.14 + 0.86 * loose * loose) * rip_env;
    float r_comb = 0.21 * amp * rip1 + 0.085 * amp * rip2;
    out_crest = clamp(0.5 + 0.42 * rip1 * rip_env + 0.18 * rip2, 0.0, 1.0);
    return clamp(0.52 + 0.12 * bank + 0.06 * skew + r_comb, 0.0, 1.0);
}

// ---- Anisotropic directional Turf-POM heightfield in meters (shared by Desert, Beach, Forest grass) ----
float terr_turf_height(vec2 p_m, float vigor, float px_m)
{
    vec2 pl = TERR_LAND_ROT * p_m;
    vec2 pr = TERR_SPIN * p_m;
    float clump = 0.55 * terr_val2(pl * 2.4) + 0.45 * terr_val2(pl * vec2(5.2, 9.6));
    float b1_w = 1.0 - smoothstep(0.008, 0.055, px_m);
    float b2_w = 1.0 - smoothstep(0.004, 0.028, px_m);
    float blades = 0.0;
    if (b1_w > 0.001)
    {
        // Angled overlapping grass blade clumps aligned with prevailing meadow wind
        float s1 = terr_val2(pl * vec2(12.5, 36.0));
        float s2 = terr_val2(pr * vec2(32.0, 11.0));
        blades = (0.56 * s1 + 0.44 * s2) * b1_w;
        if (b2_w > 0.001)
            blades += 0.34 * terr_val2(pl * vec2(28.0, 82.0)) * b2_w;
    }
    // Ridged tip profile so tall grass tufts stand proud above recessed dark thatch hollows
    float h = 0.48 + 0.22 * clump + 0.26 * blades * (0.65 + 0.35 * vigor);
    return clamp(h, 0.0, 1.0);
}

// ---- Biome 2 (FOREST) damp peat / mud / root-mound heightfield in meters ----
float terr_forest_height(vec2 p_m, float damp, float px_m)
{
    vec2 pr = TERR_SPIN * p_m;
    float mound = 0.60 * terr_val2(p_m * 1.4) + 0.40 * terr_val2(pr * 3.8);
    float f_w = 1.0 - smoothstep(0.008, 0.045, px_m);
    float detail = f_w > 0.001 ? (0.55 * terr_val2(p_m * 11.5) + 0.45 * terr_val2(pr * 26.0)) * f_w : 0.0;
    // Damp mud basins settle slightly lower and smoother
    return clamp(0.54 + (0.20 * mound + 0.14 * detail) * mix(1.0, 0.68, damp) - 0.10 * damp, 0.0, 1.0);
}

// ---- Biome 3 (SNOW) wind-sculpted sastrugi drift heightfield in meters ----
float terr_snow_height(vec2 p_m, float px_m)
{
    vec2 t_m = vec2(dot(p_m, vec2(0.866, -0.5)), dot(p_m, vec2(0.5, 0.866)));
    float drift = terr_val2(t_m * vec2(0.46, 0.92));
    float sast = terr_val2(t_m * vec2(1.38, 3.60));
    float p1 = 5.77 * t_m.y + 1.8 * sin(t_m.x * 1.02) + 2.1 * drift;
    float w1 = 1.0 - smoothstep(0.035, 0.16, px_m);
    float wave1 = (sin(p1) + 0.26 * sin(p1 * 2.0 - 0.5)) * w1;
    float w2 = 1.0 - smoothstep(0.010, 0.055, px_m);
    float wave2 = 0.0;
    if (w2 > 0.001)
    {
        float p2 = 22.6 * t_m.y + 1.35 * sin(t_m.x * 3.12 + 0.26 * t_m.y) + 1.45 * sast;
        wave2 = (sin(p2) + 0.22 * sin(p2 * 2.0 - 0.6)) * w2;
    }
    return clamp(0.52 + 0.18 * drift + 0.10 * sast + 0.15 * wave1 + 0.065 * wave2, 0.0, 1.0);
}

// ---- Biome 4 (VOLCANIC) pitted basalt crust & ash hollows heightfield in meters ----
float terr_volcanic_height(vec2 p_m, float px_m, out float out_pit)
{
    vec2 pr = TERR_SPIN * p_m;
    float f1 = terr_val2(p_m * 2.6);
    float f2 = terr_val2(pr * 8.2);
    float f_w = 1.0 - smoothstep(0.006, 0.036, px_m);
    float f3 = f_w > 0.001 ? terr_val2(p_m * 24.0) * f_w : 0.0;
    float pit = smoothstep(0.22, 0.78, -f2 - 0.52 * f3);
    out_pit = pit;
    return clamp(0.58 + 0.16 * f1 + 0.10 * f2 + 0.06 * f3 - 0.28 * pit, 0.0, 1.0);
}

// Evaluate seamless foreground root-thatch soil (0-18m under 3D grass carpet) blended smoothly
// into mid-to-far anisotropic 4-step Turf-POM + sunlit meadow grass (10-60m) with zero seam!
void terr_eval_grass_carpet(vec2 p_m, vec2 pl_m, vec2 rq_wu, vec2 pom_ray_m,
                            float dist_m, float px, float px_m, float slope_fade, float view_fade,
                            vec3 albedo, float grass_w, float soil_cavity, bool is_coastal,
                            out vec3 out_col, out vec2 out_slope, out float out_rough,
                            out vec3 out_f0, out vec3 out_f90)
{
    float vigor = clamp(0.49 + 0.58 * terr_val2(pl_m * vec2(2.20, 1.38))
                      + 0.34 * terr_val2(pl_m * 4.92)
                      + 0.18 * terr_val2(pl_m * 13.4), 0.0, 1.0);
    float patch_dry = 0.62 * (0.5 + 0.5 * terr_val2(rq_wu * 2.94))
                    + 0.38 * (0.5 + 0.5 * terr_val2(rq_wu * 11.9));

    // Smooth handoff between foreground 3D grass carpet (0-18m) and mid-far Turf-POM (10-60m)
    float far_turf = smoothstep(10.0, 22.0, dist_m);

    // 1. Foreground rich dark-olive mossy / earthy root-thatch soil under 3D grass blades
    vec3 fg_col = albedo;
    vec2 fg_slope = vec2(0.0);
    float fg_rough = 0.89;
    if (far_turf < 0.999)
    {
        float root_mottle = terr_val2(pl_m * 14.0) * 0.55 + terr_val2((TERR_SPIN * p_m) * 34.0) * 0.45;
        vec3 humus_scale = is_coastal ? vec3(0.44, 0.58, 0.34) : vec3(0.48, 0.62, 0.35);
        vec3 moss_earth = is_coastal ? vec3(0.034, 0.052, 0.022) : vec3(0.042, 0.056, 0.022);
        vec3 humus = mix(albedo * humus_scale, moss_earth, clamp(0.28 + 0.24 * vigor, 0.0, 0.56));
        // Root/blade micro-shadow mottling + soil cavity AO (no bright bare dirt poking through!)
        float root_ao = clamp(0.76 + 0.22 * root_mottle, 0.54, 1.02) * mix(0.74, 1.0, soil_cavity);
        // Subtle fallen dry straw/thatch flecks in drier patches
        float straw_fleck = smoothstep(0.32, 0.78, terr_val2(pl_m * vec2(22.0, 58.0))) * (1.0 - vigor) * 0.28;
        fg_col = mix(humus * root_ao, vec3(0.22, 0.145, 0.042) * root_ao, straw_fleck);

        vec3 r_f1 = terr_field2_cubic(pl_m * TERR_M_TO_WU, 24.0, px);
        vec3 r_f2 = terr_field2_vec(pl_m * TERR_M_TO_WU, vec2(68.0, 155.0), px);
        fg_slope = transpose(TERR_LAND_ROT) * (r_f1.yz * 0.095 + r_f2.yz * vec2(0.085, 0.125));
        fg_rough = clamp(0.88 - 0.04 * root_mottle, 0.82, 0.94);
    }

    // 2. Mid-to-far anisotropic directional 4-step Turf-POM + vibrant olive/emerald & straw meadow
    vec3 far_col = fg_col;
    vec2 far_slope = fg_slope;
    float far_rough = 0.74;
    float h_turf_c = 0.55;
    if (far_turf > 0.001)
    {
        const float POM_DEPTH_TURF_M = 0.045;
        float turf_pom_fade = (1.0 - smoothstep(0.015, 0.095, px_m)) * slope_fade * view_fade * far_turf;
        vec2 pt_m = p_m;
        float h_c = terr_turf_height(pt_m, vigor, px_m);
        if (turf_pom_fade > 0.001)
        {
            vec2 step_m = pom_ray_m * (POM_DEPTH_TURF_M * turf_pom_fade * 0.25);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = pt_m, cur_p = pt_m;
            for (int s = 0; s < 4; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l;
                prev_h = cur_h;
                prev_p = cur_p;
                cur_l -= 0.25;
                cur_p += step_m;
                cur_h = terr_turf_height(cur_p, vigor, px_m);
            }
            float before = prev_l - prev_h;
            float after = cur_h - cur_l;
            float denom = before + after;
            float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
            pt_m = mix(prev_p, cur_p, wt);
            h_c = terr_turf_height(pt_m, vigor, px_m);
        }
        h_turf_c = h_c;

        // Central-difference anisotropic blade-clump normals + 4-direction tuft thatch AO
        float eps_t = clamp(px_m * 0.65, 0.014, 0.085);
        float h_px = terr_turf_height(pt_m + TERR_DIR0 * eps_t, vigor, px_m);
        float h_nx = terr_turf_height(pt_m - TERR_DIR0 * eps_t, vigor, px_m);
        float h_py = terr_turf_height(pt_m + TERR_DIR1 * eps_t, vigor, px_m);
        float h_ny = terr_turf_height(pt_m - TERR_DIR1 * eps_t, vigor, px_m);
        vec2 d_dir = vec2(h_px - h_nx, h_py - h_ny) * (POM_DEPTH_TURF_M / (2.0 * eps_t));
        far_slope = (TERR_DIR0 * d_dir.x + TERR_DIR1 * d_dir.y) * 1.15;

        // 4-direction tuft horizon thatch occlusion
        float r_ao = max(0.055, eps_t * 1.4);
        float inv_r = POM_DEPTH_TURF_M / r_ao;
        float s0 = max(0.0, (h_px - h_c) * inv_r);
        float s1 = max(0.0, (h_nx - h_c) * inv_r);
        float s2 = max(0.0, (h_py - h_c) * inv_r);
        float s3 = max(0.0, (h_ny - h_c) * inv_r);
        float occ = 0.25 * (s0 * inversesqrt(1.0 + s0 * s0) + s1 * inversesqrt(1.0 + s1 * s1)
                          + s2 * inversesqrt(1.0 + s2 * s2) + s3 * inversesqrt(1.0 + s3 * s3));
        float thatch_ao = clamp((1.0 - 0.72 * occ) * mix(0.52, 1.24, smoothstep(0.18, 0.84, h_c)), 0.44, 1.24);

        // Multi-scale analytical blade grain for crisp mid/far directional meadow texture
        vec2 pt_wu = pt_m * TERR_M_TO_WU;
        vec2 plt_wu = TERR_LAND_ROT * pt_wu;
        vec3 g_clump = terr_field2_cubic(plt_wu, 12.0, px);
        vec3 g_tuft  = terr_field2_vec(plt_wu, vec2(24.0, 52.0), px);
        vec3 g_blade = terr_field2_vec(TERR_SPIN * pt_wu, vec2(150.0, 54.0), px);
        far_slope += transpose(TERR_LAND_ROT) * (g_clump.yz * 0.10 + g_tuft.yz * vec2(0.09, 0.15))
                   + transpose(TERR_SPIN) * (g_blade.yz * vec2(0.12, 0.06));

        // Linear meadow chlorophyll green + grass.py warm golden-tan dry straw tips
        // (calibrated directly to clutter_emit_grass_tuft_sota linear blade colors for zero seam!)
        float dry_scale = is_coastal ? 0.58 : 1.0;
        float dry_patch = smoothstep(0.16, 0.84, (1.0 - vigor) * 0.72 + 0.30 * (1.0 - grass_w)
                                   + 0.42 * (patch_dry - 0.5) + 0.22 * g_clump.x) * dry_scale;
        float straw_tip = smoothstep(0.46, 0.86, h_c + 0.20 * g_tuft.x + 0.16 * g_blade.x)
                        * (0.24 + 0.76 * dry_patch);

        vec3 green_lo = is_coastal ? vec3(0.60, 1.14, 0.48) : vec3(0.56, 1.14, 0.38);
        vec3 green_hi = is_coastal ? vec3(0.84, 1.24, 0.56) : vec3(0.78, 1.26, 0.44);
        vec3 green_turf = albedo * mix(green_lo, green_hi, vigor);
        // Keep meadow green rich and olive/emerald even where base texture fades toward tan soil
        vec3 meadow_floor = is_coastal ? vec3(0.058, 0.135, 0.036) : vec3(0.068, 0.132, 0.028);
        green_turf = mix(green_turf, max(green_turf, meadow_floor), 0.32 * grass_w);

        vec3 straw_tint = vec3(0.44, 0.28, 0.072) * (0.86 + 0.26 * g_tuft.x + 0.18 * g_blade.x);
        far_col = mix(green_turf, straw_tint, clamp(dry_patch * 0.28 + straw_tip * 0.46, 0.0, 0.72));
        far_col *= thatch_ao * clamp(1.0 + 0.12 * g_tuft.x + 0.09 * g_blade.x, 0.76, 1.26);
        far_rough = clamp(mix(0.86, 0.62, h_c) - 0.05 * straw_tip, 0.58, 0.90);
    }

    out_col = mix(fg_col, far_col, far_turf);
    out_slope = mix(fg_slope, far_slope, far_turf);
    out_rough = mix(fg_rough, far_rough, far_turf);
    out_f0 = vec3(mix(0.020, 0.024 + 0.006 * h_turf_c, far_turf));
    out_f90 = vec3(mix(0.32, 0.36, far_turf));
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

// quality: 2 = primary G-buffer (full 6-step POM + horizon cavity AO + micro-optics),
//          1 = secondary RT bounce (lightweight single-step height/cavity fallback),
//          0 = passthrough.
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
    float px_m = px * TERR_WU_TO_M;
    vec3 to_eye = eye - p;
    float dist_wu = length(to_eye);
    float dist_m = dist_wu * TERR_WU_TO_M;
    vec3 v = to_eye * inversesqrt(max(dot(to_eye, to_eye), 1.0e-10));
    float a_clamped = clamp(blend_a, 0.0, 1.0);
    vec2 p_m = p.xy * TERR_WU_TO_M;

    // Lightweight single-step fallback for secondary RT bounces (wavefront / SER BSP hits)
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
            // BEACH: clean bright ivory-gold sand + coastal grass coherence
            float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
            float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
            float luma = dot(col, TERR_LUM);
            vec3 sand_c = mix(col, vec3(luma), 0.18) * vec3(1.03, 1.01, 0.96);
            vec3 grass_c = col * vec3(0.68, 1.08, 0.48);
            col = mix(grass_c, sand_c, sand_w);
            r = mix(0.82, 0.80, sand_w);
            f0 = vec3(mix(0.022, 0.025, sand_w));
            f90 = vec3(mix(0.38, 0.54, sand_w));
        }
        else if (biome == 1)
        {
            // DESERT: single-step macro height cavity + warm terracotta dirt / olive grass coherence
            float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
            float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
            float vein1;
            float h1 = terr_desert_macro_h(p_m, 0.55, 0.35 * (1.0 - grass_w), vein1);
            float cav1 = clamp(0.84 + 0.28 * (h1 - 0.5) - 0.14 * vein1, 0.68, 1.12);
            vec3 dirt_c = col * cav1;
            vec3 grass_c = col * mix(vec3(0.54, 0.72, 0.38), vec3(0.66, 1.16, 0.42), smoothstep(10.0, 22.0, dist_m));
            col = mix(dirt_c, grass_c, grass_w);
            r = mix(0.86, 0.78, grass_w);
            f0 = vec3(mix(0.022, 0.025, grass_w));
            f90 = vec3(mix(0.40, 0.35, grass_w));
        }
        else if (biome == 2)
        {
            // FOREST: damp peat soil / mossy floor
            r = 0.76;
            f0 = vec3(0.030);
            f90 = vec3(0.52);
        }
        else if (biome == 3)
        {
            // SNOW: crisp wind-sculpted snow / ice
            r = 0.56;
            f0 = vec3(0.046);
            f90 = vec3(0.78);
        }
        else
        {
            // VOLCANIC: dark pitted basalt ash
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

    // ---- Full primary G-buffer path (quality >= 2) ----
    // Safe tangent-projected POM march ray in meters: -(V_xy / max(V_z, 0.30)), clamped against grazing stretch
    float ndv = dot(v, fn);
    float view_fade = smoothstep(0.10, 0.34, ndv);
    vec2 pom_ray_m = -(v.xy / max(max(v.z, ndv), 0.30));
    float pom_rlen = length(pom_ray_m);
    if (pom_rlen > 2.6)
        pom_ray_m *= (2.6 / pom_rlen);

    vec3 res_col = albedo;
    vec2 res_slope = vec2(0.0);
    float res_rough = 0.86;
    vec3 res_f0 = vec3(0.024);
    vec3 res_f90 = vec3(0.45);
    float max_slope = 0.48;

    if (biome == 0)
    {
        // =========================================================================
        // BIOME 0 — BEACH SAND (b30 Silent Cartographer)
        // 6-step POM + 4-dir 2-radius horizon cavity AO over asymmetric wind dunes
        // (20-35cm) & secondary wind ripples (4-8cm) + clean ivory-gold sand +
        // quartz sparkle + seamless coastal Turf-POM.
        // Note: live animated wet shoreline is layered cleanly by lt2_pt_water_under.comp.
        // =========================================================================
        float grass_hue = smoothstep(0.015, 0.08, albedo.g - max(albedo.r, albedo.b) * 0.96);
        float sand_w = a_clamped * (1.0 - 0.85 * grass_hue);
        float grass_w = 1.0 - sand_w;
        max_slope = 0.56;

        vec2 t_m0 = vec2(dot(p_m, vec2(0.82, -0.572)), dot(p_m, vec2(0.572, 0.82)));
        float loose = smoothstep(-0.60, 0.62,
            terr_val2(t_m0 * 1.21) + 0.61 * terr_val2(t_m0 * vec2(1.51, 2.98)) + 0.38 * terr_val2(p_m * 4.59));

        // 6-step GPU POM + secant-binary refinement on beach wind-ripple heightfield
        const float POM_DEPTH_BEACH_M = 0.026;
        float pom_fade = (1.0 - smoothstep(0.008, 0.042, px_m)) * slope_fade * view_fade * smoothstep(0.02, 0.25, sand_w);
        vec2 p_pom_m = p_m;
        float crest_c;
        float h_c = terr_beach_height(p_pom_m, loose, px_m, crest_c);
        if (pom_fade > 0.001)
        {
            const float INV_STEPS = 1.0 / 6.0;
            vec2 step_m = pom_ray_m * (POM_DEPTH_BEACH_M * pom_fade * INV_STEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 6; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l;
                prev_h = cur_h;
                prev_p = cur_p;
                cur_l -= INV_STEPS;
                cur_p += step_m;
                float dummy_c;
                cur_h = terr_beach_height(cur_p, loose, px_m, dummy_c);
            }
            // Linear secant + 1 midpoint binary refinement
            float before = prev_l - prev_h;
            float after = cur_h - cur_l;
            float denom = before + after;
            float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
            vec2 mid_p = mix(prev_p, cur_p, wt);
            float mid_l = mix(prev_l, cur_l, wt);
            float mid_c;
            float mid_h = terr_beach_height(mid_p, loose, px_m, mid_c);
            if (mid_h > mid_l)
            {
                float d2 = (prev_l - prev_h) + (mid_h - mid_l);
                float w2 = d2 > 1.0e-5 ? clamp((prev_l - prev_h) / d2, 0.0, 1.0) : 0.5;
                p_pom_m = mix(prev_p, mid_p, w2);
            }
            else
            {
                float d2 = (mid_l - mid_h) + (cur_h - cur_l);
                float w2 = d2 > 1.0e-5 ? clamp((mid_l - mid_h) / d2, 0.0, 1.0) : 0.5;
                p_pom_m = mix(mid_p, cur_p, w2);
            }
            h_c = terr_beach_height(p_pom_m, loose, px_m, crest_c);
        }

        // Central-difference heightfield normals across primary wind dunes + secondary ripples
        float eps_m = clamp(px_m * 0.65, 0.004, 0.055);
        float dc0, dc1, dc2, dc3;
        float h_px = terr_beach_height(p_pom_m + TERR_DIR0 * eps_m, loose, px_m, dc0);
        float h_nx = terr_beach_height(p_pom_m - TERR_DIR0 * eps_m, loose, px_m, dc1);
        float h_py = terr_beach_height(p_pom_m + TERR_DIR1 * eps_m, loose, px_m, dc2);
        float h_ny = terr_beach_height(p_pom_m - TERR_DIR1 * eps_m, loose, px_m, dc3);
        vec2 dh_dir = vec2(h_px - h_nx, h_py - h_ny) * (POM_DEPTH_BEACH_M / (2.0 * eps_m));
        vec2 sand_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.35;

        // 4-direction 2-radius horizon micro-occlusion (2cm secondary ripples + 10cm primary wind dunes)
        float ao_fade = (1.0 - smoothstep(0.035, 0.18, px_m)) * slope_fade;
        float h_cavity = 1.0;
        if (ao_fade > 0.001)
        {
            float r_fine = max(0.020, px_m * 0.85);
            float r_med = 0.10;
            float inv_rf = POM_DEPTH_BEACH_M / r_fine;
            float inv_rm = POM_DEPTH_BEACH_M / r_med;
            float hf0 = terr_beach_height(p_pom_m + TERR_DIR0 * r_fine, loose, px_m, dc0);
            float hf1 = terr_beach_height(p_pom_m - TERR_DIR0 * r_fine, loose, px_m, dc1);
            float hf2 = terr_beach_height(p_pom_m + TERR_DIR1 * r_fine, loose, px_m, dc2);
            float hf3 = terr_beach_height(p_pom_m - TERR_DIR1 * r_fine, loose, px_m, dc3);
            float hm0 = terr_beach_height(p_pom_m + TERR_DIR0 * r_med, loose, px_m, dc0);
            float hm1 = terr_beach_height(p_pom_m - TERR_DIR0 * r_med, loose, px_m, dc1);
            float hm2 = terr_beach_height(p_pom_m + TERR_DIR1 * r_med, loose, px_m, dc2);
            float hm3 = terr_beach_height(p_pom_m - TERR_DIR1 * r_med, loose, px_m, dc3);
            float s0 = max(max(0.0, (hf0 - h_c) * inv_rf), max(0.0, (hm0 - h_c) * inv_rm * 1.45));
            float s1 = max(max(0.0, (hf1 - h_c) * inv_rf), max(0.0, (hm1 - h_c) * inv_rm * 1.45));
            float s2 = max(max(0.0, (hf2 - h_c) * inv_rf), max(0.0, (hm2 - h_c) * inv_rm * 1.45));
            float s3 = max(max(0.0, (hf3 - h_c) * inv_rf), max(0.0, (hm3 - h_c) * inv_rm * 1.45));
            float occ = 0.25 * (s0 * inversesqrt(1.0 + s0 * s0) + s1 * inversesqrt(1.0 + s1 * s1)
                              + s2 * inversesqrt(1.0 + s2 * s2) + s3 * inversesqrt(1.0 + s3 * s3));
            // Clean leeward ripple shadows — never muddy!
            h_cavity = mix(1.0, clamp(1.0 - 0.52 * occ, 0.58, 1.0), ao_fade);
        }

        // Fine quartz sand grain micro-normals + subtle Nyquist-clamped sparkle
        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 qr = TERR_SPIN * p_pom_wu;
        vec3 f_bank  = terr_field2(qr, 36.0, px);
        vec3 f_grain = terr_field2(p_pom_wu, 115.0, px);
        vec3 f_grit  = terr_field2(qr, 296.0, px);
        vec3 f_dust  = terr_field2(p_pom_wu, 759.0, px);
        vec2 micro_slope = (transpose(TERR_SPIN) * f_bank.yz) * 0.015
                         + f_grain.yz * 0.025
                         + (transpose(TERR_SPIN) * f_grit.yz) * 0.034
                         + f_dust.yz * 0.036;
        sand_slope += micro_slope * mix(0.58, 1.0, loose);

        // Subtle quartz/mica sand-grain sparkle (strictly bandlimited -> zero fireflies)
        float glint_aa = 1.0 - smoothstep(0.0010, 0.0042, px);
        vec3 f_cryst = glint_aa > 0.0
            ? terr_field2(TERR_SPIN * (p_pom_wu + 0.00023 * vec2(f_bank.x, f_grain.x)), 1340.0, px)
            : vec3(0.0);
        float mica = smoothstep(0.45, 0.92, 0.56 * f_dust.x + 0.44 * f_grit.x + 0.64 * f_cryst.x) * glint_aa;

        // Clean, bright, warm sunlit ivory-gold beach sand (ZERO dark blobs!)
        float luma = dot(albedo, TERR_LUM);
        vec3 sand_col = mix(albedo, vec3(luma), 0.18) * vec3(1.03, 1.01, 0.96);
        float grain_mod = clamp(1.0 + 0.038 * f_bank.x + 0.065 * f_grain.x
                                + 0.095 * f_grit.x + 0.110 * f_dust.x, 0.80, 1.24);
        // Subtle sunlit ripple crest lift + clean horizon cavity shadowing in troughs
        float crest_lift = mix(0.95, 1.08, crest_c);
        sand_col *= grain_mod * crest_lift * h_cavity;
        sand_col *= mix(vec3(1.0), vec3(1.035, 1.015, 0.975), loose);
        sand_col += vec3(0.045, 0.042, 0.036) * mica;

        float sand_rough = clamp(0.80 + 0.055 * loose + 0.032 * f_grit.x - 0.38 * mica, 0.32, 0.92);
        vec3 sand_f0 = vec3(0.024 + 0.038 * mica);
        vec3 sand_f90 = vec3(0.55 + 0.22 * mica);

        // Inland grassy banks: seamless foreground root-thatch + mid/far coastal Turf-POM
        vec3 grass_col = sand_col;
        vec2 grass_slope = sand_slope;
        float grass_rough = sand_rough;
        vec3 grass_f0 = sand_f0;
        vec3 grass_f90 = sand_f90;
        if (grass_w > 0.001)
        {
            terr_eval_grass_carpet(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, grass_w, h_cavity, true,
                grass_col, grass_slope, grass_rough, grass_f0, grass_f90);
        }

        res_col = mix(grass_col, sand_col, sand_w);
        res_slope = mix(grass_slope, sand_slope, sand_w);
        res_rough = mix(grass_rough, sand_rough, sand_w);
        res_f0 = mix(grass_f0, sand_f0, sand_w);
        res_f90 = mix(grass_f90, sand_f90, sand_w);
    }
    else if (biome == 1)
    {
        // =========================================================================
        // BIOME 1 — DESERT DIRT + GRASS HILLS (Blood Gulch, a50, ratrace)
        // 6-step GPU POM + secant/binary refinement + 4-direction 2-radius (2cm + 10cm)
        // horizon cavity AO over Astra's land.py + earth.comp sculpted heightfield:
        // swells, runoff rills, Voronoi hardpan clay cracks & embedded gravel, plus
        // seamless foreground root-thatch -> mid-far anisotropic Turf-POM on grass!
        // =========================================================================
        float grass_dom = smoothstep(0.012, 0.09, albedo.g - max(albedo.r, albedo.b) * 0.90);
        float grass_w = clamp(max(1.0 - a_clamped, grass_dom), 0.0, 1.0);
        float dirt_w = 1.0 - grass_w;
        max_slope = 0.68;

        // Precompute low-frequency soil state once at p_m (varies over 0.6m-2.5m; invariant across 3.6cm POM)
        vec2 pl_m = TERR_LAND_ROT * p_m;
        float loose = clamp(0.55 + 0.78 * terr_val2(pl_m * 1.12)
                          + 0.42 * terr_val2(pl_m * 3.28)
                          + 0.24 * terr_val2(pl_m * 7.55), 0.04, 1.0);
        float packed0 = clamp(0.48 + 0.66 * terr_val2(pl_m * vec2(1.57, 1.10))
                            + 0.30 * terr_val2(pl_m * 4.59)
                            - 0.46 * (loose - 0.5), 0.0, 1.0) * dirt_w;
        float mineral = terr_val2(pl_m * vec2(2.03, 0.75))
                      + 0.44 * terr_val2(pl_m * vec2(8.86, 4.78));

        // Gate Voronoi cracks smoothly by pixel footprint so distant dirt pays zero Voronoi cost
        float crack_w = (1.0 - smoothstep(0.008, 0.026, px_m)) * smoothstep(0.05, 0.30, dirt_w);

        // 6-step GPU POM + secant-binary refinement on desert sculpted heightfield
        const float POM_DEPTH_DESERT_M = 0.036;
        float pom_fade = (1.0 - smoothstep(0.006, 0.034, px_m)) * slope_fade * view_fade * (1.0 - 0.68 * grass_w);
        vec2 p_pom_m = p_m;
        float vein_c, crack_c, gravel_c;
        float h_c = terr_desert_height(p_pom_m, loose, packed0, px_m, crack_w, vein_c, crack_c, gravel_c);
        if (pom_fade > 0.001)
        {
            const float INV_STEPS = 1.0 / 6.0;
            vec2 step_m = pom_ray_m * (POM_DEPTH_DESERT_M * pom_fade * INV_STEPS);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 6; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l;
                prev_h = cur_h;
                prev_p = cur_p;
                cur_l -= INV_STEPS;
                cur_p += step_m;
                float dv, dc, dg;
                cur_h = terr_desert_height(cur_p, loose, packed0, px_m, crack_w, dv, dc, dg);
            }
            // Linear secant + 1 midpoint binary refinement for artifact-free crack & rill silhouettes
            float before = prev_l - prev_h;
            float after = cur_h - cur_l;
            float denom = before + after;
            float wt = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
            vec2 mid_p = mix(prev_p, cur_p, wt);
            float mid_l = mix(prev_l, cur_l, wt);
            float mv, mc, mg;
            float mid_h = terr_desert_height(mid_p, loose, packed0, px_m, crack_w, mv, mc, mg);
            if (mid_h > mid_l)
            {
                float d2 = (prev_l - prev_h) + (mid_h - mid_l);
                float w2 = d2 > 1.0e-5 ? clamp((prev_l - prev_h) / d2, 0.0, 1.0) : 0.5;
                p_pom_m = mix(prev_p, mid_p, w2);
            }
            else
            {
                float d2 = (mid_l - mid_h) + (cur_h - cur_l);
                float w2 = d2 > 1.0e-5 ? clamp((mid_l - mid_h) / d2, 0.0, 1.0) : 0.5;
                p_pom_m = mix(mid_p, cur_p, w2);
            }
            h_c = terr_desert_height(p_pom_m, loose, packed0, px_m, crack_w, vein_c, crack_c, gravel_c);
        }

        // Central-difference normals across macro + medium + fine sculpted heightfield
        // (eps_m tracks px_m for Nyquist low-pass stability -> zero distant shimmer)
        float eps_m = clamp(px_m * 0.65, 0.0038, 0.055);
        float dv0, dc0, dg0;
        float h_px = terr_desert_height(p_pom_m + TERR_DIR0 * eps_m, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
        float h_nx = terr_desert_height(p_pom_m - TERR_DIR0 * eps_m, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
        float h_py = terr_desert_height(p_pom_m + TERR_DIR1 * eps_m, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
        float h_ny = terr_desert_height(p_pom_m - TERR_DIR1 * eps_m, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
        vec2 dh_dir = vec2(h_px - h_nx, h_py - h_ny) * (POM_DEPTH_DESERT_M / (2.0 * eps_m));
        vec2 bed_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.45;

        // 4-direction 2-radius horizon cavity AO (r_fine = 2cm cracks/gravel + r_med = 10cm runoff rills)
        float ao_fade = (1.0 - smoothstep(0.045, 0.22, px_m)) * slope_fade;
        float h_cavity = 1.0;
        if (ao_fade > 0.001)
        {
            float r_fine = max(0.020, px_m * 0.85);
            float r_med = 0.10;
            float inv_rf = POM_DEPTH_DESERT_M / r_fine;
            float inv_rm = POM_DEPTH_DESERT_M / r_med;

            float hf0 = terr_desert_height(p_pom_m + TERR_DIR0 * r_fine, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
            float hf1 = terr_desert_height(p_pom_m - TERR_DIR0 * r_fine, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
            float hf2 = terr_desert_height(p_pom_m + TERR_DIR1 * r_fine, loose, packed0, px_m, crack_w, dv0, dc0, dg0);
            float hf3 = terr_desert_height(p_pom_m - TERR_DIR1 * r_fine, loose, packed0, px_m, crack_w, dv0, dc0, dg0);

            float mv_c;
            float hm_c = terr_desert_macro_h(p_pom_m, loose, packed0, mv_c);
            float hm0 = terr_desert_macro_h(p_pom_m + TERR_DIR0 * r_med, loose, packed0, dv0);
            float hm1 = terr_desert_macro_h(p_pom_m - TERR_DIR0 * r_med, loose, packed0, dv0);
            float hm2 = terr_desert_macro_h(p_pom_m + TERR_DIR1 * r_med, loose, packed0, dv0);
            float hm3 = terr_desert_macro_h(p_pom_m - TERR_DIR1 * r_med, loose, packed0, dv0);

            float s0 = max(max(0.0, (hf0 - h_c) * inv_rf), max(0.0, (hm0 - hm_c) * inv_rm * 1.45));
            float s1 = max(max(0.0, (hf1 - h_c) * inv_rf), max(0.0, (hm1 - hm_c) * inv_rm * 1.45));
            float s2 = max(max(0.0, (hf2 - h_c) * inv_rf), max(0.0, (hm2 - hm_c) * inv_rm * 1.45));
            float s3 = max(max(0.0, (hf3 - h_c) * inv_rf), max(0.0, (hm3 - hm_c) * inv_rm * 1.45));

            float occ = 0.25 * (s0 * inversesqrt(1.0 + s0 * s0) + s1 * inversesqrt(1.0 + s1 * s1)
                              + s2 * inversesqrt(1.0 + s2 * s2) + s3 * inversesqrt(1.0 + s3 * s3));
            float cav_raw = (1.0 - 0.66 * occ) * (1.0 - 0.26 * crack_c - 0.14 * vein_c);
            h_cavity = mix(1.0, clamp(cav_raw, 0.36, 1.0), ao_fade);
        }

        // Convert POM-displaced point to Halo wu for Astra's fine analytical silt & mineral grit bands
        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 pl_pom_m = TERR_LAND_ROT * p_pom_m;
        vec2 q = p_pom_wu + vec2(0.44, -0.68) * p.z;
        vec2 rq = TERR_SPIN * q;
        vec2 rtq = transpose(TERR_SPIN) * q;

        float packed = clamp(0.74 * packed0 + 0.19 * terr_val2(pl_pom_m * 9.18)
                           + 0.12 * terr_val2(pl_pom_m * 22.6), 0.0, 0.85) * dirt_w;
        float sand = 1.0 - packed;

        // 6 silt bands from dust/earth.comp:85-87 (strictly Nyquist-clamped by px)
        vec3 fa = terr_field2_cubic(q, 38.0, px);
        vec3 fb = terr_field2_cubic(rq, 117.0, px);
        vec3 fc = terr_field2_cubic(q, 310.0, px);
        vec3 fd = terr_field2_cubic(rq, 767.0, px);
        vec3 fe = (px * 1660.0 < 1.15) ? terr_field2_cubic(q, 1660.0, px) : vec3(0.0);
        vec3 ff = (px * 2890.0 < 1.15) ? terr_field2_cubic(rtq, 2890.0, px) : vec3(0.0);

        float mixDust = smoothstep(-0.36, 0.50, terr_val2(q * 4.9) + 0.34 * fa.x);
        float amp = mix(0.66, 0.82 + 0.22 * mixDust, sand);

        vec2 dirt_slope = bed_slope
                        + (0.072 * fa.yz
                         + 0.095 * (transpose(TERR_SPIN) * fb.yz)
                         + 0.115 * fc.yz
                         + 0.125 * (transpose(TERR_SPIN) * fd.yz)
                         + 0.130 * fe.yz
                         + 0.110 * (TERR_SPIN * ff.yz)) * amp;

        vec4 grit = terr_grains2(rq, 194.0, px);
        vec4 dust = terr_grains2(q, 509.0, px);
        float granules = 0.50 + 0.38 * sand + 0.14 * loose;
        dirt_slope -= granules * ((transpose(TERR_SPIN) * grit.xy) * 0.52 + dust.xy * 0.44);

        // Linear-space Blood Gulch warm dusty terracotta/sandstone color fidelity (earth6dirt-0-0.webp)
        float fine = 0.080 * fa.x + 0.120 * fb.x + 0.175 * fc.x
                   + 0.195 * fd.x + 0.215 * fe.x + 0.255 * ff.x;
        float tone = clamp(1.0 + amp * fine * 0.85 + granules * (grit.z + dust.z) * 0.78, 0.42, 1.56);
        float clump = smoothstep(0.09, 0.72, 0.55 * fb.x + 0.20 * fd.x + 0.61 * fc.x);
        float silt = smoothstep(-0.69, 0.80, mineral + 0.24 * fa.x);
        float coarse_raw = fc.x + 0.34 * fb.x + 0.23 * fd.x;
        float coarse = smoothstep(0.14, 0.82, abs(coarse_raw)) * (1.0 - 0.36 * packed);

        // Smooth modulation between sunlit loose dust crests (base * 1.14), compacted clay plates (base * 0.94),
        // and dark-rimmed desiccated cracks (0.62) & runoff rills (0.78)
        float crest_w = smoothstep(0.46, 0.84, h_c) * sand;
        vec3 dirt_col = albedo * tone;
        dirt_col *= 1.0 + 0.18 * (clump - 0.33);
        dirt_col *= 1.0 + coarse * sign(coarse_raw) * 0.28;
        // Loose sunlit sand crests vs compacted clay plates
        dirt_col *= mix(0.94, 1.0, sand);
        dirt_col *= mix(vec3(1.0), vec3(1.14, 1.12, 1.07), crest_w * 0.72);
        // Subtle warm terracotta/silt mineral drift (preserves Blood Gulch hue, never yellow/muddy)
        dirt_col *= mix(vec3(0.98, 0.95, 0.91), vec3(0.92, 1.01, 1.05), silt * 0.55);
        // Dark-rimmed cracks & runoff rills + physical 2-radius horizon cavity AO
        dirt_col *= mix(1.0, 0.62, crack_c) * mix(1.0, 0.78, vein_c) * h_cavity;
        // Subtle scattered pale quartz/sandstone grit flecks & embedded gravel highlights
        float quartz_fleck = clamp(grit.w * granules + max(0.0, gravel_c) * 0.65, 0.0, 1.0);
        dirt_col += vec3(0.052, 0.039, 0.025) * quartz_fleck * (0.45 + 0.55 * h_cavity);

        // Physical roughness contrast: compacted clay plates (~0.72), loose dusty sand (~0.88-0.90),
        // exposed pale quartz/sandstone grit flecks (~0.55-0.64)
        float dirt_rough = clamp(mix(0.88, 0.72, packed) + 0.035 * fc.x - 0.22 * quartz_fleck + 0.06 * crack_c,
                                 0.55, 0.92);
        vec3 dirt_f0 = vec3(mix(0.019, 0.027, packed) + 0.014 * quartz_fleck);
        vec3 dirt_f90 = vec3(mix(0.36, 0.48, packed) + 0.08 * quartz_fleck);

        // Seamless Grass-Transition: dark-olive mossy root-thatch under foreground 3D grass (0-18m)
        // blending smoothly into anisotropic 4-step Turf-POM + sunlit meadow grass (10-60m)
        vec3 grass_col = dirt_col;
        vec2 grass_slope = dirt_slope;
        float grass_rough = dirt_rough;
        vec3 grass_f0 = dirt_f0;
        vec3 grass_f90 = dirt_f90;
        if (grass_w > 0.001)
        {
            terr_eval_grass_carpet(p_m, pl_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, grass_w, h_cavity, false,
                grass_col, grass_slope, grass_rough, grass_f0, grass_f90);
        }

        res_col = mix(grass_col, dirt_col, dirt_w);
        res_slope = mix(grass_slope, dirt_slope, dirt_w);
        res_rough = mix(grass_rough, dirt_rough, dirt_w);
        res_f0 = mix(grass_f0, dirt_f0, dirt_w);
        res_f90 = mix(grass_f90, dirt_f90, dirt_w);
    }
    else if (biome == 2)
    {
        // =========================================================================
        // BIOME 2 — FOREST / MUD / MOSS (a30, c10, beavercreek)
        // 4-step POM + 4-dir cavity AO on damp peat/mud + seamless mossy Turf-POM
        // =========================================================================
        float moss_dom = smoothstep(0.015, 0.10, albedo.g - max(albedo.r, albedo.b) * 0.92);
        float moss_w = clamp(max(1.0 - a_clamped, moss_dom), 0.0, 1.0);
        float damp = smoothstep(-0.15, 0.65, terr_val2(p_m * 1.05) + 0.35 * terr_val2(p_m * 4.2)) * (1.0 - 0.35 * moss_w);
        max_slope = 0.54;

        const float POM_DEPTH_FOREST_M = 0.026;
        float pom_fade = (1.0 - smoothstep(0.008, 0.040, px_m)) * slope_fade * view_fade * (1.0 - 0.60 * moss_w);
        vec2 p_pom_m = p_m;
        float h_c = terr_forest_height(p_pom_m, damp, px_m);
        if (pom_fade > 0.001)
        {
            vec2 step_m = pom_ray_m * (POM_DEPTH_FOREST_M * pom_fade * 0.25);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 4; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                cur_l -= 0.25; cur_p += step_m;
                cur_h = terr_forest_height(cur_p, damp, px_m);
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            p_pom_m = mix(prev_p, cur_p, wt);
            h_c = terr_forest_height(p_pom_m, damp, px_m);
        }

        float eps_m = clamp(px_m * 0.65, 0.005, 0.055);
        float h_px = terr_forest_height(p_pom_m + TERR_DIR0 * eps_m, damp, px_m);
        float h_nx = terr_forest_height(p_pom_m - TERR_DIR0 * eps_m, damp, px_m);
        float h_py = terr_forest_height(p_pom_m + TERR_DIR1 * eps_m, damp, px_m);
        float h_ny = terr_forest_height(p_pom_m - TERR_DIR1 * eps_m, damp, px_m);
        vec2 dh_dir = vec2(h_px - h_nx, h_py - h_ny) * (POM_DEPTH_FOREST_M / (2.0 * eps_m));

        float ao_fade = (1.0 - smoothstep(0.04, 0.20, px_m)) * slope_fade;
        float inv_r = POM_DEPTH_FOREST_M / max(0.025, eps_m);
        float s0 = max(0.0, (h_px - h_c) * inv_r);
        float s1 = max(0.0, (h_nx - h_c) * inv_r);
        float s2 = max(0.0, (h_py - h_c) * inv_r);
        float s3 = max(0.0, (h_ny - h_c) * inv_r);
        float occ = 0.25 * (s0 * inversesqrt(1.0 + s0 * s0) + s1 * inversesqrt(1.0 + s1 * s1)
                          + s2 * inversesqrt(1.0 + s2 * s2) + s3 * inversesqrt(1.0 + s3 * s3));
        float h_cavity = mix(1.0, clamp(1.0 - 0.60 * occ, 0.48, 1.0), ao_fade);

        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 qr = TERR_SPIN * p_pom_wu;
        vec3 f1 = terr_field2(p_pom_wu, 24.0, px);
        vec3 f2 = terr_field2(qr, 85.0, px);
        vec3 f3 = terr_field2(p_pom_wu, 240.0, px);
        vec3 f4 = terr_field2(qr, 620.0, px);

        vec2 soil_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.25
                        + (f1.yz * 0.028 + (transpose(TERR_SPIN) * f2.yz) * 0.038
                         + f3.yz * 0.042 + (transpose(TERR_SPIN) * f4.yz) * 0.036) * mix(1.0, 0.72, damp);

        float grain = clamp(1.0 + 0.05 * f1.x + 0.06 * f2.x + 0.06 * f3.x + 0.05 * f4.x, 0.84, 1.18);
        vec3 soil_col = albedo * grain * mix(vec3(1.0), vec3(0.84, 0.85, 0.82), damp * 0.55) * h_cavity;
        float soil_rough = clamp(mix(0.84, 0.62, damp) + 0.04 * f2.x, 0.60, 0.88);
        vec3 soil_f0 = vec3(mix(0.026, 0.038, damp));
        vec3 soil_f90 = vec3(mix(0.48, 0.68, damp));

        vec3 moss_col = soil_col;
        vec2 moss_slope = soil_slope;
        float moss_rough = soil_rough;
        vec3 moss_f0 = soil_f0;
        vec3 moss_f90 = soil_f90;
        if (moss_w > 0.001)
        {
            terr_eval_grass_carpet(p_m, TERR_LAND_ROT * p_m, TERR_SPIN * p.xy, pom_ray_m,
                dist_m, px, px_m, slope_fade, view_fade, albedo, moss_w, h_cavity, true,
                moss_col, moss_slope, moss_rough, moss_f0, moss_f90);
        }

        res_col = mix(soil_col, moss_col, moss_w);
        res_slope = mix(soil_slope, moss_slope, moss_w);
        res_rough = mix(soil_rough, moss_rough, moss_w);
        res_f0 = mix(soil_f0, moss_f0, moss_w);
        res_f90 = mix(soil_f90, moss_f90, moss_w);
    }
    else if (biome == 3)
    {
        // =========================================================================
        // BIOME 3 — SNOW (b40, c40, sidewinder)
        // 4-step POM + 4-dir cavity AO on wind-sculpted sastrugi drifts + ice glints
        // =========================================================================
        max_slope = 0.52;
        const float POM_DEPTH_SNOW_M = 0.032;
        float pom_fade = (1.0 - smoothstep(0.012, 0.065, px_m)) * slope_fade * view_fade;
        vec2 p_pom_m = p_m;
        float h_c = terr_snow_height(p_pom_m, px_m);
        if (pom_fade > 0.001)
        {
            vec2 step_m = pom_ray_m * (POM_DEPTH_SNOW_M * pom_fade * 0.25);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 4; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                cur_l -= 0.25; cur_p += step_m;
                cur_h = terr_snow_height(cur_p, px_m);
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            p_pom_m = mix(prev_p, cur_p, wt);
            h_c = terr_snow_height(p_pom_m, px_m);
        }

        // Central-difference sastrugi normals + 4-dir subtle blue-tinted snow trough cavity AO
        float eps_m = clamp(px_m * 0.70, 0.008, 0.085);
        float h_px = terr_snow_height(p_pom_m + TERR_DIR0 * eps_m, px_m);
        float h_nx = terr_snow_height(p_pom_m - TERR_DIR0 * eps_m, px_m);
        float h_py = terr_snow_height(p_pom_m + TERR_DIR1 * eps_m, px_m);
        float h_ny = terr_snow_height(p_pom_m - TERR_DIR1 * eps_m, px_m);
        vec2 dh_dir = vec2(h_px - h_nx, h_py - h_ny) * (POM_DEPTH_SNOW_M / (2.0 * eps_m));
        vec2 slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.25;

        float ao_fade = (1.0 - smoothstep(0.05, 0.26, px_m)) * slope_fade;
        float inv_r = POM_DEPTH_SNOW_M / max(0.04, eps_m * 1.4);
        float s0 = max(0.0, (h_px - h_c) * inv_r);
        float s1 = max(0.0, (h_nx - h_c) * inv_r);
        float s2 = max(0.0, (h_py - h_c) * inv_r);
        float s3 = max(0.0, (h_ny - h_c) * inv_r);
        float occ = 0.25 * (s0 * inversesqrt(1.0 + s0 * s0) + s1 * inversesqrt(1.0 + s1 * s1)
                          + s2 * inversesqrt(1.0 + s2 * s2) + s3 * inversesqrt(1.0 + s3 * s3));
        // Snow scatters light softly in hollows with subtle sky-blue tint
        vec3 snow_cav = mix(vec3(1.0), mix(vec3(1.0), vec3(0.84, 0.90, 0.98), clamp(occ * 0.85, 0.0, 0.65)), ao_fade);

        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 t = vec2(dot(p_pom_wu, vec2(0.866, -0.5)), dot(p_pom_wu, vec2(0.5, 0.866)));
        vec3 f_drift = terr_field2_vec(t, vec2(1.4, 2.8), px);
        vec3 f_sast  = terr_field2_vec(t, vec2(4.2, 11.0), px);
        vec3 f_crust = terr_field2(p_pom_wu, 42.0, px);
        vec3 f_powd  = terr_field2(TERR_SPIN * p_pom_wu, 165.0, px);
        vec3 f_spark = terr_field2(p_pom_wu, 480.0, px);

        float ice_hue = smoothstep(0.02, 0.12, albedo.b - albedo.r * 1.02);
        float packed = clamp(smoothstep(-0.20, 0.62, f_drift.x + 0.45 * f_sast.x) + 0.55 * ice_hue, 0.0, 1.0);
        slope += (f_crust.yz * 0.038 + (transpose(TERR_SPIN) * f_powd.yz) * 0.055 + f_spark.yz * 0.052)
               * mix(1.0, 0.42, packed);

        // Nyquist-bandlimited ice-crystal micro-glints (zero temporal fireflies)
        float glint_aa = 1.0 - smoothstep(0.0014, 0.0052, px);
        vec3 f_ice = glint_aa > 0.0 ? terr_field2(TERR_SPIN * p_pom_wu, 1180.0, px) : vec3(0.0);
        float glint = smoothstep(0.48, 0.92, 0.55 * f_spark.x + 0.68 * f_ice.x) * glint_aa;

        float snow_mod = clamp(1.0 + 0.045 * f_drift.x + 0.040 * f_sast.x
                               + 0.045 * f_crust.x + 0.055 * f_powd.x, 0.84, 1.18);
        vec3 snow_col = albedo * snow_mod * snow_cav;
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
        // =========================================================================
        // BIOME 4 — VOLCANIC (d20): 4-step POM + 4-dir cavity AO on pitted basalt ash
        // =========================================================================
        max_slope = 0.56;
        const float POM_DEPTH_VOLC_M = 0.028;
        float pom_fade = (1.0 - smoothstep(0.008, 0.040, px_m)) * slope_fade * view_fade;
        vec2 p_pom_m = p_m;
        float pit_c;
        float h_c = terr_volcanic_height(p_pom_m, px_m, pit_c);
        if (pom_fade > 0.001)
        {
            vec2 step_m = pom_ray_m * (POM_DEPTH_VOLC_M * pom_fade * 0.25);
            float prev_l = 1.0, cur_l = 1.0;
            float prev_h = h_c, cur_h = h_c;
            vec2 prev_p = p_pom_m, cur_p = p_pom_m;
            for (int s = 0; s < 4; s++)
            {
                if (cur_h >= cur_l)
                    break;
                prev_l = cur_l; prev_h = cur_h; prev_p = cur_p;
                cur_l -= 0.25; cur_p += step_m;
                float dp;
                cur_h = terr_volcanic_height(cur_p, px_m, dp);
            }
            float denom = (prev_l - prev_h) + (cur_h - cur_l);
            float wt = denom > 1.0e-5 ? clamp((prev_l - prev_h) / denom, 0.0, 1.0) : 0.0;
            p_pom_m = mix(prev_p, cur_p, wt);
            h_c = terr_volcanic_height(p_pom_m, px_m, pit_c);
        }

        float eps_m = clamp(px_m * 0.65, 0.004, 0.055);
        float dp0;
        float h_px = terr_volcanic_height(p_pom_m + TERR_DIR0 * eps_m, px_m, dp0);
        float h_nx = terr_volcanic_height(p_pom_m - TERR_DIR0 * eps_m, px_m, dp0);
        float h_py = terr_volcanic_height(p_pom_m + TERR_DIR1 * eps_m, px_m, dp0);
        float h_ny = terr_volcanic_height(p_pom_m - TERR_DIR1 * eps_m, px_m, dp0);
        vec2 dh_dir = vec2(h_px - h_nx, h_py - h_ny) * (POM_DEPTH_VOLC_M / (2.0 * eps_m));

        float ao_fade = (1.0 - smoothstep(0.04, 0.20, px_m)) * slope_fade;
        float inv_r = POM_DEPTH_VOLC_M / max(0.024, eps_m);
        float s0 = max(0.0, (h_px - h_c) * inv_r);
        float s1 = max(0.0, (h_nx - h_c) * inv_r);
        float s2 = max(0.0, (h_py - h_c) * inv_r);
        float s3 = max(0.0, (h_ny - h_c) * inv_r);
        float occ = 0.25 * (s0 * inversesqrt(1.0 + s0 * s0) + s1 * inversesqrt(1.0 + s1 * s1)
                          + s2 * inversesqrt(1.0 + s2 * s2) + s3 * inversesqrt(1.0 + s3 * s3));
        float h_cavity = mix(1.0, clamp(1.0 - 0.66 * occ, 0.42, 1.0), ao_fade);

        vec2 p_pom_wu = p_pom_m * TERR_M_TO_WU;
        vec2 qr = TERR_SPIN * p_pom_wu;
        vec3 f1 = terr_field2(p_pom_wu, 16.0, px);
        vec3 f2 = terr_field2(qr, 68.0, px);
        vec3 f3 = terr_field2(p_pom_wu, 220.0, px);
        vec3 f4 = terr_field2(qr, 580.0, px);

        float ash = smoothstep(-0.25, 0.55, f1.x + 0.30 * f2.x);
        res_slope = (TERR_DIR0 * dh_dir.x + TERR_DIR1 * dh_dir.y) * 1.35
                  + f1.yz * 0.032
                  + (transpose(TERR_SPIN) * f2.yz) * (0.042 + 0.025 * pit_c)
                  + f3.yz * 0.045
                  + (transpose(TERR_SPIN) * f4.yz) * 0.036;

        float mod_v = clamp(1.0 + 0.05 * f1.x + 0.07 * f2.x + 0.07 * f3.x + 0.05 * f4.x, 0.80, 1.22);
        res_col = albedo * mod_v * (1.0 - 0.20 * pit_c) * h_cavity
                * mix(vec3(0.95, 0.94, 0.96), vec3(1.04, 1.00, 0.96), ash);
        res_rough = clamp(0.76 + 0.14 * ash + 0.06 * pit_c - 0.04 * f3.x, 0.72, 0.94);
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
