// LT2_SKY_ATMO_COMMON.GLSL
//
// Shared Hillaire (EGSR 2020) physical atmosphere scattering + deterministic
// raymarched volumetric cloud evaluation for Track 2:
//   - lt2_sky_atmo_transmittance.comp (256x64 RGBA16F)
//   - lt2_sky_atmo_multiscatter.comp  (32x32 RGBA16F)
//   - lt2_sky_atmo_view.comp          (256x128 RGBA16F)
//   - lt2_sky_clouds.comp             (half-res RGBA16F volumetric clouds)
//   - lt2_sky_compose.comp            (full-res layered sky composite)
//   - lt2_sky_atmo_env.comp           (1024x1024 octahedral radiance + mip env)
//   - lt2_volume_grid.comp            (directional horizon aerial perspective)

#ifndef LT2_SKY_ATMO_COMMON_GLSL
#define LT2_SKY_ATMO_COMMON_GLSL

#define SKY_ATMO_PI 3.14159265358979323846
#define SKY_ATMO_FLAG_ON       1u
#define SKY_ATMO_FLAG_CLOUDS   2u
#define SKY_ATMO_FLAG_NIGHT    4u
#define SKY_ATMO_FLAG_OVERCAST 8u
#define SKY_ATMO_FLAG_HAS_SUN  16u
#define SKY_ATMO_ARCH_TEMPERATE 0u
#define SKY_ATMO_ARCH_TROPICAL  1u
#define SKY_ATMO_ARCH_DESERT    2u
#define SKY_ATMO_ARCH_TWILIGHT  3u
#define SKY_ATMO_ARCH_ALPINE    4u
#define SKY_ATMO_ARCH_SWAMP     5u

// Host-resolved outdoor biome IDs (bits 12..15 of enabled_flags, matching xgpu_vulkan_lt_sky_atmo.h)
#define SKY_ATMO_BIOME_TEMPERATE 0u
#define SKY_ATMO_BIOME_COASTAL   1u
#define SKY_ATMO_BIOME_WOODLAND  2u
#define SKY_ATMO_BIOME_ARID      3u
#define SKY_ATMO_BIOME_ARCTIC    4u
#define SKY_ATMO_BIOME_SWAMP     5u
#define SKY_ATMO_BIOME_VOLCANIC  6u

// Planetary & atmospheric geometry (kilometers, Z-up matching Halo world space)
#define SKY_ATMO_R_PLANET    6360.0
#define SKY_ATMO_R_TOP       6460.0
#define SKY_ATMO_CAMERA_ALT  0.25

struct SkyAtmoParams
{
    uint enabled_flags;
    uint sky_gen;
    float time_sec;
    float night_factor;
    vec3 sun_dir;
    float sun_angular_radius;
    vec3 sun_color;
    float sun_power;
    vec3 ambient_tint;
    float ambient_power;
    vec3 horizon_fog_color;
    float fog_density;
    float rayleigh_scale;
    float mie_scale;
    float ozone_scale;
    float mie_g;
    float cloud_coverage;
    float cloud_density;
    float cloud_altitude;
    float cloud_thickness;
    vec3 cloud_tint;
    float wind_speed;
};

bool sky_atmo_enabled()
{
    return (lt2_buffers[LT2_BUFFER_SKY_ATMO].words[0] & SKY_ATMO_FLAG_ON) != 0u;
}

uint sky_atmo_archetype(SkyAtmoParams p)
{
    return (p.enabled_flags >> 8u) & 15u;
}

uint sky_atmo_biome(SkyAtmoParams p)
{
    uint b = (p.enabled_flags >> 12u) & 15u;
    if (b != SKY_ATMO_BIOME_TEMPERATE)
        return b;
    uint arch = sky_atmo_archetype(p);
    if (arch == SKY_ATMO_ARCH_SWAMP)
        return SKY_ATMO_BIOME_SWAMP;
    if (arch == SKY_ATMO_ARCH_ALPINE)
        return SKY_ATMO_BIOME_ARCTIC;
    if (arch == SKY_ATMO_ARCH_DESERT)
        return SKY_ATMO_BIOME_ARID;
    if (arch == SKY_ATMO_ARCH_TROPICAL)
        return SKY_ATMO_BIOME_WOODLAND;
    return SKY_ATMO_BIOME_TEMPERATE;
}

SkyAtmoParams sky_atmo_load()
{
    SkyAtmoParams p;
    p.enabled_flags      = lt2_buffers[LT2_BUFFER_SKY_ATMO].words[0];
    p.sky_gen            = lt2_buffers[LT2_BUFFER_SKY_ATMO].words[1];
    p.time_sec           = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[2]);
    p.night_factor       = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[3]);
    p.sun_dir            = vec3(
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[4]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[5]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[6]));
    p.sun_angular_radius = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[7]);
    p.sun_color          = vec3(
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[8]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[9]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[10]));
    p.sun_power          = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[11]);
    p.ambient_tint       = vec3(
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[12]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[13]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[14]));
    p.ambient_power      = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[15]);
    p.horizon_fog_color  = vec3(
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[16]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[17]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[18]));
    p.fog_density        = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[19]);
    p.rayleigh_scale     = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[20]), 0.1);
    p.mie_scale          = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[21]), 0.1);
    p.ozone_scale        = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[22]), 0.0);
    p.mie_g              = clamp(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[23]), 0.1, 0.95);
    p.cloud_coverage     = clamp(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[24]), 0.0, 0.95);
    p.cloud_density      = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[25]), 0.001);
    p.cloud_altitude     = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[26]), 0.5);
    p.cloud_thickness    = max(uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[27]), 0.5);
    p.cloud_tint         = vec3(
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[28]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[29]),
        uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[30]));
    p.wind_speed         = uintBitsToFloat(lt2_buffers[LT2_BUFFER_SKY_ATMO].words[31]);
    float sl = length(p.sun_dir);
    p.sun_dir = sl > 1.0e-5 ? (p.sun_dir / sl) : vec3(0.35, 0.25, 0.90);
    return p;
}

