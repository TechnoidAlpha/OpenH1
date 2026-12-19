#ifndef LT2_PT_LIGHT_CHANGE_GLSL
#define LT2_PT_LIGHT_CHANGE_GLSL

// Pack the diffuse and glossy contributions from changing lights into the RGBA32F diffuse alpha.
// Each positive half retains its exponent and six mantissa bits. The negative float distinguishes
// this value from an RR hit distance, and its clear bit 30 decodes as zero in the legacy highlight pass.
bool pt_change_valid(float packed_value)
{
    return (floatBitsToUint(packed_value) & 0xffc00000u) == 0xbf000000u;
}

vec2 pt_change_unpack(float packed_value)
{
    uint bits = floatBitsToUint(packed_value);
    if (!pt_change_valid(packed_value))
        return vec2(0.0);
    return unpackHalf2x16(((bits & 2047u) << 4) | (((bits >> 11) & 2047u) << 20));
}

float pt_change_pack(vec2 value)
{
    uint halfs = packHalf2x16(clamp(value, vec2(0.0), vec2(65000.0)));
    return uintBitsToFloat(0xbf000000u | ((halfs >> 4) & 2047u) | (((halfs >> 20) & 2047u) << 11));
}

// Relative radiance divergence metric for light-change-aware temporal caches (SHaRC).
// Combines luminance jump/drop ratio with per-channel chromatic shift so colored plasma/explosion
// transitions at similar luminance also react promptly.
float pt_change_luma(vec3 c)
{
    return dot(max(c, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
}

float pt_change_relative_divergence(vec3 rad_old, vec3 rad_new)
{
    float old_lum = pt_change_luma(rad_old);
    float new_lum = pt_change_luma(rad_new);
    float lum_div = abs(new_lum - old_lum) / max(max(old_lum, new_lum), 0.03);
    vec3 delta = abs(rad_new - rad_old);
    vec3 scale = max(max(rad_old, rad_new), vec3(0.03));
    float ch_div = max(delta.r / scale.r, max(delta.g / scale.g, delta.b / scale.b));
    return max(lum_div, 0.85 * ch_div);
}

#ifdef LT2_PT_SHARC_GLSL
// Wave 22C: Light-change & variance-aware adaptive SHaRC history-length controller.
// Shrinks effective history down to 2..4 frames when a dynamic emitter enters/exits a voxel
// or multi-sample irradiance diverges sharply (>35% jump or sudden flash drop), while keeping
// full multi-frame convergence (max_h) and outlier protection on static ambient cells.
void pt_change_sharc_adapt(vec3 rad_old, vec3 rad_new, uint n_new, uint hist_n, uint age,
    uint prev_state, uint max_h, bool has_dyn, bool had_dyn,
    out uint out_state, out uint out_hist_limit, out uint out_max_new_w, out bool out_relax_clamp)
{
    out_state = SHARC_UNCERTAIN;
    out_hist_limit = max_h;
    out_max_new_w = hist_n >= 8u ? 2u : 4u;
    out_relax_clamp = false;

    if (hist_n == 0u)
        return;

    float old_lum = pt_change_luma(rad_old);
    float new_lum = pt_change_luma(rad_new);
    float rel_div = pt_change_relative_divergence(rad_old, rad_new);
    vec3 delta = abs(rad_new - rad_old);
    vec3 scale = max(rad_new, rad_old);
    bool in_dyn = has_dyn || had_dyn;
    bool flash_ended = had_dyn && !has_dyn;

    if (in_dyn)
    {
        // Require a meaningful linear radiance delta so dim-corridor 2-sample MC noise never
        // spuriously flushes converged static walls down to 2-sample history, while genuine
        // dynamic flashes (flashlight, plasma bolt, grenade, opening door) still snap in 1-2 frames.
        bool dyn_meaningful = any(greaterThan(delta, vec3(0.035))) ||
            (n_new >= 4u && any(greaterThan(delta, vec3(0.020))));
        if (hist_n >= 2u && n_new >= 2u && dyn_meaningful &&
            (rel_div > 0.35 || (flash_ended && rel_div > 0.22)))
        {
            out_state = SHARC_CHANGED;
            out_hist_limit = (rel_div > 0.50 || flash_ended || prev_state == SHARC_CHANGED) ? 2u : 4u;
            out_max_new_w = 6u;
            out_relax_clamp = true;
        }
        else if (has_dyn)
        {
            // Keep voxels inside steady dynamic-light zones nimble (never lock SHARC_STABLE)
            // without collapsing steady hallway walls near static glowing fixtures down to noisy
            // low-sample history or disabling firefly clamping; real flashes snap via the branch above.
            out_state = SHARC_UNCERTAIN;
            out_hist_limit = min(max_h, 24u);
            out_max_new_w = 2u;
            out_relax_clamp = false;
        }
        else if (hist_n >= 8u && max_h >= 24u && age <= 1u && n_new >= 4u &&
                 all(lessThanEqual(delta, 0.015 + 0.25 * scale)))
        {
            // Dynamic light exited and cell already matches static baseline: resume normal convergence.
            out_state = (prev_state == SHARC_MATCH || prev_state == SHARC_STABLE) ? SHARC_STABLE : SHARC_MATCH;
        }
        return;
    }

    // Static voxel (no dynamic light currently in cell):
    // 1. Preserve rock-solid convergence when fresh samples agree with cached radiance.
    //    Once converged (SHARC_MATCH / SHARC_STABLE), 2 agreeing samples sustain stability so
    //    sparse dark-alcove walls do not drop back to SHARC_UNCERTAIN every frame.
    uint min_agree_n = (prev_state == SHARC_MATCH || prev_state == SHARC_STABLE) ? 2u : 4u;
    if (hist_n >= 8u && max_h >= 24u && age <= 1u && n_new >= min_agree_n &&
        all(lessThanEqual(delta, 0.015 + 0.25 * scale)))
    {
        out_state = (prev_state == SHARC_MATCH || prev_state == SHARC_STABLE) ? SHARC_STABLE : SHARC_MATCH;
        return;
    }

    // 2. Sudden drop (flash/explosion/flicker ended): multi-sample drops are never upward MC fireflies,
    //    so flush stale bright history promptly in 1-2 frames. On static cells, guard against low-sample
    //    partial-sky crevice dropouts where 3 samples can draw zero sky hits and flush converged history.
    if (hist_n >= 4u && n_new >= 3u && old_lum > 0.05 && new_lum < old_lum * 0.65 &&
        (old_lum - new_lum) > 0.05 && (n_new >= 6u || old_lum > 0.20))
    {
        out_state = SHARC_CHANGED;
        if (prev_state == SHARC_CHANGED || (n_new >= 6u && new_lum < old_lum * 0.50))
        {
            out_hist_limit = 2u;
            out_max_new_w = 8u;
        }
        else
        {
            out_hist_limit = 4u;
            out_max_new_w = 6u;
        }
        out_relax_clamp = true;
        return;
    }

    // 3. Sharp upward jump or chromatic shift (indirect bounce from distant explosion, opening door,
    //    flickering bridge light): require >= 6 samples and meaningful delta so dark-corridor MC
    //    variance cannot spuriously flush converged static cells down to 2-sample history.
    if (hist_n >= 4u && n_new >= 6u && rel_div > 0.45 && any(greaterThan(delta, vec3(0.06))))
    {
        out_state = SHARC_CHANGED;
        if (prev_state == SHARC_CHANGED)
        {
            out_hist_limit = (rel_div > 0.50) ? 2u : 4u;
            out_max_new_w = 8u;
            out_relax_clamp = true;
        }
        else if (n_new >= 8u && rel_div > 0.55)
        {
            out_hist_limit = 4u;
            out_max_new_w = 6u;
            out_relax_clamp = true;
        }
        else
        {
            out_hist_limit = min(max_h, 12u);
            out_max_new_w = 4u;
        }
    }
}
#endif

#endif
