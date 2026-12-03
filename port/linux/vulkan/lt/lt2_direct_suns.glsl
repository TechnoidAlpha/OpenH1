// LT2_DIRECT_SUNS.GLSL
//
// lt2, lane F (lt/lt2_direct.glsl, xgpu_vulkan_lt2.h): the direct image's base at every tile a sun or a changing light
// reaches (lt2_tiles.comp's suns' lists, launched by their indirect dispatches: a work group a tile): each pixel's
// suns' rays (none with the suns at the output's resolution), the wide suns' highlight by their visibility and the
// still lamps' highlight. The lights' kernels (lt/lt2_direct_lights.glsl) add the changing lights to it after, at the
// tiles they reach.
// The kernel's body, in two kernels: lt2_direct_sun.comp at the tiles with no pixel of the first-person weapon
// (LT2_DIRECT_NO_WEAPON: none of its code, AMD's registers 160 to 128), lt2_direct_sun_weapon.comp at the others. The
// includer defines LT2_DIRECT_SUN_LIST, its list's first word.

layout(local_size_x = LT2_TILE, local_size_y = LT2_TILE) in;

void main()
{
    uint tile = lt2_buffers[LT2_BUFFER_OWN_DIRECT].words[LT2_DIRECT_SUN_LIST + gl_WorkGroupID.x];
    ivec2 pixel;
    if (!lt2_tile_pixel(tile, pixel))
        return;
    Lt2Receiver r;
    vec4 direct = vec4(0.0, 0.0, 0.0, 1.0);
    vec3 shine = vec3(0.0), still_shine = vec3(0.0);
    if (lt2_receiver(pixel, r))
    {
        // (the lobe's alpha found only where a highlight can be: a wide sun this frame, or the still lamps here)
        vec3 lamps, d, normal, v;
        bool lit = lt2_still_lamps_at(pixel, lamps, d);
        float alpha = lit || lt2_shine_wide_suns_any() ? lt2_shine_alpha(pixel, r, normal, v) : 0.0;
        if (!lt2_suns_full())
            direct = lt2_suns_shine(r, pixel, alpha, normal, v, shine);
        if (lit)
            still_shine = lt2_still_shine(lamps, d, r.n, normal, v, alpha);
        shine = any(isnan(shine)) || any(isinf(shine)) ? vec3(0.0) : max(shine, vec3(0.0));
        still_shine = any(isnan(still_shine)) || any(isinf(still_shine)) ? vec3(0.0) : max(still_shine, vec3(0.0));
    }
    if (lt2_direct_debug_shine())
        direct.rgb = shine + still_shine;
    imageStore(lt2_float_out[LT2_IMAGE_DIRECT], pixel, vec4(max(direct.rgb, vec3(0.0)), direct.a));
    // (no changing light here: the wide suns' highlight, and the still lamps' in their own slot)
    imageStore(lt2_float_out[LT2_IMAGE_SHINE], pixel, vec4(shine, 1.0));
    imageStore(lt2_float_out[LT2_IMAGE_DIRECT_STILL_SHINE], pixel, vec4(still_shine, 1.0));
}