float sky_atmo_luma(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// ---------- Hillaire (EGSR 2020) biome-driven medium coefficients & phase functions
// Note: Hillaire Table 1 Mie absorption is 0.440e-3 km^-1 (total extinction 4.436e-3, omega ~ 0.90),
// modulated per biome for physical sea-salt/ice-crystal/mineral-dust/volcanic-ash optical properties.

void sky_atmo_medium(float alt_km, SkyAtmoParams p,
    out vec3 rayleigh_s, out float mie_s, out vec3 extinction)
{
    float h = max(alt_km, 0.0);
    uint biome = sky_atmo_biome(p);
    float day_w = 1.0 - smoothstep(0.18, 0.72, p.night_factor);

    float h_r = 8.0;
    float h_m = 1.2;
    vec3 mie_a_coeff = vec3(0.440e-3);

    if (biome == SKY_ATMO_BIOME_COASTAL)
    {
        // Tightly stratified humid marine-layer mist near sea horizon; clean sea-salt albedo (omega ~ 0.935)
        h_m = 0.72;
        mie_a_coeff = vec3(0.280e-3);
    }
    else if (biome == SKY_ATMO_BIOME_ARCTIC)
    {
        // High-altitude crisp thin Rayleigh + clean ice-crystal aerosol (omega ~ 0.943)
        h_r = mix(8.0, 7.4, day_w);
        h_m = 0.95;
        mie_a_coeff = vec3(0.240e-3);
    }
    else if (biome == SKY_ATMO_BIOME_ARID)
    {
        // Elevated sunlit canyon mineral-dust layer (slight blue absorption -> authentic golden dust scatter)
        h_m = mix(1.15, 1.85, day_w);
        mie_a_coeff = mix(vec3(0.440e-3), vec3(0.320e-3, 0.540e-3, 0.920e-3), day_w);
    }
    else if (biome == SKY_ATMO_BIOME_WOODLAND)
    {
        // Temperate humid valley mist
        h_m = 1.15;
        mie_a_coeff = vec3(0.360e-3);
    }
    else if (biome == SKY_ATMO_BIOME_SWAMP)
    {
        // Low brooding humid swamp mist
        h_m = 0.90;
        mie_a_coeff = vec3(0.820e-3);
    }
    else if (biome == SKY_ATMO_BIOME_VOLCANIC)
    {
        // Lofted smoky basalt/ash aerosol
        h_m = 1.60;
        mie_a_coeff = vec3(0.850e-3, 1.150e-3, 1.450e-3);
    }

    float d_r = exp(-h / h_r);
    float d_m = exp(-h / h_m);
    float d_o = max(0.0, 1.0 - abs(h - 25.0) * (1.0 / 15.0));

    rayleigh_s = vec3(5.802e-3, 13.558e-3, 33.1e-3) * (p.rayleigh_scale * d_r);
    mie_s = 3.996e-3 * (p.mie_scale * d_m);
    vec3 mie_a = mie_a_coeff * (p.mie_scale * d_m);
    vec3 ozone_a = vec3(0.650e-3, 1.881e-3, 0.085e-3) * (p.ozone_scale * d_o);
    extinction = rayleigh_s + vec3(mie_s) + mie_a + ozone_a;
}

// Physical spectral Mie scattering albedo per biome (neutral at night so night skies stay pure)
vec3 sky_atmo_mie_tint(SkyAtmoParams p)
{
    uint biome = sky_atmo_biome(p);
    float day_w = 1.0 - smoothstep(0.18, 0.72, p.night_factor);
    vec3 tint = vec3(1.0);
    if (biome == SKY_ATMO_BIOME_ARID)
        tint = vec3(1.13, 0.99, 0.83);
    else if (biome == SKY_ATMO_BIOME_ARCTIC)
        tint = vec3(0.95, 0.99, 1.06);
    else if (biome == SKY_ATMO_BIOME_COASTAL)
        tint = vec3(1.03, 1.01, 0.97);
    else if (biome == SKY_ATMO_BIOME_WOODLAND)
        tint = vec3(1.02, 1.01, 0.97);
    else if (biome == SKY_ATMO_BIOME_VOLCANIC)
        tint = vec3(1.12, 0.96, 0.86);
    else if (biome == SKY_ATMO_BIOME_SWAMP)
        tint = vec3(0.96, 1.02, 0.95);
    return mix(vec3(1.0), tint, day_w);
}

// Physical surface ground albedo per biome for atmospheric multiple-scattering bounce,
// cloud underside bounce, and lower-hemisphere reflection grounding.
vec3 sky_atmo_ground_albedo(SkyAtmoParams p)
{
    uint biome = sky_atmo_biome(p);
    float night_w = smoothstep(0.22, 0.78, p.night_factor);
    if (biome == SKY_ATMO_BIOME_ARCTIC)
        return mix(vec3(0.76, 0.83, 0.90), vec3(0.32, 0.38, 0.48), night_w);
    if (biome == SKY_ATMO_BIOME_ARID)
        return mix(vec3(0.48, 0.31, 0.19), vec3(0.16, 0.14, 0.18), night_w);
    if (biome == SKY_ATMO_BIOME_COASTAL)
        return mix(vec3(0.16, 0.27, 0.34), vec3(0.08, 0.12, 0.18), night_w);
    if (biome == SKY_ATMO_BIOME_WOODLAND)
        return mix(vec3(0.16, 0.25, 0.15), vec3(0.08, 0.11, 0.09), night_w);
    if (biome == SKY_ATMO_BIOME_SWAMP)
        return vec3(0.10, 0.14, 0.09);
    if (biome == SKY_ATMO_BIOME_VOLCANIC)
        return vec3(0.15, 0.11, 0.10);
    return vec3(0.22, 0.24, 0.21);
}

// Wavelength-dependent Rayleigh+Mie aerial transmittance from camera to distant clouds
vec3 sky_atmo_cloud_aerial_T(float dist_km, SkyAtmoParams p)
{
    float h_mid = 0.5 * (SKY_ATMO_CAMERA_ALT + min(p.cloud_altitude, 3.0));
    vec3 r_s, ext_mid;
    float m_s;
    sky_atmo_medium(h_mid, p, r_s, m_s, ext_mid);
    float fog_mul = 1.20 + 1.35 * clamp(p.fog_density, 0.0, 1.0);
    return exp(-ext_mid * (dist_km * fog_mul));
}

float sky_atmo_phase_rayleigh(float cos_theta)
{
    return (3.0 / (16.0 * SKY_ATMO_PI)) * (1.0 + cos_theta * cos_theta);
}

float sky_atmo_phase_mie(float cos_theta, float g)
{
    float g2 = g * g;
    float num = (1.0 - g2) * (1.0 + cos_theta * cos_theta);
    float den = (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4), 1.5);
    return (3.0 / (8.0 * SKY_ATMO_PI)) * (num / den);
}

