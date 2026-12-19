// LT2_PT_MEDIA.GLSL
//
// Wave 22C: Unified World-Space Participating Media Evaluator for GOAT H1 Vulkan LT2 / PT.
// Single source of truth for evaluating participating media along an arbitrary world-space
// ray segment (ro, rd, t_hit):
//   1. Analytic atmospheric + planar fog transmittance & non-negative energy-conserving shares
//      matching Halo's scenario fog & planar fog plane (zero pink overshoot).
//   2. Stratified 1-2 tap shadowed sun-shaft scattering (Henyey-Greenstein phase + open-air
//      calibration matching lt2_volume_grid.comp / lt2_volume_sun.comp) so water reflections,
//      glass reflections, and distant secondary bounce rays see sunlit haze & godray shafts.
//   3. Exact Kulla & Fajardo (2012) equi-angular local-emitter volumetric scattering
//      (theta = atan((t - D) / h)) for smooth, noise-free glowing halos around flashlights,
//      plasma bolts, grenades, thrusters, and Covenant glows in misty environments.
//
// Requires lt2_common.glsl and lt2_lights.glsl to be included first.
// Define LT2_MEDIA_NO_RAYQUERY before including to omit rayQueryEXT helpers (e.g. lt2_volume_grid.comp).
#ifndef LT2_PT_MEDIA_GLSL
#define LT2_PT_MEDIA_GLSL

#ifndef LT2_VOLUME_READ_GLSL
#include "lt2_volume_read.glsl"
#endif

// Free bit 7 of SerPayload.ser_flags (bits 0..6 used by SER_PAY_FLAG_* in lt2_pt_ser_payload.glsl).
// Set by water/glass SER callers so .rchit returns pure un-fogged surface radiance and the
// reflection caller evaluates lt2_pt_media.glsl ONCE uniformly across SER, SHaRC, and sky paths.
#define LT2_SER_PAY_FLAG_NO_MEDIA       (1u << 7u)

// Extra metadata texels written by lt2_volume_grid.comp on row (LT2_VOLUME_ROWS - 1):
//   x = 10 : (floor(mod(time, 1024)), fract(time), lit_share, phase_g)
//   x = 11 : (sky_mean.r, sky_mean.g, sky_mean.b, indoor_only)
//   x = 12 : (mie_g, strat_ground, inv_scale_h, z_floor)
//   x = 13 : (rayleigh_tint.r, rayleigh_tint.g, rayleigh_tint.b, aerial_lift)
#define LT2_VOLUME_MEDIA_META_TEXEL     (LT2_VOLUME_FOG_TEXEL + 8)
#define LT2_VOLUME_MEDIA_SKY_TEXEL      (LT2_VOLUME_FOG_TEXEL + 9)
#define LT2_VOLUME_MEDIA_STRATA_TEXEL   (LT2_VOLUME_FOG_TEXEL + 10)
#define LT2_VOLUME_MEDIA_TINT_TEXEL     (LT2_VOLUME_FOG_TEXEL + 11)

#define PT_MEDIA_FLAG_SUN_1TAP          1u
#define PT_MEDIA_FLAG_SUN_2TAP          2u
#define PT_MEDIA_FLAG_LOCAL_EQUI        4u
#define PT_MEDIA_FLAG_SHADOW_LOCAL      8u
#define PT_MEDIA_FLAG_NO_PLANAR_ABOVE   16u

#define PT_MEDIA_SHADOW_MASK            0x0Bu
#define PT_MEDIA_STATIC_LIGHT_MASK      (LT2_LIGHT_FLAG_STILL | LT2_LIGHT_FLAG_LIGHTMAP | 4096u)
#define PT_MEDIA_LOCAL_MAX_RANGE        48.0

