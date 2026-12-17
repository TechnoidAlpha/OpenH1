// Shared Fused Pure-PT Compose helpers (used by lt2_pt_wf_reuse.comp and lt2_pt_wf_resolve_rr.comp).
#ifndef LT2_PT_WF_COMPOSE_GLSL
#define LT2_PT_WF_COMPOSE_GLSL

#include "lt2_fog_sim.glsl"

#define WF_COMPOSE_GRID_W 160
#define WF_COMPOSE_GRID_H 90
#define WF_COMPOSE_GRID_D 64
#define WF_COMPOSE_FOG_TEXEL 2
#define WF_COMPOSE_SKY_ALPHA 24000.0
#define WF_COMPOSE_VOL_GRID (LT2_IMAGE_OWN_VOLUME + 0)
#define WF_COMPOSE_VOL_SUN  (LT2_IMAGE_OWN_VOLUME + 2)
#ifndef PT_IMG_DECAL_LIGHT
#define PT_IMG_DECAL_LIGHT  93
#endif
#ifndef PT_FLAG_DECAL_LIGHT
#define PT_FLAG_DECAL_LIGHT (1u << 25u)
#endif

vec4 wf_compose_fog_cells(ivec2 pixel, float z)
{
    int last = WF_COMPOSE_GRID_H * WF_COMPOSE_GRID_D;
    vec4 view = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(0, last), 0);
    vec4 clip = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    vec3 cell = vec3((vec2(pixel) + 0.5 - view.xy) / max(view.zw - view.xy, vec2(1.0)) *
        vec2(WF_COMPOSE_GRID_W, WF_COMPOSE_GRID_H),
        log2(max(z, near) / near) / log2(far / near) * float(WF_COMPOSE_GRID_D)) - 0.5;
    cell = clamp(cell, vec3(0.0), vec3(WF_COMPOSE_GRID_W - 1, WF_COMPOSE_GRID_H - 1, WF_COMPOSE_GRID_D - 1));
    int z0 = int(floor(cell.z));
    int z1 = min(z0 + 1, WF_COMPOSE_GRID_D - 1);
    float fz = cell.z - float(z0);
    vec2 inv_size = 1.0 / vec2(textureSize(lt2_float[WF_COMPOSE_VOL_GRID], 0));
    float u = (float(2 * WF_COMPOSE_GRID_W) + cell.x + 0.5) * inv_size.x;
    float v0 = (float(z0 * WF_COMPOSE_GRID_H) + cell.y + 0.5) * inv_size.y;
    float v1 = (float(z1 * WF_COMPOSE_GRID_H) + cell.y + 0.5) * inv_size.y;
    vec4 s0 = textureLod(sampler2D(lt2_float[WF_COMPOSE_VOL_GRID], lt2_linear), vec2(u, v0), 0.0);
    vec4 s1 = z1 != z0 ? textureLod(sampler2D(lt2_float[WF_COMPOSE_VOL_GRID], lt2_linear), vec2(u, v1), 0.0) : s0;
    return max(mix(s0, s1, fz), vec4(0.0));
}

vec3 wf_compose_fog_ratio(ivec2 pixel, float z)
{
    vec3 r = max(wf_compose_fog_cells(pixel, z).rgb, vec3(0.0));
    float peak = max(r.r, max(r.g, r.b));
    if (peak > 1.15)
    {
        float mapped = 1.15 + 0.45 * (peak - 1.15) / (peak - 1.15 + 0.45);
        r *= mapped / peak;
    }
    return r;
}