// ---------- Exact ray-sphere intersections (planet centered at origin)

float sky_atmo_ray_sphere_nearest(vec3 ro, vec3 rd, float R)
{
    float b = dot(ro, rd);
    float c = dot(ro, ro) - R * R;
    float disc = b * b - c;
    if (disc < 0.0)
        return -1.0;
    float s = sqrt(disc);
    float t0 = -b - s;
    float t1 = -b + s;
    if (t1 < 0.0)
        return -1.0;
    return t0 >= 0.0 ? t0 : t1;
}

bool sky_atmo_ray_sphere_both(vec3 ro, vec3 rd, float R, out float t0, out float t1)
{
    float b = dot(ro, rd);
    float c = dot(ro, ro) - R * R;
    float disc = b * b - c;
    if (disc < 0.0)
    {
        t0 = -1.0;
        t1 = -1.0;
        return false;
    }
    float s = sqrt(disc);
    t0 = -b - s;
    t1 = -b + s;
    return t1 >= 0.0;
}

float sky_atmo_ray_to_top(float r, float mu)
{
    float disc = r * r * (mu * mu - 1.0) + SKY_ATMO_R_TOP * SKY_ATMO_R_TOP;
    return max(-r * mu + sqrt(max(disc, 0.0)), 0.0);
}

bool sky_atmo_hits_ground(float r, float mu)
{
    return mu < 0.0 && (r * r * (mu * mu - 1.0) + SKY_ATMO_R_PLANET * SKY_ATMO_R_PLANET) >= 0.0;
}

// ---------- Hillaire Transmittance LUT (256x64) parameterization

vec2 sky_atmo_transmittance_uv(float r, float mu)
{
    float H = sqrt(SKY_ATMO_R_TOP * SKY_ATMO_R_TOP - SKY_ATMO_R_PLANET * SKY_ATMO_R_PLANET);
    float rho = sqrt(max(r * r - SKY_ATMO_R_PLANET * SKY_ATMO_R_PLANET, 0.0));
    float d = sky_atmo_ray_to_top(r, mu);
    float d_min = SKY_ATMO_R_TOP - r;
    float d_max = rho + H;
    float u = (d - d_min) / max(d_max - d_min, 1.0e-5);
    float v = rho / H;
    return clamp(vec2(u, v), vec2(0.0), vec2(1.0));
}

void sky_atmo_uv_to_transmittance(vec2 uv, out float r, out float mu)
{
    float H = sqrt(SKY_ATMO_R_TOP * SKY_ATMO_R_TOP - SKY_ATMO_R_PLANET * SKY_ATMO_R_PLANET);
    float rho = H * uv.y;
    r = sqrt(rho * rho + SKY_ATMO_R_PLANET * SKY_ATMO_R_PLANET);
    float d_min = SKY_ATMO_R_TOP - r;
    float d_max = rho + H;
    float d = d_min + uv.x * (d_max - d_min);
    mu = d <= 1.0e-5 ? 1.0 : (H * H - rho * rho - d * d) / max(2.0 * r * d, 1.0e-5);
    mu = clamp(mu, -1.0, 1.0);
}

vec3 sky_atmo_sample_transmittance(float r, float mu)
{
    vec2 uv = sky_atmo_transmittance_uv(clamp(r, SKY_ATMO_R_PLANET, SKY_ATMO_R_TOP), clamp(mu, -1.0, 1.0));
    return max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_TRANSMITTANCE], lt2_linear), uv, 0.0).rgb, vec3(0.0));
}

vec3 sky_atmo_sample_multiscatter(float r, float mu_sun)
{
    float u = clamp(mu_sun * 0.5 + 0.5, 0.0, 1.0);
    float v = clamp((r - SKY_ATMO_R_PLANET) / (SKY_ATMO_R_TOP - SKY_ATMO_R_PLANET), 0.0, 1.0);
    return max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MULTISCATTER], lt2_linear), vec2(u, v), 0.0).rgb, vec3(0.0));
}

// ---------- Hillaire Sky-View LUT (256x128) non-linear horizon parameterization
// Uses manual azimuth-wrapped bilinear texelFetch so there is ZERO seam at phi = +-pi.

