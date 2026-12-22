#ifndef LT2_PT_WF_DI_HELPERS_GLSL
#define LT2_PT_WF_DI_HELPERS_GLSL

// Keep the target at the surface that actually selected the sample. Rebuilding
// it with the receiver's material and an oct8 normal can miss a narrow highlight.
// DI_RES.w stores the target in bits 16..28 and 31. Keep M and visibility intact.
// A positive float with 6 exponent bits (-36..27) and 8 fraction bits keeps
// the relative rounding error below 0.2% across the working range.
const uint WF_DI_TARGET_BIAS = (127u - 36u) << 8u;

uint wf_di_pack_target(float target)
{
    if (!(target > 0.0))
        return 0u;
    uint rounded = (floatBitsToUint(target) + 0x4000u) >> 15u;
    uint code = clamp(rounded, WF_DI_TARGET_BIAS + 1u, WF_DI_TARGET_BIAS + 0x3fffu) - WF_DI_TARGET_BIAS;
    return ((code & 0x1fffu) << 16u) | ((code & 0x2000u) << 18u);
}

float wf_di_source_target(uint meta)
{
    uint code = ((meta >> 16u) & 0x1fffu) | ((meta >> 18u) & 0x2000u);
    return code != 0u ? uintBitsToFloat((code + WF_DI_TARGET_BIAS) << 15u) : 0.0;
}

// Set to four for a fixed-budget replay comparison.
#ifndef WF_DI_STABLE_DRAWS
#define WF_DI_STABLE_DRAWS 2
#endif
#if WF_DI_STABLE_DRAWS < 2 || WF_DI_STABLE_DRAWS > 4
#error A static DI stream needs one global draw and one to three near draws.
#endif

// M is zero for rejected history. Keep the full budget on moving objects,
// narrow highlights, and surfaces with changing roughness.
int wf_di_static_draws(bool playable, uint owner, float roughness, float previous_roughness, uint previous_meta)
{
    bool stable = playable && owner == 0u && roughness >= 0.40 &&
        abs(previous_roughness - roughness) <= 0.08 &&
        (previous_meta & 0xffffu) >= 8u;
    return stable ? WF_DI_STABLE_DRAWS : 4;
}

// The near draws share 3/4 of the estimator. The last draw always uses
// the global table, even when a matching pixel needs only two draws.
// Without a near list every draw samples the same global distribution.
float wf_di_static_share(bool near, int draws, int draw)
{
    if (!near)
        return 1.0 / float(draws);
    return draw == draws - 1 ? 0.25 : 0.75 / float(draws - 1);
}

float wf_di_static_pdf(bool near, float listed, float powered)
{
    return near ? (0.75 * listed + 0.25 * powered) : powered;
}

// A fresh weighted draw over the receiver's changing lights. The probability
// of selecting i is t_i / sum(t). No history, cell PDF or static power enters
// this sum. Normalize the two lobes together before applying the total so a
// tiny target never requires a potentially overflowing total / target.
bool wf_di_offer(float target, float u, inout float total)
{
    total += target;
    return u * total < target;
}

// Single-uniform inverse-CDF reservoir step: preserves Uniform(0,1) across all candidates
// so one STBN scalar stratifies multi-light RIS cleanly across neighboring pixels.
bool wf_di_offer_stbn(float w, inout float u, inout float total)
{
    float prev = total;
    total += w;
    float scaled = u * total;
    if (scaled < w)
    {
        u = clamp(scaled / max(w, 1.0e-30), 0.0, 0.99999994);
        return true;
    }
    u = clamp((scaled - w) / max(prev, 1.0e-30), 0.0, 0.99999994);
    return false;
}

vec3 wf_di_resolve(vec3 lobe, float target, float total, vec3 transmission)
{
    return (lobe / target) * total * transmission;
}

// Wave 40: 8-Byte (RG32_UINT) ReSTIR DI Reservoir Packing (-333 MB/frame at 4K).
//   r.x: [0..15]  lamp_index (0xFFFF = WF_DI_CLASS_NONE, else WF_DI_CLASS_STATIC)
//        [16..23] u (unorm8), [24..31] v (unorm8)
//   r.y: [0..15]  W (unsigned E6M10: bias 31, range [2^-30, 2^32], 0.05% precision)
//        [16..24] source_target (unsigned E6M3: bias 36, range [2^-35, 2^27])
//        [25..29] M (0..31)
//        [30]     VERIFIED_CLEAR
//        [31]     GI_DEFER
#define WF_DI_PACK_NONE       0xFFFFu
#define WF_DI_PACK_VERIFIED   0x40000000u
// When cls == WF_DI_CLASS_NONE (rx == WF_DI_PACK_NONE), bit 30 is unused by VERIFIED and
// marks a confirmed empty static-lamp cell (e.g. open sunlit outdoor terrain or PVS-empty ReGIR cell).
#define WF_DI_PACK_EMPTY_CELL 0x40000000u
#define WF_DI_PACK_GI_DEFER   0x80000000u

/* wf_pack_e6m10 / wf_unpack_e6m10 live in lt2_pt_wf_common.glsl (shared with ReGIR) */

uint wf_pack_e6m3(float v)
{
    if (!(v > 0.0) || isnan(v) || isinf(v))
        return 0u;
    uint bits = floatBitsToUint(v);
    int e = int((bits >> 23u) & 0xFFu) - 91;
    if (e <= 0)
        return 0u;
    if (e >= 63)
        return 0x1FFu;
    return (uint(e) << 3u) | ((bits >> 20u) & 0x7u);
}

float wf_unpack_e6m3(uint p)
{
    uint c = p & 0x1FFu;
    if (c == 0u)
        return 0.0;
    return uintBitsToFloat((((c >> 3u) + 91u) << 23u) | ((c & 0x7u) << 20u));
}

uvec2 wf_di_pack_rg32(uint cls, uint idx, uint u_unorm16_pack, float W, float target, uint M,
    bool verified, bool gi_defer)
{
    bool valid = (cls == WF_DI_CLASS_STATIC) && (idx < WF_DI_PACK_NONE) && (W > 0.0) && !isnan(W) && !isinf(W);
    uint u16 = u_unorm16_pack & 0xFFFFu;
    uint v16 = u_unorm16_pack >> 16u;
    uint u8 = min((u16 + 128u - (u16 >> 8u)) >> 8u, 255u);
    uint v8 = min((v16 + 128u - (v16 >> 8u)) >> 8u, 255u);
    uint rx = valid ? ((idx & 0xFFFFu) | (u8 << 16u) | (v8 << 24u)) : WF_DI_PACK_NONE;
    uint ry = (valid ? wf_pack_e6m10(W) : 0u)
        | ((valid ? wf_pack_e6m3(target) : 0u) << 16u)
        | ((min(M, 31u) & 0x1Fu) << 25u)
        | ((valid && verified) ? WF_DI_PACK_VERIFIED : 0u)
        | (gi_defer ? WF_DI_PACK_GI_DEFER : 0u);
    return uvec2(rx, ry);
}

uint wf_di_rg32_M(uvec2 r)
{
    return (r.y >> 25u) & 0x1Fu;
}

uint wf_di_rg32_idx(uvec2 r)
{
    return r.x & 0xFFFFu;
}

float wf_di_rg32_W(uvec2 r)
{
    return wf_unpack_e6m10(r.y);
}

float wf_di_rg32_target(uvec2 r)
{
    return wf_unpack_e6m3(r.y >> 16u);
}

uint wf_di_rg32_cls(uvec2 r)
{
    return ((r.x & 0xFFFFu) < WF_DI_PACK_NONE && (r.y & 0xFFFFu) != 0u) ? WF_DI_CLASS_STATIC : WF_DI_CLASS_NONE;
}

uint wf_di_rg32_u16(uvec2 r)
{
    uint u8 = (r.x >> 16u) & 0xFFu;
    uint v8 = r.x >> 24u;
    return (u8 * 257u) | ((v8 * 257u) << 16u);
}

#if defined(WF_NEED_UNIFIED_DI) && defined(WF_NEED_LAMPS)
// Wave 48A: Hoisted per-pixel static-DI BRDF invariants (built once per primary vertex,
// shared across all 4-8 candidate draws, temporal MIS, 2-tap spatial MIS, and final shading).
// Matches pt_diffuse_share() + wf_unified_specular(WF_DI_CLASS_STATIC) + pt_specular() exactly
// while sharing one half-vector h and one Schlick pow5 between diffuse and specular lobes.
struct DiBrdfCtx {
    bool is_matte;
    bool pure_mirror;
    bool allow_area_spec;
    bool allow_still_spec;
    float nv_eff;
    float alpha2;
    float sv;
    float area_spec_scale;
    float diff_floor;
    vec3 f90_eff;
};

DiBrdfCtx di_brdf_ctx_init(PtVertex v)
{
    DiBrdfCtx ctx;
    ctx.is_matte = all(equal(max(v.f0, v.f90), vec3(0.0)));
    ctx.pure_mirror = false;
    ctx.allow_area_spec = false;
    ctx.allow_still_spec = false;
    ctx.nv_eff = 0.05;
    ctx.alpha2 = 1.0e-6;
    ctx.sv = 0.05;
    ctx.area_spec_scale = 0.0;
    ctx.diff_floor = 1.0;
    ctx.f90_eff = vec3(0.0);
    if (!ctx.is_matte)
    {
        ctx.pure_mirror = all(equal(min(v.f0, v.f90), vec3(1.0)));
        float r2 = v.roughness * v.roughness;
        ctx.f90_eff = mix(v.f90, v.f0, r2 * 0.65);
        float f0_peak = max(v.f0.r, max(v.f0.g, v.f0.b));
        ctx.diff_floor = mix(0.18, 0.02,
            smoothstep(0.75, 0.92, f0_peak) * smoothstep(0.14, 0.06, v.roughness));
        float r_spec = ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.0)
            ? max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.16)
            : v.roughness;
        float alpha = max(r_spec * r_spec, 0.001);
        ctx.alpha2 = alpha * alpha;
        ctx.area_spec_scale = !pt_mirror(v) ? smoothstep(0.03, 0.12, v.roughness) : 0.0;
        float nv = max(dot(v.n, v.v), 0.0);
        if (nv > 0.0)
        {
            ctx.nv_eff = max(nv, 0.05);
            ctx.sv = pt_smith(ctx.nv_eff, ctx.alpha2);
            ctx.allow_still_spec = true;
            ctx.allow_area_spec = ctx.area_spec_scale > 0.0;
        }
    }
    return ctx;
}

