// LT2_GLASS_COMMON.GLSL
//
// Single canonical glass optics contract shared by BOTH NVIDIA Hardware SER glass
// (lt2_pt_ser_glass.rgen) and AMD/Vulkan compute glass (lt2_reflect_wf_common.glsl,
// lt2_reflect_glass_trace.comp, lt2_reflect_glass_resolve.comp, lt2_reflect_glass.comp).
//
// Centralizes:
//   1. Shared thin-shell dielectric Fresnel + oblique Beer-Lambert transmission (IOR 1.52),
//      fast gamma22/inv_gamma22, radiance clamping, and coplanar-frame border fade.
//   2. Canonical etched-glass Nyquist macro-normal band-limiting (scale-invariant geometric
//      plane normal n_macro + Toksvig roughness broadening + grazing/bevel-Fresnel
//      stabilization) — keeps flat/curved smooth panes 100% mirror-sharp while preventing
//      etched circuit-board bump bevels (e.g. b40_ctrlglass) from firing divergent rays or
//      spiking Fresnel on both 1x1 pixels and 2x2 quads.
//   3. Canonical shadowed glass direct lights: strictly restricted to genuine non-mesh
//      directional lamps (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_HEADLIGHT) with
//      hardware opaque shadow occlusion — zero unshadowed point-light blobs bleeding
//      through walls.
//   4. Canonical noise-free analytic post-RR glass fog policy (flags = 0u, jitter = 0.5;
//      zero PT_MEDIA_FLAG_LOCAL_EQUI | PT_MEDIA_FLAG_SHADOW_LOCAL).
//
// Expects lt2_common.glsl and lt2_lights.glsl to be included before this header.
// Optional: include lt2_pt_media.glsl before this header to expose glass_apply_analytic_media().
#ifndef LT2_GLASS_COMMON_GLSL
#define LT2_GLASS_COMMON_GLSL

#ifndef LT2_GLASS_F0
#define LT2_GLASS_F0 0.04
#endif

#ifndef LT2_GLASS_SHADOW_MASK
#define LT2_GLASS_SHADOW_MASK 0x0Bu
#endif

float glass_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

float glass_pixel_angle(float width)
{
    return 2.0 * length(pass.camera[2].xyz) /
        (length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)) * max(width, 1.0));
}

float glass_ray_lift(float wide)
{
    return 0.004 + 1.5 * wide;
}

vec3 glass_fast_gamma22(vec3 x)
{
    vec3 c = max(x, vec3(0.0));
    if (any(greaterThan(c, vec3(1.0))))
        return pow(c, vec3(2.2));
    // Pure-VALU degree-5 minimax on [0, 1]: 0 SFU ops, max error 0.000317 (0.08/255), exact 0->0 and 1->1.
    vec3 c2 = c * c;
    vec3 even = -0.62777650 * c2 + 0.58517456;
    vec3 odd = 0.21175447 * c2 + 0.83084750;
    return c2 * (even + c * odd);
}

vec3 glass_fast_inv_gamma22(vec3 x)
{
    vec3 c = max(x, vec3(0.0));
    if (any(greaterThan(c, vec3(1.0))))
        return pow(c, vec3(1.0 / 2.2));
    // Single-sqrt degree-6 minimax on [0, 1]: 1 SFU op/channel (half of pow), strictly monotonic,
    // max error 0.001218 (0.31/255), exact 0->0 and 1->1.
    vec3 s = sqrt(c);
    vec3 p = -3.03369761 * s + 9.77345848;
    p = p * s - 12.14253807;
    p = p * s + 7.37253475;
    p = p * s - 2.39139104;
    p = p * s + 1.42163348;
    return s * p;
}

vec3 glass_clamp_rad(vec3 radiance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)))
        return vec3(0.0);
    radiance = max(radiance, vec3(0.0));
    float rad_lum = glass_luminance(radiance);
    if (rad_lum > 3.0)
        radiance *= 3.0 / rad_lum;
    return radiance;
}

