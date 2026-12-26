// ARCH_PBR.GLSL
//
// Unified Zero-fBM GPU PBR Evaluator for Halo CE BSP Architecture (Wave 54B):
//   - Family ID: PT_MAT_SCENERY_FAMILY_ARCH = 26u
//   - 8-bit astra_prof encoding (matching Wave 54A bit-for-bit):
//       faction   = astra_prof >> 5u    (0=Forerunner, 1=Covenant, 2=UNSC, 3=Flood)
//       archetype = astra_prof & 0x1Fu  (0=METAL_PANEL, 1=POLISHED_FLOOR, 2=TRIM_STRIP,
//                                        3=CONCRETE_STONE, 4=COPPER_ALLOY, 5=GRATE_CUTOUT,
//                                        6=BIOMASS_FLESH, 7=MATTE_STRUCT)
//
// Consumes:
//   1. Bungie's own retail albedo texture (`albedo_slot`) via tight 4-tap luminance
//      Sobel/Laplacian on primary (quality == 2, cleanly distance-faded past 28 wu)
//      to extract real painted panel grooves, bevels, mortar lines, and recessed cavity AO.
//   2. Pre-baked 4-faction Toksvig micro-detail LUT directory at PbrMaterials[4094]:
//        words[0] == 0x41524300u ("ARC\0")
//        pair = words[1 + min(faction, 3)]
//        norm_slot = pair & 0xFFFFu  (RGBA16F: RG=tangent slope [-1,1], B=nz, A=height [0,1])
//        orm_slot  = pair >> 16u     (RGBA8: R=cavity AO, G=micro-roughness, B=faction mask,
//                                     A=albedo micro-mod mul = 0.5 + orm.a)
//      Gracefully falls back to pure retail-gradient relief when not baked yet.
//
// Shared across primary (VisBuf Bucket 7, quality=2) and secondary glossy reflections
// (Wavefront BSP / SER Role 1 & 2, quality=1: 1-tap mip-filtered LUT ORM + exact faction
// F0/F90/roughness/albedo parity). Zero procedural fBM.

#ifndef ARCH_PBR_GLSL
#define ARCH_PBR_GLSL

#include "pt_thin_film.glsl"
#include "pt_finish.glsl"

#ifndef PT_MAT_SCENERY_FAMILY_ARCH
#define PT_MAT_SCENERY_FAMILY_ARCH 26u
#endif

#define ARCH_LUT_MAT_ID 4094u
#define ARCH_LUT_MAGIC  0x41524300u

#define ARCH_FACTION_FORERUNNER 0u
#define ARCH_FACTION_COVENANT   1u
#define ARCH_FACTION_UNSC       2u
#define ARCH_FACTION_FLOOD      3u

#define ARCH_MAT_METAL_PANEL    0u
#define ARCH_MAT_POLISHED_FLOOR 1u
#define ARCH_MAT_TRIM_STRIP     2u
#define ARCH_MAT_CONCRETE_STONE 3u
#define ARCH_MAT_COPPER_ALLOY   4u
#define ARCH_MAT_GRATE_CUTOUT   5u
#define ARCH_MAT_BIOMASS_FLESH  6u
#define ARCH_MAT_MATTE_STRUCT   7u

#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
uvec2 arch_lut_slots(uint faction)
{
    if (PBR_MAT_WORD(ARCH_LUT_MAT_ID, 0u) != ARCH_LUT_MAGIC)
        return uvec2(0u);
    uint pair = PBR_MAT_WORD(ARCH_LUT_MAT_ID, 1u + min(faction, 3u));
    uint ns = pair & 0xFFFFu;
    uint os = pair >> 16u;
    return (ns > 0u && ns < HIT_TEXTURES && os > 0u && os < HIT_TEXTURES) ? uvec2(ns, os) : uvec2(0u);
}
#else
uvec2 arch_lut_slots(uint faction)
{
    return uvec2(0u);
}
#endif

// Dominant-axis world architectural projection with exact screen-space differentials
// (1-sample hardware anisotropic textureGrad on primary, 1-sample cone-LOD textureLod on secondary).
void arch_project_world(vec3 world_pos, vec3 geo_n, vec3 dpx, vec3 dpy, float inv_tile,
    out vec2 p_uv, out vec2 duv_dx, out vec2 duv_dy, out vec3 lut_t, out vec3 lut_b)
{
    vec3 an = abs(geo_n);
    vec3 u_axis, v_axis;
    if (an.z >= an.x && an.z >= an.y)
    {
        float s = (geo_n.z >= 0.0) ? 1.0 : -1.0;
        u_axis = vec3(s, 0.0, 0.0);
        v_axis = vec3(0.0, 1.0, 0.0);
        p_uv   = vec2(world_pos.x * s, world_pos.y) * inv_tile;
        duv_dx = vec2(dpx.x * s, dpx.y) * inv_tile;
        duv_dy = vec2(dpy.x * s, dpy.y) * inv_tile;
    }
    else if (an.x >= an.y)
    {
        float s = (geo_n.x >= 0.0) ? 1.0 : -1.0;
        u_axis = vec3(0.0, s, 0.0);
        v_axis = vec3(0.0, 0.0, 1.0);
        p_uv   = vec2(world_pos.y * s, world_pos.z) * inv_tile;
        duv_dx = vec2(dpx.y * s, dpx.z) * inv_tile;
        duv_dy = vec2(dpy.y * s, dpy.z) * inv_tile;
    }
    else
    {
        float s = (geo_n.y >= 0.0) ? -1.0 : 1.0;
        u_axis = vec3(s, 0.0, 0.0);
        v_axis = vec3(0.0, 0.0, 1.0);
        p_uv   = vec2(world_pos.x * s, world_pos.z) * inv_tile;
        duv_dx = vec2(dpx.x * s, dpx.z) * inv_tile;
        duv_dy = vec2(dpy.x * s, dpy.z) * inv_tile;
    }
    vec3 t_proj = u_axis - geo_n * dot(u_axis, geo_n);
    float t2 = dot(t_proj, t_proj);
    lut_t = (t2 > 1.0e-8) ? (t_proj * inversesqrt(t2)) : vec3(1.0, 0.0, 0.0);
    vec3 b_proj = v_axis - geo_n * dot(v_axis, geo_n) - lut_t * dot(v_axis, lut_t);
    float b2 = dot(b_proj, b_proj);
    lut_b = (b2 > 1.0e-8) ? (b_proj * inversesqrt(b2)) : normalize(cross(geo_n, lut_t));
}

// Per-faction / per-archetype world tiling density (tiles per Halo world unit; 1 wu ~= 3.048 m).
float arch_lut_inv_tile(uint faction, uint archetype)
{
    if (faction == ARCH_FACTION_COVENANT)
        return (archetype == ARCH_MAT_TRIM_STRIP || archetype == ARCH_MAT_GRATE_CUTOUT) ? 1.65 : 1.33;
    if (faction == ARCH_FACTION_UNSC)
        return (archetype == ARCH_MAT_TRIM_STRIP || archetype == ARCH_MAT_GRATE_CUTOUT) ? 1.75 : 1.25;
    if (faction == ARCH_FACTION_FLOOD || archetype == ARCH_MAT_BIOMASS_FLESH)
        return 1.43;
    // Forerunner
    if (archetype == ARCH_MAT_CONCRETE_STONE)
        return 0.87;
    if (archetype == ARCH_MAT_COPPER_ALLOY || archetype == ARCH_MAT_TRIM_STRIP || archetype == ARCH_MAT_GRATE_CUTOUT)
        return 1.82;
    if (archetype == ARCH_MAT_MATTE_STRUCT)
        return 1.00;
    return 1.18;
}

// Dominant-axis architectural projection with exact screen-space differentials.
// Static BSP projects in world space; moving architectural devices/doors (`has_local`) project
// in rigid object-local space so micro-grain stays locked to moving doors with zero swimming.
void arch_project_surface(
    bool has_local, mat4x3 to_world,
    vec3 world_pos, vec3 geo_n, vec3 dpx, vec3 dpy, mat3 tbn, float inv_tile,
    out vec2 p_uv, out vec2 duv_dx, out vec2 duv_dy, out vec3 lut_t, out vec3 lut_b)
{
    if (!has_local)
    {
        arch_project_world(world_pos, geo_n, dpx, dpy, inv_tile, p_uv, duv_dx, duv_dy, lut_t, lut_b);
        return;
    }

    vec3 c0 = to_world[0];
    vec3 c1 = to_world[1];
    vec3 c2 = to_world[2];
    float ic0 = 1.0 / max(dot(c0, c0), 1.0e-12);
    float ic1 = 1.0 / max(dot(c1, c1), 1.0e-12);
    float ic2 = 1.0 / max(dot(c2, c2), 1.0e-12);
    vec3 dp = world_pos - to_world[3];
    vec3 pos_l = vec3(dot(dp, c0) * ic0, dot(dp, c1) * ic1, dot(dp, c2) * ic2);
    vec3 dpx_l = vec3(dot(dpx, c0) * ic0, dot(dpx, c1) * ic1, dot(dpx, c2) * ic2);
    vec3 dpy_l = vec3(dot(dpy, c0) * ic0, dot(dpy, c1) * ic1, dot(dpy, c2) * ic2);
    vec3 n_raw = vec3(dot(geo_n, c0), dot(geo_n, c1), dot(geo_n, c2));
    float nl2 = dot(n_raw, n_raw);
    vec3 n_l = (nl2 > 1.0e-12) ? (n_raw * inversesqrt(nl2)) : geo_n;

    vec3 lut_t_l, lut_b_l;
    arch_project_world(pos_l, n_l, dpx_l, dpy_l, inv_tile, p_uv, duv_dx, duv_dy, lut_t_l, lut_b_l);

    mat3 rot_w = mat3(c0, c1, c2);
    vec3 tw = rot_w * lut_t_l;
    tw -= geo_n * dot(tw, geo_n);
    float tw2 = dot(tw, tw);
    lut_t = (tw2 > 1.0e-12) ? (tw * inversesqrt(tw2)) : tbn[0];
    vec3 bw = rot_w * lut_b_l;
    bw -= geo_n * dot(bw, geo_n) + lut_t * dot(bw, lut_t);
    float bw2 = dot(bw, bw);
    lut_b = (bw2 > 1.0e-12) ? (bw * inversesqrt(bw2)) : normalize(cross(geo_n, lut_t));
}

// Compute world-space +U and +V unit tangent directions from screen-space Igehy differentials,
// compensating for screen handedness (Vulkan Y-down) and UV mirroring so Sobel bevels always
// tilt into dark painted grooves and out along bright chamfered lips.
void arch_uv_tangent_axes(vec3 geo_n, vec3 dpx, vec3 dpy, vec2 dst_dx, vec2 dst_dy, mat3 tbn,
    out vec3 tu, out vec3 tv)
{
    vec3 dp2perp = cross(dpy, geo_n);
    vec3 dp1perp = cross(geo_n, dpx);
    float area_sign = dot(geo_n, cross(dpx, dpy));
    float s = (area_sign < 0.0) ? -1.0 : 1.0;
    vec3 raw_u = (dp2perp * dst_dx.x + dp1perp * dst_dy.x) * s;
    vec3 raw_v = (dp2perp * dst_dx.y + dp1perp * dst_dy.y) * s;
    float u2 = dot(raw_u, raw_u);
    float v2 = dot(raw_v, raw_v);
    tu = (u2 > 1.0e-20 && abs(area_sign) > 1.0e-18) ? (raw_u * inversesqrt(u2)) : tbn[0];
    tv = (v2 > 1.0e-20 && abs(area_sign) > 1.0e-18) ? (raw_v * inversesqrt(v2)) : tbn[1];
}