void di_brdf_eval_static(PtVertex v, DiBrdfCtx ctx, vec3 l_dir, float nl, float lit, bool is_still,
    out vec3 diff_share, out vec3 spec_brdf)
{
    // (pt_diffuse_share's EON factor, as it is)
    float eon = v.foliage ? 1.0 : pt_eon_factor(v.n, v.v, l_dir, pt_eon_roughness(v.roughness));
    if (ctx.is_matte)
    {
        diff_share = vec3(eon);
        spec_brdf = vec3(0.0);
        return;
    }
    vec3 h_sum = v.v + l_dir;
    float h_len2 = dot(h_sum, h_sum);
    bool h_ok = h_len2 > 1.0e-12;
    vec3 h = h_ok ? (h_sum * inversesqrt(h_len2)) : v.n;
    float vh = clamp(dot(v.v, h), 0.0, 1.0);
    float omvh = 1.0 - vh;
    float omvh2 = omvh * omvh;
    float omvh5 = omvh2 * omvh2 * omvh;
    if (ctx.pure_mirror)
    {
        diff_share = vec3(0.0);
    }
    else
    {
        vec3 fd = v.f0 + (ctx.f90_eff - v.f0) * omvh5;
        diff_share = clamp(vec3(1.0) - fd, vec3(ctx.diff_floor), vec3(1.0)) * eon;
    }
    spec_brdf = vec3(0.0);
    bool do_spec = is_still ? ctx.allow_still_spec : ctx.allow_area_spec;
    if (do_spec && h_ok && nl > 0.0)
    {
        float scale = is_still ? 1.0 : (ctx.area_spec_scale * min(nl / max(lit, 1.0e-6), 1.0));
        if (scale > 0.0)
        {
            float nh = max(dot(v.n, h), 0.0);
            float den = (1.0 - nh * nh) + nh * nh * ctx.alpha2;
            float vis = 0.5 / max(nl * ctx.sv + ctx.nv_eff * pt_smith(nl, ctx.alpha2), 1.0e-8);
            vec3 fs = v.f0 + (v.f90 - v.f0) * omvh5;
            vec3 spec = fs * (ctx.alpha2 * vis / max(den * den, 1.0e-14));
            if (!any(isnan(spec)) && !any(isinf(spec)))
                spec_brdf = max(spec, vec3(0.0)) * scale;
        }
    }
}

float di_brdf_target_static(PtVertex v, DiBrdfCtx ctx, vec3 e_vec, float e_lum,
    vec3 l_dir, float nl, float lit, bool is_still)
{
    if (ctx.is_matte)
        return e_lum;
    vec3 diff_share, spec_brdf;
    di_brdf_eval_static(v, ctx, l_dir, nl, lit, is_still, diff_share, spec_brdf);
    return wf_luminance(e_vec * (diff_share + spec_brdf));
}

// Pre-decoded plain triangle/quad static lamp sample (state: 0 = dead/zero, 1 = plain_tri, 2 = fixture/still).
struct DiDecodedLamp {
    uint state;
    vec3 y;
    vec3 normal;
    vec3 col;
    float area;
    float col_lum;
};

DiDecodedLamp di_decode_area_lamp(uint k, uint lamp_count, vec2 u_uv, bool hot_ok)
{
    DiDecodedLamp d;
    d.state = 0u;
    d.y = vec3(0.0);
    d.normal = vec3(0.0);
    d.col = vec3(0.0);
    d.area = 0.0;
    d.col_lum = 0.0;
    if (k >= lamp_count)
        return d;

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
    if (base_kind != LT2_BAKE_LAMP_TRIANGLE || (kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
    {
        d.state = 2u;
        return d;
    }
    bool is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
    bool use_hot_tri = hot_ok && ((kind & LT2_HOT_LAMP_FALLBACK_BIT) == 0u);
    vec3 e1, e2;
    uint col_pk = 0u;
    if (use_hot_tri)
    {
        uvec4 hw1 = wf_hot_lamp_uvec4(hat + 4u);
        col_pk = hw1.w;
        if (col_pk == 0u)
            return d;
        vec2 h0 = unpackHalf2x16(hw1.x);
        vec2 h1 = unpackHalf2x16(hw1.y);
        vec2 h2 = unpackHalf2x16(hw1.z);
        e1 = vec3(h0.x, h0.y, h1.x);
        e2 = vec3(h1.y, h2.x, h2.y);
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
        return d;
    float inv_f = inversesqrt(f2);
    float mag_f = f2 * inv_f;
    d.normal = facing * inv_f;
    d.area = is_quad ? mag_f : (0.5 * mag_f);
    if (is_quad)
    {
        d.y = p0 + e1 * u_uv.x + e2 * u_uv.y;
    }
    else
    {
        float s = sqrt(u_uv.x);
        d.y = p0 + e1 * (s * (1.0 - u_uv.y)) + e2 * (s * u_uv.y);
    }
    vec3 col;
    if (use_hot_tri)
        col = wf_unpack_rgb9e5(col_pk);
    else
    {
        uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
        col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
    }
    float col_lum = wf_luminance(col);
    if (!(col_lum > 0.0))
        return d;
    d.col = col;
    d.col_lum = col_lum;
    d.state = 1u;
    return d;
}

bool di_eval_decoded_lamp_shaded(PtVertex v, DiBrdfCtx ctx, DiDecodedLamp lamp,
    out WfUnifiedEval ev, out vec3 diff_share, out vec3 spec_brdf)
{
    ev = wf_unified_eval_zero();
    diff_share = vec3(0.0);
    spec_brdf = vec3(0.0);
    vec3 to = lamp.y - v.p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-12) || dot(v.face, to) <= 0.0 || dot(lamp.normal, -to) <= 0.0)
        return false;
    float inv_d = inversesqrt(d2);
    vec3 l = to * inv_d;
    float emitting = dot(lamp.normal, -l);
    float fl = dot(v.face, l);
    if (emitting <= 0.0 || fl <= 0.0)
        return false;
    float nl = max(dot(v.n, l), 0.0);
    float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
    if (lit <= 0.0)
        return false;
    float area_scale = max(lamp.area, 1.0e-12);
    float d2_eff = max(d2, max(0.01, lamp.area * (1.0 / LT2_BAKE_PI)));
    float inv_pi_d2 = 1.0 / (LT2_BAKE_PI * d2_eff);
    float geom = emitting * lit * area_scale * inv_pi_d2;
    vec3 e = lamp.col * geom;
    float t;
    if (ctx.is_matte)
    {
        diff_share = vec3(1.0);
        spec_brdf = vec3(0.0);
        t = lamp.col_lum * geom;
    }
    else
    {
        di_brdf_eval_static(v, ctx, l, nl, lit, false, diff_share, spec_brdf);
        t = wf_luminance(e * (diff_share + spec_brdf));
    }
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;
    ev.e = e;
    ev.y_or_dir = wf_offset(lamp.y, lamp.normal);
    ev.target = t;
    ev.bound = lamp.col_lum * min(1.0, lamp.area * inv_pi_d2);
    ev.flags = (!pt_mirror(v) ? WF_UEV_FLAG_ALLOW_SPEC : 0u);
    return true;
}

float di_eval_decoded_lamp_target_nbr(PtVertex vq, DiBrdfCtx ctx_base, bool same_rough,
    DiDecodedLamp lamp)
{
    vec3 to = lamp.y - vq.p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-12) || dot(vq.face, to) <= 0.0 || dot(lamp.normal, -to) <= 0.0)
        return 0.0;
    float inv_d = inversesqrt(d2);
    vec3 l = to * inv_d;
    float emitting = dot(lamp.normal, -l);
    float fl = dot(vq.face, l);
    if (emitting <= 0.0 || fl <= 0.0)
        return 0.0;
    float nl = max(dot(vq.n, l), 0.0);
    float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
    if (lit <= 0.0)
        return 0.0;
    float area_scale = max(lamp.area, 1.0e-12);
    float d2_eff = max(d2, max(0.01, lamp.area * (1.0 / LT2_BAKE_PI)));
    float geom = emitting * lit * area_scale / (LT2_BAKE_PI * d2_eff);
    if (ctx_base.is_matte)
        return lamp.col_lum * geom;
    DiBrdfCtx ctx_q;
    if (same_rough)
    {
        ctx_q = ctx_base;
        float nv_q = max(dot(vq.n, vq.v), 0.0);
        if (nv_q > 0.0)
        {
            ctx_q.nv_eff = max(nv_q, 0.05);
            ctx_q.sv = pt_smith(ctx_q.nv_eff, ctx_q.alpha2);
            ctx_q.allow_still_spec = true;
            ctx_q.allow_area_spec = ctx_q.area_spec_scale > 0.0;
        }
        else
        {
            ctx_q.allow_still_spec = false;
            ctx_q.allow_area_spec = false;
        }
    }
    else
    {
        ctx_q = di_brdf_ctx_init(vq);
    }
    vec3 diff_s, spec_b;
    di_brdf_eval_static(vq, ctx_q, l, nl, lit, false, diff_s, spec_b);
    float t = geom * wf_luminance(lamp.col * (diff_s + spec_b));
    return (t > 0.0 && !isnan(t) && !isinf(t)) ? t : 0.0;
}