float glass_border_fade_from_zw(uvec2 cw_zw, float glass_dist, float inv_glass_dist)
{
    if (cw_zw.x == 0u || lt2_first_person(cw_zw.y))
        return 1.0;
    float c_d = uintBitsToFloat(cw_zw.x);
    if (!(c_d > 0.0))
        return 1.0;
    float dz = c_d - glass_dist;
    float gap = dz * inv_glass_dist;
    // Fade only truly coplanar 1px frame seams (dz < 0.004 wu), preserving full optical
    // reflections on close-clearance curved visors (Pilot R4 visor sits +2.52mm = 0.00252 wu
    // ahead of the pilot's face) and cockpit canopies.
    float clear_w = max(smoothstep(0.001, 0.012, gap), smoothstep(0.0005, 0.0045, dz));
    return mix(0.55, 1.0, clear_w);
}

float glass_border_fade(ivec2 pixel, float glass_dist, ivec4 viewport)
{
    if (!(glass_dist > 0.01) || !all(lessThan(viewport.xy, viewport.zw)))
        return 1.0;
    ivec2 full_sz = textureSize(lt2_uint[LT2_IMAGE_FULL_INPUTS], 0);
    if (full_sz.x <= 1 || full_sz.y <= 1)
        return 1.0;
    vec2 vp_scale = vec2(full_sz) / max(vec2(viewport.zw - viewport.xy), vec2(1.0));
    ivec2 g_px = clamp(ivec2((vec2(pixel) + 0.5 - vec2(viewport.xy)) * vp_scale), ivec2(0), full_sz - 1);
    uvec4 cw = lt2_fetch_uint(LT2_IMAGE_FULL_INPUTS, g_px);
    return glass_border_fade_from_zw(cw.zw, glass_dist, 1.0 / max(glass_dist, 1.0e-3));
}

// Physical thin-shell dielectric optics (optical glass/polycarbonate IOR = 1.52):
//   - Snell's law refracted cosine & oblique path length:
//       cos_t = sqrt(max(0.42, 1.0 - (1.0 - NoV^2) / IOR^2)), path_len = 1.0 / cos_t
//   - Exact unpolarized air-dielectric single-interface Fresnel F1 (softened on frosted
//     etched cuts glass_alpha > 0 so microfacet slope variance never spikes into dots)
//   - Exact dual-interface thin-shell multiple-bounce reflectance:
//       F_thin = F1 + (1 - F1)^2 * F1 * T^2 / (1 - F1^2 * T^2)
//   - Physical Beer-Lambert oblique path-length attenuation on the refracted scene behind
//     (whose normal-incidence tint T_0 was already applied by Halo's sgla Pass 1 tint draw):
//       T_behind = ((1 - F1)^2 / (1 - F1^2 * T^2)) * pow(T_oblique, path_len - 1.0)
void glass_thin_shell_optics(float ndv, float glass_alpha, out vec3 f_thin, out vec3 t_behind)
{
    const float GLASS_IOR = 1.52;
    const float GLASS_INV_IOR2 = 1.0 / (GLASS_IOR * GLASS_IOR);
    const vec3 GLASS_SLAB_TINT = vec3(0.68, 0.78, 0.85);
    const vec3 GLASS_OBLIQUE_TINT = vec3(0.48, 0.625, 0.74);

    float c_i = clamp(ndv, 0.0, 1.0);
    float cos_t = sqrt(max(0.42, 1.0 - (1.0 - c_i * c_i) * GLASS_INV_IOR2));
    float path_len = 1.0 / cos_t;

    float rs = (c_i - GLASS_IOR * cos_t) / max(c_i + GLASS_IOR * cos_t, 1.0e-5);
    float rp = (GLASS_IOR * c_i - cos_t) / max(GLASS_IOR * c_i + cos_t, 1.0e-5);
    float f1_smooth = clamp(0.5 * (rs * rs + rp * rp), 0.0, 1.0);

    float frost_t = smoothstep(0.015, 0.25, glass_alpha);
    float om = 1.0 - c_i;
    float om2 = om * om;
    float f1_frosted = 0.0426 + (0.68 - 0.0426) * (om2 * om2);
    float f1 = mix(f1_smooth, min(f1_smooth, f1_frosted), frost_t * 0.65);

    vec3 T_slab = pow(GLASS_SLAB_TINT, vec3(path_len));
    vec3 T2 = T_slab * T_slab;
    float om_f1 = 1.0 - f1;
    vec3 denom = max(vec3(1.0) - (f1 * f1) * T2, vec3(1.0e-4));

    f_thin = clamp(vec3(f1) + ((om_f1 * om_f1 * f1) * T2) / denom, vec3(0.0), vec3(1.0));
    vec3 extra_atten = pow(GLASS_OBLIQUE_TINT, vec3(max(path_len - 1.0, 0.0) * (1.0 - 0.55 * frost_t)));
    t_behind = clamp(((om_f1 * om_f1) / denom) * extra_atten, vec3(0.0), vec3(1.0));
}

