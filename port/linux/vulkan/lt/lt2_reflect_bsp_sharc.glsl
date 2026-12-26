// LT2_REFLECT_BSP_SHARC.GLSL
//
// Unified zero-rayQueryEXT secondary BSP shading library shared by glass and water
// wavefront reflection BSP kernels (lt2_reflect_glass_shade_bsp.comp,
// lt2_reflect_water_shade_bsp.comp).
//
// Architecture (zero rayQueryEXT in all paths):
//   - Fast Path 0: pre-material_environment multi-LOD SHaRC lookup (0 texture fetches)
//   - Fast Path 1: slope-aware 2x2 tangent-plane bilinear SHaRC + fine/coarse albedo detail ratio
//   - Fast Path 2: shadowless 2-sample Light-BVH + analytic sky SH + sun + shadowless changing lights
//
// Expects lt2_common.glsl and lt2_reflect.glsl (with LT2_REFLECT_BSP_ONLY, LT2_REFLECT_PT_ONLY,
// LT2_REFLECT_GLASS_FAST) to be included before this header.
#ifndef LT2_REFLECT_BSP_SHARC_GLSL
#define LT2_REFLECT_BSP_SHARC_GLSL

#include "lt2_weather_surface.glsl"

#ifndef PBR_DOMAIN_SENV
#define PBR_DOMAIN_SENV 1u
#endif
#ifndef PBR_MAT_VALID
#define PBR_MAT_VALID (1u << 0u)
#endif
#ifndef PBR_MAT_HAS_ALBEDO_MAP
#define PBR_MAT_HAS_ALBEDO_MAP (1u << 5u)
#endif
#ifndef PBR_MAT_HAS_DETAIL_MAP
#define PBR_MAT_HAS_DETAIL_MAP (1u << 6u)
#endif
#ifndef PBR_MAT_HAS_DETAIL2_MAP
#define PBR_MAT_HAS_DETAIL2_MAP (1u << 7u)
#endif
#ifndef PBR_MAT_HAS_ILLUM_MAP
#define PBR_MAT_HAS_ILLUM_MAP (1u << 15u)
#endif
#ifndef PBR_MAT_ILLUM_UNFILTERED
#define PBR_MAT_ILLUM_UNFILTERED (1u << 16u)
#endif
#ifndef PBR_MAT_HAS_RADIOSITY_EMIT
#define PBR_MAT_HAS_RADIOSITY_EMIT (1u << 27u)
#endif
#ifndef PBR_MAT_CAN_SHARC_CACHE
#define PBR_MAT_CAN_SHARC_CACHE (1u << 28u)
#endif
#ifndef PBR_MAT_HAS_TEX_ANIM
#define PBR_MAT_HAS_TEX_ANIM (1u << 31u)
#endif

struct ReflectBspConfig
{
    bool fp0_require_footprint; // true: require wide >= cell_sz (or frosted >= fp0_dist_min); false: direct dist/wide/alpha gate
    float fp0_dist_min;         // distance threshold (wu) for Fast Path 0 (frosted glass: 4.0, water: 3.0)
    float fp0_wide_ratio;       // footprint-to-cell ratio for Fast Path 0 (glass: 0.85 matches FP1 detail gate, water: 0.45)
    float fp0_alpha_min;        // roughness threshold for Fast Path 0 (glass: 0.06, water: 0.04)
    float fp1_dist_min;         // minimum hit distance (wu) for Fast Path 1 bilinear SHaRC (glass: 0.05, water: 0.15)
    float lod2_dist_min;        // minimum hit distance (wu) for LOD+2 SHaRC cascade (glass: 0.0, water: 4.0)
    uint sharc_max_age;         // static cell eviction age (96; dynamic cells capped at 32)
    float fp2_sun_scale;        // conservative shadowless FP2 sun weight (glass: 0.20, water: 0.55)
    bool fp2_soft_clamp;        // true on undenoised glass to bound shadowless FP2 misses against SHaRC
};

const ReflectBspConfig REFLECT_BSP_CFG_GLASS = ReflectBspConfig(true, 4.0, 0.85, 0.06, 0.05, 0.0, 180u, 0.20, true);
const ReflectBspConfig REFLECT_BSP_CFG_WATER = ReflectBspConfig(false, 3.0, 0.45, 0.04, 0.15, 4.0, 96u, 0.55, false);

// High-hit-rate, flicker-free SHaRC cell probe for reflected static BSP:
// - Accepts static off-screen ceiling/cliff/wall cells up to max_age_static (96, matching SHaRC
//   eviction lifetime) so reflections don't miss SHaRC on sporadically bounced geometry.
// - Accepts fast-reacting dynamic cells (sharc_has_dynamic) up to min(max_age_static, 32u) instead
//   of hard-evicting at age 5 into shadowless Fast Path 2 (lt2_pt_sharc_resolve keeps next_dyn
//   set through age 5, so age <= 4 created a 1-frame flash at age 5 and strobe on off-screen
//   corridor ceilings near dynamic lights).
// - Outputs history_n so callers can confidence-blend immature cells (n < 12) against their
//   converged parent LOD cell instead of exposing raw 2-sample MC variance on undenoised glass.
bool reflect_bsp_sharc_probe_cell_n(ivec3 grid, uint norm_bin, uint ulod, uint min_samples,
    uint max_age_static, out vec3 rad, out uint out_n)
{
    return sharc_probe_cell_ro(grid, norm_bin, ulod, min_samples, max_age_static, false, rad, out_n);
}

bool reflect_bsp_sharc_probe_cell(ivec3 grid, uint norm_bin, uint ulod, uint min_samples,
    uint max_age_static, out vec3 rad)
{
    uint unused_n;
    return reflect_bsp_sharc_probe_cell_n(grid, norm_bin, ulod, min_samples, max_age_static, rad, unused_n);
}