// Lean static-lamp shaded evaluator with hoisted hot_ok, early col_pk/horizon culling BEFORE
// cross(e1, e2), and hoisted DiBrdfCtx (replaces wf_unified_eval_static_shaded in spatial+shade).
bool di_eval_static_shaded_ctx(PtVertex v, DiBrdfCtx ctx, uint k, uint lamp_count, vec2 u_uv,
    bool hot_ok, out WfUnifiedEval ev, out vec3 diff_share, out vec3 spec_brdf)
{
    ev = wf_unified_eval_zero();
    diff_share = vec3(0.0);
    spec_brdf = vec3(0.0);
    if (k >= lamp_count)
        return false;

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

    if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
    {
        bool use_hot_tri = hot_ok && ((kind & LT2_HOT_LAMP_FALLBACK_BIT) == 0u);
        vec3 e1, e2;
        uint col_pk = 0u;
        if (use_hot_tri)
        {
            uvec4 hw1 = wf_hot_lamp_uvec4(hat + 4u);
            col_pk = hw1.w;
            if (col_pk == 0u && (kind & LT2_BAKE_LAMP_ANIMATED) == 0u)
                return false;
            vec2 h0 = unpackHalf2x16(hw1.x);
            vec2 h1 = unpackHalf2x16(hw1.y);
            vec2 h2 = unpackHalf2x16(hw1.z);
            e1 = vec3(h0.x, h0.y, h1.x);
            e2 = vec3(h1.y, h2.x, h2.y);
        }
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            e1 = vec3(wf_lamp_float(at + 4u), wf_lamp_float(at + 5u), wf_lamp_float(at + 6u));
            e2 = vec3(wf_lamp_float(at + 8u), wf_lamp_float(at + 9u), wf_lamp_float(at + 10u));
        }
        float b1_tri = 0.0, b2_tri = 0.0;
        vec3 y;
        if (is_quad)
        {
            y = p0 + e1 * u_uv.x + e2 * u_uv.y;
        }
        else
        {
            float s = sqrt(u_uv.x);
            b1_tri = s * (1.0 - u_uv.y);
            b2_tri = s * u_uv.y;
            y = p0 + e1 * b1_tri + e2 * b2_tri;
        }
        vec3 to = y - v.p;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-12) || dot(v.face, to) <= 0.0)
            return false;

        vec3 facing = cross(e1, e2);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24))
            return false;
        float inv_f = inversesqrt(f2);
        float mag_f = f2 * inv_f;
        vec3 rel = v.p - p0;
        if (dot(facing, rel) < -1.0e-5 * mag_f)
            return false;
        float area = is_quad ? mag_f : (0.5 * mag_f);
        float fixture_fade = 1.0;
        if (base_kind == LT2_BAKE_LAMP_FIXTURE)
        {
            float b1 = dot(cross(rel, e2), facing) / f2;
            float b2 = dot(cross(e1, rel), facing) / f2;
            if (b1 >= 0.0 && b2 >= 0.0 && (is_quad ? (b1 <= 1.0 && b2 <= 1.0) : (b1 + b2 <= 1.0)))
                return false;
            float d_back = dot(rel, facing) * inv_f;
            float max_back = lift + 0.06;
            if (d_back >= max_back)
                return false;
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
                return false;
        }
        vec3 l = to * inversesqrt(d2);
        vec3 normal = facing * inv_f;
        float emitting = dot(normal, -l), fl = dot(v.face, l);
        if (emitting <= 0.0 || fl <= 0.0)
            return false;
        float nl = max(dot(v.n, l), 0.0);
        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
        if (lit <= 0.0)
            return false;
        vec3 col;
        if (use_hot_tri)
            col = wf_unpack_rgb9e5(col_pk);
        else
        {
            uint at = LT2_BAKE_LAMPS_AT + (k << 4u);
            col = vec3(wf_lamp_float(at + 12u), wf_lamp_float(at + 13u), wf_lamp_float(at + 14u));
        }
        if ((kind & LT2_BAKE_LAMP_ANIMATED) != 0u)
            col = pt_wf_lamp_animated_radiance(kind_word, b1_tri, b2_tri, col);
        float col_lum = wf_luminance(col);
        if (!(col_lum > 0.0))
            return false;
        float area_scale = max(area, 1.0e-12);
        float d2_eff = max(d2, max(0.01, area * (1.0 / LT2_BAKE_PI)));
        float inv_pi_d2 = 1.0 / (LT2_BAKE_PI * d2_eff);
        float geom = fixture_fade * emitting * lit * area_scale * inv_pi_d2;
        vec3 e = col * geom;
        float t;
        if (ctx.is_matte)
        {
            diff_share = vec3(1.0);
            spec_brdf = vec3(0.0);
            t = col_lum * geom;
        }
        else
        {
            di_brdf_eval_static(v, ctx, l, nl, lit, false, diff_share, spec_brdf);
            t = wf_luminance(e * (diff_share + spec_brdf));
        }
        if (!(t > 0.0) || isnan(t) || isinf(t))
            return false;
        ev.e = e;
        ev.y_or_dir = wf_offset(y, normal);
        ev.target = t;
        ev.bound = col_lum * fixture_fade * min(1.0, area * inv_pi_d2);
        ev.flags = (!pt_mirror(v) ? WF_UEV_FLAG_ALLOW_SPEC : 0u);
        return true;
    }

    uint index = hot_ok
        ? lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[hat + 4u]
        : wf_lamp_word(LT2_BAKE_LAMPS_AT + (k << 4u) + 4u);
    if (index >= lt2_still_count())
        return false;
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    vec3 y = lt2_light_point(light, more, light.position.xyz, v.p, u_uv);
    vec3 to = y - v.p;
    float d2 = dot(to, to);
    if (!(d2 > 1.0e-8) || dot(v.face, to) <= 0.0)
        return false;
    vec3 f = lt2_light_unshadowed(light, more, y, v.p, v.n, v.n);
    float f_lum = wf_luminance(f);
    if (!(f_lum > 0.0))
        return false;
    float t;
    if (ctx.is_matte)
    {
        diff_share = vec3(1.0);
        spec_brdf = vec3(0.0);
        t = f_lum;
    }
    else
    {
        vec3 l_dir = to * inversesqrt(d2);
        di_brdf_eval_static(v, ctx, l_dir, max(dot(v.n, l_dir), 0.0), 1.0, true, diff_share, spec_brdf);
        t = wf_luminance(f * (diff_share + spec_brdf));
    }
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;
    ev.e = f;
    ev.y_or_dir = y;
    ev.target = t;
    ev.bound = wf_luminance(light.colour.rgb) / max(d2, max(light.extent.x * light.extent.x, LT2_BAKE_LAMP_NEAREST2));
    ev.flags = WF_UEV_FLAG_ALLOW_SPEC | WF_UEV_FLAG_STILL_LAMP;
    return true;
}
#endif // WF_NEED_UNIFIED_DI && WF_NEED_LAMPS

#endif // LT2_PT_WF_DI_HELPERS_GLSL

#if defined(WF_NEED_SER_DI_EMIT) && !defined(LT2_PT_WF_DI_HELPERS_SER_EMIT)
#define LT2_PT_WF_DI_HELPERS_SER_EMIT

#ifndef PT_DI_PRIM_RAD_ALWAYS
#define PT_DI_PRIM_RAD_ALWAYS false
#endif