vec2 sky_atmo_view_dir_to_uv(vec3 dir)
{
    float phi = atan(dir.y, dir.x); // [-pi, pi]
    float u = fract((phi + SKY_ATMO_PI) * (0.5 / SKY_ATMO_PI));
    float lat = asin(clamp(dir.z, -1.0, 1.0)); // [-pi/2, pi/2]
    float s = sign(lat) * sqrt(abs(lat) * (2.0 / SKY_ATMO_PI));
    float v = clamp(0.5 + 0.5 * s, 0.0, 1.0);
    return vec2(u, v);
}

vec3 sky_atmo_uv_to_view_dir(vec2 uv)
{
    float phi = uv.x * (2.0 * SKY_ATMO_PI) - SKY_ATMO_PI;
    float s = 2.0 * uv.y - 1.0;
    float lat = sign(s) * s * s * (0.5 * SKY_ATMO_PI);
    float c_lat = cos(lat);
    return vec3(c_lat * cos(phi), c_lat * sin(phi), sin(lat));
}

vec3 sky_atmo_sample_view(vec3 dir)
{
    ivec2 sz = textureSize(lt2_float[LT2_IMAGE_SKY_VIEW], 0);
    if (sz.x < 8 || sz.y < 8)
        return vec3(0.0);
    vec2 uv = sky_atmo_view_dir_to_uv(normalize(dir));
    float fx = uv.x * float(sz.x) - 0.5;
    float fy = clamp(uv.y * float(sz.y) - 0.5, 0.0, float(sz.y - 1));
    int x0 = int(floor(fx));
    int y0 = int(floor(fy));
    float wx = fx - float(x0);
    float wy = fy - float(y0);
    x0 = ((x0 % sz.x) + sz.x) % sz.x;
    int x1 = (x0 + 1) % sz.x;
    int y1 = min(y0 + 1, sz.y - 1);
    vec3 c00 = texelFetch(lt2_float[LT2_IMAGE_SKY_VIEW], ivec2(x0, y0), 0).rgb;
    vec3 c10 = texelFetch(lt2_float[LT2_IMAGE_SKY_VIEW], ivec2(x1, y0), 0).rgb;
    vec3 c01 = texelFetch(lt2_float[LT2_IMAGE_SKY_VIEW], ivec2(x0, y1), 0).rgb;
    vec3 c11 = texelFetch(lt2_float[LT2_IMAGE_SKY_VIEW], ivec2(x1, y1), 0).rgb;
    return max(mix(mix(c00, c10, wx), mix(c01, c11, wx), wy), vec3(0.0));
}

// ---------- Calibrated solar irradiance & mood tint helpers

vec3 sky_atmo_effective_sun_color(SkyAtmoParams p)
{
    vec3 sc = max(p.sun_color, vec3(0.0));
    float smax = max(sc.r, max(sc.g, sc.b));
    vec3 chroma = smax > 1.0e-4 ? (sc / smax) : vec3(1.0, 0.96, 0.90);
    // Real exo-atmospheric sunlight is nearly white; keep subtle Halo mood tinting
    // while letting Hillaire Rayleigh/Mie/Ozone do the physical spectral shaping.
    return mix(vec3(1.0, 0.985, 0.96), chroma, 0.42);
}

float sky_atmo_sun_exposure(SkyAtmoParams p)
{
    // Calibrated for rich, photographic cerulean-azure Rayleigh sky so sunlit ivory cumulus
    // clouds pop with crisp contrast instead of washing into pale baby-blue.
    float day_e = mix(11.4, 8.8, clamp(p.fog_density * 0.6, 0.0, 1.0));
    float amb_boost = clamp(sqrt(max(p.ambient_power, 0.02)) * 1.08, 0.55, 1.35);
    float e = day_e * mix(1.0, amb_boost, 0.30);
    if ((p.enabled_flags & SKY_ATMO_FLAG_OVERCAST) != 0u)
        e *= 0.62;
    // Smoothly attenuate primary solar scattering into twilight & deep starlit night
    float day_weight = mix(1.0, 0.006, smoothstep(0.08, 0.82, p.night_factor));
    return e * day_weight;
}

// ---------- Halo celestial / scenery layer gamma decode (transmittance alpha = T_bg)

void sky_atmo_decode_layer(vec4 raw, out vec3 alpha_lin, out vec3 add_lin, out float cov)
{
    float t_bg = clamp(raw.a, 0.0, 1.0);
    cov = clamp(1.0 - t_bg, 0.0, 1.0);
    vec3 rgb = max(raw.rgb, vec3(0.0));
    vec3 alpha_part = min(rgb, vec3(cov));
    vec3 add_part = max(rgb - alpha_part, vec3(0.0));
    alpha_lin = cov > 1.0e-4 ? (pow(clamp(alpha_part / cov, 0.0, 1.0), vec3(2.2)) * cov) : vec3(0.0);
    add_lin = pow(add_part, vec3(2.2));
}

// ---------- Deterministic smooth 3D Perlin-Worley procedural volumetric clouds
// Zero spatial IGN dithering so DLSS-RR / ReBLUR see 100% shimmer-free clouds.

float sky_cloud_hash31(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.x + p.y) * p.z);
}

float sky_cloud_remap(float v, float lo, float hi)
{
    return clamp((v - lo) / max(hi - lo, 1.0e-4), 0.0, 1.0);
}