vec3 wf_compose_air_surface(ivec2 pixel, uvec4 words)
{
    if (words.z == 0u || lt2_first_person(words.w))
        return vec3(0.0);
    ivec2 air_size = textureSize(lt2_float[WF_COMPOSE_VOL_SUN], 0);
    if (air_size.x <= 1)
        return vec3(0.0);
    if (air_size.x >= pass.size.x)
    {
        vec4 s = texelFetch(lt2_float[WF_COMPOSE_VOL_SUN], pixel, 0);
        return abs(s.a) > WF_COMPOSE_SKY_ALPHA ? vec3(0.0) : s.rgb;
    }
    float dist = uintBitsToFloat(words.z);
    vec2 screen = (vec2(pixel) + 0.5 - vec2(own.full_corners.xy)) * 2.0 /
        max(vec2(own.full_corners.zw - own.full_corners.xy), vec2(1.0)) - 1.0;
    int vs = max(1, (pass.size.x + air_size.x - 1) / air_size.x);
    ivec4 air_corners = ivec4(pass.corners.xy / vs, (pass.corners.zw + vs - 1) / vs);
    vec2 at = vec2(air_corners.xy) + (screen + 1.0) * 0.5 * vec2(air_corners.zw - air_corners.xy) - 0.5;
    ivec2 base = ivec2(floor(at));
    vec2 f = clamp(at - vec2(base), vec2(0.0), vec2(1.0));
    vec3 air_sum = vec3(0.0);
    float w_sum = 0.0;
    bool any_valid = false;
    bool any_nonzero = false;
    for (int k = 0; k < 4; ++k)
    {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 tc = clamp(base + o, air_corners.xy, air_corners.zw - 1);
        vec4 s = texelFetch(lt2_float[WF_COMPOSE_VOL_SUN], tc, 0);
        if (s.a == 0.0 || abs(s.a) > WF_COMPOSE_SKY_ALPHA)
            continue;
        any_valid = true;
        float apart = abs(s.a - dist) / (0.05 * dist + 1.0e-4);
        vec2 d = vec2(o) - f;
        float wb = max(0.0, 1.0 - abs(d.x)) * max(0.0, 1.0 - abs(d.y)) * exp(-apart * apart);
        air_sum += wb * s.rgb;
        w_sum += wb;
        if (any(notEqual(s.rgb, vec3(0.0))))
            any_nonzero = true;
    }
    if (w_sum > 1.0e-4)
        return any_nonzero ? (air_sum / w_sum) : vec3(0.0);
    // If all 4 bilinear neighbors were empty/sky (e.g. roofed indoor rooms with zero air),
    // skip the 9-tap 3x3 depth-mismatch fallback completely.
    if (!any_valid)
        return vec3(0.0);
    ivec2 center = clamp(ivec2(floor(at + 0.5)), air_corners.xy, air_corners.zw - 1);
    vec3 sum3 = vec3(0.0), best3_air = vec3(0.0);
    float w3 = 0.0, best3_apart = 1.0e30, best3_dist = 1.0e6;
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            ivec2 tc = clamp(center + ivec2(dx, dy), air_corners.xy, air_corners.zw - 1);
            vec4 s = texelFetch(lt2_float[WF_COMPOSE_VOL_SUN], tc, 0);
            if (s.a == 0.0 || abs(s.a) > WF_COMPOSE_SKY_ALPHA)
                continue;
            float apart = abs(s.a - dist) / (0.10 * dist + 1.0e-4);
            vec2 d = vec2(tc) - at;
            float wt = exp(-dot(d, d) * 0.5) * exp(-apart * apart);
            sum3 += wt * s.rgb;
            w3 += wt;
            if (apart < best3_apart)
            {
                best3_apart = apart;
                best3_air = s.rgb;
                best3_dist = s.a;
            }
        }
    }
    if (w3 > 1.0e-4)
        return sum3 / w3;
    if (best3_apart < 1.0e20)
    {
        float ratio = best3_dist / max(dist, 1.0e-4);
        float keep = (ratio > 1.0) ? (1.0 - smoothstep(1.15, 1.8, ratio)) : smoothstep(0.35, 0.90, ratio);
        return best3_air * keep;
    }
    return vec3(0.0);
}