// Wave 22B: Unified DI-visibility emission supporting both Hardware SER (ser_di_unified=true,
// HALO_PT_SER_DI_UNIFIED=1) and standalone lt2_pt_wf_di_vis.comp (ser_di_unified=false).
// Identical energy-conserving shading, ReGIR feedback, and inline matte-sun packing to
// di_emit_decoupled_vis(), plus:
//   1. When ser_di_unified: writes 4-word job headers (origin.xyz, px_meta) into
//      WF_BUF_HITS[0 .. 4*max_jobs-1] and per-ray records into WF_BUF_HITS[4*max_jobs + (ray_base+i)*6]
//      so WF_BUF_RESULTS remains 100% exclusive to bounce SER (zero cross-SM race, zero extra VRAM),
//      and updates WF_BUF_COUNTS[281] = max(total_rays, total_vis_jobs) instead of wf_indirect_update(276u).
//   2. Specialized matte outdoor single-sun fast path avoids pt_diffuse_share / pt_specular
//      and foliage branching on sunlit terrain/cliff/sand pixels (helps both NVIDIA and AMD).
void di_emit_decoupled_vis_v2(PtVertex v, vec3 origin, ivec2 pixel, ivec2 di_px, uvec2 swz_wg,
    uint count, uint chosen_cls, uint chosen_idx, uint chosen_u_pack, int chosen_src,
    float W_final, float static_di_est, uint M_out, uint di_hist_M, bool own_verified_clear,
    bool empty_cell, bool spec_has_sun, bool spec_prim_rad, bool spec_has_changing,
    bool ser_di_unified, out bool transient)
{
    transient = false;
    vec3 diffuse = vec3(0.0), specular = vec3(0.0);
    bool need_di_eval = chosen_src >= 0 && chosen_cls == WF_DI_CLASS_STATIC &&
        W_final > 0.0 && !isinf(W_final) && !isnan(W_final);
    bool di_skip_ray = (WF_DI_RETRACE == 0 && chosen_src == 0 && own_verified_clear);
    bool has_di_ray = false;

    uint sun_slots = 0u;
    float sun_lift_delta = 0.0;
    float back_lift_delta = 0.0;
    if (spec_has_sun)
    {
        int sun_count = lt2_sun_count();
        uint prev_vis = 272u + ((own.seed.x ^ 1u) & 1u) * 2u;
        bool indoor_cull_sun = (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
            pass.size.w == 0 && pass.history.x > 0.0 &&
            lt2_buffers[WF_BUF_COUNTS].words[prev_vis] == 0u &&
            lt2_buffers[WF_BUF_COUNTS].words[prev_vis + 1u] == 0u &&
            ((((swz_wg.x & 3u) + ((swz_wg.y & 1u) << 2u) + own.seed.x) & 7u) != 0u);
        if (sun_count > 0 && !indoor_cull_sun)
        {
            bool any_sun_facing = false;
            for (int s = 0; s < sun_count; ++s)
            {
                vec3 sax = normalize(lt2_sun(s).axis.xyz);
                if (dot(v.face, sax) > -0.15 || v.foliage)
                {
                    any_sun_facing = true;
                    break;
                }
            }
            if (any_sun_facing)
            {
                sun_slots = uint(min(sun_count, 2));
                float prim_lift = dot(origin - v.p, v.face);
                float cam_dist = length(pass.camera[0].xyz - v.p);
                float front_lift = lt2_first_person(v.owner)
                    ? prim_lift
                    : (prim_lift + min(v.owner == 0u ? (0.0005 + 1.0e-4 * cam_dist) : 0.002, 0.004));
                sun_lift_delta = max(front_lift - prim_lift, 0.0);
                float back_lift = (v.foliage && v.owner == 0u)
                    ? min(wf_lift(v.p), 0.0009 + 2.5e-5 * cam_dist)
                    : wf_lift(v.p);
                back_lift_delta = -back_lift - prim_lift;
            }
        }
    }

    uint my_flashlight = 0xffffffffu;
    uvec3 chg_range_ex = uvec3(0u);
    uint chg_alloc = 0u;
    if (spec_has_changing)
    {
        chg_range_ex = lt2_lights_at_ex(v.p);
        if (chg_range_ex.y > 0u)
        {
            my_flashlight = lt2_changing_flashlight(chg_range_ex.xy);
            uint fl_cnt = (my_flashlight != 0xffffffffu) ? 1u : 0u;
            chg_alloc = lt2_first_person(v.owner)
                ? min(min(chg_range_ex.y, 3u) + fl_cnt, 4u)
                : (1u + fl_cnt);
        }
    }

    bool prim_rad = PT_DI_PRIM_RAD_ALWAYS || (spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u);
    uint max_vis_jobs = own.wf.z >> 1u;
    uint hdr_words = ser_di_unified ? wf_ser_di_hdr_words(max_vis_jobs) : 0u;
    uint di_vis_ray_cap_raw = ((own.wf.w & 0x80000000u) == 0u && own.wf.w > 0u) ? own.wf.w : own.wf.z;
    uint di_vis_ray_cap = ser_di_unified ? wf_ser_di_ray_cap(di_vis_ray_cap_raw, max_vis_jobs) : di_vis_ray_cap_raw;

    bool need_di_cand = need_di_eval && !di_skip_ray;
    bool di_base_carry = (need_di_eval && di_skip_ray) && (sun_slots > 0u || chg_alloc > 0u);
    bool matte_inline_only = spec_has_sun && prim_rad && !need_di_eval && chg_alloc == 0u &&
        sun_slots == 1u && !v.foliage && all(equal(max(v.f0, v.f90), vec3(0.0)));
    uint alloc_rays = matte_inline_only ? 0u :
        min((need_di_cand ? 1u : 0u) + (di_base_carry ? 1u : 0u) + sun_slots + chg_alloc, 7u);
    uint sg_rays = subgroupAdd(alloc_rays);
    uint sg_ray_off = subgroupExclusiveAdd(alloc_rays);
    uint sg_ray_base = 0u;
    if (subgroupElect() && sg_rays > 0u)
        sg_ray_base = atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[280], sg_rays);
    sg_ray_base = subgroupBroadcastFirst(sg_ray_base);
    uint my_ray_base = sg_ray_base + sg_ray_off;

    // 0. Changing lights & flashlight (single lexical wf_unified_eval_changing() call;
    //    writes directly into WF_BUF_HITS ahead of Static DI + Sun so zero changing-light
    //    VGPRs stay live across Static DI or Sun shading).
    uint n_chg = 0u;
    bool has_instant_chg = false;
    if (spec_has_changing && chg_range_ex.y > 0u)
    {
        bool first_person = lt2_first_person(v.owner);
        bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
        bool use_vose = !first_person && playable &&
            (chg_range_ex.y > 6u || ((chg_range_ex.z & 0x80000000u) != 0u && chg_range_ex.y > 4u));
        uint base_count = first_person
            ? min(chg_range_ex.y, 3u)
            : (use_vose ? (v.roughness >= 0.35 ? 2u : 3u) : chg_range_ex.y);
        bool has_fl = (my_flashlight != 0xffffffffu);
        uint total_iters = base_count + (has_fl ? 1u : 0u);
        float inv_vose_n = use_vose ? (1.0 / float(base_count)) : 1.0;
        float u_pick = !first_person ? wf_blue_scalar(pixel, 2u) : 0.0;
        float u_alias0 = use_vose ? wf_blue_scalar(pixel, 3u) : 0.0;
        uint h_chg = use_vose ? pcg4d(uvec4(uvec2(pixel), own.seed.x, 0x43484752u)).x : 0u;

        uint ris_row = 0xffffffffu;
        float ris_target = 0.0;
        float ris_total = 0.0;
        vec3 ris_q = vec3(0.0);
        float ris_reach_in = 0.0;
        uint ris_flags = 0u;
        vec3 ris_d = vec3(0.0);
        vec3 ris_s = vec3(0.0);

        uint di_slot_off = need_di_cand ? 1u : 0u;
        uint chg_base = my_ray_base + di_slot_off;
        uint chg_max_slot = alloc_rays > di_slot_off ? min(chg_alloc, alloc_rays - di_slot_off) : 0u;

        for (uint i = 0u; i < total_iters; ++i)
        {
            bool is_fl = has_fl && (i == base_count);
            uint row;
            float inv_pdf = 1.0;
            if (is_fl)
            {
                row = my_flashlight;
            }
            else if (use_vose)
            {
                uint r_hi = uint(fract(u_alias0 + float(i) * inv_vose_n) * 65536.0) & 0xFFFFu;
                uint r_lo = wf_next(h_chg) & 0xFFFFu;
                float prob = 0.0;
                row = lt2_sample_changing_fast(chg_range_ex, (r_hi << 16u) | r_lo, prob);
                if (row == 0xffffffffu || !(prob > 0.0))
                    continue;
                inv_pdf = inv_vose_n / prob;
            }
            else
            {
                row = lt2_light_row(chg_range_ex.x + i);
            }

            WfUnifiedEval light;
            vec3 cd, cs;
            if (!wf_unified_eval_changing(v, row, is_fl ? 0xffffffffu : my_flashlight,
                    wf_sample_pair(pixel, row + 256u), light, cd, cs))
                continue;
            if (v.foliage)
            {
                cd *= (1.0 - clamp(v.foliage_trans, 0.0, 0.50));
                if (!first_person && !is_fl)
                {
                    light.target = wf_luminance(cd + cs);
                    if (!(light.target > 0.0))
                        continue;
                }
            }
            if (!is_fl)
                transient = transient || (light.flags & WF_UEV_FLAG_TRANSIENT) != 0u;

            if (!first_person && !is_fl)
            {
                float w = light.target * inv_pdf;
                if (use_vose)
                {
                    float chg_bound = max(wf_luminance(cd + cs), 0.1);
                    w = min(w, 24.0 * chg_bound);
                }
                if (w > 0.0 && !isinf(w) && !isnan(w) && wf_di_offer_stbn(w, u_pick, ris_total))
                {
                    ris_row = row;
                    ris_target = light.target;
                    ris_q = light.y_or_dir;
                    ris_reach_in = light.reach;
                    ris_flags = light.flags;
                    ris_d = cd;
                    ris_s = cs;
                }
            }
            else
            {
                if (is_fl)
                {
                    if (any(isnan(cd)) || any(isinf(cd))) cd = vec3(0.0);
                    if (any(isnan(cs)) || any(isinf(cs))) cs = vec3(0.0);
                    cd = max(cd, vec3(0.0));
                    cs = max(cs, vec3(0.0));
                }
                else
                {
                    di_soft_cap_chg(cd, cs);
                }
                vec3 to = light.y_or_dir - origin;
                float d = length(to);
                if (d > 0.0)
                {
                    float reach = light.reach < 0.0 ? d : (d - light.reach);
                    if (!(reach > 0.0))
                    {
                        diffuse += cd;
                        specular += cs;
                        has_instant_chg = true;
                    }
                    else if ((chg_base + n_chg < di_vis_ray_cap) && n_chg < chg_max_slot)
                    {
                        uint hb = hdr_words + (chg_base + n_chg) * 6u;
                        bool fp_self = (light.flags & WF_UEV_FLAG_FP_SELF) != 0u;
                        lt2_buffers[WF_BUF_HITS].words[hb + 0u] = packSnorm2x16(wf_oct_encode(to / d));
                        lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(reach);
                        lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(cd);
                        lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(cs);
                        lt2_buffers[WF_BUF_HITS].words[hb + 4u] = (row & 0xFFFFu) | ((v.owner & 0xFFFFu) << 16u);
                        lt2_buffers[WF_BUF_HITS].words[hb + 5u] = (is_fl ? 3u : 2u) | (fp_self ? 4u : 0u);
                        n_chg++;
                    }
                }
            }
        }

        if (!first_person && ris_target > 0.0 && ris_total > 0.0 && ris_row != 0xffffffffu)
        {
            if (playable)
            {
                float di_ref_est = static_di_est;
                if (spec_has_sun && sun_slots > 0u)
                {
                    Lt2Light sun0 = lt2_sun(0);
                    vec3 sun_axis = normalize(sun0.axis.xyz);
                    if (dot(v.face, sun_axis) > 0.0)
                        di_ref_est += wf_luminance(sun0.colour.rgb) * max(dot(v.n, sun_axis), 0.0) * 0.5;
                }
                float rr_scale = (v.owner == 0u && di_hist_M >= 8u && !transient) ? 0.35 : 0.20;
                float rr_ref = max(rr_scale * di_ref_est, (v.owner == 0u && !transient) ? 0.025 : 0.015);
                if (ris_total < rr_ref)
                {
                    float p_floor = (v.owner == 0u && !transient) ? 0.08 : 0.25;
                    float p_keep = clamp(ris_total / rr_ref, p_floor, 1.0);
                    if (wf_blue_scalar(pixel, 5u) < p_keep)
                        ris_total /= p_keep;
                    else
                        ris_row = 0xffffffffu;
                }
            }
            if (ris_row != 0xffffffffu)
            {
                vec3 cd = (ris_d / ris_target) * ris_total;
                vec3 cs = (ris_s / ris_target) * ris_total;
                di_soft_cap_chg(cd, cs);
                vec3 to = ris_q - origin;
                float d = length(to);
                if (d > 0.0)
                {
                    float reach = ris_reach_in < 0.0 ? d : (d - ris_reach_in);
                    if (!(reach > 0.0))
                    {
                        diffuse += cd;
                        specular += cs;
                        has_instant_chg = true;
                    }
                    else if ((chg_base + n_chg < di_vis_ray_cap) && n_chg < chg_max_slot)
                    {
                        uint hb = hdr_words + (chg_base + n_chg) * 6u;
                        bool fp_self = (ris_flags & WF_UEV_FLAG_FP_SELF) != 0u;
                        lt2_buffers[WF_BUF_HITS].words[hb + 0u] = packSnorm2x16(wf_oct_encode(to / d));
                        lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(reach);
                        lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(cd);
                        lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(cs);
                        lt2_buffers[WF_BUF_HITS].words[hb + 4u] = (ris_row & 0xFFFFu) | ((v.owner & 0xFFFFu) << 16u);
                        lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 2u | (fp_self ? 4u : 0u);
                        n_chg++;
                    }
                }
            }
        }
    }

    bool inline_sun_job = false;
    bool cached_glossy_sun = false;
    uint sun0_dir_pk = 0u, sun0_sd_pk = 0u, sun0_ss_pk = 0u;
    float sun0_vtmax = 0.0;
    bool sun0_front = true;
    vec3 inline_sun_orig = origin;
    if (spec_has_sun && prim_rad && !need_di_eval && !has_instant_chg && n_chg == 0u && sun_slots == 1u)
    {
        if (!v.foliage && all(equal(max(v.f0, v.f90), vec3(0.0))))
        {
            Lt2Light sun = lt2_sun(0);
            vec3 sun_axis = normalize(sun.axis.xyz);
            vec3 l_raw = lt2_sun_direction_from(0, sun, wf_sample_pair(pixel, 3u));
            float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
            float disk_w = smoothstep(0.02, 0.22, grazing_sun);
            vec3 l_dir = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
            float nl = dot(v.n, l_dir);
            float fl = dot(v.face, l_dir);
            float vtmax = lt2_sun_reach(sun);
            if (nl > 0.0 && fl > 0.0 && vtmax > 0.0)
            {
                float cloud_sun_t = di_cloud_sun_transmittance(v.p, sun_axis);
                float eon = pt_eon_factor(v.n, v.v, l_dir, pt_eon_roughness(v.roughness));
                uint sd_pk = wf_pack_rgb9e5(max(sun.colour.rgb * (cloud_sun_t * nl * eon), vec3(0.0)));
                if (sd_pk != 0u)
                {
                    sun0_dir_pk = packSnorm2x16(wf_oct_encode(l_dir));
                    sun0_sd_pk = sd_pk;
                    inline_sun_job = true;
                    inline_sun_orig = origin + v.face * sun_lift_delta;
                }
            }
            sun_slots = 0u;
        }
        else if (di_eval_sun_ray(v, pixel, 0u, sun0_dir_pk, sun0_vtmax, sun0_sd_pk, sun0_ss_pk, sun0_front))
        {
            if (sun0_ss_pk == 0u)
            {
                inline_sun_job = true;
                inline_sun_orig = origin + v.face * (sun0_front ? sun_lift_delta : back_lift_delta);
                sun_slots = 0u;
            }
            else
            {
                cached_glossy_sun = true;
            }
        }
        else
        {
            sun_slots = 0u;
        }
    }

    uint n_vis = need_di_cand ? 0u : n_chg;

    // 1. Persistent ReSTIR DI winner
    if (need_di_eval)
    {
        WfUnifiedEval ev;
        vec3 diff_share, spec_brdf;
        if (wf_unified_eval_static_shaded(v, chosen_idx, count,
                unpackUnorm2x16(chosen_u_pack), ev, diff_share, spec_brdf))
        {
            if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && ev.target > 0.0)
                W_final = min(W_final, min(4.0 * ev.bound, 16.0) / max(ev.target, 1.0e-6));
            vec3 light_e = ev.e * W_final;
            float fol_r_share = v.foliage ? (1.0 - clamp(v.foliage_trans, 0.0, 0.50)) : 1.0;
            vec3 ld = light_e * diff_share * fol_r_share;
            vec3 ls = light_e * spec_brdf;
            if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.06)
            {
                float spec_cap;
                if (lt2_first_person(v.owner))
                {
                    spec_cap = clamp(2.0 * ev.bound, 0.08, 1.5);
                }
                else
                {
                    float ld_lum = wf_luminance(ld);
                    float rough_t = smoothstep(0.08, 0.30, v.roughness);
                    float graze_t = 1.0 - smoothstep(0.08, 0.32, max(dot(v.n, v.v), 0.0));
                    float graze_scale = mix(1.0, 0.62, graze_t * smoothstep(0.06, 0.16, v.roughness));
                    float ctx_cap = mix(2.0, 1.2, rough_t) * max(ev.bound, ld_lum * 2.2) * graze_scale;
                    spec_cap = clamp(ctx_cap, 0.05, mix(2.2, 1.25, rough_t) * graze_scale);
                }
                float ls_lum = wf_luminance(ls);
                if (ls_lum > spec_cap)
                    ls *= spec_cap / ls_lum;
            }
            if (di_skip_ray)
            {
                uvec2 packed_curr = wf_di_pack_rg32(chosen_cls, chosen_idx, chosen_u_pack,
                    W_final, ev.target, M_out, true, false);
                imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(packed_curr, 0u, 0u));
                if ((own.seed.w & (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS)) ==
                    (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS) &&
                    ((uint(pixel.x) + uint(pixel.y) * 3u + own.seed.x) & 7u) == 0u)
                {
                    uint lamp_count = lt2_buffers[WF_BUF_LAMP_GRID].words[1u];
                    if (lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
                        lt2_buffers[WF_BUF_LAMP_GRID].words[5u] != 0u &&
                        chosen_idx < lamp_count)
                    {
                        bool cell_ok;
                        uint cid = wf_regir_cell_id(origin, v.face, cell_ok);
                        if (cell_ok)
                        {
                            uint sid = wf_lamp_bvh_subtree(chosen_idx);
                            uint word_off = sid >> 5u;
                            uint bit = 1u << (sid & 31u);
                            uint vidx = cid * 4u + word_off;
                            if ((lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx] & bit) == 0u)
                                atomicOr(lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx], bit);
                        }
                    }
                }
                if (!any(isnan(ld)) && !any(isinf(ld)))
                    diffuse += max(ld, vec3(0.0));
                if (!any(isnan(ls)) && !any(isinf(ls)))
                    specular += max(ls, vec3(0.0));
            }
            else
            {
                vec3 to = ev.y_or_dir - origin;
                float d = length(to);
                if (d > 0.0 && (my_ray_base < di_vis_ray_cap) && (0u < alloc_rays))
                {
                    uvec2 packed_curr = wf_di_pack_rg32(chosen_cls, chosen_idx, chosen_u_pack,
                        W_final, ev.target, M_out, true, false);
                    uint hb = hdr_words + my_ray_base * 6u;
                    lt2_buffers[WF_BUF_HITS].words[hb + 0u] = packSnorm2x16(wf_oct_encode(to / d));
                    lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(d);
                    lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(max(ld, vec3(0.0)));
                    lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(max(ls, vec3(0.0)));
                    lt2_buffers[WF_BUF_HITS].words[hb + 4u] = packed_curr.x;
                    lt2_buffers[WF_BUF_HITS].words[hb + 5u] = packed_curr.y;
                    n_vis = 1u + n_chg;
                    has_di_ray = true;
                }
                else
                {
                    imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
                }
            }
        }
        else
        {
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
        }
        if (need_di_cand && !has_di_ray && n_chg > 0u && (my_ray_base < di_vis_ray_cap) && (0u < alloc_rays))
        {
            uint hb = hdr_words + my_ray_base * 6u;
            lt2_buffers[WF_BUF_HITS].words[hb + 0u] = 0u;
            lt2_buffers[WF_BUF_HITS].words[hb + 1u] = 0u;
            lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(max(diffuse, vec3(0.0)));
            lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(max(specular, vec3(0.0)));
            lt2_buffers[WF_BUF_HITS].words[hb + 4u] = 0u;
            lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 0u;
            diffuse = vec3(0.0);
            specular = vec3(0.0);
            n_vis = 1u + n_chg;
        }
    }
    else
    {
        if (empty_cell)
        {
            uint m_keep = clamp(max(M_out, 1u), 1u, 16u);
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px,
                uvec4(WF_DI_PACK_NONE, ((m_keep & 0x1Fu) << 25u) | WF_DI_PACK_EMPTY_CELL, 0u, 0u));
        }
        else
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
    }

    // 2. Direct sun shadow rays
    if (spec_has_sun && sun_slots > 0u)
    {
        if (cached_glossy_sun)
        {
            if ((my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
            {
                uint hb = hdr_words + (my_ray_base + n_vis) * 6u;
                lt2_buffers[WF_BUF_HITS].words[hb + 0u] = sun0_dir_pk;
                lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(sun0_vtmax);
                lt2_buffers[WF_BUF_HITS].words[hb + 2u] = sun0_sd_pk;
                lt2_buffers[WF_BUF_HITS].words[hb + 3u] = sun0_ss_pk;
                lt2_buffers[WF_BUF_HITS].words[hb + 4u] = floatBitsToUint(sun0_front ? sun_lift_delta : back_lift_delta);
                lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 1u;
                n_vis++;
            }
        }
        else
        {
            for (uint s = 0u; s < sun_slots; ++s)
            {
                uint s_dir_pk, s_sd_pk, s_ss_pk;
                float s_vtmax;
                bool s_front;
                if (!di_eval_sun_ray(v, pixel, s, s_dir_pk, s_vtmax, s_sd_pk, s_ss_pk, s_front))
                    continue;
                if ((my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
                {
                    uint hb = hdr_words + (my_ray_base + n_vis) * 6u;
                    lt2_buffers[WF_BUF_HITS].words[hb + 0u] = s_dir_pk;
                    lt2_buffers[WF_BUF_HITS].words[hb + 1u] = floatBitsToUint(s_vtmax);
                    lt2_buffers[WF_BUF_HITS].words[hb + 2u] = s_sd_pk;
                    lt2_buffers[WF_BUF_HITS].words[hb + 3u] = s_ss_pk;
                    lt2_buffers[WF_BUF_HITS].words[hb + 4u] = floatBitsToUint(s_front ? sun_lift_delta : back_lift_delta);
                    lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 1u;
                    n_vis++;
                }
            }
        }
    }

    // Carry already-verified base radiance when sun/changing rays are queued so SER Phase 0 does 1 store.
    if (n_vis > 0u && any(greaterThan(diffuse + specular, vec3(0.0))) &&
        (my_ray_base + n_vis < di_vis_ray_cap) && n_vis < alloc_rays)
    {
        uint hb = hdr_words + (my_ray_base + n_vis) * 6u;
        lt2_buffers[WF_BUF_HITS].words[hb + 0u] = 0u;
        lt2_buffers[WF_BUF_HITS].words[hb + 1u] = 0u;
        lt2_buffers[WF_BUF_HITS].words[hb + 2u] = wf_pack_rgb9e5(max(diffuse, vec3(0.0)));
        lt2_buffers[WF_BUF_HITS].words[hb + 3u] = wf_pack_rgb9e5(max(specular, vec3(0.0)));
        lt2_buffers[WF_BUF_HITS].words[hb + 4u] = 0u;
        lt2_buffers[WF_BUF_HITS].words[hb + 5u] = 0u;
        n_vis++;
    }

    bool emit_vis_job = inline_sun_job || (n_vis > 0u);
    uvec4 vis_ballot = subgroupBallot(emit_vis_job);
    uint sg_jobs = subgroupBallotBitCount(vis_ballot);
    uint sg_job_base = 0u;
    if (subgroupElect() && sg_jobs > 0u)
    {
        sg_job_base = atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[279], sg_jobs);
        uint job_end = min(sg_job_base + sg_jobs, max_vis_jobs);
        if (ser_di_unified)
        {
            if (job_end > 0u)
                atomicMax(lt2_buffers[WF_BUF_COUNTS].words[281], job_end);
        }
        else
        {
            wf_indirect_update(276u, sg_job_base, job_end);
        }
    }
    sg_job_base = subgroupBroadcastFirst(sg_job_base);
    if (emit_vis_job)
    {
        uint job_id = sg_job_base + subgroupBallotExclusiveBitCount(vis_ballot);
        if (job_id < max_vis_jobs)
        {
            uint hbase = job_id * 4u;
            uint mbase = job_id * 2u;
            bool fp_px = lt2_first_person(v.owner);
            ivec2 out_px = prim_rad ? di_px : pixel;
            vec3 job_orig = inline_sun_job ? inline_sun_orig : origin;
            uint px_meta = inline_sun_job
                ? ((uint(out_px.x) & 0x1FFFu) | ((uint(out_px.y) & 0x1FFFu) << 13u) |
                    (fp_px ? (1u << 26u) : 0u) | (1u << 27u))
                : ((uint(out_px.x) & 0x1FFFu) | ((uint(out_px.y) & 0x1FFFu) << 13u) |
                    (fp_px ? (1u << 26u) : 0u) | (prim_rad ? (1u << 27u) : 0u) |
                    (has_di_ray ? (1u << 28u) : 0u) | ((n_vis & 0x7u) << 29u));
            if (ser_di_unified)
            {
                lt2_buffers[WF_BUF_HITS].words[hbase + 0u] = floatBitsToUint(job_orig.x);
                lt2_buffers[WF_BUF_HITS].words[hbase + 1u] = floatBitsToUint(job_orig.y);
                lt2_buffers[WF_BUF_HITS].words[hbase + 2u] = floatBitsToUint(job_orig.z);
                lt2_buffers[WF_BUF_HITS].words[hbase + 3u] = px_meta;
            }
            else
            {
                lt2_buffers[WF_BUF_RESULTS].words[hbase + 0u] = floatBitsToUint(job_orig.x);
                lt2_buffers[WF_BUF_RESULTS].words[hbase + 1u] = floatBitsToUint(job_orig.y);
                lt2_buffers[WF_BUF_RESULTS].words[hbase + 2u] = floatBitsToUint(job_orig.z);
                lt2_buffers[WF_BUF_RESULTS].words[hbase + 3u] = px_meta;
            }
            if (inline_sun_job)
            {
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 0u] = sun0_dir_pk;
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 1u] = sun0_sd_pk;
            }
            else
            {
                uint r_u6 = uint(clamp(v.roughness, 0.0, 1.0) * 63.0 + 0.5) & 0x3Fu;
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 0u] =
                    (my_ray_base & 0x01FFFFFFu) | (r_u6 << 25u);
                lt2_buffers[WF_BUF_MODEL_META].words[mbase + 1u] = packSnorm2x16(wf_oct_encode(v.face));
            }
        }
    }
    else
    {
        if (any(isnan(diffuse)) || any(isinf(diffuse))) diffuse = vec3(0.0);
        if (any(isnan(specular)) || any(isinf(specular))) specular = vec3(0.0);
        diffuse = max(diffuse, vec3(0.0));
        specular = max(specular, vec3(0.0));
        if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            float d_lum = wf_luminance(diffuse);
            if (d_lum > 16.0)
            {
                float d_ex = d_lum - 16.0;
                diffuse *= (16.0 + d_ex / (1.0 + d_ex * (1.0 / 16.0))) / d_lum;
            }
            float s_knee = mix(12.0, 4.0, smoothstep(0.10, 0.35, v.roughness));
            float s_lum = wf_luminance(specular);
            if (s_lum > s_knee)
            {
                float s_ex = s_lum - s_knee;
                specular *= (s_knee + s_ex / (1.0 + s_ex / s_knee)) / s_lum;
            }
        }
        if (prim_rad)
        {
            imageStore(lt2_uint_out[WF_IMG_PRIM_RAD], di_px,
                uvec4(wf_pack_rgb9e5(diffuse), wf_pack_rgb9e5(specular), 0u, 0u));
        }
        else
        {
            float s_alpha = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? v.roughness : 1.0;
            ivec2 offset = ivec2(pass.size.x, 0);
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel, vec4(diffuse, 0.0));
            imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel + offset, vec4(specular, s_alpha));
        }
    }
}

