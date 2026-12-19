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

struct ReflectBspConfig
{
    bool fp0_require_footprint; // true: require wide >= cell_sz (or frosted >= fp0_dist_min); false: direct dist/wide/alpha gate
    float fp0_dist_min;         // distance threshold (wu) for Fast Path 0 (frosted glass: 4.0, water: 3.0)
    float fp0_wide_ratio;       // footprint-to-cell ratio for Fast Path 0 (frosted glass: 0.55, water: 0.45)
    float fp0_alpha_min;        // roughness threshold for Fast Path 0 (glass: 0.06, water: 0.04)
    float fp1_dist_min;         // minimum hit distance (wu) for Fast Path 1 bilinear SHaRC (0.35)
    float lod2_dist_min;        // minimum hit distance (wu) for LOD+2 SHaRC cascade (6.0)
    uint sharc_max_age;         // static cell eviction age (96; dynamic cells capped at 4)
};

const ReflectBspConfig REFLECT_BSP_CFG_GLASS = ReflectBspConfig(true, 4.0, 0.55, 0.06, 0.35, 6.0, 96u);
const ReflectBspConfig REFLECT_BSP_CFG_WATER = ReflectBspConfig(false, 3.0, 0.45, 0.04, 0.35, 6.0, 96u);

// High-hit-rate SHaRC cell probe for reflected static BSP:
// - Accepts static off-screen ceiling/cliff/wall cells up to max_age_static (96, matching SHaRC
//   eviction lifetime) so reflections don't miss SHaRC on sporadically bounced geometry.
// - Accepts live fast-reacting dynamic cells (sharc_has_dynamic) while fresh (age <= 4) instead
//   of discarding SHaRC completely and stalling the warp on a Light-BVH descent.
bool reflect_bsp_sharc_probe_cell(ivec3 grid, uint norm_bin, uint ulod, uint min_samples,
    uint max_age_static, out vec3 rad)
{
    rad = vec3(0.0);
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
        uint max_age = sharc_has_dynamic(resolved_bn) ? min(max_age_static, 4u) : max_age_static;
        if (history_n < min_samples || age > max_age)
            return false;
        uint resolved_rg = lt2_buffers[SHARC_BUF].words[at + 6u];
        rad = max(sharc_unpack_radiance(resolved_rg, resolved_bn), vec3(0.0));
        return true;
    }
    return false;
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
    float cell = SHARC_BASE_CELL * exp2(float(lod));
    if (reflect_bsp_sharc_probe_cell(ivec3(floor(p / cell)), norm_bin, uint(lod) & 0x7u, min_samples, max_age, rad))
        return true;
    if (lod < SHARC_MAX_LOD)
    {
        lod += 1;
        cell *= 2.0;
        if (reflect_bsp_sharc_probe_cell(ivec3(floor(p / cell)), norm_bin, uint(lod) & 0x7u, min_samples, max_age, rad))
            return true;
    }
    if (allow_lod2 && lod < SHARC_MAX_LOD)
    {
        lod += 1;
        cell *= 2.0;
        if (reflect_bsp_sharc_probe_cell(ivec3(floor(p / cell)), norm_bin, uint(lod) & 0x7u, 2u, max_age, rad))
            return true;
    }
    return false;
}

