// LT2_PT_WF_LIGHTS_EMITTERS.GLSL
//
// Wavefront path tracer static lamp emitter sub-module (3e/4): Arvo spherical-triangle &
// parallelogram-quad solid-angle draws, animated BSP shader_environment emitter radiance,
// exact uniform area re-evaluation & initial lamp draw, and ReSTIR DI target functions
// (WF_NEED_LAMPS). Depends on lt2_pt_wf_lights_grid.glsl.

#ifndef LT2_PT_WF_LIGHTS_EMITTERS_GLSL
#define LT2_PT_WF_LIGHTS_EMITTERS_GLSL

#include "lt2_pt_wf_lights_grid.glsl"

// ---------- static lamps (exact uniform area re-evaluation + near-triangle Arvo solid-angle draw)
#ifdef WF_NEED_LAMPS
// Arvo spherical-triangle solid-angle draw (matching lt2_bake_triangle_draw in lt2_bake.glsl).
// Transforms uniform xi into area-parameterized xi such that
//   s = sqrt(xi.x); y = c0 + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y)
// is distributed by solid angle seen from p. Returns the dimensionless density multiplier `drawn`
// so area density is `drawn / area` (returns 1.0 and leaves xi unchanged on fallback).
float wf_triangle_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi, bool quantize_unorm16)
{
    vec3 a = c0 - p, b = a + e1, c = a + e2;
    float la = length(a), lb = length(b), lc = length(c);
    if (la < 1.0e-5 || lb < 1.0e-5 || lc < 1.0e-5)
        return 1.0;
    a /= la;
    b /= lb;
    c /= lc;
    float triple = dot(a, cross(b, c));
    float omega = 2.0 * atan(abs(triple), 1.0 + dot(a, b) + dot(b, c) + dot(c, a));
    if (!(omega >= LT2_SOLID_ANGLE_MIN && omega <= LT2_SOLID_ANGLE_MAX))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    float part = xi.x * omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    float hit = dot(c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
        sum = 1.0;
    }
    vec2 xi_area = vec2(sum * sum, sum > 0.0 ? b2 / sum : 0.0);
    if (quantize_unorm16)
    {
        xi_area = floor(xi_area * 255.0 + 0.5) * (1.0 / 255.0);
        float sq = sqrt(xi_area.x);
        b1 = sq * (1.0 - xi_area.y);
        b2 = sq * xi_area.y;
    }
    xi = xi_area;
    vec3 point = c0 + e1 * b1 + e2 * b2, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// 2-triangle Arvo solid-angle draw for a parallelogram quad (c0, e1, e2): writes linear quad (u, v) back to xi
// (with optional unorm16 quantization matching wf_triangle_draw) so ReSTIR re-evaluation via pt_wf_lamp_fast
// reproduces the exact point with a unit Jacobian. Returns `drawn` so area density is `drawn / area`.
float wf_quad_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi, bool quantize_unorm16)
{
    vec3 v00 = c0 - p, v10 = v00 + e1, v01 = v00 + e2, v11 = v10 + e2;
    float l00 = length(v00), l10 = length(v10), l01 = length(v01), l11 = length(v11);
    if (l00 < 1.0e-5 || l10 < 1.0e-5 || l01 < 1.0e-5 || l11 < 1.0e-5)
        return 1.0;
    vec3 a00 = v00 / l00, a10 = v10 / l10, a01 = v01 / l01, a11 = v11 / l11;
    float omega0 = 2.0 * atan(abs(dot(a00, cross(a10, a01))), 1.0 + dot(a00, a10) + dot(a10, a01) + dot(a01, a00));
    float omega1 = 2.0 * atan(abs(dot(a11, cross(a01, a10))), 1.0 + dot(a11, a01) + dot(a01, a10) + dot(a10, a11));
    float omega = omega0 + omega1;
    if (!(omega >= LT2_SOLID_ANGLE_MIN && omega <= LT2_SOLID_ANGLE_MAX))
        return 1.0;
    float p0 = omega0 / omega;
    bool pick_t1 = xi.x >= p0;
    float ux = pick_t1 ? clamp((xi.x - p0) / max(1.0 - p0, 1.0e-12), 0.0, 1.0)
        : clamp(xi.x / max(p0, 1.0e-12), 0.0, 1.0);
    vec3 a = pick_t1 ? a11 : a00;
    vec3 b = pick_t1 ? a01 : a10;
    vec3 c = pick_t1 ? a10 : a01;
    float sub_omega = pick_t1 ? omega1 : omega0;
    if (!(sub_omega > 1.0e-7))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    float part = ux * sub_omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    vec3 sub_c0 = pick_t1 ? (c0 + e1 + e2) : c0;
    vec3 sub_e1 = pick_t1 ? -e1 : e1;
    vec3 sub_e2 = pick_t1 ? -e2 : e2;
    float hit = dot(sub_c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - sub_c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, sub_e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(sub_e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
    }
    vec2 uv = pick_t1 ? vec2(1.0 - b1, 1.0 - b2) : vec2(b1, b2);
    if (quantize_unorm16)
        uv = floor(uv * 255.0 + 0.5) * (1.0 / 255.0);
    xi = uv;
    vec3 point = c0 + e1 * uv.x + e2 * uv.y, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// Fast exact uniform area evaluation for triangle/quad/fixture lamps, exact still local lights.
// Always maps area-parameterized xi -> y with zero trig so ReSTIR temporal/spatial reuse has
// an exact unit shift Jacobian (= 1.0). Defers colour (w3) fetch until after backface/horizon
// culling and returns is_still + area_scale directly to eliminate duplicate buffer loads and divides.
// Evaluate spatially and temporally varying L_e(u, v, t) for an animated BSP shader_environment
// area emitter triangle at barycentrics (b1, b2) along (e1, e2). Zero cost for static lamps
// (guarded by (kind_word & LT2_BAKE_LAMP_ANIMATED) != 0u before calling).
vec3 pt_wf_lamp_animated_radiance(uint kind_word, float b1, float b2, vec3 col)
{
    uint prim_plus1 = kind_word >> LT2_BAKE_LAMP_KIND_BITS;
    if (prim_plus1 == 0u)
        return col;
    uint primitive = prim_plus1 - 1u;
    uint mesh = table.words[LT2_BAKE_HEADER + 1u] & (HIT_MESHES - 1u);
    uint record = mesh << 2u;
    uint attributes = table.words[record + 1u];
    if (attributes == 0u)
        return col;
    uint corners = table.words[record] + primitive * 3u;
    uint mat_word = table.words[table.words[record + 2u] + (primitive >> 1u)];
    uint material = (mat_word >> ((primitive & 1u) << 4u)) & 0xFFFFu;
    uint eat = HIT_EVALS + material * 32u;
    uint bits = table.words[eat + 1u];
    if ((bits & 15u) != 1u || (bits & (1u << 12u)) == 0u)
        return col;
    uint i0 = table.words[corners];
    uint i1_v = table.words[corners + 1u];
    uint i2_v = table.words[corners + 2u];
    vec2 uv0 = vec2(uintBitsToFloat(table.words[attributes + i0 * 6u]),
        uintBitsToFloat(table.words[attributes + i0 * 6u + 1u]));
    vec2 uv1 = vec2(uintBitsToFloat(table.words[attributes + i1_v * 6u]),
        uintBitsToFloat(table.words[attributes + i1_v * 6u + 1u]));
    vec2 uv2 = vec2(uintBitsToFloat(table.words[attributes + i2_v * 6u]),
        uintBitsToFloat(table.words[attributes + i2_v * 6u + 1u]));
    bool swapped = (kind_word & LT2_BAKE_LAMP_SWAPPED) != 0u;
    float w0 = max(1.0 - b1 - b2, 0.0);
    vec2 uv = swapped ? (w0 * uv0 + b2 * uv1 + b1 * uv2) : (w0 * uv0 + b1 * uv1 + b2 * uv2);
    uint frame = pass.owners.y + material * 8u;
    vec2 base_uv = uv + vec2(uintBitsToFloat(table.words[frame + 1u]),
        uintBitsToFloat(table.words[frame + 2u]));
    vec2 si_uv = base_uv * uintBitsToFloat(table.words[eat + 18u]);
    uint slot = min(table.words[eat + 7u], HIT_TEXTURES - 1u);
    vec4 i1 = textureLod(hit_textures[nonuniformEXT(slot)], si_uv, 0.0);
    vec3 primary = unpackUnorm4x8(table.words[frame + 3u]).zyx;
    vec3 secondary = unpackUnorm4x8(table.words[frame + 4u]).zyx;
    float plasma = unpackUnorm4x8(table.words[frame + 5u]).w;
    vec3 plasma_on = unpackUnorm4x8(table.words[eat + 20u]).zyx;
    vec3 plasma_off = unpackUnorm4x8(table.words[eat + 21u]).zyx;
    // Halo's exact self-illumination plasma band combiner (material.glsl lines 390-402)
    float a0 = clamp(plasma + 0.5 - i1.a, -1.0, 1.0);
    float b0 = clamp(i1.a + 0.5 - plasma, -1.0, 1.0);
    float a1 = clamp(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0), -1.0, 1.0);
    float a2 = clamp(a1 * a1, -1.0, 1.0);
    float band = a2 >= 0.5 ? clamp((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0), -1.0, 1.0) : 0.0;
    vec3 r1 = clamp(i1.r * primary + i1.g * secondary, -1.0, 1.0);
    vec3 plasma_color = clamp(plasma_on * band + plasma_off, -1.0, 1.0);
    vec3 live_s = clamp(plasma_color * i1.b + r1, 0.0, 1.0);
    vec3 live_lin = pow(live_s, vec3(2.2));
    float live_luma = wf_luminance(live_lin);
    if (!(live_luma > 1.0e-5))
        return vec3(0.0);
    // Normalize by analytical cycle-mean emission (still primary/secondary + plasma cycle average)
    // so time-averaged room illumination stays energy-conserving while waves/pulses move vividly.
    vec3 still_p = (table.words[frame + 6u] >> 24u) == 0xFFu
        ? unpackUnorm4x8(table.words[frame + 6u]).zyx : primary;
    vec3 still_s2 = (table.words[frame + 6u] >> 24u) == 0xFFu
        ? unpackUnorm4x8(table.words[frame + 7u]).zyx : secondary;
    vec3 base_lin = pow(clamp(still_p + still_s2 + plasma_off, 0.0, 1.0), vec3(2.2));
    vec3 peak_lin = pow(clamp(still_p + still_s2 + plasma_off + plasma_on, 0.0, 1.0), vec3(2.2));
    float pl_weight = any(greaterThan(plasma_on, vec3(1.0e-3))) ? 0.085 : 0.0;
    float mean_luma = max(wf_luminance(mix(base_lin, peak_lin, pl_weight)) * 0.55, 1.0e-3);
    float scale = clamp(live_luma / mean_luma, 0.0, 6.0);
    vec3 live_chroma = live_lin / live_luma;
    vec3 col_luma_v = vec3(wf_luminance(col));
    return mix(col * scale, col_luma_v * live_chroma * scale, 0.65);
}

vec3 pt_wf_lamp_fast_ex(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi,
    out vec3 y, out float density, out float bound, out bool is_still, out float area_scale)
{
    bool hot_ok = wf_hot_lamps_ready();
    uint hat = LT2_HOT_LAMP_HEADER_WORDS + (k << 3u);
    vec3 p0;
    uint kind_word;
    if (hot_ok)
    {
        uvec4 hw0 = wf_hot_lamp_uvec4(hat);
        p0 = uintBitsToFloat(hw0.xyz);
        kind_word = hw0.w;
    }
    else
    {
        uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
        p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
        kind_word = wf_lamp_word(at + 3u);
    }
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    area_scale = 1.0;
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        bool use_hot_tri = hot_ok && ((kind & LT2_HOT_LAMP_FALLBACK_BIT) == 0u);
        vec3 e1, e2;
        uint col_pk = 0u;
        if (use_hot_tri)
        {
            uvec4 hw1 = wf_hot_lamp_uvec4(hat + 4u);
            vec2 h0 = unpackHalf2x16(hw1.x);
            vec2 h1 = unpackHalf2x16(hw1.y);
            vec2 h2 = unpackHalf2x16(hw1.z);
            e1 = vec3(h0.x, h0.y, h1.x);
            e2 = vec3(h1.y, h2.x, h2.y);
            col_pk = hw1.w;
        }
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            e1 = vec3(wf_lamp_float(at + 4u), wf_lamp_float(at + 5u), wf_lamp_float(at + 6u));
            e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        }
        vec3 facing = cross(e1, e2);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return vec3(0.0);
        float inv_f = inversesqrt(f2);
        float mag_f = f2 * inv_f;
        vec3 rel = p - p0;
        if (dot(facing, rel) < -1.0e-5 * mag_f)
            return vec3(0.0);
        float area = is_quad ? mag_f : (0.5 * mag_f);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return vec3(0.0);
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return vec3(0.0);
        }
        float b1_tri = 0.0, b2_tri = 0.0;
        if (is_quad)
        {
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        area_scale = max(area, 1.0e-12);
        density = 1.0 / area_scale;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return vec3(0.0);
        // Tame the bump-map shadow terminator at grazing angles to wall-mounted area lights
        // (Estevez/Chiang): when the lamp is strictly above the geometric face (fl > 0), blend
        // the perturbed bump normal smoothly toward flat_n as fl -> 0 so steep 2001 Xbox bump
        // grooves don't hard-clip into black salt-and-pepper acne beside recessed strip lights.
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return vec3(0.0);
        y = wf_offset(y, normal);
        vec3 col;
        if (use_hot_tri)
            col = wf_unpack_rgb9e5(col_pk);
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        }
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
        {
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
            if (!(wf_luminance(col) > 0.0))
                return vec3(0.0);
        }
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        bound = wf_luminance(col) * fixture_fade * min(1.0, area / (LT2_BAKE_PI * d2_eff));
        return col * (fixture_fade * emitting * lit / (LT2_BAKE_PI * d2_eff));
    }
    uint index = hot_ok
        ? lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[hat + 4u]
        : wf_lamp_word(LT2_BAKE_LAMPS_AT + (k << 4u) + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

vec3 pt_wf_lamp_fast(uint k, vec3 p, vec3 n, vec3 flat_n, vec2 xi, out vec3 y, out float density, out float bound)
{
    bool unused_still;
    float unused_area;
    return pt_wf_lamp_fast_ex(k, p, n, flat_n, xi, y, density, bound, unused_still, unused_area);
}

// Initial lamp candidate draw: uses Arvo spherical-triangle/quad solid-angle sampling for near or
// elongated light panels (writing exact area-parameterized coordinates back to xi so ReSTIR
// re-evaluation via pt_wf_lamp_fast keeps an exact unit Jacobian) and zero-trig uniform area
// sampling for distant lamps. When fast_arvo is true (converged playable pixels, prev_M >= 8),
// tightens the Arvo solid-angle trigger radius while staying 100% unbiased.
vec3 pt_wf_lamp_draw_ex(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi, bool quantize_unorm16,
    bool fast_arvo, out vec3 y, out float density, out float bound, out bool is_still, out float area_scale)
{
    bool hot_ok = wf_hot_lamps_ready();
    uint hat = LT2_HOT_LAMP_HEADER_WORDS + (k << 3u);
    vec3 p0;
    uint kind_word;
    if (hot_ok)
    {
        uvec4 hw0 = wf_hot_lamp_uvec4(hat);
        p0 = uintBitsToFloat(hw0.xyz);
        kind_word = hw0.w;
    }
    else
    {
        uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
        p0 = vec3(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u));
        kind_word = wf_lamp_word(at + 3u);
    }
    uint kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
    uint base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    float lift = float(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT;
    y = p0;
    density = 1.0;
    bound = 0.0;
    is_still = (base_kind == LT2_BAKE_LAMP_STILL);
    area_scale = 1.0;
    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        bool use_hot_tri = hot_ok && ((kind & LT2_HOT_LAMP_FALLBACK_BIT) == 0u);
        vec3 e1, e2;
        uint col_pk = 0u;
        if (use_hot_tri)
        {
            uvec4 hw1 = wf_hot_lamp_uvec4(hat + 4u);
            vec2 h0 = unpackHalf2x16(hw1.x);
            vec2 h1 = unpackHalf2x16(hw1.y);
            vec2 h2 = unpackHalf2x16(hw1.z);
            e1 = vec3(h0.x, h0.y, h1.x);
            e2 = vec3(h1.y, h2.x, h2.y);
            col_pk = hw1.w;
        }
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            e1 = vec3(wf_lamp_float(at + 4u), wf_lamp_float(at + 5u), wf_lamp_float(at + 6u));
            e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        }
        vec3 facing = cross(e1, e2);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return vec3(0.0);
        float inv_f = inversesqrt(f2);
        float mag_f = f2 * inv_f;
        vec3 rel = p - p0;
        if (dot(facing, rel) < -1.0e-5 * mag_f)
            return vec3(0.0);
        float area = is_quad ? mag_f : (0.5 * mag_f);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return vec3(0.0);
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return vec3(0.0);
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return vec3(0.0);
        }
        vec3 mid = p0 + (e1 + e2) * (is_quad ? 0.5 : (1.0 / 3.0));
        float d2_mid = dot(mid - p, mid - p);
        float extent2;
        if (is_quad)
        {
            vec3 d0 = e1 + e2, d1 = e1 - e2;
            extent2 = max(dot(d0, d0), dot(d1, d1));
        }
        else
        {
            vec3 e3 = e2 - e1;
            extent2 = max(dot(e1, e1), max(dot(e2, e2), dot(e3, e3)));
        }
        float arvo_thresh = fast_arvo
            ? max(2.0 * max(area, 1.0e-6), 0.5 * extent2)
            : max(6.0 * max(area, 1.0e-6), 2.0 * extent2);
        float drawn = 1.0;
        float b1_tri = 0.0, b2_tri = 0.0;
        if (is_quad)
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_quad_draw(p0, e1, e2, area, p, xi, quantize_unorm16);
            y = p0 + e1 * xi.x + e2 * xi.y;
        }
        else
        {
            if (d2_mid < arvo_thresh)
                drawn = wf_triangle_draw(p0, e1, e2, area, p, xi, quantize_unorm16);
            float s = sqrt(xi.x);
            b1_tri = s * (1.0 - xi.y);
            b2_tri = s * xi.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        area_scale = max(area, 1.0e-12);
        density = drawn / area_scale;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(flat_n, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return vec3(0.0);
        // Tame the bump-map shadow terminator at grazing angles to wall-mounted area lights
        // (Estevez/Chiang): when the lamp is strictly above the geometric face (fl > 0), blend
        // the perturbed bump normal smoothly toward flat_n as fl -> 0 so steep 2001 Xbox bump
        // grooves don't hard-clip into black salt-and-pepper acne beside recessed strip lights.
        float lit = mix(fl, max(dot(n, l), 0.0), smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return vec3(0.0);
        y = wf_offset(y, normal);
        vec3 col;
        if (use_hot_tri)
            col = wf_unpack_rgb9e5(col_pk);
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        }
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
        {
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
            if (!(wf_luminance(col) > 0.0))
                return vec3(0.0);
        }
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        bound = wf_luminance(col) * fixture_fade * min(1.0, area / (LT2_BAKE_PI * d2_eff));
        return col * (fixture_fade * emitting * lit / (LT2_BAKE_PI * d2_eff));
    }
    uint index = hot_ok
        ? lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[hat + 4u]
        : wf_lamp_word(LT2_BAKE_LAMPS_AT + (k << 4u) + 4u);
    if (index >= lt2_still_count())
        return vec3(0.0);
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, xi);
    vec3 to = y - p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(flat_n, to) <= 0.0)
        return vec3(0.0);
    bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    return lt2_light_unshadowed(light, more, y, p, n, n);
}