// C2-continuous quintic Hermite texel-center UV warp (Perlin 6t^5 - 15t^4 + 10t^3):
// exact at texel centers (zero phase shift / zero overshoot) with s'(0)=s'(1)=s''(0)=s''(1)=0,
// eliminating C1 bilinear grid creases and Mach-band staircases on magnified coarse bump maps.
vec2 arch_hermite_uv(vec2 uv, vec2 tex_sz)
{
    vec2 tc = uv * tex_sz - 0.5;
    vec2 fl = floor(tc);
    vec2 f  = tc - fl;
    vec2 sm = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return (fl + sm + 0.5) / tex_sz;
}

// Exact match to pt_eval_pbr.glsl's retail normal decode (DX tangent derivs/TBN vs Halo senv bump)
// so Hermite-reconstructed normals match retail handedness, basis, and amplitude 100%.
vec3 arch_decode_retail_normal(
    vec3 rgb, bool is_dx_tan, vec3 geo_n, vec3 dpx, vec3 dpy, vec2 norm_dx, vec2 norm_dy, mat3 tbn)
{
    if (is_dx_tan)
    {
        vec3 t = (rgb * 255.0 - vec3(128.0)) * (1.0 / 127.0);
        vec3 dp2perp = cross(dpy, geo_n);
        vec3 dp1perp = cross(geo_n, dpx);
        vec3 tangent = dp2perp * norm_dx.x + dp1perp * norm_dy.x;
        vec3 binormal = dp2perp * norm_dx.y + dp1perp * norm_dy.y;
        float max2 = max(dot(tangent, tangent), dot(binormal, binormal));
        if (max2 > 1.0e-24)
        {
            float scale = inversesqrt(max2);
            vec3 p = tangent * (scale * t.x) - binormal * (scale * t.y) + geo_n * max(t.z, 0.001);
            float p2 = dot(p, p);
            return (p2 > 1.0e-8) ? (p * inversesqrt(p2)) : geo_n;
        }
        vec3 p = tbn[0] * t.x - tbn[1] * t.y + tbn[2] * max(t.z, 0.001);
        float p2 = dot(p, p);
        return (p2 > 1.0e-8) ? (p * inversesqrt(p2)) : geo_n;
    }
    vec3 bumped = tbn * (2.0 * rgb - 1.0);
    float b2 = dot(bumped, bumped);
    return (b2 > 1.0e-8) ? (bumped * inversesqrt(b2)) : geo_n;
}