vec3 wf_compose_sky_air(ivec2 pixel, bool beams_only)
{
    ivec2 air_size = textureSize(lt2_float[WF_COMPOSE_VOL_SUN], 0);
    if (air_size.x <= 1)
        return vec3(0.0);
    if (air_size.x >= pass.size.x)
    {
        vec4 s = texelFetch(lt2_float[WF_COMPOSE_VOL_SUN], pixel, 0);
        if (beams_only)
            return s.a > WF_COMPOSE_SKY_ALPHA ? max(s.rgb, vec3(0.0)) : vec3(0.0);
        return abs(s.a) > WF_COMPOSE_SKY_ALPHA ? s.rgb : vec3(0.0);
    }
    vec2 screen = (vec2(pixel) + 0.5 - vec2(own.full_corners.xy)) * 2.0 /
        max(vec2(own.full_corners.zw - own.full_corners.xy), vec2(1.0)) - 1.0;
    int vs = max(1, (pass.size.x + air_size.x - 1) / air_size.x);
    ivec4 air_corners = ivec4(pass.corners.xy / vs, (pass.corners.zw + vs - 1) / vs);
    vec2 at = vec2(air_corners.xy) + (screen + 1.0) * 0.5 * vec2(air_corners.zw - air_corners.xy) - 0.5;
    ivec2 base = ivec2(floor(at));
    vec2 f = clamp(at - vec2(base), vec2(0.0), vec2(1.0));
    vec3 air_sum = vec3(0.0);
    float w_sum = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 tc = clamp(base + o, air_corners.xy, air_corners.zw - 1);
        vec4 s = texelFetch(lt2_float[WF_COMPOSE_VOL_SUN], tc, 0);
        if (abs(s.a) > WF_COMPOSE_SKY_ALPHA)
        {
            vec2 d = vec2(o) - f;
            float wb = max(0.0, 1.0 - abs(d.x)) * max(0.0, 1.0 - abs(d.y));
            if (!beams_only || s.a > WF_COMPOSE_SKY_ALPHA)
                air_sum += wb * (beams_only ? max(s.rgb, vec3(0.0)) : s.rgb);
            w_sum += wb;
        }
    }
    if (w_sum > 1.0e-5)
        return air_sum / w_sum;
    if (beams_only)
        return vec3(0.0);
    ivec2 center = clamp(ivec2(floor(at + 0.5)), air_corners.xy, air_corners.zw - 1);
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            ivec2 tc = clamp(center + ivec2(dx, dy), air_corners.xy, air_corners.zw - 1);
            vec4 s = texelFetch(lt2_float[WF_COMPOSE_VOL_SUN], tc, 0);
            if (abs(s.a) > WF_COMPOSE_SKY_ALPHA)
            {
                vec2 d = vec2(tc) - at;
                float wt = exp(-dot(d, d) * 0.5);
                air_sum += wt * s.rgb;
                w_sum += wt;
            }
        }
    }
    return w_sum > 1.0e-5 ? air_sum / w_sum : vec3(0.0);
}

vec3 wf_compose_dither(vec3 rgb, ivec2 pixel)
{
    float n = fract(52.9829189 * fract(dot(vec2(pixel) + 0.5, vec2(0.06711056, 0.00583715))));
    float tri = n * 2.0 - 1.0;
    tri = sign(tri) * (1.0 - sqrt(max(1.0 - abs(tri), 0.0)));
    float d = tri * (1.0 / 255.0);
    return max(rgb + d * min(rgb * 255.0, vec3(1.0)), vec3(0.0));
}

void wf_compose_store_pre_transp(ivec2 pixel, vec3 out_rgb, float em_peak, bool pt_linear)
{
    if ((own.seed.w & WF_FLAG_PRE_TRANSP) == 0u)
        return;
    float em_bias = smoothstep(0.6, 2.5, em_peak) * 0.65;
    if (pt_linear)
    {
        // Layer 3 pure linear HDR: post-RR transparents run after DLSS-RR, so DLSS-RR reads
        // channel R of WF_IMG_PRE_TRANSP directly as bias_current_color_mask (zero rr_transfer pass).
        imageStore(lt2_float_out[WF_IMG_PRE_TRANSP], pixel, vec4(em_bias, 0.0, 0.0, em_bias));
        return;
    }
    vec3 c = max(out_rgb, vec3(0.0));
    vec3 enc = clamp(c / (1.0 + c), 0.0, 1.0);
    imageStore(lt2_float_out[WF_IMG_PRE_TRANSP], pixel, vec4(enc, em_bias));
}

