// LT2_FOG_SIM.GLSL
//
// SOTA Path-Traced Interactive Volumetric Floor Fog shared helpers:
// - 128 x 128 x 16 wall-aware world-locked 3D fluid/density field (20 x 20 wu,
//   0.15625 wu horizontal voxel spacing) packed in a 4 x 4 slice atlas (512 x 513 RGBA16F;
//   row y = 512 holds self-describing world-space metadata).
// - Smooth C1 Hermite-filtered fluid lookup (zero bilinear diamond artifacts).
// - Continuous C2 3D heterogeneous dry-ice vapor medium with undulating wispy top surface
//   and 3-octave velocity-warped micro-detail (zero 2001 8-bit 16-entry LUT, zero voxel blobs).
// - Dual-lobe Henyey-Greenstein phase function (crisp forward light halos + natural multi-scatter).
#ifndef LT2_FOG_SIM_GLSL
#define LT2_FOG_SIM_GLSL

#define FOG_SIM_NX      128
#define FOG_SIM_NY      128
#define FOG_SIM_NZ      16
#define FOG_SIM_TILES_X 4
#define FOG_SIM_TILES_Y 4
#define FOG_SIM_ATLAS_W 512
#define FOG_SIM_ATLAS_H 512
#define FOG_SIM_META_Y  512
#define FOG_SIM_TEX_H   513

#ifdef LT2_COMMON_GLSL
#define LT2_IMAGE_FOG_SIM      (LT2_IMAGE_OWN_VOLUME + 7)
#define LT2_IMAGE_FOG_SIM_PREV LT2_IMAGE_VOLUME
#define LT2_IMAGE_PT_VOLUME    113
#endif

struct FogSimMeta
{
    vec3 origin;
    float active_strength;
    float z_above;
    float inv_extent_xy;
    float inv_extent_z;
    vec4 plane;
    float fog_depth;
    vec2 cell_size;
    float sim_time;
    float density_scale;
};

// Quintic C2 smoothstep (zero derivative kinks across height boundaries)
float fog_sim_c2_step(float e0, float e1, float x)
{
    float t = clamp((x - e0) / max(e1 - e0, 1.0e-5), 0.0, 1.0);
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Dual-lobe Henyey-Greenstein phase normalized to isotropic mean 1.0 (4*pi*p):
// 60% crisp forward lobe (g = 0.70) for glowing window shafts & grenade shockwaves +
// 40% soft back/multi-scatter lobe (g = -0.15) for rich atmospheric body glow.
float fog_sim_dual_hg(float cos_t)
{
    const float g0 = 0.70;
    const float g1 = -0.15;
    float d0 = max(1.0 + g0 * g0 - 2.0 * g0 * cos_t, 0.04);
    float d1 = max(1.0 + g1 * g1 - 2.0 * g1 * cos_t, 0.04);
    float hg0 = (1.0 - g0 * g0) / (d0 * sqrt(d0));
    float hg1 = (1.0 - g1 * g1) / (d1 * sqrt(d1));
    return 0.60 * hg0 + 0.40 * hg1;
}

bool fog_sim_intersect_box(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, float t_max, out float t0, out float t1)
{
    vec3 inv_d = 1.0 / mix(rd, vec3(1.0e-8), lessThan(abs(rd), vec3(1.0e-8)));
    vec3 ta = (bmin - ro) * inv_d;
    vec3 tb = (bmax - ro) * inv_d;
    vec3 tlo = min(ta, tb);
    vec3 thi = max(ta, tb);
    t0 = max(max(tlo.x, max(tlo.y, tlo.z)), 0.0);
    t1 = min(min(thi.x, min(thi.y, thi.z)), t_max);
    return t1 > t0 + 1.0e-4;
}

// Fast continuous 3D hash & value noise for silky sub-centimeter dry-ice vapor tendrils
float fog_sim_hash31(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.x + p.y) * p.z);
}

