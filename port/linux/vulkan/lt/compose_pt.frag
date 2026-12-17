// COMPOSE_PT.FRAG
//
// Wave 75: Dedicated ultra-lean scale-1 Pure-PT compose & deferred-decal re-compose shader.
// Eliminates the 1,257-line legacy compose.frag + lt2_light_read.glsl (4x4/8x8 upsample loops,
// 516 hit_textures[], model_still/highlight branches) that spilled registers on Adreno Turnip
// (~60 ns/px -> 12-77 ms 1%-low spikes on decals & 35 ms on ui.map) and checks decals.a FIRST
// so 99.5% of screen pixels discard after a single texel fetch.
#version 460
#extension GL_GOOGLE_include_directive : require

#include "camera.glsl"
#include "fog.glsl"
#include "pt_display.glsl"

layout(set = 0, binding = 1, std140) uniform Pass
{
    vec4 camera[4];
    ivec4 corners;
    layout(offset = 1024) ivec4 other_corners;
    ivec4 sizes;
    vec4 fog_screen_transforms[8];
    vec4 fog_screen_colours[4];
    vec4 fog_screen_count;
} pass;

layout(set = 1, binding = 1) uniform sampler2D diffuse_albedo;
layout(set = 1, binding = 3) uniform sampler2D emission;
layout(set = 1, binding = 4) uniform usampler2D inputs;
layout(set = 1, binding = 5) uniform sampler2D specular_pass_albedo;
layout(set = 1, binding = 6) uniform sampler2D decals;

layout(set = 3, binding = 10) uniform sampler2D lt2_read_light;
layout(set = 3, binding = 12) uniform sampler2D lt_grid;
layout(set = 3, binding = 22) uniform sampler2D lt2_read_pt_volume;
layout(set = 3, binding = 23) uniform sampler2D lt2_read_air;
layout(set = 3, binding = 24) uniform sampler2D lt2_read_meta;

layout(location = 0) out vec4 result;
layout(location = 1) out vec4 out_rr_diffuse;
layout(location = 2) out vec4 out_rr_specular;

#define LT2_READ_AIR 4u
#define LT2_READ_PT 8u
#define LT2_READ_PT_RR 16u
#define LT2_READ_PT_DEFAULT_LIGHT 32u
#define LT2_READ_PT_INTERLEAVED 64u
#define LT2_READ_SKY_ALPHA 24000.0
#define MODEL_STILL_BELOW -1.5
#define GRID_WIDTH 160
#define GRID_HEIGHT 90
#define GRID_DEPTH 64
#define GRID_FOG_TEXEL 2
#define RECEIVER_FIRST_PERSON 65535u