void wf_compose_sky(ivec2 pixel, bool clear_flag, bool air_on, bool rr_target)
{
    bool pt_linear = rr_target && ((pass.sky.y & 1u) != 0u);
    bool sky_already_linear = (pass.sky.y & 2u) != 0u;
    bool has_grid = textureSize(lt2_float[WF_COMPOSE_VOL_GRID], 0).x >= 3 * WF_COMPOSE_GRID_W;
    vec3 pt_shafts = vec3(0.0);
    if (lt2_pt_volume_active())
    {
        vec4 pt_vol = lt2_fetch(LT2_IMAGE_PT_VOLUME, pixel);
        if (pt_vol.a < 0.0)
            pt_shafts = max(pt_vol.rgb, vec3(0.0));
    }
    if (clear_flag && has_grid)
    {
        int last = WF_COMPOSE_GRID_H * WF_COMPOSE_GRID_D;
        Fog fog = Fog(
            texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL, last), 0),
            texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 1, last), 0),
            texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 2, last), 0));
        if (fog_present(fog))
        {
            float far = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(1, last), 0).y;
            vec3 sky_air = (air_on ? wf_compose_sky_air(pixel, false) : vec3(0.0)) + pt_shafts;
            vec3 atm_col = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 5, last), 0).rgb;
            vec3 clear_lin = max(atm_col * wf_compose_fog_ratio(pixel, far) + sky_air, vec3(0.0));
            if (pt_linear)
            {
                if (any(isnan(clear_lin)) || any(isinf(clear_lin)))
                    clear_lin = vec3(0.0);
                vec3 out_lin = clamp(clear_lin, vec3(0.0), vec3(512.0));
                imageStore(lt2_float_out[LT2_IMAGE_COMPOSE_OUT], pixel, vec4(out_lin, 1.0));
                wf_compose_store_pre_transp(pixel, out_lin, 0.0, true);
                return;
            }
            clear_lin = pt_shoulder(clear_lin, rr_target);
            vec3 out_rgb = pow(max(clear_lin, vec3(0.0)), vec3(1.0 / 2.2));
            if (!rr_target)
                out_rgb = wf_compose_dither(out_rgb, pixel);
            imageStore(lt2_float_out[LT2_IMAGE_COMPOSE_OUT], pixel, vec4(out_rgb, 1.0));
            wf_compose_store_pre_transp(pixel, out_rgb, 0.0, false);
            return;
        }
    }
    bool has_shafts = any(greaterThan(pt_shafts, vec3(1.0e-5)));
    if (pt_linear)
    {
        vec3 sky_beams = air_on ? wf_compose_sky_air(pixel, true) : vec3(0.0);
        bool has_beams = any(greaterThan(sky_beams, vec3(1.0e-5)));
        if (!sky_already_linear || has_beams || has_shafts)
        {
            vec4 dst = lt2_fetch(LT2_IMAGE_COMPOSE_OUT, pixel);
            vec3 sky_lin = max(dst.rgb, vec3(0.0));
            if (any(isnan(sky_lin)) || any(isinf(sky_lin)))
                sky_lin = vec3(0.0);
            if (!sky_already_linear)
                sky_lin = pow(sky_lin, vec3(2.2));
            if (has_shafts)
                sky_lin += max(pt_shafts, vec3(0.0));
            if (has_beams)
                sky_lin += max(sky_beams * smoothstep(0.0, 0.012, wf_luminance(sky_beams)), vec3(0.0));
            if (any(isnan(sky_lin)) || any(isinf(sky_lin)))
                sky_lin = vec3(0.0);
            vec3 out_lin = clamp(sky_lin, vec3(0.0), vec3(512.0));
            imageStore(lt2_float_out[LT2_IMAGE_COMPOSE_OUT], pixel, vec4(out_lin, dst.a));
            wf_compose_store_pre_transp(pixel, out_lin, 0.0, true);
            return;
        }
        wf_compose_store_pre_transp(pixel, vec3(0.0), 0.0, true);
        return;
    }
    if (air_on || has_shafts)
    {
        vec3 sky_beams = air_on ? wf_compose_sky_air(pixel, true) : vec3(0.0);
        bool has_beams = any(greaterThan(sky_beams, vec3(1.0e-5)));
        if (has_beams || has_shafts)
        {
            vec4 dst = lt2_fetch(LT2_IMAGE_COMPOSE_OUT, pixel);
            vec3 out_rgb = dst.rgb;
            if (has_shafts)
            {
                // Composite shadowed atmospheric sun shafts in true linear space over the drawn skybox
                // so crepuscular rays stay crisp & golden across cliff silhouettes without milky gamma lift.
                vec3 sky_lin = pow(max(out_rgb, vec3(0.0)), vec3(2.2)) + pt_shafts;
                sky_lin = pt_shoulder(sky_lin, rr_target);
                out_rgb = pow(max(sky_lin, vec3(0.0)), vec3(1.0 / 2.2));
            }
            if (has_beams)
            {
                vec3 beam = sky_beams * smoothstep(0.0, 0.012, wf_luminance(sky_beams));
                beam = pt_shoulder(beam, rr_target);
                out_rgb += pow(max(beam, vec3(0.0)), vec3(1.0 / 2.2));
            }
            if (!rr_target)
                out_rgb = wf_compose_dither(out_rgb, pixel);
            imageStore(lt2_float_out[LT2_IMAGE_COMPOSE_OUT], pixel, vec4(out_rgb, dst.a));
            wf_compose_store_pre_transp(pixel, out_rgb, 0.0, false);
            return;
        }
    }
    if ((own.seed.w & WF_FLAG_PRE_TRANSP) != 0u)
    {
        vec4 dst = lt2_fetch(LT2_IMAGE_COMPOSE_OUT, pixel);
        wf_compose_store_pre_transp(pixel, dst.rgb, 0.0, false);
    }
}