// Probe primary normal bin first; on 45-degree beveled Forerunner hallway slopes/columns,
// fall back to sharc_alt_normal_bin so adjacent triangles never drop into shadowless Fast Path 2.
bool reflect_bsp_sharc_probe_cell_alt_bin(ivec3 grid, uint norm_bin, bool has_alt, uint alt_bin,
    uint ulod, uint min_samples, uint max_age_static, out vec3 rad, out uint out_n, out uint hit_bin)
{
    hit_bin = norm_bin;
    if (reflect_bsp_sharc_probe_cell_n(grid, norm_bin, ulod, min_samples, max_age_static, rad, out_n))
        return true;
    if (has_alt && reflect_bsp_sharc_probe_cell_n(grid, alt_bin, ulod, min_samples, max_age_static, rad, out_n))
    {
        hit_bin = alt_bin;
        return true;
    }
    return false;
}

bool reflect_bsp_sharc_probe_cell_alt(ivec3 grid, uint norm_bin, bool has_alt, uint alt_bin,
    uint ulod, uint min_samples, uint max_age_static, out vec3 rad, out uint out_n)
{
    uint unused_bin;
    return reflect_bsp_sharc_probe_cell_alt_bin(grid, norm_bin, has_alt, alt_bin,
        ulod, min_samples, max_age_static, rad, out_n, unused_bin);
}

// Confidence-weighted parent-LOD stabilization for immature SHaRC cells (history_n < 12):
// blends low-sample fine voxels smoothly toward their converged LOD+1 parent cell and soft-caps
// single-bounce upward outliers, eliminating raw 2-sample MC strobing on undenoised glass with
// zero extra probes once a cell has converged (history_n >= 12).
vec3 reflect_bsp_sharc_stabilize(ivec3 g0, int lod, uint norm_bin, bool has_alt, uint alt_bin,
    uint max_age, vec3 c0, uint n0)
{
    if (n0 >= 12u || lod >= SHARC_MAX_LOD)
        return c0;
    ivec3 gp = g0 >> 1;
    vec3 cp;
    uint np;
    if (!reflect_bsp_sharc_probe_cell_alt(gp, norm_bin, has_alt, alt_bin,
            uint(lod + 1) & 0x7u, 4u, max_age, cp, np))
        return c0;
    if (np <= n0)
        return c0;
    if (n0 < 8u)
    {
        float p_lum = lt2_luminance(cp);
        float f_lum = lt2_luminance(c0);
        float cap = max(p_lum * 2.0, 0.04);
        if (f_lum > cap)
            c0 *= cap / f_lum;
    }
    float conf = smoothstep(2.0, 12.0, float(n0));
    return mix(cp, c0, conf);
}

// Multi-LOD single-cell SHaRC lookup (LOD -> LOD+1 -> optional LOD+2) for pre-material_environment early-out.
bool reflect_bsp_sharc_single(vec3 p, vec3 face, vec3 eye, uint min_samples, uint max_age,
    bool allow_lod2, out vec3 rad)
{
    rad = vec3(0.0);
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(eye)) || any(isinf(eye)))
        return false;
    float dist = length(p - eye);
    float target_cell = max(SHARC_BASE_CELL, dist * SHARC_DIST_SCALE);
    int lod = clamp(int(floor(log2(target_cell / SHARC_BASE_CELL))), 0, SHARC_MAX_LOD);
    uint norm_bin = sharc_normal_bin(face);
    uint alt_bin = norm_bin;
    bool has_alt = sharc_alt_normal_bin(face, alt_bin);
    float cell = SHARC_BASE_CELL * exp2(float(lod));
    ivec3 g = ivec3(floor(p / cell));
    uint n0;
    if (reflect_bsp_sharc_probe_cell_alt(g, norm_bin, has_alt, alt_bin, uint(lod) & 0x7u, min_samples, max_age, rad, n0))
    {
        rad = reflect_bsp_sharc_stabilize(g, lod, norm_bin, has_alt, alt_bin, max_age, rad, n0);
        return true;
    }
    if (lod < SHARC_MAX_LOD)
    {
        lod += 1;
        cell *= 2.0;
        g = ivec3(floor(p / cell));
        if (reflect_bsp_sharc_probe_cell_alt(g, norm_bin, has_alt, alt_bin, uint(lod) & 0x7u, min_samples, max_age, rad, n0))
        {
            rad = reflect_bsp_sharc_stabilize(g, lod, norm_bin, has_alt, alt_bin, max_age, rad, n0);
            return true;
        }
    }
    if (allow_lod2 && lod < SHARC_MAX_LOD)
    {
        lod += 1;
        cell *= 2.0;
        g = ivec3(floor(p / cell));
        if (reflect_bsp_sharc_probe_cell_alt(g, norm_bin, has_alt, alt_bin, uint(lod) & 0x7u, max(min_samples >> 1u, 4u), max_age, rad, n0))
        {
            rad = reflect_bsp_sharc_stabilize(g, lod, norm_bin, has_alt, alt_bin, max_age, rad, n0);
            return true;
        }
    }
    return false;
}