struct PtMediaDesc
{
    Fog fog;
    vec3 atm_col;
    vec3 pln_col;
    vec3 open_light;
    vec3 sky_mean;
    vec3 rayleigh_tint;
    float dominant;
    float lit_share;
    float phase_g;
    float mie_g;
    float strat_ground;
    float inv_scale_h;
    float z_floor;
    float aerial_lift;
    bool has_atmo;
    bool has_planar;
    bool indoor_only;
};

float pt_media_luma(vec3 c)
{
    return dot(max(c, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
}

// Normalized Henyey-Greenstein phase function (isotropic mean 1.0, i.e., 4*pi*p_HG).
float pt_media_hg_phase(float mu, float g)
{
    float g2 = g * g;
    float d = max(1.0 + g2 - 2.0 * g * mu, 0.04);
    return (1.0 - g2) / (d * sqrt(d));
}

// Dual-lobe Henyey-Greenstein phase (crisp forward Mie halo + soft back/multi-scatter body).
float pt_media_dual_hg(float mu)
{
    return 0.60 * pt_media_hg_phase(mu, 0.70) + 0.40 * pt_media_hg_phase(mu, -0.15);
}

// Normalized Rayleigh molecular scattering phase (isotropic mean 1.0, i.e. 4*pi*p_Rayleigh).
float pt_media_rayleigh_phase(float mu)
{
    return 0.75 * (1.0 + mu * mu);
}

// Energy-conserving Mie + Rayleigh dual-phase scattering for outdoor atmosphere (isotropic mean <= 1.0).
float pt_media_dual_atmo_phase(float mu, float mie_g, float mie_weight)
{
    float p_ray = pt_media_rayleigh_phase(mu);
    float p_mie = min(pt_media_hg_phase(mu, clamp(mie_g, 0.0, 0.88)), 5.0);
    return mix(p_ray, p_mie, clamp(mie_weight, 0.0, 1.0));
}

// Height-stratified outdoor aerosol density (delegates to canonical lt2_volume_read.glsl helper).
float pt_media_height_strat(float z_world, float strat_ground, float inv_scale_h, float z_floor)
{
    return lt2_volume_height_rho(z_world, lt2_volume_strat_make(strat_ground, inv_scale_h, z_floor));
}

// Energy-conserving single-scattering fog albedo for local emitters (peak <= 1.0).
vec3 pt_media_lamp_albedo(vec3 fog_col, float open_lum, bool indoor_only)
{
    if (indoor_only)
        return clamp(fog_col / 0.22, vec3(0.06), vec3(1.0));
    return fog_col / max(max(open_lum, max(fog_col.r, max(fog_col.g, fog_col.b))), 1.0e-4);
}

// Exact Kulla & Fajardo (2012) ray-sphere clip & equi-angular parameterization:
//   t(theta) = D + h * tan(theta),  theta in [theta0, theta1]
// Returns false when the ray segment [t0, t1] does not intersect the emitter's reach sphere.
bool pt_media_equiangular_setup(vec3 ro, vec3 rd, float t0, float t1, vec3 l_pos,
    float reach, float r_core, out float D, out float h, out float theta0, out float theta1,
    out float s0, out float s1)
{
    D = 0.0;
    h = 1.0;
    theta0 = 0.0;
    theta1 = 0.0;
    s0 = t0;
    s1 = t0;
    if (!(t1 > t0 + 1.0e-4) || !(reach > 1.0e-3))
        return false;
    vec3 co = ro - l_pos;
    float b = dot(co, rd);
    float c = dot(co, co) - reach * reach;
    float disc = b * b - c;
    if (!(disc > 0.0))
        return false;
    float sq = sqrt(disc);
    s0 = max(-b - sq, t0);
    s1 = min(-b + sq, t1);
    if (!(s1 > s0 + 1.0e-4))
        return false;
    D = -b;
    float h2 = max(dot(co, co) - D * D, 0.0);
    h = sqrt(h2 + r_core * r_core);
    theta0 = atan((s0 - D) / h);
    theta1 = atan((s1 - D) / h);
    return (theta1 - theta0) > 1.0e-5;
}

// Stratified Kulla & Fajardo equi-angular sample position t_s and exact inverse PDF:
//   1 / pdf(t_s) = (theta1 - theta0) * (h^2 + (t_s - D)^2) / h
// Analytically cancels the 1 / (d^2 + r_core^2) inverse-square singularity near local emitters.
float pt_media_equiangular_sample(float D, float h, float theta0, float theta1, float u,
    float s0, float s1, out float inv_pdf)
{
    float dtheta = theta1 - theta0;
    float theta = mix(theta0, theta1, clamp(u, 0.0, 0.999999));
    float along = tan(theta);
    float t_s = clamp(D + h * along, s0, s1);
    float dt_d = t_s - D;
    inv_pdf = dtheta * (h * h + dt_d * dt_d) / max(h, 1.0e-4);
    return t_s;
}

// Closed-form equi-angular integral int_{s0}^{s1} dt / (h^2 + (t - D)^2) = (theta1 - theta0) / h.
float pt_media_equiangular_analytic_int(float h, float theta0, float theta1)
{
    return max(theta1 - theta0, 0.0) / max(h, 1.0e-4);
}

// Load active world-space fog parameters from LT2_VOLUME_GRID's metadata row.
// Ultra-lean fast-skip: returns false in ~3 instructions on clear maps/rooms (0.000 ms cost).
bool pt_media_load(out PtMediaDesc md)
{
    md.has_atmo = false;
    md.has_planar = false;
    md.indoor_only = false;
    if (textureSize(lt2_float[LT2_VOLUME_GRID], 0).x != 4 * LT2_VOLUME_W)
        return false;

    int last = LT2_VOLUME_ROWS - 1;
    vec4 atmo = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 1, last), 0);
    vec4 plan = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 2, last), 0);
    bool has_atmo = atmo.z > 1.0e-4;
    bool has_planar = plan.y > 1.0e-4;
    if (!has_atmo && !has_planar)
        return false;

    // Verify LT2_VOLUME_GRID was written this frame (or 1 frame ago during async deferred air);
    // automatically skips stale grids left bound after leaving a foggy map or room.
    vec4 meta = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_MEDIA_META_TEXEL, last), 0);
    float t_now = mod(max(pass.time.x, 0.0), 1024.0);
    float t_grid = meta.x + meta.y;
    if (t_grid <= 0.0 && pass.time.x > 0.25)
        return false;
    float dt = abs(t_now - t_grid);
    dt = min(dt, 1024.0 - dt);
    float max_dt = max(pass.time.y * 4.0, 0.25);
    if (dt > max_dt)
        return false;

    vec4 plane = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL, last), 0);
    vec4 open_dom = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 3, last), 0);
    vec3 atm_col = max(texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 5, last), 0).rgb, vec3(0.0));
    vec3 pln_col = max(texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 6, last), 0).rgb, vec3(0.0));
    vec4 sky_in = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_MEDIA_SKY_TEXEL, last), 0);
    vec4 strata = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_MEDIA_STRATA_TEXEL, last), 0);
    vec4 tint_in = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_MEDIA_TINT_TEXEL, last), 0);

    md.fog = Fog(plane, atmo, plan);
    md.atm_col = atm_col;
    md.pln_col = pln_col;
    md.open_light = max(open_dom.rgb, vec3(1.0e-5));
    md.sky_mean = max(sky_in.rgb, vec3(0.0));
    md.indoor_only = sky_in.w > 0.5;
    md.rayleigh_tint = (!md.indoor_only && max(tint_in.r, max(tint_in.g, tint_in.b)) > 0.1)
        ? clamp(tint_in.rgb, vec3(0.65), vec3(1.35)) : vec3(1.0);
    md.dominant = open_dom.w;
    md.lit_share = clamp(meta.z, 0.0, 1.0);
    md.phase_g = clamp(meta.w, -0.9, 0.9);
    md.mie_g = (strata.x > 0.1) ? clamp(strata.x, 0.15, 0.88) : max(md.phase_g, 0.68);
    md.strat_ground = md.indoor_only ? 0.0 : clamp(strata.y, 0.0, 2.0);
    md.inv_scale_h = md.indoor_only ? 0.0 : clamp(strata.z, 0.0, 0.5);
    md.z_floor = strata.w;
    md.aerial_lift = md.indoor_only ? 0.0 : clamp(tint_in.w, 0.0, 0.55);
    md.has_atmo = has_atmo;
    md.has_planar = has_planar;
    return true;
}