void wf_compose_opaque_at_em(ivec2 pixel, uvec4 words, vec3 point_in, bool have_point,
    vec3 diff_albedo, vec3 diffuse, vec3 specular, bool air_on, bool rr_target, bool has_emission)
{
    bool pt_linear = rr_target && ((pass.sky.y & 1u) != 0u);
    vec4 dl = vec4(0.0);
    bool read_em = has_emission;
    if ((own.seed.w & PT_FLAG_DECAL_LIGHT) != 0u)
    {
        dl = lt2_fetch(PT_IMG_DECAL_LIGHT, pixel);
        if (dl.a > 0.0)
            read_em = true;
    }
    vec3 em = read_em ? max(lt2_fetch(LT2_IMAGE_FULL_EMISSION, pixel).rgb, vec3(0.0)) : vec3(0.0);
    float em_peak = max(em.r, max(em.g, em.b));
    if (pt_linear)
    {
        // Preserve full physical HDR headroom for emissives (bloom & filmic rolloff),
        // softening extreme peaks above 8.0 asymptotically toward 32.0.
        if (em_peak > 8.0)
        {
            float em_mapped = 8.0 + 24.0 * (em_peak - 8.0) / ((em_peak - 8.0) + 24.0);
            em *= em_mapped / em_peak;
        }
    }
    else if (em_peak > 1.2)
    {
        float em_mapped = 1.2 + 1.35 * log(1.0 + (em_peak - 1.2) / 1.35);
        em *= em_mapped / em_peak;
    }
    vec3 pt_diff = max(diffuse, vec3(0.0));
    vec3 pt_refl = max(specular, vec3(0.0));
    vec3 diff_with_decal = dl.a > 0.0 ? max(diffuse + dl.rgb, vec3(0.0)) : pt_diff;
    vec3 radiance = diff_with_decal * diff_albedo + pt_refl + em;
    if (dl.a > 16.0)
    {
        float wet = clamp((dl.a - 16.0) * (1.0 / 240.0), 0.0, 1.0);
        radiance += pt_refl * (0.20 * wet + 0.16 * wet * wet);
    }
    vec3 air = air_on ? wf_compose_air_surface(pixel, words) : vec3(0.0);
    vec3 seen = max(radiance, vec3(0.0));
    if (textureSize(lt2_float[WF_COMPOSE_VOL_GRID], 0).x >= 3 * WF_COMPOSE_GRID_W)
    {
        int last = WF_COMPOSE_GRID_H * WF_COMPOSE_GRID_D;
        Fog fog = Fog(
            texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL, last), 0),
            texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 1, last), 0),
            texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 2, last), 0));
        if (fog_present(fog))
        {
            vec3 eye = pass.camera[0].xyz;
            vec3 p = point_in;
            if (!have_point)
            {
                vec2 low = vec2(own.full_corners.xy), size = max(vec2(own.full_corners.zw) - low, vec2(1.0));
                vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
                float t_fp = lt2_first_person(words.w) && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
                p = eye + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz,
                    screen, t_fp)) * uintBitsToFloat(words.z);
            }
            float z;
            camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - eye, 1.0, z);
            vec2 cov = fog_coverage(fog, eye, p, z);
            bool pt_vol_on = lt2_pt_volume_active();
            vec4 pt_vol = pt_vol_on ? lt2_fetch(LT2_IMAGE_PT_VOLUME, pixel) : vec4(0.0, 0.0, 0.0, -1.0);
            bool pt_vol_planar = pt_vol_on && fog.planar.y > 1.0e-5 && pt_vol.a >= 0.0;
            vec3 pt_shafts = (pt_vol_on && pt_vol.a < 0.0) ? max(pt_vol.rgb, vec3(0.0)) : vec3(0.0);
            if (pt_vol_planar)
            {
                // Pre-DLSS-RR stochastic path-traced volumetric floor fog (lt2_pt_volume.comp):
                // single fetch of (S_planar.rgb, T_planar) cleanly combined with atmospheric fog.
                float T_pln = clamp(pt_vol.a, 0.0, 1.0);
                vec3 S_pln = max(pt_vol.rgb, vec3(0.0));
                float f_a = cov.x;
                float dom = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 3, last), 0).w;
                float e_a = fog_eye_share(fog, eye, dom);
                float transmittance = (1.0 - f_a) * T_pln;
                vec3 S_atm = vec3(0.0);
                if (f_a > 1.0e-5)
                {
                    vec3 atm_col = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 5, last), 0).rgb;
                    S_atm = atm_col * (f_a * (1.0 - (1.0 - e_a) * (1.0 - T_pln))) * wf_compose_fog_ratio(pixel, z);
                }
                seen = transmittance * seen + max(S_atm + S_pln * (1.0 - e_a * f_a) + air, vec3(0.0));
            }
            else if (cov.x > 1.0e-5 || cov.y > 1.0e-5)
            {
                float transmittance = (1.0 - cov.x) * (1.0 - cov.y);
                float dom = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 3, last), 0).w;
                vec2 shares = fog_shares(cov, fog_eye_share(fog, eye, dom));
                vec3 atm_col = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 5, last), 0).rgb;
                vec3 pln_col = texelFetch(lt2_float[WF_COMPOSE_VOL_GRID], ivec2(WF_COMPOSE_FOG_TEXEL + 6, last), 0).rgb;
                vec3 scattered = (atm_col * shares.x + pln_col * shares.y) *
                    wf_compose_fog_ratio(pixel, z);
                seen = transmittance * seen + max(scattered + air + pt_shafts, vec3(0.0));
            }
            else
                seen = seen + max(air + pt_shafts, vec3(0.0));
        }
        else
            seen = seen + max(air, vec3(0.0));
    }
    else
        seen = seen + max(air, vec3(0.0));
    if (pt_linear)
    {
        if (any(isnan(seen)) || any(isinf(seen)))
            seen = vec3(0.0);
        vec3 out_lin = clamp(seen, vec3(0.0), vec3(512.0));
        imageStore(lt2_float_out[LT2_IMAGE_COMPOSE_OUT], pixel, vec4(out_lin, 1.0));
        wf_compose_store_pre_transp(pixel, out_lin, words.w != 0u ? em_peak : 0.0, true);
        return;
    }
    seen = pt_shoulder(seen, rr_target);
    vec3 out_rgb = pow(max(seen, vec3(0.0)), vec3(1.0 / 2.2));
    if (!rr_target)
        out_rgb = wf_compose_dither(out_rgb, pixel);
    imageStore(lt2_float_out[LT2_IMAGE_COMPOSE_OUT], pixel, vec4(out_rgb, 1.0));
    // Static BSP emissives (owner == 0) have exact analytical motion vectors; only dynamic
    // emissive objects need reactive bias_mask so static lights (e.g. c40 ramp emblem) don't
    // discard 65% of DLSS-RR temporal history and crawl with Halton jitter.
    wf_compose_store_pre_transp(pixel, out_rgb, words.w != 0u ? em_peak : 0.0, false);
}

void wf_compose_opaque_at(ivec2 pixel, uvec4 words, vec3 point_in, bool have_point,
    vec3 diff_albedo, vec3 diffuse, vec3 specular, bool air_on, bool rr_target)
{
    wf_compose_opaque_at_em(pixel, words, point_in, have_point, diff_albedo, diffuse, specular, air_on, rr_target, true);
}

void wf_compose_opaque(ivec2 pixel, uvec4 words, vec3 diff_albedo, vec3 diffuse, vec3 specular,
    bool air_on, bool rr_target)
{
    wf_compose_opaque_at_em(pixel, words, vec3(0.0), false, diff_albedo, diffuse, specular, air_on, rr_target, true);
}

void wf_compose_opaque_em(ivec2 pixel, uvec4 words, vec3 diff_albedo, vec3 diffuse, vec3 specular,
    bool air_on, bool rr_target, bool has_emission)
{
    wf_compose_opaque_at_em(pixel, words, vec3(0.0), false, diff_albedo, diffuse, specular, air_on, rr_target, has_emission);
}

#endif