// Seamless hardware-trilinear 3D lookup into the pre-baked 64^3 Nubis cloud noise atlas
// (512x512 RGBA8 = 8x8 tiles of 64x64 with 62x62 active periodic grid + 1-texel wrap gutter).
// 2 hardware bilinear texture fetches replace ~108 triple-nested 3x3x3 Worley loops!
vec4 sky_cloud_sample_3d(vec3 uvw)
{
    vec3 w = fract(uvw);
    float zf = w.z * 64.0;
    float z0 = floor(zf);
    float z1 = mod(z0 + 1.0, 64.0);
    float fz = zf - z0;

    // 62x62 active interior + 1-texel periodic border inside each 64x64 tile -> [1/64, 63/64]
    vec2 tile_uv = (w.xy * 62.0 + 1.0) * (1.0 / 64.0);

    vec2 t0 = vec2(mod(z0, 8.0), floor(z0 * 0.125));
    vec2 t1 = vec2(mod(z1, 8.0), floor(z1 * 0.125));
    vec2 uv0 = (t0 + tile_uv) * 0.125;
    vec2 uv1 = (t1 + tile_uv) * 0.125;

    vec4 s0 = textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_CLOUD_NOISE], lt2_linear), uv0, 0.0);
    vec4 s1 = textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_CLOUD_NOISE], lt2_linear), uv1, 0.0);
    return mix(s0, s1, fz);
}

// Fast 1-fetch 2D slice lookup into the pre-baked atlas (for macro weather & high-alt cirrus)
vec4 sky_cloud_sample_2d(vec2 uv, float slice_idx)
{
    vec2 w = fract(uv);
    vec2 tile_uv = (w * 62.0 + 1.0) * (1.0 / 64.0);
    vec2 t = vec2(mod(slice_idx, 8.0), floor(slice_idx * 0.125));
    return textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_CLOUD_NOISE], lt2_linear), (t + tile_uv) * 0.125, 0.0);
}

// Fast LUT-backed Nubis volumetric cloud density with per-sky Halo archetypes:
//   TROPICAL (b30/a30) : sweeping anisotropic stratocumulus streaks + dramatic clearings
//   DESERT (bloodgulch): high, dry, wispy desert altocumulus & windswept streaks
//   TWILIGHT (a50)     : flat brooding backlit dusk stratocumulus silhouettes
//   ALPINE (b40/c40)   : delicate high translucent frost-wisps
//   SWAMP (c20)        : dense brooding low mist ceiling
//   TEMPERATE (default): sculpted Nubis cumulus billows
float sky_cloud_density_at(vec3 pos_km, SkyAtmoParams p, bool detail, out float out_h_frac)
{
    float alt = length(pos_km) - SKY_ATMO_R_PLANET;
    float h_frac = (alt - p.cloud_altitude) / p.cloud_thickness;
    out_h_frac = clamp(h_frac, 0.0, 1.0);
    if (h_frac <= 0.0 || h_frac >= 1.0)
        return 0.0;

    uint arch = sky_atmo_archetype(p);
    // Gentle prevailing trade-wind drift + altitude wind shear for tilted cloud tops
    vec2 wind = vec2(0.84, 0.54) * (p.time_sec * p.wind_speed);
    vec2 shear = vec2(0.34, 0.22) * (h_frac * p.cloud_thickness);
    vec2 xy_km = pos_km.xy + wind * 7.5 + shear;

    // Rotate into wind-aligned frame & apply archetype-specific anisotropic stretching
    vec2 flow = vec2(xy_km.x * 0.84 + xy_km.y * 0.54, -xy_km.x * 0.54 + xy_km.y * 0.84);
    vec2 stretch = vec2(1.0, 1.0);
    float macro_scale = 0.020;
    float shape_scale = 0.072;
    float detail_scale = 0.25;
    float flat_top = 0.0;
    float clearing_contrast = 1.25;
    if (arch == SKY_ATMO_ARCH_TROPICAL)
    {
        // Sweeping tropical Pacific stratocumulus bands with crisp wide blue clearings
        stretch = vec2(0.58, 1.22);
        macro_scale = 0.024;
        shape_scale = 0.088;
        detail_scale = 0.30;
        flat_top = 0.22;
        clearing_contrast = 1.55;
    }
    else if (arch == SKY_ATMO_ARCH_DESERT)
    {
        // Dry, high, stretched desert altocumulus bands — never puffy humid ocean cumulus
        stretch = vec2(0.45, 1.35);
        macro_scale = 0.022;
        shape_scale = 0.095;
        detail_scale = 0.34;
        flat_top = 0.45;
        clearing_contrast = 1.65;
    }
    else if (arch == SKY_ATMO_ARCH_TWILIGHT)
    {
        // Flat moody backlit dusk stratocumulus layers
        stretch = vec2(0.55, 1.18);
        macro_scale = 0.020;
        shape_scale = 0.080;
        detail_scale = 0.26;
        flat_top = 0.48;
        clearing_contrast = 1.42;
    }
    else if (arch == SKY_ATMO_ARCH_ALPINE)
    {
        // Thin, high, icy frost-wisps
        stretch = vec2(0.48, 1.25);
        macro_scale = 0.025;
        shape_scale = 0.105;
        detail_scale = 0.32;
        flat_top = 0.58;
        clearing_contrast = 1.50;
    }
    else if (arch == SKY_ATMO_ARCH_SWAMP)
    {
        stretch = vec2(0.85, 1.05);
        macro_scale = 0.016;
        shape_scale = 0.062;
        detail_scale = 0.20;
        flat_top = 0.35;
        clearing_contrast = 0.90;
    }

    vec2 axy = flow * stretch;

    // Macro weather fronts & dramatic cloud streets (2 hardware 2D fetches)
    vec4 w_coarse = sky_cloud_sample_2d(axy * macro_scale + vec2(0.27, 0.61), 9.0);
    vec2 w_warp = (w_coarse.gb - 0.5) * 3.4;
    vec4 w_fine = sky_cloud_sample_2d((axy + w_warp) * (macro_scale * 1.45) + vec2(0.53, 0.17), 27.0);
    float weather = w_coarse.g * 0.54 + w_fine.g * 0.30 + w_fine.r * 0.16;
    float cloud_type = clamp((w_coarse.g * 0.62 + w_fine.g * 0.38) * 1.45 - 0.15, 0.0, 1.0);
    cloud_type *= (1.0 - flat_top);

    // High-contrast broken coverage with wide clearings so sky & Halo Ring breathe
    float local_cov = clamp(p.cloud_coverage + (weather - 0.52) * clearing_contrast, 0.0, 1.0);
    if (local_cov < 0.09)
        return 0.0;

    // Vertical profile: flat crisp base, archetype-driven top silhouette
    float h_bottom = smoothstep(0.0, 0.12, h_frac);
    float h_top_end = mix(0.42, 0.96, cloud_type);
    float h_top = smoothstep(h_top_end, h_top_end * 0.42, h_frac);
    float height_grad = h_bottom * h_top;
    if (height_grad <= 1.0e-4)
        return 0.0;

    // 1 hardware trilinear 3D lookup -> exact 4-octave Perlin-Worley cumulus base shape (R)
    vec3 q_uvw = vec3(axy * shape_scale, h_frac * 0.46 + 0.19);
    vec4 base_tex = sky_cloud_sample_3d(q_uvw);
    float base_shape = base_tex.r * height_grad;

    float threshold = 1.0 - local_cov;
    float dens = sky_cloud_remap(base_shape, threshold * 0.86, 1.0);
    if (dens <= 1.0e-4)
        return 0.0;

    // High-frequency curly Worley billow erosion (1 extra 3D lookup, 5 combined octaves!)
    if (detail)
    {
        vec3 curl = vec3(base_tex.b - 0.5, base_tex.a - 0.5, 0.0) * (0.095 * (1.0 - 0.55 * h_frac));
        vec3 eq_uvw = vec3(axy * detail_scale, h_frac * 0.98) + curl;
        vec4 det_tex = sky_cloud_sample_3d(eq_uvw);
        float hf = base_tex.b * 0.30 + det_tex.b * 0.40 + det_tex.a * 0.30;
        // Nubis height-dependent billow inversion: torn wispy bases, crisp cauliflower upper lobes
        float erode_mod = mix(hf, 1.0 - hf, clamp(h_frac * 4.2, 0.0, 1.0));
        erode_mod = pow(clamp(erode_mod, 0.0, 1.0), 0.78);
        float erode_amt = mix(0.62, 0.22, dens) * mix(0.85, 1.20, h_frac);
        if (arch == SKY_ATMO_ARCH_DESERT || arch == SKY_ATMO_ARCH_ALPINE)
            erode_amt *= 1.18;
        dens = sky_cloud_remap(dens - erode_mod * erode_amt, 0.0, 1.0);
        dens = pow(clamp(dens, 0.0, 1.0), 0.76);
    }

    // Crisp vertical density ramp
    dens *= smoothstep(0.0, 0.14, h_frac) * 1.60;
    return max(dens, 0.0) * p.cloud_density;
}