// Analytic world-space atmospheric + planar fog coverage, energy-conserving shares, and
// transmittance along an arbitrary ray segment (ro, rd, t_hit).
void pt_media_segment_coverage(PtMediaDesc md, vec3 ro, vec3 rd, float t_hit, bool skip_planar_if_above,
    out vec2 cov, out vec2 shares, out float T_total, out float t_fog_start, out float t_p0, out float t_p1)
{
    cov = vec2(0.0);
    shares = vec2(0.0);
    T_total = 1.0;
    t_fog_start = 0.0;
    t_p0 = 0.0;
    t_p1 = 0.0;
    if (!(t_hit > 1.0e-3))
        return;

    vec3 p1 = ro + rd * t_hit;

    // 1. Atmospheric fog along path length t_hit (matching fog.glsl perceptual mapping + scale height).
    float f_a = 0.0;
    if (md.has_atmo && t_hit > md.fog.atmospheric.x)
    {
        float atm_range = max(md.fog.atmospheric.y - md.fog.atmospheric.x, 1.0e-6);
        float atm_gamma = clamp(md.fog.atmospheric.z * fog_ramp((t_hit - md.fog.atmospheric.x) / atm_range), 0.0, 1.0);
        f_a = atm_gamma > 0.0 ? pow(atm_gamma, 1.45) : 0.0;
        if (f_a > 0.0 && p1.z > ro.z + 3.0)
        {
            float climb = p1.z - ro.z;
            float elev = smoothstep(0.035, 0.14, climb / max(t_hit, 1.0e-3));
            f_a *= mix(1.0, max(exp(-(climb - 3.0) * 0.085), 0.22), elev);
        }
        if (f_a > 0.0 && !md.indoor_only && md.strat_ground > 1.0e-4)
        {
            float z_mid = mix(ro.z, p1.z, 0.55);
            f_a = clamp(f_a * pt_media_height_strat(z_mid, md.strat_ground, md.inv_scale_h, md.z_floor), 0.0, 1.0);
        }
        t_fog_start = clamp(md.fog.atmospheric.x, 0.0, t_hit);
    }

    // 2. Analytic planar fog slab clipping: integrate ONLY the sub-segment [t_p0, t_p1] actually below
    //    the fog plane (h > 0), preventing dry-air water reflections above ocean murk from turning murky
    //    while keeping swamp/cave mist reflections physically continuous.
    float f_p = 0.0;
    if (md.has_planar)
    {
        float depth = max(md.fog.atmospheric.w, 1.0e-4);
        float h0 = (md.fog.plane.w - dot(md.fog.plane.xyz, ro)) / depth;
        float h1 = (md.fog.plane.w - dot(md.fog.plane.xyz, p1)) / depth;
        if (h0 > 0.0 || h1 > 0.0)
        {
            if (skip_planar_if_above && h0 <= 0.05 && h1 <= 0.0)
            {
                f_p = 0.0;
            }
            else
            {
                float dh = h1 - h0;
                if (h0 < 0.0)
                {
                    t_p0 = clamp(t_hit * (-h0 / max(dh, 1.0e-6)), 0.0, t_hit);
                    t_p1 = t_hit;
                }
                else if (h1 < 0.0)
                {
                    t_p0 = 0.0;
                    t_p1 = clamp(t_hit * (h0 / max(-dh, 1.0e-6)), 0.0, t_hit);
                }
                else
                {
                    t_p0 = 0.0;
                    t_p1 = t_hit;
                }
                float dt_p = max(t_p1 - t_p0, 0.0);
                if (dt_p > 1.0e-3)
                {
                    float e_p = clamp(max(h0, 0.0), 0.0, 1.0);
                    float h_far = max(max(h0, h1), 0.0);
                    float depth_w = (h0 > 0.0 && h1 > 0.0)
                        ? (e_p + (1.0 - e_p) * fog_planar_ramp(h1))
                        : fog_planar_ramp(0.65 * h_far);
                    f_p = clamp(md.fog.planar.y * fog_planar_ramp(dt_p / max(md.fog.planar.x, 1.0e-6)) * depth_w,
                        0.0, 1.0);
                    if (f_p > 0.0)
                        t_fog_start = (f_a > 0.0) ? min(t_fog_start, t_p0) : t_p0;
                }
            }
        }
    }

    cov = clamp(vec2(f_a, f_p), vec2(0.0), vec2(1.0));
    float e_share = fog_eye_share(md.fog, ro, md.dominant);
    shares = fog_shares(cov, e_share);
    T_total = clamp((1.0 - cov.x) * (1.0 - cov.y), 0.0, 1.0);
}

