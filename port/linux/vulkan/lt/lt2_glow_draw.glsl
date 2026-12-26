// Evaluate an xgpu_world_rt_glow draw with the submitted maps, UV transforms, fade and NV2A combiner stages.
// The raster colour is display-referred. Callers convert it to linear radiance before lighting or summing it.
#ifndef LT2_GLOW_DRAW_GLSL
#define LT2_GLOW_DRAW_GLSL

// Bit 12 of glow->map_flags (bits 0..11 hold per-map unfiltered/u-clamp/v-clamp for maps 0..3):
// set when the transparent shader uses _framebuffer_blend_function_alpha_multiply_add (rgb * alpha).
#define LT2_GLOW_FLAG_ALPHA_MULTIPLY_ADD (1u << 12)

// Register-resident FP16 NV2A combiner register file (zero arrays, zero pass-by-value copies):
// eliminates the 12 * 224 = 2,688 B/thread local-memory spill caused by dynamically indexing vec4 r[14].
// NV2A combiner outputs are clamped to [-1, 1] at 8-bit precision; FP16 gives 11-bit precision in [-1, 1]
// and represents HDR texture inputs up to 65504 without clamping.
struct GlowRegs
{
    uvec2 r4, r5, r8, r9, r10, r11, r12, r13;
    uint r1_w, r2_w;
};

uvec2 glow_pack4(vec4 v)
{
    return uvec2(packHalf2x16(v.xy), packHalf2x16(v.zw));
}

vec4 glow_unpack4(uvec2 p)
{
    return vec4(unpackHalf2x16(p.x), unpackHalf2x16(p.y));
}

vec4 glow_read_reg(const GlowRegs g, uint reg)
{
    if (reg == 1u) return eval_color(g.r1_w);
    if (reg == 2u) return eval_color(g.r2_w);
    if (reg == 4u) return glow_unpack4(g.r4);
    if (reg == 5u) return glow_unpack4(g.r5);
    if (reg == 8u) return glow_unpack4(g.r8);
    if (reg == 9u) return glow_unpack4(g.r9);
    if (reg == 10u) return glow_unpack4(g.r10);
    if (reg == 11u) return glow_unpack4(g.r11);
    if (reg == 12u) return glow_unpack4(g.r12);
    if (reg == 13u) return glow_unpack4(g.r13);
    return vec4(0.0);
}

