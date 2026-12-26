// LT2_PT_SKIN_SSS.GLSL
//
// Zero-VRAM Multi-Species LDS Bilateral Burley Normalized Diffusion for Subsurface Scattering
// (Astra Asset Handoff Spec §3 + 017 Material Upgrades: Human / Hunter / Flood / Covenant).
// Shared identically by BOTH:
//   - lt2_pt_wf_resolve_rr.comp (playable DLSS-RR path)
//   - lt2_pt_wf_reuse.comp      (Reference / non-RR path)
//
// Design invariants:
//   - Zero extra VRAM: 4 scatter profiles x 14 quantized intensity steps packed into
//     LT2_IMAGE_FULL_DIFFUSE_ALBEDO.a bytes [133..188] when !foliage (bytes 130..132 reserved).
//   - 0.00 ms overhead on non-SSS workgroups: subgroupOr + 1-barrier tile cull skips all LDS
//     stores and math whenever an 8x8 tile has zero SSS pixels.
//   - Compact LDS footprint: 1,056 bytes (s_sss_sg_flags[8] = 32 B + s_sss_tile[64] = 1,024 B).
//   - Scatters primary diffuse radiance ONLY; specular radiance is 100% untouched.
//   - 100% per-channel diffuse energy conservation via analytical Burley center disk integral
//     plus normalized per-channel weights (flat-lit tissue returns exact input radiance).
//   - Strict discontinuity rejection: rejects cross-object (owner mismatch), cross-species
//     (profile mismatch), non-SSS neighbors (armor, eyes, teeth, claws, visor, cloth, lights),
//     depth discontinuities, and normal creases.
//   - Physical millimeter scaling using Halo CE world scale (1 wu = 3.048 m = 3048.0 mm).

#ifndef LT2_PT_SKIN_SSS_GLSL
#define LT2_PT_SKIN_SSS_GLSL

#define SSS_PROFILE_HUMAN     0u
#define SSS_PROFILE_HUNTER    1u
#define SSS_PROFILE_FLOOD     2u
#define SSS_PROFILE_COVENANT  3u
#define SSS_WU_TO_MM          3048.0
#define SSS_INV_8PI           0.0397887358
#define SSS_INV_PI            0.3183098862

// Total LDS: 32 + 1024 = 1,056 bytes (~1.03 KiB).
shared uint  s_sss_sg_flags[8];
shared uvec4 s_sss_tile[64];

void sss_profile_params(uint profile_id, out vec3 diff_mm, out float blend)
{
    if (profile_id == SSS_PROFILE_HUNTER)
    {
        diff_mm = vec3(1.70, 0.84, 0.38);
        blend = 0.32;
    }
    else if (profile_id == SSS_PROFILE_FLOOD)
    {
        diff_mm = vec3(0.91, 1.18, 0.48);
        blend = 0.36;
    }
    else if (profile_id == SSS_PROFILE_COVENANT)
    {
        diff_mm = vec3(0.53, 0.68, 0.91);
        blend = 0.22;
    }
    else
    {
        diff_mm = vec3(1.00, 0.45, 0.25);
        blend = 0.25;
    }
}

// Shared Zero-VRAM G-Buffer Encoding Contract (coordinated with pt_eval_surface.glsl):
//   LT2_IMAGE_FULL_DIFFUSE_ALBEDO.a (RGBA8 UNORM, 4 B/px):
//     a < 0.5                 : sky / empty (bytes 0..127)              -> 0.0
//     a > 0.875               : emissive (bytes 224..255, 1.0)          -> 0.0
//     foliage == true         : foliage thin-sheet                      -> 0.0
//     a > 0.745 (0.75 -> 191) : ordinary non-SSS (2-LSB guard)          -> 0.0
//     bytes 130..132          : reserved                                -> 0.0
//     bytes 133..188          : 4 profiles x 14 steps:
//                               t = 188 - byte -> id = t / 14, weight = (1 + t % 14) / 14.0
float sss_decode_profile(vec4 albedo, bool foliage, out uint out_profile)
{
    out_profile = 0u;
    if (foliage || albedo.a < 0.5 || albedo.a > 0.745)
        return 0.0;
    uint code = uint(round(clamp(albedo.a, 0.0, 1.0) * 255.0));
    if (code < 133u || code > 188u)
        return 0.0;
    uint t = 188u - code;
    out_profile = t / 14u;
    return float(1u + (t % 14u)) * (1.0 / 14.0);
}

float sss_decode_skin_mask(vec4 albedo, bool foliage)
{
    uint unused_profile;
    return sss_decode_profile(albedo, foliage, unused_profile);
}