// Evaluate slope-aware 2x2 tangent-plane bilinear SHaRC at a single LOD:
// - Probes all 4 bilinear corners whenever the primary cell misses or is immature (n < 12),
//   so a single evicted or sparse off-screen cell seamlessly borrows its same-LOD neighbors
//   instead of dropping into unshadowed Fast Path 2 or empty LOD+1.
// - Falls back to opposite-side cardinal tangent neighbors (-du/-dv) if all 4 corners miss.
// - Stabilizes immature corners against LOD+1 when populated AND against converged same-LOD
//   tangent neighbors when LOD+1 is empty (normal on stationary cameras where bounce rays only
//   write lod_bias == 0), capping single-voxel upward outliers cleanly.
bool reflect_bsp_sharc_eval_lod(vec3 p, vec3 face, int lod, uint norm_bin, bool has_alt, uint alt_bin,
    uint min_samples, uint max_age, bool allow_miss_recovery, out vec3 rad, out float cell_sz)
{
    rad = vec3(0.0);
    float cell = SHARC_BASE_CELL * exp2(float(lod));
    cell_sz = cell;
    uint ulod = uint(lod) & 0x7u;
    vec3 pf = p / cell;
    ivec3 g0 = ivec3(floor(pf));

    vec3 col[4];
    uint cn[4] = uint[4](0u, 0u, 0u, 0u);
    bool ch[4] = bool[4](false, false, false, false);
    uint hit_bin = norm_bin;

    ch[0] = reflect_bsp_sharc_probe_cell_alt_bin(g0, norm_bin, has_alt, alt_bin, ulod, min_samples, max_age,
        col[0], cn[0], hit_bin);
    if (!ch[0] && !allow_miss_recovery)
        return false;

    vec3 f = pf - vec3(g0);

    int su, sv;
    float wu, wv;
    float slope_u, slope_v;
    ivec3 du_vec, dv_vec, ddom_vec;
    float p_dom;
    if (norm_bin <= 1u)
    {
        float inv_dom = 1.0 / (abs(face.x) > 1.0e-4 ? face.x : (norm_bin == 0u ? 1.0 : -1.0));
        su = f.y >= 0.5 ? 1 : -1;
        sv = f.z >= 0.5 ? 1 : -1;
        wu = abs(f.y - 0.5);
        wv = abs(f.z - 0.5);
        slope_u = clamp(-face.y * inv_dom, -1.0, 1.0);
        slope_v = clamp(-face.z * inv_dom, -1.0, 1.0);
        du_vec = ivec3(0, su, 0);
        dv_vec = ivec3(0, 0, sv);
        ddom_vec = ivec3(1, 0, 0);
        p_dom = pf.x;
    }
    else if (norm_bin <= 3u)
    {
        float inv_dom = 1.0 / (abs(face.y) > 1.0e-4 ? face.y : (norm_bin == 2u ? 1.0 : -1.0));
        su = f.x >= 0.5 ? 1 : -1;
        sv = f.z >= 0.5 ? 1 : -1;
        wu = abs(f.x - 0.5);
        wv = abs(f.z - 0.5);
        slope_u = clamp(-face.x * inv_dom, -1.0, 1.0);
        slope_v = clamp(-face.z * inv_dom, -1.0, 1.0);
        du_vec = ivec3(su, 0, 0);
        dv_vec = ivec3(0, 0, sv);
        ddom_vec = ivec3(0, 1, 0);
        p_dom = pf.y;
    }
    else
    {
        float inv_dom = 1.0 / (abs(face.z) > 1.0e-4 ? face.z : (norm_bin == 4u ? 1.0 : -1.0));
        su = f.x >= 0.5 ? 1 : -1;
        sv = f.y >= 0.5 ? 1 : -1;
        wu = abs(f.x - 0.5);
        wv = abs(f.y - 0.5);
        slope_u = clamp(-face.x * inv_dom, -1.0, 1.0);
        slope_v = clamp(-face.y * inv_dom, -1.0, 1.0);
        du_vec = ivec3(su, 0, 0);
        dv_vec = ivec3(0, sv, 0);
        ddom_vec = ivec3(0, 0, 1);
        p_dom = pf.z;
    }

    int g0_dom = int(floor(p_dom));
    int off_u = int(floor(p_dom + float(su) * slope_u)) - g0_dom;
    int off_v = int(floor(p_dom + float(sv) * slope_v)) - g0_dom;
    int off_uv = int(floor(p_dom + float(su) * slope_u + float(sv) * slope_v)) - g0_dom;

    ivec3 cg[4] = ivec3[4](
        g0,
        g0 + du_vec + ddom_vec * off_u,
        g0 + dv_vec + ddom_vec * off_v,
        g0 + du_vec + dv_vec + ddom_vec * off_uv);
    float cw[4] = float[4](
        (1.0 - wu) * (1.0 - wv),
        wu * (1.0 - wv),
        (1.0 - wu) * wv,
        wu * wv);

    bool need_neighbors = !ch[0] || cn[0] < 12u;
    for (int i = 1; i < 4; ++i)
    {
        float w_thresh = (i == 3) ? 0.12 : 0.05;
        if (need_neighbors || cw[i] > w_thresh)
        {
            if (ch[0])
                ch[i] = reflect_bsp_sharc_probe_cell_n(cg[i], hit_bin, ulod, 2u, max_age, col[i], cn[i]);
            else
                ch[i] = reflect_bsp_sharc_probe_cell_alt(cg[i], norm_bin, has_alt, alt_bin, ulod, 2u, max_age, col[i], cn[i]);
        }
    }

    uint valid_mask = (ch[0] ? 1u : 0u) | (ch[1] ? 2u : 0u) | (ch[2] ? 4u : 0u) | (ch[3] ? 8u : 0u);
    if (valid_mask == 0u)
    {
        // Opposite-side cardinal tangent recovery before cascading to coarser LOD.
        int off_mu = int(floor(p_dom - float(su) * slope_u)) - g0_dom;
        int off_mv = int(floor(p_dom - float(sv) * slope_v)) - g0_dom;
        vec3 fb_sum = vec3(0.0);
        float fb_w = 0.0;
        vec3 cm;
        uint nm;
        ivec3 gm_u = g0 - du_vec + ddom_vec * off_mu;
        if (reflect_bsp_sharc_probe_cell_alt(gm_u, norm_bin, has_alt, alt_bin, ulod, 2u, max_age, cm, nm))
        {
            cm = reflect_bsp_sharc_stabilize(gm_u, lod, norm_bin, has_alt, alt_bin, max_age, cm, nm);
            float wm = mix(0.25, 1.0, smoothstep(2.0, 12.0, float(nm)));
            fb_sum += cm * wm;
            fb_w += wm;
        }
        ivec3 gm_v = g0 - dv_vec + ddom_vec * off_mv;
        if (reflect_bsp_sharc_probe_cell_alt(gm_v, norm_bin, has_alt, alt_bin, ulod, 2u, max_age, cm, nm))
        {
            cm = reflect_bsp_sharc_stabilize(gm_v, lod, norm_bin, has_alt, alt_bin, max_age, cm, nm);
            float wm = mix(0.25, 1.0, smoothstep(2.0, 12.0, float(nm)));
            fb_sum += cm * wm;
            fb_w += wm;
        }
        if (fb_w > 0.0)
        {
            rad = fb_sum / fb_w;
            return true;
        }
        return false;
    }

    vec3 conv_sum = vec3(0.0);
    float conv_w = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        if (!ch[i])
            continue;
        if (cn[i] < 12u)
            col[i] = reflect_bsp_sharc_stabilize(cg[i], lod, ch[0] ? hit_bin : norm_bin, !ch[0] && has_alt, alt_bin,
                max_age, col[i], cn[i]);
        else
        {
            float w_ref = max(cw[i], 0.05);
            conv_sum += col[i] * w_ref;
            conv_w += w_ref;
        }
    }

    float conv_lum = conv_w > 0.0 ? lt2_luminance(conv_sum / conv_w) : -1.0;
    vec3 rad_sum = vec3(0.0);
    float w_sum = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        if (!ch[i])
            continue;
        if (conv_lum >= 0.0 && cn[i] < 8u)
        {
            float lum_i = lt2_luminance(col[i]);
            float cap = max(conv_lum * 2.0, 0.04);
            if (lum_i > cap)
                col[i] *= cap / lum_i;
        }
        float w_base = ch[0] ? cw[i] : max(cw[i], 0.05);
        float w_conf = mix(0.25, 1.0, smoothstep(2.0, 12.0, float(cn[i])));
        float w_eff = w_base * w_conf;
        rad_sum += col[i] * w_eff;
        w_sum += w_eff;
    }

    if (!(w_sum > 0.0))
        return false;
    rad = rad_sum / w_sum;
    return true;
}