// Stock and locally baked ship panels share the same authored reflection
// chromaticity. Each path handles its own base tint, metal and roughness.
void arch_cov_reflection(uint archetype, vec3 n_out, vec3 view_dir, vec3 cov_auth,
                         vec3 retail_hue, vec3 retail_metal_tint,
                         out vec3 alloy_f0, out vec3 alloy_f90)
{
    // Covenant nanolaminate hulls: smooth satin-glossy metallic response + Bungie's authored
    // perpendicular/parallel reflection chromaticity (e.g. covenant cor floor lavender-purple
    // para_tint) + subtle violet-indigo pearlescent Fresnel shift.
    float ndv = clamp(dot(n_out, view_dir), 0.0, 1.0);
    float fres = pow(1.0 - ndv, 3.0);
    float cov_auth_mx = max(cov_auth.r, max(cov_auth.g, cov_auth.b));
    float cov_auth_mn = min(cov_auth.r, min(cov_auth.g, cov_auth.b));
    float cov_auth_sat = cov_auth_mx > 0.02 ? (cov_auth_mx - cov_auth_mn) / cov_auth_mx : 0.0;
    vec3 cov_auth_hue = cov_auth_mx > 0.02 ? (cov_auth / cov_auth_mx) : vec3(1.0);
    vec3 cov_pearl_hue = mix(vec3(1.04, 0.84, 1.16), cov_auth_hue * 1.12, cov_auth_sat * 0.65);
    vec3 pearl_target = mix(cov_pearl_hue, retail_hue.rbg * 0.25 + vec3(0.92, 0.78, 1.08), 0.35);
    vec3 pearl_shift = mix(vec3(1.0), pearl_target, fres * 0.42);

    if (archetype == ARCH_MAT_POLISHED_FLOOR)
    {
        // Halo CE's Covenant ship floors (covenant cor floor, covenant plate floor) author a
        // neutral metallic base map tinted purple by vehicles\banshee\bitmaps\cubemap banshee.
        // Express that classic look physically via anodized royal-violet conductor F0/F90 and
        // luminance-neutral anodized base tint so reflections stay crisp while carrying Bungie's
        // unmistakable Covenant purple sheen across a50 and d20.
        vec3 cov_violet_f0 = vec3(0.66, 0.26, 0.92);
        if (cov_auth_sat > 0.12)
            cov_violet_f0 = mix(cov_violet_f0, cov_auth_hue * 0.88, cov_auth_sat * 0.50);
        alloy_f0 = clamp(mix(cov_violet_f0, retail_metal_tint * vec3(0.86, 0.44, 1.05), 0.25) * pearl_shift, 0.0, 0.96);
    }
    else if (archetype == ARCH_MAT_TRIM_STRIP)
    {
        vec3 cov_trim_f0 = mix(vec3(0.62, 0.54, 0.78), cov_auth_hue * 0.84, cov_auth_sat * 0.55);
        alloy_f0 = clamp(mix(cov_trim_f0, retail_metal_tint * 0.86, 0.50) * pearl_shift, 0.0, 0.95);
    }
    else if (archetype == ARCH_MAT_COPPER_ALLOY)
    {
        alloy_f0 = mix(vec3(0.84, 0.62, 0.36), retail_metal_tint * vec3(0.92, 0.74, 0.50), 0.48);
    }
    else if (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
    {
        alloy_f0 = clamp(mix(vec3(0.46, 0.44, 0.58), retail_metal_tint * 0.72, 0.60), 0.0, 0.92);
    }
    else if (archetype == ARCH_MAT_GRATE_CUTOUT)
    {
        alloy_f0 = clamp(mix(vec3(0.50, 0.48, 0.62), retail_metal_tint * 0.78, 0.55) * pearl_shift, 0.0, 0.94);
    }
    else // ARCH_MAT_METAL_PANEL
    {
        vec3 cov_panel_f0 = mix(vec3(0.52, 0.46, 0.68), cov_auth_hue * 0.78, cov_auth_sat * 0.45);
        alloy_f0 = clamp(mix(cov_panel_f0, retail_metal_tint * 0.80, 0.55) * pearl_shift, 0.0, 0.95);
    }
    vec3 cov_f90_tint = (archetype == ARCH_MAT_POLISHED_FLOOR)
        ? vec3(0.84, 0.50, 1.00)
        : (mix(alloy_f0, cov_auth_hue, cov_auth_sat * 0.55) * vec3(1.02, 0.90, 1.10));
    alloy_f90 = clamp(mix(vec3(0.96), cov_f90_tint, archetype == ARCH_MAT_POLISHED_FLOOR ? 0.65 : 0.35), 0.0, 1.0);
}

void arch_pbr_eval(
    int quality,
    uint astra_prof,
    bool cutout,
    bool has_albedo,
    uint albedo_slot,
    bool has_normal,
    uint normal_slot,
    bool is_dx_tan,
    vec3 retail_bump_rgb,
    vec2 norm_uv,
    vec2 norm_dx,
    vec2 norm_dy,
    float raw_bump_var,
    bool has_cad_relief,
    uint cad_orm_slot,
    bool has_spec_flag,
    vec2 base_uv,
    vec2 dst_dx,
    vec2 dst_dy,
    bool has_derivs,
    bool has_local,
    mat4x3 to_world,
    vec3 world_pos,
    vec3 eye,
    vec3 view_dir,
    vec3 geo_n,
    vec3 retail_shaded_n,
    mat3 tbn,
    vec3 dpx,
    vec3 dpy,
    vec3 dnx,
    vec3 dny,
    float cone_width,
    vec3 t0_rgb,
    vec3 retail_diffuse,
    vec3 emission,
    float raw_spec_mask,
    vec3 retail_f0_perp,
    vec3 retail_f0_para,
    float retail_base_roughness,
    float curated_rough,
    float curated_refl,
    bool is_conductor,
    vec4 spec_tint,
    uint finish_flags,
    out vec3 out_diffuse,
    out vec3 out_normal,
    out float out_roughness,
    out vec3 out_f0,
    out vec3 out_f90)
{
    uint faction   = min(astra_prof >> 5u, 3u);
    uint archetype = astra_prof & 0x1Fu;
    bool is_biomass = (archetype == ARCH_MAT_BIOMASS_FLESH) || (faction == ARCH_FACTION_FLOOD);
    // Non-floor Forerunner plated architecture (walls, exterior monoliths, doors, trims, copper):
    // strictly excludes ARCH_MAT_POLISHED_FLOOR (c40/b40 floors stay 100% untouched) and stone/concrete.
    bool is_forerunner_wall_metal = (faction == ARCH_FACTION_FORERUNNER) &&
        (archetype == ARCH_MAT_METAL_PANEL || archetype == ARCH_MAT_TRIM_STRIP ||
         archetype == ARCH_MAT_COPPER_ALLOY || archetype == ARCH_MAT_GRATE_CUTOUT);
    bool retail_is_specular = has_spec_flag || (curated_refl >= 0.20);

    // Gently damp normal relief on bright emissive light strips/fixtures so light panels stay crisp.
    float em_peak = max(emission.r, max(emission.g, emission.b));
    float em_damp = 1.0 - smoothstep(0.05, 0.50, em_peak);
    float cam_dist = length(eye - world_pos);
    float world_px2 = dot(dpx, dpx) + dot(dpy, dpy);

    // The Autumn reuses hull panel shaders on horizontal deck surfaces. Use the
    // geometric normal so normal maps cannot move a texel between finishes.
    bool unsc = faction == ARCH_FACTION_UNSC && !is_biomass;
    bool panel = unsc && archetype == ARCH_MAT_METAL_PANEL;
    bool deck = unsc && (archetype == ARCH_MAT_POLISHED_FLOOR ||
        archetype == ARCH_MAT_GRATE_CUTOUT || (panel && geo_n.z > .86));
    bool rib = unsc && (archetype == ARCH_MAT_TRIM_STRIP || archetype == ARCH_MAT_MATTE_STRUCT);
    float finish_w = em_damp * (1. - smoothstep(.59,.67,curated_rough));

    // ---------- 1. Pre-Baked 4-Faction Dual-Scale Toksvig Micro-Detail LUT (PbrMaterials[4094]) ----------
    uvec2 lut_slots = arch_lut_slots(faction);
    bool has_lut = (lut_slots.x != 0u && lut_slots.y != 0u);

    vec2 lut_slope = vec2(0.0);
    float lut_ao = 1.0;
    float lut_rough = 0.5;
    float lut_mask = 0.5;
    float lut_alb_mul = 1.0;
    float lut_fp0 = 0.0;
    float lut_len_var = 0.0;
    vec3 lut_t = tbn[0];
    vec3 lut_b = tbn[1];

#ifdef HIT_TEXTURES
    if (has_lut)
    {
        float inv_tile = arch_lut_inv_tile(faction, archetype);
        vec2 p_uv, duv_dx, duv_dy;
        arch_project_surface(has_local, to_world, world_pos, geo_n, dpx, dpy, tbn, inv_tile,
            p_uv, duv_dx, duv_dy, lut_t, lut_b);

        if (quality >= 2 && has_derivs)
        {
            vec4 lut_n = textureGrad(hit_textures[nonuniformEXT(lut_slots.x)], p_uv, duv_dx, duv_dy);
            vec4 lut_o = textureGrad(hit_textures[nonuniformEXT(lut_slots.y)], p_uv, duv_dx, duv_dy);
            // Exact decode matching ab_encode_slope_normal() / lt2_surface_mip_toksvig.comp:
            // (enc * 255 - 128) / 127 maps flat normal (0.502, 0.502, 1.0) -> exact (0.0, 0.0, 1.0).
            vec3 dec_n  = (lut_n.rgb * 255.0 - vec3(128.0)) * (1.0 / 127.0);
            lut_slope   = clamp(dec_n.xy / max(dec_n.z, 0.35), vec2(-1.0), vec2(1.0));
            lut_ao      = clamp(lut_o.r, 0.25, 1.0);
            lut_rough   = clamp(lut_o.g, 0.0, 1.0);
            lut_mask    = clamp(lut_o.b, 0.0, 1.0);
            lut_alb_mul = clamp(0.5 + lut_o.a, 0.5, 1.5);
            lut_fp0     = max(length(duv_dx * 512.0), length(duv_dy * 512.0));
            lut_len_var = max(1.0 - dot(dec_n, dec_n), 0.0);

            // Close-up millimeter-scale micro-grain octave (zero taps beyond 5.5 WU ~ 17 m).
            // Forerunner machined metal walls/doors keep an aligned 3x harmonic octave so directional
            // brushed titanium stays coherent (never cross-hatched orange-peel); concrete/stone, floors,
            // and other factions retain the 90 deg rotated 4x octave.
            float micro_w = (1.0 - smoothstep(1.8, 5.5, cam_dist)) * em_damp;
            if (micro_w > 0.01)
            {
                vec2 p_uv1   = is_forerunner_wall_metal
                    ? (p_uv * 3.0 + vec2(0.37, 0.61))
                    : (vec2(-p_uv.y, p_uv.x) * 4.0 + vec2(0.37, 0.61));
                vec2 duv1_dx = is_forerunner_wall_metal ? (duv_dx * 3.0) : (vec2(-duv_dx.y, duv_dx.x) * 4.0);
                vec2 duv1_dy = is_forerunner_wall_metal ? (duv_dy * 3.0) : (vec2(-duv_dy.y, duv_dy.x) * 4.0);
                vec4 lut_n1  = textureGrad(hit_textures[nonuniformEXT(lut_slots.x)], p_uv1, duv1_dx, duv1_dy);
                vec4 lut_o1  = textureGrad(hit_textures[nonuniformEXT(lut_slots.y)], p_uv1, duv1_dx, duv1_dy);
                vec3 dec_n1  = (lut_n1.rgb * 255.0 - vec3(128.0)) * (1.0 / 127.0);
                vec2 s1_raw  = clamp(dec_n1.xy / max(dec_n1.z, 0.35), vec2(-1.0), vec2(1.0));
                // Exact Jacobian: aligned 3x keeps (s1.x, s1.y); rotated (-4*v, 4*u) maps to (s1.y, -s1.x)
                vec2 s1_rot  = is_forerunner_wall_metal ? s1_raw : vec2(s1_raw.y, -s1_raw.x);
                float m_norm_w = (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
                    ? 0.58
                    : (archetype == ARCH_MAT_POLISHED_FLOOR ? 0.32
                    : (is_forerunner_wall_metal ? 0.26 : 0.46));
                lut_slope   += s1_rot * (m_norm_w * micro_w);
                lut_ao      *= mix(1.0, clamp(lut_o1.r, 0.35, 1.0), 0.38 * micro_w);
                float r1     = clamp(lut_o1.g, 0.0, 1.0);
                lut_rough    = max(mix(lut_rough, 0.65 * lut_rough + 0.35 * r1, micro_w), r1 * 0.72 * micro_w);
                lut_alb_mul *= mix(1.0, clamp(0.5 + lut_o1.a, 0.65, 1.35), 0.45 * micro_w);
                lut_len_var += max(1.0 - dot(dec_n1, dec_n1), 0.0) * (m_norm_w * m_norm_w * micro_w * micro_w);
            }
        }
        else
        {
            // Secondary glossy parity: 1-tap mip-filtered LUT ORM at ray-cone footprint (0 normal tap)
            float texels = max(cone_width * inv_tile * 512.0, 1.0);
            float lod = clamp(log2(texels), 0.0, 7.0);
            vec4 lut_o = textureLod(hit_textures[nonuniformEXT(lut_slots.y)], p_uv, lod);
            lut_ao      = clamp(lut_o.r, 0.25, 1.0);
            lut_rough   = clamp(lut_o.g, 0.0, 1.0);
            lut_mask    = clamp(lut_o.b, 0.0, 1.0);
            lut_alb_mul = clamp(0.5 + lut_o.a, 0.5, 1.5);
        }
    }
#endif

    // ---------- 2. High-Pass Contrast-Gated Retail Albedo Sobel (or 2K CAD POM + Cavity AO when available) ----------
    vec2 bevel_slope = vec2(0.0);
    float seam_depth = 0.0;
    float edge_ridge = 0.0;
    float relief_w   = 0.0;
    float alb_res_att = 1.0;
    float var_bevel  = 0.0;
    float cad_ao     = 1.0;
    float cad_pom_ao = 1.0;
    vec3  cad_pom_n  = retail_shaded_n;
    vec3  cad_pom_rgb = retail_bump_rgb;

#ifdef HIT_TEXTURES
    if (has_cad_relief && cad_orm_slot > 0u && cad_orm_slot < HIT_TEXTURES)
    {
        vec2 cad_uv = base_uv;
        // 5-step contravariant 2K CAD Parallax Occlusion Mapping on primary rays (gives vents,
        // grooves, slots & column recesses real 3D depth without distorting Bungie's retail albedo!)
        if (quality >= 2 && has_derivs && has_normal && normal_slot > 0u && normal_slot < HIT_TEXTURES && cam_dist < 14.0)
        {
            float dist_fade = 1.0 - smoothstep(8.0, 14.0, cam_dist);
            float ndv = dot(geo_n, view_dir);
            float area_sign = dot(geo_n, cross(dpx, dpy));
            if (dist_fade > 0.01 && ndv > 0.08 && abs(area_sign) > 1.0e-18)
            {
                vec3 dp2perp = cross(dpy, geo_n);
                vec3 dp1perp = cross(geo_n, dpx);
                float inv_area = 1.0 / area_sign;
                vec3 grad_u = (dp2perp * dst_dx.x + dp1perp * dst_dy.x) * inv_area;
                vec3 grad_v = (dp2perp * dst_dx.y + dp1perp * dst_dy.y) * inv_area;

                float depth_wu = (cutout ? 0.0020 : (retail_is_specular ? 0.0062 : 0.0042)) * dist_fade * em_damp;
                float inv_ndv = 1.0 / max(ndv, 0.38);
                vec2 max_shift = vec2(dot(grad_u, -view_dir), dot(grad_v, -view_dir)) * (depth_wu * inv_ndv);
                float shift_len = length(max_shift);
                if (shift_len > 0.035)
                    max_shift *= 0.035 / shift_len;

                if (shift_len > 1.0e-5)
                {
                    const int POM_STEPS = 5;
                    float step_z = 1.0 / float(POM_STEPS);
                    vec2 step_uv = max_shift * step_z;
                    vec2 tex_sz = vec2(textureSize(hit_textures[nonuniformEXT(normal_slot)], 0));
                    float fp_px = max(length(dst_dx * tex_sz), length(dst_dy * tex_sz));
                    float pom_lod = clamp(log2(max(fp_px, 1.0)), 0.0, 2.5);

                    float cur_z = 1.0;
                    vec2 cur_uv = base_uv;
                    float prev_h = textureLod(hit_textures[nonuniformEXT(normal_slot)], cur_uv, pom_lod).a;
                    float prev_z = 1.0;
                    float hit_h = prev_h;

                    for (int i = 0; i < POM_STEPS; i++)
                    {
                        if (cur_z <= prev_h)
                            break;
                        prev_z = cur_z;
                        cur_z -= step_z;
                        cur_uv += step_uv;
                        float cur_h = textureLod(hit_textures[nonuniformEXT(normal_slot)], cur_uv, pom_lod).a;
                        if (cur_h >= cur_z)
                        {
                            float d_after  = cur_h - cur_z;
                            float d_before = prev_z - prev_h;
                            float w = clamp(d_after / max(d_after + d_before, 1.0e-5), 0.0, 1.0);
                            cur_uv -= step_uv * w;
                            hit_h = mix(cur_h, prev_h, w);
                            break;
                        }
                        prev_h = cur_h;
                        hit_h = cur_h;
                    }

                    cad_uv = cur_uv;
                    float depth_below = clamp(0.60 - hit_h, 0.0, 0.55);
                    cad_pom_ao = clamp(1.0 - depth_below * 0.42 * dist_fade, 0.72, 1.0);
                    vec3 pom_rgb = textureGrad(hit_textures[nonuniformEXT(normal_slot)], cad_uv, dst_dx, dst_dy).rgb;
                    cad_pom_rgb = pom_rgb;
                    cad_pom_n = arch_decode_retail_normal(pom_rgb, true, geo_n, dpx, dpy, dst_dx, dst_dy, tbn);
                }
            }
        }

        vec4 cad_orm;
        if (quality >= 2 && has_derivs)
            cad_orm = textureGrad(hit_textures[nonuniformEXT(cad_orm_slot)], cad_uv, dst_dx, dst_dy);
        else
        {
            float lod_bias = clamp(log2(max(cone_width * 220.0, 1.0)), 0.0, 7.0);
            cad_orm = textureLod(hit_textures[nonuniformEXT(cad_orm_slot)], cad_uv, lod_bias);
        }
        cad_ao = clamp(cad_orm.r, 0.22, 1.0);
        // Subtle crevice AO on matte weathered exteriors (never black wireframe lines!);
        // crisp recessed louver/groove depth on specular interior Forerunner & Covenant alloy.
        float cad_recess = clamp((0.92 - cad_ao) * 1.45, 0.0, 1.0);
        seam_depth = cad_recess * (retail_is_specular ? 0.90 : 0.36);
        relief_w   = em_damp;
    }
    else if (quality >= 2 && has_albedo && has_derivs)
    {
        float sobel_fade = 1.0 - smoothstep(14.0, 28.0, cam_dist);
        if (sobel_fade > 0.01)
        {
            uint a_slot = min(albedo_slot, HIT_TEXTURES - 1u);
            vec2 tex_sz = max(vec2(textureSize(hit_textures[nonuniformEXT(a_slot)], 0)), vec2(1.0));
            vec2 a_tx = dst_dx * tex_sz;
            vec2 a_ty = dst_dy * tex_sz;
            float texel_fp = max(length(a_tx), length(a_ty));
            float alias_fade = 1.0 - smoothstep(1.2, 3.0, texel_fp);
            relief_w = sobel_fade * alias_fade * em_damp;

            if (relief_w > 0.01)
            {
                // Exact camera-invariant world size of 1 retail albedo texel (cm/texel):
                // Crisp 512/1024 maps (<= 0.45 cm) keep 1.0x Sobel/cavity; coarse stretched 256x256
                // walls (>= 1.80 cm) roll bevel extrusion down to 0.06x and cavity/ridge masks to 0.18x
                // so macro seams subtly read without carving 15-pixel DXT pixel staircases.
                float a_tx2 = dot(a_tx, a_tx) + dot(a_ty, a_ty);
                float w_alb_cm = (world_px2 > 1.0e-12 && a_tx2 > 1.0e-10)
                    ? (sqrt(world_px2 / a_tx2) * 304.8) : 0.8;
                alb_res_att = mix(1.0, 0.06, smoothstep(0.45, 1.80, w_alb_cm));
                float alb_cavity_att = mix(1.0, 0.18, smoothstep(0.50, 1.80, w_alb_cm));

                float step_k = clamp(texel_fp * 0.85, 0.75, 1.5);
                // On magnified coarse albedo, widen the finite-difference stencil smoothly above 0.95
                // texels so the 4-tap Sobel never sharpens intra-texel bilinear or DXT 4x4 block edges.
                float alb_mag_coarse = (1.0 - smoothstep(0.45, 0.95, texel_fp)) * smoothstep(0.45, 1.20, w_alb_cm);
                step_k = max(step_k, mix(0.75, 1.35, alb_mag_coarse));
                vec2 inv_sz = 1.0 / tex_sz;
                vec2 off_u = vec2(inv_sz.x * step_k, 0.0);
                vec2 off_v = vec2(0.0, inv_sz.y * step_k);

                const vec3 LUMA_W = vec3(0.2126, 0.7152, 0.0722);
                float lc = dot(max(t0_rgb, vec3(0.0)), LUMA_W);
                float lp = dot(max(textureGrad(hit_textures[nonuniformEXT(a_slot)], base_uv + off_u, dst_dx, dst_dy).rgb, vec3(0.0)), LUMA_W);
                float lm = dot(max(textureGrad(hit_textures[nonuniformEXT(a_slot)], base_uv - off_u, dst_dx, dst_dy).rgb, vec3(0.0)), LUMA_W);
                float lq = dot(max(textureGrad(hit_textures[nonuniformEXT(a_slot)], base_uv + off_v, dst_dx, dst_dy).rgb, vec3(0.0)), LUMA_W);
                float ln = dot(max(textureGrad(hit_textures[nonuniformEXT(a_slot)], base_uv - off_v, dst_dx, dst_dy).rgb, vec3(0.0)), LUMA_W);

                float gx = (lp - lm) * 0.5;
                float gy = (lq - ln) * 0.5;
                float l_avg = 0.25 * (lp + lm + lq + ln);
                float lap = lc - l_avg;
                float denom = max(l_avg, 0.16);

                // Strict relative-contrast edge gate: extracts true painted panel seams & bevel borders
                // while rejecting low-contrast 2001 DXT grime / weathered concrete mottling -> zero orange-peel!
                float g_len = length(vec2(gx, gy));
                float rel_g = g_len / denom;
                float g_gate = smoothstep(0.14, 0.42, rel_g);
                bevel_slope = clamp(vec2(gx, gy) * (g_gate / max(denom, 0.20)), vec2(-0.85), vec2(0.85));
                seam_depth  = smoothstep(0.08, 0.52, clamp(-lap / denom, 0.0, 1.0)) * alb_cavity_att;
                edge_ridge  = smoothstep(0.12, 0.55, clamp( lap / denom, 0.0, 1.0)) * alb_cavity_att;

                // Analytic second-derivative curvature of the Sobel bevel across the pixel footprint
                float d2u = lp - 2.0 * lc + lm;
                float d2v = lq - 2.0 * lc + ln;
                float bv_s = has_normal ? 0.18 : 0.40;
                if (archetype == ARCH_MAT_POLISHED_FLOOR)
                    bv_s *= 0.65;
                else if (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
                    bv_s *= 0.72;
                float bv_k = bv_s * relief_w * alb_res_att * g_gate / max(denom, 0.20);
                var_bevel = 0.5 * (d2u * d2u + d2v * d2v) * (bv_k * bv_k) * min(texel_fp * texel_fp, 2.0);
            }
        }
    }
#endif

    // ---------- 3. Frequency-Separated Retail Bump + Bevel + Dual-Scale LUT Normal + Exact Specular AA Variance ----------
    vec3 n_out = geo_n;
    float var_bump_deriv = 0.0;
    float var_bump_mip   = 0.0;
    float bump_cavity    = 0.0;
    float bump_ridge     = 0.0;
    float var_lut        = 0.0;

    if (has_normal)
    {
        vec3 bump_tan = retail_shaded_n - geo_n * dot(retail_shaded_n, geo_n);
        float bump_att = (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
            ? 0.25 : 0.45;

        if (has_cad_relief)
        {
            // Razor-sharp 2048px Toksvig-mipped CAD normal (with 5-step POM shift on primary):
            // Keep matte weathered exterior monoliths subtly chiseled (0.44) and interior alloy crisp (0.78).
            vec3 cad_tan = cad_pom_n - geo_n * dot(cad_pom_n, geo_n);
            bump_att = (retail_is_specular ? 0.78 : 0.44) * em_damp;
            edge_ridge = clamp(length(cad_tan) * 1.55, 0.0, 1.0) *
                smoothstep(0.55, 0.85, cad_ao) * (retail_is_specular ? 0.72 : 0.16);
            n_out = geo_n + cad_tan * bump_att;
            vec3 cad_t = (cad_pom_rgb * 255.0 - vec3(128.0)) * (1.0 / 127.0);
            // Match retail dead-zone (0.035) so flat brushed interior floor plates keep crisp grazing reflections!
            var_bump_mip = (bump_att * bump_att) * max(1.0 - dot(cad_t, cad_t) - 0.035, 0.0);
        }
        else
        {
#ifdef HIT_TEXTURES
        if (quality >= 2 && has_derivs && normal_slot > 0u && normal_slot < HIT_TEXTURES)
        {
            uint n_slot = min(normal_slot, HIT_TEXTURES - 1u);
            vec2 b_sz = max(vec2(textureSize(hit_textures[nonuniformEXT(n_slot)], 0)), vec2(1.0));
            vec2 b_tx = norm_dx * b_sz;
            vec2 b_ty = norm_dy * b_sz;
            float b_tx2 = dot(b_tx, b_tx) + dot(b_ty, b_ty);
            float w_bump_cm = (world_px2 > 1.0e-12 && b_tx2 > 1.0e-10)
                ? (sqrt(world_px2 / b_tx2) * 304.8) : 0.8;

            // Frequency separation by physical world texel size (cm/texel):
            // Crisp 512/1024 panel/circuit bump (<= 0.45 cm) retains 0.62x engraved relief;
            // coarse 256x256 DXT wall bump (>= 1.8 cm, e.g. metal flat generic) attenuates to 0.14x
            // (0.12x on concrete, 0.28x on polished floor) so bloated 10-15 cm bilinear lumps vanish
            // while crisp 1mm dual-scale LUT grain takes over.
            float coarse_t = smoothstep(0.45, 1.80, w_bump_cm);
            bool is_trim_or_grate = (archetype == ARCH_MAT_TRIM_STRIP || archetype == ARCH_MAT_GRATE_CUTOUT);
            float att_fine = is_trim_or_grate ? 0.88 : ((archetype == ARCH_MAT_POLISHED_FLOOR) ? 0.56 : 0.62);
            float att_coarse = is_trim_or_grate ? 0.58 :
                ((archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
                ? 0.12 : (archetype == ARCH_MAT_POLISHED_FLOOR ? 0.28 : 0.14));
            bump_att = mix(att_fine, att_coarse, coarse_t) * em_damp;

            // C2-continuous quintic Hermite texel reconstruction on magnified coarse retail bump maps:
            // Hardware bilinear filtering is only C0, creating sharp derivative creases along every
            // 256x256 texel boundary that read as low-res staircases under grazing sunlight.
            // Skip Hermite smoothing on machined trim strips/grates so crisp ribbed moldings stay sharp.
            float b_texel_fp = max(length(b_tx), length(b_ty));
            float mag_coarse = is_trim_or_grate ? 0.0 :
                ((1.0 - smoothstep(0.35, 0.85, b_texel_fp)) * smoothstep(0.55, 1.45, w_bump_cm));
            vec3 eff_bump_rgb = retail_bump_rgb;
            if (mag_coarse > 0.01)
            {
                vec2 sm_uv = arch_hermite_uv(norm_uv, b_sz);
                vec3 sm_rgb = textureGrad(hit_textures[nonuniformEXT(n_slot)], sm_uv, norm_dx, norm_dy).rgb;
                vec3 sm_n = arch_decode_retail_normal(sm_rgb, is_dx_tan, geo_n, dpx, dpy, norm_dx, norm_dy, tbn);
                vec3 sm_tan = sm_n - geo_n * dot(sm_n, geo_n);
                bump_tan = mix(bump_tan, sm_tan, mag_coarse);
                eff_bump_rgb = mix(retail_bump_rgb, sm_rgb, mag_coarse);
            }

            // Exact screen-space retail bump Jacobian across the pixel footprint (kills mip-0 disco-ball fireflies!)
            if (dot(norm_dx, norm_dx) + dot(norm_dy, norm_dy) > 0.0)
            {
                vec2 uv_x = norm_uv + norm_dx;
                vec2 uv_y = norm_uv + norm_dy;
                if (mag_coarse > 0.01)
                {
                    uv_x = mix(uv_x, arch_hermite_uv(uv_x, b_sz), mag_coarse);
                    uv_y = mix(uv_y, arch_hermite_uv(uv_y, b_sz), mag_coarse);
                }
                vec3 bx_rgb = textureGrad(hit_textures[nonuniformEXT(n_slot)], uv_x, norm_dx, norm_dy).rgb;
                vec3 by_rgb = textureGrad(hit_textures[nonuniformEXT(n_slot)], uv_y, norm_dx, norm_dy).rgb;
                vec2 tc_xy = is_dx_tan ? ((eff_bump_rgb.xy * 255.0 - vec2(128.0)) * (1.0 / 127.0)) : (2.0 * eff_bump_rgb.xy - 1.0);
                vec2 tx_xy = is_dx_tan ? ((bx_rgb.xy * 255.0 - vec2(128.0)) * (1.0 / 127.0)) : (2.0 * bx_rgb.xy - 1.0);
                vec2 ty_xy = is_dx_tan ? ((by_rgb.xy * 255.0 - vec2(128.0)) * (1.0 / 127.0)) : (2.0 * by_rgb.xy - 1.0);
                vec2 ds_x = (tx_xy - tc_xy) * bump_att;
                vec2 ds_y = (ty_xy - tc_xy) * bump_att;
                var_bump_deriv = 0.5 * (dot(ds_x, ds_x) + dot(ds_y, ds_y));

                // Zero-VRAM rotation-invariant normal divergence (concave carved groove vs convex bevel edge):
                // Strictly 0.0 on flat spans (preserves ARCH_MAT_POLISHED_FLOOR mirrors untouched); deepens
                // carved crevices with physical AO/roughness and adds subtle specular edge-catch on raised ribs.
                vec2 ux = norm_dx * inversesqrt(max(dot(norm_dx, norm_dx), 1.0e-10));
                vec2 uy = norm_dy * inversesqrt(max(dot(norm_dy, norm_dy), 1.0e-10));
                vec2 sc = vec2(tc_xy.x, is_dx_tan ? -tc_xy.y : tc_xy.y);
                vec2 sx = vec2(tx_xy.x, is_dx_tan ? -tx_xy.y : tx_xy.y);
                vec2 sy = vec2(ty_xy.x, is_dx_tan ? -ty_xy.y : ty_xy.y);
                float b_div = (dot(sx - sc, ux) + dot(sy - sc, uy)) * bump_att;
                float div_fade = 1.0 - smoothstep(0.015, 0.085, max(length(norm_dx), length(norm_dy)));
                bump_cavity = smoothstep(0.055, 0.38, -b_div) * em_damp * div_fade;
                bump_ridge  = smoothstep(0.055, 0.38,  b_div) * em_damp * div_fade;
            }
        }
#endif
        n_out = geo_n + bump_tan * bump_att;
        // Dead-zoned sub-pixel mip Toksvig variance: strips DXT 5:6:5 mip-0 quantization noise (< 0.035)
        // while capturing true mip-1+ normal shortening at mid/far distance (primary & secondary parity).
        var_bump_mip = (bump_att * bump_att) * max(raw_bump_var - 0.035, 0.0);
        }
    }

    if (quality >= 2)
    {
        // Retail painted panel bevels (contrast-gated + world-texel attenuated)
        if (relief_w > 0.01 && dot(bevel_slope, bevel_slope) > 1.0e-6)
        {
            vec3 tu, tv;
            arch_uv_tangent_axes(geo_n, dpx, dpy, dst_dx, dst_dy, tbn, tu, tv);
            float bevel_scale = has_normal ? 0.18 : 0.40;
            if (archetype == ARCH_MAT_POLISHED_FLOOR)
                bevel_scale *= 0.65;
            else if (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
                bevel_scale *= 0.72;
            if (rib) bevel_scale *= 1. + .34*finish_w;
            n_out -= (tu * bevel_slope.x + tv * bevel_slope.y) * (bevel_scale * relief_w * alb_res_att);
        }

        if (panel && !deck && has_derivs && finish_w > .001)
        {
            // Broad rolled sheet deflection stays locked to the base UV and
            // uses no new samples. Periodic phases keep tile boundaries continuous.
            float footprint=max(length(dst_dx),length(dst_dy));
            float fade=finish_w*(1.-smoothstep(.012,.05,footprint));
            vec2 phase=fract(base_uv)*6.2831853;
            vec2 wave=vec2(sin(phase.x*3.+.52*sin(phase.y*2.)),
                           sin(phase.y*2.+.35*sin(phase.x*3.)));
            vec3 tu,tv;
            arch_uv_tangent_axes(geo_n,dpx,dpy,dst_dx,dst_dy,tbn,tu,tv);
            vec2 bow=wave*vec2(.021,.014)*fade;
            n_out+=tu*bow.x+tv*bow.y;
            var_bevel+=dot(bow,bow)*smoothstep(.005,.025,footprint);
        }

        // Pre-baked 4-faction dual-scale Toksvig LUT micro-detail slope
        if (has_lut && dot(lut_slope, lut_slope) > 1.0e-6)
        {
            float lut_n_scale;
            if (is_biomass)
                lut_n_scale = 0.52;
            else if (archetype == ARCH_MAT_CONCRETE_STONE)
                lut_n_scale = 0.56;
            else if (archetype == ARCH_MAT_POLISHED_FLOOR)
                lut_n_scale = 0.22;
            else if (faction == ARCH_FACTION_COVENANT)
                lut_n_scale = 0.30;
            else if (faction == ARCH_FACTION_UNSC)
                lut_n_scale = 0.42;
            else
                lut_n_scale = 0.22;

            float ndv_guard = smoothstep(0.06, 0.28, max(dot(geo_n, view_dir), 0.0));
            float eff_lut_scale = lut_n_scale * ndv_guard * em_damp;
            n_out += (lut_t * lut_slope.x + lut_b * lut_slope.y) * eff_lut_scale;

            vec2 eff_s = lut_slope * eff_lut_scale;
            var_lut = lut_len_var * (eff_lut_scale * eff_lut_scale)
                    + 0.30 * dot(eff_s, eff_s) * smoothstep(0.28, 1.35, lut_fp0);
        }
    }

    {
        float n2 = dot(n_out, n_out);
        n_out = (n2 > 1.0e-8) ? (n_out * inversesqrt(n2)) : geo_n;
        if (dot(n_out, geo_n) < 0.15)
            n_out = normalize(mix(geo_n, n_out, 0.35));
    }

    // ---------- 4. Cavity AO & Retail Albedo Preservation (NEVER Repaint Bungie!) ----------
    float retail_ao = mix(1.0, 0.68, seam_depth * relief_w);
    float bump_ao   = mix(1.0, 0.62, bump_cavity);
    float lut_ao_w  = (archetype == ARCH_MAT_CONCRETE_STONE || is_biomass) ? 0.55 : 0.38;
    float total_ao  = clamp(retail_ao * bump_ao * mix(1.0, lut_ao, lut_ao_w) *
        mix(1.0, cad_pom_ao, retail_is_specular ? 0.85 : 0.45), 0.42, 1.0);

    // Subtle micro-grain albedo breakup from LUT (stronger on flat concrete/stone roofs, delicate on metals)
    float lut_alb_w = (archetype == ARCH_MAT_CONCRETE_STONE) ? 0.38
                    : (archetype == ARCH_MAT_MATTE_STRUCT)   ? 0.28
                    : is_biomass                             ? 0.30
                    : 0.16;
    vec3 base_col = max(retail_diffuse, vec3(0.0)) * mix(1.0, lut_alb_mul, lut_alb_w);

    // Extract clean hue direction directly from Bungie's retail albedo for metallic tinting
    float col_mx = max(base_col.r, max(base_col.g, base_col.b));
    vec3 retail_hue = (col_mx > 1.0e-3) ? clamp(base_col / col_mx, vec3(0.25), vec3(1.0)) : vec3(1.0);
    // Keep metallic F0 faithful to retail luminance without blowing out or crushing dark alloys
    vec3 retail_metal_tint = mix(vec3(0.65), retail_hue * clamp(0.60 + 0.55 * sqrt(col_mx), 0.55, 1.0), 0.72);

    // Smooth linear specular mask (eliminates legacy pow(mask * bump_alpha, 2.2) double-gamma killer!).
    // Honor Bungie's retail reflection/specular intent: when a senv tag has NO specular/cubemap AND
    // is NOT curated metallic in materials.toml, never fabricate mirror-chrome metalness.
    float smask = has_spec_flag
        ? smoothstep(0.06, 0.88, clamp(raw_spec_mask, 0.0, 1.0))
        : (curated_refl >= 0.20 ? 0.65 : 0.15);

    // ---------- 5. Faction & Archetype Optical Calibration ----------
    float r_lo = 0.24, r_hi = 0.44;
    float metal_w = 0.0;
    vec3 diel_f0  = vec3(0.040);
    vec3 diel_f90 = vec3(0.92);
    vec3 alloy_f0 = vec3(0.56, 0.59, 0.63);
    vec3 alloy_f90 = vec3(1.0);
    float cond_diff_atten = 0.72;

    if (is_biomass)
    {
        // Flood wet organic biomass / infestation: glistening low-roughness mucus film over warm organic veins
        float wet = clamp(mix(0.35, 0.95, lut_mask) * (1.0 - 0.55 * seam_depth * relief_w), 0.0, 1.0);
        r_lo = 0.10;
        r_hi = 0.26;
        metal_w = 0.0;
        diel_f0 = vec3(0.042);
        diel_f90 = vec3(0.95);
        // If a Flood-faction surface is corroded/slimed metal (hull/grate), preserve subtle corroded metal under slime
        if (faction == ARCH_FACTION_FLOOD &&
            (archetype == ARCH_MAT_METAL_PANEL || archetype == ARCH_MAT_GRATE_CUTOUT || archetype == ARCH_MAT_TRIM_STRIP))
        {
            metal_w = mix(0.18, 0.42, smask) * (1.0 - wet * 0.65);
            alloy_f0 = mix(vec3(0.46, 0.44, 0.38), retail_metal_tint * 0.68, 0.55);
            alloy_f90 = mix(vec3(0.95), alloy_f0, 0.25);
        }
        // Warm ochre/olive organic vein cavity darkening
        float vein_dark = clamp((1.0 - total_ao) * 0.90 + seam_depth * relief_w * 0.35, 0.0, 0.75);
        base_col *= mix(vec3(1.0), vec3(0.76, 0.72, 0.56), vein_dark);
        // Flip lut_rough modulation slightly so high-wetness patches stay slick and glistening
        lut_rough = mix(lut_rough, 1.0 - wet, 0.55);
    }
    else if (faction == ARCH_FACTION_COVENANT)
    {
        arch_cov_reflection(archetype, n_out, view_dir, max(retail_f0_para, retail_f0_perp),
                            retail_hue, retail_metal_tint, alloy_f0, alloy_f90);
        if (archetype == ARCH_MAT_POLISHED_FLOOR)
        {
            r_lo = 0.14; r_hi = 0.26;
            metal_w = mix(0.68, 0.90, clamp(smask * 0.75 + lut_mask * 0.25, 0.0, 1.0));
            base_col *= vec3(1.14, 0.68, 1.38);
        }
        else if (archetype == ARCH_MAT_TRIM_STRIP)
        {
            r_lo = 0.14; r_hi = 0.28;
            metal_w = mix(0.74, 0.92, smask);
        }
        else if (archetype == ARCH_MAT_COPPER_ALLOY)
        {
            r_lo = 0.16; r_hi = 0.32;
            metal_w = mix(0.78, 0.94, smask);
        }
        else if (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
        {
            r_lo = 0.42; r_hi = 0.68;
            metal_w = mix(0.10, 0.28, smask * lut_mask);
            diel_f0 = vec3(0.045);
            diel_f90 = vec3(0.84);
        }
        else if (archetype == ARCH_MAT_GRATE_CUTOUT)
        {
            r_lo = 0.20; r_hi = 0.38;
            metal_w = mix(0.70, 0.90, smask);
        }
        else // ARCH_MAT_METAL_PANEL
        {
            r_lo = 0.16; r_hi = 0.34;
            metal_w = mix(0.62, 0.86, clamp(smask * 0.75 + lut_mask * 0.25, 0.0, 1.0));
        }
    }
    else if (faction == ARCH_FACTION_UNSC)
    {
        // UNSC industrial military painted steel decks & bulkheads + bare-steel edge-wear reveal
        float wear_edge = clamp(edge_ridge * relief_w * 0.78 + smoothstep(0.64, 0.92, lut_mask) * 0.30, 0.0, 1.0);
        vec3 steel_f0 = vec3(0.55, 0.57, 0.60);

        if (archetype == ARCH_MAT_POLISHED_FLOOR)
        {
            r_lo = 0.26; r_hi = 0.46;
            float base_m = mix(0.28, 0.58, smask);
            metal_w = clamp(mix(base_m, 0.82, wear_edge * 0.45), 0.0, 0.92);
            alloy_f0 = mix(mix(steel_f0, retail_metal_tint * 0.72, 0.45), steel_f0, wear_edge * 0.55);
        }
        else if (archetype == ARCH_MAT_TRIM_STRIP || archetype == ARCH_MAT_GRATE_CUTOUT)
        {
            r_lo = 0.24; r_hi = 0.44;
            metal_w = mix(0.64, 0.86, smask);
            alloy_f0 = mix(steel_f0, retail_metal_tint * 0.74, 0.42);
        }
        else if (archetype == ARCH_MAT_COPPER_ALLOY)
        {
            r_lo = 0.24; r_hi = 0.42;
            metal_w = mix(0.76, 0.92, smask);
            alloy_f0 = mix(vec3(0.84, 0.58, 0.34), retail_metal_tint * vec3(0.90, 0.72, 0.48), 0.45);
        }
        else if (archetype == ARCH_MAT_CONCRETE_STONE || archetype == ARCH_MAT_MATTE_STRUCT)
        {
            r_lo = 0.62; r_hi = 0.88;
            metal_w = 0.0;
            diel_f0 = vec3(0.040);
            diel_f90 = vec3(0.68);
        }
        else // ARCH_MAT_METAL_PANEL: matte-to-satin painted bulkhead with bare-steel edge-wear reveal
        {
            float paint_r_lo = 0.38, paint_r_hi = 0.68;
            float steel_r_lo = 0.24, steel_r_hi = 0.36;
            float wear_w = wear_edge * 0.58;
            r_lo = mix(paint_r_lo, steel_r_lo, wear_w);
            r_hi = mix(paint_r_hi, steel_r_hi, wear_w);
            float base_m = mix(0.10, 0.36, smask);
            metal_w = clamp(mix(base_m, 0.78, wear_w), 0.0, 0.88);
            alloy_f0 = mix(mix(steel_f0, retail_metal_tint * 0.68, 0.48), steel_f0, wear_w);
        }
        alloy_f90 = mix(vec3(1.0), alloy_f0, 0.25);
    }
    else
    {
        // Faction 0: Forerunner — sleek machined anodized titanium walls & doors, polished floors
        // (untouched), copper conduits, and weathered megalithic concrete/stone (Blood Gulch bases).
        if (archetype == ARCH_MAT_POLISHED_FLOOR)
        {
            r_lo = 0.14; r_hi = 0.28;
            metal_w = mix(0.65, 0.88, clamp(smask * 0.78 + lut_mask * 0.22, 0.0, 1.0));
            alloy_f0 = mix(vec3(0.62, 0.65, 0.70), retail_metal_tint * 0.80, 0.50);
            alloy_f90 = mix(vec3(1.0), alloy_f0, 0.25);
        }
        else if (archetype == ARCH_MAT_TRIM_STRIP)
        {
            r_lo = 0.20; r_hi = 0.38;
            metal_w = mix(0.62, 0.86, smask);
            alloy_f0 = mix(vec3(0.54, 0.57, 0.63), retail_metal_tint * 0.76, 0.52);
            alloy_f90 = mix(vec3(0.90), alloy_f0, 0.28);
        }
        else if (archetype == ARCH_MAT_CONCRETE_STONE)
        {
            r_lo = 0.58; r_hi = 0.86;
            metal_w = 0.0;
            diel_f0 = vec3(0.042);
            diel_f90 = vec3(0.72);
            alloy_f90 = mix(vec3(1.0), alloy_f0, 0.25);
        }
        else if (archetype == ARCH_MAT_COPPER_ALLOY)
        {
            r_lo = 0.26; r_hi = 0.42;
            metal_w = mix(0.72, 0.90, smask);
            alloy_f0 = mix(vec3(0.82, 0.54, 0.32), retail_metal_tint * vec3(0.90, 0.72, 0.48), 0.45);
            alloy_f90 = mix(vec3(0.92), alloy_f0, 0.28);
        }
        else if (archetype == ARCH_MAT_GRATE_CUTOUT)
        {
            r_lo = 0.28; r_hi = 0.48;
            metal_w = mix(0.68, 0.88, smask);
            alloy_f0 = mix(vec3(0.54, 0.57, 0.62), retail_metal_tint * 0.74, 0.48);
            alloy_f90 = mix(vec3(1.0), alloy_f0, 0.25);
        }
        else if (archetype == ARCH_MAT_MATTE_STRUCT)
        {
            r_lo = 0.62; r_hi = 0.88;
            metal_w = mix(0.0, 0.10, smask * lut_mask);
            diel_f0 = vec3(0.038);
            diel_f90 = vec3(0.62);
            alloy_f0 = mix(vec3(0.46, 0.49, 0.53), retail_metal_tint * 0.66, 0.50);
            alloy_f90 = mix(vec3(1.0), alloy_f0, 0.25);
        }
        else // ARCH_MAT_METAL_PANEL: satin anodized titanium walls, exterior monoliths & blast doors
        {
            r_lo = 0.36; r_hi = 0.52;
            metal_w = mix(0.46, 0.70, clamp(smask * 0.78 + lut_mask * 0.22, 0.0, 1.0));
            alloy_f0 = mix(vec3(0.44, 0.47, 0.52), retail_metal_tint * 0.66, 0.56);
            alloy_f90 = mix(vec3(0.84), alloy_f0, 0.30);
            diel_f90 = vec3(0.82);
        }
    }

    // Honor curated materials.toml reflectance / specular tint cleanly without double-gamma crushing.
    // Honor Bungie's per-shader retail f0_perp & base_roughness so subtle weathered exterior
    // walls (e.g. Blood Gulch bases) stay weathered patina instead of mirror-chrome in direct sun,
    // while curated/high-F0 indoor corridors (c40, b30, a50, c20, a10) keep crisp metallic depth.
    if (!retail_is_specular && !is_biomass)
    {
        r_lo = max(r_lo, 0.54);
        r_hi = max(r_hi, 0.82);
        metal_w = min(metal_w, 0.12);
    }
    else if (curated_refl < 0.0 && !is_biomass)
    {
        float retail_f0_peak = max(retail_f0_perp.r, max(retail_f0_perp.g, retail_f0_perp.b));
        float f0_gate = smoothstep(0.02, 0.28, retail_f0_peak);
        metal_w *= mix(0.22, 1.0, f0_gate);
        if (curated_rough < 0.0 && retail_base_roughness < 0.99)
        {
            float r_ret = clamp(retail_base_roughness, 0.18, 0.85);
            r_lo = max(r_lo, r_ret * mix(0.88, 0.62, f0_gate));
            r_hi = max(r_hi, min(r_ret * 1.15, 0.88));
        }
    }

    if (curated_refl >= 0.0 && is_conductor)
    {
        // Honor curated materials.toml / Schema v2 conductor reflectance faithfully (both upward and
        // downward — never clamp upward with max(a_mx, cur_m) which overrides 0.34 weathered metal
        // to 0.64 chrome in sunlight!).
        float cur_m = clamp(curated_refl, 0.04, 0.96);
        float a_mx = max(alloy_f0.r, max(alloy_f0.g, alloy_f0.b));
        vec3 a_hue = (a_mx > 1.0e-3) ? (alloy_f0 / a_mx) : vec3(1.0);
        alloy_f0 = mix(alloy_f0, a_hue * cur_m, 0.85);
        metal_w = mix(metal_w, clamp(cur_m * 1.15, 0.25, 0.92), 0.65);
    }
    else if (curated_refl >= 0.0)
    {
        // Explicit dielectric survives f0 >= 0.20 without being coerced into conductor metal.
        diel_f0 = vec3(clamp(curated_refl, 0.01, 0.96));
        metal_w = 0.0;
    }

    if (spec_tint.a > 0.0)
    {
        float f_mag = max(max(alloy_f0.r, max(alloy_f0.g, alloy_f0.b)), max(curated_refl, 0.72));
        alloy_f0 = mix(alloy_f0, clamp(spec_tint.rgb * f_mag, vec3(0.0), vec3(0.98)), clamp(spec_tint.a, 0.0, 1.0));
        alloy_f90 = mix(vec3(1.0), spec_tint.rgb, 0.25);
    }

    // ---------- 6. Final Roughness, Exact Kaplanyan-Hill Specular AA, F0/F90 & Diffuse ----------
    // Honor Halo's authored per-texel specular mask (base_map.a * detail.a * bump.a) and curated
    // pt_finish (recess -> polished) so matte painted frames, grime, and recesses stay genuinely
    // rough and non-metallic while polished raised plates stay crisp (matching Unbiased PT contrast
    // without touching uniform-alpha surfaces where raw_spec_mask == 1.0).
    float env_cov = pow(clamp(raw_spec_mask, 0.0, 1.0), 2.2);
    float mask_cov = has_spec_flag ? pow(clamp(raw_spec_mask, 0.0, 1.0), 1.6) : 1.0;
    bool has_finish_recess = (finish_flags & 0x80000000u) != 0u;

    // Map Toksvig-mipped LUT micro-roughness across archetype [r_lo, r_hi] while honoring
    // Toksvig mip broadening at distance.
    float lut_var = clamp((lut_rough - 0.16) * 2.4, 0.0, 1.0);
    float r_lut = max(mix(r_lo, r_hi, lut_var), lut_rough * 0.85);
    if (curated_rough >= 0.0)
    {
        float cr = has_finish_recess
            ? pt_finish(finish_flags, clamp(curated_rough, 0.06, 0.95), env_cov)
            : clamp(curated_rough, 0.06, 0.95);
        // Enforce satin anodized titanium floor on broad Forerunner wall panels/doors so legacy
        // Lane-H materials.toml roughness (0.24..0.28) does not clip to white glare in direct sun;
        // POLISHED_FLOOR and TRIM_STRIP are excluded so floors and ribbed trims keep crisp pop.
        if (faction == ARCH_FACTION_FORERUNNER && archetype == ARCH_MAT_METAL_PANEL)
        {
            cr = max(cr, r_lo + 0.04);
        }
        r_lut = max(clamp(cr + (lut_var - 0.5) * 0.12, max(cr * 0.88, 0.08), min(cr + 0.14, 0.95)),
                    lut_rough * 0.85);
    }
    if (has_spec_flag && !is_biomass && !has_finish_recess)
    {
        // Per-texel roughness broadening where Halo's authored specular mask drops toward 0
        // (covers both non-finish stock environment shaders and Custom Edition maps).
        r_lut += (1.0 - mask_cov) * mix(0.28, 0.14, smoothstep(0.30, 0.70, r_lut));
    }
    // Seams & grooves trap dust/oxidation (rougher); never sharpen 1-pixel ridges (prevents edge fireflies)
    float r_seam_delta = 0.12 * seam_depth * relief_w;
    float r_floor = (faction == ARCH_FACTION_FORERUNNER && archetype == ARCH_MAT_METAL_PANEL)
        ? r_lo : max(r_lo * 0.85, 0.08);
    float r_ceil = (has_spec_flag && !is_biomass) ? 0.95 : min(r_hi + 0.12, 0.95);
    out_roughness = clamp(r_lut + r_seam_delta, r_floor, r_ceil);

    // Resolve the finish before footprint broadening. Keep explicit burnt
    // roughness and emissive fixtures. Coverage alpha never drives the grate.
    if ((panel || deck || rib) && finish_w > 0.)
    {
        float value=dot(t0_rgb,vec3(.25,.625,.125));
        float lip=clamp(length(bevel_slope)*alb_res_att,0.,1.);
        float high=clamp((edge_ridge+.46*lip)*relief_w,0.,1.);
        float recess=seam_depth*relief_w;
        float scuff=clamp(.52*lut_mask+.30*smask+.18*high,0.,1.);
        float target=out_roughness;
        if (deck)
        {
            float valley=archetype==ARCH_MAT_GRATE_CUTOUT ? 1.-smoothstep(.09,.183,value) : 1.-smoothstep(.12,.35,value);
            float channel=clamp(valley+.82*recess,0.,1.);
            float tread=.48-.14*scuff;
            target=mix(tread,.72+.13*max(recess,1.-scuff),channel);
            metal_w*=1.-.9*channel*finish_w;
            total_ao*=1.-.22*finish_w*channel;
        }
        else if (rib)
        {
            float dark=1.-smoothstep(.24,.51,value);
            target=mix(out_roughness,clamp(.49-.095*scuff-.064*high+.03*recess,.38,.52),dark);
            // Oxide highlights stay dielectric on a coated beam.
            if (!is_conductor && curated_refl <= .08)
                diel_f0=mix(diel_f0,vec3(.048,.053,.061),dark*finish_w*(.55+.45*high));
            total_ao*=1.-.18*finish_w*recess;
        }
        else
        {
            float worn=high*(.38+.62*lut_mask);
            target=mix(out_roughness,.325+.04*lut_var,worn);
            // Localized steel reveal only at source ridges and fastener lips.
            metal_w=mix(metal_w,.58,worn*finish_w);
            total_ao*=1.-.26*recess*finish_w;
        }
        out_roughness=mix(out_roughness,target,finish_w);
    }

    // Measured material response on opaque, unlit metal sheets only.
    // Keep authored recess finishes, polished floors (b30/b40/c20/c40 mirror reflections), and specular AA.
    float arch_film = 0.;
    if (faction <= ARCH_FACTION_COVENANT && archetype <= ARCH_MAT_COPPER_ALLOY &&
        archetype != ARCH_MAT_POLISHED_FLOOR && archetype != ARCH_MAT_CONCRETE_STONE &&
        !cutout && em_peak <= 0. && !has_finish_recess && finish_w > 0.)
    {
        float y = dot(t0_rgb, vec3(.25,.625,.125));
        float groove = clamp(seam_depth*relief_w + .58*(1.-smoothstep(.055,.24,y)),0.,1.);
        float ridge = edge_ridge*relief_w;
        float trim = archetype == ARCH_MAT_TRIM_STRIP ? 1. : ridge;
        float wear = 0.;
        if (geo_n.z > .86)
        {
            float runner = 1.-smoothstep(.14,.46,abs(fract(base_uv.x)-.5));
            wear = smoothstep(.86,.96,geo_n.z)*runner*(1.-groove);
        }
        float finish_r, finish_m;
        if (faction == ARCH_FACTION_FORERUNNER)
        {
            // Two integer-frequency passes along the rolling direction.
            float pixel = max(abs(dst_dx.y),abs(dst_dy.y));
            float fade = quality>=2 && has_derivs ? 1.-smoothstep(.18,.48,192.*pixel) : 0.;
            float grain = fade*(.63*sin(1206.37158*base_uv.y)+.37*sin(760.26542*base_uv.y));
            float copper = archetype==ARCH_MAT_COPPER_ALLOY ? 1. : 0.;
            finish_r = .429+.027*copper+.021*grain-.082*trim-.089*wear;
            finish_r = mix(finish_r,.705,groove);
            finish_m = (.66+.15*trim+.06*wear)*(1.-.78*groove);
            vec3 alloy = mix(vec3(.45,.48,.53),vec3(.565,.341,.175),copper);
            alloy_f0 = mix(alloy_f0,alloy,.38*finish_w*(1.-groove));
        }
        else
        {
            float purple = smoothstep(.018,.122,t0_rgb.b-t0_rgb.g);
            float silver = (1.-purple)*smoothstep(.32,.68,y);
            float tread = max(groove,(1.-smoothstep(.095,.255,y))*(1.-purple));
            float contour = sin(37.699112*base_uv.y+.74*cos(12.566371*base_uv.x));
            finish_r = mix(.383-.062*purple+.021*contour-.045*wear,.257,silver);
            finish_r = mix(finish_r,.805,tread);
            finish_m = mix(.51+.13*purple,.86,silver)*(1.-tread);
            vec3 tint = mix(vec3(.275,.175,.455),vec3(.57,.596,.635),silver);
            alloy_f0 = mix(alloy_f0,tint,finish_w*(.33*purple+.62*silver));
            arch_film = .165*finish_w*purple*(1.-tread)*(1.-silver);
        }
        total_ao *= 1.-.255*finish_w*groove;
        if (retail_is_specular)
            metal_w = mix(metal_w,finish_m,finish_w*(.55+.45*smask));
        out_roughness = mix(out_roughness,finish_r,finish_w);
    }

    // Subtle 2K CAD bevel edge-catch micro-polish (only on machined specular edges; matte recesses stay rough)
    if (has_cad_relief && edge_ridge > 0.01)
        out_roughness = clamp(out_roughness - 0.055 * edge_ridge, r_floor, r_ceil);

    // Retail/Strike-1 carved-groove roughness & raised-bevel edge-catch (strictly 0 on flat floor spans)
    if (bump_cavity > 0.005)
        out_roughness = clamp(out_roughness + 0.14 * bump_cavity, r_floor, r_ceil);
    if (bump_ridge > 0.005 && retail_is_specular &&
        archetype != ARCH_MAT_POLISHED_FLOOR && archetype != ARCH_MAT_CONCRETE_STONE)
    {
        out_roughness = clamp(out_roughness - 0.065 * bump_ridge, r_floor, r_ceil);
        alloy_f0 = clamp(alloy_f0 * (1.0 + 0.10 * bump_ridge), vec3(0.0), vec3(1.0));
    }

    // Exact combined Kaplanyan-Hill (2016) + Toksvig normal-variance specular AA over the FINAL
    // combined normal (geometry curvature + retail bump Jacobian + dead-zoned mip variance +
    // Sobel bevel curvature + dual-scale LUT slope variance): alpha'^2 = alpha^2 + min(2 * var, cap).
    float var_geo = (quality >= 2 && has_derivs) ? (0.5 * (dot(dnx, dnx) + dot(dny, dny))) : 0.0;
    float var_total = var_geo + var_bump_deriv + var_bump_mip + var_bevel + var_lut;
    if (!isnan(var_total) && !isinf(var_total) && var_total > 1.0e-6)
    {
        float r2 = out_roughness * out_roughness;
        float a2_aa = clamp(r2 * r2 + min(2.0 * var_total, 0.28), 0.0, 1.0);
        out_roughness = clamp(sqrt(sqrt(a2_aa)), out_roughness, 0.95);
    }

    // Attenuate metallic & dielectric F0/F90 in low-mask matte regions (no-op when raw_spec_mask == 1.0)
    // while keeping energy-conserving diffuse attenuation coupled to eff_metal.
    if (has_spec_flag && !is_biomass)
    {
        metal_w *= mix(0.10, 1.0, mask_cov);
        float diel_gate = mix(0.45, 1.0, mask_cov);
        diel_f0 *= diel_gate;
        diel_f90 *= diel_gate;
    }

    // Recessed seams slightly reduce metallic response (dirt/oxide in panel gaps)
    float eff_metal = clamp(metal_w * (1.0 - 0.40 * seam_depth * relief_w), 0.0, 0.98);
    float spec_ao   = mix(1.0, total_ao, 0.55);
    float graz_ao   = mix(1.0, total_ao, 0.40);

    out_f0      = clamp(mix(diel_f0, alloy_f0, eff_metal) * spec_ao, vec3(0.0), vec3(1.0));
    out_f90     = clamp(mix(diel_f90, alloy_f90, eff_metal) * graz_ao, vec3(0.0), vec3(1.0));
    out_diffuse = max(base_col * (1.0 - eff_metal * cond_diff_atten) * total_ao, vec3(0.0));
    if (arch_film > .002 && out_roughness < .46)
        pt_thin_film_apply(out_f0,out_f90,clamp(dot(n_out,view_dir),0.,1.),332.,1.46,
                           arch_film*(1.-smoothstep(.33,.46,out_roughness)));
    out_normal  = n_out;
}

// ---------- Hero Baked 2K Architectural BSP Tile + 5-Step POM Evaluator ----------
// Consumes on-demand hardware-repeated 2K pairs baked by lt2_surface_bake_unsc_bsp.comp:
//   normal_slot (RGBA8, Toksvig mipped): .rgb = DX tangent normal, .a = normalized height h in [0,1]
//   orm_slot    (RGBA8, Toksvig mipped): .r = micro-AO, .g = linear rough, .b = metalness,
//                                        .a = packed micro-albedo multiplier (0.25 + 1.50 * a)
// Primary (quality >= 2): 5-step linear + 1 linear-interpolation POM in exact physical world-unit
// contravariant UV space (zero aspect distortion on 4:1 trim sheets, zero seams across tile wrap),
// re-sampling retail albedo at pom_uv on opaque walls/ceilings so seams & rivets recess in 3D!
// Secondary glossy (quality == 1): 1-tap mip-filtered textureLod for exact reflection parity.
void arch_hero_bsp_eval(
    int quality,
    uint astra_prof,
    bool is_alpha_tested,
    bool has_albedo,
    uint albedo_slot,
    uint hero_norm_slot,
    uint hero_orm_slot,
    vec2 base_uv,
    vec2 dst_dx,
    vec2 dst_dy,
    bool has_derivs,
    vec3 world_pos,
    vec3 eye,
    vec3 view_dir,
    vec3 geo_n,
    mat3 tbn,
    vec3 dpx,
    vec3 dpy,
    vec3 dnx,
    vec3 dny,
    float cone_width,
    vec3 base_tint,
    vec3 fallback_diffuse,
    vec4 spec_tint,
    vec3 reflection_tint,
    out vec3 out_diffuse,
    out vec3 out_normal,
    out float out_roughness,
    out vec3 out_f0,
    out vec3 out_f90)
{
    uint faction = astra_prof >> 5u;
    float cam_dist = length(world_pos - eye);

    vec2 eval_uv = base_uv;
    float pom_ao = 1.0;

    // 1. Primary 5-step Parallax Occlusion Mapping (exact contravariant UV gradients in world units)
    if (quality >= 2 && has_derivs && cam_dist < 14.0)
    {
        float dist_fade = 1.0 - smoothstep(8.0, 14.0, cam_dist);
        float ndv = dot(geo_n, view_dir);
        float area_sign = dot(geo_n, cross(dpx, dpy));
        if (dist_fade > 0.01 && ndv > 0.08 && abs(area_sign) > 1.0e-18)
        {
            vec3 dp2perp = cross(dpy, geo_n);
            vec3 dp1perp = cross(geo_n, dpx);
            float inv_area = 1.0 / area_sign;
            vec3 grad_u = (dp2perp * dst_dx.x + dp1perp * dst_dy.x) * inv_area;
            vec3 grad_v = (dp2perp * dst_dx.y + dp1perp * dst_dy.y) * inv_area;

            // Physical relief depth in Halo world units (1 wu ~= 3.048 m => 0.0055 wu ~= 1.7 cm)
            float depth_wu = (is_alpha_tested ? 0.0020 : 0.0055) * dist_fade;
            float inv_ndv = 1.0 / max(ndv, 0.38);
            // Stepping into the surface along I = -view_dir shifts UV by dot(grad_uv, -view_dir) * depth / ndv
            vec2 max_shift = vec2(dot(grad_u, -view_dir), dot(grad_v, -view_dir)) * (depth_wu * inv_ndv);
            float shift_len = length(max_shift);
            if (shift_len > 0.035)
                max_shift *= 0.035 / shift_len;

            if (shift_len > 1.0e-5)
            {
                const int POM_STEPS = 5;
                float step_z = 1.0 / float(POM_STEPS);
                vec2 step_uv = max_shift * step_z;

                // Evaluate height at mip 0..1 smoothly based on UV footprint so distant POM never aliases
                vec2 tex_sz = vec2(textureSize(hit_textures[nonuniformEXT(hero_norm_slot)], 0));
                float fp_px = max(length(dst_dx * tex_sz), length(dst_dy * tex_sz));
                float pom_lod = clamp(log2(max(fp_px, 1.0)), 0.0, 2.5);

                float cur_z = 1.0;
                vec2 cur_uv = base_uv;
                float prev_h = textureLod(hit_textures[nonuniformEXT(hero_norm_slot)], cur_uv, pom_lod).a;
                float prev_z = 1.0;
                float hit_h = prev_h;

                for (int i = 0; i < POM_STEPS; i++)
                {
                    if (cur_z <= prev_h)
                        break;
                    prev_z = cur_z;
                    cur_z -= step_z;
                    cur_uv += step_uv;
                    float cur_h = textureLod(hit_textures[nonuniformEXT(hero_norm_slot)], cur_uv, pom_lod).a;
                    if (cur_h >= cur_z)
                    {
                        // 1-step exact secant interpolation between (prev_z, prev_h) and (cur_z, cur_h)
                        float d_after  = cur_h - cur_z;
                        float d_before = prev_z - prev_h;
                        float w = clamp(d_after / max(d_after + d_before, 1.0e-5), 0.0, 1.0);
                        cur_uv -= step_uv * w;
                        hit_h = mix(cur_h, prev_h, w);
                        break;
                    }
                    prev_h = cur_h;
                    hit_h = cur_h;
                }

                eval_uv = cur_uv;
                // Subtle physical crevice self-occlusion inside deep POM grooves
                float depth_below = clamp(0.60 - hit_h, 0.0, 0.55);
                pom_ao = clamp(1.0 - depth_below * 0.42 * dist_fade, 0.72, 1.0);
            }
        }
    }

    // 2. Fetch 2K Toksvig Normal + ORM (hardware repeat + full anisotropy on primary; cone LOD on secondary)
    vec4 hero_n_tex, hero_orm;
    if (quality >= 2 && has_derivs)
    {
        hero_n_tex = textureGrad(hit_textures[nonuniformEXT(hero_norm_slot)], eval_uv, dst_dx, dst_dy);
        hero_orm   = textureGrad(hit_textures[nonuniformEXT(hero_orm_slot)], eval_uv, dst_dx, dst_dy);
    }
    else
    {
        float lod_bias = clamp(log2(max(cone_width * 220.0, 1.0)), 0.0, 7.0);
        hero_n_tex = textureLod(hit_textures[nonuniformEXT(hero_norm_slot)], eval_uv, lod_bias);
        hero_orm   = textureLod(hit_textures[nonuniformEXT(hero_orm_slot)], eval_uv, lod_bias);
    }

    // 3. Re-sample retail albedo at pom_uv on opaque walls/ceilings so painted seams recess in 3D!
    vec3 base_col = fallback_diffuse;
    if (quality >= 2 && has_derivs && has_albedo && !is_alpha_tested)
    {
        vec3 t0_pom = textureGrad(hit_textures[nonuniformEXT(albedo_slot)], eval_uv, dst_dx, dst_dy).rgb;
        base_col = clamp(base_tint * pow(clamp(t0_pom, 0.0, 1.0), vec3(2.2)), vec3(0.0), vec3(1.0));
    }

    // Apply 2K micro-albedo breakup (softened on deep scorch/soot so burn variants stay rich & dark)
    float alb_mod = clamp(0.25 + 1.50 * hero_orm.a, 0.65, 1.35);
    float base_lum = dot(base_col, vec3(0.2126, 0.7152, 0.0722));
    float burn_soft = smoothstep(0.008, 0.045, base_lum);
    base_col = clamp(base_col * mix(1.0, alb_mod, 0.35 + 0.65 * burn_soft), vec3(0.0), vec3(1.0));

    // 4. Decode 2K DX tangent-space normal with exact handedness-safe UV tangent axes
    vec3 t = (hero_n_tex.rgb * 255.0 - vec3(128.0)) * (1.0 / 127.0);
    vec3 n_out;
    if (quality >= 2 && has_derivs)
    {
        vec3 tu, tv;
        arch_uv_tangent_axes(geo_n, dpx, dpy, dst_dx, dst_dy, tbn, tu, tv);
        vec3 p = tu * t.x - tv * t.y + geo_n * max(t.z, 0.001);
        float p2 = dot(p, p);
        n_out = (p2 > 1.0e-8) ? (p * inversesqrt(p2)) : geo_n;
    }
    else
    {
        vec3 p = tbn[0] * t.x - tbn[1] * t.y + tbn[2] * max(t.z, 0.001);
        float p2 = dot(p, p);
        n_out = (p2 > 1.0e-8) ? (p * inversesqrt(p2)) : geo_n;
    }

    // Grazing-angle safety clamp so normal never flips below view horizon
    float ndv_g = dot(geo_n, view_dir);
    float ndv_s = dot(n_out, view_dir);
    if (ndv_s < 0.06 && ndv_g > 0.0)
        n_out = normalize(n_out + view_dir * (0.06 - ndv_s) + geo_n * 0.04);

    // 5. Physical GGX PBR evaluation (Toksvig-mipped roughness + Kaplanyan-Hill geometry curvature AA)
    float total_ao = clamp(hero_orm.r * pom_ao, 0.20, 1.0);
    float rough = clamp(hero_orm.g, 0.16, 0.94);
    if (quality >= 2 && has_derivs)
    {
        float var_geo = 0.5 * (dot(dnx, dnx) + dot(dny, dny));
        if (!isnan(var_geo) && !isinf(var_geo) && var_geo > 1.0e-6)
        {
            float r2 = rough * rough;
            float a2_aa = clamp(r2 * r2 + min(2.0 * var_geo, 0.24), 0.0, 1.0);
            rough = clamp(sqrt(sqrt(a2_aa)), rough, 0.95);
        }
    }

    // Soot/charred burn variants get slightly rougher, less metallic scorch automatically
    // (threshold tuned strictly below clean dark forged gunmetal so beams stay metallic!)
    float scorch_w = 1.0 - smoothstep(0.004, 0.020, base_lum);
    float eff_metal = clamp(hero_orm.b * mix(1.0, 0.45, scorch_w), 0.0, 0.94);
    rough = clamp(rough + 0.16 * scorch_w, 0.16, 0.95);

    vec3 retail_metal_tint = clamp(pow(max(base_col, vec3(0.01)), vec3(0.45)), vec3(0.18), vec3(0.95));
    vec3 steel_f0 = (faction == ARCH_FACTION_UNSC) ? vec3(0.55, 0.57, 0.60) : vec3(0.54, 0.56, 0.60);
    vec3 alloy_f0 = mix(steel_f0, retail_metal_tint * 0.78, 0.44);
    if (spec_tint.a > 0.0)
        alloy_f0 = mix(alloy_f0, clamp(spec_tint.rgb * 0.80, vec3(0.0), vec3(0.96)), clamp(spec_tint.a, 0.0, 1.0));
    vec3 alloy_f90 = mix(vec3(1.0), alloy_f0, 0.25);
    if (faction == ARCH_FACTION_COVENANT)
    {
        uint archetype = astra_prof & 0x1Fu;
        // The floor tint is already in the new albedo. Recover the neutral
        // substrate for the conductor calculation to avoid tinting it twice.
        vec3 substrate = archetype == ARCH_MAT_POLISHED_FLOOR ? base_col / vec3(1.14,.68,1.38) : base_col;
        float peak = max(substrate.r, max(substrate.g, substrate.b));
        vec3 hue = peak > .001 ? clamp(substrate / peak, vec3(.25), vec3(1.)) : vec3(1.);
        vec3 tint = mix(vec3(.65), hue * clamp(.60 + .55 * sqrt(peak), .55, 1.), .72);
        arch_cov_reflection(archetype, n_out, view_dir, reflection_tint, hue, tint, alloy_f0, alloy_f90);
    }

    vec3 diel_f0 = vec3(0.042);
    vec3 diel_f90 = vec3(0.84);

    float spec_ao = mix(1.0, total_ao, 0.55);
    float graz_ao = mix(1.0, total_ao, 0.40);

    out_f0        = clamp(mix(diel_f0, alloy_f0, eff_metal) * spec_ao, vec3(0.0), vec3(1.0));
    out_f90       = clamp(mix(diel_f90, alloy_f90, eff_metal) * graz_ao, vec3(0.0), vec3(1.0));
    // Match the stock nanolaminate's pigmented substrate under the conductor.
    float attenuation = faction == ARCH_FACTION_COVENANT ? .72 : .96;
    out_diffuse   = max(base_col * (1.0 - eff_metal * attenuation) * total_ao, vec3(0.0));
    out_roughness = rough;
    out_normal    = n_out;
}

#endif // ARCH_PBR_GLSL