vec3 pt_wf_lamp_draw(uint k, vec3 p, vec3 n, vec3 flat_n, inout vec2 xi, bool quantize_unorm16,
    out vec3 y, out float density, out float bound)
{
    bool unused_still;
    float unused_area;
    return pt_wf_lamp_draw_ex(k, p, n, flat_n, xi, quantize_unorm16, false,
        y, density, bound, unused_still, unused_area);
}

float pt_lamp_target(PtVertex v, vec3 f, vec3 y, uint lamp)
{
    vec3 l = normalize(y - v.p);
    vec3 response = v.diffuse * pt_diffuse_share(v, l);
    uint kind = wf_hot_lamp_kind(lamp) & 255u;
    if (!pt_mirror(v) || (kind & LT2_BAKE_LAMP_BASE_MASK) == LT2_BAKE_LAMP_STILL)
    {
        float nl_ratio = 1.0;
        if ((kind & LT2_BAKE_LAMP_BASE_MASK) != LT2_BAKE_LAMP_STILL)
        {
            float fl = max(dot(v.face, l), 0.0);
            float nl = max(dot(v.n, l), 0.0);
            float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
            nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
        }
        PtVertex vs = v;
        vs.roughness = max(v.roughness, 0.25);
        response += pt_specular(vs, l) * nl_ratio;
    }
    return wf_luminance(f * response);
}

// ReSTIR DI selection target: floors GGX roughness to 0.15 so needle-sharp specular
// peaks don't hijack reservoirs or explode weights across bump-mapped neighbors.
// Actual shading still uses the exact surface roughness.
float pt_lamp_target_ris(PtVertex v, vec3 f, vec3 y, uint lamp)
{
    vec3 l = normalize(y - v.p);
    vec3 response = v.diffuse * pt_diffuse_share(v, l);
    uint kind = wf_hot_lamp_kind(lamp) & 255u;
    if (!pt_mirror(v) || (kind & LT2_BAKE_LAMP_BASE_MASK) == LT2_BAKE_LAMP_STILL)
    {
        PtVertex vs = v;
        vs.roughness = max(v.roughness, 0.15);
        response += pt_specular(vs, l);
    }
    return wf_luminance(f * response);
}
#endif // WF_NEED_LAMPS

#endif // LT2_PT_WF_LIGHTS_EMITTERS_GLSL