// Deterministic slope-aware 2x2 tangent-plane bilinear SHaRC with multi-LOD cascade (LOD -> LOD+1 -> optional LOD+2),
// 45-degree alt-normal-bin recovery, same-LOD tangent recovery, and confidence-weighted stabilization.
bool reflect_bsp_sharc_bilinear(vec3 p, vec3 face, vec3 eye, uint min_samples, uint max_age,
    bool allow_lod2, out vec3 rad, out float cell_sz)
{
    rad = vec3(0.0);
    cell_sz = SHARC_BASE_CELL;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(eye)) || any(isinf(eye)))
        return false;

    float dist = length(p - eye);
    float target_cell = max(SHARC_BASE_CELL, dist * SHARC_DIST_SCALE);
    int lod = clamp(int(floor(log2(target_cell / SHARC_BASE_CELL))), 0, SHARC_MAX_LOD);
    uint norm_bin = sharc_normal_bin(face);
    uint alt_bin = norm_bin;
    bool has_alt = sharc_alt_normal_bin(face, alt_bin);

    if (reflect_bsp_sharc_eval_lod(p, face, lod, norm_bin, has_alt, alt_bin, max(min_samples, 6u), max_age, true, rad, cell_sz))
        return true;
    if (lod < SHARC_MAX_LOD &&
        reflect_bsp_sharc_eval_lod(p, face, lod + 1, norm_bin, has_alt, alt_bin, 6u, max_age, false, rad, cell_sz))
        return true;
    if (allow_lod2 && lod + 1 < SHARC_MAX_LOD &&
        reflect_bsp_sharc_eval_lod(p, face, lod + 2, norm_bin, has_alt, alt_bin, 4u, max_age, false, rad, cell_sz))
        return true;
    return false;
}

bool reflect_bsp_sharc_bilinear(vec3 p, vec3 face, vec3 eye, uint min_samples, uint max_age, out vec3 rad)
{
    float cell_sz;
    return reflect_bsp_sharc_bilinear(p, face, eye, min_samples, max_age, false, rad, cell_sz);
}

// Lean zero-rayQueryEXT deterministic 2-sample Light-BVH static-lamp fallback for rare SHaRC misses
// (never-visited corners). Applies smooth distance occlusion damping so unshadowed adjacent-room
// lamps cannot bleed through solid hallway walls and flash against neighboring SHaRC cells.
vec3 reflect_bsp_static_lamps_fallback(vec3 p, vec3 face, vec3 shaded, out vec3 indirect_fill)
{
    indirect_fill = vec3(0.0);
    const uint LAMPS_BUF = LT2_BUFFER_OWN_STILL + 1;
    const uint GRID_BUF = LT2_BUFFER_OWN_MOVERS + 0;
    uint count = lt2_buffers[LAMPS_BUF].words[0u];
    if (count == 0u || count > 65535u)
        return vec3(0.0);
    if (lt2_buffers[GRID_BUF].words[0u] != LT2_LAMP_BVH_MAGIC ||
        lt2_buffers[GRID_BUF].words[1u] != count ||
        lt2_buffers[GRID_BUF].words[2u] == 0u)
        return vec3(0.0);

    vec3 top0_e = vec3(0.0), top1_e = vec3(0.0);
    float top0_lum = 0.0, top1_lum = 0.0;
    uint seen0 = 0xFFFFFFFFu;
    for (int s = 0; s < 2; ++s)
    {
        float u = (float(s) + 0.5) * 0.5;
        float pdf = 0.0;
        uint k = lt2_reflect_bvh_draw(GRID_BUF, p, face, true, u, pdf);
        if (k >= count || !(pdf > 0.0) || k == seen0)
            continue;
        seen0 = k;
        vec3 y;
        vec3 lamp_e = lt2_pt_reflect_lamp_e(k, p, face, shaded, y);
        float raw_lum = lt2_luminance(lamp_e);
        if (!(raw_lum > 1.0e-4))
            continue;
        vec3 d_lamp = y - p;
        float occ = 1.0 / (1.0 + 0.03 * dot(d_lamp, d_lamp));
        float weight = clamp(1.0 / max(2.0 * pdf, 1.0e-3), 1.0, 1.4) * occ;
        lamp_e *= weight;
        float lum = raw_lum * weight;
        indirect_fill += lamp_e;
        if (lum > top0_lum)
        {
            top1_e = top0_e;
            top1_lum = top0_lum;
            top0_e = lamp_e;
            top0_lum = lum;
        }
        else if (lum > top1_lum)
        {
            top1_e = lamp_e;
            top1_lum = lum;
        }
    }
    return top0_e + top1_e * 0.72;
}