// Compute exact coplanar 2x2 quad plane tangents with zero checkerboard parity skew.
bool glass_quad_tangents(vec3 q_p[4], uint coplanar_mask, out vec3 dp_x, out vec3 dp_y)
{
    dp_x = vec3(0.0);
    dp_y = vec3(0.0);
    bool has_x = false;
    bool has_y = false;
    if ((coplanar_mask & 3u) == 3u)
    {
        dp_x += q_p[1] - q_p[0];
        has_x = true;
    }
    if ((coplanar_mask & 12u) == 12u)
    {
        dp_x += q_p[3] - q_p[2];
        has_x = true;
    }
    if ((coplanar_mask & 5u) == 5u)
    {
        dp_y += q_p[2] - q_p[0];
        has_y = true;
    }
    if ((coplanar_mask & 10u) == 10u)
    {
        dp_y += q_p[3] - q_p[1];
        has_y = true;
    }
    return has_x && has_y;
}

struct GlassEtchedOptics
{
    vec3 l;
    vec3 n;
    vec3 n_macro;
    bool have_n_macro;
    float frost;
    float cut_alpha;
    float bump_alpha;
};

// Compute a scale-invariant geometric pane normal from coplanar screen-space surface tangents,
// oriented toward -v. Returns false if tangents are degenerate or nearly edge-on.
bool glass_macro_normal_from_tangents(vec3 dp_x, vec3 dp_y, vec3 v, out vec3 n_macro)
{
    n_macro = -v;
    float dx2 = dot(dp_x, dp_x);
    float dy2 = dot(dp_y, dp_y);
    if (!(dx2 > 1.0e-12) || !(dy2 > 1.0e-12))
        return false;
    vec3 n_cross = cross(dp_x * inversesqrt(dx2), dp_y * inversesqrt(dy2));
    float nc2 = dot(n_cross, n_cross);
    if (!(nc2 > 1.0e-4))
        return false;
    vec3 nm = n_cross * inversesqrt(nc2);
    if (dot(nm, -v) < 0.0)
        nm = -nm;
    if (!(dot(nm, -v) > 0.02))
        return false;
    n_macro = nm;
    return true;
}