float fog_sim_noise3(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0); // C2 quintic interpolation
    float n000 = fog_sim_hash31(i + vec3(0.0, 0.0, 0.0));
    float n100 = fog_sim_hash31(i + vec3(1.0, 0.0, 0.0));
    float n010 = fog_sim_hash31(i + vec3(0.0, 1.0, 0.0));
    float n110 = fog_sim_hash31(i + vec3(1.0, 1.0, 0.0));
    float n001 = fog_sim_hash31(i + vec3(0.0, 0.0, 1.0));
    float n101 = fog_sim_hash31(i + vec3(1.0, 0.0, 1.0));
    float n011 = fog_sim_hash31(i + vec3(0.0, 1.0, 1.0));
    float n111 = fog_sim_hash31(i + vec3(1.0, 1.0, 1.0));
    float nx00 = mix(n000, n100, u.x);
    float nx10 = mix(n010, n110, u.x);
    float nx01 = mix(n001, n101, u.x);
    float nx11 = mix(n011, n111, u.x);
    float nxy0 = mix(nx00, nx10, u.y);
    float nxy1 = mix(nx01, nx11, u.y);
    return mix(nxy0, nxy1, u.z);
}

// 3-octave velocity-warped wispy dry-ice vapor FBM evaluated continuously in world space
float fog_sim_wisp_fbm3(vec3 p, vec3 vel, float t)
{
    vec3 drift = vec3(t * 0.14, -t * 0.10, t * 0.04);
    vec3 pw = p - vel * 0.20 + drift;
    float o0 = fog_sim_noise3(pw * vec3(0.85, 0.85, 1.35));
    float o1 = fog_sim_noise3(pw * vec3(2.15, 2.15, 3.10) + vec3(11.3, 27.9, 5.7) - vel * 0.09);
    float o2 = fog_sim_noise3(pw * vec3(4.90, 4.90, 6.40) + vec3(31.7, 9.1, 19.3));
    return 0.54 * o0 + 0.31 * o1 + 0.15 * o2;
}

float fog_sim_border_weight(vec3 uvw)
{
    vec2 d = min(uvw.xy, vec2(1.0) - uvw.xy);
    return fog_sim_c2_step(0.0, 0.14, min(d.x, d.y));
}

#ifdef LT2_COMMON_GLSL

bool lt2_fog_sim_active()
{
    return textureSize(lt2_float[LT2_IMAGE_FOG_SIM], 0).y == FOG_SIM_TEX_H;
}

bool lt2_pt_volume_active()
{
    return textureSize(lt2_float[LT2_IMAGE_PT_VOLUME], 0).x >= pass.size.x;
}

FogSimMeta lt2_fog_sim_load_meta(int slot)
{
    FogSimMeta m;
    vec4 m0 = texelFetch(lt2_float[slot], ivec2(0, FOG_SIM_META_Y), 0);
    vec4 m1 = texelFetch(lt2_float[slot], ivec2(1, FOG_SIM_META_Y), 0);
    vec4 m2 = texelFetch(lt2_float[slot], ivec2(2, FOG_SIM_META_Y), 0);
    vec4 m3 = texelFetch(lt2_float[slot], ivec2(3, FOG_SIM_META_Y), 0);
    vec4 m4 = texelFetch(lt2_float[slot], ivec2(4, FOG_SIM_META_Y), 0);
    m.origin = m0.xyz + m1.xyz;
    m.active_strength = m0.w;
    m.z_above = m1.w;
    m.inv_extent_xy = m2.x;
    m.inv_extent_z = m2.y;
    m.plane = vec4(m3.xyz, m2.z + m2.w);
    m.fog_depth = m3.w;
    m.cell_size = m4.xy;
    m.sim_time = m4.z;
    m.density_scale = m4.w;
    return m;
}