#endif // WF_NEED_SER_DI_EMIT

#if defined(WF_NEED_INLINE_DI_VIS) && defined(WF_NEED_RAY_OPS) && !defined(LT2_PT_WF_DI_HELPERS_INLINE_VIS)
#define LT2_PT_WF_DI_HELPERS_INLINE_VIS

#ifndef PT_DI_PRIM_RAD_ALWAYS
#define PT_DI_PRIM_RAD_ALWAYS false
#endif

// Wave 24B: AMD RDNA 3.5 Wave32 Inline Direct-Lighting Shadow Visibility
// (HALO_PT_AMD_INLINE_DI_VIS=1, gated by SPEC_INLINE_DI_VIS in lt2_pt_wf_di_fused_decoupled.comp).
// Traces all unverified shadow rays (ReSTIR DI static lamp winner, direct sun(s), changing lights,
// flashlight) inline via a single lexical rayQueryEXT traversal (1-hop wf_visible when !spec_has_changing,
// wf_path_visible when spec_has_changing) inside a [[dont_unroll]] loop — eliminating the entire
// WF_BUF_HITS / WF_BUF_RESULTS / WF_BUF_MODEL_META round-trip, inter-pass barrier, and standalone
// lt2_pt_wf_di_vis.comp dispatch with bit-equivalent lighting and ReGIR visibility feedback.
void di_emit_inline_vis(PtVertex v, vec3 origin, ivec2 pixel, ivec2 di_px, uvec2 swz_wg,
    uint count, uint chosen_cls, uint chosen_idx, uint chosen_u_pack, int chosen_src,
    float W_final, float static_di_est, uint M_out, uint di_hist_M, bool own_verified_clear,
    bool empty_cell, bool spec_has_sun, bool spec_prim_rad, bool spec_has_changing,
    out bool transient, out bool saw_sun)
{
    transient = false;
    saw_sun = false;
    vec3 diffuse = vec3(0.0), specular = vec3(0.0);
    vec3 chg_d = vec3(0.0), chg_s = vec3(0.0);
    vec3 fl_d = vec3(0.0), fl_s = vec3(0.0);
    bool had_chg = false;

    bool need_di_eval = chosen_src >= 0 && chosen_cls == WF_DI_CLASS_STATIC &&
        W_final > 0.0 && !isinf(W_final) && !isnan(W_final);
    bool di_skip_ray = (WF_DI_RETRACE == 0 && chosen_src == 0 && own_verified_clear);
    bool need_di_trace = false;
    uint di_dir_pk = 0u, di_ld_pk = 0u, di_ls_pk = 0u;
    float di_tmax = 0.0;
    uvec2 di_packed_curr = uvec2(0u);

    // 1. Persistent ReSTIR DI winner (verified-clear resolves immediately; unverified queues into inline loop).
    if (need_di_eval)
    {
        WfUnifiedEval ev;
        vec3 diff_share, spec_brdf;
        if (wf_unified_eval_static_shaded(v, chosen_idx, count,
                unpackUnorm2x16(chosen_u_pack), ev, diff_share, spec_brdf))
        {
            if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && ev.target > 0.0)
                W_final = min(W_final, min(4.0 * ev.bound, 16.0) / max(ev.target, 1.0e-6));
            vec3 light_e = ev.e * W_final;
            float fol_r_share = v.foliage ? (1.0 - clamp(v.foliage_trans, 0.0, 0.50)) : 1.0;
            vec3 ld = light_e * diff_share * fol_r_share;
            vec3 ls = light_e * spec_brdf;
            if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.06)
            {
                float spec_cap;
                if (lt2_first_person(v.owner))
                {
                    spec_cap = clamp(2.0 * ev.bound, 0.08, 1.5);
                }
                else
                {
                    float ld_lum = wf_luminance(ld);
                    float rough_t = smoothstep(0.08, 0.30, v.roughness);
                    float graze_t = 1.0 - smoothstep(0.08, 0.32, max(dot(v.n, v.v), 0.0));
                    float graze_scale = mix(1.0, 0.62, graze_t * smoothstep(0.06, 0.16, v.roughness));
                    float ctx_cap = mix(2.0, 1.2, rough_t) * max(ev.bound, ld_lum * 2.2) * graze_scale;
                    spec_cap = clamp(ctx_cap, 0.05, mix(2.2, 1.25, rough_t) * graze_scale);
                }
                float ls_lum = wf_luminance(ls);
                if (ls_lum > spec_cap)
                    ls *= spec_cap / ls_lum;
            }
            if (di_skip_ray)
            {
                uvec2 packed_curr = wf_di_pack_rg32(chosen_cls, chosen_idx, chosen_u_pack,
                    W_final, ev.target, M_out, true, false);
                imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(packed_curr, 0u, 0u));
                if ((own.seed.w & (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS)) ==
                    (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS) &&
                    ((uint(pixel.x) + uint(pixel.y) * 3u + own.seed.x) & 7u) == 0u)
                {
                    uint lamp_count = lt2_buffers[WF_BUF_LAMP_GRID].words[1u];
                    if (lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
                        lt2_buffers[WF_BUF_LAMP_GRID].words[5u] != 0u &&
                        chosen_idx < lamp_count)
                    {
                        bool cell_ok;
                        uint cid = wf_regir_cell_id(origin, v.face, cell_ok);
                        if (cell_ok)
                        {
                            uint sid = wf_lamp_bvh_subtree(chosen_idx);
                            uint word_off = sid >> 5u;
                            uint bit = 1u << (sid & 31u);
                            uint vidx = cid * 4u + word_off;
                            if ((lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx] & bit) == 0u)
                                atomicOr(lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx], bit);
                        }
                    }
                }
                if (!any(isnan(ld)) && !any(isinf(ld)))
                    diffuse += max(ld, vec3(0.0));
                if (!any(isnan(ls)) && !any(isinf(ls)))
                    specular += max(ls, vec3(0.0));
            }
            else
            {
                vec3 to = ev.y_or_dir - origin;
                float d = length(to);
                if (d > 0.0)
                {
                    di_packed_curr = wf_di_pack_rg32(chosen_cls, chosen_idx, chosen_u_pack,
                        W_final, ev.target, M_out, true, false);
                    di_dir_pk = packSnorm2x16(wf_oct_encode(to / d));
                    di_tmax = d;
                    di_ld_pk = wf_pack_rgb9e5(max(ld, vec3(0.0)));
                    di_ls_pk = wf_pack_rgb9e5(max(ls, vec3(0.0)));
                    need_di_trace = true;
                }
                else
                {
                    imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
                }
            }
        }
        else
        {
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
        }
    }
    else
    {
        if (empty_cell)
        {
            uint m_keep = clamp(max(M_out, 1u), 1u, 16u);
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px,
                uvec4(WF_DI_PACK_NONE, ((m_keep & 0x1Fu) << 25u) | WF_DI_PACK_EMPTY_CELL, 0u, 0u));
        }
        else
            imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
    }

    // 2. Direct sun setup
    uint sun_slots = 0u;
    float sun_lift_delta = 0.0;
    float back_lift_delta = 0.0;
    if (spec_has_sun)
    {
        int sun_count = lt2_sun_count();
        uint prev_vis = 272u + ((own.seed.x ^ 1u) & 1u) * 2u;
        bool indoor_cull_sun = (own.seed.w & WF_FLAG_PLAYABLE) != 0u &&
            pass.size.w == 0 && pass.history.x > 0.0 &&
            lt2_buffers[WF_BUF_COUNTS].words[prev_vis] == 0u &&
            lt2_buffers[WF_BUF_COUNTS].words[prev_vis + 1u] == 0u &&
            ((((swz_wg.x & 3u) + ((swz_wg.y & 1u) << 2u) + own.seed.x) & 7u) != 0u);
        if (sun_count > 0 && !indoor_cull_sun)
        {
            bool any_sun_facing = false;
            for (int s = 0; s < sun_count; ++s)
            {
                vec3 sax = normalize(lt2_sun(s).axis.xyz);
                if (dot(v.face, sax) > -0.15 || v.foliage)
                {
                    any_sun_facing = true;
                    break;
                }
            }
            if (any_sun_facing)
            {
                sun_slots = uint(min(sun_count, 2));
                float prim_lift = dot(origin - v.p, v.face);
                float cam_dist = length(pass.camera[0].xyz - v.p);
                float front_lift = lt2_first_person(v.owner)
                    ? prim_lift
                    : (prim_lift + min(v.owner == 0u ? (0.0005 + 1.0e-4 * cam_dist) : 0.002, 0.004));
                sun_lift_delta = max(front_lift - prim_lift, 0.0);
                float back_lift = (v.foliage && v.owner == 0u)
                    ? min(wf_lift(v.p), 0.0009 + 2.5e-5 * cam_dist)
                    : wf_lift(v.p);
                back_lift_delta = -back_lift - prim_lift;
            }
        }
    }

    // 3. Changing lights & flashlight selection
    uint my_flashlight = 0xffffffffu;
    uvec4 eval_rows = uvec4(0xffffffffu);
    uint eval_n = 0u, ris_slot = 4u, fl_slot = 4u;
    uvec4 ris_pack = uvec4(0u);
    bool ris_fp_self = false;
    bool has_instant_chg = false;
    if (spec_has_changing)
    {
        uvec3 chg_range_ex = lt2_lights_at_ex(v.p);
        if (chg_range_ex.y > 0u)
        {
            float di_ref_est = static_di_est;
            if (spec_has_sun && sun_slots > 0u)
            {
                Lt2Light sun0 = lt2_sun(0);
                vec3 sun_axis = normalize(sun0.axis.xyz);
                if (dot(v.face, sun_axis) > 0.0)
                    di_ref_est += wf_luminance(sun0.colour.rgb) * max(dot(v.n, sun_axis), 0.0) * 0.5;
            }
            my_flashlight = lt2_changing_flashlight(chg_range_ex.xy);
            transient = wf_changing_select(v, origin, pixel, chg_range_ex, my_flashlight, di_ref_est, di_hist_M,
                eval_rows, eval_n, ris_slot, fl_slot, ris_pack, ris_fp_self,
                diffuse, specular, has_instant_chg);
        }
    }

    // 4. Unified inline shadow-visibility loop (single lexical rayQueryEXT traversal for minimal VGPRs).
    uint n_di = need_di_trace ? 1u : 0u;
    uint n_sun = spec_has_sun ? sun_slots : 0u;
    uint n_chg = spec_has_changing ? eval_n : 0u;
    uint total_steps = n_di + n_sun + n_chg;

    if (total_steps > 0u)
    {
        wf_ray_mask = wf_path_mask_fp(lt2_first_person(v.owner));
        bool regir_vis_out = (own.seed.w & (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS)) ==
            (WF_FLAG_LAMP_GRID | PT_FLAG_REGIR_VIS);
        uint s_end = n_di + n_sun;
#ifdef LT_RQ_PROCEED_FIRST
        [[dont_unroll]]
#endif
        for (uint step = 0u; step < total_steps; ++step)
        {
            vec3 r_orig = origin;
            vec3 r_dir = vec3(0.0);
            float r_tmax = 0.0;
            vec3 r_ld = vec3(0.0);
            vec3 r_ls = vec3(0.0);
            uint r_kind = 0u; // 0=DI, 1=sun, 2=changing, 3=flashlight
            uvec3 r_skip = uvec3(0u);
            uint r_emitter = 0u;
            bool r_fp_self = false;
            bool r_trace = false;

            if (step < n_di)
            {
                r_kind = 0u;
                r_dir = lt2_unfold(unpackSnorm2x16(di_dir_pk));
                r_tmax = di_tmax;
                r_ld = wf_unpack_rgb9e5(di_ld_pk);
                r_ls = wf_unpack_rgb9e5(di_ls_pk);
                r_trace = (r_tmax > 0.0);
            }
            else if (spec_has_sun && step < s_end)
            {
                uint s = step - n_di;
                r_kind = 1u;
                if (s == 0u && !v.foliage && all(equal(max(v.f0, v.f90), vec3(0.0))))
                {
                    Lt2Light sun = lt2_sun(0);
                    vec3 sun_axis = normalize(sun.axis.xyz);
                    vec3 l_raw = lt2_sun_direction_from(0, sun, wf_sample_pair(pixel, 3u));
                    float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
                    float disk_w = smoothstep(0.02, 0.22, grazing_sun);
                    vec3 l_dir = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
                    float nl = dot(v.n, l_dir);
                    float fl = dot(v.face, l_dir);
                    float vtmax = lt2_sun_reach(sun);
                    if (nl > 0.0 && fl > 0.0 && vtmax > 0.0)
                    {
                        float cloud_sun_t = di_cloud_sun_transmittance(v.p, sun_axis);
                        float eon = pt_eon_factor(v.n, v.v, l_dir, pt_eon_roughness(v.roughness));
                        uint sd_pk = wf_pack_rgb9e5(max(sun.colour.rgb * (cloud_sun_t * nl * eon), vec3(0.0)));
                        if (sd_pk != 0u)
                        {
                            r_orig = origin + v.face * sun_lift_delta;
                            r_dir = l_dir;
                            r_tmax = vtmax;
                            r_ld = wf_unpack_rgb9e5(sd_pk);
                            r_trace = true;
                        }
                    }
                }
                else
                {
                    uint s_dir_pk, s_sd_pk, s_ss_pk;
                    float s_vtmax;
                    bool s_front;
                    if (di_eval_sun_ray(v, pixel, s, s_dir_pk, s_vtmax, s_sd_pk, s_ss_pk, s_front))
                    {
                        r_orig = origin + v.face * (s_front ? sun_lift_delta : back_lift_delta);
                        r_dir = lt2_unfold(unpackSnorm2x16(s_dir_pk));
                        r_tmax = s_vtmax;
                        r_ld = wf_unpack_rgb9e5(s_sd_pk);
                        r_ls = wf_unpack_rgb9e5(s_ss_pk);
                        r_trace = (r_tmax > 0.0);
                    }
                }
            }
            else if (spec_has_changing)
            {
                uint k = step - s_end;
                uint row = (k == 0u) ? eval_rows.x : ((k == 1u) ? eval_rows.y : ((k == 2u) ? eval_rows.z : eval_rows.w));
                bool is_fl = (k == fl_slot);
                if (k == ris_slot)
                {
                    r_kind = 2u;
                    r_dir = lt2_unfold(unpackSnorm2x16(ris_pack.x));
                    r_tmax = uintBitsToFloat(ris_pack.y);
                    r_ld = wf_unpack_rgb9e5(ris_pack.z);
                    r_ls = wf_unpack_rgb9e5(ris_pack.w);
                    r_fp_self = ris_fp_self;
                    r_trace = (r_tmax > 0.0);
                }
                else
                {
                    WfUnifiedEval light;
                    vec3 cd, cs;
                    if (wf_unified_eval_changing(v, row, is_fl ? 0xffffffffu : my_flashlight,
                            wf_sample_pair(pixel, row + 256u), light, cd, cs))
                    {
                        if (v.foliage)
                            cd *= (1.0 - clamp(v.foliage_trans, 0.0, 0.50));
                        if (!is_fl)
                            transient = transient || (light.flags & WF_UEV_FLAG_TRANSIENT) != 0u;
                        if (is_fl)
                        {
                            if (any(isnan(cd)) || any(isinf(cd))) cd = vec3(0.0);
                            if (any(isnan(cs)) || any(isinf(cs))) cs = vec3(0.0);
                            cd = max(cd, vec3(0.0));
                            cs = max(cs, vec3(0.0));
                        }
                        else
                        {
                            di_soft_cap_chg(cd, cs);
                        }
                        vec3 to = light.y_or_dir - origin;
                        float d = length(to);
                        if (d > 0.0)
                        {
                            float reach = light.reach < 0.0 ? d : (d - light.reach);
                            if (!(reach > 0.0))
                            {
                                diffuse += cd;
                                specular += cs;
                            }
                            else
                            {
                                r_kind = is_fl ? 3u : 2u;
                                r_dir = to / d;
                                r_tmax = reach;
                                r_ld = cd;
                                r_ls = cs;
                                r_fp_self = (light.flags & WF_UEV_FLAG_FP_SELF) != 0u;
                                r_trace = true;
                            }
                        }
                    }
                }
                if (r_trace)
                {
                    Lt2LightMore m = lt2_light_more(row & 0xFFFFu);
                    bool carried = m.carrier != 0u && m.emitter == 0u &&
                        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
                    r_skip = carried ? uvec3(0u) : uvec3(m.owner, m.carrier, r_fp_self ? (v.owner & 0xFFFFu) : 0u);
                    r_emitter = carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter;
                }
            }

            if (!r_trace)
                continue;

            vec3 through;
            if (spec_has_changing)
            {
                uint saved_mask = wf_ray_mask;
                if (r_fp_self)
                    wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
                through = wf_path_visible(r_orig, r_dir, r_tmax, vec2(0.0), r_skip, r_emitter);
                wf_ray_mask = saved_mask;
            }
            else
            {
                through = wf_visible(r_orig, r_dir, r_tmax, vec2(0.0));
            }

            if (any(isnan(through)) || any(isinf(through)))
                through = vec3(0.0);
            through = max(through, vec3(0.0));
            vec3 add_d = r_ld * through;
            vec3 add_s = r_ls * through;
            if (any(isnan(add_d)) || any(isinf(add_d))) add_d = vec3(0.0);
            if (any(isnan(add_s)) || any(isinf(add_s))) add_s = vec3(0.0);
            add_d = max(add_d, vec3(0.0));
            add_s = max(add_s, vec3(0.0));

            if (r_kind == 0u)
            {
                bool vis_hit = wf_luminance(through) > 0.0;
                if (regir_vis_out)
                {
                    uint lamp_idx = di_packed_curr.x & 0xFFFFu;
                    uint lamp_count = lt2_buffers[WF_BUF_LAMP_GRID].words[1u];
                    if (lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
                        lt2_buffers[WF_BUF_LAMP_GRID].words[5u] != 0u &&
                        lamp_idx < lamp_count)
                    {
                        bool cell_ok;
                        uint cid = wf_regir_cell_id(origin, v.face, cell_ok);
                        if (cell_ok)
                        {
                            uint sid = wf_lamp_bvh_subtree(lamp_idx);
                            uint word_off = (vis_hit ? 0u : 2u) + (sid >> 5u);
                            uint bit = 1u << (sid & 31u);
                            uint vidx = cid * 4u + word_off;
                            if ((lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx] & bit) == 0u)
                                atomicOr(lt2_buffers[PT_BUF_REGIR_VIS_CURR].words[vidx], bit);
                        }
                    }
                }
                if (vis_hit)
                {
                    bool clear_all = through.r >= 0.999 && through.g >= 0.999 && through.b >= 0.999;
                    uint ry = clear_all ? di_packed_curr.y : (di_packed_curr.y & ~WF_DI_PACK_VERIFIED);
                    imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(di_packed_curr.x, ry, 0u, 0u));
                    diffuse += add_d;
                    specular += add_s;
                }
                else
                {
                    imageStore(lt2_uint_out[WF_IMG_DI_RES_CURR], di_px, uvec4(0u));
                }
            }
            else if (spec_has_sun && r_kind == 1u)
            {
                if (wf_luminance(through) > 0.0)
                {
                    saw_sun = true;
                    diffuse += add_d;
                    specular += add_s;
                }
            }
            else if (spec_has_changing && r_kind == 2u)
            {
                chg_d += add_d;
                chg_s += add_s;
                had_chg = true;
            }
            else if (spec_has_changing)
            {
                fl_d += add_d;
                fl_s += add_s;
            }
        }
    }

    if (spec_has_changing)
    {
        if (had_chg && (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            float d_lum = wf_luminance(chg_d);
            if (d_lum > 10.0)
            {
                float ex = d_lum - 10.0;
                chg_d *= (10.0 + ex / (1.0 + ex * (1.0 / 6.0))) / d_lum;
            }
            float s_lum = wf_luminance(chg_s);
            if (s_lum > 2.5)
            {
                float ex = s_lum - 2.5;
                chg_s *= (2.5 + ex / (1.0 + ex * (1.0 / 1.5))) / s_lum;
            }
        }
        chg_d += fl_d;
        chg_s += fl_s;
        diffuse += chg_d;
        specular += chg_s;
    }

    if (any(isnan(diffuse)) || any(isinf(diffuse))) diffuse = vec3(0.0);
    if (any(isnan(specular)) || any(isinf(specular))) specular = vec3(0.0);
    diffuse = max(diffuse, vec3(0.0));
    specular = max(specular, vec3(0.0));

    // Gentle C1-smooth Reinhard luminance knee above 16.0 on final primary radiance
    // output — never clamping WF_IMG_DI_RES_CURR (exact match with lt2_pt_wf_di_vis.comp).
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
    {
        float d_lum = wf_luminance(diffuse);
        if (d_lum > 16.0)
        {
            float d_ex = d_lum - 16.0;
            diffuse *= (16.0 + d_ex / (1.0 + d_ex * (1.0 / 16.0))) / d_lum;
        }
        float s_knee = mix(12.0, 4.0, smoothstep(0.10, 0.35, v.roughness));
        float s_lum = wf_luminance(specular);
        if (s_lum > s_knee)
        {
            float s_ex = s_lum - s_knee;
            specular *= (s_knee + s_ex / (1.0 + s_ex / s_knee)) / s_lum;
        }
    }

    bool prim_rad = PT_DI_PRIM_RAD_ALWAYS || (spec_prim_rad && (own.seed.w & WF_FLAG_PRIM_RAD) != 0u);
    if (prim_rad)
    {
        imageStore(lt2_uint_out[WF_IMG_PRIM_RAD], di_px,
            uvec4(wf_pack_rgb9e5(diffuse), wf_pack_rgb9e5(specular), 0u, 0u));
    }
    else
    {
        bool playable = (own.seed.w & WF_FLAG_PLAYABLE) != 0u;
        bool rr = (own.seed.w & WF_FLAG_RR) != 0u;
        bool weapon_history = !rr && lt2_first_person(v.owner) && playable;
        vec2 weapon_light = vec2(wf_luminance(chg_d), wf_luminance(chg_s));
        float d_alpha = weapon_history ? pt_change_pack(weapon_light) : 0.0;
        float s_alpha = playable ? v.roughness : 1.0;
        ivec2 offset = ivec2(pass.size.x, 0);
        imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel, vec4(diffuse, d_alpha));
        imageStore(lt2_float_out[LT2_IMAGE_FINAL], pixel + offset, vec4(specular, s_alpha));
    }
}

#endif // WF_NEED_INLINE_DI_VIS && WF_NEED_RAY_OPS