// Canonical etched-glass Nyquist macro-normal band-limiting + Toksvig roughness + grazing
// normal stabilization. Keeps flat/smooth curved panes (frost == 0) 100% mirror-sharp while
// preventing etched circuit-board bump bevels (e.g. b40_ctrlglass) from firing wildly
// divergent or under-floor reflection rays or spiking grazing Fresnel into 2x2 confetti
// squares and black circuit cutouts on both NVIDIA SER and AMD compute glass.
GlassEtchedOptics glass_etched_bandlimit(vec3 l_in, vec3 v, float glass_dist, vec3 nbr_l,
    float resultant, float block_spread, vec3 dp_x, vec3 dp_y, bool full_1x1, bool have_nbr)
{
    GlassEtchedOptics o;
    o.l = l_in;
    o.n_macro = -v;
    o.have_n_macro = false;
    o.frost = 0.0;
    o.cut_alpha = 0.0;
    o.bump_alpha = 0.0;

    float spread = max(block_spread, sqrt(max(2.0 * (1.0 - resultant), 0.0)));
    vec3 m_raw = l_in - v;
    float m_raw2 = dot(m_raw, m_raw);
    vec3 n_raw = m_raw2 > 1.0e-8 ? (m_raw * inversesqrt(m_raw2)) : -v;

    // Unconditionally compute the scale-invariant geometric pane normal n_macro from the
    // coplanar screen-space surface tangents dp_x, dp_y (never gated behind sub-quad spread
    // or signed dot(nm, n_ref) > 0.40). On grazing/steep etched bevels (e.g. b40_ctrlglass),
    // DOT_REFLECT_SPECULAR can have dot(n_bump, -v) < 0 so l_in points below the pane and
    // m_raw = l_in - v = 2 * dot(n_bump, -v) * n_bump flips sign to -n_bump (or cancels near 0).
    // Accept nm whenever it agrees in UNSIGNED alignment with n_raw (all bevels up to ~81 deg,
    // front- and back-facing), OR sub-quad spread / near-cancellation / downward ray indicates
    // bumped bevels — rejecting only overlapping-pane depth jumps where smooth n_raw is nearly
    // perpendicular to nm.
    vec3 nm;
    if (glass_macro_normal_from_tangents(dp_x, dp_y, v, nm))
    {
        float macro_ndv_cand = dot(nm, -v);
        bool near_cancel = (m_raw2 < 0.04 * (4.0 * macro_ndv_cand * macro_ndv_cand));
        bool ray_below_plane = (dot(l_in, nm) <= 0.15 * macro_ndv_cand);
        if (abs(dot(nm, n_raw)) >= 0.15 || spread > 0.04 || near_cancel || ray_below_plane)
        {
            o.n_macro = nm;
            o.have_n_macro = true;
        }
    }

    // Recover true upper-hemisphere bump normal n_raw relative to n_macro:
    // Because l_in - v = 2 * dot(n_bump, -v) * n_bump, flipping n_raw when dot(n_raw, n_macro) < 0
    // recovers exact +n_bump on back-facing bevels; near zero-crossing cancellation (m_raw2 tiny),
    // fall back to n_macro and flag the bevel so it stays cleanly band-limited.
    float macro_ndv = o.have_n_macro ? dot(o.n_macro, -v) : clamp(dot(n_raw, -v), 0.0, 1.0);
    bool bevel_flipped_or_cancelled = false;
    if (o.have_n_macro)
    {
        float min_m2 = max(1.0e-6, 0.01 * (4.0 * macro_ndv * macro_ndv));
        if (m_raw2 <= min_m2)
        {
            n_raw = o.n_macro;
            bevel_flipped_or_cancelled = true;
        }
        else if (dot(n_raw, o.n_macro) < 0.0)
        {
            n_raw = -n_raw;
            bevel_flipped_or_cancelled = true;
        }
        else if (dot(l_in, o.n_macro) <= 0.0)
        {
            bevel_flipped_or_cancelled = true;
        }
    }

    // Detect etched/bumped glass via BOTH sub-quad reflection spread (sub-pixel grooves)
    // AND scale-invariant geometric normal deviation bump_dev (resolved multi-pixel bevels).
    // Smooth flat panes (bump_dev == 0) and smooth curved panes (2x2 chord deviation < 0.015 rad)
    // stay strictly below the 0.035 rad (~2.0 deg) deadzone -> exact identity pass-through.
    float bump_dev = o.have_n_macro
        ? sqrt(max(2.0 * (1.0 - clamp(dot(n_raw, o.n_macro), 0.0, 1.0)), 0.0))
        : 0.0;
    if (bevel_flipped_or_cancelled)
        bump_dev = max(bump_dev, 0.35);
    float frost_spread = smoothstep(0.015, full_1x1 ? 0.085 : 0.095, spread);
    float frost_bump = smoothstep(0.035, 0.14, bump_dev);
    o.frost = max(frost_spread, frost_bump);
    o.n = n_raw;

    if (o.frost > 0.005)
    {
        float dev = max(spread, bump_dev);
        float toksvig = sqrt(max((1.0 - resultant) / max(resultant, 0.25), 0.0));
        o.cut_alpha = clamp(max(dev * 0.55, toksvig * 0.45) * o.frost, 0.0, 0.30);
        o.bump_alpha = clamp(max(o.cut_alpha * 0.70, bump_dev * 0.35 * o.frost), 0.0, 0.22);

        if (have_nbr && frost_spread > 0.005)
        {
            // Only blend toward nbr_l when both vectors lie in the upper hemisphere of n_macro
            // (prevents opposite-hemisphere groove cancellation or downward drag).
            if (!o.have_n_macro ||
                (dot(o.l, o.n_macro) > 0.05 * macro_ndv && dot(nbr_l, o.n_macro) > 0.05 * macro_ndv))
            {
                vec3 blended = mix(o.l, nbr_l, (full_1x1 ? 0.85 : 0.72) * frost_spread);
                if (dot(blended, blended) > 1.0e-8)
                    o.l = normalize(blended);
            }
        }

        if (o.have_n_macro)
        {
            // Physically compress the etched bump normal tilt relative to n_macro via a
            // C1-smooth hyperbolic limiter: large 25-65 deg Xbox bevel tilts saturate to a
            // subtle architectural etched bevel (~1.8 deg up close), roll off smoothly with
            // distance to pure geometric reflection (~0.11 deg at >= 7.5 wu), AND stay
            // bounded by 0.25 * macro_ndv so dot(o.l, n_macro) >= 0.41 * macro_ndv > 0 and
            // dot(o.n, -v) >= 0.727 * macro_ndv > 0 at every viewing elevation.
            vec3 m_cur = o.l - v;
            float m_cur2 = dot(m_cur, m_cur);
            float min_m2 = max(1.0e-6, 0.01 * (4.0 * macro_ndv * macro_ndv));
            vec3 n_cur = m_cur2 > min_m2 ? (m_cur * inversesqrt(m_cur2)) : o.n_macro;
            if (dot(n_cur, o.n_macro) < 0.0)
                n_cur = -n_cur;
            float n_dot = max(dot(n_cur, o.n_macro), 0.0);
            vec3 n_tan = n_cur - o.n_macro * n_dot;
            float tan_len = length(n_tan);
            float dist_fade = mix(1.0, 0.06, smoothstep(1.5, 7.5, glass_dist));
            float max_tan = min(0.032 * dist_fade, 0.25 * macro_ndv);
            float raw_scale = 1.0 / max(n_dot, 0.05);
            float comp_scale = max_tan * inversesqrt(tan_len * tan_len + max_tan * max_tan);
            float tan_scale = mix(raw_scale, comp_scale, o.frost);
            if (tan_len * tan_scale > 0.30 * macro_ndv && tan_len > 1.0e-6)
                tan_scale = (0.30 * macro_ndv) / tan_len;
            o.n = normalize(o.n_macro + n_tan * tan_scale);
            o.l = normalize(reflect(v, o.n));
        }
        else
        {
            vec3 m_cur = o.l - v;
            o.n = dot(m_cur, m_cur) > 1.0e-8 ? normalize(m_cur) : -v;
        }
    }

    // Stabilize grazing bumped normals so etched grooves never dip into the floor frame or
    // spike Fresnel 5x brighter than adjacent flat floor quads, while preserving true curved
    // silhouette normals down to 0.015 on smooth panes (Pilot visor, canopies).
    float ndv = dot(o.n, -v);
    float grazing_lim = o.frost > 0.005 ? 0.08 : 0.015;
    if (o.have_n_macro)
    {
        if (ndv < grazing_lim && macro_ndv > ndv)
        {
            o.n = o.n_macro;
            o.l = normalize(reflect(v, o.n_macro));
        }
        else if (o.frost > 0.005 && ndv < macro_ndv * 0.65 && ndv < 0.24 && macro_ndv > ndv)
        {
            float pull = (1.0 - smoothstep(0.06, macro_ndv * 0.65, ndv)) * o.frost;
            vec3 n_stab = mix(o.n, o.n_macro, pull);
            if (dot(n_stab, n_stab) > 1.0e-8)
            {
                o.n = normalize(n_stab);
                o.l = normalize(reflect(v, o.n));
            }
        }
        // Hard hemisphere invariant: reflection ray o.l MUST remain strictly above the
        // geometric pane n_macro (never fire into the floor/wall underneath the pane).
        float min_l_ndn = o.frost > 0.005 ? (0.25 * macro_ndv) : 0.01;
        if (dot(o.l, o.n_macro) < min_l_ndn)
        {
            o.n = o.n_macro;
            o.l = normalize(reflect(v, o.n_macro));
        }
    }
    else if (have_nbr && ndv < grazing_lim)
    {
        vec3 mn = nbr_l - v;
        vec3 nn = dot(mn, mn) > 1.0e-8 ? normalize(mn) : -v;
        if (dot(nn, -v) > ndv)
        {
            o.l = nbr_l;
            o.n = nn;
        }
    }

    return o;
}

