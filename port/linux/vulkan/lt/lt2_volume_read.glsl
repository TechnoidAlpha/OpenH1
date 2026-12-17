// LT2_VOLUME_READ.GLSL
//
// lt2, lane V: the lit air's grid read at a pixel (lt/lt2_volume.glsl's layout), for any lt2 kernel, after
// lt2_common.glsl: lt2_volume_at(pixel) gives the fog's in-scattered light in front of the pixel's surface (rgb: the
// grid's fog layer, trilinear at the pixel's place and view distance, as lt/compose.frag's fogged reads it) and the
// transmittance to its point (a: Halo's, exact, lt/fog.glsl's). (0, 1) where the pixel has no surface or the frame
// has no fog (the grid's slot empty).

#ifndef LT2_VOLUME_READ_GLSL
#define LT2_VOLUME_READ_GLSL

#include "fog.glsl"
#include "lt2_fog_sim.glsl"

#define LT2_VOLUME_W 160
#define LT2_VOLUME_H 90
#define LT2_VOLUME_D 64
#define LT2_VOLUME_ROWS (LT2_VOLUME_H * LT2_VOLUME_D + 1)
// the last row's first fog texel (lt/compose.frag's GRID_FOG_TEXEL)
#define LT2_VOLUME_FOG_TEXEL 2
// lane V's grid (its own slot)
#define LT2_VOLUME_GRID (LT2_IMAGE_OWN_VOLUME + 0)

// slice s's view distance (s + 0.5: a cell's middle; lt/indirect.glsl's grid_distance)
float lt2_volume_z(float s, float near, float far)
{
    return near * pow(far / near, s / float(LT2_VOLUME_D));
}

vec4 lt2_volume_at(ivec2 pixel)
{
    if (textureSize(lt2_float[LT2_VOLUME_GRID], 0).x != 4 * LT2_VOLUME_W)
        return vec4(0.0, 0.0, 0.0, 1.0);
    uvec4 words = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel);
    if ((words.y & LT2_INPUT_PRESENT) == 0u || any(lessThan(pixel, pass.corners.xy)) ||
        any(greaterThanEqual(pixel, pass.corners.zw)))
        return vec4(0.0, 0.0, 0.0, 1.0);
    int last = LT2_VOLUME_ROWS - 1;
    Fog fog = Fog(texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL, last), 0),
        texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 1, last), 0),
        texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 2, last), 0));
    if (!fog_present(fog))
        return vec4(0.0, 0.0, 0.0, 1.0);
    vec2 clip = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(1, last), 0).xy;
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near), z;
    vec3 eye = pass.camera[0].xyz, p = eye + lt2_pixel_ray(pixel, words.w) * uintBitsToFloat(words.z);
    camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - eye, 1.0, z);
    vec2 size = vec2(pass.corners.zw - pass.corners.xy);
    vec3 cell = vec3((vec2(pixel) + 0.5 - vec2(pass.corners.xy)) / max(size, vec2(1.0)) *
        vec2(LT2_VOLUME_W, LT2_VOLUME_H), log2(max(z, near) / near) / log2(far / near) * float(LT2_VOLUME_D)) - 0.5;
    cell = clamp(cell, vec3(0.0), vec3(LT2_VOLUME_W - 1, LT2_VOLUME_H - 1, LT2_VOLUME_D - 1));
    ivec3 base = ivec3(floor(cell));
    vec3 f = cell - vec3(base);
    vec3 scattered = vec3(0.0);
    for (int k = 0; k < 8; k++)
    {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        ivec3 c = min(base + o, ivec3(LT2_VOLUME_W - 1, LT2_VOLUME_H - 1, LT2_VOLUME_D - 1));
        vec3 w = mix(vec3(1.0) - f, f, vec3(o));
        scattered += w.x * w.y * w.z * texelFetch(lt2_float[LT2_VOLUME_GRID],
            ivec2(2 * LT2_VOLUME_W + c.x, c.z * LT2_VOLUME_H + c.y), 0).rgb;
    }
    if (fog.planar.y > 1.0e-5 && lt2_fog_sim_active())
    {
        vec4 open_dom = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 3, last), 0);
        vec3 atm_col = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 5, last), 0).rgb;
        vec3 pln_col = texelFetch(lt2_float[LT2_VOLUME_GRID], ivec2(LT2_VOLUME_FOG_TEXEL + 6, last), 0).rgb;
        float T_pln;
        vec3 S_pln;
        lt2_fog_sim_integrate(LT2_VOLUME_GRID, pixel, eye, p, z, fog.plane, fog.atmospheric, fog.planar.xy,
            pln_col, open_dom.rgb, max(scattered, vec3(0.0)), T_pln, S_pln);
        float f_a = fog_coverage(fog, eye, p, z).x;
        float e_a = fog_eye_share(fog, eye, open_dom.w);
        float T_tot = (1.0 - f_a) * T_pln;
        vec3 S_tot = atm_col * (f_a * (1.0 - (1.0 - e_a) * (1.0 - T_pln))) * max(scattered, vec3(0.0)) +
            S_pln * (1.0 - e_a * f_a);
        return vec4(max(S_tot, vec3(0.0)), T_tot);
    }
    return vec4(max(scattered, vec3(0.0)), fog_transmittance(fog, eye, p, z));
}

#endif