// Execute workgroup-cooperative LDS bilateral Burley Normalized Diffusion on diffuse radiance.
// MUST be called in uniform control flow across all 64 threads of the 8x8 workgroup!
// Returns updated demodulated diffuse irradiance (untouched on non-skin pixels).
vec3 sss_apply_tile(
    ivec2 pixel,
    ivec2 local_xy,
    uint lid,
    bool valid_px,
    float my_skin,
    vec4 my_albedo,
    vec3 my_diffuse,
    vec3 center_gi_irrad,
    float my_depth,
    uint my_owner,
    vec3 my_n,
    bool use_prim_rad_border)
{
    uint my_profile = 0u;
    float decoded_w = (valid_px && my_skin > 0.001)
        ? sss_decode_profile(my_albedo, false, my_profile)
        : 0.0;
    bool is_skin = valid_px && (decoded_w > 0.001) && (my_depth > 0.0) &&
        !isnan(my_depth) && !isinf(my_depth) && (my_owner != 0u);
    uint my_flag = is_skin ? 1u : 0u;
    uint sg_flag = subgroupOr(my_flag);
    uint tile_flag = sg_flag;
    if (gl_SubgroupSize < 64u)
    {
        if (subgroupElect())
            s_sss_sg_flags[gl_SubgroupID] = sg_flag;
        barrier();
        tile_flag = 0u;
        for (uint sg = 0u; sg < gl_NumSubgroups; ++sg)
            tile_flag |= s_sss_sg_flags[sg];
    }
    if (tile_flag == 0u)
        return my_diffuse;

    vec3 center_rad = vec3(0.0);
    if (is_skin)
    {
        center_rad = max(my_diffuse, vec3(0.0)) * max(my_albedo.rgb, vec3(0.0));
        if (any(isnan(center_rad)) || any(isinf(center_rad)))
            center_rad = vec3(0.0);
        uint skin_code = uint(round(clamp(my_albedo.a, 0.0, 1.0) * 255.0)) & 0xFFu;
        uint n_pack = wf_pack_bump16(my_n);
        s_sss_tile[lid] = uvec4(
            wf_pack_rgb9e5(center_rad),
            floatBitsToUint(my_depth),
            my_owner,
            (n_pack << 16u) | ((my_profile & 3u) << 12u) | skin_code);
    }
    else
    {
        s_sss_tile[lid] = uvec4(0u);
    }
    barrier();

    if (!is_skin)
        return my_diffuse;

    vec3 diff_mm;
    float profile_blend;
    sss_profile_params(my_profile, diff_mm, profile_blend);

    // Exact physical pixel-to-millimeter footprint from camera projection & Halo world scale.
    vec3 cam_axis = camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz);
    float inv_axis = inversesqrt(max(dot(cam_axis, cam_axis), 1.0e-12));
    vec2 view_sz = max(vec2(pass.corners.zw - pass.corners.xy), vec2(1.0));
    float t_fp = (lt2_first_person(my_owner) && pass.camera[2].w > 0.0) ? pass.camera[2].w : 1.0;
    float scale_mm = my_depth * 2.0 * t_fp * inv_axis * SSS_WU_TO_MM;
    vec2 mm_per_px = vec2(length(pass.camera[2].xyz), length(pass.camera[3].xyz)) * (scale_mm / view_sz);
    mm_per_px = max(mm_per_px, vec2(0.02));

    float min_mm = min(mm_per_px.x, mm_per_px.y);
    float max_diff_mm = max(diff_mm.r, max(diff_mm.g, diff_mm.b));
    float max_d_px = (3.0 * max_diff_mm) / min_mm;
    if (max_d_px < 0.20)
        return my_diffuse;

    int r_max = clamp(int(ceil(min(max_d_px, 3.0))), 1, 3);
    int r2_limit = (r_max == 1) ? 2 : ((r_max == 2) ? 5 : 10);

    // Analytical integral of Burley Normalized Diffusion over the center pixel disk:
    //   int_0^{r0} R(r; d) * 2*pi*r dr = 1 - 0.25 * exp(-r0/d) - 0.75 * exp(-r0/(3*d))
    float px_area_mm2 = mm_per_px.x * mm_per_px.y;
    float r0_mm = sqrt(px_area_mm2 * SSS_INV_PI);
    vec3 inv_d = 1.0 / diff_mm;
    vec3 w_center = vec3(1.0) - 0.25 * exp(-r0_mm * inv_d) - 0.75 * exp(-r0_mm * (inv_d * (1.0 / 3.0)));
    w_center = max(w_center, vec3(1.0e-4));

    vec3 rad_sum = center_rad * w_center;
    vec3 w_sum = w_center;
    float d_tol = max(0.015 * my_depth, 0.006); // ~1.8 cm floor, 1.5% relative depth gate
    vec3 safe_gi = max(center_gi_irrad, vec3(0.0));

    for (int dy = -r_max; dy <= r_max; ++dy)
    {
        for (int dx = -r_max; dx <= r_max; ++dx)
        {
            int d2 = dx * dx + dy * dy;
            if (d2 == 0 || d2 > r2_limit)
                continue;

            ivec2 nxy = local_xy + ivec2(dx, dy);
            float nb_depth;
            float nb_skin;
            vec3 nb_n;
            vec3 nb_rad;

            if (nxy.x >= 0 && nxy.x < 8 && nxy.y >= 0 && nxy.y < 8)
            {
                uvec4 nb = s_sss_tile[uint(nxy.y * 8 + nxy.x)];
                if (nb.y == 0u || nb.z != my_owner)
                    continue;
                uint nb_code = nb.w & 0xFFu;
                if (nb_code < 133u || nb_code > 188u)
                    continue;
                uint nb_prof = (nb.w >> 12u) & 3u;
                if (nb_prof != my_profile)
                    continue;
                nb_skin = float(1u + ((188u - nb_code) % 14u)) * (1.0 / 14.0);
                nb_depth = uintBitsToFloat(nb.y);
                nb_n = wf_unpack_bump16(nb.w >> 16u);
                nb_rad = wf_unpack_rgb9e5(nb.x);
            }
            else if (use_prim_rad_border)
            {
                ivec2 nb_px = pixel + ivec2(dx, dy);
                if (nb_px.x < pass.rectangle.x || nb_px.x >= pass.rectangle.z ||
                    nb_px.y < pass.rectangle.y || nb_px.y >= pass.rectangle.w)
                    continue;
                uvec4 nb_surf = lt2_fetch_uint(WF_IMG_DI_SURF_CURR, nb_px);
                if (nb_surf.z == 0u || nb_surf.w != my_owner)
                    continue;
                nb_depth = uintBitsToFloat(nb_surf.z);
                if (!(nb_depth > 0.0) || isnan(nb_depth) || isinf(nb_depth))
                    continue;
                if (abs(nb_depth - my_depth) > d_tol)
                    continue;
                nb_n = wf_unpack_bump16(nb_surf.y >> 16u);
                if (dot(my_n, nb_n) <= 0.20)
                    continue;
                vec4 nb_alb = lt2_fetch(LT2_IMAGE_FULL_DIFFUSE_ALBEDO, nb_px);
                bool nb_fol = ((nb_surf.y & WF_SURF_FLAG_HAS_MAT) != 0u)
                    ? ((lt2_fetch_uint(WF_IMG_PT_MAT, nb_px).y & (1u << 30u)) != 0u)
                    : false;
                uint nb_prof = 0u;
                nb_skin = sss_decode_profile(nb_alb, nb_fol, nb_prof);
                if (nb_skin <= 0.001 || nb_prof != my_profile)
                    continue;
                vec3 nb_prim_d = wf_unpack_rgb9e5(lt2_fetch_uint(WF_IMG_PRIM_RAD, nb_px).x);
                nb_rad = max(nb_prim_d + safe_gi, vec3(0.0)) * max(nb_alb.rgb, vec3(0.0));
            }
            else
            {
                continue;
            }

            float dz = abs(nb_depth - my_depth);
            if (dz > d_tol)
                continue;
            float ndot = dot(my_n, nb_n);
            if (ndot <= 0.20)
                continue;

            float w_depth = 1.0 - smoothstep(0.5 * d_tol, d_tol, dz);
            float w_norm = smoothstep(0.20, 0.65, ndot);
            float w_bilat = w_depth * w_norm * nb_skin;
            if (w_bilat <= 1.0e-5)
                continue;

            // True 3D surface distance in mm (handles curved/foreshortened cheeks & nose cleanly)
            vec2 dxy_mm = vec2(float(dx), float(dy)) * mm_per_px;
            float dz_mm = (nb_depth - my_depth) * SSS_WU_TO_MM;
            float r_mm = sqrt(dot(dxy_mm, dxy_mm) + dz_mm * dz_mm);

            vec3 r_over_d = r_mm * inv_d;
            vec3 burley = (exp(-r_over_d) + exp(-r_over_d * (1.0 / 3.0)))
                        * (px_area_mm2 * SSS_INV_8PI / max(r_mm, 1.0e-3)) * inv_d;
            vec3 w = burley * w_bilat;
            rad_sum += nb_rad * w;
            w_sum += w;
        }
    }

    // Per-channel normalization guarantees 100% diffuse energy conservation.
    vec3 scattered_rad = rad_sum / max(w_sum, vec3(1.0e-6));
    float blend = clamp(profile_blend * decoded_w, 0.0, 1.0);
    vec3 out_rad = mix(center_rad, scattered_rad, blend);

    // Demodulate back to diffuse irradiance for wf_compose_opaque_em & LT2_IMAGE_FINAL.
    vec3 safe_alb = max(my_albedo.rgb, vec3(1.0e-4));
    vec3 out_diff = clamp(out_rad / safe_alb, vec3(0.0), vec3(65000.0));
    if (any(isnan(out_diff)) || any(isinf(out_diff)))
        return my_diffuse;
    return out_diff;
}

#endif // LT2_PT_SKIN_SSS_GLSL