// Fast hardware-opaque shadow occlusion for analytic glass direct lights (RADV-safe).
float glass_shadow_opaque(vec3 origin, vec3 dir, float t_max)
{
    if (!(t_max > 0.02))
        return 1.0;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene,
        gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT,
        LT2_GLASS_SHADOW_MASK, origin, 0.015, dir, t_max))
    {
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 1.0 : 0.0;
}

// Canonical shadowed direct lights on glass: strictly restricted to genuine non-mesh
// directional lamps (player flashlight & vehicle headlights) with hardware opaque shadow
// occlusion. Projectiles, Sentinel beams, explosions, and glowing objects are already
// ray-traced in 3D via the reflection ray + path glow + lt2_effects_along; shading their
// point-light proxies here would double-count them as unshadowed circular GGX blobs
// bleeding through walls onto smooth/etched glass floors.
vec3 glass_direct_lights_shadowed(vec3 p, vec3 n, vec3 view_dir, float glass_alpha, uvec2 range)
{
    if (range.y == 0u)
        return vec3(0.0);
    float ndv = max(dot(n, view_dir), 1.0e-4);
    float base_alpha = clamp(sqrt(0.048 * 0.048 + glass_alpha * glass_alpha), 0.048, 0.34);
    float dust_albedo = mix(0.020, 0.14, smoothstep(0.02, 0.24, glass_alpha));
    vec3 sum_glint = vec3(0.0);
    vec3 sum_dust = vec3(0.0);
    uint count = min(range.y, 8u);
    for (uint i = 0u; i < count; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        uint flags = lt2_light_flags(row);
        if ((flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_HEADLIGHT)) == 0u ||
            (flags & LT2_LIGHT_FLAG_NO_SPECULAR) != 0u)
            continue;
        Lt2Light lt = lt2_light_record(row);
        int shape = int(lt.axis.w + 0.5);
        if (shape == LT2_LIGHT_SUN)
            continue;
        if (lt.position.w > 0.0)
        {
            vec3 dl = p - lt.position.xyz;
            float max_r = lt.position.w + max(lt.extent.x, 0.0) +
                (shape == LT2_LIGHT_LINE ? max(lt.extent.z, 0.0) : 0.0);
            if (dot(dl, dl) >= max_r * max_r)
                continue;
        }
        Lt2LightMore lm = lt2_light_more(row);
        vec3 q = lt2_light_nearest(lt, p);
        vec3 e = lt2_light_unshadowed(lt, lm, q, p, n, n);
        if (!(glass_luminance(e) > 1.0e-5))
            continue;
        vec3 to_l = q - p;
        float d2 = dot(to_l, to_l);
        if (!(d2 > 1.0e-8))
            continue;
        float inv_d = inversesqrt(d2);
        vec3 L = to_l * inv_d;
        float ndl = max(dot(n, L), 1.0e-4);
        float d = d2 * inv_d;
        float shadow_d = max(d - max(lt.extent.x, 0.15), 0.0);
        if (shadow_d > 0.05 && glass_shadow_opaque(p + n * 0.02, L, shadow_d) <= 0.0)
            continue;
        float alpha_eff = clamp(base_alpha + max(lt.extent.x, 0.0) / (2.0 * d + 0.25), 0.048, 0.55);
        vec3 H_sum = view_dir + L;
        float h2 = dot(H_sum, H_sum);
        vec3 H = h2 > 1.0e-12 ? (H_sum * inversesqrt(h2)) : n;
        float ndh = max(dot(n, H), 0.0);
        float vdh = clamp(dot(view_dir, H), 0.0, 1.0);
        float a2 = alpha_eff * alpha_eff;
        float den = (1.0 - ndh * ndh) + ndh * ndh * a2;
        float sv = sqrt(a2 + (1.0 - a2) * ndv * ndv);
        float sl = sqrt(a2 + (1.0 - a2) * ndl * ndl);
        float vis = 0.5 / max(ndl * sv + ndv * sl, 1.0e-6);
        vec3 f_thin_h, t_unused_h;
        glass_thin_shell_optics(vdh, glass_alpha, f_thin_h, t_unused_h);
        bool is_flashlight = (lm.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u;
        vec3 glint = e * (f_thin_h * (a2 * vis / max(den * den, 1.0e-10)));
        sum_glint += glint * (is_flashlight ? 1.0 : 0.75);
        sum_dust += e * (dust_albedo * (is_flashlight ? 1.0 : 0.55));
    }
    if (any(isnan(sum_glint)) || any(isinf(sum_glint)))
        sum_glint = vec3(0.0);
    if (any(isnan(sum_dust)) || any(isinf(sum_dust)))
        sum_dust = vec3(0.0);
    sum_glint = max(sum_glint, vec3(0.0));
    sum_dust = max(sum_dust, vec3(0.0));
    float glint_lum = glass_luminance(sum_glint);
    if (glint_lum > 2.0)
        sum_glint *= 2.0 / glint_lum;
    float dust_lum = glass_luminance(sum_dust);
    if (dust_lum > 0.55)
        sum_dust *= 0.55 / dust_lum;
    vec3 total = sum_glint + sum_dust;
    float total_lum = glass_luminance(total);
    if (total_lum > 2.2)
        total *= 2.2 / total_lum;
    return total;
}

#ifdef LT2_PT_MEDIA_GLSL
// Canonical noise-free analytic post-RR glass fog policy: evaluates atmospheric + planar
// transmittance & in-scattering with flags = 0u, jitter = 0.5 (strictly zero
// PT_MEDIA_FLAG_LOCAL_EQUI | PT_MEDIA_FLAG_SHADOW_LOCAL so undenoised post-RR glass never
// produces 1-tap IGN-jittered local point-light fog "discoball" halos).
vec3 glass_apply_analytic_media(vec3 r_behind, vec3 origin, vec3 dir, float hit_t)
{
    if (!(hit_t > 0.25))
        return r_behind;
    PtMediaDesc md;
    if (!pt_media_load(md))
        return r_behind;
    vec4 media_st = pt_media_eval_segment(md, origin, dir, hit_t, 0u, 0.5);
    return r_behind * media_st.a + media_st.rgb;
}
#endif

#endif // LT2_GLASS_COMMON_GLSL
