// Evaluate an xgpu_world_rt_glow draw with the submitted maps, UV transforms, fade and NV2A combiner stages.
// The raster colour is display-referred. Callers convert it to linear radiance before lighting or summing it.
#ifndef LT2_GLOW_DRAW_GLSL
#define LT2_GLOW_DRAW_GLSL

// Bit 12 of glow->map_flags (bits 0..11 hold per-map unfiltered/u-clamp/v-clamp for maps 0..3):
// set when the transparent shader uses _framebuffer_blend_function_alpha_multiply_add (rgb * alpha).
#define LT2_GLOW_FLAG_ALPHA_MULTIPLY_ADD (1u << 12)

vec3 glow_mapped(vec3 v, uint mapping)
{
    if (mapping == 0u)
        return max(v, 0.0);
    if (mapping == 1u)
        return 1.0 - clamp(v, 0.0, 1.0);
    if (mapping == 2u)
        return 2.0 * max(v, 0.0) - 1.0;
    if (mapping == 3u)
        return 1.0 - 2.0 * max(v, 0.0);
    if (mapping == 4u)
        return max(v, 0.0) - 0.5;
    if (mapping == 5u)
        return 0.5 - max(v, 0.0);
    return mapping == 6u ? v : -v;
}

vec3 glow_input(vec4 r[14], uint byte, bool alpha_portion)
{
    vec4 source = r[min(byte & 15u, 13u)];
    vec3 v = alpha_portion ? vec3((byte & 16u) != 0u ? source.a : source.b) :
        ((byte & 16u) != 0u ? vec3(source.a) : source.rgb);
    return glow_mapped(v, (byte >> 5) & 7u);
}

vec3 glow_output(vec3 v, uint flags)
{
    uint mapping = flags & 0x38u;
    if (mapping == 0x08u)
        v -= 0.5;
    else if (mapping == 0x10u)
        v *= 2.0;
    else if (mapping == 0x18u)
        v = 2.0 * (v - 0.5);
    else if (mapping == 0x20u)
        v *= 4.0;
    else if (mapping == 0x30u)
        v *= 0.5;
    return clamp(v, -1.0, 1.0);
}

bool glow_destination(uint reg)
{
    return reg == 4u || reg == 5u || (reg >= 8u && reg <= 13u);
}

vec3 glow_final_input(vec4 r[14], vec3 sum, vec3 product, uint byte, bool alpha_portion)
{
    uint reg = byte & 15u;
    vec4 source = reg == 14u ? vec4(sum, 0.0) : reg == 15u ? vec4(product, 0.0) : (reg == 1u || reg == 2u) ? vec4(0.0) :
        r[min(reg, 13u)];
    vec3 v = alpha_portion ? vec3((byte & 16u) != 0u ? source.a : source.b) :
        ((byte & 16u) != 0u ? vec3(source.a) : source.rgb);
    return (byte & 32u) != 0u ? 1.0 - clamp(v, 0.0, 1.0) : clamp(v, 0.0, 1.0);
}

vec4 glow_map(uint at, uint k, vec2 st, vec2 dx, vec2 dy)
{
    uint slot = table.words[at + 56u + k], flags = table.words[at + 6u];
    if (slot == 0u || k >= table.words[at + 5u])
        return vec4(0.0);
    uint row = at + 60u + k * 8u;
    vec4 u = uintBitsToFloat(uvec4(table.words[row], table.words[row + 1u], table.words[row + 2u], table.words[row + 3u]));
    vec4 v = uintBitsToFloat(uvec4(table.words[row + 4u], table.words[row + 5u], table.words[row + 6u],
        table.words[row + 7u]));
    vec2 c = vec2(dot(u, vec4(st, 0.0, 1.0)), dot(v, vec4(st, 0.0, 1.0)));
    vec2 cx = vec2(dot(u.xy, dx), dot(v.xy, dx)), cy = vec2(dot(u.xy, dy), dot(v.xy, dy));
    vec2 edge = 0.5 / vec2(textureSize(hit_textures[nonuniformEXT(min(slot, HIT_TEXTURES - 1u))], 0));
    if ((flags & (16u << k)) != 0u)
        c.x = clamp(c.x, edge.x, 1.0 - edge.x);
    if ((flags & (256u << k)) != 0u)
        c.y = clamp(c.y, edge.y, 1.0 - edge.y);
    return eval_texel(slot, c, cx, cy, (flags & (1u << k)) != 0u);
}