// Analytical closed-form Kulla & Fajardo equi-angular slice-averaged dynamic-emitter radiance
// (in lane V e0 units: fluence / (4*pi) * phase) over slice [t0, t1]. Zero shadow rays -> safe
// and ultra-fast inside lt2_volume_grid.comp to replace coarse froxel steps with silky RGB halos.
vec3 pt_media_equiangular_slice_rgb(vec3 ro, vec3 rd, float t0, float t1, float phase_g, uint max_lights)
{
    if (pass.lane[LT2_LANE_LIGHTS].y == 0u || !(t1 > t0 + 1.0e-4))
        return vec3(0.0);
    float dt = t1 - t0;
    vec3 p_mid = ro + rd * (0.5 * (t0 + t1));
    uvec2 range = lt2_lights_at(p_mid);
    if (range.y == 0u)
        return vec3(0.0);

    vec3 sum = vec3(0.0);
    uint count = min(range.y, max_lights);
    for (uint i = 0u; i < count; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        uint lflags = lt2_light_flags(row);
        if ((lflags & PT_MEDIA_STATIC_LIGHT_MASK) != 0u)
            continue;
        Lt2Light l = lt2_light_record(row);
        int shape = int(l.axis.w + 0.5);
        if (shape == LT2_LIGHT_SUN)
            continue;
        float reach = l.position.w > 0.0 ? min(l.position.w, PT_MEDIA_LOCAL_MAX_RANGE) : PT_MEDIA_LOCAL_MAX_RANGE;
        Lt2LightMore m = lt2_light_more(row);
        vec3 l_pos = (shape == LT2_LIGHT_LINE) ? lt2_light_nearest(l, p_mid) : lt2_light_centre(l, m, false);
        float r_core = clamp(max(l.extent.x, 0.18), 0.18, 0.85);

        float D, h, th0, th1, s0, s1;
        if (!pt_media_equiangular_setup(ro, rd, t0, t1, l_pos, reach, r_core, D, h, th0, th1, s0, s1))
            continue;

        float t_eval = clamp(D, s0, s1);
        vec3 x_eval = ro + rd * t_eval;
        vec3 to_l = l_pos - x_eval;
        float d2 = dot(to_l, to_l);
        if (!(d2 > 1.0e-5))
            continue;
        float d = sqrt(d2);
        vec3 ldir = to_l / d;

        vec3 e_mid = lt2_light_unshadowed(l, m, l_pos, x_eval, ldir, ldir);
        if (!(pt_media_luma(e_mid) > 1.0e-4))
            continue;

        // Recover directionally-attenuated intensity and multiply by exact slice-averaged 1/(d^2+r^2).
        float d2_eff = max(d2, r_core * r_core);
        float mean_inv_d2 = pt_media_equiangular_analytic_int(h, th0, th1) / max(dt, 1.0e-4);
        float phase = pt_media_hg_phase(dot(rd, ldir), clamp(max(phase_g, 0.25), 0.0, 0.72));
        vec3 contrib = e_mid * (d2_eff * mean_inv_d2 * 0.25 * phase);
        float cl = pt_media_luma(contrib);
        if (cl > 4.0)
            contrib *= (4.0 + 2.0 * (cl - 4.0) / (cl - 4.0 + 2.0)) / cl;
        sum += max(contrib, vec3(0.0));
    }
    return sum;
}

