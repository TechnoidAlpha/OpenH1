// LT2_WATER_WAKES.GLSL
//
// Shared dispersive wave-packet evaluator for interactive water ripples and wakes
// (bipeds wading/splashing, vehicle twin V-wakes, grenade/projectile splashes).
//
// Reads the 1040-byte buffer transiently bound at LT2_BUFFER_OWN_REFLECT during
// water reflection (lt2_reflect_water.comp) and underwater transport
// (lt2_pt_water_under.comp):
//   words[0..3]               uvec4(count, 0, 0, 0)
//   words[4 + i*8 .. +7]      struct xgpu_world_rt_water_wake (32 bytes, std430):
//                               pos.xyz, age, radius_scale, strength, wave_speed, foam_bias
//
// Included after lt2_common.glsl.

#ifndef LT2_WATER_WAKES_GLSL
#define LT2_WATER_WAKES_GLSL

#define LT2_WATER_WAKES_MAX 32u

// Physical air-water dielectric interface constants (n_water = 1.333 at 589 nm, 20 C;
// F0 = ((1.333 - 1) / (1.333 + 1))^2 = 0.02037319; critical cosine = sqrt(1 - 1/n^2) = 0.661225).
#define LT2_WATER_IOR       1.333
#define LT2_WATER_INV_IOR   0.75018755
#define LT2_WATER_INV_IOR2  0.56278136
#define LT2_WATER_F0        0.02037319
#define LT2_WATER_CRIT_COS2 0.43721864

// Exact unpolarized dielectric Fresnel reflectance for an air -> water interface (IOR = 1.333,
// F0 = 0.020373), matching the physical dielectric formulation of thin-shell glass optics.
float lt2_water_fresnel_dielectric(float cos_i)
{
    float c_i = clamp(cos_i, 0.0, 1.0);
    float sin2_t = max(1.0 - c_i * c_i, 0.0) * LT2_WATER_INV_IOR2;
    float cos_t = sqrt(max(1.0 - sin2_t, 1.0e-6));
    float rs = (c_i - LT2_WATER_IOR * cos_t) / max(c_i + LT2_WATER_IOR * cos_t, 1.0e-5);
    float rp = (LT2_WATER_IOR * c_i - cos_t) / max(LT2_WATER_IOR * c_i + cos_t, 1.0e-5);
    return clamp(0.5 * (rs * rs + rp * rp), LT2_WATER_F0, 1.0);
}

// Cosine of the Snell-refracted underwater angle for air incidence cosine cos_i (IOR = 1.333).
float lt2_water_snell_cos_t(float cos_i)
{
    float c_i = clamp(cos_i, 0.0, 1.0);
    return sqrt(max(1.0 - (1.0 - c_i * c_i) * LT2_WATER_INV_IOR2, LT2_WATER_CRIT_COS2));
}

// Physical optical path length inside water along the Snell-refracted ray (in Halo world units):
// refracts steeper into the water column (vert_depth / cos_t) while bounded by geometric ray
// travel distance (preserving accurate shallow attenuation against submerged vertical rock faces).
float lt2_water_refracted_depth(float vert_depth, float travel_dist, float ndv_flat)
{
    float cos_t = lt2_water_snell_cos_t(ndv_flat);
    float snell_path = max(vert_depth, 0.0) / cos_t;
    return clamp(min(snell_path, max(travel_dist, 0.0)), 0.0, 14.0);
}

// Smooth grazing-wrap water surface normal: preserves full wave/wake ripple slopes overhead while
// smoothly damping toward the flat horizon plane below ndv = 0.24 so Fresnel wraps cleanly to 1.0.
vec3 lt2_water_fresnel_normal(vec3 n_rippled, float ndv_flat)
{
    float keep = smoothstep(0.025, 0.24, ndv_flat);
    vec3 n_d = normalize(mix(vec3(0.0, 0.0, 1.0), n_rippled, keep));
    n_d.z = max(n_d.z, 0.12);
    return normalize(n_d);
}

// Normalized dual-lobe marine volume scattering phase function (spherical mean = 1.0):
// blends molecular Rayleigh/isotropic scatter (55%) with forward-peaked particulate Mie
// Henyey-Greenstein scatter (45%, g = 0.58), bounded for firefly-free temporal stability.
float lt2_water_phase_hg(float cos_theta)
{
    const float g = 0.58;
    const float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * clamp(cos_theta, -1.0, 1.0), 0.12);
    float hg = (1.0 - g2) / (denom * sqrt(denom));
    return 0.55 + 0.45 * clamp(hg, 0.12, 2.2);
}

// NaN/Inf-safe pure linear HDR exponential soft-knee luminance clamp (identity below knee,
// C1 smooth roll-off to cap; zero pt_shoulder / zero fireflies for DLSS-RR stability).
vec3 lt2_water_soft_knee(vec3 rad, float knee, float cap)
{
    rad = vec3(
        (isnan(rad.r) || isinf(rad.r)) ? 0.0 : max(rad.r, 0.0),
        (isnan(rad.g) || isinf(rad.g)) ? 0.0 : max(rad.g, 0.0),
        (isnan(rad.b) || isinf(rad.b)) ? 0.0 : max(rad.b, 0.0));
    float lum = dot(rad, vec3(0.2126, 0.7152, 0.0722));
    if (lum > knee)
    {
        float compressed = knee + (cap - knee) * (1.0 - exp(-(lum - knee) / max(cap - knee, 1.0e-4)));
        rad *= compressed / max(lum, 1.0e-5);
    }
    return rad;
}