// Raw trilinear lookup (used during advection inside lt2_fog_sim.comp)
vec4 lt2_fog_sim_sample_slot_uvw(int slot, vec3 uvw)
{
    vec2 loc = clamp(uvw.xy, vec2(0.5 / float(FOG_SIM_NX)), vec2(1.0 - 0.5 / float(FOG_SIM_NX)));
    float zf = clamp(uvw.z * float(FOG_SIM_NZ) - 0.5, 0.0, float(FOG_SIM_NZ - 1));
    int s0 = int(floor(zf));
    int s1 = min(s0 + 1, FOG_SIM_NZ - 1);
    float fz = zf - float(s0);
    vec2 uv0 = vec2((float(s0 & 3) + loc.x) * 0.25,
        (float(s0 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    vec4 c0 = textureLod(sampler2D(lt2_float[slot], lt2_linear), uv0, 0.0);
    if (s1 == s0)
        return c0;
    vec2 uv1 = vec2((float(s1 & 3) + loc.x) * 0.25,
        (float(s1 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    vec4 c1 = textureLod(sampler2D(lt2_float[slot], lt2_linear), uv1, 0.0);
    return mix(c0, c1, fz);
}

// Smooth C1 Hermite-filtered 3D fluid lookup (eliminates bilinear diamond voxel artifacts
// using only 2 hardware textureLod calls by applying smoothstep to intra-texel fractions).
vec4 lt2_fog_sim_sample_smooth(int slot, vec3 uvw)
{
    vec2 tc = clamp(uvw.xy * vec2(FOG_SIM_NX, FOG_SIM_NY) - 0.5,
        vec2(0.0), vec2(float(FOG_SIM_NX - 1), float(FOG_SIM_NY - 1)));
    vec2 ti = floor(tc);
    vec2 tf = tc - ti;
    vec2 ts = tf * tf * (3.0 - 2.0 * tf);
    vec2 loc = (ti + ts + 0.5) * vec2(1.0 / float(FOG_SIM_NX), 1.0 / float(FOG_SIM_NY));
    loc = clamp(loc, vec2(0.5 / float(FOG_SIM_NX)), vec2(1.0 - 0.5 / float(FOG_SIM_NX)));

    float zf = clamp(uvw.z * float(FOG_SIM_NZ) - 0.5, 0.0, float(FOG_SIM_NZ - 1));
    int s0 = int(floor(zf));
    int s1 = min(s0 + 1, FOG_SIM_NZ - 1);
    float fz = zf - float(s0);
    float fz_s = fz * fz * (3.0 - 2.0 * fz);

    vec2 uv0 = vec2((float(s0 & 3) + loc.x) * 0.25,
        (float(s0 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    vec4 c0 = textureLod(sampler2D(lt2_float[slot], lt2_linear), uv0, 0.0);
    if (s1 == s0)
        return c0;
    vec2 uv1 = vec2((float(s1 & 3) + loc.x) * 0.25,
        (float(s1 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    vec4 c1 = textureLod(sampler2D(lt2_float[slot], lt2_linear), uv1, 0.0);
    return mix(c0, c1, fz_s);
}

// Continuous C2 heterogeneous floor-fog extinction sigma_t(p) at any world point p.
// Returns extinction in 1/wu (0 in clear air above the undulating wispy surface,
// silky velocity-warped dry-ice tendrils below, plus rising blast plumes above z_plane).
float lt2_fog_sim_eval_sigma(FogSimMeta m, vec3 p, float sigma_base, out float out_rho_fluid)
{
    float depth = max(m.fog_depth, 0.35);
    float h = m.plane.w - dot(m.plane.xyz, p); // > 0 below fog plane, < 0 above

    // Quick vertical slab reject
    if (h < -(m.z_above + 0.15 * depth))
    {
        out_rho_fluid = 0.0;
        return 0.0;
    }

    // Sample smooth Hermite-filtered 3D fluid state (vel.xyz, rho) inside the 20x20 wu sim box
    vec3 uvw = vec3((p.xy - m.origin.xy) * m.inv_extent_xy, (p.z - m.origin.z) * m.inv_extent_z);
    bool in_xy = all(greaterThanEqual(uvw.xy, vec2(0.0))) && all(lessThanEqual(uvw.xy, vec2(1.0)));
    bool in_z = uvw.z >= 0.0 && uvw.z <= 1.0;

    // Exact wave-envelope bounds: top_wave in [0, 1] -> top_offset in [-0.38*top_amp, +0.62*top_amp].
    // Skip both 3D noise evaluations when deep below the crest (rest_profile == 1, edge_zone == 0)
    // or strictly above the crest outside the 3D fluid sim box (rho_fluid == 0).
    float top_amp = clamp(0.32 * depth, 0.12, 0.55);
    if (!(in_xy && in_z) && h <= -0.08 * depth - 0.62 * top_amp)
    {
        out_rho_fluid = 0.0;
        return 0.0;
    }
    float h_eff = h;
    float rest_profile;
    if (h >= 0.65 * depth + 0.38 * top_amp)
    {
        h_eff = 0.65 * depth;
        rest_profile = 1.0;
    }
    else
    {
        // Undulating wispy vapor top surface (eliminates the flat 2001 cutoff plane)
        vec2 top_uv = p.xy * 0.32 + vec2(m.sim_time * 0.07, -m.sim_time * 0.05);
        float top_wave = fog_sim_noise3(vec3(top_uv, m.sim_time * 0.04)) * 0.65 +
            fog_sim_noise3(vec3(top_uv * 2.3 + vec2(7.1, 13.4), m.sim_time * 0.06)) * 0.35;
        float top_offset = (top_wave - 0.38) * top_amp;
        h_eff = h + top_offset; // > 0 below undulating wispy crest
        // Smooth C2 vertical density profile inside the resting fog slab
        rest_profile = fog_sim_c2_step(-0.08 * depth, 0.55 * depth, h_eff);
    }
    float bottom_hold = 1.0;

    vec3 vel = vec3(0.0);
    float rho_fluid = rest_profile;

    if (in_xy && in_z)
    {
        vec4 fl = lt2_fog_sim_sample_smooth(LT2_IMAGE_FOG_SIM, uvw);
        float bw = fog_sim_border_weight(uvw);
        vel = fl.xyz * bw;
        float sim_rho = max(fl.w, 0.0);
        // Inside the slab, sim_rho directly scales resting fog (0 when carved, >1 on shock rims);
        // above the undulating top surface, lofted blast plumes / wake crests stay visible!
        float lofted = max(sim_rho - 0.03, 0.0) * fog_sim_c2_step(-m.z_above, -0.05 * depth, h);
        float combined = max(rest_profile * sim_rho, lofted * 0.85);
        rho_fluid = mix(rest_profile, combined, bw);
    }
    else if (!in_z && uvw.z > 1.0)
    {
        rho_fluid = 0.0;
    }

    out_rho_fluid = rho_fluid;
    if (!(rho_fluid > 1.0e-4))
        return 0.0;

    // Continuous 3-octave velocity-warped wispy vapor micro-detail (sub-cm crispness at 4K)
    float wisp = fog_sim_wisp_fbm3(p, vel, m.sim_time);
    // Sharpen tendrils gently in wakes / upper surface while keeping deep floor fog cohesive
    float tendril = mix(0.56, 1.48, clamp(wisp, 0.0, 1.0));
    // Extra tendril contrast right near the rolling top surface & inside carved wakes
    float edge_zone = 1.0 - fog_sim_c2_step(0.15 * depth, 0.65 * depth, h_eff);
    float micro = mix(tendril, smoothstep(0.24, 0.86, wisp) * 1.55, 0.45 * edge_zone);

    return sigma_base * bottom_hold * rho_fluid * micro;
}

#endif

#endif