#ifndef LT2_MEDIA_NO_RAYQUERY

// Fast hardware-opaque shadow ray for volumetric sun shafts & local-emitter media occlusion.
// Zero hit_textures / any-hit invocations -> minimal VGPR and maximum Ada/RDNA occupancy.
float pt_media_shadow_opaque(vec3 origin, vec3 dir, float t_max)
{
    if (!(t_max > 0.02))
        return 1.0;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene,
        gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT,
        PT_MEDIA_SHADOW_MASK, origin, 0.015, dir, t_max))
    {
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 1.0 : 0.0;
}

// Stratified Kulla & Fajardo (2012) equi-angular local dynamic-emitter in-scattering along
// (ro, rd, [t0, t1]) with local medium extinction sigma_eff and optional hardware shadow rays.
vec3 pt_media_eval_local_equiangular(PtMediaDesc md, vec3 ro, vec3 rd, float t0, float t1,
    float sigma_eff, float T_end, bool trace_shadow, float jitter)
{
    if (pass.lane[LT2_LANE_LIGHTS].y == 0u || !(sigma_eff > 1.0e-5) || !(t1 > t0 + 0.05))
        return vec3(0.0);

    // Probe near-ray midpoint (capped at 20 wu so long outdoor rays still catch nearby combat lights).
    float t_probe = mix(t0, min(t1, t0 + 24.0), 0.45);
    vec3 p_probe = ro + rd * t_probe;
    uvec2 range = lt2_lights_at(p_probe);
    if (range.y == 0u && t1 > t0 + 10.0)
    {
        p_probe = ro + rd * min(t0 + 4.0, t1);
        range = lt2_lights_at(p_probe);
    }
    if (range.y == 0u)
        return vec3(0.0);

    float open_lum = pt_media_luma(md.open_light);
    vec3 fog_col = md.has_planar ? md.pln_col : md.atm_col;
    vec3 base_alb = pt_media_lamp_albedo(fog_col, open_lum, md.indoor_only);
    float peak_alb = max(base_alb.r, max(base_alb.g, base_alb.b));
    vec3 combat_alb = mix(base_alb, vec3(peak_alb), 0.55);

    vec3 sum = vec3(0.0);
    uint count = min(range.y, 3u);
    float inv_span = 1.0 / max(t1 - t0, 1.0e-3);
    for (uint i = 0u; i < count; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        uint lflags = lt2_light_flags(row);
        if ((lflags & PT_MEDIA_STATIC_LIGHT_MASK) != 0u)
            continue;
        Lt2Light l = lt2_light_record(row);
        int shape = int(l.axis.w + 0.5);
        if (shape == LT2_LIGHT_SUN)
            continue;
        float reach = l.position.w > 0.0 ? min(l.position.w, PT_MEDIA_LOCAL_MAX_RANGE) : PT_MEDIA_LOCAL_MAX_RANGE;
        Lt2LightMore m = lt2_light_more(row);
        vec3 l_pos = (shape == LT2_LIGHT_LINE) ? lt2_light_nearest(l, p_probe) : lt2_light_centre(l, m, false);
        float r_core = clamp(max(l.extent.x, 0.22), 0.22, 0.85);

        float D, h, th0, th1, s0, s1;
        if (!pt_media_equiangular_setup(ro, rd, t0, t1, l_pos, reach, r_core, D, h, th0, th1, s0, s1))
            continue;

        float u = fract(jitter + 0.61803399 * float(i));
        float inv_pdf;
        float t_s = pt_media_equiangular_sample(D, h, th0, th1, u, s0, s1, inv_pdf);
        vec3 x_s = ro + rd * t_s;
        vec3 to_l = l_pos - x_s;
        float d2 = dot(to_l, to_l);
        if (!(d2 > 1.0e-4))
            continue;
        float d = sqrt(d2);
        vec3 ldir = to_l / d;

        vec3 e = lt2_light_unshadowed(l, m, l_pos, x_s, ldir, ldir);
        if (!(pt_media_luma(e) > 1.0e-4))
            continue;

        float vis = 1.0;
        if (trace_shadow)
        {
            float shadow_d = max(d - max(r_core, 0.12), 0.0);
            if (shadow_d > 0.04)
                vis = pt_media_shadow_opaque(x_s, ldir, shadow_d);
            if (!(vis > 0.0))
                continue;
        }

        // Smooth segment transmittance from ro to t_s interpolated in optical depth.
        float frac_t = clamp((t_s - t0) * inv_span, 0.0, 1.0);
        float T_s = pow(max(T_end, 1.0e-4), frac_t);
        float phase = pt_media_dual_hg(dot(rd, ldir));
        vec3 contrib = e * combat_alb * (0.25 * phase * vis * sigma_eff * T_s * inv_pdf);

        float cl = pt_media_luma(contrib);
        if (cl > 2.5)
            contrib *= (2.5 + 1.5 * (cl - 2.5) / (cl - 2.5 + 1.5)) / cl;
        sum += max(contrib, vec3(0.0));
    }
    return sum;
}

