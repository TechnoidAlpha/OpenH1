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
    rad = vec3(0.0);
    out_n = 0u;
    ivec3 gc = clamp(grid, ivec3(-131072), ivec3(131071));
    uint ux = uint(gc.x) & 0x3FFFFu;
    uint uy = uint(gc.y) & 0x3FFFFu;
    uint uz = uint(gc.z) & 0x3FFFFu;
    uint key_lo = 1u | (norm_bin << 1u) | (ulod << 4u) | (ux << 7u) | ((uy & 0x7Fu) << 25u);
    uint key_hi = 1u | ((uy >> 7u) << 1u) | (uz << 12u);
    uint base_idx = pcg4d(uvec4(key_lo, key_hi, 0x53484152u, 0x43414348u)).x & SHARC_BUCKET_MASK;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (base_idx + probe) & SHARC_BUCKET_MASK;
        uint at = bucket * SHARC_WORDS_PER_BUCKET;
        if (lt2_buffers[SHARC_BUF].words[at + 0u] != key_lo)
            continue;
        if (lt2_buffers[SHARC_BUF].words[at + 1u] != key_hi)
            continue;
        uint resolved_bn = lt2_buffers[SHARC_BUF].words[at + 7u];
        uint history_n = (resolved_bn >> 24u) & 0xFFu;
        uint age = (resolved_bn >> 16u) & 0xFFu;
        uint max_age = sharc_has_dynamic(resolved_bn) ? min(max_age_static, 32u) : max_age_static;
        if (history_n < min_samples || age > max_age)
            return false;
        uint resolved_rg = lt2_buffers[SHARC_BUF].words[at + 6u];
        rad = max(sharc_unpack_radiance(resolved_rg, resolved_bn), vec3(0.0));
        out_n = history_n;
        return true;
    }
    return false;
}

bool reflect_bsp_sharc_probe_cell(ivec3 grid, uint norm_bin, uint ulod, uint min_samples,
    uint max_age_static, out vec3 rad)
{
    uint unused_n;
    return reflect_bsp_sharc_probe_cell_n(grid, norm_bin, ulod, min_samples, max_age_static, rad, unused_n);
}

