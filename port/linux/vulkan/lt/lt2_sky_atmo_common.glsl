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

// ---------- Hillaire (EGSR 2020) medium coefficients & phase functions

void sky_atmo_medium(float alt_km, SkyAtmoParams p,
    out vec3 rayleigh_s, out float mie_s, out vec3 extinction)
{
    float h = max(alt_km, 0.0);
    float d_r = exp(-h * (1.0 / 8.0));
    float d_m = exp(-h * (1.0 / 1.2));
    float d_o = max(0.0, 1.0 - abs(h - 25.0) * (1.0 / 15.0));

    rayleigh_s = vec3(5.802e-3, 13.558e-3, 33.1e-3) * (p.rayleigh_scale * d_r);
    mie_s = 3.996e-3 * (p.mie_scale * d_m);
    float mie_a = 4.40e-3 * (p.mie_scale * d_m);
    vec3 ozone_a = vec3(0.650e-3, 1.881e-3, 0.085e-3) * (p.ozone_scale * d_o);
    extinction = rayleigh_s + vec3(mie_s + mie_a) + ozone_a;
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
    // Smoothly attenuate primary solar scattering into twilight & starlit night
    float day_weight = mix(1.0, 0.06, smoothstep(0.0, 1.0, p.night_factor));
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

vec3 sky_cloud_hash33(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float sky_cloud_noise3(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

    float n000 = sky_cloud_hash31(i + vec3(0.0, 0.0, 0.0));
    float n100 = sky_cloud_hash31(i + vec3(1.0, 0.0, 0.0));
    float n010 = sky_cloud_hash31(i + vec3(0.0, 1.0, 0.0));
    float n110 = sky_cloud_hash31(i + vec3(1.0, 1.0, 0.0));
    float n001 = sky_cloud_hash31(i + vec3(0.0, 0.0, 1.0));
    float n101 = sky_cloud_hash31(i + vec3(1.0, 0.0, 1.0));
    float n011 = sky_cloud_hash31(i + vec3(0.0, 1.0, 1.0));
    float n111 = sky_cloud_hash31(i + vec3(1.0, 1.0, 1.0));

    float nx00 = mix(n000, n100, u.x);
    float nx10 = mix(n010, n110, u.x);
    float nx01 = mix(n001, n101, u.x);
    float nx11 = mix(n011, n111, u.x);
    return mix(mix(nx00, nx10, u.y), mix(nx01, nx11, u.y), u.z);
}

// Smooth cellular billow (1 - Worley distance): produces rounded cumulus lobes
float sky_cloud_worley3(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    float min_d2 = 4.0;
    for (int z = -1; z <= 1; z++)
    {
        for (int y = -1; y <= 1; y++)
        {
            for (int x = -1; x <= 1; x++)
            {
                vec3 cell = vec3(float(x), float(y), float(z));
                vec3 rnd = sky_cloud_hash33(i + cell);
                vec3 d = cell + rnd - f;
                min_d2 = min(min_d2, dot(d, d));
            }
        }
    }
    return clamp(1.0 - sqrt(min_d2) * 0.85, 0.0, 1.0);
}

float sky_cloud_fbm3(vec3 p)
{
    float v = 0.0;
    float a = 0.5;
    v += a * sky_cloud_noise3(p); p = p * 2.03 + vec3(17.1, 31.7, 11.3); a *= 0.5;
    v += a * sky_cloud_noise3(p); p = p * 2.02 + vec3(9.4, 23.2, 41.8); a *= 0.5;
    v += a * sky_cloud_noise3(p); p = p * 2.01 + vec3(29.3, 7.9, 19.6); a *= 0.5;
    v += a * sky_cloud_noise3(p);
    return v;
}

float sky_cloud_remap(float v, float lo, float hi)
{
    return clamp((v - lo) / max(hi - lo, 1.0e-4), 0.0, 1.0);
}

// Multi-octave 3D inverted Worley cellular FBM (Nubis puffed cauliflower billow lobes)
float sky_cloud_worley_fbm(vec3 p)
{
    float w0 = sky_cloud_worley3(p);
    float w1 = sky_cloud_worley3(p * 2.07 + vec3(3.1, 7.4, 1.9));
    return w0 * 0.68 + w1 * 0.32;
}

// Fast coarse envelope check (used for adaptive empty-space skipping & sun shadow march)
float sky_cloud_density_at(vec3 pos_km, SkyAtmoParams p, bool detail, out float out_h_frac)
{
    float alt = length(pos_km) - SKY_ATMO_R_PLANET;
    float h_frac = (alt - p.cloud_altitude) / p.cloud_thickness;
    out_h_frac = clamp(h_frac, 0.0, 1.0);
    if (h_frac <= 0.0 || h_frac >= 1.0)
        return 0.0;

    // Gentle prevailing trade-wind drift + altitude wind shear for tilted cumulus tops
    vec2 wind = vec2(0.84, 0.54) * (p.time_sec * p.wind_speed);
    vec2 shear = vec2(0.32, 0.21) * (h_frac * p.cloud_thickness);
    vec2 xy_km = pos_km.xy + wind * 7.5 + shear;

    // Domain-warped macro weather fronts: sweeping broken cloud streets & wide blue clearings
    vec2 w_warp = vec2(
        sky_cloud_noise3(vec3(xy_km * 0.034 + vec2(1.7, 8.3), 0.5)) - 0.5,
        sky_cloud_noise3(vec3(xy_km * 0.034 + vec2(14.1, 2.9), 2.3)) - 0.5) * 4.2;
    vec2 wxy = xy_km + w_warp;
    float w0 = sky_cloud_noise3(vec3(wxy * 0.036 + vec2(3.7, 11.2), 1.5));
    float w1 = sky_cloud_noise3(vec3(wxy * 0.088 + vec2(19.3, 5.1), 4.2));
    float w2 = sky_cloud_noise3(vec3(wxy * 0.195 + vec2(7.1, 23.4), 7.8));
    float weather = w0 * 0.52 + w1 * 0.32 + w2 * 0.16;
    float cloud_type = clamp((w0 * 0.6 + w1 * 0.4) * 1.45 - 0.15, 0.0, 1.0);

    // High-contrast broken coverage with organic ragged banks
    float local_cov = clamp(p.cloud_coverage + (weather - 0.50) * 1.15, 0.0, 1.0);
    if (local_cov < 0.08)
        return 0.0;

    // Cumulus vertical profile: flat crisp base, towering sculpted domes
    float h_bottom = smoothstep(0.0, 0.11, h_frac);
    float h_top_end = mix(0.46, 0.98, cloud_type);
    float h_top = smoothstep(h_top_end, h_top_end * 0.44, h_frac);
    float height_grad = h_bottom * h_top;
    if (height_grad <= 1.0e-4)
        return 0.0;

    // Nubis Perlin-Worley cauliflower base shape (overlapping puffed domes, zero smooth eggs)
    vec3 q = vec3(xy_km * 0.22, h_frac * 1.40 + 0.4);
    float fbm = sky_cloud_fbm3(q);
    float w_base = sky_cloud_worley_fbm(q * 1.35 + vec3(2.1, 5.4, 0.7));
    float pw = sky_cloud_remap(fbm, -(1.0 - w_base) * 0.62, 1.0);
    float base_shape = pw * height_grad;

    float threshold = 1.0 - local_cov;
    float dens = sky_cloud_remap(base_shape, threshold * 0.86, 1.0);
    if (dens <= 1.0e-4)
        return 0.0;

    // High-frequency curly Worley billow erosion (down to ~75-160 m cauliflower tufts)
    // carves razor-crisp sunlit cumulus domes & wispy wind-torn edges instead of blurry blobs.
    if (detail)
    {
        vec3 curl = vec3(
            sky_cloud_noise3(q * 2.1 + vec3(4.3, 1.7, 9.1)) - 0.5,
            sky_cloud_noise3(q * 2.1 + vec3(11.2, 8.4, 3.6)) - 0.5,
            0.0) * (0.42 * (1.0 - 0.55 * h_frac));
        vec3 eq = vec3(xy_km * 1.15, h_frac * 3.0) + curl;
        float hf_w = sky_cloud_worley_fbm(eq);
        float hf_n1 = sky_cloud_noise3(eq * 2.45 + vec3(7.3, 13.1, 5.9));
        float hf_n2 = sky_cloud_noise3(eq * 5.60 + vec3(19.7, 3.4, 11.2));
        float hf_n3 = sky_cloud_noise3(eq * 11.8 + vec3(2.9, 17.6, 6.1));
        float hf = hf_w * 0.52 + hf_n1 * 0.24 + hf_n2 * 0.15 + hf_n3 * 0.09;
        // Nubis height-dependent billow inversion: torn wispy bases, crisp cauliflower upper lobes
        float erode_mod = mix(hf, 1.0 - hf, clamp(h_frac * 4.5, 0.0, 1.0));
        erode_mod = pow(clamp(erode_mod, 0.0, 1.0), 0.80);
        float erode_amt = mix(0.60, 0.22, dens) * mix(0.85, 1.18, h_frac);
        dens = sky_cloud_remap(dens - erode_mod * erode_amt, 0.0, 1.0);
        // Steep core-to-edge optical transition gives sharp photographic cotton silhouettes
        dens = pow(clamp(dens, 0.0, 1.0), 0.78);
    }

    // Crisp vertical density ramp
    dens *= smoothstep(0.0, 0.14, h_frac) * 1.55;
    return max(dens, 0.0) * p.cloud_density;
}

float sky_cloud_hg(float cos_theta, float g)
{
    float g2 = g * g;
    return (1.0 / (4.0 * SKY_ATMO_PI)) * (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4), 1.5);
}

// Dual-lobe Henyey-Greenstein + Wrenninge multi-scattering + Schneider Beer-Powder sculpting
float sky_cloud_multi_scatter(float tau_sun, float cos_theta)
{
    float p_fwd0 = sky_cloud_hg(cos_theta, 0.78);
    float p_bck0 = sky_cloud_hg(cos_theta, -0.26);
    float ph0 = mix(p_fwd0, p_bck0, 0.26);

    float p_fwd1 = sky_cloud_hg(cos_theta, 0.34);
    float p_bck1 = sky_cloud_hg(cos_theta, -0.10);
    float ph1 = mix(p_fwd1, p_bck1, 0.32);

    float iso = 1.0 / (4.0 * SKY_ATMO_PI);
    float ms = exp(-tau_sun) * ph0 +
               0.38 * exp(-tau_sun * 0.26) * ph1 +
               0.14 * exp(-tau_sun * 0.07) * iso;

    // Schneider Beer-Powder dark-crevice sculpting gives dramatic 3D billow volume away from sun
    float powder = 1.0 - 0.68 * exp(-tau_sun * 2.3);
    float sun_fac = clamp(cos_theta * 0.5 + 0.5, 0.0, 1.0);
    return ms * mix(powder, 1.0, sun_fac * 0.80);
}

// High-altitude windswept fibrous cirrus layer (~9.2 km, 1 analytic ray-sphere intersection)
vec4 sky_atmo_eval_cirrus(vec3 view_dir, SkyAtmoParams p, vec3 sun_L, float cos_theta)
{
    if (view_dir.z <= 0.05 || (p.enabled_flags & SKY_ATMO_FLAG_OVERCAST) != 0u)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec3 cam_pos = vec3(0.0, 0.0, SKY_ATMO_R_PLANET + SKY_ATMO_CAMERA_ALT);
    float t_cir = sky_atmo_ray_sphere_nearest(cam_pos, view_dir, SKY_ATMO_R_PLANET + 9.2);
    if (t_cir <= 0.0 || t_cir > 95.0)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec2 cxy = (cam_pos + view_dir * t_cir).xy + vec2(0.84, 0.54) * (p.time_sec * p.wind_speed * 14.0);
    // Rotate & stretch along jet-stream direction for authentic feathery cirrus filaments
    vec2 jet = vec2(cxy.x * 0.84 + cxy.y * 0.54, -cxy.x * 0.54 + cxy.y * 0.84);
    vec2 cwarp = vec2(
        sky_cloud_noise3(vec3(jet * vec2(0.025, 0.08), 3.1)) - 0.5,
        sky_cloud_noise3(vec3(jet * vec2(0.025, 0.08) + vec2(9.2, 4.7), 6.4)) - 0.5) * 4.5;
    vec2 jw = jet + cwarp;
    float s0 = sky_cloud_noise3(vec3(jw * vec2(0.030, 0.15), 1.2));
    float s1 = sky_cloud_noise3(vec3(jw * vec2(0.082, 0.40) + vec2(5.1, 12.7), 4.9));
    float s2 = sky_cloud_noise3(vec3(jw * vec2(0.22, 0.96) + vec2(17.3, 2.1), 8.3));
    float s3 = sky_cloud_noise3(vec3(jw * vec2(0.52, 2.10) + vec2(3.7, 9.4), 12.1));
    float streak = s0 * 0.44 + s1 * 0.28 + s2 * 0.18 + s3 * 0.10;
    float mask = smoothstep(0.58, 0.84, streak) * smoothstep(0.055, 0.22, view_dir.z);
    float alpha = mask * mix(0.32, 0.10, p.night_factor);
    if (alpha <= 1.0e-4)
        return vec4(0.0, 0.0, 0.0, 1.0);

    float phase = mix(sky_cloud_hg(cos_theta, 0.62), 1.0 / (4.0 * SKY_ATMO_PI), 0.45);
    vec3 cir_col = (sun_L * (2.6 * phase) + sky_atmo_sample_view(vec3(0.0, 0.0, 1.0)) * 0.45) * p.cloud_tint;
    float aerial = exp(-t_cir * 0.012);
    return vec4(cir_col * (alpha * aerial), 1.0 - alpha * aerial);
}

// Deterministic adaptive volumetric cloud raymarch along world `view_dir`.
// Coarse empty-space skipping + fine high-detail Perlin-Worley cauliflower steps inside clouds.
// Returns vec4(in_scattered_radiance.rgb, cloud_transmittance).
vec4 sky_atmo_eval_clouds(vec3 view_dir, SkyAtmoParams p, int num_steps, int shadow_steps)
{
    if ((p.enabled_flags & SKY_ATMO_FLAG_CLOUDS) == 0u || p.cloud_coverage <= 0.01)
        return vec4(0.0, 0.0, 0.0, 1.0);

    // Clouds occupy upward sky hemisphere; fade smoothly near horizon to merge seamlessly with haze
    float horizon_mask = smoothstep(0.024, 0.135, view_dir.z);
    if (horizon_mask <= 1.0e-4)
        return vec4(0.0, 0.0, 0.0, 1.0);

    vec3 cam_pos = vec3(0.0, 0.0, SKY_ATMO_R_PLANET + SKY_ATMO_CAMERA_ALT);
    float r_bot = SKY_ATMO_R_PLANET + p.cloud_altitude;
    float r_top = r_bot + p.cloud_thickness;

    float t_enter = sky_atmo_ray_sphere_nearest(cam_pos, view_dir, r_bot);
    float t_exit = sky_atmo_ray_sphere_nearest(cam_pos, view_dir, r_top);
    if (t_enter < 0.0 || t_exit <= t_enter)
        return vec4(0.0, 0.0, 0.0, 1.0);

    float t_max = min(t_exit, 36.0);
    if (t_max <= t_enter + 0.05)
        return vec4(0.0, 0.0, 0.0, 1.0);

    // Pre-sample zenith & horizon physical sky for rich cool blue ambient on shadowed cloud undersides
    vec3 sky_zenith = sky_atmo_sample_view(vec3(0.0, 0.0, 1.0));
    vec3 sky_horiz = sky_atmo_sample_view(normalize(vec3(view_dir.x, view_dir.y, 0.07)));
    vec3 sun_dir = p.sun_dir;
    bool has_sun = (p.enabled_flags & SKY_ATMO_FLAG_HAS_SUN) != 0u;
    float sun_elev = sun_dir.z;

    // Calibrated photographic sunlight: gleams crisp warm ivory on sunlit tops while letting
    // deep shadowed bellies fall into cool atmospheric slate-blue against cerulean sky.
    vec3 T_sun_cloud = sky_atmo_sample_transmittance(r_bot + 0.55 * p.cloud_thickness, max(sun_elev, -0.05));
    float sun_above = smoothstep(-0.06, 0.12, sun_elev);
    vec3 sun_L = vec3(0.0);
    if (has_sun)
    {
        float direct_scale = mix(2.25, 0.24, p.night_factor);
        if ((p.enabled_flags & SKY_ATMO_FLAG_OVERCAST) != 0u)
            direct_scale *= 0.52;
        sun_L = sky_atmo_effective_sun_color(p) * T_sun_cloud * (direct_scale * sun_above);
    }

    float cos_theta = dot(view_dir, sun_dir);
    vec3 L_accum = vec3(0.0);
    float T_accum = 1.0;
    float dist_weight_sum = 0.0;
    float dist_weighted = 0.0;

    float span = t_max - t_enter;
    float fine_dt = span / float(max(num_steps, 8));
    float coarse_dt = fine_dt * 2.0;
    float t = t_enter + 0.5 * fine_dt;
    bool in_cloud = false;
    int zero_streak = 0;

    // Adaptive deterministic march: coarse skip in clear sky, fine sculpted detail inside clouds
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
                t = max(t - 0.5 * coarse_dt, t_enter + 0.25 * fine_dt);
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

        // 6-step exponential sun shadow march through cloud volume for deep sculptural self-shadowing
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
            tau_sun *= mix(2.80, 2.25, clamp(sun_elev * 2.0, 0.0, 1.0));
        }

        // Direct sunlight (Wrenninge multi-scatter + Beer-Powder) + cool blue shadowed undersides
        vec3 direct_s = sun_L * (4.0 * SKY_ATMO_PI * sky_cloud_multi_scatter(tau_sun, cos_theta));
        // Strong vertical + internal ambient occlusion creates rich slate-blue cumulus bellies
        float amb_height = mix(0.18, 0.86, pow(h_frac, 1.15));
        float amb_occ = mix(0.32, 1.0, exp(-tau_sun * 0.72));
        vec3 amb_col = mix(sky_zenith * 0.38 + sky_horiz * 0.12, sky_zenith * 0.72 + sky_horiz * 0.22, h_frac);
        vec3 ambient_s = amb_col * (amb_height * amb_occ);
        vec3 step_L = (direct_s + ambient_s) * p.cloud_tint;

        float step_T = exp(-sigma_t * dt * 4.20);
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
        // Aerial perspective: distant horizon clouds softly dissolve into physical Hillaire haze
        float aerial_k = 0.020 + 0.026 * p.fog_density;
        float aerial_T = exp(-avg_t * aerial_k);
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

    // Composite delicate high-altitude windswept cirrus behind the cumulus deck
    if (T_accum > 0.02 && num_steps >= 20)
    {
        vec4 cir = sky_atmo_eval_cirrus(view_dir, p, sun_L, cos_theta);
        L_accum += T_accum * cir.rgb;
        T_accum *= cir.a;
    }

    return vec4(max(L_accum, vec3(0.0)), clamp(T_accum, 0.0, 1.0));
}

#endif
