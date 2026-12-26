// LT2_SURFACE_SIM.GLSL
//
// Shared world-locked GPU Surface Interaction Clipmap helpers for:
//   - LT2_IMAGE_SURFACE_SIM (slot 114, 512 x 513 RGBA16F, 40 x 40 wu, cell = 0.078125 wu):
//       mode 1 (GRASS): (bend_x, bend_y, flatten [0..1], age)
//       mode 2 (SNOW):  (depth [0..1], rim [0..1], ice_sheen [0..1], age)
//   - LT2_IMAGE_WATER_SIM   (slot 115, 512 x 513 RGBA16F, 40 x 40 wu, cell = 0.078125 wu):
//       mode 3 (WATER): (h_curr, h_prev, foam [0..1.5], caustic_focus [0..2.5])
//
// Row y = 512 holds 3 self-describing FP16-split metadata texels so every reader
// (PT terrain PBR, water reflections, underwater caustics, GPU foliage scatter)
// needs only a single bound image slot with zero uniform-buffer ABI changes.
//
// Safe to include anywhere; slot readers are compiled only when LT2_COMMON_GLSL is defined.
#ifndef LT2_SURFACE_SIM_GLSL
#define LT2_SURFACE_SIM_GLSL

#define SURFACE_SIM_N      512
#define SURFACE_SIM_META_Y 512
#define SURFACE_SIM_TEX_H  513

#define SURFACE_SIM_MODE_OFF   0.0
#define SURFACE_SIM_MODE_GRASS 1.0
#define SURFACE_SIM_MODE_SNOW  2.0
#define SURFACE_SIM_MODE_WATER 3.0

// Exact shared physics agent kinds (matching xgpu_vulkan_sim_world.h)
#define SIM_AGENT_FOOT       0u
#define SIM_AGENT_WHEEL      1u
#define SIM_AGENT_HOVER_JET  2u
#define SIM_AGENT_CHASSIS    3u
#define SIM_AGENT_BLAST      4u
#define SIM_AGENT_PROJECTILE 5u

#define SIM_AGENT_FLAG_GROUNDED     1u
#define SIM_AGENT_FLAG_LOCAL_PLAYER 2u
#define SIM_AGENT_FLAG_IN_WATER     4u

#define SIM_AGENT_WORDS 12u
#define SIM_AGENT_MAX   64u

struct SurfaceSimMeta
{
    vec2 origin;
    float inv_extent;
    float cell_xy;
    float water_z;
    float mode;
    float sim_time;
    float active_flag;
};