vec3 glow_run(uint at, vec2 st, vec2 dx, vec2 dy)
{
    vec4 r[14];
    for (int k = 0; k < 14; k++)
        r[k] = vec4(0.0);
    r[4] = vec4(1.0);
    r[5] = vec4(1.0);
    for (uint k = 0u; k < 4u; k++)
        r[8u + k] = glow_map(at, k, st, dx, dy);
    r[12].a = r[8].a;
    uint combiners = table.words[at + 2u], stages = min(combiners & 255u, 8u);
    for (uint stage = 0u; stage < stages; stage++)
    {
        r[1] = eval_color(table.words[at + 40u + ((combiners & 0x1000u) != 0u ? stage : 0u)]);
        r[2] = eval_color(table.words[at + 48u + ((combiners & 0x10000u) != 0u ? stage : 0u)]);
        vec3 ab[2], cd[2], sum[2];
        uint outputs[2];
        for (uint portion = 0u; portion < 2u; portion++)
        {
            bool alpha = portion == 1u;
            uint inputs = table.words[at + (alpha ? 24u : 8u) + stage];
            outputs[portion] = table.words[at + (alpha ? 32u : 16u) + stage];
            uint flags = outputs[portion] >> 12;
            vec3 a = glow_input(r, (inputs >> 24) & 255u, alpha), b = glow_input(r, (inputs >> 16) & 255u, alpha);
            vec3 c = glow_input(r, (inputs >> 8) & 255u, alpha), d = glow_input(r, inputs & 255u, alpha);
            ab[portion] = !alpha && (flags & 2u) != 0u ? vec3(dot(a, b)) : a * b;
            cd[portion] = !alpha && (flags & 1u) != 0u ? vec3(dot(c, d)) : c * d;
            if ((flags & 4u) != 0u)
            {
                bool high = (combiners & 0x100u) != 0u ? r[12].a >= 0.5 :
                    (int(r[12].a * 255.0 + 0.5) & 1) != 0;
                sum[portion] = high ? cd[portion] : ab[portion];
            }
            else
                sum[portion] = ab[portion] + cd[portion];
            ab[portion] = glow_output(ab[portion], flags);
            cd[portion] = glow_output(cd[portion], flags);
            sum[portion] = glow_output(sum[portion], flags);
        }
        for (uint portion = 0u; portion < 2u; portion++)
        {
            bool alpha = portion == 1u;
            uint o = outputs[portion], flags = o >> 12;
            uint to_ab = (o >> 4) & 15u, to_cd = o & 15u, to_sum = (o >> 8) & 15u;
            if (glow_destination(to_ab))
            {
                if (alpha)
                    r[to_ab].a = ab[1].x;
                else
                {
                    r[to_ab].rgb = ab[0];
                    if ((flags & 0x80u) != 0u)
                        r[to_ab].a = ab[0].b;
                }
            }
            if (glow_destination(to_cd))
            {
                if (alpha)
                    r[to_cd].a = cd[1].x;
                else
                {
                    r[to_cd].rgb = cd[0];
                    if ((flags & 0x40u) != 0u)
                        r[to_cd].a = cd[0].b;
                }
            }
            if (glow_destination(to_sum))
            {
                if (alpha)
                    r[to_sum].a = sum[1].x;
                else
                    r[to_sum].rgb = sum[0];
            }
        }
    }
    r[12].rgb = clamp(r[12].rgb * uintBitsToFloat(table.words[at + 7u]), -1.0, 1.0);
    uint abcd = table.words[at + 3u], efg = table.words[at + 4u];
    vec3 out_rgb;
    float out_a;
    if (abcd == 0u && efg == 0u)
    {
        out_rgb = clamp(r[12].rgb, 0.0, 1.0);
        out_a = clamp(r[12].a, 0.0, 1.0);
    }
    else
    {
        vec3 product = glow_final_input(r, vec3(0.0), vec3(0.0), (efg >> 24) & 255u, false) *
            glow_final_input(r, vec3(0.0), vec3(0.0), (efg >> 16) & 255u, false);
        vec3 v1 = clamp(r[5].rgb, 0.0, 1.0), r0 = clamp(r[12].rgb, 0.0, 1.0);
        vec3 sum = ((efg & 0x40u) != 0u ? 1.0 - v1 : v1) + ((efg & 0x20u) != 0u ? 1.0 - r0 : r0);
        if ((efg & 0x80u) != 0u)
            sum = clamp(sum, 0.0, 1.0);
        vec3 fa = glow_final_input(r, sum, product, (abcd >> 24) & 255u, false);
        vec3 fb = glow_final_input(r, sum, product, (abcd >> 16) & 255u, false);
        vec3 fc = glow_final_input(r, sum, product, (abcd >> 8) & 255u, false);
        vec3 fd = glow_final_input(r, sum, product, abcd & 255u, false);
        out_rgb = clamp(fa * fb + (1.0 - fa) * fc + fd, 0.0, 1.0);
        out_a = clamp(glow_final_input(r, sum, product, (efg >> 8) & 255u, true).x, 0.0, 1.0);
    }
    if ((table.words[at + 6u] & LT2_GLOW_FLAG_ALPHA_MULTIPLY_ADD) != 0u)
        out_rgb *= out_a;
    return out_rgb;
}

#endif