float sky_cloud_hg(float cos_theta, float g)
{
    float g2 = g * g;
    return (1.0 / (4.0 * SKY_ATMO_PI)) * (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4), 1.5);
}

// Dual-lobe Henyey-Greenstein + crisp silver-lining + Wrenninge multi-scattering + Beer-Powder
float sky_cloud_multi_scatter(float tau_sun, float cos_theta)
{
    // Sharp forward Mie silver-lining peak around the sun + soft back-scatter halo,
    // softly capped so looking directly into sun-lit clouds produces a crisp golden/silver
    // rim lining without bloom flood.
    float inv_4pi = 1.0 / (4.0 * SKY_ATMO_PI);
    float p_silver = min(sky_cloud_hg(cos_theta, 0.84), 2.15 * inv_4pi);
    float p_fwd0 = min(sky_cloud_hg(cos_theta, 0.70), 1.45 * inv_4pi);
    float p_bck0 = sky_cloud_hg(cos_theta, -0.28);
    float ph0 = mix(max(p_fwd0, p_silver * 0.78), p_bck0, 0.24);

    float p_fwd1 = sky_cloud_hg(cos_theta, 0.36);
    float p_bck1 = sky_cloud_hg(cos_theta, -0.10);
    float ph1 = mix(p_fwd1, p_bck1, 0.28);

    float ms = exp(-tau_sun) * ph0 +
               0.40 * exp(-tau_sun * 0.25) * ph1 +
               0.15 * exp(-tau_sun * 0.065) * inv_4pi;
    ms = min(ms, 3.10 * inv_4pi);

    // Schneider Beer-Powder dark-crevice sculpting gives dramatic 3D billow volume away from sun
    float powder = 1.0 - 0.72 * exp(-tau_sun * 2.4);
    float sun_fac = clamp(cos_theta * 0.5 + 0.5, 0.0, 1.0);
    return ms * mix(powder, 1.0, sun_fac * 0.76);
}