// Unified world-space participating media evaluation along ray segment (ro, rd, t_hit).
// Returns vec4(S_inscatter.rgb, T_total) so caller composites: L_out = L_surface * res.a + res.rgb.
vec4 pt_media_eval_segment(PtMediaDesc md, vec3 ro, vec3 rd, float t_hit, uint flags, float jitter)
{
    if (!(t_hit > 0.05))
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec2 cov, shares;
    float T_total, t_fog_start, t_p0, t_p1;
    bool skip_planar_above = (flags & PT_MEDIA_FLAG_NO_PLANAR_ABOVE) != 0u;
    pt_media_segment_coverage(md, ro, rd, t_hit, skip_planar_above,
        cov, shares, T_total, t_fog_start, t_p0, t_p1);

    float total_cov = 1.0 - T_total;
    if (total_cov < 1.0e-4)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec3 base_scatter = md.atm_col * shares.x + md.pln_col * shares.y;
    vec3 lit_ratio = vec3(1.0);

    if (md.indoor_only)
    {
        // Sealed indoor BSP (e.g. c20, Chill Out, a10): calm ambient floor-fog illumination
        // calibrated identically to lt2_volume_grid.comp, letting local equi-angular emitters shine.
        lit_ratio = vec3(mix(1.0, 0.32, md.lit_share));
    }
    else if (md.lit_share > 0.0)
    {
        vec3 sky_ratio = (md.sky_mean / md.open_light) * md.rayleigh_tint;
        int sun_cnt = lt2_sun_count();
        if (sun_cnt > 0 && ((flags & (PT_MEDIA_FLAG_SUN_1TAP | PT_MEDIA_FLAG_SUN_2TAP)) != 0u) &&
            total_cov > 0.004)
        {
            Lt2Light sun = lt2_sun(0);
            vec3 sun_col = max(sun.colour.rgb, vec3(0.0));
            if (pt_media_luma(sun_col) > 1.0e-5)
            {
                vec3 sdir = normalize(sun.axis.xyz);
                int taps = ((flags & PT_MEDIA_FLAG_SUN_2TAP) != 0u && t_hit > t_fog_start + 4.0) ? 2 : 1;
                float t_lo = t_fog_start;
                float t_hi = min(t_hit, t_lo + 160.0);
                float sun_vis = 0.0;
                for (int k = 0; k < taps; ++k)
                {
                    float u = (float(k) + fract(jitter + 0.61803399 * float(k))) / float(taps);
                    // Slight near-bias puts taps where transmittance T(t) is highest.
                    float t_s = mix(t_lo, t_hi, u * u * 0.35 + u * 0.65);
                    vec3 p_s = ro + rd * t_s;
                    sun_vis += pt_media_shadow_opaque(p_s, sdir, min(LT2_SUN_AIR_REACH, 512.0));
                }
                sun_vis /= float(taps);

                float mu = dot(rd, sdir);
                float phase_sun = pt_media_dual_atmo_phase(mu, md.mie_g, 0.42);

                vec3 sun_ratio = (0.25 * sun_col * phase_sun) / md.open_light;
                lit_ratio = mix(vec3(1.0), sky_ratio + sun_ratio * sun_vis, md.lit_share);
            }
            else
            {
                lit_ratio = mix(vec3(1.0), sky_ratio, md.lit_share);
            }
        }
        else
        {
            // No shadow taps requested: keep open-air fog tint cleanly.
            lit_ratio = vec3(1.0);
        }
    }

    vec3 S_out = base_scatter * max(lit_ratio, vec3(0.0));

    // Optional Kulla & Fajardo equi-angular local dynamic-emitter halos in fog.
    if ((flags & PT_MEDIA_FLAG_LOCAL_EQUI) != 0u && pass.lane[LT2_LANE_LIGHTS].y != 0u)
    {
        float t_loc0 = (md.has_planar && t_p1 > t_p0 + 0.1) ? t_p0 : t_fog_start;
        float t_loc1 = (md.has_planar && t_p1 > t_p0 + 0.1) ? min(t_p1, t_loc0 + 36.0) : min(t_hit, t_loc0 + 36.0);
        float seg_len = max(t_loc1 - t_loc0, 0.25);
        float sigma_eff = clamp(-log(max(T_total, 0.04)) / max(t_hit - t_fog_start, 1.0), 0.0, 0.12);
        if (sigma_eff > 1.0e-4 && seg_len > 0.25)
        {
            S_out += pt_media_eval_local_equiangular(md, ro, rd, t_loc0, t_loc1, sigma_eff, T_total,
                (flags & PT_MEDIA_FLAG_SHADOW_LOCAL) != 0u, fract(jitter + 0.381966));
        }
    }

    if (any(isnan(S_out)) || any(isinf(S_out)))
        S_out = vec3(0.0);
    if (isnan(T_total) || isinf(T_total))
        T_total = 1.0;

    return vec4(max(S_out, vec3(0.0)), clamp(T_total, 0.0, 1.0));
}

// Fast convenience helper for secondary bounce shaders:
// Strictly gated on hit_t >= 2.0 and active fog density > 0 (0.000 ms in clear indoor rooms).
vec4 pt_media_eval_bounce(vec3 ro, vec3 rd, float hit_t, float jitter)
{
    if (hit_t < 2.0)
        return vec4(0.0, 0.0, 0.0, 1.0);
    PtMediaDesc md;
    if (!pt_media_load(md))
        return vec4(0.0, 0.0, 0.0, 1.0);
    return pt_media_eval_segment(md, ro, rd, hit_t, PT_MEDIA_FLAG_SUN_1TAP, jitter);
}

#endif // !LT2_MEDIA_NO_RAYQUERY

#endif // LT2_PT_MEDIA_GLSL