uint lt2_water_wakes_count()
{
    return min(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[0], LT2_WATER_WAKES_MAX);
}

void lt2_water_wakes_eval(vec3 p_water, out vec2 grad_xy, out float foam)
{
    grad_xy = vec2(0.0);
    foam = 0.0;
    uint n = lt2_water_wakes_count();
    if (n == 0u)
        return;

    for (uint i = 0u; i < n; ++i)
    {
        uint base = 4u + i * 8u;
        vec3 w_pos = vec3(
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 0u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 1u]),
            uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 2u]));
        if (abs(p_water.z - w_pos.z) > 0.75)
            continue;
        float z_fade = 1.0 - smoothstep(0.35, 0.75, abs(p_water.z - w_pos.z));

        float age = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 3u]);
        float radius_scale = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 4u]);
        float strength = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 5u]);
        float wave_speed = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 6u]);
        float foam_bias = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT].words[base + 7u]);

        if (!(age >= 0.0 && age <= 3.5 && strength > 1.0e-4 && radius_scale > 1.0e-3))
            continue;

        vec2 dxy = p_water.xy - w_pos.xy;
        float r2 = dot(dxy, dxy);
        float r_front = age * wave_speed;
        float r_max = r_front + 2.6 * radius_scale;
        if (r2 > r_max * r_max || r2 < 1.0e-6)
            continue;

        float r = sqrt(r2);
        vec2 r_dir = dxy / r;
        float dr = r - r_front;

        // Asymmetric dispersive wave packet: crisp leading gravity front with trailing
        // secondary ripples and smooth radial/age envelopes (zero hard bounds).
        float w_half = dr > 0.0 ? (0.28 * radius_scale) : ((0.72 + 0.32 * age) * radius_scale);
        float env_packet = exp(-(dr * dr) / max(w_half * w_half, 1.0e-4));
        float fade_t = smoothstep(0.0, 0.045, age) * exp(-age * 0.95) * (1.0 - smoothstep(2.35, 3.5, age));
        float spread = inversesqrt(1.0 + r / max(radius_scale * 0.55, 0.16));
        float inner_fade = smoothstep(0.015, 0.12 * radius_scale, r);
        float outer_fade = 1.0 - smoothstep(r_front + 1.45 * radius_scale, r_max, r);
        float amp = strength * env_packet * fade_t * spread * inner_fade * outer_fade * z_fade;
        if (amp < 1.0e-4)
            continue;

        // Multi-harmonic dispersive capillary + Stokes-steepened gravity wave slope:
        // sharp leading crest, subtle trailing secondary ripples, and fine leading capillary shimmer.
        float k1 = 9.2 / max(radius_scale, 0.26);
        float phi1 = k1 * dr;
        float phi2 = phi1 * 1.92 + 0.75;
        float phi3 = phi1 * 3.15 - 0.45;
        float trail_w = 1.0 - smoothstep(-0.35 * radius_scale, 0.18 * radius_scale, dr);
        float dr_cap = dr - 0.08 * radius_scale;
        float lead_cap = exp(-(dr_cap * dr_cap) / max(0.055 * radius_scale * radius_scale, 1.0e-4)) *
            exp(-age * 1.35);
        float slope = -(sin(phi1) + 0.24 * sin(2.0 * phi1) +
            0.48 * sin(phi2) * trail_w + 0.28 * sin(phi3) * lead_cap);
        grad_xy += r_dir * (amp * slope);

        // Subtle aerated white-water micro-foam ONLY on steep fresh wave crests, with organic
        // world-space froth breakup (zero boxy UV bounds or glowing flat discs).
        float crest_peak = pow(max(cos(phi1), 0.0), 4.0);
        float lead_ring = exp(-(dr * dr) / max(0.095 * radius_scale * radius_scale, 1.0e-4));
        float fresh_foam = smoothstep(0.0, 0.025, age) * exp(-age * 1.65);
        float steep = smoothstep(0.16, 0.75, amp * (0.65 + 0.35 * abs(slope)));
        // Organic 3-angle non-orthogonal froth breakup (avoids periodic 2D Cartesian dot grids).
        float b1 = sin(p_water.x * 11.3 + p_water.y * 6.7);
        float b2 = sin(-p_water.x * 8.9 + p_water.y * 13.1 + 1.7);
        float b3 = sin(p_water.x * 5.2 - p_water.y * 15.7 - 0.9);
        float breakup = clamp(0.66 + 0.14 * (b1 + b2 + b3), 0.25, 1.0);
        foam += foam_bias * strength * fresh_foam * spread * inner_fade * outer_fade * z_fade *
            steep * breakup * crest_peak * (0.55 * env_packet + 0.40 * lead_ring);
    }

    // Smooth hyperbolic slope clamp so overlapping footstep/vehicle wakes never flip normals.
    float g_len = length(grad_xy);
    if (g_len > 1.0e-5)
        grad_xy *= (1.45 * tanh(g_len / 1.45)) / g_len;
    foam = min(foam, 1.6);
}

#endif