vec4 pt_fog_cells(float z, int quarter)
{
    int last = GRID_HEIGHT * GRID_DEPTH;
    vec4 view = texelFetch(lt_grid, ivec2(0, last), 0), clip = texelFetch(lt_grid, ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    float slice = clamp(log(max(z, near) / near) / log(far / near) * float(GRID_DEPTH) - 0.5, 0.0,
        float(GRID_DEPTH - 1));
    int s0 = int(floor(slice)), s1 = min(s0 + 1, GRID_DEPTH - 1);
    float fz = slice - float(s0);
    vec2 cell = clamp((gl_FragCoord.xy - view.xy) / max(view.zw - view.xy, vec2(1.0)), vec2(0.0), vec2(1.0)) *
        vec2(GRID_WIDTH, GRID_HEIGHT);
    vec2 gsz = vec2(textureSize(lt_grid, 0));
    vec2 inv_gsz = 1.0 / gsz;
    float u = (float(quarter * GRID_WIDTH) + clamp(cell.x, 0.5, float(GRID_WIDTH) - 0.5)) * inv_gsz.x;
    float cy = clamp(cell.y, 0.5, float(GRID_HEIGHT) - 0.5);
    vec4 c0 = textureLod(lt_grid, vec2(u, (float(s0 * GRID_HEIGHT) + cy) * inv_gsz.y), 0.0);
    vec4 c1 = textureLod(lt_grid, vec2(u, (float(s1 * GRID_HEIGHT) + cy) * inv_gsz.y), 0.0);
    return mix(c0, c1, fz);
}

vec3 pt_fog_light_ratio(float z)
{
    vec3 r = max(pt_fog_cells(z, 2).rgb, vec3(0.0));
    float peak = max(r.r, max(r.g, r.b));
    if (peak > 1.15)
    {
        float mapped = 1.15 + 0.45 * (peak - 1.15) / (peak - 1.15 + 0.45);
        r *= mapped / peak;
    }
    return r;
}

vec3 pt_fogged_linear(ivec2 pixel, uvec4 words, vec3 linear, vec3 air)
{
    vec3 seen = max(linear, vec3(0.0));
    if (textureSize(lt_grid, 0).x < 3 * GRID_WIDTH)
        return max(seen + air, vec3(0.0));
    int last = GRID_HEIGHT * GRID_DEPTH;
    Fog fog = Fog(texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL, last), 0),
        texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 1, last), 0),
        texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 2, last), 0));
    if (!fog_present(fog))
        return max(seen + air, vec3(0.0));
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = (words.w & 0xFFFFu) == RECEIVER_FIRST_PERSON && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    vec3 eye = pass.camera[0].xyz;
    vec3 p = eye + normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, t)) *
        uintBitsToFloat(words.z);
    float z;
    camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - eye, 1.0, z);
    vec4 open_dom = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 3, last), 0);
    vec3 atm_col = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 5, last), 0).rgb;
    vec3 pln_col = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 6, last), 0).rgb;
    ivec2 vol_sz = textureSize(lt2_read_pt_volume, 0);
    bool pt_vol_on = vol_sz.x > 1;
    vec4 pt_vol = pt_vol_on ? texelFetch(lt2_read_pt_volume, clamp(pixel, ivec2(0), vol_sz - 1), 0) : vec4(0.0, 0.0, 0.0, -1.0);
    bool pt_vol_planar = pt_vol_on && fog.planar.y > 1.0e-5 && pt_vol.a >= 0.0;
    vec3 pt_shafts = (pt_vol_on && pt_vol.a < 0.0) ? max(pt_vol.rgb, vec3(0.0)) : vec3(0.0);
    if (pt_vol_planar)
    {
        float T_pln = clamp(pt_vol.a, 0.0, 1.0);
        vec3 S_pln = max(pt_vol.rgb, vec3(0.0));
        float f_a = fog_coverage(fog, eye, p, z).x;
        float e_a = fog_eye_share(fog, eye, open_dom.w);
        float transmittance = (1.0 - f_a) * T_pln;
        vec3 S_atm = f_a > 1.0e-5
            ? (atm_col * (f_a * (1.0 - (1.0 - e_a) * (1.0 - T_pln))) * pt_fog_light_ratio(z))
            : vec3(0.0);
        vec3 scattered = max(S_atm + S_pln * (1.0 - e_a * f_a) + air, vec3(0.0));
        return transmittance * seen + scattered;
    }
    float transmittance = fog_transmittance(fog, eye, p, z);
    vec2 shares = fog_shares(fog_coverage(fog, eye, p, z), fog_eye_share(fog, eye, open_dom.w));
    vec3 scattered = max((atm_col * shares.x + pln_col * shares.y) * pt_fog_light_ratio(z) + air + pt_shafts, vec3(0.0));
    return transmittance * seen + scattered;
}

