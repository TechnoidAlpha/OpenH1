// LT2_REFLECT_MIRROR.GLSL
//
// lt2, lane H: what an upsample of lt2's light at the output's resolution (lane B's lt2_light_at, the compose's)
// takes of lane H's reflections, apart from the rest of lt2_reflect.glsl, so that a reader needs no more than these:
//   lt2_reflect_mirror_at(output_pixel)   the full mirrors' image's texel (xgpu_vulkan_lt2_reflect.c's mirrors: the
//                                         output's pixels whose lobe is narrower than a lighting texel, traced at the
//                                         output's resolution): rgb the reflected radiance, a 1 where traced; 0 where
//                                         not, and everywhere at scale 1 (the slot empty: its stand-in); or as
//                                         vec3 lt2_reflect_mirror_at(output_pixel, out bool has_mirror)
//   lt2_reflect_low(texel)                the reflect image's (LT2_IMAGE_REFLECT, the lighting's resolution) reflected
//                                         radiance at a lighting texel: rgb where traced (a > 0), else 0 (its a past
//                                         1 is the narrow suns' highlight, lt2_final's, not the reflection's)
// The rule an upsample keeps (today's lt2_scale_up.comp): at an output pixel where the mirror's a > 0, the reflections'
// half is max(upsampled half - upsampled reflection, 0) + mirror.rgb, the upsampled reflection the same taps and
// weights as the half's, run on lt2_reflect_low in the light's place; the highlight and the left half as upsampled.
// The taps are the upsample's own (lane B's): this file gives the texels.
// A reader with lt2's layout (lt2_common.glsl included first) reads lt2's slots; another (a draw such as the compose)
// defines, before including this, LT2_REFLECT_MIRROR_IMAGE and LT2_REFLECT_LOW_IMAGE as its own sampler2D names for
// those two images (texelFetch'd, level 0).

#ifndef LT2_REFLECT_MIRROR_GLSL
#define LT2_REFLECT_MIRROR_GLSL

#ifdef LT2_COMMON_GLSL
#ifndef LT2_REFLECT_FULL_MIRRORS
#define LT2_REFLECT_FULL_MIRRORS (LT2_IMAGE_OWN_REFLECT + 3)
#endif
#define LT2_REFLECT_MIRROR_TEXEL(pixel) lt2_fetch(LT2_REFLECT_FULL_MIRRORS, pixel)
#define LT2_REFLECT_LOW_TEXEL(texel) lt2_fetch(LT2_IMAGE_REFLECT, texel)
#else
#define LT2_REFLECT_MIRROR_TEXEL(pixel) texelFetch(LT2_REFLECT_MIRROR_IMAGE, pixel, 0)
#define LT2_REFLECT_LOW_TEXEL(texel) texelFetch(LT2_REFLECT_LOW_IMAGE, texel, 0)
#endif

vec4 lt2_reflect_mirror_at(ivec2 output_pixel)
{
    vec4 mirror = LT2_REFLECT_MIRROR_TEXEL(output_pixel);
    return mirror.a > 0.0 ? vec4(max(mirror.rgb, vec3(0.0)), 1.0) : vec4(0.0);
}

// (the same, the shape lane B's lt2_light_at takes: the mirror's rgb, has_mirror where it was traced)
vec3 lt2_reflect_mirror_at(ivec2 output_pixel, out bool has_mirror)
{
    vec4 mirror = lt2_reflect_mirror_at(output_pixel);
    has_mirror = mirror.a > 0.0;
    return mirror.rgb;
}

vec3 lt2_reflect_low(ivec2 texel)
{
    vec4 r = LT2_REFLECT_LOW_TEXEL(texel);
    return r.a > 0.0 ? r.rgb : vec3(0.0);
}

#endif