// High-altitude windswept fibrous cirrus layer (~9.2 km, 2 hardware 2D atlas fetches)
vec4 sky_atmo_eval_cirrus(vec3 view_dir, SkyAtmoParams p, vec3 sun_L, float cos_theta)
{
    if (view_dir.z <= 0.05 || (p.enabled_flags & SKY_ATMO_FLAG_OVERCAST) != 0u)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec3 cam_pos = vec3(0.0, 0.0, SKY_ATMO_R_PLANET + SKY_ATMO_CAMERA_ALT);
    float t_cir = sky_atmo_ray_sphere_nearest(cam_pos, view_dir, SKY_ATMO_R_PLANET + 9.2);
    if (t_cir <= 0.0 || t_cir > 95.0)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec2 cxy = (cam_pos + view_dir * t_cir).xy + vec2(0.84, 0.54) * (p.time_sec * p.wind_speed * 14.0);
    vec2 jet = vec2(cxy.x * 0.84 + cxy.y * 0.54, -cxy.x * 0.54 + cxy.y * 0.84);
    vec4 cw = sky_cloud_sample_2d(jet * vec2(0.012, 0.042), 17.0);
    vec2 jw = jet + (cw.gb - 0.5) * 4.5;
    vec4 cs0 = sky_cloud_sample_2d(jw * vec2(0.016, 0.085), 31.0);
    vec4 cs1 = sky_cloud_sample_2d(jw * vec2(0.055, 0.28) + vec2(0.37, 0.13), 47.0);
    float streak = cs0.g * 0.46 + cs0.a * 0.28 + cs1.a * 0.26;
    float mask = smoothstep(0.56, 0.82, streak) * smoothstep(0.055, 0.22, view_dir.z);
    float alpha = mask * mix(0.32, 0.10, p.night_factor);
    if (alpha <= 1.0e-4)
        return vec4(0.0, 0.0, 0.0, 1.0);

    float phase = mix(sky_cloud_hg(cos_theta, 0.62), 1.0 / (4.0 * SKY_ATMO_PI), 0.45);
    vec3 cir_col = (sun_L * (2.6 * phase) + sky_atmo_sample_view(vec3(0.0, 0.0, 1.0)) * 0.45) * p.cloud_tint;
    float aerial = exp(-t_cir * 0.012);
    return vec4(cir_col * (alpha * aerial), 1.0 - alpha * aerial);
}