vec3 pt_read_air(ivec2 pixel, int width, ivec4 corners, ivec4 full_corners, uvec4 words, bool sky_only, bool beams_only)
{
    ivec2 air_size = textureSize(lt2_read_air, 0);
    if (air_size.x >= width)
    {
        vec4 s = texelFetch(lt2_read_air, pixel, 0);
        if (beams_only)
            return s.a > LT2_READ_SKY_ALPHA ? max(s.rgb, vec3(0.0)) : vec3(0.0);
        if (sky_only)
            return abs(s.a) > LT2_READ_SKY_ALPHA ? s.rgb : vec3(0.0);
        return abs(s.a) > LT2_READ_SKY_ALPHA ? vec3(0.0) : s.rgb;
    }
    int vs = max(1, (width + air_size.x - 1) / air_size.x);
    ivec4 air_corners = ivec4(corners.xy / vs, (corners.zw + vs - 1) / vs);
    vec2 low = vec2(full_corners.xy), fsz = max(vec2(full_corners.zw - full_corners.xy), vec2(1.0));
    vec2 uv = (vec2(pixel) + 0.5 - low) / fsz;
    vec2 at = vec2(air_corners.xy) + uv * vec2(air_corners.zw - air_corners.xy) - 0.5;
    ivec2 base = ivec2(floor(at));
    vec2 f = clamp(at - vec2(base), vec2(0.0), vec2(1.0));
    float dist = (!sky_only && !beams_only) ? uintBitsToFloat(words.z) : 0.0;
    float inv_tol = 1.0 / max(0.06 * dist, 0.25);
    vec3 air_sum = vec3(0.0);
    float w_sum = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 tc = clamp(base + o, air_corners.xy, air_corners.zw - 1);
        vec4 s = texelFetch(lt2_read_air, tc, 0);
        float bw = (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
        if (sky_only || beams_only)
        {
            if (abs(s.a) > LT2_READ_SKY_ALPHA)
            {
                vec3 v = beams_only ? (s.a > LT2_READ_SKY_ALPHA ? max(s.rgb, vec3(0.0)) : vec3(0.0)) : s.rgb;
                air_sum += v * bw;
                w_sum += bw;
            }
        }
        else if (abs(s.a) <= LT2_READ_SKY_ALPHA)
        {
            float dd = (s.a - dist) * inv_tol;
            float w = bw * exp(-dd * dd);
            air_sum += s.rgb * w;
            w_sum += w;
        }
    }
    return w_sum > 1.0e-5 ? air_sum / w_sum : vec3(0.0);
}

vec3 pt_dither(vec3 rgb, vec2 p)
{
    float n = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
    float tri = n * 2.0 - 1.0;
    tri = sign(tri) * (1.0 - sqrt(max(1.0 - abs(tri), 0.0)));
    return max(rgb + (tri * (1.0 / 255.0)) * min(rgb * 255.0, vec3(1.0)), vec3(0.0));
}