// Deterministic slope-aware 2x2 tangent-plane bilinear SHaRC with multi-LOD cascade (LOD -> LOD+1 -> optional LOD+2).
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

    float cell = SHARC_BASE_CELL * exp2(float(lod));
    vec3 pf = p / cell;
    ivec3 g0 = ivec3(floor(pf));
    vec3 c0;
    bool hit = reflect_bsp_sharc_probe_cell(g0, norm_bin, uint(lod) & 0x7u, min_samples, max_age, c0);
    if (!hit && lod < SHARC_MAX_LOD)
    {
        lod += 1;
        cell *= 2.0;
        pf = p / cell;
        g0 = ivec3(floor(pf));
        hit = reflect_bsp_sharc_probe_cell(g0, norm_bin, uint(lod) & 0x7u, 2u, max_age, c0);
    }
    if (!hit && allow_lod2 && lod < SHARC_MAX_LOD)
    {
        lod += 1;
        cell *= 2.0;
        pf = p / cell;
        g0 = ivec3(floor(pf));
        hit = reflect_bsp_sharc_probe_cell(g0, norm_bin, uint(lod) & 0x7u, 2u, max_age, c0);
    }
    if (!hit)
        return false;

    cell_sz = cell;
    uint ulod = uint(lod) & 0x7u;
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
    float w00 = (1.0 - wu) * (1.0 - wv);
    float w10 = wu * (1.0 - wv);
    float w01 = (1.0 - wu) * wv;
    float w11 = wu * wv;
    vec3 rad_sum = c0 * w00;
    float w_sum = w00;

    if (w10 > 0.05)
    {
        int dom_off = int(floor(p_dom + float(su) * slope_u)) - g0_dom;
        vec3 c10;
        if (reflect_bsp_sharc_probe_cell(g0 + du_vec + ddom_vec * dom_off, norm_bin, ulod, 2u, max_age, c10))
        {
            rad_sum += c10 * w10;
            w_sum += w10;
        }
    }
    if (w01 > 0.05)
    {
        int dom_off = int(floor(p_dom + float(sv) * slope_v)) - g0_dom;
        vec3 c01;
        if (reflect_bsp_sharc_probe_cell(g0 + dv_vec + ddom_vec * dom_off, norm_bin, ulod, 2u, max_age, c01))
        {
            rad_sum += c01 * w01;
            w_sum += w01;
        }
    }
    if (w11 > 0.05)
    {
        int dom_off = int(floor(p_dom + float(su) * slope_u + float(sv) * slope_v)) - g0_dom;
        vec3 c11;
        if (reflect_bsp_sharc_probe_cell(g0 + du_vec + dv_vec + ddom_vec * dom_off, norm_bin, ulod, 2u, max_age, c11))
        {
            rad_sum += c11 * w11;
            w_sum += w11;
        }
    }

    rad = rad_sum / w_sum;
    return true;
}

bool reflect_bsp_sharc_bilinear(vec3 p, vec3 face, vec3 eye, uint min_samples, uint max_age, out vec3 rad)
{
    float cell_sz;
    return reflect_bsp_sharc_bilinear(p, face, eye, min_samples, max_age, false, rad, cell_sz);
}

// Lean zero-rayQueryEXT 2-sample Light-BVH static-lamp fallback for rare SHaRC misses
// (< 0.35 wu contact edges or never-visited corners).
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
        float weight = clamp(1.0 / max(2.0 * pdf, 1.0e-3), 1.0, 2.2);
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

    // Fast Path 0: pre-material_environment (0 texture fetches) multi-LOD SHaRC lookup for
    // non-emissive BSP hits.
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
                ? ((c.t > cell_sz && wide >= cell_sz) || (a_hit && t_fp0 && w_ratio))
                : (t_fp0 || w_ratio || a_hit);
            if (fp0_ok)
            {
                uint min_n = (a_hit || (!cfg.fp0_require_footprint && t_fp0)) ? 2u : 4u;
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

    // Fast Path 1: high-hit-rate slope-aware 2x2 tangent-plane bilinear SHaRC with fine/coarse
    // albedo detail injection, 0 rays.
    if (pt_sharc && m.known && c.t >= cfg.fp1_dist_min)
    {
        vec3 sharc_rad;
        float sharc_cell;
        uint min_n = (c.t >= 3.0 || alpha >= 0.04) ? 2u : 4u;
        if (reflect_bsp_sharc_bilinear(p, n, pass.camera[0].xyz, min_n, cfg.sharc_max_age,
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

    // Fast Path 2: shadowless fallback for close contact edges (< 0.35 wu) or unpopulated corners, 0 rayQueryEXT.
    bool suns = (refl_flags & LT2_REFLECT_SUN_AT_HIT) != 0u;
    vec3 lamp_fill = vec3(0.0);
    vec3 e = reflect_bsp_static_lamps_fallback(p, n, shaded, lamp_fill);
    e += min(lamp_fill * 0.16, vec3(0.36));
    if (suns)
    {
        e += lt2_sky_irradiance(shaded) * 0.35;
        int sun_cnt = min(lt2_sun_count(), LT2_SUNS_MOST);
        for (int k = 0; k < sun_cnt; ++k)
        {
            Lt2Light sun = lt2_sun(k);
            vec3 sl = normalize(sun.position.xyz);
            float cs = max(dot(shaded, sl), 0.0);
            if (cs > 0.0 && dot(n, sl) > 0.0 && 2.0 * sun.extent.x <= LT2_SUN_WIDEST)
                e += sun.colour.rgb * (cs * 0.65);
        }
    }
    if ((refl_flags & LT2_REFLECT_LIGHTS) != 0u)
        e += lt2_changing_at(p, n, shaded, 0u, wide, false, LT2_MASK_SUN);

    vec3 radiance = (emission_scaled + albedo * max(e, vec3(0.0))) * through;
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
}

#endif // LT2_REFLECT_BSP_SHARC_GLSL