// Adaptive volumetric cloud raymarch along world `view_dir` with blue-noise start jitter.
// Coarse empty-space skipping + fine high-detail Perlin-Worley cauliflower steps inside clouds.
// Returns vec4(in_scattered_radiance.rgb, cloud_transmittance).
vec4 sky_atmo_eval_clouds_jitter(vec3 view_dir, SkyAtmoParams p, int num_steps, int shadow_steps, float jitter_01)
{
    if ((p.enabled_flags & SKY_ATMO_FLAG_CLOUDS) == 0u || p.cloud_coverage <= 0.01)
        return vec4(0.0, 0.0, 0.0, 1.0);

    uint arch = sky_atmo_archetype(p);
    // Clouds occupy upward sky hemisphere; dissolve smoothly into biome horizon haze
    float horizon_mask = smoothstep(0.012, 0.105, view_dir.z);
    if (horizon_mask <= 1.0e-4)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec3 cam_pos = vec3(0.0, 0.0, SKY_ATMO_R_PLANET + SKY_ATMO_CAMERA_ALT);
    float r_bot = SKY_ATMO_R_PLANET + p.cloud_altitude;
    float r_top = r_bot + p.cloud_thickness;

    float t_enter = sky_atmo_ray_sphere_nearest(cam_pos, view_dir, r_bot);
    float t_exit = sky_atmo_ray_sphere_nearest(cam_pos, view_dir, r_top);
    if (t_enter < 0.0 || t_exit <= t_enter)
        return vec4(0.0, 0.0, 0.0, 1.0);

    float t_max = min(t_exit, 38.0);
    if (t_max <= t_enter + 0.05)
        return vec4(0.0, 0.0, 0.0, 1.0);

    // Pre-sample zenith & horizon physical sky + biome ground bounce for rich cloud shading
    vec3 sky_zenith = sky_atmo_sample_view(vec3(0.0, 0.0, 1.0));
    vec3 sky_horiz = sky_atmo_sample_view(normalize(vec3(view_dir.x, view_dir.y, 0.07)));
    vec3 ground_albedo = sky_atmo_ground_albedo(p);
    vec3 sun_dir = p.sun_dir;
    bool has_sun = (p.enabled_flags & SKY_ATMO_FLAG_HAS_SUN) != 0u;
    float sun_elev = sun_dir.z;

    // Calibrated photographic sunlight: gleams crisp sunlit ivory/gold on cloud tops while letting
    // shadowed undersides carry cool Rayleigh sky + subtle biome ground-albedo bounce.
    vec3 T_sun_cloud = sky_atmo_sample_transmittance(r_bot + 0.55 * p.cloud_thickness, max(sun_elev, -0.05));
    float sun_above = smoothstep(-0.06, 0.12, sun_elev);
    vec3 sun_L = vec3(0.0);
    if (has_sun)
    {
        float direct_scale = mix(1.70, 0.045, smoothstep(0.10, 0.82, p.night_factor));
        if ((p.enabled_flags & SKY_ATMO_FLAG_OVERCAST) != 0u)
            direct_scale *= 0.52;
        sun_L = sky_atmo_effective_sun_color(p) * T_sun_cloud * (direct_scale * sun_above);
    }
    vec3 ground_bounce_L = ground_albedo * (sun_L * (0.16 * max(sun_elev, 0.0)) + sky_zenith * 0.22);

    float cos_theta = dot(view_dir, sun_dir);
    vec3 L_accum = vec3(0.0);
    float T_accum = 1.0;
    float dist_weight_sum = 0.0;
    float dist_weighted = 0.0;

    float span = t_max - t_enter;
    float fine_dt = span / float(max(num_steps, 8));
    float coarse_dt = fine_dt * 2.0;
    float t = t_enter + clamp(jitter_01, 0.05, 0.95) * fine_dt;
    bool in_cloud = false;
    int zero_streak = 0;

    // Adaptive march: coarse skip in clear sky, fine sculpted detail inside clouds
    int max_iters = num_steps + (num_steps / 2);
    for (int i = 0; i < max_iters && t < t_max; i++)
    {
        float dt = in_cloud ? fine_dt : coarse_dt;
        if (t + 0.5 * dt > t_max)
            dt = max(t_max - t + 0.5 * fine_dt, 0.02);

        vec3 pos = cam_pos + view_dir * t;
        float h_frac;
        float sigma_t = sky_cloud_density_at(pos, p, in_cloud, h_frac);

        if (!in_cloud)
        {
            if (sigma_t > 1.0e-4)
            {
                // Entered a cloud bank: step back half a coarse stride and switch to fine detail
                in_cloud = true;
                zero_streak = 0;
                t = max(t - 0.5 * coarse_dt, t_enter + 0.15 * fine_dt);
                continue;
            }
            t += coarse_dt;
            continue;
        }

        if (sigma_t <= 1.0e-5)
        {
            zero_streak++;
            if (zero_streak >= 2)
                in_cloud = false;
            t += fine_dt;
            continue;
        }
        zero_streak = 0;

        // Exponential sun shadow march through cloud volume for deep sculptural self-shadowing
        float tau_sun = 0.0;
        if (has_sun && sun_above > 0.001)
        {
            float s_step = 0.14;
            float s_dist = 0.07;
            for (int si = 0; si < shadow_steps; si++)
            {
                float sh_frac;
                float sd = sky_cloud_density_at(pos + sun_dir * s_dist, p, false, sh_frac);
                tau_sun += sd * s_step;
                s_dist += s_step;
                s_step *= 1.72;
            }
            tau_sun *= mix(2.85, 2.25, clamp(sun_elev * 2.0, 0.0, 1.0));
        }

        // Direct sunlight (Wrenninge multi-scatter + silver-lining + Beer-Powder) + sky/ground ambient
        vec3 direct_s = sun_L * (4.0 * SKY_ATMO_PI * sky_cloud_multi_scatter(tau_sun, cos_theta));
        float amb_height = mix(0.18, 0.88, pow(h_frac, 1.12));
        float amb_occ = mix(0.32, 1.0, exp(-tau_sun * 0.72));
        vec3 amb_col = mix(sky_zenith * 0.34 + sky_horiz * 0.16, sky_zenith * 0.76 + sky_horiz * 0.22, h_frac);
        vec3 ambient_s = amb_col * (amb_height * amb_occ) + ground_bounce_L * ((1.0 - h_frac) * amb_occ);

        // Alien dusk backlit violet-magenta rim glow on lower cloud edges (fades out into deep night)
        vec3 twilight_rim = vec3(0.0);
        if (arch == SKY_ATMO_ARCH_TWILIGHT && p.night_factor < 0.82)
        {
            float dusk_w = 1.0 - smoothstep(0.50, 0.82, p.night_factor);
            float rim_edge = exp(-tau_sun * 1.4) * (1.0 - h_frac) * smoothstep(0.55, 0.05, view_dir.z);
            twilight_rim = sky_horiz * vec3(1.35, 0.78, 1.25) * (rim_edge * 0.45 * dusk_w);
        }

        vec3 step_L = (direct_s + ambient_s) * p.cloud_tint + twilight_rim;
        // High-contrast photographic shoulder preserves crisp sunlit silver/gold rims without bloom blowout
        float sl_step = sky_atmo_luma(step_L);
        if (sl_step > 1.55)
            step_L *= (1.55 + (sl_step - 1.55) / (1.0 + (sl_step - 1.55) * 0.95)) / sl_step;

        float step_T = exp(-sigma_t * dt * 3.40);
        float contrib = T_accum * (1.0 - step_T);
        L_accum += contrib * step_L;
        dist_weighted += contrib * t;
        dist_weight_sum += contrib;
        T_accum *= step_T;
        if (T_accum < 0.018)
        {
            T_accum = 0.0;
            break;
        }
        t += fine_dt;
    }

    if (dist_weight_sum > 1.0e-5)
    {
        float avg_t = dist_weighted / dist_weight_sum;
        vec3 aerial_T = sky_atmo_cloud_aerial_T(avg_t, p);
        float cloud_cov = (1.0 - T_accum) * horizon_mask;
        vec3 sky_bg = sky_atmo_sample_view(view_dir);
        L_accum = mix(sky_bg * cloud_cov, L_accum * horizon_mask, aerial_T);
        T_accum = 1.0 - cloud_cov;
    }
    else
    {
        L_accum = vec3(0.0);
        T_accum = 1.0;
    }

    // Composite delicate high-altitude windswept cirrus behind the main cloud deck
    if (T_accum > 0.02 && num_steps >= 20 && arch != SKY_ATMO_ARCH_SWAMP)
    {
        vec4 cir = sky_atmo_eval_cirrus(view_dir, p, sun_L, cos_theta);
        if (arch == SKY_ATMO_ARCH_DESERT)
        {
            // Desert skies (Blood Gulch) feature crisp high-altitude windswept cirrus streaks
            float ca = clamp((1.0 - cir.a) * 1.45, 0.0, 0.72);
            cir = vec4(cir.rgb * 1.45, 1.0 - ca);
        }
        L_accum += T_accum * cir.rgb;
        T_accum *= cir.a;
    }

    return vec4(max(L_accum, vec3(0.0)), clamp(T_accum, 0.0, 1.0));
}

vec4 sky_atmo_eval_clouds(vec3 view_dir, SkyAtmoParams p, int num_steps, int shadow_steps)
{
    return sky_atmo_eval_clouds_jitter(view_dir, p, num_steps, shadow_steps, 0.5);
}

#endif