void glow_write_rgb(inout GlowRegs g, uint reg, vec3 rgb, bool blue_to_alpha)
{
    if (reg == 4u)
    {
        vec4 cur = glow_unpack4(g.r4);
        g.r4 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 5u)
    {
        vec4 cur = glow_unpack4(g.r5);
        g.r5 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 8u)
    {
        vec4 cur = glow_unpack4(g.r8);
        g.r8 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 9u)
    {
        vec4 cur = glow_unpack4(g.r9);
        g.r9 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 10u)
    {
        vec4 cur = glow_unpack4(g.r10);
        g.r10 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 11u)
    {
        vec4 cur = glow_unpack4(g.r11);
        g.r11 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 12u)
    {
        vec4 cur = glow_unpack4(g.r12);
        g.r12 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
    else if (reg == 13u)
    {
        vec4 cur = glow_unpack4(g.r13);
        g.r13 = glow_pack4(vec4(rgb, blue_to_alpha ? rgb.b : cur.a));
    }
}

void glow_write_a(inout GlowRegs g, uint reg, float a)
{
    if (reg == 4u)
        g.r4.y = packHalf2x16(vec2(unpackHalf2x16(g.r4.y).x, a));
    else if (reg == 5u)
        g.r5.y = packHalf2x16(vec2(unpackHalf2x16(g.r5.y).x, a));
    else if (reg == 8u)
        g.r8.y = packHalf2x16(vec2(unpackHalf2x16(g.r8.y).x, a));
    else if (reg == 9u)
        g.r9.y = packHalf2x16(vec2(unpackHalf2x16(g.r9.y).x, a));
    else if (reg == 10u)
        g.r10.y = packHalf2x16(vec2(unpackHalf2x16(g.r10.y).x, a));
    else if (reg == 11u)
        g.r11.y = packHalf2x16(vec2(unpackHalf2x16(g.r11.y).x, a));
    else if (reg == 12u)
        g.r12.y = packHalf2x16(vec2(unpackHalf2x16(g.r12.y).x, a));
    else if (reg == 13u)
        g.r13.y = packHalf2x16(vec2(unpackHalf2x16(g.r13.y).x, a));
}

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

float glow_mapped_a(float v, uint mapping)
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

vec3 glow_input_rgb(const GlowRegs g, uint byte)
{
    vec4 source = glow_read_reg(g, byte & 15u);
    vec3 v = (byte & 16u) != 0u ? vec3(source.a) : source.rgb;
    return glow_mapped(v, (byte >> 5) & 7u);
}

float glow_input_a(const GlowRegs g, uint byte)
{
    vec4 source = glow_read_reg(g, byte & 15u);
    float v = (byte & 16u) != 0u ? source.a : source.b;
    return glow_mapped_a(v, (byte >> 5) & 7u);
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

float glow_output_a(float v, uint flags)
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

vec3 glow_final_input_rgb(const GlowRegs g, vec3 sum, vec3 product, uint byte)
{
    uint reg = byte & 15u;
    vec4 source = reg == 14u ? vec4(sum, 0.0) : reg == 15u ? vec4(product, 0.0) : (reg == 1u || reg == 2u) ? vec4(0.0) :
        glow_read_reg(g, reg);
    vec3 v = (byte & 16u) != 0u ? vec3(source.a) : source.rgb;
    return (byte & 32u) != 0u ? 1.0 - clamp(v, 0.0, 1.0) : clamp(v, 0.0, 1.0);
}

float glow_final_input_a(const GlowRegs g, vec3 sum, vec3 product, uint byte)
{
    uint reg = byte & 15u;
    vec4 source = reg == 14u ? vec4(sum, 0.0) : reg == 15u ? vec4(product, 0.0) : (reg == 1u || reg == 2u) ? vec4(0.0) :
        glow_read_reg(g, reg);
    float v = (byte & 16u) != 0u ? source.a : source.b;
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
    GlowRegs g;
    uvec2 one4 = glow_pack4(vec4(1.0));
    g.r4 = one4;
    g.r5 = one4;
    vec4 t0 = glow_map(at, 0u, st, dx, dy);
    g.r8 = glow_pack4(t0);
    g.r9 = glow_pack4(glow_map(at, 1u, st, dx, dy));
    g.r10 = glow_pack4(glow_map(at, 2u, st, dx, dy));
    g.r11 = glow_pack4(glow_map(at, 3u, st, dx, dy));
    g.r12 = glow_pack4(vec4(0.0, 0.0, 0.0, t0.a));
    g.r13 = uvec2(0u);
    g.r1_w = 0u;
    g.r2_w = 0u;

    uint combiners = table.words[at + 2u], stages = min(combiners & 255u, 8u);
    for (uint stage = 0u; stage < stages; stage++)
    {
        g.r1_w = table.words[at + 40u + ((combiners & 0x1000u) != 0u ? stage : 0u)];
        g.r2_w = table.words[at + 48u + ((combiners & 0x10000u) != 0u ? stage : 0u)];

        float r12_a = unpackHalf2x16(g.r12.y).y;
        bool high = (combiners & 0x100u) != 0u ? r12_a >= 0.5 : (int(r12_a * 255.0 + 0.5) & 1) != 0;

        // RGB portion (evaluated before any register writeback)
        uint in_rgb = table.words[at + 8u + stage];
        uint out_rgb_w = table.words[at + 16u + stage];
        uint flags_rgb = out_rgb_w >> 12;
        vec3 a_rgb = glow_input_rgb(g, (in_rgb >> 24) & 255u);
        vec3 b_rgb = glow_input_rgb(g, (in_rgb >> 16) & 255u);
        vec3 c_rgb = glow_input_rgb(g, (in_rgb >> 8) & 255u);
        vec3 d_rgb = glow_input_rgb(g, in_rgb & 255u);
        vec3 ab_rgb = (flags_rgb & 2u) != 0u ? vec3(dot(a_rgb, b_rgb)) : a_rgb * b_rgb;
        vec3 cd_rgb = (flags_rgb & 1u) != 0u ? vec3(dot(c_rgb, d_rgb)) : c_rgb * d_rgb;
        vec3 sum_rgb = (flags_rgb & 4u) != 0u ? (high ? cd_rgb : ab_rgb) : (ab_rgb + cd_rgb);
        ab_rgb = glow_output(ab_rgb, flags_rgb);
        cd_rgb = glow_output(cd_rgb, flags_rgb);
        sum_rgb = glow_output(sum_rgb, flags_rgb);

        // Alpha portion (evaluated before any register writeback)
        uint in_a = table.words[at + 24u + stage];
        uint out_a_w = table.words[at + 32u + stage];
        uint flags_a = out_a_w >> 12;
        float a_a = glow_input_a(g, (in_a >> 24) & 255u);
        float b_a = glow_input_a(g, (in_a >> 16) & 255u);
        float c_a = glow_input_a(g, (in_a >> 8) & 255u);
        float d_a = glow_input_a(g, in_a & 255u);
        float ab_a = a_a * b_a;
        float cd_a = c_a * d_a;
        float sum_a = (flags_a & 4u) != 0u ? (high ? cd_a : ab_a) : (ab_a + cd_a);
        ab_a = glow_output_a(ab_a, flags_a);
        cd_a = glow_output_a(cd_a, flags_a);
        sum_a = glow_output_a(sum_a, flags_a);

        // Writeback: RGB first (including blue-to-alpha flags), then Alpha
        glow_write_rgb(g, (out_rgb_w >> 4) & 15u, ab_rgb, (flags_rgb & 0x80u) != 0u);
        glow_write_rgb(g, out_rgb_w & 15u, cd_rgb, (flags_rgb & 0x40u) != 0u);
        glow_write_rgb(g, (out_rgb_w >> 8) & 15u, sum_rgb, false);

        glow_write_a(g, (out_a_w >> 4) & 15u, ab_a);
        glow_write_a(g, out_a_w & 15u, cd_a);
        glow_write_a(g, (out_a_w >> 8) & 15u, sum_a);
    }

    vec4 r12 = glow_unpack4(g.r12);
    r12.rgb = clamp(r12.rgb * uintBitsToFloat(table.words[at + 7u]), -1.0, 1.0);
    g.r12 = glow_pack4(r12);

    uint abcd = table.words[at + 3u], efg = table.words[at + 4u];
    vec3 out_rgb;
    float out_a;
    if (abcd == 0u && efg == 0u)
    {
        out_rgb = clamp(r12.rgb, 0.0, 1.0);
        out_a = clamp(r12.a, 0.0, 1.0);
    }
    else
    {
        vec3 product = glow_final_input_rgb(g, vec3(0.0), vec3(0.0), (efg >> 24) & 255u) *
            glow_final_input_rgb(g, vec3(0.0), vec3(0.0), (efg >> 16) & 255u);
        vec3 v1 = clamp(glow_unpack4(g.r5).rgb, 0.0, 1.0), r0 = clamp(r12.rgb, 0.0, 1.0);
        vec3 sum = ((efg & 0x40u) != 0u ? 1.0 - v1 : v1) + ((efg & 0x20u) != 0u ? 1.0 - r0 : r0);
        if ((efg & 0x80u) != 0u)
            sum = clamp(sum, 0.0, 1.0);
        vec3 fa = glow_final_input_rgb(g, sum, product, (abcd >> 24) & 255u);
        vec3 fb = glow_final_input_rgb(g, sum, product, (abcd >> 16) & 255u);
        vec3 fc = glow_final_input_rgb(g, sum, product, (abcd >> 8) & 255u);
        vec3 fd = glow_final_input_rgb(g, sum, product, abcd & 255u);
        out_rgb = clamp(fa * fb + (1.0 - fa) * fc + fd, 0.0, 1.0);
        out_a = clamp(glow_final_input_a(g, sum, product, (efg >> 8) & 255u), 0.0, 1.0);
    }
    if ((table.words[at + 6u] & LT2_GLOW_FLAG_ALPHA_MULTIPLY_ADD) != 0u)
        out_rgb *= out_a;
    return out_rgb;
}

#endif