// Quintic C2 smoothstep (zero derivative kinks across clipmap/footprint edges)
float surface_sim_c2_step(float e0, float e1, float x)
{
    float t = clamp((x - e0) / max(e1 - e0, 1.0e-5), 0.0, 1.0);
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Smooth border attenuation in the outer 8% of the 40x40 wu clipmap (zero box seams)
float surface_sim_border_fade(vec2 uv)
{
    vec2 d = min(uv, vec2(1.0) - uv);
    return surface_sim_c2_step(0.0, 0.08, min(d.x, d.y));
}

#ifdef LT2_COMMON_GLSL

#ifndef LT2_IMAGE_SURFACE_SIM
#define LT2_IMAGE_SURFACE_SIM 114
#endif
#ifndef LT2_IMAGE_WATER_SIM
#define LT2_IMAGE_WATER_SIM 115
#endif
#define LT2_IMAGE_SURFACE_SIM_PREV LT2_IMAGE_VOLUME
#define LT2_IMAGE_WATER_SIM_PREV   LT2_IMAGE_VOLUME

bool lt2_surface_sim_active()
{
    return textureSize(lt2_float[LT2_IMAGE_SURFACE_SIM], 0).y == SURFACE_SIM_TEX_H;
}

bool lt2_water_sim_active()
{
    return textureSize(lt2_float[LT2_IMAGE_WATER_SIM], 0).y == SURFACE_SIM_TEX_H;
}

SurfaceSimMeta lt2_surface_sim_load_meta(int slot)
{
    SurfaceSimMeta m;
    vec4 m0 = texelFetch(lt2_float[slot], ivec2(0, SURFACE_SIM_META_Y), 0);
    vec4 m1 = texelFetch(lt2_float[slot], ivec2(1, SURFACE_SIM_META_Y), 0);
    vec4 m2 = texelFetch(lt2_float[slot], ivec2(2, SURFACE_SIM_META_Y), 0);
    m.origin = m0.xy + m0.zw;
    m.inv_extent = m1.x;
    m.cell_xy = m1.y;
    m.water_z = m1.z + m1.w;
    m.mode = m2.x;
    m.sim_time = m2.y;
    m.active_flag = m2.z;
    return m;
}

// Hardware bilinear sample clamped strictly to data rows [0..511] (never bleeds row 512 metadata).
vec4 lt2_surface_sim_sample_linear(int slot, vec2 uv)
{
    vec2 tc = clamp(uv, vec2(0.5 / float(SURFACE_SIM_N)), vec2(1.0 - 0.5 / float(SURFACE_SIM_N)));
    vec2 tex_uv = vec2(tc.x, tc.y * (float(SURFACE_SIM_N) / float(SURFACE_SIM_TEX_H)));
    return textureLod(sampler2D(lt2_float[slot], lt2_linear), tex_uv, 0.0);
}

// Smooth C1 Hermite-filtered 2D lookup (eliminates bilinear diamond artifacts in 1 hardware tap).
vec4 lt2_surface_sim_sample_smooth(int slot, vec2 uv)
{
    vec2 tc = clamp(uv * float(SURFACE_SIM_N) - 0.5, vec2(0.0), vec2(float(SURFACE_SIM_N - 1)));
    vec2 ti = floor(tc);
    vec2 tf = tc - ti;
    vec2 ts = tf * tf * (3.0 - 2.0 * tf);
    vec2 loc = (ti + ts + 0.5) * (1.0 / float(SURFACE_SIM_N));
    loc = clamp(loc, vec2(0.5 / float(SURFACE_SIM_N)), vec2(1.0 - 0.5 / float(SURFACE_SIM_N)));
    vec2 tex_uv = vec2(loc.x, loc.y * (float(SURFACE_SIM_N) / float(SURFACE_SIM_TEX_H)));
    return textureLod(sampler2D(lt2_float[slot], lt2_linear), tex_uv, 0.0);
}

// Sample persistent Grass bend direction (.xy) & flatten [0..1] (.z).
// Returns false immediately when clipmap is inactive, wrong mode, out of bounds, or untouched.
bool lt2_surface_sim_grass(vec2 world_xy, out vec2 bend_xy, out float flatten)
{
    bend_xy = vec2(0.0);
    flatten = 0.0;
    if (!lt2_surface_sim_active())
        return false;
    SurfaceSimMeta m = lt2_surface_sim_load_meta(LT2_IMAGE_SURFACE_SIM);
    if (m.active_flag < 0.5 || m.mode < 0.5 || m.mode > 1.5 || !(m.inv_extent > 0.0))
        return false;
    vec2 uv = (world_xy - m.origin) * m.inv_extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return false;
    float bw = surface_sim_border_fade(uv);
    if (bw <= 1.0e-4)
        return false;
    vec4 s = lt2_surface_sim_sample_smooth(LT2_IMAGE_SURFACE_SIM, uv);
    if (any(isnan(s)) || any(isinf(s)))
        return false;
    flatten = clamp(s.z * bw, 0.0, 1.0);
    bend_xy = s.xy * bw;
    float blen = length(bend_xy);
    if (blen > 1.0)
        bend_xy /= blen;
    return (flatten > 1.0e-3 || blen > 1.0e-3);
}

// Sample persistent Snow track depth, pushed-up rim height, packed-ice sheen, and
// central-difference height slope d(rim * 0.55 - depth)/dxy for crisp track-wall normals.
// Fast 1-tap early-out on 95%+ of untouched snow pixels.
bool lt2_surface_sim_snow(vec2 world_xy, out float depth, out float rim, out float ice_sheen, out vec2 height_grad)
{
    depth = 0.0;
    rim = 0.0;
    ice_sheen = 0.0;
    height_grad = vec2(0.0);
    if (!lt2_surface_sim_active())
        return false;
    SurfaceSimMeta m = lt2_surface_sim_load_meta(LT2_IMAGE_SURFACE_SIM);
    if (m.active_flag < 0.5 || m.mode < 1.5 || m.mode > 2.5 || !(m.inv_extent > 0.0))
        return false;
    vec2 uv = (world_xy - m.origin) * m.inv_extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return false;
    float bw = surface_sim_border_fade(uv);
    if (bw <= 1.0e-4)
        return false;

    vec4 c = lt2_surface_sim_sample_smooth(LT2_IMAGE_SURFACE_SIM, uv);
    if (any(isnan(c)) || any(isinf(c)))
        return false;
    if (c.x < 1.0e-3 && c.y < 1.0e-3 && c.z < 1.0e-3)
        return false;

    depth = clamp(c.x * bw, 0.0, 1.0);
    rim = clamp(c.y * bw, 0.0, 1.0);
    ice_sheen = clamp(c.z * bw, 0.0, 1.0);

    // Central-difference height gradient over 1.25 texels for crisp track-wall & rim-crest normals
    float du = 1.25 / float(SURFACE_SIM_N);
    vec4 sx_p = lt2_surface_sim_sample_linear(LT2_IMAGE_SURFACE_SIM, uv + vec2(du, 0.0));
    vec4 sx_m = lt2_surface_sim_sample_linear(LT2_IMAGE_SURFACE_SIM, uv - vec2(du, 0.0));
    vec4 sy_p = lt2_surface_sim_sample_linear(LT2_IMAGE_SURFACE_SIM, uv + vec2(0.0, du));
    vec4 sy_m = lt2_surface_sim_sample_linear(LT2_IMAGE_SURFACE_SIM, uv - vec2(0.0, du));

    float hx_p = clamp(sx_p.y, 0.0, 1.0) * 0.55 - clamp(sx_p.x, 0.0, 1.0);
    float hx_m = clamp(sx_m.y, 0.0, 1.0) * 0.55 - clamp(sx_m.x, 0.0, 1.0);
    float hy_p = clamp(sy_p.y, 0.0, 1.0) * 0.55 - clamp(sy_p.x, 0.0, 1.0);
    float hy_m = clamp(sy_m.y, 0.0, 1.0) * 0.55 - clamp(sy_m.x, 0.0, 1.0);
    height_grad = vec2(hx_p - hx_m, hy_p - hy_m) * (bw * 1.45);
    return true;
}

// Sample interactive 2D wave-equation water heightfield:
// returns wave surface normal gradient grad_xy, aerated foam [0..1.5], and caustic_focus [0..2.5].
bool lt2_water_sim_sample(vec3 p_water, out vec2 grad_xy, out float foam, out float caustic_focus)
{
    grad_xy = vec2(0.0);
    foam = 0.0;
    caustic_focus = 0.0;
    if (!lt2_water_sim_active())
        return false;
    SurfaceSimMeta m = lt2_surface_sim_load_meta(LT2_IMAGE_WATER_SIM);
    if (m.active_flag < 0.5 || m.mode < 2.5 || !(m.inv_extent > 0.0))
        return false;
    float dz = abs(p_water.z - m.water_z);
    if (dz > 2.4)
        return false;
    float z_fade = 1.0 - smoothstep(1.2, 2.4, dz);
    vec2 uv = (p_water.xy - m.origin) * m.inv_extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return false;
    float bw = surface_sim_border_fade(uv) * z_fade;
    if (bw <= 1.0e-4)
        return false;

    vec4 c = lt2_surface_sim_sample_smooth(LT2_IMAGE_WATER_SIM, uv);
    if (any(isnan(c)) || any(isinf(c)))
        return false;
    // Fast 1-tap early-out on calm flat water (a propagating wave cannot have h_curr == h_prev == 0)
    if (abs(c.x) + abs(c.y) + max(c.z, 0.0) + max(c.w, 0.0) < 2.0e-4)
        return false;

    foam = clamp(c.z * bw, 0.0, 1.5);
    caustic_focus = clamp(c.w * bw, 0.0, 2.5);

    float du = 1.0 / float(SURFACE_SIM_N);
    float hx_p = lt2_surface_sim_sample_linear(LT2_IMAGE_WATER_SIM, uv + vec2(du, 0.0)).x;
    float hx_m = lt2_surface_sim_sample_linear(LT2_IMAGE_WATER_SIM, uv - vec2(du, 0.0)).x;
    float hy_p = lt2_surface_sim_sample_linear(LT2_IMAGE_WATER_SIM, uv + vec2(0.0, du)).x;
    float hy_m = lt2_surface_sim_sample_linear(LT2_IMAGE_WATER_SIM, uv - vec2(0.0, du)).x;
    float inv_2dx = 0.5 / max(m.cell_xy, 0.04);
    vec2 g = vec2(hx_p - hx_m, hy_p - hy_m) * (inv_2dx * 0.28 * bw);
    float glen = length(g);
    if (glen > 1.0e-5)
        g *= (1.15 * tanh(glen / 1.15)) / glen;
    grad_xy = g;
    return true;
}

// Lightweight caustic convergence lookup at Snell-projected water surface entry point p_entry.xy.
float lt2_water_sim_caustic(vec2 world_xy, float water_z)
{
    if (!lt2_water_sim_active())
        return 0.0;
    SurfaceSimMeta m = lt2_surface_sim_load_meta(LT2_IMAGE_WATER_SIM);
    if (m.active_flag < 0.5 || m.mode < 2.5 || !(m.inv_extent > 0.0))
        return 0.0;
    float dz = abs(water_z - m.water_z);
    if (dz > 2.4)
        return 0.0;
    vec2 uv = (world_xy - m.origin) * m.inv_extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 0.0;
    float bw = surface_sim_border_fade(uv) * (1.0 - smoothstep(1.2, 2.4, dz));
    if (bw <= 1.0e-4)
        return 0.0;
    vec4 c = lt2_surface_sim_sample_smooth(LT2_IMAGE_WATER_SIM, uv);
    if (any(isnan(c)) || any(isinf(c)))
        return 0.0;
    return clamp(c.w * bw, 0.0, 2.5);
}

#endif // LT2_COMMON_GLSL

#endif // LT2_SURFACE_SIM_GLSL