// Probe primary normal bin first; on 45-degree beveled Forerunner hallway slopes/columns,
// fall back to sharc_alt_normal_bin so adjacent triangles never drop into shadowless Fast Path 2.
bool reflect_bsp_sharc_probe_cell_alt(ivec3 grid, uint norm_bin, bool has_alt, uint alt_bin,
    uint ulod, uint min_samples, uint max_age_static, out vec3 rad, out uint out_n)
{
    if (reflect_bsp_sharc_probe_cell_n(grid, norm_bin, ulod, min_samples, max_age_static, rad, out_n))
        return true;
    if (has_alt && reflect_bsp_sharc_probe_cell_n(grid, alt_bin, ulod, min_samples, max_age_static, rad, out_n))
        return true;
    return false;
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
    uint min_samples, uint max_age, out vec3 rad, out float cell_sz)
{
    rad = vec3(0.0);
    float cell = SHARC_BASE_CELL * exp2(float(lod));
    cell_sz = cell;
    uint ulod = uint(lod) & 0x7u;
    vec3 pf = p / cell;
    ivec3 g0 = ivec3(floor(pf));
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

    vec3 col[4];
    uint cn[4] = uint[4](0u, 0u, 0u, 0u);
    bool ch[4] = bool[4](false, false, false, false);

    ch[0] = reflect_bsp_sharc_probe_cell_alt(cg[0], norm_bin, has_alt, alt_bin, ulod, min_samples, max_age, col[0], cn[0]);
    bool need_neighbors = !ch[0] || cn[0] < 12u;
    for (int i = 1; i < 4; ++i)
    {
        float w_thresh = (i == 3) ? 0.12 : 0.05;
        if (need_neighbors || cw[i] > w_thresh)
            ch[i] = reflect_bsp_sharc_probe_cell_alt(cg[i], norm_bin, has_alt, alt_bin, ulod, 2u, max_age, col[i], cn[i]);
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
            col[i] = reflect_bsp_sharc_stabilize(cg[i], lod, norm_bin, has_alt, alt_bin, max_age, col[i], cn[i]);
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

    if (reflect_bsp_sharc_eval_lod(p, face, lod, norm_bin, has_alt, alt_bin, min_samples, max_age, rad, cell_sz))
        return true;
    if (lod < SHARC_MAX_LOD &&
        reflect_bsp_sharc_eval_lod(p, face, lod + 1, norm_bin, has_alt, alt_bin, 2u, max_age, rad, cell_sz))
        return true;
    if (allow_lod2 && lod + 1 < SHARC_MAX_LOD &&
        reflect_bsp_sharc_eval_lod(p, face, lod + 2, norm_bin, has_alt, alt_bin, 2u, max_age, rad, cell_sz))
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

// Specialized zero-rayQueryEXT BSP reflection shader: avoids compiling lt2_clear,
// lt2_suns_at, 32-lamp grid scans, and lt2_pt_reflect_gi_sharc into reflection BSP kernels.
vec3 reflect_bsp_shade(vec3 origin, vec3 ray_dir, vec2 cone, uint refl_flags, float alpha,
    Committed c, vec3 through, ReflectBspConfig cfg)
{
    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!lt2_hit_surface_bsp(c, material, st, uv, position, tbn))
        return vec3(0.0);

    vec3 p = origin + ray_dir * c.t;
    float wide = cone.x + cone.y * c.t;
    vec3 n = normalize(cross(position[1] - position[0], position[2] - position[0]));
    if (!(dot(n, n) > 0.5))
        n = tbn[2];
    float side = dot(n, ray_dir) > 0.0 ? -1.0 : 1.0;
    n *= side;
    vec3 interpolated = tbn[2] * (dot(tbn[2], n) < 0.0 ? -1.0 : 1.0);
    bool pt_sharc = (refl_flags & LT2_REFLECT_PT_SHARC) != 0u;

    // Fast Path 0: pre-material_environment (0 texture fetches) converged multi-LOD SHaRC lookup
    // for non-emissive BSP hits whose cone footprint already exceeds the FP1 detail_ratio gate.
    if (pt_sharc)
    {
        uint ev_bits = table.words[HIT_EVALS + material * 32u + 1u];
        if ((ev_bits & EVAL_SELF_ILLUMINATION) == 0u &&
            (!cfg.fp0_require_footprint || wide >= SHARC_BASE_CELL || alpha >= cfg.fp0_alpha_min))
        {
            float cell_sz = sharc_cell_size(p, pass.camera[0].xyz);
            bool a_hit = alpha >= cfg.fp0_alpha_min;
            bool t_fp0 = c.t >= cfg.fp0_dist_min;
            bool w_ratio = wide >= cfg.fp0_wide_ratio * cell_sz;
            bool fp0_ok = cfg.fp0_require_footprint
                ? (a_hit && ((c.t > cell_sz && wide >= cell_sz) || (t_fp0 && w_ratio)))
                : (t_fp0 || w_ratio || a_hit);
            if (fp0_ok)
            {
                uint min_n = cfg.fp0_require_footprint ? 16u : 4u;
                vec3 cached_rad;
                if (reflect_bsp_sharc_single(p, n, pass.camera[0].xyz, min_n, cfg.sharc_max_age,
                        c.t >= cfg.lod2_dist_min, cached_rad))
                {
                    vec3 radiance = max(cached_rad, vec3(0.0)) * through;
                    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
                }
            }
        }
    }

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

    // Fast Path 1: high-hit-rate slope-aware 2x2 tangent-plane bilinear SHaRC with parent-LOD
    // confidence stabilization and fine/coarse albedo detail injection, 0 rays.
    if (pt_sharc && m.known && c.t >= cfg.fp1_dist_min)
    {
        vec3 sharc_rad;
        float sharc_cell;
        if (reflect_bsp_sharc_bilinear(p, n, pass.camera[0].xyz, 2u, cfg.sharc_max_age,
                c.t >= cfg.lod2_dist_min, sharc_rad, sharc_cell))
        {
            vec3 detail_ratio = vec3(1.0);
            if (wide < 0.85 * sharc_cell)
            {
                float cell_scale = clamp(sharc_cell / max(wide, 1.0e-4), 1.0, 64.0);
                vec3 albedo_coarse = lt2_glass_coarse_albedo(material, st, dx, dy, cell_scale);
                detail_ratio = clamp((albedo + vec3(0.02)) / (albedo_coarse + vec3(0.02)), vec3(0.0), vec3(2.5));
            }
            vec3 radiance = (emission_scaled + max(sharc_rad, vec3(0.0)) * detail_ratio) * through;
            return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
        }
    }

    // Fast Path 2: bounded shadowless fallback for truly unvisited corners, 0 rayQueryEXT.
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