void main()
{
    out_rr_diffuse = vec4(vec3(0.5), 0.0);
    out_rr_specular = vec4(0.0, 0.0, 0.0, 1.0);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 decal = vec4(0.0);
    if (pass.sizes.x == 1)
    {
        decal = texelFetch(decals, pixel, 0);
        if (decal.a <= 0.0)
            discard;
    }

    vec4 albedo = texelFetch(diffuse_albedo, pixel, 0);
    uvec4 words = texelFetch(inputs, pixel, 0);

    bool from_meta = textureSize(lt2_read_meta, 0).x >= 9;
    int mrow = from_meta ? 0 : (textureSize(lt2_read_light, 0).y - 1);
    vec4 msizes = from_meta ? texelFetch(lt2_read_meta, ivec2(2, 0), 0) :
        texelFetch(lt2_read_light, ivec2(2, mrow), 0);
    int width = int(msizes.x);
    uint flags = uint(msizes.z);
    vec4 mprev = from_meta ? texelFetch(lt2_read_meta, ivec2(8, 0), 0) :
        texelFetch(lt2_read_light, ivec2(8, mrow), 0);
    float exposure = mprev.y > 0.0 ? min(mprev.y, 1.0) : 1.0;
    bool rr_target = (flags & LT2_READ_PT_RR) != 0u;
    uint mode_flags = uint(max(pass.fog_screen_count.w, 0.0) + 0.5);
    bool linear_hdr = (mode_flags & 1u) != 0u;
    bool no_spec_half = (mode_flags & 2u) != 0u;

    if (albedo.a < 0.5 || words.z == 0u)
    {
        if (pass.sizes.x == 1)
            discard;
        ivec4 corners = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(0, 0), 0) :
            texelFetch(lt2_read_light, ivec2(0, mrow), 0));
        ivec4 full_corners = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(3, 0), 0) :
            texelFetch(lt2_read_light, ivec2(3, mrow), 0));
        bool clear_applied = false;
        vec4 over = vec4(0.0);
        if (pass.fog_screen_count.z > 0.5 && textureSize(lt_grid, 0).x >= 3 * GRID_WIDTH)
        {
            int last = GRID_HEIGHT * GRID_DEPTH;
            Fog fog = Fog(texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL, last), 0),
                texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 1, last), 0),
                texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 2, last), 0));
            if (fog_present(fog))
            {
                clear_applied = true;
                float far = texelFetch(lt_grid, ivec2(1, last), 0).y;
                vec3 atm_col = texelFetch(lt_grid, ivec2(GRID_FOG_TEXEL + 5, last), 0).rgb;
                vec3 sky_air = (flags & LT2_READ_AIR) != 0u ?
                    pt_read_air(pixel, width, corners, full_corners, words, true, false) : vec3(0.0);
                ivec2 vol_sz = textureSize(lt2_read_pt_volume, 0);
                if (vol_sz.x > 1)
                {
                    vec4 pt_vol = texelFetch(lt2_read_pt_volume, clamp(pixel, ivec2(0), vol_sz - 1), 0);
                    if (pt_vol.a < 0.0)
                        sky_air += max(pt_vol.rgb, vec3(0.0));
                }
                vec3 clear_lin = max(atm_col * pt_fog_light_ratio(far) + sky_air, vec3(0.0)) * exposure;
                if (linear_hdr)
                {
                    if (any(isnan(clear_lin)) || any(isinf(clear_lin)))
                        clear_lin = vec3(0.0);
                    over = vec4(clamp(clear_lin, vec3(0.0), vec3(512.0)), 1.0);
                }
                else
                {
                    clear_lin = pt_shoulder(clear_lin, rr_target);
                    over = vec4(pow(max(clear_lin, vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
                }
            }
        }
        if (!clear_applied && (flags & LT2_READ_AIR) != 0u)
        {
            vec3 sky_beams = pt_read_air(pixel, width, corners, full_corners, words, false, true);
            if (any(greaterThan(sky_beams, vec3(1.0e-5))))
            {
                vec3 beam = sky_beams * exposure;
                float lum = dot(beam, vec3(0.2126, 0.7152, 0.0722));
                beam *= smoothstep(0.0, 0.012, lum);
                if (linear_hdr)
                {
                    if (any(isnan(beam)) || any(isinf(beam)))
                        beam = vec3(0.0);
                    result = vec4(clamp(beam, vec3(0.0), vec3(512.0)), 1.0);
                    return;
                }
                beam = pt_shoulder(beam, rr_target);
                vec3 out_rgb = pow(max(beam, vec3(0.0)), vec3(1.0 / 2.2));
                if (!rr_target)
                    out_rgb = pt_dither(out_rgb, gl_FragCoord.xy);
                result = vec4(out_rgb, 1.0);
                return;
            }
        }
        if (!(over.a > 0.0))
            discard;
        if (!rr_target && !linear_hdr)
            over.rgb = pt_dither(over.rgb, gl_FragCoord.xy);
        result = over;
        return;
    }

    if ((flags & LT2_READ_PT_DEFAULT_LIGHT) != 0u)
    {
        out_rr_diffuse = vec4(clamp(albedo.rgb, vec3(0.0), vec3(1.0)), 1.0);
        out_rr_specular = vec4(0.0, 0.0, 0.0, 1.0);
        vec4 sp = texelFetch(specular_pass_albedo, pixel, 0);
        vec3 em = (pass.sizes.x == 1 || albedo.a >= 0.9) ? texelFetch(emission, pixel, 0).rgb : vec3(0.0);
        vec3 base_lit = (sp.a < MODEL_STILL_BELOW ? pow(max(sp.rgb, vec3(0.0)), vec3(2.2)) : vec3(1.0)) * albedo.rgb;
        vec3 seen = pt_fogged_linear(pixel, words, base_lit + max(em, vec3(0.0)), vec3(0.0));
        if (linear_hdr)
        {
            if (any(isnan(seen)) || any(isinf(seen)))
                seen = vec3(0.0);
            result = vec4(clamp(seen, vec3(0.0), vec3(512.0)), 1.0);
            return;
        }
        vec3 out_rgb = pow(max(seen, vec3(0.0)), vec3(1.0 / 2.2));
        if (!rr_target)
            out_rgb = pt_dither(out_rgb, gl_FragCoord.xy);
        result = vec4(out_rgb, 1.0);
        return;
    }

    if (pass.sizes.x == 0 && pass.sizes.w != 0)
        decal = texelFetch(decals, pixel, 0);
    out_rr_diffuse = vec4(clamp(albedo.rgb, vec3(0.0), vec3(1.0)), 1.0);
    out_rr_specular = vec4(0.0, 0.0, 0.0, 1.0);
    bool interleaved = (flags & LT2_READ_PT_INTERLEAVED) != 0u;
    vec3 diffuse_light = texelFetch(lt2_read_light, interleaved ? ivec2(pixel.x << 1, pixel.y) : pixel, 0).rgb;
    if (any(isnan(diffuse_light)) || any(isinf(diffuse_light)))
        diffuse_light = vec3(0.0);
    vec3 reflected_light = no_spec_half ? vec3(0.0) : texelFetch(lt2_read_light,
        interleaved ? ivec2((pixel.x << 1) | 1, pixel.y) : (pixel + ivec2(width, 0)), 0).rgb;
    if (any(isnan(reflected_light)) || any(isinf(reflected_light)))
        reflected_light = vec3(0.0);
    vec3 air = vec3(0.0);
    if ((flags & LT2_READ_AIR) != 0u && (words.w & 0xFFFFu) != RECEIVER_FIRST_PERSON)
    {
        ivec4 corners = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(0, 0), 0) :
            texelFetch(lt2_read_light, ivec2(0, mrow), 0));
        ivec4 full_corners = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(3, 0), 0) :
            texelFetch(lt2_read_light, ivec2(3, mrow), 0));
        air = pt_read_air(pixel, width, corners, full_corners, words, false, false);
    }

    vec3 lit = max(diffuse_light + decal.rgb, vec3(0.0)) * albedo.rgb;
    vec3 em = (pass.sizes.x == 1 || decal.a > 0.0 || albedo.a >= 0.9) ?
        max(texelFetch(emission, pixel, 0).rgb, vec3(0.0)) : vec3(0.0);
    float em_peak = max(em.r, max(em.g, em.b));
    if (linear_hdr)
    {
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
    vec3 radiance = lit + max(reflected_light, vec3(0.0)) + em;
    if ((pass.sizes.x == 1 || pass.sizes.w != 0) && decal.a > 16.0)
    {
        float wet = clamp((decal.a - 16.0) * (1.0 / 240.0), 0.0, 1.0);
        vec3 pt_refl = max(reflected_light, vec3(0.0));
        radiance += pt_refl * (0.20 * wet + 0.16 * wet * wet);
    }
    vec3 seen_lin = pt_fogged_linear(pixel, words, radiance, air) * exposure;
    if (linear_hdr)
    {
        if (any(isnan(seen_lin)) || any(isinf(seen_lin)))
            seen_lin = vec3(0.0);
        result = vec4(clamp(seen_lin, vec3(0.0), vec3(512.0)), 1.0);
        return;
    }
    vec3 seen = pt_shoulder(seen_lin, rr_target);
    vec3 out_rgb = pow(max(seen, vec3(0.0)), vec3(1.0 / 2.2));
    if (!rr_target)
        out_rgb = pt_dither(out_rgb, gl_FragCoord.xy);
    result = vec4(out_rgb, 1.0);
}