// Pure-VALU degree-5 minimax gamma 2.2 on [0, 1] (0 SFU ops, max error 0.000317, exact 0->0 & 1->1).
vec3 reflect_bsp_fast_gamma22(vec3 x)
{
    vec3 c = max(x, vec3(0.0));
    if (any(greaterThan(c, vec3(1.0))))
        return pow(c, vec3(2.2));
    vec3 c2 = c * c;
    vec3 even = -0.62777650 * c2 + 0.58517456;
    vec3 odd = 0.21175447 * c2 + 0.83084750;
    return c2 * (even + c * odd);
}

// Wave 68B: Canonical LT2_BUFFER_PBR_MATERIALS environment detail-ratio + emission evaluator
// for SHaRC Fast Path 1 (with HIT_EVALS strictly as !pbr_valid fallback).
// Keeps full 16x AF textureGrad on fine albedo, uses 1:1 isotropic single-tap textureGrad for
// coarse SHaRC-cell albedo, skips pass.owners.y UV offset on static walls, and skips TBN/bump/spec.
void reflect_bsp_env_detail_em(uint material, bool pbr_valid, uint pbr_hdr, uint pbr_flags,
    uint bits, vec2 st, vec2 dx, vec2 dy, float sharc_cell, float wide,
    bool need_detail, bool has_em, out vec3 detail_ratio, out vec3 emission_scaled)
{
    detail_ratio = vec3(1.0);
    emission_scaled = vec3(0.0);

    bool has_illum = pbr_valid ? ((pbr_flags & PBR_MAT_HAS_ILLUM_MAP) != 0u) : has_em;
    bool has_rad = pbr_valid && ((pbr_flags & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u);
    if (!need_detail && !has_illum && !has_rad)
        return;

    vec2 base = st;
    uint type;
    uint detail_fn;
    uint slot0;
    uint slot1 = 0u;
    uint slot2 = 0u;
    bool has_albedo = true;
    bool has_detail = true;
    bool has_detail2 = true;
    vec2 s1 = vec2(1.0);
    vec2 s2 = vec2(1.0);

    if (pbr_valid)
    {
        if ((pbr_flags & PBR_MAT_HAS_TEX_ANIM) != 0u)
        {
            uint frame = pass.owners.y + material * 8u;
            base += vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
        }
        type = (pbr_hdr >> 6u) & 3u;
        detail_fn = (pbr_hdr >> 24u) & 3u;
        has_albedo = (pbr_flags & PBR_MAT_HAS_ALBEDO_MAP) != 0u;
        has_detail = (pbr_flags & PBR_MAT_HAS_DETAIL_MAP) != 0u;
        has_detail2 = (pbr_flags & PBR_MAT_HAS_DETAIL2_MAP) != 0u;
        uint w2 = LT2_PBR_WORD(material, 2u);
        slot0 = w2 & 0xFFFFu;
        slot1 = w2 >> 16u;
        slot2 = LT2_PBR_WORD(material, 3u) & 0xFFFFu;
    }
    else
    {
        uint at = HIT_EVALS + material * 32u;
        uint frame = pass.owners.y + material * 8u;
        base += vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
        type = (bits >> 4u) & 3u;
        detail_fn = (bits >> 6u) & 3u;
        slot0 = table.words[at + 2u];
        slot1 = table.words[at + 3u];
        slot2 = table.words[at + 4u];
    }

    bool need_details = !(type == 0u && detail_fn != 1u) && (has_detail || has_detail2);
    vec4 t0 = has_albedo ? eval_texel(slot0, base, dx, dy, false) : vec4(1.0);
    vec3 r0 = t0.rgb;
    vec4 det_neutral = (detail_fn == 1u) ? vec4(1.0) : vec4(0.5, 0.5, 0.5, 1.0);
    if (need_details)
    {
        if (pbr_valid)
        {
            if (has_detail)
                s1 = vec2(uintBitsToFloat(LT2_PBR_WORD(material, 16u)), uintBitsToFloat(LT2_PBR_WORD(material, 17u)));
            if (has_detail2)
                s2 = vec2(uintBitsToFloat(LT2_PBR_WORD(material, 18u)), uintBitsToFloat(LT2_PBR_WORD(material, 19u)));
        }
        else
        {
            uint at = HIT_EVALS + material * 32u;
            s1 = vec2(uintBitsToFloat(table.words[at + 10u]), uintBitsToFloat(table.words[at + 11u]));
            s2 = vec2(uintBitsToFloat(table.words[at + 12u]), uintBitsToFloat(table.words[at + 13u]));
        }
        if (type == 0u && has_detail && !has_detail2)
        {
            vec4 t1 = eval_texel(slot1, base * s1, dx * s1, dy * s1, false);
            r0 = detail_function(detail_fn, t0.rgb, t1.rgb);
        }
        else
        {
            vec4 t1 = has_detail ? eval_texel(slot1, base * s1, dx * s1, dy * s1, false) : det_neutral;
            vec4 t2 = has_detail2 ? eval_texel(slot2, base * s2, dx * s2, dy * s2, false) : det_neutral;
            if (type == 0u)
                r0 = detail_function(detail_fn, t0.rgb, reg((1.0 - t2.a) * t2.rgb + t2.a * t1.rgb));
            else
                r0 = detail_function(detail_fn, t0.rgb, reg((1.0 - t0.a) * t2.rgb + t0.a * t1.rgb));
        }
    }
    vec3 tex_res = clamp(r0, 0.0, 1.0);

    if (need_detail)
    {
        float cell_scale = clamp(sharc_cell / max(wide, 1.0e-4), 1.0, 64.0);
        vec2 cdx = dx * cell_scale, cdy = dy * cell_scale;
        float c_r = sqrt(sqrt(max(dot(cdx, cdx) * dot(cdy, cdy), 0.0)));
        if (!(c_r > 1.0e-6))
            c_r = max(length(cdx), length(cdy));
        vec2 iso_x = vec2(c_r, 0.0), iso_y = vec2(0.0, c_r);
        vec4 t0c = has_albedo ? eval_texel(slot0, base, iso_x, iso_y, false) : vec4(1.0);
        vec3 r0c = t0c.rgb;
        if (need_details)
        {
            if (type == 0u && has_detail && !has_detail2)
            {
                vec4 t1c = eval_texel(slot1, base * s1, iso_x * s1, iso_y * s1, false);
                r0c = detail_function(detail_fn, t0c.rgb, t1c.rgb);
            }
            else
            {
                vec4 t1c = has_detail ? eval_texel(slot1, base * s1, iso_x * s1, iso_y * s1, false) : det_neutral;
                vec4 t2c = has_detail2 ? eval_texel(slot2, base * s2, iso_x * s2, iso_y * s2, false) : det_neutral;
                if (type == 0u)
                    r0c = detail_function(detail_fn, t0c.rgb, reg((1.0 - t2c.a) * t2c.rgb + t2c.a * t1c.rgb));
                else
                    r0c = detail_function(detail_fn, t0c.rgb, reg((1.0 - t0c.a) * t2c.rgb + t0c.a * t1c.rgb));
            }
        }
        vec3 albedo_fine, albedo_coarse;
        if (pbr_valid)
        {
            vec2 bt_rg = unpackHalf2x16(LT2_PBR_WORD(material, 12u));
            vec2 bt_bi = unpackHalf2x16(LT2_PBR_WORD(material, 13u));
            vec3 base_tint = vec3(bt_rg, bt_bi.x);
            albedo_fine = clamp(base_tint * reflect_bsp_fast_gamma22(tex_res), vec3(0.0), vec3(1.0));
            albedo_coarse = clamp(base_tint * reflect_bsp_fast_gamma22(clamp(r0c, 0.0, 1.0)), vec3(0.0), vec3(1.0));
        }
        else
        {
            uint at = HIT_EVALS + material * 32u;
            vec3 mat_col = eval_color(table.words[at + 19u]).rgb;
            albedo_fine = reflect_bsp_fast_gamma22(clamp(mat_col * tex_res, 0.0, 1.0));
            albedo_coarse = reflect_bsp_fast_gamma22(clamp(mat_col * clamp(r0c, 0.0, 1.0), 0.0, 1.0));
        }
        detail_ratio = clamp((albedo_fine + vec3(0.02)) / (albedo_coarse + vec3(0.02)), vec3(0.0), vec3(2.5));
    }

    if (has_illum || has_rad)
    {
        if (pbr_valid)
        {
            vec3 illum = vec3(0.0);
            bool has_si_color = false;
            if (has_illum)
            {
                uint illum_slot = LT2_PBR_WORD(material, 5u) >> 16u;
                float iscale = uintBitsToFloat(LT2_PBR_WORD(material, 24u));
                vec4 i1 = eval_texel_mask(illum_slot, base * iscale, dx * iscale, dy * iscale,
                    (pbr_flags & PBR_MAT_ILLUM_UNFILTERED) != 0u);
                uint frame = pass.owners.y + material * 8u;
                vec3 primary = eval_color(table.words[frame + 3u]).rgb;
                vec3 secondary = eval_color(table.words[frame + 4u]).rgb;
                float plasma = eval_color(table.words[frame + 5u]).a;
                vec3 plasma_on = unpackUnorm4x8(LT2_PBR_WORD(material, 27u)).rgb;
                vec3 plasma_off = unpackUnorm4x8(LT2_PBR_WORD(material, 28u)).rgb;
                has_si_color = any(greaterThan(primary + secondary + plasma_on + plasma_off, vec3(1.0e-3)));
                float a0 = reg(plasma + 0.5 - i1.a), b0 = reg(i1.a + 0.5 - plasma);
                float a1 = reg(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0));
                float a2 = reg(a1 * a1);
                float band = a2 >= 0.5 ? reg((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0)) : 0.0;
                vec3 r1 = reg(i1.r * primary + i1.g * secondary);
                vec3 plasma_color = reg(plasma_on * band + plasma_off);
                illum = clamp(reg(plasma_color * i1.b + r1), 0.0, 1.0);
                emission_scaled = reflect_bsp_fast_gamma22(illum * tex_res) * lt2_material_emission_scale(material);
            }
            if (has_rad)
            {
                vec2 er_rg = unpackHalf2x16(LT2_PBR_WORD(material, 25u));
                vec2 er_bs = unpackHalf2x16(LT2_PBR_WORD(material, 26u));
                vec3 rad = max(vec3(er_rg, er_bs.x), vec3(0.0));
                if (any(greaterThan(rad, vec3(0.0))))
                {
                    float tex_g = clamp(dot(tex_res, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
                    float si_peak = max(illum.r, max(illum.g, illum.b));
                    float pat = has_si_color
                        ? pow(clamp(si_peak * mix(0.25, 1.18, tex_g), 0.0, 1.25), 1.45)
                        : mix(0.10, 1.18, pow(tex_g, 1.35));
                    vec3 tex_tint = tex_g > 1.0e-3
                        ? mix(vec3(1.0), clamp(tex_res / tex_g, 0.55, 1.35), 0.35)
                        : vec3(1.0);
                    emission_scaled = rad * pat * tex_tint;
                }
            }
        }
        else
        {
            uint at = HIT_EVALS + material * 32u;
            uint frame = pass.owners.y + material * 8u;
            float iscale = uintBitsToFloat(table.words[at + 18u]);
            vec4 i1 = eval_texel_mask(table.words[at + 7u], base * iscale, dx * iscale, dy * iscale,
                (bits & EVAL_SELF_ILLUMINATION_UNFILTERED) != 0u);
            vec3 primary = eval_color(table.words[frame + 3u]).rgb;
            vec3 secondary = eval_color(table.words[frame + 4u]).rgb;
            float plasma = eval_color(table.words[frame + 5u]).a;
            vec3 plasma_on = eval_color(table.words[at + 20u]).rgb;
            vec3 plasma_off = eval_color(table.words[at + 21u]).rgb;
            float a0 = reg(plasma + 0.5 - i1.a), b0 = reg(i1.a + 0.5 - plasma);
            float a1 = reg(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0));
            float a2 = reg(a1 * a1);
            float band = a2 >= 0.5 ? reg((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0)) : 0.0;
            vec3 r1 = reg(i1.r * primary + i1.g * secondary);
            vec3 plasma_color = reg(plasma_on * band + plasma_off);
            vec3 illum = clamp(reg(plasma_color * i1.b + r1), 0.0, 1.0);
            emission_scaled = reflect_bsp_fast_gamma22(illum * tex_res) * lt2_material_emission_scale(material);
        }
    }
}

// Specialized zero-rayQueryEXT BSP reflection shader (Wave 47A SHaRC-first architecture):
// Reads 1-word precomputed face normal & material ID BEFORE decoding any vertex attributes
// or material textures; resolves 95-98% of hits via Fast Path 0 (0 vertices, 0 textures) or
// Fast Path 1 (0 TBN/bump/specular, lazy fine/coarse albedo only when wide < 0.85 * cell).
vec3 reflect_bsp_shade(vec3 origin, vec3 ray_dir, vec2 cone, uint refl_flags, float alpha,
    Committed c, vec3 through, ReflectBspConfig cfg)
{
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint attributes = table.words[record + 1u];
    if (attributes == 0u)
        return vec3(0.0);

    uint primitive = c.primitive + (c.geometry == 1 ? table.words[record + 3u] : 0u);
    uint materials = table.words[record + 2u];
    uint material_word = table.words[materials + (primitive >> 1u)];
    uint material = (material_word >> ((primitive & 1u) << 4u)) & 0xFFFFu;
    uint triangles = (attributes - table.words[record]) / 3u;
    uint face_at = materials + (triangles + 1u) / 2u + ((materials - attributes) >> 1u);
    vec3 n = lt2_unfold(unpackSnorm2x16(table.words[face_at + primitive]));
    float side = dot(n, ray_dir) > 0.0 ? -1.0 : 1.0;
    n *= side;

    vec3 p = origin + ray_dir * c.t;
    float wide = cone.x + cone.y * c.t;
    bool pt_sharc = (refl_flags & LT2_REFLECT_PT_SHARC) != 0u;

    if (pt_sharc)
    {
        uint pbr_hdr = (material < LT2_MATERIALS_MOST) ? LT2_PBR_WORD(material, 0u) : 0u;
        uint pbr_flags = (material < LT2_MATERIALS_MOST) ? LT2_PBR_WORD(material, 1u) : 0u;
        bool pbr_valid = (pbr_flags & PBR_MAT_VALID) != 0u;
        uint ev_bits = 0u;
        bool is_env;
        bool has_em;
        if (pbr_valid)
        {
            is_env = (pbr_hdr & 7u) == PBR_DOMAIN_SENV;
            has_em = ((pbr_flags & (PBR_MAT_HAS_RADIOSITY_EMIT | PBR_MAT_HAS_ILLUM_MAP)) != 0u) ||
                ((pbr_flags & PBR_MAT_CAN_SHARC_CACHE) == 0u);
        }
        else
        {
            ev_bits = table.words[HIT_EVALS + material * 32u + 1u];
            is_env = (ev_bits & 15u) == EVAL_CLASS_ENVIRONMENT;
            has_em = (ev_bits & EVAL_SELF_ILLUMINATION) != 0u;
        }

        // Fast Path 0: zero-vertex, zero-texture single-cell SHaRC for rough/distant non-emissive hits
        // ONLY when the ray cone genuinely covers > 1.25x a SHaRC cell (never magnify raw voxels).
        if (!has_em && (!cfg.fp0_require_footprint || wide >= SHARC_BASE_CELL || alpha >= cfg.fp0_alpha_min))
        {
            float cell_sz = sharc_cell_size(p, pass.camera[0].xyz);
            bool a_hit = alpha >= cfg.fp0_alpha_min;
            bool t_fp0 = c.t >= max(cfg.fp0_dist_min, 1.5 * cell_sz);
            bool w_ratio = wide >= max(cfg.fp0_wide_ratio, 1.25) * cell_sz;
            bool fp0_ok = t_fp0 && w_ratio && (!cfg.fp0_require_footprint || a_hit);
            if (fp0_ok)
            {
                uint min_n = cfg.fp0_require_footprint ? 16u : 12u;
                vec3 cached_rad;
                if (reflect_bsp_sharc_single(p, n, pass.camera[0].xyz, min_n, cfg.sharc_max_age,
                        c.t >= cfg.lod2_dist_min, cached_rad))
                {
                    vec3 radiance = max(cached_rad, vec3(0.0)) * through;
                    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
                }
            }
        }

        // Fast Path 1: pre-material_environment slope-aware 2x2 tangent-plane bilinear SHaRC.
        // Skips ALL vertex loads & textures when !has_em && wide >= 0.85 * sharc_cell, and skips
        // TBN / vertex normals / bump / specular / roughness even when fine detail_ratio runs.
        if (is_env && c.t >= cfg.fp1_dist_min)
        {
            vec3 sharc_rad;
            float sharc_cell;
            if (reflect_bsp_sharc_bilinear(p, n, pass.camera[0].xyz, 2u, cfg.sharc_max_age,
                    c.t >= cfg.lod2_dist_min, sharc_rad, sharc_cell))
            {
                bool need_detail = (wide < 0.85 * sharc_cell);
                if (!need_detail && !has_em)
                {
                    vec3 radiance = max(sharc_rad, vec3(0.0)) * through;
                    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
                }
                uint corners = table.words[record] + primitive * 3u;
                uint positions = materials + (triangles + 1u) / 2u;
                uint i0 = table.words[corners + 0u];
                uint i1 = table.words[corners + 1u];
                uint i2 = table.words[corners + 2u];
                vec2 uv[3];
                uv[0] = vec2(uintBitsToFloat(table.words[attributes + i0 * 6u]), uintBitsToFloat(table.words[attributes + i0 * 6u + 1u]));
                uv[1] = vec2(uintBitsToFloat(table.words[attributes + i1 * 6u]), uintBitsToFloat(table.words[attributes + i1 * 6u + 1u]));
                uv[2] = vec2(uintBitsToFloat(table.words[attributes + i2 * 6u]), uintBitsToFloat(table.words[attributes + i2 * 6u + 1u]));
                uint w0 = positions + i0 * 3u;
                uint w1 = positions + i1 * 3u;
                uint w2 = positions + i2 * 3u;
                vec3 pos0 = uintBitsToFloat(uvec3(table.words[w0], table.words[w0 + 1u], table.words[w0 + 2u]));
                vec3 pos1 = uintBitsToFloat(uvec3(table.words[w1], table.words[w1 + 1u], table.words[w1 + 2u]));
                vec3 pos2 = uintBitsToFloat(uvec3(table.words[w2], table.words[w2 + 1u], table.words[w2 + 2u]));
                vec2 b = c.barycentrics;
                vec2 st = uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y;
                vec2 dx, dy;
                cone_footprint(ray_dir, wide, pos1 - pos0, pos2 - pos0, uv, dx, dy);
                vec3 detail_ratio, emission_scaled;
                reflect_bsp_env_detail_em(material, pbr_valid, pbr_hdr, pbr_flags, ev_bits, st, dx, dy,
                    sharc_cell, wide, need_detail, has_em, detail_ratio, emission_scaled);
                vec3 radiance = (emission_scaled + max(sharc_rad, vec3(0.0)) * detail_ratio) * through;
                return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
            }
        }
    }

    // Fast Path 2: bounded shadowless fallback for rare unvisited SHaRC misses / non-env BSP, 0 rayQueryEXT.
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!lt2_hit_surface_bsp(c, material, st, uv, position, tbn))
        return vec3(0.0);
    vec3 interpolated = tbn[2] * (dot(tbn[2], n) < 0.0 ? -1.0 : 1.0);
    vec2 dx, dy;
    cone_footprint(ray_dir, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    Material m = material_environment(material, st, dx, dy, tbn, ray_dir, pass.owners.y);
    vec3 albedo, emission, shaded = interpolated;
    if (m.known)
    {
        albedo = m.diffuse;
        emission = m.emission;
        vec3 bumped = m.normal * side;
        if (dot(bumped, n) > 0.0)
            shaded = bumped;
    }
    else
        lt2_material_approximate(HIT_MATERIALS + (material << 4), st, dx, dy, albedo, emission);

    vec3 emission_scaled = emission * lt2_material_emission_scale(material);
    bool suns = (refl_flags & LT2_REFLECT_SUN_AT_HIT) != 0u;
    float roof_sky = 1.0;
    if (suns && pass.weather_params.x >= 0.5 && pass.weather_roof.z > 0.0 &&
        textureSize(lt2_float[LT2_IMAGE_WEATHER_ROOF], 0).x >= 64)
    {
        vec2 roof_uv = (p.xy - pass.weather_roof.xy) * pass.weather_roof.z;
        if (all(greaterThanEqual(roof_uv, vec2(0.035))) && all(lessThan(roof_uv, vec2(0.965))))
            roof_sky = lt2_weather_sky_exposure(p);
    }
    vec3 lamp_fill = vec3(0.0);
    vec3 e = reflect_bsp_static_lamps_fallback(p, n, shaded, lamp_fill);
    e += min(lamp_fill * 0.16, vec3(0.30));
    if (suns && roof_sky > 0.01)
    {
        e += lt2_sky_irradiance(shaded) * ((cfg.fp2_soft_clamp ? 0.18 : 0.35) * roof_sky);
        int sun_cnt = min(lt2_sun_count(), LT2_SUNS_MOST);
        for (int k = 0; k < sun_cnt; ++k)
        {
            Lt2Light sun = lt2_sun(k);
            vec3 sl = normalize(sun.position.xyz);
            float cs = max(dot(shaded, sl), 0.0);
            if (cs > 0.0 && dot(n, sl) > 0.0 && 2.0 * sun.extent.x <= LT2_SUN_WIDEST)
                e += sun.colour.rgb * (cs * cfg.fp2_sun_scale * roof_sky);
        }
    }
    if ((refl_flags & LT2_REFLECT_LIGHTS) != 0u)
        e += lt2_changing_at(p, n, shaded, 0u, wide, false, LT2_MASK_SUN);
    if (cfg.fp2_soft_clamp)
        e = e / (1.0 + 0.25 * lt2_luminance(max(e, vec3(0.0))));

    vec3 radiance = (emission_scaled + albedo * max(e, vec3(0.0))) * through;
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
}

#endif // LT2_REFLECT_BSP_SHARC_GLSL
